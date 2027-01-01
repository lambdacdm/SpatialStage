#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>

namespace spatial {

enum class EngineMode : int {
    WideStage3OA = 0,     // Direct 3OA continuous sphere -> OBR 3OA
    VirtualStereo20 = 1,  // Pure 2.0 (±30 deg) virtual monitors -> OBR
    EaryRef = 2,          // Eary's Spatial Expander (7.1) -> OBR 7.1
    WideStage71OBR = 3,   // Artifact-free ERB-PCA 7.1 virtual speakers -> OBR 7.1
    Count = 4
};

enum class RoomProfile : int {
    Ambient = 0,     // Default: natural room reflections (-4.75 dB static-headphone sweetspot)
    Direct = 1,      // Anechoic KU100 MagLS (zero room reflections, 256 taps)
    Reverberant = 2, // Full physical room response (0 dB Sabine room)
    Count = 3
};

enum class VirtualRoom : int {
    ListeningRoom = 0, // ITU-R BS.1116 Reference Room (5.8 x 5.2 x 4.3 m, r0 = 1.5 m, range 0.8..2.2 m)
    CinemaHall = 1,    // Commercial IMAX / Dolby Atmos Cinema (21.8 x 15.8 x 11.6 m, r0 = 4.5 m, range 0.8..6.5 m)
    ConcertHall = 2,   // Classical Symphonic Concert Hall (35.0 x 16.6 x 17.8 m, r0 = 6.0 m, range 0.8..10.0 m)
    Count = 3
};

inline constexpr float virtualRoomDefaultDistanceM(VirtualRoom room) noexcept {
    switch (room) {
        case VirtualRoom::CinemaHall:  return 4.5f;
        case VirtualRoom::ConcertHall: return 6.0f;
        case VirtualRoom::ListeningRoom:
        default:                       return 1.5f;
    }
}

inline constexpr float virtualRoomMinDistanceM(VirtualRoom /*room*/) noexcept {
    return 0.8f; // Duda-Martens rigid-sphere far-field boundary (rho = r/a ~ 9)
}

inline constexpr float virtualRoomMaxDistanceM(VirtualRoom room) noexcept {
    switch (room) {
        case VirtualRoom::CinemaHall:  return 6.5f;
        case VirtualRoom::ConcertHall: return 10.0f;
        case VirtualRoom::ListeningRoom:
        default:                       return 2.2f;
    }
}

inline float clampListeningDistanceM(VirtualRoom room, float distM) noexcept {
    const float lo = virtualRoomMinDistanceM(room);
    const float hi = virtualRoomMaxDistanceM(room);
    const float fb = virtualRoomDefaultDistanceM(room);
    if (!(distM == distM) || distM < -1e6f || distM > 1e6f) return fb;
    return (distM < lo) ? lo : ((distM > hi) ? hi : distM);
}

inline int quantizeListeningDistanceCm(VirtualRoom room, float distM) noexcept {
    const float clamped = clampListeningDistanceM(room, distM);
    return static_cast<int>(clamped * 100.0f + 0.5f);
}

inline bool isNativeObrRoomPath(VirtualRoom room, RoomProfile profile, float distM) noexcept {
    if (profile == RoomProfile::Direct) return true;
    return (room == VirtualRoom::ListeningRoom) && (quantizeListeningDistanceCm(room, distM) == 150);
}

enum class LatencyMode : int {
    VideoLowLatency = 0, // Zero-padded symmetric Hann WOLA: L_a=512, hop=64, N_FFT=1024 (9.33 ms @ 48k, 8x OLA)
    MusicBalanced = 1,   // Zero-padded symmetric Hann WOLA: L_a=1024, hop=64, N_FFT=2048 (20.0 ms @ 48k, 16x OLA, default)
    MusicHighRes = 2,    // Zero-padded symmetric Hann WOLA: L_a=2048, hop=128, N_FFT=4096 (40.0 ms @ 48k, 16x OLA)
    Count = 3
};

enum class LevelerStrength : int {
    Off = 0,
    Light = 1,
    Medium = 2,
    Strong = 3,
    Count = 4
};

enum class InputOverride : int {
    Auto = 0,
    ForceStereoUpmix = 1,
    ForceNativeSurround = 2,
    Count = 3
};

enum class OutputTarget : int {
    Headphones = 0,
    HomeTheater51 = 1,
    HomeTheater71 = 2,
    Count = 3
};

// Wait-free Triple Buffer for lock-free UI -> RT parameter transfer
template <typename T>
class TripleBuffer {
public:
    TripleBuffer() {
        static_assert(std::atomic<uint8_t>::is_always_lock_free,
                      "TripleBuffer state atomic must be lock-free");
        buffers_[0] = T{};
        buffers_[1] = T{};
        buffers_[2] = T{};
    }

