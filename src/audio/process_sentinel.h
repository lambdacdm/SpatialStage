#pragma once

#include <functional>
#include <mutex>
#include <string>
#include <vector>

namespace spatial {

struct AudioSessionEntry {
    uint32_t pid = 0;
    std::vector<uint32_t> allPids; // All PIDs belonging to this exeName (multi-process apps)
    std::wstring exeName;       // e.g. L"Spotify.exe"
    std::wstring displayName;
    std::wstring endpointId;    // Endpoint currently hosting this session
    bool isActive = false;      // AudioSessionStateActive
    bool activeStreamOnVirtual = false; // Live ACTIVE audio stream verified on virtual sink
    bool isVoiceExcluded = false;
    bool isKnownGame = false;
    bool isRoutedToVirtual = false; // Authoritatively populated from GetPersistedDefaultAudioEndpoint
};

struct KnownGameEntry {
    std::wstring exeName;       // Lowercase or canonical exe name
    std::wstring fullPath;
    bool autoRoute71 = false;   // Persisted game profile
};

// Zero-OpenProcess Event-Driven Audio Session Sentinel & Game Auto-Profile Manager.
// Red-Team hardened:
//  - NEVER calls OpenProcess() on running games (zero EAC / BattlEye / Vanguard friction!).
//  - Parses executable names directly from IAudioSessionControl2::GetSessionIdentifier()
//    with fallback to CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS).
//  - Filters out PID 0, system sounds, and GetCurrentProcessId() (our silent keepalive!).
//  - Discovers installed Windows games from HKCU\System\GameConfigStore\Children.
//  - Explicitly excludes Voice apps (Discord, WeChat, Weixin, QQ, Teams, Zoom, wemeetapp).
class ProcessSentinel {
public:
    ProcessSentinel() = default;
    ~ProcessSentinel();

    ProcessSentinel(const ProcessSentinel&) = delete;
    ProcessSentinel& operator=(const ProcessSentinel&) = delete;

    // Inspect all active Render endpoints & enumerate audio sessions (zero OpenProcess!).
    std::vector<AudioSessionEntry> enumerateSessions(const std::wstring& virtualSinkId = {}) const;

    // Discover installed games from Windows GameConfigStore registry.
    static std::vector<KnownGameEntry> discoverInstalledGames();

    // Check if exeName matches the Voice Exclusion List (Discord/WeChat/QQ/Teams/Zoom/wemeetapp/OBS).
    static bool isVoiceExcludedExe(const std::wstring& exeName);

    // Check if exeName is a known media player (Spotify/AppleMusic/TIDAL/foobar/CloudMusic/QQMusic/VLC/PotPlayer/mpv).
    static bool isDefaultMediaExe(const std::wstring& exeName);

    // Register event-driven IAudioSessionNotification across all active Render endpoints.
    // Callback receives (pid, exeName) when a brand-new audio session appears.
    using NewSessionCallback = std::function<void(uint32_t pid, const std::wstring& exeName)>;
    bool startSessionNotifications(NewSessionCallback cb);
    void stopSessionNotifications();

    // Parse executable name from Windows WASAPI SessionIdentifier string (no OpenProcess!).
    static std::wstring extractExeFromSessionId(const std::wstring& sessionId);

    // Resolve exe name for a single PID via Toolhelp snapshot (call ONLY on worker thread!).
    static std::wstring resolveExeNameForPid(uint32_t pid);

private:
    struct Impl;
    Impl* impl_ = nullptr;
};

}  // namespace spatial
