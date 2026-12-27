// Phase 0 Empirical Diagnostic Probe for SpatialStage
// Strictly read-only / self-contained: inspects active audio endpoints,
// IAudioClient3 minimal periods, AUDCLNT_STREAMOPTIONS_RAW, headless loopback
// clocking on virtual sinks, active VB processes, and IAudioPolicyConfigFactory
// COM round-trip strictly on our own probe PID.

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <avrt.h>
#include <endpointvolume.h>
#include <functiondiscoverykeys_devpkey.h>
#include <ksmedia.h>
#include <tlhelp32.h>
#include <roapi.h>
#include <winstring.h>
#include <inspectable.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <unordered_map>
#include <vector>

#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "advapi32.lib")
#pragma comment(lib, "runtimeobject.lib")
#pragma comment(lib, "avrt.lib")

// Win10 21H2 / Win11 21H2-24H2+ IAudioPolicyConfigFactory
static const GUID IID_IAudioPolicyConfigFactoryVariantFor21H2 = {
    0xab3d4648, 0xe242, 0x459f, {0xb0, 0x2f, 0x54, 0x1c, 0x70, 0x30, 0x63, 0x24}
};
static const GUID IID_IAudioPolicyConfigFactoryDownlevel = {
    0x2a59116d, 0x6c4f, 0x45e0, {0xa7, 0x4f, 0x70, 0x7e, 0x3f, 0xef, 0x92, 0x58}
};

struct IAudioPolicyConfigFactory21H2 : public IInspectable {
    virtual HRESULT STDMETHODCALLTYPE __v06() = 0;
    virtual HRESULT STDMETHODCALLTYPE __v07() = 0;
    virtual HRESULT STDMETHODCALLTYPE __v08() = 0;
    virtual HRESULT STDMETHODCALLTYPE __v09() = 0;
    virtual HRESULT STDMETHODCALLTYPE __v10() = 0;
    virtual HRESULT STDMETHODCALLTYPE __v11() = 0;
    virtual HRESULT STDMETHODCALLTYPE __v12() = 0;
    virtual HRESULT STDMETHODCALLTYPE __v13() = 0;
    virtual HRESULT STDMETHODCALLTYPE __v14() = 0;
    virtual HRESULT STDMETHODCALLTYPE __v15() = 0;
    virtual HRESULT STDMETHODCALLTYPE __v16() = 0;
    virtual HRESULT STDMETHODCALLTYPE __v17() = 0;
    virtual HRESULT STDMETHODCALLTYPE __v18() = 0;
    virtual HRESULT STDMETHODCALLTYPE __v19() = 0;
    virtual HRESULT STDMETHODCALLTYPE __v20() = 0;
    virtual HRESULT STDMETHODCALLTYPE __v21() = 0;
    virtual HRESULT STDMETHODCALLTYPE __v22() = 0;
    virtual HRESULT STDMETHODCALLTYPE __v23() = 0;
    virtual HRESULT STDMETHODCALLTYPE __v24() = 0;
    // Slot 25: SetPersistedDefaultAudioEndpoint
    virtual HRESULT STDMETHODCALLTYPE SetPersistedDefaultAudioEndpoint(
        DWORD processId, EDataFlow flow, ERole role, HSTRING deviceId) = 0;
    // Slot 26: GetPersistedDefaultAudioEndpoint
    virtual HRESULT STDMETHODCALLTYPE GetPersistedDefaultAudioEndpoint(
        DWORD processId, EDataFlow flow, ERole role, HSTRING* deviceId) = 0;
    // Slot 27: ClearAllPersistedApplicationDefaultEndpoints
    virtual HRESULT STDMETHODCALLTYPE ClearAllPersistedApplicationDefaultEndpoints() = 0;
};

static std::string wideToUtf8(const std::wstring& w) {
    if (w.empty()) return {};
    int sz = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    std::string out(static_cast<size_t>(sz), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), out.data(), sz, nullptr, nullptr);
    return out;
}

static std::wstring getDeviceProp(IMMDevice* dev, const PROPERTYKEY& key) {
    IPropertyStore* store = nullptr;
    std::wstring res;
    if (SUCCEEDED(dev->OpenPropertyStore(STGM_READ, &store)) && store) {
        PROPVARIANT pv;
        PropVariantInit(&pv);
        if (SUCCEEDED(store->GetValue(key, &pv)) && pv.vt == VT_LPWSTR && pv.pwszVal) {
            res = pv.pwszVal;
        }
        PropVariantClear(&pv);
        store->Release();
    }
    return res;
}

static void checkRunningAudioHosts() {
    std::printf("\n=== 1. Running Audio/Virtual Host Processes ===\n");
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return;
    PROCESSENTRY32W pe{};
    pe.dwSize = sizeof(pe);
    const wchar_t* targets[] = {
        L"vbmatrix", L"voicemeeter", L"quickdolby", L"spotify", L"reaper", L"cantabile", L"equalizerapo"
    };
    bool any = false;
    if (Process32FirstW(snap, &pe)) {
        do {
            std::wstring lower = pe.szExeFile;
            for (auto& c : lower) c = towlower(c);
            for (const wchar_t* t : targets) {
                if (lower.find(t) != std::wstring::npos) {
                    std::printf("  RUNNING: %s (PID %lu)\n", wideToUtf8(pe.szExeFile).c_str(), pe.th32ProcessID);
                    any = true;
                    break;
                }
            }
        } while (Process32NextW(snap, &pe));
    }
    if (!any) std::printf("  (None of VBMatrix/Voicemeeter/QuickDolby/Spotify/REAPER currently running)\n");
    CloseHandle(snap);
}

