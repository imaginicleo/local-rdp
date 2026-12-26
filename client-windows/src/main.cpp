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
#include "AudioPlayer.h"
#include "TopBar.h"

namespace {

struct ClientConfig {
    std::string host = "127.0.0.1";
    uint16_t port = LRDP_DEFAULT_PORT;
    uint32_t desiredWidth = 0;       // 0 = auto detect current monitor
    uint32_t desiredHeight = 0;      // 0 = auto detect current monitor
    uint32_t desiredFps = 0;         // 0 = auto detect current monitor refresh rate (e.g. 160Hz)
    uint32_t desiredBitrate = 200000000; // 200 Mbps default for 2.5GbE direct link
    uint32_t scaleFactor = 0;        // 0 = auto HiDPI, or 100/125/150/200
    LrdpCodec codec = LRDP_CODEC_HEVC_10BIT;
    bool useVirtual = true;
    bool enableAudio = true;
    bool startFullscreen = false;
    bool autoReconnect = true;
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
    AudioPlayer audio;
    TopBar topBar;

    std::mutex decodeMutex;
    uint32_t streamW = 0;
    uint32_t streamH = 0;
    uint32_t logicalW = 0;
    uint32_t logicalH = 0;
    uint32_t activeFps = 60;
    LrdpCodec activeCodec = LRDP_CODEC_HEVC_10BIT;
    uint32_t currentScalePct = 125;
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
    std::atomic<bool> needReconnect{false};
    std::atomic<uint32_t> reconnectAttempts{0};

    bool fullscreen = false;
    bool keyGrabEnabled = true; // In fullscreen, capture Win & Alt+Tab -> Mac (escape via F11 / Ctrl+Alt+F / Ctrl+Alt+K / TopBar)
    bool localCursorMode = true; // 0ms instant Windows local cursor (hides Mac server cursor; toggleable on TopBar or Ctrl+Alt+C)
    HHOOK kbHook = nullptr;
    WINDOWPLACEMENT prevPlacement{sizeof(WINDOWPLACEMENT)};

