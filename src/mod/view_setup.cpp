// Astro's DLSSforASE - https://github.com/astroval0/DLSSforASE
// Copyright (c) 2026 AstroVal0. Licensed under Apache-2.0, see LICENSE and NOTICE.

#include <algorithm>
#include <cmath>
#include <optional>
#include <spdlog/spdlog.h>

#include "view_setup.h"
#include "dlss_pass.h"
#include "engine_types.h"
#include "hooks.h"
#include "launcher_settings.h"
#include "offsets.h"

namespace {
    using ViewSetupFn = void(FSceneRenderer* renderer, FRHICommandListImmediate& cmdList);

    ViewSetupFn* GViewSetupOriginal = nullptr;
    uint32_t GFrames = 0;

    ViewJitter GJitter[4];

    DlssSettings GSettings;
    std::optional<DlssMode> GLoggedMode;
    int32_t GLoggedDebug = 0;

    bool GToggledOff = false;
    bool GToggleHeld = false;

    // render res as a percent of the output, same ratios nvidia uses for each mode
    float ModeScreenPercentage(DlssMode mode) {
        switch (mode) {
            case DlssMode::Quality:
                return 66.7f;
            case DlssMode::Balanced:
                return 58.0f;
            case DlssMode::Performance:
                return 50.0f;
            case DlssMode::UltraPerformance:
                return 33.3f;
            default:
                return 0.0f;
        }
    }

    float GUserPercentage[2] = {};
    bool GUserPercentageSaved = false;

    // the upscale modes take over r.ScreenPercentage, everything else gets the users resolution scale back
    void ApplyScreenPercentage(DlssMode mode) {
        float* percentage = *AtRva<float*>(rva::CVarScreenPercentageData);

        if (!percentage) {
            return;
        }

        float wanted = ModeScreenPercentage(mode);

        if (wanted > 0.0f) {
            if (!GUserPercentageSaved) {
                GUserPercentage[0] = percentage[0];
                GUserPercentage[1] = percentage[1];
                GUserPercentageSaved = true;
            }

            percentage[0] = wanted;
            percentage[1] = wanted;
        } else if (GUserPercentageSaved) {
            percentage[0] = GUserPercentage[0];
            percentage[1] = GUserPercentage[1];
            GUserPercentageSaved = false;
        }
    }

    int GEngineSamples[2] = {-1, -1};
    int GLoggedPhases = 0;

    // 0 puts the engines own sample count back
    void ApplyJitterPhases(int phases) {
        int* samples = *AtRva<int*>(rva::CVarTemporalAASamplesData);

        if (!samples) {
            return;
        }

        if (GEngineSamples[0] < 0) {
            GEngineSamples[0] = samples[0];
            GEngineSamples[1] = samples[1];
        }

        samples[0] = phases > 0 ? phases : GEngineSamples[0];
        samples[1] = phases > 0 ? phases : GEngineSamples[1];

        if (phases != GLoggedPhases) {
            spdlog::info("jitter phases {}", samples[1]);
            GLoggedPhases = phases;
        }
    }

    // Insert flips dlss off and on in game so you can compare, only while ARK has focus
    void PollToggleKey() {
        DWORD pid = 0;
        GetWindowThreadProcessId(GetForegroundWindow(), &pid);

        bool held = pid == GetCurrentProcessId() && (GetAsyncKeyState(VK_INSERT) & 0x8000) != 0;

        if (held && !GToggleHeld) {
            GToggledOff = !GToggledOff;
        }

        GToggleHeld = held;
    }

    FViewInfo* ViewAt(FSceneRenderer* renderer, int index) {
        uint8_t* views = Field<uint8_t*>(renderer, offset::SceneRenderer_Views);

        return reinterpret_cast<FViewInfo*>(views + index * offset::ViewInfo_Size);
    }

