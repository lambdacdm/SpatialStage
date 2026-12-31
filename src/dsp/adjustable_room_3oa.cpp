#include "dsp/adjustable_room_3oa.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>

#include "dsp/builtin_pinna_assets.h"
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

constexpr double kInv2n1[kNumSH] = {
    1.0,
    1.0 / 3.0, 1.0 / 3.0, 1.0 / 3.0,
    1.0 / 5.0, 1.0 / 5.0, 1.0 / 5.0, 1.0 / 5.0, 1.0 / 5.0,
    1.0 / 7.0, 1.0 / 7.0, 1.0 / 7.0, 1.0 / 7.0, 1.0 / 7.0, 1.0 / 7.0, 1.0 / 7.0
};

// Exact diagonal ACN/SN3D O(3) parity masks for axis-aligned shoebox reflections:
// Y_q(R * u) = mask[q] * Y_q(u) to machine precision!
constexpr float kMirrorX[kNumSH] = {
    +1, +1, +1, -1, -1, +1, +1, -1, +1, +1, -1, +1, +1, -1, +1, -1
};
constexpr float kMirrorY[kNumSH] = {
    +1, -1, +1, +1, -1, -1, +1, +1, +1, -1, -1, -1, +1, +1, +1, +1
};
constexpr float kMirrorZ[kNumSH] = {
    +1, +1, -1, +1, +1, -1, +1, -1, +1, +1, -1, +1, -1, +1, -1, +1
};

struct SimpleLpf2 {
    double b0 = 1.0, b1 = 0.0, b2 = 0.0, a1 = 0.0, a2 = 0.0;
    double z1 = 0.0, z2 = 0.0;
    void setLowPass(double fs, double fc, double Q = 0.7071) noexcept {
        const double w0 = kTwoPi * std::clamp(fc, 20.0, fs * 0.45) / fs;
        const double cw = std::cos(w0), sw = std::sin(w0);
        const double alpha = sw / (2.0 * std::max(Q, 0.25));
        const double a0 = 1.0 + alpha;
        b0 = ((1.0 - cw) * 0.5) / a0;
        b1 = (1.0 - cw) / a0;
        b2 = b0;
        a1 = (-2.0 * cw) / a0;
        a2 = (1.0 - alpha) / a0;
        z1 = z2 = 0.0;
    }
    inline double tick(double x) noexcept {
        const double y = b0 * x + z1;
        z1 = b1 * x - a1 * y + z2;
        z2 = b2 * x - a2 * y;
        return y;
    }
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

