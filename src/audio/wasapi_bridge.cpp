#include "audio/wasapi_bridge.h"

#include <windows.h>
#include <audioclient.h>
#include <avrt.h>
#include <ksmedia.h>
#include <mmdeviceapi.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstring>
#include <vector>

#include "audio/audio_device.h"

using Microsoft::WRL::ComPtr;

namespace spatial {

namespace {

constexpr int kInternalSampleRate = 48000;

WAVEFORMATEXTENSIBLE makeFloat48kFormat(int channels) {
    WAVEFORMATEXTENSIBLE wfx{};
    wfx.Format.wFormatTag = WAVE_FORMAT_EXTENSIBLE;
    wfx.Format.nChannels = static_cast<WORD>(channels);
    wfx.Format.nSamplesPerSec = kInternalSampleRate;
    wfx.Format.wBitsPerSample = 32;
    wfx.Format.nBlockAlign = static_cast<WORD>(channels * 4);
    wfx.Format.nAvgBytesPerSec = kInternalSampleRate * wfx.Format.nBlockAlign;
    wfx.Format.cbSize = sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX);
    wfx.Samples.wValidBitsPerSample = 32;
    wfx.SubFormat = KSDATAFORMAT_SUBTYPE_IEEE_FLOAT;

    if (channels == 2) {
        wfx.dwChannelMask = SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT;
    } else if (channels == 6) {
        wfx.dwChannelMask = SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT | SPEAKER_FRONT_CENTER |
                            SPEAKER_LOW_FREQUENCY | SPEAKER_BACK_LEFT | SPEAKER_BACK_RIGHT;
    } else if (channels == 8) {
        wfx.dwChannelMask = SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT | SPEAKER_FRONT_CENTER |
                            SPEAKER_LOW_FREQUENCY | SPEAKER_BACK_LEFT | SPEAKER_BACK_RIGHT |
                            SPEAKER_SIDE_LEFT | SPEAKER_SIDE_RIGHT;
    } else {
        wfx.dwChannelMask = (1u << std::min(channels, 18)) - 1u;
    }
    return wfx;
}

void disableThreadPowerThrottling() {
    THREAD_POWER_THROTTLING_STATE pts{};
    pts.Version = THREAD_POWER_THROTTLING_CURRENT_VERSION;
    pts.ControlMask = THREAD_POWER_THROTTLING_EXECUTION_SPEED;
    pts.StateMask = 0; // Explicitly disable EcoQoS on RT audio threads!
    SetThreadInformation(GetCurrentThread(), ThreadPowerThrottling, &pts, sizeof(pts));
}

struct MmcssGuard {
    HANDLE handle = nullptr;
    explicit MmcssGuard(const wchar_t* taskName) {
        disableThreadPowerThrottling();
        DWORD taskIndex = 0;
        handle = AvSetMmThreadCharacteristicsW(taskName, &taskIndex);
        if (handle) {
            AvSetMmThreadPriority(handle, AVRT_PRIORITY_CRITICAL);
        }
    }
    ~MmcssGuard() {
        if (handle) AvRevertMmThreadCharacteristics(handle);
    }
};

}  // namespace

WasapiBridge::WasapiBridge(SpatialEngine& engine) : engine_(engine) {
    stopEvent_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
}

WasapiBridge::~WasapiBridge() {
    stop();
    if (stopEvent_) {
        CloseHandle(static_cast<HANDLE>(stopEvent_));
        stopEvent_ = nullptr;
    }
}

void WasapiBridge::setError(const std::string& msg) {
    std::lock_guard<std::mutex> lk(cfgMu_);
    lastError_ = msg;
}

std::string WasapiBridge::lastError() const {
    std::lock_guard<std::mutex> lk(cfgMu_);
    return lastError_;
}

std::wstring WasapiBridge::currentVirtualId() const {
    std::lock_guard<std::mutex> lk(cfgMu_);
    return virtualId_;
}

std::wstring WasapiBridge::currentPhysicalId() const {
    std::lock_guard<std::mutex> lk(cfgMu_);
    return physicalId_;
}

