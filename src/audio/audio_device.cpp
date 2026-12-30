#include "audio/audio_device.h"

#include <windows.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <endpointvolume.h>
#include <ksmedia.h>
#include <propsys.h>
#include <functiondiscoverykeys_devpkey.h>
#include <tlhelp32.h>
#include <wrl/client.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cwctype>
#include <memory>
#include <thread>

using Microsoft::WRL::ComPtr;

// Undocumented IPolicyConfig (stable Vista..Win11) for Global Mode & default-device restore
struct __declspec(uuid("f8679f50-850a-41cf-9c72-430f290290c8")) IPolicyConfig : public IUnknown {
    virtual HRESULT STDMETHODCALLTYPE GetMixFormat(PCWSTR, WAVEFORMATEX**) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetDeviceFormat(PCWSTR, INT, WAVEFORMATEX**) = 0;
    virtual HRESULT STDMETHODCALLTYPE ResetDeviceFormat(PCWSTR) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetDeviceFormat(PCWSTR, WAVEFORMATEX*, WAVEFORMATEX*) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetProcessingPeriod(PCWSTR, INT, PINT64, PINT64) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetProcessingPeriod(PCWSTR, PINT64) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetShareMode(PCWSTR, struct DeviceShareMode*) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetShareMode(PCWSTR, struct DeviceShareMode*) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetPropertyValue(PCWSTR, const PROPERTYKEY&, PROPVARIANT*) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetPropertyValue(PCWSTR, const PROPERTYKEY&, PROPVARIANT*) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetDefaultEndpoint(PCWSTR wszDeviceId, ERole eRole) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetEndpointVisibility(PCWSTR, INT) = 0;
};
static const CLSID kClsidPolicyConfigClient = {
    0x870af99c, 0x171d, 0x4f9e, {0xaf, 0x0d, 0xe6, 0x3d, 0xf4, 0x0c, 0x2b, 0xc9}
};
static const GUID kVolMirrorEventContext = {
    0x7c1d4a88, 0x39b1, 0x4d7e, {0xa2, 0x18, 0x5c, 0x44, 0x91, 0xe0, 0x22, 0x7b}
};

namespace spatial {

namespace {

std::wstring toLowerW(std::wstring s) {
    for (auto& ch : s) ch = static_cast<wchar_t>(std::towlower(ch));
    return s;
}

bool containsCI(const std::wstring& hay, const wchar_t* needle) {
    return toLowerW(hay).find(toLowerW(needle)) != std::wstring::npos;
}

std::wstring extractGuidFromEndpointId(const std::wstring& id) {
    const size_t open = id.rfind(L'{');
    const size_t close = id.rfind(L'}');
    if (open != std::wstring::npos && close != std::wstring::npos && close > open) {
        return id.substr(open, close - open + 1);
    }
    return {};
}

// Accurately read Disable_SysFx from HKLM\...\MMDevices\Audio\Render\<guid>\FxProperties!
// (IMMDevice::OpenPropertyStore only reads Properties, NOT FxProperties — which caused false warnings!)
bool readFxDisableSysFxFromRegistry(const std::wstring& endpointId) {
    const std::wstring guid = extractGuidFromEndpointId(endpointId);
    if (guid.empty()) return true;

    const std::wstring keyPath =
        L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\MMDevices\\Audio\\Render\\" + guid + L"\\FxProperties";
    HKEY hKey = nullptr;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, keyPath.c_str(), 0, KEY_READ, &hKey) != ERROR_SUCCESS) {
        return true; // No FxProperties key -> no active SysFx APO
    }

    // Check PKEY_AudioEndpoint_Disable_SysFx: {1da5d803-d492-4edd-8c23-e0c0ffee7f0e},5
    DWORD val = 0;
    DWORD sz = sizeof(val);
    DWORD type = 0;
    bool hasDisableFlag = false;
    bool disabled = false;
    if (RegQueryValueExW(hKey, L"{1da5d803-d492-4edd-8c23-e0c0ffee7f0e},5",
                         nullptr, &type, reinterpret_cast<BYTE*>(&val), &sz) == ERROR_SUCCESS &&
        type == REG_DWORD) {
        hasDisableFlag = true;
        disabled = (val != 0);
    }

    // Also check if any SFX/MFX/EFX APO CLSID is even registered on this endpoint!
    bool hasAnyApo = false;
    const wchar_t* apoVals[] = {
        L"{d04e05a6-594b-4fb6-a80d-01af5eed7d1d},1", // LFX
        L"{d04e05a6-594b-4fb6-a80d-01af5eed7d1d},2", // GFX
        L"{d04e05a6-594b-4fb6-a80d-01af5eed7d1d},5", // SFX
        L"{d04e05a6-594b-4fb6-a80d-01af5eed7d1d},6", // MFX
        L"{d04e05a6-594b-4fb6-a80d-01af5eed7d1d},7", // EFX
    };
    for (const wchar_t* vn : apoVals) {
        DWORD dsz = 0;
        if (RegQueryValueExW(hKey, vn, nullptr, nullptr, nullptr, &dsz) == ERROR_SUCCESS && dsz > 4) {
            hasAnyApo = true;
            break;
        }
    }
    RegCloseKey(hKey);

    // Clean if Disable_SysFx == 1 OR no APO is installed at all
    if (hasDisableFlag) return disabled;
    return !hasAnyApo;
}

