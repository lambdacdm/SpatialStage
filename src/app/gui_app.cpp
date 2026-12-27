#include "app/gui_app.h"

#include <roapi.h>
#include <shellapi.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cwctype>
#include <filesystem>
#include <fstream>
#include <sstream>

#include "app/ui_typography.h"
#include "app/ui_widgets.h"
#include "imgui.h"

namespace spatial {

using namespace ui;

std::wstring SpatialStageApp::toLowerW(std::wstring s) {
    for (auto& c : s) c = static_cast<wchar_t>(std::towlower(c));
    return s;
}

bool SpatialStageApp::containsW(const std::vector<std::wstring>& vec, const std::wstring& exe) {
    const std::wstring low = toLowerW(exe);
    for (const auto& v : vec) {
        if (toLowerW(v) == low) return true;
    }
    return false;
}

void SpatialStageApp::toggleInWList(std::vector<std::wstring>& vec, const std::wstring& exe, bool enable) {
    const std::wstring low = toLowerW(exe);
    vec.erase(std::remove_if(vec.begin(), vec.end(),
                             [&](const std::wstring& s) { return toLowerW(s) == low; }),
              vec.end());
    if (enable) vec.push_back(low);
}

std::string SpatialStageApp::appVersionString() {
#ifdef SPATIALSTAGE_VERSION_STR
    return std::string("v") + SPATIALSTAGE_VERSION_STR;
#else
    return "v1.1.0";
#endif
}

SpatialStageApp::SpatialStageApp() : bridge_(engine_) {}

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
    engine_.prepare(48000);
    initWorkshopUi();
    initAutoEqUi();
    if (!config_.pinnaCustomWavPath.empty() && std::filesystem::exists(config_.pinnaCustomWavPath)) {
        const auto lr = engine_.discreteConvolverMut().loadCustomWavFromPath(config_.pinnaCustomWavPath);
        if (!lr.ok && config_.params.pinnaProfileId == static_cast<int>(PinnaProfileId::CustomWav)) {
            config_.params.pinnaProfileId = static_cast<int>(PinnaProfileId::ObrDefault);
        }
    } else if (config_.params.pinnaProfileId == static_cast<int>(PinnaProfileId::CustomWav)) {
        config_.params.pinnaProfileId = static_cast<int>(PinnaProfileId::ObrDefault);
    }
    if (config_.params.pinnaProfileId != static_cast<int>(PinnaProfileId::ObrDefault)) {
        rebuildActivePinnaSlot(false);
    }
    syncFlavorUiAfterSceneChange();
    engine_.publishParams(config_.params);

    // Seed per-game preset resolver & bridge latency profile from saved config (default Standard = 0 behavior change!)
    appStartTime_ = std::chrono::steady_clock::now();
    gamePresetResolver_.reset();
    for (const auto& rule : config_.gamePresetRules) {
        gamePresetResolver_.upsertRule(rule);
    }
    bridge_.setLatencyProfile(config_.bridgeLatencyProfile);

    // Seed worker config mirrors before spawning controlThread_
    wPreferredVirtualId_ = config_.preferredVirtualSinkId;
    wPreferredPhysicalId_ = config_.preferredPhysicalOutputId;
    wOutputTarget_ = config_.params.outputTarget;
    wAutoRouteApps_ = config_.autoRouteApps;
    wGameProfiles71_ = config_.gameProfiles71;
    wOsdEnabled_ = config_.osdEnabled;
    wStartInGlobalMode_ = config_.globalSpatialMode;

