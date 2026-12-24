#ifdef SPATIALSTAGE_INTERNAL_AB_BENCH

#include "dsp/upmixer_eary_ref.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace spatial {

void EaryRefUpmixer::prepare(double sampleRate, int fftSize, int maxBlockSize) {
    sampleRate_ = sampleRate;
    fftSize_ = fftSize;
    hopSize_ = std::max(32, fftSize / 16);
    fft_.prepare(fftSize_);

    constexpr float kPi = 3.14159265358979323846f;
    winAna_.assign(static_cast<size_t>(fftSize_), 0.0f);
    winSyn_.assign(static_cast<size_t>(fftSize_), 0.0f);
    for (int i = 0; i < fftSize_; ++i) {
        winAna_[static_cast<size_t>(i)] =
            std::sin(kPi * (static_cast<float>(i) + 0.5f) / static_cast<float>(fftSize_));
    }
    const int nOver = fftSize_ / hopSize_;
    for (int i = 0; i < fftSize_; ++i) {
        float denom = 0.0f;
        for (int k = 0; k < nOver; ++k) {
            const float w = winAna_[static_cast<size_t>((i + k * hopSize_) % fftSize_)];
            denom += w * w;
        }
        winSyn_[static_cast<size_t>(i)] = winAna_[static_cast<size_t>(i)] / std::max(denom, 1e-12f);
    }

    inRingL_.assign(static_cast<size_t>(fftSize_), 0.0f);
    inRingR_.assign(static_cast<size_t>(fftSize_), 0.0f);
    inFill_ = 0;

    outCap_ = std::max(maxBlockSize + hopSize_ * 4 + 64, 2048);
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
}

