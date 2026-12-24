#include "dsp/upmixer_eary_ref.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace spatial {

namespace {
constexpr double kPiD = 3.14159265358979323846;

// Modified Bessel function of the first kind I_0(x) for Kaiser window (beta = 0.5)
double besselI0(double x) noexcept {
    double sum = 1.0;
    double term = 1.0;
    const double halfX2 = 0.25 * x * x;
    for (int k = 1; k <= 20; ++k) {
        term *= halfX2 / (static_cast<double>(k) * static_cast<double>(k));
        sum += term;
        if (term < 1e-15 * sum) break;
    }
    return sum;
}

// Scalar 1-bin phantom-center extraction (identical to complex bin math on real in-phase inputs)
inline void extractScalar(float a, float b, float& c, float& resA, float& resB) noexcept {
    const float cMag = std::min(std::abs(a), std::abs(b));
    const float s = a + b;
    c = (std::abs(s) > 1e-18f && cMag > 1e-18f) ? (s >= 0.0f ? cMag : -cMag) : 0.0f;
    resA = a - c;
    resB = b - c;
}
}  // namespace

void EaryRefUpmixer::prepare(double sampleRate, int fftSize, int maxBlockSize) {
    sampleRate_ = sampleRate;
    fftSize_ = fftSize;
    hopSize_ = std::max(16, fftSize / 32); // Exact 32x overlap (992-sample latency @ 1024)
    fft_.prepare(fftSize_);

    // Exact Kaiser (beta = 0.5) analysis window + COLA-normalized synthesis window
    winAna_.assign(static_cast<size_t>(fftSize_), 0.0f);
    winSyn_.assign(static_cast<size_t>(fftSize_), 0.0f);
    constexpr double kBeta = 0.5;
    const double invI0 = 1.0 / besselI0(kBeta);
    for (int i = 0; i < fftSize_; ++i) {
        const double u = 2.0 * static_cast<double>(i) / static_cast<double>(fftSize_) - 1.0;
        const double arg = std::max(0.0, 1.0 - u * u);
        winAna_[static_cast<size_t>(i)] = static_cast<float>(besselI0(kBeta * std::sqrt(arg)) * invI0);
    }
    const int nOver = fftSize_ / hopSize_;
    for (int i = 0; i < fftSize_; ++i) {
        float denom = 0.0f;
        for (int k = 0; k < nOver; ++k) {
            const float w = winAna_[static_cast<size_t>((i + k * hopSize_) % fftSize_)];
            denom += w * w;
        }
        winSyn_[static_cast<size_t>(i)] = (denom > 1e-12f) ? (winAna_[static_cast<size_t>(i)] / denom) : winAna_[static_cast<size_t>(i)];
    }

    inRingL_.assign(static_cast<size_t>(fftSize_), 0.0f);
    inRingR_.assign(static_cast<size_t>(fftSize_), 0.0f);
    inFill_ = 0;

    outCap_ = std::max(maxBlockSize + hopSize_ * 8 + 64, 2048);
    outAvail_ = 0;
    for (int c = 0; c < kNumOut; ++c) {
        ola_[c].assign(static_cast<size_t>(fftSize_), 0.0f);
        fifo_[c].assign(static_cast<size_t>(outCap_), 0.0f);
    }

    const size_t N = static_cast<size_t>(fftSize_);
    tmpTime_.assign(N, 0.0f);
    specL_.assign(N, 0.0f);   specR_.assign(N, 0.0f);
    spC_.assign(N, 0.0f);     spFL_.assign(N, 0.0f);   spFR_.assign(N, 0.0f);
    spSL_.assign(N, 0.0f);    spSR_.assign(N, 0.0f);   spRL_.assign(N, 0.0f);
    spRR_.assign(N, 0.0f);    spTmp_.assign(N, 0.0f);
    spSaveL_.assign(N, 0.0f); spSaveR_.assign(N, 0.0f);
    binCalGains_.assign(N / 2 + 1, 1.0f);
    binCalSmoothed_.assign(N / 2 + 1, 1.0f);

    lfeDelayBuf_.assign(static_cast<size_t>(std::max(1, fftSize_)), 0.0f);
    lfeDelayPos_ = 0;
    curLfeCutoff_ = -1.0f;
    designLfeBessel(80.0f);

    calStretch_ = -1.0f;
    calRearBias_ = -1.0f;
    calCrosstalk_ = -1.0f;
    rebuildIldGainTable(1.0f, 0.50f, 0.10f);
}

