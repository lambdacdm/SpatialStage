#include "audio/audio_control_worker.h"
#include "audio/bridge_low_latency.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <roapi.h>

#include <algorithm>
#include <cwchar>

namespace spatial {

namespace {

bool containsExeIgnoreCase(const std::vector<std::wstring>& vec, const std::wstring& exe) noexcept {
    for (const auto& v : vec) {
        if (_wcsicmp(v.c_str(), exe.c_str()) == 0) return true;
    }
    return false;
}

std::wstring toLowerWideCopy(const std::wstring& s) {
    std::wstring out = s;
    for (wchar_t& c : out) {
        if (c >= L'A' && c <= L'Z') c = static_cast<wchar_t>(c - L'A' + L'a');
    }
    return out;
}

bool pidsOverlap(const std::vector<uint32_t>& a, const std::vector<uint32_t>& b) noexcept {
    for (uint32_t pa : a) {
        if (pa == 0) continue;
        for (uint32_t pb : b) {
            if (pa == pb) return true;
        }
    }
    return false;
}

void mergeUniquePids(std::vector<uint32_t>& dst, const std::vector<uint32_t>& src) {
    for (uint32_t p : src) {
        if (p == 0) continue;
        if (std::find(dst.begin(), dst.end(), p) == dst.end()) {
            dst.push_back(p);
        }
    }
}

}  // namespace

AudioControlWorker::AudioControlWorker(IAudioTransport& transport, const SpatialMeters& meters)
    : transport_(transport),
      meters_(meters),
      inbox_(std::make_shared<NotifyInbox>()) {
    osRestoredEvent_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
}

AudioControlWorker::~AudioControlWorker() {
    detachWakeCallback();
    stop();
    if (osRestoredEvent_) {
        CloseHandle(static_cast<HANDLE>(osRestoredEvent_));
        osRestoredEvent_ = nullptr;
    }
}

void AudioControlWorker::start(const AudioControlInitConfig& initCfg, WakeUiCallback onWakeUi) {
    if (controlThread_.joinable()) return;

    wPreferredVirtualId_ = initCfg.preferredVirtualId;
    wPreferredPhysicalId_ = initCfg.preferredPhysicalId;
    wOutputTarget_ = initCfg.outputTarget;
    wAutoRouteApps_ = initCfg.autoRouteApps;
    wGameProfiles71_ = initCfg.gameProfiles71;
    wEngineSampleRate_ = sanitizeBridgeSampleRate(initCfg.initialEngineSampleRate);
    wPendingEngineSampleRate_ = 0;
    wOsdEnabled_ = initCfg.osdEnabled;
    wStartInGlobalMode_ = initCfg.startInGlobalMode;
    wSmokeTestMode_ = initCfg.smokeTestMode;

    {
        std::lock_guard<std::mutex> lk(wakeMu_);
        onWakeUi_ = std::move(onWakeUi);
    }
    {
        std::lock_guard<std::mutex> lk(inbox_->mu);
        inbox_->taskMu = &taskMu_;
        inbox_->taskCv = &taskCv_;
        inbox_->alive = true;
        inbox_->pendingDevEvents.clear();
        inbox_->pendingNewSessions.clear();
        inbox_->devicesDirty.store(false, std::memory_order_relaxed);
        inbox_->sessionsDirty.store(false, std::memory_order_relaxed);
    }
    wManualUnroutedExes_.clear();

    sessionPollQueued_.store(false, std::memory_order_release);
    fastOsShutdown_.store(false, std::memory_order_release);
    osRoutesRestored_.store(false, std::memory_order_release);
    detachedOnShutdown_.store(false, std::memory_order_release);
    if (osRestoredEvent_) ResetEvent(static_cast<HANDLE>(osRestoredEvent_));
    controlStop_.store(false, std::memory_order_release);
    controlThread_ = std::thread(&AudioControlWorker::controlWorkerMain, this);
}

void AudioControlWorker::detachWakeCallback() {
    std::lock_guard<std::mutex> lk(wakeMu_);
    onWakeUi_ = nullptr;
}

void AudioControlWorker::stop() {
    {
        std::lock_guard<std::mutex> lk(taskMu_);
        controlStop_.store(true, std::memory_order_release);
    }
    transport_.signalStop();
    if (inbox_) {
        std::lock_guard<std::mutex> lk(inbox_->mu);
        inbox_->alive = false;
        inbox_->taskMu = nullptr;
        inbox_->taskCv = nullptr;
    }
    taskCv_.notify_all();
    if (controlThread_.joinable()) {
        controlThread_.join();
    }
    {
        std::lock_guard<std::mutex> lk(taskMu_);
        taskQueue_.clear();
    }
    sessionPollQueued_.store(false, std::memory_order_release);
}

void AudioControlWorker::stopForSystemShutdown(uint32_t maxWaitMs) {
    fastOsShutdown_.store(true, std::memory_order_release);
    {
        std::lock_guard<std::mutex> lk(taskMu_);
        controlStop_.store(true, std::memory_order_release);
    }
    transport_.signalStop();
    if (inbox_) {
        std::lock_guard<std::mutex> lk(inbox_->mu);
        inbox_->alive = false;
        inbox_->taskMu = nullptr;
        inbox_->taskCv = nullptr;
    }
    taskCv_.notify_all();

    if (!controlThread_.joinable()) {
        router_.scrubAllTrackedRegistryRoutesOnly();
        return;
    }

    if (osRestoredEvent_) {
        WaitForSingleObject(static_cast<HANDLE>(osRestoredEvent_), maxWaitMs);
    }

    if (osRoutesRestored_.load(std::memory_order_acquire)) {
        // Routes, Global Mode & WAL are ALREADY cleanly restored! Give thread brief window to finish exit.
        const HANDLE hThread = static_cast<HANDLE>(controlThread_.native_handle());
        if (hThread && WaitForSingleObject(hThread, 350) == WAIT_OBJECT_0) {
            controlThread_.join();
        } else {
            detachedOnShutdown_.store(true, std::memory_order_release);
            controlThread_.detach();
        }
    } else {
        // Emergency fallback: MTA worker wedged in a driver/COM call during OS shutdown.
        // Scrub HKCU registry directly (< 1 ms, ZERO COM) and leave watchdog cleanShutdown=0 armed!
        router_.scrubAllTrackedRegistryRoutesOnly();
        detachedOnShutdown_.store(true, std::memory_order_release);
        controlThread_.detach();
    }

    {
        std::lock_guard<std::mutex> lk(taskMu_);
        taskQueue_.clear();
    }
    sessionPollQueued_.store(false, std::memory_order_release);
}

bool AudioControlWorker::pollSnapshot(uint64_t& inOutLastVersion, AudioControlSnapshot& outSnap) {
    const uint64_t ver = snapVersion_.load(std::memory_order_acquire);
    if (ver == inOutLastVersion) return false;
    std::lock_guard<std::mutex> lk(snapMu_);
    outSnap = sharedSnap_;
    inOutLastVersion = ver;
    return true;
}

bool AudioControlWorker::consumePreferenceSync(WorkerPrefSync& outSync) {
    std::lock_guard<std::mutex> lk(prefSyncMu_);
    if (!prefSyncDirty_) return false;
    outSync = pendingPrefSync_;
    // Reset sticky one-shot flags atomically so future Global Mode toggles never re-trigger stale fallbacks!
    pendingPrefSync_.forceHeadphones = false;
    pendingPrefSync_.lastPhysicalSampleRate = 0;
    prefSyncDirty_ = false;
    return true;
}

void AudioControlWorker::drainPendingOsds(std::deque<PendingWorkerOsd>& out) {
    out.clear();
    std::lock_guard<std::mutex> lk(osdMu_);
    out.swap(pendingOsds_);
}

void AudioControlWorker::postControlTask(std::function<void()> task) {
    if (controlStop_.load(std::memory_order_acquire)) return;
    {
        std::lock_guard<std::mutex> lk(taskMu_);
        if (controlStop_.load(std::memory_order_acquire)) return;
        taskQueue_.push_back(std::move(task));
    }
    taskCv_.notify_one();
}

void AudioControlWorker::notifyUiWake() {
    std::lock_guard<std::mutex> lk(wakeMu_);
    if (onWakeUi_) {
        onWakeUi_();
    }
}

void AudioControlWorker::enqueueOsdFromWorker(const std::wstring& title,
                                              const std::wstring& subtitle,
                                              bool active,
                                              bool greenAccent) {
    if (!wOsdEnabled_) return;
    {
        std::lock_guard<std::mutex> lk(osdMu_);
        pendingOsds_.push_back({ title, subtitle, active, greenAccent });
    }
    notifyUiWake();
}

void AudioControlWorker::publishSnapshotFromWorker() {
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
        sharedSnap_.pendingEngineSampleRate = wPendingEngineSampleRate_;
        sharedSnap_.activeEngineSampleRate = wEngineSampleRate_;
        sharedSnap_.routerPolicyReason = router_.policyDegradedReason();
        sharedSnap_.statusToastMsg = wStatusToastMsg_;
    }
    snapVersion_.fetch_add(1, std::memory_order_release);
    notifyUiWake();
}

