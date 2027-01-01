#pragma once

#include <array>
#include <cstdint>
#include <map>
#include <string>
#include <vector>

#include "audio/bridge_low_latency.h"
#include "audio/game_preset_types.h"
#include "dsp/discrete_pinna.h"
#include "dsp/eq_presets.h"
#include "dsp/personal_hearing.h"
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
    VirtualRoom virtualRoom = VirtualRoom::ListeningRoom;
    float listeningDistanceM = 1.5f;
    LatencyMode latencyMode = LatencyMode::MusicBalanced;

    float stretchMaxDeg = 135.0f;
    float stretchCurve = 0.50f;
    float ambienceAmount = 1.00f;
    float heightAmount = 0.00f;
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

    // v1.3 Orthogonal Stage-B Scene Flavor / Manual Pro-Q EQ (remembered per scene; NEVER clobbers Headphone AutoEq!)
    bool eqMasterBypass = false;
    bool eqAutoLoudnessEnabled = true;
    bool flavorEqEnabled = false;
    EqPresetId flavorPresetId = EqPresetId::None;
    bool flavorManualModified = false;
    bool movieEqAutoLinked = false;
    int activeCustomEqSlot = -1; // -1 = none, 0..2 = UserEqSlot 1..3
    int flavorPeqCount = 0;
    float flavorUserPreampDb = 0.0f;
    float savedManualPreampDb = 0.0f; // Last manual Preamp value restored when user clicks "取消等响补偿"
    std::array<PeqBandSpec, kMaxCustomPeqBands> flavorPeq{};
};

// Per-scene Headphone Calibration (AutoEq) slot (shared across Blue 2.0 & Green 5.1/7.1 for the same SceneSlot).
// When AppConfig::hpCalApplyAllScenes is true (default), all 5 scenes mirror the active headphone seamlessly.
struct HeadphoneSceneConfig {
    bool eqEnabled = false;
    bool onlyWhenSpatialOn = false;
    bool bypassInHomeTheater = false;
    int targetMode = 0;            // 0 = HD 650 / JM-1, 1 = Harman, 2 = Flat Diffuse Field
    float optStrength = 1.00f;
    bool protectSpatialHf = true;
    bool keepSubBass = true;
    bool manualModified = false;
    std::string selectedKey;
    std::string selectedName;
    std::string selectedSource;
    bool customMode = false;
    std::string customLabel;
    std::array<PeqBandSpec, kMaxCustomPeqBands> peq{};
    int peqCount = 0;
    float peqPreampDb = 0.0f;
    std::array<PeqBandSpec, kMaxCustomPeqBands> baseBands{};
    int baseCount = 0;
    std::array<PeqBandSpec, kMaxCustomPeqBands> customRawPeq{};
    int customRawCount = 0;
    float customRawPreampDb = 0.0f;
};

// Personal Left/Right Hearing Calibration metadata & raw audiometry thresholds (Red Team #2 [MAJOR-1])
struct HearingProfileConfig {
    bool hasMeasurement = false;
    std::array<float, kHearingBands> rawThreshLDbfs{ -56.0f, -60.0f, -62.0f, -64.0f, -64.0f, -58.0f };
    std::array<float, kHearingBands> rawThreshRDbfs{ -56.0f, -60.0f, -62.0f, -64.0f, -64.0f, -58.0f };
    bool hasCenterAlign = false;
    std::array<float, kCenterAlignBands> centerBalanceDb{ 0.0f, 0.0f, 0.0f };
    std::string boundHpKey;
    std::string boundHpName;
    bool boundHpWasEnabled = false;
    std::wstring boundPhysicalId;
};

struct WorkshopPresetMemory {
    std::string paramSig;                   // "<title>|<id0>,<id1>,..." schema guard
    std::array<float, 8> params{};          // Remembered slider/toggle values
    std::array<float, 12> orbAzOffsetDeg{}; // Remembered 3D radar orb azimuth offsets
    std::array<float, 12> orbElOffsetDeg{}; // Remembered 3D radar orb elevation offsets
    std::array<float, 12> orbGainMul{       // Remembered 3D radar orb gain multipliers
        1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f
    };
};

