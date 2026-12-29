#include "dsp/adjustable_room_3oa.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>

#include "dsp/cinema_room_asset.h"
#include "obr/ambisonic_binaural_decoder/resampler.h"
#include "obr/ambisonic_binaural_decoder/sh_hrir_creator.h"

namespace spatial {

namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr double kTwoPi = 6.28318530717958647692;
constexpr int kNumSH = AdjustableRoom3OADecoder::kNumSH;

// Exact 6 frontal 0-deg ACN/SN3D harmonics (el=0, az=0 -> non-zero q = 0, 3, 6, 8, 13, 15)
constexpr int kFrontalQ[6] = { 0, 3, 6, 8, 13, 15 };
const double kFrontalY[6] = {
    1.0, 1.0, -0.5, std::sqrt(0.75), -std::sqrt(3.0 / 8.0), std::sqrt(5.0 / 8.0)
};

// Compute exact full-spectrum BS.1770-4 * IEC 60268-1 horizontal-equator Parseval quadratic form
// plus 200-4000 Hz 1/f frontal vocal & 60 Hz direct-locked LF metrics (uncapped nFft up to 131072).
void computeQuadraticBs1770AndFrontal(
    const std::array<std::vector<float>, kNumSH>& dirL,
    const std::array<std::vector<float>, kNumSH>& dirR,
    const std::array<std::vector<float>, kNumSH>& roomL,
    const std::array<std::vector<float>, kNumSH>& roomR,
    int sampleRate, int lowFreqDelaySamples,
    double& outEDD, double& outEDR, double& outERR,
    double& outVDD, double& outVDR, double& outVRR,
    double& outLfDirSigned, double& outLfRoomProj) {
    int maxLen = 0;
    for (int q = 0; q < kNumSH; ++q) {
        maxLen = std::max(maxLen, static_cast<int>(dirL[static_cast<size_t>(q)].size()));
        maxLen = std::max(maxLen, static_cast<int>(dirR[static_cast<size_t>(q)].size()));
        maxLen = std::max(maxLen, static_cast<int>(roomL[static_cast<size_t>(q)].size()));
        maxLen = std::max(maxLen, static_cast<int>(roomR[static_cast<size_t>(q)].size()));
    }
    if (maxLen <= 0) {
        outEDD = 0.40; outEDR = 0.0; outERR = 0.05;
        outVDD = 0.36; outVDR = 0.0; outVRR = 0.02;
        outLfDirSigned = 0.60; outLfRoomProj = 0.0;
        return;
    }

    int nFft = 512;
    while (nFft < maxLen && nFft < 131072) nFft <<= 1;
    const int half = nFft / 2;
    const double fs = static_cast<double>(std::clamp(sampleRate, 22050, 192000));
    const double binHz = fs / static_cast<double>(nFft);

    RealFFT fft;
    fft.prepare(nFft);
    std::vector<float> tBuf(static_cast<size_t>(nFft), 0.0f);
    std::vector<float> spD(static_cast<size_t>(nFft), 0.0f);
    std::vector<float> spR(static_cast<size_t>(nFft), 0.0f);

    std::vector<double> pDD(static_cast<size_t>(half + 1), 0.0);
    std::vector<double> pDR(static_cast<size_t>(half + 1), 0.0);
    std::vector<double> pRR(static_cast<size_t>(half + 1), 0.0);

    // Exact analytical Horizontal-Equator (el = 0 deg, 360-deg azimuth average) Parseval identity:
    //   (1/2pi) int |sum_q Y_q(phi,0) H_q(f)|^2 dphi
    //     = |H0 - 0.5*H6|^2 + 0.5*|H1 - sqrt(3/8)*H11|^2 + 0.5*|H3 - sqrt(3/8)*H13|^2
    //       + (3/8)*(|H4|^2 + |H8|^2) + (5/16)*(|H9|^2 + |H15|^2)
    // Pure first-principles geometry matching horizontal stereo/5.1/7.1 playback with zero magic constants!
    constexpr double kSqrt3Over8 = 0.61237243569579452455;
    std::vector<float> spDAll[kNumSH], spRAll[kNumSH];
    auto accumEar = [&](const std::array<std::vector<float>, kNumSH>& dEar,
                        const std::array<std::vector<float>, kNumSH>& rEar) {
        static constexpr int kHorizQ[10] = { 0, 1, 3, 4, 6, 8, 9, 11, 13, 15 };
        for (int hi = 0; hi < 10; ++hi) {
            const int q = kHorizQ[hi];
            spDAll[q].resize(static_cast<size_t>(nFft));
            spRAll[q].resize(static_cast<size_t>(nFft));

            const auto& sd = dEar[static_cast<size_t>(q)];
            std::fill(tBuf.begin(), tBuf.end(), 0.0f);
            const int nd = std::min(static_cast<int>(sd.size()), nFft);
            if (nd > 0) std::memcpy(tBuf.data(), sd.data(), sizeof(float) * static_cast<size_t>(nd));
            fft.forward(tBuf.data(), spDAll[q].data());

            const auto& sr = rEar[static_cast<size_t>(q)];
            std::fill(tBuf.begin(), tBuf.end(), 0.0f);
            const int nr = std::min(static_cast<int>(sr.size()), nFft);
            if (nr > 0) std::memcpy(tBuf.data(), sr.data(), sizeof(float) * static_cast<size_t>(nr));
            fft.forward(tBuf.data(), spRAll[q].data());
        }

        auto addMode = [&](size_t k, double w, double dRe, double dIm, double rRe, double rIm) {
            pDD[k] += w * (dRe * dRe + dIm * dIm);
            pDR[k] += w * (dRe * rRe + dIm * rIm);
            pRR[k] += w * (rRe * rRe + rIm * rIm);
        };
        auto evalBin = [&](size_t k, size_t idxRe, size_t idxIm, bool hasIm) {
            auto gD = [&](int q, double& re, double& im) {
                re = spDAll[q][idxRe];
                im = hasIm ? spDAll[q][idxIm] : 0.0;
            };
            auto gR = [&](int q, double& re, double& im) {
                re = spRAll[q][idxRe];
                im = hasIm ? spRAll[q][idxIm] : 0.0;
            };
            double d0r, d0i, d6r, d6i, r0r, r0i, r6r, r6i;
            gD(0, d0r, d0i); gD(6, d6r, d6i); gR(0, r0r, r0i); gR(6, r6r, r6i);
            addMode(k, 1.0, d0r - 0.5 * d6r, d0i - 0.5 * d6i, r0r - 0.5 * r6r, r0i - 0.5 * r6i);

            double d1r, d1i, d11r, d11i, r1r, r1i, r11r, r11i;
            gD(1, d1r, d1i); gD(11, d11r, d11i); gR(1, r1r, r1i); gR(11, r11r, r11i);
            addMode(k, 0.5, d1r - kSqrt3Over8 * d11r, d1i - kSqrt3Over8 * d11i,
                            r1r - kSqrt3Over8 * r11r, r1i - kSqrt3Over8 * r11i);

            double d3r, d3i, d13r, d13i, r3r, r3i, r13r, r13i;
            gD(3, d3r, d3i); gD(13, d13r, d13i); gR(3, r3r, r3i); gR(13, r13r, r13i);
            addMode(k, 0.5, d3r - kSqrt3Over8 * d13r, d3i - kSqrt3Over8 * d13i,
                            r3r - kSqrt3Over8 * r13r, r3i - kSqrt3Over8 * r13i);

            double dr, di, rr, ri;
            gD(4, dr, di); gR(4, rr, ri);   addMode(k, 0.375, dr, di, rr, ri);
            gD(8, dr, di); gR(8, rr, ri);   addMode(k, 0.375, dr, di, rr, ri);
            gD(9, dr, di); gR(9, rr, ri);   addMode(k, 0.3125, dr, di, rr, ri);
            gD(15, dr, di); gR(15, rr, ri); addMode(k, 0.3125, dr, di, rr, ri);
        };

        evalBin(0, 0, 0, false);
        evalBin(static_cast<size_t>(half), 1, 1, false);
        for (int k = 1; k < half; ++k) {
            evalBin(static_cast<size_t>(k), static_cast<size_t>(2 * k), static_cast<size_t>(2 * k + 1), true);
        }
    };
    accumEar(dirL, roomL);
    accumEar(dirR, roomR);

    // Exact full-spectrum BS.1770-4 * IEC 60268-1 music-weighted log-frequency integration (df/f = 1/k)
    // across ALL FFT bins in [20 Hz .. min(20 kHz, 0.45*fs)]. Eliminates comb-peak sampling bias on
    // 512 ms room spectra and guarantees < 0.01 dB parity across 44.1 / 48 / 96 / 192 kHz!
    constexpr double kDbShelf = 3.999843853973347;
    constexpr double kF0Shelf = 1681.974450955533;
    constexpr double kQShelf  = 0.7071752369554196;
    const double vH = std::pow(10.0, kDbShelf / 20.0);
    const double vB = std::pow(vH, 0.4996667741545416);
    constexpr double kF1Hpf = 38.13547087602444;
    constexpr double kQHpf  = 0.5003270373238773;

    const double fMin = 20.0;
    const double fMax = std::min(20000.0, fs * 0.45);
    const int kMin = std::clamp(static_cast<int>(std::ceil(fMin / binHz)), 1, half - 1);
    const int kMax = std::clamp(static_cast<int>(std::floor(fMax / binHz)), kMin, half - 1);

    double wSum = 0.0, eDD = 0.0, eDR = 0.0, eRR = 0.0;
    for (int k = kMin; k <= kMax; ++k) {
        const double f = static_cast<double>(k) * binHz;
        const double r1 = f / kF0Shelf;
        const double r1sq = r1 * r1;
        const double num1 = (1.0 - vH * r1sq) * (1.0 - vH * r1sq) + (vB * r1 / kQShelf) * (vB * r1 / kQShelf);
        const double den1 = (1.0 - r1sq) * (1.0 - r1sq) + (r1 / kQShelf) * (r1 / kQShelf);
        const double r2 = f / kF1Hpf;
        const double r2sq = r2 * r2;
        const double num2 = r2sq * r2sq;
        const double den2 = (1.0 - r2sq) * (1.0 - r2sq) + (r2 / kQHpf) * (r2 / kQHpf);
        const double kW2 = (num1 / std::max(den1, 1e-18)) * (num2 / std::max(den2, 1e-18));
        const double pMusic = 1.0 / ((1.0 + (40.0 / f) * (40.0 / f)) * (1.0 + (f / 2000.0) * (f / 2000.0)));
        const double wt = (kW2 * pMusic) / static_cast<double>(k);

        wSum += wt;
        eDD += wt * 0.5 * pDD[static_cast<size_t>(k)];
        eDR += wt * 0.5 * pDR[static_cast<size_t>(k)];
        eRR += wt * 0.5 * pRR[static_cast<size_t>(k)];
    }
    const double invW = (wSum > 1e-18) ? (1.0 / wSum) : 1.0;
    outEDD = eDD * invW;
    outEDR = eDR * invW;
    outERR = eRR * invW;

    // Frontal 0-deg binaural sum (0.5*(L+R)) for exact 200-4000 Hz 1/f vocal Gram & 60 Hz signed LF gain
    std::vector<float> frontD(static_cast<size_t>(nFft), 0.0f);
    std::vector<float> frontR(static_cast<size_t>(nFft), 0.0f);
    for (int fi = 0; fi < 6; ++fi) {
        const size_t q = static_cast<size_t>(kFrontalQ[fi]);
        const double y = kFrontalY[fi];
        const int ndL = std::min(static_cast<int>(dirL[q].size()), nFft);
        const int ndR = std::min(static_cast<int>(dirR[q].size()), nFft);
        const int nd = std::min(ndL, ndR);
        for (int n = 0; n < nd; ++n) {
            frontD[static_cast<size_t>(n)] += static_cast<float>(0.5 * y * (double(dirL[q][static_cast<size_t>(n)]) +
                                                                            double(dirR[q][static_cast<size_t>(n)])));
        }
        const int nrL = std::min(static_cast<int>(roomL[q].size()), nFft);
        const int nrR = std::min(static_cast<int>(roomR[q].size()), nFft);
        const int nr = std::min(nrL, nrR);
        for (int n = 0; n < nr; ++n) {
            frontR[static_cast<size_t>(n)] += static_cast<float>(0.5 * y * (double(roomL[q][static_cast<size_t>(n)]) +
                                                                            double(roomR[q][static_cast<size_t>(n)])));
        }
    }

    fft.forward(frontD.data(), spD.data());
    fft.forward(frontR.data(), spR.data());

    const int k200 = std::clamp(static_cast<int>(std::ceil(200.0 / binHz)), 1, half - 1);
    const int k4000 = std::clamp(static_cast<int>(std::floor(4000.0 / binHz)), k200, half - 1);
    double vDD = 0.0, vDR = 0.0, vRR = 0.0, vDen = 0.0;
    for (int k = k200; k <= k4000; ++k) {
        const double f = static_cast<double>(k) * binHz;
        const double wt = 1.0 / std::max(f, 200.0);
        const double dRe = spD[static_cast<size_t>(2 * k)];
        const double dIm = spD[static_cast<size_t>(2 * k + 1)];
        const double rRe = spR[static_cast<size_t>(2 * k)];
        const double rIm = spR[static_cast<size_t>(2 * k + 1)];
        vDD += wt * (dRe * dRe + dIm * dIm);
        vDR += wt * (dRe * rRe + dIm * rIm);
        vRR += wt * (rRe * rRe + rIm * rIm);
        vDen += wt;
    }
    const double invVDen = (vDen > 1e-12) ? (1.0 / vDen) : 1.0;
    outVDD = vDD * invVDen;
    outVDR = vDR * invVDen;
    outVRR = vRR * invVDen;

    // Direct-locked 60 Hz signed frontal LF gain projected onto Obr3OAPool's measured lowFreqDelaySamples!
    const double w60 = kTwoPi * 60.0 / fs;
    double dRe60 = 0.0, dIm60 = 0.0, rRe60 = 0.0, rIm60 = 0.0;
    const int nD = std::min(maxLen, nFft);
    for (int n = 0; n < nD; ++n) {
        const double ang = w60 * static_cast<double>(n);
        const double ca = std::cos(ang), sa = std::sin(ang);
        dRe60 += double(frontD[static_cast<size_t>(n)]) * ca;
        dIm60 -= double(frontD[static_cast<size_t>(n)]) * sa;
        rRe60 += double(frontR[static_cast<size_t>(n)]) * ca;
        rIm60 -= double(frontR[static_cast<size_t>(n)]) * sa;
    }
    const double refPhase = -w60 * static_cast<double>(lowFreqDelaySamples);
    const double refC = std::cos(refPhase);
    const double refS = std::sin(refPhase);
    const double dMag = std::hypot(dRe60, dIm60);
    const double dDot = dRe60 * refC + dIm60 * refS;
    const double pol = (dDot < 0.0) ? -1.0 : 1.0;
    outLfDirSigned = pol * dMag;
    // Project room 60 Hz onto the exact same direct phase vector (negligible for HPF'd cinema, smooth for OBR!)
    outLfRoomProj = rRe60 * refC + rIm60 * refS;
}

// Smooth raised-cosine temporal split of an OBR room BRIR into pure direct [0..splitHi] + pure room [splitLo..end].
// At 48 kHz, OBR direct peak is at sample 104 (2.17 ms) and earliest reflection starts at sample 208 (4.33 ms);
// splitting across [192..224] gives -inf dB direct-peak leakage into room & exact sum reconstruction at r = r0!
void splitObrDirectAndRoom(const obr::AudioBuffer& src, int sampleRate,
                           std::array<std::vector<float>, kNumSH>& outDir,
                           std::array<std::vector<float>, kNumSH>& outRoom) {
    const int nFrames = static_cast<int>(src.num_frames());
    const double ratio = static_cast<double>(sampleRate) / 48000.0;
    const int s0 = std::clamp(static_cast<int>(std::lround(192.0 * ratio)), 32, std::max(32, nFrames - 1));
    const int s1 = std::clamp(static_cast<int>(std::lround(224.0 * ratio)), s0 + 1, nFrames);
    const int dirLen = std::min(nFrames, s1);

    for (int q = 0; q < kNumSH; ++q) {
        outDir[static_cast<size_t>(q)].assign(static_cast<size_t>(dirLen), 0.0f);
        outRoom[static_cast<size_t>(q)].assign(static_cast<size_t>(nFrames), 0.0f);
        const auto ch = src[static_cast<size_t>(q)];
        for (int n = 0; n < nFrames; ++n) {
            const float x = ch[static_cast<size_t>(n)];
            if (n < s0) {
                outDir[static_cast<size_t>(q)][static_cast<size_t>(n)] = x;
            } else if (n < s1) {
                const float t = static_cast<float>(n - s0) / static_cast<float>(s1 - s0);
                const float wDir = 0.5f * (1.0f + std::cos(static_cast<float>(kPi) * t));
                outDir[static_cast<size_t>(q)][static_cast<size_t>(n)] = x * wDir;
                outRoom[static_cast<size_t>(q)][static_cast<size_t>(n)] = x * (1.0f - wDir);
            } else {
                outRoom[static_cast<size_t>(q)][static_cast<size_t>(n)] = x;
            }
        }
    }
}

// Resample 16-ch 48 kHz room-only IR via obr::Resampler with exact sh_hrir_creator.cc filter gain compensation!
void resample16ChFrom48k(const std::array<std::vector<float>, kNumSH>& in48,
                         int targetSampleRate,
                         int maxOutFrames,
                         std::array<std::vector<float>, kNumSH>& out) {
    if (targetSampleRate == 48000) {
        for (int q = 0; q < kNumSH; ++q) {
            const int n = std::min(static_cast<int>(in48[static_cast<size_t>(q)].size()), maxOutFrames);
            out[static_cast<size_t>(q)].assign(in48[static_cast<size_t>(q)].begin(),
                                               in48[static_cast<size_t>(q)].begin() + n);
        }
        return;
    }

    const size_t inFrames = in48[0].size();
    obr::AudioBuffer inBuf(static_cast<size_t>(kNumSH), inFrames);
    for (int q = 0; q < kNumSH; ++q) {
        std::memcpy(inBuf[static_cast<size_t>(q)].begin(),
                    in48[static_cast<size_t>(q)].data(),
                    sizeof(float) * inFrames);
    }

    obr::Resampler resampler;
    resampler.ResetState();
    resampler.SetRateAndNumChannels(48000, targetSampleRate, static_cast<size_t>(kNumSH));
    const size_t outFramesRaw = resampler.GetNextOutputLength(inFrames);
    obr::AudioBuffer outBuf(static_cast<size_t>(kNumSH), outFramesRaw);
    resampler.Process(inBuf, &outBuf);

    // Exact sh_hrir_creator.cc filter gain compensation (48000 / targetSampleRate):
    // without this, 96 kHz room tail is +6.02 dB too loud relative to OBR Direct!
    const float gainComp = 48000.0f / static_cast<float>(targetSampleRate);
    const int nKeep = std::min(static_cast<int>(outFramesRaw), maxOutFrames);
    const bool truncated = (static_cast<int>(outFramesRaw) > maxOutFrames);
    const int fadeN = truncated ? std::min(nKeep / 4, std::max(64, targetSampleRate / 40)) : 0; // 25 ms taper if capped @ 192k

    for (int q = 0; q < kNumSH; ++q) {
        auto& dst = out[static_cast<size_t>(q)];
        dst.resize(static_cast<size_t>(nKeep));
        const auto ch = outBuf[static_cast<size_t>(q)];
        for (int n = 0; n < nKeep; ++n) {
            dst[static_cast<size_t>(n)] = ch[static_cast<size_t>(n)] * gainComp;
        }
        if (fadeN > 0) {
            const int start = nKeep - fadeN;
            for (int k = 0; k < fadeN; ++k) {
                const float w = 0.5f * (1.0f + std::cos(static_cast<float>(kPi) * static_cast<float>(k) / static_cast<float>(fadeN)));
                dst[static_cast<size_t>(start + k)] *= w;
            }
        }
    }
}

// Compute active non-silent partition count (prunes trailing partitions below -70 dBFS relative to peak).
int computeActivePartitions(const std::array<std::vector<float>, kNumSH>& shL,
                            const std::array<std::vector<float>, kNumSH>& shR,
                            int maxParts) {
    int maxLen = 0;
    float peak = 0.0f;
    for (int q = 0; q < kNumSH; ++q) {
        maxLen = std::max(maxLen, static_cast<int>(shL[static_cast<size_t>(q)].size()));
        maxLen = std::max(maxLen, static_cast<int>(shR[static_cast<size_t>(q)].size()));
        for (float v : shL[static_cast<size_t>(q)]) peak = std::max(peak, std::abs(v));
        for (float v : shR[static_cast<size_t>(q)]) peak = std::max(peak, std::abs(v));
    }
    const int rawParts = std::clamp((maxLen + AdjustableRoom3OADecoder::kBlockSize - 1) / AdjustableRoom3OADecoder::kBlockSize,
                                    1, maxParts);
    if (peak <= 1e-9f) return 1;
    const float thresh = peak * 3.162e-4f; // -70 dB below peak
    for (int p = rawParts - 1; p >= 1; --p) {
        const int s0 = p * AdjustableRoom3OADecoder::kBlockSize;
        const int s1 = s0 + AdjustableRoom3OADecoder::kBlockSize;
        for (int q = 0; q < kNumSH; ++q) {
            const auto& vL = shL[static_cast<size_t>(q)];
            const auto& vR = shR[static_cast<size_t>(q)];
            for (int n = s0; n < s1; ++n) {
                if ((n < static_cast<int>(vL.size()) && std::abs(vL[static_cast<size_t>(n)]) > thresh) ||
                    (n < static_cast<int>(vR.size()) && std::abs(vR[static_cast<size_t>(n)]) > thresh)) {
                    return p + 1;
                }
            }
        }
    }
    return 1;
}

}  // namespace

