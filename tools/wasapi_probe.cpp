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
#include <endpointvolume.h>
#include <functiondiscoverykeys_devpkey.h>
#include <tlhelp32.h>
#include <roapi.h>
#include <winstring.h>
#include <inspectable.h>

#include <chrono>
#include <cstdio>
#include <cstring>
#include <string>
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

static void probeLoopbackClock(IMMDevice* dev, const std::string& label, bool tryLowPeriodKeepalive) {
    std::printf("  -> Loopback Clock Test [%s] (tryLowPeriod=%s):\n",
                label.c_str(), tryLowPeriodKeepalive ? "YES" : "NO");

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

    if (tryLowPeriodKeepalive && SUCCEEDED(hrPeriod) && minP > 0 && minP < defP) {
        hr = renderKeepalive->InitializeSharedAudioStream(0, minP, mixFmt, nullptr);
        std::printf("     Keepalive InitializeSharedAudioStream(minP=%u): 0x%08lX\n", minP, hr);
        if (FAILED(hr)) {
            renderKeepalive->Release();
            dev->Activate(__uuidof(IAudioClient3), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(&renderKeepalive));
            hr = renderKeepalive->Initialize(AUDCLNT_SHAREMODE_SHARED, 0, 200000, 0, mixFmt, nullptr);
        }
    } else {
        hr = renderKeepalive->Initialize(AUDCLNT_SHAREMODE_SHARED, 0, 200000, 0, mixFmt, nullptr);
    }
    if (FAILED(hr)) {
        std::printf("     Keepalive Initialize failed: 0x%08lX\n", hr);
        CoTaskMemFree(mixFmt);
        renderKeepalive->Release();
        return;
    }

    IAudioRenderClient* rc = nullptr;
    UINT32 keepBufFrames = 0;
    renderKeepalive->GetBufferSize(&keepBufFrames);
    renderKeepalive->GetService(__uuidof(IAudioRenderClient), reinterpret_cast<void**>(&rc));
    if (rc) {
        BYTE* pData = nullptr;
        if (SUCCEEDED(rc->GetBuffer(keepBufFrames, &pData))) {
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
        CoTaskMemFree(mixFmt);
        renderKeepalive->Release();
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
        CoTaskMemFree(mixFmt);
        renderKeepalive->Release();
        return;
    }

    IAudioCaptureClient* cc = nullptr;
    loopbackClient->GetService(__uuidof(IAudioCaptureClient), reinterpret_cast<void**>(&cc));
    loopbackClient->Start();

    // Run for 2.0 seconds, pump silent keepalive and count loopback frames/packets
    uint64_t totalFrames = 0;
    uint32_t packets = 0, silentPackets = 0, discontPackets = 0;
    uint32_t minPkt = 999999, maxPkt = 0;
    auto t0 = std::chrono::steady_clock::now();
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
                totalFrames += frames;
                ++packets;
                if (frames < minPkt) minPkt = frames;
                if (frames > maxPkt) maxPkt = frames;
                if (flags & AUDCLNT_BUFFERFLAGS_SILENT) ++silentPackets;
                if (flags & AUDCLNT_BUFFERFLAGS_DATA_DISCONTINUITY) ++discontPackets;
                cc->ReleaseBuffer(frames);
            } else {
                break;
            }
        }
        Sleep(2);
    }
    double actualSec = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    double measuredRate = static_cast<double>(totalFrames) / actualSec;
    std::printf("     2.0s Result: frames=%llu (%.1f Hz vs nominal %lu Hz), packets=%u (min=%u, max=%u, avg=%.1fms), silent=%u, discont=%u\n",
                totalFrames, measuredRate, loopFmt->nSamplesPerSec, packets,
                packets ? minPkt : 0, maxPkt,
                packets ? (1000.0 * actualSec / packets) : 0.0,
                silentPackets, discontPackets);

    loopbackClient->Stop();
    renderKeepalive->Stop();
    if (cc) cc->Release();
    if (rc) rc->Release();
    CoTaskMemFree(loopFmt);
    CoTaskMemFree(mixFmt);
    loopbackClient->Release();
    renderKeepalive->Release();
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

int main() {
    SetConsoleOutputCP(CP_UTF8);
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

        if (fUtf8.find("SMSL") != std::string::npos || isDefault) {
            std::printf("     Physical check: RAW=%s, 48kFloatSupported=%s\n",
                        rawOk ? "YES" : "NO", autoConv48Ok ? "YES" : "NO");
            checkFxRegistry(id);
        }

        bool isCandidateVirtual =
            (fUtf8.find("CABLE Input") != std::string::npos) ||
            (fUtf8.find("VBMatrix In 1") != std::string::npos) ||
            (fUtf8.find("Voicemeeter Input") != std::string::npos) ||
            (fUtf8.find("Voicemeeter AUX Input") != std::string::npos);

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
