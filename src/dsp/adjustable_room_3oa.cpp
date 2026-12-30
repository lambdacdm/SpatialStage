#include "dsp/adjustable_room_3oa.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>

#include "dsp/cinema_room_asset.h"
#include "dsp/concert_room_asset.h"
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
// plus 200-4000 Hz 1/f frontal vocal & 60 Hz direct-locked LF metrics (uncapped nFft up to 262144
// so 96/192 kHz ConcertHall IRs are measured with zero tail truncation!).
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
    while (nFft < maxLen && nFft < 262144) nFft <<= 1;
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

    // Free transient horizontal FFT arrays early before frontal 0-deg computation
    for (int q = 0; q < kNumSH; ++q) {
        spDAll[q].clear(); spDAll[q].shrink_to_fit();
        spRAll[q].clear(); spRAll[q].shrink_to_fit();
    }

    // Exact full-spectrum BS.1770-4 * IEC 60268-1 music-weighted log-frequency integration (df/f = 1/k)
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
        const int nd = std::min(static_cast<int>(std::min(dirL[q].size(), dirR[q].size())), nFft);
        for (int n = 0; n < nd; ++n) {
            frontD[static_cast<size_t>(n)] += static_cast<float>(0.5 * y * (double(dirL[q][static_cast<size_t>(n)]) +
                                                                            double(dirR[q][static_cast<size_t>(n)])));
        }
        const int nr = std::min(static_cast<int>(std::min(roomL[q].size(), roomR[q].size())), nFft);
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
    outLfRoomProj = rRe60 * refC + rIm60 * refS;
}

// Smooth raised-cosine temporal split of an OBR room BRIR into pure direct [0..s1] + pure room [s0..end].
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

    // Exact sh_hrir_creator.cc filter gain compensation (48000 / targetSampleRate)
    const float gainComp = 48000.0f / static_cast<float>(targetSampleRate);
    const int nKeep = std::min(static_cast<int>(outFramesRaw), maxOutFrames);
    const bool truncated = (static_cast<int>(outFramesRaw) > maxOutFrames);
    const int fadeN = truncated ? std::min(nKeep / 4, std::max(64, targetSampleRate / 20)) : 0; // 50 ms taper if capped @ 192k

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

