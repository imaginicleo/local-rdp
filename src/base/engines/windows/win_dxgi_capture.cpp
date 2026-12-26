#include "win_dxgi_capture.h"
#include "pal_log.h"
#include <cstdio>

namespace lrdp::win {

DxgiScreenCapture::~DxgiScreenCapture() {
    shutdown();
}

void DxgiScreenCapture::shutdown() {
    vpOutView_.Reset();
    nv12Tex_.Reset();
    vpInView_.Reset();
    bgraStaging_.Reset();
    vp_.Reset();
    vpEnum_.Reset();
    videoContext_.Reset();
    videoDevice_.Reset();
    duplication_.Reset();
    output1_.Reset();
    dxgiManager_.Reset();
    context_.Reset();
    device_.Reset();
    width_ = 0;
    height_ = 0;
}

bool DxgiScreenCapture::initialize(uint32_t outputIndex) {
    shutdown();
    outputIndex_ = outputIndex;

    D3D_FEATURE_LEVEL levels[] = { D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0 };
    D3D_FEATURE_LEVEL chosen{};
    UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT | D3D11_CREATE_DEVICE_VIDEO_SUPPORT;

    HRESULT hr = D3D11CreateDevice(
        nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, flags,
        levels, static_cast<UINT>(std::size(levels)), D3D11_SDK_VERSION,
        &device_, &chosen, &context_
    );
    if (FAILED(hr) || !device_) {
        pal::logError("[DxgiCapture] D3D11CreateDevice failed");
        return false;
    }

    ComPtr<ID3D10Multithread> mt;
    if (SUCCEEDED(device_.As(&mt)) && mt) {
        mt->SetMultithreadProtected(TRUE);
    }

    hr = MFCreateDXGIDeviceManager(&resetToken_, &dxgiManager_);
    if (FAILED(hr) || !dxgiManager_) {
        pal::logError("[DxgiCapture] MFCreateDXGIDeviceManager failed");
        return false;
    }
    dxgiManager_->ResetDevice(device_.Get(), resetToken_);

    ComPtr<IDXGIDevice> dxgiDev;
    ComPtr<IDXGIAdapter> adapter;
    if (FAILED(device_.As(&dxgiDev)) || FAILED(dxgiDev->GetAdapter(&adapter))) {
        return false;
    }

    ComPtr<IDXGIOutput> output;
    if (FAILED(adapter->EnumOutputs(outputIndex_, &output)) || !output) {
        // Fallback to primary output 0
        outputIndex_ = 0;
        if (FAILED(adapter->EnumOutputs(0, &output)) || !output) {
            pal::logError("[DxgiCapture] EnumOutputs failed");
            return false;
        }
    }

    DXGI_OUTPUT_DESC desc{};
    output->GetDesc(&desc);
    desktopRect_ = desc.DesktopCoordinates;
    width_ = static_cast<uint32_t>(desktopRect_.right - desktopRect_.left) & ~1U;
    height_ = static_cast<uint32_t>(desktopRect_.bottom - desktopRect_.top) & ~1U;

    if (FAILED(output.As(&output1_)) || !output1_) {
        pal::logError("[DxgiCapture] QueryInterface(IDXGIOutput1) failed");
        return false;
    }

    if (!recreateDuplication()) return false;
    if (!initVideoProcessor()) return false;

    pal::logInfo("[DxgiCapture] initialized output=" + std::to_string(outputIndex_) +
                 " " + std::to_string(width_) + "x" + std::to_string(height_));
    return true;
}

bool DxgiScreenCapture::recreateDuplication() {
    duplication_.Reset();
    if (!output1_ || !device_) return false;
    HRESULT hr = output1_->DuplicateOutput(device_.Get(), &duplication_);
    if (FAILED(hr) || !duplication_) {
        char buf[96];
        snprintf(buf, sizeof(buf), "[DxgiCapture] DuplicateOutput failed hr=0x%08lx", hr);
        pal::logError(buf);
        return false;
    }
    return true;
}

bool DxgiScreenCapture::initVideoProcessor() {
    if (FAILED(device_.As(&videoDevice_)) || FAILED(context_.As(&videoContext_))) {
        pal::logError("[DxgiCapture] D3D11VideoDevice/Context not available");
        return false;
    }

    D3D11_VIDEO_PROCESSOR_CONTENT_DESC cd{};
    cd.InputFrameFormat = D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE;
    cd.InputWidth = width_;
    cd.InputHeight = height_;
    cd.OutputWidth = width_;
    cd.OutputHeight = height_;
    cd.Usage = D3D11_VIDEO_USAGE_PLAYBACK_NORMAL;

    if (FAILED(videoDevice_->CreateVideoProcessorEnumerator(&cd, &vpEnum_))) return false;
    if (FAILED(videoDevice_->CreateVideoProcessor(vpEnum_.Get(), 0, &vp_))) return false;

    // Input BGRA texture (copy target from Desktop Duplication)
    D3D11_TEXTURE2D_DESC td{};
    td.Width = width_;
    td.Height = height_;
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    if (FAILED(device_->CreateTexture2D(&td, nullptr, &bgraStaging_))) return false;

    D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC ivd{};
    ivd.ViewDimension = D3D11_VPIV_DIMENSION_TEXTURE2D;
    if (FAILED(videoDevice_->CreateVideoProcessorInputView(bgraStaging_.Get(), vpEnum_.Get(), &ivd, &vpInView_))) {
        return false;
    }

    // Output NV12 texture for hardware NVENC zero-copy input
    D3D11_TEXTURE2D_DESC nvd{};
    nvd.Width = width_;
    nvd.Height = height_;
    nvd.MipLevels = 1;
    nvd.ArraySize = 1;
    nvd.Format = DXGI_FORMAT_NV12;
    nvd.SampleDesc.Count = 1;
    nvd.Usage = D3D11_USAGE_DEFAULT;
    nvd.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    if (FAILED(device_->CreateTexture2D(&nvd, nullptr, &nv12Tex_))) return false;

    D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC ovd{};
    ovd.ViewDimension = D3D11_VPOV_DIMENSION_TEXTURE2D;
    if (FAILED(videoDevice_->CreateVideoProcessorOutputView(nv12Tex_.Get(), vpEnum_.Get(), &ovd, &vpOutView_))) {
        return false;
    }

    // BT.709 video range output for standard NV12 encoding
    D3D11_VIDEO_PROCESSOR_COLOR_SPACE outCs{};
    outCs.YCbCr_Matrix = 1; // BT.709
    outCs.Nominal_Range = 1; // 16..235
    videoContext_->VideoProcessorSetOutputColorSpace(vp_.Get(), &outCs);
    return true;
}

bool DxgiScreenCapture::acquireNv12Frame(uint32_t timeoutMs, ComPtr<ID3D11Texture2D>& nv12Out, bool& accessLost) {
    accessLost = false;
    if (!duplication_) return false;

    DXGI_OUTDUPL_FRAME_INFO info{};
    ComPtr<IDXGIResource> res;
    HRESULT hr = duplication_->AcquireNextFrame(timeoutMs, &info, &res);
    if (hr == DXGI_ERROR_WAIT_TIMEOUT) {
        return false;
    }
    if (hr == DXGI_ERROR_ACCESS_LOST || hr == DXGI_ERROR_INVALID_CALL) {
        accessLost = true;
        return false;
    }
    if (FAILED(hr) || !res) {
        return false;
    }

    ComPtr<ID3D11Texture2D> desktopTex;
    bool ok = false;
    if (SUCCEEDED(res.As(&desktopTex)) && desktopTex) {
        D3D11_BOX box{ 0, 0, 0, width_, height_, 1 };
        context_->CopySubresourceRegion(bgraStaging_.Get(), 0, 0, 0, 0, desktopTex.Get(), 0, &box);

        D3D11_VIDEO_PROCESSOR_STREAM stream{};
        stream.Enable = TRUE;
        stream.pInputSurface = vpInView_.Get();
        if (SUCCEEDED(videoContext_->VideoProcessorBlt(vp_.Get(), vpOutView_.Get(), 0, 1, &stream))) {
            nv12Out = nv12Tex_;
            ok = true;
        }
    }

    duplication_->ReleaseFrame();
    return ok;
}

} // namespace lrdp::win
