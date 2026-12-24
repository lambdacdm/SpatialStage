#pragma once

#include <algorithm>
#include <cmath>

#include "dsp/spatial_types.h"

namespace spatial {

// Dolby-Style Volume Leveler with Pre-OBR Dry Sidechain Silence Gate.
//  - Runs POST-Spatializer (right before hidden True-Peak safety limiter) so it
//    automatically compensates for EQ Auto-Preamp and mode changes.
//  - Computes dynamic BS.1770 K-weighting biquads from analog prototype for ANY
//    sample rate (44.1 / 48 / 96 kHz — no hardcoded 48 kHz coefficients!).
//  - Driven by Pre-OBR dry sidechain gate (-55 LUFS): freezes upward release
//    during pauses so OBR's decaying room reverb tails NEVER pump!
class VolumeLeveler {
public:
    void prepare(double sampleRate) {
        sampleRate_ = sampleRate;
        computeKWeightingCoeffs(sampleRate);
        fastAlpha_ = static_cast<float>(1.0 - std::exp(-1.0 / (sampleRate * 0.400)));
        slowAlpha_ = static_cast<float>(1.0 - std::exp(-1.0 / (sampleRate * 2.500)));
        gateAlpha_ = static_cast<float>(1.0 - std::exp(-1.0 / (sampleRate * 0.120)));
        gainAtk_   = static_cast<float>(1.0 - std::exp(-1.0 / (sampleRate * 0.080)));
        gainRel_   = static_cast<float>(1.0 - std::exp(-1.0 / (sampleRate * 0.650)));
        reset();
    }

    void reset() noexcept {
        for (int c = 0; c < 2; ++c) {
            wetShelf_[c].reset(); wetHpf_[c].reset();
            dryShelf_[c].reset(); dryHpf_[c].reset();
        }
        fastEnergy_ = 1e-6f;
        slowEnergy_ = 1e-6f;
        dryGateEnergy_ = 0.0f;
        currentGainDb_ = 0.0f;
    }

    float lastGainDb() const noexcept { return currentGainDb_; }

    // Process stereo (or 2-ch) wet audio in-place using pre-OBR dry sidechain for silence gating.
    void process(float* wetL, float* wetR,
                 const float* drySideL, const float* drySideR,
                 int numSamples, LevelerStrength strength) noexcept {
        if (strength == LevelerStrength::Off) {
            // Smoothly return gain to 0 dB
            for (int i = 0; i < numSamples; ++i) {
                currentGainDb_ *= 0.998f;
                const float g = std::pow(10.0f, currentGainDb_ * 0.05f);
                wetL[i] *= g;
                wetR[i] *= g;
            }
            if (std::abs(currentGainDb_) < 1e-3f) currentGainDb_ = 0.0f;
            return;
        }

        // Strength profiles (Target = -16 LUFS)
        float ratio = 0.45f, maxBoostDb = 5.0f, maxCutDb = -9.0f;
        if (strength == LevelerStrength::Light)  { ratio = 0.30f; maxBoostDb = 3.5f; maxCutDb = -6.0f; }
        if (strength == LevelerStrength::Strong) { ratio = 0.65f; maxBoostDb = 8.0f; maxCutDb = -12.0f; }
        constexpr float kTargetLufs = -16.0f;
        constexpr float kGateThreshEnergy = 3.162e-6f; // ~ -55 LUFS

        for (int i = 0; i < numSamples; ++i) {
            // K-weighted wet measurement
            const float kwL = static_cast<float>(wetHpf_[0].tick(wetShelf_[0].tick(wetL[i], shelf_), hpf_));
            const float kwR = static_cast<float>(wetHpf_[1].tick(wetShelf_[1].tick(wetR[i], shelf_), hpf_));
            const float wetE = kwL * kwL + kwR * kwR;

            // K-weighted dry sidechain for silence gate
            const float kdL = static_cast<float>(dryHpf_[0].tick(dryShelf_[0].tick(drySideL[i], shelf_), hpf_));
            const float kdR = static_cast<float>(dryHpf_[1].tick(dryShelf_[1].tick(drySideR[i], shelf_), hpf_));
            const float dryE = kdL * kdL + kdR * kdR;

            dryGateEnergy_ += gateAlpha_ * (dryE - dryGateEnergy_);
            const bool activeSignal = (dryGateEnergy_ > kGateThreshEnergy);

            if (activeSignal) {
                fastEnergy_ += fastAlpha_ * (wetE - fastEnergy_);
                slowEnergy_ += slowAlpha_ * (wetE - slowEnergy_);
                const float blendedE = 0.65f * slowEnergy_ + 0.35f * fastEnergy_;
                const float lufs = -0.691f + 10.0f * std::log10(std::max(blendedE, 1e-12f));

                float desiredDb = (kTargetLufs - lufs) * ratio;
                desiredDb = std::clamp(desiredDb, maxCutDb, maxBoostDb);
                const float coeff = (desiredDb < currentGainDb_) ? gainAtk_ : gainRel_;
                currentGainDb_ += coeff * (desiredDb - currentGainDb_);
            }
            // When dry sidechain is silent, freeze currentGainDb_ (prevents reverb-tail pumping!)

            const float g = std::pow(10.0f, currentGainDb_ * 0.05f);
            wetL[i] *= g;
            wetR[i] *= g;
        }
    }

private:
    struct Biquad { double b0 = 1, b1 = 0, b2 = 0, a1 = 0, a2 = 0; };
    struct State {
        double z1 = 0, z2 = 0;
        void reset() noexcept { z1 = z2 = 0; }
        inline double tick(double x, const Biquad& c) noexcept {
            const double y = c.b0 * x + z1;
            z1 = c.b1 * x - c.a1 * y + z2;
            z2 = c.b2 * x - c.a2 * y;
            return y;
        }
    };

