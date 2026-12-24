#include "audio/app_router.h"

#include <windows.h>
#include <mmdeviceapi.h>
#include <roapi.h>
#include <shlobj.h>
#include <tlhelp32.h>
#include <winstring.h>
#include <inspectable.h>
#include <wrl/client.h>

#include <algorithm>
#include <cwctype>
#include <filesystem>
#include <fstream>

#include "audio/audio_device.h"
#include "audio/watchdog_shm.h"

using Microsoft::WRL::ComPtr;

namespace spatial {

namespace {

static const GUID kIidPolicy21H2 = {
    0xab3d4648, 0xe242, 0x459f, {0xb0, 0x2f, 0x54, 0x1c, 0x70, 0x30, 0x63, 0x24}
};
static const GUID kIidPolicyDownlevel = {
    0x2a59116d, 0x6c4f, 0x45e0, {0xa7, 0x4f, 0x70, 0x7e, 0x3f, 0xef, 0x92, 0x58}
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
    // Slot 25
    virtual HRESULT STDMETHODCALLTYPE SetPersistedDefaultAudioEndpoint(
        DWORD processId, EDataFlow flow, ERole role, HSTRING deviceId) = 0;
    // Slot 26
    virtual HRESULT STDMETHODCALLTYPE GetPersistedDefaultAudioEndpoint(
        DWORD processId, EDataFlow flow, ERole role, HSTRING* deviceId) = 0;
    // Slot 27
    virtual HRESULT STDMETHODCALLTYPE ClearAllPersistedApplicationDefaultEndpoints() = 0;
};

bool acquirePolicyFactory(ComPtr<IAudioPolicyConfigFactoryVtbl>& out) {
    HSTRING className = nullptr;
    const wchar_t* kName = L"Windows.Media.Internal.AudioPolicyConfig";
    if (FAILED(WindowsCreateString(kName, static_cast<UINT32>(wcslen(kName)), &className))) {
        return false;
    }
    ComPtr<IInspectable> insp;
    HRESULT hr = RoGetActivationFactory(className, IID_PPV_ARGS(&insp));
    WindowsDeleteString(className);
    if (FAILED(hr) || !insp) return false;

    if (SUCCEEDED(insp->QueryInterface(kIidPolicy21H2, reinterpret_cast<void**>(out.GetAddressOf())))) {
        return true;
    }
    if (SUCCEEDED(insp->QueryInterface(kIidPolicyDownlevel, reinterpret_cast<void**>(out.GetAddressOf())))) {
        return true;
    }
    return false;
}

std::wstring toLowerW(std::wstring s) {
    for (auto& c : s) c = static_cast<wchar_t>(std::towlower(c));
    return s;
}

}  // namespace

AppRouter::~AppRouter() {
    shutdown();
}

std::wstring AppRouter::formatSwdRenderId(const std::wstring& mmDeviceId) {
    if (mmDeviceId.empty()) return {};
    if (mmDeviceId.rfind(L"\\\\?\\SWD#MMDEVAPI#", 0) == 0) return mmDeviceId;
    return L"\\\\?\\SWD#MMDEVAPI#" + mmDeviceId + L"#{e6327cad-dcec-4949-ae8a-991e976a79d2}";
}

std::wstring AppRouter::extractEndpointGuid(const std::wstring& mmDeviceId) {
    // MMDevice ID looks like "{0.0.0.00000000}.{xxxxxxxx-xxxx-xxxx-xxxx-xxxxxxxxxxxx}"
    const size_t lastOpen = mmDeviceId.rfind(L'{');
    const size_t lastClose = mmDeviceId.rfind(L'}');
    if (lastOpen != std::wstring::npos && lastClose != std::wstring::npos && lastClose > lastOpen) {
        return toLowerW(mmDeviceId.substr(lastOpen, lastClose - lastOpen + 1));
    }
    return toLowerW(mmDeviceId);
}

bool AppRouter::setPersistedEndpointRaw(uint32_t pid, const std::wstring* swdRenderIdOrNull) {
    ComPtr<IAudioPolicyConfigFactoryVtbl> factory;
    if (!acquirePolicyFactory(factory)) return false;

    HSTRING hDev = nullptr;
    if (swdRenderIdOrNull && !swdRenderIdOrNull->empty()) {
        if (FAILED(WindowsCreateString(swdRenderIdOrNull->c_str(),
                                       static_cast<UINT32>(swdRenderIdOrNull->size()), &hDev))) {
            return false;
        }
    }

    const HRESULT hr1 = factory->SetPersistedDefaultAudioEndpoint(pid, eRender, eConsole, hDev);
    const HRESULT hr2 = factory->SetPersistedDefaultAudioEndpoint(pid, eRender, eMultimedia, hDev);
    if (hDev) WindowsDeleteString(hDev);
    return SUCCEEDED(hr1) && SUCCEEDED(hr2);
}

bool AppRouter::getPersistedEndpointRaw(uint32_t pid, std::wstring& outSwdId) {
    outSwdId.clear();
    ComPtr<IAudioPolicyConfigFactoryVtbl> factory;
    if (!acquirePolicyFactory(factory)) return false;

    HSTRING hDev = nullptr;
    const HRESULT hr = factory->GetPersistedDefaultAudioEndpoint(pid, eRender, eConsole, &hDev);
    if (FAILED(hr)) return false;
    if (hDev) {
        UINT32 len = 0;
        const wchar_t* raw = WindowsGetStringRawBuffer(hDev, &len);
        if (raw && len > 0) outSwdId.assign(raw, len);
        WindowsDeleteString(hDev);
    }
    return true;
}

int AppRouter::recoverOrphanedRegistryRoutes(const std::vector<std::wstring>& knownVirtualSinkIds) {
    if (knownVirtualSinkIds.empty()) return 0;

    std::vector<std::wstring> sinkGuids;
    for (const auto& id : knownVirtualSinkIds) {
        const std::wstring g = extractEndpointGuid(id);
        if (!g.empty()) sinkGuids.push_back(g);
    }
    if (sinkGuids.empty()) return 0;

    int cleaned = 0;
    // Windows stores per-app volume mixer overrides under:
    //   HKCU\Software\Microsoft\Multimedia\Audio\DefaultEndpoint\<appKey>
    // We ONLY delete individual values/subkeys referencing our own virtual sink GUIDs!
    constexpr const wchar_t* kBasePath = L"Software\\Microsoft\\Multimedia\\Audio\\DefaultEndpoint";
    HKEY hRoot = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kBasePath, 0, KEY_READ | KEY_WRITE, &hRoot) != ERROR_SUCCESS) {
        return 0;
    }

    std::vector<std::wstring> subkeys;
    wchar_t nameBuf[512];
    for (DWORD idx = 0; ; ++idx) {
        DWORD nameLen = 512;
        if (RegEnumKeyExW(hRoot, idx, nameBuf, &nameLen, nullptr, nullptr, nullptr, nullptr) != ERROR_SUCCESS) {
            break;
        }
        subkeys.emplace_back(nameBuf, nameLen);
    }

    for (const auto& sub : subkeys) {
        HKEY hSub = nullptr;
        if (RegOpenKeyExW(hRoot, sub.c_str(), 0, KEY_READ | KEY_WRITE, &hSub) != ERROR_SUCCESS) {
            continue;
        }
        std::vector<std::wstring> valuesToDelete;
        wchar_t valName[256];
        BYTE data[1024];
        for (DWORD vi = 0; ; ++vi) {
            DWORD valLen = 256;
            DWORD dataLen = sizeof(data);
            DWORD type = 0;
            if (RegEnumValueW(hSub, vi, valName, &valLen, nullptr, &type, data, &dataLen) != ERROR_SUCCESS) {
                break;
            }
            if (type == REG_SZ || type == REG_EXPAND_SZ) {
                std::wstring valStr(reinterpret_cast<const wchar_t*>(data), dataLen / sizeof(wchar_t));
                const std::wstring low = toLowerW(valStr);
                for (const auto& g : sinkGuids) {
                    if (low.find(g) != std::wstring::npos) {
                        valuesToDelete.emplace_back(valName, valLen);
                        break;
                    }
                }
            }
        }
        for (const auto& vn : valuesToDelete) {
            if (RegDeleteValueW(hSub, vn.c_str()) == ERROR_SUCCESS) {
                ++cleaned;
            }
            const std::wstring pName = vn + L"_p";
            RegDeleteValueW(hSub, pName.c_str());
        }
        RegCloseKey(hSub);
    }

    RegCloseKey(hRoot);
    return cleaned;
}

