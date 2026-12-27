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

#include "app/autoeq_store.h"
#include "app/config_store.h"
#include "app/gui_eq_internal.h"
#include "app/osd_window.h"
#include "app/tray_and_hotkey.h"
#include "app/update_checker.h"
#include "app/workshop_presets.h"
#include "audio/app_router.h"
#include "audio/audio_device.h"
#include "audio/game_preset_engine.h"
#include "audio/process_sentinel.h"
#include "audio/wasapi_bridge.h"
#include "dsp/spatial_engine.h"
#include "imgui.h"

namespace spatial {

enum class AppPage : int {
    Soundstage = 0, // 空间声场 (5 Peer Scenes: 音乐 / 电影 / 游戏 / 自定义 / 创意工坊)
    Equalizer = 1,  // 均衡器 (Unified Pro-Q Canvas + AutoEq Headphone Calibrator)
    AppsGlobal = 2, // 应用 (One-Click Global Mode + Per-App + Game 7.1)
    Advanced = 3,   // 高级调音 (DSP fine-tuning + Audio Doctor)
    Settings = 4,   // 设置 (General, Hotkeys, 3-step Beginner Guide, Version & Update)
    Count = 5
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
    bool routerPolicyDegraded = false;
    std::string routerPolicyReason;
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
    void selectScene(SceneSlot slot, bool isManual = true, bool showOsd = true);
    void resetCurrentSceneToDefault();
    void requestGlobalSpatialMode(bool enable, bool showOsd = true);

    void onDeviceEvent(const std::wstring& deviceId, int eventType);
    void onPowerSuspend();
    void onPowerResume();
    void onTrayCommand(UINT cmd);
    void showTrayMenu();

    bool closeToTray() const noexcept { return config_.closeToTray; }
    bool startMinimized() const noexcept { return config_.startMinimized; }
    bool wantsExit() const noexcept { return wantsExit_; }
    bool needsSmoothRefresh() const noexcept {
        return activePage_ == AppPage::Soundstage;
    }
    void requestExit() noexcept { wantsExit_ = true; }
    void setActivePage(AppPage page) noexcept { activePage_ = page; }
    void setEqSubTab(int tab) noexcept { eqSubTab_ = std::clamp(tab, 0, 1); }
    void smokeSelectHeadphoneByQuery(std::string_view query);
    void smokeRequestOpenHpPopup() noexcept { if (smokeTestMode_) hpUi_.smokeOpenPopupOnce = true; }

private:
    static std::wstring toLowerW(std::wstring s);
    static bool containsW(const std::vector<std::wstring>& vec, const std::wstring& exe);
    static void toggleInWList(std::vector<std::wstring>& vec, const std::wstring& exe, bool enable);
    static std::string appVersionString();

    float dp(float v) const noexcept { return std::round(v * dpiScale_); }
    SceneSlot activeSceneSlot() const noexcept {
        return uiIsGreenMode_ ? config_.activeGreenScene : config_.activeBlueScene;
    }
    SceneProfile& activeSceneProfileMut() noexcept {
        return uiIsGreenMode_ ? config_.greenScenes[static_cast<size_t>(config_.activeGreenScene)]
                              : config_.blueScenes[static_cast<size_t>(config_.activeBlueScene)];
    }
    const SceneProfile& activeSceneProfile() const noexcept {
        return uiIsGreenMode_ ? config_.greenScenes[static_cast<size_t>(config_.activeGreenScene)]
                              : config_.blueScenes[static_cast<size_t>(config_.activeBlueScene)];
    }

    void applyTheme();
    void applyActiveSceneToParams() noexcept;
    void syncActiveParamsToCurrentScene() noexcept;
    void pushParamsAndSave(bool saveToDisk = false);
    void updateBlueGreenStateMachine();
    void updateGamePresetStateMachine();
    void applyGameAcousticOverlay(const GameAcousticProfile& prof, bool isNativeSurround) noexcept;
    void applyBridgeLatencyProfile(BridgeLatencyProfile profile, bool isManual, bool saveToDisk);
    void upsertGamePresetRuleUi(const GamePresetRule& rule);
    int64_t appMonotonicMs() const noexcept;
    SceneSlot classifyGreenSceneFromSessions(std::wstring* outPrimaryExe = nullptr) const;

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

