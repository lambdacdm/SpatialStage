#pragma once

#include <array>
#include <cstdint>
#include <vector>

#include "dsp/fft_wrapper.h"
#include "dsp/ku100_d1_direct_asset.h"
#include "dsp/obr_pool.h"
#include "dsp/spatial_types.h"
#include "dsp/upmixer_widestage_3oa_kernels.h"

namespace spatial {

struct DevDirect14Metrics {
    int sampleRate = 48000;
    int activeParts = 2;
    int peakDelaySamples = 104;
    int lowFreqDelaySamples = 80;
    float frontalLowFreqGain = 0.60f;
    float optimalSideDeg = 75.0f;
    float slotLoudnessTrimDb = 0.0f; // Static diffuse-field loudness compensation vs OBR Ambient Baseline
    uint32_t slotGen = 0;
};

// Zero-RT-Allocation, Multi-Sample-Rate (44.1-192 kHz) 14-Channel Full-Resolution Direct HRIR Convolver
// for Developer Mode Prototype Lab (Official University of York Zenodo SADIE-II Subject D1 Neumann KU100,
// full 3D spherical Voronoi DF-EQ, ITD-decoupled fractional-delay interpolation).
//
// First-Principles Architecture:
//  - Lazily allocated off-RT ONLY when Developer Prototype is requested (0 bytes RAM on production boot).
//  - Prepare-time resamples all 37 half-ring angles (0..180 deg, 5 deg step) x 4 variants using the EXACT
//    same `obr::Resampler` (no leading-silence strip -> 0-sample delay seam with OBR PureTail & Baseline!).
//  - Stores onset-aligned near-ear & ITD-factored far-ear 2048-pt spectra: live angle synthesis linearly
//    interpolates aligned magnitude/phase + physical ITD independently, then restores exact analytical
//    all-pass delay e^{-j*2*pi*f*(tau(theta) - kFarPrePadSec)} -> ZERO comb-filtering at arbitrary angles
//    (e.g. 72.5 deg / 112.5 deg), 0 RT heap allocations, 0 extra playback CPU, and 10 ms raised-cosine xfade!
//  - Supplies diagonal-normalized 7x7 BS.1770 binaural correlation Gram `Sn3dGramSym19` straight into
//    WideStage3OAUpmixer AND exact analytical BS.1770 equal-loudness auto-trim (zero hardcoded fit constants!).
class DevDirect14Renderer {
public:
    static constexpr int kNumStreams   = 7;    // 0:C, 1:+mid, 2:-mid, 3:+side, 4:-side, 5:+rear, 6:-rear
    static constexpr int kBlockSize    = 256;
    static constexpr int kFftSize      = 512;
    static constexpr int kBuildFftSize = 2048; // Covers full 320-tap @ 48k + max ITD up to 192 kHz with >480-sample guard!
    static constexpr int kMaxParts     = 8;    // 8 * 256 = 2048 taps
    static constexpr int kNumAngles    = ku100_d1_asset::kNumAngles; // 37 (0..180 deg, 5 deg step)
    static constexpr int kNumVariants  = 4;    // (obrBright 0/1) * 2 + (angleEqBright 0/1)
    static constexpr int kNumSlots     = 2;    // RT-owned ping-pong crossfade slots (zero cross-thread race!)

    DevDirect14Renderer() = default;
    ~DevDirect14Renderer() = default;

    DevDirect14Renderer(const DevDirect14Renderer&) = delete;
    DevDirect14Renderer& operator=(const DevDirect14Renderer&) = delete;

    // Off-RT initialization (called lazily once per sampleRate).
    bool prepare(int sampleRate);
    bool isReady() const noexcept { return prepared_; }

    // RT-safe: clears FDL & crossfade histories (0 allocs).
    void resetRtState() noexcept;

    // RT-safe: O(1) silence auto-sleep ticker (zeroes stale fade if active, preserves FDL zero state).
    void advanceSilentBlockRt() noexcept;

    // RT-safe, 0-alloc (~25 us only on parameter change; 0 us steady-state):
    // ensures active slot matches (stretchMaxDeg, leakCenter, angleEqLoud, angleEqBright, obrBright).
    // Triggers 10 ms raised-cosine crossfade if any parameter changed.
    void syncConfigRt(float stretchMaxDeg, float leakCenter,
                      int angleEqLoud, int angleEqBright,
                      bool obrBright = true) noexcept;

    // RT-safe: process 7 planar time-domain FP12 streams (length = 256) into stereo outL/outR.
    void processBlockRt(const float* const* inStreams7, float* outL, float* outR) noexcept;

    // Exact analytical first-principles ITU-R BS.1770 equal-loudness auto-trim (dB) comparing Baseline OBR
    // against Prototype (either 14ch Direct + active PureTail, or OBR-only Upmix mode) across a parameter-free
    // canonical stereo acoustic test ensemble (zero hardcoded curve-fit dB constants!).
    static double computeAnalyticalAutoEqDbRt(const ObrAnalyticLoudRef& obrRef,
                                              const RoomHrirCal& obrRoomCal,
                                              RoomProfile roomProfile,
                                              bool useDevDirect14,
                                              int devRoomTailMode,
                                              bool devObrBright,
                                              float stretchMaxDeg,
                                              float leakCenter,
                                              float devDirLiftDb,
                                              float devGamma,
                                              const DevDirect14Renderer* dev14,
                                              float devHeightAmount = 0.00f,
                                              bool devSoftGs = true,
                                              const float* obrStreamGain7 = nullptr,
                                              float obrRearBrightAlpha = 0.0f) noexcept;