bool isTrueVoicemeeterRunning() {
    // IMPORTANT: Do NOT check L"VoicemeeterClient.exe" — that is EqualizerAPO's helper, NOT Voicemeeter!
    return AudioDeviceManager::isProcessRunning(L"voicemeeter.exe") ||
           AudioDeviceManager::isProcessRunning(L"voicemeeterpro.exe") ||
           AudioDeviceManager::isProcessRunning(L"voicemeeter8.exe") ||
           AudioDeviceManager::isProcessRunning(L"voicemeeter8x64.exe");
}

}  // namespace

std::string AudioDeviceManager::wideToUtf8(const std::wstring& w) {
    if (w.empty()) return {};
    int len = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    if (len <= 0) return {};
    std::string out(static_cast<size_t>(len), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), out.data(), len, nullptr, nullptr);
    return out;
}

std::wstring AudioDeviceManager::utf8ToWide(const std::string& s) {
    if (s.empty()) return {};
    int len = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), nullptr, 0);
    if (len <= 0) return {};
    std::wstring out(static_cast<size_t>(len), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), out.data(), len);
    return out;
}

bool AudioDeviceManager::isVirtualAudioName(const std::wstring& name) {
    static constexpr const wchar_t* kVirtualPatterns[] = {
        L"vb-audio", L"vbmatrix", L"voicemeeter", L"cable input",
        L"hi-fi cable", L"virtual audio", L"virtual cable", L"vac ",
        L"steam streaming", L"oculus virtual", L"spatialstage virtual"
    };
    const std::wstring low = toLowerW(name);
    for (const wchar_t* pat : kVirtualPatterns) {
        if (low.find(pat) != std::wstring::npos) return true;
    }
    return false;
}

bool AudioDeviceManager::isProcessRunning(const std::wstring& exeName) {
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return false;
    PROCESSENTRY32W pe{};
    pe.dwSize = sizeof(pe);
    const std::wstring target = toLowerW(exeName);
    bool found = false;
    if (Process32FirstW(snap, &pe)) {
        do {
            if (toLowerW(pe.szExeFile) == target) {
                found = true;
                break;
            }
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);
    return found;
}

bool AudioDeviceManager::getDefaultRenderEndpoints(std::wstring& outConsoleId, std::wstring& outMultimediaId) {
    outConsoleId.clear();
    outMultimediaId.clear();
    ComPtr<IMMDeviceEnumerator> enumerator;
    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&enumerator)))) {
        return false;
    }
    ComPtr<IMMDevice> dev;
    if (SUCCEEDED(enumerator->GetDefaultAudioEndpoint(eRender, eConsole, &dev))) {
        LPWSTR raw = nullptr;
        if (SUCCEEDED(dev->GetId(&raw)) && raw) { outConsoleId = raw; CoTaskMemFree(raw); }
    }
    dev.Reset();
    if (SUCCEEDED(enumerator->GetDefaultAudioEndpoint(eRender, eMultimedia, &dev))) {
        LPWSTR raw = nullptr;
        if (SUCCEEDED(dev->GetId(&raw)) && raw) { outMultimediaId = raw; CoTaskMemFree(raw); }
    }
    return !outConsoleId.empty();
}

bool AudioDeviceManager::setDefaultRenderEndpoint(const std::wstring& endpointId) {
    if (endpointId.empty()) return false;
    ComPtr<IPolicyConfig> pc;
    if (FAILED(CoCreateInstance(kClsidPolicyConfigClient, nullptr, CLSCTX_ALL, IID_PPV_ARGS(&pc)))) {
        return false;
    }
    // Set eConsole and eMultimedia ONLY — NEVER touch eCommunications (voice calls stay on headset!)
    const HRESULT hr1 = pc->SetDefaultEndpoint(endpointId.c_str(), eConsole);
    const HRESULT hr2 = pc->SetDefaultEndpoint(endpointId.c_str(), eMultimedia);
    return SUCCEEDED(hr1) && SUCCEEDED(hr2);
}

