#include <winsock2.h>
#include <windows.h>
#include <windowsx.h>
#include <mmsystem.h>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>

#include "NetClient.h"
#include "H264Decoder.h"
#include "D3D11Renderer.h"

namespace {

struct ClientConfig {
    std::string host = "127.0.0.1";
    uint16_t port = LRDP_DEFAULT_PORT;
    uint32_t desiredWidth = 0;
    uint32_t desiredHeight = 0;
    uint32_t desiredFps = 60;
    uint32_t desiredBitrate = 40000000;
    uint32_t scaleFactor = 1;
    bool useVirtual = false;
    bool swapCtrlCmd = false;
    double benchmarkSec = 0.0;
    std::string dumpFramePath;
    bool testInput = false;
};

struct AppState {
    ClientConfig cfg;
    HWND hwnd = nullptr;
    NetClient net;
    D3D11Renderer renderer;
    H264Decoder decoder;

    std::mutex decodeMutex;
    uint32_t streamW = 0;
    uint32_t streamH = 0;
    uint32_t logicalW = 0;
    uint32_t logicalH = 0;
    bool serverIsVirtual = false;

    std::atomic<uint64_t> totalFrames{0};
    std::atomic<uint64_t> decodedFrames{0};
    std::atomic<uint64_t> statFrames{0};
    std::atomic<uint64_t> statBytes{0};
    std::atomic<uint64_t> lastRttUs{0};
    std::atomic<uint64_t> lastEncUs{0};
    std::atomic<uint64_t> lastDecUs{0};
    std::atomic<bool> frameDumped{false};
    std::atomic<bool> running{true};

    bool fullscreen = false;
    WINDOWPLACEMENT prevPlacement{sizeof(WINDOWPLACEMENT)};