    // Modular Views (split across gui_app.cpp, gui_radar.cpp, gui_soundstage_pages.cpp, gui_tools_pages.cpp)
    void renderTopHeader();
    void renderOutputModeRibbon();
    void renderSlimBanners();
    void renderLeftPresetSidebar(float width, float height);
    void renderLiveSceneAppStrip(SceneSlot slot, bool isGreen, float width);
    void renderPageSoundstage(float width, float height);
    void renderPageEqualizer(float width, float height);
    void renderPageAppsGlobal(float width, float height);
    void renderPageWorkshop(float width, float height);
    void renderPageAdvanced(float width, float height);
    void renderPageSettings(float width, float height);
    void renderStatusFooter();
    void renderDevicePickerModal();

    bool drawSpatialRadar(float width, float height);
    bool drawWorkshopDome(float width, float height);
    void drawHpCalEqPlot(float width, float height);

    // Equalizer & Headphone Optimization helpers (split across gui_eq_state.cpp, gui_eq_proq.cpp, gui_eq_headphone.cpp)
    void initAutoEqUi();
    void tickAutoEqOnlineStatus();
    void setHpCalToast(const std::string& msg, ImU32 col);
    void selectHeadphoneCatalogItem(const AutoEqCatalogItem& item, bool autoEnable);
    void applySelectedHeadphoneCalibration(bool autoEnable, bool saveToDisk);
    void rebuildActiveEqFromBaseBands(bool autoEnable, bool saveToDisk, bool bumpEpoch);
    void seedStarterTenBandEq(bool resetPreamp, bool saveToDisk);
    bool applyCustomHpCalText(std::string_view text, const std::string& label, bool asHeadphonePreset = true);
    bool openHpCalFileDialog(bool asHeadphonePreset = true);
    void getCachedHpCalPreampBreakdown(double sampleRate, float& outAutoLoudDb, float& outTotalPreDb) noexcept;
    float calcSoundstageHeadphoneClusterWidth(float maxPillW, bool& outVisible, std::string& outLabel,
                                              int& outState, bool& outHasDetail) const;
    void renderSoundstageHeadphoneQuickBar(float clusterStartX, float topY, float maxPillW);
    void renderEqualizerProQSubPage(float width, float height, float padX, float contentW,
                                    float topY, bool narrowTopBar);
    void renderEqualizerHeadphoneSubPage(float width, float height, float padX, float contentW,
                                         float topY, bool narrowTopBar);
    void commitPendingPreampEdit();
    void commitPendingInspectorEdit();

    // Spatial Workshop UI helpers (implemented in gui_workshop_page.cpp)
    void initWorkshopUi();
    void refreshUserWorkshopPresets();
    void loadWorkshopPresetByIndex(int idx, bool autoEnable);
    void loadWorkshopDevPresetByIndex(int devIdx, bool autoEnable);
    bool applyWorkshopScriptText(std::string_view raw, bool autoEnable, bool saveAsDraft,
                                 bool preserveParamValues, bool persistSavedParams = true);
    bool openWorkshopSsfxFileDialog();
    bool saveWorkshopSsfxFileDialog();
    void resetWorkshopOrbOffsets() noexcept;
    bool isWorkshopModifiedFromDefault() const noexcept;
    std::string activeWorkshopTitle() const;

    enum class DomeDragAxis : int { None = 0, Width = 1, Ambience = 2 };

    HWND hwnd_ = nullptr;
    HINSTANCE hInst_ = nullptr;
    float dpiScale_ = 1.0f;
    UiFonts fonts_{};
    bool smokeTestMode_ = false;
    AppPage activePage_ = AppPage::Soundstage;

