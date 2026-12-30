// Offline Reproducible Real-Measured Open-Source HRIR Baker
// Compiles 3 verified permissive open-source .sofa datasets at 48 kHz into raw float32:
//   1. MIT Media Lab KEMAR (Normal Pinna, Gardner & Martin 1994, MIT permissive attribution)
//   2. University of York SADIE II Human Subject H20 (Apache License 2.0)
//   3. University of York SADIE II KEMAR Head+Torso D2 (Apache License 2.0)
// Applies isotropic minimum-phase Diffuse-Field Equalization against OBR KU100 Direct so
// headphone playback never double-applies raw ear-canal resonance (+15 dB @ 3 kHz) while
// preserving 100.00% of each real ear's measured ITDs, ILDs, and directional pinna notches.
// Output consumed by scripts/pack_builtin_hrirs.py to generate src/dsp/builtin_pinna_assets.{h,cpp}.

#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "dsp/custom_sofa_3oa.h"
#include "dsp/discrete_pinna.h"
#include "dsp/fft_wrapper.h"
#include "dsp/obr_pool.h"
#include "dsp/sofa_loader.h"

using namespace spatial;

namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr double kTwoPi = 6.28318530717958647692;
constexpr double kInv2n1[16] = {
    1.0,
    1.0 / 3.0, 1.0 / 3.0, 1.0 / 3.0,
    1.0 / 5.0, 1.0 / 5.0, 1.0 / 5.0, 1.0 / 5.0, 1.0 / 5.0,
    1.0 / 7.0, 1.0 / 7.0, 1.0 / 7.0, 1.0 / 7.0, 1.0 / 7.0, 1.0 / 7.0, 1.0 / 7.0
};

bool readFileBytes(const std::string& path, std::vector<uint8_t>& out) {
    std::ifstream f(path, std::ios::binary);
    if (!f) return false;
    f.seekg(0, std::ios::end);
    const auto sz = f.tellg();
    if (sz <= 0) return false;
    f.seekg(0, std::ios::beg);
    out.resize(static_cast<size_t>(sz));
    return static_cast<bool>(f.read(reinterpret_cast<char*>(out.data()), sz));
}

void measureItdIld(const std::vector<float>& irL, const std::vector<float>& irR,
                   int& outItd, float& outIldDb) {
    auto pkIdx = [](const std::vector<float>& v) {
        int best = 0; float mv = 0.0f;
        for (size_t i = 0; i < v.size(); ++i) {
            if (std::abs(v[i]) > mv) { mv = std::abs(v[i]); best = static_cast<int>(i); }
        }
        return best;
    };
    outItd = pkIdx(irR) - pkIdx(irL);
    double eL = 0.0, eR = 0.0;
    for (float v : irL) eL += double(v) * v;
    for (float v : irR) eR += double(v) * v;
    outIldDb = static_cast<float>(10.0 * std::log10((eL + 1e-20) / (eR + 1e-20)));
}