std::vector<uint32_t> AppRouter::findLivePidsByExeName(const std::wstring& exeName) {
    std::vector<uint32_t> pids;
    if (exeName.empty()) return pids;
    const std::wstring target = toLowerW(exeName);
    const DWORD selfPid = GetCurrentProcessId();

    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return pids;

    PROCESSENTRY32W pe{};
    pe.dwSize = sizeof(pe);
    if (Process32FirstW(snap, &pe)) {
        do {
            if (pe.th32ProcessID != 0 && pe.th32ProcessID != selfPid) {
                if (toLowerW(pe.szExeFile) == target) {
                    pids.push_back(pe.th32ProcessID);
                }
            }
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);
    return pids;
}

int AppRouter::scrubRegistryRoutesForExe(const std::wstring& exeName,
                                         const std::vector<std::wstring>& virtualSinkIds) {
    if (exeName.empty() || virtualSinkIds.empty()) return 0;

    std::vector<std::wstring> sinkGuids;
    for (const auto& id : virtualSinkIds) {
        const std::wstring g = extractEndpointGuid(id);
        if (!g.empty()) sinkGuids.push_back(g);
    }
    if (sinkGuids.empty()) return 0;

    const std::wstring targetLower = toLowerW(exeName);
    const std::wstring slashSuffix = L"\\" + targetLower;
    std::wstring stemLower = targetLower;
    if (stemLower.size() > 4 && stemLower.rfind(L".exe") == stemLower.size() - 4) {
        stemLower.resize(stemLower.size() - 4);
    }

    auto matchesAppKey = [&](const std::wstring& defVal) -> bool {
        const std::wstring low = toLowerW(defVal);
        if (low.empty()) return false;
        if (low == targetLower) return true;
        if (low.size() >= slashSuffix.size() &&
            low.compare(low.size() - slashSuffix.size(), slashSuffix.size(), slashSuffix) == 0) {
            return true;
        }
        // UWP AUMID matching (e.g. Microsoft.ZuneMusic_... for Microsoft.Media.Player.exe)
        if (low.find(L'!') != std::wstring::npos) {
            if (!stemLower.empty() && low.find(stemLower) != std::wstring::npos) return true;
            if (targetLower == L"microsoft.media.player.exe" &&
                low.find(L"microsoft.zunemusic") != std::wstring::npos) {
                return true;
            }
        }
        return false;
    };

    int cleaned = 0;
    constexpr const wchar_t* kBasePath = L"Software\\Microsoft\\Multimedia\\Audio\\DefaultEndpoint";
    HKEY hRoot = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kBasePath, 0, KEY_READ | KEY_WRITE, &hRoot) != ERROR_SUCCESS) {
        return 0;
    }

    std::vector<std::wstring> subkeys;
    wchar_t nameBuf[512];
    for (DWORD idx = 0; ; ++idx) {
        DWORD nameLen = 512;
        if (RegEnumKeyExW(hRoot, idx, nameBuf, &nameLen, nullptr, nullptr, nullptr, nullptr) != ERROR_SUCCESS) {
            break;
        }
        subkeys.emplace_back(nameBuf, nameLen);
    }

    for (const auto& sub : subkeys) {
        HKEY hSub = nullptr;
        if (RegOpenKeyExW(hRoot, sub.c_str(), 0, KEY_READ | KEY_WRITE, &hSub) != ERROR_SUCCESS) {
            continue;
        }
        wchar_t defBuf[1024] = {};
        DWORD defSize = sizeof(defBuf) - sizeof(wchar_t);
        DWORD defType = 0;
        bool appMatched = false;
        if (RegQueryValueExW(hSub, nullptr, nullptr, &defType,
                             reinterpret_cast<BYTE*>(defBuf), &defSize) == ERROR_SUCCESS &&
            (defType == REG_SZ || defType == REG_EXPAND_SZ)) {
            appMatched = matchesAppKey(defBuf);
        }

        if (appMatched) {
            std::vector<std::wstring> valuesToDelete;
            wchar_t valName[256];
            BYTE data[1024];
            for (DWORD vi = 0; ; ++vi) {
                DWORD valLen = 256;
                DWORD dataLen = sizeof(data);
                DWORD type = 0;
                if (RegEnumValueW(hSub, vi, valName, &valLen, nullptr, &type, data, &dataLen) != ERROR_SUCCESS) {
                    break;
                }
                if (valLen == 0) continue; // Never delete the (default) app identifier!
                if (type == REG_SZ || type == REG_EXPAND_SZ) {
                    std::wstring valStr(reinterpret_cast<const wchar_t*>(data), dataLen / sizeof(wchar_t));
                    const std::wstring low = toLowerW(valStr);
                    for (const auto& g : sinkGuids) {
                        if (low.find(g) != std::wstring::npos) {
                            valuesToDelete.emplace_back(valName, valLen);
                            break;
                        }
                    }
                }
            }
            for (const auto& vn : valuesToDelete) {
                if (RegDeleteValueW(hSub, vn.c_str()) == ERROR_SUCCESS) {
                    ++cleaned;
                }
                const std::wstring pName = vn + L"_p";
                RegDeleteValueW(hSub, pName.c_str());
            }
        }
        RegCloseKey(hSub);
    }

    RegCloseKey(hRoot);
    return cleaned;
}