    // Pure UI interaction state (2.5D acoustic dome & remembered sub-choices)
    DomeDragAxis domeDragAxis_ = DomeDragAxis::None;
    DomeDragAxis domeHoverAxis_ = DomeDragAxis::None;
    float domeHoverSec_ = 0.0f;
    bool hoverReadoutWidth_ = false;
    bool hoverReadoutAmb_ = false;
    char widthInputBuf_[16] = "135";
    char ambInputBuf_[16] = "100";
    int capsuleEpoch_ = 0;
    char hpPreampBuf_[16] = "0.0";
    int preampEpoch_ = 0;
    bool preampInputActive_ = false;
    int appsSubTab_ = 0;
    int eqSubTab_ = 0; // 0 = 自定义均衡 (Pro-Q Canvas), 1 = 耳机优化 (AutoEq)
    EngineMode preferred71Engine_ = EngineMode::WideStage71OBR;

    // Unified Pro-Q Interactive Parametric Canvas & Scrollable Multi-Row Band Table state
    struct ProQUiState {
        struct BandEditBuf {
            char freq[24] = "1000";
            char gain[24] = "0.0";
            char q[24] = "1.41";
        };
        int selectedBand = 0;
        int hoveredRowBand = -1;
        int scrollToBand = -1;
        int dragCandidateBand = -1;
        int draggingBand = -1;
        bool dragMoved = false;
        bool dragUsedShift = false;
        ImVec2 dragStartMouse{};
        ImVec2 lastDragMouse{};
        double dragLogFreq = 0.0;
        float dragGainDb = 0.0f;
        float dragStartFreqHz = 1000.0f;
        bool dragLockedX = false;
        int contextBand = -1;

        BandEditBuf rowBufs[kMaxCustomPeqBands]{};
        int activeField = -1; // -1=none, 0=freq, 1=gain, 2=Q
        int activeBand = -1;
        int inspectorEpoch = 0;

        // Value-keyed UI curve caches (0 transcendental calls/frame when idle!)
        static constexpr int kProQCurvePts = 220;
        bool sumCacheValid = false;
        eq_ui::EqBankCurveKey sumCacheKey{};
        std::array<double, kProQCurvePts> sumCacheDb{};

        bool focusCacheValid = false;
        eq_ui::EqFocusCurveKey focusCacheKey{};
        std::array<double, kProQCurvePts> focusCacheDb{};
    } proQ_{};

    // Shared value-keyed Preamp Breakdown & Headphone Preview Plot caches
    struct EqPlotCaches {
        bool preampValid = false;
        eq_ui::EqPreampCacheKey preampKey{};
        float autoLoudDb = 0.0f;
        float totalPreDb = 0.0f;

        static constexpr int kHpPlotPts = 180;
        bool hpPlotValid = false;
        eq_ui::EqBankCurveKey hpPlotKey{};
        std::array<double, kHpPlotPts> hpPlotDb{};
    } eqCaches_{};

    // Headphone Optimization (AutoEq) UI state & offline/online store
    AutoEqStore autoEqStore_;
    struct AutoEqUiState {
        std::array<char, 128> popupQueryBuf{};
        std::array<char, 128> pageQueryBuf{};
        int formFilter = 0; // 0 = 全部, 1 = 头戴, 2 = 入耳
        bool popupSearchDirty = true;
        bool pageSearchDirty = true;
        bool resetPopupScroll = false;
        bool resetPageScroll = false;
        bool smokeOpenPopupOnce = false;
        int popupClosedFrame = -10;
        std::vector<AutoEqCatalogItem> popupResults;
        std::vector<AutoEqCatalogItem> pageResults;

        HeadphoneFormFactor activeFormFactor = HeadphoneFormFactor::OverEar;
        bool activeHasSameRigHd650 = false;

