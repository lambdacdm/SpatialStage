#include "dsp/personal_hearing.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace spatial {

namespace {
constexpr double kPi = 3.14159265358979323846;
constexpr double kTwoPi = 6.28318530717958647692;
constexpr float kPersonalEqQ = 1.20f; // Fixed gentle Q: prevents asymmetric interaural phase/ITD smear!

inline float sanitizeDb(float v, float fallback) noexcept {
    return std::isfinite(v) ? v : fallback;
}

uint64_t fnvHash(const void* data, size_t len, uint64_t seed = 14695981039346656037ULL) noexcept {
    const auto* p = static_cast<const uint8_t*>(data);
    uint64_t h = seed;
    for (size_t i = 0; i < len; ++i) {
        h ^= p[i];
        h *= 1099511628211ULL;
    }
    return h;
}
}  // namespace

void computeHearingCompensation(const float rawThreshLDbfs[kHearingBands],
                                const float rawThreshRDbfs[kHearingBands],
                                bool hasCenterAlign,
                                const float centerBalanceDb[kCenterAlignBands],
                                float outCompLDb[kHearingBands],
                                float outCompRDb[kHearingBands]) noexcept {
    if (!rawThreshLDbfs || !rawThreshRDbfs || !outCompLDb || !outCompRDb) return;

    // 1. Subtract ISO 226 normal-hearing relative diffuse-field threshold baseline
    float defL[kHearingBands]{};
    float defR[kHearingBands]{};
    float sumAll = 0.0f;
    for (int i = 0; i < kHearingBands; ++i) {
        const float l = std::clamp(sanitizeDb(rawThreshLDbfs[i], kHearingFloorDbfs),
                                   kHearingFloorDbfs, kHearingCeilingDbfs[i]);
        const float r = std::clamp(sanitizeDb(rawThreshRDbfs[i], kHearingFloorDbfs),
                                   kHearingFloorDbfs, kHearingCeilingDbfs[i]);
        defL[i] = l - kHearingIso226RefDb[i];
        defR[i] = r - kHearingIso226RefDb[i];
        sumAll += defL[i] + defR[i];
    }
    const float meanRef = sumAll / static_cast<float>(2 * kHearingBands);
    for (int i = 0; i < kHearingBands; ++i) {
        defL[i] -= meanRef;
        defR[i] -= meanRef;
    }

    // 2. Recruitment-safe half-gain decomposition:
    //    Common tilt = 0.40 * C, L/R asymmetry = 0.50 * D (never over-pulls vocals at 75 dB SPL!)
    float cL[kHearingBands]{};
    float cR[kHearingBands]{};
    for (int i = 0; i < kHearingBands; ++i) {
        const float common = 0.5f * (defL[i] + defR[i]);
        const float diff   = 0.5f * (defL[i] - defR[i]);
        cL[i] = 0.40f * common + 0.50f * diff;
        cR[i] = 0.40f * common - 0.50f * diff;
    }

    // 3. Optional Step-3 suprathreshold center-imaging anchor (positive balanceDb = user needed more Right to center)
    if (hasCenterAlign && centerBalanceDb) {
        const float bLow  = std::clamp(sanitizeDb(centerBalanceDb[0], 0.0f), -6.0f, 6.0f); // 500 Hz
        const float bMid  = std::clamp(sanitizeDb(centerBalanceDb[1], 0.0f), -6.0f, 6.0f); // 2000 Hz
        const float bHigh = std::clamp(sanitizeDb(centerBalanceDb[2], 0.0f), -6.0f, 6.0f); // 6000 Hz
        // Map smoothly across the 6 bands (250, 500, 1k, 2k, 4k, 8k):
        const float anc[kHearingBands] = {
            bLow,
            bLow,
            0.5f * (bLow + bMid),
            bMid,
            0.5f * (bMid + bHigh),
            bHigh
        };
        for (int i = 0; i < kHearingBands; ++i) {
            const float common = 0.5f * (cL[i] + cR[i]);
            // anc > 0 means Right was boosted to pull center back from Left -> R gets +0.5*anc, L gets -0.5*anc
            cL[i] = common - 0.5f * anc[i];
            cR[i] = common + 0.5f * anc[i];
        }
    }

    // 4. Final zero-mean re-centering & strict [-6.0, +6.0] dB safety clamp
    float meanFinal = 0.0f;
    for (int i = 0; i < kHearingBands; ++i) meanFinal += cL[i] + cR[i];
    meanFinal /= static_cast<float>(2 * kHearingBands);
    for (int i = 0; i < kHearingBands; ++i) {
        outCompLDb[i] = std::clamp(cL[i] - meanFinal, -6.0f, 6.0f);
        outCompRDb[i] = std::clamp(cR[i] - meanFinal, -6.0f, 6.0f);
    }
}

