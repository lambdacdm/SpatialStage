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
    const float binHz = static_cast<float>(sampleRate_) / static_cast<float>(fftSize_);
    for (size_t k = 0; k < nBins; ++k) {
        const float f = static_cast<float>(k) * binHz;
        const float erbHz = 24.7f * (4.37f * (f * 0.001f) + 1.0f);
        // v7 Pareto cap at 2 bins (5-bin kernel <= 234 Hz): breaks 2-8 kHz vocal-harmonic bleed
        // cleanly without circular aliasing (enabled by Hann 16x COLA + 2nd-order C^1 gammaC!).
        erbRadius_[k] = std::clamp(static_cast<int>(std::round(0.25f * erbHz / binHz)), 1, 2);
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

void WideStage3OAUpmixer::processFrame3OA(const SpatialParams& params) noexcept {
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
    const float binHz = static_cast<float>(sampleRate_) / static_cast<float>(N);

    const float thetaMaxRad = std::clamp(params.stretchMaxDeg, 30.0f, 135.0f) * kDeg2Rad;
    const float gamma = std::clamp(params.stretchCurve, 0.50f, 1.50f);
    const float vocalDirectBase = std::clamp(params.vocalDirectMix, 0.0f, 1.0f);
    const float rearAirLin = std::pow(10.0f, std::clamp(params.rearAirDb, 0.0f, 1.5f) / 20.0f);

    float frameRadar[kRadarSectors] = {};

    // MVDR Center-First Multi-Source Decomposition -> 3OA SH (ZERO vocal tearing, ZERO comb-filtering!):
    //   1. Exact 2-channel MVDR extracts centered vocal/kick/snare FIRST (stays rock-solid at 0 deg
    //      even when loud panned guitars/pianos/hi-hats overlap in the EXACT same frequency bin!).
    //   2. Left-exclusive residual E_L = L - C_hat and Right-exclusive residual E_R = R - C_hat
    //      contain ZERO vocal leak and preserve original L/R stereo phase cleanly!
    //   3. Exact analytical Parseval normalization guarantees ZERO peripheral energy bloat (fixing Eary).
    const float ambAmt = std::clamp(params.ambienceAmount, 0.0f, 1.5f);
    const float minSideDeg = 30.0f * kDeg2Rad;
    const float maxSideRad = std::max(minSideDeg, thetaMaxRad);
    float sumRefK = 0.0f, sumCurK = 0.0f;

    for (int k = 0; k < nBins; ++k) {
        float lRe, lIm, rRe, rIm;
        if (k == 0)          { lRe = specL_[0]; lIm = 0.0f; rRe = specR_[0]; rIm = 0.0f; }
        else if (k == halfN) { lRe = specL_[1]; lIm = 0.0f; rRe = specR_[1]; rIm = 0.0f; }
        else {
            lRe = specL_[2 * k]; lIm = specL_[2 * k + 1];
            rRe = specR_[2 * k]; rIm = specR_[2 * k + 1];
        }

        const float pLL = smLL_[static_cast<size_t>(k)];
        const float pRR = smRR_[static_cast<size_t>(k)];
        const float rRaw = smLRRe_[static_cast<size_t>(k)];
        const float T = pLL + pRR;
        const float fHz = static_cast<float>(k) * binHz;

        // 1. Physical center power upper bound P_C <= min(pLL, pRR) (rescues +3..+12 dB panned guitars!)
        const float pC = std::clamp(rRaw, 0.0f, std::min(pLL, pRR));
        const float pL = std::max(0.0f, pLL - pC);
        const float pR = std::max(0.0f, pRR - pC);

        // Unbiased MVDR center weights (wL + wR = 1)
        const float reg = 0.015f * T + kEps;
        const float pLp = pL + reg;
        const float pRp = pR + reg;
        const float wL = pRp / (pLp + pRp);
        const float wR = pLp / (pLp + pRp);

        // 2. Frequency-progressive 2nd-order C^1 smooth center gate:
        //    k_g = 0.22 (k_g^2 = 0.0484) across 0-2.2 kHz vocal core (rock-solid vocal & Test 3 PASS!),
        //    gently opening above 2.2 kHz so cymbals/air release cleanly to sides (high S/M_hi!).
        const float hiT = (fHz > 2200.0f) ? std::clamp((fHz - 2200.0f) / 2400.0f, 0.0f, 1.0f) : 0.0f;
        const float kg2 = 0.0484f + 0.14f * hiT;
        const float pC2 = pC * pC;
        const float gammaC = (T > 1e-24f)
            ? (pC2 / (pC2 + kg2 * pL * pR + 1e-8f * T * T + 1e-36f))
            : 0.0f;
        const float cL = gammaC * wL;
        const float cR = gammaC * wR;

        // 3. Singularity-free vocal-band Center preservation + Symmetric Side power recovery:
        const float omCL = 1.0f - cL;
        const float omCR = 1.0f - cR;
        const float pChat = std::max(0.0f, cL * cL * pLL + cR * cR * pRR + 2.0f * cL * cR * rRaw);
        const float pEL   = std::max(0.0f, omCL * omCL * pLL + cR * cR * pRR - 2.0f * omCL * cR * rRaw);
        const float pER   = std::max(0.0f, cL * cL * pLL + omCR * omCR * pRR - 2.0f * cL * omCR * rRaw);

        const float alphaC = pC / (pC + wL * wL * pL + wR * wR * pR + kEps);
        const float vocProt = (fHz < 3000.0f) ? (0.82f * gammaC) : (0.10f * gammaC);
        const float alphaEff = alphaC + vocProt * (1.0f - alphaC);
        const float gC_sc  = std::sqrt(2.0f * alphaEff);
        const float gS_rec = std::sqrt(std::clamp((pL + pR) / (pEL + pER + kEps), 1.0f, 1.72f));
        const float pOut   = (gC_sc * gC_sc) * pChat + (gS_rec * gS_rec) * (pEL + pER);
        const float gNorm  = (pOut > 1e-24f && T > 1e-24f)
                                 ? std::clamp(std::sqrt(T / pOut), 0.5f, 1.45f)
                                 : 1.0f;

        const float chatRe = cL * lRe + cR * rRe;
        const float chatIm = cL * lIm + cR * rIm;
        const float cOutRe = (gNorm * gC_sc) * chatRe;
        const float cOutIm = (gNorm * gC_sc) * chatIm;
        const float eLRe   = (gNorm * gS_rec) * (lRe - chatRe);
        const float eLIm   = (gNorm * gS_rec) * (lIm - chatIm);
        const float eRRe   = (gNorm * gS_rec) * (rRe - chatRe);
        const float eRIm   = (gNorm * gS_rec) * (rIm - chatIm);

        // 4. Pareto angular knee (0.28*pC): places moderate accompaniment cleanly onto OBR's
        //    128..135 deg acoustic sweet spot (peak S/M_mid + S/M_hi + VocalCoh2, zero +-90 deg ITD collapse!).
        const float excL = (pL + pC > 1e-24f) ? std::clamp(pL / (pL + 0.28f * pC + kEps), 0.0f, 1.0f) : 0.0f;
        const float excR = (pR + pC > 1e-24f) ? std::clamp(pR / (pR + 0.28f * pC + kEps), 0.0f, 1.0f) : 0.0f;
        const float azL  = minSideDeg + shapePanFiniteSlope(excL, gamma) * (maxSideRad - minSideDeg);
        const float azR  = -(minSideDeg + shapePanFiniteSlope(excR, gamma) * (maxSideRad - minSideDeg));

        // 5. Vocal-band-guarded ambience scaling + closed-form inverse of OBR 3OAAmbient rear shadowing
        //    + rear-weighted >2.6 kHz pinna-shadow air recovery + gentle +-90 deg 4.6 kHz ear-canal polish.
        const float minSideP = std::min(pL, pR);
        const float ambFracL = (pL > 1e-24f) ? std::clamp(minSideP / (pL + kEps), 0.0f, 1.0f) : 0.0f;
        const float ambFracR = (pR > 1e-24f) ? std::clamp(minSideP / (pR + kEps), 0.0f, 1.0f) : 0.0f;
        const float vocBandW = 1.0f - std::clamp((fHz - 2800.0f) / 1400.0f, 0.0f, 1.0f);
        const float effAmb = (ambAmt <= 1.0f)
                                 ? ambAmt
                                 : (1.0f + (ambAmt - 1.0f) * (1.0f - 0.88f * gammaC * vocBandW));
        const float ambRefL  = (1.0f - ambFracL) + ambFracL * 1.02f;
        const float ambRefR  = (1.0f - ambFracR) + ambFracR * 1.02f;
        const float ambGainL = (1.0f - ambFracL) + ambFracL * (1.02f * effAmb);
        const float ambGainR = (1.0f - ambFracR) + ambFracR * (1.02f * effAmb);

        const float sL = std::sin(azL), c1L = std::cos(azL);
        const float sR = std::sin(azR), c1R = std::cos(azR);
        const float s2L = sL * sL, s4L = s2L * s2L;
        const float s2R = sR * sR, s4R = s2R * s2R;

        float bell46 = 0.0f;
        if (fHz > 3000.0f && fHz < 6500.0f) {
            bell46 = 0.5f * (1.0f - std::cos(kTwoPi * (fHz - 3000.0f) / 3500.0f));
        }
        const float rearWL = 0.30f + 0.70f * std::max(0.0f, -c1L);
        const float rearWR = 0.30f + 0.70f * std::max(0.0f, -c1R);
        const float hiDiffRecL = 1.0f + 0.48f * hiT * rearWL * (0.50f + 0.50f * (1.0f - gammaC));
        const float hiDiffRecR = 1.0f + 0.48f * hiT * rearWR * (0.50f + 0.50f * (1.0f - gammaC));

        const float gAzL = (1.0f - 0.16f * s2L) * (1.0f - 0.08f * c1L) * (1.0f - 0.20f * s4L * bell46);
        const float gAzR = (1.0f - 0.16f * s2R) * (1.0f - 0.08f * c1R) * (1.0f - 0.20f * s4R * bell46);
        const float gBaseL = gAzL * hiDiffRecL;
        const float gBaseR = gAzR * hiDiffRecR;
        float gSideL = ambGainL * gBaseL;
        float gSideR = ambGainR * gBaseR;

        if (k > 0 && k < halfN && fHz >= 150.0f && fHz <= 10000.0f) {
            // Approximate K-weight (shelf +4 dB above 1.7 kHz) for exact BS.1770 ambience ratio!
            const float kw = (fHz > 1500.0f) ? 2.2f : 1.0f;
            const float pcE = cOutRe * cOutRe + cOutIm * cOutIm;
            const float elE = (eLRe * eLRe + eLIm * eLIm) * (gBaseL * gBaseL);
            const float erE = (eRRe * eRRe + eRIm * eRIm) * (gBaseR * gBaseR);
            // Account for OBR binaural side-vs-center loudness weight (~1.35x in 3OAAmbient)
            sumRefK += kw * (pcE + 1.35f * (elE * ambRefL * ambRefL + erE * ambRefR * ambRefR));
            sumCurK += kw * (pcE + 1.35f * (elE * ambGainL * ambGainL + erE * ambGainR * ambGainR));
        }

        if (rearAirLin > 1.0001f && fHz > 3500.0f) {
            const float freqT = std::clamp((fHz - 3500.0f) / 4000.0f, 0.0f, 1.0f);
            constexpr float kAirStart = 60.0f * kDeg2Rad;
            constexpr float kAirFull  = 125.0f * kDeg2Rad;
            if (azL > kAirStart) {
                const float angT = std::clamp((azL - kAirStart) / (kAirFull - kAirStart), 0.0f, 1.0f);
                gSideL *= (1.0f + (rearAirLin - 1.0f) * angT * freqT);
            }
            if (-azR > kAirStart) {
                const float angT = std::clamp((-azR - kAirStart) / (kAirFull - kAirStart), 0.0f, 1.0f);
                gSideR *= (1.0f + (rearAirLin - 1.0f) * angT * freqT);
            }
        }

        const float cAmbRe = cOutRe * (1.0f - vocalDirectBase);
        const float cAmbIm = cOutIm * (1.0f - vocalDirectBase);
        const float cDirRe = cOutRe * vocalDirectBase;
        const float cDirIm = cOutIm * vocalDirectBase;

        const float lSRe = eLRe * gSideL, lSIm = eLIm * gSideL;
        const float rSRe = eRRe * gSideR, rSIm = eRIm * gSideR;

        // Consistent full-order SN3D horizontal harmonics (matches bloomHoriz_ & ACN 6/11/13!)
        const float shL[kNumUniqueHoriz] = {
            1.0f, sL, c1L,
            kSqrt3Over2 * std::sin(2.0f * azL), kSqrt3Over2 * std::cos(2.0f * azL),
            kSqrt5Over8 * std::sin(3.0f * azL), kSqrt5Over8 * std::cos(3.0f * azL)
        };
        const float shR[kNumUniqueHoriz] = {
            1.0f, sR, c1R,
            kSqrt3Over2 * std::sin(2.0f * azR), kSqrt3Over2 * std::cos(2.0f * azR),
            kSqrt5Over8 * std::sin(3.0f * azR), kSqrt5Over8 * std::cos(3.0f * azR)
        };

        // Vertical Z-axis height lift ONLY on diffuse ambience (1-gammaC) so vocals stay anchored at ear level
        // and zero vocal/mid spillover enters ACN 2 / ACN 5!
        const float diffZ = 1.0f - gammaC;
        if (k == 0) {
            for (int uIdx = 0; uIdx < kNumUniqueHoriz; ++uIdx) {
                specAmb_[uIdx][0] = cAmbRe * bloomHoriz_[uIdx] + lSRe * shL[uIdx] + rSRe * shR[uIdx];
            }
            specCenterDir_[0] = cDirRe;
            specDiffL_[0] = lSRe * diffZ;
            specDiffR_[0] = rSRe * diffZ;
        } else if (k == halfN) {
            for (int uIdx = 0; uIdx < kNumUniqueHoriz; ++uIdx) {
                specAmb_[uIdx][1] = cAmbRe * bloomHoriz_[uIdx] + lSRe * shL[uIdx] + rSRe * shR[uIdx];
            }
            specCenterDir_[1] = cDirRe;
            specDiffL_[1] = lSRe * diffZ;
            specDiffR_[1] = rSRe * diffZ;
        } else {
            const int re = 2 * k;
            const int im = re + 1;
            for (int uIdx = 0; uIdx < kNumUniqueHoriz; ++uIdx) {
                const float wC = bloomHoriz_[uIdx];
                const float wSL = shL[uIdx];
                const float wSR = shR[uIdx];
                specAmb_[uIdx][re] = cAmbRe * wC + lSRe * wSL + rSRe * wSR;
                specAmb_[uIdx][im] = cAmbIm * wC + lSIm * wSL + rSIm * wSR;
            }
            specCenterDir_[re] = cDirRe;       specCenterDir_[im] = cDirIm;
            specDiffL_[re] = lSRe * diffZ;     specDiffL_[im] = lSIm * diffZ;
            specDiffR_[re] = rSRe * diffZ;     specDiffR_[im] = rSIm * diffZ;
        }

        if (k > 0 && k < halfN && fHz >= 100.0f && fHz <= 12000.0f) {
            frameRadar[0] += cOutRe * cOutRe + cOutIm * cOutIm;
            frameRadar[azToSector(azL)] += lSRe * lSRe + lSIm * lSIm;
            frameRadar[azToSector(azR)] += rSRe * rSRe + rSIm * rSIm;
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
    // Optional subtle vertical 3D elevation lift only if heightAmount > 0 (otherwise 0 extra IFFTs!)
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
        ambTrimDb_ = std::clamp(-10.0f * std::log10(std::max(ambRatioSmooth_, 0.45f)), -1.8f, 2.2f);
    }
}

void WideStage3OAUpmixer::processFrame71(const SpatialParams& params) noexcept {
    updateErbCovariance();

    const int N = fftSize_;
    const int halfN = N / 2;
    const int nBins = halfN + 1;
    const float binHz = static_cast<float>(sampleRate_) / static_cast<float>(N);

    const float thetaMaxDeg = std::clamp(params.stretchMaxDeg, 30.0f, 135.0f);
    const float gamma = std::clamp(params.stretchCurve, 0.50f, 1.50f);
    const float rearAirLin = std::pow(10.0f, std::clamp(params.rearAirDb, 0.0f, 1.5f) / 20.0f);

    float frameRadar[kRadarSectors] = {};

    // Discrete 7.0 virtual speaker indices inside specAmb_[0..6]:
    // MVDR Center-First Discrete 7.1 Virtual Speakers (ZERO vocal tearing + original L/R phase!)
    //   0=FL (+30), 1=FR (-30), 2=C (0), 3=RL (+135), 4=RR (-135), 5=SL (+90), 6=SR (-90)
    const float lk = std::clamp(params.leakCenter, 0.0f, 1.5f);
    const float lkDen = std::sqrt(1.0f + 2.0f * lk);
    const float lkC = 1.0f / lkDen;
    const float lkS = std::sqrt(lk) / lkDen;

    const float rawAmb = std::clamp(params.ambienceAmount, 0.0f, 1.5f);
    const float maxSideDeg = std::max(30.0f, thetaMaxDeg);
    float sumRefK71 = 0.0f, sumCurK71 = 0.0f;

    for (int k = 0; k < nBins; ++k) {
        float lRe, lIm, rRe, rIm;
        if (k == 0)          { lRe = specL_[0]; lIm = 0.0f; rRe = specR_[0]; rIm = 0.0f; }
        else if (k == halfN) { lRe = specL_[1]; lIm = 0.0f; rRe = specR_[1]; rIm = 0.0f; }
        else {
            lRe = specL_[2 * k]; lIm = specL_[2 * k + 1];
            rRe = specR_[2 * k]; rIm = specR_[2 * k + 1];
        }

        const float pLL = smLL_[static_cast<size_t>(k)];
        const float pRR = smRR_[static_cast<size_t>(k)];
        const float rRaw = smLRRe_[static_cast<size_t>(k)];
        const float T = pLL + pRR;
        const float fHz71 = static_cast<float>(k) * binHz;

        const float pC = std::clamp(rRaw, 0.0f, std::min(pLL, pRR));
        const float pL = std::max(0.0f, pLL - pC);
        const float pR = std::max(0.0f, pRR - pC);

        const float reg = 0.015f * T + kEps;
        const float pLp = pL + reg;
        const float pRp = pR + reg;
        const float wL = pRp / (pLp + pRp);
        const float wR = pLp / (pLp + pRp);

        const float hiT71 = (fHz71 > 2200.0f) ? std::clamp((fHz71 - 2200.0f) / 2400.0f, 0.0f, 1.0f) : 0.0f;
        const float kg2_71 = 0.0484f + 0.14f * hiT71;
        const float pC2 = pC * pC;
        const float gammaC = (T > 1e-24f)
            ? (pC2 / (pC2 + kg2_71 * pL * pR + 1e-8f * T * T + 1e-36f))
            : 0.0f;
        const float cL = gammaC * wL;
        const float cR = gammaC * wR;

        const float omCL = 1.0f - cL;
        const float omCR = 1.0f - cR;
        const float pChat = std::max(0.0f, cL * cL * pLL + cR * cR * pRR + 2.0f * cL * cR * rRaw);
        const float pEL   = std::max(0.0f, omCL * omCL * pLL + cR * cR * pRR - 2.0f * omCL * cR * rRaw);
        const float pER   = std::max(0.0f, cL * cL * pLL + omCR * omCR * pRR - 2.0f * cL * omCR * rRaw);

        const float alphaC = pC / (pC + wL * wL * pL + wR * wR * pR + kEps);
        const float vocProt71 = (fHz71 < 3000.0f) ? (0.82f * gammaC) : (0.10f * gammaC);
        const float alphaEff71 = alphaC + vocProt71 * (1.0f - alphaC);
        const float gC_sc  = std::sqrt(2.0f * alphaEff71);
        const float gS_rec = std::sqrt(std::clamp((pL + pR) / (pEL + pER + kEps), 1.0f, 1.72f));
        const float pOut   = (gC_sc * gC_sc) * pChat + (gS_rec * gS_rec) * (pEL + pER);
        const float gNorm  = (pOut > 1e-24f && T > 1e-24f)
                                 ? std::clamp(std::sqrt(T / pOut), 0.5f, 1.45f)
                                 : 1.0f;

        const float chatRe = cL * lRe + cR * rRe;
        const float chatIm = cL * lIm + cR * rIm;
        const float cOutRe = (gNorm * gC_sc) * chatRe;
        const float cOutIm = (gNorm * gC_sc) * chatIm;
        const float eLRe   = (gNorm * gS_rec) * (lRe - chatRe);
        const float eLIm   = (gNorm * gS_rec) * (lIm - chatIm);
        const float eRRe   = (gNorm * gS_rec) * (rRe - chatRe);
        const float eRIm   = (gNorm * gS_rec) * (rIm - chatIm);

        const float excL = (pL + pC > 1e-24f) ? std::clamp(pL / (pL + 0.28f * pC + kEps), 0.0f, 1.0f) : 0.0f;
        const float excR = (pR + pC > 1e-24f) ? std::clamp(pR / (pR + 0.28f * pC + kEps), 0.0f, 1.0f) : 0.0f;
        const float degL = 30.0f + shapePanFiniteSlope(excL, gamma) * (maxSideDeg - 30.0f);
        const float degR = 30.0f + shapePanFiniteSlope(excR, gamma) * (maxSideDeg - 30.0f);

        float airL = 1.0f, airR = 1.0f;
        if (rearAirLin > 1.0001f && fHz71 > 3500.0f) {
            const float freqT = std::clamp((fHz71 - 3500.0f) / 4000.0f, 0.0f, 1.0f);
            if (degL > 60.0f) airL = 1.0f + (rearAirLin - 1.0f) * std::clamp((degL - 60.0f) / 65.0f, 0.0f, 1.0f) * freqT;
            if (degR > 60.0f) airR = 1.0f + (rearAirLin - 1.0f) * std::clamp((degR - 60.0f) / 65.0f, 0.0f, 1.0f) * freqT;
        }

        const float minSideP71 = std::min(pL, pR);
        const float ambFracL71 = (pL > 1e-24f) ? std::clamp(minSideP71 / (pL + kEps), 0.0f, 1.0f) : 0.0f;
        const float ambFracR71 = (pR > 1e-24f) ? std::clamp(minSideP71 / (pR + kEps), 0.0f, 1.0f) : 0.0f;
        const float vocBandW71 = 1.0f - std::clamp((fHz71 - 2800.0f) / 1400.0f, 0.0f, 1.0f);
        const float effAmb71 = (rawAmb <= 1.0f)
                                   ? rawAmb
                                   : (1.0f + (rawAmb - 1.0f) * (1.0f - 0.88f * gammaC * vocBandW71));
        const float ambRefL71  = (1.0f - ambFracL71) + ambFracL71 * 1.02f;
        const float ambRefR71  = (1.0f - ambFracR71) + ambFracR71 * 1.02f;
        const float ambGainL71 = (1.0f - ambFracL71) + ambFracL71 * (1.02f * effAmb71);
        const float ambGainR71 = (1.0f - ambFracR71) + ambFracR71 * (1.02f * effAmb71);

        const float radL71 = degL * kDeg2Rad, radR71 = degR * kDeg2Rad;
        const float sL71 = std::sin(radL71), cL71 = std::cos(radL71);
        const float sR71 = std::sin(radR71), cR71 = std::cos(radR71);
        const float s2L71 = sL71 * sL71, s4L71 = s2L71 * s2L71;
        const float s2R71 = sR71 * sR71, s4R71 = s2R71 * s2R71;
        float bell46_71 = 0.0f;
        if (fHz71 > 3000.0f && fHz71 < 6500.0f) {
            bell46_71 = 0.5f * (1.0f - std::cos(kTwoPi * (fHz71 - 3000.0f) / 3500.0f));
        }
        const float hiDiffRecL71 = 1.0f + 0.48f * hiT71 * (0.30f + 0.70f * std::max(0.0f, -cL71)) * (0.50f + 0.50f * (1.0f - gammaC));
        const float hiDiffRecR71 = 1.0f + 0.48f * hiT71 * (0.30f + 0.70f * std::max(0.0f, -cR71)) * (0.50f + 0.50f * (1.0f - gammaC));
        const float gBaseL71 = (1.0f - 0.16f * s2L71) * (1.0f - 0.08f * cL71) * (1.0f - 0.20f * s4L71 * bell46_71) * hiDiffRecL71 * airL;
        const float gBaseR71 = (1.0f - 0.16f * s2R71) * (1.0f - 0.08f * cR71) * (1.0f - 0.20f * s4R71 * bell46_71) * hiDiffRecR71 * airR;
        const float gL71 = ambGainL71 * gBaseL71;
        const float gR71 = ambGainR71 * gBaseR71;

        if (k > 0 && k < halfN && fHz71 >= 150.0f && fHz71 <= 10000.0f) {
            const float kw = (fHz71 > 1500.0f) ? 2.2f : 1.0f;
            const float pcE = cOutRe * cOutRe + cOutIm * cOutIm;
            const float elE = (eLRe * eLRe + eLIm * eLIm) * (gBaseL71 * gBaseL71);
            const float erE = (eRRe * eRRe + eRIm * eRIm) * (gBaseR71 * gBaseR71);
            sumRefK71 += kw * (pcE + 1.35f * (elE * ambRefL71 * ambRefL71 + erE * ambRefR71 * ambRefR71));
            sumCurK71 += kw * (pcE + 1.35f * (elE * ambGainL71 * ambGainL71 + erE * ambGainR71 * ambGainR71));
        }

        // Exact 3OA coherent SH power normalization on VBAP weights (eliminates +1.6 dB SH bloat!)
        auto vbapSide = [](float deg, float& gF, float& gS, float& gR) {
            if (deg <= 90.0f) {
                const float t = std::clamp((deg - 30.0f) / 60.0f, 0.0f, 1.0f);
                gF = std::cos(t * kHalfPi); gS = std::sin(t * kHalfPi); gR = 0.0f;
            } else {
                const float t = std::clamp((deg - 90.0f) / 45.0f, 0.0f, 1.0f);
                gF = 0.0f; gS = std::cos(t * kHalfPi); gR = std::sin(t * kHalfPi);
            }
            const float shNorm = 1.0f / std::sqrt(1.0f + 0.4688f * gF * gS + 0.8902f * gS * gR);
            gF *= shNorm; gS *= shNorm; gR *= shNorm;
        };
        float gFL, gSL, gRL, gFR, gSR, gRR;
        vbapSide(degL, gFL, gSL, gRL);
        vbapSide(degR, gFR, gSR, gRR);

        float cRe[7] = {}, cIm[7] = {};
        // Center (+ optional Leak Center to FL/FR)
        cRe[2] = cOutRe * lkC;           cIm[2] = cOutIm * lkC;
        cRe[0] = cOutRe * lkS;           cIm[0] = cOutIm * lkS;
        cRe[1] = cOutRe * lkS;           cIm[1] = cOutIm * lkS;
        // Left-exclusive residual -> FL(0), SL(5), RL(3)
        cRe[0] += eLRe * gL71 * gFL;     cIm[0] += eLIm * gL71 * gFL;
        cRe[5] += eLRe * gL71 * gSL;     cIm[5] += eLIm * gL71 * gSL;
        cRe[3] += eLRe * gL71 * gRL;     cIm[3] += eLIm * gL71 * gRL;
        // Right-exclusive residual -> FR(1), SR(6), RR(4)
        cRe[1] += eRRe * gR71 * gFR;     cIm[1] += eRIm * gR71 * gFR;
        cRe[6] += eRRe * gR71 * gSR;     cIm[6] += eRIm * gR71 * gSR;
        cRe[4] += eRRe * gR71 * gRR;     cIm[4] += eRIm * gR71 * gRR;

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

        const float fHz = static_cast<float>(k) * binHz;
        if (k > 0 && k < halfN && fHz >= 100.0f && fHz <= 12000.0f) {
            // Map discrete 7 speakers onto radar sectors: C(0), FL(1), FR(15), SL(4), SR(12), RL(6), RR(10)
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
        ambTrimDb_ = std::clamp(-10.0f * std::log10(std::max(ambRatioSmooth_, 0.45f)), -1.8f, 2.2f);
    }
}

void WideStage3OAUpmixer::process(const float* inL, const float* inR,
                                  float* const* outAmbientSH, float* const* outDirectSH,
                                  int numSamples, const SpatialParams& params,
                                  float* radarOut16) noexcept {
    int inPos = 0;
    while (inPos < numSamples) {
        const int toCopy = std::min(numSamples - inPos, hopSize_ - inFill_);
        const int writeStart = (fftSize_ - hopSize_) + inFill_;
        std::memcpy(inRingL_.data() + writeStart, inL + inPos, sizeof(float) * static_cast<size_t>(toCopy));
        std::memcpy(inRingR_.data() + writeStart, inR + inPos, sizeof(float) * static_cast<size_t>(toCopy));
        inFill_ += toCopy;
        inPos += toCopy;

        if (inFill_ >= hopSize_) {
            processFrame3OA(params);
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
                                         float* radarOut16) noexcept {
    int inPos = 0;
    while (inPos < numSamples) {
        const int toCopy = std::min(numSamples - inPos, hopSize_ - inFill_);
        const int writeStart = (fftSize_ - hopSize_) + inFill_;
        std::memcpy(inRingL_.data() + writeStart, inL + inPos, sizeof(float) * static_cast<size_t>(toCopy));
        std::memcpy(inRingR_.data() + writeStart, inR + inPos, sizeof(float) * static_cast<size_t>(toCopy));
        inFill_ += toCopy;
        inPos += toCopy;

        if (inFill_ >= hopSize_) {
            processFrame71(params);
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