struct ProbeMmcssGuard {
    HANDLE h = nullptr;
    explicit ProbeMmcssGuard(const wchar_t* name) {
        DWORD idx = 0;
        h = AvSetMmThreadCharacteristicsW(name, &idx);
        if (h) AvSetMmThreadPriority(h, AVRT_PRIORITY_CRITICAL);
    }
    ~ProbeMmcssGuard() {
        if (h) AvRevertMmThreadCharacteristics(h);
    }
};

static WAVEFORMATEXTENSIBLE makeProbeExtFormat(int channels, int sr, int bits, int validBits, bool isFloat, DWORD mask) {
    WAVEFORMATEXTENSIBLE wfx{};
    wfx.Format.wFormatTag = WAVE_FORMAT_EXTENSIBLE;
    wfx.Format.nChannels = static_cast<WORD>(channels);
    wfx.Format.nSamplesPerSec = static_cast<DWORD>(sr);
    wfx.Format.wBitsPerSample = static_cast<WORD>(bits);
    wfx.Format.nBlockAlign = static_cast<WORD>(channels * (bits / 8));
    wfx.Format.nAvgBytesPerSec = static_cast<DWORD>(sr) * wfx.Format.nBlockAlign;
    wfx.Format.cbSize = sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX);
    wfx.Samples.wValidBitsPerSample = static_cast<WORD>(validBits);
    wfx.dwChannelMask = mask;
    wfx.SubFormat = isFloat ? KSDATAFORMAT_SUBTYPE_IEEE_FLOAT : KSDATAFORMAT_SUBTYPE_PCM;
    return wfx;
}

static WAVEFORMATEX makeProbeLegacyPcmFormat(int channels, int sr, int bits) {
    WAVEFORMATEX wfx{};
    wfx.wFormatTag = WAVE_FORMAT_PCM;
    wfx.nChannels = static_cast<WORD>(channels);
    wfx.nSamplesPerSec = static_cast<DWORD>(sr);
    wfx.wBitsPerSample = static_cast<WORD>(bits);
    wfx.nBlockAlign = static_cast<WORD>(channels * (bits / 8));
    wfx.nAvgBytesPerSec = static_cast<DWORD>(sr) * wfx.nBlockAlign;
    wfx.cbSize = 0;
    return wfx;
}

static DWORD defaultMaskForCh(int ch) {
    if (ch == 2) return SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT;
    if (ch == 6) return KSAUDIO_SPEAKER_5POINT1;
    if (ch == 8) return KSAUDIO_SPEAKER_7POINT1_SURROUND;
    return SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT;
}

// PKEY_AudioEngine_DeviceFormat ({f19f064d-082c-4e27-bc73-6882a1bb8e4c}, 0) — defined inline to avoid INITGUID/CMake link changes
static const PROPERTYKEY kPkeyAudioEngineDeviceFormat = {
    { 0xf19f064d, 0x082c, 0x4e27, { 0xbc, 0x73, 0x68, 0x82, 0xa1, 0xbb, 0x8e, 0x4c } }, 0
};