bool AppRouter::isKnownVirtualSinkLocked(const std::wstring& sinkId) const {
    const std::wstring g = extractEndpointGuid(sinkId);
    if (g.empty()) return false;
    for (const auto& v : knownVirtualSinkIds_) {
        if (extractEndpointGuid(v) == g) return true;
    }
    return false;
}

uint64_t AppRouter::queryProcessCreationTime(uint32_t pid) {
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!h) return 0;
    FILETIME create{}, exit{}, kern{}, user{};
    uint64_t ct = 0;
    if (GetProcessTimes(h, &create, &exit, &kern, &user)) {
        ct = (static_cast<uint64_t>(create.dwHighDateTime) << 32) | create.dwLowDateTime;
    }
    CloseHandle(h);
    return ct;
}

std::wstring AppRouter::getWalPath() {
    wchar_t* appData = nullptr;
    std::wstring dir;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &appData)) && appData) {
        dir = std::wstring(appData) + L"\\SpatialStage";
        CoTaskMemFree(appData);
    } else {
        dir = L".";
    }
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    return dir + L"\\active_routes.json";
}

std::wstring getGlobalWalPath() {
    wchar_t* appData = nullptr;
    std::wstring dir;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &appData)) && appData) {
        dir = std::wstring(appData) + L"\\SpatialStage";
        CoTaskMemFree(appData);
    } else {
        dir = L".";
    }
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    return dir + L"\\global_mode_wal.txt";
}

