#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

#include <zlib.h>

namespace spatial::dsp_zlib {

// Bounded streaming zlib inflate (uses zlib_inflate_static's inflateInit/inflate/inflateEnd,
// requiring ZERO uncompress.c and ZERO OS/Windows headers!).
inline bool decompressExact(const uint8_t* src, size_t srcLen,
                            uint8_t* dst, size_t dstLen) noexcept {
    if (!src || srcLen == 0 || !dst || dstLen == 0) return false;
    z_stream zs{};
    zs.next_in = const_cast<Bytef*>(reinterpret_cast<const Bytef*>(src));
    zs.avail_in = static_cast<uInt>(srcLen);
    zs.next_out = reinterpret_cast<Bytef*>(dst);
    zs.avail_out = static_cast<uInt>(dstLen);

    if (inflateInit(&zs) != Z_OK) return false;
    const int ret = inflate(&zs, Z_FINISH);
    const size_t produced = static_cast<size_t>(zs.total_out);
    inflateEnd(&zs);
    return (ret == Z_STREAM_END) && (produced == dstLen);
}

inline bool decompressToVector(const uint8_t* src, size_t srcLen,
                               size_t expectedUncompressedBytes,
                               std::vector<uint8_t>& out) {
    if (expectedUncompressedBytes == 0 || expectedUncompressedBytes > (64u * 1024u * 1024u)) {
        return false;
    }
    out.resize(expectedUncompressedBytes);
    if (!decompressExact(src, srcLen, out.data(), expectedUncompressedBytes)) {
        out.clear();
        return false;
    }
    return true;
}

}  // namespace spatial::dsp_zlib
