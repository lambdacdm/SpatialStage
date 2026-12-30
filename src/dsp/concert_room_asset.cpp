// Classical Symphonic Concert Hall (Beranek Shoebox) (35.0 x 16.6 x 17.8 m, V=10341.8 m^3, r0=6.0 m)
// Lossless compressed binary loaded via spatial::assets (RCDATA 403 on Win32 / assets/concert_room.zbin fallback).
#include "dsp/concert_room_asset.h"

#include "dsp/room_asset_registry.h"

namespace spatial::concert_asset {

void unpackConcertRoomOnly48k(std::array<std::vector<float>, kNumSH>& outL,
                              std::array<std::vector<float>, kNumSH>& outR) {
    assets::unpackCompressedRoom48k(assets::RoomAssetId::Concert48k,
                                    "assets/concert_room.zbin",
                                    kNumFrames, kNumBlocks,
                                    outL, outR);
}

}  // namespace spatial::concert_asset
