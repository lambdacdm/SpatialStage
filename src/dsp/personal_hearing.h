#pragma once

#include <array>
#include <atomic>
#include <cstdint>
#include <string>

#include "dsp/spatial_types.h"

namespace spatial {

static constexpr int kHearingBands = 6;
static constexpr float kHearingFreqsHz[kHearingBands] = {
    250.0f, 500.0f, 1000.0f, 2000.0f, 4000.0f, 8000.0f
};
// ISO 226 normal-hearing diffuse-field relative threshold baseline (dB relative to 1 kHz)
// Red Team #2 [CRITICAL-3]: subtracting this prevents healthy 20yo ears from scoring ~70 or adding mud/hiss!
static constexpr float kHearingIso226RefDb[kHearingBands] = {
    +8.0f, +3.0f, 0.0f, -3.5f, -5.0f, +4.5f
};
// Per-frequency hard safety ceiling (dBFS) during hearing test (even -18 dBFS sine peak = -21 dBFS RMS,
// still 2 dB softer than -19 LUFS Step 0 chord -> zero risk of ear blast while giving clear familiarization!)
static constexpr float kHearingCeilingDbfs[kHearingBands] = {
    -14.0f, -14.0f, -18.0f, -18.0f, -18.0f, -14.0f
};
// Exact 5 dB lattice floor: 16 dB headroom below healthy 0 dB HL after -19 LUFS calibration!
static constexpr float kHearingFloorDbfs = -95.0f;
// ISO 8253-1 / ANSI S3.21 / ASHA / BSA clinical testing sequence: 1k -> 2k -> 4k -> 8k -> 500 -> 250 Hz
static constexpr int kHearingClinicalOrder[kHearingBands] = { 2, 3, 4, 5, 1, 0 };

// Center-imaging 1/3-octave correlated pink-noise frequencies (Step 3)
static constexpr int kCenterAlignBands = 3;
static constexpr float kCenterAlignFreqsHz[kCenterAlignBands] = {
    500.0f, 2000.0f, 6000.0f
};

enum class HearingScoreValidity : int {
    Unmeasured = 0,
    Valid = 1,
    InvalidUntuned = 2,    // All sliders left near floor -> refuse fake "100 金耳朵"
    InvalidLowVolume = 3   // >= 4 points hit ceiling -> volume too low / noisy room
};

struct HearingScoreResult {
    HearingScoreValidity validity = HearingScoreValidity::Unmeasured;
    int score = 0;                // Clamped [45..100] when Valid
    int symmetryPct = 100;        // 0..100 L/R symmetry sub-score
    int hfClarityPct = 100;       // 0..100 high-frequency extension sub-score (4k/8k vs speech PTA)
    int vocalMidPct = 100;        // 0..100 speech-band (500/1k/2k) smoothness & cookie-bite guard
    int flatnessPct = 100;        // 0..100 full-band spectral smoothness vs ISO 226
    const char* rankTitle = "尚未校准";
    const char* comment = "完成 1 分钟听音测试，获取你的专属左右耳补偿曲线与听觉评分。";
    std::string vocalBiasHint;    // E.g. "检测到主唱易偏左，已为你自动拉回正中"
};

// Pure-math ISO 226 baseline-subtracted, recruitment-safe half-gain mapping:
//   - Common tilt: 0.40 * C
//   - L/R asymmetry: 0.50 * D (or anchored by Step 3 suprathreshold center-imaging balance!)
//   - Zero-mean centered across all 12 points and hard-clamped to [-6.0, +6.0] dB
void computeHearingCompensation(const float rawThreshLDbfs[kHearingBands],
                                const float rawThreshRDbfs[kHearingBands],
                                bool hasCenterAlign,
                                const float centerBalanceDb[kCenterAlignBands],
                                float outCompLDb[kHearingBands],
                                float outCompRDb[kHearingBands]) noexcept;

// Pure-math NaN-safe relative hearing sensitivity & balance scorer (Red Team #2 [CRITICAL-4]).
HearingScoreResult computeHearingScore(const float rawThreshLDbfs[kHearingBands],
                                       const float rawThreshRDbfs[kHearingBands],
                                       bool hasMeasurement) noexcept;

// Single stereo-linked dual-bank 6-band L/R independent TPT SVF Equalizer (Red Team #1 [C7] & #2 [CRITICAL-1]):
//  - Fixed Q = 1.20 (no asymmetric high-Q interaural phase smear!)
//  - ONE shared stereo preamp computed from joint BS.1770-4 binaural energy & worst-ear peak ceiling
//    (preserves exact L/R audiometric balance with 0 dB clipping & 0 stereo-limiter pumping!)
//  - 10 ms clickless crossfade + bit-exact 0.000e+00 zero-CPU bypass when OFF
class PersonalHearingEq {
public:
    void prepare(double sampleRate) noexcept;
    void reset() noexcept;