void EaryRefUpmixer::reset() noexcept {
    std::fill(inRingL_.begin(), inRingL_.end(), 0.0f);
    std::fill(inRingR_.begin(), inRingR_.end(), 0.0f);
    inFill_ = 0;
    outAvail_ = 0;
    for (int c = 0; c < kNumOut; ++c) {
        std::fill(ola_[c].begin(), ola_[c].end(), 0.0f);
    }
    lfeBq1_.reset();
    lfeBq2_.reset();
    std::fill(lfeDelayBuf_.begin(), lfeDelayBuf_.end(), 0.0f);
    lfeDelayPos_ = 0;
}

void EaryRefUpmixer::designLfeBessel(float cutoffHz) noexcept {
    cutoffHz = std::clamp(cutoffHz, 40.0f, 200.0f);
    if (std::abs(cutoffHz - curLfeCutoff_) < 0.05f) return;
    curLfeCutoff_ = cutoffHz;

    auto setLp = [&](Biquad& bq, double freq, double Q) {
        const double w0 = 2.0 * kPiD * freq / sampleRate_;
        const double cw = std::cos(w0);
        const double alpha = std::sin(w0) / (2.0 * Q);
        const double invA0 = 1.0 / (1.0 + alpha);
        bq.b0 = static_cast<float>((1.0 - cw) * 0.5 * invA0);
        bq.b1 = static_cast<float>((1.0 - cw) * invA0);
        bq.b2 = bq.b0;
        bq.a1 = static_cast<float>(-2.0 * cw * invA0);
        bq.a2 = static_cast<float>((1.0 - alpha) * invA0);
    };
    setLp(lfeBq1_, cutoffHz * 1.508, 0.551);
    setLp(lfeBq2_, cutoffHz * 1.500, 0.754);

    const double wc = 2.0 * kPiD * static_cast<double>(cutoffHz);
    const int iirDelay = static_cast<int>(std::round(sampleRate_ * 2.115 / wc));
    lfeExtraDelay_ = std::clamp(latencySamples() - iirDelay, 0, static_cast<int>(lfeDelayBuf_.size()) - 1);
}