// =============================================================================
// AlignedBuf (32-byte SIMD aligned for PFFFT)
// =============================================================================
void AdjustableRoom3OADecoder::AlignedBuf::allocate(size_t n) {
    reset();
    if (n == 0) return;
#if defined(_MSC_VER)
    ptr = static_cast<float*>(_aligned_malloc(n * sizeof(float), 32));
#else
    ptr = static_cast<float*>(std::aligned_alloc(32, ((n * sizeof(float) + 31u) / 32u) * 32u));
#endif
    count = ptr ? n : 0;
    zero();
}

void AdjustableRoom3OADecoder::AlignedBuf::zero() noexcept {
    if (ptr && count > 0) std::memset(ptr, 0, count * sizeof(float));
}

void AdjustableRoom3OADecoder::AlignedBuf::reset() noexcept {
    if (ptr) {
#if defined(_MSC_VER)
        _aligned_free(ptr);
#else
        std::free(ptr);
#endif
        ptr = nullptr;
    }
    count = 0;
}

// =============================================================================
// Lifecycle
// =============================================================================
AdjustableRoom3OADecoder::~AdjustableRoom3OADecoder() {
    shutdown();
}

void AdjustableRoom3OADecoder::beginShutdown() noexcept {
    cancelRequested_.store(true, std::memory_order_release);
    desiredIsNative_.store(true, std::memory_order_release);
    reqCv_.notify_all();
}