    // Producer (UI thread): write a complete new snapshot and publish atomically.
    void write(const T& value) noexcept {
        buffers_[writeIdx_] = value;
        const uint8_t desired = static_cast<uint8_t>(writeIdx_ | kDirtyBit);
        const uint8_t prev = shared_.exchange(desired, std::memory_order_acq_rel);
        writeIdx_ = prev & kIdxMask;
    }

    // Consumer (RT thread): fetch latest snapshot if dirty; never blocks.
    const T& read() noexcept {
        const uint8_t cur = shared_.load(std::memory_order_acquire);
        if (cur & kDirtyBit) {
            const uint8_t prev = shared_.exchange(readIdx_, std::memory_order_acq_rel);
            readIdx_ = prev & kIdxMask;
        }
        return buffers_[readIdx_];
    }

private:
    static constexpr uint8_t kIdxMask  = 0x03;
    static constexpr uint8_t kDirtyBit = 0x04;

    std::array<T, 3> buffers_{};
    uint8_t writeIdx_ = 0;
    uint8_t readIdx_  = 1;
    std::atomic<uint8_t> shared_{2};  // Initially middle slot = 2, clean
};

static constexpr int kNumGraphicEqBands = 10;
static constexpr float kGraphicEqFreqs[kNumGraphicEqBands] = {
    32.0f, 64.0f, 125.0f, 250.0f, 500.0f, 1000.0f, 2000.0f, 4000.0f, 8000.0f, 16000.0f
};
static constexpr int kMaxCustomPeqBands = 16;

struct PeqBandSpec {
    bool enabled = false;
    int type = 0;        // 0 = PK, 1 = LSC, 2 = HSC
    float freqHz = 1000.0f;
    float gainDb = 0.0f;
    float q = 1.0f;
};

struct SpatialParams {
    // Master spatializer state (toggled via Win+Alt+V)
    bool spatialEnabled = true;

    EngineMode engineMode = EngineMode::WideStage3OA;
    RoomProfile roomProfile = RoomProfile::Ambient;
    VirtualRoom virtualRoom = VirtualRoom::ListeningRoom;
    float listeningDistanceM = 1.5f;  // [0.8..2.2 m] ListeningRoom (default 1.5 m), [0.8..4.5 m] CinemaHall (default 3.0 m)
    LatencyMode latencyMode = LatencyMode::MusicBalanced;
    InputOverride inputOverride = InputOverride::Auto;
    OutputTarget outputTarget = OutputTarget::Headphones;

    // Core macro controls
    float stretchMaxDeg = 135.0f;     // [30.0, 135.0] 90 = lateral movie focus (HRIR ~58-61 deg), 135 = panoramic rear wrap (HRIR ~120 deg)
    float stretchCurve = 0.50f;       // [0.40, 1.50] Constant-power convex arc exponent gamma (0.50 = exact r^2 power peel)
    float ambienceAmount = 1.0f;      // [0.0, 1.5] scales diffuse surround share (-6..+2 dB; 1.0 = 100% pure energy conservation)
    float heightAmount = 0.00f;       // [0.0, 1.0] rear elevation (0.00 = pure horizontal default, saves 5/16 OBR SH channels!)

