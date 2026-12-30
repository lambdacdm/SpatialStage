#include "dsp/room_asset_registry.h"

#include <atomic>
#include <cstring>
#include <fstream>

#include "dsp/zlib_decompress.h"

namespace spatial::assets {

namespace {

struct AtomicBlobSlot {
    std::atomic<const uint8_t*> data{nullptr};
    std::atomic<size_t> size{0};
};

AtomicBlobSlot g_blobs[static_cast<size_t>(RoomAssetId::Count)]{};

bool readFileFallback(const char* relPath, std::vector<uint8_t>& out) {
    if (!relPath || !*relPath) return false;
    const char* prefixes[] = { "", "../", "../../", "../../../" };
    for (const char* pfx : prefixes) {
        std::string full = std::string(pfx) + relPath;
        std::ifstream f(full, std::ios::binary | std::ios::ate);
        if (!f.is_open()) continue;
        const std::streamoff sz = f.tellg();
        if (sz <= 28 || sz > (32 * 1024 * 1024)) continue;
        out.resize(static_cast<size_t>(sz));
        f.seekg(0, std::ios::beg);
        if (f.read(reinterpret_cast<char*>(out.data()), sz)) {
            return true;
        }
        out.clear();
    }
    return false;
}

uint32_t readU32Le(const uint8_t* p) noexcept {
    uint32_t v = 0;
    std::memcpy(&v, p, sizeof(v));
    return v;
}

}  // namespace

void registerBlob(RoomAssetId id, const uint8_t* data, size_t size) noexcept {
    const int idx = static_cast<int>(id);
    if (idx < 0 || idx >= static_cast<int>(RoomAssetId::Count) || !data || size == 0) return;
    g_blobs[static_cast<size_t>(idx)].size.store(size, std::memory_order_relaxed);
    g_blobs[static_cast<size_t>(idx)].data.store(data, std::memory_order_release);
}

BlobView findBlob(RoomAssetId id) noexcept {
    const int idx = static_cast<int>(id);
    if (idx < 0 || idx >= static_cast<int>(RoomAssetId::Count)) return {};
    const uint8_t* ptr = g_blobs[static_cast<size_t>(idx)].data.load(std::memory_order_acquire);
    if (!ptr) return {};
    const size_t sz = g_blobs[static_cast<size_t>(idx)].size.load(std::memory_order_relaxed);
    return { ptr, sz };
}

bool unpackCompressedRoom48k(RoomAssetId id,
                             const char* fallbackRelPath,
                             int expectedFrames,
                             int expectedBlocks,
                             std::array<std::vector<float>, 16>& outL,
                             std::array<std::vector<float>, 16>& outR) {
    for (int ch = 0; ch < 16; ++ch) {
        outL[static_cast<size_t>(ch)].assign(static_cast<size_t>(expectedFrames), 0.0f);
        outR[static_cast<size_t>(ch)].assign(static_cast<size_t>(expectedFrames), 0.0f);
    }

    const uint8_t* blobPtr = nullptr;
    size_t blobSize = 0;
    std::vector<uint8_t> fallbackBytes;
    const BlobView view = findBlob(id);
    if (view.data && view.size >= 28u) {
        blobPtr = view.data;
        blobSize = view.size;
    } else if (readFileFallback(fallbackRelPath, fallbackBytes) && fallbackBytes.size() >= 28u) {
        blobPtr = fallbackBytes.data();
        blobSize = fallbackBytes.size();
    } else {
        return false;
    }

    // Header: "SSRM" (4) + version (4) + numFrames (4) + numBlocks (4)
    //       + rawScaleBytes (4) + rawPayloadBytes (4) + zlibPayloadBytes (4) = 28 bytes
    if (std::memcmp(blobPtr, "SSRM", 4) != 0) return false;
    const uint32_t version = readU32Le(blobPtr + 4);
    const uint32_t numFrames = readU32Le(blobPtr + 8);
    const uint32_t numBlocks = readU32Le(blobPtr + 12);
    const uint32_t rawScaleBytes = readU32Le(blobPtr + 16);
    const uint32_t rawPayloadBytes = readU32Le(blobPtr + 20);
    const uint32_t zlibPayloadBytes = readU32Le(blobPtr + 24);

    constexpr int kBlockLen = 1024;
    const size_t totalSamples = 32u * static_cast<size_t>(expectedFrames);
    const size_t expectedScaleBytes = 32u * static_cast<size_t>(expectedBlocks) * sizeof(float);
    if (version != 1u ||
        numFrames != static_cast<uint32_t>(expectedFrames) ||
        numBlocks != static_cast<uint32_t>(expectedBlocks) ||
        rawScaleBytes != static_cast<uint32_t>(expectedScaleBytes) ||
        rawPayloadBytes != static_cast<uint32_t>(totalSamples * 2u) ||
        28u + static_cast<size_t>(rawScaleBytes) + static_cast<size_t>(zlibPayloadBytes) > blobSize) {
        return false;
    }

    const uint8_t* scalePtr = blobPtr + 28u;
    const uint8_t* zlibPtr = scalePtr + rawScaleBytes;

    std::vector<uint8_t> planar;
    if (!dsp_zlib::decompressToVector(zlibPtr, zlibPayloadBytes, rawPayloadBytes, planar)) {
        return false;
    }

    const uint8_t* loPlane = planar.data();
    const uint8_t* hiPlane = planar.data() + totalSamples;

    for (int ear = 0; ear < 2; ++ear) {
        auto& dstArr = (ear == 0) ? outL : outR;
        for (int ch = 0; ch < 16; ++ch) {
            const size_t chIdx = static_cast<size_t>(ear * 16 + ch);
            const size_t chBase = chIdx * static_cast<size_t>(expectedFrames);
            const size_t scaleBase = chIdx * static_cast<size_t>(expectedBlocks);
            float* dst = dstArr[static_cast<size_t>(ch)].data();

            uint16_t prev = 0;
            for (int b = 0; b < expectedBlocks; ++b) {
                float sc = 0.0f;
                std::memcpy(&sc, scalePtr + (scaleBase + static_cast<size_t>(b)) * sizeof(float), sizeof(float));
                const int s0 = b * kBlockLen;
                for (int i = 0; i < kBlockLen; ++i) {
                    const size_t p = chBase + static_cast<size_t>(s0 + i);
                    const uint16_t diff = static_cast<uint16_t>(loPlane[p]) |
                                          static_cast<uint16_t>(static_cast<uint16_t>(hiPlane[p]) << 8);
                    prev = static_cast<uint16_t>(prev + diff);
                    const int16_t sampleI16 = static_cast<int16_t>(prev);
                    dst[s0 + i] = static_cast<float>(sampleI16) * sc;
                }
            }
        }
    }
    return true;
}

}  // namespace spatial::assets
