#include "app/osd_window.h"

#include <objidl.h>
#include <shellapi.h>
#include <gdiplus.h>

#include <algorithm>
#include <cmath>

#pragma comment(lib, "gdiplus.lib")

namespace spatial {

namespace {
constexpr wchar_t kOsdClassName[] = L"SpatialStage_HdrOsdWindow";
constexpr UINT_PTR kOsdTimerId = 42;
constexpr ULONGLONG kFadeInMs  = 150;
constexpr ULONGLONG kHoldMs    = 1850;
constexpr ULONGLONG kFadeOutMs = 300;

UINT queryMonitorDpiSafe(HMONITOR hMon, HWND fallbackHwnd) noexcept {
    if (hMon) {
        using GetDpiForMonitorFn = HRESULT(WINAPI*)(HMONITOR, int, UINT*, UINT*);
        static const GetDpiForMonitorFn pGetDpiForMonitor = []() -> GetDpiForMonitorFn {
            HMODULE h = GetModuleHandleW(L"shcore.dll");
            if (!h) h = LoadLibraryExW(L"shcore.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
            return h ? reinterpret_cast<GetDpiForMonitorFn>(GetProcAddress(h, "GetDpiForMonitor")) : nullptr;
        }();
        if (pGetDpiForMonitor) {
            UINT dpiX = 96, dpiY = 96;
            if (SUCCEEDED(pGetDpiForMonitor(hMon, /*MDT_EFFECTIVE_DPI=*/0, &dpiX, &dpiY)) && dpiX > 0) {
                return dpiX;
            }
        }
    }
    if (fallbackHwnd) {
        const UINT wDpi = GetDpiForWindow(fallbackHwnd);
        if (wDpi > 0) return wDpi;
    }
    const UINT sysDpi = GetDpiForSystem();
    return (sysDpi > 0) ? sysDpi : 96u;
}
}  // namespace

OsdWindow::~OsdWindow() {
    destroy();
}

bool OsdWindow::create(HINSTANCE hInst) {
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = &OsdWindow::wndProc;
    wc.hInstance = hInst;
    wc.lpszClassName = kOsdClassName;
    RegisterClassExW(&wc);

    const DWORD exStyle = WS_EX_LAYERED | WS_EX_TOPMOST | WS_EX_NOACTIVATE |
                          WS_EX_TRANSPARENT | WS_EX_TOOLWINDOW;
    hwnd_ = CreateWindowExW(exStyle, kOsdClassName, L"", WS_POPUP,
                            0, 0, width_, height_, nullptr, nullptr, hInst, this);
    return hwnd_ != nullptr;
}

bool OsdWindow::ensureGdiplus() {
    if (gdiplusOk_) return true;
    Gdiplus::GdiplusStartupInput input;
    if (Gdiplus::GdiplusStartup(&gdiplusToken_, &input, nullptr) == Gdiplus::Ok) {
        gdiplusOk_ = true;
    }
    return gdiplusOk_;
}

void OsdWindow::releaseCachedBitmap() {
    if (cachedDc_) {
        if (cachedOldBmp_) {
            SelectObject(cachedDc_, cachedOldBmp_);
            cachedOldBmp_ = nullptr;
        }
        if (cachedBmp_) {
            DeleteObject(cachedBmp_);
            cachedBmp_ = nullptr;
        }
        DeleteDC(cachedDc_);
        cachedDc_ = nullptr;
    } else if (cachedBmp_) {
        DeleteObject(cachedBmp_);
        cachedBmp_ = nullptr;
    }
}

void OsdWindow::destroy() {
    if (hwnd_) {
        KillTimer(hwnd_, kOsdTimerId);
        ShowWindow(hwnd_, SW_HIDE);
        visible_ = false;
    }
    releaseCachedBitmap();
    if (hwnd_) {
        DestroyWindow(hwnd_);
        hwnd_ = nullptr;
    }
    if (gdiplusOk_) {
        Gdiplus::GdiplusShutdown(gdiplusToken_);
        gdiplusOk_ = false;
    }
}

void OsdWindow::showToast(const std::wstring& title, const std::wstring& subtitle,
                          bool active, bool greenAccent) {
    if (!hwnd_ || !ensureGdiplus()) return;

    title_ = title;
    subtitle_ = subtitle;
    active_ = active;
    greenAccent_ = greenAccent;

    // Position on upper-right edge of the monitor hosting the active foreground window (multi-monitor gaming friendly!)
    RECT wa{};
    HWND fg = GetForegroundWindow();
    HMONITOR hMon = fg ? MonitorFromWindow(fg, MONITOR_DEFAULTTOPRIMARY)
                       : MonitorFromWindow(hwnd_, MONITOR_DEFAULTTOPRIMARY);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (hMon && GetMonitorInfoW(hMon, &mi)) {
        wa = mi.rcWork;
    } else {
        SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0);
    }