void EaryRefUpmixer::reset() noexcept {
    std::fill(inRingL_.begin(), inRingL_.end(), 0.0f);
    std::fill(inRingR_.begin(), inRingR_.end(), 0.0f);
    inFill_ = 0;
    outAvail_ = 0;
    for (int c = 0; c < kNumOut; ++c) {
        std::fill(ola_[c].begin(), ola_[c].end(), 0.0f);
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

void EaryRefUpmixer::processFrame(float stretch) noexcept {
    const int N = fftSize_;
    const int halfN = N / 2;

    for (int i = 0; i < N; ++i) tmpTime_[i] = inRingL_[i] * winAna_[i];
    fft_.forward(tmpTime_.data(), specL_.data());
    for (int i = 0; i < N; ++i) tmpTime_[i] = inRingR_[i] * winAna_[i];
    fft_.forward(tmpTime_.data(), specR_.data());

    // 3-layer phantom-center cascade (7.0)
    extractCenter(specL_.data(), specR_.data(), spC_.data(), spFL_.data(), spFR_.data(), N);
    std::memcpy(spSaveL_.data(), spFL_.data(), sizeof(float) * static_cast<size_t>(N));
    std::memcpy(spSaveR_.data(), spFR_.data(), sizeof(float) * static_cast<size_t>(N));

    extractCenter(spSaveL_.data(), spC_.data(), spFL_.data(), spRL_.data(), spTmp_.data(), N);
    extractCenter(spSaveR_.data(), spTmp_.data(), spFR_.data(), spRR_.data(), spC_.data(), N);

    // Rear bias = 0.5
    for (int i = 0; i < N; ++i) {
        spRL_[i] = 0.5f * (spRL_[i] + spSaveL_[i]);
        spRR_[i] = 0.5f * (spRR_[i] + spSaveR_[i]);
    }

    std::memcpy(spSaveL_.data(), spFL_.data(), sizeof(float) * static_cast<size_t>(N));
    std::memcpy(spSaveR_.data(), spRL_.data(), sizeof(float) * static_cast<size_t>(N));
    extractCenter(spSaveL_.data(), spSaveR_.data(), spSL_.data(), spFL_.data(), spRL_.data(), N);

    std::memcpy(spSaveL_.data(), spFR_.data(), sizeof(float) * static_cast<size_t>(N));
    std::memcpy(spSaveR_.data(), spRR_.data(), sizeof(float) * static_cast<size_t>(N));
    extractCenter(spSaveL_.data(), spSaveR_.data(), spSR_.data(), spFR_.data(), spRR_.data(), N);

    // Stretch
    if (stretch < 0.999f) {
        const float inv = 1.0f - stretch;
        for (int i = 0; i < N; ++i) {
            spFL_[i] += (spRL_[i] + 0.5f * spSL_[i]) * inv;
            spFR_[i] += (spRR_[i] + 0.5f * spSR_[i]) * inv;
            spC_[i]  += 0.5f * (spSL_[i] + spSR_[i]) * inv;
            spSL_[i] *= stretch; spSR_[i] *= stretch;
            spRL_[i] *= stretch; spRR_[i] *= stretch;
        }
    }

    // Restore original L/R phases (classic Eary behavior) + per-bin power conservation
    auto restorePhase = [&](float* buf, const float* ref) {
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

    // Per-bin BS.1770 weighted power conservation (side weight = 1.41)
    float* chs[kNumOut] = {spFL_.data(), spFR_.data(), spC_.data(), spRL_.data(), spRR_.data(), spSL_.data(), spSR_.data()};
    constexpr float wCh[kNumOut] = {1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.41f, 1.41f};
    for (int k = 1; k < halfN; ++k) {
        const int re = 2 * k, im = re + 1;
        const float eIn = specL_[re] * specL_[re] + specL_[im] * specL_[im] +
                          specR_[re] * specR_[re] + specR_[im] * specR_[im];
        float eOut = 0.0f;
        for (int c = 0; c < kNumOut; ++c) {
            eOut += wCh[c] * (chs[c][re] * chs[c][re] + chs[c][im] * chs[c][im]);
        }
        if (eOut > 1e-18f && eIn > 1e-18f) {
            const float g = std::clamp(std::sqrt(eIn / eOut), 0.25f, 2.5f);
            for (int c = 0; c < kNumOut; ++c) {
                chs[c][re] *= g;
                chs[c][im] *= g;
            }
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
                             float stretch, float leakCenter) noexcept {
    int inPos = 0;
    while (inPos < numSamples) {
        const int toCopy = std::min(numSamples - inPos, hopSize_ - inFill_);
        const int writeStart = (fftSize_ - hopSize_) + inFill_;
        std::memcpy(inRingL_.data() + writeStart, inL + inPos, sizeof(float) * static_cast<size_t>(toCopy));
        std::memcpy(inRingR_.data() + writeStart, inR + inPos, sizeof(float) * static_cast<size_t>(toCopy));
        inFill_ += toCopy;
        inPos += toCopy;
        if (inFill_ >= hopSize_) {
            processFrame(stretch);
            const int keep = fftSize_ - hopSize_;
            std::memmove(inRingL_.data(), inRingL_.data() + hopSize_, sizeof(float) * static_cast<size_t>(keep));
            std::memmove(inRingR_.data(), inRingR_.data() + hopSize_, sizeof(float) * static_cast<size_t>(keep));
            inFill_ = 0;
        }
    }

    for (int c = 0; c < 8; ++c) std::memset(outWin8[c], 0, sizeof(float) * static_cast<size_t>(numSamples));
    const int emit = std::min(numSamples, outAvail_);
    if (emit > 0) {
        // Map kNumOut {FL, FR, C, RL, RR, SL, SR} -> Windows 7.1 {FL(0), FR(1), C(2), LFE(3)=0, RL(4), RR(5), SL(6), SR(7)}
        constexpr int dstSlot[kNumOut] = {0, 1, 2, 4, 5, 6, 7};
        for (int c = 0; c < kNumOut; ++c) {
            std::memcpy(outWin8[dstSlot[c]], fifo_[c].data(), sizeof(float) * static_cast<size_t>(emit));
        }
        // Leak Center
        if (leakCenter > 1e-4f) {
            const float k = std::clamp(leakCenter, 0.0f, 1.5f);
            const float cGain = 1.0f / std::sqrt(1.0f + 2.0f * k);
            const float sGain = std::sqrt(k) * cGain;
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
}

}  // namespace spatial

#endif  // SPATIALSTAGE_INTERNAL_AB_BENCH