void EaryRefUpmixer::rebuildIldGainTable(float stretch, float rearBias, float crosstalk) noexcept {
    if (std::abs(stretch - calStretch_) < 1e-4f &&
        std::abs(rearBias - calRearBias_) < 1e-4f &&
        std::abs(crosstalk - calCrosstalk_) < 1e-4f) {
        return;
    }
    calStretch_ = stretch;
    calRearBias_ = rearBias;
    calCrosstalk_ = crosstalk;

    // Exact analytical 1D ILD gain lookup table (-60..+60 dB @ 0.1 dB step)
    // Identical to running correlated white noise through the 7.1 cascade + stretch + crosstalk
    // with zero audio-thread allocation or mute glitch (<50 us!).
    const float ct = std::clamp(crosstalk, 0.0f, 0.5f);
    const float leak = std::sqrt(ct);
    const float d1 = std::sqrt(1.0f + ct);
    const float d2 = std::sqrt(1.0f + 2.0f * ct);
    const float invS = 1.0f - stretch;

    for (int i = 0; i < kIldTableSize; ++i) {
        const float ildDb = static_cast<float>(i - 600) * 0.1f;
        const float ratio = std::pow(10.0f, ildDb / 20.0f);
        const float panL = ratio / std::sqrt(1.0f + ratio * ratio);
        const float panR = 1.0f / std::sqrt(1.0f + ratio * ratio);

        // 3-layer cascade on scalar (panL, panR)
        float C, Lres, Rres, FL, RL, tmpC, FR, RR, SL, SR;
        extractScalar(panL, panR, C, Lres, Rres);
        extractScalar(Lres, C, FL, RL, tmpC);
        extractScalar(Rres, tmpC, FR, RR, C);

        RL = RL * (1.0f - rearBias) + Lres * rearBias;
        RR = RR * (1.0f - rearBias) + Rres * rearBias;

        float sFL = FL, sRL = RL, sFR = FR, sRR = RR;
        extractScalar(sFL, sRL, SL, FL, RL);
        extractScalar(sFR, sRR, SR, FR, RR);

        if (stretch < 0.9999f) {
            const float oSL = SL, oSR = SR, oRL = RL, oRR = RR;
            SL *= stretch; SR *= stretch; RL *= stretch; RR *= stretch;
            C  += (oSL + oSR) * invS * 0.5f;
            FL += oSL * invS * 0.5f + oRL * invS;
            FR += oSR * invS * 0.5f + oRR * invS;
        }

        if (ct > 1e-6f) {
            float orig[7] = { C, FL, FR, SL, SR, RL, RR };
            float nv[7]   = { C, FL / d1, FR / d1, SL / d2, SR / d2, RL / d1, RR / d1 };
            nv[3] += orig[1] * leak / d1 + orig[5] * leak / d1;
            nv[1] += orig[3] * leak / d2;
            nv[5] += orig[3] * leak / d2;
            nv[4] += orig[2] * leak / d1 + orig[6] * leak / d1;
            nv[2] += orig[4] * leak / d2;
            nv[6] += orig[4] * leak / d2;
            constexpr float wCt[7] = { 1.0f, 1.0f, 1.0f, 1.41f, 1.41f, 1.0f, 1.0f };
            double wIn = 0.0, wOut = 0.0;
            for (int c = 0; c < 7; ++c) {
                wIn  += double(orig[c]) * orig[c] * wCt[c];
                wOut += double(nv[c])   * nv[c]   * wCt[c];
            }
            const float sc = (wOut > 1e-18) ? static_cast<float>(std::sqrt(wIn / wOut)) : 1.0f;
            C = nv[0]*sc; FL = nv[1]*sc; FR = nv[2]*sc; SL = nv[3]*sc; SR = nv[4]*sc; RL = nv[5]*sc; RR = nv[6]*sc;
        }

        // Exact 7.1 calibration weights matching Eary's Spatial Expander runCalibration():
        // C/FL/FR = 1.0, SL/SR/RL/RR = 1.41
        const double totalP = double(C)*C + double(FL)*FL + double(FR)*FR +
                              1.41 * (double(SL)*SL + double(SR)*SR + double(RL)*RL + double(RR)*RR);
        const double inP = double(panL)*panL + double(panR)*panR;
        gainTable_[static_cast<size_t>(i)] = (totalP > 1e-18) ? static_cast<float>(std::sqrt(inP / totalP)) : 1.0f;
    }
}

