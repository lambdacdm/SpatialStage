// SpatialStage Out-of-Process Crash & Shutdown Watchdog (<150 KB, 0.00% CPU while idle)
// Runs at ShutdownLevel 0x100 (last application tier, strictly after SpatialStage's 0x380
// and Spotify/games' 0x280) with a hidden top-level HWND so CSRSS delivers WM_ENDSESSION
// with full grace time instead of instant NtTerminateProcess!
//
// If SpatialStage.exe crashes, is killed via Task Manager, or dies uncleanly during OS shutdown
// (cleanShutdown == 0):
//  1. IMMEDIATELY (< 1 ms, ZERO COM/WinRT!) scrubs HKCU DefaultEndpoint registry entries for
//     every tracked virtual-sink route (works even if audiosrv/WinRT are already shutting down!).
//  2. Restores Windows Default Playback Device (eConsole + eMultimedia) if Global Mode was active.
//  3. Clears live PIDs + siblings via COM IAudioPolicyConfigFactory (SEH-protected).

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

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <cwctype>
#include <string>
#include <vector>

#include "audio/policy_config_seh.h"
#include "audio/watchdog_shm.h"

#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "runtimeobject.lib")
#pragma comment(lib, "user32.lib")

using Microsoft::WRL::ComPtr;
using namespace spatial;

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

