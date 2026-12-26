#pragma once
#include <audioclient.h>
#include <mmdeviceapi.h>
#include <wrl/client.h>
#include <atomic>
#include <cstdint>
#include <mutex>
#include <vector>

using Microsoft::WRL::ComPtr;

class AudioPlayer {
public:
    AudioPlayer();
    ~AudioPlayer();

    bool initialize(uint32_t sampleRate = 48000, uint16_t channels = 2, uint16_t bitsPerSample = 16);
    void shutdown();

    /// Feeds interleaved s16le PCM samples. Automatically drops excess backlog to stay low-latency.
    void pushPcm(const uint8_t* data, size_t bytes);

    bool isReady() const { return ready_.load(); }

private:
    std::mutex mutex_;
    std::atomic<bool> ready_{false};
    ComPtr<IMMDevice> device_;
    ComPtr<IAudioClient> audioClient_;
    ComPtr<IAudioRenderClient> renderClient_;
    UINT32 bufferFrames_ = 0;
    uint32_t blockAlign_ = 4;
    uint32_t sampleRate_ = 48000;
};
