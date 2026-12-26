#pragma once
#include <audioclient.h>
#include <mmdeviceapi.h>
#include <wrl/client.h>
#include <atomic>
#include <cstdint>
#include <functional>
#include <thread>

using Microsoft::WRL::ComPtr;

namespace lrdp::win {

/// Captures Windows system audio (48kHz stereo 16-bit PCM) via WASAPI Loopback.
class WasapiLoopbackCapture {
public:
    using PcmCallback = std::function<void(const uint8_t* pcm, size_t bytes)>;

    WasapiLoopbackCapture() = default;
    ~WasapiLoopbackCapture();

    bool start(PcmCallback onPcm);
    void stop();
    bool isRunning() const { return running_.load(); }

private:
    void captureLoop();

    std::atomic<bool> running_{false};
    PcmCallback onPcm_;
    std::thread thread_;
};

} // namespace lrdp::win