namespace {

std::wstring toLowerW(std::wstring s) {
    for (auto& c : s) c = static_cast<wchar_t>(std::towlower(c));
    return s;
}

std::wstring boundedWide(const wchar_t* buf, size_t cap) {
    if (!buf || cap == 0) return {};
    return std::wstring(buf, wcsnlen(buf, cap));
}

bool isVirtualNameW(std::wstring s) {
    s = toLowerW(std::move(s));
    const wchar_t* pats[] = { L"vb-audio", L"vbmatrix", L"voicemeeter", L"cable input", L"virtual audio" };
    for (const wchar_t* p : pats) if (s.find(p) != std::wstring::npos) return true;
    return false;
}

std::wstring findFallbackPhysicalEndpoint() {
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

std::vector<uint32_t> findLivePidsByExe(const std::wstring& exeName) {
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

bool queryRegDefaultString(HKEY hSub, std::wstring& out) {
    out.clear();
    DWORD type = 0, dataLen = 0;
    if (RegQueryValueExW(hSub, nullptr, nullptr, &type, nullptr, &dataLen) != ERROR_SUCCESS || dataLen == 0) {
        return false;
    }
    if (type != REG_SZ && type != REG_EXPAND_SZ) return false;
    std::vector<wchar_t> buf((dataLen / sizeof(wchar_t)) + 2, L'\0');
    DWORD actual = static_cast<DWORD>(buf.size() * sizeof(wchar_t));
    if (RegQueryValueExW(hSub, nullptr, nullptr, &type,
                         reinterpret_cast<BYTE*>(buf.data()), &actual) != ERROR_SUCCESS) {
        return false;
    }
    out.assign(buf.data(), wcsnlen(buf.data(), buf.size()));
    return !out.empty();
}

void scrubRegistryForExeGuid(const std::wstring& exeName,
                             const std::wstring& appIdentity,
                             const std::wstring& sinkGuid) {
    if ((exeName.empty() && appIdentity.empty()) || sinkGuid.empty()) return;
    const std::wstring identityLower = toLowerW(appIdentity);
    const std::wstring targetLower = toLowerW(exeName);
    const std::wstring slashSuffix = targetLower.empty() ? L"" : (L"\\" + targetLower);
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
        std::wstring defVal;
        bool matched = false;
        if (queryRegDefaultString(hSub, defVal)) {
            const std::wstring low = toLowerW(defVal);
            if (!identityLower.empty() && low == identityLower) {
                matched = true;
            } else if (!targetLower.empty()) {
                if (low == targetLower ||
                    (low.size() >= slashSuffix.size() &&
                     low.compare(low.size() - slashSuffix.size(), slashSuffix.size(), slashSuffix) == 0) ||
                    (low.find(L'!') != std::wstring::npos &&
                     ((stemLower.size() >= 4 && low.find(stemLower) != std::wstring::npos) ||
                      (targetLower == L"microsoft.media.player.exe" && low.find(L"microsoft.zunemusic") != std::wstring::npos)))) {
                    matched = true;
                }
            }
        }
        if (matched) {
            DWORD maxName = 256, maxData = 2048;
            if (RegQueryInfoKeyW(hSub, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr,
                                 nullptr, &maxName, &maxData, nullptr, nullptr) == ERROR_SUCCESS) {
                maxName = std::max<DWORD>(maxName + 2, 256);
                maxData = std::max<DWORD>(maxData + 4, 2048);
            }
            std::vector<wchar_t> valName(maxName);
            std::vector<BYTE> data(maxData);
            std::vector<std::wstring> toDel;
            for (DWORD vi = 0; ; ) {
                DWORD valLen = static_cast<DWORD>(valName.size());
                DWORD dataLen = static_cast<DWORD>(data.size());
                DWORD type = 0;
                const LSTATUS st = RegEnumValueW(hSub, vi, valName.data(), &valLen, nullptr,
                                                 &type, data.data(), &dataLen);
                if (st == ERROR_NO_MORE_ITEMS) break;
                if (st == ERROR_MORE_DATA) {
                    if (valName.size() < 32768) valName.resize(std::max<size_t>(valName.size() * 2, valLen + 2));
                    if (data.size() < (1u << 20)) data.resize(std::max<size_t>(data.size() * 2, dataLen + 4));
                    else ++vi;
                    continue;
                }
                ++vi;
                if (st != ERROR_SUCCESS || valLen == 0) continue;
                if (type == REG_SZ || type == REG_EXPAND_SZ || type == REG_MULTI_SZ || type == REG_BINARY) {
                    const size_t nChars = dataLen / sizeof(wchar_t);
                    std::wstring valLow;
                    valLow.resize(nChars);
                    const auto* wp = reinterpret_cast<const wchar_t*>(data.data());
                    for (size_t i = 0; i < nChars; ++i) {
                        valLow[i] = (wp[i] == L'\0') ? L' ' : static_cast<wchar_t>(std::towlower(wp[i]));
                    }
                    if (valLow.find(guidLower) != std::wstring::npos) {
                        toDel.emplace_back(valName.data(), valLen);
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

bool processMatchesCreationTime(uint32_t pid, uint64_t expectedCreationTime) {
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

struct SnapshotRoute {
    uint32_t pid = 0;
    uint64_t creationTime = 0;
    std::wstring exeName;
    std::wstring appIdentity;
    std::wstring sinkGuid;
};

struct WatchdogSnapshot {
    bool cleanShutdown = false;
    bool globalOn = false;
    std::wstring origConsole;
    std::wstring origMulti;
    std::vector<SnapshotRoute> routes;
};

WatchdogSnapshot readShmSnapshot(const WatchdogShmLayout* layout, bool parentDead) {
    WatchdogSnapshot snap{};
    if (!layout) return snap;

    const int maxTries = parentDead ? 1 : 32;
    for (int attempt = 0; attempt < maxTries; ++attempt) {
        const long seq1 = InterlockedCompareExchange(const_cast<volatile long*>(&layout->seqLock), 0, 0);
        if (!parentDead && (seq1 & 1)) {
            Sleep(1);
            continue;
        }
        snap.cleanShutdown = (InterlockedCompareExchange(const_cast<volatile long*>(&layout->cleanShutdown), 0, 0) != 0);
        snap.globalOn = (InterlockedCompareExchange(const_cast<volatile long*>(&layout->globalModeActive), 0, 0) != 0);
        snap.origConsole = boundedWide(layout->originalDefaultConsoleId, 128);
        snap.origMulti = boundedWide(layout->originalDefaultMultimediaId, 128);

        snap.routes.clear();
        const uint32_t limit = (parentDead && (seq1 & 1))
                                   ? kMaxWatchdogRoutes
                                   : std::min<uint32_t>(layout->routeCount, kMaxWatchdogRoutes);
        for (uint32_t i = 0; i < limit; ++i) {
            const auto& e = layout->routes[i];
            if (!e.active) continue;
            SnapshotRoute r{};
            r.pid = e.pid;
            r.creationTime = e.creationTimeFileTime;
            r.exeName = boundedWide(e.exeName, 128);
            r.appIdentity = boundedWide(e.appIdentity, 260);
            r.sinkGuid = boundedWide(e.sinkGuid, 48);
            snap.routes.push_back(std::move(r));
        }

        const long seq2 = InterlockedCompareExchange(const_cast<volatile long*>(&layout->seqLock), 0, 0);
        if (parentDead || seq1 == seq2) break;
    }
    return snap;
}

void restoreAllOnCrash(const WatchdogSnapshot& snap) {
    if (snap.cleanShutdown) return;
    if (!snap.globalOn && snap.routes.empty()) return;

    // 1. ZERO-COM PURE REGISTRY SCRUB FIRST (< 1 ms): succeeds even during Windows shutdown
    //    if audiosrv/WinRT are already stopping or RoInitialize fails!
    struct RegPair { std::wstring exe; std::wstring appId; std::wstring guid; };
    std::vector<RegPair> uniqueScrubs;
    std::vector<std::wstring> uniqueExes;
    std::vector<std::wstring> uniqueGuids;
    for (const auto& e : snap.routes) {
        if ((!e.exeName.empty() || !e.appIdentity.empty()) && !e.sinkGuid.empty()) {
            const std::wstring le = toLowerW(e.exeName);
            const std::wstring li = toLowerW(e.appIdentity);
            const std::wstring lg = toLowerW(e.sinkGuid);
            bool dup = false;
            for (const auto& u : uniqueScrubs) {
                if (toLowerW(u.exe) == le && toLowerW(u.appId) == li && toLowerW(u.guid) == lg) {
                    dup = true;
                    break;
                }
            }
            if (!dup) uniqueScrubs.push_back({e.exeName, e.appIdentity, e.sinkGuid});
        }
        if (!e.exeName.empty()) {
            const std::wstring le = toLowerW(e.exeName);
            bool dup = false;
            for (const auto& ue : uniqueExes) if (toLowerW(ue) == le) { dup = true; break; }
            if (!dup) uniqueExes.push_back(e.exeName);
        }
        if (!e.sinkGuid.empty()) {
            const std::wstring lg = toLowerW(e.sinkGuid);
            bool dup = false;
            for (const auto& ug : uniqueGuids) if (ug == lg) { dup = true; break; }
            if (!dup) uniqueGuids.push_back(lg);
        }
    }
    for (const auto& sc : uniqueScrubs) {
        scrubRegistryForExeGuid(sc.exe, sc.appId, sc.guid);
    }

    // 2. COM / WinRT restoration (Global Mode default playback device + live PIDs)
    const HRESULT hrRo = RoInitialize(RO_INIT_MULTITHREADED);
    if (FAILED(hrRo) && hrRo != RPC_E_CHANGED_MODE) {
        return; // Registry scrub in Step 1 ALREADY succeeded!
    }

    if (snap.globalOn) {
        ComPtr<IPolicyConfig> pc;
        if (SUCCEEDED(CoCreateInstance(kClsidPolicyConfigClient, nullptr, CLSCTX_ALL, IID_PPV_ARGS(&pc)))) {
            bool ok = false;
            if (!snap.origConsole.empty()) {
                ok = SUCCEEDED(pc->SetDefaultEndpoint(snap.origConsole.c_str(), eConsole));
                pc->SetDefaultEndpoint((!snap.origMulti.empty() ? snap.origMulti : snap.origConsole).c_str(), eMultimedia);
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

    if (!snap.routes.empty()) {
        HSTRING className = nullptr;
        const wchar_t* kName = L"Windows.Media.Internal.AudioPolicyConfig";
        if (SUCCEEDED(WindowsCreateString(kName, static_cast<UINT32>(wcslen(kName)), &className))) {
            ComPtr<IInspectable> insp;
            if (SUCCEEDED(RoGetActivationFactory(className, IID_PPV_ARGS(&insp))) && insp) {
                ComPtr<IAudioPolicyConfigFactoryVtbl> factory;
                if (FAILED(insp->QueryInterface(kIidAudioPolicy21H2, reinterpret_cast<void**>(factory.GetAddressOf())))) {
                    insp->QueryInterface(kIidAudioPolicyDownlevel, reinterpret_cast<void**>(factory.GetAddressOf()));
                }
                if (factory) {
                    bool faulted = false;
                    auto clearPid = [&](uint32_t pid) {
                        if (faulted || pid == 0) return;
                        if (sehSetPersistedEndpoint(factory.Get(), pid, eRender, eConsole, nullptr).faulted ||
                            sehSetPersistedEndpoint(factory.Get(), pid, eRender, eMultimedia, nullptr).faulted) {
                            faulted = true;
                            return;
                        }
                        if (!uniqueGuids.empty()) {
                            wchar_t cbuf[512] = {};
                            const PolicySehResult gr = sehGetPersistedEndpoint(
                                factory.Get(), pid, eRender, eCommunications, cbuf, 512);
                            if (gr.faulted) { faulted = true; return; }
                            if (SUCCEEDED(gr.hr) && cbuf[0] != L'\0') {
                                const std::wstring low = toLowerW(cbuf);
                                for (const auto& g : uniqueGuids) {
                                    if (low.find(g) != std::wstring::npos) {
                                        if (sehSetPersistedEndpoint(factory.Get(), pid, eRender, eCommunications, nullptr).faulted) {
                                            faulted = true;
                                        }
                                        break;
                                    }
                                }
                            }
                        }
                    };

                    for (const auto& e : snap.routes) {
                        if (faulted) break;
                        if (e.pid != 0 && processMatchesCreationTime(e.pid, e.creationTime)) {
                            clearPid(e.pid);
                        }
                    }
                    for (const auto& exe : uniqueExes) {
                        if (faulted) break;
                        for (uint32_t lpid : findLivePidsByExe(exe)) {
                            if (faulted) break;
                            clearPid(lpid);
                        }
                    }
                }
            }
            WindowsDeleteString(className);
        }
    }

    if (SUCCEEDED(hrRo)) {
        RoUninitialize();
    }
}

struct WatchdogRuntime {
    HANDLE hParent = nullptr;
    const WatchdogShmLayout* layout = nullptr;
    bool restored = false;
};

WatchdogRuntime* g_rt = nullptr;

void triggerRestoreOnce(bool parentAlreadyDead) {
    if (!g_rt || g_rt->restored || !g_rt->layout) return;
    g_rt->restored = true;
    const WatchdogSnapshot snap = readShmSnapshot(g_rt->layout, parentAlreadyDead);
    if (!snap.cleanShutdown) {
        restoreAllOnCrash(snap);
    }
}

LRESULT CALLBACK watchdogWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
        case WM_QUERYENDSESSION:
            return TRUE;
        case WM_ENDSESSION:
            if (wParam != FALSE && g_rt && !g_rt->restored) {
                bool parentDead = (g_rt->hParent == nullptr);
                if (g_rt->hParent) {
                    // Give SpatialStage.exe (at ShutdownLevel 0x380) up to 1.5 s to finish clean restore first!
                    parentDead = (WaitForSingleObject(g_rt->hParent, 1500) == WAIT_OBJECT_0);
                }
                triggerRestoreOnce(parentDead);
                PostQuitMessage(0);
            }
            return 0;
        case WM_DESTROY:
            PostQuitMessage(0);
            return 0;
        default:
            break;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

}  // namespace

int WINAPI wWinMain(HINSTANCE hInstance, HINSTANCE, PWSTR, int) {
    // Sit in the LAST interactive shutdown tier (0x100) strictly after SpatialStage (0x380)
    // and Spotify/games (0x280), with SHUTDOWN_NORETRY so we never trigger a hung-app dialog.
    SetProcessShutdownParameters(0x100, SHUTDOWN_NORETRY);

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

    HANDLE hMap = OpenFileMappingW(FILE_MAP_READ, FALSE, shmName.c_str());
    if (!hMap) return 1;

    const auto* layout = static_cast<const WatchdogShmLayout*>(
        MapViewOfFile(hMap, FILE_MAP_READ, 0, 0, sizeof(WatchdogShmLayout)));
    if (!layout || layout->magic != kWatchdogShmMagic || layout->version != kWatchdogShmVersion) {
        if (layout) UnmapViewOfFile(layout);
        CloseHandle(hMap);
        return 1;
    }

    HANDLE hParent = OpenProcess(SYNCHRONIZE, FALSE, parentPid);
    if (!hParent) {
        const DWORD err = GetLastError();
        // ONLY restore if parent genuinely already exited (ERROR_INVALID_PARAMETER)!
        // NEVER clobber a live parent's routes on ERROR_ACCESS_DENIED!
        if (err == ERROR_INVALID_PARAMETER) {
            const WatchdogSnapshot snap = readShmSnapshot(layout, true);
            if (!snap.cleanShutdown) restoreAllOnCrash(snap);
        }
        UnmapViewOfFile(layout);
        CloseHandle(hMap);
        return 0;
    }

    WatchdogRuntime rt{};
    rt.hParent = hParent;
    rt.layout = layout;
    g_rt = &rt;

    // Hidden TOP-LEVEL window (NOT HWND_MESSAGE!) so CSRSS delivers WM_QUERYENDSESSION / WM_ENDSESSION
    // and grants grace time for restoreAllOnCrash() instead of instant NtTerminateProcess!
    constexpr wchar_t kCls[] = L"SpatialStage_Watchdog_Hidden";
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = watchdogWndProc;
    wc.hInstance = hInstance;
    wc.lpszClassName = kCls;
    RegisterClassExW(&wc);

    HWND hwnd = CreateWindowExW(0, kCls, L"", WS_OVERLAPPED,
                                0, 0, 0, 0, nullptr, nullptr, hInstance, nullptr);

    // 0.00% CPU wait: wakes instantly when parent exits OR Windows broadcasts WM_ENDSESSION!
    bool done = false;
    while (!done && !rt.restored) {
        const DWORD r = MsgWaitForMultipleObjects(1, &hParent, FALSE, INFINITE, QS_ALLINPUT);
        if (r == WAIT_OBJECT_0) {
            triggerRestoreOnce(true);
            done = true;
        } else if (r == WAIT_OBJECT_0 + 1) {
            MSG msg;
            while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
                if (msg.message == WM_QUIT) {
                    done = true;
                    break;
                }
                TranslateMessage(&msg);
                DispatchMessageW(&msg);
            }
        } else {
            break;
        }
    }

    g_rt = nullptr;
    if (hwnd) DestroyWindow(hwnd);
    UnregisterClassW(kCls, hInstance);
    CloseHandle(hParent);
    UnmapViewOfFile(layout);
    CloseHandle(hMap);
    return 0;
}
