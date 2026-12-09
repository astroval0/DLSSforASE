// Astro's DLSSforASE - https://github.com/astroval0/DLSSforASE
// Copyright (c) 2026 AstroVal0. Licensed under Apache-2.0, see LICENSE and NOTICE.

#include <DirectXMath.h>
#include <optional>
#include <spdlog/spdlog.h>

#include "dlss_pass.h"
#include "engine_types.h"
#include "hooks.h"
#include "offsets.h"
#include "rhi_command.h"
#include "scene_targets.h"
#include "view_setup.h"

namespace {
    //the last parameter is a TRefCountPtr<IPooledRenderTarget>& (which is just a ptr :p)
    using PostProcessFn = void(FPostProcessing* postProcessing, FRHICommandListImmediate& cmdList, FViewInfo& view, IPooledRenderTarget*& velocity);
    using UpscaleProcessFn = void(void* pass, void* context);
    using GetOutputFn = void*(void* pass, int outputId);

    PostProcessFn* GPostProcessOriginal = nullptr;
    UpscaleProcessFn* GUpscaleOriginal = nullptr;
    uint32_t GFrames = 0;
    bool GLastReset = false;

    // made at the start of post for an upscaled view, the upscale pass finishes it later in the same frame
    std::optional<DlssPassInputs> GPendingUpscale;
    const FViewInfo* GPendingView = nullptr;

    // if the last frame really handed dlss something to resolve
    bool GDlssQueued = false;
    bool GLoggedUpscale = false;

    struct LastCamera {
        bool Valid = false;
        const void* ViewState = nullptr;
        DirectX::XMFLOAT4X4 TranslatedViewProjection = {};
        DirectX::XMFLOAT3 PreViewTranslation = {};
        float JitterNdcX = 0.0f;
        float JitterNdcY = 0.0f;
    };

    LastCamera GLastCamera;

    // teleports and fast travel dont always flag a camera cut, 20m in one frame is a jump not movement
    constexpr float JumpDistance = 2000.0f;

    float CameraMoveDistance(const FViewInfo& view) {
        using namespace DirectX;

        const XMFLOAT3& pvt = Field<XMFLOAT3>(&view, offset::View_ViewMatrices + offset::ViewMatrices_PreViewTranslation);

        return XMVectorGetX(XMVector3Length(XMLoadFloat3(&pvt) - XMLoadFloat3(&GLastCamera.PreViewTranslation)));
    }

    bool ShouldResetHistory(const FViewInfo& view) {
        return !GLastCamera.Valid || Field<bool>(&view, offset::View_bCameraCut) || Field<void*>(&view, offset::View_ViewState) != GLastCamera.ViewState || CameraMoveDistance(view) > JumpDistance;
    }

    DirectX::XMFLOAT4X4 MakeClipToPrevClip(const FViewInfo& view, const ViewJitter* jitter, bool reset) {
        using namespace DirectX;

        XMFLOAT4X4 result;
        XMStoreFloat4x4(&result, XMMatrixIdentity());

        if (reset) {
            return result;
        }

        const XMFLOAT4X4& invTvp = Field<XMFLOAT4X4>(&view, offset::View_ViewMatrices + offset::ViewMatrices_InvTranslatedViewProjection);
        const XMFLOAT3& pvt = Field<XMFLOAT3>(&view, offset::View_ViewMatrices + offset::ViewMatrices_PreViewTranslation);
        const XMFLOAT3& lastPvt = GLastCamera.PreViewTranslation;

        float jitterX = jitter ? jitter->NdcX : 0.0f;
        float jitterY = jitter ? jitter->NdcY : 0.0f;

        XMMATRIX cameraMove = XMMatrixTranslation(lastPvt.x - pvt.x, lastPvt.y - pvt.y, lastPvt.z - pvt.z);

        // jitter change is baked in cuz dlss wants motion without jitter
        XMMATRIX jitterChange = XMMatrixTranslation(jitterX - GLastCamera.JitterNdcX, jitterY - GLastCamera.JitterNdcY, 0.0f);

        XMStoreFloat4x4(&result, XMLoadFloat4x4(&invTvp) * cameraMove * XMLoadFloat4x4(&GLastCamera.TranslatedViewProjection) * jitterChange);

        return result;
    }

