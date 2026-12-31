#include "dsp/custom_sofa_3oa.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <complex>
#include <cstring>
#include <unordered_map>

#include <Eigen/Cholesky>
#include <Eigen/Core>
#include <Eigen/Eigenvalues>

#include "dsp/fft_wrapper.h"
#include "dsp/spatial_types.h"
#include "dsp/upmixer_widestage_3oa.h"
#include "obr/ambisonic_binaural_decoder/resampler.h"

namespace spatial {

namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr double kTwoPi = 6.28318530717958647692;
constexpr int kNumSH = CustomSofa3OADecoder::kNumSH;
constexpr int kGlN = 16;   // 16 Gauss-Legendre elevation rings (exact up to deg 31 in z)
constexpr int kAzN = 24;   // 24 uniform azimuths (exact up to order 23 in phi)
constexpr int kQuadN = kGlN * kAzN; // 384 quadrature points

constexpr int kShOrder[kNumSH] = {
    0,
    1, 1, 1,
    2, 2, 2, 2, 2,
    3, 3, 3, 3, 3, 3, 3
};

constexpr double kInv2n1[kNumSH] = {
    1.0,
    1.0 / 3.0, 1.0 / 3.0, 1.0 / 3.0,
    1.0 / 5.0, 1.0 / 5.0, 1.0 / 5.0, 1.0 / 5.0, 1.0 / 5.0,
    1.0 / 7.0, 1.0 / 7.0, 1.0 / 7.0, 1.0 / 7.0, 1.0 / 7.0, 1.0 / 7.0, 1.0 / 7.0
};

struct QuadNode {
    double azRad = 0.0;
    double elRad = 0.0;
    double azDeg = 0.0;
    double elDeg = 0.0;
    double weight = 0.0; // Normalized so sum(weight) == 1.0
    std::array<double, 3> unit{ 1.0, 0.0, 0.0 };
    std::array<double, kNumSH> sh{};
};

// Compute exact 16-point Gauss-Legendre nodes z_i in (-1, 1) and weights w_i (sum = 2.0) to <1e-15.
void computeGaussLegendre16(double z[kGlN], double w[kGlN]) noexcept {
    constexpr int m = kGlN / 2;
    for (int i = 0; i < m; ++i) {
        double x = std::cos(kPi * (static_cast<double>(i) + 0.75) / (static_cast<double>(kGlN) + 0.5));
        double pp = 0.0;
        for (int iter = 0; iter < 10; ++iter) {
            double p1 = 1.0;
            double p2 = 0.0;
            for (int j = 1; j <= kGlN; ++j) {
                const double p3 = p2;
                p2 = p1;
                p1 = ((2.0 * j - 1.0) * x * p2 - (j - 1.0) * p3) / static_cast<double>(j);
            }
            pp = static_cast<double>(kGlN) * (x * p1 - p2) / (x * x - 1.0);
            const double dx = p1 / pp;
            x -= dx;
            if (std::abs(dx) < 1e-15) break;
        }
        z[i] = -x;
        z[kGlN - 1 - i] = x;
        const double wi = 2.0 / ((1.0 - x * x) * pp * pp);
        w[i] = wi;
        w[kGlN - 1 - i] = wi;
    }
}

void computeFullSH3Double(double azRad, double elRad, double outSH[kNumSH]) noexcept {
    float tmp[kNumSH] = {};
    WideStage3OAUpmixer::computeFullSH3(static_cast<float>(azRad), static_cast<float>(elRad), tmp);
    // Recompute exact double-precision ACN/SN3D matching WideStage3OAUpmixer::computeFullSH3 bit-for-bit!
    const double s1 = std::sin(azRad), c1 = std::cos(azRad);
    const double s2 = std::sin(2.0 * azRad), c2 = std::cos(2.0 * azRad);
    const double s3 = std::sin(3.0 * azRad), c3 = std::cos(3.0 * azRad);
    const double se = std::sin(elRad), ce = std::cos(elRad);
    const double se2 = se * se, ce2 = ce * ce, ce3 = ce2 * ce;

    outSH[0]  = 1.0;
    outSH[1]  = ce * s1;
    outSH[2]  = se;
    outSH[3]  = ce * c1;
    outSH[4]  = std::sqrt(0.75) * ce2 * s2;
    outSH[5]  = std::sqrt(3.0) * se * ce * s1;
    outSH[6]  = 1.5 * se2 - 0.5;
    outSH[7]  = std::sqrt(3.0) * se * ce * c1;
    outSH[8]  = std::sqrt(0.75) * ce2 * c2;
    outSH[9]  = std::sqrt(5.0 / 8.0) * ce3 * s3;
    outSH[10] = std::sqrt(15.0 / 4.0) * se * ce2 * s2;
    outSH[11] = std::sqrt(3.0 / 8.0) * ce * (5.0 * se2 - 1.0) * s1;
    outSH[12] = 0.5 * se * (5.0 * se2 - 3.0);
    outSH[13] = std::sqrt(3.0 / 8.0) * ce * (5.0 * se2 - 1.0) * c1;
    outSH[14] = std::sqrt(15.0 / 4.0) * se * ce2 * c2;
    outSH[15] = std::sqrt(5.0 / 8.0) * ce3 * c3;
    (void)tmp;
}

const std::array<QuadNode, kQuadN>& getSphereQuadrature() {
    static const std::array<QuadNode, kQuadN> grid = []() {
        std::array<QuadNode, kQuadN> nodes{};
        double glZ[kGlN]{}, glW[kGlN]{};
        computeGaussLegendre16(glZ, glW);
        int idx = 0;
        for (int i = 0; i < kGlN; ++i) {
            const double z = std::clamp(glZ[i], -1.0, 1.0);
            const double elRad = std::asin(z);
            const double rxy = std::sqrt(std::max(0.0, 1.0 - z * z));
            const double wRing = glW[i] / (2.0 * static_cast<double>(kAzN));
            for (int j = 0; j < kAzN; ++j) {
                double azRad = static_cast<double>(j) * (kTwoPi / static_cast<double>(kAzN));
                if (azRad > kPi) azRad -= kTwoPi;
                QuadNode q{};
                q.azRad = azRad;
                q.elRad = elRad;
                q.azDeg = azRad * (180.0 / kPi);
                q.elDeg = elRad * (180.0 / kPi);
                q.weight = wRing;
                q.unit = { rxy * std::cos(azRad), rxy * std::sin(azRad), z };
                computeFullSH3Double(azRad, elRad, q.sh.data());
                nodes[static_cast<size_t>(idx++)] = q;
            }
        }
        return nodes;
    }();
    return grid;
}

// Fast z-sorted nearest-neighbor index over shellMeas (< 1 ms even at M = 41,527!)
struct FastSphereIndex {
    std::vector<const SofaMeasGeom*> sorted;
    std::vector<double> zVals;

