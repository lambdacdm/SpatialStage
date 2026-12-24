// SpatialStage Out-of-Process Crash Watchdog (<20 KB, 0.00% CPU while idle)
// Sleeps on WaitForSingleObject(hParent, INFINITE). If SpatialStage.exe crashes
// or is killed via Task Manager / TerminateProcess (cleanShutdown == 0):
//  1. If Global Spatial Mode was active, immediately restores Windows Default
//     Playback Device (eConsole + eMultimedia) back to the original physical DAC
//     (with fallback to first active non-virtual physical device if unplugged!).
//  2. Restores every routed PID (validated by CreationTime) back to system default.

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shellapi.h>
#include <tlhelp32.h>
#include <mmreg.h>
#include <mmdeviceapi.h>
#include <propsys.h>
#include <functiondiscoverykeys_devpkey.h>
#include <roapi.h>
#include <winstring.h>
#include <inspectable.h>
#include <wrl/client.h>

#include <cstdlib>
#include <cstring>
#include <cwctype>
#include <string>
#include <vector>

#include "audio/watchdog_shm.h"

#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "runtimeobject.lib")

using Microsoft::WRL::ComPtr;
using namespace spatial;

static const GUID kIidPolicy21H2 = {
    0xab3d4648, 0xe242, 0x459f, {0xb0, 0x2f, 0x54, 0x1c, 0x70, 0x30, 0x63, 0x24}
};
static const GUID kIidPolicyDownlevel = {
    0x2a59116d, 0x6c4f, 0x45e0, {0xa7, 0x4f, 0x70, 0x7e, 0x3f, 0xef, 0x92, 0x58}
};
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

struct IAudioPolicyConfigFactoryVtbl : public IInspectable {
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
    virtual HRESULT STDMETHODCALLTYPE SetPersistedDefaultAudioEndpoint(
        DWORD processId, EDataFlow flow, ERole role, HSTRING deviceId) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetPersistedDefaultAudioEndpoint(
        DWORD processId, EDataFlow flow, ERole role, HSTRING* deviceId) = 0;
    virtual HRESULT STDMETHODCALLTYPE ClearAllPersistedApplicationDefaultEndpoints() = 0;
};

static bool isVirtualNameW(std::wstring s) {
    for (auto& c : s) c = static_cast<wchar_t>(std::towlower(c));
    const wchar_t* pats[] = { L"vb-audio", L"vbmatrix", L"voicemeeter", L"cable input", L"virtual audio" };
    for (const wchar_t* p : pats) if (s.find(p) != std::wstring::npos) return true;
    return false;
}

static std::wstring findFallbackPhysicalEndpoint() {
    ComPtr<IMMDeviceEnumerator> en;
    ComPtr<IMMDeviceCollection> col;
    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&en))) ||
        FAILED(en->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, &col))) {
        return {};
    }
    UINT cnt = 0;
    col->GetCount(&cnt);
    for (UINT i = 0; i < cnt; ++i) {
        ComPtr<IMMDevice> dev;
        if (FAILED(col->Item(i, &dev))) continue;
        ComPtr<IPropertyStore> st;
        std::wstring name;
        if (SUCCEEDED(dev->OpenPropertyStore(STGM_READ, &st))) {
            PROPVARIANT pv; PropVariantInit(&pv);
            if (SUCCEEDED(st->GetValue(PKEY_Device_FriendlyName, &pv)) && pv.vt == VT_LPWSTR && pv.pwszVal) {
                name = pv.pwszVal;
            }
            PropVariantClear(&pv);
        }
        if (!isVirtualNameW(name)) {
            LPWSTR id = nullptr;
            if (SUCCEEDED(dev->GetId(&id)) && id) {
                std::wstring res(id);
                CoTaskMemFree(id);
                return res;
            }
        }
    }
    return {};
}

static std::wstring toLowerW(std::wstring s) {
    for (auto& c : s) c = static_cast<wchar_t>(std::towlower(c));
    return s;
}

