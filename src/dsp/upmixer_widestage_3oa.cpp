#include "dsp/upmixer_widestage_3oa.h"

#include "dsp/binaural_seam.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>

#if SPATIALSTAGE_HAS_X86_AVX2_KERNEL
#if defined(_MSC_VER)
#include <intrin.h>
#else
#include <cpuid.h>
#include <immintrin.h>
#endif
#endif

#include "dsp/obr_pool.h"

namespace spatial {

namespace {
#if SPATIALSTAGE_HAS_X86_AVX2_KERNEL
// Complete runtime CPUID + OS XGETBV check matching everything MSVC /arch:AVX2 emits
// (SSE4.2, POPCNT, OSXSAVE, AVX, FMA, YMM OS state, BMI1, AVX2, BMI2).
bool detectX86Avx2Fma() noexcept {
    int r[4] = {};
#if defined(_MSC_VER)
    __cpuid(r, 0);
    if (r[0] < 7) return false;
    __cpuid(r, 1);
    const uint32_t ecx1 = static_cast<uint32_t>(r[2]);
    const bool hasLeaf1 = ((ecx1 & (1u << 20)) != 0) && // SSE4.2
                          ((ecx1 & (1u << 23)) != 0) && // POPCNT
                          ((ecx1 & (1u << 27)) != 0) && // OSXSAVE
                          ((ecx1 & (1u << 28)) != 0) && // AVX
                          ((ecx1 & (1u << 12)) != 0);   // FMA
    if (!hasLeaf1) return false;
    const uint64_t xcr0 = _xgetbv(0);
    if ((xcr0 & 0x6ull) != 0x6ull) return false;
    __cpuidex(r, 7, 0);
    const uint32_t ebx7 = static_cast<uint32_t>(r[1]);
    return ((ebx7 & (1u << 3)) != 0) && // BMI1
           ((ebx7 & (1u << 5)) != 0) && // AVX2
           ((ebx7 & (1u << 8)) != 0);   // BMI2
#else
    unsigned int eax = 0, ebx = 0, ecx = 0, edx = 0;
    if (!__get_cpuid(0, &eax, &ebx, &ecx, &edx) || eax < 7) return false;
    if (!__get_cpuid(1, &eax, &ebx, &ecx, &edx)) return false;
    const bool hasLeaf1 = ((ecx & (1u << 20)) != 0) &&
                          ((ecx & (1u << 23)) != 0) &&
                          ((ecx & (1u << 27)) != 0) &&
                          ((ecx & (1u << 28)) != 0) &&
                          ((ecx & (1u << 12)) != 0);
    if (!hasLeaf1) return false;
    unsigned int xlo = 0, xhi = 0;
    __asm__ __volatile__("xgetbv" : "=a"(xlo), "=d"(xhi) : "c"(0));
    if ((xlo & 0x6u) != 0x6u) return false;
    __cpuid_count(7, 0, eax, ebx, ecx, edx);
    return ((ebx & (1u << 3)) != 0) &&
           ((ebx & (1u << 5)) != 0) &&
           ((ebx & (1u << 8)) != 0);
#endif
}
#else
bool detectX86Avx2Fma() noexcept { return false; }
#endif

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
    useUnorderedPffft_ = (RealFFT::simdSize() == 4) && (fftSize_ >= 32) && (((fftSize_ / 2) & 7) == 0);
    useAvx2_ = useUnorderedPffft_ && detectX86Avx2Fma();
    buildWindows();

    const double hopSec = static_cast<double>(hopSize_) / sampleRate_;
    covAlpha_      = static_cast<float>(1.0 - std::exp(-hopSec / 0.050)); // 50 ms per-bin covariance EMA (low-variance Wiener projection & MSC_+)
    gainAlpha_     = static_cast<float>(1.0 - std::exp(-hopSec / 0.003)); // 3 ms real-gain EMA
    wideAlpha_     = static_cast<float>(1.0 - std::exp(-hopSec / 0.150)); // 150 ms wideband Ambience equal-loudness EMA
    tdWeightAlpha_ = static_cast<float>(1.0 - std::exp(-1.0 / (sampleRate_ * 0.020)));

    inRingL_.allocate(static_cast<size_t>(anaSize_) * 2u);
    inRingR_.allocate(static_cast<size_t>(anaSize_) * 2u);
    inWrite_ = 0;
    inFill_ = 0;

    outCap_ = std::max(maxBlockSize_ + hopSize_ * 4 + 64, 2048);
    outAvail_ = 0;
    for (int s = 0; s < kNumStreams; ++s) {
        ola_[s].allocate(static_cast<size_t>(anaSize_));
        fifo_[s].assign(static_cast<size_t>(outCap_), 0.0f);
        specStream_[s].allocate(static_cast<size_t>(fftSize_));
    }

    tmpTime_.allocate(static_cast<size_t>(fftSize_));
    specL_.allocate(static_cast<size_t>(fftSize_));
    specR_.allocate(static_cast<size_t>(fftSize_));

    const size_t nHalf = static_cast<size_t>(fftSize_ / 2);
    const size_t nSoa  = nHalf + 8u;
    covLL_.allocate(nSoa);
    covRR_.allocate(nSoa);
    covLRRe_.allocate(nSoa);
    initedMask_.allocate(nSoa);
    for (int s = 0; s < 13; ++s) gSm_[s].allocate(nSoa);
    rearAirSoa_.allocate(nSoa);
    rearBrightSoa_.allocate(nSoa);
    vocalBoostSoa_.allocate(nSoa);

    roomAutoSideDeg_[0] = 58.0f;
    roomAutoSideDeg_[1] = 58.0f;
    roomAutoSideDeg_[2] = 61.0f;

