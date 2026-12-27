#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

#include "audio/bridge_low_latency.h"
#include "audio/process_sentinel.h"

namespace spatial {

// Per-game acoustic preset mode (orthogonal to autoRoute71 and bridgeLatencyPref).
enum class GamePresetMode : int {
    Auto = 0,           // Use remembered tweaks / genre heuristic / global default
    CompetitiveFps = 1, // Crisp Direct room, low latency, tight footsteps, controlled LFE
    Immersive3A = 2,    // Wide Ambient room, low latency, full cinematic weight
    Custom = 3,         // User-defined custom dual-plane acoustic profile
    Off = 4             // Explicitly opt out of automatic acoustic preset (e.g. rhythm games)
};

enum class GameBridgeLatencyPref : int {
    Auto = 0,                // Heuristic default: LowLatency (NEVER auto-Exclusive!)
    Standard = 1,            // Force Standard shared bridge
    LowLatency = 2,          // Force LowLatency shared bridge
    ExclusiveLowLatency = 3  // Explicit opt-in WASAPI Exclusive (subject to Voice-Exclusive safety gate!)
};

enum class GameGenreHint : int {
    Unknown = 0,
    CompetitiveFps = 1,
    Immersive3A = 2,
    RhythmOptOut = 3
};

enum class ExclusiveDowngradeReason : int {
    None = 0,
    VoiceAppOnPhysical = 1,
    NonRoutedAppOnPhysical = 2,
    PerAppModeBlocked = 3,
    HomeTheaterBlocked = 4,
    VoiceCooldownActive = 5
};

enum class GameOsdEvent : int {
    None = 0,
    Engaged = 1,
    SwitchedGame = 2,
    UpdatedRule = 3,
    Restored = 4,
    ExclusiveDowngraded = 5
};

// Pure value-type dual-plane acoustic overlay (zero dependency on dsp/spatial_types.h or app/config_store.h!).
// Carries BOTH Blue (2.0 stereo upmix) and Green (native 5.1/7.1) parameters so mid-game
// cutscene (2.0) <-> gameplay (7.1) flips preserve the game's identity without corrupting global SceneProfiles.
struct GameAcousticProfile {
    // Shared across Blue & Green
    int roomProfile = 1;           // 0 = Ambient, 1 = Direct, 2 = Reverberant
    float vocalDirectMix = 0.0f;   // [0.0, 1.0]
    int levelerStrength = 0;       // 0 = Off, 1 = Light, 2 = Medium, 3 = Strong

    // Blue (2.0 stereo upmix) plane
    int dspLatencyMode = 0;        // 0 = VideoLowLatency (9.3ms), 1 = MusicBalanced (20ms), 2 = MusicHighRes (40ms)
    float stretchMaxDeg = 90.0f;   // [30.0, 135.0]
    float ambienceAmount = 0.45f;  // [0.0, 1.5]
    float diffuseAmbientSend = 0.50f; // [0.0, 1.0]

    // Green (native 5.1/7.1) plane
    bool nativeLfeDryBypass = true;
    float nativeLfeGainDb = -1.0f;       // [-6.0, +6.0]
    float nativeSurroundTrimDb = 2.5f;   // [-3.0, +6.0]

    static GameAcousticProfile competitiveFps() noexcept {
        GameAcousticProfile p{};
        p.roomProfile = 1;            // Direct (anechoic precision)
        p.vocalDirectMix = 0.0f;
        p.levelerStrength = 0;
        p.dspLatencyMode = 0;         // VideoLowLatency 9.3ms
        p.stretchMaxDeg = 90.0f;
        p.ambienceAmount = 0.45f;
        p.diffuseAmbientSend = 0.50f;
        p.nativeLfeDryBypass = true;
        p.nativeLfeGainDb = -1.0f;    // Prevent explosions from masking footsteps
        p.nativeSurroundTrimDb = 2.5f;// Highlight side/rear footsteps
        return p;
    }

    static GameAcousticProfile immersive3A() noexcept {
        GameAcousticProfile p{};
        p.roomProfile = 0;            // Ambient (BS.1116 listening room)
        p.vocalDirectMix = 0.0f;
        p.levelerStrength = 0;
        p.dspLatencyMode = 0;         // VideoLowLatency 9.3ms (tight A/V lip-sync!)
        p.stretchMaxDeg = 125.0f;
        p.ambienceAmount = 1.05f;
        p.diffuseAmbientSend = 1.00f;
        p.nativeLfeDryBypass = true;
        p.nativeLfeGainDb = 1.5f;     // Cinematic sub-bass weight
        p.nativeSurroundTrimDb = 1.0f;
        return p;
    }

    void sanitize() noexcept {
        auto clampF = [](float v, float lo, float hi, float fb) noexcept {
            return std::isfinite(v) ? std::clamp(v, lo, hi) : fb;
        };
        roomProfile = std::clamp(roomProfile, 0, 2);
        vocalDirectMix = clampF(vocalDirectMix, 0.0f, 1.0f, 0.0f);
        levelerStrength = std::clamp(levelerStrength, 0, 3);
        dspLatencyMode = std::clamp(dspLatencyMode, 0, 2);
        stretchMaxDeg = clampF(stretchMaxDeg, 30.0f, 135.0f, 90.0f);
        ambienceAmount = clampF(ambienceAmount, 0.0f, 1.5f, 1.0f);
        diffuseAmbientSend = clampF(diffuseAmbientSend, 0.0f, 1.0f, 1.0f);
        nativeLfeGainDb = clampF(nativeLfeGainDb, -6.0f, 6.0f, 0.0f);
        nativeSurroundTrimDb = clampF(nativeSurroundTrimDb, -3.0f, 6.0f, 0.0f);
    }

    bool equalsForPlane(const GameAcousticProfile& o, bool isNativeSurround) const noexcept {
        if (roomProfile != o.roomProfile || levelerStrength != o.levelerStrength ||
            std::abs(vocalDirectMix - o.vocalDirectMix) > 1e-4f) {
            return false;
        }
        if (isNativeSurround) {
            return nativeLfeDryBypass == o.nativeLfeDryBypass &&
                   std::abs(nativeLfeGainDb - o.nativeLfeGainDb) <= 1e-3f &&
                   std::abs(nativeSurroundTrimDb - o.nativeSurroundTrimDb) <= 1e-3f;
        }
        return dspLatencyMode == o.dspLatencyMode &&
               std::abs(stretchMaxDeg - o.stretchMaxDeg) <= 1e-3f &&
               std::abs(ambienceAmount - o.ambienceAmount) <= 1e-4f &&
               std::abs(diffuseAmbientSend - o.diffuseAmbientSend) <= 1e-4f;
    }
};

struct GamePresetRule {
    std::wstring exeKey; // Canonical ASCII-lowercase exe name (sanitized against INI injection)
    GamePresetMode mode = GamePresetMode::Auto;
    GameBridgeLatencyPref bridgeLatencyPref = GameBridgeLatencyPref::Auto;
    bool autoRoute71 = false;
    bool hasCustomAcoustic = false;
    GameAcousticProfile customAcoustic{};
};

struct GameRememberedTweaks {
    GamePresetMode forMode = GamePresetMode::Auto;
    GameAcousticProfile acoustic{};
};

struct GameResolverInput {
    std::vector<AudioSessionEntry> sessions;
    std::wstring virtualEndpointId;
    std::wstring physicalEndpointId;
    bool globalModeRunning = false;
    bool isNativeSurround = false; // Green (5.1/7.1) vs Blue (2.0)
    bool isHomeTheater = false;
    bool autoPresetMasterEnabled = true;

