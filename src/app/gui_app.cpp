#include "app/gui_app.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cwchar>
#include <cwctype>
#include <deque>
#include <filesystem>

#include "app/ui_typography.h"
#include "app/ui_widgets.h"
#include "imgui.h"

namespace spatial {

using namespace ui;

std::wstring SpatialStageApp::toLowerW(std::wstring s) {
    for (auto& c : s) c = static_cast<wchar_t>(std::towlower(c));
    return s;
}

bool SpatialStageApp::containsW(const std::vector<std::wstring>& vec, const std::wstring& exe) noexcept {
    for (const auto& v : vec) {
        if (_wcsicmp(v.c_str(), exe.c_str()) == 0) return true;
    }
    return false;
}

void SpatialStageApp::toggleInWList(std::vector<std::wstring>& vec, const std::wstring& exe, bool enable) {
    vec.erase(std::remove_if(vec.begin(), vec.end(),
                             [&](const std::wstring& s) { return _wcsicmp(s.c_str(), exe.c_str()) == 0; }),
              vec.end());
    if (enable) vec.push_back(toLowerW(exe));
}

std::string SpatialStageApp::appVersionString() {
#ifdef SPATIALSTAGE_VERSION_STR
    return std::string("v") + SPATIALSTAGE_VERSION_STR;
#else
    return "v1.9.1";
#endif
}

SpatialStageApp::SpatialStageApp()
    : bridge_(engine_),
      audioCtrl_(bridge_, engine_.meters()) {}

SpatialStageApp::~SpatialStageApp() {
    detachShellUi();
    shutdown();
}

void SpatialStageApp::applyTheme() {
    ImGuiStyle fresh;
    fresh.WindowPadding = ImVec2(0, 0);
    fresh.FramePadding = ImVec2(10, 6);
    fresh.ItemSpacing = ImVec2(10, 8);
    fresh.ItemInnerSpacing = ImVec2(6, 6);
    fresh.WindowRounding = 0.0f;
    fresh.ChildRounding = 10.0f;
    fresh.FrameRounding = 6.0f;
    fresh.PopupRounding = 10.0f;
    fresh.GrabRounding = 6.0f;
    fresh.ScrollbarRounding = 6.0f;
    fresh.ScrollbarSize = 10.0f;
    fresh.WindowBorderSize = 0.0f;
    fresh.ChildBorderSize = 0.0f;
    fresh.FrameBorderSize = 0.0f;
    fresh.HoverDelayShort = 0.24f;
    fresh.HoverDelayNormal = 0.34f;
    fresh.HoverStationaryDelay = 0.12f;

    ImVec4* c = fresh.Colors;
    c[ImGuiCol_WindowBg]         = ImVec4(0.0f, 0.0f, 0.0f, 0.0f);
    c[ImGuiCol_ChildBg]          = ImVec4(0.0f, 0.0f, 0.0f, 0.0f);
    c[ImGuiCol_PopupBg]          = ImVec4(0.078f, 0.098f, 0.145f, 0.98f);
    c[ImGuiCol_Border]           = ImVec4(1.0f, 1.0f, 1.0f, 0.10f);
    c[ImGuiCol_Text]             = ImVec4(0.957f, 0.969f, 0.996f, 1.00f);
    c[ImGuiCol_TextDisabled]     = ImVec4(0.450f, 0.505f, 0.605f, 1.00f);
    c[ImGuiCol_FrameBg]          = ImVec4(0.105f, 0.135f, 0.200f, 0.85f);
    c[ImGuiCol_FrameBgHovered]   = ImVec4(0.145f, 0.190f, 0.275f, 0.95f);
    c[ImGuiCol_FrameBgActive]    = ImVec4(0.165f, 0.230f, 0.340f, 1.00f);
    c[ImGuiCol_Button]           = ImVec4(0.115f, 0.148f, 0.220f, 0.85f);
    c[ImGuiCol_ButtonHovered]    = ImVec4(0.160f, 0.215f, 0.310f, 0.95f);
    c[ImGuiCol_ButtonActive]     = ImVec4(0.150f, 0.600f, 0.850f, 1.00f);
    c[ImGuiCol_Header]           = ImVec4(0.149f, 0.847f, 0.965f, 0.18f);
    c[ImGuiCol_HeaderHovered]    = ImVec4(0.149f, 0.847f, 0.965f, 0.28f);
    c[ImGuiCol_HeaderActive]     = ImVec4(0.149f, 0.847f, 0.965f, 0.40f);
    c[ImGuiCol_CheckMark]        = ImVec4(0.149f, 0.847f, 0.965f, 1.00f);
    c[ImGuiCol_Separator]        = ImVec4(1.0f, 1.0f, 1.0f, 0.09f);
    c[ImGuiCol_ScrollbarBg]      = ImVec4(0.0f, 0.0f, 0.0f, 0.0f);
    c[ImGuiCol_ScrollbarGrab]    = ImVec4(1.0f, 1.0f, 1.0f, 0.16f);
    c[ImGuiCol_ScrollbarGrabHovered] = ImVec4(1.0f, 1.0f, 1.0f, 0.28f);
    c[ImGuiCol_ScrollbarGrabActive]  = ImVec4(0.149f, 0.847f, 0.965f, 0.55f);

    fresh.ScaleAllSizes(dpiScale_);
    fresh.FontScaleDpi = dpiScale_;
    ImGui::GetStyle() = fresh;
}

void SpatialStageApp::onDpiChanged(float newDpiScale) {
    dpiScale_ = std::clamp(newDpiScale, 0.75f, 3.0f);
    applyTheme();
    stripCache_.invalidateLayout();
    footerCache_.invalidateForDpi();
}

// =============================================================================
// LIFECYCLE: STA GUI THREAD NEVER BLOCKS ON COM / WASAPI!
// =============================================================================
bool SpatialStageApp::initialize(HWND hwnd, HINSTANCE hInst, float dpiScale,
                                 const UiFonts& fonts, bool smokeTestMode) {
    hwnd_ = hwnd;
    hInst_ = hInst;
    dpiScale_ = std::clamp(dpiScale, 0.75f, 3.0f);
    fonts_ = fonts;
    smokeTestMode_ = smokeTestMode;
    applyTheme();

    // 1. Load local config & prepare DSP engine (pure CPU, <10 ms, zero Shell/Audiosrv COM)
    ConfigStore::load(config_, !smokeTestMode_);
    config_.params.personalHearingAbBypass = false;
#ifdef SPATIALSTAGE_INTERNAL_AB_BENCH
    if (config_.params.engineMode == EngineMode::WideStage71OBR ||
        config_.params.engineMode == EngineMode::EaryRef) {
        preferred71Engine_ = config_.params.engineMode;
    }
#else
    if (config_.params.engineMode == EngineMode::EaryRef) {
        config_.params.engineMode = EngineMode::WideStage71OBR;
    }
    preferred71Engine_ = EngineMode::WideStage71OBR;
#endif
    const int bootSr = sanitizeBridgeSampleRate(config_.lastPhysicalSampleRate);
    config_.lastPhysicalSampleRate = bootSr;
    engine_.prepare(bootSr);
    if (config_.developerModeEnabled || config_.params.devProtoEnabled) {
        engine_.prepareDevPrototype();
    }
    initWorkshopUi();
    initAutoEqUi();
    if (!config_.pinnaCustomWavPath.empty()) {
        std::error_code ec;
        const bool exists = std::filesystem::exists(config_.pinnaCustomWavPath, ec) && !ec;
        const PinnaWavLoadResult lr = exists
            ? engine_.loadCustomPinnaFromPath(config_.pinnaCustomWavPath)
            : PinnaWavLoadResult{};
        earUi_.customSupports3OA = lr.ok && lr.supports3OA;
        earUi_.customSphereCoveragePct = lr.sphereCoveragePct;
        if (!lr.ok && config_.params.pinnaProfileId == static_cast<int>(PinnaProfileId::CustomWav)) {
            config_.params.pinnaProfileId = static_cast<int>(PinnaProfileId::ObrDefault);
            if (!smokeTestMode_) configDirty_ = true;
            setEarToast("上次导入的耳模文件不存在或无法读取，已切回默认引擎", kColAmber);
        }
    } else if (config_.params.pinnaProfileId == static_cast<int>(PinnaProfileId::CustomWav)) {
        config_.params.pinnaProfileId = static_cast<int>(PinnaProfileId::ObrDefault);
        earUi_.customSupports3OA = false;
        if (!smokeTestMode_) configDirty_ = true;
    }
    if (config_.params.pinnaProfileId != static_cast<int>(PinnaProfileId::ObrDefault)) {
        rebuildActivePinnaSlot(false);
    }
    syncFlavorUiAfterSceneChange();
    seedLastDistForActiveScene();
    engine_.publishParams(config_.params);

    // Seed per-game preset resolver & bridge latency profile BEFORE launching MTA worker (zero double-start!)
    appStartTime_ = std::chrono::steady_clock::now();
    gamePresetResolver_.reset();
    for (const auto& rule : config_.gamePresetRules) {
        gamePresetResolver_.upsertRule(rule);
    }
    audioCtrl_.setLatencyProfile(config_.bridgeLatencyProfile);

    // 2. Shell UI (STA thread ONLY!): OSD, Tray icon, Global Hotkey (skipped in isolated --smoke-test)
    if (!smokeTestMode_) {
        osd_.create(hInst_);
        trayHotkey_.createTray(hwnd_);
        trayHotkey_.updateTrayTooltip(config_.params.spatialEnabled,
                                      AudioDeviceManager::utf8ToWide(ConfigStore::sceneDisplayName(activeSceneSlot())));
        hotkeyConflict_ = !trayHotkey_.registerHotkey(hwnd_, config_.hotkeyModifiers, config_.hotkeyVk);
        syncDevAbHotkey();

        // 3. Launch dedicated MTA AudioControlWorker (ALL CoreAudio/WASAPI/WinRT work runs strictly there!)
        AudioControlInitConfig initCfg{};
        initCfg.preferredVirtualId = config_.preferredVirtualSinkId;
        initCfg.preferredPhysicalId = config_.preferredPhysicalOutputId;
        initCfg.outputTarget = config_.params.outputTarget;
        initCfg.autoRouteApps = config_.autoRouteApps;
        initCfg.gameProfiles71 = config_.gameProfiles71;
        initCfg.initialEngineSampleRate = bootSr;
        initCfg.osdEnabled = config_.osdEnabled;
        initCfg.startInGlobalMode = config_.globalSpatialMode;
        initCfg.smokeTestMode = false;

        audioCtrl_.start(initCfg, [this]() {
            if (hwnd_ && !smokeTestMode_ &&
                !uiWakePosted_.exchange(true, std::memory_order_acq_rel)) {
                PostMessageW(hwnd_, WM_SPATIAL_UI_WAKE, 0, 0);
            }
        });
    } else {
        // Pure UI smoke-test: never touch live WASAPI/AudioPolicyConfig/tray/config!
        // Mark virtual sink present so smoke-test renders the real Soundstage & Equalizer pages!
        uiSnap_.audioInitialized = true;
        uiSnap_.probingDevices = false;
        uiSnap_.preflight.hasVirtualSink = true;
        uiSnap_.preflight.virtualSinkPassesAudio = true;
    }

    lastSessionPoll_ = std::chrono::steady_clock::now();
    lastConfigSave_ = lastSessionPoll_;
    lastToastTick_ = lastSessionPoll_;
    lastTelTick_ = lastSessionPoll_;
    return true;
}

void SpatialStageApp::detachShellUi() {
    if (shellDetached_) return;
    shellDetached_ = true;
    // Synchronously detach MTA wake callback BEFORE DestroyWindow(hwnd) so worker shutdown
    // (including Global Mode restore) can NEVER PostMessageW to a destroyed HWND!
    audioCtrl_.detachWakeCallback();
    abortHearingTest();
    trayHotkey_.unregisterHotkey(hwnd_);
    trayHotkey_.unregisterDevAbHotkey(hwnd_);
    trayHotkey_.destroyTray();
    osd_.destroy();
}

void SpatialStageApp::shutdown() {
    if (shutdownDone_) return;
    shutdownDone_ = true;
    engine_.beginShutdown();
    abortHearingTest();
    detachShellUi();
    updateChecker_.shutdown();
    autoEqStore_.shutdown();

    WorkerPrefSync prefSync{};
    if (audioCtrl_.consumePreferenceSync(prefSync)) {
        if (!prefSync.preferredVirtualId.empty()) config_.preferredVirtualSinkId = prefSync.preferredVirtualId;
        if (!prefSync.preferredPhysicalId.empty()) config_.preferredPhysicalOutputId = prefSync.preferredPhysicalId;
        config_.globalSpatialMode = prefSync.globalMode;
        configDirty_ = true;
    }

    syncActiveParamsToCurrentScene();
    if (!smokeTestMode_ && configDirty_) {
        if (ConfigStore::save(config_, /*writeThrough=*/true)) {
            configDirty_ = false;
        }
    }

    // Stop MTA AudioControlWorker cleanly AFTER HWND & Tray are already gone
    // -> explorer.exe can NEVER block waiting on our window during cleanup!
    audioCtrl_.stop();
}

void SpatialStageApp::onSystemShutdown(bool isOsShutdown) {
    if (shutdownDone_) return;
    shutdownDone_ = true;
    engine_.beginShutdown();

    // 1. Pure in-process detach (< 10 us): NEVER call Shell_NotifyIconW(NIM_DELETE) or DestroyWindow(osd_)
    //    inside WM_ENDSESSION (synchronous explorer.exe RPC stalls during Windows shutdown!).
    audioCtrl_.detachWakeCallback();
    abortHearingTest();

    // 2. Capture any pending worker preferences BEFORE Global Mode teardown resets globalMode=false!
    WorkerPrefSync prefSync{};
    if (audioCtrl_.consumePreferenceSync(prefSync)) {
        if (!prefSync.preferredVirtualId.empty()) config_.preferredVirtualSinkId = prefSync.preferredVirtualId;
        if (!prefSync.preferredPhysicalId.empty()) config_.preferredPhysicalOutputId = prefSync.preferredPhysicalId;
        config_.globalSpatialMode = prefSync.globalMode;
        configDirty_ = true;
    }
    syncActiveParamsToCurrentScene();

    // 3. Synchronously restore Global Mode default device + unroute all apps + scrub HKCU registry + WAL!
    audioCtrl_.stopForSystemShutdown(2500);

    // 4. Persist dirty config atomically (omit write-through under OS shutdown disk contention).
    if (!smokeTestMode_ && configDirty_) {
        if (ConfigStore::save(config_, /*writeThrough=*/!isOsShutdown)) {
            configDirty_ = false;
        }
    }
}

// =============================================================================
// GUI-THREAD NON-BLOCKING CONTROL METHODS & BLUE/GREEN PARALLEL STATE MACHINE
// =============================================================================
void SpatialStageApp::applyActiveSceneToParams() noexcept {
    ConfigStore::applySceneProfile(config_.params, activeSceneProfile());
    if (config_.params.flavorPeqCount <= 0) {
        config_.params.flavorPeqCount = kNumGraphicEqBands;
        for (int i = 0; i < kMaxCustomPeqBands; ++i) {
            config_.params.flavorPeq[i] = (i < kNumGraphicEqBands)
                ? PeqBandSpec{ true, 0, kGraphicEqFreqs[i], 0.0f, 1.41f }
                : PeqBandSpec{};
        }
        auto& sp = activeSceneProfileMut();
        sp.flavorPeqCount = kNumGraphicEqBands;
        for (int i = 0; i < kMaxCustomPeqBands; ++i) sp.flavorPeq[static_cast<size_t>(i)] = config_.params.flavorPeq[i];
    }
    config_.params.workshopEnabled = (activeSceneSlot() == SceneSlot::Workshop) && !gameOverlayEngaged_;
    if (!config_.hpCalApplyAllScenes) {
        ConfigStore::applyHeadphoneConfig(
            config_, config_.sceneHeadphones[static_cast<size_t>(activeSceneSlot())]);
    }
    seedLastDistForActiveScene();
}

void SpatialStageApp::seedLastDistForActiveScene() noexcept {
    const int plane = uiIsGreenMode_ ? 1 : 0;
    const size_t slotIdx = static_cast<size_t>(activeSceneSlot());
    const int maxVr = static_cast<int>(VirtualRoom::Count) - 1;
    const size_t vrIdx = static_cast<size_t>(std::clamp(static_cast<int>(config_.params.virtualRoom), 0, maxVr));
    lastDistByRoom_[plane][slotIdx][vrIdx] = clampListeningDistanceM(config_.params.virtualRoom, config_.params.listeningDistanceM);
}

void SpatialStageApp::switchVirtualRoom(VirtualRoom nextRoom) noexcept {
    const VirtualRoom curRoom = config_.params.virtualRoom;
    if (nextRoom == curRoom) return;
    const int plane = uiIsGreenMode_ ? 1 : 0;
    const size_t slotIdx = static_cast<size_t>(activeSceneSlot());
    const int maxVr = static_cast<int>(VirtualRoom::Count) - 1;
    const size_t oldIdx = static_cast<size_t>(std::clamp(static_cast<int>(curRoom), 0, maxVr));
    const size_t newIdx = static_cast<size_t>(std::clamp(static_cast<int>(nextRoom), 0, maxVr));
    lastDistByRoom_[plane][slotIdx][oldIdx] = clampListeningDistanceM(curRoom, config_.params.listeningDistanceM);
    config_.params.virtualRoom = nextRoom;
    config_.params.listeningDistanceM = clampListeningDistanceM(nextRoom, lastDistByRoom_[plane][slotIdx][newIdx]);
    ++capsuleEpoch_;
}

void SpatialStageApp::syncActiveParamsToCurrentScene() noexcept {
    if (config_.hpCalApplyAllScenes) {
        ConfigStore::mirrorLiveHeadphoneToAllScenes(config_);
    } else {
        ConfigStore::captureHeadphoneConfig(
            config_.sceneHeadphones[static_cast<size_t>(activeSceneSlot())], config_);
    }

    if (gameOverlayEngaged_ && !lastGameDecision_.sceneOverriddenByUser && !lastGameDecision_.activeGameKey.empty()) {
        GameAcousticProfile cur{};
        cur.roomProfile = static_cast<int>(config_.params.roomProfile);
        cur.virtualRoom = static_cast<int>(config_.params.virtualRoom);
        cur.listeningDistanceM = config_.params.listeningDistanceM;
        cur.vocalDirectMix = config_.params.vocalDirectMix;
        cur.levelerStrength = static_cast<int>(config_.params.levelerStrength);
        cur.dspLatencyMode = static_cast<int>(config_.params.latencyMode);
        cur.stretchMaxDeg = config_.params.stretchMaxDeg;
        cur.ambienceAmount = config_.params.ambienceAmount;
        cur.diffuseAmbientSend = config_.params.diffuseAmbientSend;
        cur.nativeLfeDryBypass = config_.params.nativeLfeDryBypass;
        cur.nativeLfeGainDb = config_.params.nativeLfeGainDb;
        cur.nativeSurroundTrimDb = config_.params.nativeSurroundTrimDb;
        gamePresetResolver_.recordGameTweaks(lastGameDecision_.activeGameKey, lastGameDecision_.effectiveMode, cur);
        return;
    }
    if (gameEqOverlayActive_) {
        const SceneProfile savedFlavor = activeSceneProfile();
        ConfigStore::captureSceneProfile(activeSceneProfileMut(), config_.params);
        auto& dst = activeSceneProfileMut();
        dst.flavorEqEnabled = savedFlavor.flavorEqEnabled;
        dst.flavorPresetId = savedFlavor.flavorPresetId;
        dst.flavorManualModified = savedFlavor.flavorManualModified;
        dst.flavorPeqCount = savedFlavor.flavorPeqCount;
        dst.flavorUserPreampDb = savedFlavor.flavorUserPreampDb;
        dst.eqAutoLoudnessEnabled = savedFlavor.eqAutoLoudnessEnabled;
        dst.savedManualPreampDb = savedFlavor.savedManualPreampDb;
        dst.flavorPeq = savedFlavor.flavorPeq;
        dst.eqMasterBypass = savedFlavor.eqMasterBypass;
        return;
    }
    ConfigStore::captureSceneProfile(activeSceneProfileMut(), config_.params);
}

void SpatialStageApp::syncPinnaRoomIfNeeded(RoomProfile targetRoom,
                                            VirtualRoom* overrideVirtualRoom,
                                            float* overrideDistM,
                                            bool isDragging) {
    const auto pid = static_cast<PinnaProfileId>(
        std::clamp(config_.params.pinnaProfileId, 0, static_cast<int>(PinnaProfileId::Count) - 1));
    if (pid == PinnaProfileId::ObrDefault || !earUi_.pinnaMetrics.isDryHrir) {
        return;
    }
    // 3OA-capable ears (built-in measured + 3D .sofa) run ALL wet rooms & distance drags asynchronously on
    // AdjustableRoom3OADecoder (zero GUI-thread stall); Discrete71Convolver only needs Direct anechoic slots!
    if (isPinna3OACapable(pid) && targetRoom != RoomProfile::Direct) {
        return;
    }
    const VirtualRoom targetVr = overrideVirtualRoom ? *overrideVirtualRoom : config_.params.virtualRoom;
    const float targetDist = clampListeningDistanceM(
        targetVr, overrideDistM ? *overrideDistM : config_.params.listeningDistanceM);
    const bool needRebuild = (targetRoom != earUi_.lastBuiltPinnaRoom) ||
                             (targetVr != earUi_.lastBuiltPinnaVirtualRoom) ||
                             (std::abs(targetDist - earUi_.lastBuiltPinnaDistanceM) >= 0.05f);
    if (!needRebuild) return;
    if (isDragging) {
        const auto now = std::chrono::steady_clock::now();
        if (std::chrono::duration_cast<std::chrono::milliseconds>(now - earUi_.lastPinnaRebuildTime).count() < 80) {
            return;
        }
    }
    VirtualRoom vrCopy = targetVr;
    float dCopy = targetDist;
    rebuildActivePinnaSlot(false, &targetRoom, &vrCopy, &dCopy);
}

void SpatialStageApp::pushParamsAndSave(bool saveToDisk) {
    seedLastDistForActiveScene();
    syncActiveParamsToCurrentScene();
    const bool isActivelyDragging = (domeDragAxis_ != DomeDragAxis::None) && ImGui::IsMouseDown(ImGuiMouseButton_Left);
    syncPinnaRoomIfNeeded(config_.params.roomProfile, nullptr, nullptr, isActivelyDragging && !saveToDisk);
    engine_.publishParams(config_.params);
    if (smokeTestMode_) return; // Hard isolation: smoke tests NEVER dirty or overwrite user config.ini!
    configDirty_ = true;
    if (saveToDisk) {
        if (ConfigStore::save(config_)) {
            configDirty_ = false;
            lastConfigSave_ = std::chrono::steady_clock::now();
        }
    }
}

void SpatialStageApp::abortHearingTest() noexcept {
    engine_.hearingTestMut().stopImmediate();
    config_.params.personalHearingAbBypass = false;
    earUi_.wizardOpen = false;
    earUi_.openWizardRequested = false;
    earUi_.wizardEarInterlude = false;
    earUi_.wizardInterludeGuardSec = 0.0f;
    earUi_.wizardBandGuardSec = 0.0f;
}

void SpatialStageApp::reprepareEngineForSampleRate(int targetSampleRate) {
    const int cleanSr = sanitizeBridgeSampleRate(targetSampleRate);
    abortHearingTest();

    engine_.prepare(cleanSr);

    // Reload user custom pinna/SOFA/WAV at the new sample rate so resampling & 3OA MagLS match!
    if (!config_.pinnaCustomWavPath.empty()) {
        std::error_code ec;
        const bool exists = std::filesystem::exists(config_.pinnaCustomWavPath, ec) && !ec;
        const PinnaWavLoadResult lr = exists
            ? engine_.loadCustomPinnaFromPath(config_.pinnaCustomWavPath)
            : PinnaWavLoadResult{};
        earUi_.customSupports3OA = lr.ok && lr.supports3OA;
        earUi_.customSphereCoveragePct = lr.sphereCoveragePct;
        if (!lr.ok && config_.params.pinnaProfileId == static_cast<int>(PinnaProfileId::CustomWav)) {
            config_.params.pinnaProfileId = static_cast<int>(PinnaProfileId::ObrDefault);
            if (!smokeTestMode_) configDirty_ = true;
        }
    }
    if (config_.params.pinnaProfileId != static_cast<int>(PinnaProfileId::ObrDefault)) {
        earUi_.lastBuiltPinnaDistanceM = -1.0f;
        rebuildActivePinnaSlot(false);
    }

    // Invalidate all SR-dependent UI plot & preamp caches
    proQ_.sumCacheValid = false;
    proQ_.focusCacheValid = false;
    proQ_.hpOverlayCacheValid = false;
    eqCaches_.preampValid = false;
    eqCaches_.flavorPreampValid = false;
    eqCaches_.combinedPreampValid = false;
    eqCaches_.hpPlotValid = false;
    for (auto& mc : eqCaches_.customMiniCaches) mc.valid = false;
    earUi_.curveCacheValid = false;

    engine_.publishParams(config_.params);

    if (config_.lastPhysicalSampleRate != cleanSr) {
        config_.lastPhysicalSampleRate = cleanSr;
        if (!smokeTestMode_) configDirty_ = true;
    }
    audioCtrl_.confirmEngineSampleRateReady(cleanSr);
}

void SpatialStageApp::smokeForceGreenMode() noexcept {
    if (!smokeTestMode_) return;
    smokeForceGreen_ = true;
    sceneOsd_.setGreenModeDirect(true);
    uiIsGreenMode_ = true;
    if (activeSceneSlot() == SceneSlot::Workshop) {
        ensureWorkshopScriptCompiled();
    }
    applyActiveSceneToParams();
    syncFlavorUiAfterSceneChange();
    syncHeadphoneUiAfterSceneChange();
    ++capsuleEpoch_;
    syncPinnaRoomIfNeeded(config_.params.roomProfile);
    engine_.publishParams(config_.params);
}

void SpatialStageApp::syncFlavorUiAfterSceneChange() noexcept {
    ui::FormatPreampText(config_.params.flavorUserPreampDb, flavorPreampBuf_, sizeof(flavorPreampBuf_));
    flavorPreampInputActive_ = false;
    flavorPreampUserEdited_ = false;
    ++flavorPreampEpoch_;
    proQ_.sumCacheValid = false;
    proQ_.focusCacheValid = false;
    eqCaches_.flavorPreampValid = false;
    eqCaches_.combinedPreampValid = false;
    proQ_.activeField = -1;
    proQ_.activeBand = -1;
    ++proQ_.inspectorEpoch;
    if (proQ_.selectedBand >= config_.params.flavorPeqCount) {
        proQ_.selectedBand = -1;
    }
}

void SpatialStageApp::commitPendingFlavorPreampEdit() {
    if (flavorPreampInputActive_ && flavorPreampUserEdited_) {
        float v = config_.params.flavorUserPreampDb;
        if (ui::ParsePreampInputText(flavorPreampBuf_, -12.0f, 12.0f, v)) {
            auto& p = config_.params;
            const bool isHt = (p.outputTarget != OutputTarget::Headphones);
            const bool hpPaused = !isHt && isHeadphoneBound() && p.hpCalEqEnabled &&
                                  p.hpCalOnlyWhenSpatialOn && !p.spatialEnabled;
            const bool hpLayerActive = !isHt && isHeadphoneBound() && p.hpCalEqEnabled && !hpPaused;
            p.eqAutoLoudnessEnabled = false;
            p.flavorUserPreampDb = v;
            activeSceneProfileMut().savedManualPreampDb = v;
            p.eqMasterBypass = false;
            if (!hpLayerActive && std::abs(v) >= 0.05f) {
                p.flavorEqEnabled = true;
            }
            // Do NOT bump ++flavorProfileEpoch: Preamp ramps smoothly without resetting SVF filters!
            eqCaches_.flavorPreampValid = false;
            eqCaches_.combinedPreampValid = false;
            activeSceneProfileMut().flavorManualModified = true;
            if (gameEqOverlayActive_) {
                gameEqOverlayActive_ = false;
                gamePresetResolver_.notifyUserManualEqChange(appMonotonicMs());
                gamePresetDirty_ = true;
            }
            pushParamsAndSave(true);
        }
        ui::FormatPreampText(config_.params.flavorUserPreampDb, flavorPreampBuf_, sizeof(flavorPreampBuf_));
    }
    flavorPreampInputActive_ = false;
    flavorPreampUserEdited_ = false;
    ++flavorPreampEpoch_;
}

void SpatialStageApp::toggleSpatialEnabled(bool showOsd) {
    config_.params.spatialEnabled = !config_.params.spatialEnabled;
    pushParamsAndSave(true);

    const std::wstring sceneW = AudioDeviceManager::utf8ToWide(ConfigStore::sceneDisplayName(activeSceneSlot()));
    trayHotkey_.updateTrayTooltip(config_.params.spatialEnabled, sceneW);

    if (showOsd && config_.osdEnabled) {
        if (config_.params.spatialEnabled) {
            wchar_t sub[160];
            if (config_.params.workshopEnabled) {
                const std::wstring wsW = AudioDeviceManager::utf8ToWide(activeWorkshopTitle());
                swprintf_s(sub, L"创意工坊  |  %ls", wsW.c_str());
            } else if (engine_.meters().activeNativeSurround.load(std::memory_order_relaxed)) {
                swprintf_s(sub, L"%ls  |  原生多声道直通", sceneW.c_str());
            } else if (config_.params.outputTarget != OutputTarget::Headphones) {
                swprintf_s(sub, L"%ls  |  家庭影院多声道", sceneW.c_str());
            } else if (config_.params.engineMode == EngineMode::VirtualStereo20) {
                const bool discActive = (config_.params.pinnaProfileId != static_cast<int>(PinnaProfileId::ObrDefault));
                swprintf_s(sub, discActive ? L"%ls  |  离散 2.0 音箱" : L"%ls  |  虚拟 2.0 音箱", sceneW.c_str());
            } else if (config_.params.engineMode == EngineMode::WideStage71OBR ||
                       config_.params.engineMode == EngineMode::EaryRef) {
                const bool discActive = (config_.params.pinnaProfileId != static_cast<int>(PinnaProfileId::ObrDefault));
                swprintf_s(sub, discActive ? L"%ls  |  %.0f° 离散 7.1 环绕" : L"%ls  |  %.0f° 虚拟 7.1 环绕",
                           sceneW.c_str(), config_.params.stretchMaxDeg);
            } else {
                const auto curPid = static_cast<PinnaProfileId>(
                    std::clamp(config_.params.pinnaProfileId, 0, static_cast<int>(PinnaProfileId::Count) - 1));
                const bool isNonDef3OA = (curPid != PinnaProfileId::ObrDefault) && isPinna3OACapable(curPid);
                const bool isDiscOnly = (curPid != PinnaProfileId::ObrDefault) && !isNonDef3OA;
                swprintf_s(sub, isNonDef3OA ? L"%ls  |  %.0f° 3D 耳模全景声"
                              : (isDiscOnly ? L"%ls  |  %.0f° 离散 7.1 环绕" : L"%ls  |  %.0f° 全景空间声场"),
                           sceneW.c_str(), config_.params.stretchMaxDeg);
            }
            osd_.showToast(L"空间环绕声已启用", sub, true, uiIsGreenMode_);
        } else {
            const bool isHt = (config_.params.outputTarget != OutputTarget::Headphones);
            const bool hpBound = isHeadphoneBound();
            const bool masterOn = !config_.params.eqMasterBypass;
            const bool hpActive = masterOn && !isHt && hpBound && config_.params.hpCalEqEnabled &&
                                  !config_.params.hpCalOnlyWhenSpatialOn &&
                                  (config_.params.hpCalPeqCount > 0 || std::abs(config_.params.hpCalUserPreampDb) > 0.01f);
            const bool flvActive = masterOn && config_.params.flavorEqEnabled;
            const wchar_t* eqSub = L"已切换为等响度原声立体声";
            if (hpActive && flvActive) eqSub = L"已切换为原声立体声 · 耳机与均衡器仍开启";
            else if (hpActive)         eqSub = L"已切换为原声立体声 · 耳机优化仍开启";
            else if (flvActive)        eqSub = L"已切换为原声立体声 · 均衡器仍开启";
            osd_.showToast(L"空间环绕声已关闭", eqSub, false);
        }
    }
}

void SpatialStageApp::selectScene(SceneSlot slot, bool isManual, bool showOsd) {
    commitPendingFlavorPreampEdit();
    commitPendingInspectorEdit();
    syncActiveParamsToCurrentScene();

    if (isManual && !suppressGameSceneOverride_) {
        if (slot == SceneSlot::Workshop) {
            gamePresetResolver_.notifyUserManualWorkshopChange(true, appMonotonicMs());
        } else {
            gamePresetResolver_.notifyUserManualSceneChange(appMonotonicMs());
        }
        gamePresetDirty_ = true;
        gameOverlayEngaged_ = false;
    }

    if (uiIsGreenMode_) {
        config_.activeGreenScene = slot;
    } else {
        config_.activeBlueScene = slot;
    }
    if (isManual) {
        sceneOsd_.onManualSceneSelected();
    }

    if (activeSceneSlot() == SceneSlot::Workshop) {
        ensureWorkshopScriptCompiled();
    }
    applyActiveSceneToParams();
    syncFlavorUiAfterSceneChange();
    syncHeadphoneUiAfterSceneChange();
    ++capsuleEpoch_;
    if (config_.params.engineMode == EngineMode::WideStage71OBR ||
        config_.params.engineMode == EngineMode::EaryRef) {
        preferred71Engine_ = config_.params.engineMode;
    }
    pushParamsAndSave(true);

    const std::wstring sceneW = AudioDeviceManager::utf8ToWide(ConfigStore::sceneDisplayName(slot));
    trayHotkey_.updateTrayTooltip(config_.params.spatialEnabled, sceneW);
    if (showOsd && config_.osdEnabled) {
        osd_.showToast(uiIsGreenMode_ ? L"已切换多声道场景" : L"已切换声场场景",
                       sceneW, config_.params.spatialEnabled, uiIsGreenMode_);
    }
}

void SpatialStageApp::navigateToPage(AppPage nextPage) {
    const bool missingVirtualSink = uiSnap_.audioInitialized && !uiSnap_.preflight.hasVirtualSink;
    const bool isHt = (config_.params.outputTarget != OutputTarget::Headphones);
    if (missingVirtualSink && nextPage != AppPage::Soundstage && nextPage != AppPage::Settings) {
        return;
    }
    if (isHt && nextPage == AppPage::Hearing) {
        return;
    }
    if (activePage_ == AppPage::Equalizer && nextPage != AppPage::Equalizer) {
        commitPendingFlavorPreampEdit();
        commitPendingInspectorEdit();
    }
    if (activePage_ == AppPage::Hearing && nextPage != AppPage::Hearing) {
        abortHearingTest();
        if (config_.params.personalHearingAbBypass) {
            config_.params.personalHearingAbBypass = false;
            engine_.publishParams(config_.params);
        }
    }
    if (activePage_ == AppPage::Soundstage && nextPage != AppPage::Soundstage) {
        soundstageAdvOpen_ = false;
    }
    if ((nextPage == AppPage::AppsGlobal || nextPage == AppPage::Soundstage) &&
        activePage_ != nextPage && uiSnap_.audioInitialized) {
        audioCtrl_.requestSessionRefresh(/*coalesced=*/true);
        lastSessionPoll_ = std::chrono::steady_clock::now();
    }
    if (nextPage == AppPage::Equalizer && eqSubTab_ == static_cast<int>(EqSubTab::Headphone)) {
        autoEqStore_.ensureLoaded();
    }
    activePage_ = nextPage;
}

void SpatialStageApp::resetCurrentSceneToDefault() {
    const SceneSlot slot = activeSceneSlot();
    const bool keepBypass = (config_.params.outputTarget == OutputTarget::Headphones) &&
                            isHeadphoneBound() && config_.params.hpCalEqEnabled &&
                            config_.params.eqMasterBypass;
    activeSceneProfileMut() = ConfigStore::defaultSceneProfile(uiIsGreenMode_, slot);
    if (keepBypass) activeSceneProfileMut().eqMasterBypass = true;
    const int plane = uiIsGreenMode_ ? 1 : 0;
    for (int vr = 0; vr < static_cast<int>(VirtualRoom::Count); ++vr) {
        lastDistByRoom_[plane][static_cast<size_t>(slot)][static_cast<size_t>(vr)] =
            virtualRoomDefaultDistanceM(static_cast<VirtualRoom>(vr));
    }
    preferred71Engine_ = EngineMode::WideStage71OBR;
    if (config_.params.outputTarget != OutputTarget::Headphones) {
        config_.params.lfeTrimMinus10Db = false;
    }
    if (slot == SceneSlot::Workshop) {
        resetWorkshopOrbOffsets();
        for (size_t i = 0; i < wsUi_.activeParams.size() && i < static_cast<size_t>(kMaxWorkshopParams); ++i) {
            config_.params.workshopParams[i] = wsUi_.activeParams[i].defaultVal;
            config_.workshopSavedParams[i]   = wsUi_.activeParams[i].defaultVal;
        }
    }
    if (activeSceneSlot() == SceneSlot::Workshop) {
        ensureWorkshopScriptCompiled();
    }
    applyActiveSceneToParams();
    syncFlavorUiAfterSceneChange();
    syncHeadphoneUiAfterSceneChange();
    ++capsuleEpoch_;
    pushParamsAndSave(true);
}

SceneSlot SpatialStageApp::classifyGreenSceneFromSessions(std::wstring* outPrimaryExe) const {
    if (outPrimaryExe) outPrimaryExe->clear();
    const bool globalOn = uiSnap_.globalModeRunning;

    auto pickFromList = [&](bool virtualOnly, bool& outFound) -> SceneSlot {
        outFound = false;
        const AudioSessionEntry* bestGame = nullptr;
        const AudioSessionEntry* bestMovie = nullptr;
        const AudioSessionEntry* bestMusic = nullptr;
        const AudioSessionEntry* bestOther = nullptr;

        for (const auto& s : uiSnap_.sessions) {
            if (s.isVoiceExcluded || s.category == AppCategory::Voice) continue;
            if (virtualOnly) {
                if (!s.activeStreamOnVirtual) continue;
            } else {
                if (!s.isActive) continue;
            }
            const bool greenCinemaOverride = s.isBrowser || (_wcsicmp(s.exeName.c_str(), L"microsoft.media.player.exe") == 0);

            if (s.category == AppCategory::Game || s.isKnownGame) {
                if (!bestGame) bestGame = &s;
            } else if (s.category == AppCategory::Movie || greenCinemaOverride) {
                if (!bestMovie) bestMovie = &s;
            } else if (s.category == AppCategory::Music) {
                if (!bestMusic) bestMusic = &s;
            } else {
                if (!bestOther) bestOther = &s;
            }
        }
        if (bestGame)  { outFound = true; if (outPrimaryExe) *outPrimaryExe = bestGame->exeName;  return SceneSlot::Game; }
        if (bestMovie) { outFound = true; if (outPrimaryExe) *outPrimaryExe = bestMovie->exeName; return SceneSlot::Movie; }
        if (bestMusic) { outFound = true; if (outPrimaryExe) *outPrimaryExe = bestMusic->exeName; return SceneSlot::Music; }
        if (bestOther) { outFound = true; if (outPrimaryExe) *outPrimaryExe = bestOther->exeName; return SceneSlot::Custom; }
        return SceneSlot::Custom;
    };

    bool found = false;
    const SceneSlot res = pickFromList(/*virtualOnly=*/true, found);
    if (found) return res;
    if (globalOn) {
        return pickFromList(/*virtualOnly=*/false, found);
    }
    return SceneSlot::Custom;
}

void SpatialStageApp::updateBlueGreenStateMachine() {
    if (smokeForceGreen_) return;
    const bool isNative = (engine_.meters().activeNativeSurround.load(std::memory_order_relaxed) != 0);
    const bool wantGreen = isNative && (config_.params.outputTarget == OutputTarget::Headphones);
    const int64_t nowMs = appMonotonicMs();
    const auto now = std::chrono::steady_clock::now();

    if (wantGreen && !sceneOsd_.isGreenMode()) {
        syncActiveParamsToCurrentScene();

        std::wstring primaryExe;
        const SceneSlot detSlot = classifyGreenSceneFromSessions(&primaryExe);
        const auto res = sceneOsd_.onEnterGreen(
            nowMs, lastReadSnapVersion_, uiSnap_.audioInitialized, smokeTestMode_,
            config_.osdEnabled, config_.params.spatialEnabled, detSlot, primaryExe);
        uiIsGreenMode_ = sceneOsd_.isGreenMode();
        if (res.shouldSwitchScene) {
            config_.activeGreenScene = res.newGreenScene;
        }

        applyActiveSceneToParams();
        syncFlavorUiAfterSceneChange();
        syncHeadphoneUiAfterSceneChange();
        ++capsuleEpoch_;
        syncPinnaRoomIfNeeded(config_.params.roomProfile);
        engine_.publishParams(config_.params);
        trayHotkey_.updateTrayTooltip(config_.params.spatialEnabled,
                                      AudioDeviceManager::utf8ToWide(ConfigStore::sceneDisplayName(activeSceneSlot())));

        if (res.shouldRequestSessionRefresh) {
            // Non-coalesced refresh guarantees the returned snapshot reflects the post-entry 5.1/7.1 session!
            audioCtrl_.requestSessionRefresh(/*coalesced=*/false);
            lastSessionPoll_ = now;
        }
        return;
    }

    if (sceneOsd_.isGreenMode() && !wantGreen) {
        syncActiveParamsToCurrentScene();
        std::wstring exitingExe;
        classifyGreenSceneFromSessions(&exitingExe);

        sceneOsd_.onExitGreen(nowMs, exitingExe);
        uiIsGreenMode_ = sceneOsd_.isGreenMode();
        applyActiveSceneToParams();
        syncFlavorUiAfterSceneChange();
        syncHeadphoneUiAfterSceneChange();
        ++capsuleEpoch_;
        syncPinnaRoomIfNeeded(config_.params.roomProfile);
        engine_.publishParams(config_.params);
        configDirty_ = true;
        trayHotkey_.updateTrayTooltip(config_.params.spatialEnabled,
                                      AudioDeviceManager::utf8ToWide(ConfigStore::sceneDisplayName(activeSceneSlot())));
        return;
    }

    if (sceneOsd_.isGreenMode()) {
        std::wstring primaryExe;
        const SceneSlot detSlot = classifyGreenSceneFromSessions(&primaryExe);
        const auto reRes = sceneOsd_.onGreenTick(
            nowMs, lastReadSnapVersion_, config_.activeGreenScene, detSlot, primaryExe);
        if (reRes.shouldSwitchScene) {
            config_.activeGreenScene = reRes.newGreenScene;
            applyActiveSceneToParams();
            syncFlavorUiAfterSceneChange();
            syncHeadphoneUiAfterSceneChange();
            ++capsuleEpoch_;
            syncPinnaRoomIfNeeded(config_.params.roomProfile);
            engine_.publishParams(config_.params);
            trayHotkey_.updateTrayTooltip(config_.params.spatialEnabled,
                                          AudioDeviceManager::utf8ToWide(ConfigStore::sceneDisplayName(activeSceneSlot())));
        }
    }
}

int64_t SpatialStageApp::appMonotonicMs() const noexcept {
    const auto now = std::chrono::steady_clock::now();
    return std::max<int64_t>(0, std::chrono::duration_cast<std::chrono::milliseconds>(now - appStartTime_).count());
}

void SpatialStageApp::applyGameAcousticOverlay(const GameAcousticProfile& prof, bool isNativeSurround) noexcept {
    config_.params.roomProfile = static_cast<RoomProfile>(std::clamp(prof.roomProfile, 0, 2));
    config_.params.virtualRoom = static_cast<VirtualRoom>(
        std::clamp(prof.virtualRoom, 0, static_cast<int>(VirtualRoom::Count) - 1));
    config_.params.listeningDistanceM = clampListeningDistanceM(config_.params.virtualRoom, prof.listeningDistanceM);
    config_.params.vocalDirectMix = std::clamp(prof.vocalDirectMix, 0.0f, 1.0f);
    config_.params.levelerStrength = static_cast<LevelerStrength>(std::clamp(prof.levelerStrength, 0, 3));
    if (isNativeSurround) {
        config_.params.nativeLfeDryBypass = prof.nativeLfeDryBypass;
        config_.params.nativeLfeGainDb = std::clamp(prof.nativeLfeGainDb, -6.0f, 6.0f);
        config_.params.nativeSurroundTrimDb = std::clamp(prof.nativeSurroundTrimDb, -3.0f, 6.0f);
    } else {
        config_.params.latencyMode = static_cast<LatencyMode>(std::clamp(prof.dspLatencyMode, 0, 2));
        config_.params.stretchMaxDeg = std::clamp(prof.stretchMaxDeg, 30.0f, 135.0f);
        config_.params.ambienceAmount = std::clamp(prof.ambienceAmount, 0.0f, 1.5f);
        config_.params.diffuseAmbientSend = std::clamp(prof.diffuseAmbientSend, 0.0f, 1.0f);
    }
    seedLastDistForActiveScene();
}

void SpatialStageApp::applyBridgeLatencyProfile(BridgeLatencyProfile profile, bool isManual, bool saveToDisk) {
    if (isManual) {
        config_.bridgeLatencyProfile = profile;
        gamePresetResolver_.notifyUserManualLatencyChange(appMonotonicMs());
        gamePresetDirty_ = true;
        if (!smokeTestMode_) {
            configDirty_ = true;
            if (saveToDisk) {
                if (ConfigStore::save(config_)) {
                    configDirty_ = false;
                    lastConfigSave_ = std::chrono::steady_clock::now();
                }
            }
        }
    }
    audioCtrl_.setLatencyProfile(profile);
}

void SpatialStageApp::upsertGamePresetRuleUi(const GamePresetRule& rule) {
    GamePresetRule clean = rule;
    clean.exeKey = game_preset_util::canonicalizeExeKey(clean.exeKey);
    if (clean.exeKey.empty()) return;
    clean.customAcoustic.sanitize();

    auto it = std::find_if(config_.gamePresetRules.begin(), config_.gamePresetRules.end(),
                           [&](const GamePresetRule& x) { return x.exeKey == clean.exeKey; });
    if (it != config_.gamePresetRules.end()) *it = clean;
    else if (config_.gamePresetRules.size() < 128u) config_.gamePresetRules.push_back(clean);

    gamePresetResolver_.upsertRule(clean);
    gamePresetResolver_.notifyRuleUpdated(clean.exeKey, appMonotonicMs());
    gamePresetDirty_ = true;
    if (!smokeTestMode_) configDirty_ = true;
}

void SpatialStageApp::updateGamePresetStateMachine() {
    if (smokeTestMode_ || !uiSnap_.audioInitialized) return;

    const int64_t nowMs = appMonotonicMs();
    const BridgeLatencyProfile curLat = audioCtrl_.latencyProfile();
    const SceneSlot curSlot = activeSceneSlot();
    const GamePresetTickKey key{
        lastReadSnapVersion_,
        uiIsGreenMode_,
        config_.params.outputTarget,
        config_.gameAutoPresetEnabled,
        curSlot,
        curLat,
        config_.params.workshopEnabled,
        gameEqOverlayActive_
    };
    const bool activeTimers = gamePresetResolver_.isEngaged() || lastGameDecision_.needsBackgroundSessionPoll;
    const bool timerDue = activeTimers && ((nowMs - lastGameTickMs_) >= 200);
    if (gamePresetTickedOnce_ && !gamePresetDirty_ && (key == lastGameTickKey_) && !timerDue) {
        return;
    }
    gamePresetTickedOnce_ = true;
    gamePresetDirty_ = false;
    lastGameTickKey_ = key;
    lastGameTickMs_ = nowMs;

    const bool isHt = (config_.params.outputTarget != OutputTarget::Headphones);

    GameResolverInput in{};
    in.sessionsPtr = &uiSnap_.sessions;
    in.virtualEndpointId = uiSnap_.activeVirtualId;
    in.physicalEndpointId = uiSnap_.activePhysicalId;
    in.globalModeRunning = uiSnap_.globalModeRunning;
    in.isNativeSurround = uiIsGreenMode_;
    in.isHomeTheater = isHt;
    in.autoPresetMasterEnabled = config_.gameAutoPresetEnabled;
    in.currentSceneSlot = static_cast<int>(curSlot);
    in.currentBridgeLatency = curLat;
    in.currentWorkshopEnabled = config_.params.workshopEnabled;

    const bool wasEngaged = lastGameDecision_.isEngaged;
    const GameResolverDecision dec = gamePresetResolver_.tick(in, nowMs);
    lastGameDecision_ = dec;
    gameOverlayEngaged_ = dec.isEngaged && dec.acousticActive;

    bool exclSafe = !isHt && uiSnap_.globalModeRunning;
    if (exclSafe) {
        if (dec.isEngaged) {
            exclSafe = (dec.exclusiveDowngradeReason == ExclusiveDowngradeReason::None);
        } else {
            for (const auto& s : uiSnap_.sessions) {
                if (s.isVoiceExcluded || s.category == AppCategory::Voice) {
                    const bool touchesPhys = uiSnap_.activePhysicalId.empty() ||
                        (!s.allEndpointIds.empty()
                            ? (std::find(s.allEndpointIds.begin(), s.allEndpointIds.end(), uiSnap_.activePhysicalId) != s.allEndpointIds.end())
                            : (s.endpointId.empty() || s.endpointId == uiSnap_.activePhysicalId));
                    if (touchesPhys) { exclSafe = false; break; }
                }
            }
        }
    }
    audioCtrl_.setExclusiveAllowed(exclSafe);

    bool publishNeeded = false;
    if (dec.acousticChanged) {
        if (dec.acousticActive) {
            // Switch the active UI scene tab to Game cleanly (saving EACH plane's prior scene independently!)
            if (activeSceneSlot() != SceneSlot::Game) {
                if (!wasEngaged) {
                    syncActiveParamsToCurrentScene();
                }
                sceneOsd_.saveSceneBeforeGameSwitch(uiIsGreenMode_, activeSceneSlot());
                suppressGameSceneOverride_ = true;
                if (uiIsGreenMode_) config_.activeGreenScene = SceneSlot::Game;
                else                config_.activeBlueScene = SceneSlot::Game;
                applyActiveSceneToParams();
                syncFlavorUiAfterSceneChange();
                syncHeadphoneUiAfterSceneChange();
                suppressGameSceneOverride_ = false;
                trayHotkey_.updateTrayTooltip(
                    config_.params.spatialEnabled,
                    AudioDeviceManager::utf8ToWide(ConfigStore::sceneDisplayName(SceneSlot::Game)));
            }
            applyGameAcousticOverlay(dec.effectiveAcoustic, uiIsGreenMode_);
            ++capsuleEpoch_;
            publishNeeded = true;
        } else if (dec.shouldRestorePriorScene) {
            suppressGameSceneOverride_ = true;
            const auto targetSlot = static_cast<SceneSlot>(
                std::clamp(dec.restoreSceneSlot, 0, static_cast<int>(SceneSlot::Count) - 1));
            sceneOsd_.restoreSavedGameScenes(config_.activeBlueScene, config_.activeGreenScene, targetSlot);
            applyActiveSceneToParams();
            syncFlavorUiAfterSceneChange();
            syncHeadphoneUiAfterSceneChange();
            ++capsuleEpoch_;
            publishNeeded = true;
            suppressGameSceneOverride_ = false;
            trayHotkey_.updateTrayTooltip(
                config_.params.spatialEnabled,
                AudioDeviceManager::utf8ToWide(ConfigStore::sceneDisplayName(activeSceneSlot())));
        }
    }
    if (!dec.isEngaged) {
        sceneOsd_.clearSavedGameScenes();
    }

    if (!dec.isEngaged && !dec.shouldRestorePriorEq) {
        gameEqOverlayActive_ = false;
    }
    if (dec.gameEqChanged) {
        if (dec.isEngaged && dec.effectiveGameEqId > 0 && !dec.eqOverriddenByUser) {
            const auto gid = static_cast<EqPresetId>(
                std::clamp(dec.effectiveGameEqId, 0, static_cast<int>(EqPresetId::Count) - 1));
            eq_presets::applyPresetToPeq(gid, config_.params.flavorPeq, config_.params.flavorPeqCount);
            config_.params.flavorEqEnabled = true;
            config_.params.eqMasterBypass = false;
            config_.params.eqAutoLoudnessEnabled = true;
            config_.params.flavorUserPreampDb = 0.0f;
            ++config_.params.flavorProfileEpoch;
            gameEqOverlayActive_ = true;
            syncFlavorUiAfterSceneChange();
            publishNeeded = true;
        } else if (dec.shouldRestorePriorEq) {
            const auto& sp = activeSceneProfile();
            config_.params.flavorEqEnabled = sp.flavorEqEnabled;
            config_.params.eqMasterBypass = sp.eqMasterBypass;
            config_.params.eqAutoLoudnessEnabled = sp.eqAutoLoudnessEnabled;
            config_.params.flavorPeqCount = std::clamp(sp.flavorPeqCount, 0, kMaxCustomPeqBands);
            config_.params.flavorUserPreampDb = sp.eqAutoLoudnessEnabled ? 0.0f : sp.flavorUserPreampDb;
            for (int i = 0; i < kMaxCustomPeqBands; ++i) {
                config_.params.flavorPeq[i] = sp.flavorPeq[static_cast<size_t>(i)];
            }
            ++config_.params.flavorProfileEpoch;
            gameEqOverlayActive_ = false;
            syncFlavorUiAfterSceneChange();
            publishNeeded = true;
        }
    }

    const bool wantWorkshop = (activeSceneSlot() == SceneSlot::Workshop) && !gameOverlayEngaged_;
    if (config_.params.workshopEnabled != wantWorkshop) {
        config_.params.workshopEnabled = wantWorkshop;
        publishNeeded = true;
    }

    if (publishNeeded) {
        syncPinnaRoomIfNeeded(config_.params.roomProfile);
        engine_.publishParams(config_.params);
    }

    if (dec.bridgeLatencyChanged) {
        audioCtrl_.setLatencyProfile(dec.effectiveBridgeLatency);
    }

    if (config_.osdEnabled && dec.osdEvent != GameOsdEvent::None) {
        const std::wstring modeLabel =
            (dec.effectiveMode == GamePresetMode::CompetitiveFps) ? L"竞技 FPS · 低延迟定位" :
            (dec.effectiveMode == GamePresetMode::Immersive3A)    ? L"3A 沉浸 · 宽声场低延迟" :
            (dec.effectiveMode == GamePresetMode::Custom)         ? L"自定义游戏预设" : L"游戏预设";
        const std::wstring nativeTag = uiIsGreenMode_ ? L" · 原生多声道直通" : L"";
        if (dec.osdEvent == GameOsdEvent::Engaged || dec.osdEvent == GameOsdEvent::SwitchedGame) {
            osd_.showToast(L"已自动切换游戏预设", dec.activeGameExe + L"  |  " + modeLabel + nativeTag, true, uiIsGreenMode_);
            sceneOsd_.onGamePresetOsdShown(dec.activeGameExe, nowMs);
        } else if (dec.osdEvent == GameOsdEvent::Restored) {
            const std::wstring sceneW = AudioDeviceManager::utf8ToWide(ConfigStore::sceneDisplayName(activeSceneSlot()));
            osd_.showToast(L"游戏已退出 · 已还原预设", sceneW, config_.params.spatialEnabled, uiIsGreenMode_);
        } else if (dec.osdEvent == GameOsdEvent::ExclusiveDowngraded && !dec.blockingVoiceExe.empty()) {
            osd_.showToast(L"独占模式已自动回落共享低延迟",
                           L"保护语音直通：" + dec.blockingVoiceExe, true, uiIsGreenMode_);
        }
    }
}

void SpatialStageApp::requestGlobalSpatialMode(bool enable, bool showOsd) {
    audioCtrl_.requestGlobalSpatialMode(enable, showOsd);
}

void SpatialStageApp::onPowerSuspend() {
    abortHearingTest();
    audioCtrl_.onPowerSuspend();
}

void SpatialStageApp::onPowerResume() {
    audioCtrl_.onPowerResume();
}

void SpatialStageApp::showTrayMenu() {
    const std::wstring hkW = AudioDeviceManager::utf8ToWide(
        TrayAndHotkey::formatHotkeyLabel(config_.hotkeyModifiers, config_.hotkeyVk));
    trayHotkey_.showContextMenu(hwnd_, config_.params.spatialEnabled,
                                static_cast<int>(activeSceneSlot()), uiIsGreenMode_, hkW);
}

void SpatialStageApp::onTrayCommand(UINT cmd) {
    switch (cmd) {
        case kTrayCmdShowWindow:
            ShowWindow(hwnd_, SW_RESTORE);
            SetForegroundWindow(hwnd_);
            break;
        case kTrayCmdToggleSpatial:
            toggleSpatialEnabled(true);
            break;
        case kTrayCmdScene0: selectScene(SceneSlot::Music,    true, true); break;
        case kTrayCmdScene1: selectScene(SceneSlot::Movie,    true, true); break;
        case kTrayCmdScene2: selectScene(SceneSlot::Game,     true, true); break;
        case kTrayCmdScene3: selectScene(SceneSlot::Custom,   true, true); break;
        case kTrayCmdScene4: selectScene(SceneSlot::Workshop, true, true); break;
        case kTrayCmdExit:
            requestExit();
            PostMessageW(hwnd_, WM_CLOSE, 0, 0);
            break;
        default:
            break;
    }
}

// Runs on STA GUI thread (visible AND minimized to tray): ZERO blocking COM calls!
void SpatialStageApp::tickPeriodic(bool windowVisible) {
    if (shutdownDone_) return;
    uiWakePosted_.store(false, std::memory_order_release);

    audioCtrl_.pollSnapshot(lastReadSnapVersion_, uiSnap_);

    // Tick transient UI toasts using real monotonic wall clock (immune to 0-FPS idle frame skips!)
    const auto nowWall = std::chrono::steady_clock::now();
    const float wallDt = std::clamp(
        std::chrono::duration<float>(nowWall - lastToastTick_).count(), 0.0f, 1.0f);
    lastToastTick_ = nowWall;
    if (hpUi_.toastTimerSec > 0.0f) {
        hpUi_.toastTimerSec = std::max(0.0f, hpUi_.toastTimerSec - wallDt);
    }
    if (earUi_.toastTimerSec > 0.0f) {
        earUi_.toastTimerSec = std::max(0.0f, earUi_.toastTimerSec - wallDt);
    }
    if (wsUi_.toastTimerSec > 0.0f) {
        wsUi_.toastTimerSec = std::max(0.0f, wsUi_.toastTimerSec - wallDt);
    }
    if (wsUi_.postEditSyncSec > 0.0f) {
        wsUi_.postEditSyncSec = std::max(0.0f, wsUi_.postEditSyncSec - wallDt);
    }

    // Apply worker-discovered preference updates back to GUI config cleanly
    WorkerPrefSync prefSync{};
    if (audioCtrl_.consumePreferenceSync(prefSync)) {
        if (!prefSync.preferredVirtualId.empty()) config_.preferredVirtualSinkId = prefSync.preferredVirtualId;
        if (!prefSync.preferredPhysicalId.empty()) config_.preferredPhysicalOutputId = prefSync.preferredPhysicalId;
        config_.globalSpatialMode = prefSync.globalMode;
        if (prefSync.forceHeadphones) {
            config_.params.outputTarget = OutputTarget::Headphones;
            engine_.publishParams(config_.params);
        }
        if (prefSync.lastPhysicalSampleRate > 0) {
            const int cleanPrefSr = sanitizeBridgeSampleRate(prefSync.lastPhysicalSampleRate);
            if (cleanPrefSr != config_.lastPhysicalSampleRate) {
                config_.lastPhysicalSampleRate = cleanPrefSr;
            }
        }
        configDirty_ = true;
    }

    // STA-owned sample-rate handshake: MTA AudioControlWorker has ALREADY stopped WASAPI threads
    // and published pendingEngineSampleRate -> safely re-prepare engine_ on STA and confirm back!
    if (uiSnap_.pendingEngineSampleRate > 0) {
        const int pendingSr = sanitizeBridgeSampleRate(uiSnap_.pendingEngineSampleRate);
        if (pendingSr != lastConfirmedPendingSr_ || lastReadSnapVersion_ != lastConfirmedPendingSrVer_) {
            lastConfirmedPendingSr_ = pendingSr;
            lastConfirmedPendingSrVer_ = lastReadSnapVersion_;
            if (pendingSr != engine_.sampleRate()) {
                reprepareEngineForSampleRate(pendingSr);
            } else {
                audioCtrl_.confirmEngineSampleRateReady(pendingSr);
            }
        }
    } else {
        lastConfirmedPendingSr_ = 0;
    }

    // Safety watchdog: immediately abort hearing test if minimized, unplugged, or Home Theater!
    if (!windowVisible || uiSnap_.preferredPhysicalUnplugged ||
        config_.params.outputTarget != OutputTarget::Headphones ||
        activePage_ != AppPage::Hearing) {
        if (earUi_.wizardOpen || engine_.hearingTest().isActive()) {
            abortHearingTest();
        }
    }

    updateBlueGreenStateMachine();
    updateGamePresetStateMachine();
    // Poll deferred Native 5.1/7.1 OSD unconditionally (outside GamePreset memoization gate!)
    // so fresh post-entry session classification & 450 ms anonymous fallback never starve.
    if (!smokeTestMode_ && sceneOsd_.hasPendingNativeGreenOsd()) {
        std::wstring freshExe;
        classifyGreenSceneFromSessions(&freshExe);
        const auto osdRes = sceneOsd_.pollPendingNativeGreenOsd(
            appMonotonicMs(), lastReadSnapVersion_, uiSnap_.audioInitialized,
            config_.osdEnabled, config_.params.spatialEnabled, freshExe);
        if (osdRes.shouldShowToast) {
            const std::wstring sceneW = AudioDeviceManager::utf8ToWide(ConfigStore::sceneDisplayName(activeSceneSlot()));
            osd_.showToast(L"已识别原生多声道直通", sceneW + L"  |  原生 5.1/7.1 无损渲染", true, true);
        }
    }
    if (config_.params.workshopEnabled &&
        config_.params.pinnaProfileId != static_cast<int>(PinnaProfileId::ObrDefault) &&
        isPinna3OACapable(static_cast<PinnaProfileId>(
            std::clamp(config_.params.pinnaProfileId, 0, static_cast<int>(PinnaProfileId::Count) - 1)))) {
        const auto wsTel = engine_.readWorkshopTelemetryUi();
        VirtualRoom wsVr = wsTel.virtualRoom;
        float wsDist = clampListeningDistanceM(wsVr, wsTel.roomDistanceM);
        if (wsTel.activeRoom != earUi_.lastBuiltPinnaRoom ||
            wsVr != earUi_.lastBuiltPinnaVirtualRoom ||
            std::abs(wsDist - earUi_.lastBuiltPinnaDistanceM) >= 0.05f) {
            earUi_.lastBuiltPinnaRoom = wsTel.activeRoom;
            earUi_.lastBuiltPinnaVirtualRoom = wsVr;
            earUi_.lastBuiltPinnaDistanceM = wsDist;
            engine_.publishParams(config_.params);
        }
    }
    tickAutoEqOnlineStatus();

    // Drain worker-requested OSD toasts safely on the STA GUI thread that owns OsdWindow!
    std::deque<PendingWorkerOsd> toShow;
    audioCtrl_.drainPendingOsds(toShow);
    for (const auto& o : toShow) {
        if (config_.osdEnabled) osd_.showToast(o.title, o.subtitle, o.active, o.greenAccent);
    }

    // Auto-clear any stale "no loopback signal" warning as soon as live audio flows through the bridge!
    if (uiSnap_.audioInitialized && !uiSnap_.preflight.virtualSinkPassesAudio && audioCtrl_.isBridgeRunning() &&
        engine_.meters().inRmsDb.load(std::memory_order_relaxed) > -72.0f) {
        uiSnap_.preflight.virtualSinkPassesAudio = true;
        audioCtrl_.markActiveVirtualSinkSignalLive();
    }

    const auto now = std::chrono::steady_clock::now();
    const bool wantSessionPoll =
        (windowVisible && (activePage_ == AppPage::Soundstage || activePage_ == AppPage::AppsGlobal)) ||
        (config_.gameAutoPresetEnabled && (gamePresetResolver_.isEngaged() || lastGameDecision_.needsBackgroundSessionPoll));
    if (!smokeTestMode_ && wantSessionPoll &&
        uiSnap_.audioInitialized &&
        std::chrono::duration_cast<std::chrono::milliseconds>(now - lastSessionPoll_).count() > 2500) {
        audioCtrl_.requestSessionRefresh(/*coalesced=*/true);
        lastSessionPoll_ = now;
    }

    if (!smokeTestMode_ && configDirty_ && std::chrono::duration_cast<std::chrono::milliseconds>(now - lastConfigSave_).count() > 1500) {
        if (ConfigStore::save(config_)) {
            configDirty_ = false;
            lastConfigSave_ = now;
        }
    }
}

UiFrameFingerprint SpatialStageApp::computeUiFrameFingerprint() const noexcept {
    const auto& tel = audioCtrl_.telemetry();
    const auto& m = engine_.meters();
    UiFrameFingerprint fp{};
    fp.snapVersion = lastReadSnapVersion_;
    fp.bridgeState = tel.state.load(std::memory_order_relaxed);
    fp.captureCh = tel.captureChannels.load(std::memory_order_relaxed);
    fp.renderCh = tel.renderChannels.load(std::memory_order_relaxed);
    fp.activeSampleRate = tel.activeSampleRate.load(std::memory_order_relaxed);
    fp.renderRaw = tel.renderRawMode.load(std::memory_order_relaxed);
    fp.exclusiveActive = tel.exclusiveActive.load(std::memory_order_relaxed);
    fp.feedbackTripped = m.feedbackTripped.load(std::memory_order_relaxed);
    fp.activeNativeSurround = (m.activeNativeSurround.load(std::memory_order_relaxed) != 0);
    fp.activePinnaDiscrete = (m.activePinnaDiscrete.load(std::memory_order_relaxed) != 0);
    fp.activeCustom3OA = (m.activeCustom3OA.load(std::memory_order_relaxed) != 0);
    fp.isGreenMode = uiIsGreenMode_;
    fp.gameOverlayEngaged = gameOverlayEngaged_;
    fp.gameEqOverlayActive = gameEqOverlayActive_;
    fp.autoEqNetState = static_cast<int>(hpUi_.lastNetStatus.state);
    fp.autoEqProfileGen = hpUi_.lastNetStatus.completedProfileGen;
    fp.autoEqCatalogEpoch = autoEqStore_.catalogEpoch();
    fp.updateCheckStatus = static_cast<int>(updateChecker_.snapshot().status);
    fp.hasAnyToast = (hpUi_.toastTimerSec > 0.0f) || (earUi_.toastTimerSec > 0.0f) || (wsUi_.toastTimerSec > 0.0f);
    fp.openDeviceModal = openDeviceModal_;
    fp.openEarWizard = earUi_.openWizardRequested || earUi_.wizardOpen;
    fp.activePage = static_cast<int>(activePage_);
    fp.activeScene = static_cast<int>(activeSceneSlot());
    fp.roomProfile = static_cast<int>(config_.params.roomProfile);
    fp.virtualRoom = static_cast<int>(config_.params.virtualRoom);
    fp.listeningDistanceBits = eq_ui::canonFloatBits(config_.params.listeningDistanceM);
    fp.spatialEnabled = config_.params.spatialEnabled;
    fp.soundstageAdvOpen = soundstageAdvOpen_;
    fp.eqMasterBypass = config_.params.eqMasterBypass;
    fp.eqAutoLoudnessEnabled = config_.params.eqAutoLoudnessEnabled;
    fp.flavorUserPreampBits = eq_ui::canonFloatBits(config_.params.flavorUserPreampDb);
    fp.hpCalEqEnabled = config_.params.hpCalEqEnabled;
    fp.flavorEqEnabled = config_.params.flavorEqEnabled;
    fp.flavorProfileEpoch = config_.params.flavorProfileEpoch;
    fp.hpCalProfileEpoch = config_.params.hpCalProfileEpoch;
    fp.eqSubTab = eqSubTab_;
    fp.outputTarget = static_cast<int>(config_.params.outputTarget);
    fp.levelerStrength = static_cast<int>(config_.params.levelerStrength);
    fp.personalHearingEnabled = config_.params.personalHearingEnabled;
    fp.personalHearingEpoch = config_.params.personalHearingEpoch;
    fp.workshopPostEditSync = (wsUi_.postEditSyncSec > 0.0f);
    fp.workshopScriptCompiled = wsUi_.scriptCompiled;
    fp.developerModeEnabled = config_.developerModeEnabled;
    fp.devProtoEnabled = config_.devActiveIsProto;
    fp.devLabWindowOpen = devLabWindowOpen_;
    {
        auto mix64 = [](uint64_t& h, uint64_t v) noexcept { h ^= v; h *= 1099511628211ULL; };
        const auto& dpRef = config_.params;
        uint64_t h = 14695981039346656037ULL;
        mix64(h, config_.devActiveIsProto ? 1u : 0u);
        mix64(h, config_.devBaseSlot.isExactFactoryBaseline() ? 1u : 0u);
        mix64(h, dpRef.devProtoEnabled ? 1u : 0u);
        mix64(h, dpRef.devUseDirect14 ? 1u : 0u);
        mix64(h, static_cast<uint64_t>(dpRef.devRoomTailMode));
        mix64(h, static_cast<uint64_t>(dpRef.devAngleEqLoud));
        mix64(h, static_cast<uint64_t>(dpRef.devAngleEqBright));
        mix64(h, dpRef.devObrBright ? 1u : 0u);
        mix64(h, eq_ui::canonFloatBits(dpRef.devHeightAmount));
        mix64(h, eq_ui::canonFloatBits(dpRef.devDirLiftDb));
        mix64(h, eq_ui::canonFloatBits(dpRef.devGamma));
        mix64(h, dpRef.devSoftGs ? 1u : 0u);
        mix64(h, dpRef.devAutoEqLoud ? 1u : 0u);
        mix64(h, eq_ui::canonFloatBits(dpRef.stretchMaxDeg));
        mix64(h, static_cast<uint64_t>(dpRef.pinnaProfileId));
        fp.devLabParamsHash = h;
    }
    const auto devElig = computeDevProtoUiEligibility();
    fp.devLabEffectState = static_cast<int>(devElig.reason) |
                           ((devElig.direct14Eligible ? 1 : 0) << 4) |
                           ((devElig.direct14Active ? 1 : 0) << 5) |
                           ((devElig.roomTailActive ? 1 : 0) << 6) |
                           ((devElig.angleCalActive ? 1 : 0) << 7);
    return fp;
}

void SpatialStageApp::pushDevLabParams(bool saveToDisk) {
    ConfigStore::syncActiveDevSlotToParams(config_);
    if (config_.params.devProtoEnabled) {
        engine_.prepareDevPrototype();
    }
    engine_.publishParams(config_.params);
    if (smokeTestMode_) return;
    configDirty_ = true;
    if (saveToDisk) {
        if (ConfigStore::save(config_)) {
            configDirty_ = false;
            lastConfigSave_ = std::chrono::steady_clock::now();
        }
    }
}

DevProtoEligibility SpatialStageApp::computeDevProtoUiEligibility() const noexcept {
    const auto& p = config_.params;
    const bool hasVirtualSink = !(uiSnap_.audioInitialized && !uiSnap_.preflight.hasVirtualSink);
    const bool isNative = smokeForceGreen_ ||
                          (engine_.meters().activeNativeSurround.load(std::memory_order_relaxed) != 0) ||
                          (p.inputOverride == InputOverride::ForceNativeSurround);
    SpatialParams evalP = p;
    if (!evalP.workshopEnabled && activeSceneSlot() == SceneSlot::Workshop && !gameOverlayEngaged_) {
        evalP.workshopEnabled = true;
    }
    // Check non-3OA custom WAV pinna discrete fallback cleanly
    DevProtoEligibility e = evaluateDevProtoEligibility(evalP, isNative, hasVirtualSink);
    if (e.upmixEligible && evalP.pinnaProfileId != static_cast<int>(PinnaProfileId::ObrDefault)) {
        const auto curPinna = static_cast<PinnaProfileId>(
            std::clamp(evalP.pinnaProfileId, 0, static_cast<int>(PinnaProfileId::Count) - 1));
        if (!isPinna3OACapable(curPinna)) {
            e.upmixEligible = false;
            e.direct14Eligible = false;
            e.obrFlatEligible = false;
            e.angleCalEligible = false;
            e.direct14Active = false;
            e.roomTailActive = false;
            e.angleCalActive = false;
            e.upmixActive = false;
            e.reason = DevProtoReason::InactiveDiscrete;
        }
    }
    return e;
}

void SpatialStageApp::syncDevAbHotkey() {
    if (smokeTestMode_ || !hwnd_) return;
    const bool collidesMain =
        (config_.hotkeyModifiers == (MOD_WIN | MOD_ALT)) && (config_.hotkeyVk == 'N');
    if (config_.developerModeEnabled && !collidesMain) {
        if (!trayHotkey_.isDevAbHotkeyRegistered()) {
            trayHotkey_.registerDevAbHotkey(hwnd_);
        }
    } else {
        trayHotkey_.unregisterDevAbHotkey(hwnd_);
    }
}

void SpatialStageApp::onDevAbGlobalHotkey() {
    if (!config_.developerModeEnabled) return;
    setDevProtoEnabled(!config_.devActiveIsProto, /*showOsd=*/true, /*forceOsd=*/true);
}

void SpatialStageApp::toggleDeveloperMode(bool saveNow) {
    config_.developerModeEnabled = !config_.developerModeEnabled;
    if (config_.developerModeEnabled) {
        engine_.prepareDevPrototype();
    } else {
        devLabWindowOpen_ = false;
        devLabWindowFocused_ = false;
    }
    syncDevAbHotkey();
    if (smokeTestMode_) return;
    configDirty_ = true;
    if (saveNow) {
        if (ConfigStore::save(config_)) {
            configDirty_ = false;
            lastConfigSave_ = std::chrono::steady_clock::now();
        }
    }
}

void SpatialStageApp::setDevProtoEnabled(bool enable, bool showOsd, bool forceOsd) {
    if (config_.devActiveIsProto == enable) return;
    config_.devActiveIsProto = enable;
    pushDevLabParams(false);
    if (showOsd && (forceOsd || config_.osdEnabled) && !smokeTestMode_) {
        const auto elig = computeDevProtoUiEligibility();
        const auto& p = config_.params;
        const wchar_t* eqLTag = (p.devAngleEqLoud == 2) ? L" · 等响全平" : (p.devAngleEqLoud == 1 ? L" · 等响50%" : L"");
        const wchar_t* eqBTag = (p.devAngleEqBright == 1) ? L" · 等亮50%" : L"";
        if (enable) {
            wchar_t sub[256];
            if (elig.direct14Active) {
                const wchar_t* tailStr = (p.roomProfile == RoomProfile::Direct || p.devRoomTailMode == 0)
                    ? L"纯干"
                    : (p.devRoomTailMode == 1 ? L"物理吸声室"
                                              : (p.devObrBright ? L"原版亮墙" : L"自然尾音"));
                std::swprintf(sub, 256, L"14ch KU100 · %ls · %ls · 增益 +%.1f dB%ls%ls%ls",
                              tailStr,
                              p.devObrBright ? L"OBR提亮开" : L"OBR提亮关",
                              p.devDirLiftDb, eqLTag, eqBTag,
                              p.devAutoEqLoud ? L" · 等响" : L"");
            } else if (elig.upmixActive) {
                std::swprintf(sub, 256, L"OBR 3OA · %ls · 仰角 %.1f° · 增益 +%.1f dB · γ=%.2f%ls%ls%ls",
                              p.devObrBright ? L"提亮开" : L"提亮关",
                              p.devHeightAmount * 12.0f, p.devDirLiftDb, p.devGamma,
                              eqLTag, eqBTag,
                              p.devAutoEqLoud ? L" · 等响" : L"");
            } else {
                std::swprintf(sub, 256, L"已切至新版原型（当前播放模式暂未生效）");
            }
            osd_.showToast(elig.direct14Active ? L"新版 · 实验原型 (14ch)" : L"新版 · 实验原型 (OBR)",
                           sub, elig.upmixActive, /*greenAccent=*/true);
        } else {
            const bool baseFactory = config_.devBaseSlot.isExactFactoryBaseline();
            if (baseFactory) {
                osd_.showToast(L"旧版 · 现版基线 (OBR 原厂)",
                               elig.upmixEligible ? L"OBR 3OA 逐比特原厂 · 提亮开 · 仰角 0.0° · 0.0 dB"
                                                  : L"已切回旧版基线（当前播放模式暂未生效）",
                               elig.upmixEligible, /*greenAccent=*/false);
            } else {
                wchar_t sub[256];
                if (elig.upmixEligible) {
                    std::swprintf(sub, 256, L"OBR 3OA · %ls · 仰角 %.1f° · 增益 +%.1f dB · γ=%.2f%ls%ls%ls",
                                  p.devObrBright ? L"提亮开" : L"提亮关",
                                  p.devHeightAmount * 12.0f, p.devDirLiftDb, p.devGamma,
                                  eqLTag, eqBTag,
                                  p.devAutoEqLoud ? L" · 等响" : L"");
                } else {
                    std::swprintf(sub, 256, L"已切回现版基线已调配置（当前播放模式暂未生效）");
                }
                osd_.showToast(L"旧版 · 现版基线 (OBR 已调)", sub, elig.upmixEligible, /*greenAccent=*/false);
            }
        }
    }
}

void SpatialStageApp::resetDevLabToDefaults() {
    if (config_.devActiveIsProto) {
        config_.devProtoSlot = DevLabSlotConfig::factoryPrototype();
    } else {
        config_.devBaseSlot = DevLabSlotConfig::factoryBaseline();
    }
    config_.params.devAutoEqLoud = true;
    pushDevLabParams(true);
}

bool SpatialStageApp::hasActiveVisualMotion() const noexcept {
    // Future hook for live 3OA head-tracking yaw/pitch visualization: || headTracker_.isActive()
    if (isHearingTestActive()) return true;
    if (activePage_ == AppPage::Soundstage) {
        const bool missingVirtualSink = uiSnap_.audioInitialized && !uiSnap_.preflight.hasVirtualSink;
        const bool isWorkshop = !missingVirtualSink &&
                                (activeSceneSlot() == SceneSlot::Workshop) &&
                                config_.params.workshopEnabled &&
                                config_.params.spatialEnabled && !gameOverlayEngaged_;
        if (isWorkshop) {
            // True 0-FPS idle when system audio is silent!
            // Strictly NEVER gate on hoveredOrb; only animate on live audio, active orb drag, or brief post-edit sync!
            if (wsUi_.draggingOrb >= 0 || wsUi_.postEditSyncSec > 0.0f) return true;
            if (engine_.meters().inRmsDb.load(std::memory_order_relaxed) > -68.0f) return true;
        }
        if (earUi_.radarAuditionGlowSec > 0.0f) return true;
        if (domeHoverAxis_ != DomeDragAxis::None && domeHoverSec_ < 0.12f) return true;
        if (engine_.meters().outRmsDb.load(std::memory_order_relaxed) > -68.0f) return true;
        if (telDisp_.outPeakLEma > 0.005f || telDisp_.outPeakREma > 0.005f) return true;
        for (int s = 0; s < kRadarSectors; ++s) {
            if (telDisp_.radarEma[s] > 0.005f) return true;
        }
    }
    return false;
}

// =============================================================================
// ROOT FRAME RENDER
// =============================================================================
void SpatialStageApp::renderUi(float width, float height) {
    if (shutdownDone_) return;
    const auto nowTel = std::chrono::steady_clock::now();
    const float telDt = std::clamp(
        std::chrono::duration<float>(nowTel - lastTelTick_).count(), 0.001f, 0.25f);
    lastTelTick_ = nowTel;

    const auto& tel = audioCtrl_.telemetry();
    telDisp_.update(telDt,
                    tel.totalLatencyMs.load(std::memory_order_relaxed),
                    tel.dspCpuPct.load(std::memory_order_relaxed),
                    tel.drift.ppmOffset.load(std::memory_order_relaxed),
                    engine_.meters().outRmsDb.load(std::memory_order_relaxed),
                    engine_.meters());

    ImGui::SetNextWindowPos(ImVec2(0, 0));
    ImGui::SetNextWindowSize(ImVec2(width, height));
    const ImGuiWindowFlags flags = ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
                                   ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoCollapse |
                                   ImGuiWindowFlags_NoBringToFrontOnFocus |
                                   ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse;
    ImGui::Begin("##SpatialStageRoot", nullptr, flags);

    DrawAuroraBackground(ImGui::GetWindowDrawList(), ImVec2(0, 0), ImVec2(width, height));

    const bool missingVirtualSink = uiSnap_.audioInitialized && !uiSnap_.preflight.hasVirtualSink;
    if (missingVirtualSink && !smokeTestMode_ &&
        activePage_ != AppPage::Soundstage && activePage_ != AppPage::Settings) {
        abortHearingTest();
        commitPendingFlavorPreampEdit();
        commitPendingInspectorEdit();
        activePage_ = AppPage::Soundstage;
    }
    if (config_.params.outputTarget != OutputTarget::Headphones) {
        if (eqSubTab_ != 0) eqSubTab_ = 0;
        if (activePage_ == AppPage::Hearing) {
            abortHearingTest();
            if (config_.params.personalHearingAbBypass) {
                config_.params.personalHearingAbBypass = false;
                engine_.publishParams(config_.params);
            }
            activePage_ = AppPage::Equalizer;
        }
    }

    if (activePage_ != AppPage::Soundstage || missingVirtualSink || activeSceneSlot() == SceneSlot::Workshop) {
        soundstageAdvOpen_ = false;
    }

    // In-window Developer Mode hotkeys (evaluated before chrome draw for 0-frame redraw latency!)
    // Strictly guarded against text boxes, modals, popups, Hearing Test Wizard, and key auto-repeat.
    {
        const ImGuiIO& io = ImGui::GetIO();
        const bool hotkeysSafe = !io.WantTextInput &&
                                 !ImGui::IsAnyItemActive() &&
                                 !earUi_.wizardOpen &&
                                 !earUi_.openWizardRequested &&
                                 !openDeviceModal_ &&
                                 !ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId);
        if (hotkeysSafe) {
            if (io.KeyCtrl && io.KeyShift && !io.KeyAlt && !io.KeySuper &&
                ImGui::IsKeyPressed(ImGuiKey_D, false)) {
                toggleDeveloperMode(false);
            } else if (config_.developerModeEnabled &&
                       !io.KeyCtrl && !io.KeyAlt && !io.KeyShift && !io.KeySuper &&
                       ImGui::IsKeyPressed(ImGuiKey_F9, false)) {
                setDevProtoEnabled(!config_.devActiveIsProto, /*showOsd=*/true);
            }
        }
    }

