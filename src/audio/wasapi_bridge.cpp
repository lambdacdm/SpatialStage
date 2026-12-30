#include "audio/wasapi_bridge.h"

#include <windows.h>
#include <audioclient.h>
#include <avrt.h>
#include <endpointvolume.h>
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

inline int normalizeCaptureChannels(int rawCh) noexcept {
    if (rawCh >= 8) return 8;
    if (rawCh == 6) return 6;
    if (rawCh > 2)  return 8;
    return 2;
}

// PKEY_AudioEngine_DeviceFormat ({f19f064d-082c-4e27-bc73-6882a1bb8e4c}, 0) — inline to avoid INITGUID/CMake link edits
const PROPERTYKEY kPkeyAudioEngineDeviceFormat = {
    { 0xf19f064d, 0x082c, 0x4e27, { 0xbc, 0x73, 0x68, 0x82, 0xa1, 0xbb, 0x8e, 0x4c } }, 0
};

int64_t qpcToMicros(const LARGE_INTEGER& qpc, const LARGE_INTEGER& qpf) noexcept {
    if (qpf.QuadPart <= 0) return 0;
    const int64_t sec = qpc.QuadPart / qpf.QuadPart;
    const int64_t rem = qpc.QuadPart % qpf.QuadPart;
    return sec * 1000000LL + (rem * 1000000LL) / qpf.QuadPart;
}

DWORD channelMaskFor(int channels, bool use51SurroundMask = false) noexcept {
    if (channels == 2) {
        return SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT;
    }
    if (channels == 6) {
        return use51SurroundMask
            ? (SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT | SPEAKER_FRONT_CENTER |
               SPEAKER_LOW_FREQUENCY | SPEAKER_SIDE_LEFT | SPEAKER_SIDE_RIGHT)
            : (SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT | SPEAKER_FRONT_CENTER |
               SPEAKER_LOW_FREQUENCY | SPEAKER_BACK_LEFT | SPEAKER_BACK_RIGHT);
    }
    if (channels == 8) {
        return SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT | SPEAKER_FRONT_CENTER |
               SPEAKER_LOW_FREQUENCY | SPEAKER_BACK_LEFT | SPEAKER_BACK_RIGHT |
               SPEAKER_SIDE_LEFT | SPEAKER_SIDE_RIGHT;
    }
    return (1u << std::min(channels, 18)) - 1u;
}

WAVEFORMATEXTENSIBLE makeExtensibleFormat(int sampleRate, int channels, int bitsPerSample, int validBits,
                                          bool isFloat, bool use51SurroundMask = false) noexcept {
    WAVEFORMATEXTENSIBLE wfx{};
    wfx.Format.wFormatTag = WAVE_FORMAT_EXTENSIBLE;
    wfx.Format.nChannels = static_cast<WORD>(channels);
    wfx.Format.nSamplesPerSec = static_cast<DWORD>(sampleRate);
    wfx.Format.wBitsPerSample = static_cast<WORD>(bitsPerSample);
    wfx.Format.nBlockAlign = static_cast<WORD>(channels * (bitsPerSample / 8));
    wfx.Format.nAvgBytesPerSec = static_cast<DWORD>(sampleRate) * wfx.Format.nBlockAlign;
    wfx.Format.cbSize = sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX);
    wfx.Samples.wValidBitsPerSample = static_cast<WORD>(validBits);
    wfx.dwChannelMask = channelMaskFor(channels, use51SurroundMask);
    wfx.SubFormat = isFloat ? KSDATAFORMAT_SUBTYPE_IEEE_FLOAT : KSDATAFORMAT_SUBTYPE_PCM;
    return wfx;
}

WAVEFORMATEX makeLegacyPcmFormat(int sampleRate, int channels, int bitsPerSample) noexcept {
    WAVEFORMATEX wfx{};
    wfx.wFormatTag = WAVE_FORMAT_PCM;
    wfx.nChannels = static_cast<WORD>(channels);
    wfx.nSamplesPerSec = static_cast<DWORD>(sampleRate);
    wfx.wBitsPerSample = static_cast<WORD>(bitsPerSample);
    wfx.nBlockAlign = static_cast<WORD>(channels * (bitsPerSample / 8));
    wfx.nAvgBytesPerSec = static_cast<DWORD>(sampleRate) * wfx.nBlockAlign;
    wfx.cbSize = 0;
    return wfx;
}

WAVEFORMATEXTENSIBLE makeFloatFormat(int sampleRate, int channels) noexcept {
    return makeExtensibleFormat(sampleRate, channels, 32, 32, true, false);
}

struct ExclusiveCandidate {
    BridgeOutputFormat format = BridgeOutputFormat::Float32;
    bool isExtensible = true;
    WAVEFORMATEXTENSIBLE wfe{};
    WAVEFORMATEX wfLegacy{};

    const WAVEFORMATEX* ptr() const noexcept {
        return isExtensible ? &wfe.Format : &wfLegacy;
    }
};

bool classifyDeviceFormat(const WAVEFORMATEX* wf, size_t blobBytes, int targetSampleRate, int desiredCh,
                          ExclusiveCandidate& outCand) noexcept {
    if (!wf || blobBytes < sizeof(WAVEFORMATEX)) return false;
    if (wf->nSamplesPerSec != static_cast<DWORD>(targetSampleRate)) return false;
    if (wf->nChannels != static_cast<WORD>(desiredCh)) return false;

    if (wf->wFormatTag == WAVE_FORMAT_EXTENSIBLE && blobBytes >= sizeof(WAVEFORMATEXTENSIBLE)) {
        const auto* wfe = reinterpret_cast<const WAVEFORMATEXTENSIBLE*>(wf);
        outCand.isExtensible = true;
        outCand.wfe = *wfe;
        if (wfe->SubFormat == KSDATAFORMAT_SUBTYPE_IEEE_FLOAT && wf->wBitsPerSample == 32) {
            outCand.format = BridgeOutputFormat::Float32;
            return true;
        }
        if (wfe->SubFormat == KSDATAFORMAT_SUBTYPE_PCM) {
            if (wf->wBitsPerSample == 32 && wfe->Samples.wValidBitsPerSample == 32) {
                outCand.format = BridgeOutputFormat::Int32;
                return true;
            }
            if (wf->wBitsPerSample == 32 && wfe->Samples.wValidBitsPerSample == 24) {
                outCand.format = BridgeOutputFormat::Int24In32;
                return true;
            }
            if (wf->wBitsPerSample == 24 && wfe->Samples.wValidBitsPerSample == 24) {
                outCand.format = BridgeOutputFormat::Int24Packed;
                return true;
            }
            if (wf->wBitsPerSample == 16 && wfe->Samples.wValidBitsPerSample == 16) {
                outCand.format = BridgeOutputFormat::Int16;
                return true;
            }
        }
    } else if (wf->wFormatTag == WAVE_FORMAT_IEEE_FLOAT && wf->wBitsPerSample == 32) {
        outCand.isExtensible = false;
        outCand.wfLegacy = *wf;
        outCand.wfLegacy.cbSize = 0;
        outCand.format = BridgeOutputFormat::Float32;
        return true;
    } else if (wf->wFormatTag == WAVE_FORMAT_PCM) {
        outCand.isExtensible = false;
        outCand.wfLegacy = *wf;
        outCand.wfLegacy.cbSize = 0;
        if (wf->wBitsPerSample == 32) { outCand.format = BridgeOutputFormat::Int32; return true; }
        if (wf->wBitsPerSample == 24) { outCand.format = BridgeOutputFormat::Int24Packed; return true; }
        if (wf->wBitsPerSample == 16) { outCand.format = BridgeOutputFormat::Int16; return true; }
    }
    return false;
}

ExclusiveFallbackReason mapExclusiveHrToReason(HRESULT hr) noexcept {
    if (hr == AUDCLNT_E_DEVICE_IN_USE) return ExclusiveFallbackReason::DeviceInUse;
    if (hr == AUDCLNT_E_EXCLUSIVE_MODE_NOT_ALLOWED) return ExclusiveFallbackReason::ExclusiveNotAllowed;
    if (hr == AUDCLNT_E_UNSUPPORTED_FORMAT) return ExclusiveFallbackReason::FormatUnsupported;
    return ExclusiveFallbackReason::InitFailed;
}

struct ExclusiveOpenResult {
    ComPtr<IAudioClient> client;
    ComPtr<IAudioRenderClient> renderClient;
    HANDLE hEvent = nullptr;
    UINT32 bufFrames = 0;
    BridgeOutputFormat format = BridgeOutputFormat::Float32;
    bool hwVolumeAndMute = false;
    ExclusiveFallbackReason fallbackReason = ExclusiveFallbackReason::InitFailed;
    HRESULT lastHr = E_FAIL;
};