std::vector<AudioEndpointInfo> AudioDeviceManager::enumerateRenderEndpoints() {
    std::vector<AudioEndpointInfo> list;
    ComPtr<IMMDeviceEnumerator> enumerator;
    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                                IID_PPV_ARGS(&enumerator)))) {
        return list;
    }

    std::wstring defConsoleId, defMultiId;
    getDefaultRenderEndpoints(defConsoleId, defMultiId);

    ComPtr<IMMDeviceCollection> col;
    if (FAILED(enumerator->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, &col))) {
        return list;
    }

    UINT count = 0;
    col->GetCount(&count);
    for (UINT i = 0; i < count; ++i) {
        ComPtr<IMMDevice> dev;
        if (FAILED(col->Item(i, &dev))) continue;

        AudioEndpointInfo info;
        LPWSTR idRaw = nullptr;
        if (SUCCEEDED(dev->GetId(&idRaw)) && idRaw) {
            info.id = idRaw;
            CoTaskMemFree(idRaw);
        }
        info.isDefaultConsole = (info.id == defConsoleId);
        info.isDefaultMultimedia = (info.id == defMultiId);

        ComPtr<IPropertyStore> store;
        if (SUCCEEDED(dev->OpenPropertyStore(STGM_READ, &store))) {
            PROPVARIANT pv;
            PropVariantInit(&pv);
            if (SUCCEEDED(store->GetValue(PKEY_Device_FriendlyName, &pv)) && pv.vt == VT_LPWSTR && pv.pwszVal) {
                info.friendlyName = pv.pwszVal;
            }
            PropVariantClear(&pv);
        }
        info.sysFxDisabled = readFxDisableSysFxFromRegistry(info.id);
        info.isVirtualSink = isVirtualAudioName(info.friendlyName);

        ComPtr<IAudioEndpointVolume> vol;
        if (SUCCEEDED(dev->Activate(__uuidof(IAudioEndpointVolume), CLSCTX_ALL, nullptr, &vol))) {
            BOOL muted = FALSE;
            float scalar = 1.0f;
            if (SUCCEEDED(vol->GetMute(&muted))) info.isMuted = (muted != FALSE);
            if (SUCCEEDED(vol->GetMasterVolumeLevelScalar(&scalar))) info.volumeScalar = scalar;
        }

        ComPtr<IAudioClient3> ac3;
        if (SUCCEEDED(dev->Activate(__uuidof(IAudioClient3), CLSCTX_ALL, nullptr, &ac3))) {
            WAVEFORMATEX* wf = nullptr;
            if (SUCCEEDED(ac3->GetMixFormat(&wf)) && wf) {
                info.channels = wf->nChannels;
                info.sampleRate = static_cast<int>(wf->nSamplesPerSec);

                UINT32 defP = 0, fundP = 0, minP = 0, maxP = 0;
                if (SUCCEEDED(ac3->GetSharedModeEnginePeriod(wf, &defP, &fundP, &minP, &maxP))) {
                    info.minPeriodFrames = static_cast<int>(minP);
                    info.defPeriodFrames = static_cast<int>(defP);
                }

                AudioClientProperties props{};
                props.cbSize = sizeof(props);
                props.eCategory = AudioCategory_Media;
                props.Options = AUDCLNT_STREAMOPTIONS_RAW;
                info.supportsRaw = SUCCEEDED(ac3->SetClientProperties(&props));
                CoTaskMemFree(wf);
            }
        }
        list.push_back(std::move(info));
    }
    return list;
}

std::vector<std::wstring> AudioDeviceManager::enumerateAllVirtualSinkIds() {
    std::vector<std::wstring> ids;
    ComPtr<IMMDeviceEnumerator> enumerator;
    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                                IID_PPV_ARGS(&enumerator)))) {
        return ids;
    }

    ComPtr<IMMDeviceCollection> col;
    constexpr DWORD kStates = DEVICE_STATE_ACTIVE | DEVICE_STATE_DISABLED | DEVICE_STATE_UNPLUGGED;
    if (FAILED(enumerator->EnumAudioEndpoints(eRender, kStates, &col))) {
        return ids;
    }

    UINT count = 0;
    col->GetCount(&count);
    for (UINT i = 0; i < count; ++i) {
        ComPtr<IMMDevice> dev;
        if (FAILED(col->Item(i, &dev))) continue;

        std::wstring friendly;
        ComPtr<IPropertyStore> store;
        if (SUCCEEDED(dev->OpenPropertyStore(STGM_READ, &store))) {
            PROPVARIANT pv;
            PropVariantInit(&pv);
            if (SUCCEEDED(store->GetValue(PKEY_Device_FriendlyName, &pv)) && pv.vt == VT_LPWSTR && pv.pwszVal) {
                friendly = pv.pwszVal;
            }
            PropVariantClear(&pv);
        }
        if (!isVirtualAudioName(friendly)) continue;

        LPWSTR idRaw = nullptr;
        if (SUCCEEDED(dev->GetId(&idRaw)) && idRaw) {
            ids.emplace_back(idRaw);
            CoTaskMemFree(idRaw);
        }
    }
    return ids;
}

