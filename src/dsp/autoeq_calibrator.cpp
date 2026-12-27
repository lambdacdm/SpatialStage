#include "dsp/autoeq_calibrator.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstring>
#include <vector>

namespace spatial {

namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr double kAuthoredFs = 48000.0;

inline double smoothstep(double edge0, double edge1, double x) noexcept {
    if (edge1 <= edge0) return (x >= edge1) ? 1.0 : 0.0;
    const double t = std::clamp((x - edge0) / (edge1 - edge0), 0.0, 1.0);
    return t * t * (3.0 - 2.0 * t);
}

inline double smoothSubBassWeight(double freqHz) noexcept {
    // C^1 smoothstep in log-frequency: 1.0 for f <= 90 Hz, 0.0 for f >= 150 Hz
    if (freqHz <= 90.0) return 1.0;
    if (freqHz >= 150.0) return 0.0;
    const double t = std::log(freqHz / 90.0) / std::log(150.0 / 90.0);
    return 1.0 - t * t * (3.0 - 2.0 * t);
}

inline double smoothEarbudBassWeight(double freqHz) noexcept {
    if (freqHz <= 100.0) return 1.0;
    if (freqHz >= 180.0) return 0.0;
    const double t = std::log(freqHz / 100.0) / std::log(180.0 / 100.0);
    return 1.0 - t * t * (3.0 - 2.0 * t);
}

inline double smoothHfTaper(double freqHz) noexcept {
    // 1.0 for f <= 4500 Hz, smooth cosine roll-off to 0.0 at f >= 7500 Hz
    if (freqHz <= 4500.0) return 1.0;
    if (freqHz >= 7500.0) return 0.0;
    const double t = std::log(freqHz / 4500.0) / std::log(7500.0 / 4500.0);
    return 0.5 * (1.0 + std::cos(kPi * t));
}

inline double pkQMaxAtFreq(double freqHz) noexcept {
    // Smoothstep Q_max from 2.5 at <=3.5 kHz down to 2.0 at >=5.5 kHz (zero LM cliff at 4.5 kHz)
    return 2.5 - 0.5 * smoothstep(std::log(3500.0), std::log(5500.0), std::log(std::max(freqHz, 20.0)));
}

double computeMidbandMean(const std::array<double, AutoEqCalibrator::kGridPoints>& curve,
                          const std::array<double, AutoEqCalibrator::kGridPoints>& freqs) noexcept {
    double sum = 0.0;
    int cnt = 0;
    for (int i = 0; i < AutoEqCalibrator::kGridPoints; ++i) {
        if (freqs[i] >= 300.0 && freqs[i] <= 3000.0) {
            sum += curve[i];
            ++cnt;
        }
    }
    return (cnt > 0) ? (sum / static_cast<double>(cnt)) : 0.0;
}

void anchorMidband(std::array<double, AutoEqCalibrator::kGridPoints>& curve,
                   const std::array<double, AutoEqCalibrator::kGridPoints>& freqs) noexcept {
    const double m = computeMidbandMean(curve, freqs);
    for (double& v : curve) v -= m;
}

void smoothContinuousGaussian(const std::array<double, AutoEqCalibrator::kGridPoints>& in,
                              const std::array<double, AutoEqCalibrator::kGridPoints>& log2Freqs,
                              std::array<double, AutoEqCalibrator::kGridPoints>& out) noexcept {
    // Continuous log-frequency Gaussian smoothing:
    //   sigma smoothly transitions from 1/6 oct (<=3 kHz) to 1/2 oct (>=6 kHz) with clamped-edge renormalization.
    constexpr double kLog2_3k = 11.550746785383243; // log2(3000)
    constexpr double kLog2_6k = 12.550746785383243; // log2(6000)
    for (int i = 0; i < AutoEqCalibrator::kGridPoints; ++i) {
        const double lf = log2Freqs[i];
        const double blend = smoothstep(kLog2_3k, kLog2_6k, lf);
        // FWHM in octaves: 1/6 -> 1/2, sigma = FWHM / 2.35482
        const double fwhm = (1.0 / 6.0) + blend * ((1.0 / 2.0) - (1.0 / 6.0));
        const double sigma = fwhm / 2.3548200450309493;
        const double inv2Sig2 = 0.5 / (sigma * sigma);
        const double cutoff = 3.5 * sigma;

        double num = 0.0;
        double den = 0.0;
        for (int j = 0; j < AutoEqCalibrator::kGridPoints; ++j) {
            const double d = log2Freqs[j] - lf;
            if (std::abs(d) > cutoff) continue;
            const double w = std::exp(-d * d * inv2Sig2);
            num += w * in[j];
            den += w;
        }
        out[i] = (den > 1e-12) ? (num / den) : in[i];
    }
}

// Convert optional UTF-16 LE BOM text into UTF-8; strip UTF-8 BOM.
std::string normalizeTextEncoding(std::string_view raw) {
    if (raw.size() >= 2 &&
        static_cast<uint8_t>(raw[0]) == 0xFF &&
        static_cast<uint8_t>(raw[1]) == 0xFE) {
        // UTF-16 LE (ASCII-centric EQ files)
        std::string out;
        out.reserve(raw.size() / 2);
        for (size_t i = 2; i + 1 < raw.size(); i += 2) {
            const uint16_t ch = static_cast<uint8_t>(raw[i]) |
                                (static_cast<uint16_t>(static_cast<uint8_t>(raw[i + 1])) << 8);
            if (ch == 0) continue;
            if (ch < 0x80) {
                out.push_back(static_cast<char>(ch));
            } else if (ch < 0x800) {
                out.push_back(static_cast<char>(0xC0 | (ch >> 6)));
                out.push_back(static_cast<char>(0x80 | (ch & 0x3F)));
            } else {
                out.push_back(static_cast<char>(0xE0 | (ch >> 12)));
                out.push_back(static_cast<char>(0x80 | ((ch >> 6) & 0x3F)));
                out.push_back(static_cast<char>(0x80 | (ch & 0x3F)));
            }
        }
        return out;
    }
    if (raw.size() >= 3 &&
        static_cast<uint8_t>(raw[0]) == 0xEF &&
        static_cast<uint8_t>(raw[1]) == 0xBB &&
        static_cast<uint8_t>(raw[2]) == 0xBF) {
        raw.remove_prefix(3);
    }
    return std::string(raw);
}

inline char asciiLower(char c) noexcept {
    const unsigned char uc = static_cast<unsigned char>(c);
    return (uc >= 'A' && uc <= 'Z') ? static_cast<char>(uc + ('a' - 'A')) : c;
}

std::string toLowerAscii(std::string_view sv) {
    std::string out;
    out.reserve(sv.size());
    for (char c : sv) out.push_back(asciiLower(c));
    return out;
}

std::string_view trimView(std::string_view s) noexcept {
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t' || s.front() == '\r' || s.front() == '\n')) {
        s.remove_prefix(1);
    }
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r' || s.back() == '\n')) {
        s.remove_suffix(1);
    }
    return s;
}

// Strict locale-independent finite float parser using std::from_chars.
// Handles optional leading '+' (not accepted by std::from_chars) and optional trailing unit ("Hz", "dB", ",", ";").
bool parseStrictFloatToken(std::string_view tok, double& outVal, std::string_view* trailingUnit = nullptr) noexcept {
    tok = trimView(tok);
    if (tok.empty()) return false;
    // Strip trailing comma/semicolon
    while (!tok.empty() && (tok.back() == ',' || tok.back() == ';')) tok.remove_suffix(1);
    if (tok.empty()) return false;
    if (tok.front() == '+') tok.remove_prefix(1);
    if (tok.empty()) return false;

    double v = 0.0;
    const char* first = tok.data();
    const char* last = first + tok.size();
    auto res = std::from_chars(first, last, v);
    if (res.ec != std::errc() || !std::isfinite(v)) return false;

    const std::string_view rem(res.ptr, static_cast<size_t>(last - res.ptr));
    if (trailingUnit) {
        *trailingUnit = rem;
    } else if (!rem.empty()) {
        return false;
    }
    outVal = v;
    return true;
}