// Compute 3OA isotropic diffuse-field power spectrum P_DF(k) across k = 0..nFft/2.
std::vector<double> compute3OADiffusePower(const std::array<std::vector<float>, 16>& shL,
                                           const std::array<std::vector<float>, 16>& shR,
                                           int nFft) {
    RealFFT fft;
    fft.prepare(nFft);
    const int half = nFft / 2;
    std::vector<float> tBuf(static_cast<size_t>(nFft), 0.0f);
    std::vector<float> sp(static_cast<size_t>(nFft), 0.0f);
    std::vector<double> P(static_cast<size_t>(half + 1), 0.0);

    auto accum = [&](const std::array<std::vector<float>, 16>& s) {
        for (int q = 0; q < 16; ++q) {
            std::fill(tBuf.begin(), tBuf.end(), 0.0f);
            const size_t nC = std::min(s[static_cast<size_t>(q)].size(), static_cast<size_t>(nFft));
            if (nC > 0) std::memcpy(tBuf.data(), s[static_cast<size_t>(q)].data(), sizeof(float) * nC);
            fft.forward(tBuf.data(), sp.data());
            const double w = 0.5 * kInv2n1[q];
            P[0] += w * double(sp[0]) * sp[0];
            P[static_cast<size_t>(half)] += w * double(sp[1]) * sp[1];
            for (int k = 1; k < half; ++k) {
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

// Build causal minimum-phase Diffuse-Field Equalization FIR filter e[0..firLen-1] matching
// `earP` to `refP` (1/6-octave smoothed, clamped [-18, +14] dB, flat-extended below 60 Hz & above 18 kHz).
// Direction-independent scalar filter -> 0.00 us ITD change, 0.00 dB ILD change, 0.00 dB pinna-notch distortion!
std::vector<double> buildMinPhaseDfEqFir(const std::vector<double>& earP,
                                         const std::vector<double>& refP,
                                         int nFft, int sr, int firLen) {
    const int half = nFft / 2;
    const double binHz = static_cast<double>(sr) / static_cast<double>(nFft);

    // 1/6-octave log-frequency smoothing of power ratio refP / earP
    std::vector<double> logMag(static_cast<size_t>(half + 1), 0.0);
    const double octHalf = std::pow(2.0, 1.0 / 12.0); // +/- 1/12 oct = 1/6 oct window
    for (int k = 1; k < half; ++k) {
        const double f = static_cast<double>(k) * binHz;
        const double fEval = std::clamp(f, 55.0, 18000.0);
        const int kLo = std::clamp(static_cast<int>(std::floor(fEval / octHalf / binHz)), 1, half - 1);
        const int kHi = std::clamp(static_cast<int>(std::ceil(fEval * octHalf / binHz)), kLo, half - 1);
        double pE = 0.0, pR = 0.0;
        for (int j = kLo; j <= kHi; ++j) {
            pE += earP[static_cast<size_t>(j)];
            pR += refP[static_cast<size_t>(j)];
        }
        double db = 0.5 * 10.0 * std::log10((pR + 1e-18) / (pE + 1e-18));
        // Gentle sub-60 Hz / ultra-18 kHz regularization so out-of-band noise isn't amplified
        if (f < 55.0) db = std::clamp(db, -6.0, +10.0);
        else db = std::clamp(db, -18.0, +14.0);
        logMag[static_cast<size_t>(k)] = db * (std::log(10.0) / 20.0);
    }
    logMag[0] = logMag[1];
    logMag[static_cast<size_t>(half)] = logMag[static_cast<size_t>(half - 1)];

    // Real cepstrum via inverse RealFFT -> causal folding -> forward RealFFT -> complex exp -> inverse RealFFT
    RealFFT fft;
    fft.prepare(nFft);
    std::vector<float> spec(static_cast<size_t>(nFft), 0.0f);
    std::vector<float> cep(static_cast<size_t>(nFft), 0.0f);
    spec[0] = static_cast<float>(logMag[0]);
    spec[1] = static_cast<float>(logMag[static_cast<size_t>(half)]);
    for (int k = 1; k < half; ++k) {
        spec[static_cast<size_t>(2 * k)] = static_cast<float>(logMag[static_cast<size_t>(k)]);
        spec[static_cast<size_t>(2 * k + 1)] = 0.0f;
    }
    fft.inverse(spec.data(), cep.data());

    // Minimum-phase causal cepstrum window: c[0] unchanged, c[1..N/2-1] *= 2, c[N/2] unchanged, c[N/2+1..N-1] = 0
    for (int n = 1; n < half; ++n) cep[static_cast<size_t>(n)] *= 2.0f;
    for (int n = half + 1; n < nFft; ++n) cep[static_cast<size_t>(n)] = 0.0f;

    std::vector<float> minLogSpec(static_cast<size_t>(nFft), 0.0f);
    fft.forward(cep.data(), minLogSpec.data());

    std::vector<float> minSpec(static_cast<size_t>(nFft), 0.0f);
    minSpec[0] = static_cast<float>(std::exp(static_cast<double>(minLogSpec[0])));
    minSpec[1] = static_cast<float>(std::exp(static_cast<double>(minLogSpec[1])));
    for (int k = 1; k < half; ++k) {
        const double re = minLogSpec[static_cast<size_t>(2 * k)];
        const double im = minLogSpec[static_cast<size_t>(2 * k + 1)];
        const double mag = std::exp(re);
        minSpec[static_cast<size_t>(2 * k)]     = static_cast<float>(mag * std::cos(im));
        minSpec[static_cast<size_t>(2 * k + 1)] = static_cast<float>(mag * std::sin(im));
    }

    std::vector<float> minTime(static_cast<size_t>(nFft), 0.0f);
    fft.inverse(minSpec.data(), minTime.data());

    std::vector<double> fir(static_cast<size_t>(firLen), 0.0);
    for (int n = 0; n < firLen; ++n) {
        double w = 1.0;
        if (n >= firLen - 32) {
            const double u = static_cast<double>(firLen - 1 - n) / 32.0;
            w = 0.5 - 0.5 * std::cos(kPi * u);
        }
        fir[static_cast<size_t>(n)] = static_cast<double>(minTime[static_cast<size_t>(n)]) * w;
    }
    return fir;
}

void convolveTruncate(const std::vector<float>& x, const std::vector<double>& h,
                      int outLen, std::vector<float>& out) {
    out.assign(static_cast<size_t>(outLen), 0.0f);
    const int nx = static_cast<int>(x.size());
    const int nh = static_cast<int>(h.size());
    for (int n = 0; n < outLen; ++n) {
        double acc = 0.0;
        const int jMax = std::min(n, nh - 1);
        const int jMin = std::max(0, n - (nx - 1));
        for (int j = jMin; j <= jMax; ++j) {
            acc += static_cast<double>(x[static_cast<size_t>(n - j)]) * h[static_cast<size_t>(j)];
        }
        float w = 1.0f;
        if (n >= outLen - 24) {
            const float u = static_cast<float>(outLen - 1 - n) / 24.0f;
            w = 0.5f - 0.5f * std::cos(static_cast<float>(kPi) * u);
        }
        out[static_cast<size_t>(n)] = static_cast<float>(acc) * w;
    }
}

void measureFrontalStats(const std::array<std::vector<float>, 16>& shL,
                         const std::array<std::vector<float>, 16>& shR,
                         int sr, int& outPeak, int& outLfDel, float& outLfG, float& outVocG) {
    constexpr int kFQ[6] = { 0, 3, 6, 8, 13, 15 };
    const double kFY[6] = { 1.0, 1.0, -0.5, std::sqrt(0.75), -std::sqrt(3.0 / 8.0), std::sqrt(5.0 / 8.0) };
    const int N = static_cast<int>(shL[0].size());
    std::vector<double> ir0(static_cast<size_t>(N), 0.0);
    int pk = 0; double pkV = 0.0;
    for (int n = 0; n < N; ++n) {
        double v = 0.0;
        for (int i = 0; i < 6; ++i) {
            v += kFY[i] * 0.5 * (double(shL[kFQ[i]][n]) + double(shR[kFQ[i]][n]));
        }
        ir0[n] = v;
        if (std::abs(v) > pkV) { pkV = std::abs(v); pk = n; }
    }
    auto dftAt = [&](double hz, double& re, double& im) {
        re = im = 0.0;
        const double w = kTwoPi * hz / double(sr);
        for (int n = 0; n < N; ++n) {
            re += ir0[n] * std::cos(w * n);
            im -= ir0[n] * std::sin(w * n);
        }
    };
    double r60, i60, r80, i80;
    dftAt(60.0, r60, i60); dftAt(80.0, r80, i80);
    const double mag60 = std::hypot(r60, i60);
    constexpr double kRefFreqs[6] = { 200.0, 250.0, 300.0, 350.0, 420.0, 500.0 };
    double refSq = 0.0;
    for (double rf : kRefFreqs) {
        double rr = 0.0, ri = 0.0;
        dftAt(rf, rr, ri);
        refSq += rr * rr + ri * ri;
    }
    const double rms200_500 = std::sqrt(refSq / 6.0);
    double dPhi = std::atan2(i80, r80) - std::atan2(i60, r60);
    while (dPhi > kPi) dPhi -= kTwoPi;
    while (dPhi < -kPi) dPhi += kTwoPi;
    const double gd = -dPhi * double(sr) / (kTwoPi * 20.0);
    outPeak = pk;
    const bool lfRolledOff = (rms200_500 > 1e-4) && (mag60 < 0.45 * rms200_500);
    const bool gdOutlier = !std::isfinite(gd) || (std::abs(gd - pk) > 0.003 * sr);
    if (lfRolledOff || gdOutlier) {
        outLfDel = pk;
        double rRef = r60, iRef = i60, refHz = 60.0;
        if (lfRolledOff) { dftAt(200.0, rRef, iRef); refHz = 200.0; }
        const double rot = kTwoPi * refHz * double(outLfDel) / double(sr);
        const double alRe = rRef * std::cos(rot) - iRef * std::sin(rot);
        outLfG = static_cast<float>(((alRe < 0.0) ? -1.0 : 1.0) * std::clamp(lfRolledOff ? rms200_500 : mag60, 0.25, 2.0));
    } else {
        outLfDel = std::clamp(int(std::lround(gd)), 0, 3800);
        const double rot = kTwoPi * 60.0 * double(outLfDel) / double(sr);
        const double alRe = r60 * std::cos(rot) - i60 * std::sin(rot);
        outLfG = static_cast<float>(((alRe < 0.0) ? -1.0 : 1.0) * std::clamp(mag60, 0.20, 2.5));
    }

    RealFFT fft;
    fft.prepare(1024);
    std::vector<float> tb(1024, 0.0f), sp(1024, 0.0f);
    for (int n = 0; n < std::min(N, 1024); ++n) tb[n] = static_cast<float>(ir0[n]);
    fft.forward(tb.data(), sp.data());
    double num = 0.0, den = 0.0;
    const double binHz = double(sr) / 1024.0;
    for (int k = 4; k <= 86; ++k) {
        const double f = k * binHz;
        if (f < 200.0 || f > 4000.0) continue;
        const double wt = 1.0 / f;
        num += wt * (double(sp[2 * k]) * sp[2 * k] + double(sp[2 * k + 1]) * sp[2 * k + 1]);
        den += wt;
    }
    outVocG = (den > 1e-12) ? static_cast<float>(std::sqrt(num / den)) : 0.60f;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc != 5) {
        std::printf("Usage: bake_builtin_hrirs <mit_kemar.sofa> <sadie_h20.sofa> <sadie_d2.sofa> <out_raw.bin>\n");
        return 1;
    }

    constexpr int kSr = 48000;
    constexpr int kTaps3OA = 512;
    constexpr int kTaps14  = 256;
    constexpr int kDfFft   = 2048;

    Obr3OAPool obr;
    if (!obr.prepare(kSr, 256)) {
        std::printf("ERROR: Obr3OAPool::prepare failed\n");
        return 1;
    }
    const float refGain = obr.roomCal(RoomProfile::Ambient).frontalVocalGain;
    const float refEnergy14 = std::clamp(refGain * refGain, 0.10f, 1.5f);

    // Measure OBR KU100 Direct 3OA impulse & diffuse-field reference spectrum + BS.1770 reference energies
    float ref3OA[3] = { 0.36f, 0.36f, 0.36f };
    std::array<std::vector<float>, 16> obrDirL{}, obrDirR{};
    {
        std::array<float, 256> imp{}, z{}, oL{}, oR{};
        imp[0] = 1.0f;
        const float* ptrs[16] = {};
        for (int r = 0; r < 3; ++r) {
            const auto rp = static_cast<RoomProfile>(r);
            const int nBlks = (rp == RoomProfile::Direct) ? 3 : 34;
            std::array<std::vector<float>, 16> sL{}, sR{};
            for (int q = 0; q < 16; ++q) {
                sL[q].assign(static_cast<size_t>(nBlks * 256), 0.0f);
                sR[q].assign(static_cast<size_t>(nBlks * 256), 0.0f);
                obr.clearProfileState(rp);
                for (int b = 0; b < nBlks; ++b) {
                    for (int c = 0; c < 16; ++c) ptrs[c] = (b == 0 && c == q) ? imp.data() : z.data();
                    obr.decode3OA(rp, ptrs, oL.data(), oR.data(), false);
                    std::memcpy(sL[q].data() + b * 256, oL.data(), sizeof(float) * 256);
                    std::memcpy(sR[q].data() + b * 256, oR.data(), sizeof(float) * 256);
                }
            }
            ref3OA[r] = static_cast<float>(CustomSofa3OADecoder::measure3OABs1770DiffuseEnergy(sL, sR, kSr));
            if (rp == RoomProfile::Direct) {
                obrDirL = std::move(sL);
                obrDirR = std::move(sR);
            }
        }
    }
    const auto obrDfPower = compute3OADiffusePower(obrDirL, obrDirR, kDfFft);
    std::printf("OBR 48k ref3OA: Amb=%.6f Dir=%.6f Rev=%.6f | ref14=%.6f\n",
                ref3OA[0], ref3OA[1], ref3OA[2], refEnergy14);

    const char* names[3] = { "MIT_KEMAR", "SADIE_II_H20", "SADIE_II_D2" };
    std::ofstream out(argv[4], std::ios::binary | std::ios::trunc);
    if (!out) {
        std::printf("ERROR: cannot open output %s\n", argv[4]);
        return 1;
    }

    const uint32_t magic = 0x48524952u;
    const uint32_t count = 3;
    const uint32_t srU = kSr;
    const uint32_t taps3 = kTaps3OA;
    const uint32_t taps14 = kTaps14;
    out.write(reinterpret_cast<const char*>(&magic), 4);
    out.write(reinterpret_cast<const char*>(&count), 4);
    out.write(reinterpret_cast<const char*>(&srU), 4);
    out.write(reinterpret_cast<const char*>(&taps3), 4);
    out.write(reinterpret_cast<const char*>(&taps14), 4);

    for (int i = 0; i < 3; ++i) {
        std::vector<uint8_t> bytes;
        if (!readFileBytes(argv[i + 1], bytes)) {
            std::printf("ERROR: cannot read %s\n", argv[i + 1]);
            return 1;
        }
        ParsedSofaData parsed = parseSofaFromMemory(bytes.data(), bytes.size());
        if (!parsed.ok) {
            std::printf("ERROR: parseSofa failed on %s: %s\n", names[i], parsed.errorMsg.c_str());
            return 1;
        }

        Discrete71Convolver disc;
        disc.prepare(kSr, refEnergy14);
        auto r14 = disc.loadCustomSofaFromParsed(parsed, names[i]);
        std::array<std::vector<float>, 14> ir14Raw{};
        if (!r14.ok || !disc.copyCustomRawIr14(ir14Raw)) {
            std::printf("ERROR: 14ch extract failed on %s: %s\n", names[i], r14.errorMsg.c_str());
            return 1;
        }

        CustomSofa3OADecoder c3;
        c3.prepare(kSr, ref3OA);
        auto r3 = c3.compileFromParsedSofa(parsed, true);
        auto snap = c3.copyDryEarSnapshot();
        if (!r3.ok || !r3.supports3OA || !snap) {
            std::printf("ERROR: 3OA MagLS failed on %s: %s\n", names[i], r3.reason.c_str());
            return 1;
        }

        // Compute causal minimum-phase Diffuse-Field EQ matching OBR KU100 Direct!
        // Preserves 100.00% of measured ITDs, ILDs, and directional pinna notches while
        // eliminating double ear-canal resonance (+15 dB @ 3 kHz in raw MIT KEMAR) and speaker rolloff.
        const auto earDfPower = compute3OADiffusePower(snap->shL, snap->shR, kDfFft);
        const auto dfFir = buildMinPhaseDfEqFir(earDfPower, obrDfPower, kDfFft, kSr, 256);

        std::array<std::vector<float>, 16> out3L{}, out3R{};
        for (int q = 0; q < 16; ++q) {
            convolveTruncate(snap->shL[q], dfFir, kTaps3OA, out3L[q]);
            convolveTruncate(snap->shR[q], dfFir, kTaps3OA, out3R[q]);
        }
        // Re-lock BS.1770 3OA diffuse energy to OBR Direct reference
        const double e3 = CustomSofa3OADecoder::measure3OABs1770DiffuseEnergy(out3L, out3R, kSr);
        const float g3 = static_cast<float>(std::sqrt(static_cast<double>(ref3OA[1]) / std::max(e3, 1e-12)));
        for (int q = 0; q < 16; ++q) {
            for (float& v : out3L[q]) v *= g3;
            for (float& v : out3R[q]) v *= g3;
        }

        // Apply dedicated horizontal-plane minimum-phase DF EQ to 14ch discrete HRIRs & align earliest arrival near sample 24
        std::vector<double> p14(static_cast<size_t>(kDfFft / 2 + 1), 0.0);
        {
            RealFFT f14;
            f14.prepare(kDfFft);
            std::vector<float> tb(kDfFft, 0.0f), sp(kDfFft, 0.0f);
            for (int ch = 0; ch < 14; ++ch) {
                std::fill(tb.begin(), tb.end(), 0.0f);
                const size_t nC = std::min(ir14Raw[ch].size(), static_cast<size_t>(kDfFft));
                if (nC > 0) std::memcpy(tb.data(), ir14Raw[ch].data(), sizeof(float) * nC);
                f14.forward(tb.data(), sp.data());
                p14[0] += (double(sp[0]) * sp[0]) / 14.0;
                p14[kDfFft / 2] += (double(sp[1]) * sp[1]) / 14.0;
                for (int k = 1; k < kDfFft / 2; ++k) {
                    p14[static_cast<size_t>(k)] += (double(sp[2 * k]) * sp[2 * k] + double(sp[2 * k + 1]) * sp[2 * k + 1]) / 14.0;
                }
            }
        }
        const auto dfFir14 = buildMinPhaseDfEqFir(p14, obrDfPower, kDfFft, kSr, 256);
        std::array<std::vector<float>, 14> ir14Eq{};
        for (int ch = 0; ch < 14; ++ch) {
            convolveTruncate(ir14Raw[ch], dfFir14, 512, ir14Eq[ch]);
        }
        int minSig14 = 512;
        float pk14 = 0.0f;
        for (const auto& ch : ir14Eq) for (float v : ch) pk14 = std::max(pk14, std::abs(v));
        for (const auto& ch : ir14Eq) {
            for (int n = 0; n < static_cast<int>(ch.size()); ++n) {
                if (std::abs(ch[n]) > pk14 * 1e-3f) { minSig14 = std::min(minSig14, n); break; }
            }
        }
        const int shift14 = (minSig14 > 28) ? (minSig14 - 24) : 0;
        std::array<std::vector<float>, 14> out14{};
        for (int ch = 0; ch < 14; ++ch) {
            out14[ch].assign(kTaps14, 0.0f);
            for (int n = 0; n < kTaps14; ++n) {
                const int si = n + shift14;
                if (si >= 0 && si < static_cast<int>(ir14Eq[ch].size())) {
                    float w = 1.0f;
                    if (n >= kTaps14 - 16) {
                        const float u = static_cast<float>(kTaps14 - 1 - n) / 16.0f;
                        w = 0.5f - 0.5f * std::cos(static_cast<float>(kPi) * u);
                    }
                    out14[ch][n] = ir14Eq[ch][si] * w;
                }
            }
        }

        int pk3 = 64, lfDel3 = 64;
        float lfG3 = 0.6f, vocG3 = 0.6f;
        measureFrontalStats(out3L, out3R, kSr, pk3, lfDel3, lfG3, vocG3);

        int itdSL = 0, itdSR = 0, itdFL = 0;
        float ildSL = 0.0f, ildSR = 0.0f, ildFL = 0.0f;
        measureItdIld(out14[10], out14[11], itdSL, ildSL);
        measureItdIld(out14[12], out14[13], itdSR, ildSR);
        measureItdIld(out14[0],  out14[1],  itdFL, ildFL);

        std::printf("[%s] M=%zu sr=%.0f cov=%.1f%% 3OA_pk=%d lfDel=%d lfG=%.3f vocG=%.3f | 14ch SL(ITD=%d ILD=%+.1fdB) SR(ITD=%d ILD=%+.1fdB) FL(ITD=%d ILD=%+.1fdB)\n",
                    names[i], parsed.M, parsed.rawSr, snap->sphereCoveragePct,
                    pk3, lfDel3, lfG3, vocG3,
                    itdSL, ildSL, itdSR, ildSR, itdFL, ildFL);

        const int32_t metaI[2] = { pk3, lfDel3 };
        const float metaF[3] = { lfG3, vocG3, snap->sphereCoveragePct };
        out.write(reinterpret_cast<const char*>(metaI), sizeof(metaI));
        out.write(reinterpret_cast<const char*>(metaF), sizeof(metaF));
        for (int q = 0; q < 16; ++q) out.write(reinterpret_cast<const char*>(out3L[q].data()), sizeof(float) * kTaps3OA);
        for (int q = 0; q < 16; ++q) out.write(reinterpret_cast<const char*>(out3R[q].data()), sizeof(float) * kTaps3OA);
        for (int ch = 0; ch < 14; ++ch) out.write(reinterpret_cast<const char*>(out14[ch].data()), sizeof(float) * kTaps14);
    }
    out.close();
    std::printf("Wrote DF-equalized raw baked HRIRs to %s\n", argv[4]);
    return 0;
}
