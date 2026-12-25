#pragma once

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <deque>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "app/config_store.h"
#include "app/osd_window.h"
#include "app/tray_and_hotkey.h"
#include "audio/app_router.h"
#include "audio/audio_device.h"
#include "audio/process_sentinel.h"
#include "audio/wasapi_bridge.h"
#include "dsp/spatial_engine.h"
#include "imgui.h"

namespace spatial {

enum class AppPage : int {
    Soundstage = 0, // 空间声场 (Hero APL Radar + Dolby Controls)
    Equalizer = 1,  // 均衡器 (Dolby 10-band thin vertical ◎ sliders + Curve)
    AppsGlobal = 2, // 应用与全局 (One-Click Global Mode + Per-App + Game 7.1)
    Advanced = 3    // 高级调音 & 音频链路诊断 (8 DSP controls + Audio Doctor)
};

// Continuous EMA + 2.5 Hz (400 ms) text latch + deadband -> ZERO telemetry ghosting!
struct TelemetryDisplayState {
    float latEma = 0.0f, cpuEma = 0.0f, ppmEma = 0.0f, outDbEma = -60.0f;
    float outPeakLEma = 0.0f, outPeakREma = 0.0f;
    float radarEma[kRadarSectors] = {};
    bool initialized = false;

    float dispLatMs = 0.0f, dispCpuPct = 0.0f, dispPpm = 0.0f, dispOutDb = -60.0f;
    float latchTimerSec = 0.0f;

    void update(float dt, float rawLatMs, float rawCpuPct, float rawPpm,
                float rawOutDb, const SpatialMeters& m) noexcept {
        dt = std::clamp(dt, 0.001f, 0.1f);
        rawOutDb = std::clamp(rawOutDb, -60.0f, 0.0f);
        auto alpha = [&](float tau) { return 1.0f - std::exp(-dt / tau); };

        if (!initialized) {
            latEma = dispLatMs = rawLatMs;
            cpuEma = dispCpuPct = rawCpuPct;
            ppmEma = dispPpm = rawPpm;
            outDbEma = dispOutDb = rawOutDb;
            initialized = true;
        } else {
            latEma += alpha(0.40f) * (rawLatMs - latEma);
            cpuEma += alpha(0.60f) * (rawCpuPct - cpuEma);
            ppmEma += alpha(0.80f) * (rawPpm - ppmEma);
            const float dbTau = (rawOutDb > outDbEma) ? 0.06f : 0.35f;
            outDbEma += alpha(dbTau) * (rawOutDb - outDbEma);
        }

        // Perceptual dB mapping (-54..0 dBFS -> [0, 1]) for Spatial-OFF stereo L/R bars
        auto peakToNorm = [](float pk) noexcept {
            if (pk <= 1e-5f) return 0.0f;
            const float db = 20.0f * std::log10(pk);
            return std::clamp((db + 54.0f) / 54.0f, 0.0f, 1.0f);
        };
        const float tgtL = peakToNorm(m.outPeakL.load(std::memory_order_relaxed));
        const float tgtR = peakToNorm(m.outPeakR.load(std::memory_order_relaxed));
        outPeakLEma += alpha(tgtL > outPeakLEma ? 0.035f : 0.22f) * (tgtL - outPeakLEma);
        outPeakREma += alpha(tgtR > outPeakREma ? 0.035f : 0.22f) * (tgtR - outPeakREma);

        for (int s = 0; s < kRadarSectors; ++s) {
            const float raw = m.radarSector[s].load(std::memory_order_relaxed);
            const float target = std::clamp(std::sqrt(raw * 7.5f), 0.0f, 1.0f);
            const float tau = (target > radarEma[s]) ? 0.045f : 0.24f;
            radarEma[s] += alpha(tau) * (target - radarEma[s]);
        }

        latchTimerSec += dt;
        if (latchTimerSec >= 0.40f) {
            latchTimerSec = 0.0f;
            if (std::abs(latEma - dispLatMs) >= 0.2f)  dispLatMs = latEma;
            if (std::abs(cpuEma - dispCpuPct) >= 0.2f) dispCpuPct = cpuEma;
            if (std::abs(ppmEma - dispPpm) >= 2.0f)    dispPpm = ppmEma;
            if (std::abs(outDbEma - dispOutDb) >= 1.0f || outDbEma <= -59.5f) dispOutDb = outDbEma;
        }
    }
};

struct UiFonts {
    ImFont* regular = nullptr;
    ImFont* bold = nullptr;
    ImFont* mono = nullptr;
};

// Thread-safe read-only UI snapshot published by the background MTA Control Worker Thread.
struct UiAudioSnapshot {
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
    std::string statusToastMsg;
};

class SpatialStageApp {
public:
    SpatialStageApp();
    ~SpatialStageApp();

