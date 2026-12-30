#pragma once

#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

namespace spatial {

struct RoutedProcessInfo {
    uint32_t pid = 0;
    uint64_t creationTime = 0;
    std::wstring exeName;
    std::wstring appIdentity;      // Exact UWP AUMID or NT native path (\Device\HarddiskVolumeX\...)
    std::wstring targetSinkId;
    bool persistedGameProfile = false;
};

// Per-App Windows 10/11 Audio Router built on IAudioPolicyConfigFactory
// (verified on Win11 Build 26100 in Phase 0), backed by:
//  1. Out-of-process spatial_watchdog.exe (0% CPU, hidden top-level HWND for WM_ENDSESSION,
//     restores registry + COM routes on crash/kill/shutdown).
//  2. Atomic write-through WAL (%LOCALAPPDATA%\SpatialStage\active_routes.json).
//  3. Cold Power-Loss Registry + live-PID Recovery (deletes ONLY HKCU DefaultEndpoint values
//     pointing to our virtual sink GUIDs, never touching user's own Windows Volume Mixer routes).
class AppRouter {
public:
    AppRouter() = default;
    ~AppRouter();

    AppRouter(const AppRouter&) = delete;
    AppRouter& operator=(const AppRouter&) = delete;

    // Initialize COM policy factory (SEH self-probe FIRST), recover any orphaned routes
    // from a hard power loss/crash, and launch out-of-process spatial_watchdog.exe.
    bool initialize(const std::vector<std::wstring>& knownVirtualSinkIds);

    // Union-merge newly installed/enabled virtual sinks into knownVirtualSinkIds_ (never drops prior sinks!).
    void mergeKnownVirtualSinks(const std::vector<std::wstring>& virtualSinkIds);

    // Pure Win32 Registry scrub (ZERO COM / ZERO audiosrv RPC, < 1 ms) for all tracked exes & sinks.
    // Safe to call at the very start of Windows shutdown or as a timeout fallback on any thread!
    int scrubAllTrackedRegistryRoutesOnly();

    // Cleanly restore all active routes, optionally mark watchdog clean & remove WAL, and release SHM.
    void shutdown(bool markWatchdogClean = true);

    bool isPolicyFactoryReady() const noexcept { return factoryReady_.load(std::memory_order_acquire); }
    bool isPolicyDegraded() const noexcept { return policyDegraded_.load(std::memory_order_acquire); }
    std::string policyDegradedReason() const;

    // Route a running PID (sets BOTH eConsole and eMultimedia -> handles Spotify/games cleanly).
    // Strictly idempotent: if BOTH eConsole and eMultimedia already point to `sinkEndpointId`,
    // skips redundant SetPersistedDefaultAudioEndpoint calls (prevents Unity/FMOD infinite
    // OnAudioDeviceChange feedback loops!) while still adopting the PID into SHM/WAL tracking.
    bool routeProcess(uint32_t pid, const std::wstring& exeName,
                      const std::wstring& sinkEndpointId, bool persistAcrossExit = false,
                      bool* outWasAlreadyRouted = nullptr);

    // Restore a single PID back to Windows system default (nullptr).
    bool unrouteProcess(uint32_t pid);

    // Route/unroute ALL PIDs belonging to `pids` (multi-process apps like Spotify / Chrome / Steam).
    // Passing `exeName` also clears respawned child PIDs and scrubs dead-PID virtual-sink registry entries!
    bool routeProcessGroup(const std::vector<uint32_t>& pids, const std::wstring& exeName,
                           const std::wstring& sinkEndpointId, bool persistAcrossExit = false);
    bool unrouteProcessGroup(const std::vector<uint32_t>& pids, const std::wstring& exeName = L"");

    // Update Watchdog SHM + atomic write-through disk WAL for Global Default-Device Takeover crash protection!
    void setGlobalModeWatchdogState(bool active,
                                    const std::wstring& origConsoleId,
                                    const std::wstring& origMultimediaId);

    // Cold power-loss recovery for Global Mode WAL (restores physical default if PC crashed).
    static bool recoverGlobalModeWalIfPresent();

    // Restore all tracked routed PIDs & scrub registry (registry FIRST, then COM live-PID restore!).
    void unrouteAll(bool includePersistent = false);

