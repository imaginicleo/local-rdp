#pragma once
#include <d3d11.h>
#include <dxgi1_2.h>
#include <mfapi.h>
#include <wrl/client.h>
#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include "H264Decoder.h"

using Microsoft::WRL::ComPtr;

class D3D11Renderer {
public:
    D3D11Renderer();
    ~D3D11Renderer();

    bool initialize(HWND hwnd, uint32_t width, uint32_t height);
    /// Zero-copy WinUI 3 SwapChainPanel attachment via CreateSwapChainForComposition + ISwapChainPanelNative.
    bool initializeForComposition(void* swapChainPanelIUnknown, uint32_t width, uint32_t height, float scaleX = 1.0f, float scaleY = 1.0f);
    void setCompositionScale(float scaleX, float scaleY);
    void shutdown();

    void resizeSwapChain(uint32_t width, uint32_t height);
    bool renderFrame(const DecodedFrame& frame);
    bool captureBackbufferToBmp(const std::string& bmpPath);

    /// Sets Contrast Adaptive Sharpening (CAS) strength: 0.0 (off) .. 1.0 (max). Default 0.45 for crisp 150% HiDPI text.
    void setSharpness(float amount) { sharpness_.store(amount); }
    float sharpness() const { return sharpness_.load(); }

    bool mapClientToNormalized(int clientX, int clientY, float& normX, float& normY) const;
    IMFDXGIDeviceManager* dxgiDeviceManager() const { return dxgiManager_.Get(); }

private:
    bool createRenderTarget();
    bool createShaders();
    bool ensureVideoTexture(uint32_t texW, uint32_t texH, DXGI_FORMAT format, bool cpuWritable);

    mutable std::mutex mutex_;
    HWND hwnd_ = nullptr;
    uint32_t swapW_ = 0;
    uint32_t swapH_ = 0;
    bool allowTearing_ = false;

    ComPtr<ID3D11Device> device_;
    ComPtr<ID3D11DeviceContext> context_;
    ComPtr<IDXGISwapChain1> swapChain_;
    ComPtr<ID3D11RenderTargetView> rtv_;
    ComPtr<IMFDXGIDeviceManager> dxgiManager_;
    UINT resetToken_ = 0;

    ComPtr<ID3D11VertexShader> vs_;
    ComPtr<ID3D11PixelShader> ps_;
    ComPtr<ID3D11SamplerState> sampler_;
    ComPtr<ID3D11SamplerState> pointSampler_;
    ComPtr<ID3D11Buffer> cb_;
    std::atomic<float> sharpness_{0.45f};

    ComPtr<ID3D11Texture2D> nv12Tex_;
    ComPtr<ID3D11ShaderResourceView> srvY_;
    ComPtr<ID3D11ShaderResourceView> srvUV_;
    uint32_t nv12TexW_ = 0;
    uint32_t nv12TexH_ = 0;
    DXGI_FORMAT videoTexFormat_ = DXGI_FORMAT_UNKNOWN;
    bool nv12CpuWritable_ = false;

    // Last drawn viewport for accurate mouse coordinate mapping
    float vpX_ = 0.0f;
    float vpY_ = 0.0f;
    float vpW_ = 1.0f;
    float vpH_ = 1.0f;
};
