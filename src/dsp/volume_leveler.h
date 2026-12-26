#pragma once

#include <algorithm>
#include <cmath>

#include "dsp/spatial_types.h"

namespace spatial {

// Lightweight Transparent -14 LUFS Perceptual Volume Leveler (Zero-Latency, Low-CPU)
// Design goals:
//  1. 0% CPU & 100% bit-exact bypass when Off (returns immediately after smooth 30 ms ramp-out).
//  2. -14.0 LUFS broadcast/streaming reference with a smooth C1 deadzone ([-16.5, -11.5] LUFS =
//     exact 0.00 dB gain, 1.0f bit-exact passthrough): normal Spotify/YouTube/Bilibili music and
//     videos sound virtually untouched with zero pumping or timbre shift.
//  3. Quiet dialogue / distant footsteps (-26..-32 LUFS) are smoothly lifted (+5..+9 dB) while
//     sudden loud ads/explosions (> -9.5 LUFS) are tamed without hijacking steady-state music.
//  4. ITU-R BS.1770-4 K-weighted measurement (exact bilinear transform at 44.1 / 48 / 96 kHz),
//     dB-domain 2.0 s slow tracker blended with 400 ms momentary power (fast 20 dB drop recovery),
//     and 32-sample sub-block control evaluation (150x fewer transcendentals, linear gain ramp).
//  5. Pre-OBR dry sidechain silence freeze (-54 LUFS) + smooth noise-floor boost taper (-54..-38
//     LUFS) + boost-only linear-domain soft-knee peak guard (-2.0 -> -1.1 dBFS, 0 log/pow per
//     sample) preserving 100% of 3D binaural ITD/ILD cues and downstream lookahead limiter headroom.
class VolumeLeveler {
public:
    void prepare(double sampleRate) {
        sampleRate_ = sampleRate;
        computeKWeightingCoeffs(sampleRate);
        fastAlpha_      = static_cast<float>(1.0 - std::exp(-1.0 / (sampleRate * 0.060)));
        medAlpha_       = static_cast<float>(1.0 - std::exp(-1.0 / (sampleRate * 0.400)));
        gateAlpha_      = static_cast<float>(1.0 - std::exp(-1.0 / (sampleRate * 0.100)));
        dryGateRel_     = static_cast<float>(1.0 - std::exp(-1.0 / (sampleRate * 0.020)));
        slowDbAlpha_    = static_cast<float>(1.0 - std::exp(-static_cast<double>(kCtrlHop) / (sampleRate * 2.000)));
        gainAtkBlock_   = static_cast<float>(1.0 - std::exp(-static_cast<double>(kCtrlHop) / (sampleRate * 0.050)));
        gainRelBlock_   = static_cast<float>(1.0 - std::exp(-static_cast<double>(kCtrlHop) / (sampleRate * 0.600)));
        peakAtk_        = static_cast<float>(1.0 - std::exp(-1.0 / (sampleRate * 0.0008)));
        peakRel_        = static_cast<float>(1.0 - std::exp(-1.0 / (sampleRate * 0.110)));
        seedLimitSamples_ = std::max(1, static_cast<int>(std::round(sampleRate * 0.150)));
        offRampTotal_     = std::max(1, static_cast<int>(std::round(sampleRate * 0.030)));
        reset();
    }

    void reset() noexcept {
        resetDetectorsOnly();
        wasEnabled_ = false;
        currentGainDb_ = 0.0f;
        gCur_ = 1.0f;
        gTarget_ = 1.0f;
        gStep_ = 0.0f;
        offRampRem_ = 0;
        offRampStep_ = 0.0f;
        lastAppliedGainLin_ = 1.0f;
        lastAppliedGainDb_ = 0.0f;
    }

    float lastGainDb() const noexcept { return lastAppliedGainDb_; }

