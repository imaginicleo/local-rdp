#include "H264Decoder.h"
#include <strmif.h>
#include <codecapi.h>
#include <mferror.h>
#include <cstdio>
#include <cstring>

// Built-in Windows H.264 Video Decoder MFT CLSID: {62CE7E72-4C71-4D20-B15D-452831A87D9D}
static const CLSID kCLSID_CMSH264DecoderMFT = {
    0x62CE7E72, 0x4C71, 0x4D20, {0xB1, 0x5D, 0x45, 0x28, 0x31, 0xA8, 0x7D, 0x9D}
};

H264Decoder::H264Decoder() = default;

H264Decoder::~H264Decoder() {
    shutdown();
}

void H264Decoder::shutdown() {
    if (mft_) {
        mft_->ProcessMessage(MFT_MESSAGE_NOTIFY_END_OF_STREAM, 0);
        mft_->ProcessMessage(MFT_MESSAGE_COMMAND_FLUSH, 0);
        mft_.Reset();
    }
    if (mfStarted_) {
        MFShutdown();
        mfStarted_ = false;
    }
    hwAccelerated_ = false;
    gotFirstKeyframe_ = false;
}

bool H264Decoder::initialize(IMFDXGIDeviceManager* dxgiManager, uint32_t width, uint32_t height, uint32_t fps, LrdpCodec codec) {
    shutdown();
    width_ = width ? width : 1920;
    height_ = height ? height : 1080;
    codedWidth_ = width_;
    codedHeight_ = height_;
    fps_ = fps ? fps : 60;
    codec_ = codec;
    outputFormat_ = (codec == LRDP_CODEC_HEVC_10BIT) ? DXGI_FORMAT_P010 : DXGI_FORMAT_NV12;

    HRESULT hr = MFStartup(MF_VERSION, MFSTARTUP_NOSOCKET);
    if (FAILED(hr)) {
        fprintf(stderr, "[VideoDecoder] MFStartup failed hr=0x%08lx\n", hr);
        return false;
    }
    mfStarted_ = true;

    const bool isHevc = (codec == LRDP_CODEC_HEVC || codec == LRDP_CODEC_HEVC_10BIT);
    if (isHevc) {
        MFT_REGISTER_TYPE_INFO inInfo{ MFMediaType_Video, MFVideoFormat_HEVC };
        IMFActivate** activates = nullptr;
        UINT32 count = 0;
        hr = MFTEnumEx(MFT_CATEGORY_VIDEO_DECODER,
                       MFT_ENUM_FLAG_SYNCMFT | MFT_ENUM_FLAG_ASYNCMFT | MFT_ENUM_FLAG_HARDWARE | MFT_ENUM_FLAG_LOCALMFT | MFT_ENUM_FLAG_SORTANDFILTER,
                       &inInfo, nullptr, &activates, &count);
        if (SUCCEEDED(hr) && count > 0 && activates) {
            for (UINT32 i = 0; i < count; ++i) {
                if (!mft_) {
                    hr = activates[i]->ActivateObject(IID_PPV_ARGS(&mft_));
                }
                activates[i]->Release();
            }
            CoTaskMemFree(activates);
        }
        if (!mft_) {
            fprintf(stderr, "[VideoDecoder] No HEVC MFT decoder found (hr=0x%08lx)\n", hr);
            return false;
        }
    } else {
        hr = CoCreateInstance(kCLSID_CMSH264DecoderMFT, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&mft_));
        if (FAILED(hr) || !mft_) {
            fprintf(stderr, "[VideoDecoder] CoCreateInstance(CMSH264DecoderMFT) failed hr=0x%08lx\n", hr);
            return false;
        }
    }

    // Enable low latency & D3D11 DXVA hardware acceleration (NVDEC on RTX 5080)
    ComPtr<IMFAttributes> attrs;
    if (SUCCEEDED(mft_->GetAttributes(&attrs)) && attrs) {
        UINT32 isAsync = 0;
        if (SUCCEEDED(attrs->GetUINT32(MF_TRANSFORM_ASYNC, &isAsync)) && isAsync) {
            attrs->SetUINT32(MF_TRANSFORM_ASYNC_UNLOCK, TRUE);
        }
        attrs->SetUINT32(MF_LOW_LATENCY, TRUE);
        UINT32 d3d11Aware = 0;
        if (dxgiManager && SUCCEEDED(attrs->GetUINT32(MF_SA_D3D11_AWARE, &d3d11Aware)) && d3d11Aware) {
            hr = mft_->ProcessMessage(MFT_MESSAGE_SET_D3D_MANAGER, reinterpret_cast<ULONG_PTR>(dxgiManager));
            if (SUCCEEDED(hr)) {
                hwAccelerated_ = true;
            } else {
                fprintf(stderr, "[VideoDecoder] SET_D3D_MANAGER failed hr=0x%08lx (falling back to CPU)\n", hr);
            }
        }
    }

    ComPtr<ICodecAPI> codecApi;
    if (SUCCEEDED(mft_.As(&codecApi)) && codecApi) {
        VARIANT v{};
        v.vt = VT_BOOL;
        v.boolVal = VARIANT_TRUE;
        codecApi->SetValue(&CODECAPI_AVLowLatencyMode, &v);
    }

    // Configure input media type (HEVC or H.264)
    ComPtr<IMFMediaType> inType;
    hr = MFCreateMediaType(&inType);
    if (FAILED(hr)) return false;
    inType->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    inType->SetGUID(MF_MT_SUBTYPE, isHevc ? MFVideoFormat_HEVC : MFVideoFormat_H264);
    inType->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
    MFSetAttributeSize(inType.Get(), MF_MT_FRAME_SIZE, width_, height_);
    MFSetAttributeRatio(inType.Get(), MF_MT_FRAME_RATE, fps_, 1);

    hr = mft_->SetInputType(0, inType.Get(), 0);
    if (FAILED(hr)) {
        fprintf(stderr, "[VideoDecoder] SetInputType failed hr=0x%08lx\n", hr);
        return false;
    }

    if (!configureOutputType()) {
        return false;
    }

    hr = mft_->ProcessMessage(MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0);
    if (FAILED(hr)) {
        fprintf(stderr, "[VideoDecoder] NOTIFY_BEGIN_STREAMING failed hr=0x%08lx\n", hr);
        return false;
    }
    mft_->ProcessMessage(MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0);

    const char* cname = (codec == LRDP_CODEC_HEVC_10BIT) ? "HEVC-10bit" : (codec == LRDP_CODEC_HEVC ? "HEVC-8bit" : "H.264");
    printf("[VideoDecoder] initialized %s %ux%u @ %ufps | out=%s | D3D11 DXVA hardware=%s\n",
           cname, width_, height_, fps_,
           outputFormat_ == DXGI_FORMAT_P010 ? "P010" : "NV12",
           hwAccelerated_ ? "YES" : "NO");
    return true;
}

