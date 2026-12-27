#include "audio/game_preset_engine.h"

#include <algorithm>
#include <utility>

namespace spatial {

namespace {

std::wstring toLowerAsciiLocal(std::wstring s) {
    for (auto& c : s) {
        if (c >= L'A' && c <= L'Z') {
            c = static_cast<wchar_t>(c - L'A' + L'a');
        }
    }
    return s;
}

}  // namespace

namespace game_preset_util {

GameGenreHint classifyGameGenreHint(const std::wstring& exeName, const std::wstring& sessionPath) {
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
            const std::wstring lp = toLowerAsciiLocal(sessionPath);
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

int classifyGameEqPresetId(const std::wstring& exeName, const std::wstring& sessionPath) {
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
        const std::wstring lp = toLowerAsciiLocal(sessionPath);
        if (lp.find(L"\\valorant\\") != std::wstring::npos) return 16;
        if (lp.find(L"\\delta force\\") != std::wstring::npos || lp.find(L"\\deltaforce\\") != std::wstring::npos) return 20;
    }
    if (hint == GameGenreHint::Immersive3A) return 18; // GameAaaCinema
    return 0;
}

}  // namespace game_preset_util

void GamePresetResolver::reset() {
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

void GamePresetResolver::setGlobalDefaultMode(GamePresetMode mode) noexcept {
    if (mode == GamePresetMode::CompetitiveFps || mode == GamePresetMode::Immersive3A || mode == GamePresetMode::Off) {
        globalDefaultMode_ = mode;
    }
}

void GamePresetResolver::upsertRule(GamePresetRule rule) {
    rule.exeKey = game_preset_util::canonicalizeExeKey(rule.exeKey);
    if (rule.exeKey.empty()) return;
    rule.customAcoustic.sanitize();

    auto twIt = tweaks_.find(rule.exeKey);
    if (twIt != tweaks_.end() && rule.mode != GamePresetMode::Auto && twIt->second.forMode != rule.mode) {
        tweaks_.erase(twIt);
    }
    rules_[rule.exeKey] = std::move(rule);
}

void GamePresetResolver::removeRule(const std::wstring& exeName) {
    const std::wstring key = game_preset_util::canonicalizeExeKey(exeName);
    rules_.erase(key);
}

const GamePresetRule* GamePresetResolver::findRule(const std::wstring& exeName) const {
    const std::wstring key = game_preset_util::canonicalizeExeKey(exeName);
    auto it = rules_.find(key);
    return (it != rules_.end()) ? &it->second : nullptr;
}

void GamePresetResolver::recordGameTweaks(const std::wstring& exeName, GamePresetMode forMode, GameAcousticProfile acoustic) {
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

const GameRememberedTweaks* GamePresetResolver::findRememberedTweaks(const std::wstring& exeName) const {
    const std::wstring key = game_preset_util::canonicalizeExeKey(exeName);
    auto it = tweaks_.find(key);
    return (it != tweaks_.end()) ? &it->second : nullptr;
}

void GamePresetResolver::notifyUserManualSceneChange(int64_t nowMs) {
    clampClock(nowMs);
    if (!engaged_) return;
    sceneOverriddenByUser_ = true;
    suspendedWorkshop_ = false;
    if (!activeGameKey_.empty() && !activeGamePids_.empty()) {
        overriddenScenePids_[activeGameKey_] = activeGamePids_;
    }
}

void GamePresetResolver::notifyUserManualLatencyChange(int64_t nowMs) {
    clampClock(nowMs);
    if (!engaged_) return;
    latencyOverriddenByUser_ = true;
    if (!activeGameKey_.empty() && !activeGamePids_.empty()) {
        overriddenLatencyPids_[activeGameKey_] = activeGamePids_;
    }
}

void GamePresetResolver::notifyUserManualEqChange(int64_t nowMs) {
    clampClock(nowMs);
    if (!engaged_) return;
    eqOverriddenByUser_ = true;
    if (!activeGameKey_.empty() && !activeGamePids_.empty()) {
        overriddenEqPids_[activeGameKey_] = activeGamePids_;
    }
}

void GamePresetResolver::notifyUserManualWorkshopChange(bool enabled, int64_t nowMs) {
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

void GamePresetResolver::notifyRuleUpdated(const std::wstring& exeName, int64_t nowMs) {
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

GameResolverDecision GamePresetResolver::tick(const GameResolverInput& input, int64_t nowMs) {
    nowMs = clampClock(nowMs);
    const std::vector<AudioSessionEntry>& sessions = input.sessionsPtr ? *input.sessionsPtr : input.sessions;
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

    for (const auto& s : sessions) {
        const std::wstring key = game_preset_util::canonicalizeExeKey(s.exeName);
        if (key.empty()) continue;

        auto& pidVec = livePidsByExe[key];
        if (!s.allPids.empty()) {
            for (uint32_t p : s.allPids) {
                if (std::find(pidVec.begin(), pidVec.end(), p) == pidVec.end()) pidVec.push_back(p);
            }
        } else if (s.pid != 0) {
            if (std::find(pidVec.begin(), pidVec.end(), s.pid) == pidVec.end()) pidVec.push_back(s.pid);
        }

        if (s.isVoiceExcluded || s.category == AppCategory::Voice) {
            if (sessionTouchesEndpointOrUnknown(s, input.physicalEndpointId)) {
                if (!voiceOnPhysical) {
                    voiceOnPhysical = true;
                    blockingVoiceExe = s.exeName;
                }
            }
            continue;
        }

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

    // 2. Purge PID-tracked overrides for exited or restarted games
    auto pruneOverrideMap = [&](std::unordered_map<std::wstring, std::vector<uint32_t>>& map) {
        for (auto it = map.begin(); it != map.end(); ) {
            auto liveIt = livePidsByExe.find(it->first);
            if (liveIt == livePidsByExe.end()) {
                if (!engaged_ || activeGameKey_ != it->first) {
                    it = map.erase(it);
                } else {
                    ++it;
                }
            } else if (!pidsOverlap(it->second, liveIt->second)) {
                it = map.erase(it);
            } else {
                ++it;
            }
        }
    };
    pruneOverrideMap(overriddenScenePids_);
    pruneOverrideMap(overriddenLatencyPids_);
    pruneOverrideMap(overriddenEqPids_);

    prevSeenGamePids_ = std::move(currentAllGamePids);
    hasTicked_ = true;

    // 3. Master toggle OFF or Home Theater speaker mode -> cleanly disengage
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

    // 4. Deterministic tie-break ranking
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

    // 5. State transitions: Engage / Switch / Hold / Disengage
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
        const AudioSessionEntry* incumbentSilent = findSilentIncumbentSession(sessions, input);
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

    // 6. Compute effective acoustic overlay & Voice-Exclusive-gated bridge latency
    std::wstring activePath;
    for (const auto& s : sessions) {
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

    // 7. Idempotent edge-triggered diffs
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

int64_t GamePresetResolver::clampClock(int64_t nowMs) noexcept {
    if (nowMs < lastNowMs_) return lastNowMs_;
    lastNowMs_ = nowMs;
    return nowMs;
}

bool GamePresetResolver::sessionTouchesEndpointOrUnknown(const AudioSessionEntry& s, const std::wstring& targetEpId) {
    if (targetEpId.empty()) return true;
    if (!s.allEndpointIds.empty()) {
        for (const auto& ep : s.allEndpointIds) {
            if (ep.empty() || ep == targetEpId) return true;
        }
        return false;
    }
    return s.endpointId.empty() || s.endpointId == targetEpId;
}

bool GamePresetResolver::isPinnedOnlyToPhysical(const AudioSessionEntry& s,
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

bool GamePresetResolver::isSessionActiveOnSpatialPath(const AudioSessionEntry& s, const GameResolverInput& input) {
    if (s.activeStreamOnVirtual) return true;
    if (!input.globalModeRunning) return false;
    return s.isActive && !isPinnedOnlyToPhysical(s, input.physicalEndpointId, input.virtualEndpointId);
}

bool GamePresetResolver::isRecognizedGame(const AudioSessionEntry& s, const std::wstring& key) const {
    if (s.isVoiceExcluded || s.category == AppCategory::Voice ||
        s.category == AppCategory::Music || s.category == AppCategory::Movie ||
        s.isBrowser || ProcessSentinel::isNonGameHelperExe(s.exeName)) {
        return false;
    }
    if (s.category == AppCategory::Game || s.isKnownGame) return true;
    if (rules_.find(key) != rules_.end()) return true;
    return game_preset_util::classifyGameGenreHint(s.exeName, s.sessionPath) != GameGenreHint::Unknown;
}

const AudioSessionEntry* GamePresetResolver::findSilentIncumbentSession(
    const std::vector<AudioSessionEntry>& sessions,
    const GameResolverInput& input) const {
    for (const auto& s : sessions) {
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

bool GamePresetResolver::pidsOverlap(const std::vector<uint32_t>& a, const std::vector<uint32_t>& b) noexcept {
    for (uint32_t x : a) {
        if (std::find(b.begin(), b.end(), x) != b.end()) return true;
    }
    return false;
}

bool GamePresetResolver::hasAnyNewPid(const std::vector<uint32_t>& livePids,
                                      const std::vector<uint32_t>& prevPids) noexcept {
    if (livePids.empty()) return false;
    for (uint32_t p : livePids) {
        if (std::find(prevPids.begin(), prevPids.end(), p) == prevPids.end()) return true;
    }
    return false;
}

bool GamePresetResolver::hasLiveOverride(const std::unordered_map<std::wstring, std::vector<uint32_t>>& map,
                                         const std::wstring& key,
                                         const std::vector<uint32_t>& livePids) {
    auto it = map.find(key);
    if (it == map.end()) return false;
    return pidsOverlap(it->second, livePids);
}

GamePresetResolver::ResolvedProfile GamePresetResolver::resolveProfileForGame(
    const std::wstring& key,
    const std::wstring& displayExe,
    const std::wstring& sessionPath,
    BridgeLatencyProfile fallbackLatency) const {
    ResolvedProfile out{};
    const GamePresetRule* rule = findRule(key);
    const GameRememberedTweaks* tw = findRememberedTweaks(key);
    const GameGenreHint hint = game_preset_util::classifyGameGenreHint(displayExe, sessionPath);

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

void GamePresetResolver::fillDisengageDecision(GameResolverDecision& dec, const GameResolverInput& input) const {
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

void GamePresetResolver::disengageInternal() noexcept {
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

}  // namespace spatial
