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
            enqueueOsdFromWorker(L"全局空间环绕已开启", L"所有音乐/视频/游戏自动接入 · 语音与 DAW 直通保护", true);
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
                swprintf_s(sub, L"%ls  |  原生 7.1 环绕直通", presetW.c_str());
            } else if (config_.params.outputTarget != OutputTarget::Headphones) {
                swprintf_s(sub, L"%ls  |  家庭影院多声道", presetW.c_str());
            } else {
                swprintf_s(sub, L"%ls  |  %.0f° 3OA 空间声场", presetW.c_str(), config_.params.stretchMaxDeg);
            }
            osd_.showToast(L"空间环绕声已启用", sub, true);
        } else {
            osd_.showToast(L"空间环绕声已关闭", L"已切换为等响度原始立体声", false);
        }
    }
}

void SpatialStageApp::selectPreset(PresetId preset, bool showOsd) {
    config_.activePreset = preset;
    ConfigStore::applyPreset(preset, config_.params);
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
    trayHotkey_.showContextMenu(hwnd_, config_.params.spatialEnabled,
                                static_cast<int>(config_.activePreset));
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
// APL VIRTUOSO 360-DEG LIVE SPATIAL RADAR
// =============================================================================
void SpatialStageApp::drawSpatialRadar(float diameter) {
    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    ImGui::InvisibleButton("##spatial_radar", ImVec2(diameter, diameter));
    ImDrawList* dl = ImGui::GetWindowDrawList();

    const ImVec2 c(p0.x + diameter * 0.5f, p0.y + diameter * 0.5f);
    const float R = diameter * 0.365f;
    const bool enabled = config_.params.spatialEnabled;
    const bool isNative = (engine_.meters().activeNativeSurround.load(std::memory_order_relaxed) != 0);

    dl->AddCircleFilled(c, R + dp(12), enabled ? IM_COL32(38, 216, 246, 12) : IM_COL32(120, 134, 158, 8), 64);
    dl->AddCircleFilled(c, R + dp(2), IM_COL32(12, 16, 26, 220), 64);
    dl->AddCircle(c, R, IM_COL32(255, 255, 255, 34), 64, 1.2f);
    dl->AddCircle(c, R * 0.66f, IM_COL32(255, 255, 255, 18), 48, 1.0f);
    dl->AddCircle(c, R * 0.33f, IM_COL32(255, 255, 255, 14), 32, 1.0f);
    dl->AddLine(ImVec2(c.x - R, c.y), ImVec2(c.x + R, c.y), IM_COL32(255, 255, 255, 14), 1.0f);
    dl->AddLine(ImVec2(c.x, c.y - R), ImVec2(c.x, c.y + R), IM_COL32(255, 255, 255, 14), 1.0f);

    constexpr float kPi = 3.1415926535f;
    const bool isStereo20 = !isNative && (config_.params.engineMode == EngineMode::VirtualStereo20);
    const float displayDeg = isNative ? 135.0f : (isStereo20 ? 30.0f : config_.params.stretchMaxDeg);
    const float stretchRad = displayDeg * (kPi / 180.0f);
    const ImU32 arcCol = !enabled ? IM_COL32(120, 134, 158, 100) : (isNative ? kColGreen : kColCyan);
    dl->PathClear();
    dl->PathArcTo(c, R + dp(2), -kPi * 0.5f - stretchRad, -kPi * 0.5f + stretchRad, 48);
    dl->PathStroke((arcCol & 0x00FFFFFFu) | (55u << 24), 0, dp(6));
    dl->PathClear();
    dl->PathArcTo(c, R + dp(2), -kPi * 0.5f - stretchRad, -kPi * 0.5f + stretchRad, 48);
    dl->PathStroke(arcCol, 0, dp(2.4f));

    const bool isContinuous3OA = !isNative && (config_.params.engineMode == EngineMode::WideStage3OA);
    const float halfW = (kPi / kRadarSectors) * (isContinuous3OA ? 0.86f : 1.55f);
    for (int s = 0; s < kRadarSectors; ++s) {
        const float norm = telDisp_.radarEma[s];
        if (norm < 0.025f) continue;
        const float az = static_cast<float>(s) * (2.0f * kPi / kRadarSectors);
        const float angCenter = -kPi * 0.5f - az;
        const float rLen = R * (0.20f + 0.78f * norm);
        const ImU32 baseCol = !enabled ? IM_COL32(130, 142, 162, 0)
                                       : (isNative ? IM_COL32(52, 211, 153, 0) : IM_COL32(38, 216, 246, 0));
        const ImU32 glowCol = baseCol | (static_cast<ImU32>(45 + 115 * norm) << 24);
        dl->PathClear();
        dl->PathLineTo(c);
        dl->PathArcTo(c, rLen, angCenter - halfW, angCenter + halfW, 8);
        dl->PathFillConvex(glowCol);
    }

    const float spkDegs[7] = { 0.0f, 30.0f, -30.0f, 90.0f, -90.0f, 135.0f, -135.0f };
    for (float deg : spkDegs) {
        const float a = -kPi * 0.5f - deg * (kPi / 180.0f);
        const ImVec2 pt(c.x + std::cos(a) * R, c.y + std::sin(a) * R);
        const bool inArc = isStereo20 ? (std::abs(std::abs(deg) - 30.0f) < 1.0f)
                                      : (std::abs(deg) <= displayDeg + 1.0f);
        dl->AddCircleFilled(pt, inArc ? dp(3.0f) : dp(1.8f),
                            (inArc && enabled) ? kColCyanBright : IM_COL32(92, 106, 132, 150));
    }

    const float hr = dp(13.0f);
    dl->AddCircleFilled(c, hr, IM_COL32(22, 28, 42, 255), 28);
    dl->AddCircle(c, hr, enabled ? kColCyan : IM_COL32(120, 134, 158, 180), 28, dp(1.6f));
    dl->AddTriangleFilled(ImVec2(c.x, c.y - hr - dp(4.5f)), ImVec2(c.x - dp(3.8f), c.y - hr + dp(0.5f)),
                          ImVec2(c.x + dp(3.8f), c.y - hr + dp(0.5f)),
                          enabled ? kColCyanBright : kColTextMuted);
    dl->AddRectFilled(ImVec2(c.x - hr - dp(4.2f), c.y - dp(5.5f)),
                      ImVec2(c.x - hr - dp(0.5f), c.y + dp(5.5f)), IM_COL32(215, 228, 245, 220), dp(2.0f));
    dl->AddRectFilled(ImVec2(c.x + hr + dp(0.5f), c.y - dp(5.5f)),
                      ImVec2(c.x + hr + dp(4.2f), c.y + dp(5.5f)), IM_COL32(215, 228, 245, 220), dp(2.0f));

    ImGui::PushFont(fonts_.mono ? fonts_.mono : fonts_.regular, 11.5f);
    const ImVec2 sz0   = ImGui::CalcTextSize("0°");
    const ImVec2 sz180 = ImGui::CalcTextSize("180°");
    const ImVec2 szL   = ImGui::CalcTextSize("L");
    const ImVec2 szR   = ImGui::CalcTextSize("R");
    dl->AddText(ImVec2(c.x - sz0.x * 0.5f,   c.y - R - sz0.y - dp(8.0f)),   kColTextSecondary, "0°");
    dl->AddText(ImVec2(c.x - sz180.x * 0.5f, c.y + R + dp(7.0f)),           kColTextMuted,     "180°");
    dl->AddText(ImVec2(c.x - R - szL.x - dp(10.0f), c.y - szL.y * 0.5f),    kColTextSecondary, "L");
    dl->AddText(ImVec2(c.x + R + dp(10.0f),         c.y - szR.y * 0.5f),    kColTextSecondary, "R");
    ImGui::PopFont();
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
    dl->AddPolyline(pts, N, p.eqEnabled ? kColCyan : IM_COL32(120, 134, 158, 130), 0, dp(2.2f));
}

// =============================================================================
// TOP HEADER BAR
// =============================================================================
void SpatialStageApp::renderTopHeader() {
    const float h = dp(54.0f);
    ImGui::BeginChild("##top_hdr", ImVec2(0, h), ImGuiChildFlags_None,
                      ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);

    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 winP0 = ImGui::GetWindowPos();
    const float winW = ImGui::GetWindowWidth();
    dl->AddLine(ImVec2(winP0.x, winP0.y + h - 1.0f), ImVec2(winP0.x + winW, winP0.y + h - 1.0f), kColHairline, 1.0f);

    const float cy = winP0.y + h * 0.5f;
    DrawVectorIcon(dl, VectorIcon::Logo, ImVec2(winP0.x + dp(26), cy), dp(10.5f), kColCyan, dpiScale_);
    ImGui::PushFont(fonts_.bold ? fonts_.bold : fonts_.regular, 16.0f);
    const ImVec2 brandTs = ImGui::CalcTextSize("SpatialStage");
    dl->AddText(ImVec2(winP0.x + dp(44), cy - brandTs.y * 0.5f), kColTextPrimary, "SpatialStage");
    ImGui::PopFont();

    const char* tabLabels[4] = { "空间声场", "均衡器", "应用与全局", "高级调音" };
    ImGui::PushFont(fonts_.bold ? fonts_.bold : fonts_.regular, 14.5f);
    float totalTabsW = 0.0f;
    for (int i = 0; i < 4; ++i) totalTabsW += ImGui::CalcTextSize(tabLabels[i]).x + dp(18.0f);
    totalTabsW += dp(16.0f) * 3.0f;

    const float minTabStart = dp(178.0f);
    const float rightReserve = dp(286.0f);
    const float centeredX = std::clamp((winW - totalTabsW) * 0.5f, minTabStart, std::max(minTabStart, winW - rightReserve - totalTabsW));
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
        if (i < 3) ImGui::SameLine(0, dp(16.0f));
    }
    ImGui::PopFont();

    const float rightStart = std::max(centeredX + totalTabsW + dp(12.0f), winW - dp(274.0f));
    ImGui::SetCursorPos(ImVec2(rightStart, (h - dp(28.0f)) * 0.5f));

    const bool isHp = (config_.params.outputTarget == OutputTarget::Headphones);
    const bool canHt = uiSnap_.preflight.physicalIsMultichannel;
    if (DolbyOutlineButton("耳机##hdr_hp", ImVec2(dp(50), dp(28)), dpiScale_, isHp)) {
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
    ImGui::SameLine(0, dp(4));
    if (!canHt) ImGui::BeginDisabled();
    if (DolbyOutlineButton("影院##hdr_ht", ImVec2(dp(50), dp(28)), dpiScale_, !isHp)) {
        config_.params.outputTarget = OutputTarget::HomeTheater71;
        pushParamsAndSave(true);
        postControlTask([this]() {
            wOutputTarget_ = OutputTarget::HomeTheater71;
            if (!wActiveVirtualId_.empty() && !wActivePhysicalId_.empty()) {
                bridge_.start(wActiveVirtualId_, wActivePhysicalId_, wOutputTarget_);
            }
        });
    }
    if (!canHt) {
        ImGui::EndDisabled();
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
            ImGui::SetTooltip("当前物理输出为 2.0 耳机 DAC。\n切换至 5.1 / 7.1 物理音箱或 HDMI 功放后自动解锁家庭影院。");
        }
    }

    ImGui::SameLine(0, dp(14));
    ImGui::SetCursorPosY((h - dp(23.0f)) * 0.5f);
    bool spOn = config_.params.spatialEnabled;
    if (DolbyToggle("##master_sp", &spOn, "环绕开", "已关闭", dpiScale_)) {
        toggleSpatialEnabled(true);
    }
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("全局开关快捷键：%s",
                          TrayAndHotkey::formatHotkeyLabel(config_.hotkeyModifiers, config_.hotkeyVk).c_str());
    }

    ImGui::SetCursorPos(ImVec2(winW - dp(42), (h - dp(28.0f)) * 0.5f));
    const ImVec2 gp0 = ImGui::GetCursorScreenPos();
    if (ImGui::InvisibleButton("##gear_btn", ImVec2(dp(28), dp(28)))) {
        openSettingsModal_ = true;
    }
    const bool gearHov = ImGui::IsItemHovered();
    if (gearHov) dl->AddCircleFilled(ImVec2(gp0.x + dp(14), gp0.y + dp(14)), dp(14), IM_COL32(255, 255, 255, 22), 20);
    DrawVectorIcon(dl, VectorIcon::Gear, ImVec2(gp0.x + dp(14), gp0.y + dp(14)), dp(7.5f),
                   gearHov ? kColCyanBright : kColTextSecondary, dpiScale_);
    if (gearHov) ImGui::SetTooltip("设置与快捷键");

    ImGui::EndChild();
}

