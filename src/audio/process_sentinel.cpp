#include "audio/process_sentinel.h"

#include <windows.h>
#include <audiopolicy.h>
#include <mmdeviceapi.h>
#include <tlhelp32.h>
#include <wrl/client.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <memory>
#include <unordered_map>
#include <unordered_set>

using Microsoft::WRL::ComPtr;

namespace spatial {

namespace {

// Locale-independent ASCII-only lowercase (leaves CJK/Unicode intact and immune to global locale shifts).
std::wstring toLowerW(std::wstring s) {
    for (auto& c : s) {
        if (c >= L'A' && c <= L'Z') {
            c = static_cast<wchar_t>(c - L'A' + L'a');
        }
    }
    return s;
}

bool endsWithExeAscii(const std::wstring& s) {
    if (s.size() < 4) return false;
    const size_t n = s.size();
    const auto lc = [](wchar_t c) -> wchar_t {
        return (c >= L'A' && c <= L'Z') ? static_cast<wchar_t>(c - L'A' + L'a') : c;
    };
    return s[n - 4] == L'.' && lc(s[n - 3]) == L'e' && lc(s[n - 2]) == L'x' && lc(s[n - 1]) == L'e';
}

struct CachedGameStore {
    std::mutex mu;
    std::chrono::steady_clock::time_point lastScan{};
    bool valid = false;
    std::shared_ptr<const std::unordered_set<std::wstring>> gameSet;
};

CachedGameStore& gameStoreCache() {
    static CachedGameStore cache;
    return cache;
}

std::unordered_map<uint32_t, std::wstring> snapshotPidToExeMap() {
    std::unordered_map<uint32_t, std::wstring> m;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return m;
    PROCESSENTRY32W pe{};
    pe.dwSize = sizeof(pe);
    if (Process32FirstW(snap, &pe)) {
        do {
            m[pe.th32ProcessID] = pe.szExeFile;
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);
    return m;
}

std::wstring basenameOf(const std::wstring& path) {
    const size_t slash = path.find_last_of(L"\\/");
    if (slash == std::wstring::npos) return path;
    return path.substr(slash + 1);
}

}  // namespace

std::wstring ProcessSentinel::extractSessionPathFromSessionId(const std::wstring& sessionId) {
    const size_t pipe = sessionId.find(L'|');
    if (pipe == std::wstring::npos) return {};
    std::wstring rest = sessionId.substr(pipe + 1);
    const size_t pct = rest.find(L"%b");
    if (pct != std::wstring::npos) rest.resize(pct);
    // Only split on '!' when it is a trailing UWP AUMID (no path separator after '!'),
    // NOT when a folder name contains '!' (e.g. "Overcooked! 2", "Yu-Gi-Oh! Master Duel", "osu!").
    const size_t excl = rest.find(L'!');
    if (excl != std::wstring::npos) {
        const size_t slashAfter = rest.find_first_of(L"\\/", excl + 1);
        if (slashAfter == std::wstring::npos && !endsWithExeAscii(rest)) {
            rest.resize(excl);
        }
    }
    return rest;
}

std::wstring ProcessSentinel::extractExeFromSessionId(const std::wstring& sessionId) {
    const std::wstring path = extractSessionPathFromSessionId(sessionId);
    if (path.empty()) return {};
    std::wstring base = basenameOf(path);
    if (endsWithExeAscii(base)) {
        return base;
    }
    return {};
}

bool ProcessSentinel::isVoiceExcludedExe(const std::wstring& exeName) {
    static constexpr const wchar_t* kVoiceExcluded[] = {
        L"discord.exe", L"discordptb.exe", L"discordcanary.exe",
        L"wechat.exe", L"weixin.exe", L"wechatappex.exe",
        L"qq.exe", L"tim.exe", L"kook.exe", L"kaiheila.exe",
        L"teams.exe", L"ms-teams.exe", L"zoom.exe", L"wemeetapp.exe",
        L"telegram.exe", L"ts3client_win64.exe", L"teamspeak.exe",
        L"skype.exe", L"obs64.exe", L"nvidia broadcast.exe",
        L"reaper.exe", L"cantabile.exe", L"ableton live.exe",
        L"spatialstage.exe", L"spatial_watchdog.exe"
    };
    const std::wstring low = toLowerW(exeName);
    for (const wchar_t* v : kVoiceExcluded) {
        if (low == v) return true;
    }
    return false;
}

bool ProcessSentinel::isMusicPlayerExe(const std::wstring& exeName) {
    static constexpr const wchar_t* kMusic[] = {
        L"spotify.exe", L"applemusic.exe", L"itunes.exe",
        L"tidal.exe", L"qobuz.exe", L"foobar2000.exe", L"musicbee.exe",
        L"aimp.exe", L"cloudmusic.exe", L"qqmusic.exe", L"kugou.exe",
        L"kuwomusic.exe", L"kwmusic.exe", L"sodamusic.exe", L"qishuimusic.exe",
        L"lx-music-desktop.exe", L"yesplaymusic.exe", L"roon.exe",
        L"hqplayerdesktop.exe", L"audirvana.exe", L"music.ui.exe",
        L"microsoft.media.player.exe"
    };
    const std::wstring low = toLowerW(exeName);
    for (const wchar_t* m : kMusic) {
        if (low == m) return true;
    }
    return false;
}

bool ProcessSentinel::isVideoPlayerExe(const std::wstring& exeName) {
    static constexpr const wchar_t* kVideo[] = {
        L"potplayermini64.exe", L"potplayermini.exe", L"potplayer64.exe", L"potplayer.exe",
        L"vlc.exe", L"mpv.exe", L"mpvnet.exe",
        L"mpc-hc64.exe", L"mpc-hc.exe", L"mpc-be64.exe", L"mpc-be.exe",
        L"kodi.exe", L"plex.exe", L"plexhtpc.exe", L"jellyfinmediaplayer.exe",
        L"bilibili.exe", L"qqlive.exe", L"qyclient.exe", L"qyplayer.exe", L"iqiyiplayer.exe",
        L"youkumediacenter.exe", L"netflix.exe", L"appletv.exe", L"video.ui.exe",
        L"powerdvd.exe", L"kmplayer.exe", L"kmplayer64.exe", L"iina.exe", L"dandanplay.exe"
    };
    const std::wstring low = toLowerW(exeName);
    for (const wchar_t* v : kVideo) {
        if (low == v) return true;
    }
    return false;
}

bool ProcessSentinel::isBrowserExe(const std::wstring& exeName) {
    static constexpr const wchar_t* kBrowsers[] = {
        L"chrome.exe", L"msedge.exe", L"firefox.exe", L"brave.exe",
        L"opera.exe", L"vivaldi.exe", L"arc.exe", L"zen.exe",
        L"msedgewebview2.exe"
    };
    const std::wstring low = toLowerW(exeName);
    for (const wchar_t* b : kBrowsers) {
        if (low == b) return true;
    }
    return false;
}

bool ProcessSentinel::isDefaultMediaExe(const std::wstring& exeName) {
    return isMusicPlayerExe(exeName) || isVideoPlayerExe(exeName);
}

bool ProcessSentinel::isNonGameHelperExe(const std::wstring& exeName) {
    static constexpr const wchar_t* kNonGameHelpers[] = {
        L"steam.exe", L"steamwebhelper.exe", L"steamservice.exe",
        L"epicgameslauncher.exe", L"epicwebhelper.exe",
        L"wallpaper32.exe", L"wallpaper64.exe", L"webwallpaper32.exe",
        L"riotclientservices.exe", L"riotclientux.exe", L"riotclientuxrender.exe",
        L"eadesktop.exe", L"eabackgroundservice.exe", L"origin.exe",
        L"upc.exe", L"ubisoftconnect.exe", L"ubisoftgamelauncher.exe",
        L"galaxyclient.exe", L"galaxyclient helper.exe",
        L"battle.net.exe", L"agent.exe",
        L"wegame.exe", L"tgp_daemon.exe", L"rail.exe", L"zfgamebrowser.exe",
        L"hoyoplay.exe", L"hyp.exe", L"launcher.exe",
        L"redprelauncher.exe", L"larianlauncher.exe", L"rockstarlauncher.exe",
        L"socialclubhelper.exe", L"bethesdanetlauncher.exe",
        L"losslessscaling.exe", L"overwolf.exe", L"overwolfbrowser.exe",
        L"vrserver.exe", L"vrmonitor.exe", L"vrwebhelper.exe",
        L"gamebar.exe", L"gamebarftserver.exe",
        L"nvcontainer.exe", L"nvidia overlay.exe", L"nvidia share.exe",
        L"rtss.exe", L"msiafterburner.exe", L"medal.exe", L"medalencoder.exe",
        L"crashreportclient.exe", L"unitycrashhandler64.exe", L"unitycrashhandler32.exe",
        L"cefprocess.exe", L"qtwebengineprocess.exe",
        L"easyanticheat.exe", L"easyanticheat_eos.exe", L"beservice.exe"
    };
    const std::wstring low = toLowerW(exeName);
    for (const wchar_t* h : kNonGameHelpers) {
        if (low == h) return true;
    }
    return false;
}

bool ProcessSentinel::isGameSessionPathHint(const std::wstring& sessionId, const std::wstring& exeName) {
    const std::wstring lowExe = toLowerW(exeName);
    if (lowExe.empty() || isVoiceExcludedExe(lowExe) || isMusicPlayerExe(lowExe) ||
        isVideoPlayerExe(lowExe) || isBrowserExe(lowExe) || isNonGameHelperExe(lowExe)) {
        return false;
    }
    if (lowExe.find(L"-win64-shipping.exe") != std::wstring::npos ||
        lowExe.find(L"-win32-shipping.exe") != std::wstring::npos) {
        return true;
    }
    const std::wstring lowSid = toLowerW(sessionId);
    static constexpr const wchar_t* kGameDirs[] = {
        L"\\steamapps\\common\\", L"\\epic games\\", L"\\riot games\\",
        L"\\xboxgames\\", L"\\gog galaxy\\games\\", L"\\ubisoft game launcher\\games\\",
        L"\\ea games\\", L"\\origin games\\", L"\\rockstar games\\",
        L"\\hoyogame\\", L"\\hoyoplay\\", L"\\mihoyo\\", L"\\kuro games\\",
        L"\\wegameapps\\", L"\\tencent games\\", L"\\netease\\",
        L"\\blizzard\\", L"\\battle.net\\"
    };
    for (const wchar_t* d : kGameDirs) {
        if (lowSid.find(d) != std::wstring::npos) return true;
    }
    return false;
}

AppCategory ProcessSentinel::classifyApp(const std::wstring& exeName, bool inUserGames,
                                         bool inGameStore, bool hasGamePathHint) {
    if (isVoiceExcludedExe(exeName)) return AppCategory::Voice;
    if (inUserGames) return AppCategory::Game;
    if (isVideoPlayerExe(exeName)) return AppCategory::Movie;
    if (isMusicPlayerExe(exeName)) return AppCategory::Music;
    if (isBrowserExe(exeName)) return AppCategory::Unknown;
    if (isNonGameHelperExe(exeName)) return AppCategory::Unknown;
    if (inGameStore || hasGamePathHint) return AppCategory::Game;
    return AppCategory::Unknown;
}

std::vector<KnownGameEntry> ProcessSentinel::discoverInstalledGames() {
    std::vector<KnownGameEntry> games;
    auto setPtr = std::make_shared<std::unordered_set<std::wstring>>();
    HKEY hRoot = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, L"System\\GameConfigStore\\Children", 0, KEY_READ, &hRoot) == ERROR_SUCCESS) {
        wchar_t subName[256];
        for (DWORD idx = 0; ; ++idx) {
            DWORD subLen = 256;
            if (RegEnumKeyExW(hRoot, idx, subName, &subLen, nullptr, nullptr, nullptr, nullptr) != ERROR_SUCCESS) {
                break;
            }
            HKEY hSub = nullptr;
            if (RegOpenKeyExW(hRoot, subName, 0, KEY_READ, &hSub) != ERROR_SUCCESS) continue;

            wchar_t pathBuf[1024] = {};
            DWORD pathBytes = sizeof(pathBuf);
            DWORD type = 0;
            if (RegQueryValueExW(hSub, L"MatchedExeFullPath", nullptr, &type,
                                 reinterpret_cast<BYTE*>(pathBuf), &pathBytes) == ERROR_SUCCESS &&
                type == REG_SZ) {
                std::wstring fullPath(pathBuf);
                std::wstring exe = basenameOf(fullPath);
                std::wstring low = toLowerW(exe);
                // Filter out browsers/media players/launchers accidentally registered in GameConfigStore via Win+G!
                if (!exe.empty() && !isVoiceExcludedExe(exe) && !isBrowserExe(exe) &&
                    !isMusicPlayerExe(exe) && !isVideoPlayerExe(exe) && !isNonGameHelperExe(exe) &&
                    setPtr->insert(low).second) {
                    KnownGameEntry e;
                    e.exeName = std::move(exe);
                    e.fullPath = std::move(fullPath);
                    games.push_back(std::move(e));
                }
            }
            RegCloseKey(hSub);
        }
        RegCloseKey(hRoot);
        std::sort(games.begin(), games.end(), [](const KnownGameEntry& a, const KnownGameEntry& b) {
            return toLowerW(a.exeName) < toLowerW(b.exeName);
        });
    }