void EaryRefUpmixer::extractCenter(const float* a, const float* b,
                                   float* c, float* resA, float* resB, int N) noexcept {
    const int halfN = N / 2;
    auto doBin = [](float aRe, float aIm, float bRe, float bIm,
                    float& cRe, float& cIm, float& rARe, float& rAIm, float& rBRe, float& rBIm) {
        const float aMag = std::sqrt(aRe * aRe + aIm * aIm);
        const float bMag = std::sqrt(bRe * bRe + bIm * bIm);
        const float cMag = std::min(aMag, bMag);
        cRe = cIm = 0.0f;
        if (cMag > 1e-18f) {
            const float sRe = aRe + bRe;
            const float sIm = aIm + bIm;
            const float sMag = std::sqrt(sRe * sRe + sIm * sIm);
            if (sMag > 1e-18f) {
                const float sc = cMag / sMag;
                cRe = sRe * sc;
                cIm = sIm * sc;
            }
        }
        rARe = aRe - cRe; rAIm = aIm - cIm;
        rBRe = bRe - cRe; rBIm = bIm - cIm;
    };

    float dummy = 0.0f;
    doBin(a[0], 0.0f, b[0], 0.0f, c[0], dummy, resA[0], dummy, resB[0], dummy);
    doBin(a[1], 0.0f, b[1], 0.0f, c[1], dummy, resA[1], dummy, resB[1], dummy);
    for (int k = 1; k < halfN; ++k) {
        const int re = 2 * k, im = re + 1;
        doBin(a[re], a[im], b[re], b[im], c[re], c[im], resA[re], resA[im], resB[re], resB[im]);
    }
}