    void ViewSetupDetour(FSceneRenderer* renderer, FRHICommandListImmediate& cmdList) {
        GSettings = ReadLauncherSettings();
        PollToggleKey();

        if (GToggledOff || HasDlssPassFailed()) {
            GSettings.Mode = DlssMode::Off;
        }

        if (GSettings.Mode != GLoggedMode) {
            spdlog::info("dlss mode {}", DlssModeName(GSettings.Mode));
            GLoggedMode = GSettings.Mode;
        }

        if (GSettings.DebugLog != GLoggedDebug) {
            spdlog::set_level(GSettings.DebugLog ? spdlog::level::debug : spdlog::level::info);
            spdlog::info("debug log {}", GSettings.DebugLog ? "on" : "off");
            GLoggedDebug = GSettings.DebugLog;
        }

        ApplyScreenPercentage(GSettings.Mode);

        bool dlss = GSettings.Mode != DlssMode::Off;
        int numViews = std::min(Field<int>(renderer, offset::SceneRenderer_Views + 8), 4);
        float before[4][2] = {};
        int phases = 0;
        bool mainView = false;

        for (int i = 0; i < numViews; ++i) {
            FViewInfo* view = ViewAt(renderer, i);
            const FMatrix& proj = Field<FMatrix>(view, offset::View_ViewMatrices);

            before[i][0] = proj.M[2][0];
            before[i][1] = proj.M[2][1];

            if (dlss && IsMainView(view)) {
                mainView = true;

                // we need jittered projection for DLSS, thankfully they left some of that code in.
                Field<uint8_t>(view, offset::View_AntiAliasingMethod) = AAM_TemporalAA;

                // the velocity pass skips movers smaller than this on screen, dlss needs all of them
                Field<float>(view, offset::View_MotionBlurPerObjectSize) = 0.0f;

                const FIntRect& rect = Field<FIntRect>(view, offset::View_ViewRect);
                const FIntRect& unscaled = Field<FIntRect>(view, offset::View_UnscaledViewRect);

                // dlss wants 8 * (output / render)^2 jitter phases when upscaling, so every output pixel still sees 8 samples
                if (rect.Width() > 0 && rect.Width() < unscaled.Width()) {
                    float ratio = static_cast<float>(unscaled.Width()) / rect.Width();
                    phases = std::clamp(static_cast<int>(std::ceil(8.0f * ratio * ratio - 0.01f)), 8, 255);
                }
            }
        }

        // scene captures come through here too and would put the engine count back every time
        if (mainView || !dlss) {
            ApplyJitterPhases(phases);
        }

        GViewSetupOriginal(renderer, cmdList);

        bool logFrame = ++GFrames % 600 < 8 && GSettings.DebugLog;

        for (ViewJitter& jitter : GJitter) {
            jitter = {};
        }

        for (int i = 0; i < numViews; ++i) {
            FViewInfo* view = ViewAt(renderer, i);
            const FMatrix& proj = Field<FMatrix>(view, offset::View_ViewMatrices);
            const FIntRect& rect = Field<FIntRect>(view, offset::View_ViewRect);

            GJitter[i].View = view;
            GJitter[i].NdcX = proj.M[2][0] - before[i][0];
            GJitter[i].NdcY = proj.M[2][1] - before[i][1];

            if (logFrame) {
                spdlog::info("jitter f{} v{} ndc=({:.6f},{:.6f}) px=({:.3f},{:.3f}) engine=({:.3f},{:.3f}) {}x{}", GFrames, i, GJitter[i].NdcX, GJitter[i].NdcY, GJitter[i].NdcX * rect.Width() * 0.5f, -GJitter[i].NdcY * rect.Height() * 0.5f, Field<float>(view, offset::View_TemporalJitterPixels), Field<float>(view, offset::View_TemporalJitterPixels + 4), rect.Width(), rect.Height());
            }
        }
    }
}

bool IsMainView(const FViewInfo* view) {
    return Field<bool>(view, offset::View_bIsGameView) && !Field<bool>(view, offset::View_bIsSceneCapture) && !Field<bool>(view, offset::View_bIsReflectionCapture) && Field<void*>(view, offset::View_ViewState) != nullptr;
}

bool HookViewSetup() {
    return CreateHook("PreVisibilityFrameSetup", rva::PreVisibilityFrameSetup, &ViewSetupDetour, &GViewSetupOriginal);
}

const ViewJitter * FindJitter(const FViewInfo *view) {
    for (const ViewJitter& jitter : GJitter) {
        if (jitter.View == view) {
            return &jitter;
        }
    }

    return nullptr;
}

const DlssSettings& FrameSettings() {
    return GSettings;
}