    std::mutex clipMutex;
    std::string lastRemoteClipboard;
};

static AppState* gApp = nullptr;

LRESULT CALLBACK LowLevelKeyboardProc(int nCode, WPARAM wParam, LPARAM lParam) {
    if (nCode == HC_ACTION && gApp && gApp->fullscreen && gApp->keyGrabEnabled &&
        gApp->net.isConnected() && GetForegroundWindow() == gApp->hwnd) {
        const auto* kb = reinterpret_cast<const KBDLLHOOKSTRUCT*>(lParam);
        const bool down = (wParam == WM_KEYDOWN || wParam == WM_SYSKEYDOWN);
        const bool ctrl = (GetAsyncKeyState(VK_CONTROL) & 0x8000) != 0;
        const bool alt = (GetAsyncKeyState(VK_MENU) & 0x8000) != 0;

        // NEVER intercept local escape / control hotkeys!
        if (kb->vkCode == VK_F11) return CallNextHookEx(nullptr, nCode, wParam, lParam);
        if (ctrl && alt && (kb->vkCode == 'F' || kb->vkCode == 'K' || kb->vkCode == 'M' ||
                            kb->vkCode == 'R' || kb->vkCode == 'H' || kb->vkCode == 'S' ||
                            kb->vkCode == 'C' || kb->vkCode == VK_DELETE)) {
            return CallNextHookEx(nullptr, nCode, wParam, lParam);
        }

        // Intercept Windows system keys (Win key, Alt+Tab, Alt+Esc, Alt+Space) and forward directly to Mac!
        const bool isWinKey = (kb->vkCode == VK_LWIN || kb->vkCode == VK_RWIN);
        const bool isAltCombo = alt && (kb->vkCode == VK_TAB || kb->vkCode == VK_ESCAPE || kb->vkCode == VK_SPACE);
        if (isWinKey || isAltCombo) {
            uint16_t scan = static_cast<uint16_t>(kb->scanCode & 0xFF);
            bool extended = (kb->flags & LLKHF_EXTENDED) != 0;
            uint32_t flags = (down ? LRDP_KEY_FLAG_DOWN : 0) | (extended ? LRDP_KEY_FLAG_EXTENDED : 0);
            gApp->net.sendKeyEvent(scan, static_cast<uint16_t>(kb->vkCode), flags);
            return 1; // Consume so Windows doesn't open Start Menu / Alt+Tab switcher
        }
    }
    return CallNextHookEx(nullptr, nCode, wParam, lParam);
}

void updateKeyGrabHook() {
    if (!gApp) return;
    bool shouldHook = gApp->fullscreen && gApp->keyGrabEnabled;
    if (shouldHook && !gApp->kbHook) {
        gApp->kbHook = SetWindowsHookExW(WH_KEYBOARD_LL, LowLevelKeyboardProc, GetModuleHandleW(nullptr), 0);
    } else if (!shouldHook && gApp->kbHook) {
        UnhookWindowsHookEx(gApp->kbHook);
        gApp->kbHook = nullptr;
    }
}

void queryMonitorMode(HWND hwnd, uint32_t& outW, uint32_t& outH, uint32_t& outHz) {
    outW = 2560; outH = 1440; outHz = 60;
    HMONITOR mon = hwnd ? MonitorFromWindow(hwnd, MONITOR_DEFAULTTOPRIMARY)
                        : MonitorFromPoint({0, 0}, MONITOR_DEFAULTTOPRIMARY);
    MONITORINFOEXW mi{};
    mi.cbSize = sizeof(mi);
    if (GetMonitorInfoW(mon, &mi)) {
        outW = static_cast<uint32_t>(std::max(640L, mi.rcMonitor.right - mi.rcMonitor.left)) & ~1U;
        outH = static_cast<uint32_t>(std::max(480L, mi.rcMonitor.bottom - mi.rcMonitor.top)) & ~1U;
        DEVMODEW dm{};
        dm.dmSize = sizeof(dm);
        if (EnumDisplaySettingsW(mi.szDevice, ENUM_CURRENT_SETTINGS, &dm)) {
            if (dm.dmPelsWidth >= 640 && dm.dmPelsHeight >= 480) {
                outW = dm.dmPelsWidth & ~1U;
                outH = dm.dmPelsHeight & ~1U;
            }
            if (dm.dmDisplayFrequency >= 30 && dm.dmDisplayFrequency <= 240) {
                outHz = dm.dmDisplayFrequency;
            }
        }
    }
}

uint32_t recommendedScaleForWidth(uint32_t w) {
    if (w >= 3600) return 150; // 4K -> 2560x1440 HiDPI (press Ctrl+Alt+H to toggle 200%/100%)
    if (w >= 2400) return 125; // 2K -> 2048x1152 HiDPI
    return 100;
}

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
            updateKeyGrabHook();
            gApp->topBar.setFullscreenActive(true, hwnd);
            // Auto-adapt Mac virtual display to this monitor's native physical resolution & refresh rate!
            if (gApp->net.isConnected()) {
                uint32_t mw = 0, mh = 0, mhz = 60;
                queryMonitorMode(hwnd, mw, mh, mhz);
                uint32_t targetHz = gApp->cfg.desiredFps ? gApp->cfg.desiredFps : mhz;
                uint32_t targetScale = gApp->cfg.scaleFactor ? gApp->cfg.scaleFactor : recommendedScaleForWidth(mw);
                gApp->currentScalePct = targetScale;
                printf("[Client] Fullscreen auto-adapt -> %ux%u @ %uHz (HiDPI %u%%)\n", mw, mh, targetHz, targetScale);
                gApp->net.sendResizeRequest(mw, mh, targetScale, targetHz);
            }
        }
    } else {
        SetWindowLongW(hwnd, GWL_STYLE, style | WS_OVERLAPPEDWINDOW);
        SetWindowPlacement(hwnd, &gApp->prevPlacement);
        SetWindowPos(hwnd, nullptr, 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
        gApp->fullscreen = false;
        updateKeyGrabHook();
        gApp->topBar.setFullscreenActive(false, hwnd);
    }
}