    // Update coefficients & shared preamp from SpatialParams (zero RT heap allocations!).
    void update(bool enabled, float strength, bool abBypass,
                const float leftDb[kHearingBands],
                const float rightDb[kHearingBands],
                float balanceDb, uint32_t epoch) noexcept;

    // Process stereo planar buffers in-place (zero RT allocations).
    void processStereo(float* outL, float* outR, int numSamples) noexcept;

    // Evaluate analytical L/R curve magnitude (dB, including strength scaling & optional balance offset) for UI plot.
    static float evalCurveDb(const float earDb[kHearingBands], float strength,
                             float freqHz, double sampleRate = 48000.0,
                             float balanceOffsetDb = 0.0f) noexcept;

    float lastSharedPreampDb() const noexcept { return sharedPreampDb_; }
    bool isBitExactBypassed() const noexcept { return !effectiveOn_ && wetMix_ <= 0.0f; }

private:
    struct EarSvf {
        bool active = false;
        double a1 = 0.0, a2 = 0.0, a3 = 0.0;
        double m0 = 1.0, m1 = 0.0, m2 = 0.0;
        double ic1 = 0.0, ic2 = 0.0;
        void resetState() noexcept { ic1 = ic2 = 0.0; }
    };

    struct Bank {
        std::array<EarSvf, kHearingBands> secL{};
        std::array<EarSvf, kHearingBands> secR{};
        float leftGain = 1.0f;
        float rightGain = 1.0f;
        float sharedPreampDb = 0.0f;
        bool anyActive = false;

        void resetStates() noexcept {
            for (auto& s : secL) s.resetState();
            for (auto& s : secR) s.resetState();
        }
    };

    void buildBank(Bank& b, const float leftDb[kHearingBands],
                   const float rightDb[kHearingBands], float strength, float balanceDb) const noexcept;
    static void makePeakingSvf(EarSvf& s, float freqHz, float gainDb, double sampleRate) noexcept;
    static void runBank(Bank& b, float* outL, float* outR, int numSamples) noexcept;

    double sampleRate_ = 48000.0;
    int fadeTotal_ = 480;
    Bank banks_[2]{};
    int activeBank_ = 0;
    int swapFade_ = 0;
    float wetMix_ = 0.0f;
    bool effectiveOn_ = false;
    bool lastEffectiveOn_ = false;
    float sharedPreampDb_ = 0.0f;
    uint64_t lastHash_ = 0;
    bool hashValid_ = false;
    uint32_t lastEpoch_ = 0;

