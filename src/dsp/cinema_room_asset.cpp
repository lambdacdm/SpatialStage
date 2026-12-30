// Commercial IMAX / Dolby Atmos Flagship Cinema (21.8 x 15.8 x 11.6 m, V=3995.5 m^3, r0=4.5 m)
// Lossless compressed binary loaded via spatial::assets (RCDATA 402 on Win32 / assets/cinema_room.zbin fallback).
#include "dsp/cinema_room_asset.h"

#include "dsp/room_asset_registry.h"

namespace spatial::cinema_asset {

void unpackCinemaRoomOnly48k(std::array<std::vector<float>, kNumSH>& outL,
                             std::array<std::vector<float>, kNumSH>& outR) {
    assets::unpackCompressedRoom48k(assets::RoomAssetId::Cinema48k,
                                    "assets/cinema_room.zbin",
                                    kNumFrames, kNumBlocks,
                                    outL, outR);
}

}  // namespace spatial::cinema_asset
