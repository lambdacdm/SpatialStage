#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "dsp/spatial_types.h"

namespace spatial {

enum class PresetId : int {
    MusicWideStage = 0,  // Default: 90 deg sweet spot, Ambient, MusicBalanced, EQ/Leveler OFF
    MusicConcertHall = 1,// Conservative 45 deg, MusicHighRes, richer ambience
    MusicFull360 = 2,    // 135 deg Eary-style wraparound + 1.0 dB rear air
    MovieLowLatency = 3, // Asymmetric 2.67 ms STFT, strong vocal Direct, Light Leveler
    Game71Precision = 4, // Native 7.1 ready / crisp Direct/Ambient low-latency
    Custom = 5,
    Count = 6
};

struct AppConfig {
    PresetId activePreset = PresetId::MusicWideStage;
    SpatialParams params{};
    SpatialParams customParams{};
    bool hasCustomParams = false;

    // Saved endpoint preferences (hot-plug lock!)
    std::wstring preferredVirtualSinkId;
    std::wstring preferredPhysicalOutputId;
    std::wstring customPeqPath;

    // Hotkey (default Win + Alt + V)
    uint32_t hotkeyModifiers = 0x0001 | 0x0008; // MOD_ALT | MOD_WIN
    uint32_t hotkeyVk = 'V';
    bool osdEnabled = true;

    // Window / UX preferences
    bool globalSpatialMode = false; // One-Click Global Default-Device Takeover (restored on exit/crash!)
    bool closeToTray = true;
    bool startMinimized = false;
    bool launchAtLogin = false;
    bool showAdvancedDrawer = false;
    bool showEqExpanded = false;

    // Auto-route & Pre-Registered Game Profiles (lowercase exe names)
    std::vector<std::wstring> autoRouteApps = { L"spotify.exe" };
    std::vector<std::wstring> gameProfiles71;
};

class ConfigStore {
public:
    static std::wstring getConfigDir();
    static std::wstring getConfigPath();

    static void applyPreset(PresetId preset, SpatialParams& params);
    static void copySoundstagePresetFields(SpatialParams& dst, const SpatialParams& src) noexcept;
    static const char* presetDisplayName(PresetId preset);

    static bool load(AppConfig& cfg);
    static bool save(const AppConfig& cfg);

    static bool setLaunchAtLogin(bool enable);
    static bool isLaunchAtLoginEnabled();
};

}  // namespace spatial
