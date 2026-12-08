// Astro's DLSSforASE - https://github.com/astroval0/DLSSforASE
// Copyright (c) 2026 AstroVal0. Licensed under Apache-2.0, see LICENSE and NOTICE.

#include "dlss.h"

#include <filesystem>
#include <optional>
#include <string>
#include <nvsdk_ngx.h>
#include<nvsdk_ngx_helpers_d3d.h>
#include <spdlog/spdlog.h>

extern "C" IMAGE_DOS_HEADER __ImageBase;

namespace {

    // https://github.com/NVIDIA/DLSS/blob/9981c6350dc58c0ce21f024fd65e31e851c31689/include/nvsdk_ngx_defs.h#L464
    constexpr char ProjectId[] = "41737472-6f56-616c-3065-724204b777fa";

    NVSDK_NGX_Parameter* GParameters = nullptr;

    NVSDK_NGX_Handle* GFeature = nullptr;
    std::optional<DlssFeatureDesc> GFeatureDesc;

    std::optional<NVSDK_NGX_Result> GLastEvaluate;

    void NVSDK_CONV NgxLog(const char* message, NVSDK_NGX_Logging_Level, NVSDK_NGX_Feature) {
        std::string_view text = message;

        while (!text.empty() && (text.back() == '\n' || text.back() == '\r')) {
            text.remove_suffix(1);
        }

        spdlog::debug("ngx: {}", text);
    }

    NVSDK_NGX_PerfQuality_Value PerfQuality(DlssMode mode) {
        switch (mode) {
            case DlssMode::Quality:
                return NVSDK_NGX_PerfQuality_Value_MaxQuality;
            case DlssMode::Balanced:
                return NVSDK_NGX_PerfQuality_Value_Balanced;
            case DlssMode::Performance:
                return NVSDK_NGX_PerfQuality_Value_MaxPerf;
            case DlssMode::UltraPerformance:
                return NVSDK_NGX_PerfQuality_Value_UltraPerformance;
            default:
                return NVSDK_NGX_PerfQuality_Value_DLAA;
        }
    }
}

bool InitDlss(ID3D11Device* device) {

    wchar_t path[MAX_PATH];
    GetModuleFileNameW(reinterpret_cast<HMODULE>(&__ImageBase), path, MAX_PATH);
    std::wstring dllDirectory = std::filesystem::path(path).parent_path().wstring();

    const wchar_t* paths[] = {dllDirectory.c_str()};

    NVSDK_NGX_FeatureCommonInfo info = {};

    info.PathListInfo.Path = paths;
    info.PathListInfo.Length = 1;
    info.LoggingInfo.LoggingCallback = NgxLog;
    info.LoggingInfo.MinimumLoggingLevel = NVSDK_NGX_LOGGING_LEVEL_ON;
    info.LoggingInfo.DisableOtherLoggingSinks = true;

    NVSDK_NGX_Result result = NVSDK_NGX_D3D11_Init_with_ProjectID(ProjectId, NVSDK_NGX_ENGINE_TYPE_CUSTOM, "1.0", dllDirectory.c_str(), device, &info);

    if (NVSDK_NGX_FAILED(result)) {
        spdlog::error("dlss: NGX init failed {:#x}", static_cast<unsigned>(result));
        return false;
    }

    result = NVSDK_NGX_D3D11_GetCapabilityParameters(&GParameters);

    if (NVSDK_NGX_FAILED(result) || !GParameters) {
        spdlog::error("dlss: capability query failed {:#x}", static_cast<unsigned>(result));
        return false;
    }

    int available = 0;
    int needsDriver = 0;

    NVSDK_NGX_Parameter_GetI(GParameters, NVSDK_NGX_Parameter_SuperSampling_Available, &available);
    NVSDK_NGX_Parameter_GetI(GParameters, NVSDK_NGX_Parameter_SuperSampling_NeedsUpdatedDriver, &needsDriver);

    spdlog::info("dlss: available {} needs newer driver {}", available, needsDriver);

    return available != 0;
}