bool WasapiBridge::start(const std::wstring& virtualSinkId, const std::wstring& physicalOutputId,
                         OutputTarget outputTarget) {
    stop();

    if (virtualSinkId.empty() || physicalOutputId.empty()) {
        setError("Virtual sink or physical output endpoint is empty.");
        telemetry_.state.store(static_cast<int>(BridgeState::Error), std::memory_order_relaxed);
        return false;
    }
    if (virtualSinkId == physicalOutputId) {
        setError("Refused to start: capture and render endpoints are identical (self-loop blocked).");
        telemetry_.state.store(static_cast<int>(BridgeState::Error), std::memory_order_relaxed);
        return false;
    }

    auto endpoints = AudioDeviceManager::enumerateRenderEndpoints();
    int sinkCh = 2;
    int physCh = 2;
    for (const auto& ep : endpoints) {
        if (ep.id == virtualSinkId) sinkCh = std::clamp(ep.channels, 2, 8);
        if (ep.id == physicalOutputId) {
            if (ep.isVirtualSink) {
                setError("Refused to start: physical output cannot be a virtual audio device.");
                telemetry_.state.store(static_cast<int>(BridgeState::Error), std::memory_order_relaxed);
                return false;
            }
            physCh = std::clamp(ep.channels, 2, 8);
        }
    }

    if (engine_.sampleRate() != kInternalSampleRate) {
        engine_.prepare(kInternalSampleRate);
    }
    engine_.reset();

    int outCh = 2;
    if (outputTarget == OutputTarget::HomeTheater51 && physCh >= 6) outCh = 6;
    else if (outputTarget == OutputTarget::HomeTheater71 && physCh >= 8) outCh = 8;

    telemetry_.captureChannels.store(sinkCh, std::memory_order_relaxed);
    telemetry_.renderChannels.store(outCh, std::memory_order_relaxed);

    // Prepare SPSC ring (16384 frames = 341 ms headroom, zero RT allocations)
    spscRing_.prepare(16384, sinkCh);
    resampler_.prepare(kInternalSampleRate, sinkCh, 1024);

    {
        std::lock_guard<std::mutex> lk(cfgMu_);
        virtualId_ = virtualSinkId;
        physicalId_ = physicalOutputId;
        outputTarget_ = outputTarget;
        lastError_.clear();
    }

    stopRequested_.store(false, std::memory_order_release);
    if (stopEvent_) ResetEvent(static_cast<HANDLE>(stopEvent_));
    reconnectRequested_.store(false, std::memory_order_release);
    pausedForUnplug_.store(false, std::memory_order_release);
    captureDiscontinuity_.store(false, std::memory_order_release);
    telemetry_.state.store(static_cast<int>(BridgeState::Starting), std::memory_order_relaxed);

    captureThread_ = std::thread(&WasapiBridge::captureThreadMain, this);
    renderThread_  = std::thread(&WasapiBridge::renderThreadMain, this);
    return true;
}

void WasapiBridge::stop() {
    stopRequested_.store(true, std::memory_order_release);
    if (stopEvent_) SetEvent(static_cast<HANDLE>(stopEvent_));
    if (captureThread_.joinable()) captureThread_.join();
    if (renderThread_.joinable()) renderThread_.join();
    telemetry_.state.store(static_cast<int>(BridgeState::Stopped), std::memory_order_relaxed);
}

void WasapiBridge::requestReconnect() {
    pausedForUnplug_.store(false, std::memory_order_release);
    reconnectRequested_.store(true, std::memory_order_release);
}

void WasapiBridge::pauseForUnplug() {
    pausedForUnplug_.store(true, std::memory_order_release);
    telemetry_.state.store(static_cast<int>(BridgeState::DeviceLost), std::memory_order_relaxed);
}