// =============================================================================
// TYPED ASYNCHRONOUS GUI -> MTA WORKER COMMANDS
// =============================================================================

void AudioControlWorker::requestGlobalSpatialMode(bool enable, bool showOsd) {
    postControlTask([this, enable, showOsd]() {
        workerSetGlobalSpatialMode(enable, showOsd);
    });
}

void AudioControlWorker::setOutputTarget(OutputTarget target) {
    postControlTask([this, target]() {
        wOutputTarget_ = target;
        if (wPendingEngineSampleRate_ == 0 && !wPreferredPhysicalUnplugged_ &&
            !wActiveVirtualId_.empty() && !wActivePhysicalId_.empty()) {
            transport_.start(wActiveVirtualId_, wActivePhysicalId_, wOutputTarget_);
        }
    });
}

void AudioControlWorker::selectPreferredVirtualSink(std::wstring id) {
    postControlTask([this, id = std::move(id)]() {
        wPreferredVirtualId_ = id;
        workerRefreshEndpoints(true, false);
    });
}

void AudioControlWorker::selectPreferredPhysicalOutput(std::wstring id) {
    postControlTask([this, id = std::move(id)]() {
        wPreferredPhysicalId_ = id;
        wPreferredPhysicalUnplugged_ = false;
        workerRefreshEndpoints(true, false);
    });
}

void AudioControlWorker::setOsdEnabled(bool enabled) {
    postControlTask([this, enabled]() {
        wOsdEnabled_ = enabled;
    });
}

void AudioControlWorker::setAppRouted(std::vector<uint32_t> pids,
                                      std::wstring exeName,
                                      bool route,
                                      std::vector<std::wstring> updatedAutoRouteApps) {
    postControlTask([this, pids = std::move(pids), exeName = std::move(exeName),
                     route, list = std::move(updatedAutoRouteApps)]() {
        wAutoRouteApps_ = list;
        if (route) {
            workerClearManualUnroute(exeName);
            if (!wActiveVirtualId_.empty() && !wGlobalModeRunning_ &&
                !ProcessSentinel::isVoiceExcludedExe(exeName)) {
                const bool isGame71 = containsExeIgnoreCase(wGameProfiles71_, exeName);
                router_.routeProcessGroup(pids, exeName, wActiveVirtualId_, isGame71);
            }
        } else {
            router_.unrouteProcessGroup(pids, exeName);
            workerRecordManualUnroute(exeName, pids);
        }
        workerRefreshSessions();
    });
}