bool H264Decoder::configureOutputType() {
    auto tryFormat = [&](const GUID& wantedSub, DXGI_FORMAT dxgiFmt) -> bool {
        for (DWORD idx = 0; ; ++idx) {
            ComPtr<IMFMediaType> outType;
            HRESULT hr = mft_->GetOutputAvailableType(0, idx, &outType);
            if (hr == MF_E_NO_MORE_TYPES || FAILED(hr)) break;

            GUID sub{};
            if (SUCCEEDED(outType->GetGUID(MF_MT_SUBTYPE, &sub)) && sub == wantedSub) {
                hr = mft_->SetOutputType(0, outType.Get(), 0);
                if (SUCCEEDED(hr)) {
                    outputFormat_ = dxgiFmt;
                    updateGeometryFromMediaType(outType.Get());
                    MFT_OUTPUT_STREAM_INFO info{};
                    if (SUCCEEDED(mft_->GetOutputStreamInfo(0, &info))) {
                        outputSampleSize_ = info.cbSize;
                        outputProvidesSamples_ = ((info.dwFlags & (MFT_OUTPUT_STREAM_PROVIDES_SAMPLES | MFT_OUTPUT_STREAM_CAN_PROVIDE_SAMPLES)) != 0);
                    }
                    return true;
                }
            }
        }
        return false;
    };

    if (codec_ == LRDP_CODEC_HEVC_10BIT) {
        if (tryFormat(MFVideoFormat_P010, DXGI_FORMAT_P010)) return true;
    }
    if (tryFormat(MFVideoFormat_NV12, DXGI_FORMAT_NV12)) return true;
    if (tryFormat(MFVideoFormat_P010, DXGI_FORMAT_P010)) return true;
    fprintf(stderr, "[VideoDecoder] failed to select P010/NV12 output type\n");
    return false;
}

void H264Decoder::updateGeometryFromMediaType(IMFMediaType* type) {
    UINT32 cw = 0, ch = 0;
    if (SUCCEEDED(MFGetAttributeSize(type, MF_MT_FRAME_SIZE, &cw, &ch)) && cw > 0 && ch > 0) {
        codedWidth_ = cw;
        codedHeight_ = ch;
        width_ = cw;
        height_ = ch;
        cropX_ = 0;
        cropY_ = 0;
    }
    MFVideoArea area{};
    UINT32 blobSize = 0;
    if (SUCCEEDED(type->GetBlob(MF_MT_MINIMUM_DISPLAY_APERTURE, reinterpret_cast<UINT8*>(&area), sizeof(area), &blobSize)) &&
        blobSize == sizeof(area) && area.Area.cx > 0 && area.Area.cy > 0) {
        cropX_ = static_cast<uint32_t>(area.OffsetX.value);
        cropY_ = static_cast<uint32_t>(area.OffsetY.value);
        width_ = static_cast<uint32_t>(area.Area.cx);
        height_ = static_cast<uint32_t>(area.Area.cy);
    }
}

