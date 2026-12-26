#include "dsp/eq_bank.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <sstream>

namespace spatial {

namespace {
constexpr double kPi = 3.14159265358979323846;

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

void EqBank::prepare(double sampleRate) {
    sampleRate_ = sampleRate;
    preampAlpha_ = 1.0f - std::exp(-1.0f / static_cast<float>(std::max(1.0, sampleRate_ * 0.010)));
    lastParamHash_ = 0;
    hashValid_ = false;
    reset();
}

void EqBank::reset() noexcept {
    for (auto& ch : state_) {
        for (auto& s : ch) s.reset();
    }
    smoothPreamp_ = enabled_ ? autoPreampGain_ : 1.0f;
}

void EqBank::makeSvf(SvfCoeffs& c, int type, float freqHz, float gainDb, float q) const noexcept {
    // Defensive NaN/Inf/domain guard (C++ std::clamp(NaN, lo, hi) returns NaN and would permanently latch SVF!)
    if (!std::isfinite(freqHz) || !std::isfinite(gainDb) || !std::isfinite(q) || freqHz <= 0.0f || q <= 0.0f) {
        c.active = false;
        c.a1 = c.a2 = c.a3 = 0.0;
        c.m0 = 1.0; c.m1 = 0.0; c.m2 = 0.0;
        return;
    }
    c.type = type;
    c.freqHz = std::clamp(freqHz, 15.0f, static_cast<float>(sampleRate_ * 0.45));
    c.gainDb = std::clamp(gainDb, -18.0f, 18.0f);
    c.q = std::clamp(q, 0.25f, 16.0f);

    if (std::abs(c.gainDb) < 0.02f) {
        c.active = false;
        c.a1 = c.a2 = c.a3 = 0.0;
        c.m0 = 1.0; c.m1 = 0.0; c.m2 = 0.0;
        return;
    }

    c.active = true;
    const double A = std::pow(10.0, static_cast<double>(c.gainDb) / 40.0);
    const double gBase = std::tan(kPi * static_cast<double>(c.freqHz) / sampleRate_);

    if (type == 0) {
        // Bell / Peaking (Cytomic TPT SVF)
        const double g = gBase;
        const double k = 1.0 / (static_cast<double>(c.q) * A);
        c.a1 = 1.0 / (1.0 + g * (g + k));
        c.a2 = g * c.a1;
        c.a3 = g * c.a2;
        c.m0 = 1.0;
        c.m1 = k * (A * A - 1.0);
        c.m2 = 0.0;
    } else if (type == 1) {
        // Low Shelf
        const double g = gBase / std::sqrt(A);
        const double k = 1.0 / static_cast<double>(c.q);
        c.a1 = 1.0 / (1.0 + g * (g + k));
        c.a2 = g * c.a1;
        c.a3 = g * c.a2;
        c.m0 = 1.0;
        c.m1 = k * (A - 1.0);
        c.m2 = A * A - 1.0;
    } else {
        // High Shelf
        const double g = gBase * std::sqrt(A);
        const double k = 1.0 / static_cast<double>(c.q);
        c.a1 = 1.0 / (1.0 + g * (g + k));
        c.a2 = g * c.a1;
        c.a3 = g * c.a2;
        c.m0 = A * A;
        c.m1 = k * (1.0 - A) * A;
        c.m2 = 1.0 - A * A;
    }
}

float EqBank::evalMagnitudeDb(float freqHz) const noexcept {
    if (!enabled_ || numActive_ == 0 || !std::isfinite(freqHz) || freqHz <= 0.0f) return 0.0f;
    // Clamp below Nyquist to prevent tan(w/2) blowup at low sample rates
    const double fClamped = std::clamp(static_cast<double>(freqHz), 1.0, sampleRate_ * 0.495);
    // Evaluate exact bilinear-mapped transfer function H(e^{jw}) = m0 + m1*BP + m2*LP
    const double w = 2.0 * kPi * fClamped / sampleRate_;
    const double cosW = std::cos(w);
    const double sinW = std::sin(w);
    // Digital integrator s = (1 - z^-1)/(1 + z^-1) = j * tan(w/2)
    const double tanHalf = std::tan(w * 0.5);
    double totalDb = 0.0;

    for (int s = 0; s < numActive_; ++s) {
        const auto& c = sections_[static_cast<size_t>(s)];
        if (!c.active) continue;
        const double A = std::pow(10.0, static_cast<double>(c.gainDb) / 40.0);
        const double gBase = std::tan(kPi * static_cast<double>(c.freqHz) / sampleRate_);
        double g = gBase, k = 1.0 / static_cast<double>(c.q);
        if (c.type == 0) k = 1.0 / (static_cast<double>(c.q) * A);
        else if (c.type == 1) g = gBase / std::sqrt(A);
        else g = gBase * std::sqrt(A);

        // H(j*Omega): LP = g^2 / D, BP = j*g*Omega / D, D = (g^2 - Omega^2) + j*(g*k*Omega)
        const double om = tanHalf;
        const double dRe = g * g - om * om;
        const double dIm = g * k * om;
        const double dMag2 = dRe * dRe + dIm * dIm;
        if (dMag2 < 1e-24) continue;

        // Num = m0*D + m1*(j*g*om) + m2*(g^2)
        const double nRe = c.m0 * dRe + c.m2 * g * g;
        const double nIm = c.m0 * dIm + c.m1 * g * om;
        const double mag2 = (nRe * nRe + nIm * nIm) / dMag2;
        totalDb += 10.0 * std::log10(std::max(mag2, 1e-12));
    }
    (void)cosW; (void)sinW;
    return static_cast<float>(totalDb);
}

void EqBank::computeAutoPreamp() noexcept {
    float maxPeakDb = 0.0f;
    // Log-spaced 64-point scan across 20 Hz .. 20 kHz
    const double logMin = std::log(20.0);
    const double logMax = std::log(std::min(20000.0, sampleRate_ * 0.45));
    for (int i = 0; i < 64; ++i) {
        const double f = std::exp(logMin + (logMax - logMin) * (static_cast<double>(i) / 63.0));
        const float mag = evalMagnitudeDb(static_cast<float>(f));
        if (mag > maxPeakDb) maxPeakDb = mag;
    }
    // Also evaluate exact center frequency of every active section so narrow high-Q peaks are never missed!
    for (int s = 0; s < numActive_; ++s) {
        if (!sections_[static_cast<size_t>(s)].active) continue;
        const float mag = evalMagnitudeDb(sections_[static_cast<size_t>(s)].freqHz);
        if (mag > maxPeakDb) maxPeakDb = mag;
    }
    autoPreampDb_ = -maxPeakDb;
    autoPreampGain_ = std::pow(10.0f, autoPreampDb_ / 20.0f);
}

float EqBank::updateFromParams(const SpatialParams& params) noexcept {
    // Field-by-field FNV-1a hash (avoids indeterminate struct padding bytes in PeqBandSpec!)
    uint64_t h = fnv1aHash(&params.eqEnabled, sizeof(params.eqEnabled));
    h = fnv1aHash(&params.useCustomPeq, sizeof(params.useCustomPeq), h);
    h = fnv1aHash(&params.eqStrength, sizeof(params.eqStrength), h);
    h = fnv1aHash(&params.bassShelfDb, sizeof(params.bassShelfDb), h);
    h = fnv1aHash(&params.trebleShelfDb, sizeof(params.trebleShelfDb), h);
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
        autoPreampDb_ = 0.0f;
        autoPreampGain_ = 1.0f;
        return 0.0f;
    }