static std::vector<uint32_t> findLivePidsByExe(const std::wstring& exeName) {
    std::vector<uint32_t> out;
    if (exeName.empty()) return out;
    const std::wstring target = toLowerW(exeName);
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return out;
    PROCESSENTRY32W pe{};
    pe.dwSize = sizeof(pe);
    if (Process32FirstW(snap, &pe)) {
        do {
            if (pe.th32ProcessID != 0 && toLowerW(pe.szExeFile) == target) {
                out.push_back(pe.th32ProcessID);
            }
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);
    return out;
}

static void scrubRegistryForExeGuid(const std::wstring& exeName, const std::wstring& sinkGuid) {
    if (exeName.empty() || sinkGuid.empty()) return;
    const std::wstring targetLower = toLowerW(exeName);
    const std::wstring slashSuffix = L"\\" + targetLower;
    const std::wstring guidLower = toLowerW(sinkGuid);
    std::wstring stemLower = targetLower;
    if (stemLower.size() > 4 && stemLower.rfind(L".exe") == stemLower.size() - 4) {
        stemLower.resize(stemLower.size() - 4);
    }

    constexpr const wchar_t* kBasePath = L"Software\\Microsoft\\Multimedia\\Audio\\DefaultEndpoint";
    HKEY hRoot = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kBasePath, 0, KEY_READ | KEY_WRITE, &hRoot) != ERROR_SUCCESS) return;

    std::vector<std::wstring> subkeys;
    wchar_t nameBuf[512];
    for (DWORD idx = 0; ; ++idx) {
        DWORD nameLen = 512;
        if (RegEnumKeyExW(hRoot, idx, nameBuf, &nameLen, nullptr, nullptr, nullptr, nullptr) != ERROR_SUCCESS) break;
        subkeys.emplace_back(nameBuf, nameLen);
    }
    for (const auto& sub : subkeys) {
        HKEY hSub = nullptr;
        if (RegOpenKeyExW(hRoot, sub.c_str(), 0, KEY_READ | KEY_WRITE, &hSub) != ERROR_SUCCESS) continue;
        wchar_t defBuf[1024] = {};
        DWORD defSize = sizeof(defBuf) - sizeof(wchar_t);
        DWORD defType = 0;
        bool matched = false;
        if (RegQueryValueExW(hSub, nullptr, nullptr, &defType,
                             reinterpret_cast<BYTE*>(defBuf), &defSize) == ERROR_SUCCESS &&
            (defType == REG_SZ || defType == REG_EXPAND_SZ)) {
            const std::wstring low = toLowerW(defBuf);
            if (low == targetLower ||
                (low.size() >= slashSuffix.size() &&
                 low.compare(low.size() - slashSuffix.size(), slashSuffix.size(), slashSuffix) == 0) ||
                (low.find(L'!') != std::wstring::npos &&
                 ((!stemLower.empty() && low.find(stemLower) != std::wstring::npos) ||
                  (targetLower == L"microsoft.media.player.exe" && low.find(L"microsoft.zunemusic") != std::wstring::npos)))) {
                matched = true;
            }
        }
        if (matched) {
            std::vector<std::wstring> toDel;
            wchar_t valName[256];
            BYTE data[1024];
            for (DWORD vi = 0; ; ++vi) {
                DWORD valLen = 256, dataLen = sizeof(data), type = 0;
                if (RegEnumValueW(hSub, vi, valName, &valLen, nullptr, &type, data, &dataLen) != ERROR_SUCCESS) break;
                if (valLen == 0) continue;
                if (type == REG_SZ || type == REG_EXPAND_SZ) {
                    std::wstring valStr(reinterpret_cast<const wchar_t*>(data), dataLen / sizeof(wchar_t));
                    if (toLowerW(valStr).find(guidLower) != std::wstring::npos) {
                        toDel.emplace_back(valName, valLen);
                    }
                }
            }
            for (const auto& vn : toDel) {
                RegDeleteValueW(hSub, vn.c_str());
                const std::wstring pName = vn + L"_p";
                RegDeleteValueW(hSub, pName.c_str());
            }
        }
        RegCloseKey(hSub);
    }
    RegCloseKey(hRoot);
}

static bool processMatchesCreationTime(uint32_t pid, uint64_t expectedCreationTime) {
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!h) return false;
    FILETIME create{}, exit{}, kern{}, user{};
    bool ok = false;
    if (GetProcessTimes(h, &create, &exit, &kern, &user)) {
        const uint64_t ct = (static_cast<uint64_t>(create.dwHighDateTime) << 32) | create.dwLowDateTime;
        ok = (expectedCreationTime == 0 || ct == expectedCreationTime);
    }
    CloseHandle(h);
    return ok;
}

