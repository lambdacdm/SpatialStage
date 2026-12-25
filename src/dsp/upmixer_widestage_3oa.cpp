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
constexpr float kSqrt2      = 1.41421356237309504880f;
constexpr float kSqrt3Over2 = 0.86602540378443864676f;  // sqrt(3)/2
constexpr float kSqrt5Over8 = 0.79056941504209483300f;  // sqrt(5/8)
constexpr float kSqrt3Over8 = 0.61237243569579452455f;  // sqrt(3/8)
constexpr float kHalfSqrt15 = 1.93649167310370844259f;  // 0.5 * sqrt(15)

inline float smoothstep01(float x) noexcept {
    const float t = std::clamp(x, 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

// Inline branchless minimax approximations (zero CRT DLL calls on RT audio thread):
//   - fastAtan01:    endpoint-exact odd deg-11 on [0, 1], max err 1.88e-6 rad, (4/pi)*fastAtan01(1)==1.0f
//   - fastCosHalfPi: exact cos(0)=1, max err 1.9e-7 on [0, pi/2]
//   - fastSinHalfPi: exact sin(0)=0, max err 4.7e-6 on [0, pi/2]
//   - fastPow01:     exact IEEE-754 u^p for u in [0, 1], p in [1.0, 3.0] (<6.5e-6 err)
inline float fastAtan01(float x) noexcept {
    const float u = x * x;
    return x * (0.99997566f + u * (-0.33258518f + u * (0.19329369f +
               u * (-0.11578197f + u * (0.05192349f - 0.01142753f * u)))));
}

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

inline int azToSector(float azRad) noexcept {
    float normAz = azRad / kTwoPi;
    if (normAz < 0.0f) normAz += 1.0f;
    return static_cast<int>(std::round(normAz * kRadarSectors)) & (kRadarSectors - 1);
}

// Exact 2D horizontal-circle Voronoi diffuse density on active arc [15 deg .. rlDeg + outerM]:
//  - Midpoint between C(0) and FL(30) is 15 deg -> FL cell = [15, (30+sl)/2] = 15 + 0.5*d2.
//  - Outer 15 deg Voronoi margin ramps smoothly with active arc (0 at 30 deg -> 15 deg at >=60 deg)
//    and transfers smoothly from SL to RL as the rear arc opens (d3: 0 -> 30 deg).
//  - Strictly C^0 continuous everywhere: 30 deg -> (100/0/0%), 90 deg HP -> (51/49/0%),
//    135 deg HP -> (24/38/38%), 135 deg HT -> (33/39/28%) — eliminates 3D sin(theta) FL starvation.
inline void computeHorizontalVoronoiDiffuseWeights(float slDeg, float rlDeg,
                                                   float& dFL, float& dSL, float& dRL) noexcept {
    const float d2 = std::max(0.0f, slDeg - 30.0f);
    const float d3 = std::max(0.0f, rlDeg - slDeg);
    const float outerM    = std::min(15.0f, 0.5f * (d2 + d3));
    const float rearShare = std::clamp(d3 * (1.0f / 30.0f), 0.0f, 1.0f);
    const float pF = 15.0f + 0.5f * d2;
    const float pS = 0.5f * (d2 + d3) + (1.0f - rearShare) * outerM;
    const float pR = 0.5f * d3 + rearShare * outerM;
    const float invTot = 1.0f / std::max(pF + pS + pR, 1e-12f);
    dFL = std::sqrt(pF * invTot);
    dSL = std::sqrt(pS * invTot);
    dRL = std::sqrt(pR * invTot);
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

// Unified 3-zone constant-power VBAP over {FL(30), SL(slDeg), RL(rlDeg)} — zero renderer branching!
inline void evalArcVbap(float theta, float slDeg, float rlDeg,
                        float invSlSpan, float invRlSpan,
                        float& vF, float& vS, float& vR) noexcept {
    if (rlDeg <= 30.01f) {
        vF = 1.0f; vS = 0.0f; vR = 0.0f;
        return;
    }
    if (theta <= slDeg || rlDeg <= slDeg + 0.01f) {
        const float a2 = kHalfPi * std::clamp((theta - 30.0f) * invSlSpan, 0.0f, 1.0f);
        vF = fastCosHalfPi(a2);
        vS = fastSinHalfPi(a2);
        vR = 0.0f;
    } else {
        const float a3 = kHalfPi * std::clamp((theta - slDeg) * invRlSpan, 0.0f, 1.0f);
        vF = 0.0f;
        vS = fastCosHalfPi(a3);
        vR = fastSinHalfPi(a3);
    }
}

// Exact SN3D 3OA acoustic-power inner product: (1 / c3) * sum_{q=0}^{15} a_q * b_q / (2*n_q + 1),
// where c3 = 1 + 1/3 + 1/5 + 1/7 = 176/105. Every unit plane wave satisfies <y, y>_SN3D == 1.0,
// while multi-anchor composite vectors avoid order-0 omnidirectional W inflation (+2.47 dB bloat).
constexpr double kSn3dInv2n1[16] = {
    1.0,
    1.0 / 3.0, 1.0 / 3.0, 1.0 / 3.0,
    1.0 / 5.0, 1.0 / 5.0, 1.0 / 5.0, 1.0 / 5.0, 1.0 / 5.0,
    1.0 / 7.0, 1.0 / 7.0, 1.0 / 7.0, 1.0 / 7.0, 1.0 / 7.0, 1.0 / 7.0, 1.0 / 7.0
};
constexpr double kSn3dNormC3 = 1.0 + 1.0 / 3.0 + 1.0 / 5.0 + 1.0 / 7.0;  // 176/105

inline double shSn3dInnerProduct(const float a[16], const float b[16]) noexcept {
    double acc = 0.0;
    for (int q = 0; q < 16; ++q) {
        acc += static_cast<double>(a[q]) * static_cast<double>(b[q]) * kSn3dInv2n1[q];
    }
    return acc / kSn3dNormC3;
}

// 3-speaker constant-power VBAP on left hemisphere {FL(30), SL(90), RL(135)} normalized to unit SN3D power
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
    const double pwr = shSn3dInnerProduct(outSH, outSH);
    const float norm = (pwr > 1e-12) ? static_cast<float>(1.0 / std::sqrt(pwr)) : 1.0f;
    gFL *= norm;
    gSL *= norm;
    gRL *= norm;
    for (int q = 0; q < 16; ++q) outSH[q] *= norm;
}

inline float shNormalizedDot(const float a[16], const float b[16]) noexcept {
    return std::clamp(static_cast<float>(shSn3dInnerProduct(a, b)), -1.0f, 1.0f);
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

void WideStage3OAUpmixer::computeCenterBloomWeights(float bloomK, float& outCG, float& outSG,
                                                    float outSH[kNumSH]) noexcept {
    float shC[kNumSH], shFL[kNumSH], shFR[kNumSH];
    computeHorizontalSH3(0.0f, shC);
    computeHorizontalSH3( 30.0f * kDeg2Rad, shFL);
    computeHorizontalSH3(-30.0f * kDeg2Rad, shFR);
    const float k = std::clamp(bloomK, 0.0f, 1.5f);
    float cG = 1.0f / std::sqrt(1.0f + 2.0f * k);
    float sG = std::sqrt(k) * cG;
    float tmpSH[kNumSH];
    for (int q = 0; q < kNumSH; ++q) {
        tmpSH[q] = cG * shC[q] + sG * (shFL[q] + shFR[q]);
    }
    const double pwr = shSn3dInnerProduct(tmpSH, tmpSH);
    const float norm = (pwr > 1e-12) ? static_cast<float>(1.0 / std::sqrt(pwr)) : 1.0f;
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

    // Accumulate 7x7 symmetric Gram covariance of horizontal ACN {0,1,3,4,8,9,15} (stride-2 float: 24kHz radar RMS)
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
            hopSize_ = 64 * srMult;   // 8x OLA, 9.33 ms @ 48k / 96k (-73 dB grit)
            break;
        case LatencyMode::MusicHighRes:
            anaSize_ = 2048 * srMult;
            hopSize_ = 128 * srMult;  // 16x OLA, 40.0 ms @ 48k / 96k
            break;
        case LatencyMode::MusicBalanced:
        default:
            anaSize_ = 1024 * srMult;
            hopSize_ = 64 * srMult;   // 16x OLA, 20.0 ms @ 48k / 96k (-100 dB grit)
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
    covAtkAlpha_   = static_cast<float>(1.0 - std::exp(-hopSec / 0.024));
    covRelAlpha_   = static_cast<float>(1.0 - std::exp(-hopSec / 0.065));
    matAlpha_      = static_cast<float>(1.0 - std::exp(-hopSec / 0.030));
    radarAlpha_    = static_cast<float>(1.0 - std::exp(-hopSec / 0.015));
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
    roomAutoSideDeg_[0] = 58.0f; roomAutoSideDeg_[1] = 58.0f; roomAutoSideDeg_[2] = 61.0f;
    roomAutoRearDeg_[0] = 120.0f; roomAutoRearDeg_[1] = 122.0f; roomAutoRearDeg_[2] = 120.0f;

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
        roomAutoSideDeg_[r] = std::clamp(cal.autoSideDeg, 50.0f, 80.0f);
        roomAutoRearDeg_[r] = std::clamp(cal.autoRearDeg, 105.0f, 135.0f);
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
    std::fill(smLL_.begin(), smLL_.end(), 0.0f);
    std::fill(smRR_.begin(), smRR_.end(), 0.0f);
    std::fill(smLRRe_.begin(), smLRRe_.end(), 0.0f);
    std::fill(matSm_.begin(), matSm_.end(), BinMat7{});
    std::fill(matInited_.begin(), matInited_.end(), static_cast<uint8_t>(0));

    arcGeom_.valid = false;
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
    const float cv = std::clamp(params.stretchCurve, 0.40f, 1.50f);
    const float ht = std::clamp(params.heightAmount, 0.0f, 1.0f);
    const float lk = std::clamp(params.leakCenter, 0.0f, 1.5f);
    const int rIdx = std::clamp(static_cast<int>(params.roomProfile), 0, 2);

    if (arcGeom_.valid &&
        arcGeom_.keyStretch == st &&
        arcGeom_.keyCurve == cv &&
        arcGeom_.keyHeight == ht &&
        arcGeom_.keyLeak == lk &&
        arcGeom_.keyRoom == rIdx &&
        arcGeom_.keyApplyObrEq == applyObrEq &&
        arcGeom_.keyIs71Mode == is71Mode) {
        return;
    }

    arcGeom_.valid = true;
    arcGeom_.keyStretch = st;
    arcGeom_.keyCurve = cv;
    arcGeom_.keyHeight = ht;
    arcGeom_.keyLeak = lk;
    arcGeom_.keyRoom = rIdx;
    arcGeom_.keyApplyObrEq = applyObrEq;
    arcGeom_.keyIs71Mode = is71Mode;

    // Layer-3 Physical Anchor Selection (ONLY boundary between Headphones & Home Theater!):
    //  - Headphones: auto-derived KU100 HRIR peaks (slOpt ~58-61 deg, rlOpt ~120-122 deg).
    //  - Home Theater: exact ITU-R BS.775 physical speaker angles (90 deg SL, 135 deg RL).
    //  Slider semantics: 30..90 deg expands FL(30) -> SL(slOpt); 90..135 deg continues SL -> RL(rlOpt).
    const float slOpt = applyObrEq ? roomAutoSideDeg_[rIdx] : 90.0f;
    const float rlOpt = applyObrEq ? roomAutoRearDeg_[rIdx] : 135.0f;
    const float tFront = std::clamp((st - 30.0f) / 60.0f, 0.0f, 1.0f);
    const float tRear  = std::clamp((st - 90.0f) / 45.0f, 0.0f, 1.0f);
    arcGeom_.slDeg = 30.0f + tFront * (slOpt - 30.0f);
    arcGeom_.rlDeg = arcGeom_.slDeg + tRear * (rlOpt - slOpt);
    arcGeom_.invSlSpan = (arcGeom_.slDeg > 30.01f) ? (1.0f / std::max(arcGeom_.slDeg - 30.0f, 1e-3f)) : 0.0f;
    arcGeom_.invRlSpan = (arcGeom_.rlDeg > arcGeom_.slDeg + 0.01f) ? (1.0f / std::max(arcGeom_.rlDeg - arcGeom_.slDeg, 1e-3f)) : 0.0f;

    computeHorizontalVoronoiDiffuseWeights(arcGeom_.slDeg, arcGeom_.rlDeg, arcGeom_.dFL, arcGeom_.dSL, arcGeom_.dRL);

    // Precompute exact 1D constant-power residual LUT parameterized by analytic q = sqrt(1 - w)
    // = sqrt(2*min(eLL,eRR)/eSum) in [0, 1]:
    //   uRes(1 - q^2) = (2/pi)*asin(1 - q^2) = 1 - (4/pi)*asin(q / sqrt(2)) (C^inf on [0, 1]!),
    //   thetaRes(q) = 30*uRes + (rlDeg - 30)*uRes^(1 + cv).
    // Eliminates arcsin'(1)=inf endpoint singularity (max error 0.013 deg vs 3.28 deg uniform-w)!
    {
        const double arcExpD = 1.0 + static_cast<double>(cv);
        const double arcTailD = std::max(0.0, static_cast<double>(arcGeom_.rlDeg) - 30.0);
        const double invSqrt2 = 1.0 / static_cast<double>(kSqrt2);
        const double fourOverPi = 4.0 / static_cast<double>(kPi);
        for (int i = 0; i < ArcGeometry::kResLutSize; ++i) {
            const double q = static_cast<double>(i) / static_cast<double>(ArcGeometry::kResLutSize - 1);
            const double uRes = std::clamp(1.0 - fourOverPi * std::asin(q * invSqrt2), 0.0, 1.0);
            const float th = static_cast<float>(30.0 * uRes + arcTailD * std::pow(uRes, arcExpD));
            arcGeom_.resThetaLut[i] = th;
            float vF, vS, vR;
            evalArcVbap(th, arcGeom_.slDeg, arcGeom_.rlDeg, arcGeom_.invSlSpan, arcGeom_.invRlSpan, vF, vS, vR);
            arcGeom_.resVbapFL[i] = vF;
            arcGeom_.resVbapSL[i] = vS;
            arcGeom_.resVbapRL[i] = vR;
        }
    }

    // Semantic UI radar sectors (always aligned to 0 / +-30 / +-90(L/R) / +-135(RL/RR) matching Eary/Native/HT!)
    const float uiSlDeg = std::min(st, 90.0f);
    arcGeom_.streamSec[0] = 0;
    arcGeom_.streamSec[1] = azToSector( 30.0f * kDeg2Rad);
    arcGeom_.streamSec[2] = azToSector(-30.0f * kDeg2Rad);
    arcGeom_.streamSec[3] = azToSector( uiSlDeg * kDeg2Rad);
    arcGeom_.streamSec[4] = azToSector(-uiSlDeg * kDeg2Rad);
    arcGeom_.streamSec[5] = azToSector( st * kDeg2Rad);
    arcGeom_.streamSec[6] = azToSector(-st * kDeg2Rad);

    float shCeff[kNumSH], shFL_L[kNumSH], shSL_L[kNumSH], shRL_L[kNumSH];
    float cG, sG;
    computeCenterBloomWeights(lk, cG, sG, shCeff);

    if (!is71Mode) {
        const float elDeg = applyObrEq ? (12.0f * ht) : 0.0f;
        const float flRad = 30.0f * kDeg2Rad;
        const float slRad = arcGeom_.slDeg * kDeg2Rad;
        const float rlRad = arcGeom_.rlDeg * kDeg2Rad;
        const float eRad  = elDeg * kDeg2Rad;

        std::memcpy(arcGeom_.sh[0], shCeff, sizeof(shCeff));
        computeHorizontalSH3( flRad, arcGeom_.sh[1]);
        computeHorizontalSH3(-flRad, arcGeom_.sh[2]);
        computeHorizontalSH3( slRad, arcGeom_.sh[3]);
        computeHorizontalSH3(-slRad, arcGeom_.sh[4]);
        computeFullSH3( rlRad, eRad, arcGeom_.sh[5]);
        computeFullSH3(-rlRad, eRad, arcGeom_.sh[6]);

        std::memcpy(shFL_L, arcGeom_.sh[1], sizeof(shFL_L));
        std::memcpy(shSL_L, arcGeom_.sh[3], sizeof(shSL_L));
        std::memcpy(shRL_L, arcGeom_.sh[5], sizeof(shRL_L));
    } else {
        // Discrete 7.1 speaker slots: 0=FL(+30), 1=FR(-30), 2=C(0), 3=RL(+135), 4=RR(-135), 5=SL(+90), 6=SR(-90)
        std::memset(arcGeom_.spk7, 0, sizeof(arcGeom_.spk7));
        arcGeom_.spk7[0][2] = cG;
        arcGeom_.spk7[0][0] = sG;
        arcGeom_.spk7[0][1] = sG;
        arcGeom_.spk7[1][0] = 1.0f;
        arcGeom_.spk7[2][1] = 1.0f;

        float gFS, gSS, gRS, gFR, gSR, gRR;
        computeHorizontalSH3(30.0f * kDeg2Rad, shFL_L);
        computeVbap3OA71Left(arcGeom_.slDeg, gFS, gSS, gRS, shSL_L);
        computeVbap3OA71Left(arcGeom_.rlDeg, gFR, gSR, gRR, shRL_L);

        arcGeom_.spk7[3][0] = gFS; arcGeom_.spk7[3][5] = gSS; arcGeom_.spk7[3][3] = gRS;
        arcGeom_.spk7[4][1] = gFS; arcGeom_.spk7[4][6] = gSS; arcGeom_.spk7[4][4] = gRS;
        arcGeom_.spk7[5][0] = gFR; arcGeom_.spk7[5][5] = gSR; arcGeom_.spk7[5][3] = gRR;
        arcGeom_.spk7[6][1] = gFR; arcGeom_.spk7[6][6] = gSR; arcGeom_.spk7[6][4] = gRR;
    }

    arcGeom_.dFS = shNormalizedDot(shFL_L, shSL_L);
    arcGeom_.dSR = shNormalizedDot(shSL_L, shRL_L);
    arcGeom_.dFR = shNormalizedDot(shFL_L, shRL_L);
    arcGeom_.dCF = shNormalizedDot(shCeff, shFL_L);
    arcGeom_.dCS = shNormalizedDot(shCeff, shSL_L);
    arcGeom_.dCR = shNormalizedDot(shCeff, shRL_L);

    // Layer-3 135-deg-Referenced Pink Binaural Gram Stretch Equal-Loudness (headphones only!)
    // Preserves full 1.000 Parseval side energy at 135 deg while locking 30..90..135 deg within ~0.1 LUFS!
    arcGeom_.sideStretchComp = 1.0f;
    if (applyObrEq) {
        const float dF = arcGeom_.dFL, dS = arcGeom_.dSL, dR = arcGeom_.dRL;
        const float nCur = 1.0f / std::sqrt(std::max(0.25f,
            dF * dF + dS * dS + dR * dR + 2.0f * (arcGeom_.dFS * dF * dS + arcGeom_.dSR * dS * dR + arcGeom_.dFR * dF * dR)));
        float yCur[kNumSH];
        for (int q = 0; q < kNumSH; ++q) {
            yCur[q] = nCur * (dF * shFL_L[q] + dS * shSL_L[q] + dR * shRL_L[q]);
        }

        float shSLRef[kNumSH], shRLRef[kNumSH];
        if (!is71Mode) {
            const float eRad = (12.0f * ht) * kDeg2Rad;
            computeHorizontalSH3(slOpt * kDeg2Rad, shSLRef);
            computeFullSH3(rlOpt * kDeg2Rad, eRad, shRLRef);
        } else {
            float d1, d2, d3;
            computeVbap3OA71Left(slOpt, d1, d2, d3, shSLRef);
            computeVbap3OA71Left(rlOpt, d1, d2, d3, shRLRef);
        }
        float rF, rS, rR;
        computeHorizontalVoronoiDiffuseWeights(slOpt, rlOpt, rF, rS, rR);
        const float dFSR = shNormalizedDot(shFL_L, shSLRef);
        const float dSRR = shNormalizedDot(shSLRef, shRLRef);
        const float dFRR = shNormalizedDot(shFL_L, shRLRef);
        const float nRef = 1.0f / std::sqrt(std::max(0.25f,
            rF * rF + rS * rS + rR * rR + 2.0f * (dFSR * rF * rS + dSRR * rS * rR + dFRR * rF * rR)));
        float yRef[kNumSH];
        for (int q = 0; q < kNumSH; ++q) {
            yRef[q] = nRef * (rF * shFL_L[q] + rS * shSLRef[q] + rR * shRLRef[q]);
        }

        const float pCur = evalGramQuad(roomBinauralGram_[rIdx], yCur);
        const float pRef = evalGramQuad(roomBinauralGram_[rIdx], yRef);
        if (pCur > 1e-8f && pRef > 1e-8f) {
            arcGeom_.sideStretchComp = std::clamp(std::sqrt(pRef / pCur), 0.75f, 1.45f);
        }
    }
}

void WideStage3OAUpmixer::processFrame(const SpatialParams& params, bool applyObrEq) noexcept {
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

    // 3. O(N) 2-pass prefix-sum Glasberg-Moore 0.45-ERB triangular smoothing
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

    // 4. Cached Unified 3-Zone Arc Geometry & User Macro Parameters
    const ArcGeometry& G = arcGeom_;
    const float slDeg = G.slDeg, rlDeg = G.rlDeg;
    const float invSlSpan = G.invSlSpan, invRlSpan = G.invRlSpan;
    const float dFL = G.dFL, dSL = G.dSL, dRL = G.dRL;
    const float dFS = G.dFS, dSR = G.dSR, dFR = G.dFR;
    const float dCF = G.dCF, dCS = G.dCS, dCR = G.dCR;
    const float sideStretchComp = G.sideStretchComp;

    const float amb = std::clamp(params.ambienceAmount, 0.0f, 1.5f);
    // 0% -> -6.0 dB (effective diffuse noise attenuation), 100% -> 0.0 dB, 150% -> +2.0 dB (headroom-safe cap)
    const float sideGainDb = (amb <= 1.0f) ? (-6.0f + 6.0f * amb) : (4.0f * (amb - 1.0f));
    const float sideAmpBoost = std::pow(10.0f, sideGainDb * 0.05f);
    const float arcExp = 1.0f + std::clamp(params.stretchCurve, 0.40f, 1.50f);
    const float arcTailDeg = std::max(0.0f, rlDeg - 30.0f);

    constexpr float kFourOverPi = 4.0f / kPi;  // Studio constant-power pan inversion u_pw = (4/pi)*atan(pTot)

    const int roomIdx = std::clamp(static_cast<int>(params.roomProfile), 0, 2);
    const float* wDfPtr = roomWDf_[roomIdx].data();
    const float rearAirDb = std::clamp(params.rearAirDb, 0.0f, 1.5f);
    const bool hasRearAir = rearAirDb > 1e-3f;
    const float rearAirScale = hasRearAir ? (std::pow(10.0f, rearAirDb * 0.05f) - 1.0f) : 0.0f;

    const bool doDiscreteRadar = G.keyIs71Mode;
    float frameRadar[kRadarSectors] = {};
    const float aM = matAlpha_;
    const float binHz = static_cast<float>(sampleRate_ / static_cast<double>(nF));

    // 5. Layer 1 (Decomposition) + Layer 2 (Unified 3-Zone Arc Projection) -> 7x2 Matrix EMA
    for (int k = 0; k < nBins; ++k) {
        const size_t ku = static_cast<size_t>(k);
        const float T = smLL_[ku] + smRR_[ku];

        if (T > 1e-24f) {
            const float invT = 1.0f / T;
            const float nLL = std::max(0.0f, smLL_[ku] * invT);
            const float nRR = std::max(0.0f, smRR_[ku] * invT);
            const float nRe = smLRRe_[ku] * invT;

            // (a) Pure Regularized Unbiased MVDR Center (no redundant gammaC clamp -> exact Löwdin!)
            const float rPos  = std::max(0.0f, nRe);
            const float minLR = std::min(nLL, nRR);
            const float pC = std::min(rPos, minLR);
            const float pL = std::max(0.0f, nLL - pC);
            const float pR = std::max(0.0f, nRR - pC);
            constexpr float kReg = 0.015f;
            const float wL = (pR + kReg) / (pL + pR + 2.0f * kReg);
            const float wR = (pL + kReg) / (pL + pR + 2.0f * kReg);

            // (b) Excess-Coherence Guard + Constant-Power Pan Inversion & Front-Slope-Invariant Convex Arc
            //     u_pw = (4/pi)*atan(|sL-sR|/(sL+sR)), theta(u) = 30*u + (rlDeg-30)*u^(1+gamma) => theta'(0) == 30 deg!
            float rhoL = 0.0f, rhoR = 0.0f;
            float wCoh = 0.0f, thetaCoh = 0.0f;
            const float rExcess = nRe - minLR;
            if (rPos > 1e-7f && rExcess > 0.0f) {
                const float coh2 = std::clamp((rPos * rPos) / (nLL * nRR + 1e-6f), 0.0f, 1.0f);
                if (coh2 > 1e-5f) {
                    const float sLa   = std::sqrt(nLL);
                    const float sRa   = std::sqrt(nRR);
                    const float rSpan = std::min(sLa, sRa) * std::abs(sLa - sRa);
                    const float panEx = std::clamp(rExcess / (rSpan + 1e-6f), 0.0f, 1.0f);
                    wCoh = coh2 * panEx;
                    if (wCoh > 1e-5f) {
                        const float pTot     = std::abs(sLa - sRa) / (sLa + sRa + 1e-12f);
                        const float uPw      = std::clamp(fastAtan01(pTot) * kFourOverPi, 0.0f, 1.0f);
                        thetaCoh             = 30.0f * uPw + arcTailDeg * fastPow01(uPw, arcExp);
                        const float t1Coh    = std::clamp(thetaCoh * (1.0f / 30.0f), 0.0f, 1.0f);
                        const float rhoPan   = (t1Coh < 1.0f) ? (1.0f - fastCosHalfPi(kHalfPi * t1Coh)) : 1.0f;
                        const float rhoVal   = std::clamp(wCoh * rhoPan, 0.0f, 1.0f);
                        if (nLL > nRR) rhoL = rhoVal;
                        else           rhoR = rhoVal;
                    }
                }
            }
            const float rho = std::min(1.0f, rhoL + rhoR);
            const float betaL = std::min(1.0f, rPos / (nLL + 1e-6f));
            const float betaR = std::min(1.0f, rPos / (nRR + 1e-6f));

            // (c) Citardauq Löwdin Symmetric Orthogonalization: Re(E[E_L * E_R*]) == 0 identically!
            const float oneMinusRho = 1.0f - rho;
            const float aQ    = std::max(0.0f, wL * wL * nLL + wR * wR * nRR + 2.0f * wL * wR * nRe);
            const float bQ    = std::max(0.0f, wL * (nLL + nRe) + wR * (nRR + nRe));
            const float disc  = std::max(0.0f, bQ * bQ - 4.0f * aQ * rPos);
            const float denom = bQ + std::sqrt(disc);
            const float eta   = (rPos > 0.0f && denom > 1e-30f)
                              ? std::clamp((2.0f * rPos) / denom, 0.0f, 1.0f)
                              : 0.0f;
            const float etaEff = oneMinusRho * eta;

            const float cL  = oneMinusRho * wL;
            const float cR  = oneMinusRho * wR;
            const float aLL = 1.0f - etaEff * wL;
            const float aLR = -(etaEff * wR + rhoR * betaR);
            const float aRL = -(etaEff * wL + rhoL * betaL);
            const float aRR = 1.0f - etaEff * wR;

            // (d) C^1 CSR>2 Center-Dominance Core + Exact Asymmetric Cross-Term Quadratic Conservation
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

            const float rCEL = cL * aLL * nLL + cR * aLR * nRR + (cL * aLR + cR * aLL) * nRe;
            const float rCER = cL * aRL * nLL + cR * aRR * nRR + (cL * aRR + cR * aRL) * nRe;
            const float bS   = (2.0f * dCF) * gC_sc * std::abs(std::max(0.0f, rCEL) - std::max(0.0f, rCER));
            const float dS   = bS + std::sqrt(bS * bS + 4.0f * eSum * pS_rem);
            const float gS_base = (eSum > 1e-10f && pS_rem > 0.0f && dS > 1e-24f)
                ? (2.0f * pS_rem) / dS
                : 0.0f;
            const float gS_neu = std::clamp(gS_base, 0.0f, 2.8f);

            // (e) Layer-2 Unified Diffuse-vs-Unilateral Projection (zero magic thresholds!)
            //     Both coherent (thetaCoh) and center-removed residual (thetaRes) share the exact same
            //     front-slope-invariant Blumlein convex arc -> eliminates the wCoh->0 rear-slam cliff
            //     for partially-coherent pop instruments while keeping 100% Hard-Pan rear wrap (eRR=0 -> rlDeg)!
            const float wLraw = (eSum > 1e-12f) ? std::clamp((eLL - eRR) / eSum, 0.0f, 1.0f) : 0.0f;
            const float wRraw = (eSum > 1e-12f) ? std::clamp((eRR - eLL) / eSum, 0.0f, 1.0f) : 0.0f;
            const float uL = wLraw * wLraw;
            const float uR = wRraw * wRraw;

            float hFL = 1.0f, hSL = 0.0f, hRL = 0.0f;
            if (uL > 1e-3f || uR > 1e-3f) {
                // Analytic q = sqrt(1 - w) = sqrt(2*min(eLL,eRR)/eSum) avoids arcsin'(1)=inf singularity!
                const float minE  = (eLL < eRR) ? eLL : eRR;
                const float qDiff = std::sqrt(std::clamp((2.0f * minE) / eSum, 0.0f, 1.0f));
                const float pos   = qDiff * static_cast<float>(ArcGeometry::kResLutSize - 1);
                const int idx0    = std::min(static_cast<int>(pos), ArcGeometry::kResLutSize - 2);
                const float frac  = pos - static_cast<float>(idx0);
                if (wCoh <= 1e-5f) {
                    // ~90% of bins: exact 1D LUT interp (ZERO sqrt/atan/pow/trig!)
                    hFL = G.resVbapFL[idx0] + frac * (G.resVbapFL[idx0 + 1] - G.resVbapFL[idx0]);
                    hSL = G.resVbapSL[idx0] + frac * (G.resVbapSL[idx0 + 1] - G.resVbapSL[idx0]);
                    hRL = G.resVbapRL[idx0] + frac * (G.resVbapRL[idx0 + 1] - G.resVbapRL[idx0]);
                } else {
                    const float thetaRes = G.resThetaLut[idx0] + frac * (G.resThetaLut[idx0 + 1] - G.resThetaLut[idx0]);
                    const float thetaPt  = wCoh * thetaCoh + (1.0f - wCoh) * thetaRes;
                    evalArcVbap(thetaPt, slDeg, rlDeg, invSlSpan, invRlSpan, hFL, hSL, hRL);
                }
            }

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

            // Exact 3OA SN3D Cross-Term Power Normalization (neutral amb = 100%, C <-> E_L/E_R only)
            const float dotCL = gFL * dCF + gSL * dCS + gRL * dCR;
            const float dotCR = gFR * dCF + gSR * dCS + gRR * dCR;
            const float pCrossC = 2.0f * gC_sc * gS_neu * (rCEL * dotCL + rCER * dotCR);
            const float pOut  = std::max(0.10f, pC_out + (gS_neu * gS_neu) * eSum + pCrossC);
            const float gN    = std::clamp(std::sqrt(1.0f / pOut), 0.5f, 1.8f);
            const float gC    = gN * gC_sc;
            // Decouple user ambienceAmount outside gN on symmetric diffuse share (1 - max(uL, uR)):
            //   - Pure diffuse / noise gaps (uMax=0, including r<=0.67): full -6..+2 dB control (fixes 0.00 dB bug)
            //   - Hard-pan / unilateral sources (uMax=1): +0.00 dB invariant
            //   - Symmetric uMax preserves exact 0.00 dB L/R dialogue balance during noisy dual-source events!
            const float uMax  = std::max(uL, uR);
            const float sAmb  = (1.0f - uMax) * sideAmpBoost + uMax;
            const float gS    = gN * gS_neu * sideStretchComp * sAmb;

            // (f) Layer-3 Diffuse-Field EQ + Optional Rear Air + 30 ms Applied Matrix EMA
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
            const bool inRadarBand = doDiscreteRadar && (fHz >= 100.0f && fHz <= 12000.0f);
            for (int s = 0; s < kNumStreams; ++s) {
                const float yRe = lRe * sm.L[s] + rRe * sm.R[s];
                const float yIm = lIm * sm.L[s] + rIm * sm.R[s];
                specStream_[s][re] = yRe;
                specStream_[s][im] = yIm;
                if (inRadarBand) {
                    frameRadar[G.streamSec[s]] += yRe * yRe + yIm * yIm;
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

    // 7. Discrete 7.1 speaker radar EMA (for WideStage71OBR only; WideStage3OA computes true
    //    continuous 32-sector 3OA max-rE polar beamforming in processChunk3OA!)
    if (doDiscreteRadar) {
        const float invNorm = 1.0f / (0.1875f * static_cast<float>(nF) * static_cast<float>(nA));
        const float aR = radarAlpha_;
        for (int s = 0; s < kRadarSectors; ++s) {
            const float rms = std::sqrt(frameRadar[s] * invNorm);
            radarSmooth_[s] += aR * (rms - radarSmooth_[s]);
        }
    }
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
