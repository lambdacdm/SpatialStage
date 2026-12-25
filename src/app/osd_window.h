#pragma once

#include <windows.h>
#include <string>

namespace spatial {

// Windows 11 Win+Alt+B HDR-Style Right-Side Translucent OSD Toast.
// Red-Team Hardened for Zero Gaming / VRR / MPO Interference:
//  - WS_EX_LAYERED | WS_EX_TOPMOST | WS_EX_NOACTIVATE | WS_EX_TRANSPARENT | WS_EX_TOOLWINDOW
//  - Shown strictly via ShowWindow(hwnd, SW_SHOWNOACTIVATE) (zero focus steal!)
//  - Strictly calls ShowWindow(hwnd, SW_HIDE) once fade-out ends (preserves DWM MPO & VRR!)
//  - Automatically suppressed during True Exclusive Fullscreen games (QUNS_RUNNING_D3D_FULL_SCREEN).
class OsdWindow {
public:
    OsdWindow() = default;
    ~OsdWindow();

    OsdWindow(const OsdWindow&) = delete;
    OsdWindow& operator=(const OsdWindow&) = delete;

    bool create(HINSTANCE hInst);
    void destroy();

    // Show dark glass notification card on right side of primary screen.
    // `active`: true -> glowing cyan/green accent; false -> neutral muted grey.
    void showToast(const std::wstring& title, const std::wstring& subtitle, bool active);

private:
    static LRESULT CALLBACK wndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
    void onTimer();
    void renderLayered(BYTE alpha);
    static bool isTrueExclusiveFullscreenActive();

    HWND hwnd_ = nullptr;
    ULONG_PTR gdiplusToken_ = 0;
    bool gdiplusOk_ = false;

    std::wstring title_;
    std::wstring subtitle_;
    bool active_ = true;
    ULONGLONG showStartTick_ = 0;
    int width_ = 396;
    int height_ = 92;
    bool visible_ = false;
    int lastRenderedAlpha_ = -1;
};

}  // namespace spatial
