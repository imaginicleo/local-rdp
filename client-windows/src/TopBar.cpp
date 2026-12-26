#include "TopBar.h"
#include <windowsx.h>
#include <cstdio>

namespace {
constexpr wchar_t kTopBarClassName[] = L"LocalRDPTopHoverBarClass";
}

TopBar::~TopBar() {
    destroy();
}

bool TopBar::create(HWND ownerHwnd, TopBarCallbacks callbacks) {
    destroy();
    ownerHwnd_ = ownerHwnd;
    cbs_ = std::move(callbacks);

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = TopBar::WndProc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = kTopBarClassName;
    RegisterClassExW(&wc);

    UINT dpi = ownerHwnd ? GetDpiForWindow(ownerHwnd) : 96;
    if (dpi < 96) dpi = 96;
    auto sc = [&](int v) -> int { return MulDiv(v, static_cast<int>(dpi), 96); };
    barW_ = sc(820);
    barH_ = sc(34);

    font_ = CreateFontW(
        -sc(13), 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE,
        DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
        CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Segoe UI"
    );

    hwnd_ = CreateWindowExW(
        WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_LAYERED | WS_EX_NOACTIVATE,
        kTopBarClassName, L"",
        WS_POPUP,
        0, 0, barW_, barH_,
        ownerHwnd_, nullptr, GetModuleHandleW(nullptr), this
    );
    if (!hwnd_) {
        fprintf(stderr, "[TopBar] CreateWindowExW failed err=%lu\n", GetLastError());
        return false;
    }

    // Subtle dark frosted glass opacity (235 / 255 ~ 92%)
    SetLayeredWindowAttributes(hwnd_, 0, 238, LWA_ALPHA);

    // Rounded bottom corners via window region
    HRGN rgn = CreateRoundRectRgn(0, -sc(10), barW_ + 1, barH_ + 1, sc(14), sc(14));
    SetWindowRgn(hwnd_, rgn, TRUE);

    layoutButtons();
    return true;
}

void TopBar::destroy() {
    if (hwnd_) {
        DestroyWindow(hwnd_);
        hwnd_ = nullptr;
    }
    if (font_) {
        DeleteObject(font_);
        font_ = nullptr;
    }
    visible_ = false;
    fullscreenActive_ = false;
}

void TopBar::layoutButtons() {
    UINT dpi = ownerHwnd_ ? GetDpiForWindow(ownerHwnd_) : 96;
    if (dpi < 96) dpi = 96;
    auto sc = [&](int v) -> int { return MulDiv(v, static_cast<int>(dpi), 96); };

    int pad = sc(6);
    int top = sc(4);
    int btnH = barH_ - sc(8);
    int gap = sc(4);

    rcPin_ = { pad, top, pad + sc(34), top + btnH };
    rcGrab_ = { rcPin_.right + gap, top, rcPin_.right + gap + sc(78), top + btnH };
    rcCursor_ = { rcGrab_.right + gap, top, rcGrab_.right + gap + sc(86), top + btnH };
    rcF11_ = { rcCursor_.right + gap, top, rcCursor_.right + gap + sc(36), top + btnH };

    int x = barW_ - pad;
    rcClose_ = { x - sc(34), top, x, top + btnH };
    x -= sc(34) + gap;
    rcRestore_ = { x - sc(34), top, x, top + btnH };
    x -= sc(34) + gap;
    rcMin_ = { x - sc(34), top, x, top + btnH };
    x -= sc(34) + gap;
    rcHiDPI_ = { x - sc(84), top, x, top + btnH };

    rcText_ = { rcF11_.right + sc(8), top, rcHiDPI_.left - sc(8), top + btnH };
}

void TopBar::repositionOnMonitor(HWND ownerHwnd) {
    if (!hwnd_) return;
    HMONITOR mon = MonitorFromWindow(ownerHwnd ? ownerHwnd : ownerHwnd_, MONITOR_DEFAULTTOPRIMARY);
    MONITORINFO mi{ sizeof(mi) };
    if (GetMonitorInfoW(mon, &mi)) {
        int monW = mi.rcMonitor.right - mi.rcMonitor.left;
        int left = mi.rcMonitor.left + (monW - barW_) / 2;
        int top = mi.rcMonitor.top;
        SetWindowPos(hwnd_, HWND_TOPMOST, left, top, barW_, barH_,
                     SWP_NOACTIVATE | (visible_ ? SWP_SHOWWINDOW : SWP_HIDEWINDOW));
    }
}

void TopBar::setFullscreenActive(bool active, HWND ownerHwnd) {
    fullscreenActive_ = active;
    ownerHwnd_ = ownerHwnd;
    if (!hwnd_) return;
    if (active) {
        repositionOnMonitor(ownerHwnd);
        showBar(); // Briefly show when entering fullscreen so user immediately sees how to exit
        lastHoverTick_ = GetTickCount64();
    } else {
        hideBar();
    }
}

