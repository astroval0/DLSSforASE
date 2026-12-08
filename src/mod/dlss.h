// Astro's DLSSforASE - https://github.com/astroval0/DLSSforASE
// Copyright (c) 2026 AstroVal0. Licensed under Apache-2.0, see LICENSE and NOTICE.

#pragma once

#include <d3d11.h>
#include "engine_types.h"
#include "settings.h"

struct DlssFeatureDesc {
    int RenderWidth = 0;
    int RenderHeight = 0;
    int OutputWidth = 0;
    int OutputHeight = 0;

    DlssMode Mode = DlssMode::Dlaa;
    int Preset = 0;

    // false when dlss runs on the tonemapped image in the upscale pass
    bool Hdr = true;

    bool operator==(const DlssFeatureDesc&) const = default;
};

struct DlssEvaluateInputs {
    ID3D11Resource* Color = nullptr;
    ID3D11Resource* Depth = nullptr;
    ID3D11Resource* Motion = nullptr;
    ID3D11Resource* Output = nullptr;

    FIntRect Rect = {};

    float JitterX = 0.0f;
    float JitterY = 0.0f;

    bool Reset = false;
};

bool InitDlss(ID3D11Device* device);
bool VerifyDlssFeature(ID3D11DeviceContext* context, const DlssFeatureDesc& desc);
bool EvaluateDlss(ID3D11DeviceContext* context, const DlssEvaluateInputs& inputs);