bool AudioDeviceManager::probeVirtualSinkLoopback(const std::wstring& endpointId,
                                                  bool* outPassesAudio,
                                                  bool* outIsPostVolume,
                                                  const std::atomic<bool>* cancelFlag) {
    if (outPassesAudio) *outPassesAudio = false;
    if (outIsPostVolume) *outIsPostVolume = false;
    if (endpointId.empty()) return false;
    if (cancelFlag && cancelFlag->load(std::memory_order_acquire)) return false;

    ComPtr<IMMDeviceEnumerator> enumerator;
    ComPtr<IMMDevice> dev;
    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&enumerator))) ||
        FAILED(enumerator->GetDevice(endpointId.c_str(), &dev))) {
        return false;
    }

    // Save & temporarily unmute + check volume for probe
    ComPtr<IAudioEndpointVolume> epVol;
    BOOL origMute = FALSE;
    float origVol = 1.0f;
    bool haveVol = SUCCEEDED(dev->Activate(__uuidof(IAudioEndpointVolume), CLSCTX_ALL, nullptr, &epVol));
    if (haveVol) {
        epVol->GetMute(&origMute);
        epVol->GetMasterVolumeLevelScalar(&origVol);
        if (origMute) epVol->SetMute(FALSE, &kVolMirrorEventContext);
        if (origVol < 0.99f) epVol->SetMasterVolumeLevelScalar(1.0f, &kVolMirrorEventContext);
    }

    ComPtr<IAudioClient> renClient, capClient;
    ComPtr<IAudioRenderClient> renSvc;
    ComPtr<IAudioCaptureClient> capSvc;
    if (FAILED(dev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, &renClient)) ||
        FAILED(dev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, &capClient))) {
        if (haveVol) {
            epVol->SetMasterVolumeLevelScalar(origVol, &kVolMirrorEventContext);
            epVol->SetMute(origMute, &kVolMirrorEventContext);
        }
        return false;
    }

    WAVEFORMATEX* wf = nullptr;
    if (FAILED(renClient->GetMixFormat(&wf)) || !wf) {
        if (haveVol) {
            epVol->SetMasterVolumeLevelScalar(origVol, &kVolMirrorEventContext);
            epVol->SetMute(origMute, &kVolMirrorEventContext);
        }
        return false;
    }

    const int nCh = wf->nChannels;
    const int sr = static_cast<int>(wf->nSamplesPerSec);
    bool isFloat = (wf->wFormatTag == WAVE_FORMAT_IEEE_FLOAT);
    if (wf->wFormatTag == WAVE_FORMAT_EXTENSIBLE && wf->cbSize >= 22) {
        auto* ex = reinterpret_cast<WAVEFORMATEXTENSIBLE*>(wf);
        isFloat = (ex->SubFormat == KSDATAFORMAT_SUBTYPE_IEEE_FLOAT);
    }

    HRESULT hrR = renClient->Initialize(AUDCLNT_SHAREMODE_SHARED, 0, 200000, 0, wf, nullptr);
    HRESULT hrC = capClient->Initialize(AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_LOOPBACK, 400000, 0, wf, nullptr);
    CoTaskMemFree(wf);

    float maxAbsAt100 = 0.0f;
    float maxAbsAt50 = 0.0f;
    ULONGLONG firstNonZeroMs = 0;
    if (SUCCEEDED(hrR) && SUCCEEDED(hrC) && isFloat &&
        SUCCEEDED(renClient->GetService(IID_PPV_ARGS(&renSvc))) &&
        SUCCEEDED(capClient->GetService(IID_PPV_ARGS(&capSvc)))) {
        UINT32 bufF = 0;
        renClient->GetBufferSize(&bufF);

        HANDLE hTimer = CreateWaitableTimerExW(nullptr, nullptr,
                                               CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
        LARGE_INTEGER due2ms{};
        due2ms.QuadPart = -20000LL; // 2 ms high-res wait (avoids 15.6 ms Sleep(4) quantum!)

        uint64_t samplePos = 0;
        auto fillRender = [&]() {
            UINT32 pad = 0;
            if (SUCCEEDED(renClient->GetCurrentPadding(&pad)) && pad < bufF) {
                const UINT32 avail = bufF - pad;
                BYTE* p = nullptr;
                if (avail > 0 && SUCCEEDED(renSvc->GetBuffer(avail, &p)) && p) {
                    float* dst = reinterpret_cast<float*>(p);
                    for (UINT32 i = 0; i < avail; ++i) {
                        // Inaudible -50.5 dBFS 440 Hz probe tone
                        const float s = 0.003f * std::sin(6.283185307f * 440.0f * static_cast<float>(samplePos++) / static_cast<float>(sr));
                        for (int c = 0; c < nCh; ++c) dst[i * nCh + c] = (c < 2) ? s : 0.0f;
                    }
                    renSvc->ReleaseBuffer(avail, 0);
                }
            }
        };

        // Pre-fill render buffer BEFORE Start() to save ~22 ms of initial pipeline delay
        fillRender();
        renClient->Start();
        capClient->Start();

        auto isCancelled = [&]() noexcept {
            return cancelFlag && cancelFlag->load(std::memory_order_acquire);
        };

        auto runSlice = [&](int maxMs, float& maxAbs, bool earlyExitOnSignal, ULONGLONG* outFirstMs) {
            const ULONGLONG t0 = GetTickCount64();
            while (!isCancelled()) {
                const ULONGLONG el = GetTickCount64() - t0;
                if (el >= static_cast<ULONGLONG>(maxMs)) break;

                fillRender();

                UINT32 pkt = 0;
                while (SUCCEEDED(capSvc->GetNextPacketSize(&pkt)) && pkt > 0) {
                    BYTE* data = nullptr;
                    UINT32 nf = 0;
                    DWORD fl = 0;
                    if (SUCCEEDED(capSvc->GetBuffer(&data, &nf, &fl, nullptr, nullptr))) {
                        if (!(fl & AUDCLNT_BUFFERFLAGS_SILENT) && data) {
                            const float* src = reinterpret_cast<const float*>(data);
                            const size_t total = static_cast<size_t>(nf) * static_cast<size_t>(nCh);
                            for (size_t k = 0; k < total; ++k) {
                                const float a = std::abs(src[k]);
                                if (a > maxAbs) maxAbs = a;
                            }
                            if (outFirstMs && *outFirstMs == 0 && maxAbs > 0.0005f) {
                                *outFirstMs = el;
                            }
                        }
                        capSvc->ReleaseBuffer(nf);
                    } else {
                        break;
                    }
                }
                if (earlyExitOnSignal && maxAbs > 0.0005f) break;
                if (isCancelled()) break;

                if (hTimer) {
                    SetWaitableTimer(hTimer, &due2ms, 0, nullptr, nullptr, FALSE);
                    WaitForSingleObject(hTimer, 5);
                } else {
                    Sleep(2);
                }
            }
        };

        // Pass 1: verify audio actually comes back on loopback.
        // Voicemeeter VAIO loopback pipe has ~93-110 ms startup latency; 260 ms ceiling gives >2.3x
        // margin while early-exiting immediately (~90-110 ms) on healthy sinks!
        runSlice(260, maxAbsAt100, true, &firstNonZeroMs);

        // Pass 2 (only if requested & audio passed & not cancelled): check pre-volume vs post-volume at 50%.
        // Drain measured pipe latency + 45 ms so old 100%-volume buffered audio flushes cleanly.
        if (!isCancelled() && outIsPostVolume && maxAbsAt100 > 0.0005f && haveVol) {
            epVol->SetMasterVolumeLevelScalar(0.5f, &kVolMirrorEventContext);
            const int drainMs = std::clamp(static_cast<int>(firstNonZeroMs) + 45, 70, 200);
            float dummy = 0.0f;
            runSlice(drainMs, dummy, false, nullptr);
            if (!isCancelled()) runSlice(65, maxAbsAt50, false, nullptr);
            if (!isCancelled()) *outIsPostVolume = (maxAbsAt50 < maxAbsAt100 * 0.75f);
        }

        capClient->Stop();
        renClient->Stop();
        if (hTimer) CloseHandle(hTimer);
    }

    if (haveVol) {
        epVol->SetMasterVolumeLevelScalar(origVol, &kVolMirrorEventContext);
        epVol->SetMute(origMute, &kVolMirrorEventContext);
    }

    if (cancelFlag && cancelFlag->load(std::memory_order_acquire)) {
        return false;
    }

    const bool passed = (maxAbsAt100 > 0.0005f);
    if (outPassesAudio) *outPassesAudio = passed;
    return true;
}

