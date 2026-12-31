#pragma once

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "audio/app_router.h"
#include "audio/audio_device.h"
#include "audio/audio_transport.h"
#include "audio/process_sentinel.h"
#include "dsp/spatial_types.h"

namespace spatial {

// Thread-safe read-only UI snapshot published by the background MTA Control Worker Thread.
struct AudioControlSnapshot {
    std::vector<AudioEndpointInfo> endpoints;
    AudioPreflightReport preflight{};
    std::vector<AudioSessionEntry> sessions;
    std::vector<KnownGameEntry> installedGames;
    std::wstring activeVirtualId;
    std::wstring activePhysicalId;
    bool globalModeRunning = false;
    bool preferredPhysicalUnplugged = false;
    bool audioInitialized = false;
    bool probingDevices = false;
    bool preInstallSnapValid = false;
    bool routerPolicyDegraded = false;
    int pendingEngineSampleRate = 0; // Non-zero when transport_ is stopped awaiting STA engine_.prepare(sr)
    int activeEngineSampleRate = 48000;
    std::string routerPolicyReason;
    std::string statusToastMsg;
};

struct WorkerPrefSync {
    std::wstring preferredVirtualId;
    std::wstring preferredPhysicalId;
    bool globalMode = false;
    bool forceHeadphones = false;
    int lastPhysicalSampleRate = 0; // Non-zero when sanitized physical DAC sample rate changed
};

struct PendingWorkerOsd {
    std::wstring title;
    std::wstring subtitle;
    bool active = false;
    bool greenAccent = false;
};

struct AudioControlInitConfig {
    std::wstring preferredVirtualId;
    std::wstring preferredPhysicalId;
    OutputTarget outputTarget = OutputTarget::Headphones;
    std::vector<std::wstring> autoRouteApps;
    std::vector<std::wstring> gameProfiles71;
    int initialEngineSampleRate = 48000;
    bool osdEnabled = true;
    bool startInGlobalMode = false;
    bool smokeTestMode = false;
};

// Dedicated MTA Audio Control Worker Thread (ZERO ImGui / Win32-GUI dependencies!).
// Owns ALL CoreAudio / WASAPI / WinRT PolicyConfig / Hotplug / SessionSentinel orchestration
// so the STA GUI thread never blocks on COM and future System-Level APO transports can plug
// into `IAudioTransport` cleanly without touching UI code.
class AudioControlWorker {
public:
    using WakeUiCallback = std::function<void()>;

    AudioControlWorker(IAudioTransport& transport, const SpatialMeters& meters);
    ~AudioControlWorker();

    AudioControlWorker(const AudioControlWorker&) = delete;
    AudioControlWorker& operator=(const AudioControlWorker&) = delete;

    // Launch MTA control worker thread and run workerInitializeAudio() first (strict FIFO).
    void start(const AudioControlInitConfig& initCfg, WakeUiCallback onWakeUi);

    // Synchronously detach UI wake callback BEFORE DestroyWindow(hwnd) so no PostMessageW can
    // race with or execute after HWND destruction during Global Mode teardown.
    void detachWakeCallback();

    // Stop worker thread, restore Global Mode default device, stop transport & watchdog (idempotent).
    void stop();

    // Bounded fast teardown for Windows WM_ENDSESSION: prioritizes instant OS default-device
    // & per-app route/registry restoration, falling back to zero-COM registry scrub on timeout.
    void stopForSystemShutdown(uint32_t maxWaitMs = 2500);
    bool wasDetachedOnShutdown() const noexcept { return detachedOnShutdown_.load(std::memory_order_acquire); }

    // ---- Lock-free / mutex-isolated UI reads ----
    bool pollSnapshot(uint64_t& inOutLastVersion, AudioControlSnapshot& outSnap);
    bool consumePreferenceSync(WorkerPrefSync& outSync);
    void drainPendingOsds(std::deque<PendingWorkerOsd>& out);