    std::mutex clipMutex;
    std::string lastRemoteClipboard;
};

static AppState* gApp = nullptr;

std::string wideToUtf8(const wchar_t* wstr) {
    if (!wstr || !*wstr) return {};
    int len = WideCharToMultiByte(CP_UTF8, 0, wstr, -1, nullptr, 0, nullptr, nullptr);
    if (len <= 1) return {};
    std::string out(static_cast<size_t>(len - 1), '\0');
    WideCharToMultiByte(CP_UTF8, 0, wstr, -1, out.data(), len, nullptr, nullptr);
    return out;
}

std::wstring utf8ToWide(const std::string& str) {
    if (str.empty()) return {};
    int len = MultiByteToWideChar(CP_UTF8, 0, str.c_str(), static_cast<int>(str.size()), nullptr, 0);
    if (len <= 0) return {};
    std::wstring out(static_cast<size_t>(len), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, str.c_str(), static_cast<int>(str.size()), out.data(), len);
    return out;
}

void applyRemoteClipboard(HWND hwnd, const std::string& utf8) {
    if (!gApp) return;
    {
        std::lock_guard<std::mutex> lk(gApp->clipMutex);
        gApp->lastRemoteClipboard = utf8;
    }
    std::wstring w = utf8ToWide(utf8);
    if (!OpenClipboard(hwnd)) return;
    EmptyClipboard();
    size_t bytes = (w.size() + 1) * sizeof(wchar_t);
    HGLOBAL hg = GlobalAlloc(GMEM_MOVEABLE, bytes);
    if (hg) {
        void* dst = GlobalLock(hg);
        if (dst) {
            memcpy(dst, w.c_str(), bytes);
            GlobalUnlock(hg);
            SetClipboardData(CF_UNICODETEXT, hg);
        } else {
            GlobalFree(hg);
        }
    }
    CloseClipboard();
}

void pushLocalClipboardToServer(HWND hwnd) {
    if (!gApp || !gApp->net.isConnected()) return;
    if (!IsClipboardFormatAvailable(CF_UNICODETEXT)) return;
    if (!OpenClipboard(hwnd)) return;
    HANDLE h = GetClipboardData(CF_UNICODETEXT);
    std::string text;
    if (h) {
        const wchar_t* ptr = static_cast<const wchar_t*>(GlobalLock(h));
        if (ptr) {
            text = wideToUtf8(ptr);
            GlobalUnlock(h);
        }
    }
    CloseClipboard();
    if (text.empty() || text.size() > 2 * 1024 * 1024) return;

    {
        std::lock_guard<std::mutex> lk(gApp->clipMutex);
        if (text == gApp->lastRemoteClipboard) {
            gApp->lastRemoteClipboard.clear();
            return;
        }
    }
    gApp->net.sendClipboardText(text);
}

void toggleFullscreen(HWND hwnd) {
    if (!gApp) return;
    DWORD style = GetWindowLongW(hwnd, GWL_STYLE);
    if (!gApp->fullscreen) {
        MONITORINFO mi{sizeof(mi)};
        if (GetWindowPlacement(hwnd, &gApp->prevPlacement) &&
            GetMonitorInfoW(MonitorFromWindow(hwnd, MONITOR_DEFAULTTOPRIMARY), &mi)) {
            SetWindowLongW(hwnd, GWL_STYLE, style & ~WS_OVERLAPPEDWINDOW);
            SetWindowPos(hwnd, HWND_TOP,
                         mi.rcMonitor.left, mi.rcMonitor.top,
                         mi.rcMonitor.right - mi.rcMonitor.left,
                         mi.rcMonitor.bottom - mi.rcMonitor.top,
                         SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
            gApp->fullscreen = true;
        }
    } else {
        SetWindowLongW(hwnd, GWL_STYLE, style | WS_OVERLAPPEDWINDOW);
        SetWindowPlacement(hwnd, &gApp->prevPlacement);
        SetWindowPos(hwnd, nullptr, 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
        gApp->fullscreen = false;
    }
}

void requestResizeToWindow(HWND hwnd) {
    if (!gApp || !gApp->net.isConnected()) return;
    RECT rc{};
    GetClientRect(hwnd, &rc);
    uint32_t w = static_cast<uint32_t>(std::max(640L, rc.right - rc.left)) & ~1U;
    uint32_t h = static_cast<uint32_t>(std::max(480L, rc.bottom - rc.top)) & ~1U;
    printf("[Client] Requesting Mac virtual display resize -> %ux%u @ %ufps (scale %ux)\n",
           w, h, gApp->cfg.desiredFps, gApp->cfg.scaleFactor);
    gApp->net.sendResizeRequest(w, h, gApp->cfg.scaleFactor, gApp->cfg.desiredFps);
}

LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (!gApp) return DefWindowProcW(hwnd, msg, wParam, lParam);

    switch (msg) {
    case WM_SIZE:
        if (wParam != SIZE_MINIMIZED) {
            uint32_t w = LOWORD(lParam);
            uint32_t h = HIWORD(lParam);
            if (w > 0 && h > 0) {
                gApp->renderer.resizeSwapChain(w, h);
            }
        }
        return 0;

    case WM_MOUSEMOVE: {
        float nx = 0.0f, ny = 0.0f;
        if (gApp->renderer.mapClientToNormalized(GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam), nx, ny)) {
            gApp->net.sendMouseMove(nx, ny);
        }
        return 0;
    }

    case WM_LBUTTONDOWN:
    case WM_LBUTTONUP:
    case WM_RBUTTONDOWN:
    case WM_RBUTTONUP:
    case WM_MBUTTONDOWN:
    case WM_MBUTTONUP:
    case WM_XBUTTONDOWN:
    case WM_XBUTTONUP: {
        float nx = 0.0f, ny = 0.0f;
        if (gApp->renderer.mapClientToNormalized(GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam), nx, ny)) {
            uint8_t btn = LRDP_MOUSE_LEFT;
            bool down = false;
            switch (msg) {
            case WM_LBUTTONDOWN: btn = LRDP_MOUSE_LEFT;   down = true;  break;
            case WM_LBUTTONUP:   btn = LRDP_MOUSE_LEFT;   down = false; break;
            case WM_RBUTTONDOWN: btn = LRDP_MOUSE_RIGHT;  down = true;  break;
            case WM_RBUTTONUP:   btn = LRDP_MOUSE_RIGHT;  down = false; break;
            case WM_MBUTTONDOWN: btn = LRDP_MOUSE_MIDDLE; down = true;  break;
            case WM_MBUTTONUP:   btn = LRDP_MOUSE_MIDDLE; down = false; break;
            case WM_XBUTTONDOWN:
                btn = (GET_XBUTTON_WPARAM(wParam) == XBUTTON1) ? LRDP_MOUSE_X1 : LRDP_MOUSE_X2;
                down = true;
                break;
            case WM_XBUTTONUP:
                btn = (GET_XBUTTON_WPARAM(wParam) == XBUTTON1) ? LRDP_MOUSE_X1 : LRDP_MOUSE_X2;
                down = false;
                break;
            }
            if (down) SetCapture(hwnd);
            else ReleaseCapture();
            gApp->net.sendMouseButton(nx, ny, btn, down, 0);
        }
        return 0;
    }

    case WM_MOUSEWHEEL:
    case WM_MOUSEHWHEEL: {
        POINT pt{ GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
        ScreenToClient(hwnd, &pt);
        float nx = 0.0f, ny = 0.0f;
        if (gApp->renderer.mapClientToNormalized(pt.x, pt.y, nx, ny)) {
            int32_t delta = GET_WHEEL_DELTA_WPARAM(wParam);
            if (msg == WM_MOUSEWHEEL) {
                gApp->net.sendMouseWheel(nx, ny, 0, delta);
            } else {
                gApp->net.sendMouseWheel(nx, ny, delta, 0);
            }
        }
        return 0;
    }

    case WM_KEYDOWN:
    case WM_KEYUP:
    case WM_SYSKEYDOWN:
    case WM_SYSKEYUP: {
        bool down = (msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN);
        bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
        bool alt = (GetKeyState(VK_MENU) & 0x8000) != 0;

        // Client-local hotkeys
        if (down && wParam == VK_F11) {
            toggleFullscreen(hwnd);
            return 0;
        }
        if (down && ctrl && alt && wParam == 'F') {
            toggleFullscreen(hwnd);
            return 0;
        }
        if (down && ctrl && alt && wParam == 'R') {
            requestResizeToWindow(hwnd);
            return 0;
        }

        uint16_t scan = static_cast<uint16_t>((lParam >> 16) & 0xFF);
        bool extended = ((lParam >> 24) & 1) != 0;
        bool repeat = down && (((lParam >> 30) & 1) != 0);
        uint32_t flags = (down ? LRDP_KEY_FLAG_DOWN : 0) |
                         (extended ? LRDP_KEY_FLAG_EXTENDED : 0) |
                         (repeat ? LRDP_KEY_FLAG_REPEAT : 0);
        gApp->net.sendKeyEvent(scan, static_cast<uint16_t>(wParam), flags);
        return 0;
    }

    case WM_CLIPBOARDUPDATE:
        pushLocalClipboardToServer(hwnd);
        return 0;

    case WM_DESTROY:
        gApp->running.store(false);
        PostQuitMessage(0);
        return 0;
    }

    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

ClientConfig parseArgs(int argc, char** argv) {
    ClientConfig c;
    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i];
        if (a == "--host" && i + 1 < argc) c.host = argv[++i];
        else if (a == "--port" && i + 1 < argc) c.port = static_cast<uint16_t>(atoi(argv[++i]));
        else if (a == "--width" && i + 1 < argc) c.desiredWidth = static_cast<uint32_t>(atoi(argv[++i]));
        else if (a == "--height" && i + 1 < argc) c.desiredHeight = static_cast<uint32_t>(atoi(argv[++i]));
        else if (a == "--fps" && i + 1 < argc) c.desiredFps = static_cast<uint32_t>(atoi(argv[++i]));
        else if (a == "--bitrate" && i + 1 < argc) c.desiredBitrate = static_cast<uint32_t>(atoi(argv[++i]));
        else if (a == "--scale" && i + 1 < argc) c.scaleFactor = static_cast<uint32_t>(atoi(argv[++i]));
        else if (a == "--virtual") c.useVirtual = true;
        else if (a == "--swap-ctrl-cmd") c.swapCtrlCmd = true;
        else if (a == "--benchmark" && i + 1 < argc) c.benchmarkSec = atof(argv[++i]);
        else if (a == "--dump-frame" && i + 1 < argc) c.dumpFramePath = argv[++i];
        else if (a == "--test-input") c.testInput = true;
    }
    return c;
}

} // namespace