static void probePhysicalExclusiveReadOnly(IMMDevice* dev, const std::string& label, int mixCh, bool allowLiveInit) {
    std::printf("     [Exclusive Read-Only Probe: %s]\n", label.c_str());

    // 1. Hardware volume/mute support (CRITICAL for Exclusive Mode ear-safety!)
    IAudioEndpointVolume* epVol = nullptr;
    if (SUCCEEDED(dev->Activate(__uuidof(IAudioEndpointVolume), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(&epVol))) && epVol) {
        DWORD hwMask = 0;
        if (SUCCEEDED(epVol->QueryHardwareSupport(&hwMask))) {
            std::printf("       EndpointVolume HW Support: mask=0x%lX (HW_VOL=%s, HW_MUTE=%s, HW_METER=%s)\n",
                        hwMask,
                        (hwMask & ENDPOINT_HARDWARE_SUPPORT_VOLUME) ? "YES" : "NO",
                        (hwMask & ENDPOINT_HARDWARE_SUPPORT_MUTE) ? "YES" : "NO",
                        (hwMask & ENDPOINT_HARDWARE_SUPPORT_METER) ? "YES" : "NO");
        }
        epVol->Release();
    }

    // 2. Device default format from property store (PKEY_AudioEngine_DeviceFormat)
    IPropertyStore* store = nullptr;
    if (SUCCEEDED(dev->OpenPropertyStore(STGM_READ, &store)) && store) {
        PROPVARIANT pv;
        PropVariantInit(&pv);
        if (SUCCEEDED(store->GetValue(kPkeyAudioEngineDeviceFormat, &pv)) &&
            pv.vt == VT_BLOB && pv.blob.cbSize >= sizeof(WAVEFORMATEX) && pv.blob.pBlobData) {
            const auto* wf = reinterpret_cast<const WAVEFORMATEX*>(pv.blob.pBlobData);
            WORD validBits = wf->wBitsPerSample;
            const char* subName = (wf->wFormatTag == WAVE_FORMAT_IEEE_FLOAT) ? "FLOAT" : "PCM";
            if (wf->wFormatTag == WAVE_FORMAT_EXTENSIBLE && pv.blob.cbSize >= sizeof(WAVEFORMATEXTENSIBLE)) {
                const auto* wfe = reinterpret_cast<const WAVEFORMATEXTENSIBLE*>(pv.blob.pBlobData);
                validBits = wfe->Samples.wValidBitsPerSample;
                subName = (wfe->SubFormat == KSDATAFORMAT_SUBTYPE_IEEE_FLOAT) ? "EXT_FLOAT" : "EXT_PCM";
            }
            std::printf("       PKEY_AudioEngine_DeviceFormat: %uch %luHz %ubit (valid=%u) %s\n",
                        wf->nChannels, wf->nSamplesPerSec, wf->wBitsPerSample, validBits, subName);
        }
        PropVariantClear(&pv);
        store->Release();
    }

    // 3. GetDevicePeriod & IsFormatSupported(EXCLUSIVE, ..., nullptr) — strictly read-only!
    IAudioClient* ac = nullptr;
    if (FAILED(dev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(&ac))) || !ac) {
        std::printf("       Activate(IAudioClient) failed\n");
        return;
    }

    REFERENCE_TIME hnsDef = 0, hnsMin = 0;
    if (SUCCEEDED(ac->GetDevicePeriod(&hnsDef, &hnsMin))) {
        std::printf("       GetDevicePeriod: default=%.2fms (%lld hns), min=%.2fms (%lld hns, %lld frames @ 48k)\n",
                    hnsDef / 10000.0, static_cast<long long>(hnsDef),
                    hnsMin / 10000.0, static_cast<long long>(hnsMin),
                    static_cast<long long>(std::llround(48000.0 * static_cast<double>(hnsMin) / 10000000.0)));
    }

    const int testCh = (mixCh >= 8) ? 8 : ((mixCh >= 6) ? 6 : 2);
    auto checkFmt = [&](const char* name, const WAVEFORMATEX* fmt) -> bool {
        // Per MSDN: Exclusive IsFormatSupported MUST pass ppClosestMatch == nullptr!
        const HRESULT hr = ac->IsFormatSupported(AUDCLNT_SHAREMODE_EXCLUSIVE, fmt, nullptr);
        std::printf("       Exclusive 48k/%dch %-18s: %s (0x%08lX)\n",
                    testCh, name, (hr == S_OK) ? "SUPPORTED" : "no", hr);
        return hr == S_OK;
    };

    const DWORD mask = defaultMaskForCh(testCh);
    WAVEFORMATEXTENSIBLE f32  = makeProbeExtFormat(testCh, 48000, 32, 32, true,  mask);
    WAVEFORMATEXTENSIBLE i32  = makeProbeExtFormat(testCh, 48000, 32, 32, false, mask);
    WAVEFORMATEXTENSIBLE i24c = makeProbeExtFormat(testCh, 48000, 32, 24, false, mask);
    WAVEFORMATEXTENSIBLE i24p = makeProbeExtFormat(testCh, 48000, 24, 24, false, mask);
    WAVEFORMATEX         l24p = makeProbeLegacyPcmFormat(testCh, 48000, 24);
    WAVEFORMATEXTENSIBLE i16  = makeProbeExtFormat(testCh, 48000, 16, 16, false, mask);
    WAVEFORMATEX         l16  = makeProbeLegacyPcmFormat(testCh, 48000, 16);

    const WAVEFORMATEX* firstOk = nullptr;
    const char* firstOkName = nullptr;
    if (checkFmt("float32 (EXT)", &f32.Format) && !firstOk)    { firstOk = &f32.Format; firstOkName = "float32"; }
    if (checkFmt("int32 (EXT)", &i32.Format) && !firstOk)      { firstOk = &i32.Format; firstOkName = "int32"; }
    if (checkFmt("int24-in-32 (EXT)", &i24c.Format) && !firstOk){ firstOk = &i24c.Format; firstOkName = "int24-in-32"; }
    if (checkFmt("int24-packed (EXT)", &i24p.Format) && !firstOk){ firstOk = &i24p.Format; firstOkName = "int24-packed(EXT)"; }
    if (testCh == 2 && checkFmt("int24-packed (PCM)", &l24p) && !firstOk){ firstOk = &l24p; firstOkName = "int24-packed(PCM)"; }
    if (checkFmt("int16 (EXT)", &i16.Format) && !firstOk)      { firstOk = &i16.Format; firstOkName = "int16(EXT)"; }
    if (testCh == 2 && checkFmt("int16 (PCM)", &l16) && !firstOk){ firstOk = &l16; firstOkName = "int16(PCM)"; }

    ac->Release();

    // 4. Optional LIVE Exclusive Initialize alignment test (ONLY when --probe-exclusive-init is passed!)
    if (allowLiveInit && firstOk) {
        const REFERENCE_TIME reqHns = std::max<REFERENCE_TIME>(hnsMin, 30000); // >= 3.0 ms floor
        IAudioClient* acLive = nullptr;
        if (SUCCEEDED(dev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(&acLive))) && acLive) {
            HRESULT hr = acLive->Initialize(AUDCLNT_SHAREMODE_EXCLUSIVE, AUDCLNT_STREAMFLAGS_EVENTCALLBACK,
                                            reqHns, reqHns, firstOk, nullptr);
            if (hr == AUDCLNT_E_BUFFER_SIZE_NOT_ALIGNED) {
                UINT32 alignedFrames = 0;
                if (SUCCEEDED(acLive->GetBufferSize(&alignedFrames)) && alignedFrames > 0) {
                    const REFERENCE_TIME hnsAligned = static_cast<REFERENCE_TIME>(
                        std::llround(10000000.0 * static_cast<double>(alignedFrames) / 48000.0));
                    acLive->Release();
                    acLive = nullptr;
                    if (SUCCEEDED(dev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(&acLive))) && acLive) {
                        hr = acLive->Initialize(AUDCLNT_SHAREMODE_EXCLUSIVE, AUDCLNT_STREAMFLAGS_EVENTCALLBACK,
                                                hnsAligned, hnsAligned, firstOk, nullptr);
                    }
                }
            }
            if (SUCCEEDED(hr) && acLive) {
                UINT32 bufF = 0;
                acLive->GetBufferSize(&bufF);
                std::printf("       [LIVE Exclusive Init (%s)]: SUCCESS! bufFrames=%u (%.2fms period, %.2fms 2x ping-pong)\n",
                            firstOkName, bufF, 1000.0 * bufF / 48000.0, 2000.0 * bufF / 48000.0);
            } else {
                std::printf("       [LIVE Exclusive Init (%s)]: FAILED hr=0x%08lX\n", firstOkName, hr);
            }
            if (acLive) acLive->Release();
        }
    }
}

