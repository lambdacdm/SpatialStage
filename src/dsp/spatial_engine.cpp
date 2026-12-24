#include "dsp/spatial_engine.h"

#include <algorithm>
#include <cmath>
#include <cstring>

#if defined(_M_X64) || defined(__x86_64__) || defined(_M_IX86) || defined(__i386__)
#include <pmmintrin.h>
#include <xmmintrin.h>
#endif

namespace spatial {

void SpatialEngine::enableAudioThreadFtzDaz() noexcept {
#if defined(_M_X64) || defined(__x86_64__) || defined(_M_IX86) || defined(__i386__)
    _MM_SET_FLUSH_ZERO_MODE(_MM_FLUSH_ZERO_ON);
    _MM_SET_DENORMALS_ZERO_MODE(_MM_DENORMALS_ZERO_ON);
#endif
}

bool SpatialEngine::prepare(int sampleRate) {
    sampleRate_ = sampleRate;
    if (!obrPool_.prepare(sampleRate, kBlockSize)) {
        return false;
    }

    upmixers_[0].prepare(sampleRate, LatencyMode::VideoLowLatency, kBlockSize);
    upmixers_[1].prepare(sampleRate, LatencyMode::MusicBalanced,   kBlockSize);
    upmixers_[2].prepare(sampleRate, LatencyMode::MusicHighRes,    kBlockSize);
    upmixers_[0].setRoomCalibrations(obrPool_);
    upmixers_[1].setRoomCalibrations(obrPool_);
    upmixers_[2].setRoomCalibrations(obrPool_);
    WideStage3OAUpmixer::computeCenterBloomSH3(0.00f, subBloomSH_);
    curSubBloomK_ = 0.00f;

    lr4_.prepare(sampleRate, 100.0f, 16384);
    eq_.prepare(sampleRate);
    leveler_.prepare(sampleRate);
    limiter_.prepare(sampleRate, 8, -1.0f, 1.0f);

#ifdef SPATIALSTAGE_INTERNAL_AB_BENCH
    earyRef_.prepare(sampleRate, (sampleRate > 64000) ? 2048 : 1024, kBlockSize);
#endif

    dryRingL_.assign(kDryDelayMax, 0.0f);
    dryRingR_.assign(kDryDelayMax, 0.0f);
    dryRingWrite_ = 0;

    for (int c = 0; c < kMaxCh; ++c) workInPtrs_[c] = workIn_[c].data();
    for (int q = 0; q < 16; ++q) {
        shAmbPtrs_[q] = shAmb_[q].data();
        shDirPtrs_[q] = shDir_[q].data();
    }
    for (int c = 0; c < 8; ++c) earyWin8Ptrs_[c] = earyWin8_[c].data();

    transitionFadeTotal_ = std::max(64, sampleRate / 100); // 10 ms
    reset();
    return true;
}

void SpatialEngine::reset() noexcept {
    obrPool_.clearAllStates();
    for (auto& u : upmixers_) u.reset();
    lr4_.reset();
    eq_.reset();
    leveler_.reset();
    limiter_.reset();
#ifdef SPATIALSTAGE_INTERNAL_AB_BENCH
    earyRef_.reset();
#endif
    std::fill(dryRingL_.begin(), dryRingL_.end(), 0.0f);
    std::fill(dryRingR_.begin(), dryRingR_.end(), 0.0f);
    dryRingWrite_ = 0;
    detectedNativeSurround_ = false;
    detectedIs51_ = false;
    surroundActiveBlocks_ = 0;
    surroundSilentBlocks_ = 0;
    transitionFadeSamples_ = 0;
    directDrainBlocks_ = 0;
    inRmsAcc_ = 0.0f;
    outRmsAcc_ = 0.0f;
}

void SpatialEngine::setModeCalibrationDb(EngineMode mode, RoomProfile room, float gainDb) noexcept {
    const int m = static_cast<int>(mode);
    const int r = static_cast<int>(room);
    if (m >= 0 && m < 4 && r >= 0 && r < 3) {
        modeTrimDb_[m][r] = gainDb;
    }
}

float SpatialEngine::getModeCalibrationDb(EngineMode mode, RoomProfile room) const noexcept {
    const int m = static_cast<int>(mode);
    const int r = static_cast<int>(room);
    if (m >= 0 && m < 4 && r >= 0 && r < 3) return modeTrimDb_[m][r];
    return 0.0f;
}

int SpatialEngine::currentAlgoLatencySamples() const noexcept {
    const int limDelay = limiter_.latencySamples();
    if (activeParams_.bypassAllEffects) return limDelay;

    const int obrPeak = obrPool_.measuredDirectPeakDelay();
    if (detectedNativeSurround_) return obrPeak + limDelay;

    switch (activeParams_.engineMode) {
        case EngineMode::VirtualStereo20:
            return obrPeak + limDelay;
        case EngineMode::EaryRef:
#ifdef SPATIALSTAGE_INTERNAL_AB_BENCH
            return earyRef_.latencySamples() + obrPeak + limDelay;
#else
            return obrPeak + limDelay;
#endif
        case EngineMode::WideStage3OA:
        case EngineMode::WideStage71OBR:
        default: {
            const int lm = std::clamp(static_cast<int>(activeParams_.latencyMode), 0, 2);
            return upmixers_[lm].latencySamples() + obrPeak + limDelay;
        }
    }
}

void SpatialEngine::updateInputDetector(const float* const* inCh, int numInCh, const SpatialParams& p) noexcept {
    if (numInCh < 6 || p.inputOverride == InputOverride::ForceStereoUpmix) {
        detectedNativeSurround_ = false;
        detectedIs51_ = false;
        surroundActiveBlocks_ = 0;
        surroundSilentBlocks_ = 0;
        return;
    }
    if (p.inputOverride == InputOverride::ForceNativeSurround) {
        detectedNativeSurround_ = true;
        detectedIs51_ = (numInCh == 6);
        return;
    }

    // Measure RMS across channels 2..numInCh-1 (C, LFE, RL, RR, SL, SR)
    double sumSur = 0.0;
    double sumRLRR = 0.0, sumSLSR = 0.0;
    const int nUse = std::min(numInCh, 8);
    for (int c = 2; c < nUse; ++c) {
        double chE = 0.0;
        const float* s = inCh[c];
        for (int i = 0; i < kBlockSize; ++i) chE += static_cast<double>(s[i]) * s[i];
        sumSur += chE;
        if (c == 4 || c == 5) sumRLRR += chE;
        if (c == 6 || c == 7) sumSLSR += chE;
    }
    const double meanSq = sumSur / static_cast<double>((nUse - 2) * kBlockSize);
    // -65 dBFS RMS threshold (~3.16e-7 power) prevents 16-bit dither false triggers
    constexpr double kActivePowerThresh = 3.16e-7;
    const int blocksFor150ms = std::max(2, static_cast<int>(std::round(0.150 * sampleRate_ / kBlockSize)));
    const int blocksFor20s   = std::max(100, static_cast<int>(std::round(20.0 * sampleRate_ / kBlockSize)));

    if (meanSq > kActivePowerThresh) {
        surroundSilentBlocks_ = 0;
        if (++surroundActiveBlocks_ >= blocksFor150ms) {
            detectedNativeSurround_ = true;
            // Detect 5.1-in-7.1 cleanly: if ch 6,7 (SL/SR) are silent while ch 4,5 (RL/RR) carry surround
            detectedIs51_ = (numInCh == 6) || (sumRLRR > kActivePowerThresh * kBlockSize && sumSLSR < kActivePowerThresh * 0.01 * kBlockSize);
        }
    } else {
        surroundActiveBlocks_ = 0;
        if (detectedNativeSurround_) {
            if (++surroundSilentBlocks_ >= blocksFor20s) {
                detectedNativeSurround_ = false;
                detectedIs51_ = false;
                surroundSilentBlocks_ = 0;
            }
        }
    }
}

void SpatialEngine::writeDryDelay(const float* inL, const float* inR,
                                  float* delL, float* delR, int delaySamples) noexcept {
    const int d = std::clamp(delaySamples, 0, kDryDelayMax - 1);
    int w = dryRingWrite_;
    for (int i = 0; i < kBlockSize; ++i) {
        dryRingL_[static_cast<size_t>(w)] = inL[i];
        dryRingR_[static_cast<size_t>(w)] = inR[i];
        int r = w - d;
        if (r < 0) r += kDryDelayMax;
        delL[i] = dryRingL_[static_cast<size_t>(r)];
        delR[i] = dryRingR_[static_cast<size_t>(r)];
        if (++w >= kDryDelayMax) w = 0;
    }
    dryRingWrite_ = w;
}

void SpatialEngine::processStereoBlock(const float* inL, const float* inR,
                                       float* outL, float* outR) noexcept {
    const float* inPtrs[2] = {inL, inR};
    float* outPtrs[2] = {outL, outR};
    processBlock(inPtrs, 2, outPtrs, 2);
}

void SpatialEngine::processBlock(const float* const* inCh, int numInCh,
                                 float* const* outCh, int numOutCh) noexcept {
    const SpatialParams& p = paramsBuf_.read();
    activeParams_ = p;

    const int nIn = std::clamp(numInCh, 1, kMaxCh);
    const int nOut = std::clamp(numOutCh, 1, kMaxCh);

    // 1. Copy inputs to local scratch & meter input peak/RMS
    float pkInL = 0.0f, pkInR = 0.0f;
    double sqIn = 0.0;
    for (int c = 0; c < nIn; ++c) {
        std::memcpy(workIn_[c].data(), inCh[c], sizeof(float) * kBlockSize);
    }
    if (nIn == 1) {
        std::memcpy(workIn_[1].data(), inCh[0], sizeof(float) * kBlockSize);
    }
    for (int c = std::max(nIn, 2); c < kMaxCh; ++c) {
        std::memset(workIn_[c].data(), 0, sizeof(float) * kBlockSize);
    }
    for (int i = 0; i < kBlockSize; ++i) {
        const float l = workIn_[0][i];
        const float r = workIn_[1][i];
        pkInL = std::max(pkInL, std::abs(l));
        pkInR = std::max(pkInR, std::abs(r));
        sqIn += 0.5 * (static_cast<double>(l) * l + static_cast<double>(r) * r);
    }
    inRmsAcc_ = 0.85f * inRmsAcc_ + 0.15f * static_cast<float>(sqIn / kBlockSize);

    // 2. Sticky 2.0 vs 5.1/7.1 input detection
    updateInputDetector(workInPtrs_.data(), nIn, p);
    meters_.activeNativeSurround.store(detectedNativeSurround_ ? 1 : 0, std::memory_order_relaxed);

    // Detect discrete mode/latency/room/target transitions -> clean fade-in & clear stale tails (0 alloc!)
    if (p.engineMode != lastEngineMode_ || p.latencyMode != lastLatencyMode_ ||
        p.roomProfile != lastRoomProfile_ || p.outputTarget != lastOutputTarget_ ||
        detectedNativeSurround_ != lastNativeSurround_) {
        if (p.roomProfile != lastRoomProfile_) {
            obrPool_.clearProfileState(p.roomProfile);
        }
        if (p.latencyMode != lastLatencyMode_ || p.engineMode != lastEngineMode_ ||
            p.outputTarget != lastOutputTarget_ || detectedNativeSurround_ != lastNativeSurround_) {
            const int lm = std::clamp(static_cast<int>(p.latencyMode), 0, 2);
            upmixers_[lm].reset();
            lr4_.reset();
            directDrainBlocks_ = 0;
        }
        transitionFadeSamples_ = transitionFadeTotal_;
        lastEngineMode_ = p.engineMode;
        lastLatencyMode_ = p.latencyMode;
        lastRoomProfile_ = p.roomProfile;
        lastOutputTarget_ = p.outputTarget;
        lastNativeSurround_ = detectedNativeSurround_;
    }

    // Hard Bypass (skips EQ + Spatial + Leveler, keeps only hidden safety limiter)
    if (p.bypassAllEffects) {
        for (int c = 0; c < nOut; ++c) {
            if (c < std::max(nIn, 2)) {
                std::memcpy(outCh[c], workIn_[c].data(), sizeof(float) * kBlockSize);
            } else {
                std::memset(outCh[c], 0, sizeof(float) * kBlockSize);
            }
        }
        limiter_.process(outCh, nOut, kBlockSize, true);
        meters_.algoLatencySamples.store(limiter_.latencySamples(), std::memory_order_relaxed);
        return;
    }

    // 3. Graphic EQ / Custom PEQ (default OFF for HD 490 Pro)
    const float eqPreampDb = eq_.updateFromParams(p);
    meters_.eqAutoPreampDb.store(eqPreampDb, std::memory_order_relaxed);
    eq_.process(workInPtrs_.data(), detectedNativeSurround_ ? nIn : 2, kBlockSize);

    // Save pre-OBR dry stereo for (a) Volume Leveler silence sidechain gate and (b) delay-matched Bypass
    std::memcpy(preObrDryL_.data(), workIn_[0].data(), sizeof(float) * kBlockSize);
    std::memcpy(preObrDryR_.data(), workIn_[1].data(), sizeof(float) * kBlockSize);

    // Compute exact active spatializer latency for delay-matched A/B bypass
    const bool homeTheaterOut = (p.outputTarget != OutputTarget::Headphones && nOut >= 6);
    const int obrPeak = homeTheaterOut ? 0 : obrPool_.measuredDirectPeakDelay();
    int upmixLatency = 0;
    if (!detectedNativeSurround_) {
        if (p.engineMode == EngineMode::WideStage3OA || p.engineMode == EngineMode::WideStage71OBR) {
            const int lm = std::clamp(static_cast<int>(p.latencyMode), 0, 2);
            upmixLatency = upmixers_[lm].latencySamples();
        }
#ifdef SPATIALSTAGE_INTERNAL_AB_BENCH
        else if (p.engineMode == EngineMode::EaryRef) {
            upmixLatency = earyRef_.latencySamples();
        }
#endif
    }
    const int spatialTotalDelay = upmixLatency + obrPeak;
    writeDryDelay(preObrDryL_.data(), preObrDryR_.data(),
                  delayedDryL_.data(), delayedDryR_.data(), spatialTotalDelay);

    // 4A. Home Theater 5.1 / 7.1 Direct Speaker Output Backend (skips OBR binaural HRTF!)
    if (homeTheaterOut) {
        float radar16[kRadarSectors] = {};
        const float userGain = std::pow(10.0f, p.userTrimDb / 20.0f);
        const float targetWetMix = p.spatialEnabled ? 1.0f : 0.0f;
        const float mixStep = 1.0f / static_cast<float>(transitionFadeTotal_);

        if (detectedNativeSurround_) {
            // Native 5.1/7.1 pass-through directly to physical multi-channel speakers!
            for (int c = 0; c < nOut; ++c) {
                if (c < nIn) {
                    for (int i = 0; i < kBlockSize; ++i) outCh[c][i] = workIn_[c][i] * userGain;
                } else {
                    std::memset(outCh[c], 0, sizeof(float) * kBlockSize);
                }
            }
        } else {
            // Upmix stereo -> 3OA -> max-rE 5.1/7.1 speaker matrix (+ LR4 100 Hz -> LFE)
            const int lm = std::clamp(static_cast<int>(p.latencyMode), 0, 2);
            auto& upm = upmixers_[lm];
            const float* feedL = workIn_[0].data();
            const float* feedR = workIn_[1].data();
            const float* subL = nullptr;
            const float* subR = nullptr;
            if (p.bassBypassEnabled) {
                lr4_.setCutoff(p.bassBypassHz);
                lr4_.processSplit(workIn_[0].data(), workIn_[1].data(),
                                  hiL_.data(), hiR_.data(),
                                  loDelL_.data(), loDelR_.data(),
                                  kBlockSize, upm.latencySamples());
                feedL = hiL_.data();
                feedR = hiR_.data();
                subL = loDelL_.data();
                subR = loDelR_.data();
            }
            upm.process(feedL, feedR, shAmbPtrs_.data(), shDirPtrs_.data(), kBlockSize, p, radar16, /*applyObrEq=*/false);
            const float ambTrimDbHt = upm.lastAmbTrimDb();
            const float htAmbGain = std::pow(10.0f, ambTrimDbHt / 20.0f);
            // Recombine shAmb + shDir into shAmb for speaker decoding
            for (int q = 0; q < 16; ++q) {
                for (int i = 0; i < kBlockSize; ++i) shAmb_[q][i] = (shAmb_[q][i] + shDir_[q][i]) * htAmbGain;
            }
            obrPool_.decode3OAToSpeakers(shAmbPtrs_.data(), subL, subR,
                                         outCh, nOut, kBlockSize, p.lfeTrimMinus10Db);

            // Smooth crossfade between delayed stereo FL/FR (spatial OFF) and 5.1/7.1 upmix (spatial ON)
            for (int i = 0; i < kBlockSize; ++i) {
                if (spatialWetMix_ < targetWetMix) spatialWetMix_ = std::min(targetWetMix, spatialWetMix_ + mixStep);
                else if (spatialWetMix_ > targetWetMix) spatialWetMix_ = std::max(targetWetMix, spatialWetMix_ - mixStep);

                outCh[0][i] = (delayedDryL_[i] + spatialWetMix_ * (outCh[0][i] - delayedDryL_[i])) * userGain;
                outCh[1][i] = (delayedDryR_[i] + spatialWetMix_ * (outCh[1][i] - delayedDryR_[i])) * userGain;
                for (int c = 2; c < nOut; ++c) {
                    outCh[c][i] *= (spatialWetMix_ * userGain);
                }
            }
        }

        // Hidden 2 ms True-Peak Safety Limiter across ALL 6/8 speaker channels!
        limiter_.process(outCh, nOut, kBlockSize, true);

        float pkOutL = 0.0f, pkOutR = 0.0f;
        double sqOut = 0.0;
        for (int i = 0; i < kBlockSize; ++i) {
            pkOutL = std::max(pkOutL, std::abs(outCh[0][i]));
            pkOutR = std::max(pkOutR, std::abs(outCh[1][i]));
            sqOut += 0.5 * (double(outCh[0][i]) * outCh[0][i] + double(outCh[1][i]) * outCh[1][i]);
        }
        outRmsAcc_ = 0.85f * outRmsAcc_ + 0.15f * static_cast<float>(sqOut / kBlockSize);
        meters_.inPeakL.store(pkInL, std::memory_order_relaxed);
        meters_.inPeakR.store(pkInR, std::memory_order_relaxed);
        meters_.outPeakL.store(pkOutL, std::memory_order_relaxed);
        meters_.outPeakR.store(pkOutR, std::memory_order_relaxed);
        meters_.inRmsDb.store(10.0f * std::log10(std::max(inRmsAcc_, 1e-10f)), std::memory_order_relaxed);
        meters_.outRmsDb.store(10.0f * std::log10(std::max(outRmsAcc_, 1e-10f)), std::memory_order_relaxed);
        meters_.limiterGrDb.store(limiter_.lastGainReductionDb(), std::memory_order_relaxed);
        meters_.feedbackTripped.store(limiter_.isFeedbackTripped() ? 1 : 0, std::memory_order_relaxed);
        meters_.algoLatencySamples.store(spatialTotalDelay + limiter_.latencySamples(), std::memory_order_relaxed);
        for (int s = 0; s < kRadarSectors; ++s) {
            meters_.radarSector[s].store(radar16[s], std::memory_order_relaxed);
        }
        return;
    }

    // 4B. Spatializer -> OBR v2 3-Profile 3OA Pool (Headphones)
    float radar16[kRadarSectors] = {};
    float trimDb = p.userTrimDb + p.binauralLoudnessOffsetDb;
    const int rIdx = std::clamp(static_cast<int>(p.roomProfile), 0, 2);

    if (detectedNativeSurround_) {
        // Native 5.1 / 7.1 game/movie path (ZERO STFT upmix latency!)
        obrPool_.encodeWindowsSurroundTo3OA(workInPtrs_.data(), nIn, detectedIs51_,
                                            shAmbPtrs_.data(), kBlockSize);
        obrPool_.decode3OA(p.roomProfile, shAmbPtrs_.data(), wetL_.data(), wetR_.data(), false);
        trimDb += nativeSurroundTrimDb_[rIdx];

        // Light up radar sectors for native 5.1/7.1 channels
        auto chRms = [&](int c) -> float {
            double e = 0.0;
            for (int i = 0; i < kBlockSize; ++i) e += double(workIn_[c][i]) * workIn_[c][i];
            return static_cast<float>(std::sqrt(e / kBlockSize));
        };
        radar16[0]  = chRms(2); // C (0°)
        radar16[1]  = chRms(0); // FL (+30°)
        radar16[15] = chRms(1); // FR (-30°)
        radar16[4]  = chRms(detectedIs51_ ? 4 : 6); // SL (+90°)
        radar16[12] = chRms(detectedIs51_ ? 5 : 7); // SR (-90°)
        if (!detectedIs51_) {
            radar16[6]  = chRms(4); // RL (+135°)
            radar16[10] = chRms(5); // RR (-135°)
        }
    } else if (p.engineMode == EngineMode::VirtualStereo20) {
        obrPool_.encodeStereoTo3OA(workIn_[0].data(), workIn_[1].data(),
                                   shAmbPtrs_.data(), kBlockSize, false);
        obrPool_.decode3OA(p.roomProfile, shAmbPtrs_.data(), wetL_.data(), wetR_.data(), false);
        trimDb += modeTrimDb_[static_cast<int>(EngineMode::VirtualStereo20)][rIdx];
        radar16[1]  = pkInL * 0.7f;
        radar16[15] = pkInR * 0.7f;
    }
#ifdef SPATIALSTAGE_INTERNAL_AB_BENCH
    else if (p.engineMode == EngineMode::EaryRef) {
        const float stretchNorm = std::clamp((p.stretchMaxDeg - 30.0f) / 105.0f, 0.0f, 1.0f);
        earyRef_.process(workIn_[0].data(), workIn_[1].data(),
                         earyWin8Ptrs_.data(), kBlockSize,
                         stretchNorm, p.earyLeakCenter,
                         p.earyCrosstalk, p.earyRearBias,
                         p.earyLfeCutoffHz, p.earyLfeLevelDb);
        obrPool_.encodeWindowsSurroundTo3OA(earyWin8Ptrs_.data(), 8, false,
                                            shAmbPtrs_.data(), kBlockSize);
        obrPool_.decode3OA(p.roomProfile, shAmbPtrs_.data(), wetL_.data(), wetR_.data(), false);
        trimDb += modeTrimDb_[static_cast<int>(EngineMode::EaryRef)][rIdx];
        const float earyTrimG = std::pow(10.0f, modeTrimDb_[static_cast<int>(EngineMode::EaryRef)][rIdx] / 20.0f);
        auto eRms = [&](int c) -> float {
            double e = 0.0;
            for (int i = 0; i < kBlockSize; ++i) e += double(earyWin8_[c][i]) * earyWin8_[c][i];
            return static_cast<float>(std::sqrt(e / kBlockSize)) * earyTrimG;
        };
        radar16[0] = eRms(2); radar16[1] = eRms(0); radar16[15] = eRms(1);
        radar16[4] = eRms(6); radar16[12] = eRms(7); radar16[6] = eRms(4); radar16[10] = eRms(5);
    }
#endif
    else if (p.engineMode == EngineMode::WideStage71OBR) {
        // Discrete 7.1 Virtual Speakers (ERB-PCA VBAP + Phase-Intact Surround) -> OBR ITU 7.1 Binaural!
        const int lm = std::clamp(static_cast<int>(p.latencyMode), 0, 2);
        auto& upm = upmixers_[lm];

        const float* feedL = workIn_[0].data();
        const float* feedR = workIn_[1].data();
        if (p.bassBypassEnabled) {
            lr4_.setCutoff(p.bassBypassHz);
            lr4_.processSplit(workIn_[0].data(), workIn_[1].data(),
                              hiL_.data(), hiR_.data(),
                              loDelL_.data(), loDelR_.data(),
                              kBlockSize, upm.latencySamples());
            feedL = hiL_.data();
            feedR = hiR_.data();
        }

        upm.processToWin71(feedL, feedR, earyWin8Ptrs_.data(), kBlockSize, p, radar16);

        const float ambTrimDb71 = upm.lastAmbTrimDb();
        if (p.bassBypassEnabled) {
            // Re-inject delay-matched LR4 mono sub-bass cleanly onto Center (exact 1/sqrt(2) Parseval lock
            // with Pure-FP9 >100 Hz Center, eliminating the +3.01 dB FL+FR mono crossover step!).
            const float lk = std::clamp(p.leakCenter, 0.0f, 1.5f);
            float cG = 1.0f / std::sqrt(1.0f + 2.0f * lk);
            float sG = std::sqrt(lk) * cG;
            if (lk > 1e-4f) {
                float shC0[16], shFL0[16], shFR0[16];
                WideStage3OAUpmixer::computeHorizontalSH3(0.0f, shC0);
                WideStage3OAUpmixer::computeHorizontalSH3( 30.0f * 0.0174532925f, shFL0);
                WideStage3OAUpmixer::computeHorizontalSH3(-30.0f * 0.0174532925f, shFR0);
                double sumC = 0.0;
                for (int q = 0; q < 16; ++q) {
                    const float y = cG * shC0[q] + sG * (shFL0[q] + shFR0[q]);
                    sumC += static_cast<double>(y) * y;
                }
                const float normC = (sumC > 1e-12) ? static_cast<float>(std::sqrt(4.0 / sumC)) : 1.0f;
                cG *= normC;
                sG *= normC;
            }
            const float subScale = 0.7071067811865475f * std::pow(10.0f, std::clamp(-ambTrimDb71, -2.0f, 2.0f) / 20.0f);
            double subSq = 0.0;
            for (int i = 0; i < kBlockSize; ++i) {
                const float subMono = (loDelL_[i] + loDelR_[i]) * subScale;
                subSq += double(subMono) * subMono;
                earyWin8_[2][i] += subMono * cG;
                if (sG > 1e-6f) {
                    earyWin8_[0][i] += subMono * sG;
                    earyWin8_[1][i] += subMono * sG;
                }
            }
            const float subRms = static_cast<float>(std::sqrt(subSq / kBlockSize));
            radar16[0] = std::hypot(radar16[0], subRms * cG);
            if (sG > 1e-6f) {
                radar16[1]  = std::hypot(radar16[1],  subRms * sG);
                radar16[15] = std::hypot(radar16[15], subRms * sG);
            }
        }

        const float ws71TrimG = std::pow(10.0f, modeTrimDb_[static_cast<int>(EngineMode::WideStage71OBR)][rIdx] / 20.0f);
        for (int s = 0; s < kRadarSectors; ++s) radar16[s] *= ws71TrimG;

        obrPool_.encodeWindowsSurroundTo3OA(earyWin8Ptrs_.data(), 8, false,
                                            shAmbPtrs_.data(), kBlockSize);
        obrPool_.decode3OA(p.roomProfile, shAmbPtrs_.data(), wetL_.data(), wetR_.data(), false);
        trimDb += modeTrimDb_[static_cast<int>(EngineMode::WideStage71OBR)][rIdx] + ambTrimDb71;
    }
    else {
        // Primary Engine: WideStage3OA v3 (Zero-Subtraction ERB-PCA + Phase-Intact 3D Arc + OBR)
        const int lm = std::clamp(static_cast<int>(p.latencyMode), 0, 2);
        auto& upm = upmixers_[lm];

        const float* feedL = workIn_[0].data();
        const float* feedR = workIn_[1].data();
        if (p.bassBypassEnabled) {
            lr4_.setCutoff(p.bassBypassHz);
            lr4_.processSplit(workIn_[0].data(), workIn_[1].data(),
                              hiL_.data(), hiR_.data(),
                              loDelL_.data(), loDelR_.data(),
                              kBlockSize, upm.latencySamples());
            feedL = hiL_.data();
            feedR = hiR_.data();
        }

        upm.process(feedL, feedR, shAmbPtrs_.data(), shDirPtrs_.data(),
                    kBlockSize, p, radar16);

        const float ambTrimDb3 = upm.lastAmbTrimDb();

        if (p.bassBypassEnabled) {
            const float lk = std::clamp(p.leakCenter, 0.0f, 1.5f);
            if (std::abs(lk - curSubBloomK_) > 1e-4f) {
                WideStage3OAUpmixer::computeCenterBloomSH3(lk, subBloomSH_);
                curSubBloomK_ = lk;
            }
            // Inject STFT-delay-aligned LR4 low-pass cleanly into the SAME unified room (shAmb_):
            // exact 1/sqrt(2) matches Pure-FP9 mono Center gain (W_DF == 1.0 at <=100 Hz) with 0.00 dB step!
            const float subComp = std::pow(10.0f, std::clamp(-ambTrimDb3, -2.0f, 2.0f) / 20.0f);
            const float subAlign = 0.7071067811865475f * subComp;
            double subSq = 0.0;
            for (int i = 0; i < kBlockSize; ++i) {
                const float subMono = (loDelL_[i] + loDelR_[i]) * subAlign;
                subSq += double(subMono) * subMono;
            }
            const float subRms = static_cast<float>(std::sqrt(subSq / kBlockSize));
            const float cG = 1.0f / std::sqrt(1.0f + 2.0f * lk);
            const float sG = std::sqrt(lk) * cG;
            radar16[0] = std::hypot(radar16[0], subRms * cG);
            if (sG > 1e-6f) {
                radar16[1]  = std::hypot(radar16[1],  subRms * sG);
                radar16[15] = std::hypot(radar16[15], subRms * sG);
            }
            for (int q = 0; q < 16; ++q) {
                const float w = subBloomSH_[q] * subAlign;
                if (std::abs(w) < 1e-7f) continue;
                float* dst = shAmb_[q].data();
                for (int i = 0; i < kBlockSize; ++i) {
                    dst[i] += (loDelL_[i] + loDelR_[i]) * w;
                }
            }
        }
        const float ws3TrimG = std::pow(10.0f, modeTrimDb_[static_cast<int>(EngineMode::WideStage3OA)][rIdx] / 20.0f);
        for (int s = 0; s < kRadarSectors; ++s) radar16[s] *= ws3TrimG;

        if (p.roomProfile == RoomProfile::Direct) {
            // Single Direct decode pass (sum both SH beds into shDir_)
            for (int q = 0; q < 16; ++q) {
                for (int i = 0; i < kBlockSize; ++i) shDir_[q][i] += shAmb_[q][i];
            }
            obrPool_.decode3OA(RoomProfile::Direct, shDirPtrs_.data(), wetL_.data(), wetR_.data(), false);
            directDrainBlocks_ = 0;
        } else {
            // Unified active room decode + optional Direct vocal clarity / hall trim with clean tail drain
            obrPool_.decode3OA(p.roomProfile, shAmbPtrs_.data(), wetL_.data(), wetR_.data(), false);
            const bool wantDirect = (p.vocalDirectMix > 1e-4f || p.diffuseAmbientSend < 0.999f);
            if (wantDirect) directDrainBlocks_ = 3;
            if (directDrainBlocks_ > 0) {
                obrPool_.decode3OA(RoomProfile::Direct, shDirPtrs_.data(), wetL_.data(), wetR_.data(), true);
                if (!wantDirect && --directDrainBlocks_ == 0) {
                    obrPool_.clearProfileState(RoomProfile::Direct);
                }
            }
        }
        trimDb += modeTrimDb_[static_cast<int>(EngineMode::WideStage3OA)][rIdx] + ambTrimDb3;
    }

    // Apply calibrated mode gain + clickless 10 ms transition fade + 10 ms spatialEnabled A/B crossfade
    const float modeGain = std::pow(10.0f, trimDb / 20.0f);
    const float userDryGain = std::pow(10.0f, p.userTrimDb / 20.0f);
    const float targetWetMix = p.spatialEnabled ? 1.0f : 0.0f;
    const float mixStep = 1.0f / static_cast<float>(transitionFadeTotal_);

    float* oL = outCh[0];
    float* oR = (nOut >= 2) ? outCh[1] : outCh[0];
    for (int i = 0; i < kBlockSize; ++i) {
        float wL = wetL_[i] * modeGain;
        float wR = wetR_[i] * modeGain;

        if (transitionFadeSamples_ > 0) {
            const float f = 1.0f - static_cast<float>(transitionFadeSamples_) / static_cast<float>(transitionFadeTotal_);
            wL *= f;
            wR *= f;
            --transitionFadeSamples_;
        }

        if (spatialWetMix_ < targetWetMix) {
            spatialWetMix_ = std::min(targetWetMix, spatialWetMix_ + mixStep);
        } else if (spatialWetMix_ > targetWetMix) {
            spatialWetMix_ = std::max(targetWetMix, spatialWetMix_ - mixStep);
        }

        const float dL = delayedDryL_[i] * userDryGain;
        const float dR = delayedDryR_[i] * userDryGain;
        oL[i] = dL + spatialWetMix_ * (wL - dL);
        if (nOut >= 2) {
            oR[i] = dR + spatialWetMix_ * (wR - dR);
        }
    }
    for (int c = 2; c < nOut; ++c) {
        std::memset(outCh[c], 0, sizeof(float) * kBlockSize);
    }

    // 5. Post-Spatializer Volume Leveler (with Pre-OBR Dry Sidechain Gate -> zero reverb pumping!)
    leveler_.process(oL, oR, delayedDryL_.data(), delayedDryR_.data(), kBlockSize, p.levelerStrength);
    meters_.levelerGainDb.store(leveler_.lastGainDb(), std::memory_order_relaxed);

    // 6. Hidden 2 ms Lookahead 4x True-Peak Safety Limiter (-1.0 dBTP) + 50 ms Feedback Breaker
    limiter_.process(outCh, std::min(nOut, 2), kBlockSize, true);

    // 7. Update atomic UI meters
    float pkOutL = 0.0f, pkOutR = 0.0f;
    double sqOut = 0.0;
    for (int i = 0; i < kBlockSize; ++i) {
        pkOutL = std::max(pkOutL, std::abs(oL[i]));
        pkOutR = std::max(pkOutR, std::abs(oR[i]));
        sqOut += 0.5 * (static_cast<double>(oL[i]) * oL[i] + static_cast<double>(oR[i]) * oR[i]);
    }
    outRmsAcc_ = 0.85f * outRmsAcc_ + 0.15f * static_cast<float>(sqOut / kBlockSize);

    meters_.inPeakL.store(pkInL, std::memory_order_relaxed);
    meters_.inPeakR.store(pkInR, std::memory_order_relaxed);
    meters_.outPeakL.store(pkOutL, std::memory_order_relaxed);
    meters_.outPeakR.store(pkOutR, std::memory_order_relaxed);
    meters_.inRmsDb.store(10.0f * std::log10(std::max(inRmsAcc_, 1e-10f)), std::memory_order_relaxed);
    meters_.outRmsDb.store(10.0f * std::log10(std::max(outRmsAcc_, 1e-10f)), std::memory_order_relaxed);
    meters_.limiterGrDb.store(limiter_.lastGainReductionDb(), std::memory_order_relaxed);
    meters_.feedbackTripped.store(limiter_.isFeedbackTripped() ? 1 : 0, std::memory_order_relaxed);
    meters_.algoLatencySamples.store(spatialTotalDelay + limiter_.latencySamples(), std::memory_order_relaxed);
    for (int s = 0; s < kRadarSectors; ++s) {
        meters_.radarSector[s].store(radar16[s], std::memory_order_relaxed);
    }
}

}  // namespace spatial
