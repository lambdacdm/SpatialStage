#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <vector>

#include "dsp/spatial_types.h"

namespace spatial {

static constexpr int kMaxWorkshopParams  = 8;
static constexpr int kMaxWorkshopObjects = 12;
static constexpr float kMaxWorkshopDelayMs = 1000.0f;

enum class WorkshopSource : uint8_t {
    L = 0,
    R = 1,
    Mono = 2,
    SideMono = 3,
    Bass = 4,
    C = 5,
    SideL = 6,
    SideR = 7,
    Diff = 8,
    DiffL = 9,
    DiffR = 10,
    NativeFL = 11,
    NativeFR = 12,
    NativeFC = 13,
    NativeLFE = 14,
    NativeRL = 15,
    NativeRR = 16,
    NativeSL = 17,
    NativeSR = 18,
    Count = 19
};

inline bool workshopSourceIsNativeMultich(WorkshopSource s) noexcept {
    const uint8_t v = static_cast<uint8_t>(s);
    return v >= static_cast<uint8_t>(WorkshopSource::NativeFL) &&
           v <= static_cast<uint8_t>(WorkshopSource::NativeSR);
}

inline bool workshopSourceNeedsStft(WorkshopSource s, bool hasNativeSurround = false) noexcept {
    const uint8_t v = static_cast<uint8_t>(s);
    if (v >= static_cast<uint8_t>(WorkshopSource::C) &&
        v <= static_cast<uint8_t>(WorkshopSource::DiffR)) {
        return true;
    }
    if (!hasNativeSurround) {
        return s == WorkshopSource::NativeFC ||
               s == WorkshopSource::NativeRL ||
               s == WorkshopSource::NativeRR ||
               s == WorkshopSource::NativeSL ||
               s == WorkshopSource::NativeSR;
    }
    return false;
}

// Human-readable Chinese label for interactive 3D Orbital Sound Dome hover/drag pills
inline const char* workshopSourceDisplayName(WorkshopSource s) noexcept {
    switch (s) {
        case WorkshopSource::L:         return "左声道";
        case WorkshopSource::R:         return "右声道";
        case WorkshopSource::Mono:      return "单声道";
        case WorkshopSource::SideMono:  return "侧向伴奏";
        case WorkshopSource::Bass:      return "低音";
        case WorkshopSource::C:         return "中置人声";
        case WorkshopSource::SideL:     return "左伴奏";
        case WorkshopSource::SideR:     return "右伴奏";
        case WorkshopSource::Diff:      return "环境漫射";
        case WorkshopSource::DiffL:     return "左环绕漫射";
        case WorkshopSource::DiffR:     return "右环绕漫射";
        case WorkshopSource::NativeFL:  return "左前 FL";
        case WorkshopSource::NativeFR:  return "右前 FR";
        case WorkshopSource::NativeFC:  return "中置 FC";
        case WorkshopSource::NativeLFE: return "低音炮 LFE";
        case WorkshopSource::NativeRL:  return "左后 RL";
        case WorkshopSource::NativeRR:  return "右后 RR";
        case WorkshopSource::NativeSL:  return "左侧 SL";
        case WorkshopSource::NativeSR:  return "右侧 SR";
        default:                        return "声源";
    }
}

// Color group for 3D Orbital Sound Dome visualization:
//   0 = Vocal/Center (bright cyan-white), 1 = Primary/Side (cyan), 2 = Diffuse/Bass (violet)
inline uint8_t workshopSourceColorGroup(WorkshopSource s) noexcept {
    switch (s) {
        case WorkshopSource::C:
        case WorkshopSource::NativeFC:
            return 0;
        case WorkshopSource::Diff:
        case WorkshopSource::DiffL:
        case WorkshopSource::DiffR:
        case WorkshopSource::Bass:
        case WorkshopSource::NativeLFE:
            return 2;
        default:
            return 1;
    }
}

struct WorkshopParamSpec {
    char id[32] = {};
    char label[64] = {};
    float defaultVal = 0.0f;
    float minVal = 0.0f;
    float maxVal = 1.0f;
    bool isToggle = false;
};

struct WorkshopMeterSnapshot {
    float rms = 0.0f;
    float rmsL = 0.0f;
    float rmsR = 0.0f;
    float bass = 0.0f;
    float mid = 0.0f;
    float high = 0.0f;
    float onset = 0.0f;
    float dt = 256.0f / 48000.0f;
    float t = 0.0f;
    int channels = 2; // 2 = stereo, 6 = native 5.1, 8 = native 7.1
};

struct WorkshopObjectCmd {
    WorkshopSource source = WorkshopSource::L;
    int32_t id = 0;         // Optional explicit stable ID (0 = match by slot index + source)
    float azDeg = 0.0f;     // Horizontal azimuth (deg): 0=front, +90=left, -90=right
    float elDeg = 0.0f;     // Vertical elevation (deg): unclamped for smooth overhead loops
    float gain = 1.0f;      // Linear gain [0.0, 2.0]
    float room = 1.0f;      // Room mix [0.0=direct, 1.0=active room]
    float lpfHz = 20000.0f; // Low-pass cutoff Hz [40, 20000]
    float hpfHz = 20.0f;    // High-pass cutoff Hz [20, 12000]
    float delayMs = 0.0f;   // Delay in milliseconds [0, 1000]
};

struct WorkshopSceneFrame {
    uint32_t objectCount = 0;
    std::array<WorkshopObjectCmd, kMaxWorkshopObjects> objects{};
    RoomProfile roomProfile = RoomProfile::Ambient;
    bool hasExplicitRoom = false;
    bool bassBypass = true;
    bool hasExplicitBassBypass = false;
    bool objectsTruncated = false;
};

// Lock-free visual telemetry snapshot published from RT thread -> UI 3D Dome
struct WorkshopLiveObjectVis {
    float azDeg = 0.0f;
    float elDeg = 0.0f;
    float rawAzDeg = 0.0f;
    float rawElDeg = 0.0f;
    float gain = 0.0f;
    uint8_t source = 0;
    uint8_t colorGroup = 1;
    uint8_t active = 0;
};

struct WorkshopTelemetrySnapshot {
    uint32_t objectCount = 0;
    std::array<WorkshopLiveObjectVis, kMaxWorkshopObjects> objects{};
    WorkshopMeterSnapshot meter{};
    RoomProfile activeRoom = RoomProfile::Ambient;
    bool faulted = false;
    bool limited = false;
    bool usesStft = false;
    uint8_t inputChannels = 2;
    float evalTimeUs = 0.0f;
    char faultMsg[128] = {};
};

struct WorkshopCompileResult {
    bool ok = false;
    int errorLine = 0;
    std::string errorMsg;
    std::string cleanCode;
    std::string metaTitle;
    std::string metaAuthor;
    std::string metaCategory;
    std::string metaDesc;
    std::vector<WorkshopParamSpec> params;
    bool usesStftStems = false;
};

}  // namespace spatial