    // Publish TTL cache even when empty/missing so clean PCs don't rescan registry every 2.5 s!
    {
        auto& c = gameStoreCache();
        std::lock_guard<std::mutex> lk(c.mu);
        c.gameSet = std::move(setPtr);
        c.lastScan = std::chrono::steady_clock::now();
        c.valid = true;
    }
    return games;
}

std::vector<AudioSessionEntry> ProcessSentinel::enumerateSessions(
    const std::wstring& virtualSinkId,
    const std::vector<std::wstring>& userGameProfiles) const {
    std::vector<AudioSessionEntry> out;
    const DWORD selfPid = GetCurrentProcessId();
    // Lazy OS process snapshot: only invoked if a session fails GetSessionIdentifier()!
    bool pidMapLoaded = false;
    std::unordered_map<uint32_t, std::wstring> pidMap;

    // 60s TTL cache using immutable shared_ptr<unordered_set> -> 0 copies & 0 hash rebuilds per 2.5s poll!
    std::shared_ptr<const std::unordered_set<std::wstring>> gameSetPtr;
    {
        auto& c = gameStoreCache();
        std::lock_guard<std::mutex> lk(c.mu);
        const auto now = std::chrono::steady_clock::now();
        if (c.valid && c.gameSet && (now - c.lastScan) < std::chrono::seconds(60)) {
            gameSetPtr = c.gameSet;
        }
    }
    if (!gameSetPtr) {
        (void)discoverInstalledGames();
        auto& c = gameStoreCache();
        std::lock_guard<std::mutex> lk(c.mu);
        gameSetPtr = c.gameSet;
    }
    std::unordered_set<std::wstring> userGameSet;
    if (!userGameProfiles.empty()) {
        userGameSet.reserve(userGameProfiles.size());
        for (const auto& g : userGameProfiles) userGameSet.insert(toLowerW(g));
    }

    ComPtr<IMMDeviceEnumerator> enumerator;
    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&enumerator)))) {
        return out;
    }
    ComPtr<IMMDeviceCollection> col;
    if (FAILED(enumerator->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, &col))) {
        return out;
    }

    // Deduplicate by lowercase exeName (collapses multi-PID apps like Spotify / Chrome / Steam!)
    // Prefer ACTIVE session PID & active endpoint over stale INACTIVE ghost sessions!
    std::unordered_map<std::wstring, size_t> seenExeIndex;
    UINT devCount = 0;
    col->GetCount(&devCount);
    for (UINT d = 0; d < devCount; ++d) {
        ComPtr<IMMDevice> dev;
        if (FAILED(col->Item(d, &dev))) continue;

        LPWSTR devIdRaw = nullptr;
        std::wstring devId;
        if (SUCCEEDED(dev->GetId(&devIdRaw)) && devIdRaw) {
            devId = devIdRaw;
            CoTaskMemFree(devIdRaw);
        }

        ComPtr<IAudioSessionManager2> mgr;
        if (FAILED(dev->Activate(__uuidof(IAudioSessionManager2), CLSCTX_ALL, nullptr, &mgr))) continue;

        ComPtr<IAudioSessionEnumerator> sEnum;
        if (FAILED(mgr->GetSessionEnumerator(&sEnum))) continue;

        int sCount = 0;
        sEnum->GetCount(&sCount);
        for (int s = 0; s < sCount; ++s) {
            ComPtr<IAudioSessionControl> ctrl;
            if (FAILED(sEnum->GetSession(s, &ctrl))) continue;
            ComPtr<IAudioSessionControl2> ctrl2;
            if (FAILED(ctrl.As(&ctrl2))) continue;

            if (ctrl2->IsSystemSoundsSession() == S_OK) continue;
            DWORD pid = 0;
            if (FAILED(ctrl2->GetProcessId(&pid)) || pid == 0 || pid == selfPid) continue;

            AudioSessionState st = AudioSessionStateExpired;
            ctrl->GetState(&st);
            if (st == AudioSessionStateExpired) continue;

            std::wstring exeName;
            std::wstring rawSessionId;
            LPWSTR sid = nullptr;
            if (SUCCEEDED(ctrl2->GetSessionIdentifier(&sid)) && sid) {
                rawSessionId = sid;
                exeName = extractExeFromSessionId(rawSessionId);
                CoTaskMemFree(sid);
            }
            if (exeName.empty()) {
                if (!pidMapLoaded) {
                    pidMap = snapshotPidToExeMap();
                    pidMapLoaded = true;
                }
                auto it = pidMap.find(pid);
                if (it != pidMap.end()) exeName = it->second;
            }
            if (exeName.empty()) continue;

            // Skip generic helper background processes that aren't real media apps when inactive
            const std::wstring lowExe = toLowerW(exeName);
            const bool isActive = (st == AudioSessionStateActive);
            if (!isActive && (lowExe == L"msrdc.exe" || lowExe == L"steamwebhelper.exe")) {
                continue;
            }

            std::wstring dispName;
            LPWSTR dRaw = nullptr;
            if (SUCCEEDED(ctrl->GetDisplayName(&dRaw)) && dRaw) {
                dispName = dRaw;
                CoTaskMemFree(dRaw);
            }
            if (dispName.empty() || dispName[0] == L'@') dispName = exeName;

            // IMPORTANT FIX: NEVER infer isRoutedToVirtual from INACTIVE ghost sessions on virtualSinkId!
            // Record whether an ACTIVE stream is currently hitting virtualSinkId (for live diagnostic badge);
            // `isRoutedToVirtual` is authoritatively populated by AppRouter::isProcessRoutedTo()!
            const bool activeOnVirtual = isActive && (!virtualSinkId.empty() && devId == virtualSinkId);
            const std::wstring parsedPath = extractSessionPathFromSessionId(rawSessionId);
            const bool pathGameHint = isGameSessionPathHint(rawSessionId, exeName);

            auto existing = seenExeIndex.find(lowExe);
            if (existing != seenExeIndex.end()) {
                auto& e = out[existing->second];
                // Track ALL PIDs and ALL endpoints belonging to this exeName (multi-endpoint voice safety!)
                if (std::find(e.allPids.begin(), e.allPids.end(), pid) == e.allPids.end()) {
                    e.allPids.push_back(pid);
                }
                if (!devId.empty() &&
                    std::find(e.allEndpointIds.begin(), e.allEndpointIds.end(), devId) == e.allEndpointIds.end()) {
                    e.allEndpointIds.push_back(devId);
                }
                if (e.sessionPath.empty() && !parsedPath.empty()) {
                    e.sessionPath = parsedPath;
                }
                if (isActive && !e.isActive) {
                    e.isActive = true;
                    e.pid = pid;
                    e.endpointId = devId;
                }
                if (activeOnVirtual) {
                    e.activeStreamOnVirtual = true;
                    e.pid = pid;
                    e.endpointId = devId;
                }
                if (pathGameHint && e.category == AppCategory::Unknown) {
                    e.isKnownGame = true;
                    e.category = AppCategory::Game;
                }
                continue;
            }

            const bool inUserGames = !userGameSet.empty() && (userGameSet.count(lowExe) > 0);
            const bool inGameStore = gameSetPtr && (gameSetPtr->count(lowExe) > 0);
            const AppCategory cat = classifyApp(exeName, inUserGames, inGameStore, pathGameHint);

            AudioSessionEntry entry;
            entry.pid = pid;
            entry.allPids.push_back(pid);
            entry.exeName = exeName;
            entry.displayName = dispName;
            entry.endpointId = devId;
            if (!devId.empty()) entry.allEndpointIds.push_back(devId);
            entry.sessionPath = parsedPath;
            entry.isActive = isActive;
            entry.activeStreamOnVirtual = activeOnVirtual;
            entry.isVoiceExcluded = (cat == AppCategory::Voice);
            entry.isBrowser = isBrowserExe(exeName);
            entry.isKnownGame = (cat == AppCategory::Game);
            entry.category = cat;
            entry.isRoutedToVirtual = false; // Authoritatively filled by AppRouter::isProcessRoutedTo()!
            seenExeIndex[lowExe] = out.size();
            out.push_back(std::move(entry));
        }
    }

    std::sort(out.begin(), out.end(), [](const AudioSessionEntry& a, const AudioSessionEntry& b) {
        if (a.isActive != b.isActive) return a.isActive > b.isActive;
        if (a.isVoiceExcluded != b.isVoiceExcluded) return a.isVoiceExcluded < b.isVoiceExcluded;
        return toLowerW(a.exeName) < toLowerW(b.exeName);
    });
    return out;
}

