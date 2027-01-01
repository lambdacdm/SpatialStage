#pragma once

#include <array>
#include <cstdint>
#include <vector>

namespace spatial::ku100_d1_asset {

inline constexpr int kSampleRate = 48000;
inline constexpr int kNumAngles = 37;   // 0..180 deg in 5 deg steps (bilaterally symmetric)
inline constexpr float kAngleStepDeg = 5.0f;
inline constexpr int kTaps = 320;
inline constexpr float kFarPrePadSec = 0.0f / 48000.0f; // 0 for minimum-phase (no pre-ringing!)
inline constexpr float kObrAmbientDirectAlpha = 0.97722873f;

// Exact Kistler-Wightman / Kulkarni pure excess contralateral delay (seconds >= 0) restored via
// all-pass fractional delay onto the minimum-phase far ear so total ITD = tau_minPhase + tau_excess == kPhysItdSec!
inline constexpr std::array<float, kNumAngles> kItdSec = {
    0.00000000e+00f, 4.12801021e-05f, 8.34156206e-05f, 1.25884122e-04f, 1.70288305e-04f, 2.15003753e-04f,
    2.59261086e-04f, 3.02079586e-04f, 3.49754229e-04f, 3.89721765e-04f, 4.33333399e-04f, 4.77161460e-04f,
    5.14710235e-04f, 5.53587330e-04f, 5.94058686e-04f, 6.31857639e-04f, 6.70819618e-04f, 6.91173448e-04f,
    6.85753757e-04f, 6.77189053e-04f, 6.50078865e-04f, 6.16949366e-04f, 5.64173176e-04f, 5.26376106e-04f,
    4.98233058e-04f, 4.60583011e-04f, 4.23184982e-04f, 3.83704260e-04f, 3.44320165e-04f, 3.03066575e-04f,
    2.63226909e-04f, 2.21168375e-04f, 1.77668794e-04f, 1.33710373e-04f, 9.03126324e-05f, 4.50656160e-05f,
    0.00000000e+00f,
};

// Total measured physical 150-1500 Hz contralateral ITD (seconds >= 0) from official SADIE-II D1 SOFA.
inline constexpr std::array<float, kNumAngles> kPhysItdSec = {
    0.00000000e+00f, 5.32685023e-05f, 1.06518581e-04f, 1.58559631e-04f, 2.10232848e-04f, 2.61828385e-04f,
    3.12487965e-04f, 3.63544082e-04f, 4.21539774e-04f, 4.86409346e-04f, 5.66180648e-04f, 6.44275185e-04f,
    6.98127640e-04f, 7.32370867e-04f, 7.54485875e-04f, 7.70098957e-04f, 7.80079885e-04f, 7.86326158e-04f,
    7.88653397e-04f, 7.86920710e-04f, 7.80062989e-04f, 7.67625174e-04f, 7.47913032e-04f, 7.13024799e-04f,
    6.50842785e-04f, 5.66971991e-04f, 4.94887664e-04f, 4.37246877e-04f, 3.87316657e-04f, 3.40873728e-04f,
    2.94126301e-04f, 2.47136392e-04f, 1.99494077e-04f, 1.50280980e-04f, 1.01430728e-04f, 5.04146905e-05f,
    0.00000000e+00f,
};

// Unpack official 48 kHz full-resolution 3D-DF-equalized, bilateral-symmetrized, ITD-factored
// University of York SADIE II Subject D1 (Neumann KU100) horizontal half-ring HRIRs:
//   [angleIdx 0..36][0 = Near/Ipsilateral aligned, 1 = Far/Contralateral ITD-removed][0..kTaps-1].
// Returns false only on corrupted compressed asset.
bool unpackHorizontalHalfRing48k(std::vector<float>& outFlat);

}  // namespace spatial::ku100_d1_asset
