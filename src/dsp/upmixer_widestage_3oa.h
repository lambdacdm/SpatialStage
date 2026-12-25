#pragma once

#include <array>
#include <cstdint>
#include <vector>

#include "dsp/fft_wrapper.h"
#include "dsp/spatial_types.h"

namespace spatial {

class Obr3OAPool;

// Pure-FP11.4 First-Principles Unified 3-Zone Spherical Arc Stereo Upmixer (7-Stream Stationary Basis).
//
// Three strictly orthogonal layers (Zero Magic Constants, Zero Inner-Loop Renderer Branching):
//   Layer 1 (Renderer-Agnostic Signal Decomposition):
//     1. Zero-padded symmetric Hann x Hann WOLA (16x OLA Music 20ms / 8x OLA Video 9.3ms):
//        exact linear convolution with -100 dB Music / -73 dB Video modulation floor.
//     2. Asymmetric 24ms/65ms temporal + O(N) Glasberg-Moore 0.45-ERB triangular covariance smoothing.
//     3. Pure unbiased MVDR center (no redundant gammaC clamp) + Cauchy-Schwarz excess-coherence
//        guard (panEx) + constant-power pan inversion u_pw=(4/pi)*atan(p_tot) & front-slope-invariant
//        convex arc theta(u) = 30*u + (max-30)*u^(1+gamma) (default gamma = 0.50 -> u^1.50).
//     4. Citardauq Löwdin symmetric orthogonalization (eta*) + C^1 CSR>2 center core + SN3D
//        acoustic-power inner product 1/(2n+1) + decoupled symmetric uMax diffuse ambience control.
//   Layer 2 (Unified 3-Zone Spherical Arc Projection — identical for 3OA, 7.1->OBR, Home Theater 5.1/7.1):
//     - Cached ArcGeometry over {FL(30), SL(theta_S), RL(theta_R)}, zero-parameter sin(theta) diffuse
//       arc density, unified 3-zone constant-power VBAP v(theta_pt), and single w_L^2 unilateral blend.
//   Layer 3 (Renderer-Coupled Physical Boundary — ONLY place Headphones vs Home Theater differ):
//     - Headphones: auto-derived KU100 HRIR anchors (autoSideDeg ~58-61 deg, autoRearDeg ~120-122 deg),
//       per-room diffuse-field EQ W_DF(f), and 135-deg-referenced 16x16 pink binaural Gram stretch eq.
//     - Home Theater: exact physical ITU 7.1 speaker angles (90 deg SL, 135 deg RL), W_DF = 1, comp = 1.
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
                 float* radarOut = nullptr,
                 bool applyObrEq = true) noexcept;

    // Mode 2: Discrete Windows 7.1 speaker output {FL, FR, C, LFE(0), RL, RR, SL, SR}
    // ready for exact OBR 7.1 binaural rendering or 7.1 speaker output.
    void processToWin71(const float* inL, const float* inR,
                        float* const* outWin8, int numSamples,
                        const SpatialParams& params,
                        float* radarOut = nullptr,
                        bool applyObrEq = true) noexcept;

    // Exact horizontal (el=0) 3OA ACN/SN3D weights (matches obr::AmbisonicEncoder bit-for-bit).
    static void computeHorizontalSH3(float azimuthRad, float outSH[kNumSH]) noexcept;

    // Exact full-3D (az, el) 3OA ACN/SN3D weights.
    static void computeFullSH3(float azimuthRad, float elevationRad, float outSH[kNumSH]) noexcept;

    // Exact SN3D acoustic-power normalized (sum_q Y_q^2/(2n_q+1) == 176/105) frontal vocal bloom
    // weights (C + +-30 deg) and optional 3OA SH vector. Shared across upmixer & SpatialEngine LR4 sub-bass.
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

    // Magnitude response |w_maxrE(theta_s)^T * y_h| of a stationary 3OA SH vector (for smooth sub-bass radar blend).
    static void computeSH3MaxRELobe(const float sh[kNumSH], float outLobe[kRadarSectors]) noexcept;

private:
    static constexpr int kNumStreams = 7; // 0=C, 1=FL, 2=FR, 3=SL(L), 4=SR(R), 5=RL, 6=RR

    struct BinMat7 {
        float L[kNumStreams];
        float R[kNumStreams];
    };

    // Cached per-parameter 3-zone arc geometry (avoids 5x redundant recomputation per 256-sample block)
    struct ArcGeometry {
        bool valid = false;
        float keyStretch = -1.0f;
        float keyCurve = -1.0f;
        float keyHeight = -1.0f;
        float keyLeak = -1.0f;
        int keyRoom = -1;
        bool keyApplyObrEq = true;
        bool keyIs71Mode = false;

        static constexpr int kResLutSize = 129;
        float slDeg = 58.0f;
        float rlDeg = 120.0f;
        float invSlSpan = 0.0f;
        float invRlSpan = 0.0f;
        float dFL = 0.42f, dSL = 0.79f, dRL = 0.44f;
        float dFS = 0.886f, dSR = 0.632f, dFR = 0.537f;
        float dCF = 0.871f, dCS = 0.657f, dCR = 0.520f;
        float sideStretchComp = 1.0f;
        int streamSec[kNumStreams] = { 0, 3, 29, 8, 24, 12, 20 };
        float resThetaLut[kResLutSize] = {};
        float resVbapFL[kResLutSize] = {};
        float resVbapSL[kResLutSize] = {};
        float resVbapRL[kResLutSize] = {};
        float sh[kNumStreams][kNumSH] = {};
        float spk7[kNumStreams][7] = {};
    };

    void buildWindows();
    void updateArcGeometry(const SpatialParams& params, bool applyObrEq, bool is71Mode) noexcept;
    void runStftHops(const float* inL, const float* inR, int numSamples,
                     const SpatialParams& params, bool applyObrEq, bool is71Mode) noexcept;
    void processChunk3OA(const float* inL, const float* inR,
                         float* const* outAmbientSH, float* const* outDirectSH,
                         int numSamples, const SpatialParams& params,
                         bool applyObrEq) noexcept;
    void processChunk71(const float* inL, const float* inR,
                        float* const* outWin8, int numSamples,
                        const SpatialParams& params,
                        bool applyObrEq) noexcept;
    void processFrame(const SpatialParams& params, bool applyObrEq) noexcept;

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

    // 7 stationary streams OLA & FIFO buffers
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

    // Precomputed Layer-3 per-room HRIR calibration (auto-derived in Obr3OAPool) + rear air shelf
    std::array<std::vector<float>, 3> roomWDf_;
    float roomAutoSideDeg_[3] = { 58.0f, 58.0f, 61.0f };
    float roomAutoRearDeg_[3] = { 120.0f, 122.0f, 120.0f };
    float roomBinauralGram_[3][kNumSH][kNumSH] = {};
    std::vector<float> rearAirShape_;

    // Cached 3-zone arc geometry
    ArcGeometry arcGeom_;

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
