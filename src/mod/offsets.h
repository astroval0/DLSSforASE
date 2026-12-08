// Astro's DLSSforASE - https://github.com/astroval0/DLSSforASE
// Copyright (c) 2026 AstroVal0. Licensed under Apache-2.0, see LICENSE and NOTICE.

#pragma once

#include <windows.h>

// these r only valid for ShooterGame.exe header timestamp 0x6949AAAEu

namespace rva {
    constexpr uintptr_t PreVisibilityFrameSetup = 0x039186A0;
    constexpr uintptr_t GDynamicRHI = 0x04B8D268;
    constexpr uintptr_t PostProcessingProcess = 0x039A9B20;
    constexpr uintptr_t UpscaleProcess = 0x039DE870;
    constexpr uintptr_t GSceneRenderTargets = 0x04BDAD90;
    // TConsoleVariableData<float>* of r.ScreenPercentage, [0] is the game thread copy and [1] the render thread one
    constexpr uintptr_t CVarScreenPercentageData = 0x04B9FD58;
    // TConsoleVariableData<int>* of r.TemporalAASamples, same layout
    constexpr uintptr_t CVarTemporalAASamplesData = 0x04BCECC8;
}

template <typename T> T* AtRva(uintptr_t rva) {
    //windows stinks so we have to convert HMODULE to uintptr_t then we can add our relative virtual address
    return reinterpret_cast<T*>(reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr)) + rva);
}

namespace offset {
    // FD3D11DynamicRHI
    constexpr size_t D3D11RHI_IMContext = 0x90;
    constexpr size_t D3D11RHI_Device = 0x98;
    // FRHICommandListBase
    constexpr size_t RHICommandList_CommandLink = 0x10;
    constexpr size_t RHICommandList_NumCommands = 0x1C;
    // FViewInfo
    constexpr size_t ViewInfo_Size = 0x1C20;
    constexpr size_t View_ViewRect = 0x30;
    constexpr size_t View_UnscaledViewRect = 0x40;
    constexpr size_t View_ViewMatrices = 0x70;
    constexpr size_t View_TemporalJitterPixels = 0x660;
    constexpr size_t View_bCameraCut = 0x7D8;
    constexpr size_t View_bIsGameView = 0x7E4;
    constexpr size_t View_bIsSceneCapture = 0x7E7;
    constexpr size_t View_bIsReflectionCapture = 0x808;
    // FinalPostProcessSettings.MotionBlurPerObjectSize
    constexpr size_t View_MotionBlurPerObjectSize = 0xB38;
    constexpr size_t View_AntiAliasingMethod = 0xB40;
    constexpr size_t View_ViewState = 0xD30;
    // FViewMatrices, offsets from View_ViewMatrices
    constexpr size_t ViewMatrices_TranslatedViewProjection = 0x80;
    constexpr size_t ViewMatrices_InvTranslatedViewProjection = 0xC0;
    constexpr size_t ViewMatrices_PreViewTranslation = 0x114;
    // FSceneRenderer::Views, TArray<FViewInfo>: data ptr at +0, int count at +8
    constexpr size_t SceneRenderer_Views = 0x90;
    // FSceneRenderTargets, SceneColor[2] indexed by CurrentShadingPath, forward 1
    constexpr size_t SceneRenderTargets_SceneColor = 0x30;
    constexpr size_t SceneRenderTargets_SceneDepthZ = 0x50;
    constexpr size_t SceneRenderTargets_CurrentShadingPath = 0x5390;
    // FPooledRenderTarget
    constexpr size_t PooledRT_TargetableTexture = 0x08;
    constexpr size_t PooledRT_ShaderResourceTexture = 0x10;
    // FRenderingCompositePassContext
    constexpr size_t PassContext_View = 0x00;
    constexpr size_t PassContext_RHICmdList = 0x30;
    // TRenderingCompositePassBase<2,1>, PassInputs is FRenderingCompositeOutputRef[2]
    constexpr size_t Pass_PassInputs = 0x10;
    constexpr size_t Pass_PassOutputs = 0x30;
    constexpr size_t OutputRef_Size = 0x10;
    constexpr size_t OutputRef_Source = 0x00;
    constexpr size_t OutputRef_PassOutputId = 0x08;
    // FRenderingCompositeOutput
    constexpr size_t CompositeOutput_PooledRenderTarget = 0x48;
    // vtable slot of FRenderingCompositePass::GetOutput
    constexpr size_t PassVtable_GetOutput = 6;
    //TD3D11Texture2D; FD3D11TextureBase startz at +0x70
    constexpr size_t D3D11Texture_Resource = 0xA8;
    constexpr size_t D3D11Texture_ShaderResourceView = 0xB0;
}

template <typename T> T& Field(const void* object, size_t offset) {
    return *reinterpret_cast<T*>(reinterpret_cast<uintptr_t>(object) + offset);
}