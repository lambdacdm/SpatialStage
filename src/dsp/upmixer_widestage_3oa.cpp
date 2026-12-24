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
    // Every unit SN3D 3OA plane wave has sum_{q=0}^{15} Y_q^2 == 4.0 exactly!
    double sumSq = 0.0;
    for (int q = 0; q < 16; ++q) sumSq += static_cast<double>(sh[q]) * sh[q];
    if (sumSq > 1e-12) {
        const float sc = static_cast<float>(std::sqrt(4.0 / sumSq));
        for (int q = 0; q < 16; ++q) sh[q] *= sc;
    }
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
            // Mauler & Martin asymmetric STFT: 1024-pt analysis (~54 Hz BW),
            // 256-pt synthesis, hop=128 -> only 128 samples (2.67 ms @ 48k) delay!
            fftSize_   = 1024 * srMult;
            synSize_   = 256 * srMult;
            hopSize_   = 128 * srMult;
            synOffset_ = fftSize_ - synSize_;
            algoLatency_ = synSize_ - hopSize_;  // 128 @ 48k (2.67 ms)
            break;
        case LatencyMode::MusicHighRes:
            fftSize_   = 2048 * srMult;
            synSize_   = fftSize_;
            hopSize_   = 256 * srMult;
            synOffset_ = 0;
            algoLatency_ = fftSize_ - hopSize_;  // 1792 @ 48k (37.33 ms)
            break;
        case LatencyMode::MusicBalanced:
        default:
            // 8x overlap (1024 / 128) -> silky transient precision & ultra-clean stereo separation!
            fftSize_   = 1024 * srMult;
            synSize_   = fftSize_;
            hopSize_   = 128 * srMult;
            synOffset_ = 0;
            algoLatency_ = fftSize_ - hopSize_;  // 896 @ 48k (18.67 ms)
            break;
    }

    fft_.prepare(fftSize_);
    buildWindows();

    // Fast, crisp per-hop covariance tracking (3 ms attack, 12 ms release)
    const double hopSec = static_cast<double>(hopSize_) / sampleRate_;
    atkAlpha_ = static_cast<float>(1.0 - std::exp(-hopSec / 0.003));
    relAlpha_ = static_cast<float>(1.0 - std::exp(-hopSec / 0.012));

    // Precompute Parseval-normalized frontal vocal bloom (eliminates pinched 0-deg HRTF notch!)
    computeCenterBloomSH3(0.35f, bloomFull_);
    constexpr int kHorizMap[kNumUniqueHoriz] = { 0, 1, 3, 4, 8, 9, 15 };
    for (int u = 0; u < kNumUniqueHoriz; ++u) {
        bloomHoriz_[u] = bloomFull_[kHorizMap[u]];
    }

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
        // Asymmetric Mauler & Martin window with exact COLA = 1.0
        const int leftLen = fftSize_ - hopSize_;
        for (int n = 0; n < leftLen; ++n) {
            winAna_[static_cast<size_t>(n)] =
                std::sin(kHalfPi * (static_cast<float>(n) + 0.5f) / static_cast<float>(leftLen));
        }
        for (int m = 0; m < hopSize_; ++m) {
            winAna_[static_cast<size_t>(leftLen + m)] =
                std::cos(kHalfPi * (static_cast<float>(m) + 0.5f) / static_cast<float>(hopSize_));
        }
        for (int m = 0; m < synSize_; ++m) {
            const float hann = std::sin(kPi * (static_cast<float>(m) + 0.5f) / static_cast<float>(synSize_));
            const float target = hann * hann;
            const float wa = std::max(winAna_[static_cast<size_t>(synOffset_ + m)], 1e-6f);
            winSyn_[static_cast<size_t>(m)] = target / wa;
        }
    } else {
        // Symmetric sqrt-Hann (Sine) analysis & synthesis windows with exact COLA normalization
        for (int n = 0; n < fftSize_; ++n) {
            winAna_[static_cast<size_t>(n)] =
                std::sin(kPi * (static_cast<float>(n) + 0.5f) / static_cast<float>(fftSize_));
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
}

void WideStage3OAUpmixer::processFrame(const SpatialParams& params) noexcept {
    const int N = fftSize_;
    const int halfN = N / 2;
    const int nBins = halfN + 1;

    // 1. Windowed forward FFT of L & R
    for (int i = 0; i < N; ++i) tmpTime_[static_cast<size_t>(i)] = inRingL_[static_cast<size_t>(i)] * winAna_[static_cast<size_t>(i)];
    fft_.forward(tmpTime_.data(), specL_.data());
    for (int i = 0; i < N; ++i) tmpTime_[static_cast<size_t>(i)] = inRingR_[static_cast<size_t>(i)] * winAna_[static_cast<size_t>(i)];
    fft_.forward(tmpTime_.data(), specR_.data());

    // 2. Fast temporally smoothed 2x2 Hermitian covariance (3 ms attack, 12 ms release)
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

    // 3. Minimal frequency smoothing: 0 cross-bin < 1.5 kHz (razor-sharp vocal/instrument separation!),
    //    gentle 3-bin [0.15, 0.70, 0.15] >= 1.5 kHz (no 5-bin stereo blur!)
    const float binHz = static_cast<float>(sampleRate_) / static_cast<float>(N);
    for (int k = 0; k < nBins; ++k) {
        const float fHz = static_cast<float>(k) * binHz;
        if (fHz < 1500.0f || k == 0 || k == halfN) {
            smLL_[static_cast<size_t>(k)]   = covLL_[static_cast<size_t>(k)];
            smRR_[static_cast<size_t>(k)]   = covRR_[static_cast<size_t>(k)];
            smLRRe_[static_cast<size_t>(k)] = covLRRe_[static_cast<size_t>(k)];
        } else {
            smLL_[static_cast<size_t>(k)]   = 0.15f * covLL_[k - 1]   + 0.70f * covLL_[k]   + 0.15f * covLL_[k + 1];
            smRR_[static_cast<size_t>(k)]   = 0.15f * covRR_[k - 1]   + 0.70f * covRR_[k]   + 0.15f * covRR_[k + 1];
            smLRRe_[static_cast<size_t>(k)] = 0.15f * covLRRe_[k - 1] + 0.70f * covLRRe_[k] + 0.15f * covLRRe_[k + 1];
        }
    }

    const float thetaMaxRad = std::clamp(params.stretchMaxDeg, 30.0f, 135.0f) * kDeg2Rad;
    const float gamma = std::clamp(params.stretchCurve, 0.50f, 1.60f);
    const float vocalDirectBase = std::clamp(params.vocalDirectMix, 0.0f, 1.0f);
    const float rearAirLin = std::pow(10.0f, std::clamp(params.rearAirDb, 0.0f, 1.5f) / 20.0f);

    // Precompute radar surround arc sectors for visual feedback
    const float azSideRad = std::min(90.0f * kDeg2Rad, std::max(45.0f * kDeg2Rad, thetaMaxRad * 0.85f));
    const float azRearRad = std::max(azSideRad, thetaMaxRad);
    auto azToSector = [](float az) {
        float normAz = az / kTwoPi;
        if (normAz < 0.0f) normAz += 1.0f;
        return static_cast<int>(std::round(normAz * kRadarSectors)) & (kRadarSectors - 1);
    };
    const int secSideL = azToSector( azSideRad), secSideR = azToSector(-azSideRad);
    const int secRearL = azToSector( azRearRad), secRearR = azToSector(-azRearRad);

    float frameRadar[kRadarSectors] = {};

    // 4. Per-bin Exact Orthogonal Linear 2x2 PCA / Wiener Decomposition -> 3OA SH + Phase-Intact (aL, aR)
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
        const float rPlus = std::max(0.0f, smLRRe_[static_cast<size_t>(k)]);
        const float T = pLL + pRR;
        const float Delta = pLL - pRR;
        const float disc = std::sqrt(Delta * Delta + 4.0f * rPlus * rPlus);
        const float lambda1 = 0.5f * (T + disc);

        // Unit matched-filter panning vector g = [gL, gR]
        float gL = 0.70710678f, gR = 0.70710678f;
        float pDir = 0.0f;
        float alphaD = 0.0f;
        if (disc > 1e-24f && lambda1 > 1e-24f) {
            const float ratio = std::clamp(Delta / (disc + kEps), -1.0f, 1.0f);
            gL = std::sqrt(0.5f * (1.0f + ratio));
            gR = std::sqrt(0.5f * (1.0f - ratio));
            pDir = std::clamp(Delta / (disc + 1e-6f * T + kEps), -1.0f, 1.0f);
            alphaD = std::sqrt(std::clamp(disc / (lambda1 + kEps), 0.0f, 1.0f));
        }
        const float alphaApar = std::sqrt(std::max(0.0f, 1.0f - alphaD * alphaD));

        // Linear projection s_par = gL*L + gR*R and orthogonal residual
        const float sParRe = gL * lRe + gR * rRe;
        const float sParIm = gL * lIm + gR * rIm;

        const float dRe = alphaD * sParRe;
        const float dIm = alphaD * sParIm;

        // Crisp, phase-intact ambient stereo residual (A_L, A_R)
        const float kAmbPar = alphaApar - 1.0f;
        const float aLRe = lRe + (kAmbPar * gL) * sParRe;
        const float aLIm = lIm + (kAmbPar * gL) * sParIm;
        const float aRRe = rRe + (kAmbPar * gR) * sParRe;
        const float aRIm = rIm + (kAmbPar * gR) * sParIm;

        // Concave studio constant-power pan expansion -> stretched azimuth phi
        // Positive azimuth = LEFT (+u => +phi), matching OBR ADM coordinate convention!
        const float u = (2.0f / kPi) * std::asin(pDir);
        const float absU = std::abs(u);
        const float stretchedAbs = std::pow(absU, gamma) * thetaMaxRad;
        const float az = (u >= 0.0f) ? stretchedAbs : -stretchedAbs;

        // Optional Rear Air compensation (capped <= +1.5 dB, >= 4.5 kHz, direct-only |az| > 105 deg)
        float dirGain = 1.0f;
        const float fHz = static_cast<float>(k) * binHz;
        if (rearAirLin > 1.0001f && fHz > 4500.0f) {
            constexpr float kRearStart = 105.0f * kDeg2Rad;
            constexpr float kRearFull  = 135.0f * kDeg2Rad;
            if (stretchedAbs > kRearStart) {
                const float angT = std::clamp((stretchedAbs - kRearStart) / (kRearFull - kRearStart), 0.0f, 1.0f);
                const float freqT = std::clamp((fHz - 4500.0f) / 3500.0f, 0.0f, 1.0f);
                dirGain = 1.0f + (rearAirLin - 1.0f) * angT * freqT;
            }
        }

        // Subtle amplitude-complementary Center Direct vocal presence polish (default 20%)
        float cDirect = 0.0f;
        if (vocalDirectBase > 1e-4f && absU < 0.25f) {
            const float t = std::cos(kHalfPi * (absU / 0.25f));
            cDirect = vocalDirectBase * (t * t);
        }
        const float wToDir = cDirect * dirGain;
        const float wToAmb = (1.0f - cDirect) * dirGain;

        const float dAmbRe = dRe * wToAmb, dAmbIm = dIm * wToAmb;
        const float dDirRe = dRe * wToDir, dDirIm = dIm * wToDir;

        // 7 unique horizontal 3OA SH weights: ACN 0, 1, 3, 4, 8, 9, 15
        const float s1 = std::sin(az);
        const float c1 = std::cos(az);
        float sh[kNumUniqueHoriz] = {
            1.0f,
            s1,
            c1,
            kSqrt3Over2 * std::sin(2.0f * az),
            kSqrt3Over2 * std::cos(2.0f * az),
            kSqrt5Over8 * std::sin(3.0f * az),
            kSqrt5Over8 * std::cos(3.0f * az)
        };

        // Smooth Parseval-normalized frontal vocal bloom near center (|u| < 0.35):
        // Prevents pinched 0-deg cone-of-confusion on headphones while keeping center rock-solid!
        if (absU < 0.35f) {
            const float t = std::cos(kHalfPi * (absU / 0.35f));
            const float b = t * t;
            const float oneMinusB = 1.0f - b;
            for (int uIdx = 0; uIdx < kNumUniqueHoriz; ++uIdx) {
                sh[uIdx] = oneMinusB * sh[uIdx] + b * bloomHoriz_[uIdx];
            }
        }

        if (k == 0) {
            for (int uIdx = 0; uIdx < kNumUniqueHoriz; ++uIdx) {
                specAmb_[uIdx][0] = dAmbRe * sh[uIdx];
            }
            specCenterDir_[0] = dDirRe;
            specDiffL_[0] = aLRe;
            specDiffR_[0] = aRRe;
        } else if (k == halfN) {
            for (int uIdx = 0; uIdx < kNumUniqueHoriz; ++uIdx) {
                specAmb_[uIdx][1] = dAmbRe * sh[uIdx];
            }
            specCenterDir_[1] = dDirRe;
            specDiffL_[1] = aLRe;
            specDiffR_[1] = aRRe;
        } else {
            const int re = 2 * k;
            const int im = re + 1;
            for (int uIdx = 0; uIdx < kNumUniqueHoriz; ++uIdx) {
                const float w = sh[uIdx];
                specAmb_[uIdx][re] = dAmbRe * w;
                specAmb_[uIdx][im] = dAmbIm * w;
            }
            specCenterDir_[re] = dDirRe; specCenterDir_[im] = dDirIm;
            specDiffL_[re] = aLRe;       specDiffL_[im] = aLIm;
            specDiffR_[re] = aRRe;       specDiffR_[im] = aRIm;
        }

        // Accumulate visual 360-deg radar energy (Direct + Left/Right Surround Arcs)
        if (k > 0 && k < halfN && fHz >= 100.0f && fHz <= 12000.0f) {
            const float dE = dRe * dRe + dIm * dIm;
            const float ambScale = params.ambienceAmount * params.ambienceAmount;
            const float aLE = (aLRe * aLRe + aLIm * aLIm) * ambScale;
            const float aRE = (aRRe * aRRe + aRIm * aRIm) * ambScale;
            frameRadar[azToSector(az)] += dE;
            frameRadar[secSideL] += aLE * 0.62f;
            frameRadar[secRearL] += aLE * 0.38f;
            frameRadar[secSideR] += aRE * 0.62f;
            frameRadar[secRearR] += aRE * 0.38f;
        }
    }

    // 5. Only 10 Inverse FFTs + COLA overlap-add (ONLY [synOffset_ .. fftSize_-1]!)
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
    runIfftOla(specDiffL_, olaDiffL_, fifoDiffL_);
    runIfftOla(specDiffR_, olaDiffR_, fifoDiffR_);
    outAvail_ += hopSize_;

    // Smooth radar display energy
    const float invNorm = 1.0f / (static_cast<float>(N) * static_cast<float>(N));
    for (int s = 0; s < kRadarSectors; ++s) {
        const float rms = std::sqrt(frameRadar[s] * invNorm);
        radarSmooth_[s] = 0.72f * radarSmooth_[s] + 0.28f * rms;
    }
}

