#pragma once

#include <windows.h>
#include <string>

namespace spatial {

// Windows 11 Win+Alt+B HDR-Style Right-Side Translucent OSD Toast.
// Red-Team Hardened for Zero Gaming / VRR / MPO Interference:
//  - WS_EX_LAYERED | WS_EX_TOPMOST | WS_EX_NOACTIVATE | WS_EX_TRANSPARENT | WS_EX_TOOLWINDOW
//  - Shown strictly via ShowWindow(hwnd, SW_SHOWNOACTIVATE) (zero focus steal!)
//  - Strictly calls ShowWindow(hwnd, SW_HIDE) & releases cached DIB once fade-out ends (0 idle RAM, preserves MPO/VRR!)
//  - Lazy GdiplusStartup on first showToast() (0 cold-start overhead when unused/disabled!)
//  - Renders 32-bit premultiplied DIB once per toast and fades via UpdateLayeredWindow SourceConstantAlpha.
class OsdWindow {
public:
    OsdWindow() = default;
    ~OsdWindow();

    OsdWindow(const OsdWindow&) = delete;
    OsdWindow& operator=(const OsdWindow&) = delete;

    bool create(HINSTANCE hInst);
    void destroy();

    // Show dark glass notification card on upper-right edge of the active foreground monitor.
    // `active`: true -> glowing cyan (or emerald green when `greenAccent=true`); false -> neutral muted grey.
    void showToast(const std::wstring& title, const std::wstring& subtitle,
                   bool active, bool greenAccent = false);

private:
    static LRESULT CALLBACK wndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
    bool ensureGdiplus();
    void releaseCachedBitmap();
    bool renderToastToCache();
    void presentCached(BYTE alpha, const POINT* ptDstOrNull);
    void onTimer();

    HWND hwnd_ = nullptr;
    ULONG_PTR gdiplusToken_ = 0;
    bool gdiplusOk_ = false;

    HDC cachedDc_ = nullptr;
    HBITMAP cachedBmp_ = nullptr;
    HGDIOBJ cachedOldBmp_ = nullptr;

    std::wstring title_;
    std::wstring subtitle_;
    bool active_ = true;
    bool greenAccent_ = false;
    ULONGLONG showStartTick_ = 0;
    int posX_ = 0;
    int posY_ = 0;
    int width_ = 396;
    int height_ = 92;
    bool visible_ = false;
    int lastRenderedAlpha_ = -1;
};

}  // namespace spatial
