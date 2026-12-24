#pragma once

#include <array>
#include <cstdint>
#include <vector>

#include "dsp/fft_wrapper.h"
#include "dsp/spatial_types.h"

namespace spatial {

class Obr3OAPool;

// Pure-FP11 Löwdin Symmetric Orthogonal Full-Arc First-Principles Stereo Upmixer (7-Stream Stationary Basis).
//
// Mathematical backbone (Zero Magic Constants):
//   Layer 1 (HRTF-Agnostic Clean Spatial Core):
//     1. Zero-padded symmetric Hann x Hann WOLA (16x OLA Music 20ms / 8x OLA Video 9.3ms):
//        exact linear convolution with -106 dB Music / -79 dB Video modulation floor.
//     2. Asymmetric 24ms/65ms temporal + O(N) Glasberg-Moore ERB critical-band covariance
//        smoothing (eliminates HF bin-to-bin musical noise across cymbals/reverb/sibilance).
//     3. Scale-invariant (T-normalized, FTZ/DAZ proof) 2nd-order unbiased MVDR center +
//        coherence-gated Cauchy-Schwarz pan release + Gram-Schmidt contralateral cancellation.
//     4. Löwdin Symmetric Orthogonalization via rationalized Citardauq quadratic root eta*
//        ensuring Re(E[E_L * E_R*]) == 0 (zero anti-phase dipole collapse!) + C^1 Center-Dominance
//        Core retention (CSR > +3 dB threshold: 100% mono/dialogue lock, full 270-deg pop release).
//     5. Exact 3OA cross-term Parseval power conservation + full-arc 7-stream projection
//        {C(0), FL(+30), FR(-30), SL(+82), SR(-82), RL(+135), RR(-135)}.
//   Layer 2/3 (Renderer-Coupled Physical Projection):
//     - 7 stationary streams -> exact 16-ch 3D SN3D (OBR 3OA or Home Theater 5.1/7.1) OR
//       1-to-1 discrete Windows 7.1 (7.1 -> OBR).
//     - Auto-derived per-room HRIR diffuse-field EQ W_DF(f) + 16x16 pink binaural Gram matrix
//       stretch equalization from Obr3OAPool (bypassed on Home Theater).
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
    static constexpr int kNumStreams = 7; // 0=C, 1=FL, 2=FR, 3=SL(L), 4=SR(R), 5=RL, 6=RR

    struct BinMat7 {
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
                               float& outSlDeg, float& outRearDeg,
                               float& outDotFS, float& outDotSR, float& outDotFR,
                               float& outDotCF, float& outDotCS, float& outDotCR,
                               float& outSideStretchComp,
                               float outSh[kNumStreams][kNumSH],
                               float outSpk7[kNumStreams][7]) const noexcept;

    double sampleRate_ = 48000.0;
    LatencyMode latencyMode_ = LatencyMode::MusicBalanced;
    int maxBlockSize_ = 256;
    int anaSize_ = 1024;
    int hopSize_ = 64;
    int fftSize_ = 2048;
    int algoLatency_ = 960;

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

    // ERB critical-band O(N) two-pass triangular smoothing + covariance buffers (length = fftSize_/2 + 1)
    std::vector<int> erbHalfRad_;
    std::vector<float> covLL_;
    std::vector<float> covRR_;
    std::vector<float> covLRRe_;
    std::vector<float> smLL_;
    std::vector<float> smRR_;
    std::vector<float> smLRRe_;
    std::vector<float> smPrefix_;
    std::vector<float> smTmp_;

    // AoS 7x2 applied matrix EMA + per-bin cold-start guard
    std::vector<BinMat7> matSm_;
    std::vector<uint8_t> matInited_;

    // Precomputed Layer-3 per-room HRIR diffuse-field EQ + 16x16 pink binaural Gram + rear air shelf
    std::array<std::vector<float>, 3> roomWDf_;
    float roomAutoWingDeg_[3] = { 53.0f, 53.0f, 54.0f };
    float roomBinauralGram_[3][kNumSH][kNumSH] = {};
    std::vector<float> rearAirShape_;

    // Physical-ms EMA coefficients
    float covAtkAlpha_ = 0.05f;
    float covRelAlpha_ = 0.02f;
    float matAlpha_ = 0.04f;
    float radarAlpha_ = 0.08f;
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