bool AppRouter::recoverGlobalModeWalIfPresent() {
    const std::wstring path = getGlobalWalPath();
    if (!std::filesystem::exists(path)) return false;
    std::ifstream f(path);
    std::string origIdUtf8;
    if (f) std::getline(f, origIdUtf8);
    f.close();

    bool restored = false;
    if (!origIdUtf8.empty()) {
        restored = AudioDeviceManager::setDefaultRenderEndpoint(AudioDeviceManager::utf8ToWide(origIdUtf8));
    }
    if (!restored) {
        auto eps = AudioDeviceManager::enumerateRenderEndpoints();
        std::wstring fallback = AudioDeviceManager::chooseBestPhysicalOutput(eps);
        if (!fallback.empty()) restored = AudioDeviceManager::setDefaultRenderEndpoint(fallback);
    }
    std::error_code ec;
    std::filesystem::remove(path, ec);
    return restored;
}

void AppRouter::setGlobalModeWatchdogState(bool active,
                                           const std::wstring& origConsoleId,
                                           const std::wstring& origMultimediaId) {
    std::lock_guard<std::mutex> lk(mu_);
    if (shmPtr_) {
        auto* layout = static_cast<WatchdogShmLayout*>(shmPtr_);
        InterlockedIncrement(&layout->seqLock);
        wcsncpy_s(layout->originalDefaultConsoleId, 128, origConsoleId.c_str(), _TRUNCATE);
        wcsncpy_s(layout->originalDefaultMultimediaId, 128, origMultimediaId.c_str(), _TRUNCATE);
        InterlockedExchange(&layout->globalModeActive, active ? 1 : 0);
        InterlockedIncrement(&layout->seqLock);
    }
    const std::wstring path = getGlobalWalPath();
    if (active && !origConsoleId.empty()) {
        std::ofstream f(path, std::ios::trunc);
        if (f) f << AudioDeviceManager::wideToUtf8(origConsoleId) << "\n";
    } else {
        std::error_code ec;
        std::filesystem::remove(path, ec);
    }
}