struct DevLabSlotConfig {
    bool  useDirect14   = false; // A-slot (Baseline OBR) = false; B-slot (Prototype) = true
    int   roomTailMode  = 2;     // 0 = 纯干, 1 = 物理吸声室, 2 = 原版亮墙 (14ch only)
    int   angleEqLoud   = 0;     // 0 = 关, 1 = 适中 50%, 2 = 全平 (works on BOTH OBR & 14ch!)
    int   angleEqBright = 0;     // 0 = 关, 1 = 适中 50% (works on BOTH OBR & 14ch!)
    bool  obrBright     = true;  // OBR v2 提亮 (works on BOTH OBR 3OA and 14ch!)
    float heightAmount  = 0.00f; // [0.0, 1.0] OBR 3OA rear elevation (0.00 = pure horizontal factory; 0.20 = legacy 2.4 deg)
    float dirLiftDb     = 0.0f;  // [0.0, 2.0] dB peripheral directional lift (0.0 dB factory; 2.0 dB = legacy)
    float gamma         = 0.50f; // [0.00, 1.50] center peel curve gamma
    bool  softGs        = true;  // C^1 smooth [0.05, 0.15] Gram-Schmidt orthogonal gate (true = factory)

    static DevLabSlotConfig factoryBaseline() noexcept {
        DevLabSlotConfig s{};
        s.useDirect14   = false;
        s.roomTailMode  = 2;
        s.angleEqLoud   = 0;
        s.angleEqBright = 0;
        s.obrBright     = true;
        s.heightAmount  = 0.00f;
        s.dirLiftDb     = 0.0f;
        s.gamma         = 0.50f;
        s.softGs        = true;
        return s;
    }

    static DevLabSlotConfig factoryPrototype() noexcept {
        DevLabSlotConfig s{};
        s.useDirect14   = true;
        s.roomTailMode  = 2;
        s.angleEqLoud   = 0;
        s.angleEqBright = 0;
        s.obrBright     = true;
        s.heightAmount  = 0.00f;
        s.dirLiftDb     = 0.0f;
        s.gamma         = 0.50f;
        s.softGs        = true;
        return s;
    }

    bool isExactFactoryBaseline() const noexcept {
        return !useDirect14 && obrBright && softGs &&
               angleEqLoud == 0 && angleEqBright == 0 &&
               std::abs(heightAmount) < 1e-4f &&
               std::abs(dirLiftDb) < 1e-4f &&
               std::abs(gamma - 0.50f) < 1e-4f;
    }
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
    bool developerModeEnabled = false; // Opt-in Developer A/B sidebar card (global, zero impact on scene defaults)
    bool devActiveIsProto = false;     // Developer Lab A/B selector: false = A-slot (现版基线 OBR), true = B-slot (实验原型)
    bool devSlotsManaged = false;      // True once initialized by ConfigStore::load or syncActiveDevSlotToParams
    DevLabSlotConfig devBaseSlot  = DevLabSlotConfig::factoryBaseline();
    DevLabSlotConfig devProtoSlot = DevLabSlotConfig::factoryPrototype();

    // Auto-route & Pre-Registered Game Profiles (lowercase exe names)
    std::vector<std::wstring> autoRouteApps = { L"spotify.exe" };
    std::vector<std::wstring> gameProfiles71;

    // Spatial Workshop preferences (active script/user presets live in workshop*.ssfx)
    int workshopPresetIndex = 0;      // -1 = auto-saved draft, 0..N-1 = built-in, >=N = user library
    bool workshopShowCodeView = false;
    std::string workshopUserPrompt;
    std::string workshopParamSig;     // "<title>|<id0>,<id1>,..." guard preventing cross-preset param poisoning!
    std::array<float, 8> workshopSavedParams{};
    bool workshopHasSavedParams = false;
    std::map<std::string, WorkshopPresetMemory> workshopPresetMemory; // Per-preset slider + radar orb memory!