static void probeLoopbackClock(IMMDevice* dev, const std::string& label, bool tryLowPeriodKeepalive) {
    std::printf("  -> Loopback Clock Test [%s] (tryLowPeriod=%s):\n",
                label.c_str(), tryLowPeriodKeepalive ? "YES(EVENTCALLBACK)" : "NO(Legacy 30ms)");

    ProbeMmcssGuard mmcss(L"Pro Audio");
    IAudioClient3* renderKeepalive = nullptr;
    IAudioClient* loopbackClient = nullptr;
    WAVEFORMATEX* mixFmt = nullptr;
    HRESULT hr = dev->Activate(__uuidof(IAudioClient3), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(&renderKeepalive));
    if (FAILED(hr) || !renderKeepalive) {
        std::printf("     Activate(IAudioClient3 keepalive) failed: 0x%08lX\n", hr);
        return;
    }
    hr = renderKeepalive->GetMixFormat(&mixFmt);
    if (FAILED(hr) || !mixFmt) {
        std::printf("     GetMixFormat failed: 0x%08lX\n", hr);
        renderKeepalive->Release();
        return;
    }

    UINT32 defP = 0, fundP = 0, minP = 0, maxP = 0;
    HRESULT hrPeriod = renderKeepalive->GetSharedModeEnginePeriod(mixFmt, &defP, &fundP, &minP, &maxP);
    if (SUCCEEDED(hrPeriod)) {
        std::printf("     EnginePeriod: default=%u (%.2fms), min=%u (%.2fms), fund=%u, max=%u\n",
                    defP, 1000.0 * defP / mixFmt->nSamplesPerSec,
                    minP, 1000.0 * minP / mixFmt->nSamplesPerSec, fundP, maxP);
    } else {
        std::printf("     GetSharedModeEnginePeriod failed: 0x%08lX\n", hrPeriod);
    }

    HANDLE hKeepEvent = nullptr;
    bool usingEventKeepalive = false;
    if (tryLowPeriodKeepalive && SUCCEEDED(hrPeriod) && minP > 0 && minP < defP) {
        hr = renderKeepalive->InitializeSharedAudioStream(AUDCLNT_STREAMFLAGS_EVENTCALLBACK, minP, mixFmt, nullptr);
        std::printf("     Keepalive InitializeSharedAudioStream(EVENTCALLBACK, minP=%u): 0x%08lX\n", minP, hr);
        if (SUCCEEDED(hr)) {
            hKeepEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
            if (hKeepEvent && SUCCEEDED(renderKeepalive->SetEventHandle(hKeepEvent))) {
                usingEventKeepalive = true;
            } else {
                hr = E_FAIL;
                if (hKeepEvent) { CloseHandle(hKeepEvent); hKeepEvent = nullptr; }
            }
        }
        if (FAILED(hr)) {
            // Per MSDN: MUST release and freshly Activate after failed Initialize!
            renderKeepalive->Release();
            renderKeepalive = nullptr;
            if (SUCCEEDED(dev->Activate(__uuidof(IAudioClient3), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(&renderKeepalive))) && renderKeepalive) {
                hr = renderKeepalive->Initialize(AUDCLNT_SHAREMODE_SHARED, 0, 300000, 0, mixFmt, nullptr);
            }
        }
    } else {
        hr = renderKeepalive->Initialize(AUDCLNT_SHAREMODE_SHARED, 0, 300000, 0, mixFmt, nullptr);
    }
    if (FAILED(hr) || !renderKeepalive) {
        std::printf("     Keepalive Initialize failed: 0x%08lX\n", hr);
        if (hKeepEvent) CloseHandle(hKeepEvent);
        CoTaskMemFree(mixFmt);
        if (renderKeepalive) renderKeepalive->Release();
        return;
    }

    IAudioRenderClient* rc = nullptr;
    UINT32 keepBufFrames = 0;
    renderKeepalive->GetBufferSize(&keepBufFrames);
    renderKeepalive->GetService(__uuidof(IAudioRenderClient), reinterpret_cast<void**>(&rc));
    if (rc) {
        BYTE* pData = nullptr;
        if (SUCCEEDED(rc->GetBuffer(keepBufFrames, &pData))) {
            renderKeepalive->GetBufferSize(&keepBufFrames);
            rc->ReleaseBuffer(keepBufFrames, AUDCLNT_BUFFERFLAGS_SILENT);
        }
    }
    hr = renderKeepalive->Start();
    if (FAILED(hr)) {
        std::printf("     Keepalive Start failed: 0x%08lX\n", hr);
    }

    // Now open WASAPI Render Loopback client
    hr = dev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(&loopbackClient));
    if (FAILED(hr) || !loopbackClient) {
        std::printf("     Activate(Loopback) failed: 0x%08lX\n", hr);
        renderKeepalive->Stop();
        if (rc) rc->Release();
        renderKeepalive->Release();
        if (hKeepEvent) CloseHandle(hKeepEvent);
        CoTaskMemFree(mixFmt);
        return;
    }

    WAVEFORMATEX* loopFmt = nullptr;
    loopbackClient->GetMixFormat(&loopFmt);
    hr = loopbackClient->Initialize(AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_LOOPBACK, 400000, 0, loopFmt, nullptr);
    if (FAILED(hr)) {
        std::printf("     Loopback Initialize failed: 0x%08lX\n", hr);
        CoTaskMemFree(loopFmt);
        loopbackClient->Release();
        renderKeepalive->Stop();
        if (rc) rc->Release();
        renderKeepalive->Release();
        if (hKeepEvent) CloseHandle(hKeepEvent);
        CoTaskMemFree(mixFmt);
        return;
    }

    IAudioCaptureClient* cc = nullptr;
    loopbackClient->GetService(__uuidof(IAudioCaptureClient), reinterpret_cast<void**>(&cc));
    loopbackClient->Start();

    HANDLE hHiResTimer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    LARGE_INTEGER due500us{};
    due500us.QuadPart = -5000LL; // 0.5 ms

    uint64_t totalFrames = 0;
    uint32_t packets = 0, silentPackets = 0, discontPackets = 0;
    uint32_t minPkt = 999999, maxPkt = 0;
    std::unordered_map<uint32_t, uint32_t> pktHist;
    std::vector<double> interArrivalMs;
    interArrivalMs.reserve(1024);

    auto t0 = std::chrono::steady_clock::now();
    auto lastPktTime = t0;
    bool haveLastPkt = false;

    while (true) {
        auto now = std::chrono::steady_clock::now();
        double elapsed = std::chrono::duration<double>(now - t0).count();
        if (elapsed >= 2.0) break;

        // Pump keepalive
        if (rc) {
            UINT32 pad = 0;
            if (SUCCEEDED(renderKeepalive->GetCurrentPadding(&pad)) && keepBufFrames > pad) {
                UINT32 avail = keepBufFrames - pad;
                BYTE* p = nullptr;
                if (avail > 0 && SUCCEEDED(rc->GetBuffer(avail, &p))) {
                    rc->ReleaseBuffer(avail, AUDCLNT_BUFFERFLAGS_SILENT);
                }
            }
        }

        // Drain loopback
        UINT32 pktLen = 0;
        while (cc && SUCCEEDED(cc->GetNextPacketSize(&pktLen)) && pktLen > 0) {
            BYTE* p = nullptr;
            UINT32 frames = 0;
            DWORD flags = 0;
            if (SUCCEEDED(cc->GetBuffer(&p, &frames, &flags, nullptr, nullptr))) {
                auto pktNow = std::chrono::steady_clock::now();
                if (haveLastPkt) {
                    interArrivalMs.push_back(std::chrono::duration<double, std::milli>(pktNow - lastPktTime).count());
                }
                lastPktTime = pktNow;
                haveLastPkt = true;

                totalFrames += frames;
                ++packets;
                ++pktHist[frames];
                if (frames < minPkt) minPkt = frames;
                if (frames > maxPkt) maxPkt = frames;
                if (flags & AUDCLNT_BUFFERFLAGS_SILENT) ++silentPackets;
                if (flags & AUDCLNT_BUFFERFLAGS_DATA_DISCONTINUITY) ++discontPackets;
                cc->ReleaseBuffer(frames);
            } else {
                break;
            }
        }

        if (hHiResTimer) {
            SetWaitableTimer(hHiResTimer, &due500us, 0, nullptr, nullptr, FALSE);
            if (usingEventKeepalive && hKeepEvent) {
                HANDLE waits[2] = { hKeepEvent, hHiResTimer };
                WaitForMultipleObjects(2, waits, FALSE, 15);
            } else {
                WaitForSingleObject(hHiResTimer, 15);
            }
        } else if (usingEventKeepalive && hKeepEvent) {
            WaitForSingleObject(hKeepEvent, 10);
        } else {
            Sleep(1);
        }
    }
    double actualSec = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    double measuredRate = static_cast<double>(totalFrames) / actualSec;

    uint32_t modePkt = 0, modeCnt = 0;
    for (const auto& kv : pktHist) {
        if (kv.second > modeCnt) { modeCnt = kv.second; modePkt = kv.first; }
    }
    double p50 = 0.0, p95 = 0.0, p99 = 0.0, pMax = 0.0;
    if (!interArrivalMs.empty()) {
        std::sort(interArrivalMs.begin(), interArrivalMs.end());
        auto pct = [&](double q) {
            size_t idx = static_cast<size_t>(std::min<double>(static_cast<double>(interArrivalMs.size() - 1),
                                                               std::floor(q * static_cast<double>(interArrivalMs.size() - 1))));
            return interArrivalMs[idx];
        };
        p50 = pct(0.50); p95 = pct(0.95); p99 = pct(0.99); pMax = interArrivalMs.back();
    }

    std::printf("     2.0s Result (keepBuf=%u, ev=%d): frames=%llu (%.1f Hz vs %lu Hz), pkts=%u (mode=%u, min=%u, max=%u), dt[p50=%.2f p95=%.2f p99=%.2f max=%.2f ms], silent=%u, discont=%u\n",
                keepBufFrames, usingEventKeepalive ? 1 : 0,
                totalFrames, measuredRate, loopFmt->nSamplesPerSec, packets,
                modePkt, packets ? minPkt : 0, maxPkt,
                p50, p95, p99, pMax,
                silentPackets, discontPackets);

    loopbackClient->Stop();
    renderKeepalive->Stop();
    if (cc) cc->Release();
    if (rc) rc->Release();
    CoTaskMemFree(loopFmt);
    CoTaskMemFree(mixFmt);
    loopbackClient->Release();
    renderKeepalive->Release();
    if (hHiResTimer) CloseHandle(hHiResTimer);
    if (hKeepEvent) CloseHandle(hKeepEvent);
}

