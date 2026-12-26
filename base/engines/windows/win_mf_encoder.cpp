#include "win_mf_encoder.h"
#include "pal_log.h"
#include "pal_time.h"
#include <strmif.h>
#include <codecapi.h>
#include <mferror.h>
#include <cstdio>
#include <cstring>

namespace lrdp::win {

WinMfHardwareEncoder::~WinMfHardwareEncoder() {
    shutdown();
}

void WinMfHardwareEncoder::shutdown() {
    running_.store(false);
    pendingCv_.notify_all();
    if (mft_) {
        mft_->ProcessMessage(MFT_MESSAGE_NOTIFY_END_OF_STREAM, 0);
        mft_->ProcessMessage(MFT_MESSAGE_COMMAND_FLUSH, 0);
        ComPtr<IMFShutdown> mfShut;
        if (SUCCEEDED(mft_.As(&mfShut)) && mfShut) {
            mfShut->Shutdown();
        }
    }
    if (asyncThread_.joinable()) {
        asyncThread_.join();
    }
    {
        std::lock_guard<std::mutex> lk(pendingMutex_);
        pendingSample_.Reset();
    }
    eventGen_.Reset();
    mft_.Reset();
    inputCopyTex_.Reset();
    context_.Reset();
    device_.Reset();
    if (mfStarted_) {
        MFShutdown();
        mfStarted_ = false;
    }
    isAsync_ = false;
    isHardware_ = false;
}

bool WinMfHardwareEncoder::initialize(ID3D11Device* device,
                                      IMFDXGIDeviceManager* dxgiManager,
                                      uint32_t width,
                                      uint32_t height,
                                      uint32_t fps,
                                      uint32_t bitrateBps,
                                      LrdpCodec preferredCodec,
                                      OutputCallback onOutput) {
    shutdown();
    onOutput_ = std::move(onOutput);
    if (!device || !dxgiManager || width == 0 || height == 0) return false;

    if (FAILED(MFStartup(MF_VERSION, MFSTARTUP_NOSOCKET))) return false;
    mfStarted_ = true;

    // Try preferred codec first (HEVC -> H.264 fallback)
    LrdpCodec order[2] = {
        (preferredCodec == LRDP_CODEC_H264) ? LRDP_CODEC_H264 : LRDP_CODEC_HEVC,
        (preferredCodec == LRDP_CODEC_H264) ? LRDP_CODEC_HEVC : LRDP_CODEC_H264
    };
    for (LrdpCodec c : order) {
        if (tryCreateCodec(c, device, dxgiManager, width, height, fps, bitrateBps)) {
            running_.store(true);
            forceKeyframe_.store(true);
            if (isAsync_) {
                asyncThread_ = std::thread(&WinMfHardwareEncoder::asyncEventLoop, this);
            }
            pal::logInfo(std::string("[WinMfEncoder] ready codec=") +
                         (activeCodec_ == LRDP_CODEC_HEVC ? "HEVC" : "H.264") +
                         " " + std::to_string(width_) + "x" + std::to_string(height_) +
                         "@" + std::to_string(fps_) + "fps " +
                         std::to_string(bitrateBps / 1000000U) + "Mbps async=" +
                         (isAsync_ ? "YES" : "NO"));
            return true;
        }
    }
    pal::logError("[WinMfEncoder] failed to initialize any hardware video encoder");
    shutdown();
    return false;
}

bool WinMfHardwareEncoder::tryCreateCodec(LrdpCodec codec,
                                          ID3D11Device* device,
                                          IMFDXGIDeviceManager* dxgiManager,
                                          uint32_t width,
                                          uint32_t height,
                                          uint32_t fps,
                                          uint32_t bitrateBps) {
    mft_.Reset();
    eventGen_.Reset();

    const GUID outSub = (codec == LRDP_CODEC_HEVC) ? MFVideoFormat_HEVC : MFVideoFormat_H264;
    MFT_REGISTER_TYPE_INFO inInfo{ MFMediaType_Video, MFVideoFormat_NV12 };
    MFT_REGISTER_TYPE_INFO outInfo{ MFMediaType_Video, outSub };

    IMFActivate** activates = nullptr;
    UINT32 count = 0;
    HRESULT hr = MFTEnumEx(MFT_CATEGORY_VIDEO_ENCODER,
                           MFT_ENUM_FLAG_HARDWARE | MFT_ENUM_FLAG_ASYNCMFT | MFT_ENUM_FLAG_SYNCMFT | MFT_ENUM_FLAG_SORTANDFILTER,
                           &inInfo, &outInfo, &activates, &count);
    if (FAILED(hr) || count == 0 || !activates) return false;

    bool found = false;
    for (UINT32 i = 0; i < count && !found; ++i) {
        mft_.Reset();
        eventGen_.Reset();
        isAsync_ = false;
        isHardware_ = false;

        ComPtr<IMFTransform> cand;
        if (FAILED(activates[i]->ActivateObject(IID_PPV_ARGS(&cand))) || !cand) {
            continue;
        }

        // Check friendly name for diagnostic logging
        std::string mftName = "HW-MFT#" + std::to_string(i);
        WCHAR* wname = nullptr;
        UINT32 wlen = 0;
        if (SUCCEEDED(activates[i]->GetAllocatedString(MFT_FRIENDLY_NAME_Attribute, &wname, &wlen)) && wname) {
            int u8len = WideCharToMultiByte(CP_UTF8, 0, wname, -1, nullptr, 0, nullptr, nullptr);
            if (u8len > 1) {
                mftName.assign(static_cast<size_t>(u8len - 1), '\0');
                WideCharToMultiByte(CP_UTF8, 0, wname, -1, mftName.data(), u8len, nullptr, nullptr);
            }
            CoTaskMemFree(wname);
        }

        ComPtr<IMFAttributes> attrs;
        if (SUCCEEDED(cand->GetAttributes(&attrs)) && attrs) {
            UINT32 asyncFlag = 0;
            if (SUCCEEDED(attrs->GetUINT32(MF_TRANSFORM_ASYNC, &asyncFlag)) && asyncFlag) {
                attrs->SetUINT32(MF_TRANSFORM_ASYNC_UNLOCK, TRUE);
                isAsync_ = true;
                cand.As(&eventGen_);
            }
            attrs->SetUINT32(MF_LOW_LATENCY, TRUE);
        }

        // Bind D3D11 device manager — skips MFTs belonging to other GPUs (e.g. AMD iGPU vs NVIDIA RTX 5080)
        hr = cand->ProcessMessage(MFT_MESSAGE_SET_D3D_MANAGER, reinterpret_cast<ULONG_PTR>(dxgiManager));
        if (FAILED(hr)) {
            continue;
        }

        // Configure low-latency CBR & 0 B-frames via ICodecAPI
        ComPtr<ICodecAPI> api;
        if (SUCCEEDED(cand.As(&api)) && api) {
            VARIANT v{};
            v.vt = VT_BOOL; v.boolVal = VARIANT_TRUE;
            api->SetValue(&CODECAPI_AVLowLatencyMode, &v);
            v.vt = VT_UI4; v.ulVal = eAVEncCommonRateControlMode_CBR;
            api->SetValue(&CODECAPI_AVEncCommonRateControlMode, &v);
            v.vt = VT_UI4; v.ulVal = bitrateBps;
            api->SetValue(&CODECAPI_AVEncCommonMeanBitRate, &v);
            v.vt = VT_UI4; v.ulVal = 0;
            api->SetValue(&CODECAPI_AVEncMPVDefaultBPictureCount, &v);
            v.vt = VT_UI4; v.ulVal = fps * 2;
            api->SetValue(&CODECAPI_AVEncMPVGOPSize, &v);
        }

        // MF Encoders MUST set OutputType FIRST, then InputType
        ComPtr<IMFMediaType> outType;
        if (FAILED(MFCreateMediaType(&outType))) continue;
        outType->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
        outType->SetGUID(MF_MT_SUBTYPE, outSub);
        outType->SetUINT32(MF_MT_AVG_BITRATE, bitrateBps);
        outType->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
        MFSetAttributeSize(outType.Get(), MF_MT_FRAME_SIZE, width, height);
        MFSetAttributeRatio(outType.Get(), MF_MT_FRAME_RATE, fps, 1);
        MFSetAttributeRatio(outType.Get(), MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
        if (FAILED(cand->SetOutputType(0, outType.Get(), 0))) continue;

        ComPtr<IMFMediaType> inType;
        if (FAILED(MFCreateMediaType(&inType))) continue;
        inType->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
        inType->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12);
        inType->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
        MFSetAttributeSize(inType.Get(), MF_MT_FRAME_SIZE, width, height);
        MFSetAttributeRatio(inType.Get(), MF_MT_FRAME_RATE, fps, 1);
        MFSetAttributeRatio(inType.Get(), MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
        if (FAILED(cand->SetInputType(0, inType.Get(), 0))) continue;

        MFT_OUTPUT_STREAM_INFO osi{};
        if (SUCCEEDED(cand->GetOutputStreamInfo(0, &osi))) {
            outputSampleSize_ = osi.cbSize;
            outputProvidesSamples_ = ((osi.dwFlags & (MFT_OUTPUT_STREAM_PROVIDES_SAMPLES | MFT_OUTPUT_STREAM_CAN_PROVIDE_SAMPLES)) != 0);
        }
        if (FAILED(cand->ProcessMessage(MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0))) continue;
        cand->ProcessMessage(MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0);

        mft_ = cand;
        isHardware_ = true;
        found = true;
        pal::logInfo("[WinMfEncoder] selected hardware MFT: " + mftName);
    }

    for (UINT32 i = 0; i < count; ++i) activates[i]->Release();
    CoTaskMemFree(activates);
    if (!found || !mft_) return false;

    device_ = device;
    device_->GetImmediateContext(&context_);
    width_ = width;
    height_ = height;
    fps_ = fps;
    activeCodec_ = codec;
    return true;
}

ComPtr<IMFSample> WinMfHardwareEncoder::createSampleFromTexture(ID3D11Texture2D* tex, uint64_t captureTimeUs) {
    if (!tex || !device_ || !context_) return nullptr;

    // Create a fresh GPU texture for this sample so DXGI capture can immediately reuse its own target
    D3D11_TEXTURE2D_DESC td{};
    tex->GetDesc(&td);
    td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    td.MiscFlags = 0;

    ComPtr<ID3D11Texture2D> sampleTex;
    if (FAILED(device_->CreateTexture2D(&td, nullptr, &sampleTex))) return nullptr;
    context_->CopyResource(sampleTex.Get(), tex);

    ComPtr<IMFMediaBuffer> buf;
    if (FAILED(MFCreateDXGISurfaceBuffer(__uuidof(ID3D11Texture2D), sampleTex.Get(), 0, FALSE, &buf))) {
        return nullptr;
    }
    ComPtr<IMF2DBuffer> buf2d;
    if (SUCCEEDED(buf.As(&buf2d)) && buf2d) {
        DWORD len = 0;
        if (SUCCEEDED(buf2d->GetContiguousLength(&len))) {
            buf->SetCurrentLength(len);
        }
    }

    ComPtr<IMFSample> sample;
    if (FAILED(MFCreateSample(&sample))) return nullptr;
    sample->AddBuffer(buf.Get());
    sample->SetSampleTime(static_cast<LONGLONG>(captureTimeUs * 10ULL));
    sample->SetSampleDuration(static_cast<LONGLONG>(10000000ULL / (fps_ ? fps_ : 60)));
    return sample;
}

bool WinMfHardwareEncoder::encodeNv12Texture(ID3D11Texture2D* nv12Tex, uint64_t captureTimeUs) {
    if (!running_.load() || !mft_ || !nv12Tex) return false;

    auto sample = createSampleFromTexture(nv12Tex, captureTimeUs);
    if (!sample) return false;

    if (isAsync_) {
        {
            std::lock_guard<std::mutex> lk(pendingMutex_);
            pendingSample_ = sample; // Replace stale unconsumed frame to keep latency minimal
        }
        pendingCv_.notify_one();
        return true;
    }

    if (forceKeyframe_.exchange(false)) {
        ComPtr<ICodecAPI> api;
        if (SUCCEEDED(mft_.As(&api)) && api) {
            VARIANT v{}; v.vt = VT_UI4; v.ulVal = 1;
            api->SetValue(&CODECAPI_AVEncVideoForceKeyFrame, &v);
        }
    }
    HRESULT hr = mft_->ProcessInput(0, sample.Get(), 0);
    if (FAILED(hr)) return false;
    drainOneOutput();
    return true;
}

void WinMfHardwareEncoder::asyncEventLoop() {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    while (running_.load() && eventGen_) {
        ComPtr<IMFMediaEvent> ev;
        HRESULT hr = eventGen_->GetEvent(MF_EVENT_FLAG_NO_WAIT, &ev);
        if (hr == MF_E_NO_EVENTS_AVAILABLE) {
            Sleep(1);
            continue;
        }
        if (FAILED(hr) || !ev) break;

        MediaEventType met = MEUnknown;
        ev->GetType(&met);

        if (met == METransformNeedInput) {
            ComPtr<IMFSample> sample;
            {
                std::unique_lock<std::mutex> lk(pendingMutex_);
                while (running_.load() && !pendingSample_) {
                    pendingCv_.wait_for(lk, std::chrono::milliseconds(50));
                }
                if (!running_.load()) break;
                sample = std::move(pendingSample_);
            }
            if (sample) {
                if (forceKeyframe_.exchange(false)) {
                    ComPtr<ICodecAPI> api;
                    if (SUCCEEDED(mft_.As(&api)) && api) {
                        VARIANT v{}; v.vt = VT_UI4; v.ulVal = 1;
                        api->SetValue(&CODECAPI_AVEncVideoForceKeyFrame, &v);
                    }
                }
                HRESULT phr = mft_->ProcessInput(0, sample.Get(), 0);
                if (FAILED(phr)) {
                    char buf[96];
                    snprintf(buf, sizeof(buf), "[WinMfEncoder] ProcessInput failed hr=0x%08lx", phr);
                    pal::logWarn(buf);
                }
            }
        } else if (met == METransformHaveOutput) {
            drainOneOutput();
        }
    }
    CoUninitialize();
}

void WinMfHardwareEncoder::drainOneOutput() {
    MFT_OUTPUT_DATA_BUFFER outData{};
    outData.dwStreamID = 0;

    ComPtr<IMFSample> allocSample;
    if (!outputProvidesSamples_) {
        if (FAILED(MFCreateSample(&allocSample))) return;
        ComPtr<IMFMediaBuffer> buf;
        DWORD sz = outputSampleSize_ ? outputSampleSize_ : (4 * 1024 * 1024);
        if (FAILED(MFCreateMemoryBuffer(sz, &buf))) return;
        allocSample->AddBuffer(buf.Get());
        outData.pSample = allocSample.Get();
    }

    DWORD status = 0;
    HRESULT hr = mft_->ProcessOutput(0, 1, &outData, &status);
    if (outData.pEvents) {
        outData.pEvents->Release();
        outData.pEvents = nullptr;
    }
    if (FAILED(hr)) return;

    ComPtr<IMFSample> outSample;
    if (outputProvidesSamples_) outSample.Attach(outData.pSample);
    else outSample = allocSample;
    if (!outSample || !onOutput_) return;

    ComPtr<IMFMediaBuffer> contiguous;
    if (FAILED(outSample->ConvertToContiguousBuffer(&contiguous)) || !contiguous) return;

    BYTE* ptr = nullptr;
    DWORD curLen = 0;
    if (SUCCEEDED(contiguous->Lock(&ptr, nullptr, &curLen)) && ptr && curLen > 0) {
        LONGLONG st100ns = 0;
        outSample->GetSampleTime(&st100ns);
        uint64_t capUs = st100ns > 0 ? static_cast<uint64_t>(st100ns / 10LL) : pal::monotonicTimeUs();
        uint64_t nowUs = pal::monotonicTimeUs();
        uint64_t encUs = (nowUs >= capUs) ? (nowUs - capUs) : 0;

        UINT32 cleanPt = 0;
        bool isKey = SUCCEEDED(outSample->GetUINT32(MFSampleExtension_CleanPoint, &cleanPt)) && (cleanPt != 0);

        EncodedPacket pkt{};
        pkt.data = ptr;
        pkt.size = curLen;
        pkt.captureTimeUs = capUs;
        pkt.encodeTimeUs = encUs;
        pkt.isKeyFrame = isKey;
        pkt.codec = activeCodec_;
        onOutput_(pkt);
        contiguous->Unlock();
    }
}

} // namespace lrdp::win
