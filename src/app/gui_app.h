#pragma once

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <string>
#include <string_view>
#include <vector>

#include "app/autoeq_store.h"
#include "app/config_store.h"
#include "app/gui_ui_state.h"
#include "app/osd_window.h"
#include "app/scene_osd_coordinator.h"
#include "app/tray_and_hotkey.h"
#include "app/update_checker.h"
#include "audio/audio_control_worker.h"
#include "audio/game_preset_engine.h"
#include "audio/wasapi_bridge.h"
#include "dsp/spatial_engine.h"
#include "imgui.h"

namespace spatial {

inline constexpr UINT WM_SPATIAL_UI_WAKE = WM_APP + 12;

using UiAudioSnapshot = AudioControlSnapshot;

class SpatialStageApp {
public:
    SpatialStageApp();
    ~SpatialStageApp();

    // STRICTLY NON-BLOCKING (<5 ms on STA GUI thread)! Spawns MTA AudioControlWorker.
    bool initialize(HWND hwnd, HINSTANCE hInst, float dpiScale, const UiFonts& fonts, bool smokeTestMode = false);
    void onDpiChanged(float newDpiScale);

    // Call BEFORE DestroyWindow() so explorer.exe & MTA worker never post messages to a closing HWND!
    void detachShellUi();
    // Call AFTER DestroyWindow() to cleanly tear down audio bridge, restore Global Mode, and stop watchdog.
    void shutdown();
    // Synchronous bounded teardown for Windows WM_ENDSESSION: restores audio routes & saves config FIRST
    // with ZERO explorer.exe Shell_NotifyIconW RPC and ZERO blocking WinHTTP joins!
    void onSystemShutdown(bool isOsShutdown);
    bool hadDetachedShutdownWorker() const noexcept { return audioCtrl_.wasDetachedOnShutdown(); }

    void renderUi(float width, float height);
    void tickPeriodic(bool windowVisible = true);

    void toggleSpatialEnabled(bool showOsd = true);
    void abortHearingTest() noexcept;
    void selectScene(SceneSlot slot, bool isManual = true, bool showOsd = true);
    void onDevAbGlobalHotkey();
    void resetCurrentSceneToDefault();
    void requestGlobalSpatialMode(bool enable, bool showOsd = true);

    void onPowerSuspend();
    void onPowerResume();
    void onTrayCommand(UINT cmd);
    void showTrayMenu();