static void checkFxRegistry(const std::wstring& devId) {
    // Extract {guid} from {0.0.0.00000000}.{guid}
    auto dot = devId.rfind(L'.');
    if (dot == std::wstring::npos) return;
    std::wstring guid = devId.substr(dot + 1);
    std::wstring regPath = L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\MMDevices\\Audio\\Render\\" + guid + L"\\FxProperties";
    HKEY hKey = nullptr;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, regPath.c_str(), 0, KEY_READ, &hKey) == ERROR_SUCCESS) {
        DWORD idx = 0;
        wchar_t valName[256];
        BYTE data[1024];
        bool foundEapo = false, foundSpatial = false;
        while (true) {
            DWORD nameLen = 256, dataLen = sizeof(data), type = 0;
            LONG r = RegEnumValueW(hKey, idx++, valName, &nameLen, nullptr, &type, data, &dataLen);
            if (r != ERROR_SUCCESS) break;
            if (type == REG_SZ || type == REG_MULTI_SZ) {
                std::wstring s(reinterpret_cast<const wchar_t*>(data), dataLen / sizeof(wchar_t));
                for (auto& c : s) c = towlower(c);
                // Equalizer APO CLSID: {eacd2258-fcac-4ff4-b36d-419e924a6d79}
                if (s.find(L"eacd2258-fcac-4ff4-b36d-419e924a6d79") != std::wstring::npos) foundEapo = true;
                if (s.find(L"dolby") != std::wstring::npos || s.find(L"spatial") != std::wstring::npos) foundSpatial = true;
            }
            std::wstring vn(valName);
            for (auto& c : vn) c = towlower(c);
            // PKEY_AudioEndpoint_Disable_SysFx: {1da5d803-d492-4edd-8c23-e0c0ffee7f0e},5
            if (vn.find(L"1da5d803-d492-4edd-8c23-e0c0ffee7f0e},5") != std::wstring::npos && type == REG_DWORD) {
                DWORD disableFx = *reinterpret_cast<DWORD*>(data);
                std::printf("     Disable_SysFx=%lu (%s)\n", disableFx, disableFx ? "Enhancements OFF" : "Enhancements ON");
            }
        }
        if (foundEapo) std::printf("     [!] EqualizerAPO CLSID detected in FxProperties!\n");
        if (foundSpatial) std::printf("     [!] Spatial/Dolby string detected in FxProperties!\n");
        RegCloseKey(hKey);
    }
}