void requestResizeToWindow(HWND hwnd) {
    if (!gApp || !gApp->net.isConnected()) return;
    RECT rc{};
    GetClientRect(hwnd, &rc);
    uint32_t mw = 0, mh = 0, mhz = 60;
    queryMonitorMode(hwnd, mw, mh, mhz);
    uint32_t w = static_cast<uint32_t>(std::max(640L, rc.right - rc.left)) & ~1U;
    uint32_t h = static_cast<uint32_t>(std::max(480L, rc.bottom - rc.top)) & ~1U;
    uint32_t targetHz = gApp->cfg.desiredFps ? gApp->cfg.desiredFps : mhz;
    uint32_t targetScale = gApp->currentScalePct ? gApp->currentScalePct : recommendedScaleForWidth(w);
    printf("[Client] Requesting Mac virtual display resize -> %ux%u @ %uHz (HiDPI %u%%)\n",
           w, h, targetHz, targetScale);
    gApp->net.sendResizeRequest(w, h, targetScale, targetHz);
}

void cycleHiDPIScale(HWND hwnd) {
    if (!gApp || !gApp->net.isConnected()) return;
    static const uint32_t kScales[] = { 100, 125, 150, 200 };
    uint32_t next = 125;
    for (size_t i = 0; i < std::size(kScales); ++i) {
        if (kScales[i] == gApp->currentScalePct) {
            next = kScales[(i + 1) % std::size(kScales)];
            break;
        }
    }
    gApp->currentScalePct = next;
    uint32_t w = gApp->streamW ? gApp->streamW : 2560;
    uint32_t h = gApp->streamH ? gApp->streamH : 1440;
    uint32_t mw = 0, mh = 0, mhz = 60;
    queryMonitorMode(hwnd, mw, mh, mhz);
    uint32_t targetHz = gApp->cfg.desiredFps ? gApp->cfg.desiredFps : mhz;
    printf("[Client] Cycling HiDPI scale -> %u%% (%ux%u @ %uHz)\n", next, w, h, targetHz);
    gApp->net.sendResizeRequest(w, h, next, targetHz);
}

LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (!gApp) return DefWindowProcW(hwnd, msg, wParam, lParam);

    switch (msg) {
    case WM_SETCURSOR:
        if (LOWORD(lParam) == HTCLIENT) {
            if (gApp->localCursorMode) {
                SetCursor(LoadCursorW(nullptr, IDC_ARROW));
            } else {
                SetCursor(nullptr);
            }
            return TRUE;
        }
        break;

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
        int mx = GET_X_LPARAM(lParam);
        int my = GET_Y_LPARAM(lParam);
        gApp->topBar.notifyParentMouseMove(mx, my, gApp->fullscreen);
        float nx = 0.0f, ny = 0.0f;
        if (gApp->renderer.mapClientToNormalized(mx, my, nx, ny)) {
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
        if (down && ctrl && alt && wParam == 'H') {
            cycleHiDPIScale(hwnd);
            return 0;
        }
        if (down && ctrl && alt && wParam == 'S') {
            float cur = gApp->renderer.sharpness();
            float next = (cur < 0.1f) ? 0.45f : ((cur < 0.6f) ? 0.80f : 0.0f);
            gApp->renderer.setSharpness(next);
            printf("[Client] CAS Sharpness -> %.2f\n", next);
            gApp->topBar.forceShow();
            return 0;
        }
        if (down && ctrl && alt && wParam == 'C') {
            gApp->localCursorMode = !gApp->localCursorMode;
            if (gApp->net.isConnected()) {
                gApp->net.sendCursorMode(!gApp->localCursorMode);
            }
            SetCursor(gApp->localCursorMode ? LoadCursorW(nullptr, IDC_ARROW) : nullptr);
            gApp->topBar.forceShow();
            return 0;
        }
        if (down && ctrl && alt && wParam == 'K') {
            gApp->keyGrabEnabled = !gApp->keyGrabEnabled;
            updateKeyGrabHook();
            gApp->topBar.forceShow();
            return 0;
        }
        if (down && ctrl && alt && wParam == 'M') {
            ShowWindow(hwnd, SW_MINIMIZE);
            return 0;
        }

        // Let Windows IME process VK_PROCESSKEY cleanly so WM_CHAR delivers Chinese text
        if (wParam == VK_PROCESSKEY) {
            return DefWindowProcW(hwnd, msg, wParam, lParam);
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

    case WM_CHAR: {
        // Non-ASCII characters (Chinese IME, CJK punctuation, emoji surrogate pairs) -> Unicode injection
        uint16_t ch = static_cast<uint16_t>(wParam);
        if (ch >= 0x80) {
            gApp->net.sendUnicodeEvent(ch, true);
            gApp->net.sendUnicodeEvent(ch, false);
        }
        return 0;
    }

    case WM_KILLFOCUS: {
        // Release all modifier keys on Mac whenever Windows window loses focus (prevents stuck Option/Alt -> garbled chars!)
        if (gApp->net.isConnected()) {
            static const struct { uint16_t scan; uint16_t vk; uint32_t ext; } kMods[] = {
                { 0x2A, VK_LSHIFT,   0 },
                { 0x36, VK_RSHIFT,   LRDP_KEY_FLAG_EXTENDED },
                { 0x1D, VK_LCONTROL, 0 },
                { 0x1D, VK_RCONTROL, LRDP_KEY_FLAG_EXTENDED },
                { 0x38, VK_LMENU,    0 },
                { 0x38, VK_RMENU,    LRDP_KEY_FLAG_EXTENDED },
                { 0x5B, VK_LWIN,     LRDP_KEY_FLAG_EXTENDED },
                { 0x5C, VK_RWIN,     LRDP_KEY_FLAG_EXTENDED },
            };
            for (const auto& m : kMods) {
                gApp->net.sendKeyEvent(m.scan, m.vk, m.ext); // down=0 -> key up
            }
        }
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
        else if (a == "--codec" && i + 1 < argc) {
            std::string cv = argv[++i];
            if (cv == "hevc10" || cv == "h265-10" || cv == "10bit") c.codec = LRDP_CODEC_HEVC_10BIT;
            else if (cv == "hevc" || cv == "h265") c.codec = LRDP_CODEC_HEVC;
            else if (cv == "h264" || cv == "avc") c.codec = LRDP_CODEC_H264;
        }
        else if (a == "--virtual") c.useVirtual = true;
        else if (a == "--no-audio") c.enableAudio = false;
        else if (a == "--fullscreen") c.startFullscreen = true;
        else if (a == "--no-reconnect") c.autoReconnect = false;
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

    if (app.cfg.benchmarkSec <= 0.0) {
        TopBarCallbacks tbCbs;
        tbCbs.onToggleKeyGrab = [&]() {
            app.keyGrabEnabled = !app.keyGrabEnabled;
            updateKeyGrabHook();
        };
        tbCbs.onToggleLocalCursor = [&]() {
            app.localCursorMode = !app.localCursorMode;
            if (app.net.isConnected()) {
                app.net.sendCursorMode(!app.localCursorMode);
            }
        };
        tbCbs.onSendF11 = [&]() {
            if (app.net.isConnected()) {
                app.net.sendKeyEvent(0x57, VK_F11, LRDP_KEY_FLAG_DOWN);
                app.net.sendKeyEvent(0x57, VK_F11, 0);
            }
        };
        tbCbs.onCycleHiDPI = [&]() { cycleHiDPIScale(app.hwnd); };
        tbCbs.onMinimize = [&]() { ShowWindow(app.hwnd, SW_MINIMIZE); };
        tbCbs.onToggleFullscreen = [&]() { toggleFullscreen(app.hwnd); };
        tbCbs.onClose = [&]() { PostMessageW(app.hwnd, WM_CLOSE, 0, 0); };
        app.topBar.create(app.hwnd, std::move(tbCbs));
    }

    if (app.cfg.enableAudio && app.cfg.benchmarkSec <= 0.0) {
        app.audio.initialize(48000, 2, 16);
    }

    uint32_t monW = 0, monH = 0, monHz = 60;
    queryMonitorMode(app.hwnd, monW, monH, monHz);
    uint32_t reqW = app.cfg.desiredWidth ? app.cfg.desiredWidth : monW;
    uint32_t reqH = app.cfg.desiredHeight ? app.cfg.desiredHeight : monH;
    uint32_t reqFps = app.cfg.desiredFps ? app.cfg.desiredFps : monHz;
    uint32_t reqScale = app.cfg.scaleFactor ? app.cfg.scaleFactor : recommendedScaleForWidth(reqW);
    app.currentScalePct = reqScale;
    app.activeFps = reqFps;
    app.activeCodec = app.cfg.codec;

    if (app.cfg.startFullscreen && app.cfg.benchmarkSec <= 0.0) {
        toggleFullscreen(app.hwnd);
    }

    auto makeCallbacks = [&]() -> NetCallbacks {
        NetCallbacks cbs;
        cbs.onServerHello = [&](const LrdpServerHello& hello) {
            LrdpCodec srvCodec = static_cast<LrdpCodec>(hello.codec ? hello.codec : static_cast<uint32_t>(LRDP_CODEC_H264));
            printf("[Client] ServerHello: pixel=%ux%u logical=%ux%u @ %ufps codec=%u virtual=%u\n",
                   hello.width, hello.height, hello.logicalWidth, hello.logicalHeight,
                   hello.fps, hello.codec, hello.flags & 1);
            std::lock_guard<std::mutex> lk(app.decodeMutex);
            app.streamW = hello.width;
            app.streamH = hello.height;
            app.logicalW = hello.logicalWidth;
            app.logicalH = hello.logicalHeight;
            app.activeFps = hello.fps ? hello.fps : reqFps;
            app.activeCodec = srvCodec;
            app.serverIsVirtual = (hello.flags & 1) != 0;
            app.decoder.initialize(app.renderer.dxgiDeviceManager(), hello.width, hello.height, app.activeFps, srvCodec);
        };

        cbs.onVideoFrame = [&](const LrdpVideoFrameMeta& meta, const uint8_t* data, size_t size) {
            app.totalFrames.fetch_add(1);
            app.statBytes.fetch_add(size);
            app.lastEncUs.store(meta.encodeTimeUs);

            std::lock_guard<std::mutex> lk(app.decodeMutex);
            LrdpCodec frameCodec = (meta.flags & LRDP_FRAME_FLAG_10BIT) ? LRDP_CODEC_HEVC_10BIT
                                 : ((meta.flags & LRDP_FRAME_FLAG_HEVC) ? LRDP_CODEC_HEVC : LRDP_CODEC_H264);
            if (meta.width != app.streamW || meta.height != app.streamH || frameCodec != app.activeCodec) {
                app.streamW = meta.width;
                app.streamH = meta.height;
                app.activeCodec = frameCodec;
                app.decoder.initialize(app.renderer.dxgiDeviceManager(), meta.width, meta.height, app.activeFps, frameCodec);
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

        cbs.onAudioPcm = [&](const LrdpAudioMeta&, const uint8_t* pcm, size_t bytes) {
            if (app.audio.isReady()) {
                app.audio.pushPcm(pcm, bytes);
            }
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
            if (app.cfg.benchmarkSec > 0.0 || !app.cfg.autoReconnect) {
                app.running.store(false);
                PostMessageW(app.hwnd, WM_CLOSE, 0, 0);
            } else {
                app.needReconnect.store(true);
            }
        };
        return cbs;
    };

    auto connectAndHandshake = [&](uint32_t w, uint32_t h, uint32_t fps, uint32_t scale) -> bool {
        if (!app.net.connectTo(app.cfg.host, app.cfg.port, makeCallbacks())) {
            return false;
        }
        LrdpClientHello hello{};
        hello.desiredWidth = w;
        hello.desiredHeight = h;
        hello.desiredFps = fps;
        hello.desiredBitrate = app.cfg.desiredBitrate;
        hello.codec = static_cast<uint32_t>(app.cfg.codec);
        hello.scaleFactor = scale;
        uint32_t helloFlags = (app.cfg.useVirtual ? LRDP_HELLO_FLAG_USE_VIRTUAL_DISPLAY : 0) |
                              (app.cfg.swapCtrlCmd ? LRDP_HELLO_FLAG_SWAP_CTRL_CMD : 0) |
                              (app.cfg.enableAudio ? LRDP_HELLO_FLAG_ENABLE_AUDIO : 0) |
                              LRDP_HELLO_FLAG_AUTO_SHORTCUTS |
                              (app.localCursorMode ? LRDP_HELLO_FLAG_LOCAL_CURSOR : 0);
        app.net.sendClientHello(hello, helloFlags);
        app.net.sendPing();
        app.needReconnect.store(false);
        app.reconnectAttempts.store(0);
        return true;
    };

    printf("[Client] Connecting to %s:%u (requesting %ux%u @ %uHz, scale=%u%%, codec=%u, %uMbps) ...\n",
           app.cfg.host.c_str(), app.cfg.port, reqW, reqH, reqFps, reqScale,
           static_cast<uint32_t>(app.cfg.codec), app.cfg.desiredBitrate / 1000000U);
    if (!connectAndHandshake(reqW, reqH, reqFps, reqScale)) {
        fprintf(stderr, "[Client] Failed to connect to %s:%u\n", app.cfg.host.c_str(), app.cfg.port);
        return 2;
    }

    uint64_t startUs = monotonicTimeUs();
    uint64_t lastHudUs = startUs;
    uint64_t lastPingUs = startUs;
    uint64_t lastReconnectUs = 0;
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
        if (app.needReconnect.load() && (now - lastReconnectUs >= 1500000ULL)) {
            lastReconnectUs = now;
            uint32_t attempt = app.reconnectAttempts.fetch_add(1) + 1;
            wchar_t reconTitle[160];
            swprintf_s(reconTitle, L"LocalRDP v2 [%hs] Reconnecting (#%u)...", app.cfg.host.c_str(), attempt);
            SetWindowTextW(app.hwnd, reconTitle);
            app.topBar.forceShow();
            app.topBar.tick(reconTitle, app.currentScalePct, app.keyGrabEnabled, app.localCursorMode);

            uint32_t rw = app.streamW ? app.streamW : reqW;
            uint32_t rh = app.streamH ? app.streamH : reqH;
            uint32_t rfps = app.activeFps ? app.activeFps : reqFps;
            printf("[Client] Auto-reconnecting to %s:%u (attempt #%u) ...\n", app.cfg.host.c_str(), app.cfg.port, attempt);
            if (connectAndHandshake(rw, rh, rfps, app.currentScalePct)) {
                printf("[Client] Reconnected successfully!\n");
            }
        }

        if (app.net.isConnected() && now - lastPingUs >= 1000000ULL) {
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

            const wchar_t* codecTag = (app.activeCodec == LRDP_CODEC_HEVC_10BIT) ? L"HEVC10"
                                    : (app.activeCodec == LRDP_CODEC_HEVC ? L"HEVC" : L"H264");
            const wchar_t* fmtTag = (app.decoder.outputFormat() == DXGI_FORMAT_P010) ? L"P010" : L"NV12";
            wchar_t title[320];
            swprintf_s(title, L"LocalRDP v2 [%hs] %ux%u@%uHz (%s/%s) | %.1f fps | RTT %.2fms | Enc %.2fms | Dec %.2fms | %.1f Mbps | %s [F11=Full Ctrl+Alt+R=Resize Ctrl+Alt+H=HiDPI %u%%]",
                       app.cfg.host.c_str(), app.streamW, app.streamH, app.activeFps, codecTag, fmtTag,
                       fps, rttMs, encMs, decMs, mbps,
                       app.decoder.isHardwareAccelerated() ? L"NVDEC/DXVA" : L"CPU",
                       app.currentScalePct);
            SetWindowTextW(app.hwnd, title);

            wchar_t barStatus[160];
            swprintf_s(barStatus, L"%hs | %ux%u@%uHz %s | %.0f fps | %.1fms",
                       app.cfg.host.c_str(), app.streamW, app.streamH, app.activeFps, codecTag, fps, rttMs + decMs);
            app.topBar.tick(barStatus, app.currentScalePct, app.keyGrabEnabled, app.localCursorMode);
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
        // Zero-latency wakeup on any mouse/keyboard/window message (instead of Sleep(5)!)
        MsgWaitForMultipleObjects(0, nullptr, FALSE, 5, QS_ALLINPUT);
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

    if (app.kbHook) {
        UnhookWindowsHookEx(app.kbHook);
        app.kbHook = nullptr;
    }
    RemoveClipboardFormatListener(app.hwnd);
    app.net.disconnect();
    app.decoder.shutdown();
    app.renderer.shutdown();
    DestroyWindow(app.hwnd);
    CoUninitialize();
    timeEndPeriod(1);

    return (app.cfg.benchmarkSec > 0.0 && app.decodedFrames.load() == 0) ? 3 : 0;
}