    void RememberCamera(const FViewInfo& view, const ViewJitter* jitter) {
        GLastCamera.Valid = true;
        GLastCamera.ViewState = Field<void*>(&view, offset::View_ViewState);
        GLastCamera.TranslatedViewProjection = Field<DirectX::XMFLOAT4X4>(&view, offset::View_ViewMatrices + offset::ViewMatrices_TranslatedViewProjection);
        GLastCamera.PreViewTranslation = Field<DirectX::XMFLOAT3>(&view, offset::View_ViewMatrices + offset::ViewMatrices_PreViewTranslation);
        GLastCamera.JitterNdcX = jitter ? jitter->NdcX : 0.0f;
        GLastCamera.JitterNdcY = jitter ? jitter->NdcY : 0.0f;
    }

    IPooledRenderTarget* PassInput(void* pass, int index) {
        const uint8_t* ref = static_cast<uint8_t*>(pass) + offset::Pass_PassInputs + index * offset::OutputRef_Size;
        void* source = Field<void*>(ref, offset::OutputRef_Source);

        if (!source) {
            return nullptr;
        }

        // the source pass can have any number of inputs so its outputs move around, we have to ask it
        auto getOutput = reinterpret_cast<GetOutputFn*>((*static_cast<void***>(source))[offset::PassVtable_GetOutput]);
        void* output = getOutput(source, Field<int>(ref, offset::OutputRef_PassOutputId));

        return output ? Field<IPooledRenderTarget*>(output, offset::CompositeOutput_PooledRenderTarget) : nullptr;
    }

    IPooledRenderTarget* PassOutput(void* pass) {
        return Field<IPooledRenderTarget*>(static_cast<uint8_t*>(pass) + offset::Pass_PassOutputs, offset::CompositeOutput_PooledRenderTarget);
    }