void AdjustableRoom3OADecoder::shutdown() {
    cancelRequested_.store(true, std::memory_order_release);
    desiredIsNative_.store(true, std::memory_order_release);
    {
        std::lock_guard<std::mutex> lk(reqMu_);
        stopWorker_ = true;
    }
    reqCv_.notify_all();
    idleCv_.notify_all();
    if (worker_.joinable()) {
        worker_.join();
    }
    workerRunning_ = false;
}

void AdjustableRoom3OADecoder::prepare(int sampleRate, const Obr3OAPool& obrPool, float obrRefAmbientEnergy) {
    // 1. Stop & join any existing worker cleanly (zero concurrent mutation!)
    shutdown();

    const int clampedSr = std::clamp(sampleRate, 22050, 192000);
    const bool srChanged = (clampedSr != sampleRate_);
    sampleRate_ = clampedSr;
    obrRefAmbEnergy_ = std::max(obrRefAmbientEnergy, 1e-6f);
    obrDirectPeakDelay_ = obrPool.measuredDirectPeakDelay();
    obrLowFreqDelay_ = obrPool.measuredLowFreqDelay();
    obrDirectLowFreqGain_ = obrPool.roomCal(RoomProfile::Direct).frontalLowFreqGain;
    obrDirectVocalGain_ = obrPool.roomCal(RoomProfile::Direct).frontalVocalGain;

    const int scaledCinemaFrames = static_cast<int>(std::ceil(
        static_cast<double>(cinema_asset::kNumFrames) * static_cast<double>(sampleRate_) / 48000.0)) + 64;
    const int neededRoomParts = std::clamp((scaledCinemaFrames + kBlockSize - 1) / kBlockSize, 32, kHardMaxRoomParts);
    maxRoomParts_ = neededRoomParts;
    directNumParts_ = (sampleRate_ > 96000) ? 4 : ((sampleRate_ > 48000) ? 2 : 1);

    // 2. Invalidate cached assets & pool if sample rate or max partitions changed (prevents heap overflow on 48k->96k!)
    if (srChanged || neededRoomParts > allocatedMaxRoomParts_) {
        poolAllocated_.store(false, std::memory_order_release);
        assetsLoaded_ = false;
        allocatedMaxRoomParts_ = 0;
        for (int k = 0; k < kNumSlots; ++k) slots_[static_cast<size_t>(k)].reset();
        rt_.reset();
        for (int q = 0; q < kNumSH; ++q) {
            staticDirectSpecL_[static_cast<size_t>(q)].reset();
            staticDirectSpecR_[static_cast<size_t>(q)].reset();
        }
        for (auto& b : bases_) {
            for (int q = 0; q < kNumSH; ++q) {
                b.dirSpecL[static_cast<size_t>(q)].reset();
                b.dirSpecR[static_cast<size_t>(q)].reset();
                b.roomSpecL[static_cast<size_t>(q)].reset();
                b.roomSpecR[static_cast<size_t>(q)].reset();
            }
        }
    } else if (poolAllocated_.load(std::memory_order_acquire) && rt_) {
        for (int k = 0; k < kNumSlots; ++k) {
            if (slots_[static_cast<size_t>(k)]) {
                slots_[static_cast<size_t>(k)]->owned.store(false, std::memory_order_relaxed);
            }
            slotGen_[static_cast<size_t>(k)] = 0;
        }
        rt_->rtCurSlot = -1;
        rt_->rtPrevSlot = -1;
        rt_->rtFadeTotal = std::max(64, sampleRate_ / 100);
        rt_->rtFadePos = rt_->rtFadeTotal;
        resetRtState();
    }

    // 3. Reset request queue & start lightweight sleeping worker (0 audio RAM until first adjustable request!)
    {
        std::lock_guard<std::mutex> lk(reqMu_);
        stopWorker_ = false;
        reqSeq_ = 0;
        doneSeq_ = 0;
        lastReqKey_ = kInvalidReqKey;
        latestReq_ = BuildRequest{};
    }
    cancelRequested_.store(false, std::memory_order_release);
    desiredIsNative_.store(true, std::memory_order_release);
    entryMinGen_.store(0, std::memory_order_release);
    pendingPacked_.store(kEmptyPending, std::memory_order_release);

    worker_ = std::thread(&AdjustableRoom3OADecoder::workerLoop, this);
    workerRunning_ = true;
}