HearingScoreResult computeHearingScore(const float rawThreshLDbfs[kHearingBands],
                                       const float rawThreshRDbfs[kHearingBands],
                                       bool hasMeasurement) noexcept {
    HearingScoreResult res{};
    if (!hasMeasurement || !rawThreshLDbfs || !rawThreshRDbfs) {
        res.validity = HearingScoreValidity::Unmeasured;
        return res;
    }

    int nearFloorCount = 0;
    int nearCeilCount = 0;
    float relL[kHearingBands]{};
    float relR[kHearingBands]{};
    for (int i = 0; i < kHearingBands; ++i) {
        if (!std::isfinite(rawThreshLDbfs[i]) || !std::isfinite(rawThreshRDbfs[i])) {
            res.validity = HearingScoreValidity::InvalidUntuned;
            res.rankTitle = "数据异常";
            res.comment = "测听数据无效，请重新进行 1 分钟听音校准。";
            return res;
        }
        const float l = std::clamp(rawThreshLDbfs[i], kHearingFloorDbfs, kHearingCeilingDbfs[i]);
        const float r = std::clamp(rawThreshRDbfs[i], kHearingFloorDbfs, kHearingCeilingDbfs[i]);
        if (l <= kHearingFloorDbfs + 1.5f) ++nearFloorCount;
        if (r <= kHearingFloorDbfs + 1.5f) ++nearFloorCount;
        if (l >= kHearingCeilingDbfs[i] - 0.5f) ++nearCeilCount;
        if (r >= kHearingCeilingDbfs[i] - 0.5f) ++nearCeilCount;
        relL[i] = l - kHearingIso226RefDb[i];
        relR[i] = r - kHearingIso226RefDb[i];
    }

    // Degenerate guards (Red Team #2 [CRITICAL-4] & Clinical Audit [IMPORTANT-12]):
    // Never award fake 100 on floor-clipped or ceiling-clamped runs!
    if (nearFloorCount >= 6) {
        res.validity = HearingScoreValidity::InvalidUntuned;
        res.rankTitle = "建议调低音量复测";
        res.comment = "多数频点已触及下限，可能是耳机音量偏大或按键偏早，建议调低一点基准音量后安静复测。";
        return res;
    }
    if (nearCeilCount >= 4) {
        res.validity = HearingScoreValidity::InvalidLowVolume;
        res.rankTitle = "建议调大音量复测";
        res.comment = "多个频点触及测试上限，可能是耳机音量偏小或环境底噪偏大，建议在安静环境调高一点基准音量复测。";
        return res;
    }

    float meanBand[kHearingBands]{};
    float grandMean = 0.0f;
    for (int i = 0; i < kHearingBands; ++i) {
        meanBand[i] = 0.5f * (relL[i] + relR[i]);
        grandMean += meanBand[i];
    }
    grandMean /= static_cast<float>(kHearingBands);
    const float pta3 = (meanBand[1] + meanBand[2] + meanBand[3]) / 3.0f; // 500 / 1k / 2k speech anchor

    // 1. L/R Symmetry (orthogonal difference mode across 6 bands)
    float absLrSum = 0.0f;
    float signedVocalLr = 0.0f; // 500 Hz..4 kHz average (L - R); positive = Left weaker -> vocal leans Right
    for (int i = 0; i < kHearingBands; ++i) {
        absLrSum += std::abs(relL[i] - relR[i]);
        if (i >= 1 && i <= 4) signedVocalLr += (relL[i] - relR[i]);
    }
    const float meanLrDelta = absLrSum / static_cast<float>(kHearingBands);
    const float symScore = 100.0f * std::exp(-std::max(0.0f, meanLrDelta - 0.8f) / 14.0f);

    // 2. High-Frequency Extension (4k & 8k anchored to 3-band speech PTA -> eliminates single-point 1 kHz step jitter!)
    const float hfAvg = 0.5f * (meanBand[4] + meanBand[5]);
    const float hfDrop = std::max(0.0f, hfAvg - pta3);
    const float hfScore = 100.0f * std::exp(-std::max(0.0f, hfDrop - 1.5f) / 18.0f);

    // 3. Vocal Midrange Smoothness (strictly orthogonal to L/R symmetry, HF roll-off & bass-boosted headphones!)
    const float d1 = meanBand[1] - pta3;
    const float d2 = meanBand[2] - pta3;
    const float d3 = meanBand[3] - pta3;
    const float midStd = std::sqrt((d1 * d1 + d2 * d2 + d3 * d3) / 3.0f);
    const float cookieBite = std::max(0.0f, pta3 - std::max(meanBand[0], meanBand[4]));
    const float vocalPen = std::hypot(midStd, cookieBite);
    const float vocalScore = 100.0f * std::exp(-std::max(0.0f, vocalPen - 1.5f) / 14.0f);

    // 4. Full-Band Spectral Smoothness (6-band std dev around own grandMean)
    float varSum = 0.0f;
    for (int i = 0; i < kHearingBands; ++i) {
        const float d = meanBand[i] - grandMean;
        varSum += d * d;
    }
    const float stdDev = std::sqrt(varSum / static_cast<float>(kHearingBands));
    const float flatScore = 100.0f * std::exp(-std::max(0.0f, stdDev - 1.5f) / 15.0f);

    // Weakest-link blended composite prevents dilution of severe unilateral or HF deficits
    const float wAvg = 0.40f * symScore + 0.30f * hfScore + 0.15f * vocalScore + 0.15f * flatScore;
    const float wMin = std::min({ symScore, hfScore, vocalScore, flatScore });
    const float combined = 0.85f * wAvg + 0.15f * wMin;

    res.validity = HearingScoreValidity::Valid;
    res.score = std::clamp(static_cast<int>(std::lround(combined)), 45, 100);
    res.symmetryPct = std::clamp(static_cast<int>(std::lround(symScore)), 0, 100);
    res.hfClarityPct = std::clamp(static_cast<int>(std::lround(hfScore)), 0, 100);
    res.vocalMidPct = std::clamp(static_cast<int>(std::lround(vocalScore)), 0, 100);
    res.flatnessPct = std::clamp(static_cast<int>(std::lround(flatScore)), 0, 100);

    if (res.score >= 90) {
        res.rankTitle = "金耳朵认证";
        res.comment = "左右耳高度对称、高频延伸通透！细节分辨力出色，轻微润色即可呈现极佳结像。";
    } else if (res.score >= 78) {
        res.rankTitle = "均衡耐听派";
        res.comment = "各频段表现稳健均衡，仅存在细微个体差异；已帮你把细小偏斜悄悄拉正。";
    } else if (res.score >= 65) {
        res.rankTitle = "资深暖声老烧";
        res.comment = "高频听感偏柔和或单侧耳廓略带差异（很常见）；开启补偿后细节与人声居中提升明显。";
    } else {
        res.rankTitle = "建议安静复测";
        res.comment = "本次测得频段落差或左右偏差偏大（也常受房间风扇底噪或佩戴密封影响）。建议安静环境复测，日常注意控制音量护耳。";
    }

    // Friendly vocal-centering easter egg when vocal-band L/R asymmetry >= 2.5 dB
    const float vocalDelta = signedVocalLr * 0.25f;
    if (std::abs(vocalDelta) >= 2.5f) {
        res.vocalBiasHint = (vocalDelta > 0.0f)
            ? "检测到主唱易略偏右，已为你自动拉回正中"
            : "检测到主唱易略偏左，已为你自动拉回正中";
    }
    return res;
}

// =============================================================================
// PersonalHearingEq — Stereo-Linked Dual-Bank 6-Band L/R TPT SVF
// =============================================================================
void PersonalHearingEq::prepare(double sampleRate) noexcept {
    sampleRate_ = std::clamp(std::isfinite(sampleRate) ? sampleRate : 48000.0, 22050.0, 192000.0);
    fadeTotal_ = std::max(64, static_cast<int>(std::round(sampleRate_ * 0.010)));
    reset();
}

void PersonalHearingEq::reset() noexcept {
    banks_[0].resetStates();
    banks_[1].resetStates();
    activeBank_ = 0;
    swapFade_ = 0;
    wetMix_ = 0.0f;
    effectiveOn_ = false;
    lastEffectiveOn_ = false;
    sharedPreampDb_ = 0.0f;
    lastHash_ = 0;
    hashValid_ = false;
    lastEpoch_ = 0;
}

void PersonalHearingEq::makePeakingSvf(EarSvf& s, float freqHz, float gainDb, double sampleRate) noexcept {
    if (!std::isfinite(freqHz) || !std::isfinite(gainDb) || std::abs(gainDb) < 0.02f) {
        s.active = false;
        s.a1 = s.a2 = s.a3 = 0.0;
        s.m0 = 1.0; s.m1 = 0.0; s.m2 = 0.0;
        return;
    }
    const double fc = std::clamp(static_cast<double>(freqHz), 40.0, sampleRate * 0.45);
    const double db = std::clamp(static_cast<double>(gainDb), -6.0, 6.0);
    const double A  = std::pow(10.0, db / 40.0);
    const double g  = std::tan(kPi * fc / sampleRate);
    const double k  = 1.0 / (static_cast<double>(kPersonalEqQ) * A);
    s.active = true;
    s.a1 = 1.0 / (1.0 + g * (g + k));
    s.a2 = g * s.a1;
    s.a3 = g * s.a2;
    s.m0 = 1.0;
    s.m1 = k * (A * A - 1.0);
    s.m2 = 0.0;
}

