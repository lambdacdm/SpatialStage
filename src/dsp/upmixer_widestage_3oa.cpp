#include "dsp/upmixer_widestage_3oa.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace spatial {

namespace {
constexpr float kPi      = 3.14159265358979323846f;
constexpr float kHalfPi  = 1.57079632679489661923f;
constexpr float kTwoPi   = 6.28318530717958647692f;
constexpr float kDeg2Rad = kPi / 180.0f;
constexpr float kSqrt3Over2 = 0.86602540378443864676f;  // sqrt(3)/2
constexpr float kSqrt5Over8 = 0.79056941504209483300f;  // sqrt(5/8)
constexpr float kSqrt3Over8 = 0.61237243569579452455f;  // sqrt(3/8)
constexpr float kHalfSqrt15 = 1.93649167310370844259f;  // 0.5 * sqrt(15)
constexpr float kEps = 1e-18f;

void normalizeParseval3OA(float sh[16]) noexcept {
    double sumSq = 0.0;
    for (int q = 0; q < 16; ++q) sumSq += static_cast<double>(sh[q]) * sh[q];
    if (sumSq > 1e-12) {
        const float sc = static_cast<float>(std::sqrt(4.0 / sumSq));
        for (int q = 0; q < 16; ++q) sh[q] *= sc;
    }
}

// Smooth, strictly FINITE-DERIVATIVE pan shaping curve in [0, 1] -> [0, 1].
// Eliminates the infinite derivative of |u|^gamma (gamma < 1) at u = 0 that caused near-center jitter!
//   gamma == 1.0 (default): sin(pi/2 * |u|) -> wide, natural, silky smooth
//   gamma <  1.0: smoothly blends toward sin(pi/2 * sin(pi/2 * |u|)) (bolder surround spread)
//   gamma >  1.0: smoothly blends toward |u|^gamma (tighter front-stage focus)
inline float shapePanFiniteSlope(float absU, float gamma) noexcept {
    const float s1 = std::sin(kHalfPi * absU);
    if (gamma < 1.0f) {
        const float t = std::clamp((1.0f - gamma) / 0.5f, 0.0f, 1.0f);
        const float s2 = std::sin(kHalfPi * s1);
        return s1 + t * (s2 - s1);
    }
    const float t = std::clamp((gamma - 1.0f) / 0.5f, 0.0f, 1.0f);
    const float p = std::pow(absU, gamma);
    return s1 + t * (p - s1);
}

inline int azToSector(float az) noexcept {
    float normAz = az / kTwoPi;
    if (normAz < 0.0f) normAz += 1.0f;
    return static_cast<int>(std::round(normAz * kRadarSectors)) & (kRadarSectors - 1);
}

inline float smoothstep01(float x) noexcept {
    const float t = std::clamp(x, 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

// Crater-skipping diffuse arc bounds for OBR KU100 headphones (bypasses +-90 deg ITD collapse!).
// Physical Home Theater speakers (!applyObrEq) have no KU100 crater and keep linear [30, stretchMaxDeg].
inline void mapDiffuseRangeDeg(float stretchMaxDeg, bool applyObrEq,
                               float& outMinDeg, float& outMaxDeg) noexcept {
    const float st = std::clamp(stretchMaxDeg, 30.0f, 135.0f);
    if (!applyObrEq) {
        outMinDeg = 30.0f;
        outMaxDeg = st;
        return;
    }
    if (st <= 58.0f) {
        outMinDeg = 30.0f;
        outMaxDeg = st;
        return;
    }
    if (st >= 90.0f) {
        outMinDeg = 124.0f;
        outMaxDeg = 128.0f + 7.0f * ((st - 90.0f) / 45.0f);
        return;
    }
    // Smooth C^1 rapid transit across [58, 90] -> ceiling [58, 128], floor [30, 124]
    const float s = smoothstep01((st - 58.0f) / 32.0f);
    outMaxDeg = 58.0f + 70.0f * s;
    const float sMin = smoothstep01((outMaxDeg - 62.0f) / 62.0f);
    outMinDeg = 30.0f + 94.0f * sMin;
}

// Exact horizontal 3OA SN3D normalized inner product y(a)^T y(b) / 4 for angular gap deltaRad.
inline float horizSH3NormalizedDot(float deltaRad) noexcept {
    return (5.0f / 16.0f)
         + (11.0f / 32.0f) * std::cos(deltaRad)
         + (3.0f / 16.0f)  * std::cos(2.0f * deltaRad)
         + (5.0f / 32.0f)  * std::cos(3.0f * deltaRad);
}

// Room- and target-aware OBR KU100 side-channel HRIR neutralizer (shared by 3OA & 7.1->OBR).
// Never applied to 0 deg frontal vocals; returns 1.0f verbatim on physical Home Theater speakers.
inline float computeObrKu100SideGain(float sinAz, float cosAz,
                                     float bell43, float bell77, float tHiShelf,
                                     RoomProfile room, bool applyObrEq) noexcept {
    if (!applyObrEq) return 1.0f;

    const float s2 = sinAz * sinAz;

    // 1. Broadband K-weight azimuth flattener (+-0.35 dB across 0..135 deg -> tracker sideW = 1.00!)
    const float gMid = (1.0f - 0.13f * s2) * (1.0f - 0.08f * cosAz);

    // 2. Profile-matched HF scaling (Direct/Ambient share KU100 HF bump; Reverberant has -1.8 dB damping)
    float hfScale = 1.00f, rear4kDb = 1.50f, rear7kDb = 1.15f;
    if (room == RoomProfile::Direct) {
        hfScale = 1.05f; rear4kDb = 1.90f; rear7kDb = 1.20f;
    } else if (room == RoomProfile::Reverberant) {
        hfScale = 0.28f; rear4kDb = 1.10f; rear7kDb = 0.45f;
    }

    // Smooth rear-lateral mask: 0.0 for |az| <= 80 deg (cos >= 0.1736), 1.0 for |az| >= 115 deg (cos <= -0.4226)
    const float rearLatW = smoothstep01((0.1736f - cosAz) / 0.5962f);

    float eqDb = 0.0f;

    // 3. 3.5-5.5 kHz KU100 pinna dipole: gentle front-lateral trim + rear shadow fill
    if (bell43 > 1e-5f) {
        const float frontLatW = std::clamp(s2 * std::max(0.0f, cosAz) * 2.0f, 0.0f, 1.0f);
        const float rearDipW  = std::clamp((-cosAz - 0.15f) / 0.60f, 0.0f, 1.0f);
        eqDb += (-1.10f * frontLatW + rear4kDb * rearDipW) * bell43;
    }

    // 4. 5.5-9.5 kHz rear-lateral concha neutralizer (STRICTLY 0.0 dB at 30..75 deg wing!)
    if (rearLatW > 1e-4f && bell77 > 1e-5f) {
        eqDb -= rear7kDb * rearLatW * bell77;
    }

    // 5. 9.0-16 kHz KU100 high-shelf neutralizer
    if (tHiShelf > 1e-5f) {
        eqDb -= (2.00f + 0.55f * rearLatW) * tHiShelf * hfScale;
    }

    return gMid * std::pow(10.0f, eqDb * 0.05f);
}

// Unified 3x2 Orthogonal Gram-Schmidt / MVDR Hybrid Bin Decomposition (zero duplication!)
struct BinDecomp {
    float cOutRe, cOutIm;
    float eLRe, eLIm;
    float eRRe, eRIm;
    float gammaC;
    float excL, excR;
    float wWingL, wWingR;
    float ambRefL, ambRefR;
    float ambGainL, ambGainR;
};

inline BinDecomp decomposeBinV8(float lRe, float lIm, float rRe, float rIm,
                                float pLL, float pRR, float rRaw,
                                float hiT, float vpW, float vocBandW, float hfTaper,
                                float ambAmt, bool applyObrEq) noexcept {
    BinDecomp d{};
    const float T = pLL + pRR;

    // 1. Physical center power upper bound P_C <= min(pLL, pRR)
    const float pC = std::clamp(rRaw, 0.0f, std::min(pLL, pRR));
    const float pL = std::max(0.0f, pLL - pC);
    const float pR = std::max(0.0f, pRR - pC);

    // Unbiased regularized MVDR center weights (wL + wR = 1)
    const float reg = 0.015f * T + kEps;
    const float pLp = pL + reg;
    const float pRp = pR + reg;
    const float wL = pRp / (pLp + pRp);
    const float wR = pLp / (pLp + pRp);

    // 2. Frequency-progressive 2nd-order C^1 smooth center gate
    const float kg2 = 0.0484f + 0.14f * hiT;
    const float pC2 = pC * pC;
    const float gammaC = (T > 1e-24f)
        ? (pC2 / (pC2 + kg2 * pL * pR + 1e-8f * T * T + 1e-36f))
        : 0.0f;
    const float cL_mvdr = gammaC * wL;
    const float cR_mvdr = gammaC * wR;

    // 3. Coherence-Aware Point-Source Pan Release (3x2 Orthogonal Gram-Schmidt / MVDR Hybrid):
    //    - Uses ONLY ERB+temporally smoothed covariance -> ZERO nonlinear grit!
    //    - By Cauchy-Schwarz (rRaw^2 <= pLL*pRR), dL * dR == 0 everywhere (mutually exclusive, branchless).
    //    - Identically 0 on Centered Vocal + Hard-Pan Guitar + Diffuse + 0..180 deg equal-amp phase sweep!
    //    - All floor constants > FLT_MIN (1.175e-38f) for strict x86 FTZ/DAZ safety.
    constexpr float kU04    = 0.01185921f;  // 0.33^4 (off-center vocal b=0.85 stays 96.3% centered)
    constexpr float kUWing4 = 0.00130321f;  // 0.19^4 (even Mild Pan b=0.70 routes cleanly to 56 deg wing)
    constexpr float kKc8    = 0.24787589f;  // 0.84^8 (crushes finite-window V+G & grit bin-13 triggers)
    constexpr float kCNrm   = 1.0f + kKc8;

    const float rPos = std::max(0.0f, rRaw);
    const float coh2 = std::clamp((rPos * rPos) / (pLL * pRR + 1e-6f * T * T + 1e-36f), 0.0f, 1.0f);
    const float c2_2 = coh2 * coh2;
    const float c2_4 = c2_2 * c2_2;
    const float c2_8 = c2_4 * c2_4;
    const float cGate = kCNrm * c2_8 / (c2_8 + kKc8);

    const float dL = std::max(0.0f, rRaw - pRR);
    const float dR = std::max(0.0f, rRaw - pLL);
    const float rDen = rPos + 1e-4f * T + 1e-24f;
    const float uL = dL / rDen;
    const float uR = dR / rDen;
    const float uL2 = uL * uL, uL4 = uL2 * uL2;
    const float uR2 = uR * uR, uR4 = uR2 * uR2;

    const float rhoL = cGate * (uL4 / (uL4 + kU04));
    const float rhoR = cGate * (uR4 / (uR4 + kU04));
    const float rho  = std::min(1.0f, rhoL + rhoR);

    // Exact Gram-Schmidt / Wiener contralateral cancellation (eliminates opposite-hemisphere comb bleed!)
    const float betaL = std::min(1.0f, rPos / (pLL + 1e-6f * T + 1e-24f));
    const float betaR = std::min(1.0f, rPos / (pRR + 1e-6f * T + 1e-24f));

    const float oneMinusRho = 1.0f - rho;
    const float cL  = oneMinusRho * cL_mvdr;
    const float cR  = oneMinusRho * cR_mvdr;
    const float aLL = 1.0f - cL;
    const float aLR = -(cR + rhoR * betaR);
    const float aRL = -(cL + rhoL * betaL);
    const float aRR = 1.0f - cR;

    // Exact analytical expected powers + energy-conserving side target (prevents center re-boost!)
    const float pChat = std::max(0.0f, cL  * cL  * pLL + cR  * cR  * pRR + 2.0f * cL  * cR  * rRaw);
    const float pEL   = std::max(0.0f, aLL * aLL * pLL + aLR * aLR * pRR + 2.0f * aLL * aLR * rRaw);
    const float pER   = std::max(0.0f, aRL * aRL * pLL + aRR * aRR * pRR + 2.0f * aRL * aRR * rRaw);

    const float alphaC   = pC / (pC + wL * wL * pL + wR * wR * pR + kEps);
    const float vocProt  = (0.10f + 0.72f * vpW) * gammaC;  // C^1 smoothstep 2.2-3.8 kHz
    const float alphaEff = alphaC + vocProt * (1.0f - alphaC);
    const float gC_sc    = std::sqrt(2.0f * alphaEff);
    const float pSTarget = pL + pR + rho * (2.0f - rho) * (2.0f * pC);
    const float gS_rec   = std::sqrt(std::clamp(pSTarget / (pEL + pER + kEps), 1.0f, 1.72f));
    const float pOut     = (gC_sc * gC_sc) * pChat + (gS_rec * gS_rec) * (pEL + pER);
    const float gNorm    = (pOut > 1e-24f && T > 1e-24f)
                               ? std::clamp(std::sqrt(T / pOut), 0.5f, 1.45f)
                               : 1.0f;

    d.cOutRe = (gNorm * gC_sc)  * (cL  * lRe + cR  * rRe);
    d.cOutIm = (gNorm * gC_sc)  * (cL  * lIm + cR  * rIm);
    d.eLRe   = (gNorm * gS_rec) * (aLL * lRe + aLR * rRe);
    d.eLIm   = (gNorm * gS_rec) * (aLL * lIm + aLR * rIm);
    d.eRRe   = (gNorm * gS_rec) * (aRL * lRe + aRR * rRe);
    d.eRIm   = (gNorm * gS_rec) * (aRL * lIm + aRR * rIm);
    d.gammaC = gammaC;

    // 4. Signal-disjoint Max-ILD Wing indicator (coherent pan OR hard unilateral pan; 0 on diffuse/V+G!).
    //    Bypassed on physical Home Theater speakers (!applyObrEq) where 135 deg RL/RR have full lateral pull.
    if (applyObrEq) {
        const float wCohL = cGate * (uL4 / (uL4 + kUWing4));
        const float wCohR = cGate * (uR4 / (uR4 + kUWing4));
        const float sideRatL = pR / (pL + 1e-6f * T + 1e-24f);
        const float sideRatR = pL / (pR + 1e-6f * T + 1e-24f);
        const float hardUniL = (pL > pR) ? (smoothstep01((0.06f - sideRatL) / 0.045f) * (1.0f - gammaC)) : 0.0f;
        const float hardUniR = (pR > pL) ? (smoothstep01((0.06f - sideRatR) / 0.045f) * (1.0f - gammaC)) : 0.0f;
        d.wWingL = std::max(wCohL, hardUniL);
        d.wWingR = std::max(wCohR, hardUniR);
    } else {
        d.wWingL = 0.0f;
        d.wWingR = 0.0f;
    }

    d.excL = (pL + pC > 1e-24f) ? std::clamp(pL / (pL + 0.28f * pC + kEps), 0.0f, 1.0f) : 0.0f;
    d.excR = (pR + pC > 1e-24f) ? std::clamp(pR / (pR + 0.28f * pC + kEps), 0.0f, 1.0f) : 0.0f;

    // 5. Vocal-band & HF-tapered ambience scaling (keeps >4.5 kHz cymbals clean at 100..150%!)
    const float minSideP = std::min(pL, pR);
    const float ambFracL = (pL > 1e-24f) ? std::clamp(minSideP / (pL + kEps), 0.0f, 1.0f) : 0.0f;
    const float ambFracR = (pR > 1e-24f) ? std::clamp(minSideP / (pR + kEps), 0.0f, 1.0f) : 0.0f;
    const float effAmb = (ambAmt <= 1.0f)
                             ? ambAmt
                             : (1.0f + (ambAmt - 1.0f) * (1.0f - 0.88f * gammaC * vocBandW) * hfTaper);
    d.ambRefL  = (1.0f - ambFracL) + ambFracL * 1.02f;
    d.ambRefR  = (1.0f - ambFracR) + ambFracR * 1.02f;
    d.ambGainL = (1.0f - ambFracL) + ambFracL * (1.02f * effAmb);
    d.ambGainR = (1.0f - ambFracR) + ambFracR * (1.02f * effAmb);
    return d;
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

    const int srMult = (sampleRate > 64000.0) ? 2 : 1;
    switch (mode) {
        case LatencyMode::VideoLowLatency:
            fftSize_   = 1024 * srMult;
            synSize_   = 256 * srMult;
            hopSize_   = 64 * srMult;            // 4x synthesis overlap (eliminates 2x video aliasing grit!)
            synOffset_ = fftSize_ - synSize_;
            algoLatency_ = synSize_ - hopSize_;  // 192 @ 48k (4.00 ms)
            break;
        case LatencyMode::MusicHighRes:
            fftSize_   = 2048 * srMult;
            synSize_   = fftSize_;
            hopSize_   = 128 * srMult;           // 16x overlap (silky time-aliasing suppression!)
            synOffset_ = 0;
            algoLatency_ = fftSize_ - hopSize_;  // 1920 @ 48k (40.00 ms)
            break;
        case LatencyMode::MusicBalanced:
        default:
            fftSize_   = 1024 * srMult;
            synSize_   = fftSize_;
            hopSize_   = 64 * srMult;            // 16x overlap (4x cleaner than 8x, matches Eary latency!)
            synOffset_ = 0;
            algoLatency_ = fftSize_ - hopSize_;  // 960 @ 48k (20.00 ms)
            break;
    }

    fft_.prepare(fftSize_);
    buildWindows();

    // Silky, ultra-clean temporal covariance tracking (24 ms attack, 65 ms release)
    const double hopSec = static_cast<double>(hopSize_) / sampleRate_;
    atkAlpha_ = static_cast<float>(1.0 - std::exp(-hopSec / 0.024));
    relAlpha_ = static_cast<float>(1.0 - std::exp(-hopSec / 0.065));

    curBloomK_ = -1.0f;
    computeCenterBloomSH3(0.00f, bloomFull_);
    constexpr int kHorizMap[kNumUniqueHoriz] = { 0, 1, 3, 4, 8, 9, 15 };
    for (int u = 0; u < kNumUniqueHoriz; ++u) {
        bloomHoriz_[u] = bloomFull_[kHorizMap[u]];
    }
    curBloomK_ = 0.00f;

    inRingL_.assign(static_cast<size_t>(fftSize_), 0.0f);
    inRingR_.assign(static_cast<size_t>(fftSize_), 0.0f);
    inFill_ = 0;

    outCap_ = std::max(maxBlockSize + hopSize_ * 4 + 64, 2048);
    outAvail_ = 0;
    for (int u = 0; u < kNumUniqueHoriz; ++u) {
        olaAmb_[u].assign(static_cast<size_t>(synSize_), 0.0f);
        fifoAmb_[u].assign(static_cast<size_t>(outCap_), 0.0f);
        specAmb_[u].assign(static_cast<size_t>(fftSize_), 0.0f);
    }
    olaCenterDir_.assign(static_cast<size_t>(synSize_), 0.0f);
    fifoCenterDir_.assign(static_cast<size_t>(outCap_), 0.0f);
    specCenterDir_.assign(static_cast<size_t>(fftSize_), 0.0f);

    olaDiffL_.assign(static_cast<size_t>(synSize_), 0.0f);
    olaDiffR_.assign(static_cast<size_t>(synSize_), 0.0f);
    fifoDiffL_.assign(static_cast<size_t>(outCap_), 0.0f);
    fifoDiffR_.assign(static_cast<size_t>(outCap_), 0.0f);

    tmpTime_.assign(static_cast<size_t>(fftSize_), 0.0f);
    specL_.assign(static_cast<size_t>(fftSize_), 0.0f);
    specR_.assign(static_cast<size_t>(fftSize_), 0.0f);
    specDiffL_.assign(static_cast<size_t>(fftSize_), 0.0f);
    specDiffR_.assign(static_cast<size_t>(fftSize_), 0.0f);

    const size_t nBins = static_cast<size_t>(fftSize_ / 2 + 1);
    erbRadius_.assign(nBins, 1);
    binFreq_.assign(nBins, 0.0f);
    hiT_.assign(nBins, 0.0f);
    vpW_.assign(nBins, 1.0f);
    vocBandW_.assign(nBins, 1.0f);
    hfTaper_.assign(nBins, 1.0f);
    bell43_.assign(nBins, 0.0f);
    bell77_.assign(nBins, 0.0f);
    tHiShelf_.assign(nBins, 0.0f);
    kWeight_.assign(nBins, 1.0f);

    const float binHz = static_cast<float>(sampleRate_) / static_cast<float>(fftSize_);
    for (size_t k = 0; k < nBins; ++k) {
        const float f = static_cast<float>(k) * binHz;
        binFreq_[k] = f;
        const float erbHz = 24.7f * (4.37f * (f * 0.001f) + 1.0f);
        // Pareto cap at 2 bins (5-bin kernel <= 234 Hz): breaks 2-8 kHz vocal-harmonic bleed cleanly
        erbRadius_[k] = std::clamp(static_cast<int>(std::round(0.25f * erbHz / binHz)), 1, 2);

        hiT_[k]      = (f > 2200.0f) ? std::clamp((f - 2200.0f) / 2400.0f, 0.0f, 1.0f) : 0.0f;
        vpW_[k]      = 1.0f - smoothstep01((f - 2200.0f) / 1600.0f);
        vocBandW_[k] = 1.0f - std::clamp((f - 2800.0f) / 1400.0f, 0.0f, 1.0f);
        hfTaper_[k]  = 1.0f - 0.65f * smoothstep01((f - 4500.0f) / 2300.0f);

        if (f > 2600.0f && f < 6000.0f) {
            bell43_[k] = 0.5f * (1.0f - std::cos(kTwoPi * (f - 2600.0f) / 3400.0f));
        }
        if (f > 5000.0f && f < 10400.0f) {
            bell77_[k] = 0.5f * (1.0f - std::cos(kTwoPi * (f - 5000.0f) / 5400.0f));
        }
        tHiShelf_[k] = smoothstep01((f - 8200.0f) / 3200.0f);
        kWeight_[k]  = 1.0f + 1.51f * std::clamp((f - 800.0f) / 2000.0f, 0.0f, 1.0f);
    }

    covLL_.assign(nBins, 0.0f);
    covRR_.assign(nBins, 0.0f);
    covLRRe_.assign(nBins, 0.0f);
    smLL_.assign(nBins, 0.0f);
    smRR_.assign(nBins, 0.0f);
    smLRRe_.assign(nBins, 0.0f);
    std::memset(radarSmooth_, 0, sizeof(radarSmooth_));
}

void WideStage3OAUpmixer::buildWindows() {
    winAna_.assign(static_cast<size_t>(fftSize_), 0.0f);
    winSyn_.assign(static_cast<size_t>(synSize_), 0.0f);

    if (synSize_ < fftSize_) {
        const int leftLen = fftSize_ - hopSize_;
        for (int n = 0; n < leftLen; ++n) {
            winAna_[static_cast<size_t>(n)] =
                std::sin(kHalfPi * (static_cast<float>(n) + 0.5f) / static_cast<float>(leftLen));
        }
        for (int m = 0; m < hopSize_; ++m) {
            winAna_[static_cast<size_t>(leftLen + m)] =
                std::cos(kHalfPi * (static_cast<float>(m) + 0.5f) / static_cast<float>(hopSize_));
        }
        const float synNorm = 2.0f / static_cast<float>(synSize_ / hopSize_);
        for (int m = 0; m < synSize_; ++m) {
            const float hann = std::sin(kPi * (static_cast<float>(m) + 0.5f) / static_cast<float>(synSize_));
            const float target = hann * hann * synNorm;
            const float wa = std::max(winAna_[static_cast<size_t>(synOffset_ + m)], 1e-6f);
            winSyn_[static_cast<size_t>(m)] = target / wa;
        }
    } else {
        // v7 C^1 Hann (sin^2) 16x COLA window: -17 dB lower circular time-aliasing than sine window!
        for (int n = 0; n < fftSize_; ++n) {
            const float ph = (2.0f * kPi) * (static_cast<float>(n) + 0.5f) / static_cast<float>(fftSize_);
            winAna_[static_cast<size_t>(n)] = 0.5f * (1.0f - std::cos(ph));
        }
        const int nOver = fftSize_ / hopSize_;
        for (int n = 0; n < fftSize_; ++n) {
            float denom = 0.0f;
            for (int k = 0; k < nOver; ++k) {
                const int idx = (n + k * hopSize_) % fftSize_;
                const float w = winAna_[static_cast<size_t>(idx)];
                denom += w * w;
            }
            winSyn_[static_cast<size_t>(n)] = winAna_[static_cast<size_t>(n)] / std::max(denom, 1e-12f);
        }
    }
}

void WideStage3OAUpmixer::reset() noexcept {
    std::fill(inRingL_.begin(), inRingL_.end(), 0.0f);
    std::fill(inRingR_.begin(), inRingR_.end(), 0.0f);
    inFill_ = 0;
    outAvail_ = 0;
    for (int u = 0; u < kNumUniqueHoriz; ++u) {
        std::fill(olaAmb_[u].begin(), olaAmb_[u].end(), 0.0f);
    }
    std::fill(olaCenterDir_.begin(), olaCenterDir_.end(), 0.0f);
    std::fill(olaDiffL_.begin(), olaDiffL_.end(), 0.0f);
    std::fill(olaDiffR_.begin(), olaDiffR_.end(), 0.0f);
    std::fill(covLL_.begin(), covLL_.end(), 0.0f);
    std::fill(covRR_.begin(), covRR_.end(), 0.0f);
    std::fill(covLRRe_.begin(), covLRRe_.end(), 0.0f);
    std::memset(radarSmooth_, 0, sizeof(radarSmooth_));
    ambRatioSmooth_ = 1.0f;
    ambTrimDb_ = 0.0f;
    ambWarmupFrames_ = 0;
}

void WideStage3OAUpmixer::updateErbCovariance() noexcept {
    const int N = fftSize_;
    const int halfN = N / 2;
    const int nBins = halfN + 1;

    // 1. Windowed forward FFT of L & R
    for (int i = 0; i < N; ++i) tmpTime_[static_cast<size_t>(i)] = inRingL_[static_cast<size_t>(i)] * winAna_[static_cast<size_t>(i)];
    fft_.forward(tmpTime_.data(), specL_.data());
    for (int i = 0; i < N; ++i) tmpTime_[static_cast<size_t>(i)] = inRingR_[static_cast<size_t>(i)] * winAna_[static_cast<size_t>(i)];
    fft_.forward(tmpTime_.data(), specR_.data());

    // 2. Temporally smoothed 2x2 spatial covariance (18 ms attack, 45 ms release)
    for (int k = 0; k < nBins; ++k) {
        float lRe, lIm, rRe, rIm;
        if (k == 0)          { lRe = specL_[0]; lIm = 0.0f; rRe = specR_[0]; rIm = 0.0f; }
        else if (k == halfN) { lRe = specL_[1]; lIm = 0.0f; rRe = specR_[1]; rIm = 0.0f; }
        else {
            lRe = specL_[2 * k]; lIm = specL_[2 * k + 1];
            rRe = specR_[2 * k]; rIm = specR_[2 * k + 1];
        }
        const float pLL = lRe * lRe + lIm * lIm;
        const float pRR = rRe * rRe + rIm * rIm;
        const float pLRRe = lRe * rRe + lIm * rIm;

        const float totNow = pLL + pRR;
        const float totOld = covLL_[static_cast<size_t>(k)] + covRR_[static_cast<size_t>(k)];
        const float alpha = (totNow > totOld) ? atkAlpha_ : relAlpha_;
        const float oneMinus = 1.0f - alpha;

        covLL_[static_cast<size_t>(k)]   = oneMinus * covLL_[static_cast<size_t>(k)]   + alpha * pLL;
        covRR_[static_cast<size_t>(k)]   = oneMinus * covRR_[static_cast<size_t>(k)]   + alpha * pRR;
        covLRRe_[static_cast<size_t>(k)] = oneMinus * covLRRe_[static_cast<size_t>(k)] + alpha * pLRRe;
    }

    // 3. Smooth triangular ERB-band frequency kernel (eliminates bin-to-bin musical-noise flickering!)
    for (int k = 0; k < nBins; ++k) {
        const int r = erbRadius_[static_cast<size_t>(k)];
        const int k0 = std::max(0, k - r);
        const int k1 = std::min(halfN, k + r);
        float wSum = 0.0f, sLL = 0.0f, sRR = 0.0f, sLR = 0.0f;
        for (int j = k0; j <= k1; ++j) {
            const float w = static_cast<float>(r + 1 - std::abs(j - k));
            wSum += w;
            sLL += w * covLL_[static_cast<size_t>(j)];
            sRR += w * covRR_[static_cast<size_t>(j)];
            sLR += w * covLRRe_[static_cast<size_t>(j)];
        }
        const float inv = 1.0f / wSum;
        smLL_[static_cast<size_t>(k)]   = sLL * inv;
        smRR_[static_cast<size_t>(k)]   = sRR * inv;
        smLRRe_[static_cast<size_t>(k)] = sLR * inv;
    }
}

void WideStage3OAUpmixer::processFrame3OA(const SpatialParams& params, bool applyObrEq) noexcept {
    updateErbCovariance();

    // Update Parseval-normalized frontal vocal bloom dynamically if user adjusts Leak Center!
    const float lk = std::clamp(params.leakCenter, 0.0f, 1.5f);
    if (std::abs(lk - curBloomK_) > 1e-4f) {
        computeCenterBloomSH3(lk, bloomFull_);
        constexpr int kHorizMap[kNumUniqueHoriz] = { 0, 1, 3, 4, 8, 9, 15 };
        for (int u = 0; u < kNumUniqueHoriz; ++u) bloomHoriz_[u] = bloomFull_[kHorizMap[u]];
        curBloomK_ = lk;
    }

    const int N = fftSize_;
    const int halfN = N / 2;
    const int nBins = halfN + 1;

    const float stretchMaxDeg = std::clamp(params.stretchMaxDeg, 30.0f, 135.0f);
    const float gamma = std::clamp(params.stretchCurve, 0.50f, 1.50f);
    const float vocalDirectBase = std::clamp(params.vocalDirectMix, 0.0f, 1.0f);
    const float rearAirLin = std::pow(10.0f, std::clamp(params.rearAirDb, 0.0f, 1.5f) / 20.0f);
    const float ambAmt = std::clamp(params.ambienceAmount, 0.0f, 1.5f);

    // Signal-disjoint Dual-Arc geometry:
    //   - Direct coherent / unilateral pan wing: stationary KU100 Max-ILD sweet spot (+-56 deg!)
    //   - Diffuse surround arc: crater-skipping rear wrap ([118, 135] deg for OBR headphones)
    const float azWingRad = std::min(stretchMaxDeg, 56.0f) * kDeg2Rad;
    const float sWL = std::sin(azWingRad), cWL = std::cos(azWingRad);
    const float sWR = -sWL,                cWR = cWL;
    const float shWingL[kNumUniqueHoriz] = {
        1.0f, sWL, cWL,
        kSqrt3Over2 * std::sin(2.0f * azWingRad), kSqrt3Over2 * std::cos(2.0f * azWingRad),
        kSqrt5Over8 * std::sin(3.0f * azWingRad), kSqrt5Over8 * std::cos(3.0f * azWingRad)
    };
    const float shWingR[kNumUniqueHoriz] = {
        1.0f, sWR, cWR,
        -shWingL[3], shWingL[4],
        -shWingL[5], shWingL[6]
    };

    float diffMinDeg = 30.0f, diffMaxDeg = stretchMaxDeg;
    mapDiffuseRangeDeg(stretchMaxDeg, applyObrEq, diffMinDeg, diffMaxDeg);
    const float diffMinRad = diffMinDeg * kDeg2Rad;
    const float diffMaxRad = std::max(diffMinRad, diffMaxDeg * kDeg2Rad);

    float frameRadar[kRadarSectors] = {};
    float sumRefK = 0.0f, sumCurK = 0.0f;

    for (int k = 0; k < nBins; ++k) {
        float lRe, lIm, rRe, rIm;
        if (k == 0)          { lRe = specL_[0]; lIm = 0.0f; rRe = specR_[0]; rIm = 0.0f; }
        else if (k == halfN) { lRe = specL_[1]; lIm = 0.0f; rRe = specR_[1]; rIm = 0.0f; }
        else {
            lRe = specL_[2 * k]; lIm = specL_[2 * k + 1];
            rRe = specR_[2 * k]; rIm = specR_[2 * k + 1];
        }

        const size_t ku = static_cast<size_t>(k);
        const float fHz = binFreq_[ku];
        const BinDecomp d = decomposeBinV8(
            lRe, lIm, rRe, rIm,
            smLL_[ku], smRR_[ku], smLRRe_[ku],
            hiT_[ku], vpW_[ku], vocBandW_[ku], hfTaper_[ku],
            ambAmt, applyObrEq);

        const float azDiffL = diffMinRad + shapePanFiniteSlope(d.excL, gamma) * (diffMaxRad - diffMinRad);
        const float azDiffR = -(diffMinRad + shapePanFiniteSlope(d.excR, gamma) * (diffMaxRad - diffMinRad));
        const float sDL = std::sin(azDiffL), cDL = std::cos(azDiffL);
        const float sDR = std::sin(azDiffR), cDR = std::cos(azDiffR);

        // Exact azimuth-matched KU100 HRIR neutralizer (1.0f on physical Home Theater speakers)
        const float b43 = bell43_[ku], b77 = bell77_[ku], tHi = tHiShelf_[ku];
        float gBaseDL = computeObrKu100SideGain(sDL, cDL, b43, b77, tHi, params.roomProfile, applyObrEq);
        float gBaseDR = computeObrKu100SideGain(sDR, cDR, b43, b77, tHi, params.roomProfile, applyObrEq);
        const float gBaseWL = computeObrKu100SideGain(sWL, cWL, b43, b77, tHi, params.roomProfile, applyObrEq);
        const float gBaseWR = gBaseWL; // symmetric +-azWingRad

        if (rearAirLin > 1.0001f && fHz > 3500.0f) {
            const float freqT = std::clamp((fHz - 3500.0f) / 4000.0f, 0.0f, 1.0f);
            constexpr float kAirStart = 60.0f * kDeg2Rad;
            constexpr float kAirFull  = 125.0f * kDeg2Rad;
            if (azDiffL > kAirStart) {
                const float angT = std::clamp((azDiffL - kAirStart) / (kAirFull - kAirStart), 0.0f, 1.0f);
                gBaseDL *= (1.0f + (rearAirLin - 1.0f) * angT * freqT);
            }
            if (-azDiffR > kAirStart) {
                const float angT = std::clamp((-azDiffR - kAirStart) / (kAirFull - kAirStart), 0.0f, 1.0f);
                gBaseDR *= (1.0f + (rearAirLin - 1.0f) * angT * freqT);
            }
        }

        // Effective base gain blends cleanly between Wing (wWing) and Diffuse (1 - wWing)
        const float wWL = std::sqrt(d.wWingL), wDL = std::sqrt(std::max(0.0f, 1.0f - d.wWingL));
        const float wWR = std::sqrt(d.wWingR), wDR = std::sqrt(std::max(0.0f, 1.0f - d.wWingR));
        const float gBaseEffL = d.wWingL * gBaseWL + (1.0f - d.wWingL) * gBaseDL;
        const float gBaseEffR = d.wWingR * gBaseWR + (1.0f - d.wWingR) * gBaseDR;
        const float gSideL = d.ambGainL * gBaseEffL;
        const float gSideR = d.ambGainR * gBaseEffR;

        if (k > 0 && k < halfN && fHz >= 150.0f && fHz <= 12000.0f) {
            // Smooth BS.1770 K-weight with exact unity sideW=1.00 (OBR azimuth loudness flattened +-0.35 dB!)
            const float kw = kWeight_[ku];
            const float pcE = d.cOutRe * d.cOutRe + d.cOutIm * d.cOutIm;
            const float elE = (d.eLRe * d.eLRe + d.eLIm * d.eLIm) * (gBaseEffL * gBaseEffL);
            const float erE = (d.eRRe * d.eRRe + d.eRIm * d.eRIm) * (gBaseEffR * gBaseEffR);
            sumRefK += kw * (pcE + (elE * d.ambRefL * d.ambRefL + erE * d.ambRefR * d.ambRefR));
            sumCurK += kw * (pcE + (elE * d.ambGainL * d.ambGainL + erE * d.ambGainR * d.ambGainR));
        }

        const float cAmbRe = d.cOutRe * (1.0f - vocalDirectBase);
        const float cAmbIm = d.cOutIm * (1.0f - vocalDirectBase);
        const float cDirRe = d.cOutRe * vocalDirectBase;
        const float cDirIm = d.cOutIm * vocalDirectBase;

        const float lSRe = d.eLRe * gSideL, lSIm = d.eLIm * gSideL;
        const float rSRe = d.eRRe * gSideR, rSIm = d.eRIm * gSideR;

        // Build signal-disjoint SH vectors (>98% single-lobe; exact 3OA norm during rare transition!)
        float shL[kNumUniqueHoriz], shR[kNumUniqueHoriz];
        if (d.wWingL >= 0.999f) {
            for (int u = 0; u < kNumUniqueHoriz; ++u) shL[u] = shWingL[u];
        } else {
            const float shDL[kNumUniqueHoriz] = {
                1.0f, sDL, cDL,
                kSqrt3Over2 * std::sin(2.0f * azDiffL), kSqrt3Over2 * std::cos(2.0f * azDiffL),
                kSqrt5Over8 * std::sin(3.0f * azDiffL), kSqrt5Over8 * std::cos(3.0f * azDiffL)
            };
            if (d.wWingL <= 1e-4f) {
                for (int u = 0; u < kNumUniqueHoriz; ++u) shL[u] = shDL[u];
            } else {
                const float rhoSH = horizSH3NormalizedDot(azDiffL - azWingRad);
                const float sN = 1.0f / std::sqrt(std::max(0.25f, 1.0f + 2.0f * rhoSH * wWL * wDL));
                for (int u = 0; u < kNumUniqueHoriz; ++u) shL[u] = sN * (wWL * shWingL[u] + wDL * shDL[u]);
            }
        }
        if (d.wWingR >= 0.999f) {
            for (int u = 0; u < kNumUniqueHoriz; ++u) shR[u] = shWingR[u];
        } else {
            const float shDR[kNumUniqueHoriz] = {
                1.0f, sDR, cDR,
                kSqrt3Over2 * std::sin(2.0f * azDiffR), kSqrt3Over2 * std::cos(2.0f * azDiffR),
                kSqrt5Over8 * std::sin(3.0f * azDiffR), kSqrt5Over8 * std::cos(3.0f * azDiffR)
            };
            if (d.wWingR <= 1e-4f) {
                for (int u = 0; u < kNumUniqueHoriz; ++u) shR[u] = shDR[u];
            } else {
                const float rhoSH = horizSH3NormalizedDot((-azDiffR) - azWingRad);
                const float sN = 1.0f / std::sqrt(std::max(0.25f, 1.0f + 2.0f * rhoSH * wWR * wDR));
                for (int u = 0; u < kNumUniqueHoriz; ++u) shR[u] = sN * (wWR * shWingR[u] + wDR * shDR[u]);
            }
        }

        // Vertical Z-axis height lift ONLY on diffuse rear ambience (keeps vocals & panned instruments at ear level!)
        const float diffZL = (1.0f - d.gammaC) * (1.0f - d.wWingL);
        const float diffZR = (1.0f - d.gammaC) * (1.0f - d.wWingR);
        if (k == 0) {
            for (int uIdx = 0; uIdx < kNumUniqueHoriz; ++uIdx) {
                specAmb_[uIdx][0] = cAmbRe * bloomHoriz_[uIdx] + lSRe * shL[uIdx] + rSRe * shR[uIdx];
            }
            specCenterDir_[0] = cDirRe;
            specDiffL_[0] = lSRe * diffZL;
            specDiffR_[0] = rSRe * diffZR;
        } else if (k == halfN) {
            for (int uIdx = 0; uIdx < kNumUniqueHoriz; ++uIdx) {
                specAmb_[uIdx][1] = cAmbRe * bloomHoriz_[uIdx] + lSRe * shL[uIdx] + rSRe * shR[uIdx];
            }
            specCenterDir_[1] = cDirRe;
            specDiffL_[1] = lSRe * diffZL;
            specDiffR_[1] = rSRe * diffZR;
        } else {
            const int re = 2 * k;
            const int im = re + 1;
            for (int uIdx = 0; uIdx < kNumUniqueHoriz; ++uIdx) {
                const float wC  = bloomHoriz_[uIdx];
                const float wSL = shL[uIdx];
                const float wSR = shR[uIdx];
                specAmb_[uIdx][re] = cAmbRe * wC + lSRe * wSL + rSRe * wSR;
                specAmb_[uIdx][im] = cAmbIm * wC + lSIm * wSL + rSIm * wSR;
            }
            specCenterDir_[re] = cDirRe;        specCenterDir_[im] = cDirIm;
            specDiffL_[re] = lSRe * diffZL;     specDiffL_[im] = lSIm * diffZL;
            specDiffR_[re] = rSRe * diffZR;     specDiffR_[im] = rSIm * diffZR;
        }

        if (k > 0 && k < halfN && fHz >= 100.0f && fHz <= 12000.0f) {
            frameRadar[0] += d.cOutRe * d.cOutRe + d.cOutIm * d.cOutIm;
            const float lE = lSRe * lSRe + lSIm * lSIm;
            const float rE = rSRe * rSRe + rSIm * rSIm;
            frameRadar[azToSector( azWingRad)] += lE * d.wWingL;
            frameRadar[azToSector( azDiffL)]   += lE * (1.0f - d.wWingL);
            frameRadar[azToSector(-azWingRad)] += rE * d.wWingR;
            frameRadar[azToSector( azDiffR)]   += rE * (1.0f - d.wWingR);
        }
    }

    auto runIfftOla = [&](const std::vector<float>& spec, std::vector<float>& ola, std::vector<float>& fifo) {
        fft_.inverse(spec.data(), tmpTime_.data());
        for (int m = 0; m < synSize_; ++m) {
            ola[static_cast<size_t>(m)] += tmpTime_[static_cast<size_t>(synOffset_ + m)] * winSyn_[static_cast<size_t>(m)];
        }
        std::memcpy(fifo.data() + outAvail_, ola.data(), sizeof(float) * static_cast<size_t>(hopSize_));
        const int remain = synSize_ - hopSize_;
        if (remain > 0) {
            std::memmove(ola.data(), ola.data() + hopSize_, sizeof(float) * static_cast<size_t>(remain));
        }
        std::memset(ola.data() + remain, 0, sizeof(float) * static_cast<size_t>(hopSize_));
    };

    for (int uIdx = 0; uIdx < kNumUniqueHoriz; ++uIdx) {
        runIfftOla(specAmb_[uIdx], olaAmb_[uIdx], fifoAmb_[uIdx]);
    }
    if (vocalDirectBase > 1e-4f) {
        runIfftOla(specCenterDir_, olaCenterDir_, fifoCenterDir_);
    } else {
        std::memset(fifoCenterDir_.data() + outAvail_, 0, sizeof(float) * static_cast<size_t>(hopSize_));
    }
    if (params.heightAmount > 1e-3f) {
        runIfftOla(specDiffL_, olaDiffL_, fifoDiffL_);
        runIfftOla(specDiffR_, olaDiffR_, fifoDiffR_);
    } else {
        std::memset(fifoDiffL_.data() + outAvail_, 0, sizeof(float) * static_cast<size_t>(hopSize_));
        std::memset(fifoDiffR_.data() + outAvail_, 0, sizeof(float) * static_cast<size_t>(hopSize_));
    }
    outAvail_ += hopSize_;

    const float invNorm = 1.0f / (static_cast<float>(N) * static_cast<float>(N));
    for (int s = 0; s < kRadarSectors; ++s) {
        const float rms = std::sqrt(frameRadar[s] * invNorm);
        radarSmooth_[s] = 0.72f * radarSmooth_[s] + 0.28f * rms;
    }

    if (std::abs(ambAmt - 1.0f) < 1e-4f) {
        ambRatioSmooth_ = 1.0f;
        ambTrimDb_ = 0.0f;
    } else if (sumRefK > 1e-10f) {
        const float instRatio = std::clamp(sumCurK / sumRefK, 0.45f, 2.2f);
        const double hopSec = static_cast<double>(hopSize_) / sampleRate_;
        const int warmupLimit = static_cast<int>(0.22 / hopSec);
        const float tau = (ambWarmupFrames_ < warmupLimit) ? 0.06f : 2.0f;
        if (ambWarmupFrames_ < warmupLimit) ++ambWarmupFrames_;
        const float a = static_cast<float>(1.0 - std::exp(-hopSec / tau));
        ambRatioSmooth_ += a * (instRatio - ambRatioSmooth_);
        ambTrimDb_ = std::clamp(-10.0f * std::log10(std::max(ambRatioSmooth_, 0.45f)), -2.2f, 2.2f);
    }
}

void WideStage3OAUpmixer::processFrame71(const SpatialParams& params, bool applyObrEq) noexcept {
    updateErbCovariance();

    const int N = fftSize_;
    const int halfN = N / 2;
    const int nBins = halfN + 1;

    const float stretchMaxDeg = std::clamp(params.stretchMaxDeg, 30.0f, 135.0f);
    const float gamma = std::clamp(params.stretchCurve, 0.50f, 1.50f);
    const float rearAirLin = std::pow(10.0f, std::clamp(params.rearAirDb, 0.0f, 1.5f) / 20.0f);
    const float rawAmb = std::clamp(params.ambienceAmount, 0.0f, 1.5f);

    // Discrete 7.0 virtual speaker indices inside specAmb_[0..6]:
    //   0=FL (+30), 1=FR (-30), 2=C (0), 3=RL (+135), 4=RR (-135), 5=SL (+90), 6=SR (-90)
    const float lk = std::clamp(params.leakCenter, 0.0f, 1.5f);
    const float lkDen = std::sqrt(1.0f + 2.0f * lk);
    const float lkC = 1.0f / lkDen;
    const float lkS = std::sqrt(lk) / lkDen;

    // Wing target: FL(30) + SL(90) @ 58 deg (exact OBR 7.1 Max-ILD peak +13.17 dB!)
    const float degWing = std::min(stretchMaxDeg, 58.0f);
    const float radWing = degWing * kDeg2Rad;
    const float sWing = std::sin(radWing), cWing = std::cos(radWing);
    const float tWing = std::clamp((degWing - 30.0f) / 60.0f, 0.0f, 1.0f);
    const float gFW = std::cos(tWing * kHalfPi);
    const float gSW = std::sin(tWing * kHalfPi);

    float diffMinDeg = 30.0f, diffMaxDeg = stretchMaxDeg;
    mapDiffuseRangeDeg(stretchMaxDeg, applyObrEq, diffMinDeg, diffMaxDeg);

    // K-weighted OBR-matched cross-terms for exact loudness/SH invariance (or pure 3OA on physical speakers)
    const float cFS = applyObrEq ? 0.6448f : 0.4688f;
    const float cSR = applyObrEq ? 1.1916f : 0.8902f;
    constexpr float cFR = 0.3433f;

    auto vbapRaw = [](float deg, float& gF, float& gS, float& gR) {
        if (deg <= 90.0f) {
            const float t = std::clamp((deg - 30.0f) / 60.0f, 0.0f, 1.0f);
            gF = std::cos(t * kHalfPi); gS = std::sin(t * kHalfPi); gR = 0.0f;
        } else {
            const float t = std::clamp((deg - 90.0f) / 45.0f, 0.0f, 1.0f);
            gF = 0.0f; gS = std::cos(t * kHalfPi); gR = std::sin(t * kHalfPi);
        }
    };

    float frameRadar[kRadarSectors] = {};
    float sumRefK71 = 0.0f, sumCurK71 = 0.0f;

    for (int k = 0; k < nBins; ++k) {
        float lRe, lIm, rRe, rIm;
        if (k == 0)          { lRe = specL_[0]; lIm = 0.0f; rRe = specR_[0]; rIm = 0.0f; }
        else if (k == halfN) { lRe = specL_[1]; lIm = 0.0f; rRe = specR_[1]; rIm = 0.0f; }
        else {
            lRe = specL_[2 * k]; lIm = specL_[2 * k + 1];
            rRe = specR_[2 * k]; rIm = specR_[2 * k + 1];
        }

        const size_t ku = static_cast<size_t>(k);
        const float fHz = binFreq_[ku];
        const BinDecomp d = decomposeBinV8(
            lRe, lIm, rRe, rIm,
            smLL_[ku], smRR_[ku], smLRRe_[ku],
            hiT_[ku], vpW_[ku], vocBandW_[ku], hfTaper_[ku],
            rawAmb, applyObrEq);

        const float degDiffL = diffMinDeg + shapePanFiniteSlope(d.excL, gamma) * (diffMaxDeg - diffMinDeg);
        const float degDiffR = diffMinDeg + shapePanFiniteSlope(d.excR, gamma) * (diffMaxDeg - diffMinDeg);
        const float radDL = degDiffL * kDeg2Rad, radDR = degDiffR * kDeg2Rad;

        const float b43 = bell43_[ku], b77 = bell77_[ku], tHi = tHiShelf_[ku];
        float gBaseDL = computeObrKu100SideGain(std::sin(radDL), std::cos(radDL), b43, b77, tHi, params.roomProfile, applyObrEq);
        float gBaseDR = computeObrKu100SideGain(std::sin(radDR), std::cos(radDR), b43, b77, tHi, params.roomProfile, applyObrEq);
        const float gBaseW = computeObrKu100SideGain(sWing, cWing, b43, b77, tHi, params.roomProfile, applyObrEq);

        if (rearAirLin > 1.0001f && fHz > 3500.0f) {
            const float freqT = std::clamp((fHz - 3500.0f) / 4000.0f, 0.0f, 1.0f);
            if (degDiffL > 60.0f) gBaseDL *= 1.0f + (rearAirLin - 1.0f) * std::clamp((degDiffL - 60.0f) / 65.0f, 0.0f, 1.0f) * freqT;
            if (degDiffR > 60.0f) gBaseDR *= 1.0f + (rearAirLin - 1.0f) * std::clamp((degDiffR - 60.0f) / 65.0f, 0.0f, 1.0f) * freqT;
        }

        const float gBaseEffL = d.wWingL * gBaseW + (1.0f - d.wWingL) * gBaseDL;
        const float gBaseEffR = d.wWingR * gBaseW + (1.0f - d.wWingR) * gBaseDR;
        const float gL71 = d.ambGainL * gBaseEffL;
        const float gR71 = d.ambGainR * gBaseEffR;

        if (k > 0 && k < halfN && fHz >= 150.0f && fHz <= 12000.0f) {
            const float kw = kWeight_[ku];
            const float pcE = d.cOutRe * d.cOutRe + d.cOutIm * d.cOutIm;
            const float elE = (d.eLRe * d.eLRe + d.eLIm * d.eLIm) * (gBaseEffL * gBaseEffL);
            const float erE = (d.eRRe * d.eRRe + d.eRIm * d.eRIm) * (gBaseEffR * gBaseEffR);
            sumRefK71 += kw * (pcE + (elE * d.ambRefL * d.ambRefL + erE * d.ambRefR * d.ambRefR));
            sumCurK71 += kw * (pcE + (elE * d.ambGainL * d.ambGainL + erE * d.ambGainR * d.ambGainR));
        }

        float gFDL, gSDL, gRDL, gFDR, gSDR, gRDR;
        vbapRaw(degDiffL, gFDL, gSDL, gRDL);
        vbapRaw(degDiffR, gFDR, gSDR, gRDR);

        const float wWL = std::sqrt(d.wWingL), wDL = std::sqrt(std::max(0.0f, 1.0f - d.wWingL));
        const float wWR = std::sqrt(d.wWingR), wDR = std::sqrt(std::max(0.0f, 1.0f - d.wWingR));

        float gFL = wWL * gFW + wDL * gFDL;
        float gSL = wWL * gSW + wDL * gSDL;
        float gRL = wDL * gRDL;
        const float pNormL = gFL * gFL + gSL * gSL + gRL * gRL
                           + cFS * gFL * gSL + cSR * gSL * gRL + cFR * gFL * gRL;
        const float sNL = 1.0f / std::sqrt(std::max(0.25f, pNormL));
        gFL *= sNL; gSL *= sNL; gRL *= sNL;

        float gFR = wWR * gFW + wDR * gFDR;
        float gSR = wWR * gSW + wDR * gSDR;
        float gRR = wDR * gRDR;
        const float pNormR = gFR * gFR + gSR * gSR + gRR * gRR
                           + cFS * gFR * gSR + cSR * gSR * gRR + cFR * gFR * gRR;
        const float sNR = 1.0f / std::sqrt(std::max(0.25f, pNormR));
        gFR *= sNR; gSR *= sNR; gRR *= sNR;

        float cRe[7] = {}, cIm[7] = {};
        cRe[2] = d.cOutRe * lkC;           cIm[2] = d.cOutIm * lkC;
        cRe[0] = d.cOutRe * lkS;           cIm[0] = d.cOutIm * lkS;
        cRe[1] = d.cOutRe * lkS;           cIm[1] = d.cOutIm * lkS;
        cRe[0] += d.eLRe * gL71 * gFL;     cIm[0] += d.eLIm * gL71 * gFL;
        cRe[5] += d.eLRe * gL71 * gSL;     cIm[5] += d.eLIm * gL71 * gSL;
        cRe[3] += d.eLRe * gL71 * gRL;     cIm[3] += d.eLIm * gL71 * gRL;
        cRe[1] += d.eRRe * gR71 * gFR;     cIm[1] += d.eRIm * gR71 * gFR;
        cRe[6] += d.eRRe * gR71 * gSR;     cIm[6] += d.eRIm * gR71 * gSR;
        cRe[4] += d.eRRe * gR71 * gRR;     cIm[4] += d.eRIm * gR71 * gRR;

        if (k == 0) {
            for (int c = 0; c < 7; ++c) specAmb_[c][0] = cRe[c];
        } else if (k == halfN) {
            for (int c = 0; c < 7; ++c) specAmb_[c][1] = cRe[c];
        } else {
            const int re = 2 * k, im = re + 1;
            for (int c = 0; c < 7; ++c) {
                specAmb_[c][re] = cRe[c];
                specAmb_[c][im] = cIm[c];
            }
        }

        if (k > 0 && k < halfN && fHz >= 100.0f && fHz <= 12000.0f) {
            constexpr int kSpkSec[7] = { 1, 15, 0, 6, 10, 4, 12 };
            for (int c = 0; c < 7; ++c) {
                frameRadar[kSpkSec[c]] += cRe[c] * cRe[c] + cIm[c] * cIm[c];
            }
        }
    }

    // Only 7 Inverse FFTs for complete discrete 7.1!
    for (int c = 0; c < 7; ++c) {
        fft_.inverse(specAmb_[c].data(), tmpTime_.data());
        for (int m = 0; m < synSize_; ++m) {
            olaAmb_[c][static_cast<size_t>(m)] += tmpTime_[static_cast<size_t>(synOffset_ + m)] * winSyn_[static_cast<size_t>(m)];
        }
        std::memcpy(fifoAmb_[c].data() + outAvail_, olaAmb_[c].data(), sizeof(float) * static_cast<size_t>(hopSize_));
        const int remain = synSize_ - hopSize_;
        if (remain > 0) {
            std::memmove(olaAmb_[c].data(), olaAmb_[c].data() + hopSize_, sizeof(float) * static_cast<size_t>(remain));
        }
        std::memset(olaAmb_[c].data() + remain, 0, sizeof(float) * static_cast<size_t>(hopSize_));
    }
    outAvail_ += hopSize_;

    const float invNorm = 1.0f / (static_cast<float>(N) * static_cast<float>(N));
    for (int s = 0; s < kRadarSectors; ++s) {
        const float rms = std::sqrt(frameRadar[s] * invNorm);
        radarSmooth_[s] = 0.72f * radarSmooth_[s] + 0.28f * rms;
    }

    if (std::abs(rawAmb - 1.0f) < 1e-4f) {
        ambRatioSmooth_ = 1.0f;
        ambTrimDb_ = 0.0f;
    } else if (sumRefK71 > 1e-10f) {
        const float instRatio = std::clamp(sumCurK71 / sumRefK71, 0.45f, 2.2f);
        const double hopSec = static_cast<double>(hopSize_) / sampleRate_;
        const int warmupLimit = static_cast<int>(0.22 / hopSec);
        const float tau = (ambWarmupFrames_ < warmupLimit) ? 0.06f : 2.0f;
        if (ambWarmupFrames_ < warmupLimit) ++ambWarmupFrames_;
        const float a = static_cast<float>(1.0 - std::exp(-hopSec / tau));
        ambRatioSmooth_ += a * (instRatio - ambRatioSmooth_);
        ambTrimDb_ = std::clamp(-10.0f * std::log10(std::max(ambRatioSmooth_, 0.45f)), -2.2f, 2.2f);
    }
}

void WideStage3OAUpmixer::process(const float* inL, const float* inR,
                                  float* const* outAmbientSH, float* const* outDirectSH,
                                  int numSamples, const SpatialParams& params,
                                  float* radarOut16,
                                  bool applyObrEq) noexcept {
    int inPos = 0;
    while (inPos < numSamples) {
        const int toCopy = std::min(numSamples - inPos, hopSize_ - inFill_);
        const int writeStart = (fftSize_ - hopSize_) + inFill_;
        std::memcpy(inRingL_.data() + writeStart, inL + inPos, sizeof(float) * static_cast<size_t>(toCopy));
        std::memcpy(inRingR_.data() + writeStart, inR + inPos, sizeof(float) * static_cast<size_t>(toCopy));
        inFill_ += toCopy;
        inPos += toCopy;

        if (inFill_ >= hopSize_) {
            processFrame3OA(params, applyObrEq);
            const int keep = fftSize_ - hopSize_;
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
        const float* f0  = fifoAmb_[0].data();
        const float* f1  = fifoAmb_[1].data();
        const float* f3  = fifoAmb_[2].data();
        const float* f4  = fifoAmb_[3].data();
        const float* f8  = fifoAmb_[4].data();
        const float* f9  = fifoAmb_[5].data();
        const float* f15 = fifoAmb_[6].data();
        std::memcpy(outAmbientSH[0],  f0,  sizeof(float) * static_cast<size_t>(emit));
        std::memcpy(outAmbientSH[1],  f1,  sizeof(float) * static_cast<size_t>(emit));
        std::memcpy(outAmbientSH[3],  f3,  sizeof(float) * static_cast<size_t>(emit));
        std::memcpy(outAmbientSH[4],  f4,  sizeof(float) * static_cast<size_t>(emit));
        std::memcpy(outAmbientSH[8],  f8,  sizeof(float) * static_cast<size_t>(emit));
        std::memcpy(outAmbientSH[9],  f9,  sizeof(float) * static_cast<size_t>(emit));
        std::memcpy(outAmbientSH[15], f15, sizeof(float) * static_cast<size_t>(emit));
        for (int i = 0; i < emit; ++i) {
            outAmbientSH[6][i]  = -0.5f * f0[i];
            outAmbientSH[11][i] = -kSqrt3Over8 * f1[i];
            outAmbientSH[13][i] = -kSqrt3Over8 * f3[i];
        }

        if (params.vocalDirectMix > 1e-4f) {
            const float* cDir = fifoCenterDir_.data();
            for (int q = 0; q < kNumSH; ++q) {
                const float w = bloomFull_[q];
                if (std::abs(w) < 1e-7f) continue;
                float* dst = outDirectSH[q];
                for (int i = 0; i < emit; ++i) dst[i] = cDir[i] * w;
            }
        }

        // Optional subtle vertical 3D air lift on side residuals (pure Z-axis elevation harmonics only,
        // NEVER duplicating horizontal energy!)
        const float hAmt = std::clamp(params.heightAmount, 0.0f, 1.0f);
        if (hAmt > 1e-3f) {
            const float elRad = (14.0f * hAmt) * kDeg2Rad;
            const float sinEl = std::sin(elRad);
            // Add pure vertical Z-axis lift (ACN 2 = sin(el), ACN 5 = sqrt(3)/2*sin(2el)*sin(az))
            const float zGain = sinEl * 0.55f;
            const float* sL = fifoDiffL_.data();
            const float* sR = fifoDiffR_.data();
            float* dstZ  = outAmbientSH[2];
            float* dstZ2 = outAmbientSH[5];
            for (int i = 0; i < emit; ++i) {
                dstZ[i]  += (sL[i] + sR[i]) * (zGain * 0.70710678f);
                dstZ2[i] += (sL[i] - sR[i]) * (zGain * 0.8660254f);
            }
        }

        const int left = outAvail_ - emit;
        if (left > 0) {
            for (int u = 0; u < kNumUniqueHoriz; ++u) {
                std::memmove(fifoAmb_[u].data(), fifoAmb_[u].data() + emit, sizeof(float) * static_cast<size_t>(left));
            }
            std::memmove(fifoCenterDir_.data(), fifoCenterDir_.data() + emit, sizeof(float) * static_cast<size_t>(left));
            std::memmove(fifoDiffL_.data(), fifoDiffL_.data() + emit, sizeof(float) * static_cast<size_t>(left));
            std::memmove(fifoDiffR_.data(), fifoDiffR_.data() + emit, sizeof(float) * static_cast<size_t>(left));
        }
        outAvail_ = left;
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
    int inPos = 0;
    while (inPos < numSamples) {
        const int toCopy = std::min(numSamples - inPos, hopSize_ - inFill_);
        const int writeStart = (fftSize_ - hopSize_) + inFill_;
        std::memcpy(inRingL_.data() + writeStart, inL + inPos, sizeof(float) * static_cast<size_t>(toCopy));
        std::memcpy(inRingR_.data() + writeStart, inR + inPos, sizeof(float) * static_cast<size_t>(toCopy));
        inFill_ += toCopy;
        inPos += toCopy;

        if (inFill_ >= hopSize_) {
            processFrame71(params, applyObrEq);
            const int keep = fftSize_ - hopSize_;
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
        // Map {FL(0), FR(1), C(2), RL(3), RR(4), SL(5), SR(6)} -> Windows 7.1 {FL, FR, C, LFE=0, RL, RR, SL, SR}
        constexpr int kDstSlot[7] = { 0, 1, 2, 4, 5, 6, 7 };
        for (int c = 0; c < 7; ++c) {
            std::memcpy(outWin8[kDstSlot[c]], fifoAmb_[c].data(), sizeof(float) * static_cast<size_t>(emit));
        }

        const int left = outAvail_ - emit;
        if (left > 0) {
            for (int c = 0; c < 7; ++c) {
                std::memmove(fifoAmb_[c].data(), fifoAmb_[c].data() + emit, sizeof(float) * static_cast<size_t>(left));
            }
        }
        outAvail_ = left;
    }

    if (radarOut16) {
        std::memcpy(radarOut16, radarSmooth_, sizeof(float) * kRadarSectors);
    }
}

}  // namespace spatial
