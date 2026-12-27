#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <vector>

#include "audio/bridge_low_latency.h"
#include "audio/game_preset_engine.h"
#include "dsp/spatial_types.h"

namespace spatial {

enum class SceneSlot : int {
    Music = 0,
    Movie = 1,
    Game = 2,
    Custom = 3,
    Workshop = 4,
    Count = 5
};

// Legacy enum preserved only for v<=8 config.ini migration & tests
enum class PresetId : int {
    MusicWideStage = 0,
    MusicConcertHall = 1,
    MusicFull360 = 2,
    MovieLowLatency = 3,
    Game71Precision = 4,
    Custom = 5,
    Count = 6
};

// Per-scene remembered parameters (8 parallel slots: 4 Blue 2.0 + 4 Green 5.1/7.1).
// Global hardware/tool parameters (outputTarget, inputOverride, userTrimDb, EQ curves,
// hpCalEq, hotkeys, devices, apps) remain global across all scenes.
struct SceneProfile {
    EngineMode engineMode = EngineMode::WideStage3OA;
    RoomProfile roomProfile = RoomProfile::Ambient;
    LatencyMode latencyMode = LatencyMode::MusicBalanced;

    float stretchMaxDeg = 135.0f;
    float stretchCurve = 0.50f;
    float ambienceAmount = 1.00f;
    float heightAmount = 0.20f;
    float leakCenter = 0.00f;
    float vocalDirectMix = 0.00f;
    float diffuseAmbientSend = 1.00f;
    float rearAirDb = 0.00f;
    bool bassBypassEnabled = true;
    float bassBypassHz = 80.0f;

    // Optional local reference A/B fields
    float earyLeakCenter = 0.00f;
    float earyCrosstalk = 0.10f;
    float earyRearBias = 0.50f;
    float earyLfeCutoffHz = 80.0f;
    float earyLfeLevelDb = 0.0f;

    // Native 5.1/7.1 (Green) headphone controls
    bool nativeLfeDryBypass = true;
    float nativeLfeGainDb = 0.0f;
    float nativeSurroundTrimDb = 0.0f;

    // Per-scene remembered tool toggles (user-requested!)
    LevelerStrength levelerStrength = LevelerStrength::Off;
    bool eqEnabled = false;
};

struct AppConfig {
    // Active scene per signal plane (Blue = 2.0 stereo upmix, Green = native 5.1/7.1)
    SceneSlot activeBlueScene = SceneSlot::Music;
    SceneSlot activeGreenScene = SceneSlot::Game;
    std::array<SceneProfile, static_cast<size_t>(SceneSlot::Count)> blueScenes{};
    std::array<SceneProfile, static_cast<size_t>(SceneSlot::Count)> greenScenes{};

    // Live active DSP params (always synced from active plane's SceneProfile + global fields)
    SpatialParams params{};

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

    // Spatial Workshop preferences (active script/user presets live in workshop*.ssfx)
    int workshopPresetIndex = 0;      // -1 = auto-saved draft, 0..7 = built-in, >=8 = user library
    bool workshopShowCodeView = false;
    bool workshopDevMode = false;     // Developer Audition Mode: shows all T01-T44 benchmark implementations
    std::string workshopUserPrompt;
    std::string workshopParamSig;     // "<title>|<id0>,<id1>,..." guard preventing cross-preset param poisoning!
    std::array<float, 8> workshopSavedParams{};
    bool workshopHasSavedParams = false;

    // Global Unified Equalizer & Headphone Optimization (AutoEq) preferences (bound to physical headphone, NOT per-scene!)
    int hpCalTargetMode = 0;          // 0 = HD 650 (Spatial Rec), 1 = Harman, 2 = Flat Diffuse Field (DF)
    float hpCalOptStrength = 0.65f;   // AutoEq optimization strength [0..1] scaling hpCalBaseBands -> WYSIWYG params.hpCalPeq
    bool hpCalProtectSpatialHf = true;// Default ON: protect >4.5 kHz pinna spatial localization
    bool hpCalKeepSubBass = true;     // Default ON: preserve flat headphone sub-bass below 90 Hz (Mode 0 OE w/ HD 650)
    bool hpCalManualModified = false; // True when user edited/added/deleted nodes on Pro-Q canvas after loading headphone
    std::string hpCalSelectedKey;     // Canonical key: "source|rigFolder|leafFolder"
    std::string hpCalSelectedName;    // Sanitized model display name
    std::string hpCalSelectedSource;  // Source attribution label (e.g. "oratory1990")
    bool hpCalCustomMode = false;     // True when loaded via manual .txt import or clipboard paste
    std::string hpCalCustomLabel;     // Filename or "剪贴板配置"
    std::array<PeqBandSpec, kMaxCustomPeqBands> hpCalBaseBands{}; // Unscaled 100% calibrated base bands for lossless strength drag
    int hpCalBaseCount = 0;
    std::array<PeqBandSpec, kMaxCustomPeqBands> hpCalCustomRawPeq{};
    int hpCalCustomRawCount = 0;
    float hpCalCustomRawPreampDb = 0.0f;

    // Low-Latency Audio Bridge & Per-Game Auto-Preset preferences
    BridgeLatencyProfile bridgeLatencyProfile = BridgeLatencyProfile::Standard;
    bool gameAutoPresetEnabled = true;
    std::vector<GamePresetRule> gamePresetRules;
};

class ConfigStore {
public:
    static std::wstring getConfigDir();
    static std::wstring getConfigPath();

    static SceneProfile defaultSceneProfile(bool isGreen, SceneSlot slot) noexcept;
    static void initDefaultScenes(AppConfig& cfg) noexcept;
    static void applySceneProfile(SpatialParams& dst, const SceneProfile& src) noexcept;
    static void captureSceneProfile(SceneProfile& dst, const SpatialParams& src) noexcept;
    static bool isSceneAtDefault(bool isGreen, SceneSlot slot, const SceneProfile& cur) noexcept;
    static const char* sceneDisplayName(SceneSlot slot) noexcept;
    static SceneSlot legacyPresetToScene(PresetId preset) noexcept;

    // Legacy compatibility helper (maps PresetId -> SceneProfile)
    static void applyPreset(PresetId preset, SpatialParams& params);

    static bool load(AppConfig& cfg, bool persistMigration = true);
    static bool save(const AppConfig& cfg);
    static bool loadFromPath(const std::wstring& path, AppConfig& cfg, bool persistMigration = true);
    static bool saveToPath(const std::wstring& path, const AppConfig& cfg);

    // Hard process-wide smoke-test isolation: disables all reads/writes to real user config.ini & HKCU Run.
    static void setSmokeTestMode(bool enable) noexcept;
    static bool isSmokeTestMode() noexcept;

    static bool setLaunchAtLogin(bool enable);
    static bool isLaunchAtLoginEnabled();
};

}  // namespace spatial
