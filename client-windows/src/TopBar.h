#pragma once
#include <windows.h>
#include <functional>
#include <string>

struct TopBarCallbacks {
    std::function<void()> onToggleKeyGrab;
    std::function<void()> onToggleLocalCursor;
    std::function<void()> onSendF11;
    std::function<void()> onCycleHiDPI;
    std::function<void()> onMinimize;
    std::function<void()> onToggleFullscreen;
    std::function<void()> onClose;
};

class TopBar {
public:
    TopBar() = default;
    ~TopBar();

    bool create(HWND ownerHwnd, TopBarCallbacks callbacks);
    void destroy();

    /// Call on fullscreen state change or monitor change to reposition centered at top of the active monitor.
    void setFullscreenActive(bool active, HWND ownerHwnd);

    /// Call on WM_MOUSEMOVE in the main window (in client coordinates) to auto-show/hide when hovering top edge.
    void notifyParentMouseMove(int clientX, int clientY, bool isFullscreen);

    /// Call periodically (e.g. every 500ms) from UI thread to update status text and auto-hide timer.
    void tick(const std::wstring& statusText, uint32_t hiDPIScalePct, bool keyGrabActive, bool localCursorMode);

    void forceShow();
    bool isVisible() const { return visible_; }

private:
    enum class ButtonId { None = 0, Pin, Grab, Cursor, SendF11, HiDPI, Minimize, Restore, Close };

    static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    LRESULT handleMessage(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    void paint(HDC hdc);
    void layoutButtons();
    ButtonId hitTest(int x, int y) const;
    void showBar();
    void hideBar();
    void repositionOnMonitor(HWND ownerHwnd);

    HWND hwnd_ = nullptr;
    HWND ownerHwnd_ = nullptr;
    TopBarCallbacks cbs_;

    bool fullscreenActive_ = false;
    bool visible_ = false;
    bool pinned_ = false;
    bool mouseInside_ = false;
    ULONGLONG lastHoverTick_ = 0;

    int barW_ = 740;
    int barH_ = 38;

    std::wstring statusText_ = L"LocalRDP v2";
    uint32_t hiDPIScalePct_ = 150;
    bool keyGrabActive_ = false;
    bool localCursorMode_ = true;
    ButtonId hoverBtn_ = ButtonId::None;

    RECT rcPin_{};
    RECT rcGrab_{};
    RECT rcCursor_{};
    RECT rcF11_{};
    RECT rcHiDPI_{};
    RECT rcMin_{};
    RECT rcRestore_{};
    RECT rcClose_{};
    RECT rcText_{};

    HFONT font_ = nullptr;
};