    // Advanced orthogonal controls (WideStage 3OA & 7.1->OBR — aesthetic aligned toward Eary!)
    float leakCenter = 0.00f;         // [0.0, 1.5] default 0.00 (crisp bright center like Eary!)
    float vocalDirectMix = 0.00f;     // [0.0, 1.0] default 0.00 (100% cohesive room depth like Eary!)
    float diffuseAmbientSend = 1.00f; // [0.0, 1.0] unified room blend (1.0 = full cohesive OBR room)
    float rearAirDb = 0.00f;          // [0.0, 1.5] optional >3.5kHz air boost (0.00 = clean natural treble!)
    bool bassBypassEnabled = true;    // LR4 80 Hz -> phase-aligned headphone stereo direct bypass (+ gentle crossfeed guard)
    float bassBypassHz = 80.0f;       // [60.0, 150.0]

    // Exact Eary's Spatial Expander 7.1 native controls (factory defaults!)
    float earyLeakCenter = 0.00f;     // [0.0, 1.5] exact Eary default = 0.00
    float earyCrosstalk = 0.10f;      // [0.0, 0.5] exact Eary default = 0.10
    float earyRearBias = 0.50f;       // [0.0, 1.0] exact Eary default = 0.50
    float earyLfeCutoffHz = 80.0f;    // [40.0, 200.0] exact Eary default = 80 Hz
    float earyLfeLevelDb = 0.0f;      // [-12.1 (off), +12.0] exact Eary default = 0.0 dB

    // Volume Leveler (Dolby Access pillar #2, default OFF)
    LevelerStrength levelerStrength = LevelerStrength::Off;

    // Graphic EQ / PEQ (Dolby Access pillar #3, default OFF for HD 490 Pro)
    bool eqEnabled = false;
    bool useCustomPeq = false;
    float eqStrength = 1.0f;          // [0.0, 1.0] linear dB scaling (never dry/wet mix!)
    float bassShelfDb = 0.0f;         // [-6.0, +6.0] @ 105 Hz
    float trebleShelfDb = 0.0f;       // [-6.0, +6.0] @ 5000 Hz
    float graphicGainsDb[kNumGraphicEqBands] = {};
    int customPeqCount = 0;
    float customPeqPreampDb = 0.0f;
    float eqUserPreampDb = 0.0f;      // [-12.0, +12.0] user-editable Preamp for Custom EQ (Option A)
    PeqBandSpec customPeq[kMaxCustomPeqBands] = {};

    // Output trim & calibration
    float userTrimDb = 0.0f;          // [-12.0, +6.0]
    float binauralLoudnessOffsetDb = 0.0f; // Fine calibration offset for blind A/B
    bool lfeTrimMinus10Db = false;    // Home Theater HDMI AVR -10 dB LFE calibration trim
    bool bypassAllEffects = false;    // True hard bypass (skips EQ + Leveler + Spatial)

    // Native 5.1/7.1 headphone controls (strictly inactive on 2.0 stereo upmix!)
    bool nativeLfeDryBypass = true;   // Bypass room BRIR tail on LFE (120 Hz LPF + aligned dry direct sum)
    float nativeLfeGainDb = 0.0f;     // [-6.0, +6.0] dB native LFE sub-bass level
    float nativeSurroundTrimDb = 0.0f;// [-3.0, +6.0] dB native side/rear surround (SL/SR/RL/RR) trim

    // Dedicated Unified Parametric EQ / Headphone Hardware Calibration EQ (default OFF; bypassed in Home Theater when headphone-bound)
    bool hpCalEqEnabled = false;
    bool hpCalOnlyWhenSpatialOn = false; // Optional (when headphone-bound): pause headphone calibration when Spatial Surround is OFF
    bool hpCalBypassInHomeTheater = true;// True when headphone preset is bound (bypassed on speakers); false for pure manual EQ
    float hpCalEqStrength = 1.0f;        // [0.0, 1.0] linear dB scaling (1.0 = WYSIWYG nodes on Pro-Q canvas!)
    int hpCalPeqCount = 0;
    float hpCalPeqPreampDb = 0.0f;
    float hpCalUserPreampDb = 0.0f;      // [-12.0, +12.0] unified user-editable Preamp
    uint32_t hpCalProfileEpoch = 0;      // Incremented on discrete topology/headphone switch -> 10 ms clickless bank crossfade
    PeqBandSpec hpCalPeq[kMaxCustomPeqBands] = {};

