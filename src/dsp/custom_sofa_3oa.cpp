#include "dsp/custom_sofa_3oa.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <complex>
#include <cstdlib>
#include <cstring>
#include <numeric>
#include <unordered_map>

#include <Eigen/Cholesky>
#include <Eigen/Core>
#include <Eigen/Eigenvalues>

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

// Compute exact 16x16 O(3) spherical-harmonic transformation matrix M_R for any 3x3 orthogonal
// reflection/rotation matrix R: y(R * u) = M_R * y(u), exact to <1e-14 via Gauss-Legendre 384 quadrature!
Eigen::Matrix<double, kNumSH, kNumSH> buildShO3Matrix(const Eigen::Matrix3d& R) {
    const auto& quad = getSphereQuadrature();
    Eigen::Matrix<double, kNumSH, kNumSH> M = Eigen::Matrix<double, kNumSH, kNumSH>::Zero();
    for (const auto& q : quad) {
        const Eigen::Vector3d u(q.unit[0], q.unit[1], q.unit[2]);
        const Eigen::Vector3d ru = R * u;
        const double azR = std::atan2(ru.y(), ru.x());
        const double elR = std::asin(std::clamp(ru.z(), -1.0, 1.0));
        double shR[kNumSH]{};
        computeFullSH3Double(azR, elR, shR);
        for (int p = 0; p < kNumSH; ++p) {
            const double scaleP = static_cast<double>(2 * kShOrder[p] + 1) * q.weight * shR[p];
            for (int c = 0; c < kNumSH; ++c) {
                M(p, c) += scaleP * q.sh[static_cast<size_t>(c)];
            }
        }
    }
    return M;
}

