#pragma once

#include <algorithm>
#include <cmath>

#include "dsp/spatial_types.h"

namespace spatial {

// Dolby-Style Perceptual Volume Leveler (Single Unified Toggle Profile)
// Inspired by Dolby Volume / DAP Volume Leveler (Alan Seefeldt LDSP + DAP dvli/dvlo):
//  1. ITU-R BS.1770-4 K-weighted perceptual loudness measurement (exact bilinear transform
//     at any sample rate: 44.1 / 48 / 96 kHz).
//  2. Warm-tracked tri-timescale loudness detector (slow 2.0 s macro + medium 0.35 s phrase +
//     fast 0.06 s burst detector) so toggling ON mid-song glides in smoothly with ZERO overshoot!
//  3. Dolby DAP-style target loudness (-12.5 LUFS, slope 0.68, gentle +1.8 dB micro-dynamic
//     upward fullness): makes quiet dialogue, movies, and standard streaming music immediately
//     sound fuller, closer, and more consistent while taming sudden explosions/loud commercials.
//  4. Pre-OBR dry sidechain silence freeze (-54 LUFS) + smooth noise-floor boost taper
//     (-54..-38 LUFS): prevents OBR room reverb tails and mic hiss/room-tone from ever pumping.
//  5. Stereo-linked transparent soft-knee peak guard (-3.0 dBFS knee -> -1.2 dBFS ceiling):
//     preserves 100% of 3D binaural ITD/ILD cues and avoids hard clipping or false feedback trips.
class VolumeLeveler {
public:
    void prepare(double sampleRate) {
        sampleRate_ = sampleRate;
        computeKWeightingCoeffs(sampleRate);
        fastAlpha_ = static_cast<float>(1.0 - std::exp(-1.0 / (sampleRate * 0.060)));
        medAlpha_  = static_cast<float>(1.0 - std::exp(-1.0 / (sampleRate * 0.350)));
        slowAlpha_ = static_cast<float>(1.0 - std::exp(-1.0 / (sampleRate * 2.000)));
        gateAlpha_ = static_cast<float>(1.0 - std::exp(-1.0 / (sampleRate * 0.100)));
        gainAtk_   = static_cast<float>(1.0 - std::exp(-1.0 / (sampleRate * 0.035)));
        gainRel_   = static_cast<float>(1.0 - std::exp(-1.0 / (sampleRate * 0.480)));
        offDecay_  = static_cast<float>(std::exp(-1.0 / (sampleRate * 0.030)));
        peakAtk_   = static_cast<float>(1.0 - std::exp(-1.0 / (sampleRate * 0.0008)));
        peakRel_   = static_cast<float>(1.0 - std::exp(-1.0 / (sampleRate * 0.110)));
        seedLimitSamples_ = std::max(1, static_cast<int>(std::round(sampleRate * 0.150)));
        reset();
    }

    void reset() noexcept {
        for (int c = 0; c < 2; ++c) {
            wetShelf_[c].reset(); wetHpf_[c].reset();
            dryShelf_[c].reset(); dryHpf_[c].reset();
        }
        fastEnergy_ = 0.0f;
        medEnergy_  = 0.0f;
        slowEnergy_ = 0.0f;
        wetGateEnergy_ = 0.0f;
        dryGateEnergy_ = 0.0f;
        seedSamples_ = 0;
        currentGainDb_ = 0.0f;
        peakEnv_ = 0.0f;
        lastAppliedGainDb_ = 0.0f;
    }

    float lastGainDb() const noexcept { return lastAppliedGainDb_; }

