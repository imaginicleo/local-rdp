#include "win_input_injector.h"
#include <algorithm>
#include <cstring>

namespace lrdp::win {

void WinInputInjector::normToVirtualDesktop(float nx, float ny, LONG& outX, LONG& outY) const {
    float cx = std::clamp(nx, 0.0f, 1.0f);
    float cy = std::clamp(ny, 0.0f, 1.0f);

    double px = static_cast<double>(rect_.left) + cx * static_cast<double>(std::max(1L, rect_.right - rect_.left - 1));
    double py = static_cast<double>(rect_.top) + cy * static_cast<double>(std::max(1L, rect_.bottom - rect_.top - 1));

    int vLeft = GetSystemMetrics(SM_XVIRTUALSCREEN);
    int vTop = GetSystemMetrics(SM_YVIRTUALSCREEN);
    int vW = std::max(1, GetSystemMetrics(SM_CXVIRTUALSCREEN));
    int vH = std::max(1, GetSystemMetrics(SM_CYVIRTUALSCREEN));

    outX = static_cast<LONG>(((px - vLeft) * 65535.0) / static_cast<double>(std::max(1, vW - 1)));
    outY = static_cast<LONG>(((py - vTop) * 65535.0) / static_cast<double>(std::max(1, vH - 1)));
}

void WinInputInjector::injectMouseMove(float normX, float normY) {
    LONG vx = 0, vy = 0;
    normToVirtualDesktop(normX, normY, vx, vy);
    INPUT inp{};
    inp.type = INPUT_MOUSE;
    inp.mi.dx = vx;
    inp.mi.dy = vy;
    inp.mi.dwFlags = MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_VIRTUALDESK;
    SendInput(1, &inp, sizeof(inp));
}

void WinInputInjector::injectMouseButton(float normX, float normY, uint8_t button, bool down) {
    injectMouseMove(normX, normY);
    INPUT inp{};
    inp.type = INPUT_MOUSE;
    switch (button) {
    case LRDP_MOUSE_LEFT:   inp.mi.dwFlags = down ? MOUSEEVENTF_LEFTDOWN : MOUSEEVENTF_LEFTUP; break;
    case LRDP_MOUSE_RIGHT:  inp.mi.dwFlags = down ? MOUSEEVENTF_RIGHTDOWN : MOUSEEVENTF_RIGHTUP; break;
    case LRDP_MOUSE_MIDDLE: inp.mi.dwFlags = down ? MOUSEEVENTF_MIDDLEDOWN : MOUSEEVENTF_MIDDLEUP; break;
    case LRDP_MOUSE_X1:
        inp.mi.dwFlags = down ? MOUSEEVENTF_XDOWN : MOUSEEVENTF_XUP;
        inp.mi.mouseData = XBUTTON1;
        break;
    case LRDP_MOUSE_X2:
        inp.mi.dwFlags = down ? MOUSEEVENTF_XDOWN : MOUSEEVENTF_XUP;
        inp.mi.mouseData = XBUTTON2;
        break;
    default: return;
    }
    SendInput(1, &inp, sizeof(inp));
}

void WinInputInjector::injectMouseWheel(float normX, float normY, int32_t deltaX, int32_t deltaY) {
    injectMouseMove(normX, normY);
    if (deltaY != 0) {
        INPUT inp{};
        inp.type = INPUT_MOUSE;
        inp.mi.dwFlags = MOUSEEVENTF_WHEEL;
        inp.mi.mouseData = static_cast<DWORD>(deltaY);
        SendInput(1, &inp, sizeof(inp));
    }
    if (deltaX != 0) {
        INPUT inp{};
        inp.type = INPUT_MOUSE;
        inp.mi.dwFlags = MOUSEEVENTF_HWHEEL;
        inp.mi.mouseData = static_cast<DWORD>(deltaX);
        SendInput(1, &inp, sizeof(inp));
    }
}

void WinInputInjector::injectKeyEvent(uint16_t scanCode, uint16_t vkCode, uint32_t flags) {
    const bool down = (flags & LRDP_KEY_FLAG_DOWN) != 0;
    const bool ext = (flags & LRDP_KEY_FLAG_EXTENDED) != 0;

    INPUT inp{};
    inp.type = INPUT_KEYBOARD;
    if (scanCode != 0) {
        inp.ki.wScan = scanCode;
        inp.ki.dwFlags = KEYEVENTF_SCANCODE | (ext ? KEYEVENTF_EXTENDEDKEY : 0) | (down ? 0 : KEYEVENTF_KEYUP);
    } else if (vkCode != 0) {
        inp.ki.wVk = vkCode;
        inp.ki.dwFlags = (ext ? KEYEVENTF_EXTENDEDKEY : 0) | (down ? 0 : KEYEVENTF_KEYUP);
    } else {
        return;
    }
    SendInput(1, &inp, sizeof(inp));
}

void WinInputInjector::injectUnicodeEvent(uint16_t utf16Unit, bool down) {
    INPUT inp{};
    inp.type = INPUT_KEYBOARD;
    inp.ki.wScan = utf16Unit;
    inp.ki.dwFlags = KEYEVENTF_UNICODE | (down ? 0 : KEYEVENTF_KEYUP);
    SendInput(1, &inp, sizeof(inp));
}

void WinInputInjector::applyRemoteClipboard(const std::string& utf8) {
    if (utf8.empty()) return;
    int len = MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(), static_cast<int>(utf8.size()), nullptr, 0);
    if (len <= 0) return;
    std::wstring w(static_cast<size_t>(len), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(), static_cast<int>(utf8.size()), w.data(), len);

    if (!OpenClipboard(nullptr)) return;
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

void WinInputInjector::releaseAll() {
    static const WORD kMods[] = { VK_LSHIFT, VK_RSHIFT, VK_LCONTROL, VK_RCONTROL, VK_LMENU, VK_RMENU, VK_LWIN, VK_RWIN };
    for (WORD vk : kMods) {
        INPUT inp{};
        inp.type = INPUT_KEYBOARD;
        inp.ki.wVk = vk;
        inp.ki.dwFlags = KEYEVENTF_KEYUP;
        SendInput(1, &inp, sizeof(inp));
    }
}

} // namespace lrdp::win