    std::array<float, 256> tmpL_{};
    std::array<float, 256> tmpR_{};
    std::array<float, 256> altL_{};
    std::array<float, 256> altR_{};
};

// Lock-free, auto-expiring RT Hearing Test Signal Generator (Red Team #2 [CRITICAL-2 & CRITICAL-3]):
//  - Lives strictly in atomic state on SpatialEngine (NEVER in SpatialParams, NEVER serialized to config.ini!)
//  - Auto-expiring `leaseBlocks` watchdog (~45 blocks = 240 ms): if UI closes, minimizes, suspends, or crashes,
//    RT automatically fades out tone in 20 ms and smoothly restores program audio!
//  - Supports:
//      Mode 1 (Step 0): Safe -36 dBFS band-limited pink reference noise (both ears)
//      Mode 2 (Steps 1-2): ISO 8253-1 pulsed FM warble tone (±5% FM @ 5 Hz, 350 ms ON / 200 ms OFF, 20 ms cosine ramp)
//      Mode 3 (Step 3): 1/3-octave correlated band-passed pink noise (500/2k/6k Hz) with L/R balance slider
enum class HearingTestMode : int {
    Off = 0,
    ReferenceNoise = 1,
    PulsedWarble = 2,
    CenterNoise = 3,
    SilentHold = 4,      // Mutes program audio cleanly during randomized silent ISI between staircase bursts!
    AuditionPreview = 5  // Built-in gentle harmonic acoustic loop routed THROUGH PersonalHearingEq for live A/B!
};

enum class HearingTestRouteState : int {
    None = 0,
    AuditionPreview = 1,
    Clinical = 2
};

class HearingTestGenerator {
public:
    void prepare(int sampleRate) noexcept;
    void reset() noexcept;

    // UI thread calls each frame while wizard modal or preview is active (refreshes 240 ms RT lease!).
    void keepAlive(HearingTestMode mode, int earMask, float freqHz,
                   float levelDbfs, float balanceDb) noexcept;

    // Safe to call from UI thread OR RT thread (atomic-only -> zero SPSC data race!).
    void stopImmediate() noexcept;

    bool isActive() const noexcept { return active_.load(std::memory_order_relaxed); }
    // RT-only query: pins routing side cleanly throughout 20 ms fadeout (zero mid-fade EQ teleport!).
    bool isAuditionPreview() const noexcept;
    // RT-only query: pins active stimulus route (None / AuditionPreview / Clinical) until full 20 ms fadeout completes.
    HearingTestRouteState activeRouteStateRt() const noexcept;

    // RT audio thread: smoothly fades program audio out (20 ms) while generating calibrated test stimulus,
    // and smoothly restores program audio (20 ms) once stopped or lease expires. Zero allocations!
    void processStereo(float* outL, float* outR, int numSamples, bool allowOutput) noexcept;

private:
    struct ControlCmd {
        HearingTestMode mode = HearingTestMode::Off;
        int earMask = 3;
        float freqHz = 1000.0f;
        float levelDbfs = -60.0f;
        float balanceDb = 0.0f;
    };

    float nextWhite() noexcept;
    float nextPink() noexcept;
    float nextChordSample(double sr) noexcept;
    void updateBandpass(float freqHz) noexcept;

    int sampleRate_ = 48000;
    int rampSamples_ = 960;      // 20 ms @ 48 kHz
    int stimRampSamples_ = 720;  // 15 ms clickless mode transition ramp @ 48 kHz
    std::atomic<int> leaseInitBlocks_{45}; // Scaled in prepare() to keep 240 ms across 48/96/192 kHz!

    // Lock-free SPSC UI -> RT command snapshot (zero torn reads across mode switches!)
    TripleBuffer<ControlCmd> cmdBuf_{};
    std::atomic<int> pendingMode_{0};
    std::atomic<int> leaseBlocks_{0};
    std::atomic<bool> stopFlag_{true};
    std::atomic<bool> active_{false};

    // RT-only synthesis & clickless transition state
    HearingTestMode activeMode_ = HearingTestMode::Off;
    int activeEarMask_ = 3;
    float activeFreq_ = 1000.0f;
    float programGain_ = 1.0f;
    float toneEnv_ = 0.0f;
    float stimEnv_ = 0.0f;
    float smoothAmp_ = 0.0f;
    float smoothBalL_ = 1.0f;
    float smoothBalR_ = 1.0f;
    double carrierPhase_ = 0.0;
    double fmPhase_ = 0.0;
    double prevPh1_ = 0.0, prevPh2_ = 0.0, prevPh3_ = 0.0, prevPh4_ = 0.0;
    double prevBeatSec_ = 0.0;
    int pulseSample_ = 0;
    int pulsesCompleted_ = 0;
    uint32_t rng_ = 0xA341316Cu;
    float pkB0_ = 0.0f, pkB1_ = 0.0f, pkB2_ = 0.0f, pkB3_ = 0.0f, pkB4_ = 0.0f, pkB5_ = 0.0f, pkB6_ = 0.0f;