// Simple 1-pole / 2nd-order LPF for frequency-dependent decay trimming
struct SimpleBiquad {
    double b0 = 1.0, b1 = 0.0, b2 = 0.0, a1 = 0.0, a2 = 0.0;
    double z1 = 0.0, z2 = 0.0;
    void setLowPass(double sr, double fc, double q = 0.7071) noexcept {
        const double w0 = kTwoPi * std::clamp(fc, 20.0, sr * 0.45) / sr;
        const double cw = std::cos(w0), sw = std::sin(w0);
        const double alpha = sw / (2.0 * std::max(q, 0.1));
        const double a0 = 1.0 + alpha;
        b0 = (1.0 - cw) * 0.5 / a0;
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

inline uint32_t xorshift32(uint32_t& state) noexcept {
    uint32_t x = state;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    state = x;
    return x;
}

// 24 uniform directions on S^2 (deterministic Fibonacci 24) for isotropic offline binaural late tail!
const std::array<std::array<double, kNumSH>, 24>& getIso24SH() {
    static const std::array<std::array<double, kNumSH>, 24> sh24 = []() {
        std::array<std::array<double, kNumSH>, 24> out{};
        const double golden = kPi * (3.0 - std::sqrt(5.0));
        for (int j = 0; j < 24; ++j) {
            const double z = 1.0 - (2.0 * (static_cast<double>(j) + 0.5)) / 24.0;
            const double el = std::asin(std::clamp(z, -1.0, 1.0));
            const double az = std::remainder(golden * static_cast<double>(j), kTwoPi);
            computeFullSH3Double(az, el, out[static_cast<size_t>(j)].data());
        }
        return out;
    }();
    return sh24;
}

}  // namespace

// =============================================================================
// AlignedBuf (16-byte SIMD aligned for PFFFT)
// =============================================================================
void CustomSofa3OADecoder::AlignedBuf::allocate(size_t n) {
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

void CustomSofa3OADecoder::AlignedBuf::zero() noexcept {
    if (ptr && count > 0) std::memset(ptr, 0, count * sizeof(float));
}

void CustomSofa3OADecoder::AlignedBuf::reset() noexcept {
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
// Prepare & Lazy One-Time 4-Slot Pool Allocation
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
    rtFadeTotal_ = std::max(kBlockSize, static_cast<int>(std::lround(static_cast<double>(sampleRate_) * 0.010)));
    buildFft_.prepare(kFftSize);
    prepared_ = true;

    if (srChanged) {
        // Red Team DSP-M3: invalidate dry 3OA kernels compiled at a different sample rate
        hasCustom3OAReady_.store(false, std::memory_order_release);
        hasCompiledDry_.store(false, std::memory_order_release);
        for (int q = 0; q < kNumSH; ++q) {
            dryShL_[static_cast<size_t>(q)].clear();
            dryShR_[static_cast<size_t>(q)].clear();
        }
    }
}

void CustomSofa3OADecoder::ensurePoolAllocatedLocked() {
    if (poolAllocated_) return;
    rtFft_.prepare(kFftSize);
    for (int k = 0; k < kNumSlots; ++k) {
        slots_[static_cast<size_t>(k)] = std::make_unique<KernelSlot>();
        auto& sl = *slots_[static_cast<size_t>(k)];
        for (int q = 0; q < kNumSH; ++q) {
            sl.roomSpecL[static_cast<size_t>(q)].allocate(static_cast<size_t>(kMaxRoomParts) * kFftSize);
            sl.roomSpecR[static_cast<size_t>(q)].allocate(static_cast<size_t>(kMaxRoomParts) * kFftSize);
            sl.directSpecL[static_cast<size_t>(q)].allocate(static_cast<size_t>(kMaxDirectParts) * kFftSize);
            sl.directSpecR[static_cast<size_t>(q)].allocate(static_cast<size_t>(kMaxDirectParts) * kFftSize);
        }
    }
    for (int q = 0; q < kNumSH; ++q) {
        roomFdl_[static_cast<size_t>(q)].allocate(static_cast<size_t>(kMaxRoomParts) * kFftSize);
        dirFdl_[static_cast<size_t>(q)].allocate(static_cast<size_t>(kMaxDirectParts) * kFftSize);
        roomPrevIn_[static_cast<size_t>(q)].fill(0.0f);
        dirPrevIn_[static_cast<size_t>(q)].fill(0.0f);
    }
    rtTimeBuf_.allocate(kFftSize);
    rtAccL_.allocate(kFftSize);
    rtAccR_.allocate(kFftSize);
    rtPrevAccL_.allocate(kFftSize);
    rtPrevAccR_.allocate(kFftSize);
    rtOutL_.allocate(kFftSize);
    rtOutR_.allocate(kFftSize);
    rtPrevOutL_.allocate(kFftSize);
    rtPrevOutR_.allocate(kFftSize);
    poolAllocated_ = true;
}

void CustomSofa3OADecoder::clear() {
    hasCustom3OAReady_.store(false, std::memory_order_release);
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
    snap->peakDelaySamples = dryBaseMetrics_.peakDelaySamples;
    snap->lowFreqDelaySamples = dryBaseMetrics_.lowFreqDelaySamples;
    snap->directLowFreqGain = dryBaseMetrics_.directLowFreqGain;
    snap->directVocalGain = dryBaseMetrics_.directVocalGain;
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

    CustomSofa3OAMetrics baseM{};
    baseM.sampleRate = targetSr;
    baseM.builtRoom = RoomProfile::Direct;
    baseM.directActiveTaps = directTaps;
    baseM.roomActiveTaps = directTaps;
    baseM.sphereCoveragePct = res.sphereCoveragePct;
    measureFrontal3OAMetrics(outDryL, outDryR, targetSr,
                             /*lockToDirectTiming=*/false, 0, 0, 1.0,
                             baseM.peakDelaySamples, baseM.lowFreqDelaySamples,
                             baseM.directLowFreqGain, baseM.directVocalGain);
    baseM.frontalLowFreqGain = baseM.directLowFreqGain;
    baseM.frontalVocalGain = baseM.directVocalGain;

    const double compileMs = std::chrono::duration<double, std::milli>(
        std::chrono::steady_clock::now() - tStart).count();
    baseM.compileMs = compileMs;

    {
        std::lock_guard<std::mutex> lk(buildMu_);
        dryShL_ = std::move(outDryL);
        dryShR_ = std::move(outDryR);
        dryBaseMetrics_ = baseM;
        sphereCoveragePct_ = res.sphereCoveragePct;
        lastCompileMs_ = compileMs;
        hasCompiledDry_.store(true, std::memory_order_release);
    }

    res.ok = true;
    res.supports3OA = true;
    res.compileMs = compileMs;
    return res;
}

// =============================================================================
// Offline 3OA Spherical-Harmonic Room Builder (Mirror+Rotation ER + Iso-24 Velvet Tail)
// =============================================================================
bool CustomSofa3OADecoder::buildAndPublishSlot(RoomProfile room, float decayPct, bool earlyRefOn,
                                               CustomSofa3OAMetrics* outMetrics,
                                               VirtualRoom virtualRoom,
                                               float listeningDistanceM) {
    if (!prepared_ || !hasCompiledDry_.load(std::memory_order_acquire)) return false;
    std::lock_guard<std::mutex> lk(buildMu_);
    if (dryShL_[0].empty()) return false;

    ensurePoolAllocatedLocked();

    const int fs = sampleRate_;
    const double fsD = static_cast<double>(fs);
    const int dryLen = static_cast<int>(dryShL_[0].size());
    const int maxRoomTaps = kMaxRoomParts * kBlockSize;

    std::array<std::vector<float>, kNumSH> roomL = dryShL_;
    std::array<std::vector<float>, kNumSH> roomR = dryShR_;

    const bool wantRoom = (room != RoomProfile::Direct) || earlyRefOn;
    const int tDirect = std::clamp(dryBaseMetrics_.peakDelaySamples, 0, dryLen - 1);

    if (wantRoom) {
        const bool isCinema = (virtualRoom == VirtualRoom::CinemaHall);
        const bool isConcert = (virtualRoom == VirtualRoom::ConcertHall);
        const float r0 = virtualRoomDefaultDistanceM(virtualRoom);
        const float safeDist = clampListeningDistanceM(virtualRoom, listeningDistanceM);
        const float distMul = safeDist / r0;
        const bool isHall = (room == RoomProfile::Reverberant);
        const bool isAmb  = (room == RoomProfile::Ambient);
        const double availSec = static_cast<double>(maxRoomTaps) / fsD;
        const float rawDelayMul = isConcert ? 2.25f : (isCinema ? 1.90f : 1.0f);
        const float delayMul = std::min(rawDelayMul, static_cast<float>((0.65 * availSec) / 0.0356));
        const double tailSec = isConcert
            ? (isHall ? 0.680 : (isAmb ? 0.560 : 0.220))
            : (isCinema
                ? (isHall ? 0.520 : (isAmb ? 0.440 : 0.180))
                : (isHall ? 0.300 : (isAmb ? 0.165 : 0.105)));
        const int tailLen = std::clamp(static_cast<int>(std::round(fsD * tailSec)), dryLen + 256, maxRoomTaps);

        for (int q = 0; q < kNumSH; ++q) {
            roomL[static_cast<size_t>(q)].resize(static_cast<size_t>(tailLen), 0.0f);
            roomR[static_cast<size_t>(q)].resize(static_cast<size_t>(tailLen), 0.0f);
        }

        // 1. 12 3D Shoebox Early Reflections: Exact O(3) Mirror + Yaw/Pitch Rotation (DSP-F6!)
        //    Solves the diagonal mirror bug where frontal 0-deg vocals reflected back onto 0 deg!
        struct ErTap {
            float delayMs;
            float gain;
            int mirrorAxis; // 0=Y-wall (L/R), 1=Z-wall (floor/ceil), 2=X-wall (front/back)
            float yawDeg;
            float pitchDeg;
            float lpfAlpha;
        };
        static constexpr ErTap kErTaps[12] = {
            {  7.4f,  0.145f, 0, +38.0f,   0.0f, 0.44f },
            {  9.2f, -0.135f, 0, -42.0f,   0.0f, 0.41f },
            { 11.6f,  0.120f, 1, +20.0f, +24.0f, 0.38f },
            { 13.8f, -0.115f, 1, -24.0f, -22.0f, 0.36f },
            { 16.3f,  0.105f, 0, +58.0f,   4.0f, 0.33f },
            { 18.7f, -0.100f, 0, -56.0f,  -4.0f, 0.31f },
            { 21.4f,  0.092f, 2, +18.0f,   6.0f, 0.29f },
            { 23.9f, -0.088f, 2, -22.0f,  -6.0f, 0.27f },
            { 26.8f,  0.080f, 1, +34.0f, +18.0f, 0.25f },
            { 29.5f, -0.075f, 0, +72.0f, -10.0f, 0.24f },
            { 32.4f,  0.070f, 2, +44.0f, +12.0f, 0.22f },
            { 35.6f, -0.065f, 2, -46.0f, -14.0f, 0.21f }
        };

        // Precompute the 12 exact 16x16 O(3) SH mirror+rotation matrices once (static cache, ~1.5 ms once per process!)
        static const std::array<Eigen::Matrix<double, kNumSH, kNumSH>, 12> kErMats = []() {
            std::array<Eigen::Matrix<double, kNumSH, kNumSH>, 12> mats{};
            for (int ti = 0; ti < 12; ++ti) {
                const auto& t = kErTaps[ti];
                Eigen::Matrix3d mir = Eigen::Matrix3d::Identity();
                if (t.mirrorAxis == 0)      mir(1, 1) = -1.0; // Y-wall
                else if (t.mirrorAxis == 1) mir(2, 2) = -1.0; // Z-wall
                else                        mir(0, 0) = -1.0; // X-wall

                const double yr = static_cast<double>(t.yawDeg) * (kPi / 180.0);
                const double pr = static_cast<double>(t.pitchDeg) * (kPi / 180.0);
                Eigen::Matrix3d Rz;
                Rz << std::cos(yr), -std::sin(yr), 0.0,
                      std::sin(yr),  std::cos(yr), 0.0,
                      0.0,           0.0,          1.0;
                Eigen::Matrix3d Ry;
                Ry << std::cos(pr), 0.0, std::sin(pr),
                      0.0,          1.0, 0.0,
                     -std::sin(pr), 0.0, std::cos(pr);
                // M^T acts on g_dry so that (M^T g_dry)^T B = g_dry^T (M B)
                mats[static_cast<size_t>(ti)] = buildShO3Matrix(Rz * Ry * mir).transpose();
            }
            return mats;
        }();

        const float erScale = (isHall ? 1.25f : (isAmb ? 0.92f : 0.65f)) * distMul;
        std::array<float, kNumSH> lpL{}, lpR{};
        for (int ti = 0; ti < 12; ++ti) {
            const auto& tap = kErTaps[ti];
            const auto& Mt = kErMats[static_cast<size_t>(ti)];
            const int dSamp = static_cast<int>(std::lround(static_cast<double>(tap.delayMs * delayMul) * 0.001 * fsD));
            const float gTap = tap.gain * erScale;
            const float a = tap.lpfAlpha;
            lpL.fill(0.0f);
            lpR.fill(0.0f);

            const int nEnd = std::min(dryLen, tailLen - dSamp);
            for (int n = 0; n < nEnd; ++n) {
                for (int q = 0; q < kNumSH; ++q) {
                    double rotL = 0.0, rotR = 0.0;
                    for (int p = 0; p < kNumSH; ++p) {
                        const double mqp = Mt(q, p);
                        if (std::abs(mqp) > 1e-12) {
                            rotL += mqp * static_cast<double>(dryShL_[static_cast<size_t>(p)][static_cast<size_t>(n)]);
                            rotR += mqp * static_cast<double>(dryShR_[static_cast<size_t>(p)][static_cast<size_t>(n)]);
                        }
                    }
                    lpL[static_cast<size_t>(q)] += a * (static_cast<float>(rotL) - lpL[static_cast<size_t>(q)]);
                    lpR[static_cast<size_t>(q)] += a * (static_cast<float>(rotR) - lpR[static_cast<size_t>(q)]);
                    roomL[static_cast<size_t>(q)][static_cast<size_t>(dSamp + n)] += gTap * lpL[static_cast<size_t>(q)];
                    roomR[static_cast<size_t>(q)][static_cast<size_t>(dSamp + n)] += gTap * lpR[static_cast<size_t>(q)];
                }
            }
        }

        // 2. 24-Direction Isotropic Binaural Velvet-Noise Late Diffuse Tail (DSP-F5!)
        //    Each input SH channel q scatters into all 24 uniform 3D directions using the user's OWN dry HRIRs,
        //    delivering authentic physical head IACC(f) (~0.05..0.25 HF) even for a mono 0-deg center vocal!
        const auto& iso24SH = getIso24SH();
        const int isoIrLen = std::min(dryLen, std::max(128, static_cast<int>(std::lround(0.006 * fsD))));
        std::array<std::vector<float>, 24> isoL{}, isoR{};
        const float tailLpfA = isHall ? 0.24f : 0.28f;
        for (int j = 0; j < 24; ++j) {
            isoL[static_cast<size_t>(j)].assign(static_cast<size_t>(isoIrLen), 0.0f);
            isoR[static_cast<size_t>(j)].assign(static_cast<size_t>(isoIrLen), 0.0f);
            float fL = 0.0f, fR = 0.0f;
            for (int n = 0; n < isoIrLen; ++n) {
                double sL = 0.0, sR = 0.0;
                for (int p = 0; p < kNumSH; ++p) {
                    const double yp = iso24SH[static_cast<size_t>(j)][static_cast<size_t>(p)];
                    sL += yp * static_cast<double>(dryShL_[static_cast<size_t>(p)][static_cast<size_t>(n)]);
                    sR += yp * static_cast<double>(dryShR_[static_cast<size_t>(p)][static_cast<size_t>(n)]);
                }
                fL += tailLpfA * (static_cast<float>(sL) - fL);
                fR += tailLpfA * (static_cast<float>(sR) - fR);
                isoL[static_cast<size_t>(j)][static_cast<size_t>(n)] = fL;
                isoR[static_cast<size_t>(j)][static_cast<size_t>(n)] = fR;
            }
        }

        const double desiredTailStartSec = isConcert ? 0.042 : (isCinema ? 0.036 : 0.024);
        const int tailStart = std::min(static_cast<int>(std::lround(desiredTailStartSec * fsD)),
                                       std::max(dryLen / 2, static_cast<int>(std::lround(0.35 * static_cast<double>(tailLen)))));
        const int gridStep = std::max(12, static_cast<int>(std::lround(fsD / 1400.0))); // ~1400 pulses/sec
        const double desiredTau = (isHall ? 0.115 : (isAmb ? 0.052 : 0.032)) *
                                  (isConcert ? 2.10 : (isCinema ? 1.65 : 1.0));
        const double maxSafeTau = std::max(0.025, static_cast<double>(std::max(256, tailLen - tailStart)) / (fsD * 4.5));
        const double baseTau = std::min(desiredTau, maxSafeTau);
        const double baseTailGain = (isHall ? 0.095 : (isAmb ? 0.052 : 0.028)) *
                                    (isConcert ? 1.25 : (isCinema ? 1.12 : 1.0)) * static_cast<double>(distMul);
        constexpr double kOrderGain[4] = { 1.0, 0.52, 0.24, 0.11 };
        constexpr double kOrderTauMul[4] = { 1.0, 0.85, 0.72, 0.60 };

        for (int q = 0; q < kNumSH; ++q) {
            const int ord = kShOrder[q];
            const double ordGain = baseTailGain * kOrderGain[ord];
            const double ordTau = baseTau * kOrderTauMul[ord];
            uint32_t rng = 0x51A7E001u ^ (static_cast<uint32_t>(q + 1) * 0x9E3779B9u) ^
                           (static_cast<uint32_t>(room) * 0x85EBCA6Bu) ^
                           (static_cast<uint32_t>(virtualRoom) * 0xC2B2AE35u);

            auto& dstL = roomL[static_cast<size_t>(q)];
            auto& dstR = roomR[static_cast<size_t>(q)];
            for (int pos = tailStart; pos < tailLen - 32; pos += gridStep) {
                const int jitter = static_cast<int>(xorshift32(rng) % static_cast<uint32_t>(gridStep));
                const int pIdx = std::min(tailLen - 1, pos + jitter);
                const int dirJ = static_cast<int>(xorshift32(rng) % 24u);
                const float sign = (xorshift32(rng) & 1u) ? 1.0f : -1.0f;
                const double dtSec = static_cast<double>(pIdx - tailStart) / fsD;
                const double fadeIn = std::min(1.0, dtSec / 0.015);
                const double env = fadeIn * std::exp(-dtSec / ordTau);
                const float amp = static_cast<float>(ordGain * env) * sign;

                const auto& hL = isoL[static_cast<size_t>(dirJ)];
                const auto& hR = isoR[static_cast<size_t>(dirJ)];
                const int nWrite = std::min(isoIrLen, tailLen - pIdx);
                for (int n = 0; n < nWrite; ++n) {
                    dstL[static_cast<size_t>(pIdx + n)] += amp * hL[static_cast<size_t>(n)];
                    dstR[static_cast<size_t>(pIdx + n)] += amp * hR[static_cast<size_t>(n)];
                }
            }

            // Smooth cosine end fade (60 ms Concert / 40 ms Cinema / 20 ms ListeningRoom) preventing gated-reverb chop!
            const double fadeSec = isConcert ? 0.060 : (isCinema ? 0.040 : 0.020);
            const int endFade = std::min(tailLen / 3, static_cast<int>(std::lround(fadeSec * fsD)));
            for (int i = 0; i < endFade; ++i) {
                const float u = static_cast<float>(endFade - 1 - i) / static_cast<float>(std::max(1, endFade));
                const float w = 0.5f - 0.5f * std::cos(static_cast<float>(kPi) * u);
                dstL[static_cast<size_t>(tailLen - endFade + i)] *= w;
                dstR[static_cast<size_t>(tailLen - endFade + i)] *= w;
            }
        }
    }

    // 3. Frequency-Dependent Decay Trimming (matches Discrete71Convolver, protects direct <= tDirect + 4 ms)
    int maxLen = static_cast<int>(roomL[0].size());
    const float dec = std::clamp(std::isfinite(decayPct) ? decayPct : 1.0f, 0.20f, 1.0f);
    const int protectEnd = std::min(maxLen, tDirect + static_cast<int>(std::round(fsD * 0.004)));
    if (wantRoom && dec < 0.995f && maxLen > protectEnd + 64) {
        const int tailSpan = maxLen - protectEnd;
        const int minCompetitiveTail = static_cast<int>(std::round(fsD * 0.036));
        const int targetTail = std::clamp(
            static_cast<int>(std::round(static_cast<double>(tailSpan) * static_cast<double>(dec))),
            std::min(tailSpan, minCompetitiveTail), tailSpan);
        const int newEnd = std::min(maxLen, protectEnd + targetTail);
        const int fadeLen = std::min(std::max(128, static_cast<int>(std::round(fsD * 0.015))),
                                     std::max(1, targetTail / 2));
        const double tauLf = std::max(0.012, (static_cast<double>(targetTail) / fsD) * 0.42);
        const double tauHf = std::max(0.014, (static_cast<double>(targetTail) / fsD) * 0.50);

        auto trimEar = [&](std::array<std::vector<float>, kNumSH>& ear) {
            for (int q = 0; q < kNumSH; ++q) {
                auto& ch = ear[static_cast<size_t>(q)];
                SimpleBiquad lfSplit;
                lfSplit.setLowPass(fsD, 250.0, 0.7071);
                const int len = static_cast<int>(ch.size());
                for (int n = 0; n < len; ++n) {
                    const double x = static_cast<double>(ch[static_cast<size_t>(n)]);
                    const double lf = lfSplit.tick(x);
                    const double hf = x - lf;
                    if (n <= protectEnd) continue;
                    if (n >= newEnd) { ch[static_cast<size_t>(n)] = 0.0f; continue; }
                    const double dtSec = static_cast<double>(n - protectEnd) / fsD;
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
        maxLen = newEnd;
    }

    // 4. Prune trailing silent partitions below -70 dBFS
    float globalPeak = 0.0f;
    for (int q = 0; q < kNumSH; ++q) {
        for (float v : roomL[static_cast<size_t>(q)]) globalPeak = std::max(globalPeak, std::abs(v));
        for (float v : roomR[static_cast<size_t>(q)]) globalPeak = std::max(globalPeak, std::abs(v));
    }
    const float pruneThresh = std::max(globalPeak * 3.16e-4f, 1e-7f);
    int lastActive = std::min(maxLen, protectEnd + 1);
    for (int q = 0; q < kNumSH; ++q) {
        const auto& cL = roomL[static_cast<size_t>(q)];
        const auto& cR = roomR[static_cast<size_t>(q)];
        for (int n = static_cast<int>(cL.size()) - 1; n >= lastActive; --n) {
            if (std::abs(cL[static_cast<size_t>(n)]) > pruneThresh ||
                std::abs(cR[static_cast<size_t>(n)]) > pruneThresh) {
                lastActive = n + 1;
                break;
            }
        }
    }
    const int roomParts = std::clamp((lastActive + kBlockSize - 1) / kBlockSize, 1, kMaxRoomParts);
    const int roomTaps = roomParts * kBlockSize;
    for (int q = 0; q < kNumSH; ++q) {
        roomL[static_cast<size_t>(q)].resize(static_cast<size_t>(roomTaps), 0.0f);
        roomR[static_cast<size_t>(q)].resize(static_cast<size_t>(roomTaps), 0.0f);
    }

    // 5. Post-Room/Post-Decay BS.1770-4 Loudness Lock to OBR Room Reference ([0.25, 4.0] clamp)
    const int rIdx = std::clamp(static_cast<int>(room), 0, 2);
    const double curRoomE = measure3OABs1770DiffuseEnergy(roomL, roomR, fs);
    const float normG = static_cast<float>(
        std::clamp(std::sqrt(static_cast<double>(obrRefEnergy_[rIdx]) / std::max(curRoomE, 1e-12)), 0.25, 4.0));
    for (int q = 0; q < kNumSH; ++q) {
        for (float& v : roomL[static_cast<size_t>(q)]) v = std::isfinite(v) ? (v * normG) : 0.0f;
        for (float& v : roomR[static_cast<size_t>(q)]) v = std::isfinite(v) ? (v * normG) : 0.0f;
    }

    // 6. Measure active room frontal gains while LOCKING timing & polarity strictly to Direct (DSP-F9.4!)
    CustomSofa3OAMetrics m = dryBaseMetrics_;
    m.builtRoom = room;
    m.roomActiveTaps = roomTaps;
    const double dirPol = (dryBaseMetrics_.directLowFreqGain < 0.0f) ? -1.0 : 1.0;
    measureFrontal3OAMetrics(roomL, roomR, fs,
                             /*lockToDirectTiming=*/true,
                             dryBaseMetrics_.peakDelaySamples,
                             dryBaseMetrics_.lowFreqDelaySamples,
                             dirPol,
                             m.peakDelaySamples, m.lowFreqDelaySamples,
                             m.frontalLowFreqGain, m.frontalVocalGain);

    // 7. Claim a free slot from the 4-slot lock-free pool (identical wait-free protocol to Discrete71Convolver)
    const int reclaimed = pendingSlot_.exchange(-1, std::memory_order_acq_rel);
    int targetSlot = -1;
    if (reclaimed >= 0 && reclaimed < kNumSlots &&
        !slots_[static_cast<size_t>(reclaimed)]->inUseByRt.load(std::memory_order_acquire)) {
        targetSlot = reclaimed;
    } else {
        const int curPub = publishedCurSlot_.load(std::memory_order_acquire);
        for (int k = 0; k < kNumSlots; ++k) {
            if (k == curPub) continue;
            if (!slots_[static_cast<size_t>(k)]->inUseByRt.load(std::memory_order_acquire)) {
                targetSlot = k;
                break;
            }
        }
    }
    if (targetSlot < 0) return false;

    KernelSlot& sl = *slots_[static_cast<size_t>(targetSlot)];
    const int directParts = std::clamp((dryLen + kBlockSize - 1) / kBlockSize, 1, kMaxDirectParts);
    sl.roomNumParts = roomParts;
    sl.directNumParts = directParts;
    sl.metrics = m;

    AlignedBuf tmpTime;
    tmpTime.allocate(kFftSize);
    auto compileBank = [&](const std::array<std::vector<float>, kNumSH>& srcL,
                           const std::array<std::vector<float>, kNumSH>& srcR,
                           int numParts,
                           std::array<AlignedBuf, kNumSH>& dstSpecL,
                           std::array<AlignedBuf, kNumSH>& dstSpecR) {
        for (int q = 0; q < kNumSH; ++q) {
            for (int p = 0; p < numParts; ++p) {
                const int off = p * kBlockSize;
                tmpTime.zero();
                const int nL = std::min(kBlockSize, std::max(0, static_cast<int>(srcL[static_cast<size_t>(q)].size()) - off));
                if (nL > 0) std::memcpy(tmpTime.data(), srcL[static_cast<size_t>(q)].data() + off, sizeof(float) * static_cast<size_t>(nL));
                buildFft_.forwardUnorderedAligned(tmpTime.data(),
                                                  dstSpecL[static_cast<size_t>(q)].data() + static_cast<size_t>(p) * kFftSize);

                tmpTime.zero();
                const int nR = std::min(kBlockSize, std::max(0, static_cast<int>(srcR[static_cast<size_t>(q)].size()) - off));
                if (nR > 0) std::memcpy(tmpTime.data(), srcR[static_cast<size_t>(q)].data() + off, sizeof(float) * static_cast<size_t>(nR));
                buildFft_.forwardUnorderedAligned(tmpTime.data(),
                                                  dstSpecR[static_cast<size_t>(q)].data() + static_cast<size_t>(p) * kFftSize);
            }
        }
    };

    compileBank(roomL, roomR, roomParts, sl.roomSpecL, sl.roomSpecR);
    compileBank(dryShL_, dryShR_, directParts, sl.directSpecL, sl.directSpecR);

    pendingSlot_.store(targetSlot, std::memory_order_release);
    hasCustom3OAReady_.store(true, std::memory_order_release);
    if (outMetrics) *outMetrics = m;
    return true;
}

// =============================================================================
// RT-Safe Wait-Free Slot Management & Combined 2-IFFT Shared-FDL Engine
// =============================================================================
void CustomSofa3OADecoder::adoptPendingSlotRt() noexcept {
    if (!poolAllocated_) return;
    const int pend = pendingSlot_.exchange(-1, std::memory_order_acq_rel);
    if (pend >= 0 && pend < kNumSlots && slots_[static_cast<size_t>(pend)]) {
        if (rtPrevSlot_ >= 0 && rtPrevSlot_ != rtCurSlot_ && rtPrevSlot_ != pend) {
            slots_[static_cast<size_t>(rtPrevSlot_)]->inUseByRt.store(false, std::memory_order_release);
        }
        if (rtCurSlot_ >= 0 && rtCurSlot_ != pend) {
            rtPrevSlot_ = rtCurSlot_;
            rtFadePos_ = 0;
        } else {
            rtPrevSlot_ = -1;
            rtFadePos_ = rtFadeTotal_;
        }
        rtCurSlot_ = pend;
        slots_[static_cast<size_t>(rtCurSlot_)]->inUseByRt.store(true, std::memory_order_release);
        publishedCurSlot_.store(rtCurSlot_, std::memory_order_release);
    }
}

void CustomSofa3OADecoder::resetRtState() noexcept {
    if (!poolAllocated_) return;
    for (int q = 0; q < kNumSH; ++q) {
        roomPrevIn_[static_cast<size_t>(q)].fill(0.0f);
        dirPrevIn_[static_cast<size_t>(q)].fill(0.0f);
        roomFdl_[static_cast<size_t>(q)].zero();
        dirFdl_[static_cast<size_t>(q)].zero();
    }
    roomFdlHead_ = 0;
    dirFdlHead_ = 0;
    dirDrainBlocks_ = 0;

    // Atomically adopt any pending slot immediately (no crossfade on reset/toggle!) BEFORE activeMetricsRt()!
    const int pend = pendingSlot_.exchange(-1, std::memory_order_acq_rel);
    if (pend >= 0 && pend < kNumSlots && slots_[static_cast<size_t>(pend)]) {
        if (rtPrevSlot_ >= 0 && rtPrevSlot_ != pend) {
            slots_[static_cast<size_t>(rtPrevSlot_)]->inUseByRt.store(false, std::memory_order_release);
        }
        if (rtCurSlot_ >= 0 && rtCurSlot_ != pend) {
            slots_[static_cast<size_t>(rtCurSlot_)]->inUseByRt.store(false, std::memory_order_release);
        }
        rtCurSlot_ = pend;
        slots_[static_cast<size_t>(rtCurSlot_)]->inUseByRt.store(true, std::memory_order_release);
        publishedCurSlot_.store(rtCurSlot_, std::memory_order_release);
    } else if (rtPrevSlot_ >= 0 && rtPrevSlot_ != rtCurSlot_) {
        slots_[static_cast<size_t>(rtPrevSlot_)]->inUseByRt.store(false, std::memory_order_release);
    }
    rtPrevSlot_ = -1;
    rtFadePos_ = rtFadeTotal_;
}

CustomSofa3OAMetrics CustomSofa3OADecoder::activeMetricsRt() const noexcept {
    const int idx = publishedCurSlot_.load(std::memory_order_acquire);
    if (idx >= 0 && idx < kNumSlots && slots_[static_cast<size_t>(idx)]) {
        return slots_[static_cast<size_t>(idx)]->metrics;
    }
    return CustomSofa3OAMetrics{};
}

void CustomSofa3OADecoder::accumulateFdlChannel(const AlignedBuf* specL, const AlignedBuf* specR,
                                                const std::array<AlignedBuf, kNumSH>& fdl,
                                                int head, int numParts, int maxParts,
                                                float* accL, float* accR, bool clearAcc) noexcept {
    if (clearAcc) {
        std::memset(accL, 0, sizeof(float) * kFftSize);
        std::memset(accR, 0, sizeof(float) * kFftSize);
    }
    constexpr float kInvFft = 1.0f / static_cast<float>(kFftSize);
    for (int q = 0; q < kNumSH; ++q) {
        const float* fdlBase = fdl[static_cast<size_t>(q)].data();
        const float* spLBase = specL[static_cast<size_t>(q)].data();
        const float* spRBase = specR[static_cast<size_t>(q)].data();
        for (int p = 0; p < numParts; ++p) {
            int ringIdx = head - p;
            if (ringIdx < 0) ringIdx += maxParts;
            const float* xSpec = fdlBase + static_cast<size_t>(ringIdx) * kFftSize;
            const float* hL = spLBase + static_cast<size_t>(p) * kFftSize;
            const float* hR = spRBase + static_cast<size_t>(p) * kFftSize;
            rtFft_.convolveAccumulateUnorderedAligned(xSpec, hL, accL, kInvFft);
            rtFft_.convolveAccumulateUnorderedAligned(xSpec, hR, accR, kInvFft);
        }
    }
}

void CustomSofa3OADecoder::processDual3OA(const float* const* shAmb,
                                          const float* const* shDir,
                                          bool hasDir,
                                          float* outL, float* outR,
                                          bool forceDirectRoom) noexcept {
    if (!poolAllocated_ || !hasCustom3OAReady_.load(std::memory_order_acquire)) {
        std::memset(outL, 0, sizeof(float) * kBlockSize);
        std::memset(outR, 0, sizeof(float) * kBlockSize);
        return;
    }

    adoptPendingSlotRt();
    if (rtCurSlot_ < 0 || !slots_[static_cast<size_t>(rtCurSlot_)]) {
        std::memset(outL, 0, sizeof(float) * kBlockSize);
        std::memset(outR, 0, sizeof(float) * kBlockSize);
        return;
    }

    const KernelSlot& cur = *slots_[static_cast<size_t>(rtCurSlot_)];

    // 1. Overlap-Save forward FFTs for Room FDL (16 channels)
    roomFdlHead_ = (roomFdlHead_ + 1) % kMaxRoomParts;
    for (int q = 0; q < kNumSH; ++q) {
        std::memcpy(rtTimeBuf_.data(), roomPrevIn_[static_cast<size_t>(q)].data(), sizeof(float) * kBlockSize);
        if (shAmb && shAmb[q]) {
            std::memcpy(rtTimeBuf_.data() + kBlockSize, shAmb[q], sizeof(float) * kBlockSize);
            std::memcpy(roomPrevIn_[static_cast<size_t>(q)].data(), shAmb[q], sizeof(float) * kBlockSize);
        } else {
            std::memset(rtTimeBuf_.data() + kBlockSize, 0, sizeof(float) * kBlockSize);
            roomPrevIn_[static_cast<size_t>(q)].fill(0.0f);
        }
        rtFft_.forwardUnorderedAligned(
            rtTimeBuf_.data(),
            roomFdl_[static_cast<size_t>(q)].data() + static_cast<size_t>(roomFdlHead_) * kFftSize);
    }

    // 2. Overlap-Save forward FFTs for Direct FDL (ONLY when active or draining -> 0 FFT CPU when unused!)
    if (hasDir) {
        dirDrainBlocks_ = cur.directNumParts + 1;
    }
    const bool runDir = (dirDrainBlocks_ > 0);
    if (runDir) {
        dirFdlHead_ = (dirFdlHead_ + 1) % kMaxDirectParts;
        for (int q = 0; q < kNumSH; ++q) {
            std::memcpy(rtTimeBuf_.data(), dirPrevIn_[static_cast<size_t>(q)].data(), sizeof(float) * kBlockSize);
            if (hasDir && shDir && shDir[q]) {
                std::memcpy(rtTimeBuf_.data() + kBlockSize, shDir[q], sizeof(float) * kBlockSize);
                std::memcpy(dirPrevIn_[static_cast<size_t>(q)].data(), shDir[q], sizeof(float) * kBlockSize);
            } else {
                std::memset(rtTimeBuf_.data() + kBlockSize, 0, sizeof(float) * kBlockSize);
                dirPrevIn_[static_cast<size_t>(q)].fill(0.0f);
            }
            rtFft_.forwardUnorderedAligned(
                rtTimeBuf_.data(),
                dirFdl_[static_cast<size_t>(q)].data() + static_cast<size_t>(dirFdlHead_) * kFftSize);
        }
        if (!hasDir && --dirDrainBlocks_ == 0) {
            for (int q = 0; q < kNumSH; ++q) {
                dirPrevIn_[static_cast<size_t>(q)].fill(0.0f);
                dirFdl_[static_cast<size_t>(q)].zero();
            }
        }
    }

    // 3. Combined linear frequency-domain accumulation -> ONLY 2 IFFTs total (Red Team DSP-M4!)
    const auto* activeAmbL = forceDirectRoom ? cur.directSpecL.data() : cur.roomSpecL.data();
    const auto* activeAmbR = forceDirectRoom ? cur.directSpecR.data() : cur.roomSpecR.data();
    const int activeAmbParts = forceDirectRoom ? cur.directNumParts : cur.roomNumParts;

    accumulateFdlChannel(activeAmbL, activeAmbR, roomFdl_, roomFdlHead_, activeAmbParts, kMaxRoomParts,
                         rtAccL_.data(), rtAccR_.data(), /*clearAcc=*/true);
    if (runDir) {
        accumulateFdlChannel(cur.directSpecL.data(), cur.directSpecR.data(),
                             dirFdl_, dirFdlHead_, cur.directNumParts, kMaxDirectParts,
                             rtAccL_.data(), rtAccR_.data(), /*clearAcc=*/false);
    }

    rtFft_.inverseUnorderedAligned(rtAccL_.data(), rtOutL_.data());
    rtFft_.inverseUnorderedAligned(rtAccR_.data(), rtOutR_.data());

    // 4. Optional 10 ms raised-cosine crossfade from previous slot (zero click on Room/Decay drag!)
    if (rtPrevSlot_ >= 0 && rtPrevSlot_ != rtCurSlot_ && rtFadePos_ < rtFadeTotal_ &&
        slots_[static_cast<size_t>(rtPrevSlot_)]) {
        const KernelSlot& prev = *slots_[static_cast<size_t>(rtPrevSlot_)];
        const auto* prevAmbL = forceDirectRoom ? prev.directSpecL.data() : prev.roomSpecL.data();
        const auto* prevAmbR = forceDirectRoom ? prev.directSpecR.data() : prev.roomSpecR.data();
        const int prevAmbParts = forceDirectRoom ? prev.directNumParts : prev.roomNumParts;

        accumulateFdlChannel(prevAmbL, prevAmbR, roomFdl_, roomFdlHead_, prevAmbParts, kMaxRoomParts,
                             rtPrevAccL_.data(), rtPrevAccR_.data(), /*clearAcc=*/true);
        if (runDir) {
            accumulateFdlChannel(prev.directSpecL.data(), prev.directSpecR.data(),
                                 dirFdl_, dirFdlHead_, prev.directNumParts, kMaxDirectParts,
                                 rtPrevAccL_.data(), rtPrevAccR_.data(), /*clearAcc=*/false);
        }
        rtFft_.inverseUnorderedAligned(rtPrevAccL_.data(), rtPrevOutL_.data());
        rtFft_.inverseUnorderedAligned(rtPrevAccR_.data(), rtPrevOutR_.data());

        const float invTotal = 1.0f / static_cast<float>(std::max(1, rtFadeTotal_));
        for (int i = 0; i < kBlockSize; ++i) {
            const float u = std::min(1.0f, static_cast<float>(rtFadePos_ + i) * invTotal);
            const float w = 0.5f - 0.5f * std::cos(static_cast<float>(kPi) * u);
            const float aL = rtPrevOutL_.data()[kBlockSize + i];
            const float bL = rtOutL_.data()[kBlockSize + i];
            const float aR = rtPrevOutR_.data()[kBlockSize + i];
            const float bR = rtOutR_.data()[kBlockSize + i];
            outL[i] = aL + w * (bL - aL);
            outR[i] = aR + w * (bR - aR);
        }
        rtFadePos_ += kBlockSize;
        if (rtFadePos_ >= rtFadeTotal_) {
            slots_[static_cast<size_t>(rtPrevSlot_)]->inUseByRt.store(false, std::memory_order_release);
            rtPrevSlot_ = -1;
        }
    } else {
        std::memcpy(outL, rtOutL_.data() + kBlockSize, sizeof(float) * kBlockSize);
        std::memcpy(outR, rtOutR_.data() + kBlockSize, sizeof(float) * kBlockSize);
    }
}

}  // namespace spatial