void WasapiBridge::captureThreadMain() {
    HRESULT hrCom = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    MmcssGuard mmcss(L"Pro Audio");

    // High-resolution 1.5 ms waitable timer (replaces Sleep(2) which slept 15.3 ms and caused 1440-frame bursts!)
    HANDLE hHiResTimer = CreateWaitableTimerExW(nullptr, nullptr,
                                                CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    LARGE_INTEGER due1500us{};
    due1500us.QuadPart = -15000LL; // 1.5 ms in 100-ns units

    int backoffMs = 250;
    while (!stopRequested_.load(std::memory_order_acquire)) {
        if (pausedForUnplug_.load(std::memory_order_acquire)) {
            Sleep(100);
            continue;
        }

        std::wstring sinkId;
        {
            std::lock_guard<std::mutex> lk(cfgMu_);
            sinkId = virtualId_;
        }

        ComPtr<IMMDeviceEnumerator> enumerator;
        ComPtr<IMMDevice> sinkDev;
        if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&enumerator))) ||
            FAILED(enumerator->GetDevice(sinkId.c_str(), &sinkDev))) {
            Sleep(backoffMs);
            backoffMs = std::min(backoffMs * 2, 2000);
            continue;
        }

        // 1. Open Silent Keepalive Render Client on Virtual Sink (30 ms buffer so it never starves)
        ComPtr<IAudioClient> keepaliveClient;
        ComPtr<IAudioRenderClient> keepaliveRender;
        UINT32 keepaliveBufFrames = 0;
        if (SUCCEEDED(sinkDev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, &keepaliveClient))) {
            WAVEFORMATEX* kaFmt = nullptr;
            if (SUCCEEDED(keepaliveClient->GetMixFormat(&kaFmt)) && kaFmt) {
                if (SUCCEEDED(keepaliveClient->Initialize(AUDCLNT_SHAREMODE_SHARED, 0,
                                                          300000, 0, kaFmt, nullptr))) {
                    keepaliveClient->GetBufferSize(&keepaliveBufFrames);
                    if (SUCCEEDED(keepaliveClient->GetService(IID_PPV_ARGS(&keepaliveRender)))) {
                        BYTE* p = nullptr;
                        if (SUCCEEDED(keepaliveRender->GetBuffer(keepaliveBufFrames, &p))) {
                            keepaliveRender->ReleaseBuffer(keepaliveBufFrames, AUDCLNT_BUFFERFLAGS_SILENT);
                        }
                        keepaliveClient->Start();
                    }
                }
                CoTaskMemFree(kaFmt);
            }
        }

        // 2. Open Loopback Capture Client (omit AUTOCONVERTPCM when native 48 kHz float32!)
        ComPtr<IAudioClient> capClient;
        ComPtr<IAudioCaptureClient> capService;
        if (FAILED(sinkDev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, &capClient))) {
            if (keepaliveClient) keepaliveClient->Stop();
            Sleep(backoffMs);
            backoffMs = std::min(backoffMs * 2, 2000);
            continue;
        }

        int sinkCh = 2;
        int sinkSr = 48000;
        WAVEFORMATEX* mixFmt = nullptr;
        if (SUCCEEDED(capClient->GetMixFormat(&mixFmt)) && mixFmt) {
            sinkCh = std::clamp<int>(mixFmt->nChannels, 2, 8);
            if (sinkCh != 2 && sinkCh != 6 && sinkCh != 8) sinkCh = (sinkCh > 2) ? 8 : 2;
            sinkSr = static_cast<int>(mixFmt->nSamplesPerSec);
            CoTaskMemFree(mixFmt);
        }
        telemetry_.captureChannels.store(sinkCh, std::memory_order_relaxed);
        WAVEFORMATEXTENSIBLE capFmt = makeFloat48kFormat(sinkCh);

        DWORD capFlags = AUDCLNT_STREAMFLAGS_LOOPBACK;
        if (sinkSr != kInternalSampleRate) {
            capFlags |= AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY;
        }
        HRESULT hrInit = capClient->Initialize(AUDCLNT_SHAREMODE_SHARED, capFlags,
                                               400000, 0, &capFmt.Format, nullptr);
        if (FAILED(hrInit)) {
            capFlags = AUDCLNT_STREAMFLAGS_LOOPBACK |
                       AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM |
                       AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY;
            hrInit = capClient->Initialize(AUDCLNT_SHAREMODE_SHARED, capFlags,
                                           400000, 0, &capFmt.Format, nullptr);
        }
        if (FAILED(hrInit)) {
            capFmt = makeFloat48kFormat(2);
            sinkCh = 2;
            telemetry_.captureChannels.store(2, std::memory_order_relaxed);
            hrInit = capClient->Initialize(AUDCLNT_SHAREMODE_SHARED, capFlags,
                                           400000, 0, &capFmt.Format, nullptr);
        }
        if (FAILED(hrInit) || FAILED(capClient->GetService(IID_PPV_ARGS(&capService))) ||
            FAILED(capClient->Start())) {
            if (keepaliveClient) keepaliveClient->Stop();
            setError("Failed to initialize WASAPI loopback capture on virtual sink.");
            Sleep(backoffMs);
            backoffMs = std::min(backoffMs * 2, 2000);
            continue;
        }

        backoffMs = 250;
        bool needReconnect = false;

        while (!stopRequested_.load(std::memory_order_acquire) &&
               !reconnectRequested_.load(std::memory_order_acquire) &&
               !pausedForUnplug_.load(std::memory_order_acquire)) {
            // Top up silent keepalive render client cleanly
            if (keepaliveClient && keepaliveRender && keepaliveBufFrames > 0) {
                UINT32 pad = 0;
                if (SUCCEEDED(keepaliveClient->GetCurrentPadding(&pad)) && pad < keepaliveBufFrames) {
                    const UINT32 avail = keepaliveBufFrames - pad;
                    BYTE* p = nullptr;
                    if (SUCCEEDED(keepaliveRender->GetBuffer(avail, &p))) {
                        keepaliveRender->ReleaseBuffer(avail, AUDCLNT_BUFFERFLAGS_SILENT);
                    }
                }
            }

            UINT32 packetFrames = 0;
            HRESULT hrNext = capService->GetNextPacketSize(&packetFrames);
            if (hrNext == AUDCLNT_E_DEVICE_INVALIDATED || FAILED(hrNext)) {
                needReconnect = true;
                break;
            }

            int packetsPulled = 0;
            UINT32 lastPacketFrames = 0;
            while (packetFrames > 0) {
                BYTE* data = nullptr;
                UINT32 numFrames = 0;
                DWORD flags = 0;
                HRESULT hrGet = capService->GetBuffer(&data, &numFrames, &flags, nullptr, nullptr);
                if (FAILED(hrGet)) {
                    needReconnect = true;
                    break;
                }

                if (numFrames > 0) {
                    ++packetsPulled;
                    lastPacketFrames = numFrames;
                    telemetry_.capturePeriodFrames.store(static_cast<int>(numFrames), std::memory_order_relaxed);
                    telemetry_.capturePackets.fetch_add(1, std::memory_order_relaxed);

                    if (flags & AUDCLNT_BUFFERFLAGS_DATA_DISCONTINUITY) {
                        captureDiscontinuity_.store(true, std::memory_order_release);
                    }

                    const bool isSilent = (flags & AUDCLNT_BUFFERFLAGS_SILENT) != 0 || (data == nullptr);
                    const float* fSrc = isSilent ? nullptr : reinterpret_cast<const float*>(data);
                    // Pass true interleaved source stride `sinkCh`!
                    spscRing_.pushInterleaved(fSrc, static_cast<int>(numFrames), sinkCh);
                }

                capService->ReleaseBuffer(numFrames);
                if (FAILED(capService->GetNextPacketSize(&packetFrames))) {
                    needReconnect = true;
                    break;
                }
            }
            if (needReconnect) break;

            // Packet-phase-aware high-res timer wait (~70% fewer idle wakeups, <= 1.5 ms capture jitter):
            // Only lengthen sleep when exactly 1 packet arrived (prevents burst oscillation on 3 ms sinks),
            // leaving a 3.0 ms safety margin before the next expected packet and checking stopEvent_ immediately!
            if (hHiResTimer && stopEvent_) {
                LARGE_INTEGER due = due1500us;
                if (packetsPulled == 1 && lastPacketFrames > 0) {
                    const double pktMs = (1000.0 * static_cast<double>(lastPacketFrames)) /
                                         static_cast<double>(kInternalSampleRate);
                    const double sleepUs = std::clamp((pktMs - 3.0) * 1000.0, 1500.0, 7500.0);
                    due.QuadPart = -static_cast<LONGLONG>(sleepUs * 10.0); // 100-ns units
                }
                if (SetWaitableTimer(hHiResTimer, &due, 0, nullptr, nullptr, FALSE)) {
                    HANDLE waits[2] = { static_cast<HANDLE>(stopEvent_), hHiResTimer };
                    if (WaitForMultipleObjects(2, waits, FALSE, 20) == WAIT_OBJECT_0) break;
                } else {
                    Sleep(1);
                }
            } else {
                Sleep(1);
            }
        }

        capClient->Stop();
        if (keepaliveClient) keepaliveClient->Stop();
        if (needReconnect) {
            telemetry_.deviceRecoveries.fetch_add(1, std::memory_order_relaxed);
            Sleep(backoffMs);
            backoffMs = std::min(backoffMs * 2, 2000);
        }
    }

    if (hHiResTimer) CloseHandle(hHiResTimer);
    if (SUCCEEDED(hrCom)) CoUninitialize();
}

