// Astro's DLSSforASE - https://github.com/astroval0/DLSSforASE
// Copyright (c) 2026 AstroVal0. Licensed under Apache-2.0, see LICENSE and NOTICE.

#pragma once

#include <d3d11.h>
#include <DirectXMath.h>
#include <wil/com.h>

#include "engine_types.h"
#include "settings.h"

struct DlssPassInputs {
    wil::com_ptr<ID3D11ShaderResourceView> Depth;
    wil::com_ptr<ID3D11ShaderResourceView> Velocity;

    FIntRect Rect = {};

    float JitterX = 0.0f;
    float JitterY = 0.0f;

    DirectX::XMFLOAT4X4 ClipToPrevClip = {};
    bool Reset = false;

    bool Debug = false;
    bool Probe = false;

    wil::com_ptr<ID3D11Resource> Color;

    // where the dlss output goes, scene color itself for DLAA or the upscale pass target
    wil::com_ptr<ID3D11Resource> Output;
    FIntRect OutputRect = {};

    DlssMode Mode = DlssMode::Dlaa;
    int Preset = 0;
    bool Hdr = true;
};

// RHI thread onlyy
void RunDlssPass(const DlssPassInputs& inputs);

// any thread, true if the last pass got dlss onto scene color
bool IsDlssPassWorking();

// any thread, true once init failed for good, then everything acts like dlss is off
bool HasDlssPassFailed();