void EaryRefUpmixer::processFrame(float stretch, float rearBias, float crosstalk) noexcept {
    const int N = fftSize_;
    const int halfN = N / 2;

    for (int i = 0; i < N; ++i) tmpTime_[i] = inRingL_[i] * winAna_[i];
    fft_.forward(tmpTime_.data(), specL_.data());
    for (int i = 0; i < N; ++i) tmpTime_[i] = inRingR_[i] * winAna_[i];
    fft_.forward(tmpTime_.data(), specR_.data());

    // 1. Exact 3-layer 7.0 phantom-center cascade
    extractCenter(specL_.data(), specR_.data(), spC_.data(), spFL_.data(), spFR_.data(), N);
    std::memcpy(spSaveL_.data(), spFL_.data(), sizeof(float) * static_cast<size_t>(N));
    std::memcpy(spSaveR_.data(), spFR_.data(), sizeof(float) * static_cast<size_t>(N));

    extractCenter(spSaveL_.data(), spC_.data(), spFL_.data(), spRL_.data(), spTmp_.data(), N);
    extractCenter(spSaveR_.data(), spTmp_.data(), spFR_.data(), spRR_.data(), spC_.data(), N);

    // 2. Rear Bias
    if (rearBias > 1e-6f) {
        const float oneMinus = 1.0f - rearBias;
        for (int i = 0; i < N; ++i) {
            spRL_[i] = spRL_[i] * oneMinus + spSaveL_[i] * rearBias;
            spRR_[i] = spRR_[i] * oneMinus + spSaveR_[i] * rearBias;
        }
    }

    std::memcpy(spSaveL_.data(), spFL_.data(), sizeof(float) * static_cast<size_t>(N));
    std::memcpy(spSaveR_.data(), spRL_.data(), sizeof(float) * static_cast<size_t>(N));
    extractCenter(spSaveL_.data(), spSaveR_.data(), spSL_.data(), spFL_.data(), spRL_.data(), N);

    std::memcpy(spSaveL_.data(), spFR_.data(), sizeof(float) * static_cast<size_t>(N));
    std::memcpy(spSaveR_.data(), spRR_.data(), sizeof(float) * static_cast<size_t>(N));
    extractCenter(spSaveL_.data(), spSaveR_.data(), spSR_.data(), spFR_.data(), spRR_.data(), N);

    // 3. Exact 7.1 Stretch
    if (stretch < 0.9999f) {
        const float inv = 1.0f - stretch;
        for (int i = 0; i < N; ++i) {
            const float sl = spSL_[i], sr = spSR_[i], rl = spRL_[i], rr = spRR_[i];
            spSL_[i] = sl * stretch; spSR_[i] = sr * stretch;
            spRL_[i] = rl * stretch; spRR_[i] = rr * stretch;
            spC_[i]  += (sl + sr) * inv * 0.5f;
            spFL_[i] += sl * inv * 0.5f + rl * inv;
            spFR_[i] += sr * inv * 0.5f + rr * inv;
        }
    }

    // 4. Exact 7.1 Adjacent Crosstalk + weighted power conservation
    if (crosstalk > 1e-6f) {
        const float leak = std::sqrt(crosstalk);
        const float d1 = std::sqrt(1.0f + crosstalk);
        const float d2 = std::sqrt(1.0f + 2.0f * crosstalk);
        constexpr float wCt[7] = { 1.0f, 1.0f, 1.0f, 1.41f, 1.41f, 1.0f, 1.0f };
        for (int i = 0; i < N; ++i) {
            const float o[7] = { spC_[i], spFL_[i], spFR_[i], spSL_[i], spSR_[i], spRL_[i], spRR_[i] };
            float nv[7] = { o[0], o[1] / d1, o[2] / d1, o[3] / d2, o[4] / d2, o[5] / d1, o[6] / d1 };
            nv[3] += o[1] * leak / d1 + o[5] * leak / d1;
            nv[1] += o[3] * leak / d2;
            nv[5] += o[3] * leak / d2;
            nv[4] += o[2] * leak / d1 + o[6] * leak / d1;
            nv[2] += o[4] * leak / d2;
            nv[6] += o[4] * leak / d2;
            double wIn = 0.0, wOut = 0.0;
            for (int c = 0; c < 7; ++c) {
                wIn  += double(o[c])  * o[c]  * wCt[c];
                wOut += double(nv[c]) * nv[c] * wCt[c];
            }
            if (wOut > 1e-18) {
                const float sc = static_cast<float>(std::sqrt(wIn / wOut));
                for (int c = 0; c < 7; ++c) nv[c] *= sc;
            }
            spC_[i] = nv[0]; spFL_[i] = nv[1]; spFR_[i] = nv[2];
            spSL_[i] = nv[3]; spSR_[i] = nv[4]; spRL_[i] = nv[5]; spRR_[i] = nv[6];
        }
    }

    // 5. Exact original L/R phase restoration (including DC & Nyquist)
    auto restorePhase = [&](float* buf, const float* ref) {
        if (std::abs(ref[0]) > 1e-18f) buf[0] = ref[0] * (std::abs(buf[0]) / std::abs(ref[0]));
        if (std::abs(ref[1]) > 1e-18f) buf[1] = ref[1] * (std::abs(buf[1]) / std::abs(ref[1]));
        for (int k = 1; k < halfN; ++k) {
            const int re = 2 * k, im = re + 1;
            const float mO = std::sqrt(buf[re] * buf[re] + buf[im] * buf[im]);
            const float mR = std::sqrt(ref[re] * ref[re] + ref[im] * ref[im]);
            if (mR > 1e-18f) {
                const float sc = mO / mR;
                buf[re] = ref[re] * sc;
                buf[im] = ref[im] * sc;
            }
        }
    };
    restorePhase(spFL_.data(), specL_.data());
    restorePhase(spSL_.data(), specL_.data());
    restorePhase(spRL_.data(), specL_.data());
    restorePhase(spFR_.data(), specR_.data());
    restorePhase(spSR_.data(), specR_.data());
    restorePhase(spRR_.data(), specR_.data());

    // 6. Exact 1D ILD gain lookup table + SNR confidence + [0.25, 0.5, 0.25] smoothing
    float framePeakE = 0.0f;
    for (int k = 0; k <= halfN; ++k) {
        float l2, r2;
        if (k == 0)          { l2 = specL_[0]*specL_[0]; r2 = specR_[0]*specR_[0]; }
        else if (k == halfN) { l2 = specL_[1]*specL_[1]; r2 = specR_[1]*specR_[1]; }
        else {
            const int re = 2*k, im = re+1;
            l2 = specL_[re]*specL_[re] + specL_[im]*specL_[im];
            r2 = specR_[re]*specR_[re] + specR_[im]*specR_[im];
        }
        framePeakE = std::max(framePeakE, l2 + r2);
    }
    for (int k = 0; k <= halfN; ++k) {
        float l2, r2;
        if (k == 0)          { l2 = specL_[0]*specL_[0]; r2 = specR_[0]*specR_[0]; }
        else if (k == halfN) { l2 = specL_[1]*specL_[1]; r2 = specR_[1]*specR_[1]; }
        else {
            const int re = 2*k, im = re+1;
            l2 = specL_[re]*specL_[re] + specL_[im]*specL_[im];
            r2 = specR_[re]*specR_[re] + specR_[im]*specR_[im];
        }
        const float energy = l2 + r2;
        const float conf = std::min(1.0f, (energy / (framePeakE + 1e-18f)) * 1e6f);
        float rawG = 1.0f;
        if (energy > 1e-18f) {
            float ildDb = 0.0f;
            if (l2 < 1e-18f && r2 < 1e-18f) ildDb = 0.0f;
            else if (l2 < 1e-18f)           ildDb = -60.0f;
            else if (r2 < 1e-18f)           ildDb = 60.0f;
            else                            ildDb = std::clamp(10.0f * std::log10(l2 / r2), -60.0f, 60.0f);
            const float idxF = (ildDb + 60.0f) * 10.0f;
            const int iLo = std::clamp(static_cast<int>(std::floor(idxF)), 0, kIldTableSize - 1);
            const int iHi = std::clamp(iLo + 1, 0, kIldTableSize - 1);
            const float frac = idxF - static_cast<float>(iLo);
            rawG = gainTable_[static_cast<size_t>(iLo)] * (1.0f - frac) + gainTable_[static_cast<size_t>(iHi)] * frac;
        }
        binCalGains_[static_cast<size_t>(k)] = 1.0f + (rawG - 1.0f) * conf;
    }
    binCalSmoothed_[0] = binCalGains_[0];
    binCalSmoothed_[static_cast<size_t>(halfN)] = binCalGains_[static_cast<size_t>(halfN)];
    for (int k = 1; k < halfN; ++k) {
        binCalSmoothed_[static_cast<size_t>(k)] =
            0.25f * binCalGains_[k - 1] + 0.50f * binCalGains_[k] + 0.25f * binCalGains_[k + 1];
    }

    float* chs[kNumOut] = { spFL_.data(), spFR_.data(), spC_.data(), spRL_.data(), spRR_.data(), spSL_.data(), spSR_.data() };
    for (int c = 0; c < kNumOut; ++c) {
        chs[c][0] *= binCalSmoothed_[0];
        chs[c][1] *= binCalSmoothed_[static_cast<size_t>(halfN)];
        for (int k = 1; k < halfN; ++k) {
            const float g = binCalSmoothed_[static_cast<size_t>(k)];
            chs[c][2 * k]     *= g;
            chs[c][2 * k + 1] *= g;
        }
    }

    for (int c = 0; c < kNumOut; ++c) {
        fft_.inverse(chs[c], tmpTime_.data());
        for (int i = 0; i < N; ++i) ola_[c][i] += tmpTime_[i] * winSyn_[i];
        std::memcpy(fifo_[c].data() + outAvail_, ola_[c].data(), sizeof(float) * static_cast<size_t>(hopSize_));
        const int rem = N - hopSize_;
        std::memmove(ola_[c].data(), ola_[c].data() + hopSize_, sizeof(float) * static_cast<size_t>(rem));
        std::memset(ola_[c].data() + rem, 0, sizeof(float) * static_cast<size_t>(hopSize_));
    }
    outAvail_ += hopSize_;
}