    // Process stereo wet audio in-place using pre-OBR dry sidechain for silence/noise-floor gating.
    void process(float* wetL, float* wetR,
                 const float* drySideL, const float* drySideR,
                 int numSamples, LevelerStrength strength) noexcept {
        if (numSamples <= 0) return;

        const bool enabled = (strength != LevelerStrength::Off);

        // 1. Steady-state OFF fast bypass: 0 FLOPs, 0% CPU, 100% bit-exact untouched audio!
        if (!enabled && !wasEnabled_ && offRampRem_ == 0 && gCur_ == 1.0f && currentGainDb_ == 0.0f) {
            lastAppliedGainLin_ = 1.0f;
            lastAppliedGainDb_ = 0.0f;
            return;
        }

        // 2. Smooth click-free ON -> OFF transition (absorbs any active boost-peak-guard GR!)
        if (!enabled) {
            if (wasEnabled_) {
                wasEnabled_ = false;
                peakEnv_ = 0.0f;
                gCur_ = std::max(1e-4f, lastAppliedGainLin_);
                if (std::abs(gCur_ - 1.0f) < 1e-4f) {
                    gCur_ = 1.0f;
                    gTarget_ = 1.0f;
                    gStep_ = 0.0f;
                    currentGainDb_ = 0.0f;
                    offRampRem_ = 0;
                    lastAppliedGainLin_ = 1.0f;
                    lastAppliedGainDb_ = 0.0f;
                    return;
                }
                offRampRem_ = offRampTotal_;
                offRampStep_ = (1.0f - gCur_) / static_cast<float>(offRampRem_);
            }

            if (offRampRem_ > 0) {
                const int nRamp = std::min(offRampRem_, numSamples);
                const bool stereoDistinct = (wetR != wetL);
                for (int i = 0; i < nRamp; ++i) {
                    gCur_ += offRampStep_;
                    wetL[i] *= gCur_;
                    if (stereoDistinct) wetR[i] *= gCur_;
                }
                offRampRem_ -= nRamp;
                if (offRampRem_ == 0) {
                    gCur_ = 1.0f;
                    gTarget_ = 1.0f;
                    gStep_ = 0.0f;
                    currentGainDb_ = 0.0f;
                    lastAppliedGainLin_ = 1.0f;
                    lastAppliedGainDb_ = 0.0f;
                } else {
                    lastAppliedGainLin_ = gCur_;
                    currentGainDb_ = 20.0f * std::log10(std::max(gCur_, 1e-4f));
                    lastAppliedGainDb_ = currentGainDb_;
                }
            } else {
                gCur_ = 1.0f;
                gTarget_ = 1.0f;
                gStep_ = 0.0f;
                currentGainDb_ = 0.0f;
                lastAppliedGainLin_ = 1.0f;
                lastAppliedGainDb_ = 0.0f;
            }
            return;
        }

        // 3. Click-free OFF -> ON transition (preserves gCur_ if toggled back ON mid-off-ramp!)
        if (!wasEnabled_) {
            resetDetectorsOnly();
            offRampRem_ = 0;
            offRampStep_ = 0.0f;
            currentGainDb_ = (gCur_ == 1.0f) ? 0.0f : 20.0f * std::log10(std::max(gCur_, 1e-4f));
            gTarget_ = gCur_;
            gStep_ = 0.0f;
            wasEnabled_ = true;
        }

        constexpr float kTargetLufs      = -14.0f;
        constexpr float kDeadzoneDb      = 2.5f;   // [-16.5, -11.5] LUFS -> exact 0.00 dB (bit-exact passthrough!)
        constexpr float kKneeDb          = 2.0f;   // Smooth C1 quadratic knee transitioning into compression slope
        constexpr float kUpRatio         = 0.60f;
        constexpr float kDownRatio       = 0.65f;
        constexpr float kBurstThreshLufs = -9.5f;  // Outside deadzone ceiling; never hijacks steady-state loud music
        constexpr float kBurstRatio      = 0.65f;
        constexpr float kMaxBoostDb      = 9.0f;
        constexpr float kMaxCutDb        = -10.0f;
        constexpr float kGateSilenceLufs = -54.0f;
        // Exact linear power equivalent of kGateSilenceLufs: 10^((-54.0 + 0.691) / 10.0)
        constexpr float kGateSilenceLin  = 4.6676684e-6f;
        constexpr float kFloorFullLufs   = -38.0f;
        // Boost-only linear-domain soft-knee peak guard: -2.0 dBFS knee -> -1.1 dBFS asymptotic ceiling
        constexpr float kPeakKneeLin     = 0.7943282f;
        constexpr float kPeakHeadroom    = 0.0867207f; // ceiling = 0.8810489f (-1.10 dBFS << 0.966 breaker)
        constexpr float kLn10Div20       = 0.11512925465f;

        const bool stereoDistinct = (wetR != wetL);
        float lastLin = lastAppliedGainLin_;
        int pos = 0;

        while (pos < numSamples) {
            if (ctrlRem_ == 0) {
                // Exact snap eliminates floating-point ramp drift and guarantees exact 1.0f in deadzone
                gCur_ = gTarget_;
                flushDenormals();

                // Update target loudness gain at 32-sample control rate (only after 150 ms unbiased active seed)
                if (seedSamples_ >= seedLimitSamples_ && dryGateEnergy_ > kGateSilenceLin) {
                    const float dryLufs  = -0.691f + 10.0f * std::log10(std::max(dryGateEnergy_, 1e-12f));
                    const float medLufs  = -0.691f + 10.0f * std::log10(std::max(medEnergy_, 1e-12f));
                    const float fastLufs = -0.691f + 10.0f * std::log10(std::max(fastEnergy_, 1e-12f));

                    // dB-domain 2.0 s slow tracker avoids linear-power decay stall on 20 dB drops
                    slowLufs_ += slowDbAlpha_ * (medLufs - slowLufs_);
                    const float progLufs = 0.60f * slowLufs_ + 0.40f * medLufs;

                    // Smooth C1 deadzone around -14.0 LUFS
                    const float err = kTargetLufs - progLufs;
                    const float absErr = std::abs(err);
                    float eff = 0.0f;
                    if (absErr > kDeadzoneDb) {
                        if (absErr < kDeadzoneDb + kKneeDb) {
                            const float d = absErr - kDeadzoneDb;
                            eff = (d * d) / (2.0f * kKneeDb);
                        } else {
                            eff = (absErr - kDeadzoneDb) - 0.5f * kKneeDb;
                        }
                    }

                    // Noise-floor boost taper (-54..-38 LUFS) prevents lifting mic hiss/room tone
                    const float floorScale = std::clamp(
                        (dryLufs - kGateSilenceLufs) / (kFloorFullLufs - kGateSilenceLufs), 0.0f, 1.0f);
                    const float dynMaxBoost = kMaxBoostDb * floorScale;

                    float rawDesiredDb = (err >= 0.0f) ? (eff * kUpRatio) : (-eff * kDownRatio);
                    rawDesiredDb = std::clamp(rawDesiredDb, kMaxCutDb, kMaxBoostDb);

                    // Fast burst guard catches sudden explosions/ads without hijacking steady-state loud tracks
                    if (fastLufs > kBurstThreshLufs) {
                        const float burstDb = std::clamp(
                            (kBurstThreshLufs - fastLufs) * kBurstRatio, -12.0f, 0.0f);
                        rawDesiredDb = std::min(rawDesiredDb, burstDb);
                    }

                    const float desiredDb = std::min(rawDesiredDb, dynMaxBoost);
                    // Use fast attack only when louder audio demands lower gain; floor-taper reduction glides slowly
                    // so phrase endings / OBR reverb tails freeze cleanly instead of ducking!
                    const bool louderDemand = (rawDesiredDb < currentGainDb_);
                    const float coeff = louderDemand ? gainAtkBlock_ : gainRelBlock_;
                    currentGainDb_ += coeff * (desiredDb - currentGainDb_);
                    if (desiredDb == 0.0f && std::abs(currentGainDb_) < 1e-3f) {
                        currentGainDb_ = 0.0f;
                    }
                }
                // When dry sidechain is silent, freeze currentGainDb_ so OBR room tails never pump.

                gTarget_ = (currentGainDb_ == 0.0f) ? 1.0f : std::exp(currentGainDb_ * kLn10Div20);
                gStep_ = (gTarget_ - gCur_) * (1.0f / static_cast<float>(kCtrlHop));
                ctrlRem_ = kCtrlHop;
            }

            const int chunk = std::min(ctrlRem_, numSamples - pos);
            for (int j = 0; j < chunk; ++j) {
                const int i = pos + j;
                const float inL = wetL[i];
                const float inR = wetR[i];

                // ITU-R BS.1770-4 K-weighted stereo power (wet + pre-OBR dry sidechain)
                const float kwL = static_cast<float>(wetHpf_[0].tick(wetShelf_[0].tick(inL, shelf_), hpf_));
                const float kwR = static_cast<float>(wetHpf_[1].tick(wetShelf_[1].tick(inR, shelf_), hpf_));
                const float wetE = kwL * kwL + kwR * kwR;

                const float kdL = static_cast<float>(dryHpf_[0].tick(dryShelf_[0].tick(drySideL[i], shelf_), hpf_));
                const float kdR = static_cast<float>(dryHpf_[1].tick(dryShelf_[1].tick(drySideR[i], shelf_), hpf_));
                const float dryE = kdL * kdL + kdR * kdR;

                wetGateEnergy_ += gateAlpha_ * (wetE - wetGateEnergy_);
                const float dgCoeff = (dryE > dryGateEnergy_) ? gateAlpha_ : dryGateRel_;
                dryGateEnergy_ += dgCoeff * (dryE - dryGateEnergy_);

                if (dryGateEnergy_ > kGateSilenceLin) {
                    if (seedSamples_ < seedLimitSamples_) {
                        seedEnergySum_ += static_cast<double>(wetE);
                        ++seedSamples_;
                        if (seedSamples_ == seedLimitSamples_) {
                            const float meanE = std::max(
                                static_cast<float>(seedEnergySum_ / static_cast<double>(seedSamples_)), 1e-12f);
                            fastEnergy_ = meanE;
                            medEnergy_  = meanE;
                            slowLufs_   = -0.691f + 10.0f * std::log10(meanE);
                        }
                    } else {
                        fastEnergy_ += fastAlpha_ * (wetE - fastEnergy_);
                        medEnergy_  += medAlpha_  * (wetE - medEnergy_);
                    }
                }

                gCur_ += gStep_;

                // Boost-headroom linear-domain soft-knee peak guard (0 log10/pow per sample!)
                // Inside deadzone (gCur_ == 1.0f), peaks pass 100% bit-exact untouched.
                const float candPeak = std::max(std::abs(inL), std::abs(inR)) * gCur_;
                const float pCoeff = (candPeak > peakEnv_) ? peakAtk_ : peakRel_;
                peakEnv_ += pCoeff * (candPeak - peakEnv_);

                float gTotal = gCur_;
                if (gCur_ > 1.0f && peakEnv_ > kPeakKneeLin) {
                    const float excess = peakEnv_ - kPeakKneeLin;
                    const float y = kPeakKneeLin + (kPeakHeadroom * excess) / (kPeakHeadroom + excess);
                    gTotal = std::max(1.0f, gCur_ * (y / peakEnv_));
                }

                if (gTotal != 1.0f) {
                    wetL[i] = inL * gTotal;
                    if (stereoDistinct) wetR[i] = inR * gTotal;
                }
                lastLin = gTotal;
            }

            pos += chunk;
            ctrlRem_ -= chunk;
        }

        lastAppliedGainLin_ = lastLin;
        lastAppliedGainDb_ = (lastLin == 1.0f) ? 0.0f : 20.0f * std::log10(std::max(lastLin, 1e-4f));
    }

private:
    static constexpr int kCtrlHop = 32;

