#include "app/gui_app.h"

#include <commdlg.h>
#include <roapi.h>
#include <shellapi.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cwctype>
#include <filesystem>
#include <fstream>
#include <sstream>

#include "app/ui_widgets.h"
#include "dsp/eq_bank.h"
#include "imgui.h"

namespace spatial {

using namespace ui;

namespace {

std::wstring toLowerW(std::wstring s) {
    for (auto& c : s) c = static_cast<wchar_t>(std::towlower(c));
    return s;
}

bool containsW(const std::vector<std::wstring>& vec, const std::wstring& exe) {
    const std::wstring low = toLowerW(exe);
    for (const auto& v : vec) {
        if (toLowerW(v) == low) return true;
    }
    return false;
}

void toggleInWList(std::vector<std::wstring>& vec, const std::wstring& exe, bool enable) {
    const std::wstring low = toLowerW(exe);
    vec.erase(std::remove_if(vec.begin(), vec.end(),
                             [&](const std::wstring& s) { return toLowerW(s) == low; }),
              vec.end());
    if (enable) vec.push_back(low);
}

float biquadMagDb(int type, float fc, float gainDb, float q, float fHz, float fs = 48000.0f) {
    if (std::abs(gainDb) < 0.01f) return 0.0f;
    const double A = std::pow(10.0, static_cast<double>(gainDb) / 40.0);
    const double w0 = 2.0 * 3.14159265358979323846 * static_cast<double>(fc) / fs;
    const double cw = std::cos(w0);
    const double sw = std::sin(w0);
    const double alpha = sw / (2.0 * std::max<double>(q, 0.1));
    double b0 = 1, b1 = 0, b2 = 0, a0 = 1, a1 = 0, a2 = 0;

    if (type == 0) {
        b0 = 1.0 + alpha * A; b1 = -2.0 * cw; b2 = 1.0 - alpha * A;
        a0 = 1.0 + alpha / A; a1 = -2.0 * cw; a2 = 1.0 - alpha / A;
    } else if (type == 1) {
        const double sq = 2.0 * std::sqrt(A) * alpha;
        b0 = A * ((A + 1.0) - (A - 1.0) * cw + sq);
        b1 = 2.0 * A * ((A - 1.0) - (A + 1.0) * cw);
        b2 = A * ((A + 1.0) - (A - 1.0) * cw - sq);
        a0 = (A + 1.0) + (A - 1.0) * cw + sq;
        a1 = -2.0 * ((A - 1.0) + (A + 1.0) * cw);
        a2 = (A + 1.0) + (A - 1.0) * cw - sq;
    } else {
        const double sq = 2.0 * std::sqrt(A) * alpha;
        b0 = A * ((A + 1.0) + (A - 1.0) * cw + sq);
        b1 = -2.0 * A * ((A - 1.0) + (A + 1.0) * cw);
        b2 = A * ((A + 1.0) + (A - 1.0) * cw - sq);
        a0 = (A + 1.0) - (A - 1.0) * cw + sq;
        a1 = 2.0 * ((A - 1.0) - (A + 1.0) * cw);
        a2 = (A + 1.0) - (A - 1.0) * cw - sq;
    }
    const double w = 2.0 * 3.14159265358979323846 * static_cast<double>(fHz) / fs;
    const double c1 = std::cos(w), s1 = std::sin(w);
    const double c2 = std::cos(2.0 * w), s2 = std::sin(2.0 * w);
    const double numRe = b0 + b1 * c1 + b2 * c2;
    const double numIm = -b1 * s1 - b2 * s2;
    const double denRe = a0 + a1 * c1 + a2 * c2;
    const double denIm = -a1 * s1 - a2 * s2;
    const double mag2 = (numRe * numRe + numIm * numIm) / std::max(denRe * denRe + denIm * denIm, 1e-18);
    return static_cast<float>(10.0 * std::log10(std::max(mag2, 1e-12)));
}

}  // namespace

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
    ConfigStore::load(config_);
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
    if (config_.params.levelerStrength != LevelerStrength::Off) {
        preferredLevelerStrength_ = config_.params.levelerStrength;
    }
    engine_.prepare(48000);
    engine_.publishParams(config_.params);

    // Seed worker config mirrors before spawning controlThread_
    wPreferredVirtualId_ = config_.preferredVirtualSinkId;
    wPreferredPhysicalId_ = config_.preferredPhysicalOutputId;
    wOutputTarget_ = config_.params.outputTarget;
    wAutoRouteApps_ = config_.autoRouteApps;
    wGameProfiles71_ = config_.gameProfiles71;
    wOsdEnabled_ = config_.osdEnabled;
    wStartInGlobalMode_ = config_.globalSpatialMode;

    // 2. Shell UI (STA thread ONLY!): OSD, Tray icon, Global Hotkey
    osd_.create(hInst_);
    trayHotkey_.createTray(hwnd_);
    trayHotkey_.updateTrayTooltip(config_.params.spatialEnabled,
                                  AudioDeviceManager::utf8ToWide(ConfigStore::presetDisplayName(config_.activePreset)));
    hotkeyConflict_ = !trayHotkey_.registerHotkey(hwnd_, config_.hotkeyModifiers, config_.hotkeyVk);

    // 3. Launch dedicated MTA Control Worker Thread (ALL CoreAudio/WASAPI/WinRT work runs here!)
    controlStop_.store(false, std::memory_order_release);
    controlThread_ = std::thread(&SpatialStageApp::controlWorkerMain, this);
    postControlTask([this]() { workerInitializeAudio(); });

    lastSessionPoll_ = std::chrono::steady_clock::now();
    lastConfigSave_ = lastSessionPoll_;
    return true;
}

void SpatialStageApp::detachShellUi() {
    if (shellDetached_) return;
    shellDetached_ = true;
    trayHotkey_.unregisterHotkey(hwnd_);
    trayHotkey_.destroyTray();
    osd_.destroy();
}

void SpatialStageApp::shutdown() {
    if (shutdownDone_) return;
    shutdownDone_ = true;
    detachShellUi();

    if (configDirty_) {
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
    std::lock_guard<std::mutex> lk(osdMu_);
    pendingOsds_.push_back({title, subtitle, active});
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
        sharedSnap_.statusToastMsg = wStatusToastMsg_;
    }
    snapVersion_.fetch_add(1, std::memory_order_release);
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
    wSessions_ = sentinel_.enumerateSessions(wActiveVirtualId_);
    for (auto& s : wSessions_) {
        bool anyPersisted = false;
        if (!wGlobalModeRunning_ && !wActiveVirtualId_.empty()) {
            for (uint32_t pid : s.allPids) {
                if (router_.isProcessRoutedTo(pid, wActiveVirtualId_)) {
                    anyPersisted = true;
                    break;
                }
            }
        }
        s.isRoutedToVirtual = anyPersisted;
    }
    sessionPollQueued_.store(false, std::memory_order_release);
    publishSnapshotFromWorker();
}

void SpatialStageApp::workerPinExcludedAppsForGlobalMode() {
    if (!wGlobalModeRunning_ || wActivePhysicalId_.empty()) return;
    for (const auto& s : wSessions_) {
        if (s.isVoiceExcluded) {
            router_.routeProcessGroup(s.allPids, s.exeName, wActivePhysicalId_, false);
        }
    }
}