void AudioControlWorker::routeAllEligibleApps(std::vector<AudioSessionEntry> apps,
                                              std::vector<std::wstring> updatedAutoRouteApps) {
    postControlTask([this, apps = std::move(apps), list = std::move(updatedAutoRouteApps)]() {
        wAutoRouteApps_ = list;
        if (wGlobalModeRunning_ || wActiveVirtualId_.empty()) {
            workerRefreshSessions();
            return;
        }
        wManualUnroutedExes_.clear();
        for (const auto& s : apps) {
            if (!s.isVoiceExcluded && !ProcessSentinel::isVoiceExcludedExe(s.exeName)) {
                const bool isGame71 = containsExeIgnoreCase(wGameProfiles71_, s.exeName);
                router_.routeProcessGroup(s.allPids, s.exeName, wActiveVirtualId_, isGame71);
            }
        }
        workerRefreshSessions();
    });
}

void AudioControlWorker::unrouteAllApps() {
    postControlTask([this]() {
        wAutoRouteApps_.clear();
        // Also clear any currently-routed session that may not have been in router_.routed_
        for (const auto& s : wSessions_) {
            if (s.isRoutedToVirtual) {
                router_.unrouteProcessGroup(s.allPids, s.exeName);
            }
        }
        router_.unrouteAll(true);
        workerRefreshSessions(/*suppressAllGame71AsManual=*/true);
    });
}

void AudioControlWorker::setGameProfiles71(std::vector<std::wstring> updatedGameProfiles71) {
    postControlTask([this, list = std::move(updatedGameProfiles71)]() {
        // Clear suppression for any exe newly added to (or removed from) gameProfiles71
        for (const auto& exe : list) {
            if (!containsExeIgnoreCase(wGameProfiles71_, exe)) {
                workerClearManualUnroute(exe);
            }
        }
        for (const auto& oldExe : wGameProfiles71_) {
            if (!containsExeIgnoreCase(list, oldExe)) {
                workerClearManualUnroute(oldExe);
            }
        }
        wGameProfiles71_ = list;
        for (auto& wg : wInstalledGames_) {
            wg.autoRoute71 = containsExeIgnoreCase(wGameProfiles71_, wg.exeName);
        }
        publishSnapshotFromWorker();
    });
}

void AudioControlWorker::capturePreInstallDefaults() {
    postControlTask([this]() {
        if (!wPreInstallSnap_.valid) {
            wPreInstallSnap_ = AudioDeviceManager::captureDefaultSnapshot();
            publishSnapshotFromWorker();
        }
    });
}

void AudioControlWorker::restorePreInstallDefaultsAndRefresh() {
    postControlTask([this]() {
        if (wPreInstallSnap_.valid) {
            AudioDeviceManager::restoreDefaultSnapshot(wPreInstallSnap_);
        }
        workerRefreshEndpoints(true, false);
    });
}

