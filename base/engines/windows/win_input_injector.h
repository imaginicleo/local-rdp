#pragma once
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cstdint>
#include <string>
#include "local_rdp_proto.h"

namespace lrdp::win {

/// Injects remote mouse, keyboard, Unicode (Chinese IME), and clipboard events into Windows via SendInput.
class WinInputInjector {
public:
    void setDesktopRect(RECT rc) { rect_ = rc; }

    void injectMouseMove(float normX, float normY);
    void injectMouseButton(float normX, float normY, uint8_t button, bool down);
    void injectMouseWheel(float normX, float normY, int32_t deltaX, int32_t deltaY);
    void injectKeyEvent(uint16_t scanCode, uint16_t vkCode, uint32_t flags);
    void injectUnicodeEvent(uint16_t utf16Unit, bool down);
    void applyRemoteClipboard(const std::string& utf8);
    void releaseAll();

private:
    void normToVirtualDesktop(float nx, float ny, LONG& outX, LONG& outY) const;
    RECT rect_{ 0, 0, 1920, 1080 };
};

} // namespace lrdp::win
