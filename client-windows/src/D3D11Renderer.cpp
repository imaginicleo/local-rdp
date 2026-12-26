#include "D3D11Renderer.h"
#include "BmpWriter.h"
#include <d3dcompiler.h>
#include <dxgi1_5.h>
#include <algorithm>
#include <cstdio>
#include <cstring>

namespace {

struct ShaderConstants {
    float uvOffsetX;
    float uvOffsetY;
    float uvScaleX;
    float uvScaleY;
    float texelX;
    float texelY;
    float sharpness;
    float pad;
};

static const char* kShaderSource = R"(
cbuffer FrameParams : register(b0) {
    float2 uvOffset;
    float2 uvScale;
    float2 texelSize;
    float  sharpness;
    float  pad;
};

struct VSOut {
    float4 pos : SV_Position;
    float2 uv  : TEXCOORD0;
};

VSOut VSMain(uint vid : SV_VertexID) {
    VSOut o;
    float2 uv = float2((vid << 1) & 2, vid & 2);
    o.pos = float4(uv * float2(2.0f, -2.0f) + float2(-1.0f, 1.0f), 0.0f, 1.0f);
    o.uv = uvOffset + uv * uvScale;
    return o;
}

Texture2D<float>  yTex      : register(t0);
Texture2D<float2> uvTex     : register(t1);
SamplerState      sampLin   : register(s0);
SamplerState      sampY     : register(s1);

float3 yuvToRgb(float yRaw, float2 uvRaw) {
    // BT.709 video range [16..235] / [16..240] -> full range RGB (works for both NV12 R8_UNORM and P010 R16_UNORM)
    float y  = (yRaw - (16.0f / 255.0f)) * (255.0f / 219.0f);
    float cb = (uvRaw.x - (128.0f / 255.0f)) * (255.0f / 224.0f);
    float cr = (uvRaw.y - (128.0f / 255.0f)) * (255.0f / 224.0f);

    float r = saturate(y + 1.5748f * cr);
    float g = saturate(y - 0.187324f * cb - 0.468124f * cr);
    float b = saturate(y + 1.8556f * cb);
    return float3(r, g, b);
}

float4 PSMain(VSOut i) : SV_Target {
    float yC = yTex.Sample(sampY, i.uv);
    float2 uvC = uvTex.Sample(sampLin, i.uv);

    if (sharpness > 0.001f) {
        // Lightweight Contrast Adaptive Sharpening (CAS) on luma to restore 1px text crispness on 150% HiDPI
        float yN = yTex.Sample(sampY, i.uv + float2(0.0f, -texelSize.y));
        float yS = yTex.Sample(sampY, i.uv + float2(0.0f,  texelSize.y));
        float yW = yTex.Sample(sampY, i.uv + float2(-texelSize.x, 0.0f));
        float yE = yTex.Sample(sampY, i.uv + float2( texelSize.x, 0.0f));

        float minY = min(yC, min(min(yN, yS), min(yW, yE)));
        float maxY = max(yC, max(max(yN, yS), max(yW, yE)));
        float amp  = saturate(min(minY, 1.0f - maxY) / max(maxY, 1e-4f));
        float w    = -sqrt(amp) * (sharpness * 0.22f);
        float ySharp = (yC + w * (yN + yS + yW + yE)) / (1.0f + 4.0f * w);
        yC = clamp(ySharp, minY, maxY);
    }

    return float4(yuvToRgb(yC, uvC), 1.0f);
}
)";

} // namespace

D3D11Renderer::D3D11Renderer() = default;

D3D11Renderer::~D3D11Renderer() {
    shutdown();
}

void D3D11Renderer::shutdown() {
    std::lock_guard<std::mutex> lk(mutex_);
    srvUV_.Reset();
    srvY_.Reset();
    nv12Tex_.Reset();
    cb_.Reset();
    pointSampler_.Reset();
    sampler_.Reset();
    ps_.Reset();
    vs_.Reset();
    rtv_.Reset();
    swapChain_.Reset();
    dxgiManager_.Reset();
    context_.Reset();
    device_.Reset();
    nv12TexW_ = 0;
    nv12TexH_ = 0;
    videoTexFormat_ = DXGI_FORMAT_UNKNOWN;
}