    // Orthogonal Stage-B Scene Flavor / Manual Pro-Q EQ (default OFF -> 0.000e+00 bit-exact legacy parity!)
    // Runs on BOTH Headphones and Home Theater speakers; never clobbers Headphone AutoEq (hpCalEq)!
    bool eqMasterBypass = false;         // Unified EQ master bypass (gates BOTH hpCalEq & flavorEq; default false -> 100% test parity)
    bool eqAutoLoudnessEnabled = true;   // Unified EQ auto-loudness headroom compensation (default true -> 100% legacy parity)
    bool flavorEqEnabled = false;
    int flavorPeqCount = 0;
    float flavorUserPreampDb = 0.0f;     // [-12.0, +12.0]
    uint32_t flavorProfileEpoch = 0;     // Incremented on preset/topology switch -> 10 ms clickless swap
    PeqBandSpec flavorPeq[kMaxCustomPeqBands] = {};

    // Orthogonal Stage-C Personal Left/Right Hearing Compensation EQ (Headphones only, default OFF -> 0.000e+00!)
    bool personalHearingEnabled = false;
    bool personalHearingAbBypass = false;// Hold/toggle A/B raw comparison without losing settings
    float personalHearingStrength = 0.60f; // [0.0, 1.0] default 60% gentle mapping
    float personalBalanceDb = 0.0f;      // [-6.0, +6.0] dB overall L/R balance (- = Left louder, + = Right louder)
    uint32_t personalHearingEpoch = 0;
    float personalLeftDb[6] = {};        // [-6.0, +6.0] dB at 250/500/1k/2k/4k/8k Hz
    float personalRightDb[6] = {};       // [-6.0, +6.0] dB at 250/500/1k/2k/4k/8k Hz

    // Discrete 14ch Pinna / BRIR Backend (Headphones only; 0 = ObrDefault KU100 -> 0.000e+00 bit-exact!)
    int pinnaProfileId = 0;              // PinnaProfileId: 0=ObrDefault, 1=Kemar, 2=SadieII, 3=Sonicom, 4=CustomWav
    float pinnaDecayPct = 1.0f;          // [0.20, 1.00] BRIR frequency-dependent decay trim
    bool pinnaEarlyRefEnabled = false;   // Optional early-reflection externalization on dry anechoic HRIRs
    uint32_t pinnaCustomEpoch = 0;

    // Spatial Workshop (independent opt-in programmable 3D stage; default OFF -> 0.000e+00 bit-exact v1.1.0!)
    bool workshopEnabled = false;
    std::array<float, 8> workshopParams{};
    std::array<float, 12> workshopOrbAzOffsetDeg{};
    std::array<float, 12> workshopOrbElOffsetDeg{};
    std::array<float, 12> workshopOrbGainMul{
        1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f
    };