std::vector<std::string_view> splitTokens(std::string_view line) {
    std::vector<std::string_view> out;
    size_t i = 0;
    const size_t n = line.size();
    while (i < n) {
        while (i < n && (line[i] == ' ' || line[i] == '\t' || line[i] == ',' || line[i] == ';')) ++i;
        if (i >= n) break;
        const size_t start = i;
        while (i < n && line[i] != ' ' && line[i] != '\t' && line[i] != ',' && line[i] != ';') ++i;
        out.push_back(line.substr(start, i - start));
    }
    return out;
}

// Solve symmetric positive-definite / damped linear system A * x = b in-place (Gaussian elimination with partial pivoting).
bool solveLinearSystem(std::vector<double>& A, std::vector<double>& b, int n, std::vector<double>& x) {
    x.assign(static_cast<size_t>(n), 0.0);
    for (int col = 0; col < n; ++col) {
        int piv = col;
        double maxAbs = std::abs(A[static_cast<size_t>(col) * n + col]);
        for (int row = col + 1; row < n; ++row) {
            const double v = std::abs(A[static_cast<size_t>(row) * n + col]);
            if (v > maxAbs) {
                maxAbs = v;
                piv = row;
            }
        }
        if (maxAbs < 1e-14 || !std::isfinite(maxAbs)) return false;
        if (piv != col) {
            for (int k = col; k < n; ++k) {
                std::swap(A[static_cast<size_t>(col) * n + k], A[static_cast<size_t>(piv) * n + k]);
            }
            std::swap(b[static_cast<size_t>(col)], b[static_cast<size_t>(piv)]);
        }
        const double diag = A[static_cast<size_t>(col) * n + col];
        for (int row = col + 1; row < n; ++row) {
            const double factor = A[static_cast<size_t>(row) * n + col] / diag;
            A[static_cast<size_t>(row) * n + col] = 0.0;
            for (int k = col + 1; k < n; ++k) {
                A[static_cast<size_t>(row) * n + k] -= factor * A[static_cast<size_t>(col) * n + k];
            }
            b[static_cast<size_t>(row)] -= factor * b[static_cast<size_t>(col)];
        }
    }
    for (int row = n - 1; row >= 0; --row) {
        double sum = b[static_cast<size_t>(row)];
        for (int k = row + 1; k < n; ++k) {
            sum -= A[static_cast<size_t>(row) * n + k] * x[static_cast<size_t>(k)];
        }
        const double diag = A[static_cast<size_t>(row) * n + row];
        if (std::abs(diag) < 1e-14) return false;
        const double val = sum / diag;
        if (!std::isfinite(val)) return false;
        x[static_cast<size_t>(row)] = val;
    }
    return true;
}

struct OptBand {
    int type = 0; // 0=PK, 1=LSC, 2=HSC
    double logFc = 6.9; // ln(fc)
    double gain = 0.0;
    double logQ = 0.0;  // ln(Q)
    bool active = false;

    PeqBandSpec toSpec() const noexcept {
        PeqBandSpec s{};
        s.enabled = active;
        s.type = type;
        s.freqHz = static_cast<float>(std::exp(logFc));
        s.gainDb = static_cast<float>(gain);
        s.q = static_cast<float>(std::exp(logQ));
        return s;
    }
};

void clampOptBand(OptBand& b, bool protectSpatialHf, double maxNyqSafe) noexcept {
    if (b.type == 1) {
        // LSC
        b.logFc = std::clamp(b.logFc, std::log(40.0), std::log(220.0));
        b.logQ  = std::clamp(b.logQ,  std::log(0.45), std::log(0.80));
        b.gain  = std::clamp(b.gain, -12.0, 8.0);
    } else if (b.type == 2) {
        // HSC
        const double hi = std::min(12000.0, maxNyqSafe);
        b.logFc = std::clamp(b.logFc, std::log(4000.0), std::log(std::max(4500.0, hi)));
        b.logQ  = std::clamp(b.logQ,  std::log(0.45), std::log(0.80));
        b.gain  = std::clamp(b.gain, -12.0, 6.0);
    } else {
        // PK
        const double maxFc = protectSpatialHf ? 4500.0 : std::min(14000.0, maxNyqSafe);
        b.logFc = std::clamp(b.logFc, std::log(35.0), std::log(std::max(40.0, maxFc)));
        const double fc = std::exp(b.logFc);
        const double qMax = pkQMaxAtFreq(fc);
        b.logQ  = std::clamp(b.logQ, std::log(0.45), std::log(qMax));
        b.gain  = std::clamp(b.gain, -12.0, 8.0);
    }
}

bool resampleSortedPointsToGrid(const std::vector<std::pair<double, double>>& pts,
                                std::array<float, AutoEqCalibrator::kGridPoints>& outCurve) {
    if (pts.size() < 2) return false;
    for (int i = 0; i < AutoEqCalibrator::kGridPoints; ++i) {
        const double f = AutoEqCalibrator::gridFreqHz(i);
        if (f <= pts.front().first) {
            outCurve[i] = static_cast<float>(pts.front().second);
            continue;
        }
        if (f >= pts.back().first) {
            outCurve[i] = static_cast<float>(pts.back().second);
            continue;
        }
        auto it = std::lower_bound(pts.begin(), pts.end(), f,
                                   [](const std::pair<double, double>& a, double val) { return a.first < val; });
        if (it == pts.begin()) {
            outCurve[i] = static_cast<float>(it->second);
        } else {
            const auto& p1 = *it;
            const auto& p0 = *(it - 1);
            const double lf0 = std::log(p0.first);
            const double lf1 = std::log(p1.first);
            const double denom = lf1 - lf0;
            const double t = (denom > 1e-12) ? std::clamp((std::log(f) - lf0) / denom, 0.0, 1.0) : 0.0;
            outCurve[i] = static_cast<float>(p0.second + t * (p1.second - p0.second));
        }
    }
    return true;
}

}  // namespace

double AutoEqCalibrator::gridFreqHz(int idx) noexcept {
    const int i = std::clamp(idx, 0, kGridPoints - 1);
    const double t = static_cast<double>(i) / static_cast<double>(kGridPoints - 1);
    return kMinFreqHz * std::pow(kMaxFreqHz / kMinFreqHz, t);
}

double AutoEqCalibrator::evalBandMagDb(const PeqBandSpec& b, double freqHz, double sampleRate) noexcept {
    if (!b.enabled) return 0.0;
    if (!std::isfinite(b.freqHz) || !std::isfinite(b.gainDb) || !std::isfinite(b.q)) return 0.0;
    if (!std::isfinite(freqHz) || !std::isfinite(sampleRate) || sampleRate < 8000.0) return 0.0;

    const double fc = std::clamp(static_cast<double>(b.freqHz), 15.0, sampleRate * 0.45);
    const double gainDb = std::clamp(static_cast<double>(b.gainDb), -18.0, 18.0);
    const double q = std::clamp(static_cast<double>(b.q), 0.25, 16.0);
    if (std::abs(gainDb) < 0.02) return 0.0;

    const double fEval = std::clamp(freqHz, 1.0, sampleRate * 0.495);
    const double A = std::pow(10.0, gainDb / 40.0);
    const double gBase = std::tan(kPi * fc / sampleRate);
    double g = gBase;
    double k = 1.0 / q;
    double m0 = 1.0, m1 = 0.0, m2 = 0.0;

    if (b.type == 0) {
        k = 1.0 / (q * A);
        m0 = 1.0;
        m1 = k * (A * A - 1.0);
        m2 = 0.0;
    } else if (b.type == 1) {
        g = gBase / std::sqrt(A);
        m0 = 1.0;
        m1 = k * (A - 1.0);
        m2 = A * A - 1.0;
    } else {
        g = gBase * std::sqrt(A);
        m0 = A * A;
        m1 = k * (1.0 - A) * A;
        m2 = 1.0 - A * A;
    }

    const double om = std::tan(kPi * fEval / sampleRate);
    const double dRe = g * g - om * om;
    const double dIm = g * k * om;
    const double dMag2 = dRe * dRe + dIm * dIm;
    if (dMag2 < 1e-24) return 0.0;

    const double nRe = m0 * dRe + m2 * g * g;
    const double nIm = m0 * dIm + m1 * g * om;
    const double mag2 = (nRe * nRe + nIm * nIm) / dMag2;
    return 10.0 * std::log10(std::max(mag2, 1e-12));
}

