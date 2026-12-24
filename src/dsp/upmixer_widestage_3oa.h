#pragma once

#include <array>
#include <vector>

#include "dsp/fft_wrapper.h"
#include "dsp/spatial_types.h"

namespace spatial {

// WideStage v3 — Artifact-Free ERB-Smoothed, Zero-Subtraction Stereo Upmixer.
// Supports TWO rendering architectures cleanly from the same zero-alloc core:
//   1. Direct 3OA (`process`): Continuous 3OA sphere with max-rE order damping on
//      low-coherence bins + Parseval frontal vocal bloom + phase-intact 3D surround arcs.
//   2. Discrete 7.1 -> OBR (`processToWin71`): Stationary 7.1 virtual speakers
//      {FL +30, FR -30, C 0, LFE, RL +135, RR -135, SL +90, SR -90} via constant-power
//      VBAP + phase-intact surround channels -> exact OBR ITU 7.1 binaural rendering!
//
// Zero-artifact guarantees:
//   - ERB-band triangular frequency smoothing + 18 ms / 45 ms temporal covariance smoothing
//   - ZERO subtractive residual cancellation (`L - c*sPar` removed -> eliminates watery
//     gurgling / circling musical noise completely!); ambient uses unmodified phase of L & R
//     via smooth Parseval-exact masks: wDir = sqrt(2*cDir/(1+cDir)), mAmb = sqrt(1 - cDir)
//   - Finite-slope pan curve sin(pi/2 * |u|) at u=0 (zero near-center angular jitter!)
class WideStage3OAUpmixer {
public:
    static constexpr int kNumSH = 16;

    void prepare(double sampleRate, LatencyMode mode, int maxBlockSize = 256);
    void reset() noexcept;

    int latencySamples() const noexcept { return algoLatency_; }
    LatencyMode latencyMode() const noexcept { return latencyMode_; }

    // Mode 1: Direct 3OA continuous sphere output (outAmbientSH[16] + outDirectSH[16]).
    // Set applyObrEq=false when feeding physical Home Theater 5.1/7.1 speakers (no KU100 HRIR).
    void process(const float* inL, const float* inR,
                 float* const* outAmbientSH, float* const* outDirectSH,
                 int numSamples, const SpatialParams& params,
                 float* radarOut16 = nullptr,
                 bool applyObrEq = true) noexcept;

    // Mode 2: Discrete Windows 7.1 speaker output {FL, FR, C, LFE(0), RL, RR, SL, SR}
    // ready for exact OBR 7.1 (kLayout7_1_0_ch) binaural rendering or 7.1 speaker output!
    void processToWin71(const float* inL, const float* inR,
                        float* const* outWin8, int numSamples,
                        const SpatialParams& params,
                        float* radarOut16 = nullptr,
                        bool applyObrEq = true) noexcept;

    // Exact horizontal (el=0) 3OA ACN/SN3D weights (matches obr::AmbisonicEncoder bit-for-bit).
    static void computeHorizontalSH3(float azimuthRad, float outSH[kNumSH]) noexcept;

    // Exact full-3D (az, el) 3OA ACN/SN3D weights.
    static void computeFullSH3(float azimuthRad, float elevationRad, float outSH[kNumSH]) noexcept;

    // Exact Parseval-normalized (sum_q Y_q^2 == 4.0) frontal vocal bloom (C + ±30 deg).
    static void computeCenterBloomSH3(float bloomK, float outSH[kNumSH]) noexcept;

    // Signal-adaptive slow-smoothed equal-loudness trim (dB) compensating ambienceAmount != 1.0.
    // Exactly 0.0 dB at ambienceAmount == 1.0 and 0.0 dB on mono signals (zero pumping!).
    float lastAmbTrimDb() const noexcept { return ambTrimDb_; }

private:
    void buildWindows();
    void updateErbCovariance() noexcept;
    void processFrame3OA(const SpatialParams& params, bool applyObrEq) noexcept;
    void processFrame71(const SpatialParams& params, bool applyObrEq) noexcept;