// =============================================================================
// CONDITIONAL SLIM BANNERS
// =============================================================================
void SpatialStageApp::renderOnboardingCard() {
    const float h = dp(112.0f);
    ImGui::SetCursorPosX(dp(18));
    ImGui::BeginChild("##onboard", ImVec2(ImGui::GetContentRegionAvail().x - dp(18), h),
                      ImGuiChildFlags_None, ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 p0 = ImGui::GetWindowPos();
    const ImVec2 sz = ImGui::GetWindowSize();
    dl->AddRectFilled(p0, ImVec2(p0.x + sz.x, p0.y + sz.y), IM_COL32(24, 34, 56, 220), dp(10));
    dl->AddRect(p0, ImVec2(p0.x + sz.x, p0.y + sz.y), IM_COL32(38, 216, 246, 120), dp(10));

    ImGui::SetCursorPos(ImVec2(dp(16), dp(12)));
    ImGui::PushFont(fonts_.bold ? fonts_.bold : fonts_.regular, 14.5f);
    ImGui::TextColored(ImVec4(0.38f, 0.85f, 1.0f, 1.0f), "首次配置引导：未检测到可用虚拟音频通道");
    ImGui::PopFont();
    ImGui::SetCursorPosX(dp(16));
    ImGui::TextColored(ImVec4(0.72f, 0.78f, 0.88f, 1.0f), "Windows 需要一个免费虚拟声卡（如 VB-Cable）把声音无损送入空间引擎，一次安装永久免维护：");
    ImGui::SetCursorPos(ImVec2(dp(16), dp(66)));
    if (DolbyOutlineButton("1. 保存默认设备快照", ImVec2(0, dp(28)), dpiScale_)) {
        postControlTask([this]() {
            wPreInstallSnap_ = AudioDeviceManager::captureDefaultSnapshot();
            wStatusToastMsg_ = wPreInstallSnap_.valid ? "已记录默认播放与麦克风设备。" : "快照失败。";
            publishSnapshotFromWorker();
        });
    }
    ImGui::SameLine(0, dp(8));
    if (DolbyOutlineButton("2. 下载免费 VB-Cable", ImVec2(0, dp(28)), dpiScale_, true)) {
        ShellExecuteW(nullptr, L"open", L"https://vb-audio.com/Cable/", nullptr, nullptr, SW_SHOWNORMAL);
    }
    ImGui::SameLine(0, dp(8));
    if (DolbyOutlineButton(uiSnap_.preInstallSnapValid ? "3. 还原默认并刷新" : "3. 安装后刷新检测", ImVec2(0, dp(28)), dpiScale_)) {
        postControlTask([this]() {
            if (wPreInstallSnap_.valid) AudioDeviceManager::restoreDefaultSnapshot(wPreInstallSnap_);
            workerRefreshEndpoints(true, false);
        });
    }
    ImGui::SameLine(0, dp(8));
    if (DolbyOutlineButton("声音面板 (7.1)", ImVec2(0, dp(28)), dpiScale_)) {
        ShellExecuteW(nullptr, L"open", L"mmsys.cpl", nullptr, nullptr, SW_SHOWNORMAL);
    }
    ImGui::EndChild();
}

void SpatialStageApp::renderSlimBanners() {
    auto drawBanner = [&](const char* id, ImU32 bgCol, ImU32 bdCol, ImVec4 txtCol,
                          const std::string& msg, const char* actLabel, auto onAct, bool* dismissFlag) {
        const float bh = dp(38.0f);
        ImGui::SetCursorPosX(dp(16));
        ImGui::BeginChild(id, ImVec2(ImGui::GetContentRegionAvail().x - dp(16), bh),
                          ImGuiChildFlags_None, ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
        ImDrawList* dl = ImGui::GetWindowDrawList();
        const ImVec2 p0 = ImGui::GetWindowPos();
        const ImVec2 sz = ImGui::GetWindowSize();
        dl->AddRectFilled(p0, ImVec2(p0.x + sz.x, p0.y + sz.y), bgCol, dp(8));
        dl->AddRect(p0, ImVec2(p0.x + sz.x, p0.y + sz.y), bdCol, dp(8));

        const float textY = (bh - ImGui::GetTextLineHeight()) * 0.5f;
        ImGui::SetCursorPos(ImVec2(dp(14), textY));
        ImGui::TextColored(txtCol, "%s", msg.c_str());

        if (actLabel && *actLabel) {
            ImGui::SameLine(0, dp(14));
            ImGui::SetCursorPosY((bh - dp(24.0f)) * 0.5f);
            if (DolbyOutlineButton(actLabel, ImVec2(0, dp(24)), dpiScale_)) {
                onAct();
            }
        }
        if (dismissFlag) {
            ImGui::SetCursorPos(ImVec2(sz.x - dp(30), (bh - dp(22)) * 0.5f));
            const ImVec2 xp = ImGui::GetCursorScreenPos();
            if (ImGui::InvisibleButton("##cls", ImVec2(dp(22), dp(22)))) *dismissFlag = true;
            DrawVectorIcon(dl, VectorIcon::CloseX, ImVec2(xp.x + dp(11), xp.y + dp(11)), dp(5.5f),
                           ImGui::IsItemHovered() ? kColTextPrimary : kColTextSecondary, dpiScale_);
        }
        ImGui::EndChild();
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
                   "所选虚拟通道无回环信号（例如 VB-Matrix 未开启），请切换为有效虚拟通道（如 Voicemeeter Input / CABLE Input）。",
                   "立即切换设备", [this]() { openDeviceModal_ = true; }, nullptr);
    }
    if (uiSnap_.preferredPhysicalUnplugged) {
        drawBanner("##unplug_ban", IM_COL32(72, 48, 18, 210), IM_COL32(251, 191, 36, 160),
                   ImVec4(1.0f, 0.88f, 0.55f, 1.0f),
                   "锁定耳机（" + uiSnap_.preflight.preferredPhysicalName + "）已断开，输出已暂停；重新插入将自动恢复。",
                   "改选其他输出", [this]() { openDeviceModal_ = true; }, nullptr);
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
                   "输出设备开启了 Windows 音频增强/空间音效，建议关闭以防双重 HRTF 变闷。",
                   "打开声音面板", []() { ShellExecuteW(nullptr, L"open", L"mmsys.cpl", nullptr, nullptr, SW_SHOWNORMAL); },
                   &dismissSysFxWarn_);
    }
    if (hotkeyConflict_) {
        drawBanner("##hk_ban", IM_COL32(64, 40, 22, 200), IM_COL32(251, 146, 60, 140),
                   ImVec4(1.0f, 0.85f, 0.60f, 1.0f),
                   "快捷键 " + TrayAndHotkey::formatHotkeyLabel(config_.hotkeyModifiers, config_.hotkeyVk) + " 已被占用（如 QuickDolby）。",
                   "改为 Win+Alt+S", [this]() {
                       config_.hotkeyModifiers = MOD_WIN | MOD_ALT;
                       config_.hotkeyVk = 'S';
                       hotkeyConflict_ = !trayHotkey_.registerHotkey(hwnd_, config_.hotkeyModifiers, config_.hotkeyVk);
                       pushParamsAndSave(true);
                   }, nullptr);
    }
}

