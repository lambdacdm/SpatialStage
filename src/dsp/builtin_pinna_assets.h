#pragma once

#include <array>
#include <cstdint>
#include <memory>
#include <vector>

#include "dsp/custom_sofa_3oa.h"
#include "dsp/discrete_pinna.h"

namespace spatial::builtin_pinna {

inline constexpr int kSampleRate = 48000;
inline constexpr int kNumProfiles = 3; // 0=MIT KEMAR, 1=SADIE II H20, 2=SADIE II D2
inline constexpr int kTaps3OA = 512;
inline constexpr int kTaps14 = 256;

// Unpack real measured 48 kHz 14-channel discrete dry HRIR (0=Kemar, 1=SadieII H20, 2=SADIE II D2).
bool unpackBuiltin14ch48k(PinnaProfileId profile, std::array<std::vector<float>, 14>& out14);

// Return cached immutable 48 kHz Dry 3OA MagLS ear snapshot (0=Kemar, 1=SadieII H20, 2=SADIE II D2).
std::shared_ptr<const DryEar3OASnapshot> getBuiltinDryEar3OA48k(PinnaProfileId profile);

}  // namespace spatial::builtin_pinna