    double sampleRate_ = 48000.0;
    LatencyMode latencyMode_ = LatencyMode::MusicBalanced;
    int fftSize_ = 1024;
    int synSize_ = 1024;   // 256 for Asymmetric VideoLowLatency, == fftSize_ otherwise
    int synOffset_ = 0;    // fftSize_ - synSize_
    int hopSize_ = 128;
    int algoLatency_ = 896;

    RealFFT fft_;
    std::vector<float> winAna_;
    std::vector<float> winSyn_;

    // Sliding input buffers (length = fftSize_)
    std::vector<float> inRingL_;
    std::vector<float> inRingR_;
    int inFill_ = 0;

    // 7 unique horizontal SH bases (3OA) OR 7 discrete speakers {FL,FR,C,RL,RR,SL,SR} (7.1)
    static constexpr int kNumUniqueHoriz = 7;

    std::array<std::vector<float>, kNumUniqueHoriz> olaAmb_;
    std::vector<float> olaCenterDir_;
    std::vector<float> olaDiffL_;
    std::vector<float> olaDiffR_;

    int outCap_ = 2048;
    int outAvail_ = 0;
    std::array<std::vector<float>, kNumUniqueHoriz> fifoAmb_;
    std::vector<float> fifoCenterDir_;
    std::vector<float> fifoDiffL_;
    std::vector<float> fifoDiffR_;

    // Pre-allocated STFT work buffers (zero RT heap allocations!)
    std::vector<float> tmpTime_;
    std::vector<float> specL_;
    std::vector<float> specR_;
    std::array<std::vector<float>, kNumUniqueHoriz> specAmb_;
    std::vector<float> specCenterDir_;
    std::vector<float> specDiffL_;
    std::vector<float> specDiffR_;

    // ERB-smoothed per-bin spatial covariance (length = fftSize_/2 + 1)
    std::vector<int> erbRadius_;
    std::vector<float> covLL_;
    std::vector<float> covRR_;
    std::vector<float> covLRRe_;
    std::vector<float> smLL_;
    std::vector<float> smRR_;
    std::vector<float> smLRRe_;

    // Precomputed C^1 per-bin frequency shaping envelopes (zero RT trig/branch cost!)
    std::vector<float> binFreq_;
    std::vector<float> hiT_;       // 2.2-4.6 kHz gate relaxation ramp
    std::vector<float> vpW_;       // 2.2-3.8 kHz C^1 smoothstep vocal protection (1 -> 0)
    std::vector<float> vocBandW_;  // 2.8-4.2 kHz vocal ambience guard
    std::vector<float> hfTaper_;   // 4.0-6.2 kHz HF ambience taper (1 -> 0.25)
    std::vector<float> bell43_;    // 2.6-6.0 kHz KU100 pinna dipole Hann bell
    std::vector<float> bell77_;    // 5.0-10.4 kHz KU100 rear concha Hann bell
    std::vector<float> tHiShelf_;  // 8.2-11.4 kHz KU100 HF shelf C^1 smoothstep
    std::vector<float> kWeight_;   // Smooth BS.1770 K-weight (150-12000 Hz)

    float atkAlpha_ = 0.14f;
    float relAlpha_ = 0.06f;

    // Ultra-slow signal-adaptive ambience power ratio tracker (zero pumping, exact equal-loudness!)
    float ambRatioSmooth_ = 1.0f;
    float ambTrimDb_ = 0.0f;
    int ambWarmupFrames_ = 0;

    // Precomputed Parseval-normalized frontal vocal bloom (dynamically tracks params.leakCenter!)
    float curBloomK_ = -1.0f;
    float bloomFull_[kNumSH] = {};
    float bloomHoriz_[kNumUniqueHoriz] = {};

    // Smoothed 16-sector radar display energy
    float radarSmooth_[kRadarSectors] = {};
};

}  // namespace spatial