std::wstring AudioDeviceManager::chooseBestVirtualSink(std::vector<AudioEndpointInfo>& endpoints,
                                                       const std::atomic<bool>* cancelFlag) {
    if (cancelFlag && cancelFlag->load(std::memory_order_acquire)) return {};
    const bool vmRunning = isTrueVoicemeeterRunning();
    const bool vbmRunning = isProcessRunning(L"VBMatrix.exe");

    // Score & probe candidate virtual sinks in descending score order!
    // Immediately disqualifies black-hole sinks (like VBMatrix In 1 when VBMatrix.exe is closed!).
    struct Cand { size_t idx; int score; };
    std::vector<Cand> cands;
    for (size_t i = 0; i < endpoints.size(); ++i) {
        const auto& ep = endpoints[i];
        if (!ep.isVirtualSink) continue;
        int score = 0;
        if (ep.channels >= 8) score += 50;
        else if (ep.channels >= 6) score += 30;
        if (ep.sampleRate == 48000) score += 10;

        if (containsCI(ep.friendlyName, L"cable input")) score += 45;
        else if (containsCI(ep.friendlyName, L"voicemeeter input")) score += vmRunning ? -15 : 40;
        else if (containsCI(ep.friendlyName, L"voicemeeter aux")) score += vmRunning ? -15 : 35;
        else if (containsCI(ep.friendlyName, L"voicemeeter")) score += vmRunning ? -20 : 30;
        else if (containsCI(ep.friendlyName, L"vbmatrix in 1")) score += vbmRunning ? 35 : 5;
        else if (containsCI(ep.friendlyName, L"vbmatrix")) score += vbmRunning ? 25 : 0;

        cands.push_back({i, score});
    }
    std::sort(cands.begin(), cands.end(), [](const Cand& a, const Cand& b) { return a.score > b.score; });

    std::wstring fallbackId;
    for (const auto& c : cands) {
        if (cancelFlag && cancelFlag->load(std::memory_order_acquire)) return {};
        auto& ep = endpoints[c.idx];
        if (fallbackId.empty()) fallbackId = ep.id;
        if (!ep.loopbackProbed) {
            bool passes = false;
            bool postVol = false;
            if (!probeVirtualSinkLoopback(ep.id, &passes, &postVol, cancelFlag)) {
                if (cancelFlag && cancelFlag->load(std::memory_order_acquire)) return {};
            }
            ep.loopbackProbed = true;
            ep.loopbackVerified = passes;
            ep.loopbackIsPostVolume = postVol;
        }
        if (ep.loopbackVerified) {
            return ep.id;
        }
    }
    return fallbackId;
}

std::wstring AudioDeviceManager::chooseBestPhysicalOutput(const std::vector<AudioEndpointInfo>& endpoints) {
    for (const auto& ep : endpoints) {
        if (!ep.isVirtualSink && ep.isDefaultConsole) return ep.id;
    }
    for (const auto& ep : endpoints) {
        if (!ep.isVirtualSink) return ep.id;
    }
    return {};
}

bool AudioDeviceManager::ensureSinkUnityVolume(const std::wstring& endpointId, bool* wasFixed) {
    if (wasFixed) *wasFixed = false;
    if (endpointId.empty()) return false;

    ComPtr<IMMDeviceEnumerator> enumerator;
    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                                IID_PPV_ARGS(&enumerator)))) {
        return false;
    }
    ComPtr<IMMDevice> dev;
    if (FAILED(enumerator->GetDevice(endpointId.c_str(), &dev))) return false;

    ComPtr<IAudioEndpointVolume> vol;
    if (FAILED(dev->Activate(__uuidof(IAudioEndpointVolume), CLSCTX_ALL, nullptr, &vol))) return false;

    BOOL muted = FALSE;
    float scalar = 1.0f;
    vol->GetMute(&muted);
    vol->GetMasterVolumeLevelScalar(&scalar);

    bool changed = false;
    if (muted) {
        vol->SetMute(FALSE, &kVolMirrorEventContext);
        changed = true;
    }
    if (scalar < 0.99f) {
        vol->SetMasterVolumeLevelScalar(1.0f, &kVolMirrorEventContext);
        changed = true;
    }
    if (wasFixed) *wasFixed = changed;
    return true;
}

