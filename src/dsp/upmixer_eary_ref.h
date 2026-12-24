#pragma once

#ifdef SPATIALSTAGE_INTERNAL_AB_BENCH

#include <array>
#include <vector>

#include "dsp/fft_wrapper.h"
#include "dsp/spatial_types.h"

namespace spatial {

// Local-only internal A/B verification benchmark (excluded from public builds):
// Reproduces classic cascaded minimum-magnitude phantom-center 7.0 extraction
// with zero RT heap allocations so the user can directly equal-loudness blind-A/B
// `WideStage3OA` against their previous Eary + OBR baseline inside one app.
class EaryRefUpmixer {
public:
    static constexpr int kNumOut = 7; // FL, FR, C, RL, RR, SL, SR (Windows 7.1 minus LFE)

    void prepare(double sampleRate, int fftSize = 1024, int maxBlockSize = 256);
    void reset() noexcept;

    int latencySamples() const noexcept { return fftSize_ - hopSize_; }

    // Outputs 8-channel Windows 7.1 order (ch3 LFE = 0, handled via OBR 7.1 encoder).
    void process(const float* inL, const float* inR,
                 float* const* outWin8, int numSamples,
                 float stretch = 1.0f, float leakCenter = 0.35f) noexcept;

private:
    static void extractCenter(const float* a, const float* b,
                              float* c, float* resA, float* resB, int N) noexcept;
    void processFrame(float stretch) noexcept;

    double sampleRate_ = 48000.0;
    int fftSize_ = 1024;
    int hopSize_ = 64; // 16x overlap (clean, 2x faster than 32x)

    RealFFT fft_;
    std::vector<float> winAna_, winSyn_;
    std::vector<float> inRingL_, inRingR_;
    int inFill_ = 0;

    std::array<std::vector<float>, kNumOut> ola_;
    std::array<std::vector<float>, kNumOut> fifo_;
    int outCap_ = 2048;
    int outAvail_ = 0;

    std::vector<float> tmpTime_, specL_, specR_;
    std::vector<float> spC_, spFL_, spFR_, spSL_, spSR_, spRL_, spRR_, spTmp_, spSaveL_, spSaveR_;
};

}  // namespace spatial

#endif  // SPATIALSTAGE_INTERNAL_AB_BENCH