    // 2. Shell UI (STA thread ONLY!): OSD, Tray icon, Global Hotkey (skipped in isolated --smoke-test)
    if (!smokeTestMode_) {
        osd_.create(hInst_);
        trayHotkey_.createTray(hwnd_);
        trayHotkey_.updateTrayTooltip(config_.params.spatialEnabled,
                                      AudioDeviceManager::utf8ToWide(ConfigStore::sceneDisplayName(activeSceneSlot())));
        hotkeyConflict_ = !trayHotkey_.registerHotkey(hwnd_, config_.hotkeyModifiers, config_.hotkeyVk);
        updatePinnaHotkeyRegistration();

        // 3. Launch dedicated MTA Control Worker Thread (ALL CoreAudio/WASAPI/WinRT work runs here!)
        controlStop_.store(false, std::memory_order_release);
        controlThread_ = std::thread(&SpatialStageApp::controlWorkerMain, this);
        postControlTask([this]() { workerInitializeAudio(); });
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
    abortHearingTest();
    trayHotkey_.unregisterHotkey(hwnd_);
    trayHotkey_.unregisterPinnaHotkey(hwnd_);
    trayHotkey_.destroyTray();
    osd_.destroy();
}

void SpatialStageApp::shutdown() {
    if (shutdownDone_) return;
    shutdownDone_ = true;
    abortHearingTest();
    detachShellUi();
    updateChecker_.shutdown();
    autoEqStore_.shutdown();

    syncActiveParamsToCurrentScene();
    if (!smokeTestMode_ && configDirty_) {
        ConfigStore::save(config_);
        configDirty_ = false;
    }

    // Stop MTA Control Worker Thread cleanly AFTER HWND & Tray are already gone
    // -> explorer.exe can NEVER block waiting on our window during cleanup!
    controlStop_.store(true, std::memory_order_release);
    taskCv_.notify_all();
    if (controlThread_.joinable()) {
        controlThread_.join();
    }
}

void SpatialStageApp::postControlTask(std::function<void()> task) {
    if (controlStop_.load(std::memory_order_acquire)) return;
    {
        std::lock_guard<std::mutex> lk(taskMu_);
        taskQueue_.push_back(std::move(task));
    }
    taskCv_.notify_one();
}

void SpatialStageApp::enqueueOsdFromWorker(const std::wstring& title, const std::wstring& subtitle, bool active) {
    if (!wOsdEnabled_) return;
    {
        std::lock_guard<std::mutex> lk(osdMu_);
        pendingOsds_.push_back({title, subtitle, active});
    }
    if (hwnd_ && !smokeTestMode_ && !shellDetached_ &&
        !uiWakePosted_.exchange(true, std::memory_order_acq_rel)) {
        PostMessageW(hwnd_, WM_SPATIAL_UI_WAKE, 0, 0);
    }
}

void SpatialStageApp::publishSnapshotFromWorker() {
    {
        std::lock_guard<std::mutex> lk(snapMu_);
        sharedSnap_.endpoints = wEndpoints_;
        sharedSnap_.preflight = wPreflight_;
        sharedSnap_.sessions = wSessions_;
        sharedSnap_.installedGames = wInstalledGames_;
        sharedSnap_.activeVirtualId = wActiveVirtualId_;
        sharedSnap_.activePhysicalId = wActivePhysicalId_;
        sharedSnap_.globalModeRunning = wGlobalModeRunning_;
        sharedSnap_.preferredPhysicalUnplugged = wPreferredPhysicalUnplugged_;
        sharedSnap_.audioInitialized = wAudioInitialized_;
        sharedSnap_.probingDevices = wProbingDevices_;
        sharedSnap_.preInstallSnapValid = wPreInstallSnap_.valid;
        sharedSnap_.routerPolicyDegraded = router_.isPolicyDegraded();
        sharedSnap_.routerPolicyReason = router_.policyDegradedReason();
        sharedSnap_.statusToastMsg = wStatusToastMsg_;
    }
    snapVersion_.fetch_add(1, std::memory_order_release);
    if (hwnd_ && !smokeTestMode_ && !shellDetached_ &&
        !uiWakePosted_.exchange(true, std::memory_order_acq_rel)) {
        PostMessageW(hwnd_, WM_SPATIAL_UI_WAKE, 0, 0);
    }
}

// =============================================================================
// BACKGROUND MTA CONTROL WORKER THREAD (ZERO BLOCKING ON STA GUI THREAD!)
// =============================================================================
void SpatialStageApp::controlWorkerMain() {
    HRESULT hrRo = RoInitialize(RO_INIT_MULTITHREADED);

    while (true) {
        std::function<void()> task;
        bool handleDevices = false;
        bool handleSessions = false;

        {
            std::unique_lock<std::mutex> lk(taskMu_);
            taskCv_.wait_for(lk, std::chrono::milliseconds(150), [&]() {
                return controlStop_.load(std::memory_order_acquire) ||
                       !taskQueue_.empty() ||
                       devicesDirty_.load(std::memory_order_acquire) ||
                       sessionsDirty_.load(std::memory_order_acquire);
            });

            if (controlStop_.load(std::memory_order_acquire)) break;

            if (!taskQueue_.empty()) {
                task = std::move(taskQueue_.front());
                taskQueue_.pop_front();
            } else {
                handleDevices = devicesDirty_.exchange(false, std::memory_order_acq_rel);
                handleSessions = sessionsDirty_.exchange(false, std::memory_order_acq_rel);
            }
        }

        if (task) {
            task();
            continue;
        }
        if (handleDevices) {
            std::vector<std::pair<std::wstring, int>> devBatch;
            {
                std::lock_guard<std::mutex> lk(pendingDevEventsMu_);
                devBatch.swap(pendingDevEvents_);
            }
            bool needRefresh = devBatch.empty(); // e.g. power resume sets devicesDirty_ directly
            const auto now = std::chrono::steady_clock::now();
            for (const auto& ev : devBatch) {
                if (ev.second == 2 && now < wSuppressSelfDefaultUntil_) continue;
                if (ev.second == 2 && wGlobalModeRunning_ && ev.first == wActiveVirtualId_) continue;
                needRefresh = true;
                break;
            }
            if (needRefresh) {
                workerRefreshEndpoints(true, false);
            }
        }
        if (handleSessions) {
            std::vector<std::pair<uint32_t, std::wstring>> batch;
            {
                std::lock_guard<std::mutex> lk(pendingSessionsMu_);
                batch.swap(pendingNewSessions_);
            }
            for (const auto& item : batch) {
                workerHandleNewSession(item.first, item.second);
            }
            workerRefreshSessions();
        }
    }

    workerShutdownAudio();
    if (SUCCEEDED(hrRo)) RoUninitialize();
}

void SpatialStageApp::workerInitializeAudio() {
    wProbingDevices_ = true;
    publishSnapshotFromWorker();

    wEndpoints_ = AudioDeviceManager::enumerateRenderEndpoints();
    std::vector<std::wstring> allVirtualIds;
    for (const auto& ep : wEndpoints_) {
        if (ep.isVirtualSink) allVirtualIds.push_back(ep.id);
    }
    router_.initialize(allVirtualIds);

    workerRefreshEndpoints(true, false);

    // Automatically snapshot user's current default playback & microphone devices when no virtual sink is found,
    // so after VB-Cable installs (and hijacks Windows defaults), one click on "安装后刷新检测" restores them!
    if (!wPreflight_.hasVirtualSink && !wPreInstallSnap_.valid) {
        wPreInstallSnap_ = AudioDeviceManager::captureDefaultSnapshot();
    }

    wInstalledGames_ = ProcessSentinel::discoverInstalledGames();
    for (auto& g : wInstalledGames_) {
        g.autoRoute71 = containsW(wGameProfiles71_, g.exeName);
    }
    workerRefreshSessions();

    if (!smokeTestMode_) {
        if (wStartInGlobalMode_ && wPreflight_.hasVirtualSink && wPreflight_.virtualSinkPassesAudio) {
            workerSetGlobalSpatialMode(true, false);
        } else {
            workerAutoRouteMatchingSessions();
        }
    }

    sentinel_.startSessionNotifications([this](uint32_t pid, const std::wstring& exe) {
        {
            std::lock_guard<std::mutex> lk(pendingSessionsMu_);
            pendingNewSessions_.emplace_back(pid, exe);
        }
        sessionsDirty_.store(true, std::memory_order_release);
        taskCv_.notify_one();
    });

    devMgr_.startHotplugMonitor([this](const std::wstring& id, int ev) {
        onDeviceEvent(id, ev);
    });

    wAudioInitialized_ = true;
    wProbingDevices_ = false;
    publishSnapshotFromWorker();
}

void SpatialStageApp::workerShutdownAudio() {
    devMgr_.stopHotplugMonitor();
    sentinel_.stopSessionNotifications();
    if (wGlobalModeRunning_) {
        workerSetGlobalSpatialMode(false, false);
    }
    devMgr_.stopVolumeMirror();
    bridge_.stop();
    router_.shutdown();
}

void SpatialStageApp::workerRefreshEndpoints(bool restartBridgeIfChanged, bool probeAllVirtualSinks) {
    wProbingDevices_ = true;
    publishSnapshotFromWorker();

    wEndpoints_ = AudioDeviceManager::enumerateRenderEndpoints();

    auto findById = [&](const std::wstring& id) -> AudioEndpointInfo* {
        for (auto& ep : wEndpoints_) {
            if (ep.id == id) return &ep;
        }
        return nullptr;
    };

    if (probeAllVirtualSinks) {
        for (auto& ep : wEndpoints_) {
            if (ep.isVirtualSink) {
                bool passes = false, postVol = false;
                AudioDeviceManager::probeVirtualSinkLoopback(ep.id, &passes, &postVol);
                ep.loopbackProbed = true;
                ep.loopbackVerified = passes;
                ep.loopbackIsPostVolume = postVol;
            }
        }
    }

    // Validate preferred virtual sink with loopback audio self-test (auto-rejects closed VBMatrix!)
    std::wstring nextVirt = wPreferredVirtualId_;
    bool virtHealthy = false;
    if (!nextVirt.empty()) {
        if (auto* ep = findById(nextVirt)) {
            if (ep->isVirtualSink) {
                if (!ep->loopbackProbed) {
                    bool passes = false, postVol = false;
                    AudioDeviceManager::probeVirtualSinkLoopback(ep->id, &passes, &postVol);
                    ep->loopbackProbed = true;
                    ep->loopbackVerified = passes;
                    ep->loopbackIsPostVolume = postVol;
                }
                virtHealthy = ep->loopbackVerified;
            }
        }
    }
    if (!virtHealthy && !probeAllVirtualSinks) {
        std::wstring chosen = AudioDeviceManager::chooseBestVirtualSink(wEndpoints_);
        if (!chosen.empty()) {
            const auto* chosenEp = findById(chosen);
            const bool chosenVerified = (chosenEp && chosenEp->loopbackVerified);
            // Only replace the user's saved virtual sink if the candidate actually passes loopback
            // (or if the saved sink no longer exists at all).
            if (chosenVerified || nextVirt.empty() || !findById(nextVirt)) {
                nextVirt = chosen;
                wPreferredVirtualId_ = chosen;
            }
        }
    }

    // Resolve Physical Output (hot-plug lock!)
    std::wstring nextPhys = wPreferredPhysicalId_;
    wPreferredPhysicalUnplugged_ = false;
    if (!nextPhys.empty()) {
        const auto* ep = findById(nextPhys);
        if (!ep || ep->isVirtualSink) {
            if (!wActivePhysicalId_.empty() && wActivePhysicalId_ == nextPhys) {
                wPreferredPhysicalUnplugged_ = true;
                if (wGlobalModeRunning_) workerSetGlobalSpatialMode(false, true);
                bridge_.pauseForUnplug();
                wPreflight_ = AudioDeviceManager::runPreflightAudit(wEndpoints_, nextVirt, nextPhys);
                wProbingDevices_ = false;
                publishSnapshotFromWorker();
                return;
            }
            nextPhys = AudioDeviceManager::chooseBestPhysicalOutput(wEndpoints_);
            if (!nextPhys.empty()) wPreferredPhysicalId_ = nextPhys;
        }
    } else {
        nextPhys = AudioDeviceManager::chooseBestPhysicalOutput(wEndpoints_);
        if (!nextPhys.empty()) wPreferredPhysicalId_ = nextPhys;
    }

    bool forceHp = false;
    if (const auto* physEp = findById(nextPhys); physEp && physEp->channels < 6 && wOutputTarget_ != OutputTarget::Headphones) {
        wOutputTarget_ = OutputTarget::Headphones;
        forceHp = true;
    }

    wPreflight_ = AudioDeviceManager::runPreflightAudit(wEndpoints_, nextVirt, nextPhys);

    const bool changed = (nextVirt != wActiveVirtualId_) || (nextPhys != wActivePhysicalId_) || !bridge_.isRunning();
    if (restartBridgeIfChanged && changed && !nextVirt.empty() && !nextPhys.empty()) {
        if (nextVirt != wActiveVirtualId_ && !wActiveVirtualId_.empty()) {
            if (wGlobalModeRunning_) {
                wSuppressSelfDefaultUntil_ = std::chrono::steady_clock::now() + std::chrono::milliseconds(1500);
                AudioDeviceManager::setDefaultRenderEndpoint(nextVirt);
            } else {
                router_.rerouteAllTo(nextVirt);
            }
        }
        wActiveVirtualId_ = nextVirt;
        wActivePhysicalId_ = nextPhys;

        if (!wGlobalModeRunning_ || wPreflight_.virtualSinkIsPostVolume) {
            AudioDeviceManager::ensureSinkUnityVolume(wActiveVirtualId_);
        }
        bridge_.start(wActiveVirtualId_, wActivePhysicalId_, wOutputTarget_);
        if (wGlobalModeRunning_ && !wPreflight_.virtualSinkIsPostVolume) {
            devMgr_.startVolumeMirror(wActiveVirtualId_, wActivePhysicalId_);
        }
    }

    {
        std::lock_guard<std::mutex> lk(prefSyncMu_);
        syncedVirtualId_ = wPreferredVirtualId_;
        syncedPhysicalId_ = wPreferredPhysicalId_;
        // During initial startup (before workerSetGlobalSpatialMode runs), preserve saved globalSpatialMode!
        syncedGlobalMode_ = wAudioInitialized_ ? wGlobalModeRunning_ : wStartInGlobalMode_;
        syncedForceHeadphones_ = forceHp;
        prefSyncDirty_ = true;
    }

    wProbingDevices_ = false;
    publishSnapshotFromWorker();
}

void SpatialStageApp::workerRefreshSessions() {
    wSessions_ = sentinel_.enumerateSessions(wActiveVirtualId_, wGameProfiles71_);
    if (!wGlobalModeRunning_ && !wActiveVirtualId_.empty()) {
        AppRouter::PolicyScope policyScope(router_);
        for (auto& s : wSessions_) {
            bool anyPersisted = false;
            for (uint32_t pid : s.allPids) {
                if (router_.isProcessRoutedTo(pid, wActiveVirtualId_)) {
                    anyPersisted = true;
                    break;
                }
            }
            s.isRoutedToVirtual = anyPersisted;
        }
    } else {
        for (auto& s : wSessions_) {
            s.isRoutedToVirtual = false;
        }
    }
    sessionPollQueued_.store(false, std::memory_order_release);
    publishSnapshotFromWorker();
}

void SpatialStageApp::workerPinExcludedAppsForGlobalMode() {
    if (!wGlobalModeRunning_ || wActivePhysicalId_.empty()) return;
    AppRouter::PolicyScope policyScope(router_);
    for (const auto& s : wSessions_) {
        if (s.isVoiceExcluded) {
            router_.routeProcessGroup(s.allPids, s.exeName, wActivePhysicalId_, false);
        }
    }
}

void SpatialStageApp::workerAutoRouteMatchingSessions() {
    if (wActiveVirtualId_.empty() || wGlobalModeRunning_) return;
    {
        AppRouter::PolicyScope policyScope(router_);
        for (const auto& s : wSessions_) {
            if (s.isVoiceExcluded || s.isRoutedToVirtual) continue;
            const bool isAutoApp = containsW(wAutoRouteApps_, s.exeName);
            const bool isGame71  = containsW(wGameProfiles71_, s.exeName);
            if (isAutoApp || isGame71) {
                router_.routeProcessGroup(s.allPids, s.exeName, wActiveVirtualId_, isGame71);
            }
        }
    }
    workerRefreshSessions();
}

void SpatialStageApp::workerHandleNewSession(uint32_t pid, const std::wstring& exeHint) {
    if (wActiveVirtualId_.empty()) return;
    std::wstring exeName = exeHint.empty() ? ProcessSentinel::resolveExeNameForPid(pid) : exeHint;
    if (exeName.empty()) return;

    if (wGlobalModeRunning_) {
        if (ProcessSentinel::isVoiceExcludedExe(exeName) && !wActivePhysicalId_.empty()) {
            router_.routeProcess(pid, exeName, wActivePhysicalId_, false);
        }
        return;
    }
    if (ProcessSentinel::isVoiceExcludedExe(exeName)) return;
    const bool isAutoApp = containsW(wAutoRouteApps_, exeName);
    const bool isGame71  = containsW(wGameProfiles71_, exeName);
    if (isAutoApp || isGame71) {
        router_.routeProcess(pid, exeName, wActiveVirtualId_, isGame71);
        if (isGame71) {
            enqueueOsdFromWorker(L"游戏 7.1 通道已自动接入",
                                 exeName + L"  ·  原生多声道零延迟直通", true);
        }
    }
}

bool SpatialStageApp::workerSetGlobalSpatialMode(bool enable, bool showOsd) {
    if (enable) {
        if (!wActiveVirtualId_.empty() && !wPreflight_.virtualSinkPassesAudio) {
            // Re-verify live signal or re-probe on demand (handles virtual router started after app launch!)
            bool passes = (bridge_.isRunning() &&
                           engine_.meters().inRmsDb.load(std::memory_order_relaxed) > -72.0f);
            bool postVol = wPreflight_.virtualSinkIsPostVolume;
            if (!passes) {
                AudioDeviceManager::probeVirtualSinkLoopback(wActiveVirtualId_, &passes, &postVol);
            }
            if (passes) {
                wPreflight_.virtualSinkPassesAudio = true;
                wPreflight_.virtualSinkIsPostVolume = postVol;
                for (auto& ep : wEndpoints_) {
                    if (ep.id == wActiveVirtualId_) {
                        ep.loopbackProbed = true;
                        ep.loopbackVerified = true;
                        ep.loopbackIsPostVolume = postVol;
                    }
                }
                publishSnapshotFromWorker();
            }
        }
        if (wActiveVirtualId_.empty() || wActivePhysicalId_.empty() || !wPreflight_.virtualSinkPassesAudio) {
            wStatusToastMsg_ = "当前虚拟通道无回环信号，请先在设备列表中选择有效虚拟通道。";
            publishSnapshotFromWorker();
            return false;
        }
        if (wGlobalModeRunning_) return true;

        std::wstring origC, origM;
        AudioDeviceManager::getDefaultRenderEndpoints(origC, origM);
        auto isVirtId = [&](const std::wstring& id) {
            for (const auto& ep : wEndpoints_) if (ep.id == id) return ep.isVirtualSink;
            return false;
        };
        if (origC.empty() || isVirtId(origC)) origC = wActivePhysicalId_;
        if (origM.empty() || isVirtId(origM)) origM = wActivePhysicalId_;

        wGlobalOrigConsoleId_ = origC;
        wGlobalOrigMultiId_ = origM;

        router_.unrouteAll(true);
        router_.setGlobalModeWatchdogState(true, wGlobalOrigConsoleId_, wGlobalOrigMultiId_);

        workerRefreshSessions();
        wGlobalModeRunning_ = true;
        workerPinExcludedAppsForGlobalMode();

        if (!wPreflight_.virtualSinkIsPostVolume) {
            devMgr_.startVolumeMirror(wActiveVirtualId_, wActivePhysicalId_);
        }

        wSuppressSelfDefaultUntil_ = std::chrono::steady_clock::now() + std::chrono::milliseconds(1500);
        if (!AudioDeviceManager::setDefaultRenderEndpoint(wActiveVirtualId_)) {
            devMgr_.stopVolumeMirror();
            router_.setGlobalModeWatchdogState(false, L"", L"");
            wGlobalModeRunning_ = false;
            publishSnapshotFromWorker();
            return false;
        }

        {
            std::lock_guard<std::mutex> lk(prefSyncMu_);
            syncedVirtualId_ = wPreferredVirtualId_;
            syncedPhysicalId_ = wPreferredPhysicalId_;
            syncedGlobalMode_ = true;
            prefSyncDirty_ = true;
        }
        workerRefreshSessions();
        if (showOsd) {
            enqueueOsdFromWorker(L"全局空间环绕已开启", L"所有音乐/视频/游戏自动接入 · 通话与专业音频软件直通保护", true);
        }
        return true;
    } else {
        if (!wGlobalModeRunning_) return true;
        devMgr_.stopVolumeMirror();
        wSuppressSelfDefaultUntil_ = std::chrono::steady_clock::now() + std::chrono::milliseconds(1500);

        const std::wstring restoreId = !wGlobalOrigConsoleId_.empty() ? wGlobalOrigConsoleId_ : wActivePhysicalId_;
        if (!restoreId.empty()) {
            AudioDeviceManager::setDefaultRenderEndpoint(restoreId);
        }
        router_.unrouteAll(true);
        router_.setGlobalModeWatchdogState(false, L"", L"");
        wGlobalModeRunning_ = false;

        {
            std::lock_guard<std::mutex> lk(prefSyncMu_);
            syncedVirtualId_ = wPreferredVirtualId_;
            syncedPhysicalId_ = wPreferredPhysicalId_;
            syncedGlobalMode_ = false;
            prefSyncDirty_ = true;
        }
        workerRefreshSessions();
        if (showOsd) {
            enqueueOsdFromWorker(L"全局空间环绕已关闭", L"已还原系统默认音频输出设备", false);
        }
        return true;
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
}

void SpatialStageApp::syncActiveParamsToCurrentScene() noexcept {
    // Always persist headphone calibration to active SceneSlot (or all 5 scenes when "应用于所有声场预设" is ON)
    if (config_.hpCalApplyAllScenes) {
        ConfigStore::mirrorLiveHeadphoneToAllScenes(config_);
    } else {
        ConfigStore::captureHeadphoneConfig(
            config_.sceneHeadphones[static_cast<size_t>(activeSceneSlot())], config_);
    }

    // Non-destructive overlay contract (Red Team #3 F3): while a game preset overlay is active,
    // record user tweaks to the per-game memory instead of corrupting global Blue/Green SceneProfiles!
    if (gameOverlayEngaged_ && !lastGameDecision_.sceneOverriddenByUser && !lastGameDecision_.activeGameKey.empty()) {
        GameAcousticProfile cur{};
        cur.roomProfile = static_cast<int>(config_.params.roomProfile);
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
        // Preserve active scene's saved flavorEq while a non-destructive game EQ overlay is running
        const SceneProfile savedFlavor = activeSceneProfile();
        ConfigStore::captureSceneProfile(activeSceneProfileMut(), config_.params);
        auto& dst = activeSceneProfileMut();
        dst.flavorEqEnabled = savedFlavor.flavorEqEnabled;
        dst.flavorPresetId = savedFlavor.flavorPresetId;
        dst.flavorManualModified = savedFlavor.flavorManualModified;
        dst.flavorPeqCount = savedFlavor.flavorPeqCount;
        dst.flavorUserPreampDb = savedFlavor.flavorUserPreampDb;
        dst.flavorPeq = savedFlavor.flavorPeq;
        return;
    }
    ConfigStore::captureSceneProfile(activeSceneProfileMut(), config_.params);
}

void SpatialStageApp::pushParamsAndSave(bool saveToDisk) {
    syncActiveParamsToCurrentScene();
    if (config_.params.pinnaProfileId != static_cast<int>(PinnaProfileId::ObrDefault) &&
        earUi_.pinnaMetrics.isDryHrir && config_.params.pinnaEarlyRefEnabled &&
        config_.params.roomProfile != earUi_.lastBuiltPinnaRoom) {
        rebuildActivePinnaSlot(false);
    }
    engine_.publishParams(config_.params);
    if (smokeTestMode_) return; // Hard isolation: smoke tests NEVER dirty or overwrite user config.ini!
    configDirty_ = true;
    if (saveToDisk) {
        ConfigStore::save(config_);
        configDirty_ = false;
        lastConfigSave_ = std::chrono::steady_clock::now();
    }
}

void SpatialStageApp::abortHearingTest() noexcept {
    engine_.hearingTestMut().stopImmediate();
    earUi_.auditionPreviewOn = false;
    earUi_.wizardOpen = false;
    earUi_.openWizardRequested = false;
    earUi_.wizardEarInterlude = false;
    earUi_.wizardInterludeGuardSec = 0.0f;
    earUi_.wizardBandGuardSec = 0.0f;
}

void SpatialStageApp::smokeForceGreenMode() noexcept {
    if (!smokeTestMode_) return;
    smokeForceGreen_ = true;
    uiIsGreenMode_ = true;
    applyActiveSceneToParams();
    syncFlavorUiAfterSceneChange();
    syncHeadphoneUiAfterSceneChange();
    engine_.publishParams(config_.params);
}

void SpatialStageApp::updatePinnaHotkeyRegistration() {
    if (smokeTestMode_ || !hwnd_) return;
    trayHotkey_.unregisterPinnaHotkey(hwnd_);
    pinnaHotkeyConflict_ = false;
    if (!config_.pinnaHotkeyEnabled) return;
    if (config_.pinnaHotkeyModifiers == config_.hotkeyModifiers &&
        config_.pinnaHotkeyVk == config_.hotkeyVk) {
        pinnaHotkeyConflict_ = true;
        return;
    }
    pinnaHotkeyConflict_ = !trayHotkey_.registerPinnaHotkey(
        hwnd_, config_.pinnaHotkeyModifiers, config_.pinnaHotkeyVk);
}

void SpatialStageApp::cyclePinnaProfileHotkey(bool showOsd) {
    const bool hasCustom = engine_.discreteConvolver().hasCustomWav();
    const int count = hasCustom ? 5 : 4;
    const int cur = std::clamp(config_.params.pinnaProfileId, 0, count - 1);
    const int next = (cur + 1) % count;
    const auto nextId = static_cast<PinnaProfileId>(next);
    applyPinnaSelection(nextId, true, true);

    if (showOsd && config_.osdEnabled) {
        std::string shortName = (nextId == PinnaProfileId::CustomWav && !config_.pinnaCustomWavName.empty())
                                    ? config_.pinnaCustomWavName
                                    : std::string(Discrete71Convolver::profileShortName(nextId));
        const std::wstring nameW = AudioDeviceManager::utf8ToWide(shortName);
        wchar_t sub[160];
        swprintf_s(sub, L"%ls  (%d/%d)", nameW.c_str(), next + 1, count);
        osd_.showToast(L"耳模已热切", sub, true);
    }
}

void SpatialStageApp::syncFlavorUiAfterSceneChange() noexcept {
    ui::FormatPreampText(config_.params.flavorUserPreampDb, flavorPreampBuf_, sizeof(flavorPreampBuf_));
    flavorPreampInputActive_ = false;
    ++flavorPreampEpoch_;
    proQ_.sumCacheValid = false;
    proQ_.focusCacheValid = false;
    proQ_.activeField = -1;
    proQ_.activeBand = -1;
    ++proQ_.inspectorEpoch;
    if (proQ_.selectedBand >= config_.params.flavorPeqCount) {
        proQ_.selectedBand = std::max(0, config_.params.flavorPeqCount - 1);
    }
}

void SpatialStageApp::commitPendingFlavorPreampEdit() {
    if (flavorPreampInputActive_) {
        float v = config_.params.flavorUserPreampDb;
        if (ui::ParsePreampInputText(flavorPreampBuf_, -12.0f, 12.0f, v) &&
            std::abs(v - config_.params.flavorUserPreampDb) > 0.01f) {
            config_.params.flavorUserPreampDb = v;
            ++config_.params.flavorProfileEpoch;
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
                swprintf_s(sub, L"%ls  |  虚拟 2.0 音箱", sceneW.c_str());
            } else if (config_.params.engineMode == EngineMode::WideStage71OBR ||
                       config_.params.engineMode == EngineMode::EaryRef) {
                swprintf_s(sub, L"%ls  |  %.0f° 虚拟 7.1 环绕", sceneW.c_str(), config_.params.stretchMaxDeg);
            } else {
                swprintf_s(sub, L"%ls  |  %.0f° 全景空间声场", sceneW.c_str(), config_.params.stretchMaxDeg);
            }
            osd_.showToast(L"空间环绕声已启用", sub, true);
        } else {
            const bool hpBound = !config_.hpCalSelectedKey.empty() || config_.hpCalCustomMode;
            const bool eqActive = config_.params.hpCalEqEnabled &&
                                  (config_.params.hpCalPeqCount > 0 || std::abs(config_.params.hpCalUserPreampDb) > 0.01f) &&
                                  !(config_.params.outputTarget != OutputTarget::Headphones && config_.params.hpCalBypassInHomeTheater) &&
                                  !(config_.params.hpCalBypassInHomeTheater && config_.params.hpCalOnlyWhenSpatialOn);
            osd_.showToast(L"空间环绕声已关闭",
                           eqActive ? (hpBound ? L"已切换为原声立体声 · 耳机优化仍开启" : L"已切换为原声立体声 · 均衡器仍开启")
                                    : L"已切换为等响度原声立体声",
                           false);
        }
    }
}

void SpatialStageApp::selectScene(SceneSlot slot, bool isManual, bool showOsd) {
    // Commit any active Pro-Q Preamp / Node Inspector edits before switching scenes!
    commitPendingFlavorPreampEdit();
    commitPendingInspectorEdit();
    // Persist current slot before switching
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
        if (isManual) greenManualOverride_ = true;
    } else {
        config_.activeBlueScene = slot;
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
                       sceneW, config_.params.spatialEnabled);
    }
}