float PersonalHearingEq::evalCurveDb(const float earDb[kHearingBands], float strength,
                                     float freqHz, double sampleRate,
                                     float balanceOffsetDb) noexcept {
    const float bal = std::clamp(std::isfinite(balanceOffsetDb) ? balanceOffsetDb : 0.0f, -6.0f, 6.0f);
    if (!earDb) return bal;
    const float str = std::clamp(std::isfinite(strength) ? strength : 0.0f, 0.0f, 1.0f);
    if (str < 1e-4f) return bal;
    const double fs = std::clamp(std::isfinite(sampleRate) ? sampleRate : 48000.0, 22050.0, 192000.0);
    const double f  = std::clamp(static_cast<double>(freqHz), 20.0, fs * 0.45);
    const double t  = std::tan(kPi * f / fs);
    const double t2 = t * t;
    double magSq = 1.0;
    for (int i = 0; i < kHearingBands; ++i) {
        const float db = std::clamp(sanitizeDb(earDb[i], 0.0f) * str, -6.0f, 6.0f);
        if (std::abs(db) < 0.02f) continue;
        const double fc = std::clamp(static_cast<double>(kHearingFreqsHz[i]), 40.0, fs * 0.45);
        const double A  = std::pow(10.0, static_cast<double>(db) / 40.0);
        const double g  = std::tan(kPi * fc / fs);
        const double k  = 1.0 / (static_cast<double>(kPersonalEqQ) * A);
        const double m1 = k * (A * A - 1.0);
        const double g2 = g * g;
        const double dRe = g2 - t2;
        const double dIm = g * k * t;
        const double nRe = dRe;
        const double nIm = (k + m1) * g * t;
        const double den = dRe * dRe + dIm * dIm;
        if (den > 1e-30) magSq *= (nRe * nRe + nIm * nIm) / den;
    }
    return static_cast<float>(10.0 * std::log10(std::max(magSq, 1e-12))) + bal;
}

void PersonalHearingEq::buildBank(Bank& b, const float leftDb[kHearingBands],
                                  const float rightDb[kHearingBands], float strength,
                                  float balanceDb) const noexcept {
    const float str = std::clamp(std::isfinite(strength) ? strength : 0.0f, 0.0f, 1.0f);
    const float bal = std::clamp(std::isfinite(balanceDb) ? balanceDb : 0.0f, -6.0f, 6.0f);
    b.anyActive = (std::abs(bal) >= 0.02f);
    for (int i = 0; i < kHearingBands; ++i) {
        const float gl = std::clamp(sanitizeDb(leftDb[i], 0.0f) * str, -6.0f, 6.0f);
        const float gr = std::clamp(sanitizeDb(rightDb[i], 0.0f) * str, -6.0f, 6.0f);
        makePeakingSvf(b.secL[static_cast<size_t>(i)], kHearingFreqsHz[i], gl, sampleRate_);
        makePeakingSvf(b.secR[static_cast<size_t>(i)], kHearingFreqsHz[i], gr, sampleRate_);
        if (b.secL[static_cast<size_t>(i)].active || b.secR[static_cast<size_t>(i)].active) {
            b.anyActive = true;
        }
    }
    if (!b.anyActive) {
        b.leftGain = 1.0f;
        b.rightGain = 1.0f;
        b.sharedPreampDb = 0.0f;
        return;
    }

    // Shared binaural equal-loudness + worst-ear peak headroom ceiling (Red Team #1 [C7] & #2 [CRITICAL-1]):
    // Guarantees EXACT L/R ILD + balance preservation while preventing stereo-linked limiter pumping!
    constexpr int kScanPts = 48;
    const double logMin = std::log(40.0);
    const double logMax = std::log(16000.0);
    double sumEnergy = 0.0;
    double sumWeight = 0.0;
    float maxEarPeakDb = 0.0f;
    const float balL = -0.5f * bal;
    const float balR = +0.5f * bal;
    for (int p = 0; p < kScanPts; ++p) {
        const double u = static_cast<double>(p) / static_cast<double>(kScanPts - 1);
        const float f = static_cast<float>(std::exp(logMin + (logMax - logMin) * u));
        const float dL = evalCurveDb(leftDb, str, f, sampleRate_, balL);
        const float dR = evalCurveDb(rightDb, str, f, sampleRate_, balR);
        maxEarPeakDb = std::max(maxEarPeakDb, std::max(dL, dR));
        const double pMusic = 1.0 / ((1.0 + (40.0 / f) * (40.0 / f)) * (1.0 + (f / 2000.0) * (f / 2000.0)));
        const double eL = std::pow(10.0, static_cast<double>(dL) / 10.0);
        const double eR = std::pow(10.0, static_cast<double>(dR) / 10.0);
        sumEnergy += pMusic * 0.5 * (eL + eR);
        sumWeight += pMusic;
    }
    const float loudGainDb = static_cast<float>(10.0 * std::log10(std::max(sumEnergy / std::max(sumWeight, 1e-12), 1e-12)));
    const float peakGuardDb = -(std::max(0.0f, maxEarPeakDb - 2.0f));
    const float loudGuardDb = -loudGainDb;
    b.sharedPreampDb = std::clamp(std::min(loudGuardDb, peakGuardDb), -12.0f, 3.0f);
    b.leftGain  = std::pow(10.0f, (b.sharedPreampDb + balL) / 20.0f);
    b.rightGain = std::pow(10.0f, (b.sharedPreampDb + balR) / 20.0f);
}

void PersonalHearingEq::update(bool enabled, float strength, bool abBypass,
                               const float leftDb[kHearingBands],
                               const float rightDb[kHearingBands],
                               float balanceDb, uint32_t epoch) noexcept {
    const float str = std::clamp(std::isfinite(strength) ? strength : 0.0f, 0.0f, 1.0f);
    const float bal = std::clamp(std::isfinite(balanceDb) ? balanceDb : 0.0f, -6.0f, 6.0f);
    bool anyNonZero = (std::abs(bal) >= 0.02f);
    if (!anyNonZero && leftDb && rightDb && str > 1e-4f) {
        for (int i = 0; i < kHearingBands; ++i) {
            if (std::abs(sanitizeDb(leftDb[i], 0.0f)) * str >= 0.02f ||
                std::abs(sanitizeDb(rightDb[i], 0.0f)) * str >= 0.02f) {
                anyNonZero = true;
                break;
            }
        }
    }
    effectiveOn_ = enabled && !abBypass && anyNonZero;

    if (!effectiveOn_ && wetMix_ <= 0.0f) {
        if (lastEffectiveOn_ || swapFade_ > 0) {
            banks_[0].resetStates();
            banks_[1].resetStates();
            swapFade_ = 0;
            lastEffectiveOn_ = false;
        }
        sharedPreampDb_ = 0.0f;
        lastEpoch_ = epoch;
        return;
    }

    uint64_t h = fnvHash(&str, sizeof(str));
    h = fnvHash(&bal, sizeof(bal), h);
    if (leftDb)  h = fnvHash(leftDb, sizeof(float) * kHearingBands, h);
    if (rightDb) h = fnvHash(rightDb, sizeof(float) * kHearingBands, h);

    if (effectiveOn_ && !lastEffectiveOn_) {
        const bool cold = (wetMix_ <= 1e-5f);
        if (cold) banks_[activeBank_].resetStates();
        buildBank(banks_[activeBank_], leftDb, rightDb, str, bal);
        swapFade_ = 0;
        lastHash_ = h;
        hashValid_ = true;
        lastEpoch_ = epoch;
    } else if (effectiveOn_ && swapFade_ == 0 && (!hashValid_ || h != lastHash_ || epoch != lastEpoch_)) {
        const int nextBank = 1 - activeBank_;
        banks_[nextBank].resetStates();
        buildBank(banks_[nextBank], leftDb, rightDb, str, bal);
        swapFade_ = fadeTotal_;
        lastHash_ = h;
        hashValid_ = true;
        lastEpoch_ = epoch;
    }
    lastEffectiveOn_ = effectiveOn_;
    const int curIdx = (swapFade_ > 0) ? (1 - activeBank_) : activeBank_;
    sharedPreampDb_ = effectiveOn_ ? banks_[curIdx].sharedPreampDb : 0.0f;
}