void SpatialStageApp::workerAutoRouteMatchingSessions() {
    if (wActiveVirtualId_.empty() || wGlobalModeRunning_) return;
    for (const auto& s : wSessions_) {
        if (s.isVoiceExcluded || s.isRoutedToVirtual) continue;
        const bool isAutoApp = containsW(wAutoRouteApps_, s.exeName);
        const bool isGame71  = containsW(wGameProfiles71_, s.exeName);
        if (isAutoApp || isGame71) {
            router_.routeProcessGroup(s.allPids, s.exeName, wActiveVirtualId_, isGame71);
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
// GUI-THREAD NON-BLOCKING CONTROL METHODS
// =============================================================================
void SpatialStageApp::pushParamsAndSave(bool saveToDisk) {
    engine_.publishParams(config_.params);
    configDirty_ = true;
    if (saveToDisk) {
        ConfigStore::save(config_);
        configDirty_ = false;
        lastConfigSave_ = std::chrono::steady_clock::now();
    }
}

void SpatialStageApp::toggleSpatialEnabled(bool showOsd) {
    config_.params.spatialEnabled = !config_.params.spatialEnabled;
    pushParamsAndSave(true);

    const std::wstring presetW = AudioDeviceManager::utf8ToWide(ConfigStore::presetDisplayName(config_.activePreset));
    trayHotkey_.updateTrayTooltip(config_.params.spatialEnabled, presetW);

    if (showOsd && config_.osdEnabled) {
        if (config_.params.spatialEnabled) {
            wchar_t sub[160];
            if (engine_.meters().activeNativeSurround.load(std::memory_order_relaxed)) {
                swprintf_s(sub, L"%ls  |  游戏多声道直通", presetW.c_str());
            } else if (config_.params.outputTarget != OutputTarget::Headphones) {
                swprintf_s(sub, L"%ls  |  家庭影院多声道", presetW.c_str());
            } else if (config_.params.engineMode == EngineMode::VirtualStereo20) {
                swprintf_s(sub, L"%ls  |  虚拟 2.0 音箱", presetW.c_str());
            } else if (config_.params.engineMode == EngineMode::WideStage71OBR ||
                       config_.params.engineMode == EngineMode::EaryRef) {
                swprintf_s(sub, L"%ls  |  %.0f° 虚拟 7.1 环绕", presetW.c_str(), config_.params.stretchMaxDeg);
            } else {
                swprintf_s(sub, L"%ls  |  %.0f° 全景空间声场", presetW.c_str(), config_.params.stretchMaxDeg);
            }
            osd_.showToast(L"空间环绕声已启用", sub, true);
        } else {
            osd_.showToast(L"空间环绕声已关闭", L"已切换为等响度原声立体声", false);
        }
    }
}

void SpatialStageApp::selectPreset(PresetId preset, bool showOsd) {
    config_.activePreset = preset;
    ConfigStore::applyPreset(preset, config_.params);
    if (config_.params.levelerStrength != LevelerStrength::Off) {
        preferredLevelerStrength_ = config_.params.levelerStrength;
    }
    pushParamsAndSave(true);

    const std::wstring presetW = AudioDeviceManager::utf8ToWide(ConfigStore::presetDisplayName(preset));
    trayHotkey_.updateTrayTooltip(config_.params.spatialEnabled, presetW);
    if (showOsd && config_.osdEnabled) {
        osd_.showToast(L"已切换声场预设", presetW, config_.params.spatialEnabled);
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
                                static_cast<int>(config_.activePreset), hkW);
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
        case kTrayCmdPreset0: selectPreset(PresetId::MusicWideStage, true); break;
        case kTrayCmdPreset1: selectPreset(PresetId::MusicConcertHall, true); break;
        case kTrayCmdPreset2: selectPreset(PresetId::MusicFull360, true); break;
        case kTrayCmdPreset3: selectPreset(PresetId::MovieLowLatency, true); break;
        case kTrayCmdPreset4: selectPreset(PresetId::Game71Precision, true); break;
        case kTrayCmdExit:
            requestExit();
            PostMessageW(hwnd_, WM_CLOSE, 0, 0);
            break;
        default:
            break;
    }
}

// Runs on STA GUI thread: ZERO blocking COM calls! Only pulls snapshot + drains OSD + schedules async poll!
void SpatialStageApp::tickPeriodic(bool windowVisible) {
    const uint64_t ver = snapVersion_.load(std::memory_order_acquire);
    if (ver != lastReadSnapVersion_) {
        std::lock_guard<std::mutex> lk(snapMu_);
        uiSnap_ = sharedSnap_;
        lastReadSnapVersion_ = ver;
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
    // Only poll audio sessions every 3.0s when window is visible AND on AppsGlobal page!
    // (When minimized/hidden or on other pages, event-driven IAudioSessionNotification handles everything at 0% idle CPU.)
    if (windowVisible && activePage_ == AppPage::AppsGlobal &&
        uiSnap_.audioInitialized && !sessionPollQueued_.load(std::memory_order_acquire) &&
        std::chrono::duration_cast<std::chrono::milliseconds>(now - lastSessionPoll_).count() > 3000) {
        sessionPollQueued_.store(true, std::memory_order_release);
        postControlTask([this]() { workerRefreshSessions(); });
        lastSessionPoll_ = now;
    }

    if (configDirty_ && std::chrono::duration_cast<std::chrono::milliseconds>(now - lastConfigSave_).count() > 1500) {
        ConfigStore::save(config_);
        configDirty_ = false;
        lastConfigSave_ = now;
    }
}

bool SpatialStageApp::openPeqFileDialog() {
    wchar_t fileBuf[MAX_PATH] = {};
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = hwnd_;
    ofn.lpstrFilter = L"AutoEq / EqualizerAPO PEQ (*.txt)\0*.txt\0All Files (*.*)\0*.*\0";
    ofn.lpstrFile = fileBuf;
    ofn.nMaxFile = MAX_PATH;
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST;
    if (!GetOpenFileNameW(&ofn)) return false;

    std::ifstream pf(fileBuf);
    if (!pf) return false;
    std::stringstream ss;
    ss << pf.rdbuf();
    if (EqBank::parseAutoEqText(ss.str(), config_.params) > 0) {
        config_.customPeqPath = fileBuf;
        config_.params.useCustomPeq = true;
        config_.params.eqEnabled = true;
        pushParamsAndSave(true);
        return true;
    }
    return false;
}

// =============================================================================
// 2.5D INTERACTIVE TRANSLUCENT ACOUSTIC DOME (DUAL-AXIS: WIDTH ARC + AMBIENCE HALO)
// =============================================================================
bool SpatialStageApp::drawSpatialRadar(float width, float height) {
    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    ImGui::InvisibleButton("##spatial_dome", ImVec2(width, height));
    const bool hovered = ImGui::IsItemHovered();
    const bool active = ImGui::IsItemActive();
    const bool activated = ImGui::IsItemActivated();
    ImDrawList* dl = ImGui::GetWindowDrawList();

    constexpr float kPi = 3.1415926535f;
    constexpr float kDeg2Rad = kPi / 180.0f;
    constexpr float kTiltSin = 0.80901699f;  // sin(54 deg) — nearly circular floor (1 : 0.81)
    constexpr float kTiltCos = 0.58778525f;  // cos(54 deg) — clear 3D dome crown arch
    constexpr float kAmbMinR = 1.00f;
    constexpr float kAmbMaxR = 1.26f;

    const bool enabled = config_.params.spatialEnabled;
    const bool isNative = (engine_.meters().activeNativeSurround.load(std::memory_order_relaxed) != 0);
    const bool isHt = (config_.params.outputTarget != OutputTarget::Headphones);
    const bool isStereo20 = !isNative && !isHt && (config_.params.engineMode == EngineMode::VirtualStereo20);
    const bool isContinuous3OA = !isNative && !isHt && (config_.params.engineMode == EngineMode::WideStage3OA);
    const bool isEaryMode = !isNative && !isHt && (config_.params.engineMode == EngineMode::EaryRef);
    const bool is51 = (isNative && bridge_.telemetry().captureChannels.load(std::memory_order_relaxed) == 6) ||
                      (isHt && config_.params.outputTarget == OutputTarget::HomeTheater51);

    const bool canDragWidth = enabled && !isNative && !isStereo20;
    const bool canDragAmb = enabled && !isNative && !isStereo20 && !isEaryMode;

    // Non-square dome canvas sizing: guaranteed zero clipping for dome apex, 150% halo, 180 deg grip & labels
    const float topPad = dp(28.0f);
    const float botPad = dp(24.0f);
    const float sidePad = dp(32.0f);
    const float R = std::max(dp(64.0f),
        std::min((width - 2.0f * sidePad) / (2.0f * kAmbMaxR),
                 (height - topPad - botPad) / (1.00f + kAmbMaxR * kTiltSin)));
    const ImVec2 c(std::round(p0.x + width * 0.5f),
                   std::round(p0.y + topPad + 1.00f * R));

    // Exact 2.5D orthographic projection: az=0 Front (+Y), +az Left (-X), -az Right (+X), z>=0 Up
    auto proj3D = [&](float xw, float yw, float zw) -> ImVec2 {
        return ImVec2(c.x + R * xw, c.y - R * (yw * kTiltSin + zw * kTiltCos));
    };
    auto projFloor = [&](float azRad, float rNorm) -> ImVec2 {
        return proj3D(-std::sin(azRad) * rNorm, std::cos(azRad) * rNorm, 0.0f);
    };
    auto projSphere = [&](float azRad, float elRad, float rNorm = 1.0f) -> ImVec2 {
        const float ce = std::cos(elRad);
        return proj3D(-std::sin(azRad) * ce * rNorm, std::cos(azRad) * ce * rNorm, std::sin(elRad) * rNorm);
    };

    const float displayDeg = isNative ? 135.0f : (isStereo20 ? 30.0f : config_.params.stretchMaxDeg);
    const float ambVal = std::clamp(config_.params.ambienceAmount, 0.0f, 1.5f);
    const float rAmb = kAmbMinR + (kAmbMaxR - kAmbMinR) * (ambVal / 1.5f);
    const float ambGripR = std::max(1.045f, rAmb);

    const ImVec2 hWidthL = projFloor( displayDeg * kDeg2Rad, 1.00f);
    const ImVec2 hWidthR = projFloor(-displayDeg * kDeg2Rad, 1.00f);
    const ImVec2 hAmbBot = projFloor(kPi, ambGripR);

    // Inverse plane hit-testing (Voronoi nearest-ring + latched drag axis)
    auto dist2D = [](ImVec2 a, ImVec2 b) -> float {
        return std::hypot(a.x - b.x, a.y - b.y);
    };
    auto hitTestAxis = [&](ImVec2 mp) -> DomeDragAxis {
        const float dx = (mp.x - c.x) / R;
        const float dy = -(mp.y - c.y) / (R * kTiltSin);
        const float rPlane = std::hypot(dx, dy);
        const float absDeg = std::abs(std::atan2(-dx, dy)) * (180.0f / kPi);

        // Priority 1: Prominent ◎ Width handles
        if (canDragWidth && (dist2D(mp, hWidthL) <= dp(17.0f) || dist2D(mp, hWidthR) <= dp(17.0f))) {
            return DomeDragAxis::Width;
        }
        // Priority 2: Dedicated 180° bottom radial Ambience grip ↕
        if (canDragAmb && dist2D(mp, hAmbBot) <= dp(19.0f)) {
            return DomeDragAxis::Ambience;
        }
        // Priority 3: Voronoi nearest-ring arbitration between Width arc (1.00) and Ambience halo (rAmb)
        const float dW = std::abs(rPlane - 1.00f);
        const float dA = std::abs(rPlane - rAmb);
        const bool nearWidthArc = canDragWidth && dW < 0.11f && absDeg <= displayDeg + 8.0f && absDeg >= 20.0f;
        const bool nearAmbRing = canDragAmb && dA < 0.11f && (rAmb > 1.035f || absDeg > displayDeg + 12.0f);
        if (nearWidthArc && nearAmbRing) {
            return (dW <= dA) ? DomeDragAxis::Width : DomeDragAxis::Ambience;
        }
        if (nearWidthArc) return DomeDragAxis::Width;
        if (nearAmbRing)  return DomeDragAxis::Ambience;
        return DomeDragAxis::None;
    };

    bool changed = false;
    const ImVec2 mousePos = ImGui::GetIO().MousePos;
    DomeDragAxis hoverAxis = hovered ? hitTestAxis(mousePos) : DomeDragAxis::None;

    if (hovered && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
        if (hoverAxis == DomeDragAxis::Width && canDragWidth) {
            config_.params.stretchMaxDeg = 135.0f;
            config_.activePreset = PresetId::Custom;
            changed = true;
            domeDragAxis_ = DomeDragAxis::None;
        } else if (hoverAxis == DomeDragAxis::Ambience && canDragAmb) {
            config_.params.ambienceAmount = 1.0f;
            config_.activePreset = PresetId::Custom;
            changed = true;
            domeDragAxis_ = DomeDragAxis::None;
        }
    } else if (activated) {
        domeDragAxis_ = hitTestAxis(mousePos);
    }

    if (!active) {
        domeDragAxis_ = DomeDragAxis::None;
    } else if (domeDragAxis_ != DomeDragAxis::None && ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
        const float dx = (mousePos.x - c.x) / R;
        const float dy = -(mousePos.y - c.y) / (R * kTiltSin);
        const float rPlane = std::hypot(dx, dy);
        if (domeDragAxis_ == DomeDragAxis::Width && canDragWidth && rPlane >= 0.15f) {
            const float rawDeg = std::clamp(std::abs(std::atan2(-dx, dy)) * (180.0f / kPi), 30.0f, 135.0f);
            float snapped = std::round(rawDeg);
            for (float snapPt : { 30.0f, 45.0f, 90.0f, 135.0f }) {
                if (std::abs(rawDeg - snapPt) < 1.8f) { snapped = snapPt; break; }
            }
            if (std::abs(snapped - config_.params.stretchMaxDeg) > 0.05f) {
                config_.params.stretchMaxDeg = snapped;
                config_.activePreset = PresetId::Custom;
                changed = true;
            }
        } else if (domeDragAxis_ == DomeDragAxis::Ambience && canDragAmb) {
            const float normAmb = std::clamp((rPlane - kAmbMinR) / (kAmbMaxR - kAmbMinR), 0.0f, 1.0f);
            float pct = std::round(normAmb * 150.0f);
            if (std::abs(pct - 100.0f) < 2.2f) pct = 100.0f;
            const float nextAmb = pct * 0.01f;
            if (std::abs(nextAmb - config_.params.ambienceAmount) > 0.002f) {
                config_.params.ambienceAmount = nextAmb;
                config_.activePreset = PresetId::Custom;
                changed = true;
            }
        }
    }

    const DomeDragAxis focusAxis = (domeDragAxis_ != DomeDragAxis::None) ? domeDragAxis_ : hoverAxis;
    const bool hiWidth = (focusAxis == DomeDragAxis::Width) || hoverReadoutWidth_;
    const bool hiAmb = (focusAxis == DomeDragAxis::Ambience) || hoverReadoutAmb_;

    if (hovered || domeDragAxis_ != DomeDragAxis::None) {
        if (focusAxis == DomeDragAxis::Width) {
            ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        } else if (focusAxis == DomeDragAxis::Ambience) {
            ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeNS);
        }
    }

    // Helper: feathered annulus quad-strip on floor plane (using exact TexUvWhitePixel)
    auto drawAmbienceHalf = [&](bool backHalf) {
        if (!canDragAmb) return;
        const ImVec2 uv = ImGui::GetFontTexUvWhitePixel();
        constexpr int kSteps = 44;
        const float aStart = backHalf ? -kPi * 0.5f : kPi * 0.5f;
        const float aEnd   = backHalf ?  kPi * 0.5f : kPi * 1.5f;

        if (rAmb > 1.005f) {
            const float boost = hiAmb ? 1.45f : 1.0f;
            const float amtFrac = std::clamp(ambVal / 1.5f, 0.0f, 1.0f);
            const ImU32 innerA = static_cast<ImU32>(std::clamp((18.0f + 44.0f * amtFrac) * boost, 0.0f, 120.0f));
            const ImU32 outerA = static_cast<ImU32>(std::clamp((4.0f + 14.0f * amtFrac) * boost, 0.0f, 45.0f));
            const ImU32 colIn  = IM_COL32(56, 198, 246, innerA);
            const ImU32 colOut = IM_COL32(124, 108, 246, outerA);

            dl->PrimReserve(kSteps * 6, (kSteps + 1) * 2);
            const ImDrawIdx base = static_cast<ImDrawIdx>(dl->_VtxCurrentIdx);
            for (int i = 0; i <= kSteps; ++i) {
                const float az = aStart + (aEnd - aStart) * (static_cast<float>(i) / kSteps);
                dl->PrimWriteVtx(projFloor(az, 1.00f), uv, colIn);
                dl->PrimWriteVtx(projFloor(az, rAmb),  uv, colOut);
            }
            for (int i = 0; i < kSteps; ++i) {
                const ImDrawIdx v0 = static_cast<ImDrawIdx>(base + i * 2);
                const ImDrawIdx v1 = static_cast<ImDrawIdx>(v0 + 1);
                const ImDrawIdx v2 = static_cast<ImDrawIdx>(v0 + 2);
                const ImDrawIdx v3 = static_cast<ImDrawIdx>(v0 + 3);
                dl->PrimWriteIdx(v0); dl->PrimWriteIdx(v1); dl->PrimWriteIdx(v3);
                dl->PrimWriteIdx(v0); dl->PrimWriteIdx(v3); dl->PrimWriteIdx(v2);
            }
        }

        // Delicate dashed luminous outer boundary ring
        constexpr int kDashes = 44;
        const ImU32 dashCol = hiAmb
            ? IM_COL32(120, 236, 255, 225)
            : (rAmb > 1.005f ? IM_COL32(94, 210, 246, 120) : IM_COL32(128, 152, 186, 65));
        const float dashTh = hiAmb ? dp(1.8f) : dp(1.2f);
        for (int d = 0; d < kDashes; ++d) {
            const float a0 = (static_cast<float>(d) / kDashes) * 2.0f * kPi;
            const float a1 = ((static_cast<float>(d) + 0.56f) / kDashes) * 2.0f * kPi;
            const float mid = 0.5f * (a0 + a1);
            const bool isBack = (std::cos(mid) > 0.0f);
            if (isBack != backHalf) continue;
            // Leave tiny clean gap right where the bottom 180 deg grip sits
            if (!backHalf && std::abs(std::sin(mid)) < 0.10f && std::cos(mid) < 0.0f) continue;
            ImVec2 dpts[4];
            for (int j = 0; j < 4; ++j) {
                dpts[j] = projFloor(a0 + (a1 - a0) * (j / 3.0f), rAmb);
            }
            dl->AddPolyline(dpts, 4, dashCol, dashTh, 0);
        }
    };

    // Helper: APL Virtuoso-style 3D oriented miniature studio monitor facing center (0,0,0)
    auto drawSpeaker3D = [&](float azDeg, float energy, ImU32 accentCol) {
        const float az = azDeg * kDeg2Rad;
        const float rSpk = 1.115f;  // Cleanly outside R=1.00 width arc & ◎ handles (zero overlap at ±30°/±90°/±135°!)
        const float px = -std::sin(az) * rSpk;
        const float py =  std::cos(az) * rSpk;
        // Forward inward toward listener & tangent right
        const float fx =  std::sin(az), fy = -std::cos(az);
        const float tx =  std::cos(az), ty =  std::sin(az);

        const float hw = 0.072f;
        const float hd = 0.048f;
        const float zBot = -0.015f;
        const float zTop =  0.112f;

        auto corner = [&](float sT, float sF, float z) -> ImVec2 {
            return proj3D(px + tx * (sT * hw) + fx * (sF * hd),
                          py + ty * (sT * hw) + fy * (sF * hd), z);
        };

        // Front face (+hd inward), Back face (-hd outward)
        const ImVec2 flB = corner(-1, +1, zBot), frB = corner(+1, +1, zBot);
        const ImVec2 flT = corner(-1, +1, zTop), frT = corner(+1, +1, zTop);
        const ImVec2 blB = corner(-1, -1, zBot), brB = corner(+1, -1, zBot);
        const ImVec2 blT = corner(-1, -1, zTop), brT = corner(+1, -1, zTop);

        const float glow = std::clamp(energy, 0.0f, 1.0f);
        const ImU32 cabDark  = IM_COL32(20, 28, 44, 246);
        const ImU32 cabSide  = IM_COL32(28, 39, 60, 246);
        const ImU32 cabTop   = IM_COL32(40, 54, 80, 246);
        const ImU32 cabLine  = IM_COL32(132, 162, 204, 195);
        const ImU32 edgeCol  = (accentCol & 0x00FFFFFFu) | (static_cast<ImU32>(145 + 110 * glow) << 24);
        const ImU32 glowFill = (accentCol & 0x00FFFFFFu) | (static_cast<ImU32>(80 + 175 * glow) << 24);

        // Soft floor contact shadow
        dl->AddEllipseFilled(proj3D(px, py, 0.0f), ImVec2(R * 0.092f, R * 0.060f), IM_COL32(4, 7, 14, 145), 0.0f, 16);

        // Determine visible vertical side faces based on orthographic view direction (looking from -Y, +Z toward +Y)
        const bool frontClear = (fy < -0.25f);  // Front speakers (C, FL, FR) show full front baffle
        const bool backVisible = (fy > -0.15f);

        if (backVisible) {
            dl->AddQuadFilled(blB, brB, brT, blT, cabDark);
            dl->AddQuad(blB, brB, brT, blT, IM_COL32(102, 126, 162, 165), dp(1.0f));
        }
        // Left & right side walls (draw both with subtle outline so side speakers SL/SR pop cleanly!)
        dl->AddQuadFilled(blB, flB, flT, blT, cabSide);
        dl->AddQuad(blB, flB, flT, blT, IM_COL32(102, 126, 162, 150), dp(1.0f));
        dl->AddQuadFilled(brB, frB, frT, brT, cabSide);
        dl->AddQuad(brB, frB, frT, brT, IM_COL32(102, 126, 162, 150), dp(1.0f));

        // Top cabinet face (always visible from 54 deg above)
        dl->AddQuadFilled(flT, frT, brT, blT, cabTop);
        dl->AddQuad(flT, frT, brT, blT, cabLine, dp(1.1f));

        // Front acoustic baffle (glowing studio monitor face pointing inward)
        if (frontClear) {
            dl->AddQuadFilled(flB, frB, frT, flT, IM_COL32(14, 24, 40, 250));
            dl->AddQuad(flB, frB, frT, flT, edgeCol, dp(1.45f));
            const ImVec2 midF = proj3D(px + fx * hd, py + fy * hd, 0.5f * (zBot + zTop));
            if (glow > 0.06f) {
                dl->AddCircleFilled(midF, dp(6.5f + 4.5f * glow), (accentCol & 0x00FFFFFFu) | (static_cast<ImU32>(46 * glow) << 24), 16);
            }
            dl->AddCircleFilled(midF, dp(3.0f + 1.1f * glow), glowFill, 14);
            dl->AddCircle(midF, dp(4.5f), edgeCol, 14, dp(1.05f));
        } else {
            // Side (SL/SR) & Rear (RL/RR) speakers: crisp APL-style glowing inward rim + directional top chevron!
            if (fy < 0.20f) {
                dl->AddQuadFilled(flB, frB, frT, flT, IM_COL32(16, 28, 46, 248));
                dl->AddQuad(flB, frB, frT, flT, edgeCol, dp(1.35f));
            }
            dl->AddLine(flT, frT, edgeCol, dp(2.2f));
            const ImVec2 tip = proj3D(px + fx * (hd * 0.68f), py + fy * (hd * 0.68f), zTop);
            const ImVec2 bL  = proj3D(px - tx * (hw * 0.48f) - fx * (hd * 0.28f), py - ty * (hw * 0.48f) - fy * (hd * 0.28f), zTop);
            const ImVec2 bR  = proj3D(px + tx * (hw * 0.48f) - fx * (hd * 0.28f), py + ty * (hw * 0.48f) - fy * (hd * 0.28f), zTop);
            dl->AddTriangleFilled(tip, bL, bR, glowFill);
        }
    };

    // =========================================================================
    // LAYER 1 (FAR): Back-half of outer atmosphere halo ring (behind glass dome)
    // =========================================================================
    drawAmbienceHalf(true);

    // =========================================================================
    // LAYER 2: Obsidian floor disc + concentric grids + subtle cross-axes
    // =========================================================================
    const float floorRx = R;
    const float floorRy = R * kTiltSin;
    if (enabled) {
        dl->AddEllipseFilled(c, ImVec2(floorRx + dp(10), floorRy + dp(8)),
                             isNative ? IM_COL32(52, 211, 153, 12) : IM_COL32(38, 216, 246, 12), 0.0f, 64);
    }
    dl->AddEllipseFilled(c, ImVec2(floorRx, floorRy), IM_COL32(11, 16, 26, 224), 0.0f, 64);
    dl->AddEllipse(c, ImVec2(floorRx, floorRy),
                   enabled ? IM_COL32(255, 255, 255, 38) : IM_COL32(255, 255, 255, 24), 0.0f, 64, dp(1.2f));
    dl->AddEllipse(c, ImVec2(floorRx * 0.66f, floorRy * 0.66f), IM_COL32(255, 255, 255, 18), 0.0f, 52, 1.0f);
    dl->AddEllipse(c, ImVec2(floorRx * 0.33f, floorRy * 0.33f), IM_COL32(255, 255, 255, 14), 0.0f, 36, 1.0f);
    dl->AddLine(proj3D(-1.0f, 0.0f, 0.0f), proj3D(1.0f, 0.0f, 0.0f), IM_COL32(255, 255, 255, 14), 1.0f);
    dl->AddLine(proj3D(0.0f, -1.0f, 0.0f), proj3D(0.0f, 1.0f, 0.0f), IM_COL32(255, 255, 255, 14), 1.0f);

    // =========================================================================
    // LAYER 3: 2.5D Translucent Glass Dome Shell (Back ribs + dome arch silhouette)
    // =========================================================================
    const bool showDomeShell = enabled && !isStereo20;
    if (showDomeShell) {
        const ImU32 domeRimCol = isContinuous3OA ? IM_COL32(126, 214, 250, 56) : IM_COL32(160, 185, 220, 26);
        const ImU32 domeLatCol = isContinuous3OA ? IM_COL32(142, 178, 250, 34) : IM_COL32(150, 175, 210, 16);
        const ImU32 domeRibCol = isContinuous3OA ? IM_COL32(142, 182, 250, 28) : IM_COL32(150, 175, 210, 14);

        // Outer glass dome silhouette semicircle arching overhead from (-R, 0) to (+R, 0)
        dl->PathClear();
        dl->PathArcTo(c, R, kPi, 2.0f * kPi, 48);
        dl->PathStroke(domeRimCol, dp(1.25f), 0);

        // Two translucent upper latitude rings (el = 32 deg, 62 deg)
        for (float elDeg : { 32.0f, 62.0f }) {
            const float el = elDeg * kDeg2Rad;
            const float ce = std::cos(el);
            const float se = std::sin(el);
            const ImVec2 latC(c.x, c.y - R * se * kTiltCos);
            dl->AddEllipse(latC, ImVec2(R * ce, R * ce * kTiltSin), domeLatCol, 0.0f, 48, 1.0f);
        }

        // Subtle meridian ribs curving up to dome zenith
        const float ribDegs[4] = { 0.0f, 90.0f, -90.0f, 180.0f };
        for (float azD : ribDegs) {
            const float az = azD * kDeg2Rad;
            ImVec2 rpts[17];
            for (int i = 0; i <= 16; ++i) {
                rpts[i] = projSphere(az, (static_cast<float>(i) / 16.0f) * (kPi * 0.5f));
            }
            dl->AddPolyline(rpts, 17, domeRibCol, 1.0f, 0);
        }
    }

    // Explicit speaker layouts with exact radarEma sector binding (C4 fix!)
    struct SpkSpec { float deg; int secIdx; };
    std::vector<SpkSpec> speakers;
    const ImU32 spkAccent = isNative ? kColGreen : kColCyan;
    if (enabled && !isContinuous3OA) {
        if (isStereo20) {
            speakers = { { 30.0f, 3 }, { -30.0f, 29 } };
        } else if (is51) {
            speakers = { { 0.0f, 0 }, { 30.0f, 3 }, { -30.0f, 29 }, { 110.0f, 8 }, { -110.0f, 24 } };
        } else {
            speakers = { { 0.0f, 0 }, { 30.0f, 3 }, { -30.0f, 29 }, { 90.0f, 8 }, { -90.0f, 24 }, { 135.0f, 12 }, { -135.0f, 20 } };
        }
    }

    // =========================================================================
    // LAYER 4: Back-half oriented APL speakers (y_w > 0: C, FL, FR)
    // =========================================================================
    for (const auto& sp : speakers) {
        if (std::cos(sp.deg * kDeg2Rad) > 0.05f) {
            drawSpeaker3D(sp.deg, telDisp_.radarEma[sp.secIdx], spkAccent);
        }
    }

    // =========================================================================
    // LAYER 5: Active Soundfield Energy OR Spatial-OFF Horizontal L/R Bars
    // =========================================================================
    if (!enabled) {
        // Honest Spatial-OFF visual: NO 3OA/7.1 grey surround field!
        // Symmetric horizontal L/R real-time capsule level bars radiating from earcups along centerline
        const float earGap = dp(21.0f);
        const float maxBarW = std::max(dp(36.0f), R - earGap - dp(14.0f));
        const float barH = dp(10.0f);
        const float segGap = dp(3.0f);
        constexpr int kSegs = 10;
        const float segW = std::max(dp(3.0f), (maxBarW - segGap * (kSegs - 1)) / kSegs);

        auto drawLRBar = [&](float dirX, float normVal) {
            for (int i = 0; i < kSegs; ++i) {
                const float frac = static_cast<float>(i + 1) / kSegs;
                const float segStart = earGap + i * (segW + segGap);
                const float xA = c.x + dirX * segStart;
                const float xB = c.x + dirX * (segStart + segW);
                const float xMin = std::min(xA, xB);
                const float xMax = std::max(xA, xB);
                // Tapered gentle height profile
                const float hScale = 1.0f - 0.18f * (static_cast<float>(i) / kSegs);
                const float hh = barH * 0.5f * hScale;

                const bool lit = (normVal >= frac - 0.04f);
                const float partial = std::clamp((normVal - (frac - 1.0f / kSegs)) * kSegs, 0.0f, 1.0f);
                ImU32 col = IM_COL32(255, 255, 255, 18);
                if (lit || partial > 0.05f) {
                    const float intensity = lit ? 1.0f : partial;
                    const int rC = static_cast<int>(185 + 45 * (1.0f - frac));
                    const int gC = static_cast<int>(200 + 35 * (1.0f - frac));
                    const int bC = static_cast<int>(222 + 25 * (1.0f - frac));
                    const int aC = static_cast<int>(55 + 175 * intensity);
                    col = IM_COL32(rC, gC, bC, aC);
                }
                dl->AddRectFilled(ImVec2(xMin, c.y - hh), ImVec2(xMax, c.y + hh), col, dp(2.5f));
            }
        };
        drawLRBar(-1.0f, telDisp_.outPeakLEma);
        drawLRBar(+1.0f, telDisp_.outPeakREma);
    } else if (isContinuous3OA) {
        // WideStage 3OA: Continuous 96-point Catmull-Rom polar aurora cloud + 3D upper dome height veil!
        constexpr int kSmoothPts = 96;
        ImVec2 floorPts[kSmoothPts];
        ImVec2 upperPts[kSmoothPts];
        ImU32  floorCols[kSmoothPts];
        ImU32  upperCols[kSmoothPts];

        auto sampleCatmull = [&](float tSec) -> float {
            const int i1 = static_cast<int>(std::floor(tSec)) & (kRadarSectors - 1);
            const int i0 = (i1 - 1 + kRadarSectors) & (kRadarSectors - 1);
            const int i2 = (i1 + 1) & (kRadarSectors - 1);
            const int i3 = (i1 + 2) & (kRadarSectors - 1);
            const float f = tSec - std::floor(tSec);
            const float f2 = f * f, f3 = f2 * f;
            const float p0v = telDisp_.radarEma[i0];
            const float p1v = telDisp_.radarEma[i1];
            const float p2v = telDisp_.radarEma[i2];
            const float p3v = telDisp_.radarEma[i3];
            const float v = 0.5f * ((2.0f * p1v) +
                                    (-p0v + p2v) * f +
                                    (2.0f * p0v - 5.0f * p1v + 4.0f * p2v - p3v) * f2 +
                                    (-p0v + 3.0f * p1v - 3.0f * p2v + p3v) * f3);
            return std::clamp(v, 0.0f, 1.0f);  // M2 fix: prevent negative-radius bow-tie overshoot!
        };

        float maxEnergy = 0.0f;
        const float heightLift = 0.14f + 0.42f * std::clamp(config_.params.heightAmount, 0.0f, 1.0f);
        for (int i = 0; i < kSmoothPts; ++i) {
            const float frac = static_cast<float>(i) / kSmoothPts;
            const float az = frac * 2.0f * kPi;
            const float val = sampleCatmull(frac * kRadarSectors);
            maxEnergy = std::max(maxEnergy, val);

            const float rFloor = 0.14f + 0.82f * val;
            floorPts[i] = projFloor(az, rFloor);
            floorCols[i] = IM_COL32(38, 216, 246, static_cast<ImU32>(22 + 128 * val));

            // 3D dome elevation crest: lifts energy smoothly upward inside the glass dome
            const float rUpper = 0.10f + 0.62f * val;
            const float zUpper = heightLift * (0.20f + 0.80f * val);
            upperPts[i] = proj3D(-std::sin(az) * rUpper, std::cos(az) * rUpper, zUpper);
            upperCols[i] = IM_COL32(132, 128, 250, static_cast<ImU32>(10 + 72 * val));
        }

        if (maxEnergy > 0.015f) {
            const ImVec2 uv = ImGui::GetFontTexUvWhitePixel();
            const float envA = std::clamp(maxEnergy * 3.5f, 0.0f, 1.0f);

            // 1) Floor radial-gradient triangle fan (translucent center -> luminous cyan perimeter)
            {
                dl->PrimReserve(kSmoothPts * 3, kSmoothPts + 1);
                const ImDrawIdx base = static_cast<ImDrawIdx>(dl->_VtxCurrentIdx);
                dl->PrimWriteVtx(c, uv, IM_COL32(38, 216, 246, static_cast<ImU32>(16 * envA)));
                for (int i = 0; i < kSmoothPts; ++i) dl->PrimWriteVtx(floorPts[i], uv, floorCols[i]);
                for (int i = 0; i < kSmoothPts; ++i) {
                    dl->PrimWriteIdx(base);
                    dl->PrimWriteIdx(static_cast<ImDrawIdx>(base + 1 + i));
                    dl->PrimWriteIdx(static_cast<ImDrawIdx>(base + 1 + ((i + 1) % kSmoothPts)));
                }
            }

            // 2) Crisp anti-aliased glowing aurora rim + soft outer bloom
            dl->AddPolyline(floorPts, kSmoothPts, IM_COL32(38, 216, 246, static_cast<ImU32>(48 * envA)), dp(5.0f), ImDrawFlags_Closed);
            dl->AddPolyline(floorPts, kSmoothPts, IM_COL32(106, 236, 255, static_cast<ImU32>(210 * envA)), dp(1.8f), ImDrawFlags_Closed);

            // 3) 3D upper-dome translucent violet-cyan height veil (native 3D sphere representation!)
            const ImVec2 domeCrestC = proj3D(0.0f, 0.0f, heightLift * (0.45f + 0.55f * maxEnergy));
            {
                dl->PrimReserve(kSmoothPts * 3, kSmoothPts + 1);
                const ImDrawIdx base = static_cast<ImDrawIdx>(dl->_VtxCurrentIdx);
                dl->PrimWriteVtx(domeCrestC, uv, IM_COL32(160, 152, 255, static_cast<ImU32>(42 * envA)));
                for (int i = 0; i < kSmoothPts; ++i) dl->PrimWriteVtx(upperPts[i], uv, upperCols[i]);
                for (int i = 0; i < kSmoothPts; ++i) {
                    dl->PrimWriteIdx(base);
                    dl->PrimWriteIdx(static_cast<ImDrawIdx>(base + 1 + i));
                    dl->PrimWriteIdx(static_cast<ImDrawIdx>(base + 1 + ((i + 1) % kSmoothPts)));
                }
            }
            dl->AddPolyline(upperPts, kSmoothPts, IM_COL32(168, 178, 255, static_cast<ImU32>(105 * envA)), dp(1.25f), ImDrawFlags_Closed);
        }
    } else {
        // Discrete multi-speaker modes (7.1 / 5.1 / 2.0): clean radial-gradient wide speaker wedges
        const ImVec2 uv = ImGui::GetFontTexUvWhitePixel();
        const float halfW = (isStereo20 ? 15.0f : 11.5f) * kDeg2Rad;
        constexpr int kWedgeSegs = 10;
        const ImU32 baseRgb = isNative ? IM_COL32(52, 211, 153, 0) : IM_COL32(38, 216, 246, 0);

        for (const auto& sp : speakers) {
            const float norm = telDisp_.radarEma[sp.secIdx];
            if (norm < 0.02f) continue;
            const float azC = sp.deg * kDeg2Rad;
            const float rLen = 0.22f + 0.75f * norm;
            const ImU32 colC = baseRgb | (static_cast<ImU32>(18 + 25 * norm) << 24);
            const ImU32 colE = baseRgb | (static_cast<ImU32>(52 + 135 * norm) << 24);

            dl->PrimReserve(kWedgeSegs * 3, kWedgeSegs + 2);
            const ImDrawIdx base = static_cast<ImDrawIdx>(dl->_VtxCurrentIdx);
            dl->PrimWriteVtx(c, uv, colC);
            ImVec2 arcPts[kWedgeSegs + 1];
            for (int i = 0; i <= kWedgeSegs; ++i) {
                const float a = (azC - halfW) + (2.0f * halfW) * (static_cast<float>(i) / kWedgeSegs);
                arcPts[i] = projFloor(a, rLen);
                dl->PrimWriteVtx(arcPts[i], uv, colE);
            }
            for (int i = 0; i < kWedgeSegs; ++i) {
                dl->PrimWriteIdx(base);
                dl->PrimWriteIdx(static_cast<ImDrawIdx>(base + 1 + i));
                dl->PrimWriteIdx(static_cast<ImDrawIdx>(base + 2 + i));
            }
            dl->AddPolyline(arcPts, kWedgeSegs + 1, baseRgb | (static_cast<ImU32>(110 + 130 * norm) << 24), dp(1.6f), 0);
        }
    }

    // =========================================================================
    // LAYER 6: Central Listener Head (+ Headphones unless Home Theater mode)
    // =========================================================================
    const float hr = dp(13.5f);
    dl->AddCircleFilled(c, hr, IM_COL32(20, 26, 40, 255), 28);
    dl->AddCircle(c, hr, enabled ? (isNative ? kColGreen : kColCyan) : IM_COL32(138, 152, 176, 195), 28, dp(1.65f));
    dl->AddTriangleFilled(ImVec2(c.x, c.y - hr - dp(4.8f)),
                          ImVec2(c.x - dp(4.0f), c.y - hr + dp(0.6f)),
                          ImVec2(c.x + dp(4.0f), c.y - hr + dp(0.6f)),
                          enabled ? (isNative ? kColGreen : kColCyanBright) : kColTextSecondary);
    if (!isHt) {
        const ImU32 cupCol = enabled ? IM_COL32(222, 234, 248, 232) : IM_COL32(182, 194, 214, 210);
        dl->AddRectFilled(ImVec2(c.x - hr - dp(4.4f), c.y - dp(6.0f)),
                          ImVec2(c.x - hr - dp(0.6f), c.y + dp(6.0f)), cupCol, dp(2.2f));
        dl->AddRectFilled(ImVec2(c.x + hr + dp(0.6f), c.y - dp(6.0f)),
                          ImVec2(c.x + hr + dp(4.4f), c.y + dp(6.0f)), cupCol, dp(2.2f));
    }

    // =========================================================================
    // LAYER 7: Front-half oriented APL speakers (y_w <= 0: SL, SR, RL, RR)
    // =========================================================================
    for (const auto& sp : speakers) {
        if (std::cos(sp.deg * kDeg2Rad) <= 0.05f) {
            drawSpeaker3D(sp.deg, telDisp_.radarEma[sp.secIdx], spkAccent);
        }
    }

    // =========================================================================
    // LAYER 8: Front-half of outer atmosphere halo ring (in front of floor)
    // =========================================================================
    drawAmbienceHalf(false);

    // =========================================================================
    // LAYER 9: Interactive Width Arc (±stretchMaxDeg) + Topmost ◎ & ↕ Handles
    // =========================================================================
    if (enabled) {
        // Subtle dark track slot for full 30..135 deg adjustable span
        if (canDragWidth) {
            ImVec2 trPts[49];
            for (int i = 0; i <= 48; ++i) {
                const float deg = -135.0f + 270.0f * (static_cast<float>(i) / 48.0f);
                trPts[i] = projFloor(deg * kDeg2Rad, 1.00f);
            }
            dl->AddPolyline(trPts, 49, IM_COL32(120, 145, 180, hiWidth ? 95 : 52), dp(3.0f), 0);
        }

        // Glowing active expansion arc along equator
        const ImU32 arcCol = isNative ? kColGreen : (hiWidth ? kColCyanBright : kColCyan);
        constexpr int kArcSegs = 56;
        ImVec2 actPts[kArcSegs + 1];
        for (int i = 0; i <= kArcSegs; ++i) {
            const float deg = -displayDeg + (2.0f * displayDeg) * (static_cast<float>(i) / kArcSegs);
            actPts[i] = projFloor(deg * kDeg2Rad, 1.00f);
        }
        dl->AddPolyline(actPts, kArcSegs + 1, (arcCol & 0x00FFFFFFu) | (static_cast<ImU32>(hiWidth ? 90 : 52) << 24),
                        dp(hiWidth ? 7.5f : 5.5f), 0);
        dl->AddPolyline(actPts, kArcSegs + 1, arcCol, dp(hiWidth ? 3.2f : 2.5f), 0);

        // Soft reference angle ticks when hovering/dragging width
        if (canDragWidth && hiWidth) {
            ImGui::PushFont(fonts_.mono ? fonts_.mono : fonts_.regular, 12.5f);
            for (float tickDeg : { 30.0f, 90.0f, 135.0f }) {
                for (float sgn : { 1.0f, -1.0f }) {
                    const float a = sgn * tickDeg * kDeg2Rad;
                    dl->AddLine(projFloor(a, 0.94f), projFloor(a, 1.05f), IM_COL32(160, 226, 255, 155), dp(1.4f));
                }
            }
            ImGui::PopFont();
        }

        // Prominent ◎ draggable handles at both ends of Width arc (always topmost!)
        if (canDragWidth) {
            const float outR = dp(hiWidth ? 9.5f : 7.8f);
            const float inR  = dp(hiWidth ? 3.6f : 3.0f);
            for (const ImVec2& hp : { hWidthL, hWidthR }) {
                if (hiWidth) {
                    dl->AddCircleFilled(hp, outR + dp(4.5f), IM_COL32(38, 216, 246, 52), 24);
                }
                dl->AddCircleFilled(hp, outR, IM_COL32(14, 21, 34, 248), 24);
                dl->AddCircle(hp, outR, hiWidth ? kColCyanBright : kColCyan, 24, dp(1.85f));
                dl->AddCircleFilled(hp, inR, hiWidth ? kColCyanBright : kColCyan, 16);
            }
        }

        // Dedicated bottom 180° radial grip ↕ for outer Ambience halo ring
        if (canDragAmb) {
            const float pillW = dp(hiAmb ? 26.0f : 22.0f);
            const float pillH = dp(hiAmb ? 14.0f : 12.0f);
            const ImVec2 gp0(hAmbBot.x - pillW * 0.5f, hAmbBot.y - pillH * 0.5f);
            const ImVec2 gp1(hAmbBot.x + pillW * 0.5f, hAmbBot.y + pillH * 0.5f);
            if (hiAmb) {
                dl->AddRectFilled(ImVec2(gp0.x - dp(3), gp0.y - dp(3)), ImVec2(gp1.x + dp(3), gp1.y + dp(3)),
                                  IM_COL32(124, 152, 255, 52), pillH);
            }
            dl->AddRectFilled(gp0, gp1, IM_COL32(16, 23, 38, 245), pillH * 0.5f);
            dl->AddRect(gp0, gp1, hiAmb ? kColCyanBright : IM_COL32(118, 200, 245, 195), pillH * 0.5f, 0, dp(1.4f));
            // Subtle up/down radial chevrons inside grip
            const ImU32 chevCol = hiAmb ? kColCyanBright : IM_COL32(168, 216, 245, 220);
            const float cw = dp(3.6f), ch = dp(2.4f);
            dl->AddLine(ImVec2(hAmbBot.x - cw, hAmbBot.y - dp(1.2f)), ImVec2(hAmbBot.x, hAmbBot.y - dp(1.2f) - ch), chevCol, dp(1.3f));
            dl->AddLine(ImVec2(hAmbBot.x + cw, hAmbBot.y - dp(1.2f)), ImVec2(hAmbBot.x, hAmbBot.y - dp(1.2f) - ch), chevCol, dp(1.3f));
            dl->AddLine(ImVec2(hAmbBot.x - cw, hAmbBot.y + dp(1.2f)), ImVec2(hAmbBot.x, hAmbBot.y + dp(1.2f) + ch), chevCol, dp(1.3f));
            dl->AddLine(ImVec2(hAmbBot.x + cw, hAmbBot.y + dp(1.2f)), ImVec2(hAmbBot.x, hAmbBot.y + dp(1.2f) + ch), chevCol, dp(1.3f));
        }
    }

    // =========================================================================
    // LAYER 10: Compass Labels (Guaranteed outside dome apex & 150% halo!)
    // =========================================================================
    ImGui::PushFont(fonts_.mono ? fonts_.mono : fonts_.regular, 16.5f);
    const ImVec2 sz0 = ImGui::CalcTextSize("0°");
    const ImVec2 szL = ImGui::CalcTextSize("L");
    const ImVec2 szR = ImGui::CalcTextSize("R");
    const float topRimY = c.y - std::max(1.00f, kAmbMaxR * kTiltSin) * R;
    dl->AddText(ImVec2(c.x - sz0.x * 0.5f, topRimY - sz0.y - dp(5.0f)), kColTextSecondary, "0°");
    dl->AddText(ImVec2(c.x - kAmbMaxR * R - szL.x - dp(8.0f), c.y - szL.y * 0.5f), kColTextSecondary, "L");
    dl->AddText(ImVec2(c.x + kAmbMaxR * R + dp(8.0f), c.y - szR.y * 0.5f), kColTextSecondary, "R");
    ImGui::PopFont();

    // Helpful contextual tooltips while hovering or dragging
    if (hovered && domeDragAxis_ == DomeDragAxis::None) {
        if (hoverAxis == DomeDragAxis::Width) {
            ImGui::SetTooltip("声场展开宽度：%.0f°\n沿圆周拖动两端圆点调节（双击恢复 135°）", config_.params.stretchMaxDeg);
        } else if (hoverAxis == DomeDragAxis::Ambience) {
            ImGui::SetTooltip("空间氛围感：%.0f%%\n内外拖动外侧虚环调节（双击恢复 100%%）", config_.params.ambienceAmount * 100.0f);
        }
    } else if (domeDragAxis_ == DomeDragAxis::Width) {
        ImGui::SetTooltip("声场宽度：%.0f°", config_.params.stretchMaxDeg);
    } else if (domeDragAxis_ == DomeDragAxis::Ambience) {
        ImGui::SetTooltip("空间氛围：%.0f%%", config_.params.ambienceAmount * 100.0f);
    }

    return changed;
}

void SpatialStageApp::drawCombinedEqPlot(float width, float height) {
    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    ImGui::InvisibleButton("##eq_plot", ImVec2(width, height));
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 p1(p0.x + width, p0.y + height);

    dl->AddRectFilled(p0, p1, IM_COL32(12, 16, 26, 175), dp(8.0f));
    dl->AddRect(p0, p1, kColHairline, dp(8.0f));

    const float midY = p0.y + height * 0.5f;
    dl->AddLine(ImVec2(p0.x + dp(6), midY), ImVec2(p1.x - dp(6), midY), IM_COL32(255, 255, 255, 36), 1.0f);
    dl->AddLine(ImVec2(p0.x + dp(6), p0.y + height * 0.25f), ImVec2(p1.x - dp(6), p0.y + height * 0.25f), kColHairline, 1.0f);
    dl->AddLine(ImVec2(p0.x + dp(6), p0.y + height * 0.75f), ImVec2(p1.x - dp(6), p0.y + height * 0.75f), kColHairline, 1.0f);

    const float logMin = std::log10(20.0f), logMax = std::log10(20000.0f);
    for (float gf : {100.0f, 1000.0f, 10000.0f}) {
        const float tx = (std::log10(gf) - logMin) / (logMax - logMin);
        const float x = p0.x + tx * width;
        dl->AddLine(ImVec2(x, p0.y + dp(6)), ImVec2(x, p1.y - dp(6)), kColHairline, 1.0f);
    }

    const auto& p = config_.params;
    const float str = std::clamp(p.eqStrength, 0.0f, 1.0f);
    constexpr int N = 80;
    ImVec2 pts[N];
    for (int i = 0; i < N; ++i) {
        const float t = static_cast<float>(i) / static_cast<float>(N - 1);
        const float fHz = std::pow(10.0f, logMin + t * (logMax - logMin));
        float totalDb = 0.0f;
        if (p.eqEnabled) {
            if (p.useCustomPeq) {
                for (int b = 0; b < p.customPeqCount && b < kMaxCustomPeqBands; ++b) {
                    if (p.customPeq[b].enabled) {
                        totalDb += biquadMagDb(p.customPeq[b].type, p.customPeq[b].freqHz,
                                               p.customPeq[b].gainDb * str, p.customPeq[b].q, fHz);
                    }
                }
            } else {
                for (int b = 0; b < kNumGraphicEqBands; ++b) {
                    totalDb += biquadMagDb(0, kGraphicEqFreqs[b], p.graphicGainsDb[b] * str, 1.41f, fHz);
                }
            }
            totalDb += biquadMagDb(1, 105.0f, p.bassShelfDb * str, 0.707f, fHz);
            totalDb += biquadMagDb(2, 5000.0f, p.trebleShelfDb * str, 0.707f, fHz);
        }
        const float clamped = std::clamp(totalDb, -12.0f, 12.0f);
        pts[i] = ImVec2(p0.x + t * width, midY - (clamped / 12.0f) * (height * 0.44f));
    }

    if (p.eqEnabled) {
        for (int i = 0; i < N - 1; ++i) {
            dl->AddQuadFilled(pts[i], pts[i + 1], ImVec2(pts[i + 1].x, midY), ImVec2(pts[i].x, midY),
                              IM_COL32(38, 216, 246, 30));
        }
    }
    dl->AddPolyline(pts, N, p.eqEnabled ? kColCyan : IM_COL32(120, 134, 158, 130), dp(2.2f), 0);
}

// =============================================================================
// TOP HEADER BAR (DOLBY-SYMMETRIC: LOGO + 4 BIG TABS + SETTINGS GEAR)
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
    ImGui::PushFont(fonts_.bold ? fonts_.bold : fonts_.regular, 23.0f);
    const ImVec2 brandTs = ImGui::CalcTextSize("SpatialStage");
    dl->AddText(ImVec2(winP0.x + dp(56), cy - brandTs.y * 0.5f), kColTextPrimary, "SpatialStage");
    ImGui::PopFont();

    const float gearW = dp(38.0f);
    const float rightClusterW = gearW + dp(24.0f);

    const char* tabLabels[4] = { "空间声场", "均衡器", "应用与全局", "高级调音" };
    ImGui::PushFont(fonts_.bold ? fonts_.bold : fonts_.regular, 22.0f);
    float totalTabsW = 0.0f;
    for (int i = 0; i < 4; ++i) totalTabsW += ImGui::CalcTextSize(tabLabels[i]).x + dp(22.0f);
    const float tabGap = dp(20.0f);
    totalTabsW += tabGap * 3.0f;

    const float minTabStart = dp(228.0f);
    const float maxTabEnd = std::max(minTabStart + totalTabsW, winW - rightClusterW - dp(16.0f));
    const float centeredX = std::clamp((winW - totalTabsW) * 0.5f, minTabStart,
                                       std::max(minTabStart, maxTabEnd - totalTabsW));
    ImGui::SetCursorPos(ImVec2(centeredX, 0));
    for (int i = 0; i < 4; ++i) {
        if (DolbyNavTab(tabLabels[i], static_cast<int>(activePage_) == i, h, dpiScale_)) {
            const auto nextPage = static_cast<AppPage>(i);
            if (nextPage == AppPage::AppsGlobal && activePage_ != AppPage::AppsGlobal &&
                uiSnap_.audioInitialized && !sessionPollQueued_.load(std::memory_order_acquire)) {
                sessionPollQueued_.store(true, std::memory_order_release);
                postControlTask([this]() { workerRefreshSessions(); });
                lastSessionPoll_ = std::chrono::steady_clock::now();
            }
            activePage_ = nextPage;
        }
        if (i < 3) ImGui::SameLine(0, tabGap);
    }
    ImGui::PopFont();

    ImGui::SetCursorPos(ImVec2(winW - dp(22.0f) - gearW, (h - gearW) * 0.5f));
    const ImVec2 gp0 = ImGui::GetCursorScreenPos();
    if (ImGui::InvisibleButton("##gear_btn", ImVec2(gearW, gearW))) {
        openSettingsModal_ = true;
    }
    const bool gearHov = ImGui::IsItemHovered();
    if (gearHov) dl->AddCircleFilled(ImVec2(gp0.x + gearW * 0.5f, gp0.y + gearW * 0.5f), gearW * 0.5f, IM_COL32(255, 255, 255, 22), 20);
    DrawVectorIcon(dl, VectorIcon::Gear, ImVec2(gp0.x + gearW * 0.5f, gp0.y + gearW * 0.5f), dp(9.8f),
                   gearHov ? kColCyanBright : kColTextSecondary, dpiScale_);
    if (gearHov) ImGui::SetTooltip("设置与快捷键");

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
    if (hpHov) {
        ImGui::SetTooltip("耳机空间音效模式：通过双耳虚拟化在任意立体声耳机中呈现全景声 / 虚拟 7.1 / 虚拟 2.0 音箱。");
    }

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

    ImGui::PushFont(isHp && fonts_.bold ? fonts_.bold : fonts_.regular, isHp ? 20.5f : 19.5f);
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
    if (htHov) {
        if (canHt) {
            ImGui::SetTooltip("家庭影院模式：将音频直接解码并上混至物理 5.1 / 7.1 多声道音箱或功放。");
        } else {
            ImGui::SetTooltip("当前物理输出为 2 声道设备，适合耳机模式。\n连接 5.1 / 7.1 多声道音箱或 HDMI 功放后将自动解锁家庭影院模式（点击可切换输出设备）。");
        }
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
    ImGui::PushFont(htActive && fonts_.bold ? fonts_.bold : fonts_.regular, htActive ? 20.5f : 19.5f);
    const ImVec2 htTs = ImGui::CalcTextSize(htLbl);
    ImGui::PopFont();

    float subPillW = 0.0f, subPillH = 0.0f;
    ImVec2 subTs(0, 0);
    if (htSub) {
        ImGui::PushFont(fonts_.regular, 15.0f);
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

    ImGui::PushFont(htActive && fonts_.bold ? fonts_.bold : fonts_.regular, htActive ? 20.5f : 19.5f);
    dl->AddText(ImVec2(htStartX + htIconR * 2.0f + htGap1, cy - htTs.y * 0.5f), htTxtCol, htLbl);
    ImGui::PopFont();

    if (htSub) {
        const ImVec2 sp0(htStartX + htIconR * 2.0f + htGap1 + htTs.x + htGap2, cy - subPillH * 0.5f);
        dl->AddRectFilled(sp0, ImVec2(sp0.x + subPillW, sp0.y + subPillH), IM_COL32(255, 255, 255, 13), subPillH * 0.5f);
        ImGui::PushFont(fonts_.regular, 15.0f);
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
void SpatialStageApp::renderOnboardingCard() {
    const float h = dp(134.0f);
    ImGui::SetCursorPosX(dp(18));
    ImGui::BeginChild("##onboard", ImVec2(ImGui::GetContentRegionAvail().x - dp(18), h),
                      ImGuiChildFlags_None, ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 p0 = ImGui::GetWindowPos();
    const ImVec2 sz = ImGui::GetWindowSize();
    dl->AddRectFilled(p0, ImVec2(p0.x + sz.x, p0.y + sz.y), IM_COL32(24, 34, 56, 220), dp(10));
    dl->AddRect(p0, ImVec2(p0.x + sz.x, p0.y + sz.y), IM_COL32(38, 216, 246, 120), dp(10));

    ImGui::SetCursorPos(ImVec2(dp(18), dp(14)));
    ImGui::PushFont(fonts_.bold ? fonts_.bold : fonts_.regular, 20.0f);
    ImGui::TextColored(ImVec4(0.38f, 0.85f, 1.0f, 1.0f), "首次配置引导：未检测到可用虚拟音频通道");
    ImGui::PopFont();
    ImGui::SetCursorPosX(dp(18));
    ImGui::PushFont(fonts_.regular, 17.5f);
    ImGui::TextColored(ImVec4(0.76f, 0.82f, 0.90f, 1.0f), "Windows 需要一个免费虚拟声卡（如 VB-Cable）将音频送入空间引擎，一次安装永久免维护：");
    ImGui::SetCursorPos(ImVec2(dp(18), dp(82)));
    if (DolbyOutlineButton("1. 保存默认设备快照", ImVec2(0, dp(34)), dpiScale_)) {
        postControlTask([this]() {
            wPreInstallSnap_ = AudioDeviceManager::captureDefaultSnapshot();
            wStatusToastMsg_ = wPreInstallSnap_.valid ? "已记录默认播放与麦克风设备。" : "快照失败。";
            publishSnapshotFromWorker();
        });
    }
    ImGui::SameLine(0, dp(8));
    if (DolbyOutlineButton("2. 下载免费 VB-Cable", ImVec2(0, dp(34)), dpiScale_, true)) {
        ShellExecuteW(nullptr, L"open", L"https://vb-audio.com/Cable/", nullptr, nullptr, SW_SHOWNORMAL);
    }
    ImGui::SameLine(0, dp(8));
    if (DolbyOutlineButton(uiSnap_.preInstallSnapValid ? "3. 还原默认并刷新" : "3. 安装后刷新检测", ImVec2(0, dp(34)), dpiScale_)) {
        postControlTask([this]() {
            if (wPreInstallSnap_.valid) AudioDeviceManager::restoreDefaultSnapshot(wPreInstallSnap_);
            workerRefreshEndpoints(true, false);
        });
    }
    ImGui::SameLine(0, dp(8));
    if (DolbyOutlineButton("声音面板 (7.1)", ImVec2(0, dp(34)), dpiScale_)) {
        ShellExecuteW(nullptr, L"open", L"mmsys.cpl", nullptr, nullptr, SW_SHOWNORMAL);
    }
    ImGui::PopFont();
    ImGui::EndChild();
}

void SpatialStageApp::renderSlimBanners() {
    auto drawBanner = [&](const char* id, ImU32 bgCol, ImU32 bdCol, ImVec4 txtCol,
                          const std::string& msg, const char* actLabel, auto onAct, bool* dismissFlag) {
        ImGui::PushFont(fonts_.regular, 17.5f);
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
        renderOnboardingCard();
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
    if (hotkeyConflict_) {
        drawBanner("##hk_ban", IM_COL32(64, 40, 22, 200), IM_COL32(251, 146, 60, 140),
                   ImVec4(1.0f, 0.85f, 0.60f, 1.0f),
                   "快捷键 " + TrayAndHotkey::formatHotkeyLabel(config_.hotkeyModifiers, config_.hotkeyVk) + " 已被其他程序占用，可一键更换。",
                   "改为 Win+Alt+S", [this]() {
                       config_.hotkeyModifiers = MOD_WIN | MOD_ALT;
                       config_.hotkeyVk = 'S';
                       hotkeyConflict_ = !trayHotkey_.registerHotkey(hwnd_, config_.hotkeyModifiers, config_.hotkeyVk);
                       pushParamsAndSave(true);
                   }, nullptr);
    }
}

// =============================================================================
// LEFT PRESET SIDEBAR (ULTRA-CLEAN 4 ITEMS: 音乐 / 电影 / 游戏 / 自定义)
// =============================================================================
void SpatialStageApp::renderLeftPresetSidebar(float width, float height) {
    ImGui::BeginChild("##left_sb", ImVec2(width, height), ImGuiChildFlags_None,
                      ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 p0 = ImGui::GetWindowPos();
    dl->AddLine(ImVec2(p0.x + width - 1.0f, p0.y + dp(12)), ImVec2(p0.x + width - 1.0f, p0.y + height - dp(12)),
                kColHairline, 1.0f);

    ImGui::SetCursorPos(ImVec2(dp(14), dp(20)));
    ImGui::PushFont(fonts_.regular, 17.5f);
    ImGui::TextColored(ImVec4(0.60f, 0.67f, 0.78f, 1.0f), "  声场预设");
    ImGui::PopFont();
    ImGui::Dummy(ImVec2(0, dp(8)));

    struct SbPreset { PresetId id; VectorIcon icon; const char* label; };
    const SbPreset items[4] = {
        { PresetId::MusicWideStage,  VectorIcon::MusicNote,   "音乐" },
        { PresetId::MovieLowLatency, VectorIcon::FilmClapper, "电影" },
        { PresetId::Game71Precision, VectorIcon::Gamepad,     "游戏" },
        { PresetId::Custom,          VectorIcon::Sliders,     "自定义" }
    };

    const bool isCustomSel = (config_.activePreset == PresetId::Custom ||
                              config_.activePreset == PresetId::MusicConcertHall ||
                              config_.activePreset == PresetId::MusicFull360);
    const float rowW = width - dp(22);
    const float rowH = dp(48);
    for (const auto& it : items) {
        const bool sel = (it.id == PresetId::Custom) ? isCustomSel : (config_.activePreset == it.id);
        ImGui::SetCursorPosX(dp(11));
        ImGui::PushFont(sel && fonts_.bold ? fonts_.bold : fonts_.regular, 21.5f);
        if (DolbySidebarItem(it.label, it.icon, it.label, sel, rowW, rowH, dpiScale_)) {
            selectPreset(it.id, false);
        }
        ImGui::PopFont();
        ImGui::Dummy(ImVec2(0, dp(4)));
    }

    ImGui::EndChild();
}

// =============================================================================
// VIEW 1: 空间声场 (HERO SURROUND SWITCH + 2.5D DOME + KEYBOARD INPUTS)
// =============================================================================
void SpatialStageApp::renderPageSoundstage(float width, float height) {
    ImGui::BeginChild("##page_stage", ImVec2(width, height), ImGuiChildFlags_None,
                      ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const bool enabled = config_.params.spatialEnabled;
    const bool isNative = (engine_.meters().activeNativeSurround.load(std::memory_order_relaxed) != 0);
    const bool isHt = (config_.params.outputTarget != OutputTarget::Headphones);
    const bool isStereo20 = !isNative && !isHt && (config_.params.engineMode == EngineMode::VirtualStereo20);
    const bool isEaryMode = !isNative && !isHt && (config_.params.engineMode == EngineMode::EaryRef);

    const float padX = dp(40.0f);
    const float contentW = width - padX * 2.0f;
    const bool compact = (height < dp(565.0f));
    const float topY = compact ? dp(14.0f) : dp(20.0f);

    // 1. Page Title + Honest Dynamic Mode Pill + Right-Aligned Global Takeover Pill
    ImGui::SetCursorPos(ImVec2(padX, topY));
    ImGui::PushFont(fonts_.bold ? fonts_.bold : fonts_.regular, 33.0f);
    ImGui::Text("%s", ConfigStore::presetDisplayName(config_.activePreset));
    ImGui::PopFont();

    ImGui::SameLine(0, dp(16));
    ImGui::PushFont(fonts_.regular, 17.5f);
    const ImVec2 pillPos = ImVec2(ImGui::GetCursorScreenPos().x, ImGui::GetCursorScreenPos().y + dp(6));
    const char* modeTag = !enabled ? "原声立体声直通"
                        : (isNative ? "原生多声道直通"
                        : (isHt ? "家庭影院多声道"
                        : (config_.params.engineMode == EngineMode::WideStage71OBR ? "虚拟 7.1 环绕"
                        : (config_.params.engineMode == EngineMode::EaryRef        ? "虚拟 7.1 · Eary"
                        : (config_.params.engineMode == EngineMode::VirtualStereo20 ? "虚拟 2.0 音箱"
                                                                                    : "全景空间声场")))));
    const ImU32 pillCol = !enabled ? kColTextSecondary : (isNative ? kColGreen : kColCyan);
    DrawStatusPill(dl, pillPos, modeTag, pillCol, dpiScale_);

    const char* gmTxt = uiSnap_.globalModeRunning ? "全局接管：已开启" : "一键全局接管";
    const float gmW = ImGui::CalcTextSize(gmTxt).x + dp(40.0f);
    ImGui::SetCursorPos(ImVec2(padX + contentW - gmW, topY + dp(4)));
    if (DolbyPillButton("##hero_global_pill", gmTxt, uiSnap_.globalModeRunning, kColGreen, dpiScale_)) {
        requestGlobalSpatialMode(!uiSnap_.globalModeRunning, true);
    }
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("开启后，浏览器、播放器与游戏将全部自动进入空间环绕声（通话与专业音频软件自动直通保护）；\n关闭或退出软件时自动还原系统默认输出设备。");
    }
    ImGui::PopFont();

    // 2. Two-Column Balanced Body: Left 2.5D Interactive Dome (46%) | Right Hero Switch & Sub-Controls (54%)
    const float bodyY = compact ? dp(64.0f) : dp(78.0f);
    const float colGap = dp(42.0f);
    const float leftW = std::clamp((contentW - colGap) * 0.46f, dp(310.0f), dp(465.0f));
    const float rightX = padX + leftW + colGap;
    const float rightW = std::max(dp(340.0f), contentW - leftW - colGap);
    const float bodyAvailH = std::max(dp(340.0f), height - bodyY - dp(18.0f));

    bool changed = false;

    // Left Hero: 2.5D Interactive Translucent Acoustic Dome + Keyboard-Editable Numeric Capsules + Drag Hint
    const float inputBlockH = dp(78.0f);
    const float domeH = std::clamp(bodyAvailH - inputBlockH - dp(12.0f), dp(240.0f), dp(392.0f));
    const float leftTopOffset = std::max(0.0f, (bodyAvailH - (domeH + inputBlockH + dp(10.0f))) * 0.44f);
    ImGui::SetCursorPos(ImVec2(padX, bodyY + leftTopOffset));
    if (drawSpatialRadar(leftW, domeH)) {
        changed = true;
    }

    // Editable Numeric Input Capsules + Explicit Ring-Drag Hint directly below dome
    hoverReadoutWidth_ = false;
    hoverReadoutAmb_ = false;
    const float readoutY = bodyY + leftTopOffset + domeH + dp(6.0f);
    if (!enabled) {
        ImGui::PushFont(fonts_.mono ? fonts_.mono : fonts_.regular, 17.5f);
        const std::string offTxt = "原声立体声直通  ·  按 " +
            TrayAndHotkey::formatHotkeyLabel(config_.hotkeyModifiers, config_.hotkeyVk) + " 开启环绕";
        const ImVec2 ts = ImGui::CalcTextSize(offTxt.c_str());
        const float ph = dp(40.0f);
        const float pw = std::min(leftW, ts.x + dp(30.0f));
        ImGui::SetCursorPos(ImVec2(padX + (leftW - pw) * 0.5f, readoutY + dp(8.0f)));
        const ImVec2 cp0 = ImGui::GetCursorScreenPos();
        dl->AddRectFilled(cp0, ImVec2(cp0.x + pw, cp0.y + ph), kColGlassBg, ph * 0.5f);
        dl->AddRect(cp0, ImVec2(cp0.x + pw, cp0.y + ph), kColHairline, ph * 0.5f);
        dl->AddText(ImVec2(cp0.x + (pw - ts.x) * 0.5f, cp0.y + (ph - ts.y) * 0.5f),
                    kColTextSecondary, offTxt.c_str());
        ImGui::PopFont();
    } else if (isNative) {
        ImGui::PushFont(fonts_.regular, 17.5f);
        const char* natTxt = "检测到原生多声道 · 已跳过上混零延迟直通";
        const ImVec2 ts = ImGui::CalcTextSize(natTxt);
        const float ph = dp(40.0f);
        const float pw = std::min(leftW, ts.x + dp(30.0f));
        ImGui::SetCursorPos(ImVec2(padX + (leftW - pw) * 0.5f, readoutY + dp(8.0f)));
        const ImVec2 cp0 = ImGui::GetCursorScreenPos();
        dl->AddRectFilled(cp0, ImVec2(cp0.x + pw, cp0.y + ph), IM_COL32(20, 56, 44, 185), ph * 0.5f);
        dl->AddRect(cp0, ImVec2(cp0.x + pw, cp0.y + ph), IM_COL32(52, 211, 153, 160), ph * 0.5f);
        dl->AddText(ImVec2(cp0.x + (pw - ts.x) * 0.5f, cp0.y + (ph - ts.y) * 0.5f), kColGreen, natTxt);
        ImGui::PopFont();
    } else if (isStereo20) {
        ImGui::PushFont(fonts_.mono ? fonts_.mono : fonts_.regular, 17.5f);
        const char* stTxt = "声场宽度  ±30°（模拟前方双音箱）";
        const ImVec2 ts = ImGui::CalcTextSize(stTxt);
        const float ph = dp(40.0f);
        const float pw = std::min(leftW, ts.x + dp(30.0f));
        ImGui::SetCursorPos(ImVec2(padX + (leftW - pw) * 0.5f, readoutY + dp(8.0f)));
        const ImVec2 cp0 = ImGui::GetCursorScreenPos();
        dl->AddRectFilled(cp0, ImVec2(cp0.x + pw, cp0.y + ph), kColGlassBg, ph * 0.5f);
        dl->AddRect(cp0, ImVec2(cp0.x + pw, cp0.y + ph), kColHairlineMid, ph * 0.5f);
        dl->AddText(ImVec2(cp0.x + (pw - ts.x) * 0.5f, cp0.y + (ph - ts.y) * 0.5f), kColTextSecondary, stTxt);
        ImGui::PopFont();
    } else {
        const bool canAmb = !isEaryMode;
        ImGui::PushFont(fonts_.mono ? fonts_.mono : fonts_.regular, 18.0f);
        const float padIn = dp(13.0f) * 2.0f + dp(62.0f) + dp(9.0f) + dp(5.0f);
        const float estW1 = ImGui::CalcTextSize("声场宽度").x + ImGui::CalcTextSize("°").x + padIn;
        const float estW2 = canAmb ? (ImGui::CalcTextSize("空间氛围").x + ImGui::CalcTextSize("%").x + padIn) : 0.0f;
        const float gapC  = canAmb ? dp(10.0f) : 0.0f;
        const float totW  = estW1 + gapC + estW2;
        const float startX = padX + std::max(0.0f, (leftW - totW) * 0.5f);

        float actualW1 = estW1;
        ImGui::SetCursorPos(ImVec2(startX, readoutY));
        if (DolbyNumberCapsule("##in_width", "声场宽度", "°",
                               &config_.params.stretchMaxDeg, 30.0f, 135.0f, 135.0f, 5.0f,
                               widthInputBuf_, sizeof(widthInputBuf_), kColCyan, dpiScale_,
                               &hoverReadoutWidth_, &actualW1)) {
            config_.activePreset = PresetId::Custom;
            changed = true;
        }
        if (hoverReadoutWidth_ && !ImGui::IsAnyItemActive()) {
            ImGui::SetTooltip("点击数字框输入 30–135°，滚轮微调，右键恢复 135°；\n也可直接拖动上方圆周蓝色弧线两端。");
        }

        if (canAmb) {
            float ambPct = std::round(config_.params.ambienceAmount * 100.0f);
            ImGui::SetCursorPos(ImVec2(startX + actualW1 + gapC, readoutY));
            if (DolbyNumberCapsule("##in_amb", "空间氛围", "%",
                                   &ambPct, 0.0f, 150.0f, 100.0f, 5.0f,
                                   ambInputBuf_, sizeof(ambInputBuf_), kColViolet, dpiScale_,
                                   &hoverReadoutAmb_)) {
                config_.params.ambienceAmount = std::clamp(ambPct * 0.01f, 0.0f, 1.5f);
                config_.activePreset = PresetId::Custom;
                changed = true;
            }
            if (hoverReadoutAmb_ && !ImGui::IsAnyItemActive()) {
                ImGui::SetTooltip("点击数字框输入 0–150%%，滚轮微调，右键恢复 100%%；\n也可直接内外拖动上方圆外虚线环。");
            }
        }
        ImGui::PopFont();

        // Always-visible subtle dual-interaction hint directly beneath inputs!
        ImGui::PushFont(fonts_.regular, 16.5f);
        const char* hintTxt = canAmb ? "可拖动圆周蓝弧 / 外侧虚环，或点击数值直接输入"
                                     : "可拖动圆周蓝弧，或点击数值直接输入";
        const ImVec2 hts = ImGui::CalcTextSize(hintTxt);
        ImGui::SetCursorPos(ImVec2(padX + (leftW - hts.x) * 0.5f, readoutY + dp(48.0f)));
        ImGui::TextColored(ImVec4(0.56f, 0.64f, 0.76f, 0.92f), "%s", hintTxt);
        ImGui::PopFont();
    }

    // Right Column: Hero Surround Switch (Top!) -> Grouped Children (虚拟声场 + 虚拟听音室) -> Independent Bottom Tools
    const float roomCardH = compact ? dp(94.0f) : dp(102.0f);
    const float rightContentEstH = dp(414.0f) + (compact ? 0.0f : dp(28.0f));
    const float rightTopOffset = std::max(0.0f, (bodyAvailH - rightContentEstH) * 0.38f);

    ImGui::SetCursorPos(ImVec2(rightX, bodyY + rightTopOffset));
    ImGui::BeginGroup();

    // ---- HERO MASTER SWITCH: 耳机虚拟环绕 (or 家庭影院环绕) ----
    const char* masterTitle = isHt ? "家庭影院环绕" : "耳机虚拟环绕";
    ImGui::PushFont(fonts_.bold ? fonts_.bold : fonts_.regular, 26.0f);
    ImGui::Text("%s", masterTitle);
    const float masterTitleH = ImGui::GetTextLineHeight();
    ImGui::PopFont();

    ImGui::SameLine(0, dp(18.0f));
    ImGui::SetCursorPosY(ImGui::GetCursorPosY() + (masterTitleH - dp(28.0f)) * 0.5f);
    bool spOn = config_.params.spatialEnabled;
    ImGui::PushFont(fonts_.regular, 20.0f);
    if (DolbyToggle("##hero_master_sp", &spOn, "开", "关", dpiScale_)) {
        toggleSpatialEnabled(true);
    }
    ImGui::PopFont();
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("一键开启 / 关闭等响度空间环绕声（快捷键：%s）",
                          TrayAndHotkey::formatHotkeyLabel(config_.hotkeyModifiers, config_.hotkeyVk).c_str());
    }

    // Subtle right-aligned hotkey hint on the master switch row
    ImGui::PushFont(fonts_.mono ? fonts_.mono : fonts_.regular, 16.0f);
    const std::string hkTxt = "快捷键 " + TrayAndHotkey::formatHotkeyLabel(config_.hotkeyModifiers, config_.hotkeyVk);
    const float hkW = ImGui::CalcTextSize(hkTxt.c_str()).x;
    ImGui::SameLine();
    ImGui::SetCursorPos(ImVec2(rightX + rightW - hkW,
                               bodyY + rightTopOffset + (masterTitleH - ImGui::GetTextLineHeight()) * 0.5f));
    ImGui::TextDisabled("%s", hkTxt.c_str());
    ImGui::PopFont();

    ImGui::SetCursorPosX(rightX);
    ImGui::PushFont(fonts_.regular, 17.0f);
    ImGui::TextColored(ImVec4(0.58f, 0.66f, 0.78f, 0.95f), "%s",
                       isHt ? "将声音解码至多声道物理音箱阵列"
                            : "佩戴耳机获得最佳空间环绕效果");
    ImGui::PopFont();

    ImGui::Dummy(ImVec2(0, compact ? dp(10.0f) : dp(14.0f)));

    // ---- VISUAL CHILD GROUP PANEL (EXACT MEASURED HEIGHT VIA ChannelsSplit — ZERO CLIPPING!) ----
    const float grpPadX = dp(16.0f);
    const float grpPadY = dp(13.0f);
    const float grpInnerW = rightW - grpPadX * 2.0f;
    const float grpStartY = ImGui::GetCursorPosY();
    const ImVec2 grpScrP0 = ImVec2(ImGui::GetWindowPos().x + rightX, ImGui::GetWindowPos().y + grpStartY);

    dl->ChannelsSplit(2);
    dl->ChannelsSetCurrent(1);  // Foreground channel: draw child controls first to measure exact height!

    const float childX = rightX + grpPadX;
    ImGui::SetCursorPos(ImVec2(childX, grpStartY + grpPadY));

    // Sub-Control 1: 虚拟声场 (全景声 | 虚拟 7.1 | 虚拟 2.0 音箱) — Disabled when OFF, Native 7.1, or Home Theater!
    const bool modeDisabled = !enabled || isNative || isHt;
    ImGui::PushFont(fonts_.regular, 19.5f);
    ImGui::TextColored(modeDisabled ? ImVec4(0.50f, 0.56f, 0.66f, 1.0f) : ImVec4(0.84f, 0.89f, 0.96f, 1.0f), "虚拟声场");
    if (enabled && isNative) {
        ImGui::SameLine();
        ImGui::PushFont(fonts_.regular, 16.5f);
        const char* nt = "原生多声道直通中，无需上混";
        ImGui::SetCursorPosX(childX + grpInnerW - ImGui::CalcTextSize(nt).x);
        ImGui::TextColored(ImVec4(0.20f, 0.86f, 0.58f, 1.0f), "%s", nt);
        ImGui::PopFont();
    } else if (enabled && isHt) {
        ImGui::SameLine();
        ImGui::PushFont(fonts_.regular, 16.5f);
        const char* htT = "家庭影院物理多声道输出";
        ImGui::SetCursorPosX(childX + grpInnerW - ImGui::CalcTextSize(htT).x);
        ImGui::TextDisabled("%s", htT);
        ImGui::PopFont();
    }
    ImGui::PopFont();

    ImGui::Dummy(ImVec2(0, dp(4)));
    if (modeDisabled) ImGui::BeginDisabled();
    ImGui::SetCursorPosX(childX);
    ImGui::PushFont(fonts_.regular, 19.5f);
    const char* modeLbls[3] = { "全景声", "虚拟 7.1", "虚拟 2.0 音箱" };
    int modeUiIdx = 0;
    if (config_.params.engineMode == EngineMode::WideStage71OBR || config_.params.engineMode == EngineMode::EaryRef) {
        modeUiIdx = 1;
    } else if (config_.params.engineMode == EngineMode::VirtualStereo20) {
        modeUiIdx = 2;
    }
    if (DolbySegmented("##hero_mode_seg", modeLbls, 3, &modeUiIdx, grpInnerW, dp(38.0f), dpiScale_)) {
        if (modeUiIdx == 0)      config_.params.engineMode = EngineMode::WideStage3OA;
        else if (modeUiIdx == 1) config_.params.engineMode = preferred71Engine_;
        else                     config_.params.engineMode = EngineMode::VirtualStereo20;
        changed = true;
    }
    ImGui::PopFont();
    if (modeDisabled) {
        ImGui::EndDisabled();
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
            ImGui::SetTooltip(!enabled ? "请先开启上方的「耳机虚拟环绕」总开关。"
                                       : (isNative ? "当前游戏正输出原生 5.1 / 7.1 音频，系统已跳过上混并由双耳引擎零延迟直通渲染。"
                                                   : "家庭影院模式直接驱动物理多声道音箱，无需耳机虚拟声场模拟。"));
        }
    } else if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("在耳机中模拟不同的虚拟声场形态：\n"
                          "• 全景声：连续 360° 无边界空间声场（推荐）\n"
                          "• 虚拟 7.1：模拟 7 只环绕音箱包围定位\n"
                          "• 虚拟 2.0 音箱：仅模拟正前方一对立体声监听音箱，消除头中效应");
    }

    ImGui::Dummy(ImVec2(0, compact ? dp(10.0f) : dp(14.0f)));

    // Sub-Control 2: 虚拟听音室 — STAYS ACTIVE during Native 7.1 games (directly controls OBR room)!
    const bool roomDisabled = !enabled || isHt;
    ImGui::SetCursorPosX(childX);
    ImGui::PushFont(fonts_.regular, 19.5f);
    ImGui::TextColored(roomDisabled ? ImVec4(0.50f, 0.56f, 0.66f, 1.0f) : ImVec4(0.84f, 0.89f, 0.96f, 1.0f), "虚拟听音室");
    ImGui::PopFont();
    ImGui::Dummy(ImVec2(0, dp(4)));

    if (roomDisabled) ImGui::BeginDisabled();
    const float cardGap = dp(10.0f);
    const float cardW = (grpInnerW - cardGap * 2.0f) / 3.0f;
    struct RoomCardSpec { RoomProfile prof; VectorIcon icon; const char* title; const char* badge; const char* tip; };
    const RoomCardSpec roomSpecs[3] = {
        { RoomProfile::Ambient,     VectorIcon::RoomStudio,   "音乐室",     "推荐", "自然早期反射与平衡厅感，适合绝大多数音乐与视频。" },
        { RoomProfile::Direct,      VectorIcon::RoomAnechoic, "无反射监听", nullptr, "无房间反射的纯干声直达定位，适合竞技游戏与精准监听。" },
        { RoomProfile::Reverberant, VectorIcon::RoomHall,     "混响大厅",   nullptr, "宽广音乐厅空间余韵，适合交响乐与现场氛围沉浸。" }
    };
    for (int i = 0; i < 3; ++i) {
        ImGui::SetCursorPosX(childX + i * (cardW + cardGap));
        if (i > 0) ImGui::SameLine(0, cardGap);
        ImGui::PushFont(fonts_.regular, 19.5f);
        if (DolbyRoomCard(roomSpecs[i].title, roomSpecs[i].icon, roomSpecs[i].title, roomSpecs[i].badge,
                          config_.params.roomProfile == roomSpecs[i].prof, cardW, roomCardH, dpiScale_)) {
            config_.params.roomProfile = roomSpecs[i].prof;
            config_.activePreset = PresetId::Custom;
            changed = true;
        }
        ImGui::PopFont();
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
            ImGui::SetTooltip("%s", !enabled ? "请先开启「耳机虚拟环绕」总开关。"
                                             : (isHt ? "家庭影院模式下使用真实房间声学，不叠加虚拟听音室。" : roomSpecs[i].tip));
        }
    }
    if (roomDisabled) ImGui::EndDisabled();

    // Measure exact bottom of room cards & paint perfectly-fitted glass container on channel 0!
    const float actualGrpH = (ImGui::GetItemRectMax().y - grpScrP0.y) + grpPadY;
    dl->ChannelsSetCurrent(0);
    dl->AddRectFilled(grpScrP0, ImVec2(grpScrP0.x + rightW, grpScrP0.y + actualGrpH),
                      enabled ? IM_COL32(16, 22, 36, 165) : IM_COL32(14, 18, 28, 115), dp(12.0f));
    dl->AddRect(grpScrP0, ImVec2(grpScrP0.x + rightW, grpScrP0.y + actualGrpH),
                enabled ? IM_COL32(38, 216, 246, isNative ? 75 : 58) : kColHairline, dp(12.0f));
    dl->AddRectFilled(ImVec2(grpScrP0.x, grpScrP0.y + dp(12.0f)),
                      ImVec2(grpScrP0.x + dp(3.0f), grpScrP0.y + actualGrpH - dp(12.0f)),
                      enabled ? (isNative ? kColGreen : IM_COL32(38, 216, 246, 175)) : IM_COL32(110, 124, 148, 80), 1.5f);
    dl->ChannelsMerge();

    // ---- INDEPENDENT BOTTOM TOOLS (ALWAYS ACTIVE EVEN WHEN SURROUND IS OFF!) ----
    ImGui::SetCursorPos(ImVec2(rightX, grpStartY + actualGrpH + (compact ? dp(16.0f) : dp(22.0f))));
    const float eqColX = rightX + rightW * 0.42f;
    ImGui::PushFont(fonts_.regular, 20.0f);
    ImGui::TextColored(ImVec4(0.84f, 0.89f, 0.96f, 1.0f), "音量调节器");
    ImGui::SameLine();
    ImGui::SetCursorPosX(eqColX);
    ImGui::TextColored(ImVec4(0.84f, 0.89f, 0.96f, 1.0f), "均衡器 (EQ)");
    ImGui::PopFont();
    ImGui::Dummy(ImVec2(0, dp(6)));

    ImGui::SetCursorPosX(rightX);
    bool lvOn = (config_.params.levelerStrength != LevelerStrength::Off);
    ImGui::PushFont(fonts_.regular, 19.5f);
    if (DolbyToggle("##quick_lv", &lvOn, "开", "关", dpiScale_)) {
        config_.params.levelerStrength = lvOn ? preferredLevelerStrength_ : LevelerStrength::Off;
        changed = true;
    }
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("自动平滑不同曲目与视频之间的响度差异（独立于环绕开关；可在「高级调音」中调整强度）。");
    }

    ImGui::SameLine();
    ImGui::SetCursorPosX(eqColX);
    if (DolbyToggle("##quick_eq", &config_.params.eqEnabled, "开", "关", dpiScale_)) {
        changed = true;
    }
    ImGui::PopFont();
    ImGui::SameLine(0, dp(12));
    ImGui::PushFont(fonts_.regular, 18.0f);
    if (DolbyOutlineButton("调整均衡器##go_eq", ImVec2(0, dp(34)), dpiScale_)) {
        activePage_ = AppPage::Equalizer;
    }
    ImGui::PopFont();

    ImGui::EndGroup();

    if (changed) pushParamsAndSave(false);
    ImGui::EndChild();
}

// =============================================================================
// VIEW 2: 均衡器 (FULL-HEIGHT TALL 10-BAND SLIDERS + LARGE READABLE LABELS)
// =============================================================================
void SpatialStageApp::renderPageEqualizer(float width, float height) {
    ImGui::BeginChild("##page_eq", ImVec2(width, height), ImGuiChildFlags_None,
                      ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    bool changed = false;

    const float padX = dp(40.0f);
    const float contentW = width - padX * 2.0f;
    const float topY = dp(20.0f);

    // Measure right-side action buttons dynamically
    ImGui::PushFont(fonts_.regular, 18.0f);
    const float bImpW = ImGui::CalcTextSize("导入配置 (.txt)").x + dp(26.0f);
    const float bSwW  = config_.params.useCustomPeq ? (ImGui::CalcTextSize("切回 10 段").x + dp(26.0f)) : 0.0f;
    const float bDefW = ImGui::CalcTextSize("默认").x + dp(28.0f);
    const float bGap  = dp(8.0f);
    const float bH    = dp(36.0f);
    const float rightBtnsW = bImpW + bGap + (bSwW > 0.0f ? (bSwW + bGap) : 0.0f) + bDefW;
    ImGui::PopFont();

    ImGui::SetCursorPos(ImVec2(padX, topY));
    ImGui::PushFont(fonts_.bold ? fonts_.bold : fonts_.regular, 32.0f);
    ImGui::Text("均衡器");
    ImGui::PopFont();
    ImGui::SameLine(0, dp(18));
    ImGui::SetCursorPosY(topY + dp(6));
    ImGui::PushFont(fonts_.regular, 19.5f);
    if (DolbyToggle("##eq_page_on", &config_.params.eqEnabled, "已开启", "已关闭", dpiScale_)) {
        changed = true;
    }
    ImGui::PopFont();

    const float afterTogX = ImGui::GetItemRectMax().x - ImGui::GetWindowPos().x;
    const float availMidW = (padX + contentW - rightBtnsW - dp(14.0f)) - (afterTogX + dp(16.0f));
    ImGui::PushFont(fonts_.regular, 17.5f);
    if (config_.params.eqEnabled) {
        const float pre = engine_.meters().eqAutoPreampDb.load(std::memory_order_relaxed);
        char pBuf[40];
        std::snprintf(pBuf, sizeof(pBuf), "防破音衰减 %+.1f dB", pre);
        if (ImGui::CalcTextSize(pBuf).x + dp(24.0f) <= availMidW) {
            ImGui::SameLine(0, dp(16));
            DrawStatusPill(ImGui::GetWindowDrawList(),
                           ImVec2(ImGui::GetCursorScreenPos().x, ImGui::GetCursorScreenPos().y + dp(1)),
                           pBuf, kColCyan, dpiScale_);
        }
    } else if (availMidW >= dp(180.0f)) {
        ImGui::SameLine(0, dp(16));
        ImGui::SetCursorPosY(topY + dp(9));
        const std::string subTxt = TruncateUtf8ToWidth("默认关闭，保留耳机原始听感", availMidW);
        ImGui::TextDisabled("%s", subTxt.c_str());
    }
    ImGui::PopFont();

    ImGui::PushFont(fonts_.regular, 18.0f);
    ImGui::SetCursorPos(ImVec2(padX + contentW - rightBtnsW, topY + dp(2)));
    if (DolbyOutlineButton("导入配置 (.txt)", ImVec2(bImpW, bH), dpiScale_)) {
        openPeqFileDialog();
    }
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("导入 AutoEq / EqualizerAPO 参数均衡器配置文件 (.txt)");
    }
    ImGui::SameLine(0, bGap);
    if (config_.params.useCustomPeq) {
        if (DolbyOutlineButton("切回 10 段", ImVec2(bSwW, bH), dpiScale_)) {
            config_.params.useCustomPeq = false;
            changed = true;
        }
        ImGui::SameLine(0, bGap);
    }
    if (DolbyOutlineButton("默认##eq_reset", ImVec2(bDefW, bH), dpiScale_)) {
        for (float& g : config_.params.graphicGainsDb) g = 0.0f;
        config_.params.bassShelfDb = 0.0f;
        config_.params.trebleShelfDb = 0.0f;
        config_.params.eqStrength = 1.0f;
        changed = true;
    }
    ImGui::PopFont();

    const float plotY = dp(74.0f);
    const float plotH = std::clamp(height * 0.145f, dp(84.0f), dp(108.0f));
    ImGui::SetCursorPos(ImVec2(padX, plotY));
    drawCombinedEqPlot(contentW, plotH);

    // Anchor bottom tone row neatly to page bottom & stretch 10 vertical sliders to use ALL remaining vertical space!
    ImGui::PushFont(fonts_.regular, 20.0f);
    const float toneLblH = ImGui::GetTextLineHeight();
    ImGui::PopFont();
    const float toneBlockH = toneLblH + dp(6.0f) + dp(28.0f);
    const float toneY = height - toneBlockH - dp(18.0f);
    const float sliderTopY = plotY + plotH + dp(32.0f);
    const float sliderH = std::max(dp(150.0f), toneY - sliderTopY - dp(44.0f));

    if (!config_.params.useCustomPeq) {
        ImGui::PushFont(fonts_.mono ? fonts_.mono : fonts_.regular, 16.5f);
        const float axisW = ImGui::CalcTextSize("-12 dB").x + dp(16.0f);
        const float colAreaW = contentW - axisW;
        const float colW = colAreaW / 10.0f;
        const ImVec2 baseScr = ImVec2(ImGui::GetWindowPos().x + padX, ImGui::GetWindowPos().y + sliderTopY);
        ImDrawList* dl = ImGui::GetWindowDrawList();

        const float padY = dp(14);
        const float trTop = baseScr.y + padY;
        const float trBot = baseScr.y + sliderH - padY;
        const float trH = trBot - trTop;
        const char* dbTicks[5] = { "12 dB", "6 dB", "0 dB", "-6 dB", "-12 dB" };
        for (int t = 0; t < 5; ++t) {
            const float y = trTop + (static_cast<float>(t) / 4.0f) * trH;
            const ImVec2 ts = ImGui::CalcTextSize(dbTicks[t]);
            dl->AddText(ImVec2(baseScr.x + axisW - ts.x - dp(10), y - ts.y * 0.5f), kColTextMuted, dbTicks[t]);
            if (t == 2) {
                dl->AddLine(ImVec2(baseScr.x + axisW, y), ImVec2(baseScr.x + contentW, y),
                            IM_COL32(255, 255, 255, 30), 1.0f);
            } else if (t == 1 || t == 3) {
                dl->AddLine(ImVec2(baseScr.x + axisW, y), ImVec2(baseScr.x + contentW, y),
                            IM_COL32(255, 255, 255, 13), 1.0f);
            }
        }
        ImGui::PopFont();

        const char* freqLbls[10] = { "32 Hz", "64 Hz", "125 Hz", "250 Hz", "500 Hz", "1 kHz", "2 kHz", "4 kHz", "8 kHz", "16 kHz" };
        for (int b = 0; b < 10; ++b) {
            const float colX = padX + axisW + b * colW;
            ImGui::SetCursorPos(ImVec2(colX, sliderTopY));
            ImGui::PushID(b + 200);
            if (DolbyVSlider("##eqv", ImVec2(colW, sliderH), &config_.params.graphicGainsDb[b],
                             -12.0f, 12.0f, 0.0f, dpiScale_)) {
                if (!config_.params.eqEnabled) config_.params.eqEnabled = true;
                changed = true;
            }
            const bool hovOrAct = ImGui::IsItemHovered() || ImGui::IsItemActive();
            if (hovOrAct) {
                ImGui::SetTooltip("%s: %+.1f dB（双击复位 0 dB）", freqLbls[b], config_.params.graphicGainsDb[b]);
            }
            ImGui::PushFont(fonts_.mono ? fonts_.mono : fonts_.regular, 16.5f);
            if (hovOrAct || std::abs(config_.params.graphicGainsDb[b]) > 0.05f) {
                char gb[16];
                std::snprintf(gb, sizeof(gb), "%+.1f", config_.params.graphicGainsDb[b]);
                const ImVec2 gts = ImGui::CalcTextSize(gb);
                dl->AddText(ImVec2(baseScr.x + axisW + b * colW + (colW - gts.x) * 0.5f, baseScr.y - gts.y - dp(3)),
                            hovOrAct ? kColCyanBright : kColCyan, gb);
            }
            const ImVec2 flTs = ImGui::CalcTextSize(freqLbls[b]);
            dl->AddText(ImVec2(baseScr.x + axisW + b * colW + (colW - flTs.x) * 0.5f, baseScr.y + sliderH + dp(4)),
                        kColTextSecondary, freqLbls[b]);
            ImGui::PopFont();
            ImGui::PopID();
        }
    } else {
        ImGui::SetCursorPos(ImVec2(padX, sliderTopY + dp(20)));
        ImGui::Text("已载入自定义参数均衡器（PEQ）配置：%s",
                    AudioDeviceManager::wideToUtf8(std::filesystem::path(config_.customPeqPath).filename().wstring()).c_str());
        ImGui::SetCursorPosX(padX);
        ImGui::TextDisabled("已启用 %d 段自定义滤波器（可配合下方低音/高音与 EQ 强度微调）", config_.params.customPeqCount);
    }

    const float gap = dp(24);
    const float thirdW = (contentW - gap * 2.0f) / 3.0f;

    auto drawToneSlider = [&](int idx, const char* lbl, float* val, float vmin, float vmax, float vdef, const char* fmt) {
        const float x = padX + idx * (thirdW + gap);
        ImGui::SetCursorPos(ImVec2(x, toneY));
        ImGui::PushFont(fonts_.regular, 20.0f);
        ImGui::Text("%s", lbl);
        ImGui::PopFont();
        ImGui::SameLine();
        char vb[24];
        std::snprintf(vb, sizeof(vb), fmt, (vmax <= 1.01f ? (*val * 100.0f) : *val));
        ImGui::PushFont(fonts_.mono ? fonts_.mono : fonts_.regular, 18.5f);
        ImGui::SetCursorPosX(x + thirdW - ImGui::CalcTextSize(vb).x);
        ImGui::TextColored(ImVec4(0.15f, 0.85f, 0.96f, 1.0f), "%s", vb);
        ImGui::PopFont();
        ImGui::SetCursorPos(ImVec2(x, toneY + toneLblH + dp(6)));
        if (DolbyHSlider(lbl, thirdW, val, vmin, vmax, vdef, dpiScale_)) {
            if (!config_.params.eqEnabled) config_.params.eqEnabled = true;
            changed = true;
        }
    };
    drawToneSlider(0, "低音调节", &config_.params.bassShelfDb, -6.0f, 6.0f, 0.0f, "%+.1f dB");
    drawToneSlider(1, "高音调节", &config_.params.trebleShelfDb, -6.0f, 6.0f, 0.0f, "%+.1f dB");
    drawToneSlider(2, "EQ 强度",  &config_.params.eqStrength, 0.0f, 1.0f, 1.0f, "%.0f%%");

    if (changed) pushParamsAndSave(false);
    ImGui::EndChild();
}

// =============================================================================
// VIEW 3: 应用与全局 (WRAPPED HERO CARD + DYNAMIC PILLS + LARGE TYPOGRAPHY)
// =============================================================================
void SpatialStageApp::renderPageAppsGlobal(float width, float height) {
    ImGui::BeginChild("##page_apps", ImVec2(width, height), ImGuiChildFlags_None);
    ImDrawList* dl = ImGui::GetWindowDrawList();

    const float padX = dp(40.0f);
    const float contentW = width - padX * 2.0f;
    const bool globalOn = uiSnap_.globalModeRunning;

    ImGui::PushFont(fonts_.regular, 19.5f);
    const float togW = CalcDolbyToggleWidth("已开启", "已关闭", dpiScale_);
    ImGui::PopFont();
    const float textLeftOff = dp(68.0f);
    const float textMaxW = std::max(dp(240.0f), contentW - textLeftOff - togW - dp(36.0f));
    const char* heroDesc = globalOn
        ? "浏览器、音乐播放器与 7.1 游戏全部自动生效；通话与专业音频软件自动直通保护，退出时自动还原系统默认设备。"
        : "开启后无需逐个勾选应用，全电脑影音与游戏即刻进入空间环绕声（通话与专业音频软件仍自动直通保护）。";

    ImGui::PushFont(fonts_.regular, 18.0f);
    const float descH = ImGui::CalcTextSize(heroDesc, nullptr, false, textMaxW).y;
    ImGui::PopFont();
    const float heroH = std::max(dp(106.0f), dp(66.0f) + descH + dp(18.0f));

    ImGui::SetCursorPos(ImVec2(padX, dp(18)));
    const ImVec2 hp0 = ImGui::GetCursorScreenPos();
    dl->AddRectFilled(hp0, ImVec2(hp0.x + contentW, hp0.y + heroH),
                      globalOn ? IM_COL32(16, 42, 58, 215) : kColGlassBgStrong, dp(12));
    dl->AddRect(hp0, ImVec2(hp0.x + contentW, hp0.y + heroH),
                globalOn ? IM_COL32(38, 216, 246, 170) : kColHairlineMid, dp(12), 0, 1.2f);

    DrawVectorIcon(dl, VectorIcon::GlobalGlobe, ImVec2(hp0.x + dp(36), hp0.y + heroH * 0.5f), dp(16),
                   globalOn ? kColCyanBright : kColTextSecondary, dpiScale_);

    ImGui::SetCursorPos(ImVec2(padX + textLeftOff, dp(30)));
    ImGui::PushFont(fonts_.bold ? fonts_.bold : fonts_.regular, 24.5f);
    ImGui::Text("一键全局应用");
    ImGui::PopFont();
    ImGui::SameLine(0, dp(14));
    ImGui::PushFont(fonts_.regular, 17.0f);
    DrawStatusPill(dl, ImVec2(ImGui::GetCursorScreenPos().x, ImGui::GetCursorScreenPos().y + dp(3)),
                   globalOn ? "全局生效中 · 音量键同步调节" : "当前为单应用模式",
                   globalOn ? kColGreen : kColTextSecondary, dpiScale_);
    ImGui::PopFont();

    ImGui::SetCursorPos(ImVec2(padX + textLeftOff, dp(68)));
    ImGui::PushFont(fonts_.regular, 18.0f);
    ImGui::PushTextWrapPos(padX + textLeftOff + textMaxW);
    ImGui::TextColored(ImVec4(0.76f, 0.82f, 0.91f, 1.0f), "%s", heroDesc);
    ImGui::PopTextWrapPos();
    ImGui::PopFont();

    ImGui::SetCursorPos(ImVec2(padX + contentW - togW - dp(18), dp(18) + (heroH - dp(28.0f)) * 0.5f));
    bool gm = globalOn;
    ImGui::PushFont(fonts_.regular, 19.5f);
    if (DolbyToggle("##card_global_tog", &gm, "已开启", "已关闭", dpiScale_)) {
        requestGlobalSpatialMode(gm, true);
    }
    ImGui::PopFont();

    // 2. Sub-tabs + Right-Aligned Dynamic Action Buttons
    static int subTab = 0;
    const float subY = dp(18) + heroH + dp(16);
    ImGui::SetCursorPos(ImVec2(padX, subY));
    const char* subLbls[2] = { "正在播放的应用", "游戏 7.1 自动预设" };
    ImGui::PushFont(fonts_.regular, 19.0f);
    DolbySegmented("##apps_subtab", subLbls, 2, &subTab, dp(404), dp(40), dpiScale_);
    ImGui::PopFont();

    ImGui::PushFont(fonts_.regular, 18.0f);
    const float bRefW = ImGui::CalcTextSize("刷新列表").x + dp(24.0f);
    const float bAllW = ImGui::CalcTextSize("全部接入").x + dp(24.0f);
    const float bResW = ImGui::CalcTextSize("全部还原").x + dp(24.0f);
    const float bGap  = dp(8.0f);
    const float bH    = dp(36.0f);
    if (!globalOn && subTab == 0) {
        const float bx0 = padX + contentW - (bRefW + bAllW + bResW + bGap * 2.0f);
        ImGui::SetCursorPos(ImVec2(bx0, subY + dp(2)));
        if (DolbyOutlineButton("刷新列表", ImVec2(bRefW, bH), dpiScale_)) {
            postControlTask([this]() { workerRefreshSessions(); });
        }
        ImGui::SetCursorPos(ImVec2(bx0 + bRefW + bGap, subY + dp(2)));
        if (DolbyOutlineButton("全部接入", ImVec2(bAllW, bH), dpiScale_, true)) {
            auto appsCopy = uiSnap_.sessions;
            for (const auto& s : appsCopy) {
                if (!s.isVoiceExcluded) toggleInWList(config_.autoRouteApps, s.exeName, true);
            }
            configDirty_ = true;
            auto listCopy = config_.autoRouteApps;
            postControlTask([this, appsCopy, listCopy]() {
                wAutoRouteApps_ = listCopy;
                for (const auto& s : appsCopy) {
                    if (!s.isVoiceExcluded && !wActiveVirtualId_.empty()) {
                        router_.routeProcessGroup(s.allPids, s.exeName, wActiveVirtualId_, false);
                    }
                }
                workerRefreshSessions();
            });
        }
        ImGui::SetCursorPos(ImVec2(bx0 + bRefW + bAllW + bGap * 2.0f, subY + dp(2)));
        if (DolbyOutlineButton("全部还原", ImVec2(bResW, bH), dpiScale_)) {
            config_.autoRouteApps.clear();
            configDirty_ = true;
            postControlTask([this]() {
                wAutoRouteApps_.clear();
                router_.unrouteAll(true);
                workerRefreshSessions();
            });
        }
    } else {
        ImGui::SetCursorPos(ImVec2(padX + contentW - bRefW, subY + dp(2)));
        if (DolbyOutlineButton("刷新列表", ImVec2(bRefW, bH), dpiScale_)) {
            postControlTask([this]() { workerRefreshSessions(); });
        }
    }
    ImGui::PopFont();

    // 3. Scrollable App / Game List
    const float listTop = subY + dp(50);
    const float listH = std::max(dp(160), height - listTop - dp(16));
    ImGui::SetCursorPos(ImVec2(padX, listTop));
    ImGui::BeginChild("##apps_scroll", ImVec2(contentW, listH), ImGuiChildFlags_None);
    ImDrawList* sdl = ImGui::GetWindowDrawList();

    if (subTab == 0) {
        if (uiSnap_.sessions.empty()) {
            ImGui::SetCursorPos(ImVec2(dp(10), dp(18)));
            ImGui::PushTextWrapPos(ImGui::GetContentRegionAvail().x - dp(12));
            ImGui::TextDisabled(uiSnap_.audioInitialized
                                    ? "暂未检测到正在发声的应用。打开音乐播放器、浏览器或游戏后会自动出现在这里。"
                                    : "正在后台扫描音频会话...");
            ImGui::PopTextWrapPos();
        } else {
            const float appTogW = CalcDolbyToggleWidth("已接入", "直通", dpiScale_);
            for (size_t i = 0; i < uiSnap_.sessions.size(); ++i) {
                const auto& s = uiSnap_.sessions[i];
                const float rowH = dp(54);
                const ImVec2 rp0 = ImGui::GetCursorScreenPos();
                const float rw = ImGui::GetContentRegionAvail().x;
                const float rowTopLocal = rp0.y - ImGui::GetWindowPos().y;
                const float rcy = rp0.y + rowH * 0.5f;

                if (ImGui::IsMouseHoveringRect(rp0, ImVec2(rp0.x + rw, rp0.y + rowH))) {
                    sdl->AddRectFilled(rp0, ImVec2(rp0.x + rw, rp0.y + rowH), IM_COL32(255, 255, 255, 8), dp(6));
                }
                sdl->AddLine(ImVec2(rp0.x, rp0.y + rowH - 1.0f), ImVec2(rp0.x + rw, rp0.y + rowH - 1.0f), kColHairline, 1.0f);
                sdl->AddCircleFilled(ImVec2(rp0.x + dp(14), rcy), dp(4.8f),
                                     s.isActive ? kColGreen : IM_COL32(106, 120, 144, 165), 12);

                float rightCtrlW = appTogW + dp(10);
                if (s.isVoiceExcluded) rightCtrlW = ImGui::CalcTextSize("物理直通").x + dp(16);
                else if (globalOn)     rightCtrlW = ImGui::CalcTextSize("全局已接入").x + dp(16);

                ImGui::PushFont(fonts_.regular, 16.5f);
                float pillsTotalW = 0.0f;
                const bool showPlayPill = !s.isVoiceExcluded && s.isActive;
                const bool showRestartPill = !s.isVoiceExcluded && !globalOn && s.isRoutedToVirtual && s.isActive && !s.activeStreamOnVirtual;
                if (s.isVoiceExcluded) {
                    pillsTotalW = ImGui::CalcTextSize("通话 / 专业音频直通").x + dp(34);
                } else {
                    if (showPlayPill)    pillsTotalW += ImGui::CalcTextSize("播放中").x + dp(34);
                    if (showRestartPill) pillsTotalW += ImGui::CalcTextSize("请暂停再播放生效").x + dp(34);
                }
                ImGui::PopFont();

                const std::string exeUtf8 = AudioDeviceManager::wideToUtf8(s.exeName);
                const float nameMaxW = std::max(dp(100.0f), rw - dp(32.0f) - rightCtrlW - pillsTotalW - dp(16.0f));
                const std::string dispExe = TruncateUtf8ToWidth(exeUtf8, nameMaxW);

                ImGui::SetCursorPos(ImVec2(dp(32), rowTopLocal + (rowH - ImGui::GetTextLineHeight()) * 0.5f));
                ImGui::Text("%s", dispExe.c_str());

                float pillX = rp0.x + dp(32) + ImGui::CalcTextSize(dispExe.c_str()).x + dp(14);
                ImGui::PushFont(fonts_.regular, 16.5f);
                const float pillY = rcy - (ImGui::GetTextLineHeight() + dp(7.0f)) * 0.5f;
                if (s.isVoiceExcluded) {
                    DrawStatusPill(sdl, ImVec2(pillX, pillY), "通话 / 专业音频直通", kColAmber, dpiScale_);
                } else {
                    if (showPlayPill) {
                        float pw = 0.0f;
                        DrawStatusPill(sdl, ImVec2(pillX, pillY), "播放中", kColGreen, dpiScale_, &pw);
                        pillX += pw + dp(8);
                    }
                    if (showRestartPill) {
                        DrawStatusPill(sdl, ImVec2(pillX, pillY), "请暂停再播放生效", kColAmber, dpiScale_);
                    }
                }
                ImGui::PopFont();

                if (s.isVoiceExcluded) {
                    const float tw = ImGui::CalcTextSize("物理直通").x;
                    ImGui::SetCursorPos(ImVec2(rw - tw - dp(8), rowTopLocal + (rowH - ImGui::GetTextLineHeight()) * 0.5f));
                    ImGui::TextDisabled("物理直通");
                } else if (globalOn) {
                    const float tw = ImGui::CalcTextSize("全局已接入").x;
                    ImGui::SetCursorPos(ImVec2(rw - tw - dp(8), rowTopLocal + (rowH - ImGui::GetTextLineHeight()) * 0.5f));
                    ImGui::TextColored(ImVec4(0.20f, 0.86f, 0.58f, 1.0f), "全局已接入");
                } else {
                    ImGui::SetCursorPos(ImVec2(rw - appTogW - dp(6), rowTopLocal + (rowH - dp(27.0f)) * 0.5f));
                    ImGui::PushID(static_cast<int>(i + 500));
                    bool routed = s.isRoutedToVirtual;
                    if (DolbyToggle("##app_tog", &routed, "已接入", "直通", dpiScale_)) {
                        toggleInWList(config_.autoRouteApps, s.exeName, routed);
                        configDirty_ = true;
                        auto pidsCopy = s.allPids;
                        auto exeCopy = s.exeName;
                        auto listCopy = config_.autoRouteApps;
                        postControlTask([this, routed, pidsCopy, exeCopy, listCopy]() {
                            wAutoRouteApps_ = listCopy;
                            if (routed && !wActiveVirtualId_.empty()) {
                                router_.routeProcessGroup(pidsCopy, exeCopy, wActiveVirtualId_, false);
                            } else {
                                router_.unrouteProcessGroup(pidsCopy, exeCopy);
                            }
                            workerRefreshSessions();
                        });
                    }
                    ImGui::PopID();
                }
                ImGui::SetCursorPos(ImVec2(0, rowTopLocal + rowH));
                ImGui::Dummy(ImVec2(0, 0));
            }
        }
    } else {
        ImGui::PushTextWrapPos(ImGui::GetContentRegionAvail().x - dp(10));
        ImGui::PushFont(fonts_.regular, 18.0f);
        ImGui::TextDisabled("开启“一键全局应用”时，全部 7.1 游戏会自动进入多声道直通；单应用模式下也可在此预设需要自动接入的游戏：");
        ImGui::PopFont();
        ImGui::PopTextWrapPos();
        ImGui::Dummy(ImVec2(0, dp(10)));
        if (uiSnap_.installedGames.empty()) {
            ImGui::TextDisabled("暂未扫描到已安装的游戏记录。");
        } else {
            const float gmTogW = CalcDolbyToggleWidth("自动 7.1", "关闭", dpiScale_);
            for (size_t i = 0; i < uiSnap_.installedGames.size(); ++i) {
                auto& g = uiSnap_.installedGames[i];
                const float rowH = dp(50);
                const ImVec2 rp0 = ImGui::GetCursorScreenPos();
                const float rw = ImGui::GetContentRegionAvail().x;
                const float rowTopLocal = rp0.y - ImGui::GetWindowPos().y;
                if (ImGui::IsMouseHoveringRect(rp0, ImVec2(rp0.x + rw, rp0.y + rowH))) {
                    sdl->AddRectFilled(rp0, ImVec2(rp0.x + rw, rp0.y + rowH), IM_COL32(255, 255, 255, 8), dp(6));
                }
                sdl->AddLine(ImVec2(rp0.x, rp0.y + rowH - 1.0f), ImVec2(rp0.x + rw, rp0.y + rowH - 1.0f), kColHairline, 1.0f);
                const std::string gName = TruncateUtf8ToWidth(AudioDeviceManager::wideToUtf8(g.exeName),
                                                              std::max(dp(120.0f), rw - gmTogW - dp(24.0f)));
                ImGui::SetCursorPos(ImVec2(dp(10), rowTopLocal + (rowH - ImGui::GetTextLineHeight()) * 0.5f));
                ImGui::Text("%s", gName.c_str());

                ImGui::SetCursorPos(ImVec2(rw - gmTogW - dp(6), rowTopLocal + (rowH - dp(27.0f)) * 0.5f));
                ImGui::PushID(static_cast<int>(i + 8000));
                bool en = g.autoRoute71;
                if (DolbyToggle("##gm_tog", &en, "自动 7.1", "关闭", dpiScale_)) {
                    g.autoRoute71 = en;
                    toggleInWList(config_.gameProfiles71, g.exeName, en);
                    configDirty_ = true;
                    auto gpCopy = config_.gameProfiles71;
                    postControlTask([this, gpCopy]() {
                        wGameProfiles71_ = gpCopy;
                        for (auto& wg : wInstalledGames_) wg.autoRoute71 = containsW(wGameProfiles71_, wg.exeName);
                        publishSnapshotFromWorker();
                    });
                }
                ImGui::PopID();
                ImGui::SetCursorPos(ImVec2(0, rowTopLocal + rowH));
                ImGui::Dummy(ImVec2(0, 0));
            }
        }
    }
    ImGui::EndChild();
    ImGui::EndChild();
}

// =============================================================================
// VIEW 4: 高级调音 (SPLIT MODE vs 7.1 ENGINE + RESET TO DEFAULT + DIAGNOSTICS)
// =============================================================================
void SpatialStageApp::renderPageAdvanced(float width, float height) {
    ImGui::BeginChild("##page_adv", ImVec2(width, height), ImGuiChildFlags_None,
                      ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    bool changed = false;

    const float padX = dp(40.0f);
    const float contentW = width - padX * 2.0f;
    const bool isNative = (engine_.meters().activeNativeSurround.load(std::memory_order_relaxed) != 0);
    const bool isHt = (config_.params.outputTarget != OutputTarget::Headphones);

    // Header Row: Title + Right-Aligned "恢复默认" Button
    const float topY = dp(16.0f);
    ImGui::SetCursorPos(ImVec2(padX, topY));
    ImGui::PushFont(fonts_.bold ? fonts_.bold : fonts_.regular, 32.0f);
    ImGui::Text("高级调音与音频诊断");
    ImGui::PopFont();

    ImGui::PushFont(fonts_.regular, 18.0f);
    const float resetBtnW = ImGui::CalcTextSize("恢复默认").x + dp(28.0f);
    ImGui::SetCursorPos(ImVec2(padX + contentW - resetBtnW, topY + dp(2.0f)));
    if (DolbyOutlineButton("恢复默认##adv_reset", ImVec2(resetBtnW, dp(36.0f)), dpiScale_)) {
        auto& p = config_.params;
        p.engineMode = EngineMode::WideStage3OA;
        preferred71Engine_ = EngineMode::WideStage71OBR;
        p.roomProfile = RoomProfile::Ambient;
        p.latencyMode = LatencyMode::MusicBalanced;
        p.inputOverride = InputOverride::Auto;
        p.stretchMaxDeg = 135.0f;
        p.stretchCurve = 0.90f;
        p.ambienceAmount = 1.00f;
        p.heightAmount = 0.20f;
        p.leakCenter = 0.00f;
        p.vocalDirectMix = 0.00f;
        p.diffuseAmbientSend = 1.00f;
        p.rearAirDb = 0.00f;
        p.bassBypassEnabled = true;
        p.bassBypassHz = 100.0f;
        p.earyLeakCenter = 0.00f;
        p.earyCrosstalk = 0.10f;
        p.earyRearBias = 0.50f;
        p.earyLfeCutoffHz = 80.0f;
        p.earyLfeLevelDb = 0.0f;
        p.levelerStrength = LevelerStrength::Off;
        preferredLevelerStrength_ = LevelerStrength::Light;
        p.userTrimDb = 0.0f;
        p.lfeTrimMinus10Db = false;
        config_.activePreset = PresetId::MusicWideStage;
        changed = true;
    }
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("将空间模式、7.1 算法、延迟与全部高级调音参数恢复为出厂默认\n（保留您的设备选择、应用路由与均衡器设置）");
    }
    ImGui::PopFont();

    const float colY = dp(68);
    const float availH = std::max(dp(280.0f), height - colY - dp(14.0f));
    const float colGap = dp(24.0f);
    const float leftW = std::floor((contentW - colGap) * 0.55f);
    const float rightX = padX + leftW + colGap;
    const float rightW = contentW - leftW - colGap;

    // Left Scrollable Tuning Column
    ImGui::SetCursorPos(ImVec2(padX, colY));
    ImGui::BeginChild("##adv_left_scroll", ImVec2(leftW, availH), ImGuiChildFlags_None);
    const float lw = ImGui::GetContentRegionAvail().x - dp(8.0f);

    // 1) Independent Row 1: 虚拟声场模式 (全景声 | 虚拟 7.1 | 虚拟 2.0 音箱) — Synced with main page!
    const bool modeLocked = isNative || isHt;
    ImGui::PushFont(fonts_.regular, 19.5f);
    ImGui::TextColored(ImVec4(0.84f, 0.89f, 0.96f, 1.0f), "虚拟声场模式");
    if (isNative) {
        ImGui::SameLine();
        ImGui::PushFont(fonts_.regular, 16.5f);
        const char* nt = "原生多声道直通中";
        ImGui::SetCursorPosX(lw - ImGui::CalcTextSize(nt).x);
        ImGui::TextColored(ImVec4(0.20f, 0.86f, 0.58f, 1.0f), "%s", nt);
        ImGui::PopFont();
    }
    ImGui::PopFont();
    if (modeLocked) ImGui::BeginDisabled();
    ImGui::PushFont(fonts_.regular, 18.0f);
    const char* advModeLbls[3] = { "全景声", "虚拟 7.1", "虚拟 2.0 音箱" };
    int advModeIdx = 0;
    if (config_.params.engineMode == EngineMode::WideStage71OBR || config_.params.engineMode == EngineMode::EaryRef) {
        advModeIdx = 1;
    } else if (config_.params.engineMode == EngineMode::VirtualStereo20) {
        advModeIdx = 2;
    }
    if (DolbySegmented("##adv_mode", advModeLbls, 3, &advModeIdx, lw, dp(38), dpiScale_)) {
        if (advModeIdx == 0)      config_.params.engineMode = EngineMode::WideStage3OA;
        else if (advModeIdx == 1) config_.params.engineMode = preferred71Engine_;
        else                      config_.params.engineMode = EngineMode::VirtualStereo20;
        changed = true;
    }
    ImGui::PopFont();
    if (modeLocked) ImGui::EndDisabled();

    ImGui::Dummy(ImVec2(0, dp(10)));

#ifdef SPATIALSTAGE_INTERNAL_AB_BENCH
    // 2) Independent Row 2: 7.1 环绕算法 (SpatialStage vs Eary 经典) — Optional A/B benchmark build only
    const bool in71Mode = !modeLocked && (advModeIdx == 1);
    ImGui::PushFont(fonts_.regular, 19.5f);
    ImGui::TextColored(ImVec4(0.84f, 0.89f, 0.96f, 1.0f), "7.1 环绕算法");
    ImGui::SameLine();
    ImGui::PushFont(fonts_.regular, 16.5f);
    const char* algNote = in71Mode ? "当前生效中" : "切至「虚拟 7.1」时生效";
    ImGui::SetCursorPosX(lw - ImGui::CalcTextSize(algNote).x);
    if (in71Mode) ImGui::TextColored(ImVec4(0.15f, 0.85f, 0.96f, 1.0f), "%s", algNote);
    else          ImGui::TextDisabled("%s", algNote);
    ImGui::PopFont();
    ImGui::PopFont();

    ImGui::PushFont(fonts_.regular, 18.0f);
    const char* algLbls[2] = { "SpatialStage (推荐)", "Eary 经典" };
    int algIdx = (preferred71Engine_ == EngineMode::EaryRef) ? 1 : 0;
    if (DolbySegmented("##adv_71_alg", algLbls, 2, &algIdx, lw, dp(38), dpiScale_)) {
        preferred71Engine_ = (algIdx == 1) ? EngineMode::EaryRef : EngineMode::WideStage71OBR;
        if (in71Mode) {
            config_.params.engineMode = preferred71Engine_;
            changed = true;
        }
    }
    ImGui::PopFont();
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("选择「虚拟 7.1」模式下使用的上混算法：\n"
                          "• SpatialStage：新一代协方差域 Löwdin 正交 7.1 算法（推荐）\n"
                          "• Eary 经典：经典 7.1 空间扩展参考对照算法（仅在开启内部 A/B 基准编译开关时可用）");
    }

    ImGui::Dummy(ImVec2(0, dp(10)));
#endif

    // 3) Latency & Resolution Mode
    const bool latDisabled = isNative || (config_.params.engineMode == EngineMode::VirtualStereo20) ||
                             (config_.params.engineMode == EngineMode::EaryRef);
    if (latDisabled) ImGui::BeginDisabled();
    ImGui::PushFont(fonts_.regular, 19.5f);
    ImGui::TextColored(ImVec4(0.84f, 0.89f, 0.96f, 1.0f), "延迟与解析模式");
    ImGui::PopFont();
    ImGui::PushFont(fonts_.regular, 18.0f);
    const char* latLbls[3] = { "低延迟 9.3ms", "音乐平衡", "高解析 2048" };
    int latIdx = static_cast<int>(config_.params.latencyMode);
    if (DolbySegmented("##adv_lat", latLbls, 3, &latIdx, lw, dp(38), dpiScale_)) {
        config_.params.latencyMode = static_cast<LatencyMode>(latIdx);
        config_.activePreset = PresetId::Custom;
        changed = true;
    }
    ImGui::PopFont();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
        ImGui::SetTooltip("低延迟 9.3ms：看视频与电影防音画不同步\n音乐平衡：日常听歌推荐，解析与延迟均衡\n高解析 2048：更细腻的低频分离度，适合纯音乐");
    }
    if (latDisabled) ImGui::EndDisabled();

    ImGui::Dummy(ImVec2(0, dp(10)));

    // 4) Input Channel Mode (ALWAYS active so user can override Native 7.1 detection if desired)
    ImGui::PushFont(fonts_.regular, 19.5f);
    ImGui::TextColored(ImVec4(0.84f, 0.89f, 0.96f, 1.0f), "输入声道模式");
    ImGui::PopFont();
    ImGui::PushFont(fonts_.regular, 18.0f);
    const char* inItems[3] = { "自动识别", "强制立体声", "强制原生 7.1" };
    int inIdx = static_cast<int>(config_.params.inputOverride);
    if (DolbySegmented("##adv_in", inItems, 3, &inIdx, lw, dp(38), dpiScale_)) {
        config_.params.inputOverride = static_cast<InputOverride>(inIdx);
        changed = true;
    }
    ImGui::PopFont();
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("自动识别：2.0 音乐自动空间化，5.1/7.1 游戏 150ms 自动切入多声道直通。");
    }

    ImGui::Dummy(ImVec2(0, dp(10)));

    // 5) Volume Leveler Strength
    ImGui::PushFont(fonts_.regular, 19.5f);
    ImGui::TextColored(ImVec4(0.84f, 0.89f, 0.96f, 1.0f), "音量调节器强度");
    ImGui::PopFont();
    ImGui::PushFont(fonts_.regular, 18.0f);
    const char* lvItems[4] = { "关闭", "轻度", "中度", "强力" };
    int lvIdx = static_cast<int>(config_.params.levelerStrength);
    if (DolbySegmented("##adv_lv_str", lvItems, 4, &lvIdx, lw, dp(38), dpiScale_)) {
        config_.params.levelerStrength = static_cast<LevelerStrength>(lvIdx);
        if (config_.params.levelerStrength != LevelerStrength::Off) {
            preferredLevelerStrength_ = config_.params.levelerStrength;
        }
        changed = true;
    }
    ImGui::PopFont();

    ImGui::Dummy(ImVec2(0, dp(14)));
    ImGui::Separator();
    ImGui::Dummy(ImVec2(0, dp(10)));

    // 6) Detailed Acoustic Fine-Tuning Sliders
    auto advSlider = [&](const char* lbl, const char* tip, float* val, float vmin, float vmax, float vdef, const char* fmt, bool pctScale) {
        ImGui::PushFont(fonts_.regular, 19.0f);
        ImGui::Text("%s", lbl);
        ImGui::PopFont();
        if (tip && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) ImGui::SetTooltip("%s", tip);
        ImGui::SameLine();
        char vb[28];
        std::snprintf(vb, sizeof(vb), fmt, pctScale ? (*val * 100.0f) : *val);
        ImGui::PushFont(fonts_.mono ? fonts_.mono : fonts_.regular, 18.0f);
        ImGui::SetCursorPosX(lw - ImGui::CalcTextSize(vb).x);
        ImGui::TextColored(ImVec4(0.15f, 0.85f, 0.96f, 1.0f), "%s", vb);
        ImGui::PopFont();
        if (DolbyHSlider(lbl, lw, val, vmin, vmax, vdef, dpiScale_)) {
            config_.activePreset = PresetId::Custom;
            changed = true;
        }
        if (tip && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) ImGui::SetTooltip("%s\n（双击滑块恢复默认）", tip);
        ImGui::Dummy(ImVec2(0, dp(5)));
    };

    const bool isEaryMode = !isNative && (config_.params.engineMode == EngineMode::EaryRef);
    const bool isWideMode = !isNative && (config_.params.engineMode == EngineMode::WideStage3OA ||
                                          config_.params.engineMode == EngineMode::WideStage71OBR);

    if (isEaryMode) {
        ImGui::PushFont(fonts_.regular, 18.0f);
        ImGui::TextColored(ImVec4(0.38f, 0.85f, 1.0f, 1.0f), "Eary 7.1 经典参数（双击滑块恢复默认）");
        ImGui::PopFont();
        ImGui::Dummy(ImVec2(0, dp(6)));
        advSlider("Leak Center（中置泄漏）", "将部分中置人声分配到左右前方声道，缓解中置过窄。", &config_.params.earyLeakCenter, 0.0f, 1.5f, 0.00f, "%.2f", false);
        advSlider("Crosstalk（串扰平滑）", "相邻虚拟声道之间的轻微串扰，使声像过渡更圆润。", &config_.params.earyCrosstalk, 0.0f, 0.5f, 0.10f, "%.2f", false);
        advSlider("Rear Bias（后置偏置）", "调节侧向与后置环绕之间的能量分配倾向。", &config_.params.earyRearBias, 0.0f, 1.0f, 0.50f, "%.2f", false);
        advSlider("LFE 分频点", "低频效果声道的 4 阶 Bessel 低通分频频率。", &config_.params.earyLfeCutoffHz, 40.0f, 200.0f, 80.0f, "%.0f Hz", false);
        advSlider("LFE 增益", "低频效果声道增益（拉至最左 -12.1 dB 时关闭）。", &config_.params.earyLfeLevelDb, -12.1f, 12.0f, 0.0f, "%+.1f dB", false);
    } else {
        if (!isWideMode) ImGui::BeginDisabled();
        advSlider("Leak Center（中置泄漏）", "将部分中置能量自然铺开到左右前场，增强前场宽度。", &config_.params.leakCenter, 0.0f, 1.5f, 0.00f, "%.2f", false);
        advSlider("人声直达清晰度", "向中置人声混入无反射直达成分，提高对白与人声贴耳感。", &config_.params.vocalDirectMix, 0.0f, 1.0f, 0.00f, "%.0f%%", true);
        advSlider("房间混响融合度", "控制空间声场进入虚拟听音室的比例（100% 为完全统一声场）。", &config_.params.diffuseAmbientSend, 0.0f, 1.0f, 1.00f, "%.0f%%", true);
        advSlider("3D 垂直高度感", "抬升全景声外围与上方穹顶的空间高度层次。", &config_.params.heightAmount, 0.0f, 1.0f, 0.20f, "%.0f%%", true);
        advSlider("高频空气感（>3.5kHz）", "轻微提亮外围环绕高频，增强空间通透度。", &config_.params.rearAirDb, 0.0f, 1.5f, 0.00f, "+%.2f dB", false);
        advSlider("声场展开曲线 γ", "控制声像从前方展开至侧后方的非线性分布曲率。", &config_.params.stretchCurve, 0.50f, 1.50f, 0.90f, "%.2f", false);

        ImGui::Dummy(ImVec2(0, dp(4)));
        ImGui::PushFont(fonts_.regular, 18.5f);
        if (DolbyToggle("##bass_bp", &config_.params.bassBypassEnabled,
                        "低频纯净保护（100Hz LR4 直达）：已开", "低频纯净保护（100Hz LR4 直达）：已关", dpiScale_)) {
            changed = true;
        }
        ImGui::PopFont();
        if (!isWideMode) ImGui::EndDisabled();
    }

    ImGui::Dummy(ImVec2(0, dp(10)));
    advSlider("输出音量微调", "整体输出电平微调，方便不同音源或盲听时对齐响度。", &config_.params.userTrimDb, -12.0f, 6.0f, 0.0f, "%+.1f dB", false);

    if (isHt) {
        ImGui::PushFont(fonts_.regular, 18.5f);
        if (DolbyToggle("##lfe_trim", &config_.params.lfeTrimMinus10Db,
                        "HDMI 功放 LFE -10 dB 校准：已开", "HDMI 功放 LFE -10 dB 校准：已关", dpiScale_)) {
            changed = true;
        }
        ImGui::PopFont();
    }
    ImGui::Dummy(ImVec2(0, dp(14)));
    ImGui::EndChild();

    // Right Scroll-Safe Glass Diagnostics Card
    ImGui::SetCursorPos(ImVec2(rightX, colY));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(dp(20), dp(18)));
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(22.0f / 255.0f, 28.0f / 255.0f, 44.0f / 255.0f, 0.84f));
    ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(1.0f, 1.0f, 1.0f, 0.16f));
    ImGui::PushStyleVar(ImGuiStyleVar_ChildBorderSize, 1.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, dp(12.0f));
    ImGui::BeginChild("##adv_diag_card", ImVec2(rightW, availH), ImGuiChildFlags_Borders);

    const auto& tel = bridge_.telemetry();
    const auto st = static_cast<BridgeState>(tel.state.load(std::memory_order_relaxed));
    const float innerW = ImGui::GetContentRegionAvail().x;

    ImGui::PushFont(fonts_.bold ? fonts_.bold : fonts_.regular, 22.5f);
    ImGui::Text("音频状态与诊断");
    ImGui::PopFont();
    ImGui::Dummy(ImVec2(0, dp(10)));

    auto diagRow = [&](const char* k, const std::string& v, ImVec4 vc) {
        ImGui::PushFont(fonts_.regular, 18.0f);
        ImGui::TextDisabled("%s", k);
        const float keyW = ImGui::CalcTextSize(k).x;
        ImGui::PopFont();
        ImGui::SameLine();
        ImGui::PushFont(fonts_.mono ? fonts_.mono : fonts_.regular, 17.5f);
        const std::string tr = TruncateUtf8ToWidth(v, std::max(dp(90.0f), innerW - keyW - dp(16.0f)));
        ImGui::SetCursorPosX(dp(20) + innerW - ImGui::CalcTextSize(tr.c_str()).x);
        ImGui::TextColored(vc, "%s", tr.c_str());
        ImGui::PopFont();
        ImGui::Dummy(ImVec2(0, dp(4)));
    };

    diagRow("运行状态", st == BridgeState::Running ? "实时运行中" : (uiSnap_.probingDevices ? "后台检测中" : "等待重连"),
            st == BridgeState::Running ? ImVec4(0.20f, 0.86f, 0.58f, 1.0f) : ImVec4(0.98f, 0.75f, 0.22f, 1.0f));
    diagRow("虚拟输入", uiSnap_.preflight.preferredVirtualName + " (" + std::to_string(tel.captureChannels.load()) + "ch)",
            uiSnap_.preflight.virtualSinkPassesAudio ? ImVec4(0.92f, 0.95f, 1.0f, 1.0f) : ImVec4(1.0f, 0.45f, 0.45f, 1.0f));
    diagRow("回环检测", !uiSnap_.audioInitialized ? "检测中..." : (uiSnap_.preflight.virtualSinkPassesAudio ? "正常" : "无回环信号"),
            uiSnap_.preflight.virtualSinkPassesAudio ? ImVec4(0.20f, 0.86f, 0.58f, 1.0f) : ImVec4(1.0f, 0.45f, 0.45f, 1.0f));
    diagRow("物理输出", uiSnap_.preflight.preferredPhysicalName + " (" + std::to_string(tel.renderChannels.load()) + "ch" +
            (tel.renderRawMode.load() ? " RAW)" : ")"), ImVec4(0.92f, 0.95f, 1.0f, 1.0f));

    char buf[64];
    std::snprintf(buf, sizeof(buf), "%.1f ms (算法 %d 帧)",
                  telDisp_.dispLatMs, engine_.currentAlgoLatencySamples());
    diagRow("端到端延迟", buf, ImVec4(0.38f, 0.85f, 1.0f, 1.0f));

    std::snprintf(buf, sizeof(buf), "%.1f%% 单核", telDisp_.dispCpuPct);
    diagRow("DSP 占用", buf, ImVec4(0.88f, 0.92f, 0.98f, 1.0f));

    std::snprintf(buf, sizeof(buf), "%+.0f ppm (%llu/%llu)",
                  telDisp_.dispPpm,
                  static_cast<unsigned long long>(tel.drift.underruns.load()),
                  static_cast<unsigned long long>(tel.drift.overruns.load()));
    diagRow("时钟同步", buf, ImVec4(0.88f, 0.92f, 0.98f, 1.0f));

    std::snprintf(buf, sizeof(buf), "%.1f dB", engine_.meters().limiterGrDb.load(std::memory_order_relaxed));
    diagRow("防破音保护", buf, ImVec4(0.88f, 0.92f, 0.98f, 1.0f));

    std::snprintf(buf, sizeof(buf), "%.0f dBFS", telDisp_.dispOutDb);
    diagRow("实时输出", buf, ImVec4(0.88f, 0.92f, 0.98f, 1.0f));

    ImGui::Dummy(ImVec2(0, dp(16)));
    ImGui::PushFont(fonts_.regular, 18.0f);
    const float btnHalfW = (innerW - dp(10.0f)) * 0.5f;
    if (DolbyOutlineButton("切换设备##diag_dev", ImVec2(btnHalfW, dp(38)), dpiScale_, true)) {
        openDeviceModal_ = true;
    }
    ImGui::SameLine(0, dp(10));
    if (DolbyOutlineButton("声音面板##diag_cpl", ImVec2(btnHalfW, dp(38)), dpiScale_)) {
        ShellExecuteW(nullptr, L"open", L"mmsys.cpl", nullptr, nullptr, SW_SHOWNORMAL);
    }
    ImGui::PopFont();

    ImGui::EndChild();
    ImGui::PopStyleVar(3);
    ImGui::PopStyleColor(2);

    if (changed) pushParamsAndSave(false);
    ImGui::EndChild();
}