    // Build per-bin spectral shape tables (pre-permuted into PFFFT unordered SoA layout once in prepare!)
    auto buildShapeSoa = [&](AlignedFloatBuf& dstSoa, auto&& evalHz) {
        const double binHz = sampleRate_ / static_cast<double>(fftSize_);
        if (useUnorderedPffft_) {
            std::vector<float> ord(static_cast<size_t>(fftSize_), 0.0f);
            std::vector<float> unord(static_cast<size_t>(fftSize_), 0.0f);
            ord[0] = evalHz(0.0);
            ord[1] = evalHz(static_cast<double>(nHalf) * binHz);
            for (size_t k = 1; k < nHalf; ++k) {
                const float v = evalHz(static_cast<double>(k) * binHz);
                ord[2 * k]     = v;
                ord[2 * k + 1] = v;
            }
            fft_.reorderBackward(ord.data(), unord.data());
            const size_t nVec4 = nHalf / 4u;
            for (size_t g = 0; g < nVec4; ++g) {
                std::memcpy(dstSoa.data() + 4u * g, unord.data() + 8u * g, sizeof(float) * 4u);
            }
            dstSoa[nHalf] = unord[4]; // Nyquist sits at unordered index 4
        } else {
            for (size_t k = 0; k <= nHalf; ++k) {
                dstSoa[k] = evalHz(static_cast<double>(k) * binHz);
            }
        }
    };
    buildShapeSoa(rearAirSoa_, [](double f) {
        return smoothstep01((static_cast<float>(f) - 3500.0f) / 3500.0f);
    });
    buildShapeSoa(rearBrightSoa_, [](double f) {
        return static_cast<float>(evalNormalizedRearBellShape48k(f));
    });
    buildShapeSoa(vocalBoostSoa_, [](double f) {
        return smoothstep01((static_cast<float>(f) - 120.0f) / 120.0f);
    });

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
    winAna_.allocate(static_cast<size_t>(anaSize_));
    winSyn_.allocate(static_cast<size_t>(anaSize_));
    winSynScaled_.allocate(static_cast<size_t>(anaSize_));