static void probeAudioPolicyConfig(const std::wstring& targetVirtualDevId) {
    std::printf("\n=== 3. IAudioPolicyConfigFactory COM Self-Test (Win11 Build) ===\n");
    HRESULT hr = RoInitialize(RO_INIT_MULTITHREADED);
    bool roInitOk = SUCCEEDED(hr);
    std::printf("  RoInitialize: 0x%08lX\n", hr);

    const wchar_t* className = L"Windows.Media.Internal.AudioPolicyConfig";
    HSTRING hClass = nullptr;
    WindowsCreateString(className, static_cast<UINT32>(wcslen(className)), &hClass);

    IAudioPolicyConfigFactory21H2* factory = nullptr;
    hr = RoGetActivationFactory(hClass, IID_IAudioPolicyConfigFactoryVariantFor21H2, reinterpret_cast<void**>(&factory));
    std::printf("  RoGetActivationFactory(21H2+ IID): 0x%08lX (ptr=%p)\n", hr, static_cast<void*>(factory));
    WindowsDeleteString(hClass);

    if (SUCCEEDED(hr) && factory && !targetVirtualDevId.empty()) {
        DWORD selfPid = GetCurrentProcessId();
        std::wstring devInterface = L"\\\\?\\SWD#MMDEVAPI#" + targetVirtualDevId + L"#{e6327cad-dcec-4949-ae8a-991e976a79d2}";
        HSTRING hDev = nullptr;
        WindowsCreateString(devInterface.c_str(), static_cast<UINT32>(devInterface.size()), &hDev);

        HSTRING hBefore = nullptr;
        HRESULT hrGet0 = factory->GetPersistedDefaultAudioEndpoint(selfPid, eRender, eMultimedia, &hBefore);
        std::printf("  GetPersisted(self BEFORE): hr=0x%08lX, val='%s'\n", hrGet0,
                    hBefore ? wideToUtf8(WindowsGetStringRawBuffer(hBefore, nullptr)).c_str() : "(null)");
        if (hBefore) WindowsDeleteString(hBefore);

        HRESULT hrSetC = factory->SetPersistedDefaultAudioEndpoint(selfPid, eRender, eConsole, hDev);
        HRESULT hrSetM = factory->SetPersistedDefaultAudioEndpoint(selfPid, eRender, eMultimedia, hDev);
        std::printf("  SetPersisted(self -> virtual): eConsole=0x%08lX, eMultimedia=0x%08lX\n", hrSetC, hrSetM);

        HSTRING hAfter = nullptr;
        HRESULT hrGet1 = factory->GetPersistedDefaultAudioEndpoint(selfPid, eRender, eMultimedia, &hAfter);
        std::printf("  GetPersisted(self AFTER):  hr=0x%08lX, val='%s'\n", hrGet1,
                    hAfter ? wideToUtf8(WindowsGetStringRawBuffer(hAfter, nullptr)).c_str() : "(null)");
        if (hAfter) WindowsDeleteString(hAfter);

        // Cleanly restore self to nullptr!
        HRESULT hrClrC = factory->SetPersistedDefaultAudioEndpoint(selfPid, eRender, eConsole, nullptr);
        HRESULT hrClrM = factory->SetPersistedDefaultAudioEndpoint(selfPid, eRender, eMultimedia, nullptr);
        std::printf("  ResetPersisted(self -> null): eConsole=0x%08lX, eMultimedia=0x%08lX\n", hrClrC, hrClrM);

        WindowsDeleteString(hDev);
        factory->Release();
    }
    if (roInitOk) RoUninitialize();
}

