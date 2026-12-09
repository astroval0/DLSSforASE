// Astro's DLSSforASE - https://github.com/astroval0/DLSSforASE
// Copyright (c) 2026 AstroVal0. Licensed under Apache-2.0, see LICENSE and NOTICE.

#include "dlss_pass.h"

#include <atomic>
#include <d3d11_1.h>
#include <DirectXPackedVector.h>
#include <spdlog/spdlog.h>
#include <fullscreen.h>
#include <write_color.h>
#include <motion_vectors.h>

#include "dlss.h"
#include "rhi.h"
#include "scene_targets.h"

namespace {
    struct MotionConstants {
        DirectX::XMFLOAT4X4 ClipToPrevClip;
        int OffsetX;
        int OffsetY;
        UINT Width;
        UINT Height;
    };

    struct GpuTimer {
        wil::com_ptr<ID3D11Query> Disjoint;
        wil::com_ptr<ID3D11Query> Begin;
        wil::com_ptr<ID3D11Query> End;
        bool Pending = false;
    };

    struct PassState {
        bool Tried = false;
        bool Ready = false;

        ID3D11Device* Device = nullptr;
        ID3D11DeviceContext* Context = nullptr;

        wil::com_ptr<ID3D11DeviceContext1> Context1;
        wil::com_ptr<ID3DDeviceContextState> OurState;

        wil::com_ptr<ID3D11VertexShader> Fullscreen;
        wil::com_ptr<ID3D11PixelShader> WriteColor;
        wil::com_ptr<ID3D11BlendState> WriteColorBlend;
        wil::com_ptr<ID3D11ComputeShader> MotionVectors;
        wil::com_ptr<ID3D11Buffer> MotionCB;

        wil::com_ptr<ID3D11Texture2D> Motion;
        wil::com_ptr<ID3D11UnorderedAccessView> MotionUAV;
        wil::com_ptr<ID3D11Texture2D> DepthCopy;
        wil::com_ptr<ID3D11UnorderedAccessView> DepthCopyUAV;
        D3D11_TEXTURE2D_DESC MotionDesc = {};
        wil::com_ptr<ID3D11Texture2D> Output;
        wil::com_ptr<ID3D11ShaderResourceView> OutputSRV;
        D3D11_TEXTURE2D_DESC OutputDesc = {};

        wil::com_ptr<ID3D11Texture2D> OutputProbe;
        wil::com_ptr<ID3D11Texture2D> MotionProbe;

        // a few in flight so reading them never waits on the gpu
        GpuTimer Timers[4];
        int NextTimer = 0;
        double GpuMilliseconds = 0.0;
        int GpuFrames = 0;

        // just a ptr to check if the target changed, ColorRTV keeps the texture alive
        ID3D11Resource* ColorTarget = nullptr;
        wil::com_ptr<ID3D11RenderTargetView> ColorRTV;
    };

    PassState GPass;

    // render thread reads this to decide if the engine aa can go
    std::atomic<bool> GWorking = false;
    std::atomic<bool> GFailed = false;