double AutoEqCalibrator::evalBankMagDb(const PeqBandSpec* bands, int count, float strength,
                                       double freqHz, double sampleRate) noexcept {
    if (!bands || count <= 0) return 0.0;
    const float s = std::clamp(strength, 0.0f, 1.0f);
    double total = 0.0;
    const int n = std::min(count, kMaxCustomPeqBands);
    for (int i = 0; i < n; ++i) {
        if (!bands[i].enabled) continue;
        PeqBandSpec scaled = bands[i];
        scaled.gainDb *= s;
        total += evalBandMagDb(scaled, freqHz, sampleRate);
    }
    return total;
}

namespace {
struct PreparedPlotSvf {
    double g2 = 0.0;
    double gk = 0.0;
    double m0 = 1.0;
    double m1g = 0.0;
    double m2g2 = 0.0;
};

bool preparePlotSvf(const PeqBandSpec& b, float strength, double sampleRate, PreparedPlotSvf& out) noexcept {
    if (!b.enabled) return false;
    const float scaledGain = b.gainDb * strength; // Exact float32 scale-before-clamp order!
    if (!std::isfinite(b.freqHz) || !std::isfinite(scaledGain) || !std::isfinite(b.q)) return false;

    const double fc = std::clamp(static_cast<double>(b.freqHz), 15.0, sampleRate * 0.45);
    const double gainDb = std::clamp(static_cast<double>(scaledGain), -18.0, 18.0);
    const double q = std::clamp(static_cast<double>(b.q), 0.25, 16.0);
    if (std::abs(gainDb) < 0.02) return false;

    const double A = std::pow(10.0, gainDb / 40.0);
    const double gBase = std::tan(kPi * fc / sampleRate);
    double g = gBase;
    double k = 1.0 / q;
    double m0 = 1.0, m1 = 0.0, m2 = 0.0;

    if (b.type == 0) {
        k = 1.0 / (q * A);
        m0 = 1.0;
        m1 = k * (A * A - 1.0);
        m2 = 0.0;
    } else if (b.type == 1) {
        g = gBase / std::sqrt(A);
        m0 = 1.0;
        m1 = k * (A - 1.0);
        m2 = A * A - 1.0;
    } else {
        g = gBase * std::sqrt(A);
        m0 = A * A;
        m1 = k * (1.0 - A) * A;
        m2 = 1.0 - A * A;
    }

    out.g2 = g * g;
    out.gk = g * k;
    out.m0 = m0;
    out.m1g = m1 * g;
    out.m2g2 = m2 * out.g2;
    return true;
}

void evalPreparedAtTanHalfs(const PreparedPlotSvf* prepped, int numPrepped,
                            const double* tanHalfs, int numFreqs, double* outDb) noexcept {
    for (int j = 0; j < numFreqs; ++j) {
        const double om = tanHalfs[j];
        if (!std::isfinite(om)) {
            outDb[j] = 0.0;
            continue;
        }
        const double om2 = om * om;
        double prodMag2 = 1.0;
        for (int i = 0; i < numPrepped; ++i) {
            const auto& p = prepped[i];
            const double dRe = p.g2 - om2;
            const double dIm = p.gk * om;
            const double dMag2 = dRe * dRe + dIm * dIm;
            if (dMag2 < 1e-24) continue;
            const double nRe = p.m0 * dRe + p.m2g2;
            const double nIm = p.m0 * dIm + p.m1g * om;
            prodMag2 *= std::max((nRe * nRe + nIm * nIm) / dMag2, 1e-12);
        }
        outDb[j] = 10.0 * std::log10(prodMag2);
    }
}

template <int N>
std::array<double, N> buildUiLogTanHalfGrid(double sampleRate) noexcept {
    std::array<double, N> out{};
    constexpr double kLogMin = 1.3010299956639813; // log10(20)
    constexpr double kLogMax = 4.3010299956639813; // log10(20000)
    const double maxF = sampleRate * 0.495;
    for (int i = 0; i < N; ++i) {
        const double t = (N > 1) ? (static_cast<double>(i) / static_cast<double>(N - 1)) : 0.0;
        const double f = std::clamp(std::pow(10.0, kLogMin + t * (kLogMax - kLogMin)), 1.0, maxF);
        out[static_cast<size_t>(i)] = std::tan(kPi * f / sampleRate);
    }
    return out;
}

template <int N>
const double* getCachedUiLogTanHalf(double sampleRate, std::array<double, N>& fallback) noexcept {
    if (sampleRate == 48000.0)  { static const auto g = buildUiLogTanHalfGrid<N>(48000.0);  return g.data(); }
    if (sampleRate == 44100.0)  { static const auto g = buildUiLogTanHalfGrid<N>(44100.0);  return g.data(); }
    if (sampleRate == 96000.0)  { static const auto g = buildUiLogTanHalfGrid<N>(96000.0);  return g.data(); }
    if (sampleRate == 192000.0) { static const auto g = buildUiLogTanHalfGrid<N>(192000.0); return g.data(); }
    if (sampleRate == 88200.0)  { static const auto g = buildUiLogTanHalfGrid<N>(88200.0);  return g.data(); }
    if (sampleRate == 176400.0) { static const auto g = buildUiLogTanHalfGrid<N>(176400.0); return g.data(); }
    fallback = buildUiLogTanHalfGrid<N>(sampleRate);
    return fallback.data();
}
}  // namespace

void AutoEqCalibrator::evalBandMagDbBatch(const PeqBandSpec& b, const double* freqsHz, int numFreqs,
                                          double sampleRate, double* outDb) noexcept {
    evalBankMagDbBatch(&b, 1, 1.0f, freqsHz, numFreqs, sampleRate, outDb);
}

void AutoEqCalibrator::evalBankMagDbBatch(const PeqBandSpec* bands, int count, float strength,
                                          const double* freqsHz, int numFreqs,
                                          double sampleRate, double* outDb) noexcept {
    if (!outDb || numFreqs <= 0) return;
    if (!bands || !freqsHz || count <= 0 || !std::isfinite(sampleRate) || sampleRate < 8000.0) {
        std::fill(outDb, outDb + numFreqs, 0.0);
        return;
    }

    const float s = std::clamp(strength, 0.0f, 1.0f);
    PreparedPlotSvf prepped[kMaxCustomPeqBands]{};
    int numPrepped = 0;
    const int n = std::min(count, kMaxCustomPeqBands);
    for (int i = 0; i < n; ++i) {
        if (preparePlotSvf(bands[i], s, sampleRate, prepped[numPrepped])) {
            ++numPrepped;
        }
    }
    if (numPrepped == 0) {
        std::fill(outDb, outDb + numFreqs, 0.0);
        return;
    }

    const double maxF = sampleRate * 0.495;
    for (int j = 0; j < numFreqs; ++j) {
        const double fHz = freqsHz[j];
        if (!std::isfinite(fHz)) {
            outDb[j] = 0.0;
            continue;
        }
        const double om = std::tan(kPi * std::clamp(fHz, 1.0, maxF) / sampleRate);
        const double om2 = om * om;
        double prodMag2 = 1.0;
        for (int i = 0; i < numPrepped; ++i) {
            const auto& p = prepped[i];
            const double dRe = p.g2 - om2;
            const double dIm = p.gk * om;
            const double dMag2 = dRe * dRe + dIm * dIm;
            if (dMag2 < 1e-24) continue;
            const double nRe = p.m0 * dRe + p.m2g2;
            const double nIm = p.m0 * dIm + p.m1g * om;
            prodMag2 *= std::max((nRe * nRe + nIm * nIm) / dMag2, 1e-12);
        }
        outDb[j] = 10.0 * std::log10(prodMag2);
    }
}