void SpatialStageApp::resetCurrentSceneToDefault() {
    const SceneSlot slot = activeSceneSlot();
    activeSceneProfileMut() = ConfigStore::defaultSceneProfile(uiIsGreenMode_, slot);
    if (slot == SceneSlot::Workshop) {
        resetWorkshopOrbOffsets();
        for (size_t i = 0; i < wsUi_.activeParams.size() && i < static_cast<size_t>(kMaxWorkshopParams); ++i) {
            config_.params.workshopParams[i] = wsUi_.activeParams[i].defaultVal;
            config_.workshopSavedParams[i]   = wsUi_.activeParams[i].defaultVal;
        }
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
            const std::wstring low = toLowerW(s.exeName);
            // Green-specific context rule: native 5.1/7.1 from browsers or Windows Media Player is almost always video/cinema!
            const bool greenCinemaOverride = s.isBrowser || (low == L"microsoft.media.player.exe");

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
    // Only fall back to general active sessions when Global Mode is running (never grab unrouted physical apps!)
    if (globalOn) {
        return pickFromList(/*virtualOnly=*/false, found);
    }
    return SceneSlot::Custom;
}

void SpatialStageApp::updateBlueGreenStateMachine() {
    if (smokeForceGreen_) return;
    const bool isNative = (engine_.meters().activeNativeSurround.load(std::memory_order_relaxed) != 0);
    const bool wantGreen = isNative && (config_.params.outputTarget == OutputTarget::Headphones);
    const auto now = std::chrono::steady_clock::now();

    if (wantGreen && !uiIsGreenMode_) {
        // Blue -> Green transition: persist Blue, classify active 5.1/7.1 app, load Green profile!
        syncActiveParamsToCurrentScene();
        uiIsGreenMode_ = true;

        std::wstring primaryExe;
        const SceneSlot detSlot = classifyGreenSceneFromSessions(&primaryExe);
        const bool sameAppResumed = !primaryExe.empty() && !lastGreenPrimaryExe_.empty() &&
                                    toLowerW(primaryExe) == toLowerW(lastGreenPrimaryExe_);
        if (!sameAppResumed) {
            greenManualOverride_ = false;
            config_.activeGreenScene = detSlot;
            if (!primaryExe.empty()) lastGreenPrimaryExe_ = primaryExe;
        }

        applyActiveSceneToParams();
        syncFlavorUiAfterSceneChange();
        syncHeadphoneUiAfterSceneChange();
        ++capsuleEpoch_;
        engine_.publishParams(config_.params);
        trayHotkey_.updateTrayTooltip(config_.params.spatialEnabled,
                                      AudioDeviceManager::utf8ToWide(ConfigStore::sceneDisplayName(activeSceneSlot())));

        // Immediately request fresh sessions & open a 2.5s re-classify grace window (solves 150ms detector race!)
        greenSnapVersionAtEnter_ = lastReadSnapVersion_;
        greenReclassifyUntil_ = now + std::chrono::milliseconds(2500);
        if (uiSnap_.audioInitialized && !sessionPollQueued_.load(std::memory_order_acquire)) {
            sessionPollQueued_.store(true, std::memory_order_release);
            postControlTask([this]() { workerRefreshSessions(); });
            lastSessionPoll_ = now;
        }
        return;
    }

    if (uiIsGreenMode_ && !wantGreen) {
        // Green -> Blue transition: persist Green, cleanly restore Blue plane!
        syncActiveParamsToCurrentScene();
        std::wstring exitingExe;
        classifyGreenSceneFromSessions(&exitingExe);
        if (!exitingExe.empty()) lastGreenPrimaryExe_ = exitingExe;

        uiIsGreenMode_ = false;
        applyActiveSceneToParams();
        syncFlavorUiAfterSceneChange();
        syncHeadphoneUiAfterSceneChange();
        ++capsuleEpoch_;
        engine_.publishParams(config_.params);
        configDirty_ = true;
        trayHotkey_.updateTrayTooltip(config_.params.spatialEnabled,
                                      AudioDeviceManager::utf8ToWide(ConfigStore::sceneDisplayName(activeSceneSlot())));
        return;
    }

    // Inside Green 2.5s grace window: re-classify once fresh session snapshot arrives (without clobbering profiles!)
    if (uiIsGreenMode_ && !greenManualOverride_ &&
        now < greenReclassifyUntil_ && lastReadSnapVersion_ != greenSnapVersionAtEnter_) {
        greenSnapVersionAtEnter_ = lastReadSnapVersion_;
        std::wstring primaryExe;
        const SceneSlot detSlot = classifyGreenSceneFromSessions(&primaryExe);
        if (!primaryExe.empty()) {
            lastGreenPrimaryExe_ = primaryExe;
            if (detSlot != config_.activeGreenScene) {
                config_.activeGreenScene = detSlot;
                applyActiveSceneToParams();
                syncFlavorUiAfterSceneChange();
                syncHeadphoneUiAfterSceneChange();
                ++capsuleEpoch_;
                engine_.publishParams(config_.params);
                trayHotkey_.updateTrayTooltip(config_.params.spatialEnabled,
                                              AudioDeviceManager::utf8ToWide(ConfigStore::sceneDisplayName(activeSceneSlot())));
            }
            if (detSlot != SceneSlot::Custom) {
                greenReclassifyUntil_ = now; // Concrete app matched; close grace window cleanly
            }
        }
    }
}

int64_t SpatialStageApp::appMonotonicMs() const noexcept {
    const auto now = std::chrono::steady_clock::now();
    return std::max<int64_t>(0, std::chrono::duration_cast<std::chrono::milliseconds>(now - appStartTime_).count());
}

void SpatialStageApp::applyGameAcousticOverlay(const GameAcousticProfile& prof, bool isNativeSurround) noexcept {
    config_.params.roomProfile = static_cast<RoomProfile>(std::clamp(prof.roomProfile, 0, 2));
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
}

void SpatialStageApp::applyBridgeLatencyProfile(BridgeLatencyProfile profile, bool isManual, bool saveToDisk) {
    if (isManual) {
        config_.bridgeLatencyProfile = profile;
        gamePresetResolver_.notifyUserManualLatencyChange(appMonotonicMs());
        gamePresetDirty_ = true;
        if (!smokeTestMode_) {
            configDirty_ = true;
            if (saveToDisk) {
                ConfigStore::save(config_);
                configDirty_ = false;
                lastConfigSave_ = std::chrono::steady_clock::now();
            }
        }
    }
    bridge_.setLatencyProfile(profile);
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
    const BridgeLatencyProfile curLat = bridge_.latencyProfile();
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
    if (!wasEngaged && dec.isEngaged) {
        gameEngagedPlaneWasGreen_ = uiIsGreenMode_;
    }
    lastGameDecision_ = dec;
    gameOverlayEngaged_ = dec.isEngaged && dec.acousticActive;

    // Enforce Voice-Exclusive Safety Gate even when manually using Exclusive outside of games!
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
    bridge_.setExclusiveAllowed(exclSafe);

    bool publishNeeded = false;
    if (dec.acousticChanged) {
        if (dec.acousticActive) {
            applyGameAcousticOverlay(dec.effectiveAcoustic, uiIsGreenMode_);
            ++capsuleEpoch_;
            publishNeeded = true;
        } else if (dec.shouldRestorePriorScene) {
            suppressGameSceneOverride_ = true;
            const auto targetSlot = static_cast<SceneSlot>(
                std::clamp(dec.restoreSceneSlot, 0, static_cast<int>(SceneSlot::Count) - 1));
            // Restore strictly to the plane recorded on entry (prevents Blue->Green->Exit 4s vs 20s plane bleed!)
            if (gameEngagedPlaneWasGreen_) config_.activeGreenScene = targetSlot;
            else                           config_.activeBlueScene = targetSlot;
            applyActiveSceneToParams();
            syncFlavorUiAfterSceneChange();
            syncHeadphoneUiAfterSceneChange();
            ++capsuleEpoch_;
            publishNeeded = true;
            suppressGameSceneOverride_ = false;
        }
    }

    // Non-destructive per-game EQ overlay (never touches Music scene or Headphone AutoEq!)
    if (!dec.isEngaged && !dec.shouldRestorePriorEq) {
        gameEqOverlayActive_ = false;
    }
    if (dec.gameEqChanged) {
        if (dec.isEngaged && dec.effectiveGameEqId > 0 && !dec.eqOverriddenByUser) {
            const auto gid = static_cast<EqPresetId>(
                std::clamp(dec.effectiveGameEqId, 0, static_cast<int>(EqPresetId::Count) - 1));
            eq_presets::applyPresetToPeq(gid, config_.params.flavorPeq, config_.params.flavorPeqCount);
            config_.params.flavorEqEnabled = true;
            config_.params.flavorUserPreampDb = 0.0f;
            ++config_.params.flavorProfileEpoch;
            gameEqOverlayActive_ = true;
            syncFlavorUiAfterSceneChange();
            publishNeeded = true;
        } else if (dec.shouldRestorePriorEq) {
            const auto& sp = activeSceneProfile();
            config_.params.flavorEqEnabled = sp.flavorEqEnabled;
            config_.params.flavorPeqCount = std::clamp(sp.flavorPeqCount, 0, kMaxCustomPeqBands);
            config_.params.flavorUserPreampDb = sp.flavorUserPreampDb;
            for (int i = 0; i < kMaxCustomPeqBands; ++i) {
                config_.params.flavorPeq[i] = sp.flavorPeq[static_cast<size_t>(i)];
            }
            ++config_.params.flavorProfileEpoch;
            gameEqOverlayActive_ = false;
            syncFlavorUiAfterSceneChange();
            publishNeeded = true;
        }
    }

    // Reconcile single-source-of-truth Workshop invariant across game engage/exit & mid-game Off rule flips
    const bool wantWorkshop = (activeSceneSlot() == SceneSlot::Workshop) && !gameOverlayEngaged_;
    if (config_.params.workshopEnabled != wantWorkshop) {
        config_.params.workshopEnabled = wantWorkshop;
        publishNeeded = true;
    }

    if (publishNeeded) {
        engine_.publishParams(config_.params);
    }

    if (dec.bridgeLatencyChanged) {
        bridge_.setLatencyProfile(dec.effectiveBridgeLatency);
    }

    if (config_.osdEnabled && dec.osdEvent != GameOsdEvent::None) {
        const std::wstring modeLabel =
            (dec.effectiveMode == GamePresetMode::CompetitiveFps) ? L"竞技 FPS · 低延迟定位" :
            (dec.effectiveMode == GamePresetMode::Immersive3A)    ? L"3A 沉浸 · 宽声场低延迟" :
            (dec.effectiveMode == GamePresetMode::Custom)         ? L"自定义游戏预设" : L"游戏预设";
        if (dec.osdEvent == GameOsdEvent::Engaged || dec.osdEvent == GameOsdEvent::SwitchedGame) {
            osd_.showToast(L"已自动切换游戏预设", dec.activeGameExe + L"  |  " + modeLabel, true);
        } else if (dec.osdEvent == GameOsdEvent::Restored) {
            const std::wstring sceneW = AudioDeviceManager::utf8ToWide(ConfigStore::sceneDisplayName(activeSceneSlot()));
            osd_.showToast(L"游戏已退出 · 已还原预设", sceneW, config_.params.spatialEnabled);
        } else if (dec.osdEvent == GameOsdEvent::ExclusiveDowngraded && !dec.blockingVoiceExe.empty()) {
            osd_.showToast(L"独占模式已自动回落共享低延迟",
                           L"保护语音直通：" + dec.blockingVoiceExe, true);
        }
    }
}

void SpatialStageApp::requestGlobalSpatialMode(bool enable, bool showOsd) {
    postControlTask([this, enable, showOsd]() {
        workerSetGlobalSpatialMode(enable, showOsd);
    });
}

void SpatialStageApp::onDeviceEvent(const std::wstring& deviceId, int eventType) {
    // STRICTLY LIGHTWEIGHT / ZERO-COM inside Windows IMMNotificationClient thread!
    // Worker thread filters self-default events on its own thread (zero cross-thread data race).
    {
        std::lock_guard<std::mutex> lk(pendingDevEventsMu_);
        pendingDevEvents_.emplace_back(deviceId, eventType);
    }
    devicesDirty_.store(true, std::memory_order_release);
    taskCv_.notify_one();
}

void SpatialStageApp::onPowerSuspend() {
    abortHearingTest();
    postControlTask([this]() { bridge_.pauseForUnplug(); });
}

void SpatialStageApp::onPowerResume() {
    devicesDirty_.store(true, std::memory_order_release);
    sessionsDirty_.store(true, std::memory_order_release);
    postControlTask([this]() { bridge_.requestReconnect(); });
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
        case kTrayCmdScene0: selectScene(SceneSlot::Music,  true, true); break;
        case kTrayCmdScene1: selectScene(SceneSlot::Movie,  true, true); break;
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
    uiWakePosted_.store(false, std::memory_order_release);

    const uint64_t ver = snapVersion_.load(std::memory_order_acquire);
    if (ver != lastReadSnapVersion_) {
        std::lock_guard<std::mutex> lk(snapMu_);
        uiSnap_ = sharedSnap_;
        lastReadSnapVersion_ = ver;
    }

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

    // Apply worker-discovered preference updates back to GUI config cleanly
    {
        std::lock_guard<std::mutex> lk(prefSyncMu_);
        if (prefSyncDirty_) {
            if (!syncedVirtualId_.empty()) config_.preferredVirtualSinkId = syncedVirtualId_;
            if (!syncedPhysicalId_.empty()) config_.preferredPhysicalOutputId = syncedPhysicalId_;
            config_.globalSpatialMode = syncedGlobalMode_;
            if (syncedForceHeadphones_) {
                config_.params.outputTarget = OutputTarget::Headphones;
                engine_.publishParams(config_.params);
            }
            prefSyncDirty_ = false;
            configDirty_ = true;
        }
    }

    // Safety watchdog: immediately abort hearing test / audition preview if minimized, unplugged, or switched to Home Theater!
    if (!windowVisible || uiSnap_.preferredPhysicalUnplugged ||
        config_.params.outputTarget != OutputTarget::Headphones ||
        activePage_ != AppPage::Hearing) {
        if (earUi_.wizardOpen || earUi_.auditionPreviewOn || engine_.hearingTest().isActive()) {
            abortHearingTest();
        }
    }

    // Run Blue <-> Green parallel state machine & Per-Game Auto-Preset resolver here so fullscreen games auto-switch even when minimized to tray!
    updateBlueGreenStateMachine();
    updateGamePresetStateMachine();
    tickAutoEqOnlineStatus();

    // Drain worker-requested OSD toasts safely on the STA GUI thread that owns OsdWindow!
    {
        std::deque<PendingOsd> toShow;
        {
            std::lock_guard<std::mutex> lk(osdMu_);
            toShow.swap(pendingOsds_);
        }
        for (const auto& o : toShow) {
            if (config_.osdEnabled) osd_.showToast(o.title, o.sub, o.active);
        }
    }

    // Auto-clear any stale "no loopback signal" warning as soon as live audio flows through the bridge!
    if (uiSnap_.audioInitialized && !uiSnap_.preflight.virtualSinkPassesAudio && bridge_.isRunning() &&
        engine_.meters().inRmsDb.load(std::memory_order_relaxed) > -72.0f) {
        uiSnap_.preflight.virtualSinkPassesAudio = true;
        postControlTask([this]() {
            if (!wPreflight_.virtualSinkPassesAudio) {
                wPreflight_.virtualSinkPassesAudio = true;
                for (auto& ep : wEndpoints_) {
                    if (ep.id == wActiveVirtualId_) {
                        ep.loopbackProbed = true;
                        ep.loopbackVerified = true;
                    }
                }
                publishSnapshotFromWorker();
            }
        });
    }

    const auto now = std::chrono::steady_clock::now();
    // Poll live audio sessions every 2.5s when visible on Soundstage/Apps OR whenever Per-Game Auto-Preset needs background tracking (Red Team #3 F5)!
    const bool wantSessionPoll =
        (windowVisible && (activePage_ == AppPage::Soundstage || activePage_ == AppPage::AppsGlobal)) ||
        (config_.gameAutoPresetEnabled && (gamePresetResolver_.isEngaged() || lastGameDecision_.needsBackgroundSessionPoll));
    if (!smokeTestMode_ && wantSessionPoll &&
        uiSnap_.audioInitialized && !sessionPollQueued_.load(std::memory_order_acquire) &&
        std::chrono::duration_cast<std::chrono::milliseconds>(now - lastSessionPoll_).count() > 2500) {
        sessionPollQueued_.store(true, std::memory_order_release);
        postControlTask([this]() { workerRefreshSessions(); });
        lastSessionPoll_ = now;
    }

    if (!smokeTestMode_ && configDirty_ && std::chrono::duration_cast<std::chrono::milliseconds>(now - lastConfigSave_).count() > 1500) {
        ConfigStore::save(config_);
        configDirty_ = false;
        lastConfigSave_ = now;
    }
}

// =============================================================================
// TOP HEADER BAR (DOLBY-SYMMETRIC: LOGO + 6 CLEAN TABS, UNIFIED 22PT BOLD!)
// =============================================================================
void SpatialStageApp::renderTopHeader() {
    const float h = dp(56.0f);
    ImGui::BeginChild("##top_hdr", ImVec2(0, h), ImGuiChildFlags_None,
                      ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);

    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 winP0 = ImGui::GetWindowPos();
    const float winW = ImGui::GetWindowWidth();

    const float cy = winP0.y + h * 0.5f;
    DrawVectorIcon(dl, VectorIcon::Logo, ImVec2(winP0.x + dp(34), cy), dp(13.0f), kColCyan, dpiScale_);
    ImGui::PushFont(fonts_.bold ? fonts_.bold : fonts_.regular, typo::kBrandTitle);
    const ImVec2 brandTs = ImGui::CalcTextSize("SpatialStage");
    dl->AddText(ImVec2(winP0.x + dp(56), cy - brandTs.y * 0.5f), kColTextPrimary, "SpatialStage");
    ImGui::PopFont();

    const float rightClusterW = dp(20.0f);
    static constexpr int kTabCount = static_cast<int>(AppPage::Count);
    const char* tabLabels[kTabCount] = { "空间声场", "均衡", "听觉", "应用", "高级", "设置" };
    ImGui::PushFont(fonts_.bold ? fonts_.bold : fonts_.regular, typo::kNavPrimary);
    float pureTabsW = 0.0f;
    for (int i = 0; i < kTabCount; ++i) pureTabsW += ImGui::CalcTextSize(tabLabels[i]).x + dp(20.0f);
    const float minTabStart = dp(216.0f);
    const float availForTabs = std::max(dp(420.0f), winW - minTabStart - rightClusterW - dp(12.0f));
    const float tabGap = std::clamp((availForTabs - pureTabsW) / static_cast<float>(kTabCount - 1), dp(8.0f), dp(24.0f));
    const float totalTabsW = pureTabsW + tabGap * static_cast<float>(kTabCount - 1);

    const float maxTabEnd = std::max(minTabStart + totalTabsW, winW - rightClusterW - dp(12.0f));
    const float centeredX = std::clamp((winW - totalTabsW) * 0.5f, minTabStart,
                                       std::max(minTabStart, maxTabEnd - totalTabsW));
    const bool missingVirtualSink = uiSnap_.audioInitialized && !uiSnap_.preflight.hasVirtualSink;
    const bool isHt = (config_.params.outputTarget != OutputTarget::Headphones);
    ImGui::SetCursorPos(ImVec2(centeredX, 0));
    for (int i = 0; i < kTabCount; ++i) {
        const auto nextPage = static_cast<AppPage>(i);
        const bool disabledForMissingSink = missingVirtualSink &&
                                            nextPage != AppPage::Soundstage &&
                                            nextPage != AppPage::Settings;
        const bool disabledForHt = isHt && (nextPage == AppPage::Hearing);
        const bool tabDisabled = disabledForMissingSink || disabledForHt;
        if (tabDisabled) ImGui::BeginDisabled();
        if (DolbyNavTab(tabLabels[i], activePage_ == nextPage, h, dpiScale_)) {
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
            if ((nextPage == AppPage::AppsGlobal || nextPage == AppPage::Soundstage) &&
                activePage_ != nextPage &&
                uiSnap_.audioInitialized && !sessionPollQueued_.load(std::memory_order_acquire)) {
                sessionPollQueued_.store(true, std::memory_order_release);
                postControlTask([this]() { workerRefreshSessions(); });
                lastSessionPoll_ = std::chrono::steady_clock::now();
            }
            if (nextPage == AppPage::Equalizer && eqSubTab_ == static_cast<int>(EqSubTab::Headphone)) {
                autoEqStore_.ensureLoaded();
            }
            activePage_ = nextPage;
        }
        if (tabDisabled) {
            ImGui::EndDisabled();
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled | ImGuiHoveredFlags_DelayShort)) {
                DolbyTooltip(disabledForMissingSink
                                 ? "需先安装虚拟声卡（如 VB-Cable）后才能使用此功能"
                                 : "个人听觉校准与 7.1 耳模仅适用于耳机模式，切回「耳机空间音效」后可用",
                             dpiScale_);
            }
        }
        if (i < kTabCount - 1) ImGui::SameLine(0, tabGap);
    }
    ImGui::PopFont();

    ImGui::EndChild();
}