    // Live UI/bridge state snapshot used on entry to remember what to restore on exit
    int currentSceneSlot = 0; // Matches SceneSlot ordinal (0=Music, 1=Movie, 2=Game, 3=Custom)
    BridgeLatencyProfile currentBridgeLatency = BridgeLatencyProfile::Standard;
    bool currentWorkshopEnabled = false;
};

struct GameResolverDecision {
    bool isEngaged = false;
    bool acousticActive = false;          // True when an acoustic game overlay should be applied (false when Off or user overrode scene)
    bool sceneOverriddenByUser = false;
    bool latencyOverriddenByUser = false;

    // Idempotent edge-triggered actions for Step 4 integration
    bool acousticChanged = false;
    bool bridgeLatencyChanged = false;
    bool gameEqChanged = false;
    bool shouldRestorePriorScene = false;
    bool shouldRestorePriorBridgeLatency = false;
    bool shouldRestorePriorEq = false;
    bool shouldSuspendWorkshop = false;
    bool shouldRestoreWorkshop = false;
    bool eqOverriddenByUser = false;
    GameOsdEvent osdEvent = GameOsdEvent::None;

    // Current resolved state
    std::wstring activeGameExe;           // Display exeName (or empty when disengaged)
    std::wstring activeGameKey;           // Canonical lowercase key
    GamePresetMode effectiveMode = GamePresetMode::Auto;
    GameAcousticProfile effectiveAcoustic{};
    int effectiveGameEqId = 0;            // Matches spatial::EqPresetId ordinal (0 = no game EQ override)
    BridgeLatencyProfile requestedBridgeLatency = BridgeLatencyProfile::Standard;
    BridgeLatencyProfile effectiveBridgeLatency = BridgeLatencyProfile::Standard;
    ExclusiveDowngradeReason exclusiveDowngradeReason = ExclusiveDowngradeReason::None;
    std::wstring blockingVoiceExe;

    // Saved restoration targets (valid when shouldRestorePrior* is true)
    int restoreSceneSlot = 0;
    BridgeLatencyProfile restoreBridgeLatency = BridgeLatencyProfile::Standard;