    // STRICTLY NON-BLOCKING (<5 ms on STA GUI thread)! Spawns MTA Control Worker Thread.
    bool initialize(HWND hwnd, HINSTANCE hInst, float dpiScale, const UiFonts& fonts, bool smokeTestMode = false);
    void onDpiChanged(float newDpiScale);

    // Call BEFORE DestroyWindow() so explorer.exe never sends messages to a closing tray/HWND!
    void detachShellUi();
    // Call AFTER DestroyWindow() to cleanly tear down audio bridge, restore Global Mode, and stop watchdog.
    void shutdown();

    void renderUi(float width, float height);
    void tickPeriodic(bool windowVisible = true);

    void toggleSpatialEnabled(bool showOsd = true);
    void selectPreset(PresetId preset, bool showOsd = true);
    void requestGlobalSpatialMode(bool enable, bool showOsd = true);

    void onDeviceEvent(const std::wstring& deviceId, int eventType);
    void onPowerSuspend();
    void onPowerResume();
    void onTrayCommand(UINT cmd);
    void showTrayMenu();

    bool closeToTray() const noexcept { return config_.closeToTray; }
    bool startMinimized() const noexcept { return config_.startMinimized; }
    bool wantsExit() const noexcept { return wantsExit_; }
    void requestExit() noexcept { wantsExit_ = true; }
    void setActivePage(AppPage page) noexcept { activePage_ = page; }

private:
    float dp(float v) const noexcept { return std::round(v * dpiScale_); }
    void applyTheme();
    void pushParamsAndSave(bool saveToDisk = false);
    void markCustomSoundstageEdited();
    bool openPeqFileDialog();

    // Background MTA Control Worker Thread (ALL CoreAudio/WASAPI/WinRT COM lives strictly here!)
    void controlWorkerMain();
    void postControlTask(std::function<void()> task);
    void publishSnapshotFromWorker();
    void enqueueOsdFromWorker(const std::wstring& title, const std::wstring& subtitle, bool active);

    // Worker-thread-only audio operations (NEVER called on STA GUI thread!)
    void workerInitializeAudio();
    void workerRefreshEndpoints(bool restartBridgeIfChanged, bool probeAllVirtualSinks);
    void workerRefreshSessions();
    void workerAutoRouteMatchingSessions();
    void workerPinExcludedAppsForGlobalMode();
    void workerHandleNewSession(uint32_t pid, const std::wstring& exeName);
    bool workerSetGlobalSpatialMode(bool enable, bool showOsd);
    void workerShutdownAudio();

    // Dolby Access x APL Virtuoso Views (100% non-blocking, reads `uiSnap_` only!)
    void renderTopHeader();
    void renderOutputModeRibbon();
    void renderSlimBanners();
    void renderOnboardingCard();
    void renderLeftPresetSidebar(float width, float height);
    void renderPageSoundstage(float width, float height);
    void renderPageEqualizer(float width, float height);
    void renderPageAppsGlobal(float width, float height);
    void renderPageAdvanced(float width, float height);
    void renderStatusFooter();
    void renderSettingsPopup();
    void renderDevicePickerModal();

    bool drawSpatialRadar(float width, float height);
    void drawCombinedEqPlot(float width, float height);

    enum class DomeDragAxis : int { None = 0, Width = 1, Ambience = 2 };