void TopBar::notifyParentMouseMove(int /*clientX*/, int clientY, bool isFullscreen) {
    if (!hwnd_ || !isFullscreen) return;
    if (clientY <= 12) {
        lastHoverTick_ = GetTickCount64();
        if (!visible_) {
            repositionOnMonitor(ownerHwnd_);
            showBar();
        }
    } else if (visible_ && !pinned_ && !mouseInside_ && clientY > barH_ + 24) {
        if (GetTickCount64() - lastHoverTick_ > 600) {
            hideBar();
        }
    }
}

void TopBar::forceShow() {
    if (!hwnd_) return;
    lastHoverTick_ = GetTickCount64();
    repositionOnMonitor(ownerHwnd_);
    showBar();
}

void TopBar::tick(const std::wstring& statusText, uint32_t hiDPIScalePct, bool keyGrabActive, bool localCursorMode) {
    if (!hwnd_) return;
    statusText_ = statusText;
    hiDPIScalePct_ = hiDPIScalePct;
    keyGrabActive_ = keyGrabActive;
    localCursorMode_ = localCursorMode;

    if (visible_ && fullscreenActive_) {
        // Auto-hide 2.8s after entering fullscreen or leaving bar (unless pinned or hovered)
        if (!pinned_ && !mouseInside_) {
            POINT pt{};
            GetCursorPos(&pt);
            RECT wr{};
            GetWindowRect(hwnd_, &wr);
            bool nearTop = (pt.y <= wr.top + barH_ + 10 && pt.x >= wr.left - 24 && pt.x <= wr.right + 24);
            if (!nearTop && (GetTickCount64() - lastHoverTick_ > 2800)) {
                hideBar();
                return;
            }
        }
        InvalidateRect(hwnd_, nullptr, FALSE);
    }
}

