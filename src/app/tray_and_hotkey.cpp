#include "app/tray_and_hotkey.h"

#include <shellapi.h>
#include <cmath>
#include <vector>

namespace spatial {

TrayAndHotkey::~TrayAndHotkey() {
    if (hwnd_) {
        unregisterHotkey(hwnd_);
        unregisterDevAbHotkey(hwnd_);
    }
    destroyTray();
    if (iconActive_) DestroyIcon(iconActive_);
    if (iconMuted_) DestroyIcon(iconMuted_);
}

HICON TrayAndHotkey::createAppIcon(bool activeAccent) {
    // Programmatically render crisp 32x32 32-bit ARGB SpatialStage acoustic-ring icon!
    const int W = 32, H = 32;
    BITMAPV5HEADER bi{};
    bi.bV5Size = sizeof(BITMAPV5HEADER);
    bi.bV5Width = W;
    bi.bV5Height = -H;
    bi.bV5Planes = 1;
    bi.bV5BitCount = 32;
    bi.bV5Compression = BI_BITFIELDS;
    bi.bV5RedMask   = 0x00FF0000;
    bi.bV5GreenMask = 0x0000FF00;
    bi.bV5BlueMask  = 0x000000FF;
    bi.bV5AlphaMask = 0xFF000000;

    HDC hdc = GetDC(nullptr);
    uint32_t* px = nullptr;
    HBITMAP hColor = CreateDIBSection(hdc, reinterpret_cast<BITMAPINFO*>(&bi),
                                      DIB_RGB_COLORS, reinterpret_cast<void**>(&px), nullptr, 0);
    HBITMAP hMask = CreateBitmap(W, H, 1, 1, nullptr);
    ReleaseDC(nullptr, hdc);
    if (!hColor || !px) {
        if (hColor) DeleteObject(hColor);
        if (hMask) DeleteObject(hMask);
        return LoadIconW(nullptr, MAKEINTRESOURCEW(32512));
    }

    const uint32_t bgCol   = 0xFF141923u;
    const uint32_t ringCol = activeAccent ? 0xFF38BDF8u : 0xFF8892A4u;
    const uint32_t coreCol = activeAccent ? 0xFF22C55Eu : 0xFF9CA3AFu;

    for (int y = 0; y < H; ++y) {
        for (int x = 0; x < W; ++x) {
            const float dx = (x + 0.5f) - 16.0f;
            const float dy = (y + 0.5f) - 16.0f;
            const float r = std::sqrt(dx * dx + dy * dy);
            uint32_t col = 0x00000000u;
            if (r <= 15.0f) col = bgCol;
            if (std::abs(r - 12.2f) < 1.35f) col = ringCol;
            else if (std::abs(r - 7.6f) < 1.15f) col = activeAccent ? 0xFF60A5FAu : 0xFF7B8598u;
            else if (r < 3.6f) col = coreCol;
            px[y * W + x] = col;
        }
    }

    ICONINFO ii{};
    ii.fIcon = TRUE;
    ii.hbmColor = hColor;
    ii.hbmMask = hMask;
    HICON icon = CreateIconIndirect(&ii);
    DeleteObject(hColor);
    DeleteObject(hMask);
    return icon ? icon : LoadIconW(nullptr, MAKEINTRESOURCEW(32512));
}

bool TrayAndHotkey::createTray(HWND hwnd) {
    hwnd_ = hwnd;
    if (!iconActive_) iconActive_ = createAppIcon(true);
    if (!iconMuted_)  iconMuted_  = createAppIcon(false);

    NOTIFYICONDATAW nid{};
    nid.cbSize = sizeof(nid);
    nid.hWnd = hwnd_;
    nid.uID = 1;
    nid.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
    nid.uCallbackMessage = WM_SPATIAL_TRAY;
    nid.hIcon = iconActive_;
    wcscpy_s(nid.szTip, L"SpatialStage - 实时空间环绕声");
    trayAdded_ = (Shell_NotifyIconW(NIM_ADD, &nid) != FALSE);
    return trayAdded_;
}

void TrayAndHotkey::updateTrayTooltip(bool spatialEnabled, const std::wstring& presetName) {
    if (!trayAdded_ || !hwnd_) return;
    NOTIFYICONDATAW nid{};
    nid.cbSize = sizeof(nid);
    nid.hWnd = hwnd_;
    nid.uID = 1;
    nid.uFlags = NIF_ICON | NIF_TIP;
    nid.hIcon = spatialEnabled ? iconActive_ : iconMuted_;
    std::wstring tip = L"SpatialStage [" + std::wstring(spatialEnabled ? L"已开启" : L"已关闭") +
                       L"] " + presetName;
    wcsncpy_s(nid.szTip, tip.c_str(), _TRUNCATE);
    Shell_NotifyIconW(NIM_MODIFY, &nid);
}

void TrayAndHotkey::showContextMenu(HWND hwnd, bool spatialEnabled, int activeSceneIdx,
                                    bool isGreenMode,
                                    const std::wstring& hotkeyLabel) {
    HMENU menu = CreatePopupMenu();
    if (!menu) return;

    AppendMenuW(menu, MF_STRING, kTrayCmdShowWindow, L"打开 SpatialStage 主界面");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    const std::wstring togTxt = (spatialEnabled ? L"空间环绕声：已开启 (" : L"空间环绕声：已关闭 (") +
                                hotkeyLabel + L")";
    AppendMenuW(menu, MF_STRING | (spatialEnabled ? MF_CHECKED : 0),
                kTrayCmdToggleSpatial, togTxt.c_str());
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING | MF_DISABLED | MF_GRAYED, 0,
                isGreenMode ? L"当前信号：原生 5.1/7.1 多声道" : L"当前信号：立体声 2.0 虚拟环绕");

