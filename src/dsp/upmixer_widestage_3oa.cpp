#include "dsp/upmixer_widestage_3oa.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>

#include "dsp/obr_pool.h"

namespace spatial {

namespace {
constexpr float kPi         = 3.14159265358979323846f;
constexpr float kHalfPi     = 1.57079632679489661923f;
constexpr float kTwoPi      = 6.28318530717958647692f;
constexpr float kDeg2Rad    = kPi / 180.0f;
constexpr float kInvSqrt2   = 0.70710678118654752440f;
constexpr float kSqrt3Over2 = 0.86602540378443864676f;  // sqrt(3)/2
constexpr float kSqrt5Over8 = 0.79056941504209483300f;  // sqrt(5/8)
constexpr float kSqrt3Over8 = 0.61237243569579452455f;  // sqrt(3/8)
constexpr float kHalfSqrt15 = 1.93649167310370844259f;  // 0.5 * sqrt(15)

// +2.0 dB directional-only binaural separation compensation (headphones only; 1.0 on Home Theater).
constexpr float kDirLiftGain = 1.25892541f; // 10^(+2.0 / 20)

inline float smoothstep01(float x) noexcept {
    const float t = std::clamp(x, 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

inline float fastMag(float re, float im) noexcept {
    return std::sqrt(re * re + im * im);
}

// Inline branchless minimax approximations (zero CRT DLL calls inside per-bin hot loop):
inline float fastCosHalfPi(float x) noexcept {
    const float u = x * x;
    return std::clamp(1.0f + u * (-0.49999992f + u * (0.04166567f + u * (-0.00138686f + 0.00002348f * u))), 0.0f, 1.0f);
}

inline float fastSinHalfPi(float x) noexcept {
    const float u = x * x;
    return std::clamp(x * (1.0f + u * (-0.16666542f + u * (0.00832420f - 0.00018847f * u))), 0.0f, 1.0f);
}

inline float fastPow01(float u, float p) noexcept {
    if (u <= 1e-12f) return 0.0f;
    if (u >= 1.0f)   return 1.0f;
    const uint32_t bits = std::bit_cast<uint32_t>(u);
    int e = static_cast<int>((bits >> 23) & 0xFFu) - 127;
    float m = std::bit_cast<float>((bits & 0x007FFFFFu) | 0x3F800000u);
    if (m > 1.41421356f) { m *= 0.5f; ++e; }
    const float t  = (m - 1.0f) / (m + 1.0f);
    const float t2 = t * t;
    const float log2u = static_cast<float>(e) + 2.88539008f * t * (1.0f + t2 * (0.33333333f + 0.2f * t2));
    const float y = p * log2u;
    if (y < -40.0f) return 0.0f;
    int k = static_cast<int>(y);
    if (static_cast<float>(k) > y) --k;
    const float f = y - static_cast<float>(k);
    const float exp2f = 1.0f + f * (0.69314718f + f * (0.24022650f + f * (0.05550411f + f * (0.00961813f + 0.00150408f * f))));
    const float scale = std::bit_cast<float>(static_cast<uint32_t>(k + 127) << 23);
    return scale * exp2f;
}

// Exact SN3D 3OA acoustic-power inner product: (1 / c3) * sum_{q=0}^{15} a_q * b_q / (2*n_q + 1),
// where c3 = 1 + 1/3 + 1/5 + 1/7 = 176/105. Every unit plane wave satisfies <y, y>_SN3D == 1.0.
constexpr double kSn3dInv2n1[16] = {
    1.0,
    1.0 / 3.0, 1.0 / 3.0, 1.0 / 3.0,
    1.0 / 5.0, 1.0 / 5.0, 1.0 / 5.0, 1.0 / 5.0, 1.0 / 5.0,
    1.0 / 7.0, 1.0 / 7.0, 1.0 / 7.0, 1.0 / 7.0, 1.0 / 7.0, 1.0 / 7.0, 1.0 / 7.0
};
constexpr double kSn3dNormC3 = 1.0 + 1.0 / 3.0 + 1.0 / 5.0 + 1.0 / 7.0;  // 176/105

inline float shSn3dInnerProduct(const float a[16], const float b[16]) noexcept {
    double acc = 0.0;
    for (int q = 0; q < 16; ++q) {
        acc += static_cast<double>(a[q]) * static_cast<double>(b[q]) * kSn3dInv2n1[q];
    }
    return static_cast<float>(acc / kSn3dNormC3);
}

// Mirror a horizontal/3D SH vector across the sagittal plane (az -> -az): negates sin(m*az) channels {1,4,5,9,10,11}.
inline void mirrorAzimuthSH3(const float inL[16], float outR[16]) noexcept {
    std::memcpy(outR, inL, sizeof(float) * 16);
    outR[1]  = -inL[1];
    outR[4]  = -inL[4];
    outR[5]  = -inL[5];
    outR[9]  = -inL[9];
    outR[10] = -inL[10];
    outR[11] = -inL[11];
}

// 3-speaker constant-power VBAP on left hemisphere {FL(30), SL(90), RL(135)} normalized to unit SN3D power.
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
    for (int q = 0; q < 16; ++q) {
        outSH[q] = gFL * shFL[q] + gSL * shSL[q] + gRL * shRL[q];
    }
    const float pwr = shSn3dInnerProduct(outSH, outSH);
    const float norm = (pwr > 1e-12f) ? (1.0f / std::sqrt(pwr)) : 1.0f;
    gFL *= norm;
    gSL *= norm;
    gRL *= norm;
    for (int q = 0; q < 16; ++q) outSH[q] *= norm;
}

// Precomputed 2D horizontal 3OA max-rE steering matrix W[kRadarSectors][7] for ACN {0,1,3,4,8,9,15},
// normalized so W(theta) * y_h(theta) == 1.0 identically (exact Parseval calibration with stream RMS).
struct MaxRETable32 {
    static constexpr int kH = 7;
    static constexpr int kHorizAcn[kH] = { 0, 1, 3, 4, 8, 9, 15 };
    float w[kRadarSectors][kH] = {};

    MaxRETable32() noexcept {
        const double a0 = 1.0;
        const double a1 = std::cos(double(kPi) / 8.0);
        const double a2 = std::cos(double(kPi) / 4.0);
        const double a3 = std::cos(3.0 * double(kPi) / 8.0);
        const double norm = 1.0 / (a0 + 2.0 * (a1 + a2 + a3));
        const double invS2 = 2.0 / std::sqrt(0.75);
        const double invS3 = 2.0 / std::sqrt(5.0 / 8.0);
        for (int s = 0; s < kRadarSectors; ++s) {
            const double az = double(s) * (double(kTwoPi) / double(kRadarSectors));
            w[s][0] = static_cast<float>(norm * a0);
            w[s][1] = static_cast<float>(norm * a1 * 2.0 * std::sin(az));
            w[s][2] = static_cast<float>(norm * a1 * 2.0 * std::cos(az));
            w[s][3] = static_cast<float>(norm * a2 * invS2 * std::sin(2.0 * az));
            w[s][4] = static_cast<float>(norm * a2 * invS2 * std::cos(2.0 * az));
            w[s][5] = static_cast<float>(norm * a3 * invS3 * std::sin(3.0 * az));
            w[s][6] = static_cast<float>(norm * a3 * invS3 * std::cos(3.0 * az));
        }
    }
};

inline const MaxRETable32& maxRETable() noexcept {
    static const MaxRETable32 tbl;
    return tbl;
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

void WideStage3OAUpmixer::computeCenterBloomWeights(float bloomK, float& outCG, float& outSG,
                                                    float outSH[kNumSH]) noexcept {
    float shC[kNumSH], shFL[kNumSH], shFR[kNumSH];
    computeHorizontalSH3(0.0f, shC);
    computeHorizontalSH3( 30.0f * kDeg2Rad, shFL);
    computeHorizontalSH3(-30.0f * kDeg2Rad, shFR);
    const float k = std::clamp(bloomK, 0.0f, 1.5f);
    const float cG = 1.0f / std::sqrt(1.0f + 2.0f * k);
    const float sG = std::sqrt(k) * cG;
    float tmpSH[kNumSH];
    for (int q = 0; q < kNumSH; ++q) {
        tmpSH[q] = cG * shC[q] + sG * (shFL[q] + shFR[q]);
    }
    const float pwr = shSn3dInnerProduct(tmpSH, tmpSH);
    const float norm = (pwr > 1e-12f) ? (1.0f / std::sqrt(pwr)) : 1.0f;
    outCG = cG * norm;
    outSG = sG * norm;
    if (outSH) {
        for (int q = 0; q < kNumSH; ++q) outSH[q] = tmpSH[q] * norm;
    }
}

void WideStage3OAUpmixer::computeHorizontalMaxRERadar(const float* const* shAmb,
                                                      const float* const* shDir,
                                                      bool hasDir, int numSamples,
                                                      float outRms[kRadarSectors]) noexcept {
    if (numSamples <= 0) {
        std::memset(outRms, 0, sizeof(float) * kRadarSectors);
        return;
    }
    const auto& tbl = maxRETable();
    constexpr int kH = MaxRETable32::kH;

    float cov[kH][kH] = {};
    int count = 0;
    if (!hasDir) {
        const float* p[kH];
        for (int a = 0; a < kH; ++a) p[a] = shAmb[MaxRETable32::kHorizAcn[a]];
        for (int i = 0; i < numSamples; i += 2) {
            const float v0 = p[0][i], v1 = p[1][i], v2 = p[2][i], v3 = p[3][i];
            const float v4 = p[4][i], v5 = p[5][i], v6 = p[6][i];
            cov[0][0] += v0*v0; cov[0][1] += v0*v1; cov[0][2] += v0*v2; cov[0][3] += v0*v3; cov[0][4] += v0*v4; cov[0][5] += v0*v5; cov[0][6] += v0*v6;
            cov[1][1] += v1*v1; cov[1][2] += v1*v2; cov[1][3] += v1*v3; cov[1][4] += v1*v4; cov[1][5] += v1*v5; cov[1][6] += v1*v6;
            cov[2][2] += v2*v2; cov[2][3] += v2*v3; cov[2][4] += v2*v4; cov[2][5] += v2*v5; cov[2][6] += v2*v6;
            cov[3][3] += v3*v3; cov[3][4] += v3*v4; cov[3][5] += v3*v5; cov[3][6] += v3*v6;
            cov[4][4] += v4*v4; cov[4][5] += v4*v5; cov[4][6] += v4*v6;
            cov[5][5] += v5*v5; cov[5][6] += v5*v6;
            cov[6][6] += v6*v6;
            ++count;
        }
    } else {
        const float* pA[kH];
        const float* pD[kH];
        for (int a = 0; a < kH; ++a) {
            const int q = MaxRETable32::kHorizAcn[a];
            pA[a] = shAmb[q];
            pD[a] = shDir[q];
        }
        for (int i = 0; i < numSamples; i += 2) {
            const float v0 = pA[0][i] + pD[0][i], v1 = pA[1][i] + pD[1][i], v2 = pA[2][i] + pD[2][i];
            const float v3 = pA[3][i] + pD[3][i], v4 = pA[4][i] + pD[4][i], v5 = pA[5][i] + pD[5][i];
            const float v6 = pA[6][i] + pD[6][i];
            cov[0][0] += v0*v0; cov[0][1] += v0*v1; cov[0][2] += v0*v2; cov[0][3] += v0*v3; cov[0][4] += v0*v4; cov[0][5] += v0*v5; cov[0][6] += v0*v6;
            cov[1][1] += v1*v1; cov[1][2] += v1*v2; cov[1][3] += v1*v3; cov[1][4] += v1*v4; cov[1][5] += v1*v5; cov[1][6] += v1*v6;
            cov[2][2] += v2*v2; cov[2][3] += v2*v3; cov[2][4] += v2*v4; cov[2][5] += v2*v5; cov[2][6] += v2*v6;
            cov[3][3] += v3*v3; cov[3][4] += v3*v4; cov[3][5] += v3*v5; cov[3][6] += v3*v6;
            cov[4][4] += v4*v4; cov[4][5] += v4*v5; cov[4][6] += v4*v6;
            cov[5][5] += v5*v5; cov[5][6] += v5*v6;
            cov[6][6] += v6*v6;
            ++count;
        }
    }
    const float invN = (count > 0) ? (1.0f / static_cast<float>(count)) : 0.0f;
    for (int a = 0; a < kH; ++a) {
        cov[a][a] *= invN;
        for (int b = a + 1; b < kH; ++b) {
            cov[a][b] *= invN;
            cov[b][a] = cov[a][b];
        }
    }
    for (int s = 0; s < kRadarSectors; ++s) {
        const float* ws = tbl.w[s];
        float pwr = 0.0f;
        for (int a = 0; a < kH; ++a) {
            float row = 0.0f;
            for (int b = 0; b < kH; ++b) row += cov[a][b] * ws[b];
            pwr += ws[a] * row;
        }
        outRms[s] = std::sqrt(std::max(pwr, 0.0f));
    }
}

void WideStage3OAUpmixer::computeSH3MaxRELobe(const float sh[kNumSH],
                                              float outLobe[kRadarSectors]) noexcept {
    const auto& tbl = maxRETable();
    constexpr int kH = MaxRETable32::kH;
    float h[kH];
    for (int a = 0; a < kH; ++a) h[a] = sh[MaxRETable32::kHorizAcn[a]];
    for (int s = 0; s < kRadarSectors; ++s) {
        double acc = 0.0;
        for (int a = 0; a < kH; ++a) acc += double(tbl.w[s][a]) * h[a];
        outLobe[s] = static_cast<float>(std::abs(acc));
    }
}

void WideStage3OAUpmixer::prepare(double sampleRate, LatencyMode mode, int maxBlockSize) {
    sampleRate_ = sampleRate;
    latencyMode_ = mode;
    maxBlockSize_ = std::max(64, maxBlockSize);

    const int srMult = (sampleRate > 128000.0) ? 4 : ((sampleRate > 64000.0) ? 2 : 1);
    switch (mode) {
        case LatencyMode::VideoLowLatency:
            anaSize_ = 512 * srMult;
            hopSize_ = 64 * srMult;   // 8x OLA, 9.33 ms @ 48k / 96k
            break;
        case LatencyMode::MusicHighRes:
            anaSize_ = 2048 * srMult;
            hopSize_ = 128 * srMult;  // 16x OLA, 40.0 ms @ 48k / 96k
            break;
        case LatencyMode::MusicBalanced:
        default:
            anaSize_ = 1024 * srMult;
            hopSize_ = 64 * srMult;   // 16x OLA, 20.0 ms @ 48k / 96k
            break;
    }
    while (hopSize_ > maxBlockSize_ && hopSize_ > 32) {
        hopSize_ >>= 1;
    }
    fftSize_ = 2 * anaSize_;          // 2x zero-padding -> exact linear convolution
    algoLatency_ = anaSize_ - hopSize_;

    fft_.prepare(fftSize_);
    buildWindows();

    const double hopSec = static_cast<double>(hopSize_) / sampleRate_;
    covAlpha_      = static_cast<float>(1.0 - std::exp(-hopSec / 0.050)); // 50 ms per-bin covariance EMA (low-variance Wiener projection & MSC_+)
    gainAlpha_     = static_cast<float>(1.0 - std::exp(-hopSec / 0.003)); // 3 ms real-gain EMA
    wideAlpha_     = static_cast<float>(1.0 - std::exp(-hopSec / 0.150)); // 150 ms wideband Ambience equal-loudness EMA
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
    covLL_.assign(nBins, 0.0f);
    covRR_.assign(nBins, 0.0f);
    covLRRe_.assign(nBins, 0.0f);
    gainSm_.assign(nBins, Gain7{});
    binInited_.assign(nBins, 0);

    roomAutoSideDeg_[0] = 58.0f;
    roomAutoSideDeg_[1] = 58.0f;
    roomAutoSideDeg_[2] = 61.0f;

    rearAirShape_.assign(nBins, 0.0f);
    const double binHz = sampleRate_ / static_cast<double>(fftSize_);
    for (size_t k = 0; k < nBins; ++k) {
        const double f = static_cast<double>(k) * binHz;
        rearAirShape_[k] = smoothstep01((static_cast<float>(f) - 3500.0f) / 3500.0f);
    }

    reset();
}

void WideStage3OAUpmixer::setRoomCalibrations(const Obr3OAPool& pool) {
    for (int r = 0; r < 3; ++r) {
        const RoomHrirCal& cal = pool.roomCal(static_cast<RoomProfile>(r));
        roomAutoSideDeg_[r] = std::clamp(cal.autoSideDeg, 50.0f, 80.0f);
    }
    arcGeom_.valid = false;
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
    std::fill(gainSm_.begin(), gainSm_.end(), Gain7{});
    std::fill(binInited_.begin(), binInited_.end(), static_cast<uint8_t>(0));

    arcGeom_ = ArcGeometry{};
    lastUseRear_ = false;
    wideRefE_ = wideFgE_ = wideLinE_ = wideQuadE_ = 0.0f;
    ambEqGainSm_ = 1.0f;
    wideInited_ = false;
    lastRenderMode_ = -1;
    tdWeightsInited_ = false;
    std::memset(curSh_, 0, sizeof(curSh_));
    std::memset(curSpk7_, 0, sizeof(curSpk7_));
    curVocDirMix_ = 0.0f;
    curDiffAmbSend_ = 1.0f;
    std::fill(std::begin(radarSmooth_), std::end(radarSmooth_), 0.0f);
}

void WideStage3OAUpmixer::updateArcGeometry(const SpatialParams& params, bool applyObrEq, bool is71Mode) noexcept {
    const float st = std::clamp(params.stretchMaxDeg, 30.0f, 135.0f);
    const float ht = std::clamp(params.heightAmount, 0.0f, 1.0f);
    const float lk = std::clamp(params.leakCenter, 0.0f, 1.5f);
    const int rIdx = std::clamp(static_cast<int>(params.roomProfile), 0, 2);

    if (arcGeom_.valid &&
        arcGeom_.keyStretch == st &&
        arcGeom_.keyHeight == ht &&
        arcGeom_.keyLeak == lk &&
        arcGeom_.keyRoom == rIdx &&
        arcGeom_.keyApplyObrEq == applyObrEq &&
        arcGeom_.keyIs71Mode == is71Mode) {
        return;
    }

    arcGeom_.valid = true;
    arcGeom_.keyStretch = st;
    arcGeom_.keyHeight = ht;
    arcGeom_.keyLeak = lk;
    arcGeom_.keyRoom = rIdx;
    arcGeom_.keyApplyObrEq = applyObrEq;
    arcGeom_.keyIs71Mode = is71Mode;

    // Continuous 3-anchor geometry (zero magic constants, zero 90-deg collapse):
    //   Headphones   (applyObrEq=true) : 30 -> (30,30,30), 90 -> (30,58,58), 135 -> (58,90,135) [bit-exact Best23-Max!]
    //   Home Theater (applyObrEq=false): 30 -> (30,30,30), 90 -> (30,90,90), 135 -> (30,90,135) [true ITU 5.1/7.1!]
    const float autoSide = roomAutoSideDeg_[rIdx];
    const float tFront = std::clamp((st - 30.0f) / 60.0f, 0.0f, 1.0f);
    const float tRear  = std::clamp((st - 90.0f) / 45.0f, 0.0f, 1.0f);
    arcGeom_.tFront = tFront;
    arcGeom_.tRear  = tRear;

    if (applyObrEq) {
        arcGeom_.midSideDeg = 30.0f + tRear * (autoSide - 30.0f);
        arcGeom_.sideDeg    = 30.0f + tFront * (autoSide - 30.0f) + tRear * (90.0f - autoSide);
        arcGeom_.rearDeg    = arcGeom_.sideDeg + tRear * 45.0f;
    } else {
        arcGeom_.midSideDeg = 30.0f;
        arcGeom_.sideDeg    = std::min(st, 90.0f);
        arcGeom_.rearDeg    = std::max(st, arcGeom_.sideDeg);
    }

    float cG = 1.0f, sG = 0.0f;
    computeCenterBloomWeights(lk, cG, sG, arcGeom_.sh[0]);

    if (!is71Mode) {
        const float elRad  = applyObrEq ? (12.0f * ht * kDeg2Rad) : 0.0f;
        const float mRad   = arcGeom_.midSideDeg * kDeg2Rad;
        const float sRad   = arcGeom_.sideDeg * kDeg2Rad;
        const float rRad   = arcGeom_.rearDeg * kDeg2Rad;

        computeHorizontalSH3( mRad, arcGeom_.sh[1]);
        computeHorizontalSH3(-mRad, arcGeom_.sh[2]);
        computeHorizontalSH3( sRad, arcGeom_.sh[3]);
        computeHorizontalSH3(-sRad, arcGeom_.sh[4]);
        computeFullSH3( rRad, elRad, arcGeom_.sh[5]);
        computeFullSH3(-rRad, elRad, arcGeom_.sh[6]);
    } else {
        // Discrete 7.1 speaker slots: 0=FL(+30), 1=FR(-30), 2=C(0), 3=RL(+135), 4=RR(-135), 5=SL(+90), 6=SR(-90)
        std::memset(arcGeom_.spk7, 0, sizeof(arcGeom_.spk7));
        arcGeom_.spk7[0][2] = cG;
        arcGeom_.spk7[0][0] = sG;
        arcGeom_.spk7[0][1] = sG;

        float gFM, gSM, gRM, gFS, gSS, gRS, gFR, gSR, gRR;
        computeVbap3OA71Left(arcGeom_.midSideDeg, gFM, gSM, gRM, arcGeom_.sh[1]);
        computeVbap3OA71Left(arcGeom_.sideDeg,    gFS, gSS, gRS, arcGeom_.sh[3]);
        computeVbap3OA71Left(arcGeom_.rearDeg,    gFR, gSR, gRR, arcGeom_.sh[5]);
        mirrorAzimuthSH3(arcGeom_.sh[1], arcGeom_.sh[2]);
        mirrorAzimuthSH3(arcGeom_.sh[3], arcGeom_.sh[4]);
        mirrorAzimuthSH3(arcGeom_.sh[5], arcGeom_.sh[6]);

        arcGeom_.spk7[1][0] = gFM; arcGeom_.spk7[1][5] = gSM; arcGeom_.spk7[1][3] = gRM;
        arcGeom_.spk7[2][1] = gFM; arcGeom_.spk7[2][6] = gSM; arcGeom_.spk7[2][4] = gRM;
        arcGeom_.spk7[3][0] = gFS; arcGeom_.spk7[3][5] = gSS; arcGeom_.spk7[3][3] = gRS;
        arcGeom_.spk7[4][1] = gFS; arcGeom_.spk7[4][6] = gSS; arcGeom_.spk7[4][4] = gRS;
        arcGeom_.spk7[5][0] = gFR; arcGeom_.spk7[5][5] = gSR; arcGeom_.spk7[5][3] = gRR;
        arcGeom_.spk7[6][1] = gFR; arcGeom_.spk7[6][6] = gSR; arcGeom_.spk7[6][4] = gRR;
    }

    // Exact full-3D 7x7 SN3D acoustic-power Gram matrix (covers elevation, leakCenter, and 7.1 VBAP!)
    for (int i = 0; i < kNumStreams; ++i) {
        arcGeom_.sn3dGram[i][i] = shSn3dInnerProduct(arcGeom_.sh[i], arcGeom_.sh[i]);
        for (int j = i + 1; j < kNumStreams; ++j) {
            const float d = shSn3dInnerProduct(arcGeom_.sh[i], arcGeom_.sh[j]);
            arcGeom_.sn3dGram[i][j] = d;
            arcGeom_.sn3dGram[j][i] = d;
        }
    }
}

void WideStage3OAUpmixer::processFrame(const SpatialParams& params, bool applyObrEq) noexcept {
    const int nA = anaSize_;
    const int nF = fftSize_;
    const int halfN = nF / 2;
    const int nBins = halfN + 1;

    // 1. 2x Zero-padded symmetric Hann forward FFT
    for (int i = 0; i < nA; ++i) tmpTime_[static_cast<size_t>(i)] = inRingL_[static_cast<size_t>(i)] * winAna_[static_cast<size_t>(i)];
    std::memset(tmpTime_.data() + nA, 0, sizeof(float) * static_cast<size_t>(nF - nA));
    fft_.forward(tmpTime_.data(), specL_.data());

    for (int i = 0; i < nA; ++i) tmpTime_[static_cast<size_t>(i)] = inRingR_[static_cast<size_t>(i)] * winAna_[static_cast<size_t>(i)];
    std::memset(tmpTime_.data() + nA, 0, sizeof(float) * static_cast<size_t>(nF - nA));
    fft_.forward(tmpTime_.data(), specR_.data());

    const ArcGeometry& G = arcGeom_;
    const float tFront = G.tFront;
    const float tRear  = G.tRear;
    const bool useRear = (tRear > 1e-6f);

    // Clear stale OLA tail cleanly if rear arc transitions from active -> off
    if (lastUseRear_ && !useRear) {
        std::fill(ola_[5].begin(), ola_[5].end(), 0.0f);
        std::fill(ola_[6].begin(), ola_[6].end(), 0.0f);
        std::fill(fifo_[5].begin(), fifo_[5].end(), 0.0f);
        std::fill(fifo_[6].begin(), fifo_[6].end(), 0.0f);
    }
    lastUseRear_ = useRear;

    const float amb = std::clamp(params.ambienceAmount, 0.0f, 1.5f);
    const bool ambActive = (std::abs(amb - 1.0f) > 1e-4f);
    // 0% -> 0.50 (-6 dB), 100% -> 1.00 (0 dB), 150% -> 1.2589 (+2 dB)
    const float ambRaw = ambActive
        ? ((amb <= 1.0f) ? (0.50f + 0.50f * amb) : (1.0f + 0.51785f * (amb - 1.0f)))
        : 1.0f;
    const float peelExp = 1.0f + 2.0f * std::clamp(params.stretchCurve, 0.40f, 1.50f);
    const bool defaultQuadPeel = (std::abs(peelExp - 2.0f) < 1e-4f);

    const float rearAirDb = std::clamp(params.rearAirDb, 0.0f, 1.5f);
    const bool hasRearAir = rearAirDb > 1e-3f;
    const float rearAirScale = hasRearAir ? (std::pow(10.0f, rearAirDb * 0.05f) - 1.0f) : 0.0f;

    const float aCov  = covAlpha_;
    const float aGain = gainAlpha_;
    const float dirLiftSpan = applyObrEq ? (tFront * (kDirLiftGain - 1.0f)) : 0.0f;

    float frameRefE  = 0.0f;
    float frameFgE   = 0.0f;
    float frameLinE  = 0.0f;
    float frameQuadE = 0.0f;

    // 2. Per-bin phase-intact decomposition + exact 7x7 SN3D Gram normalization + 3 ms EMA
    for (int k = 0; k < nBins; ++k) {
        const size_t ku = static_cast<size_t>(k);
        float lRe, lIm, rRe, rIm;
        if (k == 0) {
            lRe = specL_[0]; lIm = 0.0f; rRe = specR_[0]; rIm = 0.0f;
        } else if (k == halfN) {
            lRe = specL_[1]; lIm = 0.0f; rRe = specR_[1]; rIm = 0.0f;
        } else {
            lRe = specL_[static_cast<size_t>(2 * k)];
            lIm = specL_[static_cast<size_t>(2 * k + 1)];
            rRe = specR_[static_cast<size_t>(2 * k)];
            rIm = specR_[static_cast<size_t>(2 * k + 1)];
        }

        const float pL2 = lRe * lRe + lIm * lIm;
        const float pR2 = rRe * rRe + rIm * rIm;
        const float pIn = pL2 + pR2;

        if (pIn > 1e-24f) {
            const float reLR = lRe * rRe + lIm * rIm;

            // (a) Single 50 ms per-bin covariance EMA (active bins only, zero ERB smearing!)
            //     -> MSC_+ (coherence), uBar (balance), and Gram-Schmidt/Wiener projection betaL, betaR
            if (!binInited_[ku]) {
                covLL_[ku]   = pL2;
                covRR_[ku]   = pR2;
                covLRRe_[ku] = reLR;
            } else {
                covLL_[ku]   += aCov * (pL2  - covLL_[ku]);
                covRR_[ku]   += aCov * (pR2  - covRR_[ku]);
                covLRRe_[ku] += aCov * (reLR - covLRRe_[ku]);
            }
            const float sLL = std::max(0.0f, covLL_[ku]);
            const float sRR = std::max(0.0f, covRR_[ku]);
            const float sLRPos = std::max(0.0f, covLRRe_[ku]);
            const float mscPos = std::clamp((sLRPos * sLRPos) / (sLL * sRR + 1e-24f), 0.0f, 1.0f);
            const float uBar   = std::abs(sLL - sRR) / (sLL + sRR + 1e-24f);
            const float uBar2  = uBar * uBar;
            const float betaL  = std::clamp(sLRPos / (sRR + 1e-24f), 0.0f, 1.0f);
            const float betaR  = std::clamp(sLRPos / (sLL + 1e-24f), 0.0f, 1.0f);

            // (b) Anti-phase-guarded center extraction C_0 = a0 * (L + R) & residuals
            const float mL = std::sqrt(pL2);
            const float mR = std::sqrt(pR2);
            const float cosP = (mL * mR > 1e-18f) ? std::clamp(reLR / (mL * mR), 0.0f, 1.0f) : 0.0f;
            const float gPhi = 1.0f - (1.0f - cosP) * (1.0f - cosP);

            const float sumRe = lRe + rRe;
            const float sumIm = lIm + rIm;
            const float mSum = fastMag(sumRe, sumIm);
            const float cMag0 = std::min(mL, mR) * gPhi;
            const float a0   = (mSum > 1e-18f) ? (cMag0 / mSum) : 0.0f;
            const float cRe0 = sumRe * a0;
            const float cIm0 = sumIm * a0;

            const float mLres = fastMag(lRe - cRe0, lIm - cIm0);
            const float mRres = fastMag(rRe - cRe0, rIm - cIm0);

            // (c) Rear-arc-gated zero-magic-number quadratic center peeling (100% unthrottled at 135 deg!):
            //     - 30..90 deg front-screen movie pan (tRear=0): faithful geometric panning 0 -> 30 -> 58 deg
            //     - 135 deg music surround (tRear=1): exact delta^2 / c0 (bit-exact champion Best23-Max!)
            const float deltaL = std::max(0.0f, mLres - mRres);
            const float deltaR = std::max(0.0f, mRres - mLres);
            auto evalStrip = [&](float delta) noexcept -> float {
                if (cMag0 <= 1e-18f || delta <= 1e-18f || tRear <= 1e-12f) return 0.0f;
                if (delta >= cMag0) return cMag0 * tRear;
                const float r = delta / cMag0;
                const float rp = defaultQuadPeel ? (r * r) : fastPow01(r, peelExp);
                return cMag0 * rp * tRear;
            };
            const float stripL = evalStrip(deltaL);
            const float stripR = evalStrip(deltaR);
            const float cMag = std::max(0.0f, cMag0 - stripL - stripR);

            // (d) Exact Pythagorean 3-anchor continuous allocation (d1^2 + d3^2 + d5^2 == delta^2):
            //     - Symmetric diffuse mDiff stays strictly on pure L & R (zero cross-bleed!).
            //     - Unilateral excess (strip + delta) rides the Gram-Schmidt/Wiener orthogonal basis
            //       L_perp = L - betaL*R, R_perp = R - betaR*L (100% bit-exact to pure L/R on mono,
            //       single panned instruments, diffuse noise, and anti-phase; orthogonally cancels
            //       centered vocal/dialogue out of lateral/rear streams during dual-source overlap!).
            const float mDiff = std::min(mLres, mRres);
            const float totAmp = cMag0 + mLres + mRres + 1e-18f;
            const float dL = std::clamp(deltaL / totAmp, 0.0f, 1.0f);
            const float dR = std::clamp(deltaR / totAmp, 0.0f, 1.0f);

            const float mDiffSide = mDiff * kInvSqrt2;
            const float dL2 = dL * dL;
            const float dR2 = dR * dR;
            float dRemL = deltaL, d5L = 0.0f;
            float dRemR = deltaR, d6R = 0.0f;
            if (useRear) {
                const float aRearL = kHalfPi * (dL2 * tRear);
                const float aRearR = kHalfPi * (dR2 * tRear);
                dRemL = deltaL * fastCosHalfPi(aRearL);
                d5L   = deltaL * fastSinHalfPi(aRearL);
                dRemR = deltaR * fastCosHalfPi(aRearR);
                d6R   = deltaR * fastSinHalfPi(aRearR);
            }
            float d1L = 0.0f, d3L = dRemL;
            float d2R = 0.0f, d4R = dRemR;
            if (tRear < 0.9999f) {
                const float aFrontL = kHalfPi * (tRear + (1.0f - tRear) * dL2);
                const float aFrontR = kHalfPi * (tRear + (1.0f - tRear) * dR2);
                d1L = dRemL * fastCosHalfPi(aFrontL);
                d3L = dRemL * fastSinHalfPi(aFrontL);
                d2R = dRemR * fastCosHalfPi(aFrontR);
                d4R = dRemR * fastSinHalfPi(aFrontR);
            }

            const float g0 = (mSum > 1e-12f) ? (cMag / mSum) : 0.0f;
            const float invML = (mL > 1e-12f) ? (1.0f / mL) : 0.0f;
            const float invMR = (mR > 1e-12f) ? (1.0f / mR) : 0.0f;

            const float mLp = fastMag(lRe - betaL * rRe, lIm - betaL * rIm);
            const float mRp = fastMag(rRe - betaR * lRe, rIm - betaR * lIm);
            const float bL  = (mLp > 0.05f * mL) ? betaL : 0.0f;
            const float bR  = (mRp > 0.05f * mR) ? betaR : 0.0f;
            const float invLp = (bL > 0.0f) ? (1.0f / mLp) : invML;
            const float invRp = (bR > 0.0f) ? (1.0f / mRp) : invMR;

            const float k1L = (stripL + d1L) * invLp;
            const float k3L = d3L * invLp;
            const float k5L = d5L * invLp;
            const float k2R = (stripR + d2R) * invRp;
            const float k4R = d4R * invRp;
            const float k6R = d6R * invRp;

            const float g1L = mDiffSide * invML + k1L;
            const float g1R = -k1L * bL;
            const float g2R = mDiffSide * invMR + k2R;
            const float g2L = -k2R * bR;
            const float g3L = mDiffSide * invML + k3L;
            const float g3R = -k3L * bL;
            const float g4R = mDiffSide * invMR + k4R;
            const float g4L = -k4R * bR;
            const float g5L = k5L;
            const float g5R = -k5L * bL;
            const float g6R = k6R;
            const float g6L = -k6R * bR;

            // (e) Exact full-3D 7x7 SN3D Gram power conservation + anti-phase dipole guard max(0, reLR)
            const float wL[kNumStreams] = { g0, g1L, g2L, g3L, g4L, g5L, g6L };
            const float wR[kNumStreams] = { g0, g1R, g2R, g3R, g4R, g5R, g6R };
            float qLL = 0.0f, qRR = 0.0f, qLR = 0.0f;
            const int nAct = useRear ? 7 : 5;
            for (int a = 0; a < nAct; ++a) {
                const float waL = wL[a], waR = wR[a];
                const float* row = G.sn3dGram[a];
                qLL += waL * waL * row[a];
                qRR += waR * waR * row[a];
                qLR += waL * waR * row[a];
                for (int b = a + 1; b < nAct; ++b) {
                    const float gab = row[b];
                    qLL += 2.0f * waL * wL[b] * gab;
                    qRR += 2.0f * waR * wR[b] * gab;
                    qLR += (waL * wR[b] + waR * wL[b]) * gab;
                }
            }
            const float pOut = qLL * pL2 + qRR * pR2 + 2.0f * qLR * std::max(0.0f, reLR);
            const float gN   = (pOut > 1e-24f) ? std::clamp(std::sqrt(pIn / pOut), 0.35f, 2.0f) : 1.0f;

            // (f) Orthogonal user controls applied outside gN:
            //     - Directional +2 dB separation lift on linear u (headphones 90..135 deg; 1.0 on HT & 30 deg)
            //     - Ambience slider on diffuse share (1 - uBar^2) + incoherent center leakage (1 - MSC_+)(1 - uBar^2)
            //     - Optional >3.5 kHz rear air shelf
            const float uDir    = std::max(dL, dR);
            const float dirLift = 1.0f + uDir * dirLiftSpan;
            const float wSide   = 1.0f - uBar2;
            const float fBg     = (1.0f - mscPos) * wSide;
            const float ambMul  = 1.0f + wSide * (ambRaw - 1.0f);
            const float cAmb    = 1.0f + fBg * (ambRaw - 1.0f);
            const float sideSc  = gN * dirLift * ambMul;
            const float rearSc  = hasRearAir ? (sideSc * (1.0f + rearAirScale * rearAirShape_[ku])) : sideSc;

            // Accumulate slider-independent wideband power moments (zero extra loop!):
            //   E_amb(d) = E_ref + 2*d*E_lin + d^2*E_quad, where d = ambRaw - 1.
            //   Foreground share fFg = 1 - fBg: 1.0 on mono & panned instruments, ~0 on pure diffuse noise.
            const float pC0   = std::min(pIn, (g0 * mSum * gN) * (g0 * mSum * gN));
            const float pS0   = (pIn - pC0) * (dirLift * dirLift);
            const float eRefK = pC0 + pS0;
            frameRefE  += eRefK;
            frameFgE   += eRefK * (1.0f - fBg);
            frameLinE  += pC0 * fBg + pS0 * wSide;
            frameQuadE += pC0 * (fBg * fBg) + pS0 * (wSide * wSide);

            Gain7 cur;
            cur.g[0] = g0 * gN * cAmb;
            cur.g[1] = g1L * sideSc;
            cur.g[2] = g2R * sideSc;
            cur.g[3] = g3L * sideSc;
            cur.g[4] = g4R * sideSc;
            cur.g[5] = g5L * rearSc;
            cur.g[6] = g6R * rearSc;
            cur.gCross[0] = g1R * sideSc;
            cur.gCross[1] = g2L * sideSc;
            cur.gCross[2] = g3R * sideSc;
            cur.gCross[3] = g4L * sideSc;
            cur.gCross[4] = g5R * rearSc;
            cur.gCross[5] = g6L * rearSc;

            // (g) 3 ms real-gain EMA (strictly inside active-bin guard -> exact unity impulse on cold start!)
            if (!binInited_[ku]) {
                gainSm_[ku] = cur;
                binInited_[ku] = 1;
            } else {
                Gain7& sm = gainSm_[ku];
                for (int s = 0; s < kNumStreams; ++s) {
                    sm.g[s] += aGain * (cur.g[s] - sm.g[s]);
                }
                for (int s = 0; s < 6; ++s) {
                    sm.gCross[s] += aGain * (cur.gCross[s] - sm.gCross[s]);
                }
            }
        }

        const Gain7& g = gainSm_[ku];
        if (k == 0) {
            const float s0 = lRe + rRe;
            specStream_[0][0] = g.g[0] * s0;
            specStream_[1][0] = g.g[1] * lRe + g.gCross[0] * rRe;
            specStream_[2][0] = g.gCross[1] * lRe + g.g[2] * rRe;
            specStream_[3][0] = g.g[3] * lRe + g.gCross[2] * rRe;
            specStream_[4][0] = g.gCross[3] * lRe + g.g[4] * rRe;
            if (useRear) {
                specStream_[5][0] = g.g[5] * lRe + g.gCross[4] * rRe;
                specStream_[6][0] = g.gCross[5] * lRe + g.g[6] * rRe;
            }
        } else if (k == halfN) {
            const float sN = lRe + rRe;
            specStream_[0][1] = g.g[0] * sN;
            specStream_[1][1] = g.g[1] * lRe + g.gCross[0] * rRe;
            specStream_[2][1] = g.gCross[1] * lRe + g.g[2] * rRe;
            specStream_[3][1] = g.g[3] * lRe + g.gCross[2] * rRe;
            specStream_[4][1] = g.gCross[3] * lRe + g.g[4] * rRe;
            if (useRear) {
                specStream_[5][1] = g.g[5] * lRe + g.gCross[4] * rRe;
                specStream_[6][1] = g.gCross[5] * lRe + g.g[6] * rRe;
            }
        } else {
            const size_t re = static_cast<size_t>(2 * k);
            const size_t im = re + 1;
            specStream_[0][re] = g.g[0] * (lRe + rRe);              specStream_[0][im] = g.g[0] * (lIm + rIm);
            specStream_[1][re] = g.g[1] * lRe + g.gCross[0] * rRe;  specStream_[1][im] = g.g[1] * lIm + g.gCross[0] * rIm;
            specStream_[2][re] = g.gCross[1] * lRe + g.g[2] * rRe;  specStream_[2][im] = g.gCross[1] * lIm + g.g[2] * rIm;
            specStream_[3][re] = g.g[3] * lRe + g.gCross[2] * rRe;  specStream_[3][im] = g.g[3] * lIm + g.gCross[2] * rIm;
            specStream_[4][re] = g.gCross[3] * lRe + g.g[4] * rRe;  specStream_[4][im] = g.gCross[3] * lIm + g.g[4] * rIm;
            if (useRear) {
                specStream_[5][re] = g.g[5] * lRe + g.gCross[4] * rRe; specStream_[5][im] = g.g[5] * lIm + g.gCross[4] * rIm;
                specStream_[6][re] = g.gCross[5] * lRe + g.g[6] * rRe; specStream_[6][im] = g.gCross[5] * lIm + g.g[6] * rIm;
            }
        }
    }

    // Foreground-gated wideband equal-loudness Ambience compensation (zero magic numbers):
    //   - Slider-independent signal moments -> instant, zero-dip/swell response during live slider drags!
    //   - At amb == 100%: strictly 1.000000 (bit-exact invariant!)
    //   - On music/speech (foreground share r_fg >= 50%): exact 0.0 dB wideband equal loudness!
    //   - On pure diffuse noise (r_fg -> 0): Hermite gate S(min(1, 2*r_fg)) -> 0, preserving full -5.3/+1.8 dB control!
    const bool wasWideInited = wideInited_;
    if (frameRefE > 1e-20f) {
        if (!wideInited_) {
            wideRefE_  = frameRefE;
            wideFgE_   = frameFgE;
            wideLinE_  = frameLinE;
            wideQuadE_ = frameQuadE;
            wideInited_ = true;
        } else {
            wideRefE_  += wideAlpha_ * (frameRefE  - wideRefE_);
            wideFgE_   += wideAlpha_ * (frameFgE   - wideFgE_);
            wideLinE_  += wideAlpha_ * (frameLinE  - wideLinE_);
            wideQuadE_ += wideAlpha_ * (frameQuadE - wideQuadE_);
        }
    }
    float tgtEqGain = 1.0f;
    if (ambActive && wideInited_ && wideRefE_ > 1e-20f) {
        const float dAmb = ambRaw - 1.0f;
        const float estAmbE = std::max(1e-24f, wideRefE_ + 2.0f * dAmb * wideLinE_ + dAmb * dAmb * wideQuadE_);
        const float rFg = std::clamp(wideFgE_ / (wideRefE_ + 1e-24f), 0.0f, 1.0f);
        const float fgGate = smoothstep01(2.0f * rFg);
        if (fgGate > 1e-5f) {
            const float ratio = std::clamp(wideRefE_ / estAmbE, 0.25f, 4.0f);
            tgtEqGain = std::pow(ratio, 0.5f * fgGate);
        }
    }
    // 3 ms EMA in exact lockstep with gainSm_ (bit-exact 1.0 when settled at amb == 100%!)
    if (!ambActive && std::abs(ambEqGainSm_ - 1.0f) < 1e-6f) {
        ambEqGainSm_ = 1.0f;
    } else if (!wasWideInited && wideInited_) {
        ambEqGainSm_ = tgtEqGain;
    } else {
        ambEqGainSm_ += aGain * (tgtEqGain - ambEqGainSm_);
    }
    const bool applyEqScale = (ambEqGainSm_ != 1.0f);

    // 3. Inverse FFTs + Zero-Padded Symmetric COLA OLA (skip Streams 5/6 cleanly when st <= 90 deg!)
    const int remain = nA - hopSize_;
    const int nActive = useRear ? kNumStreams : 5;
    for (int s = 0; s < nActive; ++s) {
        fft_.inverse(specStream_[s].data(), tmpTime_.data());
        float* olaPtr = ola_[s].data();
        if (applyEqScale) {
            const float gEq = ambEqGainSm_;
            for (int m = 0; m < nA; ++m) {
                olaPtr[m] += tmpTime_[static_cast<size_t>(m)] * (winSyn_[static_cast<size_t>(m)] * gEq);
            }
        } else {
            for (int m = 0; m < nA; ++m) {
                olaPtr[m] += tmpTime_[static_cast<size_t>(m)] * winSyn_[static_cast<size_t>(m)];
            }
        }
        std::memcpy(fifo_[s].data() + outAvail_, olaPtr, sizeof(float) * static_cast<size_t>(hopSize_));
        if (remain > 0) {
            std::memmove(olaPtr, olaPtr + hopSize_, sizeof(float) * static_cast<size_t>(remain));
        }
        std::memset(olaPtr + remain, 0, sizeof(float) * static_cast<size_t>(hopSize_));
    }
    if (!useRear) {
        std::memset(fifo_[5].data() + outAvail_, 0, sizeof(float) * static_cast<size_t>(hopSize_));
        std::memset(fifo_[6].data() + outAvail_, 0, sizeof(float) * static_cast<size_t>(hopSize_));
    }
    outAvail_ += hopSize_;
}

void WideStage3OAUpmixer::runStftHops(const float* inL, const float* inR, int numSamples,
                                      const SpatialParams& params, bool applyObrEq, bool is71Mode) noexcept {
    updateArcGeometry(params, applyObrEq, is71Mode);
    int inPos = 0;
    while (inPos < numSamples) {
        const int toCopy = std::min(numSamples - inPos, hopSize_ - inFill_);
        const int writeStart = (anaSize_ - hopSize_) + inFill_;
        std::memcpy(inRingL_.data() + writeStart, inL + inPos, sizeof(float) * static_cast<size_t>(toCopy));
        std::memcpy(inRingR_.data() + writeStart, inR + inPos, sizeof(float) * static_cast<size_t>(toCopy));
        inFill_ += toCopy;
        inPos += toCopy;

        if (inFill_ >= hopSize_) {
            processFrame(params, applyObrEq);
            const int keep = anaSize_ - hopSize_;
            std::memmove(inRingL_.data(), inRingL_.data() + hopSize_, sizeof(float) * static_cast<size_t>(keep));
            std::memmove(inRingR_.data(), inRingR_.data() + hopSize_, sizeof(float) * static_cast<size_t>(keep));
            inFill_ = 0;
        }
    }
}

void WideStage3OAUpmixer::processChunk3OA(const float* inL, const float* inR,
                                          float* const* outAmbientSH, float* const* outDirectSH,
                                          int numSamples, const SpatialParams& params,
                                          bool applyObrEq) noexcept {
    runStftHops(inL, inR, numSamples, params, applyObrEq, /*is71Mode=*/false);

    for (int q = 0; q < kNumSH; ++q) {
        std::memset(outAmbientSH[q], 0, sizeof(float) * static_cast<size_t>(numSamples));
        std::memset(outDirectSH[q],  0, sizeof(float) * static_cast<size_t>(numSamples));
    }

    const int emit = std::min(numSamples, outAvail_);
    if (emit > 0) {
        const auto& tgtSh = arcGeom_.sh;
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

        // True continuous 32-sector 2D horizontal 3OA max-rE polar soundfield radar!
        const bool hasDirOut = (curVocDirMix_ > 1e-5f || curDiffAmbSend_ < 0.99999f || maxDiff >= 1e-5f);
        float blockRadar[kRadarSectors];
        computeHorizontalMaxRERadar(outAmbientSH, outDirectSH, hasDirOut, emit, blockRadar);
        const float tauRatio = static_cast<float>(emit) / std::max(1.0f, static_cast<float>(sampleRate_ * 0.015));
        const float aR = tauRatio / (1.0f + tauRatio);
        for (int s = 0; s < kRadarSectors; ++s) {
            radarSmooth_[s] += aR * (blockRadar[s] - radarSmooth_[s]);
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
    runStftHops(inL, inR, numSamples, params, applyObrEq, /*is71Mode=*/true);

    for (int c = 0; c < 8; ++c) {
        std::memset(outWin8[c], 0, sizeof(float) * static_cast<size_t>(numSamples));
    }

    const int emit = std::min(numSamples, outAvail_);
    if (emit > 0) {
        const auto& tgtSpk7 = arcGeom_.spk7;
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

        // Exact discrete 7.1 speaker RMS radar (aligned to C=0, FL=3, FR=29, RL=12, RR=20, SL=8, SR=24)
        static constexpr int kWinSec[7] = { 3, 29, 0, 12, 20, 8, 24 };
        float blockRad[kRadarSectors] = {};
        for (int c = 0; c < 7; ++c) {
            double acc = 0.0;
            const float* src = outWin8[kDstSlot[c]];
            for (int i = 0; i < emit; ++i) acc += static_cast<double>(src[i]) * src[i];
            blockRad[kWinSec[c]] = static_cast<float>(std::sqrt(acc / static_cast<double>(emit)));
        }
        const float tauRatio = static_cast<float>(emit) / std::max(1.0f, static_cast<float>(sampleRate_ * 0.015));
        const float aR = tauRatio / (1.0f + tauRatio);
        for (int s = 0; s < kRadarSectors; ++s) {
            radarSmooth_[s] += aR * (blockRad[s] - radarSmooth_[s]);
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
                                  float* radarOut,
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

    if (radarOut) {
        std::memcpy(radarOut, radarSmooth_, sizeof(float) * kRadarSectors);
    }
}

void WideStage3OAUpmixer::processToWin71(const float* inL, const float* inR,
                                         float* const* outWin8, int numSamples,
                                         const SpatialParams& params,
                                         float* radarOut,
                                         bool applyObrEq) noexcept {
    if (lastRenderMode_ == 0) reset();
    lastRenderMode_ = 1;

    for (int off = 0; off < numSamples; off += maxBlockSize_) {
        const int nChunk = std::min(maxBlockSize_, numSamples - off);
        float* winPtrs[8];
        for (int c = 0; c < 8; ++c) winPtrs[c] = outWin8[c] + off;
        processChunk71(inL + off, inR + off, winPtrs, nChunk, params, applyObrEq);
    }

    if (radarOut) {
        std::memcpy(radarOut, radarSmooth_, sizeof(float) * kRadarSectors);
    }
}

}  // namespace spatial
