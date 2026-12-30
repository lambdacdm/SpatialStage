#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>

namespace spatial {

// Per-game acoustic preset mode (orthogonal to autoRoute71 and bridgeLatencyPref).
enum class GamePresetMode : int {
    Auto = 0,           // Use remembered tweaks / genre heuristic / global default
    CompetitiveFps = 1, // Crisp Direct room, low latency, tight footsteps, controlled LFE
    Immersive3A = 2,    // Wide Ambient room, low latency, full cinematic weight
    Custom = 3,         // User-defined custom dual-plane acoustic profile
    Off = 4             // Explicitly opt out of automatic acoustic preset (e.g. rhythm games)
};

enum class GameBridgeLatencyPref : int {
    Auto = 0,                // Heuristic default: LowLatency (NEVER auto-Exclusive!)
    Standard = 1,            // Force Standard shared bridge
    LowLatency = 2,          // Force LowLatency shared bridge
    ExclusiveLowLatency = 3  // Explicit opt-in WASAPI Exclusive (subject to Voice-Exclusive safety gate!)
};

enum class GameGenreHint : int {
    Unknown = 0,
    CompetitiveFps = 1,
    Immersive3A = 2,
    RhythmOptOut = 3
};

enum class ExclusiveDowngradeReason : int {
    None = 0,
    VoiceAppOnPhysical = 1,
    NonRoutedAppOnPhysical = 2,
    PerAppModeBlocked = 3,
    HomeTheaterBlocked = 4,
    VoiceCooldownActive = 5
};

enum class GameOsdEvent : int {
    None = 0,
    Engaged = 1,
    SwitchedGame = 2,
    UpdatedRule = 3,
    Restored = 4,
    ExclusiveDowngraded = 5
};

// Pure value-type dual-plane acoustic overlay (zero dependency on dsp/spatial_types.h or app/config_store.h!).
// Carries BOTH Blue (2.0 stereo upmix) and Green (native 5.1/7.1) parameters so mid-game
// cutscene (2.0) <-> gameplay (7.1) flips preserve the game's identity without corrupting global SceneProfiles.
struct GameAcousticProfile {
    // Shared across Blue & Green
    int roomProfile = 1;           // 0 = Ambient, 1 = Direct, 2 = Reverberant
    int virtualRoom = 0;           // 0 = ListeningRoom, 1 = CinemaHall, 2 = ConcertHall
    float listeningDistanceM = 1.5f; // [0.8..2.2] ListeningRoom, [0.8..6.5] CinemaHall, [0.8..10.0] ConcertHall
    float vocalDirectMix = 0.0f;   // [0.0, 1.0]
    int levelerStrength = 0;       // 0 = Off, 1 = Light, 2 = Medium, 3 = Strong

    // Blue (2.0 stereo upmix) plane
    int dspLatencyMode = 0;        // 0 = VideoLowLatency (9.3ms), 1 = MusicBalanced (20ms), 2 = MusicHighRes (40ms)
    float stretchMaxDeg = 90.0f;   // [30.0, 135.0]
    float ambienceAmount = 0.45f;  // [0.0, 1.5]
    float diffuseAmbientSend = 0.50f; // [0.0, 1.0]

    // Green (native 5.1/7.1) plane
    bool nativeLfeDryBypass = true;
    float nativeLfeGainDb = -1.0f;       // [-6.0, +6.0]
    float nativeSurroundTrimDb = 2.5f;   // [-3.0, +6.0]

    static GameAcousticProfile competitiveFps() noexcept {
        GameAcousticProfile p{};
        p.roomProfile = 1;            // Direct (anechoic precision)
        p.virtualRoom = 0;
        p.listeningDistanceM = 1.5f;
        p.vocalDirectMix = 0.0f;
        p.levelerStrength = 0;
        p.dspLatencyMode = 0;         // VideoLowLatency 9.3ms
        p.stretchMaxDeg = 90.0f;
        p.ambienceAmount = 0.45f;
        p.diffuseAmbientSend = 0.50f;
        p.nativeLfeDryBypass = true;
        p.nativeLfeGainDb = -1.0f;    // Prevent explosions from masking footsteps
        p.nativeSurroundTrimDb = 2.5f;// Highlight side/rear footsteps
        return p;
    }

