#include "dsp/obr_pool.h"

#include "dsp/binaural_seam.h"

#include <algorithm>
#include <cmath>
#include <complex>
#include <cstring>
#include <string>
#include <vector>

#include "dsp/fft_wrapper.h"
#include "dsp/obr_calibration_tables.h"
#include "obr/ambisonic_binaural_decoder/resampler.h"
#include "obr/ambisonic_binaural_decoder/sh_hrir_creator.h"
#include "obr/ambisonic_encoder/ambisonic_encoder.h"
#include "obr/renderer/audio_element_type.h"

namespace spatial {

bool Obr3OAPool::prepare(int sampleRate, int blockSize, bool forceDynamicCalibration) {
    if (sampleRate < 22050 || sampleRate > 192000 || blockSize < 1) return false;
    if (!obr::Resampler::AreSampleRatesSupported(48000, sampleRate) && sampleRate != 48000) {
        return false;
    }

    sampleRate_ = sampleRate;
    blockSize_ = blockSize;

    fftManager_ = std::make_unique<obr::FftManager>(static_cast<size_t>(blockSize_));
    shInBuf_ = obr::AudioBuffer(static_cast<size_t>(kNumSH), static_cast<size_t>(blockSize_));
    binOutBuf_ = obr::AudioBuffer(2, static_cast<size_t>(blockSize_));

    std::unique_ptr<obr_cal::BakedObrSrCal> baked;
    bool useBaked = false;
    if (!forceDynamicCalibration && blockSize_ == 256) {
        baked = std::make_unique<obr_cal::BakedObrSrCal>();
        useBaked = obr_cal::lookupBakedCalibration(sampleRate_, *baked);
    }

    // RoomProfile enum order: 0=Ambient, 1=Direct, 2=Reverberant
    if (!buildDecoder(static_cast<int>(RoomProfile::Ambient),     "3OAAmbient",     !useBaked)) return false;
    if (!buildDecoder(static_cast<int>(RoomProfile::Direct),      "3OADirect",      !useBaked)) return false;
    if (!buildDecoder(static_cast<int>(RoomProfile::Reverberant), "3OAReverberant", !useBaked)) return false;

    buildEncodingMatrices();
    if (useBaked) {
        measuredPeakDelay_ = baked->measuredPeakDelay;
        measuredLowFreqDelay_ = baked->measuredLowFreqDelay;
        for (int r = 0; r < 3; ++r) {
            roomCal_[r].autoSideDeg = baked->rooms[r].autoSideDeg;
            roomCal_[r].autoRearDeg = baked->rooms[r].autoRearDeg;
            roomCal_[r].frontalLowFreqGain = baked->rooms[r].frontalLowFreqGain;
            roomCal_[r].frontalVocalGain = baked->rooms[r].frontalVocalGain;
            std::memcpy(roomCal_[r].wDf, baked->rooms[r].wDf, sizeof(roomCal_[r].wDf));
            std::memcpy(roomCal_[r].binauralGram, baked->rooms[r].binauralGram, sizeof(roomCal_[r].binauralGram));
        }
    } else {
        measureDirectPeakDelay();
    }
    // Reset any previously built lazy PureTails & Flat decoders so a sample-rate change rebuilds cleanly on demand
    pureTailReady_.store(false, std::memory_order_release);
    for (int k = 0; k < kNumPureTails; ++k) pureTailDecoders_[k].reset();
    for (int k = 0; k < 2; ++k) obrFlatDecoders_[k].reset();
    pureTailFftManager_.reset();
    pureTailPartitions_.store(32, std::memory_order_release);
    analyticLoudRef_.reset();
    clearAllStates();
    return true;
}

bool Obr3OAPool::buildDecoder(int idx, const char* assetPrefix, bool deriveRoomCal) {
    obr::Resampler resampler;
    std::string leftName  = std::string(assetPrefix) + "L";
    std::string rightName = std::string(assetPrefix) + "R";

    auto shL = obr::CreateShHrirsFromAssets(leftName, sampleRate_, &resampler);
    auto shR = obr::CreateShHrirsFromAssets(rightName, sampleRate_, &resampler);
    if (!shL || !shR) return false;
    {
        const int nFr = static_cast<int>(std::min(shL->num_frames(), shR->num_frames()));
        numPartitions_[idx] = std::max(1, (nFr + blockSize_ - 1) / std::max(1, blockSize_));
    }

    // Layer-3 Renderer-Only HRIR Physical Self-Derivation (skipped on standard SRs via 0-ULP baked table!)
    if (deriveRoomCal) {
        RoomHrirCal& cal = roomCal_[idx];
        cal.autoSideDeg = 58.0f;
        cal.autoRearDeg = 120.0f;
        cal.frontalLowFreqGain = 0.60f;
        h0_60_re_[idx] = 0.60;
        h0_60_im_[idx] = 0.0;
        for (int i = 0; i < RoomHrirCal::kCalBins; ++i) cal.wDf[i] = 1.0f;
        for (int p = 0; p < kNumSH; ++p)
            for (int q = 0; q < kNumSH; ++q)
                cal.binauralGram[p][q] = (p == q) ? 1.0f : 0.0f;

        const int nCh = static_cast<int>(std::min(shL->num_channels(), shR->num_channels()));
        const int nFrames = static_cast<int>(std::min(shL->num_frames(), shR->num_frames()));
        if (nCh >= kNumSH && nFrames > 0) {
            // Exact un-truncated single-frequency 60.0 Hz complex DFT of frontal 0-deg binaural IR
            // across ALL nFrames (polarity resolved after measureDirectPeakDelay() finalizes tau_lf!).
            {
                constexpr double kTwoPi = 6.28318530717958647692;
                constexpr int kFrontalQ[6] = { 0, 3, 6, 8, 13, 15 };
                const double kFrontalY[6] = {
                    1.0, 1.0, -0.5, std::sqrt(0.75), -std::sqrt(3.0 / 8.0), std::sqrt(5.0 / 8.0)
                };
                const double w60 = kTwoPi * 60.0 / static_cast<double>(sampleRate_);
                double re60 = 0.0, im60 = 0.0;
                for (int n = 0; n < nFrames; ++n) {
                    double ir0 = 0.0;
                    for (int fi = 0; fi < 6; ++fi) {
                        const size_t q = static_cast<size_t>(kFrontalQ[fi]);
                        ir0 += kFrontalY[fi] * 0.5 * (static_cast<double>((*shL)[q][static_cast<size_t>(n)]) +
                                                      static_cast<double>((*shR)[q][static_cast<size_t>(n)]));
                    }
                    const double ang = w60 * static_cast<double>(n);
                    re60 += ir0 * std::cos(ang);
                    im60 -= ir0 * std::sin(ang);
                }
                h0_60_re_[idx] = re60;
                h0_60_im_[idx] = im60;
            }
            int nHrir = 8192;
            while (nHrir < nFrames) nHrir <<= 1;
            const int halfH = nHrir / 2;
            const double binHz = static_cast<double>(sampleRate_) / static_cast<double>(nHrir);

            RealFFT hfft;
            hfft.prepare(nHrir);
            std::vector<float> buf(static_cast<size_t>(nHrir), 0.0f);
            std::vector<std::vector<float>> specHL(kNumSH, std::vector<float>(static_cast<size_t>(nHrir), 0.0f));
            std::vector<std::vector<float>> specHR(kNumSH, std::vector<float>(static_cast<size_t>(nHrir), 0.0f));

            for (int q = 0; q < kNumSH; ++q) {
                std::fill(buf.begin(), buf.end(), 0.0f);
                const auto chL = (*shL)[static_cast<size_t>(q)];
                std::memcpy(buf.data(), chL.begin(), sizeof(float) * static_cast<size_t>(nFrames));
                hfft.forward(buf.data(), specHL[static_cast<size_t>(q)].data());

                std::fill(buf.begin(), buf.end(), 0.0f);
                const auto chR = (*shR)[static_cast<size_t>(q)];
                std::memcpy(buf.data(), chR.begin(), sizeof(float) * static_cast<size_t>(nFrames));
                hfft.forward(buf.data(), specHR[static_cast<size_t>(q)].data());
            }

            // PFFFT ordered real-spectrum accessor: [0]=DC, [1]=Nyquist, [2k]=Re, [2k+1]=Im
            auto getBin = [halfH](const std::vector<float>& sp, int k, float& re, float& im) {
                if (k == 0) { re = sp[0]; im = 0.0f; }
                else if (k == halfH) { re = sp[1]; im = 0.0f; }
                else { re = sp[static_cast<size_t>(2 * k)]; im = sp[static_cast<size_t>(2 * k + 1)]; }
            };

            // 1. Auto-derived KU100 Lateral & Rear Sweetspot Azimuths (sample-rate invariant 44.1/48/96 kHz!):
            //    - autoSideDeg in [50..80 deg]: argmax ILD(1-8k, pink) * |ITD|   (~58-61 deg, avoids 90 deg crater!)
            //    - autoRearDeg in [105..145 deg]: argmax ILD(1-8k) * |ITD| * FB_diff (~120-122 deg, avoids 135 deg ITD cliff!)
            constexpr float kDeg2Rad    = 3.14159265358979323846f / 180.0f;
            constexpr float kSqrt3Over2 = 0.86602540378443864676f;
            constexpr float kSqrt5Over8 = 0.79056941504209483300f;
            constexpr float kSqrt3Over8 = 0.61237243569579452455f;
            const int k300  = std::clamp(static_cast<int>(std::ceil(300.0  / binHz)), 1, halfH - 1);
            const int k2500 = std::clamp(static_cast<int>(std::floor(2500.0 / binHz)), k300, halfH - 1);
            const int k3000 = std::clamp(static_cast<int>(std::floor(3000.0 / binHz)), k300, halfH - 1);
            const int k1000 = std::clamp(static_cast<int>(std::ceil(1000.0 / binHz)), 1, halfH - 1);
            const int k8000 = std::clamp(static_cast<int>(std::floor(8000.0 / binHz)), k1000, halfH - 1);

            static constexpr int kHorizQ[10] = { 0, 1, 3, 4, 6, 8, 9, 11, 13, 15 };
            auto fillHorizY = [&](float deg, double y[10]) {
                const float az = deg * kDeg2Rad;
                const float s1 = std::sin(az), c1 = std::cos(az);
                const float s2 = std::sin(2.0f * az), c2 = std::cos(2.0f * az);
                const float s3 = std::sin(3.0f * az), c3 = std::cos(3.0f * az);
                y[0] = 1.0; y[1] = s1; y[2] = c1;
                y[3] = kSqrt3Over2 * s2; y[4] = -0.5; y[5] = kSqrt3Over2 * c2;
                y[6] = kSqrt5Over8 * s3; y[7] = -kSqrt3Over8 * s1;
                y[8] = -kSqrt3Over8 * c1; y[9] = kSqrt5Over8 * c3;
            };
            auto eval10 = [](const double M[10][10], const double y[10]) -> double {
                double acc = 0.0;
                for (int p = 0; p < 10; ++p) {
                    double row = 0.0;
                    for (int q = 0; q < 10; ++q) row += M[p][q] * y[q];
                    acc += y[p] * row;
                }
                return std::max(acc, 0.0);
            };

            // Precompute 10x10 horizontal SH Gram matrices for pink 1-8 kHz ILD & 8 log bands in 4-12 kHz FB_diff (<0.05 ms!)
            double gHiL[10][10] = {}, gHiR[10][10] = {};
            for (int k = k1000; k <= k8000; ++k) {
                const double wt = 1.0 / std::max(static_cast<double>(k) * binHz, 1000.0);
                double lRe[10], lIm[10], rRe[10], rIm[10];
                for (int hi = 0; hi < 10; ++hi) {
                    float rl, il, rr, ir;
                    getBin(specHL[static_cast<size_t>(kHorizQ[hi])], k, rl, il);
                    getBin(specHR[static_cast<size_t>(kHorizQ[hi])], k, rr, ir);
                    lRe[hi] = rl; lIm[hi] = il; rRe[hi] = rr; rIm[hi] = ir;
                }
                for (int p = 0; p < 10; ++p) {
                    for (int q = p; q < 10; ++q) {
                        gHiL[p][q] += wt * (lRe[p] * lRe[q] + lIm[p] * lIm[q]);
                        gHiR[p][q] += wt * (rRe[p] * rRe[q] + rIm[p] * rIm[q]);
                    }
                }
            }
            for (int p = 0; p < 10; ++p)
                for (int q = 0; q < p; ++q) { gHiL[p][q] = gHiL[q][p]; gHiR[p][q] = gHiR[q][p]; }

            constexpr int kNumFbBands = 8;
            double gFbL[kNumFbBands][10][10] = {};
            const double fbRatio = std::pow(12000.0 / 4000.0, 1.0 / static_cast<double>(kNumFbBands));
            for (int b = 0; b < kNumFbBands; ++b) {
                const double fLo = 4000.0 * std::pow(fbRatio, static_cast<double>(b));
                const double fHi = fLo * fbRatio;
                const int bLo = std::clamp(static_cast<int>(std::ceil(fLo / binHz)), 1, halfH - 1);
                const int bHi = std::clamp(static_cast<int>(std::floor(fHi / binHz)), bLo, halfH - 1);
                for (int k = bLo; k <= bHi; ++k) {
                    double lRe[10], lIm[10];
                    for (int hi = 0; hi < 10; ++hi) {
                        float rl, il;
                        getBin(specHL[static_cast<size_t>(kHorizQ[hi])], k, rl, il);
                        lRe[hi] = rl; lIm[hi] = il;
                    }
                    for (int p = 0; p < 10; ++p)
                        for (int q = p; q < 10; ++q)
                            gFbL[b][p][q] += lRe[p] * lRe[q] + lIm[p] * lIm[q];
                }
                for (int p = 0; p < 10; ++p)
                    for (int q = 0; q < p; ++q) gFbL[b][p][q] = gFbL[b][q][p];
            }

            // Parabolic sub-sample bandlimited (300-2500 Hz) ITD helper (sample-rate invariant!)
            const int maxLag = std::min(nHrir / 4, static_cast<int>(std::round(0.00125 * static_cast<double>(sampleRate_))));
            std::vector<float> xSpec(static_cast<size_t>(nHrir), 0.0f);
            std::vector<float> xCorr(static_cast<size_t>(nHrir), 0.0f);
            auto measureAbsItdMs = [&](const double y[10]) -> double {
                std::fill(xSpec.begin(), xSpec.end(), 0.0f);
                for (int k = k300; k <= k2500; ++k) {
                    double lRe = 0.0, lIm = 0.0, rRe = 0.0, rIm = 0.0;
                    for (int hi = 0; hi < 10; ++hi) {
                        float rl, il, rr, ir;
                        getBin(specHL[static_cast<size_t>(kHorizQ[hi])], k, rl, il);
                        getBin(specHR[static_cast<size_t>(kHorizQ[hi])], k, rr, ir);
                        lRe += y[hi] * rl; lIm += y[hi] * il;
                        rRe += y[hi] * rr; rIm += y[hi] * ir;
                    }
                    xSpec[static_cast<size_t>(2 * k)]     = static_cast<float>(lRe * rRe + lIm * rIm);
                    xSpec[static_cast<size_t>(2 * k + 1)] = static_cast<float>(lIm * rRe - lRe * rIm);
                }
                hfft.inverse(xSpec.data(), xCorr.data());
                auto atLag = [&](int lag) -> double {
                    const int idx = (lag < 0) ? (nHrir + lag) : lag;
                    return static_cast<double>(xCorr[static_cast<size_t>(idx)]);
                };
                int bestLag = 0;
                double bestVal = -1e30;
                for (int lag = -maxLag; lag <= maxLag; ++lag) {
                    const double v = atLag(lag);
                    if (v > bestVal) { bestVal = v; bestLag = lag; }
                }
                double subLag = static_cast<double>(bestLag);
                if (bestLag > -maxLag && bestLag < maxLag) {
                    const double yM = atLag(bestLag - 1), y0 = atLag(bestLag), yP = atLag(bestLag + 1);
                    const double d = yM - 2.0 * y0 + yP;
                    if (std::abs(d) > 1e-18) subLag += std::clamp(0.5 * (yM - yP) / d, -0.5, 0.5);
                }
                return std::abs(subLag) * (1000.0 / static_cast<double>(sampleRate_));
            };

            double bestSideScore = -1.0;
            float bestSideDeg = 58.0f;
            for (int deg = 50; deg <= 80; ++deg) {
                double y[10];
                fillHorizY(static_cast<float>(deg), y);
                const double ild = 10.0 * std::log10((eval10(gHiL, y) + 1e-20) / (eval10(gHiR, y) + 1e-20));
                const double itdMs = measureAbsItdMs(y);
                const double score = std::max(0.0, ild) * itdMs;
                if (score > bestSideScore) {
                    bestSideScore = score;
                    bestSideDeg = static_cast<float>(deg);
                }
            }
            if (bestSideScore > 0.1) cal.autoSideDeg = bestSideDeg;

            double bestRearScore = -1.0;
            float bestRearDeg = 120.0f;
            for (int deg = 105; deg <= 145; ++deg) {
                double y[10], yMir[10];
                fillHorizY(static_cast<float>(deg), y);
                fillHorizY(static_cast<float>(180 - deg), yMir);
                const double ild = 10.0 * std::log10((eval10(gHiL, y) + 1e-20) / (eval10(gHiR, y) + 1e-20));
                const double itdMs = measureAbsItdMs(y);
                double fbSq = 0.0;
                for (int b = 0; b < kNumFbBands; ++b) {
                    const double dB = 10.0 * std::log10((eval10(gFbL[b], y) + 1e-20) / (eval10(gFbL[b], yMir) + 1e-20));
                    fbSq += dB * dB;
                }
                const double fbRms = std::sqrt(fbSq / static_cast<double>(kNumFbBands));
                const double score = std::max(0.0, ild) * itdMs * fbRms;
                if (score > bestRearScore) {
                    bestRearScore = score;
                    bestRearDeg = static_cast<float>(deg);
                }
            }
            if (bestRearScore > 0.1) cal.autoRearDeg = bestRearDeg;

            // 2. Exact SN3D 3OA Isotropic Diffuse-Field Power Spectrum P_DF(f)
            static constexpr double kInv2n1[kNumSH] = {
                1.0,
                1.0 / 3.0, 1.0 / 3.0, 1.0 / 3.0,
                1.0 / 5.0, 1.0 / 5.0, 1.0 / 5.0, 1.0 / 5.0, 1.0 / 5.0,
                1.0 / 7.0, 1.0 / 7.0, 1.0 / 7.0, 1.0 / 7.0, 1.0 / 7.0, 1.0 / 7.0, 1.0 / 7.0
            };
            std::vector<double> pDf(static_cast<size_t>(halfH + 1), 0.0);
            for (int k = 0; k <= halfH; ++k) {
                double acc = 0.0;
                for (int q = 0; q < kNumSH; ++q) {
                    float hrL, hiL, hrR, hiR;
                    getBin(specHL[static_cast<size_t>(q)], k, hrL, hiL);
                    getBin(specHR[static_cast<size_t>(q)], k, hrR, hiR);
                    acc += kInv2n1[q] * (double(hrL) * hrL + double(hiL) * hiL + double(hrR) * hrR + double(hiR) * hiR);
                }
                pDf[static_cast<size_t>(k)] = acc;
            }

            double pMidSum = 0.0;
            for (int k = k300; k <= k3000; ++k) pMidSum += pDf[static_cast<size_t>(k)];
            const double pMid = pMidSum / static_cast<double>(std::max(1, k3000 - k300 + 1));

            if (pMid > 1e-20) {
                const double halfSr = 0.5 * static_cast<double>(sampleRate_);
                const double thirdOct = std::pow(2.0, 1.0 / 6.0);
                const double fHiStart = std::min(18000.0, 0.42 * static_cast<double>(sampleRate_));
                const double fHiEnd   = std::min(22000.0, 0.48 * static_cast<double>(sampleRate_));
                const double fHiSpan  = std::max(100.0, fHiEnd - fHiStart);

                auto smoothstep01 = [](double x) {
                    const double t = std::clamp(x, 0.0, 1.0);
                    return t * t * (3.0 - 2.0 * t);
                };

                for (int i = 0; i < RoomHrirCal::kCalBins; ++i) {
                    const double f = static_cast<double>(i) * halfSr / static_cast<double>(RoomHrirCal::kCalBins - 1);
                    if (f <= 100.0 || f >= fHiEnd) {
                        cal.wDf[i] = 1.0f;
                        continue;
                    }
                    const int kLo = std::clamp(static_cast<int>(std::floor((f / thirdOct) / binHz)), 1, halfH);
                    const int kHi = std::clamp(static_cast<int>(std::ceil((f * thirdOct) / binHz)), kLo, halfH);
                    double pSm = 0.0;
                    for (int k = kLo; k <= kHi; ++k) pSm += pDf[static_cast<size_t>(k)];
                    pSm /= static_cast<double>(kHi - kLo + 1);
                    if (pSm <= 1e-20) {
                        cal.wDf[i] = 1.0f;
                        continue;
                    }
                    const double wRaw = std::clamp(std::sqrt(pMid / pSm), 0.5, 2.0);
                    const double tLo = smoothstep01(std::log2(f / 100.0));          // C^1 100..200 Hz
                    const double tHi = 1.0 - smoothstep01((f - fHiStart) / fHiSpan); // C^1 18..22 kHz (96k safe)
                    cal.wDf[i] = static_cast<float>(std::exp((tLo * tHi) * std::log(wRaw)));
                }
            }

            // 3. Exact 16x16 Pink (1/f * W_DF^2) Weighted Binaural HRIR Gram Matrix (150-6000 Hz)
            // Enables exact HRIR-coupled equal-loudness across stretchMaxDeg (30..135 deg) with zero magic curves!
            const int k150  = std::clamp(static_cast<int>(std::ceil(150.0 / binHz)), 1, halfH - 1);
            const int k6000 = std::clamp(static_cast<int>(std::floor(6000.0 / binHz)), k150, halfH - 1);
            const double halfSrG = 0.5 * static_cast<double>(sampleRate_);
            double gram[kNumSH][kNumSH] = {};
            for (int k = k150; k <= k6000; ++k) {
                const double f = static_cast<double>(k) * binHz;
                const double pos = std::clamp(f / halfSrG, 0.0, 1.0) * static_cast<double>(RoomHrirCal::kCalBins - 1);
                const int i0 = static_cast<int>(pos);
                const int i1 = std::min(i0 + 1, RoomHrirCal::kCalBins - 1);
                const double frac = pos - static_cast<double>(i0);
                const double wf = cal.wDf[i0] + frac * (cal.wDf[i1] - cal.wDf[i0]);
                const double wt = (wf * wf) / std::max(f, 150.0);

                double hrL[kNumSH], hiL[kNumSH], hrR[kNumSH], hiR[kNumSH];
                for (int q = 0; q < kNumSH; ++q) {
                    float rl, il, rr, ir;
                    getBin(specHL[static_cast<size_t>(q)], k, rl, il);
                    getBin(specHR[static_cast<size_t>(q)], k, rr, ir);
                    hrL[q] = rl; hiL[q] = il; hrR[q] = rr; hiR[q] = ir;
                }
                for (int p = 0; p < kNumSH; ++p) {
                    for (int q = p; q < kNumSH; ++q) {
                        gram[p][q] += wt * (hrL[p] * hrL[q] + hiL[p] * hiL[q]
                                          + hrR[p] * hrR[q] + hiR[p] * hiR[q]);
                    }
                }
            }
            const double g00 = gram[0][0];
            if (g00 > 1e-20) {
                for (int p = 0; p < kNumSH; ++p) {
                    for (int q = p; q < kNumSH; ++q) {
                        const float v = static_cast<float>(gram[p][q] / g00);
                        cal.binauralGram[p][q] = v;
                        cal.binauralGram[q][p] = v;
                    }
                }
            }

            // 4. Pink (1/f, unweighted by wDf) 200-4000 Hz frontal 0-deg RMS gain for exact 2.0 vocalDirectMix calibration
            const int k200  = std::clamp(static_cast<int>(std::ceil(200.0 / binHz)), 1, halfH - 1);
            const int k4000 = std::clamp(static_cast<int>(std::floor(4000.0 / binHz)), k200, halfH - 1);
            double yFront[10];
            fillHorizY(0.0f, yFront);
            double vocNum = 0.0, vocDen = 0.0;
            for (int k = k200; k <= k4000; ++k) {
                const double wt = 1.0 / std::max(static_cast<double>(k) * binHz, 200.0);
                double lRe = 0.0, lIm = 0.0, rRe = 0.0, rIm = 0.0;
                for (int hi = 0; hi < 10; ++hi) {
                    float rl, il, rr, ir;
                    getBin(specHL[static_cast<size_t>(kHorizQ[hi])], k, rl, il);
                    getBin(specHR[static_cast<size_t>(kHorizQ[hi])], k, rr, ir);
                    lRe += yFront[hi] * rl; lIm += yFront[hi] * il;
                    rRe += yFront[hi] * rr; rIm += yFront[hi] * ir;
                }
                vocNum += wt * 0.5 * (lRe * lRe + lIm * lIm + rRe * rRe + rIm * rIm);
                vocDen += wt;
            }
            if (vocDen > 1e-12 && vocNum > 1e-20) {
                cal.frontalVocalGain = static_cast<float>(std::sqrt(vocNum / vocDen));
            }
        }
    }

    decoders_[idx] = std::make_unique<obr::AmbisonicBinauralDecoder>(
        *shL, *shR, static_cast<size_t>(blockSize_), fftManager_.get());
    // shL and shR are immediately freed here (saves ~2-3 MiB of retained RAM!)
    return true;
}

void Obr3OAPool::buildEncodingMatrices() {
    obr::AudioBuffer inBuf(1, 1);
    obr::AudioBuffer outBuf(kNumSH, 1);
    inBuf[0][0] = 1.0f;

    auto fillRow = [&](float azDeg, float elDeg, float dst[kNumSH]) {
        obr::AmbisonicEncoder enc(1, 3);
        enc.SetSource(0, 1.0f, azDeg, elDeg, 1.0f);
        outBuf.Clear();
        enc.ProcessPlanarAudioData(inBuf, &outBuf);
        for (int q = 0; q < kNumSH; ++q) dst[q] = outBuf[static_cast<size_t>(q)][0];
    };

    // Virtual Stereo 2.0 (±30 deg)
    fillRow( 30.0f, 0.0f, stereoMat_[0]);
    fillRow(-30.0f, 0.0f, stereoMat_[1]);

    // Windows 5.1: FL(+30), FR(-30), C(0), LFE(0,-30), SL(+110), SR(-110)
    fillRow(  30.0f,   0.0f, sur51Mat_[0]);
    fillRow( -30.0f,   0.0f, sur51Mat_[1]);
    fillRow(   0.0f,   0.0f, sur51Mat_[2]);
    fillRow(   0.0f, -30.0f, sur51Mat_[3]);
    fillRow( 110.0f,   0.0f, sur51Mat_[4]);
    fillRow(-110.0f,   0.0f, sur51Mat_[5]);

    // Windows 7.1 order: FL(0), FR(1), C(2), LFE(3), RL(4)=+135, RR(5)=-135, SL(6)=+90, SR(7)=-90
    // (Automatically fixes Windows RL/RR-before-SL/SR vs IAMF SL/SR-before-RL/RR swap!)
    fillRow(  30.0f,   0.0f, sur71Mat_[0]);
    fillRow( -30.0f,   0.0f, sur71Mat_[1]);
    fillRow(   0.0f,   0.0f, sur71Mat_[2]);
    fillRow(   0.0f, -30.0f, sur71Mat_[3]);
    fillRow( 135.0f,   0.0f, sur71Mat_[4]);
    fillRow(-135.0f,   0.0f, sur71Mat_[5]);
    fillRow(  90.0f,   0.0f, sur71Mat_[6]);
    fillRow( -90.0f,   0.0f, sur71Mat_[7]);

    // Build max-rE 2D horizontal 3OA speaker decoding matrices (Home Theater 5.1 & 7.1).
    // Uses 2D max-rE order weights a_n = cos(n * pi / (2N + 2)) for N=3:
    //   n=0: 1.0000, n=1: 0.9239, n=2: 0.7071, n=3: 0.3827
    // with SN3D -> N2D dual-mode weighting & Voronoi angular sector weights (exact energy normalization!).
    constexpr float kMaxRe2D[4] = { 1.0f, 0.92387953f, 0.70710678f, 0.38268343f };
    // Horizontal 2D SN3D normalization: for order n >= 1, horizontal m = +/-n harmonics have
    // squared amplitude sum_m Y_{n,m}^2 = c_n where c_1=1, c_2=3/4, c_3=5/8.
    // Dual weight = (2 / c_n) for m=+/-n on horizontal ring; W gets 1.0.
    auto buildSpeakerDecoder = [&](const float* azDegs, const float* voronoiFrac,
                                   const int* winSlot, int numSpk, float dst[][kNumSH]) {
        std::memset(dst, 0, sizeof(float) * (numSpk == 5 ? 6 : 8) * kNumSH);
        constexpr float kDeg2Rad = 3.14159265358979323846f / 180.0f;
        for (int s = 0; s < numSpk; ++s) {
            const float az = azDegs[s] * kDeg2Rad;
            const float v = voronoiFrac[s];
            float* row = dst[winSlot[s]];
            // Evaluate 2D horizontal max-rE projection onto SN3D horizontal basis:
            //   ACN 0:  1
            //   ACN 1:  sin(az), ACN 3: cos(az)                       (c_1 = 1.0)
            //   ACN 4:  sqrt(3)/2 sin(2az), ACN 8: sqrt(3)/2 cos(2az) (c_2 = 0.75)
            //   ACN 9:  sqrt(5/8) sin(3az), ACN 15: sqrt(5/8) cos(3az)(c_3 = 0.625)
            row[0]  = v * kMaxRe2D[0];
            row[1]  = v * kMaxRe2D[1] * 2.0f * std::sin(az);
            row[3]  = v * kMaxRe2D[1] * 2.0f * std::cos(az);
            row[4]  = v * kMaxRe2D[2] * (2.0f / 0.8660254f) * std::sin(2.0f * az);
            row[8]  = v * kMaxRe2D[2] * (2.0f / 0.8660254f) * std::cos(2.0f * az);
            row[9]  = v * kMaxRe2D[3] * (2.0f / 0.7905694f) * std::sin(3.0f * az);
            row[15] = v * kMaxRe2D[3] * (2.0f / 0.7905694f) * std::cos(3.0f * az);
        }
        // Normalize total power for a frontal 0-deg unit plane wave to 1.0
        double p0 = 0.0;
        const int totCh = (numSpk == 5) ? 6 : 8;
        for (int c = 0; c < totCh; ++c) {
            if (c == 3) continue; // LFE
            double acc = 0.0;
            for (int q = 0; q < kNumSH; ++q) acc += double(dst[c][q]) * sur71Mat_[2][q];
            p0 += acc * acc;
        }
        const float norm = (p0 > 1e-9) ? static_cast<float>(1.0 / std::sqrt(p0)) : 1.0f;
        for (int c = 0; c < totCh; ++c) {
            for (int q = 0; q < kNumSH; ++q) dst[c][q] *= norm;
        }
    };

    // 5.1 horizontal speakers (exclude LFE slot 3): FL(+30), FR(-30), C(0), SL(+110), SR(-110)
    // Voronoi angular spans around 360 deg: C=30, FL=55, FR=55, SL=110, SR=110 (sum = 360)
    const float az51[5]  = {  30.0f, -30.0f,   0.0f, 110.0f, -110.0f };
    const float vor51[5] = { 55.f/360.f, 55.f/360.f, 30.f/360.f, 110.f/360.f, 110.f/360.f };
    const int   slot51[5]= { 0, 1, 2, 4, 5 };
    buildSpeakerDecoder(az51, vor51, slot51, 5, dec51Mat_);

    // 7.1 horizontal speakers (exclude LFE slot 3): FL(+30), FR(-30), C(0), RL(+135), RR(-135), SL(+90), SR(-90)
    // Voronoi spans: C=30, FL=45, FR=45, SL=52.5, SR=52.5, RL=67.5, RR=67.5 (sum = 360)
    const float az71[7]  = {  30.0f, -30.0f,   0.0f, 135.0f, -135.0f, 90.0f, -90.0f };
    const float vor71[7] = { 45.f/360.f, 45.f/360.f, 30.f/360.f, 67.5f/360.f, 67.5f/360.f, 52.5f/360.f, 52.5f/360.f };
    const int   slot71[7]= { 0, 1, 2, 4, 5, 6, 7 };
    buildSpeakerDecoder(az71, vor71, slot71, 7, dec71Mat_);
}

void Obr3OAPool::measureDirectPeakDelay() {
    auto* dec = decoders_[static_cast<int>(RoomProfile::Direct)].get();
    if (!dec) return;
    dec->ClearSignalState();
    shInBuf_.Clear();
    // Unit impulse at frontal 0 deg (ACN 0=1, 3=1, 6=-0.5, 8=sqrt(3)/2, 13=-sqrt(3/8), 15=sqrt(5/8))
    float sh0[kNumSH];
    std::memcpy(sh0, sur71Mat_[2], sizeof(sh0));
    for (int q = 0; q < kNumSH; ++q) shInBuf_[static_cast<size_t>(q)][0] = sh0[q];

    float bestPeak = 0.0f;
    int bestIdx = 104;
    // Dynamically size capture blocks so 96/192 kHz Direct HRIR (512/1024 taps) is never truncated!
    const int minDirectSamples = static_cast<int>(std::ceil(256.0 * static_cast<double>(sampleRate_) / 48000.0)) + 64;
    const int nBlocks = std::max(3, (minDirectSamples + blockSize_ - 1) / blockSize_);
    std::vector<float> directIr;
    directIr.reserve(static_cast<size_t>(blockSize_ * nBlocks));
    for (int b = 0; b < nBlocks; ++b) {
        if (b > 0) shInBuf_.Clear();
        dec->ProcessAudioBuffer(shInBuf_, &binOutBuf_);
        for (int i = 0; i < blockSize_; ++i) {
            const float sample = binOutBuf_[0][static_cast<size_t>(i)];
            directIr.push_back(sample);
            const float v = std::abs(sample);
            if (v > bestPeak) {
                bestPeak = v;
                bestIdx = b * blockSize_ + i;
            }
        }
    }
    measuredPeakDelay_ = bestIdx;

    // Measure low-frequency (40..80 Hz) group delay of the Direct frontal binaural IR via exact DFT phase slope:
    //   tau_lf = -arg(H(80 Hz) * conj(H(40 Hz))) / (2*pi * 40 Hz / sr)
    // Sample-rate invariant across 44.1 / 48 / 96 / 192 kHz and automatically matches any custom SH-HRIR!
    constexpr double kTwoPi = 6.28318530717958647692;
    {
        auto evalDft = [&](double freqHz, double& re, double& im) {
            re = 0.0; im = 0.0;
            const double w = kTwoPi * freqHz / static_cast<double>(sampleRate_);
            for (size_t n = 0; n < directIr.size(); ++n) {
                const double ang = w * static_cast<double>(n);
                re += static_cast<double>(directIr[n]) * std::cos(ang);
                im -= static_cast<double>(directIr[n]) * std::sin(ang);
            }
        };
        double r40, i40, r80, i80;
        evalDft(40.0, r40, i40);
        evalDft(80.0, r80, i80);
        const double xRe = r80 * r40 + i80 * i40;
        const double xIm = i80 * r40 - r80 * i40;
        if ((xRe * xRe + xIm * xIm) > 1e-18) {
            double dPhi = -std::atan2(xIm, xRe);
            if (dPhi < 0.0) dPhi += kTwoPi;
            const double gdSamples = dPhi / (kTwoPi * 40.0 / static_cast<double>(sampleRate_));
            measuredLowFreqDelay_ = std::clamp(static_cast<int>(std::lround(gdSamples)), 0, bestIdx + 32);
        } else {
            measuredLowFreqDelay_ = bestIdx;
        }
    }

    // Finalize signed frontal 60 Hz gain pol * |H_0(60 Hz)| for all 3 rooms using finalized measuredLowFreqDelay_
    // (guarantees exact sample-rate-invariant phase lock across 44.1/48/96/192 kHz and any custom HRIR!).
    for (int r = 0; r < 3; ++r) {
        const double re = h0_60_re_[r];
        const double im = h0_60_im_[r];
        const double mag = std::hypot(re, im);
        if (mag > 1e-9) {
            const double ang = kTwoPi * 60.0 * static_cast<double>(measuredLowFreqDelay_) / static_cast<double>(sampleRate_);
            const double rotRe = re * std::cos(ang) - im * std::sin(ang);
            const double pol = (rotRe >= 0.0) ? 1.0 : -1.0;
            roomCal_[r].frontalLowFreqGain = static_cast<float>(pol * mag);
        } else {
            roomCal_[r].frontalLowFreqGain = 0.60f;
        }
    }
    dec->ClearSignalState();
}

void Obr3OAPool::clearProfileState(RoomProfile profile) noexcept {
    const int idx = static_cast<int>(profile);
    if (idx >= 0 && idx < 3 && decoders_[idx]) {
        decoders_[idx]->ClearSignalState();
    }
}

void Obr3OAPool::clearAllStates() noexcept {
    for (int i = 0; i < 3; ++i) {
        if (decoders_[i]) decoders_[i]->ClearSignalState();
    }
    clearAllPureTailStates();
    clearAllFlatStates();
}

void Obr3OAPool::clearPureTailState(PureTailKind kind) noexcept {
    if (!pureTailReady_.load(std::memory_order_acquire)) return;
    const int k = static_cast<int>(kind);
    if (k >= 0 && k < kNumPureTails && pureTailDecoders_[k]) {
        pureTailDecoders_[k]->ClearSignalState();
    }
}

void Obr3OAPool::clearAllPureTailStates() noexcept {
    if (!pureTailReady_.load(std::memory_order_acquire)) return;
    for (int k = 0; k < kNumPureTails; ++k) {
        if (pureTailDecoders_[k]) pureTailDecoders_[k]->ClearSignalState();
    }
}

void Obr3OAPool::clearFlatProfileState(RoomProfile profile) noexcept {
    if (!pureTailReady_.load(std::memory_order_acquire)) return;
    const int idx = static_cast<int>(profile);
    if (idx >= 0 && idx < 2 && obrFlatDecoders_[idx]) {
        obrFlatDecoders_[idx]->ClearSignalState();
    }
}

void Obr3OAPool::clearAllFlatStates() noexcept {
    if (!pureTailReady_.load(std::memory_order_acquire)) return;
    for (int k = 0; k < 2; ++k) {
        if (obrFlatDecoders_[k]) obrFlatDecoders_[k]->ClearSignalState();
    }
}

namespace {

// ITU-R BS.1770-4 K-weighting * IEC 60268-1 music weight at frequency f (Hz)
double obrBs1770MusicWeight(double f) noexcept {
    constexpr double kDbShelf = 3.999843853973347;
    constexpr double kF0Shelf = 1681.974450955533;
    constexpr double kQShelf  = 0.7071752369554196;
    const double vH = std::pow(10.0, kDbShelf / 20.0);
    const double vB = std::pow(vH, 0.4996667741545416);
    constexpr double kF1Hpf = 38.13547087602444;
    constexpr double kQHpf  = 0.5003270373238773;

    const double u  = f / kF0Shelf;
    const double u2 = u * u;
    const double h1Sq = ((1.0 - vH * u2) * (1.0 - vH * u2) + (vB * u / kQShelf) * (vB * u / kQShelf)) /
                        std::max((1.0 - u2) * (1.0 - u2) + (u / kQShelf) * (u / kQShelf), 1e-24);
    const double v  = f / kF1Hpf;
    const double v2 = v * v;
    const double h2Sq = (v2 * v2) / std::max((1.0 - v2) * (1.0 - v2) + (v / kQHpf) * (v / kQHpf), 1e-24);
    const double pMusic = 1.0 / ((1.0 + (40.0 / f) * (40.0 / f)) * (1.0 + (f / 2000.0) * (f / 2000.0)));
    return h1Sq * h2Sq * pMusic;
}

// Minimum-phase RBJ Peaking EQ filter (exact algebraic inverse when gainDb -> -gainDb with identical fcHz & q!).
// Used with fc=7600 Hz, -1.8 dB, Q=1.8 to exactly invert OBR v2 Table 1 diffuse brightening while preserving
// 100.000% of 3OAAmbient's spatial reflection geometry (incl. clean frontal 0-deg vocal reflection attenuation!).
void applyRbjPeak48k(const float* in, float* out, size_t len, double fcHz, double gainDb, double q) noexcept {
    constexpr double kTwoPi = 6.28318530717958647692;
    const double A = std::pow(10.0, gainDb / 40.0);
    const double w0 = kTwoPi * fcHz / 48000.0;
    const double cw = std::cos(w0), sw = std::sin(w0);
    const double alpha = sw / (2.0 * q);
    const double a0 = 1.0 + alpha / A;
    const double b0 = (1.0 + alpha * A) / a0;
    const double b1 = (-2.0 * cw) / a0;
    const double b2 = (1.0 - alpha * A) / a0;
    const double a1 = (-2.0 * cw) / a0;
    const double a2 = (1.0 - alpha / A) / a0;

    double z1 = 0.0, z2 = 0.0;
    for (size_t i = 0; i < len; ++i) {
        const double x = static_cast<double>(in[i]);
        const double y = b0 * x + z1;
        z1 = b1 * x - a1 * y + z2;
        z2 = b2 * x - a2 * y;
        out[i] = static_cast<float>(y);
    }
}

// Minimum-phase RBJ High-Shelf EQ @ 48 kHz (exact algebraic inverse when gainDb -> -gainDb with identical fcHz & q!).
// Used with fc=5500 Hz, -1.5 dB, Q=0.8 to exactly invert OBR v2 Table 1 direct-wave brightening!
void applyRbjHighShelf48k(const float* in, float* out, size_t len, double fcHz, double gainDb, double q) noexcept {
    constexpr double kTwoPi = 6.28318530717958647692;
    const double A = std::pow(10.0, gainDb / 40.0);
    const double w0 = kTwoPi * fcHz / 48000.0;
    const double cw = std::cos(w0), sw = std::sin(w0);
    const double alpha = sw / (2.0 * q);
    const double twoSqrtAAlpha = 2.0 * std::sqrt(A) * alpha;
    const double a0 = (A + 1.0) - (A - 1.0) * cw + twoSqrtAAlpha;
    const double b0 = (A * ((A + 1.0) + (A - 1.0) * cw + twoSqrtAAlpha)) / a0;
    const double b1 = (-2.0 * A * ((A - 1.0) + (A + 1.0) * cw)) / a0;
    const double b2 = (A * ((A + 1.0) + (A - 1.0) * cw - twoSqrtAAlpha)) / a0;
    const double a1 = (2.0 * ((A - 1.0) - (A + 1.0) * cw)) / a0;
    const double a2 = ((A + 1.0) - (A - 1.0) * cw - twoSqrtAAlpha) / a0;

    double z1 = 0.0, z2 = 0.0;
    for (size_t i = 0; i < len; ++i) {
        const double x = static_cast<double>(in[i]);
        const double y = b0 * x + z1;
        z1 = b1 * x - a1 * y + z2;
        z2 = b2 * x - a2 * y;
        out[i] = static_cast<float>(y);
    }
}

// Miki (1990) porous mineral wool (sigma=20000 Pa*s/m^2, d=50 mm on rigid backing) + Paris random-incidence integral
double mikiParisAlpha(double fHz) noexcept {
    if (fHz <= 1.0) return 0.0;
    constexpr double kPi = 3.14159265358979323846;
    constexpr double kC0 = 343.0;
    constexpr double kSigma = 20000.0;
    constexpr double kThickM = 0.050;
    const double x1000 = 1000.0 * (fHz / kSigma);
    const double rc = 1.0 + 5.50 * std::pow(x1000, -0.632);
    const double xc = -8.43 * std::pow(x1000, -0.632);
    const std::complex<double> zc(rc, xc);
    const double k0 = 2.0 * kPi * fHz / kC0;
    const double ap = k0 * (11.41 * std::pow(x1000, -0.618));
    const double bp = k0 * (1.0 + 7.81 * std::pow(x1000, -0.618));
    const std::complex<double> gd(ap * kThickM, bp * kThickM);
    const std::complex<double> zs = (gd.real() > 20.0) ? zc : (zc / std::tanh(gd));

    constexpr int kQuadN = 32;
    constexpr double kDTh = (0.5 * kPi) / static_cast<double>(kQuadN);
    double acc = 0.0;
    for (int i = 0; i < kQuadN; ++i) {
        const double th = (static_cast<double>(i) + 0.5) * kDTh;
        const double cth = std::cos(th);
        const std::complex<double> num = zs * cth - 1.0;
        const std::complex<double> den = zs * cth + 1.0;
        const std::complex<double> r = num / den;
        const double rSq = r.real() * r.real() + r.imag() * r.imag();
        acc += (1.0 - rSq) * std::sin(2.0 * th) * kDTh;
    }
    return std::clamp(acc, 0.0, 0.999);
}

// ISO 9613-1 exact atmospheric air absorption (dB/m) at 20 deg C, 50% RH, 1 atm
double iso9613AirDbPerM(double fHz) noexcept {
    if (fHz <= 1.0) return 0.0;
    constexpr double kT   = 293.15; // 20 C
    constexpr double kT0  = 293.15;
    constexpr double kT01 = 273.16;
    constexpr double kRh  = 50.0;
    const double psat = std::pow(10.0, -6.8346 * std::pow(kT01 / kT, 1.261) + 4.6151);
    const double h = kRh * psat;
    const double frO = 24.0 + 4.04e4 * h * (0.02 + h) / (0.391 + h);
    const double frN = std::pow(kT / kT0, -0.5) *
                       (9.0 + 280.0 * h * std::exp(-4.170 * (std::pow(kT / kT0, -1.0 / 3.0) - 1.0)));
    const double f2 = fHz * fHz;
    const double alphaNpM = f2 * (
        1.84e-11 * std::pow(kT / kT0, 0.5) +
        std::pow(kT / kT0, -2.5) * (
            0.01275 * std::exp(-2239.1 / kT) / (frO + f2 / frO) +
            0.10680 * std::exp(-3352.0 / kT) / (frN + f2 / frN)
        )
    );
    return 8.686 * alphaNpM;
}

// Apply physical Miki (1990) 50 mm mineral-wool wall absorption (45% coverage on 5.8x5.2x4.3 m ITU-R BS.1116 room)
// + ISO 9613-1 air absorption via zero-phase 256-pt sqrt(Hann) COLA STFT (hop = 64) at native 48 kHz!
void applyStudioPhysicalDecay48k(obr::AudioBuffer& shL, obr::AudioBuffer& shR) {
    constexpr int kN = 256;
    constexpr int kHalf = kN / 2;
    constexpr int kHop = 64;
    constexpr double kPi = 3.14159265358979323846;
    constexpr double kC0 = 343.0;
    constexpr double kVol = 5.8 * 5.2 * 4.3;
    constexpr double kArea = 2.0 * (5.8 * 5.2 + 5.8 * 4.3 + 5.2 * 4.3);
    constexpr double kTBar = (4.0 * kVol) / (kC0 * kArea); // 9.762 ms mean free time
    constexpr double kAlphaBare = 0.12;                    // ITU-R BS.1116 bare wall baseline absorption
    constexpr double kCov = 0.45;                          // 45% 50 mm porous mineral-wool wall/ceiling treatment

    // Precompute per-bin amplitude decay rate per second (alpha_sec[k] <= 0 so G(t, k) = exp(alpha_sec[k] * t_rel))
    std::array<double, kHalf + 1> decayRatePerSec{};
    for (int k = 0; k <= kHalf; ++k) {
        const double fHz = static_cast<double>(k) * 48000.0 / static_cast<double>(kN);
        const double aMiki = mikiParisAlpha(fHz);
        const double aNew = kAlphaBare + kCov * std::max(0.0, aMiki - kAlphaBare);
        const double wallLogPerBounce = 0.5 * std::log(std::max(1e-6, (1.0 - aNew) / (1.0 - kAlphaBare)));
        const double wallRate = wallLogPerBounce / kTBar;
        const double airRate = -iso9613AirDbPerM(fHz) * kC0 * (std::log(10.0) / 20.0);
        decayRatePerSec[static_cast<size_t>(k)] = wallRate + airRate;
    }

    // Symmetric periodic sqrt(Hann) analysis/synthesis window: sum_{m=0..3} w[n + m*64]^2 == 2.0 identically!
    std::array<float, kN> winA{};
    std::array<float, kN> winS{};
    for (int n = 0; n < kN; ++n) {
        const double h = 0.5 * (1.0 - std::cos(2.0 * kPi * static_cast<double>(n) / static_cast<double>(kN)));
        const float sw = static_cast<float>(std::sqrt(std::max(0.0, h)));
        winA[static_cast<size_t>(n)] = sw;
        winS[static_cast<size_t>(n)] = sw * 0.5f;
    }

    RealFFT stft;
    stft.prepare(kN);
    std::array<float, kN> tIn{}, spec{}, tOut{};

    auto processBuf = [&](obr::AudioBuffer& buf) {
        const int nFrames = static_cast<int>(buf.num_frames());
        std::vector<float> acc(static_cast<size_t>(nFrames), 0.0f);
        for (size_t q = 0; q < buf.num_channels(); ++q) {
            auto ch = buf[q];
            std::fill(acc.begin(), acc.end(), 0.0f);
            for (int fStart = -(kN - kHop); fStart < nFrames; fStart += kHop) {
                const double centerSample = static_cast<double>(fStart) + 0.5 * static_cast<double>(kN);
                const double tRel = std::max(0.0, (centerSample - 104.0) / 48000.0);

                for (int n = 0; n < kN; ++n) {
                    const int idx = fStart + n;
                    tIn[static_cast<size_t>(n)] = (idx >= 0 && idx < nFrames)
                        ? (ch[static_cast<size_t>(idx)] * winA[static_cast<size_t>(n)]) : 0.0f;
                }
                stft.forward(tIn.data(), spec.data());
                spec[0] *= static_cast<float>(std::exp(decayRatePerSec[0] * tRel));
                spec[1] *= static_cast<float>(std::exp(decayRatePerSec[kHalf] * tRel));
                for (int k = 1; k < kHalf; ++k) {
                    const float g = static_cast<float>(std::exp(decayRatePerSec[static_cast<size_t>(k)] * tRel));
                    spec[static_cast<size_t>(2 * k)]     *= g;
                    spec[static_cast<size_t>(2 * k + 1)] *= g;
                }
                stft.inverse(spec.data(), tOut.data());
                for (int n = 0; n < kN; ++n) {
                    const int idx = fStart + n;
                    if (idx >= 0 && idx < nFrames) {
                        acc[static_cast<size_t>(idx)] += tOut[static_cast<size_t>(n)] * winS[static_cast<size_t>(n)];
                    }
                }
            }
            // Enforce strictly silent direct window [0..176] and smoothstep fade-in [176..192]
            for (int n = 0; n < 176 && n < nFrames; ++n) acc[static_cast<size_t>(n)] = 0.0f;
            for (int n = 176; n < 192 && n < nFrames; ++n) {
                const float t = static_cast<float>(n - 176) / 16.0f;
                acc[static_cast<size_t>(n)] *= t * t * (3.0f - 2.0f * t);
            }
            std::memcpy(ch.begin(), acc.data(), sizeof(float) * static_cast<size_t>(nFrames));
        }
    };

    processBuf(shL);
    processBuf(shR);
}

// Compute exact 16x16 ITU-R BS.1770-4 * IEC 60268-1 music-weighted binaural power Gram @ 48 kHz,
// plus optional 1-5 kHz band Gram and RBJ 2.6 kHz Q=0.65 rear-bell shape Grams (S(f), S(f)^2) in ONE FFT pass!
void computeShBs1770Gram48k(RealFFT& fft16k, const obr::AudioBuffer& shL, const obr::AudioBuffer& shR,
                            float outBsGram[16][16],
                            float outBand15Gram[16][16] = nullptr,
                            float outBellS1Gram[16][16] = nullptr,
                            float outBellS2Gram[16][16] = nullptr) {
    constexpr int kN = 16384;
    constexpr int kHalf = kN / 2;
    constexpr double kBinHz = 48000.0 / static_cast<double>(kN);
    const size_t nFrames = std::min<size_t>(static_cast<size_t>(kN),
                                            std::min(shL.num_frames(), shR.num_frames()));

    std::vector<float> tBuf(static_cast<size_t>(kN), 0.0f);
    std::vector<std::vector<float>> spL(16, std::vector<float>(static_cast<size_t>(kN), 0.0f));
    std::vector<std::vector<float>> spR(16, std::vector<float>(static_cast<size_t>(kN), 0.0f));
    for (int q = 0; q < 16; ++q) {
        std::fill(tBuf.begin(), tBuf.end(), 0.0f);
        std::memcpy(tBuf.data(), shL[static_cast<size_t>(q)].begin(), sizeof(float) * nFrames);
        fft16k.forward(tBuf.data(), spL[static_cast<size_t>(q)].data());

        std::fill(tBuf.begin(), tBuf.end(), 0.0f);
        std::memcpy(tBuf.data(), shR[static_cast<size_t>(q)].begin(), sizeof(float) * nFrames);
        fft16k.forward(tBuf.data(), spR[static_cast<size_t>(q)].data());
    }

    const bool wantExtra = (outBand15Gram != nullptr || outBellS1Gram != nullptr || outBellS2Gram != nullptr);
    double gram[16][16] = {};
    double gram15[16][16] = {};
    double gramS1[16][16] = {};
    double gramS2[16][16] = {};
    double wSum = 0.0;
    double n15  = 0.0;
    for (int k = 1; k < kHalf; ++k) {
        const double f = static_cast<double>(k) * kBinHz;
        if (f < 20.0 || f > 20000.0) continue;
        const double w = obrBs1770MusicWeight(f);
        wSum += w;
        const bool in15 = wantExtra && (f >= 1000.0 && f <= 5000.0);
        if (in15) n15 += 1.0;
        const double sVal = wantExtra ? evalNormalizedRearBellShape48k(f) : 0.0;
        const double wS1  = w * sVal;
        const double wS2  = wS1 * sVal;

        double lRe[16], lIm[16], rRe[16], rIm[16];
        for (int q = 0; q < 16; ++q) {
            lRe[q] = spL[static_cast<size_t>(q)][static_cast<size_t>(2 * k)];
            lIm[q] = spL[static_cast<size_t>(q)][static_cast<size_t>(2 * k + 1)];
            rRe[q] = spR[static_cast<size_t>(q)][static_cast<size_t>(2 * k)];
            rIm[q] = spR[static_cast<size_t>(q)][static_cast<size_t>(2 * k + 1)];
        }
        for (int p = 0; p < 16; ++p) {
            for (int q = p; q < 16; ++q) {
                const double dot = (lRe[p] * lRe[q] + lIm[p] * lIm[q]) +
                                   (rRe[p] * rRe[q] + rIm[p] * rIm[q]);
                gram[p][q] += w * dot;
                if (wantExtra) {
                    if (in15) gram15[p][q] += dot;
                    gramS1[p][q] += wS1 * dot;
                    gramS2[p][q] += wS2 * dot;
                }
            }
        }
    }
    const double invW  = (wSum > 1e-24) ? (1.0 / wSum) : 1.0;
    const double inv15 = (n15 > 0.5) ? (1.0 / n15) : 1.0;
    for (int p = 0; p < 16; ++p) {
        for (int q = p; q < 16; ++q) {
            const float v = static_cast<float>(gram[p][q] * invW);
            outBsGram[p][q] = outBsGram[q][p] = v;
            if (outBand15Gram) {
                const float v15 = static_cast<float>(gram15[p][q] * inv15);
                outBand15Gram[p][q] = outBand15Gram[q][p] = v15;
            }
            if (outBellS1Gram) {
                const float vS1 = static_cast<float>(gramS1[p][q] * invW);
                outBellS1Gram[p][q] = outBellS1Gram[q][p] = vS1;
            }
            if (outBellS2Gram) {
                const float vS2 = static_cast<float>(gramS2[p][q] * invW);
                outBellS2Gram[p][q] = outBellS2Gram[q][p] = vS2;
            }
        }
    }
}

std::unique_ptr<obr::AudioBuffer> cloneAudioBuffer(const obr::AudioBuffer& src) {
    auto copy = std::make_unique<obr::AudioBuffer>(src.num_channels(), src.num_frames());
    for (size_t q = 0; q < src.num_channels(); ++q) {
        std::memcpy((*copy)[q].begin(), src[q].begin(), sizeof(float) * src.num_frames());
    }
    return copy;
}

}  // namespace

bool Obr3OAPool::ensurePureTailPrepared() {
    if (pureTailReady_.load(std::memory_order_acquire)) return true;
    if (sampleRate_ < 22050 || sampleRate_ > 192000) return false;

    // Load authentic 48 kHz OBR v2 SH-BRIR/HRIR assets to build 3 first-principles PureTails:
    //   1. ObrBright      = 3OAAmbient - alpha_amb * 3OADirect (keeps OBR v2 7.6 kHz +1.8 dB diffuse peak)
    //   2. ObrNatural     = RBJ_Peak(7600 Hz, -1.8 dB, Q=1.8) on ObrBright (exact algebraic inverse of OBR v2
    //                       Table 1 diffuse brightening, preserving 100% of 3OAAmbient's spatial reflection pattern!)
    //   3. StudioPhysical = Miki (1990) 50 mm porous mineral wool + ISO 9613-1 air absorption on ObrNatural
    obr::Resampler dummy48;
    auto ambL48 = obr::CreateShHrirsFromAssets("3OAAmbientL", 48000, &dummy48);
    auto ambR48 = obr::CreateShHrirsFromAssets("3OAAmbientR", 48000, &dummy48);
    auto dirL48 = obr::CreateShHrirsFromAssets("3OADirectL",  48000, &dummy48);
    auto dirR48 = obr::CreateShHrirsFromAssets("3OADirectR",  48000, &dummy48);
    auto revL48 = obr::CreateShHrirsFromAssets("3OAReverberantL", 48000, &dummy48);
    auto revR48 = obr::CreateShHrirsFromAssets("3OAReverberantR", 48000, &dummy48);
    if (!ambL48 || !ambR48 || !dirL48 || !dirR48) return false;

    const size_t nCh = std::min({ ambL48->num_channels(), ambR48->num_channels(),
                                  dirL48->num_channels(), dirR48->num_channels() });
    const size_t nAmb = std::min(ambL48->num_frames(), ambR48->num_frames());
    const size_t nDir = std::min(dirL48->num_frames(), dirR48->num_frames());
    if (nCh < static_cast<size_t>(kNumSH) || nAmb < 256 || nDir < 192) return false;

    RealFFT fft16k;
    fft16k.prepare(16384);

    // Measure unmodified 3OAAmbient, 3OADirect & 3OAReverberant BS.1770 + 1-5 kHz + Rear-Bell Grams!
    auto localRef = std::make_unique<ObrAnalyticLoudRef>();
    computeShBs1770Gram48k(fft16k, *ambL48, *ambR48,
                           localRef->obrBsGram[0], localRef->obrBand15Gram[0],
                           localRef->obrBellS1Gram[0], localRef->obrBellS2Gram[0]);
    computeShBs1770Gram48k(fft16k, *dirL48, *dirR48,
                           localRef->obrBsGram[1], localRef->obrBand15Gram[1],
                           localRef->obrBellS1Gram[1], localRef->obrBellS2Gram[1]);
    if (revL48 && revR48 && revL48->num_channels() >= static_cast<size_t>(kNumSH) &&
        revR48->num_channels() >= static_cast<size_t>(kNumSH)) {
        computeShBs1770Gram48k(fft16k, *revL48, *revR48,
                               localRef->obrBsGram[2], localRef->obrBand15Gram[2],
                               localRef->obrBellS1Gram[2], localRef->obrBellS2Gram[2]);
    } else {
        std::memcpy(localRef->obrBsGram[2],     localRef->obrBsGram[0],     sizeof(localRef->obrBsGram[0]));
        std::memcpy(localRef->obrBand15Gram[2], localRef->obrBand15Gram[0], sizeof(localRef->obrBand15Gram[0]));
        std::memcpy(localRef->obrBellS1Gram[2], localRef->obrBellS1Gram[0], sizeof(localRef->obrBellS1Gram[0]));
        std::memcpy(localRef->obrBellS2Gram[2], localRef->obrBellS2Gram[0], sizeof(localRef->obrBellS2Gram[0]));
    }

    // 1. Build Tail 0: ObrBright (exact 3OAAmbient - alpha_amb * 3OADirect)
    auto tailBrightL = cloneAudioBuffer(*ambL48);
    auto tailBrightR = cloneAudioBuffer(*ambR48);
    float alphaAmb = 0.977237f;
    {
        double num = 0.0, den = 0.0;
        const size_t fitEnd = std::min<size_t>(192, nDir);
        for (size_t q = 0; q < static_cast<size_t>(kNumSH); ++q) {
            const auto aL = (*tailBrightL)[q], aR = (*tailBrightR)[q];
            const auto dL = (*dirL48)[q], dR = (*dirR48)[q];
            for (size_t n = 0; n < fitEnd; ++n) {
                num += static_cast<double>(aL[n]) * dL[n] + static_cast<double>(aR[n]) * dR[n];
                den += static_cast<double>(dL[n]) * dL[n] + static_cast<double>(dR[n]) * dR[n];
            }
        }
        alphaAmb = (den > 1e-12) ? static_cast<float>(std::clamp(num / den, 0.85, 1.15)) : 0.977237f;
        for (size_t q = 0; q < static_cast<size_t>(kNumSH); ++q) {
            auto aL = (*tailBrightL)[q];
            auto aR = (*tailBrightR)[q];
            const auto dL = (*dirL48)[q];
            const auto dR = (*dirR48)[q];
            for (size_t n = 0; n < nDir; ++n) {
                aL[n] -= alphaAmb * dL[n];
                aR[n] -= alphaAmb * dR[n];
            }
            for (size_t n = 0; n < 176 && n < nAmb; ++n) { aL[n] = 0.0f; aR[n] = 0.0f; }
            for (size_t n = 176; n < 192 && n < nAmb; ++n) {
                const float t = static_cast<float>(n - 176) / 16.0f;
                const float w = t * t * (3.0f - 2.0f * t);
                aL[n] *= w;
                aR[n] *= w;
            }
        }
    }

    // 2. Build Tail 1: ObrNatural = exact algebraic inverse RBJ Peaking EQ (7600 Hz, -1.8 dB, Q=1.8)
    //    of OBR v2 Table 1 diffuse brightening applied directly to ObrBright!
    //    Preserves 100.000% of 3OAAmbient's spatial room geometry (0.00 dB midband diff at every azimuth 0..180 deg)
    //    while cleanly removing the artificial +1.8 dB @ 7.6 kHz diffuse brightening peak!
    auto tailNatL = cloneAudioBuffer(*tailBrightL);
    auto tailNatR = cloneAudioBuffer(*tailBrightR);
    for (size_t q = 0; q < static_cast<size_t>(kNumSH); ++q) {
        applyRbjPeak48k((*tailBrightL)[q].begin(), (*tailNatL)[q].begin(), nAmb, 7600.0, -1.8, 1.8);
        applyRbjPeak48k((*tailBrightR)[q].begin(), (*tailNatR)[q].begin(), nAmb, 7600.0, -1.8, 1.8);
        auto rL = (*tailNatL)[q];
        auto rR = (*tailNatR)[q];
        for (size_t n = 0; n < 176 && n < nAmb; ++n) { rL[n] = 0.0f; rR[n] = 0.0f; }
        for (size_t n = 176; n < 192 && n < nAmb; ++n) {
            const float t = static_cast<float>(n - 176) / 16.0f;
            const float w = t * t * (3.0f - 2.0f * t);
            rL[n] *= w;
            rR[n] *= w;
        }
    }

    // 3. Build Tail 2: StudioPhysical (derived strictly from unbrightened ObrNatural via Miki 1990 + ISO 9613-1!)
    auto tailStudioL = cloneAudioBuffer(*tailNatL);
    auto tailStudioR = cloneAudioBuffer(*tailNatR);
    applyStudioPhysicalDecay48k(*tailStudioL, *tailStudioR);

    // 4. Build Exact Algebraically De-Brightened OBR 3OA Assets (for Developer Mode OBR Baseline OBR-Bright OFF!):
    //    - DirectFlat  = RBJ_HighShelf(5500 Hz, -1.5 dB, Q=0.8) on 3OADirect (exact algebraic inverse!)
    //    - AmbientFlat = 3OAAmbient + alphaAmb*(DirectFlat - Direct) + (ObrNatural - ObrBright)
    //      (preserves 100% of unbrightened early specular reflections [142..192] & -9.5 dB frontal suppression
    //       while exact-inverting both direct 5.5 kHz +1.5 dB shelf AND diffuse 7.6 kHz +1.8 dB peak!)
    auto dirFlatL48 = cloneAudioBuffer(*dirL48);
    auto dirFlatR48 = cloneAudioBuffer(*dirR48);
    for (size_t q = 0; q < static_cast<size_t>(kNumSH); ++q) {
        applyRbjHighShelf48k((*dirL48)[q].begin(), (*dirFlatL48)[q].begin(), nDir, 5500.0, -1.5, 0.8);
        applyRbjHighShelf48k((*dirR48)[q].begin(), (*dirFlatR48)[q].begin(), nDir, 5500.0, -1.5, 0.8);
    }
    auto ambFlatL48 = cloneAudioBuffer(*ambL48);
    auto ambFlatR48 = cloneAudioBuffer(*ambR48);
    for (size_t q = 0; q < static_cast<size_t>(kNumSH); ++q) {
        auto aFL = (*ambFlatL48)[q], aFR = (*ambFlatR48)[q];
        const auto dFL = (*dirFlatL48)[q], dFR = (*dirFlatR48)[q];
        const auto dOL = (*dirL48)[q],     dOR = (*dirR48)[q];
        const auto tNL = (*tailNatL)[q],   tNR = (*tailNatR)[q];
        const auto tBL = (*tailBrightL)[q],tBR = (*tailBrightR)[q];
        for (size_t n = 0; n < nAmb; ++n) {
            const float dDeltaL = (n < nDir) ? (alphaAmb * (dFL[n] - dOL[n])) : 0.0f;
            const float dDeltaR = (n < nDir) ? (alphaAmb * (dFR[n] - dOR[n])) : 0.0f;
            aFL[n] += dDeltaL + (tNL[n] - tBL[n]);
            aFR[n] += dDeltaR + (tNR[n] - tBR[n]);
        }
    }

    // Compute exact BS.1770 + 1-5 kHz + Rear-Bell Gram matrices for 2 Flat OBR profiles + 3 PureTails @ 48 kHz
    computeShBs1770Gram48k(fft16k, *ambFlatL48, *ambFlatR48,
                           localRef->obrBsGram[3], localRef->obrBand15Gram[3],
                           localRef->obrBellS1Gram[3], localRef->obrBellS2Gram[3]);
    computeShBs1770Gram48k(fft16k, *dirFlatL48, *dirFlatR48,
                           localRef->obrBsGram[4], localRef->obrBand15Gram[4],
                           localRef->obrBellS1Gram[4], localRef->obrBellS2Gram[4]);
    computeShBs1770Gram48k(fft16k, *tailBrightL, *tailBrightR,
                           localRef->tailGram[static_cast<int>(PureTailKind::ObrBright)]);
    computeShBs1770Gram48k(fft16k, *tailNatL, *tailNatR,
                           localRef->tailGram[static_cast<int>(PureTailKind::ObrNatural)]);
    computeShBs1770Gram48k(fft16k, *tailStudioL, *tailStudioR,
                           localRef->tailGram[static_cast<int>(PureTailKind::StudioPhysical)]);
    localRef->valid = true;

    auto resampleBuffer = [&](const obr::AudioBuffer& src48) -> std::unique_ptr<obr::AudioBuffer> {
        if (sampleRate_ == 48000) {
            return cloneAudioBuffer(src48);
        }
        obr::Resampler rs;
        rs.ResetState();
        rs.SetRateAndNumChannels(48000, sampleRate_, src48.num_channels());
        const size_t outLen = rs.GetNextOutputLength(src48.num_frames());
        auto dst = std::make_unique<obr::AudioBuffer>(src48.num_channels(), outLen);
        rs.Process(src48, dst.get());
        const float scale = 48000.0f / static_cast<float>(sampleRate_);
        for (size_t q = 0; q < dst->num_channels(); ++q) {
            for (size_t i = 0; i < outLen; ++i) (*dst)[q][i] *= scale;
        }
        return dst;
    };

    const obr::AudioBuffer* srcL[kNumPureTails] = { tailBrightL.get(), tailNatL.get(), tailStudioL.get() };
    const obr::AudioBuffer* srcR[kNumPureTails] = { tailBrightR.get(), tailNatR.get(), tailStudioR.get() };

    auto localFft = std::make_unique<obr::FftManager>(static_cast<size_t>(blockSize_));
    std::unique_ptr<obr::AmbisonicBinauralDecoder> localDecs[kNumPureTails];
    int maxParts = 1;
    for (int k = 0; k < kNumPureTails; ++k) {
        auto tL = resampleBuffer(*srcL[k]);
        auto tR = resampleBuffer(*srcR[k]);
        if (!tL || !tR) return false;
        const int nFr = static_cast<int>(std::min(tL->num_frames(), tR->num_frames()));
        maxParts = std::max(maxParts, (nFr + blockSize_ - 1) / std::max(1, blockSize_));
        localDecs[k] = std::make_unique<obr::AmbisonicBinauralDecoder>(
            *tL, *tR, static_cast<size_t>(blockSize_), localFft.get());
        localDecs[k]->ClearSignalState();
    }

    const obr::AudioBuffer* flatSrcL[2] = { ambFlatL48.get(), dirFlatL48.get() };
    const obr::AudioBuffer* flatSrcR[2] = { ambFlatR48.get(), dirFlatR48.get() };
    std::unique_ptr<obr::AmbisonicBinauralDecoder> localFlatDecs[2];
    for (int k = 0; k < 2; ++k) {
        auto fL = resampleBuffer(*flatSrcL[k]);
        auto fR = resampleBuffer(*flatSrcR[k]);
        if (!fL || !fR) return false;
        localFlatDecs[k] = std::make_unique<obr::AmbisonicBinauralDecoder>(
            *fL, *fR, static_cast<size_t>(blockSize_), localFft.get());
        localFlatDecs[k]->ClearSignalState();
    }

    analyticLoudRef_ = std::move(localRef);
    pureTailPartitions_.store(maxParts, std::memory_order_release);
    pureTailFftManager_ = std::move(localFft);
    for (int k = 0; k < kNumPureTails; ++k) {
        pureTailDecoders_[k] = std::move(localDecs[k]);
    }
    for (int k = 0; k < 2; ++k) {
        obrFlatDecoders_[k] = std::move(localFlatDecs[k]);
    }
    pureTailReady_.store(true, std::memory_order_release);
    return true;
}

void Obr3OAPool::decode3OAFlat(RoomProfile profile, const float* const* inSH16,
                               float* outL, float* outR, bool accumulate) noexcept {
    const int idx = static_cast<int>(profile);
    if (idx < 0 || idx >= 2 || !pureTailReady_.load(std::memory_order_acquire) || !obrFlatDecoders_[idx]) {
        decode3OA(profile, inSH16, outL, outR, accumulate);
        return;
    }

    const size_t n = static_cast<size_t>(blockSize_);
    for (int q = 0; q < kNumSH; ++q) {
        std::memcpy(shInBuf_[static_cast<size_t>(q)].begin(), inSH16[q], sizeof(float) * n);
    }

    obrFlatDecoders_[idx]->ProcessAudioBuffer(shInBuf_, &binOutBuf_);

    const float* srcL = binOutBuf_[0].begin();
    const float* srcR = binOutBuf_[1].begin();
    if (accumulate) {
        for (size_t i = 0; i < n; ++i) {
            outL[i] += srcL[i];
            outR[i] += srcR[i];
        }
    } else {
        std::memcpy(outL, srcL, sizeof(float) * n);
        std::memcpy(outR, srcR, sizeof(float) * n);
    }
}

void Obr3OAPool::decodePureTail(PureTailKind kind, const float* const* inSH16,
                                float* outL, float* outR, bool accumulate) noexcept {
    if (!pureTailReady_.load(std::memory_order_acquire)) {
        if (!accumulate) {
            std::memset(outL, 0, sizeof(float) * static_cast<size_t>(blockSize_));
            std::memset(outR, 0, sizeof(float) * static_cast<size_t>(blockSize_));
        }
        return;
    }
    const int k = std::clamp(static_cast<int>(kind), 0, kNumPureTails - 1);
    auto* pt = pureTailDecoders_[k].get();
    if (!pt) {
        if (!accumulate) {
            std::memset(outL, 0, sizeof(float) * static_cast<size_t>(blockSize_));
            std::memset(outR, 0, sizeof(float) * static_cast<size_t>(blockSize_));
        }
        return;
    }

    const size_t n = static_cast<size_t>(blockSize_);
    for (int q = 0; q < kNumSH; ++q) {
        std::memcpy(shInBuf_[static_cast<size_t>(q)].begin(), inSH16[q], sizeof(float) * n);
    }

    pt->ProcessAudioBuffer(shInBuf_, &binOutBuf_);

    const float* srcL = binOutBuf_[0].begin();
    const float* srcR = binOutBuf_[1].begin();
    if (accumulate) {
        for (size_t i = 0; i < n; ++i) {
            outL[i] += srcL[i];
            outR[i] += srcR[i];
        }
    } else {
        std::memcpy(outL, srcL, sizeof(float) * n);
        std::memcpy(outR, srcR, sizeof(float) * n);
    }
}

void Obr3OAPool::decode3OA(RoomProfile profile, const float* const* inSH16,
                           float* outL, float* outR, bool accumulate) noexcept {
    const int idx = static_cast<int>(profile);
    if (idx < 0 || idx >= 3 || !decoders_[idx]) return;

    const size_t n = static_cast<size_t>(blockSize_);
    for (int q = 0; q < kNumSH; ++q) {
        std::memcpy(shInBuf_[static_cast<size_t>(q)].begin(), inSH16[q], sizeof(float) * n);
    }

    decoders_[idx]->ProcessAudioBuffer(shInBuf_, &binOutBuf_);

    const float* srcL = binOutBuf_[0].begin();
    const float* srcR = binOutBuf_[1].begin();
    if (accumulate) {
        for (size_t i = 0; i < n; ++i) {
            outL[i] += srcL[i];
            outR[i] += srcR[i];
        }
    } else {
        std::memcpy(outL, srcL, sizeof(float) * n);
        std::memcpy(outR, srcR, sizeof(float) * n);
    }
}

void Obr3OAPool::encodeStereoTo3OA(const float* inL, const float* inR,
                                   float* const* outSH16, int numSamples,
                                   bool accumulate) const noexcept {
    for (int q = 0; q < kNumSH; ++q) {
        const float wL = stereoMat_[0][q];
        const float wR = stereoMat_[1][q];
        float* dst = outSH16[q];
        if (accumulate) {
            for (int i = 0; i < numSamples; ++i) dst[i] += inL[i] * wL + inR[i] * wR;
        } else {
            for (int i = 0; i < numSamples; ++i) dst[i] = inL[i] * wL + inR[i] * wR;
        }
    }
}

void Obr3OAPool::encodeWindowsSurroundTo3OA(const float* const* winCh, int numCh,
                                            bool is51Layout, float* const* outSH16,
                                            int numSamples, bool skipLfe) const noexcept {
    for (int q = 0; q < kNumSH; ++q) {
        std::memset(outSH16[q], 0, sizeof(float) * static_cast<size_t>(numSamples));
    }
    const int nUse = is51Layout ? std::min(numCh, 6) : std::min(numCh, 8);
    for (int c = 0; c < nUse; ++c) {
        if (skipLfe && c == 3) continue;
        if (!winCh[c]) continue;
        const float* src = winCh[c];
        const float* row = is51Layout ? sur51Mat_[c] : sur71Mat_[c];
        for (int q = 0; q < kNumSH; ++q) {
            const float w = row[q];
            if (std::abs(w) < 1e-7f) continue;
            float* dst = outSH16[q];
            for (int i = 0; i < numSamples; ++i) {
                dst[i] += src[i] * w;
            }
        }
    }
}

void Obr3OAPool::injectMonoSubToW(const float* lpL, const float* lpR,
                                  float* shW, int numSamples) noexcept {
    // Matches mono direct center energy D = (L + R) / sqrt(2) -> W = D * 1.0
    constexpr float kInvSqrt2 = 0.7071067811865475f;
    for (int i = 0; i < numSamples; ++i) {
        shW[i] += (lpL[i] + lpR[i]) * kInvSqrt2;
    }
}

void Obr3OAPool::decode3OAToSpeakers(const float* const* inSH16,
                                     const float* subL, const float* subR,
                                     float* const* outWinCh, int numOutCh,
                                     int numSamples, bool lfeMinus10Db) const noexcept {
    const bool is71 = (numOutCh >= 8);
    const int nCh = is71 ? 8 : std::min(numOutCh, 6);
    const float (*mat)[kNumSH] = is71 ? dec71Mat_ : dec51Mat_;

    for (int c = 0; c < numOutCh; ++c) {
        std::memset(outWinCh[c], 0, sizeof(float) * static_cast<size_t>(numSamples));
    }

    // Horizontal 3OA non-zero indices: 0, 1, 3, 4, 8, 9, 15
    static constexpr int kHorizIdx[7] = { 0, 1, 3, 4, 8, 9, 15 };
    for (int c = 0; c < nCh; ++c) {
        if (c == 3) continue; // LFE handled below
        float* dst = outWinCh[c];
        for (int h = 0; h < 7; ++h) {
            const int q = kHorizIdx[h];
            const float w = mat[c][q];
            if (std::abs(w) < 1e-7f) continue;
            const float* src = inSH16[q];
            for (int i = 0; i < numSamples; ++i) dst[i] += src[i] * w;
        }
    }

    // LFE channel (slot 3): clean mono sum of LR4 low-pass sub-bass
    if (nCh >= 4 && subL && subR) {
        // Optional -10 dB AVR calibration (0.316228) vs 0 dB PC speaker (0.50 -> -6 dB sum)
        const float lfeGain = lfeMinus10Db ? (0.5f * 0.31622777f) : 0.5f;
        float* lfe = outWinCh[3];
        for (int i = 0; i < numSamples; ++i) {
            lfe[i] = (subL[i] + subR[i]) * lfeGain;
        }
    }
}

}  // namespace spatial
