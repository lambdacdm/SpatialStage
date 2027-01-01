#pragma once

#include <array>
#include <cstdint>
#include <vector>

#include "dsp/fft_wrapper.h"
#include "dsp/spatial_types.h"
#include "dsp/upmixer_widestage_3oa_kernels.h"

namespace spatial {

class Obr3OAPool;

// FP12 First-Principles Phase-Intact 3OA / 7.1 Stereo Upmixer (7-Stream Stationary Basis).
//
// Ultra-clean 3-layer separation (zero Löwdin cross-bleed, zero ERB blur, zero W_DF treble darkening):
//   Layer 1 (Phase-Intact & Gram-Schmidt Orthogonal Decomposition):
//     1. 2x zero-padded symmetric Hann x Hann WOLA (16x OLA Music 20ms / 8x OLA Video 9.3ms / HighRes 40ms).
//     2. Per-bin 50 ms temporal covariance EMA -> positive coherence MSC_+, balance uBar, and
//        Wiener/Gram-Schmidt orthogonal projection beta_L = clamp(S_LR / S_RR, 0, 1) (zero ERB smearing).
//     3. Anti-phase-guarded center extraction C_0 = min(|L|,|R|)*(1-(1-cosPhi)^2)*unit(L+R);
//        symmetric diffuse keeps pure L/R, while unilateral excess uses L_perp = L - beta_L*R
//        (bit-exact to pure L/R on every single panned source, cancels centered vocal/dialogue from
//        lateral/rear streams during simultaneous dual-source overlap!).
//     4. Rear-arc-gated zero-magic-number quadratic center peeling:
//        strip = c0 * min(1, delta/c0)^(1+2*gamma) * tRear (default gamma=0.50 -> exact delta^2/c0 at 135 deg).
//   Layer 2 (Continuous 3-Anchor Spherical Projection + Exact 7x7 SN3D Gram Conservation):
//     - Continuous 30..90..135 deg anchor geometry:
//         Headphones   : (30,30,30) -> (30, autoSide, autoSide) -> (autoSide, 90, 135)
//         Home Theater : (30, min(st,90), max(st,side))
//     - Exact Pythagorean 3-anchor unilateral sweep (Mid->Side at 90 deg, Side->Rear at 135 deg) +
//       50/50 constant-power dual-anchor diffuse fill (eliminates 1333 Hz single-angle dip) +
//       exact full-3D 7x7 SN3D Gram conservation with anti-phase guard max(0, reLR) + 3 ms real-gain EMA.
//   Layer 3 (Renderer Physical Boundary):
//     - Headphones: KU100 autoSideDeg (~58 deg), pure first-principles 0 dB lift, SoftGS ON, 0 deg horizon.
//     - Home Theater: physical ITU 5.1/7.1 angles (30/90/135 deg), dirLift = 1.0, elevation = 0 deg.
class WideStage3OAUpmixer {
public:
    static constexpr int kNumSH = 16;

    void prepare(double sampleRate, LatencyMode mode, int maxBlockSize = 256);
    void setRoomCalibrations(const Obr3OAPool& pool);
    void reset() noexcept;

    int latencySamples() const noexcept { return algoLatency_; }
    int anaSize() const noexcept { return anaSize_; }
    LatencyMode latencyMode() const noexcept { return latencyMode_; }
    bool isSettledRt() const noexcept { return tdWeightsInited_ && lastBlockSettled_; }
    bool isUsingAvx2() const noexcept { return useAvx2_; }
    void disableAvx2ForTest() noexcept { useAvx2_ = false; }
    // O(1) lockstep ring & radar-decay ticker during tray-idle silence auto-sleep.
    // NEVER resets cov*/gSm_/initedMask_ -> guarantees literal 0.000e+00 wakeup parity!
    void advanceSilentBlockRt(int numSamples, float* radarOut = nullptr) noexcept;

    // Mode 1: Direct 3OA continuous sphere output (outAmbientSH[16] + outDirectSH[16]).
    // Set applyObrEq=false when feeding physical Home Theater 5.1/7.1 speakers (no KU100 HRIR).
    // dirLowCal & dirVocalExtra calibrate Direct center loudness to the active OBR room (1.0f for Direct/HT).
    // Optional Dev Prototype extensions (nullptr / 0.0f on production path -> zero overhead, 0.000e+00 parity!):
    //   outStreams7: if non-null, writes the 7 exact time-domain FP12 streams for 14ch Direct HRIR rendering.
    //   customGram19: if non-null, overrides 3OA SN3D Gram with diagonal-normalized binaural correlation Gram.
    //   autoSideOverrideDeg: if >0, overrides KU100 lateral anchor (e.g. 75 deg for full-res D1) & flat horizon el=0.
    void process(const float* inL, const float* inR,
                 float* const* outAmbientSH, float* const* outDirectSH,
                 int numSamples, const SpatialParams& params,
                 float* radarOut = nullptr,
                 bool applyObrEq = true,
                 float dirLowCal = 1.0f,
                 float dirVocalExtra = 1.0f,
                 float* const* outStreams7 = nullptr,
                 const Sn3dGramSym19* customGram19 = nullptr,
                 float autoSideOverrideDeg = 0.0f,
                 const float* streamShGain7 = nullptr,
                 float rearBrightDb = 0.0f) noexcept;