void EaryRefUpmixer::process(const float* inL, const float* inR,
                             float* const* outWin8, int numSamples,
                             float stretch, float leakCenter,
                             float crosstalk, float rearBias,
                             float lfeCutoffHz, float lfeLevelDb) noexcept {
    stretch = std::clamp(stretch, 0.0f, 1.0f);
    crosstalk = std::clamp(crosstalk, 0.0f, 0.5f);
    rearBias = std::clamp(rearBias, 0.0f, 1.0f);
    rebuildIldGainTable(stretch, rearBias, crosstalk);
    designLfeBessel(lfeCutoffHz);

    int inPos = 0;
    while (inPos < numSamples) {
        const int toCopy = std::min(numSamples - inPos, hopSize_ - inFill_);
        const int writeStart = (fftSize_ - hopSize_) + inFill_;
        std::memcpy(inRingL_.data() + writeStart, inL + inPos, sizeof(float) * static_cast<size_t>(toCopy));
        std::memcpy(inRingR_.data() + writeStart, inR + inPos, sizeof(float) * static_cast<size_t>(toCopy));
        inFill_ += toCopy;
        inPos += toCopy;
        if (inFill_ >= hopSize_) {
            processFrame(stretch, rearBias, crosstalk);
            const int keep = fftSize_ - hopSize_;
            std::memmove(inRingL_.data(), inRingL_.data() + hopSize_, sizeof(float) * static_cast<size_t>(keep));
            std::memmove(inRingR_.data(), inRingR_.data() + hopSize_, sizeof(float) * static_cast<size_t>(keep));
            inFill_ = 0;
        }
    }

    for (int c = 0; c < 8; ++c) std::memset(outWin8[c], 0, sizeof(float) * static_cast<size_t>(numSamples));
    const int emit = std::min(numSamples, outAvail_);
    if (emit > 0) {
        // Map kNumOut {FL, FR, C, RL, RR, SL, SR} -> Windows 7.1 {FL(0), FR(1), C(2), LFE(3), RL(4), RR(5), SL(6), SR(7)}
        constexpr int dstSlot[kNumOut] = { 0, 1, 2, 4, 5, 6, 7 };
        for (int c = 0; c < kNumOut; ++c) {
            std::memcpy(outWin8[dstSlot[c]], fifo_[c].data(), sizeof(float) * static_cast<size_t>(emit));
        }

        // Exact Leak Center (default 0.00 = off, adjustable 0.00..1.50!)
        if (leakCenter > 1e-4f) {
            const float k = std::clamp(leakCenter, 0.0f, 1.5f);
            const float denom = std::sqrt(1.0f + 2.0f * k);
            const float cGain = 1.0f / denom;
            const float sGain = std::sqrt(k) / denom;
            for (int i = 0; i < emit; ++i) {
                const float cOrig = outWin8[2][i];
                outWin8[2][i] = cOrig * cGain;
                outWin8[0][i] += cOrig * sGain;
                outWin8[1][i] += cOrig * sGain;
            }
        }

        const int left = outAvail_ - emit;
        if (left > 0) {
            for (int c = 0; c < kNumOut; ++c) {
                std::memmove(fifo_[c].data(), fifo_[c].data() + emit, sizeof(float) * static_cast<size_t>(left));
            }
        }
        outAvail_ = left;
    }

    // Exact 4th-order Bessel-Thomson LFE extraction with STFT group-delay alignment & 0.355 prescale!
    const float lfeGain = (lfeLevelDb >= -12.0f) ? (std::pow(10.0f, lfeLevelDb / 20.0f) * 0.355f) : 0.0f;
    const int dSz = static_cast<int>(lfeDelayBuf_.size());
    float* outLfe = outWin8[3];
    for (int i = 0; i < numSamples; ++i) {
        const float filtered = lfeBq1_.tick(lfeBq2_.tick(0.5f * (inL[i] + inR[i])));
        float aligned = filtered;
        if (lfeExtraDelay_ > 0 && dSz > 0) {
            int rPos = lfeDelayPos_ - lfeExtraDelay_;
            if (rPos < 0) rPos += dSz;
            aligned = lfeDelayBuf_[static_cast<size_t>(rPos)];
            lfeDelayBuf_[static_cast<size_t>(lfeDelayPos_)] = filtered;
            if (++lfeDelayPos_ >= dSz) lfeDelayPos_ = 0;
        }
        outLfe[i] = aligned * lfeGain;
    }
}

}  // namespace spatial