void AudioControlWorker::markActiveVirtualSinkSignalLive() {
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

void AudioControlWorker::requestProbeAllVirtualSinks() {
    postControlTask([this]() {
        workerRefreshEndpoints(false, true);
    });
}

void AudioControlWorker::requestSessionRefresh(bool coalesced) {
    if (controlStop_.load(std::memory_order_acquire)) return;
    if (coalesced) {
        if (sessionPollQueued_.exchange(true, std::memory_order_acq_rel)) return;
    }
    postControlTask([this]() { workerRefreshSessions(); });
}

void AudioControlWorker::onPowerSuspend() {
    postControlTask([this]() { transport_.pauseForUnplug(); });
}

void AudioControlWorker::onPowerResume() {
    if (controlStop_.load(std::memory_order_acquire)) return;
    if (inbox_) {
        std::lock_guard<std::mutex> lk(taskMu_);
        inbox_->devicesDirty.store(true, std::memory_order_release);
        inbox_->sessionsDirty.store(true, std::memory_order_release);
    }
    postControlTask([this]() {
        if (wPendingEngineSampleRate_ == 0) {
            transport_.requestReconnect();
        }
    });
}

void AudioControlWorker::confirmEngineSampleRateReady(int sampleRate) {
    const int cleanSr = sanitizeBridgeSampleRate(sampleRate);
    postControlTask([this, cleanSr]() {
        wEngineSampleRate_ = cleanSr;
        if (wPendingEngineSampleRate_ == cleanSr) {
            wPendingEngineSampleRate_ = 0;
            if (!wPreferredPhysicalUnplugged_ && !wActiveVirtualId_.empty() && !wActivePhysicalId_.empty()) {
                if (!wGlobalModeRunning_ || wPreflight_.virtualSinkIsPostVolume) {
                    AudioDeviceManager::ensureSinkUnityVolume(wActiveVirtualId_);
                }
                transport_.start(wActiveVirtualId_, wActivePhysicalId_, wOutputTarget_);
                if (wGlobalModeRunning_ && !wPreflight_.virtualSinkIsPostVolume) {
                    devMgr_.startVolumeMirror(wActiveVirtualId_, wActivePhysicalId_);
                } else {
                    devMgr_.stopVolumeMirror();
                }
            }
            publishSnapshotFromWorker();
        } else if (wPendingEngineSampleRate_ != 0) {
            // Physical DAC changed again while STA was preparing the previous SR -> re-notify STA with latest target!
            publishSnapshotFromWorker();
        }
    });
}

// =============================================================================
// BACKGROUND MTA CONTROL WORKER THREAD (ZERO BLOCKING ON STA GUI THREAD!)
// =============================================================================

void AudioControlWorker::controlWorkerMain() {
    HRESULT hrRo = RoInitialize(RO_INIT_MULTITHREADED);

    // Run audio initialization strictly FIRST (FIFO guarantee: no early UI command can jump ahead!)
    if (!controlStop_.load(std::memory_order_acquire)) {
        workerInitializeAudio();
    }

    while (true) {
        std::function<void()> task;
        bool handleDevices = false;
        bool handleSessions = false;

        bool propDebounceDue = false;
        {
            std::unique_lock<std::mutex> lk(taskMu_);
            auto pred = [&]() {
                return controlStop_.load(std::memory_order_acquire) ||
                       !taskQueue_.empty() ||
                       inbox_->devicesDirty.load(std::memory_order_acquire) ||
                       inbox_->sessionsDirty.load(std::memory_order_acquire);
            };
            if (wPropDebouncePending_) {
                const auto nowW = std::chrono::steady_clock::now();
                if (nowW < wPropDebounceUntil_) {
                    taskCv_.wait_until(lk, wPropDebounceUntil_, pred);
                }
            } else {
                // Zero-wakeup idle sleep: every mutator of pred() holds taskMu_ before notify!
                taskCv_.wait(lk, pred);
            }

            if (controlStop_.load(std::memory_order_acquire)) break;

            if (!taskQueue_.empty()) {
                task = std::move(taskQueue_.front());
                taskQueue_.pop_front();
            } else {
                handleDevices = inbox_->devicesDirty.exchange(false, std::memory_order_acq_rel);
                handleSessions = inbox_->sessionsDirty.exchange(false, std::memory_order_acq_rel);
                if (wPropDebouncePending_ && std::chrono::steady_clock::now() >= wPropDebounceUntil_) {
                    propDebounceDue = true;
                    wPropDebouncePending_ = false;
                }
            }
        }

        if (task) {
            task();
            continue;
        }
        if (handleDevices) {
            std::vector<std::pair<std::wstring, int>> devBatch;
            {
                std::lock_guard<std::mutex> lk(inbox_->mu);
                devBatch.swap(inbox_->pendingDevEvents);
            }
            bool needRefreshNow = devBatch.empty(); // e.g., power resume sets devicesDirty directly
            bool relevantPropChanged = false;
            const auto now = std::chrono::steady_clock::now();
            for (const auto& ev : devBatch) {
                if (ev.second == 2 && now < wSuppressSelfDefaultUntil_) continue;
                if (ev.second == 2 && wGlobalModeRunning_ && ev.first == wActiveVirtualId_) continue;
                if (ev.second == 3) {
                    // Property change (mmsys.cpl 2.0<->7.1 / SR / SysFx): only react to active/preferred devices,
                    // coalesced over 200 ms so multi-key bursts trigger a single clean refresh!
                    const bool relevant =
                        (!wActiveVirtualId_.empty() && ev.first == wActiveVirtualId_) ||
                        (!wActivePhysicalId_.empty() && ev.first == wActivePhysicalId_) ||
                        (!wPreferredVirtualId_.empty() && ev.first == wPreferredVirtualId_) ||
                        (!wPreferredPhysicalId_.empty() && ev.first == wPreferredPhysicalId_);
                    if (relevant) {
                        relevantPropChanged = true;
                    }
                    continue;
                }
                needRefreshNow = true;
                break;
            }
            if (needRefreshNow) {
                wPropDebouncePending_ = false;
                propDebounceDue = false;
                workerRefreshEndpoints(true, false);
            } else if (relevantPropChanged) {
                wPropDebouncePending_ = true;
                wPropDebounceUntil_ = now + std::chrono::milliseconds(200);
            }
        }
        if (propDebounceDue) {
            workerRefreshEndpoints(true, false);
        }
        if (handleSessions) {
            std::vector<std::pair<uint32_t, std::wstring>> batch;
            {
                std::lock_guard<std::mutex> lk(inbox_->mu);
                batch.swap(inbox_->pendingNewSessions);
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

void AudioControlWorker::workerInitializeAudio() {
    wProbingDevices_ = true;
    publishSnapshotFromWorker();

    wEndpoints_ = AudioDeviceManager::enumerateRenderEndpoints();
    // Include DISABLED & UNPLUGGED virtual sinks so WAL recovery catches offline Voicemeeter/VB-Cable too!
    std::vector<std::wstring> allVirtualIds = AudioDeviceManager::enumerateAllVirtualSinkIds();
    for (const auto& ep : wEndpoints_) {
        if (ep.isVirtualSink) allVirtualIds.push_back(ep.id);
    }
    router_.initialize(allVirtualIds);
    if (controlStop_.load(std::memory_order_acquire)) return;

    workerRefreshEndpoints(true, false);
    if (controlStop_.load(std::memory_order_acquire)) return;

    // Automatically snapshot user's current default playback & microphone devices when no virtual sink is found,
    // so after VB-Cable installs (and hijacks Windows defaults), one click on "安装后刷新检测" restores them!
    if (!wPreflight_.hasVirtualSink && !wPreInstallSnap_.valid) {
        wPreInstallSnap_ = AudioDeviceManager::captureDefaultSnapshot();
    }

    wInstalledGames_ = ProcessSentinel::discoverInstalledGames();
    for (auto& g : wInstalledGames_) {
        g.autoRoute71 = containsExeIgnoreCase(wGameProfiles71_, g.exeName);
    }
    if (controlStop_.load(std::memory_order_acquire)) return;
    workerRefreshSessions();
    if (controlStop_.load(std::memory_order_acquire)) return;

    if (!wSmokeTestMode_) {
        if (wStartInGlobalMode_ && wPreflight_.hasVirtualSink && wPreflight_.virtualSinkPassesAudio) {
            workerSetGlobalSpatialMode(true, false);
        } else {
            workerAutoRouteMatchingSessions();
        }
    }
    if (controlStop_.load(std::memory_order_acquire)) return;

    // Bind shared_ptr<NotifyInbox> (NEVER raw `this`!) so late Audiosrv RPC callbacks after
    // stop()/Unregister* can NEVER UAF a destroyed AudioControlWorker!
    std::shared_ptr<NotifyInbox> inboxRef = inbox_;
    sentinel_.startSessionNotifications([inboxRef](uint32_t pid, const std::wstring& exe) {
        std::lock_guard<std::mutex> lk(inboxRef->mu);
        if (!inboxRef->alive) return;
        inboxRef->pendingNewSessions.emplace_back(pid, exe);
        if (inboxRef->taskMu) {
            std::lock_guard<std::mutex> tlk(*inboxRef->taskMu);
            inboxRef->sessionsDirty.store(true, std::memory_order_release);
        } else {
            inboxRef->sessionsDirty.store(true, std::memory_order_release);
        }
        if (inboxRef->taskCv) inboxRef->taskCv->notify_one();
    });

    devMgr_.startHotplugMonitor([inboxRef](const std::wstring& id, int ev) {
        std::lock_guard<std::mutex> lk(inboxRef->mu);
        if (!inboxRef->alive) return;
        inboxRef->pendingDevEvents.emplace_back(id, ev);
        if (inboxRef->taskMu) {
            std::lock_guard<std::mutex> tlk(*inboxRef->taskMu);
            inboxRef->devicesDirty.store(true, std::memory_order_release);
        } else {
            inboxRef->devicesDirty.store(true, std::memory_order_release);
        }
        if (inboxRef->taskCv) inboxRef->taskCv->notify_one();
    });

    wAudioInitialized_ = true;
    wProbingDevices_ = false;
    publishSnapshotFromWorker();
}

bool AudioControlWorker::workerRestoreGlobalDefaultFast() {
    if (!wGlobalModeRunning_) return true;

    wSuppressSelfDefaultUntil_ = std::chrono::steady_clock::now() + std::chrono::milliseconds(1500);
    const std::wstring restoreId = !wGlobalOrigConsoleId_.empty() ? wGlobalOrigConsoleId_ : wActivePhysicalId_;
    bool restored = false;
    if (!restoreId.empty()) {
        restored = AudioDeviceManager::setDefaultRenderEndpoint(restoreId);
    }
    if (!restored) {
        // Preferred DAC may have been unplugged: fall back to any active physical output!
        const auto eps = AudioDeviceManager::enumerateRenderEndpoints();
        const std::wstring fb = AudioDeviceManager::chooseBestPhysicalOutput(eps);
        if (!fb.empty()) {
            restored = AudioDeviceManager::setDefaultRenderEndpoint(fb);
        }
    }
    if (restored) {
        router_.setGlobalModeWatchdogState(false, L"", L"");
        wGlobalModeRunning_ = false;
    }
    return restored;
}

void AudioControlWorker::workerShutdownAudio() {
    const bool fastOs = fastOsShutdown_.load(std::memory_order_acquire);

    // Phase 0 (< 1 ms, BOTH paths): Immediately scrub tracked HKCU registry routes (zero COM, zero audio glitch)
    // AND wake WASAPI capture/render threads so Exclusive/Shared streams begin releasing in parallel!
    router_.scrubAllTrackedRegistryRoutesOnly();
    transport_.signalStop();

    bool globalRestoreOk = true;
    if (fastOs) {
        // OS Shutdown path: Restore Global Default Device + COM unroute live PIDs FIRST
        // (while SpatialStage at 0x380 runs ahead of Spotify at 0x280 & before CSRSS timeout!).
        globalRestoreOk = workerRestoreGlobalDefaultFast();
        router_.shutdown(globalRestoreOk);
        osRoutesRestored_.store(true, std::memory_order_release);
        if (osRestoredEvent_) SetEvent(static_cast<HANDLE>(osRestoredEvent_));

        // Best-effort secondary teardown (safe even if OS reaps process mid-way)
        transport_.stop();
        devMgr_.stopVolumeMirror();
        devMgr_.stopHotplugMonitor();
        sentinel_.stopSessionNotifications();
    } else {
        // Normal user exit path: Join WASAPI threads FIRST (~1-5 ms with interruptible waits)
        // so Exclusive Mode DAC lock is 100% released BEFORE Spotify/games switch back to physical DAC!
        transport_.stop();
        globalRestoreOk = workerRestoreGlobalDefaultFast();
        router_.shutdown(globalRestoreOk);
        osRoutesRestored_.store(true, std::memory_order_release);
        if (osRestoredEvent_) SetEvent(static_cast<HANDLE>(osRestoredEvent_));

        devMgr_.stopVolumeMirror();
        devMgr_.stopHotplugMonitor();
        sentinel_.stopSessionNotifications();
    }
}

void AudioControlWorker::workerRefreshEndpoints(bool restartBridgeIfChanged, bool probeAllVirtualSinks) {
    if (controlStop_.load(std::memory_order_acquire)) return;
    wProbingDevices_ = true;
    publishSnapshotFromWorker();

    const auto prevEndpoints = wEndpoints_;
    wEndpoints_ = AudioDeviceManager::enumerateRenderEndpoints();

    // Preserve cached loopback probe verification for unchanged (id, channels) when not forcing a full re-probe
    // (prevents live mmsys.cpl / hot-plug refreshes from injecting a 440 Hz probe tone during playback!).
    if (!probeAllVirtualSinks) {
        for (auto& ep : wEndpoints_) {
            if (!ep.isVirtualSink) continue;
            for (const auto& oldEp : prevEndpoints) {
                if (oldEp.id == ep.id && oldEp.channels == ep.channels &&
                    oldEp.loopbackProbed && oldEp.loopbackVerified) {
                    ep.loopbackProbed = true;
                    ep.loopbackVerified = true;
                    ep.loopbackIsPostVolume = oldEp.loopbackIsPostVolume;
                    break;
                }
            }
        }
    }

    // Keep AppRouter's knownVirtualSinkIds_ synced after onboarding/VB-Cable install or device enable!
    std::vector<std::wstring> discoveredVirtualIds = AudioDeviceManager::enumerateAllVirtualSinkIds();
    for (const auto& ep : wEndpoints_) {
        if (ep.isVirtualSink) discoveredVirtualIds.push_back(ep.id);
    }
    router_.mergeKnownVirtualSinks(discoveredVirtualIds);

    auto findById = [&](const std::wstring& id) -> AudioEndpointInfo* {
        for (auto& ep : wEndpoints_) {
            if (ep.id == id) return &ep;
        }
        return nullptr;
    };

    if (probeAllVirtualSinks) {
        for (auto& ep : wEndpoints_) {
            if (controlStop_.load(std::memory_order_acquire)) return;
            if (ep.isVirtualSink) {
                bool passes = false, postVol = false;
                if (!AudioDeviceManager::probeVirtualSinkLoopback(ep.id, &passes, &postVol, &controlStop_)) {
                    if (controlStop_.load(std::memory_order_acquire)) return;
                }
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
                    if (!AudioDeviceManager::probeVirtualSinkLoopback(ep->id, &passes, &postVol, &controlStop_)) {
                        if (controlStop_.load(std::memory_order_acquire)) return;
                    }
                    ep->loopbackProbed = true;
                    ep->loopbackVerified = passes;
                    ep->loopbackIsPostVolume = postVol;
                }
                virtHealthy = ep->loopbackVerified;
            }
        }
    }
    if (controlStop_.load(std::memory_order_acquire)) return;
    if (!virtHealthy && !probeAllVirtualSinks) {
        std::wstring chosen = AudioDeviceManager::chooseBestVirtualSink(wEndpoints_, &controlStop_);
        if (controlStop_.load(std::memory_order_acquire)) return;
        if (!chosen.empty()) {
            const auto* chosenEp = findById(chosen);
            const bool chosenVerified = (chosenEp && chosenEp->loopbackVerified);
            if (chosenVerified || nextVirt.empty() || !findById(nextVirt)) {
                nextVirt = chosen;
                wPreferredVirtualId_ = chosen;
            }
        }
    }
    if (controlStop_.load(std::memory_order_acquire)) return;

    // Resolve Physical Output (hot-plug lock!)
    std::wstring nextPhys = wPreferredPhysicalId_;
    wPreferredPhysicalUnplugged_ = false;
    if (!nextPhys.empty()) {
        const auto* ep = findById(nextPhys);
        if (!ep || ep->isVirtualSink) {
            if (!wActivePhysicalId_.empty() && wActivePhysicalId_ == nextPhys) {
                wPreferredPhysicalUnplugged_ = true;
                if (wGlobalModeRunning_) workerSetGlobalSpatialMode(false, true);
                transport_.pauseForUnplug();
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

    const auto* nextVirtEp = findById(nextVirt);
    const auto* nextPhysEp = findById(nextPhys);
    const int nextVirtCh = nextVirtEp ? nextVirtEp->channels : 0;
    const int nextPhysCh = nextPhysEp ? nextPhysEp->channels : 0;
    const int nextPhysSr = nextPhysEp ? nextPhysEp->sampleRate : 0;
    const int targetEngineSr = sanitizeBridgeSampleRate(nextPhysSr > 0 ? nextPhysSr : wEngineSampleRate_);

    // Compare strictly against previously enumerated (id, channels, sampleRate) — NEVER telemetry fallbacks —
    // so live 2.0 <-> 7.1 or DAC format changes cleanly rebuild spscRing_/bridge without infinite restart loops!
    const bool formatChanged =
        (wActiveVirtualCh_ != 0 && nextVirtCh != wActiveVirtualCh_) ||
        (wActivePhysicalCh_ != 0 && nextPhysCh != wActivePhysicalCh_) ||
        (wActivePhysicalSr_ != 0 && nextPhysSr != wActivePhysicalSr_) ||
        (targetEngineSr != wEngineSampleRate_);
    const bool changed = (nextVirt != wActiveVirtualId_) || (nextPhys != wActivePhysicalId_) ||
                         formatChanged || (!transport_.isRunning() && wPendingEngineSampleRate_ == 0);
    if (controlStop_.load(std::memory_order_acquire)) return;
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
        wActiveVirtualCh_ = nextVirtCh;
        wActivePhysicalCh_ = nextPhysCh;
        wActivePhysicalSr_ = nextPhysSr;

        if (targetEngineSr != wEngineSampleRate_) {
            // STA-owned sample-rate handshake: synchronously join WASAPI RT threads BEFORE requesting
            // STA engine_.prepare(targetEngineSr) -> ZERO cross-thread UAF or concurrent prepare()!
            transport_.stop();
            wPendingEngineSampleRate_ = targetEngineSr;
            {
                std::lock_guard<std::mutex> lk(prefSyncMu_);
                pendingPrefSync_.preferredVirtualId = wPreferredVirtualId_;
                pendingPrefSync_.preferredPhysicalId = wPreferredPhysicalId_;
                pendingPrefSync_.globalMode = wAudioInitialized_ ? wGlobalModeRunning_ : wStartInGlobalMode_;
                pendingPrefSync_.lastPhysicalSampleRate = targetEngineSr;
                if (forceHp) pendingPrefSync_.forceHeadphones = true;
                prefSyncDirty_ = true;
            }
            wProbingDevices_ = false;
            publishSnapshotFromWorker();
            return;
        }

        wPendingEngineSampleRate_ = 0;
        if (!wGlobalModeRunning_ || wPreflight_.virtualSinkIsPostVolume) {
            AudioDeviceManager::ensureSinkUnityVolume(wActiveVirtualId_);
        }
        transport_.start(wActiveVirtualId_, wActivePhysicalId_, wOutputTarget_);
        if (wGlobalModeRunning_ && !wPreflight_.virtualSinkIsPostVolume) {
            devMgr_.startVolumeMirror(wActiveVirtualId_, wActivePhysicalId_);
        } else {
            devMgr_.stopVolumeMirror();
        }
    }

    {
        std::lock_guard<std::mutex> lk(prefSyncMu_);
        pendingPrefSync_.preferredVirtualId = wPreferredVirtualId_;
        pendingPrefSync_.preferredPhysicalId = wPreferredPhysicalId_;
        pendingPrefSync_.globalMode = wAudioInitialized_ ? wGlobalModeRunning_ : wStartInGlobalMode_;
        if (targetEngineSr > 0) pendingPrefSync_.lastPhysicalSampleRate = targetEngineSr;
        if (forceHp) pendingPrefSync_.forceHeadphones = true;
        prefSyncDirty_ = true;
    }

    wProbingDevices_ = false;
    publishSnapshotFromWorker();
}

void AudioControlWorker::workerRecordManualUnroute(const std::wstring& exeName,
                                                   const std::vector<uint32_t>& hintPids) {
    if (exeName.empty()) return;
    std::vector<uint32_t> livePids = AppRouter::findLivePidsByExeName(exeName);
    if (livePids.empty()) {
        // Process already exited — do not leave stale suppression behind!
        wManualUnroutedExes_.erase(toLowerWideCopy(exeName));
        return;
    }
    mergeUniquePids(livePids, hintPids);
    wManualUnroutedExes_[toLowerWideCopy(exeName)] = std::move(livePids);
}

void AudioControlWorker::workerClearManualUnroute(const std::wstring& exeName) {
    if (exeName.empty()) return;
    wManualUnroutedExes_.erase(toLowerWideCopy(exeName));
}

bool AudioControlWorker::workerIsManuallyUnroutedInstance(const std::wstring& exeName,
                                                          const std::vector<uint32_t>& candidatePids) {
    if (exeName.empty() || wManualUnroutedExes_.empty()) return false;
    const std::wstring key = toLowerWideCopy(exeName);
    auto it = wManualUnroutedExes_.find(key);
    if (it == wManualUnroutedExes_.end()) return false;

    if (pidsOverlap(it->second, candidatePids)) {
        mergeUniquePids(it->second, candidatePids);
        return true;
    }
    // Check live OS PIDs (Toolhelp32 snapshot, zero OpenProcess) to distinguish a sibling worker PID
    // of the still-running instance from a brand-new relaunch after exit!
    const std::vector<uint32_t> livePids = AppRouter::findLivePidsByExeName(exeName);
    if (pidsOverlap(it->second, livePids)) {
        mergeUniquePids(it->second, livePids);
        mergeUniquePids(it->second, candidatePids);
        return true;
    }
    wManualUnroutedExes_.erase(it);
    return false;
}

void AudioControlWorker::workerPruneManualUnroutedExes() {
    if (wManualUnroutedExes_.empty()) return;
    for (auto it = wManualUnroutedExes_.begin(); it != wManualUnroutedExes_.end(); ) {
        bool stillAlive = false;
        for (const auto& s : wSessions_) {
            if (_wcsicmp(s.exeName.c_str(), it->first.c_str()) == 0 && pidsOverlap(it->second, s.allPids)) {
                mergeUniquePids(it->second, s.allPids);
                stillAlive = true;
                break;
            }
        }
        if (!stillAlive) {
            const std::vector<uint32_t> livePids = AppRouter::findLivePidsByExeName(it->first);
            if (pidsOverlap(it->second, livePids)) {
                mergeUniquePids(it->second, livePids);
                stillAlive = true;
            }
        }
        if (!stillAlive) it = wManualUnroutedExes_.erase(it);
        else             ++it;
    }
}

void AudioControlWorker::workerRefreshSessions(bool suppressAllGame71AsManual) {
    wSessions_ = sentinel_.enumerateSessions(wActiveVirtualId_, wGameProfiles71_);
    workerPruneManualUnroutedExes();

    if (!wGlobalModeRunning_ && !wActiveVirtualId_.empty()) {
        struct MissedAutoRouteItem {
            size_t sessionIdx = 0;
            std::vector<uint32_t> unroutedPids;
            bool isGame71 = false;
        };
        std::vector<MissedAutoRouteItem> missedItems;
        std::vector<size_t> suppressGame71Indices;
        {
            AppRouter::PolicyScope policyScope(router_);
            for (size_t i = 0; i < wSessions_.size(); ++i) {
                auto& s = wSessions_[i];
                bool anyPersisted = false;
                std::vector<uint32_t> unroutedPids;
                for (uint32_t pid : s.allPids) {
                    if (policyScope.isProcessRoutedTo(pid, wActiveVirtualId_)) {
                        anyPersisted = true;
                    } else if (pid != 0) {
                        unroutedPids.push_back(pid);
                    }
                }
                s.isRoutedToVirtual = anyPersisted;

                const bool inGame71 = containsExeIgnoreCase(wGameProfiles71_, s.exeName);
                if (suppressAllGame71AsManual) {
                    if (inGame71) suppressGame71Indices.push_back(i);
                    continue;
                }
                if (!unroutedPids.empty() && !s.isVoiceExcluded && router_.isPolicyFactoryReady()) {
                    const bool isAutoApp = containsExeIgnoreCase(wAutoRouteApps_, s.exeName);
                    const bool isGame71  = inGame71 && !workerIsManuallyUnroutedInstance(s.exeName, s.allPids);
                    if (isAutoApp || isGame71) {
                        missedItems.push_back({ i, std::move(unroutedPids), isGame71 });
                    }
                }
            }
        }
        if (suppressAllGame71AsManual) {
            for (size_t idx : suppressGame71Indices) {
                auto& s = wSessions_[idx];
                if (s.isRoutedToVirtual) {
                    router_.unrouteProcessGroup(s.allPids, s.exeName);
                    s.isRoutedToVirtual = false;
                }
                workerRecordManualUnroute(s.exeName, s.allPids);
            }
        } else if (!missedItems.empty()) {
            // Safety net: idempotently route newly launched apps or sibling PIDs that missed OnSessionCreated.
            for (const auto& item : missedItems) {
                auto& s = wSessions_[item.sessionIdx];
                if (router_.routeProcessGroup(item.unroutedPids, s.exeName, wActiveVirtualId_, item.isGame71)) {
                    s.isRoutedToVirtual = true;
                }
            }
        }
    } else {
        for (auto& s : wSessions_) {
            s.isRoutedToVirtual = false;
        }
    }
    sessionPollQueued_.store(false, std::memory_order_release);
    publishSnapshotFromWorker();
}

void AudioControlWorker::workerPinExcludedAppsForGlobalMode() {
    if (!wGlobalModeRunning_ || wActivePhysicalId_.empty()) return;
    for (const auto& s : wSessions_) {
        if (s.isVoiceExcluded) {
            router_.routeProcessGroup(s.allPids, s.exeName, wActivePhysicalId_, false);
        }
    }
}

void AudioControlWorker::workerAutoRouteMatchingSessions() {
    if (wActiveVirtualId_.empty() || wGlobalModeRunning_) return;
    for (const auto& s : wSessions_) {
        if (s.isVoiceExcluded) continue;
        const bool isAutoApp = containsExeIgnoreCase(wAutoRouteApps_, s.exeName);
        const bool isGame71  = containsExeIgnoreCase(wGameProfiles71_, s.exeName);
        // Always route/adopt matching sessions even if s.isRoutedToVirtual is already true!
        // Ensures pre-routed apps (e.g. Spotify surviving a prior crash) & all sibling PIDs are
        // unconditionally registered in router_.routed_ / routedExeHistory_ / SHM / WAL so exit restores them!
        if (isAutoApp || isGame71) {
            router_.routeProcessGroup(s.allPids, s.exeName, wActiveVirtualId_, isGame71);
        }
    }
    workerRefreshSessions();
}

void AudioControlWorker::workerHandleNewSession(uint32_t pid, const std::wstring& exeHint) {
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
    const bool isAutoApp = containsExeIgnoreCase(wAutoRouteApps_, exeName);
    const bool isGame71  = containsExeIgnoreCase(wGameProfiles71_, exeName) &&
                           !workerIsManuallyUnroutedInstance(exeName, {pid});
    if (isAutoApp || isGame71) {
        bool wasAlreadyRouted = false;
        const bool routedOk = router_.routeProcess(pid, exeName, wActiveVirtualId_, isGame71, &wasAlreadyRouted);
        if (routedOk && isGame71 && !wasAlreadyRouted) {
            enqueueOsdFromWorker(L"游戏 7.1 通道已自动接入",
                                 exeName + L"  ·  原生多声道零延迟直通", true, /*greenAccent=*/true);
        }
    }
}

bool AudioControlWorker::workerSetGlobalSpatialMode(bool enable, bool showOsd) {
    if (enable) {
        if (!wActiveVirtualId_.empty() && !wPreflight_.virtualSinkPassesAudio) {
            bool passes = (transport_.isRunning() &&
                           meters_.inRmsDb.load(std::memory_order_relaxed) > -72.0f);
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
            pendingPrefSync_.preferredVirtualId = wPreferredVirtualId_;
            pendingPrefSync_.preferredPhysicalId = wPreferredPhysicalId_;
            pendingPrefSync_.globalMode = true;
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
            pendingPrefSync_.preferredVirtualId = wPreferredVirtualId_;
            pendingPrefSync_.preferredPhysicalId = wPreferredPhysicalId_;
            pendingPrefSync_.globalMode = false;
            prefSyncDirty_ = true;
        }
        workerRefreshSessions();
        if (showOsd) {
            enqueueOsdFromWorker(L"全局空间环绕已关闭", L"已还原系统默认音频输出设备", false);
        }
        return true;
    }
}

}  // namespace spatial