    // 2nd-order SVF bandpass for 1/3-oct Step-3 correlated pink noise (Q = 4.32)
    float lastBpFreq_ = 0.0f;
    double bpA1_ = 0.0, bpA2_ = 0.0, bpA3_ = 0.0, bpK_ = 0.2315;
    double bpIc1_ = 0.0, bpIc2_ = 0.0;
};

// Pure-C++ Clinical ISO 8253-1 / ANSI S3.21 / BSA Modified Hughson-Westlake Automated Staircase:
//  - Randomized silent ISI [1.15 .. 2.55 s] prevents rhythm-guessing
//  - IEC 60645-1 exact 3-pulse burst (1.03 s inside RT, 1.12 s UI window) + 0.90 s grace window
//  - Initial rapid ascent (+10 dB) before first hit; thereafter -10 dB down / +5 dB up
//  - True >= 50% ascending lock (2/2 or 2/3 ascending hits at same 5 dB bucket) + 12-trial cap
//  - Early-RT (<120 ms) & silent-ISI false-alarm rejection
enum class StaircasePhase : int {
    Idle = 0,
    WaitingRandom = 1,
    PlayingBurst = 2,
    ResponseGrace = 3,
    BandLocked = 4
};

class HughsonWestlakeStaircase {
public:
    // Optional `startLevelDb` (> -900) lets UI anchor each ear/band to adjacent measured thresholds!
    void startBand(int bandIdx, uint32_t seed = 0x9E3779B9u, float startLevelDb = -1000.0f) noexcept;
    // Advance staircase by `dtSec`; returns true on the exact tick a band finishes locking its threshold!
    bool tick(float dtSec) noexcept;
    // Call when user presses Space or clicks the listening pad.
    // Returns +1 if valid hit, 0 if ignored, -1 if false alarm (silent ISI or <120 ms human-impossible RT)!
    int onUserHeard() noexcept;

    StaircasePhase phase() const noexcept { return phase_; }
    float currentLevelDbfs() const noexcept { return curDb_; }
    float lockedThresholdDbfs() const noexcept { return lockedDb_; }
    int bandIndex() const noexcept { return bandIdx_; }
    int trialCount() const noexcept { return trials_; }
    int falseAlarmCount() const noexcept { return falseAlarms_; }
    bool isStimulusSounding() const noexcept { return phase_ == StaircasePhase::PlayingBurst; }
    float falseAlarmFlashSec() const noexcept { return falseAlarmFlashSec_; }
    float hitFlashSec() const noexcept { return hitFlashSec_; }

private:
    float nextRandomWaitSec() noexcept;
    void finishTrial(bool heard) noexcept;
    float resolveCapFallbackDb() const noexcept;
    int dbBucket(float db) const noexcept;
    static float bucketToDb(int b) noexcept;

    int bandIdx_ = 0;
    float ceilingDb_ = -18.0f;
    StaircasePhase phase_ = StaircasePhase::Idle;
    float curDb_ = -45.0f;
    float lockedDb_ = -60.0f;
    float phaseTimerSec_ = 0.0f;
    float phaseDurSec_ = 1.6f;
    bool hasFirstHit_ = false;
    bool lastWasAscending_ = false;
    bool heardThisTrial_ = false;
    bool hasHit_ = false;
    bool hasMiss_ = false;
    float lastHitDb_ = -45.0f;
    float lastMissDb_ = -65.0f;
    int trials_ = 0;
    int ceilingMisses_ = 0;
    int floorHits_ = 0;
    int falseAlarms_ = 0;
    float falseAlarmFlashSec_ = 0.0f;
    float hitFlashSec_ = 0.0f;
    uint32_t rng_ = 0x12345678u;
    std::array<uint8_t, 24> ascHits_{}; // 5 dB buckets covering -100 .. +15 dBFS
    std::array<uint8_t, 24> ascPres_{}; // Total ascending presentations per bucket (hits + misses)
};

}  // namespace spatial
