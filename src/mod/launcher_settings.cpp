// Astro's DLSSforASE - https://github.com/astroval0/DLSSforASE
// Copyright (c) 2026 AstroVal0. Licensed under Apache-2.0, see LICENSE and NOTICE.

#include "launcher_settings.h"

#include <windows.h>
#include <wil/resource.h>
#include <spdlog/spdlog.h>

namespace {
    const volatile DlssSettings* GShared = nullptr;
    uint32_t GAttempts = 0;

    void OpenShared() {
        wil::unique_handle mapping{OpenFileMappingW(FILE_MAP_READ, FALSE, SettingsMappingName)};

        if (!mapping) {
            return;
        }

        // the view keeps the mapping alive by itself
        GShared = static_cast<const volatile DlssSettings*>(MapViewOfFile(mapping.get(), FILE_MAP_READ, 0, 0, sizeof(DlssSettings)));

        if (GShared) {
            spdlog::info("settings: reading them from the launcher");
        }
    }
}

DlssSettings ReadLauncherSettings() {
    // dont call OpenFileMapping every frame if the launcher is gone
    if (!GShared && GAttempts++ % 300 == 0) {
        OpenShared();
    }

    DlssSettings settings;

    if (GShared) {
        settings.Mode = GShared->Mode;
        settings.Preset = GShared->Preset;
        settings.DebugLog = GShared->DebugLog;
    }

    return settings;
}