bool AppRouter::routeProcessGroup(const std::vector<uint32_t>& pids, const std::wstring& exeName,
                                  const std::wstring& sinkEndpointId, bool persistAcrossExit) {
    bool any = false;
    for (uint32_t pid : pids) {
        if (routeProcess(pid, exeName, sinkEndpointId, persistAcrossExit)) any = true;
    }
    return any;
}

bool AppRouter::unrouteProcessGroup(const std::vector<uint32_t>& pids, const std::wstring& exeName) {
    bool any = false;
    std::wstring resolvedExe = exeName;
    if (resolvedExe.empty()) {
        std::lock_guard<std::mutex> lk(mu_);
        for (uint32_t pid : pids) {
            for (const auto& r : routed_) {
                if (r.pid == pid && !r.exeName.empty()) {
                    resolvedExe = r.exeName;
                    break;
                }
            }
            if (!resolvedExe.empty()) break;
        }
    }

    for (uint32_t pid : pids) {
        if (unrouteProcess(pid)) any = true;
    }

    if (!resolvedExe.empty()) {
        // Also unroute ANY respawned live child PIDs (Spotify/Chrome/Electron respawn audio workers!)
        const auto livePids = findLivePidsByExeName(resolvedExe);
        for (uint32_t lpid : livePids) {
            if (setPersistedEndpointRaw(lpid, nullptr)) any = true;
        }
        // Scrub persisted registry entries for dead PIDs pointing at our virtual sinks!
        std::vector<std::wstring> sinksCopy;
        {
            std::lock_guard<std::mutex> lk(mu_);
            sinksCopy = knownVirtualSinkIds_;
            const std::wstring lowExe = toLowerW(resolvedExe);
            routed_.erase(std::remove_if(routed_.begin(), routed_.end(),
                                         [&](const RoutedProcessInfo& r) { return toLowerW(r.exeName) == lowExe; }),
                          routed_.end());
            routedExeHistory_.erase(std::remove_if(routedExeHistory_.begin(), routedExeHistory_.end(),
                                                   [&](const ExeRouteRecord& rec) { return toLowerW(rec.exeName) == lowExe; }),
                                    routedExeHistory_.end());
            syncWatchdogShmLocked();
            writeWalLocked();
        }
        if (scrubRegistryRoutesForExe(resolvedExe, sinksCopy) > 0) any = true;
    }
    return any;
}