// =============================================================================
// LEFT PRESET SIDEBAR
// =============================================================================
void SpatialStageApp::renderLeftPresetSidebar(float width, float height) {
    ImGui::BeginChild("##left_sb", ImVec2(width, height), ImGuiChildFlags_None,
                      ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 p0 = ImGui::GetWindowPos();
    dl->AddLine(ImVec2(p0.x + width - 1.0f, p0.y + dp(12)), ImVec2(p0.x + width - 1.0f, p0.y + height - dp(12)),
                kColHairline, 1.0f);

    ImGui::SetCursorPos(ImVec2(dp(10), dp(18)));
    ImGui::PushFont(fonts_.regular, 11.5f);
    ImGui::TextColored(ImVec4(0.48f, 0.54f, 0.65f, 1.0f), "  声场预设");
    ImGui::PopFont();
    ImGui::Dummy(ImVec2(0, dp(4)));

    struct SbPreset { PresetId id; VectorIcon icon; const char* label; };
    const SbPreset items[6] = {
        { PresetId::MusicWideStage,   VectorIcon::WideStage,   "音乐 · 宽银幕" },
        { PresetId::MusicConcertHall, VectorIcon::MusicNote,   "音乐厅" },
        { PresetId::MusicFull360,     VectorIcon::Orbit360,    "全景 360°" },
        { PresetId::MovieLowLatency,  VectorIcon::FilmClapper, "电影 / 视频" },
        { PresetId::Game71Precision,  VectorIcon::Gamepad,     "游戏 7.1" },
        { PresetId::Custom,           VectorIcon::Sliders,     "自定义" }
    };

    const float rowW = width - dp(20);
    const float rowH = dp(40);
    for (const auto& it : items) {
        ImGui::SetCursorPosX(dp(10));
        if (DolbySidebarItem(it.label, it.icon, it.label, config_.activePreset == it.id, rowW, rowH, dpiScale_)) {
            selectPreset(it.id, false);
        }
    }

    const float bottomY = std::max(ImGui::GetCursorPosY() + dp(16), height - dp(56));
    dl->AddLine(ImVec2(p0.x + dp(16), p0.y + bottomY - dp(8)),
                ImVec2(p0.x + width - dp(16), p0.y + bottomY - dp(8)), kColHairline, 1.0f);
    ImGui::SetCursorPos(ImVec2(dp(10), bottomY));
    if (DolbySidebarItem("##more_set", VectorIcon::MoreDots, "更多设置", false, rowW, dp(38), dpiScale_)) {
        openSettingsModal_ = true;
    }

    ImGui::EndChild();
}

// =============================================================================
// VIEW 1: 空间声场
// =============================================================================
void SpatialStageApp::renderPageSoundstage(float width, float height) {
    ImGui::BeginChild("##page_stage", ImVec2(width, height), ImGuiChildFlags_None);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const bool isNative = (engine_.meters().activeNativeSurround.load(std::memory_order_relaxed) != 0);
    const bool isHt = (config_.params.outputTarget != OutputTarget::Headphones);

    const float padX = dp(28.0f);
    const float contentW = width - padX * 2.0f;
    const bool compact = (height < dp(560.0f));
    const float topY = compact ? dp(12.0f) : dp(18.0f);

    ImGui::SetCursorPos(ImVec2(padX, topY));
    ImGui::PushFont(fonts_.bold ? fonts_.bold : fonts_.regular, 22.0f);
    ImGui::Text("%s", ConfigStore::presetDisplayName(config_.activePreset));
    ImGui::PopFont();

    ImGui::SameLine(0, dp(14));
    const ImVec2 pillPos = ImVec2(ImGui::GetCursorScreenPos().x, ImGui::GetCursorScreenPos().y + dp(4));
    const char* modeTag = isNative ? "原生 7.1 直通"
                        : (isHt ? "家庭影院多声道"
                        : (config_.params.engineMode == EngineMode::WideStage71OBR ? "7.1 虚拟音箱 → OBR"
                        : (config_.params.engineMode == EngineMode::EaryRef        ? "Eary 7.1 → OBR"
                        : (config_.params.engineMode == EngineMode::VirtualStereo20 ? "2.0 虚拟监听"
                                                                                    : "3OA 立体声上混"))));
    DrawStatusPill(dl, pillPos, modeTag, isNative ? kColGreen : kColCyan, dpiScale_);

    ImGui::SetCursorPos(ImVec2(padX + contentW - dp(196), topY + dp(2)));
    bool gm = uiSnap_.globalModeRunning;
    if (DolbyToggle("##hero_global", &gm, "全局接管：已开启", "一键全局接管", dpiScale_)) {
        requestGlobalSpatialMode(gm, true);
    }
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("开启后，浏览器/播放器/游戏将全部自动进入空间环绕声（微信/Discord/REAPER 自动直通保护）；\n关闭或退出软件时自动还原系统默认设备。");
    }

    const float bodyY = compact ? dp(54.0f) : dp(64.0f);
    const float leftW = std::clamp(contentW * 0.44f, dp(270), dp(350));
    const float rightX = padX + leftW + dp(28);
    const float rightW = std::max(dp(260), contentW - leftW - dp(28));

    const float radarDiam = std::clamp(std::min(leftW - dp(12), height - bodyY - dp(72)), dp(185), dp(264));
    ImGui::SetCursorPos(ImVec2(padX + (leftW - radarDiam) * 0.5f, bodyY + dp(4)));
    drawSpatialRadar(radarDiam);

    const float pillW = std::min(leftW, dp(312));
    const float pillH = dp(32);
    const float pillX = padX + (leftW - pillW) * 0.5f;
    const float pillY = bodyY + radarDiam + dp(14);
    ImGui::SetCursorPos(ImVec2(pillX, pillY));
    const ImVec2 tp0 = ImGui::GetCursorScreenPos();
    dl->AddRectFilled(tp0, ImVec2(tp0.x + pillW, tp0.y + pillH), kColGlassBg, dp(8));
    dl->AddRect(tp0, ImVec2(tp0.x + pillW, tp0.y + pillH), kColHairline, dp(8));

    ImGui::PushFont(fonts_.mono ? fonts_.mono : fonts_.regular, 12.0f);
    char telBuf[96];
    std::snprintf(telBuf, sizeof(telBuf), "延迟 %4.1f ms  ·  DSP %4.1f%%  ·  %3.0f dB",
                  telDisp_.dispLatMs, telDisp_.dispCpuPct, telDisp_.dispOutDb);
    const ImVec2 tts = ImGui::CalcTextSize(telBuf);
    dl->AddText(ImVec2(tp0.x + (pillW - tts.x) * 0.5f, tp0.y + (pillH - tts.y) * 0.5f), kColTextSecondary, telBuf);
    ImGui::PopFont();

    ImGui::SetCursorPos(ImVec2(pillX, pillY));
    ImGui::InvisibleButton("##tel_hover", ImVec2(pillW, pillH));
    if (ImGui::IsItemHovered()) {
        const auto& t = bridge_.telemetry();
        ImGui::SetTooltip("详细实时状态（2.5 Hz 平滑刷新）：\n"
                          "  端到端延迟：%.1f ms\n"
                          "  DSP 单核负载：%.1f%%\n"
                          "  时钟同步偏移：%+.0f ppm（欠载 %llu / 过载 %llu）\n"
                          "  采集周期 %d 帧 · 输出周期 %d 帧",
                          telDisp_.dispLatMs, telDisp_.dispCpuPct, telDisp_.dispPpm,
                          static_cast<unsigned long long>(t.drift.underruns.load()),
                          static_cast<unsigned long long>(t.drift.overruns.load()),
                          t.capturePeriodFrames.load(), t.renderPeriodFrames.load());
    }

    bool changed = false;
    const bool upmixDisabled = isNative || (config_.params.engineMode == EngineMode::VirtualStereo20);
    const float segH = compact ? dp(26.0f) : dp(29.0f);
    const float gapSm = compact ? dp(3.0f) : dp(6.0f);
    const float gapMd = compact ? dp(5.0f) : dp(8.0f);

    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(dp(10), compact ? dp(4) : dp(6)));
    ImGui::SetCursorPos(ImVec2(rightX, bodyY + dp(4)));
    ImGui::BeginGroup();

    if (upmixDisabled) ImGui::BeginDisabled();
    ImGui::Text("声场展开宽度");
    ImGui::SameLine();
    ImGui::PushFont(fonts_.mono ? fonts_.mono : fonts_.regular, 14.0f);
    char degBuf[28];
    if (config_.params.engineMode == EngineMode::VirtualStereo20 && !isNative)
        std::snprintf(degBuf, sizeof(degBuf), "2.0 固定 ±30°");
    else if (isNative)
        std::snprintf(degBuf, sizeof(degBuf), "原生 7.1");
    else
        std::snprintf(degBuf, sizeof(degBuf), "%.0f°", config_.params.stretchMaxDeg);
    ImGui::SetCursorPosX(rightX + rightW - ImGui::CalcTextSize(degBuf).x);
    ImGui::TextColored(ImVec4(0.15f, 0.85f, 0.96f, 1.0f), "%s", degBuf);
    ImGui::PopFont();
    ImGui::SetCursorPosX(rightX);
    if (DolbyHSlider("##stretch", rightW, &config_.params.stretchMaxDeg, 30.0f, 135.0f, 135.0f, dpiScale_)) {
        config_.activePreset = PresetId::Custom;
        changed = true;
    }
    if (upmixDisabled && config_.params.engineMode == EngineMode::VirtualStereo20 && !isNative &&
        ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
        ImGui::SetTooltip("「2.0 监听」不做环绕上混，只模拟正前方 ±30° 立体声监听音箱，故宽度固定。");
    }
    ImGui::PushFont(fonts_.regular, 11.5f);
    ImGui::SetCursorPosX(rightX);
    ImGui::TextDisabled("30° 监听");
    ImGui::SameLine();
    ImGui::SetCursorPosX(rightX + rightW * 0.28f);
    ImGui::TextDisabled("45° 音乐厅");
    ImGui::SameLine();
    ImGui::SetCursorPosX(rightX + rightW - dp(80));
    ImGui::TextDisabled("135° 推荐甜点");
    ImGui::PopFont();

    ImGui::Dummy(ImVec2(0, gapMd));

    const bool ambDisabled = upmixDisabled || (config_.params.engineMode == EngineMode::EaryRef);
    if (!upmixDisabled && ambDisabled) ImGui::BeginDisabled();
    ImGui::SetCursorPosX(rightX);
    ImGui::Text("空间氛围感");
    ImGui::SameLine();
    ImGui::PushFont(fonts_.mono ? fonts_.mono : fonts_.regular, 14.0f);
    char ambBuf[24];
    if (config_.params.engineMode == EngineMode::EaryRef) std::snprintf(ambBuf, sizeof(ambBuf), "Eary 无此项");
    else if (config_.params.engineMode == EngineMode::VirtualStereo20 && !isNative) std::snprintf(ambBuf, sizeof(ambBuf), "2.0 无此项");
    else std::snprintf(ambBuf, sizeof(ambBuf), "%.0f%%", config_.params.ambienceAmount * 100.0f);
    ImGui::SetCursorPosX(rightX + rightW - ImGui::CalcTextSize(ambBuf).x);
    ImGui::TextColored(ImVec4(0.15f, 0.85f, 0.96f, 1.0f), "%s", ambBuf);
    ImGui::PopFont();
    ImGui::SetCursorPosX(rightX);
    if (DolbyHSlider("##amb", rightW, &config_.params.ambienceAmount, 0.0f, 1.5f, 1.0f, dpiScale_)) {
        config_.activePreset = PresetId::Custom;
        changed = true;
    }
    if (!upmixDisabled && ambDisabled) {
        ImGui::EndDisabled();
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
            ImGui::SetTooltip("Eary 7.1 原版算法不包含空间氛围感滑块；\n可前往「高级调音」调节原版 Leak Center / Crosstalk / Rear Bias / LFE。");
        }
    }
    if (upmixDisabled) ImGui::EndDisabled();

    ImGui::Dummy(ImVec2(0, gapSm));

    // 4-Way Render Architecture Selector right on main page for instant 1-click A/B comparison!
    if (isNative) ImGui::BeginDisabled();
    ImGui::SetCursorPosX(rightX);
    ImGui::Text("上混与渲染架构（实时对比）");
    ImGui::SetCursorPosX(rightX);
    static constexpr EngineMode kUiEngMap[4] = {
        EngineMode::WideStage3OA, EngineMode::WideStage71OBR, EngineMode::EaryRef, EngineMode::VirtualStereo20
    };
    const char* engLbls[4] = { "WideStage 3OA", "7.1 → OBR", "Eary 7.1", "2.0 监听" };
    int uiEngIdx = 0;
    for (int ei = 0; ei < 4; ++ei) if (config_.params.engineMode == kUiEngMap[ei]) uiEngIdx = ei;
    if (DolbySegmented("##hero_eng_seg", engLbls, 4, &uiEngIdx, rightW, segH, dpiScale_)) {
        config_.params.engineMode = kUiEngMap[uiEngIdx];
        changed = true;
    }
    if (isNative) ImGui::EndDisabled();

    ImGui::Dummy(ImVec2(0, gapSm));

    if (isHt) ImGui::BeginDisabled();
    ImGui::SetCursorPosX(rightX);
    ImGui::Text("虚拟听音室");
    ImGui::SetCursorPosX(rightX);
    const char* roomLbls[3] = { "音乐室 (推荐)", "无反射监听", "混响大厅" };
    int roomIdx = static_cast<int>(config_.params.roomProfile);
    if (DolbySegmented("##room_seg", roomLbls, 3, &roomIdx, rightW, segH, dpiScale_)) {
        config_.params.roomProfile = static_cast<RoomProfile>(roomIdx);
        config_.activePreset = PresetId::Custom;
        changed = true;
    }
    if (isHt) ImGui::EndDisabled();

    ImGui::Dummy(ImVec2(0, gapSm));

    const bool latDisabled = isNative || (config_.params.engineMode == EngineMode::VirtualStereo20) ||
                             (config_.params.engineMode == EngineMode::EaryRef);
    if (latDisabled) ImGui::BeginDisabled();
    ImGui::SetCursorPosX(rightX);
    ImGui::Text("延迟与解析模式");
    ImGui::SetCursorPosX(rightX);
    const char* latLbls[3] = { "低延迟 9.3ms", "音乐平衡", "高解析 2048" };
    int latIdx = static_cast<int>(config_.params.latencyMode);
    if (DolbySegmented("##lat_seg", latLbls, 3, &latIdx, rightW, segH, dpiScale_)) {
        config_.params.latencyMode = static_cast<LatencyMode>(latIdx);
        config_.activePreset = PresetId::Custom;
        changed = true;
    }
    if (latDisabled) ImGui::EndDisabled();

    ImGui::Dummy(ImVec2(0, gapMd));

    const ImVec2 divP = ImGui::GetCursorScreenPos();
    dl->AddLine(ImVec2(divP.x, divP.y), ImVec2(divP.x + rightW, divP.y), kColHairline, 1.0f);
    ImGui::Dummy(ImVec2(0, gapMd));

    const float halfW = rightW * 0.5f;
    ImGui::SetCursorPosX(rightX);
    ImGui::Text("音量均衡器");
    ImGui::SameLine();
    ImGui::SetCursorPosX(rightX + halfW);
    ImGui::Text("均衡器 (EQ)");

    ImGui::SetCursorPosX(rightX);
    bool lvOn = (config_.params.levelerStrength != LevelerStrength::Off);
    if (DolbyToggle("##quick_lv", &lvOn, "开", "关", dpiScale_)) {
        config_.params.levelerStrength = lvOn ? LevelerStrength::Light : LevelerStrength::Off;
        changed = true;
    }
    if (lvOn) {
        ImGui::SameLine(0, dp(10));
        const char* lvS[3] = { "轻", "中", "强" };
        int lvI = std::clamp(static_cast<int>(config_.params.levelerStrength) - 1, 0, 2);
        if (DolbySegmented("##lv_mini", lvS, 3, &lvI, dp(96), dp(24), dpiScale_)) {
            config_.params.levelerStrength = static_cast<LevelerStrength>(lvI + 1);
            changed = true;
        }
    }

    ImGui::SameLine();
    ImGui::SetCursorPosX(rightX + halfW);
    if (DolbyToggle("##quick_eq", &config_.params.eqEnabled, "开", "关", dpiScale_)) {
        changed = true;
    }
    ImGui::SameLine(0, dp(12));
    if (DolbyOutlineButton("调整 10 段 EQ##go_eq", ImVec2(0, dp(24)), dpiScale_)) {
        activePage_ = AppPage::Equalizer;
    }

    ImGui::EndGroup();
    ImGui::PopStyleVar();

    if (changed) pushParamsAndSave(false);
    ImGui::EndChild();
}