    // True whenever the host app should keep 2.5s background session polling active even while minimized to tray!
    bool needsBackgroundSessionPoll = false;
};

namespace game_preset_util {

inline std::wstring toLowerAscii(std::wstring s) {
    for (auto& c : s) {
        if (c >= L'A' && c <= L'Z') {
            c = static_cast<wchar_t>(c - L'A' + L'a');
        }
    }
    return s;
}

// Canonicalize exeKey safely for INI persistence (ASCII lowercase, strips CR/LF/=/;/| and trims whitespace).
inline std::wstring canonicalizeExeKey(const std::wstring& raw) {
    std::wstring out;
    out.reserve(raw.size());
    for (wchar_t c : raw) {
        if (c == L'\r' || c == L'\n' || c == L';' || c == L'=' || c == L'|' || c == L'\0') continue;
        if (c >= L'A' && c <= L'Z') c = static_cast<wchar_t>(c - L'A' + L'a');
        out.push_back(c);
    }
    while (!out.empty() && (out.front() == L' ' || out.front() == L'\t')) out.erase(out.begin());
    while (!out.empty() && (out.back() == L' ' || out.back() == L'\t')) out.pop_back();
    return out;
}

// Built-in zero-OpenProcess heuristic genre classifier (exact exeName + safe folder tokens for generic UE shipping exes).
inline GameGenreHint classifyGameGenreHint(const std::wstring& exeName, const std::wstring& sessionPath = {}) {
    const std::wstring key = canonicalizeExeKey(exeName);
    if (key.empty() || ProcessSentinel::isVoiceExcludedExe(key) ||
        ProcessSentinel::isMusicPlayerExe(key) || ProcessSentinel::isVideoPlayerExe(key) ||
        ProcessSentinel::isBrowserExe(key) || ProcessSentinel::isNonGameHelperExe(key)) {
        return GameGenreHint::Unknown;
    }

    // 1. Rhythm / music-timing games -> opt-out by default (never dry-room or distort music timing games!)
    static constexpr const wchar_t* kRhythmGames[] = {
        L"osu!.exe", L"musedash.exe", L"djmax respect v.exe",
        L"a dance of fire and ice.exe", L"adofai.exe",
        L"beatsaber.exe", L"clonehero.exe", L"etterna.exe",
        L"stepmania.exe", L"projectdiva_megamix.exe", L"rhythm doctor.exe"
    };
    for (const wchar_t* r : kRhythmGames) {
        if (key == r) return GameGenreHint::RhythmOptOut;
    }

    // 2. Competitive FPS / tactical shooters (footstep precision priority)
    static constexpr const wchar_t* kFpsGames[] = {
        L"cs2.exe", L"csgo.exe",
        L"valorant-win64-shipping.exe", L"valorant.exe",
        L"r5apex.exe", L"r5apex_dx12.exe",
        L"tslgame.exe", L"overwatch.exe",
        L"rainbowsix.exe", L"rainbowsix_vulkan.exe", L"rainbowsix_be.exe",
        L"cod.exe", L"modernwarfare.exe", L"blackops6.exe",
        L"escapefromtarkov.exe", L"escapefromtarkovbe.exe",
        L"deltaforceclient-win64-shipping.exe", L"df_client.exe",
        L"discovery.exe", // The Finals
        L"bf2042.exe", L"bfv.exe", L"bf1.exe", L"bf4.exe",
        L"marvel-win64-shipping.exe", // Marvel Rivals
        L"project8.exe", L"deadlock.exe",
        L"crossfire.exe", L"crossfire_x64.exe",
        L"uagame-win64-shipping.exe", L"arenabreakoutinfinite.exe",
        L"huntgame.exe", L"hellletloose-win64-shipping.exe",
        L"readyornot-win64-shipping.exe", L"squadgame.exe",
        L"insurgencyclient-win64-shipping.exe",
        L"destiny2.exe", L"fragpunk.exe", L"strinova-win64-shipping.exe",
        L"naraka.exe", L"narakabladepoint.exe",
        L"pubg.exe", L"fortniteclient-win64-shipping.exe"
    };
    for (const wchar_t* f : kFpsGames) {
        if (key == f) return GameGenreHint::CompetitiveFps;
    }

    // 3. Immersive 3A / RPG / open-world / sim games (cinematic width + sub-bass weight)
    static constexpr const wchar_t* k3AGames[] = {
        L"cyberpunk2077.exe", L"eldenring.exe",
        L"bg3.exe", L"bg3_dx11.exe",
        L"rdr2.exe", L"witcher3.exe", L"gta5.exe", L"gta5_enhanced.exe",
        L"b1-win64-shipping.exe", // Black Myth: Wukong
        L"gow.exe", L"gowr.exe", L"ghostoftsushima.exe",
        L"monsterhunterwilds.exe", L"monsterhunterworld.exe", L"monsterhunterrise.exe",
        L"horizonzerodawn.exe", L"horizonforbiddenwest.exe",
        L"starfield.exe", L"skyrimse.exe", L"fallout4.exe",
        L"sekiro.exe", L"armoredcore6.exe", L"darksoulsiii.exe",
        L"alanwake2.exe", L"control_dx12.exe",
        L"re4.exe", L"re2.exe", L"re3.exe", L"re8.exe",
        L"tlou-i.exe", L"tlou-ii.exe", L"spider-man.exe", L"spider-man2.exe",
        L"genshinimpact.exe", L"yuanshen.exe", L"starrail.exe", L"zenlesszonezero.exe",
        L"forzahorizon5.exe", L"forza_gaming.desktop.x64_release_final.exe",
        L"f1_24.exe", L"f1_25.exe", L"flightsimulator.exe", L"flightsimulator2024.exe",
        L"eurotrucks2.exe", L"amtrucks.exe", L"acs.exe", L"ac2-win64-shipping.exe",
        L"palworld-win64-shipping.exe", L"helldivers2.exe", L"hogwartslegacy.exe",
        L"kingdomcome.exe", L"kingdomcome2.exe", L"acshadows.exe",
        L"ff7rebirth_.exe", L"ff7remake_.exe", L"ffxvi.exe",
        L"shproto-win64-shipping.exe", L"metaphor.exe", L"p3r.exe",
        L"liesofp-win64-shipping.exe", L"sandfall-win64-shipping.exe",
        L"stellarblade-win64-shipping.exe", L"deathstranding.exe"
    };
    for (const wchar_t* a : k3AGames) {
        if (key == a) return GameGenreHint::Immersive3A;
    }

    // 4. Folder-token fallback for generic UE / Unity executables (e.g. Client-Win64-Shipping.exe, Game.exe)
    if (!sessionPath.empty()) {
        const bool isGenericGameExe =
            (key == L"client-win64-shipping.exe") ||
            (key == L"game-win64-shipping.exe") ||
            (key == L"game.exe") ||
            (key.find(L"-win64-shipping.exe") != std::wstring::npos);
        if (isGenericGameExe) {
            const std::wstring lp = toLowerAscii(sessionPath);
            static constexpr const wchar_t* kFpsFolders[] = {
                L"\\delta force\\", L"\\deltaforce\\", L"\\valorant\\",
                L"\\the finals\\", L"\\arena breakout\\", L"\\ready or not\\",
                L"\\hell let loose\\", L"\\squad\\", L"\\insurgency\\",
                L"\\marvel rivals\\", L"\\strinova\\", L"\\fortnite\\"
            };
            for (const wchar_t* tok : kFpsFolders) {
                if (lp.find(tok) != std::wstring::npos) return GameGenreHint::CompetitiveFps;
            }
            static constexpr const wchar_t* k3AFolders[] = {
                L"\\wuthering waves\\", L"\\black myth\\", L"\\blackmythwukong\\",
                L"\\expedition 33\\", L"\\lies of p\\", L"\\silent hill 2\\",
                L"\\hogwarts legacy\\", L"\\palworld\\", L"\\stellar blade\\",
                L"\\final fantasy vii\\"
            };
            for (const wchar_t* tok : k3AFolders) {
                if (lp.find(tok) != std::wstring::npos) return GameGenreHint::Immersive3A;
            }
        }
    }

    return GameGenreHint::Unknown;
}

// Per-game authoritative EQ preset matcher (returns EqPresetId ordinal without depending on dsp headers:
// 15=CS2, 16=Valorant, 17=PUBG, 18=3A Cinema, 19=Apex, 20=DeltaForce, 21=Tarkov, 22=Rainbow6, 23=Naraka, 24=MOBA, 0=None).
inline int classifyGameEqPresetId(const std::wstring& exeName, const std::wstring& sessionPath = {}) {
    const std::wstring key = canonicalizeExeKey(exeName);
    if (key.empty() || ProcessSentinel::isVoiceExcludedExe(key) ||
        ProcessSentinel::isMusicPlayerExe(key) || ProcessSentinel::isVideoPlayerExe(key) ||
        ProcessSentinel::isBrowserExe(key) || ProcessSentinel::isNonGameHelperExe(key)) {
        return 0;
    }
    const GameGenreHint hint = classifyGameGenreHint(key, sessionPath);
    if (hint == GameGenreHint::RhythmOptOut) return 0;

    if (key == L"cs2.exe" || key == L"csgo.exe") return 15; // GameCs2
    if (key == L"valorant-win64-shipping.exe" || key == L"valorant.exe") return 16; // GameValorant
    if (key == L"tslgame.exe" || key == L"pubg.exe") return 17; // GamePubg
    if (key == L"r5apex.exe" || key == L"r5apex_dx12.exe") return 19; // GameApex
    if (key == L"deltaforceclient-win64-shipping.exe" || key == L"df_client.exe") return 20; // GameDeltaForce
    if (key == L"escapefromtarkov.exe" || key == L"escapefromtarkovbe.exe") return 21; // GameTarkov
    if (key == L"rainbowsix.exe" || key == L"rainbowsix_vulkan.exe" || key == L"rainbowsix_be.exe") return 22; // GameRainbow6
    if (key == L"naraka.exe" || key == L"narakabladepoint.exe") return 23; // GameNaraka
    if (key == L"league of legends.exe" || key == L"dota2.exe") return 24; // GameMoba

    if (!sessionPath.empty()) {
        const std::wstring lp = toLowerAscii(sessionPath);
        if (lp.find(L"\\valorant\\") != std::wstring::npos) return 16;
        if (lp.find(L"\\delta force\\") != std::wstring::npos || lp.find(L"\\deltaforce\\") != std::wstring::npos) return 20;
    }
    if (hint == GameGenreHint::Immersive3A) return 18; // GameAaaCinema
    return 0;
}

}  // namespace game_preset_util

// Deterministic, pure-logic Per-Game Auto-Preset & Low-Latency Bridge State Machine.
// Hardened against all Red Team #3 edge cases:
//  - Monotonic injected clock (int64_t nowMs) for sub-5ms exhaustive unit tests
//  - Strict Global vs Per-App session eligibility (never hijacks music from unrouted physical games)
//  - Voice-Exclusive Safety Gate using allEndpointIds on active & inactive voice apps + 30s anti-flap cooldown
//  - Dual-condition hysteresis: 4s process-gone handoff vs 60s silent cutscene hold vs 20s competing-app yield
//  - Independent scene & latency user overrides tracked by live PID (persists Alt-Tab, resets on game restart)
//  - Mid-game Blue (2.0) <-> Green (7.1) plane flips keep engagement & overrides intact with zero bridge restart
//  - Multi-game deterministic tie-break (explicit rule > newly launched PID > incumbent > canonical exeKey)
class GamePresetResolver {
public:
    static constexpr int64_t kProcessHandoffGraceMs    = 4000;  // Exited/splash -> shipping exe handoff
    static constexpr int64_t kAltTabYieldMs            = 20000; // Silent game + competing Spotify/Chrome on virtual
    static constexpr int64_t kIdleCutsceneHoldMs       = 60000; // Silent loading/cutscene with no competing audio
    static constexpr int64_t kExclusiveVoiceCooldownMs = 30000; // Anti-flap cooldown after Discord/WeChat leaves DAC