    const float strength = std::clamp(params.eqStrength, 0.0f, 1.0f);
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
            makeSvf(sections_[static_cast<size_t>(idx++)], b.type, b.freqHz, gUse, qUse);
        }
    } else {
        // 10-band octave Graphic EQ (Q = 1.41)
        for (int i = 0; i < kNumGraphicEqBands && idx < kMaxSections - 2; ++i) {
            makeSvf(sections_[static_cast<size_t>(idx++)], 0, kGraphicEqFreqs[i],
                    params.graphicGainsDb[i] * strength, 1.41f);
        }
    }

    // Macro Bass Shelf (105 Hz) & Treble Shelf (5000 Hz) at fixed indices so dragging across
    // +-0.02 dB never flaps numActive_ or resets graphic/PEQ SVF states (zero click!), and
    // scaled linearly by eqStrength to match gui_radar.cpp preview exactly.
    if (idx + 2 <= kMaxSections) {
        makeSvf(sections_[static_cast<size_t>(idx++)], 1, 105.0f, params.bassShelfDb * strength, 0.707f);
        makeSvf(sections_[static_cast<size_t>(idx++)], 2, 5000.0f, params.trebleShelfDb * strength, 0.707f);
    }

    numActive_ = idx;
    for (int s = 0; s < numActive_; ++s) {
        if (sections_[static_cast<size_t>(s)].active) anyActive_ = true;
    }
    if (!wasEnabled || numActive_ != prevNumActive) {
        for (auto& ch : state_) {
            for (auto& s : ch) s.reset();
        }
    } else {
        for (int s = 0; s < numActive_; ++s) {
            if (!prevSecActive[s] && sections_[static_cast<size_t>(s)].active) {
                for (auto& ch : state_) ch[static_cast<size_t>(s)].reset();
            }
        }
    }
    computeAutoPreamp();
    return autoPreampDb_;
}

