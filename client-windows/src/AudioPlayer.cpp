#include "AudioPlayer.h"
#include <algorithm>
#include <cstdio>
#include <cstring>

AudioPlayer::AudioPlayer() = default;

AudioPlayer::~AudioPlayer() {
    shutdown();
}

void AudioPlayer::shutdown() {
    std::lock_guard<std::mutex> lk(mutex_);
    ready_.store(false);
    if (audioClient_) {
        audioClient_->Stop();
    }
    renderClient_.Reset();
    audioClient_.Reset();
    device_.Reset();
    bufferFrames_ = 0;
}

bool AudioPlayer::initialize(uint32_t sampleRate, uint16_t channels, uint16_t bitsPerSample) {
    shutdown();
    std::lock_guard<std::mutex> lk(mutex_);

    ComPtr<IMMDeviceEnumerator> enumerator;
    HRESULT hr = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&enumerator));
    if (FAILED(hr) || !enumerator) {
        fprintf(stderr, "[AudioPlayer] CoCreateInstance(MMDeviceEnumerator) failed hr=0x%08lx\n", hr);
        return false;
    }

    hr = enumerator->GetDefaultAudioEndpoint(eRender, eConsole, &device_);
    if (FAILED(hr) || !device_) {
        fprintf(stderr, "[AudioPlayer] GetDefaultAudioEndpoint failed hr=0x%08lx\n", hr);
        return false;
    }

    hr = device_->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(audioClient_.GetAddressOf()));
    if (FAILED(hr) || !audioClient_) {
        fprintf(stderr, "[AudioPlayer] Activate(IAudioClient) failed hr=0x%08lx\n", hr);
        return false;
    }

    WAVEFORMATEX wf{};
    wf.wFormatTag = WAVE_FORMAT_PCM;
    wf.nChannels = channels;
    wf.nSamplesPerSec = sampleRate;
    wf.wBitsPerSample = bitsPerSample;
    wf.nBlockAlign = static_cast<WORD>(channels * (bitsPerSample / 8));
    wf.nAvgBytesPerSec = sampleRate * wf.nBlockAlign;
    wf.cbSize = 0;

    blockAlign_ = wf.nBlockAlign;
    sampleRate_ = sampleRate;

    // 45ms shared buffer with automatic OS resampling/conversion if endpoint differs
    REFERENCE_TIME hnsBufferDuration = 450000; // 45 ms in 100ns units
    DWORD streamFlags = AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY;
    hr = audioClient_->Initialize(AUDCLNT_SHAREMODE_SHARED, streamFlags, hnsBufferDuration, 0, &wf, nullptr);
    if (FAILED(hr)) {
        fprintf(stderr, "[AudioPlayer] IAudioClient::Initialize failed hr=0x%08lx\n", hr);
        return false;
    }

    hr = audioClient_->GetBufferSize(&bufferFrames_);
    if (FAILED(hr) || bufferFrames_ == 0) return false;

    hr = audioClient_->GetService(IID_PPV_ARGS(&renderClient_));
    if (FAILED(hr) || !renderClient_) return false;

    hr = audioClient_->Start();
    if (FAILED(hr)) return false;

    ready_.store(true);
    printf("[AudioPlayer] WASAPI ready %uHz %uch %u-bit (buf=%u frames)\n",
           sampleRate, channels, bitsPerSample, bufferFrames_);
    return true;
}

void AudioPlayer::pushPcm(const uint8_t* data, size_t bytes) {
    if (!ready_.load() || !data || bytes < blockAlign_) return;
    std::lock_guard<std::mutex> lk(mutex_);
    if (!audioClient_ || !renderClient_ || bufferFrames_ == 0) return;

    UINT32 padding = 0;
    if (FAILED(audioClient_->GetCurrentPadding(&padding))) return;

    UINT32 availFrames = (bufferFrames_ > padding) ? (bufferFrames_ - padding) : 0;
    UINT32 inFrames = static_cast<UINT32>(bytes / blockAlign_);
    if (inFrames == 0) return;

    // If incoming chunk doesn't fit, trim to latest frames to keep audio-video latency tight
    const uint8_t* src = data;
    if (inFrames > availFrames) {
        if (availFrames == 0) return;
        size_t skipFrames = inFrames - availFrames;
        src += skipFrames * blockAlign_;
        inFrames = availFrames;
    }

    BYTE* dst = nullptr;
    HRESULT hr = renderClient_->GetBuffer(inFrames, &dst);
    if (SUCCEEDED(hr) && dst) {
        memcpy(dst, src, static_cast<size_t>(inFrames) * blockAlign_);
        renderClient_->ReleaseBuffer(inFrames, 0);
    }
}