    void PostProcessDetour(FPostProcessing* postProcessing, FRHICommandListImmediate& cmdList, FViewInfo& view, IPooledRenderTarget*& velocity) {
        if (IsMainView(&view) && FrameSettings().Mode == DlssMode::Off) {
            // dlss history is old once it skipped frames, so the next dlss frame starts with a reset
            GLastCamera.Valid = false;
            GDlssQueued = false;
            GPendingUpscale.reset();
        } else if (IsMainView(&view)) {
            SceneTargets targets = FindSceneTargets();
            const FIntRect& rect = Field<FIntRect>(&view, offset::View_ViewRect);
            const FIntRect& unscaled = Field<FIntRect>(&view, offset::View_UnscaledViewRect);
            const ViewJitter* jitter = FindJitter(&view);

            // the upscale pass never picked up the last frame
            if (GPendingUpscale) {
                GDlssQueued = false;
                GPendingUpscale.reset();
            }

            DlssPassInputs inputs;

            inputs.Depth = NativeSRV(targets.Depth);
            inputs.Velocity = NativeSRV(velocity);
            inputs.Rect = rect;
            inputs.JitterX = jitter ? jitter->NdcX * rect.Width() * 0.5f : 0.0f;
            inputs.JitterY = jitter ? -jitter->NdcY * rect.Height() * 0.5f : 0.0f;
            inputs.Reset = ShouldResetHistory(view);
            inputs.ClipToPrevClip = MakeClipToPrevClip(view, jitter, inputs.Reset);
            inputs.Preset = FrameSettings().Preset;
            inputs.Debug = FrameSettings().DebugLog != 0;
            inputs.Probe = ++GFrames % 600 == 0 && inputs.Debug;

            // only log the first frame so a stuck camera cut cant spam the launcher
            if (inputs.Reset && !GLastReset) {
                spdlog::info("post f{} dlss history reset, camera cut {} moved {:.0f}", GFrames, Field<bool>(&view, offset::View_bCameraCut), CameraMoveDistance(view));
            }

            GLastReset = inputs.Reset;

            RememberCamera(view, jitter);

            if (rect.Width() != unscaled.Width() || rect.Height() != unscaled.Height()) {
                inputs.OutputRect = unscaled;
                inputs.Hdr = false;

                // the users own resolution scale can upscale in DLAA mode too, ngx wants an upscale quality for that
                inputs.Mode = FrameSettings().Mode == DlssMode::Dlaa ? DlssMode::Quality : FrameSettings().Mode;

                if (inputs.Depth) {
                    GPendingUpscale = inputs;
                    GPendingView = &view;
                } else {
                    GDlssQueued = false;
                }
            } else {
                inputs.Color = NativeResource(targets.Color);
                inputs.Output = inputs.Color;
                inputs.OutputRect = rect;

                GDlssQueued = inputs.Color && inputs.Depth;

                if (GDlssQueued) {
                    LoadRhiWork(&cmdList, [inputs] { RunDlssPass(inputs); });
                }
            }

            // the forced TemporalAA just turns into fxaa in post, only drop it while dlss is really doing the aa
            if (IsDlssPassWorking() && GDlssQueued) {
                Field<uint8_t>(&view, offset::View_AntiAliasingMethod) = AAM_None;
            }

            if (inputs.Probe) {
                D3D11_TEXTURE2D_DESC color = DescribeTexture(NativeResource(targets.Color));
                D3D11_TEXTURE2D_DESC depth = DescribeTexture(NativeResource(targets.Depth));
                D3D11_TEXTURE2D_DESC motion = DescribeTexture(NativeResource(velocity));

                spdlog::info("post f{} rect {}x{} unscaled {}x{} aa={} | color {} {}x{} fmt {} | depth {} fmt {} | velocity {} {}x{} fmt {} | jitter px=({:.3f},{:.3f})",
                    GFrames, rect.Width(), rect.Height(), unscaled.Width(), unscaled.Height(), Field<uint8_t>(&view, offset::View_AntiAliasingMethod), static_cast<void*>(targets.Color),
                    color.Width, color.Height, static_cast<int>(color.Format), static_cast<void*>(targets.Depth),
                    static_cast<int>(depth.Format), static_cast<void*>(velocity), motion.Width, motion.Height,
                    static_cast<int>(motion.Format), inputs.JitterX, inputs.JitterY);
            }
        }

        GPostProcessOriginal(postProcessing, cmdList, view, velocity);
    }

    void UpscaleDetour(void* pass, void* context) {
        GUpscaleOriginal(pass, context);

        const FViewInfo* view = Field<const FViewInfo*>(context, offset::PassContext_View);

        if (!GPendingUpscale || view != GPendingView) {
            return;
        }

        DlssPassInputs inputs = *GPendingUpscale;
        GPendingUpscale.reset();

        inputs.Color = NativeResource(PassInput(pass, 0));
        inputs.Output = NativeResource(PassOutput(pass));

        if (!GLoggedUpscale) {
            D3D11_TEXTURE2D_DESC color = DescribeTexture(inputs.Color.get());
            D3D11_TEXTURE2D_DESC output = DescribeTexture(inputs.Output.get());

            spdlog::info("upscale pass: {}x{} fmt {} -> {}x{} fmt {}", color.Width, color.Height, static_cast<int>(color.Format), output.Width, output.Height, static_cast<int>(output.Format));
            GLoggedUpscale = true;
        }

        GDlssQueued = inputs.Color && inputs.Output;

        if (GDlssQueued) {
            LoadRhiWork(Field<void*>(context, offset::PassContext_RHICmdList), [inputs] { RunDlssPass(inputs); });
        }
    }
}

bool HookPostProcess() {
    return CreateHook("FPostProcessing::Process", rva::PostProcessingProcess, &PostProcessDetour, &GPostProcessOriginal);
}

bool HookUpscale() {
    return CreateHook("FRCPassPostProcessUpscale::Process", rva::UpscaleProcess, &UpscaleDetour, &GUpscaleOriginal);
}