static void restoreAllOnCrash(bool restoreGlobal,
                              const std::wstring& origConsole,
                              const std::wstring& origMulti,
                              const std::vector<WatchdogRouteEntry>& entries) {
    if (!restoreGlobal && entries.empty()) return;
    if (FAILED(RoInitialize(RO_INIT_MULTITHREADED))) return;

    // 1. Restore Windows Default Playback Device if Global Mode was active!
    if (restoreGlobal) {
        ComPtr<IPolicyConfig> pc;
        if (SUCCEEDED(CoCreateInstance(kClsidPolicyConfigClient, nullptr, CLSCTX_ALL, IID_PPV_ARGS(&pc)))) {
            bool ok = false;
            if (!origConsole.empty()) {
                ok = SUCCEEDED(pc->SetDefaultEndpoint(origConsole.c_str(), eConsole));
                pc->SetDefaultEndpoint((!origMulti.empty() ? origMulti : origConsole).c_str(), eMultimedia);
            }
            if (!ok) {
                const std::wstring fb = findFallbackPhysicalEndpoint();
                if (!fb.empty()) {
                    pc->SetDefaultEndpoint(fb.c_str(), eConsole);
                    pc->SetDefaultEndpoint(fb.c_str(), eMultimedia);
                }
            }
        }
    }

    // 2. Restore per-PID persisted routes
    if (!entries.empty()) {
        HSTRING className = nullptr;
        const wchar_t* kName = L"Windows.Media.Internal.AudioPolicyConfig";
        if (SUCCEEDED(WindowsCreateString(kName, static_cast<UINT32>(wcslen(kName)), &className))) {
            ComPtr<IInspectable> insp;
            if (SUCCEEDED(RoGetActivationFactory(className, IID_PPV_ARGS(&insp))) && insp) {
                ComPtr<IAudioPolicyConfigFactoryVtbl> factory;
                if (FAILED(insp->QueryInterface(kIidPolicy21H2, reinterpret_cast<void**>(factory.GetAddressOf())))) {
                    insp->QueryInterface(kIidPolicyDownlevel, reinterpret_cast<void**>(factory.GetAddressOf()));
                }
                if (factory) {
                    for (const auto& e : entries) {
                        if (!e.active) continue;
                        if (e.pid != 0 && processMatchesCreationTime(e.pid, e.creationTimeFileTime)) {
                            factory->SetPersistedDefaultAudioEndpoint(e.pid, eRender, eConsole, nullptr);
                            factory->SetPersistedDefaultAudioEndpoint(e.pid, eRender, eMultimedia, nullptr);
                        }
                        if (e.exeName[0] != L'\0') {
                            for (uint32_t lpid : findLivePidsByExe(e.exeName)) {
                                factory->SetPersistedDefaultAudioEndpoint(lpid, eRender, eConsole, nullptr);
                                factory->SetPersistedDefaultAudioEndpoint(lpid, eRender, eMultimedia, nullptr);
                            }
                        }
                    }
                }
            }
            WindowsDeleteString(className);
        }
        // Also scrub stale dead-PID registry entries for every virtual-sink route!
        for (const auto& e : entries) {
            if (!e.active) continue;
            if (e.exeName[0] != L'\0' && e.sinkGuid[0] != L'\0') {
                scrubRegistryForExeGuid(e.exeName, e.sinkGuid);
            }
        }
    }
    RoUninitialize();
}

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int) {
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (!argv || argc < 3) {
        if (argv) LocalFree(argv);
        return 1;
    }
    const DWORD parentPid = static_cast<DWORD>(_wtoi(argv[1]));
    const std::wstring shmName = argv[2];
    LocalFree(argv);

    if (parentPid == 0 || shmName.empty()) return 1;

    HANDLE hParent = OpenProcess(SYNCHRONIZE, FALSE, parentPid);
    HANDLE hMap = OpenFileMappingW(FILE_MAP_READ, FALSE, shmName.c_str());
    if (!hMap) {
        if (hParent) CloseHandle(hParent);
        return 1;
    }
    const auto* layout = static_cast<const WatchdogShmLayout*>(
        MapViewOfFile(hMap, FILE_MAP_READ, 0, 0, sizeof(WatchdogShmLayout)));
    if (!layout || layout->magic != kWatchdogShmMagic || layout->version != kWatchdogShmVersion) {
        if (layout) UnmapViewOfFile(layout);
        CloseHandle(hMap);
        if (hParent) CloseHandle(hParent);
        return 1;
    }

    if (hParent) {
        WaitForSingleObject(hParent, INFINITE);
        CloseHandle(hParent);
    }

    if (layout->cleanShutdown == 0) {
        const bool globalOn = (layout->globalModeActive != 0);
        const std::wstring origC(layout->originalDefaultConsoleId);
        const std::wstring origM(layout->originalDefaultMultimediaId);
        std::vector<WatchdogRouteEntry> snapshot;
        const uint32_t count = (layout->routeCount <= kMaxWatchdogRoutes) ? layout->routeCount : kMaxWatchdogRoutes;
        for (uint32_t i = 0; i < count; ++i) snapshot.push_back(layout->routes[i]);
        restoreAllOnCrash(globalOn, origC, origM, snapshot);
    }

    UnmapViewOfFile(layout);
    CloseHandle(hMap);
    return 0;
}