    struct Biquad { double b0 = 1, b1 = 0, b2 = 0, a1 = 0, a2 = 0; };
    struct State {
        double z1 = 0, z2 = 0;
        void reset() noexcept { z1 = z2 = 0; }
        void flushDenormal() noexcept {
            if (std::abs(z1) < 1e-25) z1 = 0.0;
            if (std::abs(z2) < 1e-25) z2 = 0.0;
        }
        inline double tick(double x, const Biquad& c) noexcept {
            const double y = c.b0 * x + z1;
            z1 = c.b1 * x - c.a1 * y + z2;
            z2 = c.b2 * x - c.a2 * y;
            return y;
        }
    };

    void resetDetectorsOnly() noexcept {
        for (int c = 0; c < 2; ++c) {
            wetShelf_[c].reset(); wetHpf_[c].reset();
            dryShelf_[c].reset(); dryHpf_[c].reset();
        }
        fastEnergy_ = 0.0f;
        medEnergy_ = 0.0f;
        slowLufs_ = -14.0f;
        wetGateEnergy_ = 0.0f;
        dryGateEnergy_ = 0.0f;
        seedSamples_ = 0;
        seedEnergySum_ = 0.0;
        peakEnv_ = 0.0f;
        ctrlRem_ = 0;
    }

    void flushDenormals() noexcept {
        for (int c = 0; c < 2; ++c) {
            wetShelf_[c].flushDenormal(); wetHpf_[c].flushDenormal();
            dryShelf_[c].flushDenormal(); dryHpf_[c].flushDenormal();
        }
        if (fastEnergy_ < 1e-18f) fastEnergy_ = 0.0f;
        if (medEnergy_ < 1e-18f) medEnergy_ = 0.0f;
        if (wetGateEnergy_ < 1e-18f) wetGateEnergy_ = 0.0f;
        if (dryGateEnergy_ < 1e-18f) dryGateEnergy_ = 0.0f;
        if (peakEnv_ < 1e-6f) peakEnv_ = 0.0f;
    }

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
    float fastAlpha_ = 0.0003f, medAlpha_ = 0.00005f, gateAlpha_ = 0.0002f, dryGateRel_ = 0.0010f;
    float slowDbAlpha_ = 0.00033f, gainAtkBlock_ = 0.013f, gainRelBlock_ = 0.0011f;
    float peakAtk_ = 0.014f, peakRel_ = 0.00019f;
    float fastEnergy_ = 0.0f, medEnergy_ = 0.0f, slowLufs_ = -14.0f;
    float wetGateEnergy_ = 0.0f, dryGateEnergy_ = 0.0f;
    int seedSamples_ = 0, seedLimitSamples_ = 7200;
    double seedEnergySum_ = 0.0;
    bool wasEnabled_ = false;
    float currentGainDb_ = 0.0f;
    float gCur_ = 1.0f, gTarget_ = 1.0f, gStep_ = 0.0f;
    int ctrlRem_ = 0;
    int offRampTotal_ = 1440, offRampRem_ = 0;
    float offRampStep_ = 0.0f;
    float peakEnv_ = 0.0f;
    float lastAppliedGainLin_ = 1.0f;
    float lastAppliedGainDb_ = 0.0f;
};

}  // namespace spatial