// Strictly MSDN-compliant WASAPI Exclusive Event-Driven opener:
//  - Probes PKEY_AudioEngine_DeviceFormat first, then float32 -> int32 -> int24-in-32 -> int24-packed -> int16
//  - Passes ppClosestMatch == nullptr to IsFormatSupported(EXCLUSIVE)
//  - Uses fresh IMMDevice::Activate on AUDCLNT_E_BUFFER_SIZE_NOT_ALIGNED retry
//  - Rejects Exclusive if 2x ping-pong buffer latency is slower than Shared IAudioClient3 minP!
ExclusiveOpenResult tryOpenExclusiveOutput(IMMDevice* physDev, int targetSampleRate, int desiredCh, int sharedMinP) {
    ExclusiveOpenResult res{};

    // 1. Inspect hardware volume/mute support on this physical DAC (ear-safety!)
    {
        ComPtr<IAudioEndpointVolume> epVol;
        DWORD hwMask = 0;
        if (SUCCEEDED(physDev->Activate(__uuidof(IAudioEndpointVolume), CLSCTX_ALL, nullptr, &epVol)) &&
            epVol && SUCCEEDED(epVol->QueryHardwareSupport(&hwMask))) {
            res.hwVolumeAndMute = ((hwMask & ENDPOINT_HARDWARE_SUPPORT_VOLUME) != 0) &&
                                  ((hwMask & ENDPOINT_HARDWARE_SUPPORT_MUTE) != 0);
        }
    }

    // 2. Build ordered format candidate list (preserves maximum bit depth; includes int24-packed!)
    std::vector<ExclusiveCandidate> cands;
    cands.reserve(12);

    {
        ComPtr<IPropertyStore> store;
        if (SUCCEEDED(physDev->OpenPropertyStore(STGM_READ, &store)) && store) {
            PROPVARIANT pv;
            PropVariantInit(&pv);
            if (SUCCEEDED(store->GetValue(kPkeyAudioEngineDeviceFormat, &pv)) &&
                pv.vt == VT_BLOB && pv.blob.pBlobData) {
                ExclusiveCandidate devCand{};
                if (classifyDeviceFormat(reinterpret_cast<const WAVEFORMATEX*>(pv.blob.pBlobData),
                                         pv.blob.cbSize, targetSampleRate, desiredCh, devCand)) {
                    cands.push_back(devCand);
                }
            }
            PropVariantClear(&pv);
        }
    }

    auto addExt = [&](BridgeOutputFormat fmt, int bits, int valid, bool isFloat, bool mask51Sur = false) {
        ExclusiveCandidate c{};
        c.format = fmt;
        c.isExtensible = true;
        c.wfe = makeExtensibleFormat(targetSampleRate, desiredCh, bits, valid, isFloat, mask51Sur);
        cands.push_back(c);
    };
    auto addLegacy = [&](BridgeOutputFormat fmt, int bits) {
        ExclusiveCandidate c{};
        c.format = fmt;
        c.isExtensible = false;
        c.wfLegacy = makeLegacyPcmFormat(targetSampleRate, desiredCh, bits);
        cands.push_back(c);
    };

    addExt(BridgeOutputFormat::Float32,     32, 32, true,  false);
    addExt(BridgeOutputFormat::Int32,       32, 32, false, false);
    addExt(BridgeOutputFormat::Int24In32,   32, 24, false, false);
    addExt(BridgeOutputFormat::Int24Packed, 24, 24, false, false);
    if (desiredCh == 2) addLegacy(BridgeOutputFormat::Int24Packed, 24);
    addExt(BridgeOutputFormat::Int16,       16, 16, false, false);
    if (desiredCh == 2) addLegacy(BridgeOutputFormat::Int16, 16);
    if (desiredCh == 6) {
        addExt(BridgeOutputFormat::Float32,   32, 32, true,  true);
        addExt(BridgeOutputFormat::Int24In32, 32, 24, false, true);
        addExt(BridgeOutputFormat::Int16,     16, 16, false, true);
    }

    // 3. Probe supported format & min device period on a dedicated read-only IAudioClient
    ComPtr<IAudioClient> probeAc;
    res.lastHr = physDev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, &probeAc);
    if (FAILED(res.lastHr) || !probeAc) {
        res.fallbackReason = ExclusiveFallbackReason::InitFailed;
        return res;
    }

    REFERENCE_TIME hnsDef = 100000, hnsMin = 30000;
    probeAc->GetDevicePeriod(&hnsDef, &hnsMin);

    int chosenIdx = -1;
    HRESULT firstProbeErr = AUDCLNT_E_UNSUPPORTED_FORMAT;
    for (size_t i = 0; i < cands.size(); ++i) {
        // Per MSDN: Exclusive IsFormatSupported MUST pass nullptr for ppClosestMatch!
        const HRESULT hrSup = probeAc->IsFormatSupported(AUDCLNT_SHAREMODE_EXCLUSIVE, cands[i].ptr(), nullptr);
        if (hrSup == S_OK) {
            chosenIdx = static_cast<int>(i);
            break;
        }
        if (i == 0 || hrSup == AUDCLNT_E_EXCLUSIVE_MODE_NOT_ALLOWED || hrSup == AUDCLNT_E_DEVICE_IN_USE) {
            firstProbeErr = hrSup;
        }
        if (hrSup == AUDCLNT_E_EXCLUSIVE_MODE_NOT_ALLOWED || hrSup == AUDCLNT_E_DEVICE_IN_USE) {
            break; // Policy/lock error applies to all formats — abort probe immediately
        }
    }
    probeAc.Reset();

    if (chosenIdx < 0) {
        res.lastHr = firstProbeErr;
        res.fallbackReason = mapExclusiveHrToReason(firstProbeErr);
        return res;
    }

    const ExclusiveCandidate& chosen = cands[static_cast<size_t>(chosenIdx)];
    // Enforce >= 2.5 ms CPU safety floor so kBlk = 256 (5.33 ms) never misses 1 ms DMA deadlines
    const REFERENCE_TIME reqHns = std::max<REFERENCE_TIME>(hnsMin, 25000);

    // 4. Open fresh IAudioClient + handle AUDCLNT_E_BUFFER_SIZE_NOT_ALIGNED with fresh Activate
    ComPtr<IAudioClient> ac;
    res.lastHr = physDev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, &ac);
    if (FAILED(res.lastHr) || !ac) {
        res.fallbackReason = ExclusiveFallbackReason::InitFailed;
        return res;
    }

    HRESULT hrInit = ac->Initialize(AUDCLNT_SHAREMODE_EXCLUSIVE, AUDCLNT_STREAMFLAGS_EVENTCALLBACK,
                                    reqHns, reqHns, chosen.ptr(), nullptr);
    if (hrInit == AUDCLNT_E_BUFFER_SIZE_NOT_ALIGNED) {
        UINT32 alignedFrames = 0;
        const HRESULT hrSz = ac->GetBufferSize(&alignedFrames);
        ac.Reset();
        if (SUCCEEDED(hrSz) && alignedFrames > 0) {
            const REFERENCE_TIME hnsAligned = static_cast<REFERENCE_TIME>(
                std::llround(10000000.0 * static_cast<double>(alignedFrames) /
                             static_cast<double>(targetSampleRate)));
            hrInit = physDev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, &ac);
            if (SUCCEEDED(hrInit) && ac) {
                hrInit = ac->Initialize(AUDCLNT_SHAREMODE_EXCLUSIVE, AUDCLNT_STREAMFLAGS_EVENTCALLBACK,
                                        hnsAligned, hnsAligned, chosen.ptr(), nullptr);
            }
        }
    }

    if (FAILED(hrInit) || !ac) {
        res.lastHr = hrInit;
        res.fallbackReason = mapExclusiveHrToReason(hrInit);
        return res;
    }

    UINT32 bufFrames = 0;
    if (FAILED(ac->GetBufferSize(&bufFrames)) || bufFrames == 0) {
        res.lastHr = E_FAIL;
        res.fallbackReason = ExclusiveFallbackReason::InitFailed;
        return res;
    }

    // SlowerThanShared guard (Red Team #1 [MAJOR #8]):
    // Exclusive Event-Driven mode is double-buffered (2 * bufFrames). If 2 * bufFrames is worse than
    // Shared IAudioClient3 minP (+ 1 ms tolerance scaled by SR), prefer Shared!
    const int slowerTol = std::max(48, scaleFramesFrom48k(48, targetSampleRate));
    if (sharedMinP > 0 && static_cast<int>(2u * bufFrames) > sharedMinP + slowerTol) {
        ac.Reset();
        res.lastHr = S_FALSE;
        res.fallbackReason = ExclusiveFallbackReason::SlowerThanShared;
        return res;
    }

    HANDLE hEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    ComPtr<IAudioRenderClient> rc;
    if (!hEvent || FAILED(ac->SetEventHandle(hEvent)) ||
        FAILED(ac->GetService(IID_PPV_ARGS(&rc))) || !rc) {
        rc.Reset();
        ac.Reset();
        if (hEvent) CloseHandle(hEvent);
        res.lastHr = E_FAIL;
        res.fallbackReason = ExclusiveFallbackReason::InitFailed;
        return res;
    }

    // Explicit zero-fill prefill buffer (some Exclusive WaveRT drivers ignore AUDCLNT_BUFFERFLAGS_SILENT)
    {
        BYTE* p = nullptr;
        if (SUCCEEDED(rc->GetBuffer(bufFrames, &p)) && p) {
            const size_t bytes = static_cast<size_t>(bufFrames) * static_cast<size_t>(chosen.ptr()->nBlockAlign);
            std::memset(p, 0, bytes);
            rc->ReleaseBuffer(bufFrames, AUDCLNT_BUFFERFLAGS_SILENT);
        }
    }

    res.client = std::move(ac);
    res.renderClient = std::move(rc);
    res.hEvent = hEvent;
    res.bufFrames = bufFrames;
    res.format = chosen.format;
    res.fallbackReason = ExclusiveFallbackReason::None;
    res.lastHr = S_OK;
    return res;
}

