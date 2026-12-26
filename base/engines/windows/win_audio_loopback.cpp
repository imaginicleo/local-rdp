#include "win_audio_loopback.h"
#include "pal_log.h"
#include <vector>

namespace lrdp::win {

WasapiLoopbackCapture::~WasapiLoopbackCapture() {
    stop();
}

bool WasapiLoopbackCapture::start(PcmCallback onPcm) {
    stop();
    onPcm_ = std::move(onPcm);
    running_.store(true);
    thread_ = std::thread(&WasapiLoopbackCapture::captureLoop, this);
    return true;
}

void WasapiLoopbackCapture::stop() {
    running_.store(false);
    if (thread_.joinable()) {
        thread_.join();
    }
}

void WasapiLoopbackCapture::captureLoop() {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);

    ComPtr<IMMDeviceEnumerator> enumerator;
    ComPtr<IMMDevice> device;
    ComPtr<IAudioClient> audioClient;
    ComPtr<IAudioCaptureClient> captureClient;

    HRESULT hr = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&enumerator));
    if (FAILED(hr) || !enumerator) { CoUninitialize(); return; }
    hr = enumerator->GetDefaultAudioEndpoint(eRender, eConsole, &device);
    if (FAILED(hr) || !device) { CoUninitialize(); return; }
    hr = device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(audioClient.GetAddressOf()));
    if (FAILED(hr) || !audioClient) { CoUninitialize(); return; }

    WAVEFORMATEX wf{};
    wf.wFormatTag = WAVE_FORMAT_PCM;
    wf.nChannels = 2;
    wf.nSamplesPerSec = 48000;
    wf.wBitsPerSample = 16;
    wf.nBlockAlign = 4;
    wf.nAvgBytesPerSec = 48000 * 4;

    DWORD flags = AUDCLNT_STREAMFLAGS_LOOPBACK | AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY;
    hr = audioClient->Initialize(AUDCLNT_SHAREMODE_SHARED, flags, 300000, 0, &wf, nullptr);
    if (FAILED(hr)) {
        pal::logWarn("[WasapiLoopback] Initialize failed");
        CoUninitialize();
        return;
    }

    hr = audioClient->GetService(IID_PPV_ARGS(&captureClient));
    if (FAILED(hr) || !captureClient) { CoUninitialize(); return; }

    audioClient->Start();
    pal::logInfo("[WasapiLoopback] started 48kHz stereo 16-bit PCM loopback");

    std::vector<uint8_t> silence;
    while (running_.load()) {
        UINT32 packetLen = 0;
        if (FAILED(captureClient->GetNextPacketSize(&packetLen))) break;
        if (packetLen == 0) {
            Sleep(5);
            continue;
        }
        while (packetLen > 0 && running_.load()) {
            BYTE* data = nullptr;
            UINT32 numFrames = 0;
            DWORD bufFlags = 0;
            if (FAILED(captureClient->GetBuffer(&data, &numFrames, &bufFlags, nullptr, nullptr))) break;

            size_t bytes = static_cast<size_t>(numFrames) * wf.nBlockAlign;
            if (bytes > 0 && onPcm_) {
                if (bufFlags & AUDCLNT_BUFFERFLAGS_SILENT) {
                    // Don't flood network with silence when idle
                } else if (data) {
                    onPcm_(data, bytes);
                }
            }
            captureClient->ReleaseBuffer(numFrames);
            if (FAILED(captureClient->GetNextPacketSize(&packetLen))) break;
        }
    }

    audioClient->Stop();
    CoUninitialize();
}

} // namespace lrdp::win
