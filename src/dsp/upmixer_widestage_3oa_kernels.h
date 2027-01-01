#pragma once

// Pure-POD leaf kernel interface for WideStage3OAUpmixer AVX2+FMA dispatch.
// CRITICAL (MSVC COMDAT VEX leakage guard): This header MUST NOT include any STL,
// <cmath>, <algorithm>, templates, or inline floating-point functions so the
// /arch:AVX2 translation unit emits ZERO shared COMDAT symbols.

#include <cstddef>
#include <cstdint>

namespace spatial {

// Exact 19 pre-combined left-right mirror-symmetric 7x7 SN3D Gram scalars:
//   u_Maj = g0*e_0 + dMaj*e_{1+3} + e_k,   v_Min = g0*e_0 + dMin*e_{2+4} - b*e_k
//   where e_k = (0, k1, 0, k3, 0, k5, 0) on Major hemisphere.
struct Sn3dGramSym19 {
    float G00, G01, G03, G05;
    float G11, G13, G15;
    float G33, G35, G55;
    float G0D;   // G01 + G03
    float GDD;   // G11 + 2*G13 + G33
    float GDDx;  // G12 + 2*G14 + G34
    float G1D;   // G11 + G13  (same-side diffuse dot e_1)
    float G3D;   // G13 + G33  (same-side diffuse dot e_3)
    float G5D;   // G15 + G35  (same-side diffuse dot e_5)
    float Gdx1;  // G12 + G14  (opposite-side diffuse dot e_1)
    float Gdx3;  // G14 + G34  (opposite-side diffuse dot e_3)
    float Gdx5;  // G16 + G36  (opposite-side diffuse dot e_5)
};

struct UpmixerFrameKernelArgs {
    const float* specL;
    const float* specR;
    float* specSt[7];

    float* covLL;
    float* covRR;
    float* covLR;
    float* initedMask;    // 0.0f or all-1 bits (-NaN) for branchless blendv
    float* gSm[13];       // 0..6 = g[0..6], 7..12 = gCross[0..5]
    const float* rearAirSoa;
    const float* rearBrightSoa;
    const float* vocalBoostSoa;

    int nHalf;            // fftSize / 2 (power of 2 >= 512, divisible by 8)
    float tRear;
    float aCov;
    float aGain;
    float ambRaw;
    float peelExp;
    float rearAirScale;
    float rearBrightScale;
    float dirLiftSpan;
    float vocBoostSpan;   // vocBoostLin - 1.0f (0.0f when vocMix == 0)

    bool useRear;
    bool hasFrontSplit;   // tRear < 0.9999f
    bool defaultQuadPeel; // |peelExp - 2.0f| < 1e-4f
    bool hasRearAir;
    bool hasRearBright;
    bool hasVocBoost;
    bool useSoftGs;       // C^1 smooth Gram-Schmidt ramp [0.05, 0.15] (factory default ON)

    Sn3dGramSym19 gram;

    float* outRefE;
    float* outFgE;
    float* outLinE;
    float* outQuadE;
};

#if (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC)
#define SPATIALSTAGE_HAS_X86_AVX2_KERNEL 1
void ws3oaWindowCopyAvx2(const float* inRing, const float* winAna, float* tmpTime, int nA) noexcept;
void ws3oaProcessBinsAvx2(const UpmixerFrameKernelArgs& args) noexcept;
void ws3oaOlaAccumAvx2(float* olaPtr, const float* tmpTime, const float* winSynScaled,
                       float scale, int nA) noexcept;
void ws3oaMix3OAAvx2(const float* const stPtr[7], const float w[7],
                     float* dstAmb, float* dstDir,
                     float cAmb, float cDir, float dAmb, float dDir,
                     bool needDir, int emit) noexcept;

// 256-bit AVX2+FMA fused dual-ear complex MAC on PFFFT unordered real spectra (SIMD_SZ == 4, n % 16 == 0).
// Accumulates unscaled X * KL into accL and X * KR into accR (reads X once; caller scales by 1/N once before IFFT).
void pffftDualEarMac1Avx2(const float* x, const float* kL, const float* kR,
                          float* accL, float* accR, int n) noexcept;
void pffftDualEarMac2Avx2(const float* x0, const float* kL0, const float* kR0,
                          const float* x1, const float* kL1, const float* kR1,
                          float* accL, float* accR, int n) noexcept;
void pffftScaleDualEarAvx2(float* accL, float* accR, float scale, int n) noexcept;
#else
#define SPATIALSTAGE_HAS_X86_AVX2_KERNEL 0
#endif

}  // namespace spatial
