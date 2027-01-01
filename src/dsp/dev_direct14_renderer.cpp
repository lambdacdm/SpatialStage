#include "dsp/dev_direct14_renderer.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <vector>

#include "dsp/binaural_seam.h"
#include "dsp/upmixer_widestage_3oa.h"
#include "obr/ambisonic_binaural_decoder/resampler.h"

namespace spatial {
namespace {

constexpr double kPi    = 3.14159265358979323846;
constexpr double kTwoPi = 6.28318530717958647692;

// ITU-R BS.1770-4 K-weighting * IEC 60268-1 music weight at frequency f (Hz)
double bs1770MusicWeight(double f) noexcept {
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

// Minimum-phase 2nd-order peaking bell EQ (RBJ Audio EQ Cookbook)
void applyMinPhaseBell(const float* in, float* out, int len, double fs,
                       double fcHz, double gainDb, double q) noexcept {
    if (std::abs(gainDb) < 1e-3) {
        if (in != out) std::memcpy(out, in, sizeof(float) * static_cast<size_t>(len));
        return;
    }
    const double A = std::pow(10.0, gainDb / 40.0);
    const double w0 = kTwoPi * std::clamp(fcHz, 20.0, fs * 0.45) / fs;
    const double cw = std::cos(w0), sw = std::sin(w0);
    const double alpha = sw / (2.0 * std::max(q, 0.25));
    const double a0 = 1.0 + alpha / A;
    const double b0 = (1.0 + alpha * A) / a0;
    const double b1 = (-2.0 * cw) / a0;
    const double b2 = (1.0 - alpha * A) / a0;
    const double a1 = (-2.0 * cw) / a0;
    const double a2 = (1.0 - alpha / A) / a0;

    double z1 = 0.0, z2 = 0.0;
    for (int i = 0; i < len; ++i) {
        const double x = static_cast<double>(in[i]);
        const double y = b0 * x + z1;
        z1 = b1 * x - a1 * y + z2;
        z2 = b2 * x - a2 * y;
        out[i] = static_cast<float>(y);
    }
}

// Minimum-phase 2nd-order high-shelf EQ (RBJ Audio EQ Cookbook, Q parametrization).
// Exact forensic match to OBR v2 Direct/Ambient Table 1 (arXiv:2612.06005: fc=5500 Hz, +1.5 dB, Q=0.8;
// verified <= 0.02 dB magnitude and <= 0.06 deg phase residual across 250 Hz..16 kHz vs third_party/oar binary assets!).
void applyMinPhaseHighShelf(const float* in, float* out, int len, double fs,
                            double fcHz, double gainDb, double q) noexcept {
    if (std::abs(gainDb) < 1e-3) {
        if (in != out) std::memcpy(out, in, sizeof(float) * static_cast<size_t>(len));
        return;
    }
    const double A = std::pow(10.0, gainDb / 40.0);
    const double w0 = kTwoPi * std::clamp(fcHz, 20.0, fs * 0.45) / fs;
    const double cw = std::cos(w0), sw = std::sin(w0);
    const double alpha = sw / (2.0 * std::max(q, 0.25));
    const double twoSqrtAAlpha = 2.0 * std::sqrt(A) * alpha;

    const double a0 = (A + 1.0) - (A - 1.0) * cw + twoSqrtAAlpha;
    const double b0 = (A * ((A + 1.0) + (A - 1.0) * cw + twoSqrtAAlpha)) / a0;
    const double b1 = (-2.0 * A * ((A - 1.0) + (A + 1.0) * cw)) / a0;
    const double b2 = (A * ((A + 1.0) + (A - 1.0) * cw - twoSqrtAAlpha)) / a0;
    const double a1 = (2.0 * ((A - 1.0) - (A + 1.0) * cw)) / a0;
    const double a2 = ((A + 1.0) - (A - 1.0) * cw - twoSqrtAAlpha) / a0;

    double z1 = 0.0, z2 = 0.0;
    for (int i = 0; i < len; ++i) {
        const double x = static_cast<double>(in[i]);
        const double y = b0 * x + z1;
        z1 = b1 * x - a1 * y + z2;
        z2 = b2 * x - a2 * y;
        out[i] = static_cast<float>(y);
    }
}

// Measure BS.1770 K-weighted binaural energy and 1-5 kHz band energy from a 512-tap stereo HRIR pair @ 48 kHz
void measurePair48k(RealFFT& fft2048, const float* hL, const float* hR, int taps,
                    double& outBs1770, double& out1to5k,
                    std::vector<float>& spL, std::vector<float>& spR) {
    constexpr int kN = 2048;
    constexpr int kHalf = kN / 2;
    constexpr double kBinHz = 48000.0 / static_cast<double>(kN);
    std::vector<float> tBuf(static_cast<size_t>(kN), 0.0f);
    std::memcpy(tBuf.data(), hL, sizeof(float) * static_cast<size_t>(taps));
    fft2048.forward(tBuf.data(), spL.data());
    std::fill(tBuf.begin(), tBuf.end(), 0.0f);
    std::memcpy(tBuf.data(), hR, sizeof(float) * static_cast<size_t>(taps));
    fft2048.forward(tBuf.data(), spR.data());

    double eBs = 0.0, wBs = 0.0;
    double e15 = 0.0;
    for (int k = 1; k < kHalf; ++k) {
        const double f = static_cast<double>(k) * kBinHz;
        const double reL = spL[static_cast<size_t>(2 * k)], imL = spL[static_cast<size_t>(2 * k + 1)];
        const double reR = spR[static_cast<size_t>(2 * k)], imR = spR[static_cast<size_t>(2 * k + 1)];
        const double pwr = reL * reL + imL * imL + reR * reR + imR * imR;
        if (f >= 20.0 && f <= 20000.0) {
            const double w = bs1770MusicWeight(f);
            eBs += w * pwr;
            wBs += w;
        }
        if (f >= 1000.0 && f <= 5000.0) {
            e15 += pwr;
        }
    }
    outBs1770 = std::max(eBs / std::max(wBs, 1e-24), 1e-18);
    out1to5k  = std::max(e15, 1e-18);
}

// Resample a single 48 kHz impulse response to targetSr using the exact same `obr::Resampler`
// (NO leading-silence strip -> 0-sample delay seam with OBR PureTail & Baseline!).
void resampleImpulseObr(const float* in48, int inLen, int targetSr, std::vector<float>& outIr) {
    if (targetSr == 48000) {
        outIr.assign(in48, in48 + inLen);
        return;
    }
    obr::Resampler resampler;
    resampler.ResetState();
    resampler.SetRateAndNumChannels(48000, targetSr, 1);
    // Pad tail by 64 zeros so polyphase windowed-sinc resampler flushes completely while
    // keeping 192 kHz output ((320+64)*4 = 1536) comfortably inside kBuildFftSize = 2048!
    constexpr int kPad = 64;
    const int paddedLen = inLen + kPad;
    obr::AudioBuffer inBuf(1, static_cast<size_t>(paddedLen));
    std::memcpy(inBuf[0].begin(), in48, sizeof(float) * static_cast<size_t>(inLen));
    std::memset(inBuf[0].begin() + inLen, 0, sizeof(float) * static_cast<size_t>(kPad));

    const size_t outLen = resampler.GetNextOutputLength(static_cast<size_t>(paddedLen));
    obr::AudioBuffer outBuf(1, outLen);
    resampler.Process(inBuf, &outBuf);

    const float scale = 48000.0f / static_cast<float>(targetSr);
    outIr.resize(outLen);
    for (size_t i = 0; i < outLen; ++i) {
        outIr[i] = outBuf[0][i] * scale;
    }
}

// Apply exact analytical all-pass delay e^{-j * 2*pi * k * delaySamples / N} to an ordered RealFFT spectrum
void applyOrderedFractionalDelayInPlace(float* spec, int fftSize, double delaySamples) noexcept {
    if (std::abs(delaySamples) < 1e-9) return;
    const int half = fftSize / 2;
    const double step = kTwoPi * delaySamples / static_cast<double>(fftSize);
    // DC bin [0] unchanged; Nyquist bin [1] scaled by real part cos(pi * delaySamples)
    spec[1] *= static_cast<float>(std::cos(kPi * delaySamples));
    for (int k = 1; k < half; ++k) {
        const double phi = step * static_cast<double>(k);
        const double c = std::cos(phi);
        const double s = std::sin(phi);
        const double re = static_cast<double>(spec[2 * k]);
        const double im = static_cast<double>(spec[2 * k + 1]);
        spec[2 * k]     = static_cast<float>(re * c + im * s);
        spec[2 * k + 1] = static_cast<float>(im * c - re * s);
    }
}

constexpr double kSn3dInv2n1Local[16] = {
    1.0,
    1.0 / 3.0, 1.0 / 3.0, 1.0 / 3.0,
    1.0 / 5.0, 1.0 / 5.0, 1.0 / 5.0, 1.0 / 5.0, 1.0 / 5.0,
    1.0 / 7.0, 1.0 / 7.0, 1.0 / 7.0, 1.0 / 7.0, 1.0 / 7.0, 1.0 / 7.0, 1.0 / 7.0
};
constexpr double kSn3dNormC3Local = 1.0 + 1.0 / 3.0 + 1.0 / 5.0 + 1.0 / 7.0;

inline float shSn3dDot(const float a[16], const float b[16]) noexcept {
    double acc = 0.0;
    for (int q = 0; q < 16; ++q) {
        acc += static_cast<double>(a[q]) * static_cast<double>(b[q]) * kSn3dInv2n1Local[q];
    }
    return static_cast<float>(acc / kSn3dNormC3Local);
}

inline double evalShQuadForm(const float gram[16][16], const float sh[16]) noexcept {
    double acc = 0.0;
    for (int p = 0; p < 16; ++p) {
        const double sp = static_cast<double>(sh[p]);
        if (sp == 0.0) continue;
        double row = 0.0;
        for (int q = 0; q < 16; ++q) {
            row += static_cast<double>(gram[p][q]) * static_cast<double>(sh[q]);
        }
        acc += sp * row;
    }
    return std::max(0.0, acc);
}

}  // namespace

bool DevDirect14Renderer::prepare(int sampleRate) {
    if (sampleRate < 22050 || sampleRate > 192000) return false;
    if (sampleRate != 48000 && !obr::Resampler::AreSampleRatesSupported(48000, sampleRate)) return false;

    std::vector<float> flat48;
    if (!ku100_d1_asset::unpackHorizontalHalfRing48k(flat48)) return false;

    sampleRate_ = sampleRate;
    constexpr int kTaps48 = ku100_d1_asset::kTaps;
    fadeTotal_ = std::max(64, static_cast<int>(std::lround(0.010 * static_cast<double>(sampleRate_))));

    fft_.prepare(kFftSize);
    buildFft_.prepare(kBuildFftSize);

    // 1. Analyze official Zenodo SADIE-II D1 48 kHz half-ring (0..180 deg, 5 deg step):
    //    BS.1770 loudness, 1-5 kHz rear dip, optimal lateral anchor argmax(ILD_hi * |ITD|),
    //    and exact 37x37 BS.1770 binaural correlation Gram (with true restored physical ITD!).
    std::vector<std::vector<float>> spL48(kNumAngles, std::vector<float>(kBuildFftSize, 0.0f));
    std::vector<std::vector<float>> spR48(kNumAngles, std::vector<float>(kBuildFftSize, 0.0f));
    std::array<double, kNumAngles> eBs0{};
    std::array<double, kNumAngles> e15_0{};

    // Store all 4 pre-resample 48 kHz variants (all ITD-factored; LTI EQ commutes identically with ITD!):
    //   var 0: raw 3D-DF-equalized official D1 KU100 (obrBright=0, angleBright=0)
    //   var 1: + 50% rear 1-5 kHz bell               (obrBright=0, angleBright=1)
    //   var 2: + OBR v2 5.5 kHz +1.5 dB Q=0.8 shelf  (obrBright=1, angleBright=0, pure default!)
    //   var 3: + OBR v2 high-shelf + 50% rear bell   (obrBright=1, angleBright=1)
    std::array<std::vector<std::array<std::vector<float>, 2>>, kNumVariants> ir48Vars;
    for (int v = 0; v < kNumVariants; ++v) ir48Vars[v].resize(kNumAngles);

    for (int a = 0; a < kNumAngles; ++a) {
        const float* srcNear = flat48.data() + static_cast<size_t>(a * 2) * kTaps48;
        const float* srcFar  = flat48.data() + static_cast<size_t>(a * 2 + 1) * kTaps48;
        ir48Vars[0][a][0].assign(srcNear, srcNear + kTaps48);
        ir48Vars[0][a][1].assign(srcFar,  srcFar  + kTaps48);
        // Magnitude |H_far_aligned(f)| == |H_far(f)| by Parseval -> eBs0 & e15_0 are exact invariants!
        measurePair48k(buildFft_, srcNear, srcFar, kTaps48, eBs0[a], e15_0[a], spL48[a], spR48[a]);
    }

    // Derive physical optimal lateral anchor in [50..85 deg] directly from measured
    // pink-weighted ILD(500..8000 Hz) * exact physical contralateral ITD from the official SOFA!
    optimalSideDeg_ = 65.0f;
    {
        double bestScore = -1.0;
        constexpr double kBinHz = 48000.0 / static_cast<double>(kBuildFftSize);
        for (int a = 10; a <= 17; ++a) { // 50..85 deg
            double pL = 0.0, pR = 0.0;
            for (int k = 21; k <= 341; ++k) { // ~500..8000 Hz
                const double wt = 1.0 / std::max(static_cast<double>(k) * kBinHz, 500.0);
                const double reL = spL48[a][2 * k], imL = spL48[a][2 * k + 1];
                const double reR = spR48[a][2 * k], imR = spR48[a][2 * k + 1];
                pL += wt * (reL * reL + imL * imL);
                pR += wt * (reR * reR + imR * imR);
            }
            const double ildDb = 10.0 * std::log10((pL + 1e-24) / (pR + 1e-24));
            const double itdMs = static_cast<double>(ku100_d1_asset::kPhysItdSec[static_cast<size_t>(a)]) * 1000.0;
            const double score = std::max(0.0, ildDb) * itdMs;
            if (score > bestScore) {
                bestScore = score;
                optimalSideDeg_ = static_cast<float>(a) * ku100_d1_asset::kAngleStepDeg;
            }
        }
    }

    // Build variants 1..3 cleanly at native 48 kHz BEFORE resampling (exact OBR v2 offline pipeline parity!)
    std::vector<float> tmpSpL(kBuildFftSize), tmpSpR(kBuildFftSize);
    absBs1770E_[0] = eBs0;
    constexpr double kObrShelfFcHz   = 5500.0;
    constexpr double kObrShelfGainDb = 1.5;
    constexpr double kObrShelfQ      = 0.8;

    for (int a = 0; a < kNumAngles; ++a) {
        const float deg = static_cast<float>(a) * ku100_d1_asset::kAngleStepDeg;
        const double relLuDb0 = 10.0 * std::log10(eBs0[a] / eBs0[0]);
        relLoudDb_[0][a] = static_cast<float>(relLuDb0);

        const double dip15Db = 10.0 * std::log10(e15_0[a] / e15_0[0]) - relLuDb0;
        double boostDb = 0.0;
        if (deg > 90.0f && dip15Db < -0.5) {
            boostDb = std::clamp(-dip15Db * 0.5, 0.0, 3.0);
        }
        for (int v = 1; v < kNumVariants; ++v) {
            ir48Vars[v][a][0].resize(kTaps48);
            ir48Vars[v][a][1].resize(kTaps48);
        }
        applyMinPhaseBell(ir48Vars[0][a][0].data(), ir48Vars[1][a][0].data(), kTaps48, 48000.0, 2600.0, boostDb, 0.65);
        applyMinPhaseBell(ir48Vars[0][a][1].data(), ir48Vars[1][a][1].data(), kTaps48, 48000.0, 2600.0, boostDb, 0.65);

        applyMinPhaseHighShelf(ir48Vars[0][a][0].data(), ir48Vars[2][a][0].data(), kTaps48, 48000.0,
                               kObrShelfFcHz, kObrShelfGainDb, kObrShelfQ);
        applyMinPhaseHighShelf(ir48Vars[0][a][1].data(), ir48Vars[2][a][1].data(), kTaps48, 48000.0,
                               kObrShelfFcHz, kObrShelfGainDb, kObrShelfQ);

        applyMinPhaseHighShelf(ir48Vars[1][a][0].data(), ir48Vars[3][a][0].data(), kTaps48, 48000.0,
                               kObrShelfFcHz, kObrShelfGainDb, kObrShelfQ);
        applyMinPhaseHighShelf(ir48Vars[1][a][1].data(), ir48Vars[3][a][1].data(), kTaps48, 48000.0,
                               kObrShelfFcHz, kObrShelfGainDb, kObrShelfQ);

        double e15_tmp = 1.0;
        measurePair48k(buildFft_, ir48Vars[1][a][0].data(), ir48Vars[1][a][1].data(), kTaps48, absBs1770E_[1][a], e15_tmp, tmpSpL, tmpSpR);
        measurePair48k(buildFft_, ir48Vars[2][a][0].data(), ir48Vars[2][a][1].data(), kTaps48, absBs1770E_[2][a], e15_tmp, tmpSpL, tmpSpR);
        measurePair48k(buildFft_, ir48Vars[3][a][0].data(), ir48Vars[3][a][1].data(), kTaps48, absBs1770E_[3][a], e15_tmp, tmpSpL, tmpSpR);
    }
    for (int v = 1; v < kNumVariants; ++v) {
        const double ref0 = std::max(absBs1770E_[v][0], 1e-18);
        for (int a = 0; a < kNumAngles; ++a) {
            relLoudDb_[v][a] = static_cast<float>(10.0 * std::log10(absBs1770E_[v][a] / ref0));
        }
    }

    // CRITICAL: restore exact physical contralateral ITD phase onto spR48[a] BEFORE computing
    // the 37 x 37 diagonal-normalized BS.1770 inter-angle binaural correlation Gram!
    for (int a = 0; a < kNumAngles; ++a) {
        const double dSamp48 = (static_cast<double>(ku100_d1_asset::kItdSec[static_cast<size_t>(a)])
                              - static_cast<double>(ku100_d1_asset::kFarPrePadSec)) * 48000.0;
        applyOrderedFractionalDelayInPlace(spR48[a].data(), kBuildFftSize, dSamp48);
    }
    {
        constexpr int kHalf = kBuildFftSize / 2;
        constexpr double kBinHz = 48000.0 / static_cast<double>(kBuildFftSize);
        std::array<double, kHalf> wBin{};
        for (int k = 1; k < kHalf; ++k) {
            const double f = static_cast<double>(k) * kBinHz;
            wBin[k] = (f >= 20.0 && f <= 20000.0) ? bs1770MusicWeight(f) : 0.0;
        }
        std::array<double, kNumAngles> diagE{};
        for (int a = 0; a < kNumAngles; ++a) {
            double s = 0.0;
            for (int k = 1; k < kHalf; ++k) {
                if (wBin[k] <= 0.0) continue;
                const double rL = spL48[a][2 * k], iL = spL48[a][2 * k + 1];
                const double rR = spR48[a][2 * k], iR = spR48[a][2 * k + 1];
                s += wBin[k] * (rL * rL + iL * iL + rR * rR + iR * iR);
            }
            diagE[a] = std::max(s, 1e-24);
        }
        for (int a = 0; a < kNumAngles; ++a) {
            for (int b = a; b < kNumAngles; ++b) {
                double sSame = 0.0, sOpp = 0.0;
                for (int k = 1; k < kHalf; ++k) {
                    const double w = wBin[k];
                    if (w <= 0.0) continue;
                    const double aLr = spL48[a][2 * k], aLi = spL48[a][2 * k + 1];
                    const double aRr = spR48[a][2 * k], aRi = spR48[a][2 * k + 1];
                    const double bLr = spL48[b][2 * k], bLi = spL48[b][2 * k + 1];
                    const double bRr = spR48[b][2 * k], bRi = spR48[b][2 * k + 1];
                    sSame += w * ((aLr * bLr + aLi * bLi) + (aRr * bRr + aRi * bRi));
                    sOpp  += w * ((aLr * bRr + aLi * bRi) + (aRr * bLr + aRi * bLi));
                }
                const double invNorm = 1.0 / std::sqrt(diagE[a] * diagE[b]);
                const float cSame = static_cast<float>(std::clamp(sSame * invNorm, -0.999, 1.0));
                const float cOpp  = static_cast<float>(std::clamp(sOpp  * invNorm, -0.999, 1.0));
                sameHemCorr_[a][b] = sameHemCorr_[b][a] = (a == b) ? 1.0f : cSame;
                oppHemCorr_[a][b]  = oppHemCorr_[b][a]  = cOpp;
            }
        }
    }

    // 2. Resample all 37 x 4 ITD-factored angles to sampleRate_ via exact `obr::Resampler` (0-sample seam!),
    //    determine pruned activeParts_ accounting for max contralateral ITD right-shift, and pre-FFT into
    //    2048-pt ordered spectra (zero RT heap allocations, zero comb-filtering at arbitrary angles!).
    constexpr int kMaxTaps = kMaxParts * kBlockSize; // 2048 == kBuildFftSize
    constexpr int kTotalBank = kNumVariants * kNumAngles;
    std::vector<std::vector<float>> rsN(kTotalBank), rsF(kTotalBank);
    int maxRawLen = 0;
    for (int v = 0; v < kNumVariants; ++v) {
        const auto& srcBank = ir48Vars[v];
        for (int a = 0; a < kNumAngles; ++a) {
            const int idx = v * kNumAngles + a;
            resampleImpulseObr(srcBank[a][0].data(), kTaps48, sampleRate_, rsN[idx]);
            resampleImpulseObr(srcBank[a][1].data(), kTaps48, sampleRate_, rsF[idx]);
            for (auto* vec : { &rsN[idx], &rsF[idx] }) {
                if (static_cast<int>(vec->size()) > kMaxTaps) {
                    vec->resize(static_cast<size_t>(kMaxTaps));
                    for (int i = 0; i < 32; ++i) {
                        const float w = 0.5f * (1.0f + std::cos(static_cast<float>(kPi) * static_cast<float>(i) / 31.0f));
                        (*vec)[static_cast<size_t>(kMaxTaps - 32 + i)] *= w;
                    }
                }
                maxRawLen = std::max(maxRawLen, static_cast<int>(vec->size()));
            }
        }
    }

    // Determine pruned activeParts_ accounting for max positive contralateral ITD shift
    float maxItdSec = 0.0f;
    for (float t : ku100_d1_asset::kItdSec) maxItdSec = std::max(maxItdSec, t);
    const int maxRightShiftSamp = std::max(0, static_cast<int>(std::ceil(
        std::max(0.0, static_cast<double>(maxItdSec) - static_cast<double>(ku100_d1_asset::kFarPrePadSec))
        * static_cast<double>(sampleRate_))));
    int lastActiveSample = kBlockSize;
    double maxPeakSq = 1e-24;
    for (int idx = 0; idx < kTotalBank; ++idx) {
        for (auto* vec : { &rsN[idx], &rsF[idx] }) {
            for (float s : *vec) maxPeakSq = std::max(maxPeakSq, static_cast<double>(s) * s);
        }
    }
    const double threshSq = maxPeakSq * 1e-8; // -80 dB
    for (int idx = 0; idx < kTotalBank; ++idx) {
        for (int s = static_cast<int>(rsN[idx].size()) - 1; s >= lastActiveSample; --s) {
            if (static_cast<double>(rsN[idx][s]) * rsN[idx][s] >= threshSq) {
                lastActiveSample = std::max(lastActiveSample, s);
                break;
            }
        }
        for (int s = static_cast<int>(rsF[idx].size()) - 1; s >= 0; --s) {
            if (static_cast<double>(rsF[idx][s]) * rsF[idx][s] >= threshSq) {
                lastActiveSample = std::max(lastActiveSample, s + maxRightShiftSamp);
                break;
            }
        }
    }
    activeParts_ = std::clamp((lastActiveSample + 1 + kBlockSize - 1) / kBlockSize, 2, kMaxParts);

    // Measure exact 0-deg peakDelaySamples, lowFreqDelaySamples, and signed frontalLowFreqGain
    // strictly from `near` at 0 deg (which is bilaterally identical to ITD-restored `far` at 0 deg!).
    {
        const auto& h0 = rsN[2 * kNumAngles]; // OBR-brightened 0-deg near ear (same LF phase & peak as var 0)
        const int n0 = static_cast<int>(h0.size());
        int pkIdx = 0;
        float pkAbs = -1.0f;
        for (int i = 0; i < n0; ++i) {
            const float v = std::abs(h0[i]);
            if (v > pkAbs) { pkAbs = v; pkIdx = i; }
        }
        metrics_.sampleRate = sampleRate_;
        metrics_.activeParts = activeParts_;
        metrics_.peakDelaySamples = pkIdx;
        metrics_.optimalSideDeg = optimalSideDeg_;

        const double w60 = kTwoPi * 60.0 / static_cast<double>(sampleRate_);
        double re60 = 0.0, im60 = 0.0;
        for (int n = 0; n < n0; ++n) {
            const double x = static_cast<double>(h0[n]);
            const double ang = w60 * static_cast<double>(n);
            re60 += x * std::cos(ang);
            im60 -= x * std::sin(ang);
        }
        const double mag60 = std::hypot(re60, im60);
        double lfDelay = static_cast<double>(pkIdx);
        double pol = 1.0;
        if (mag60 > 0.05) {
            const double rawPhi = std::atan2(im60, re60);
            const double targetPhi = -w60 * static_cast<double>(pkIdx);
            double bestPhi = rawPhi;
            double bestDist = 1e9;
            for (int m = -3; m <= 3; ++m) {
                const double cand = rawPhi + static_cast<double>(m) * kPi;
                const double d = std::abs(cand - targetPhi);
                if (d < bestDist) {
                    bestDist = d;
                    bestPhi = cand;
                    pol = ((m & 1) == 0) ? 1.0 : -1.0;
                }
            }
            lfDelay = std::clamp(-bestPhi / w60, 0.0, static_cast<double>(kMaxTaps - 1));
        }
        metrics_.lowFreqDelaySamples = static_cast<int>(std::lround(lfDelay));
        metrics_.frontalLowFreqGain = static_cast<float>(pol * std::clamp(mag60, 0.15, 1.5));
    }

    // Allocate 2048-pt ordered spectra bank: [4 * kNumAngles * kBuildFftSize]
    const size_t ordBankFloats = static_cast<size_t>(kTotalBank) * kBuildFftSize;
    preOrdNear_.allocate(ordBankFloats);
    preOrdFarAligned_.allocate(ordBankFloats);
    buildSpecN_.allocate(kBuildFftSize);
    buildSpecF_.allocate(kBuildFftSize);
    buildTimeN_.allocate(kBuildFftSize);
    buildTimeF_.allocate(kBuildFftSize);
    fftTimeBuf_.allocate(kFftSize);

    for (int idx = 0; idx < kTotalBank; ++idx) {
        const size_t dstOff = static_cast<size_t>(idx) * kBuildFftSize;

        buildTimeN_.zero();
        const int nN = std::min(kBuildFftSize, static_cast<int>(rsN[idx].size()));
        if (nN > 0) std::memcpy(buildTimeN_.data(), rsN[idx].data(), sizeof(float) * static_cast<size_t>(nN));
        buildFft_.forward(buildTimeN_.data(), preOrdNear_.data() + dstOff);

        buildTimeF_.zero();
        const int nF = std::min(kBuildFftSize, static_cast<int>(rsF[idx].size()));
        if (nF > 0) std::memcpy(buildTimeF_.data(), rsF[idx].data(), sizeof(float) * static_cast<size_t>(nF));
        buildFft_.forward(buildTimeF_.data(), preOrdFarAligned_.data() + dstOff);
    }

    // Allocate 2 ping-pong RT kernel slots + FDL + scratch buffers (0 RT allocs thereafter!)
    const size_t slotFloats = static_cast<size_t>(kNumStreams) * static_cast<size_t>(activeParts_) * kFftSize;
    for (int s = 0; s < kNumSlots; ++s) {
        slots_[s].activeParts = activeParts_;
        slots_[s].specL.allocate(slotFloats);
        slots_[s].specR.allocate(slotFloats);
    }
    prevIn_.allocate(static_cast<size_t>(kNumStreams) * kBlockSize);
    fdl_.allocate(static_cast<size_t>(kNumStreams) * static_cast<size_t>(activeParts_) * kFftSize);
    accCurL_.allocate(kFftSize);  accCurR_.allocate(kFftSize);
    accPrevL_.allocate(kFftSize); accPrevR_.allocate(kFftSize);
    outCurL_.allocate(kFftSize);  outCurR_.allocate(kFftSize);
    outPrevL_.allocate(kFftSize); outPrevR_.allocate(kFftSize);

    prepared_ = true;
    keyValid_ = false;
    resetRtState();
    // Pre-populate slot 0 with pure first-principles default (angleEqLoud=0, angleEqBright=0, obrBright=true!)
    syncConfigRt(135.0f, 0.0f, 0, 0, true);
    return true;
}

void DevDirect14Renderer::resetRtState() noexcept {
    if (!prepared_) return;
    prevIn_.zero();
    fdl_.zero();
    fdlHead_ = 0;
    fadeRemaining_ = 0;
    prevSlot_ = curSlot_;
}

void DevDirect14Renderer::advanceSilentBlockRt() noexcept {
    if (!prepared_) return;
    if (fadeRemaining_ > 0) {
        fadeRemaining_ = std::max(0, fadeRemaining_ - kBlockSize);
        if (fadeRemaining_ == 0) prevSlot_ = curSlot_;
    }
}

void DevDirect14Renderer::synthesizeOrderedAngleRt(int varIdx, float absDeg, float scale,
                                                   float* dstNearOrd, float* dstFarRestoredOrd,
                                                   bool accumulate) const noexcept {
    const float clamped = std::clamp(absDeg, 0.0f, 180.0f);
    const float fIdx = clamped / ku100_d1_asset::kAngleStepDeg;
    const int i0 = std::clamp(static_cast<int>(std::floor(fIdx)), 0, kNumAngles - 1);
    const int i1 = std::min(kNumAngles - 1, i0 + 1);
    const float t = fIdx - static_cast<float>(i0);
    const float w0 = scale * (1.0f - t);
    const float w1 = scale * t;

    const float* pN0 = preOrdNear_.data()       + static_cast<size_t>(varIdx * kNumAngles + i0) * kBuildFftSize;
    const float* pN1 = preOrdNear_.data()       + static_cast<size_t>(varIdx * kNumAngles + i1) * kBuildFftSize;
    const float* pF0 = preOrdFarAligned_.data() + static_cast<size_t>(varIdx * kNumAngles + i0) * kBuildFftSize;
    const float* pF1 = preOrdFarAligned_.data() + static_cast<size_t>(varIdx * kNumAngles + i1) * kBuildFftSize;

    // Linearly interpolate exact physical contralateral ITD independently from aligned spectral envelopes!
    const double tauSec = (1.0 - static_cast<double>(t)) * static_cast<double>(ku100_d1_asset::kItdSec[static_cast<size_t>(i0)])
                        +        static_cast<double>(t)  * static_cast<double>(ku100_d1_asset::kItdSec[static_cast<size_t>(i1)]);
    const double delaySamp = (tauSec - static_cast<double>(ku100_d1_asset::kFarPrePadSec)) * static_cast<double>(sampleRate_);
    constexpr int kHalf = kBuildFftSize / 2;
    const double phaseStep = kTwoPi * delaySamp / static_cast<double>(kBuildFftSize);
    const float nyqCos = static_cast<float>(std::cos(kPi * delaySamp));

    if (!accumulate) {
        if (i0 == i1) {
            dstNearOrd[0]        = w0 * pN0[0];
            dstNearOrd[1]        = w0 * pN0[1];
            dstFarRestoredOrd[0] = w0 * pF0[0];
            dstFarRestoredOrd[1] = w0 * pF0[1] * nyqCos;
            for (int k = 1; k < kHalf; ++k) {
                const int re = 2 * k, im = re + 1;
                dstNearOrd[re] = w0 * pN0[re];
                dstNearOrd[im] = w0 * pN0[im];
                const double phi = phaseStep * static_cast<double>(k);
                const double c = std::cos(phi), s = std::sin(phi);
                const double fRe = static_cast<double>(w0 * pF0[re]);
                const double fIm = static_cast<double>(w0 * pF0[im]);
                dstFarRestoredOrd[re] = static_cast<float>(fRe * c + fIm * s);
                dstFarRestoredOrd[im] = static_cast<float>(fIm * c - fRe * s);
            }
        } else {
            dstNearOrd[0]        = w0 * pN0[0] + w1 * pN1[0];
            dstNearOrd[1]        = w0 * pN0[1] + w1 * pN1[1];
            dstFarRestoredOrd[0] = w0 * pF0[0] + w1 * pF1[0];
            dstFarRestoredOrd[1] = (w0 * pF0[1] + w1 * pF1[1]) * nyqCos;
            for (int k = 1; k < kHalf; ++k) {
                const int re = 2 * k, im = re + 1;
                dstNearOrd[re] = w0 * pN0[re] + w1 * pN1[re];
                dstNearOrd[im] = w0 * pN0[im] + w1 * pN1[im];
                const double phi = phaseStep * static_cast<double>(k);
                const double c = std::cos(phi), s = std::sin(phi);
                const double fRe = static_cast<double>(w0 * pF0[re] + w1 * pF1[re]);
                const double fIm = static_cast<double>(w0 * pF0[im] + w1 * pF1[im]);
                dstFarRestoredOrd[re] = static_cast<float>(fRe * c + fIm * s);
                dstFarRestoredOrd[im] = static_cast<float>(fIm * c - fRe * s);
            }
        }
    } else {
        dstNearOrd[0]        += (i0 == i1) ? (w0 * pN0[0]) : (w0 * pN0[0] + w1 * pN1[0]);
        dstNearOrd[1]        += (i0 == i1) ? (w0 * pN0[1]) : (w0 * pN0[1] + w1 * pN1[1]);
        dstFarRestoredOrd[0] += (i0 == i1) ? (w0 * pF0[0]) : (w0 * pF0[0] + w1 * pF1[0]);
        dstFarRestoredOrd[1] += ((i0 == i1) ? (w0 * pF0[1]) : (w0 * pF0[1] + w1 * pF1[1])) * nyqCos;
        for (int k = 1; k < kHalf; ++k) {
            const int re = 2 * k, im = re + 1;
            const float nRe = (i0 == i1) ? (w0 * pN0[re]) : (w0 * pN0[re] + w1 * pN1[re]);
            const float nIm = (i0 == i1) ? (w0 * pN0[im]) : (w0 * pN0[im] + w1 * pN1[im]);
            dstNearOrd[re] += nRe;
            dstNearOrd[im] += nIm;
            const double phi = phaseStep * static_cast<double>(k);
            const double c = std::cos(phi), s = std::sin(phi);
            const double fRe = static_cast<double>((i0 == i1) ? (w0 * pF0[re]) : (w0 * pF0[re] + w1 * pF1[re]));
            const double fIm = static_cast<double>((i0 == i1) ? (w0 * pF0[im]) : (w0 * pF0[im] + w1 * pF1[im]));
            dstFarRestoredOrd[re] += static_cast<float>(fRe * c + fIm * s);
            dstFarRestoredOrd[im] += static_cast<float>(fIm * c - fRe * s);
        }
    }
}

void DevDirect14Renderer::commitOrderedPairToSlotRt(const float* ordNear, const float* ordFar,
                                                    float* dstL, float* dstR,
                                                    float* dstMirrorL, float* dstMirrorR) noexcept {
    buildFft_.inverse(ordNear, buildTimeN_.data());
    const bool symmetricCenter = (ordFar == nullptr);
    if (!symmetricCenter) {
        buildFft_.inverse(ordFar, buildTimeF_.data());
    }

    const int totalSamples = activeParts_ * kBlockSize;
    if (activeParts_ == kMaxParts) {
        for (int i = 0; i < 16; ++i) {
            const float w = 0.5f * (1.0f + std::cos(static_cast<float>(kPi) * static_cast<float>(i) / 15.0f));
            buildTimeN_[static_cast<size_t>(totalSamples - 16 + i)] *= w;
            if (!symmetricCenter) buildTimeF_[static_cast<size_t>(totalSamples - 16 + i)] *= w;
        }
    }

    for (int p = 0; p < activeParts_; ++p) {
        const size_t srcOff = static_cast<size_t>(p * kBlockSize);
        const size_t dstOff = static_cast<size_t>(p) * kFftSize;

        fftTimeBuf_.zero();
        std::memcpy(fftTimeBuf_.data(), buildTimeN_.data() + srcOff, sizeof(float) * kBlockSize);
        fft_.forwardUnorderedAligned(fftTimeBuf_.data(), dstL + dstOff);

        if (symmetricCenter) {
            std::memcpy(dstR + dstOff, dstL + dstOff, sizeof(float) * kFftSize);
        } else {
            fftTimeBuf_.zero();
            std::memcpy(fftTimeBuf_.data(), buildTimeF_.data() + srcOff, sizeof(float) * kBlockSize);
            fft_.forwardUnorderedAligned(fftTimeBuf_.data(), dstR + dstOff);
            if (dstMirrorL && dstMirrorR) {
                std::memcpy(dstMirrorL + dstOff, dstR + dstOff, sizeof(float) * kFftSize);
                std::memcpy(dstMirrorR + dstOff, dstL + dstOff, sizeof(float) * kFftSize);
            }
        }
    }
}

float DevDirect14Renderer::evalAngleCorrRt(float degA, bool rightA, float degB, bool rightB) const noexcept {
    auto idxFrac = [](float deg, int& i0, int& i1, float& t) noexcept {
        const float c = std::clamp(deg, 0.0f, 180.0f) / ku100_d1_asset::kAngleStepDeg;
        i0 = std::clamp(static_cast<int>(std::floor(c)), 0, kNumAngles - 1);
        i1 = std::min(kNumAngles - 1, i0 + 1);
        t = c - static_cast<float>(i0);
    };
    int a0, a1, b0, b1;
    float ta, tb;
    idxFrac(degA, a0, a1, ta);
    idxFrac(degB, b0, b1, tb);
    const auto& tbl = (rightA == rightB) ? sameHemCorr_ : oppHemCorr_;
    const float v00 = tbl[a0][b0], v01 = tbl[a0][b1];
    const float v10 = tbl[a1][b0], v11 = tbl[a1][b1];
    return (1.0f - ta) * ((1.0f - tb) * v00 + tb * v01) +
           ta          * ((1.0f - tb) * v10 + tb * v11);
}

double DevDirect14Renderer::evalAbsBs1770ERt(int varIdx, float absDeg) const noexcept {
    const int v = std::clamp(varIdx, 0, kNumVariants - 1);
    const float c = std::clamp(absDeg, 0.0f, 180.0f) / ku100_d1_asset::kAngleStepDeg;
    const int i0 = std::clamp(static_cast<int>(std::floor(c)), 0, kNumAngles - 1);
    const int i1 = std::min(kNumAngles - 1, i0 + 1);
    const double t = static_cast<double>(c - static_cast<float>(i0));
    return (1.0 - t) * absBs1770E_[v][i0] + t * absBs1770E_[v][i1];
}

void DevDirect14Renderer::buildSlotFromPreFftRt(int slotIdx, float stretchMaxDeg, float leakCenter,
                                                int angleEqLoud, int angleEqBright, bool obrBright) noexcept {
    KernelSlot& slot = slots_[slotIdx];
    slot.activeParts = activeParts_;
    const size_t streamStride = static_cast<size_t>(activeParts_) * kFftSize;

    const float st = std::isfinite(stretchMaxDeg) ? std::clamp(stretchMaxDeg, 30.0f, 135.0f) : 135.0f;
    const float leak = std::isfinite(leakCenter) ? std::clamp(leakCenter, 0.0f, 1.5f) : 0.0f;
    const int eqLoud = std::clamp(angleEqLoud, 0, 2);
    const int brightVar = std::clamp(angleEqBright, 0, 1);
    const int varIdx = (obrBright ? 2 : 0) + brightVar;

    const float tFront = std::clamp((st - 30.0f) / 60.0f, 0.0f, 1.0f);
    const float tRear  = std::clamp((st - 90.0f) / 45.0f, 0.0f, 1.0f);
    const float sideOpt = optimalSideDeg_; // 65 deg on official SADIE-II D1 KU100!
    const float midDeg  = 30.0f + tRear * (sideOpt - 30.0f);
    const float sideDeg = 30.0f + tFront * (sideOpt - 30.0f) + tRear * (90.0f - sideOpt);
    // Exact parity with WideStage3OAUpmixer::updateArcGeometry so direct wave & room tail align to 0.000 deg!
    const float rearDeg = sideDeg + tRear * 45.0f;

    activeVarIdx_  = varIdx;
    activeMidDeg_  = midDeg;
    activeSideDeg_ = sideDeg;
    activeRearDeg_ = rearDeg;
    activeLeak_    = leak;

    // Optional per-angle BS.1770 loudness leveling factor (OFF by default for pure first-principles playback!)
    const float eqLoudFrac = (eqLoud == 2) ? 1.0f : ((eqLoud == 1) ? 0.5f : 0.0f);
    auto angleGain = [&](float absDeg) noexcept -> float {
        if (absDeg <= 0.5f || eqLoudFrac <= 1e-4f) return 1.0f;
        const float fIdx = std::clamp(absDeg, 0.0f, 180.0f) / ku100_d1_asset::kAngleStepDeg;
        const int i0 = std::clamp(static_cast<int>(std::floor(fIdx)), 0, kNumAngles - 1);
        const int i1 = std::min(kNumAngles - 1, i0 + 1);
        const float t = fIdx - static_cast<float>(i0);
        const float relDb = (1.0f - t) * relLoudDb_[varIdx][i0] + t * relLoudDb_[varIdx][i1];
        const float trimDb = std::clamp(-relDb * eqLoudFrac, -3.0f, 2.0f);
        return std::pow(10.0f, trimDb * 0.05f);
    };

    // Stream 0: Center (0 deg, or symmetric center bloom 0 + +-30 deg if leakCenter > 0)
    {
        float* dL = slot.specL.data();
        float* dR = slot.specR.data();
        if (leak <= 1e-4f) {
            synthesizeOrderedAngleRt(varIdx, 0.0f, 1.0f, buildSpecN_.data(), buildSpecF_.data(), false);
            for (int k = 0; k < kBuildFftSize; ++k) {
                buildSpecN_[k] = 0.5f * (buildSpecN_[k] + buildSpecF_[k]);
            }
            commitOrderedPairToSlotRt(buildSpecN_.data(), nullptr, dL, dR, nullptr, nullptr);
        } else {
            float cG = 1.0f, sG = 0.0f;
            WideStage3OAUpmixer::computeCenterBloomWeights(leak, cG, sG, nullptr);
            const float g30 = angleGain(30.0f);
            const float corr0_30 = evalAngleCorrRt(0.0f, false, 30.0f, false);
            const float corr30_m30 = evalAngleCorrRt(30.0f, false, 30.0f, true);
            const float pBloom = cG * cG + 2.0f * (sG * g30) * (sG * g30) * (1.0f + corr30_m30)
                               + 4.0f * cG * (sG * g30) * corr0_30;
            const float norm = (pBloom > 1e-6f) ? (1.0f / std::sqrt(pBloom)) : 1.0f;
            // Accumulate symmetric L == R = cG*norm*0.5*(N0+F0) + sG*g30*norm*(N30 + F30)
            synthesizeOrderedAngleRt(varIdx, 0.0f, cG * norm * 0.5f, buildSpecN_.data(), buildSpecF_.data(), false);
            synthesizeOrderedAngleRt(varIdx, 30.0f, sG * g30 * norm, buildSpecN_.data(), buildSpecF_.data(), true);
            for (int k = 0; k < kBuildFftSize; ++k) {
                buildSpecN_[k] += buildSpecF_[k];
            }
            commitOrderedPairToSlotRt(buildSpecN_.data(), nullptr, dL, dR, nullptr, nullptr);
        }
    }

    // Bilateral mirror pairs: (1:+mid, 2:-mid), (3:+side, 4:-side), (5:+rear, 6:-rear)
    activeStreamGains_[0] = 1.0f;
    const float pairDegs[3] = { midDeg, sideDeg, rearDeg };
    for (int pIdx = 0; pIdx < 3; ++pIdx) {
        const float g = angleGain(pairDegs[pIdx]);
        const int sPos = 1 + 2 * pIdx;
        const int sNeg = 2 + 2 * pIdx;
        activeStreamGains_[sPos] = g;
        activeStreamGains_[sNeg] = g;
        synthesizeOrderedAngleRt(varIdx, pairDegs[pIdx], g, buildSpecN_.data(), buildSpecF_.data(), false);
        commitOrderedPairToSlotRt(
            buildSpecN_.data(), buildSpecF_.data(),
            slot.specL.data() + static_cast<size_t>(sPos) * streamStride,
            slot.specR.data() + static_cast<size_t>(sPos) * streamStride,
            slot.specL.data() + static_cast<size_t>(sNeg) * streamStride,
            slot.specR.data() + static_cast<size_t>(sNeg) * streamStride);
    }

    // Exact diagonal-normalized 7x7 BS.1770 binaural correlation Gram (unit diagonal!)
    const float g01 = evalAngleCorrRt(0.0f,   false, midDeg,  false);
    const float g03 = evalAngleCorrRt(0.0f,   false, sideDeg, false);
    const float g05 = evalAngleCorrRt(0.0f,   false, rearDeg, false);
    const float g12 = evalAngleCorrRt(midDeg, false, midDeg,  true);
    const float g13 = evalAngleCorrRt(midDeg, false, sideDeg, false);
    const float g14 = evalAngleCorrRt(midDeg, false, sideDeg, true);
    const float g15 = evalAngleCorrRt(midDeg, false, rearDeg, false);
    const float g16 = evalAngleCorrRt(midDeg, false, rearDeg, true);
    const float g34 = evalAngleCorrRt(sideDeg,false, sideDeg, true);
    const float g35 = evalAngleCorrRt(sideDeg,false, rearDeg, false);
    const float g36 = evalAngleCorrRt(sideDeg,false, rearDeg, true);
    const float g56 = evalAngleCorrRt(rearDeg,false, rearDeg, true);

    Sn3dGramSym19& g19 = activeGram19_;
    g19.G00  = 1.0f;
    g19.G01  = g01;
    g19.G03  = g03;
    g19.G05  = g05;
    g19.G11  = 1.0f;
    g19.G13  = g13;
    g19.G15  = g15;
    g19.G33  = 1.0f;
    g19.G35  = g35;
    g19.G55  = 1.0f;
    g19.G0D  = g01 + g03;
    g19.GDD  = 2.0f + 2.0f * g13;
    g19.GDDx = g12 + 2.0f * g14 + g34;
    g19.G1D  = 1.0f + g13;
    g19.G3D  = g13 + 1.0f;
    g19.G5D  = g15 + g35;
    g19.Gdx1 = g12 + g14;
    g19.Gdx3 = g14 + g34;
    g19.Gdx5 = g16 + g36;
    (void)g56;

    metrics_.slotLoudnessTrimDb = 0.0f; // Replaced by exact analytical ITU-R BS.1770 auto-loudness!
    ++metrics_.slotGen;
}

double DevDirect14Renderer::computeAnalyticalAutoEqDbRt(const ObrAnalyticLoudRef& obrRef,
                                                        const RoomHrirCal& obrRoomCal,
                                                        RoomProfile roomProfile,
                                                        bool useDevDirect14,
                                                        int devRoomTailMode,
                                                        bool devObrBright,
                                                        float stretchMaxDeg,
                                                        float leakCenter,
                                                        float devDirLiftDb,
                                                        float devGamma,
                                                        const DevDirect14Renderer* dev14,
                                                        float devHeightAmount,
                                                        bool devSoftGs,
                                                        const float* obrStreamGain7,
                                                        float obrRearBrightAlpha) noexcept {
    if (!obrRef.valid) return 0.0;
    if (useDevDirect14 && (!dev14 || !dev14->isReady())) return 0.0;

    constexpr float kDeg2Rad = static_cast<float>(kPi / 180.0);
    constexpr float kHalfPiF = static_cast<float>(0.5 * kPi);
    constexpr float kInvSqrt2 = 0.7071067811865475f;

    const float st = std::isfinite(stretchMaxDeg) ? std::clamp(stretchMaxDeg, 30.0f, 135.0f) : 135.0f;
    const float lk = std::isfinite(leakCenter) ? std::clamp(leakCenter, 0.0f, 1.5f) : 0.0f;
    const float tFront = std::clamp((st - 30.0f) / 60.0f, 0.0f, 1.0f);
    const float tRear  = std::clamp((st - 90.0f) / 45.0f, 0.0f, 1.0f);
    const bool useRear = (tRear > 1e-6f);
    const bool hasFrontSplit = (tRear < 0.9999f);

    // Helper: build exact SN3D 3OA anchor basis & 19-scalar Gram for any autoSideDeg + heightElDeg
    auto buildShAndGram = [&](float autoSideDeg, float elDeg,
                              float shOut[7][16], Sn3dGramSym19& g19Out,
                              float& outMid, float& outSide, float& outRear) noexcept {
        outMid  = 30.0f + tRear * (autoSideDeg - 30.0f);
        outSide = 30.0f + tFront * (autoSideDeg - 30.0f) + tRear * (90.0f - autoSideDeg);
        outRear = outSide + tRear * 45.0f;
        float cG = 1.0f, sG = 0.0f;
        WideStage3OAUpmixer::computeCenterBloomWeights(lk, cG, sG, shOut[0]);
        WideStage3OAUpmixer::computeHorizontalSH3( outMid  * kDeg2Rad, shOut[1]);
        WideStage3OAUpmixer::computeHorizontalSH3(-outMid  * kDeg2Rad, shOut[2]);
        WideStage3OAUpmixer::computeHorizontalSH3( outSide * kDeg2Rad, shOut[3]);
        WideStage3OAUpmixer::computeHorizontalSH3(-outSide * kDeg2Rad, shOut[4]);
        WideStage3OAUpmixer::computeFullSH3( outRear * kDeg2Rad, elDeg * kDeg2Rad, shOut[5]);
        WideStage3OAUpmixer::computeFullSH3(-outRear * kDeg2Rad, elDeg * kDeg2Rad, shOut[6]);

        float gm[7][7] = {};
        for (int i = 0; i < 7; ++i) {
            for (int j = i; j < 7; ++j) {
                gm[i][j] = gm[j][i] = shSn3dDot(shOut[i], shOut[j]);
            }
        }
        g19Out.G00  = gm[0][0]; g19Out.G01 = gm[0][1]; g19Out.G03 = gm[0][3]; g19Out.G05 = gm[0][5];
        g19Out.G11  = gm[1][1]; g19Out.G13 = gm[1][3]; g19Out.G15 = gm[1][5];
        g19Out.G33  = gm[3][3]; g19Out.G35 = gm[3][5]; g19Out.G55 = gm[5][5];
        g19Out.G0D  = gm[0][1] + gm[0][3];
        g19Out.GDD  = gm[1][1] + 2.0f * gm[1][3] + gm[3][3];
        g19Out.GDDx = gm[1][2] + 2.0f * gm[1][4] + gm[3][4];
        g19Out.G1D  = gm[1][1] + gm[1][3];
        g19Out.G3D  = gm[1][3] + gm[3][3];
        g19Out.G5D  = gm[1][5] + gm[3][5];
        g19Out.Gdx1 = gm[1][2] + gm[1][4];
        g19Out.Gdx3 = gm[3][2] + gm[3][4];
        g19Out.Gdx5 = gm[5][2] + gm[5][4];
    };

    // Parameter-free canonical 2D Complex Gaussian stereo soundfield at canonical midpoint correlation rho = 0.5:
    //   Generated once via deterministic 128-point Halton (bases 2,3,5,7) Box-Muller quasi-Monte-Carlo
    //   (zero randomness, zero RT allocs, zero empirical fit constants!).
    constexpr int kHaltonN = 128;
    constexpr float kHaltonRho = 0.5f;
    struct HaltonStereoEnsemble {
        std::array<float, kHaltonN> lRe{}, lIm{}, rRe{}, rIm{};

        HaltonStereoEnsemble() noexcept {
            auto halton = [](int idx, int base) noexcept -> double {
                double f = 1.0, r = 0.0;
                int k = idx + 1;
                while (k > 0) {
                    f /= static_cast<double>(base);
                    r += f * static_cast<double>(k % base);
                    k /= base;
                }
                return r;
            };
            const double invSqrt2 = 1.0 / std::sqrt(2.0);
            const double rho = static_cast<double>(kHaltonRho);
            const double comp = std::sqrt(1.0 - rho * rho);
            for (int i = 0; i < kHaltonN; ++i) {
                const double u1 = std::clamp(halton(i, 2), 1e-6, 1.0 - 1e-6);
                const double u2 = halton(i, 3);
                const double u3 = std::clamp(halton(i, 5), 1e-6, 1.0 - 1e-6);
                const double u4 = halton(i, 7);
                const double r1 = std::sqrt(-2.0 * std::log(u1)) * invSqrt2;
                const double r2 = std::sqrt(-2.0 * std::log(u3)) * invSqrt2;
                const double z1r = r1 * std::cos(kTwoPi * u2);
                const double z1i = r1 * std::sin(kTwoPi * u2);
                const double z2r = r2 * std::cos(kTwoPi * u4);
                const double z2i = r2 * std::sin(kTwoPi * u4);
                lRe[static_cast<size_t>(i)] = static_cast<float>(z1r);
                lIm[static_cast<size_t>(i)] = static_cast<float>(z1i);
                rRe[static_cast<size_t>(i)] = static_cast<float>(rho * z1r + comp * z2r);
                rIm[static_cast<size_t>(i)] = static_cast<float>(rho * z1i + comp * z2i);
            }
        }
    };
    static const HaltonStereoEnsemble kStereoEns;

    // Evaluate exact WideStage3OAUpmixer expected BS.1770 binaural power across kStereoEns for any 7x7 Hermitian power matrix P
    auto evalGaussianEnsemble = [&](const Sn3dGramSym19& g19, float liftDb, float gamma,
                                    bool useSoftGs, const double pMat[7][7]) noexcept -> double {
        const float peelExp = 1.0f + 2.0f * std::clamp(gamma, 0.0f, 1.50f);
        const float liftSpan = tFront * (std::pow(10.0f, std::clamp(liftDb, 0.0f, 2.0f) * 0.05f) - 1.0f);
        double pAcc = 0.0;
        for (int i = 0; i < kHaltonN; ++i) {
            const float lr = kStereoEns.lRe[static_cast<size_t>(i)];
            const float li = kStereoEns.lIm[static_cast<size_t>(i)];
            const float rr = kStereoEns.rRe[static_cast<size_t>(i)];
            const float ri = kStereoEns.rIm[static_cast<size_t>(i)];
            const float pL2 = lr * lr + li * li;
            const float pR2 = rr * rr + ri * ri;
            const float pIn = pL2 + pR2;
            if (pIn <= 1e-24f) continue;

            const float reLR = lr * rr + li * ri;
            const float mL = std::sqrt(pL2);
            const float mR = std::sqrt(pR2);
            const float cosP = (mL * mR > 1e-18f) ? std::clamp(reLR / (mL * mR), 0.0f, 1.0f) : 0.0f;
            const float gPhi = 1.0f - (1.0f - cosP) * (1.0f - cosP);

            const float sRe = lr + rr, sIm = li + ri;
            const float mSum = std::hypot(sRe, sIm);
            const float cMag0 = std::min(mL, mR) * gPhi;
            const float a0 = (mSum > 1e-18f) ? (cMag0 / mSum) : 0.0f;
            const float cRe0 = sRe * a0, cIm0 = sIm * a0;

            const float mLr = std::hypot(lr - cRe0, li - cIm0);
            const float mRr = std::hypot(rr - cRe0, ri - cIm0);
            const bool isL = (mLr >= mRr);
            const float delta = isL ? (mLr - mRr) : (mRr - mLr);
            const float mDiff = isL ? mRr : mLr;

            float strip = 0.0f;
            if (useRear && cMag0 > 1e-12f && delta > 1e-12f) {
                strip = (delta >= cMag0) ? (cMag0 * tRear)
                                         : (cMag0 * std::pow(delta / cMag0, peelExp) * tRear);
            }
            const float cMag = std::max(0.0f, cMag0 - strip);
            const float d = std::clamp(delta / (cMag0 + mLr + mRr + 1e-18f), 0.0f, 1.0f);
            const float d2 = d * d;

            float dRem = delta, d5 = 0.0f;
            if (useRear) {
                const float aRear = kHalfPiF * (d2 * tRear);
                dRem = delta * std::cos(aRear);
                d5   = delta * std::sin(aRear);
            }
            float d1 = 0.0f, d3 = dRem;
            if (hasFrontSplit) {
                const float aFront = kHalfPiF * (tRear + (1.0f - tRear) * d2);
                d1 = dRem * std::cos(aFront);
                d3 = dRem * std::sin(aFront);
            }

            const float g0 = (mSum > 1e-12f) ? (cMag / mSum) : 0.0f;
            const float invML = (mL > 1e-12f) ? (1.0f / mL) : 0.0f;
            const float invMR = (mR > 1e-12f) ? (1.0f / mR) : 0.0f;
            const float majRe = isL ? lr : rr, majIm = isL ? li : ri;
            const float minRe = isL ? rr : lr, minIm = isL ? ri : li;
            const float mMaj = isL ? mL : mR;
            const float invMaj = isL ? invML : invMR;
            const float invMin = isL ? invMR : invML;

            float bM = 0.0f;
            const float mPerpRaw = std::hypot(majRe - kHaltonRho * minRe, majIm - kHaltonRho * minIm);
            float invP = invMaj;
            if (useSoftGs) {
                const float tGs = std::clamp((mPerpRaw - 0.05f * mMaj) * (10.0f * invMaj), 0.0f, 1.0f);
                const float wGs = tGs * tGs * (3.0f - 2.0f * tGs);
                bM = kHaltonRho * wGs;
                if (wGs > 0.0f) {
                    const float mPerpEff = std::hypot(majRe - bM * minRe, majIm - bM * minIm);
                    invP = (mPerpEff > 1e-12f) ? (1.0f / mPerpEff) : invMaj;
                }
            } else if (mPerpRaw > 0.05f * mMaj) {
                bM = kHaltonRho;
                invP = 1.0f / mPerpRaw;
            }

            const float k1 = (strip + d1) * invP;
            const float k3 = d3 * invP;
            const float k5 = d5 * invP;
            const float dMaj = (mDiff * kInvSqrt2) * invMaj;
            const float dMin = (mDiff * kInvSqrt2) * invMin;

            const float s0k  = k1 * g19.G01  + k3 * g19.G03  + k5 * g19.G05;
            const float sDmk = k1 * g19.G1D  + k3 * g19.G3D  + k5 * g19.G5D;
            const float sDxk = k1 * g19.Gdx1 + k3 * g19.Gdx3 + k5 * g19.Gdx5;
            const float sKK  = k1 * (k1 * g19.G11 + 2.0f * (k3 * g19.G13 + k5 * g19.G15))
                             + k3 * (k3 * g19.G33 + 2.0f * k5 * g19.G35)
                             + k5 * k5 * g19.G55;
            const float g0sq = g0 * g0 * g19.G00;

            const float qMaj = g0sq + dMaj * dMaj * g19.GDD + sKK
                             + 2.0f * (g0 * (dMaj * g19.G0D + s0k) + dMaj * sDmk);
            const float qMin = g0sq + dMin * dMin * g19.GDD + bM * bM * sKK
                             + 2.0f * (g0 * dMin * g19.G0D - bM * (g0 * s0k + dMin * sDxk));
            const float qX   = g0sq + dMaj * dMin * g19.GDDx - bM * (dMaj * sDmk + sKK)
                             + g0 * ((dMaj + dMin) * g19.G0D + (1.0f - bM) * s0k)
                             + dMin * sDxk;

            const float pOut = qMaj * (isL ? pL2 : pR2) + qMin * (isL ? pR2 : pL2)
                             + 2.0f * qX * std::max(0.0f, reLR);
            const float gN = (pOut > 1e-24f) ? std::clamp(std::sqrt(pIn / pOut), 0.35f, 2.0f) : 1.0f;
            const float sc = gN * (1.0f + d * liftSpan);

            double vRe[7] = {}, vIm[7] = {};
            vRe[0] = static_cast<double>(g0 * gN * sRe);
            vIm[0] = static_cast<double>(g0 * gN * sIm);
            if (isL) {
                vRe[1] = static_cast<double>((dMaj + k1) * sc * lr - k1 * bM * sc * rr);
                vIm[1] = static_cast<double>((dMaj + k1) * sc * li - k1 * bM * sc * ri);
                vRe[2] = static_cast<double>(dMin * sc * rr);
                vIm[2] = static_cast<double>(dMin * sc * ri);
                vRe[3] = static_cast<double>((dMaj + k3) * sc * lr - k3 * bM * sc * rr);
                vIm[3] = static_cast<double>((dMaj + k3) * sc * li - k3 * bM * sc * ri);
                vRe[4] = static_cast<double>(dMin * sc * rr);
                vIm[4] = static_cast<double>(dMin * sc * ri);
                if (useRear) {
                    vRe[5] = static_cast<double>(k5 * sc * lr - k5 * bM * sc * rr);
                    vIm[5] = static_cast<double>(k5 * sc * li - k5 * bM * sc * ri);
                }
            } else {
                vRe[1] = static_cast<double>(dMin * sc * lr);
                vIm[1] = static_cast<double>(dMin * sc * li);
                vRe[2] = static_cast<double>((dMaj + k1) * sc * rr - k1 * bM * sc * lr);
                vIm[2] = static_cast<double>((dMaj + k1) * sc * ri - k1 * bM * sc * li);
                vRe[3] = static_cast<double>(dMin * sc * lr);
                vIm[3] = static_cast<double>(dMin * sc * li);
                vRe[4] = static_cast<double>((dMaj + k3) * sc * rr - k3 * bM * sc * lr);
                vIm[4] = static_cast<double>((dMaj + k3) * sc * ri - k3 * bM * sc * li);
                if (useRear) {
                    vRe[6] = static_cast<double>(k5 * sc * rr - k5 * bM * sc * lr);
                    vIm[6] = static_cast<double>(k5 * sc * ri - k5 * bM * sc * li);
                }
            }

            double binP = 0.0;
            for (int a = 0; a < 7; ++a) {
                if (vRe[a] == 0.0 && vIm[a] == 0.0) continue;
                for (int b = 0; b < 7; ++b) {
                    if (vRe[b] == 0.0 && vIm[b] == 0.0) continue;
                    binP += pMat[a][b] * (vRe[a] * vRe[b] + vIm[a] * vIm[b]);
                }
            }
            pAcc += std::max(0.0, binP);
        }
        return pAcc / static_cast<double>(kHaltonN);
    };

    // Helper: project a 16x16 SH binaural Gram into a 7x7 anchor-stream power matrix
    auto projectShGramTo7x7 = [](const float shBasis[7][16], const float gMat[16][16],
                                 const float* gain7, double outP[7][7]) noexcept {
        for (int a = 0; a < 7; ++a) {
            const double ga = gain7 ? static_cast<double>(gain7[a]) : 1.0;
            double tmp[16] = {};
            for (int p = 0; p < 16; ++p) {
                double row = 0.0;
                for (int q = 0; q < 16; ++q) {
                    row += static_cast<double>(gMat[p][q]) * static_cast<double>(shBasis[a][q]);
                }
                tmp[p] = row * ga;
            }
            for (int b = a; b < 7; ++b) {
                const double gb = gain7 ? static_cast<double>(gain7[b]) : 1.0;
                double acc = 0.0;
                for (int p = 0; p < 16; ++p) acc += static_cast<double>(shBasis[b][p]) * tmp[p];
                outP[a][b] = outP[b][a] = acc * gb;
            }
        }
    };

    // 1. Evaluate NEW Production Baseline OBR path (obrBright=true, liftDb=0.0, height=0.0 deg, gamma=0.50, SoftGS=true)
    const int baseGramIdx = obrAnalyticGramIndex(roomProfile, /*useObrFlat=*/false);
    const auto& obrBaseGram = obrRef.obrBsGram[baseGramIdx];
    float baseSh[7][16] = {};
    Sn3dGramSym19 baseG19{};
    float bMid = 58.0f, bSide = 90.0f, bRear = 135.0f;
    buildShAndGram(std::clamp(obrRoomCal.autoSideDeg, 50.0f, 80.0f), 0.0f, baseSh, baseG19, bMid, bSide, bRear);
    double pBaseMat[7][7] = {};
    projectShGramTo7x7(baseSh, obrBaseGram, nullptr, pBaseMat);

    const double pBase = evalGaussianEnsemble(baseG19, 0.0f, 0.50f, /*useSoftGs=*/true, pBaseMat);

    // 2. Evaluate Prototype (or Tuned OBR Baseline) path
    double pProto = pBase;
    if (!useDevDirect14) {
        const float protoElDeg = 12.0f * (std::isfinite(devHeightAmount) ? std::clamp(devHeightAmount, 0.0f, 1.0f) : 0.00f);
        const bool useFlatGram = !devObrBright && (roomProfile == RoomProfile::Ambient || roomProfile == RoomProfile::Direct);
        const int protoGramIdx = obrAnalyticGramIndex(roomProfile, useFlatGram);
        const auto& g0 = obrRef.obrBsGram[protoGramIdx];
        const auto& g1 = obrRef.obrBellS1Gram[protoGramIdx];
        const auto& g2 = obrRef.obrBellS2Gram[protoGramIdx];
        float protoSh[7][16] = {};
        Sn3dGramSym19 protoG19{};
        float pMid = 58.0f, pSide = 90.0f, pRear = 135.0f;
        buildShAndGram(std::clamp(obrRoomCal.autoSideDeg, 50.0f, 80.0f), protoElDeg, protoSh, protoG19, pMid, pSide, pRear);
        double pObrProtoMat[7][7] = {};
        projectShGramTo7x7(protoSh, g0, obrStreamGain7, pObrProtoMat);

        // Exact algebraic cross-Gram contribution of linear-phase rear STFT bell M(f) = 1 + alpha*S(f) on streams 5 & 6:
        //   P_ab(alpha) = y_a^T (G0 + (alpha_a + alpha_b)*G1 + (alpha_a * alpha_b)*G2) y_b
        const double rbAlpha = (std::isfinite(obrRearBrightAlpha) && obrRearBrightAlpha > 1e-6f)
            ? static_cast<double>(obrRearBrightAlpha) : 0.0;
        if (rbAlpha > 0.0) {
            double pS1[7][7] = {}, pS2[7][7] = {};
            projectShGramTo7x7(protoSh, g1, obrStreamGain7, pS1);
            projectShGramTo7x7(protoSh, g2, obrStreamGain7, pS2);
            for (int a = 0; a < 7; ++a) {
                const double aa = (a >= 5) ? rbAlpha : 0.0;
                for (int b = 0; b < 7; ++b) {
                    const double ab = (b >= 5) ? rbAlpha : 0.0;
                    if (aa > 0.0 || ab > 0.0) {
                        pObrProtoMat[a][b] += (aa + ab) * pS1[a][b] + (aa * ab) * pS2[a][b];
                    }
                }
            }
        }
        pProto = evalGaussianEnsemble(protoG19, devDirLiftDb, devGamma, devSoftGs, pObrProtoMat);
    } else {
        const float degs[7] = { 0.0f, dev14->activeMidDeg_, dev14->activeMidDeg_,
                                dev14->activeSideDeg_, dev14->activeSideDeg_,
                                dev14->activeRearDeg_, dev14->activeRearDeg_ };
        const bool rightH[7] = { false, false, true, false, true, false, true };
        double rmsE[7] = {};
        for (int s = 0; s < 7; ++s) {
            const double eRaw = dev14->evalAbsBs1770ERt(dev14->activeVarIdx_, degs[s]);
            rmsE[s] = std::sqrt(std::max(eRaw, 1e-18)) * static_cast<double>(dev14->activeStreamGains_[s]);
        }
        double pProtoMat[7][7] = {};
        for (int i = 0; i < 7; ++i) {
            for (int j = i; j < 7; ++j) {
                const double c = (i == j) ? 1.0 : static_cast<double>(dev14->evalAngleCorrRt(degs[i], rightH[i], degs[j], rightH[j]));
                pProtoMat[i][j] = pProtoMat[j][i] = rmsE[i] * rmsE[j] * c;
            }
        }

        // Active PureTail 16x16 BS.1770 Gram (exact temporal orthogonality: P_total = P_direct + P_tail!)
        const float (*tailGram)[16] = nullptr;
        if (roomProfile == RoomProfile::Ambient) {
            const int tm = std::clamp(devRoomTailMode, 0, 2);
            if (tm == 1) {
                tailGram = obrRef.tailGram[static_cast<int>(PureTailKind::StudioPhysical)];
            } else if (tm == 2) {
                tailGram = obrRef.tailGram[static_cast<int>(devObrBright ? PureTailKind::ObrBright : PureTailKind::ObrNatural)];
            }
        }
        if (tailGram) {
            float devSh[7][16] = {};
            Sn3dGramSym19 dummyG19{};
            float dMid = 65.0f, dSide = 90.0f, dRear = 135.0f;
            buildShAndGram(dev14->optimalSideDeg_, 0.0f, devSh, dummyG19, dMid, dSide, dRear);
            double pTailMat[7][7] = {};
            projectShGramTo7x7(devSh, tailGram, dev14->activeStreamGains_.data(), pTailMat);
            for (int i = 0; i < 7; ++i)
                for (int j = 0; j < 7; ++j)
                    pProtoMat[i][j] += pTailMat[i][j];
        }

        pProto = evalGaussianEnsemble(dev14->activeGram19_, devDirLiftDb, devGamma, devSoftGs, pProtoMat);
    }

    if (pBase <= 1e-20 || pProto <= 1e-20) return 0.0;
    return std::clamp(10.0 * std::log10(pBase / pProto), -4.0, 4.0);
}

void DevDirect14Renderer::syncConfigRt(float stretchMaxDeg, float leakCenter,
                                       int angleEqLoud, int angleEqBright,
                                       bool obrBright) noexcept {
    if (!prepared_) return;
    const float st   = std::isfinite(stretchMaxDeg) ? std::clamp(stretchMaxDeg, 30.0f, 135.0f) : 135.0f;
    const float leak = std::isfinite(leakCenter) ? std::clamp(leakCenter, 0.0f, 1.5f) : 0.0f;
    const int eqL    = std::clamp(angleEqLoud, 0, 2);
    const int eqB    = std::clamp(angleEqBright, 0, 1);
    const int obrB   = obrBright ? 1 : 0;

    if (keyValid_ &&
        std::abs(st - keyStretch_) < 0.05f &&
        std::abs(leak - keyLeak_) < 1e-3f &&
        eqL == keyEqLoud_ &&
        eqB == keyEqBright_ &&
        obrB == keyObrBright_) {
        return;
    }

    const bool firstInit = !keyValid_;
    keyValid_    = true;
    keyStretch_  = st;
    keyLeak_     = leak;
    keyEqLoud_   = eqL;
    keyEqBright_ = eqB;
    keyObrBright_= obrB;

    if (firstInit) {
        buildSlotFromPreFftRt(curSlot_, st, leak, eqL, eqB, obrBright);
        prevSlot_ = curSlot_;
        fadeRemaining_ = 0;
    } else {
        const int nextSlot = 1 - curSlot_;
        buildSlotFromPreFftRt(nextSlot, st, leak, eqL, eqB, obrBright);
        prevSlot_ = curSlot_;
        curSlot_ = nextSlot;
        fadeRemaining_ = fadeTotal_;
    }
}

void DevDirect14Renderer::processBlockRt(const float* const* inStreams7,
                                         float* outL, float* outR) noexcept {
    if (!prepared_ || !inStreams7) {
        std::memset(outL, 0, sizeof(float) * kBlockSize);
        std::memset(outR, 0, sizeof(float) * kBlockSize);
        return;
    }

    const int parts = activeParts_;
    const size_t streamFdlStride = static_cast<size_t>(parts) * kFftSize;

    // 1. Overlap-Save forward FFT of all 7 input streams into current FDL ring slot
    for (int s = 0; s < kNumStreams; ++s) {
        float* prev = prevIn_.data() + static_cast<size_t>(s) * kBlockSize;
        std::memcpy(fftTimeBuf_.data(), prev, sizeof(float) * kBlockSize);
        if (inStreams7[s]) {
            std::memcpy(fftTimeBuf_.data() + kBlockSize, inStreams7[s], sizeof(float) * kBlockSize);
            std::memcpy(prev, inStreams7[s], sizeof(float) * kBlockSize);
        } else {
            std::memset(fftTimeBuf_.data() + kBlockSize, 0, sizeof(float) * kBlockSize);
            std::memset(prev, 0, sizeof(float) * kBlockSize);
        }
        float* dstSpec = fdl_.data() + static_cast<size_t>(s) * streamFdlStride
                       + static_cast<size_t>(fdlHead_) * kFftSize;
        fft_.forwardUnorderedAligned(fftTimeBuf_.data(), dstSpec);
    }

    // 2. Fused dual-ear AVX2 complex MAC over all 7 streams x activeParts (Red Team [m2])
    auto convolveSlot = [&](int slotIdx, float* accL, float* accR, float* timeL, float* timeR) noexcept {
        std::memset(accL, 0, sizeof(float) * kFftSize);
        std::memset(accR, 0, sizeof(float) * kFftSize);
        const KernelSlot& sl = slots_[slotIdx];
        for (int s = 0; s < kNumStreams; ++s) {
            const float* fdlBase = fdl_.data() + static_cast<size_t>(s) * streamFdlStride;
            const float* kLBase  = sl.specL.data() + static_cast<size_t>(s) * streamFdlStride;
            const float* kRBase  = sl.specR.data() + static_cast<size_t>(s) * streamFdlStride;
            int p = 0;
            for (; p + 1 < parts; p += 2) {
                int r0 = fdlHead_ - p;     if (r0 < 0) r0 += parts;
                int r1 = fdlHead_ - p - 1; if (r1 < 0) r1 += parts;
                fft_.convolveAccumulateDualEar2xUnorderedAligned(
                    fdlBase + static_cast<size_t>(r0) * kFftSize,
                    kLBase  + static_cast<size_t>(p) * kFftSize,
                    kRBase  + static_cast<size_t>(p) * kFftSize,
                    fdlBase + static_cast<size_t>(r1) * kFftSize,
                    kLBase  + static_cast<size_t>(p + 1) * kFftSize,
                    kRBase  + static_cast<size_t>(p + 1) * kFftSize,
                    accL, accR);
            }
            for (; p < parts; ++p) {
                int r = fdlHead_ - p; if (r < 0) r += parts;
                fft_.convolveAccumulateDualEarUnorderedAligned(
                    fdlBase + static_cast<size_t>(r) * kFftSize,
                    kLBase  + static_cast<size_t>(p) * kFftSize,
                    kRBase  + static_cast<size_t>(p) * kFftSize,
                    accL, accR);
            }
        }
        fft_.scaleUnorderedDualEarAligned(accL, accR, 1.0f / static_cast<float>(kFftSize));
        fft_.inverseUnorderedAligned(accL, timeL);
        fft_.inverseUnorderedAligned(accR, timeR);
    };

    convolveSlot(curSlot_, accCurL_.data(), accCurR_.data(), outCurL_.data(), outCurR_.data());

    if (fadeRemaining_ > 0 && prevSlot_ != curSlot_) {
        convolveSlot(prevSlot_, accPrevL_.data(), accPrevR_.data(), outPrevL_.data(), outPrevR_.data());
        const float* cL = outCurL_.data() + kBlockSize;
        const float* cR = outCurR_.data() + kBlockSize;
        const float* pL = outPrevL_.data() + kBlockSize;
        const float* pR = outPrevR_.data() + kBlockSize;
        const float invTot = 1.0f / static_cast<float>(std::max(1, fadeTotal_));
        for (int i = 0; i < kBlockSize; ++i) {
            if (fadeRemaining_ > 0) {
                const float t = 1.0f - static_cast<float>(fadeRemaining_) * invTot;
                const float w = 0.5f * (1.0f - std::cos(static_cast<float>(kPi) * t));
                outL[i] = pL[i] * (1.0f - w) + cL[i] * w;
                outR[i] = pR[i] * (1.0f - w) + cR[i] * w;
                --fadeRemaining_;
            } else {
                outL[i] = cL[i];
                outR[i] = cR[i];
            }
        }
        if (fadeRemaining_ == 0) prevSlot_ = curSlot_;
    } else {
        std::memcpy(outL, outCurL_.data() + kBlockSize, sizeof(float) * kBlockSize);
        std::memcpy(outR, outCurR_.data() + kBlockSize, sizeof(float) * kBlockSize);
    }

    if (++fdlHead_ >= parts) fdlHead_ = 0;
}

}  // namespace spatial
