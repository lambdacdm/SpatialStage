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

inline int azToSector(float azRad) noexcept {
    float normAz = azRad / kTwoPi;
    if (normAz < 0.0f) normAz += 1.0f;
    return static_cast<int>(std::round(normAz * kRadarSectors)) & (kRadarSectors - 1);
}

// C^1 strictly monotonic Fritsch-Carlson cubic Hermite spline for diffuse rear azimuth.
// Headphones (applyObrEq=true): smoothly bypasses KU100 +-90 deg ITD collapse crater:
//   knots (30 -> 30, m=1.0), (60 -> 62, m=1.2), (85 -> 118, m=0.6), (135 -> 135, m=0.25).
// Home Theater physical speakers (applyObrEq=false): identity stretchMaxDeg (no KU100 crater).
inline float mapDiffuseRearDeg(float stretchMaxDeg, bool applyObrEq) noexcept {
    const float st = std::clamp(stretchMaxDeg, 30.0f, 135.0f);
    if (!applyObrEq) return st;

    auto hermite = [](float x, float x0, float y0, float m0, float x1, float y1, float m1) {
        const float dx = x1 - x0;
        const float t = std::clamp((x - x0) / dx, 0.0f, 1.0f);
        const float t2 = t * t;
        const float t3 = t2 * t;
        const float h00 = 2.0f * t3 - 3.0f * t2 + 1.0f;
        const float h10 = t3 - 2.0f * t2 + t;
        const float h01 = -2.0f * t3 + 3.0f * t2;
        const float h11 = t3 - t2;
        return h00 * y0 + h10 * dx * m0 + h01 * y1 + h11 * dx * m1;
    };

    if (st <= 60.0f) return hermite(st, 30.0f,  30.0f, 1.0f,  60.0f,  62.0f, 1.2f);
    if (st <= 85.0f) return hermite(st, 60.0f,  62.0f, 1.2f,  85.0f, 118.0f, 0.6f);
    return                  hermite(st, 85.0f, 118.0f, 0.6f, 135.0f, 135.0f, 0.25f);
}