void TopBar::showBar() {
    if (!hwnd_ || visible_) return;
    visible_ = true;
    ShowWindow(hwnd_, SW_SHOWNOACTIVATE);
    SetWindowPos(hwnd_, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void TopBar::hideBar() {
    if (!hwnd_ || !visible_) return;
    visible_ = false;
    mouseInside_ = false;
    hoverBtn_ = ButtonId::None;
    ShowWindow(hwnd_, SW_HIDE);
}

TopBar::ButtonId TopBar::hitTest(int x, int y) const {
    POINT pt{ x, y };
    if (PtInRect(&rcPin_, pt)) return ButtonId::Pin;
    if (PtInRect(&rcGrab_, pt)) return ButtonId::Grab;
    if (PtInRect(&rcCursor_, pt)) return ButtonId::Cursor;
    if (PtInRect(&rcF11_, pt)) return ButtonId::SendF11;
    if (PtInRect(&rcHiDPI_, pt)) return ButtonId::HiDPI;
    if (PtInRect(&rcMin_, pt)) return ButtonId::Minimize;
    if (PtInRect(&rcRestore_, pt)) return ButtonId::Restore;
    if (PtInRect(&rcClose_, pt)) return ButtonId::Close;
    return ButtonId::None;
}

LRESULT CALLBACK TopBar::WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    TopBar* self = reinterpret_cast<TopBar*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        self = static_cast<TopBar*>(cs->lpCreateParams);
        if (self) {
            self->hwnd_ = hwnd;
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        }
    }
    if (self) {
        return self->handleMessage(hwnd, msg, wParam, lParam);
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

LRESULT TopBar::handleMessage(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
    case WM_SETCURSOR:
        SetCursor(LoadCursorW(nullptr, hoverBtn_ != ButtonId::None ? IDC_HAND : IDC_ARROW));
        return TRUE;

    case WM_MOUSEMOVE: {
        if (!mouseInside_) {
            mouseInside_ = true;
            TRACKMOUSEEVENT tme{ sizeof(tme), TME_LEAVE, hwnd, 0 };
            TrackMouseEvent(&tme);
        }
        lastHoverTick_ = GetTickCount64();
        ButtonId b = hitTest(GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam));
        if (b != hoverBtn_) {
            hoverBtn_ = b;
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        return 0;
    }

    case WM_MOUSELEAVE:
        mouseInside_ = false;
        hoverBtn_ = ButtonId::None;
        lastHoverTick_ = GetTickCount64();
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;

    case WM_LBUTTONUP: {
        ButtonId b = hitTest(GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam));
        switch (b) {
        case ButtonId::Pin:
            pinned_ = !pinned_;
            InvalidateRect(hwnd, nullptr, FALSE);
            break;
        case ButtonId::Grab:
            if (cbs_.onToggleKeyGrab) cbs_.onToggleKeyGrab();
            InvalidateRect(hwnd, nullptr, FALSE);
            break;
        case ButtonId::Cursor:
            if (cbs_.onToggleLocalCursor) cbs_.onToggleLocalCursor();
            InvalidateRect(hwnd, nullptr, FALSE);
            break;
        case ButtonId::SendF11:
            if (cbs_.onSendF11) cbs_.onSendF11();
            break;
        case ButtonId::HiDPI:
            if (cbs_.onCycleHiDPI) cbs_.onCycleHiDPI();
            break;
        case ButtonId::Minimize:
            if (cbs_.onMinimize) cbs_.onMinimize();
            break;
        case ButtonId::Restore:
            if (cbs_.onToggleFullscreen) cbs_.onToggleFullscreen();
            break;
        case ButtonId::Close:
            if (cbs_.onClose) cbs_.onClose();
            break;
        default:
            break;
        }
        return 0;
    }

    case WM_ERASEBKGND:
        return 1;

    case WM_PAINT: {
        PAINTSTRUCT ps{};
        HDC hdc = BeginPaint(hwnd, &ps);
        paint(hdc);
        EndPaint(hwnd, &ps);
        return 0;
    }
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

void TopBar::paint(HDC hdc) {
    HDC memDC = CreateCompatibleDC(hdc);
    HBITMAP bmp = CreateCompatibleBitmap(hdc, barW_, barH_);
    HGDIOBJ oldBmp = SelectObject(memDC, bmp);

    // Dark translucent background (#1E222A)
    RECT full{ 0, 0, barW_, barH_ };
    HBRUSH bg = CreateSolidBrush(RGB(28, 32, 40));
    FillRect(memDC, &full, bg);
    DeleteObject(bg);

    // Subtle bottom/side border accent
    HPEN borderPen = CreatePen(PS_SOLID, 1, RGB(70, 82, 102));
    HGDIOBJ oldPen = SelectObject(memDC, borderPen);
    HGDIOBJ oldBrush = SelectObject(memDC, GetStockObject(NULL_BRUSH));
    RoundRect(memDC, 0, -10, barW_, barH_, 14, 14);
    SelectObject(memDC, oldBrush);
    SelectObject(memDC, oldPen);
    DeleteObject(borderPen);

    HGDIOBJ oldFont = SelectObject(memDC, font_);
    SetBkMode(memDC, TRANSPARENT);

    auto drawBtn = [&](const RECT& rc, const wchar_t* label, ButtonId id, bool activeAccent, bool dangerHover) {
        bool hovered = (hoverBtn_ == id);
        COLORREF fill = RGB(42, 48, 60);
        if (hovered) fill = dangerHover ? RGB(205, 55, 65) : RGB(68, 82, 108);
        else if (activeAccent) fill = RGB(46, 108, 196);

        HBRUSH b = CreateSolidBrush(fill);
        HPEN p = CreatePen(PS_SOLID, 1, fill);
        HGDIOBJ ob = SelectObject(memDC, b);
        HGDIOBJ op = SelectObject(memDC, p);
        RoundRect(memDC, rc.left, rc.top, rc.right, rc.bottom, 6, 6);
        SelectObject(memDC, ob);
        SelectObject(memDC, op);
        DeleteObject(b);
        DeleteObject(p);

        SetTextColor(memDC, RGB(240, 244, 250));
        RECT tr = rc;
        DrawTextW(memDC, label, -1, &tr, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    };

    drawBtn(rcPin_, pinned_ ? L"PIN" : L"pin", ButtonId::Pin, pinned_, false);
    drawBtn(rcGrab_, keyGrabActive_ ? L"Keys: Mac" : L"Keys: Win", ButtonId::Grab, keyGrabActive_, false);
    drawBtn(rcCursor_, localCursorMode_ ? L"Cursor: 0ms" : L"Cursor: Mac", ButtonId::Cursor, localCursorMode_, false);
    drawBtn(rcF11_, L"F11", ButtonId::SendF11, false, false);

    wchar_t hiBuf[32];
    swprintf_s(hiBuf, L"HiDPI %u%%", hiDPIScalePct_);
    drawBtn(rcHiDPI_, hiBuf, ButtonId::HiDPI, false, false);

    drawBtn(rcMin_, L"\u2014", ButtonId::Minimize, false, false);
    drawBtn(rcRestore_, L"\u2750", ButtonId::Restore, false, false);
    drawBtn(rcClose_, L"\u2715", ButtonId::Close, false, true);

    // Live telemetry status text
    SetTextColor(memDC, RGB(215, 224, 238));
    RECT tr = rcText_;
    DrawTextW(memDC, statusText_.c_str(), -1, &tr, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);

    SelectObject(memDC, oldFont);
    BitBlt(hdc, 0, 0, barW_, barH_, memDC, 0, 0, SRCCOPY);
    SelectObject(memDC, oldBmp);
    DeleteObject(bmp);
    DeleteDC(memDC);
}