    const DevDirect14Metrics& metricsRt() const noexcept { return metrics_; }
    const Sn3dGramSym19& binauralCorrGram19Rt() const noexcept { return activeGram19_; }
    const std::array<float, kNumStreams>& activeStreamGainsRt() const noexcept { return activeStreamGains_; }
    bool isFadingRt() const noexcept { return fadeRemaining_ > 0; }
    float optimalSideDeg() const noexcept { return optimalSideDeg_; }

private:
    struct KernelSlot {
        int activeParts = 2;
        // [stream 0..6][part 0..kMaxParts-1][kFftSize]
        AlignedFloatBuf specL;
        AlignedFloatBuf specR;
    };

    void buildSlotFromPreFftRt(int slotIdx, float stretchMaxDeg, float leakCenter,
                               int angleEqLoud, int angleEqBright, bool obrBright) noexcept;
    void synthesizeOrderedAngleRt(int varIdx, float absDeg, float scale,
                                  float* dstNearOrd, float* dstFarRestoredOrd,
                                  bool accumulate) const noexcept;
    void commitOrderedPairToSlotRt(const float* ordNear, const float* ordFar,
                                   float* dstL, float* dstR,
                                   float* dstMirrorL, float* dstMirrorR) noexcept;
    float evalAngleCorrRt(float degA, bool rightA, float degB, bool rightB) const noexcept;
    double evalAbsBs1770ERt(int varIdx, float absDeg) const noexcept;

    bool prepared_ = false;
    int sampleRate_ = 48000;
    int activeParts_ = 2;
    float optimalSideDeg_ = 65.0f;

    RealFFT fft_;
    RealFFT buildFft_; // 2048-pt ordered FFT for ITD-decoupled fractional-delay slot synthesis (0 RT allocs!)

    // Pre-FFT'd 2048-pt ordered spectra for 37 half-ring angles (0..180 deg, 5 deg step) x 4 variants:
    //   varIdx = (obrBright ? 2 : 0) + (angleEqBright ? 1 : 0)
    // Layout: [varIdx * kNumAngles + angleIdx][kBuildFftSize]
    //   preOrdNear_       = near-ear onset-aligned spectrum
    //   preOrdFarAligned_ = far-ear ITD-factored (+kFarPrePadSec) onset-aligned spectrum
    AlignedFloatBuf preOrdNear_;
    AlignedFloatBuf preOrdFarAligned_;

    // Exact 48 kHz ITU-R BS.1770-4 * IEC 60268-1 music-weighted binaural energy per [varIdx][angleIdx]
    // and relative dB vs each variant's own 0 deg reference
    std::array<std::array<double, kNumAngles>, kNumVariants> absBs1770E_{};
    std::array<std::array<float, kNumAngles>, kNumVariants> relLoudDb_{};

    // Precomputed BS.1770 binaural correlation tables (diagonal-normalized, with true restored physical ITD!):
    //   sameHemCorr_[a][b] = Re<H_a(+degA), H_b(+degB)> / sqrt(E_a * E_b)
    //   oppHemCorr_[a][b]  = Re<H_a(+degA), H_b(-degB)> / sqrt(E_a * E_b)
    std::array<std::array<float, kNumAngles>, kNumAngles> sameHemCorr_{};
    std::array<std::array<float, kNumAngles>, kNumAngles> oppHemCorr_{};

    // Ping-pong RT slots + FDL state (all allocated in prepare(), 0 RT allocs)
    KernelSlot slots_[kNumSlots];
    int curSlot_ = 0;
    int prevSlot_ = 0;
    int fadeTotal_ = 480;
    int fadeRemaining_ = 0;

    // Config cache key & active slot metadata (used by analytical equal-loudness evaluator)
    bool keyValid_ = false;
    float keyStretch_ = -1.0f;
    float keyLeak_ = -1.0f;
    int keyEqLoud_ = -1;
    int keyEqBright_ = -1;
    int keyObrBright_ = -1;
    int activeVarIdx_ = 2;
    float activeMidDeg_ = 65.0f;
    float activeSideDeg_ = 90.0f;
    float activeRearDeg_ = 135.0f;
    float activeLeak_ = 0.0f;

    // FDL ring buffers: [stream 0..6][part 0..kMaxParts-1][kFftSize]
    AlignedFloatBuf prevIn_;   // [kNumStreams * kBlockSize] overlap-save history
    AlignedFloatBuf fdl_;      // [kNumStreams * kMaxParts * kFftSize]
    int fdlHead_ = 0;

    // Scratch aligned buffers for RT processBlock & ITD-decoupled slot synthesis (0 RT allocs!)
    AlignedFloatBuf fftTimeBuf_;
    AlignedFloatBuf buildSpecN_, buildSpecF_;
    AlignedFloatBuf buildTimeN_, buildTimeF_;
    AlignedFloatBuf accCurL_, accCurR_;
    AlignedFloatBuf accPrevL_, accPrevR_;
    AlignedFloatBuf outCurL_, outCurR_;
    AlignedFloatBuf outPrevL_, outPrevR_;

    DevDirect14Metrics metrics_{};
    Sn3dGramSym19 activeGram19_{};
    std::array<float, kNumStreams> activeStreamGains_{ 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f };
};

}  // namespace spatial
