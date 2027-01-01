// Pure leaf AVX2+FMA SIMD kernels for WideStage3OAUpmixer.
// Compiled ONLY on x86_64/AMD64 with /arch:AVX2 (MSVC) or -mavx2 -mfma (GCC/Clang).
// ZERO STL / <cmath> / templates included to guarantee zero MSVC COMDAT VEX leakage.

#include "dsp/upmixer_widestage_3oa_kernels.h"

#if SPATIALSTAGE_HAS_X86_AVX2_KERNEL

#include <immintrin.h>

namespace spatial {

namespace {

inline __m256 avxClamp(__m256 x, __m256 lo, __m256 hi) noexcept {
    return _mm256_min_ps(hi, _mm256_max_ps(lo, x));
}

inline __m256 avxAbs(__m256 x) noexcept {
    return _mm256_andnot_ps(_mm256_set1_ps(-0.0f), x);
}

inline __m256 avxSmoothstep01(__m256 x) noexcept {
    const __m256 t = avxClamp(x, _mm256_setzero_ps(), _mm256_set1_ps(1.0f));
    const __m256 t2 = _mm256_mul_ps(t, t);
    return _mm256_mul_ps(t2, _mm256_fnmadd_ps(_mm256_set1_ps(2.0f), t, _mm256_set1_ps(3.0f)));
}

inline __m256 avxFastCosHalfPi(__m256 x) noexcept {
    const __m256 u = _mm256_mul_ps(x, x);
    __m256 p = _mm256_fmadd_ps(u, _mm256_set1_ps(0.00002348f), _mm256_set1_ps(-0.00138686f));
    p = _mm256_fmadd_ps(u, p, _mm256_set1_ps(0.04166567f));
    p = _mm256_fmadd_ps(u, p, _mm256_set1_ps(-0.49999992f));
    p = _mm256_fmadd_ps(u, p, _mm256_set1_ps(1.0f));
    return avxClamp(p, _mm256_setzero_ps(), _mm256_set1_ps(1.0f));
}

inline __m256 avxFastSinHalfPi(__m256 x) noexcept {
    const __m256 u = _mm256_mul_ps(x, x);
    __m256 p = _mm256_fmadd_ps(u, _mm256_set1_ps(-0.00018847f), _mm256_set1_ps(0.00832420f));
    p = _mm256_fmadd_ps(u, p, _mm256_set1_ps(-0.16666542f));
    p = _mm256_fmadd_ps(u, p, _mm256_set1_ps(1.0f));
    return avxClamp(_mm256_mul_ps(x, p), _mm256_setzero_ps(), _mm256_set1_ps(1.0f));
}

// Branchless bit-faithful AVX2 port of scalar fastPow01(u, p) with full exponent underflow guards.
inline __m256 avxFastPow01(__m256 u, __m256 p) noexcept {
    const __m256 vZero   = _mm256_setzero_ps();
    const __m256 vOne    = _mm256_set1_ps(1.0f);
    const __m256 vEps12  = _mm256_set1_ps(1e-12f);
    const __m256 uSafe   = avxClamp(u, vEps12, vOne);

    const __m256i bits = _mm256_castps_si256(uSafe);
    __m256i e = _mm256_sub_epi32(_mm256_and_si256(_mm256_srli_epi32(bits, 23), _mm256_set1_epi32(0xFF)),
                                 _mm256_set1_epi32(127));
    __m256 m = _mm256_castsi256_ps(_mm256_or_si256(_mm256_and_si256(bits, _mm256_set1_epi32(0x007FFFFF)),
                                                   _mm256_set1_epi32(0x3F800000)));
    const __m256 gt = _mm256_cmp_ps(m, _mm256_set1_ps(1.41421356f), _CMP_GT_OQ);
    m = _mm256_blendv_ps(m, _mm256_mul_ps(m, _mm256_set1_ps(0.5f)), gt);
    // gt lanes are -1 (0xFFFFFFFF), so subtracting adds +1 to e!
    e = _mm256_sub_epi32(e, _mm256_castps_si256(gt));

    const __m256 t  = _mm256_div_ps(_mm256_sub_ps(m, vOne), _mm256_add_ps(m, vOne));
    const __m256 t2 = _mm256_mul_ps(t, t);
    const __m256 polyL = _mm256_fmadd_ps(t2, _mm256_fmadd_ps(t2, _mm256_set1_ps(0.2f), _mm256_set1_ps(0.33333333f)), vOne);
    const __m256 log2u = _mm256_fmadd_ps(_mm256_mul_ps(_mm256_set1_ps(2.88539008f), t), polyL, _mm256_cvtepi32_ps(e));

    const __m256 y     = _mm256_mul_ps(p, log2u);
    const __m256 ySafe = _mm256_max_ps(y, _mm256_set1_ps(-40.0f));
    const __m256 vf    = _mm256_floor_ps(ySafe);
    const __m256i ki   = _mm256_cvtps_epi32(vf);
    const __m256 f     = _mm256_sub_ps(ySafe, vf);

    __m256 exp2f = _mm256_fmadd_ps(f, _mm256_set1_ps(0.00150408f), _mm256_set1_ps(0.00961813f));
    exp2f = _mm256_fmadd_ps(f, exp2f, _mm256_set1_ps(0.05550411f));
    exp2f = _mm256_fmadd_ps(f, exp2f, _mm256_set1_ps(0.24022650f));
    exp2f = _mm256_fmadd_ps(f, exp2f, _mm256_set1_ps(0.69314718f));
    exp2f = _mm256_fmadd_ps(f, exp2f, vOne);

    const __m256 scale = _mm256_castsi256_ps(_mm256_slli_epi32(_mm256_add_epi32(ki, _mm256_set1_epi32(127)), 23));
    __m256 res = _mm256_mul_ps(scale, exp2f);

    const __m256 zeroOut = _mm256_or_ps(_mm256_cmp_ps(u, vEps12, _CMP_LE_OQ),
                                        _mm256_cmp_ps(y, _mm256_set1_ps(-40.0f), _CMP_LT_OQ));
    res = _mm256_andnot_ps(zeroOut, res);
    res = _mm256_blendv_ps(res, vOne, _mm256_cmp_ps(u, vOne, _CMP_GE_OQ));
    return res;
}

inline float hsum256(__m256 v) noexcept {
    const __m128 hi = _mm256_extractf128_ps(v, 1);
    const __m128 lo = _mm256_castps256_ps128(v);
    __m128 s = _mm_add_ps(lo, hi);
    s = _mm_add_ps(s, _mm_movehl_ps(s, s));
    s = _mm_add_ss(s, _mm_shuffle_ps(s, s, 1));
    return _mm_cvtss_f32(s);
}

// De-interleave two PFFFT [Re4, Im4] blocks (16 floats) into 8-wide Re and Im vectors.
inline void loadPffftReIm8(const float* src16, __m256& outRe, __m256& outIm) noexcept {
    const __m256 v0 = _mm256_load_ps(src16);
    const __m256 v1 = _mm256_load_ps(src16 + 8);
    outRe = _mm256_permute2f128_ps(v0, v1, 0x20);
    outIm = _mm256_permute2f128_ps(v0, v1, 0x31);
}

// Re-interleave 8-wide Re and Im vectors back into two PFFFT [Re4, Im4] blocks (16 floats).
inline void storePffftReIm8(float* dst16, __m256 re, __m256 im) noexcept {
    _mm256_store_ps(dst16,     _mm256_permute2f128_ps(re, im, 0x20));
    _mm256_store_ps(dst16 + 8, _mm256_permute2f128_ps(re, im, 0x31));
}

}  // namespace

void ws3oaWindowCopyAvx2(const float* inRing, const float* winAna, float* tmpTime, int nA) noexcept {
    int i = 0;
    for (; i + 8 <= nA; i += 8) {
        _mm256_store_ps(tmpTime + i, _mm256_mul_ps(_mm256_loadu_ps(inRing + i), _mm256_load_ps(winAna + i)));
    }
    for (; i < nA; ++i) {
        tmpTime[i] = inRing[i] * winAna[i];
    }
}

void ws3oaOlaAccumAvx2(float* olaPtr, const float* tmpTime, const float* winSynScaled,
                       float scale, int nA) noexcept {
    int m = 0;
    if (scale == 1.0f) {
        for (; m + 8 <= nA; m += 8) {
            const __m256 acc = _mm256_load_ps(olaPtr + m);
            _mm256_store_ps(olaPtr + m, _mm256_fmadd_ps(_mm256_load_ps(tmpTime + m), _mm256_load_ps(winSynScaled + m), acc));
        }
        for (; m < nA; ++m) olaPtr[m] += tmpTime[m] * winSynScaled[m];
    } else {
        const __m256 vSc = _mm256_set1_ps(scale);
        for (; m + 8 <= nA; m += 8) {
            const __m256 acc = _mm256_load_ps(olaPtr + m);
            const __m256 w   = _mm256_mul_ps(_mm256_load_ps(winSynScaled + m), vSc);
            _mm256_store_ps(olaPtr + m, _mm256_fmadd_ps(_mm256_load_ps(tmpTime + m), w, acc));
        }
        for (; m < nA; ++m) olaPtr[m] += tmpTime[m] * (winSynScaled[m] * scale);
    }
}

void ws3oaMix3OAAvx2(const float* const stPtr[7], const float w[7],
                     float* dstAmb, float* dstDir,
                     float cAmb, float cDir, float dAmb, float dDir,
                     bool needDir, int emit) noexcept {
    const __m256 w0 = _mm256_set1_ps(w[0]);
    const __m256 w1 = _mm256_set1_ps(w[1]), w2 = _mm256_set1_ps(w[2]);
    const __m256 w3 = _mm256_set1_ps(w[3]), w4 = _mm256_set1_ps(w[4]);
    const __m256 w5 = _mm256_set1_ps(w[5]), w6 = _mm256_set1_ps(w[6]);

    int i = 0;
    if (!needDir) {
        for (; i + 8 <= emit; i += 8) {
            __m256 a = _mm256_mul_ps(w0, _mm256_loadu_ps(stPtr[0] + i));
            a = _mm256_fmadd_ps(w1, _mm256_loadu_ps(stPtr[1] + i), a);
            a = _mm256_fmadd_ps(w2, _mm256_loadu_ps(stPtr[2] + i), a);
            a = _mm256_fmadd_ps(w3, _mm256_loadu_ps(stPtr[3] + i), a);
            a = _mm256_fmadd_ps(w4, _mm256_loadu_ps(stPtr[4] + i), a);
            a = _mm256_fmadd_ps(w5, _mm256_loadu_ps(stPtr[5] + i), a);
            a = _mm256_fmadd_ps(w6, _mm256_loadu_ps(stPtr[6] + i), a);
            _mm256_storeu_ps(dstAmb + i, a);
        }
        for (; i < emit; ++i) {
            dstAmb[i] = w[0] * stPtr[0][i]
                      + w[1] * stPtr[1][i] + w[2] * stPtr[2][i]
                      + w[3] * stPtr[3][i] + w[4] * stPtr[4][i]
                      + w[5] * stPtr[5][i] + w[6] * stPtr[6][i];
        }
    } else {
        const __m256 vCA = _mm256_set1_ps(cAmb), vCD = _mm256_set1_ps(cDir);
        const __m256 vDA = _mm256_set1_ps(dAmb), vDD = _mm256_set1_ps(dDir);
        for (; i + 8 <= emit; i += 8) {
            const __m256 vc = _mm256_mul_ps(w0, _mm256_loadu_ps(stPtr[0] + i));
            __m256 vs = _mm256_mul_ps(w1, _mm256_loadu_ps(stPtr[1] + i));
            vs = _mm256_fmadd_ps(w2, _mm256_loadu_ps(stPtr[2] + i), vs);
            vs = _mm256_fmadd_ps(w3, _mm256_loadu_ps(stPtr[3] + i), vs);
            vs = _mm256_fmadd_ps(w4, _mm256_loadu_ps(stPtr[4] + i), vs);
            vs = _mm256_fmadd_ps(w5, _mm256_loadu_ps(stPtr[5] + i), vs);
            vs = _mm256_fmadd_ps(w6, _mm256_loadu_ps(stPtr[6] + i), vs);
            _mm256_storeu_ps(dstAmb + i, _mm256_fmadd_ps(vCA, vc, _mm256_mul_ps(vDA, vs)));
            _mm256_storeu_ps(dstDir + i, _mm256_fmadd_ps(vCD, vc, _mm256_mul_ps(vDD, vs)));
        }
        for (; i < emit; ++i) {
            const float vc = w[0] * stPtr[0][i];
            const float vs = w[1] * stPtr[1][i] + w[2] * stPtr[2][i]
                           + w[3] * stPtr[3][i] + w[4] * stPtr[4][i]
                           + w[5] * stPtr[5][i] + w[6] * stPtr[6][i];
            dstAmb[i] = cAmb * vc + dAmb * vs;
            dstDir[i] = cDir * vc + dDir * vs;
        }
    }
}

void ws3oaProcessBinsAvx2(const UpmixerFrameKernelArgs& args) noexcept {
    const int nGroups8 = args.nHalf >> 3;
    const __m256 vZero     = _mm256_setzero_ps();
    const __m256 vOne      = _mm256_set1_ps(1.0f);
    const __m256 vTwo      = _mm256_set1_ps(2.0f);
    const __m256 vFour     = _mm256_set1_ps(4.0f);
    const __m256 vEps30    = _mm256_set1_ps(1e-30f);
    const __m256 vEps24    = _mm256_set1_ps(1e-24f);
    const __m256 vEps18    = _mm256_set1_ps(1e-18f);
    const __m256 vEps12    = _mm256_set1_ps(1e-12f);
    const __m256 vInvSqrt2 = _mm256_set1_ps(0.70710678118654752440f);
    const __m256 vHalfPi   = _mm256_set1_ps(1.57079632679489661923f);
    const __m256 vPt05     = _mm256_set1_ps(0.05f);
    const __m256 vTen      = _mm256_set1_ps(10.0f);
    const __m256 vGnMin    = _mm256_set1_ps(0.35f);
    const __m256 vGnMax    = _mm256_set1_ps(2.0f);

    const __m256 vTRear       = _mm256_set1_ps(args.tRear);
    const __m256 vOneMinusTR  = _mm256_set1_ps(1.0f - args.tRear);
    const __m256 vACov        = _mm256_set1_ps(args.aCov);
    const __m256 vAGain       = _mm256_set1_ps(args.aGain);
    const __m256 vDAmb        = _mm256_set1_ps(args.ambRaw - 1.0f);
    const __m256 vPeelExp      = _mm256_set1_ps(args.peelExp);
    const __m256 vRearAirSc    = _mm256_set1_ps(args.rearAirScale);
    const __m256 vRearBrightSc = _mm256_set1_ps(args.rearBrightScale);
    const __m256 vDirSpan      = _mm256_set1_ps(args.dirLiftSpan);
    const __m256 vVocSpan     = _mm256_set1_ps(args.vocBoostSpan);
    const __m256 kMaskLanes17 = _mm256_castsi256_ps(_mm256_setr_epi32(0, -1, -1, -1, -1, -1, -1, -1));

    const Sn3dGramSym19& G = args.gram;
    const __m256 vG00  = _mm256_set1_ps(G.G00),  vG01 = _mm256_set1_ps(G.G01),  vG03 = _mm256_set1_ps(G.G03),  vG05 = _mm256_set1_ps(G.G05);
    const __m256 vG11  = _mm256_set1_ps(G.G11),  vG13 = _mm256_set1_ps(G.G13),  vG15 = _mm256_set1_ps(G.G15);
    const __m256 vG33  = _mm256_set1_ps(G.G33),  vG35 = _mm256_set1_ps(G.G35),  vG55 = _mm256_set1_ps(G.G55);
    const __m256 vG0D  = _mm256_set1_ps(G.G0D),  vGDD = _mm256_set1_ps(G.GDD),  vGDDx = _mm256_set1_ps(G.GDDx);
    const __m256 vG1D  = _mm256_set1_ps(G.G1D),  vG3D = _mm256_set1_ps(G.G3D),  vG5D  = _mm256_set1_ps(G.G5D);
    const __m256 vGdx1 = _mm256_set1_ps(G.Gdx1), vGdx3 = _mm256_set1_ps(G.Gdx3), vGdx5 = _mm256_set1_ps(G.Gdx5);

    const bool useRear         = args.useRear;
    const bool hasFrontSplit   = args.hasFrontSplit;
    const bool defaultQuadPeel = args.defaultQuadPeel;
    const bool hasRearAir      = args.hasRearAir;
    const bool hasRearBright   = args.hasRearBright;
    const bool hasVocBoost     = args.hasVocBoost;
    const bool useSoftGs       = args.useSoftGs;

    __m256 accRefE  = vZero;
    __m256 accFgE   = vZero;
    __m256 accLinE  = vZero;
    __m256 accQuadE = vZero;

    for (int p = 0; p < nGroups8; ++p) {
        const int off = p << 4; // 16 floats = 2 PFFFT [Re4, Im4] blocks
        const int bi  = p << 3; // 8 SoA bin indices

        __m256 lRe, lIm, rRe, rIm;
        loadPffftReIm8(args.specL + off, lRe, lIm);
        loadPffftReIm8(args.specR + off, rRe, rIm);

        // Group 0 lane 0 holds (DC, Nyquist) real bins; zero it before bin math so state/moments stay untouched!
        if (p == 0) {
            lRe = _mm256_and_ps(lRe, kMaskLanes17);
            lIm = _mm256_and_ps(lIm, kMaskLanes17);
            rRe = _mm256_and_ps(rRe, kMaskLanes17);
            rIm = _mm256_and_ps(rIm, kMaskLanes17);
        }

        const __m256 pL2  = _mm256_fmadd_ps(lRe, lRe, _mm256_mul_ps(lIm, lIm));
        const __m256 pR2  = _mm256_fmadd_ps(rRe, rRe, _mm256_mul_ps(rIm, rIm));
        const __m256 pIn  = _mm256_add_ps(pL2, pR2);
        const __m256 mAct = _mm256_cmp_ps(pIn, vEps24, _CMP_GT_OQ);

        if (_mm256_movemask_ps(mAct) != 0) {
            const __m256 reLR  = _mm256_fmadd_ps(lRe, rRe, _mm256_mul_ps(lIm, rIm));
            const __m256 initM = _mm256_load_ps(args.initedMask + bi);

            // (a) 50 ms per-bin covariance EMA (active bins only)
            const __m256 oldLL = _mm256_load_ps(args.covLL + bi);
            const __m256 oldRR = _mm256_load_ps(args.covRR + bi);
            const __m256 oldLR = _mm256_load_ps(args.covLR + bi);

            const __m256 emaLL = _mm256_fmadd_ps(vACov, _mm256_sub_ps(pL2,  oldLL), oldLL);
            const __m256 emaRR = _mm256_fmadd_ps(vACov, _mm256_sub_ps(pR2,  oldRR), oldRR);
            const __m256 emaLR = _mm256_fmadd_ps(vACov, _mm256_sub_ps(reLR, oldLR), oldLR);

            const __m256 newLL = _mm256_blendv_ps(oldLL, _mm256_blendv_ps(pL2,  emaLL, initM), mAct);
            const __m256 newRR = _mm256_blendv_ps(oldRR, _mm256_blendv_ps(pR2,  emaRR, initM), mAct);
            const __m256 newLR = _mm256_blendv_ps(oldLR, _mm256_blendv_ps(reLR, emaLR, initM), mAct);
            _mm256_store_ps(args.covLL + bi, newLL);
            _mm256_store_ps(args.covRR + bi, newRR);
            _mm256_store_ps(args.covLR + bi, newLR);

            const __m256 sLL    = _mm256_max_ps(vZero, newLL);
            const __m256 sRR    = _mm256_max_ps(vZero, newRR);
            const __m256 sLRPos = _mm256_max_ps(vZero, newLR);
            const __m256 mscPos = avxClamp(_mm256_div_ps(_mm256_mul_ps(sLRPos, sLRPos),
                                                         _mm256_fmadd_ps(sLL, sRR, vEps24)), vZero, vOne);
            const __m256 uBar   = _mm256_div_ps(avxAbs(_mm256_sub_ps(sLL, sRR)),
                                                _mm256_add_ps(_mm256_add_ps(sLL, sRR), vEps24));
            const __m256 uBar2  = _mm256_mul_ps(uBar, uBar);
            const __m256 betaL  = avxClamp(_mm256_div_ps(sLRPos, _mm256_add_ps(sRR, vEps24)), vZero, vOne);
            const __m256 betaR  = avxClamp(_mm256_div_ps(sLRPos, _mm256_add_ps(sLL, vEps24)), vZero, vOne);

            // (b) Anti-phase-guarded center extraction C_0 & residuals
            const __m256 mL   = _mm256_sqrt_ps(pL2);
            const __m256 mR   = _mm256_sqrt_ps(pR2);
            const __m256 mLmR = _mm256_mul_ps(mL, mR);
            const __m256 cosP = _mm256_and_ps(_mm256_cmp_ps(mLmR, vEps18, _CMP_GT_OQ),
                                              avxClamp(_mm256_div_ps(reLR, _mm256_max_ps(mLmR, vEps18)), vZero, vOne));
            const __m256 omc  = _mm256_sub_ps(vOne, cosP);
            const __m256 gPhi = _mm256_fnmadd_ps(omc, omc, vOne);

            const __m256 sumRe = _mm256_add_ps(lRe, rRe);
            const __m256 sumIm = _mm256_add_ps(lIm, rIm);
            const __m256 mSum  = _mm256_sqrt_ps(_mm256_fmadd_ps(sumRe, sumRe, _mm256_mul_ps(sumIm, sumIm)));
            const __m256 cMag0 = _mm256_mul_ps(_mm256_min_ps(mL, mR), gPhi);
            const __m256 a0    = _mm256_and_ps(_mm256_cmp_ps(mSum, vEps18, _CMP_GT_OQ),
                                               _mm256_div_ps(cMag0, _mm256_max_ps(mSum, vEps18)));
            const __m256 cRe0  = _mm256_mul_ps(sumRe, a0);
            const __m256 cIm0  = _mm256_mul_ps(sumIm, a0);

            const __m256 lrRe  = _mm256_sub_ps(lRe, cRe0), lrIm = _mm256_sub_ps(lIm, cIm0);
            const __m256 rrRe  = _mm256_sub_ps(rRe, cRe0), rrIm = _mm256_sub_ps(rIm, cIm0);
            const __m256 mLres = _mm256_sqrt_ps(_mm256_fmadd_ps(lrRe, lrRe, _mm256_mul_ps(lrIm, lrIm)));
            const __m256 mRres = _mm256_sqrt_ps(_mm256_fmadd_ps(rrRe, rrRe, _mm256_mul_ps(rrIm, rrIm)));

            // (c) Canonical (Maj, Min) symmetry fold + rear-arc-gated center peeling
            const __m256 maskL   = _mm256_cmp_ps(mLres, mRres, _CMP_GE_OQ);
            const __m256 mMajRes = _mm256_max_ps(mLres, mRres);
            const __m256 mDiff   = _mm256_min_ps(mLres, mRres);
            const __m256 delta   = _mm256_sub_ps(mMajRes, mDiff);

            __m256 strip = vZero;
            if (useRear) {
                const __m256 rRaw = _mm256_div_ps(delta, _mm256_max_ps(cMag0, vEps30));
                const __m256 r    = _mm256_min_ps(rRaw, vOne);
                const __m256 rp   = defaultQuadPeel ? _mm256_mul_ps(r, r) : avxFastPow01(r, vPeelExp);
                const __m256 validS = _mm256_and_ps(_mm256_cmp_ps(cMag0, vEps18, _CMP_GT_OQ),
                                                    _mm256_cmp_ps(delta, vEps18, _CMP_GT_OQ));
                strip = _mm256_and_ps(validS, _mm256_mul_ps(_mm256_mul_ps(cMag0, rp), vTRear));
            }
            const __m256 cMag = _mm256_max_ps(vZero, _mm256_sub_ps(cMag0, strip));

            // (d) Exact Pythagorean 3-anchor allocation + Wiener/Gram-Schmidt orthogonal basis
            const __m256 totAmp = _mm256_add_ps(_mm256_add_ps(cMag0, _mm256_add_ps(mLres, mRres)), vEps18);
            const __m256 d      = avxClamp(_mm256_div_ps(delta, totAmp), vZero, vOne);
            const __m256 d2     = _mm256_mul_ps(d, d);

            __m256 dRem = delta;
            __m256 d5   = vZero;
            if (useRear) {
                const __m256 aRear = _mm256_mul_ps(vHalfPi, _mm256_mul_ps(d2, vTRear));
                dRem = _mm256_mul_ps(delta, avxFastCosHalfPi(aRear));
                d5   = _mm256_mul_ps(delta, avxFastSinHalfPi(aRear));
            }
            __m256 d1 = vZero;
            __m256 d3 = dRem;
            if (hasFrontSplit) {
                const __m256 aFront = _mm256_mul_ps(vHalfPi, _mm256_fmadd_ps(vOneMinusTR, d2, vTRear));
                d1 = _mm256_mul_ps(dRem, avxFastCosHalfPi(aFront));
                d3 = _mm256_mul_ps(dRem, avxFastSinHalfPi(aFront));
            }

            const __m256 g0    = _mm256_and_ps(_mm256_cmp_ps(mSum, vEps12, _CMP_GT_OQ),
                                               _mm256_div_ps(cMag, _mm256_max_ps(mSum, vEps12)));
            const __m256 invML = _mm256_and_ps(_mm256_cmp_ps(mL, vEps12, _CMP_GT_OQ),
                                               _mm256_div_ps(vOne, _mm256_max_ps(mL, vEps12)));
            const __m256 invMR = _mm256_and_ps(_mm256_cmp_ps(mR, vEps12, _CMP_GT_OQ),
                                               _mm256_div_ps(vOne, _mm256_max_ps(mR, vEps12)));

            const __m256 majRe   = _mm256_blendv_ps(rRe, lRe, maskL);
            const __m256 majIm   = _mm256_blendv_ps(rIm, lIm, maskL);
            const __m256 minRe   = _mm256_blendv_ps(lRe, rRe, maskL);
            const __m256 minIm   = _mm256_blendv_ps(lIm, rIm, maskL);
            const __m256 mMaj    = _mm256_blendv_ps(mR, mL, maskL);
            const __m256 invMMaj = _mm256_blendv_ps(invMR, invML, maskL);
            const __m256 invMMin = _mm256_blendv_ps(invML, invMR, maskL);
            const __m256 betaM   = _mm256_blendv_ps(betaR, betaL, maskL);

            const __m256 pRe      = _mm256_fnmadd_ps(betaM, minRe, majRe);
            const __m256 pIm      = _mm256_fnmadd_ps(betaM, minIm, majIm);
            const __m256 mPerpRaw = _mm256_sqrt_ps(_mm256_fmadd_ps(pRe, pRe, _mm256_mul_ps(pIm, pIm)));
            __m256 bM, invP;
            if (useSoftGs) {
                const __m256 wGs = avxSmoothstep01(_mm256_mul_ps(
                    _mm256_fnmadd_ps(vPt05, mMaj, mPerpRaw),
                    _mm256_mul_ps(vTen, invMMaj)));
                bM = _mm256_mul_ps(betaM, wGs);
                const __m256 eRe = _mm256_fnmadd_ps(bM, minRe, majRe);
                const __m256 eIm = _mm256_fnmadd_ps(bM, minIm, majIm);
                const __m256 mPerpEff = _mm256_sqrt_ps(_mm256_fmadd_ps(eRe, eRe, _mm256_mul_ps(eIm, eIm)));
                const __m256 effOk = _mm256_and_ps(_mm256_cmp_ps(wGs, vZero, _CMP_GT_OQ),
                                                   _mm256_cmp_ps(mPerpEff, vEps12, _CMP_GT_OQ));
                invP = _mm256_blendv_ps(invMMaj,
                                        _mm256_div_ps(vOne, _mm256_max_ps(mPerpEff, vEps12)),
                                        effOk);
            } else {
                const __m256 perpOk = _mm256_cmp_ps(mPerpRaw, _mm256_mul_ps(vPt05, mMaj), _CMP_GT_OQ);
                bM   = _mm256_and_ps(perpOk, betaM);
                invP = _mm256_blendv_ps(invMMaj,
                                        _mm256_div_ps(vOne, _mm256_max_ps(mPerpRaw, vEps30)),
                                        _mm256_cmp_ps(bM, vZero, _CMP_GT_OQ));
            }

            const __m256 k1 = _mm256_mul_ps(_mm256_add_ps(strip, d1), invP);
            const __m256 k3 = _mm256_mul_ps(d3, invP);
            const __m256 k5 = _mm256_mul_ps(d5, invP);
            const __m256 mDiffSide = _mm256_mul_ps(mDiff, vInvSqrt2);
            const __m256 dMaj = _mm256_mul_ps(mDiffSide, invMMaj);
            const __m256 dMin = _mm256_mul_ps(mDiffSide, invMMin);

            // (e) Exact 19-scalar 4-basis 7x7 SN3D Gram power conservation (distinguishing sDmk vs sDxk!)
            const __m256 s0k  = _mm256_fmadd_ps(k1, vG01,  _mm256_fmadd_ps(k3, vG03,  _mm256_mul_ps(k5, vG05)));
            const __m256 sDmk = _mm256_fmadd_ps(k1, vG1D,  _mm256_fmadd_ps(k3, vG3D,  _mm256_mul_ps(k5, vG5D)));
            const __m256 sDxk = _mm256_fmadd_ps(k1, vGdx1, _mm256_fmadd_ps(k3, vGdx3, _mm256_mul_ps(k5, vGdx5)));
            const __m256 sKK  = _mm256_fmadd_ps(k1, _mm256_fmadd_ps(k1, vG11, _mm256_mul_ps(vTwo, _mm256_fmadd_ps(k3, vG13, _mm256_mul_ps(k5, vG15)))),
                                _mm256_fmadd_ps(k3, _mm256_fmadd_ps(k3, vG33, _mm256_mul_ps(vTwo, _mm256_mul_ps(k5, vG35))),
                                                _mm256_mul_ps(_mm256_mul_ps(k5, k5), vG55)));
            const __m256 g0sq = _mm256_mul_ps(_mm256_mul_ps(g0, g0), vG00);

            const __m256 qMaj = _mm256_fmadd_ps(vTwo, _mm256_fmadd_ps(g0, _mm256_fmadd_ps(dMaj, vG0D, s0k), _mm256_mul_ps(dMaj, sDmk)),
                                _mm256_add_ps(_mm256_fmadd_ps(_mm256_mul_ps(dMaj, dMaj), vGDD, g0sq), sKK));
            const __m256 qMin = _mm256_fmadd_ps(vTwo, _mm256_fnmadd_ps(bM, _mm256_fmadd_ps(g0, s0k, _mm256_mul_ps(dMin, sDxk)),
                                                                       _mm256_mul_ps(_mm256_mul_ps(g0, dMin), vG0D)),
                                _mm256_fmadd_ps(_mm256_mul_ps(bM, bM), sKK,
                                                _mm256_fmadd_ps(_mm256_mul_ps(dMin, dMin), vGDD, g0sq)));
            const __m256 qX   = _mm256_add_ps(
                                    _mm256_fnmadd_ps(bM, _mm256_fmadd_ps(dMaj, sDmk, sKK),
                                                     _mm256_fmadd_ps(_mm256_mul_ps(dMaj, dMin), vGDDx, g0sq)),
                                    _mm256_fmadd_ps(g0, _mm256_fmadd_ps(_mm256_add_ps(dMaj, dMin), vG0D,
                                                                        _mm256_mul_ps(_mm256_sub_ps(vOne, bM), s0k)),
                                                    _mm256_mul_ps(dMin, sDxk)));

            const __m256 pMaj2 = _mm256_blendv_ps(pR2, pL2, maskL);
            const __m256 pMin2 = _mm256_blendv_ps(pL2, pR2, maskL);
            const __m256 pOut  = _mm256_fmadd_ps(qMaj, pMaj2,
                                 _mm256_fmadd_ps(qMin, pMin2,
                                                 _mm256_mul_ps(vTwo, _mm256_mul_ps(qX, _mm256_max_ps(vZero, reLR)))));
            const __m256 gN    = _mm256_blendv_ps(vOne,
                                     avxClamp(_mm256_sqrt_ps(_mm256_div_ps(pIn, _mm256_max_ps(pOut, vEps24))), vGnMin, vGnMax),
                                     _mm256_cmp_ps(pOut, vEps24, _CMP_GT_OQ));

            // (f) Orthogonal user controls outside gN + wideband equal-loudness moments (masked by mAct!)
            const __m256 dirLift = _mm256_fmadd_ps(d, vDirSpan, vOne);
            const __m256 wSide   = _mm256_sub_ps(vOne, uBar2);
            const __m256 fBg     = _mm256_mul_ps(_mm256_sub_ps(vOne, mscPos), wSide);
            const __m256 ambMul  = _mm256_fmadd_ps(wSide, vDAmb, vOne);
            const __m256 cAmb    = _mm256_fmadd_ps(fBg,   vDAmb, vOne);
            const __m256 sideSc  = _mm256_mul_ps(_mm256_mul_ps(gN, dirLift), ambMul);
            __m256 rearSc        = hasRearAir
                ? _mm256_mul_ps(sideSc, _mm256_fmadd_ps(vRearAirSc, _mm256_load_ps(args.rearAirSoa + bi), vOne))
                : sideSc;
            if (hasRearBright) {
                rearSc = _mm256_mul_ps(rearSc, _mm256_fmadd_ps(vRearBrightSc, _mm256_load_ps(args.rearBrightSoa + bi), vOne));
            }

            const __m256 cAmp = _mm256_mul_ps(_mm256_mul_ps(g0, mSum), gN);
            const __m256 pC0  = _mm256_min_ps(pIn, _mm256_mul_ps(cAmp, cAmp));
            const __m256 pS0  = _mm256_mul_ps(_mm256_sub_ps(pIn, pC0), _mm256_mul_ps(dirLift, dirLift));
            const __m256 eRef = _mm256_add_ps(pC0, pS0);
            accRefE  = _mm256_add_ps(accRefE,  _mm256_and_ps(mAct, eRef));
            accFgE   = _mm256_add_ps(accFgE,   _mm256_and_ps(mAct, _mm256_mul_ps(eRef, _mm256_sub_ps(vOne, fBg))));
            accLinE  = _mm256_add_ps(accLinE,  _mm256_and_ps(mAct, _mm256_fmadd_ps(pC0, fBg, _mm256_mul_ps(pS0, wSide))));
            accQuadE = _mm256_add_ps(accQuadE, _mm256_and_ps(mAct, _mm256_fmadd_ps(pC0, _mm256_mul_ps(fBg, fBg),
                                                                                   _mm256_mul_ps(pS0, _mm256_mul_ps(wSide, wSide)))));

            // Optional Stage 2 coherence-gated vocal clarity lift (outside gN & frameRefE, inside 3 ms EMA)
            __m256 vocMul = vOne;
            if (hasVocBoost) {
                const __m256 vGate = _mm256_mul_ps(avxSmoothstep01(_mm256_mul_ps(mscPos, vFour)),
                                                   _mm256_load_ps(args.vocalBoostSoa + bi));
                vocMul = _mm256_fmadd_ps(vGate, vVocSpan, vOne);
            }

            // Route (Maj, Min) back to (L, R) + 3 ms EMA (active bins only)
            const __m256 negBmSide = _mm256_mul_ps(_mm256_sub_ps(vZero, bM), sideSc);
            const __m256 g1Maj = _mm256_mul_ps(_mm256_add_ps(dMaj, k1), sideSc);
            const __m256 g3Maj = _mm256_mul_ps(_mm256_add_ps(dMaj, k3), sideSc);
            const __m256 gMinD = _mm256_mul_ps(dMin, sideSc);
            const __m256 c1    = _mm256_mul_ps(k1, negBmSide);
            const __m256 c3    = _mm256_mul_ps(k3, negBmSide);

            __m256 cg[13];
            cg[0]  = _mm256_mul_ps(_mm256_mul_ps(_mm256_mul_ps(g0, gN), cAmb), vocMul);
            cg[1]  = _mm256_blendv_ps(gMinD, g1Maj, maskL);
            cg[2]  = _mm256_blendv_ps(g1Maj, gMinD, maskL);
            cg[3]  = _mm256_blendv_ps(gMinD, g3Maj, maskL);
            cg[4]  = _mm256_blendv_ps(g3Maj, gMinD, maskL);
            cg[7]  = _mm256_and_ps(maskL, c1);
            cg[8]  = _mm256_andnot_ps(maskL, c1);
            cg[9]  = _mm256_and_ps(maskL, c3);
            cg[10] = _mm256_andnot_ps(maskL, c3);

            if (useRear) {
                const __m256 negBmRear = _mm256_mul_ps(_mm256_sub_ps(vZero, bM), rearSc);
                const __m256 g5Maj     = _mm256_mul_ps(k5, rearSc);
                const __m256 c5        = _mm256_mul_ps(k5, negBmRear);
                cg[5]  = _mm256_and_ps(maskL, g5Maj);
                cg[6]  = _mm256_andnot_ps(maskL, g5Maj);
                cg[11] = _mm256_and_ps(maskL, c5);
                cg[12] = _mm256_andnot_ps(maskL, c5);
            } else {
                cg[5] = cg[6] = cg[11] = cg[12] = vZero;
            }

            for (int s = 0; s < 13; ++s) {
                const __m256 oldG = _mm256_load_ps(args.gSm[s] + bi);
                const __m256 emaG = _mm256_fmadd_ps(vAGain, _mm256_sub_ps(cg[s], oldG), oldG);
                const __m256 nxtG = _mm256_blendv_ps(oldG, _mm256_blendv_ps(cg[s], emaG, initM), mAct);
                _mm256_store_ps(args.gSm[s] + bi, nxtG);
            }
            _mm256_store_ps(args.initedMask + bi, _mm256_or_ps(initM, mAct));
        }

        // Unconditionally apply smoothed gains (even on inactive/quiet lanes) and store in PFFFT layout!
        {
            const __m256 s0 = _mm256_load_ps(args.gSm[0] + bi);
            storePffftReIm8(args.specSt[0] + off,
                            _mm256_mul_ps(s0, _mm256_add_ps(lRe, rRe)),
                            _mm256_mul_ps(s0, _mm256_add_ps(lIm, rIm)));
        }
        {
            const __m256 g1 = _mm256_load_ps(args.gSm[1] + bi), c0 = _mm256_load_ps(args.gSm[7] + bi);
            storePffftReIm8(args.specSt[1] + off,
                            _mm256_fmadd_ps(g1, lRe, _mm256_mul_ps(c0, rRe)),
                            _mm256_fmadd_ps(g1, lIm, _mm256_mul_ps(c0, rIm)));
        }
        {
            const __m256 g2 = _mm256_load_ps(args.gSm[2] + bi), c1 = _mm256_load_ps(args.gSm[8] + bi);
            storePffftReIm8(args.specSt[2] + off,
                            _mm256_fmadd_ps(c1, lRe, _mm256_mul_ps(g2, rRe)),
                            _mm256_fmadd_ps(c1, lIm, _mm256_mul_ps(g2, rIm)));
        }
        {
            const __m256 g3 = _mm256_load_ps(args.gSm[3] + bi), c2 = _mm256_load_ps(args.gSm[9] + bi);
            storePffftReIm8(args.specSt[3] + off,
                            _mm256_fmadd_ps(g3, lRe, _mm256_mul_ps(c2, rRe)),
                            _mm256_fmadd_ps(g3, lIm, _mm256_mul_ps(c2, rIm)));
        }
        {
            const __m256 g4 = _mm256_load_ps(args.gSm[4] + bi), c3 = _mm256_load_ps(args.gSm[10] + bi);
            storePffftReIm8(args.specSt[4] + off,
                            _mm256_fmadd_ps(c3, lRe, _mm256_mul_ps(g4, rRe)),
                            _mm256_fmadd_ps(c3, lIm, _mm256_mul_ps(g4, rIm)));
        }
        if (useRear) {
            const __m256 g5 = _mm256_load_ps(args.gSm[5] + bi), c4 = _mm256_load_ps(args.gSm[11] + bi);
            storePffftReIm8(args.specSt[5] + off,
                            _mm256_fmadd_ps(g5, lRe, _mm256_mul_ps(c4, rRe)),
                            _mm256_fmadd_ps(g5, lIm, _mm256_mul_ps(c4, rIm)));
            const __m256 g6 = _mm256_load_ps(args.gSm[6] + bi), c5 = _mm256_load_ps(args.gSm[12] + bi);
            storePffftReIm8(args.specSt[6] + off,
                            _mm256_fmadd_ps(c5, lRe, _mm256_mul_ps(g6, rRe)),
                            _mm256_fmadd_ps(c5, lIm, _mm256_mul_ps(g6, rIm)));
        }
    }

    *args.outRefE  += hsum256(accRefE);
    *args.outFgE   += hsum256(accFgE);
    *args.outLinE  += hsum256(accLinE);
    *args.outQuadE += hsum256(accQuadE);
}

void pffftDualEarMac1Avx2(const float* x, const float* kL, const float* kR,
                          float* accL, float* accR, int n) noexcept {
    const float oldL0 = accL[0], oldL4 = accL[4];
    const float oldR0 = accR[0], oldR4 = accR[4];
    const __m256 vSignLow = _mm256_setr_ps(-0.0f, -0.0f, -0.0f, -0.0f, +0.0f, +0.0f, +0.0f, +0.0f);

    for (int i = 0; i < n; i += 8) {
        __m256 aL = _mm256_load_ps(accL + i);
        __m256 aR = _mm256_load_ps(accR + i);

        const __m256 xRi = _mm256_load_ps(x + i);
        const __m256 xIr = _mm256_permute2f128_ps(xRi, xRi, 0x01);
        const __m256 xNiPr = _mm256_xor_ps(xIr, vSignLow);

        const __m256 kLRr = _mm256_broadcast_ps(reinterpret_cast<const __m128*>(kL + i));
        const __m256 kLIi = _mm256_broadcast_ps(reinterpret_cast<const __m128*>(kL + i + 4));
        aL = _mm256_fmadd_ps(xRi, kLRr, aL);
        aL = _mm256_fmadd_ps(xNiPr, kLIi, aL);

        const __m256 kRRr = _mm256_broadcast_ps(reinterpret_cast<const __m128*>(kR + i));
        const __m256 kRIi = _mm256_broadcast_ps(reinterpret_cast<const __m128*>(kR + i + 4));
        aR = _mm256_fmadd_ps(xRi, kRRr, aR);
        aR = _mm256_fmadd_ps(xNiPr, kRIi, aR);

        _mm256_store_ps(accL + i, aL);
        _mm256_store_ps(accR + i, aR);
    }

    accL[0] = oldL0 + x[0] * kL[0];
    accL[4] = oldL4 + x[4] * kL[4];
    accR[0] = oldR0 + x[0] * kR[0];
    accR[4] = oldR4 + x[4] * kR[4];
}

void pffftDualEarMac2Avx2(const float* x0, const float* kL0, const float* kR0,
                          const float* x1, const float* kL1, const float* kR1,
                          float* accL, float* accR, int n) noexcept {
    const float oldL0 = accL[0], oldL4 = accL[4];
    const float oldR0 = accR[0], oldR4 = accR[4];
    const __m256 vSignLow = _mm256_setr_ps(-0.0f, -0.0f, -0.0f, -0.0f, +0.0f, +0.0f, +0.0f, +0.0f);

    for (int i = 0; i < n; i += 8) {
        __m256 aL = _mm256_load_ps(accL + i);
        __m256 aR = _mm256_load_ps(accR + i);

        {
            const __m256 xRi = _mm256_load_ps(x0 + i);
            const __m256 xIr = _mm256_permute2f128_ps(xRi, xRi, 0x01);
            const __m256 xNiPr = _mm256_xor_ps(xIr, vSignLow);

            const __m256 kLRr = _mm256_broadcast_ps(reinterpret_cast<const __m128*>(kL0 + i));
            const __m256 kLIi = _mm256_broadcast_ps(reinterpret_cast<const __m128*>(kL0 + i + 4));
            aL = _mm256_fmadd_ps(xRi, kLRr, aL);
            aL = _mm256_fmadd_ps(xNiPr, kLIi, aL);

            const __m256 kRRr = _mm256_broadcast_ps(reinterpret_cast<const __m128*>(kR0 + i));
            const __m256 kRIi = _mm256_broadcast_ps(reinterpret_cast<const __m128*>(kR0 + i + 4));
            aR = _mm256_fmadd_ps(xRi, kRRr, aR);
            aR = _mm256_fmadd_ps(xNiPr, kRIi, aR);
        }
        {
            const __m256 xRi = _mm256_load_ps(x1 + i);
            const __m256 xIr = _mm256_permute2f128_ps(xRi, xRi, 0x01);
            const __m256 xNiPr = _mm256_xor_ps(xIr, vSignLow);

            const __m256 kLRr = _mm256_broadcast_ps(reinterpret_cast<const __m128*>(kL1 + i));
            const __m256 kLIi = _mm256_broadcast_ps(reinterpret_cast<const __m128*>(kL1 + i + 4));
            aL = _mm256_fmadd_ps(xRi, kLRr, aL);
            aL = _mm256_fmadd_ps(xNiPr, kLIi, aL);

            const __m256 kRRr = _mm256_broadcast_ps(reinterpret_cast<const __m128*>(kR1 + i));
            const __m256 kRIi = _mm256_broadcast_ps(reinterpret_cast<const __m128*>(kR1 + i + 4));
            aR = _mm256_fmadd_ps(xRi, kRRr, aR);
            aR = _mm256_fmadd_ps(xNiPr, kRIi, aR);
        }

        _mm256_store_ps(accL + i, aL);
        _mm256_store_ps(accR + i, aR);
    }

    accL[0] = oldL0 + x0[0] * kL0[0] + x1[0] * kL1[0];
    accL[4] = oldL4 + x0[4] * kL0[4] + x1[4] * kL1[4];
    accR[0] = oldR0 + x0[0] * kR0[0] + x1[0] * kR1[0];
    accR[4] = oldR4 + x0[4] * kR0[4] + x1[4] * kR1[4];
}

void pffftScaleDualEarAvx2(float* accL, float* accR, float scale, int n) noexcept {
    const __m256 vS = _mm256_set1_ps(scale);
    for (int i = 0; i < n; i += 16) {
        _mm256_store_ps(accL + i,     _mm256_mul_ps(_mm256_load_ps(accL + i),     vS));
        _mm256_store_ps(accL + i + 8, _mm256_mul_ps(_mm256_load_ps(accL + i + 8), vS));
        _mm256_store_ps(accR + i,     _mm256_mul_ps(_mm256_load_ps(accR + i),     vS));
        _mm256_store_ps(accR + i + 8, _mm256_mul_ps(_mm256_load_ps(accR + i + 8), vS));
    }
}

}  // namespace spatial

#endif  // SPATIALSTAGE_HAS_X86_AVX2_KERNEL