    bool closeToTray() const noexcept { return config_.closeToTray; }
    bool startMinimized() const noexcept { return config_.startMinimized; }
    bool wantsExit() const noexcept { return wantsExit_; }
    AppPage activePage() const noexcept { return activePage_; }
    void ackUiWake() noexcept { uiWakePosted_.store(false, std::memory_order_release); }
    UiFrameFingerprint computeUiFrameFingerprint() const noexcept;
    bool isHearingTestActive() const noexcept {
        return activePage_ == AppPage::Hearing &&
               (earUi_.wizardOpen || engine_.hearingTest().isActive());
    }
    bool hasActiveVisualMotion() const noexcept;
    bool needsSmoothRefresh() const noexcept { return hasActiveVisualMotion(); }
    void requestExit() noexcept { wantsExit_ = true; }
    void setActivePage(AppPage page) noexcept { activePage_ = page; }
    void setEqSubTab(int tab) noexcept { eqSubTab_ = std::clamp(tab, 0, static_cast<int>(EqSubTab::Count) - 1); }
    void smokeSelectHeadphoneByQuery(std::string_view query);
    void smokeRequestOpenHpPopup() noexcept { if (smokeTestMode_) hpUi_.smokeOpenPopupOnce = true; }
    void smokeRequestOpenPresetLib(int tab = -1) noexcept {
        if (smokeTestMode_) {
            proQ_.smokeOpenPresetLibOnce = true;
            if (tab >= 0 && tab <= 2) proQ_.presetLibTab = tab;
        }
    }
    void smokeApplyEqPreset(EqPresetId id) { if (smokeTestMode_) applySceneFlavorPreset(id, false, false); }
    void smokeSetEqMasterOff() { if (smokeTestMode_) setEqMasterOn(false); }
    void smokeSelectEqBand(int idx) noexcept {
        if (smokeTestMode_) {
            proQ_.selectedBand = (idx >= 0 && idx < config_.params.flavorPeqCount) ? idx : -1;
            ++proQ_.inspectorEpoch;
        }
    }
    void smokeSetEqAutoLoud(bool on, float manualDb = -2.5f) {
        if (!smokeTestMode_) return;
        config_.params.eqAutoLoudnessEnabled = on;
        config_.params.flavorUserPreampDb = on ? 0.0f : manualDb;
        activeSceneProfileMut().savedManualPreampDb = manualDb;
        eqCaches_.combinedPreampValid = false;
        ++flavorPreampEpoch_;
        engine_.publishParams(config_.params);
    }
    void smokeOpenSoundstageAdv() noexcept {
        if (smokeTestMode_) {
            activePage_ = AppPage::Soundstage;
            soundstageAdvOpen_ = true;
        }
    }
    void smokeEnableDevMode(bool openSidebar = true, bool openLab = false, bool enableProto = false) {
        if (!smokeTestMode_) return;
        config_.developerModeEnabled = openSidebar;
        devLabWindowOpen_ = openSidebar && openLab;
        config_.devActiveIsProto = enableProto;
        ConfigStore::syncActiveDevSlotToParams(config_);
        if (config_.params.devProtoEnabled) {
            engine_.prepareDevPrototype();
        }
        engine_.publishParams(config_.params);
    }
    void smokeSetRoomAndDist(VirtualRoom room, float distM) {
        if (!smokeTestMode_) return;
        config_.params.virtualRoom = room;
        config_.params.listeningDistanceM = clampListeningDistanceM(room, distM);
        seedLastDistForActiveScene();
        ++capsuleEpoch_;
        engine_.publishParams(config_.params);
    }
    void smokeForceGreenMode() noexcept;
    void smokeOpenEarWizard(int step) noexcept {
        if (!smokeTestMode_) return;
        activePage_ = AppPage::Hearing;
        config_.hearingProfile.hasMeasurement = true;
        config_.hearingProfile.rawThreshLDbfs = { -57.0f, -62.0f, -66.0f, -68.0f, -70.0f, -61.0f };
        config_.hearingProfile.rawThreshRDbfs = { -58.5f, -65.0f, -69.5f, -71.5f, -71.0f, -62.5f };
        if (step == 5) {
            earUi_.openWizardRequested = false;
            return;
        }
        earUi_.wizardStep = std::clamp(step, 0, 4);
        earUi_.wizardBandIdx = 4; // Clinical step 5/6 = 500 Hz showcase
        earUi_.wizardMuted = false;
        earUi_.wizardEarInterlude = false;
        earUi_.testRefOffsetDb = 0.0f;
        if (earUi_.wizardStep == 4) {
            earUi_.draftThreshL = { -58.0f, -63.0f, -66.0f, -69.5f, -71.0f, -61.5f };
            earUi_.draftThreshR = { -58.0f, -63.0f, -66.0f, -69.5f, -71.0f, -61.5f };
        }
        earUi_.openWizardRequested = true;
    }

private:
    static std::wstring toLowerW(std::wstring s);
    static bool containsW(const std::vector<std::wstring>& vec, const std::wstring& exe) noexcept;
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
    void pushDevLabParams(bool saveToDisk = false);
    void reprepareEngineForSampleRate(int targetSampleRate);
    void updateBlueGreenStateMachine();
    void updateGamePresetStateMachine();
    void applyGameAcousticOverlay(const GameAcousticProfile& prof, bool isNativeSurround) noexcept;
    void applyBridgeLatencyProfile(BridgeLatencyProfile profile, bool isManual, bool saveToDisk);
    void upsertGamePresetRuleUi(const GamePresetRule& rule);
    int64_t appMonotonicMs() const noexcept;
    SceneSlot classifyGreenSceneFromSessions(std::wstring* outPrimaryExe = nullptr) const;

