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
}  // namespace

OsdWindow::~OsdWindow() {
    destroy();
}

bool OsdWindow::create(HINSTANCE hInst) {
    Gdiplus::GdiplusStartupInput input;
    if (Gdiplus::GdiplusStartup(&gdiplusToken_, &input, nullptr) == Gdiplus::Ok) {
        gdiplusOk_ = true;
    }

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

void OsdWindow::destroy() {
    if (hwnd_) {
        KillTimer(hwnd_, kOsdTimerId);
        DestroyWindow(hwnd_);
        hwnd_ = nullptr;
    }
    if (gdiplusOk_) {
        Gdiplus::GdiplusShutdown(gdiplusToken_);
        gdiplusOk_ = false;
    }
}

bool OsdWindow::isTrueExclusiveFullscreenActive() {
    QUERY_USER_NOTIFICATION_STATE st = QUNS_ACCEPTS_NOTIFICATIONS;
    if (SUCCEEDED(SHQueryUserNotificationState(&st))) {
        return st == QUNS_RUNNING_D3D_FULL_SCREEN;
    }
    return false;
}

void OsdWindow::showToast(const std::wstring& title, const std::wstring& subtitle, bool active) {
    if (!hwnd_ || !gdiplusOk_) return;
    // Never interrupt True Exclusive Fullscreen D3D games!
    if (isTrueExclusiveFullscreenActive()) return;

    title_ = title;
    subtitle_ = subtitle;
    active_ = active;

    // Position on upper-right edge of primary monitor work area (matches Win11 HDR Win+Alt+B toast)
    const UINT dpi = GetDpiForWindow(hwnd_);
    const float scale = static_cast<float>(dpi) / 96.0f;
    width_ = static_cast<int>(std::round(368.0f * scale));
    height_ = static_cast<int>(std::round(86.0f * scale));

    RECT wa{};
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0);
    const int margin = static_cast<int>(std::round(24.0f * scale));
    const int x = wa.right - width_ - margin;
    const int y = wa.top + static_cast<int>(std::round(56.0f * scale));

    SetWindowPos(hwnd_, HWND_TOPMOST, x, y, width_, height_,
                 SWP_NOACTIVATE | SWP_NOOWNERZORDER);

    showStartTick_ = GetTickCount64();
    visible_ = true;
    lastRenderedAlpha_ = -1;
    renderLayered(16);
    ShowWindow(hwnd_, SW_SHOWNOACTIVATE);
    SetTimer(hwnd_, kOsdTimerId, 16, nullptr); // ~60 FPS fade animation
}

void OsdWindow::onTimer() {
    if (!visible_) return;
    const ULONGLONG elapsed = GetTickCount64() - showStartTick_;

    if (elapsed < kFadeInMs) {
        const float t = static_cast<float>(elapsed) / static_cast<float>(kFadeInMs);
        renderLayered(static_cast<BYTE>(std::clamp(t * 245.0f, 1.0f, 245.0f)));
    } else if (elapsed < kFadeInMs + kHoldMs) {
        if (lastRenderedAlpha_ != 245) renderLayered(245);
    } else if (elapsed < kFadeInMs + kHoldMs + kFadeOutMs) {
        const float t = static_cast<float>(elapsed - kFadeInMs - kHoldMs) / static_cast<float>(kFadeOutMs);
        const float a = (1.0f - t) * 245.0f;
        renderLayered(static_cast<BYTE>(std::clamp(a, 0.0f, 245.0f)));
    } else {
        // STRICT MPO/VRR SAFETY: Hide window completely after fade-out!
        KillTimer(hwnd_, kOsdTimerId);
        ShowWindow(hwnd_, SW_HIDE);
        visible_ = false;
        lastRenderedAlpha_ = -1;
    }
}