float EqBank::updateFromHpCalParams(const SpatialParams& params) noexcept {
    return updateFromHpCalParams(params, params.hpCalEqEnabled, false);
}

float EqBank::updateFromHpCalParams(const SpatialParams& params, bool effectiveEnabled, bool snapPreamp) noexcept {
    const int nClamped = std::clamp(params.hpCalPeqCount, 0, kMaxCustomPeqBands);
    uint64_t h = fnv1aHash(&effectiveEnabled, sizeof(effectiveEnabled));
    h = fnv1aHash(&params.hpCalEqStrength, sizeof(params.hpCalEqStrength), h);
    h = fnv1aHash(&params.hpCalPeqPreampDb, sizeof(params.hpCalPeqPreampDb), h);
    h = fnv1aHash(&nClamped, sizeof(nClamped), h);
    for (int i = 0; i < nClamped; ++i) {
        const auto& b = params.hpCalPeq[i];
        h = fnv1aHash(&b.enabled, sizeof(b.enabled), h);
        h = fnv1aHash(&b.type, sizeof(b.type), h);
        h = fnv1aHash(&b.freqHz, sizeof(b.freqHz), h);
        h = fnv1aHash(&b.gainDb, sizeof(b.gainDb), h);
        h = fnv1aHash(&b.q, sizeof(b.q), h);
    }

    if (hashValid_ && h == lastParamHash_) {
        if (snapPreamp) smoothPreamp_ = enabled_ ? autoPreampGain_ : 1.0f;
        return autoPreampDb_;
    }
    const bool wasEnabled = enabled_;
    const int prevNumActive = numActive_;
    bool prevSecActive[kMaxSections] = {};
    for (int s = 0; s < prevNumActive && s < kMaxSections; ++s) {
        prevSecActive[s] = sections_[static_cast<size_t>(s)].active;
    }
    lastParamHash_ = h;
    hashValid_ = true;

    enabled_ = effectiveEnabled;
    numActive_ = 0;
    anyActive_ = false;
    if (!enabled_ || nClamped == 0) {
        enabled_ = false;
        autoPreampDb_ = 0.0f;
        autoPreampGain_ = 1.0f;
        if (snapPreamp) smoothPreamp_ = 1.0f;
        return 0.0f;
    }

    const float strength = std::isfinite(params.hpCalEqStrength) ? std::clamp(params.hpCalEqStrength, 0.0f, 1.0f) : 0.65f;
    int idx = 0;
    for (int i = 0; i < nClamped && idx < kMaxSections; ++i) {
        const auto& b = params.hpCalPeq[i];
        if (!b.enabled) continue;
        // Preserve authentic AutoEq Q (up to 16.0 in makeSvf) without clamping HF driver-dip fills!
        makeSvf(sections_[static_cast<size_t>(idx++)], b.type, b.freqHz, b.gainDb * strength, b.q);
    }

    numActive_ = idx;
    for (int s = 0; s < numActive_; ++s) {
        if (sections_[static_cast<size_t>(s)].active) anyActive_ = true;
    }
    if (!wasEnabled || numActive_ != prevNumActive) {
        for (auto& ch : state_) {
            for (auto& s : ch) s.reset();
        }
    } else {
        for (int s = 0; s < numActive_; ++s) {
            if (!prevSecActive[s] && sections_[static_cast<size_t>(s)].active) {
                for (auto& ch : state_) ch[static_cast<size_t>(s)].reset();
            }
        }
    }
    computeAutoPreamp();
    if (std::isfinite(params.hpCalPeqPreampDb) && params.hpCalPeqPreampDb < -0.01f) {
        const float explicitPreDb = std::clamp(params.hpCalPeqPreampDb * strength, -24.0f, 0.0f);
        if (explicitPreDb < autoPreampDb_) {
            autoPreampDb_ = explicitPreDb;
            autoPreampGain_ = std::pow(10.0f, autoPreampDb_ / 20.0f);
        }
    }
    if (snapPreamp) {
        smoothPreamp_ = autoPreampGain_;
    }
    return autoPreampDb_;
}