    // Modular Shell Chrome & Views (gui_shell_chrome.cpp, gui_radar.cpp, gui_soundstage_pages.cpp,
    // gui_eq_*.cpp, gui_ear_page.cpp, gui_hearing_wizard.cpp, gui_workshop_*.cpp,
    // gui_apps_page.cpp, gui_settings_page.cpp)
    void navigateToPage(AppPage nextPage);
    void renderTopHeader();
    void renderOutputModeRibbon();
    void renderSlimBanners();
    void renderLeftPresetSidebar(float width, float height);
    DevProtoEligibility computeDevProtoUiEligibility() const noexcept;
    void toggleDeveloperMode(bool saveNow = false);
    void setDevProtoEnabled(bool enable, bool showOsd = false, bool forceOsd = false);
    void resetDevLabToDefaults();
    void syncDevAbHotkey();
    void renderDeveloperSidebarCard(float width, float availH, bool tightCard);
    void renderDeveloperLabWindow(float rootW, float rootH);
    void renderLiveSceneAppStrip(SceneSlot slot, bool isGreen, float width, float stripH);
    void renderPageSoundstage(float width, float height);
    void renderSoundstageOnboardingCard(ImDrawList* rdl, float colPadX, float colPadTop, float rw);
    struct SoundstageAdvSliderCtx {
        float px = 0.0f;
        float inW = 0.0f;
        float segBtnH = 30.0f;
        bool compact = false;
        SceneSlot curSlot = SceneSlot::Music;
        bool isGreen = false;
        bool enabled = true;
        bool isNative = false;
        bool isHt = false;
        bool isEaryMode = false;
        bool isDiscreteOnlyPinna = false;
        bool isWetBrirActive = false;
        VirtualRoom curVr = VirtualRoom::ListeningRoom;
        float distMinM = 0.5f;
        float distMaxM = 4.0f;
        float distDefM = 1.5f;
    };
    void renderSoundstageAdvancedSliders(const SoundstageAdvSliderCtx& ctx, bool& changed);
    void renderPageEqualizer(float width, float height);
    struct ProQPresetPopupCtx {
        ImVec2 colP0{};
        ImVec2 colP1{};
        ImVec2 winScrP0{};
        float topY = 0.0f;
        int curFrame = 0;
        EqPresetId curActiveId = EqPresetId::None;
        bool customSlotActive = false;
        bool hpBound = false;
        bool isHt = false;
    };
    void renderProQPresetLibraryPopup(const ProQPresetPopupCtx& ctx);
    void renderPageHearing(float width, float height);
    void renderPageAppsGlobal(float width, float height);
    void renderPageWorkshop(float width, float height);
    void renderPageSettings(float width, float height);
    void renderStatusFooter();
    void renderDevicePickerModal();

    bool drawSpatialRadar(float width, float height);
    bool drawWorkshopDome(float width, float height);
    void drawHpCalEqPlot(float width, float height);

    // Equalizer, Headphone Optimization & Ear Calibration helpers
    void initAutoEqUi();
    void tickAutoEqOnlineStatus();
    void setHpCalToast(const std::string& msg, ImU32 col);
    void selectHeadphoneCatalogItem(const AutoEqCatalogItem& item, bool autoEnable);
    void applySelectedHeadphoneCalibration(bool autoEnable, bool saveToDisk);
    void rebuildActiveEqFromBaseBands(bool autoEnable, bool saveToDisk, bool bumpEpoch);
    void seedStarterTenBandEq(bool resetPreamp, bool saveToDisk);
    bool applyCustomHpCalText(std::string_view text, const std::string& label, bool asHeadphonePreset = true);
    bool openHpCalFileDialog(bool asHeadphonePreset = true);
    bool isHeadphoneBound() const noexcept;
    bool isEqMasterOn() const noexcept;
    void setEqMasterOn(bool on);
    void clearHeadphoneSelection(bool saveToDisk = true);
    void getCachedHpCalPreampBreakdown(double sampleRate, float& outAutoLoudDb, float& outTotalPreDb) noexcept;
    void getCachedFlavorPreampBreakdown(double sampleRate, float& outAutoLoudDb, float& outTotalPreDb) noexcept;
    void getCachedCombinedEqPreampBreakdown(double sampleRate, bool includeFlavor, bool includeHp,
                                            float& outAutoLoudDb, float& outTotalPreDb) noexcept;
    const std::vector<AutoEqCatalogItem>& resolveRecentHeadphones();
    float calcSoundstageHeadphoneClusterWidth(float maxPillW, float btnH, bool& outVisible, std::string& outLabel,
                                              int& outState, bool& outHasDetail) const;
    void renderSoundstageHeadphoneQuickBar(float clusterStartX, float topY, float maxPillW, float btnH);
    void renderSceneEqPresetBlock(SceneSlot slot, bool isGreen, float width, bool compact, float peerHeadingSize);
    void renderPinnaQuickPill(float rightEdgeX, float topY, float maxPillW, const char* idSuffix,
                              bool compactRow = false, const char* customLabel = nullptr);
    void renderEqualizerProQSubPage(float width, float height, float padX, float contentW,
                                    float topY, bool narrowTopBar);
    void renderEqualizerHeadphoneSubPage(float width, float height, float padX, float contentW,
                                         float topY, bool narrowTopBar);
    void renderEarCalibrationSubPage(float width, float height, float padX, float contentW,
                                     float topY, bool narrowTopBar);
    void renderHearingTestWizardModal();
    void commitPendingFlavorPreampEdit();
    void commitPendingInspectorEdit();

