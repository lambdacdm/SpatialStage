#include "app/autoeq_store.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <bcrypt.h>
#include <shlobj.h>
#include <winhttp.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <unordered_map>
#include <unordered_set>

#include "audio/audio_device.h"

namespace spatial {

namespace {

constexpr size_t kMaxUncompressedDbBytes = 16u * 1024u * 1024u;
constexpr size_t kMaxIndexHttpBytes      = 4u * 1024u * 1024u;
constexpr size_t kMaxPeqHttpBytes        = 64u * 1024u;
constexpr int    kMaxCachedProfileFiles  = 500;
constexpr char   kCacheMagic[8]          = { 'S', 'S', 'A', 'C', 'V', '1', '\0', '\0' };

inline uint16_t readU16LE(const uint8_t* p) noexcept {
    return static_cast<uint16_t>(p[0]) | (static_cast<uint16_t>(p[1]) << 8);
}

inline int16_t readI16LE(const uint8_t* p) noexcept {
    return static_cast<int16_t>(readU16LE(p));
}

inline uint32_t readU32LE(const uint8_t* p) noexcept {
    return static_cast<uint32_t>(p[0]) |
           (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) |
           (static_cast<uint32_t>(p[3]) << 24);
}

inline int32_t readI32LE(const uint8_t* p) noexcept {
    return static_cast<int32_t>(readU32LE(p));
}

inline void writeU32LE(uint8_t* p, uint32_t v) noexcept {
    p[0] = static_cast<uint8_t>(v & 0xFFu);
    p[1] = static_cast<uint8_t>((v >> 8) & 0xFFu);
    p[2] = static_cast<uint8_t>((v >> 16) & 0xFFu);
    p[3] = static_cast<uint8_t>((v >> 24) & 0xFFu);
}

inline char toLowerAsciiChar(char c) noexcept {
    const unsigned char uc = static_cast<unsigned char>(c);
    return (uc >= 'A' && uc <= 'Z') ? static_cast<char>(uc + ('a' - 'A')) : c;
}

std::string toLowerAsciiStr(std::string_view s) {
    std::string out;
    out.reserve(s.size());
    for (char c : s) out.push_back(toLowerAsciiChar(c));
    return out;
}

int hexVal(char c) noexcept {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
    if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
    return -1;
}

// Decode valid %XX hex escapes ONCE; preserves literal '%' if not followed by 2 hex digits.
// Rejects NUL (%00) and ASCII control bytes (< 0x20 or 0x7F).
bool percentDecodeOnceSafe(std::string_view in, std::string& out) {
    out.clear();
    out.reserve(in.size());
    for (size_t i = 0; i < in.size(); ++i) {
        if (in[i] == '%' && i + 2 < in.size()) {
            const int hi = hexVal(in[i + 1]);
            const int lo = hexVal(in[i + 2]);
            if (hi >= 0 && lo >= 0) {
                const uint8_t b = static_cast<uint8_t>((hi << 4) | lo);
                if (b < 0x20 || b == 0x7F) return false;
                out.push_back(static_cast<char>(b));
                i += 2;
                continue;
            }
        }
        const uint8_t raw = static_cast<uint8_t>(in[i]);
        if (raw < 0x20 || raw == 0x7F) return false;
        out.push_back(in[i]);
    }
    return true;
}

// Fold common Latin-1 Supplement UTF-8 accented letters (U+00C0..U+00FF) to plain ASCII lowercase.
bool tryFoldLatinUtf8(const uint8_t* p, size_t rem, char& outChar, size_t& consumed) noexcept {
    if (rem < 2 || p[0] != 0xC3) return false;
    const uint8_t b1 = p[1];
    consumed = 2;
    if ((b1 >= 0x80 && b1 <= 0x85) || (b1 >= 0xA0 && b1 <= 0xA5)) { outChar = 'a'; return true; }
    if (b1 == 0x87 || b1 == 0xA7) { outChar = 'c'; return true; }
    if ((b1 >= 0x88 && b1 <= 0x8B) || (b1 >= 0xA8 && b1 <= 0xAB)) { outChar = 'e'; return true; }
    if ((b1 >= 0x8C && b1 <= 0x8F) || (b1 >= 0xAC && b1 <= 0xAF)) { outChar = 'i'; return true; }
    if (b1 == 0x91 || b1 == 0xB1) { outChar = 'n'; return true; }
    if ((b1 >= 0x92 && b1 <= 0x96) || b1 == 0x98 || (b1 >= 0xB2 && b1 <= 0xB6) || b1 == 0xB8) { outChar = 'o'; return true; }
    if ((b1 >= 0x99 && b1 <= 0x9C) || (b1 >= 0xB9 && b1 <= 0xBC)) { outChar = 'u'; return true; }
    if (b1 == 0x9D || b1 == 0xBD || b1 == 0xBF) { outChar = 'y'; return true; }
    return false;
}

bool isValidUtf8Seq(const uint8_t* p, size_t rem, size_t& seqLen) noexcept {
    if (rem == 0) return false;
    const uint8_t c0 = p[0];
    if (c0 < 0x80) { seqLen = 1; return true; }
    if ((c0 & 0xE0) == 0xC0) {
        if (rem < 2 || (p[1] & 0xC0) != 0x80) return false;
        const uint32_t cp = ((c0 & 0x1Fu) << 6) | (p[1] & 0x3Fu);
        if (cp < 0x80) return false;
        seqLen = 2;
        return true;
    }
    if ((c0 & 0xF0) == 0xE0) {
        if (rem < 3 || (p[1] & 0xC0) != 0x80 || (p[2] & 0xC0) != 0x80) return false;
        const uint32_t cp = ((c0 & 0x0Fu) << 12) | ((p[1] & 0x3Fu) << 6) | (p[2] & 0x3Fu);
        if (cp < 0x800 || (cp >= 0xD800 && cp <= 0xDFFF)) return false;
        seqLen = 3;
        return true;
    }
    if ((c0 & 0xF8) == 0xF0) {
        if (rem < 4 || (p[1] & 0xC0) != 0x80 || (p[2] & 0xC0) != 0x80 || (p[3] & 0xC0) != 0x80) return false;
        const uint32_t cp = ((c0 & 0x07u) << 18) | ((p[1] & 0x3Fu) << 12) | ((p[2] & 0x3Fu) << 6) | (p[3] & 0x3Fu);
        if (cp < 0x10000 || cp > 0x10FFFF) return false;
        seqLen = 4;
        return true;
    }
    return false;
}

std::string makeCatalogKey(const std::string& src, const std::string& rig, const std::string& leaf) {
    return src + "|" + rig + "|" + leaf;
}

}  // namespace

AutoEqStore::~AutoEqStore() {
    shutdown();
}

void AutoEqStore::shutdown() {
    {
        std::lock_guard<std::mutex> lk(netMu_);
        stopWorker_ = true;
        if (activeHttpRequest_) {
            // Cancel ONLY the active in-flight HINTERNET request so synchronous WinHttpSend/Read unblocks;
            // workerLoop owns closing hConnect / hSession strictly on its own thread (zero cross-thread UAF!).
            WinHttpCloseHandle(static_cast<HINTERNET>(activeHttpRequest_));
            activeHttpRequest_ = nullptr;
        }
    }
    netCv_.notify_all();
    if (workerThread_.joinable()) {
        workerThread_.join();
    }
}

uint32_t AutoEqStore::computeCrc32(const uint8_t* data, size_t len) noexcept {
    static uint32_t table[256] = {};
    static bool inited = false;
    if (!inited) {
        for (uint32_t i = 0; i < 256; ++i) {
            uint32_t c = i;
            for (int k = 0; k < 8; ++k) {
                c = (c & 1u) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
            }
            table[i] = c;
        }
        inited = true;
    }
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0; i < len; ++i) {
        crc = table[(crc ^ data[i]) & 0xFFu] ^ (crc >> 8);
    }
    return crc ^ 0xFFFFFFFFu;
}

bool AutoEqStore::decompressLz4Block(const uint8_t* src, size_t srcLen,
                                     uint8_t* dst, size_t dstLen) noexcept {
    if (!src || !dst) return false;
    if (dstLen == 0) return srcLen == 0;

    size_t ip = 0;
    size_t op = 0;
    while (ip < srcLen) {
        const uint8_t tok = src[ip++];
        size_t litLen = static_cast<size_t>(tok >> 4);
        if (litLen == 15u) {
            while (true) {
                if (ip >= srcLen) return false;
                const uint8_t extra = src[ip++];
                if (litLen > dstLen - op) return false;
                litLen += extra;
                if (extra != 255u) break;
            }
        }
        if (litLen > srcLen - ip || litLen > dstLen - op) return false;
        if (litLen > 0) {
            std::memcpy(dst + op, src + ip, litLen);
            ip += litLen;
            op += litLen;
        }
        if (ip >= srcLen) break;

        if (srcLen - ip < 2u) return false;
        const size_t offset = static_cast<size_t>(src[ip]) | (static_cast<size_t>(src[ip + 1]) << 8);
        ip += 2u;
        if (offset == 0u || offset > op) return false;

        size_t matchLen = static_cast<size_t>(tok & 0x0Fu) + 4u;
        if ((tok & 0x0Fu) == 15u) {
            while (true) {
                if (ip >= srcLen) return false;
                const uint8_t extra = src[ip++];
                if (matchLen > dstLen - op) return false;
                matchLen += extra;
                if (extra != 255u) break;
            }
        }
        if (matchLen > dstLen - op) return false;
        // Byte-by-byte copy handles overlapping matches (offset < matchLen) safely.
        const size_t matchSrc = op - offset;
        for (size_t k = 0; k < matchLen; ++k) {
            dst[op + k] = dst[matchSrc + k];
        }
        op += matchLen;
    }
    return op == dstLen;
}