int main(int argc, char** argv) {
    SetConsoleOutputCP(CP_UTF8);
    bool allowLiveExclusiveInit = false;
    for (int a = 1; a < argc; ++a) {
        if (std::strcmp(argv[a], "--probe-exclusive-init") == 0) {
            allowLiveExclusiveInit = true;
        }
    }
    if (allowLiveExclusiveInit) {
        std::printf("[NOTE] --probe-exclusive-init enabled: will test live Exclusive Initialize on physical DACs!\n");
    }
    checkRunningAudioHosts();

    HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (FAILED(hr)) {
        std::printf("CoInitializeEx failed: 0x%08lX\n", hr);
        return 1;
    }

    IMMDeviceEnumerator* enumerator = nullptr;
    hr = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                          __uuidof(IMMDeviceEnumerator), reinterpret_cast<void**>(&enumerator));
    if (FAILED(hr) || !enumerator) {
        std::printf("MMDeviceEnumerator failed: 0x%08lX\n", hr);
        return 1;
    }

    IMMDevice* defRender = nullptr;
    std::wstring defId;
    if (SUCCEEDED(enumerator->GetDefaultAudioEndpoint(eRender, eMultimedia, &defRender)) && defRender) {
        LPWSTR id = nullptr;
        defRender->GetId(&id);
        if (id) { defId = id; CoTaskMemFree(id); }
        defRender->Release();
    }

    IMMDeviceCollection* col = nullptr;
    enumerator->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, &col);
    UINT count = 0;
    if (col) col->GetCount(&count);

    std::printf("\n=== 2. Active Render Endpoints (%u total) ===\n", count);
    std::wstring firstVirtualId;
    std::vector<std::pair<std::string, IMMDevice*>> virtualToTest;

    for (UINT i = 0; i < count; ++i) {
        IMMDevice* dev = nullptr;
        if (FAILED(col->Item(i, &dev)) || !dev) continue;
        LPWSTR rawId = nullptr;
        dev->GetId(&rawId);
        std::wstring id = rawId ? rawId : L"";
        if (rawId) CoTaskMemFree(rawId);

        std::wstring friendly = getDeviceProp(dev, PKEY_Device_FriendlyName);
        std::string fUtf8 = wideToUtf8(friendly);
        bool isDefault = (id == defId);

        // MixFormat
        IAudioClient3* ac3 = nullptr;
        int ch = 0, sr = 0, bits = 0;
        UINT32 defP = 0, minP = 0, fundP = 0, maxP = 0;
        bool rawOk = false, autoConv48Ok = false;
        if (SUCCEEDED(dev->Activate(__uuidof(IAudioClient3), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(&ac3))) && ac3) {
            WAVEFORMATEX* fmt = nullptr;
            if (SUCCEEDED(ac3->GetMixFormat(&fmt)) && fmt) {
                ch = fmt->nChannels;
                sr = fmt->nSamplesPerSec;
                bits = fmt->wBitsPerSample;
                ac3->GetSharedModeEnginePeriod(fmt, &defP, &fundP, &minP, &maxP);

                // Check RAW support on physical SMSL
                if (fUtf8.find("SMSL") != std::string::npos || isDefault) {
                    AudioClientProperties props{};
                    props.cbSize = sizeof(props);
                    props.bIsOffload = FALSE;
                    props.eCategory = AudioCategory_Media;
                    props.Options = AUDCLNT_STREAMOPTIONS_RAW;
                    HRESULT hrRaw = ac3->SetClientProperties(&props);
                    rawOk = SUCCEEDED(hrRaw);

                    // Test 48kHz float AUTOCONVERTPCM
                    WAVEFORMATEXTENSIBLE wf48{};
                    wf48.Format.wFormatTag = WAVE_FORMAT_EXTENSIBLE;
                    wf48.Format.nChannels = 2;
                    wf48.Format.nSamplesPerSec = 48000;
                    wf48.Format.wBitsPerSample = 32;
                    wf48.Format.nBlockAlign = 8;
                    wf48.Format.nAvgBytesPerSec = 48000 * 8;
                    wf48.Format.cbSize = 22;
                    wf48.Samples.wValidBitsPerSample = 32;
                    wf48.dwChannelMask = SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT;
                    wf48.SubFormat = KSDATAFORMAT_SUBTYPE_IEEE_FLOAT;
                    WAVEFORMATEX* closest = nullptr;
                    HRESULT hrSup = ac3->IsFormatSupported(AUDCLNT_SHAREMODE_SHARED, &wf48.Format, &closest);
                    if (closest) CoTaskMemFree(closest);
                    autoConv48Ok = (hrSup == S_OK || hrSup == S_FALSE);
                }
                CoTaskMemFree(fmt);
            }
            ac3->Release();
        }

        // Endpoint volume
        BOOL muted = FALSE;
        float volScalar = -1.0f;
        IAudioEndpointVolume* epVol = nullptr;
        if (SUCCEEDED(dev->Activate(__uuidof(IAudioEndpointVolume), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(&epVol))) && epVol) {
            epVol->GetMute(&muted);
            epVol->GetMasterVolumeLevelScalar(&volScalar);
            epVol->Release();
        }

        std::printf("[%02u]%s %s | %dch %dHz %dbit | vol=%.0f%% mute=%d | minP=%u(%.2fms) defP=%u(%.2fms)\n",
                    i, isDefault ? " [DEFAULT]" : "", fUtf8.c_str(), ch, sr, bits,
                    volScalar * 100.0f, muted ? 1 : 0,
                    minP, sr ? (1000.0 * minP / sr) : 0.0,
                    defP, sr ? (1000.0 * defP / sr) : 0.0);

        bool isCandidateVirtual =
            (fUtf8.find("CABLE Input") != std::string::npos) ||
            (fUtf8.find("VBMatrix In 1") != std::string::npos) ||
            (fUtf8.find("Voicemeeter Input") != std::string::npos) ||
            (fUtf8.find("Voicemeeter AUX Input") != std::string::npos);

        if (fUtf8.find("SMSL") != std::string::npos || (isDefault && !isCandidateVirtual)) {
            std::printf("     Physical check: RAW=%s, 48kFloatSupported=%s\n",
                        rawOk ? "YES" : "NO", autoConv48Ok ? "YES" : "NO");
            probePhysicalExclusiveReadOnly(dev, fUtf8, ch, allowLiveExclusiveInit);
            checkFxRegistry(id);
        }

        if (isCandidateVirtual) {
            if (firstVirtualId.empty()) firstVirtualId = id;
            checkFxRegistry(id);
            dev->AddRef();
            virtualToTest.push_back({fUtf8, dev});
        }
        dev->Release();
    }

    std::printf("\n=== 2b. Headless Virtual Sink Loopback Clock Probes ===\n");
    for (auto& kv : virtualToTest) {
        probeLoopbackClock(kv.second, kv.first, false);
        probeLoopbackClock(kv.second, kv.first, true);
        kv.second->Release();
    }

    if (col) col->Release();
    enumerator->Release();

    probeAudioPolicyConfig(firstVirtualId);

    CoUninitialize();
    return 0;
}
