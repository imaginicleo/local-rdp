#pragma once
#include <d3d11.h>
#include <dxgi1_2.h>
#include <mfapi.h>
#include <wrl/client.h>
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
    void shutdown();

    void resizeSwapChain(uint32_t width, uint32_t height);
    bool renderFrame(const DecodedFrame& frame);
    bool captureBackbufferToBmp(const std::string& bmpPath);

    bool mapClientToNormalized(int clientX, int clientY, float& normX, float& normY) const;
    IMFDXGIDeviceManager* dxgiDeviceManager() const { return dxgiManager_.Get(); }

private:
    bool createRenderTarget();
    bool createShaders();
    bool ensureNv12Texture(uint32_t texW, uint32_t texH, bool cpuWritable);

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
    ComPtr<ID3D11Buffer> cb_;

    ComPtr<ID3D11Texture2D> nv12Tex_;
    ComPtr<ID3D11ShaderResourceView> srvY_;
    ComPtr<ID3D11ShaderResourceView> srvUV_;
    uint32_t nv12TexW_ = 0;
    uint32_t nv12TexH_ = 0;
    bool nv12CpuWritable_ = false;

    // Last drawn viewport for accurate mouse coordinate mapping
    float vpX_ = 0.0f;
    float vpY_ = 0.0f;
    float vpW_ = 1.0f;
    float vpH_ = 1.0f;
};