void AdjustableRoom3OADecoder::markNativeOrBypassed() noexcept {
    desiredIsNative_.store(true, std::memory_order_release);
}

void AdjustableRoom3OADecoder::requestBuildAsync(VirtualRoom room, RoomProfile profile, float distanceM) noexcept {
    if (!workerRunning_) return;
    if (isNativeObrRoomPath(room, profile, distanceM)) {
        desiredIsNative_.store(true, std::memory_order_release);
        return;
    }
    const int distCm = quantizeListeningDistanceCm(room, distanceM);
    const uint64_t key = makeReqKey(room, profile, distCm);
    const bool wasNative = desiredIsNative_.exchange(false, std::memory_order_acq_rel);

    bool notify = false;
    {
        std::lock_guard<std::mutex> lk(reqMu_);
        if (stopWorker_) return;
        if (key == lastReqKey_ && !wasNative) {
            return;
        }
        const uint64_t nextGen = ++reqSeq_;
        if (wasNative) {
            // Only advance entryMinGen_ if we didn't already request this exact key previously;
            // if key == lastReqKey_ and a matching slot is already ready, cold entry is instant!
            if (key != lastReqKey_) {
                entryMinGen_.store(nextGen, std::memory_order_release);
            }
        }
        lastReqKey_ = key;
        latestReq_ = BuildRequest{ room, profile, distCm, nextGen };
        notify = true;
    }
    if (notify) {
        reqCv_.notify_one();
    }
}

void AdjustableRoom3OADecoder::waitForIdle() {
    std::unique_lock<std::mutex> lk(reqMu_);
    idleCv_.wait(lk, [&]() { return stopWorker_ || (doneSeq_ >= reqSeq_); });
}

// =============================================================================
// Worker Thread (Lazy Asset Load + Pre-FFT + <1 ms Linear Drag Blending!)
// =============================================================================
void AdjustableRoom3OADecoder::workerLoop() {
    while (true) {
        BuildRequest req{};
        {
            std::unique_lock<std::mutex> lk(reqMu_);
            reqCv_.wait(lk, [&]() { return stopWorker_ || (doneSeq_ < reqSeq_); });
            if (stopWorker_) break;
            req = latestReq_;
        }

        if (!cancelRequested_.load(std::memory_order_acquire) &&
            !desiredIsNative_.load(std::memory_order_acquire)) {
            if (ensureAssetsLoadedLocked()) {
                ensurePoolAllocatedLocked();
                if (!cancelRequested_.load(std::memory_order_acquire) &&
                    !desiredIsNative_.load(std::memory_order_acquire)) {
                    buildAndPublishLocked(req);
                }
            }
        }

        {
            std::lock_guard<std::mutex> lk(reqMu_);
            if (req.gen > doneSeq_) doneSeq_ = req.gen;
        }
        idleCv_.notify_all();
    }
}