    // Developer Mode Prototype Lab (Headphones WideStage only;
    // SINGLE master DSP gate: devProtoEnabled == false -> literal 0.000e+00 bit-exact production parity!).
    bool  devProtoEnabled  = false; // Master A/B gate (false = production baseline, true = dev overrides active)
    bool  devUseDirect14   = true;  // true = 14ch full-res SADIE-II D1 KU100 Direct (bypasses OBR 3OA)
    int   devRoomTailMode  = 2;     // 0 = 纯干直达, 1 = 物理吸声室 (Miki 50mm + ISO 9613-1), 2 = 原版亮墙 (默认; 随 OBR 提亮同步干湿!)
    int   devAngleEqLoud   = 0;     // 0 = 关 (纯物理默认), 1 = 适中 50%, 2 = 全平 100% (BS.1770 per-angle; works on BOTH OBR & 14ch!)
    int   devAngleEqBright = 0;     // 0 = 关 (纯物理默认), 1 = 适中 50% (rear >90 deg 2.6 kHz Q=0.65 <= +3 dB; works on BOTH OBR & 14ch!)
    bool  devObrBright     = true;  // OBR v2 提亮 (Direct 5.5 kHz +1.5 dB Q=0.8 + Ambient 7.6 kHz +1.8 dB 干湿同步; OBR 与 14ch 均可独立开关!)
    float devHeightAmount  = 0.00f; // [0.0, 1.0] OBR 3OA rear elevation override (0.00 = pure horizontal factory; 0.20 = legacy 2.4 deg)
    float devDirLiftDb     = 0.0f;  // [0.0, 2.0] dB peripheral directional lift (0.0 dB factory default; 2.0 dB = legacy)
    float devGamma         = 0.50f; // [0.00, 1.50] center peel curve gamma override (default 0.50 = r^2)
    bool  devSoftGs        = true;  // C^1 smooth [0.05, 0.15] Gram-Schmidt orthogonal gate (true = factory default)
    bool  devAutoEqLoud    = true;  // Exact analytical ITU-R BS.1770 equal-loudness A/B trim (zero hardcoded constants!)
};

// Shared DSP + UI eligibility report for Developer Mode Prototype Lab (single source of truth!).
enum class DevProtoReason : int {
    ActiveDirect14 = 0,     // Full 14ch Direct KU100 (+ optional PureTail + Upmix knobs) active
    ActiveUpmixOnly = 1,    // Upmix knobs active on OBR 3OA / 7.1 / AdjustableRoom (Direct14 bypassed)
    InactiveNoSink = 2,     // Virtual audio sink not installed
    InactiveOff = 3,        // Spatial audio bypassed/off
    InactiveHt = 4,         // Physical 5.1/7.1 Home Theater output
    InactiveNative = 5,     // Native 5.1/7.1 surround stream bypasses stereo upmix
    InactiveWorkshop = 6,   // Spatial Workshop uses independent script pipeline
    InactiveEngine = 7,     // VirtualStereo20 / non-WideStage mode
    InactiveDiscrete = 8,   // Non-default Discrete 7.1 pinna direct path
};

struct DevProtoEligibility {
    bool upmixEligible = false;     // Can apply devDirLiftDb / devGamma / devSoftGs / devHeightAmount
    bool direct14Eligible = false;  // Can bypass OBR 3OA with 14ch KU100 D1 Direct
    bool obrFlatEligible = false;   // Can toggle OBR v2 brightening OFF via exact algebraic inverse on OBR 3OA/7.1
    bool angleCalEligible = false;  // Can apply devAngleEqLoud / devAngleEqBright (BOTH native OBR & 14ch!)
    bool direct14Active = false;    // devProtoEnabled && devUseDirect14 && direct14Eligible
    bool roomTailActive = false;    // direct14Active && Ambient && devRoomTailMode > 0
    bool angleCalActive = false;    // upmixActive && angleCalEligible && (devAngleEqLoud > 0 || devAngleEqBright > 0)
    bool upmixActive = false;       // devProtoEnabled && upmixEligible
    DevProtoReason reason = DevProtoReason::InactiveOff;
    const char* direct14SkipReason = ""; // Non-empty when upmixEligible && devUseDirect14 && !direct14Eligible
};

inline DevProtoEligibility evaluateDevProtoEligibility(const SpatialParams& p,
                                                       bool isNativeSurround,
                                                       bool hasVirtualSink = true) noexcept {
    DevProtoEligibility e{};
    if (!hasVirtualSink) {
        e.reason = DevProtoReason::InactiveNoSink;
        return e;
    }
    if (p.bypassAllEffects || !p.spatialEnabled) {
        e.reason = DevProtoReason::InactiveOff;
        return e;
    }
    if (p.outputTarget != OutputTarget::Headphones) {
        e.reason = DevProtoReason::InactiveHt;
        return e;
    }
    if (p.workshopEnabled) {
        e.reason = DevProtoReason::InactiveWorkshop;
        return e;
    }
    if (isNativeSurround) {
        e.reason = DevProtoReason::InactiveNative;
        return e;
    }
    if (p.engineMode != EngineMode::WideStage3OA && p.engineMode != EngineMode::WideStage71OBR) {
        e.reason = DevProtoReason::InactiveEngine;
        return e;
    }
    const int earId = std::clamp(p.pinnaProfileId, 0, 4);
    const bool nonDefaultDiscreteDirect =
        (earId != 0) && (p.engineMode != EngineMode::WideStage3OA) &&
        (p.roomProfile == RoomProfile::Direct && !p.pinnaEarlyRefEnabled);
    if (nonDefaultDiscreteDirect) {
        e.reason = DevProtoReason::InactiveDiscrete;
        return e;
    }

    e.upmixEligible = true;
    const bool nativeObrRoom = (earId == 0) &&
                               isNativeObrRoomPath(p.virtualRoom, p.roomProfile, p.listeningDistanceM);
    e.obrFlatEligible = nativeObrRoom &&
                        (p.roomProfile == RoomProfile::Ambient || p.roomProfile == RoomProfile::Direct);
    if (p.engineMode != EngineMode::WideStage3OA) {
        e.direct14SkipReason = "仅「虚拟全景声」支持 14ch 直达（当前为虚拟 7.1，仅 Upmix 与 OBR 校准生效）";
    } else if (earId != 0) {
        e.direct14SkipReason = "仅默认 KU100 耳模支持 14ch 原型（当前耳模仅 Upmix 参数生效）";
    } else if (p.roomProfile == RoomProfile::Reverberant) {
        e.direct14SkipReason = "混响大厅暂未接入 14ch 直达（OBR 角度校准与 Upmix 参数仍生效）";
    } else if (!isNativeObrRoomPath(p.virtualRoom, p.roomProfile, p.listeningDistanceM)) {
        e.direct14SkipReason = "仅标准听音室(1.5m)与干室支持 14ch 直达（影院/非1.5m 仅 Upmix 参数生效）";
    } else {
        e.direct14Eligible = true;
    }
    e.angleCalEligible = e.direct14Eligible || nativeObrRoom;

    e.upmixActive = p.devProtoEnabled && e.upmixEligible;
    e.direct14Active = p.devProtoEnabled && p.devUseDirect14 && e.direct14Eligible;
    e.roomTailActive = e.direct14Active && (p.roomProfile == RoomProfile::Ambient) &&
                       (std::clamp(p.devRoomTailMode, 0, 2) > 0);
    e.angleCalActive = e.upmixActive && e.angleCalEligible &&
                       (std::clamp(p.devAngleEqLoud, 0, 2) > 0 || std::clamp(p.devAngleEqBright, 0, 1) > 0);
    e.reason = (p.devUseDirect14 && e.direct14Eligible) ? DevProtoReason::ActiveDirect14
                                                        : DevProtoReason::ActiveUpmixOnly;
    return e;
}

static constexpr int kRadarSectors = 32;  // 32 angular sectors around 360 deg (11.25 deg/sector, 0 = front, CCW)

struct SpatialMeters {
    std::atomic<float> inPeakL{0.0f};
    std::atomic<float> inPeakR{0.0f};
    std::atomic<float> outPeakL{0.0f};
    std::atomic<float> outPeakR{0.0f};
    std::atomic<float> inRmsDb{-96.0f};
    std::atomic<float> outRmsDb{-96.0f};
    std::atomic<float> levelerGainDb{0.0f};
    std::atomic<float> limiterGrDb{0.0f};
    std::atomic<float> eqAutoPreampDb{0.0f};
    std::atomic<float> hpCalAutoPreampDb{0.0f};
    std::atomic<float> flavorAutoPreampDb{0.0f};
    std::atomic<float> personalPreampDb{0.0f};
    std::atomic<float> dspCpuPct{0.0f};
    std::atomic<int> activeNativeSurround{0};  // 0 = Stereo Upmix, 1 = Native 5.1/7.1
    std::atomic<int> activePinnaDiscrete{0};   // 1 when Discrete 14ch convolver is rendering
    std::atomic<int> activeCustom3OA{0};       // 1 when Custom .sofa 3OA MagLS decoder is rendering
    std::atomic<int> workshopActive{0};        // 1 when Spatial Workshop is actively rendering
    std::atomic<int> feedbackTripped{0};
    std::atomic<int> algoLatencySamples{0};
    std::atomic<float> radarSector[kRadarSectors]{};
};

}  // namespace spatial