void AutoEqCalibrator::evalBandMagDbOnLogGrid(const PeqBandSpec& b, int numFreqs,
                                              double sampleRate, double* outDb) noexcept {
    evalBankMagDbOnLogGrid(&b, 1, 1.0f, numFreqs, sampleRate, outDb);
}

void AutoEqCalibrator::evalBankMagDbOnLogGrid(const PeqBandSpec* bands, int count, float strength,
                                              int numFreqs, double sampleRate, double* outDb) noexcept {
    if (!outDb || numFreqs <= 0) return;
    if (!bands || count <= 0 || !std::isfinite(sampleRate) || sampleRate < 8000.0) {
        std::fill(outDb, outDb + numFreqs, 0.0);
        return;
    }

    const float s = std::clamp(strength, 0.0f, 1.0f);
    PreparedPlotSvf prepped[kMaxCustomPeqBands]{};
    int numPrepped = 0;
    const int n = std::min(count, kMaxCustomPeqBands);
    for (int i = 0; i < n; ++i) {
        if (preparePlotSvf(bands[i], s, sampleRate, prepped[numPrepped])) {
            ++numPrepped;
        }
    }
    if (numPrepped == 0) {
        std::fill(outDb, outDb + numFreqs, 0.0);
        return;
    }

    if (numFreqs == 220) {
        std::array<double, 220> fb{};
        evalPreparedAtTanHalfs(prepped, numPrepped, getCachedUiLogTanHalf<220>(sampleRate, fb), 220, outDb);
    } else if (numFreqs == 180) {
        std::array<double, 180> fb{};
        evalPreparedAtTanHalfs(prepped, numPrepped, getCachedUiLogTanHalf<180>(sampleRate, fb), 180, outDb);
    } else {
        constexpr double kLogMin = 1.3010299956639813;
        constexpr double kLogMax = 4.3010299956639813;
        const double maxF = sampleRate * 0.495;
        for (int j = 0; j < numFreqs; ++j) {
            const double t = (numFreqs > 1) ? (static_cast<double>(j) / static_cast<double>(numFreqs - 1)) : 0.0;
            const double f = std::clamp(std::pow(10.0, kLogMin + t * (kLogMax - kLogMin)), 1.0, maxF);
            const double om = std::tan(kPi * f / sampleRate);
            evalPreparedAtTanHalfs(prepped, numPrepped, &om, 1, &outDb[j]);
        }
    }
}

