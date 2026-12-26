#define LRDP_BASE_EXPORTS
#include "lrdp_base_c.h"

#include "viewer_session.h"
#include "host_session.h"
#include "pal_log.h"
#include "pal_time.h"

#ifdef _WIN32
#include "D3D11Renderer.h"
#include "H264Decoder.h"
#include "AudioPlayer.h"
#include "win_dxgi_capture.h"
#include "win_mf_encoder.h"
#include "win_audio_loopback.h"
#include "win_input_injector.h"
#endif

#include <atomic>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>

struct LrdpViewer {
    lrdp::base::ViewerSession session;
#ifdef _WIN32
    D3D11Renderer renderer;
    H264Decoder decoder;
    AudioPlayer audio;
#endif
    std::mutex decodeMutex;
    uint32_t streamW = 0;
    uint32_t streamH = 0;
    uint32_t activeFps = 60;
    LrdpCodec activeCodec = LRDP_CODEC_HEVC_10BIT;

    std::atomic<uint64_t> decodedFrames{0};
    std::atomic<uint64_t> statFrames{0};
    std::atomic<uint64_t> statBytes{0};
    std::atomic<uint64_t> lastStatUs{0};
    std::atomic<double>   measuredFps{0.0};
    std::atomic<double>   bitrateMbps{0.0};
    std::atomic<double>   rttMs{0.0};
    std::atomic<double>   encodeMs{0.0};
    std::atomic<double>   decodeMs{0.0};

    std::atomic<bool> pingRunning{false};
    std::thread pingThread;

    ~LrdpViewer() {
        stopPing();
        session.disconnect();
    }

    void stopPing() {
        pingRunning.store(false);
        if (pingThread.joinable()) pingThread.join();
    }
};

struct LrdpHost {
    lrdp::base::HostSession session;
#ifdef _WIN32
    lrdp::win::DxgiScreenCapture capture;
    lrdp::win::WinMfHardwareEncoder encoder;
    lrdp::win::WasapiLoopbackCapture audioLoopback;
    lrdp::win::WinInputInjector injector;
#endif
    std::atomic<bool> running{false};
    uint32_t outputIndex = 0;
    uint32_t targetFps = 60;
    uint32_t bitrateBps = 150000000;
    LrdpCodec preferredCodec = LRDP_CODEC_HEVC;
    bool enableAudio = true;

    std::atomic<uint64_t> totalEncoded{0};
    std::atomic<uint64_t> statFrames{0};
    std::atomic<uint64_t> statBytes{0};
    std::atomic<uint64_t> lastStatUs{0};
    std::atomic<double>   measuredFps{0.0};
    std::atomic<double>   bitrateMbps{0.0};
    std::atomic<double>   encodeMs{0.0};

    std::thread captureThread;

    ~LrdpHost() {
        stopAll();
    }

    void stopAll() {
        running.store(false);
#ifdef _WIN32
        audioLoopback.stop();
#endif
        if (captureThread.joinable()) captureThread.join();
#ifdef _WIN32
        encoder.shutdown();
        capture.shutdown();
#endif
        session.stop();
    }
};

