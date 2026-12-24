#pragma once

#include <array>
#include <vector>

#include "dsp/fft_wrapper.h"
#include "dsp/spatial_types.h"

namespace spatial {

// WideStage 3OA v2 — High-Clarity, Zero-Allpass Stereo -> 3OA (ACN/SN3D) Upmixer.
//  - Exact Linear 2x2 PCA/Wiener Direct-Ambient decomposition (zero nonlinear distortion / 180-deg dropout)
//  - Symmetric 8x-overlap (1024/128, 2048/256) AND Asymmetric Low-Latency STFT (1024/256/128 = 2.67 ms!)
//  - Fast, crisp covariance tracking (3 ms attack / 12 ms release, zero cross-bin blur < 1.5 kHz)
//  - Parseval-normalized frontal vocal bloom (C + FL/FR ±30 deg, sum Y_q^2 == 4.0) eliminating 0-deg pinna pinch
//  - Phase-intact 3D Left/Right Surround Arcs (SL/RL & SR/RR + subtle elevation) for (aL, aR):
//      ZERO metallic Schroeder all-pass smearing, exact Parseval energy conservation, 100% unified OBR room!
//  - Only 10 IFFTs per hop (down from 16): 7 horizontal Direct + 1 Center Direct clarity + 2 phase-intact Ambient!
class WideStage3OAUpmixer {
public:
    static constexpr int kNumSH = 16;

    void prepare(double sampleRate, LatencyMode mode, int maxBlockSize = 256);
    void reset() noexcept;

    int latencySamples() const noexcept { return algoLatency_; }
    LatencyMode latencyMode() const noexcept { return latencyMode_; }

    // Processes `numSamples` stereo input (high-passed if LR4 enabled) into two
    // 16-channel ACN/SN3D 3OA beds:
    //   outAmbientSH[16] -> OBR Group 0 (unified active room profile: Ambient / Reverberant / Direct)
    //   outDirectSH[16]  -> OBR Group 1 (Direct anechoic polish: subtle vocal clarity & optional hall trim)
    // Also updates 16-sector 360 deg radar energy (linear RMS) if `radarOut16 != nullptr`.
    void process(const float* inL, const float* inR,
                 float* const* outAmbientSH, float* const* outDirectSH,
                 int numSamples, const SpatialParams& params,
                 float* radarOut16 = nullptr) noexcept;

    // Exact horizontal (el=0) 3OA ACN/SN3D weights (matches obr::AmbisonicEncoder bit-for-bit).
    static void computeHorizontalSH3(float azimuthRad, float outSH[kNumSH]) noexcept;

    // Exact full-3D (az, el) 3OA ACN/SN3D weights.
    static void computeFullSH3(float azimuthRad, float elevationRad, float outSH[kNumSH]) noexcept;

    // Exact Parseval-normalized (sum_q Y_q^2 == 4.0) frontal vocal bloom (C + ±30 deg).
    static void computeCenterBloomSH3(float bloomK, float outSH[kNumSH]) noexcept;

private:
    void buildWindows();
    void processFrame(const SpatialParams& params) noexcept;

    double sampleRate_ = 48000.0;
    LatencyMode latencyMode_ = LatencyMode::MusicBalanced;
    int fftSize_ = 1024;
    int synSize_ = 1024;   // 256 for Asymmetric VideoLowLatency, == fftSize_ otherwise
    int synOffset_ = 0;    // fftSize_ - synSize_
    int hopSize_ = 128;
    int algoLatency_ = 896;

    RealFFT fft_;
    std::vector<float> winAna_;
    std::vector<float> winSyn_;  // length = synSize_ (applied on [synOffset_ .. fftSize_-1])

    // Sliding input buffers (length = fftSize_)
    std::vector<float> inRingL_;
    std::vector<float> inRingR_;
    int inFill_ = 0;

    // 7 unique horizontal SH bases: ACN 0, 1, 3, 4, 8, 9, 15
    // (ACN 6 = -0.5*ACN0, ACN 11 = -sqrt(3/8)*ACN1, ACN 13 = -sqrt(3/8)*ACN3)
    static constexpr int kNumUniqueHoriz = 7;

    // Overlap-add buffers (length = synSize_ each)
    std::array<std::vector<float>, kNumUniqueHoriz> olaAmb_;
    std::vector<float> olaCenterDir_;
    std::vector<float> olaDiffL_;
    std::vector<float> olaDiffR_;

    // Ready output FIFO queues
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

    // Smoothed per-bin spatial covariance (length = fftSize_/2 + 1)
    std::vector<float> covLL_;
    std::vector<float> covRR_;
    std::vector<float> covLRRe_;
    std::vector<float> smLL_;
    std::vector<float> smRR_;
    std::vector<float> smLRRe_;

    float atkAlpha_ = 0.55f;
    float relAlpha_ = 0.20f;

    // Precomputed Parseval-normalized frontal vocal bloom (k=0.35)
    float bloomFull_[kNumSH] = {};
    float bloomHoriz_[kNumUniqueHoriz] = {};

    // Smoothed 16-sector radar display energy
    float radarSmooth_[kRadarSectors] = {};
};

}  // namespace spatial