        // 16-entry LRU calibration fit cache (keyed with AutoEqStore::catalogEpoch & hasSameRigHd650)
        static constexpr int kCalLruCap = 16;
        std::array<eq_ui::AutoEqCalCacheEntry, kCalLruCap> calLru{};
        uint64_t calLruClock = 0;

        bool cloudSyncedOnce = false;
        uint64_t pendingCloudGen = 0;
        uint64_t lastHandledProfileGen = 0;
        AutoEqNetStatus lastNetStatus{};

        std::string toastText;
        ImU32 toastCol = 0;
        float toastTimerSec = 0.0f;
    } hpUi_{};

    // Spatial Workshop UI state (completely isolated from standard 4-scene controls)
    struct WorkshopUiState {
        std::vector<WorkshopPresetEntry> userPresets;
        std::string draftCode;
        bool hasDraft = false;

        std::string activeTitle = "颅内双箱巡航";
        std::string activeAuthor = "SpatialStage 官方";
        std::string activeCategory = "空间轨迹";
        std::string activeDesc = "两只虚拟监听音箱以 120° 黄金夹角绕头顺时针丝滑旋转，定位鲜明不晕不爆音。";
        std::string activeCleanCode;
        std::vector<WorkshopParamSpec> activeParams;

        std::array<char, 2048> promptBuf{};
        int promptEpoch = 0;
        std::array<char, 32768> codeBuf{};
        int codeEpoch = 0;
        bool codeDirty = false;
        bool lastCompileOk = true;
        int lastErrorLine = 0;
        std::string lastErrorMsg;

        std::string toastText;
        ImU32 toastCol = 0;
        float toastTimerSec = 0.0f;

        // Interactive 3D dome orb dragging & guidance state
        int hoveredOrb = -1;
        int draggingOrb = -1;
        bool dragElevMode = false;
        ImVec2 dragGrabOffset{};
        ImVec2 dragLastMouse{};
        float dragTargetAzDeg = 0.0f;
        float dragTargetElDeg = 0.0f;
        bool highlightPasteStep = false;
        int activeDevPresetIdx = -1; // -1 = normal preset, 0..29 = Developer Audition T01..T30

        // 3-frame comet motion trail history for 3D floating orbs
        static constexpr int kTrailLen = 4;
        std::array<std::array<WorkshopLiveObjectVis, kMaxWorkshopObjects>, kTrailLen> orbHistory{};
        int orbHistoryHead = 0;
        float orbTrailAccumSec = 0.0f;
        WorkshopTelemetrySnapshot liveTel{};
    } wsUi_{};

    // Blue (2.0) <-> Green (5.1/7.1) parallel state machine (runs in tickPeriodic even when minimized!)
    bool uiIsGreenMode_ = false;
    bool greenManualOverride_ = false;
    std::wstring lastGreenPrimaryExe_;
    uint64_t greenSnapVersionAtEnter_ = 0;
    std::chrono::steady_clock::time_point greenReclassifyUntil_{};

    // GUI-thread owned config, cached snapshot & async update checker
    AppConfig config_{};
    UiAudioSnapshot uiSnap_{};
    TelemetryDisplayState telDisp_{};
    OsdWindow osd_;
    TrayAndHotkey trayHotkey_;
    UpdateChecker updateChecker_;

    bool shellDetached_ = false;
    bool shutdownDone_ = false;
    bool hotkeyConflict_ = false;
    bool dismissRouterWarn_ = false;
    bool dismissSysFxWarn_ = false;
    bool dismissPolicyWarn_ = false;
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
    std::chrono::steady_clock::time_point appStartTime_{};
    bool configDirty_ = false;
    bool onboardingDownloadClicked_ = false;

    // Per-Game Auto-Preset & Low-Latency Bridge state machine (Step 4)
    GamePresetResolver gamePresetResolver_;
    GameResolverDecision lastGameDecision_{};
    bool gameOverlayEngaged_ = false;
    bool gameEngagedPlaneWasGreen_ = false;
    bool suppressGameSceneOverride_ = false;
};

}  // namespace spatial