    // Mode 2: Discrete Windows 7.1 speaker output {FL, FR, C, LFE(0), RL, RR, SL, SR}
    // ready for exact OBR 7.1 binaural rendering or 7.1 speaker output.
    void processToWin71(const float* inL, const float* inR,
                        float* const* outWin8, int numSamples,
                        const SpatialParams& params,
                        float* radarOut = nullptr,
                        bool applyObrEq = true,
                        const float* streamShGain7 = nullptr,
                        float rearBrightDb = 0.0f) noexcept;

    // Exact horizontal (el=0) 3OA ACN/SN3D weights (matches obr::AmbisonicEncoder bit-for-bit).
    static void computeHorizontalSH3(float azimuthRad, float outSH[kNumSH]) noexcept;

    // Exact full-3D (az, el) 3OA ACN/SN3D weights.
    static void computeFullSH3(float azimuthRad, float elevationRad, float outSH[kNumSH]) noexcept;

    // Exact SN3D acoustic-power normalized (sum_q Y_q^2/(2n_q+1) == 176/105) frontal vocal bloom
    // weights (C + +-30 deg) and optional 3OA SH vector. Shared across upmixer & SpatialEngine.
    static void computeCenterBloomWeights(float bloomK, float& outCG, float& outSG,
                                          float outSH[kNumSH] = nullptr) noexcept;

    static void computeCenterBloomSH3(float bloomK, float outSH[kNumSH]) noexcept {
        float cG, sG;
        computeCenterBloomWeights(bloomK, cG, sG, outSH);
    }

    // Exact 2D horizontal 3OA max-rE polar beamformer RMS over all kRadarSectors (360 deg, 0=front, CCW).
    static void computeHorizontalMaxRERadar(const float* const* shAmb,
                                            const float* const* shDir,
                                            bool hasDir, int numSamples,
                                            float outRms[kRadarSectors]) noexcept;

    // Magnitude response |w_maxrE(theta_s)^T * y_h| of a stationary 3OA SH vector.
    static void computeSH3MaxRELobe(const float sh[kNumSH], float outLobe[kRadarSectors]) noexcept;

private:
    static constexpr int kNumStreams = 7; // 0=C, 1=ML(+midSide), 2=MR(-midSide), 3=SL(+side), 4=SR(-side), 5=RL(+rear), 6=RR(-rear)

    struct Gain7 {
        float g[kNumStreams] = {};
        // Exact center-subtraction cross terms for unilateral residuals on all 3 stereo pairs:
        //   Stream 1 (Mid-L)  = g[1]*L + gCross[0]*R,  Stream 2 (Mid-R)  = gCross[1]*L + g[2]*R
        //   Stream 3 (Side-L) = g[3]*L + gCross[2]*R,  Stream 4 (Side-R) = gCross[3]*L + g[4]*R
        //   Stream 5 (Rear-L) = g[5]*L + gCross[4]*R,  Stream 6 (Rear-R) = gCross[5]*L + g[6]*R
        // Strictly 0 on mono, pure diffuse, and anti-phase; cancels centered vocal/dialogue from
        // unilateral streams during dual-source overlap while bit-exact on single panned sources!
        float gCross[6] = {};
    };

    struct ArcGeometry {
        bool valid = false;
        float keyStretch = -1.0f;
        float keyHeight = -1.0f;
        float keyLeak = -1.0f;
        int keyRoom = -1;
        bool keyApplyObrEq = true;
        bool keyIs71Mode = false;
        float keyAutoSideOverride = 0.0f;
        float keyStreamShGain[kNumStreams] = { 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f };

        float tFront = 1.0f;
        float tRear = 1.0f;
        float midSideDeg = 58.0f;
        float sideDeg = 90.0f;
        float rearDeg = 135.0f;
        float sn3dGram[kNumStreams][kNumStreams] = {};
        Sn3dGramSym19 gram19 = {};
        float sh[kNumStreams][kNumSH] = {};
        float spk7[kNumStreams][7] = {};
    };

    void buildWindows();
    void updateArcGeometry(const SpatialParams& params, bool applyObrEq, bool is71Mode,
                           float autoSideOverrideDeg = 0.0f,
                           const float* streamShGain7 = nullptr) noexcept;
    void runStftHops(const float* inL, const float* inR, int numSamples,
                     const SpatialParams& params, bool applyObrEq, bool is71Mode,
                     float dirVocalExtra, const Sn3dGramSym19* customGram19 = nullptr,
                     float autoSideOverrideDeg = 0.0f,
                     const float* streamShGain7 = nullptr,
                     float rearBrightDb = 0.0f) noexcept;
    void processChunk3OA(const float* inL, const float* inR,
                         float* const* outAmbientSH, float* const* outDirectSH,
                         int numSamples, const SpatialParams& params,
                         bool applyObrEq, float dirLowCal, float dirVocalExtra,
                         float* const* outStreams7 = nullptr,
                         const Sn3dGramSym19* customGram19 = nullptr,
                         float autoSideOverrideDeg = 0.0f,
                         const float* streamShGain7 = nullptr,
                         float rearBrightDb = 0.0f) noexcept;
    void processChunk71(const float* inL, const float* inR,
                        float* const* outWin8, int numSamples,
                        const SpatialParams& params,
                        bool applyObrEq,
                        const float* streamShGain7 = nullptr,
                        float rearBrightDb = 0.0f) noexcept;
    void processFrame(const SpatialParams& params, bool applyObrEq, float dirVocalExtra,
                      const Sn3dGramSym19* customGram19 = nullptr,
                      float rearBrightDb = 0.0f) noexcept;