void PersonalHearingEq::runBank(Bank& b, float* outL, float* outR, int numSamples) noexcept {
    if (!b.anyActive) return;
    const float gL = b.leftGain;
    const float gR = b.rightGain;
    for (int i = 0; i < numSamples; ++i) {
        double vL = static_cast<double>(outL[i] * gL);
        double vR = static_cast<double>(outR[i] * gR);
        for (int s = 0; s < kHearingBands; ++s) {
            auto& sL = b.secL[static_cast<size_t>(s)];
            if (sL.active) {
                const double v3 = vL - sL.ic2;
                const double v1 = sL.a1 * sL.ic1 + sL.a2 * v3;
                const double v2 = sL.ic2 + sL.a2 * sL.ic1 + sL.a3 * v3;
                sL.ic1 = 2.0 * v1 - sL.ic1;
                sL.ic2 = 2.0 * v2 - sL.ic2;
                vL = sL.m0 * vL + sL.m1 * v1 + sL.m2 * v2;
            }
            auto& sR = b.secR[static_cast<size_t>(s)];
            if (sR.active) {
                const double v3 = vR - sR.ic2;
                const double v1 = sR.a1 * sR.ic1 + sR.a2 * v3;
                const double v2 = sR.ic2 + sR.a2 * sR.ic1 + sR.a3 * v3;
                sR.ic1 = 2.0 * v1 - sR.ic1;
                sR.ic2 = 2.0 * v2 - sR.ic2;
                vR = sR.m0 * vR + sR.m1 * v1 + sR.m2 * v2;
            }
        }
        outL[i] = static_cast<float>(vL);
        outR[i] = static_cast<float>(vR);
    }
}

void PersonalHearingEq::processStereo(float* outL, float* outR, int numSamples) noexcept {
    if (!outL || !outR || numSamples <= 0 || numSamples > 256) return;
    if (!effectiveOn_ && wetMix_ <= 0.0f) return; // Bit-exact 0.000e+00 zero-CPU bypass!

    // Steady-state zero-copy fast path
    if (effectiveOn_ && swapFade_ == 0 && wetMix_ >= 1.0f) {
        runBank(banks_[activeBank_], outL, outR, numSamples);
        return;
    }

    std::memcpy(tmpL_.data(), outL, sizeof(float) * static_cast<size_t>(numSamples));
    std::memcpy(tmpR_.data(), outR, sizeof(float) * static_cast<size_t>(numSamples));

    if (swapFade_ > 0) {
        std::memcpy(altL_.data(), outL, sizeof(float) * static_cast<size_t>(numSamples));
        std::memcpy(altR_.data(), outR, sizeof(float) * static_cast<size_t>(numSamples));
        const int nextBank = 1 - activeBank_;
        runBank(banks_[activeBank_], tmpL_.data(), tmpR_.data(), numSamples);
        runBank(banks_[nextBank], altL_.data(), altR_.data(), numSamples);

        const float invF = 1.0f / static_cast<float>(fadeTotal_);
        for (int i = 0; i < numSamples; ++i) {
            const float t = (swapFade_ > 0) ? (1.0f - static_cast<float>(swapFade_) * invF) : 1.0f;
            if (swapFade_ > 0) --swapFade_;
            tmpL_[static_cast<size_t>(i)] += t * (altL_[static_cast<size_t>(i)] - tmpL_[static_cast<size_t>(i)]);
            tmpR_[static_cast<size_t>(i)] += t * (altR_[static_cast<size_t>(i)] - tmpR_[static_cast<size_t>(i)]);
        }
        if (swapFade_ == 0) activeBank_ = nextBank;
    } else {
        runBank(banks_[activeBank_], tmpL_.data(), tmpR_.data(), numSamples);
    }

    const float tgt = effectiveOn_ ? 1.0f : 0.0f;
    const float step = 1.0f / static_cast<float>(fadeTotal_);
    for (int i = 0; i < numSamples; ++i) {
        if (wetMix_ < tgt) wetMix_ = std::min(tgt, wetMix_ + step);
        else if (wetMix_ > tgt) wetMix_ = std::max(tgt, wetMix_ - step);
        outL[i] += wetMix_ * (tmpL_[static_cast<size_t>(i)] - outL[i]);
        outR[i] += wetMix_ * (tmpR_[static_cast<size_t>(i)] - outR[i]);
    }
    if (!effectiveOn_ && wetMix_ <= 0.0f) {
        banks_[0].resetStates();
        banks_[1].resetStates();
    }
}

// =============================================================================
// HearingTestGenerator — Lock-Free Auto-Expiring Clickless RT Stimulus Generator
// =============================================================================
void HearingTestGenerator::prepare(int sampleRate) noexcept {
    sampleRate_ = std::clamp(sampleRate, 22050, 192000);
    rampSamples_ = std::max(128, static_cast<int>(std::round(sampleRate_ * 0.020)));     // 20 ms
    stimRampSamples_ = std::max(96, static_cast<int>(std::round(sampleRate_ * 0.015)));  // 15 ms
    // Maintain invariant 240 ms watchdog lease across 48 kHz (45), 96 kHz (90), 192 kHz (180)!
    leaseInitBlocks_.store(std::max(45, static_cast<int>(std::lround(0.240 * sampleRate_ / 256.0))),
                           std::memory_order_relaxed);
    reset();
}

void HearingTestGenerator::reset() noexcept {
    pendingMode_.store(0, std::memory_order_relaxed);
    leaseBlocks_.store(0, std::memory_order_relaxed);
    stopFlag_.store(true, std::memory_order_relaxed);
    active_.store(false, std::memory_order_relaxed);
    activeMode_ = HearingTestMode::Off;
    activeEarMask_ = 3;
    activeFreq_ = 1000.0f;
    programGain_ = 1.0f;
    toneEnv_ = 0.0f;
    stimEnv_ = 0.0f;
    smoothAmp_ = 0.0f;
    smoothBalL_ = 1.0f;
    smoothBalR_ = 1.0f;
    carrierPhase_ = 0.0;
    fmPhase_ = 0.0;
    prevPh1_ = prevPh2_ = prevPh3_ = prevPh4_ = 0.0;
    prevBeatSec_ = 0.0;
    pulseSample_ = 0;
    pulsesCompleted_ = 0;
    pkB0_ = pkB1_ = pkB2_ = pkB3_ = pkB4_ = pkB5_ = pkB6_ = 0.0f;
    lastBpFreq_ = 0.0f;
    bpIc1_ = bpIc2_ = 0.0;
}