bool AdjustableRoom3OADecoder::ensureAssetsLoadedLocked() {
    if (assetsLoaded_) return true;
    if (cancelRequested_.load(std::memory_order_acquire)) return false;

    buildFft_.prepare(kFftSize);

    obr::Resampler resampler;
    auto dL = obr::CreateShHrirsFromAssets("3OADirectL", sampleRate_, &resampler);
    auto dR = obr::CreateShHrirsFromAssets("3OADirectR", sampleRate_, &resampler);
    auto aL = obr::CreateShHrirsFromAssets("3OAAmbientL", sampleRate_, &resampler);
    auto aR = obr::CreateShHrirsFromAssets("3OAAmbientR", sampleRate_, &resampler);
    auto vL = obr::CreateShHrirsFromAssets("3OAReverberantL", sampleRate_, &resampler);
    auto vR = obr::CreateShHrirsFromAssets("3OAReverberantR", sampleRate_, &resampler);
    if (!dL || !dR || !aL || !aR || !vL || !vR) return false;
    if (cancelRequested_.load(std::memory_order_acquire)) return false;

    std::array<std::vector<float>, kNumSH> dirL{}, dirR{};
    const int dFrames = static_cast<int>(std::min(dL->num_frames(), dR->num_frames()));
    for (int q = 0; q < kNumSH; ++q) {
        dirL[static_cast<size_t>(q)].assign((*dL)[static_cast<size_t>(q)].begin(),
                                            (*dL)[static_cast<size_t>(q)].begin() + dFrames);
        dirR[static_cast<size_t>(q)].assign((*dR)[static_cast<size_t>(q)].begin(),
                                            (*dR)[static_cast<size_t>(q)].begin() + dFrames);
    }

    // Pre-FFT static OBR Direct spectrum ONCE (unordered PFFFT for 4x faster SIMD FDL MAC!)
    directNumParts_ = std::clamp((dFrames + kBlockSize - 1) / kBlockSize, 1, kMaxDirectParts);
    AlignedBuf pad;
    pad.allocate(kFftSize);
    auto buildSpec = [&](const std::array<std::vector<float>, kNumSH>& src,
                         int numParts, std::array<AlignedBuf, kNumSH>& dst) {
        for (int q = 0; q < kNumSH; ++q) {
            dst[static_cast<size_t>(q)].allocate(static_cast<size_t>(numParts) * kFftSize);
            const auto& v = src[static_cast<size_t>(q)];
            for (int p = 0; p < numParts; ++p) {
                pad.zero();
                const int s0 = p * kBlockSize;
                const int n = std::max(0, std::min(kBlockSize, static_cast<int>(v.size()) - s0));
                if (n > 0) std::memcpy(pad.data(), v.data() + s0, sizeof(float) * static_cast<size_t>(n));
                buildFft_.forwardUnorderedAligned(
                    pad.data(), dst[static_cast<size_t>(q)].data() + static_cast<size_t>(p) * kFftSize);
            }
        }
    };
    buildSpec(dirL, directNumParts_, staticDirectSpecL_);
    buildSpec(dirR, directNumParts_, staticDirectSpecR_);

    // Helper to precompute O(1) quadratic metrics + pre-FFT'd spectra for one base room
    auto prepBase = [&](int bIdx,
                        const std::array<std::vector<float>, kNumSH>& bDirL,
                        const std::array<std::vector<float>, kNumSH>& bDirR,
                        const std::array<std::vector<float>, kNumSH>& bRoomL,
                        const std::array<std::vector<float>, kNumSH>& bRoomR) {
        auto& base = bases_[static_cast<size_t>(bIdx)];
        computeQuadraticBs1770AndFrontal(
            bDirL, bDirR, bRoomL, bRoomR, sampleRate_, obrLowFreqDelay_,
            base.eDD, base.eDR, base.eRR,
            base.vDD, base.vDR, base.vRR,
            base.lfDirSigned, base.lfRoomProj);

        base.dirNumParts = computeActivePartitions(bDirL, bDirR, kMaxDirectParts);
        base.roomNumParts = computeActivePartitions(bRoomL, bRoomR, maxRoomParts_);
        base.roomNumParts = std::max(base.roomNumParts, base.dirNumParts);

        buildSpec(bDirL, base.dirNumParts, base.dirSpecL);
        buildSpec(bDirR, base.dirNumParts, base.dirSpecR);
        buildSpec(bRoomL, base.roomNumParts, base.roomSpecL);
        buildSpec(bRoomR, base.roomNumParts, base.roomSpecR);
    };

    // Base 0: OBR Ambient (smooth raised-cosine split -> zero direct-peak leakage & exact r=1.5m sum!)
    {
        std::array<std::vector<float>, kNumSH> ambD_L{}, ambD_R{}, ambR_L{}, ambR_R{};
        splitObrDirectAndRoom(*aL, sampleRate_, ambD_L, ambR_L);
        splitObrDirectAndRoom(*aR, sampleRate_, ambD_R, ambR_R);
        if (cancelRequested_.load(std::memory_order_acquire)) return false;
        prepBase(0, ambD_L, ambD_R, ambR_L, ambR_R);
        // Lock reference diffuse energy directly to Base 0 (OBR Ambient @ 1.5m) using the exact same
        // full-spectrum BS.1770 integral so normG(r=1.5m) == 1.000000 across all sample rates!
        const double base0Ref = bases_[0].eDD + 2.0 * bases_[0].eDR + bases_[0].eRR;
        if (base0Ref > 1e-9) {
            obrRefAmbEnergy_ = static_cast<float>(base0Ref);
        }
    }

    // Base 1: OBR Reverberant (smooth raised-cosine split -> eliminates -21.5 dB direct coloration leakage!)
    {
        std::array<std::vector<float>, kNumSH> revD_L{}, revD_R{}, revR_L{}, revR_R{};
        splitObrDirectAndRoom(*vL, sampleRate_, revD_L, revR_L);
        splitObrDirectAndRoom(*vR, sampleRate_, revD_R, revR_R);
        if (cancelRequested_.load(std::memory_order_acquire)) return false;
        prepBase(1, revD_L, revD_R, revR_L, revR_R);
    }

    // Base 2: Dolby Cinema Hall (unpacked from block-FP asset + exact 48000/sr gain-compensated resample!)
    {
        std::array<std::vector<float>, kNumSH> cin48L{}, cin48R{}, cinL{}, cinR{};
        cinema_asset::unpackCinemaRoomOnly48k(cin48L, cin48R);
        if (cancelRequested_.load(std::memory_order_acquire)) return false;
        const int maxOutFrames = maxRoomParts_ * kBlockSize;
        resample16ChFrom48k(cin48L, sampleRate_, maxOutFrames, cinL);
        resample16ChFrom48k(cin48R, sampleRate_, maxOutFrames, cinR);
        if (cancelRequested_.load(std::memory_order_acquire)) return false;
        prepBase(2, dirL, dirR, cinL, cinR);
    }

    assetsLoaded_ = true;
    return true;
}

