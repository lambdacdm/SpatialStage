#pragma once

#include <array>
#include <cstdint>
#include <vector>

#include "dsp/fft_wrapper.h"
#include "dsp/spatial_types.h"

namespace spatial {

class Obr3OAPool;

// Pure-FP9 First-Principles Stereo Upmixer (5-Stream Stationary Basis Architecture).
//
// Mathematical backbone (zero magic empirical constants):
//   Layer 1 (HRTF-Agnostic Spatial Core):
//     1. Zero-padded symmetric Hann x Hann WOLA (L_a, hop = L_a/8, N_FFT = 2*L_a):
//        exact linear convolution with zero circular aliasing and ultra-clean Video Low-Latency.
//     2. Scale-invariant (T-normalized, 100% x86 FTZ/DAZ proof) 2x2 Hermitian covariance tracking.
//     3. Regularized MVDR + exact Wiener MMSE center gain (SNR / (SNR + 1)) +
//        exact Cauchy-Schwarz pan release + Gram-Schmidt contralateral cancellation.
//     4. Closed-form Mobius inter-channel correlation (IC) inversion driven solely by user slider.
//     5. Exact Parseval energy conservation + 3OA SH overlap norm + 20 ms AoS 5x2 matrix EMA
//        with per-bin cold-start snapping (exact COLA & zero transient smear).
//   Layer 2/3 (Renderer-Coupled Physical Projection):
//     - 5 stationary time-domain streams {Center, WingL, WingR, RearL, RearR} -> ONLY 7 FFTs/frame!
//     - Time-domain expansion with 20 ms scalar smoothers to exact 16-ch 3D SN3D (for OBR 3OA
//       or Home Theater 5.1/7.1) OR K-normalized discrete Windows 7.1 (for 7.1 -> OBR).
//     - Auto-derived per-room HRIR wing azimuth & textbook SN3D diffuse-field EQ W_DF(f)
//       pulled directly from Obr3OAPool (bypassed to identity on physical Home Theater speakers).
class WideStage3OAUpmixer {
public:
    static constexpr int kNumSH = 16;

    void prepare(double sampleRate, LatencyMode mode, int maxBlockSize = 256);
    void setRoomCalibrations(const Obr3OAPool& pool);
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
    // ready for exact OBR 7.1 binaural rendering or 7.1 speaker output.
    void processToWin71(const float* inL, const float* inR,
                        float* const* outWin8, int numSamples,
                        const SpatialParams& params,
                        float* radarOut16 = nullptr,
                        bool applyObrEq = true) noexcept;

    // Exact horizontal (el=0) 3OA ACN/SN3D weights (matches obr::AmbisonicEncoder bit-for-bit).
    static void computeHorizontalSH3(float azimuthRad, float outSH[kNumSH]) noexcept;

    // Exact full-3D (az, el) 3OA ACN/SN3D weights.
    static void computeFullSH3(float azimuthRad, float elevationRad, float outSH[kNumSH]) noexcept;

    // Exact Parseval-normalized (sum_q Y_q^2 == 4.0) frontal vocal bloom (C + +-30 deg).
    static void computeCenterBloomSH3(float bloomK, float outSH[kNumSH]) noexcept;

    // Parseval energy conservation natively maintains ambience invariance (0.0 dB external trim).
    float lastAmbTrimDb() const noexcept { return 0.0f; }

private:
    static constexpr int kNumStreams = 5; // 0=Center, 1=WingL, 2=WingR, 3=RearL, 4=RearR

    struct BinMat5 {
        float L[kNumStreams];
        float R[kNumStreams];
    };

    void buildWindows();
    void processChunk3OA(const float* inL, const float* inR,
                         float* const* outAmbientSH, float* const* outDirectSH,
                         int numSamples, const SpatialParams& params,
                         bool applyObrEq) noexcept;
    void processChunk71(const float* inL, const float* inR,
                        float* const* outWin8, int numSamples,
                        const SpatialParams& params,
                        bool applyObrEq) noexcept;
    void processFrame(const SpatialParams& params, bool applyObrEq, bool is71Mode) noexcept;
    void computeTargetGeometry(const SpatialParams& params, bool applyObrEq, bool is71Mode,
                               float& outWingDeg, float& outRearDeg, float& outRhoOverlap,
                               float outSh[kNumStreams][kNumSH],
                               float outSpk7[kNumStreams][7]) const noexcept;

    double sampleRate_ = 48000.0;
    LatencyMode latencyMode_ = LatencyMode::MusicBalanced;
    int maxBlockSize_ = 256;
    int anaSize_ = 1024;
    int hopSize_ = 128;
    int fftSize_ = 2048;
    int algoLatency_ = 896;
    bool use5BinSmooth_ = true;

    RealFFT fft_;
    std::vector<float> winAna_;
    std::vector<float> winSyn_;

    // Sliding input buffers (length = anaSize_)
    std::vector<float> inRingL_;
    std::vector<float> inRingR_;
    int inFill_ = 0;

    // 5 stationary streams OLA & FIFO buffers
    std::array<std::vector<float>, kNumStreams> ola_;
    std::array<std::vector<float>, kNumStreams> fifo_;
    std::array<std::vector<float>, kNumStreams> specStream_;
    int outCap_ = 2048;
    int outAvail_ = 0;

    // Pre-allocated STFT work buffers (zero RT heap allocations)
    std::vector<float> tmpTime_;
    std::vector<float> specL_;
    std::vector<float> specR_;

    // Covariance & spectral smoothing buffers (length = fftSize_/2 + 1)
    std::vector<float> covLL_;
    std::vector<float> covRR_;
    std::vector<float> covLRRe_;
    std::vector<float> smLL_;
    std::vector<float> smRR_;
    std::vector<float> smLRRe_;

    // AoS 5x2 applied matrix EMA + per-bin cold-start guard (fits in L1d cache!)
    std::vector<BinMat5> matSm_;
    std::vector<uint8_t> matInited_;

    // Precomputed Layer-3 per-room HRIR diffuse-field EQ + optional rear air shelf
    std::array<std::vector<float>, 3> roomWDf_;
    float roomAutoWingDeg_[3] = { 53.0f, 53.0f, 54.0f };
    std::vector<float> rearAirShape_;

    // Physical-ms EMA coefficients
    float covAlpha_ = 0.05f;
    float matAlpha_ = 0.12f;
    float radarAlpha_ = 0.16f;
    float tdWeightAlpha_ = 0.001f;

    // Time-domain smoothed spatial projection weights (clickless slider & room changes)
    int lastRenderMode_ = -1; // 0 = 3OA, 1 = 7.1
    bool tdWeightsInited_ = false;
    float curSh_[kNumStreams][kNumSH] = {};
    float curSpk7_[kNumStreams][7] = {};
    float curVocDirMix_ = 0.0f;
    float curDiffAmbSend_ = 1.0f;

    // Smoothed 16-sector radar display energy
    float radarSmooth_[kRadarSectors] = {};
};

}  // namespace spatial