// =============================================================================
// OVERFLOW-PROOF STATUS FOOTER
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

    ImGui::PushFont(fonts_.regular, 17.5f);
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

    ImGui::PushFont(fonts_.regular, 17.5f);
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
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("完整音频链路：\n  虚拟输入：%s\n  输出设备：%s%s",
                              fullVirt.c_str(), fullPhys.c_str(),
                              tel.renderRawMode.load() ? " (RAW 直出)" : "");
        }
    } else {
        ImGui::PopFont();
    }

    ImGui::PushFont(fonts_.regular, 17.5f);
    ImGui::SetCursorPos(ImVec2(w - rightBlockW, (h - dp(34)) * 0.5f));
    if (DolbyOutlineButton("切换设备##ft_dev", ImVec2(btn1W, dp(34)), dpiScale_)) {
        openDeviceModal_ = true;
    }
    ImGui::SameLine(0, dp(8));
    if (DolbyOutlineButton("声音面板##ft_cpl", ImVec2(btn2W, dp(34)), dpiScale_)) {
        ShellExecuteW(nullptr, L"open", L"mmsys.cpl", nullptr, nullptr, SW_SHOWNORMAL);
    }
    ImGui::PopFont();

    const bool isHp = (config_.params.outputTarget == OutputTarget::Headphones);
    DrawVectorIcon(dl, isHp ? VectorIcon::Headphones : VectorIcon::HomeTheater,
                   ImVec2(p0.x + w - dp(24), cy), dp(8.8f), kColCyan, dpiScale_);

    ImGui::EndChild();
}