    void reset() {
        engaged_ = false;
        activeGameKey_.clear();
        activeGameExe_.clear();
        activeGamePids_.clear();
        priorSceneSlot_ = 0;
        priorBridgeLatency_ = BridgeLatencyProfile::Standard;
        suspendedWorkshop_ = false;
        sceneOverriddenByUser_ = false;
        latencyOverriddenByUser_ = false;
        eqOverriddenByUser_ = false;
        silentSinceMs_ = -1;
        goneSinceMs_ = -1;
        lastVoiceOnPhysicalMs_ = -1;
        lastNowMs_ = 0;
        hasTicked_ = false;
        prevSeenGamePids_.clear();
        overriddenScenePids_.clear();
        overriddenLatencyPids_.clear();
        overriddenEqPids_.clear();
        emittedInitialized_ = false;
        lastEmittedNativeSurround_ = false;
        lastEmittedAcousticActive_ = false;
        lastEmittedAcoustic_ = GameAcousticProfile{};
        lastEmittedBridgeLatency_ = BridgeLatencyProfile::Standard;
        lastEmittedDowngrade_ = ExclusiveDowngradeReason::None;
        lastEmittedGameEqId_ = 0;
    }

    void setGlobalDefaultMode(GamePresetMode mode) noexcept {
        if (mode == GamePresetMode::CompetitiveFps || mode == GamePresetMode::Immersive3A || mode == GamePresetMode::Off) {
            globalDefaultMode_ = mode;
        }
    }
    GamePresetMode globalDefaultMode() const noexcept { return globalDefaultMode_; }

    void upsertRule(GamePresetRule rule) {
        rule.exeKey = game_preset_util::canonicalizeExeKey(rule.exeKey);
        if (rule.exeKey.empty()) return;
        rule.customAcoustic.sanitize();

        // If the user explicitly changed the mode for a game, discard stale tweaks bound to a different mode
        auto twIt = tweaks_.find(rule.exeKey);
        if (twIt != tweaks_.end() && rule.mode != GamePresetMode::Auto && twIt->second.forMode != rule.mode) {
            tweaks_.erase(twIt);
        }
        rules_[rule.exeKey] = std::move(rule);
    }

    void removeRule(const std::wstring& exeName) {
        const std::wstring key = game_preset_util::canonicalizeExeKey(exeName);
        rules_.erase(key);
    }

    const GamePresetRule* findRule(const std::wstring& exeName) const {
        const std::wstring key = game_preset_util::canonicalizeExeKey(exeName);
        auto it = rules_.find(key);
        return (it != rules_.end()) ? &it->second : nullptr;
    }

    const std::unordered_map<std::wstring, GamePresetRule>& rules() const noexcept { return rules_; }

    // Record user slider/room tweaks made while a game preset is actively engaged (never corrupts global SceneProfiles!).
    void recordGameTweaks(const std::wstring& exeName, GamePresetMode forMode, GameAcousticProfile acoustic) {
        const std::wstring key = game_preset_util::canonicalizeExeKey(exeName);
        if (key.empty() || forMode == GamePresetMode::Off) return;
        acoustic.sanitize();
        if (forMode == GamePresetMode::Custom) {
            auto& r = rules_[key];
            r.exeKey = key;
            r.mode = GamePresetMode::Custom;
            r.hasCustomAcoustic = true;
            r.customAcoustic = acoustic;
        } else {
            tweaks_[key] = GameRememberedTweaks{ forMode, acoustic };
        }
    }

    const GameRememberedTweaks* findRememberedTweaks(const std::wstring& exeName) const {
        const std::wstring key = game_preset_util::canonicalizeExeKey(exeName);
        auto it = tweaks_.find(key);
        return (it != tweaks_.end()) ? &it->second : nullptr;
    }

    // Explicit user actions — strictly respected so the resolver NEVER fights the user!
    void notifyUserManualSceneChange(int64_t nowMs) {
        clampClock(nowMs);
        if (!engaged_) return;
        sceneOverriddenByUser_ = true;
        suspendedWorkshop_ = false; // User explicitly took over scene
        if (!activeGameKey_.empty() && !activeGamePids_.empty()) {
            overriddenScenePids_[activeGameKey_] = activeGamePids_;
        }
    }

    void notifyUserManualLatencyChange(int64_t nowMs) {
        clampClock(nowMs);
        if (!engaged_) return;
        latencyOverriddenByUser_ = true;
        if (!activeGameKey_.empty() && !activeGamePids_.empty()) {
            overriddenLatencyPids_[activeGameKey_] = activeGamePids_;
        }
    }

    void notifyUserManualEqChange(int64_t nowMs) {
        clampClock(nowMs);
        if (!engaged_) return;
        eqOverriddenByUser_ = true;
        if (!activeGameKey_.empty() && !activeGamePids_.empty()) {
            overriddenEqPids_[activeGameKey_] = activeGamePids_;
        }
    }

    void notifyUserManualWorkshopChange(bool enabled, int64_t nowMs) {
        clampClock(nowMs);
        if (!engaged_) return;
        if (enabled) {
            sceneOverriddenByUser_ = true;
            suspendedWorkshop_ = false;
            if (!activeGameKey_.empty() && !activeGamePids_.empty()) {
                overriddenScenePids_[activeGameKey_] = activeGamePids_;
            }
        }
    }

    // Editing a rule explicitly in the UI clears any prior manual override for that game so it applies immediately.
    void notifyRuleUpdated(const std::wstring& exeName, int64_t nowMs) {
        clampClock(nowMs);
        const std::wstring key = game_preset_util::canonicalizeExeKey(exeName);
        overriddenScenePids_.erase(key);
        overriddenLatencyPids_.erase(key);
        overriddenEqPids_.erase(key);
        if (engaged_ && activeGameKey_ == key) {
            sceneOverriddenByUser_ = false;
            latencyOverriddenByUser_ = false;
            eqOverriddenByUser_ = false;
            forceRuleUpdateOsd_ = true;
        }
    }

    bool isEngaged() const noexcept { return engaged_; }
    bool isSceneOverriddenByUser() const noexcept { return sceneOverriddenByUser_; }
    bool isLatencyOverriddenByUser() const noexcept { return latencyOverriddenByUser_; }
    bool isEqOverriddenByUser() const noexcept { return eqOverriddenByUser_; }