    // Re-point all currently routed PIDs when user switches virtual sink.
    void rerouteAllTo(const std::wstring& newSinkEndpointId);

    // Stack-only RAII batch scope: acquires IAudioPolicyConfigFactory ONCE for an entire session sweep
    // and releases it on the exact same thread before returning (zero post-RoUninitialize / apartment risk!).
    class PolicyScope {
    public:
        explicit PolicyScope(const AppRouter& router);
        ~PolicyScope();
        PolicyScope(const PolicyScope&) = delete;
        PolicyScope& operator=(const PolicyScope&) = delete;

        bool isProcessRoutedTo(uint32_t pid, const std::wstring& sinkEndpointId) const;
    private:
        const AppRouter& router_;
        void* factory_ = nullptr;
    };

    // Verify if a PID is currently routed to a given sink via GetPersistedDefaultAudioEndpoint (checks eConsole + eMultimedia).
    bool isProcessRoutedTo(uint32_t pid, const std::wstring& sinkEndpointId) const;

    // Snapshot of currently routed processes for UI display.
    std::vector<RoutedProcessInfo> listRoutedProcesses() const;

    // Helper: format IMMDevice ID into Windows SWD MMDEVAPI interface string.
    static std::wstring formatSwdRenderId(const std::wstring& mmDeviceId);

    // Helper: extract bare GUID/device token from IMMDevice ID for registry matching.
    static std::wstring extractEndpointGuid(const std::wstring& mmDeviceId);

    // Cold Power-Loss Recovery: scan HKCU\Software\Microsoft\Multimedia\Audio\DefaultEndpoint
    // and delete ONLY values referencing one of `knownVirtualSinkIds` (NEVER deletes (Default)!).
    static int recoverOrphanedRegistryRoutes(const std::vector<std::wstring>& knownVirtualSinkIds,
                                             std::vector<std::wstring>* outMatchedExes = nullptr,
                                             const wchar_t* regBasePathOverride = nullptr);

    // Surgical per-exe registry scrub: removes ONLY values matching `virtualSinkIds` for `exeName` / `appIdentity`
    // (fixes dead/respawned PID leftovers without ever touching other apps or physical routes!).
    static int scrubRegistryRoutesForExe(const std::wstring& exeName,
                                         const std::vector<std::wstring>& virtualSinkIds,
                                         const std::wstring& appIdentity = L"",
                                         const wchar_t* regBasePathOverride = nullptr);

    // Enumerate all currently live PIDs whose process image filename matches `exeName`.
    static std::vector<uint32_t> findLivePidsByExeName(const std::wstring& exeName);

    // Static low-level COM helpers.
    static bool setPersistedEndpointRaw(uint32_t pid, const std::wstring* swdRenderIdOrNull);
    static bool getPersistedEndpointRaw(uint32_t pid, std::wstring& outSwdId);

    // Pure read-only COM + SEH self-probe (zero WAL / watchdog / registry side effects).
    static bool probePolicyInterface(int32_t* outHr = nullptr,
                                     bool* outFaulted = nullptr,
                                     uint32_t* outExceptionCode = nullptr,
                                     std::string* outReason = nullptr);

private:
    struct ExeRouteRecord {
        std::wstring exeName;
        std::wstring appIdentity;
        std::wstring sinkEndpointId;
    };

    void syncWatchdogShmLocked();
    void writeWalLocked();
    void launchWatchdog();
    void stopWatchdog(bool cleanExit);
    void pruneDeadRoutesLocked();
    bool isKnownVirtualSinkLocked(const std::wstring& sinkId) const;
    static uint64_t queryProcessCreationTime(uint32_t pid);
    static std::wstring queryProcessAppIdentity(uint32_t pid);
    static std::wstring getWalPath();

    mutable std::mutex mu_;
    std::atomic<bool> factoryReady_{false};
    std::atomic<bool> initialized_{false};
    std::atomic<bool> policyDegraded_{false};
    std::string policyDegradedReason_;
    std::vector<std::wstring> knownVirtualSinkIds_;
    std::vector<RoutedProcessInfo> routed_;
    std::vector<ExeRouteRecord> routedExeHistory_;

    void* shmHandle_ = nullptr;
    void* shmPtr_ = nullptr;
    void* watchdogProcess_ = nullptr;
    std::wstring shmName_;
};

}  // namespace spatial