// =============================================================================
// SETTINGS & ASYNC DEVICE PICKER MODALS (CENTERED + SCROLL-SAFE + CUSTOM CARDS!)
// =============================================================================
void SpatialStageApp::renderSettingsPopup() {
    if (openSettingsModal_) {
        ImGui::OpenPopup("SpatialStage 设置");
        openSettingsModal_ = false;
    }
    ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(dp(24), dp(22)));
    if (ImGui::BeginPopupModal("SpatialStage 设置", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        bool changed = false;
        ImGui::PushFont(fonts_.regular, 19.5f);
        if (DolbyToggle("##set_osd", &config_.osdEnabled,
                        "切换环绕声时显示桌面提示弹窗 (OSD)：已开", "切换环绕声时显示桌面提示弹窗 (OSD)：已关", dpiScale_)) {
            const bool en = config_.osdEnabled;
            postControlTask([this, en]() { wOsdEnabled_ = en; });
            changed = true;
        }
        ImGui::Dummy(ImVec2(0, dp(8)));
        if (DolbyToggle("##set_tray", &config_.closeToTray,
                        "关闭窗口时最小化到托盘继续运行", "关闭窗口时直接退出程序", dpiScale_)) changed = true;
        ImGui::Dummy(ImVec2(0, dp(8)));
        if (DolbyToggle("##set_boot", &config_.launchAtLogin,
                        "开机自动启动并静默运行在托盘", "不开机自启", dpiScale_)) {
            ConfigStore::setLaunchAtLogin(config_.launchAtLogin);
            changed = true;
        }
        ImGui::Dummy(ImVec2(0, dp(12)));
        ImGui::Separator();
        ImGui::Dummy(ImVec2(0, dp(10)));

        ImGui::Text("全局开关快捷键（当前：%s）",
                    TrayAndHotkey::formatHotkeyLabel(config_.hotkeyModifiers, config_.hotkeyVk).c_str());
        ImGui::Dummy(ImVec2(0, dp(8)));
        ImGui::PushFont(fonts_.regular, 18.0f);
        if (DolbyOutlineButton("Win+Alt+V", ImVec2(0, dp(34)), dpiScale_, config_.hotkeyVk == 'V' && (config_.hotkeyModifiers & MOD_WIN))) {
            config_.hotkeyModifiers = MOD_WIN | MOD_ALT; config_.hotkeyVk = 'V';
            hotkeyConflict_ = !trayHotkey_.registerHotkey(hwnd_, config_.hotkeyModifiers, config_.hotkeyVk);
            changed = true;
        }
        ImGui::SameLine(0, dp(8));
        if (DolbyOutlineButton("Win+Alt+S", ImVec2(0, dp(34)), dpiScale_, config_.hotkeyVk == 'S' && (config_.hotkeyModifiers & MOD_WIN))) {
            config_.hotkeyModifiers = MOD_WIN | MOD_ALT; config_.hotkeyVk = 'S';
            hotkeyConflict_ = !trayHotkey_.registerHotkey(hwnd_, config_.hotkeyModifiers, config_.hotkeyVk);
            changed = true;
        }
        ImGui::SameLine(0, dp(8));
        if (DolbyOutlineButton("Ctrl+Alt+V", ImVec2(0, dp(34)), dpiScale_, config_.hotkeyVk == 'V' && (config_.hotkeyModifiers & MOD_CONTROL))) {
            config_.hotkeyModifiers = MOD_CONTROL | MOD_ALT; config_.hotkeyVk = 'V';
            hotkeyConflict_ = !trayHotkey_.registerHotkey(hwnd_, config_.hotkeyModifiers, config_.hotkeyVk);
            changed = true;
        }
        ImGui::SameLine(0, dp(10));
        if (DolbyOutlineButton("测试弹窗", ImVec2(0, dp(34)), dpiScale_)) {
            osd_.showToast(L"空间环绕声已启用", L"音乐  |  135° 全景空间声场", true);
        }

        ImGui::Dummy(ImVec2(0, dp(14)));
        ImGui::Separator();
        ImGui::Dummy(ImVec2(0, dp(12)));

        if (DolbyOutlineButton("完全退出并还原所有音频路由", ImVec2(0, dp(36)), dpiScale_)) {
            requestExit();
            PostMessageW(hwnd_, WM_CLOSE, 0, 0);
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine(0, dp(12));
        if (DolbyOutlineButton("关闭", ImVec2(dp(96), dp(36)), dpiScale_, true)) {
            ImGui::CloseCurrentPopup();
        }
        ImGui::PopFont();
        ImGui::PopFont();
        if (changed) pushParamsAndSave(true);
        ImGui::EndPopup();
    }
    ImGui::PopStyleVar();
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

        ImGui::PushFont(fonts_.bold ? fonts_.bold : fonts_.regular, 20.5f);
        ImGui::Text("① 虚拟输入通道");
        ImGui::PopFont();
        if (uiSnap_.probingDevices) {
            ImGui::SameLine(0, dp(12));
            ImGui::PushFont(fonts_.regular, 17.5f);
            ImGui::TextColored(ImVec4(0.38f, 0.85f, 1.0f, 1.0f), "正在后台检测回环信号...");
            ImGui::PopFont();
        }
        ImGui::Dummy(ImVec2(0, dp(8)));

        ImGui::PushFont(fonts_.regular, 19.0f);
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

        ImGui::PushFont(fonts_.bold ? fonts_.bold : fonts_.regular, 20.5f);
        ImGui::Text("② 耳机 / 音箱输出设备");
        ImGui::PopFont();
        ImGui::Dummy(ImVec2(0, dp(8)));

        ImGui::PushFont(fonts_.regular, 19.0f);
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
        ImGui::PushFont(fonts_.regular, 18.0f);
        ImGui::SetCursorPosX(innerW - dp(86.0f));
        if (DolbyOutlineButton("完成", ImVec2(dp(108), dp(36)), dpiScale_, true)) {
            ImGui::CloseCurrentPopup();
        }
        ImGui::PopFont();
        ImGui::EndPopup();
    }
    ImGui::PopStyleVar();
}

