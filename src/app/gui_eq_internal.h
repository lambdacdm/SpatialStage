#pragma once

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <string>

#include "dsp/autoeq_calibrator.h"
#include "dsp/spatial_types.h"

namespace spatial::eq_ui {

constexpr size_t kMaxImportTextBytes = 262144u; // 256 KB hard cap on file / clipboard import

inline float clampBandQForType(int type, float q) noexcept {
    if (!std::isfinite(q)) return (type == 0) ? 1.00f : 0.71f;
    if (type == 0) return std::clamp(q, 0.30f, 12.00f);
    // Shelf Q strictly capped to [0.40, 2.00] to prevent +20 dB resonant shelf spikes!
    return std::clamp(q, 0.40f, 2.00f);
}

// Canonical IEEE-754 float bits: unifies -0.0f/+0.0f and canonicalizes all NaNs (safe for cache keys!).
inline uint32_t canonFloatBits(float f) noexcept {
    if (std::isnan(f)) return 0x7FC00000u;
    if (f == 0.0f) return 0u;
    return std::bit_cast<uint32_t>(f);
}

inline uint64_t canonDoubleBits(double d) noexcept {
    if (std::isnan(d)) return 0x7FF8000000000000ULL;
    if (d == 0.0) return 0ULL;
    return std::bit_cast<uint64_t>(d);
}

struct CanonBandKey {
    bool enabled = false;
    int type = 0;
    uint32_t freqBits = 0;
    uint32_t gainBits = 0;
    uint32_t qBits = 0;

    static CanonBandKey from(const PeqBandSpec& b) noexcept {
        return { b.enabled, b.type, canonFloatBits(b.freqHz), canonFloatBits(b.gainDb), canonFloatBits(b.q) };
    }
    bool operator==(const CanonBandKey& o) const noexcept {
        return enabled == o.enabled && type == o.type &&
               freqBits == o.freqBits && gainBits == o.gainBits && qBits == o.qBits;
    }
};

struct EqBankCurveKey {
    uint64_t fsBits = 0;
    uint32_t strengthBits = 0;
    int count = 0;
    std::array<CanonBandKey, kMaxCustomPeqBands> bands{};

    static EqBankCurveKey make(const PeqBandSpec* specs, int countIn, float strength, double fs) noexcept {
        EqBankCurveKey k{};
        k.fsBits = canonDoubleBits(fs);
        k.strengthBits = canonFloatBits(strength);
        k.count = std::clamp(countIn, 0, kMaxCustomPeqBands);
        for (int i = 0; i < k.count; ++i) {
            k.bands[static_cast<size_t>(i)] = CanonBandKey::from(specs[i]);
        }
        return k;
    }
    bool operator==(const EqBankCurveKey& o) const noexcept {
        if (fsBits != o.fsBits || strengthBits != o.strengthBits || count != o.count) return false;
        for (int i = 0; i < count; ++i) {
            if (!(bands[static_cast<size_t>(i)] == o.bands[static_cast<size_t>(i)])) return false;
        }
        return true;
    }
};

struct EqFocusCurveKey {
    uint64_t fsBits = 0;
    bool active = false;
    CanonBandKey band{};

    static EqFocusCurveKey make(bool drawFill, const PeqBandSpec& b, double fs) noexcept {
        EqFocusCurveKey k{};
        k.fsBits = canonDoubleBits(fs);
        k.active = drawFill;
        if (drawFill) k.band = CanonBandKey::from(b);
        return k;
    }
    bool operator==(const EqFocusCurveKey& o) const noexcept {
        return fsBits == o.fsBits && active == o.active && (!active || band == o.band);
    }
};

struct EqPreampCacheKey {
    EqBankCurveKey bank{};
    uint32_t userPreBits = 0;

    static EqPreampCacheKey make(const SpatialParams& p, double fs) noexcept {
        EqPreampCacheKey k{};
        k.bank = EqBankCurveKey::make(p.hpCalPeq, p.hpCalPeqCount, p.hpCalEqStrength, fs);
        k.userPreBits = canonFloatBits(p.hpCalUserPreampDb);
        return k;
    }
    static EqPreampCacheKey makeFlavor(const SpatialParams& p, double fs) noexcept {
        EqPreampCacheKey k{};
        k.bank = EqBankCurveKey::make(p.flavorPeq, p.flavorPeqCount, 1.0f, fs);
        k.userPreBits = canonFloatBits(p.flavorUserPreampDb);
        return k;
    }
    bool operator==(const EqPreampCacheKey& o) const noexcept {
        return userPreBits == o.userPreBits && bank == o.bank;
    }
};

struct EqCombinedPreampCacheKey {
    bool includeFlavor = false;
    bool includeHp = false;
    bool useAutoLoudness = true;
    EqBankCurveKey flavorBank{};
    EqBankCurveKey hpBank{};
    uint32_t userPreBits = 0;

    static EqCombinedPreampCacheKey make(const SpatialParams& p, double fs,
                                         bool includeFlavor, bool includeHp) noexcept {
        EqCombinedPreampCacheKey k{};
        k.includeFlavor = includeFlavor;
        k.includeHp = includeHp;
        k.useAutoLoudness = p.eqAutoLoudnessEnabled;
        if (includeFlavor) {
            k.flavorBank = EqBankCurveKey::make(p.flavorPeq, p.flavorPeqCount, 1.0f, fs);
        }
        if (includeHp) {
            k.hpBank = EqBankCurveKey::make(p.hpCalPeq, p.hpCalPeqCount, p.hpCalEqStrength, fs);
        }
        k.userPreBits = canonFloatBits(p.eqAutoLoudnessEnabled ? 0.0f : p.flavorUserPreampDb);
        return k;
    }
    bool operator==(const EqCombinedPreampCacheKey& o) const noexcept {
        return includeFlavor == o.includeFlavor && includeHp == o.includeHp &&
               useAutoLoudness == o.useAutoLoudness &&
               userPreBits == o.userPreBits &&
               (!includeFlavor || flavorBank == o.flavorBank) &&
               (!includeHp || hpBank == o.hpBank);
    }
};

struct AutoEqCalCacheKey {
    std::string modelKey;
    AutoEqTargetMode targetMode = AutoEqTargetMode::Hd650Reference;
    bool protectSpatialHf = true;
    bool keepSubBass = true;
    uint64_t fsBits = 0;
    bool hasSameRigHd650 = false;
    uint64_t catalogEpoch = 0;

    bool operator==(const AutoEqCalCacheKey& o) const noexcept {
        return catalogEpoch == o.catalogEpoch &&
               hasSameRigHd650 == o.hasSameRigHd650 &&
               fsBits == o.fsBits &&
               targetMode == o.targetMode &&
               protectSpatialHf == o.protectSpatialHf &&
               keepSubBass == o.keepSubBass &&
               modelKey == o.modelKey;
    }
};

struct AutoEqCalCacheEntry {
    AutoEqCalCacheKey key{};
    AutoEqFitResult result{};
    uint64_t lastUseTick = 0;
    bool valid = false;
};

}  // namespace spatial::eq_ui