std::wstring ProcessSentinel::resolveExeNameForPid(uint32_t pid) {
    if (pid == 0) return {};
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return {};
    std::wstring result;
    PROCESSENTRY32W pe{};
    pe.dwSize = sizeof(pe);
    if (Process32FirstW(snap, &pe)) {
        do {
            if (pe.th32ProcessID == pid) {
                result = pe.szExeFile;
                break;
            }
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);
    return result;
}

class SessionNotifyClient final : public IAudioSessionNotification {
public:
    explicit SessionNotifyClient(ProcessSentinel::NewSessionCallback cb) : cb_(std::move(cb)) {}

    ULONG STDMETHODCALLTYPE AddRef() override { return ref_.fetch_add(1) + 1; }
    ULONG STDMETHODCALLTYPE Release() override {
        ULONG r = ref_.fetch_sub(1) - 1;
        if (r == 0) delete this;
        return r;
    }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (riid == IID_IUnknown || riid == __uuidof(IAudioSessionNotification)) {
            *ppv = static_cast<IAudioSessionNotification*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }

    HRESULT STDMETHODCALLTYPE OnSessionCreated(IAudioSessionControl* newSession) override {
        // STRICTLY LIGHTWEIGHT inside Audiosrv callback: NEVER call CreateToolhelp32Snapshot here!
        if (!newSession || !cb_) return S_OK;
        ComPtr<IAudioSessionControl2> ctrl2;
        if (SUCCEEDED(newSession->QueryInterface(IID_PPV_ARGS(&ctrl2))) && ctrl2) {
            if (ctrl2->IsSystemSoundsSession() == S_OK) return S_OK;
            DWORD pid = 0;
            if (SUCCEEDED(ctrl2->GetProcessId(&pid)) && pid != 0 && pid != GetCurrentProcessId()) {
                std::wstring exe;
                LPWSTR sid = nullptr;
                if (SUCCEEDED(ctrl2->GetSessionIdentifier(&sid)) && sid) {
                    exe = ProcessSentinel::extractExeFromSessionId(sid);
                    CoTaskMemFree(sid);
                }
                // Even if `exe` is empty (UWP/MSIX), pass pid to Control Worker Thread to resolve off-callback!
                cb_(pid, exe);
            }
        }
        return S_OK;
    }

private:
    std::atomic<ULONG> ref_{1};
    ProcessSentinel::NewSessionCallback cb_;
};

struct ProcessSentinel::Impl {
    struct Reg {
        ComPtr<IAudioSessionManager2> mgr;
        ComPtr<SessionNotifyClient> client;
    };
    std::vector<Reg> regs;
};

ProcessSentinel::~ProcessSentinel() {
    stopSessionNotifications();
}

bool ProcessSentinel::startSessionNotifications(NewSessionCallback cb) {
    stopSessionNotifications();
    impl_ = new Impl();

    ComPtr<IMMDeviceEnumerator> enumerator;
    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&enumerator)))) {
        delete impl_;
        impl_ = nullptr;
        return false;
    }
    ComPtr<IMMDeviceCollection> col;
    if (FAILED(enumerator->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, &col))) {
        delete impl_;
        impl_ = nullptr;
        return false;
    }

    UINT count = 0;
    col->GetCount(&count);
    for (UINT i = 0; i < count; ++i) {
        ComPtr<IMMDevice> dev;
        if (FAILED(col->Item(i, &dev))) continue;
        ComPtr<IAudioSessionManager2> mgr;
        if (FAILED(dev->Activate(__uuidof(IAudioSessionManager2), CLSCTX_ALL, nullptr, &mgr))) continue;

        ComPtr<SessionNotifyClient> client;
        client.Attach(new SessionNotifyClient(cb));
        if (SUCCEEDED(mgr->RegisterSessionNotification(client.Get()))) {
            // Microsoft WASAPI docs require calling GetSessionEnumerator() + GetCount() AFTER
            // RegisterSessionNotification() so Audiosrv activates OnSessionCreated delivery!
            ComPtr<IAudioSessionEnumerator> primeEnum;
            if (SUCCEEDED(mgr->GetSessionEnumerator(&primeEnum)) && primeEnum) {
                int primeCount = 0;
                primeEnum->GetCount(&primeCount);
            }
            impl_->regs.push_back({mgr, client});
        }
    }
    return !impl_->regs.empty();
}

void ProcessSentinel::stopSessionNotifications() {
    if (!impl_) return;
    for (auto& r : impl_->regs) {
        if (r.mgr && r.client) {
            r.mgr->UnregisterSessionNotification(r.client.Get());
        }
    }
    delete impl_;
    impl_ = nullptr;
}

}  // namespace spatial