// Lock-free IAudioEndpointVolumeCallback attached ONLY in Exclusive Mode when physical DAC lacks HW vol/mute.
// Updates WasapiBridge's relaxed software gain/mute atomics directly from Windows taskbar/VolumeMirror changes!
class ExclusiveVolumeObserver final : public IAudioEndpointVolumeCallback {
public:
    ExclusiveVolumeObserver(std::atomic<float>& gain, std::atomic<bool>& muted, float minDb, float maxDb) noexcept
        : gain_(gain), muted_(muted), minDb_(minDb), maxDb_(maxDb) {}

    ULONG STDMETHODCALLTYPE AddRef() override { return ref_.fetch_add(1, std::memory_order_relaxed) + 1; }
    ULONG STDMETHODCALLTYPE Release() override {
        const ULONG r = ref_.fetch_sub(1, std::memory_order_acq_rel) - 1;
        if (r == 0) delete this;
        return r;
    }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (riid == IID_IUnknown || riid == __uuidof(IAudioEndpointVolumeCallback)) {
            *ppv = static_cast<IAudioEndpointVolumeCallback*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    HRESULT STDMETHODCALLTYPE OnNotify(PAUDIO_VOLUME_NOTIFICATION_DATA pNotify) override {
        if (!pNotify) return S_OK;
        const bool mu = (pNotify->bMuted != FALSE);
        const float sc = std::clamp(pNotify->fMasterVolume, 0.0f, 1.0f);
        float lin = 0.0f;
        if (sc >= 0.9999f) {
            lin = 1.0f;
        } else if (sc > 1e-5f) {
            // Perceptual Windows Audio taper approximation (dB span bounded cleanly to [-60, 0] dB)
            const float spanDb = std::clamp(maxDb_ - minDb_, 36.0f, 65.0f);
            const float db = (sc - 1.0f) * spanDb;
            lin = std::clamp(std::pow(10.0f, db / 20.0f), 0.0f, 1.0f);
        }
        gain_.store(lin, std::memory_order_relaxed);
        muted_.store(mu, std::memory_order_relaxed);
        return S_OK;
    }

private:
    std::atomic<ULONG> ref_{1};
    std::atomic<float>& gain_;
    std::atomic<bool>& muted_;
    float minDb_ = -60.0f;
    float maxDb_ = 0.0f;
};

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
        if (ep.id == virtualSinkId) sinkCh = normalizeCaptureChannels(ep.channels);
        if (ep.id == physicalOutputId) {
            if (ep.isVirtualSink) {
                setError("Refused to start: physical output cannot be a virtual audio device.");
                telemetry_.state.store(static_cast<int>(BridgeState::Error), std::memory_order_relaxed);
                return false;
            }
            physCh = std::clamp(ep.channels, 2, 8);
        }
    }

    // STA thread ALWAYS prepares engine_ to the sanitized physical DAC sample rate BEFORE calling start()!
    // Never mutate SpatialEngine::prepare() from MTA here (eliminates STA <-> MTA data races!).
    const int bridgeSr = sanitizeBridgeSampleRate(engine_.sampleRate());
    engine_.reset();

    int outCh = 2;
    if (outputTarget == OutputTarget::HomeTheater51 && physCh >= 6) outCh = 6;
    else if (outputTarget == OutputTarget::HomeTheater71 && physCh >= 8) outCh = 8;

    telemetry_.activeSampleRate.store(bridgeSr, std::memory_order_relaxed);
    telemetry_.captureChannels.store(sinkCh, std::memory_order_relaxed);
    telemetry_.renderChannels.store(outCh, std::memory_order_relaxed);

    // Prepare SPSC ring (~341 ms headroom across 44.1..192 kHz, zero RT allocations)
    const int ringCap = (bridgeSr > 96000) ? 65536 : ((bridgeSr > 48000) ? 32768 : 16384);
    spscRing_.prepare(ringCap, sinkCh);
    resampler_.prepare(bridgeSr, sinkCh,
                       scaleFramesFrom48k(1024, bridgeSr),
                       scaleFramesFrom48k(640, bridgeSr), 0);

    {
        std::lock_guard<std::mutex> lk(cfgMu_);
        virtualId_ = virtualSinkId;
        physicalId_ = physicalOutputId;
        outputTarget_ = outputTarget;
        bridgeSampleRate_ = bridgeSr;
        lastError_.clear();
    }

    stopRequested_.store(false, std::memory_order_release);
    if (stopEvent_) ResetEvent(static_cast<HANDLE>(stopEvent_));
    captureReconnectRequested_.store(false, std::memory_order_release);
    renderReconnectRequested_.store(false, std::memory_order_release);
    pausedForUnplug_.store(false, std::memory_order_release);
    captureDiscontinuity_.store(false, std::memory_order_release);
    capturePeriodEpoch_.store(0, std::memory_order_release);
    lastCapturePushUs_.store(0, std::memory_order_release);
    telemetry_.state.store(static_cast<int>(BridgeState::Starting), std::memory_order_relaxed);

    captureThread_ = std::thread(&WasapiBridge::captureThreadMain, this);
    renderThread_  = std::thread(&WasapiBridge::renderThreadMain, this);
    return true;
}

void WasapiBridge::signalStop() noexcept {
    stopRequested_.store(true, std::memory_order_release);
    if (stopEvent_) SetEvent(static_cast<HANDLE>(stopEvent_));
}

bool WasapiBridge::waitInterruptible(uint32_t ms) const noexcept {
    if (stopRequested_.load(std::memory_order_acquire)) return true;
    if (stopEvent_) {
        return WaitForSingleObject(static_cast<HANDLE>(stopEvent_), ms) == WAIT_OBJECT_0;
    }
    Sleep(ms);
    return stopRequested_.load(std::memory_order_acquire);
}

void WasapiBridge::stop() {
    signalStop();
    if (captureThread_.joinable()) captureThread_.join();
    if (renderThread_.joinable()) renderThread_.join();
    telemetry_.state.store(static_cast<int>(BridgeState::Stopped), std::memory_order_relaxed);
    telemetry_.exclusiveActive.store(0, std::memory_order_relaxed);
    telemetry_.keepaliveLowPeriodActive.store(0, std::memory_order_relaxed);
}

void WasapiBridge::requestReconnect() {
    pausedForUnplug_.store(false, std::memory_order_release);
    captureReconnectRequested_.store(true, std::memory_order_release);
    renderReconnectRequested_.store(true, std::memory_order_release);
}

void WasapiBridge::pauseForUnplug() {
    pausedForUnplug_.store(true, std::memory_order_release);
    telemetry_.state.store(static_cast<int>(BridgeState::DeviceLost), std::memory_order_relaxed);
}

void WasapiBridge::setLatencyProfile(BridgeLatencyProfile profile) {
    const int next = std::clamp(static_cast<int>(profile), 0, static_cast<int>(BridgeLatencyProfile::Count) - 1);
    const int prev = requestedProfile_.exchange(next, std::memory_order_acq_rel);
    if (prev != next && isRunning()) {
        requestReconnect();
    }
}

void WasapiBridge::setExclusiveAllowed(bool allowed) {
    const bool prev = exclusiveAllowed_.exchange(allowed, std::memory_order_acq_rel);
    if (prev != allowed && isRunning() &&
        static_cast<BridgeLatencyProfile>(requestedProfile_.load(std::memory_order_acquire)) ==
            BridgeLatencyProfile::ExclusiveLowLatency) {
        renderReconnectRequested_.store(true, std::memory_order_release);
    }
}