    static GameAcousticProfile immersive3A() noexcept {
        GameAcousticProfile p{};
        p.roomProfile = 0;            // Ambient (Commercial IMAX/Dolby Cinema)
        p.virtualRoom = 1;            // CinemaHall
        p.listeningDistanceM = 4.5f;  // Commercial Cinema reference distance
        p.vocalDirectMix = 0.0f;
        p.levelerStrength = 0;
        p.dspLatencyMode = 0;         // VideoLowLatency 9.3ms (tight A/V lip-sync!)
        p.stretchMaxDeg = 125.0f;
        p.ambienceAmount = 1.05f;
        p.diffuseAmbientSend = 1.00f;
        p.nativeLfeDryBypass = true;
        p.nativeLfeGainDb = 1.5f;     // Cinematic sub-bass weight
        p.nativeSurroundTrimDb = 1.0f;
        return p;
    }

    void sanitize() noexcept {
        auto clampF = [](float v, float lo, float hi, float fb) noexcept {
            return std::isfinite(v) ? std::clamp(v, lo, hi) : fb;
        };
        roomProfile = std::clamp(roomProfile, 0, 2);
        virtualRoom = std::clamp(virtualRoom, 0, 2);
        const float dMax = (virtualRoom == 2) ? 10.0f : ((virtualRoom == 1) ? 6.5f : 2.2f);
        const float dDef = (virtualRoom == 2) ? 6.0f  : ((virtualRoom == 1) ? 4.5f : 1.5f);
        listeningDistanceM = clampF(listeningDistanceM, 0.8f, dMax, dDef);
        vocalDirectMix = clampF(vocalDirectMix, 0.0f, 1.0f, 0.0f);
        levelerStrength = std::clamp(levelerStrength, 0, 3);
        dspLatencyMode = std::clamp(dspLatencyMode, 0, 2);
        stretchMaxDeg = clampF(stretchMaxDeg, 30.0f, 135.0f, 90.0f);
        ambienceAmount = clampF(ambienceAmount, 0.0f, 1.5f, 1.0f);
        diffuseAmbientSend = clampF(diffuseAmbientSend, 0.0f, 1.0f, 1.0f);
        nativeLfeGainDb = clampF(nativeLfeGainDb, -6.0f, 6.0f, 0.0f);
        nativeSurroundTrimDb = clampF(nativeSurroundTrimDb, -3.0f, 6.0f, 0.0f);
    }

    bool equalsForPlane(const GameAcousticProfile& o, bool isNativeSurround) const noexcept {
        if (roomProfile != o.roomProfile || virtualRoom != o.virtualRoom ||
            std::abs(listeningDistanceM - o.listeningDistanceM) > 0.005f ||
            levelerStrength != o.levelerStrength ||
            std::abs(vocalDirectMix - o.vocalDirectMix) > 1e-4f) {
            return false;
        }
        if (isNativeSurround) {
            return nativeLfeDryBypass == o.nativeLfeDryBypass &&
                   std::abs(nativeLfeGainDb - o.nativeLfeGainDb) <= 1e-3f &&
                   std::abs(nativeSurroundTrimDb - o.nativeSurroundTrimDb) <= 1e-3f;
        }
        return dspLatencyMode == o.dspLatencyMode &&
               std::abs(stretchMaxDeg - o.stretchMaxDeg) <= 1e-3f &&
               std::abs(ambienceAmount - o.ambienceAmount) <= 1e-4f &&
               std::abs(diffuseAmbientSend - o.diffuseAmbientSend) <= 1e-4f;
    }
};

struct GamePresetRule {
    std::wstring exeKey; // Canonical ASCII-lowercase exe name (sanitized against INI injection)
    GamePresetMode mode = GamePresetMode::Auto;
    GameBridgeLatencyPref bridgeLatencyPref = GameBridgeLatencyPref::Auto;
    bool autoRoute71 = false;
    bool hasCustomAcoustic = false;
    GameAcousticProfile customAcoustic{};
};

namespace game_preset_util {

// Canonicalize exeKey safely for INI persistence (ASCII lowercase, strips CR/LF/=/;/| and trims whitespace).
inline std::wstring canonicalizeExeKey(const std::wstring& raw) {
    std::wstring out;
    out.reserve(raw.size());
    for (wchar_t c : raw) {
        if (c == L'\r' || c == L'\n' || c == L';' || c == L'=' || c == L'|' || c == L'\0') continue;
        if (c >= L'A' && c <= L'Z') c = static_cast<wchar_t>(c - L'A' + L'a');
        out.push_back(c);
    }
    while (!out.empty() && (out.front() == L' ' || out.front() == L'\t')) out.erase(out.begin());
    while (!out.empty() && (out.back() == L' ' || out.back() == L'\t')) out.pop_back();
    return out;
}

}  // namespace game_preset_util

}  // namespace spatial