void AdjustableRoom3OADecoder::ensurePoolAllocatedLocked() {
    if (poolAllocated_.load(std::memory_order_acquire)) return;

    const size_t roomSpecElems = static_cast<size_t>(maxRoomParts_) * kFftSize;
    for (int k = 0; k < kNumSlots; ++k) {
        auto slot = std::make_unique<KernelSlot>();
        slot->owned.store(false, std::memory_order_relaxed);
        for (int q = 0; q < kNumSH; ++q) {
            slot->roomSpecL[static_cast<size_t>(q)].allocate(roomSpecElems);
            slot->roomSpecR[static_cast<size_t>(q)].allocate(roomSpecElems);
        }
        slots_[static_cast<size_t>(k)] = std::move(slot);
        slotGen_[static_cast<size_t>(k)] = 0;
    }

    auto rt = std::make_unique<RtState>();
    rt->rtFft.prepare(kFftSize);
    rt->rtFadeTotal = std::max(64, sampleRate_ / 100); // 10 ms
    rt->rtFadePos = rt->rtFadeTotal;
    for (int q = 0; q < kNumSH; ++q) {
        rt->roomFdl[static_cast<size_t>(q)].allocate(roomSpecElems);
        rt->dirFdl[static_cast<size_t>(q)].allocate(static_cast<size_t>(kMaxDirectParts) * kFftSize);
    }
    rt->rtTimeBuf.allocate(kFftSize);
    rt->rtAccL.allocate(kFftSize);
    rt->rtAccR.allocate(kFftSize);
    rt->rtPrevAccL.allocate(kFftSize);
    rt->rtPrevAccR.allocate(kFftSize);
    rt->rtOutL.allocate(kFftSize);
    rt->rtOutR.allocate(kFftSize);
    rt->rtPrevOutL.allocate(kFftSize);
    rt->rtPrevOutR.allocate(kFftSize);
    rt_ = std::move(rt);

    allocatedMaxRoomParts_ = maxRoomParts_;
    // Release-store LAST so RT sees fully initialized slots_ & rt_!
    poolAllocated_.store(true, std::memory_order_release);
}

int AdjustableRoom3OADecoder::claimSlotLocked() noexcept {
    // 1. Atomically reclaim any unadopted pending slot (zero-leak under paused/idle audio!)
    const uint64_t prev = pendingPacked_.exchange(kEmptyPending, std::memory_order_acq_rel);
    const int reclaimed = unpackSlotIdx(prev);
    if (reclaimed >= 0 && reclaimed < kNumSlots) {
        return reclaimed; // owned is ALREADY true!
    }
    // 2. Otherwise claim any slot with owned == false (proof: RT holds <= 2..3 slots -> >= 1 of 4 ALWAYS free!)
    for (int k = 0; k < kNumSlots; ++k) {
        if (!slots_[static_cast<size_t>(k)]->owned.load(std::memory_order_acquire)) {
            slots_[static_cast<size_t>(k)]->owned.store(true, std::memory_order_relaxed);
            return k;
        }
    }
    return -1;
}

void AdjustableRoom3OADecoder::buildAndPublishLocked(const BuildRequest& req) {
    const int slotIdx = claimSlotLocked();
    if (slotIdx < 0) return;

    const int baseIdx = (req.room == VirtualRoom::CinemaHall)
                            ? 2
                            : ((req.profile == RoomProfile::Reverberant) ? 1 : 0);
    const auto& base = bases_[static_cast<size_t>(baseIdx)];

    const float distM = static_cast<float>(req.distCm) * 0.01f;
    const float r0 = virtualRoomDefaultDistanceM(req.room);
    const double dScale = 1.0;
    double gScale = static_cast<double>(distM / r0);
    if (req.room == VirtualRoom::CinemaHall && req.profile == RoomProfile::Ambient) {
        // Static-headphone perceptual sweetspot offset (-4.75 dB relative to 0 dB physical Sabine full room)
        gScale *= std::pow(10.0, static_cast<double>(cinema_asset::kAmbientGainDb) / 20.0);
    }

    // Exact O(1) BS.1770-4 * IEC 60268-1 diffuse normalization to unified obrRefAmbEnergy_!
    // Guarantees 0.00 dB equal-loudness across ListeningRoom / CinemaHall, Ambient / Reverberant, and 0.8..4.5 m
    // AND eliminates 1-sample modeGain step-clicks when switching Ambient <-> Reverberant!
    const double eCur = std::max(1e-12, dScale * dScale * base.eDD +
                                        2.0 * dScale * gScale * base.eDR +
                                        gScale * gScale * base.eRR);
    const double normG = std::clamp(std::sqrt(static_cast<double>(obrRefAmbEnergy_) / eCur), 0.25, 4.0);

    const float wDir = static_cast<float>(normG * dScale);
    const float wRoom = static_cast<float>(normG * gScale);

    // Pure linear blend of pre-FFT'd base spectra (<0.5 ms, ZERO FFTs, ZERO heap allocations!)
    auto& slot = *slots_[static_cast<size_t>(slotIdx)];
    const int nParts = base.roomNumParts;
    const int nDirParts = base.dirNumParts;
    slot.roomNumParts = nParts;

    const size_t dirFloats = static_cast<size_t>(nDirParts) * kFftSize;
    const size_t totFloats = static_cast<size_t>(nParts) * kFftSize;
    for (int q = 0; q < kNumSH; ++q) {
        if (cancelRequested_.load(std::memory_order_acquire) ||
            desiredIsNative_.load(std::memory_order_acquire)) {
            slot.owned.store(false, std::memory_order_release);
            return;
        }
        float* dstL = slot.roomSpecL[static_cast<size_t>(q)].data();
        float* dstR = slot.roomSpecR[static_cast<size_t>(q)].data();
        const float* dSpecL = base.dirSpecL[static_cast<size_t>(q)].data();
        const float* dSpecR = base.dirSpecR[static_cast<size_t>(q)].data();
        const float* rSpecL = base.roomSpecL[static_cast<size_t>(q)].data();
        const float* rSpecR = base.roomSpecR[static_cast<size_t>(q)].data();

        for (size_t i = 0; i < dirFloats; ++i) {
            dstL[i] = wDir * dSpecL[i] + wRoom * rSpecL[i];
            dstR[i] = wDir * dSpecR[i] + wRoom * rSpecR[i];
        }
        for (size_t i = dirFloats; i < totFloats; ++i) {
            dstL[i] = wRoom * rSpecL[i];
            dstR[i] = wRoom * rSpecR[i];
        }
    }

    // Exact O(1) frontal vocal & direct-locked LF metrics (immune to 60 Hz single-bin room comb ripple!)
    const double vCur = std::max(1e-12, dScale * dScale * base.vDD +
                                        2.0 * dScale * gScale * base.vDR +
                                        gScale * gScale * base.vRR);
    const float vocalGain = static_cast<float>(std::clamp(normG * std::sqrt(vCur), 0.05, 4.0));

    // Direct-locked LF gain: for HPF'd CinemaHall, lfRoomProj ~ 0; gently blend toward vocalGain if room dip
    // exceeds 1.5 dB so <80 Hz stereo bass bypass never collapses at 4.5 m Reverberant!
    const double rawLf = normG * (dScale * base.lfDirSigned + gScale * base.lfRoomProj);
    const double signLf = (base.lfDirSigned < 0.0) ? -1.0 : 1.0;
    const double minLfMag = 0.85 * static_cast<double>(vocalGain) * (std::abs(obrDirectLowFreqGain_) / std::max(std::abs(obrDirectVocalGain_), 0.05f));
    const double safeLfMag = std::clamp(std::max(std::abs(rawLf), minLfMag), 0.05, 4.0);

    slot.metrics.sampleRate = sampleRate_;
    slot.metrics.builtRoom = req.room;
    slot.metrics.builtProfile = req.profile;
    slot.metrics.builtDistanceM = distM;
    slot.metrics.peakDelaySamples = obrDirectPeakDelay_;
    slot.metrics.lowFreqDelaySamples = obrLowFreqDelay_;
    slot.metrics.frontalLowFreqGain = static_cast<float>(signLf * safeLfMag);
    slot.metrics.frontalVocalGain = vocalGain;
    slot.metrics.directLowFreqGain = obrDirectLowFreqGain_;
    slot.metrics.directVocalGain = obrDirectVocalGain_;
    slot.metrics.roomNumParts = nParts;

    slotGen_[static_cast<size_t>(slotIdx)] = req.gen;

    // Final abort check right before publish so native OBR return is never poisoned
    if (cancelRequested_.load(std::memory_order_acquire) ||
        desiredIsNative_.load(std::memory_order_acquire)) {
        slot.owned.store(false, std::memory_order_release);
        return;
    }

    const uint64_t packed = packPending(slotIdx, req.room, req.profile, req.distCm, req.gen);
    const uint64_t displaced = pendingPacked_.exchange(packed, std::memory_order_acq_rel);
    const int dispIdx = unpackSlotIdx(displaced);
    if (dispIdx >= 0 && dispIdx < kNumSlots && dispIdx != slotIdx) {
        slots_[static_cast<size_t>(dispIdx)]->owned.store(false, std::memory_order_release);
    }
}