    GameResolverDecision tick(const GameResolverInput& input, int64_t nowMs) {
        nowMs = clampClock(nowMs);
        GameResolverDecision dec{};
        dec.restoreSceneSlot = priorSceneSlot_;
        dec.restoreBridgeLatency = priorBridgeLatency_;

        // 1. Collect live session metadata, voice/physical exclusive blockers, and competing non-game audio
        bool voiceOnPhysical = false;
        std::wstring blockingVoiceExe;
        bool otherAppOnPhysical = false;
        bool hasCompetingNonGameActive = false;
        bool hasInactiveWarmupGame = false;

        std::unordered_map<std::wstring, std::vector<uint32_t>> livePidsByExe;
        std::vector<uint32_t> currentAllGamePids;

        struct Candidate {
            const AudioSessionEntry* session = nullptr;
            std::wstring key;
            bool hasExplicitRule = false;
            bool isNewlyLaunched = false;
            bool isIncumbent = false;
            GamePresetMode effectiveMode = GamePresetMode::Auto;
            GameAcousticProfile effectiveAcoustic{};
            BridgeLatencyProfile requestedLatency = BridgeLatencyProfile::Standard;
        };
        std::vector<Candidate> activeCandidates;

        for (const auto& s : input.sessions) {
            const std::wstring key = game_preset_util::canonicalizeExeKey(s.exeName);
            if (key.empty()) continue;

            // Collect PIDs for live session
            auto& pidVec = livePidsByExe[key];
            if (!s.allPids.empty()) {
                for (uint32_t p : s.allPids) {
                    if (std::find(pidVec.begin(), pidVec.end(), p) == pidVec.end()) pidVec.push_back(p);
                }
            } else if (s.pid != 0) {
                if (std::find(pidVec.begin(), pidVec.end(), s.pid) == pidVec.end()) pidVec.push_back(s.pid);
            }

            // Voice-Exclusive blocker check: ANY non-expired voice session (active OR inactive!)
            // present on physicalEndpointId (or unknown/empty endpoint) blocks WASAPI Exclusive Mode!
            if (s.isVoiceExcluded || s.category == AppCategory::Voice) {
                if (sessionTouchesEndpointOrUnknown(s, input.physicalEndpointId)) {
                    if (!voiceOnPhysical) {
                        voiceOnPhysical = true;
                        blockingVoiceExe = s.exeName;
                    }
                }
                continue;
            }

            // In Per-App Mode, any active unrouted non-voice app sitting on physicalEndpointId also blocks Exclusive!
            if (!input.globalModeRunning && s.isActive && !s.activeStreamOnVirtual && !s.isRoutedToVirtual) {
                if (sessionTouchesEndpointOrUnknown(s, input.physicalEndpointId)) {
                    otherAppOnPhysical = true;
                }
            }

            const bool isGame = isRecognizedGame(s, key);
            if (!isGame) {
                if (isSessionActiveOnSpatialPath(s, input)) {
                    hasCompetingNonGameActive = true;
                }
                continue;
            }

            for (uint32_t p : pidVec) currentAllGamePids.push_back(p);

            const bool activeEligible = isSessionActiveOnSpatialPath(s, input);
            if (!activeEligible) {
                hasInactiveWarmupGame = true;
                continue;
            }

            // Resolve candidate's effective mode & latency to skip pure no-op games (e.g. Rhythm Opt-Out + Auto latency)
            const auto resolved = resolveProfileForGame(key, s.exeName, s.sessionPath, input.currentBridgeLatency);
            if (resolved.effectiveMode == GamePresetMode::Off &&
                resolved.requestedLatency == input.currentBridgeLatency &&
                (!engaged_ || activeGameKey_ != key)) {
                continue;
            }

            Candidate c{};
            c.session = &s;
            c.key = key;
            const GamePresetRule* rule = findRule(key);
            c.hasExplicitRule = (rule != nullptr && (rule->mode != GamePresetMode::Auto ||
                                                     rule->bridgeLatencyPref != GameBridgeLatencyPref::Auto));
            c.isIncumbent = (engaged_ && key == activeGameKey_);
            c.isNewlyLaunched = hasTicked_ && hasAnyNewPid(pidVec, prevSeenGamePids_);
            c.effectiveMode = resolved.effectiveMode;
            c.effectiveAcoustic = resolved.effectiveAcoustic;
            c.requestedLatency = resolved.requestedLatency;
            activeCandidates.push_back(std::move(c));
        }

        if (voiceOnPhysical) {
            lastVoiceOnPhysicalMs_ = nowMs;
        }
        const bool voiceCooldownActive =
            (!voiceOnPhysical && lastVoiceOnPhysicalMs_ >= 0 &&
             (nowMs - lastVoiceOnPhysicalMs_) < kExclusiveVoiceCooldownMs);

        // 2. Purge PID-tracked overrides for games that have completely exited (not engaged)
        //    OR restarted with completely disjoint PIDs!
        auto pruneOverrideMap = [&](std::unordered_map<std::wstring, std::vector<uint32_t>>& map) {
            for (auto it = map.begin(); it != map.end(); ) {
                auto liveIt = livePidsByExe.find(it->first);
                if (liveIt == livePidsByExe.end()) {
                    // Only drop once it is no longer the engaged game (preserves override across brief 4s splash handoff)
                    if (!engaged_ || activeGameKey_ != it->first) {
                        it = map.erase(it);
                    } else {
                        ++it;
                    }
                } else if (!pidsOverlap(it->second, liveIt->second)) {
                    // Game restarted with brand-new PIDs -> reset stale manual override!
                    it = map.erase(it);
                } else {
                    ++it;
                }
            }
        };
        pruneOverrideMap(overriddenScenePids_);
        pruneOverrideMap(overriddenLatencyPids_);
        pruneOverrideMap(overriddenEqPids_);

        // Save seen game PIDs for next tick's newly-launched detection
        prevSeenGamePids_ = std::move(currentAllGamePids);
        hasTicked_ = true;

        // 3. Master toggle OFF or Home Theater speaker mode -> cleanly disengage if currently engaged
        if (!input.autoPresetMasterEnabled || input.isHomeTheater) {
            if (engaged_) {
                fillDisengageDecision(dec, input);
                disengageInternal();
            } else {
                dec.effectiveBridgeLatency = input.currentBridgeLatency;
                dec.requestedBridgeLatency = input.currentBridgeLatency;
            }
            dec.needsBackgroundSessionPoll = false;
            return dec;
        }

        // 4. Rank active eligible game candidates deterministically (Red Team #3 M4)
        const Candidate* winner = nullptr;
        if (!activeCandidates.empty()) {
            auto better = [](const Candidate& a, const Candidate& b) noexcept {
                if (a.hasExplicitRule != b.hasExplicitRule) return a.hasExplicitRule > b.hasExplicitRule;
                if (a.isNewlyLaunched != b.isNewlyLaunched) return a.isNewlyLaunched > b.isNewlyLaunched;
                if (a.isIncumbent != b.isIncumbent) return a.isIncumbent > b.isIncumbent;
                return a.key < b.key;
            };
            winner = &(*std::min_element(activeCandidates.begin(), activeCandidates.end(), better));
        }

        // 5. State transitions: Engage / Switch / Hold (Dual-Condition Hysteresis) / Disengage
        GameOsdEvent pendingOsd = GameOsdEvent::None;
        bool justSuspendedWorkshop = false;

        if (winner) {
            silentSinceMs_ = -1;
            goneSinceMs_ = -1;
            const auto& winPids = livePidsByExe[winner->key];

            if (!engaged_) {
                engaged_ = true;
                activeGameKey_ = winner->key;
                activeGameExe_ = winner->session->exeName;
                activeGamePids_ = winPids;
                priorSceneSlot_ = input.currentSceneSlot;
                priorBridgeLatency_ = input.currentBridgeLatency;

                sceneOverriddenByUser_ = hasLiveOverride(overriddenScenePids_, activeGameKey_, winPids);
                latencyOverriddenByUser_ = hasLiveOverride(overriddenLatencyPids_, activeGameKey_, winPids);
                eqOverriddenByUser_ = hasLiveOverride(overriddenEqPids_, activeGameKey_, winPids);

                if (input.currentWorkshopEnabled && !sceneOverriddenByUser_ && winner->effectiveMode != GamePresetMode::Off) {
                    suspendedWorkshop_ = true;
                    justSuspendedWorkshop = true;
                } else {
                    suspendedWorkshop_ = false;
                }
                if (!sceneOverriddenByUser_ && winner->effectiveMode != GamePresetMode::Off) {
                    pendingOsd = GameOsdEvent::Engaged;
                }
            } else if (winner->key != activeGameKey_) {
                activeGameKey_ = winner->key;
                activeGameExe_ = winner->session->exeName;
                activeGamePids_ = winPids;
                sceneOverriddenByUser_ = hasLiveOverride(overriddenScenePids_, activeGameKey_, winPids);
                latencyOverriddenByUser_ = hasLiveOverride(overriddenLatencyPids_, activeGameKey_, winPids);
                eqOverriddenByUser_ = hasLiveOverride(overriddenEqPids_, activeGameKey_, winPids);
                if (!sceneOverriddenByUser_ && winner->effectiveMode != GamePresetMode::Off) {
                    pendingOsd = GameOsdEvent::SwitchedGame;
                }
            } else {
                // Incumbent remains active: refresh display name & merge live PIDs
                activeGameExe_ = winner->session->exeName;
                for (uint32_t p : winPids) {
                    if (std::find(activeGamePids_.begin(), activeGamePids_.end(), p) == activeGamePids_.end()) {
                        activeGamePids_.push_back(p);
                    }
                }
                if (sceneOverriddenByUser_) overriddenScenePids_[activeGameKey_] = activeGamePids_;
                if (latencyOverriddenByUser_) overriddenLatencyPids_[activeGameKey_] = activeGamePids_;
                if (eqOverriddenByUser_) overriddenEqPids_[activeGameKey_] = activeGamePids_;
            }
        } else if (engaged_) {
            // Check whether incumbent game session is still alive (silent cutscene / Alt-Tab) or completely exited
            const AudioSessionEntry* incumbentSilent = findSilentIncumbentSession(input);
            if (incumbentSilent) {
                goneSinceMs_ = -1;
                if (silentSinceMs_ < 0) silentSinceMs_ = nowMs;
                const int64_t holdMs = hasCompetingNonGameActive ? kAltTabYieldMs : kIdleCutsceneHoldMs;
                if ((nowMs - silentSinceMs_) >= holdMs) {
                    fillDisengageDecision(dec, input);
                    disengageInternal();
                    dec.needsBackgroundSessionPoll = hasInactiveWarmupGame || voiceCooldownActive;
                    return dec;
                }
            } else {
                if (goneSinceMs_ < 0) goneSinceMs_ = nowMs;
                if ((nowMs - goneSinceMs_) >= kProcessHandoffGraceMs) {
                    fillDisengageDecision(dec, input);
                    disengageInternal();
                    dec.needsBackgroundSessionPoll = hasInactiveWarmupGame || voiceCooldownActive;
                    return dec;
                }
            }
        }

        if (!engaged_) {
            dec.effectiveBridgeLatency = input.currentBridgeLatency;
            dec.requestedBridgeLatency = input.currentBridgeLatency;
            dec.needsBackgroundSessionPoll = hasInactiveWarmupGame || voiceCooldownActive;
            return dec;
        }

        // 6. Compute effective acoustic overlay & Voice-Exclusive-gated bridge latency for the engaged game
        std::wstring activePath;
        for (const auto& s : input.sessions) {
            if (game_preset_util::canonicalizeExeKey(s.exeName) == activeGameKey_) {
                activePath = s.sessionPath;
                break;
            }
        }
        const auto resolved = resolveProfileForGame(activeGameKey_, activeGameExe_, activePath, priorBridgeLatency_);

        dec.isEngaged = true;
        dec.activeGameExe = activeGameExe_;
        dec.activeGameKey = activeGameKey_;
        dec.sceneOverriddenByUser = sceneOverriddenByUser_;
        dec.latencyOverriddenByUser = latencyOverriddenByUser_;
        dec.eqOverriddenByUser = eqOverriddenByUser_;
        dec.effectiveMode = resolved.effectiveMode;
        dec.effectiveAcoustic = resolved.effectiveAcoustic;
        dec.acousticActive = (!sceneOverriddenByUser_ && resolved.effectiveMode != GamePresetMode::Off);
        dec.effectiveGameEqId = (!eqOverriddenByUser_ && dec.acousticActive)
                                    ? game_preset_util::classifyGameEqPresetId(activeGameExe_, activePath)
                                    : 0;
        dec.shouldSuspendWorkshop = justSuspendedWorkshop;

        // Bridge latency resolution + Voice-Exclusive Safety Gate
        BridgeLatencyProfile reqLat = latencyOverriddenByUser_ ? input.currentBridgeLatency : resolved.requestedLatency;
        BridgeLatencyProfile effLat = reqLat;
        ExclusiveDowngradeReason dgReason = ExclusiveDowngradeReason::None;

        if (!latencyOverriddenByUser_ && reqLat == BridgeLatencyProfile::ExclusiveLowLatency) {
            if (input.isHomeTheater) {
                effLat = BridgeLatencyProfile::LowLatency;
                dgReason = ExclusiveDowngradeReason::HomeTheaterBlocked;
            } else if (!input.globalModeRunning) {
                effLat = BridgeLatencyProfile::LowLatency;
                dgReason = ExclusiveDowngradeReason::PerAppModeBlocked;
            } else if (voiceOnPhysical) {
                effLat = BridgeLatencyProfile::LowLatency;
                dgReason = ExclusiveDowngradeReason::VoiceAppOnPhysical;
                dec.blockingVoiceExe = blockingVoiceExe;
            } else if (voiceCooldownActive) {
                effLat = BridgeLatencyProfile::LowLatency;
                dgReason = ExclusiveDowngradeReason::VoiceCooldownActive;
            } else if (otherAppOnPhysical) {
                effLat = BridgeLatencyProfile::LowLatency;
                dgReason = ExclusiveDowngradeReason::NonRoutedAppOnPhysical;
            }
        }

        dec.requestedBridgeLatency = reqLat;
        dec.effectiveBridgeLatency = effLat;
        dec.exclusiveDowngradeReason = dgReason;

        // 7. Compute idempotent edge-triggered diffs (prevents redundant bridge restarts & OSD spam!)
        if (!emittedInitialized_) {
            dec.acousticChanged = dec.acousticActive;
            dec.gameEqChanged = (dec.effectiveGameEqId != 0);
            dec.bridgeLatencyChanged = (!latencyOverriddenByUser_ && effLat != input.currentBridgeLatency);
            dec.osdEvent = (dgReason != ExclusiveDowngradeReason::None)
                               ? GameOsdEvent::ExclusiveDowngraded
                               : pendingOsd;
        } else {
            const bool planeFlipped = (input.isNativeSurround != lastEmittedNativeSurround_);
            const bool acousticDiff =
                (dec.acousticActive != lastEmittedAcousticActive_) ||
                (dec.acousticActive && (planeFlipped || !dec.effectiveAcoustic.equalsForPlane(lastEmittedAcoustic_, input.isNativeSurround)));
            dec.acousticChanged = acousticDiff;
            dec.gameEqChanged = (!eqOverriddenByUser_ && dec.effectiveGameEqId != lastEmittedGameEqId_);
            dec.bridgeLatencyChanged = (!latencyOverriddenByUser_ && effLat != lastEmittedBridgeLatency_);

            if (forceRuleUpdateOsd_) {
                dec.osdEvent = GameOsdEvent::UpdatedRule;
                forceRuleUpdateOsd_ = false;
            } else if (dgReason != ExclusiveDowngradeReason::None &&
                       lastEmittedDowngrade_ == ExclusiveDowngradeReason::None) {
                dec.osdEvent = GameOsdEvent::ExclusiveDowngraded;
            } else {
                // Note: Blue <-> Green plane flip keeps pendingOsd == None -> ZERO OSD spam!
                dec.osdEvent = pendingOsd;
            }
        }

        emittedInitialized_ = true;
        lastEmittedNativeSurround_ = input.isNativeSurround;
        lastEmittedAcousticActive_ = dec.acousticActive;
        lastEmittedAcoustic_ = dec.effectiveAcoustic;
        lastEmittedBridgeLatency_ = effLat;
        lastEmittedDowngrade_ = dgReason;
        lastEmittedGameEqId_ = dec.effectiveGameEqId;
        dec.needsBackgroundSessionPoll = true;
        return dec;
    }

private:
    struct ResolvedProfile {
        GamePresetMode effectiveMode = GamePresetMode::Immersive3A;
        GameAcousticProfile effectiveAcoustic{};
        BridgeLatencyProfile requestedLatency = BridgeLatencyProfile::LowLatency;
    };

