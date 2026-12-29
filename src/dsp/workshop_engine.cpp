#include "dsp/workshop_engine.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>

#include "dsp/upmixer_widestage_3oa.h"

namespace spatial {

namespace {

constexpr float kPi      = 3.14159265358979323846f;
constexpr float kHalfPi  = 1.57079632679489661923f;
constexpr float kTwoPi   = 6.28318530717958647692f;
constexpr float kDeg2Rad = kPi / 180.0f;
constexpr float kInvSqrt2 = 0.70710678118654752440f;

inline float tptGFromHz(float fcHz, float sampleRate) noexcept {
    const float fc = std::clamp(fcHz, 20.0f, sampleRate * 0.46f);
    const float g = std::tan(kPi * fc / sampleRate);
    return g / (1.0f + g);
}

inline int nextPow2(int v) noexcept {
    int p = 1;
    while (p < v && p < (1 << 24)) p <<= 1;
    return p;
}

// Empirically matched to VirtualStereo20 (L@+30, R@-30, gain=1.0) across all 3 OBR rooms (0.00 dB vs Dry)
constexpr float kWorkshopRoomTrimDb[3] = {
    0.00f,  // Ambient
    0.02f,  // Direct
   -2.08f   // Reverberant
};

// Exact native 7.1 OBR vs Workshop room trim parity (+1.62 dB across all 3 rooms, 10^(1.62/20))
constexpr float kNativeHeadphoneCalGain = 1.205036f;

// Map WorkshopSource to its resolved physical ring index [0..17] (handles graceful 2.0 stereo fallback!)
// In 2.0 stereo fallback, RL/RR map to DiffL/DiffR (never duplicating SideL/SideR!) to prevent comb filtering.
inline int resolveWorkshopRingCh(WorkshopSource s, bool hasNativeSurround) noexcept {
    switch (s) {
        case WorkshopSource::L:         return 0;
        case WorkshopSource::R:         return 1;
        case WorkshopSource::Mono:      return 2;
        case WorkshopSource::SideMono:  return 3;
        case WorkshopSource::Bass:      return 4;
        case WorkshopSource::C:         return 5;
        case WorkshopSource::SideL:     return 6;
        case WorkshopSource::SideR:     return 7;
        case WorkshopSource::DiffL:     return 8;
        case WorkshopSource::DiffR:     return 9;
        case WorkshopSource::NativeFL:  return hasNativeSurround ? 10 : 0;
        case WorkshopSource::NativeFR:  return hasNativeSurround ? 11 : 1;
        case WorkshopSource::NativeFC:  return hasNativeSurround ? 12 : 5;
        case WorkshopSource::NativeLFE: return hasNativeSurround ? 13 : 4;
        case WorkshopSource::NativeRL:  return hasNativeSurround ? 14 : 8;
        case WorkshopSource::NativeRR:  return hasNativeSurround ? 15 : 9;
        case WorkshopSource::NativeSL:  return hasNativeSurround ? 16 : 6;
        case WorkshopSource::NativeSR:  return hasNativeSurround ? 17 : 7;
        default:                        return 0;
    }
}

}  // namespace

// =============================================================================
// MeterDetector (0-Alloc Perceptual Envelope + Onset)
// =============================================================================

void WorkshopEngine::MeterDetector::prepare(int sr) noexcept {
    const float fs = static_cast<float>(std::max(8000, sr));
    g120  = tptGFromHz(120.0f, fs);
    g3000 = tptGFromHz(3000.0f, fs);

    const float blockSec = static_cast<float>(kBlockSize) / fs;
    atkAlpha       = 1.0f - std::exp(-blockSec / 0.008f);
    relAlpha       = 1.0f - std::exp(-blockSec / 0.120f);
    fastOnsetAlpha = 1.0f - std::exp(-blockSec / 0.003f);
    slowOnsetAlpha = 1.0f - std::exp(-blockSec / 0.075f);
    reset();
}

void WorkshopEngine::MeterDetector::reset() noexcept {
    split120L.reset(); split120R.reset();
    split3kL.reset();  split3kR.reset();
    envRms = envL = envR = envBass = envMid = envHigh = 0.0f;
    fastFluxE = slowFluxE = envOnset = 0.0f;
}

WorkshopMeterSnapshot WorkshopEngine::MeterDetector::process(const float* inL, const float* inR,
                                                             int n, float dt) noexcept {
    double eL = 0.0, eR = 0.0, eBass = 0.0, eMid = 0.0, eHigh = 0.0;
    for (int i = 0; i < n; ++i) {
        const float xl = inL[i];
        const float xr = inR[i];
        eL += static_cast<double>(xl) * xl;
        eR += static_cast<double>(xr) * xr;

        float bL, rL, bR, rR;
        split120L.tick(xl, g120, bL, rL);
        split120R.tick(xr, g120, bR, rR);

        float mL, hL, mR, hR;
        split3kL.tick(rL, g3000, mL, hL);
        split3kR.tick(rR, g3000, mR, hR);

        eBass += 0.5 * (static_cast<double>(bL) * bL + static_cast<double>(bR) * bR);
        eMid  += 0.5 * (static_cast<double>(mL) * mL + static_cast<double>(mR) * mR);
        eHigh += 0.5 * (static_cast<double>(hL) * hL + static_cast<double>(hR) * hR);
    }

    const double invN = 1.0 / static_cast<double>(std::max(1, n));
    const float rmsL = static_cast<float>(std::sqrt(eL * invN));
    const float rmsR = static_cast<float>(std::sqrt(eR * invN));
    const float rms  = static_cast<float>(std::sqrt(0.5 * (eL + eR) * invN));
    const float bRms = static_cast<float>(std::sqrt(eBass * invN));
    const float mRms = static_cast<float>(std::sqrt(eMid  * invN));
    const float hRms = static_cast<float>(std::sqrt(eHigh * invN));

    auto toNorm = [](float r) noexcept {
        if (r <= 1e-5f) return 0.0f;
        const float db = 20.0f * std::log10(r);
        return std::clamp((db + 42.0f) / 36.0f, 0.0f, 1.0f);
    };
    auto smooth = [&](float& env, float target) noexcept {
        const float a = (target > env) ? atkAlpha : relAlpha;
        env += a * (target - env);
        return env;
    };

    WorkshopMeterSnapshot snap{};
    snap.rms  = smooth(envRms,  toNorm(rms));
    snap.rmsL = smooth(envL,    toNorm(rmsL));
    snap.rmsR = smooth(envR,    toNorm(rmsR));
    snap.bass = smooth(envBass, toNorm(bRms * 1.15f));
    snap.mid  = smooth(envMid,  toNorm(mRms * 1.10f));
    snap.high = smooth(envHigh, toNorm(hRms * 1.35f));

    // Transient onset detector (bass + fullband energy flux above slow baseline)
    const float fluxIn = 0.65f * snap.bass + 0.35f * snap.rms;
    fastFluxE += fastOnsetAlpha * (fluxIn - fastFluxE);
    slowFluxE += slowOnsetAlpha * (fluxIn - slowFluxE);
    const float rawOnset = std::clamp((fastFluxE - slowFluxE) * 5.0f, 0.0f, 1.0f);
    envOnset += ((rawOnset > envOnset) ? fastOnsetAlpha : relAlpha) * (rawOnset - envOnset);
    snap.onset = envOnset;
    snap.dt = dt;
    return snap;
}

// =============================================================================
// WorkshopEngine Lifecycle
// =============================================================================

WorkshopEngine::~WorkshopEngine() {
    if (slots_) {
        for (auto& s : *slots_) {
            destroyWorkshopSlotVm(s);
        }
    }
}

void WorkshopEngine::prepare(int sampleRate, const Obr3OAPool& obrPool) {
    if (!slots_) {
        slots_ = std::make_unique<std::array<WorkshopVmSlot, 3>>();
    }
    sampleRate_ = std::max(8000, sampleRate);
    xfadeTotalSamples_ = std::max(64, static_cast<int>(std::lround(0.015 * static_cast<double>(sampleRate_))));
    delaySmoothAlpha_ = 1.0f - std::exp(-1.0f / std::max(1.0f, static_cast<float>(sampleRate_) * 0.025f));

    // Derive exact binaural center loudness scale so C(0°, gain=1) matches L(+30°)+R(-30°)
    {
        float yL[kNumSH], yR[kNumSH], y0[kNumSH], ySum[kNumSH];
        WideStage3OAUpmixer::computeHorizontalSH3( 30.0f * kDeg2Rad, yL);
        WideStage3OAUpmixer::computeHorizontalSH3(-30.0f * kDeg2Rad, yR);
        WideStage3OAUpmixer::computeHorizontalSH3(  0.0f,            y0);
        for (int q = 0; q < kNumSH; ++q) ySum[q] = yL[q] + yR[q];

        const auto& G = obrPool.roomCal(RoomProfile::Ambient).binauralGram;
        auto evalGram = [&](const float y[kNumSH]) -> double {
            double acc = 0.0;
            for (int p = 0; p < kNumSH; ++p) {
                double row = 0.0;
                for (int q = 0; q < kNumSH; ++q) row += static_cast<double>(G[p][q]) * static_cast<double>(y[q]);
                acc += static_cast<double>(y[p]) * row;
            }
            return std::max(acc, 1e-9);
        };
        const double pStereo = evalGram(ySum);
        const double pCenter = evalGram(y0);
        centerScale_ = std::clamp(static_cast<float>(std::sqrt(pStereo / pCenter)), 1.25f, 1.85f);
    }

    prepareStft(sampleRate_);
    wsLr4_.prepare(sampleRate_, 80.0f, 16384);
    bassLp4_.prepare(static_cast<double>(sampleRate_), 80.0);
    meterDet_.prepare(sampleRate_);

    // Shared 10-channel circular delay pool (>= 1.15s + stftLatency_)
    ringCap_ = nextPow2(static_cast<int>(std::ceil(static_cast<double>(sampleRate_) * 1.15)) + stftLatency_ + 512);
    ringMask_ = ringCap_ - 1;
    for (int c = 0; c < kNumRingCh; ++c) {
        ring_[static_cast<size_t>(c)].assign(static_cast<size_t>(ringCap_), 0.0f);
    }
    ringWrite_ = 0;

    resetDspStateOnly();
}

void WorkshopEngine::prepareStft(int sampleRate) {
    const int srMult = (sampleRate > 64000) ? 2 : 1;
    anaSize_     = 1024 * srMult;
    hopSize_     = 64 * srMult;
    fftSize_     = 2048 * srMult;
    stftLatency_ = anaSize_ - hopSize_;

    const double hopSec = static_cast<double>(hopSize_) / static_cast<double>(sampleRate);
    covAlpha_  = static_cast<float>(1.0 - std::exp(-hopSec / 0.050));
    gainAlpha_ = static_cast<float>(1.0 - std::exp(-hopSec / 0.003));

    fft_.prepare(fftSize_);

    winAna_.allocate(static_cast<size_t>(anaSize_));
    winSyn_.allocate(static_cast<size_t>(anaSize_));
    for (int n = 0; n < anaSize_; ++n) {
        winAna_[static_cast<size_t>(n)] =
            0.5f * (1.0f - std::cos(kTwoPi * (static_cast<float>(n) + 0.5f) / static_cast<float>(anaSize_)));
    }
    const int nOver = anaSize_ / hopSize_;
    for (int n = 0; n < anaSize_; ++n) {
        double denom = 0.0;
        for (int k = 0; k < nOver; ++k) {
            const int idx = (n + k * hopSize_) % anaSize_;
            const double w = static_cast<double>(winAna_[static_cast<size_t>(idx)]);
            denom += w * w;
        }
        winSyn_[static_cast<size_t>(n)] = static_cast<float>(static_cast<double>(winAna_[static_cast<size_t>(n)]) / std::max(denom, 1e-12));
    }

    inRingL_.allocate(static_cast<size_t>(anaSize_ * 2));
    inRingR_.allocate(static_cast<size_t>(anaSize_ * 2));
    outCap_ = std::max(kBlockSize + hopSize_ * 4, anaSize_ * 2);
    for (int s = 0; s < kNumStftStems; ++s) {
        ola_[static_cast<size_t>(s)].allocate(static_cast<size_t>(anaSize_));
        fifo_[static_cast<size_t>(s)].assign(static_cast<size_t>(outCap_), 0.0f);
        specStem_[static_cast<size_t>(s)].allocate(static_cast<size_t>(fftSize_));
    }

    tmpTime_.allocate(static_cast<size_t>(fftSize_));
    specL_.allocate(static_cast<size_t>(fftSize_));
    specR_.allocate(static_cast<size_t>(fftSize_));

    const size_t nBins = static_cast<size_t>(fftSize_ / 2 + 1);
    covLL_.allocate(nBins);
    covRR_.allocate(nBins);
    covLRRe_.allocate(nBins);
    gC_sm_.allocate(nBins);
    gDL_sm_.allocate(nBins);
    gDR_sm_.allocate(nBins);
    binInited_.assign(nBins, 0);

    resetStft();
}

void WorkshopEngine::resetStft() noexcept {
    inRingL_.zero();
    inRingR_.zero();
    inWrite_ = 0;
    inFill_ = 0;
    outAvail_ = 0;
    for (int s = 0; s < kNumStftStems; ++s) {
        ola_[static_cast<size_t>(s)].zero();
        std::fill(fifo_[static_cast<size_t>(s)].begin(), fifo_[static_cast<size_t>(s)].end(), 0.0f);
    }
    covLL_.zero();
    covRR_.zero();
    covLRRe_.zero();
    gC_sm_.zero();
    gDL_sm_.zero();
    gDR_sm_.zero();
    std::fill(binInited_.begin(), binInited_.end(), static_cast<uint8_t>(0));
    stftWasActive_ = false;
}

void WorkshopEngine::resetDspStateOnly(bool nativeSurround) noexcept {
    resetStft();
    wsLr4_.reset();
    bassLp4_.reset();
    meterDet_.reset();
    bassBypassMix_ = 1.0f;
    bassBypassInited_ = false;
    lastBassDelaySamp_ = 0;
    // O(1) logical ring reset (avoids 9-18 MB RT memset stall at 96/192 kHz!)
    ringWrite_ = 0;
    ringValidSamples_ = 0;
    banks_[0].reset();
    banks_[1].reset();
    xfadeSamplesLeft_ = 0;
    std::memset(radarSmooth_, 0, sizeof(radarSmooth_));
    // Preserve active slot's mode-aware STFT requirement across OFF->ON toggles & 2.0 <-> 7.1 flips!
    if (slots_ && rtSlot_ >= 0) {
        const auto& sl = (*slots_)[static_cast<size_t>(rtSlot_)];
        const bool u = nativeSurround ? sl.usesStftSurround : sl.usesStftStereo;
        banks_[static_cast<size_t>(activeBank_)].usesStft = u;
        activeUsesStftStereo_.store(sl.usesStftStereo, std::memory_order_relaxed);
        activeUsesStftSurround_.store(sl.usesStftSurround, std::memory_order_relaxed);
    }
}

// =============================================================================
// UI-Thread Compile & Lock-Free 3-Slot Publish
// =============================================================================

WorkshopCompileResult WorkshopEngine::compileAndPublishScript(std::string_view rawInput) {
    std::lock_guard<std::mutex> uiLock(uiCompileMu_);
    if (!slots_) {
        slots_ = std::make_unique<std::array<WorkshopVmSlot, 3>>();
    }
    auto& slots = *slots_;

    // Pigeonhole guarantee: |RtOwned| <= 1 and |Published| <= 1 -> always >= 1 Free slot among 3!
    int idx = -1;
    for (int i = 0; i < 3; ++i) {
        if (slots[static_cast<size_t>(i)].state.load(std::memory_order_acquire) == WorkshopSlotState::Free) {
            slots[static_cast<size_t>(i)].state.store(WorkshopSlotState::UiBuilding, std::memory_order_relaxed);
            idx = i;
            break;
        }
    }
    if (idx < 0) {
        // Defensive reclaim of unconsumed pendingSlot_
        idx = pendingSlot_.exchange(-1, std::memory_order_acq_rel);
        if (idx < 0) {
            WorkshopCompileResult fail{};
            fail.ok = false;
            fail.errorMsg = "内部错误：无空闲脚本编译槽";
            return fail;
        }
        slots[static_cast<size_t>(idx)].state.store(WorkshopSlotState::UiBuilding, std::memory_order_relaxed);
    }

    WorkshopVmSlot& slot = slots[static_cast<size_t>(idx)];
    WorkshopCompileResult res = compileWorkshopScriptIntoSlot(slot, rawInput, static_cast<double>(sampleRate_));
    if (!res.ok) {
        destroyWorkshopSlotVm(slot);
        slot.state.store(WorkshopSlotState::Free, std::memory_order_release);
        return res;
    }

    slot.state.store(WorkshopSlotState::Published, std::memory_order_relaxed);
    const int superseded = pendingSlot_.exchange(idx, std::memory_order_acq_rel);
    if (superseded >= 0) {
        slots[static_cast<size_t>(superseded)].state.store(WorkshopSlotState::Free, std::memory_order_release);
    }
    return res;
}

// =============================================================================
// 5-Stem Phase-Intact Partition-of-Unity STFT Extractor (C, SideL, SideR, DiffL, DiffR)
// =============================================================================

void WorkshopEngine::processStftFrame() noexcept {
    const int nA = anaSize_;
    const int nF = fftSize_;
    const int nHalf = nF / 2;

    // Window L & R into zero-padded tmpTime_
    const float* rL = inRingL_.data() + inWrite_;
    const float* rR = inRingR_.data() + inWrite_;
    const float* wA = winAna_.data();
    float* tBuf = tmpTime_.data();

    for (int n = 0; n < nA; ++n) tBuf[n] = rL[n] * wA[n];
    std::memset(tBuf + nA, 0, sizeof(float) * static_cast<size_t>(nF - nA));
    fft_.forward(tBuf, specL_.data());

    for (int n = 0; n < nA; ++n) tBuf[n] = rR[n] * wA[n];
    std::memset(tBuf + nA, 0, sizeof(float) * static_cast<size_t>(nF - nA));
    fft_.forward(tBuf, specR_.data());

    const float* spL = specL_.data();
    const float* spR = specR_.data();
    float* sC  = specStem_[0].data();
    float* sSL = specStem_[1].data();
    float* sSR = specStem_[2].data();
    float* sDL = specStem_[3].data();
    float* sDR = specStem_[4].data();

    const float aCov  = covAlpha_;
    const float aGain = gainAlpha_;

    auto processBin = [&](int bin, float lRe, float lIm, float rRe, float rIm,
                          float& cRe, float& cIm,
                          float& slRe, float& slIm, float& srRe, float& srIm,
                          float& dlRe, float& dlIm, float& drRe, float& drIm) noexcept {
        const float pL2 = lRe * lRe + lIm * lIm;
        const float pR2 = rRe * rRe + rIm * rIm;
        const float pIn = pL2 + pR2;

        if (pIn > 1e-24f) {
            const float reLR = lRe * rRe + lIm * rIm;
            if (!binInited_[static_cast<size_t>(bin)]) {
                covLL_[static_cast<size_t>(bin)]   = pL2;
                covRR_[static_cast<size_t>(bin)]   = pR2;
                covLRRe_[static_cast<size_t>(bin)] = reLR;
            } else {
                covLL_[static_cast<size_t>(bin)]   += aCov * (pL2  - covLL_[static_cast<size_t>(bin)]);
                covRR_[static_cast<size_t>(bin)]   += aCov * (pR2  - covRR_[static_cast<size_t>(bin)]);
                covLRRe_[static_cast<size_t>(bin)] += aCov * (reLR - covLRRe_[static_cast<size_t>(bin)]);
            }

            const float sLL    = std::max(0.0f, covLL_[static_cast<size_t>(bin)]);
            const float sRR    = std::max(0.0f, covRR_[static_cast<size_t>(bin)]);
            const float sLRPos = std::max(0.0f, covLRRe_[static_cast<size_t>(bin)]);
            const float mscPos = std::clamp((sLRPos * sLRPos) / (sLL * sRR + 1e-24f), 0.0f, 1.0f);

            const float mL = std::sqrt(pL2);
            const float mR = std::sqrt(pR2);
            const float cosP = (mL * mR > 1e-18f) ? std::clamp(reLR / (mL * mR), 0.0f, 1.0f) : 0.0f;
            const float gPhi = 1.0f - (1.0f - cosP) * (1.0f - cosP);
            const float cGate = 0.25f + 0.75f * std::sqrt(mscPos);

            const float sumRe = lRe + rRe;
            const float sumIm = lIm + rIm;
            const float mSum  = std::sqrt(sumRe * sumRe + sumIm * sumIm);
            const float cMag  = std::min(mL, mR) * gPhi * cGate;
            const float gC    = (mSum > 1e-18f) ? std::clamp(cMag / mSum, 0.0f, 0.5f) : 0.0f;

            const float lrRe = lRe - gC * sumRe;
            const float lrIm = lIm - gC * sumIm;
            const float rrRe = rRe - gC * sumRe;
            const float rrIm = rIm - gC * sumIm;
            const float mLr  = std::sqrt(lrRe * lrRe + lrIm * lrIm);
            const float mRr  = std::sqrt(rrRe * rrRe + rrIm * rrIm);
            const float mMin = std::min(mLr, mRr);
            const float gDL  = (mLr > 1e-18f) ? std::clamp(mMin / mLr, 0.0f, 1.0f) : 0.0f;
            const float gDR  = (mRr > 1e-18f) ? std::clamp(mMin / mRr, 0.0f, 1.0f) : 0.0f;

            if (!binInited_[static_cast<size_t>(bin)]) {
                gC_sm_[static_cast<size_t>(bin)]  = gC;
                gDL_sm_[static_cast<size_t>(bin)] = gDL;
                gDR_sm_[static_cast<size_t>(bin)] = gDR;
                binInited_[static_cast<size_t>(bin)] = 1;
            } else {
                gC_sm_[static_cast<size_t>(bin)]  += aGain * (gC  - gC_sm_[static_cast<size_t>(bin)]);
                gDL_sm_[static_cast<size_t>(bin)] += aGain * (gDL - gDL_sm_[static_cast<size_t>(bin)]);
                gDR_sm_[static_cast<size_t>(bin)] += aGain * (gDR - gDR_sm_[static_cast<size_t>(bin)]);
            }
        }

        const float gc  = gC_sm_[static_cast<size_t>(bin)];
        const float gdl = gDL_sm_[static_cast<size_t>(bin)];
        const float gdr = gDR_sm_[static_cast<size_t>(bin)];

        cRe = gc * (lRe + rRe);
        cIm = gc * (lIm + rIm);
        const float lRemRe = lRe - cRe;
        const float lRemIm = lIm - cIm;
        const float rRemRe = rRe - cRe;
        const float rRemIm = rIm - cIm;

        dlRe = gdl * lRemRe;
        dlIm = gdl * lRemIm;
        drRe = gdr * rRemRe;
        drIm = gdr * rRemIm;
        slRe = (1.0f - gdl) * lRemRe;
        slIm = (1.0f - gdl) * lRemIm;
        srRe = (1.0f - gdr) * rRemRe;
        srIm = (1.0f - gdr) * rRemIm;
    };

    // DC (bin 0) & Nyquist (bin nHalf) — ordered PFFFT puts DC at [0], Nyquist at [1]
    {
        float dummyIm = 0.0f;
        processBin(0, spL[0], 0.0f, spR[0], 0.0f,
                   sC[0], dummyIm, sSL[0], dummyIm, sSR[0], dummyIm, sDL[0], dummyIm, sDR[0], dummyIm);
        processBin(nHalf, spL[1], 0.0f, spR[1], 0.0f,
                   sC[1], dummyIm, sSL[1], dummyIm, sSR[1], dummyIm, sDL[1], dummyIm, sDR[1], dummyIm);
    }
    for (int k = 1; k < nHalf; ++k) {
        const int r = 2 * k;
        const int i = r + 1;
        processBin(k, spL[r], spL[i], spR[r], spR[i],
                   sC[r], sC[i], sSL[r], sSL[i], sSR[r], sSR[i], sDL[r], sDL[i], sDR[r], sDR[i]);
    }

    // 5 inverse FFTs + exact COLA OLA
    const int remain = nA - hopSize_;
    const float* wS = winSyn_.data();
    for (int s = 0; s < kNumStftStems; ++s) {
        fft_.inverse(specStem_[static_cast<size_t>(s)].data(), tBuf);
        float* olaPtr = ola_[static_cast<size_t>(s)].data();
        for (int m = 0; m < nA; ++m) olaPtr[m] += tBuf[m] * wS[m];
        std::memcpy(fifo_[static_cast<size_t>(s)].data() + outAvail_,
                    olaPtr, sizeof(float) * static_cast<size_t>(hopSize_));
        if (remain > 0) {
            std::memmove(olaPtr, olaPtr + hopSize_, sizeof(float) * static_cast<size_t>(remain));
        }
        std::memset(olaPtr + remain, 0, sizeof(float) * static_cast<size_t>(hopSize_));
    }
    outAvail_ += hopSize_;
}

void WorkshopEngine::runStftBlock(const float* inL, const float* inR,
                                  float* outC, float* outSideL, float* outSideR,
                                  float* outDiffL, float* outDiffR) noexcept {
    int inPos = 0;
    while (inPos < kBlockSize) {
        const int toCopy = std::min(kBlockSize - inPos, hopSize_ - inFill_);
        const int n1 = std::min(toCopy, anaSize_ - inWrite_);
        const int n2 = toCopy - n1;
        std::memcpy(inRingL_.data() + inWrite_,            inL + inPos, sizeof(float) * static_cast<size_t>(n1));
        std::memcpy(inRingL_.data() + inWrite_ + anaSize_, inL + inPos, sizeof(float) * static_cast<size_t>(n1));
        std::memcpy(inRingR_.data() + inWrite_,            inR + inPos, sizeof(float) * static_cast<size_t>(n1));
        std::memcpy(inRingR_.data() + inWrite_ + anaSize_, inR + inPos, sizeof(float) * static_cast<size_t>(n1));
        if (n2 > 0) {
            std::memcpy(inRingL_.data(),            inL + inPos + n1, sizeof(float) * static_cast<size_t>(n2));
            std::memcpy(inRingL_.data() + anaSize_, inL + inPos + n1, sizeof(float) * static_cast<size_t>(n2));
            std::memcpy(inRingR_.data(),            inR + inPos + n1, sizeof(float) * static_cast<size_t>(n2));
            std::memcpy(inRingR_.data() + anaSize_, inR + inPos + n1, sizeof(float) * static_cast<size_t>(n2));
        }
        inWrite_ += toCopy;
        if (inWrite_ >= anaSize_) inWrite_ -= anaSize_;
        inFill_ += toCopy;
        inPos += toCopy;

        if (inFill_ >= hopSize_) {
            processStftFrame();
            inFill_ = 0;
        }
    }

    float* dsts[kNumStftStems] = { outC, outSideL, outSideR, outDiffL, outDiffR };
    const int emit = std::min(kBlockSize, outAvail_);
    for (int s = 0; s < kNumStftStems; ++s) {
        if (emit > 0) {
            std::memcpy(dsts[s], fifo_[static_cast<size_t>(s)].data(), sizeof(float) * static_cast<size_t>(emit));
        }
        if (emit < kBlockSize) {
            std::memset(dsts[s] + emit, 0, sizeof(float) * static_cast<size_t>(kBlockSize - emit));
        }
    }
    const int left = outAvail_ - emit;
    if (left > 0) {
        for (int s = 0; s < kNumStftStems; ++s) {
            std::memmove(fifo_[static_cast<size_t>(s)].data(),
                         fifo_[static_cast<size_t>(s)].data() + emit,
                         sizeof(float) * static_cast<size_t>(left));
        }
    }
    outAvail_ = left;
}

// =============================================================================
// Voice Matching, Per-Stem Soft Energy Guard & 256-Sample 3OA Rendering
// =============================================================================

void WorkshopEngine::updateBankTargets(DspBank& bank,
                                       const WorkshopSceneFrame& frame,
                                       RoomProfile activeRoom,
                                       float dirGainMatch,
                                       bool hasNativeSurround,
                                       bool isHomeTheater,
                                       bool snapNonStftDelay,
                                       bool /*isReusingFrozenFrame*/) noexcept {
    // 1. Multi-object soft energy guard:
    //    - Bucket per-stem stack by resolved physical ring channel (catches duplicate stacking in 2.0 fallback & 7.1!)
    //    - Weight 8 discrete orthogonal native 5.1/7.1 channels by 0.25 (8 * 0.25 = 2.0 <= 2.5 -> exact 1.0x unity, no false limited!)
    float stemStack[kNumRingCh] = {};
    float stereoTotalSq = 0.0f;
    float nativeTotalSq = 0.0f;
    for (uint32_t m = 0; m < frame.objectCount; ++m) {
        const auto& cmd = frame.objects[m];
        const float g2 = cmd.gain * cmd.gain;
        if (cmd.source == WorkshopSource::Diff) {
            stemStack[8] += 0.5f * g2;
            stemStack[9] += 0.5f * g2;
            stereoTotalSq += g2;
        } else {
            const int rch = resolveWorkshopRingCh(cmd.source, hasNativeSurround);
            stemStack[rch] += g2;
            if (hasNativeSurround && workshopSourceIsNativeMultich(cmd.source)) {
                nativeTotalSq += g2;
            } else {
                stereoTotalSq += g2;
            }
        }
    }
    float maxStack = 0.0f;
    for (float v : stemStack) maxStack = std::max(maxStack, v);
    const float weightedTotal = 0.5f * stereoTotalSq + 0.25f * nativeTotalSq;
    const float effectiveStack = std::max(maxStack, weightedTotal);
    const float tgtGuard = (effectiveStack > 2.5f)
        ? std::sqrt(2.5f / (2.5f + 0.5f * (effectiveStack - 2.5f)))
        : 1.0f;
    bank.smoothEnergyGuard += 0.25f * (tgtGuard - bank.smoothEnergyGuard);
    const float energyScale = bank.smoothEnergyGuard;

    // 2. Match incoming objects to active voices (by optId if set, else by (slotIdx, source))
    bool voiceClaimed[kMaxVoices] = {};
    int cmdVoice[kMaxWorkshopObjects];
    for (int m = 0; m < kMaxWorkshopObjects; ++m) cmdVoice[m] = -1;

    for (uint32_t m = 0; m < frame.objectCount; ++m) {
        const auto& cmd = frame.objects[m];
        for (int v = 0; v < kMaxVoices; ++v) {
            if (voiceClaimed[v]) continue;
            auto& vc = bank.voices[static_cast<size_t>(v)];
            if (!vc.active || vc.fadingOut) continue;
            if (vc.source != cmd.source) continue;
            const bool idMatch = (cmd.id != 0) ? (vc.optId == cmd.id) : (vc.slotIdx == static_cast<int>(m));
            if (idMatch) {
                voiceClaimed[v] = true;
                cmdVoice[m] = v;
                break;
            }
        }
    }

    // 3. Unclaimed previously active voices -> 1-block smooth fade-out (zero click on branch switch!)
    for (int v = 0; v < kMaxVoices; ++v) {
        auto& vc = bank.voices[static_cast<size_t>(v)];
        if (!vc.active) continue;
        if (vc.fadingOut) {
            // Finished its 1-block fade-out on the previous block -> release now
            vc.reset();
            continue;
        }
        if (!voiceClaimed[v]) {
            vc.fadingOut = true;
            vc.tgtLfeGain = 0.0f;
            for (int q = 0; q < kNumSH; ++q) {
                vc.tgtShAmb[q] = 0.0f;
                vc.tgtShDir[q] = 0.0f;
            }
        }
    }

    // 4. Spawn free voices for newly appearing objects & compute 3OA SH + filter + delay targets
    const float fs = static_cast<float>(sampleRate_);
    const float baseStftDelay = bank.usesStft ? static_cast<float>(stftLatency_) : 0.0f;
    const float maxAllowedDelay = static_cast<float>(ringCap_ - kBlockSize - 8);

    for (uint32_t m = 0; m < frame.objectCount; ++m) {
        const auto& cmd = frame.objects[m];
        int vi = cmdVoice[m];
        bool isNew = false;
        if (vi < 0) {
            for (int v = 0; v < kMaxVoices; ++v) {
                if (!bank.voices[static_cast<size_t>(v)].active) {
                    vi = v;
                    isNew = true;
                    break;
                }
            }
            if (vi < 0) continue; // Defensive guard (never reached with kMaxVoices = 24 >= 2 * 12)
        }

        Voice& vc = bank.voices[static_cast<size_t>(vi)];
        const float azRad = cmd.azDeg * kDeg2Rad;
        const float elRad = cmd.elDeg * kDeg2Rad;
        float shUnit[kNumSH];
        WideStage3OAUpmixer::computeFullSH3(azRad, elRad, shUnit);

        // Exact +1.62 dB parity on Headphone Play-B native sources; 1.0x unity on Home Theater & Play-A
        const float nativeCal = (!isHomeTheater && hasNativeSurround && workshopSourceIsNativeMultich(cmd.source))
            ? kNativeHeadphoneCalGain : 1.0f;
        const float effGain = cmd.gain * energyScale * nativeCal;
        const bool routeToHtLfe = (isHomeTheater && hasNativeSurround && cmd.source == WorkshopSource::NativeLFE);

        const float rm = (activeRoom == RoomProfile::Direct) ? 0.0f : std::clamp(cmd.room, 0.0f, 1.0f);
        const float wAmb = routeToHtLfe ? 0.0f : (effGain * rm);
        const float wDir = routeToHtLfe ? 0.0f : (effGain * (1.0f - rm) * ((activeRoom == RoomProfile::Direct) ? 1.0f : dirGainMatch));

        const bool srcIsStft = workshopSourceNeedsStft(cmd.source, hasNativeSurround);
        const float baseOff = srcIsStft ? 0.0f : baseStftDelay;
        const float tgtDel = std::clamp(baseOff + cmd.delayMs * 0.001f * fs, 0.0f, maxAllowedDelay);

        const float diffTheta = 0.78539816f * (1.0f - std::sin(azRad));
        const float dCos = std::cos(diffTheta);
        const float dSin = std::sin(diffTheta);

        if (isNew) {
            vc.reset();
            vc.active = true;
            vc.fadingOut = false;
            vc.source = cmd.source;
            vc.optId = cmd.id;
            vc.slotIdx = static_cast<int>(m);
            vc.curDelaySamples = tgtDel; // Snap on spawn -> zero initial Doppler chirp!
            vc.tgtDelaySamples = tgtDel;
            vc.curDiffCos = dCos;
            vc.curDiffSin = dSin;
            // curSh & curLfeGain start at 0 -> smooth 1-block linear fade-in!
        } else {
            vc.slotIdx = static_cast<int>(m);
            vc.optId = cmd.id;
            vc.tgtDelaySamples = tgtDel;
            if (snapNonStftDelay && !srcIsStft) {
                vc.curDelaySamples = tgtDel; // Avoid 75 ms Doppler pitch-drop if STFT activates mid-stream
            }
            vc.curDiffCos = dCos;
            vc.curDiffSin = dSin;
        }

        vc.useLpf  = (cmd.lpfHz < 19900.0f);
        vc.useHpf  = (cmd.hpfHz > 20.5f);
        vc.curLpfG = vc.useLpf ? tptGFromHz(cmd.lpfHz, fs) : 1.0f;
        vc.curHpfG = vc.useHpf ? tptGFromHz(cmd.hpfHz, fs) : 0.0f;
        vc.tgtLfeGain = routeToHtLfe ? effGain : 0.0f;

        for (int q = 0; q < kNumSH; ++q) {
            vc.tgtShAmb[q] = shUnit[q] * wAmb;
            vc.tgtShDir[q] = shUnit[q] * wDir;
        }
    }
}

bool WorkshopEngine::renderBankToSH(DspBank& bank,
                                    int ringWriteAtBlockStart,
                                    int ringValidAtBlockStart,
                                    bool hasNativeSurround,
                                    float* const* shAmb,
                                    float* const* shDir,
                                    float* outHtLfe,
                                    bool accumulate,
                                    bool applyXfade,
                                    bool isFadeIn,
                                    int xfadeRemStart) noexcept {
    if (!accumulate) {
        for (int q = 0; q < kNumSH; ++q) {
            std::memset(shAmb[q], 0, sizeof(float) * kBlockSize);
            std::memset(shDir[q], 0, sizeof(float) * kBlockSize);
        }
        if (outHtLfe) {
            std::memset(outHtLfe, 0, sizeof(float) * kBlockSize);
        }
    }
    bool wroteAnyDir = false;

    constexpr float kInvBlock = 1.0f / static_cast<float>(kBlockSize);
    const float aDel = delaySmoothAlpha_;
    const int mask = ringMask_;
    const bool ringFull = (ringValidAtBlockStart >= ringCap_);
    const float invXfade = 1.0f / static_cast<float>(std::max(1, xfadeTotalSamples_));

    float xfadeEnv[kBlockSize];
    if (applyXfade) {
        int rem = xfadeRemStart;
        for (int i = 0; i < kBlockSize; ++i) {
            if (rem > 0) {
                const float u = 1.0f - static_cast<float>(rem) * invXfade; // 0 -> 1
                xfadeEnv[i] = isFadeIn ? std::sin(kHalfPi * u) : std::cos(kHalfPi * u);
                --rem;
            } else {
                xfadeEnv[i] = isFadeIn ? 1.0f : 0.0f;
            }
        }
    }

    auto readRingFracFast = [&](const float* buf, int writePos, float delaySamp) noexcept -> float {
        const int dInt = static_cast<int>(delaySamp);
        const float frac = delaySamp - static_cast<float>(dInt);
        const float s0 = buf[(writePos - dInt) & mask];
        const float s1 = buf[(writePos - dInt - 1) & mask];
        return s0 + frac * (s1 - s0);
    };
    auto readRingFracGuarded = [&](const float* buf, int writePos, float delaySamp, int avail) noexcept -> float {
        const int dInt = static_cast<int>(delaySamp);
        const float frac = delaySamp - static_cast<float>(dInt);
        const float s0 = (dInt <= avail) ? buf[(writePos - dInt) & mask] : 0.0f;
        const float s1 = (dInt + 1 <= avail) ? buf[(writePos - dInt - 1) & mask] : 0.0f;
        return s0 + frac * (s1 - s0);
    };

    float voiceBuf[kBlockSize];
    for (int v = 0; v < kMaxVoices; ++v) {
        Voice& vc = bank.voices[static_cast<size_t>(v)];
        if (!vc.active) continue;

        // 1. Pull delayed source stream + apply per-voice 1st-order ZDF/TPT HPF & LPF
        const bool isDiff = (vc.source == WorkshopSource::Diff);
        const float* srcA = nullptr;
        const float* srcB = nullptr;
        if (isDiff) {
            srcA = ring_[8].data(); // DiffL
            srcB = ring_[9].data(); // DiffR
        } else {
            const int chIdx = resolveWorkshopRingCh(vc.source, hasNativeSurround);
            srcA = ring_[static_cast<size_t>(chIdx)].data();
        }

        const bool useHpf = vc.useHpf;
        const bool useLpf = vc.useLpf;
        const float gHpf = vc.curHpfG;
        const float gLpf = vc.curLpfG;
        const float dCos = vc.curDiffCos;
        const float dSin = vc.curDiffSin;
        float curDel = vc.curDelaySamples;
        const float tgtDel = vc.tgtDelaySamples;

        if (ringFull) {
            for (int i = 0; i < kBlockSize; ++i) {
                curDel += aDel * (tgtDel - curDel);
                const int wp = (ringWriteAtBlockStart + i) & mask;
                float x = isDiff
                    ? (dCos * readRingFracFast(srcA, wp, curDel) + dSin * readRingFracFast(srcB, wp, curDel))
                    : readRingFracFast(srcA, wp, curDel);

                if (useHpf) {
                    float lp, hp;
                    vc.hpf.tick(x, gHpf, lp, hp);
                    x = hp;
                } else {
                    vc.hpf.s = 0.0f;
                }
                if (useLpf) {
                    float lp, hp;
                    vc.lpf.tick(x, gLpf, lp, hp);
                    x = lp;
                } else {
                    vc.lpf.s = x;
                }
                if (applyXfade) x *= xfadeEnv[i];
                voiceBuf[i] = x;
            }
        } else {
            for (int i = 0; i < kBlockSize; ++i) {
                curDel += aDel * (tgtDel - curDel);
                const int wp = (ringWriteAtBlockStart + i) & mask;
                const int avail = ringValidAtBlockStart + i;
                float x = isDiff
                    ? (dCos * readRingFracGuarded(srcA, wp, curDel, avail) + dSin * readRingFracGuarded(srcB, wp, curDel, avail))
                    : readRingFracGuarded(srcA, wp, curDel, avail);

                if (useHpf) {
                    float lp, hp;
                    vc.hpf.tick(x, gHpf, lp, hp);
                    x = hp;
                } else {
                    vc.hpf.s = 0.0f;
                }
                if (useLpf) {
                    float lp, hp;
                    vc.lpf.tick(x, gLpf, lp, hp);
                    x = lp;
                } else {
                    vc.lpf.s = x;
                }
                if (applyXfade) x *= xfadeEnv[i];
                voiceBuf[i] = x;
            }
        }
        vc.curDelaySamples = curDel;

        // 2a. Optional Home Theater physical subwoofer discrete LFE feed
        if (outHtLfe && (std::abs(vc.curLfeGain) > 1e-7f || std::abs(vc.tgtLfeGain) > 1e-7f)) {
            const float step = (vc.tgtLfeGain - vc.curLfeGain) * kInvBlock;
            float w = vc.curLfeGain;
            for (int i = 0; i < kBlockSize; ++i) {
                outHtLfe[i] += voiceBuf[i] * w;
                w += step;
            }
        }
        vc.curLfeGain = vc.tgtLfeGain;

        // 2b. Accumulate into 16-ch shAmb & shDir with per-sample linear SH weight interpolation
        for (int q = 0; q < kNumSH; ++q) {
            const float a0 = vc.curShAmb[q];
            const float a1 = vc.tgtShAmb[q];
            if (std::abs(a0) > 1e-7f || std::abs(a1) > 1e-7f) {
                const float step = (a1 - a0) * kInvBlock;
                float w = a0;
                float* dst = shAmb[q];
                for (int i = 0; i < kBlockSize; ++i) {
                    dst[i] += voiceBuf[i] * w;
                    w += step;
                }
            }
            vc.curShAmb[q] = a1;

            const float d0 = vc.curShDir[q];
            const float d1 = vc.tgtShDir[q];
            if (std::abs(d0) > 1e-7f || std::abs(d1) > 1e-7f) {
                wroteAnyDir = true;
                const float step = (d1 - d0) * kInvBlock;
                float w = d0;
                float* dst = shDir[q];
                for (int i = 0; i < kBlockSize; ++i) {
                    dst[i] += voiceBuf[i] * w;
                    w += step;
                }
            }
            vc.curShDir[q] = d1;
        }
    }
    return wroteAnyDir;
}

// =============================================================================
// Main RT Audio Block Processor (ZERO OS Alloc, ZERO Locks)
// =============================================================================

void WorkshopEngine::processBlock(const float* inL, const float* inR,
                                  const std::array<float, kMaxWorkshopParams>& paramVals,
                                  RoomProfile fallbackRoom,
                                  float* const* outShAmb,
                                  float* const* outShDir,
                                  float* outLoDelL,
                                  float* outLoDelR,
                                  float* outRadar32,
                                  BlockOutputInfo& outInfo,
                                  const Obr3OAPool& obrPool,
                                  bool includeObrBassDelay,
                                  const std::array<float, kMaxWorkshopObjects>* orbAzOffsetDeg,
                                  const std::array<float, kMaxWorkshopObjects>* orbElOffsetDeg,
                                  const std::array<float, kMaxWorkshopObjects>* orbGainMul,
                                  const float* const* nativeCh,
                                  int nativeChCount,
                                  bool nativeIs51,
                                  float* outHtLfe,
                                  int overrideBassDelaySamples,
                                  float overrideDirGainMatch) noexcept {
    const bool hasNative = (nativeCh != nullptr && nativeChCount >= 6);
    const bool isHomeTheater = (outHtLfe != nullptr);

    // 1. Wait-free pickup of any newly compiled Lua VM slot
    const int nextSlot = pendingSlot_.exchange(-1, std::memory_order_acq_rel);
    if (nextSlot >= 0 && slots_) {
        auto& slots = *slots_;
        if (rtSlot_ >= 0) {
            slots[static_cast<size_t>(rtSlot_)].state.store(WorkshopSlotState::Free, std::memory_order_release);
        }
        slots[static_cast<size_t>(nextSlot)].state.store(WorkshopSlotState::RtOwned, std::memory_order_relaxed);
        rtSlot_ = nextSlot;
        const auto& sl = slots[static_cast<size_t>(rtSlot_)];
        activeUsesStftStereo_.store(sl.usesStftStereo, std::memory_order_relaxed);
        activeUsesStftSurround_.store(sl.usesStftSurround, std::memory_order_relaxed);

        // Flip DSP bank for 15 ms equal-power crossfade! Outgoing bank stays intact with frozen lastFrame.
        activeBank_ ^= 1;
        banks_[static_cast<size_t>(activeBank_)].reset();
        banks_[static_cast<size_t>(activeBank_)].usesStft = hasNative ? sl.usesStftSurround : sl.usesStftStereo;
        xfadeSamplesLeft_ = xfadeTotalSamples_;
    }

    const double dtSec = static_cast<double>(kBlockSize) / static_cast<double>(sampleRate_);
    WorkshopMeterSnapshot meterSnap = meterDet_.process(inL, inR, kBlockSize, static_cast<float>(dtSec));
    meterSnap.channels = hasNative ? (nativeIs51 ? 6 : 8) : 2;

    // 2. Evaluate active Lua VM once (strictly <= 1500 instructions, ~2-12 us)
    float evalUs = 0.0f;
    bool slotFaulted = false;
    bool snapNonStftDelay = false;
    const char* faultMsg = "";
    if (slots_ && rtSlot_ >= 0) {
        WorkshopVmSlot& slot = (*slots_)[static_cast<size_t>(rtSlot_)];
        if (!slot.faulted) {
            const auto t0 = std::chrono::steady_clock::now();
            const bool ok = evalWorkshopSlotRt(slot, dtSec, meterSnap, paramVals, liveFrame_);
            const auto t1 = std::chrono::steady_clock::now();
            evalUs = static_cast<float>(std::chrono::duration<double, std::micro>(t1 - t0).count());
            if (!ok) {
                slot.faulted = true;
            } else {
                banks_[static_cast<size_t>(activeBank_)].lastFrame = liveFrame_;
            }
        }
        slotFaulted = slot.faulted;
        faultMsg = slot.lastError;
        // Re-sync runtime conditional STFT activation per channel plane
        const bool slotNeedsStft = hasNative ? slot.usesStftSurround : slot.usesStftStereo;
        if (slotNeedsStft && !banks_[static_cast<size_t>(activeBank_)].usesStft) {
            banks_[static_cast<size_t>(activeBank_)].usesStft = true;
            snapNonStftDelay = true;
            if (hasNative) activeUsesStftSurround_.store(true, std::memory_order_relaxed);
            else           activeUsesStftStereo_.store(true, std::memory_order_relaxed);
        }
    } else {
        // Defensive fallback if no script has been published yet: clean virtual stereo +-30 deg
        liveFrame_.objectCount = 2;
        liveFrame_.objects[0] = WorkshopObjectCmd{ WorkshopSource::L, 0,  30.0f, 0.0f, 1.0f, 1.0f, 20000.0f, 20.0f, 0.0f };
        liveFrame_.objects[1] = WorkshopObjectCmd{ WorkshopSource::R, 0, -30.0f, 0.0f, 1.0f, 1.0f, 20000.0f, 20.0f, 0.0f };
        liveFrame_.hasExplicitRoom = false;
        liveFrame_.hasExplicitBassBypass = false;
        banks_[static_cast<size_t>(activeBank_)].lastFrame = liveFrame_;
    }

    const WorkshopSceneFrame& rawFrame = banks_[static_cast<size_t>(activeBank_)].lastFrame;

    // Apply lock-free interactive 3D dome orb offsets onto a stack copy (never mutates lastFrame!)
    WorkshopSceneFrame effFrame = rawFrame;
    if (orbAzOffsetDeg || orbElOffsetDeg || orbGainMul) {
        const uint32_t objN = std::min<uint32_t>(effFrame.objectCount, static_cast<uint32_t>(kMaxWorkshopObjects));
        for (uint32_t m = 0; m < objN; ++m) {
            auto& obj = effFrame.objects[m];
            if (orbAzOffsetDeg) {
                const float dAz = (*orbAzOffsetDeg)[m];
                if (std::isfinite(dAz) && dAz != 0.0f) {
                    obj.azDeg = std::remainder(obj.azDeg + dAz, 360.0f);
                }
            }
            if (orbElOffsetDeg) {
                const float dEl = (*orbElOffsetDeg)[m];
                if (std::isfinite(dEl) && dEl != 0.0f) {
                    obj.elDeg = std::clamp(obj.elDeg + dEl, -90.0f, 90.0f);
                }
            }
            if (orbGainMul) {
                const float gMul = (*orbGainMul)[m];
                if (std::isfinite(gMul) && gMul != 1.0f) {
                    obj.gain = std::clamp(obj.gain * std::clamp(gMul, 0.0f, 2.0f), 0.0f, 2.0f);
                }
            }
        }
    }

    // 3. Smart bassBypass inference (never infer from instantaneous azDeg, and ALWAYS disable for discrete
    //    native 5.1/7.1 Play-B sources to prevent +6..9 dB double bass!).
    bool anyUsesNativeSrc = false;
    bool anyUsesBass      = false;
    bool allHaveHpf       = (effFrame.objectCount > 0);
    for (uint32_t m = 0; m < effFrame.objectCount; ++m) {
        const auto& c = effFrame.objects[m];
        if (workshopSourceIsNativeMultich(c.source)) anyUsesNativeSrc = true;
        if (c.source == WorkshopSource::Bass || c.source == WorkshopSource::NativeLFE) anyUsesBass = true;
        if (c.hpfHz < 80.0f) allHaveHpf = false;
    }
    bool useBassBypass = true;
    if (hasNative && anyUsesNativeSrc) {
        useBassBypass = false;
    } else if (effFrame.hasExplicitBassBypass) {
        useBassBypass = effFrame.bassBypass;
    } else if (effFrame.objectCount > 0 && (anyUsesBass || allHaveHpf)) {
        useBassBypass = false;
    }

    const bool needStft = banks_[static_cast<size_t>(activeBank_)].usesStft ||
                          (xfadeSamplesLeft_ > 0 && banks_[static_cast<size_t>(activeBank_ ^ 1)].usesStft);
    const int activeStftLat = banks_[static_cast<size_t>(activeBank_)].usesStft ? stftLatency_ : 0;

    // 4. LR4 80 Hz split + clickless 15 ms crossfade whenever bassBypass changes dynamically!
    const int rendererBassDelay = (overrideBassDelaySamples >= 0) ? overrideBassDelaySamples : obrPool.measuredLowFreqDelay();
    const int desiredBassDelay = activeStftLat + (includeObrBassDelay ? rendererBassDelay : 0);
    const float targetBypass = useBassBypass ? 1.0f : 0.0f;
    if (!bassBypassInited_) {
        bassBypassMix_ = targetBypass;
        bassBypassInited_ = true;
        lastBassDelaySamp_ = desiredBassDelay;
    }
    // Hold bass delay tap steady while ramping bassBypass OFF (prevents 960-sample read-pointer click mid-fade!)
    const int bassDelaySamp = (targetBypass == 0.0f && bassBypassMix_ > 0.0f) ? lastBassDelaySamp_ : desiredBassDelay;
    if (targetBypass > 0.0f || bassBypassMix_ <= 0.0f) {
        lastBassDelaySamp_ = desiredBassDelay;
    }
    wsLr4_.processSplit(inL, inR, hiL_.data(), hiR_.data(), loL_.data(), loR_.data(),
                        kBlockSize, bassDelaySamp);

    const float stepBypass = 1.0f / static_cast<float>(std::max(64, xfadeTotalSamples_));
    bool anyBassBypassOut = false;
    const float* feedL = nullptr;
    const float* feedR = nullptr;

    if (bassBypassMix_ == targetBypass) {
        feedL = useBassBypass ? hiL_.data() : inL;
        feedR = useBassBypass ? hiR_.data() : inR;
        anyBassBypassOut = useBassBypass;
        if (outLoDelL && outLoDelR) {
            if (useBassBypass) {
                std::memcpy(outLoDelL, loL_.data(), sizeof(float) * kBlockSize);
                std::memcpy(outLoDelR, loR_.data(), sizeof(float) * kBlockSize);
            } else {
                std::memset(outLoDelL, 0, sizeof(float) * kBlockSize);
                std::memset(outLoDelR, 0, sizeof(float) * kBlockSize);
            }
        }
    } else {
        float m = bassBypassMix_;
        for (int i = 0; i < kBlockSize; ++i) {
            if (m < targetBypass) m = std::min(targetBypass, m + stepBypass);
            else if (m > targetBypass) m = std::max(targetBypass, m - stepBypass);
            feedL_[i] = inL[i] + m * (hiL_[i] - inL[i]);
            feedR_[i] = inR[i] + m * (hiR_[i] - inR[i]);
            if (outLoDelL && outLoDelR) {
                outLoDelL[i] = loL_[i] * m;
                outLoDelR[i] = loR_[i] * m;
            }
            if (m > 1e-6f) anyBassBypassOut = true;
        }
        bassBypassMix_ = m;
        feedL = feedL_.data();
        feedR = feedR_.data();
    }

    // 5. Run 5-stem STFT extractor ONLY when needed (0 FFT CPU for pure L/R/Mono & native 7.1 Play-B scripts!)
    if (needStft) {
        if (!stftWasActive_) {
            resetStft();
            stftWasActive_ = true;
        }
        runStftBlock(feedL, feedR, stftC_.data(), stftSL_.data(), stftSR_.data(), stftDL_.data(), stftDR_.data());
    } else if (stftWasActive_) {
        resetStft();
    }

    // 6. Write stereo/STFT channels (0..9) + layout-aware discrete 5.1/7.1 channels (10..17 when active)
    const int blockWriteStart = ringWrite_;
    const int blockValidStart = ringValidSamples_;
    const float monoScale = 0.5f * centerScale_;
    const float cScale    = centerScale_;
    for (int i = 0; i < kBlockSize; ++i) {
        const int wp = (blockWriteStart + i) & ringMask_;
        const float l = feedL[i];
        const float r = feedR[i];
        ring_[0][static_cast<size_t>(wp)] = l;
        ring_[1][static_cast<size_t>(wp)] = r;
        ring_[2][static_cast<size_t>(wp)] = (l + r) * monoScale;
        ring_[3][static_cast<size_t>(wp)] = (l - r) * kInvSqrt2;
        // True zero-delay 4th-order Linkwitz-Riley (-24 dB/oct @ 80 Hz) Bass stem (zero vocal bleed!)
        ring_[4][static_cast<size_t>(wp)] = bassLp4_.tick((inL[i] + inR[i]) * monoScale);
        if (needStft) {
            ring_[5][static_cast<size_t>(wp)] = stftC_[i] * cScale;
            ring_[6][static_cast<size_t>(wp)] = stftSL_[i];
            ring_[7][static_cast<size_t>(wp)] = stftSR_[i];
            ring_[8][static_cast<size_t>(wp)] = stftDL_[i];
            ring_[9][static_cast<size_t>(wp)] = stftDR_[i];
        } else {
            ring_[5][static_cast<size_t>(wp)] = 0.0f;
            ring_[6][static_cast<size_t>(wp)] = 0.0f;
            ring_[7][static_cast<size_t>(wp)] = 0.0f;
            ring_[8][static_cast<size_t>(wp)] = 0.0f;
            ring_[9][static_cast<size_t>(wp)] = 0.0f;
        }
    }
    if (hasNative) {
        // Windows 5.1 puts surrounds in ch4/ch5 (map to SL/SR, RL/RR=0); 7.1 puts RL/RR in ch4/5 and SL/SR in ch6/7.
        // Stored at exact 1.0x unity (never apply stereo centerScale_ to discrete NativeFC!).
        const float* ch0 = nativeCh[0];
        const float* ch1 = nativeCh[1];
        const float* ch2 = nativeCh[2];
        const float* ch3 = nativeCh[3];
        const float* ch4 = nativeCh[4];
        const float* ch5 = nativeCh[5];
        const float* ch6 = (!nativeIs51 && nativeChCount > 6) ? nativeCh[6] : nullptr;
        const float* ch7 = (!nativeIs51 && nativeChCount > 7) ? nativeCh[7] : nullptr;
        for (int i = 0; i < kBlockSize; ++i) {
            const int wp = (blockWriteStart + i) & ringMask_;
            ring_[10][static_cast<size_t>(wp)] = ch0[i];
            ring_[11][static_cast<size_t>(wp)] = ch1[i];
            ring_[12][static_cast<size_t>(wp)] = ch2[i];
            ring_[13][static_cast<size_t>(wp)] = ch3[i];
            if (nativeIs51) {
                ring_[14][static_cast<size_t>(wp)] = 0.0f;
                ring_[15][static_cast<size_t>(wp)] = 0.0f;
                ring_[16][static_cast<size_t>(wp)] = ch4[i];
                ring_[17][static_cast<size_t>(wp)] = ch5[i];
            } else {
                ring_[14][static_cast<size_t>(wp)] = ch4[i];
                ring_[15][static_cast<size_t>(wp)] = ch5[i];
                ring_[16][static_cast<size_t>(wp)] = ch6 ? ch6[i] : 0.0f;
                ring_[17][static_cast<size_t>(wp)] = ch7 ? ch7[i] : 0.0f;
            }
        }
    }
    ringWrite_ = (blockWriteStart + kBlockSize) & ringMask_;
    ringValidSamples_ = std::min(ringCap_, ringValidSamples_ + kBlockSize);

    // 7. Resolve active room & direct gain matching
    const RoomProfile activeRoom = effFrame.hasExplicitRoom ? effFrame.roomProfile : fallbackRoom;
    const int rIdx = std::clamp(static_cast<int>(activeRoom), 0, 2);
    const auto& rCal = obrPool.roomCal(activeRoom);
    const auto& dCal = obrPool.roomCal(RoomProfile::Direct);
    const float dirGainMatch = (activeRoom != RoomProfile::Direct)
        ? ((overrideDirGainMatch > 0.0f)
               ? std::clamp(overrideDirGainMatch, 0.5f, 2.0f)
               : std::clamp(rCal.frontalVocalGain / std::max(dCal.frontalVocalGain, 1e-4f), 0.5f, 2.0f))
        : 1.0f;

    // 8. Render active bank (+ outgoing bank during 15 ms script hot-swap crossfade)
    DspBank& curBank = banks_[static_cast<size_t>(activeBank_)];
    updateBankTargets(curBank, effFrame, activeRoom, dirGainMatch, hasNative, isHomeTheater, snapNonStftDelay, false);

    const bool inXfade = (xfadeSamplesLeft_ > 0);
    bool wroteDir = renderBankToSH(curBank, blockWriteStart, blockValidStart, hasNative,
                                   outShAmb, outShDir, outHtLfe,
                                   /*accumulate=*/false, /*applyXfade=*/inXfade, /*isFadeIn=*/true, xfadeSamplesLeft_);

    if (inXfade) {
        DspBank& outBank = banks_[static_cast<size_t>(activeBank_ ^ 1)];
        updateBankTargets(outBank, outBank.lastFrame, activeRoom, dirGainMatch, hasNative, isHomeTheater, false, true);
        if (renderBankToSH(outBank, blockWriteStart, blockValidStart, hasNative,
                           outShAmb, outShDir, outHtLfe,
                           /*accumulate=*/true, /*applyXfade=*/true, /*isFadeIn=*/false, xfadeSamplesLeft_)) {
            wroteDir = true;
        }
        xfadeSamplesLeft_ = std::max(0, xfadeSamplesLeft_ - kBlockSize);
    }

    // 9. Accurate shDir activity detection (covers active voices, fading-out voices, and hot-swap tails!)
    const bool hasDir = (activeRoom == RoomProfile::Direct) || wroteDir;

    // 10. Compute 32-sector 3OA max-rE polar radar for seamless UI dome integration
    if (outRadar32) {
        float blockRadar[kRadarSectors] = {};
        WideStage3OAUpmixer::computeHorizontalMaxRERadar(outShAmb, outShDir, hasDir, kBlockSize, blockRadar);
        const float tauRatio = static_cast<float>(kBlockSize) / std::max(1.0f, static_cast<float>(sampleRate_) * 0.015f);
        const float aR = tauRatio / (1.0f + tauRatio);
        for (int s = 0; s < kRadarSectors; ++s) {
            radarSmooth_[s] += aR * (blockRadar[s] - radarSmooth_[s]);
            outRadar32[s] = radarSmooth_[s];
        }
    }

    // 11. Publish lock-free UI telemetry snapshot (live 3D object coordinates + raw script coords + 4-band meters)
    WorkshopTelemetrySnapshot tel{};
    tel.objectCount = effFrame.objectCount;
    for (uint32_t m = 0; m < effFrame.objectCount; ++m) {
        const auto& c = effFrame.objects[m];
        const auto& rc = rawFrame.objects[m];
        tel.objects[m].azDeg      = c.azDeg;
        tel.objects[m].elDeg      = c.elDeg;
        tel.objects[m].rawAzDeg   = rc.azDeg;
        tel.objects[m].rawElDeg   = rc.elDeg;
        tel.objects[m].gain       = c.gain;
        tel.objects[m].source     = static_cast<uint8_t>(c.source);
        tel.objects[m].colorGroup = workshopSourceColorGroup(c.source);
        tel.objects[m].active     = 1;
    }
    tel.meter         = meterSnap;
    tel.activeRoom    = activeRoom;
    tel.faulted       = slotFaulted;
    tel.limited       = effFrame.objectsTruncated || (curBank.smoothEnergyGuard < 0.98f);
    tel.usesStft      = curBank.usesStft;
    tel.inputChannels = static_cast<uint8_t>(meterSnap.channels);
    tel.evalTimeUs    = evalUs;
    if (slotFaulted && faultMsg && *faultMsg) {
        std::strncpy(tel.faultMsg, faultMsg, sizeof(tel.faultMsg) - 1);
        tel.faultMsg[sizeof(tel.faultMsg) - 1] = '\0';
    }
    telemetryBuf_.write(tel);

    // 12. Fill output info
    outInfo.activeRoom        = activeRoom;
    outInfo.useBassBypass     = anyBassBypassOut;
    outInfo.hasDirectSignal   = hasDir;
    outInfo.roomTrimDb        = kWorkshopRoomTrimDb[rIdx];
    outInfo.dirGainMatch      = dirGainMatch;
    outInfo.activeStftLatency = activeStftLat;
}

}  // namespace spatial