    void CollectGpuTimers() {
        for (GpuTimer& timer : GPass.Timers) {
            if (!timer.Pending) {
                continue;
            }

            D3D11_QUERY_DATA_TIMESTAMP_DISJOINT disjoint = {};
            UINT64 begin = 0;
            UINT64 end = 0;

            if (GPass.Context->GetData(timer.Disjoint.get(), &disjoint, sizeof(disjoint), D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK ||
                GPass.Context->GetData(timer.Begin.get(), &begin, sizeof(begin), D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK ||
                GPass.Context->GetData(timer.End.get(), &end, sizeof(end), D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK) {
                continue;
            }

            timer.Pending = false;

            if (disjoint.Disjoint || disjoint.Frequency == 0 || end <= begin) {
                continue;
            }

            GPass.GpuMilliseconds += static_cast<double>(end - begin) * 1000.0 / static_cast<double>(disjoint.Frequency);
            ++GPass.GpuFrames;
        }
    }

    // nullptr when every timer is still waiting on the gpu
    GpuTimer* BeginGpuTimer() {
        GpuTimer& timer = GPass.Timers[GPass.NextTimer];

        if (timer.Pending) {
            return nullptr;
        }

        if (!timer.Disjoint) {
            CD3D11_QUERY_DESC disjoint(D3D11_QUERY_TIMESTAMP_DISJOINT);
            CD3D11_QUERY_DESC timestamp(D3D11_QUERY_TIMESTAMP);

            if (FAILED(GPass.Device->CreateQuery(&disjoint, timer.Disjoint.put())) || FAILED(GPass.Device->CreateQuery(&timestamp, timer.Begin.put())) || FAILED(GPass.Device->CreateQuery(&timestamp, timer.End.put()))) {
                timer.Disjoint.reset();
                return nullptr;
            }
        }

        GPass.NextTimer = (GPass.NextTimer + 1) % static_cast<int>(std::size(GPass.Timers));

        GPass.Context->Begin(timer.Disjoint.get());
        GPass.Context->End(timer.Begin.get());

        return &timer;
    }

    void EndGpuTimer(GpuTimer* timer) {
        if (!timer) {
            return;
        }

        GPass.Context->End(timer->End.get());
        GPass.Context->End(timer->Disjoint.get());

        timer->Pending = true;
    }
}

bool InitPass() {
    EngineRhi rhi = FindEngineRhi();

    if (!rhi.Device || !rhi.Context) {
        return false;
    }

    if (!InitDlss(rhi.Device)) {
        spdlog::error("DLSS is not available :(");
        return false;
    }

    auto device1 = wil::try_com_query<ID3D11Device1>(rhi.Device);
    GPass.Context1 = wil::try_com_query<ID3D11DeviceContext1>(rhi.Context);

    if (!device1 || !GPass.Context1) {
        spdlog::error("dlss pass: no D3D11.1 interfaces");
        return false;
    }

    D3D_FEATURE_LEVEL level = rhi.Device->GetFeatureLevel();
    UINT flags = (rhi.Device->GetCreationFlags() & D3D11_CREATE_DEVICE_SINGLETHREADED) ? D3D11_1_CREATE_DEVICE_CONTEXT_STATE_SINGLETHREADED : 0;

    HRESULT hr = device1->CreateDeviceContextState(flags, &level, 1, D3D11_SDK_VERSION, __uuidof(ID3D11Device1), nullptr, GPass.OurState.put());

    if (FAILED(hr)) {
        spdlog::error("dlss pass: CreateDeviceContextState {:#x}", static_cast<unsigned>(hr));
        return false;
    }

    hr = rhi.Device->CreateVertexShader(FullscreenVS, sizeof(FullscreenVS), nullptr, GPass.Fullscreen.put());

    if (FAILED(hr)) {
        spdlog::error("dlss pass: CreateVertexShader {:#x}", static_cast<unsigned>(hr));
        return false;
    }

    hr = rhi.Device->CreatePixelShader(WriteColorPS, sizeof(WriteColorPS), nullptr, GPass.WriteColor.put());

    if (FAILED(hr)) {
        spdlog::error("dlss pass: CreatePixelShader {:#x}", static_cast<unsigned>(hr));
        return false;
    }

    // rgb only, we dont want to touch the engines alpha
    CD3D11_BLEND_DESC blend(D3D11_DEFAULT);
    blend.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_RED | D3D11_COLOR_WRITE_ENABLE_GREEN | D3D11_COLOR_WRITE_ENABLE_BLUE;

    hr = rhi.Device->CreateBlendState(&blend, GPass.WriteColorBlend.put());

    if (FAILED(hr)) {
        spdlog::error("dlss pass: CreateBlendState {:#x}", static_cast<unsigned>(hr));
        return false;
    }

    hr = rhi.Device->CreateComputeShader(MotionVectorsCS, sizeof(MotionVectorsCS), nullptr, GPass.MotionVectors.put());

    if (FAILED(hr)) {
        spdlog::error("dlss pass: CreateComputeShader motion vectors {:#x}", static_cast<unsigned>(hr));
        return false;
    }

    CD3D11_BUFFER_DESC constants(sizeof(MotionConstants), D3D11_BIND_CONSTANT_BUFFER);

    hr = rhi.Device->CreateBuffer(&constants, nullptr, GPass.MotionCB.put());

    if (FAILED(hr)) {
        spdlog::error("dlss pass: CreateBuffer {:#x}", static_cast<unsigned>(hr));
        return false;
    }

    GPass.Device = rhi.Device;
    GPass.Context = rhi.Context;

    return true;
}

bool VerifyDlssTextures(const FIntRect& rect, const FIntRect& outputRect) {
    UINT width = rect.Width();
    UINT height = rect.Height();
    UINT outputWidth = outputRect.Width();
    UINT outputHeight = outputRect.Height();

    if (GPass.Output && width == GPass.MotionDesc.Width && height == GPass.MotionDesc.Height && outputWidth == GPass.OutputDesc.Width && outputHeight == GPass.OutputDesc.Height) {
        return true;
    }

    GPass.Motion.reset();
    GPass.MotionUAV.reset();
    GPass.DepthCopy.reset();
    GPass.DepthCopyUAV.reset();
    GPass.Output.reset();
    GPass.OutputSRV.reset();

    D3D11_TEXTURE2D_DESC desc = {};

    desc.Width = width;
    desc.Height = height;
    desc.MipLevels = 1;
    desc.ArraySize = 1;
    desc.Format = DXGI_FORMAT_R16G16_FLOAT;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;

    if (width == 0 || FAILED(GPass.Device->CreateTexture2D(&desc, nullptr, GPass.Motion.put())) || FAILED(GPass.Device->CreateUnorderedAccessView(GPass.Motion.get(), nullptr, GPass.MotionUAV.put()))) {
        spdlog::error("dlss pass: motion texture {}x{} failed", width, height);
        return false;
    }

    // ngx gets its own float copy of depth, the engines one is typeless d32s8 and it has to guess how to read that
    desc.Format = DXGI_FORMAT_R32_FLOAT;

    if (FAILED(GPass.Device->CreateTexture2D(&desc, nullptr, GPass.DepthCopy.put())) || FAILED(GPass.Device->CreateUnorderedAccessView(GPass.DepthCopy.get(), nullptr, GPass.DepthCopyUAV.put()))) {
        spdlog::error("dlss pass: depth copy texture {}x{} failed", width, height);
        return false;
    }

    GPass.MotionDesc = desc;

    desc.Width = outputWidth;
    desc.Height = outputHeight;
    desc.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;

    if (FAILED(GPass.Device->CreateTexture2D(&desc, nullptr, GPass.Output.put())) || FAILED(GPass.Device->CreateShaderResourceView(GPass.Output.get(), nullptr, GPass.OutputSRV.put()))) {
        spdlog::error("dlss pass: output texture {}x{} failed", outputWidth, outputHeight);
        return false;
    }

    GPass.OutputDesc = desc;
    spdlog::info("dlss pass: motion and depth copy {}x{}, output {}x{}", width, height, outputWidth, outputHeight);

    return true;
}

void WriteMotionVectors(const DlssPassInputs& inputs) {
    MotionConstants constants;

    constants.ClipToPrevClip = inputs.ClipToPrevClip;
    constants.OffsetX = inputs.Rect.MinX;
    constants.OffsetY = inputs.Rect.MinY;
    constants.Width = inputs.Rect.Width();
    constants.Height = inputs.Rect.Height();

    GPass.Context->UpdateSubresource(GPass.MotionCB.get(), 0, nullptr, &constants, 0, 0);

    ID3D11Buffer* cb = GPass.MotionCB.get();
    ID3D11ShaderResourceView* srvs[2] = {inputs.Depth.get(), inputs.Velocity.get()};
    ID3D11UnorderedAccessView* uavs[2] = {GPass.MotionUAV.get(), GPass.DepthCopyUAV.get()};

    GPass.Context->CSSetShader(GPass.MotionVectors.get(), nullptr, 0);
    GPass.Context->CSSetConstantBuffers(0, 1, &cb);
    GPass.Context->CSSetShaderResources(0, 2, srvs);
    GPass.Context->CSSetUnorderedAccessViews(0, 2, uavs, nullptr);
    GPass.Context->Dispatch((constants.Width + 7) / 8, (constants.Height + 7) / 8, 1);

    // dlss reads both of these next, d3d nulls its srvs if our uavs are still bound
    ID3D11UnorderedAccessView* none[2] = {};
    GPass.Context->CSSetUnorderedAccessViews(0, 2, none, nullptr);
}

void ProbeMotion(const FIntRect& rect) {
    if (!GPass.MotionProbe) {
        CD3D11_TEXTURE2D_DESC probe(DXGI_FORMAT_R16G16_FLOAT, 1, 1, 1, 1, 0, D3D11_USAGE_STAGING, D3D11_CPU_ACCESS_READ);

        if (FAILED(GPass.Device->CreateTexture2D(&probe, nullptr, GPass.MotionProbe.put()))) {
            return;
        }
    }

    UINT x = rect.Width() / 2;
    UINT y = rect.Height() / 2;
    D3D11_BOX box = {x, y, 0, x + 1, y + 1, 1};

    GPass.Context->CopySubresourceRegion(GPass.MotionProbe.get(), 0, 0, 0, 0, GPass.Motion.get(), 0, &box);
    D3D11_MAPPED_SUBRESOURCE mapped = {};

    if (SUCCEEDED(GPass.Context->Map(GPass.MotionProbe.get(), 0, D3D11_MAP_READ, 0, &mapped))) {
        using DirectX::PackedVector::XMConvertHalfToFloat;
        const DirectX::PackedVector::HALF* texel = static_cast<const DirectX::PackedVector::HALF*>(mapped.pData);

        spdlog::info("dlss pass: motion probe ({}, {}) = ({:.3f}, {:.3f}) px", x, y, XMConvertHalfToFloat(texel[0]), XMConvertHalfToFloat(texel[1]));
        GPass.Context->Unmap(GPass.MotionProbe.get(), 0);
    }
}

void ProbeOutput(ID3D11Resource* color, const FIntRect& rect) {
    if (!GPass.OutputProbe) {
        D3D11_TEXTURE2D_DESC probe = GPass.OutputDesc;

        probe.Width = 2;
        probe.Height = 1;
        probe.Usage = D3D11_USAGE_STAGING;
        probe.BindFlags = 0;
        probe.CPUAccessFlags = D3D11_CPU_ACCESS_READ;

        if (FAILED(GPass.Device->CreateTexture2D(&probe, nullptr, GPass.OutputProbe.put()))) {
            return;
        }
    }

    UINT x = rect.Width() / 2;
    UINT y = rect.Height() / 2;
    UINT colorX = rect.MinX + x;
    UINT colorY = rect.MinY + y;

    D3D11_BOX input = {colorX, colorY, 0, colorX + 1, colorY + 1, 1};
    D3D11_BOX output = {x, y, 0, x + 1, y + 1, 1};

    GPass.Context->CopySubresourceRegion(GPass.OutputProbe.get(), 0, 0, 0, 0, color, 0, &input);
    GPass.Context->CopySubresourceRegion(GPass.OutputProbe.get(), 0, 1, 0, 0, GPass.Output.get(), 0, &output);

    D3D11_MAPPED_SUBRESOURCE mapped = {};

    if (SUCCEEDED(GPass.Context->Map(GPass.OutputProbe.get(), 0, D3D11_MAP_READ, 0, &mapped))) {
        using DirectX::PackedVector::XMConvertHalfToFloat;
        const DirectX::PackedVector::HALF* texel = static_cast<const DirectX::PackedVector::HALF*>(mapped.pData);

        spdlog::info("dlss pass: color probe ({}, {}) in=({:.3f}, {:.3f}, {:.3f}) out=({:.3f}, {:.3f}, {:.3f})", colorX, colorY,
            XMConvertHalfToFloat(texel[0]), XMConvertHalfToFloat(texel[1]), XMConvertHalfToFloat(texel[2]),
            XMConvertHalfToFloat(texel[4]), XMConvertHalfToFloat(texel[5]), XMConvertHalfToFloat(texel[6]));

        GPass.Context->Unmap(GPass.OutputProbe.get(), 0);
    }
}

// the upscale target can be typeless, the rtv needs a real format
DXGI_FORMAT TypedFormat(DXGI_FORMAT format) {
    switch (format) {
        case DXGI_FORMAT_R16G16B16A16_TYPELESS:
            return DXGI_FORMAT_R16G16B16A16_FLOAT;
        case DXGI_FORMAT_R8G8B8A8_TYPELESS:
            return DXGI_FORMAT_R8G8B8A8_UNORM;
        case DXGI_FORMAT_B8G8R8A8_TYPELESS:
            return DXGI_FORMAT_B8G8R8A8_UNORM;
        case DXGI_FORMAT_R10G10B10A2_TYPELESS:
            return DXGI_FORMAT_R10G10B10A2_UNORM;
        case DXGI_FORMAT_R32G32B32A32_TYPELESS:
            return DXGI_FORMAT_R32G32B32A32_FLOAT;
        default:
            return format;
    }
}

bool VerifyColorTarget(ID3D11Resource* color) {
    if (color == GPass.ColorTarget) {
        return GPass.ColorRTV != nullptr;
    }

    GPass.ColorTarget = color;
    GPass.ColorRTV.reset();

    DXGI_FORMAT format = DescribeTexture(color).Format;
    CD3D11_RENDER_TARGET_VIEW_DESC view(D3D11_RTV_DIMENSION_TEXTURE2D, TypedFormat(format));

    if (FAILED(GPass.Device->CreateRenderTargetView(color, &view, GPass.ColorRTV.put()))) {
        spdlog::error("dlss pass: target RTV failed, fmt {}", static_cast<int>(format));
        return false;
    }

    return true;
}

void WriteDlssOutput(const FIntRect& rect) {
    ID3D11RenderTargetView* rtv = GPass.ColorRTV.get();
    ID3D11ShaderResourceView* srv = GPass.OutputSRV.get();

    D3D11_VIEWPORT viewport = {static_cast<float>(rect.MinX), static_cast<float>(rect.MinY), static_cast<float>(rect.Width()), static_cast<float>(rect.Height()), 0.0f, 1.0f};

    GPass.Context->OMSetRenderTargets(1, &rtv, nullptr);
    GPass.Context->OMSetBlendState(GPass.WriteColorBlend.get(), nullptr, 0xFFFFFFFF);
    GPass.Context->RSSetViewports(1, &viewport);
    GPass.Context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    GPass.Context->VSSetShader(GPass.Fullscreen.get(), nullptr, 0);
    GPass.Context->PSSetShader(GPass.WriteColor.get(), nullptr, 0);
    GPass.Context->PSSetShaderResources(0, 1, &srv);
    GPass.Context->Draw(3, 0);
}

void RunDlssPass(const DlssPassInputs &inputs) {
    if (!GPass.Tried) {
        GPass.Tried = true;
        GPass.Ready = InitPass();
        GFailed = !GPass.Ready;
    }

    if (!GPass.Ready || !inputs.Color || !inputs.Depth || !inputs.Output) {
        GWorking = false;
        return;
    }

    bool working = false;

    DlssFeatureDesc feature;

    feature.RenderWidth = inputs.Rect.Width();
    feature.RenderHeight = inputs.Rect.Height();
    feature.OutputWidth = inputs.OutputRect.Width();
    feature.OutputHeight = inputs.OutputRect.Height();
    feature.Mode = inputs.Mode;
    feature.Preset = inputs.Preset;
    feature.Hdr = inputs.Hdr;

    wil::com_ptr<ID3DDeviceContextState> engineState;
    GPass.Context1->SwapDeviceContextState(GPass.OurState.get(), engineState.put());

    GpuTimer* timer = nullptr;

    if (inputs.Debug) {
        CollectGpuTimers();
        timer = BeginGpuTimer();
    }

    if (VerifyDlssFeature(GPass.Context, feature) && VerifyDlssTextures(inputs.Rect, inputs.OutputRect)) {
        WriteMotionVectors(inputs);

        if (inputs.Probe) {
            ProbeMotion(inputs.Rect);
        }

        DlssEvaluateInputs dlss;

        dlss.Color = inputs.Color.get();
        dlss.Depth = GPass.DepthCopy.get();
        dlss.Motion = GPass.Motion.get();
        dlss.Output = GPass.Output.get();
        dlss.Rect = inputs.Rect;
        dlss.JitterX = inputs.JitterX;
        dlss.JitterY = inputs.JitterY;
        dlss.Reset = inputs.Reset;

        if (EvaluateDlss(GPass.Context, dlss)) {
            // the upscale input is ldr, the probe cant copy that next to our float output
            if (inputs.Probe && inputs.Hdr) {
                ProbeOutput(inputs.Color.get(), inputs.Rect);
            }

            if (VerifyColorTarget(inputs.Output.get())) {
                WriteDlssOutput(inputs.OutputRect);
                working = true;
            }
        }
    }

    EndGpuTimer(timer);

    if (inputs.Probe && GPass.GpuFrames > 0) {
        spdlog::info("dlss pass: {:.2f} ms on the gpu, average of {} frames", GPass.GpuMilliseconds / GPass.GpuFrames, GPass.GpuFrames);

        GPass.GpuMilliseconds = 0.0;
        GPass.GpuFrames = 0;
    }

    // we dont want to wipe the engines bindings
    GPass.Context->ClearState();
    GPass.Context1->SwapDeviceContextState(engineState.get(), nullptr);

    GWorking = working;
}

bool IsDlssPassWorking() {
    return GWorking;
}

bool HasDlssPassFailed() {
    return GFailed;
}