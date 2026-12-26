#pragma once
#include <d3d11.h>
#include <mfapi.h>
#include <mftransform.h>
#include <wrl/client.h>
#include <cstdint>
#include <functional>

using Microsoft::WRL::ComPtr;

struct DecodedFrame {
    // Either GPU NV12 texture (dxgiTexture != nullptr) OR CPU NV12 planes (cpuData != nullptr)
    ComPtr<ID3D11Texture2D> dxgiTexture;
    UINT subresourceIndex = 0;

    // CPU fallback buffer (contiguous NV12: Y plane height*stride, UV plane (height/2)*stride)
    const uint8_t* cpuData = nullptr;
    uint32_t cpuStride = 0;

    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t cropX = 0;
    uint32_t cropY = 0;
    uint32_t codedHeight = 0;
};

class H264Decoder {
public:
    H264Decoder();
    ~H264Decoder();

    bool initialize(IMFDXGIDeviceManager* dxgiManager, uint32_t width, uint32_t height, uint32_t fps);
    void shutdown();

    bool isHardwareAccelerated() const { return hwAccelerated_; }

    /// Feeds one Annex-B frame and invokes onDecoded for every produced frame (typically 1 immediately in low-latency mode).
    bool decode(const uint8_t* annexB, size_t size, uint64_t ptsUs, bool isKeyFrame,
                const std::function<void(const DecodedFrame&)>& onDecoded);

private:
    bool configureOutputType();
    void updateGeometryFromMediaType(IMFMediaType* type);
    bool drainOutputs(const std::function<void(const DecodedFrame&)>& onDecoded);

    bool mfStarted_ = false;
    bool hwAccelerated_ = false;
    bool gotFirstKeyframe_ = false;
    ComPtr<IMFTransform> mft_;
    uint32_t width_ = 0;
    uint32_t height_ = 0;
    uint32_t codedWidth_ = 0;
    uint32_t codedHeight_ = 0;
    uint32_t cropX_ = 0;
    uint32_t cropY_ = 0;
    uint32_t fps_ = 60;
    UINT32 outputSampleSize_ = 0;
    bool outputProvidesSamples_ = false;
};