std::string AutoEqStore::sha256Hex(std::string_view data) {
    BCRYPT_ALG_HANDLE hAlg = nullptr;
    BCRYPT_HASH_HANDLE hHash = nullptr;
    std::array<uint8_t, 32> digest{};
    bool ok = false;

    if (BCryptOpenAlgorithmProvider(&hAlg, BCRYPT_SHA256_ALGORITHM, nullptr, 0) >= 0) {
        if (BCryptCreateHash(hAlg, &hHash, nullptr, 0, nullptr, 0, 0) >= 0) {
            PUCHAR ptr = reinterpret_cast<PUCHAR>(const_cast<char*>(data.data()));
            if (BCryptHashData(hHash, ptr, static_cast<ULONG>(data.size()), 0) >= 0 &&
                BCryptFinishHash(hHash, digest.data(), static_cast<ULONG>(digest.size()), 0) >= 0) {
                ok = true;
            }
            BCryptDestroyHash(hHash);
        }
        BCryptCloseAlgorithmProvider(hAlg, 0);
    }

    if (!ok) {
        // Fallback deterministic 64-bit FNV-1a hex if CNG unavailable
        uint64_t h1 = 14695981039346656037ULL;
        uint64_t h2 = 1099511628211ULL;
        for (char c : data) {
            h1 ^= static_cast<uint8_t>(c); h1 *= 1099511628211ULL;
            h2 ^= static_cast<uint8_t>(c) ^ 0x5Au; h2 *= 14695981039346656037ULL;
        }
        char buf[33];
        std::snprintf(buf, sizeof(buf), "%016llx%016llx",
                      static_cast<unsigned long long>(h1), static_cast<unsigned long long>(h2));
        return std::string(buf);
    }

    static constexpr char kHex[] = "0123456789abcdef";
    std::string hex;
    hex.reserve(64);
    for (uint8_t b : digest) {
        hex.push_back(kHex[b >> 4]);
        hex.push_back(kHex[b & 0x0Fu]);
    }
    return hex;
}

std::string AutoEqStore::sanitizeDisplayUtf8(std::string_view raw, size_t maxBytes) {
    std::string out;
    out.reserve(std::min(raw.size(), maxBytes));
    const auto* p = reinterpret_cast<const uint8_t*>(raw.data());
    size_t i = 0;
    while (i < raw.size() && out.size() < maxBytes) {
        size_t seqLen = 0;
        if (!isValidUtf8Seq(p + i, raw.size() - i, seqLen)) {
            ++i;
            continue;
        }
        if (seqLen == 1) {
            const uint8_t c = p[i];
            if (c < 0x20 || c == 0x7F) {
                ++i;
                continue;
            }
        }
        if (out.size() + seqLen > maxBytes) break;
        out.append(reinterpret_cast<const char*>(p + i), seqLen);
        i += seqLen;
    }
    // Trim leading/trailing spaces
    while (!out.empty() && out.front() == ' ') out.erase(out.begin());
    while (!out.empty() && out.back() == ' ') out.pop_back();
    return out;
}

std::string AutoEqStore::normalizeSearchString(std::string_view raw, bool stripSpaces) {
    std::string out;
    out.reserve(raw.size());
    const auto* p = reinterpret_cast<const uint8_t*>(raw.data());
    size_t i = 0;
    bool prevSpace = true;
    while (i < raw.size()) {
        char folded = 0;
        size_t consumed = 0;
        if (tryFoldLatinUtf8(p + i, raw.size() - i, folded, consumed)) {
            out.push_back(folded);
            prevSpace = false;
            i += consumed;
            continue;
        }
        const uint8_t c = p[i];
        if (c < 0x80) {
            const char lc = toLowerAsciiChar(static_cast<char>(c));
            const bool isAlnum = (lc >= 'a' && lc <= 'z') || (lc >= '0' && lc <= '9');
            if (isAlnum) {
                out.push_back(lc);
                prevSpace = false;
            } else if (!stripSpaces && !prevSpace) {
                out.push_back(' ');
                prevSpace = true;
            }
            ++i;
        } else {
            size_t seqLen = 0;
            if (isValidUtf8Seq(p + i, raw.size() - i, seqLen)) {
                out.append(reinterpret_cast<const char*>(p + i), seqLen);
                prevSpace = false;
                i += seqLen;
            } else {
                ++i;
            }
        }
    }
    while (!out.empty() && out.back() == ' ') out.pop_back();
    return out;
}

namespace {

// Splits ASCII letter<->digit boundaries for headphone model names ("HD490" -> "hd 490", "K701" -> "k 701")
// without ever splitting source names like "oratory1990"!
std::string normalizeNameWithDigitSplits(std::string_view raw) {
    std::string out;
    out.reserve(raw.size() + 8);
    const auto* p = reinterpret_cast<const uint8_t*>(raw.data());
    size_t i = 0;
    // 0 = space/none, 1 = letter, 2 = digit, 3 = non-ascii
    int prevType = 0;
    while (i < raw.size()) {
        char folded = 0;
        size_t consumed = 0;
        if (tryFoldLatinUtf8(p + i, raw.size() - i, folded, consumed)) {
            if (prevType == 2) out.push_back(' ');
            out.push_back(folded);
            prevType = 1;
            i += consumed;
            continue;
        }
        const uint8_t c = p[i];
        if (c < 0x80) {
            const char lc = toLowerAsciiChar(static_cast<char>(c));
            const bool isLet = (lc >= 'a' && lc <= 'z');
            const bool isDig = (lc >= '0' && lc <= '9');
            if (isLet || isDig) {
                const int curType = isLet ? 1 : 2;
                if ((prevType == 1 && curType == 2) || (prevType == 2 && curType == 1)) {
                    out.push_back(' ');
                }
                out.push_back(lc);
                prevType = curType;
            } else if (prevType != 0) {
                out.push_back(' ');
                prevType = 0;
            }
            ++i;
        } else {
            size_t seqLen = 0;
            if (isValidUtf8Seq(p + i, raw.size() - i, seqLen)) {
                out.append(reinterpret_cast<const char*>(p + i), seqLen);
                prevType = 3;
                i += seqLen;
            } else {
                ++i;
            }
        }
    }
    while (!out.empty() && out.back() == ' ') out.pop_back();
    return out;
}

// Model deduplication key: identical to compact search key except preserves '+' so distinct models
// ("Beats Studio Buds +" vs "Beats Studio Buds", "CCA CRA+" vs "CCA CRA") never collapse!
std::string makeModelDedupKey(std::string_view raw) {
    std::string out;
    out.reserve(raw.size());
    const auto* p = reinterpret_cast<const uint8_t*>(raw.data());
    size_t i = 0;
    while (i < raw.size()) {
        char folded = 0;
        size_t consumed = 0;
        if (tryFoldLatinUtf8(p + i, raw.size() - i, folded, consumed)) {
            out.push_back(folded);
            i += consumed;
            continue;
        }
        const uint8_t c = p[i];
        if (c < 0x80) {
            const char lc = toLowerAsciiChar(static_cast<char>(c));
            if ((lc >= 'a' && lc <= 'z') || (lc >= '0' && lc <= '9') || lc == '+') {
                out.push_back(lc);
            }
            ++i;
        } else {
            size_t seqLen = 0;
            if (isValidUtf8Seq(p + i, raw.size() - i, seqLen)) {
                out.append(reinterpret_cast<const char*>(p + i), seqLen);
                i += seqLen;
            } else {
                ++i;
            }
        }
    }
    return out;
}

bool hasWordStartMatch(const std::string& haystack, const std::string& tok) noexcept {
    if (tok.empty() || haystack.size() < tok.size()) return false;
    if (haystack.rfind(tok, 0) == 0) return true;
    size_t pos = 0;
    while ((pos = haystack.find(' ', pos)) != std::string::npos) {
        ++pos;
        if (pos + tok.size() <= haystack.size() &&
            std::memcmp(haystack.data() + pos, tok.data(), tok.size()) == 0) {
            return true;
        }
    }
    return false;
}

bool isHigherQualityCanonical(const AutoEqCatalogItem& a, const AutoEqCatalogItem& b) noexcept {
    if (a.hasRawProfile != b.hasRawProfile) return a.hasRawProfile;
    if (a.authority != b.authority) return a.authority > b.authority;
    const bool aHd = (a.hd650EntryIdx >= 0);
    const bool bHd = (b.hd650EntryIdx >= 0);
    if (aHd != bHd) return aHd;
    if (a.isRecommended != b.isRecommended) return a.isRecommended;
    if (a.name.size() != b.name.size()) return a.name.size() < b.name.size();
    return a.key < b.key;
}

}  // namespace