    for (int n = 0; n < anaSize_; ++n) {
        winAna_[static_cast<size_t>(n)] =
            0.5f * (1.0f - std::cos(kTwoPi * (static_cast<float>(n) + 0.5f) / static_cast<float>(anaSize_)));
    }
    const int nOver = anaSize_ / hopSize_;
    const double invFft = 1.0 / static_cast<double>(fftSize_);
    for (int n = 0; n < anaSize_; ++n) {
        double denom = 0.0;
        for (int k = 0; k < nOver; ++k) {
            const int idx = (n + k * hopSize_) % anaSize_;
            const double w = static_cast<double>(winAna_[static_cast<size_t>(idx)]);
            denom += w * w;
        }
        const double ws = static_cast<double>(winAna_[static_cast<size_t>(n)]) / std::max(denom, 1e-12);
        winSyn_[static_cast<size_t>(n)]       = static_cast<float>(ws);
        winSynScaled_[static_cast<size_t>(n)] = static_cast<float>(ws * invFft);
    }
}

void WideStage3OAUpmixer::reset() noexcept {
    inRingL_.zero();
    inRingR_.zero();
    inWrite_ = 0;
    inFill_ = 0;
    outAvail_ = 0;

    for (int s = 0; s < kNumStreams; ++s) {
        ola_[s].zero();
        std::fill(fifo_[s].begin(), fifo_[s].end(), 0.0f);
    }

    covLL_.zero();
    covRR_.zero();
    covLRRe_.zero();
    initedMask_.zero();
    for (int s = 0; s < 13; ++s) gSm_[s].zero();

    arcGeom_ = ArcGeometry{};
    lastFrameAmbSettled_ = false;
    lastBlockSettled_ = false;
    lastUseRear_ = false;
    wideRefE_ = wideFgE_ = wideLinE_ = wideQuadE_ = 0.0f;
    ambEqGainSm_ = 1.0f;
    wideInited_ = false;
    lastRenderMode_ = -1;
    tdWeightsInited_ = false;
    std::memset(curSh_, 0, sizeof(curSh_));
    std::memset(curSpk7_, 0, sizeof(curSpk7_));
    curVocDirMix_ = 0.0f;
    curDirLowCal_ = 1.0f;
    curDiffAmbSend_ = 1.0f;
    std::fill(std::begin(radarSmooth_), std::end(radarSmooth_), 0.0f);
}

void WideStage3OAUpmixer::updateArcGeometry(const SpatialParams& params, bool applyObrEq,
                                            bool is71Mode, float autoSideOverrideDeg,
                                            const float* streamShGain7) noexcept {
    const float st = std::isfinite(params.stretchMaxDeg) ? std::clamp(params.stretchMaxDeg, 30.0f, 135.0f) : 135.0f;
    const float rawHt = (applyObrEq && params.devProtoEnabled && autoSideOverrideDeg <= 0.0f &&
                         std::isfinite(params.devHeightAmount))
        ? params.devHeightAmount
        : params.heightAmount;
    const float ht = std::isfinite(rawHt) ? std::clamp(rawHt, 0.0f, 1.0f) : 0.00f;
    const float lk = std::isfinite(params.leakCenter)    ? std::clamp(params.leakCenter, 0.0f, 1.5f)      : 0.0f;
    const int rIdx = std::clamp(static_cast<int>(params.roomProfile), 0, 2);
    const float sideOv = (std::isfinite(autoSideOverrideDeg) && autoSideOverrideDeg > 0.0f)
                             ? std::clamp(autoSideOverrideDeg, 45.0f, 85.0f)
                             : 0.0f;
    float shG[kNumStreams] = { 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f };
    if (streamShGain7) {
        for (int s = 0; s < kNumStreams; ++s) {
            shG[s] = std::isfinite(streamShGain7[s]) ? std::clamp(streamShGain7[s], 0.25f, 2.0f) : 1.0f;
        }
    }

    bool gainSame = true;
    for (int s = 0; s < kNumStreams; ++s) {
        if (std::abs(arcGeom_.keyStreamShGain[s] - shG[s]) > 1e-4f) { gainSame = false; break; }
    }

    if (arcGeom_.valid &&
        arcGeom_.keyStretch == st &&
        arcGeom_.keyHeight == ht &&
        arcGeom_.keyLeak == lk &&
        arcGeom_.keyRoom == rIdx &&
        arcGeom_.keyApplyObrEq == applyObrEq &&
        arcGeom_.keyIs71Mode == is71Mode &&
        arcGeom_.keyAutoSideOverride == sideOv &&
        gainSame) {
        return;
    }

    arcGeom_.valid = true;
    arcGeom_.keyStretch = st;
    arcGeom_.keyHeight = ht;
    arcGeom_.keyLeak = lk;
    arcGeom_.keyRoom = rIdx;
    arcGeom_.keyApplyObrEq = applyObrEq;
    arcGeom_.keyIs71Mode = is71Mode;
    arcGeom_.keyAutoSideOverride = sideOv;
    for (int s = 0; s < kNumStreams; ++s) arcGeom_.keyStreamShGain[s] = shG[s];

    // Continuous 3-anchor geometry (zero magic constants, zero 90-deg collapse):
    //   Headphones   (applyObrEq=true) : 30 -> (30,30,30), 90 -> (30,autoSide,autoSide), 135 -> (autoSide,90,135)
    //   Home Theater (applyObrEq=false): 30 -> (30,30,30), 90 -> (30,90,90), 135 -> (30,90,135) [true ITU 5.1/7.1!]
    const float autoSide = (sideOv > 0.0f) ? sideOv : roomAutoSideDeg_[rIdx];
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
        const float elRad  = (applyObrEq && sideOv <= 0.0f) ? (12.0f * ht * kDeg2Rad) : 0.0f;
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

    // Exact full-3D 7x7 SN3D acoustic-power Gram matrix + 19 precombined symmetric scalars
    for (int i = 0; i < kNumStreams; ++i) {
        arcGeom_.sn3dGram[i][i] = shSn3dInnerProduct(arcGeom_.sh[i], arcGeom_.sh[i]);
        for (int j = i + 1; j < kNumStreams; ++j) {
            const float d = shSn3dInnerProduct(arcGeom_.sh[i], arcGeom_.sh[j]);
            arcGeom_.sn3dGram[i][j] = d;
            arcGeom_.sn3dGram[j][i] = d;
        }
    }
    const auto& gm = arcGeom_.sn3dGram;
    auto& g19 = arcGeom_.gram19;
    g19.G00  = gm[0][0]; g19.G01 = gm[0][1]; g19.G03 = gm[0][3]; g19.G05 = gm[0][5];
    g19.G11  = gm[1][1]; g19.G13 = gm[1][3]; g19.G15 = gm[1][5];
    g19.G33  = gm[3][3]; g19.G35 = gm[3][5]; g19.G55 = gm[5][5];
    g19.G0D  = gm[0][1] + gm[0][3];
    g19.GDD  = gm[1][1] + 2.0f * gm[1][3] + gm[3][3];
    g19.GDDx = gm[1][2] + 2.0f * gm[1][4] + gm[3][4];
    g19.G1D  = gm[1][1] + gm[1][3];
    g19.G3D  = gm[1][3] + gm[3][3];
    g19.G5D  = gm[1][5] + gm[3][5];
    g19.Gdx1 = gm[1][2] + gm[1][4];
    g19.Gdx3 = gm[3][2] + gm[3][4];
    g19.Gdx5 = gm[5][2] + gm[5][4];

    // Physical Direct-to-Reverb invariance: scale 3OA SH & discrete 7.1 speaker rows identically to angleGain!
    if (streamShGain7) {
        for (int s = 0; s < kNumStreams; ++s) {
            if (shG[s] != 1.0f) {
                for (int q = 0; q < kNumSH; ++q) arcGeom_.sh[s][q] *= shG[s];
                if (is71Mode) {
                    for (int c = 0; c < 7; ++c) arcGeom_.spk7[s][c] *= shG[s];
                }
            }
        }
    }
}

void WideStage3OAUpmixer::processFrame(const SpatialParams& params, bool applyObrEq,
                                       float dirVocalExtra, const Sn3dGramSym19* customGram19,
                                       float rearBrightDb) noexcept {
    const int nA = anaSize_;
    const int nF = fftSize_;
    const int halfN = nF / 2;

    // 1. 2x Zero-padded symmetric Hann forward FFT (zero-copy unordered PFFFT + double-mirrored ring)
    const float* ringL = inRingL_.data() + inWrite_;
    const float* ringR = inRingR_.data() + inWrite_;
    auto doWindow = [&](const float* src) noexcept {
#if SPATIALSTAGE_HAS_X86_AVX2_KERNEL
        if (useAvx2_) {
            ws3oaWindowCopyAvx2(src, winAna_.data(), tmpTime_.data(), nA);
        } else
#endif
        {
            const float* wa = winAna_.data();
            float* dst = tmpTime_.data();
            for (int i = 0; i < nA; ++i) dst[i] = src[i] * wa[i];
        }
        std::memset(tmpTime_.data() + nA, 0, sizeof(float) * static_cast<size_t>(nF - nA));
    };

    doWindow(ringL);
    if (useUnorderedPffft_) fft_.forwardUnorderedAligned(tmpTime_.data(), specL_.data());
    else                    fft_.forward(tmpTime_.data(), specL_.data());

    doWindow(ringR);
    if (useUnorderedPffft_) fft_.forwardUnorderedAligned(tmpTime_.data(), specR_.data());
    else                    fft_.forward(tmpTime_.data(), specR_.data());

    const ArcGeometry& G = arcGeom_;
    const float tFront = G.tFront;
    const float tRear  = G.tRear;
    const bool useRear = (tRear > 1e-6f);
    const bool hasFrontSplit = (tRear < 0.9999f);

    // Clear stale OLA tail cleanly if rear arc transitions from active -> off
    if (lastUseRear_ && !useRear) {
        ola_[5].zero();
        ola_[6].zero();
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
    const float effGamma = (applyObrEq && params.devProtoEnabled)
        ? (std::isfinite(params.devGamma) ? std::clamp(params.devGamma, 0.0f, 1.50f) : 0.50f)
        : (std::isfinite(params.stretchCurve) ? std::clamp(params.stretchCurve, 0.40f, 1.50f) : 0.50f);
    const float peelExp = 1.0f + 2.0f * effGamma;
    const bool defaultQuadPeel = (std::abs(peelExp - 2.0f) < 1e-4f);

    const float rearAirDb = std::clamp(params.rearAirDb, 0.0f, 1.5f);
    const bool hasRearAir = rearAirDb > 1e-3f;
    const float rearAirScale = hasRearAir ? (std::pow(10.0f, rearAirDb * 0.05f) - 1.0f) : 0.0f;

    const float rearBrClamped = std::isfinite(rearBrightDb) ? std::clamp(rearBrightDb, 0.0f, 3.0f) : 0.0f;
    const bool hasRearBright = rearBrClamped > 1e-3f;
    const float rearBrightScale = hasRearBright ? (std::pow(10.0f, rearBrClamped * 0.05f) - 1.0f) : 0.0f;

    const float vocMix = std::clamp(params.vocalDirectMix, 0.0f, 1.0f);
    const bool hasVocBoost = (vocMix > 1e-4f);
    const float vocExtraClamped = std::clamp(dirVocalExtra, 0.5f, 2.0f);
    const float vocBoostLin = hasVocBoost
        ? (std::pow(10.0f, (vocMix * 3.5f) / 20.0f) * std::pow(vocExtraClamped, vocMix))
        : 1.0f;
    const float vocBoostSpan = hasVocBoost ? (vocBoostLin - 1.0f) : 0.0f;

    const float aCov  = covAlpha_;
    const float aGain = gainAlpha_;
    // First-principles production default: SoftGS ON everywhere (can be toggled OFF in Dev Lab for legacy A/B!)
    const bool useSoftGs = (applyObrEq && params.devProtoEnabled) ? params.devSoftGs : true;
    // First-principles production default: 0.0 dB peripheral directional lift (can dial back 0..+2.0 dB in Dev Lab!)
    float dirLiftSpan = 0.0f;
    if (applyObrEq && params.devProtoEnabled) {
        const float liftDb = std::isfinite(params.devDirLiftDb)
            ? std::clamp(params.devDirLiftDb, 0.0f, 2.0f) : 0.0f;
        if (liftDb <= 1e-5f) {
            dirLiftSpan = 0.0f;
        } else if (std::abs(liftDb - 2.0f) < 1e-5f) {
            dirLiftSpan = tFront * (kDirLiftGain - 1.0f);
        } else {
            dirLiftSpan = tFront * (std::pow(10.0f, liftDb * 0.05f) - 1.0f);
        }
    }
    const float dAmbFrame = ambRaw - 1.0f;
    const Sn3dGramSym19& g19 = customGram19 ? *customGram19 : G.gram19;

    float frameRefE  = 0.0f;
    float frameFgE   = 0.0f;
    float frameLinE  = 0.0f;
    float frameQuadE = 0.0f;

    // Exact scalar 19-constant 4-basis bin processor (used for DC/Nyquist and non-AVX2 fallback)
    const float allOnesMask = std::bit_cast<float>(0xFFFFFFFFu);
    auto processOneBinScalar = [&](size_t slot, float lRe, float lIm, float rRe, float rIm,
                                   float* outRe[kNumStreams], float* outIm[kNumStreams]) noexcept {
        const float pL2 = lRe * lRe + lIm * lIm;
        const float pR2 = rRe * rRe + rIm * rIm;
        const float pIn = pL2 + pR2;

        if (pIn > 1e-24f) {
            const float reLR = lRe * rRe + lIm * rIm;
            const bool inited = (initedMask_[slot] != 0.0f);
            if (!inited) {
                covLL_[slot]   = pL2;
                covRR_[slot]   = pR2;
                covLRRe_[slot] = reLR;
            } else {
                covLL_[slot]   += aCov * (pL2  - covLL_[slot]);
                covRR_[slot]   += aCov * (pR2  - covRR_[slot]);
                covLRRe_[slot] += aCov * (reLR - covLRRe_[slot]);
            }
            const float sLL    = std::max(0.0f, covLL_[slot]);
            const float sRR    = std::max(0.0f, covRR_[slot]);
            const float sLRPos = std::max(0.0f, covLRRe_[slot]);
            const float mscPos = std::clamp((sLRPos * sLRPos) / (sLL * sRR + 1e-24f), 0.0f, 1.0f);
            const float uBar   = std::abs(sLL - sRR) / (sLL + sRR + 1e-24f);
            const float uBar2  = uBar * uBar;
            const float betaL  = std::clamp(sLRPos / (sRR + 1e-24f), 0.0f, 1.0f);
            const float betaR  = std::clamp(sLRPos / (sLL + 1e-24f), 0.0f, 1.0f);

            const float mL   = std::sqrt(pL2);
            const float mR   = std::sqrt(pR2);
            const float cosP = (mL * mR > 1e-18f) ? std::clamp(reLR / (mL * mR), 0.0f, 1.0f) : 0.0f;
            const float gPhi = 1.0f - (1.0f - cosP) * (1.0f - cosP);

            const float sumRe = lRe + rRe;
            const float sumIm = lIm + rIm;
            const float mSum  = fastMag(sumRe, sumIm);
            const float cMag0 = std::min(mL, mR) * gPhi;
            const float a0    = (mSum > 1e-18f) ? (cMag0 / mSum) : 0.0f;
            const float cRe0  = sumRe * a0;
            const float cIm0  = sumIm * a0;

            const float mLres = fastMag(lRe - cRe0, lIm - cIm0);
            const float mRres = fastMag(rRe - cRe0, rIm - cIm0);

            const bool isL   = (mLres >= mRres);
            const float delta = isL ? (mLres - mRres) : (mRres - mLres);
            const float mDiff = isL ? mRres : mLres;

            float strip = 0.0f;
            if (useRear && cMag0 > 1e-18f && delta > 1e-18f) {
                if (delta >= cMag0) {
                    strip = cMag0 * tRear;
                } else {
                    const float r  = delta / cMag0;
                    const float rp = defaultQuadPeel ? (r * r) : fastPow01(r, peelExp);
                    strip = cMag0 * rp * tRear;
                }
            }
            const float cMag = std::max(0.0f, cMag0 - strip);

            const float totAmp = cMag0 + mLres + mRres + 1e-18f;
            const float d  = std::clamp(delta / totAmp, 0.0f, 1.0f);
            const float d2 = d * d;

            float dRem = delta, d5 = 0.0f;
            if (useRear) {
                const float aRear = kHalfPi * (d2 * tRear);
                dRem = delta * fastCosHalfPi(aRear);
                d5   = delta * fastSinHalfPi(aRear);
            }
            float d1 = 0.0f, d3 = dRem;
            if (hasFrontSplit) {
                const float aFront = kHalfPi * (tRear + (1.0f - tRear) * d2);
                d1 = dRem * fastCosHalfPi(aFront);
                d3 = dRem * fastSinHalfPi(aFront);
            }

            const float g0    = (mSum > 1e-12f) ? (cMag / mSum) : 0.0f;
            const float invML = (mL > 1e-12f) ? (1.0f / mL) : 0.0f;
            const float invMR = (mR > 1e-12f) ? (1.0f / mR) : 0.0f;

            const float majRe   = isL ? lRe : rRe;
            const float majIm   = isL ? lIm : rIm;
            const float minRe   = isL ? rRe : lRe;
            const float minIm   = isL ? rIm : lIm;
            const float mMaj    = isL ? mL : mR;
            const float invMMaj = isL ? invML : invMR;
            const float invMMin = isL ? invMR : invML;
            const float betaM   = isL ? betaL : betaR;

            const float mPerpRaw = fastMag(majRe - betaM * minRe, majIm - betaM * minIm);
            float bM = 0.0f;
            float invP = invMMaj;
            if (useSoftGs) {
                const float wGs = smoothstep01((mPerpRaw - 0.05f * mMaj) * (10.0f * invMMaj));
                bM = betaM * wGs;
                if (wGs > 0.0f) {
                    const float mPerpEff = fastMag(majRe - bM * minRe, majIm - bM * minIm);
                    invP = (mPerpEff > 1e-12f) ? (1.0f / mPerpEff) : invMMaj;
                }
            } else {
                bM   = (mPerpRaw > 0.05f * mMaj) ? betaM : 0.0f;
                invP = (bM > 0.0f) ? (1.0f / mPerpRaw) : invMMaj;
            }

            const float k1 = (strip + d1) * invP;
            const float k3 = d3 * invP;
            const float k5 = d5 * invP;
            const float mDiffSide = mDiff * kInvSqrt2;
            const float dMaj = mDiffSide * invMMaj;
            const float dMin = mDiffSide * invMMin;

            const float s0k  = k1 * g19.G01  + k3 * g19.G03  + k5 * g19.G05;
            const float sDmk = k1 * g19.G1D  + k3 * g19.G3D  + k5 * g19.G5D;
            const float sDxk = k1 * g19.Gdx1 + k3 * g19.Gdx3 + k5 * g19.Gdx5;
            const float sKK  = k1 * (k1 * g19.G11 + 2.0f * (k3 * g19.G13 + k5 * g19.G15))
                             + k3 * (k3 * g19.G33 + 2.0f * k5 * g19.G35)
                             + k5 * k5 * g19.G55;
            const float g0sq = g0 * g0 * g19.G00;

            const float qMaj = g0sq + dMaj * dMaj * g19.GDD + sKK
                             + 2.0f * (g0 * (dMaj * g19.G0D + s0k) + dMaj * sDmk);
            const float qMin = g0sq + dMin * dMin * g19.GDD + bM * bM * sKK
                             + 2.0f * (g0 * dMin * g19.G0D - bM * (g0 * s0k + dMin * sDxk));
            const float qX   = g0sq + dMaj * dMin * g19.GDDx - bM * (dMaj * sDmk + sKK)
                             + g0 * ((dMaj + dMin) * g19.G0D + (1.0f - bM) * s0k)
                             + dMin * sDxk;

            const float pOut = qMaj * (isL ? pL2 : pR2) + qMin * (isL ? pR2 : pL2)
                             + 2.0f * qX * std::max(0.0f, reLR);
            const float gN   = (pOut > 1e-24f) ? std::clamp(std::sqrt(pIn / pOut), 0.35f, 2.0f) : 1.0f;

            const float dirLift = 1.0f + d * dirLiftSpan;
            const float wSide   = 1.0f - uBar2;
            const float fBg     = (1.0f - mscPos) * wSide;
            const float ambMul  = 1.0f + wSide * dAmbFrame;
            const float cAmb    = 1.0f + fBg * dAmbFrame;
            const float sideSc  = gN * dirLift * ambMul;
            float rearSc        = hasRearAir ? (sideSc * (1.0f + rearAirScale * rearAirSoa_[slot])) : sideSc;
            if (hasRearBright) {
                rearSc *= (1.0f + rearBrightScale * rearBrightSoa_[slot]);
            }

            const float pC0   = std::min(pIn, (g0 * mSum * gN) * (g0 * mSum * gN));
            const float pS0   = (pIn - pC0) * (dirLift * dirLift);
            const float eRefK = pC0 + pS0;
            frameRefE  += eRefK;
            frameFgE   += eRefK * (1.0f - fBg);
            frameLinE  += pC0 * fBg + pS0 * wSide;
            frameQuadE += pC0 * (fBg * fBg) + pS0 * (wSide * wSide);

            float vocMul = 1.0f;
            if (hasVocBoost) {
                const float vGate = smoothstep01(mscPos * 4.0f) * vocalBoostSoa_[slot];
                vocMul = 1.0f + vGate * vocBoostSpan;
            }

            float cg[13];
            cg[0] = g0 * gN * cAmb * vocMul;
            if (isL) {
                cg[1]  = (dMaj + k1) * sideSc; cg[2]  = dMin * sideSc;
                cg[3]  = (dMaj + k3) * sideSc; cg[4]  = dMin * sideSc;
                cg[5]  = useRear ? (k5 * rearSc) : 0.0f; cg[6]  = 0.0f;
                cg[7]  = -k1 * bM * sideSc;              cg[8]  = 0.0f;
                cg[9]  = -k3 * bM * sideSc;              cg[10] = 0.0f;
                cg[11] = useRear ? (-k5 * bM * rearSc) : 0.0f; cg[12] = 0.0f;
            } else {
                cg[1]  = dMin * sideSc;        cg[2]  = (dMaj + k1) * sideSc;
                cg[3]  = dMin * sideSc;        cg[4]  = (dMaj + k3) * sideSc;
                cg[5]  = 0.0f;                 cg[6]  = useRear ? (k5 * rearSc) : 0.0f;
                cg[7]  = 0.0f;                 cg[8]  = -k1 * bM * sideSc;
                cg[9]  = 0.0f;                 cg[10] = -k3 * bM * sideSc;
                cg[11] = 0.0f;                 cg[12] = useRear ? (-k5 * bM * rearSc) : 0.0f;
            }

            if (!inited) {
                for (int s = 0; s < 13; ++s) gSm_[s][slot] = cg[s];
                initedMask_[slot] = allOnesMask;
            } else {
                for (int s = 0; s < 13; ++s) gSm_[s][slot] += aGain * (cg[s] - gSm_[s][slot]);
            }
        }

        const float s0 = gSm_[0][slot];
        const float g1 = gSm_[1][slot], g2 = gSm_[2][slot], g3 = gSm_[3][slot], g4 = gSm_[4][slot];
        const float c0 = gSm_[7][slot], c1 = gSm_[8][slot], c2 = gSm_[9][slot], c3 = gSm_[10][slot];
        *outRe[0] = s0 * (lRe + rRe);
        *outRe[1] = g1 * lRe + c0 * rRe;
        *outRe[2] = c1 * lRe + g2 * rRe;
        *outRe[3] = g3 * lRe + c2 * rRe;
        *outRe[4] = c3 * lRe + g4 * rRe;
        if (outIm[0]) {
            *outIm[0] = s0 * (lIm + rIm);
            *outIm[1] = g1 * lIm + c0 * rIm;
            *outIm[2] = c1 * lIm + g2 * rIm;
            *outIm[3] = g3 * lIm + c2 * rIm;
            *outIm[4] = c3 * lIm + g4 * rIm;
        }
        if (useRear) {
            const float g5 = gSm_[5][slot], g6 = gSm_[6][slot];
            const float c4 = gSm_[11][slot], c5 = gSm_[12][slot];
            *outRe[5] = g5 * lRe + c4 * rRe;
            *outRe[6] = c5 * lRe + g6 * rRe;
            if (outIm[0]) {
                *outIm[5] = g5 * lIm + c4 * rIm;
                *outIm[6] = c5 * lIm + g6 * rIm;
            }
        }
    };

    // 2. Per-bin phase-intact decomposition + exact 19-scalar SN3D Gram normalization + 3 ms EMA
    float* nullIm[kNumStreams] = {};
    if (useUnorderedPffft_) {
        const float dcL = specL_[0], dcR = specR_[0];
        const float nyL = specL_[4], nyR = specR_[4];

#if SPATIALSTAGE_HAS_X86_AVX2_KERNEL
        if (useAvx2_) {
            UpmixerFrameKernelArgs kArgs{};
            kArgs.specL = specL_.data();
            kArgs.specR = specR_.data();
            for (int s = 0; s < kNumStreams; ++s) kArgs.specSt[s] = specStream_[s].data();
            kArgs.covLL = covLL_.data();
            kArgs.covRR = covRR_.data();
            kArgs.covLR = covLRRe_.data();
            kArgs.initedMask = initedMask_.data();
            for (int s = 0; s < 13; ++s) kArgs.gSm[s] = gSm_[s].data();
            kArgs.rearAirSoa = rearAirSoa_.data();
            kArgs.rearBrightSoa = rearBrightSoa_.data();
            kArgs.vocalBoostSoa = vocalBoostSoa_.data();
            kArgs.nHalf = halfN;
            kArgs.tRear = tRear;
            kArgs.aCov  = aCov;
            kArgs.aGain = aGain;
            kArgs.ambRaw = ambRaw;
            kArgs.peelExp = peelExp;
            kArgs.rearAirScale = rearAirScale;
            kArgs.rearBrightScale = rearBrightScale;
            kArgs.dirLiftSpan = dirLiftSpan;
            kArgs.vocBoostSpan = vocBoostSpan;
            kArgs.useRear = useRear;
            kArgs.hasFrontSplit = hasFrontSplit;
            kArgs.defaultQuadPeel = defaultQuadPeel;
            kArgs.hasRearAir = hasRearAir;
            kArgs.hasRearBright = hasRearBright;
            kArgs.hasVocBoost = hasVocBoost;
            kArgs.useSoftGs = useSoftGs;
            kArgs.gram = g19;
            kArgs.outRefE  = &frameRefE;
            kArgs.outFgE   = &frameFgE;
            kArgs.outLinE  = &frameLinE;
            kArgs.outQuadE = &frameQuadE;
            ws3oaProcessBinsAvx2(kArgs);
        } else
#endif
        {
            const int nVec4 = halfN / 4;
            for (int g = 0; g < nVec4; ++g) {
                const int base = g * 8;
                const int laneStart = (g == 0) ? 1 : 0;
                for (int lane = laneStart; lane < 4; ++lane) {
                    const size_t slot = static_cast<size_t>(g * 4 + lane);
                    const size_t rIdx = static_cast<size_t>(base + lane);
                    const size_t iIdx = static_cast<size_t>(base + 4 + lane);
                    float* oRe[kNumStreams];
                    float* oIm[kNumStreams];
                    for (int s = 0; s < kNumStreams; ++s) {
                        oRe[s] = &specStream_[s][rIdx];
                        oIm[s] = &specStream_[s][iIdx];
                    }
                    processOneBinScalar(slot, specL_[rIdx], specL_[iIdx], specR_[rIdx], specR_[iIdx], oRe, oIm);
                }
            }
        }

        // Exact scalar DC (unordered index 0 -> slot 0) & Nyquist (unordered index 4 -> slot halfN)
        float* dcOut[kNumStreams];
        float* nyOut[kNumStreams];
        for (int s = 0; s < kNumStreams; ++s) {
            dcOut[s] = &specStream_[s][0];
            nyOut[s] = &specStream_[s][4];
        }
        processOneBinScalar(0u, dcL, 0.0f, dcR, 0.0f, dcOut, nullIm);
        processOneBinScalar(static_cast<size_t>(halfN), nyL, 0.0f, nyR, 0.0f, nyOut, nullIm);
    } else {
        // Canonical ordered spectrum fallback (for non-4 PFFFT SIMD platforms)
        float* dcOut[kNumStreams];
        float* nyOut[kNumStreams];
        for (int s = 0; s < kNumStreams; ++s) {
            dcOut[s] = &specStream_[s][0];
            nyOut[s] = &specStream_[s][1];
        }
        processOneBinScalar(0u, specL_[0], 0.0f, specR_[0], 0.0f, dcOut, nullIm);
        for (int k = 1; k < halfN; ++k) {
            const size_t re = static_cast<size_t>(2 * k);
            const size_t im = re + 1u;
            float* oRe[kNumStreams];
            float* oIm[kNumStreams];
            for (int s = 0; s < kNumStreams; ++s) {
                oRe[s] = &specStream_[s][re];
                oIm[s] = &specStream_[s][im];
            }
            processOneBinScalar(static_cast<size_t>(k), specL_[re], specL_[im], specR_[re], specR_[im], oRe, oIm);
        }
        processOneBinScalar(static_cast<size_t>(halfN), specL_[1], 0.0f, specR_[1], 0.0f, nyOut, nullIm);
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
    const float prevAmbEq = ambEqGainSm_;
    if (!ambActive && std::abs(ambEqGainSm_ - 1.0f) < 1e-6f) {
        ambEqGainSm_ = 1.0f;
    } else if (!wasWideInited && wideInited_) {
        ambEqGainSm_ = tgtEqGain;
    } else {
        ambEqGainSm_ += aGain * (tgtEqGain - ambEqGainSm_);
    }
    lastFrameAmbSettled_ = (ambEqGainSm_ == prevAmbEq);
    const bool applyEqScale = (ambEqGainSm_ != 1.0f);

    // 3. Inverse FFTs + Zero-Padded Symmetric COLA OLA (skip Streams 5/6 cleanly when st <= 90 deg!)
    const int remain = nA - hopSize_;
    const int nActive = useRear ? kNumStreams : 5;
    const float* synWinPtr = useUnorderedPffft_ ? winSynScaled_.data() : winSyn_.data();
    const float gEq = applyEqScale ? ambEqGainSm_ : 1.0f;
    for (int s = 0; s < nActive; ++s) {
        if (useUnorderedPffft_) fft_.inverseUnorderedAligned(specStream_[s].data(), tmpTime_.data());
        else                    fft_.inverse(specStream_[s].data(), tmpTime_.data());
        float* olaPtr = ola_[s].data();
#if SPATIALSTAGE_HAS_X86_AVX2_KERNEL
        if (useAvx2_) {
            ws3oaOlaAccumAvx2(olaPtr, tmpTime_.data(), synWinPtr, gEq, nA);
        } else
#endif
        {
            const float* tPtr = tmpTime_.data();
            if (gEq != 1.0f) {
                for (int m = 0; m < nA; ++m) olaPtr[m] += tPtr[m] * (synWinPtr[m] * gEq);
            } else {
                for (int m = 0; m < nA; ++m) olaPtr[m] += tPtr[m] * synWinPtr[m];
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
                                      const SpatialParams& params, bool applyObrEq, bool is71Mode,
                                      float dirVocalExtra, const Sn3dGramSym19* customGram19,
                                      float autoSideOverrideDeg,
                                      const float* streamShGain7,
                                      float rearBrightDb) noexcept {
    updateArcGeometry(params, applyObrEq, is71Mode, autoSideOverrideDeg, streamShGain7);
    int inPos = 0;
    while (inPos < numSamples) {
        const int toCopy = std::min(numSamples - inPos, hopSize_ - inFill_);
        // Wrap-safe double-mirrored ring write -> contiguous anaSize_ window at inRing + inWrite_, zero memmove!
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
            processFrame(params, applyObrEq, dirVocalExtra, customGram19, rearBrightDb);
            inFill_ = 0;
        }
    }
}

void WideStage3OAUpmixer::processChunk3OA(const float* inL, const float* inR,
                                          float* const* outAmbientSH, float* const* outDirectSH,
                                          int numSamples, const SpatialParams& params,
                                          bool applyObrEq, float dirLowCal, float dirVocalExtra,
                                          float* const* outStreams7,
                                          const Sn3dGramSym19* customGram19,
                                          float autoSideOverrideDeg,
                                          const float* streamShGain7,
                                          float rearBrightDb) noexcept {
    runStftHops(inL, inR, numSamples, params, applyObrEq, /*is71Mode=*/false, dirVocalExtra,
                customGram19, autoSideOverrideDeg, streamShGain7, rearBrightDb);

    for (int q = 0; q < kNumSH; ++q) {
        std::memset(outAmbientSH[q], 0, sizeof(float) * static_cast<size_t>(numSamples));
        std::memset(outDirectSH[q],  0, sizeof(float) * static_cast<size_t>(numSamples));
    }
    if (outStreams7) {
        for (int s = 0; s < kNumStreams; ++s) {
            if (outStreams7[s]) std::memset(outStreams7[s], 0, sizeof(float) * static_cast<size_t>(numSamples));
        }
    }

    const int emit = std::min(numSamples, outAvail_);
    if (emit > 0) {
        if (outStreams7) {
            for (int s = 0; s < kNumStreams; ++s) {
                if (outStreams7[s]) {
                    std::memcpy(outStreams7[s], fifo_[s].data(), sizeof(float) * static_cast<size_t>(emit));
                }
            }
        }
        const auto& tgtSh = arcGeom_.sh;
        const float tgtVocDir = std::clamp(params.vocalDirectMix, 0.0f, 1.0f);
        const float tgtDirLowCal = std::clamp(dirLowCal, 0.5f, 2.0f);
        const float tgtDiffAmb = std::clamp(params.diffuseAmbientSend, 0.0f, 1.0f);

        if (!tdWeightsInited_) {
            std::memcpy(curSh_, tgtSh, sizeof(curSh_));
            curVocDirMix_ = tgtVocDir;
            curDirLowCal_ = tgtDirLowCal;
            curDiffAmbSend_ = tgtDiffAmb;
            tdWeightsInited_ = true;
        }

        float maxDiff = std::abs(tgtVocDir - curVocDirMix_)
                      + std::abs(tgtDirLowCal - curDirLowCal_)
                      + std::abs(tgtDiffAmb - curDiffAmbSend_);
        for (int s = 0; s < kNumStreams; ++s) {
            for (int q = 0; q < kNumSH; ++q) {
                maxDiff = std::max(maxDiff, std::abs(tgtSh[s][q] - curSh_[s][q]));
            }
        }

        const float* stPtr[kNumStreams];
        for (int s = 0; s < kNumStreams; ++s) stPtr[s] = fifo_[s].data();
        bool tdSettled = (maxDiff < 1e-5f);

        if (maxDiff < 1e-5f) {
            const float cAmb = 1.0f - curVocDirMix_;
            const float cDir = curVocDirMix_ * curDirLowCal_;
            const float dAmb = curDiffAmbSend_;
            const float dDir = 1.0f - curDiffAmbSend_;
            const bool needDir = (curVocDirMix_ > 1e-5f || dDir > 1e-5f);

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
#if SPATIALSTAGE_HAS_X86_AVX2_KERNEL
                if (useAvx2_) {
                    const float wq[kNumStreams] = { w0, w1, w2, w3, w4, w5, w6 };
                    ws3oaMix3OAAvx2(stPtr, wq, dstA, outDirectSH[q], cAmb, cDir, dAmb, dDir, needDir, emit);
                } else
#endif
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
            bool movedOnLastSample = false;
            for (int i = 0; i < emit; ++i) {
                const bool trackLast = (i == emit - 1);
                const float pV = curVocDirMix_, pD = curDirLowCal_, pA = curDiffAmbSend_;
                curVocDirMix_   += a * (tgtVocDir    - curVocDirMix_);
                if (std::abs(tgtVocDir - curVocDirMix_) < 1e-6f) curVocDirMix_ = tgtVocDir;
                curDirLowCal_   += a * (tgtDirLowCal - curDirLowCal_);
                if (std::abs(tgtDirLowCal - curDirLowCal_) < 1e-6f) curDirLowCal_ = tgtDirLowCal;
                curDiffAmbSend_ += a * (tgtDiffAmb   - curDiffAmbSend_);
                if (std::abs(tgtDiffAmb - curDiffAmbSend_) < 1e-6f) curDiffAmbSend_ = tgtDiffAmb;
                if (trackLast && (curVocDirMix_ != pV || curDirLowCal_ != pD || curDiffAmbSend_ != pA)) {
                    movedOnLastSample = true;
                }
                const float cAmb = 1.0f - curVocDirMix_;
                const float cDir = curVocDirMix_ * curDirLowCal_;
                const float dAmb = curDiffAmbSend_;
                const float dDir = 1.0f - curDiffAmbSend_;
                const float x0 = stPtr[0][i], x1 = stPtr[1][i], x2 = stPtr[2][i];
                const float x3 = stPtr[3][i], x4 = stPtr[4][i], x5 = stPtr[5][i], x6 = stPtr[6][i];

                for (int q = 0; q < kNumSH; ++q) {
                    for (int s = 0; s < kNumStreams; ++s) {
                        const float pS = curSh_[s][q];
                        curSh_[s][q] += a * (tgtSh[s][q] - curSh_[s][q]);
                        if (std::abs(tgtSh[s][q] - curSh_[s][q]) < 1e-6f) curSh_[s][q] = tgtSh[s][q];
                        if (trackLast && curSh_[s][q] != pS) movedOnLastSample = true;
                    }
                    const float vc = curSh_[0][q] * x0;
                    const float vs = curSh_[1][q] * x1 + curSh_[2][q] * x2
                                   + curSh_[3][q] * x3 + curSh_[4][q] * x4
                                   + curSh_[5][q] * x5 + curSh_[6][q] * x6;
                    outAmbientSH[q][i] = cAmb * vc + dAmb * vs;
                    outDirectSH[q][i]  = cDir * vc + dDir * vs;
                }
            }
            tdSettled = !movedOnLastSample;
        }
        lastBlockSettled_ = tdWeightsInited_ && tdSettled && lastFrameAmbSettled_;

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
                                         bool applyObrEq,
                                         const float* streamShGain7,
                                         float rearBrightDb) noexcept {
    runStftHops(inL, inR, numSamples, params, applyObrEq, /*is71Mode=*/true, 1.0f,
                nullptr, 0.0f, streamShGain7, rearBrightDb);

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
        bool tdSettled = (maxDiff < 1e-5f);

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
            bool movedOnLastSample = false;
            for (int i = 0; i < emit; ++i) {
                const bool trackLast = (i == emit - 1);
                const float x0 = stPtr[0][i], x1 = stPtr[1][i], x2 = stPtr[2][i];
                const float x3 = stPtr[3][i], x4 = stPtr[4][i], x5 = stPtr[5][i], x6 = stPtr[6][i];
                for (int c = 0; c < 7; ++c) {
                    for (int s = 0; s < kNumStreams; ++s) {
                        const float pS = curSpk7_[s][c];
                        curSpk7_[s][c] += a * (tgtSpk7[s][c] - curSpk7_[s][c]);
                        if (std::abs(tgtSpk7[s][c] - curSpk7_[s][c]) < 1e-6f) curSpk7_[s][c] = tgtSpk7[s][c];
                        if (trackLast && curSpk7_[s][c] != pS) movedOnLastSample = true;
                    }
                    outWin8[kDstSlot[c]][i] = curSpk7_[0][c] * x0 + curSpk7_[1][c] * x1 + curSpk7_[2][c] * x2
                                            + curSpk7_[3][c] * x3 + curSpk7_[4][c] * x4 + curSpk7_[5][c] * x5
                                            + curSpk7_[6][c] * x6;
                }
            }
            tdSettled = !movedOnLastSample;
        }
        lastBlockSettled_ = tdWeightsInited_ && tdSettled && lastFrameAmbSettled_;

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
                                  bool applyObrEq,
                                  float dirLowCal,
                                  float dirVocalExtra,
                                  float* const* outStreams7,
                                  const Sn3dGramSym19* customGram19,
                                  float autoSideOverrideDeg,
                                  const float* streamShGain7,
                                  float rearBrightDb) noexcept {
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
        float* st7Ptrs[kNumStreams] = {};
        if (outStreams7) {
            for (int s = 0; s < kNumStreams; ++s) {
                st7Ptrs[s] = outStreams7[s] ? (outStreams7[s] + off) : nullptr;
            }
        }
        processChunk3OA(inL + off, inR + off, ambPtrs, dirPtrs, nChunk, params, applyObrEq,
                        dirLowCal, dirVocalExtra, outStreams7 ? st7Ptrs : nullptr,
                        customGram19, autoSideOverrideDeg, streamShGain7, rearBrightDb);
    }

    if (radarOut) {
        std::memcpy(radarOut, radarSmooth_, sizeof(float) * kRadarSectors);
    }
}

void WideStage3OAUpmixer::processToWin71(const float* inL, const float* inR,
                                         float* const* outWin8, int numSamples,
                                         const SpatialParams& params,
                                         float* radarOut,
                                         bool applyObrEq,
                                         const float* streamShGain7,
                                         float rearBrightDb) noexcept {
    if (lastRenderMode_ == 0) reset();
    lastRenderMode_ = 1;

    for (int off = 0; off < numSamples; off += maxBlockSize_) {
        const int nChunk = std::min(maxBlockSize_, numSamples - off);
        float* winPtrs[8];
        for (int c = 0; c < 8; ++c) winPtrs[c] = outWin8[c] + off;
        processChunk71(inL + off, inR + off, winPtrs, nChunk, params, applyObrEq,
                       streamShGain7, rearBrightDb);
    }

    if (radarOut) {
        std::memcpy(radarOut, radarSmooth_, sizeof(float) * kRadarSectors);
    }
}

void WideStage3OAUpmixer::advanceSilentBlockRt(int numSamples, float* radarOut) noexcept {
    if (anaSize_ > 0) {
        inWrite_ = (inWrite_ + numSamples) % anaSize_;
    }
    const float tauRatio = static_cast<float>(numSamples) / std::max(1.0f, static_cast<float>(sampleRate_ * 0.015));
    const float aR = tauRatio / (1.0f + tauRatio);
    for (int s = 0; s < kRadarSectors; ++s) {
        radarSmooth_[s] += aR * (0.0f - radarSmooth_[s]);
    }
    if (radarOut) {
        std::memcpy(radarOut, radarSmooth_, sizeof(float) * kRadarSectors);
    }
}

}  // namespace spatial