// Compute 3-speaker constant-power VBAP weights on left hemisphere {FL(30), SL(90), RL(135)},
// then normalize to exact 3OA SH power 4.0 (eliminates +2.88 dB low-freq W VBAP bloat!).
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
            hopSize_ = 64 * srMult;   // 8x OLA, 9.33 ms @ 48k / 96k (-70.5 / -107.3 dB grit!)
            break;
        case LatencyMode::MusicHighRes:
            anaSize_ = 2048 * srMult;
            hopSize_ = 128 * srMult;  // 16x OLA, 40.0 ms @ 48k / 96k
            break;
        case LatencyMode::MusicBalanced:
        default:
            anaSize_ = 1024 * srMult;
            hopSize_ = 64 * srMult;   // 16x OLA, 20.0 ms @ 48k / 96k (-105.7 / -128.4 dB grit!)
            break;
    }
    // Enforce hopSize_ <= maxBlockSize_ (prevents 96k/192k causal delay / FIFO bugs)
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
    matSm_.assign(nBins, BinMat5{});
    matInited_.assign(nBins, 0);

    for (int r = 0; r < 3; ++r) {
        roomWDf_[r].assign(nBins, 1.0f);
    }
    roomAutoWingDeg_[0] = 53.0f;
    roomAutoWingDeg_[1] = 53.0f;
    roomAutoWingDeg_[2] = 54.0f;

    rearAirShape_.assign(nBins, 0.0f);
    const double binHz = sampleRate_ / static_cast<double>(fftSize_);
    for (size_t k = 0; k < nBins; ++k) {
        const double f = static_cast<double>(k) * binHz;
        // Glasberg & Moore (1990) ERB critical band half-width -> 2-pass box = exact triangular ERB!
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
    std::fill(matSm_.begin(), matSm_.end(), BinMat5{});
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
                                                float& outWingDeg, float& outRearDeg, float& outRhoOverlap,
                                                float outSh[kNumStreams][kNumSH],
                                                float outSpk7[kNumStreams][7]) const noexcept {
    const int roomIdx = std::clamp(static_cast<int>(params.roomProfile), 0, 2);
    const float st = std::clamp(params.stretchMaxDeg, 30.0f, 135.0f);

    // Physical Home Theater speakers (!applyObrEq) have no KU100 crater -> full stretchMaxDeg
    outWingDeg = applyObrEq ? std::min(roomAutoWingDeg_[roomIdx], st) : st;
    outRearDeg = mapDiffuseRearDeg(st, applyObrEq);

    if (!is71Mode) {
        const float elDeg = applyObrEq ? (12.0f * std::clamp(params.heightAmount, 0.0f, 1.0f)) : 0.0f;
        const float wRad = outWingDeg * kDeg2Rad;
        const float rRad = outRearDeg * kDeg2Rad;
        const float eRad = elDeg * kDeg2Rad;

        computeCenterBloomSH3(params.leakCenter, outSh[0]);
        computeHorizontalSH3( wRad, outSh[1]);
        computeHorizontalSH3(-wRad, outSh[2]);
        computeFullSH3( rRad, eRad, outSh[3]);
        computeFullSH3(-rRad, eRad, outSh[4]);
        outRhoOverlap = shNormalizedDot(outSh[1], outSh[3]);
    } else {
        // Discrete 7.1 speaker order: 0=FL(+30), 1=FR(-30), 2=C(0), 3=RL(+135), 4=RR(-135), 5=SL(+90), 6=SR(-90)
        std::memset(outSpk7, 0, sizeof(float) * kNumStreams * 7);

        // Center with optional leakCenter bloom normalized to exact 3OA SH power 4.0
        const float lk = std::clamp(params.leakCenter, 0.0f, 1.5f);
        float shC0[16], shFL0[16], shFR0[16];
        computeHorizontalSH3(0.0f, shC0);
        computeHorizontalSH3( 30.0f * kDeg2Rad, shFL0);
        computeHorizontalSH3(-30.0f * kDeg2Rad, shFR0);
        float cG = 1.0f / std::sqrt(1.0f + 2.0f * lk);
        float sG = std::sqrt(lk) * cG;
        double sumC = 0.0;
        for (int q = 0; q < 16; ++q) {
            const float y = cG * shC0[q] + sG * (shFL0[q] + shFR0[q]);
            sumC += static_cast<double>(y) * y;
        }
        const float normC = (sumC > 1e-12) ? static_cast<float>(std::sqrt(4.0 / sumC)) : 1.0f;
        outSpk7[0][2] = cG * normC;
        outSpk7[0][0] = sG * normC;
        outSpk7[0][1] = sG * normC;

        float gFW, gSW, gRW, shW[16];
        float gFR, gSR, gRR, shR[16];
        computeVbap3OA71Left(outWingDeg, gFW, gSW, gRW, shW);
        computeVbap3OA71Left(outRearDeg, gFR, gSR, gRR, shR);

        outSpk7[1][0] = gFW; outSpk7[1][5] = gSW; outSpk7[1][3] = gRW; // WingL -> FL, SL, RL
        outSpk7[2][1] = gFW; outSpk7[2][6] = gSW; outSpk7[2][4] = gRW; // WingR -> FR, SR, RR
        outSpk7[3][0] = gFR; outSpk7[3][5] = gSR; outSpk7[3][3] = gRR; // RearL -> FL, SL, RL
        outSpk7[4][1] = gFR; outSpk7[4][6] = gSR; outSpk7[4][4] = gRR; // RearR -> FR, SR, RR
        outRhoOverlap = shNormalizedDot(shW, shR);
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

    // 2. Asymmetric 24ms atk / 65ms rel Hermitian covariance EMA (PFFFT ordered spectrum)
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

    // 3. O(N) 2-pass prefix-sum Glasberg-Moore ERB triangular smoothing (zero HF bin-to-bin chatter!)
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

    // 4. Frame geometry & user macro parameters
    float wingDeg = 53.0f, rearDeg = 135.0f, rhoOverlap = 0.12f;
    float dummySh[kNumStreams][kNumSH];
    float dummySpk[kNumStreams][7];
    computeTargetGeometry(params, applyObrEq, is71Mode, wingDeg, rearDeg, rhoOverlap, dummySh, dummySpk);

    // Clean Parseval-conserved side-to-center contrast driven purely by ambienceAmount (0%..150%):
    //   0% -> -3.0 dB (intimate), 100% -> +2.6 dB (Eary-wide & studio-clean), 150% -> +4.5 dB (full 360)
    const float amb = std::clamp(params.ambienceAmount, 0.0f, 1.5f);
    const float sideGainDb = (amb <= 1.0f) ? (-3.0f + 5.6f * amb) : (2.6f + 3.8f * (amb - 1.0f));
    const float sidePowBoost = std::pow(10.0f, sideGainDb * 0.1f);
    const float stretchCurve = std::clamp(params.stretchCurve, 0.50f, 1.50f);
    const float wingThresh = std::clamp(0.55f * stretchCurve, 0.25f, 0.75f);
    const float invWingSpan = 1.0f / std::max(0.08f, 0.95f - wingThresh);

    const int roomIdx = std::clamp(static_cast<int>(params.roomProfile), 0, 2);
    const float* wDfPtr = roomWDf_[roomIdx].data();
    const float rearAirDb = std::clamp(params.rearAirDb, 0.0f, 1.5f);
    const bool hasRearAir = rearAirDb > 1e-3f;
    const float rearAirScale = hasRearAir ? (std::pow(10.0f, rearAirDb * 0.05f) - 1.0f) : 0.0f;

    const int secC  = 0;
    const int secWL = azToSector( wingDeg * kDeg2Rad);
    const int secWR = azToSector(-wingDeg * kDeg2Rad);
    const int secRL = azToSector( rearDeg * kDeg2Rad);
    const int secRR = azToSector(-rearDeg * kDeg2Rad);
    const int streamSec[kNumStreams] = { secC, secWL, secWR, secRL, secRR };
    float frameRadar[kRadarSectors] = {};

    const float aM = matAlpha_;
    const float binHz = static_cast<float>(sampleRate_ / static_cast<double>(nF));
    constexpr float kSqrt2 = 1.4142135623730950488f;

    // 5. Pure-FP9.1 Clean-Wide Bin Solver -> 5x2 AoS Applied Matrix EMA -> 5 Stream Spectra
    for (int k = 0; k < nBins; ++k) {
        const size_t ku = static_cast<size_t>(k);
        const float T = smLL_[ku] + smRR_[ku];

        if (T > 1e-24f) {
            // Normalize once by T -> 100% scale-invariant & x86 FTZ/DAZ proof!
            const float invT = 1.0f / T;
            const float nLL = std::max(0.0f, smLL_[ku] * invT);
            const float nRR = std::max(0.0f, smRR_[ku] * invT);
            const float nRe = smLRRe_[ku] * invT;

            // (a) Regularized Unbiased MVDR Center (2nd-order SNR gate -> zero vocal dipping/leak!)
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

            // (b) Coherence-Gated Cauchy-Schwarz Pan Release + Gram-Schmidt Contralateral Cancellation
            float rhoL = 0.0f, rhoR = 0.0f;
            if (rPos > 1e-7f) {
                const float coh2 = std::clamp((rPos * rPos) / (nLL * nRR + 1e-6f), 0.0f, 1.0f);
                const float c2 = coh2 * coh2;
                const float cGate = c2 * c2; // coh2^4: 1.0 on pure pan, 0.06 on noisy multi-source mix
                const float invR = 1.0f / (rPos + 1e-4f);
                if (nRe > nRR)      rhoL = std::clamp(cGate * (nRe - nRR) * invR, 0.0f, 1.0f);
                else if (nRe > nLL) rhoR = std::clamp(cGate * (nRe - nLL) * invR, 0.0f, 1.0f);
            }
            const float rho = std::min(1.0f, rhoL + rhoR);
            const float betaL = std::min(1.0f, rPos / (nLL + 1e-6f));
            const float betaR = std::min(1.0f, rPos / (nRR + 1e-6f));

            const float oneMinusRho = 1.0f - rho;
            const float cL  = oneMinusRho * gammaC * wL;
            const float cR  = oneMinusRho * gammaC * wR;
            const float aLL = 1.0f - cL;
            const float aLR = -(cR + rhoR * betaR);
            const float aRL = -(cL + rhoL * betaL);
            const float aRR = 1.0f - cR;

            // (c) Exact Power-Matched Parseval Conservation (ZERO time-varying Mobius subtraction!)
            const float pChat = std::max(0.0f, cL  * cL  * nLL + cR  * cR  * nRR + 2.0f * cL  * cR  * nRe);
            const float eLL   = std::max(0.0f, aLL * aLL * nLL + aLR * aLR * nRR + 2.0f * aLL * aLR * nRe);
            const float eRR   = std::max(0.0f, aRL * aRL * nLL + aRR * aRR * nRR + 2.0f * aRL * aRR * nRe);
            const float eSum  = eLL + eRR;

            const float pC_tgt = (oneMinusRho * oneMinusRho) * (2.0f * pC);
            const float gC_sc  = (pChat > 1e-10f)
                ? std::clamp(std::sqrt(pC_tgt / (pChat + 1e-12f)), 0.0f, kSqrt2)
                : 0.0f;
            const float pC_out = (gC_sc * gC_sc) * pChat;
            const float pS_tgt = std::max(0.0f, 1.0f - pC_out) * sidePowBoost;
            const float gS_sc  = (eSum > 1e-10f) ? std::clamp(std::sqrt(pS_tgt / eSum), 0.5f, 2.2f) : 1.0f;
            const float pOut   = pC_out + (gS_sc * gS_sc) * eSum;
            const float gN     = (pOut > 1e-10f) ? std::clamp(std::sqrt(1.0f / pOut), 0.5f, 1.5f) : 1.0f;
            const float gC     = gN * gC_sc;
            const float gS     = gN * gS_sc;

            // (d) Strict Unilateral Wing/Rear Split: stereo accompaniment stays solid on +-135 Rear Wrap,
            //     genuinely one-sided/hard-panned sources & movie footsteps route cleanly to +-53 Wing!
            float cWL = 0.0f, cRL = 1.0f;
            float cWR = 0.0f, cRR = 1.0f;
            if (eSum > 1e-12f) {
                const float wLraw = std::clamp((eLL - eRR) / eSum, 0.0f, 1.0f);
                const float wRraw = std::clamp((eRR - eLL) / eSum, 0.0f, 1.0f);
                const float sL = std::max(smoothstep01((wLraw - wingThresh) * invWingSpan), smoothstep01(rhoL * 1.25f));
                const float sR = std::max(smoothstep01((wRraw - wingThresh) * invWingSpan), smoothstep01(rhoR * 1.25f));
                if (sL > 1e-5f) {
                    const float ang = kHalfPi * sL;
                    cWL = std::sin(ang);
                    cRL = std::cos(ang);
                    const float normL = 1.0f / std::sqrt(std::max(0.25f, 1.0f + 2.0f * rhoOverlap * cWL * cRL));
                    cWL *= normL;
                    cRL *= normL;
                }
                if (sR > 1e-5f) {
                    const float ang = kHalfPi * sR;
                    cWR = std::sin(ang);
                    cRR = std::cos(ang);
                    const float normR = 1.0f / std::sqrt(std::max(0.25f, 1.0f + 2.0f * rhoOverlap * cWR * cRR));
                    cWR *= normR;
                    cRR *= normR;
                }
            }

            // (e) Layer-3 Auto-Derived Diffuse-Field EQ + Optional Rear Air + 30 ms Applied Matrix EMA
            const float wEq   = applyObrEq ? wDfPtr[ku] : 1.0f;
            const float wRear = hasRearAir ? (wEq * (1.0f + rearAirScale * rearAirShape_[ku])) : wEq;
            const float gcEq  = gC * wEq;
            const float gSWL  = gS * cWL * wEq;
            const float gSWR  = gS * cWR * wEq;
            const float gSRL  = gS * cRL * wRear;
            const float gSRR  = gS * cRR * wRear;

            BinMat5 cur;
            cur.L[0] = gcEq * cL;   cur.R[0] = gcEq * cR;
            cur.L[1] = gSWL * aLL;  cur.R[1] = gSWL * aLR;
            cur.L[2] = gSWR * aRL;  cur.R[2] = gSWR * aRR;
            cur.L[3] = gSRL * aLL;  cur.R[3] = gSRL * aLR;
            cur.L[4] = gSRR * aRL;  cur.R[4] = gSRR * aRR;

            BinMat5& sm = matSm_[ku];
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

        // Apply smoothed 5x2 real matrix to [specL, specR]
        const BinMat5& sm = matSm_[ku];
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

    // 6. Only 5 Inverse FFTs + Zero-Padded Symmetric COLA OLA (0 .. anaSize_-1)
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

    // 7. Physical-ms smoothed 16-sector radar display energy (normalized by anaSize_^2)
    const float invNorm = 1.0f / (static_cast<float>(nA) * static_cast<float>(nA));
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
        float wDeg, rDeg, rho;
        computeTargetGeometry(params, applyObrEq, /*is71Mode=*/false, wDeg, rDeg, rho, tgtSh, dummySpk);

        const float tgtVocDir = std::clamp(params.vocalDirectMix, 0.0f, 1.0f);
        const float tgtDiffAmb = std::clamp(params.diffuseAmbientSend, 0.0f, 1.0f);

        if (!tdWeightsInited_) {
            std::memcpy(curSh_, tgtSh, sizeof(curSh_));
            curVocDirMix_ = tgtVocDir;
            curDiffAmbSend_ = tgtDiffAmb;
            tdWeightsInited_ = true;
        }

        // Check if weights are static (fast vectorizable path) vs transitioning (clickless 20 ms ramp)
        float maxDiff = std::abs(tgtVocDir - curVocDirMix_) + std::abs(tgtDiffAmb - curDiffAmbSend_);
        for (int s = 0; s < kNumStreams; ++s) {
            for (int q = 0; q < kNumSH; ++q) {
                maxDiff = std::max(maxDiff, std::abs(tgtSh[s][q] - curSh_[s][q]));
            }
        }

        const float* stPtr[kNumStreams] = {
            fifo_[0].data(), fifo_[1].data(), fifo_[2].data(), fifo_[3].data(), fifo_[4].data()
        };

        if (maxDiff < 1e-5f) {
            // Static fast path: exact 16-ch 3D SN3D projection
            const float cAmb = 1.0f - curVocDirMix_;
            const float cDir = curVocDirMix_;
            const float dAmb = curDiffAmbSend_;
            const float dDir = 1.0f - curDiffAmbSend_;
            const bool needDir = (cDir > 1e-5f || dDir > 1e-5f);

            for (int q = 0; q < kNumSH; ++q) {
                const float w0 = curSh_[0][q];
                const float w1 = curSh_[1][q], w2 = curSh_[2][q];
                const float w3 = curSh_[3][q], w4 = curSh_[4][q];
                const bool nz0 = std::abs(w0) > 1e-7f;
                const bool nzS = (std::abs(w1) > 1e-7f || std::abs(w2) > 1e-7f ||
                                  std::abs(w3) > 1e-7f || std::abs(w4) > 1e-7f);
                if (!nz0 && !nzS) continue;

                float* dstA = outAmbientSH[q];
                if (!needDir) {
                    for (int i = 0; i < emit; ++i) {
                        dstA[i] = w0 * stPtr[0][i]
                                + w1 * stPtr[1][i] + w2 * stPtr[2][i]
                                + w3 * stPtr[3][i] + w4 * stPtr[4][i];
                    }
                } else {
                    float* dstD = outDirectSH[q];
                    for (int i = 0; i < emit; ++i) {
                        const float vc = w0 * stPtr[0][i];
                        const float vs = w1 * stPtr[1][i] + w2 * stPtr[2][i]
                                       + w3 * stPtr[3][i] + w4 * stPtr[4][i];
                        dstA[i] = cAmb * vc + dAmb * vs;
                        dstD[i] = cDir * vc + dDir * vs;
                    }
                }
            }
        } else {
            // Smooth per-sample transition path (clickless slider drags & room switches)
            const float a = tdWeightAlpha_;
            for (int i = 0; i < emit; ++i) {
                curVocDirMix_   += a * (tgtVocDir  - curVocDirMix_);
                curDiffAmbSend_ += a * (tgtDiffAmb - curDiffAmbSend_);
                const float cAmb = 1.0f - curVocDirMix_;
                const float cDir = curVocDirMix_;
                const float dAmb = curDiffAmbSend_;
                const float dDir = 1.0f - curDiffAmbSend_;
                const float x0 = stPtr[0][i], x1 = stPtr[1][i], x2 = stPtr[2][i], x3 = stPtr[3][i], x4 = stPtr[4][i];

                for (int q = 0; q < kNumSH; ++q) {
                    for (int s = 0; s < kNumStreams; ++s) {
                        curSh_[s][q] += a * (tgtSh[s][q] - curSh_[s][q]);
                    }
                    const float vc = curSh_[0][q] * x0;
                    const float vs = curSh_[1][q] * x1 + curSh_[2][q] * x2
                                   + curSh_[3][q] * x3 + curSh_[4][q] * x4;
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
        float wDeg, rDeg, rho;
        computeTargetGeometry(params, applyObrEq, /*is71Mode=*/true, wDeg, rDeg, rho, dummySh, tgtSpk7);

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

        // Map internal 7-speaker indices {FL, FR, C, RL, RR, SL, SR} -> Windows 7.1 {0, 1, 2, 4, 5, 6, 7}
        static constexpr int kDstSlot[7] = { 0, 1, 2, 4, 5, 6, 7 };
        const float* stPtr[kNumStreams] = {
            fifo_[0].data(), fifo_[1].data(), fifo_[2].data(), fifo_[3].data(), fifo_[4].data()
        };

        if (maxDiff < 1e-5f) {
            for (int c = 0; c < 7; ++c) {
                float* dst = outWin8[kDstSlot[c]];
                const float w0 = curSpk7_[0][c], w1 = curSpk7_[1][c], w2 = curSpk7_[2][c];
                const float w3 = curSpk7_[3][c], w4 = curSpk7_[4][c];
                for (int i = 0; i < emit; ++i) {
                    dst[i] = w0 * stPtr[0][i] + w1 * stPtr[1][i] + w2 * stPtr[2][i]
                           + w3 * stPtr[3][i] + w4 * stPtr[4][i];
                }
            }
        } else {
            const float a = tdWeightAlpha_;
            for (int i = 0; i < emit; ++i) {
                const float x0 = stPtr[0][i], x1 = stPtr[1][i], x2 = stPtr[2][i], x3 = stPtr[3][i], x4 = stPtr[4][i];
                for (int c = 0; c < 7; ++c) {
                    for (int s = 0; s < kNumStreams; ++s) {
                        curSpk7_[s][c] += a * (tgtSpk7[s][c] - curSpk7_[s][c]);
                    }
                    outWin8[kDstSlot[c]][i] = curSpk7_[0][c] * x0 + curSpk7_[1][c] * x1 + curSpk7_[2][c] * x2
                                            + curSpk7_[3][c] * x3 + curSpk7_[4][c] * x4;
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