void EqBank::process(float* const* chBufs, int numCh, int numSamples) noexcept {
    const int nCh = std::min(numCh, 8);
    if (!enabled_ || !anyActive_) {
        // Bit-exact zero-overhead fast path when already at unity!
        if (std::abs(smoothPreamp_ - 1.0f) < 1e-6f) {
            smoothPreamp_ = 1.0f;
            return;
        }
        // Smooth 10 ms release back to unity prevents +6 dB click on disable!
        for (int i = 0; i < numSamples; ++i) {
            smoothPreamp_ += preampAlpha_ * (1.0f - smoothPreamp_);
            for (int ch = 0; ch < nCh; ++ch) {
                chBufs[ch][i] *= smoothPreamp_;
            }
        }
        if (std::abs(smoothPreamp_ - 1.0f) < 1e-5f) smoothPreamp_ = 1.0f;
        return;
    }

    const float targetPre = autoPreampGain_;

    for (int i = 0; i < numSamples; ++i) {
        smoothPreamp_ += preampAlpha_ * (targetPre - smoothPreamp_);
        for (int ch = 0; ch < nCh; ++ch) {
            double v0 = static_cast<double>(chBufs[ch][i]) * static_cast<double>(smoothPreamp_);
            for (int s = 0; s < numActive_; ++s) {
                const auto& c = sections_[static_cast<size_t>(s)];
                if (!c.active) continue;
                auto& st = state_[static_cast<size_t>(ch)][static_cast<size_t>(s)];
                const double v3 = v0 - st.ic2eq;
                const double v1 = c.a1 * st.ic1eq + c.a2 * v3;
                const double v2 = st.ic2eq + c.a2 * st.ic1eq + c.a3 * v3;
                st.ic1eq = 2.0 * v1 - st.ic1eq;
                st.ic2eq = 2.0 * v2 - st.ic2eq;
                v0 = c.m0 * v0 + c.m1 * v1 + c.m2 * v2;
            }
            chBufs[ch][i] = static_cast<float>(v0);
        }
    }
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