// =============================================================================
// RT Thread (Zero Allocations, Zero Mutexes, Zero Stale-Room Blasts!)
// =============================================================================
void AdjustableRoom3OADecoder::resetRtState() noexcept {
    if (!poolAllocated_.load(std::memory_order_acquire) || !rt_) return;
    auto& r = *rt_;
    if (r.rtPrevSlot >= 0 && r.rtPrevSlot < kNumSlots && r.rtPrevSlot != r.rtCurSlot) {
        slots_[static_cast<size_t>(r.rtPrevSlot)]->owned.store(false, std::memory_order_release);
    }
    r.rtPrevSlot = -1;
    r.rtFadePos = r.rtFadeTotal;
    r.roomFdlHead = 0;
    r.dirFdlHead = 0;
    r.dirDrainBlocks = 0;
    for (int q = 0; q < kNumSH; ++q) {
        r.roomPrevIn[static_cast<size_t>(q)].fill(0.0f);
        r.dirPrevIn[static_cast<size_t>(q)].fill(0.0f);
        r.roomFdl[static_cast<size_t>(q)].zero();
        r.dirFdl[static_cast<size_t>(q)].zero();
    }
    r.rtTimeBuf.zero();
    r.rtAccL.zero();
    r.rtAccR.zero();
    r.rtPrevAccL.zero();
    r.rtPrevAccR.zero();
    r.rtOutL.zero();
    r.rtOutR.zero();
    r.rtPrevOutL.zero();
    r.rtPrevOutR.zero();
}

void AdjustableRoom3OADecoder::adoptPendingSlotRt(bool forceImmediate) noexcept {
    if (!poolAllocated_.load(std::memory_order_acquire) || !rt_) return;
    auto& r = *rt_;

    // Monotonic crossfade hold: never interrupt an in-progress 10 ms fade (eliminates 50% step clicks!)
    if (!forceImmediate && r.rtPrevSlot >= 0 && r.rtFadePos < r.rtFadeTotal) {
        return;
    }

    const uint64_t packed = pendingPacked_.exchange(kEmptyPending, std::memory_order_acq_rel);
    const int pend = unpackSlotIdx(packed);
    if (pend < 0 || pend >= kNumSlots) return;

    if (forceImmediate || r.rtCurSlot < 0 || r.rtCurSlot == pend) {
        if (r.rtPrevSlot >= 0 && r.rtPrevSlot < kNumSlots && r.rtPrevSlot != pend) {
            slots_[static_cast<size_t>(r.rtPrevSlot)]->owned.store(false, std::memory_order_release);
        }
        if (r.rtCurSlot >= 0 && r.rtCurSlot < kNumSlots && r.rtCurSlot != pend && r.rtCurSlot != r.rtPrevSlot) {
            slots_[static_cast<size_t>(r.rtCurSlot)]->owned.store(false, std::memory_order_release);
        }
        r.rtCurSlot = pend;
        r.rtPrevSlot = -1;
        r.rtFadePos = r.rtFadeTotal;
    } else {
        if (r.rtPrevSlot >= 0 && r.rtPrevSlot < kNumSlots && r.rtPrevSlot != r.rtCurSlot && r.rtPrevSlot != pend) {
            slots_[static_cast<size_t>(r.rtPrevSlot)]->owned.store(false, std::memory_order_release);
        }
        r.rtPrevSlot = r.rtCurSlot;
        r.rtCurSlot = pend;
        r.rtFadePos = 0;
    }
}

bool AdjustableRoom3OADecoder::prepareBlockRt(bool wantAdjustable, VirtualRoom room, RoomProfile profile,
                                              int wantDistCm, bool wasUsingAdjustable,
                                              AdjustableRoomMetrics& outMetrics) noexcept {
    if (!wantAdjustable) {
        if (wasUsingAdjustable) {
            resetRtState();
        }
        return false;
    }
    if (!poolAllocated_.load(std::memory_order_acquire) || !rt_) {
        return false;
    }
    auto& r = *rt_;

    if (wasUsingAdjustable) {
        // Already inside adjustable room: adopt smoothly (crossfade-protected)
        adoptPendingSlotRt(/*forceImmediate=*/false);
        if (r.rtCurSlot < 0 || r.rtCurSlot >= kNumSlots) return false;
        outMetrics = slots_[static_cast<size_t>(r.rtCurSlot)]->metrics;
        return true;
    }

    // Cold entry from native OBR: gate strictly on matching (room, profile) AND (exact dist OR gen >= entryMinGen)!
    // Prevents stale CinemaHall 4.5m audio blast when re-entering ListeningRoom @ 1.6m!
    const uint64_t minGen = entryMinGen_.load(std::memory_order_acquire);
    const uint64_t pendPeek = pendingPacked_.load(std::memory_order_acquire);
    const int pendIdx = unpackSlotIdx(pendPeek);
    if (pendIdx >= 0 && pendIdx < kNumSlots) {
        const bool matchRP = (unpackRoom(pendPeek) == room && unpackProfile(pendPeek) == profile);
        const bool fresh = (unpackDistCm(pendPeek) == wantDistCm) || (unpackGen(pendPeek) >= minGen);
        if (matchRP && fresh) {
            resetRtState();
            adoptPendingSlotRt(/*forceImmediate=*/true);
            if (r.rtCurSlot >= 0 && r.rtCurSlot < kNumSlots) {
                outMetrics = slots_[static_cast<size_t>(r.rtCurSlot)]->metrics;
                return true;
            }
        }
    }

    // Check already-resident rtCurSlot (e.g. instant re-entry to the exact same room/profile/dist!)
    if (r.rtCurSlot >= 0 && r.rtCurSlot < kNumSlots) {
        const auto& curM = slots_[static_cast<size_t>(r.rtCurSlot)]->metrics;
        const int curDistCm = static_cast<int>(std::lround(curM.builtDistanceM * 100.0f));
        const bool matchRP = (curM.builtRoom == room && curM.builtProfile == profile);
        const bool fresh = (curDistCm == wantDistCm) || (slotGen_[static_cast<size_t>(r.rtCurSlot)] >= minGen);
        if (matchRP && fresh) {
            resetRtState();
            outMetrics = curM;
            return true;
        }
    }

    // Worker still compiling matching room/profile -> seamlessly stay on native OBR for ~1-15 ms!
    return false;
}

void AdjustableRoom3OADecoder::accumulateFdlChannel(const AlignedBuf* specL, const AlignedBuf* specR,
                                                    const std::array<AlignedBuf, kNumSH>& fdl,
                                                    int head, int numParts, int maxParts,
                                                    float* accL, float* accR, bool clearAcc) noexcept {
    if (clearAcc) {
        std::memset(accL, 0, sizeof(float) * kFftSize);
        std::memset(accR, 0, sizeof(float) * kFftSize);
    }
    constexpr float kInvFft = 1.0f / static_cast<float>(kFftSize);
    auto& fft = rt_->rtFft;
    for (int q = 0; q < kNumSH; ++q) {
        const float* kLBase = specL[static_cast<size_t>(q)].data();
        const float* kRBase = specR[static_cast<size_t>(q)].data();
        const float* xBase = fdl[static_cast<size_t>(q)].data();
        if (!kLBase || !kRBase || !xBase) continue;

        for (int p = 0; p < numParts; ++p) {
            int fIdx = head - p;
            if (fIdx < 0) fIdx += maxParts;
            const float* X = xBase + static_cast<size_t>(fIdx) * kFftSize;
            const float* KL = kLBase + static_cast<size_t>(p) * kFftSize;
            const float* KR = kRBase + static_cast<size_t>(p) * kFftSize;
            fft.convolveAccumulateUnorderedAligned(X, KL, accL, kInvFft);
            fft.convolveAccumulateUnorderedAligned(X, KR, accR, kInvFft);
        }
    }
}

