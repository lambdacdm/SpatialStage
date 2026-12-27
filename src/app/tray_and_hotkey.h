#pragma once

#include <windows.h>
#include <cstdint>
#include <string>

namespace spatial {

static constexpr UINT WM_SPATIAL_TRAY = WM_APP + 101;
static constexpr int kGlobalHotkeyId = 0x5350; // "SP" (Spatial Surround toggle)

enum TrayMenuCmd : UINT {
    kTrayCmdShowWindow = 1001,
    kTrayCmdToggleSpatial = 1002,
    kTrayCmdScene0 = 1010, // Music
    kTrayCmdScene1 = 1011, // Movie
    kTrayCmdScene2 = 1012, // Game
    kTrayCmdScene3 = 1013, // Custom
    kTrayCmdScene4 = 1014, // Workshop
    kTrayCmdExit = 1099
};

class TrayAndHotkey {
public:
    TrayAndHotkey() = default;
    ~TrayAndHotkey();

    bool createTray(HWND hwnd);
    void updateTrayTooltip(bool spatialEnabled, const std::wstring& presetName);
    void showContextMenu(HWND hwnd, bool spatialEnabled, int activeSceneIdx,
                         bool isGreenMode = false,
                         const std::wstring& hotkeyLabel = L"Win+Alt+V");
    void destroyTray();

    // Register global hotkey (default Win+Alt+V). Returns false if occupied by another app (e.g. QuickDolby).
    bool registerHotkey(HWND hwnd, uint32_t modifiers, uint32_t vk);
    void unregisterHotkey(HWND hwnd);
    bool isHotkeyRegistered() const noexcept { return hotkeyOk_; }

    static std::string formatHotkeyLabel(uint32_t modifiers, uint32_t vk);
    static HICON createAppIcon(bool activeAccent);

private:
    HWND hwnd_ = nullptr;
    HICON iconActive_ = nullptr;
    HICON iconMuted_ = nullptr;
    bool trayAdded_ = false;
    bool hotkeyOk_ = false;
};

}  // namespace spatial