std::string AutoEqStore::expandChineseBrandAliases(std::string_view query) {
    struct AliasPair { const char* zh; const char* en; };
    // Ordered longest-first so "森海塞尔" matches before "森海", "拜雅动力" before "拜雅", etc.
    static constexpr AliasPair kAliases[] = {
        { "森海塞尔", " sennheiser " }, { "森海", " sennheiser " },
        { "铁三角",   " audio technica " },
        { "拜亚动力", " beyerdynamic " }, { "拜雅动力", " beyerdynamic " }, { "拜亚", " beyerdynamic " }, { "拜雅", " beyerdynamic " },
        { "索尼",     " sony " }, { "大法", " sony " },
        { "水月雨",   " moondrop " },
        { "飞傲",     " fiio " },
        { "漫步者",   " edifier " },
        { "罗技",     " logitech " },
        { "雷蛇",     " razer " },
        { "赛睿",     " steelseries " },
        { "极度未知", " hyperx " }, { "金士顿", " hyperx " },
        { "海盗船",   " corsair " },
        { "苹果",     " apple " },
        { "博士",     " bose " },
        { "海菲曼",   " hifiman " }, { "男人家", " hifiman " },
        { "舒尔",     " shure " },
        { "爱科技",   " akg " },
        { "天龙",     " denon " },
        { "劲浪",     " focal " },
        { "歌德",     " grado " },
        { "兴戈",     " simgot " },
        { "达音科",   " dunu " },
        { "天使吉米", " tanchjim " },
        { "弱水时砂", " rose " },
        { "七赫兹",   " 7hz " },
        { "小米",     " xiaomi " },
        { "华为",     " huawei " },
        { "三星",     " samsung " },
        { "马歇尔",   " marshall " },
        { "杰士",     " klipsch " },
        { "创新",     " creative " },
        { "威士顿",   " westone " },
        { "音特美",   " etymotic " },
        { "飞利浦",   " philips " },
        { "先锋",     " pioneer " },
        { "雅马哈",   " yamaha " },
        { "松下",     " panasonic " },
        { "安克",     " soundcore " }, { "声阔", " soundcore " },
        { "万魔",     " 1more " },
        { "魅族",     " meizu " },
        { "一加",     " oneplus " },
        { "华硕",     " asus " },
        { "头戴式",   " " }, { "入耳式", " " }, { "耳机", " " },
    };

    std::string s(query);
    for (const auto& a : kAliases) {
        const std::string_view zh(a.zh);
        size_t pos = 0;
        while ((pos = s.find(zh, pos)) != std::string::npos) {
            s.replace(pos, zh.size(), a.en);
            pos += std::strlen(a.en);
        }
    }
    return s;
}

std::string AutoEqStore::percentEncodeRfc3986Segment(std::string_view seg) {
    static constexpr char kHex[] = "0123456789ABCDEF";
    std::string out;
    out.reserve(seg.size() * 2);
    for (unsigned char c : seg) {
        const bool unreserved = (c >= 'A' && c <= 'Z') ||
                                (c >= 'a' && c <= 'z') ||
                                (c >= '0' && c <= '9') ||
                                c == '-' || c == '.' || c == '_' || c == '~';
        if (unreserved) {
            out.push_back(static_cast<char>(c));
        } else {
            out.push_back('%');
            out.push_back(kHex[c >> 4]);
            out.push_back(kHex[c & 0x0Fu]);
        }
    }
    return out;
}

bool AutoEqStore::canonicalizeIndexLink(std::string_view mdRelUrl,
                                        std::string& outSource,
                                        std::string& outRigFolder,
                                        std::string& outLeafFolder,
                                        std::string& outEncodedPeqRelUrl) {
    if (mdRelUrl.size() < 4 || mdRelUrl.size() > 1024) return false;
    if (mdRelUrl.rfind("./", 0) != 0) return false;
    mdRelUrl.remove_prefix(2);
    while (!mdRelUrl.empty() && mdRelUrl.back() == '/') mdRelUrl.remove_suffix(1);
    if (mdRelUrl.empty()) return false;

    std::string decoded;
    if (!percentDecodeOnceSafe(mdRelUrl, decoded)) return false;

    // Split on '/' and reject traversal / backslash / empty segments
    std::vector<std::string> segs;
    size_t start = 0;
    while (start <= decoded.size()) {
        size_t slash = decoded.find('/', start);
        if (slash == std::string::npos) slash = decoded.size();
        const std::string seg = decoded.substr(start, slash - start);
        if (seg.empty() || seg == "." || seg == "..") return false;
        if (seg.find('\\') != std::string::npos) return false;
        for (unsigned char ch : seg) {
            if (ch < 0x20 || ch == 0x7F) return false;
        }
        segs.push_back(seg);
        if (slash == decoded.size()) break;
        start = slash + 1;
    }

    if (segs.size() != 3) return false;
    outSource = segs[0];
    outRigFolder = segs[1];
    outLeafFolder = segs[2];

    const std::string peqFilename = outLeafFolder + " ParametricEQ.txt";
    outEncodedPeqRelUrl =
        percentEncodeRfc3986Segment(outSource) + "/" +
        percentEncodeRfc3986Segment(outRigFolder) + "/" +
        percentEncodeRfc3986Segment(outLeafFolder) + "/" +
        percentEncodeRfc3986Segment(peqFilename);
    return true;
}

std::vector<CloudIndexEntry> AutoEqStore::parseRemoteIndexMd(std::string_view mdText) {
    std::vector<CloudIndexEntry> out;
    out.reserve(4096);
    size_t pos = 0;
    while (pos < mdText.size() && out.size() < 32768) {
        size_t eol = mdText.find('\n', pos);
        if (eol == std::string_view::npos) eol = mdText.size();
        std::string_view line = mdText.substr(pos, eol - pos);
        pos = (eol < mdText.size()) ? (eol + 1) : mdText.size();
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ' || line.back() == '\t')) {
            line.remove_suffix(1);
        }
        if (line.size() < 8 || line.size() > 2048) continue;
        if (line.rfind("- [", 0) != 0) continue;

        // Balanced bracket scan for display name (handles nested [...] cleanly)
        int depth = 0;
        size_t splitIdx = std::string_view::npos;
        for (size_t i = 2; i + 1 < line.size(); ++i) {
            if (line[i] == '[') ++depth;
            else if (line[i] == ']') {
                --depth;
                if (depth == 0 && line[i + 1] == '(') {
                    splitIdx = i;
                    break;
                }
            }
        }
        if (splitIdx == std::string_view::npos) continue;

        const std::string disp = sanitizeDisplayUtf8(line.substr(3, splitIdx - 3), 160);
        if (disp.empty()) continue;

        const std::string_view rest = line.substr(splitIdx + 2);
        // Prefer ") by " delimiter to survive nested parentheses like "(ANC Off)" or "(80 Ohm) (fresh)"
        size_t endIdx = rest.rfind(") by ");
        if (endIdx == std::string_view::npos) {
            if (!rest.empty() && rest.back() == ')') endIdx = rest.size() - 1;
            else continue;
        }
        const std::string_view relUrl = rest.substr(0, endIdx);

        CloudIndexEntry entry{};
        if (!canonicalizeIndexLink(relUrl, entry.source, entry.rigFolder, entry.leafFolder, entry.encodedPeqRelUrl)) {
            continue;
        }
        entry.displayName = disp;
        entry.relFolderPath = entry.source + "/" + entry.rigFolder + "/" + entry.leafFolder;
        out.push_back(std::move(entry));
    }
    return out;
}

void AutoEqStore::classifyRigMeta(const std::string& source, const std::string& rigFolder,
                                  HeadphoneFormFactor& outForm, uint8_t& outAuth,
                                  float& outTargetBassDb, std::string& outRigDisp) {
    const std::string rfLow = toLowerAsciiStr(rigFolder);
    const std::string srcLow = toLowerAsciiStr(source);

    if (rfLow.find("earbud") != std::string::npos) outForm = HeadphoneFormFactor::Earbud;
    else if (rfLow.find("in-ear") != std::string::npos) outForm = HeadphoneFormFactor::InEar;
    else if (rfLow.find("on-ear") != std::string::npos) outForm = HeadphoneFormFactor::OnEar;
    else outForm = HeadphoneFormFactor::OverEar;

    if (outForm == HeadphoneFormFactor::OverEar || outForm == HeadphoneFormFactor::OnEar) {
        outTargetBassDb = 6.0f;
    } else if (rfLow.find("5128") != std::string::npos || rfLow.find("4620") != std::string::npos) {
        outTargetBassDb = 6.5f;
    } else if (srcLow == "hypethesonics" && rfLow.find("ra0045") != std::string::npos) {
        outTargetBassDb = 6.0f;
    } else if (outForm == HeadphoneFormFactor::Earbud && (srcLow == "regan cipher" || srcLow == "super review")) {
        outTargetBassDb = 6.0f;
    } else {
        outTargetBassDb = 8.0f;
    }

    outRigDisp.clear();
    if (rfLow.find("5128") != std::string::npos) outRigDisp = "B&K 5128";
    else if (rfLow.find("4620") != std::string::npos) outRigDisp = "B&K 4620";
    else if (rfLow.find("43ag") != std::string::npos) outRigDisp = "GRAS 43AG";
    else if (rfLow.find("ra0045") != std::string::npos) outRigDisp = "GRAS RA0045";
    else if (rfLow.find("hms") != std::string::npos) outRigDisp = "HMS II.3";
    else if (rfLow.find("ears") != std::string::npos) outRigDisp = "EARS+711";
    else if (rfLow.find("711") != std::string::npos) outRigDisp = "IEC 711";

    if (outForm == HeadphoneFormFactor::OverEar || outForm == HeadphoneFormFactor::OnEar) {
        if (srcLow == "oratory1990") outAuth = 100;
        else if (srcLow == "crinacle" && rfLow.find("43ag") != std::string::npos) outAuth = 94;
        else if (srcLow == "rtings" && rfLow.find("5128") != std::string::npos) outAuth = 90;
        else if (srcLow == "rtings") outAuth = 85;
        else if (srcLow == "kuulokenurkka") outAuth = 80;
        else if (srcLow == "hypethesonics") outAuth = 76;
        else if (srcLow == "innerfidelity") outAuth = 74;
        else if (srcLow == "headphone.com legacy") outAuth = 70;
        else if (srcLow == "crinacle") outAuth = 66;
        else outAuth = 55;
    } else {
        if (srcLow == "crinacle" && rfLow.find("4620") != std::string::npos) outAuth = 100;
        else if (srcLow == "rtings" && rfLow.find("5128") != std::string::npos) outAuth = 96;
        else if (srcLow == "oratory1990") outAuth = 94;
        else if (srcLow == "hypethesonics" && (rfLow.find("5128") != std::string::npos || rfLow.find("ra0045") != std::string::npos)) outAuth = 90;
        else if (srcLow == "crinacle") outAuth = 88;
        else if (srcLow == "super review") outAuth = 80;
        else if (srcLow == "rtings") outAuth = 76;
        else if (srcLow == "innerfidelity") outAuth = 68;
        else if (srcLow == "headphone.com legacy") outAuth = 64;
        else outAuth = 55;
    }
}

