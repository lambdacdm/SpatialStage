#include "dsp/eq_bank.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <sstream>

#if defined(_M_X64) || defined(__x86_64__) || defined(__SSE2__) || (defined(_M_IX86_FP) && _M_IX86_FP >= 2)
#define SPATIALSTAGE_HAS_SSE2 1
#include <emmintrin.h>
#else
#define SPATIALSTAGE_HAS_SSE2 0
#endif

#if !defined(_MSC_VER)
#pragma STDC FP_CONTRACT OFF
#endif

namespace spatial {

namespace {
constexpr double kPi = 3.14159265358979323846;

inline double sanitizeSampleRate(double sampleRate) noexcept {
    if (!std::isfinite(sampleRate)) return 48000.0;
    return std::clamp(sampleRate, 22050.0, 384000.0);
}

uint64_t fnv1aHash(const void* data, size_t len, uint64_t seed = 14695981039346656037ULL) noexcept {
    const auto* p = static_cast<const uint8_t*>(data);
    uint64_t h = seed;
    for (size_t i = 0; i < len; ++i) {
        h ^= p[i];
        h *= 1099511628211ULL;
    }
    return h;
}
}  // namespace

EqBank::LoudnessGrid EqBank::buildLoudnessGrid(double sampleRate) noexcept {
    // Exact analog s-domain ITU-R BS.1770-4 K-weighting * IEC 60268-1 music program spectral envelope
    // across 128 log-spaced points (sample-rate invariant across 44.1 / 48 / 96 / 192 kHz!).
    LoudnessGrid grid{};
    const double fs = sanitizeSampleRate(sampleRate);
    const double fMin = 20.0;
    const double fMax = std::min(20000.0, fs * 0.45);
    const double logMin = std::log(fMin);
    const double logMax = std::log(std::max(fMax, fMin * 2.0));

    // BS.1770-4 Stage 1 (pre-filter head shelf) & Stage 2 (RLB high-pass) analog prototypes
    constexpr double kDbShelf = 3.999843853973347;
    constexpr double kF0Shelf = 1681.974450955533;
    constexpr double kQShelf  = 0.7071752369554196;
    const double vH = std::pow(10.0, kDbShelf / 20.0);
    const double vB = std::pow(vH, 0.4996667741545416);

    constexpr double kF1Hpf = 38.13547087602444;
    constexpr double kQHpf  = 0.5003270373238773;

    double wSum = 0.0;
    for (int i = 0; i < kLoudnessGridPoints; ++i) {
        const double t = static_cast<double>(i) / static_cast<double>(kLoudnessGridPoints - 1);
        const double f = std::exp(logMin + (logMax - logMin) * t);
        grid.tanHalf[static_cast<size_t>(i)] = std::tan(kPi * f / fs);

        // Stage 1 |H1(jf)|^2
        const double u = f / kF0Shelf;
        const double u2 = u * u;
        const double n1Re = 1.0 - vH * u2;
        const double n1Im = (vB * u) / kQShelf;
        const double d1Re = 1.0 - u2;
        const double d1Im = u / kQShelf;
        const double h1Sq = (n1Re * n1Re + n1Im * n1Im) / std::max(d1Re * d1Re + d1Im * d1Im, 1e-24);

        // Stage 2 |H2(jf)|^2
        const double v = f / kF1Hpf;
        const double v2 = v * v;
        const double d2Re = 1.0 - v2;
        const double d2Im = v / kQHpf;
        const double h2Sq = (v2 * v2) / std::max(d2Re * d2Re + d2Im * d2Im, 1e-24);

        // IEC 60268-1 / commercial music tilt on log-f pink grid (prevents >4 kHz over-weighting!)
        const double pMusic = 1.0 / ((1.0 + (40.0 / f) * (40.0 / f)) * (1.0 + (f / 2000.0) * (f / 2000.0)));
        const double w = h1Sq * h2Sq * pMusic;
        grid.weights[static_cast<size_t>(i)] = w;
        wSum += w;
    }
    const double invSum = (wSum > 1e-24) ? (1.0 / wSum) : (1.0 / static_cast<double>(kLoudnessGridPoints));
    for (double& w : grid.weights) {
        w *= invSum;
    }
    return grid;
}

const EqBank::LoudnessGrid* EqBank::getCachedStdLoudnessGrid(double sampleRate) noexcept {
    const double fs = sanitizeSampleRate(sampleRate);
    // Lock-free, thread-safe C++11 magic-static cache for all standard audio sample rates
    if (fs == 48000.0)  { static const LoudnessGrid g = buildLoudnessGrid(48000.0);  return &g; }
    if (fs == 44100.0)  { static const LoudnessGrid g = buildLoudnessGrid(44100.0);  return &g; }
    if (fs == 96000.0)  { static const LoudnessGrid g = buildLoudnessGrid(96000.0);  return &g; }
    if (fs == 192000.0) { static const LoudnessGrid g = buildLoudnessGrid(192000.0); return &g; }
    if (fs == 88200.0)  { static const LoudnessGrid g = buildLoudnessGrid(88200.0);  return &g; }
    if (fs == 176400.0) { static const LoudnessGrid g = buildLoudnessGrid(176400.0); return &g; }
    return nullptr;
}

const EqBank::LoudnessGrid* EqBank::getLoudnessGrid(double sampleRate, LoudnessGrid& stackFallback) noexcept {
    if (const LoudnessGrid* g = getCachedStdLoudnessGrid(sampleRate)) return g;
    stackFallback = buildLoudnessGrid(sanitizeSampleRate(sampleRate));
    return &stackFallback;
}

void EqBank::prepare(double sampleRate) {
    sampleRate_ = sanitizeSampleRate(sampleRate);
    preampAlpha_ = 1.0f - std::exp(-1.0f / static_cast<float>(std::max(1.0, sampleRate_ * 0.010)));
    coeffAlpha_  = 1.0 - std::exp(-1.0 / std::max(1.0, sampleRate_ * 0.008));
    // Warm up static loudness grid for this sample rate off RT path
    LoudnessGrid tmpFallback{};
    (void)getLoudnessGrid(sampleRate_, tmpFallback);
    lastParamHash_ = 0;
    hashValid_ = false;
    reset();
}

void EqBank::rebuildActiveList() noexcept {
    activeCount_ = 0;
    const int n = std::clamp(numActive_, 0, kMaxSections);
    for (int s = 0; s < n; ++s) {
        if (sections_[static_cast<size_t>(s)].running) {
            activeList_[static_cast<size_t>(activeCount_++)] = s;
        }
    }
    anyRunning_ = (activeCount_ > 0);
}

void EqBank::reset() noexcept {
    for (auto& ch : state_) {
        for (auto& s : ch) s.reset();
    }
    const int n = std::clamp(numActive_, 0, kMaxSections);
    for (int s = 0; s < kMaxSections; ++s) {
        auto& c = sections_[static_cast<size_t>(s)];
        c.cG = c.g;
        c.cK = c.k;
        c.m0 = c.tM0;
        c.m1 = c.tM1;
        c.m2 = c.tM2;
        if (s < n && c.active && c.cG > 0.0) {
            c.a1 = 1.0 / (1.0 + c.cG * (c.cG + c.cK));
            c.a2 = c.cG * c.a1;
            c.a3 = c.cG * c.a2;
            c.running = true;
        } else {
            c.a1 = c.a2 = c.a3 = 0.0;
            c.running = false;
        }
        c.settled = true;
    }
    rebuildActiveList();
    allSettled_ = true;
    smoothPreamp_ = enabled_ ? autoPreampGain_ : 1.0f;
    preampSettled_ = true;
}

void EqBank::makeSvfUnityTarget(SvfCoeffs& c, bool snap) const noexcept {
    c.active = false;
    c.gainDb = 0.0f;
    c.tM0 = 1.0;
    c.tM1 = 0.0;
    c.tM2 = 0.0;
    if (snap || !c.running || c.cG <= 0.0) {
        c.running = false;
        c.settled = true;
        c.a1 = c.a2 = c.a3 = 0.0;
        c.m0 = 1.0; c.m1 = 0.0; c.m2 = 0.0;
        c.g = 0.0; c.k = 1.0;
        c.cG = 0.0; c.cK = 1.0;
    } else {
        // Hold current cG/cK while smoothly gliding m0/m1/m2 -> (1, 0, 0) (zero 0-dB crossing click!)
        c.g = c.cG;
        c.k = c.cK;
        c.settled = false;
    }
}

void EqBank::makeSvfStatic(SvfCoeffs& c, int type, float freqHz, float gainDb, float q,
                           double sampleRate, bool snap) noexcept {
    // Defensive NaN/Inf/domain guard (C++ std::clamp(NaN, lo, hi) returns NaN and would permanently latch SVF!)
    if (!std::isfinite(freqHz) || !std::isfinite(gainDb) || !std::isfinite(q) || freqHz <= 0.0f || q <= 0.0f) {
        c.active = false;
        c.gainDb = 0.0f;
        c.tM0 = 1.0; c.tM1 = 0.0; c.tM2 = 0.0;
        c.running = false;
        c.settled = true;
        c.a1 = c.a2 = c.a3 = 0.0;
        c.m0 = 1.0; c.m1 = 0.0; c.m2 = 0.0;
        c.g = 0.0; c.k = 1.0;
        c.cG = 0.0; c.cK = 1.0;
        return;
    }
    c.type = type;
    c.freqHz = std::clamp(freqHz, 15.0f, static_cast<float>(sampleRate * 0.45));
    c.gainDb = std::clamp(gainDb, -18.0f, 18.0f);
    c.q = std::clamp(q, 0.25f, 16.0f);

    if (std::abs(c.gainDb) < 0.02f) {
        c.active = false;
        c.gainDb = 0.0f;
        c.tM0 = 1.0; c.tM1 = 0.0; c.tM2 = 0.0;
        if (snap || !c.running || c.cG <= 0.0) {
            c.running = false;
            c.settled = true;
            c.a1 = c.a2 = c.a3 = 0.0;
            c.m0 = 1.0; c.m1 = 0.0; c.m2 = 0.0;
            c.g = 0.0; c.k = 1.0;
            c.cG = 0.0; c.cK = 1.0;
        } else {
            c.g = c.cG;
            c.k = c.cK;
            c.settled = false;
        }
        return;
    }

    const bool wasRunning = c.running && c.cG > 0.0;
    c.active = true;
    const double A = std::pow(10.0, static_cast<double>(c.gainDb) / 40.0);
    const double gBase = std::tan(kPi * static_cast<double>(c.freqHz) / sampleRate);

    if (type == 0) {
        // Bell / Peaking (Cytomic TPT SVF)
        c.g = gBase;
        c.k = 1.0 / (static_cast<double>(c.q) * A);
        c.tM0 = 1.0;
        c.tM1 = c.k * (A * A - 1.0);
        c.tM2 = 0.0;
    } else if (type == 1) {
        // Low Shelf
        c.g = gBase / std::sqrt(A);
        c.k = 1.0 / static_cast<double>(c.q);
        c.tM0 = 1.0;
        c.tM1 = c.k * (A - 1.0);
        c.tM2 = A * A - 1.0;
    } else {
        // High Shelf
        c.g = gBase * std::sqrt(A);
        c.k = 1.0 / static_cast<double>(c.q);
        c.tM0 = A * A;
        c.tM1 = c.k * (1.0 - A) * A;
        c.tM2 = 1.0 - A * A;
    }

    if (snap || !wasRunning) {
        // Brand-new or snapped band: start cleanly at target g/k (and if turning on live from idle,
        // glide m0/m1/m2 from unity (1,0,0) -> target over ~8 ms so zero click!)
        c.cG = c.g;
        c.cK = c.k;
        c.a1 = 1.0 / (1.0 + c.cG * (c.cG + c.cK));
        c.a2 = c.cG * c.a1;
        c.a3 = c.cG * c.a2;
        if (snap) {
            c.m0 = c.tM0;
            c.m1 = c.tM1;
            c.m2 = c.tM2;
            c.settled = true;
        } else {
            c.m0 = 1.0;
            c.m1 = 0.0;
            c.m2 = 0.0;
            c.settled = false;
        }
        c.running = true;
    } else {
        c.running = true;
        c.settled = (std::abs(c.cG - c.g) < 1e-7 * std::max(c.g, 1e-6) &&
                     std::abs(c.cK - c.k) < 1e-6 &&
                     std::abs(c.m0 - c.tM0) < 1e-6 &&
                     std::abs(c.m1 - c.tM1) < 1e-6 &&
                     std::abs(c.m2 - c.tM2) < 1e-6);
        if (c.settled) {
            c.cG = c.g; c.cK = c.k;
            c.m0 = c.tM0; c.m1 = c.tM1; c.m2 = c.tM2;
            c.a1 = 1.0 / (1.0 + c.cG * (c.cG + c.cK));
            c.a2 = c.cG * c.a1;
            c.a3 = c.cG * c.a2;
        }
    }
}

void EqBank::makeSvf(SvfCoeffs& c, int type, float freqHz, float gainDb, float q, bool snap) const noexcept {
    makeSvfStatic(c, type, freqHz, gainDb, q, sampleRate_, snap);
}

double EqBank::evalSectionsMagSqAtTanHalf(const SvfCoeffs* sections, int numSections, double tanHalf) noexcept {
    double totalMag2 = 1.0;
    const double om = tanHalf;
    const double om2 = om * om;
    for (int s = 0; s < numSections; ++s) {
        const auto& c = sections[s];
        if (!c.active) continue;
        const double g2 = c.g * c.g;
        const double dRe = g2 - om2;
        const double dIm = c.g * c.k * om;
        const double dMag2 = dRe * dRe + dIm * dIm;
        if (dMag2 < 1e-24) continue;
        const double nRe = c.tM0 * dRe + c.tM2 * g2;
        const double nIm = c.tM0 * dIm + c.tM1 * c.g * om;
        totalMag2 *= std::max((nRe * nRe + nIm * nIm) / dMag2, 1e-12);
    }
    return totalMag2;
}

double EqBank::evalMagSqAtTanHalf(double tanHalf) const noexcept {
    if (!enabled_ || numActive_ == 0 || !anyActive_) return 1.0;
    return evalSectionsMagSqAtTanHalf(sections_.data(), numActive_, tanHalf);
}

float EqBank::evalMagnitudeDb(float freqHz) const noexcept {
    if (!enabled_ || numActive_ == 0 || !anyActive_ || !std::isfinite(freqHz) || freqHz <= 0.0f) return 0.0f;
    const double fClamped = std::clamp(static_cast<double>(freqHz), 1.0, sampleRate_ * 0.495);
    const double tanHalf = std::tan(kPi * fClamped / sampleRate_);
    return static_cast<float>(10.0 * std::log10(std::max(evalMagSqAtTanHalf(tanHalf), 1e-12)));
}

void EqBank::computeAutoPreamp(float userPreampDb) noexcept {
    double maxPeakSq = 1.0;
    if (anyActive_) {
        LoudnessGrid stackGrid{};
        const LoudnessGrid* grid = getLoudnessGrid(sampleRate_, stackGrid);
        for (int i = 0; i < kLoudnessGridPoints; ++i) {
            const double m2 = evalMagSqAtTanHalf(grid->tanHalf[static_cast<size_t>(i)]);
            if (m2 > maxPeakSq) maxPeakSq = m2;
        }
        // Also evaluate exact center frequency of every active section so narrow high-Q peaks are never missed!
        for (int s = 0; s < numActive_; ++s) {
            if (!sections_[static_cast<size_t>(s)].active) continue;
            const double fClamped = std::clamp(static_cast<double>(sections_[static_cast<size_t>(s)].freqHz),
                                               1.0, sampleRate_ * 0.495);
            const double m2 = evalMagSqAtTanHalf(std::tan(kPi * fClamped / sampleRate_));
            if (m2 > maxPeakSq) maxPeakSq = m2;
        }
    }
    const float maxPeakDb = static_cast<float>(10.0 * std::log10(std::max(maxPeakSq, 1.0)));
    autoBasePreampDb_ = -maxPeakDb;
    const float safeUser = std::isfinite(userPreampDb) ? std::clamp(userPreampDb, -12.0f, 12.0f) : 0.0f;
    autoPreampDb_ = std::clamp(autoBasePreampDb_ + safeUser, -24.0f, 12.0f);
    autoPreampGain_ = std::pow(10.0f, autoPreampDb_ / 20.0f);
}

void EqBank::evalHpCalLoudnessPreamp(const SvfCoeffs* sections, int numSections, bool anyActive,
                                     double sampleRate, float userPreampDb,
                                     float& outBaseDb, float& outTotalDb) noexcept {
    const float safeUser = std::isfinite(userPreampDb) ? std::clamp(userPreampDb, -12.0f, 12.0f) : 0.0f;
    if (!anyActive) {
        outBaseDb = 0.0f;
        outTotalDb = safeUser;
        return;
    }

    const double fs = sanitizeSampleRate(sampleRate);
    LoudnessGrid stackGrid{};
    const LoudnessGrid* grid = getLoudnessGrid(fs, stackGrid);

    double weightedEnergy = 0.0;
    double maxPeakSq = 1.0;
    for (int i = 0; i < kLoudnessGridPoints; ++i) {
        const double m2 = evalSectionsMagSqAtTanHalf(sections, numSections, grid->tanHalf[static_cast<size_t>(i)]);
        weightedEnergy += grid->weights[static_cast<size_t>(i)] * m2;
        if (m2 > maxPeakSq) maxPeakSq = m2;
    }
    // Check exact active section centers so narrow high-Q peaks are bounded by peak-headroom ceiling
    for (int s = 0; s < numSections; ++s) {
        if (!sections[s].active) continue;
        const double fClamped = std::clamp(static_cast<double>(sections[s].freqHz), 1.0, fs * 0.495);
        const double m2 = evalSectionsMagSqAtTanHalf(sections, numSections, std::tan(kPi * fClamped / fs));
        if (m2 > maxPeakSq) maxPeakSq = m2;
    }

    const float gLoudDb = static_cast<float>(10.0 * std::log10(std::max(weightedEnergy, 1e-12)));
    const float maxPeakDb = static_cast<float>(10.0 * std::log10(std::max(maxPeakSq, 1.0)));

    // Equal-loudness parity (-gLoudDb) paired with a +3.0 dB soft peak-headroom guard so
    // realistic curves (HD 490 Pro, XM5, etc.) stay within +-0.2 dB LUFS while extreme +7..+12 dB
    // bass/treble boosts never cause audible limiter pumping!
    constexpr float kMaxAutoNetPeakDb = 3.0f;
    float autoLoudDb = std::clamp(-gLoudDb, -24.0f, 4.0f);
    autoLoudDb = std::min(autoLoudDb, kMaxAutoNetPeakDb - maxPeakDb);
    autoLoudDb = std::clamp(autoLoudDb, -24.0f, 4.0f);

    outBaseDb = autoLoudDb;
    outTotalDb = std::clamp(autoLoudDb + safeUser, -24.0f, 12.0f);
}

void EqBank::makeSvfMagEvalStatic(SvfMagEval& c, int type, float freqHz, float gainDb, float q,
                                  double sampleRate) noexcept {
    c = SvfMagEval{};
    if (!std::isfinite(freqHz) || !std::isfinite(gainDb) || !std::isfinite(q) || freqHz <= 0.0f || q <= 0.0f) {
        return;
    }
    const float fc = std::clamp(freqHz, 15.0f, static_cast<float>(sampleRate * 0.45));
    const float gn = std::clamp(gainDb, -18.0f, 18.0f);
    const float qv = std::clamp(q, 0.25f, 16.0f);
    if (std::abs(gn) < 0.02f) return;

    c.active = true;
    c.freqHz = fc;
    const double A = std::pow(10.0, static_cast<double>(gn) / 40.0);
    const double gBase = std::tan(kPi * static_cast<double>(fc) / sampleRate);
    if (type == 0) {
        c.g = gBase;
        c.k = 1.0 / (static_cast<double>(qv) * A);
        c.tM0 = 1.0;
        c.tM1 = c.k * (A * A - 1.0);
        c.tM2 = 0.0;
    } else if (type == 1) {
        c.g = gBase / std::sqrt(A);
        c.k = 1.0 / static_cast<double>(qv);
        c.tM0 = 1.0;
        c.tM1 = c.k * (A - 1.0);
        c.tM2 = A * A - 1.0;
    } else {
        c.g = gBase * std::sqrt(A);
        c.k = 1.0 / static_cast<double>(qv);
        c.tM0 = A * A;
        c.tM1 = c.k * (1.0 - A) * A;
        c.tM2 = 1.0 - A * A;
    }
}

double EqBank::evalMagEvalsMagSqAtTanHalf(const SvfMagEval* sections, int numSections, double tanHalf) noexcept {
    double totalMag2 = 1.0;
    const double om = tanHalf;
    const double om2 = om * om;
    for (int s = 0; s < numSections; ++s) {
        const auto& c = sections[s];
        if (!c.active) continue;
        const double g2 = c.g * c.g;
        const double dRe = g2 - om2;
        const double dIm = c.g * c.k * om;
        const double dMag2 = dRe * dRe + dIm * dIm;
        if (dMag2 < 1e-24) continue;
        const double nRe = c.tM0 * dRe + c.tM2 * g2;
        const double nIm = c.tM0 * dIm + c.tM1 * c.g * om;
        totalMag2 *= std::max((nRe * nRe + nIm * nIm) / dMag2, 1e-12);
    }
    return totalMag2;
}

void EqBank::evalMagEvalsLoudnessPreamp(const SvfMagEval* sections, int numSections, bool anyActive,
                                        double sampleRate, float userPreampDb,
                                        float& outBaseDb, float& outTotalDb) noexcept {
    const float safeUser = std::isfinite(userPreampDb) ? std::clamp(userPreampDb, -12.0f, 12.0f) : 0.0f;
    if (!anyActive) {
        outBaseDb = 0.0f;
        outTotalDb = safeUser;
        return;
    }

    const double fs = sanitizeSampleRate(sampleRate);
    auto evalWithGrid = [&](const LoudnessGrid* grid) noexcept {
        double weightedEnergy = 0.0;
        double maxPeakSq = 1.0;
        for (int i = 0; i < kLoudnessGridPoints; ++i) {
            const double m2 = evalMagEvalsMagSqAtTanHalf(sections, numSections, grid->tanHalf[static_cast<size_t>(i)]);
            weightedEnergy += grid->weights[static_cast<size_t>(i)] * m2;
            if (m2 > maxPeakSq) maxPeakSq = m2;
        }
        for (int s = 0; s < numSections; ++s) {
            if (!sections[s].active) continue;
            const double fClamped = std::clamp(static_cast<double>(sections[s].freqHz), 1.0, fs * 0.495);
            const double m2 = evalMagEvalsMagSqAtTanHalf(sections, numSections, std::tan(kPi * fClamped / fs));
            if (m2 > maxPeakSq) maxPeakSq = m2;
        }

        const float gLoudDb = static_cast<float>(10.0 * std::log10(std::max(weightedEnergy, 1e-12)));
        const float maxPeakDb = static_cast<float>(10.0 * std::log10(std::max(maxPeakSq, 1.0)));

        constexpr float kMaxAutoNetPeakDb = 3.0f;
        float autoLoudDb = std::clamp(-gLoudDb, -24.0f, 4.0f);
        autoLoudDb = std::min(autoLoudDb, kMaxAutoNetPeakDb - maxPeakDb);
        autoLoudDb = std::clamp(autoLoudDb, -24.0f, 4.0f);

        outBaseDb = autoLoudDb;
        outTotalDb = std::clamp(autoLoudDb + safeUser, -24.0f, 12.0f);
    };

    if (const LoudnessGrid* stdGrid = getCachedStdLoudnessGrid(fs)) {
        evalWithGrid(stdGrid);
        return;
    }
    // Cold fallback for non-standard sample rates only (keeps standard-SR RT stack < 2 KB!)
    const LoudnessGrid customGrid = buildLoudnessGrid(fs);
    evalWithGrid(&customGrid);
}

void EqBank::computeHpCalLoudnessPreamp(float userPreampDb) noexcept {
    evalHpCalLoudnessPreamp(sections_.data(), numActive_, anyActive_, sampleRate_, userPreampDb,
                            autoBasePreampDb_, autoPreampDb_);
    autoPreampGain_ = std::pow(10.0f, autoPreampDb_ / 20.0f);
}

float EqBank::updateFromParams(const SpatialParams& params) noexcept {
    // Field-by-field FNV-1a hash (avoids indeterminate struct padding bytes in PeqBandSpec!)
    const float safeUserPre = std::isfinite(params.eqUserPreampDb)
        ? std::clamp(params.eqUserPreampDb, -12.0f, 12.0f) : 0.0f;
    uint64_t h = fnv1aHash(&params.eqEnabled, sizeof(params.eqEnabled));
    h = fnv1aHash(&params.useCustomPeq, sizeof(params.useCustomPeq), h);
    h = fnv1aHash(&params.eqStrength, sizeof(params.eqStrength), h);
    h = fnv1aHash(&params.bassShelfDb, sizeof(params.bassShelfDb), h);
    h = fnv1aHash(&params.trebleShelfDb, sizeof(params.trebleShelfDb), h);
    h = fnv1aHash(&safeUserPre, sizeof(safeUserPre), h);
    h = fnv1aHash(params.graphicGainsDb, sizeof(params.graphicGainsDb), h);
    const int nClamped = std::clamp(params.customPeqCount, 0, kMaxCustomPeqBands);
    h = fnv1aHash(&nClamped, sizeof(nClamped), h);
    for (int i = 0; i < nClamped; ++i) {
        const auto& b = params.customPeq[i];
        h = fnv1aHash(&b.enabled, sizeof(b.enabled), h);
        h = fnv1aHash(&b.type, sizeof(b.type), h);
        h = fnv1aHash(&b.freqHz, sizeof(b.freqHz), h);
        h = fnv1aHash(&b.gainDb, sizeof(b.gainDb), h);
        h = fnv1aHash(&b.q, sizeof(b.q), h);
    }

    if (hashValid_ && h == lastParamHash_) return autoPreampDb_;
    const bool wasEnabled = enabled_;
    const int prevNumActive = numActive_;
    bool prevSecActive[kMaxSections] = {};
    for (int s = 0; s < prevNumActive && s < kMaxSections; ++s) {
        prevSecActive[s] = sections_[static_cast<size_t>(s)].active;
    }
    lastParamHash_ = h;
    hashValid_ = true;

    enabled_ = params.eqEnabled;
    numActive_ = 0;
    anyActive_ = false;
    if (!enabled_) {
        activeCount_ = 0;
        anyRunning_ = false;
        allSettled_ = true;
        autoBasePreampDb_ = 0.0f;
        autoPreampDb_ = 0.0f;
        autoPreampGain_ = 1.0f;
        preampSettled_ = (smoothPreamp_ == 1.0f);
        return 0.0f;
    }

    const float strength = std::isfinite(params.eqStrength) ? std::clamp(params.eqStrength, 0.0f, 1.0f) : 1.0f;
    int idx = 0;

    if (params.useCustomPeq) {
        for (int i = 0; i < nClamped && idx < kMaxSections - 2; ++i) {
            const auto& b = params.customPeq[i];
            if (!b.enabled) continue;
            // High-frequency guardrail (>5 kHz cap Q <= 2.5 on positive boosts)
            float qUse = b.q;
            float gUse = b.gainDb * strength;
            if (b.freqHz > 5000.0f && gUse > 0.0f && qUse > 2.5f) {
                qUse = 2.5f;
            }
            makeSvf(sections_[static_cast<size_t>(idx++)], b.type, b.freqHz, gUse, qUse, !wasEnabled);
        }
    } else {
        // 10-band octave Graphic EQ (Q = 1.41)
        for (int i = 0; i < kNumGraphicEqBands && idx < kMaxSections - 2; ++i) {
            makeSvf(sections_[static_cast<size_t>(idx++)], 0, kGraphicEqFreqs[i],
                    params.graphicGainsDb[i] * strength, 1.41f, !wasEnabled);
        }
    }

    // Macro Bass Shelf (105 Hz) & Treble Shelf (5000 Hz) at fixed indices so dragging across
    // +-0.02 dB never flaps numActive_ or resets graphic/PEQ SVF states (zero click!), and
    // scaled linearly by eqStrength to match preview exactly.
    if (idx + 2 <= kMaxSections) {
        makeSvf(sections_[static_cast<size_t>(idx++)], 1, 105.0f, params.bassShelfDb * strength, 0.707f, !wasEnabled);
        makeSvf(sections_[static_cast<size_t>(idx++)], 2, 5000.0f, params.trebleShelfDb * strength, 0.707f, !wasEnabled);
    }

    numActive_ = idx;
    allSettled_ = true;
    for (int s = 0; s < numActive_; ++s) {
        if (sections_[static_cast<size_t>(s)].active) anyActive_ = true;
        if (!sections_[static_cast<size_t>(s)].settled) allSettled_ = false;
    }
    rebuildActiveList();
    if (!wasEnabled || numActive_ != prevNumActive) {
        for (auto& ch : state_) {
            for (auto& s : ch) s.reset();
        }
    } else {
        for (int s = 0; s < numActive_; ++s) {
            if (!prevSecActive[s] && sections_[static_cast<size_t>(s)].active && !sections_[static_cast<size_t>(s)].running) {
                for (auto& ch : state_) ch[static_cast<size_t>(s)].reset();
            }
        }
    }
    computeAutoPreamp(safeUserPre);
    preampSettled_ = (smoothPreamp_ == autoPreampGain_);
    return autoPreampDb_;
}

float EqBank::updateFromHpCalParams(const SpatialParams& params) noexcept {
    return updateFromHpCalParams(params, params.hpCalEqEnabled, false, false, 0.0f);
}

float EqBank::updateFromHpCalParams(const SpatialParams& params, bool effectiveEnabled, bool snapPreamp,
                                    bool useExternalPreamp, float externalPreampDb) noexcept {
    return updateFromPeqSlots(params.hpCalPeq, params.hpCalPeqCount, params.hpCalEqStrength,
                              params.hpCalUserPreampDb, effectiveEnabled, snapPreamp,
                              useExternalPreamp, externalPreampDb);
}

float EqBank::updateFromPeqSlots(const PeqBandSpec* bands, int count, float strengthIn,
                                 float userPreampDb, bool effectiveEnabled, bool snapPreamp,
                                 bool useExternalPreamp, float externalPreampDb) noexcept {
    const int nClamped = bands ? std::clamp(count, 0, kMaxCustomPeqBands) : 0;
    float safeUserPre = std::isfinite(userPreampDb) ? std::clamp(userPreampDb, -12.0f, 12.0f) : 0.0f;
    if (safeUserPre == 0.0f) safeUserPre = 0.0f; // Canonicalize -0.0f -> +0.0f for FNV-1a hash
    float safeExtPre = std::isfinite(externalPreampDb) ? std::clamp(externalPreampDb, -24.0f, 12.0f) : 0.0f;
    if (safeExtPre == 0.0f) safeExtPre = 0.0f;
    float safeStr = std::isfinite(strengthIn) ? std::clamp(strengthIn, 0.0f, 1.0f) : 1.0f;
    if (safeStr == 0.0f) safeStr = 0.0f;
    uint64_t h = fnv1aHash(&effectiveEnabled, sizeof(effectiveEnabled));
    h = fnv1aHash(&safeStr, sizeof(safeStr), h);
    h = fnv1aHash(&safeUserPre, sizeof(safeUserPre), h);
    h = fnv1aHash(&useExternalPreamp, sizeof(useExternalPreamp), h);
    h = fnv1aHash(&safeExtPre, sizeof(safeExtPre), h);
    h = fnv1aHash(&nClamped, sizeof(nClamped), h);
    for (int i = 0; i < nClamped; ++i) {
        const auto& b = bands[i];
        h = fnv1aHash(&b.enabled, sizeof(b.enabled), h);
        h = fnv1aHash(&b.type, sizeof(b.type), h);
        h = fnv1aHash(&b.freqHz, sizeof(b.freqHz), h);
        h = fnv1aHash(&b.gainDb, sizeof(b.gainDb), h);
        h = fnv1aHash(&b.q, sizeof(b.q), h);
    }

    if (hashValid_ && h == lastParamHash_) {
        if (snapPreamp) {
            smoothPreamp_ = enabled_ ? autoPreampGain_ : 1.0f;
            preampSettled_ = true;
            for (int s = 0; s < numActive_; ++s) {
                auto& c = sections_[static_cast<size_t>(s)];
                c.cG = c.g; c.cK = c.k;
                c.m0 = c.tM0; c.m1 = c.tM1; c.m2 = c.tM2;
                c.running = c.active && (c.cG > 0.0);
                c.settled = true;
                if (c.running) {
                    c.a1 = 1.0 / (1.0 + c.cG * (c.cG + c.cK));
                    c.a2 = c.cG * c.a1;
                    c.a3 = c.cG * c.a2;
                }
            }
            rebuildActiveList();
            allSettled_ = true;
        }
        return autoPreampDb_;
    }
    const bool wasEnabled = enabled_;
    lastParamHash_ = h;
    hashValid_ = true;

    enabled_ = effectiveEnabled;
    anyActive_ = false;
    // Allow zero-band identity models (e.g. HD 650) to still honor non-zero user/external Preamp!
    const float preCheck = useExternalPreamp ? safeExtPre : safeUserPre;
    if (!enabled_ || (nClamped == 0 && std::abs(preCheck) <= 0.01f)) {
        enabled_ = false;
        numActive_ = 0;
        activeCount_ = 0;
        anyRunning_ = false;
        allSettled_ = true;
        autoBasePreampDb_ = 0.0f;
        autoPreampDb_ = 0.0f;
        autoPreampGain_ = 1.0f;
        if (snapPreamp) smoothPreamp_ = 1.0f;
        preampSettled_ = (smoothPreamp_ == 1.0f);
        return 0.0f;
    }

    const float strength = safeStr;
    const bool hardSnap = snapPreamp || !wasEnabled;
    // Fixed 1:1 slot mapping [0..kMaxCustomPeqBands-1]: NEVER compact disabled bands or wipe untouched SVFs!
    numActive_ = kMaxCustomPeqBands;
    allSettled_ = true;
    for (int i = 0; i < kMaxCustomPeqBands; ++i) {
        auto& dst = sections_[static_cast<size_t>(i)];
        const bool prevRun = dst.running;
        if (i < nClamped && bands[i].enabled) {
            const auto& b = bands[i];
            // Preserve authentic AutoEq / Pro-Q band Q without hidden HF clamping!
            makeSvf(dst, b.type, b.freqHz, b.gainDb * strength, b.q, hardSnap);
            if (!prevRun && dst.running) {
                for (auto& ch : state_) ch[static_cast<size_t>(i)].reset();
            }
        } else {
            makeSvfUnityTarget(dst, hardSnap);
        }
        if (dst.active) anyActive_ = true;
        if (!dst.settled) allSettled_ = false;
    }
    rebuildActiveList();

    if (hardSnap) {
        for (auto& ch : state_) {
            for (auto& s : ch) s.reset();
        }
    }
    if (useExternalPreamp) {
        autoBasePreampDb_ = safeExtPre;
        autoPreampDb_ = safeExtPre;
        autoPreampGain_ = (std::abs(safeExtPre) < 1e-6f) ? 1.0f : std::pow(10.0f, safeExtPre / 20.0f);
    } else {
        computeHpCalLoudnessPreamp(safeUserPre);
    }
    if (snapPreamp) {
        smoothPreamp_ = autoPreampGain_;
    }
    preampSettled_ = (smoothPreamp_ == autoPreampGain_);
    return autoPreampDb_;
}

void EqBank::computeCombinedPeqPreampBreakdown(const PeqBandSpec* bandsA, int countA, float strengthA,
                                               const PeqBandSpec* bandsB, int countB, float strengthB,
                                               float userPreampDb, double sampleRate,
                                               float& outAutoLoudnessDb, float& outTotalPreampDb) noexcept {
    const double fs = sanitizeSampleRate(sampleRate);
    const int nA = bandsA ? std::clamp(countA, 0, kMaxCustomPeqBands) : 0;
    const int nB = bandsB ? std::clamp(countB, 0, kMaxCustomPeqBands) : 0;
    const float safeUserPre = std::isfinite(userPreampDb) ? std::clamp(userPreampDb, -12.0f, 12.0f) : 0.0f;

    if (nA == 0 && nB == 0 && std::abs(safeUserPre) <= 0.01f) {
        outAutoLoudnessDb = 0.0f;
        outTotalPreampDb = 0.0f;
        return;
    }

    const float strA = std::isfinite(strengthA) ? std::clamp(strengthA, 0.0f, 1.0f) : 1.0f;
    const float strB = std::isfinite(strengthB) ? std::clamp(strengthB, 0.0f, 1.0f) : 1.0f;
    SvfMagEval localSecs[kMaxCustomPeqBands * 2]{};
    int totalN = 0;
    bool anyAct = false;
    for (int i = 0; i < nA; ++i) {
        const auto& b = bandsA[i];
        if (!b.enabled) continue;
        makeSvfMagEvalStatic(localSecs[totalN], b.type, b.freqHz, b.gainDb * strA, b.q, fs);
        if (localSecs[totalN].active) { anyAct = true; ++totalN; }
    }
    for (int i = 0; i < nB; ++i) {
        const auto& b = bandsB[i];
        if (!b.enabled) continue;
        makeSvfMagEvalStatic(localSecs[totalN], b.type, b.freqHz, b.gainDb * strB, b.q, fs);
        if (localSecs[totalN].active) { anyAct = true; ++totalN; }
    }
    evalMagEvalsLoudnessPreamp(localSecs, totalN, anyAct, fs, safeUserPre,
                               outAutoLoudnessDb, outTotalPreampDb);
}

void EqBank::computeHpCalPreampBreakdown(const SpatialParams& params, double sampleRate,
                                         float& outAutoLoudnessDb, float& outTotalPreampDb) noexcept {
    computePeqSlotsPreampBreakdown(params.hpCalPeq, params.hpCalPeqCount,
                                   params.hpCalEqStrength, params.hpCalUserPreampDb,
                                   sampleRate, outAutoLoudnessDb, outTotalPreampDb);
}

void EqBank::computePeqSlotsPreampBreakdown(const PeqBandSpec* bands, int count,
                                           float strengthIn, float userPreampDb, double sampleRate,
                                           float& outAutoLoudnessDb, float& outTotalPreampDb) noexcept {
    const double fs = sanitizeSampleRate(sampleRate);
    const int nClamped = bands ? std::clamp(count, 0, kMaxCustomPeqBands) : 0;
    const float safeUserPre = std::isfinite(userPreampDb)
        ? std::clamp(userPreampDb, -12.0f, 12.0f) : 0.0f;

    if (nClamped == 0 && std::abs(safeUserPre) <= 0.01f) {
        outAutoLoudnessDb = 0.0f;
        outTotalPreampDb = 0.0f;
        return;
    }

    const float strength = std::isfinite(strengthIn) ? std::clamp(strengthIn, 0.0f, 1.0f) : 1.0f;
    SvfCoeffs localSecs[kMaxCustomPeqBands]{};
    bool anyAct = false;
    for (int i = 0; i < nClamped; ++i) {
        const auto& b = bands[i];
        if (!b.enabled) continue;
        makeSvfStatic(localSecs[i], b.type, b.freqHz, b.gainDb * strength, b.q, fs, /*snap=*/true);
        if (localSecs[i].active) anyAct = true;
    }
    evalHpCalLoudnessPreamp(localSecs, nClamped, anyAct, fs, safeUserPre,
                            outAutoLoudnessDb, outTotalPreampDb);
}

void EqBank::process(float* const* chBufs, int numCh, int numSamples) noexcept {
    if (numCh <= 0 || numSamples <= 0) return;
    const int nCh = std::min(numCh, 8);
    if (!enabled_) {
        // Bit-exact zero-overhead fast path when already at unity!
        if (std::abs(smoothPreamp_ - 1.0f) < 1e-6f) {
            smoothPreamp_ = 1.0f;
            preampSettled_ = true;
            return;
        }
        // Smooth 10 ms release back to unity prevents gain step click on disable!
        for (int i = 0; i < numSamples; ++i) {
            smoothPreamp_ += preampAlpha_ * (1.0f - smoothPreamp_);
            for (int ch = 0; ch < nCh; ++ch) {
                chBufs[ch][i] *= smoothPreamp_;
            }
        }
        if (std::abs(smoothPreamp_ - 1.0f) < 1e-5f) smoothPreamp_ = 1.0f;
        preampSettled_ = (smoothPreamp_ == 1.0f);
        return;
    }

    const float targetPre = autoPreampGain_;

    // Gain-only fast path (e.g. flat 10-band Custom EQ or HD 650 0-band identity with user Preamp!)
    if (!anyRunning_) {
        if (std::abs(targetPre - 1.0f) < 1e-6f && std::abs(smoothPreamp_ - 1.0f) < 1e-6f) {
            smoothPreamp_ = 1.0f;
            preampSettled_ = true;
            return;
        }
        for (int i = 0; i < numSamples; ++i) {
            smoothPreamp_ += preampAlpha_ * (targetPre - smoothPreamp_);
            for (int ch = 0; ch < nCh; ++ch) {
                chBufs[ch][i] *= smoothPreamp_;
            }
        }
        if (std::abs(smoothPreamp_ - targetPre) < 1e-5f) smoothPreamp_ = targetPre;
        preampSettled_ = (smoothPreamp_ == targetPre);
        return;
    }

    if (allSettled_) {
        // Detect aliased caller pointers (e.g. chBufs[0] == chBufs[1]) -> preserve exact sequential scalar semantics!
        bool aliased = false;
        for (int a = 0; a < nCh && !aliased; ++a) {
            for (int b = a + 1; b < nCh; ++b) {
                if (chBufs[a] == chBufs[b]) { aliased = true; break; }
            }
        }
        if (aliased) {
            float prev = smoothPreamp_;
            for (int i = 0; i < numSamples; ++i) {
                if (!preampSettled_) {
                    prev = smoothPreamp_;
                    smoothPreamp_ += preampAlpha_ * (targetPre - smoothPreamp_);
                }
                const double preD = static_cast<double>(smoothPreamp_);
                for (int ch = 0; ch < nCh; ++ch) {
                    double v0 = static_cast<double>(chBufs[ch][i]) * preD;
                    for (int ai = 0; ai < activeCount_; ++ai) {
                        const int s = activeList_[static_cast<size_t>(ai)];
                        const auto& c = sections_[static_cast<size_t>(s)];
                        auto& st = state_[static_cast<size_t>(ch)][static_cast<size_t>(s)];
                        const double v3 = v0 - st.ic2eq;
                        const double v1 = c.a1 * st.ic1eq + c.a2 * v3;
                        const double v2 = (st.ic2eq + c.a2 * st.ic1eq) + c.a3 * v3;
                        st.ic1eq = 2.0 * v1 - st.ic1eq;
                        st.ic2eq = 2.0 * v2 - st.ic2eq;
                        v0 = (c.m0 * v0 + c.m1 * v1) + c.m2 * v2;
                    }
                    chBufs[ch][i] = static_cast<float>(v0);
                }
            }
            if (!preampSettled_ && smoothPreamp_ == prev) preampSettled_ = true;
            return;
        }

        // Steady-state 0-ULP bit-exact chunked inverted loop (kChunk=128 -> ~2.6 KB stack, zero __chkstk!)
        // Keeps inter-band signal strictly in double precision and processes L+R (or channel pairs) via SSE2 __m128d!
        constexpr int kChunk = 128;
        alignas(16) double tmp[kChunk][2];
        float preBuf[kChunk];

        for (int off = 0; off < numSamples; off += kChunk) {
            const int n = std::min(kChunk, numSamples - off);
            const bool rampPre = !preampSettled_;
            if (rampPre) {
                float prev = smoothPreamp_;
                for (int i = 0; i < n; ++i) {
                    prev = smoothPreamp_;
                    smoothPreamp_ += preampAlpha_ * (targetPre - smoothPreamp_);
                    preBuf[i] = smoothPreamp_;
                }
                if (smoothPreamp_ == prev) preampSettled_ = true;
            }
            const double constPre = static_cast<double>(smoothPreamp_);

            int ch = 0;
#if SPATIALSTAGE_HAS_SSE2
            for (; ch + 1 < nCh; ch += 2) {
                float* b0 = chBufs[ch] + off;
                float* b1 = chBufs[ch + 1] + off;
                if (rampPre) {
                    for (int i = 0; i < n; ++i) {
                        const double p = static_cast<double>(preBuf[i]);
                        tmp[i][0] = static_cast<double>(b0[i]) * p;
                        tmp[i][1] = static_cast<double>(b1[i]) * p;
                    }
                } else {
                    for (int i = 0; i < n; ++i) {
                        tmp[i][0] = static_cast<double>(b0[i]) * constPre;
                        tmp[i][1] = static_cast<double>(b1[i]) * constPre;
                    }
                }

                for (int ai = 0; ai < activeCount_; ++ai) {
                    const int s = activeList_[static_cast<size_t>(ai)];
                    const auto& c = sections_[static_cast<size_t>(s)];
                    auto& st0 = state_[static_cast<size_t>(ch)][static_cast<size_t>(s)];
                    auto& st1 = state_[static_cast<size_t>(ch + 1)][static_cast<size_t>(s)];

                    const __m128d a1  = _mm_set1_pd(c.a1);
                    const __m128d a2  = _mm_set1_pd(c.a2);
                    const __m128d a3  = _mm_set1_pd(c.a3);
                    const __m128d m0  = _mm_set1_pd(c.m0);
                    const __m128d m1  = _mm_set1_pd(c.m1);
                    const __m128d m2  = _mm_set1_pd(c.m2);
                    const __m128d two = _mm_set1_pd(2.0);
                    __m128d ic1 = _mm_setr_pd(st0.ic1eq, st1.ic1eq);
                    __m128d ic2 = _mm_setr_pd(st0.ic2eq, st1.ic2eq);

                    for (int i = 0; i < n; ++i) {
                        const __m128d v0  = _mm_load_pd(&tmp[i][0]);
                        const __m128d v3  = _mm_sub_pd(v0, ic2);
                        const __m128d v1  = _mm_add_pd(_mm_mul_pd(a1, ic1), _mm_mul_pd(a2, v3));
                        const __m128d v2  = _mm_add_pd(_mm_add_pd(ic2, _mm_mul_pd(a2, ic1)), _mm_mul_pd(a3, v3));
                        ic1 = _mm_sub_pd(_mm_mul_pd(two, v1), ic1);
                        ic2 = _mm_sub_pd(_mm_mul_pd(two, v2), ic2);
                        const __m128d out = _mm_add_pd(_mm_add_pd(_mm_mul_pd(m0, v0), _mm_mul_pd(m1, v1)),
                                                       _mm_mul_pd(m2, v2));
                        _mm_store_pd(&tmp[i][0], out);
                    }

                    alignas(16) double s1[2], s2[2];
                    _mm_store_pd(s1, ic1);
                    _mm_store_pd(s2, ic2);
                    st0.ic1eq = s1[0]; st1.ic1eq = s1[1];
                    st0.ic2eq = s2[0]; st1.ic2eq = s2[1];
                }

                for (int i = 0; i < n; ++i) {
                    b0[i] = static_cast<float>(tmp[i][0]);
                    b1[i] = static_cast<float>(tmp[i][1]);
                }
            }
#endif
            for (; ch < nCh; ++ch) {
                float* bc = chBufs[ch] + off;
                if (rampPre) {
                    for (int i = 0; i < n; ++i) {
                        tmp[i][0] = static_cast<double>(bc[i]) * static_cast<double>(preBuf[i]);
                    }
                } else {
                    for (int i = 0; i < n; ++i) {
                        tmp[i][0] = static_cast<double>(bc[i]) * constPre;
                    }
                }
                for (int ai = 0; ai < activeCount_; ++ai) {
                    const int s = activeList_[static_cast<size_t>(ai)];
                    const auto& c = sections_[static_cast<size_t>(s)];
                    auto& st = state_[static_cast<size_t>(ch)][static_cast<size_t>(s)];
                    const double a1 = c.a1, a2 = c.a2, a3 = c.a3;
                    const double m0 = c.m0, m1 = c.m1, m2 = c.m2;
                    double ic1 = st.ic1eq, ic2 = st.ic2eq;
                    for (int i = 0; i < n; ++i) {
                        const double v0 = tmp[i][0];
                        const double v3 = v0 - ic2;
                        const double v1 = a1 * ic1 + a2 * v3;
                        const double v2 = (ic2 + a2 * ic1) + a3 * v3;
                        ic1 = 2.0 * v1 - ic1;
                        ic2 = 2.0 * v2 - ic2;
                        tmp[i][0] = (m0 * v0 + m1 * v1) + m2 * v2;
                    }
                    st.ic1eq = ic1;
                    st.ic2eq = ic2;
                }
                for (int i = 0; i < n; ++i) {
                    bc[i] = static_cast<float>(tmp[i][0]);
                }
            }
        }
        return;
    }

    // Active Pro-Q drag / fade smoothing path: per-block geometric g multiplier (0 exp() in inner loop!)
    double gMul[kMaxSections];
    const double alphaBlk = 1.0 - std::pow(1.0 - coeffAlpha_, static_cast<double>(std::max(numSamples, 1)));
    const double invN = 1.0 / static_cast<double>(std::max(numSamples, 1));
    for (int s = 0; s < numActive_; ++s) {
        const auto& c = sections_[static_cast<size_t>(s)];
        if (!c.running || c.settled || c.cG <= 0.0 || c.g <= 0.0 || std::abs(c.cG - c.g) < 1e-8) {
            gMul[s] = 1.0;
        } else {
            const double logCur = std::log(c.cG);
            const double logTgt = std::log(c.g);
            const double gNext = std::exp(logCur + alphaBlk * (logTgt - logCur));
            gMul[s] = std::pow(gNext / c.cG, invN);
        }
    }

    float prevPre = smoothPreamp_;
    for (int i = 0; i < numSamples; ++i) {
        prevPre = smoothPreamp_;
        smoothPreamp_ += preampAlpha_ * (targetPre - smoothPreamp_);
        for (int ai = 0; ai < activeCount_; ++ai) {
            const int s = activeList_[static_cast<size_t>(ai)];
            auto& c = sections_[static_cast<size_t>(s)];
            if (c.settled) continue;
            c.cG *= gMul[s];
            c.cK += coeffAlpha_ * (c.k - c.cK);
            c.m0 += coeffAlpha_ * (c.tM0 - c.m0);
            c.m1 += coeffAlpha_ * (c.tM1 - c.m1);
            c.m2 += coeffAlpha_ * (c.tM2 - c.m2);
            c.a1 = 1.0 / (1.0 + c.cG * (c.cG + c.cK));
            c.a2 = c.cG * c.a1;
            c.a3 = c.cG * c.a2;
        }
        const double preD = static_cast<double>(smoothPreamp_);
        for (int ch = 0; ch < nCh; ++ch) {
            double v0 = static_cast<double>(chBufs[ch][i]) * preD;
            for (int ai = 0; ai < activeCount_; ++ai) {
                const int s = activeList_[static_cast<size_t>(ai)];
                const auto& c = sections_[static_cast<size_t>(s)];
                auto& st = state_[static_cast<size_t>(ch)][static_cast<size_t>(s)];
                const double v3 = v0 - st.ic2eq;
                const double v1 = c.a1 * st.ic1eq + c.a2 * v3;
                const double v2 = (st.ic2eq + c.a2 * st.ic1eq) + c.a3 * v3;
                st.ic1eq = 2.0 * v1 - st.ic1eq;
                st.ic2eq = 2.0 * v2 - st.ic2eq;
                v0 = (c.m0 * v0 + c.m1 * v1) + c.m2 * v2;
            }
            chBufs[ch][i] = static_cast<float>(v0);
        }
    }
    preampSettled_ = (smoothPreamp_ == prevPre);

    // Check convergence at block end -> cleanly retire unity-faded sections & re-enable steady-state fast path!
    bool nowAllSettled = true;
    for (int s = 0; s < numActive_; ++s) {
        auto& c = sections_[static_cast<size_t>(s)];
        if (!c.running) continue;
        if (!c.settled) {
            if (std::abs(c.cG - c.g) < 1e-6 * std::max(c.g, 1e-6) &&
                std::abs(c.cK - c.k) < 1e-5 &&
                std::abs(c.m0 - c.tM0) < 1e-5 &&
                std::abs(c.m1 - c.tM1) < 1e-5 &&
                std::abs(c.m2 - c.tM2) < 1e-5) {
                c.cG = c.g; c.cK = c.k;
                c.m0 = c.tM0; c.m1 = c.tM1; c.m2 = c.tM2;
                c.settled = true;
                if (!c.active) {
                    c.running = false;
                    c.a1 = c.a2 = c.a3 = 0.0;
                    for (auto& ch : state_) ch[static_cast<size_t>(s)].reset();
                } else {
                    c.a1 = 1.0 / (1.0 + c.cG * (c.cG + c.cK));
                    c.a2 = c.cG * c.a1;
                    c.a3 = c.cG * c.a2;
                }
            } else {
                nowAllSettled = false;
            }
        }
    }
    rebuildActiveList();
    allSettled_ = nowAllSettled;
}

int EqBank::parseAutoEqText(const std::string& text, SpatialParams& dstParams) {
    std::istringstream iss(text);
    std::string line;
    int count = 0;
    dstParams.customPeqPreampDb = 0.0f;

    while (std::getline(iss, line)) {
        if (line.empty()) continue;
        // Trim leading spaces
        size_t pos = line.find_first_not_of(" \t\r\n");
        if (pos == std::string::npos || line[pos] == '#') continue;
        line = line.substr(pos);

        if (line.rfind("Preamp:", 0) == 0) {
            std::istringstream ls(line.substr(7));
            float val = 0.0f;
            if (ls >> val) dstParams.customPeqPreampDb = val;
            continue;
        }
        if (line.rfind("Filter", 0) == 0 && count < kMaxCustomPeqBands) {
            auto colon = line.find(':');
            if (colon == std::string::npos) continue;
            std::istringstream ls(line.substr(colon + 1));
            std::string stateStr, typeStr, tok;
            if (!(ls >> stateStr >> typeStr)) continue;
            if (stateStr != "ON") continue;

            int fType = -1;
            if (typeStr == "PK" || typeStr == "PEQ") fType = 0;
            else if (typeStr == "LSC" || typeStr == "LS") fType = 1;
            else if (typeStr == "HSC" || typeStr == "HS") fType = 2;
            if (fType < 0) continue;

            float fc = 1000.0f, gain = 0.0f, q = 0.707f;
            while (ls >> tok) {
                if (tok == "Fc") { ls >> fc; }
                else if (tok == "Gain") { ls >> gain; }
                else if (tok == "Q") { ls >> q; }
            }
            auto& b = dstParams.customPeq[count++];
            b.enabled = true;
            b.type = fType;
            b.freqHz = fc;
            b.gainDb = gain;
            b.q = q;
        }
    }
    dstParams.customPeqCount = count;
    return count;
}

}  // namespace spatial