    // Process stereo wet audio in-place using pre-OBR dry sidechain for silence/noise-floor gating.
    // Any non-Off LevelerStrength runs the single unified Dolby-style Volume Leveler profile.
    void process(float* wetL, float* wetR,
                 const float* drySideL, const float* drySideR,
                 int numSamples, LevelerStrength strength) noexcept {
        constexpr float kTargetLufs       = -11.5f;  // Dolby DAP headphone out_target feel (louder/fuller on normal media)
        constexpr float kMacroRatio       = 0.68f;   // Dolby DAX amount ~7/10
        constexpr float kBurstRatio       = 0.78f;   // Fast transient/explosion tamer
        constexpr float kMaxBoostDb       = 9.0f;
        constexpr float kMaxCutDb         = -10.0f;
        constexpr float kGateSilenceLufs  = -54.0f;
        // Exact linear power equivalent of kGateSilenceLufs: 10^((-54.0 + 0.691) / 10.0)
        constexpr float kGateSilenceLin   = 4.6676684e-6f;
        constexpr float kFloorFullLufs    = -38.0f;
        constexpr float kKneeStartDb      = -3.0f;   // Soft-knee peak guard onset
        constexpr float kKneeHeadroomDb   = 1.8f;    // Asymptotic ceiling = -1.2 dBFS (0.871)

        const bool enabled = (strength != LevelerStrength::Off);
        float blockLastDb = lastAppliedGainDb_;

        for (int i = 0; i < numSamples; ++i) {
            // 1. Always warm-track K-weighted wet & dry loudness so toggling ON mid-song is seamless
            const float kwL = static_cast<float>(wetHpf_[0].tick(wetShelf_[0].tick(wetL[i], shelf_), hpf_));
            const float kwR = static_cast<float>(wetHpf_[1].tick(wetShelf_[1].tick(wetR[i], shelf_), hpf_));
            const float wetE = kwL * kwL + kwR * kwR;

            const float kdL = static_cast<float>(dryHpf_[0].tick(dryShelf_[0].tick(drySideL[i], shelf_), hpf_));
            const float kdR = static_cast<float>(dryHpf_[1].tick(dryShelf_[1].tick(drySideR[i], shelf_), hpf_));
            const float dryE = kdL * kdL + kdR * kdR;

            wetGateEnergy_ += gateAlpha_ * (wetE - wetGateEnergy_);
            dryGateEnergy_ += gateAlpha_ * (dryE - dryGateEnergy_);
            const bool activeSignal = (dryGateEnergy_ > kGateSilenceLin);

            if (activeSignal) {
                if (seedSamples_ < seedLimitSamples_) {
                    // During initial 150 ms active settle, follow fast 100 ms RMS directly to eliminate cold-start overshoot
                    const float seed = std::max(wetGateEnergy_, 1e-12f);
                    fastEnergy_ = seed;
                    medEnergy_  = seed;
                    slowEnergy_ = seed;
                    ++seedSamples_;
                } else {
                    fastEnergy_ += fastAlpha_ * (wetE - fastEnergy_);
                    medEnergy_  += medAlpha_  * (wetE - medEnergy_);
                    slowEnergy_ += slowAlpha_ * (wetE - slowEnergy_);
                }
            }

            if (!enabled) {
                peakEnv_ *= (1.0f - peakRel_);
                if (currentGainDb_ != 0.0f) {
                    currentGainDb_ *= offDecay_;
                    if (std::abs(currentGainDb_) < 1e-3f) {
                        currentGainDb_ = 0.0f;
                    } else {
                        const float g = std::pow(10.0f, currentGainDb_ * 0.05f);
                        wetL[i] *= g;
                        wetR[i] *= g;
                    }
                }
                blockLastDb = currentGainDb_;
                continue;
            }

            // 2. Compute Dolby-style macro + micro-dynamic + burst desired gain when dry sidechain is active
            if (activeSignal) {
                const float dryLufs = -0.691f + 10.0f * std::log10(std::max(dryGateEnergy_, 1e-12f));
                const float progE = 0.58f * slowEnergy_ + 0.42f * medEnergy_;
                const float progLufs = -0.691f + 10.0f * std::log10(std::max(progE, 1e-12f));
                const float slowLufs = -0.691f + 10.0f * std::log10(std::max(slowEnergy_, 1e-12f));
                const float medLufs  = -0.691f + 10.0f * std::log10(std::max(medEnergy_, 1e-12f));
                const float fastLufs = -0.691f + 10.0f * std::log10(std::max(fastEnergy_, 1e-12f));

                // Smooth noise-floor boost taper (-54..-38 LUFS): never boost mic hiss/room floor
                const float floorScale = std::clamp(
                    (dryLufs - kGateSilenceLufs) / (kFloorFullLufs - kGateSilenceLufs), 0.0f, 1.0f);
                const float dynMaxBoost = kMaxBoostDb * floorScale;

                // Subtle upward phrase lift (Dolby fuller/closer musical detail on soft verses)
                float upwardDb = 0.0f;
                if (dryLufs > -42.0f) {
                    const float dipDb = std::clamp(slowLufs - medLufs - 1.5f, 0.0f, 9.0f);
                    upwardDb = dipDb * 0.20f * floorScale;
                }

                float desiredDb = (kTargetLufs - progLufs) * kMacroRatio + upwardDb;
                desiredDb = std::clamp(desiredDb, kMaxCutDb, dynMaxBoost);

                // Fast burst guard (catches sudden explosions / loud ad cuts without sluggish pumping)
                if (fastLufs > kTargetLufs + 1.5f) {
                    const float burstDb = std::clamp(
                        (kTargetLufs + 1.5f - fastLufs) * kBurstRatio, -12.0f, 0.0f);
                    desiredDb = std::min(desiredDb, burstDb);
                }

                const float coeff = (desiredDb < currentGainDb_) ? gainAtk_ : gainRel_;
                currentGainDb_ += coeff * (desiredDb - currentGainDb_);
            }
            // When dry sidechain is silent, freeze currentGainDb_ so OBR room tails never pump.

            // 3. Stereo-linked transparent soft-knee peak guard (preserves 3D binaural ITD/ILD!)
            const float gMacro = std::pow(10.0f, currentGainDb_ * 0.05f);
            const float candPeak = std::max(std::abs(wetL[i]), std::abs(wetR[i])) * gMacro;
            const float pCoeff = (candPeak > peakEnv_) ? peakAtk_ : peakRel_;
            peakEnv_ += pCoeff * (candPeak - peakEnv_);

            float peakTrimDb = 0.0f;
            if (peakEnv_ > 0.7079458f) {  // > -3.0 dBFS
                const float peakDb = 20.0f * std::log10(peakEnv_);
                const float excess = peakDb - kKneeStartDb;
                const float compressedExcess = (kKneeHeadroomDb * excess) / (kKneeHeadroomDb + excess);
                peakTrimDb = compressedExcess - excess;  // <= 0 dB, smoothly keeps peaks < -1.2 dBFS
            }

            const float totalDb = currentGainDb_ + peakTrimDb;
            const float gTotal = std::pow(10.0f, totalDb * 0.05f);
            wetL[i] *= gTotal;
            wetR[i] *= gTotal;
            blockLastDb = totalDb;
        }

        lastAppliedGainDb_ = blockLastDb;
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
    float fastAlpha_ = 0.0003f, medAlpha_ = 0.00006f, slowAlpha_ = 0.00001f, gateAlpha_ = 0.0002f;
    float gainAtk_ = 0.0006f, gainRel_ = 0.00004f, offDecay_ = 0.9993f;
    float peakAtk_ = 0.014f, peakRel_ = 0.00019f;
    float fastEnergy_ = 0.0f, medEnergy_ = 0.0f, slowEnergy_ = 0.0f;
    float wetGateEnergy_ = 0.0f, dryGateEnergy_ = 0.0f;
    int seedSamples_ = 0, seedLimitSamples_ = 7200;
    float currentGainDb_ = 0.0f;
    float peakEnv_ = 0.0f;
    float lastAppliedGainDb_ = 0.0f;
};

}  // namespace spatial
