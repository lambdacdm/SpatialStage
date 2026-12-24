#pragma once

#include <algorithm>
#include <cmath>
#include <vector>

namespace spatial {

// Phase-coherent 4th-order Linkwitz-Riley (LR4) stereo crossover
// with exact integer sample delay line to align LP4 with STFT algorithmic delay.
// IMPORTANT (Red-Team verified): In headphone mode, LP4 is injected into OBR's
// Group 1 (3OA Direct, which has NO 140 Hz HPF and 0.0 deg phase lock with
// 3OA Ambient!), completely eliminating 100 Hz crossover phase notches and mode
// gain steps!
class LR4Crossover {
public:
    void prepare(double sampleRate, float cutoffHz, int maxDelaySamples = 8192) {
        sampleRate_ = sampleRate;
        maxDelay_ = std::max(64, maxDelaySamples + 16);
        delayBufL_.assign(static_cast<size_t>(maxDelay_), 0.0f);
        delayBufR_.assign(static_cast<size_t>(maxDelay_), 0.0f);
        delayWrite_ = 0;
        coeffsValid_ = false;
        reset();
        setCutoff(cutoffHz);
    }

    void reset() noexcept {
        for (int ch = 0; ch < 2; ++ch) {
            lp1_[ch].reset();
            lp2_[ch].reset();
            hp1_[ch].reset();
            hp2_[ch].reset();
        }
        std::fill(delayBufL_.begin(), delayBufL_.end(), 0.0f);
        std::fill(delayBufR_.begin(), delayBufR_.end(), 0.0f);
        delayWrite_ = 0;
    }

    void setCutoff(float cutoffHz) noexcept {
        cutoffHz = std::clamp(cutoffHz, 40.0f, static_cast<float>(sampleRate_ * 0.2));
        if (coeffsValid_ && std::abs(cutoffHz - cutoffHz_) < 0.05f) return;
        cutoffHz_ = cutoffHz;
        coeffsValid_ = true;

        constexpr double kPi = 3.14159265358979323846;
        constexpr double kQ  = 0.70710678118654752440;
        const double w0 = 2.0 * kPi * static_cast<double>(cutoffHz) / sampleRate_;
        const double cosW = std::cos(w0);
        const double sinW = std::sin(w0);
        const double alpha = sinW / (2.0 * kQ);
        const double invA0 = 1.0 / (1.0 + alpha);

        lp_.b0 = ((1.0 - cosW) * 0.5) * invA0;
        lp_.b1 = (1.0 - cosW) * invA0;
        lp_.b2 = lp_.b0;
        lp_.a1 = (-2.0 * cosW) * invA0;
        lp_.a2 = (1.0 - alpha) * invA0;

        hp_.b0 = ((1.0 + cosW) * 0.5) * invA0;
        hp_.b1 = -(1.0 + cosW) * invA0;
        hp_.b2 = hp_.b0;
        hp_.a1 = (-2.0 * cosW) * invA0;
        hp_.a2 = (1.0 - alpha) * invA0;
    }

    void processSplit(const float* inL, const float* inR,
                      float* highL, float* highR,
                      float* lowDelayedL, float* lowDelayedR,
                      int numSamples, int stftDelaySamples) noexcept {
        const int d = std::clamp(stftDelaySamples, 0, maxDelay_ - 1);
        for (int i = 0; i < numSamples; ++i) {
            const double xL = static_cast<double>(inL[i]);
            const double xR = static_cast<double>(inR[i]);

            const float loL = static_cast<float>(lp2_[0].tick(lp1_[0].tick(xL, lp_), lp_));
            const float loR = static_cast<float>(lp2_[1].tick(lp1_[1].tick(xR, lp_), lp_));
            highL[i] = static_cast<float>(hp2_[0].tick(hp1_[0].tick(xL, hp_), hp_));
            highR[i] = static_cast<float>(hp2_[1].tick(hp1_[1].tick(xR, hp_), hp_));

            delayBufL_[static_cast<size_t>(delayWrite_)] = loL;
            delayBufR_[static_cast<size_t>(delayWrite_)] = loR;
            int rIdx = delayWrite_ - d;
            if (rIdx < 0) rIdx += maxDelay_;
            lowDelayedL[i] = delayBufL_[static_cast<size_t>(rIdx)];
            lowDelayedR[i] = delayBufR_[static_cast<size_t>(rIdx)];

            if (++delayWrite_ >= maxDelay_) delayWrite_ = 0;
        }
    }

private:
    struct Coeffs { double b0 = 1, b1 = 0, b2 = 0, a1 = 0, a2 = 0; };
    struct State {
        double z1 = 0, z2 = 0;
        void reset() noexcept { z1 = z2 = 0; }
        inline double tick(double x, const Coeffs& c) noexcept {
            const double y = c.b0 * x + z1;
            z1 = c.b1 * x - c.a1 * y + z2;
            z2 = c.b2 * x - c.a2 * y;
            return y;
        }
    };

    double sampleRate_ = 48000.0;
    float cutoffHz_ = 100.0f;
    bool coeffsValid_ = false;
    Coeffs lp_{}, hp_{};
    State lp1_[2], lp2_[2], hp1_[2], hp2_[2];

    std::vector<float> delayBufL_;
    std::vector<float> delayBufR_;
    int maxDelay_ = 8192;
    int delayWrite_ = 0;
};

}  // namespace spatial