bool AppRouter::initialize(const std::vector<std::wstring>& knownVirtualSinkIds) {
    {
        std::lock_guard<std::mutex> lk(mu_);
        knownVirtualSinkIds_ = knownVirtualSinkIds;
    }

    // 0. Recover Windows Default Device if previous session crashed while in Global Mode!
    recoverGlobalModeWalIfPresent();

    // 1. Cold Power-Loss Recovery ONLY if a stale WAL (active_routes.json) survived an unclean
    //    crash/power-loss (never touches the user's own manual Windows Volume Mixer entries!).
    const std::wstring walPath = getWalPath();
    if (std::filesystem::exists(walPath)) {
        recoverOrphanedRegistryRoutes(knownVirtualSinkIds);
        std::error_code ec;
        std::filesystem::remove(walPath, ec);
    }

    // 2. Verify IAudioPolicyConfigFactory COM availability
    ComPtr<IAudioPolicyConfigFactoryVtbl> factory;
    factoryReady_ = acquirePolicyFactory(factory);

    // 3. Create Shared Memory & Launch Out-of-Process Watchdog
    const DWORD selfPid = GetCurrentProcessId();
    shmName_ = L"Local\\SpatialStage_Watchdog_" + std::to_wstring(selfPid);
    HANDLE hMap = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE,
                                     0, sizeof(WatchdogShmLayout), shmName_.c_str());
    if (hMap) {
        void* view = MapViewOfFile(hMap, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(WatchdogShmLayout));
        if (view) {
            shmHandle_ = hMap;
            shmPtr_ = view;
            auto* layout = static_cast<WatchdogShmLayout*>(shmPtr_);
            std::memset(layout, 0, sizeof(WatchdogShmLayout));
            layout->magic = kWatchdogShmMagic;
            layout->version = kWatchdogShmVersion;
            layout->parentPid = selfPid;
            layout->cleanShutdown = 0;
            launchWatchdog();
        } else {
            CloseHandle(hMap);
        }
    }
    return factoryReady_;
}

void AppRouter::shutdown() {
    // CRITICAL: ALWAYS pass includePersistent=true on shutdown so NO app or game
    // can EVER stay pinned to a closed virtual sink after SpatialStage exits!
    unrouteAll(true);
    stopWatchdog(true);

    std::lock_guard<std::mutex> lk(mu_);
    if (shmPtr_) {
        UnmapViewOfFile(shmPtr_);
        shmPtr_ = nullptr;
    }
    if (shmHandle_) {
        CloseHandle(static_cast<HANDLE>(shmHandle_));
        shmHandle_ = nullptr;
    }
    // Remove WAL file cleanly on graceful shutdown
    std::error_code ec;
    std::filesystem::remove(getWalPath(), ec);
}

bool AppRouter::routeProcess(uint32_t pid, const std::wstring& exeName,
                             const std::wstring& sinkEndpointId, bool persistAcrossExit) {
    if (!factoryReady_ || pid == 0 || pid == GetCurrentProcessId() || sinkEndpointId.empty()) {
        return false;
    }
    const std::wstring swd = formatSwdRenderId(sinkEndpointId);
    if (!setPersistedEndpointRaw(pid, &swd)) {
        return false;
    }

    std::lock_guard<std::mutex> lk(mu_);
    const uint64_t ct = queryProcessCreationTime(pid);
    bool updated = false;
    for (auto& r : routed_) {
        if (r.pid == pid) {
            r.exeName = exeName;
            r.targetSinkId = sinkEndpointId;
            r.creationTime = ct;
            r.persistedGameProfile = persistAcrossExit;
            updated = true;
            break;
        }
    }
    if (!updated) {
        RoutedProcessInfo info;
        info.pid = pid;
        info.creationTime = ct;
        info.exeName = exeName;
        info.targetSinkId = sinkEndpointId;
        info.persistedGameProfile = persistAcrossExit;
        routed_.push_back(std::move(info));
    }
    if (!exeName.empty() && isKnownVirtualSinkLocked(sinkEndpointId)) {
        const std::wstring lowExe = toLowerW(exeName);
        bool histFound = false;
        for (auto& h : routedExeHistory_) {
            if (toLowerW(h.exeName) == lowExe) {
                h.sinkEndpointId = sinkEndpointId;
                histFound = true;
                break;
            }
        }
        if (!histFound) {
            routedExeHistory_.push_back({exeName, sinkEndpointId});
        }
    }
    syncWatchdogShmLocked();
    writeWalLocked();
    return true;
}