int main(int argc, char** argv) {
    timeBeginPeriod(1);
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);

    AppState app;
    gApp = &app;
    app.cfg = parseArgs(argc, argv);

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = WndProc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = L"LocalRDPWindowClass";
    RegisterClassExW(&wc);

    int initW = app.cfg.desiredWidth ? static_cast<int>(app.cfg.desiredWidth) : 1600;
    int initH = app.cfg.desiredHeight ? static_cast<int>(app.cfg.desiredHeight) : 900;
    if (app.cfg.benchmarkSec <= 0.0) {
        int scrW = GetSystemMetrics(SM_CXSCREEN);
        int scrH = GetSystemMetrics(SM_CYSCREEN);
        if (initW > scrW - 120) initW = std::max(1280, scrW - 120);
        if (initH > scrH - 120) initH = std::max(720, scrH - 120);
    }

    DWORD style = WS_OVERLAPPEDWINDOW;
    RECT wr{ 0, 0, initW, initH };
    AdjustWindowRect(&wr, style, FALSE);

    app.hwnd = CreateWindowExW(
        0, wc.lpszClassName, L"LocalRDP - Connecting...", style,
        CW_USEDEFAULT, CW_USEDEFAULT, wr.right - wr.left, wr.bottom - wr.top,
        nullptr, nullptr, wc.hInstance, nullptr
    );
    if (!app.hwnd) {
        fprintf(stderr, "[Main] CreateWindowExW failed\n");
        return 1;
    }

    if (app.cfg.benchmarkSec <= 0.0) {
        ShowWindow(app.hwnd, SW_SHOW);
        UpdateWindow(app.hwnd);
    }
    AddClipboardFormatListener(app.hwnd);

    if (!app.renderer.initialize(app.hwnd, static_cast<uint32_t>(initW), static_cast<uint32_t>(initH))) {
        fprintf(stderr, "[Main] D3D11Renderer initialize failed\n");
        return 1;
    }

    NetCallbacks cbs;
    cbs.onServerHello = [&](const LrdpServerHello& hello) {
        printf("[Client] ServerHello: pixel=%ux%u logical=%ux%u @ %ufps codec=%u virtual=%u\n",
               hello.width, hello.height, hello.logicalWidth, hello.logicalHeight,
               hello.fps, hello.codec, hello.flags & 1);
        std::lock_guard<std::mutex> lk(app.decodeMutex);
        app.streamW = hello.width;
        app.streamH = hello.height;
        app.logicalW = hello.logicalWidth;
        app.logicalH = hello.logicalHeight;
        app.serverIsVirtual = (hello.flags & 1) != 0;
        app.decoder.initialize(app.renderer.dxgiDeviceManager(), hello.width, hello.height, hello.fps);
    };

    cbs.onVideoFrame = [&](const LrdpVideoFrameMeta& meta, const uint8_t* data, size_t size) {
        app.totalFrames.fetch_add(1);
        app.statBytes.fetch_add(size);
        app.lastEncUs.store(meta.encodeTimeUs);

        std::lock_guard<std::mutex> lk(app.decodeMutex);
        if (meta.width != app.streamW || meta.height != app.streamH) {
            app.streamW = meta.width;
            app.streamH = meta.height;
            app.decoder.initialize(app.renderer.dxgiDeviceManager(), meta.width, meta.height, app.cfg.desiredFps);
        }

        uint64_t t0 = monotonicTimeUs();
        bool isKey = (meta.flags & LRDP_FRAME_FLAG_KEYFRAME) != 0;
        app.decoder.decode(data, size, meta.captureTimeUs, isKey, [&](const DecodedFrame& df) {
            uint64_t decUs = monotonicTimeUs() - t0;
            app.lastDecUs.store(decUs);
            app.decodedFrames.fetch_add(1);
            app.statFrames.fetch_add(1);
            app.renderer.renderFrame(df);

            if (!app.cfg.dumpFramePath.empty() && !app.frameDumped.load() && app.decodedFrames.load() >= 2) {
                if (app.renderer.captureBackbufferToBmp(app.cfg.dumpFramePath)) {
                    app.frameDumped.store(true);
                    printf("[Client] Dumped verified rendered frame -> %s\n", app.cfg.dumpFramePath.c_str());
                }
            }
        });
    };

    cbs.onPong = [&](const LrdpPingPong& pp) {
        uint64_t now = monotonicTimeUs();
        if (now >= pp.clientTimeUs) {
            app.lastRttUs.store(now - pp.clientTimeUs);
        }
    };

    cbs.onClipboardText = [&](const std::string& text) {
        applyRemoteClipboard(app.hwnd, text);
    };

    cbs.onDisconnected = [&]() {
        printf("[Client] Disconnected from server\n");
        if (app.cfg.benchmarkSec > 0.0) {
            app.running.store(false);
        }
    };

    printf("[Client] Connecting to %s:%u ...\n", app.cfg.host.c_str(), app.cfg.port);
    if (!app.net.connectTo(app.cfg.host, app.cfg.port, std::move(cbs))) {
        fprintf(stderr, "[Client] Failed to connect to %s:%u\n", app.cfg.host.c_str(), app.cfg.port);
        return 2;
    }

    LrdpClientHello hello{};
    hello.desiredWidth = app.cfg.desiredWidth;
    hello.desiredHeight = app.cfg.desiredHeight;
    hello.desiredFps = app.cfg.desiredFps;
    hello.desiredBitrate = app.cfg.desiredBitrate;
    hello.codec = LRDP_CODEC_H264;
    hello.scaleFactor = app.cfg.scaleFactor;
    uint32_t helloFlags = (app.cfg.useVirtual ? LRDP_HELLO_FLAG_USE_VIRTUAL_DISPLAY : 0) |
                          (app.cfg.swapCtrlCmd ? LRDP_HELLO_FLAG_SWAP_CTRL_CMD : 0);
    app.net.sendClientHello(hello, helloFlags);
    app.net.sendPing();

    uint64_t startUs = monotonicTimeUs();
    uint64_t lastHudUs = startUs;
    uint64_t lastPingUs = startUs;
    bool inputTested = false;

    MSG msg{};
    while (app.running.load()) {
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            if (msg.message == WM_QUIT) {
                app.running.store(false);
                break;
            }
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }

        uint64_t now = monotonicTimeUs();
        if (now - lastPingUs >= 1000000ULL) {
            app.net.sendPing();
            lastPingUs = now;
        }

        if (app.cfg.testInput && !inputTested && app.decodedFrames.load() >= 1) {
            inputTested = true;
            // Gently move cursor to trigger live Mac UI frame updates & verify CGEvent path
            for (int k = 0; k < 10; ++k) {
                float p = 0.45f + 0.01f * static_cast<float>(k);
                app.net.sendMouseMove(p, 0.50f);
                Sleep(25);
            }
        }

        if (now - lastHudUs >= 500000ULL) {
            double dt = static_cast<double>(now - lastHudUs) / 1000000.0;
            uint64_t sf = app.statFrames.exchange(0);
            uint64_t sb = app.statBytes.exchange(0);
            double fps = static_cast<double>(sf) / dt;
            double mbps = (static_cast<double>(sb) * 8.0 / dt) / 1000000.0;
            double rttMs = static_cast<double>(app.lastRttUs.load()) / 1000.0;
            double encMs = static_cast<double>(app.lastEncUs.load()) / 1000.0;
            double decMs = static_cast<double>(app.lastDecUs.load()) / 1000.0;

            wchar_t title[256];
            swprintf_s(title, L"LocalRDP [%hs] %ux%u | %.1f fps | RTT %.2fms | Enc %.2fms | Dec %.2fms | %.1f Mbps | %s [F11=Full Ctrl+Alt+R=Resize]",
                       app.cfg.host.c_str(), app.streamW, app.streamH, fps, rttMs, encMs, decMs, mbps,
                       app.decoder.isHardwareAccelerated() ? L"NVDEC/DXVA" : L"CPU");
            SetWindowTextW(app.hwnd, title);
            lastHudUs = now;
        }

        if (app.cfg.benchmarkSec > 0.0) {
            double elapsed = static_cast<double>(now - startUs) / 1000000.0;
            if (elapsed >= app.cfg.benchmarkSec) {
                if (!app.cfg.dumpFramePath.empty() && !app.frameDumped.load() && app.decodedFrames.load() >= 1) {
                    if (app.renderer.captureBackbufferToBmp(app.cfg.dumpFramePath)) {
                        app.frameDumped.store(true);
                        printf("[Client] Dumped verified rendered frame -> %s\n", app.cfg.dumpFramePath.c_str());
                    }
                }
                break;
            }
        }
        Sleep(5);
    }

    double totalSec = std::max(0.001, static_cast<double>(monotonicTimeUs() - startUs) / 1000000.0);
    printf("[Benchmark Summary] duration=%.2fs total_rx=%llu decoded=%llu hw_dxva=%s stream=%ux%u virtual=%s rtt=%.2fms enc=%.2fms dec=%.2fms dumped=%s\n",
           totalSec,
           static_cast<unsigned long long>(app.totalFrames.load()),
           static_cast<unsigned long long>(app.decodedFrames.load()),
           app.decoder.isHardwareAccelerated() ? "YES" : "NO",
           app.streamW, app.streamH,
           app.serverIsVirtual ? "YES" : "NO",
           static_cast<double>(app.lastRttUs.load()) / 1000.0,
           static_cast<double>(app.lastEncUs.load()) / 1000.0,
           static_cast<double>(app.lastDecUs.load()) / 1000.0,
           app.frameDumped.load() ? "YES" : "NO");

    RemoveClipboardFormatListener(app.hwnd);
    app.net.disconnect();
    app.decoder.shutdown();
    app.renderer.shutdown();
    DestroyWindow(app.hwnd);
    CoUninitialize();
    timeEndPeriod(1);

    return (app.cfg.benchmarkSec > 0.0 && app.decodedFrames.load() == 0) ? 3 : 0;
}