AudioPreflightReport AudioDeviceManager::runPreflightAudit(const std::vector<AudioEndpointInfo>& endpoints,
                                                           const std::wstring& selectedVirtualId,
                                                           const std::wstring& selectedPhysicalId) {
    AudioPreflightReport rep;

    if (isProcessRunning(L"VBMatrix.exe")) {
        for (const auto& ep : endpoints) {
            if (ep.id == selectedVirtualId && containsCI(ep.friendlyName, L"vbmatrix")) {
                rep.vbMatrixOrVoicemeeterRunning = true;
                rep.runningRouterName = "VB-Audio Matrix";
            }
        }
    } else if (isTrueVoicemeeterRunning()) {
        for (const auto& ep : endpoints) {
            if (ep.id == selectedVirtualId && containsCI(ep.friendlyName, L"voicemeeter")) {
                rep.vbMatrixOrVoicemeeterRunning = true;
                rep.runningRouterName = "Voicemeeter";
            }
        }
    }

    for (const auto& ep : endpoints) {
        if (ep.id == selectedVirtualId) {
            rep.hasVirtualSink = true;
            rep.virtualSinkPassesAudio = ep.loopbackVerified;
            rep.virtualSinkIsPostVolume = ep.loopbackIsPostVolume;
            rep.virtualSinkIs71 = (ep.channels >= 6);
            rep.virtualSinkWasMutedOrLow = (ep.isMuted || ep.volumeScalar < 0.99f);
            rep.preferredVirtualName = wideToUtf8(ep.friendlyName);
        }
        if (ep.id == selectedPhysicalId) {
            rep.physicalHasSysFxEnabled = !ep.sysFxDisabled;
            rep.physicalIsMultichannel = (ep.channels >= 6);
            rep.preferredPhysicalName = wideToUtf8(ep.friendlyName);
        }
    }
    return rep;
}

AudioDeviceManager::DefaultEndpointSnapshot AudioDeviceManager::captureDefaultSnapshot() {
    DefaultEndpointSnapshot snap;
    ComPtr<IMMDeviceEnumerator> enumerator;
    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                                IID_PPV_ARGS(&enumerator)))) {
        return snap;
    }
    ComPtr<IMMDevice> dev;
    if (SUCCEEDED(enumerator->GetDefaultAudioEndpoint(eRender, eConsole, &dev))) {
        LPWSTR id = nullptr;
        if (SUCCEEDED(dev->GetId(&id)) && id) { snap.defaultRenderId = id; CoTaskMemFree(id); }
    }
    dev.Reset();
    if (SUCCEEDED(enumerator->GetDefaultAudioEndpoint(eCapture, eConsole, &dev))) {
        LPWSTR id = nullptr;
        if (SUCCEEDED(dev->GetId(&id)) && id) { snap.defaultCaptureId = id; CoTaskMemFree(id); }
    }
    snap.valid = !snap.defaultRenderId.empty();
    return snap;
}

bool AudioDeviceManager::restoreDefaultSnapshot(const DefaultEndpointSnapshot& snap) {
    if (!snap.valid) return false;
    ComPtr<IPolicyConfig> pc;
    if (FAILED(CoCreateInstance(kClsidPolicyConfigClient, nullptr, CLSCTX_ALL, IID_PPV_ARGS(&pc)))) {
        return false;
    }
    bool ok = true;
    if (!snap.defaultRenderId.empty()) {
        ok &= SUCCEEDED(pc->SetDefaultEndpoint(snap.defaultRenderId.c_str(), eConsole));
        pc->SetDefaultEndpoint(snap.defaultRenderId.c_str(), eMultimedia);
    }
    if (!snap.defaultCaptureId.empty()) {
        pc->SetDefaultEndpoint(snap.defaultCaptureId.c_str(), eConsole);
        pc->SetDefaultEndpoint(snap.defaultCaptureId.c_str(), eMultimedia);
    }
    return ok;
}

// IMMNotificationClient implementation
class HotplugClient final : public IMMNotificationClient {
public:
    explicit HotplugClient(AudioDeviceManager::DeviceEventCallback cb) : cb_(std::move(cb)) {}

    ULONG STDMETHODCALLTYPE AddRef() override { return ref_.fetch_add(1) + 1; }
    ULONG STDMETHODCALLTYPE Release() override {
        ULONG r = ref_.fetch_sub(1) - 1;
        if (r == 0) delete this;
        return r;
    }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (riid == IID_IUnknown || riid == __uuidof(IMMNotificationClient)) {
            *ppv = static_cast<IMMNotificationClient*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }

    HRESULT STDMETHODCALLTYPE OnDeviceStateChanged(LPCWSTR pwstrDeviceId, DWORD dwNewState) override {
        if (cb_ && pwstrDeviceId) cb_(pwstrDeviceId, (dwNewState == DEVICE_STATE_ACTIVE) ? 1 : 0);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE OnDeviceAdded(LPCWSTR pwstrDeviceId) override {
        if (cb_ && pwstrDeviceId) cb_(pwstrDeviceId, 1);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE OnDeviceRemoved(LPCWSTR pwstrDeviceId) override {
        if (cb_ && pwstrDeviceId) cb_(pwstrDeviceId, 0);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE OnDefaultDeviceChanged(EDataFlow flow, ERole role, LPCWSTR pwstrDefaultDeviceId) override {
        if (flow == eRender && role == eConsole && cb_ && pwstrDefaultDeviceId) {
            cb_(pwstrDefaultDeviceId, 2);
        }
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE OnPropertyValueChanged(LPCWSTR pwstrDeviceId, const PROPERTYKEY key) override {
        if (!cb_ || !pwstrDeviceId) return S_OK;
        // Strictly whitelist audio format / speaker configuration / SysFx keys (never forward unfiltered spam!):
        //  - PKEY_AudioEngine_DeviceFormat:       {f19f064d-082c-4e27-bc73-6882a1bb8e4c}, 0
        //  - PKEY_AudioEndpoint_PhysicalSpeakers: {1da5d803-d492-4edd-8c23-e0c0ffee7f0e}, 3
        //  - PKEY_AudioEndpoint_FullRangeSpeakers:{1da5d803-d492-4edd-8c23-e0c0ffee7f0e}, 6
        //  - PKEY_AudioEndpoint_Disable_SysFx:    {1da5d803-d492-4edd-8c23-e0c0ffee7f0e}, 5
        static const GUID kFmtGuid = { 0xf19f064d, 0x082c, 0x4e27, { 0xbc, 0x73, 0x68, 0x82, 0xa1, 0xbb, 0x8e, 0x4c } };
        static const GUID kEpGuid  = { 0x1da5d803, 0xd492, 0x4edd, { 0x8c, 0x23, 0xe0, 0xc0, 0xff, 0xee, 0x7f, 0x0e } };
        const bool isFormatKey =
            (IsEqualGUID(key.fmtid, kFmtGuid) && key.pid == 0) ||
            (IsEqualGUID(key.fmtid, kEpGuid) && (key.pid == 3 || key.pid == 5 || key.pid == 6));
        if (isFormatKey) {
            cb_(pwstrDeviceId, 3);
        }
        return S_OK;
    }

private:
    std::atomic<ULONG> ref_{1};
    AudioDeviceManager::DeviceEventCallback cb_;
};

// IAudioEndpointVolumeCallback: STRICTLY LOCK-FREE / ZERO-COM inside OnNotify!
// Per MSDN, calling IAudioEndpointVolume::SetMasterVolumeLevelScalar/SetMute synchronously
// inside OnNotify deadlocks Audiosrv and freezes the Windows 11 Taskbar (explorer.exe)!
// Instead, OnNotify only writes atomics + signals an event; a dedicated MTA worker thread
// applies the mirrored volume asynchronously.
struct VolMirrorShared {
    std::atomic<float> pendingScalar{1.0f};
    std::atomic<int> pendingMute{0};
    std::atomic<uint64_t> seq{0};
    std::atomic<bool> stop{false};
    HANDLE hWakeEvent = nullptr;

    ~VolMirrorShared() {
        if (hWakeEvent) {
            CloseHandle(hWakeEvent);
            hWakeEvent = nullptr;
        }
    }
};

class VolumeMirrorCallback final : public IAudioEndpointVolumeCallback {
public:
    explicit VolumeMirrorCallback(std::shared_ptr<VolMirrorShared> shared)
        : shared_(std::move(shared)) {}

    ULONG STDMETHODCALLTYPE AddRef() override { return ref_.fetch_add(1) + 1; }
    ULONG STDMETHODCALLTYPE Release() override {
        ULONG r = ref_.fetch_sub(1) - 1;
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
        if (!pNotify || !shared_) return S_OK;
        if (pNotify->guidEventContext == kVolMirrorEventContext) return S_OK;
        shared_->pendingScalar.store(pNotify->fMasterVolume, std::memory_order_relaxed);
        shared_->pendingMute.store(pNotify->bMuted ? 1 : 0, std::memory_order_relaxed);
        shared_->seq.fetch_add(1, std::memory_order_release);
        if (shared_->hWakeEvent) SetEvent(shared_->hWakeEvent);
        return S_OK;
    }

private:
    std::atomic<ULONG> ref_{1};
    std::shared_ptr<VolMirrorShared> shared_;
};

struct AudioDeviceManager::Impl {
    ComPtr<IMMDeviceEnumerator> enumerator;
    ComPtr<HotplugClient> client;
};

struct AudioDeviceManager::VolMirrorImpl {
    ComPtr<IAudioEndpointVolume> virtVol;
    ComPtr<VolumeMirrorCallback> cb;
    std::shared_ptr<VolMirrorShared> shared;
    std::thread worker;
};

AudioDeviceManager::~AudioDeviceManager() {
    stopVolumeMirror();
    stopHotplugMonitor();
}

bool AudioDeviceManager::startHotplugMonitor(DeviceEventCallback cb) {
    stopHotplugMonitor();
    impl_ = new Impl();
    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                                IID_PPV_ARGS(&impl_->enumerator)))) {
        delete impl_;
        impl_ = nullptr;
        return false;
    }
    impl_->client.Attach(new HotplugClient(std::move(cb)));
    if (FAILED(impl_->enumerator->RegisterEndpointNotificationCallback(impl_->client.Get()))) {
        delete impl_;
        impl_ = nullptr;
        return false;
    }
    return true;
}

void AudioDeviceManager::stopHotplugMonitor() {
    if (!impl_) return;
    if (impl_->enumerator && impl_->client) {
        impl_->enumerator->UnregisterEndpointNotificationCallback(impl_->client.Get());
    }
    delete impl_;
    impl_ = nullptr;
}

bool AudioDeviceManager::startVolumeMirror(const std::wstring& virtualSinkId, const std::wstring& physicalOutputId) {
    stopVolumeMirror();
    if (virtualSinkId.empty() || physicalOutputId.empty()) return false;

    ComPtr<IMMDeviceEnumerator> enumerator;
    ComPtr<IMMDevice> virtDev, physDev;
    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&enumerator))) ||
        FAILED(enumerator->GetDevice(virtualSinkId.c_str(), &virtDev)) ||
        FAILED(enumerator->GetDevice(physicalOutputId.c_str(), &physDev))) {
        return false;
    }

    auto* vi = new VolMirrorImpl();
    ComPtr<IAudioEndpointVolume> physVolInit;
    if (FAILED(virtDev->Activate(__uuidof(IAudioEndpointVolume), CLSCTX_ALL, nullptr, &vi->virtVol)) ||
        FAILED(physDev->Activate(__uuidof(IAudioEndpointVolume), CLSCTX_ALL, nullptr, &physVolInit))) {
        delete vi;
        return false;
    }

    // Initialize virtual sink slider to match current physical DAC volume & mute seamlessly
    float curScalar = 1.0f;
    BOOL curMute = FALSE;
    if (SUCCEEDED(physVolInit->GetMasterVolumeLevelScalar(&curScalar))) {
        vi->virtVol->SetMasterVolumeLevelScalar(curScalar, &kVolMirrorEventContext);
    }
    if (SUCCEEDED(physVolInit->GetMute(&curMute))) {
        vi->virtVol->SetMute(curMute, &kVolMirrorEventContext);
    }

    vi->shared = std::make_shared<VolMirrorShared>();
    vi->shared->pendingScalar.store(curScalar, std::memory_order_relaxed);
    vi->shared->pendingMute.store(curMute ? 1 : 0, std::memory_order_relaxed);
    vi->shared->hWakeEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);

    // Spawn dedicated MTA worker thread so physical volume updates NEVER run inside Audiosrv OnNotify!
    std::shared_ptr<VolMirrorShared> sh = vi->shared;
    std::wstring physIdCopy = physicalOutputId;
    vi->worker = std::thread([sh, physIdCopy]() {
        HRESULT hrCom = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        ComPtr<IMMDeviceEnumerator> en;
        ComPtr<IMMDevice> dev;
        ComPtr<IAudioEndpointVolume> physVol;
        if (SUCCEEDED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&en))) &&
            SUCCEEDED(en->GetDevice(physIdCopy.c_str(), &dev))) {
            dev->Activate(__uuidof(IAudioEndpointVolume), CLSCTX_ALL, nullptr, &physVol);
        }

        uint64_t lastSeq = sh->seq.load(std::memory_order_acquire);
        while (!sh->stop.load(std::memory_order_acquire)) {
            if (sh->hWakeEvent) WaitForSingleObject(sh->hWakeEvent, 200);
            if (sh->stop.load(std::memory_order_acquire)) break;
            const uint64_t curSeq = sh->seq.load(std::memory_order_acquire);
            if (curSeq != lastSeq && physVol) {
                lastSeq = curSeq;
                const float sc = std::clamp(sh->pendingScalar.load(std::memory_order_relaxed), 0.0f, 1.0f);
                const BOOL mu = (sh->pendingMute.load(std::memory_order_relaxed) != 0) ? TRUE : FALSE;
                physVol->SetMasterVolumeLevelScalar(sc, &kVolMirrorEventContext);
                physVol->SetMute(mu, &kVolMirrorEventContext);
            }
        }
        physVol.Reset();
        dev.Reset();
        en.Reset();
        if (SUCCEEDED(hrCom)) CoUninitialize();
    });

    vi->cb.Attach(new VolumeMirrorCallback(vi->shared));
    if (FAILED(vi->virtVol->RegisterControlChangeNotify(vi->cb.Get()))) {
        vi->shared->stop.store(true, std::memory_order_release);
        if (vi->shared->hWakeEvent) SetEvent(vi->shared->hWakeEvent);
        if (vi->worker.joinable()) vi->worker.join();
        delete vi;
        return false;
    }
    volImpl_ = vi;
    return true;
}

void AudioDeviceManager::stopVolumeMirror() {
    if (!volImpl_) return;
    if (volImpl_->virtVol && volImpl_->cb) {
        volImpl_->virtVol->UnregisterControlChangeNotify(volImpl_->cb.Get());
    }
    if (volImpl_->shared) {
        volImpl_->shared->stop.store(true, std::memory_order_release);
        if (volImpl_->shared->hWakeEvent) SetEvent(volImpl_->shared->hWakeEvent);
    }
    if (volImpl_->worker.joinable()) volImpl_->worker.join();
    // hWakeEvent is closed safely in ~VolMirrorShared() once every callback/thread ref releases it
    delete volImpl_;
    volImpl_ = nullptr;
}

}  // namespace spatial
