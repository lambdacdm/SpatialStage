#pragma once

#include <windows.h>
#include <cstdint>
#include <string>

namespace spatial {

static constexpr UINT WM_SPATIAL_TRAY = WM_APP + 101;
static constexpr int kGlobalHotkeyId = 0x5350; // "SP" (Spatial Surround toggle)
static constexpr int kPinnaHotkeyId  = 0x5351; // "SP+1" (In-game 7.1 Pinna Hot-Swap)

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

    // Independent 2nd global hotkey (default Win+Alt+H) for in-game 7.1 Pinna hot-swap (Red Team #3 [C4]!).
    bool registerPinnaHotkey(HWND hwnd, uint32_t modifiers, uint32_t vk);
    void unregisterPinnaHotkey(HWND hwnd);
    bool isPinnaHotkeyRegistered() const noexcept { return pinnaHotkeyOk_; }

    static std::string formatHotkeyLabel(uint32_t modifiers, uint32_t vk);
    static HICON createAppIcon(bool activeAccent);

private:
    HWND hwnd_ = nullptr;
    HICON iconActive_ = nullptr;
    HICON iconMuted_ = nullptr;
    bool trayAdded_ = false;
    bool hotkeyOk_ = false;
    bool pinnaHotkeyOk_ = false;
};

}  // namespace spatial
