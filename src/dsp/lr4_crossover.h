#pragma once

#include <algorithm>
#include <cmath>
#include <cstring>
#include <vector>

namespace spatial {

// Phase-coherent 4th-order Linkwitz-Riley (LR4) stereo crossover
// with exact integer sample delay line to align LP4 with STFT + OBR low-frequency delay.
// In headphone mode (FP11.4), LP4 is phase-aligned to upm.latencySamples() + obrPool.measuredLowFreqDelay()
// and summed directly into headphone stereo output with auto-derived frontalLowFreqGain + gentle crossfeed.
class LR4Crossover {
public:
    void prepare(double sampleRate, float cutoffHz, int maxDelaySamples = 16384) {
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
        silentDelaySamples_ = maxDelay_;
        lastOutputsExactZero_ = true;
    }

    bool lastOutputsExactZero() const noexcept { return lastOutputsExactZero_; }

    // O(1) self-bypass once all 16 double states + delay ring reach exact 0.0;
    // otherwise ticks only the 8 double biquads on 0.0 so double states stay 0-ULP bit-exact without FTZ/DAZ!
    void advanceSilentZeroIn(int numSamples) noexcept {
        const bool allStatesZero =
            lp1_[0].isZero() && lp1_[1].isZero() && lp2_[0].isZero() && lp2_[1].isZero() &&
            hp1_[0].isZero() && hp1_[1].isZero() && hp2_[0].isZero() && hp2_[1].isZero();
        if (allStatesZero && silentDelaySamples_ >= maxDelay_) {
            delayWrite_ = (delayWrite_ + numSamples) % maxDelay_;
            lastOutputsExactZero_ = true;
            return;
        }
        bool allZeroOut = true;
        bool allZeroLo = true;
        for (int i = 0; i < numSamples; ++i) {
            const float loL = static_cast<float>(lp2_[0].tick(lp1_[0].tick(0.0, lp_), lp_));
            const float loR = static_cast<float>(lp2_[1].tick(lp1_[1].tick(0.0, lp_), lp_));
            const float hiL = static_cast<float>(hp2_[0].tick(hp1_[0].tick(0.0, hp_), hp_));
            const float hiR = static_cast<float>(hp2_[1].tick(hp1_[1].tick(0.0, hp_), hp_));
            if (loL != 0.0f || loR != 0.0f) { allZeroLo = false; allZeroOut = false; }
            if (hiL != 0.0f || hiR != 0.0f) { allZeroOut = false; }
            delayBufL_[static_cast<size_t>(delayWrite_)] = loL;
            delayBufR_[static_cast<size_t>(delayWrite_)] = loR;
            if (++delayWrite_ >= maxDelay_) delayWrite_ = 0;
        }
        silentDelaySamples_ = allZeroLo ? std::min(maxDelay_, silentDelaySamples_ + numSamples) : 0;
        lastOutputsExactZero_ = allZeroOut && (silentDelaySamples_ >= maxDelay_);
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
        bool allZeroIn = true;
        for (int i = 0; i < numSamples; ++i) {
            if (inL[i] != 0.0f || inR[i] != 0.0f) { allZeroIn = false; break; }
        }
        const bool allStatesZero =
            lp1_[0].isZero() && lp1_[1].isZero() && lp2_[0].isZero() && lp2_[1].isZero() &&
            hp1_[0].isZero() && hp1_[1].isZero() && hp2_[0].isZero() && hp2_[1].isZero();
        if (allZeroIn && allStatesZero && silentDelaySamples_ >= maxDelay_) {
            std::memset(highL, 0, sizeof(float) * static_cast<size_t>(numSamples));
            std::memset(highR, 0, sizeof(float) * static_cast<size_t>(numSamples));
            std::memset(lowDelayedL, 0, sizeof(float) * static_cast<size_t>(numSamples));
            std::memset(lowDelayedR, 0, sizeof(float) * static_cast<size_t>(numSamples));
            delayWrite_ = (delayWrite_ + numSamples) % maxDelay_;
            lastOutputsExactZero_ = true;
            return;
        }

        const int d = std::clamp(stftDelaySamples, 0, maxDelay_ - 1);
        bool allZeroLo = true;
        bool allZeroOut = true;
        for (int i = 0; i < numSamples; ++i) {
            const double xL = static_cast<double>(inL[i]);
            const double xR = static_cast<double>(inR[i]);

            const float loL = static_cast<float>(lp2_[0].tick(lp1_[0].tick(xL, lp_), lp_));
            const float loR = static_cast<float>(lp2_[1].tick(lp1_[1].tick(xR, lp_), lp_));
            highL[i] = static_cast<float>(hp2_[0].tick(hp1_[0].tick(xL, hp_), hp_));
            highR[i] = static_cast<float>(hp2_[1].tick(hp1_[1].tick(xR, hp_), hp_));
            if (loL != 0.0f || loR != 0.0f) allZeroLo = false;

            delayBufL_[static_cast<size_t>(delayWrite_)] = loL;
            delayBufR_[static_cast<size_t>(delayWrite_)] = loR;
            int rIdx = delayWrite_ - d;
            if (rIdx < 0) rIdx += maxDelay_;
            lowDelayedL[i] = delayBufL_[static_cast<size_t>(rIdx)];
            lowDelayedR[i] = delayBufR_[static_cast<size_t>(rIdx)];
            if (highL[i] != 0.0f || highR[i] != 0.0f || lowDelayedL[i] != 0.0f || lowDelayedR[i] != 0.0f) {
                allZeroOut = false;
            }

            if (++delayWrite_ >= maxDelay_) delayWrite_ = 0;
        }
        if (allZeroLo) {
            silentDelaySamples_ = std::min(maxDelay_, silentDelaySamples_ + numSamples);
        } else {
            silentDelaySamples_ = 0;
        }
        lastOutputsExactZero_ = allZeroOut;
    }

    // Read a second delay tap from the already-written low-pass ring buffer for the block just processed
    // by processSplit() (used for dual-delay bass alignment during ObrToDev / DevToObr handoffs).
    void readDelayedLow(float* lowDelayedL, float* lowDelayedR,
                        int numSamples, int delaySamples) const noexcept {
        if (silentDelaySamples_ >= maxDelay_) {
            std::memset(lowDelayedL, 0, sizeof(float) * static_cast<size_t>(numSamples));
            std::memset(lowDelayedR, 0, sizeof(float) * static_cast<size_t>(numSamples));
            return;
        }
        const int d = std::clamp(delaySamples, 0, maxDelay_ - 1);
        int baseW = delayWrite_ - numSamples;
        while (baseW < 0) baseW += maxDelay_;
        for (int i = 0; i < numSamples; ++i) {
            int w = baseW + i;
            if (w >= maxDelay_) w -= maxDelay_;
            int rIdx = w - d;
            if (rIdx < 0) rIdx += maxDelay_;
            lowDelayedL[i] = delayBufL_[static_cast<size_t>(rIdx)];
            lowDelayedR[i] = delayBufR_[static_cast<size_t>(rIdx)];
        }
    }

private:
    struct Coeffs { double b0 = 1, b1 = 0, b2 = 0, a1 = 0, a2 = 0; };
    struct State {
        double z1 = 0, z2 = 0;
        void reset() noexcept { z1 = z2 = 0; }
        bool isZero() const noexcept { return (z1 == 0.0 && z2 == 0.0); }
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
    int silentDelaySamples_ = 0;
    bool lastOutputsExactZero_ = true;
};

}  // namespace spatial