AutoEqParseResult AutoEqCalibrator::parseUserText(std::string_view rawInput) {
    AutoEqParseResult res{};
    if (rawInput.empty()) {
        res.errorMsg = "配置内容为空，请先复制或选择 EQ 配置文件。";
        return res;
    }
    if (rawInput.size() > 262144) {
        res.errorMsg = "配置文本过大（超过 256 KB），请确认选择的是正确的 EQ 文件。";
        return res;
    }

    const std::string text = normalizeTextEncoding(rawInput);

    // 1. Check for GraphicEQ: format (Equalizer APO / AutoEq GraphicEQ export)
    {
        size_t pos = 0;
        while (pos < text.size()) {
            size_t eol = text.find('\n', pos);
            if (eol == std::string::npos) eol = text.size();
            const std::string_view line = trimView(std::string_view(text).substr(pos, eol - pos));
            pos = (eol < text.size()) ? (eol + 1) : text.size();
            if (line.empty() || line.front() == '#') continue;
            const std::string low = toLowerAscii(line.substr(0, std::min<size_t>(line.size(), 12)));
            if (low.rfind("graphiceq:", 0) == 0) {
                const std::string_view body = line.substr(10);
                std::vector<std::pair<double, double>> pts;
                pts.reserve(256);
                size_t p = 0;
                while (p < body.size()) {
                    size_t semi = body.find(';', p);
                    if (semi == std::string_view::npos) semi = body.size();
                    const auto toks = splitTokens(body.substr(p, semi - p));
                    p = (semi < body.size()) ? (semi + 1) : body.size();
                    if (toks.size() >= 2) {
                        double f = 0.0, g = 0.0;
                        if (parseStrictFloatToken(toks[0], f) && parseStrictFloatToken(toks[1], g) &&
                            f >= 10.0 && f <= 24000.0 && g >= -30.0 && g <= 30.0) {
                            pts.emplace_back(f, g);
                            if (pts.size() >= 8192) break;
                        }
                    }
                }
                if (pts.size() >= 5) {
                    std::sort(pts.begin(), pts.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
                    // Deduplicate identical frequencies by averaging
                    std::vector<std::pair<double, double>> merged;
                    merged.reserve(pts.size());
                    for (size_t k = 0; k < pts.size(); ) {
                        double fSum = pts[k].first, gSum = pts[k].second;
                        int cnt = 1;
                        size_t j = k + 1;
                        while (j < pts.size() && std::abs(pts[j].first - pts[k].first) <= 1e-3) {
                            gSum += pts[j].second;
                            ++cnt;
                            ++j;
                        }
                        merged.emplace_back(fSum, gSum / cnt);
                        k = j;
                    }
                    if (resampleSortedPointsToGrid(merged, res.curveDb)) {
                        res.ok = true;
                        res.isCurveOnly = true;
                        return res;
                    }
                }
                res.errorMsg = "无法解析 GraphicEQ 频响点，请检查格式是否完整。";
                return res;
            }
        }
    }

    // 2. Parse Equalizer APO / AutoEq / squig.link Filter lines + collect potential 2-column points
    bool sawFilterKeyword = false;
    bool sawPreamp = false;
    std::vector<std::pair<double, double>> twoColPts;
    twoColPts.reserve(512);

    size_t pos = 0;
    while (pos < text.size()) {
        size_t eol = text.find('\n', pos);
        if (eol == std::string::npos) eol = text.size();
        const std::string_view line = trimView(std::string_view(text).substr(pos, eol - pos));
        pos = (eol < text.size()) ? (eol + 1) : text.size();

        if (line.empty() || line.front() == '#' || line.front() == ';' || line.front() == '*') continue;

        const std::string headLow = toLowerAscii(line.substr(0, std::min<size_t>(line.size(), 10)));
        if (headLow.rfind("preamp:", 0) == 0) {
            const auto toks = splitTokens(line.substr(7));
            if (!toks.empty()) {
                double val = 0.0;
                std::string_view unit;
                if (parseStrictFloatToken(toks[0], val, &unit)) {
                    const std::string uLow = toLowerAscii(unit);
                    if (uLow.empty() || uLow == "db") {
                        res.raw.preampDb = static_cast<float>(std::clamp(val, -30.0, 12.0));
                        sawPreamp = true;
                    }
                }
            }
            continue;
        }

        if (headLow.rfind("filter", 0) == 0) {
            sawFilterKeyword = true;
            const size_t colon = line.find(':');
            if (colon == std::string_view::npos) continue;
            const auto toks = splitTokens(line.substr(colon + 1));
            if (toks.size() < 2) continue;

            const std::string stateLow = toLowerAscii(toks[0]);
            if (stateLow != "on") continue;

            const std::string typeLow = toLowerAscii(toks[1]);
            int fType = -1;
            if (typeLow == "pk" || typeLow == "peq" || typeLow == "modal") {
                fType = 0;
            } else if (typeLow == "lsc" || typeLow == "ls" || typeLow == "lsq") {
                fType = 1;
            } else if (typeLow == "hsc" || typeLow == "hs" || typeLow == "hsq") {
                fType = 2;
            } else {
                ++res.skippedUnsupported;
                continue;
            }

            double fc = 0.0, gain = 0.0, q = 0.707;
            bool hasFc = false, hasGain = false, hasQ = false;
            bool unsupportedSlope = false;

            for (size_t i = 2; i < toks.size(); ++i) {
                const std::string kLow = toLowerAscii(toks[i]);
                if (kLow == "fc" && i + 1 < toks.size()) {
                    double v = 0.0;
                    std::string_view unit;
                    if (parseStrictFloatToken(toks[i + 1], v, &unit)) {
                        const std::string uLow = toLowerAscii(unit);
                        if (uLow == "khz") { v *= 1000.0; }
                        if (uLow.empty() || uLow == "hz" || uLow == "khz") {
                            fc = v;
                            hasFc = true;
                            ++i;
                            if (i + 1 < toks.size()) {
                                const std::string nextU = toLowerAscii(toks[i + 1]);
                                if (nextU == "hz") ++i;
                                else if (nextU == "khz") { fc *= 1000.0; ++i; }
                            }
                        }
                    }
                } else if (kLow == "gain" && i + 1 < toks.size()) {
                    double v = 0.0;
                    std::string_view unit;
                    if (parseStrictFloatToken(toks[i + 1], v, &unit)) {
                        const std::string uLow = toLowerAscii(unit);
                        if (uLow.empty() || uLow == "db") {
                            gain = v;
                            hasGain = true;
                            ++i;
                            if (i + 1 < toks.size() && toLowerAscii(toks[i + 1]) == "db") ++i;
                        }
                    }
                } else if (kLow == "q" && i + 1 < toks.size()) {
                    double v = 0.0;
                    if (parseStrictFloatToken(toks[i + 1], v)) {
                        q = v;
                        hasQ = true;
                        ++i;
                    }
                } else if (kLow == "bw" && i + 2 < toks.size() && toLowerAscii(toks[i + 1]) == "oct") {
                    double bw = 0.0;
                    if (parseStrictFloatToken(toks[i + 2], bw) && bw > 0.02 && bw < 10.0) {
                        const double p2 = std::pow(2.0, bw);
                        q = std::sqrt(p2) / std::max(p2 - 1.0, 1e-6);
                        hasQ = true;
                        i += 2;
                    }
                } else if (kLow == "db" && i > 2) {
                    // e.g. "LSC 12 dB Fc ..." slope syntax unsupported
                    unsupportedSlope = true;
                }
            }

            if (unsupportedSlope && !hasQ && fType != 0) {
                q = 0.707;
            }
            if (!hasFc || !hasGain) continue;
            if (!std::isfinite(fc) || !std::isfinite(gain) || !std::isfinite(q)) continue;
            if (fc < 10.0 || fc > 24000.0 || gain < -30.0 || gain > 30.0 || q < 0.1 || q > 25.0) continue;

            if (res.raw.bandCount < kMaxCustomPeqBands) {
                auto& dst = res.raw.bands[static_cast<size_t>(res.raw.bandCount++)];
                dst.enabled = true;
                dst.type = fType;
                dst.freqHz = static_cast<float>(fc);
                dst.gainDb = static_cast<float>(gain);
                dst.q = static_cast<float>(q);
            } else {
                ++res.truncatedBands;
            }
            continue;
        }

        // Potential 2-column (or 3-column REW) "freq  db [phase]" line
        if (!sawFilterKeyword && twoColPts.size() < 8192) {
            const auto toks = splitTokens(line);
            if (toks.size() >= 2 && toks.size() <= 3) {
                double f = 0.0, g = 0.0;
                if (parseStrictFloatToken(toks[0], f) && parseStrictFloatToken(toks[1], g) &&
                    f >= 10.0 && f <= 24000.0 && std::abs(g) <= 200.0) {
                    twoColPts.emplace_back(f, g);
                }
            }
        }
    }

    if (res.raw.bandCount > 0) {
        res.ok = true;
        res.isCurveOnly = false;
        if (res.truncatedBands > 0 || res.skippedUnsupported > 0) {
            res.warningMsg = "已载入 " + std::to_string(res.raw.bandCount) + " 段滤波";
            if (res.truncatedBands > 0) {
                res.warningMsg += "（超出 16 段的 " + std::to_string(res.truncatedBands) + " 段已省略）";
            }
            if (res.skippedUnsupported > 0) {
                res.warningMsg += "（跳过 " + std::to_string(res.skippedUnsupported) + " 段非参量滤波）";
            }
        }
        return res;
    }

    if (sawFilterKeyword || sawPreamp) {
        res.errorMsg = "未识别到有效的 ON 滤波器（请确认导出的是 ParametricEQ 格式，如 Filter 1: ON PK Fc ...）。";
        return res;
    }

    // 3. Evaluate 2-column curve with strict raw-SPL / uncompensated-FR safety guards (DSP Red Team C1!)
    if (twoColPts.size() >= 10) {
        std::sort(twoColPts.begin(), twoColPts.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
        std::vector<std::pair<double, double>> merged;
        merged.reserve(twoColPts.size());
        for (size_t k = 0; k < twoColPts.size(); ) {
            double gSum = twoColPts[k].second;
            int cnt = 1;
            size_t j = k + 1;
            while (j < twoColPts.size() && std::abs(twoColPts[j].first - twoColPts[k].first) <= 1e-3) {
                gSum += twoColPts[j].second;
                ++cnt;
                ++j;
            }
            merged.emplace_back(twoColPts[k].first, gSum / cnt);
            k = j;
        }

        // Check median absolute magnitude: raw SPL measurements sit around 60-110 dB SPL!
        std::vector<double> absVals;
        absVals.reserve(merged.size());
        for (const auto& p : merged) absVals.push_back(std::abs(p.second));
        std::nth_element(absVals.begin(), absVals.begin() + absVals.size() / 2, absVals.end());
        const double medAbs = absVals[absVals.size() / 2];
        if (medAbs > 25.0) {
            res.errorMsg = "检测到原始声压级测量数据（非 EQ 校准曲线）。请在 AutoEq 或 Squiglink 网页点击导出 ParametricEQ 或 GraphicEQ 文本后再导入。";
            return res;
        }

        // Check uncompensated pinna ear-gain hump (+6.5 dB peak in 2-4 kHz vs 200-800 Hz)
        double lowSum = 0.0; int lowCnt = 0;
        double earMax = -1e9;
        for (const auto& p : merged) {
            if (p.first >= 200.0 && p.first <= 800.0) { lowSum += p.second; ++lowCnt; }
            if (p.first >= 2000.0 && p.first <= 4000.0) earMax = std::max(earMax, p.second);
        }
        if (lowCnt > 0 && earMax > -1e8 && (earMax - (lowSum / lowCnt)) > 6.5) {
            res.errorMsg = "该曲线包含未补偿的人耳耳廓共振峰，疑似原始频响而非 EQ 修正值。请在 AutoEq / Squiglink 导出 ParametricEQ 后再粘贴。";
            return res;
        }

        if (resampleSortedPointsToGrid(merged, res.curveDb)) {
            res.ok = true;
            res.isCurveOnly = true;
            return res;
        }
    }

    res.errorMsg = "无法识别该 EQ 配置格式，请导入或粘贴 AutoEq / Equalizer APO / Squiglink 导出的 .txt 文本。";
    return res;
}

AutoEqFitResult AutoEqCalibrator::fitCurveToPeq(const std::array<float, kGridPoints>& targetDb,
                                                bool protectSpatialHf,
                                                double targetSampleRate) {
    AutoEqFitResult out{};
    out.targetCurveDb = targetDb;

    const double fs = std::clamp(targetSampleRate, 22050.0, 192000.0);
    const double maxNyqSafe = fs * 0.44;

    std::array<double, kGridPoints> freqs{};
    std::array<double, kGridPoints> tgt{};
    std::array<double, kGridPoints> weights{};

    double maxAbsTarget = 0.0;
    for (int i = 0; i < kGridPoints; ++i) {
        freqs[i] = gridFreqHz(i);
        const double tv = std::isfinite(targetDb[i]) ? std::clamp(static_cast<double>(targetDb[i]), -12.0, 8.0) : 0.0;
        tgt[i] = tv;
        maxAbsTarget = std::max(maxAbsTarget, std::abs(tv));

        // Perceptual log-frequency weighting (DSP Red Team H1 + H2)
        double w = 1.0;
        if (freqs[i] < 100.0) {
            w = 0.70 + 0.30 * smoothstep(std::log(20.0), std::log(100.0), std::log(freqs[i]));
        } else if (freqs[i] > 6000.0) {
            w = 1.0 - 0.70 * smoothstep(std::log(6000.0), std::log(20000.0), std::log(freqs[i]));
        }
        if (protectSpatialHf) {
            if (freqs[i] > 4500.0 && freqs[i] < 7500.0) {
                w *= 0.25; // Allow smooth natural filter skirt without counter-ringing peaks
            } else if (freqs[i] >= 7500.0) {
                w = 0.45;  // Keep >7.5 kHz cleanly pinned near 0 dB
            }
        }
        weights[i] = w;
    }

    if (maxAbsTarget < 0.15) {
        out.isIdentityZero = true;
        out.bandCount = 0;
        out.fittedCurveDb.fill(0.0f);
        out.rmsErrorDb = 0.0f;
        out.maxErrorDb = static_cast<float>(maxAbsTarget);
        return out;
    }

    // Build up to 8 candidate bands:
    //   Slot 0: LSC (40..220 Hz, Q 0.45..0.80)
    //   Slots 1..6 (or 1..7 if protectSpatialHf): PK (35..maxPkFc)
    //   Slot 7 (if !protectSpatialHf): HSC (4000..12000 Hz, Q 0.45..0.80)
    constexpr int kMaxFitBands = 8;
    std::array<OptBand, kMaxFitBands> bands{};
    std::array<double, kGridPoints> curResp{};
    curResp.fill(0.0);

    auto evalBandOnGrid = [&](const OptBand& b, std::array<double, kGridPoints>& resp) {
        const PeqBandSpec spec = b.toSpec();
        for (int i = 0; i < kGridPoints; ++i) {
            resp[i] = evalBandMagDb(spec, freqs[i], fs);
        }
    };

    auto meanRange = [&](const std::array<double, kGridPoints>& arr, double fLo, double fHi) {
        double s = 0.0; int c = 0;
        for (int i = 0; i < kGridPoints; ++i) {
            if (freqs[i] >= fLo && freqs[i] <= fHi) { s += arr[i]; ++c; }
        }
        return (c > 0) ? (s / c) : 0.0;
    };

    // 1. Initialize Slot 0 (LSC) if meaningful low-frequency shelf exists
    {
        const double lfMean = meanRange(tgt, 20.0, 70.0);
        const double midRef = meanRange(tgt, 250.0, 600.0);
        const double diff = lfMean - midRef;
        if (std::abs(diff) >= 0.35) {
            bands[0].active = true;
            bands[0].type = 1;
            bands[0].logFc = std::log(105.0);
            bands[0].logQ = std::log(0.70);
            bands[0].gain = std::clamp(diff, -12.0, 8.0);
            clampOptBand(bands[0], protectSpatialHf, maxNyqSafe);
            std::array<double, kGridPoints> br{};
            evalBandOnGrid(bands[0], br);
            for (int i = 0; i < kGridPoints; ++i) curResp[i] += br[i];
        }
    }

    // 2. Initialize Slot 7 (HSC) only when !protectSpatialHf
    const int pkEndSlot = protectSpatialHf ? 8 : 7;
    if (!protectSpatialHf) {
        std::array<double, kGridPoints> rem{};
        for (int i = 0; i < kGridPoints; ++i) rem[i] = tgt[i] - curResp[i];
        const double hfMean = meanRange(rem, 9000.0, 18000.0);
        const double midRef = meanRange(rem, 1500.0, 3500.0);
        const double diff = hfMean - midRef;
        if (std::abs(diff) >= 0.40) {
            bands[7].active = true;
            bands[7].type = 2;
            bands[7].logFc = std::log(8000.0);
            bands[7].logQ = std::log(0.70);
            bands[7].gain = std::clamp(diff, -12.0, 6.0);
            clampOptBand(bands[7], protectSpatialHf, maxNyqSafe);
            std::array<double, kGridPoints> br{};
            evalBandOnGrid(bands[7], br);
            for (int i = 0; i < kGridPoints; ++i) curResp[i] += br[i];
        }
    }

    // 3. Greedy residual peak initialization for PK bands (strictly bounded fc <= 4500 Hz when protectSpatialHf!)
    const double maxPkFc = protectSpatialHf ? 4500.0 : std::min(14000.0, maxNyqSafe);
    for (int slot = 1; slot < pkEndSlot; ++slot) {
        int bestIdx = -1;
        double bestScore = 0.0;
        for (int i = 0; i < kGridPoints; ++i) {
            if (freqs[i] < 35.0 || freqs[i] > maxPkFc) continue;
            const double err = std::abs(tgt[i] - curResp[i]);
            const double score = err * std::sqrt(weights[i]);
            if (score > bestScore) {
                bestScore = score;
                bestIdx = i;
            }
        }
        if (bestIdx < 0) break;
        const double peakErr = tgt[bestIdx] - curResp[bestIdx];
        if (std::abs(peakErr) < 0.25) break;

        // Estimate local bandwidth -> initial Q
        const double halfAbs = 0.5 * std::abs(peakErr);
        int iLo = bestIdx, iHi = bestIdx;
        while (iLo > 0 && ((tgt[iLo] - curResp[iLo]) * peakErr > 0.0) &&
               std::abs(tgt[iLo] - curResp[iLo]) > halfAbs) {
            --iLo;
        }
        while (iHi + 1 < kGridPoints && ((tgt[iHi] - curResp[iHi]) * peakErr > 0.0) &&
               std::abs(tgt[iHi] - curResp[iHi]) > halfAbs) {
            ++iHi;
        }
        const double bwOct = std::max(0.25, std::log2(freqs[iHi] / std::max(freqs[iLo], 10.0)));
        const double qInit = std::clamp(1.414 / bwOct, 0.60, 2.00);

        bands[slot].active = true;
        bands[slot].type = 0;
        bands[slot].logFc = std::log(freqs[bestIdx]);
        bands[slot].gain = std::clamp(peakErr, -12.0, 8.0);
        bands[slot].logQ = std::log(qInit);
        clampOptBand(bands[slot], protectSpatialHf, maxNyqSafe);

        std::array<double, kGridPoints> br{};
        evalBandOnGrid(bands[slot], br);
        for (int i = 0; i < kGridPoints; ++i) curResp[i] += br[i];
    }

    // 4. Damped Levenberg-Marquardt joint optimization
    auto runLmPasses = [&](int maxIters) {
        std::vector<int> actSlots;
        for (int s = 0; s < kMaxFitBands; ++s) {
            if (bands[s].active) actSlots.push_back(s);
        }
        const int nB = static_cast<int>(actSlots.size());
        if (nB == 0) return;

        const int nP = nB * 3;
        constexpr double kRegGain = 1e-4;
        double lambda = 1e-2;

        std::array<double, kGridPoints> resp{};
        std::array<double, kGridPoints> baseRes{};
        std::vector<double> J(static_cast<size_t>(kGridPoints) * nP, 0.0);
        std::vector<double> H(static_cast<size_t>(nP) * nP, 0.0);
        std::vector<double> grad(static_cast<size_t>(nP), 0.0);
        std::vector<double> step(static_cast<size_t>(nP), 0.0);

        auto evalTotal = [&](const std::array<OptBand, kMaxFitBands>& bs,
                             std::array<double, kGridPoints>& outR) -> double {
            outR.fill(0.0);
            double reg = 0.0;
            for (int idx = 0; idx < nB; ++idx) {
                const auto& b = bs[static_cast<size_t>(actSlots[idx])];
                if (!b.active) continue;
                reg += kRegGain * b.gain * b.gain;
                const PeqBandSpec spec = b.toSpec();
                for (int i = 0; i < kGridPoints; ++i) {
                    outR[i] += evalBandMagDb(spec, freqs[i], fs);
                }
            }
            double cost = reg;
            for (int i = 0; i < kGridPoints; ++i) {
                const double e = outR[i] - tgt[i];
                cost += weights[i] * e * e;
            }
            return cost;
        };

        double curCost = evalTotal(bands, resp);
        for (int iter = 0; iter < maxIters; ++iter) {
            for (int i = 0; i < kGridPoints; ++i) baseRes[i] = resp[i] - tgt[i];

            // Finite-difference Jacobian per active band (only perturbs that single band!)
            for (int k = 0; k < nB; ++k) {
                const int s = actSlots[k];
                const OptBand orig = bands[s];
                std::array<double, kGridPoints> r0{};
                evalBandOnGrid(orig, r0);

                const double eps[3] = { 1e-3, 1e-3, 1e-3 }; // d(logFc), d(gain), d(logQ)
                for (int p = 0; p < 3; ++p) {
                    OptBand pert = orig;
                    if (p == 0) pert.logFc += eps[0];
                    else if (p == 1) pert.gain += eps[1];
                    else pert.logQ += eps[2];

                    std::array<double, kGridPoints> r1{};
                    evalBandOnGrid(pert, r1);
                    const int col = k * 3 + p;
                    const double invEps = 1.0 / eps[p];
                    for (int i = 0; i < kGridPoints; ++i) {
                        J[static_cast<size_t>(i) * nP + col] = (r1[i] - r0[i]) * invEps;
                    }
                }
            }

            // Accumulate normal equations: H = J^T W J + lambda * diag, grad = -J^T W r
            std::fill(H.begin(), H.end(), 0.0);
            std::fill(grad.begin(), grad.end(), 0.0);
            for (int i = 0; i < kGridPoints; ++i) {
                const double wi = weights[i];
                const double ri = baseRes[i];
                const double* Ji = &J[static_cast<size_t>(i) * nP];
                for (int c1 = 0; c1 < nP; ++c1) {
                    const double wj = wi * Ji[c1];
                    grad[c1] -= wj * ri;
                    for (int c2 = c1; c2 < nP; ++c2) {
                        H[static_cast<size_t>(c1) * nP + c2] += wj * Ji[c2];
                    }
                }
            }
            for (int c1 = 0; c1 < nP; ++c1) {
                for (int c2 = 0; c2 < c1; ++c2) {
                    H[static_cast<size_t>(c1) * nP + c2] = H[static_cast<size_t>(c2) * nP + c1];
                }
            }
            // Add gain L2 regularization & LM damping floor
            for (int k = 0; k < nB; ++k) {
                const int gCol = k * 3 + 1;
                H[static_cast<size_t>(gCol) * nP + gCol] += kRegGain;
                grad[gCol] -= kRegGain * bands[static_cast<size_t>(actSlots[k])].gain;
            }
            for (int c = 0; c < nP; ++c) {
                const double d = H[static_cast<size_t>(c) * nP + c];
                H[static_cast<size_t>(c) * nP + c] = d + lambda * std::max(d, 1.0) + 1e-4;
            }

            if (!solveLinearSystem(H, grad, nP, step)) {
                lambda = std::min(lambda * 10.0, 1e6);
                continue;
            }

            auto cand = bands;
            for (int k = 0; k < nB; ++k) {
                OptBand& cb = cand[static_cast<size_t>(actSlots[k])];
                cb.logFc += std::clamp(step[k * 3 + 0], -0.4, 0.4);
                cb.gain  += std::clamp(step[k * 3 + 1], -3.0, 3.0);
                cb.logQ  += std::clamp(step[k * 3 + 2], -0.4, 0.4);
                clampOptBand(cb, protectSpatialHf, maxNyqSafe);
            }

            std::array<double, kGridPoints> candResp{};
            const double candCost = evalTotal(cand, candResp);
            if (candCost < curCost - 1e-6) {
                const double relImpr = (curCost - candCost) / std::max(curCost, 1e-9);
                bands = cand;
                resp = candResp;
                curCost = candCost;
                lambda = std::max(lambda * 0.4, 1e-4);
                if (relImpr < 1e-4 && iter >= 6) break;
            } else {
                lambda = std::min(lambda * 4.0, 1e6);
                if (lambda >= 1e5) break;
            }
        }
    };

    runLmPasses(22);

    // 5. Prune tiny redundant bands (|gain| < 0.15 dB) and polish surviving bands
    bool prunedAny = false;
    for (auto& b : bands) {
        if (b.active && std::abs(b.gain) < 0.15) {
            b.active = false;
            prunedAny = true;
        }
    }
    if (prunedAny) {
        runLmPasses(6);
    }

    // 6. Emit validated, ascending-frequency bands
    std::vector<PeqBandSpec> finalBands;
    finalBands.reserve(kMaxFitBands);
    for (const auto& b : bands) {
        if (!b.active || std::abs(b.gain) < 0.12) continue;
        PeqBandSpec spec = b.toSpec();
        if (!std::isfinite(spec.freqHz) || !std::isfinite(spec.gainDb) || !std::isfinite(spec.q)) continue;
        if (spec.freqHz < 15.0f || spec.q < 0.25f) continue;
        finalBands.push_back(spec);
    }

    std::sort(finalBands.begin(), finalBands.end(),
              [](const PeqBandSpec& a, const PeqBandSpec& b) { return a.freqHz < b.freqHz; });

    out.bandCount = static_cast<int>(finalBands.size());
    for (int i = 0; i < out.bandCount; ++i) {
        out.bands[static_cast<size_t>(i)] = finalBands[static_cast<size_t>(i)];
    }

    // Compute exact fit diagnostics
    double sqSum = 0.0, wSum = 0.0, maxErr = 0.0;
    for (int i = 0; i < kGridPoints; ++i) {
        const double fv = evalBankMagDb(out.bands.data(), out.bandCount, 1.0f, freqs[i], fs);
        out.fittedCurveDb[i] = static_cast<float>(fv);
        const double e = std::abs(fv - tgt[i]);
        sqSum += weights[i] * e * e;
        wSum += weights[i];
        if (!protectSpatialHf || freqs[i] <= 4500.0 || freqs[i] >= 7500.0) {
            maxErr = std::max(maxErr, e);
        }
    }
    out.rmsErrorDb = static_cast<float>(std::sqrt(sqSum / std::max(wSum, 1e-12)));
    out.maxErrorDb = static_cast<float>(maxErr);
    return out;
}

AutoEqFitResult AutoEqCalibrator::calibrateDirectCurve(const std::array<float, kGridPoints>& rawDeltaDb,
                                                       const AutoEqCalibrateOptions& opts) {
    std::array<double, kGridPoints> freqs{};
    std::array<double, kGridPoints> log2Freqs{};
    std::array<double, kGridPoints> raw{};
    std::array<double, kGridPoints> smoothed{};

    for (int i = 0; i < kGridPoints; ++i) {
        freqs[i] = gridFreqHz(i);
        log2Freqs[i] = std::log2(freqs[i]);
        raw[i] = std::isfinite(rawDeltaDb[i]) ? std::clamp(static_cast<double>(rawDeltaDb[i]), -18.0, 18.0) : 0.0;
    }

    // Continuous Gaussian smoothing -> midband anchor STRICTLY BEFORE HF taper/cap -> clamp
    smoothContinuousGaussian(raw, log2Freqs, smoothed);
    anchorMidband(smoothed, freqs);

    std::array<float, kGridPoints> finalTarget{};
    for (int i = 0; i < kGridPoints; ++i) {
        double v = smoothed[i];
        if (opts.protectSpatialHf) {
            v *= smoothHfTaper(freqs[i]);
        } else {
            const double hfPosCap = 8.0 - 5.5 * smoothstep(std::log(3500.0), std::log(5500.0), std::log(freqs[i]));
            if (v > hfPosCap) v = hfPosCap;
        }
        finalTarget[i] = static_cast<float>(std::clamp(v, -12.0, 8.0));
    }

    return fitCurveToPeq(finalTarget, opts.protectSpatialHf, opts.targetSampleRate);
}

AutoEqFitResult AutoEqCalibrator::calibrate(const RawAutoEqProfile& hp,
                                            const RawAutoEqProfile* sameRigHd650,
                                            const AutoEqCalibrateOptions& opts) {
    std::array<double, kGridPoints> freqs{};
    std::array<double, kGridPoints> log2Freqs{};
    std::array<double, kGridPoints> eHp{};

    for (int i = 0; i < kGridPoints; ++i) {
        freqs[i] = gridFreqHz(i);
        log2Freqs[i] = std::log2(freqs[i]);
        eHp[i] = evalBankMagDb(hp.bands.data(), hp.bandCount, 1.0f, freqs[i], kAuthoredFs);
    }
    // Step 1 (DSP Red Team C3): Anchor input curve individually to 300..3000 Hz = 0 dB!
    anchorMidband(eHp, freqs);

    auto makeAnchoredBassShelf = [&](double gainDb) {
        std::array<double, kGridPoints> s{};
        if (std::abs(gainDb) < 0.02) {
            s.fill(0.0);
            return s;
        }
        PeqBandSpec shelf{};
        shelf.enabled = true;
        shelf.type = 1; // LSC
        shelf.freqHz = 105.0f;
        shelf.gainDb = static_cast<float>(gainDb);
        shelf.q = 0.70f;
        for (int i = 0; i < kGridPoints; ++i) {
            s[i] = evalBandMagDb(shelf, freqs[i], kAuthoredFs);
        }
        anchorMidband(s, freqs);
        return s;
    };

    std::array<double, kGridPoints> delta{};
    bool usedHd650 = false;

    if (opts.targetMode == AutoEqTargetMode::Harman) {
        // Mode D: Harman consumer preference curve (AutoEq native target)
        for (int i = 0; i < kGridPoints; ++i) {
            delta[i] = std::min(8.0, eHp[i]);
        }
    } else if (opts.targetMode == AutoEqTargetMode::FlatDiffuseField) {
        // Mode E: Pure Diffuse Field studio monitor reference (peel full authored bass shelf, up to 10 dB for 8 dB IEMs!)
        const double peel = std::clamp(static_cast<double>(hp.targetBassDb), 0.0, 10.0);
        const auto bPeel = makeAnchoredBassShelf(peel);
        for (int i = 0; i < kGridPoints; ++i) {
            double v = eHp[i] - bPeel[i];
            double posCap = 8.0;
            if (hp.formFactor == HeadphoneFormFactor::Earbud) {
                posCap = 8.0 - 5.0 * smoothEarbudBassWeight(freqs[i]); // <= +3.0 dB below 100 Hz
            } else if (hp.formFactor == HeadphoneFormFactor::OverEar ||
                       hp.formFactor == HeadphoneFormFactor::OnEar) {
                posCap = 8.0 - 4.0 * smoothSubBassWeight(freqs[i]);    // <= +4.0 dB below 90 Hz
            } else {
                posCap = 8.0 - 2.0 * smoothSubBassWeight(freqs[i]);    // <= +6.0 dB below 90 Hz
            }
            if (v > posCap) v = posCap;
            delta[i] = v;
        }
    } else if (hp.formFactor == HeadphoneFormFactor::OverEar || hp.formFactor == HeadphoneFormFactor::OnEar) {
        if (sameRigHd650 != nullptr && sameRigHd650->bandCount > 0) {
            // Mode A: Exact same-rig HD 650 alignment
            usedHd650 = true;
            std::array<double, kGridPoints> eHd650{};
            for (int i = 0; i < kGridPoints; ++i) {
                eHd650[i] = evalBankMagDb(sameRigHd650->bands.data(), sameRigHd650->bandCount, 1.0f, freqs[i], kAuthoredFs);
            }
            anchorMidband(eHd650, freqs);

            const auto bRig = makeAnchoredBassShelf(std::clamp(static_cast<double>(hp.targetBassDb), 0.0, 12.0));
            for (int i = 0; i < kGridPoints; ++i) {
                const double dRaw = eHp[i] - eHd650[i];
                const double wSub = smoothSubBassWeight(freqs[i]);
                if (opts.keepSubBass) {
                    const double hHd650Lf = bRig[i] - eHd650[i];
                    const double rRolloff = std::max(0.0, -hHd650Lf) * wSub;
                    if (dRaw < 0.0) {
                        delta[i] = std::min(0.0, dRaw + rRolloff);
                    } else {
                        // Cap positive boost to +6 dB strictly in sub-bass, preserving +8 dB midrange dip fills!
                        const double posCap = 8.0 - 2.0 * wSub;
                        delta[i] = std::min(posCap, dRaw);
                    }
                } else {
                    delta[i] = std::min(8.0, dRaw);
                }
            }
        } else {
            // Mode B: Over-ear without same-rig HD 650 (e.g., Rtings B&K 5128 OE) -> zero cross-rig subtraction!
            const double peel = std::clamp(static_cast<double>(hp.targetBassDb) - 1.5, 0.0, 6.0);
            const auto bPeel = makeAnchoredBassShelf(peel);
            for (int i = 0; i < kGridPoints; ++i) {
                const double wSub = smoothSubBassWeight(freqs[i]);
                double v = eHp[i] - bPeel[i];
                // Smooth LF positive cap <= +4.0 dB below 90 Hz (prevents open-back driver overload!)
                const double posCap = 8.0 - 4.0 * wSub;
                if (v > posCap) v = posCap;
                delta[i] = v;
            }
        }
    } else if (hp.formFactor == HeadphoneFormFactor::Earbud) {
        // Mode C (Earbud): Unsealed earbuds leak heavily below 120 Hz -> never subtract HD 650, strict <= +3 dB LF cap
        const double peel = std::clamp(static_cast<double>(hp.targetBassDb) - 3.0, 0.0, 6.0);
        const auto bPeel = makeAnchoredBassShelf(peel);
        for (int i = 0; i < kGridPoints; ++i) {
            const double wEb = smoothEarbudBassWeight(freqs[i]);
            double v = eHp[i] - bPeel[i];
            const double posCap = 8.0 - 5.0 * wEb; // <= +3.0 dB below 100 Hz
            if (v > posCap) v = posCap;
            delta[i] = v;
        }
    } else {
        // Mode C (In-Ear): Never subtract OE HD 650! Peel excess room shelf down to clean +3.0 dB DF/JM-1 warmth
        const double peel = std::clamp(static_cast<double>(hp.targetBassDb) - 3.0, 0.0, 6.0);
        const auto bPeel = makeAnchoredBassShelf(peel);
        for (int i = 0; i < kGridPoints; ++i) {
            const double wSub = smoothSubBassWeight(freqs[i]);
            double v = eHp[i] - bPeel[i];
            const double posCap = 8.0 - 2.0 * wSub; // <= +6.0 dB sub-bass cap
            if (v > posCap) v = posCap;
            delta[i] = v;
        }
    }

    // Step 2: Continuous Gaussian smoothing (1/6 oct -> 1/2 oct, zero cliff at 4.5 kHz!)
    std::array<double, kGridPoints> smoothed{};
    smoothContinuousGaussian(delta, log2Freqs, smoothed);

    // Step 3 (DSP Red Team C2): Anchor 300..3000 Hz mean STRICTLY BEFORE HF taper / cap!
    anchorMidband(smoothed, freqs);

    // Step 4: HF spatial localization protection & final safety clamp
    std::array<float, kGridPoints> finalTarget{};
    for (int i = 0; i < kGridPoints; ++i) {
        double v = smoothed[i];
        if (opts.protectSpatialHf) {
            v *= smoothHfTaper(freqs[i]);
        } else {
            // Smooth positive cap (+8 dB @ 3.5 kHz -> +2.5 dB @ 5.5 kHz): allows taming 8 kHz sibilance cuts!
            const double hfPosCap = 8.0 - 5.5 * smoothstep(std::log(3500.0), std::log(5500.0), std::log(freqs[i]));
            if (v > hfPosCap) v = hfPosCap;
        }
        finalTarget[i] = static_cast<float>(std::clamp(v, -12.0, 8.0));
    }

    AutoEqFitResult result = fitCurveToPeq(finalTarget, opts.protectSpatialHf, opts.targetSampleRate);
    result.usedSameRigHd650 = usedHd650;
    return result;
}

}  // namespace spatial