bool AutoEqStore::loadFromMemory(const uint8_t* data, size_t size) {
    if (!data || size < 72u) return false;
    if (std::memcmp(data, "SSAEQDB1", 8) != 0) return false;

    const uint32_t version = readU32LE(data + 8);
    const uint32_t flags   = readU32LE(data + 12);
    const uint32_t uncompSize = readU32LE(data + 16);
    const uint32_t compSize   = readU32LE(data + 20);
    const uint32_t expectedCrc = readU32LE(data + 24);
    if (version != 1u || uncompSize == 0u || uncompSize > kMaxUncompressedDbBytes) return false;
    if (compSize != size - 72u) return false;

    std::string sha(reinterpret_cast<const char*>(data + 28), 40);
    while (!sha.empty() && sha.back() == '\0') sha.pop_back();

    std::vector<uint8_t> payload(uncompSize);
    if (flags & 1u) {
        if (!decompressLz4Block(data + 72u, compSize, payload.data(), uncompSize)) return false;
    } else {
        if (compSize != uncompSize) return false;
        std::memcpy(payload.data(), data + 72u, uncompSize);
    }

    if (computeCrc32(payload.data(), payload.size()) != expectedCrc) return false;
    if (payload.size() < 12u) return false;

    const uint32_t sourceCount = readU32LE(payload.data() + 0);
    const uint32_t entryCount  = readU32LE(payload.data() + 4);
    const uint32_t strPoolSize = readU32LE(payload.data() + 8);
    if (sourceCount == 0u || sourceCount > 256u || entryCount == 0u || entryCount > 32768u ||
        strPoolSize > 4u * 1024u * 1024u || strPoolSize > payload.size()) {
        return false;
    }

    const size_t strPoolOff = payload.size() - strPoolSize;
    const uint8_t* strPool = payload.data() + strPoolOff;
    auto readPoolStr = [&](uint32_t off, uint16_t len, std::string& dst) -> bool {
        if (len == 0) { dst.clear(); return true; }
        if (static_cast<size_t>(off) + len > strPoolSize) return false;
        dst = sanitizeDisplayUtf8(std::string_view(reinterpret_cast<const char*>(strPool + off), len), 160);
        return true;
    };

    struct SrcMeta {
        std::string sourceName;
        std::string rigFolder;
        std::string rigDisplay;
        HeadphoneFormFactor form = HeadphoneFormFactor::OverEar;
        uint8_t authority = 50;
        float targetBassDb = 6.0f;
        int hd650Idx = -1;
    };

    size_t cur = 12u;
    std::vector<SrcMeta> sources(sourceCount);
    for (uint32_t s = 0; s < sourceCount; ++s) {
        if (cur + 26u > strPoolOff) return false;
        const uint32_t so = readU32LE(payload.data() + cur + 0);
        const uint16_t sl = readU16LE(payload.data() + cur + 4);
        const uint32_t fo = readU32LE(payload.data() + cur + 6);
        const uint16_t fl = readU16LE(payload.data() + cur + 10);
        const uint32_t doff = readU32LE(payload.data() + cur + 12);
        const uint16_t dlen = readU16LE(payload.data() + cur + 16);
        const uint8_t formB = payload[cur + 18];
        const uint8_t authB = payload[cur + 19];
        const int16_t bassX100 = readI16LE(payload.data() + cur + 20);
        const int32_t hdIdx = readI32LE(payload.data() + cur + 22);
        cur += 26u;

        if (!readPoolStr(so, sl, sources[s].sourceName) ||
            !readPoolStr(fo, fl, sources[s].rigFolder) ||
            !readPoolStr(doff, dlen, sources[s].rigDisplay)) {
            return false;
        }
        sources[s].form = static_cast<HeadphoneFormFactor>(std::min<uint8_t>(formB, 3u));
        sources[s].authority = authB;
        sources[s].targetBassDb = static_cast<float>(bassX100) * 0.01f;
        sources[s].hd650Idx = (hdIdx >= 0 && static_cast<uint32_t>(hdIdx) < entryCount) ? hdIdx : -1;
    }

    std::vector<AutoEqCatalogItem> parsed;
    parsed.reserve(entryCount);

    for (uint32_t e = 0; e < entryCount; ++e) {
        if (cur + 16u > strPoolOff) return false;
        const uint32_t no = readU32LE(payload.data() + cur + 0);
        const uint16_t nl = readU16LE(payload.data() + cur + 4);
        const uint32_t lo = readU32LE(payload.data() + cur + 6);
        const uint16_t ll = readU16LE(payload.data() + cur + 10);
        const uint16_t sIdx = readU16LE(payload.data() + cur + 12);
        const uint8_t bCnt = payload[cur + 14];
        const uint8_t eFlags = payload[cur + 15];
        cur += 16u;

        if (sIdx >= sourceCount || bCnt > kMaxCustomPeqBands) return false;
        if (cur + static_cast<size_t>(bCnt) * 7u > strPoolOff) return false;

        AutoEqCatalogItem item{};
        if (!readPoolStr(no, nl, item.name)) return false;
        std::string leaf;
        if (!readPoolStr(lo, ll, leaf)) return false;
        if (leaf.empty()) leaf = item.name;

        const auto& sm = sources[sIdx];
        item.index = static_cast<int>(e);
        item.source = sm.sourceName;
        item.rigFolder = sm.rigFolder;
        item.rigDisplay = sm.rigDisplay;
        item.key = makeCatalogKey(item.source, item.rigFolder, leaf);
        item.relFolderPath = item.source + "/" + item.rigFolder + "/" + leaf;
        item.searchWords = normalizeSearchString(item.name + " " + item.source, false);
        item.searchCompact = normalizeSearchString(item.name, true);
        item.searchNameWords = normalizeNameWithDigitSplits(item.name);
        item.searchSourceWords = normalizeSearchString(item.source, false);
        item.dedupKey = makeModelDedupKey(item.name);
        item.formFactor = sm.form;
        item.authority = sm.authority;
        item.targetBassDb = sm.targetBassDb;
        item.isRecommended = (eFlags & 1u) != 0;
        item.isCloudOnly = false;
        item.hasRawProfile = true;
        item.hd650EntryIdx = sm.hd650Idx;

        item.raw.formFactor = sm.form;
        item.raw.targetBassDb = sm.targetBassDb;
        item.raw.bandCount = static_cast<int>(bCnt);
        for (uint8_t b = 0; b < bCnt; ++b) {
            const uint8_t fType = payload[cur + 0];
            const uint16_t fc   = readU16LE(payload.data() + cur + 1);
            const int16_t gn    = readI16LE(payload.data() + cur + 3);
            const uint16_t qx   = readU16LE(payload.data() + cur + 5);
            cur += 7u;

            auto& dst = item.raw.bands[b];
            dst.enabled = true;
            dst.type = (fType <= 2u) ? static_cast<int>(fType) : 0;
            dst.freqHz = static_cast<float>(std::clamp<uint16_t>(fc, 10u, 24000u));
            dst.gainDb = static_cast<float>(gn) * 0.01f;
            dst.q = static_cast<float>(std::max<uint16_t>(qx, 100u)) * 0.001f;
        }
        parsed.push_back(std::move(item));
    }

    {
        std::lock_guard<std::mutex> lk(dataMu_);
        items_ = std::move(parsed);
        keyIndex_.clear();
        keyIndex_.reserve(items_.size() + 64u);
        for (size_t i = 0; i < items_.size(); ++i) {
            keyIndex_.try_emplace(items_[i].key, i);
        }
        commitSha_ = std::move(sha);
        loaded_ = true;
        catalogEpoch_.fetch_add(1, std::memory_order_release);
    }

    if (!smokeTestMode_) {
        loadLocalCachedOverlay();
    }
    return true;
}

