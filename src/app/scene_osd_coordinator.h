#pragma once

#include <algorithm>
#include <cstdint>
#include <cwchar>
#include <string>

#include "app/config_store.h"

namespace spatial {

// Pure, headless-testable coordinator for:
//  1. Blue (2.0) <-> Green (native 5.1/7.1) parallel plane state & deferred session re-classification;
//  2. Deferred one-shot Native 5.1/7.1 OSD toast (waits for fresh post-entry session snapshot or
//     bounded 450 ms deadline so stale pre-launch sessions never cause premature "自定义" or
//     duplicate GamePreset toasts);
//  3. Per-plane GamePreset scene-tab restoration (saves Blue and Green prior scenes independently
//     so 7.1 -> 2.0 cutscene flips or 4s exit-grace plane switches NEVER clobber the user's Blue scene).
class SceneOsdCoordinator {
public:
    static constexpr int64_t kGreenReclassifyWindowMs = 2500;
    static constexpr int64_t kPendingGreenOsdDeadlineMs = 450;
    static constexpr int64_t kLongAbsenceClearSec = 60;
    static constexpr int64_t kAnonDedupSec = 30;

    struct EnterGreenResult {
        bool shouldSwitchScene = false;
        SceneSlot newGreenScene = SceneSlot::Custom;
        bool shouldRequestSessionRefresh = false;
    };

    struct ReclassifyResult {
        bool shouldSwitchScene = false;
        SceneSlot newGreenScene = SceneSlot::Custom;
    };

    struct NativeOsdPollResult {
        bool shouldShowToast = false;
    };

    bool isGreenMode() const noexcept { return isGreenMode_; }
    bool hasPendingNativeGreenOsd() const noexcept { return pendingNativeGreenOsd_; }
    const std::wstring& lastGreenPrimaryExe() const noexcept { return lastGreenPrimaryExe_; }

    void setGreenModeDirect(bool green) noexcept { isGreenMode_ = green; }

    EnterGreenResult onEnterGreen(int64_t nowMs,
                                  uint64_t currentSnapVersion,
                                  bool audioInitialized,
                                  bool smokeTestMode,
                                  bool osdEnabled,
                                  bool spatialEnabled,
                                  SceneSlot detectedSlot,
                                  const std::wstring& detectedExe) {
        EnterGreenResult res{};
        isGreenMode_ = true;

        const bool sameAppResumed = !detectedExe.empty() && !lastGreenPrimaryExe_.empty() &&
                                    (_wcsicmp(detectedExe.c_str(), lastGreenPrimaryExe_.c_str()) == 0);
        if (!sameAppResumed) {
            greenManualOverride_ = false;
            res.shouldSwitchScene = true;
            res.newGreenScene = detectedSlot;
            if (!detectedExe.empty()) lastGreenPrimaryExe_ = detectedExe;
        }

        // Arm deferred native 5.1/7.1 OSD toast; dedup is evaluated once the fresh post-entry
        // session snapshot lands (or after 450 ms deadline for anonymous 5.1 streams).
        if (!smokeTestMode && osdEnabled && spatialEnabled) {
            if (hasExitedGreen_ && ((nowMs - greenExitedAtMs_) >= kLongAbsenceClearSec * 1000)) {
                lastGreenOsdExe_.clear();
            }
            pendingNativeGreenOsd_ = true;
            pendingGreenOsdDeadlineMs_ = nowMs + kPendingGreenOsdDeadlineMs;
        } else {
            pendingNativeGreenOsd_ = false;
        }
        hasExitedGreen_ = false;

        greenSnapVersionAtEnter_ = currentSnapVersion;
        greenReclassifyUntilMs_ = nowMs + kGreenReclassifyWindowMs;
        res.shouldRequestSessionRefresh = audioInitialized;
        return res;
    }

    void onExitGreen(int64_t nowMs, const std::wstring& exitingExe) {
        if (!exitingExe.empty()) lastGreenPrimaryExe_ = exitingExe;
        isGreenMode_ = false;
        pendingNativeGreenOsd_ = false;
        greenExitedAtMs_ = nowMs;
        hasExitedGreen_ = true;
    }

    ReclassifyResult onGreenTick(int64_t nowMs,
                                 uint64_t currentSnapVersion,
                                 SceneSlot currentGreenScene,
                                 SceneSlot detectedSlot,
                                 const std::wstring& detectedExe) {
        ReclassifyResult res{};
        if (!isGreenMode_ || greenManualOverride_) return res;
        if (nowMs >= greenReclassifyUntilMs_ || currentSnapVersion == greenSnapVersionAtEnter_) return res;

        // Track last reclassified snap version without clobbering greenSnapVersionAtEnter_
        // until pendingNativeGreenOsd_ has had its chance to see snapVersion != greenSnapVersionAtEnter_!
        if (currentSnapVersion == lastReclassifiedSnapVersion_) return res;
        lastReclassifiedSnapVersion_ = currentSnapVersion;

        if (!detectedExe.empty()) {
            lastGreenPrimaryExe_ = detectedExe;
            if (detectedSlot != currentGreenScene) {
                res.shouldSwitchScene = true;
                res.newGreenScene = detectedSlot;
            }
            if (detectedSlot != SceneSlot::Custom) {
                greenReclassifyUntilMs_ = nowMs;
            }
        }
        return res;
    }