    int64_t clampClock(int64_t nowMs) noexcept {
        if (nowMs < lastNowMs_) return lastNowMs_;
        lastNowMs_ = nowMs;
        return nowMs;
    }

    static bool sessionTouchesEndpointOrUnknown(const AudioSessionEntry& s, const std::wstring& targetEpId) {
        if (targetEpId.empty()) return true;
        if (!s.allEndpointIds.empty()) {
            for (const auto& ep : s.allEndpointIds) {
                if (ep.empty() || ep == targetEpId) return true;
            }
            return false;
        }
        return s.endpointId.empty() || s.endpointId == targetEpId;
    }

    static bool isPinnedOnlyToPhysical(const AudioSessionEntry& s,
                                       const std::wstring& physEpId,
                                       const std::wstring& virtEpId) {
        if (physEpId.empty()) return false;
        if (!s.allEndpointIds.empty()) {
            bool touchesPhys = false;
            bool touchesVirt = false;
            for (const auto& ep : s.allEndpointIds) {
                if (ep == physEpId) touchesPhys = true;
                if (!virtEpId.empty() && ep == virtEpId) touchesVirt = true;
            }
            return touchesPhys && !touchesVirt;
        }
        return (s.endpointId == physEpId) && (virtEpId.empty() || s.endpointId != virtEpId);
    }

