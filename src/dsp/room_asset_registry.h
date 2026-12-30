#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace spatial::assets {

enum class RoomAssetId : int {
    Cinema48k = 0,
    Concert48k = 1,
    Count = 2
};

struct BlobView {
    const uint8_t* data = nullptr;
    size_t size = 0;
};

// Pure C++20 asset registry (ZERO windows.h / OS deps inside spatial_dsp!).
// Platform layers (e.g. src/platform/win32_dsp_assets.cpp) register embedded RCDATA blobs
// at startup; headless/non-Win32 builds automatically fall back to loading assets/*.zbin from disk.
void registerBlob(RoomAssetId id, const uint8_t* data, size_t size) noexcept;
BlobView findBlob(RoomAssetId id) noexcept;

bool unpackCompressedRoom48k(RoomAssetId id,
                             const char* fallbackRelPath,
                             int expectedFrames,
                             int expectedBlocks,
                             std::array<std::vector<float>, 16>& outL,
                             std::array<std::vector<float>, 16>& outR);

}  // namespace spatial::assets