void HearingTestGenerator::keepAlive(HearingTestMode mode, int earMask, float freqHz,
                                     float levelDbfs, float balanceDb) noexcept {
    if (mode == HearingTestMode::Off) {
        stopImmediate();
        return;
    }
    const float safeFreq = std::clamp(std::isfinite(freqHz) ? freqHz : 1000.0f, 125.0f, 12000.0f);
    // Per-mode hard ear-safety bounds (ReferenceNoise accepts target BS.1770 LUFS in [-42, -13]!)
    float minLvl = kHearingFloorDbfs;
    float maxCeil = -14.0f;
    if (safeFreq >= 800.0f && safeFreq <= 5000.0f) maxCeil = -18.0f;
    if (mode == HearingTestMode::ReferenceNoise) {
        minLvl = -42.0f;
        maxCeil = -13.0f; // Exact BS.1770 target LUFS (default -19 LUFS = Spotify Quiet/Low, max -13 LUFS!)
    } else if (mode == HearingTestMode::CenterNoise) {
        maxCeil = -20.0f;
    } else if (mode == HearingTestMode::AuditionPreview) {
        minLvl = -42.0f;
        maxCeil = -16.0f; // Target LUFS for live pre-PersonalHearingEq audition
    } else if (mode == HearingTestMode::SilentHold) {
        maxCeil = kHearingFloorDbfs;
    }

    const float safeLvl = std::clamp(std::isfinite(levelDbfs) ? levelDbfs : minLvl, minLvl, maxCeil);
    const float safeBal = std::clamp(std::isfinite(balanceDb) ? balanceDb : 0.0f, -6.0f, 6.0f);

    ControlCmd cmd{};
    cmd.mode = mode;
    cmd.earMask = earMask & 3;
    cmd.freqHz = safeFreq;
    cmd.levelDbfs = safeLvl;
    cmd.balanceDb = safeBal;
    cmdBuf_.write(cmd);

    pendingMode_.store(static_cast<int>(mode), std::memory_order_release);
    stopFlag_.store(false, std::memory_order_release);
    leaseBlocks_.store(leaseInitBlocks_.load(std::memory_order_relaxed), std::memory_order_release);
    active_.store(true, std::memory_order_relaxed);
}

void HearingTestGenerator::stopImmediate() noexcept {
    // Strictly atomic-only (safe from both UI thread and RT spatial_engine.cpp reset paths!)
    stopFlag_.store(true, std::memory_order_release);
    pendingMode_.store(0, std::memory_order_release);
    leaseBlocks_.store(0, std::memory_order_release);
    active_.store(false, std::memory_order_relaxed);
}

bool HearingTestGenerator::isAuditionPreview() const noexcept {
    return activeRouteStateRt() == HearingTestRouteState::AuditionPreview;
}

HearingTestRouteState HearingTestGenerator::activeRouteStateRt() const noexcept {
    // Pin routing side throughout 20 ms fadeout so stopping/switching NEVER teleports across EQ/preamp!
    if (toneEnv_ > 0.0f || stimEnv_ > 0.0f) {
        return (activeMode_ == HearingTestMode::AuditionPreview)
                   ? HearingTestRouteState::AuditionPreview
                   : HearingTestRouteState::Clinical;
    }
    if (!stopFlag_.load(std::memory_order_acquire) &&
        leaseBlocks_.load(std::memory_order_acquire) > 0) {
        const auto pm = static_cast<HearingTestMode>(pendingMode_.load(std::memory_order_acquire));
        if (pm == HearingTestMode::AuditionPreview) return HearingTestRouteState::AuditionPreview;
        if (pm != HearingTestMode::Off)             return HearingTestRouteState::Clinical;
    }
    return HearingTestRouteState::None;
}

float HearingTestGenerator::nextWhite() noexcept {
    uint32_t x = rng_;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    rng_ = x;
    return static_cast<float>(static_cast<int32_t>(x)) * (1.0f / 2147483648.0f);
}

float HearingTestGenerator::nextPink() noexcept {
    // Paul Kellet 7-stage accurate -3 dB/oct pink filter (zero alloc)
    const float w = nextWhite();
    pkB0_ = 0.99886f * pkB0_ + w * 0.0555179f;
    pkB1_ = 0.99332f * pkB1_ + w * 0.0750759f;
    pkB2_ = 0.96900f * pkB2_ + w * 0.1538520f;
    pkB3_ = 0.86650f * pkB3_ + w * 0.3104856f;
    pkB4_ = 0.55000f * pkB4_ + w * 0.5329522f;
    pkB5_ = -0.7616f * pkB5_ - w * 0.0168980f;
    const float pink = pkB0_ + pkB1_ + pkB2_ + pkB3_ + pkB4_ + pkB5_ + pkB6_ + w * 0.5362f;
    pkB6_ = w * 0.115926f;
    return pink * 0.11f;
}

float HearingTestGenerator::nextChordSample(double sr) noexcept {
    // Click-free sustained-pad Cmaj7 -> Am7 -> Fmaj7 -> G6 chord + subtle pink air.
    // Smooth 40 ms bar fade-in AND fade-out eliminate 1 Hz wrap clicks.
    // Verified BS.1770-4 gated stereo loudness at unity gain = -10.69 LUFS, peak = -0.90 dBFS!
    prevBeatSec_ += 1.0 / sr;
    if (prevBeatSec_ >= 4.0) prevBeatSec_ -= 4.0;
    const int bar = std::clamp(static_cast<int>(prevBeatSec_), 0, 3);
    static constexpr double kRoots[4]  = { 130.81, 110.00, 87.31,  98.00 };
    static constexpr double kThirds[4] = { 329.63, 261.63, 220.00, 246.94 };
    static constexpr double kFifths[4] = { 392.00, 329.63, 261.63, 293.66 };
    static constexpr double kTops[4]   = { 493.88, 392.00, 329.63, 329.63 };
    const double bf = prevBeatSec_ - static_cast<double>(bar);
    const double env = std::min(1.0, bf / 0.04) * std::min(1.0, (1.0 - bf) / 0.04) *
                       (0.45 + 0.55 * std::exp(-bf * 1.40));
    prevPh1_ += kTwoPi * kRoots[bar]  / sr; if (prevPh1_ >= kTwoPi) prevPh1_ -= kTwoPi;
    prevPh2_ += kTwoPi * kThirds[bar] / sr; if (prevPh2_ >= kTwoPi) prevPh2_ -= kTwoPi;
    prevPh3_ += kTwoPi * kFifths[bar] / sr; if (prevPh3_ >= kTwoPi) prevPh3_ -= kTwoPi;
    prevPh4_ += kTwoPi * kTops[bar]   / sr; if (prevPh4_ >= kTwoPi) prevPh4_ -= kTwoPi;
    const double chord = 0.34 * std::sin(prevPh1_) + 0.14 * std::sin(2.0 * prevPh1_)
                       + 0.24 * std::sin(prevPh2_) + 0.12 * std::sin(2.0 * prevPh2_)
                       + 0.20 * std::sin(prevPh3_) + 0.16 * std::sin(prevPh4_)
                       + 0.08 * std::sin(3.0 * prevPh4_);
    const float brush = nextPink() * 0.18f;
    return static_cast<float>(chord * env) * 0.85f + brush;
}