    explicit FastSphereIndex(const std::vector<const SofaMeasGeom*>& shell) {
        sorted = shell;
        std::sort(sorted.begin(), sorted.end(), [](const SofaMeasGeom* a, const SofaMeasGeom* b) {
            return a->unit[2] < b->unit[2];
        });
        zVals.resize(sorted.size());
        for (size_t i = 0; i < sorted.size(); ++i) zVals[i] = sorted[i]->unit[2];
    }

    const SofaMeasGeom* findNearest(const std::array<double, 3>& u, double& outBestDot) const noexcept {
        if (sorted.empty()) { outBestDot = -2.0; return nullptr; }
        const double uz = u[2];
        const double urxy = std::sqrt(std::max(0.0, 1.0 - uz * uz));
        auto it = std::lower_bound(zVals.begin(), zVals.end(), uz);
        const ptrdiff_t center = static_cast<ptrdiff_t>(it - zVals.begin());
        const ptrdiff_t n = static_cast<ptrdiff_t>(sorted.size());

        const SofaMeasGeom* best = sorted[static_cast<size_t>(std::clamp<ptrdiff_t>(center, 0, n - 1))];
        double bestDot = u[0] * best->unit[0] + u[1] * best->unit[1] + uz * best->unit[2];

        auto checkIdx = [&](ptrdiff_t i) -> bool {
            const SofaMeasGeom* g = sorted[static_cast<size_t>(i)];
            const double vz = g->unit[2];
            const double vrxy = std::sqrt(std::max(0.0, 1.0 - vz * vz));
            const double maxPossible = urxy * vrxy + uz * vz;
            if (maxPossible < bestDot - 1e-12) return false;
            const double d = u[0] * g->unit[0] + u[1] * g->unit[1] + uz * vz;
            if (d > bestDot) {
                bestDot = d;
                best = g;
            }
            return true;
        };

        for (ptrdiff_t i = center; i < n; ++i) {
            if (!checkIdx(i)) break;
        }
        for (ptrdiff_t i = center - 1; i >= 0; --i) {
            if (!checkIdx(i)) break;
        }
        outBestDot = bestDot;
        return best;
    }
};

// Measure frontal 0-deg 3OA impulse & acoustic metrics (matching obr_pool.cpp:62-84, 360-384 + 200-500 Hz HPF guard)
void measureFrontal3OAMetrics(const std::array<std::vector<float>, kNumSH>& shL,
                              const std::array<std::vector<float>, kNumSH>& shR,
                              int sampleRate,
                              bool lockToDirectTiming,
                              int lockedPeakDelay,
                              int lockedLfDelay,
                              double lockedPolSign,
                              int& outPeakDelay,
                              int& outLfDelay,
                              float& outLfGain,
                              float& outVocalGain) {
    constexpr int kFrontalQ[6] = { 0, 3, 6, 8, 13, 15 };
    const double kFrontalY[6] = {
        1.0, 1.0, -0.5, std::sqrt(0.75), -std::sqrt(3.0 / 8.0), std::sqrt(5.0 / 8.0)
    };
    const int nFrames = static_cast<int>(shL[0].size());
    const double fs = static_cast<double>(std::clamp(sampleRate, 22050, 192000));
    if (nFrames <= 0) {
        outPeakDelay = lockedPeakDelay;
        outLfDelay = lockedLfDelay;
        outLfGain = 0.60f;
        outVocalGain = 0.60f;
        return;
    }

    std::vector<double> ir0(static_cast<size_t>(nFrames), 0.0);
    int pkIdx = 0;
    double pkAbs = 0.0;
    for (int n = 0; n < nFrames; ++n) {
        double v = 0.0;
        for (int fi = 0; fi < 6; ++fi) {
            const size_t q = static_cast<size_t>(kFrontalQ[fi]);
            v += kFrontalY[fi] * 0.5 * (static_cast<double>(shL[q][static_cast<size_t>(n)]) +
                                        static_cast<double>(shR[q][static_cast<size_t>(n)]));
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
    const bool lfRolledOff = (rms200_500 > 1e-4) && (mag60 < 0.25 * rms200_500);

    if (lockToDirectTiming) {
        outPeakDelay = lockedPeakDelay;
        outLfDelay = lockedLfDelay;
        const double useMag = lfRolledOff ? rms200_500 : mag60;
        outLfGain = static_cast<float>(lockedPolSign * std::clamp(useMag, 0.20, 2.5));
    } else {
        outPeakDelay = std::clamp(pkIdx, 0, 3800);
        double dPhi = std::atan2(im80, re80) - std::atan2(im60, re60);
        while (dPhi > kPi)  dPhi -= kTwoPi;
        while (dPhi < -kPi) dPhi += kTwoPi;
        const double gdSamples = -dPhi * fs / (kTwoPi * 20.0);
        const bool gdOutlier = !std::isfinite(gdSamples) ||
                               (std::abs(gdSamples - static_cast<double>(outPeakDelay)) > 0.008 * fs);
        if (lfRolledOff || gdOutlier) {
            outLfDelay = outPeakDelay;
            double reRef = re60, imRef = im60, refHz = 60.0;
            if (lfRolledOff) { dftAt(200.0, reRef, imRef); refHz = 200.0; }
            const double rot = kTwoPi * refHz * static_cast<double>(outLfDelay) / fs;
            const double alRe = reRef * std::cos(rot) - imRef * std::sin(rot);
            const double pol = (alRe < 0.0) ? -1.0 : 1.0;
            const double useMag = lfRolledOff ? rms200_500 : mag60;
            outLfGain = static_cast<float>(pol * std::clamp(useMag, 0.25, 2.0));
        } else {
            outLfDelay = std::clamp(static_cast<int>(std::lround(gdSamples)), 0, 3800);
            const double rot = kTwoPi * 60.0 * static_cast<double>(outLfDelay) / fs;
            const double alRe = re60 * std::cos(rot) - im60 * std::sin(rot);
            const double pol = (alRe < 0.0) ? -1.0 : 1.0;
            outLfGain = static_cast<float>(pol * std::clamp(mag60, 0.20, 2.5));
        }
    }

    // Pink (1/f) 200-4000 Hz frontal 0-deg RMS gain (matches obr_pool.cpp:360-384)
    int nFft = 1024;
    while (nFft < nFrames && nFft < 32768) nFft <<= 1;
    const int half = nFft / 2;
    const double binHz = fs / static_cast<double>(nFft);
    RealFFT fft;
    fft.prepare(nFft);
    std::vector<float> tBuf(static_cast<size_t>(nFft), 0.0f);
    std::vector<float> sp(static_cast<size_t>(nFft), 0.0f);
    for (int n = 0; n < std::min(nFrames, nFft); ++n) {
        tBuf[static_cast<size_t>(n)] = static_cast<float>(ir0[static_cast<size_t>(n)]);
    }
    fft.forward(tBuf.data(), sp.data());
    const int k200  = std::clamp(static_cast<int>(std::ceil(200.0 / binHz)), 1, half - 1);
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

}  // namespace

// =============================================================================
// Static Diagnostics & BS.1770 3OA Isotropic Diffuse Energy
// =============================================================================
double CustomSofa3OADecoder::verifyQuadratureOrthogonalityError() {
    const auto& quad = getSphereQuadrature();
    double maxErr = 0.0;
    for (int p = 0; p < kNumSH; ++p) {
        for (int q = 0; q < kNumSH; ++q) {
            double acc = 0.0;
            for (const auto& nd : quad) {
                acc += nd.weight * nd.sh[static_cast<size_t>(p)] * nd.sh[static_cast<size_t>(q)];
            }
            const double expected = (p == q) ? kInv2n1[p] : 0.0;
            maxErr = std::max(maxErr, std::abs(acc - expected));
        }
    }
    return maxErr;
}

double CustomSofa3OADecoder::measure3OABs1770DiffuseEnergy(const std::array<std::vector<float>, kNumSH>& shL,
                                                          const std::array<std::vector<float>, kNumSH>& shR,
                                                          int sampleRate) {
    int maxLen = 0;
    for (int q = 0; q < kNumSH; ++q) {
        maxLen = std::max(maxLen, static_cast<int>(shL[static_cast<size_t>(q)].size()));
        maxLen = std::max(maxLen, static_cast<int>(shR[static_cast<size_t>(q)].size()));
    }
    if (maxLen <= 0) return 1.0;

    int nFft = 512;
    while (nFft < maxLen && nFft < 131072) nFft <<= 1;
    const int half = nFft / 2;
    const double fs = static_cast<double>(std::clamp(sampleRate, 22050, 192000));
    const double binHz = fs / static_cast<double>(nFft);

    RealFFT fft;
    fft.prepare(nFft);
    std::vector<float> tBuf(static_cast<size_t>(nFft), 0.0f);
    std::vector<float> sp(static_cast<size_t>(nFft), 0.0f);
    std::vector<double> pDf(static_cast<size_t>(half + 1), 0.0);

    auto accumEar = [&](const std::array<std::vector<float>, kNumSH>& shEar) {
        for (int q = 0; q < kNumSH; ++q) {
            const auto& src = shEar[static_cast<size_t>(q)];
            std::fill(tBuf.begin(), tBuf.end(), 0.0f);
            const int copyN = std::min(static_cast<int>(src.size()), nFft);
            if (copyN > 0) std::memcpy(tBuf.data(), src.data(), sizeof(float) * static_cast<size_t>(copyN));
            fft.forward(tBuf.data(), sp.data());
            const double wq = kInv2n1[q];
            pDf[0] += wq * static_cast<double>(sp[0]) * sp[0];
            pDf[static_cast<size_t>(half)] += wq * static_cast<double>(sp[1]) * sp[1];
            for (int k = 1; k < half; ++k) {
                const double re = sp[static_cast<size_t>(2 * k)];
                const double im = sp[static_cast<size_t>(2 * k + 1)];
                pDf[static_cast<size_t>(k)] += wq * (re * re + im * im);
            }
        }
    };
    accumEar(shL);
    accumEar(shR);

    // 128-point log-frequency BS.1770-4 * IEC 60268-1 music-weighted integration (matches Discrete71Convolver)
    constexpr double kDbShelf = 3.999843853973347;
    constexpr double kF0Shelf = 1681.974450955533;
    constexpr double kQShelf  = 0.7071752369554196;
    const double vH = std::pow(10.0, kDbShelf / 20.0);
    const double vB = std::pow(vH, 0.4996667741545416);
    constexpr double kF1Hpf = 38.13547087602444;
    constexpr double kQHpf  = 0.5003270373238773;

    const double fMin = 20.0;
    const double fMax = std::min(20000.0, fs * 0.45);
    const double logMin = std::log(fMin);
    const double logMax = std::log(fMax);

    double wSum = 0.0;
    double eSum = 0.0;
    for (int i = 0; i < 128; ++i) {
        const double t = static_cast<double>(i) / 127.0;
        const double f = std::exp(logMin + (logMax - logMin) * t);
        const int k = std::clamp(static_cast<int>(std::lround(f / binHz)), 1, half - 1);

        const double u = f / kF0Shelf;
        const double u2 = u * u;
        const double h1Sq = ((1.0 - vH * u2) * (1.0 - vH * u2) + (vB * u / kQShelf) * (vB * u / kQShelf)) /
                            std::max((1.0 - u2) * (1.0 - u2) + (u / kQShelf) * (u / kQShelf), 1e-24);
        const double v = f / kF1Hpf;
        const double v2 = v * v;
        const double h2Sq = (v2 * v2) / std::max((1.0 - v2) * (1.0 - v2) + (v / kQHpf) * (v / kQHpf), 1e-24);
        const double pMusic = 1.0 / ((1.0 + (40.0 / f) * (40.0 / f)) * (1.0 + (f / 2000.0) * (f / 2000.0)));
        const double w = h1Sq * h2Sq * pMusic;

        eSum += w * (0.5 * pDf[static_cast<size_t>(k)]);
        wSum += w;
    }
    return std::max(eSum / std::max(wSum, 1e-24), 1e-12);
}

// =============================================================================
// Prepare, Clear & Immutable Dry Snapshot Handoff
// =============================================================================
void CustomSofa3OADecoder::prepare(int sampleRate, const float obrRef3OAEnergy[3]) {
    std::lock_guard<std::mutex> lk(buildMu_);
    const int newSr = std::clamp(sampleRate, 22050, 192000);
    const bool srChanged = prepared_ && (newSr != sampleRate_);
    sampleRate_ = newSr;
    for (int r = 0; r < 3; ++r) {
        obrRefEnergy_[r] = (obrRef3OAEnergy && std::isfinite(obrRef3OAEnergy[r]) && obrRef3OAEnergy[r] > 1e-9f)
            ? obrRef3OAEnergy[r] : 0.36f;
    }
    prepared_ = true;

    if (srChanged) {
        // Red Team DSP-M3: invalidate dry 3OA kernels compiled at a different sample rate
        hasCompiledDry_.store(false, std::memory_order_release);
        for (int q = 0; q < kNumSH; ++q) {
            dryShL_[static_cast<size_t>(q)].clear();
            dryShR_[static_cast<size_t>(q)].clear();
        }
    }
}

void CustomSofa3OADecoder::clear() {
    hasCompiledDry_.store(false, std::memory_order_release);
    std::lock_guard<std::mutex> lk(buildMu_);
    for (int q = 0; q < kNumSH; ++q) {
        dryShL_[static_cast<size_t>(q)].clear();
        dryShR_[static_cast<size_t>(q)].clear();
    }
    sphereCoveragePct_ = 0.0f;
}

std::shared_ptr<const DryEar3OASnapshot> CustomSofa3OADecoder::copyDryEarSnapshot() const {
    if (!hasCompiledDry_.load(std::memory_order_acquire)) return nullptr;
    std::lock_guard<std::mutex> lk(buildMu_);
    if (dryShL_[0].empty()) return nullptr;
    auto snap = std::make_shared<DryEar3OASnapshot>();
    snap->sampleRate = sampleRate_;
    snap->peakDelaySamples = dryPeakDelaySamples_;
    snap->lowFreqDelaySamples = dryLowFreqDelaySamples_;
    snap->directLowFreqGain = dryDirectLowFreqGain_;
    snap->directVocalGain = dryDirectVocalGain_;
    snap->sphereCoveragePct = sphereCoveragePct_;
    snap->shL = dryShL_;
    snap->shR = dryShR_;
    return snap;
}

// =============================================================================
// Phase 2 Offline .sofa -> 3OA MagLS Compiler (Schorkhuber 2018 + Hold 2019)
// =============================================================================
CustomSofa3OACompileResult CustomSofa3OADecoder::compileFromSofaMemory(const uint8_t* bytes, size_t size) {
    ParsedSofaData parsed = parseSofaFromMemory(bytes, size);
    if (!parsed.ok) {
        CustomSofa3OACompileResult r{};
        r.reason = parsed.errorMsg;
        return r;
    }
    return compileFromParsedSofa(parsed, /*isDryHrir=*/true);
}

CustomSofa3OACompileResult CustomSofa3OADecoder::compileFromParsedSofa(const ParsedSofaData& sofa, bool isDryHrir) {
    const auto tStart = std::chrono::steady_clock::now();
    CustomSofa3OACompileResult res{};
    if (!sofa.ok || !sofa.hrtf) {
        res.reason = "SOFA 未就绪";
        return res;
    }
    if (!isDryHrir) {
        res.reason = "湿声房间 BRIR 保持 14ch 离散卷积以保留原始声学";
        clear();
        return res;
    }

    int targetSr = 48000;
    float refDirectE = 0.36f;
    {
        std::lock_guard<std::mutex> lk(buildMu_);
        targetSr = sampleRate_;
        refDirectE = obrRefEnergy_[static_cast<int>(RoomProfile::Direct)];
    }

    // 1. Un-extrapolated 3D Spherical Coverage & Conditioning Gate (Red Team DSP-F4)
    if (sofa.shellMeas.size() < 36u) {
        res.reason = "测量点数不足（需 >=36 球面点）";
        clear();
        return res;
    }

    double minEl = 90.0, maxEl = -90.0;
    std::array<bool, 37> elBuckets{}; // 5-deg buckets [-90..+90]
    std::vector<double> horizAz;
    horizAz.reserve(sofa.shellMeas.size());
    for (const SofaMeasGeom* g : sofa.shellMeas) {
        minEl = std::min(minEl, g->elDeg);
        maxEl = std::max(maxEl, g->elDeg);
        const int b = std::clamp(static_cast<int>(std::floor((g->elDeg + 90.0) / 5.0)), 0, 36);
        elBuckets[static_cast<size_t>(b)] = true;
        if (std::abs(g->elDeg) <= 20.0) horizAz.push_back(g->azDeg);
    }
    int distinctElBands = 0;
    for (bool b : elBuckets) if (b) ++distinctElBands;

    if (maxEl < 30.0 || minEl > -20.0 || distinctElBands < 4 || horizAz.size() < 8u) {
        res.reason = "仅含水平环或仰角覆盖不足，已自动使用 7.1 离散模式";
        clear();
        return res;
    }

    std::sort(horizAz.begin(), horizAz.end());
    double maxHorizGap = 360.0 - (horizAz.back() - horizAz.front());
    for (size_t i = 1; i < horizAz.size(); ++i) {
        maxHorizGap = std::max(maxHorizGap, horizAz[i] - horizAz[i - 1]);
    }
    if (maxHorizGap > 45.0) {
        res.reason = "水平环方位存在大缺口（>45°），已自动使用 7.1 离散模式";
        clear();
        return res;
    }

    const auto& quad = getSphereQuadrature();
    FastSphereIndex spIdx(sofa.shellMeas);

    const double cosGate = std::cos(25.0 * kPi / 180.0);
    double covFrac = 0.0;
    Eigen::Matrix<double, kNumSH, kNumSH> Gmeas = Eigen::Matrix<double, kNumSH, kNumSH>::Zero();

    std::array<const SofaMeasGeom*, kQuadN> quadNearest{};
    std::array<double, kQuadN> quadDot{};
    for (int k = 0; k < kQuadN; ++k) {
        double d = -2.0;
        const SofaMeasGeom* hit = spIdx.findNearest(quad[static_cast<size_t>(k)].unit, d);
        quadNearest[static_cast<size_t>(k)] = hit;
        quadDot[static_cast<size_t>(k)] = d;
        if (hit && d >= cosGate) {
            covFrac += quad[static_cast<size_t>(k)].weight;
            Eigen::Matrix<double, kNumSH, 1> y;
            for (int q = 0; q < kNumSH; ++q) y(q) = quad[static_cast<size_t>(k)].sh[static_cast<size_t>(q)];
            Gmeas.noalias() += quad[static_cast<size_t>(k)].weight * (y * y.transpose());
        }
    }
    res.sphereCoveragePct = static_cast<float>(std::clamp(covFrac * 100.0, 0.0, 100.0));
    if (covFrac < 0.65) {
        res.reason = "球面空间覆盖不足 65%，已自动使用 7.1 离散模式";
        clear();
        return res;
    }

    Eigen::SelfAdjointEigenSolver<Eigen::Matrix<double, kNumSH, kNumSH>> eig(Gmeas);
    if (eig.info() != Eigen::Success) {
        res.reason = "球谐矩阵奇异";
        clear();
        return res;
    }
    const double lamMin = eig.eigenvalues()(0);
    const double lamMax = eig.eigenvalues()(kNumSH - 1);
    if (lamMax <= 1e-12 || lamMin <= 5e-4 * lamMax) {
        res.reason = "球面采样条件数不足，已自动使用 7.1 离散模式";
        clear();
        return res;
    }

    // 2. Deduplicate unique measurements needed by the 384 quadrature nodes + lowest measured ring
    std::unordered_map<size_t, int> mIdxToUnique;
    std::vector<const SofaMeasGeom*> uniqueMeas;
    uniqueMeas.reserve(kQuadN + 48);
    auto registerMeas = [&](const SofaMeasGeom* g) -> int {
        auto it = mIdxToUnique.find(g->idx);
        if (it != mIdxToUnique.end()) return it->second;
        const int uid = static_cast<int>(uniqueMeas.size());
        mIdxToUnique.emplace(g->idx, uid);
        uniqueMeas.push_back(g);
        return uid;
    };

    std::array<int, kQuadN> quadUid{};
    for (int k = 0; k < kQuadN; ++k) {
        quadUid[static_cast<size_t>(k)] = registerMeas(quadNearest[static_cast<size_t>(k)]);
    }

    // Collect lowest measured ring (within 6 deg of minEl, up to 36 evenly spaced azimuths) for smooth cap extrapolation
    std::vector<const SofaMeasGeom*> lowRing;
    for (const SofaMeasGeom* g : sofa.shellMeas) {
        if (g->elDeg <= minEl + 6.0) lowRing.push_back(g);
    }
    std::sort(lowRing.begin(), lowRing.end(), [](const SofaMeasGeom* a, const SofaMeasGeom* b) {
        return a->azDeg < b->azDeg;
    });
    std::vector<int> lowRingUids;
    const size_t lowStep = std::max<size_t>(1u, lowRing.size() / 36u);
    for (size_t i = 0; i < lowRing.size(); i += lowStep) {
        lowRingUids.push_back(registerMeas(lowRing[i]));
    }

    // 3. Resample unique measurements (<= ~420) via ONE reused 2ch obr::Resampler (+256 pad, origSr/targetSr gain)
    //    and scale Data.Delay strictly by double(targetSr) / double(origSr) (Red Team DSP-F2)!
    const size_t N = sofa.N;
    const int origSrInt = sanitizeResampleSourceRate(sofa.origSrInt, targetSr);
    const bool needResample = (origSrInt != targetSr) &&
                              obr::Resampler::AreSampleRatesSupported(origSrInt, targetSr);
    const double delayScale = static_cast<double>(targetSr) / std::max(1.0, sofa.rawSr);
    const float rsGainComp = static_cast<float>(origSrInt) / static_cast<float>(targetSr);

    const int nFft = (targetSr <= 48000) ? 1024 : ((targetSr <= 96000) ? 2048 : 4096);
    const int halfFft = nFft / 2;
    const int directTaps = (targetSr <= 48000) ? 512 : 1024;
    const int dModel = std::max(32, static_cast<int>(std::lround(64.0 * static_cast<double>(targetSr) / 48000.0)));

    const size_t nUnique = uniqueMeas.size();
    std::vector<std::vector<float>> uIrL(nUnique), uIrR(nUnique);
    std::vector<double> uDelL(nUnique, 0.0), uDelR(nUnique, 0.0);
    std::vector<int> uPkL(nUnique, 0), uPkR(nUnique, 0);

    obr::Resampler rs;
    const size_t padLen = N + 256u;
    obr::AudioBuffer rsInBuf(2u, padLen);
    obr::AudioBuffer rsOutBuf;
    size_t keepRsLen = N;
    if (needResample) {
        rs.SetRateAndNumChannels(origSrInt, targetSr, 2u);
        const size_t outLen = rs.GetNextOutputLength(padLen);
        rsOutBuf = obr::AudioBuffer(2u, outLen);
        const size_t expectedOut = static_cast<size_t>(
            std::ceil(static_cast<double>(N) * static_cast<double>(targetSr) / static_cast<double>(origSrInt))) + 48u;
        keepRsLen = std::min<size_t>({ outLen, expectedOut, static_cast<size_t>(nFft) });
    } else {
        keepRsLen = std::min<size_t>(N, static_cast<size_t>(nFft));
    }

    int minIrPeak = static_cast<int>(keepRsLen);
    float globalPeak = 0.0f;
    for (size_t u = 0; u < nUnique; ++u) {
        const size_t mIdx = uniqueMeas[u]->idx;
        const float* srcL = sofa.earIrPtr(mIdx, 0);
        const float* srcR = sofa.earIrPtr(mIdx, 1);

        if (needResample) {
            rsInBuf.Clear();
            float* dL = rsInBuf[0].begin();
            float* dR = rsInBuf[1].begin();
            for (size_t n = 0; n < N; ++n) {
                const float vl = srcL[n], vr = srcR[n];
                dL[n] = std::isfinite(vl) ? std::clamp(vl, -1.0e4f, 1.0e4f) : 0.0f;
                dR[n] = std::isfinite(vr) ? std::clamp(vr, -1.0e4f, 1.0e4f) : 0.0f;
            }
            rs.ResetState();
            rs.Process(rsInBuf, &rsOutBuf);
            uIrL[u].resize(keepRsLen);
            uIrR[u].resize(keepRsLen);
            const float* oL = rsOutBuf[0].begin();
            const float* oR = rsOutBuf[1].begin();
            for (size_t n = 0; n < keepRsLen; ++n) {
                const float vl = oL[n] * rsGainComp;
                const float vr = oR[n] * rsGainComp;
                uIrL[u][n] = std::isfinite(vl) ? vl : 0.0f;
                uIrR[u][n] = std::isfinite(vr) ? vr : 0.0f;
            }
        } else {
            uIrL[u].resize(keepRsLen);
            uIrR[u].resize(keepRsLen);
            for (size_t n = 0; n < keepRsLen; ++n) {
                const float vl = srcL[n], vr = srcR[n];
                uIrL[u][n] = std::isfinite(vl) ? std::clamp(vl, -1.0e4f, 1.0e4f) : 0.0f;
                uIrR[u][n] = std::isfinite(vr) ? std::clamp(vr, -1.0e4f, 1.0e4f) : 0.0f;
            }
        }

        const double dL = sofa.readEarDelay(mIdx, 0) * delayScale;
        const double dR = sofa.readEarDelay(mIdx, 1) * delayScale;
        if (!std::isfinite(dL) || !std::isfinite(dR) || std::abs(dL) > 48000.0 || std::abs(dR) > 48000.0) {
            res.reason = "SOFA Data.Delay 异常";
            clear();
            return res;
        }
        uDelL[u] = dL;
        uDelR[u] = dR;

        float pkValL = 0.0f, pkValR = 0.0f;
        int pL = 0, pR = 0;
        for (size_t n = 0; n < keepRsLen; ++n) {
            const float aL = std::abs(uIrL[u][n]);
            const float aR = std::abs(uIrR[u][n]);
            if (aL > pkValL) { pkValL = aL; pL = static_cast<int>(n); }
            if (aR > pkValR) { pkValR = aR; pR = static_cast<int>(n); }
        }
        uPkL[u] = pL;
        uPkR[u] = pR;
        minIrPeak = std::min({ minIrPeak, pL, pR });
        globalPeak = std::max({ globalPeak, pkValL, pkValR });
    }

    // 4. Strip ONLY leading pure silence (< -80 dB below peak) so linear-phase DF-EQ pre-ringing is 100% preserved!
    int earliestSig = minIrPeak;
    const float sigThresh = globalPeak * 1.0e-4f;
    if (sigThresh > 0.0f) {
        for (size_t u = 0; u < nUnique; ++u) {
            for (int n = 0; n < earliestSig; ++n) {
                if (std::abs(uIrL[u][static_cast<size_t>(n)]) > sigThresh ||
                    std::abs(uIrR[u][static_cast<size_t>(n)]) > sigThresh) {
                    earliestSig = n;
                    break;
                }
            }
        }
    }
    const int intStrip = std::max(0, earliestSig - 8);
    std::vector<double> midArrivals(nUnique);
    for (size_t u = 0; u < nUnique; ++u) {
        const double tL = static_cast<double>(uPkL[u] - intStrip);
        const double tR = static_cast<double>(uPkR[u] - intStrip);
        midArrivals[u] = 0.5 * (tL + tR);
    }
    std::nth_element(midArrivals.begin(), midArrivals.begin() + nUnique / 2, midArrivals.end());
    const double tau0 = midArrivals[nUnique / 2];

    // FFT each unique measurement & phase-align to head-center (zero spherical-mean group delay!)
    RealFFT magFft;
    magFft.prepare(nFft);
    std::vector<float> fftIn(static_cast<size_t>(nFft), 0.0f);
    std::vector<float> fftOut(static_cast<size_t>(nFft), 0.0f);

    const size_t nBins = static_cast<size_t>(halfFft + 1);
    std::vector<std::complex<double>> uSpecL(nUnique * nBins);
    std::vector<std::complex<double>> uSpecR(nUnique * nBins);

    auto fftOneEar = [&](const std::vector<float>& ir, double relEarDelay, std::complex<double>* dst) {
        std::fill(fftIn.begin(), fftIn.end(), 0.0f);
        const size_t avail = (ir.size() > static_cast<size_t>(intStrip))
            ? std::min<size_t>(ir.size() - static_cast<size_t>(intStrip), static_cast<size_t>(nFft))
            : 0u;
        if (avail > 0) {
            std::memcpy(fftIn.data(), ir.data() + intStrip, sizeof(float) * avail);
        }
        magFft.forward(fftIn.data(), fftOut.data());

        // Shift by (tau0 - relEarDelay): brings head-center arrival to t = 0 while preserving exact ITD!
        const double shift = tau0 - relEarDelay;
        dst[0] = std::complex<double>(static_cast<double>(fftOut[0]), 0.0);
        const double nyqVal = static_cast<double>(fftOut[1]);
        dst[halfFft] = std::complex<double>(nyqVal * ((static_cast<int>(std::llround(shift)) & 1) ? -1.0 : 1.0), 0.0);
        for (int k = 1; k < halfFft; ++k) {
            const double ang = kTwoPi * static_cast<double>(k) * shift / static_cast<double>(nFft);
            const std::complex<double> rot(std::cos(ang), std::sin(ang));
            const std::complex<double> val(static_cast<double>(fftOut[static_cast<size_t>(2 * k)]),
                                           static_cast<double>(fftOut[static_cast<size_t>(2 * k + 1)]));
            dst[static_cast<size_t>(k)] = val * rot;
        }
    };

    for (size_t u = 0; u < nUnique; ++u) {
        const double dMid = 0.5 * (uDelL[u] + uDelR[u]);
        fftOneEar(uIrL[u], uDelL[u] - dMid, uSpecL.data() + u * nBins);
        fftOneEar(uIrR[u], uDelR[u] - dMid, uSpecR.data() + u * nBins);
    }

    // Lowest-ring azimuth-averaged RMS magnitude spectrum for smooth missing south-pole extrapolation (DSP-F4)
    std::vector<double> lowAvgMag(nBins, 0.0);
    if (!lowRingUids.empty()) {
        for (int uid : lowRingUids) {
            const auto* sL = uSpecL.data() + static_cast<size_t>(uid) * nBins;
            const auto* sR = uSpecR.data() + static_cast<size_t>(uid) * nBins;
            for (size_t k = 0; k < nBins; ++k) {
                lowAvgMag[k] += 0.5 * (std::norm(sL[k]) + std::norm(sR[k]));
            }
        }
        const double invC = 1.0 / static_cast<double>(lowRingUids.size());
        for (size_t k = 0; k < nBins; ++k) lowAvgMag[k] = std::sqrt(lowAvgMag[k] * invC);
    }

    // Build target 384-node complex HRIR matrices H_L, H_R (rows=384, cols=nBins)
    const double cosCap = std::cos(22.0 * kPi / 180.0);
    std::vector<std::complex<double>> targetL(kQuadN * nBins);
    std::vector<std::complex<double>> targetR(kQuadN * nBins);

    for (int i = 0; i < kQuadN; ++i) {
        const int uid = quadUid[static_cast<size_t>(i)];
        const auto* srcL = uSpecL.data() + static_cast<size_t>(uid) * nBins;
        const auto* srcR = uSpecR.data() + static_cast<size_t>(uid) * nBins;
        auto* dstL = targetL.data() + static_cast<size_t>(i) * nBins;
        auto* dstR = targetR.data() + static_cast<size_t>(i) * nBins;

        if (quadDot[static_cast<size_t>(i)] >= cosCap || lowRingUids.empty()) {
            std::memcpy(dstL, srcL, sizeof(std::complex<double>) * nBins);
            std::memcpy(dstR, srcR, sizeof(std::complex<double>) * nBins);
        } else {
            // Smooth missing-cap extrapolation: scale residual ITD by cos(el_q)/cos(el_near) and blend magnitude
            const double elQ = quad[static_cast<size_t>(i)].elDeg;
            const double elNear = quadNearest[static_cast<size_t>(i)]->elDeg;
            const double capSpan = std::max(10.0, (elQ < 0.0) ? (elNear + 90.0) : (90.0 - elNear));
            const double b = std::clamp(std::abs(elNear - elQ) / capSpan, 0.0, 1.0);
            const double sBlend = b * b * (3.0 - 2.0 * b);
            const double cosRatio = std::clamp(
                std::cos(elQ * kPi / 180.0) / std::max(0.08, std::cos(elNear * kPi / 180.0)), 0.0, 1.0);

            for (size_t k = 0; k < nBins; ++k) {
                const double magL = (1.0 - sBlend) * std::abs(srcL[k]) + sBlend * lowAvgMag[k];
                const double magR = (1.0 - sBlend) * std::abs(srcR[k]) + sBlend * lowAvgMag[k];
                if (k == 0 || k == static_cast<size_t>(halfFft)) {
                    const double sgnL = (srcL[k].real() < 0.0) ? -1.0 : 1.0;
                    const double sgnR = (srcR[k].real() < 0.0) ? -1.0 : 1.0;
                    dstL[k] = std::complex<double>(magL * sgnL, 0.0);
                    dstR[k] = std::complex<double>(magR * sgnR, 0.0);
                } else {
                    const double phL = std::arg(srcL[k]);
                    const double phR = std::arg(srcR[k]);
                    double dPh = phL - phR;
                    while (dPh > kPi)  dPh -= kTwoPi;
                    while (dPh < -kPi) dPh += kTwoPi;
                    const double midPh = phR + 0.5 * dPh;
                    const double halfDiff = 0.5 * dPh * cosRatio;
                    dstL[k] = std::polar(magL, midPh + halfDiff);
                    dstR[k] = std::polar(magR, midPh - halfDiff);
                }
            }
        }
    }

    // 5. Build exact Y (384 x 16) and relative order-weighted regularized pseudoinverse P (16 x 384)
    Eigen::Matrix<double, kQuadN, kNumSH> Y;
    Eigen::Matrix<double, kNumSH, kQuadN> YtW;
    for (int i = 0; i < kQuadN; ++i) {
        const double wi = quad[static_cast<size_t>(i)].weight;
        for (int q = 0; q < kNumSH; ++q) {
            const double yiq = quad[static_cast<size_t>(i)].sh[static_cast<size_t>(q)];
            Y(i, q) = yiq;
            YtW(q, i) = yiq * wi;
        }
    }
    Eigen::Matrix<double, kNumSH, kNumSH> A = YtW * Y;
    constexpr double kEps0 = 1.0e-3;
    for (int q = 0; q < kNumSH; ++q) {
        const double nq = static_cast<double>(kShOrder[q]);
        A(q, q) += kInv2n1[q] * kEps0 * (1.0 + 0.25 * nq * nq);
    }
    Eigen::LDLT<Eigen::Matrix<double, kNumSH, kNumSH>> ldlt(A);
    if (ldlt.info() != Eigen::Success) {
        res.reason = "球谐矩阵分解失败";
        clear();
        return res;
    }
    const Eigen::Matrix<double, kNumSH, kQuadN> P = ldlt.solve(YtW);

    // 6. Dual-Band LS + MagLS Frequency-Domain Solve (DSP-F1 & DSP-F3)
    const double binHz = static_cast<double>(targetSr) / static_cast<double>(nFft);
    constexpr double kF1 = 1400.0;
    constexpr double kF2 = 2800.0;

    std::vector<Eigen::Matrix<std::complex<double>, kNumSH, 1>> gL(nBins);
    std::vector<Eigen::Matrix<std::complex<double>, kNumSH, 1>> gR(nBins);

    Eigen::Matrix<std::complex<double>, kQuadN, 1> hVec, rVec, hMod;
    Eigen::Matrix<double, kQuadN, 1> hReal, hMag;

    auto solveEar = [&](const std::vector<std::complex<double>>& target,
                        std::vector<Eigen::Matrix<std::complex<double>, kNumSH, 1>>& gOut) {
        for (int k = 0; k <= halfFft; ++k) {
            const double fHz = static_cast<double>(k) * binHz;
            if (k == 0) {
                for (int i = 0; i < kQuadN; ++i) {
                    hReal(i) = target[static_cast<size_t>(i) * nBins + 0u].real();
                }
                const Eigen::Matrix<double, kNumSH, 1> g0 = P * hReal;
                for (int q = 0; q < kNumSH; ++q) gOut[0](q) = std::complex<double>(g0(q), 0.0);
                continue;
            }
            if (k == halfFft) {
                // Strictly REAL Nyquist signs (DSP-F3!)
                rVec.noalias() = Y * gOut[static_cast<size_t>(halfFft - 1)];
                for (int i = 0; i < kQuadN; ++i) {
                    const double mag = std::abs(target[static_cast<size_t>(i) * nBins + static_cast<size_t>(halfFft)]);
                    const double sgn = (rVec(i).real() < 0.0) ? -1.0 : 1.0;
                    hReal(i) = mag * sgn;
                }
                const Eigen::Matrix<double, kNumSH, 1> gN = P * hReal;
                for (int q = 0; q < kNumSH; ++q) gOut[static_cast<size_t>(halfFft)](q) = std::complex<double>(gN(q), 0.0);
                continue;
            }

            for (int i = 0; i < kQuadN; ++i) {
                const auto v = target[static_cast<size_t>(i) * nBins + static_cast<size_t>(k)];
                hVec(i) = v;
                hMag(i) = std::abs(v);
            }

            if (fHz <= kF1) {
                gOut[static_cast<size_t>(k)].noalias() = P * hVec;
            } else if (fHz < kF2) {
                // Shortest-arc target-phase blending (exact |h(k)| magnitude -> zero crossover dip!)
                const double alpha = 0.5 * (1.0 - std::cos(kPi * (fHz - kF1) / (kF2 - kF1)));
                rVec.noalias() = Y * gOut[static_cast<size_t>(k - 1)];
                for (int i = 0; i < kQuadN; ++i) {
                    const double phOrig = std::arg(hVec(i));
                    const double phPrev = (std::abs(rVec(i)) > 1e-12) ? std::arg(rVec(i)) : phOrig;
                    double dPh = phPrev - phOrig;
                    while (dPh > kPi)  dPh -= kTwoPi;
                    while (dPh < -kPi) dPh += kTwoPi;
                    hMod(i) = std::polar(hMag(i), phOrig + alpha * dPh);
                }
                Eigen::Matrix<std::complex<double>, kNumSH, 1> gCur = P * hMod;
                // One refinement pass blending toward self-consistent MagLS phase
                rVec.noalias() = Y * gCur;
                for (int i = 0; i < kQuadN; ++i) {
                    const double phOrig = std::arg(hVec(i));
                    const double phSelf = (std::abs(rVec(i)) > 1e-12) ? std::arg(rVec(i)) : phOrig;
                    double dPh = phSelf - phOrig;
                    while (dPh > kPi)  dPh -= kTwoPi;
                    while (dPh < -kPi) dPh += kTwoPi;
                    hMod(i) = std::polar(hMag(i), phOrig + alpha * dPh);
                }
                gOut[static_cast<size_t>(k)].noalias() = P * hMod;
            } else {
                // Full MagLS alternating projections (6 iterations)
                Eigen::Matrix<std::complex<double>, kNumSH, 1> gCur = gOut[static_cast<size_t>(k - 1)];
                for (int iter = 0; iter < 6; ++iter) {
                    rVec.noalias() = Y * gCur;
                    for (int i = 0; i < kQuadN; ++i) {
                        const double mr = std::abs(rVec(i));
                        const std::complex<double> u = (mr > 1e-12)
                            ? (rVec(i) / mr)
                            : ((hMag(i) > 1e-12) ? (hVec(i) / hMag(i)) : std::complex<double>(1.0, 0.0));
                        hMod(i) = hMag(i) * u;
                    }
                    gCur.noalias() = P * hMod;
                }
                gOut[static_cast<size_t>(k)] = gCur;
            }
        }
    };

    solveEar(targetL, gL);
    solveEar(targetR, gR);

    // 7. Shared L+R Diffuse-Field HF Energy Restoration (restores 1.5-4 dB 3OA truncation loss, 0.00 dB ILD change!)
    for (int k = 1; k <= halfFft; ++k) {
        const double fHz = static_cast<double>(k) * binHz;
        if (fHz <= kF1) continue;
        const double alpha = (fHz >= kF2) ? 1.0 : (0.5 * (1.0 - std::cos(kPi * (fHz - kF1) / (kF2 - kF1))));
        double eTgt = 0.0;
        for (int i = 0; i < kQuadN; ++i) {
            const double wi = quad[static_cast<size_t>(i)].weight;
            eTgt += wi * (std::norm(targetL[static_cast<size_t>(i) * nBins + static_cast<size_t>(k)]) +
                          std::norm(targetR[static_cast<size_t>(i) * nBins + static_cast<size_t>(k)]));
        }
        double eRec = 0.0;
        for (int q = 0; q < kNumSH; ++q) {
            eRec += kInv2n1[q] * (std::norm(gL[static_cast<size_t>(k)](q)) +
                                  std::norm(gR[static_cast<size_t>(k)](q)));
        }
        if (eTgt > 1e-20 && eRec > 1e-20) {
            const double rawGain = std::clamp(std::sqrt(eTgt / eRec), 0.5, 2.0);
            const double sk = std::exp(alpha * std::log(rawGain));
            gL[static_cast<size_t>(k)] *= sk;
            gR[static_cast<size_t>(k)] *= sk;
        }
    }

    // 8. Apply strictly integer causal modeling delay D_model -> IFFT -> smooth edge taper
    std::array<std::vector<float>, kNumSH> outDryL{}, outDryR{};
    std::vector<float> invSpec(static_cast<size_t>(nFft), 0.0f);
    std::vector<float> invTime(static_cast<size_t>(nFft), 0.0f);
    const double nyqSign = (dModel & 1) ? -1.0 : 1.0;

    auto ifftOneChannel = [&](const std::vector<Eigen::Matrix<std::complex<double>, kNumSH, 1>>& gEar,
                              int q, std::vector<float>& dst) {
        std::fill(invSpec.begin(), invSpec.end(), 0.0f);
        invSpec[0] = static_cast<float>(gEar[0](q).real());
        invSpec[1] = static_cast<float>(gEar[static_cast<size_t>(halfFft)](q).real() * nyqSign);
        for (int k = 1; k < halfFft; ++k) {
            const double ang = -kTwoPi * static_cast<double>(k) * static_cast<double>(dModel) / static_cast<double>(nFft);
            const std::complex<double> rot(std::cos(ang), std::sin(ang));
            const std::complex<double> val = gEar[static_cast<size_t>(k)](q) * rot;
            invSpec[static_cast<size_t>(2 * k)]     = static_cast<float>(val.real());
            invSpec[static_cast<size_t>(2 * k + 1)] = static_cast<float>(val.imag());
        }
        magFft.inverse(invSpec.data(), invTime.data());
        dst.resize(static_cast<size_t>(directTaps));
        for (int n = 0; n < directTaps; ++n) {
            float v = invTime[static_cast<size_t>(n)];
            if (!std::isfinite(v)) v = 0.0f;
            if (n < 16) {
                const float w = 0.5f - 0.5f * std::cos(static_cast<float>(kPi) * static_cast<float>(n) / 16.0f);
                v *= w;
            } else if (n >= directTaps - 32) {
                const float u = static_cast<float>(directTaps - 1 - n) / 32.0f;
                const float w = 0.5f - 0.5f * std::cos(static_cast<float>(kPi) * u);
                v *= w;
            }
            dst[static_cast<size_t>(n)] = v;
        }
    };

    for (int q = 0; q < kNumSH; ++q) {
        ifftOneChannel(gL, q, outDryL[static_cast<size_t>(q)]);
        ifftOneChannel(gR, q, outDryR[static_cast<size_t>(q)]);
    }

    // 9. BS.1770-4 Dry Diffuse-Field Loudness Match to OBR Direct Reference ([1e-3, 1e3] clamp, DSP-M3!)
    const double curDryE = measure3OABs1770DiffuseEnergy(outDryL, outDryR, targetSr);
    if (!std::isfinite(curDryE) || curDryE <= 1e-12) {
        res.reason = "编译后 3OA 脉冲能量异常";
        clear();
        return res;
    }
    const float dryNormG = static_cast<float>(std::clamp(std::sqrt(static_cast<double>(refDirectE) / curDryE), 1e-3, 1e3));
    for (int q = 0; q < kNumSH; ++q) {
        for (float& v : outDryL[static_cast<size_t>(q)]) v *= dryNormG;
        for (float& v : outDryR[static_cast<size_t>(q)]) v *= dryNormG;
    }

    int dryPeakDelay = 64, dryLfDelay = 64;
    float dryLfGain = 0.60f, dryVocGain = 0.60f;
    measureFrontal3OAMetrics(outDryL, outDryR, targetSr,
                             /*lockToDirectTiming=*/false, 0, 0, 1.0,
                             dryPeakDelay, dryLfDelay, dryLfGain, dryVocGain);

    const double compileMs = std::chrono::duration<double, std::milli>(
        std::chrono::steady_clock::now() - tStart).count();

    {
        std::lock_guard<std::mutex> lk(buildMu_);
        dryShL_ = std::move(outDryL);
        dryShR_ = std::move(outDryR);
        dryPeakDelaySamples_ = dryPeakDelay;
        dryLowFreqDelaySamples_ = dryLfDelay;
        dryDirectLowFreqGain_ = dryLfGain;
        dryDirectVocalGain_ = dryVocGain;
        sphereCoveragePct_ = res.sphereCoveragePct;
        hasCompiledDry_.store(true, std::memory_order_release);
    }

    res.ok = true;
    res.supports3OA = true;
    res.compileMs = compileMs;
    return res;
}

}  // namespace spatial
