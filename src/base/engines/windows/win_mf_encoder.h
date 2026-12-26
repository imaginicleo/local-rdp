#pragma once
#include <d3d11.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mftransform.h>
#include <wrl/client.h>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <mutex>
#include <thread>
#include <vector>
#include "local_rdp_proto.h"

using Microsoft::WRL::ComPtr;

namespace lrdp::win {

struct EncodedPacket {
    const uint8_t* data = nullptr;
    size_t size = 0;
    uint64_t captureTimeUs = 0;
    uint64_t encodeTimeUs = 0;
    bool isKeyFrame = false;
    LrdpCodec codec = LRDP_CODEC_HEVC;
};

/// Zero-copy Media Foundation Hardware Video Encoder (NVIDIA NVENC HEVC / H.264 via D3D11 DXVA).
class WinMfHardwareEncoder {
public:
    using OutputCallback = std::function<void(const EncodedPacket&)>;

    WinMfHardwareEncoder() = default;
    ~WinMfHardwareEncoder();

    bool initialize(ID3D11Device* device,
                    IMFDXGIDeviceManager* dxgiManager,
                    uint32_t width,
                    uint32_t height,
                    uint32_t fps,
                    uint32_t bitrateBps,
                    LrdpCodec preferredCodec,
                    OutputCallback onOutput);
    void shutdown();

    void requestKeyframe() { forceKeyframe_.store(true); }

    /// Submits a D3D11 NV12 texture for encoding. Drops stale unconsumed frame if encoder is busy.
    bool encodeNv12Texture(ID3D11Texture2D* nv12Tex, uint64_t captureTimeUs);

    LrdpCodec activeCodec() const { return activeCodec_; }
    bool isHardware() const { return isHardware_; }

private:
    bool tryCreateCodec(LrdpCodec codec,
                        ID3D11Device* device,
                        IMFDXGIDeviceManager* dxgiManager,
                        uint32_t width,
                        uint32_t height,
                        uint32_t fps,
                        uint32_t bitrateBps);
    void asyncEventLoop();
    void drainOneOutput();
    ComPtr<IMFSample> createSampleFromTexture(ID3D11Texture2D* tex, uint64_t captureTimeUs);

    bool mfStarted_ = false;
    bool isAsync_ = false;
    bool isHardware_ = false;
    bool outputProvidesSamples_ = false;
    UINT32 outputSampleSize_ = 0;

    uint32_t width_ = 0;
    uint32_t height_ = 0;
    uint32_t fps_ = 60;
    LrdpCodec activeCodec_ = LRDP_CODEC_HEVC;
    OutputCallback onOutput_;

    ComPtr<ID3D11Device> device_;
    ComPtr<ID3D11DeviceContext> context_;
    ComPtr<ID3D11Texture2D> inputCopyTex_;
    ComPtr<IMFTransform> mft_;
    ComPtr<IMFMediaEventGenerator> eventGen_;

    std::atomic<bool> running_{false};
    std::atomic<bool> forceKeyframe_{true};
    std::mutex pendingMutex_;
    std::condition_variable pendingCv_;
    ComPtr<IMFSample> pendingSample_;
    std::thread asyncThread_;
};

} // namespace lrdp::win