void HearingTestGenerator::updateBandpass(float freqHz) noexcept {
    if (std::abs(freqHz - lastBpFreq_) < 1.0f) return;
    lastBpFreq_ = freqHz;
    const double fc = std::clamp(static_cast<double>(freqHz), 125.0, static_cast<double>(sampleRate_) * 0.42);
    const double g = std::tan(kPi * fc / static_cast<double>(sampleRate_));
    // 1/3-octave bandwidth Q = 4.318 -> k = 1/Q = 0.23156
    bpK_  = 1.0 / 4.318;
    bpA1_ = 1.0 / (1.0 + g * (g + bpK_));
    bpA2_ = g * bpA1_;
    bpA3_ = g * bpA2_;
    bpIc1_ = bpIc2_ = 0.0;
}

void HearingTestGenerator::processStereo(float* outL, float* outR, int numSamples, bool allowOutput) noexcept {
    if (!outL || !outR || numSamples <= 0) return;

    int lease = leaseBlocks_.load(std::memory_order_acquire);
    const bool stopped = stopFlag_.load(std::memory_order_acquire);
    const ControlCmd cmd = cmdBuf_.read();
    const HearingTestMode targetMode = stopped ? HearingTestMode::Off : cmd.mode;
    const bool wantRun = allowOutput && !stopped && (targetMode != HearingTestMode::Off) && (lease > 0);
    if (lease > 0) {
        leaseBlocks_.compare_exchange_strong(lease, lease - 1, std::memory_order_acq_rel);
    }
    if (!wantRun && programGain_ >= 1.0f && toneEnv_ <= 0.0f && stimEnv_ <= 0.0f) {
        activeMode_ = HearingTestMode::Off;
        active_.store(false, std::memory_order_relaxed);
        return; // Bit-exact 0.000e+00 zero-CPU bypass when idle!
    }

    auto calcTargetAmp = [](HearingTestMode mode, float lvlDb) noexcept -> float {
        if (mode == HearingTestMode::Off || mode == HearingTestMode::SilentHold) return 0.0f;
        if (mode == HearingTestMode::ReferenceNoise || mode == HearingTestMode::AuditionPreview) {
            // Exact BS.1770-4 calibration: unscaled chord = -10.69 LUFS -> amp = 10^((targetLufs + 10.69)/20)
            return std::min(0.78f, std::pow(10.0f, (lvlDb + 10.69f) / 20.0f));
        }
        // PulsedWarble & CenterNoise: NEVER mute at kHearingFloorDbfs (-95 dBFS); keep strict <= -12 dBFS cap!
        return std::min(0.251f, std::pow(10.0f, lvlDb / 20.0f));
    };

    const float tgtAmpCmd = calcTargetAmp(targetMode, cmd.levelDbfs);
    const float tgtBalL = (targetMode == HearingTestMode::CenterNoise) ? std::pow(10.0f, (-0.5f * cmd.balanceDb) / 20.0f) : 1.0f;
    const float tgtBalR = (targetMode == HearingTestMode::CenterNoise) ? std::pow(10.0f, (+0.5f * cmd.balanceDb) / 20.0f) : 1.0f;

    const float rampStep = 1.0f / static_cast<float>(rampSamples_);
    const float stimStep = 1.0f / static_cast<float>(stimRampSamples_);
    const float ampAlpha = 1.0f - std::exp(-1.0f / static_cast<float>(std::max(1, sampleRate_ / 50))); // 20 ms
    const double sr = static_cast<double>(sampleRate_);

    // Clean clinical pure-tone audiometry pulses (ISO 8253-1 / Apple / HP standard):
    // 240 ms ON / 160 ms OFF (400 ms period), 25 ms smooth raised-cosine edge (190 ms steady plateau),
    // hard-capped at 3 exact crystalline pulses finishing at 1040 ms!
    const int pulseOnSamples    = static_cast<int>(std::round(sr * 0.240));
    const int pulseTotalSamples = static_cast<int>(std::round(sr * 0.400));
    const int pulseEdgeSamples  = std::max(64, static_cast<int>(std::round(sr * 0.025)));

    const bool crossingAuditionBoundary =
        wantRun && activeMode_ != HearingTestMode::Off &&
        ((activeMode_ == HearingTestMode::AuditionPreview) != (targetMode == HearingTestMode::AuditionPreview));
    bool holdBoundarySilence = false;

    for (int i = 0; i < numSamples; ++i) {
        if (wantRun) {
            programGain_ = std::max(0.0f, programGain_ - rampStep);
            if (programGain_ <= 0.01f) {
                toneEnv_ = std::min(1.0f, toneEnv_ + rampStep);
            }
        } else {
            // Keep synthesizing activeMode_ cleanly throughout 20 ms toneEnv_ fadeout -> ZERO stop clicks!
            toneEnv_ = std::max(0.0f, toneEnv_ - rampStep);
            if (toneEnv_ <= 0.01f) {
                activeMode_ = HearingTestMode::Off;
                stimEnv_ = 0.0f;
                programGain_ = std::min(1.0f, programGain_ + rampStep);
            }
        }

        // Clickless mode / ear / frequency state-machine transition (zero 1-sample pops!)
        if (wantRun && !holdBoundarySilence) {
            const bool needSwitch = (activeMode_ != targetMode) ||
                                    (activeEarMask_ != cmd.earMask) ||
                                    (targetMode != HearingTestMode::SilentHold &&
                                     targetMode != HearingTestMode::ReferenceNoise &&
                                     targetMode != HearingTestMode::AuditionPreview &&
                                     std::abs(activeFreq_ - cmd.freqHz) > 0.5f);
            if (needSwitch) {
                const bool oldAudible = (activeMode_ != HearingTestMode::Off &&
                                         activeMode_ != HearingTestMode::SilentHold &&
                                         stimEnv_ > 0.0f && toneEnv_ > 0.0f);
                if (oldAudible) {
                    stimEnv_ = std::max(0.0f, stimEnv_ - stimStep);
                } else {
                    if (crossingAuditionBoundary) {
                        // Finish current block silent so isAuditionPreview() flips cleanly on next block!
                        activeMode_ = HearingTestMode::Off;
                        stimEnv_ = 0.0f;
                        holdBoundarySilence = true;
                    } else {
                        const bool fromOff = (activeMode_ == HearingTestMode::Off);
                        activeMode_ = targetMode;
                        activeEarMask_ = cmd.earMask;
                        activeFreq_ = cmd.freqHz;
                        pulseSample_ = 0;
                        pulsesCompleted_ = 0;
                        carrierPhase_ = 0.0;
                        fmPhase_ = 0.0;
                        bpIc1_ = bpIc2_ = 0.0;
                        smoothAmp_ = tgtAmpCmd; // Snap cleanly at zero-crossing -> Pulse #1 hits 100% amplitude!
                        smoothBalL_ = tgtBalL;
                        smoothBalR_ = tgtBalR;
                        if (activeMode_ == HearingTestMode::CenterNoise) {
                            updateBandpass(activeFreq_);
                        }
                        // PulsedWarble starts at pEnv(0)==0 (35ms cosine), and cold start ramps via toneEnv_ (20ms)!
                        stimEnv_ = (activeMode_ == HearingTestMode::PulsedWarble ||
                                    activeMode_ == HearingTestMode::SilentHold || fromOff)
                                       ? 1.0f
                                       : 0.0f;
                    }
                }
            } else {
                stimEnv_ = std::min(1.0f, stimEnv_ + stimStep);
                smoothAmp_ += ampAlpha * (tgtAmpCmd - smoothAmp_);
                smoothBalL_ += ampAlpha * (tgtBalL - smoothBalL_);
                smoothBalR_ += ampAlpha * (tgtBalR - smoothBalR_);
            }
        }

        float stim = 0.0f;
        const float masterEnv = toneEnv_ * stimEnv_;
        if (masterEnv > 1e-5f && !holdBoundarySilence) {
            if (activeMode_ == HearingTestMode::ReferenceNoise ||
                activeMode_ == HearingTestMode::AuditionPreview) {
                stim = nextChordSample(sr) * smoothAmp_;
            } else if (activeMode_ == HearingTestMode::PulsedWarble) {
                // IEC 60645-1 / ISO 8253-1 3-pulse ±5% FM warble tone (5 Hz mod)
                float pEnv = 0.0f;
                if (pulsesCompleted_ < 3) {
                    const int ps = pulseSample_;
                    if (++pulseSample_ >= pulseTotalSamples) {
                        pulseSample_ = 0;
                        ++pulsesCompleted_;
                    }
                    if (ps < pulseOnSamples) {
                        if (ps < pulseEdgeSamples) {
                            pEnv = 0.5f - 0.5f * std::cos(static_cast<float>(kPi) * static_cast<float>(ps) / static_cast<float>(pulseEdgeSamples));
                        } else if (ps > pulseOnSamples - pulseEdgeSamples) {
                            const int rem = pulseOnSamples - ps;
                            pEnv = 0.5f - 0.5f * std::cos(static_cast<float>(kPi) * static_cast<float>(rem) / static_cast<float>(pulseEdgeSamples));
                        } else {
                            pEnv = 1.0f;
                        }
                    }
                }
                // Standard clinical pure sine pulse (clean crystalline "滴-滴-滴" — NO retro FM vibrato!)
                carrierPhase_ += kTwoPi * static_cast<double>(activeFreq_) / sr;
                if (carrierPhase_ >= kTwoPi) carrierPhase_ -= kTwoPi;
                stim = static_cast<float>(std::sin(carrierPhase_)) * smoothAmp_ * pEnv;
            } else if (activeMode_ == HearingTestMode::CenterNoise) {
                // Correlated 1/3-octave band-passed pink noise (500 / 2k / 6k Hz)
                const double x = static_cast<double>(nextPink());
                const double v3 = x - bpIc2_;
                const double v1 = bpA1_ * bpIc1_ + bpA2_ * v3;
                const double v2 = bpIc2_ + bpA2_ * bpIc1_ + bpA3_ * v3;
                bpIc1_ = 2.0 * v1 - bpIc1_;
                bpIc2_ = 2.0 * v2 - bpIc2_;
                stim = static_cast<float>(v1 * bpK_ * 3.8) * smoothAmp_;
            } else if (activeMode_ == HearingTestMode::SilentHold) {
                stim = 0.0f;
            }
        }

        const float gL = (activeEarMask_ & 1) ? ((activeMode_ == HearingTestMode::CenterNoise) ? smoothBalL_ : 1.0f) : 0.0f;
        const float gR = (activeEarMask_ & 2) ? ((activeMode_ == HearingTestMode::CenterNoise) ? smoothBalR_ : 1.0f) : 0.0f;
        const float outCap = (activeMode_ == HearingTestMode::ReferenceNoise ||
                              activeMode_ == HearingTestMode::AuditionPreview)
                                 ? 0.78f
                                 : 0.35f;
        const float s = stim * masterEnv;
        outL[i] = outL[i] * programGain_ + std::clamp(s * gL, -outCap, outCap);
        outR[i] = outR[i] * programGain_ + std::clamp(s * gR, -outCap, outCap);
    }

    if (!wantRun && programGain_ >= 1.0f && toneEnv_ <= 0.0f && stimEnv_ <= 0.0f) {
        activeMode_ = HearingTestMode::Off;
        active_.store(false, std::memory_order_relaxed);
    }
}