bool D3D11Renderer::initialize(HWND hwnd, uint32_t width, uint32_t height) {
    std::lock_guard<std::mutex> lk(mutex_);
    hwnd_ = hwnd;
    swapW_ = std::max(64u, width);
    swapH_ = std::max(64u, height);

    D3D_FEATURE_LEVEL levels[] = { D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0 };
    D3D_FEATURE_LEVEL chosen{};
    UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT | D3D11_CREATE_DEVICE_VIDEO_SUPPORT;

    HRESULT hr = D3D11CreateDevice(
        nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, flags,
        levels, static_cast<UINT>(std::size(levels)), D3D11_SDK_VERSION,
        &device_, &chosen, &context_
    );
    if (FAILED(hr)) {
        fprintf(stderr, "[D3D11Renderer] D3D11CreateDevice failed hr=0x%08lx\n", hr);
        return false;
    }

    // Critical for Media Foundation D3D11 DXVA multithreaded decoding
    ComPtr<ID3D10Multithread> mt;
    if (SUCCEEDED(device_.As(&mt)) && mt) {
        mt->SetMultithreadProtected(TRUE);
    }

    hr = MFCreateDXGIDeviceManager(&resetToken_, &dxgiManager_);
    if (SUCCEEDED(hr) && dxgiManager_) {
        dxgiManager_->ResetDevice(device_.Get(), resetToken_);
    }

    ComPtr<IDXGIDevice> dxgiDev;
    ComPtr<IDXGIAdapter> adapter;
    ComPtr<IDXGIFactory2> factory;
    if (FAILED(device_.As(&dxgiDev)) || FAILED(dxgiDev->GetAdapter(&adapter)) ||
        FAILED(adapter->GetParent(IID_PPV_ARGS(&factory)))) {
        fprintf(stderr, "[D3D11Renderer] failed to get DXGI factory\n");
        return false;
    }

    DXGI_ADAPTER_DESC adapterDesc{};
    if (SUCCEEDED(adapter->GetDesc(&adapterDesc))) {
        wprintf(L"[D3D11Renderer] GPU adapter: %s\n", adapterDesc.Description);
    }

    ComPtr<IDXGIFactory5> factory5;
    if (SUCCEEDED(factory.As(&factory5)) && factory5) {
        BOOL tearing = FALSE;
        if (SUCCEEDED(factory5->CheckFeatureSupport(DXGI_FEATURE_PRESENT_ALLOW_TEARING, &tearing, sizeof(tearing)))) {
            allowTearing_ = (tearing == TRUE);
        }
    }

    DXGI_SWAP_CHAIN_DESC1 scDesc{};
    scDesc.Width = swapW_;
    scDesc.Height = swapH_;
    scDesc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    scDesc.SampleDesc.Count = 1;
    scDesc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    scDesc.BufferCount = 2;
    scDesc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    scDesc.Scaling = DXGI_SCALING_STRETCH;
    scDesc.AlphaMode = DXGI_ALPHA_MODE_IGNORE;
    scDesc.Flags = allowTearing_ ? DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING : 0;

    hr = factory->CreateSwapChainForHwnd(device_.Get(), hwnd_, &scDesc, nullptr, nullptr, &swapChain_);
    if (FAILED(hr)) {
        fprintf(stderr, "[D3D11Renderer] CreateSwapChainForHwnd failed hr=0x%08lx\n", hr);
        return false;
    }
    factory->MakeWindowAssociation(hwnd_, DXGI_MWA_NO_ALT_ENTER);

    if (!createRenderTarget() || !createShaders()) {
        return false;
    }

    vpX_ = 0.0f;
    vpY_ = 0.0f;
    vpW_ = static_cast<float>(swapW_);
    vpH_ = static_cast<float>(swapH_);
    return true;
}

namespace {
// WinUI 3 Microsoft.UI.Xaml.Controls.ISwapChainPanelNative IID
struct __declspec(uuid("63AAD0B8-7C24-40FF-85A8-640D944CC325"))
IWinUI3SwapChainPanelNative : public IUnknown {
    virtual HRESULT STDMETHODCALLTYPE SetSwapChain(IDXGISwapChain* swapChain) = 0;
};
} // namespace