    // v1.3 Orthogonal Stage-B Flavor EQ & Stage-C Ear/Pinna actions
    void applySceneFlavorPreset(EqPresetId id, bool fromUserClick, bool saveToDisk);
    void toggleOrApplySceneFlavorPreset(EqPresetId id);
    void saveCurrentFlavorToUserSlot(int slotIdx);
    void applyUserEqSlot(int slotIdx);
    void syncFlavorUiAfterSceneChange() noexcept;
    void syncHeadphoneUiAfterSceneChange();
    bool isPinna3OACapable(PinnaProfileId id) const noexcept {
        if (id == PinnaProfileId::ObrDefault) return true;
        if (id == PinnaProfileId::Kemar || id == PinnaProfileId::SadieII || id == PinnaProfileId::Sonicom) return true;
        if (id == PinnaProfileId::CustomWav) return earUi_.customSupports3OA;
        return false;
    }
    void applyPinnaSelection(PinnaProfileId id, bool rebuildSlot, bool saveToDisk);
    void rebuildActivePinnaSlot(bool publishParams, RoomProfile* overrideRoom = nullptr,
                                VirtualRoom* overrideVirtualRoom = nullptr,
                                float* overrideDistM = nullptr);
    void syncPinnaRoomIfNeeded(RoomProfile targetRoom,
                               VirtualRoom* overrideVirtualRoom = nullptr,
                               float* overrideDistM = nullptr,
                               bool isDragging = false);
    void seedLastDistForActiveScene() noexcept;
    void switchVirtualRoom(VirtualRoom nextRoom) noexcept;
    bool openPinnaWavFileDialog();
    void setEarToast(const std::string& msg, ImU32 col);
    void recomputePersonalHearingFromProfile(bool autoEnable, bool saveToDisk);

    // Spatial Workshop UI helpers (gui_workshop_page.cpp & gui_workshop_dome.cpp)
    void initWorkshopUi();
    void ensureWorkshopScriptCompiled();
    void refreshUserWorkshopPresets();
    void loadWorkshopPresetByIndex(int idx, bool autoEnable);
    bool applyWorkshopScriptText(std::string_view raw, bool autoEnable, bool saveAsDraft,
                                 bool preserveParamValues, bool persistSavedParams = true,
                                 const std::string& memoryKey = "");
    bool openWorkshopSsfxFileDialog();
    bool saveWorkshopSsfxFileDialog();
    void resetWorkshopOrbOffsets() noexcept;
    bool isWorkshopModifiedFromDefault() const noexcept;
    std::string activeWorkshopTitle() const;
    std::string activeWorkshopMemoryKey() const;
    void saveCurrentWorkshopMemory();

    HWND hwnd_ = nullptr;
    HINSTANCE hInst_ = nullptr;
    float dpiScale_ = 1.0f;
    UiFonts fonts_{};
    bool smokeTestMode_ = false;
    bool smokeForceGreen_ = false;
    AppPage activePage_ = AppPage::Soundstage;