bool AppRouter::unrouteProcess(uint32_t pid) {
    if (pid == 0) return false;
    const bool ok = setPersistedEndpointRaw(pid, nullptr);

    std::wstring matchedExe;
    std::vector<std::wstring> sinksCopy;
    {
        std::lock_guard<std::mutex> lk(mu_);
        for (const auto& r : routed_) {
            if (r.pid == pid) {
                matchedExe = r.exeName;
                break;
            }
        }
        sinksCopy = knownVirtualSinkIds_;
        routed_.erase(std::remove_if(routed_.begin(), routed_.end(),
                                     [pid](const RoutedProcessInfo& r) { return r.pid == pid; }),
                      routed_.end());
        syncWatchdogShmLocked();
        writeWalLocked();
    }
    if (!ok && !matchedExe.empty()) {
        // Dead PID fallback: clear any live sibling PIDs + scrub stale virtual-sink registry entry!
        for (uint32_t lpid : findLivePidsByExeName(matchedExe)) {
            setPersistedEndpointRaw(lpid, nullptr);
        }
        scrubRegistryRoutesForExe(matchedExe, sinksCopy);
    }
    return ok;
}

void AppRouter::unrouteAll(bool includePersistent) {
    std::vector<uint32_t> toRestore;
    std::vector<std::wstring> exesToScrub;
    std::vector<std::wstring> sinksCopy;
    auto pushUniqueExe = [&](const std::wstring& exe) {
        if (exe.empty()) return;
        const std::wstring low = toLowerW(exe);
        for (const auto& existing : exesToScrub) {
            if (toLowerW(existing) == low) return;
        }
        exesToScrub.push_back(exe);
    };

    {
        std::lock_guard<std::mutex> lk(mu_);
        sinksCopy = knownVirtualSinkIds_;
        for (const auto& r : routed_) {
            if (includePersistent || !r.persistedGameProfile) {
                toRestore.push_back(r.pid);
                if (isKnownVirtualSinkLocked(r.targetSinkId)) {
                    pushUniqueExe(r.exeName);
                }
            }
        }
        if (includePersistent) {
            for (const auto& h : routedExeHistory_) {
                pushUniqueExe(h.exeName);
            }
        }
    }

    for (uint32_t pid : toRestore) {
        setPersistedEndpointRaw(pid, nullptr);
    }
    for (const auto& exe : exesToScrub) {
        // Live sibling/respawned PIDs (e.g. Spotify/Chrome audio subprocesses)
        for (uint32_t lpid : findLivePidsByExeName(exe)) {
            setPersistedEndpointRaw(lpid, nullptr);
        }
        // Dead-PID registry cleanup (e.g. Spotify closed before SpatialStage exited!)
        scrubRegistryRoutesForExe(exe, sinksCopy);
    }

    {
        std::lock_guard<std::mutex> lk(mu_);
        if (includePersistent) {
            routed_.clear();
            routedExeHistory_.clear();
        } else {
            routed_.erase(std::remove_if(routed_.begin(), routed_.end(),
                                         [](const RoutedProcessInfo& r) { return !r.persistedGameProfile; }),
                          routed_.end());
        }
        syncWatchdogShmLocked();
        writeWalLocked();
    }
}

void AppRouter::rerouteAllTo(const std::wstring& newSinkEndpointId) {
    if (newSinkEndpointId.empty()) return;
    std::vector<RoutedProcessInfo> snap = listRoutedProcesses();
    for (const auto& r : snap) {
        routeProcess(r.pid, r.exeName, newSinkEndpointId, r.persistedGameProfile);
    }
}

bool AppRouter::isProcessRoutedTo(uint32_t pid, const std::wstring& sinkEndpointId) const {
    std::wstring current;
    if (!getPersistedEndpointRaw(pid, current) || current.empty()) return false;
    const std::wstring targetGuid = extractEndpointGuid(sinkEndpointId);
    return toLowerW(current).find(targetGuid) != std::wstring::npos;
}

std::vector<RoutedProcessInfo> AppRouter::listRoutedProcesses() const {
    std::lock_guard<std::mutex> lk(mu_);
    return routed_;
}

