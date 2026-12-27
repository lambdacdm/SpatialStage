#pragma once

#include <functional>
#include <mutex>
#include <string>
#include <vector>

namespace spatial {

enum class AppCategory : int {
    Unknown = 0,
    Music = 1,
    Movie = 2,
    Game = 3,
    Voice = 4
};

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
    bool isBrowser = false;
    bool isRoutedToVirtual = false; // Authoritatively populated from GetPersistedDefaultAudioEndpoint
    AppCategory category = AppCategory::Unknown;
    std::wstring sessionPath;       // Sanitized NT device path from WASAPI SessionIdentifier (zero OpenProcess!)
    std::vector<std::wstring> allEndpointIds; // All non-expired audio endpoints hosting this exeName (multi-endpoint safety!)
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
    std::vector<AudioSessionEntry> enumerateSessions(
        const std::wstring& virtualSinkId = {},
        const std::vector<std::wstring>& userGameProfiles = {}) const;

    // Discover installed games from Windows GameConfigStore registry.
    static std::vector<KnownGameEntry> discoverInstalledGames();

    // Check if exeName matches the Voice Exclusion List (Discord/WeChat/QQ/Teams/Zoom/wemeetapp/OBS).
    static bool isVoiceExcludedExe(const std::wstring& exeName);

    // Separate Music vs Video vs Browser classifiers (plus union isDefaultMediaExe for compatibility).
    static bool isMusicPlayerExe(const std::wstring& exeName);
    static bool isVideoPlayerExe(const std::wstring& exeName);
    static bool isBrowserExe(const std::wstring& exeName);
    static bool isDefaultMediaExe(const std::wstring& exeName);

    // Zero-OpenProcess path heuristic for games from Windows WASAPI SessionIdentifier.
    static bool isGameSessionPathHint(const std::wstring& sessionId, const std::wstring& exeName);

    // Common launchers / overlays / crash handlers that live in game folders or GameConfigStore.
    static bool isNonGameHelperExe(const std::wstring& exeName);

    // Classify an app using strict precedence: Voice > userGames > Video > Music > Browser > Helper > Game > Unknown.
    static AppCategory classifyApp(const std::wstring& exeName, bool inUserGames,
                                   bool inGameStore, bool hasGamePathHint);

    // Register event-driven IAudioSessionNotification across all active Render endpoints.
    // Callback receives (pid, exeName) when a brand-new audio session appears.
    using NewSessionCallback = std::function<void(uint32_t pid, const std::wstring& exeName)>;
    bool startSessionNotifications(NewSessionCallback cb);
    void stopSessionNotifications();

    // Parse executable name and sanitized NT path from Windows WASAPI SessionIdentifier string (no OpenProcess!).
    static std::wstring extractExeFromSessionId(const std::wstring& sessionId);
    static std::wstring extractSessionPathFromSessionId(const std::wstring& sessionId);

    // Resolve exe name for a single PID via Toolhelp snapshot (call ONLY on worker thread!).
    static std::wstring resolveExeNameForPid(uint32_t pid);

private:
    struct Impl;
    Impl* impl_ = nullptr;
};

}  // namespace spatial