bool D3D11Renderer::initializeForComposition(void* swapChainPanelIUnknown, uint32_t width, uint32_t height, float scaleX, float scaleY) {
    std::lock_guard<std::mutex> lk(mutex_);
    if (!swapChainPanelIUnknown) return false;
    hwnd_ = nullptr;
    swapW_ = std::max(64u, width);
    swapH_ = std::max(64u, height);
    allowTearing_ = false; // Composition swapchains are DWM-composed

    D3D_FEATURE_LEVEL levels[] = { D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0 };
    D3D_FEATURE_LEVEL chosen{};
    UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT | D3D11_CREATE_DEVICE_VIDEO_SUPPORT;

    HRESULT hr = D3D11CreateDevice(
        nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, flags,
        levels, static_cast<UINT>(std::size(levels)), D3D11_SDK_VERSION,
        &device_, &chosen, &context_
    );
    if (FAILED(hr)) return false;

    ComPtr<ID3D10Multithread> mt;
    if (SUCCEEDED(device_.As(&mt)) && mt) mt->SetMultithreadProtected(TRUE);

    hr = MFCreateDXGIDeviceManager(&resetToken_, &dxgiManager_);
    if (SUCCEEDED(hr) && dxgiManager_) dxgiManager_->ResetDevice(device_.Get(), resetToken_);

    ComPtr<IDXGIDevice> dxgiDev;
    ComPtr<IDXGIAdapter> adapter;
    ComPtr<IDXGIFactory2> factory;
    if (FAILED(device_.As(&dxgiDev)) || FAILED(dxgiDev->GetAdapter(&adapter)) ||
        FAILED(adapter->GetParent(IID_PPV_ARGS(&factory)))) {
        return false;
    }

    DXGI_SWAP_CHAIN_DESC1 scDesc{};
    scDesc.Width = swapW_;
    scDesc.Height = swapH_;
    scDesc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    scDesc.SampleDesc.Count = 1;
    scDesc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    scDesc.BufferCount = 2;
    scDesc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    scDesc.Scaling = DXGI_SCALING_STRETCH;
    scDesc.AlphaMode = DXGI_ALPHA_MODE_IGNORE;

    hr = factory->CreateSwapChainForComposition(device_.Get(), &scDesc, nullptr, &swapChain_);
    if (FAILED(hr)) return false;

    // Apply inverse DPI composition scale so 1 physical swapchain pixel == 1 physical monitor pixel!
    ComPtr<IDXGISwapChain2> sc2;
    if (SUCCEEDED(swapChain_.As(&sc2)) && sc2) {
        DXGI_MATRIX_3X2_F mat{};
        mat._11 = 1.0f / std::max(0.1f, scaleX);
        mat._22 = 1.0f / std::max(0.1f, scaleY);
        sc2->SetMatrixTransform(&mat);
    }

    ComPtr<IWinUI3SwapChainPanelNative> nativePanel;
    IUnknown* unk = static_cast<IUnknown*>(swapChainPanelIUnknown);
    hr = unk->QueryInterface(__uuidof(IWinUI3SwapChainPanelNative), reinterpret_cast<void**>(nativePanel.GetAddressOf()));
    if (FAILED(hr) || !nativePanel) return false;
    hr = nativePanel->SetSwapChain(swapChain_.Get());
    if (FAILED(hr)) return false;

    if (!createRenderTarget() || !createShaders()) return false;

    vpX_ = 0.0f;
    vpY_ = 0.0f;
    vpW_ = static_cast<float>(swapW_);
    vpH_ = static_cast<float>(swapH_);
    return true;
}

void D3D11Renderer::setCompositionScale(float scaleX, float scaleY) {
    std::lock_guard<std::mutex> lk(mutex_);
    if (!swapChain_) return;
    ComPtr<IDXGISwapChain2> sc2;
    if (SUCCEEDED(swapChain_.As(&sc2)) && sc2) {
        DXGI_MATRIX_3X2_F mat{};
        mat._11 = 1.0f / std::max(0.1f, scaleX);
        mat._22 = 1.0f / std::max(0.1f, scaleY);
        sc2->SetMatrixTransform(&mat);
    }
}

bool D3D11Renderer::createRenderTarget() {
    rtv_.Reset();
    ComPtr<ID3D11Texture2D> backBuffer;
    HRESULT hr = swapChain_->GetBuffer(0, IID_PPV_ARGS(&backBuffer));
    if (FAILED(hr)) return false;
    hr = device_->CreateRenderTargetView(backBuffer.Get(), nullptr, &rtv_);
    return SUCCEEDED(hr);
}