bool H264Decoder::decode(const uint8_t* annexB, size_t size, uint64_t ptsUs, bool isKeyFrame,
                         const std::function<void(const DecodedFrame&)>& onDecoded) {
    if (!mft_ || !annexB || size == 0) return false;
    if (!gotFirstKeyframe_) {
        if (!isKeyFrame) return true; // Wait cleanly for first IDR + SPS/PPS
        gotFirstKeyframe_ = true;
    }

    ComPtr<IMFSample> inSample;
    ComPtr<IMFMediaBuffer> inBuf;
    HRESULT hr = MFCreateSample(&inSample);
    if (FAILED(hr)) return false;
    hr = MFCreateMemoryBuffer(static_cast<DWORD>(size), &inBuf);
    if (FAILED(hr)) return false;

    BYTE* dst = nullptr;
    hr = inBuf->Lock(&dst, nullptr, nullptr);
    if (FAILED(hr)) return false;
    memcpy(dst, annexB, size);
    inBuf->Unlock();
    inBuf->SetCurrentLength(static_cast<DWORD>(size));
    inSample->AddBuffer(inBuf.Get());
    inSample->SetSampleTime(static_cast<LONGLONG>(ptsUs * 10ULL)); // 100ns units
    inSample->SetSampleDuration(static_cast<LONGLONG>(10000000ULL / (fps_ ? fps_ : 60)));
    if (isKeyFrame) {
        inSample->SetUINT32(MFSampleExtension_CleanPoint, TRUE);
    }

    for (int attempt = 0; attempt < 2; ++attempt) {
        hr = mft_->ProcessInput(0, inSample.Get(), 0);
        if (hr == MF_E_NOTACCEPTING) {
            drainOutputs(onDecoded);
            continue;
        }
        break;
    }
    if (FAILED(hr)) {
        fprintf(stderr, "[H264Decoder] ProcessInput failed hr=0x%08lx\n", hr);
        return false;
    }

    return drainOutputs(onDecoded);
}

bool H264Decoder::drainOutputs(const std::function<void(const DecodedFrame&)>& onDecoded) {
    while (true) {
        MFT_OUTPUT_DATA_BUFFER outData{};
        outData.dwStreamID = 0;

        ComPtr<IMFSample> allocSample;
        if (!outputProvidesSamples_) {
            HRESULT hrAlloc = MFCreateSample(&allocSample);
            if (FAILED(hrAlloc)) return false;
            ComPtr<IMFMediaBuffer> outBuf;
            DWORD sz = outputSampleSize_ ? outputSampleSize_ : (codedWidth_ * codedHeight_ * 3 / 2);
            hrAlloc = MFCreateMemoryBuffer(sz, &outBuf);
            if (FAILED(hrAlloc)) return false;
            allocSample->AddBuffer(outBuf.Get());
            outData.pSample = allocSample.Get();
        }

        DWORD status = 0;
        HRESULT hr = mft_->ProcessOutput(0, 1, &outData, &status);
        if (outData.pEvents) {
            outData.pEvents->Release();
            outData.pEvents = nullptr;
        }

        if (hr == MF_E_TRANSFORM_NEED_MORE_INPUT) {
            return true;
        }
        if (hr == MF_E_TRANSFORM_STREAM_CHANGE) {
            if (!configureOutputType()) return false;
            continue;
        }
        if (FAILED(hr)) {
            fprintf(stderr, "[H264Decoder] ProcessOutput failed hr=0x%08lx\n", hr);
            return false;
        }

        ComPtr<IMFSample> outSample;
        if (outputProvidesSamples_) {
            outSample.Attach(outData.pSample);
        } else {
            outSample = allocSample;
        }

        if (outSample && onDecoded) {
            ComPtr<IMFMediaBuffer> buf;
            if (SUCCEEDED(outSample->GetBufferByIndex(0, &buf)) && buf) {
                DecodedFrame df{};
                df.width = width_;
                df.height = height_;
                df.cropX = cropX_;
                df.cropY = cropY_;
                df.codedHeight = codedHeight_;
                df.format = outputFormat_;

                ComPtr<IMFDXGIBuffer> dxgiBuf;
                if (SUCCEEDED(buf.As(&dxgiBuf)) && dxgiBuf) {
                    ComPtr<ID3D11Texture2D> tex;
                    UINT subIdx = 0;
                    if (SUCCEEDED(dxgiBuf->GetResource(IID_PPV_ARGS(&tex))) &&
                        SUCCEEDED(dxgiBuf->GetSubresourceIndex(&subIdx))) {
                        df.dxgiTexture = tex;
                        df.subresourceIndex = subIdx;
                        onDecoded(df);
                    }
                } else {
                    BYTE* ptr = nullptr;
                    DWORD curLen = 0;
                    if (SUCCEEDED(buf->Lock(&ptr, nullptr, &curLen)) && ptr) {
                        df.cpuData = ptr;
                        df.cpuStride = codedWidth_;
                        onDecoded(df);
                        buf->Unlock();
                    }
                }
            }
        }
    }
}