    const UINT dpi = queryMonitorDpiSafe(hMon, hwnd_);
    const float scale = std::clamp(static_cast<float>(dpi) / 96.0f, 0.75f, 4.0f);
    width_ = static_cast<int>(std::round(396.0f * scale));
    height_ = static_cast<int>(std::round(92.0f * scale));

    const int margin = static_cast<int>(std::round(24.0f * scale));
    posX_ = wa.right - width_ - margin;
    posY_ = wa.top + static_cast<int>(std::round(56.0f * scale));

    if (!renderToastToCache()) return;

    showStartTick_ = GetTickCount64();
    visible_ = true;
    lastRenderedAlpha_ = -1;

    // Atomic UpdateLayeredWindow sets bitmap + position + size in ONE DWM commit (zero 1-frame flash!)
    POINT ptDst{ posX_, posY_ };
    presentCached(16, &ptDst);
    ShowWindow(hwnd_, SW_SHOWNOACTIVATE);
    // Re-assert HWND_TOPMOST after becoming visible so it reliably floats above Flip-Model / borderless fullscreen games
    SetWindowPos(hwnd_, HWND_TOPMOST, 0, 0, 0, 0,
                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER);
    SetTimer(hwnd_, kOsdTimerId, 16, nullptr); // ~60 FPS fade animation
}

void OsdWindow::onTimer() {
    if (!visible_) return;
    const ULONGLONG elapsed = GetTickCount64() - showStartTick_;

    if (elapsed < kFadeInMs) {
        const float t = static_cast<float>(elapsed) / static_cast<float>(kFadeInMs);
        const BYTE a = static_cast<BYTE>(std::clamp(t * 245.0f, 1.0f, 245.0f));
        if (static_cast<int>(a) != lastRenderedAlpha_) presentCached(a, nullptr);
    } else if (elapsed < kFadeInMs + kHoldMs) {
        if (lastRenderedAlpha_ != 245) presentCached(245, nullptr);
    } else if (elapsed < kFadeInMs + kHoldMs + kFadeOutMs) {
        const float t = static_cast<float>(elapsed - kFadeInMs - kHoldMs) / static_cast<float>(kFadeOutMs);
        const BYTE a = static_cast<BYTE>(std::clamp((1.0f - t) * 245.0f, 0.0f, 245.0f));
        if (static_cast<int>(a) != lastRenderedAlpha_) presentCached(a, nullptr);
    } else {
        // STRICT MPO/VRR SAFETY: Hide window completely & release cached DIB after fade-out!
        KillTimer(hwnd_, kOsdTimerId);
        ShowWindow(hwnd_, SW_HIDE);
        releaseCachedBitmap();
        visible_ = false;
        lastRenderedAlpha_ = -1;
    }
}

bool OsdWindow::renderToastToCache() {
    releaseCachedBitmap();
    if (!hwnd_ || !gdiplusOk_ || width_ <= 0 || height_ <= 0) return false;

    HDC hdcScreen = GetDC(nullptr);
    if (!hdcScreen) return false;
    cachedDc_ = CreateCompatibleDC(hdcScreen);
    ReleaseDC(nullptr, hdcScreen);
    if (!cachedDc_) return false;

    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = width_;
    bmi.bmiHeader.biHeight = -height_; // top-down DIB
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    void* bits = nullptr;
    cachedBmp_ = CreateDIBSection(cachedDc_, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (!cachedBmp_ || !bits) {
        releaseCachedBitmap();
        return false;
    }
    cachedOldBmp_ = SelectObject(cachedDc_, cachedBmp_);

    {
        Gdiplus::Graphics g(cachedDc_);
        g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
        g.SetTextRenderingHint(Gdiplus::TextRenderingHintAntiAliasGridFit);
        g.Clear(Gdiplus::Color(0, 0, 0, 0));

        const float sc = static_cast<float>(width_) / 396.0f;
        const float r = 14.0f * sc;
        const float w = static_cast<float>(width_) - 2.0f;
        const float h = static_cast<float>(height_) - 2.0f;

        Gdiplus::GraphicsPath path;
        path.AddArc(1.0f, 1.0f, r * 2.0f, r * 2.0f, 180, 90);
        path.AddArc(w - r * 2.0f, 1.0f, r * 2.0f, r * 2.0f, 270, 90);
        path.AddArc(w - r * 2.0f, h - r * 2.0f, r * 2.0f, r * 2.0f, 0, 90);
        path.AddArc(1.0f, h - r * 2.0f, r * 2.0f, r * 2.0f, 90, 90);
        path.CloseFigure();

        // Dark frosted obsidian background (Win11 Fluent Dark Acrylic feel)
        Gdiplus::SolidBrush bgBrush(Gdiplus::Color(235, 22, 26, 35));
        g.FillPath(&bgBrush, &path);

        // Crisp subtle border (emerald green for native 5.1/7.1, cyan for 2.0 spatial, muted grey when OFF)
        const bool isGreen = active_ && greenAccent_;
        Gdiplus::Color borderCol = isGreen ? Gdiplus::Color(215, 52, 211, 153)
                                 : (active_ ? Gdiplus::Color(215, 38, 216, 246)
                                            : Gdiplus::Color(150, 110, 120, 138));
        Gdiplus::Pen borderPen(borderCol, 1.5f * sc);
        g.DrawPath(&borderPen, &path);

        // Left vertical accent pill bar
        Gdiplus::SolidBrush pillBrush(isGreen ? Gdiplus::Color(255, 52, 211, 153)
                                    : (active_ ? Gdiplus::Color(255, 38, 216, 246)
                                               : Gdiplus::Color(255, 130, 140, 158)));
        g.FillRectangle(&pillBrush, 14.0f * sc, 21.0f * sc, 4.0f * sc, 50.0f * sc);

        // Vector acoustic ring badge
        const float cx = 46.0f * sc;
        const float cy = 46.0f * sc;
        Gdiplus::Pen ringPen(isGreen ? Gdiplus::Color(230, 52, 211, 153)
                           : (active_ ? Gdiplus::Color(225, 38, 216, 246)
                                      : Gdiplus::Color(160, 130, 140, 158)), 1.9f * sc);
        g.DrawEllipse(&ringPen, cx - 15.0f * sc, cy - 15.0f * sc, 30.0f * sc, 30.0f * sc);
        Gdiplus::Pen innerPen(isGreen ? Gdiplus::Color(180, 110, 231, 183)
                            : (active_ ? Gdiplus::Color(165, 52, 211, 153)
                                       : Gdiplus::Color(110, 120, 130, 145)), 1.5f * sc);
        g.DrawEllipse(&innerPen, cx - 9.0f * sc, cy - 9.0f * sc, 18.0f * sc, 18.0f * sc);
        Gdiplus::SolidBrush dotBrush(isGreen ? Gdiplus::Color(255, 52, 211, 153)
                                   : (active_ ? Gdiplus::Color(255, 38, 216, 246)
                                              : Gdiplus::Color(200, 140, 150, 165)));
        g.FillEllipse(&dotBrush, cx - 3.8f * sc, cy - 3.8f * sc, 7.6f * sc, 7.6f * sc);

        // Text (Microsoft YaHei UI — crisp readable sizing)
        Gdiplus::FontFamily ff(L"Microsoft YaHei UI");
        Gdiplus::Font titleFont(&ff, 16.0f * sc, Gdiplus::FontStyleBold, Gdiplus::UnitPixel);
        Gdiplus::Font subFont(&ff, 13.0f * sc, Gdiplus::FontStyleRegular, Gdiplus::UnitPixel);
        Gdiplus::SolidBrush titleBrush(Gdiplus::Color(255, 244, 247, 254));
        Gdiplus::SolidBrush subBrush(Gdiplus::Color(220, 178, 190, 212));

        Gdiplus::RectF titleRect(76.0f * sc, 17.0f * sc, width_ - 90.0f * sc, 28.0f * sc);
        Gdiplus::RectF subRect(76.0f * sc, 49.0f * sc, width_ - 90.0f * sc, 26.0f * sc);
        Gdiplus::StringFormat sf;
        sf.SetTrimming(Gdiplus::StringTrimmingEllipsisCharacter);
        sf.SetFormatFlags(Gdiplus::StringFormatFlagsNoWrap);

        g.DrawString(title_.c_str(), -1, &titleFont, titleRect, &sf, &titleBrush);
        g.DrawString(subtitle_.c_str(), -1, &subFont, subRect, &sf, &subBrush);
    }
    return true;
}

void OsdWindow::presentCached(BYTE alpha, const POINT* ptDstOrNull) {
    if (!hwnd_ || !cachedDc_ || !cachedBmp_) return;
    lastRenderedAlpha_ = alpha;

    HDC hdcScreen = GetDC(nullptr);
    if (!hdcScreen) return;
    POINT ptSrc{ 0, 0 };
    SIZE sz{ width_, height_ };
    BLENDFUNCTION bf{};
    bf.BlendOp = AC_SRC_OVER;
    bf.SourceConstantAlpha = alpha;
    bf.AlphaFormat = AC_SRC_ALPHA;

    POINT ptDstCopy{};
    POINT* ptDstPtr = nullptr;
    if (ptDstOrNull) {
        ptDstCopy = *ptDstOrNull;
        ptDstPtr = &ptDstCopy;
    }
    UpdateLayeredWindow(hwnd_, hdcScreen, ptDstPtr, &sz, cachedDc_, &ptSrc, 0, &bf, ULW_ALPHA);
    ReleaseDC(nullptr, hdcScreen);
}

LRESULT CALLBACK OsdWindow::wndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    OsdWindow* self = reinterpret_cast<OsdWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
        self = static_cast<OsdWindow*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        return TRUE;
    }
    if (msg == WM_TIMER && wp == kOsdTimerId && self) {
        self->onTimer();
        return 0;
    }
    if (msg == WM_MOUSEACTIVATE) {
        return MA_NOACTIVATE;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

}  // namespace spatial