bool AutoEqStore::loadFromFile(const std::wstring& path) {
    std::error_code ec;
    if (!std::filesystem::is_regular_file(path, ec)) return false;
    const auto sz = std::filesystem::file_size(path, ec);
    if (ec || sz < 72u || sz > kMaxUncompressedDbBytes) return false;
    std::ifstream ifs(path, std::ios::binary);
    if (!ifs) return false;
    std::vector<uint8_t> buf(static_cast<size_t>(sz));
    ifs.read(reinterpret_cast<char*>(buf.data()), static_cast<std::streamsize>(buf.size()));
    if (!ifs) return false;
    return loadFromMemory(buf.data(), buf.size());
}

bool AutoEqStore::ensureLoaded() {
    if (loaded_) return true;
    HRSRC hRes = FindResourceW(nullptr, MAKEINTRESOURCEW(kAutoEqResourceId), MAKEINTRESOURCEW(10) /*RT_RCDATA*/);
    if (hRes) {
        HGLOBAL hMem = LoadResource(nullptr, hRes);
        const DWORD sz = SizeofResource(nullptr, hRes);
        if (hMem && sz >= 72u) {
            const auto* ptr = static_cast<const uint8_t*>(LockResource(hMem));
            if (ptr && loadFromMemory(ptr, static_cast<size_t>(sz))) {
                return true;
            }
        }
    }
    // Development fallback: try relative assets/autoeq_db.bin next to exe
    wchar_t exePath[MAX_PATH] = {};
    if (GetModuleFileNameW(nullptr, exePath, MAX_PATH) > 0) {
        std::filesystem::path dir = std::filesystem::path(exePath).parent_path();
        for (int up = 0; up < 3; ++up) {
            auto cand = dir / L"assets" / L"autoeq_db.bin";
            if (loadFromFile(cand.wstring())) return true;
            if (!dir.has_parent_path()) break;
            dir = dir.parent_path();
        }
    }
    return false;
}

int AutoEqStore::totalCount() const {
    std::lock_guard<std::mutex> lk(dataMu_);
    return static_cast<int>(items_.size());
}

std::string AutoEqStore::embeddedCommitSha() const {
    std::lock_guard<std::mutex> lk(dataMu_);
    return commitSha_;
}

bool AutoEqStore::findByKey(std::string_view key, AutoEqCatalogItem& outItem) const {
    std::lock_guard<std::mutex> lk(dataMu_);
    if (auto it = keyIndex_.find(key); it != keyIndex_.end() && it->second < items_.size()) {
        outItem = items_[it->second];
        return true;
    }
    return false;
}

bool AutoEqStore::findSameRigHd650(const AutoEqCatalogItem& item, RawAutoEqProfile& outHd650) const {
    std::lock_guard<std::mutex> lk(dataMu_);
    if (item.hd650EntryIdx >= 0 && static_cast<size_t>(item.hd650EntryIdx) < items_.size()) {
        const auto& ref = items_[static_cast<size_t>(item.hd650EntryIdx)];
        if (ref.hasRawProfile && ref.raw.bandCount > 0) {
            outHd650 = ref.raw;
            return true;
        }
    }
    return false;
}

std::vector<AutoEqCatalogItem> AutoEqStore::search(std::string_view query,
                                                   int formFilter,
                                                   bool deduplicateByModel,
                                                   int maxResults) const {
    std::lock_guard<std::mutex> lk(dataMu_);
    std::vector<AutoEqCatalogItem> results;
    if (items_.empty() || maxResults <= 0) return results;

    const std::string expanded = expandChineseBrandAliases(query);
    const std::string qRawWords = normalizeSearchString(expanded, false);
    const std::string qSplitWords = normalizeNameWithDigitSplits(expanded);
    const std::string qCompact = normalizeSearchString(expanded, true);

    auto splitSpaces = [](const std::string& s) {
        std::vector<std::string> out;
        size_t pos = 0;
        while (pos < s.size()) {
            size_t sp = s.find(' ', pos);
            if (sp == std::string::npos) sp = s.size();
            if (sp > pos) out.push_back(s.substr(pos, sp - pos));
            pos = (sp < s.size()) ? (sp + 1) : s.size();
        }
        return out;
    };
    const std::vector<std::string> rawTokens = splitSpaces(qRawWords);
    const std::vector<std::string> scoreTokens = splitSpaces(qSplitWords);

    auto formMatches = [&](HeadphoneFormFactor ff) -> bool {
        if (formFilter == 1) return ff == HeadphoneFormFactor::OverEar || ff == HeadphoneFormFactor::OnEar;
        if (formFilter == 2) return ff == HeadphoneFormFactor::InEar || ff == HeadphoneFormFactor::Earbud;
        return true;
    };

    struct Scored {
        int idx;
        int score;
    };
    std::vector<Scored> matches;
    matches.reserve(256);

    if (rawTokens.empty() && qCompact.empty()) {
        // Default empty-search browse order: showcase widely recognized mainstream & Hi-Fi headphones first!
        static constexpr const char* kPopularCompact[] = {
            "sennheiserhd600", "sennheiserhd650", "sennheiserhd560s", "sennheiserhd660s2", "sennheiserhd800s",
            "sennheiserhd490promixingearpads", "sennheiserhd490proproducingearpads",
            "sonywh1000xm5", "sonywh1000xm4", "sonywh1000xm3",
            "appleairpodspro2", "appleairpodsmax",
            "beyerdynamicdt770pro80ohm", "beyerdynamicdt990pro250ohm", "beyerdynamicdt1990pro",
            "audiotechnicaathm50x", "hifimansundara2020", "hifimanananda", "hifimaneditionxs",
            "moondropblessing2", "moondroparia", "moondropchu", "moondropvariations",
            "bosequietcomfort45", "bosequietcomfort35ii", "hyperxcloudii", "philipsshp9500",
            "akgk701", "akgk712pro", "shuresrh840", "focalclear", "tanchjimoxygen"
        };
        for (int i = 0; i < static_cast<int>(items_.size()); ++i) {
            const auto& it = items_[static_cast<size_t>(i)];
            if (!formMatches(it.formFactor)) continue;
            int sc = static_cast<int>(it.authority) * 6 +
                     (it.hd650EntryIdx >= 0 ? 40 : 0) +
                     (it.isRecommended ? 25 : 0) +
                     (it.isCloudOnly ? -20 : 0);
            for (const char* pop : kPopularCompact) {
                if (it.searchCompact == pop) {
                    sc += 900;
                    break;
                }
            }
            matches.push_back({ i, sc });
        }
    } else {
        for (int i = 0; i < static_cast<int>(items_.size()); ++i) {
            const auto& it = items_[static_cast<size_t>(i)];
            if (!formMatches(it.formFactor)) continue;

            // 1. Strict contiguous token gate (zero false-positive pollution on "dt990", "ie600", "t1", "xm5", "z1r"!)
            bool allMatch = true;
            for (const auto& rtok : rawTokens) {
                const bool inName = (it.searchCompact.find(rtok) != std::string::npos);
                const bool inSrc  = !inName && hasWordStartMatch(it.searchSourceWords, rtok);
                if (!inName && !inSrc) {
                    allMatch = false;
                    break;
                }
            }
            if (!allMatch) continue;

            // 2. Space/digit-invariant relevance scoring (so "HD 490 Pro" and "HD490 Pro" get identical text scores!)
            int score = 0;
            if (!qCompact.empty() && it.searchCompact == qCompact) {
                score += 10000;
            } else if (!qCompact.empty() && it.searchCompact.rfind(qCompact, 0) == 0) {
                score += 5000;
            } else if (!qCompact.empty() && it.searchCompact.find(qCompact) != std::string::npos) {
                score += 2500;
            }

            for (const auto& tok : scoreTokens) {
                if (hasWordStartMatch(it.searchNameWords, tok)) {
                    score += 450;
                } else if (hasWordStartMatch(it.searchSourceWords, tok)) {
                    score += 320;
                } else if (it.searchNameWords.find(tok) != std::string::npos ||
                           it.searchCompact.find(tok) != std::string::npos) {
                    score += 200;
                }
            }

            // 3. Consistent authority-first quality bonus across BOTH quick popup and Equalizer page!
            score += static_cast<int>(it.authority) * 6;
            if (it.hd650EntryIdx >= 0) score += 40;
            if (it.isRecommended) score += 25;
            if (it.isCloudOnly) score -= 20;
            // Mild preference for shorter exact model names over long earpad variants
            score -= static_cast<int>(std::min<size_t>(it.name.size(), 80u));
            matches.push_back({ i, score });
        }
    }

    if (deduplicateByModel) {
        // Group matched entries by dedupKey (preserving '+') and ALWAYS select the highest-authority
        // canonical lab (e.g. oratory1990 with same-rig HD 650 over Super Review!), carrying best group score!
        struct Group {
            int bestIdx = -1;
            int bestScore = -1000000;
        };
        std::unordered_map<std::string, Group> groups;
        groups.reserve(matches.size());
        for (const auto& m : matches) {
            const auto& cand = items_[static_cast<size_t>(m.idx)];
            auto& g = groups[cand.dedupKey];
            if (m.score > g.bestScore) g.bestScore = m.score;
            if (g.bestIdx < 0 || isHigherQualityCanonical(cand, items_[static_cast<size_t>(g.bestIdx)])) {
                g.bestIdx = m.idx;
            }
        }
        matches.clear();
        matches.reserve(groups.size());
        for (const auto& kv : groups) {
            if (kv.second.bestIdx >= 0) {
                matches.push_back({ kv.second.bestIdx, kv.second.bestScore });
            }
        }
    }

    std::sort(matches.begin(), matches.end(), [&](const Scored& a, const Scored& b) {
        if (a.score != b.score) return a.score > b.score;
        const auto& ia = items_[static_cast<size_t>(a.idx)];
        const auto& ib = items_[static_cast<size_t>(b.idx)];
        if (ia.authority != ib.authority) return ia.authority > ib.authority;
        if (ia.name != ib.name) return ia.name < ib.name;
        return ia.key < ib.key;
    });

    results.reserve(static_cast<size_t>(std::min<int>(maxResults, static_cast<int>(matches.size()))));
    for (const auto& m : matches) {
        results.push_back(items_[static_cast<size_t>(m.idx)]);
        if (static_cast<int>(results.size()) >= maxResults) break;
    }
    return results;
}