    double sampleRate_ = 48000.0;
    LatencyMode latencyMode_ = LatencyMode::MusicBalanced;
    int maxBlockSize_ = 256;
    int anaSize_ = 1024;
    int hopSize_ = 64;
    int fftSize_ = 2048;
    int algoLatency_ = 960;
    bool useUnorderedPffft_ = false;
    bool useAvx2_ = false;

    RealFFT fft_;
    AlignedFloatBuf winAna_;
    AlignedFloatBuf winSyn_;
    AlignedFloatBuf winSynScaled_; // winSyn_ / fftSize_ for unscaled unordered PFFFT inverse

    // Double-mirrored circular input buffers (length = 2 * anaSize_, zero memmove!)
    AlignedFloatBuf inRingL_;
    AlignedFloatBuf inRingR_;
    int inWrite_ = 0;
    int inFill_ = 0;

    // 7 stationary phase-intact streams OLA & FIFO buffers
    std::array<AlignedFloatBuf, kNumStreams> ola_;
    std::array<std::vector<float>, kNumStreams> fifo_;
    std::array<AlignedFloatBuf, kNumStreams> specStream_;
    int outCap_ = 2048;
    int outAvail_ = 0;

    // Pre-allocated aligned STFT work buffers (zero RT heap allocations)
    AlignedFloatBuf tmpTime_;
    AlignedFloatBuf specL_;
    AlignedFloatBuf specR_;

    // Aligned SoA per-bin states (length = fftSize_/2 + 8; slot 0 = DC, slot nHalf = Nyquist):
    //   - 50 ms temporal covariance EMA (zero ERB smearing) -> MSC_+ & uBar
    //   - 3 ms real-gain EMA (active bins only -> unity cold-start impulse!)
    AlignedFloatBuf covLL_;
    AlignedFloatBuf covRR_;
    AlignedFloatBuf covLRRe_;
    AlignedFloatBuf initedMask_; // 0.0f or all-1 bits for branchless SIMD blendv
    std::array<AlignedFloatBuf, 13> gSm_; // 0..6 = g[0..6], 7..12 = gCross[0..5]
    AlignedFloatBuf rearAirSoa_;
    AlignedFloatBuf rearBrightSoa_;
    AlignedFloatBuf vocalBoostSoa_;

    // Layer-3 KU100 HRIR auto-derived peak lateral angle per room (from Obr3OAPool)
    float roomAutoSideDeg_[3] = { 58.0f, 58.0f, 61.0f };

    // Cached 3-anchor geometry & exact 7x7 SN3D Gram matrix
    ArcGeometry arcGeom_;
    bool lastUseRear_ = false;

    // Physical-ms EMA coefficients (sample-rate & hop invariant)
    float covAlpha_ = 0.05f;      // 50 ms per-bin covariance EMA
    float gainAlpha_ = 0.36f;     // 3 ms real-gain EMA
    float wideAlpha_ = 0.009f;    // 150 ms wideband foreground-gated Ambience equal-loudness EMA
    float tdWeightAlpha_ = 0.001f;// 20 ms per-sample projection smoothing

    // Slider-independent wideband equal-loudness Ambience tracking (4 signal scalars + 3 ms lockstep gain;
    // strictly 1.000000 bit-exact at amb == 100%, zero dip/swell lag when dragging slider live!).
    float wideRefE_  = 0.0f;
    float wideFgE_   = 0.0f;
    float wideLinE_  = 0.0f;
    float wideQuadE_ = 0.0f;
    float ambEqGainSm_ = 1.0f;
    bool  wideInited_ = false;

    // Time-domain smoothed spatial projection weights (clickless slider & room changes)
    int lastRenderMode_ = -1; // 0 = 3OA, 1 = 7.1
    bool tdWeightsInited_ = false;
    bool lastFrameAmbSettled_ = false;
    bool lastBlockSettled_ = false;
    float curSh_[kNumStreams][kNumSH] = {};
    float curSpk7_[kNumStreams][7] = {};
    float curVocDirMix_ = 0.0f;
    float curDirLowCal_ = 1.0f;
    float curDiffAmbSend_ = 1.0f;

    // Smoothed 32-sector radar display energy
    float radarSmooth_[kRadarSectors] = {};
};

}  // namespace spatial
