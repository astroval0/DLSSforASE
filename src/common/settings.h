// Astro's DLSSforASE - https://github.com/astroval0/DLSSforASE
// Copyright (c) 2026 AstroVal0. Licensed under Apache-2.0, see LICENSE and NOTICE.

#pragma once
#include <cstdint>

// the launcher owns this and the mod reads it every frame, so changes apply live
constexpr wchar_t SettingsMappingName[] = L"Local\\DLSSforASESettings";

enum class DlssMode : int32_t {
    Off,
    Dlaa,
    Quality,
    Balanced,
    Performance,
    UltraPerformance,
};

struct DlssSettings {
    DlssMode Mode = DlssMode::Dlaa;

    // NVSDK_NGX_DLSS_Hint_Render_Preset value, 0 lets ngx pick
    int32_t Preset = 0;

    // probe and jitter lines every 600 frames plus ngxs own log
    int32_t DebugLog = 0;
};

constexpr const char* DlssModeName(DlssMode mode) {
    switch (mode) {
        case DlssMode::Off:
            return "off";
        case DlssMode::Dlaa:
            return "DLAA";
        case DlssMode::Quality:
            return "Quality";
        case DlssMode::Balanced:
            return "Balanced";
        case DlssMode::Performance:
            return "Performance";
        case DlssMode::UltraPerformance:
            return "Ultra Performance";
    }

    return "?";
}