void AppRouter::syncWatchdogShmLocked() {
    if (!shmPtr_) return;
    auto* layout = static_cast<WatchdogShmLayout*>(shmPtr_);
    InterlockedIncrement(&layout->seqLock); // Odd = writing
    uint32_t count = 0;
    for (const auto& r : routed_) {
        if (count >= kMaxWatchdogRoutes) break;
        auto& dst = layout->routes[count++];
        dst.pid = r.pid;
        dst.active = 1;
        dst.creationTimeFileTime = r.creationTime;
        wcsncpy_s(dst.exeName, 64, r.exeName.c_str(), _TRUNCATE);
        const std::wstring guid = isKnownVirtualSinkLocked(r.targetSinkId)
                                      ? extractEndpointGuid(r.targetSinkId)
                                      : L"";
        wcsncpy_s(dst.sinkGuid, 48, guid.c_str(), _TRUNCATE);
    }
    // Also record any exe from routedExeHistory_ not already represented with a sinkGuid
    // so even if Spotify exited BEFORE SpatialStage crashed, the watchdog still scrubs its registry key!
    for (const auto& h : routedExeHistory_) {
        if (count >= kMaxWatchdogRoutes) break;
        const std::wstring lowExe = toLowerW(h.exeName);
        bool covered = false;
        for (uint32_t i = 0; i < count; ++i) {
            if (toLowerW(layout->routes[i].exeName) == lowExe && layout->routes[i].sinkGuid[0] != L'\0') {
                covered = true;
                break;
            }
        }
        if (covered) continue;
        auto& dst = layout->routes[count++];
        dst.pid = 0;
        dst.active = 1;
        dst.creationTimeFileTime = 0;
        wcsncpy_s(dst.exeName, 64, h.exeName.c_str(), _TRUNCATE);
        const std::wstring guid = extractEndpointGuid(h.sinkEndpointId);
        wcsncpy_s(dst.sinkGuid, 48, guid.c_str(), _TRUNCATE);
    }
    layout->routeCount = count;
    InterlockedIncrement(&layout->seqLock); // Even = consistent
}

void AppRouter::writeWalLocked() {
    std::ofstream f(getWalPath(), std::ios::trunc);
    if (!f) return;
    f << "{\n  \"parent_pid\": " << GetCurrentProcessId() << ",\n  \"routes\": [\n";
    for (size_t i = 0; i < routed_.size(); ++i) {
        const auto& r = routed_[i];
        f << "    {\"pid\": " << r.pid
          << ", \"exe\": \"" << AudioDeviceManager::wideToUtf8(r.exeName) << "\""
          << ", \"sink\": \"" << AudioDeviceManager::wideToUtf8(r.targetSinkId) << "\"}"
          << (i + 1 < routed_.size() ? "," : "") << "\n";
    }
    f << "  ]\n}\n";
}

void AppRouter::launchWatchdog() {
    wchar_t exePath[MAX_PATH] = {};
    if (GetModuleFileNameW(nullptr, exePath, MAX_PATH) == 0) return;
    std::filesystem::path wdPath = std::filesystem::path(exePath).parent_path() / L"spatial_watchdog.exe";
    if (!std::filesystem::exists(wdPath)) return;

    std::wstring cmd = L"\"" + wdPath.wstring() + L"\" " +
                       std::to_wstring(GetCurrentProcessId()) + L" " + shmName_;
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    std::vector<wchar_t> cmdBuf(cmd.begin(), cmd.end());
    cmdBuf.push_back(L'\0');

    if (CreateProcessW(wdPath.c_str(), cmdBuf.data(), nullptr, nullptr, FALSE,
                       CREATE_NO_WINDOW | DETACHED_PROCESS, nullptr, nullptr, &si, &pi)) {
        CloseHandle(pi.hThread);
        watchdogProcess_ = pi.hProcess;
    }
}

void AppRouter::stopWatchdog(bool cleanExit) {
    if (shmPtr_ && cleanExit) {
        auto* layout = static_cast<WatchdogShmLayout*>(shmPtr_);
        InterlockedExchange(&layout->cleanShutdown, 1);
    }
    if (watchdogProcess_) {
        // Watchdog stays alive until parent exits (or we terminate it cleanly on graceful shutdown)
        if (cleanExit) {
            TerminateProcess(static_cast<HANDLE>(watchdogProcess_), 0);
        }
        CloseHandle(static_cast<HANDLE>(watchdogProcess_));
        watchdogProcess_ = nullptr;
    }
}

}  // namespace spatial