    // Pure UI interaction state
    DomeDragAxis domeDragAxis_ = DomeDragAxis::None;
    DomeDragAxis domeHoverAxis_ = DomeDragAxis::None;
    float domeHoverSec_ = 0.0f;
    bool hoverReadoutWidth_ = false;
    bool hoverReadoutDist_ = false;
    bool hoverReadoutAmb_ = false;
    char widthInputBuf_[16] = "135";
    char distInputBuf_[16] = "1.5";
    char ambInputBuf_[16] = "100";
    // Per-(plane, SceneSlot, VirtualRoom) remembered listening distance so switching
    // ListeningRoom <-> CinemaHall <-> ConcertHall recalls each room's sweetspot (1.5 / 4.5 / 6.0 m)!
    static_assert(static_cast<size_t>(VirtualRoom::Count) == 3, "Update lastDistByRoom_ initializer for VirtualRoom::Count");
    float lastDistByRoom_[2][static_cast<size_t>(SceneSlot::Count)][static_cast<size_t>(VirtualRoom::Count)] = {
        { {1.5f, 4.5f, 6.0f}, {1.5f, 4.5f, 6.0f}, {1.5f, 4.5f, 6.0f}, {1.5f, 4.5f, 6.0f}, {1.5f, 4.5f, 6.0f} },
        { {1.5f, 4.5f, 6.0f}, {1.5f, 4.5f, 6.0f}, {1.5f, 4.5f, 6.0f}, {1.5f, 4.5f, 6.0f}, {1.5f, 4.5f, 6.0f} }
    };
    int capsuleEpoch_ = 0;
    char flavorPreampBuf_[16] = "0.0";
    int flavorPreampEpoch_ = 0;
    bool flavorPreampInputActive_ = false;
    bool flavorPreampUserEdited_ = false;
    int appsSubTab_ = 0;
    int eqSubTab_ = 0; // 0 = 曲线 (Stage-B Pro-Q), 1 = 耳机 (Stage-A AutoEq)
    bool soundstageAdvOpen_ = false;
    bool devLabWindowOpen_ = false;     // Strictly runtime-only (false on cold boot, never persisted to INI)
    bool devLabWindowFocused_ = false;  // Guards Pro-Q Delete/Backspace while floating Lab has focus
    ImVec2 devLabPosDp_{ 0.0f, 0.0f };  // Logical dp position of floating Lab (clamped on DPI/resize)
    bool devLabPosInited_ = false;
    EngineMode preferred71Engine_ = EngineMode::WideStage71OBR;

    // Domain UI states & caches (defined in gui_ui_state.h)
    ProQUiState proQ_{};
    EqPlotCaches eqCaches_{};
    EarUiState earUi_{};
    AutoEqStore autoEqStore_;
    AutoEqUiState hpUi_{};
    WorkshopUiState wsUi_{};
    LiveSceneStripCache stripCache_{};
    StatusFooterCache footerCache_{};

    // Blue (2.0) <-> Green (5.1/7.1) + deferred Native 7.1 OSD + cross-plane GamePreset coordinator
    SceneOsdCoordinator sceneOsd_{};
    bool uiIsGreenMode_ = false; // Mirror of sceneOsd_.isGreenMode() for sibling gui_*.cpp readers

    // GUI-thread owned config, cached snapshot & shell utilities
    AppConfig config_{};
    UiAudioSnapshot uiSnap_{};
    uint64_t lastReadSnapVersion_ = 0;
    uint64_t lastConfirmedPendingSrVer_ = 0;
    int lastConfirmedPendingSr_ = 0;
    std::atomic<bool> uiWakePosted_{false};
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

    // CRITICAL LIFO DESTRUCTION ORDER:
    //   audioCtrl_ joins MTA worker & stops transport BEFORE bridge_ and engine_ are destroyed!
    SpatialEngine engine_;
    WasapiBridge bridge_;
    AudioControlWorker audioCtrl_;

    std::chrono::steady_clock::time_point lastSessionPoll_{};
    std::chrono::steady_clock::time_point lastConfigSave_{};
    std::chrono::steady_clock::time_point appStartTime_{};
    std::chrono::steady_clock::time_point lastToastTick_{};
    std::chrono::steady_clock::time_point lastTelTick_{};
    bool configDirty_ = false;
    bool onboardingDownloadClicked_ = false;

    // Per-Game Auto-Preset & Low-Latency Bridge state machine
    struct GamePresetTickKey {
        uint64_t snapVersion = 0;
        bool isGreenMode = false;
        OutputTarget outputTarget = OutputTarget::Headphones;
        bool autoPresetEnabled = false;
        SceneSlot sceneSlot = SceneSlot::Music;
        BridgeLatencyProfile bridgeLatency = BridgeLatencyProfile::Standard;
        bool workshopEnabled = false;
        bool gameEqOverlayActive = false;
        bool operator==(const GamePresetTickKey&) const noexcept = default;
    };
    GamePresetResolver gamePresetResolver_;
    GameResolverDecision lastGameDecision_{};
    bool gamePresetTickedOnce_ = false;
    bool gamePresetDirty_ = true;
    GamePresetTickKey lastGameTickKey_{};
    int64_t lastGameTickMs_ = 0;
    bool gameOverlayEngaged_ = false;
    bool gameEqOverlayActive_ = false;
    bool suppressGameSceneOverride_ = false;
};

}  // namespace spatial