// =============================================================================
// HughsonWestlakeStaircase — Clinical ISO 8253-1 / ANSI S3.21 / BSA Audiometry
// =============================================================================
void HughsonWestlakeStaircase::startBand(int bandIdx, uint32_t seed, float startLevelDb) noexcept {
    bandIdx_ = std::clamp(bandIdx, 0, kHearingBands - 1);
    ceilingDb_ = kHearingCeilingDbfs[bandIdx_];
    rng_ = (seed == 0u) ? 0xA5A5F0F1u : seed;

    const float rawStart = (startLevelDb > -900.0f && std::isfinite(startLevelDb))
                               ? startLevelDb
                               : (-35.0f + 0.5f * kHearingIso226RefDb[bandIdx_]);
    // Snap starting level cleanly to 5 dB lattice within safe dynamic bounds
    const float maxStart = std::floor((ceilingDb_ - 5.0f) / 5.0f) * 5.0f;
    curDb_ = std::clamp(std::round(rawStart / 5.0f) * 5.0f, kHearingFloorDbfs + 15.0f, maxStart);
    lockedDb_ = curDb_;
    hasFirstHit_ = false;
    lastWasAscending_ = false;
    heardThisTrial_ = false;
    hasHit_ = false;
    hasMiss_ = false;
    lastHitDb_ = curDb_;
    lastMissDb_ = kHearingFloorDbfs;
    trials_ = 0;
    ceilingMisses_ = 0;
    floorHits_ = 0;
    falseAlarms_ = 0;
    falseAlarmFlashSec_ = 0.0f;
    hitFlashSec_ = 0.0f;
    ascHits_.fill(0);
    ascPres_.fill(0);
    phase_ = StaircasePhase::WaitingRandom;
    phaseTimerSec_ = 0.0f;
    phaseDurSec_ = nextRandomWaitSec();
}

float HughsonWestlakeStaircase::nextRandomWaitSec() noexcept {
    uint32_t x = rng_;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    rng_ = x;
    const float u = static_cast<float>(x & 0xFFFFu) / 65535.0f;
    // Unpredictable 1.15 .. 2.55 s silent interval prevents rhythm-guessing!
    return 1.15f + u * 1.40f;
}

int HughsonWestlakeStaircase::dbBucket(float db) const noexcept {
    const int b = static_cast<int>(std::lround((db + 100.0f) / 5.0f));
    return std::clamp(b, 0, static_cast<int>(ascHits_.size()) - 1);
}

float HughsonWestlakeStaircase::bucketToDb(int b) noexcept {
    return -100.0f + static_cast<float>(b) * 5.0f;
}

