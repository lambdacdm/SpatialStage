#pragma once

#include <algorithm>
#include <cmath>
#include <vector>

namespace spatial {

// Hidden zero-allocation 2 ms Lookahead 4x Oversampled True-Peak Safety Limiter
// (-1.0 dBTP ceiling, stereo/multichannel linked) + 50 ms runaway feedback breaker.
class TruePeakSafetyLimiter {
public:
    void prepare(double sampleRate, int maxChannels = 8, float ceilingDb = -1.0f, float lookaheadMs = 2.0f) {
        sampleRate_ = sampleRate;
        maxCh_ = std::clamp(maxChannels, 2, 8);
        ceiling_ = std::pow(10.0f, ceilingDb / 20.0f);
        lookahead_ = std::max(16, static_cast<int>(std::round(sampleRate * lookaheadMs * 0.001)));

        bufSize_ = lookahead_ + 1;
        for (int c = 0; c < 8; ++c) {
            delay_[c].assign(static_cast<size_t>(bufSize_), 0.0f);
            prevX_[c][0] = prevX_[c][1] = prevX_[c][2] = 0.0f;
        }
        peakRing_.assign(static_cast<size_t>(bufSize_), 0.0f);
        writePos_ = 0;

        // Smooth attack matched to lookahead, 60 ms release
        attackCoeff_  = std::exp(-1.0f / static_cast<float>(std::max(1, lookahead_ / 3)));
        releaseCoeff_ = std::exp(-1.0f / static_cast<float>(sampleRate * 0.060));
        env_ = ceiling_;
        gainSmooth_ = 1.0f;
        lastGrDb_ = 0.0f;

        // Feedback breaker: triggers if > -0.3 dBFS continuous for 50 ms
        feedbackLimitSamples_ = static_cast<int>(sampleRate * 0.050);
        feedbackHotCount_ = 0;
        feedbackTripped_ = false;
    }

    void reset() noexcept {
        for (int c = 0; c < 8; ++c) {
            std::fill(delay_[c].begin(), delay_[c].end(), 0.0f);
            prevX_[c][0] = prevX_[c][1] = prevX_[c][2] = 0.0f;
        }
        std::fill(peakRing_.begin(), peakRing_.end(), 0.0f);
        writePos_ = 0;
        env_ = ceiling_;
        gainSmooth_ = 1.0f;
        lastGrDb_ = 0.0f;
        feedbackHotCount_ = 0;
        feedbackTripped_ = false;
    }

    int latencySamples() const noexcept { return lookahead_; }
    float lastGainReductionDb() const noexcept { return lastGrDb_; }
    bool isFeedbackTripped() const noexcept { return feedbackTripped_; }
    void clearFeedbackTrip() noexcept { feedbackTripped_ = false; feedbackHotCount_ = 0; }

    // In-place stereo or multichannel processing (zero heap allocations).
    void process(float* const* chBufs, int numCh, int numSamples, bool enableFeedbackBreaker = true) noexcept {
        const int nCh = std::min(numCh, maxCh_);
        float minGain = 1.0f;
        constexpr float kHotThresh = 0.966f;  // ~ -0.3 dBFS

        for (int i = 0; i < numSamples; ++i) {
            // 1. Estimate 4x oversampled true peak via Catmull-Rom cubic interpolation across channels
            float sampleTp = 0.0f;
            float rawPeak = 0.0f;
            for (int c = 0; c < nCh; ++c) {
                const float x3 = chBufs[c][i];
                const float x2 = prevX_[c][0];
                const float x1 = prevX_[c][1];
                const float x0 = prevX_[c][2];
                prevX_[c][2] = x1;
                prevX_[c][1] = x2;
                prevX_[c][0] = x3;

                rawPeak = std::max(rawPeak, std::abs(x3));
                float tp = std::max(std::abs(x1), std::abs(x2));
                // Evaluate Catmull-Rom at t = 0.25, 0.50, 0.75 between x1 and x2
                const float a = -0.5f * x0 + 1.5f * x1 - 1.5f * x2 + 0.5f * x3;
                const float b =  x0 - 2.5f * x1 + 2.0f * x2 - 0.5f * x3;
                const float d = -0.5f * x0 + 0.5f * x2;
                const float e =  x1;
                const float y25 = ((a * 0.25f + b) * 0.25f + d) * 0.25f + e;
                const float y50 = ((a * 0.50f + b) * 0.50f + d) * 0.50f + e;
                const float y75 = ((a * 0.75f + b) * 0.75f + d) * 0.75f + e;
                tp = std::max(tp, std::max(std::abs(y25), std::max(std::abs(y50), std::abs(y75))));
                sampleTp = std::max(sampleTp, tp);

                delay_[c][static_cast<size_t>(writePos_)] = x3;
            }

            // Feedback runaway breaker (only sustained full-scale screech)
            if (enableFeedbackBreaker) {
                if (rawPeak > kHotThresh) {
                    if (++feedbackHotCount_ >= feedbackLimitSamples_) {
                        feedbackTripped_ = true;
                    }
                } else {
                    feedbackHotCount_ = std::max(0, feedbackHotCount_ - 2);
                }
            }

            peakRing_[static_cast<size_t>(writePos_)] = sampleTp;
            // Find max true peak in lookahead window (lookahead ~96 samples = tiny L1 scan)
            float winPeak = ceiling_;
            for (int k = 0; k < bufSize_; ++k) {
                if (peakRing_[static_cast<size_t>(k)] > winPeak) {
                    winPeak = peakRing_[static_cast<size_t>(k)];
                }
            }

            const float targetGain = ceiling_ / std::max(winPeak, ceiling_);
            if (targetGain < gainSmooth_) {
                gainSmooth_ = attackCoeff_ * gainSmooth_ + (1.0f - attackCoeff_) * targetGain;
            } else {
                gainSmooth_ = releaseCoeff_ * gainSmooth_ + (1.0f - releaseCoeff_) * targetGain;
            }
            // Hard safety clamp on exact delayed sample
            int rPos = writePos_ - lookahead_;
            if (rPos < 0) rPos += bufSize_;

            float g = feedbackTripped_ ? 0.0f : gainSmooth_;
            minGain = std::min(minGain, g);

            for (int c = 0; c < nCh; ++c) {
                float y = delay_[c][static_cast<size_t>(rPos)] * g;
                // Brickwall safety guard against any sub-sample overshoot
                if (y > ceiling_) y = ceiling_;
                else if (y < -ceiling_) y = -ceiling_;
                chBufs[c][i] = y;
            }

            if (++writePos_ >= bufSize_) writePos_ = 0;
        }

        lastGrDb_ = (minGain < 0.9999f) ? (20.0f * std::log10(std::max(minGain, 1e-6f))) : 0.0f;
    }

private:
    double sampleRate_ = 48000.0;
    int maxCh_ = 2;
    float ceiling_ = 0.89125f;
    int lookahead_ = 96;
    int bufSize_ = 97;

    std::vector<float> delay_[8];
    float prevX_[8][3] = {};
    std::vector<float> peakRing_;
    int writePos_ = 0;

    float attackCoeff_ = 0.95f;
    float releaseCoeff_ = 0.999f;
    float env_ = 1.0f;
    float gainSmooth_ = 1.0f;
    float lastGrDb_ = 0.0f;

    int feedbackLimitSamples_ = 2400;
    int feedbackHotCount_ = 0;
    bool feedbackTripped_ = false;
};

}  // namespace spatial
