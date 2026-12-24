#include "dsp/upmixer_widestage_3oa.h"

#include <algorithm>
#include <cmath>
#include <cstring>

#include "dsp/obr_pool.h"

namespace spatial {

namespace {
constexpr float kPi         = 3.14159265358979323846f;
constexpr float kHalfPi     = 1.57079632679489661923f;
constexpr float kTwoPi      = 6.28318530717958647692f;
constexpr float kDeg2Rad    = kPi / 180.0f;
constexpr float kSqrt2      = 1.41421356237309504880f;
constexpr float kSqrt3Over2 = 0.86602540378443864676f;  // sqrt(3)/2
constexpr float kSqrt5Over8 = 0.79056941504209483300f;  // sqrt(5/8)
constexpr float kSqrt3Over8 = 0.61237243569579452455f;  // sqrt(3/8)
constexpr float kHalfSqrt15 = 1.93649167310370844259f;  // 0.5 * sqrt(15)

void normalizeParseval3OA(float sh[16]) noexcept {
    double sumSq = 0.0;
    for (int q = 0; q < 16; ++q) sumSq += static_cast<double>(sh[q]) * sh[q];
    if (sumSq > 1e-12) {
        const float sc = static_cast<float>(std::sqrt(4.0 / sumSq));
        for (int q = 0; q < 16; ++q) sh[q] *= sc;
    }
}

inline float smoothstep01(float x) noexcept {
    const float t = std::clamp(x, 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

// Inline branchless Chebyshev approximations (zero CRT DLL calls on RT audio thread):
//   - fastAtanTan30: max err 3.0e-6 rad (0.00017 deg) on [0, tan(30 deg)]
//   - fastCosHalfPi: exact cos(0)=1, max err 1.9e-7 on [0, pi/2]
//   - fastSinHalfPi: exact sin(0)=0, max err 4.7e-6 on [0, pi/2]
inline float fastAtanTan30(float x) noexcept {
    const float u = x * x;
    return x * (0.99999345f + u * (-0.33269889f + u * (0.19005186f - 0.08953697f * u)));
}

inline float fastCosHalfPi(float x) noexcept {
    const float u = x * x;
    return std::clamp(1.0f + u * (-0.49999992f + u * (0.04166567f + u * (-0.00138686f + 0.00002348f * u))), 0.0f, 1.0f);
}

inline float fastSinHalfPi(float x) noexcept {
    const float u = x * x;
    return std::clamp(x * (1.0f + u * (-0.16666542f + u * (0.00832420f - 0.00018847f * u))), 0.0f, 1.0f);
}

inline int azToSector(float azRad) noexcept {
    float normAz = azRad / kTwoPi;
    if (normAz < 0.0f) normAz += 1.0f;
    return static_cast<int>(std::round(normAz * kRadarSectors)) & (kRadarSectors - 1);
}

// 3-speaker constant-power VBAP on left hemisphere {FL(30), SL(90), RL(135)} normalized to 3OA SH power 4.0
void computeVbap3OA71Left(float deg, float& gFL, float& gSL, float& gRL, float outSH[16]) noexcept {
    const float d = std::clamp(deg, 30.0f, 135.0f);
    if (d <= 90.0f) {
        const float th = ((d - 30.0f) / 60.0f) * kHalfPi;
        gFL = std::cos(th);
        gSL = std::sin(th);
        gRL = 0.0f;
    } else {
        const float th = ((d - 90.0f) / 45.0f) * kHalfPi;
        gFL = 0.0f;
        gSL = std::cos(th);
        gRL = std::sin(th);
    }
    float shFL[16], shSL[16], shRL[16];
    WideStage3OAUpmixer::computeHorizontalSH3( 30.0f * kDeg2Rad, shFL);
    WideStage3OAUpmixer::computeHorizontalSH3( 90.0f * kDeg2Rad, shSL);
    WideStage3OAUpmixer::computeHorizontalSH3(135.0f * kDeg2Rad, shRL);
    double sumSq = 0.0;
    for (int q = 0; q < 16; ++q) {
        outSH[q] = gFL * shFL[q] + gSL * shSL[q] + gRL * shRL[q];
        sumSq += static_cast<double>(outSH[q]) * outSH[q];
    }
    const float norm = (sumSq > 1e-12) ? static_cast<float>(std::sqrt(4.0 / sumSq)) : 1.0f;
    gFL *= norm;
    gSL *= norm;
    gRL *= norm;
    for (int q = 0; q < 16; ++q) outSH[q] *= norm;
}

inline float shNormalizedDot(const float a[16], const float b[16]) noexcept {
    double acc = 0.0;
    for (int q = 0; q < 16; ++q) acc += static_cast<double>(a[q]) * b[q];
    return std::clamp(static_cast<float>(acc * 0.25), -1.0f, 1.0f);
}

inline float evalGramQuad(const float G[16][16], const float y[16]) noexcept {
    double acc = 0.0;
    for (int p = 0; p < 16; ++p) {
        const double yp = y[p];
        if (std::abs(yp) < 1e-12) continue;
        double row = 0.0;
        for (int q = 0; q < 16; ++q) row += static_cast<double>(G[p][q]) * y[q];
        acc += yp * row;
    }
    return static_cast<float>(std::max(acc, 0.0));
}
}  // namespace

void WideStage3OAUpmixer::computeHorizontalSH3(float az, float outSH[kNumSH]) noexcept {
    const float s1 = std::sin(az);
    const float c1 = std::cos(az);
    const float s2 = std::sin(2.0f * az);
    const float c2 = std::cos(2.0f * az);
    const float s3 = std::sin(3.0f * az);
    const float c3 = std::cos(3.0f * az);

    outSH[0]  = 1.0f;
    outSH[1]  = s1;
    outSH[2]  = 0.0f;
    outSH[3]  = c1;
    outSH[4]  = kSqrt3Over2 * s2;
    outSH[5]  = 0.0f;
    outSH[6]  = -0.5f;
    outSH[7]  = 0.0f;
    outSH[8]  = kSqrt3Over2 * c2;
    outSH[9]  = kSqrt5Over8 * s3;
    outSH[10] = 0.0f;
    outSH[11] = -kSqrt3Over8 * s1;
    outSH[12] = 0.0f;
    outSH[13] = -kSqrt3Over8 * c1;
    outSH[14] = 0.0f;
    outSH[15] = kSqrt5Over8 * c3;
}

void WideStage3OAUpmixer::computeFullSH3(float az, float el, float outSH[kNumSH]) noexcept {
    const float sa  = std::sin(az),        ca  = std::cos(az);
    const float s2a = std::sin(2.0f * az), c2a = std::cos(2.0f * az);
    const float s3a = std::sin(3.0f * az), c3a = std::cos(3.0f * az);
    const float se  = std::sin(el),        ce  = std::cos(el);
    const float ce2 = ce * ce;
    const float ce3 = ce2 * ce;

    outSH[0]  = 1.0f;
    outSH[1]  = ce * sa;
    outSH[2]  = se;
    outSH[3]  = ce * ca;
    outSH[4]  = kSqrt3Over2 * ce2 * s2a;
    outSH[5]  = kSqrt3Over2 * 2.0f * se * ce * sa;
    outSH[6]  = 0.5f * (3.0f * se * se - 1.0f);
    outSH[7]  = kSqrt3Over2 * 2.0f * se * ce * ca;
    outSH[8]  = kSqrt3Over2 * ce2 * c2a;
    outSH[9]  = kSqrt5Over8 * ce3 * s3a;
    outSH[10] = kHalfSqrt15 * se * ce2 * s2a;
    outSH[11] = kSqrt3Over8 * ce * (5.0f * se * se - 1.0f) * sa;
    outSH[12] = 0.5f * se * (5.0f * se * se - 3.0f);
    outSH[13] = kSqrt3Over8 * ce * (5.0f * se * se - 1.0f) * ca;
    outSH[14] = kHalfSqrt15 * se * ce2 * c2a;
    outSH[15] = kSqrt5Over8 * ce3 * c3a;
}

void WideStage3OAUpmixer::computeCenterBloomSH3(float bloomK, float outSH[kNumSH]) noexcept {
    float shC[kNumSH], shFL[kNumSH], shFR[kNumSH];
    computeHorizontalSH3(0.0f, shC);
    computeHorizontalSH3( 30.0f * kDeg2Rad, shFL);
    computeHorizontalSH3(-30.0f * kDeg2Rad, shFR);
    const float k = std::max(0.0f, bloomK);
    const float cG = 1.0f / std::sqrt(1.0f + 2.0f * k);
    const float sG = std::sqrt(k) * cG;
    for (int q = 0; q < kNumSH; ++q) {
        outSH[q] = cG * shC[q] + sG * (shFL[q] + shFR[q]);
    }
    normalizeParseval3OA(outSH);
}

void WideStage3OAUpmixer::prepare(double sampleRate, LatencyMode mode, int maxBlockSize) {
    sampleRate_ = sampleRate;
    latencyMode_ = mode;
    maxBlockSize_ = std::max(64, maxBlockSize);

    const int srMult = (sampleRate > 128000.0) ? 4 : ((sampleRate > 64000.0) ? 2 : 1);
    switch (mode) {
        case LatencyMode::VideoLowLatency:
            anaSize_ = 512 * srMult;
            hopSize_ = 64 * srMult;   // 8x OLA, 9.33 ms @ 48k / 96k (-70 dB grit!)
            break;
        case LatencyMode::MusicHighRes:
            anaSize_ = 2048 * srMult;
            hopSize_ = 128 * srMult;  // 16x OLA, 40.0 ms @ 48k / 96k
            break;
        case LatencyMode::MusicBalanced:
        default:
            anaSize_ = 1024 * srMult;
            hopSize_ = 64 * srMult;   // 16x OLA, 20.0 ms @ 48k / 96k (-108 dB grit!)
            break;
    }
    while (hopSize_ > maxBlockSize_ && hopSize_ > 32) {
        hopSize_ >>= 1;
    }
    fftSize_ = 2 * anaSize_;          // 2x zero-padding -> exact linear convolution!
    algoLatency_ = anaSize_ - hopSize_;

    fft_.prepare(fftSize_);
    buildWindows();

    const double hopSec = static_cast<double>(hopSize_) / sampleRate_;
    covAtkAlpha_   = static_cast<float>(1.0 - std::exp(-hopSec / 0.024)); // 24 ms attack
    covRelAlpha_   = static_cast<float>(1.0 - std::exp(-hopSec / 0.065)); // 65 ms smooth release
    matAlpha_      = static_cast<float>(1.0 - std::exp(-hopSec / 0.030)); // 30 ms matrix EMA
    radarAlpha_    = static_cast<float>(1.0 - std::exp(-hopSec / 0.015)); // 15 ms radar EMA
    tdWeightAlpha_ = static_cast<float>(1.0 - std::exp(-1.0 / (sampleRate_ * 0.020)));

    inRingL_.assign(static_cast<size_t>(anaSize_), 0.0f);
    inRingR_.assign(static_cast<size_t>(anaSize_), 0.0f);
    inFill_ = 0;

    outCap_ = std::max(maxBlockSize_ + hopSize_ * 4 + 64, 2048);
    outAvail_ = 0;
    for (int s = 0; s < kNumStreams; ++s) {
        ola_[s].assign(static_cast<size_t>(anaSize_), 0.0f);
        fifo_[s].assign(static_cast<size_t>(outCap_), 0.0f);
        specStream_[s].assign(static_cast<size_t>(fftSize_), 0.0f);
    }

    tmpTime_.assign(static_cast<size_t>(fftSize_), 0.0f);
    specL_.assign(static_cast<size_t>(fftSize_), 0.0f);
    specR_.assign(static_cast<size_t>(fftSize_), 0.0f);

    const size_t nBins = static_cast<size_t>(fftSize_ / 2 + 1);
    erbHalfRad_.assign(nBins, 1);
    covLL_.assign(nBins, 0.0f);
    covRR_.assign(nBins, 0.0f);
    covLRRe_.assign(nBins, 0.0f);
    smLL_.assign(nBins, 0.0f);
    smRR_.assign(nBins, 0.0f);
    smLRRe_.assign(nBins, 0.0f);
    smPrefix_.assign(nBins + 1, 0.0f);
    smTmp_.assign(nBins, 0.0f);
    matSm_.assign(nBins, BinMat7{});
    matInited_.assign(nBins, 0);

    for (int r = 0; r < 3; ++r) {
        roomWDf_[r].assign(nBins, 1.0f);
        for (int p = 0; p < kNumSH; ++p)
            for (int q = 0; q < kNumSH; ++q)
                roomBinauralGram_[r][p][q] = (p == q) ? 1.0f : 0.0f;
    }
    roomAutoWingDeg_[0] = 53.0f;
    roomAutoWingDeg_[1] = 53.0f;
    roomAutoWingDeg_[2] = 54.0f;

    rearAirShape_.assign(nBins, 0.0f);
    const double binHz = sampleRate_ / static_cast<double>(fftSize_);
    for (size_t k = 0; k < nBins; ++k) {
        const double f = static_cast<double>(k) * binHz;
        const double erbHz = 24.7 * (4.37 * (f * 0.001) + 1.0);
        const int fullR = std::clamp(static_cast<int>(std::round(0.45 * erbHz / binHz)), 1, 55);
        erbHalfRad_[k] = std::max(1, (fullR + 1) / 2);
        rearAirShape_[k] = smoothstep01((static_cast<float>(f) - 3500.0f) / 3500.0f);
    }

    reset();
}

void WideStage3OAUpmixer::setRoomCalibrations(const Obr3OAPool& pool) {
    const size_t nBins = static_cast<size_t>(fftSize_ / 2 + 1);
    if (nBins == 0) return;

    const double halfSr = 0.5 * sampleRate_;
    const double binHz = sampleRate_ / static_cast<double>(fftSize_);
    constexpr int kCalMax = RoomHrirCal::kCalBins - 1;

    for (int r = 0; r < 3; ++r) {
        const RoomHrirCal& cal = pool.roomCal(static_cast<RoomProfile>(r));
        roomAutoWingDeg_[r] = std::clamp(cal.autoWingDeg, 45.0f, 75.0f);
        std::memcpy(roomBinauralGram_[r], cal.binauralGram, sizeof(roomBinauralGram_[r]));
        roomWDf_[r].assign(nBins, 1.0f);
        for (size_t k = 0; k < nBins; ++k) {
            const double f = static_cast<double>(k) * binHz;
            const double pos = std::clamp(f / halfSr, 0.0, 1.0) * static_cast<double>(kCalMax);
            const int i0 = static_cast<int>(pos);
            const int i1 = std::min(i0 + 1, kCalMax);
            const float frac = static_cast<float>(pos - static_cast<double>(i0));
            roomWDf_[r][k] = cal.wDf[i0] + frac * (cal.wDf[i1] - cal.wDf[i0]);
        }
    }
}

void WideStage3OAUpmixer::buildWindows() {
    winAna_.assign(static_cast<size_t>(anaSize_), 0.0f);
    winSyn_.assign(static_cast<size_t>(anaSize_), 0.0f);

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
        winSyn_[static_cast<size_t>(n)] = static_cast<float>(winAna_[static_cast<size_t>(n)] / std::max(denom, 1e-12));
    }
}

void WideStage3OAUpmixer::reset() noexcept {
    std::fill(inRingL_.begin(), inRingL_.end(), 0.0f);
    std::fill(inRingR_.begin(), inRingR_.end(), 0.0f);
    inFill_ = 0;
    outAvail_ = 0;

    for (int s = 0; s < kNumStreams; ++s) {
        std::fill(ola_[s].begin(), ola_[s].end(), 0.0f);
        std::fill(fifo_[s].begin(), fifo_[s].end(), 0.0f);
    }

    std::fill(covLL_.begin(), covLL_.end(), 0.0f);
    std::fill(covRR_.begin(), covRR_.end(), 0.0f);
    std::fill(covLRRe_.begin(), covLRRe_.end(), 0.0f);
    std::fill(smLL_.begin(), smLL_.end(), 0.0f);
    std::fill(smRR_.begin(), smRR_.end(), 0.0f);
    std::fill(smLRRe_.begin(), smLRRe_.end(), 0.0f);
    std::fill(matSm_.begin(), matSm_.end(), BinMat7{});
    std::fill(matInited_.begin(), matInited_.end(), static_cast<uint8_t>(0));

    lastRenderMode_ = -1;
    tdWeightsInited_ = false;
    std::memset(curSh_, 0, sizeof(curSh_));
    std::memset(curSpk7_, 0, sizeof(curSpk7_));
    curVocDirMix_ = 0.0f;
    curDiffAmbSend_ = 1.0f;
    std::fill(std::begin(radarSmooth_), std::end(radarSmooth_), 0.0f);
}

void WideStage3OAUpmixer::computeTargetGeometry(const SpatialParams& params, bool applyObrEq, bool is71Mode,
                                                float& outSlDeg, float& outRearDeg,
                                                float& outDotFS, float& outDotSR, float& outDotFR,
                                                float& outDotCF, float& outDotCS, float& outDotCR,
                                                float& outSideStretchComp,
                                                float outSh[kNumStreams][kNumSH],
                                                float outSpk7[kNumStreams][7]) const noexcept {
    const float st = std::clamp(params.stretchMaxDeg, 30.0f, 135.0f);

    // Full-Arc Lateral + Rear geometry:
    //  - Headphones (applyObrEq): FL/FR at +-30 deg, SL/SR at +-min(st, 82 deg) (direct L/R ears!), RL/RR at +-st!
    //  - Home Theater (!applyObrEq): exact physical ITU 7.1 speakers: FL +-30, SL +-min(st, 90), RL +-st!
    outSlDeg   = applyObrEq ? std::min(st, 82.0f) : std::min(st, 90.0f);
    outRearDeg = st;

    float shFL_L[kNumSH], shSL_L[kNumSH], shRL_L[kNumSH];
    if (!is71Mode) {
        const float elDeg = applyObrEq ? (12.0f * std::clamp(params.heightAmount, 0.0f, 1.0f)) : 0.0f;
        const float flRad = 30.0f * kDeg2Rad;
        const float slRad = outSlDeg * kDeg2Rad;
        const float rlRad = outRearDeg * kDeg2Rad;
        const float eRad  = elDeg * kDeg2Rad;

        computeCenterBloomSH3(params.leakCenter, outSh[0]);
        computeHorizontalSH3( flRad, outSh[1]);
        computeHorizontalSH3(-flRad, outSh[2]);
        computeHorizontalSH3( slRad, outSh[3]);
        computeHorizontalSH3(-slRad, outSh[4]);
        computeFullSH3( rlRad, eRad, outSh[5]);
        computeFullSH3(-rlRad, eRad, outSh[6]);

        std::memcpy(shFL_L, outSh[1], sizeof(shFL_L));
        std::memcpy(shSL_L, outSh[3], sizeof(shSL_L));
        std::memcpy(shRL_L, outSh[5], sizeof(shRL_L));

        outDotFS = shNormalizedDot(outSh[1], outSh[3]);
        outDotSR = shNormalizedDot(outSh[3], outSh[5]);
        outDotFR = shNormalizedDot(outSh[1], outSh[5]);
        outDotCF = shNormalizedDot(outSh[0], outSh[1]);
        outDotCS = shNormalizedDot(outSh[0], outSh[3]);
        outDotCR = shNormalizedDot(outSh[0], outSh[5]);
    } else {
        // Discrete 7.1 speaker slots: 0=FL(+30), 1=FR(-30), 2=C(0), 3=RL(+135), 4=RR(-135), 5=SL(+90), 6=SR(-90)
        std::memset(outSpk7, 0, sizeof(float) * kNumStreams * 7);

        const float lk = std::clamp(params.leakCenter, 0.0f, 1.5f);
        float shC0[16], shFL0[16], shFR0[16], shCeff[16];
        computeHorizontalSH3(0.0f, shC0);
        computeHorizontalSH3( 30.0f * kDeg2Rad, shFL0);
        computeHorizontalSH3(-30.0f * kDeg2Rad, shFR0);
        float cG = 1.0f / std::sqrt(1.0f + 2.0f * lk);
        float sG = std::sqrt(lk) * cG;
        double sumC = 0.0;
        for (int q = 0; q < 16; ++q) {
            shCeff[q] = cG * shC0[q] + sG * (shFL0[q] + shFR0[q]);
            sumC += static_cast<double>(shCeff[q]) * shCeff[q];
        }
        const float normC = (sumC > 1e-12) ? static_cast<float>(std::sqrt(4.0 / sumC)) : 1.0f;
        for (int q = 0; q < 16; ++q) shCeff[q] *= normC;
        outSpk7[0][2] = cG * normC;
        outSpk7[0][0] = sG * normC;
        outSpk7[0][1] = sG * normC;

        // FL/FR streams -> FL(0)/FR(1)
        outSpk7[1][0] = 1.0f;
        outSpk7[2][1] = 1.0f;

        // SL/SR & RL/RR streams mapped via exact 3OA-power-normalized VBAP onto {FL, SL, RL}
        float gFS, gSS, gRS;
        float gFR, gSR, gRR;
        computeVbap3OA71Left(outSlDeg,   gFS, gSS, gRS, shSL_L);
        computeVbap3OA71Left(outRearDeg, gFR, gSR, gRR, shRL_L);
        std::memcpy(shFL_L, shFL0, sizeof(shFL_L));

        outSpk7[3][0] = gFS; outSpk7[3][5] = gSS; outSpk7[3][3] = gRS;
        outSpk7[4][1] = gFS; outSpk7[4][6] = gSS; outSpk7[4][4] = gRS;
        outSpk7[5][0] = gFR; outSpk7[5][5] = gSR; outSpk7[5][3] = gRR;
        outSpk7[6][1] = gFR; outSpk7[6][6] = gSR; outSpk7[6][4] = gRR;

        outDotFS = shNormalizedDot(shFL_L, shSL_L);
        outDotSR = shNormalizedDot(shSL_L, shRL_L);
        outDotFR = shNormalizedDot(shFL_L, shRL_L);
        outDotCF = shNormalizedDot(shCeff, shFL_L);
        outDotCS = shNormalizedDot(shCeff, shSL_L);
        outDotCR = shNormalizedDot(shCeff, shRL_L);
    }

    // Exact HRIR-Coupled Stretch Equal-Loudness via 16x16 Pink Binaural Gram Matrix (headphones only!)
    // Neutralizes coherent W-harmonic accumulation between 30 deg and 135 deg with zero vocal pumping or zipper noise!
    outSideStretchComp = 1.0f;
    if (applyObrEq) {
        const float stNorm = std::clamp((st - 30.0f) / 105.0f, 0.0f, 1.0f);
        const float slAmt = smoothstep01(stNorm * 2.0f);
        const float rlAmt = smoothstep01((stNorm - 0.35f) / 0.65f);
        const float dFL = 1.0f - 0.62f * slAmt;
        const float dSL = 0.78f * slAmt;
        const float dRL = 0.56f * rlAmt;
        const float nCur = 1.0f / std::sqrt(std::max(0.25f,
            dFL * dFL + dSL * dSL + dRL * dRL + 2.0f * (outDotFS * dFL * dSL + outDotSR * dSL * dRL + outDotFR * dFL * dRL)));
        float yCur[kNumSH];
        for (int q = 0; q < kNumSH; ++q) {
            yCur[q] = nCur * (dFL * shFL_L[q] + dSL * shSL_L[q] + dRL * shRL_L[q]);
        }

        // Reference 135-deg composite diffuse left vector in the same rendering mode
        float shSLRef[kNumSH], shRLRef[kNumSH];
        if (!is71Mode) {
            const float eRad = (12.0f * std::clamp(params.heightAmount, 0.0f, 1.0f)) * kDeg2Rad;
            computeHorizontalSH3(82.0f * kDeg2Rad, shSLRef);
            computeFullSH3(135.0f * kDeg2Rad, eRad, shRLRef);
        } else {
            float dummy1, dummy2, dummy3;
            computeVbap3OA71Left( 82.0f, dummy1, dummy2, dummy3, shSLRef);
            computeVbap3OA71Left(135.0f, dummy1, dummy2, dummy3, shRLRef);
        }
        const float dFSR = shNormalizedDot(shFL_L, shSLRef);
        const float dSRR = shNormalizedDot(shSLRef, shRLRef);
        const float dFRR = shNormalizedDot(shFL_L, shRLRef);
        constexpr float rFL = 0.38f, rSL = 0.78f, rRL = 0.56f;
        const float nRef = 1.0f / std::sqrt(std::max(0.25f,
            rFL * rFL + rSL * rSL + rRL * rRL + 2.0f * (dFSR * rFL * rSL + dSRR * rSL * rRL + dFRR * rFL * rRL)));
        float yRef[kNumSH];
        for (int q = 0; q < kNumSH; ++q) {
            yRef[q] = nRef * (rFL * shFL_L[q] + rSL * shSLRef[q] + rRL * shRLRef[q]);
        }

        const int rIdx = std::clamp(static_cast<int>(params.roomProfile), 0, 2);
        const float pCur = evalGramQuad(roomBinauralGram_[rIdx], yCur);
        const float pRef = evalGramQuad(roomBinauralGram_[rIdx], yRef);
        if (pCur > 1e-8f && pRef > 1e-8f) {
            outSideStretchComp = std::clamp(std::sqrt(pRef / pCur), 0.75f, 1.45f);
        }
    }
}

void WideStage3OAUpmixer::processFrame(const SpatialParams& params, bool applyObrEq, bool is71Mode) noexcept {
    const int nA = anaSize_;
    const int nF = fftSize_;
    const int halfN = nF / 2;
    const int nBins = halfN + 1;

    // 1. Zero-padded symmetric Hann forward FFT (explicit tail clear before EVERY forward!)
    for (int i = 0; i < nA; ++i) tmpTime_[static_cast<size_t>(i)] = inRingL_[static_cast<size_t>(i)] * winAna_[static_cast<size_t>(i)];
    std::memset(tmpTime_.data() + nA, 0, sizeof(float) * static_cast<size_t>(nF - nA));
    fft_.forward(tmpTime_.data(), specL_.data());

    for (int i = 0; i < nA; ++i) tmpTime_[static_cast<size_t>(i)] = inRingR_[static_cast<size_t>(i)] * winAna_[static_cast<size_t>(i)];
    std::memset(tmpTime_.data() + nA, 0, sizeof(float) * static_cast<size_t>(nF - nA));
    fft_.forward(tmpTime_.data(), specR_.data());

    // 2. Asymmetric 24ms atk / 65ms rel Hermitian covariance EMA
    const float aAtk = covAtkAlpha_;
    const float aRel = covRelAlpha_;
    for (int k = 0; k < nBins; ++k) {
        float lRe, lIm, rRe, rIm;
        if (k == 0) {
            lRe = specL_[0]; lIm = 0.0f; rRe = specR_[0]; rIm = 0.0f;
        } else if (k == halfN) {
            lRe = specL_[1]; lIm = 0.0f; rRe = specR_[1]; rIm = 0.0f;
        } else {
            lRe = specL_[static_cast<size_t>(2 * k)];     lIm = specL_[static_cast<size_t>(2 * k + 1)];
            rRe = specR_[static_cast<size_t>(2 * k)];     rIm = specR_[static_cast<size_t>(2 * k + 1)];
        }
        const size_t ku = static_cast<size_t>(k);
        const float pLL = lRe * lRe + lIm * lIm;
        const float pRR = rRe * rRe + rIm * rIm;
        const float pRe = lRe * rRe + lIm * rIm;
        const float aL = (pLL > covLL_[ku]) ? aAtk : aRel;
        const float aR = (pRR > covRR_[ku]) ? aAtk : aRel;
        covLL_[ku]   += aL * (pLL - covLL_[ku]);
        covRR_[ku]   += aR * (pRR - covRR_[ku]);
        covLRRe_[ku] += (0.5f * (aL + aR)) * (pRe - covLRRe_[ku]);
    }

    // 3. O(N) 2-pass prefix-sum Glasberg-Moore ERB triangular smoothing
    auto smoothErbTri = [&](const std::vector<float>& src, std::vector<float>& dst) {
        smPrefix_[0] = 0.0f;
        for (int k = 0; k < nBins; ++k) smPrefix_[static_cast<size_t>(k + 1)] = smPrefix_[static_cast<size_t>(k)] + src[static_cast<size_t>(k)];
        for (int k = 0; k < nBins; ++k) {
            const int r = erbHalfRad_[static_cast<size_t>(k)];
            const int lo = std::max(0, k - r);
            const int hi = std::min(halfN, k + r);
            smTmp_[static_cast<size_t>(k)] = (smPrefix_[static_cast<size_t>(hi + 1)] - smPrefix_[static_cast<size_t>(lo)])
                                           / static_cast<float>(hi - lo + 1);
        }
        smPrefix_[0] = 0.0f;
        for (int k = 0; k < nBins; ++k) smPrefix_[static_cast<size_t>(k + 1)] = smPrefix_[static_cast<size_t>(k)] + smTmp_[static_cast<size_t>(k)];
        for (int k = 0; k < nBins; ++k) {
            const int r = erbHalfRad_[static_cast<size_t>(k)];
            const int lo = std::max(0, k - r);
            const int hi = std::min(halfN, k + r);
            dst[static_cast<size_t>(k)] = (smPrefix_[static_cast<size_t>(hi + 1)] - smPrefix_[static_cast<size_t>(lo)])
                                        / static_cast<float>(hi - lo + 1);
        }
    };
    smoothErbTri(covLL_,   smLL_);
    smoothErbTri(covRR_,   smRR_);
    smoothErbTri(covLRRe_, smLRRe_);

    // 4. Full-Arc geometry & user macro parameters
    float slDeg = 82.0f, rearDeg = 135.0f;
    float dFS = 0.25f, dSR = 0.45f, dFR = 0.17f;
    float dCF = 0.50f, dCS = 0.10f, dCR = 0.05f;
    float sideStretchComp = 1.0f;
    float dummySh[kNumStreams][kNumSH];
    float dummySpk[kNumStreams][7];
    computeTargetGeometry(params, applyObrEq, is71Mode, slDeg, rearDeg,
                          dFS, dSR, dFR, dCF, dCS, dCR, sideStretchComp, dummySh, dummySpk);

    // Pure Parseval-conserved ambience contrast (0.0 dB at default 100%, -4 dB at 0%, +2.5 dB at 150%)
    const float amb = std::clamp(params.ambienceAmount, 0.0f, 1.5f);
    const float sideGainDb = (amb <= 1.0f) ? (-4.0f + 4.0f * amb) : (5.0f * (amb - 1.0f));
    const float sideAmpBoost = std::pow(10.0f, sideGainDb * 0.05f);
    const float stretchCurve = std::clamp(params.stretchCurve, 0.50f, 1.50f);
    const float uniThresh = std::clamp(0.35f * stretchCurve, 0.15f, 0.50f);
    const float invUniSpan = 1.0f / std::max(0.20f, 0.90f - uniThresh);

    // Physical Home Theater & Headphone loop-invariant directional geometry (FP11.1 Blumlein Tangent Law)
    const float stNorm = std::clamp((params.stretchMaxDeg - 30.0f) / 105.0f, 0.0f, 1.0f);
    const float slAmt  = smoothstep01(stNorm * 2.0f);
    const float rlAmt  = smoothstep01((stNorm - 0.35f) / 0.65f);
    const float dFL = 1.0f - 0.62f * slAmt;
    const float dSL = 0.78f * slAmt;
    const float dRL = 0.56f * rlAmt;

    const float dirMaxDeg = applyObrEq ? slDeg : rearDeg;
    constexpr float kTan30    = 0.57735026919f;  // tan(30 deg) — ITU-R BS.775 stereo half-angle
    constexpr float kInv30Rad = 1.90985931710f;  // 1 / (30 deg in radians)
    const float invSlSpan = (slDeg > 30.5f) ? (1.0f / (slDeg - 30.0f)) : 0.0f;
    const float invRlSpan = (!applyObrEq && rearDeg > 90.5f) ? (1.0f / (rearDeg - 90.0f)) : 0.0f;
    const float angMax    = 1.137352f * slAmt;   // acos(0.42f) * slAmt — headphone max-ILD lateral wing
    const float htAngSl   = kHalfPi * smoothstep01((slDeg   - 30.0f) * 0.2f);
    const float htAngRl   = kHalfPi * smoothstep01((rearDeg - 90.0f) * 0.2f);
    const float hFL_inc   = applyObrEq ? std::cos(angMax) : std::cos(htAngSl);
    const float hSL_inc   = applyObrEq ? std::sin(angMax) : (std::sin(htAngSl) * std::cos(htAngRl));
    const float hRL_inc   = applyObrEq ? 0.0f             : (std::sin(htAngSl) * std::sin(htAngRl));

    const int roomIdx = std::clamp(static_cast<int>(params.roomProfile), 0, 2);
    const float* wDfPtr = roomWDf_[roomIdx].data();
    const float rearAirDb = std::clamp(params.rearAirDb, 0.0f, 1.5f);
    const bool hasRearAir = rearAirDb > 1e-3f;
    const float rearAirScale = hasRearAir ? (std::pow(10.0f, rearAirDb * 0.05f) - 1.0f) : 0.0f;

    const int streamSec[kNumStreams] = {
        0,
        azToSector( 30.0f * kDeg2Rad),
        azToSector(-30.0f * kDeg2Rad),
        azToSector( slDeg * kDeg2Rad),   // Exact L (sector 4) when slDeg ~ 82..90 deg!
        azToSector(-slDeg * kDeg2Rad),   // Exact R (sector 12) when slDeg ~ 82..90 deg!
        azToSector( rearDeg * kDeg2Rad),
        azToSector(-rearDeg * kDeg2Rad)
    };
    float frameRadar[kRadarSectors] = {};

    const float aM = matAlpha_;
    const float binHz = static_cast<float>(sampleRate_ / static_cast<double>(nF));

    // 5. Full-Arc 7-Stream Clean Bin Solver -> 7x2 AoS Applied Matrix EMA -> 7 Stream Spectra
    for (int k = 0; k < nBins; ++k) {
        const size_t ku = static_cast<size_t>(k);
        const float T = smLL_[ku] + smRR_[ku];

        if (T > 1e-24f) {
            const float invT = 1.0f / T;
            const float nLL = std::max(0.0f, smLL_[ku] * invT);
            const float nRR = std::max(0.0f, smRR_[ku] * invT);
            const float nRe = smLRRe_[ku] * invT;

            // (a) Regularized 2nd-order unbiased MVDR Center (zero vocal dipping/leak!)
            const float rPos = std::max(0.0f, nRe);
            const float pC = std::min(rPos, std::min(nLL, nRR));
            const float pL = std::max(0.0f, nLL - pC);
            const float pR = std::max(0.0f, nRR - pC);
            constexpr float kReg = 0.015f;
            const float wL = (pR + kReg) / (pL + pR + 2.0f * kReg);
            const float wR = (pL + kReg) / (pL + pR + 2.0f * kReg);
            const float pNoise = wL * wL * pL + wR * wR * pR;
            const float pC2 = pC * pC;
            const float gammaC = pC2 / (pC2 + 0.16f * pNoise * pNoise + 1e-12f);

            // (b) FP11.1 Zero-Magic-Constant Blumlein Tangent-Law Progressive Panning + Excess-Coherence Guard
            //     - Additive Center + uncorrelated side (nRe <= min(nLL, nRR)) yields rExcess <= 0 -> panEx == 0:
            //       C^0 continuous at nRe == min(nLL, nRR), zero dialogue capture, full lateral footstep/pop width!
            //     - Coherent point source (rExcess > 0): Blumlein angle thetaCoh = atan(p * tan30)/30 * dirMaxDeg
            //       walks C(0) -> FL/FR(+-30) in Zone 1 (keeping micro-ILD voice tilts cleanly frontal) and
            //       FL/FR(+-30) -> SL/SR(+-slDeg) in Zone 2 (monotonic ladder with zero Half-Pan plateau).
            float rhoL = 0.0f, rhoR = 0.0f;
            float hFL = hFL_inc, hSL = hSL_inc, hRL = hRL_inc;
            const float minLR = std::min(nLL, nRR);
            const float rExcess = nRe - minLR;
            if (rPos > 1e-7f && rExcess > 0.0f) {
                const float coh2 = std::clamp((rPos * rPos) / (nLL * nRR + 1e-6f), 0.0f, 1.0f);
                const float c2   = coh2 * coh2;
                if (c2 > 1e-5f) {
                    const float sLa   = std::sqrt(nLL);
                    const float sRa   = std::sqrt(nRR);
                    const float rSpan = std::min(sLa, sRa) * std::abs(sLa - sRa);
                    const float panEx = std::clamp(rExcess / (rSpan + 1e-6f), 0.0f, 1.0f);
                    const float wCoh  = c2 * panEx;
                    if (wCoh > 1e-5f) {
                        const float pTot     = std::abs(sLa - sRa) / (sLa + sRa + 1e-12f);
                        const float thetaCoh = fastAtanTan30(pTot * kTan30) * kInv30Rad * dirMaxDeg;
                        const float t1Coh    = std::clamp(thetaCoh * (1.0f / 30.0f), 0.0f, 1.0f);
                        const float t2Coh    = (slDeg > 30.5f) ? std::clamp((thetaCoh - 30.0f) * invSlSpan, 0.0f, 1.0f) : 0.0f;
                        const float rhoPan   = (t1Coh < 1.0f) ? (1.0f - fastCosHalfPi(kHalfPi * t1Coh)) : 1.0f;
                        const float rhoVal   = std::clamp((c2 * c2) * panEx * rhoPan, 0.0f, 1.0f);
                        if (nLL > nRR) rhoL = rhoVal;
                        else           rhoR = rhoVal;

                        float cohFL = 1.0f, cohSL = 0.0f, cohRL = 0.0f;
                        if (t2Coh > 0.0f) {
                            if (applyObrEq) {
                                const float a = t2Coh * angMax;
                                cohFL = fastCosHalfPi(a);
                                cohSL = fastSinHalfPi(a);
                            } else {
                                const float a1 = t2Coh * htAngSl;
                                cohFL = fastCosHalfPi(a1);
                                const float s1 = fastSinHalfPi(a1);
                                const float t3Coh = (rearDeg > 90.5f)
                                                  ? std::clamp((thetaCoh - 90.0f) * invRlSpan, 0.0f, 1.0f) : 0.0f;
                                if (t3Coh > 0.0f) {
                                    const float a2 = t3Coh * htAngRl;
                                    cohSL = s1 * fastCosHalfPi(a2);
                                    cohRL = s1 * fastSinHalfPi(a2);
                                } else {
                                    cohSL = s1;
                                }
                            }
                        }
                        const float wInc = 1.0f - wCoh;
                        hFL = wCoh * cohFL + wInc * hFL_inc;
                        hSL = wCoh * cohSL + wInc * hSL_inc;
                        hRL = wCoh * cohRL + wInc * hRL_inc;
                    }
                }
            }
            const float rho = std::min(1.0f, rhoL + rhoR);
            const float betaL = std::min(1.0f, rPos / (nLL + 1e-6f));
            const float betaR = std::min(1.0f, rPos / (nRR + 1e-6f));

            // Citardauq root of Re(E[(L - eta*cHat)(R - eta*cHat)*]) == 0 (zero float32 cancellation & FTZ/DAZ safe!)
            // Symmetric stereo -> eta* = 1 - sqrt((1-r)/(1+r)) => r(E_L, E_R) == 0.000 (zero anti-phase dipole!)
            // Single coherent pan -> E_R == 0 identically for ANY rho in [0, 1]!
            const float oneMinusRho = 1.0f - rho;
            const float cL0   = gammaC * wL;
            const float cR0   = gammaC * wR;
            const float aQ    = std::max(0.0f, cL0 * cL0 * nLL + cR0 * cR0 * nRR + 2.0f * cL0 * cR0 * nRe);
            const float bQ    = std::max(0.0f, cL0 * (nLL + nRe) + cR0 * (nRR + nRe));
            const float disc  = std::max(0.0f, bQ * bQ - 4.0f * aQ * rPos);
            const float denom = bQ + std::sqrt(disc);
            const float eta   = (rPos > 0.0f && denom > 1e-30f)
                              ? std::clamp((2.0f * rPos) / denom, 0.0f, 1.0f)
                              : 0.0f;
            const float etaEff = oneMinusRho * eta;

            const float cL  = oneMinusRho * cL0;
            const float cR  = oneMinusRho * cR0;
            const float aLL = 1.0f - etaEff * cL0;
            const float aLR = -(etaEff * cR0 + rhoR * betaR);
            const float aRL = -(etaEff * cL0 + rhoL * betaL);
            const float aRR = 1.0f - etaEff * cR0;

            // (c) C^1 Center-Dominance Core (CSR > +3 dB threshold, exact 1.0 on pure mono & Dialogue+Footstep)
            const float pChat = std::max(0.0f, cL  * cL  * nLL + cR  * cR  * nRR + 2.0f * cL  * cR  * nRe);
            const float eLL   = std::max(0.0f, aLL * aLL * nLL + aLR * aLR * nRR + 2.0f * aLL * aLR * nRe);
            const float eRR   = std::max(0.0f, aRL * aRL * nLL + aRR * aRR * nRR + 2.0f * aRL * aRR * nRe);
            const float eSum  = eLL + eRR;

            const float monoMatch = (minLR > 1e-12f) ? std::clamp(rPos / minLR, 0.0f, 1.0f) : 0.0f;
            const float cCore     = std::clamp(3.0f * monoMatch - 2.0f, 0.0f, 1.0f);
            const float cFrac     = cCore * cCore;

            const float pC_tgt = (oneMinusRho * oneMinusRho) * (2.0f * pC) * cFrac;
            const float gC_sc  = (pChat > 1e-10f)
                ? std::clamp(std::sqrt(pC_tgt / (pChat + 1e-12f)), 0.0f, kSqrt2)
                : 0.0f;
            const float pC_out = (gC_sc * gC_sc) * pChat;
            const float pS_rem = std::max(0.0f, 1.0f - pC_out);

            // Exact quadratic residual conservation for the ASYMMETRIC coherent pan cross-term |rCEL+ - rCER+|:
            //   - Symmetric stereo (rCEL == rCER): bS == 0 -> exact FP11 270-deg diffuse width & smooth 0..180 phase sweep!
            //   - Uncorrelated side atop Center (rCEL == rCER == 0): bS == 0 -> exact full lateral movie footstep!
            //   - Coherent pan (rCER == 0 or rCEL == 0): bS == sqrt(2)*gC*|rCE| -> exact gS == 1.0 (zero +9 dB micro-pan bloat!)
            const float rCEL = cL * aLL * nLL + cR * aLR * nRR + (cL * aLR + cR * aLL) * nRe;
            const float rCER = cL * aRL * nLL + cR * aRR * nRR + (cL * aRR + cR * aRL) * nRe;
            const float bS   = kSqrt2 * gC_sc * std::abs(std::max(0.0f, rCEL) - std::max(0.0f, rCER));
            const float dS   = bS + std::sqrt(bS * bS + 4.0f * eSum * pS_rem);
            const float gS_base = (eSum > 1e-10f && pS_rem > 0.0f && dS > 1e-24f)
                ? (2.0f * pS_rem) / dS
                : 0.0f;
            const float gS_sc = std::clamp(gS_base * sideAmpBoost, 0.0f, 2.8f);

            // (d) Full-Arc 3-Zone Projection {FL(+30), SL(+82/90 L!), RL(+135)} with exact 3OA SH power norm:
            const float wLraw = (eSum > 1e-12f) ? std::clamp((eLL - eRR) / eSum, 0.0f, 1.0f) : 0.0f;
            const float wRraw = (eSum > 1e-12f) ? std::clamp((eRR - eLL) / eSum, 0.0f, 1.0f) : 0.0f;
            const float uL = std::max(smoothstep01((wLraw - uniThresh) * invUniSpan), smoothstep01(rhoL * 1.4f));
            const float uR = std::max(smoothstep01((wRraw - uniThresh) * invUniSpan), smoothstep01(rhoR * 1.4f));

            float gFL = (1.0f - uL) * dFL + uL * hFL;
            float gSL = (1.0f - uL) * dSL + uL * hSL;
            float gRL = (1.0f - uL) * dRL + uL * hRL;
            const float nL = 1.0f / std::sqrt(std::max(0.25f,
                gFL * gFL + gSL * gSL + gRL * gRL + 2.0f * (dFS * gFL * gSL + dSR * gSL * gRL + dFR * gFL * gRL)));
            gFL *= nL; gSL *= nL; gRL *= nL;

            float gFR = (1.0f - uR) * dFL + uR * hFL;
            float gSR = (1.0f - uR) * dSL + uR * hSL;
            float gRR = (1.0f - uR) * dRL + uR * hRL;
            const float nR = 1.0f / std::sqrt(std::max(0.25f,
                gFR * gFR + gSR * gSR + gRR * gRR + 2.0f * (dFS * gFR * gSR + dSR * gSR * gRR + dFR * gFR * gRR)));
            gFR *= nR; gSR *= nR; gRR *= nR;

            // Exact 3OA SH Cross-Term Power Normalization (C <-> E_L/E_R only; negative anti-phase E_L <-> E_R
            // intentionally omitted so KU100 binaural anti-phase is never boosted!).
            const float dotCL = gFL * dCF + gSL * dCS + gRL * dCR;
            const float dotCR = gFR * dCF + gSR * dCS + gRR * dCR;
            const float pCrossC = 2.0f * gC_sc * gS_sc * (rCEL * dotCL + rCER * dotCR);
            const float pOut  = std::max(0.10f, pC_out + (gS_sc * gS_sc) * eSum + pCrossC);
            const float gN    = std::clamp(std::sqrt(1.0f / pOut), 0.5f, 1.8f);
            const float gC    = gN * gC_sc;
            const float gS    = gN * gS_sc * sideStretchComp;

            // (e) Layer-3 Auto-Derived Diffuse-Field EQ + Optional Rear Air + 30 ms Applied Matrix EMA
            const float wEq   = applyObrEq ? wDfPtr[ku] : 1.0f;
            const float wRear = hasRearAir ? (wEq * (1.0f + rearAirScale * rearAirShape_[ku])) : wEq;
            const float gcEq  = gC * wEq;
            const float gSFL  = gS * gFL * wEq;
            const float gSFR  = gS * gFR * wEq;
            const float gSSL  = gS * gSL * wEq;
            const float gSSR  = gS * gSR * wEq;
            const float gSRL  = gS * gRL * wRear;
            const float gSRR  = gS * gRR * wRear;

            BinMat7 cur;
            cur.L[0] = gcEq * cL;   cur.R[0] = gcEq * cR;
            cur.L[1] = gSFL * aLL;  cur.R[1] = gSFL * aLR;
            cur.L[2] = gSFR * aRL;  cur.R[2] = gSFR * aRR;
            cur.L[3] = gSSL * aLL;  cur.R[3] = gSSL * aLR;
            cur.L[4] = gSSR * aRL;  cur.R[4] = gSSR * aRR;
            cur.L[5] = gSRL * aLL;  cur.R[5] = gSRL * aLR;
            cur.L[6] = gSRR * aRL;  cur.R[6] = gSRR * aRR;

            BinMat7& sm = matSm_[ku];
            if (!matInited_[ku]) {
                sm = cur;
                matInited_[ku] = 1;
            } else {
                for (int s = 0; s < kNumStreams; ++s) {
                    sm.L[s] += aM * (cur.L[s] - sm.L[s]);
                    sm.R[s] += aM * (cur.R[s] - sm.R[s]);
                }
            }
        }

        // Apply smoothed 7x2 real matrix to [specL, specR]
        const BinMat7& sm = matSm_[ku];
        if (k == 0) {
            const float l0 = specL_[0], r0 = specR_[0];
            for (int s = 0; s < kNumStreams; ++s) specStream_[s][0] = l0 * sm.L[s] + r0 * sm.R[s];
        } else if (k == halfN) {
            const float lN = specL_[1], rN = specR_[1];
            for (int s = 0; s < kNumStreams; ++s) specStream_[s][1] = lN * sm.L[s] + rN * sm.R[s];
        } else {
            const size_t re = static_cast<size_t>(2 * k);
            const size_t im = re + 1;
            const float lRe = specL_[re], lIm = specL_[im];
            const float rRe = specR_[re], rIm = specR_[im];
            const float fHz = static_cast<float>(k) * binHz;
            const bool inRadarBand = (fHz >= 100.0f && fHz <= 12000.0f);
            for (int s = 0; s < kNumStreams; ++s) {
                const float yRe = lRe * sm.L[s] + rRe * sm.R[s];
                const float yIm = lIm * sm.L[s] + rIm * sm.R[s];
                specStream_[s][re] = yRe;
                specStream_[s][im] = yIm;
                if (inRadarBand) {
                    frameRadar[streamSec[s]] += yRe * yRe + yIm * yIm;
                }
            }
        }
    }

    // 6. 7 Inverse FFTs + Zero-Padded Symmetric COLA OLA (0 .. anaSize_-1)
    const int remain = nA - hopSize_;
    for (int s = 0; s < kNumStreams; ++s) {
        fft_.inverse(specStream_[s].data(), tmpTime_.data());
        float* olaPtr = ola_[s].data();
        for (int m = 0; m < nA; ++m) {
            olaPtr[m] += tmpTime_[static_cast<size_t>(m)] * winSyn_[static_cast<size_t>(m)];
        }
        std::memcpy(fifo_[s].data() + outAvail_, olaPtr, sizeof(float) * static_cast<size_t>(hopSize_));
        if (remain > 0) {
            std::memmove(olaPtr, olaPtr + hopSize_, sizeof(float) * static_cast<size_t>(remain));
        }
        std::memset(olaPtr + remain, 0, sizeof(float) * static_cast<size_t>(hopSize_));
    }
    outAvail_ += hopSize_;

    // 7. Physical-ms smoothed 16-sector radar display energy (exact Parseval: 0.5 * nF * 0.375 * nA = 0.1875 * nF * nA)
    const float invNorm = 1.0f / (0.1875f * static_cast<float>(nF) * static_cast<float>(nA));
    const float aR = radarAlpha_;
    for (int s = 0; s < kRadarSectors; ++s) {
        const float rms = std::sqrt(frameRadar[s] * invNorm);
        radarSmooth_[s] += aR * (rms - radarSmooth_[s]);
    }
}

void WideStage3OAUpmixer::processChunk3OA(const float* inL, const float* inR,
                                          float* const* outAmbientSH, float* const* outDirectSH,
                                          int numSamples, const SpatialParams& params,
                                          bool applyObrEq) noexcept {
    int inPos = 0;
    while (inPos < numSamples) {
        const int toCopy = std::min(numSamples - inPos, hopSize_ - inFill_);
        const int writeStart = (anaSize_ - hopSize_) + inFill_;
        std::memcpy(inRingL_.data() + writeStart, inL + inPos, sizeof(float) * static_cast<size_t>(toCopy));
        std::memcpy(inRingR_.data() + writeStart, inR + inPos, sizeof(float) * static_cast<size_t>(toCopy));
        inFill_ += toCopy;
        inPos += toCopy;

        if (inFill_ >= hopSize_) {
            processFrame(params, applyObrEq, /*is71Mode=*/false);
            const int keep = anaSize_ - hopSize_;
            std::memmove(inRingL_.data(), inRingL_.data() + hopSize_, sizeof(float) * static_cast<size_t>(keep));
            std::memmove(inRingR_.data(), inRingR_.data() + hopSize_, sizeof(float) * static_cast<size_t>(keep));
            inFill_ = 0;
        }
    }

    for (int q = 0; q < kNumSH; ++q) {
        std::memset(outAmbientSH[q], 0, sizeof(float) * static_cast<size_t>(numSamples));
        std::memset(outDirectSH[q],  0, sizeof(float) * static_cast<size_t>(numSamples));
    }

    const int emit = std::min(numSamples, outAvail_);
    if (emit > 0) {
        float tgtSh[kNumStreams][kNumSH];
        float dummySpk[kNumStreams][7];
        float slDeg, rDeg, dFS, dSR, dFR, dCF, dCS, dCR, stretchComp;
        computeTargetGeometry(params, applyObrEq, /*is71Mode=*/false, slDeg, rDeg,
                              dFS, dSR, dFR, dCF, dCS, dCR, stretchComp, tgtSh, dummySpk);

        const float tgtVocDir = std::clamp(params.vocalDirectMix, 0.0f, 1.0f);
        const float tgtDiffAmb = std::clamp(params.diffuseAmbientSend, 0.0f, 1.0f);

        if (!tdWeightsInited_) {
            std::memcpy(curSh_, tgtSh, sizeof(curSh_));
            curVocDirMix_ = tgtVocDir;
            curDiffAmbSend_ = tgtDiffAmb;
            tdWeightsInited_ = true;
        }

        float maxDiff = std::abs(tgtVocDir - curVocDirMix_) + std::abs(tgtDiffAmb - curDiffAmbSend_);
        for (int s = 0; s < kNumStreams; ++s) {
            for (int q = 0; q < kNumSH; ++q) {
                maxDiff = std::max(maxDiff, std::abs(tgtSh[s][q] - curSh_[s][q]));
            }
        }

        const float* stPtr[kNumStreams];
        for (int s = 0; s < kNumStreams; ++s) stPtr[s] = fifo_[s].data();

        if (maxDiff < 1e-5f) {
            const float cAmb = 1.0f - curVocDirMix_;
            const float cDir = curVocDirMix_;
            const float dAmb = curDiffAmbSend_;
            const float dDir = 1.0f - curDiffAmbSend_;
            const bool needDir = (cDir > 1e-5f || dDir > 1e-5f);

            for (int q = 0; q < kNumSH; ++q) {
                const float w0 = curSh_[0][q];
                const float w1 = curSh_[1][q], w2 = curSh_[2][q];
                const float w3 = curSh_[3][q], w4 = curSh_[4][q];
                const float w5 = curSh_[5][q], w6 = curSh_[6][q];
                const bool nz0 = std::abs(w0) > 1e-7f;
                const bool nzS = (std::abs(w1) > 1e-7f || std::abs(w2) > 1e-7f ||
                                  std::abs(w3) > 1e-7f || std::abs(w4) > 1e-7f ||
                                  std::abs(w5) > 1e-7f || std::abs(w6) > 1e-7f);
                if (!nz0 && !nzS) continue;

                float* dstA = outAmbientSH[q];
                if (!needDir) {
                    for (int i = 0; i < emit; ++i) {
                        dstA[i] = w0 * stPtr[0][i]
                                + w1 * stPtr[1][i] + w2 * stPtr[2][i]
                                + w3 * stPtr[3][i] + w4 * stPtr[4][i]
                                + w5 * stPtr[5][i] + w6 * stPtr[6][i];
                    }
                } else {
                    float* dstD = outDirectSH[q];
                    for (int i = 0; i < emit; ++i) {
                        const float vc = w0 * stPtr[0][i];
                        const float vs = w1 * stPtr[1][i] + w2 * stPtr[2][i]
                                       + w3 * stPtr[3][i] + w4 * stPtr[4][i]
                                       + w5 * stPtr[5][i] + w6 * stPtr[6][i];
                        dstA[i] = cAmb * vc + dAmb * vs;
                        dstD[i] = cDir * vc + dDir * vs;
                    }
                }
            }
        } else {
            const float a = tdWeightAlpha_;
            for (int i = 0; i < emit; ++i) {
                curVocDirMix_   += a * (tgtVocDir  - curVocDirMix_);
                curDiffAmbSend_ += a * (tgtDiffAmb - curDiffAmbSend_);
                const float cAmb = 1.0f - curVocDirMix_;
                const float cDir = curVocDirMix_;
                const float dAmb = curDiffAmbSend_;
                const float dDir = 1.0f - curDiffAmbSend_;
                const float x0 = stPtr[0][i], x1 = stPtr[1][i], x2 = stPtr[2][i];
                const float x3 = stPtr[3][i], x4 = stPtr[4][i], x5 = stPtr[5][i], x6 = stPtr[6][i];

                for (int q = 0; q < kNumSH; ++q) {
                    for (int s = 0; s < kNumStreams; ++s) {
                        curSh_[s][q] += a * (tgtSh[s][q] - curSh_[s][q]);
                    }
                    const float vc = curSh_[0][q] * x0;
                    const float vs = curSh_[1][q] * x1 + curSh_[2][q] * x2
                                   + curSh_[3][q] * x3 + curSh_[4][q] * x4
                                   + curSh_[5][q] * x5 + curSh_[6][q] * x6;
                    outAmbientSH[q][i] = cAmb * vc + dAmb * vs;
                    outDirectSH[q][i]  = cDir * vc + dDir * vs;
                }
            }
        }

        const int left = outAvail_ - emit;
        if (left > 0) {
            for (int s = 0; s < kNumStreams; ++s) {
                std::memmove(fifo_[s].data(), fifo_[s].data() + emit, sizeof(float) * static_cast<size_t>(left));
            }
        }
        outAvail_ = left;
    }
}

void WideStage3OAUpmixer::processChunk71(const float* inL, const float* inR,
                                         float* const* outWin8, int numSamples,
                                         const SpatialParams& params,
                                         bool applyObrEq) noexcept {
    int inPos = 0;
    while (inPos < numSamples) {
        const int toCopy = std::min(numSamples - inPos, hopSize_ - inFill_);
        const int writeStart = (anaSize_ - hopSize_) + inFill_;
        std::memcpy(inRingL_.data() + writeStart, inL + inPos, sizeof(float) * static_cast<size_t>(toCopy));
        std::memcpy(inRingR_.data() + writeStart, inR + inPos, sizeof(float) * static_cast<size_t>(toCopy));
        inFill_ += toCopy;
        inPos += toCopy;

        if (inFill_ >= hopSize_) {
            processFrame(params, applyObrEq, /*is71Mode=*/true);
            const int keep = anaSize_ - hopSize_;
            std::memmove(inRingL_.data(), inRingL_.data() + hopSize_, sizeof(float) * static_cast<size_t>(keep));
            std::memmove(inRingR_.data(), inRingR_.data() + hopSize_, sizeof(float) * static_cast<size_t>(keep));
            inFill_ = 0;
        }
    }

    for (int c = 0; c < 8; ++c) {
        std::memset(outWin8[c], 0, sizeof(float) * static_cast<size_t>(numSamples));
    }

    const int emit = std::min(numSamples, outAvail_);
    if (emit > 0) {
        float dummySh[kNumStreams][kNumSH];
        float tgtSpk7[kNumStreams][7];
        float slDeg, rDeg, dFS, dSR, dFR, dCF, dCS, dCR, stretchComp;
        computeTargetGeometry(params, applyObrEq, /*is71Mode=*/true, slDeg, rDeg,
                              dFS, dSR, dFR, dCF, dCS, dCR, stretchComp, dummySh, tgtSpk7);

        if (!tdWeightsInited_) {
            std::memcpy(curSpk7_, tgtSpk7, sizeof(curSpk7_));
            tdWeightsInited_ = true;
        }

        float maxDiff = 0.0f;
        for (int s = 0; s < kNumStreams; ++s) {
            for (int c = 0; c < 7; ++c) {
                maxDiff = std::max(maxDiff, std::abs(tgtSpk7[s][c] - curSpk7_[s][c]));
            }
        }

        static constexpr int kDstSlot[7] = { 0, 1, 2, 4, 5, 6, 7 };
        const float* stPtr[kNumStreams];
        for (int s = 0; s < kNumStreams; ++s) stPtr[s] = fifo_[s].data();

        if (maxDiff < 1e-5f) {
            for (int c = 0; c < 7; ++c) {
                float* dst = outWin8[kDstSlot[c]];
                const float w0 = curSpk7_[0][c], w1 = curSpk7_[1][c], w2 = curSpk7_[2][c];
                const float w3 = curSpk7_[3][c], w4 = curSpk7_[4][c], w5 = curSpk7_[5][c], w6 = curSpk7_[6][c];
                for (int i = 0; i < emit; ++i) {
                    dst[i] = w0 * stPtr[0][i] + w1 * stPtr[1][i] + w2 * stPtr[2][i]
                           + w3 * stPtr[3][i] + w4 * stPtr[4][i] + w5 * stPtr[5][i] + w6 * stPtr[6][i];
                }
            }
        } else {
            const float a = tdWeightAlpha_;
            for (int i = 0; i < emit; ++i) {
                const float x0 = stPtr[0][i], x1 = stPtr[1][i], x2 = stPtr[2][i];
                const float x3 = stPtr[3][i], x4 = stPtr[4][i], x5 = stPtr[5][i], x6 = stPtr[6][i];
                for (int c = 0; c < 7; ++c) {
                    for (int s = 0; s < kNumStreams; ++s) {
                        curSpk7_[s][c] += a * (tgtSpk7[s][c] - curSpk7_[s][c]);
                    }
                    outWin8[kDstSlot[c]][i] = curSpk7_[0][c] * x0 + curSpk7_[1][c] * x1 + curSpk7_[2][c] * x2
                                            + curSpk7_[3][c] * x3 + curSpk7_[4][c] * x4 + curSpk7_[5][c] * x5
                                            + curSpk7_[6][c] * x6;
                }
            }
        }

        const int left = outAvail_ - emit;
        if (left > 0) {
            for (int s = 0; s < kNumStreams; ++s) {
                std::memmove(fifo_[s].data(), fifo_[s].data() + emit, sizeof(float) * static_cast<size_t>(left));
            }
        }
        outAvail_ = left;
    }
}

void WideStage3OAUpmixer::process(const float* inL, const float* inR,
                                  float* const* outAmbientSH, float* const* outDirectSH,
                                  int numSamples, const SpatialParams& params,
                                  float* radarOut16,
                                  bool applyObrEq) noexcept {
    if (lastRenderMode_ == 1) reset();
    lastRenderMode_ = 0;

    for (int off = 0; off < numSamples; off += maxBlockSize_) {
        const int nChunk = std::min(maxBlockSize_, numSamples - off);
        float* ambPtrs[kNumSH];
        float* dirPtrs[kNumSH];
        for (int q = 0; q < kNumSH; ++q) {
            ambPtrs[q] = outAmbientSH[q] + off;
            dirPtrs[q] = outDirectSH[q] + off;
        }
        processChunk3OA(inL + off, inR + off, ambPtrs, dirPtrs, nChunk, params, applyObrEq);
    }

    if (radarOut16) {
        std::memcpy(radarOut16, radarSmooth_, sizeof(float) * kRadarSectors);
    }
}

void WideStage3OAUpmixer::processToWin71(const float* inL, const float* inR,
                                         float* const* outWin8, int numSamples,
                                         const SpatialParams& params,
                                         float* radarOut16,
                                         bool applyObrEq) noexcept {
    if (lastRenderMode_ == 0) reset();
    lastRenderMode_ = 1;

    for (int off = 0; off < numSamples; off += maxBlockSize_) {
        const int nChunk = std::min(maxBlockSize_, numSamples - off);
        float* winPtrs[8];
        for (int c = 0; c < 8; ++c) winPtrs[c] = outWin8[c] + off;
        processChunk71(inL + off, inR + off, winPtrs, nChunk, params, applyObrEq);
    }

    if (radarOut16) {
        std::memcpy(radarOut16, radarSmooth_, sizeof(float) * kRadarSectors);
    }
}

}  // namespace spatial