    void computeKWeightingCoeffs(double fs) {
        // ITU-R BS.1770-4 Stage 1 (+4.0 dB high-shelf @ 1681.97 Hz, Q = 0.707175)
        constexpr double kPi = 3.14159265358979323846;
        {
            const double db = 3.999843853973347;
            const double f0 = 1681.974450955533;
            const double Q  = 0.7071752369554196;
            const double K  = std::tan(kPi * f0 / fs);
            const double Vh = std::pow(10.0, db / 20.0);
            const double Vb = std::pow(Vh, 0.4996667741545416);
            const double a0 = 1.0 + K / Q + K * K;
            shelf_.b0 = (Vh + Vb * K / Q + K * K) / a0;
            shelf_.b1 = 2.0 * (K * K - Vh) / a0;
            shelf_.b2 = (Vh - Vb * K / Q + K * K) / a0;
            shelf_.a1 = 2.0 * (K * K - 1.0) / a0;
            shelf_.a2 = (1.0 - K / Q + K * K) / a0;
        }
        // ITU-R BS.1770-4 Stage 2 (RLB 2nd-order HPF @ 38.135 Hz, Q = 0.500327)
        {
            const double f0 = 38.13547087602444;
            const double Q  = 0.5003270373238773;
            const double K  = std::tan(kPi * f0 / fs);
            const double a0 = 1.0 + K / Q + K * K;
            hpf_.b0 = 1.0 / a0;
            hpf_.b1 = -2.0 / a0;
            hpf_.b2 = 1.0 / a0;
            hpf_.a1 = 2.0 * (K * K - 1.0) / a0;
            hpf_.a2 = (1.0 - K / Q + K * K) / a0;
        }
    }

    double sampleRate_ = 48000.0;
    Biquad shelf_{}, hpf_{};
    State wetShelf_[2], wetHpf_[2], dryShelf_[2], dryHpf_[2];
    float fastAlpha_ = 0.0001f, slowAlpha_ = 0.00001f, gateAlpha_ = 0.0002f;
    float gainAtk_ = 0.001f, gainRel_ = 0.0001f;
    float fastEnergy_ = 1e-6f, slowEnergy_ = 1e-6f, dryGateEnergy_ = 0.0f;
    float currentGainDb_ = 0.0f;
};

}  // namespace spatial