// =============================================================================
// FULL-WIDTH INSET OUTPUT-TARGET GLASS RIBBON (🎧 耳机空间音效 | 🔊 家庭影院)
// =============================================================================
void SpatialStageApp::renderOutputModeRibbon() {
    const float outerH = dp(56.0f);
    ImGui::BeginChild("##out_ribbon", ImVec2(0, outerH), ImGuiChildFlags_None,
                      ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);

    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 winP0 = ImGui::GetWindowPos();
    const float winW = ImGui::GetWindowWidth();
    const float padX = dp(22.0f);
    const float barW = std::max(dp(400.0f), winW - padX * 2.0f);
    const float barH = dp(44.0f);
    const float halfW = barW * 0.5f;
    const float r = dp(10.0f);

    const float barYOff = dp(6.0f);
    const ImVec2 barP0(winP0.x + padX, winP0.y + barYOff);
    const ImVec2 barP1(barP0.x + barW, barP0.y + barH);
    const float midX = std::round(barP0.x + halfW);
    const float cy = barP0.y + barH * 0.5f;

    const bool isHp = (config_.params.outputTarget == OutputTarget::Headphones);
    const bool canHt = uiSnap_.preflight.physicalIsMultichannel;

    // Outer translucent dark glass rail
    dl->AddRectFilled(barP0, barP1, IM_COL32(13, 18, 30, 198), r);
    dl->AddRect(barP0, barP1, kColHairlineMid, r, 0, 1.0f);

    // ---- LEFT HALF: 🎧 耳机空间音效 ----
    ImGui::SetCursorPos(ImVec2(padX, barYOff));
    if (ImGui::InvisibleButton("##ribbon_hp", ImVec2(halfW, barH))) {
        if (!isHp) {
            config_.params.outputTarget = OutputTarget::Headphones;
            pushParamsAndSave(true);
            postControlTask([this]() {
                wOutputTarget_ = OutputTarget::Headphones;
                if (!wActiveVirtualId_.empty() && !wActivePhysicalId_.empty()) {
                    bridge_.start(wActiveVirtualId_, wActivePhysicalId_, wOutputTarget_);
                }
            });
        }
    }
    const bool hpHov = ImGui::IsItemHovered();

    const ImVec2 leftP0 = barP0;
    const ImVec2 leftP1(midX, barP1.y);
    if (isHp) {
        dl->AddRectFilled(leftP0, leftP1, IM_COL32(28, 128, 168, 66), r, ImDrawFlags_RoundCornersLeft);
        dl->AddRect(leftP0, leftP1, IM_COL32(38, 216, 246, 178), r, ImDrawFlags_RoundCornersLeft, 1.25f);
        const float glowW = std::min(halfW * 0.44f, dp(210.0f));
        dl->AddRectFilled(ImVec2(leftP0.x + (halfW - glowW) * 0.5f, barP1.y - dp(2.8f)),
                          ImVec2(leftP0.x + (halfW + glowW) * 0.5f, barP1.y),
                          kColCyan, 1.5f);
    } else if (hpHov) {
        dl->AddRectFilled(leftP0, leftP1, IM_COL32(255, 255, 255, 16), r, ImDrawFlags_RoundCornersLeft);
    }

    ImGui::PushFont(isHp && fonts_.bold ? fonts_.bold : fonts_.regular, isHp ? typo::kSectionHeader : typo::kControl);
    const char* hpLbl = "耳机空间音效";
    const ImVec2 hpTs = ImGui::CalcTextSize(hpLbl);
    const float hpIconR = dp(9.5f);
    const float hpGap = dp(11.0f);
    const float hpGroupW = hpIconR * 2.0f + hpGap + hpTs.x;
    const float hpStartX = leftP0.x + (halfW - hpGroupW) * 0.5f;
    DrawVectorIcon(dl, VectorIcon::Headphones, ImVec2(hpStartX + hpIconR, cy), hpIconR,
                   isHp ? kColCyanBright : (hpHov ? kColTextPrimary : kColTextSecondary), dpiScale_);
    dl->AddText(ImVec2(hpStartX + hpIconR * 2.0f + hpGap, cy - hpTs.y * 0.5f),
                isHp ? kColTextPrimary : (hpHov ? kColTextPrimary : kColTextSecondary), hpLbl);
    ImGui::PopFont();

    // ---- RIGHT HALF: 🔊 家庭影院 ----
    ImGui::SetCursorPos(ImVec2(padX + halfW, barYOff));
    if (ImGui::InvisibleButton("##ribbon_ht", ImVec2(halfW, barH))) {
        if (canHt) {
            if (isHp) {
                abortHearingTest();
                config_.params.personalHearingAbBypass = false;
                eqSubTab_ = 0;
                if (activePage_ == AppPage::Hearing) {
                    activePage_ = AppPage::Equalizer;
                }
                config_.params.outputTarget = OutputTarget::HomeTheater71;
                pushParamsAndSave(true);
                postControlTask([this]() {
                    wOutputTarget_ = OutputTarget::HomeTheater71;
                    if (!wActiveVirtualId_.empty() && !wActivePhysicalId_.empty()) {
                        bridge_.start(wActiveVirtualId_, wActivePhysicalId_, wOutputTarget_);
                    }
                });
            }
        } else {
            openDeviceModal_ = true;
        }
    }
    const bool htHov = ImGui::IsItemHovered();
    if (!canHt && ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
        DolbyTooltip("未检测到 5.1 / 7.1 多声道音箱或功放\n接入多声道设备后自动解锁（点击可切换输出设备）", dpiScale_);
    }

    const ImVec2 rightP0(midX, barP0.y);
    const ImVec2 rightP1 = barP1;
    const bool htActive = !isHp && canHt;
    if (htActive) {
        dl->AddRectFilled(rightP0, rightP1, IM_COL32(28, 128, 168, 66), r, ImDrawFlags_RoundCornersRight);
        dl->AddRect(rightP0, rightP1, IM_COL32(38, 216, 246, 178), r, ImDrawFlags_RoundCornersRight, 1.25f);
        const float glowW = std::min(halfW * 0.44f, dp(210.0f));
        dl->AddRectFilled(ImVec2(rightP0.x + (halfW - glowW) * 0.5f, barP1.y - dp(2.8f)),
                          ImVec2(rightP0.x + (halfW + glowW) * 0.5f, barP1.y),
                          kColCyan, 1.5f);
    } else if (htHov) {
        dl->AddRectFilled(rightP0, rightP1, IM_COL32(255, 255, 255, canHt ? 16 : 10), r, ImDrawFlags_RoundCornersRight);
    }

    // Center divider when neither side is actively drawing an overlapping border edge
    dl->AddLine(ImVec2(midX, barP0.y + dp(6.0f)), ImVec2(midX, barP1.y - dp(6.0f)),
                IM_COL32(255, 255, 255, 28), 1.0f);

    const char* htLbl = canHt ? "家庭影院（多声道音箱）" : "家庭影院";
    const char* htSub = canHt ? nullptr : "未接入多声道音箱";
    ImGui::PushFont(htActive && fonts_.bold ? fonts_.bold : fonts_.regular, htActive ? typo::kSectionHeader : typo::kControl);
    const ImVec2 htTs = ImGui::CalcTextSize(htLbl);
    ImGui::PopFont();

    float subPillW = 0.0f, subPillH = 0.0f;
    ImVec2 subTs(0, 0);
    if (htSub) {
        ImGui::PushFont(fonts_.regular, typo::kCaption);
        subTs = ImGui::CalcTextSize(htSub);
        subPillW = subTs.x + dp(16.0f);
        subPillH = subTs.y + dp(5.0f);
        ImGui::PopFont();
    }

    const float htIconR = dp(9.2f);
    const float htGap1 = dp(10.0f);
    const float htGap2 = htSub ? dp(10.0f) : 0.0f;
    const float htGroupW = htIconR * 2.0f + htGap1 + htTs.x + htGap2 + subPillW;
    const float htStartX = rightP0.x + (halfW - htGroupW) * 0.5f;

    const ImU32 htIconCol = htActive ? kColCyanBright
                                     : (canHt ? (htHov ? kColTextPrimary : kColTextSecondary)
                                              : (htHov ? kColTextSecondary : IM_COL32(126, 140, 166, 165)));
    const ImU32 htTxtCol  = htActive ? kColTextPrimary
                                     : (canHt ? (htHov ? kColTextPrimary : kColTextSecondary)
                                              : (htHov ? IM_COL32(184, 196, 218, 225) : IM_COL32(142, 156, 180, 188)));
    DrawVectorIcon(dl, VectorIcon::HomeTheater, ImVec2(htStartX + htIconR, cy), htIconR, htIconCol, dpiScale_);

    ImGui::PushFont(htActive && fonts_.bold ? fonts_.bold : fonts_.regular, htActive ? typo::kSectionHeader : typo::kControl);
    dl->AddText(ImVec2(htStartX + htIconR * 2.0f + htGap1, cy - htTs.y * 0.5f), htTxtCol, htLbl);
    ImGui::PopFont();

    if (htSub) {
        const ImVec2 sp0(htStartX + htIconR * 2.0f + htGap1 + htTs.x + htGap2, cy - subPillH * 0.5f);
        dl->AddRectFilled(sp0, ImVec2(sp0.x + subPillW, sp0.y + subPillH), IM_COL32(255, 255, 255, 13), subPillH * 0.5f);
        ImGui::PushFont(fonts_.regular, typo::kCaption);
        dl->AddText(ImVec2(sp0.x + dp(8.0f), cy - subTs.y * 0.5f),
                    htHov ? kColTextSecondary : IM_COL32(138, 152, 178, 190), htSub);
        ImGui::PopFont();
    }

    // Subtle full-width separator under the output mode ribbon
    dl->AddLine(ImVec2(winP0.x, winP0.y + outerH - 1.0f), ImVec2(winP0.x + winW, winP0.y + outerH - 1.0f), kColHairline, 1.0f);

    ImGui::EndChild();
}