    // ---- Thread-safe transport control pass-throughs ----
    IAudioTransport& transport() noexcept { return transport_; }
    const IAudioTransport& transport() const noexcept { return transport_; }
    const BridgeTelemetry& telemetry() const noexcept { return transport_.telemetry(); }
    bool isBridgeRunning() const noexcept { return transport_.isRunning(); }
    BridgeLatencyProfile latencyProfile() const noexcept { return transport_.latencyProfile(); }
    void setLatencyProfile(BridgeLatencyProfile profile) { transport_.setLatencyProfile(profile); }
    void setExclusiveAllowed(bool allowed) { transport_.setExclusiveAllowed(allowed); }

    // ---- Typed asynchronous GUI -> MTA worker commands ----
    void requestGlobalSpatialMode(bool enable, bool showOsd);
    void setOutputTarget(OutputTarget target);
    void selectPreferredVirtualSink(std::wstring id);
    void selectPreferredPhysicalOutput(std::wstring id);
    void setOsdEnabled(bool enabled);
    void setAppRouted(std::vector<uint32_t> pids, std::wstring exeName, bool route,
                      std::vector<std::wstring> updatedAutoRouteApps);
    void routeAllEligibleApps(std::vector<AudioSessionEntry> apps,
                              std::vector<std::wstring> updatedAutoRouteApps);
    void unrouteAllApps();
    void setGameProfiles71(std::vector<std::wstring> updatedGameProfiles71);
    void capturePreInstallDefaults();
    void restorePreInstallDefaultsAndRefresh();
    void markActiveVirtualSinkSignalLive();
    void requestProbeAllVirtualSinks();
    void requestSessionRefresh(bool coalesced);
    void onPowerSuspend();
    void onPowerResume();
    // Called strictly by STA GUI thread AFTER engine_.prepare(sampleRate) + pinna reload finish.
    // Releases MTA transport_.start(...) at the confirmed sample rate (zero MTA/STA race!).
    void confirmEngineSampleRateReady(int sampleRate);

private:
    // Shared inbox outlives `AudioControlWorker` so late Audiosrv COM RPC callbacks after
    // UnregisterEndpointNotificationCallback / UnregisterSessionNotification can NEVER UAF!
    struct NotifyInbox {
        std::mutex mu;
        std::mutex* taskMu = nullptr;
        std::condition_variable* taskCv = nullptr;
        bool alive = false;
        std::atomic<bool> devicesDirty{false};
        std::atomic<bool> sessionsDirty{false};
        std::vector<std::pair<std::wstring, int>> pendingDevEvents;
        std::vector<std::pair<uint32_t, std::wstring>> pendingNewSessions;
    };

    void postControlTask(std::function<void()> task);
    void notifyUiWake();
    void publishSnapshotFromWorker();
    void enqueueOsdFromWorker(const std::wstring& title, const std::wstring& subtitle,
                              bool active, bool greenAccent = false);

    void controlWorkerMain();
    void workerInitializeAudio();
    void workerRefreshEndpoints(bool restartBridgeIfChanged, bool probeAllVirtualSinks);
    void workerRefreshSessions(bool suppressAllGame71AsManual = false);
    void workerRecordManualUnroute(const std::wstring& exeName, const std::vector<uint32_t>& hintPids);
    void workerClearManualUnroute(const std::wstring& exeName);
    bool workerIsManuallyUnroutedInstance(const std::wstring& exeName, const std::vector<uint32_t>& candidatePids);
    void workerPruneManualUnroutedExes();
    void workerAutoRouteMatchingSessions();
    void workerPinExcludedAppsForGlobalMode();
    void workerHandleNewSession(uint32_t pid, const std::wstring& exeHint);
    bool workerSetGlobalSpatialMode(bool enable, bool showOsd);
    bool workerRestoreGlobalDefaultFast();
    void workerShutdownAudio();

    IAudioTransport& transport_;
    const SpatialMeters& meters_;

