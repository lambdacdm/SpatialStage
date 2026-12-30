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
#include <cstring>
#include <cwctype>
#include <filesystem>
#include <fstream>
#include <sstream>

#include "audio/audio_device.h"
#include "audio/policy_config_seh.h"
#include "audio/watchdog_shm.h"

using Microsoft::WRL::ComPtr;

namespace spatial {

namespace {

constexpr const wchar_t* kDefaultEndpointRegPath = L"Software\\Microsoft\\Multimedia\\Audio\\DefaultEndpoint";

std::atomic<bool> s_policyFaulted{false};

bool acquirePolicyFactory(ComPtr<IAudioPolicyConfigFactoryVtbl>& out) {
    if (s_policyFaulted.load(std::memory_order_acquire)) return false;

    HSTRING className = nullptr;
    const wchar_t* kName = L"Windows.Media.Internal.AudioPolicyConfig";
    if (FAILED(WindowsCreateString(kName, static_cast<UINT32>(wcslen(kName)), &className))) {
        return false;
    }
    ComPtr<IInspectable> insp;
    HRESULT hr = RoGetActivationFactory(className, IID_PPV_ARGS(&insp));
    WindowsDeleteString(className);
    if (FAILED(hr) || !insp) return false;

    if (SUCCEEDED(insp->QueryInterface(kIidAudioPolicy21H2, reinterpret_cast<void**>(out.GetAddressOf())))) {
        return true;
    }
    if (SUCCEEDED(insp->QueryInterface(kIidAudioPolicyDownlevel, reinterpret_cast<void**>(out.GetAddressOf())))) {
        return true;
    }
    return false;
}

std::wstring toLowerW(std::wstring s) {
    for (auto& c : s) c = static_cast<wchar_t>(std::towlower(c));
    return s;
}

bool writeTextFileAtomicWriteThrough(const std::wstring& path, const std::string& content) {
    if (path.empty()) return false;
    const std::wstring tmpPath = path + L".tmp";
    HANDLE hFile = CreateFileW(tmpPath.c_str(), GENERIC_WRITE, 0, nullptr,
                               CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (hFile == INVALID_HANDLE_VALUE) return false;

    bool writeOk = true;
    const char* ptr = content.data();
    size_t remaining = content.size();
    while (remaining > 0) {
        const DWORD chunk = static_cast<DWORD>(std::min<size_t>(remaining, 1u << 20));
        DWORD written = 0;
        if (!WriteFile(hFile, ptr, chunk, &written, nullptr) || written == 0) {
            writeOk = false;
            break;
        }
        ptr += written;
        remaining -= written;
    }
    if (writeOk) {
        FlushFileBuffers(hFile);
    }
    CloseHandle(hFile);
    if (!writeOk) {
        DeleteFileW(tmpPath.c_str());
        return false;
    }
    if (!MoveFileExW(tmpPath.c_str(), path.c_str(),
                     MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        DeleteFileW(tmpPath.c_str());
        return false;
    }
    return true;
}

std::string jsonEscapeUtf8(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 8);
    for (unsigned char c : s) {
        switch (c) {
            case '\"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (c >= 0x20) out.push_back(static_cast<char>(c));
                break;
        }
    }
    return out;
}

std::string jsonUnescapeField(const std::string& line, const char* key) {
    const std::string needle = std::string("\"") + key + "\": \"";
    const size_t pos = line.find(needle);
    if (pos == std::string::npos) return {};
    size_t i = pos + needle.size();
    std::string out;
    while (i < line.size()) {
        const char c = line[i++];
        if (c == '\\' && i < line.size()) {
            const char esc = line[i++];
            if (esc == '\"' || esc == '\\') out.push_back(esc);
            else if (esc == 'n') out.push_back('\n');
            else if (esc == 'r') out.push_back('\r');
            else if (esc == 't') out.push_back('\t');
            else out.push_back(esc);
        } else if (c == '\"') {
            break;
        } else {
            out.push_back(c);
        }
    }
    return out;
}

bool queryRegDefaultString(HKEY hSub, std::wstring& out) {
    out.clear();
    DWORD type = 0;
    DWORD dataLen = 0;
    const LSTATUS st0 = RegQueryValueExW(hSub, nullptr, nullptr, &type, nullptr, &dataLen);
    if (st0 != ERROR_SUCCESS || dataLen == 0) return false;
    if (type != REG_SZ && type != REG_EXPAND_SZ) return false;

    std::vector<wchar_t> buf((dataLen / sizeof(wchar_t)) + 2, L'\0');
    DWORD actual = static_cast<DWORD>(buf.size() * sizeof(wchar_t));
    if (RegQueryValueExW(hSub, nullptr, nullptr, &type,
                         reinterpret_cast<BYTE*>(buf.data()), &actual) != ERROR_SUCCESS) {
        return false;
    }
    const size_t nChars = wcsnlen(buf.data(), buf.size());
    out.assign(buf.data(), nChars);
    return !out.empty();
}

bool registryValueContainsAnyGuid(DWORD type,
                                  const BYTE* data,
                                  DWORD dataLen,
                                  const std::vector<std::wstring>& sinkGuidsLower) {
    if (!data || dataLen < sizeof(wchar_t) || sinkGuidsLower.empty()) return false;
    if (type != REG_SZ && type != REG_EXPAND_SZ && type != REG_MULTI_SZ && type != REG_BINARY) {
        return false;
    }
    const size_t nChars = dataLen / sizeof(wchar_t);
    if (nChars == 0) return false;

    std::wstring low;
    low.resize(nChars);
    const auto* wptr = reinterpret_cast<const wchar_t*>(data);
    for (size_t i = 0; i < nChars; ++i) {
        const wchar_t ch = wptr[i];
        low[i] = (ch == L'\0') ? L' ' : static_cast<wchar_t>(std::towlower(ch));
    }
    for (const auto& g : sinkGuidsLower) {
        if (!g.empty() && low.find(g) != std::wstring::npos) {
            return true;
        }
    }
    return false;
}

// ERROR_MORE_DATA-safe enumeration of all non-default values in `hSub`, deleting any value whose
// payload matches `sinkGuidsLower` along with its `_p` timestamp companion.
int scrubSubkeyValuesMatchingGuids(HKEY hSub, const std::vector<std::wstring>& sinkGuidsLower) {
    DWORD maxNameChars = 256;
    DWORD maxDataBytes = 2048;
    if (RegQueryInfoKeyW(hSub, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr,
                         nullptr, &maxNameChars, &maxDataBytes, nullptr, nullptr) == ERROR_SUCCESS) {
        maxNameChars = std::max<DWORD>(maxNameChars + 2, 256);
        maxDataBytes = std::max<DWORD>(maxDataBytes + 4, 2048);
    }

    std::vector<wchar_t> valName(maxNameChars);
    std::vector<BYTE> data(maxDataBytes);
    std::vector<std::wstring> valuesToDelete;

    for (DWORD vi = 0; ; ) {
        DWORD valLen = static_cast<DWORD>(valName.size());
        DWORD dataLen = static_cast<DWORD>(data.size());
        DWORD type = 0;
        const LSTATUS st = RegEnumValueW(hSub, vi, valName.data(), &valLen, nullptr,
                                         &type, data.data(), &dataLen);
        if (st == ERROR_NO_MORE_ITEMS) {
            break;
        }
        if (st == ERROR_MORE_DATA) {
            if (valName.size() < 32768) valName.resize(std::max<size_t>(valName.size() * 2, valLen + 2));
            if (data.size() < (1u << 20)) data.resize(std::max<size_t>(data.size() * 2, dataLen + 4));
            else ++vi; // Defensive cap against pathological huge blobs
            continue;
        }
        ++vi;
        if (st != ERROR_SUCCESS) continue;
        if (valLen == 0) continue; // NEVER delete the (Default) app identity value!

        if (registryValueContainsAnyGuid(type, data.data(), dataLen, sinkGuidsLower)) {
            valuesToDelete.emplace_back(valName.data(), valLen);
        }
    }

    int cleaned = 0;
    for (const auto& vn : valuesToDelete) {
        if (RegDeleteValueW(hSub, vn.c_str()) == ERROR_SUCCESS) {
            ++cleaned;
        }
        const std::wstring pName = vn + L"_p";
        RegDeleteValueW(hSub, pName.c_str());
    }
    return cleaned;
}

std::wstring extractExeFromDefaultVal(const std::wstring& defVal) {
    if (defVal.empty()) return {};
    const size_t slash = defVal.find_last_of(L"\\/");
    if (slash != std::wstring::npos && slash + 1 < defVal.size()) {
        const std::wstring tail = defVal.substr(slash + 1);
        const std::wstring low = toLowerW(tail);
        if (low.size() > 4 && low.rfind(L".exe") == low.size() - 4) {
            return tail;
        }
    }
    const std::wstring low = toLowerW(defVal);
    if (low.size() > 4 && low.rfind(L".exe") == low.size() - 4) {
        return defVal;
    }
    return {};
}

bool getPersistedEndpointRoleWithFactory(IAudioPolicyConfigFactoryVtbl* factory,
                                         uint32_t pid,
                                         ERole role,
                                         std::wstring& outSwdId) {
    outSwdId.clear();
    if (!factory || s_policyFaulted.load(std::memory_order_acquire)) return false;

    wchar_t buf[512] = {};
    const PolicySehResult r = sehGetPersistedEndpoint(factory, pid, eRender, role, buf, 512);
    if (r.faulted) {
        s_policyFaulted.store(true, std::memory_order_release);
        return false;
    }
    if (FAILED(r.hr)) return false;
    if (buf[0] != L'\0') outSwdId.assign(buf);
    return true;
}

bool setPersistedEndpointWithFactory(IAudioPolicyConfigFactoryVtbl* factory,
                                     uint32_t pid,
                                     const std::wstring* swdRenderIdOrNull,
                                     const std::vector<std::wstring>* knownSinkGuidsForCommsClear = nullptr) {
    if (!factory || s_policyFaulted.load(std::memory_order_acquire)) return false;

    HSTRING hDev = nullptr;
    if (swdRenderIdOrNull && !swdRenderIdOrNull->empty()) {
        if (FAILED(WindowsCreateString(swdRenderIdOrNull->c_str(),
                                       static_cast<UINT32>(swdRenderIdOrNull->size()), &hDev))) {
            return false;
        }
    }

    const PolicySehResult r1 = sehSetPersistedEndpoint(factory, pid, eRender, eConsole, hDev);
    PolicySehResult r2{};
    if (!r1.faulted) {
        r2 = sehSetPersistedEndpoint(factory, pid, eRender, eMultimedia, hDev);
    }
    if (hDev) WindowsDeleteString(hDev);
    if (r1.faulted || r2.faulted) {
        s_policyFaulted.store(true, std::memory_order_release);
        return false;
    }

    if (swdRenderIdOrNull && !swdRenderIdOrNull->empty()) {
        // Atomic rollback on partial write so a half-routed PID never leaks untracked!
        if (SUCCEEDED(r1.hr) && FAILED(r2.hr)) {
            sehSetPersistedEndpoint(factory, pid, eRender, eConsole, nullptr);
            return false;
        }
        if (FAILED(r1.hr) && SUCCEEDED(r2.hr)) {
            sehSetPersistedEndpoint(factory, pid, eRender, eMultimedia, nullptr);
            return false;
        }
        return SUCCEEDED(r1.hr) && SUCCEEDED(r2.hr);
    }

    // When clearing (nullptr), also clear eCommunications ONLY if it points to one of our virtual sinks
    // (never touching a user's physical headset communications assignment!).
    if (knownSinkGuidsForCommsClear && !knownSinkGuidsForCommsClear->empty()) {
        std::wstring commCur;
        if (getPersistedEndpointRoleWithFactory(factory, pid, eCommunications, commCur) && !commCur.empty()) {
            const std::wstring low = toLowerW(commCur);
            for (const auto& g : *knownSinkGuidsForCommsClear) {
                if (!g.empty() && low.find(g) != std::wstring::npos) {
                    const PolicySehResult r3 = sehSetPersistedEndpoint(factory, pid, eRender, eCommunications, nullptr);
                    if (r3.faulted) s_policyFaulted.store(true, std::memory_order_release);
                    break;
                }
            }
        }
    }
    return SUCCEEDED(r1.hr) || SUCCEEDED(r2.hr);
}

bool getPersistedEndpointWithFactory(IAudioPolicyConfigFactoryVtbl* factory,
                                     uint32_t pid,
                                     std::wstring& outSwdId) {
    if (getPersistedEndpointRoleWithFactory(factory, pid, eMultimedia, outSwdId) && !outSwdId.empty()) {
        return true;
    }
    return getPersistedEndpointRoleWithFactory(factory, pid, eConsole, outSwdId);
}

bool isPidPersistedToAnyGuid(IAudioPolicyConfigFactoryVtbl* factory,
                             uint32_t pid,
                             const std::vector<std::wstring>& sinkGuidsLower) {
    if (!factory || sinkGuidsLower.empty()) return false;
    const ERole roles[3] = { eMultimedia, eConsole, eCommunications };
    std::wstring cur;
    for (ERole role : roles) {
        if (getPersistedEndpointRoleWithFactory(factory, pid, role, cur) && !cur.empty()) {
            const std::wstring low = toLowerW(cur);
            for (const auto& g : sinkGuidsLower) {
                if (!g.empty() && low.find(g) != std::wstring::npos) {
                    return true;
                }
            }
        }
    }
    return false;
}

}  // namespace

AppRouter::~AppRouter() {
    shutdown(true);
}

std::string AppRouter::policyDegradedReason() const {
    std::lock_guard<std::mutex> lk(mu_);
    return policyDegradedReason_;
}

std::wstring AppRouter::formatSwdRenderId(const std::wstring& mmDeviceId) {
    if (mmDeviceId.empty()) return {};
    if (mmDeviceId.rfind(L"\\\\?\\SWD#MMDEVAPI#", 0) == 0) return mmDeviceId;
    return L"\\\\?\\SWD#MMDEVAPI#" + mmDeviceId + L"#{e6327cad-dcec-4949-ae8a-991e976a79d2}";
}

std::wstring AppRouter::extractEndpointGuid(const std::wstring& mmDeviceId) {
    const size_t lastOpen = mmDeviceId.rfind(L'{');
    const size_t lastClose = mmDeviceId.rfind(L'}');
    if (lastOpen != std::wstring::npos && lastClose != std::wstring::npos && lastClose > lastOpen) {
        return toLowerW(mmDeviceId.substr(lastOpen, lastClose - lastOpen + 1));
    }
    return toLowerW(mmDeviceId);
}

bool AppRouter::setPersistedEndpointRaw(uint32_t pid, const std::wstring* swdRenderIdOrNull) {
    if (s_policyFaulted.load(std::memory_order_acquire)) return false;
    ComPtr<IAudioPolicyConfigFactoryVtbl> factory;
    if (!acquirePolicyFactory(factory)) return false;
    return setPersistedEndpointWithFactory(factory.Get(), pid, swdRenderIdOrNull);
}

bool AppRouter::getPersistedEndpointRaw(uint32_t pid, std::wstring& outSwdId) {
    outSwdId.clear();
    if (s_policyFaulted.load(std::memory_order_acquire)) return false;
    ComPtr<IAudioPolicyConfigFactoryVtbl> factory;
    if (!acquirePolicyFactory(factory)) return false;
    return getPersistedEndpointWithFactory(factory.Get(), pid, outSwdId);
}

int AppRouter::recoverOrphanedRegistryRoutes(const std::vector<std::wstring>& knownVirtualSinkIds,
                                             std::vector<std::wstring>* outMatchedExes,
                                             const wchar_t* regBasePathOverride) {
    if (knownVirtualSinkIds.empty()) return 0;

    std::vector<std::wstring> sinkGuids;
    for (const auto& id : knownVirtualSinkIds) {
        const std::wstring g = extractEndpointGuid(id);
        if (!g.empty()) sinkGuids.push_back(g);
    }
    if (sinkGuids.empty()) return 0;

    const wchar_t* basePath = (regBasePathOverride && *regBasePathOverride)
                                  ? regBasePathOverride
                                  : kDefaultEndpointRegPath;
    HKEY hRoot = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, basePath, 0, KEY_READ | KEY_WRITE, &hRoot) != ERROR_SUCCESS) {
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

    int cleaned = 0;
    for (const auto& sub : subkeys) {
        HKEY hSub = nullptr;
        if (RegOpenKeyExW(hRoot, sub.c_str(), 0, KEY_READ | KEY_WRITE, &hSub) != ERROR_SUCCESS) {
            continue;
        }
        const int removed = scrubSubkeyValuesMatchingGuids(hSub, sinkGuids);
        if (removed > 0) {
            cleaned += removed;
            if (outMatchedExes) {
                std::wstring defVal;
                if (queryRegDefaultString(hSub, defVal)) {
                    const std::wstring exe = extractExeFromDefaultVal(defVal);
                    if (!exe.empty()) outMatchedExes->push_back(exe);
                }
            }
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
                                         const std::vector<std::wstring>& virtualSinkIds,
                                         const std::wstring& appIdentity,
                                         const wchar_t* regBasePathOverride) {
    if ((exeName.empty() && appIdentity.empty()) || virtualSinkIds.empty()) return 0;

    std::vector<std::wstring> sinkGuids;
    for (const auto& id : virtualSinkIds) {
        const std::wstring g = extractEndpointGuid(id);
        if (!g.empty()) sinkGuids.push_back(g);
    }
    if (sinkGuids.empty()) return 0;

    const std::wstring identityLower = toLowerW(appIdentity);
    const std::wstring targetLower = toLowerW(exeName);
    const std::wstring slashSuffix = targetLower.empty() ? L"" : (L"\\" + targetLower);
    std::wstring stemLower = targetLower;
    if (stemLower.size() > 4 && stemLower.rfind(L".exe") == stemLower.size() - 4) {
        stemLower.resize(stemLower.size() - 4);
    }

    auto matchesAppKey = [&](const std::wstring& defVal) -> bool {
        const std::wstring low = toLowerW(defVal);
        if (low.empty()) return false;
        // 1. Exact captured AUMID or NT native image path (\Device\HarddiskVolumeX\...) match!
        if (!identityLower.empty() && low == identityLower) return true;
        // 2. Exact filename or `\filename.exe` suffix match
        if (!targetLower.empty()) {
            if (low == targetLower) return true;
            if (low.size() >= slashSuffix.size() &&
                low.compare(low.size() - slashSuffix.size(), slashSuffix.size(), slashSuffix) == 0) {
                return true;
            }
            // 3. Conservative UWP AUMID fallback (require stem >= 4 chars so "app.exe" never hits every "!App"!)
            if (low.find(L'!') != std::wstring::npos) {
                if (stemLower.size() >= 4 && low.find(stemLower) != std::wstring::npos) return true;
                if (targetLower == L"microsoft.media.player.exe" &&
                    low.find(L"microsoft.zunemusic") != std::wstring::npos) {
                    return true;
                }
            }
        }
        return false;
    };

    const wchar_t* basePath = (regBasePathOverride && *regBasePathOverride)
                                  ? regBasePathOverride
                                  : kDefaultEndpointRegPath;
    HKEY hRoot = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, basePath, 0, KEY_READ | KEY_WRITE, &hRoot) != ERROR_SUCCESS) {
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

    int cleaned = 0;
    for (const auto& sub : subkeys) {
        HKEY hSub = nullptr;
        if (RegOpenKeyExW(hRoot, sub.c_str(), 0, KEY_READ | KEY_WRITE, &hSub) != ERROR_SUCCESS) {
            continue;
        }
        std::wstring defVal;
        if (queryRegDefaultString(hSub, defVal) && matchesAppKey(defVal)) {
            cleaned += scrubSubkeyValuesMatchingGuids(hSub, sinkGuids);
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

void AppRouter::mergeKnownVirtualSinks(const std::vector<std::wstring>& virtualSinkIds) {
    if (virtualSinkIds.empty()) return;
    std::lock_guard<std::mutex> lk(mu_);
    for (const auto& id : virtualSinkIds) {
        if (!id.empty() && !isKnownVirtualSinkLocked(id)) {
            knownVirtualSinkIds_.push_back(id);
        }
    }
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

std::wstring AppRouter::queryProcessAppIdentity(uint32_t pid) {
    if (pid == 0) return {};
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!h) return {};

    std::wstring result;
    // 1. Prefer exact MSIX/UWP Application User Model ID (matches Windows DefaultEndpoint (Default)!)
    using GetAumidFn = LONG(WINAPI*)(HANDLE, UINT32*, PWSTR);
    static const GetAumidFn pGetAumid = []() -> GetAumidFn {
        HMODULE hK32 = GetModuleHandleW(L"kernel32.dll");
        return hK32 ? reinterpret_cast<GetAumidFn>(GetProcAddress(hK32, "GetApplicationUserModelId")) : nullptr;
    }();
    if (pGetAumid) {
        UINT32 len = 256;
        wchar_t aumid[256] = {};
        if (pGetAumid(h, &len, aumid) == ERROR_SUCCESS && len > 1 && aumid[0] != L'\0') {
            result.assign(aumid);
        }
    }
    // 2. Fallback to NT native image path (\Device\HarddiskVolumeX\...\Spotify.exe), exact match for Win32!
    if (result.empty()) {
        wchar_t nativePath[512] = {};
        DWORD len = 512;
        if (QueryFullProcessImageNameW(h, PROCESS_NAME_NATIVE, nativePath, &len) && len > 0) {
            result.assign(nativePath, len);
        }
    }
    CloseHandle(h);
    return result;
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
    std::string origIdUtf8;
    {
        std::ifstream f{std::filesystem::path(path)};
        if (f) std::getline(f, origIdUtf8);
    }
    while (!origIdUtf8.empty() && (origIdUtf8.back() == '\r' || origIdUtf8.back() == '\n')) {
        origIdUtf8.pop_back();
    }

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
        writeTextFileAtomicWriteThrough(path, AudioDeviceManager::wideToUtf8(origConsoleId) + "\n");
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
    std::wstring resolvedAppId;
    std::vector<std::wstring> sinksCopy;
    {
        std::lock_guard<std::mutex> lk(mu_);
        sinksCopy = knownVirtualSinkIds_;
        for (uint32_t pid : pids) {
            for (const auto& r : routed_) {
                if (r.pid == pid) {
                    if (resolvedExe.empty() && !r.exeName.empty()) resolvedExe = r.exeName;
                    if (resolvedAppId.empty() && !r.appIdentity.empty()) resolvedAppId = r.appIdentity;
                    break;
                }
            }
        }
        if (resolvedAppId.empty() && !resolvedExe.empty()) {
            const std::wstring lowExe = toLowerW(resolvedExe);
            for (const auto& h : routedExeHistory_) {
                if (toLowerW(h.exeName) == lowExe && !h.appIdentity.empty()) {
                    resolvedAppId = h.appIdentity;
                    break;
                }
            }
        }
    }

    // Scrub HKCU registry FIRST so even a sudden termination cannot leave stale keys behind!
    if (!resolvedExe.empty() || !resolvedAppId.empty()) {
        if (scrubRegistryRoutesForExe(resolvedExe, sinksCopy, resolvedAppId) > 0) any = true;
    }

    for (uint32_t pid : pids) {
        if (unrouteProcess(pid)) any = true;
    }

    if (!resolvedExe.empty()) {
        std::vector<std::wstring> sinkGuids;
        for (const auto& s : sinksCopy) {
            const std::wstring g = extractEndpointGuid(s);
            if (!g.empty()) sinkGuids.push_back(g);
        }
        // Also unroute ANY respawned live child PIDs (Spotify/Chrome/Electron respawn audio workers!)
        ComPtr<IAudioPolicyConfigFactoryVtbl> batchFactory;
        const bool haveFactory = !s_policyFaulted.load(std::memory_order_acquire) &&
                                 acquirePolicyFactory(batchFactory);
        if (haveFactory) {
            const auto livePids = findLivePidsByExeName(resolvedExe);
            for (uint32_t lpid : livePids) {
                if (setPersistedEndpointWithFactory(batchFactory.Get(), lpid, nullptr, &sinkGuids)) any = true;
            }
        }
        {
            std::lock_guard<std::mutex> lk(mu_);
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
    }
    return any;
}

bool AppRouter::probePolicyInterface(int32_t* outHr,
                                     bool* outFaulted,
                                     uint32_t* outExceptionCode,
                                     std::string* outReason) {
    if (outHr) *outHr = E_FAIL;
    if (outFaulted) *outFaulted = false;
    if (outExceptionCode) *outExceptionCode = 0;
    if (outReason) outReason->clear();

    ComPtr<IAudioPolicyConfigFactoryVtbl> factory;
    if (!acquirePolicyFactory(factory)) {
        if (outHr) *outHr = REGDB_E_CLASSNOTREG;
        if (outReason) {
            *outReason = "当前系统未暴露单应用音频策略接口，请使用「全局应用」（通话/DAW 直通保护暂不可用）。";
        }
        return false;
    }

    wchar_t probeBuf[512] = {};
    const PolicySehResult probe = sehGetPersistedEndpoint(
        factory.Get(), GetCurrentProcessId(), eRender, eMultimedia, probeBuf, 512);
    if (outHr) *outHr = static_cast<int32_t>(probe.hr);
    if (outFaulted) *outFaulted = probe.faulted;
    if (outExceptionCode) *outExceptionCode = static_cast<uint32_t>(probe.exceptionCode);

    if (probe.faulted) {
        s_policyFaulted.store(true, std::memory_order_release);
        if (outReason) {
            *outReason = "检测到 Windows 音频策略接口变更，已安全降级：请使用「全局应用」（通话/DAW 直通保护暂不可用）。";
        }
        return false;
    }
    if (SUCCEEDED(probe.hr) ||
        probe.hr == HRESULT_FROM_WIN32(ERROR_NOT_FOUND) ||
        probe.hr == E_INVALIDARG) {
        return true;
    }
    if (outReason) {
        *outReason = "单应用音频策略自检返回异常，已安全降级至「全局应用」模式。";
    }
    return false;
}

bool AppRouter::initialize(const std::vector<std::wstring>& knownVirtualSinkIds) {
    mergeKnownVirtualSinks(knownVirtualSinkIds);

    // 0. Recover Windows Default Device if previous session crashed while in Global Mode!
    recoverGlobalModeWalIfPresent();

    // 1. Verify IAudioPolicyConfigFactory COM availability + SEH read-only self-probe FIRST
    //    (must run BEFORE any live-PID COM unroute during WAL recovery!).
    std::string reason;
    const bool ready = probePolicyInterface(nullptr, nullptr, nullptr, &reason);
    factoryReady_.store(ready, std::memory_order_release);
    policyDegraded_.store(!ready, std::memory_order_release);
    {
        std::lock_guard<std::mutex> lk(mu_);
        policyDegradedReason_ = reason;
    }

    // 2. Cold Power-Loss / Unclean-Shutdown WAL Recovery (only when active_routes.json survived!)
    const std::wstring walPath = getWalPath();
    if (std::filesystem::exists(walPath)) {
        struct WalEntry {
            std::wstring exe;
            std::wstring appId;
            std::wstring sink;
        };
        std::vector<WalEntry> walEntries;
        std::vector<std::wstring> allRecoverySinks;
        {
            std::lock_guard<std::mutex> lk(mu_);
            allRecoverySinks = knownVirtualSinkIds_;
        }
        auto addRecoverySink = [&](const std::wstring& s) {
            if (s.empty()) return;
            const std::wstring g = extractEndpointGuid(s);
            for (const auto& existing : allRecoverySinks) {
                if (extractEndpointGuid(existing) == g) return;
            }
            allRecoverySinks.push_back(s);
        };

        {
            std::ifstream ifs{std::filesystem::path(walPath)};
            std::string line;
            while (std::getline(ifs, line)) {
                const std::string exeUtf8 = jsonUnescapeField(line, "exe");
                const std::string appIdUtf8 = jsonUnescapeField(line, "app_id");
                const std::string sinkUtf8 = jsonUnescapeField(line, "sink");
                if (!sinkUtf8.empty()) {
                    const std::wstring sinkW = AudioDeviceManager::utf8ToWide(sinkUtf8);
                    addRecoverySink(sinkW);
                    if (!exeUtf8.empty() || !appIdUtf8.empty()) {
                        walEntries.push_back({
                            AudioDeviceManager::utf8ToWide(exeUtf8),
                            AudioDeviceManager::utf8ToWide(appIdUtf8),
                            sinkW
                        });
                    }
                }
            }
        }

        std::vector<std::wstring> exesToClearLive;
        auto addUniqueExe = [&](const std::wstring& exe) {
            if (exe.empty()) return;
            const std::wstring low = toLowerW(exe);
            for (const auto& e : exesToClearLive) {
                if (toLowerW(e) == low) return;
            }
            exesToClearLive.push_back(exe);
        };

        if (!walEntries.empty()) {
            for (const auto& we : walEntries) {
                scrubRegistryRoutesForExe(we.exe, allRecoverySinks, we.appId);
                addUniqueExe(we.exe);
            }
        } else {
            // Corrupt / 0-byte WAL from power cut: fall back to full virtual-sink registry sweep
            std::vector<std::wstring> matchedExes;
            recoverOrphanedRegistryRoutes(allRecoverySinks, &matchedExes);
            for (const auto& e : matchedExes) addUniqueExe(e);
        }

        // Also clear audiosrv's in-memory policy cache for any live PIDs (e.g. Spotify launched
        // BEFORE SpatialStage after a crash!) ONLY if currently pinned to a virtual sink!
        if (ready && !exesToClearLive.empty() && !allRecoverySinks.empty()) {
            std::vector<std::wstring> sinkGuids;
            for (const auto& s : allRecoverySinks) {
                const std::wstring g = extractEndpointGuid(s);
                if (!g.empty()) sinkGuids.push_back(g);
            }
            ComPtr<IAudioPolicyConfigFactoryVtbl> factory;
            if (!sinkGuids.empty() && acquirePolicyFactory(factory)) {
                for (const auto& exe : exesToClearLive) {
                    for (uint32_t lpid : findLivePidsByExeName(exe)) {
                        if (isPidPersistedToAnyGuid(factory.Get(), lpid, sinkGuids)) {
                            setPersistedEndpointWithFactory(factory.Get(), lpid, nullptr, &sinkGuids);
                        }
                    }
                }
            }
        }

        std::error_code ec;
        std::filesystem::remove(walPath, ec);
    }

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
    initialized_.store(true, std::memory_order_release);
    return ready;
}

int AppRouter::scrubAllTrackedRegistryRoutesOnly() {
    std::vector<ExeRouteRecord> targets;
    std::vector<std::wstring> sinksCopy;
    auto pushUniqueTarget = [&](const std::wstring& exe, const std::wstring& appId, const std::wstring& sink) {
        if (exe.empty() && appId.empty()) return;
        const std::wstring lowExe = toLowerW(exe);
        const std::wstring lowId = toLowerW(appId);
        for (const auto& t : targets) {
            if (toLowerW(t.exeName) == lowExe && toLowerW(t.appIdentity) == lowId) return;
        }
        targets.push_back({exe, appId, sink});
    };

    {
        std::lock_guard<std::mutex> lk(mu_);
        sinksCopy = knownVirtualSinkIds_;
        for (const auto& r : routed_) {
            if (isKnownVirtualSinkLocked(r.targetSinkId)) {
                pushUniqueTarget(r.exeName, r.appIdentity, r.targetSinkId);
            }
        }
        for (const auto& h : routedExeHistory_) {
            pushUniqueTarget(h.exeName, h.appIdentity, h.sinkEndpointId);
            if (!h.sinkEndpointId.empty()) {
                const std::wstring g = extractEndpointGuid(h.sinkEndpointId);
                bool found = false;
                for (const auto& s : sinksCopy) {
                    if (extractEndpointGuid(s) == g) { found = true; break; }
                }
                if (!found) sinksCopy.push_back(h.sinkEndpointId);
            }
        }
    }

    int cleaned = 0;
    for (const auto& t : targets) {
        cleaned += scrubRegistryRoutesForExe(t.exeName, sinksCopy, t.appIdentity);
    }
    return cleaned;
}

void AppRouter::shutdown(bool markWatchdogClean) {
    // Idempotent guard: prevents ~AppRouter() after main()'s RoUninitialize() from touching COM/WAL!
    if (!initialized_.exchange(false, std::memory_order_acq_rel)) {
        return;
    }
    // CRITICAL: ALWAYS pass includePersistent=true on shutdown so NO app or game
    // can EVER stay pinned to a closed virtual sink after SpatialStage exits!
    unrouteAll(true);
    stopWatchdog(markWatchdogClean);

    std::lock_guard<std::mutex> lk(mu_);
    if (shmPtr_) {
        UnmapViewOfFile(shmPtr_);
        shmPtr_ = nullptr;
    }
    if (shmHandle_) {
        CloseHandle(static_cast<HANDLE>(shmHandle_));
        shmHandle_ = nullptr;
    }
    if (markWatchdogClean) {
        std::error_code ec;
        std::filesystem::remove(getWalPath(), ec);
    }
}

void AppRouter::pruneDeadRoutesLocked() {
    routed_.erase(std::remove_if(routed_.begin(), routed_.end(), [](const RoutedProcessInfo& r) {
        if (r.pid == 0) return true;
        const uint64_t liveCt = queryProcessCreationTime(r.pid);
        return (liveCt == 0) || (r.creationTime != 0 && liveCt != r.creationTime);
    }), routed_.end());
}

bool AppRouter::routeProcess(uint32_t pid, const std::wstring& exeName,
                             const std::wstring& sinkEndpointId, bool persistAcrossExit,
                             bool* outWasAlreadyRouted) {
    if (outWasAlreadyRouted) *outWasAlreadyRouted = false;
    if (!factoryReady_.load(std::memory_order_acquire) || s_policyFaulted.load(std::memory_order_acquire) ||
        pid == 0 || pid == GetCurrentProcessId() || sinkEndpointId.empty()) {
        return false;
    }

    const std::wstring swd = formatSwdRenderId(sinkEndpointId);
    const std::wstring targetGuid = extractEndpointGuid(sinkEndpointId);

    // CRITICAL IDEMPOTENCY GUARD (fixes Unity/FMOD 50 Hz infinite OnAudioDeviceChange silence loop!):
    // Re-invoking SetPersistedDefaultAudioEndpoint with the SAME endpoint ID still causes Windows AudioSrv
    // to broadcast AUDCLNT_E_DEVICE_INVALIDATED -> Unity tears down & recreates its WASAPI session ->
    // ProcessSentinel::OnSessionCreated fires -> re-routes -> permanent silence loop.
    // Query BOTH eConsole & eMultimedia first; skip COM write if both already point to `sinkEndpointId`!
    bool alreadyPersistedBoth = false;
    {
        ComPtr<IAudioPolicyConfigFactoryVtbl> factory;
        if (!acquirePolicyFactory(factory)) {
            return false;
        }
        if (!targetGuid.empty()) {
            std::wstring curC, curM;
            const bool hasC = getPersistedEndpointRoleWithFactory(factory.Get(), pid, eConsole, curC) &&
                              !curC.empty() && (toLowerW(curC).find(targetGuid) != std::wstring::npos);
            const bool hasM = getPersistedEndpointRoleWithFactory(factory.Get(), pid, eMultimedia, curM) &&
                              !curM.empty() && (toLowerW(curM).find(targetGuid) != std::wstring::npos);
            alreadyPersistedBoth = (hasC && hasM);
        }
        if (!alreadyPersistedBoth) {
            if (!setPersistedEndpointWithFactory(factory.Get(), pid, &swd)) {
                if (s_policyFaulted.load(std::memory_order_acquire)) {
                    factoryReady_.store(false, std::memory_order_release);
                    policyDegraded_.store(true, std::memory_order_release);
                    std::lock_guard<std::mutex> lk(mu_);
                    policyDegradedReason_ = "单应用路由调用触发安全熔断，已降级：请使用「全局应用」（通话/DAW 直通保护暂不可用）。";
                }
                return false;
            }
        }
    }
    if (outWasAlreadyRouted) *outWasAlreadyRouted = alreadyPersistedBoth;

    const uint64_t ct = queryProcessCreationTime(pid);
    const std::wstring appId = queryProcessAppIdentity(pid);

    std::lock_guard<std::mutex> lk(mu_);
    pruneDeadRoutesLocked();

    bool updated = false;
    bool stateUnchanged = false;
    for (auto& r : routed_) {
        if (r.pid == pid) {
            stateUnchanged = (r.targetSinkId == sinkEndpointId) &&
                             (r.persistedGameProfile == persistAcrossExit) &&
                             (r.creationTime == ct) &&
                             (r.exeName == exeName) &&
                             (appId.empty() || r.appIdentity == appId);
            r.exeName = exeName;
            if (!appId.empty()) r.appIdentity = appId;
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
        info.appIdentity = appId;
        info.targetSinkId = sinkEndpointId;
        info.persistedGameProfile = persistAcrossExit;
        routed_.push_back(std::move(info));
    }
    bool histAddedOrChanged = false;
    if (!exeName.empty() && isKnownVirtualSinkLocked(sinkEndpointId)) {
        const std::wstring lowExe = toLowerW(exeName);
        bool histFound = false;
        for (auto& h : routedExeHistory_) {
            if (toLowerW(h.exeName) == lowExe) {
                if (h.sinkEndpointId != sinkEndpointId || (!appId.empty() && h.appIdentity != appId)) {
                    histAddedOrChanged = true;
                }
                h.sinkEndpointId = sinkEndpointId;
                if (!appId.empty()) h.appIdentity = appId;
                histFound = true;
                break;
            }
        }
        if (!histFound) {
            routedExeHistory_.push_back({exeName, appId, sinkEndpointId});
            histAddedOrChanged = true;
        }
    }
    if (!alreadyPersistedBoth || !stateUnchanged || histAddedOrChanged) {
        syncWatchdogShmLocked();
        writeWalLocked();
    }
    return true;
}

bool AppRouter::unrouteProcess(uint32_t pid) {
    if (pid == 0) return false;

    std::wstring matchedExe;
    std::wstring matchedAppId;
    uint64_t expectedCt = 0;
    std::vector<std::wstring> sinksCopy;
    {
        std::lock_guard<std::mutex> lk(mu_);
        for (const auto& r : routed_) {
            if (r.pid == pid) {
                matchedExe = r.exeName;
                matchedAppId = r.appIdentity;
                expectedCt = r.creationTime;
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

    std::vector<std::wstring> sinkGuids;
    for (const auto& s : sinksCopy) {
        const std::wstring g = extractEndpointGuid(s);
        if (!g.empty()) sinkGuids.push_back(g);
    }

    bool ok = false;
    const uint64_t liveCt = queryProcessCreationTime(pid);
    const bool pidStillMatches = (liveCt != 0) && (expectedCt == 0 || liveCt == expectedCt);
    const bool comAvailable = factoryReady_.load(std::memory_order_acquire) &&
                              !s_policyFaulted.load(std::memory_order_acquire);
    if (pidStillMatches && comAvailable) {
        ComPtr<IAudioPolicyConfigFactoryVtbl> factory;
        if (acquirePolicyFactory(factory)) {
            ok = setPersistedEndpointWithFactory(factory.Get(), pid, nullptr, &sinkGuids);
        }
        if (s_policyFaulted.load(std::memory_order_acquire)) {
            factoryReady_.store(false, std::memory_order_release);
            policyDegraded_.store(true, std::memory_order_release);
        }
    }

    if (!ok && (!matchedExe.empty() || !matchedAppId.empty())) {
        scrubRegistryRoutesForExe(matchedExe, sinksCopy, matchedAppId);
        if (!matchedExe.empty() && factoryReady_.load(std::memory_order_acquire) &&
            !s_policyFaulted.load(std::memory_order_acquire)) {
            ComPtr<IAudioPolicyConfigFactoryVtbl> factory;
            if (acquirePolicyFactory(factory)) {
                for (uint32_t lpid : findLivePidsByExeName(matchedExe)) {
                    setPersistedEndpointWithFactory(factory.Get(), lpid, nullptr, &sinkGuids);
                }
            }
        }
    }
    return ok;
}

void AppRouter::unrouteAll(bool includePersistent) {
    struct PidRestore {
        uint32_t pid = 0;
        uint64_t creationTime = 0;
    };
    std::vector<PidRestore> toRestore;
    std::vector<ExeRouteRecord> exesToScrub;
    std::vector<std::wstring> sinksCopy;
    auto pushUniqueExe = [&](const std::wstring& exe, const std::wstring& appId, const std::wstring& sink) {
        if (exe.empty() && appId.empty()) return;
        const std::wstring lowExe = toLowerW(exe);
        for (auto& existing : exesToScrub) {
            if (toLowerW(existing.exeName) == lowExe) {
                if (existing.appIdentity.empty() && !appId.empty()) existing.appIdentity = appId;
                return;
            }
        }
        exesToScrub.push_back({exe, appId, sink});
    };

    {
        std::lock_guard<std::mutex> lk(mu_);
        sinksCopy = knownVirtualSinkIds_;
        for (const auto& r : routed_) {
            if (includePersistent || !r.persistedGameProfile) {
                toRestore.push_back({r.pid, r.creationTime});
                if (isKnownVirtualSinkLocked(r.targetSinkId)) {
                    pushUniqueExe(r.exeName, r.appIdentity, r.targetSinkId);
                }
            }
        }
        if (includePersistent) {
            for (const auto& h : routedExeHistory_) {
                pushUniqueExe(h.exeName, h.appIdentity, h.sinkEndpointId);
                if (!h.sinkEndpointId.empty()) {
                    const std::wstring g = extractEndpointGuid(h.sinkEndpointId);
                    bool found = false;
                    for (const auto& s : sinksCopy) {
                        if (extractEndpointGuid(s) == g) { found = true; break; }
                    }
                    if (!found) sinksCopy.push_back(h.sinkEndpointId);
                }
            }
        }
    }

    // Step 1 (< 1 ms, ZERO COM): Scrub HKCU registry FIRST so even an abrupt OS kill mid-COM
    // leaves zero stale DefaultEndpoint entries across reboot!
    for (const auto& rec : exesToScrub) {
        scrubRegistryRoutesForExe(rec.exeName, sinksCopy, rec.appIdentity);
    }

    // Step 2 (COM): Clear audiosrv in-memory persisted endpoints on verified live PIDs + siblings!
    if (!toRestore.empty() || !exesToScrub.empty()) {
        std::vector<std::wstring> sinkGuids;
        for (const auto& s : sinksCopy) {
            const std::wstring g = extractEndpointGuid(s);
            if (!g.empty()) sinkGuids.push_back(g);
        }

        ComPtr<IAudioPolicyConfigFactoryVtbl> batchFactory;
        const bool haveFactory = !s_policyFaulted.load(std::memory_order_acquire) &&
                                 acquirePolicyFactory(batchFactory);
        if (haveFactory) {
            for (const auto& item : toRestore) {
                if (item.pid == 0) continue;
                const uint64_t liveCt = queryProcessCreationTime(item.pid);
                if (liveCt == 0 || (item.creationTime != 0 && liveCt != item.creationTime)) continue;
                setPersistedEndpointWithFactory(batchFactory.Get(), item.pid, nullptr, &sinkGuids);
            }
            for (const auto& rec : exesToScrub) {
                if (rec.exeName.empty()) continue;
                for (uint32_t lpid : findLivePidsByExeName(rec.exeName)) {
                    setPersistedEndpointWithFactory(batchFactory.Get(), lpid, nullptr, &sinkGuids);
                }
            }
        }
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

AppRouter::PolicyScope::PolicyScope(const AppRouter& router) : router_(router) {
    if (!router_.factoryReady_.load(std::memory_order_acquire) ||
        s_policyFaulted.load(std::memory_order_acquire)) {
        return;
    }
    ComPtr<IAudioPolicyConfigFactoryVtbl> f;
    if (acquirePolicyFactory(f)) {
        factory_ = f.Detach();
    }
}

AppRouter::PolicyScope::~PolicyScope() {
    if (factory_) {
        static_cast<IAudioPolicyConfigFactoryVtbl*>(factory_)->Release();
        factory_ = nullptr;
    }
}

bool AppRouter::PolicyScope::isProcessRoutedTo(uint32_t pid, const std::wstring& sinkEndpointId) const {
    if (!factory_ || !router_.factoryReady_.load(std::memory_order_acquire) ||
        s_policyFaulted.load(std::memory_order_acquire)) {
        return false;
    }
    const std::wstring targetGuid = extractEndpointGuid(sinkEndpointId);
    if (targetGuid.empty()) return false;
    auto* f = static_cast<IAudioPolicyConfigFactoryVtbl*>(factory_);
    std::wstring current;
    if (getPersistedEndpointRoleWithFactory(f, pid, eMultimedia, current) && !current.empty() &&
        toLowerW(current).find(targetGuid) != std::wstring::npos) {
        return true;
    }
    if (getPersistedEndpointRoleWithFactory(f, pid, eConsole, current) && !current.empty() &&
        toLowerW(current).find(targetGuid) != std::wstring::npos) {
        return true;
    }
    return false;
}

bool AppRouter::isProcessRoutedTo(uint32_t pid, const std::wstring& sinkEndpointId) const {
    PolicyScope scope(*this);
    return scope.isProcessRoutedTo(pid, sinkEndpointId);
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
        wcsncpy_s(dst.exeName, 128, r.exeName.c_str(), _TRUNCATE);
        wcsncpy_s(dst.appIdentity, 260, r.appIdentity.c_str(), _TRUNCATE);
        const std::wstring guid = isKnownVirtualSinkLocked(r.targetSinkId)
                                      ? extractEndpointGuid(r.targetSinkId)
                                      : L"";
        wcsncpy_s(dst.sinkGuid, 48, guid.c_str(), _TRUNCATE);
    }
    // Also record every exe from routedExeHistory_ not already represented with a sinkGuid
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
        wcsncpy_s(dst.exeName, 128, h.exeName.c_str(), _TRUNCATE);
        wcsncpy_s(dst.appIdentity, 260, h.appIdentity.c_str(), _TRUNCATE);
        const std::wstring guid = extractEndpointGuid(h.sinkEndpointId);
        wcsncpy_s(dst.sinkGuid, 48, guid.c_str(), _TRUNCATE);
    }
    for (uint32_t i = count; i < kMaxWatchdogRoutes; ++i) {
        layout->routes[i].active = 0;
    }
    layout->routeCount = count;
    InterlockedIncrement(&layout->seqLock); // Even = consistent
}

void AppRouter::writeWalLocked() {
    const std::wstring walPath = getWalPath();
    if (routed_.empty() && routedExeHistory_.empty()) {
        std::error_code ec;
        std::filesystem::remove(walPath, ec);
        return;
    }

    std::ostringstream oss;
    oss << "{\n  \"parent_pid\": " << GetCurrentProcessId() << ",\n  \"routes\": [\n";
    for (size_t i = 0; i < routed_.size(); ++i) {
        const auto& r = routed_[i];
        oss << "    {\"pid\": " << r.pid
            << ", \"exe\": \"" << jsonEscapeUtf8(AudioDeviceManager::wideToUtf8(r.exeName)) << "\""
            << ", \"app_id\": \"" << jsonEscapeUtf8(AudioDeviceManager::wideToUtf8(r.appIdentity)) << "\""
            << ", \"sink\": \"" << jsonEscapeUtf8(AudioDeviceManager::wideToUtf8(r.targetSinkId)) << "\"}"
            << (i + 1 < routed_.size() ? "," : "") << "\n";
    }
    oss << "  ],\n  \"exe_history\": [\n";
    for (size_t i = 0; i < routedExeHistory_.size(); ++i) {
        const auto& h = routedExeHistory_[i];
        oss << "    {\"exe\": \"" << jsonEscapeUtf8(AudioDeviceManager::wideToUtf8(h.exeName)) << "\""
            << ", \"app_id\": \"" << jsonEscapeUtf8(AudioDeviceManager::wideToUtf8(h.appIdentity)) << "\""
            << ", \"sink\": \"" << jsonEscapeUtf8(AudioDeviceManager::wideToUtf8(h.sinkEndpointId)) << "\"}"
            << (i + 1 < routedExeHistory_.size() ? "," : "") << "\n";
    }
    oss << "  ]\n}\n";
    writeTextFileAtomicWriteThrough(walPath, oss.str());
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

    // GUI subsystem binary: pass 0 (never mutually-exclusive CREATE_NO_WINDOW | DETACHED_PROCESS!)
    if (CreateProcessW(wdPath.c_str(), cmdBuf.data(), nullptr, nullptr, FALSE,
                       0, nullptr, nullptr, &si, &pi)) {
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
        if (cleanExit) {
            TerminateProcess(static_cast<HANDLE>(watchdogProcess_), 0);
        }
        CloseHandle(static_cast<HANDLE>(watchdogProcess_));
        watchdogProcess_ = nullptr;
    }
}

}  // namespace spatial