    static bool isSessionActiveOnSpatialPath(const AudioSessionEntry& s, const GameResolverInput& input) {
        if (s.activeStreamOnVirtual) return true;
        if (!input.globalModeRunning) return false;
        return s.isActive && !isPinnedOnlyToPhysical(s, input.physicalEndpointId, input.virtualEndpointId);
    }

    bool isRecognizedGame(const AudioSessionEntry& s, const std::wstring& key) const {
        if (s.isVoiceExcluded || s.category == AppCategory::Voice ||
            s.category == AppCategory::Music || s.category == AppCategory::Movie ||
            s.isBrowser || ProcessSentinel::isNonGameHelperExe(s.exeName)) {
            return false;
        }
        if (s.category == AppCategory::Game || s.isKnownGame) return true;
        if (rules_.find(key) != rules_.end()) return true;
        return game_preset_util::classifyGameGenreHint(s.exeName, s.sessionPath) != GameGenreHint::Unknown;
    }

    const AudioSessionEntry* findSilentIncumbentSession(const GameResolverInput& input) const {
        for (const auto& s : input.sessions) {
            if (game_preset_util::canonicalizeExeKey(s.exeName) != activeGameKey_) continue;
            if (input.globalModeRunning) {
                if (!isPinnedOnlyToPhysical(s, input.physicalEndpointId, input.virtualEndpointId)) return &s;
            } else {
                if (s.isRoutedToVirtual || s.activeStreamOnVirtual ||
                    (!input.virtualEndpointId.empty() &&
                     std::find(s.allEndpointIds.begin(), s.allEndpointIds.end(), input.virtualEndpointId) != s.allEndpointIds.end()) ||
                    (!input.virtualEndpointId.empty() && s.endpointId == input.virtualEndpointId)) {
                    return &s;
                }
            }
        }
        return nullptr;
    }

    static bool pidsOverlap(const std::vector<uint32_t>& a, const std::vector<uint32_t>& b) noexcept {
        for (uint32_t x : a) {
            if (std::find(b.begin(), b.end(), x) != b.end()) return true;
        }
        return false;
    }

    static bool hasAnyNewPid(const std::vector<uint32_t>& livePids,
                             const std::vector<uint32_t>& prevPids) noexcept {
        if (livePids.empty()) return false;
        for (uint32_t p : livePids) {
            if (std::find(prevPids.begin(), prevPids.end(), p) == prevPids.end()) return true;
        }
        return false;
    }

    static bool hasLiveOverride(const std::unordered_map<std::wstring, std::vector<uint32_t>>& map,
                                const std::wstring& key,
                                const std::vector<uint32_t>& livePids) {
        auto it = map.find(key);
        if (it == map.end()) return false;
        return pidsOverlap(it->second, livePids);
    }