extern "C" {

// ==================== Viewer C ABI ====================

LRDP_API LrdpViewerHandle lrdp_viewer_create(void) {
    try {
#ifdef _WIN32
        CoInitializeEx(nullptr, COINIT_MULTITHREADED);
#endif
        auto* v = new LrdpViewer();
        v->lastStatUs.store(lrdp::pal::monotonicTimeUs());
        return v;
    } catch (...) {
        return nullptr;
    }
}

LRDP_API void lrdp_viewer_destroy(LrdpViewerHandle h) {
    try { delete h; } catch (...) {}
}

LRDP_API int lrdp_viewer_attach_hwnd(LrdpViewerHandle h, void* hwnd, uint32_t width, uint32_t height) {
    try {
        if (!h || !hwnd) return 0;
#ifdef _WIN32
        return h->renderer.initialize(static_cast<HWND>(hwnd), width, height) ? 1 : 0;
#else
        return 0;
#endif
    } catch (...) { return 0; }
}

LRDP_API int lrdp_viewer_attach_swapchain_panel(LrdpViewerHandle h, void* swapChainPanelIUnknown, uint32_t width, uint32_t height, float scaleX, float scaleY) {
    try {
        if (!h || !swapChainPanelIUnknown) return 0;
#ifdef _WIN32
        return h->renderer.initializeForComposition(swapChainPanelIUnknown, width, height, scaleX, scaleY) ? 1 : 0;
#else
        return 0;
#endif
    } catch (...) { return 0; }
}

LRDP_API void lrdp_viewer_set_composition_scale(LrdpViewerHandle h, float scaleX, float scaleY) {
    try {
#ifdef _WIN32
        if (h) h->renderer.setCompositionScale(scaleX, scaleY);
#endif
    } catch (...) {}
}

LRDP_API void lrdp_viewer_resize_viewport(LrdpViewerHandle h, uint32_t width, uint32_t height) {
    try {
#ifdef _WIN32
        if (h) h->renderer.resizeSwapChain(width, height);
#endif
    } catch (...) {}
}

LRDP_API int lrdp_viewer_connect(LrdpViewerHandle h,
                                 const char* host,
                                 uint16_t port,
                                 uint32_t width,
                                 uint32_t height,
                                 uint32_t fps,
                                 uint32_t bitrateBps,
                                 uint32_t codec,
                                 uint32_t scalePct,
                                 int enableAudio,
                                 int localCursor) {
    try {
        if (!h || !host) return 0;
        h->stopPing();
        h->session.disconnect();
        h->activeFps = fps ? fps : 60;
        h->activeCodec = static_cast<LrdpCodec>(codec ? codec : LRDP_CODEC_HEVC_10BIT);

#ifdef _WIN32
        if (enableAudio) {
            h->audio.initialize(48000, 2, 16);
        }
#endif

        lrdp::base::ViewerSessionCallbacks cbs;
        cbs.onServerHello = [h](const LrdpServerHello& hello) {
            std::lock_guard<std::mutex> lk(h->decodeMutex);
            h->streamW = hello.width;
            h->streamH = hello.height;
            h->activeFps = hello.fps ? hello.fps : h->activeFps;
            h->activeCodec = static_cast<LrdpCodec>(hello.codec ? hello.codec : LRDP_CODEC_H264);
#ifdef _WIN32
            h->decoder.initialize(h->renderer.dxgiDeviceManager(), hello.width, hello.height, h->activeFps, h->activeCodec);
#endif
        };

        cbs.onVideoFrame = [h](const LrdpVideoFrameMeta& meta, const uint8_t* data, size_t size) {
            h->statBytes.fetch_add(size);
            h->encodeMs.store(static_cast<double>(meta.encodeTimeUs) / 1000.0);

            std::lock_guard<std::mutex> lk(h->decodeMutex);
            LrdpCodec fc = (meta.flags & LRDP_FRAME_FLAG_AV1) ? LRDP_CODEC_AV1_10BIT
                         : ((meta.flags & LRDP_FRAME_FLAG_10BIT) ? LRDP_CODEC_HEVC_10BIT
                         : ((meta.flags & LRDP_FRAME_FLAG_HEVC) ? LRDP_CODEC_HEVC : LRDP_CODEC_H264));
#ifdef _WIN32
            if (meta.width != h->streamW || meta.height != h->streamH || fc != h->activeCodec) {
                h->streamW = meta.width;
                h->streamH = meta.height;
                h->activeCodec = fc;
                h->decoder.initialize(h->renderer.dxgiDeviceManager(), meta.width, meta.height, h->activeFps, fc);
            }
            uint64_t t0 = lrdp::pal::monotonicTimeUs();
            bool isKey = (meta.flags & LRDP_FRAME_FLAG_KEYFRAME) != 0;
            h->decoder.decode(data, size, meta.captureTimeUs, isKey, [&](const DecodedFrame& df) {
                h->decodeMs.store(static_cast<double>(lrdp::pal::monotonicTimeUs() - t0) / 1000.0);
                h->decodedFrames.fetch_add(1);
                h->statFrames.fetch_add(1);
                h->renderer.renderFrame(df);
            });
#endif
        };

        cbs.onAudioPcm = [h](const LrdpAudioMeta&, const uint8_t* pcm, size_t bytes) {
#ifdef _WIN32
            if (h->audio.isReady()) h->audio.pushPcm(pcm, bytes);
#endif
        };

        cbs.onPong = [h](const LrdpPingPong& pp) {
            uint64_t now = lrdp::pal::monotonicTimeUs();
            if (now >= pp.clientTimeUs) {
                h->rttMs.store(static_cast<double>(now - pp.clientTimeUs) / 1000.0);
            }
        };

        if (!h->session.connectTo(host, port ? port : LRDP_DEFAULT_PORT, std::move(cbs))) {
            return 0;
        }

        LrdpClientHello ch{};
        ch.desiredWidth = width;
        ch.desiredHeight = height;
        ch.desiredFps = h->activeFps;
        ch.desiredBitrate = bitrateBps ? bitrateBps : 200000000;
        ch.codec = static_cast<uint32_t>(h->activeCodec);
        ch.scaleFactor = scalePct;
        uint32_t flags = LRDP_HELLO_FLAG_USE_VIRTUAL_DISPLAY | LRDP_HELLO_FLAG_AUTO_SHORTCUTS |
                         (enableAudio ? LRDP_HELLO_FLAG_ENABLE_AUDIO : 0) |
                         (localCursor ? LRDP_HELLO_FLAG_LOCAL_CURSOR : 0);
        h->session.sendClientHello(ch, flags);
        h->session.sendPing();

        h->pingRunning.store(true);
        h->pingThread = std::thread([h]() {
            while (h->pingRunning.load() && h->session.isConnected()) {
                std::this_thread::sleep_for(std::chrono::milliseconds(500));
                uint64_t now = lrdp::pal::monotonicTimeUs();
                uint64_t prev = h->lastStatUs.exchange(now);
                double dt = static_cast<double>(now - prev) / 1e6;
                if (dt > 0.05) {
                    uint64_t sf = h->statFrames.exchange(0);
                    uint64_t sb = h->statBytes.exchange(0);
                    h->measuredFps.store(static_cast<double>(sf) / dt);
                    h->bitrateMbps.store((static_cast<double>(sb) * 8.0 / dt) / 1e6);
                }
                h->session.sendPing();
            }
        });
        return 1;
    } catch (...) {
        return 0;
    }
}

LRDP_API void lrdp_viewer_disconnect(LrdpViewerHandle h) {
    try {
        if (!h) return;
        h->stopPing();
        h->session.disconnect();
    } catch (...) {}
}

LRDP_API void lrdp_viewer_send_mouse_move(LrdpViewerHandle h, float nx, float ny) {
    try { if (h) h->session.sendMouseMove(nx, ny); } catch (...) {}
}
LRDP_API void lrdp_viewer_send_mouse_button(LrdpViewerHandle h, float nx, float ny, uint8_t btn, int down) {
    try { if (h) h->session.sendMouseButton(nx, ny, btn, down != 0, 0); } catch (...) {}
}
LRDP_API void lrdp_viewer_send_mouse_wheel(LrdpViewerHandle h, float nx, float ny, int32_t dx, int32_t dy) {
    try { if (h) h->session.sendMouseWheel(nx, ny, dx, dy); } catch (...) {}
}
LRDP_API void lrdp_viewer_send_key(LrdpViewerHandle h, uint16_t scan, uint16_t vk, uint32_t flags) {
    try { if (h) h->session.sendKeyEvent(scan, vk, flags); } catch (...) {}
}
LRDP_API void lrdp_viewer_send_unicode(LrdpViewerHandle h, uint16_t unit, int down) {
    try { if (h) h->session.sendUnicodeEvent(unit, down != 0); } catch (...) {}
}
LRDP_API void lrdp_viewer_set_cursor_mode(LrdpViewerHandle h, int showServerCursor) {
    try { if (h) h->session.sendCursorMode(showServerCursor != 0); } catch (...) {}
}
LRDP_API void lrdp_viewer_request_resize(LrdpViewerHandle h, uint32_t w, uint32_t hgt, uint32_t scalePct, uint32_t fps) {
    try { if (h) h->session.sendResizeRequest(w, hgt, scalePct, fps); } catch (...) {}
}
LRDP_API void lrdp_viewer_set_sharpness(LrdpViewerHandle h, float amount) {
    try {
#ifdef _WIN32
        if (h) h->renderer.setSharpness(amount);
#endif
    } catch (...) {}
}
LRDP_API void lrdp_viewer_send_clipboard(LrdpViewerHandle h, const char* utf8Text) {
    try { if (h && utf8Text) h->session.sendClipboardText(utf8Text); } catch (...) {}
}

LRDP_API int lrdp_viewer_get_stats(LrdpViewerHandle h, LrdpViewerStats* out) {
    try {
        if (!h || !out) return 0;
        memset(out, 0, sizeof(*out));
        out->structSize = sizeof(*out);
        out->connected = h->session.isConnected() ? 1 : 0;
        out->streamWidth = h->streamW;
        out->streamHeight = h->streamH;
        out->activeFps = h->activeFps;
        out->codec = static_cast<uint32_t>(h->activeCodec);
#ifdef _WIN32
        out->hwAccelerated = h->decoder.isHardwareAccelerated() ? 1 : 0;
#endif
        out->measuredFps = h->measuredFps.load();
        out->bitrateMbps = h->bitrateMbps.load();
        out->rttMs = h->rttMs.load();
        out->encodeMs = h->encodeMs.load();
        out->decodeMs = h->decodeMs.load();
        out->totalDecodedFrames = h->decodedFrames.load();
        return 1;
    } catch (...) { return 0; }
}

// ==================== Host (Windows Server: Mac -> Windows) C ABI ====================

LRDP_API LrdpHostHandle lrdp_host_create(void) {
    try {
#ifdef _WIN32
        CoInitializeEx(nullptr, COINIT_MULTITHREADED);
#endif
        return new LrdpHost();
    } catch (...) { return nullptr; }
}

LRDP_API void lrdp_host_destroy(LrdpHostHandle h) {
    try { delete h; } catch (...) {}
}

LRDP_API int lrdp_host_start(LrdpHostHandle h,
                             uint16_t port,
                             uint32_t outputIndex,
                             uint32_t fps,
                             uint32_t bitrateBps,
                             uint32_t preferredCodec,
                             int enableAudio) {
    try {
        if (!h) return 0;
        h->stopAll();

        h->outputIndex = outputIndex;
        h->targetFps = (fps >= 15 && fps <= 240) ? fps : 60;
        h->bitrateBps = bitrateBps ? bitrateBps : 120000000;
        h->preferredCodec = static_cast<LrdpCodec>(preferredCodec ? preferredCodec : LRDP_CODEC_HEVC);
        h->enableAudio = (enableAudio != 0);

#ifdef _WIN32
        if (!h->capture.initialize(outputIndex)) {
            lrdp::pal::logError("[WinHost] DxgiScreenCapture initialize failed");
            return 0;
        }
        h->injector.setDesktopRect(h->capture.desktopRect());

        if (!h->encoder.initialize(
                h->capture.device(),
                h->capture.dxgiManager(),
                h->capture.width(),
                h->capture.height(),
                h->targetFps,
                h->bitrateBps,
                h->preferredCodec,
                [h](const lrdp::win::EncodedPacket& pkt) {
                    if (!h->session.hasActiveClient()) return;
                    LrdpVideoFrameMeta meta{};
                    meta.captureTimeUs = pkt.captureTimeUs;
                    meta.encodeTimeUs = pkt.encodeTimeUs;
                    meta.width = h->capture.width();
                    meta.height = h->capture.height();
                    meta.flags = (pkt.isKeyFrame ? LRDP_FRAME_FLAG_KEYFRAME : 0) |
                                 (pkt.codec == LRDP_CODEC_HEVC ? LRDP_FRAME_FLAG_HEVC : 0);
                    h->session.sendVideoFrame(meta, pkt.data, pkt.size);

                    h->totalEncoded.fetch_add(1);
                    h->statFrames.fetch_add(1);
                    h->statBytes.fetch_add(pkt.size);
                    h->encodeMs.store(static_cast<double>(pkt.encodeTimeUs) / 1000.0);
                })) {
            h->capture.shutdown();
            return 0;
        }

        lrdp::base::HostSessionCallbacks cbs;
        cbs.onClientHello = [h](const std::string& peer, const LrdpClientHello&, uint32_t) {
            lrdp::pal::logInfo("[WinHost] ClientHello from " + peer);
            LrdpServerHello sh{};
            sh.width = h->capture.width();
            sh.height = h->capture.height();
            sh.logicalWidth = h->capture.width();
            sh.logicalHeight = h->capture.height();
            sh.fps = h->targetFps;
            sh.codec = static_cast<uint32_t>(h->encoder.activeCodec());
            sh.flags = 0;
            h->session.sendServerHello(sh);
            h->encoder.requestKeyframe();
        };
        cbs.onClientDisconnected = [h]() { h->injector.releaseAll(); };
        cbs.onRequestIDR = [h]() { h->encoder.requestKeyframe(); };
        cbs.onMouseMove = [h](float nx, float ny) { h->injector.injectMouseMove(nx, ny); };
        cbs.onMouseButton = [h](float nx, float ny, uint8_t btn, bool down, uint32_t) {
            h->injector.injectMouseButton(nx, ny, btn, down);
        };
        cbs.onMouseWheel = [h](float nx, float ny, int32_t dx, int32_t dy) {
            h->injector.injectMouseWheel(nx, ny, dx, dy);
        };
        cbs.onKeyEvent = [h](uint16_t scan, uint16_t vk, uint32_t flags) {
            h->injector.injectKeyEvent(scan, vk, flags);
        };
        cbs.onUnicodeEvent = [h](uint16_t unit, bool down) {
            h->injector.injectUnicodeEvent(unit, down);
        };
        cbs.onClipboardText = [h](const std::string& utf8) {
            h->injector.applyRemoteClipboard(utf8);
        };

        if (!h->session.start(port ? port : LRDP_DEFAULT_PORT, std::move(cbs))) {
            h->stopAll();
            return 0;
        }

        if (h->enableAudio) {
            h->audioLoopback.start([h](const uint8_t* pcm, size_t bytes) {
                h->session.sendAudioPcm(48000, 2, 16, pcm, bytes);
            });
        }

        h->running.store(true);
        h->lastStatUs.store(lrdp::pal::monotonicTimeUs());
        h->captureThread = std::thread([h]() {
            CoInitializeEx(nullptr, COINIT_MULTITHREADED);
            ComPtr<ID3D11Texture2D> lastTex;
            uint64_t lastFramePushUs = 0;
            while (h->running.load()) {
                if (!h->session.hasActiveClient()) {
                    Sleep(20);
                    continue;
                }
                ComPtr<ID3D11Texture2D> nv12;
                bool lost = false;
                uint64_t capUs = lrdp::pal::monotonicTimeUs();
                if (h->capture.acquireNv12Frame(16, nv12, lost)) {
                    lastTex = nv12;
                    lastFramePushUs = capUs;
                    h->encoder.encodeNv12Texture(nv12.Get(), capUs);
                } else if (lost) {
                    Sleep(100);
                    h->capture.recreateDuplication();
                } else if (lastTex && (capUs - lastFramePushUs > 500000ULL)) {
                    // Periodic keepalive frame for initial static desktop display
                    lastFramePushUs = capUs;
                    h->encoder.encodeNv12Texture(lastTex.Get(), capUs);
                }

                uint64_t now = lrdp::pal::monotonicTimeUs();
                uint64_t prev = h->lastStatUs.load();
                if (now - prev >= 1000000ULL && h->lastStatUs.compare_exchange_strong(prev, now)) {
                    double dt = static_cast<double>(now - prev) / 1e6;
                    uint64_t sf = h->statFrames.exchange(0);
                    uint64_t sb = h->statBytes.exchange(0);
                    h->measuredFps.store(static_cast<double>(sf) / dt);
                    h->bitrateMbps.store((static_cast<double>(sb) * 8.0 / dt) / 1e6);
                }
            }
            CoUninitialize();
        });
        return 1;
#else
        return 0;
#endif
    } catch (...) {
        return 0;
    }
}

LRDP_API void lrdp_host_stop(LrdpHostHandle h) {
    try { if (h) h->stopAll(); } catch (...) {}
}

LRDP_API int lrdp_host_get_stats(LrdpHostHandle h, LrdpHostStats* out) {
    try {
        if (!h || !out) return 0;
        memset(out, 0, sizeof(*out));
        out->structSize = sizeof(*out);
        out->running = h->running.load() ? 1 : 0;
        out->hasClient = h->session.hasActiveClient() ? 1 : 0;
#ifdef _WIN32
        out->captureWidth = h->capture.width();
        out->captureHeight = h->capture.height();
        out->activeCodec = static_cast<uint32_t>(h->encoder.activeCodec());
#endif
        out->measuredFps = h->measuredFps.load();
        out->bitrateMbps = h->bitrateMbps.load();
        out->encodeMs = h->encodeMs.load();
        out->totalEncodedFrames = h->totalEncoded.load();
        return 1;
    } catch (...) { return 0; }
}

} // extern "C"