    // Worker-owned OS audio subsystems (strictly touched on MTA control thread)
    AudioDeviceManager devMgr_;
    AppRouter router_;
    ProcessSentinel sentinel_;

    // Worker-thread-only audio state
    std::vector<AudioEndpointInfo> wEndpoints_;
    AudioPreflightReport wPreflight_{};
    std::vector<AudioSessionEntry> wSessions_;
    std::vector<KnownGameEntry> wInstalledGames_;
    std::wstring wPreferredVirtualId_;
    std::wstring wPreferredPhysicalId_;
    std::wstring wActiveVirtualId_;
    std::wstring wActivePhysicalId_;
    int wActiveVirtualCh_ = 0;   // Enumerated virtual sink channels when transport_.start() was called
    int wActivePhysicalCh_ = 0;  // Enumerated physical output channels when transport_.start() was called
    int wActivePhysicalSr_ = 0;  // Enumerated physical output sample rate when transport_.start() was called
    int wEngineSampleRate_ = 48000;       // Last STA-confirmed SpatialEngine sample rate
    int wPendingEngineSampleRate_ = 0;    // Non-zero while transport_ is stopped waiting for STA prepare(sr)
    bool wPropDebouncePending_ = false;
    std::chrono::steady_clock::time_point wPropDebounceUntil_{};
    OutputTarget wOutputTarget_ = OutputTarget::Headphones;
    std::vector<std::wstring> wAutoRouteApps_;
    std::vector<std::wstring> wGameProfiles71_;
    // Worker-only suppression map: lowercase exe -> live PIDs of instances manually unrouted by user
    // (prevents safety net / OnSessionCreated snap-back while auto-clearing cleanly once the game exits!)
    std::unordered_map<std::wstring, std::vector<uint32_t>> wManualUnroutedExes_;
    bool wOsdEnabled_ = true;
    bool wStartInGlobalMode_ = false;
    bool wSmokeTestMode_ = false;
    bool wGlobalModeRunning_ = false;
    bool wPreferredPhysicalUnplugged_ = false;
    bool wAudioInitialized_ = false;
    bool wProbingDevices_ = false;
    std::wstring wGlobalOrigConsoleId_;
    std::wstring wGlobalOrigMultiId_;
    AudioDeviceManager::DefaultEndpointSnapshot wPreInstallSnap_{};
    std::string wStatusToastMsg_;
    std::chrono::steady_clock::time_point wSuppressSelfDefaultUntil_{};

    // Synchronization between caller thread <-> MTA worker thread
    std::mutex snapMu_;
    AudioControlSnapshot sharedSnap_{};
    std::atomic<uint64_t> snapVersion_{0};

    std::mutex prefSyncMu_;
    bool prefSyncDirty_ = false;
    WorkerPrefSync pendingPrefSync_{};

    std::mutex osdMu_;
    std::deque<PendingWorkerOsd> pendingOsds_;

    std::mutex wakeMu_; // Leaf mutex: NEVER acquired while holding snapMu_ / osdMu_ / taskMu_!
    WakeUiCallback onWakeUi_;

    std::mutex taskMu_;
    std::condition_variable taskCv_;
    std::deque<std::function<void()>> taskQueue_;
    // Default `true` until start() launches thread -> prevents queued leaks / wedged flags in smoke mode!
    std::atomic<bool> controlStop_{true};
    std::atomic<bool> sessionPollQueued_{false};
    std::atomic<bool> fastOsShutdown_{false};
    std::atomic<bool> osRoutesRestored_{false};
    std::atomic<bool> detachedOnShutdown_{false};
    void* osRestoredEvent_ = nullptr; // Manual-reset Win32 event signaled once OS audio routes are restored

    std::shared_ptr<NotifyInbox> inbox_;

    // MUST be declared LAST so destructor joins controlThread_ before tearing down any member!
    std::thread controlThread_;
};

}  // namespace spatial