    struct TraySceneItem { UINT cmd; int id; const wchar_t* label; };
    const TraySceneItem scenes[5] = {
        { kTrayCmdScene0, 0, L"场景：音乐" },
        { kTrayCmdScene1, 1, L"场景：电影" },
        { kTrayCmdScene2, 2, L"场景：游戏" },
        { kTrayCmdScene3, 3, L"场景：自定义" },
        { kTrayCmdScene4, 4, L"场景：创意工坊" }
    };
    for (const auto& s : scenes) {
        AppendMenuW(menu, MF_STRING | (activeSceneIdx == s.id ? MF_CHECKED : 0), s.cmd, s.label);
    }
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, kTrayCmdExit, L"退出 SpatialStage（自动还原音频路由）");

    POINT pt{};
    GetCursorPos(&pt);
    SetForegroundWindow(hwnd);
    TrackPopupMenu(menu, TPM_RIGHTBUTTON | TPM_BOTTOMALIGN, pt.x, pt.y, 0, hwnd, nullptr);
    PostMessageW(hwnd, WM_NULL, 0, 0);
    DestroyMenu(menu);
}

void TrayAndHotkey::destroyTray() {
    if (trayAdded_ && hwnd_) {
        NOTIFYICONDATAW nid{};
        nid.cbSize = sizeof(nid);
        nid.hWnd = hwnd_;
        nid.uID = 1;
        Shell_NotifyIconW(NIM_DELETE, &nid);
        trayAdded_ = false;
    }
}

bool TrayAndHotkey::registerHotkey(HWND hwnd, uint32_t modifiers, uint32_t vk) {
    unregisterHotkey(hwnd);
    if (vk == 0) return false;
    hotkeyOk_ = (RegisterHotKey(hwnd, kGlobalHotkeyId, modifiers | MOD_NOREPEAT, vk) != FALSE);
    return hotkeyOk_;
}

void TrayAndHotkey::unregisterHotkey(HWND hwnd) {
    if (hotkeyOk_ && hwnd) {
        UnregisterHotKey(hwnd, kGlobalHotkeyId);
        hotkeyOk_ = false;
    }
}

bool TrayAndHotkey::registerDevAbHotkey(HWND hwnd) {
    unregisterDevAbHotkey(hwnd);
    if (!hwnd) return false;
    devAbHotkeyOk_ = (RegisterHotKey(hwnd, kDevAbHotkeyId, MOD_WIN | MOD_ALT | MOD_NOREPEAT, 'N') != FALSE);
    return devAbHotkeyOk_;
}

void TrayAndHotkey::unregisterDevAbHotkey(HWND hwnd) {
    if (devAbHotkeyOk_ && hwnd) {
        UnregisterHotKey(hwnd, kDevAbHotkeyId);
        devAbHotkeyOk_ = false;
    }
}

std::string TrayAndHotkey::formatHotkeyLabel(uint32_t modifiers, uint32_t vk) {
    std::string out;
    if (modifiers & MOD_WIN)     out += "Win+";
    if (modifiers & MOD_CONTROL) out += "Ctrl+";
    if (modifiers & MOD_ALT)     out += "Alt+";
    if (modifiers & MOD_SHIFT)   out += "Shift+";
    if (vk >= 'A' && vk <= 'Z') {
        out.push_back(static_cast<char>(vk));
    } else if (vk >= '0' && vk <= '9') {
        out.push_back(static_cast<char>(vk));
    } else if (vk >= VK_F1 && vk <= VK_F12) {
        out += "F" + std::to_string(vk - VK_F1 + 1);
    } else {
        out += "Key" + std::to_string(vk);
    }
    return out;
}

}  // namespace spatial
