#pragma once
#include <d3d11.h>
#include <dxgi1_2.h>
#include <mfapi.h>
#include <wrl/client.h>
#include <cstdint>

using Microsoft::WRL::ComPtr;

namespace lrdp::win {

/// Zero-copy DXGI Desktop Duplication capturer with D3D11 VideoProcessor BGRA -> NV12 GPU conversion.
class DxgiScreenCapture {
public:
    DxgiScreenCapture() = default;
    ~DxgiScreenCapture();

    bool initialize(uint32_t outputIndex = 0);
    void shutdown();

    /// Acquires the next desktop frame (timeoutMs) and converts BGRA -> NV12 in VRAM.
    /// Returns true if a new frame was captured into nv12Out; false on timeout (no screen change).
    bool acquireNv12Frame(uint32_t timeoutMs, ComPtr<ID3D11Texture2D>& nv12Out, bool& accessLost);

    bool recreateDuplication();

    uint32_t width() const { return width_; }
    uint32_t height() const { return height_; }
    RECT desktopRect() const { return desktopRect_; }
    ID3D11Device* device() const { return device_.Get(); }
    ID3D11DeviceContext* context() const { return context_.Get(); }
    IMFDXGIDeviceManager* dxgiManager() const { return dxgiManager_.Get(); }

private:
    bool initVideoProcessor();

    uint32_t outputIndex_ = 0;
    uint32_t width_ = 0;
    uint32_t height_ = 0;
    RECT desktopRect_{ 0, 0, 1920, 1080 };

    ComPtr<ID3D11Device> device_;
    ComPtr<ID3D11DeviceContext> context_;
    ComPtr<IMFDXGIDeviceManager> dxgiManager_;
    UINT resetToken_ = 0;

    ComPtr<IDXGIOutput1> output1_;
    ComPtr<IDXGIOutputDuplication> duplication_;

    ComPtr<ID3D11VideoDevice> videoDevice_;
    ComPtr<ID3D11VideoContext> videoContext_;
    ComPtr<ID3D11VideoProcessorEnumerator> vpEnum_;
    ComPtr<ID3D11VideoProcessor> vp_;
    ComPtr<ID3D11Texture2D> bgraStaging_;
    ComPtr<ID3D11VideoProcessorInputView> vpInView_;
    ComPtr<ID3D11Texture2D> nv12Tex_;
    ComPtr<ID3D11VideoProcessorOutputView> vpOutView_;
};

} // namespace lrdp::win