    // Headphone Optimization (AutoEq) preferences:
    // Architecturally stored per SceneSlot (5 scenes, shared across 2.0/7.1 planes).
    // hpCalApplyAllScenes defaults to true ("应用于所有声场预设") so single-headphone users configure once!
    bool hpCalApplyAllScenes = true;
    std::array<HeadphoneSceneConfig, static_cast<size_t>(SceneSlot::Count)> sceneHeadphones{};
    int hpCalTargetMode = 0;          // 0 = HD 650 (Spatial Rec), 1 = Harman, 2 = Flat Diffuse Field (DF)
    float hpCalOptStrength = 1.00f;   // AutoEq optimization strength [0..1] (default 100% with HF & sub-bass guardrails)
    bool hpCalProtectSpatialHf = true;// Default ON: protect >4.5 kHz pinna spatial localization
    bool hpCalKeepSubBass = true;     // Default ON: preserve flat headphone sub-bass below 90 Hz (Mode 0 OE w/ HD 650)
    bool hpCalManualModified = false; // True when user edited/added/deleted nodes on Pro-Q canvas after loading headphone
    std::string hpCalSelectedKey;     // Canonical key: "source|rigFolder|leafFolder"
    std::string hpCalSelectedName;    // Sanitized model display name
    std::string hpCalSelectedSource;  // Source attribution label (e.g. "oratory1990")
    std::vector<std::string> hpCalRecentKeys; // MRU up to 4 recently used headphone keys for 1-click re-selection!
    bool hpCalCustomMode = false;     // True when loaded via manual .txt import or clipboard paste
    std::string hpCalCustomLabel;     // Filename or "剪贴板配置"
    std::array<PeqBandSpec, kMaxCustomPeqBands> hpCalBaseBands{}; // Unscaled 100% calibrated base bands for lossless strength drag
    int hpCalBaseCount = 0;
    std::array<PeqBandSpec, kMaxCustomPeqBands> hpCalCustomRawPeq{};
    int hpCalCustomRawCount = 0;
    float hpCalCustomRawPreampDb = 0.0f;

    // Low-Latency Audio Bridge & Per-Game Auto-Preset preferences
    BridgeLatencyProfile bridgeLatencyProfile = BridgeLatencyProfile::Standard;
    int lastPhysicalSampleRate = 48000; // Remembered sanitized physical DAC SR for zero-reprepare boot
    bool gameAutoPresetEnabled = true;
    std::vector<GamePresetRule> gamePresetRules;

    // v1.3 Scene EQ User Slots (3 private slots for Custom scene) + pinned 4th tile presets
    std::array<UserEqSlot, 3> userEqSlots{};
    EqPresetId pinnedMusicExtraPreset = EqPresetId::MusicClassicalJazz;
    EqPresetId pinnedGameExtraPreset  = EqPresetId::GameAaaCinema;

    // v1.3/v1.5 Personal Left/Right Hearing Calibration & Pinna / BRIR / SOFA preferences
    HearingProfileConfig hearingProfile{};
    std::wstring pinnaCustomWavPath;
    std::string pinnaCustomWavName;
};

class ConfigStore {
public:
    static std::wstring getConfigDir();
    static std::wstring getConfigPath();

    static SceneProfile defaultSceneProfile(bool isGreen, SceneSlot slot) noexcept;
    static void initDefaultScenes(AppConfig& cfg) noexcept;
    static void applySceneProfile(SpatialParams& dst, const SceneProfile& src) noexcept;
    static void captureSceneProfile(SceneProfile& dst, const SpatialParams& src) noexcept;
    // Project active Developer Lab slot (A=Baseline OBR or B=Prototype) into cfg.params.dev*.
    // Guarantees literal 0.000e+00 bit-exact production parity (devProtoEnabled=false) on factory Baseline!
    static void syncActiveDevSlotToParams(AppConfig& cfg) noexcept;
    static void captureHeadphoneConfig(HeadphoneSceneConfig& dst, const AppConfig& src) noexcept;
    static bool applyHeadphoneConfig(AppConfig& dst, const HeadphoneSceneConfig& src) noexcept;
    static void mirrorLiveHeadphoneToAllScenes(AppConfig& cfg) noexcept;
    static bool isSceneAtDefault(bool isGreen, SceneSlot slot, const SceneProfile& cur) noexcept;
    static const char* sceneDisplayName(SceneSlot slot) noexcept;
    static SceneSlot legacyPresetToScene(PresetId preset) noexcept;

    static bool load(AppConfig& cfg, bool persistMigration = true);
    static bool save(const AppConfig& cfg, bool writeThrough = false);
    static bool loadFromPath(const std::wstring& path, AppConfig& cfg, bool persistMigration = true);
    static bool saveToPath(const std::wstring& path, const AppConfig& cfg, bool writeThrough = false);

    // Hard process-wide smoke-test isolation: disables all reads/writes to real user config.ini & HKCU Run.
    static void setSmokeTestMode(bool enable) noexcept;
    static bool isSmokeTestMode() noexcept;

    static bool setLaunchAtLogin(bool enable);
    static bool isLaunchAtLoginEnabled();
};

}  // namespace spatial