    void onManualSceneSelected() noexcept {
        if (isGreenMode_) {
            greenManualOverride_ = true;
        }
        pendingNativeGreenOsd_ = false;
    }

    void onGamePresetOsdShown(const std::wstring& activeGameExe, int64_t nowMs) {
        if (isGreenMode_) {
            pendingNativeGreenOsd_ = false;
            if (!activeGameExe.empty()) lastGreenOsdExe_ = activeGameExe;
            lastGreenOsdAtMs_ = nowMs;
            hasLastGreenOsd_ = true;
        }
    }

    // Must be called UNCONDITIONALLY each tick after updateGamePresetStateMachine() so memoization
    // early-returns cannot starve an anonymous 5.1 stream waiting on the 450 ms fallback deadline.
    NativeOsdPollResult pollPendingNativeGreenOsd(int64_t nowMs,
                                                  uint64_t currentSnapVersion,
                                                  bool audioInitialized,
                                                  bool osdEnabled,
                                                  bool spatialEnabled,
                                                  const std::wstring& freshPrimaryExe) {
        NativeOsdPollResult res{};
        if (!pendingNativeGreenOsd_) return res;
        if (!isGreenMode_ || !osdEnabled || !spatialEnabled) {
            pendingNativeGreenOsd_ = false;
            return res;
        }
        if (!audioInitialized) return res;

        const bool freshSnapArrived = (currentSnapVersion != greenSnapVersionAtEnter_);
        const bool ready = (freshSnapArrived && !freshPrimaryExe.empty()) ||
                           (nowMs >= pendingGreenOsdDeadlineMs_);
        if (!ready) return res;

        pendingNativeGreenOsd_ = false;

        const bool sameOsdApp = !freshPrimaryExe.empty() && !lastGreenOsdExe_.empty() &&
                                (_wcsicmp(freshPrimaryExe.c_str(), lastGreenOsdExe_.c_str()) == 0);
        const bool recentAnon = freshPrimaryExe.empty() && hasLastGreenOsd_ &&
                                ((nowMs - lastGreenOsdAtMs_) < kAnonDedupSec * 1000);
        if (!sameOsdApp && !recentAnon) {
            res.shouldShowToast = true;
            if (!freshPrimaryExe.empty()) lastGreenOsdExe_ = freshPrimaryExe;
            lastGreenOsdAtMs_ = nowMs;
            hasLastGreenOsd_ = true;
        }
        return res;
    }

    // Per-plane GamePreset scene restoration: record each plane's prior scene independently before
    // switching that plane to SceneSlot::Game so cross-plane transitions never clobber the other plane!
    void saveSceneBeforeGameSwitch(bool planeIsGreen, SceneSlot priorScene) noexcept {
        if (planeIsGreen) {
            if (!greenSceneSavedForGame_) {
                savedGreenSceneForGame_ = priorScene;
                greenSceneSavedForGame_ = true;
            }
        } else {
            if (!blueSceneSavedForGame_) {
                savedBlueSceneForGame_ = priorScene;
                blueSceneSavedForGame_ = true;
            }
        }
    }

    bool restoreSavedGameScenes(SceneSlot& activeBlueScene,
                                SceneSlot& activeGreenScene,
                                SceneSlot fallbackSlot) noexcept {
        bool anyRestored = false;
        if (blueSceneSavedForGame_) {
            activeBlueScene = savedBlueSceneForGame_;
            blueSceneSavedForGame_ = false;
            anyRestored = true;
        }
        if (greenSceneSavedForGame_) {
            activeGreenScene = savedGreenSceneForGame_;
            greenSceneSavedForGame_ = false;
            anyRestored = true;
        }
        if (!anyRestored) {
            if (isGreenMode_) activeGreenScene = fallbackSlot;
            else              activeBlueScene = fallbackSlot;
            anyRestored = true;
        }
        return anyRestored;
    }

    void clearSavedGameScenes() noexcept {
        blueSceneSavedForGame_ = false;
        greenSceneSavedForGame_ = false;
    }

private:
    bool isGreenMode_ = false;
    bool greenManualOverride_ = false;
    std::wstring lastGreenPrimaryExe_;
    uint64_t greenSnapVersionAtEnter_ = 0;
    uint64_t lastReclassifiedSnapVersion_ = 0;
    int64_t greenReclassifyUntilMs_ = 0;

    bool pendingNativeGreenOsd_ = false;
    int64_t pendingGreenOsdDeadlineMs_ = 0;
    std::wstring lastGreenOsdExe_;
    int64_t lastGreenOsdAtMs_ = 0;
    bool hasLastGreenOsd_ = false;
    int64_t greenExitedAtMs_ = 0;
    bool hasExitedGreen_ = false;

    bool blueSceneSavedForGame_ = false;
    SceneSlot savedBlueSceneForGame_ = SceneSlot::Music;
    bool greenSceneSavedForGame_ = false;
    SceneSlot savedGreenSceneForGame_ = SceneSlot::Game;
};

}  // namespace spatial
