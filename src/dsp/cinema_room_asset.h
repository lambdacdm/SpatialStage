#pragma once

#include <array>
#include <cstdint>
#include <vector>

namespace spatial::cinema_asset {

inline constexpr int kSampleRate = 48000;
inline constexpr int kNumSH = 16;
inline constexpr int kNumFrames = 24576;
inline constexpr int kBlockLen = 1024;
inline constexpr int kNumBlocks = 24;
inline constexpr float kRefDistanceM = 3.000000f;
inline constexpr float kAmbientGainDb = -4.750000f;
inline constexpr float kReverberantGainDb = 0.0f;

// Unpack pure unscaled 48 kHz 16-ch physical Cinema Hall Room-Only 3OA BRIR (direct path excluded).
void unpackCinemaRoomOnly48k(std::array<std::vector<float>, kNumSH>& outL,
                             std::array<std::vector<float>, kNumSH>& outR);

}  // namespace spatial::cinema_asset
