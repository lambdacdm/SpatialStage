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
constexpr float kEps = 1e-18f;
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
            algoLatency_ = synSize_ - hopSize_;  // 128 @ 48k
            break;
        case LatencyMode::MusicHighRes:
            fftSize_   = 2048 * srMult;
            synSize_   = fftSize_;
            hopSize_   = 256 * srMult;
            synOffset_ = 0;
            algoLatency_ = fftSize_ - hopSize_;  // 1792 @ 48k
            break;
        case LatencyMode::MusicBalanced:
        default:
            fftSize_   = 1024 * srMult;
            synSize_   = fftSize_;
            hopSize_   = 256 * srMult;
            synOffset_ = 0;
            algoLatency_ = fftSize_ - hopSize_;  // 768 @ 48k
            break;
    }

    fft_.prepare(fftSize_);
    buildWindows();

    // Time constants for per-hop covariance IIR smoothing (8 ms attack, 35 ms release)
    const double hopSec = static_cast<double>(hopSize_) / sampleRate_;
    atkAlpha_ = static_cast<float>(1.0 - std::exp(-hopSec / 0.008));
    relAlpha_ = static_cast<float>(1.0 - std::exp(-hopSec / 0.035));

    inRingL_.assign(static_cast<size_t>(fftSize_), 0.0f);
    inRingR_.assign(static_cast<size_t>(fftSize_), 0.0f);
    inFill_ = 0;

    outCap_ = std::max(maxBlockSize + hopSize_ * 2 + 64, 2048);
    outAvail_ = 0;
    for (int u = 0; u < kNumUniqueHoriz; ++u) {
        olaAmb_[u].assign(static_cast<size_t>(synSize_), 0.0f);
        olaDir_[u].assign(static_cast<size_t>(synSize_), 0.0f);
        fifoAmb_[u].assign(static_cast<size_t>(outCap_), 0.0f);
        fifoDir_[u].assign(static_cast<size_t>(outCap_), 0.0f);
        specAmb_[u].assign(static_cast<size_t>(fftSize_), 0.0f);
        specDir_[u].assign(static_cast<size_t>(fftSize_), 0.0f);
    }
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
    covLRIm_.assign(nBins, 0.0f);
    smLL_.assign(nBins, 0.0f);
    smRR_.assign(nBins, 0.0f);
    smLRRe_.assign(nBins, 0.0f);
    prevBinMag_.assign(nBins, 0.0f);

    diffuseSynth_.prepare(sampleRate_);
    for (int q = 0; q < kNumSH; ++q) {
        diffScratch_[q].assign(static_cast<size_t>(std::max(maxBlockSize, 512)), 0.0f);
        diffScratchPtrs_[q] = diffScratch_[q].data();
    }
    std::memset(radarSmooth_, 0, sizeof(radarSmooth_));
}

