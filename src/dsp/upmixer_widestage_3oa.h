#pragma once

#include <array>
#include <vector>

#include "dsp/allpass_diffuse_3oa.h"
#include "dsp/fft_wrapper.h"
#include "dsp/spatial_types.h"

namespace spatial {

// Red-Team Hardened Stereo -> 3OA (ACN/SN3D) Wide-Stage Upmixer.
//  - Orthogonal Linear 2x2 PCA/Wiener Direct-Ambient decomposition (exact Parseval conservation)
//  - Symmetric (1024/2048) AND Asymmetric Low-Latency STFT (N_ana=1024, M_syn=256, hop=128 = 2.67 ms!)
//  - ERB-adaptive covariance smoothing (<500 Hz 0 cross-bin, preserves intra-ERB dual sources)
//  - Continuous horizontal 3OA direct encoding (7 unique iFFTs + linear scaling for ACN 6/11/13)
//  - Amplitude-complementary Center Direct clarity split at exact azimuth phi(k) (zero +3 dB jump)
//  - Direct 16-SH causal all-pass diffuse synthesis (rank-16 exact SN3D isotropy, 0 dB ripple)
class WideStage3OAUpmixer {
public:
    static constexpr int kNumSH = 16;

    void prepare(double sampleRate, LatencyMode mode, int maxBlockSize = 256);
    void reset() noexcept;

    int latencySamples() const noexcept { return algoLatency_; }
    LatencyMode latencyMode() const noexcept { return latencyMode_; }

    // Processes `numSamples` stereo input (high-passed if LR4 enabled) into two
    // 16-channel ACN/SN3D 3OA beds:
    //   outAmbientSH[16] -> OBR Group 0 (Ambient / Reverberant room profile)
    //   outDirectSH[16]  -> OBR Group 1 (Direct anechoic profile: vocal clarity + anti-double-reverb)
    // Also updates 16-sector 360 deg radar energy (linear RMS) if `radarOut16 != nullptr`.
    void process(const float* inL, const float* inR,
                 float* const* outAmbientSH, float* const* outDirectSH,
                 int numSamples, const SpatialParams& params,
                 float* radarOut16 = nullptr) noexcept;

    // Exact horizontal (el=0) 3OA ACN/SN3D weights (matches obr::AmbisonicEncoder bit-for-bit).
    static void computeHorizontalSH3(float azimuthRad, float outSH[kNumSH]) noexcept;

private:
    void buildWindows();
    void processFrame(const SpatialParams& params) noexcept;

    double sampleRate_ = 48000.0;
    LatencyMode latencyMode_ = LatencyMode::MusicBalanced;
    int fftSize_ = 1024;
    int synSize_ = 1024;   // 256 for Asymmetric VideoLowLatency, == fftSize_ otherwise
    int synOffset_ = 0;    // fftSize_ - synSize_
    int hopSize_ = 256;
    int algoLatency_ = 768;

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
    std::array<std::vector<float>, kNumUniqueHoriz> olaDir_;
    std::vector<float> olaDiffL_;
    std::vector<float> olaDiffR_;

    // Ready output FIFO queues (ring or flat shift buffer, max = maxBlockSize + hopSize)
    int outCap_ = 1024;
    int outAvail_ = 0;
    std::array<std::vector<float>, kNumUniqueHoriz> fifoAmb_;
    std::array<std::vector<float>, kNumUniqueHoriz> fifoDir_;
    std::vector<float> fifoDiffL_;
    std::vector<float> fifoDiffR_;

    // Pre-allocated STFT work buffers (zero RT heap allocations!)
    std::vector<float> tmpTime_;
    std::vector<float> specL_;
    std::vector<float> specR_;
    std::array<std::vector<float>, kNumUniqueHoriz> specAmb_;
    std::array<std::vector<float>, kNumUniqueHoriz> specDir_;
    std::vector<float> specDiffL_;
    std::vector<float> specDiffR_;

    // Smoothed per-bin spatial covariance (length = fftSize_/2 + 1)
    std::vector<float> covLL_;
    std::vector<float> covRR_;
    std::vector<float> covLRRe_;
    std::vector<float> covLRIm_;
    std::vector<float> smLL_;
    std::vector<float> smRR_;
    std::vector<float> smLRRe_;
    std::vector<float> prevBinMag_;

    float atkAlpha_ = 0.4f;
    float relAlpha_ = 0.12f;

    // Direct 16-SH causal all-pass diffuse synthesizer + scratch buffers
    AllPassDiffuse3OA diffuseSynth_;
    std::array<std::vector<float>, kNumSH> diffScratch_;
    std::array<float*, kNumSH> diffScratchPtrs_{};

    // Smoothed 16-sector radar display energy
    float radarSmooth_[kRadarSectors] = {};
};

}  // namespace spatial
