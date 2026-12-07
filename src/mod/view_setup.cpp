// Astro's DLSSforASE - https://github.com/astroval0/DLSSforASE
// Copyright (c) 2026 AstroVal0. Licensed under Apache-2.0, see LICENSE and NOTICE.

#include <algorithm>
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

    bool GToggledOff = false;
    bool GToggleHeld = false;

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

        bool dlss = GSettings.Mode != DlssMode::Off;
        int numViews = std::min(Field<int>(renderer, offset::SceneRenderer_Views + 8), 4);
        float before[4][2] = {};

        for (int i = 0; i < numViews; ++i) {
            FViewInfo* view = ViewAt(renderer, i);
            const FMatrix& proj = Field<FMatrix>(view, offset::View_ViewMatrices);

            before[i][0] = proj.M[2][0];
            before[i][1] = proj.M[2][1];

            if (dlss && IsMainView(view)) {
                // we need jittered projection for DLSS, thankfully they left some of that code in.
                Field<uint8_t>(view, offset::View_AntiAliasingMethod) = AAM_TemporalAA;

                // the velocity pass skips movers smaller than this on screen, dlss needs all of them
                Field<float>(view, offset::View_MotionBlurPerObjectSize) = 0.0f;
            }
        }

        GViewSetupOriginal(renderer, cmdList);

        bool logFrame = ++GFrames % 600 < 8;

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