// =============================================================================
// VIEW 2: 均衡器
// =============================================================================
void SpatialStageApp::renderPageEqualizer(float width, float height) {
    ImGui::BeginChild("##page_eq", ImVec2(width, height), ImGuiChildFlags_None);
    bool changed = false;

    const float padX = dp(28.0f);
    const float contentW = width - padX * 2.0f;

    ImGui::SetCursorPos(ImVec2(padX, dp(20)));
    ImGui::PushFont(fonts_.bold ? fonts_.bold : fonts_.regular, 22.0f);
    ImGui::Text("均衡器");
    ImGui::PopFont();
    ImGui::SameLine(0, dp(18));
    ImGui::SetCursorPosY(dp(23));
    if (DolbyToggle("##eq_page_on", &config_.params.eqEnabled, "已开启", "已关闭", dpiScale_)) {
        changed = true;
    }

    if (config_.params.eqEnabled) {
        ImGui::SameLine(0, dp(16));
        const float pre = engine_.meters().eqAutoPreampDb.load(std::memory_order_relaxed);
        char pBuf[32]; std::snprintf(pBuf, sizeof(pBuf), "Auto-Preamp %+.1f dB", pre);
        DrawStatusPill(ImGui::GetWindowDrawList(),
                       ImVec2(ImGui::GetCursorScreenPos().x, ImGui::GetCursorScreenPos().y + dp(1)),
                       pBuf, kColCyan, dpiScale_);
    } else {
        ImGui::SameLine(0, dp(14));
        ImGui::SetCursorPosY(dp(26));
        ImGui::TextDisabled("HD 490 Pro 默认关闭以保留原味频响");
    }

    const float rightBtnsW = config_.params.useCustomPeq ? dp(290) : dp(215);
    ImGui::SetCursorPos(ImVec2(padX + contentW - rightBtnsW, dp(20)));
    if (DolbyOutlineButton("导入 AutoEq .txt", ImVec2(0, dp(28)), dpiScale_)) {
        openPeqFileDialog();
    }
    ImGui::SameLine(0, dp(8));
    if (config_.params.useCustomPeq) {
        if (DolbyOutlineButton("切回 10 段", ImVec2(0, dp(28)), dpiScale_)) {
            config_.params.useCustomPeq = false;
            changed = true;
        }
        ImGui::SameLine(0, dp(8));
    }
    if (DolbyOutlineButton("默认##eq_reset", ImVec2(dp(64), dp(28)), dpiScale_)) {
        for (float& g : config_.params.graphicGainsDb) g = 0.0f;
        config_.params.bassShelfDb = 0.0f;
        config_.params.trebleShelfDb = 0.0f;
        config_.params.eqStrength = 1.0f;
        changed = true;
    }

    ImGui::SetCursorPos(ImVec2(padX, dp(64)));
    drawCombinedEqPlot(contentW, dp(84));

    const float sliderTopY = dp(164);
    const float sliderH = std::clamp(height - dp(296), dp(145), dp(230));
    if (!config_.params.useCustomPeq) {
        const float axisW = dp(42);
        const float colAreaW = contentW - axisW;
        const float colW = colAreaW / 10.0f;
        const ImVec2 baseScr = ImVec2(ImGui::GetWindowPos().x + padX, ImGui::GetWindowPos().y + sliderTopY);
        ImDrawList* dl = ImGui::GetWindowDrawList();

        const float padY = dp(12);
        const float trTop = baseScr.y + padY;
        const float trBot = baseScr.y + sliderH - padY;
        const float trH = trBot - trTop;
        const char* dbTicks[5] = { "12 dB", "6 dB", "0 dB", "-6 dB", "-12 dB" };
        ImGui::PushFont(fonts_.mono ? fonts_.mono : fonts_.regular, 11.0f);
        for (int t = 0; t < 5; ++t) {
            const float y = trTop + (static_cast<float>(t) / 4.0f) * trH;
            const ImVec2 ts = ImGui::CalcTextSize(dbTicks[t]);
            dl->AddText(ImVec2(baseScr.x + axisW - ts.x - dp(8), y - ts.y * 0.5f), kColTextMuted, dbTicks[t]);
            if (t == 2) {
                dl->AddLine(ImVec2(baseScr.x + axisW, y), ImVec2(baseScr.x + contentW, y),
                            IM_COL32(255, 255, 255, 22), 1.0f);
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
            if (ImGui::IsItemHovered() || ImGui::IsItemActive()) {
                ImGui::SetTooltip("%s: %+.1f dB (双击复位 0 dB)", freqLbls[b], config_.params.graphicGainsDb[b]);
            }
            ImGui::PushFont(fonts_.mono ? fonts_.mono : fonts_.regular, 11.0f);
            const ImVec2 flTs = ImGui::CalcTextSize(freqLbls[b]);
            dl->AddText(ImVec2(baseScr.x + axisW + b * colW + (colW - flTs.x) * 0.5f, baseScr.y + sliderH + dp(2)),
                        kColTextSecondary, freqLbls[b]);
            ImGui::PopFont();
            ImGui::PopID();
        }
    } else {
        ImGui::SetCursorPos(ImVec2(padX, sliderTopY + dp(16)));
        ImGui::Text("已载入自定义参数均衡器（PEQ）配置：%s",
                    AudioDeviceManager::wideToUtf8(std::filesystem::path(config_.customPeqPath).filename().wstring()).c_str());
        ImGui::SetCursorPosX(padX);
        ImGui::TextDisabled("有效滤波器段数：%d 段（支持下方低音/高音微调与强度缩放）", config_.params.customPeqCount);
    }

    const float toneY = sliderTopY + sliderH + dp(34);
    const float gap = dp(22);
    const float thirdW = (contentW - gap * 2.0f) / 3.0f;

    auto drawToneSlider = [&](int idx, const char* lbl, float* val, float vmin, float vmax, float vdef, const char* fmt) {
        const float x = padX + idx * (thirdW + gap);
        ImGui::SetCursorPos(ImVec2(x, toneY));
        ImGui::Text("%s", lbl);
        ImGui::SameLine();
        char vb[24]; std::snprintf(vb, sizeof(vb), fmt, (vmax <= 1.01f ? (*val * 100.0f) : *val));
        ImGui::PushFont(fonts_.mono ? fonts_.mono : fonts_.regular, 12.5f);
        ImGui::SetCursorPosX(x + thirdW - ImGui::CalcTextSize(vb).x);
        ImGui::TextColored(ImVec4(0.15f, 0.85f, 0.96f, 1.0f), "%s", vb);
        ImGui::PopFont();
        ImGui::SetCursorPos(ImVec2(x, toneY + dp(20)));
        if (DolbyHSlider(lbl, thirdW, val, vmin, vmax, vdef, dpiScale_)) {
            if (!config_.params.eqEnabled) config_.params.eqEnabled = true;
            changed = true;
        }
    };
    drawToneSlider(0, "低音倾斜", &config_.params.bassShelfDb, -6.0f, 6.0f, 0.0f, "%+.1f dB");
    drawToneSlider(1, "高音倾斜", &config_.params.trebleShelfDb, -6.0f, 6.0f, 0.0f, "%+.1f dB");
    drawToneSlider(2, "EQ 强度",  &config_.params.eqStrength, 0.0f, 1.0f, 1.0f, "%.0f%%");

    if (changed) pushParamsAndSave(false);
    ImGui::EndChild();
}

// =============================================================================
// VIEW 3: 应用与全局 (100% Non-Blocking Async Actions)
// =============================================================================
void SpatialStageApp::renderPageAppsGlobal(float width, float height) {
    ImGui::BeginChild("##page_apps", ImVec2(width, height), ImGuiChildFlags_None);
    ImDrawList* dl = ImGui::GetWindowDrawList();

    const float padX = dp(28.0f);
    const float contentW = width - padX * 2.0f;
    const bool globalOn = uiSnap_.globalModeRunning;

    const float heroH = dp(104.0f);
    ImGui::SetCursorPos(ImVec2(padX, dp(18)));
    const ImVec2 hp0 = ImGui::GetCursorScreenPos();
    dl->AddRectFilled(hp0, ImVec2(hp0.x + contentW, hp0.y + heroH),
                      globalOn ? IM_COL32(16, 42, 58, 210) : kColGlassBgStrong, dp(12));
    dl->AddRect(hp0, ImVec2(hp0.x + contentW, hp0.y + heroH),
                globalOn ? IM_COL32(38, 216, 246, 165) : kColHairlineMid, dp(12), 0, 1.2f);

    DrawVectorIcon(dl, VectorIcon::GlobalGlobe, ImVec2(hp0.x + dp(34), hp0.y + heroH * 0.5f), dp(14),
                   globalOn ? kColCyanBright : kColTextSecondary, dpiScale_);

    ImGui::SetCursorPos(ImVec2(padX + dp(62), dp(30)));
    ImGui::PushFont(fonts_.bold ? fonts_.bold : fonts_.regular, 17.5f);
    ImGui::Text("一键全局应用（推荐）");
    ImGui::PopFont();
    ImGui::SameLine(0, dp(12));
    DrawStatusPill(dl, ImVec2(ImGui::GetCursorScreenPos().x, ImGui::GetCursorScreenPos().y + dp(2)),
                   globalOn ? "全局运行中 · 音量键异步镜像" : "当前为单应用模式",
                   globalOn ? kColGreen : kColTextSecondary, dpiScale_);

    ImGui::SetCursorPos(ImVec2(padX + dp(62), dp(60)));
    ImGui::TextColored(ImVec4(0.68f, 0.74f, 0.84f, 1.0f),
                       globalOn
                           ? "浏览器、Windows 播放器、Spotify 与 7.1 游戏全部自动生效；语音软件与 REAPER 自动直通保护，退出/崩溃自动还原默认设备。"
                           : "开启后无需逐个勾选应用，全电脑影音与游戏即刻进入空间环绕声（微信/Discord/REAPER 仍自动直通保护）。");

    ImGui::SetCursorPos(ImVec2(padX + contentW - dp(122), dp(52)));
    bool gm = globalOn;
    if (DolbyToggle("##card_global_tog", &gm, "已开启", "已关闭", dpiScale_)) {
        requestGlobalSpatialMode(gm, true);
    }

    static int subTab = 0;
    const float subY = dp(138);
    ImGui::SetCursorPos(ImVec2(padX, subY));
    const char* subLbls[2] = { "正在播放的应用", "游戏 7.1 自动预设" };
    DolbySegmented("##apps_subtab", subLbls, 2, &subTab, dp(290), dp(30), dpiScale_);

    const float bW = dp(78), bGap = dp(6);
    if (!globalOn && subTab == 0) {
        const float bx0 = padX + contentW - (bW * 3.0f + bGap * 2.0f);
        ImGui::SetCursorPos(ImVec2(bx0, subY));
        if (DolbyOutlineButton("刷新列表", ImVec2(bW, dp(30)), dpiScale_)) {
            postControlTask([this]() { workerRefreshSessions(); });
        }
        ImGui::SetCursorPos(ImVec2(bx0 + bW + bGap, subY));
        if (DolbyOutlineButton("全部接入", ImVec2(bW, dp(30)), dpiScale_, true)) {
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
        ImGui::SetCursorPos(ImVec2(bx0 + (bW + bGap) * 2.0f, subY));
        if (DolbyOutlineButton("全部还原", ImVec2(bW, dp(30)), dpiScale_)) {
            config_.autoRouteApps.clear();
            configDirty_ = true;
            postControlTask([this]() {
                wAutoRouteApps_.clear();
                router_.unrouteAll(true);
                workerRefreshSessions();
            });
        }
    } else {
        ImGui::SetCursorPos(ImVec2(padX + contentW - bW, subY));
        if (DolbyOutlineButton("刷新列表", ImVec2(bW, dp(30)), dpiScale_)) {
            postControlTask([this]() { workerRefreshSessions(); });
        }
    }

    const float listTop = dp(180);
    const float listH = std::max(dp(160), height - listTop - dp(16));
    ImGui::SetCursorPos(ImVec2(padX, listTop));
    ImGui::BeginChild("##apps_scroll", ImVec2(contentW, listH), ImGuiChildFlags_None);
    ImDrawList* sdl = ImGui::GetWindowDrawList();

    if (subTab == 0) {
        if (uiSnap_.sessions.empty()) {
            ImGui::SetCursorPos(ImVec2(dp(12), dp(20)));
            ImGui::TextDisabled(uiSnap_.audioInitialized
                                    ? "暂未检测到正在发声的应用。打开 Spotify、浏览器或播放器后会自动出现在这里。"
                                    : "正在后台扫描音频会话...");
        } else {
            for (size_t i = 0; i < uiSnap_.sessions.size(); ++i) {
                const auto& s = uiSnap_.sessions[i];
                const float rowH = dp(44);
                const ImVec2 rp0 = ImGui::GetCursorScreenPos();
                const float rw = ImGui::GetContentRegionAvail().x;
                sdl->AddLine(ImVec2(rp0.x, rp0.y + rowH - 1.0f), ImVec2(rp0.x + rw, rp0.y + rowH - 1.0f), kColHairline, 1.0f);

                const float rcy = rp0.y + rowH * 0.5f;
                sdl->AddCircleFilled(ImVec2(rp0.x + dp(12), rcy), dp(4.0f),
                                     s.isActive ? kColGreen : IM_COL32(100, 114, 138, 160), 12);

                const std::string exeUtf8 = AudioDeviceManager::wideToUtf8(s.exeName);
                ImGui::SetCursorPosX(dp(26));
                ImGui::SetCursorPosY(ImGui::GetCursorPosY() + (rowH - ImGui::GetTextLineHeight()) * 0.5f);
                ImGui::Text("%s", exeUtf8.c_str());

                ImGui::SameLine(0, dp(10));
                if (s.isVoiceExcluded) {
                    DrawStatusPill(sdl, ImVec2(ImGui::GetCursorScreenPos().x, rcy - dp(10)),
                                   "语音 / DAW 直通保护", kColAmber, dpiScale_);
                } else {
                    if (s.isActive) {
                        DrawStatusPill(sdl, ImVec2(ImGui::GetCursorScreenPos().x, rcy - dp(10)),
                                       "播放中", kColGreen, dpiScale_);
                        ImGui::SameLine(0, dp(58));
                    }
                    if (!globalOn && s.isRoutedToVirtual && s.isActive && !s.activeStreamOnVirtual) {
                        DrawStatusPill(sdl, ImVec2(ImGui::GetCursorScreenPos().x, rcy - dp(10)),
                                       "请暂停再点播放生效", kColAmber, dpiScale_);
                    }
                }

                ImGui::SameLine();
                if (s.isVoiceExcluded) {
                    ImGui::SetCursorPosX(rw - dp(84));
                    ImGui::TextDisabled("物理直通");
                } else if (globalOn) {
                    ImGui::SetCursorPosX(rw - dp(96));
                    ImGui::TextColored(ImVec4(0.20f, 0.86f, 0.58f, 1.0f), "全局已接入");
                } else {
                    ImGui::SetCursorPosX(rw - dp(106));
                    ImGui::SetCursorPosY(rp0.y - ImGui::GetWindowPos().y + (rowH - dp(23)) * 0.5f);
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
                ImGui::SetCursorPos(ImVec2(0, rp0.y - ImGui::GetWindowPos().y + rowH));
                ImGui::Dummy(ImVec2(0, 0));
            }
        }
    } else {
        ImGui::TextDisabled("开启“一键全局应用”时，全部 7.1 游戏会自动享受原生 7.1 零延迟直通；在单应用模式下也可在此预设需要自动接入的游戏：");
        ImGui::Dummy(ImVec2(0, dp(8)));
        if (uiSnap_.installedGames.empty()) {
            ImGui::TextDisabled("未在 Windows GameConfigStore 发现历史游戏记录。");
        } else {
            for (size_t i = 0; i < uiSnap_.installedGames.size(); ++i) {
                auto& g = uiSnap_.installedGames[i];
                const float rowH = dp(38);
                const ImVec2 rp0 = ImGui::GetCursorScreenPos();
                const float rw = ImGui::GetContentRegionAvail().x;
                sdl->AddLine(ImVec2(rp0.x, rp0.y + rowH - 1.0f), ImVec2(rp0.x + rw, rp0.y + rowH - 1.0f), kColHairline, 1.0f);
                ImGui::SetCursorPos(ImVec2(dp(10), ImGui::GetCursorPosY() + (rowH - ImGui::GetTextLineHeight()) * 0.5f));
                ImGui::Text("%s", AudioDeviceManager::wideToUtf8(g.exeName).c_str());
                ImGui::SameLine();
                ImGui::SetCursorPos(ImVec2(rw - dp(104), rp0.y - ImGui::GetWindowPos().y + (rowH - dp(23)) * 0.5f));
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
                ImGui::SetCursorPos(ImVec2(0, rp0.y - ImGui::GetWindowPos().y + rowH));
                ImGui::Dummy(ImVec2(0, 0));
            }
        }
    }
    ImGui::EndChild();
    ImGui::EndChild();
}

// =============================================================================
// VIEW 4: 高级调音 & 音频链路诊断
// =============================================================================
void SpatialStageApp::renderPageAdvanced(float width, float height) {
    ImGui::BeginChild("##page_adv", ImVec2(width, height), ImGuiChildFlags_None);
    bool changed = false;

    const float padX = dp(28.0f);
    const float contentW = width - padX * 2.0f;
    const bool isNative = (engine_.meters().activeNativeSurround.load(std::memory_order_relaxed) != 0);
    const bool isHt = (config_.params.outputTarget != OutputTarget::Headphones);

    ImGui::SetCursorPos(ImVec2(padX, dp(14)));
    ImGui::PushFont(fonts_.bold ? fonts_.bold : fonts_.regular, 21.0f);
    ImGui::Text("高级调音与音频诊断");
    ImGui::PopFont();

    const float colY = dp(52);
    const float leftW = contentW * 0.54f;
    const float rightX = padX + leftW + dp(26);
    const float rightW = contentW - leftW - dp(26);

    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(dp(8), dp(4)));
    ImGui::SetCursorPos(ImVec2(padX, colY));
    ImGui::BeginGroup();

    static constexpr EngineMode kAdvEngMap[4] = {
        EngineMode::WideStage3OA, EngineMode::WideStage71OBR, EngineMode::EaryRef, EngineMode::VirtualStereo20
    };
    const char* engItems[] = { "WideStage 3OA", "7.1 → OBR", "Eary 7.1", "2.0 监听" };
    int engIdx = 0;
    for (int ei = 0; ei < 4; ++ei) if (config_.params.engineMode == kAdvEngMap[ei]) engIdx = ei;
    ImGui::Text("核心上混引擎");
    ImGui::SetCursorPosX(padX);
    if (DolbySegmented("##adv_eng", engItems, 4, &engIdx, leftW, dp(30), dpiScale_)) {
        config_.params.engineMode = kAdvEngMap[engIdx];
        changed = true;
    }

    const char* inItems[] = { "自动识别 (2.0/7.1)", "强制立体声上混", "强制原生 7.1" };
    int inIdx = static_cast<int>(config_.params.inputOverride);
    ImGui::SetCursorPosX(padX);
    ImGui::Text("输入声道模式");
    ImGui::SetCursorPosX(padX);
    if (DolbySegmented("##adv_in", inItems, 3, &inIdx, leftW, dp(30), dpiScale_)) {
        config_.params.inputOverride = static_cast<InputOverride>(inIdx);
        changed = true;
    }

    auto advSlider = [&](const char* lbl, float* val, float vmin, float vmax, float vdef, const char* fmt, bool pctScale) {
        ImGui::SetCursorPosX(padX);
        ImGui::Text("%s", lbl);
        ImGui::SameLine();
        char vb[24]; std::snprintf(vb, sizeof(vb), fmt, pctScale ? (*val * 100.0f) : *val);
        ImGui::PushFont(fonts_.mono ? fonts_.mono : fonts_.regular, 12.5f);
        ImGui::SetCursorPosX(padX + leftW - ImGui::CalcTextSize(vb).x);
        ImGui::TextColored(ImVec4(0.15f, 0.85f, 0.96f, 1.0f), "%s", vb);
        ImGui::PopFont();
        ImGui::SetCursorPosX(padX);
        if (DolbyHSlider(lbl, leftW, val, vmin, vmax, vdef, dpiScale_)) {
            config_.activePreset = PresetId::Custom;
            changed = true;
        }
    };

    const bool isEaryMode = !isNative && (config_.params.engineMode == EngineMode::EaryRef);
    const bool isWideMode = !isNative && (config_.params.engineMode == EngineMode::WideStage3OA ||
                                          config_.params.engineMode == EngineMode::WideStage71OBR);

    if (isEaryMode) {
        ImGui::SetCursorPosX(padX);
        ImGui::TextColored(ImVec4(0.38f, 0.85f, 1.0f, 1.0f), "Eary 7.1 原版精确参数（双击滑块恢复原版出厂默认）");
        advSlider("Leak Center（中置泄漏到左右前）", &config_.params.earyLeakCenter, 0.0f, 1.5f, 0.00f, "%.2f", false);
        advSlider("Crosstalk（相邻声道串扰平滑）", &config_.params.earyCrosstalk, 0.0f, 0.5f, 0.10f, "%.2f", false);
        advSlider("Rear Bias（后置环绕偏置）", &config_.params.earyRearBias, 0.0f, 1.0f, 0.50f, "%.2f", false);
        advSlider("LFE 分频点（4 阶 Bessel 低通）", &config_.params.earyLfeCutoffHz, 40.0f, 200.0f, 80.0f, "%.0f Hz", false);
        advSlider("LFE 增益（拉到最左 -12.1 dB 关闭）", &config_.params.earyLfeLevelDb, -12.1f, 12.0f, 0.0f, "%+.1f dB", false);
    } else {
        if (!isWideMode) ImGui::BeginDisabled();
        advSlider("Leak Center（中置泄漏 / 前场铺开）", &config_.params.leakCenter, 0.0f, 1.5f, 0.00f, "%.2f", false);
        advSlider("人声中置直达润饰", &config_.params.vocalDirectMix, 0.0f, 1.0f, 0.00f, "%.0f%%", true);
        advSlider("虚拟房间融合度（统一声场）", &config_.params.diffuseAmbientSend, 0.0f, 1.0f, 1.00f, "%.0f%%", true);
        advSlider("3D 垂直高度感", &config_.params.heightAmount, 0.0f, 1.0f, 0.20f, "%.0f%%", true);
        advSlider("外围空气感与明亮度（>3.5kHz）", &config_.params.rearAirDb, 0.0f, 1.5f, 0.00f, "+%.2f dB", false);
        advSlider("展开非线性曲率 γ", &config_.params.stretchCurve, 0.50f, 1.50f, 0.90f, "%.2f", false);

        ImGui::Dummy(ImVec2(0, dp(4)));
        ImGui::SetCursorPosX(padX);
        if (DolbyToggle("##bass_bp", &config_.params.bassBypassEnabled,
                        "100Hz LR4 低频直达保护：已开", "100Hz LR4 低频直达保护：已关", dpiScale_)) {
            changed = true;
        }
        if (!isWideMode) ImGui::EndDisabled();
    }

    ImGui::Dummy(ImVec2(0, dp(4)));
    advSlider("盲听输出响度微调", &config_.params.userTrimDb, -12.0f, 6.0f, 0.0f, "%+.1f dB", false);

    if (isHt) {
        ImGui::SetCursorPosX(padX);
        if (DolbyToggle("##lfe_trim", &config_.params.lfeTrimMinus10Db,
                        "HDMI 功放 LFE -10 dB 校准：已开", "HDMI 功放 LFE -10 dB 校准：已关", dpiScale_)) {
            changed = true;
        }
    }
    ImGui::EndGroup();
    ImGui::PopStyleVar();

    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float docH = dp(352);
    ImGui::SetCursorPos(ImVec2(rightX, colY));
    const ImVec2 dp0 = ImGui::GetCursorScreenPos();
    dl->AddRectFilled(dp0, ImVec2(dp0.x + rightW, dp0.y + docH), kColGlassBgStrong, dp(12));
    dl->AddRect(dp0, ImVec2(dp0.x + rightW, dp0.y + docH), kColHairlineMid, dp(12));

    const auto& tel = bridge_.telemetry();
    const auto st = static_cast<BridgeState>(tel.state.load(std::memory_order_relaxed));
    const float inX = rightX + dp(18);
    ImGui::SetCursorPos(ImVec2(inX, colY + dp(16)));
    ImGui::PushFont(fonts_.bold ? fonts_.bold : fonts_.regular, 15.0f);
    ImGui::Text("音频链路体检 (Audio Doctor)");
    ImGui::PopFont();

    auto diagRow = [&](const char* k, const std::string& v, ImVec4 vc) {
        ImGui::SetCursorPosX(inX);
        ImGui::TextDisabled("%s", k);
        ImGui::SameLine();
        ImGui::PushFont(fonts_.mono ? fonts_.mono : fonts_.regular, 12.5f);
        const std::string tr = TruncateUtf8ToWidth(v, rightW - dp(128));
        ImGui::SetCursorPosX(rightX + rightW - dp(18) - ImGui::CalcTextSize(tr.c_str()).x);
        ImGui::TextColored(vc, "%s", tr.c_str());
        ImGui::PopFont();
    };

    ImGui::Dummy(ImVec2(0, dp(6)));
    diagRow("桥接状态", st == BridgeState::Running ? "实时运行中" : (uiSnap_.probingDevices ? "后台检测中" : "重连/暂停"),
            st == BridgeState::Running ? ImVec4(0.20f, 0.86f, 0.58f, 1.0f) : ImVec4(0.98f, 0.75f, 0.22f, 1.0f));
    diagRow("虚拟输入", uiSnap_.preflight.preferredVirtualName + " (" + std::to_string(tel.captureChannels.load()) + "ch)",
            uiSnap_.preflight.virtualSinkPassesAudio ? ImVec4(0.90f, 0.94f, 1.0f, 1.0f) : ImVec4(1.0f, 0.45f, 0.45f, 1.0f));
    diagRow("回环自检", !uiSnap_.audioInitialized ? "检测中..." : (uiSnap_.preflight.virtualSinkPassesAudio ? "通过（音频正常）" : "无信号（请换通道）"),
            uiSnap_.preflight.virtualSinkPassesAudio ? ImVec4(0.20f, 0.86f, 0.58f, 1.0f) : ImVec4(1.0f, 0.45f, 0.45f, 1.0f));
    diagRow("物理输出", uiSnap_.preflight.preferredPhysicalName + " (" + std::to_string(tel.renderChannels.load()) + "ch" +
            (tel.renderRawMode.load() ? " RAW)" : ")"), ImVec4(0.90f, 0.94f, 1.0f, 1.0f));

    char buf[64];
    std::snprintf(buf, sizeof(buf), "%.1f ms (算法 %d + 输出 %d 帧)",
                  telDisp_.dispLatMs, engine_.currentAlgoLatencySamples(), tel.renderPeriodFrames.load());
    diagRow("端到端延迟", buf, ImVec4(0.38f, 0.85f, 1.0f, 1.0f));

    std::snprintf(buf, sizeof(buf), "%.1f%% 单核", telDisp_.dispCpuPct);
    diagRow("DSP 负载", buf, ImVec4(0.85f, 0.90f, 0.98f, 1.0f));

    std::snprintf(buf, sizeof(buf), "%+.0f ppm (欠载 %llu / 过载 %llu)",
                  telDisp_.dispPpm,
                  static_cast<unsigned long long>(tel.drift.underruns.load()),
                  static_cast<unsigned long long>(tel.drift.overruns.load()));
    diagRow("时钟漂移锁相", buf, ImVec4(0.85f, 0.90f, 0.98f, 1.0f));

    std::snprintf(buf, sizeof(buf), "%.1f dB", engine_.meters().limiterGrDb.load(std::memory_order_relaxed));
    diagRow("安全峰值限制", buf, ImVec4(0.85f, 0.90f, 0.98f, 1.0f));

    ImGui::Dummy(ImVec2(0, dp(14)));
    ImGui::SetCursorPosX(inX);
    if (DolbyOutlineButton("切换输入/输出设备", ImVec2((rightW - dp(44)) * 0.5f, dp(30)), dpiScale_, true)) {
        openDeviceModal_ = true;
    }
    ImGui::SameLine(0, dp(8));
    if (DolbyOutlineButton("打开 7.1 声音面板", ImVec2((rightW - dp(44)) * 0.5f, dp(30)), dpiScale_)) {
        ShellExecuteW(nullptr, L"open", L"mmsys.cpl", nullptr, nullptr, SW_SHOWNORMAL);
    }

    ImGui::Dummy(ImVec2(0, dp(6)));
    ImGui::SetCursorPosX(inX);
    if (DolbyOutlineButton("测试 Win+Alt+V 桌面弹窗", ImVec2(rightW - dp(36), dp(28)), dpiScale_)) {
        osd_.showToast(L"空间环绕声已启用", L"音乐 · 宽银幕  |  135° 3OA 空间声场", true);
    }

    if (changed) pushParamsAndSave(false);
    ImGui::EndChild();
}

// =============================================================================
// OVERFLOW-PROOF STATUS FOOTER
// =============================================================================
void SpatialStageApp::renderStatusFooter() {
    const float h = dp(38.0f);
    ImGui::BeginChild("##footer", ImVec2(0, h), ImGuiChildFlags_None,
                      ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 p0 = ImGui::GetWindowPos();
    const float w = ImGui::GetWindowWidth();
    const float cy = p0.y + h * 0.5f;

    dl->AddRectFilled(p0, ImVec2(p0.x + w, p0.y + h), IM_COL32(10, 13, 22, 195));
    dl->AddLine(p0, ImVec2(p0.x + w, p0.y), kColHairline, 1.0f);

    const float btn1W = dp(76), btn2W = dp(76), iconSpace = dp(28);
    const float rightBlockW = btn1W + btn2W + iconSpace + dp(28);

    const auto& tel = bridge_.telemetry();
    const auto st = static_cast<BridgeState>(tel.state.load(std::memory_order_relaxed));
    const bool ok = (st == BridgeState::Running && uiSnap_.preflight.virtualSinkPassesAudio);
    const ImU32 dotCol = !uiSnap_.audioInitialized ? kColCyan
                                                   : (ok ? kColGreen : (st == BridgeState::DeviceLost ? kColAmber : kColRed));

    float curX = p0.x + dp(18);
    dl->AddCircleFilled(ImVec2(curX + dp(4), cy), dp(4.2f), dotCol, 12);
    curX += dp(16);

    ImGui::PushFont(fonts_.regular, 12.5f);
    const char* stTxt = !uiSnap_.audioInitialized
                            ? "初始化音频引擎..."
                            : (ok ? "运行中" : (!uiSnap_.preflight.virtualSinkPassesAudio ? "通道无信号" : "等待重连"));
    const ImVec2 stTs = ImGui::CalcTextSize(stTxt);
    dl->AddText(ImVec2(curX, cy - stTs.y * 0.5f), ok ? kColGreen : (!uiSnap_.audioInitialized ? kColCyan : kColAmber), stTxt);
    curX += stTs.x + dp(14);

    if (uiSnap_.audioInitialized) {
        const float chainMaxW = std::max(dp(120), w - rightBlockW - (curX - p0.x) - dp(24));
        const float chevSpace = dp(24);
        const float virtMaxW = (chainMaxW - chevSpace) * 0.46f;
        const float physMaxW = (chainMaxW - chevSpace) * 0.54f;

        const std::string fullVirt = (uiSnap_.preflight.preferredVirtualName.empty() ? "无虚拟通道" : uiSnap_.preflight.preferredVirtualName) +
                                     " (" + std::to_string(tel.captureChannels.load()) + "ch)";
        const std::string fullPhys = (uiSnap_.preflight.preferredPhysicalName.empty() ? "无物理输出" : uiSnap_.preflight.preferredPhysicalName) +
                                     " (" + std::to_string(tel.renderChannels.load()) + "ch" +
                                     (tel.renderRawMode.load() ? " RAW)" : ")");
        const std::string dispVirt = TruncateUtf8ToWidth(fullVirt, virtMaxW);
        const std::string dispPhys = TruncateUtf8ToWidth(fullPhys, physMaxW);

        const ImVec2 vtTs = ImGui::CalcTextSize(dispVirt.c_str());
        dl->AddText(ImVec2(curX, cy - vtTs.y * 0.5f), kColTextSecondary, dispVirt.c_str());
        curX += vtTs.x + dp(12);

        DrawVectorIcon(dl, VectorIcon::ChevronRight, ImVec2(curX, cy), dp(5.2f), kColCyan, dpiScale_);
        curX += dp(12);

        const ImVec2 ptTs = ImGui::CalcTextSize(dispPhys.c_str());
        dl->AddText(ImVec2(curX, cy - ptTs.y * 0.5f), kColTextPrimary, dispPhys.c_str());
        ImGui::PopFont();

        ImGui::SetCursorPos(ImVec2(dp(12), 0));
        ImGui::InvisibleButton("##chain_tip", ImVec2(w - rightBlockW - dp(20), h));
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("完整音频链路：\n  虚拟输入：%s\n  物理输出：%s",
                              fullVirt.c_str(), fullPhys.c_str());
        }
    } else {
        ImGui::PopFont();
    }

    ImGui::SetCursorPos(ImVec2(w - rightBlockW, (h - dp(24)) * 0.5f));
    if (DolbyOutlineButton("切换设备", ImVec2(btn1W, dp(24)), dpiScale_)) {
        openDeviceModal_ = true;
    }
    ImGui::SameLine(0, dp(6));
    if (DolbyOutlineButton("声音面板", ImVec2(btn2W, dp(24)), dpiScale_)) {
        ShellExecuteW(nullptr, L"open", L"mmsys.cpl", nullptr, nullptr, SW_SHOWNORMAL);
    }

    const bool isHp = (config_.params.outputTarget == OutputTarget::Headphones);
    DrawVectorIcon(dl, isHp ? VectorIcon::Headphones : VectorIcon::HomeTheater,
                   ImVec2(p0.x + w - dp(20), cy), dp(7.5f), kColCyan, dpiScale_);

    ImGui::EndChild();
}

// =============================================================================
// SETTINGS & ASYNC DEVICE PICKER MODALS (ZERO GUI BLOCKING!)
// =============================================================================
void SpatialStageApp::renderSettingsPopup() {
    if (openSettingsModal_) {
        ImGui::OpenPopup("SpatialStage 设置");
        openSettingsModal_ = false;
    }
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(dp(20), dp(18)));
    if (ImGui::BeginPopupModal("SpatialStage 设置", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        bool changed = false;
        if (DolbyToggle("##set_osd", &config_.osdEnabled,
                        "Win+Alt+B 风格右侧桌面弹窗 (OSD)：已开", "右侧桌面弹窗 (OSD)：已关", dpiScale_)) {
            const bool en = config_.osdEnabled;
            postControlTask([this, en]() { wOsdEnabled_ = en; });
            changed = true;
        }
        ImGui::Dummy(ImVec2(0, dp(4)));
        if (DolbyToggle("##set_tray", &config_.closeToTray,
                        "关闭窗口时最小化到托盘继续运行", "关闭窗口时直接退出", dpiScale_)) changed = true;
        ImGui::Dummy(ImVec2(0, dp(4)));
        if (DolbyToggle("##set_boot", &config_.launchAtLogin,
                        "开机自动启动并静默运行在托盘", "不开机自启", dpiScale_)) {
            ConfigStore::setLaunchAtLogin(config_.launchAtLogin);
            changed = true;
        }
        ImGui::Dummy(ImVec2(0, dp(8)));
        ImGui::Separator();
        ImGui::Dummy(ImVec2(0, dp(6)));

        ImGui::Text("全局开关快捷键（当前：%s）",
                    TrayAndHotkey::formatHotkeyLabel(config_.hotkeyModifiers, config_.hotkeyVk).c_str());
        ImGui::Dummy(ImVec2(0, dp(4)));
        if (DolbyOutlineButton("Win+Alt+V", ImVec2(0, dp(28)), dpiScale_, config_.hotkeyVk == 'V' && (config_.hotkeyModifiers & MOD_WIN))) {
            config_.hotkeyModifiers = MOD_WIN | MOD_ALT; config_.hotkeyVk = 'V';
            hotkeyConflict_ = !trayHotkey_.registerHotkey(hwnd_, config_.hotkeyModifiers, config_.hotkeyVk);
            changed = true;
        }
        ImGui::SameLine(0, dp(6));
        if (DolbyOutlineButton("Win+Alt+S", ImVec2(0, dp(28)), dpiScale_, config_.hotkeyVk == 'S' && (config_.hotkeyModifiers & MOD_WIN))) {
            config_.hotkeyModifiers = MOD_WIN | MOD_ALT; config_.hotkeyVk = 'S';
            hotkeyConflict_ = !trayHotkey_.registerHotkey(hwnd_, config_.hotkeyModifiers, config_.hotkeyVk);
            changed = true;
        }
        ImGui::SameLine(0, dp(6));
        if (DolbyOutlineButton("Ctrl+Alt+V", ImVec2(0, dp(28)), dpiScale_, config_.hotkeyVk == 'V' && (config_.hotkeyModifiers & MOD_CONTROL))) {
            config_.hotkeyModifiers = MOD_CONTROL | MOD_ALT; config_.hotkeyVk = 'V';
            hotkeyConflict_ = !trayHotkey_.registerHotkey(hwnd_, config_.hotkeyModifiers, config_.hotkeyVk);
            changed = true;
        }
        ImGui::SameLine(0, dp(8));
        if (DolbyOutlineButton("测试弹窗", ImVec2(0, dp(28)), dpiScale_)) {
            osd_.showToast(L"空间环绕声已启用", L"音乐 · 宽银幕  |  135° 3OA 空间声场", true);
        }

        ImGui::Dummy(ImVec2(0, dp(10)));
        ImGui::Separator();
        ImGui::Dummy(ImVec2(0, dp(8)));

        if (DolbyOutlineButton("完全退出并还原所有音频路由", ImVec2(dp(230), dp(30)), dpiScale_)) {
            requestExit();
            PostMessageW(hwnd_, WM_CLOSE, 0, 0);
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine(0, dp(10));
        if (DolbyOutlineButton("关闭", ImVec2(dp(80), dp(30)), dpiScale_, true)) {
            ImGui::CloseCurrentPopup();
        }
        if (changed) pushParamsAndSave(true);
        ImGui::EndPopup();
    }
    ImGui::PopStyleVar();
}

void SpatialStageApp::renderDevicePickerModal() {
    if (openDeviceModal_) {
        // Trigger ASYNC loopback probe on MTA worker thread (ZERO GUI thread blocking!)
        postControlTask([this]() { workerRefreshEndpoints(false, true); });
        ImGui::OpenPopup("音频通道设备选择");
        openDeviceModal_ = false;
    }
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(dp(20), dp(18)));
    if (ImGui::BeginPopupModal("音频通道设备选择", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::PushFont(fonts_.bold ? fonts_.bold : fonts_.regular, 14.5f);
        ImGui::Text("① 虚拟输入通道");
        ImGui::PopFont();
        if (uiSnap_.probingDevices) {
            ImGui::SameLine(0, dp(10));
            ImGui::TextColored(ImVec4(0.38f, 0.85f, 1.0f, 1.0f), "正在后台自检各通道回环信号...");
        }
        ImGui::Dummy(ImVec2(0, dp(4)));
        for (const auto& ep : uiSnap_.endpoints) {
            if (!ep.isVirtualSink) continue;
            const bool sel = (ep.id == uiSnap_.activeVirtualId);
            std::string lbl = AudioDeviceManager::wideToUtf8(ep.friendlyName) +
                              "  [" + std::to_string(ep.channels) + "ch / " + std::to_string(ep.sampleRate) + "Hz]";
            if (ep.loopbackProbed) {
                lbl += ep.loopbackVerified ? "  [正常]" : "  [无回环信号 — 需运行主程序]";
            }
            if (ep.loopbackProbed && !ep.loopbackVerified) {
                ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.55f, 0.58f, 0.65f, 1.0f));
            }
            if (ImGui::RadioButton((lbl + "##v").c_str(), sel)) {
                config_.preferredVirtualSinkId = ep.id;
                pushParamsAndSave(true);
                const std::wstring newId = ep.id;
                postControlTask([this, newId]() {
                    wPreferredVirtualId_ = newId;
                    workerRefreshEndpoints(true, false);
                });
            }
            if (ep.loopbackProbed && !ep.loopbackVerified) ImGui::PopStyleColor();
        }
        ImGui::Dummy(ImVec2(0, dp(8)));
        ImGui::Separator();
        ImGui::Dummy(ImVec2(0, dp(8)));
        ImGui::PushFont(fonts_.bold ? fonts_.bold : fonts_.regular, 14.5f);
        ImGui::Text("② 物理输出设备（已屏蔽虚拟声卡防回环）");
        ImGui::PopFont();
        ImGui::Dummy(ImVec2(0, dp(4)));
        for (const auto& ep : uiSnap_.endpoints) {
            if (ep.isVirtualSink) continue;
            const bool sel = (ep.id == uiSnap_.activePhysicalId);
            std::string lbl = AudioDeviceManager::wideToUtf8(ep.friendlyName) +
                              "  [" + std::to_string(ep.channels) + "ch" + (ep.supportsRaw ? " RAW" : "") + "]";
            if (ImGui::RadioButton((lbl + "##p").c_str(), sel)) {
                config_.preferredPhysicalOutputId = ep.id;
                pushParamsAndSave(true);
                const std::wstring newId = ep.id;
                postControlTask([this, newId]() {
                    wPreferredPhysicalId_ = newId;
                    wPreferredPhysicalUnplugged_ = false;
                    workerRefreshEndpoints(true, false);
                });
            }
        }
        ImGui::Dummy(ImVec2(0, dp(10)));
        ImGui::Separator();
        ImGui::Dummy(ImVec2(0, dp(8)));
        if (DolbyOutlineButton("完成", ImVec2(dp(96), dp(30)), dpiScale_, true)) {
            ImGui::CloseCurrentPopup();
        }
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
    ImGui::Dummy(ImVec2(0, dp(4)));
    renderSlimBanners();

    const float footerH = dp(38.0f);
    const float bodyH = std::max(dp(260), ImGui::GetContentRegionAvail().y - footerH);
    const float sbW = dp(188.0f);
    const float mainW = std::max(dp(420), width - sbW);

    renderLeftPresetSidebar(sbW, bodyH);
    ImGui::SameLine(0, 0);

    switch (activePage_) {
        case AppPage::Soundstage: renderPageSoundstage(mainW, bodyH); break;
        case AppPage::Equalizer:  renderPageEqualizer(mainW, bodyH);  break;
        case AppPage::AppsGlobal: renderPageAppsGlobal(mainW, bodyH); break;
        case AppPage::Advanced:   renderPageAdvanced(mainW, bodyH);   break;
    }

    renderStatusFooter();
    renderSettingsPopup();
    renderDevicePickerModal();

    ImGui::End();
}

}  // namespace spatial