void WideStage3OAUpmixer::process(const float* inL, const float* inR,
                                  float* const* outAmbientSH, float* const* outDirectSH,
                                  int numSamples, const SpatialParams& params,
                                  float* radarOut16) noexcept {
    // 1. Feed incoming samples into sliding STFT ring and execute hops as filled
    int inPos = 0;
    while (inPos < numSamples) {
        const int toCopy = std::min(numSamples - inPos, hopSize_ - inFill_);
        const int writeStart = (fftSize_ - hopSize_) + inFill_;
        std::memcpy(inRingL_.data() + writeStart, inL + inPos, sizeof(float) * static_cast<size_t>(toCopy));
        std::memcpy(inRingR_.data() + writeStart, inR + inPos, sizeof(float) * static_cast<size_t>(toCopy));
        inFill_ += toCopy;
        inPos += toCopy;

        if (inFill_ >= hopSize_) {
            processFrame(params);
            const int keep = fftSize_ - hopSize_;
            std::memmove(inRingL_.data(), inRingL_.data() + hopSize_, sizeof(float) * static_cast<size_t>(keep));
            std::memmove(inRingR_.data(), inRingR_.data() + hopSize_, sizeof(float) * static_cast<size_t>(keep));
            inFill_ = 0;
        }
    }

    // 2. Zero outputs and emit `numSamples` from ready FIFO
    for (int q = 0; q < kNumSH; ++q) {
        std::memset(outAmbientSH[q], 0, sizeof(float) * static_cast<size_t>(numSamples));
        std::memset(outDirectSH[q],  0, sizeof(float) * static_cast<size_t>(numSamples));
    }

    const int emit = std::min(numSamples, outAvail_);
    if (emit > 0) {
        // 2a. Expand 7 horizontal Direct bases -> 16-ch 3OA in outAmbientSH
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

        // 2b. Expand Center Direct vocal clarity polish -> outDirectSH using exact matching bloomFull_
        if (params.vocalDirectMix > 1e-4f) {
            const float* cDir = fifoCenterDir_.data();
            for (int q = 0; q < kNumSH; ++q) {
                const float w = bloomFull_[q];
                if (std::abs(w) < 1e-7f) continue;
                float* dst = outDirectSH[q];
                for (int i = 0; i < emit; ++i) dst[i] = cDir[i] * w;
            }
        }

        // 3. Phase-Intact 3D Left/Right Surround Arcs for (aL, aR) — ZERO metallic all-pass!
        const float ambAmt = std::clamp(params.ambienceAmount, 0.0f, 1.5f);
        if (ambAmt > 1e-5f) {
            const float thetaMax = std::clamp(params.stretchMaxDeg, 30.0f, 135.0f) * kDeg2Rad;
            const float azSide = std::min(90.0f * kDeg2Rad, std::max(45.0f * kDeg2Rad, thetaMax * 0.85f));
            const float azRear = std::max(azSide, thetaMax);
            const float elAmb  = (16.0f * std::clamp(params.heightAmount, 0.0f, 1.0f)) * kDeg2Rad;

            float shSL[kNumSH], shRL[kNumSH], shSR[kNumSH], shRR[kNumSH];
            computeFullSH3( azSide, elAmb,        shSL);
            computeFullSH3( azRear, elAmb * 0.5f, shRL);
            computeFullSH3(-azSide, elAmb,        shSR);
            computeFullSH3(-azRear, elAmb * 0.5f, shRR);

            float shAmbL[kNumSH], shAmbR[kNumSH];
            constexpr float wSide = 0.62f, wRear = 0.38f;
            for (int q = 0; q < kNumSH; ++q) {
                shAmbL[q] = wSide * shSL[q] + wRear * shRL[q];
                shAmbR[q] = wSide * shSR[q] + wRear * shRR[q];
            }
            normalizeParseval3OA(shAmbL);
            normalizeParseval3OA(shAmbR);

            // 0.92x Parseval reference keeps mono-to-antiphase energy flat (~3 dB span) & vocals rich!
            const float ambScale = ambAmt * 0.92f;
            const float sendAmb = std::clamp(params.diffuseAmbientSend, 0.0f, 1.0f);
            const float gAmb = sendAmb * ambScale;
            const float gDir = (1.0f - sendAmb) * ambScale;

            const float* aL = fifoDiffL_.data();
            const float* aR = fifoDiffR_.data();

            if (gDir <= 1e-6f) {
                // Fast unified-room path (100% into active OBR room!)
                for (int q = 0; q < kNumSH; ++q) {
                    const float wL = shAmbL[q] * gAmb;
                    const float wR = shAmbR[q] * gAmb;
                    if (std::abs(wL) < 1e-7f && std::abs(wR) < 1e-7f) continue;
                    float* dstA = outAmbientSH[q];
                    for (int i = 0; i < emit; ++i) {
                        dstA[i] += aL[i] * wL + aR[i] * wR;
                    }
                }
            } else {
                // Optional split path when user trims room reverb share below 100%
                for (int q = 0; q < kNumSH; ++q) {
                    const float wL = shAmbL[q];
                    const float wR = shAmbR[q];
                    if (std::abs(wL) < 1e-7f && std::abs(wR) < 1e-7f) continue;
                    float* dstA = outAmbientSH[q];
                    float* dstD = outDirectSH[q];
                    for (int i = 0; i < emit; ++i) {
                        const float v = aL[i] * wL + aR[i] * wR;
                        dstA[i] += v * gAmb;
                        dstD[i] += v * gDir;
                    }
                }
            }
        }

        // Shift FIFOs left by `emit`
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

}  // namespace spatial