// =============================================================================
// CONDITIONAL SLIM BANNERS (DYNAMIC WRAPPED HEIGHT — ZERO BUTTON CLIPPING!)
// =============================================================================

void SpatialStageApp::renderSlimBanners() {
    auto drawBanner = [&](const char* id, ImU32 bgCol, ImU32 bdCol, ImVec4 txtCol,
                          const std::string& msg, const char* actLabel, auto onAct, bool* dismissFlag) {
        ImGui::PushFont(fonts_.regular, typo::kBody);
        const float banW = std::max(dp(300.0f), ImGui::GetContentRegionAvail().x - dp(32.0f));
        const float actW = (actLabel && *actLabel) ? (ImGui::CalcTextSize(actLabel).x + dp(26.0f)) : 0.0f;
        const float closeW = dismissFlag ? dp(30.0f) : 0.0f;
        const float rightCtrlW = actW + (actW > 0.0f && closeW > 0.0f ? dp(8.0f) : 0.0f) + closeW;
        const float availMsgW = std::max(dp(180.0f), banW - dp(28.0f) - rightCtrlW - (rightCtrlW > 0.0f ? dp(14.0f) : 0.0f));
        const float wrappedH = ImGui::CalcTextSize(msg.c_str(), nullptr, false, availMsgW).y;
        const float bh = std::max(dp(46.0f), wrappedH + dp(18.0f));

        ImGui::SetCursorPosX(dp(16));
        ImGui::BeginChild(id, ImVec2(banW, bh), ImGuiChildFlags_None,
                          ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
        ImDrawList* dl = ImGui::GetWindowDrawList();
        const ImVec2 p0 = ImGui::GetWindowPos();
        const ImVec2 sz = ImGui::GetWindowSize();
        dl->AddRectFilled(p0, ImVec2(p0.x + sz.x, p0.y + sz.y), bgCol, dp(8));
        dl->AddRect(p0, ImVec2(p0.x + sz.x, p0.y + sz.y), bdCol, dp(8));

        const float textY = (bh - wrappedH) * 0.5f;
        ImGui::SetCursorPos(ImVec2(dp(14), textY));
        ImGui::PushTextWrapPos(dp(14) + availMsgW);
        ImGui::TextColored(txtCol, "%s", msg.c_str());
        ImGui::PopTextWrapPos();

        float rx = sz.x - dp(12);
        if (dismissFlag) {
            rx -= dp(26);
            ImGui::SetCursorPos(ImVec2(rx, (bh - dp(26)) * 0.5f));
            const ImVec2 xp = ImGui::GetCursorScreenPos();
            if (ImGui::InvisibleButton("##cls", ImVec2(dp(26), dp(26)))) *dismissFlag = true;
            DrawVectorIcon(dl, VectorIcon::CloseX, ImVec2(xp.x + dp(13), xp.y + dp(13)), dp(6.2f),
                           ImGui::IsItemHovered() ? kColTextPrimary : kColTextSecondary, dpiScale_);
            rx -= dp(8);
        }
        if (actLabel && *actLabel) {
            rx -= actW;
            ImGui::SetCursorPos(ImVec2(rx, (bh - dp(32.0f)) * 0.5f));
            if (DolbyOutlineButton(actLabel, ImVec2(actW, dp(32)), dpiScale_)) {
                onAct();
            }
        }
        ImGui::EndChild();
        ImGui::PopFont();
        ImGui::Dummy(ImVec2(0, dp(4)));
    };

    if (engine_.meters().feedbackTripped.load(std::memory_order_relaxed)) {
        drawBanner("##fb_ban", IM_COL32(95, 22, 26, 220), IM_COL32(248, 113, 113, 190),
                   ImVec4(1.0f, 0.85f, 0.85f, 1.0f),
                   "安全熔断已触发：检测到持续满幅回环信号，输出已静音保护耳机。",
                   "解除静音", [this]() { engine_.clearFeedbackTrip(); }, nullptr);
    }
    if (!uiSnap_.audioInitialized) return;
    if (!uiSnap_.preflight.hasVirtualSink) {
        // Onboarding is now rendered cleanly inside the right half of Soundstage (no layout-squeezing top banner!)
        return;
    }
    if (!uiSnap_.preflight.virtualSinkPassesAudio) {
        drawBanner("##dead_ban", IM_COL32(82, 34, 20, 210), IM_COL32(251, 146, 60, 175),
                   ImVec4(1.0f, 0.86f, 0.65f, 1.0f),
                   "所选虚拟通道当前无回环信号（例如 VB-Matrix / Voicemeeter 未启动或未配置），请启动对应程序或切换至正常通道（如 CABLE Input / Voicemeeter Input）。",
                   "切换设备", [this]() { openDeviceModal_ = true; }, nullptr);
    }
    if (uiSnap_.preferredPhysicalUnplugged) {
        drawBanner("##unplug_ban", IM_COL32(72, 48, 18, 210), IM_COL32(251, 191, 36, 160),
                   ImVec4(1.0f, 0.88f, 0.55f, 1.0f),
                   "锁定输出设备（" + uiSnap_.preflight.preferredPhysicalName + "）已断开，输出已暂停；重新连接后将自动恢复。",
                   "改选输出", [this]() { openDeviceModal_ = true; }, nullptr);
    }
    if (uiSnap_.preflight.vbMatrixOrVoicemeeterRunning && !dismissRouterWarn_) {
        drawBanner("##vb_ban", IM_COL32(66, 46, 18, 200), IM_COL32(251, 191, 36, 140),
                   ImVec4(1.0f, 0.88f, 0.55f, 1.0f),
                   "检测到 " + uiSnap_.preflight.runningRouterName + " 正在运行，若其同时将该通道转发到耳机可能产生重音。",
                   "切换通道", [this]() { openDeviceModal_ = true; }, &dismissRouterWarn_);
    }
    if (uiSnap_.preflight.physicalHasSysFxEnabled && !dismissSysFxWarn_) {
        drawBanner("##sfx_ban", IM_COL32(62, 44, 18, 195), IM_COL32(251, 191, 36, 130),
                   ImVec4(1.0f, 0.88f, 0.58f, 1.0f),
                   "输出设备开启了 Windows 自带音频增强或空间音效，建议关闭以免重复处理导致声音发闷。",
                   "声音面板", []() { ShellExecuteW(nullptr, L"open", L"mmsys.cpl", nullptr, nullptr, SW_SHOWNORMAL); },
                   &dismissSysFxWarn_);
    }
    if (uiSnap_.routerPolicyDegraded && !dismissPolicyWarn_) {
        drawBanner("##pol_ban", IM_COL32(68, 44, 20, 205), IM_COL32(251, 191, 36, 150),
                   ImVec4(1.0f, 0.88f, 0.58f, 1.0f),
                   uiSnap_.routerPolicyReason.empty()
                       ? "单应用路由暂不可用，请开启「全局应用」继续使用空间音效（通话/DAW 直通保护暂不可用）。"
                       : uiSnap_.routerPolicyReason,
                   uiSnap_.globalModeRunning ? "" : "开启全局应用",
                   [this]() { requestGlobalSpatialMode(true, true); }, &dismissPolicyWarn_);
    }
    if (hotkeyConflict_) {
        drawBanner("##hk_ban", IM_COL32(64, 40, 22, 200), IM_COL32(251, 146, 60, 140),
                   ImVec4(1.0f, 0.85f, 0.60f, 1.0f),
                   "快捷键 " + TrayAndHotkey::formatHotkeyLabel(config_.hotkeyModifiers, config_.hotkeyVk) + " 已被其他程序占用，可一键更换。",
                   "改为 Win+Alt+S", [this]() {
                       config_.hotkeyModifiers = MOD_WIN | MOD_ALT;
                       config_.hotkeyVk = 'S';
                       if (!smokeTestMode_) {
                           hotkeyConflict_ = !trayHotkey_.registerHotkey(hwnd_, config_.hotkeyModifiers, config_.hotkeyVk);
                       }
                       pushParamsAndSave(true);
                   }, nullptr);
    }
}

// =============================================================================
// =============================================================================
void SpatialStageApp::renderStatusFooter() {
    const float h = dp(56.0f);
    ImGui::BeginChild("##footer", ImVec2(0, h), ImGuiChildFlags_None,
                      ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 p0 = ImGui::GetWindowPos();
    const float w = ImGui::GetWindowWidth();
    const float cy = p0.y + h * 0.5f;

    dl->AddRectFilled(p0, ImVec2(p0.x + w, p0.y + h), IM_COL32(10, 13, 22, 200));
    dl->AddLine(p0, ImVec2(p0.x + w, p0.y), kColHairline, 1.0f);

    ImGui::PushFont(fonts_.regular, typo::kBody);
    const float btn1W = ImGui::CalcTextSize("切换设备").x + dp(26.0f);
    const float btn2W = ImGui::CalcTextSize("声音面板").x + dp(26.0f);
    const float iconSpace = dp(32);
    const float rightBlockW = btn1W + btn2W + iconSpace + dp(34);
    ImGui::PopFont();

    const auto& tel = bridge_.telemetry();
    const auto st = static_cast<BridgeState>(tel.state.load(std::memory_order_relaxed));
    const bool ok = (st == BridgeState::Running && uiSnap_.preflight.virtualSinkPassesAudio);
    const ImU32 dotCol = !uiSnap_.audioInitialized ? kColCyan
                                                   : (ok ? kColGreen : (st == BridgeState::DeviceLost ? kColAmber : kColRed));

    float curX = p0.x + dp(20);
    dl->AddCircleFilled(ImVec2(curX + dp(4.8f), cy), dp(4.8f), dotCol, 12);
    curX += dp(20);

    ImGui::PushFont(fonts_.regular, typo::kBody);
    const char* stTxt = !uiSnap_.audioInitialized
                            ? "初始化音频引擎..."
                            : (ok ? "运行中" : (!uiSnap_.preflight.virtualSinkPassesAudio ? "通道无信号" : "等待重连"));
    const ImVec2 stTs = ImGui::CalcTextSize(stTxt);
    dl->AddText(ImVec2(curX, cy - stTs.y * 0.5f), ok ? kColGreen : (!uiSnap_.audioInitialized ? kColCyan : kColAmber), stTxt);
    curX += stTs.x + dp(18);

    if (uiSnap_.audioInitialized) {
        const float chainMaxW = std::max(dp(120), w - rightBlockW - (curX - p0.x) - dp(24));
        const float chevSpace = dp(28);
        const float virtMaxW = (chainMaxW - chevSpace) * 0.46f;
        const float physMaxW = (chainMaxW - chevSpace) * 0.54f;

        const std::string fullVirt = (uiSnap_.preflight.preferredVirtualName.empty() ? "无虚拟通道" : uiSnap_.preflight.preferredVirtualName) +
                                     " (" + std::to_string(tel.captureChannels.load()) + "ch)";
        const std::string fullPhys = (uiSnap_.preflight.preferredPhysicalName.empty() ? "无输出设备" : uiSnap_.preflight.preferredPhysicalName) +
                                     " (" + std::to_string(tel.renderChannels.load()) + "ch)";
        const std::string dispVirt = TruncateUtf8ToWidth(fullVirt, virtMaxW);
        const std::string dispPhys = TruncateUtf8ToWidth(fullPhys, physMaxW);

        const ImVec2 vtTs = ImGui::CalcTextSize(dispVirt.c_str());
        dl->AddText(ImVec2(curX, cy - vtTs.y * 0.5f), IM_COL32(198, 210, 230, 240), dispVirt.c_str());
        curX += vtTs.x + dp(14);

        DrawVectorIcon(dl, VectorIcon::ChevronRight, ImVec2(curX, cy), dp(6.0f), kColCyan, dpiScale_);
        curX += dp(14);

        const ImVec2 ptTs = ImGui::CalcTextSize(dispPhys.c_str());
        dl->AddText(ImVec2(curX, cy - ptTs.y * 0.5f), kColTextPrimary, dispPhys.c_str());
        ImGui::PopFont();

        ImGui::SetCursorPos(ImVec2(dp(12), 0));
        ImGui::InvisibleButton("##chain_tip", ImVec2(w - rightBlockW - dp(20), h));
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
            DolbyTooltipFmt(dpiScale_, "%s  →  %s%s",
                            fullVirt.c_str(), fullPhys.c_str(),
                            tel.renderRawMode.load() ? " (RAW)" : "");
        }
    } else {
        ImGui::PopFont();
    }

    ImGui::PushFont(fonts_.regular, typo::kBody);
    ImGui::SetCursorPos(ImVec2(w - rightBlockW, (h - dp(36)) * 0.5f));
    if (DolbyOutlineButton("切换设备##ft_dev", ImVec2(btn1W, dp(36)), dpiScale_)) {
        openDeviceModal_ = true;
    }
    ImGui::SameLine(0, dp(8));
    if (DolbyOutlineButton("声音面板##ft_cpl", ImVec2(btn2W, dp(36)), dpiScale_)) {
        ShellExecuteW(nullptr, L"open", L"mmsys.cpl", nullptr, nullptr, SW_SHOWNORMAL);
    }
    ImGui::PopFont();

    const bool isHp = (config_.params.outputTarget == OutputTarget::Headphones);
    DrawVectorIcon(dl, isHp ? VectorIcon::Headphones : VectorIcon::HomeTheater,
                   ImVec2(p0.x + w - dp(24), cy), dp(8.8f), kColCyan, dpiScale_);

    ImGui::EndChild();
}

void SpatialStageApp::renderDevicePickerModal() {
    if (openDeviceModal_) {
        postControlTask([this]() { workerRefreshEndpoints(false, true); });
        ImGui::OpenPopup("音频通道设备选择");
        openDeviceModal_ = false;
    }
    const ImVec2 vpSz = ImGui::GetMainViewport()->Size;
    ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    const float modalW = std::clamp(dp(640.0f), dp(500.0f), vpSz.x - dp(40.0f));
    const float maxModalH = std::max(dp(380.0f), vpSz.y * 0.84f);
    ImGui::SetNextWindowSizeConstraints(ImVec2(modalW, dp(280.0f)), ImVec2(modalW, maxModalH));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(dp(24), dp(20)));
    if (ImGui::BeginPopupModal("音频通道设备选择", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        const float innerW = modalW - dp(48.0f);
        const float listMaxH = std::max(dp(200.0f), maxModalH - dp(128.0f));

        ImGui::BeginChild("##dev_scroll", ImVec2(innerW, std::min(listMaxH, dp(460.0f))), ImGuiChildFlags_None);
        const float rowW = ImGui::GetContentRegionAvail().x - dp(6.0f);

        ImGui::PushFont(fonts_.bold ? fonts_.bold : fonts_.regular, typo::kModalSection);
        ImGui::Text("① 虚拟输入通道");
        ImGui::PopFont();
        if (uiSnap_.probingDevices) {
            ImGui::SameLine(0, dp(12));
            ImGui::PushFont(fonts_.regular, typo::kBody);
            ImGui::TextColored(ImVec4(0.38f, 0.85f, 1.0f, 1.0f), "正在后台检测回环信号...");
            ImGui::PopFont();
        }
        ImGui::Dummy(ImVec2(0, dp(8)));

        ImGui::PushFont(fonts_.regular, typo::kControl);
        int vIdx = 0;
        for (const auto& ep : uiSnap_.endpoints) {
            if (!ep.isVirtualSink) continue;
            const bool sel = (ep.id == uiSnap_.activeVirtualId);
            const bool dead = (ep.loopbackProbed && !ep.loopbackVerified);
            const std::string title = AudioDeviceManager::wideToUtf8(ep.friendlyName) +
                                      "  (" + std::to_string(ep.channels) + "ch / " + std::to_string(ep.sampleRate / 1000) + "kHz)";
            const char* tag = ep.loopbackProbed ? (ep.loopbackVerified ? "信号正常" : "无回环信号") : nullptr;
            const ImU32 tagCol = ep.loopbackVerified ? kColGreen : kColAmber;
            ImGui::PushID(vIdx++);
            if (DolbyRadioRow("##vrow", title.c_str(), tag, sel, dead, tagCol, rowW, dpiScale_)) {
                config_.preferredVirtualSinkId = ep.id;
                pushParamsAndSave(true);
                const std::wstring newId = ep.id;
                postControlTask([this, newId]() {
                    wPreferredVirtualId_ = newId;
                    workerRefreshEndpoints(true, false);
                });
            }
            ImGui::PopID();
            ImGui::Dummy(ImVec2(0, dp(5)));
        }
        ImGui::PopFont();

        ImGui::Dummy(ImVec2(0, dp(10)));
        ImGui::Separator();
        ImGui::Dummy(ImVec2(0, dp(12)));

        ImGui::PushFont(fonts_.bold ? fonts_.bold : fonts_.regular, typo::kModalSection);
        ImGui::Text("② 耳机 / 音箱输出设备");
        ImGui::PopFont();
        ImGui::Dummy(ImVec2(0, dp(8)));

        ImGui::PushFont(fonts_.regular, typo::kControl);
        int pIdx = 0;
        for (const auto& ep : uiSnap_.endpoints) {
            if (ep.isVirtualSink) continue;
            const bool sel = (ep.id == uiSnap_.activePhysicalId);
            const std::string title = AudioDeviceManager::wideToUtf8(ep.friendlyName) +
                                      "  (" + std::to_string(ep.channels) + "ch)";
            const char* tag = ep.supportsRaw ? "RAW" : nullptr;
            ImGui::PushID(1000 + pIdx++);
            if (DolbyRadioRow("##prow", title.c_str(), tag, sel, false, kColCyan, rowW, dpiScale_)) {
                config_.preferredPhysicalOutputId = ep.id;
                pushParamsAndSave(true);
                const std::wstring newId = ep.id;
                postControlTask([this, newId]() {
                    wPreferredPhysicalId_ = newId;
                    wPreferredPhysicalUnplugged_ = false;
                    workerRefreshEndpoints(true, false);
                });
            }
            ImGui::PopID();
            ImGui::Dummy(ImVec2(0, dp(5)));
        }
        ImGui::PopFont();
        ImGui::EndChild();

        ImGui::Dummy(ImVec2(0, dp(10)));
        ImGui::Separator();
        ImGui::Dummy(ImVec2(0, dp(10)));
        ImGui::PushFont(fonts_.regular, typo::kAction);
        ImGui::SetCursorPosX(innerW - dp(86.0f));
        if (DolbyOutlineButton("完成", ImVec2(dp(108), dp(38)), dpiScale_, true)) {
            ImGui::CloseCurrentPopup();
        }
        ImGui::PopFont();
        ImGui::EndPopup();
    }
    ImGui::PopStyleVar();
}

UiFrameFingerprint SpatialStageApp::computeUiFrameFingerprint() const noexcept {
    const auto& tel = bridge_.telemetry();
    const auto& m = engine_.meters();
    UiFrameFingerprint fp{};
    fp.snapVersion = lastReadSnapVersion_;
    fp.bridgeState = tel.state.load(std::memory_order_relaxed);
    fp.captureCh = tel.captureChannels.load(std::memory_order_relaxed);
    fp.renderCh = tel.renderChannels.load(std::memory_order_relaxed);
    fp.renderRaw = tel.renderRawMode.load(std::memory_order_relaxed);
    fp.exclusiveActive = tel.exclusiveActive.load(std::memory_order_relaxed);
    fp.feedbackTripped = m.feedbackTripped.load(std::memory_order_relaxed);
    fp.activeNativeSurround = (m.activeNativeSurround.load(std::memory_order_relaxed) != 0);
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
    fp.spatialEnabled = config_.params.spatialEnabled;
    return fp;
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
        if (isWorkshop) return true;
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
    const auto nowTel = std::chrono::steady_clock::now();
    const float telDt = std::clamp(
        std::chrono::duration<float>(nowTel - lastTelTick_).count(), 0.001f, 0.25f);
    lastTelTick_ = nowTel;

    const auto& tel = bridge_.telemetry();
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
        case AppPage::Equalizer:   renderPageEqualizer(mainW, bodyH);   break;
        case AppPage::Hearing:     renderPageHearing(mainW, bodyH);     break;
        case AppPage::AppsGlobal:  renderPageAppsGlobal(mainW, bodyH);  break;
        case AppPage::Advanced:   renderPageAdvanced(mainW, bodyH);   break;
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
}

}  // namespace spatial