// Compute active non-silent partition count inside [startSample .. startSample + maxParts*partSize) (-75 dB floor).
int computeActivePartitionsRange(const std::array<std::vector<float>, kNumSH>& shL,
                                 const std::array<std::vector<float>, kNumSH>& shR,
                                 int startSample, int partSize, int maxParts, int minParts) {
    int maxLen = 0;
    float peak = 0.0f;
    for (int q = 0; q < kNumSH; ++q) {
        maxLen = std::max(maxLen, static_cast<int>(shL[static_cast<size_t>(q)].size()));
        maxLen = std::max(maxLen, static_cast<int>(shR[static_cast<size_t>(q)].size()));
        for (float v : shL[static_cast<size_t>(q)]) peak = std::max(peak, std::abs(v));
        for (float v : shR[static_cast<size_t>(q)]) peak = std::max(peak, std::abs(v));
    }
    if (maxLen <= startSample || peak <= 1e-9f) return minParts;
    const int avail = maxLen - startSample;
    const int rawParts = std::clamp((avail + partSize - 1) / partSize, minParts, maxParts);
    const float thresh = peak * 1.585e-5f; // -96 dB below full-IR peak (keeps full smooth cosine end-fade intact!)
    for (int p = rawParts - 1; p >= minParts; --p) {
        const int s0 = startSample + p * partSize;
        const int s1 = s0 + partSize;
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
    return minParts;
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
    publishedPeakDelaySamples_.store(obrDirectPeakDelay_, std::memory_order_release);
    obrLowFreqDelay_ = obrPool.measuredLowFreqDelay();
    obrDirectLowFreqGain_ = obrPool.roomCal(RoomProfile::Direct).frontalLowFreqGain;
    obrDirectVocalGain_ = obrPool.roomCal(RoomProfile::Direct).frontalVocalGain;

    // Pre-size Stage 2 tailFdl from max(Cinema, Concert) so lazy ConcertHall load NEVER reallocates RT buffers!
    const int maxAssetFrames48k = std::max(cinema_asset::kNumFrames, concert_asset::kNumFrames);
    const int scaledMaxFrames = (sampleRate_ == 48000)
        ? maxAssetFrames48k
        : (static_cast<int>(std::ceil(static_cast<double>(maxAssetFrames48k) *
                                      static_cast<double>(sampleRate_) / 48000.0)) + 64);
    const int tailFrames = std::max(0, scaledMaxFrames - kTailStartSample);
    const int neededTailParts = std::clamp((tailFrames + kTailBlockSize - 1) / kTailBlockSize, 1, kHardMaxTailParts);
    maxTailParts_ = neededTailParts;
    directNumParts_ = (sampleRate_ > 96000) ? 4 : ((sampleRate_ > 48000) ? 2 : 1);

    // 2. Full invalidation on sample-rate or tail-depth change (prevents 48k->96k stale/null tail bugs!)
    if (srChanged || neededTailParts > allocatedMaxTailParts_) {
        poolAllocated_.store(false, std::memory_order_release);
        baseAssetsLoaded_ = false;
        cinemaBaseLoaded_ = false;
        concertBaseLoaded_ = false;
        allocatedMaxTailParts_ = 0;
        for (int k = 0; k < kNumSlots; ++k) slots_[static_cast<size_t>(k)].reset();
        rt_.reset();
        for (int q = 0; q < kNumSH; ++q) {
            obrDirTimeL_[static_cast<size_t>(q)].clear();
            obrDirTimeR_[static_cast<size_t>(q)].clear();
            staticDirectSpecL_[static_cast<size_t>(q)].reset();
            staticDirectSpecR_[static_cast<size_t>(q)].reset();
        }
        for (auto& b : bases_) {
            b.dirNumParts = 2;
            b.headRoomNumParts = kHeadParts;
            b.tailNumParts = 0;
            for (int q = 0; q < kNumSH; ++q) {
                b.dirSpecL[static_cast<size_t>(q)].reset();
                b.dirSpecR[static_cast<size_t>(q)].reset();
                b.headRoomSpecL[static_cast<size_t>(q)].reset();
                b.headRoomSpecR[static_cast<size_t>(q)].reset();
                b.tailSpecL[static_cast<size_t>(q)].reset();
                b.tailSpecR[static_cast<size_t>(q)].reset();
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
        rt_->rtStagedSlot = -1;
        rt_->rtTailBase = -1;
        rt_->tailStageState = TailStageState::Idle;
        rt_->tailStageReady = false;
        rt_->rtFadeTotal = std::clamp(sampleRate_ / 100, 64, kTailBlockSize);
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
        if (wasNative && key != lastReqKey_) {
            entryMinGen_.store(nextGen, std::memory_order_release);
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
// Worker Thread (Lazy Asset Load + Pre-FFT + <0.15 ms Head Drag Blending!)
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
            bool ready = ensureBaseAssetsLoadedLocked();
            if (ready) {
                ensurePoolAllocatedLocked();
                if (req.room == VirtualRoom::CinemaHall) {
                    ready = ensureCinemaBaseLoadedLocked();
                } else if (req.room == VirtualRoom::ConcertHall) {
                    ready = ensureConcertBaseLoadedLocked();
                }
                if (ready &&
                    !cancelRequested_.load(std::memory_order_acquire) &&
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

void AdjustableRoom3OADecoder::prepBaseLocked(int bIdx,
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

    base.dirNumParts = computeActivePartitionsRange(bDirL, bDirR, 0, kBlockSize, kMaxDirectParts, 1);
    base.headRoomNumParts = computeActivePartitionsRange(bRoomL, bRoomR, 0, kBlockSize, kHeadParts, 1);
    base.headRoomNumParts = std::max(base.headRoomNumParts, base.dirNumParts);

    // ALWAYS slice Stage 2 tail at exact kTailStartSample = 4096 (NEVER from pruned headRoomNumParts!)
    base.tailNumParts = computeActivePartitionsRange(
        bRoomL, bRoomR, kTailStartSample, kTailBlockSize, maxTailParts_, 0);

    AlignedBuf padHead;
    padHead.allocate(kFftSize);
    auto buildHeadSpec = [&](const std::array<std::vector<float>, kNumSH>& src,
                             int numParts, std::array<AlignedBuf, kNumSH>& dst) {
        for (int q = 0; q < kNumSH; ++q) {
            dst[static_cast<size_t>(q)].allocate(static_cast<size_t>(numParts) * kFftSize);
            const auto& v = src[static_cast<size_t>(q)];
            for (int p = 0; p < numParts; ++p) {
                padHead.zero();
                const int s0 = p * kBlockSize;
                const int n = std::max(0, std::min(kBlockSize, static_cast<int>(v.size()) - s0));
                if (n > 0) std::memcpy(padHead.data(), v.data() + s0, sizeof(float) * static_cast<size_t>(n));
                buildHeadFft_.forwardUnorderedAligned(
                    padHead.data(), dst[static_cast<size_t>(q)].data() + static_cast<size_t>(p) * kFftSize);
            }
        }
    };
    buildHeadSpec(bDirL, base.dirNumParts, base.dirSpecL);
    buildHeadSpec(bDirR, base.dirNumParts, base.dirSpecR);
    buildHeadSpec(bRoomL, base.headRoomNumParts, base.headRoomSpecL);
    buildHeadSpec(bRoomR, base.headRoomNumParts, base.headRoomSpecR);

    if (base.tailNumParts > 0) {
        AlignedBuf padTail;
        padTail.allocate(kTailFftSize);
        auto buildTailSpec = [&](const std::array<std::vector<float>, kNumSH>& src,
                                 std::array<AlignedBuf, kNumSH>& dst) {
            for (int q = 0; q < kNumSH; ++q) {
                dst[static_cast<size_t>(q)].allocate(static_cast<size_t>(base.tailNumParts) * kTailFftSize);
                const auto& v = src[static_cast<size_t>(q)];
                for (int p = 0; p < base.tailNumParts; ++p) {
                    padTail.zero();
                    const int s0 = kTailStartSample + p * kTailBlockSize;
                    const int n = std::max(0, std::min(kTailBlockSize, static_cast<int>(v.size()) - s0));
                    if (n > 0) std::memcpy(padTail.data(), v.data() + s0, sizeof(float) * static_cast<size_t>(n));
                    buildTailFft_.forwardUnorderedAligned(
                        padTail.data(), dst[static_cast<size_t>(q)].data() + static_cast<size_t>(p) * kTailFftSize);
                }
            }
        };
        buildTailSpec(bRoomL, base.tailSpecL);
        buildTailSpec(bRoomR, base.tailSpecR);
    } else {
        for (int q = 0; q < kNumSH; ++q) {
            base.tailSpecL[static_cast<size_t>(q)].reset();
            base.tailSpecR[static_cast<size_t>(q)].reset();
        }
    }
}

bool AdjustableRoom3OADecoder::ensureBaseAssetsLoadedLocked() {
    if (baseAssetsLoaded_) return true;
    if (cancelRequested_.load(std::memory_order_acquire)) return false;

    buildHeadFft_.prepare(kFftSize);
    buildTailFft_.prepare(kTailFftSize);

    obr::Resampler resampler;
    auto dL = obr::CreateShHrirsFromAssets("3OADirectL", sampleRate_, &resampler);
    auto dR = obr::CreateShHrirsFromAssets("3OADirectR", sampleRate_, &resampler);
    auto aL = obr::CreateShHrirsFromAssets("3OAAmbientL", sampleRate_, &resampler);
    auto aR = obr::CreateShHrirsFromAssets("3OAAmbientR", sampleRate_, &resampler);
    auto vL = obr::CreateShHrirsFromAssets("3OAReverberantL", sampleRate_, &resampler);
    auto vR = obr::CreateShHrirsFromAssets("3OAReverberantR", sampleRate_, &resampler);
    if (!dL || !dR || !aL || !aR || !vL || !vR) return false;
    if (cancelRequested_.load(std::memory_order_acquire)) return false;

    const int dFrames = static_cast<int>(std::min(dL->num_frames(), dR->num_frames()));
    for (int q = 0; q < kNumSH; ++q) {
        obrDirTimeL_[static_cast<size_t>(q)].assign((*dL)[static_cast<size_t>(q)].begin(),
                                                    (*dL)[static_cast<size_t>(q)].begin() + dFrames);
        obrDirTimeR_[static_cast<size_t>(q)].assign((*dR)[static_cast<size_t>(q)].begin(),
                                                    (*dR)[static_cast<size_t>(q)].begin() + dFrames);
    }

    // Pre-FFT static OBR Direct spectrum ONCE
    directNumParts_ = std::clamp((dFrames + kBlockSize - 1) / kBlockSize, 1, kMaxDirectParts);
    AlignedBuf pad;
    pad.allocate(kFftSize);
    for (int q = 0; q < kNumSH; ++q) {
        staticDirectSpecL_[static_cast<size_t>(q)].allocate(static_cast<size_t>(directNumParts_) * kFftSize);
        staticDirectSpecR_[static_cast<size_t>(q)].allocate(static_cast<size_t>(directNumParts_) * kFftSize);
        for (int p = 0; p < directNumParts_; ++p) {
            const int s0 = p * kBlockSize;
            const int nL = std::max(0, std::min(kBlockSize, static_cast<int>(obrDirTimeL_[static_cast<size_t>(q)].size()) - s0));
            pad.zero();
            if (nL > 0) std::memcpy(pad.data(), obrDirTimeL_[static_cast<size_t>(q)].data() + s0, sizeof(float) * static_cast<size_t>(nL));
            buildHeadFft_.forwardUnorderedAligned(pad.data(), staticDirectSpecL_[static_cast<size_t>(q)].data() + static_cast<size_t>(p) * kFftSize);

            const int nR = std::max(0, std::min(kBlockSize, static_cast<int>(obrDirTimeR_[static_cast<size_t>(q)].size()) - s0));
            pad.zero();
            if (nR > 0) std::memcpy(pad.data(), obrDirTimeR_[static_cast<size_t>(q)].data() + s0, sizeof(float) * static_cast<size_t>(nR));
            buildHeadFft_.forwardUnorderedAligned(pad.data(), staticDirectSpecR_[static_cast<size_t>(q)].data() + static_cast<size_t>(p) * kFftSize);
        }
    }

    // Base 0: OBR Ambient
    {
        std::array<std::vector<float>, kNumSH> ambD_L{}, ambD_R{}, ambR_L{}, ambR_R{};
        splitObrDirectAndRoom(*aL, sampleRate_, ambD_L, ambR_L);
        splitObrDirectAndRoom(*aR, sampleRate_, ambD_R, ambR_R);
        if (cancelRequested_.load(std::memory_order_acquire)) return false;
        prepBaseLocked(0, ambD_L, ambD_R, ambR_L, ambR_R);
        const double base0Ref = bases_[0].eDD + 2.0 * bases_[0].eDR + bases_[0].eRR;
        if (base0Ref > 1e-9) {
            obrRefAmbEnergy_ = static_cast<float>(base0Ref);
        }
    }

    // Base 1: OBR Reverberant
    {
        std::array<std::vector<float>, kNumSH> revD_L{}, revD_R{}, revR_L{}, revR_R{};
        splitObrDirectAndRoom(*vL, sampleRate_, revD_L, revR_L);
        splitObrDirectAndRoom(*vR, sampleRate_, revD_R, revR_R);
        if (cancelRequested_.load(std::memory_order_acquire)) return false;
        prepBaseLocked(1, revD_L, revD_R, revR_L, revR_R);
    }

    baseAssetsLoaded_ = true;
    return true;
}

bool AdjustableRoom3OADecoder::ensureCinemaBaseLoadedLocked() {
    if (cinemaBaseLoaded_) return true;
    if (cancelRequested_.load(std::memory_order_acquire)) return false;

    static_assert(cinema_asset::kRefDistanceM == virtualRoomDefaultDistanceM(VirtualRoom::CinemaHall),
                  "cinema_asset::kRefDistanceM drifted from virtualRoomDefaultDistanceM(CinemaHall)");

    std::array<std::vector<float>, kNumSH> cin48L{}, cin48R{}, cinL{}, cinR{};
    cinema_asset::unpackCinemaRoomOnly48k(cin48L, cin48R);
    if (cancelRequested_.load(std::memory_order_acquire)) return false;

    const int maxOutFrames = kTailStartSample + maxTailParts_ * kTailBlockSize;
    resample16ChFrom48k(cin48L, sampleRate_, maxOutFrames, cinL);
    resample16ChFrom48k(cin48R, sampleRate_, maxOutFrames, cinR);
    if (cancelRequested_.load(std::memory_order_acquire)) return false;

    prepBaseLocked(2, obrDirTimeL_, obrDirTimeR_, cinL, cinR);
    if (cancelRequested_.load(std::memory_order_acquire)) return false;

    cinemaBaseLoaded_ = true;
    return true;
}

bool AdjustableRoom3OADecoder::ensureConcertBaseLoadedLocked() {
    if (concertBaseLoaded_) return true;
    if (cancelRequested_.load(std::memory_order_acquire)) return false;

    static_assert(concert_asset::kRefDistanceM == virtualRoomDefaultDistanceM(VirtualRoom::ConcertHall),
                  "concert_asset::kRefDistanceM drifted from virtualRoomDefaultDistanceM(ConcertHall)");

    std::array<std::vector<float>, kNumSH> con48L{}, con48R{}, conL{}, conR{};
    concert_asset::unpackConcertRoomOnly48k(con48L, con48R);
    if (cancelRequested_.load(std::memory_order_acquire)) return false;

    const int maxOutFrames = kTailStartSample + maxTailParts_ * kTailBlockSize;
    resample16ChFrom48k(con48L, sampleRate_, maxOutFrames, conL);
    resample16ChFrom48k(con48R, sampleRate_, maxOutFrames, conR);
    if (cancelRequested_.load(std::memory_order_acquire)) return false;

    prepBaseLocked(3, obrDirTimeL_, obrDirTimeR_, conL, conR);
    if (cancelRequested_.load(std::memory_order_acquire)) return false;

    concertBaseLoaded_ = true;
    return true;
}

void AdjustableRoom3OADecoder::ensurePoolAllocatedLocked() {
    if (poolAllocated_.load(std::memory_order_acquire)) return;

    const size_t headSpecElems = static_cast<size_t>(kHeadParts) * kFftSize;
    for (int k = 0; k < kNumSlots; ++k) {
        auto slot = std::make_unique<KernelSlot>();
        slot->owned.store(false, std::memory_order_relaxed);
        for (int q = 0; q < kNumSH; ++q) {
            slot->headSpecL[static_cast<size_t>(q)].allocate(headSpecElems);
            slot->headSpecR[static_cast<size_t>(q)].allocate(headSpecElems);
        }
        slots_[static_cast<size_t>(k)] = std::move(slot);
        slotGen_[static_cast<size_t>(k)] = 0;
    }

    auto rt = std::make_unique<RtState>();
    rt->headFft.prepare(kFftSize);
    rt->tailFft.prepare(kTailFftSize);
    // Clamped <= kTailBlockSize (2048) so any cross-base fade started at s==0 finishes inside 1 chunk even @ 192k!
    rt->rtFadeTotal = std::clamp(sampleRate_ / 100, 64, kTailBlockSize);
    rt->rtFadePos = rt->rtFadeTotal;

    const size_t tailFdlElems = static_cast<size_t>(maxTailParts_) * kTailFftSize;
    for (int q = 0; q < kNumSH; ++q) {
        rt->headFdl[static_cast<size_t>(q)].allocate(headSpecElems);
        rt->dirFdl[static_cast<size_t>(q)].allocate(static_cast<size_t>(kMaxDirectParts) * kFftSize);
        for (int rIdx = 0; rIdx < 3; ++rIdx) {
            rt->tailInRing[static_cast<size_t>(rIdx)][static_cast<size_t>(q)].allocate(kTailBlockSize);
        }
        rt->tailFdl[static_cast<size_t>(q)].allocate(tailFdlElems);
    }
    rt->headTimeBuf.allocate(kFftSize);
    rt->headAccL.allocate(kFftSize);
    rt->headAccR.allocate(kFftSize);
    rt->headPrevAccL.allocate(kFftSize);
    rt->headPrevAccR.allocate(kFftSize);
    rt->headOutL.allocate(kFftSize);
    rt->headOutR.allocate(kFftSize);
    rt->headPrevOutL.allocate(kFftSize);
    rt->headPrevOutR.allocate(kFftSize);

    rt->tailTimeBuf.allocate(kTailFftSize);
    rt->tailAccL.allocate(kTailFftSize);
    rt->tailAccR.allocate(kTailFftSize);
    rt->altTailAccL.allocate(kTailFftSize);
    rt->altTailAccR.allocate(kTailFftSize);
    rt->tailIfftOutL.allocate(kTailFftSize);
    rt->tailIfftOutR.allocate(kTailFftSize);
    rt->tailEmitL.allocate(kTailBlockSize);
    rt->tailEmitR.allocate(kTailBlockSize);
    rt->prevTailEmitL.allocate(kTailBlockSize);
    rt->prevTailEmitR.allocate(kTailBlockSize);
    rt->altTailEmitL.allocate(kTailBlockSize);
    rt->altTailEmitR.allocate(kTailBlockSize);

    rt_ = std::move(rt);
    allocatedMaxTailParts_ = maxTailParts_;
    // Release-store LAST so RT sees fully initialized slots_ & rt_!
    poolAllocated_.store(true, std::memory_order_release);
}

int AdjustableRoom3OADecoder::claimSlotLocked() noexcept {
    // 1. Reclaim any unadopted pending slot (zero-leak under paused audio or rapid drags!)
    const uint64_t prev = pendingPacked_.exchange(kEmptyPending, std::memory_order_acq_rel);
    const int reclaimed = unpackSlotIdx(prev);
    if (reclaimed >= 0 && reclaimed < kNumSlots) {
        return reclaimed;
    }
    // 2. Claim any slot with owned == false (proof: rtPrevSlot & rtStagedSlot are mutually exclusive -> >=1 free!)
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

    int baseIdx = 0;
    if (req.room == VirtualRoom::ConcertHall) {
        baseIdx = 3;
    } else if (req.room == VirtualRoom::CinemaHall) {
        baseIdx = 2;
    } else {
        baseIdx = (req.profile == RoomProfile::Reverberant) ? 1 : 0;
    }
    const auto& base = bases_[static_cast<size_t>(baseIdx)];

    const float distM = static_cast<float>(req.distCm) * 0.01f;
    const float r0 = virtualRoomDefaultDistanceM(req.room);
    const double dScale = 1.0;
    double gScale = static_cast<double>(distM / r0);
    if (req.profile == RoomProfile::Ambient) {
        if (req.room == VirtualRoom::CinemaHall) {
            gScale *= std::pow(10.0, static_cast<double>(cinema_asset::kAmbientGainDb) / 20.0);
        } else if (req.room == VirtualRoom::ConcertHall) {
            gScale *= std::pow(10.0, static_cast<double>(concert_asset::kAmbientGainDb) / 20.0);
        }
    }

    // Exact O(1) Horizontal-Equator Parseval BS.1770-4 * IEC 60268-1 diffuse normalization to obrRefAmbEnergy_!
    // Widened lower clamp [0.10, 4.0] prevents saturation at ConcertHall Reverberant @ 10.0 m.
    const double eCur = std::max(1e-12, dScale * dScale * base.eDD +
                                        2.0 * dScale * gScale * base.eDR +
                                        gScale * gScale * base.eRR);
    const double normG = std::clamp(std::sqrt(static_cast<double>(obrRefAmbEnergy_) / eCur), 0.10, 4.0);

    const float wDir = static_cast<float>(normG * dScale);
    const float wRoom = static_cast<float>(normG * gScale);

    // Pure linear blend of ONLY Stage 1 (<= 16 head partitions -> < 0.15 ms, ZERO FFTs, ZERO tail copy!)
    auto& slot = *slots_[static_cast<size_t>(slotIdx)];
    const int nHeadParts = std::clamp(base.headRoomNumParts, 1, kHeadParts);
    const int nDirParts = std::clamp(base.dirNumParts, 1, nHeadParts);
    slot.headNumParts = nHeadParts;
    slot.tailBaseIdx = baseIdx;
    slot.tailNumParts = std::clamp(base.tailNumParts, 0, allocatedMaxTailParts_);
    slot.tailGain = wRoom;
    slot.builtDistCm = req.distCm;

    const size_t dirFloats = static_cast<size_t>(nDirParts) * kFftSize;
    const size_t totFloats = static_cast<size_t>(nHeadParts) * kFftSize;
    for (int q = 0; q < kNumSH; ++q) {
        if (cancelRequested_.load(std::memory_order_acquire) ||
            desiredIsNative_.load(std::memory_order_acquire)) {
            slot.owned.store(false, std::memory_order_release);
            return;
        }
        float* dstL = slot.headSpecL[static_cast<size_t>(q)].data();
        float* dstR = slot.headSpecR[static_cast<size_t>(q)].data();
        const float* dSpecL = base.dirSpecL[static_cast<size_t>(q)].data();
        const float* dSpecR = base.dirSpecR[static_cast<size_t>(q)].data();
        const float* rSpecL = base.headRoomSpecL[static_cast<size_t>(q)].data();
        const float* rSpecR = base.headRoomSpecR[static_cast<size_t>(q)].data();

        for (size_t i = 0; i < dirFloats; ++i) {
            dstL[i] = wDir * dSpecL[i] + wRoom * rSpecL[i];
            dstR[i] = wDir * dSpecR[i] + wRoom * rSpecR[i];
        }
        for (size_t i = dirFloats; i < totFloats; ++i) {
            dstL[i] = wRoom * rSpecL[i];
            dstR[i] = wRoom * rSpecR[i];
        }
    }

    // Exact O(1) frontal vocal & direct-locked LF metrics
    const double vCur = std::max(1e-12, dScale * dScale * base.vDD +
                                        2.0 * dScale * gScale * base.vDR +
                                        gScale * gScale * base.vRR);
    const float vocalGain = static_cast<float>(std::clamp(normG * std::sqrt(vCur), 0.05, 4.0));

    const double rawLf = normG * (dScale * base.lfDirSigned + gScale * base.lfRoomProj);
    const double signLf = (base.lfDirSigned < 0.0) ? -1.0 : 1.0;
    const double minLfMag = 0.85 * static_cast<double>(vocalGain) *
                            (std::abs(obrDirectLowFreqGain_) / std::max(std::abs(obrDirectVocalGain_), 0.05f));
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
    slot.metrics.roomNumParts = nHeadParts + slot.tailNumParts * (kTailBlockSize / kBlockSize);
    publishedPeakDelaySamples_.store(slot.metrics.peakDelaySamples, std::memory_order_release);

    slotGen_[static_cast<size_t>(slotIdx)] = req.gen;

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
// RT Thread (Zero Allocations, Zero Mutexes, Zero Stale-Room Blasts, Zero Clicks!)
// =============================================================================
void AdjustableRoom3OADecoder::resetRtState() noexcept {
    if (!poolAllocated_.load(std::memory_order_acquire) || !rt_) return;
    auto& r = *rt_;
    if (r.rtPrevSlot >= 0 && r.rtPrevSlot < kNumSlots && r.rtPrevSlot != r.rtCurSlot) {
        slots_[static_cast<size_t>(r.rtPrevSlot)]->owned.store(false, std::memory_order_release);
    }
    if (r.rtStagedSlot >= 0 && r.rtStagedSlot < kNumSlots &&
        r.rtStagedSlot != r.rtCurSlot && r.rtStagedSlot != r.rtPrevSlot) {
        slots_[static_cast<size_t>(r.rtStagedSlot)]->owned.store(false, std::memory_order_release);
    }
    r.rtPrevSlot = -1;
    r.rtStagedSlot = -1;
    r.rtFadePos = r.rtFadeTotal;
    r.rtTailBase = (r.rtCurSlot >= 0 && r.rtCurSlot < kNumSlots)
        ? slots_[static_cast<size_t>(r.rtCurSlot)]->tailBaseIdx : -1;
    r.tailStageState = TailStageState::Idle;
    r.tailStageReady = false;

    r.headFdlHead = 0;
    r.dirFdlHead = 0;
    r.dirDrainBlocks = 0;
    r.tailSub = 0;
    r.tailWorkIdx = 0;
    r.tailFdlHead = 0;

    for (int q = 0; q < kNumSH; ++q) {
        r.headPrevIn[static_cast<size_t>(q)].fill(0.0f);
        r.dirPrevIn[static_cast<size_t>(q)].fill(0.0f);
        r.headFdl[static_cast<size_t>(q)].zero();
        r.dirFdl[static_cast<size_t>(q)].zero();
        for (int rIdx = 0; rIdx < 3; ++rIdx) {
            r.tailInRing[static_cast<size_t>(rIdx)][static_cast<size_t>(q)].zero();
        }
        r.tailFdl[static_cast<size_t>(q)].zero();
    }
    r.headTimeBuf.zero();
    r.headAccL.zero();
    r.headAccR.zero();
    r.headPrevAccL.zero();
    r.headPrevAccR.zero();
    r.headOutL.zero();
    r.headOutR.zero();
    r.headPrevOutL.zero();
    r.headPrevOutR.zero();

    r.tailTimeBuf.zero();
    r.tailAccL.zero();
    r.tailAccR.zero();
    r.altTailAccL.zero();
    r.altTailAccR.zero();
    r.tailIfftOutL.zero();
    r.tailIfftOutR.zero();
    r.tailEmitL.zero();
    r.tailEmitR.zero();
    r.prevTailEmitL.zero();
    r.prevTailEmitR.zero();
    r.altTailEmitL.zero();
    r.altTailEmitR.zero();
}

void AdjustableRoom3OADecoder::adoptPendingSlotRt(bool forceImmediate) noexcept {
    if (!poolAllocated_.load(std::memory_order_acquire) || !rt_) return;
    auto& r = *rt_;

    // 1. Atomic promotion of a warmed cross-base tail slot at the exact start of the new chunk (s == 0)!
    // Runs BEFORE prepareBlockRt returns outMetrics so metrics & audio switch on the exact same block.
    if (!forceImmediate && r.tailStageReady && r.rtStagedSlot >= 0 && r.rtStagedSlot < kNumSlots) {
        r.rtPrevSlot = r.rtCurSlot;
        r.rtCurSlot = r.rtStagedSlot;
        r.rtStagedSlot = -1;
        r.tailStageReady = false;
        r.tailStageState = TailStageState::Idle;
        r.rtTailBase = slots_[static_cast<size_t>(r.rtCurSlot)]->tailBaseIdx;
        r.prevTailEmitL.swapWith(r.tailEmitL);
        r.tailEmitL.swapWith(r.altTailEmitL);
        r.prevTailEmitR.swapWith(r.tailEmitR);
        r.tailEmitR.swapWith(r.altTailEmitR);
        r.rtFadePos = 0;
        return; // Now fading (rtPrevSlot >= 0); hold monotonic until fade finishes!
    }

    // 2. Monotonic crossfade hold: never interrupt an in-progress 10 ms fade (and preserve prev/staged mutual exclusion!)
    if (!forceImmediate && r.rtPrevSlot >= 0 && r.rtFadePos < r.rtFadeTotal) {
        return;
    }

    // 3. While warming a cross-base slot (rtStagedSlot >= 0): allow zero-restart same-base distance update
    //    or bounce-back to current base; otherwise hold monotonically until warmup finishes (~42 ms)!
    if (!forceImmediate && r.rtStagedSlot >= 0 && r.rtStagedSlot < kNumSlots) {
        const uint64_t peek = pendingPacked_.load(std::memory_order_acquire);
        const int peekIdx = unpackSlotIdx(peek);
        if (peekIdx < 0 || peekIdx >= kNumSlots) return;

        const int peekBase = slots_[static_cast<size_t>(peekIdx)]->tailBaseIdx;
        const int stagedBase = slots_[static_cast<size_t>(r.rtStagedSlot)]->tailBaseIdx;
        if (peekBase != stagedBase && peekBase != r.rtTailBase) {
            return; // 3rd base waits in pendingPacked_ until warmup+fade finishes!
        }

        const uint64_t taken = pendingPacked_.exchange(kEmptyPending, std::memory_order_acq_rel);
        const int pend = unpackSlotIdx(taken);
        if (pend < 0 || pend >= kNumSlots) return;
        const int pendBase = slots_[static_cast<size_t>(pend)]->tailBaseIdx;
        if (pendBase == stagedBase) {
            // Same staged base (e.g. dragging ConcertHall distance during warmup) -> hot-swap staged slot!
            if (r.rtStagedSlot != pend && r.rtStagedSlot != r.rtCurSlot) {
                slots_[static_cast<size_t>(r.rtStagedSlot)]->owned.store(false, std::memory_order_release);
            }
            r.rtStagedSlot = pend;
        } else if (pendBase == r.rtTailBase) {
            // Bounced back to current active base -> cancel warmup & start immediate same-base fade!
            if (r.rtStagedSlot != pend && r.rtStagedSlot != r.rtCurSlot) {
                slots_[static_cast<size_t>(r.rtStagedSlot)]->owned.store(false, std::memory_order_release);
            }
            r.rtStagedSlot = -1;
            r.tailStageState = TailStageState::Idle;
            r.tailStageReady = false;
            if (r.rtCurSlot >= 0 && r.rtCurSlot != pend) {
                r.rtPrevSlot = r.rtCurSlot;
                r.rtCurSlot = pend;
                r.rtFadePos = 0;
            }
        } else {
            // Raced with a 3rd base -> release cleanly if different, or park as staged
            if (r.rtStagedSlot != pend && r.rtStagedSlot != r.rtCurSlot) {
                slots_[static_cast<size_t>(r.rtStagedSlot)]->owned.store(false, std::memory_order_release);
            }
            r.rtStagedSlot = pend;
            r.tailStageReady = false;
            r.tailStageState = (r.tailSub == 0) ? TailStageState::WarmingAltTail : TailStageState::WaitingChunkStart;
        }
        return;
    }

    // 4. Normal idle adoption
    const uint64_t packed = pendingPacked_.exchange(kEmptyPending, std::memory_order_acq_rel);
    const int pend = unpackSlotIdx(packed);
    if (pend < 0 || pend >= kNumSlots) return;

    const int pendBase = slots_[static_cast<size_t>(pend)]->tailBaseIdx;

    if (forceImmediate || r.rtCurSlot < 0 || r.rtCurSlot == pend) {
        if (r.rtPrevSlot >= 0 && r.rtPrevSlot < kNumSlots && r.rtPrevSlot != pend) {
            slots_[static_cast<size_t>(r.rtPrevSlot)]->owned.store(false, std::memory_order_release);
        }
        if (r.rtStagedSlot >= 0 && r.rtStagedSlot < kNumSlots && r.rtStagedSlot != pend && r.rtStagedSlot != r.rtPrevSlot) {
            slots_[static_cast<size_t>(r.rtStagedSlot)]->owned.store(false, std::memory_order_release);
        }
        if (r.rtCurSlot >= 0 && r.rtCurSlot < kNumSlots && r.rtCurSlot != pend &&
            r.rtCurSlot != r.rtPrevSlot && r.rtCurSlot != r.rtStagedSlot) {
            slots_[static_cast<size_t>(r.rtCurSlot)]->owned.store(false, std::memory_order_release);
        }
        r.rtCurSlot = pend;
        r.rtPrevSlot = -1;
        r.rtStagedSlot = -1;
        r.rtTailBase = pendBase;
        r.tailStageState = TailStageState::Idle;
        r.tailStageReady = false;
        r.rtFadePos = r.rtFadeTotal;
    } else if (pendBase == r.rtTailBase) {
        // Same room base (distance drag or Cinema/Concert Amb<->Rev) -> immediate clickless 10 ms fade!
        r.rtPrevSlot = r.rtCurSlot;
        r.rtCurSlot = pend;
        r.rtFadePos = 0;
    } else {
        // Different room base (e.g. Cinema <-> Concert, LR Amb <-> Rev) -> dual-tail warmup for zero-click swap!
        r.rtStagedSlot = pend;
        r.tailStageReady = false;
        r.tailStageState = (r.tailSub == 0) ? TailStageState::WarmingAltTail : TailStageState::WaitingChunkStart;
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
        adoptPendingSlotRt(/*forceImmediate=*/false);
        if (r.rtCurSlot < 0 || r.rtCurSlot >= kNumSlots) return false;
        outMetrics = slots_[static_cast<size_t>(r.rtCurSlot)]->metrics;
        return true;
    }

    // Cold entry from native OBR: strict (room, profile) + (exact distCm OR gen >= entryMinGen) gate!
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

    if (r.rtCurSlot >= 0 && r.rtCurSlot < kNumSlots) {
        const auto& curSl = *slots_[static_cast<size_t>(r.rtCurSlot)];
        const bool matchRP = (curSl.metrics.builtRoom == room && curSl.metrics.builtProfile == profile);
        const bool fresh = (curSl.builtDistCm == wantDistCm) || (slotGen_[static_cast<size_t>(r.rtCurSlot)] >= minGen);
        if (matchRP && fresh) {
            resetRtState();
            outMetrics = curSl.metrics;
            return true;
        }
    }

    return false;
}

void AdjustableRoom3OADecoder::accumulateHeadFdl(const AlignedBuf* specL, const AlignedBuf* specR,
                                                 const std::array<AlignedBuf, kNumSH>& fdl,
                                                 int head, int numParts, int maxParts,
                                                 float* accL, float* accR, bool clearAcc) noexcept {
    if (clearAcc) {
        std::memset(accL, 0, sizeof(float) * kFftSize);
        std::memset(accR, 0, sizeof(float) * kFftSize);
    }
    constexpr float kInvFft = 1.0f / static_cast<float>(kFftSize);
    auto& fft = rt_->headFft;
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

void AdjustableRoom3OADecoder::accumulateTailChannel(int baseIdx, int q, int fdlHead,
                                                     float* accL, float* accR) noexcept {
    if (baseIdx < 0 || baseIdx >= kNumBases) return;
    const auto& base = bases_[static_cast<size_t>(baseIdx)];
    const int nParts = std::min(base.tailNumParts, allocatedMaxTailParts_);
    if (nParts <= 0) return;

    const float* kLBase = base.tailSpecL[static_cast<size_t>(q)].data();
    const float* kRBase = base.tailSpecR[static_cast<size_t>(q)].data();
    const float* xBase = rt_->tailFdl[static_cast<size_t>(q)].data();
    if (!kLBase || !kRBase || !xBase) return;

    constexpr float kInvTailFft = 1.0f / static_cast<float>(kTailFftSize);
    auto& fft = rt_->tailFft;
    const int maxParts = allocatedMaxTailParts_;
    for (int p = 0; p < nParts; ++p) {
        int fIdx = fdlHead - p;
        if (fIdx < 0) fIdx += maxParts;
        const float* X = xBase + static_cast<size_t>(fIdx) * kTailFftSize;
        const float* KL = kLBase + static_cast<size_t>(p) * kTailFftSize;
        const float* KR = kRBase + static_cast<size_t>(p) * kTailFftSize;
        // Paired L/R in same p-loop keeps 16 KiB X L1D-hot for both ears!
        fft.convolveAccumulateUnorderedAligned(X, KL, accL, kInvTailFft);
        fft.convolveAccumulateUnorderedAligned(X, KR, accR, kInvTailFft);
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

    // -------------------------------------------------------------------------
    // Stage 2 Step 1..3 (Amortized Tail: 2 SH channels per 256-sample sub-block)
    // -------------------------------------------------------------------------
    const int s = r.tailSub;
    const int stageIdx = r.tailWorkIdx;
    const int curIdx   = (r.tailWorkIdx + 2) % 3;
    const int prevIdx  = (r.tailWorkIdx + 1) % 3;

    // Start queued cross-base warmup strictly on s == 0 (zero mid-chunk Frankenspectrum!)
    if (s == 0 && r.tailStageState == TailStageState::WaitingChunkStart && r.rtStagedSlot >= 0) {
        r.tailStageState = TailStageState::WarmingAltTail;
    }
    const bool warmingAlt = (r.tailStageState == TailStageState::WarmingAltTail &&
                             r.rtStagedSlot >= 0 && r.rtStagedSlot < kNumSlots);
    const int altBaseIdx = warmingAlt ? slots_[static_cast<size_t>(r.rtStagedSlot)]->tailBaseIdx : -1;

    // Step 1: Append 256 samples of shAmb[0..15] into zero-copy 3-buffer tail input ring
    const size_t subOff = static_cast<size_t>(s) * kBlockSize;
    for (int q = 0; q < kNumSH; ++q) {
        float* dst = r.tailInRing[static_cast<size_t>(stageIdx)][static_cast<size_t>(q)].data() + subOff;
        if (shAmb && shAmb[q]) {
            std::memcpy(dst, shAmb[q], sizeof(float) * kBlockSize);
        } else {
            std::memset(dst, 0, sizeof(float) * kBlockSize);
        }
    }

    // Step 2: Zero Stage 2 accumulators at chunk start s == 0
    if (s == 0) {
        r.tailAccL.zero();
        r.tailAccR.zero();
        if (warmingAlt) {
            r.altTailAccL.zero();
            r.altTailAccR.zero();
        }
    }

    // Step 3: Forward 4096-pt PFFFT + amortized tail MAC for q = 2*s, 2*s+1
    // ALWAYS keep tailFdl fed even if active room has tailNumParts == 0 so room switches never starve!
    for (int qi = 0; qi < 2; ++qi) {
        const int q = 2 * s + qi;
        float* tb = r.tailTimeBuf.data();
        std::memcpy(tb, r.tailInRing[static_cast<size_t>(prevIdx)][static_cast<size_t>(q)].data(),
                    sizeof(float) * kTailBlockSize);
        std::memcpy(tb + kTailBlockSize, r.tailInRing[static_cast<size_t>(curIdx)][static_cast<size_t>(q)].data(),
                    sizeof(float) * kTailBlockSize);
        r.tailFft.forwardUnorderedAligned(
            tb, r.tailFdl[static_cast<size_t>(q)].data() + static_cast<size_t>(r.tailFdlHead) * kTailFftSize);

        accumulateTailChannel(r.rtTailBase, q, r.tailFdlHead, r.tailAccL.data(), r.tailAccR.data());
        if (warmingAlt) {
            accumulateTailChannel(altBaseIdx, q, r.tailFdlHead, r.altTailAccL.data(), r.altTailAccR.data());
        }
    }

    // -------------------------------------------------------------------------
    // Stage 1 (Uniform Head B = 256, <= 16 parts) + Optional Direct Split
    // -------------------------------------------------------------------------
    r.headFdlHead = (r.headFdlHead + 1) % kHeadParts;
    for (int q = 0; q < kNumSH; ++q) {
        float* tb = r.headTimeBuf.data();
        std::memcpy(tb, r.headPrevIn[static_cast<size_t>(q)].data(), sizeof(float) * kBlockSize);
        if (shAmb && shAmb[q]) {
            std::memcpy(tb + kBlockSize, shAmb[q], sizeof(float) * kBlockSize);
            std::memcpy(r.headPrevIn[static_cast<size_t>(q)].data(), shAmb[q], sizeof(float) * kBlockSize);
        } else {
            std::memset(tb + kBlockSize, 0, sizeof(float) * kBlockSize);
            r.headPrevIn[static_cast<size_t>(q)].fill(0.0f);
        }
        r.headFft.forwardUnorderedAligned(
            tb, r.headFdl[static_cast<size_t>(q)].data() + static_cast<size_t>(r.headFdlHead) * kFftSize);
    }

    if (hasDir) {
        r.dirDrainBlocks = directNumParts_ + 2;
    }
    const bool runDir = (r.dirDrainBlocks > 0);
    if (runDir) {
        r.dirFdlHead = (r.dirFdlHead + 1) % kMaxDirectParts;
        for (int q = 0; q < kNumSH; ++q) {
            float* tb = r.headTimeBuf.data();
            std::memcpy(tb, r.dirPrevIn[static_cast<size_t>(q)].data(), sizeof(float) * kBlockSize);
            if (hasDir && shDir && shDir[q]) {
                std::memcpy(tb + kBlockSize, shDir[q], sizeof(float) * kBlockSize);
                std::memcpy(r.dirPrevIn[static_cast<size_t>(q)].data(), shDir[q], sizeof(float) * kBlockSize);
            } else {
                std::memset(tb + kBlockSize, 0, sizeof(float) * kBlockSize);
                r.dirPrevIn[static_cast<size_t>(q)].fill(0.0f);
            }
            r.headFft.forwardUnorderedAligned(
                tb, r.dirFdl[static_cast<size_t>(q)].data() + static_cast<size_t>(r.dirFdlHead) * kFftSize);
        }
        if (!hasDir && --r.dirDrainBlocks == 0) {
            for (int q = 0; q < kNumSH; ++q) {
                r.dirPrevIn[static_cast<size_t>(q)].fill(0.0f);
                r.dirFdl[static_cast<size_t>(q)].zero();
            }
        }
    }

    // Step 4: Accumulate Stage 1 head + direct, then ADD Stage 2 tailEmit[s*256..+255] * tailGain BEFORE s==7 swap!
    accumulateHeadFdl(cur->headSpecL.data(), cur->headSpecR.data(), r.headFdl,
                      r.headFdlHead, cur->headNumParts, kHeadParts,
                      r.headAccL.data(), r.headAccR.data(), /*clearAcc=*/true);
    if (runDir) {
        accumulateHeadFdl(staticDirectSpecL_.data(), staticDirectSpecR_.data(), r.dirFdl,
                          r.dirFdlHead, directNumParts_, kMaxDirectParts,
                          r.headAccL.data(), r.headAccR.data(), /*clearAcc=*/false);
    }
    r.headFft.inverseUnorderedAligned(r.headAccL.data(), r.headOutL.data());
    r.headFft.inverseUnorderedAligned(r.headAccR.data(), r.headOutR.data());

    const float* curHeadL = r.headOutL.data() + kBlockSize;
    const float* curHeadR = r.headOutR.data() + kBlockSize;
    const float* curTailL = r.tailEmitL.data() + subOff;
    const float* curTailR = r.tailEmitR.data() + subOff;
    const float curTG = (cur->tailNumParts > 0) ? cur->tailGain : 0.0f;

    if (!fading || !prev) {
        for (int i = 0; i < kBlockSize; ++i) {
            outL[i] = curHeadL[i] + curTG * curTailL[i];
            outR[i] = curHeadR[i] + curTG * curTailR[i];
        }
    } else {
        accumulateHeadFdl(prev->headSpecL.data(), prev->headSpecR.data(), r.headFdl,
                          r.headFdlHead, prev->headNumParts, kHeadParts,
                          r.headPrevAccL.data(), r.headPrevAccR.data(), /*clearAcc=*/true);
        if (runDir) {
            accumulateHeadFdl(staticDirectSpecL_.data(), staticDirectSpecR_.data(), r.dirFdl,
                              r.dirFdlHead, directNumParts_, kMaxDirectParts,
                              r.headPrevAccL.data(), r.headPrevAccR.data(), /*clearAcc=*/false);
        }
        r.headFft.inverseUnorderedAligned(r.headPrevAccL.data(), r.headPrevOutL.data());
        r.headFft.inverseUnorderedAligned(r.headPrevAccR.data(), r.headPrevOutR.data());

        const float* prevHeadL = r.headPrevOutL.data() + kBlockSize;
        const float* prevHeadR = r.headPrevOutR.data() + kBlockSize;
        const bool crossBaseFade = (prev->tailBaseIdx != cur->tailBaseIdx);
        const float* prevTailL = (crossBaseFade ? r.prevTailEmitL.data() : r.tailEmitL.data()) + subOff;
        const float* prevTailR = (crossBaseFade ? r.prevTailEmitR.data() : r.tailEmitR.data()) + subOff;
        const float prevTG = (prev->tailNumParts > 0) ? prev->tailGain : 0.0f;

        const float invTotal = 1.0f / static_cast<float>(std::max(1, r.rtFadeTotal));
        for (int i = 0; i < kBlockSize; ++i) {
            const float u = std::min(1.0f, static_cast<float>(r.rtFadePos + i) * invTotal);
            const float w = 0.5f - 0.5f * std::cos(static_cast<float>(kPi) * u);
            const float pL = prevHeadL[i] + prevTG * prevTailL[i];
            const float pR = prevHeadR[i] + prevTG * prevTailR[i];
            const float cL = curHeadL[i] + curTG * curTailL[i];
            const float cR = curHeadR[i] + curTG * curTailR[i];
            outL[i] = pL + w * (cL - pL);
            outR[i] = pR + w * (cR - pR);
        }
        r.rtFadePos += kBlockSize;
        if (r.rtFadePos >= r.rtFadeTotal) {
            if (r.rtPrevSlot >= 0 && r.rtPrevSlot < kNumSlots && r.rtPrevSlot != r.rtCurSlot) {
                slots_[static_cast<size_t>(r.rtPrevSlot)]->owned.store(false, std::memory_order_release);
            }
            r.rtPrevSlot = -1;
        }
    }

    // -------------------------------------------------------------------------
    // Stage 2 Step 5..6: ONLY at s == 7, AFTER tailEmit[1792..2047] was emitted!
    // -------------------------------------------------------------------------
    if (s == 7) {
        if (r.rtTailBase >= 0 && r.rtTailBase < kNumBases &&
            bases_[static_cast<size_t>(r.rtTailBase)].tailNumParts > 0) {
            r.tailFft.inverseUnorderedAligned(r.tailAccL.data(), r.tailIfftOutL.data());
            r.tailFft.inverseUnorderedAligned(r.tailAccR.data(), r.tailIfftOutR.data());
            std::memcpy(r.tailEmitL.data(), r.tailIfftOutL.data() + kTailBlockSize, sizeof(float) * kTailBlockSize);
            std::memcpy(r.tailEmitR.data(), r.tailIfftOutR.data() + kTailBlockSize, sizeof(float) * kTailBlockSize);
        } else {
            r.tailEmitL.zero();
            r.tailEmitR.zero();
        }

        if (warmingAlt) {
            if (altBaseIdx >= 0 && altBaseIdx < kNumBases &&
                bases_[static_cast<size_t>(altBaseIdx)].tailNumParts > 0) {
                r.tailFft.inverseUnorderedAligned(r.altTailAccL.data(), r.tailIfftOutL.data());
                r.tailFft.inverseUnorderedAligned(r.altTailAccR.data(), r.tailIfftOutR.data());
                std::memcpy(r.altTailEmitL.data(), r.tailIfftOutL.data() + kTailBlockSize, sizeof(float) * kTailBlockSize);
                std::memcpy(r.altTailEmitR.data(), r.tailIfftOutR.data() + kTailBlockSize, sizeof(float) * kTailBlockSize);
            } else {
                r.altTailEmitL.zero();
                r.altTailEmitR.zero();
            }
            r.tailStageReady = true;
            r.tailStageState = TailStageState::Idle;
        }

        // Zero-copy 3-buffer ring advance (prev <- cur <- stage) & FDL head advance
        r.tailWorkIdx = (r.tailWorkIdx + 1) % 3;
        r.tailFdlHead = (r.tailFdlHead + 1) % allocatedMaxTailParts_;
    }

    r.tailSub = (s + 1) & 7;
}

}  // namespace spatial
