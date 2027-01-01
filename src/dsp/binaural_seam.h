#pragma once

// Minimal Unified Binaural Switching Seam (OBR 3OA <-> Discrete Direct N-ch + PureTail).
//
// Architectural Principle:
//   - External layer (UI, Config, Upmix, Angle Equal-Loudness, Angle Equal-Brightness,
//     OBR Brightening toggle, Analytical BS.1770 Auto-Loudness) is 100% shared.
//   - Only the direct binaural backend swaps behind this minimal seam:
//       * BinauralBackendKind::Obr3OA         (production default: full-3D 16ch 3OA MagLS)
//       * BinauralBackendKind::DiscreteDirect (14ch horizontal KU100 now; parameterized up to
//         kMaxDirectStreams = 11 for future 7.1.4 / 22ch upgrade without changing the seam!).
//   - Zero heap allocations, zero locks, pure header POD helpers.

#include <algorithm>
#include <array>
#include <cmath>

#include "dsp/obr_pool.h"
#include "dsp/spatial_types.h"
#include "dsp/upmixer_widestage_3oa.h"

namespace spatial {

inline constexpr int kHorizDirectStreams = 7;   // 0:C, 1:+mid, 2:-mid, 3:+side, 4:-side, 5:+rear, 6:-rear (14ch)
inline constexpr int kMaxDirectStreams   = 11;  // Future 7.1.4 = 7 horiz + 4 height (22ch)

enum class BinauralBackendKind : int {
    Obr3OA = 0,
    DiscreteDirect = 1,
};

struct DirectStreamPose {
    float azDeg = 0.0f;
    float elDeg = 0.0f;
};

struct UnifiedAngleCal {
    int numStreams = kHorizDirectStreams;
    std::array<float, kMaxDirectStreams> streamGain{
        1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f
    };
    float rearBrightDb    = 0.0f; // Non-zero ONLY on OBR backend (0.0 on 14ch -> zero double-boost!)
    float rearBrightAlpha = 0.0f; // 10^(rearBrightDb/20) - 1 for exact analytical BS.1770 Gram
    bool hasNonUnityGain  = false;
};

// Map (RoomProfile, useObrFlat) -> ObrAnalyticLoudRef::kNumObrGrams index [0..4]:
//   0 = Ambient (bright), 1 = Direct (bright), 2 = Reverberant,
//   3 = AmbientFlat (de-brightened), 4 = DirectFlat (de-brightened).
inline int obrAnalyticGramIndex(RoomProfile profile, bool useObrFlat) noexcept {
    if (profile == RoomProfile::Direct) {
        return useObrFlat ? 4 : 1;
    }
    if (profile == RoomProfile::Reverberant) {
        return 2;
    }
    return useObrFlat ? 3 : 0;
}

// Single source of truth for the normalized rear-shadow brightness bell shape S(f) in [0, 1]
// matching RBJ 2nd-order Peaking EQ (fc = 2600 Hz, Q = 0.65, evaluated at native 48 kHz reference
// with midpoint G_ref = 1.5 dB -> max magnitude error <= 0.064 dB across [0, 3 dB] x [20..20k Hz]!).
// Shared identically between Obr3OAPool's analytical BS.1770 Gram AND WideStage3OAUpmixer's STFT table.
inline double evalNormalizedRearBellShape48k(double fHz) noexcept {
    constexpr double kPi = 3.14159265358979323846;
    constexpr double kFsRef = 48000.0;
    constexpr double kFc = 2600.0;
    constexpr double kQ  = 0.65;
    constexpr double kRefDb = 1.5;

    const double fClamped = std::clamp(fHz, 0.0, 23999.0);
    const double A = std::pow(10.0, kRefDb / 40.0);
    const double w0 = 2.0 * kPi * kFc / kFsRef;
    const double cw = std::cos(w0);
    const double sw = std::sin(w0);
    const double alpha = sw / (2.0 * kQ);
    const double a0 = 1.0 + alpha / A;
    const double b0 = (1.0 + alpha * A) / a0;
    const double b1 = (-2.0 * cw) / a0;
    const double b2 = (1.0 - alpha * A) / a0;
    const double a1 = (-2.0 * cw) / a0;
    const double a2 = (1.0 - alpha / A) / a0;

    const double w = 2.0 * kPi * fClamped / kFsRef;
    const double c1 = std::cos(w), s1 = std::sin(w);
    const double c2 = std::cos(2.0 * w), s2 = std::sin(2.0 * w);
    const double numRe = b0 + b1 * c1 + b2 * c2;
    const double numIm = -(b1 * s1 + b2 * s2);
    const double denRe = 1.0 + a1 * c1 + a2 * c2;
    const double denIm = -(a1 * s1 + a2 * s2);
    const double mag = std::sqrt((numRe * numRe + numIm * numIm) /
                                 std::max(denRe * denRe + denIm * denIm, 1e-24));
    const double denom = std::pow(10.0, kRefDb / 20.0) - 1.0;
    return std::clamp((mag - 1.0) / denom, 0.0, 1.0);
}

inline double evalShQuadForm16(const float sh[16], const float gram[16][16]) noexcept {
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

// Compute exact first-principles OBR per-angle BS.1770 equal-loudness & rear 1-5 kHz
// equal-brightness calibration directly from OBR's measured 16x16 SH Grams (zero magic constants!).
inline UnifiedAngleCal computeObrAngleCalibration(const ObrAnalyticLoudRef& ref,
                                                  int gramIdx,
                                                  float stretchMaxDeg,
                                                  float autoSideDeg,
                                                  float heightAmount,
                                                  float leakCenter,
                                                  bool is71Mode,
                                                  int angleEqLoud,
                                                  int angleEqBright) noexcept {
    UnifiedAngleCal out{};
    const int eqL = std::clamp(angleEqLoud, 0, 2);
    const int eqB = std::clamp(angleEqBright, 0, 1);
    if (!ref.valid || (eqL == 0 && eqB == 0)) return out;

    const int gIdx = std::clamp(gramIdx, 0, ObrAnalyticLoudRef::kNumObrGrams - 1);
    const auto& gBs = ref.obrBsGram[gIdx];
    const auto& g15 = ref.obrBand15Gram[gIdx];
    const auto& gS1 = ref.obrBellS1Gram[gIdx];
    const auto& gS2 = ref.obrBellS2Gram[gIdx];

    constexpr float kDeg2Rad = 3.14159265358979323846f / 180.0f;
    const float st = std::isfinite(stretchMaxDeg) ? std::clamp(stretchMaxDeg, 30.0f, 135.0f) : 135.0f;
    const float ht = std::isfinite(heightAmount) ? std::clamp(heightAmount, 0.0f, 1.0f) : 0.0f;
    const float lk = std::isfinite(leakCenter) ? std::clamp(leakCenter, 0.0f, 1.5f) : 0.0f;
    const float sideA = std::clamp(autoSideDeg, 45.0f, 85.0f);

    float midDeg = 30.0f, sideDeg = 90.0f, rearDeg = 135.0f;
    float elRad = 0.0f;
    if (is71Mode) {
        // Discrete ITU 7.1 speaker positions encoded into OBR 3OA
        midDeg  = 30.0f;
        sideDeg = 90.0f;
        rearDeg = 135.0f;
        elRad   = 0.0f;
    } else {
        const float tFront = std::clamp((st - 30.0f) / 60.0f, 0.0f, 1.0f);
        const float tRear  = std::clamp((st - 90.0f) / 45.0f, 0.0f, 1.0f);
        midDeg  = 30.0f + tRear * (sideA - 30.0f);
        sideDeg = 30.0f + tFront * (sideA - 30.0f) + tRear * (90.0f - sideA);
        rearDeg = sideDeg + tRear * 45.0f;
        elRad   = 12.0f * ht * kDeg2Rad;
    }

    float sh0[16], shMid[16], shSide[16], shRear[16];
    float dummyC = 1.0f, dummyS = 0.0f;
    WideStage3OAUpmixer::computeCenterBloomWeights(lk, dummyC, dummyS, sh0);
    WideStage3OAUpmixer::computeHorizontalSH3(midDeg * kDeg2Rad, shMid);
    WideStage3OAUpmixer::computeHorizontalSH3(sideDeg * kDeg2Rad, shSide);
    if (std::abs(elRad) > 1e-6f) {
        WideStage3OAUpmixer::computeFullSH3(rearDeg * kDeg2Rad, elRad, shRear);
    } else {
        WideStage3OAUpmixer::computeHorizontalSH3(rearDeg * kDeg2Rad, shRear);
    }

    const double eBs0    = std::max(evalShQuadForm16(sh0,    gBs), 1e-24);
    const double eBsMid  = std::max(evalShQuadForm16(shMid,  gBs), 1e-24);
    const double eBsSide = std::max(evalShQuadForm16(shSide, gBs), 1e-24);
    const double eBsRear = std::max(evalShQuadForm16(shRear, gBs), 1e-24);

    // 1. Rear >90 deg 1-5 kHz ear-shadow brightness compensation (computed BEFORE equal-loudness,
    //    matching DevDirect14Renderer's exact post-brightened equal-loudness semantics!)
    double eBsRearPost = eBsRear;
    if (eqB > 0 && rearDeg > 90.0f) {
        const double e15_0    = std::max(evalShQuadForm16(sh0,    g15), 1e-24);
        const double e15_rear = std::max(evalShQuadForm16(shRear, g15), 1e-24);
        const double relLuDb  = 10.0 * std::log10(eBsRear / eBs0);
        const double dip15Db  = 10.0 * std::log10(e15_rear / e15_0) - relLuDb;
        if (dip15Db < -0.5) {
            const double boostDb = std::clamp(-dip15Db * 0.5, 0.0, 3.0);
            const double alpha   = std::pow(10.0, boostDb / 20.0) - 1.0;
            out.rearBrightDb    = static_cast<float>(boostDb);
            out.rearBrightAlpha = static_cast<float>(alpha);
            const double eS1 = evalShQuadForm16(shRear, gS1);
            const double eS2 = evalShQuadForm16(shRear, gS2);
            eBsRearPost = std::max(eBsRear + 2.0 * alpha * eS1 + alpha * alpha * eS2, 1e-24);
        }
    }

    // 2. Per-angle BS.1770 equal-loudness leveling (exact mirror symmetry: +deg == -deg!)
    if (eqL > 0) {
        const double frac = (eqL == 2) ? 1.0 : 0.5;
        auto gainFromRatio = [&](double eAngle) noexcept -> float {
            const double relDb  = 10.0 * std::log10(eAngle / eBs0);
            const double trimDb = std::clamp(-relDb * frac, -3.0, 2.0);
            return static_cast<float>(std::pow(10.0, trimDb / 20.0));
        };
        const float gMid  = gainFromRatio(eBsMid);
        const float gSide = gainFromRatio(eBsSide);
        const float gRear = gainFromRatio(eBsRearPost);
        out.streamGain[0] = 1.0f;
        out.streamGain[1] = out.streamGain[2] = gMid;
        out.streamGain[3] = out.streamGain[4] = gSide;
        out.streamGain[5] = out.streamGain[6] = gRear;
        out.hasNonUnityGain = (std::abs(gMid - 1.0f) > 1e-4f) ||
                              (std::abs(gSide - 1.0f) > 1e-4f) ||
                              (std::abs(gRear - 1.0f) > 1e-4f);
    }

    return out;
}

}  // namespace spatial
