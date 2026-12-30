#pragma once

#include <array>
#include <cstdint>
#include <vector>

namespace spatial::concert_asset {

inline constexpr int kSampleRate = 48000;
inline constexpr int kNumSH = 16;
inline constexpr int kNumFrames = 81920;
inline constexpr int kBlockLen = 1024;
inline constexpr int kNumBlocks = 80;
inline constexpr float kRefDistanceM = 6.000000f;
inline constexpr float kAmbientGainDb = -4.750000f;
inline constexpr float kReverberantGainDb = 0.0f;

// Unpack pure unscaled 48 kHz 16-ch physical Classical Symphonic Concert Hall (Beranek Shoebox) Room-Only 3OA BRIR (direct path excluded).
void unpackConcertRoomOnly48k(std::array<std::vector<float>, kNumSH>& outL,
                             std::array<std::vector<float>, kNumSH>& outR);

}  // namespace spatial::concert_asset