void OsdWindow::renderLayered(BYTE alpha) {
    if (!hwnd_ || !gdiplusOk_) return;
    lastRenderedAlpha_ = alpha;

    HDC hdcScreen = GetDC(nullptr);
    HDC hdcMem = CreateCompatibleDC(hdcScreen);

    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = width_;
    bmi.bmiHeader.biHeight = -height_; // top-down DIB
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    void* bits = nullptr;
    HBITMAP hBmp = CreateDIBSection(hdcMem, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
    HGDIOBJ hOld = SelectObject(hdcMem, hBmp);

    {
        Gdiplus::Graphics g(hdcMem);
        g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
        g.SetTextRenderingHint(Gdiplus::TextRenderingHintAntiAliasGridFit);
        g.Clear(Gdiplus::Color(0, 0, 0, 0));

        const float sc = static_cast<float>(width_) / 368.0f;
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
        Gdiplus::SolidBrush bgBrush(Gdiplus::Color(232, 22, 26, 35));
        g.FillPath(&bgBrush, &path);

        // Crisp subtle border (accent-tinted when ON)
        Gdiplus::Color borderCol = active_ ? Gdiplus::Color(210, 56, 189, 248)
                                           : Gdiplus::Color(150, 110, 120, 138);
        Gdiplus::Pen borderPen(borderCol, 1.5f * sc);
        g.DrawPath(&borderPen, &path);

        // Left vertical accent pill bar
        Gdiplus::SolidBrush pillBrush(active_ ? Gdiplus::Color(255, 56, 189, 248)
                                              : Gdiplus::Color(255, 130, 140, 158));
        g.FillRectangle(&pillBrush, 14.0f * sc, 20.0f * sc, 4.0f * sc, 44.0f * sc);

        // Vector acoustic ring badge
        const float cx = 44.0f * sc;
        const float cy = 43.0f * sc;
        Gdiplus::Pen ringPen(active_ ? Gdiplus::Color(220, 56, 189, 248) : Gdiplus::Color(160, 130, 140, 158), 1.8f * sc);
        g.DrawEllipse(&ringPen, cx - 14.0f * sc, cy - 14.0f * sc, 28.0f * sc, 28.0f * sc);
        Gdiplus::Pen innerPen(active_ ? Gdiplus::Color(150, 34, 197, 94) : Gdiplus::Color(110, 120, 130, 145), 1.4f * sc);
        g.DrawEllipse(&innerPen, cx - 8.5f * sc, cy - 8.5f * sc, 17.0f * sc, 17.0f * sc);
        Gdiplus::SolidBrush dotBrush(active_ ? Gdiplus::Color(255, 56, 189, 248) : Gdiplus::Color(200, 140, 150, 165));
        g.FillEllipse(&dotBrush, cx - 3.5f * sc, cy - 3.5f * sc, 7.0f * sc, 7.0f * sc);

        // Text (Microsoft YaHei UI)
        Gdiplus::FontFamily ff(L"Microsoft YaHei UI");
        Gdiplus::Font titleFont(&ff, 14.5f * sc, Gdiplus::FontStyleBold, Gdiplus::UnitPixel);
        Gdiplus::Font subFont(&ff, 11.5f * sc, Gdiplus::FontStyleRegular, Gdiplus::UnitPixel);
        Gdiplus::SolidBrush titleBrush(Gdiplus::Color(255, 242, 246, 255));
        Gdiplus::SolidBrush subBrush(Gdiplus::Color(210, 168, 180, 202));

        Gdiplus::RectF titleRect(72.0f * sc, 18.0f * sc, width_ - 84.0f * sc, 24.0f * sc);
        Gdiplus::RectF subRect(72.0f * sc, 45.0f * sc, width_ - 84.0f * sc, 22.0f * sc);
        Gdiplus::StringFormat sf;
        sf.SetTrimming(Gdiplus::StringTrimmingEllipsisCharacter);
        sf.SetFormatFlags(Gdiplus::StringFormatFlagsNoWrap);

        g.DrawString(title_.c_str(), -1, &titleFont, titleRect, &sf, &titleBrush);
        g.DrawString(subtitle_.c_str(), -1, &subFont, subRect, &sf, &subBrush);
    }

    POINT ptSrc{0, 0};
    SIZE sz{width_, height_};
    BLENDFUNCTION bf{};
    bf.BlendOp = AC_SRC_OVER;
    bf.SourceConstantAlpha = alpha;
    bf.AlphaFormat = AC_SRC_ALPHA;

    UpdateLayeredWindow(hwnd_, hdcScreen, nullptr, &sz, hdcMem, &ptSrc, 0, &bf, ULW_ALPHA);

    SelectObject(hdcMem, hOld);
    DeleteObject(hBmp);
    DeleteDC(hdcMem);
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
