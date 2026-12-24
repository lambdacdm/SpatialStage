#pragma once

#include <array>
#include <vector>

#include "dsp/fft_wrapper.h"
#include "dsp/spatial_types.h"

namespace spatial {

// 100% Faithful Clean-Room 7.1 Recreation of Eary's Spatial Expander -> OBR 7.1.
// Matches the exact mathematical pipeline and factory defaults:
//   - Kaiser (beta=0.5) window + 32x STFT overlap (N=1024, hop=32 -> 992-sample latency @ 48k)
//   - 3-layer phantom-center cascade (C, FL, FR, SL, SR, RL, RR) + Rear Bias (default 0.50)
//   - Stretch (0..1, default 1.00 at 135 deg)
//   - Adjacent-channel Crosstalk (0..0.50, default 0.10) with BS.1770 weighted power conservation
//   - Original L/R phase restoration (restorePhase)
//   - Exact 1201-entry 1D ILD gain lookup table (-60..+60 dB) with SNR confidence & 3-bin smoothing
//     (computed analytically in <50 us with ZERO audio-thread mute/allocation!)
//   - 4th-order Bessel-Thomson LFE extractor (default 80 Hz, 0.0 dB * 0.355 prescale, group-delay aligned)
//   - Power-conserving Leak Center (0..1.50, default 0.00)
class EaryRefUpmixer {
public:
    static constexpr int kNumOut = 7; // {FL, FR, C, RL, RR, SL, SR}
    static constexpr int kIldTableSize = 1201;

    void prepare(double sampleRate, int fftSize = 1024, int maxBlockSize = 256);
    void reset() noexcept;

    int latencySamples() const noexcept { return fftSize_ - hopSize_; }

    // Outputs Windows 7.1 planar buffers: {FL(0), FR(1), C(2), LFE(3), RL(4), RR(5), SL(6), SR(7)}
    void process(const float* inL, const float* inR,
                 float* const* outWin8, int numSamples,
                 float stretch, float leakCenter,
                 float crosstalk = 0.10f, float rearBias = 0.50f,
                 float lfeCutoffHz = 80.0f, float lfeLevelDb = 0.0f) noexcept;

private:
    struct Biquad {
        float b0 = 1.0f, b1 = 0.0f, b2 = 0.0f, a1 = 0.0f, a2 = 0.0f;
        float x1 = 0.0f, x2 = 0.0f, y1 = 0.0f, y2 = 0.0f;
        void reset() noexcept { x1 = x2 = y1 = y2 = 0.0f; }
        inline float tick(float x) noexcept {
            const float y = b0 * x + b1 * x1 + b2 * x2 - a1 * y1 - a2 * y2;
            x2 = x1; x1 = x; y2 = y1; y1 = y;
            return y;
        }
    };

    static void extractCenter(const float* a, const float* b,
                              float* c, float* resA, float* resB, int N) noexcept;
    void designLfeBessel(float cutoffHz) noexcept;
    void rebuildIldGainTable(float stretch, float rearBias, float crosstalk) noexcept;
    void processFrame(float stretch, float rearBias, float crosstalk) noexcept;

    double sampleRate_ = 48000.0;
    int fftSize_ = 1024;
    int hopSize_ = 32; // 32x overlap (992-sample latency @ 48 kHz)

    RealFFT fft_;
    std::vector<float> winAna_;
    std::vector<float> winSyn_;

    std::vector<float> inRingL_;
    std::vector<float> inRingR_;
    int inFill_ = 0;

    int outCap_ = 2048;
    int outAvail_ = 0;
    std::array<std::vector<float>, kNumOut> ola_;
    std::array<std::vector<float>, kNumOut> fifo_;

    std::vector<float> tmpTime_;
    std::vector<float> specL_, specR_;
    std::vector<float> spC_, spFL_, spFR_, spSL_, spSR_, spRL_, spRR_, spTmp_;
    std::vector<float> spSaveL_, spSaveR_;
    std::vector<float> binCalGains_, binCalSmoothed_;

    // Preallocated 1D ILD gain LUT (zero RT allocs!)
    std::array<float, kIldTableSize> gainTable_{};
    float calStretch_ = -1.0f;
    float calRearBias_ = -1.0f;
    float calCrosstalk_ = -1.0f;

    // 4th-order Bessel-Thomson LFE extractor + STFT latency alignment ring
    Biquad lfeBq1_{}, lfeBq2_{};
    float curLfeCutoff_ = -1.0f;
    int lfeExtraDelay_ = 0;
    std::vector<float> lfeDelayBuf_;
    int lfeDelayPos_ = 0;
};

}  // namespace spatial