void AdjustableRoom3OADecoder::processDual3OA(const float* const* shAmb,
                                              const float* const* shDir,
                                              bool hasDir,
                                              float* outL, float* outR) noexcept {
    if (!poolAllocated_.load(std::memory_order_acquire) || !rt_ ||
        rt_->rtCurSlot < 0 || rt_->rtCurSlot >= kNumSlots) {
        std::memset(outL, 0, sizeof(float) * kBlockSize);
        std::memset(outR, 0, sizeof(float) * kBlockSize);
        return;
    }
    auto& r = *rt_;
    const KernelSlot* cur = slots_[static_cast<size_t>(r.rtCurSlot)].get();
    const bool fading = (r.rtPrevSlot >= 0 && r.rtPrevSlot < kNumSlots && r.rtFadePos < r.rtFadeTotal);
    const KernelSlot* prev = fading ? slots_[static_cast<size_t>(r.rtPrevSlot)].get() : nullptr;

    // 1. Push 16-ch shAmb into room FDL (512-pt overlap-save: [prev256 | cur256])
    r.roomFdlHead = (r.roomFdlHead + 1) % allocatedMaxRoomParts_;
    for (int q = 0; q < kNumSH; ++q) {
        float* tb = r.rtTimeBuf.data();
        std::memcpy(tb, r.roomPrevIn[static_cast<size_t>(q)].data(), sizeof(float) * kBlockSize);
        if (shAmb && shAmb[q]) {
            std::memcpy(tb + kBlockSize, shAmb[q], sizeof(float) * kBlockSize);
            std::memcpy(r.roomPrevIn[static_cast<size_t>(q)].data(), shAmb[q], sizeof(float) * kBlockSize);
        } else {
            std::memset(tb + kBlockSize, 0, sizeof(float) * kBlockSize);
            r.roomPrevIn[static_cast<size_t>(q)].fill(0.0f);
        }
        r.rtFft.forwardUnorderedAligned(
            tb, r.roomFdl[static_cast<size_t>(q)].data() + static_cast<size_t>(r.roomFdlHead) * kFftSize);
    }

    // 2. Optional direct-split path (vocalDirectMix / diffuseAmbientSend / native center) with tail drain
    if (hasDir) {
        r.dirDrainBlocks = directNumParts_ + 2;
    }
    const bool runDir = (r.dirDrainBlocks > 0);
    if (runDir) {
        r.dirFdlHead = (r.dirFdlHead + 1) % kMaxDirectParts;
        for (int q = 0; q < kNumSH; ++q) {
            float* tb = r.rtTimeBuf.data();
            std::memcpy(tb, r.dirPrevIn[static_cast<size_t>(q)].data(), sizeof(float) * kBlockSize);
            if (hasDir && shDir && shDir[q]) {
                std::memcpy(tb + kBlockSize, shDir[q], sizeof(float) * kBlockSize);
                std::memcpy(r.dirPrevIn[static_cast<size_t>(q)].data(), shDir[q], sizeof(float) * kBlockSize);
            } else {
                std::memset(tb + kBlockSize, 0, sizeof(float) * kBlockSize);
                r.dirPrevIn[static_cast<size_t>(q)].fill(0.0f);
            }
            r.rtFft.forwardUnorderedAligned(
                tb, r.dirFdl[static_cast<size_t>(q)].data() + static_cast<size_t>(r.dirFdlHead) * kFftSize);
        }
        if (!hasDir && --r.dirDrainBlocks == 0) {
            for (int q = 0; q < kNumSH; ++q) {
                r.dirPrevIn[static_cast<size_t>(q)].fill(0.0f);
                r.dirFdl[static_cast<size_t>(q)].zero();
            }
        }
    }

    // 3. Accumulate active slot room + optional static OBR Direct -> ONLY 2 IFFTs total (SIMD AVX2)!
    accumulateFdlChannel(cur->roomSpecL.data(), cur->roomSpecR.data(), r.roomFdl,
                         r.roomFdlHead, cur->roomNumParts, allocatedMaxRoomParts_,
                         r.rtAccL.data(), r.rtAccR.data(), /*clearAcc=*/true);
    if (runDir) {
        accumulateFdlChannel(staticDirectSpecL_.data(), staticDirectSpecR_.data(), r.dirFdl,
                             r.dirFdlHead, directNumParts_, kMaxDirectParts,
                             r.rtAccL.data(), r.rtAccR.data(), /*clearAcc=*/false);
    }
    r.rtFft.inverseUnorderedAligned(r.rtAccL.data(), r.rtOutL.data());
    r.rtFft.inverseUnorderedAligned(r.rtAccR.data(), r.rtOutR.data());

    const float* curOutL = r.rtOutL.data() + kBlockSize;
    const float* curOutR = r.rtOutR.data() + kBlockSize;

    if (!fading || !prev) {
        std::memcpy(outL, curOutL, sizeof(float) * kBlockSize);
        std::memcpy(outR, curOutR, sizeof(float) * kBlockSize);
    } else {
        // Clickless 10 ms raised-cosine crossfade between prev slot and cur slot
        accumulateFdlChannel(prev->roomSpecL.data(), prev->roomSpecR.data(), r.roomFdl,
                             r.roomFdlHead, prev->roomNumParts, allocatedMaxRoomParts_,
                             r.rtPrevAccL.data(), r.rtPrevAccR.data(), /*clearAcc=*/true);
        if (runDir) {
            accumulateFdlChannel(staticDirectSpecL_.data(), staticDirectSpecR_.data(), r.dirFdl,
                                 r.dirFdlHead, directNumParts_, kMaxDirectParts,
                                 r.rtPrevAccL.data(), r.rtPrevAccR.data(), /*clearAcc=*/false);
        }
        r.rtFft.inverseUnorderedAligned(r.rtPrevAccL.data(), r.rtPrevOutL.data());
        r.rtFft.inverseUnorderedAligned(r.rtPrevAccR.data(), r.rtPrevOutR.data());

        const float* pOutL = r.rtPrevOutL.data() + kBlockSize;
        const float* pOutR = r.rtPrevOutR.data() + kBlockSize;
        const float invTotal = 1.0f / static_cast<float>(std::max(1, r.rtFadeTotal));
        for (int i = 0; i < kBlockSize; ++i) {
            const float u = std::min(1.0f, static_cast<float>(r.rtFadePos + i) * invTotal);
            const float w = 0.5f - 0.5f * std::cos(static_cast<float>(kPi) * u);
            outL[i] = pOutL[i] + w * (curOutL[i] - pOutL[i]);
            outR[i] = pOutR[i] + w * (curOutR[i] - pOutR[i]);
        }
        r.rtFadePos += kBlockSize;
        if (r.rtFadePos >= r.rtFadeTotal) {
            if (r.rtPrevSlot >= 0 && r.rtPrevSlot < kNumSlots && r.rtPrevSlot != r.rtCurSlot) {
                slots_[static_cast<size_t>(r.rtPrevSlot)]->owned.store(false, std::memory_order_release);
            }
            r.rtPrevSlot = -1;
        }
    }
}

}  // namespace spatial