    HWND hwnd_ = nullptr;
    HINSTANCE hInst_ = nullptr;
    float dpiScale_ = 1.0f;
    UiFonts fonts_{};
    bool smokeTestMode_ = false;
    AppPage activePage_ = AppPage::Soundstage;

    // Pure UI interaction state (2.5D acoustic dome & remembered sub-choices)
    DomeDragAxis domeDragAxis_ = DomeDragAxis::None;
    bool hoverReadoutWidth_ = false;
    bool hoverReadoutAmb_ = false;
    char widthInputBuf_[16] = "135";
    char ambInputBuf_[16] = "100";
    EngineMode preferred71Engine_ = EngineMode::WideStage71OBR;
    LevelerStrength preferredLevelerStrength_ = LevelerStrength::Light;

    // GUI-thread owned config & cached snapshot
    AppConfig config_{};
    UiAudioSnapshot uiSnap_{};
    TelemetryDisplayState telDisp_{};
    OsdWindow osd_;
    TrayAndHotkey trayHotkey_;

    bool shellDetached_ = false;
    bool shutdownDone_ = false;
    bool hotkeyConflict_ = false;
    bool dismissRouterWarn_ = false;
    bool dismissSysFxWarn_ = false;
    bool openSettingsModal_ = false;
    bool openDeviceModal_ = false;
    bool wantsExit_ = false;

    // Engine & Bridge (RT threads + MTA worker)
    SpatialEngine engine_;
    WasapiBridge bridge_;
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
    OutputTarget wOutputTarget_ = OutputTarget::Headphones;
    std::vector<std::wstring> wAutoRouteApps_;
    std::vector<std::wstring> wGameProfiles71_;
    bool wOsdEnabled_ = true;
    bool wStartInGlobalMode_ = false;
    bool wGlobalModeRunning_ = false;
    bool wPreferredPhysicalUnplugged_ = false;
    bool wAudioInitialized_ = false;
    bool wProbingDevices_ = false;
    std::wstring wGlobalOrigConsoleId_;
    std::wstring wGlobalOrigMultiId_;
    AudioDeviceManager::DefaultEndpointSnapshot wPreInstallSnap_{};
    std::string wStatusToastMsg_;
    std::chrono::steady_clock::time_point wSuppressSelfDefaultUntil_{};

    // Synchronization between STA GUI Thread <-> MTA Control Worker Thread
    std::mutex snapMu_;
    UiAudioSnapshot sharedSnap_{};
    std::atomic<uint64_t> snapVersion_{0};
    uint64_t lastReadSnapVersion_ = 0;

    // Synced preference write-back from worker to GUI config (e.g. auto-migrated working sink!)
    std::mutex prefSyncMu_;
    bool prefSyncDirty_ = false;
    std::wstring syncedVirtualId_;
    std::wstring syncedPhysicalId_;
    bool syncedGlobalMode_ = false;
    bool syncedForceHeadphones_ = false;

    // Deferred OSD queue (worker -> STA GUI thread)
    struct PendingOsd { std::wstring title; std::wstring sub; bool active; };
    std::mutex osdMu_;
    std::deque<PendingOsd> pendingOsds_;

    // Control Worker Task Queue
    std::mutex taskMu_;
    std::condition_variable taskCv_;
    std::deque<std::function<void()>> taskQueue_;
    std::atomic<bool> controlStop_{false};
    std::atomic<bool> devicesDirty_{false};
    std::atomic<bool> sessionsDirty_{false};
    std::atomic<bool> sessionPollQueued_{false};
    std::mutex pendingDevEventsMu_;
    std::vector<std::pair<std::wstring, int>> pendingDevEvents_;
    std::mutex pendingSessionsMu_;
    std::vector<std::pair<uint32_t, std::wstring>> pendingNewSessions_;
    std::thread controlThread_;

    std::chrono::steady_clock::time_point lastSessionPoll_{};
    std::chrono::steady_clock::time_point lastConfigSave_{};
    bool configDirty_ = false;
};

}  // namespace spatial