// =============================================================================
// ROOT FRAME RENDER
// =============================================================================
void SpatialStageApp::renderUi(float width, float height) {
    const auto& tel = bridge_.telemetry();
    telDisp_.update(ImGui::GetIO().DeltaTime,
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

    renderTopHeader();
    ImGui::SetCursorPos(ImVec2(0, dp(56.0f)));
    renderOutputModeRibbon();
    ImGui::SetCursorPos(ImVec2(0, dp(112.0f)));
    renderSlimBanners();

    const float footerH = dp(56.0f);
    const float bodyTopY = ImGui::GetCursorPosY();
    const float bodyH = std::max(dp(260.0f), height - bodyTopY - footerH);
    const float sbW = dp(180.0f);
    const float mainW = std::max(dp(480.0f), width - sbW);

    renderLeftPresetSidebar(sbW, bodyH);
    ImGui::SameLine(0, 0);

    switch (activePage_) {
        case AppPage::Soundstage: renderPageSoundstage(mainW, bodyH); break;
        case AppPage::Equalizer:  renderPageEqualizer(mainW, bodyH);  break;
        case AppPage::AppsGlobal: renderPageAppsGlobal(mainW, bodyH); break;
        case AppPage::Advanced:   renderPageAdvanced(mainW, bodyH);   break;
    }

    ImGui::SetCursorPos(ImVec2(0, height - footerH));
    renderStatusFooter();
    renderSettingsPopup();
    renderDevicePickerModal();

    ImGui::End();
}

}  // namespace spatial