void WasapiBridge::captureThreadMain() {
    HRESULT hrCom = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    MmcssGuard mmcss(L"Pro Audio");

    LARGE_INTEGER qpf{};
    QueryPerformanceFrequency(&qpf);

    HANDLE hHiResTimer = CreateWaitableTimerExW(nullptr, nullptr,
                                                CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    LARGE_INTEGER due1500us{};
    due1500us.QuadPart = -15000LL; // 1.5 ms in 100-ns units (Standard mode)
    LARGE_INTEGER due500us{};
    due500us.QuadPart = -5000LL;   // 0.5 ms in 100-ns units (LowLatency modes)

    DominantPacketTracker pktTracker;

    int backoffMs = 250;
    while (!stopRequested_.load(std::memory_order_acquire)) {
        if (pausedForUnplug_.load(std::memory_order_acquire)) {
            waitInterruptible(100);
            continue;
        }
        captureReconnectRequested_.store(false, std::memory_order_release);

        const auto activeProf = static_cast<BridgeLatencyProfile>(requestedProfile_.load(std::memory_order_acquire));
        const bool lowLatCapture = (activeProf != BridgeLatencyProfile::Standard);

        std::wstring sinkId;
        int sr = 48000;
        {
            std::lock_guard<std::mutex> lk(cfgMu_);
            sinkId = virtualId_;
            sr = bridgeSampleRate_;
        }
        const int maxCapClamp = std::max(960, scaleFramesFrom48k(960, sr));
        const int defEst10ms = scaleFramesFrom48k(480, sr);

        ComPtr<IMMDeviceEnumerator> enumerator;
        ComPtr<IMMDevice> sinkDev;
        if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&enumerator))) ||
            FAILED(enumerator->GetDevice(sinkId.c_str(), &sinkDev))) {
            telemetry_.keepaliveLowPeriodActive.store(0, std::memory_order_relaxed);
            waitInterruptible(static_cast<uint32_t>(backoffMs));
            backoffMs = std::min(backoffMs * 2, 2000);
            continue;
        }

        // 1. Open Silent Keepalive Render Client on Virtual Sink:
        //    - Standard: safe 30 ms polled keepalive (100% unchanged).
        //    - LowLatency/Exclusive: attempt IAudioClient3 EVENTCALLBACK at minP (when native 48 kHz & minP < defP);
        //      on failure, release & freshly Activate before falling back to 30 ms polled keepalive!
        ComPtr<IAudioClient3> keepaliveClient;
        ComPtr<IAudioRenderClient> keepaliveRender;
        HANDLE hKeepaliveEvent = nullptr;
        UINT32 keepaliveBufFrames = 0;
        bool usingEventKeepalive = false;
        int initEstCapP = defEst10ms;
        int eventKeepaliveMinP = defEst10ms;

        if (SUCCEEDED(sinkDev->Activate(__uuidof(IAudioClient3), CLSCTX_ALL, nullptr, &keepaliveClient)) && keepaliveClient) {
            WAVEFORMATEX* kaFmt = nullptr;
            if (SUCCEEDED(keepaliveClient->GetMixFormat(&kaFmt)) && kaFmt) {
                UINT32 defP = static_cast<UINT32>(defEst10ms), fundP = defP, minP = defP, maxP = defP;
                const bool gotPer = SUCCEEDED(keepaliveClient->GetSharedModeEnginePeriod(kaFmt, &defP, &fundP, &minP, &maxP));
                if (gotPer && kaFmt->nSamplesPerSec > 0) {
                    initEstCapP = std::clamp(
                        static_cast<int>(std::llround(static_cast<double>(defP) * sr / kaFmt->nSamplesPerSec)),
                        128, maxCapClamp);
                }

                HRESULT hrKa = E_FAIL;
                if (lowLatCapture && gotPer && kaFmt->nSamplesPerSec == static_cast<DWORD>(sr) &&
                    minP > 0 && minP < defP) {
                    hrKa = keepaliveClient->InitializeSharedAudioStream(AUDCLNT_STREAMFLAGS_EVENTCALLBACK, minP, kaFmt, nullptr);
                    if (SUCCEEDED(hrKa)) {
                        hKeepaliveEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
                        if (hKeepaliveEvent && SUCCEEDED(keepaliveClient->SetEventHandle(hKeepaliveEvent))) {
                            usingEventKeepalive = true;
                            eventKeepaliveMinP = std::clamp(static_cast<int>(minP), 64, maxCapClamp);
                        } else {
                            hrKa = E_FAIL;
                            if (hKeepaliveEvent) { CloseHandle(hKeepaliveEvent); hKeepaliveEvent = nullptr; }
                        }
                    }
                    if (FAILED(hrKa)) {
                        // Per MSDN: MUST release and freshly Activate after failed Initialize!
                        keepaliveClient.Reset();
                        if (SUCCEEDED(sinkDev->Activate(__uuidof(IAudioClient3), CLSCTX_ALL, nullptr, &keepaliveClient)) && keepaliveClient) {
                            hrKa = keepaliveClient->Initialize(AUDCLNT_SHAREMODE_SHARED, 0, 300000, 0, kaFmt, nullptr);
                        }
                    }
                } else {
                    hrKa = keepaliveClient->Initialize(AUDCLNT_SHAREMODE_SHARED, 0, 300000, 0, kaFmt, nullptr);
                }

                if (SUCCEEDED(hrKa) && keepaliveClient) {
                    keepaliveClient->GetBufferSize(&keepaliveBufFrames);
                    if (SUCCEEDED(keepaliveClient->GetService(IID_PPV_ARGS(&keepaliveRender))) && keepaliveRender) {
                        BYTE* p = nullptr;
                        if (SUCCEEDED(keepaliveRender->GetBuffer(keepaliveBufFrames, &p))) {
                            keepaliveRender->ReleaseBuffer(keepaliveBufFrames, AUDCLNT_BUFFERFLAGS_SILENT);
                        }
                        keepaliveClient->Start();
                    }
                } else {
                    keepaliveClient.Reset();
                    if (hKeepaliveEvent) { CloseHandle(hKeepaliveEvent); hKeepaliveEvent = nullptr; }
                    usingEventKeepalive = false;
                }
                CoTaskMemFree(kaFmt);
            }
        }
        telemetry_.keepaliveLowPeriodActive.store(usingEventKeepalive ? 1 : 0, std::memory_order_relaxed);

        // 2. Open Loopback Capture Client (omit AUTOCONVERTPCM when native 48 kHz float32!)
        ComPtr<IAudioClient> capClient;
        ComPtr<IAudioCaptureClient> capService;
        if (FAILED(sinkDev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, &capClient))) {
            if (keepaliveClient) keepaliveClient->Stop();
            keepaliveRender.Reset();
            keepaliveClient.Reset();
            if (hKeepaliveEvent) CloseHandle(hKeepaliveEvent);
            telemetry_.keepaliveLowPeriodActive.store(0, std::memory_order_relaxed);
            waitInterruptible(static_cast<uint32_t>(backoffMs));
            backoffMs = std::min(backoffMs * 2, 2000);
            continue;
        }

        int sinkCh = 2;
        int sinkSr = sr;
        WAVEFORMATEX* mixFmt = nullptr;
        if (SUCCEEDED(capClient->GetMixFormat(&mixFmt)) && mixFmt) {
            sinkCh = normalizeCaptureChannels(static_cast<int>(mixFmt->nChannels));
            sinkSr = static_cast<int>(mixFmt->nSamplesPerSec);
            CoTaskMemFree(mixFmt);
        }
        telemetry_.captureChannels.store(sinkCh, std::memory_order_relaxed);
        WAVEFORMATEXTENSIBLE capFmt = makeFloatFormat(sr, sinkCh);

        DWORD capFlags = AUDCLNT_STREAMFLAGS_LOOPBACK;
        if (sinkSr != sr) {
            capFlags |= AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY;
        }
        HRESULT hrInit = capClient->Initialize(AUDCLNT_SHAREMODE_SHARED, capFlags,
                                               400000, 0, &capFmt.Format, nullptr);
        if (FAILED(hrInit)) {
            capClient.Reset();
            if (SUCCEEDED(sinkDev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, &capClient)) && capClient) {
                capFlags = AUDCLNT_STREAMFLAGS_LOOPBACK |
                           AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM |
                           AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY;
                hrInit = capClient->Initialize(AUDCLNT_SHAREMODE_SHARED, capFlags,
                                               400000, 0, &capFmt.Format, nullptr);
            }
        }
        if (FAILED(hrInit)) {
            capClient.Reset();
            if (SUCCEEDED(sinkDev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, &capClient)) && capClient) {
                capFmt = makeFloatFormat(sr, 2);
                sinkCh = 2;
                telemetry_.captureChannels.store(2, std::memory_order_relaxed);
                hrInit = capClient->Initialize(AUDCLNT_SHAREMODE_SHARED, capFlags,
                                               400000, 0, &capFmt.Format, nullptr);
            }
        }
        if (FAILED(hrInit) || !capClient || FAILED(capClient->GetService(IID_PPV_ARGS(&capService))) ||
            FAILED(capClient->Start())) {
            capService.Reset();
            capClient.Reset();
            if (keepaliveClient) keepaliveClient->Stop();
            keepaliveRender.Reset();
            keepaliveClient.Reset();
            if (hKeepaliveEvent) CloseHandle(hKeepaliveEvent);
            telemetry_.keepaliveLowPeriodActive.store(0, std::memory_order_relaxed);
            setError("Failed to initialize WASAPI loopback capture on virtual sink.");
            waitInterruptible(static_cast<uint32_t>(backoffMs));
            backoffMs = std::min(backoffMs * 2, 2000);
            continue;
        }

        pktTracker.reset(initEstCapP, sr);
        telemetry_.capturePeriodFrames.store(pktTracker.dominant(), std::memory_order_relaxed);
        capturePeriodEpoch_.fetch_add(1, std::memory_order_release);

        backoffMs = 250;
        bool needReconnect = false;
        bool seenFirstPacket = false;
        int64_t lastPullUs = 0;
        int recentCapFrames = usingEventKeepalive ? eventKeepaliveMinP : initEstCapP;

        while (!stopRequested_.load(std::memory_order_acquire) &&
               !captureReconnectRequested_.load(std::memory_order_acquire) &&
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
                    telemetry_.capturePackets.fetch_add(1, std::memory_order_relaxed);

                    if (pktTracker.push(static_cast<int>(numFrames))) {
                        telemetry_.capturePeriodFrames.store(pktTracker.dominant(), std::memory_order_relaxed);
                        capturePeriodEpoch_.fetch_add(1, std::memory_order_release);
                    }

                    // Ignore Windows' normal initial startup DATA_DISCONTINUITY on packet #0
                    if (seenFirstPacket && (flags & AUDCLNT_BUFFERFLAGS_DATA_DISCONTINUITY)) {
                        captureDiscontinuity_.store(true, std::memory_order_release);
                    }
                    seenFirstPacket = true;

                    const bool isSilent = (flags & AUDCLNT_BUFFERFLAGS_SILENT) != 0 || (data == nullptr);
                    const float* fSrc = isSilent ? nullptr : reinterpret_cast<const float*>(data);
                    spscRing_.pushInterleaved(fSrc, static_cast<int>(numFrames), sinkCh);

                    LARGE_INTEGER qpcNow{};
                    QueryPerformanceCounter(&qpcNow);
                    const int64_t pushUs = qpcToMicros(qpcNow, qpf);
                    lastCapturePushUs_.store(pushUs, std::memory_order_release);
                    lastPullUs = pushUs;
                    if (static_cast<int>(numFrames) >= 64 && static_cast<int>(numFrames) <= maxCapClamp) {
                        recentCapFrames = static_cast<int>(numFrames);
                    }
                }

                capService->ReleaseBuffer(numFrames);
                if (FAILED(capService->GetNextPacketSize(&packetFrames))) {
                    needReconnect = true;
                    break;
                }
            }
            if (needReconnect) break;

            // Wait strategy:
            //  - EVENTCALLBACK keepalive active: 3-handle wait waking on virtual-sink mix edge OR timestamp-based
            //    remaining-time phase-aware timer (drops 2000 Hz inter-packet spin while preserving <=0.5 ms catch-up
            //    on render-vs-loopback phase inversion!)
            //  - LowLatency without event keepalive: packet-phase-aware 0.5 ms high-res timer (1.5 ms safety margin)
            //  - Standard: exact original packet-phase-aware 1.5 ms high-res timer (3.0 ms safety margin)
            if (hHiResTimer && stopEvent_) {
                if (usingEventKeepalive && hKeepaliveEvent) {
                    LARGE_INTEGER due = due500us;
                    if (lastPullUs > 0) {
                        double elapsedUs = 0.0;
                        if (packetsPulled == 0) {
                            LARGE_INTEGER qpcNow{};
                            QueryPerformanceCounter(&qpcNow);
                            elapsedUs = static_cast<double>(std::max<int64_t>(0, qpcToMicros(qpcNow, qpf) - lastPullUs));
                        }
                        const double expectedPeriodUs =
                            (1000000.0 * static_cast<double>(recentCapFrames)) / static_cast<double>(sr);
                        const double remUs = expectedPeriodUs - elapsedUs;
                        if (remUs > 1500.0) {
                            const double sleepUs = std::clamp(remUs - 1000.0, 500.0, 8000.0);
                            due.QuadPart = -std::max<LONGLONG>(5000LL, static_cast<LONGLONG>(sleepUs * 10.0));
                        }
                    }
                    if (SetWaitableTimer(hHiResTimer, &due, 0, nullptr, nullptr, FALSE)) {
                        HANDLE waits[3] = { static_cast<HANDLE>(stopEvent_), hKeepaliveEvent, hHiResTimer };
                        if (WaitForMultipleObjects(3, waits, FALSE, 20) == WAIT_OBJECT_0) break;
                    } else {
                        HANDLE waits[2] = { static_cast<HANDLE>(stopEvent_), hKeepaliveEvent };
                        if (WaitForMultipleObjects(2, waits, FALSE, 20) == WAIT_OBJECT_0) break;
                    }
                } else {
                    LARGE_INTEGER due = lowLatCapture ? due500us : due1500us;
                    if (packetsPulled == 1 && lastPacketFrames > 0) {
                        const double pktMs = (1000.0 * static_cast<double>(lastPacketFrames)) /
                                             static_cast<double>(sr);
                        const double marginMs = lowLatCapture ? 1.5 : 3.0;
                        const double minUs = lowLatCapture ? 500.0 : 1500.0;
                        const double maxUs = lowLatCapture ? 8000.0 : 7500.0;
                        const double sleepUs = std::clamp((pktMs - marginMs) * 1000.0, minUs, maxUs);
                        due.QuadPart = -std::max<LONGLONG>(5000LL, static_cast<LONGLONG>(sleepUs * 10.0));
                    }
                    if (SetWaitableTimer(hHiResTimer, &due, 0, nullptr, nullptr, FALSE)) {
                        HANDLE waits[2] = { static_cast<HANDLE>(stopEvent_), hHiResTimer };
                        if (WaitForMultipleObjects(2, waits, FALSE, 20) == WAIT_OBJECT_0) break;
                    } else {
                        if (waitInterruptible(1)) break;
                    }
                }
            } else {
                if (waitInterruptible(1)) break;
            }
        }

        capClient->Stop();
        capService.Reset();
        capClient.Reset();
        if (keepaliveClient) keepaliveClient->Stop();
        keepaliveRender.Reset();
        keepaliveClient.Reset();
        if (hKeepaliveEvent) CloseHandle(hKeepaliveEvent);
        telemetry_.keepaliveLowPeriodActive.store(0, std::memory_order_relaxed);

        if (needReconnect) {
            telemetry_.deviceRecoveries.fetch_add(1, std::memory_order_relaxed);
            waitInterruptible(static_cast<uint32_t>(backoffMs));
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

    int sr = 48000;
    {
        std::lock_guard<std::mutex> lk(cfgMu_);
        sr = bridgeSampleRate_;
    }
    const int stageCap = (sr > 96000) ? 16384 : ((sr > 48000) ? 8192 : 4096);
    const int stageMask = stageCap - 1;
    std::array<std::vector<float>, kMaxCh> stageBuf{};
    const float* stagePtrs[kMaxCh]{};
    for (int c = 0; c < kMaxCh; ++c) {
        stageBuf[static_cast<size_t>(c)].assign(static_cast<size_t>(stageCap), 0.0f);
        stagePtrs[c] = stageBuf[static_cast<size_t>(c)].data();
    }
    int stageRead = 0;
    int stageWrite = 0;
    int stageCount = 0;

    DeferredAutoBackoff autoBackoff;
    PcmFormatPacker pcmPacker;
    const int defRen10ms = scaleFramesFrom48k(480, sr);

    int backoffMs = 250;
    while (!stopRequested_.load(std::memory_order_acquire)) {
        if (pausedForUnplug_.load(std::memory_order_acquire)) {
            waitInterruptible(100);
            continue;
        }
        renderReconnectRequested_.store(false, std::memory_order_release);

        const auto activeProf = static_cast<BridgeLatencyProfile>(requestedProfile_.load(std::memory_order_acquire));
        const bool fastCapturePoll = (activeProf != BridgeLatencyProfile::Standard);
        telemetry_.activeProfile.store(static_cast<int>(activeProf), std::memory_order_relaxed);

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
            waitInterruptible(static_cast<uint32_t>(backoffMs));
            backoffMs = std::min(backoffMs * 2, 2000);
            continue;
        }

        // Probe Shared mix format & minimal engine period first (needed both for Shared init & SlowerThanShared guard!)
        int desiredOutCh = 2;
        if (target == OutputTarget::HomeTheater51) desiredOutCh = 6;
        else if (target == OutputTarget::HomeTheater71) desiredOutCh = 8;

        int devMixCh = 2;
        int devMixSr = sr;
        bool gotMixFormat = false;
        UINT32 sharedDefP = static_cast<UINT32>(defRen10ms), sharedFundP = sharedDefP, sharedMinP = sharedDefP, sharedMaxP = sharedDefP;
        bool gotSharedPeriod = false;
        {
            ComPtr<IAudioClient3> probeShared;
            if (SUCCEEDED(physDev->Activate(__uuidof(IAudioClient3), CLSCTX_ALL, nullptr, &probeShared)) && probeShared) {
                WAVEFORMATEX* devMix = nullptr;
                if (SUCCEEDED(probeShared->GetMixFormat(&devMix)) && devMix) {
                    devMixCh = devMix->nChannels;
                    devMixSr = static_cast<int>(devMix->nSamplesPerSec);
                    gotMixFormat = true;
                    CoTaskMemFree(devMix);
                }
                if (desiredOutCh > devMixCh) desiredOutCh = 2;
                WAVEFORMATEXTENSIBLE tmpFmt = makeFloatFormat(sr, desiredOutCh);
                gotSharedPeriod = SUCCEEDED(probeShared->GetSharedModeEnginePeriod(
                    &tmpFmt.Format, &sharedDefP, &sharedFundP, &sharedMinP, &sharedMaxP));
                if (!gotSharedPeriod) {
                    REFERENCE_TIME hnsDef = 0, hnsMin = 0;
                    UINT32 devDefF = static_cast<UINT32>(defRen10ms);
                    if (SUCCEEDED(probeShared->GetDevicePeriod(&hnsDef, &hnsMin)) &&
                        hnsDef > 0 && hnsDef <= 1000000LL) {
                        const int64_t f = (static_cast<int64_t>(hnsDef) * static_cast<int64_t>(sr) + 9999999LL) / 10000000LL;
                        const int maxRenClamp = std::max(1920, scaleFramesFrom48k(1920, sr));
                        devDefF = static_cast<UINT32>(std::clamp(static_cast<int>(f), 64, maxRenClamp));
                    }
                    sharedMinP = devDefF;
                    sharedDefP = devDefF;
                }
            }
        }
        telemetry_.renderChannels.store(desiredOutCh, std::memory_order_relaxed);

        // Unified handle/COM state for either Exclusive or Shared output
        ComPtr<IAudioClient> activeClient;
        ComPtr<IAudioRenderClient> renderClient;
        HANDLE hEvent = nullptr;
        UINT32 bufFrames = 0;
        UINT32 sharedTargetPad = 0;
        SharedRenderPadGuard sharedPadGuard;
        int actualRenP = static_cast<int>(sharedDefP);
        bool isExclusive = false;
        BridgeOutputFormat activeFmt = BridgeOutputFormat::Float32;
        bool useSwVolume = false;
        ExclusiveFallbackReason exclReason = ExclusiveFallbackReason::NotRequested;
        HRESULT exclLastHr = S_OK;

        // 1. Optional WASAPI Exclusive Event-Driven path (strictly gated & safely falls back to Shared!)
        if (activeProf == BridgeLatencyProfile::ExclusiveLowLatency) {
            if (!exclusiveAllowed_.load(std::memory_order_acquire)) {
                exclReason = ExclusiveFallbackReason::VoiceOrSharedBlocked;
            } else {
                ExclusiveOpenResult ex = tryOpenExclusiveOutput(
                    physDev.Get(), sr, desiredOutCh, gotSharedPeriod ? static_cast<int>(sharedMinP) : defRen10ms);
                exclReason = ex.fallbackReason;
                exclLastHr = ex.lastHr;
                if (ex.client && ex.renderClient && ex.hEvent) {
                    activeClient = std::move(ex.client);
                    renderClient = std::move(ex.renderClient);
                    hEvent = ex.hEvent;
                    bufFrames = ex.bufFrames;
                    actualRenP = static_cast<int>(ex.bufFrames);
                    activeFmt = ex.format;
                    isExclusive = true;
                    useSwVolume = !ex.hwVolumeAndMute;
                    telemetry_.renderRawMode.store(1, std::memory_order_relaxed);
                    telemetry_.exclusiveHardwareVolume.store(ex.hwVolumeAndMute ? 1 : 0, std::memory_order_relaxed);
                    telemetry_.exclusiveUsesSoftwareVolume.store(useSwVolume ? 1 : 0, std::memory_order_relaxed);
                }
            }
        }

        // 2. Shared IAudioClient3 output path (Primary for Standard/LowLatency & automatic fallback for Exclusive!)
        if (!isExclusive) {
            telemetry_.exclusiveHardwareVolume.store(1, std::memory_order_relaxed);
            telemetry_.exclusiveUsesSoftwareVolume.store(0, std::memory_order_relaxed);

            ComPtr<IAudioClient3> ac3;
            if (FAILED(physDev->Activate(__uuidof(IAudioClient3), CLSCTX_ALL, nullptr, &ac3)) || !ac3) {
                telemetry_.state.store(static_cast<int>(BridgeState::DeviceLost), std::memory_order_relaxed);
                waitInterruptible(static_cast<uint32_t>(backoffMs));
                backoffMs = std::min(backoffMs * 2, 2000);
                continue;
            }

            AudioClientProperties props{};
            props.cbSize = sizeof(props);
            props.eCategory = AudioCategory_Media;
            props.Options = AUDCLNT_STREAMOPTIONS_RAW;
            bool rawOk = SUCCEEDED(ac3->SetClientProperties(&props));
            telemetry_.renderRawMode.store(rawOk ? 1 : 0, std::memory_order_relaxed);

            WAVEFORMATEXTENSIBLE renFmt = makeFloatFormat(sr, desiredOutCh);
            HRESULT hrInit = E_FAIL;
            bool usedLowPeriod = false;
            if (gotMixFormat && devMixSr == sr && gotSharedPeriod) {
                hrInit = ac3->InitializeSharedAudioStream(AUDCLNT_STREAMFLAGS_EVENTCALLBACK, sharedMinP, &renFmt.Format, nullptr);
                usedLowPeriod = SUCCEEDED(hrInit);
            }
            if (FAILED(hrInit)) {
                // Fresh Activate after failed InitializeSharedAudioStream!
                if (gotMixFormat && devMixSr == sr && gotSharedPeriod) {
                    ac3.Reset();
                    if (SUCCEEDED(physDev->Activate(__uuidof(IAudioClient3), CLSCTX_ALL, nullptr, &ac3)) && ac3) {
                        rawOk = SUCCEEDED(ac3->SetClientProperties(&props));
                        telemetry_.renderRawMode.store(rawOk ? 1 : 0, std::memory_order_relaxed);
                    }
                }
                if (ac3) {
                    const DWORD fallbackFlags = AUDCLNT_STREAMFLAGS_EVENTCALLBACK |
                                                AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM |
                                                AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY;
                    hrInit = ac3->Initialize(AUDCLNT_SHAREMODE_SHARED, fallbackFlags, 0, 0, &renFmt.Format, nullptr);
                }
            }
            if (FAILED(hrInit) || !ac3) {
                setError("Failed to initialize physical WASAPI output stream.");
                telemetry_.state.store(static_cast<int>(BridgeState::DeviceLost), std::memory_order_relaxed);
                waitInterruptible(static_cast<uint32_t>(backoffMs));
                backoffMs = std::min(backoffMs * 2, 2000);
                continue;
            }

            hEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
            if (!hEvent || FAILED(ac3->SetEventHandle(hEvent)) ||
                FAILED(ac3->GetBufferSize(&bufFrames)) ||
                FAILED(ac3->GetService(IID_PPV_ARGS(&renderClient))) || !renderClient) {
                renderClient.Reset();
                ac3.Reset();
                if (hEvent) CloseHandle(hEvent);
                waitInterruptible(static_cast<uint32_t>(backoffMs));
                backoffMs = std::min(backoffMs * 2, 2000);
                continue;
            }

            actualRenP = static_cast<int>(usedLowPeriod ? sharedMinP : sharedDefP);
            bool curEngineSrMatches = gotMixFormat && (devMixSr == sr);
            if (!usedLowPeriod && activeProf != BridgeLatencyProfile::Standard) {
                int refinedRenP = actualRenP;
                REFERENCE_TIME hnsDef = 0, hnsMin = 0;
                if (SUCCEEDED(ac3->GetDevicePeriod(&hnsDef, &hnsMin)) &&
                    hnsDef > 0 && hnsDef <= 1000000LL) {
                    const int64_t devDefF = (static_cast<int64_t>(hnsDef) * static_cast<int64_t>(sr) + 9999999LL) / 10000000LL;
                    refinedRenP = std::max(refinedRenP, static_cast<int>(devDefF));
                }
                WAVEFORMATEX* curEngFmt = nullptr;
                UINT32 curEngPeriod = 0;
                if (SUCCEEDED(ac3->GetCurrentSharedModeEnginePeriod(&curEngFmt, &curEngPeriod)) && curEngFmt) {
                    if (static_cast<int>(curEngFmt->nSamplesPerSec) != sr) {
                        curEngineSrMatches = false;
                    } else if (curEngPeriod > 0) {
                        refinedRenP = std::max(refinedRenP, static_cast<int>(curEngPeriod));
                    }
                    CoTaskMemFree(curEngFmt);
                }
                actualRenP = std::clamp(refinedRenP, 32, static_cast<int>(bufFrames));
            }
            activeClient = ac3;
            activeFmt = BridgeOutputFormat::Float32;
            const bool usedAutoConvertSrc = (!usedLowPeriod) && (!gotMixFormat || devMixSr != sr || !curEngineSrMatches);
            const bool rawStreamMatch = rawOk && (desiredOutCh == devMixCh);
            sharedPadGuard.prepare(activeProf, actualRenP, static_cast<int>(bufFrames),
                                   usedLowPeriod, sr, usedAutoConvertSrc, rawStreamMatch);
            sharedTargetPad = static_cast<UINT32>(sharedPadGuard.targetPad());

            {
                BYTE* p = nullptr;
                if (sharedTargetPad > 0 && SUCCEEDED(renderClient->GetBuffer(sharedTargetPad, &p)) && p) {
                    std::memset(p, 0, static_cast<size_t>(sharedTargetPad) * static_cast<size_t>(desiredOutCh) * sizeof(float));
                    if (SUCCEEDED(renderClient->ReleaseBuffer(sharedTargetPad, AUDCLNT_BUFFERFLAGS_SILENT))) {
                        sharedPadGuard.onPrefill(static_cast<int>(sharedTargetPad));
                    }
                }
            }
        }

        telemetry_.exclusiveActive.store(isExclusive ? 1 : 0, std::memory_order_relaxed);
        telemetry_.exclusiveFallbackReason.store(static_cast<int>(exclReason), std::memory_order_relaxed);
        telemetry_.exclusiveLastHr.store(static_cast<int32_t>(exclLastHr), std::memory_order_relaxed);
        telemetry_.activeOutputFormat.store(static_cast<int>(activeFmt), std::memory_order_relaxed);
        telemetry_.renderPeriodFrames.store(actualRenP, std::memory_order_relaxed);
        telemetry_.renderBufferFrames.store(
            isExclusive ? static_cast<int>(bufFrames) : static_cast<int>(sharedTargetPad),
            std::memory_order_relaxed);

        // Configure exact watermark plan & PCM packer
        uint32_t seenCapEpoch = capturePeriodEpoch_.load(std::memory_order_acquire);
        int curCapP = telemetry_.capturePeriodFrames.load(std::memory_order_relaxed);
        WatermarkPlan wmPlan = computeWatermarkPlan(activeProf, curCapP, actualRenP, kBlk, fastCapturePoll, sr);
        autoBackoff.reset(sr);
        pcmPacker.prepare(sr, activeFmt, useSwVolume);

        resampler_.setTargetFillBounds(wmPlan.baseTargetFrames, wmPlan.minFloorFrames, wmPlan.lockBiasFrames);
        resampler_.reset();
        telemetry_.drift.baseTargetFrames.store(wmPlan.baseTargetFrames, std::memory_order_relaxed);
        telemetry_.drift.autoBackoffFrames.store(0, std::memory_order_relaxed);
        telemetry_.drift.lockBiasFrames.store(wmPlan.lockBiasFrames, std::memory_order_relaxed);
        stageRead = stageWrite = stageCount = 0;

        // Drain stale capture backlog accumulated while render opened
        const int initTrimNeed = wmPlan.baseTargetFrames + wmPlan.lockBiasFrames + KaiserDriftResampler::kTaps;
        const int stale = spscRing_.availableRead();
        if (stale > initTrimNeed + 64) {
            spscRing_.dropFrames(stale - initTrimNeed);
        }

        // Seed & observe physical DAC volume/mute when Exclusive Mode uses software volume (prevents 0 dBFS ear-blast!)
        ComPtr<IAudioEndpointVolume> exclEpVol;
        ComPtr<ExclusiveVolumeObserver> exclVolObs;
        if (isExclusive && useSwVolume) {
            if (SUCCEEDED(physDev->Activate(__uuidof(IAudioEndpointVolume), CLSCTX_ALL, nullptr, &exclEpVol)) && exclEpVol) {
                float minDb = -60.0f, maxDb = 0.0f, incDb = 0.5f;
                exclEpVol->GetVolumeRange(&minDb, &maxDb, &incDb);
                float curDb = 0.0f;
                BOOL curMute = FALSE;
                float initLin = 1.0f;
                if (SUCCEEDED(exclEpVol->GetMasterVolumeLevel(&curDb)) && std::isfinite(curDb)) {
                    initLin = std::clamp(std::pow(10.0f, curDb / 20.0f), 0.0f, 1.0f);
                } else {
                    float curSc = 1.0f;
                    if (SUCCEEDED(exclEpVol->GetMasterVolumeLevelScalar(&curSc))) {
                        initLin = (curSc <= 1e-5f) ? 0.0f : std::clamp(curSc * curSc, 0.0f, 1.0f);
                    }
                }
                exclEpVol->GetMute(&curMute);
                swVolumeGain_.store(initLin, std::memory_order_relaxed);
                swVolumeMuted_.store(curMute != FALSE, std::memory_order_relaxed);

                exclVolObs.Attach(new ExclusiveVolumeObserver(swVolumeGain_, swVolumeMuted_, minDb, maxDb));
                if (FAILED(exclEpVol->RegisterControlChangeNotify(exclVolObs.Get()))) {
                    exclVolObs.Reset();
                }
            }
        }

        if (FAILED(activeClient->Start())) {
            if (exclEpVol && exclVolObs) exclEpVol->UnregisterControlChangeNotify(exclVolObs.Get());
            exclVolObs.Reset();
            exclEpVol.Reset();
            renderClient.Reset();
            activeClient.Reset();
            CloseHandle(hEvent);
            waitInterruptible(static_cast<uint32_t>(backoffMs));
            backoffMs = std::min(backoffMs * 2, 2000);
            continue;
        }

        backoffMs = 250;
        telemetry_.state.store(static_cast<int>(BridgeState::Running), std::memory_order_relaxed);

        const int ringCh = spscRing_.channels();
        double smoothedCpuPct = 0.0;
        bool needReconnect = false;
        int consecutiveTimeouts = 0;

        while (!stopRequested_.load(std::memory_order_acquire) &&
               !renderReconnectRequested_.load(std::memory_order_acquire) &&
               !pausedForUnplug_.load(std::memory_order_acquire)) {
            DWORD waitRes = WAIT_TIMEOUT;
            if (stopEvent_) {
                HANDLE waits[2] = { static_cast<HANDLE>(stopEvent_), hEvent };
                waitRes = WaitForMultipleObjects(2, waits, FALSE, 200);
                if (waitRes == WAIT_OBJECT_0) break;
                if (waitRes == WAIT_TIMEOUT) {
                    if (!isExclusive) sharedPadGuard.onTimeoutOrReset();
                    if (++consecutiveTimeouts >= 5) { needReconnect = true; break; } // 1.0 s DMA stall recovery!
                    continue;
                }
                if (waitRes != WAIT_OBJECT_0 + 1) break;
            } else {
                waitRes = WaitForSingleObject(hEvent, 200);
                if (waitRes == WAIT_TIMEOUT) {
                    if (!isExclusive) sharedPadGuard.onTimeoutOrReset();
                    if (++consecutiveTimeouts >= 5) { needReconnect = true; break; }
                    continue;
                }
                if (waitRes != WAIT_OBJECT_0) break;
            }
            consecutiveTimeouts = 0;

            // Exclusive Event-Driven MUST request exact bufFrames (NEVER call GetCurrentPadding() — Red Team #1 [FATAL #1]!)
            UINT32 framesToWrite = 0;
            int audioFramesToPull = 0;
            int leadingSilenceFrames = 0;
            int fadeInFrames = 0;
            bool vetoRingAutoBackoff = false;
            if (isExclusive) {
                framesToWrite = bufFrames;
                audioFramesToPull = static_cast<int>(bufFrames);
            } else {
                UINT32 padding = 0;
                const HRESULT hrPad = activeClient->GetCurrentPadding(&padding);
                if (hrPad == AUDCLNT_E_DEVICE_INVALIDATED || FAILED(hrPad)) {
                    needReconnect = true;
                    break;
                }
                const int ringAvail = spscRing_.availableRead() + stageCount;
                const int ringReserve = kBlk + KaiserDriftResampler::kTaps + 32;
                const SharedRenderCallbackPlan padPlan = sharedPadGuard.onCallback(
                    static_cast<int>(padding), ringAvail, ringReserve);
                if (padPlan.targetChanged) {
                    sharedTargetPad = static_cast<UINT32>(padPlan.currentTargetPad);
                    telemetry_.renderBufferFrames.store(padPlan.currentTargetPad, std::memory_order_relaxed);
                }
                framesToWrite = static_cast<UINT32>(padPlan.framesToWrite);
                audioFramesToPull = padPlan.audioFrames;
                leadingSilenceFrames = padPlan.leadingSilenceFrames;
                fadeInFrames = padPlan.fadeInFrames;
                vetoRingAutoBackoff = padPlan.vetoRingAutoBackoff;
            }
            if (framesToWrite == 0) continue;

            // Dynamic capture period adaptation (solves capture/render startup race & sink switches!)
            const uint32_t latestCapEpoch = capturePeriodEpoch_.load(std::memory_order_acquire);
            if (latestCapEpoch != seenCapEpoch) {
                seenCapEpoch = latestCapEpoch;
                const int newCapP = telemetry_.capturePeriodFrames.load(std::memory_order_relaxed);
                if (newCapP != curCapP) {
                    curCapP = newCapP;
                    const WatermarkPlan nextPlan = computeWatermarkPlan(activeProf, curCapP, actualRenP, kBlk, fastCapturePoll, sr);
                    const int desiredTarget = std::min(nextPlan.baseTargetFrames + autoBackoff.backoffFrames(),
                                                       nextPlan.standardTargetFrames);
                    if (nextPlan.baseTargetFrames != wmPlan.baseTargetFrames ||
                        nextPlan.lockBiasFrames != wmPlan.lockBiasFrames) {
                        wmPlan = nextPlan;
                        telemetry_.drift.baseTargetFrames.store(wmPlan.baseTargetFrames, std::memory_order_relaxed);
                        telemetry_.drift.lockBiasFrames.store(wmPlan.lockBiasFrames, std::memory_order_relaxed);
                        // Re-center cleanly via 10 ms silent Recovering (0 ppm pitch wobble!)
                        resampler_.requestRecoveringRecenter(desiredTarget, wmPlan.minFloorFrames, wmPlan.lockBiasFrames);
                    }
                }
            }

            if (captureDiscontinuity_.exchange(false, std::memory_order_acq_rel)) {
                autoBackoff.noteDiscontinuity();
                resampler_.notifyDiscontinuity();
            }

            // Evaluate deferred Auto-Backoff while in Recovering (BEFORE re-lock -> 0 ppm kick!)
            if (activeProf != BridgeLatencyProfile::Standard && autoBackoff.hasPendingCheck()) {
                LARGE_INTEGER qpcNow{};
                QueryPerformanceCounter(&qpcNow);
                const int64_t nowUs = qpcToMicros(qpcNow, qpf);
                const double capMs = 1000.0 * static_cast<double>(curCapP) / static_cast<double>(sr);
                const int newBackoff = autoBackoff.evaluate(
                    nowUs,
                    lastCapturePushUs_.load(std::memory_order_acquire),
                    telemetry_.deviceRecoveries.load(std::memory_order_relaxed),
                    pausedForUnplug_.load(std::memory_order_acquire),
                    capMs,
                    wmPlan.baseTargetFrames,
                    wmPlan.standardTargetFrames);
                if (newBackoff >= 0) {
                    telemetry_.drift.autoBackoffFrames.store(newBackoff, std::memory_order_relaxed);
                    resampler_.applyRecoveringTargetBump(wmPlan.baseTargetFrames + newBackoff);
                }
            }

            // Guard against oversized Shared burst exceeding staging capacity (check audioFramesToPull,
            // since leadingSilenceFrames is zeroed directly into outBytes and never enters stageBuf!)
            if (audioFramesToPull > stageCap - kBlk) {
                needReconnect = true;
                break;
            }

            LARGE_INTEGER t0{}, t1{};
            QueryPerformanceCounter(&t0);
            int dspFramesProcessed = 0;
            bool underrunHit = false;
            while (stageCount < audioFramesToPull) {
                bool blkUnderrun = false;
                resampler_.pullPlanar(spscRing_, inPtrs.data(), kBlk, &telemetry_.drift, &blkUnderrun, nullptr);
                if (blkUnderrun) underrunHit = true;
                engine_.processBlock(inPtrs.data(), ringCh, outPtrs.data(), desiredOutCh);

                for (int i = 0; i < kBlk; ++i) {
                    const int w = stageWrite;
                    for (int c = 0; c < desiredOutCh; ++c) {
                        stageBuf[static_cast<size_t>(c)][static_cast<size_t>(w)] = outPlanar[static_cast<size_t>(c)][static_cast<size_t>(i)];
                    }
                    stageWrite = (w + 1) & stageMask;
                }
                stageCount += kBlk;
                dspFramesProcessed += kBlk;
            }
            QueryPerformanceCounter(&t1);

            if (activeProf != BridgeLatencyProfile::Standard) {
                if (underrunHit && !vetoRingAutoBackoff) {
                    const int64_t nowUs = qpcToMicros(t1, qpf);
                    autoBackoff.onUnderrun(nowUs,
                                           lastCapturePushUs_.load(std::memory_order_acquire),
                                           telemetry_.deviceRecoveries.load(std::memory_order_relaxed));
                } else if (!underrunHit && resampler_.state() == DriftFsmState::Locked && dspFramesProcessed > 0) {
                    autoBackoff.onLockedTick(static_cast<double>(dspFramesProcessed) / static_cast<double>(sr));
                }
            }

            if (dspFramesProcessed > 0 && qpf.QuadPart > 0) {
                const double elapsedSec = static_cast<double>(t1.QuadPart - t0.QuadPart) / static_cast<double>(qpf.QuadPart);
                const double budgetSec  = static_cast<double>(dspFramesProcessed) / static_cast<double>(sr);
                const double instPct = (elapsedSec / budgetSec) * 100.0;
                smoothedCpuPct = 0.94 * smoothedCpuPct + 0.06 * instPct;
                telemetry_.dspCpuPct.store(static_cast<float>(smoothedCpuPct), std::memory_order_relaxed);
                engine_.metersMut().dspCpuPct.store(static_cast<float>(smoothedCpuPct), std::memory_order_relaxed);
            }

            BYTE* outBytes = nullptr;
            const HRESULT hrBuf = renderClient->GetBuffer(framesToWrite, &outBytes);
            if (hrBuf == AUDCLNT_E_DEVICE_INVALIDATED || FAILED(hrBuf) || !outBytes) {
                needReconnect = true;
                break;
            }

            BYTE* packDst = outBytes;
            if (leadingSilenceFrames > 0) {
                const size_t silBytes = static_cast<size_t>(leadingSilenceFrames) *
                                        static_cast<size_t>(desiredOutCh) * sizeof(float);
                std::memset(outBytes, 0, silBytes);
                packDst = outBytes + silBytes;
            }
            if (audioFramesToPull > 0) {
                pcmPacker.packFromStageRingPtrs(
                    stagePtrs, stageMask, stageRead, desiredOutCh, audioFramesToPull,
                    packDst,
                    swVolumeGain_.load(std::memory_order_relaxed),
                    swVolumeMuted_.load(std::memory_order_relaxed));
                stageCount -= audioFramesToPull;
                if (fadeInFrames > 0 && !isExclusive && activeFmt == BridgeOutputFormat::Float32) {
                    float* fDst = reinterpret_cast<float*>(packDst);
                    const float invFade = 1.0f / static_cast<float>(fadeInFrames);
                    for (int i = 0; i < fadeInFrames; ++i) {
                        const float g = static_cast<float>(i) * invFade;
                        for (int c = 0; c < desiredOutCh; ++c) {
                            fDst[static_cast<size_t>(i) * static_cast<size_t>(desiredOutCh) + static_cast<size_t>(c)] *= g;
                        }
                    }
                }
            }

            const HRESULT hrRel = renderClient->ReleaseBuffer(
                framesToWrite, (audioFramesToPull == 0) ? AUDCLNT_BUFFERFLAGS_SILENT : 0);
            if (hrRel == AUDCLNT_E_DEVICE_INVALIDATED || FAILED(hrRel)) {
                needReconnect = true;
                break;
            }

            telemetry_.renderCallbacks.fetch_add(1, std::memory_order_relaxed);

            // Honest Little's Law latency breakdown (includes Exclusive 2x ping-pong & loopback capture!)
            const LatencyBreakdown lb = computeLatencyBreakdown(
                sr,
                resampler_.targetFillFrames(),
                kBlk,
                actualRenP,
                isExclusive ? static_cast<int>(bufFrames) : static_cast<int>(sharedTargetPad),
                isExclusive,
                engine_.currentAlgoLatencySamples(),
                curCapP,
                fastCapturePoll);
            telemetry_.ringTargetMs.store(lb.ringTargetMs, std::memory_order_relaxed);
            telemetry_.stagingMs.store(lb.stagingMs, std::memory_order_relaxed);
            telemetry_.dspAlgoMs.store(lb.dspAlgoMs, std::memory_order_relaxed);
            telemetry_.renderBufferMs.store(lb.renderBufferMs, std::memory_order_relaxed);
            telemetry_.captureLoopbackMs.store(lb.captureLoopbackMs, std::memory_order_relaxed);
            telemetry_.totalBridgeLatencyMs.store(lb.totalBridgeLatencyMs, std::memory_order_relaxed);
            telemetry_.totalLatencyMs.store(lb.totalE2ELatencyMs, std::memory_order_relaxed);
        }

        // Strict teardown order (Red Team #1 [MAJOR #10]): Stop + Release COM clients BEFORE CloseHandle(hEvent)!
        activeClient->Stop();
        if (exclEpVol && exclVolObs) exclEpVol->UnregisterControlChangeNotify(exclVolObs.Get());
        exclVolObs.Reset();
        exclEpVol.Reset();
        renderClient.Reset();
        activeClient.Reset();
        CloseHandle(hEvent);
        telemetry_.exclusiveActive.store(0, std::memory_order_relaxed);

        if (needReconnect) {
            telemetry_.deviceRecoveries.fetch_add(1, std::memory_order_relaxed);
            telemetry_.state.store(static_cast<int>(BridgeState::DeviceLost), std::memory_order_relaxed);
            waitInterruptible(static_cast<uint32_t>(backoffMs));
            backoffMs = std::min(backoffMs * 2, 2000);
        }
    }

    if (SUCCEEDED(hrCom)) CoUninitialize();
}

}  // namespace spatial