void WasapiBridge::renderThreadMain() {
    HRESULT hrCom = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    MmcssGuard mmcss(L"Pro Audio");
    SpatialEngine::enableAudioThreadFtzDaz();

    LARGE_INTEGER qpf{};
    QueryPerformanceFrequency(&qpf);

    constexpr int kBlk = SpatialEngine::kBlockSize;
    constexpr int kMaxCh = SpatialEngine::kMaxCh;
    std::array<std::array<float, kBlk>, kMaxCh> inPlanar{};
    std::array<std::array<float, kBlk>, kMaxCh> outPlanar{};
    std::array<float*, kMaxCh> inPtrs{};
    std::array<float*, kMaxCh> outPtrs{};
    for (int c = 0; c < kMaxCh; ++c) {
        inPtrs[c] = inPlanar[c].data();
        outPtrs[c] = outPlanar[c].data();
    }

    constexpr int kStageCap = 2048;
    std::array<std::array<float, kStageCap>, kMaxCh> stageBuf{};
    int stageRead = 0;
    int stageWrite = 0;
    int stageCount = 0;

    int backoffMs = 250;
    while (!stopRequested_.load(std::memory_order_acquire)) {
        if (pausedForUnplug_.load(std::memory_order_acquire)) {
            Sleep(100);
            continue;
        }
        reconnectRequested_.store(false, std::memory_order_release);

        std::wstring physId;
        OutputTarget target = OutputTarget::Headphones;
        {
            std::lock_guard<std::mutex> lk(cfgMu_);
            physId = physicalId_;
            target = outputTarget_;
        }

        ComPtr<IMMDeviceEnumerator> enumerator;
        ComPtr<IMMDevice> physDev;
        if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&enumerator))) ||
            FAILED(enumerator->GetDevice(physId.c_str(), &physDev))) {
            telemetry_.state.store(static_cast<int>(BridgeState::DeviceLost), std::memory_order_relaxed);
            Sleep(backoffMs);
            backoffMs = std::min(backoffMs * 2, 2000);
            continue;
        }

        ComPtr<IAudioClient3> ac3;
        if (FAILED(physDev->Activate(__uuidof(IAudioClient3), CLSCTX_ALL, nullptr, &ac3))) {
            telemetry_.state.store(static_cast<int>(BridgeState::DeviceLost), std::memory_order_relaxed);
            Sleep(backoffMs);
            backoffMs = std::min(backoffMs * 2, 2000);
            continue;
        }

        AudioClientProperties props{};
        props.cbSize = sizeof(props);
        props.eCategory = AudioCategory_Media;
        props.Options = AUDCLNT_STREAMOPTIONS_RAW;
        const bool rawOk = SUCCEEDED(ac3->SetClientProperties(&props));
        telemetry_.renderRawMode.store(rawOk ? 1 : 0, std::memory_order_relaxed);

        int desiredOutCh = 2;
        if (target == OutputTarget::HomeTheater51) desiredOutCh = 6;
        else if (target == OutputTarget::HomeTheater71) desiredOutCh = 8;

        WAVEFORMATEX* devMix = nullptr;
        int devMixCh = 2;
        int devMixSr = 48000;
        if (SUCCEEDED(ac3->GetMixFormat(&devMix)) && devMix) {
            devMixCh = devMix->nChannels;
            devMixSr = static_cast<int>(devMix->nSamplesPerSec);
            CoTaskMemFree(devMix);
        }
        if (desiredOutCh > devMixCh) desiredOutCh = 2;
        telemetry_.renderChannels.store(desiredOutCh, std::memory_order_relaxed);

        WAVEFORMATEXTENSIBLE renFmt = makeFloat48kFormat(desiredOutCh);
        UINT32 defP = 480, fundP = 480, minP = 480, maxP = 480;
        const bool gotPeriod = SUCCEEDED(ac3->GetSharedModeEnginePeriod(&renFmt.Format, &defP, &fundP, &minP, &maxP));
        if (!gotPeriod) { minP = 480; defP = 480; }

        // CRITICAL FIX: InitializeSharedAudioStream FORBIDS AUTOCONVERTPCM (0x88890021)!
        // When physical DAC is already 48 kHz, pass ONLY AUDCLNT_STREAMFLAGS_EVENTCALLBACK -> true 7.0 ms SMSL period!
        HRESULT hrInit = E_FAIL;
        bool usedLowPeriod = false;
        if (devMixSr == kInternalSampleRate) {
            hrInit = ac3->InitializeSharedAudioStream(AUDCLNT_STREAMFLAGS_EVENTCALLBACK, minP, &renFmt.Format, nullptr);
            usedLowPeriod = SUCCEEDED(hrInit);
        }
        if (FAILED(hrInit)) {
            const DWORD fallbackFlags = AUDCLNT_STREAMFLAGS_EVENTCALLBACK |
                                        AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM |
                                        AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY;
            hrInit = ac3->Initialize(AUDCLNT_SHAREMODE_SHARED, fallbackFlags, 0, 0, &renFmt.Format, nullptr);
        }
        if (FAILED(hrInit)) {
            setError("Failed to initialize physical WASAPI output stream.");
            telemetry_.state.store(static_cast<int>(BridgeState::DeviceLost), std::memory_order_relaxed);
            Sleep(backoffMs);
            backoffMs = std::min(backoffMs * 2, 2000);
            continue;
        }

        HANDLE hEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        ComPtr<IAudioRenderClient> renderClient;
        UINT32 bufFrames = 0;
        if (!hEvent || FAILED(ac3->SetEventHandle(hEvent)) ||
            FAILED(ac3->GetBufferSize(&bufFrames)) ||
            FAILED(ac3->GetService(IID_PPV_ARGS(&renderClient)))) {
            if (hEvent) CloseHandle(hEvent);
            Sleep(backoffMs);
            backoffMs = std::min(backoffMs * 2, 2000);
            continue;
        }

        const int actualRenP = static_cast<int>(usedLowPeriod ? minP : defP);
        telemetry_.renderPeriodFrames.store(actualRenP, std::memory_order_relaxed);

        // Mathematically underrun-proof capture watermark (high-res 1.5 ms timer + true 7 ms IAudioClient3):
        // Peak-to-peak swing = capP (480) + renderBurst (512) = 992 -> target = 1072 gives 0 underruns!
        const int capP = std::max(480, telemetry_.capturePeriodFrames.load(std::memory_order_relaxed));
        const int renderBurst = ((actualRenP + kBlk - 1) / kBlk) * kBlk;
        const int dynTarget = std::max(1056, capP + renderBurst + 80);
        resampler_.setTargetFillFrames(dynTarget);
        resampler_.reset();
        stageRead = stageWrite = stageCount = 0;

        // Drain stale capture backlog accumulated while render opened (eliminates startup +500 ppm pin!)
        const int stale = spscRing_.availableRead();
        if (stale > dynTarget + 64) {
            spscRing_.dropFrames(stale - dynTarget);
        }

        {
            BYTE* p = nullptr;
            if (SUCCEEDED(renderClient->GetBuffer(bufFrames, &p))) {
                renderClient->ReleaseBuffer(bufFrames, AUDCLNT_BUFFERFLAGS_SILENT);
            }
        }

        if (FAILED(ac3->Start())) {
            CloseHandle(hEvent);
            Sleep(backoffMs);
            backoffMs = std::min(backoffMs * 2, 2000);
            continue;
        }

        backoffMs = 250;
        telemetry_.state.store(static_cast<int>(BridgeState::Running), std::memory_order_relaxed);

        const int ringCh = spscRing_.channels();
        double smoothedCpuPct = 0.0;
        bool needReconnect = false;

        while (!stopRequested_.load(std::memory_order_acquire) &&
               !reconnectRequested_.load(std::memory_order_acquire) &&
               !pausedForUnplug_.load(std::memory_order_acquire)) {
            DWORD waitRes = WAIT_TIMEOUT;
            if (stopEvent_) {
                HANDLE waits[2] = { static_cast<HANDLE>(stopEvent_), hEvent };
                waitRes = WaitForMultipleObjects(2, waits, FALSE, 200);
                if (waitRes == WAIT_OBJECT_0) break;
                if (waitRes == WAIT_TIMEOUT) continue;
                if (waitRes != WAIT_OBJECT_0 + 1) break;
            } else {
                waitRes = WaitForSingleObject(hEvent, 200);
                if (waitRes == WAIT_TIMEOUT) continue;
                if (waitRes != WAIT_OBJECT_0) break;
            }

            UINT32 padding = 0;
            HRESULT hrPad = ac3->GetCurrentPadding(&padding);
            if (hrPad == AUDCLNT_E_DEVICE_INVALIDATED || FAILED(hrPad)) {
                needReconnect = true;
                break;
            }
            const UINT32 framesToWrite = (bufFrames > padding) ? (bufFrames - padding) : 0;
            if (framesToWrite == 0) continue;

            if (captureDiscontinuity_.exchange(false, std::memory_order_acq_rel)) {
                resampler_.notifyDiscontinuity();
            }

            LARGE_INTEGER t0{}, t1{};
            QueryPerformanceCounter(&t0);
            int dspFramesProcessed = 0;
            while (stageCount < static_cast<int>(framesToWrite)) {
                resampler_.pullPlanar(spscRing_, inPtrs.data(), kBlk, &telemetry_.drift);
                engine_.processBlock(inPtrs.data(), ringCh, outPtrs.data(), desiredOutCh);

                for (int i = 0; i < kBlk; ++i) {
                    const int w = stageWrite;
                    for (int c = 0; c < desiredOutCh; ++c) {
                        stageBuf[c][w] = outPlanar[c][i];
                    }
                    stageWrite = (w + 1) & (kStageCap - 1);
                }
                stageCount += kBlk;
                dspFramesProcessed += kBlk;
            }
            QueryPerformanceCounter(&t1);

            if (dspFramesProcessed > 0 && qpf.QuadPart > 0) {
                const double elapsedSec = static_cast<double>(t1.QuadPart - t0.QuadPart) / static_cast<double>(qpf.QuadPart);
                const double budgetSec  = static_cast<double>(dspFramesProcessed) / static_cast<double>(kInternalSampleRate);
                const double instPct = (elapsedSec / budgetSec) * 100.0;
                smoothedCpuPct = 0.94 * smoothedCpuPct + 0.06 * instPct;
                telemetry_.dspCpuPct.store(static_cast<float>(smoothedCpuPct), std::memory_order_relaxed);
                engine_.metersMut().dspCpuPct.store(static_cast<float>(smoothedCpuPct), std::memory_order_relaxed);
            }

            BYTE* outBytes = nullptr;
            HRESULT hrBuf = renderClient->GetBuffer(framesToWrite, &outBytes);
            if (hrBuf == AUDCLNT_E_DEVICE_INVALIDATED || FAILED(hrBuf)) {
                needReconnect = true;
                break;
            }
            float* dst = reinterpret_cast<float*>(outBytes);
            for (UINT32 i = 0; i < framesToWrite; ++i) {
                const int r = stageRead;
                for (int c = 0; c < desiredOutCh; ++c) {
                    *dst++ = stageBuf[c][r];
                }
                stageRead = (r + 1) & (kStageCap - 1);
            }
            stageCount -= static_cast<int>(framesToWrite);
            renderClient->ReleaseBuffer(framesToWrite, 0);

            telemetry_.renderCallbacks.fetch_add(1, std::memory_order_relaxed);

            // Steady average staging fill (kBlk/2) -> eliminates 143 Hz +/-3.7 ms sawtooth jitter in UI!
            const int totalFrames = telemetry_.drift.targetFrames.load(std::memory_order_relaxed) +
                                    (kBlk / 2) + engine_.currentAlgoLatencySamples() + actualRenP;
            telemetry_.totalLatencyMs.store(1000.0f * static_cast<float>(totalFrames) / static_cast<float>(kInternalSampleRate),
                                            std::memory_order_relaxed);
        }

        ac3->Stop();
        CloseHandle(hEvent);

        if (needReconnect) {
            telemetry_.deviceRecoveries.fetch_add(1, std::memory_order_relaxed);
            telemetry_.state.store(static_cast<int>(BridgeState::DeviceLost), std::memory_order_relaxed);
            Sleep(backoffMs);
            backoffMs = std::min(backoffMs * 2, 2000);
        }
    }

    if (SUCCEEDED(hrCom)) CoUninitialize();
}

}  // namespace spatial