    renderTopHeader();
    ImGui::SetCursorPos(ImVec2(0, dp(56.0f)));
    renderOutputModeRibbon();
    ImGui::SetCursorPos(ImVec2(0, dp(112.0f)));
    renderSlimBanners();

    const float footerH = dp(56.0f);
    const float bodyTopY = ImGui::GetCursorPosY();
    const float bodyH = std::max(dp(260.0f), height - bodyTopY - footerH);

    // Left 5-scene preset sidebar is ALWAYS present across all 5 orthogonal top tabs
    const float sbW = dp(180.0f);
    const float mainW = std::max(dp(480.0f), width - sbW);
    renderLeftPresetSidebar(sbW, bodyH);
    ImGui::SameLine(0, 0);

    switch (activePage_) {
        case AppPage::Soundstage:
            if (!missingVirtualSink && activeSceneSlot() == SceneSlot::Workshop) {
                renderPageWorkshop(mainW, bodyH);
            } else {
                renderPageSoundstage(mainW, bodyH);
            }
            break;
        case AppPage::Equalizer:  renderPageEqualizer(mainW, bodyH);  break;
        case AppPage::Hearing:    renderPageHearing(mainW, bodyH);    break;
        case AppPage::AppsGlobal: renderPageAppsGlobal(mainW, bodyH); break;
        case AppPage::Settings:   renderPageSettings(mainW, bodyH);   break;
        default:                  renderPageSoundstage(mainW, bodyH); break;
    }

    if (earUi_.radarAuditionGlowSec > 0.0f) {
        earUi_.radarAuditionGlowSec = std::max(0.0f, earUi_.radarAuditionGlowSec - ImGui::GetIO().DeltaTime);
        if (earUi_.radarAuditionGlowSec <= 0.0f) earUi_.lastRadarAuditionCh = -1;
    }

    ImGui::SetCursorPos(ImVec2(0, height - footerH));
    renderStatusFooter();
    renderDevicePickerModal();
    renderHearingTestWizardModal();

    ImGui::End();

    // Render floating Developer Prototype Lab strictly AFTER ##SpatialStageRoot ends (clean z-order & focus!).
    renderDeveloperLabWindow(width, height);
}

}  // namespace spatial