    for (int q = 0; q < kNumSH; ++q) {
        spDAll[q].clear(); spDAll[q].shrink_to_fit();
        spRAll[q].clear(); spRAll[q].shrink_to_fit();
    }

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

// Measure frontal 0-deg direct ear timing & 60 Hz LF gain (with 200-500 Hz speaker-HPF guard).
void measureDryEarFrontalMetrics(const std::array<std::vector<float>, kNumSH>& dirL,
                                 const std::array<std::vector<float>, kNumSH>& dirR,
                                 int sampleRate,
                                 int& outPeakDelay, int& outLfDelay,
                                 float& outLfGain, float& outVocalGain) {
    const int nFrames = static_cast<int>(std::min(dirL[0].size(), dirR[0].size()));
    const double fs = static_cast<double>(std::clamp(sampleRate, 22050, 192000));
    if (nFrames <= 0) {
        outPeakDelay = 64; outLfDelay = 64; outLfGain = 0.60f; outVocalGain = 0.60f;
        return;
    }

    std::vector<double> ir0(static_cast<size_t>(nFrames), 0.0);
    int pkIdx = 0;
    double pkAbs = 0.0;
    for (int n = 0; n < nFrames; ++n) {
        double v = 0.0;
        for (int fi = 0; fi < 6; ++fi) {
            const size_t q = static_cast<size_t>(kFrontalQ[fi]);
            v += kFrontalY[fi] * 0.5 * (double(dirL[q][static_cast<size_t>(n)]) +
                                        double(dirR[q][static_cast<size_t>(n)]));
        }
        ir0[static_cast<size_t>(n)] = v;
        if (std::abs(v) > pkAbs) { pkAbs = std::abs(v); pkIdx = n; }
    }

    auto dftAt = [&](double hz, double& re, double& im) {
        re = im = 0.0;
        const double w = kTwoPi * hz / fs;
        for (int n = 0; n < nFrames; ++n) {
            const double a = w * static_cast<double>(n);
            re += ir0[static_cast<size_t>(n)] * std::cos(a);
            im -= ir0[static_cast<size_t>(n)] * std::sin(a);
        }
    };

    double re60 = 0.0, im60 = 0.0, re80 = 0.0, im80 = 0.0;
    dftAt(60.0, re60, im60);
    dftAt(80.0, re80, im80);
    const double mag60 = std::hypot(re60, im60);

    constexpr double kRefFreqs[6] = { 200.0, 250.0, 300.0, 350.0, 420.0, 500.0 };
    double refSq = 0.0;
    for (double rf : kRefFreqs) {
        double rr = 0.0, ri = 0.0;
        dftAt(rf, rr, ri);
        refSq += rr * rr + ri * ri;
    }
    const double rms200_500 = std::sqrt(refSq / 6.0);
    const bool lfRolledOff = (rms200_500 > 1e-4) && (mag60 < 0.35 * rms200_500);

    outPeakDelay = std::clamp(pkIdx, 0, 3800);
    double dPhi = std::atan2(im80, re80) - std::atan2(im60, re60);
    while (dPhi > kPi)  dPhi -= kTwoPi;
    while (dPhi < -kPi) dPhi += kTwoPi;
    const double gdSamples = -dPhi * fs / (kTwoPi * 20.0);
    const bool gdOutlier = !std::isfinite(gdSamples) ||
                           (std::abs(gdSamples - static_cast<double>(outPeakDelay)) > 0.005 * fs);
    if (lfRolledOff || gdOutlier) {
        outLfDelay = outPeakDelay;
        double rRef = re60, iRef = im60, refHz = 60.0;
        if (lfRolledOff) { dftAt(200.0, rRef, iRef); refHz = 200.0; }
        const double rot = kTwoPi * refHz * static_cast<double>(outLfDelay) / fs;
        const double alRe = rRef * std::cos(rot) - iRef * std::sin(rot);
        const double pol = (alRe < 0.0) ? -1.0 : 1.0;
        outLfGain = static_cast<float>(pol * std::clamp(lfRolledOff ? rms200_500 : mag60, 0.25, 2.0));
    } else {
        outLfDelay = std::clamp(static_cast<int>(std::lround(gdSamples)), 0, 3800);
        const double rot = kTwoPi * 60.0 * static_cast<double>(outLfDelay) / fs;
        const double alRe = re60 * std::cos(rot) - im60 * std::sin(rot);
        const double pol = (alRe < 0.0) ? -1.0 : 1.0;
        outLfGain = static_cast<float>(pol * std::clamp(mag60, 0.20, 2.5));
    }

    int nFft = 1024;
    while (nFft < nFrames && nFft < 32768) nFft <<= 1;
    const int half = nFft / 2;
    const double binHz = fs / static_cast<double>(nFft);
    RealFFT fft;
    fft.prepare(nFft);
    std::vector<float> tb(static_cast<size_t>(nFft), 0.0f), sp(static_cast<size_t>(nFft), 0.0f);
    for (int n = 0; n < std::min(nFrames, nFft); ++n) tb[static_cast<size_t>(n)] = static_cast<float>(ir0[static_cast<size_t>(n)]);
    fft.forward(tb.data(), sp.data());
    const int k200 = std::clamp(static_cast<int>(std::ceil(200.0 / binHz)), 1, half - 1);
    const int k4000 = std::clamp(static_cast<int>(std::floor(4000.0 / binHz)), k200, half - 1);
    double num = 0.0, den = 0.0;
    for (int k = k200; k <= k4000; ++k) {
        const double wt = 1.0 / std::max(static_cast<double>(k) * binHz, 200.0);
        const double re = sp[static_cast<size_t>(2 * k)];
        const double im = sp[static_cast<size_t>(2 * k + 1)];
        num += wt * (re * re + im * im);
        den += wt;
    }
    outVocalGain = (den > 1e-12 && num > 1e-20)
        ? static_cast<float>(std::clamp(std::sqrt(num / den), 0.05, 4.0))
        : 0.60f;
}

// Compute 2048-pt 3OA isotropic diffuse-field power spectrum P_DF(k).
std::vector<double> compute3OADiffusePower2048(const std::array<std::vector<float>, kNumSH>& shL,
                                               const std::array<std::vector<float>, kNumSH>& shR) {
    constexpr int kN = 2048;
    constexpr int kHalf = kN / 2;
    RealFFT fft;
    fft.prepare(kN);
    std::vector<float> tb(kN, 0.0f), sp(kN, 0.0f);
    std::vector<double> P(kHalf + 1, 0.0);
    auto accum = [&](const std::array<std::vector<float>, kNumSH>& s) {
        for (int q = 0; q < kNumSH; ++q) {
            std::fill(tb.begin(), tb.end(), 0.0f);
            const size_t nC = std::min(s[static_cast<size_t>(q)].size(), static_cast<size_t>(kN));
            if (nC > 0) std::memcpy(tb.data(), s[static_cast<size_t>(q)].data(), sizeof(float) * nC);
            fft.forward(tb.data(), sp.data());
            const double w = 0.5 * kInv2n1[q];
            P[0] += w * double(sp[0]) * sp[0];
            P[kHalf] += w * double(sp[1]) * sp[1];
            for (int k = 1; k < kHalf; ++k) {
                const double re = sp[static_cast<size_t>(2 * k)];
                const double im = sp[static_cast<size_t>(2 * k + 1)];
                P[static_cast<size_t>(k)] += w * (re * re + im * im);
            }
        }
    };
    accum(shL);
    accum(shR);
    return P;
}

// Build causal 128-tap minimum-phase diffuse-field ear transfer W_DF(f) = clamp(sqrt(P_ear / P_ku100), 0.5, 2.0)
// (1/3-octave smoothed). Returns false when ear is already DF-matched to KU100 within +/-0.35 dB (skip filter!).
bool buildMinPhaseDiffuseTransfer(const std::vector<double>& earP,
                                  const std::vector<double>& ku100P,
                                  int sampleRate,
                                  std::vector<float>& outFir128) {
    constexpr int kN = 2048;
    constexpr int kHalf = kN / 2;
    constexpr int kFirLen = 128;
    if (earP.size() < kHalf + 1 || ku100P.size() < kHalf + 1) return false;

    const double fs = static_cast<double>(std::clamp(sampleRate, 22050, 192000));
    const double binHz = fs / static_cast<double>(kN);
    const double octHalf = std::pow(2.0, 1.0 / 6.0); // +/- 1/6 oct = 1/3 oct window

    // Match overall 500-2000 Hz anchor so W_DF captures purely spectral tilt/coloration (not scalar gain)
    double earMid = 0.0, kuMid = 0.0;
    const int k500 = std::clamp(static_cast<int>(std::ceil(500.0 / binHz)), 1, kHalf - 1);
    const int k2000 = std::clamp(static_cast<int>(std::floor(2000.0 / binHz)), k500, kHalf - 1);
    for (int k = k500; k <= k2000; ++k) {
        earMid += earP[static_cast<size_t>(k)];
        kuMid += ku100P[static_cast<size_t>(k)];
    }
    const double normScale = (earMid > 1e-18 && kuMid > 1e-18) ? (kuMid / earMid) : 1.0;

    std::vector<double> logMag(kHalf + 1, 0.0);
    double maxAbsDb = 0.0;
    for (int k = 1; k < kHalf; ++k) {
        const double f = static_cast<double>(k) * binHz;
        const double fEval = std::clamp(f, 80.0, std::min(16000.0, fs * 0.42));
        const int kLo = std::clamp(static_cast<int>(std::floor(fEval / octHalf / binHz)), 1, kHalf - 1);
        const int kHi = std::clamp(static_cast<int>(std::ceil(fEval * octHalf / binHz)), kLo, kHalf - 1);
        double pE = 0.0, pK = 0.0;
        for (int j = kLo; j <= kHi; ++j) {
            pE += earP[static_cast<size_t>(j)];
            pK += ku100P[static_cast<size_t>(j)];
        }
        const double ratio = std::clamp(std::sqrt(((pE * normScale) + 1e-18) / (pK + 1e-18)), 0.5, 2.0);
        const double db = 20.0 * std::log10(ratio);
        maxAbsDb = std::max(maxAbsDb, std::abs(db));
        logMag[static_cast<size_t>(k)] = std::log(ratio);
    }
    if (maxAbsDb < 0.35) return false; // Already DF-matched to KU100!
    logMag[0] = logMag[1];
    logMag[kHalf] = logMag[kHalf - 1];

    RealFFT fft;
    fft.prepare(kN);
    std::vector<float> spec(kN, 0.0f), cep(kN, 0.0f), minLog(kN, 0.0f), minSpec(kN, 0.0f), minTime(kN, 0.0f);
    spec[0] = static_cast<float>(logMag[0]);
    spec[1] = static_cast<float>(logMag[kHalf]);
    for (int k = 1; k < kHalf; ++k) {
        spec[static_cast<size_t>(2 * k)] = static_cast<float>(logMag[static_cast<size_t>(k)]);
        spec[static_cast<size_t>(2 * k + 1)] = 0.0f;
    }
    fft.inverse(spec.data(), cep.data());
    for (int n = 1; n < kHalf; ++n) cep[static_cast<size_t>(n)] *= 2.0f;
    for (int n = kHalf + 1; n < kN; ++n) cep[static_cast<size_t>(n)] = 0.0f;
    fft.forward(cep.data(), minLog.data());

    minSpec[0] = static_cast<float>(std::exp(double(minLog[0])));
    minSpec[1] = static_cast<float>(std::exp(double(minLog[1])));
    for (int k = 1; k < kHalf; ++k) {
        const double mag = std::exp(double(minLog[static_cast<size_t>(2 * k)]));
        const double ph = double(minLog[static_cast<size_t>(2 * k + 1)]);
        minSpec[static_cast<size_t>(2 * k)]     = static_cast<float>(mag * std::cos(ph));
        minSpec[static_cast<size_t>(2 * k + 1)] = static_cast<float>(mag * std::sin(ph));
    }
    fft.inverse(minSpec.data(), minTime.data());

    outFir128.assign(kFirLen, 0.0f);
    for (int n = 0; n < kFirLen; ++n) {
        float w = 1.0f;
        if (n >= kFirLen - 24) {
            const float u = static_cast<float>(kFirLen - 1 - n) / 24.0f;
            w = 0.5f - 0.5f * std::cos(static_cast<float>(kPi) * u);
        }
        outFir128[static_cast<size_t>(n)] = minTime[static_cast<size_t>(n)] * w;
    }
    return true;
}

// Fast overlap-add FFT convolution of a 16-ch 3OA IR with a <=256-tap causal FIR (using 4096-pt RealFFT).
void convolve16ChWithFirFast(RealFFT& fft4096,
                             std::array<std::vector<float>, kNumSH>& io,
                             const std::vector<float>& fir) {
    constexpr int kN = 4096;
    const int firLen = static_cast<int>(fir.size());
    if (firLen <= 0 || firLen > 512) return;
    const int hop = kN - firLen + 1;
    const int half = kN / 2;

    std::vector<float> hTime(kN, 0.0f), hSpec(kN, 0.0f);
    std::memcpy(hTime.data(), fir.data(), sizeof(float) * static_cast<size_t>(firLen));
    fft4096.forward(hTime.data(), hSpec.data());

    std::vector<float> xTime(kN, 0.0f), xSpec(kN, 0.0f), ySpec(kN, 0.0f), yTime(kN, 0.0f);
    for (int q = 0; q < kNumSH; ++q) {
        auto& v = io[static_cast<size_t>(q)];
        const int nLen = static_cast<int>(v.size());
        if (nLen <= 0) continue;
        std::vector<float> out(static_cast<size_t>(nLen), 0.0f);
        for (int pos = 0; pos < nLen; pos += hop) {
            std::fill(xTime.begin(), xTime.end(), 0.0f);
            const int chunk = std::min(hop, nLen - pos);
            std::memcpy(xTime.data(), v.data() + pos, sizeof(float) * static_cast<size_t>(chunk));
            fft4096.forward(xTime.data(), xSpec.data());

            ySpec[0] = xSpec[0] * hSpec[0];
            ySpec[1] = xSpec[1] * hSpec[1];
            for (int k = 1; k < half; ++k) {
                const float xr = xSpec[static_cast<size_t>(2 * k)];
                const float xi = xSpec[static_cast<size_t>(2 * k + 1)];
                const float hr = hSpec[static_cast<size_t>(2 * k)];
                const float hi = hSpec[static_cast<size_t>(2 * k + 1)];
                ySpec[static_cast<size_t>(2 * k)]     = xr * hr - xi * hi;
                ySpec[static_cast<size_t>(2 * k + 1)] = xr * hi + xi * hr;
            }
            fft4096.inverse(ySpec.data(), yTime.data());
            const int copyN = std::min(kN, nLen - pos);
            for (int i = 0; i < copyN; ++i) {
                out[static_cast<size_t>(pos + i)] += yTime[static_cast<size_t>(i)];
            }
        }
        v = std::move(out);
    }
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

// Resample 16-ch IR from srcSampleRate -> targetSampleRate via obr::Resampler with +256 zero pad
// and exact sh_hrir_creator.cc impulse gain compensation (srcSampleRate / targetSampleRate)!
void resample16Ch(const std::array<std::vector<float>, kNumSH>& inSrc,
                  int srcSampleRate,
                  int targetSampleRate,
                  int maxOutFrames,
                  std::array<std::vector<float>, kNumSH>& out) {
    if (srcSampleRate == targetSampleRate || !obr::Resampler::AreSampleRatesSupported(srcSampleRate, targetSampleRate)) {
        for (int q = 0; q < kNumSH; ++q) {
            const int n = std::min(static_cast<int>(inSrc[static_cast<size_t>(q)].size()), maxOutFrames);
            out[static_cast<size_t>(q)].assign(inSrc[static_cast<size_t>(q)].begin(),
                                               inSrc[static_cast<size_t>(q)].begin() + n);
        }
        return;
    }

    const size_t inFrames = inSrc[0].size();
    const size_t padFrames = inFrames + 256u;
    obr::AudioBuffer inBuf(static_cast<size_t>(kNumSH), padFrames);
    inBuf.Clear();
    for (int q = 0; q < kNumSH; ++q) {
        std::memcpy(inBuf[static_cast<size_t>(q)].begin(),
                    inSrc[static_cast<size_t>(q)].data(),
                    sizeof(float) * std::min(inFrames, inSrc[static_cast<size_t>(q)].size()));
    }

    obr::Resampler resampler;
    resampler.ResetState();
    resampler.SetRateAndNumChannels(srcSampleRate, targetSampleRate, static_cast<size_t>(kNumSH));
    const size_t outFramesRaw = resampler.GetNextOutputLength(padFrames);
    obr::AudioBuffer outBuf(static_cast<size_t>(kNumSH), outFramesRaw);
    resampler.Process(inBuf, &outBuf);

    const float gainComp = static_cast<float>(srcSampleRate) / static_cast<float>(targetSampleRate);
    const int expectedFrames = static_cast<int>(std::ceil(
        static_cast<double>(inFrames) * static_cast<double>(targetSampleRate) / static_cast<double>(srcSampleRate))) + 32;
    const int nKeep = std::min({ static_cast<int>(outFramesRaw), expectedFrames, maxOutFrames });
    const bool truncated = (expectedFrames > maxOutFrames);
    const int fadeN = truncated ? std::min(nKeep / 4, std::max(64, targetSampleRate / 20)) : 0;

    for (int q = 0; q < kNumSH; ++q) {
        auto& dst = out[static_cast<size_t>(q)];
        dst.resize(static_cast<size_t>(nKeep));
        const auto ch = outBuf[static_cast<size_t>(q)];
        for (int n = 0; n < nKeep; ++n) {
            const float v = ch[static_cast<size_t>(n)] * gainComp;
            dst[static_cast<size_t>(n)] = std::isfinite(v) ? v : 0.0f;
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

// Compute active non-silent partition count inside [startSample .. startSample + maxParts*partSize) (-96 dB floor).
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
    const float thresh = peak * 1.585e-5f;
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

// Synthesize continuous ear-specific 1st+2nd-order physical shoebox mirror early reflections
// directly on `dEar` (exact O(3) diagonal ACN/SN3D reflections + 1-pole air absorption LPF)
// and blend seamlessly into continuous W_DF-adapted `physRoom` over physical mixing time [tMix0..tMix1].
void blendEarEarlyReflectionsIntoPhysicalRoom(
    const std::array<std::vector<float>, kNumSH>& dEarL,
    const std::array<std::vector<float>, kNumSH>& dEarR,
    std::array<std::vector<float>, kNumSH>& physRoomL,
    std::array<std::vector<float>, kNumSH>& physRoomR,
    VirtualRoom vroom, int sampleRate, int dEarPeak) {
    const double fs = static_cast<double>(std::clamp(sampleRate, 22050, 192000));
    const int dryLen = static_cast<int>(std::min(dEarL[0].size(), dEarR[0].size()));
    const int roomLen = static_cast<int>(std::min(physRoomL[0].size(), physRoomR[0].size()));
    if (dryLen <= 0 || roomLen <= dEarPeak + 64) return;

    const double mix0Ms = (vroom == VirtualRoom::ConcertHall) ? 46.0
                        : ((vroom == VirtualRoom::CinemaHall) ? 38.0 : 20.0);
    const double mix1Ms = (vroom == VirtualRoom::ConcertHall) ? 72.0
                        : ((vroom == VirtualRoom::CinemaHall) ? 62.0 : 35.0);
    const double delayScale = (vroom == VirtualRoom::ConcertHall) ? 2.15
                            : ((vroom == VirtualRoom::CinemaHall) ? 1.80 : 1.00);

    const int mix0 = std::clamp(dEarPeak + static_cast<int>(std::lround(mix0Ms * 0.001 * fs)), 0, roomLen);
    const int mix1 = std::clamp(dEarPeak + static_cast<int>(std::lround(mix1Ms * 0.001 * fs)), mix0 + 1, roomLen);
    const int erBufLen = std::min(roomLen, mix1 + 64);

    struct ShoeboxTap { float delayMs; float gain; uint8_t maskBits; float lpfAlpha; };
    // maskBits: bit0=mirrorX, bit1=mirrorY, bit2=mirrorZ (exact 1st + 2nd order shoebox image sources!)
    static constexpr ShoeboxTap kTaps[10] = {
        {  7.4f, +0.24f, 0b010, 0.58f }, // Side wall (Y)
        {  9.8f, -0.21f, 0b100, 0.54f }, // Ceiling/Floor (Z)
        { 12.6f, +0.18f, 0b001, 0.50f }, // Front/Rear wall (X)
        { 15.5f, -0.16f, 0b011, 0.46f }, // Side + Rear corner (XY)
        { 18.2f, +0.14f, 0b110, 0.43f }, // Side + Ceiling (YZ)
        { 21.4f, -0.12f, 0b101, 0.40f }, // Rear + Ceiling (XZ)
        { 24.3f, +0.11f, 0b010, 0.37f }, // 2nd-order Side
        { 27.6f, -0.10f, 0b111, 0.34f }, // Trihedral corner (XYZ)
        { 30.8f, +0.09f, 0b001, 0.31f }, // 2nd-order Front/Rear
        { 33.9f, -0.08f, 0b110, 0.28f }, // 2nd-order Side+Ceiling
    };

    std::array<std::vector<float>, kNumSH> erL{}, erR{};
    for (int q = 0; q < kNumSH; ++q) {
        erL[static_cast<size_t>(q)].assign(static_cast<size_t>(erBufLen), 0.0f);
        erR[static_cast<size_t>(q)].assign(static_cast<size_t>(erBufLen), 0.0f);
    }

    for (const auto& t : kTaps) {
        const int dOff = static_cast<int>(std::lround(t.delayMs * delayScale * 0.001 * fs));
        if (dOff >= erBufLen) continue;
        for (int q = 0; q < kNumSH; ++q) {
            float mSign = 1.0f;
            if (t.maskBits & 1u) mSign *= kMirrorX[q];
            if (t.maskBits & 2u) mSign *= kMirrorY[q];
            if (t.maskBits & 4u) mSign *= kMirrorZ[q];
            const float g = t.gain * mSign;
            const auto& sL = dEarL[static_cast<size_t>(q)];
            const auto& sR = dEarR[static_cast<size_t>(q)];
            auto& dstL = erL[static_cast<size_t>(q)];
            auto& dstR = erR[static_cast<size_t>(q)];
            float lpL = 0.0f, lpR = 0.0f;
            const float a = t.lpfAlpha;
            const int nMax = std::min(dryLen, erBufLen - dOff);
            for (int n = 0; n < nMax; ++n) {
                lpL += a * (sL[static_cast<size_t>(n)] - lpL);
                lpR += a * (sR[static_cast<size_t>(n)] - lpR);
                dstL[static_cast<size_t>(dOff + n)] += lpL * g;
                dstR[static_cast<size_t>(dOff + n)] += lpR * g;
            }
        }
    }

    // Match early-reflection isotropic energy to physRoom's early window [tStart..mix1] for a seamless boundary!
    const int winStart = std::clamp(dEarPeak + static_cast<int>(std::lround(5.0 * 0.001 * fs)), 0, erBufLen);
    double eEr = 0.0, ePhys = 0.0;
    for (int q = 0; q < kNumSH; ++q) {
        const double wq = kInv2n1[q];
        for (int n = winStart; n < mix1; ++n) {
            const double el = erL[static_cast<size_t>(q)][static_cast<size_t>(n)];
            const double er = erR[static_cast<size_t>(q)][static_cast<size_t>(n)];
            const double pl = physRoomL[static_cast<size_t>(q)][static_cast<size_t>(n)];
            const double pr = physRoomR[static_cast<size_t>(q)][static_cast<size_t>(n)];
            eEr += wq * (el * el + er * er);
            ePhys += wq * (pl * pl + pr * pr);
        }
    }
    const float erMatch = (eEr > 1e-18 && ePhys > 1e-18)
        ? static_cast<float>(std::clamp(std::sqrt(ePhys / eEr), 0.25, 3.0))
        : 1.0f;

    // Smooth raised-cosine mixing-time blend: 65% ear-convolved shoebox ER + 35% physical room before mix0,
    // transitioning smoothly across [mix0..mix1] to 100% continuous physical hall!
    constexpr float kEarlyEarShare = 0.65f;
    const float invSpan = 1.0f / static_cast<float>(std::max(1, mix1 - mix0));
    for (int q = 0; q < kNumSH; ++q) {
        auto& pL = physRoomL[static_cast<size_t>(q)];
        auto& pR = physRoomR[static_cast<size_t>(q)];
        const auto& eL = erL[static_cast<size_t>(q)];
        const auto& eR = erR[static_cast<size_t>(q)];
        for (int n = 0; n < mix1; ++n) {
            float earW = kEarlyEarShare;
            if (n >= mix0) {
                const float u = static_cast<float>(n - mix0) * invSpan;
                earW = kEarlyEarShare * 0.5f * (1.0f + std::cos(static_cast<float>(kPi) * u));
            }
            const float physW = 1.0f - earW;
            pL[static_cast<size_t>(n)] = physW * pL[static_cast<size_t>(n)] + earW * (eL[static_cast<size_t>(n)] * erMatch);
            pR[static_cast<size_t>(n)] = physW * pR[static_cast<size_t>(n)] + earW * (eR[static_cast<size_t>(n)] * erMatch);
        }
    }
}

// Frequency-dependent continuous room decay trimming (250 Hz LF/HF split, 30 ms half-Hann end fade).
void applyContinuousRoomDecayTrim(std::array<std::vector<float>, kNumSH>& roomL,
                                  std::array<std::vector<float>, kNumSH>& roomR,
                                  int sampleRate, int protectEnd, int decayPctQ) {
    if (decayPctQ >= 100) return;
    const double fs = static_cast<double>(std::clamp(sampleRate, 22050, 192000));
    const int maxLen = static_cast<int>(std::min(roomL[0].size(), roomR[0].size()));
    const int safeProt = std::clamp(protectEnd, 0, maxLen);
    if (maxLen <= safeProt + 128) return;

    const double dec = std::clamp(static_cast<double>(decayPctQ) * 0.01, 0.20, 1.0);
    const int tailSpan = maxLen - safeProt;
    const int minTail = static_cast<int>(std::lround(fs * 0.040));
    const int targetTail = std::clamp(static_cast<int>(std::lround(double(tailSpan) * dec)),
                                      std::min(tailSpan, minTail), tailSpan);
    const int newEnd = std::min(maxLen, safeProt + targetTail);
    const int fadeLen = std::min(std::max(128, static_cast<int>(std::lround(fs * 0.030))),
                                 std::max(1, targetTail / 2));

    const double tauLf = std::max(0.016, (static_cast<double>(targetTail) / fs) * 0.42);
    const double tauHf = std::max(0.020, (static_cast<double>(targetTail) / fs) * 0.50);

    auto trimEar = [&](std::array<std::vector<float>, kNumSH>& ear) {
        for (int q = 0; q < kNumSH; ++q) {
            auto& ch = ear[static_cast<size_t>(q)];
            SimpleLpf2 lfSplit;
            lfSplit.setLowPass(fs, 250.0, 0.7071);
            const int len = static_cast<int>(ch.size());
            for (int n = 0; n < std::min(len, newEnd); ++n) {
                const double x = static_cast<double>(ch[static_cast<size_t>(n)]);
                const double lf = lfSplit.tick(x);
                const double hf = x - lf;
                if (n <= safeProt) continue;
                const double dtSec = static_cast<double>(n - safeProt) / fs;
                const double wLf = std::exp(-dtSec / tauLf);
                const double wHf = std::exp(-dtSec / tauHf);
                double endFade = 1.0;
                if (n > newEnd - fadeLen) {
                    const double u = static_cast<double>(newEnd - n) / static_cast<double>(fadeLen);
                    endFade = 0.5 - 0.5 * std::cos(kPi * std::clamp(u, 0.0, 1.0));
                }
                ch[static_cast<size_t>(n)] = static_cast<float>((lf * wLf + hf * wHf) * endFade);
            }
            if (len > newEnd) ch.resize(static_cast<size_t>(newEnd));
        }
    };
    trimEar(roomL);
    trimEar(roomR);
}

// Integer-shift a 16-ch IR by `shiftSamples` (positive = delay, negative = advance) cleanly preserving length.
void shift16Ch(const std::array<std::vector<float>, kNumSH>& src, int shiftSamples,
               std::array<std::vector<float>, kNumSH>& dst) {
    for (int q = 0; q < kNumSH; ++q) {
        const auto& s = src[static_cast<size_t>(q)];
        const int n = static_cast<int>(s.size());
        auto& d = dst[static_cast<size_t>(q)];
        d.assign(static_cast<size_t>(n), 0.0f);
        for (int i = 0; i < n; ++i) {
            const int j = i - shiftSamples;
            if (j >= 0 && j < n) d[static_cast<size_t>(i)] = s[static_cast<size_t>(j)];
        }
    }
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

void AdjustableRoom3OADecoder::setCustomDryEar3OA(std::shared_ptr<const DryEar3OASnapshot> snap, uint32_t epoch) {
    std::lock_guard<std::mutex> lk(reqMu_);
    customDryEar_ = std::move(snap);
    customDryEarEpoch_ = epoch;
}

void AdjustableRoom3OADecoder::prepare(int sampleRate, const Obr3OAPool& obrPool, float obrRefAmbientEnergy) {
    shutdown();

    const int clampedSr = std::clamp(sampleRate, 22050, 192000);
    const bool srChanged = (clampedSr != sampleRate_);
    sampleRate_ = clampedSr;
    obrRefAmbEnergy_ = std::max(obrRefAmbientEnergy, 1e-6f);
    obrDirectPeakDelay_ = obrPool.measuredDirectPeakDelay();
    publishedPeakDelaySamples_.store(obrDirectPeakDelay_, std::memory_order_release);
    publishedActiveTaps_.store(kTailStartSample, std::memory_order_release);
    obrLowFreqDelay_ = obrPool.measuredLowFreqDelay();
    obrDirectLowFreqGain_ = obrPool.roomCal(RoomProfile::Direct).frontalLowFreqGain;
    obrDirectVocalGain_ = obrPool.roomCal(RoomProfile::Direct).frontalVocalGain;

    const int maxAssetFrames48k = std::max(cinema_asset::kNumFrames, concert_asset::kNumFrames);
    const int scaledMaxFrames = (sampleRate_ == 48000)
        ? maxAssetFrames48k
        : (static_cast<int>(std::ceil(static_cast<double>(maxAssetFrames48k) *
                                      static_cast<double>(sampleRate_) / 48000.0)) + 64);
    const int tailFrames = std::max(0, scaledMaxFrames - kTailStartSample);
    const int neededTailParts = std::clamp((tailFrames + kTailBlockSize - 1) / kTailBlockSize, 1, kHardMaxTailParts);
    maxTailParts_ = neededTailParts;

    if (srChanged || neededTailParts > allocatedMaxTailParts_) {
        poolAllocated_.store(false, std::memory_order_release);
        baseAssetsLoaded_ = false;
        cinemaBaseLoaded_ = false;
        concertBaseLoaded_ = false;
        dynCacheValid_ = false;
        allocatedMaxTailParts_ = 0;
        for (int k = 0; k < kNumSlots; ++k) slots_[static_cast<size_t>(k)].reset();
        rt_.reset();
        ku100DfPower_.clear();
        for (int q = 0; q < kNumSH; ++q) {
            obrDirTimeL_[static_cast<size_t>(q)].clear();
            obrDirTimeR_[static_cast<size_t>(q)].clear();
            obrAmbRoomTimeL_[static_cast<size_t>(q)].clear();
            obrAmbRoomTimeR_[static_cast<size_t>(q)].clear();
            obrRevRoomTimeL_[static_cast<size_t>(q)].clear();
            obrRevRoomTimeR_[static_cast<size_t>(q)].clear();
            cinRoomTimeL_[static_cast<size_t>(q)].clear();
            cinRoomTimeR_[static_cast<size_t>(q)].clear();
            conRoomTimeL_[static_cast<size_t>(q)].clear();
            conRoomTimeR_[static_cast<size_t>(q)].clear();
        }
        auto clearBase = [](PrecomputedBase& b) {
            b.dirNumParts = 2;
            b.headRoomNumParts = kHeadParts;
            b.tailNumParts = 0;
            b.tailBankSlot = -1;
            b.tailBankId = 0;
            for (int q = 0; q < kNumSH; ++q) {
                b.dirSpecL[static_cast<size_t>(q)].reset();
                b.dirSpecR[static_cast<size_t>(q)].reset();
                b.headRoomSpecL[static_cast<size_t>(q)].reset();
                b.headRoomSpecR[static_cast<size_t>(q)].reset();
                b.tailSpecL[static_cast<size_t>(q)].reset();
                b.tailSpecR[static_cast<size_t>(q)].reset();
            }
        };
        for (auto& b : bases_) clearBase(b);
        clearBase(dynBase_);
        for (auto& tb : dynTailBanks_) {
            tb.id = 0;
            tb.numParts = 0;
            for (int q = 0; q < kNumSH; ++q) {
                tb.specL[static_cast<size_t>(q)].reset();
                tb.specR[static_cast<size_t>(q)].reset();
            }
        }
    } else if (poolAllocated_.load(std::memory_order_acquire) && rt_) {
        for (int k = 0; k < kNumSlots; ++k) {
            if (slots_[static_cast<size_t>(k)]) {
                slots_[static_cast<size_t>(k)]->owned.store(false, std::memory_order_relaxed);
                slots_[static_cast<size_t>(k)]->slotGen = 0;
            }
        }
        rt_->rtCurSlot = -1;
        rt_->rtPrevSlot = -1;
        rt_->rtStagedSlot = -1;
        rt_->rtTailBankSlot = -1;
        rt_->rtTailBankId = 0;
        rt_->tailStageState = TailStageState::Idle;
        rt_->tailStageReady = false;
        rt_->rtFadeTotal = std::clamp(sampleRate_ / 100, 64, kTailBlockSize);
        rt_->rtFadePos = rt_->rtFadeTotal;
        resetRtState();
    }

    {
        std::lock_guard<std::mutex> lk(reqMu_);
        stopWorker_ = false;
        reqSeq_ = 0;
        doneSeq_ = 0;
        hasLastReqKey_ = false;
        lastReqKey_ = AdjustableRoomSpecKey{};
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

void AdjustableRoom3OADecoder::requestBuildAsync(VirtualRoom room, RoomProfile profile, float distanceM,
                                                 int earId, uint32_t earEpoch,
                                                 float decayPct, bool earlyRefOn) noexcept {
    if (!workerRunning_) return;
    if (earId == 0 && isNativeObrRoomPath(room, profile, distanceM)) {
        desiredIsNative_.store(true, std::memory_order_release);
        return;
    }

    AdjustableRoomSpecKey key{};
    key.earId = std::clamp(earId, 0, 4);
    key.earEpoch = (key.earId == 4) ? earEpoch : 0u;
    key.room = room;
    key.profile = profile;
    key.distCm = quantizeListeningDistanceCm(room, distanceM);
    key.decayPctQ = (key.earId == 0) ? 100 : std::clamp(static_cast<int>(std::lround(decayPct * 100.0f)), 20, 100);
    key.earlyRefOn = (key.earId == 0) ? false : earlyRefOn;

    const bool wasNative = desiredIsNative_.exchange(false, std::memory_order_acq_rel);

    bool notify = false;
    {
        std::lock_guard<std::mutex> lk(reqMu_);
        if (stopWorker_) return;
        if (hasLastReqKey_ && key == lastReqKey_ && !wasNative) {
            return;
        }
        const uint64_t nextGen = ++reqSeq_;
        if (wasNative && (!hasLastReqKey_ || !(key == lastReqKey_))) {
            entryMinGen_.store(nextGen, std::memory_order_release);
        }
        hasLastReqKey_ = true;
        lastReqKey_ = key;
        latestReq_ = BuildRequest{ key, nextGen };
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
// Worker Thread (Lazy Asset Load + Pre-FFT + Multi-Ear Assembly + <0.15 ms Drag!)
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
                if (req.key.earId == 0) {
                    if (req.key.room == VirtualRoom::CinemaHall) {
                        ready = ensureCinemaBaseLoadedLocked();
                    } else if (req.key.room == VirtualRoom::ConcertHall) {
                        ready = ensureConcertBaseLoadedLocked();
                    }
                } else {
                    ready = ensureDynBaseLoadedLocked(req.key);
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

int AdjustableRoom3OADecoder::claimDynTailBankLocked(int avoidBankSlot) noexcept {
    auto isReferenced = [&](int bankSlot) noexcept -> bool {
        for (int k = 0; k < kNumSlots; ++k) {
            if (!slots_[static_cast<size_t>(k)]) continue;
            if (slots_[static_cast<size_t>(k)]->owned.load(std::memory_order_acquire) &&
                slots_[static_cast<size_t>(k)]->tailBankSlot == bankSlot) {
                return true;
            }
        }
        return false;
    };

    // Pass 1: find an unreferenced dynamic tail bank avoiding `avoidBankSlot`
    for (int i = 0; i < kNumDynTailBanks; ++i) {
        const int bs = kNumBases + i;
        if (bs == avoidBankSlot) continue;
        if (!isReferenced(bs)) return i;
    }
    // Pass 2: allow `avoidBankSlot` if unreferenced
    if (avoidBankSlot >= kNumBases && avoidBankSlot < kNumBases + kNumDynTailBanks && !isReferenced(avoidBankSlot)) {
        return avoidBankSlot - kNumBases;
    }
    return -1;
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
    base.tailBankSlot = (base.tailNumParts > 0) ? bIdx : -1;
    base.tailBankId = (base.tailNumParts > 0) ? static_cast<uint64_t>(bIdx + 1) : 0ULL;
    base.peakDelaySamples = obrDirectPeakDelay_;
    base.lowFreqDelaySamples = obrLowFreqDelay_;
    base.directLowFreqGain = obrDirectLowFreqGain_;
    base.directVocalGain = obrDirectVocalGain_;
    base.roomActiveTaps = (base.tailNumParts > 0)
        ? (kTailStartSample + base.tailNumParts * kTailBlockSize)
        : (base.headRoomNumParts * kBlockSize);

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
    ku100DfPower_ = compute3OADiffusePower2048(obrDirTimeL_, obrDirTimeR_);

    // Base 0: OBR Ambient
    {
        std::array<std::vector<float>, kNumSH> ambD_L{}, ambD_R{};
        splitObrDirectAndRoom(*aL, sampleRate_, ambD_L, obrAmbRoomTimeL_);
        splitObrDirectAndRoom(*aR, sampleRate_, ambD_R, obrAmbRoomTimeR_);
        if (cancelRequested_.load(std::memory_order_acquire)) return false;
        prepBaseLocked(0, ambD_L, ambD_R, obrAmbRoomTimeL_, obrAmbRoomTimeR_);
        const double base0Ref = bases_[0].eDD + 2.0 * bases_[0].eDR + bases_[0].eRR;
        if (base0Ref > 1e-9) {
            obrRefAmbEnergy_ = static_cast<float>(base0Ref);
        }
    }

    // Base 1: OBR Reverberant
    {
        std::array<std::vector<float>, kNumSH> revD_L{}, revD_R{};
        splitObrDirectAndRoom(*vL, sampleRate_, revD_L, obrRevRoomTimeL_);
        splitObrDirectAndRoom(*vR, sampleRate_, revD_R, obrRevRoomTimeR_);
        if (cancelRequested_.load(std::memory_order_acquire)) return false;
        prepBaseLocked(1, revD_L, revD_R, obrRevRoomTimeL_, obrRevRoomTimeR_);
    }

    baseAssetsLoaded_ = true;
    return true;
}

bool AdjustableRoom3OADecoder::ensureCinemaBaseLoadedLocked() {
    if (cinemaBaseLoaded_) return true;
    if (cancelRequested_.load(std::memory_order_acquire)) return false;

    static_assert(cinema_asset::kRefDistanceM == virtualRoomDefaultDistanceM(VirtualRoom::CinemaHall),
                  "cinema_asset::kRefDistanceM drifted from virtualRoomDefaultDistanceM(CinemaHall)");

    std::array<std::vector<float>, kNumSH> cin48L{}, cin48R{};
    cinema_asset::unpackCinemaRoomOnly48k(cin48L, cin48R);
    if (cancelRequested_.load(std::memory_order_acquire)) return false;

    const int maxOutFrames = kTailStartSample + maxTailParts_ * kTailBlockSize;
    resample16Ch(cin48L, 48000, sampleRate_, maxOutFrames, cinRoomTimeL_);
    resample16Ch(cin48R, 48000, sampleRate_, maxOutFrames, cinRoomTimeR_);
    if (cancelRequested_.load(std::memory_order_acquire)) return false;

    prepBaseLocked(2, obrDirTimeL_, obrDirTimeR_, cinRoomTimeL_, cinRoomTimeR_);
    if (cancelRequested_.load(std::memory_order_acquire)) return false;

    cinemaBaseLoaded_ = true;
    return true;
}

bool AdjustableRoom3OADecoder::ensureConcertBaseLoadedLocked() {
    if (concertBaseLoaded_) return true;
    if (cancelRequested_.load(std::memory_order_acquire)) return false;

    static_assert(concert_asset::kRefDistanceM == virtualRoomDefaultDistanceM(VirtualRoom::ConcertHall),
                  "concert_asset::kRefDistanceM drifted from virtualRoomDefaultDistanceM(ConcertHall)");

    std::array<std::vector<float>, kNumSH> con48L{}, con48R{};
    concert_asset::unpackConcertRoomOnly48k(con48L, con48R);
    if (cancelRequested_.load(std::memory_order_acquire)) return false;

    const int maxOutFrames = kTailStartSample + maxTailParts_ * kTailBlockSize;
    resample16Ch(con48L, 48000, sampleRate_, maxOutFrames, conRoomTimeL_);
    resample16Ch(con48R, 48000, sampleRate_, maxOutFrames, conRoomTimeR_);
    if (cancelRequested_.load(std::memory_order_acquire)) return false;

    prepBaseLocked(3, obrDirTimeL_, obrDirTimeR_, conRoomTimeL_, conRoomTimeR_);
    if (cancelRequested_.load(std::memory_order_acquire)) return false;

    concertBaseLoaded_ = true;
    return true;
}

bool AdjustableRoom3OADecoder::ensureDynBaseLoadedLocked(const AdjustableRoomSpecKey& key) {
    const DynCacheKey cKey{ key.earId, key.earEpoch, key.room, key.profile, key.decayPctQ, key.earlyRefOn };
    if (dynCacheValid_ && cKey == dynCacheKey_) {
        // Verify cached dynamic tail bank (if any) was not overwritten
        if (dynBase_.tailNumParts == 0) return true;
        const int idx = dynBase_.tailBankSlot - kNumBases;
        if (idx >= 0 && idx < kNumDynTailBanks && dynTailBanks_[static_cast<size_t>(idx)].id == dynBase_.tailBankId) {
            return true;
        }
    }

    // 1. Obtain immutable dry 3OA ear snapshot (built-in measured OR custom 3D .sofa)
    std::shared_ptr<const DryEar3OASnapshot> snap;
    if (key.earId >= 1 && key.earId <= 3) {
        snap = builtin_pinna::getBuiltinDryEar3OA48k(static_cast<PinnaProfileId>(key.earId));
    } else if (key.earId == 4) {
        std::lock_guard<std::mutex> lk(reqMu_);
        snap = customDryEar_;
    }
    if (!snap || snap->shL[0].empty()) return false;

    // 2. Resample dry ear to sampleRate_ (with +256 zero pad) if needed
    std::array<std::vector<float>, kNumSH> dEarL{}, dEarR{};
    const int maxDryTaps = kMaxDirectParts * kBlockSize;
    resample16Ch(snap->shL, snap->sampleRate, sampleRate_, maxDryTaps, dEarL);
    resample16Ch(snap->shR, snap->sampleRate, sampleRate_, maxDryTaps, dEarR);
    if (cancelRequested_.load(std::memory_order_acquire)) return false;

    int dEarPeak = 64, dEarLfDel = 64;
    float dEarLfGain = 0.60f, dEarVocGain = 0.60f;
    measureDryEarFrontalMetrics(dEarL, dEarR, sampleRate_, dEarPeak, dEarLfDel, dEarLfGain, dEarVocGain);

    // 3. Assemble continuous full-length room-only IR at sampleRate_ (decoupled from kTailStartSample = 4096!)
    const bool wantRoom = (key.profile != RoomProfile::Direct) || key.earlyRefOn;
    std::array<std::vector<float>, kNumSH> roomL{}, roomR{};
    if (!wantRoom) {
        for (int q = 0; q < kNumSH; ++q) {
            roomL[static_cast<size_t>(q)].assign(kBlockSize, 0.0f);
            roomR[static_cast<size_t>(q)].assign(kBlockSize, 0.0f);
        }
    } else {
        if (key.room == VirtualRoom::CinemaHall) {
            if (!ensureCinemaBaseLoadedLocked()) return false;
            roomL = cinRoomTimeL_;
            roomR = cinRoomTimeR_;
        } else if (key.room == VirtualRoom::ConcertHall) {
            if (!ensureConcertBaseLoadedLocked()) return false;
            roomL = conRoomTimeL_;
            roomR = conRoomTimeR_;
        } else {
            const bool useRev = (key.profile == RoomProfile::Reverberant);
            const int shift = dEarPeak - obrDirectPeakDelay_;
            shift16Ch(useRev ? obrRevRoomTimeL_ : obrAmbRoomTimeL_, shift, roomL);
            shift16Ch(useRev ? obrRevRoomTimeR_ : obrAmbRoomTimeR_, shift, roomR);
        }
        if (cancelRequested_.load(std::memory_order_acquire)) return false;

        // Apply continuous causal minimum-phase diffuse-field ear transfer W_DF(f) from t = 0..end!
        const auto earDfP = compute3OADiffusePower2048(dEarL, dEarR);
        std::vector<float> wDfFir;
        if (buildMinPhaseDiffuseTransfer(earDfP, ku100DfPower_, sampleRate_, wDfFir)) {
            convolve16ChWithFirFast(buildTailFft_, roomL, wDfFir);
            convolve16ChWithFirFast(buildTailFft_, roomR, wDfFir);
        }
        if (cancelRequested_.load(std::memory_order_acquire)) return false;

        // Blend ear-specific 1st+2nd-order shoebox mirror early reflections into physical room over mixing time!
        blendEarEarlyReflectionsIntoPhysicalRoom(dEarL, dEarR, roomL, roomR, key.room, sampleRate_, dEarPeak);

        // Direct + EarlyRef toggle: crisp intimate externalization (0.55x level, 95 ms smooth cap)
        if (key.profile == RoomProfile::Direct && key.earlyRefOn) {
            const int capLen = std::min(static_cast<int>(roomL[0].size()),
                                        dEarPeak + static_cast<int>(std::lround(0.095 * double(sampleRate_))));
            const int fadeN = std::min(capLen / 3, std::max(64, static_cast<int>(std::lround(0.025 * double(sampleRate_)))));
            for (int q = 0; q < kNumSH; ++q) {
                auto& vL = roomL[static_cast<size_t>(q)];
                auto& vR = roomR[static_cast<size_t>(q)];
                if (static_cast<int>(vL.size()) > capLen) vL.resize(static_cast<size_t>(capLen));
                if (static_cast<int>(vR.size()) > capLen) vR.resize(static_cast<size_t>(capLen));
                for (int n = 0; n < static_cast<int>(vL.size()); ++n) {
                    float w = 0.55f;
                    if (n >= capLen - fadeN) {
                        const float u = static_cast<float>(capLen - 1 - n) / static_cast<float>(std::max(1, fadeN));
                        w *= 0.5f - 0.5f * std::cos(static_cast<float>(kPi) * u);
                    }
                    vL[static_cast<size_t>(n)] *= w;
                    vR[static_cast<size_t>(n)] *= w;
                }
            }
        }

        // Apply continuous frequency-dependent pinnaDecayPct trim BEFORE Stage 1 / Stage 2 slicing!
        const int protectEnd = dEarPeak + static_cast<int>(std::lround(0.004 * double(sampleRate_)));
        applyContinuousRoomDecayTrim(roomL, roomR, sampleRate_, protectEnd, key.decayPctQ);
    }

    if (cancelRequested_.load(std::memory_order_acquire)) return false;

    // 4. Compute exact Parseval BS.1770 quadratic form + Stage 1 head & Stage 2 immutable dynTailBank!
    computeQuadraticBs1770AndFrontal(
        dEarL, dEarR, roomL, roomR, sampleRate_, dEarLfDel,
        dynBase_.eDD, dynBase_.eDR, dynBase_.eRR,
        dynBase_.vDD, dynBase_.vDR, dynBase_.vRR,
        dynBase_.lfDirSigned, dynBase_.lfRoomProj);

    dynBase_.dirNumParts = computeActivePartitionsRange(dEarL, dEarR, 0, kBlockSize, kMaxDirectParts, 1);
    dynBase_.headRoomNumParts = wantRoom
        ? std::max(dynBase_.dirNumParts, computeActivePartitionsRange(roomL, roomR, 0, kBlockSize, kHeadParts, 1))
        : dynBase_.dirNumParts;
    dynBase_.tailNumParts = wantRoom
        ? computeActivePartitionsRange(roomL, roomR, kTailStartSample, kTailBlockSize, maxTailParts_, 0)
        : 0;
    dynBase_.peakDelaySamples = dEarPeak;
    dynBase_.lowFreqDelaySamples = dEarLfDel;
    dynBase_.directLowFreqGain = dEarLfGain;
    dynBase_.directVocalGain = dEarVocGain;
    dynBase_.roomActiveTaps = (dynBase_.tailNumParts > 0)
        ? (kTailStartSample + dynBase_.tailNumParts * kTailBlockSize)
        : (dynBase_.headRoomNumParts * kBlockSize);

    AlignedBuf padHead;
    padHead.allocate(kFftSize);
    auto buildHead = [&](const std::array<std::vector<float>, kNumSH>& src,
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
    buildHead(dEarL, dynBase_.dirNumParts, dynBase_.dirSpecL);
    buildHead(dEarR, dynBase_.dirNumParts, dynBase_.dirSpecR);
    buildHead(roomL, dynBase_.headRoomNumParts, dynBase_.headRoomSpecL);
    buildHead(roomR, dynBase_.headRoomNumParts, dynBase_.headRoomSpecR);

    if (dynBase_.tailNumParts > 0) {
        // Reclaim any unconsumed pending slot before claiming a dynamic tail bank!
        const uint64_t prevP = pendingPacked_.exchange(kEmptyPending, std::memory_order_acq_rel);
        const int reclaimed = unpackSlotIdx(prevP);
        if (reclaimed >= 0 && reclaimed < kNumSlots) {
            slots_[static_cast<size_t>(reclaimed)]->owned.store(false, std::memory_order_release);
        }
        const int bankIdx = claimDynTailBankLocked(dynBase_.tailBankSlot);
        if (bankIdx < 0) return false;
        auto& tb = dynTailBanks_[static_cast<size_t>(bankIdx)];
        tb.numParts = dynBase_.tailNumParts;
        tb.id = ++nextDynTailBankId_;

        AlignedBuf padTail;
        padTail.allocate(kTailFftSize);
        auto buildTail = [&](const std::array<std::vector<float>, kNumSH>& src,
                             std::array<AlignedBuf, kNumSH>& dst) {
            for (int q = 0; q < kNumSH; ++q) {
                dst[static_cast<size_t>(q)].allocate(static_cast<size_t>(tb.numParts) * kTailFftSize);
                const auto& v = src[static_cast<size_t>(q)];
                for (int p = 0; p < tb.numParts; ++p) {
                    padTail.zero();
                    const int s0 = kTailStartSample + p * kTailBlockSize;
                    const int n = std::max(0, std::min(kTailBlockSize, static_cast<int>(v.size()) - s0));
                    if (n > 0) std::memcpy(padTail.data(), v.data() + s0, sizeof(float) * static_cast<size_t>(n));
                    buildTailFft_.forwardUnorderedAligned(
                        padTail.data(), dst[static_cast<size_t>(q)].data() + static_cast<size_t>(p) * kTailFftSize);
                }
            }
        };
        buildTail(roomL, tb.specL);
        buildTail(roomR, tb.specR);

        dynBase_.tailBankSlot = kNumBases + bankIdx;
        dynBase_.tailBankId = tb.id;
    } else {
        dynBase_.tailBankSlot = -1;
        dynBase_.tailBankId = 0ULL;
    }

    dynCacheKey_ = cKey;
    dynCacheValid_ = true;
    return true;
}

void AdjustableRoom3OADecoder::ensurePoolAllocatedLocked() {
    if (poolAllocated_.load(std::memory_order_acquire)) return;

    const size_t headSpecElems = static_cast<size_t>(kHeadParts) * kFftSize;
    const size_t dirSpecElems = static_cast<size_t>(kMaxDirectParts) * kFftSize;
    for (int k = 0; k < kNumSlots; ++k) {
        auto slot = std::make_unique<KernelSlot>();
        slot->owned.store(false, std::memory_order_relaxed);
        for (int q = 0; q < kNumSH; ++q) {
            slot->headSpecL[static_cast<size_t>(q)].allocate(headSpecElems);
            slot->headSpecR[static_cast<size_t>(q)].allocate(headSpecElems);
            slot->directSpecL[static_cast<size_t>(q)].allocate(dirSpecElems);
            slot->directSpecR[static_cast<size_t>(q)].allocate(dirSpecElems);
        }
        slots_[static_cast<size_t>(k)] = std::move(slot);
    }

    auto rt = std::make_unique<RtState>();
    rt->headFft.prepare(kFftSize);
    rt->tailFft.prepare(kTailFftSize);
    rt->rtFadeTotal = std::clamp(sampleRate_ / 100, 64, kTailBlockSize);
    rt->rtFadePos = rt->rtFadeTotal;

    const size_t tailFdlElems = static_cast<size_t>(maxTailParts_) * kTailFftSize;
    for (int q = 0; q < kNumSH; ++q) {
        rt->headFdl[static_cast<size_t>(q)].allocate(headSpecElems);
        rt->dirFdl[static_cast<size_t>(q)].allocate(dirSpecElems);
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
    poolAllocated_.store(true, std::memory_order_release);
}

int AdjustableRoom3OADecoder::claimSlotLocked() noexcept {
    const uint64_t prev = pendingPacked_.exchange(kEmptyPending, std::memory_order_acq_rel);
    const int reclaimed = unpackSlotIdx(prev);
    if (reclaimed >= 0 && reclaimed < kNumSlots) {
        return reclaimed;
    }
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

    const PrecomputedBase* basePtr = nullptr;
    if (req.key.earId == 0) {
        int baseIdx = 0;
        if (req.key.room == VirtualRoom::ConcertHall)      baseIdx = 3;
        else if (req.key.room == VirtualRoom::CinemaHall)  baseIdx = 2;
        else baseIdx = (req.key.profile == RoomProfile::Reverberant) ? 1 : 0;
        basePtr = &bases_[static_cast<size_t>(baseIdx)];
    } else {
        basePtr = &dynBase_;
    }
    const auto& base = *basePtr;

    const bool pureDry = (req.key.earId != 0 && req.key.profile == RoomProfile::Direct && !req.key.earlyRefOn);
    const float distM = static_cast<float>(req.key.distCm) * 0.01f;
    const float r0 = virtualRoomDefaultDistanceM(req.key.room);
    const double dScale = 1.0;
    double gScale = pureDry ? 0.0 : static_cast<double>(distM / r0);
    if (!pureDry && req.key.profile == RoomProfile::Ambient) {
        if (req.key.room == VirtualRoom::CinemaHall) {
            gScale *= std::pow(10.0, static_cast<double>(cinema_asset::kAmbientGainDb) / 20.0);
        } else if (req.key.room == VirtualRoom::ConcertHall) {
            gScale *= std::pow(10.0, static_cast<double>(concert_asset::kAmbientGainDb) / 20.0);
        }
    }

    // Exact O(1) Horizontal-Equator Parseval BS.1770-4 * IEC 60268-1 diffuse normalization to obrRefAmbEnergy_!
    const double eCur = std::max(1e-12, dScale * dScale * base.eDD +
                                        2.0 * dScale * gScale * base.eDR +
                                        gScale * gScale * base.eRR);
    const double normG = std::clamp(std::sqrt(static_cast<double>(obrRefAmbEnergy_) / eCur), 0.10, 4.0);

    const float wDir = static_cast<float>(normG * dScale);
    const float wRoom = static_cast<float>(normG * gScale);

    // Pure linear blend of ONLY Stage 1 (<= 16 head partitions -> < 0.15 ms, ZERO FFTs, ZERO tail copy!)
    auto& slot = *slots_[static_cast<size_t>(slotIdx)];
    const int nHeadParts = std::clamp(base.headRoomNumParts, 1, kHeadParts);
    const int nDirParts = std::clamp(base.dirNumParts, 1, std::min(kMaxDirectParts, nHeadParts));
    slot.headNumParts = nHeadParts;
    slot.directNumParts = nDirParts;
    slot.tailBankSlot = pureDry ? -1 : base.tailBankSlot;
    slot.tailBankId = pureDry ? 0ULL : base.tailBankId;
    slot.tailNumParts = pureDry ? 0 : std::clamp(base.tailNumParts, 0, allocatedMaxTailParts_);
    slot.tailGain = wRoom;
    slot.specKey = req.key;
    slot.slotGen = req.gen;

    // Scale per-slot directSpec so Direct split (vocalDirectMix / Workshop Direct) also matches ear level cleanly!
    const float directNormScale = (req.key.earId == 0)
        ? 1.0f
        : static_cast<float>(std::clamp(std::sqrt(static_cast<double>(obrRefAmbEnergy_) / std::max(base.eDD, 1e-12)), 0.10, 4.0));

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
        float* dstDirL = slot.directSpecL[static_cast<size_t>(q)].data();
        float* dstDirR = slot.directSpecR[static_cast<size_t>(q)].data();
        const float* dSpecL = base.dirSpecL[static_cast<size_t>(q)].data();
        const float* dSpecR = base.dirSpecR[static_cast<size_t>(q)].data();
        const float* rSpecL = base.headRoomSpecL[static_cast<size_t>(q)].data();
        const float* rSpecR = base.headRoomSpecR[static_cast<size_t>(q)].data();

        for (size_t i = 0; i < dirFloats; ++i) {
            dstDirL[i] = directNormScale * dSpecL[i];
            dstDirR[i] = directNormScale * dSpecR[i];
            dstL[i] = wDir * dSpecL[i] + wRoom * rSpecL[i];
            dstR[i] = wDir * dSpecR[i] + wRoom * rSpecR[i];
        }
        for (size_t i = dirFloats; i < totFloats; ++i) {
            dstL[i] = wRoom * rSpecL[i];
            dstR[i] = wRoom * rSpecR[i];
        }
    }

    const double vCur = std::max(1e-12, dScale * dScale * base.vDD +
                                        2.0 * dScale * gScale * base.vDR +
                                        gScale * gScale * base.vRR);
    const float vocalGain = static_cast<float>(std::clamp(normG * std::sqrt(vCur), 0.05, 4.0));
    const float dirVocalGain = static_cast<float>(std::clamp(
        static_cast<double>(directNormScale) * std::sqrt(std::max(base.vDD, 1e-12)), 0.05, 4.0));
    const float dirLfGain = (req.key.earId == 0)
        ? obrDirectLowFreqGain_
        : static_cast<float>(std::clamp(static_cast<double>(directNormScale) * static_cast<double>(base.directLowFreqGain), -4.0, 4.0));

    const double rawLf = normG * (dScale * base.lfDirSigned + gScale * base.lfRoomProj);
    const double signLf = (base.lfDirSigned < 0.0) ? -1.0 : 1.0;
    const double minLfMag = 0.85 * static_cast<double>(vocalGain) *
                            (std::abs(dirLfGain) / std::max(std::abs(dirVocalGain), 0.05f));
    const double safeLfMag = std::clamp(std::max(std::abs(rawLf), minLfMag), 0.05, 4.0);

    slot.metrics.sampleRate = sampleRate_;
    slot.metrics.builtEarId = req.key.earId;
    slot.metrics.builtRoom = req.key.room;
    slot.metrics.builtProfile = req.key.profile;
    slot.metrics.builtDistanceM = distM;
    slot.metrics.peakDelaySamples = base.peakDelaySamples;
    slot.metrics.lowFreqDelaySamples = base.lowFreqDelaySamples;
    slot.metrics.frontalLowFreqGain = static_cast<float>(signLf * safeLfMag);
    slot.metrics.frontalVocalGain = vocalGain;
    slot.metrics.directLowFreqGain = dirLfGain;
    slot.metrics.directVocalGain = (req.key.earId == 0) ? obrDirectVocalGain_ : dirVocalGain;
    slot.metrics.roomNumParts = nHeadParts + slot.tailNumParts * (kTailBlockSize / kBlockSize);
    slot.metrics.roomActiveTaps = pureDry ? (nDirParts * kBlockSize) : base.roomActiveTaps;
    publishedPeakDelaySamples_.store(slot.metrics.peakDelaySamples, std::memory_order_release);
    publishedActiveTaps_.store(slot.metrics.roomActiveTaps, std::memory_order_release);

    if (cancelRequested_.load(std::memory_order_acquire) ||
        desiredIsNative_.load(std::memory_order_acquire)) {
        slot.owned.store(false, std::memory_order_release);
        return;
    }

    const uint64_t packed = packPending(slotIdx, req.gen);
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
    if (r.rtCurSlot >= 0 && r.rtCurSlot < kNumSlots) {
        r.rtTailBankSlot = slots_[static_cast<size_t>(r.rtCurSlot)]->tailBankSlot;
        r.rtTailBankId = slots_[static_cast<size_t>(r.rtCurSlot)]->tailBankId;
    } else {
        r.rtTailBankSlot = -1;
        r.rtTailBankId = 0ULL;
    }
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

    if (!forceImmediate && r.tailStageReady && r.rtStagedSlot >= 0 && r.rtStagedSlot < kNumSlots) {
        r.rtPrevSlot = r.rtCurSlot;
        r.rtCurSlot = r.rtStagedSlot;
        r.rtStagedSlot = -1;
        r.tailStageReady = false;
        r.tailStageState = TailStageState::Idle;
        r.rtTailBankSlot = slots_[static_cast<size_t>(r.rtCurSlot)]->tailBankSlot;
        r.rtTailBankId = slots_[static_cast<size_t>(r.rtCurSlot)]->tailBankId;
        r.prevTailEmitL.swapWith(r.tailEmitL);
        r.tailEmitL.swapWith(r.altTailEmitL);
        r.prevTailEmitR.swapWith(r.tailEmitR);
        r.tailEmitR.swapWith(r.altTailEmitR);
        r.rtFadePos = 0;
        return;
    }

    if (!forceImmediate && r.rtPrevSlot >= 0 && r.rtFadePos < r.rtFadeTotal) {
        return;
    }

    if (!forceImmediate && r.rtStagedSlot >= 0 && r.rtStagedSlot < kNumSlots) {
        const uint64_t peek = pendingPacked_.load(std::memory_order_acquire);
        const int peekIdx = unpackSlotIdx(peek);
        if (peekIdx < 0 || peekIdx >= kNumSlots) return;

        const uint64_t peekTailId = slots_[static_cast<size_t>(peekIdx)]->tailBankId;
        const uint64_t stagedTailId = slots_[static_cast<size_t>(r.rtStagedSlot)]->tailBankId;
        if (peekTailId != stagedTailId && peekTailId != r.rtTailBankId) {
            return;
        }

        const uint64_t taken = pendingPacked_.exchange(kEmptyPending, std::memory_order_acq_rel);
        const int pend = unpackSlotIdx(taken);
        if (pend < 0 || pend >= kNumSlots) return;
        const uint64_t pendTailId = slots_[static_cast<size_t>(pend)]->tailBankId;
        if (pendTailId == stagedTailId) {
            if (r.rtStagedSlot != pend && r.rtStagedSlot != r.rtCurSlot) {
                slots_[static_cast<size_t>(r.rtStagedSlot)]->owned.store(false, std::memory_order_release);
            }
            r.rtStagedSlot = pend;
        } else if (pendTailId == r.rtTailBankId) {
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
            if (r.rtStagedSlot != pend && r.rtStagedSlot != r.rtCurSlot) {
                slots_[static_cast<size_t>(r.rtStagedSlot)]->owned.store(false, std::memory_order_release);
            }
            r.rtStagedSlot = pend;
            r.tailStageReady = false;
            r.tailStageState = (r.tailSub == 0) ? TailStageState::WarmingAltTail : TailStageState::WaitingChunkStart;
        }
        return;
    }

    const uint64_t packed = pendingPacked_.exchange(kEmptyPending, std::memory_order_acq_rel);
    const int pend = unpackSlotIdx(packed);
    if (pend < 0 || pend >= kNumSlots) return;

    const int pendBankSlot = slots_[static_cast<size_t>(pend)]->tailBankSlot;
    const uint64_t pendTailId = slots_[static_cast<size_t>(pend)]->tailBankId;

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
        r.rtTailBankSlot = pendBankSlot;
        r.rtTailBankId = pendTailId;
        r.tailStageState = TailStageState::Idle;
        r.tailStageReady = false;
        r.rtFadePos = r.rtFadeTotal;
    } else if (pendTailId == r.rtTailBankId) {
        r.rtPrevSlot = r.rtCurSlot;
        r.rtCurSlot = pend;
        r.rtFadePos = 0;
    } else {
        r.rtStagedSlot = pend;
        r.tailStageReady = false;
        r.tailStageState = (r.tailSub == 0) ? TailStageState::WarmingAltTail : TailStageState::WaitingChunkStart;
    }
}

bool AdjustableRoom3OADecoder::prepareBlockRt(bool wantAdjustable, const AdjustableRoomSpecKey& reqKey,
                                              bool wasUsingAdjustable,
                                              AdjustableRoomMetrics& outMetrics,
                                              bool deferResetOnExit) noexcept {
    if (!wantAdjustable) {
        if (wasUsingAdjustable && !deferResetOnExit) {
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

    // Cold entry from native OBR or sleep wakeup: strict full SpecKey match (ear + epoch + room + profile + ER)
    // AND exact (distCm + decayPctQ) OR monotonic gen >= entryMinGen_!
    const uint64_t minGen = entryMinGen_.load(std::memory_order_acquire);
    auto matchesCold = [&](const KernelSlot& sl, uint64_t gen) noexcept -> bool {
        const auto& sk = sl.specKey;
        const bool sameCore = (sk.earId == reqKey.earId) &&
                              (sk.earEpoch == reqKey.earEpoch) &&
                              (sk.room == reqKey.room) &&
                              (sk.profile == reqKey.profile) &&
                              (sk.earlyRefOn == reqKey.earlyRefOn);
        if (!sameCore) return false;
        return (sk.distCm == reqKey.distCm && sk.decayPctQ == reqKey.decayPctQ) || (gen >= minGen);
    };

    const uint64_t pendPeek = pendingPacked_.load(std::memory_order_acquire);
    const int pendIdx = unpackSlotIdx(pendPeek);
    if (pendIdx >= 0 && pendIdx < kNumSlots) {
        if (matchesCold(*slots_[static_cast<size_t>(pendIdx)], unpackGen(pendPeek))) {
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
        if (matchesCold(curSl, curSl.slotGen)) {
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
    auto& fft = rt_->headFft;
    for (int q = 0; q < kNumSH; ++q) {
        const float* kLBase = specL[static_cast<size_t>(q)].data();
        const float* kRBase = specR[static_cast<size_t>(q)].data();
        const float* xBase = fdl[static_cast<size_t>(q)].data();
        if (!kLBase || !kRBase || !xBase) continue;

        int p = 0;
        for (; p + 1 < numParts; p += 2) {
            int f0 = head - p;
            if (f0 < 0) f0 += maxParts;
            int f1 = f0 - 1;
            if (f1 < 0) f1 += maxParts;
            fft.convolveAccumulateDualEar2xUnorderedAligned(
                xBase + static_cast<size_t>(f0) * kFftSize,
                kLBase + static_cast<size_t>(p) * kFftSize,
                kRBase + static_cast<size_t>(p) * kFftSize,
                xBase + static_cast<size_t>(f1) * kFftSize,
                kLBase + static_cast<size_t>(p + 1) * kFftSize,
                kRBase + static_cast<size_t>(p + 1) * kFftSize,
                accL, accR);
        }
        if (p < numParts) {
            int fIdx = head - p;
            if (fIdx < 0) fIdx += maxParts;
            fft.convolveAccumulateDualEarUnorderedAligned(
                xBase + static_cast<size_t>(fIdx) * kFftSize,
                kLBase + static_cast<size_t>(p) * kFftSize,
                kRBase + static_cast<size_t>(p) * kFftSize,
                accL, accR);
        }
    }
}

int AdjustableRoom3OADecoder::tailNumPartsForBank(int bankSlot) const noexcept {
    if (bankSlot >= 0 && bankSlot < kNumBases) {
        return std::min(bases_[static_cast<size_t>(bankSlot)].tailNumParts, allocatedMaxTailParts_);
    }
    if (bankSlot >= kNumBases && bankSlot < kNumBases + kNumDynTailBanks) {
        return std::min(dynTailBanks_[static_cast<size_t>(bankSlot - kNumBases)].numParts, allocatedMaxTailParts_);
    }
    return 0;
}

void AdjustableRoom3OADecoder::accumulateTailChannel(int bankSlot, int q, int fdlHead,
                                                     float* accL, float* accR) noexcept {
    const int nParts = tailNumPartsForBank(bankSlot);
    if (nParts <= 0) return;

    const float* kLBase = nullptr;
    const float* kRBase = nullptr;
    if (bankSlot >= 0 && bankSlot < kNumBases) {
        const auto& b = bases_[static_cast<size_t>(bankSlot)];
        kLBase = b.tailSpecL[static_cast<size_t>(q)].data();
        kRBase = b.tailSpecR[static_cast<size_t>(q)].data();
    } else if (bankSlot >= kNumBases && bankSlot < kNumBases + kNumDynTailBanks) {
        const auto& tb = dynTailBanks_[static_cast<size_t>(bankSlot - kNumBases)];
        kLBase = tb.specL[static_cast<size_t>(q)].data();
        kRBase = tb.specR[static_cast<size_t>(q)].data();
    }
    const float* xBase = rt_->tailFdl[static_cast<size_t>(q)].data();
    if (!kLBase || !kRBase || !xBase) return;

    auto& fft = rt_->tailFft;
    const int maxParts = allocatedMaxTailParts_;
    int p = 0;
    for (; p + 1 < nParts; p += 2) {
        int f0 = fdlHead - p;
        if (f0 < 0) f0 += maxParts;
        int f1 = f0 - 1;
        if (f1 < 0) f1 += maxParts;
        fft.convolveAccumulateDualEar2xUnorderedAligned(
            xBase + static_cast<size_t>(f0) * kTailFftSize,
            kLBase + static_cast<size_t>(p) * kTailFftSize,
            kRBase + static_cast<size_t>(p) * kTailFftSize,
            xBase + static_cast<size_t>(f1) * kTailFftSize,
            kLBase + static_cast<size_t>(p + 1) * kTailFftSize,
            kRBase + static_cast<size_t>(p + 1) * kTailFftSize,
            accL, accR);
    }
    if (p < nParts) {
        int fIdx = fdlHead - p;
        if (fIdx < 0) fIdx += maxParts;
        fft.convolveAccumulateDualEarUnorderedAligned(
            xBase + static_cast<size_t>(fIdx) * kTailFftSize,
            kLBase + static_cast<size_t>(p) * kTailFftSize,
            kRBase + static_cast<size_t>(p) * kTailFftSize,
            accL, accR);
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

    if (s == 0 && r.tailStageState == TailStageState::WaitingChunkStart && r.rtStagedSlot >= 0) {
        r.tailStageState = TailStageState::WarmingAltTail;
    }
    const bool warmingAlt = (r.tailStageState == TailStageState::WarmingAltTail &&
                             r.rtStagedSlot >= 0 && r.rtStagedSlot < kNumSlots);
    const int altBankSlot = warmingAlt ? slots_[static_cast<size_t>(r.rtStagedSlot)]->tailBankSlot : -1;

    const size_t subOff = static_cast<size_t>(s) * kBlockSize;
    for (int q = 0; q < kNumSH; ++q) {
        float* dst = r.tailInRing[static_cast<size_t>(stageIdx)][static_cast<size_t>(q)].data() + subOff;
        if (shAmb && shAmb[q]) {
            std::memcpy(dst, shAmb[q], sizeof(float) * kBlockSize);
        } else {
            std::memset(dst, 0, sizeof(float) * kBlockSize);
        }
    }

    if (s == 0) {
        r.tailAccL.zero();
        r.tailAccR.zero();
        if (warmingAlt) {
            r.altTailAccL.zero();
            r.altTailAccR.zero();
        }
    }

    for (int qi = 0; qi < 2; ++qi) {
        const int q = 2 * s + qi;
        float* tb = r.tailTimeBuf.data();
        std::memcpy(tb, r.tailInRing[static_cast<size_t>(prevIdx)][static_cast<size_t>(q)].data(),
                    sizeof(float) * kTailBlockSize);
        std::memcpy(tb + kTailBlockSize, r.tailInRing[static_cast<size_t>(curIdx)][static_cast<size_t>(q)].data(),
                    sizeof(float) * kTailBlockSize);
        r.tailFft.forwardUnorderedAligned(
            tb, r.tailFdl[static_cast<size_t>(q)].data() + static_cast<size_t>(r.tailFdlHead) * kTailFftSize);

        accumulateTailChannel(r.rtTailBankSlot, q, r.tailFdlHead, r.tailAccL.data(), r.tailAccR.data());
        if (warmingAlt) {
            accumulateTailChannel(altBankSlot, q, r.tailFdlHead, r.altTailAccL.data(), r.altTailAccR.data());
        }
    }

    // -------------------------------------------------------------------------
    // Stage 1 (Uniform Head B = 256, <= 16 parts) + Per-Slot Direct Split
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

    const int maxDirPartsActive = std::max(cur->directNumParts, prev ? prev->directNumParts : 0);
    if (hasDir) {
        r.dirDrainBlocks = maxDirPartsActive + 2;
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

    accumulateHeadFdl(cur->headSpecL.data(), cur->headSpecR.data(), r.headFdl,
                      r.headFdlHead, cur->headNumParts, kHeadParts,
                      r.headAccL.data(), r.headAccR.data(), /*clearAcc=*/true);
    if (runDir) {
        accumulateHeadFdl(cur->directSpecL.data(), cur->directSpecR.data(), r.dirFdl,
                          r.dirFdlHead, cur->directNumParts, kMaxDirectParts,
                          r.headAccL.data(), r.headAccR.data(), /*clearAcc=*/false);
    }
    constexpr float kInvHeadFft = 1.0f / static_cast<float>(kFftSize);
    r.headFft.scaleUnorderedDualEarAligned(r.headAccL.data(), r.headAccR.data(), kInvHeadFft);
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
            accumulateHeadFdl(prev->directSpecL.data(), prev->directSpecR.data(), r.dirFdl,
                              r.dirFdlHead, prev->directNumParts, kMaxDirectParts,
                              r.headPrevAccL.data(), r.headPrevAccR.data(), /*clearAcc=*/false);
        }
        r.headFft.scaleUnorderedDualEarAligned(r.headPrevAccL.data(), r.headPrevAccR.data(), kInvHeadFft);
        r.headFft.inverseUnorderedAligned(r.headPrevAccL.data(), r.headPrevOutL.data());
        r.headFft.inverseUnorderedAligned(r.headPrevAccR.data(), r.headPrevOutR.data());

        const float* prevHeadL = r.headPrevOutL.data() + kBlockSize;
        const float* prevHeadR = r.headPrevOutR.data() + kBlockSize;
        const bool crossBaseFade = (prev->tailBankId != cur->tailBankId);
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

    if (s == 7) {
        constexpr float kInvTailFft = 1.0f / static_cast<float>(kTailFftSize);
        if (tailNumPartsForBank(r.rtTailBankSlot) > 0) {
            r.tailFft.scaleUnorderedDualEarAligned(r.tailAccL.data(), r.tailAccR.data(), kInvTailFft);
            r.tailFft.inverseUnorderedAligned(r.tailAccL.data(), r.tailIfftOutL.data());
            r.tailFft.inverseUnorderedAligned(r.tailAccR.data(), r.tailIfftOutR.data());
            std::memcpy(r.tailEmitL.data(), r.tailIfftOutL.data() + kTailBlockSize, sizeof(float) * kTailBlockSize);
            std::memcpy(r.tailEmitR.data(), r.tailIfftOutR.data() + kTailBlockSize, sizeof(float) * kTailBlockSize);
        } else {
            r.tailEmitL.zero();
            r.tailEmitR.zero();
        }

        if (warmingAlt) {
            if (tailNumPartsForBank(altBankSlot) > 0) {
                r.tailFft.scaleUnorderedDualEarAligned(r.altTailAccL.data(), r.altTailAccR.data(), kInvTailFft);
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

        r.tailWorkIdx = (r.tailWorkIdx + 1) % 3;
        r.tailFdlHead = (r.tailFdlHead + 1) % allocatedMaxTailParts_;
    }

    r.tailSub = (s + 1) & 7;
}

}  // namespace spatial