std::wstring AutoEqStore::cacheDirPath() const {
    if (smokeTestMode_) return {};
    PWSTR appData = nullptr;
    std::wstring base;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &appData)) && appData) {
        base = std::wstring(appData) + L"\\SpatialStage\\autoeq_cache";
        CoTaskMemFree(appData);
    } else {
        wchar_t tmp[MAX_PATH] = {};
        const DWORD n = GetTempPathW(MAX_PATH, tmp);
        if (n > 0 && n < MAX_PATH) {
            base = std::wstring(tmp) + L"SpatialStage\\autoeq_cache";
        } else {
            return {};
        }
    }
    std::error_code ec;
    std::filesystem::create_directories(base, ec);
    return base;
}

bool AutoEqStore::writeCacheFileAtomic(const std::wstring& finalPath, std::string_view payload) const {
    if (smokeTestMode_ || finalPath.empty()) return false;
    const uint32_t crc = computeCrc32(reinterpret_cast<const uint8_t*>(payload.data()), payload.size());
    std::vector<uint8_t> framed(16u + payload.size());
    std::memcpy(framed.data(), kCacheMagic, 8);
    writeU32LE(framed.data() + 8, static_cast<uint32_t>(payload.size()));
    writeU32LE(framed.data() + 12, crc);
    if (!payload.empty()) {
        std::memcpy(framed.data() + 16, payload.data(), payload.size());
    }

    const DWORD pid = GetCurrentProcessId();
    const DWORD tid = GetCurrentThreadId();
    const std::wstring tmpPath = finalPath + L"." + std::to_wstring(pid) + L"." + std::to_wstring(tid) + L".tmp";

    {
        std::ofstream ofs(tmpPath, std::ios::binary | std::ios::trunc);
        if (!ofs) return false;
        ofs.write(reinterpret_cast<const char*>(framed.data()), static_cast<std::streamsize>(framed.size()));
        ofs.flush();
        if (!ofs) {
            ofs.close();
            DeleteFileW(tmpPath.c_str());
            return false;
        }
    }

    if (!MoveFileExW(tmpPath.c_str(), finalPath.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        DeleteFileW(tmpPath.c_str());
        return false;
    }
    return true;
}

bool AutoEqStore::readCacheFileVerified(const std::wstring& path, size_t maxBytes, std::string& outPayload) const {
    outPayload.clear();
    std::error_code ec;
    if (!std::filesystem::is_regular_file(path, ec)) return false;
    const auto sz = std::filesystem::file_size(path, ec);
    if (ec || sz < 16u || sz > maxBytes + 16u) return false;

    std::ifstream ifs(path, std::ios::binary);
    if (!ifs) return false;
    std::vector<uint8_t> buf(static_cast<size_t>(sz));
    ifs.read(reinterpret_cast<char*>(buf.data()), static_cast<std::streamsize>(buf.size()));
    if (!ifs) return false;

    if (std::memcmp(buf.data(), kCacheMagic, 8) != 0) return false;
    const uint32_t len = readU32LE(buf.data() + 8);
    const uint32_t crc = readU32LE(buf.data() + 12);
    if (len != buf.size() - 16u || len > maxBytes) return false;
    if (computeCrc32(buf.data() + 16, len) != crc) return false;

    outPayload.assign(reinterpret_cast<const char*>(buf.data() + 16), len);
    return true;
}

void AutoEqStore::enforceCacheQuota() const {
    if (smokeTestMode_) return;
    const std::wstring dir = cacheDirPath();
    if (dir.empty()) return;
    std::error_code ec;
    std::vector<std::pair<std::filesystem::file_time_type, std::filesystem::path>> peqFiles;
    for (const auto& entry : std::filesystem::directory_iterator(dir, ec)) {
        if (ec) break;
        if (!entry.is_regular_file(ec)) continue;
        const auto ext = entry.path().extension().wstring();
        if (ext == L".tmp") {
            std::filesystem::remove(entry.path(), ec);
        } else if (ext == L".peq") {
            peqFiles.emplace_back(entry.last_write_time(ec), entry.path());
        }
    }
    if (static_cast<int>(peqFiles.size()) <= kMaxCachedProfileFiles) return;
    std::sort(peqFiles.begin(), peqFiles.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    const size_t toDelete = peqFiles.size() - static_cast<size_t>(kMaxCachedProfileFiles);
    for (size_t i = 0; i < toDelete; ++i) {
        std::filesystem::remove(peqFiles[i].second, ec);
    }
}

int AutoEqStore::mergeCloudIndexLocked(const std::vector<CloudIndexEntry>& cloudEntries) {
    std::unordered_map<std::string, int> rigHd650Idx;
    if (keyIndex_.size() < items_.size()) {
        keyIndex_.reserve(items_.size() + 256u);
        for (size_t i = 0; i < items_.size(); ++i) {
            keyIndex_.try_emplace(items_[i].key, i);
        }
    }
    for (size_t i = 0; i < items_.size(); ++i) {
        if (items_[i].hd650EntryIdx >= 0) {
            rigHd650Idx[items_[i].source + "|" + items_[i].rigFolder] = items_[i].hd650EntryIdx;
        }
    }

    int added = 0;
    const std::wstring cdir = smokeTestMode_ ? L"" : cacheDirPath();
    for (const auto& ce : cloudEntries) {
        const std::string key = makeCatalogKey(ce.source, ce.rigFolder, ce.leafFolder);
        if (keyIndex_.find(key) != keyIndex_.end()) continue;

        AutoEqCatalogItem item{};
        item.index = static_cast<int>(items_.size());
        item.key = key;
        item.name = ce.displayName;
        item.source = ce.source;
        item.rigFolder = ce.rigFolder;
        item.relFolderPath = ce.relFolderPath;
        classifyRigMeta(ce.source, ce.rigFolder, item.formFactor, item.authority, item.targetBassDb, item.rigDisplay);
        item.searchWords = normalizeSearchString(item.name + " " + item.source, false);
        item.searchCompact = normalizeSearchString(item.name, true);
        item.searchNameWords = normalizeNameWithDigitSplits(item.name);
        item.searchSourceWords = normalizeSearchString(item.source, false);
        item.dedupKey = makeModelDedupKey(item.name);
        item.isRecommended = false;
        item.isCloudOnly = true;
        item.hasRawProfile = false;
        item.raw.formFactor = item.formFactor;
        item.raw.targetBassDb = item.targetBassDb;

        const std::string rigKey = ce.source + "|" + ce.rigFolder;
        if (auto it = rigHd650Idx.find(rigKey); it != rigHd650Idx.end()) {
            item.hd650EntryIdx = it->second;
        }

        // Check if already cached locally on disk!
        if (!cdir.empty()) {
            const std::string hash = sha256Hex("v1|" + item.relFolderPath);
            const std::wstring p = cdir + L"\\" + AudioDeviceManager::utf8ToWide(hash) + L".peq";
            std::string cachedText;
            if (readCacheFileVerified(p, kMaxPeqHttpBytes, cachedText)) {
                const auto parsed = AutoEqCalibrator::parseUserText(cachedText);
                if (parsed.ok && !parsed.isCurveOnly && parsed.raw.bandCount > 0) {
                    item.raw = parsed.raw;
                    item.raw.formFactor = item.formFactor;
                    item.raw.targetBassDb = item.targetBassDb;
                    item.hasRawProfile = true;
                    item.isCloudOnly = false;
                }
            }
        }

        const size_t newIdx = static_cast<size_t>(item.index);
        keyIndex_.try_emplace(key, newIdx);
        if (item.name == "Sennheiser HD 650" && item.formFactor == HeadphoneFormFactor::OverEar) {
            rigHd650Idx[rigKey] = item.index;
        }
        items_.push_back(std::move(item));
        ++added;
    }

    // Backfill newly discovered HD 650 indices across same-rig over-ear items
    if (added > 0) {
        for (auto& it : items_) {
            if (it.hd650EntryIdx < 0 && it.formFactor == HeadphoneFormFactor::OverEar) {
                const std::string rigKey = it.source + "|" + it.rigFolder;
                if (auto f = rigHd650Idx.find(rigKey); f != rigHd650Idx.end()) {
                    it.hd650EntryIdx = f->second;
                }
            }
        }
        catalogEpoch_.fetch_add(1, std::memory_order_release);
    }
    return added;
}

void AutoEqStore::loadLocalCachedOverlay() {
    const std::wstring dir = cacheDirPath();
    if (dir.empty()) return;
    std::string cachedIdx;
    if (!readCacheFileVerified(dir + L"\\index.md.cache", kMaxIndexHttpBytes, cachedIdx)) return;
    const auto cloudEntries = parseRemoteIndexMd(cachedIdx);
    if (cloudEntries.empty()) return;
    std::lock_guard<std::mutex> lk(dataMu_);
    mergeCloudIndexLocked(cloudEntries);
}

void AutoEqStore::ensureWorkerStarted() {
    std::lock_guard<std::mutex> lk(netMu_);
    if (!workerStarted_ && !stopWorker_) {
        workerStarted_ = true;
        workerThread_ = std::thread([this]() { workerLoop(); });
    }
}

uint64_t AutoEqStore::requestOnlineIndexRefresh() {
    if (smokeTestMode_) return 0;
    ensureLoaded();
    ensureWorkerStarted();
    const uint64_t gen = nextGen_.fetch_add(1, std::memory_order_relaxed);
    {
        std::lock_guard<std::mutex> lk(netMu_);
        hasPendingIndexJob_ = true;
        pendingIndexGen_ = gen;
        netStatus_.state = AutoEqNetState::FetchingIndex;
        netStatus_.message = "正在联网获取最新耳机目录...";
    }
    netCv_.notify_one();
    return gen;
}

uint64_t AutoEqStore::requestFetchCloudProfile(const std::string& key) {
    if (smokeTestMode_ || key.empty()) return 0;
    ensureLoaded();
    ensureWorkerStarted();
    const uint64_t gen = nextGen_.fetch_add(1, std::memory_order_relaxed);
    {
        std::lock_guard<std::mutex> lk(netMu_);
        hasPendingProfileJob_ = true;
        pendingProfileGen_ = gen;
        pendingProfileKey_ = key;
        netStatus_.state = AutoEqNetState::FetchingProfile;
        netStatus_.message = "正在下载该耳机校准数据...";
    }
    netCv_.notify_one();
    return gen;
}

AutoEqNetStatus AutoEqStore::pollNetStatus() {
    std::lock_guard<std::mutex> lk(netMu_);
    return netStatus_;
}

bool AutoEqStore::winHttpSingleGet(const std::wstring& host,
                                   const std::wstring& path,
                                   size_t maxBytes,
                                   int totalDeadlineMs,
                                   int& outStatusCode,
                                   std::string& outBody,
                                   std::string& outErr) {
    outStatusCode = 0;
    outBody.clear();
    outErr.clear();

    // Strict host + path-prefix allowlist (zero arbitrary host access!)
    const bool validJsDelivr = (host == L"cdn.jsdelivr.net" &&
                                path.rfind(L"/gh/jaakkopasanen/AutoEq@master/results/", 0) == 0);
    const bool validGithubRaw = (host == L"raw.githubusercontent.com" &&
                                 path.rfind(L"/jaakkopasanen/AutoEq/master/results/", 0) == 0);
    if (!validJsDelivr && !validGithubRaw) {
        outErr = "地址未通过安全校验";
        return false;
    }

    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(totalDeadlineMs);
    const wchar_t* ua = L"SpatialStage/1.2 (Windows; AutoEq)";

    HINTERNET hSession = WinHttpOpen(ua, WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                                     WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!hSession) {
        hSession = WinHttpOpen(ua, WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                               WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    }
    if (!hSession) {
        outErr = "网络组件初始化失败";
        return false;
    }

    // Win10 TLS 1.3 -> TLS 1.2 graceful fallback
    DWORD tlsFlags = WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2 | 0x00002000 /*TLS1_3*/;
    if (!WinHttpSetOption(hSession, WINHTTP_OPTION_SECURE_PROTOCOLS, &tlsFlags, sizeof(tlsFlags))) {
        tlsFlags = WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2;
        WinHttpSetOption(hSession, WINHTTP_OPTION_SECURE_PROTOCOLS, &tlsFlags, sizeof(tlsFlags));
    }
    WinHttpSetTimeouts(hSession, 5000, 5000, 6000, 8000);

    // Enable transparent GZIP/DEFLATE decompression (we still enforce maxBytes on decompressed output!)
    DWORD decompFlags = WINHTTP_DECOMPRESSION_FLAG_GZIP | WINHTTP_DECOMPRESSION_FLAG_DEFLATE;
    WinHttpSetOption(hSession, WINHTTP_OPTION_DECOMPRESSION, &decompFlags, sizeof(decompFlags));

    HINTERNET hConnect = WinHttpConnect(hSession, host.c_str(), INTERNET_DEFAULT_HTTPS_PORT, 0);
    if (!hConnect) {
        WinHttpCloseHandle(hSession);
        outErr = "无法连接到远端服务器";
        return false;
    }

    HINTERNET hRequest = WinHttpOpenRequest(hConnect, L"GET", path.c_str(), nullptr,
                                            WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                                            WINHTTP_FLAG_SECURE);
    if (!hRequest) {
        WinHttpCloseHandle(hConnect);
        WinHttpCloseHandle(hSession);
        outErr = "无法创建 HTTPS 请求";
        return false;
    }

    // Security Red Team C1: NEVER follow redirects (blocks redirect-based host whitelist bypass!)
    DWORD redirNever = WINHTTP_OPTION_REDIRECT_POLICY_NEVER;
    WinHttpSetOption(hRequest, WINHTTP_OPTION_REDIRECT_POLICY, &redirNever, sizeof(redirNever));

    {
        std::lock_guard<std::mutex> lk(netMu_);
        if (stopWorker_) {
            WinHttpCloseHandle(hRequest);
            WinHttpCloseHandle(hConnect);
            WinHttpCloseHandle(hSession);
            outErr = "已取消";
            return false;
        }
        activeHttpRequest_ = hRequest;
    }

    auto cleanup = [&]() {
        HINTERNET toClose = nullptr;
        {
            std::lock_guard<std::mutex> lk(netMu_);
            if (activeHttpRequest_ == hRequest) {
                activeHttpRequest_ = nullptr;
                toClose = hRequest;
            }
        }
        if (toClose) WinHttpCloseHandle(toClose);
        WinHttpCloseHandle(hConnect);
        WinHttpCloseHandle(hSession);
    };

    const wchar_t* headers = L"Accept: text/plain, text/markdown;q=0.9, */*;q=0.5\r\n";
    if (!WinHttpSendRequest(hRequest, headers, static_cast<DWORD>(-1),
                            WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ||
        !WinHttpReceiveResponse(hRequest, nullptr)) {
        cleanup();
        outErr = "网络连接超时或被阻断";
        return false;
    }

    DWORD statusCode = 0;
    DWORD statusSize = sizeof(statusCode);
    if (!WinHttpQueryHeaders(hRequest, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                             WINHTTP_HEADER_NAME_BY_INDEX, &statusCode, &statusSize, WINHTTP_NO_HEADER_INDEX)) {
        cleanup();
        outErr = "服务器响应异常";
        return false;
    }
    outStatusCode = static_cast<int>(statusCode);
    if (statusCode != 200) {
        cleanup();
        outErr = "服务器返回状态 " + std::to_string(statusCode);
        return false;
    }

    // Reject HTML captive-portal responses (Security Red Team C1!)
    wchar_t ctypeBuf[128] = {};
    DWORD ctypeSize = sizeof(ctypeBuf);
    if (WinHttpQueryHeaders(hRequest, WINHTTP_QUERY_CONTENT_TYPE, WINHTTP_HEADER_NAME_BY_INDEX,
                            ctypeBuf, &ctypeSize, WINHTTP_NO_HEADER_INDEX)) {
        const std::string ctLow = toLowerAsciiStr(AudioDeviceManager::wideToUtf8(ctypeBuf));
        if (ctLow.find("text/html") != std::string::npos) {
            cleanup();
            outErr = "检测到异常网页拦截响应";
            return false;
        }
    }

    // Check Content-Length when not compressed (reject oversized early & detect mid-stream truncation!)
    bool hasExactLen = false;
    size_t expectedLen = 0;
    wchar_t cencBuf[64] = {};
    DWORD cencSize = sizeof(cencBuf);
    const bool hasEncoding = WinHttpQueryHeaders(hRequest, WINHTTP_QUERY_CONTENT_ENCODING,
                                                 WINHTTP_HEADER_NAME_BY_INDEX, cencBuf, &cencSize,
                                                 WINHTTP_NO_HEADER_INDEX) != FALSE;
    if (!hasEncoding) {
        DWORD clen = 0;
        DWORD clenSize = sizeof(clen);
        if (WinHttpQueryHeaders(hRequest, WINHTTP_QUERY_CONTENT_LENGTH | WINHTTP_QUERY_FLAG_NUMBER,
                                WINHTTP_HEADER_NAME_BY_INDEX, &clen, &clenSize, WINHTTP_NO_HEADER_INDEX)) {
            if (clen > maxBytes) {
                cleanup();
                outErr = "远端文件超过安全体积上限";
                return false;
            }
            hasExactLen = true;
            expectedLen = static_cast<size_t>(clen);
        }
    }

    outBody.reserve(hasExactLen ? expectedLen : std::min<size_t>(maxBytes, 32768u));
    while (true) {
        if (std::chrono::steady_clock::now() > deadline) {
            cleanup();
            outErr = "下载超时，请稍后重试";
            return false;
        }
        {
            std::lock_guard<std::mutex> lk(netMu_);
            if (stopWorker_) {
                cleanup();
                outErr = "已取消";
                return false;
            }
        }
        DWORD avail = 0;
        if (!WinHttpQueryDataAvailable(hRequest, &avail)) {
            cleanup();
            outErr = "下载中途断开，请重试";
            return false;
        }
        if (avail == 0) break; // Clean EOF

        if (outBody.size() + static_cast<size_t>(avail) > maxBytes) {
            cleanup();
            outErr = "远端文件超过安全体积上限";
            return false;
        }
        const size_t oldSize = outBody.size();
        outBody.resize(oldSize + static_cast<size_t>(avail));
        DWORD got = 0;
        if (!WinHttpReadData(hRequest, outBody.data() + oldSize, avail, &got)) {
            cleanup();
            outErr = "读取响应数据失败";
            return false;
        }
        outBody.resize(oldSize + static_cast<size_t>(got));
        if (got == 0) break;
    }

    cleanup();

    if (hasExactLen && outBody.size() != expectedLen) {
        outBody.clear();
        outErr = "数据下载不完整，请重试";
        return false;
    }
    return !outBody.empty();
}

bool AutoEqStore::winHttpFetchAutoEqPath(const std::string& encodedRelUrl,
                                         size_t maxBytes,
                                         int totalDeadlineMs,
                                         std::string& outBody,
                                         std::string& outErr) {
    const std::wstring relW = AudioDeviceManager::utf8ToWide(encodedRelUrl);
    if (relW.empty()) {
        outErr = "无效路径";
        return false;
    }

    // Try jsDelivr CDN first (fast in CN, no 60 req/hr API cap) unless circuit-breaker tripped by 403;
    // fall back to raw.githubusercontent.com on ANY non-200 error!
    int st = 0;
    if (!primaryCdnTripped_.load(std::memory_order_relaxed)) {
        const std::wstring cdnPath = L"/gh/jaakkopasanen/AutoEq@master/results/" + relW;
        if (winHttpSingleGet(L"cdn.jsdelivr.net", cdnPath, maxBytes, totalDeadlineMs, st, outBody, outErr)) {
            return true;
        }
        if (st == 403) {
            primaryCdnTripped_.store(true, std::memory_order_relaxed);
        }
    }

    const std::wstring rawPath = L"/jaakkopasanen/AutoEq/master/results/" + relW;
    if (winHttpSingleGet(L"raw.githubusercontent.com", rawPath, maxBytes, totalDeadlineMs, st, outBody, outErr)) {
        return true;
    }
    return false;
}

void AutoEqStore::workerLoop() {
    while (true) {
        PendingJob job{};
        {
            std::unique_lock<std::mutex> lk(netMu_);
            netCv_.wait(lk, [&]() { return stopWorker_ || hasPendingProfileJob_ || hasPendingIndexJob_; });
            if (stopWorker_) break;
            if (hasPendingProfileJob_) {
                job.kind = PendingJob::Kind::FetchProfile;
                job.gen = pendingProfileGen_;
                job.key = pendingProfileKey_;
                hasPendingProfileJob_ = false;
            } else if (hasPendingIndexJob_) {
                job.kind = PendingJob::Kind::RefreshIndex;
                job.gen = pendingIndexGen_;
                hasPendingIndexJob_ = false;
            }
        }

        if (job.kind == PendingJob::Kind::RefreshIndex) {
            std::string body, err;
            const bool ok = winHttpFetchAutoEqPath("INDEX.md", kMaxIndexHttpBytes, 15000, body, err);
            bool stopped = false;
            {
                std::lock_guard<std::mutex> lk(netMu_);
                stopped = stopWorker_;
            }
            if (stopped) break;

            if (ok) {
                const auto parsed = parseRemoteIndexMd(body);
                if (parsed.size() >= 100) {
                    int added = 0;
                    {
                        std::lock_guard<std::mutex> lk(dataMu_);
                        added = mergeCloudIndexLocked(parsed);
                    }
                    const std::wstring dir = cacheDirPath();
                    if (!dir.empty()) {
                        writeCacheFileAtomic(dir + L"\\index.md.cache", body);
                    }
                    std::lock_guard<std::mutex> lk(netMu_);
                    netStatus_.state = AutoEqNetState::Ready;
                    netStatus_.cloudAddedCount = added;
                    netStatus_.message = (added > 0)
                        ? ("已同步云端最新目录（新增 " + std::to_string(added) + " 款型号）")
                        : "云端目录已是最新";
                } else {
                    std::lock_guard<std::mutex> lk(netMu_);
                    netStatus_.state = AutoEqNetState::Error;
                    netStatus_.message = "云端目录解析异常，已继续使用本地库";
                }
            } else {
                std::lock_guard<std::mutex> lk(netMu_);
                netStatus_.state = AutoEqNetState::Error;
                netStatus_.message = "联网同步失败（" + err + "），已使用本地库";
            }
        } else if (job.kind == PendingJob::Kind::FetchProfile) {
            // Look up item + optional same-rig cloud HD 650 (preserving exact decoded segments!)
            std::string itemSrc, itemRig, itemLeaf, relFolder;
            std::string hdSrc, hdRig, hdLeaf, hd650RelFolder, hd650Key;
            bool needHd650Fetch = false;
            auto splitKey3 = [](const std::string& k, std::string& s, std::string& r, std::string& l) {
                const size_t p1 = k.find('|');
                if (p1 == std::string::npos) return false;
                const size_t p2 = k.find('|', p1 + 1);
                if (p2 == std::string::npos) return false;
                s = k.substr(0, p1);
                r = k.substr(p1 + 1, p2 - p1 - 1);
                l = k.substr(p2 + 1);
                return !s.empty() && !r.empty() && !l.empty();
            };
            {
                std::lock_guard<std::mutex> lk(dataMu_);
                if (auto fit = keyIndex_.find(job.key); fit != keyIndex_.end() && fit->second < items_.size()) {
                    const auto& it = items_[fit->second];
                    relFolder = it.relFolderPath;
                    splitKey3(it.key, itemSrc, itemRig, itemLeaf);
                    if (it.hd650EntryIdx >= 0 && static_cast<size_t>(it.hd650EntryIdx) < items_.size()) {
                        const auto& hd = items_[static_cast<size_t>(it.hd650EntryIdx)];
                        if (!hd.hasRawProfile) {
                            needHd650Fetch = true;
                            hd650RelFolder = hd.relFolderPath;
                            hd650Key = hd.key;
                            splitKey3(hd.key, hdSrc, hdRig, hdLeaf);
                        }
                    }
                }
            }

            auto fetchAndStorePeq = [&](const std::string& src, const std::string& rig, const std::string& leaf,
                                        const std::string& folder, const std::string& key, std::string& errOut) -> bool {
                if (src.empty() || rig.empty() || leaf.empty()) {
                    errOut = "路径校验失败";
                    return false;
                }
                const std::string encRel =
                    percentEncodeRfc3986Segment(src) + "/" +
                    percentEncodeRfc3986Segment(rig) + "/" +
                    percentEncodeRfc3986Segment(leaf) + "/" +
                    percentEncodeRfc3986Segment(leaf + " ParametricEQ.txt");
                std::string body;
                if (!winHttpFetchAutoEqPath(encRel, kMaxPeqHttpBytes, 10000, body, errOut)) {
                    return false;
                }
                const auto parsed = AutoEqCalibrator::parseUserText(body);
                if (!parsed.ok || parsed.isCurveOnly || parsed.raw.bandCount <= 0) {
                    errOut = "远端配置格式无效";
                    return false;
                }
                {
                    std::lock_guard<std::mutex> lk(dataMu_);
                    if (auto fit = keyIndex_.find(key); fit != keyIndex_.end() && fit->second < items_.size()) {
                        auto& it = items_[fit->second];
                        it.raw = parsed.raw;
                        it.raw.formFactor = it.formFactor;
                        it.raw.targetBassDb = it.targetBassDb;
                        it.hasRawProfile = true;
                        it.isCloudOnly = false;
                        catalogEpoch_.fetch_add(1, std::memory_order_release);
                    }
                }
                const std::wstring dir = cacheDirPath();
                if (!dir.empty()) {
                    const std::string hash = sha256Hex("v1|" + folder);
                    writeCacheFileAtomic(dir + L"\\" + AudioDeviceManager::utf8ToWide(hash) + L".peq", body);
                    enforceCacheQuota();
                }
                return true;
            };

            std::string err;
            if (needHd650Fetch) {
                std::string hdErr;
                fetchAndStorePeq(hdSrc, hdRig, hdLeaf, hd650RelFolder, hd650Key, hdErr);
            }
            const bool ok = !relFolder.empty() && fetchAndStorePeq(itemSrc, itemRig, itemLeaf, relFolder, job.key, err);

            std::lock_guard<std::mutex> lk(netMu_);
            if (stopWorker_) break;
            netStatus_.completedProfileGen = job.gen;
            netStatus_.completedProfileKey = job.key;
            netStatus_.completedProfileOk = ok;
            if (ok) {
                netStatus_.state = AutoEqNetState::Ready;
                netStatus_.message = "已下载并缓存到本地";
            } else {
                netStatus_.state = AutoEqNetState::Error;
                netStatus_.message = "下载失败（" + err + "）";
            }
        }
    }
}

}  // namespace spatial