bool VerifyDlssFeature(ID3D11DeviceContext *context, const DlssFeatureDesc& desc) {
    if (desc == GFeatureDesc) {
        return GFeature != nullptr;
    }

    if (GFeature) {
        NVSDK_NGX_D3D11_ReleaseFeature(GFeature);
        GFeature = nullptr;
    }

    //cache failed ones too
    GFeatureDesc = desc;

    NVSDK_NGX_DLSS_Create_Params create = {};

    create.Feature.InWidth = desc.RenderWidth;
    create.Feature.InHeight = desc.RenderHeight;
    create.Feature.InTargetWidth = desc.OutputWidth;
    create.Feature.InTargetHeight = desc.OutputHeight;
    create.Feature.InPerfQualityValue = PerfQuality(desc.Mode);

    create.InFeatureCreateFlags = NVSDK_NGX_DLSS_Feature_Flags_MVLowRes | NVSDK_NGX_DLSS_Feature_Flags_DepthInverted;

    if (desc.Hdr) {
        create.InFeatureCreateFlags |= NVSDK_NGX_DLSS_Feature_Flags_IsHDR | NVSDK_NGX_DLSS_Feature_Flags_AutoExposure;
    }

    // ngx only reads the hint for the quality the feature gets made with
    for (const char* hint : {NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_DLAA, NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_Quality, NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_Balanced,
                             NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_Performance, NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_UltraPerformance, NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_UltraQuality}) {
        NVSDK_NGX_Parameter_SetUI(GParameters, hint, static_cast<unsigned int>(desc.Preset));
    }

    NVSDK_NGX_Result result = NGX_D3D11_CREATE_DLSS_EXT(context, &GFeature, GParameters, &create);

    if (NVSDK_NGX_FAILED(result)) {
        spdlog::error("dlss: create feature {}x{} -> {}x{} failed {:#x}", desc.RenderWidth, desc.RenderHeight, desc.OutputWidth, desc.OutputHeight, static_cast<unsigned>(result));

        GFeature = nullptr;

        return false;
    }

    std::string preset = desc.Preset ? std::string(1, static_cast<char>('A' + desc.Preset - 1)) : "default";

    spdlog::info("dlss: feature created {}x{} -> {}x{} {}{} preset {}", desc.RenderWidth, desc.RenderHeight, desc.OutputWidth, desc.OutputHeight, DlssModeName(desc.Mode), desc.Hdr ? " hdr" : "", preset);

    return true;
}

bool EvaluateDlss(ID3D11DeviceContext *context, const DlssEvaluateInputs &inputs) {
    NVSDK_NGX_D3D11_DLSS_Eval_Params eval = {};

    eval.Feature.pInColor = inputs.Color;
    eval.Feature.pInOutput = inputs.Output;
    eval.pInDepth = inputs.Depth;
    eval.pInMotionVectors = inputs.Motion;
    eval.InJitterOffsetX = inputs.JitterX;
    eval.InJitterOffsetY = inputs.JitterY;
    eval.InReset = inputs.Reset;
    eval.InRenderSubrectDimensions.Width = inputs.Rect.Width();
    eval.InRenderSubrectDimensions.Height = inputs.Rect.Height();
    eval.InColorSubrectBase.X = inputs.Rect.MinX;
    eval.InColorSubrectBase.Y = inputs.Rect.MinY;

    NVSDK_NGX_Result result = NGX_D3D11_EVALUATE_DLSS_EXT(context, GFeature, GParameters, &eval);

    if (result != GLastEvaluate) {
        if (NVSDK_NGX_FAILED(result)) {
            spdlog::error("dlss: evaluate failed {:#x}", static_cast<unsigned>(result));
        } else {
            spdlog::info("dlss: evaluate ok");
        }

        GLastEvaluate = result;
    }

    return NVSDK_NGX_SUCCEED(result);
}