bool D3D11Renderer::createShaders() {
    ComPtr<ID3DBlob> vsBlob, psBlob, errBlob;
    HRESULT hr = D3DCompile(kShaderSource, strlen(kShaderSource), "nv12.hlsl", nullptr, nullptr,
                            "VSMain", "vs_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &vsBlob, &errBlob);
    if (FAILED(hr)) {
        if (errBlob) fprintf(stderr, "[D3D11Renderer] VS compile error: %s\n", (const char*)errBlob->GetBufferPointer());
        return false;
    }
    hr = D3DCompile(kShaderSource, strlen(kShaderSource), "nv12.hlsl", nullptr, nullptr,
                    "PSMain", "ps_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &psBlob, &errBlob);
    if (FAILED(hr)) {
        if (errBlob) fprintf(stderr, "[D3D11Renderer] PS compile error: %s\n", (const char*)errBlob->GetBufferPointer());
        return false;
    }
    if (FAILED(device_->CreateVertexShader(vsBlob->GetBufferPointer(), vsBlob->GetBufferSize(), nullptr, &vs_))) return false;
    if (FAILED(device_->CreatePixelShader(psBlob->GetBufferPointer(), psBlob->GetBufferSize(), nullptr, &ps_))) return false;

    D3D11_SAMPLER_DESC sd{};
    sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    sd.AddressU = D3D11_TEXTURE_ADDRESS_CLAMP;
    sd.AddressV = D3D11_TEXTURE_ADDRESS_CLAMP;
    sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    if (FAILED(device_->CreateSamplerState(&sd, &sampler_))) return false;

    D3D11_SAMPLER_DESC psd = sd;
    psd.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
    if (FAILED(device_->CreateSamplerState(&psd, &pointSampler_))) return false;

    D3D11_BUFFER_DESC cbd{};
    cbd.ByteWidth = sizeof(ShaderConstants);
    cbd.Usage = D3D11_USAGE_DEFAULT;
    cbd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    if (FAILED(device_->CreateBuffer(&cbd, nullptr, &cb_))) return false;

    return true;
}

void D3D11Renderer::resizeSwapChain(uint32_t width, uint32_t height) {
    std::lock_guard<std::mutex> lk(mutex_);
    if (!swapChain_ || width == 0 || height == 0) return;
    if (width == swapW_ && height == swapH_) return;
    swapW_ = width;
    swapH_ = height;
    rtv_.Reset();
    context_->Flush();
    UINT flags = allowTearing_ ? DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING : 0;
    HRESULT hr = swapChain_->ResizeBuffers(0, swapW_, swapH_, DXGI_FORMAT_UNKNOWN, flags);
    if (SUCCEEDED(hr)) {
        createRenderTarget();
    }
}

bool D3D11Renderer::ensureVideoTexture(uint32_t texW, uint32_t texH, DXGI_FORMAT format, bool cpuWritable) {
    if (nv12Tex_ && nv12TexW_ == texW && nv12TexH_ == texH && videoTexFormat_ == format && nv12CpuWritable_ == cpuWritable) {
        return true;
    }
    srvUV_.Reset();
    srvY_.Reset();
    nv12Tex_.Reset();

    const bool isP010 = (format == DXGI_FORMAT_P010);
    D3D11_TEXTURE2D_DESC td{};
    td.Width = texW;
    td.Height = texH;
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = isP010 ? DXGI_FORMAT_P010 : DXGI_FORMAT_NV12;
    td.SampleDesc.Count = 1;
    td.Usage = cpuWritable ? D3D11_USAGE_DYNAMIC : D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    td.CPUAccessFlags = cpuWritable ? D3D11_CPU_ACCESS_WRITE : 0;

    HRESULT hr = device_->CreateTexture2D(&td, nullptr, &nv12Tex_);
    if (FAILED(hr)) {
        fprintf(stderr, "[D3D11Renderer] CreateTexture2D(%s %ux%u) failed hr=0x%08lx\n",
                isP010 ? "P010" : "NV12", texW, texH, hr);
        return false;
    }

    D3D11_SHADER_RESOURCE_VIEW_DESC yDesc{};
    yDesc.Format = isP010 ? DXGI_FORMAT_R16_UNORM : DXGI_FORMAT_R8_UNORM;
    yDesc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
    yDesc.Texture2D.MipLevels = 1;
    if (FAILED(device_->CreateShaderResourceView(nv12Tex_.Get(), &yDesc, &srvY_))) return false;

    D3D11_SHADER_RESOURCE_VIEW_DESC uvDesc{};
    uvDesc.Format = isP010 ? DXGI_FORMAT_R16G16_UNORM : DXGI_FORMAT_R8G8_UNORM;
    uvDesc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
    uvDesc.Texture2D.MipLevels = 1;
    if (FAILED(device_->CreateShaderResourceView(nv12Tex_.Get(), &uvDesc, &srvUV_))) return false;

    nv12TexW_ = texW;
    nv12TexH_ = texH;
    videoTexFormat_ = td.Format;
    nv12CpuWritable_ = cpuWritable;
    return true;
}

bool D3D11Renderer::renderFrame(const DecodedFrame& frame) {
    std::lock_guard<std::mutex> lk(mutex_);
    if (!device_ || !context_ || !rtv_ || frame.width == 0 || frame.height == 0) return false;

    uint32_t texW = frame.width;
    uint32_t texH = frame.codedHeight ? frame.codedHeight : frame.height;

    if (frame.dxgiTexture) {
        D3D11_TEXTURE2D_DESC srcDesc{};
        frame.dxgiTexture->GetDesc(&srcDesc);
        texW = srcDesc.Width;
        texH = srcDesc.Height;
        DXGI_FORMAT fmt = (srcDesc.Format == DXGI_FORMAT_P010) ? DXGI_FORMAT_P010 : DXGI_FORMAT_NV12;
        if (!ensureVideoTexture(texW, texH, fmt, false)) return false;

        // GPU-to-GPU copy from MF decoder array slice into SRV-bindable NV12/P010 texture
        context_->CopySubresourceRegion(nv12Tex_.Get(), 0, 0, 0, 0, frame.dxgiTexture.Get(), frame.subresourceIndex, nullptr);
    } else if (frame.cpuData) {
        texW = frame.cpuStride ? frame.cpuStride : frame.width;
        texH = frame.codedHeight ? frame.codedHeight : frame.height;
        DXGI_FORMAT fmt = (frame.format == DXGI_FORMAT_P010) ? DXGI_FORMAT_P010 : DXGI_FORMAT_NV12;
        size_t bytesPerPx = (fmt == DXGI_FORMAT_P010) ? 2 : 1;
        if (!ensureVideoTexture(texW, texH, fmt, true)) return false;

        D3D11_MAPPED_SUBRESOURCE mapped{};
        if (FAILED(context_->Map(nv12Tex_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) return false;
        uint8_t* dst = static_cast<uint8_t*>(mapped.pData);
        const uint8_t* srcY = frame.cpuData;
        size_t srcPitch = static_cast<size_t>(frame.cpuStride) * bytesPerPx;
        size_t rowBytes = static_cast<size_t>(texW) * bytesPerPx;
        for (uint32_t y = 0; y < texH; ++y) {
            memcpy(dst + static_cast<size_t>(y) * mapped.RowPitch, srcY + static_cast<size_t>(y) * srcPitch, rowBytes);
        }
        const uint8_t* srcUV = frame.cpuData + static_cast<size_t>(texH) * srcPitch;
        uint8_t* dstUV = dst + static_cast<size_t>(texH) * mapped.RowPitch;
        for (uint32_t y = 0; y < texH / 2; ++y) {
            memcpy(dstUV + static_cast<size_t>(y) * mapped.RowPitch, srcUV + static_cast<size_t>(y) * srcPitch, rowBytes);
        }
        context_->Unmap(nv12Tex_.Get(), 0);
    } else {
        return false;
    }

    // Clear background (letterbox bars) to black
    const float clearColor[4] = { 0.0f, 0.0f, 0.0f, 1.0f };
    context_->ClearRenderTargetView(rtv_.Get(), clearColor);

    // Compute aspect-ratio-preserving viewport
    float srcAspect = static_cast<float>(frame.width) / static_cast<float>(frame.height);
    float dstAspect = static_cast<float>(swapW_) / static_cast<float>(swapH_);
    if (dstAspect > srcAspect) {
        vpH_ = static_cast<float>(swapH_);
        vpW_ = vpH_ * srcAspect;
        vpX_ = (static_cast<float>(swapW_) - vpW_) * 0.5f;
        vpY_ = 0.0f;
    } else {
        vpW_ = static_cast<float>(swapW_);
        vpH_ = vpW_ / srcAspect;
        vpX_ = 0.0f;
        vpY_ = (static_cast<float>(swapH_) - vpH_) * 0.5f;
    }

    D3D11_VIEWPORT vp{};
    vp.TopLeftX = vpX_;
    vp.TopLeftY = vpY_;
    vp.Width = vpW_;
    vp.Height = vpH_;
    vp.MinDepth = 0.0f;
    vp.MaxDepth = 1.0f;

    ShaderConstants sc{};
    sc.uvOffsetX = static_cast<float>(frame.cropX) / static_cast<float>(texW);
    sc.uvOffsetY = static_cast<float>(frame.cropY) / static_cast<float>(texH);
    sc.uvScaleX = static_cast<float>(frame.width) / static_cast<float>(texW);
    sc.uvScaleY = static_cast<float>(frame.height) / static_cast<float>(texH);
    sc.texelX = 1.0f / static_cast<float>(texW);
    sc.texelY = 1.0f / static_cast<float>(texH);
    sc.sharpness = sharpness_.load();
    sc.pad = 0.0f;
    context_->UpdateSubresource(cb_.Get(), 0, nullptr, &sc, 0, 0);

    bool is1to1 = (frame.width == swapW_ && frame.height == swapH_);
    ID3D11RenderTargetView* rtvs[] = { rtv_.Get() };
    ID3D11ShaderResourceView* srvs[] = { srvY_.Get(), srvUV_.Get() };
    ID3D11SamplerState* samps[] = { sampler_.Get(), is1to1 ? pointSampler_.Get() : sampler_.Get() };
    ID3D11Buffer* cbs[] = { cb_.Get() };

    context_->OMSetRenderTargets(1, rtvs, nullptr);
    context_->RSSetViewports(1, &vp);
    context_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    context_->IASetInputLayout(nullptr);
    context_->VSSetShader(vs_.Get(), nullptr, 0);
    context_->VSSetConstantBuffers(0, 1, cbs);
    context_->PSSetShader(ps_.Get(), nullptr, 0);
    context_->PSSetConstantBuffers(0, 1, cbs);
    context_->PSSetShaderResources(0, 2, srvs);
    context_->PSSetSamplers(0, 2, samps);

    context_->Draw(3, 0);

    ID3D11ShaderResourceView* nullSrvs[2] = { nullptr, nullptr };
    context_->PSSetShaderResources(0, 2, nullSrvs);

    UINT presentFlags = allowTearing_ ? DXGI_PRESENT_ALLOW_TEARING : 0;
    HRESULT hr = swapChain_->Present(0, presentFlags);
    if (FAILED(hr)) {
        swapChain_->Present(0, 0);
    }
    return true;
}

bool D3D11Renderer::captureBackbufferToBmp(const std::string& bmpPath) {
    std::lock_guard<std::mutex> lk(mutex_);
    if (!device_ || !context_ || !swapChain_) return false;

    ComPtr<ID3D11Texture2D> backBuffer;
    if (FAILED(swapChain_->GetBuffer(0, IID_PPV_ARGS(&backBuffer)))) return false;

    D3D11_TEXTURE2D_DESC desc{};
    backBuffer->GetDesc(&desc);
    desc.Usage = D3D11_USAGE_STAGING;
    desc.BindFlags = 0;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    desc.MiscFlags = 0;

    ComPtr<ID3D11Texture2D> staging;
    if (FAILED(device_->CreateTexture2D(&desc, nullptr, &staging))) return false;
    context_->CopyResource(staging.Get(), backBuffer.Get());

    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (FAILED(context_->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped))) return false;
    bool ok = writeBgraToBmp24(bmpPath, static_cast<const uint8_t*>(mapped.pData), desc.Width, desc.Height, mapped.RowPitch);
    context_->Unmap(staging.Get(), 0);
    return ok;
}

bool D3D11Renderer::mapClientToNormalized(int clientX, int clientY, float& normX, float& normY) const {
    std::lock_guard<std::mutex> lk(mutex_);
    if (vpW_ <= 1.0f || vpH_ <= 1.0f) return false;
    float nx = (static_cast<float>(clientX) - vpX_) / vpW_;
    float ny = (static_cast<float>(clientY) - vpY_) / vpH_;
    normX = std::clamp(nx, 0.0f, 1.0f);
    normY = std::clamp(ny, 0.0f, 1.0f);
    return true;
}
