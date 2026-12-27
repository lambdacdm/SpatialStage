#pragma once

#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

#include "audio/bridge_low_latency.h"
#include "audio/game_preset_types.h"
#include "audio/process_sentinel.h"

namespace spatial {

struct GameRememberedTweaks {
    GamePresetMode forMode = GamePresetMode::Auto;
    GameAcousticProfile acoustic{};
};

struct GameResolverInput {
    // Non-owning pointer avoids per-tick deep copy of uiSnap_.sessions when set;
    // falls back to `sessions` vector when nullptr (preserves unit-test ergonomics).
    const std::vector<AudioSessionEntry>* sessionsPtr = nullptr;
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

// Built-in zero-OpenProcess heuristic genre classifier (exact exeName + safe folder tokens for generic UE shipping exes).
GameGenreHint classifyGameGenreHint(const std::wstring& exeName, const std::wstring& sessionPath = {});

// Per-game authoritative EQ preset matcher (returns EqPresetId ordinal without depending on dsp headers:
// 15=CS2, 16=Valorant, 17=PUBG, 18=3A Cinema, 19=Apex, 20=DeltaForce, 21=Tarkov, 22=Rainbow6, 23=Naraka, 24=MOBA, 0=None).
int classifyGameEqPresetId(const std::wstring& exeName, const std::wstring& sessionPath = {});

}  // namespace game_preset_util

// Deterministic, pure-logic Per-Game Auto-Preset & Low-Latency Bridge State Machine.
class GamePresetResolver {
public:
    static constexpr int64_t kProcessHandoffGraceMs    = 4000;  // Exited/splash -> shipping exe handoff
    static constexpr int64_t kAltTabYieldMs            = 20000; // Silent game + competing Spotify/Chrome on virtual
    static constexpr int64_t kIdleCutsceneHoldMs       = 60000; // Silent loading/cutscene with no competing audio
    static constexpr int64_t kExclusiveVoiceCooldownMs = 30000; // Anti-flap cooldown after Discord/WeChat leaves DAC

    void reset();

    void setGlobalDefaultMode(GamePresetMode mode) noexcept;
    GamePresetMode globalDefaultMode() const noexcept { return globalDefaultMode_; }

    void upsertRule(GamePresetRule rule);
    void removeRule(const std::wstring& exeName);
    const GamePresetRule* findRule(const std::wstring& exeName) const;
    const std::unordered_map<std::wstring, GamePresetRule>& rules() const noexcept { return rules_; }

    void recordGameTweaks(const std::wstring& exeName, GamePresetMode forMode, GameAcousticProfile acoustic);
    const GameRememberedTweaks* findRememberedTweaks(const std::wstring& exeName) const;

    void notifyUserManualSceneChange(int64_t nowMs);
    void notifyUserManualLatencyChange(int64_t nowMs);
    void notifyUserManualEqChange(int64_t nowMs);
    void notifyUserManualWorkshopChange(bool enabled, int64_t nowMs);
    void notifyRuleUpdated(const std::wstring& exeName, int64_t nowMs);

    bool isEngaged() const noexcept { return engaged_; }
    bool isSceneOverriddenByUser() const noexcept { return sceneOverriddenByUser_; }
    bool isLatencyOverriddenByUser() const noexcept { return latencyOverriddenByUser_; }
    bool isEqOverriddenByUser() const noexcept { return eqOverriddenByUser_; }

    GameResolverDecision tick(const GameResolverInput& input, int64_t nowMs);

private:
    struct ResolvedProfile {
        GamePresetMode effectiveMode = GamePresetMode::Immersive3A;
        GameAcousticProfile effectiveAcoustic{};
        BridgeLatencyProfile requestedLatency = BridgeLatencyProfile::LowLatency;
    };

    int64_t clampClock(int64_t nowMs) noexcept;
    static bool sessionTouchesEndpointOrUnknown(const AudioSessionEntry& s, const std::wstring& targetEpId);
    static bool isPinnedOnlyToPhysical(const AudioSessionEntry& s,
                                       const std::wstring& physEpId,
                                       const std::wstring& virtEpId);
    static bool isSessionActiveOnSpatialPath(const AudioSessionEntry& s, const GameResolverInput& input);
    bool isRecognizedGame(const AudioSessionEntry& s, const std::wstring& key) const;
    const AudioSessionEntry* findSilentIncumbentSession(const std::vector<AudioSessionEntry>& sessions,
                                                        const GameResolverInput& input) const;
    static bool pidsOverlap(const std::vector<uint32_t>& a, const std::vector<uint32_t>& b) noexcept;
    static bool hasAnyNewPid(const std::vector<uint32_t>& livePids,
                             const std::vector<uint32_t>& prevPids) noexcept;
    static bool hasLiveOverride(const std::unordered_map<std::wstring, std::vector<uint32_t>>& map,
                                const std::wstring& key,
                                const std::vector<uint32_t>& livePids);
    ResolvedProfile resolveProfileForGame(const std::wstring& key,
                                          const std::wstring& displayExe,
                                          const std::wstring& sessionPath,
                                          BridgeLatencyProfile fallbackLatency) const;
    void fillDisengageDecision(GameResolverDecision& dec, const GameResolverInput& input) const;
    void disengageInternal() noexcept;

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