    ResolvedProfile resolveProfileForGame(const std::wstring& key,
                                          const std::wstring& displayExe,
                                          const std::wstring& sessionPath,
                                          BridgeLatencyProfile fallbackLatency) const {
        ResolvedProfile out{};
        const GamePresetRule* rule = findRule(key);
        const GameRememberedTweaks* tw = findRememberedTweaks(key);
        const GameGenreHint hint = game_preset_util::classifyGameGenreHint(displayExe, sessionPath);

        // 1. Resolve acoustic mode (explicit rule > remembered tweaks > genre heuristic > global default)
        GamePresetMode effMode = globalDefaultMode_;
        if (rule && rule->mode != GamePresetMode::Auto) {
            effMode = rule->mode;
        } else if (tw && tw->forMode != GamePresetMode::Auto) {
            effMode = tw->forMode;
        } else if (hint == GameGenreHint::RhythmOptOut) {
            effMode = GamePresetMode::Off;
        } else if (hint == GameGenreHint::CompetitiveFps) {
            effMode = GamePresetMode::CompetitiveFps;
        } else if (hint == GameGenreHint::Immersive3A) {
            effMode = GamePresetMode::Immersive3A;
        }
        out.effectiveMode = effMode;

        // 2. Build acoustic profile (custom > base preset + mode-matched remembered tweaks)
        if (effMode == GamePresetMode::Custom && rule && rule->hasCustomAcoustic) {
            out.effectiveAcoustic = rule->customAcoustic;
        } else if (effMode == GamePresetMode::CompetitiveFps) {
            out.effectiveAcoustic = GameAcousticProfile::competitiveFps();
            if (tw && tw->forMode == GamePresetMode::CompetitiveFps) {
                out.effectiveAcoustic = tw->acoustic;
            }
        } else if (effMode == GamePresetMode::Immersive3A) {
            out.effectiveAcoustic = GameAcousticProfile::immersive3A();
            if (tw && tw->forMode == GamePresetMode::Immersive3A) {
                out.effectiveAcoustic = tw->acoustic;
            }
        } else if (effMode == GamePresetMode::Custom) {
            out.effectiveAcoustic = GameAcousticProfile::immersive3A();
            if (tw && tw->forMode == GamePresetMode::Custom) {
                out.effectiveAcoustic = tw->acoustic;
            }
        }
        out.effectiveAcoustic.sanitize();

        // 3. Resolve bridge latency preference (NEVER auto-Exclusive unless explicitly opted in!)
        if (rule && rule->bridgeLatencyPref != GameBridgeLatencyPref::Auto) {
            switch (rule->bridgeLatencyPref) {
                case GameBridgeLatencyPref::Standard:            out.requestedLatency = BridgeLatencyProfile::Standard; break;
                case GameBridgeLatencyPref::LowLatency:          out.requestedLatency = BridgeLatencyProfile::LowLatency; break;
                case GameBridgeLatencyPref::ExclusiveLowLatency: out.requestedLatency = BridgeLatencyProfile::ExclusiveLowLatency; break;
                default:                                         out.requestedLatency = BridgeLatencyProfile::LowLatency; break;
            }
        } else if (effMode == GamePresetMode::Off) {
            out.requestedLatency = fallbackLatency;
        } else {
            out.requestedLatency = BridgeLatencyProfile::LowLatency;
        }
        return out;
    }

    void fillDisengageDecision(GameResolverDecision& dec, const GameResolverInput& input) const {
        dec.isEngaged = false;
        dec.acousticActive = false;
        dec.sceneOverriddenByUser = sceneOverriddenByUser_;
        dec.latencyOverriddenByUser = latencyOverriddenByUser_;
        dec.eqOverriddenByUser = eqOverriddenByUser_;
        dec.shouldRestorePriorScene = !sceneOverriddenByUser_ && lastEmittedAcousticActive_;
        dec.shouldRestorePriorBridgeLatency = !latencyOverriddenByUser_ && (lastEmittedBridgeLatency_ != priorBridgeLatency_);
        dec.shouldRestorePriorEq = !eqOverriddenByUser_ && (lastEmittedGameEqId_ != 0);
        dec.gameEqChanged = dec.shouldRestorePriorEq;
        dec.shouldRestoreWorkshop = suspendedWorkshop_ && !sceneOverriddenByUser_;
        dec.restoreSceneSlot = priorSceneSlot_;
        dec.restoreBridgeLatency = priorBridgeLatency_;
        dec.effectiveBridgeLatency = dec.shouldRestorePriorBridgeLatency ? priorBridgeLatency_ : input.currentBridgeLatency;
        dec.requestedBridgeLatency = dec.effectiveBridgeLatency;
        dec.bridgeLatencyChanged = dec.shouldRestorePriorBridgeLatency;
        dec.acousticChanged = dec.shouldRestorePriorScene;
        dec.osdEvent = (dec.shouldRestorePriorScene || dec.shouldRestorePriorBridgeLatency)
                           ? GameOsdEvent::Restored
                           : GameOsdEvent::None;
    }

    void disengageInternal() noexcept {
        engaged_ = false;
        activeGameKey_.clear();
        activeGameExe_.clear();
        activeGamePids_.clear();
        suspendedWorkshop_ = false;
        sceneOverriddenByUser_ = false;
        latencyOverriddenByUser_ = false;
        eqOverriddenByUser_ = false;
        silentSinceMs_ = -1;
        goneSinceMs_ = -1;
        forceRuleUpdateOsd_ = false;
        emittedInitialized_ = false;
        lastEmittedAcousticActive_ = false;
        lastEmittedDowngrade_ = ExclusiveDowngradeReason::None;
        lastEmittedGameEqId_ = 0;
    }

    GamePresetMode globalDefaultMode_ = GamePresetMode::Immersive3A;
    std::unordered_map<std::wstring, GamePresetRule> rules_;
    std::unordered_map<std::wstring, GameRememberedTweaks> tweaks_;

    bool engaged_ = false;
    std::wstring activeGameKey_;
    std::wstring activeGameExe_;
    std::vector<uint32_t> activeGamePids_;
    int priorSceneSlot_ = 0;
    BridgeLatencyProfile priorBridgeLatency_ = BridgeLatencyProfile::Standard;
    bool suspendedWorkshop_ = false;
    bool sceneOverriddenByUser_ = false;
    bool latencyOverriddenByUser_ = false;
    bool eqOverriddenByUser_ = false;
    int64_t silentSinceMs_ = -1;
    int64_t goneSinceMs_ = -1;
    int64_t lastVoiceOnPhysicalMs_ = -1;
    int64_t lastNowMs_ = 0;
    bool hasTicked_ = false;
    bool forceRuleUpdateOsd_ = false;

    std::vector<uint32_t> prevSeenGamePids_;
    std::unordered_map<std::wstring, std::vector<uint32_t>> overriddenScenePids_;
    std::unordered_map<std::wstring, std::vector<uint32_t>> overriddenLatencyPids_;
    std::unordered_map<std::wstring, std::vector<uint32_t>> overriddenEqPids_;

    bool emittedInitialized_ = false;
    bool lastEmittedNativeSurround_ = false;
    bool lastEmittedAcousticActive_ = false;
    GameAcousticProfile lastEmittedAcoustic_{};
    BridgeLatencyProfile lastEmittedBridgeLatency_ = BridgeLatencyProfile::Standard;
    ExclusiveDowngradeReason lastEmittedDowngrade_ = ExclusiveDowngradeReason::None;
    int lastEmittedGameEqId_ = 0;
};

}  // namespace spatial