void WideStage3OAUpmixer::buildWindows() {
    winAna_.assign(static_cast<size_t>(fftSize_), 0.0f);
    winSyn_.assign(static_cast<size_t>(synSize_), 0.0f);

    if (synSize_ < fftSize_) {
        // Asymmetric Mauler & Martin window:
        //   Left rising quarter-sine [0 .. N - hop - 1]
        //   Right falling quarter-sine [N - hop .. N - 1]
        //   Synthesis window nonzero ONLY on [N - synSize .. N - 1], exact COLA = 1.0!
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
            const float w = std::sin(kPi * (static_cast<float>(n) + 0.5f) / static_cast<float>(fftSize_));
            winAna_[static_cast<size_t>(n)] = w;
        }
        // Normalize synthesis window for exact COLA across arbitrary overlap (4x or 8x)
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
        std::fill(olaDir_[u].begin(), olaDir_[u].end(), 0.0f);
    }
    std::fill(olaDiffL_.begin(), olaDiffL_.end(), 0.0f);
    std::fill(olaDiffR_.begin(), olaDiffR_.end(), 0.0f);
    std::fill(covLL_.begin(), covLL_.end(), 0.0f);
    std::fill(covRR_.begin(), covRR_.end(), 0.0f);
    std::fill(covLRRe_.begin(), covLRRe_.end(), 0.0f);
    std::fill(covLRIm_.begin(), covLRIm_.end(), 0.0f);
    std::fill(prevBinMag_.begin(), prevBinMag_.end(), 0.0f);
    diffuseSynth_.reset();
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

    // 2. Update temporally smoothed 2x2 Hermitian spatial covariance (asymmetric attack/release)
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
        const float pLRIm = lIm * rRe - lRe * rIm;

        const float totNow = pLL + pRR;
        const float totOld = covLL_[static_cast<size_t>(k)] + covRR_[static_cast<size_t>(k)];
        const float alpha = (totNow > totOld) ? atkAlpha_ : relAlpha_;
        const float oneMinus = 1.0f - alpha;

        covLL_[static_cast<size_t>(k)]   = oneMinus * covLL_[static_cast<size_t>(k)]   + alpha * pLL;
        covRR_[static_cast<size_t>(k)]   = oneMinus * covRR_[static_cast<size_t>(k)]   + alpha * pRR;
        covLRRe_[static_cast<size_t>(k)] = oneMinus * covLRRe_[static_cast<size_t>(k)] + alpha * pLRRe;
        covLRIm_[static_cast<size_t>(k)] = oneMinus * covLRIm_[static_cast<size_t>(k)] + alpha * pLRIm;
    }

    // 3. ERB-adaptive frequency smoothing on covariance:
    //    <500 Hz: 0 cross-bin (preserves intra-ERB dual instruments!)
    //    500..2000 Hz: 3-bin [0.15, 0.70, 0.15]
    //    >2000 Hz: 5-bin [0.10, 0.20, 0.40, 0.20, 0.10]
    const float binHz = static_cast<float>(sampleRate_) / static_cast<float>(N);
    for (int k = 0; k < nBins; ++k) {
        const float fHz = static_cast<float>(k) * binHz;
        if (fHz < 500.0f || k == 0 || k == halfN) {
            smLL_[static_cast<size_t>(k)]   = covLL_[static_cast<size_t>(k)];
            smRR_[static_cast<size_t>(k)]   = covRR_[static_cast<size_t>(k)];
            smLRRe_[static_cast<size_t>(k)] = covLRRe_[static_cast<size_t>(k)];
        } else if (fHz < 2000.0f || k == 1 || k == halfN - 1) {
            smLL_[static_cast<size_t>(k)]   = 0.15f * covLL_[k - 1]   + 0.70f * covLL_[k]   + 0.15f * covLL_[k + 1];
            smRR_[static_cast<size_t>(k)]   = 0.15f * covRR_[k - 1]   + 0.70f * covRR_[k]   + 0.15f * covRR_[k + 1];
            smLRRe_[static_cast<size_t>(k)] = 0.15f * covLRRe_[k - 1] + 0.70f * covLRRe_[k] + 0.15f * covLRRe_[k + 1];
        } else {
            smLL_[static_cast<size_t>(k)]   = 0.10f * covLL_[k - 2]   + 0.20f * covLL_[k - 1]   + 0.40f * covLL_[k]   + 0.20f * covLL_[k + 1]   + 0.10f * covLL_[k + 2];
            smRR_[static_cast<size_t>(k)]   = 0.10f * covRR_[k - 2]   + 0.20f * covRR_[k - 1]   + 0.40f * covRR_[k]   + 0.20f * covRR_[k + 1]   + 0.10f * covRR_[k + 2];
            smLRRe_[static_cast<size_t>(k)] = 0.10f * covLRRe_[k - 2] + 0.20f * covLRRe_[k - 1] + 0.40f * covLRRe_[k] + 0.20f * covLRRe_[k + 1] + 0.10f * covLRRe_[k + 2];
        }
    }

    const float thetaMaxRad = std::clamp(params.stretchMaxDeg, 30.0f, 135.0f) * kDeg2Rad;
    const float gamma = std::clamp(params.stretchCurve, 0.6f, 2.0f);
    const float vocalDirectBase = std::clamp(params.vocalDirectMix, 0.0f, 1.0f);
    const float rearAirLin = std::pow(10.0f, std::clamp(params.rearAirDb, 0.0f, 1.5f) / 20.0f);

    float frameRadar[kRadarSectors] = {};

    // 4. Per-bin Exact Orthogonal Linear 2x2 PCA / Wiener Decomposition -> 3OA SH encoding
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

        // Linear projection s_par = gL*L + gR*R and orthogonal residual x_perp
        const float sParRe = gL * lRe + gR * rRe;
        const float sParIm = gL * lIm + gR * rIm;

        const float dRe = alphaD * sParRe;
        const float dIm = alphaD * sParIm;

        // Ambient stereo residual: A = (X - sPar*g) + (alphaApar*sPar)*g = X + (alphaApar - 1)*sPar*g
        const float kAmbPar = alphaApar - 1.0f;
        const float aLRe = lRe + (kAmbPar * gL) * sParRe;
        const float aLIm = lIm + (kAmbPar * gL) * sParIm;
        const float aRRe = rRe + (kAmbPar * gR) * sParRe;
        const float aRIm = rIm + (kAmbPar * gR) * sParIm;

        // Studio constant-power pan remap u = (2/pi)*asin(pDir) -> stretched azimuth phi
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

        // Amplitude-complementary Center Direct clarity split at the EXACT SAME azimuth!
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
        const float sh[kNumUniqueHoriz] = {
            1.0f,
            s1,
            c1,
            kSqrt3Over2 * std::sin(2.0f * az),
            kSqrt3Over2 * std::cos(2.0f * az),
            kSqrt5Over8 * std::sin(3.0f * az),
            kSqrt5Over8 * std::cos(3.0f * az)
        };

        if (k == 0) {
            for (int uIdx = 0; uIdx < kNumUniqueHoriz; ++uIdx) {
                specAmb_[uIdx][0] = dAmbRe * sh[uIdx];
                specDir_[uIdx][0] = dDirRe * sh[uIdx];
            }
            specDiffL_[0] = aLRe;
            specDiffR_[0] = aRRe;
        } else if (k == halfN) {
            for (int uIdx = 0; uIdx < kNumUniqueHoriz; ++uIdx) {
                specAmb_[uIdx][1] = dAmbRe * sh[uIdx];
                specDir_[uIdx][1] = dDirRe * sh[uIdx];
            }
            specDiffL_[1] = aLRe;
            specDiffR_[1] = aRRe;
        } else {
            const int re = 2 * k;
            const int im = re + 1;
            for (int uIdx = 0; uIdx < kNumUniqueHoriz; ++uIdx) {
                const float w = sh[uIdx];
                specAmb_[uIdx][re] = dAmbRe * w;
                specAmb_[uIdx][im] = dAmbIm * w;
                specDir_[uIdx][re] = dDirRe * w;
                specDir_[uIdx][im] = dDirIm * w;
            }
            specDiffL_[re] = aLRe; specDiffL_[im] = aLIm;
            specDiffR_[re] = aRRe; specDiffR_[im] = aRIm;
        }

        // Accumulate visual 360-deg radar energy (skip DC/Nyquist)
        if (k > 0 && k < halfN && fHz >= 100.0f && fHz <= 12000.0f) {
            const float dE = dRe * dRe + dIm * dIm;
            const float aE = (aLRe * aLRe + aLIm * aLIm + aRRe * aRRe + aRIm * aRIm) * params.ambienceAmount;
            // Map az in [-pi, +pi] -> sector [0..15] (0 = front, CCW)
            float normAz = az / kTwoPi;
            if (normAz < 0.0f) normAz += 1.0f;
            int sec = static_cast<int>(std::round(normAz * kRadarSectors)) & (kRadarSectors - 1);
            frameRadar[sec] += dE;
            const float diffPerSec = aE * (1.0f / kRadarSectors);
            for (int s = 0; s < kRadarSectors; ++s) frameRadar[s] += diffPerSec;
        }
    }

    // 5. Inverse FFTs + COLA overlap-add (ONLY [synOffset_ .. fftSize_-1]!)
    auto runIfftOla = [&](const std::vector<float>& spec, std::vector<float>& ola, std::vector<float>& fifo) {
        fft_.inverse(spec.data(), tmpTime_.data());
        for (int m = 0; m < synSize_; ++m) {
            ola[static_cast<size_t>(m)] += tmpTime_[static_cast<size_t>(synOffset_ + m)] * winSyn_[static_cast<size_t>(m)];
        }
        // Append finalized `hopSize_` samples to output FIFO
        std::memcpy(fifo.data() + outAvail_, ola.data(), sizeof(float) * static_cast<size_t>(hopSize_));
        // Shift OLA tail left by hopSize_
        const int remain = synSize_ - hopSize_;
        if (remain > 0) {
            std::memmove(ola.data(), ola.data() + hopSize_, sizeof(float) * static_cast<size_t>(remain));
        }
        std::memset(ola.data() + remain, 0, sizeof(float) * static_cast<size_t>(hopSize_));
    };

    for (int uIdx = 0; uIdx < kNumUniqueHoriz; ++uIdx) {
        runIfftOla(specAmb_[uIdx], olaAmb_[uIdx], fifoAmb_[uIdx]);
        runIfftOla(specDir_[uIdx], olaDir_[uIdx], fifoDir_[uIdx]);
    }
    runIfftOla(specDiffL_, olaDiffL_, fifoDiffL_);
    runIfftOla(specDiffR_, olaDiffR_, fifoDiffR_);
    outAvail_ += hopSize_;

    // Smooth radar display energy (normalize by FFT size^2)
    const float invNorm = 1.0f / (static_cast<float>(N) * static_cast<float>(N));
    for (int s = 0; s < kRadarSectors; ++s) {
        const float rms = std::sqrt(frameRadar[s] * invNorm);
        radarSmooth_[s] = 0.75f * radarSmooth_[s] + 0.25f * rms;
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
            // Shift sliding input ring left by hopSize_ for next hop
            const int keep = fftSize_ - hopSize_;
            std::memmove(inRingL_.data(), inRingL_.data() + hopSize_, sizeof(float) * static_cast<size_t>(keep));
            std::memmove(inRingR_.data(), inRingR_.data() + hopSize_, sizeof(float) * static_cast<size_t>(keep));
            inFill_ = 0;
        }
    }

    // 2. Zero outputs and emit `numSamples` from ready FIFO (reconstruct full 16-ch 3OA)
    for (int q = 0; q < kNumSH; ++q) {
        std::memset(outAmbientSH[q], 0, sizeof(float) * static_cast<size_t>(numSamples));
        std::memset(outDirectSH[q],  0, sizeof(float) * static_cast<size_t>(numSamples));
    }

    const int emit = std::min(numSamples, outAvail_);
    if (emit > 0) {
        auto expand7To16 = [&](const std::array<std::vector<float>, kNumUniqueHoriz>& fifo,
                               float* const* dst16) {
            const float* f0  = fifo[0].data(); // ACN 0
            const float* f1  = fifo[1].data(); // ACN 1
            const float* f3  = fifo[2].data(); // ACN 3
            const float* f4  = fifo[3].data(); // ACN 4
            const float* f8  = fifo[4].data(); // ACN 8
            const float* f9  = fifo[5].data(); // ACN 9
            const float* f15 = fifo[6].data(); // ACN 15
            std::memcpy(dst16[0],  f0,  sizeof(float) * static_cast<size_t>(emit));
            std::memcpy(dst16[1],  f1,  sizeof(float) * static_cast<size_t>(emit));
            std::memcpy(dst16[3],  f3,  sizeof(float) * static_cast<size_t>(emit));
            std::memcpy(dst16[4],  f4,  sizeof(float) * static_cast<size_t>(emit));
            std::memcpy(dst16[8],  f8,  sizeof(float) * static_cast<size_t>(emit));
            std::memcpy(dst16[9],  f9,  sizeof(float) * static_cast<size_t>(emit));
            std::memcpy(dst16[15], f15, sizeof(float) * static_cast<size_t>(emit));
            for (int i = 0; i < emit; ++i) {
                dst16[6][i]  = -0.5f * f0[i];
                dst16[11][i] = -kSqrt3Over8 * f1[i];
                dst16[13][i] = -kSqrt3Over8 * f3[i];
            }
        };

        expand7To16(fifoAmb_, outAmbientSH);
        expand7To16(fifoDir_, outDirectSH);

        // 3. Direct 16-SH causal all-pass diffuse synthesis -> calibrated Ambient/Direct split
        const float ambAmt = std::clamp(params.ambienceAmount, 0.0f, 1.5f);
        if (ambAmt > 1e-5f) {
            diffuseSynth_.process(fifoDiffL_.data(), fifoDiffR_.data(),
                                  diffScratchPtrs_.data(), emit,
                                  ambAmt, params.heightAmount, true);
            // Amplitude-complementary split between Ambient & Direct:
            // OBR 3OAAmbient & 3OADirect are 0.0 deg phase-aligned (corr=1.000), so their
            // direct/early responses sum coherently in amplitude (gAmb + gDir = 1.0 prevents +3 dB boost!).
            const float sendAmb = std::clamp(params.diffuseAmbientSend, 0.0f, 1.0f);
            const float gAmb = sendAmb;
            const float gDir = 1.0f - sendAmb;
            for (int q = 0; q < kNumSH; ++q) {
                const float* src = diffScratch_[q].data();
                float* dA = outAmbientSH[q];
                float* dD = outDirectSH[q];
                for (int i = 0; i < emit; ++i) {
                    dA[i] += src[i] * gAmb;
                    dD[i] += src[i] * gDir;
                }
            }
        }

        // Shift FIFOs left by `emit`
        const int left = outAvail_ - emit;
        if (left > 0) {
            for (int u = 0; u < kNumUniqueHoriz; ++u) {
                std::memmove(fifoAmb_[u].data(), fifoAmb_[u].data() + emit, sizeof(float) * static_cast<size_t>(left));
                std::memmove(fifoDir_[u].data(), fifoDir_[u].data() + emit, sizeof(float) * static_cast<size_t>(left));
            }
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
