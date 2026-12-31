#include "dsp/obr_pool.h"

#include <algorithm>
#include <cmath>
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