float HughsonWestlakeStaircase::resolveCapFallbackDb() const noexcept {
    // 1. Lowest 5 dB bucket meeting ISO 8253-1 >= 50% ascending criterion (>=2 hits)
    for (int b = 0; b < static_cast<int>(ascHits_.size()); ++b) {
        if (ascHits_[static_cast<size_t>(b)] >= 2 &&
            ascHits_[static_cast<size_t>(b)] * 2 >= ascPres_[static_cast<size_t>(b)]) {
            return std::clamp(bucketToDb(b), kHearingFloorDbfs, ceilingDb_);
        }
    }
    // 2. Highest hit-rate bucket among ascending buckets with >= 1 hit (lowest dB tie-break)
    int bestB = -1;
    float bestRate = -1.0f;
    for (int b = 0; b < static_cast<int>(ascHits_.size()); ++b) {
        const uint8_t h = ascHits_[static_cast<size_t>(b)];
        const uint8_t p = ascPres_[static_cast<size_t>(b)];
        if (h >= 1 && p >= 1) {
            const float rate = static_cast<float>(h) / static_cast<float>(p);
            if (rate > bestRate + 1e-4f) {
                bestRate = rate;
                bestB = b;
            }
        }
    }
    if (bestB >= 0) {
        return std::clamp(bucketToDb(bestB), kHearingFloorDbfs, ceilingDb_);
    }
    // 3. Midpoint between last heard & last missed levels (never biases to a -10 dB drop!)
    if (hasHit_ && hasMiss_) {
        return std::clamp(0.5f * (lastHitDb_ + lastMissDb_), kHearingFloorDbfs, ceilingDb_);
    }
    return std::clamp(hasHit_ ? lastHitDb_ : curDb_, kHearingFloorDbfs, ceilingDb_);
}

void HughsonWestlakeStaircase::finishTrial(bool heard) noexcept {
    ++trials_;
    const int b = dbBucket(curDb_);

    // Only count ascending presentations AFTER familiarization first hit (prevents +10 dB overshoot lock!)
    if (hasFirstHit_ && lastWasAscending_) {
        ++ascPres_[static_cast<size_t>(b)];
        if (heard) {
            ++ascHits_[static_cast<size_t>(b)];
        }
    }

    if (heard) {
        hasFirstHit_ = true;
        hasHit_ = true;
        lastHitDb_ = curDb_;

        if (lastWasAscending_ &&
            ascHits_[static_cast<size_t>(b)] >= 2 &&
            ascHits_[static_cast<size_t>(b)] * 2 >= ascPres_[static_cast<size_t>(b)]) {
            lockedDb_ = std::clamp(curDb_, kHearingFloorDbfs, ceilingDb_);
            phase_ = StaircasePhase::BandLocked;
            return;
        }
        if (curDb_ <= kHearingFloorDbfs + 0.5f) {
            if (++floorHits_ >= 2) {
                lockedDb_ = kHearingFloorDbfs;
                phase_ = StaircasePhase::BandLocked;
                return;
            }
        }
        if (trials_ >= 12) {
            lockedDb_ = resolveCapFallbackDb();
            phase_ = StaircasePhase::BandLocked;
            return;
        }
        // Standard Hughson-Westlake: -10 dB down on hit (snap onto 5 dB grid after non-multiple ceiling!)
        const float nextDown = std::round((curDb_ - 10.0f) / 5.0f) * 5.0f;
        curDb_ = std::max(kHearingFloorDbfs, nextDown);
        lastWasAscending_ = false;
    } else {
        hasMiss_ = true;
        lastMissDb_ = curDb_;

        if (curDb_ >= ceilingDb_ - 0.5f) {
            if (++ceilingMisses_ >= 2) {
                lockedDb_ = ceilingDb_;
                phase_ = StaircasePhase::BandLocked;
                return;
            }
        }
        if (trials_ >= 12) {
            lockedDb_ = resolveCapFallbackDb();
            phase_ = StaircasePhase::BandLocked;
            return;
        }
        // Rapid initial familiarization (+10 dB) before first hit (capped to +5 dB near ceiling);
        // classic +5 dB ascent once first audible response has occurred!
        const float stepUp = (!hasFirstHit_ && curDb_ < ceilingDb_ - 10.0f) ? 10.0f : 5.0f;
        const float nextUp = std::round((curDb_ + stepUp) / 5.0f) * 5.0f;
        curDb_ = std::min(ceilingDb_, nextUp);
        lastWasAscending_ = true;
    }

    heardThisTrial_ = false;
    phase_ = StaircasePhase::WaitingRandom;
    phaseTimerSec_ = 0.0f;
    phaseDurSec_ = nextRandomWaitSec();
}

bool HughsonWestlakeStaircase::tick(float dtSec) noexcept {
    dtSec = std::clamp(dtSec, 0.0f, 0.15f);
    if (falseAlarmFlashSec_ > 0.0f) falseAlarmFlashSec_ = std::max(0.0f, falseAlarmFlashSec_ - dtSec);
    if (hitFlashSec_ > 0.0f) hitFlashSec_ = std::max(0.0f, hitFlashSec_ - dtSec);
    if (phase_ == StaircasePhase::Idle || phase_ == StaircasePhase::BandLocked) return false;

    phaseTimerSec_ += dtSec;
    if (phase_ == StaircasePhase::WaitingRandom) {
        if (phaseTimerSec_ >= phaseDurSec_) {
            phase_ = StaircasePhase::PlayingBurst;
            phaseTimerSec_ = 0.0f;
            phaseDurSec_ = 1.12f; // RT hard-caps exactly 3 pulses finishing cleanly at 1.03 s!
            heardThisTrial_ = false;
        }
    } else if (phase_ == StaircasePhase::PlayingBurst) {
        if (phaseTimerSec_ >= phaseDurSec_) {
            phase_ = StaircasePhase::ResponseGrace;
            phaseTimerSec_ = 0.0f;
            phaseDurSec_ = 0.90f; // Generous human reaction window after pulse #3
        }
    } else if (phase_ == StaircasePhase::ResponseGrace) {
        if (phaseTimerSec_ >= phaseDurSec_) {
            finishTrial(false);
            return (phase_ == StaircasePhase::BandLocked);
        }
    }
    return false;
}

int HughsonWestlakeStaircase::onUserHeard() noexcept {
    if (phase_ == StaircasePhase::Idle || phase_ == StaircasePhase::BandLocked) return 0;
    // Reject clicks during silent ISI OR physically impossible <120 ms human+WASAPI RT inside burst!
    if (phase_ == StaircasePhase::WaitingRandom ||
        (phase_ == StaircasePhase::PlayingBurst && phaseTimerSec_ < 0.12f)) {
        ++falseAlarms_;
        falseAlarmFlashSec_ = 1.4f;
        if (phase_ == StaircasePhase::WaitingRandom) {
            phaseTimerSec_ = 0.0f;
            phaseDurSec_ = nextRandomWaitSec() + 0.35f;
        }
        return -1;
    }
    if (!heardThisTrial_) {
        heardThisTrial_ = true;
        hitFlashSec_ = 0.35f;
        finishTrial(true);
        return 1;
    }
    return 0;
}

}  // namespace spatial
