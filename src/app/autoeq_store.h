#pragma once

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <vector>

#include "dsp/autoeq_calibrator.h"

namespace spatial {

inline constexpr int kAutoEqResourceId = 401;

struct AutoEqCatalogItem {
    int index = -1;
    std::string key;           // Canonical unique ID: "source|rigFolder|leafFolder"
    std::string name;          // Sanitized UTF-8 model name
    std::string source;        // Measurement source (e.g., "oratory1990")
    std::string rigFolder;     // Upstream rig category folder (e.g., "GRAS 43AG-7 over-ear")
    std::string rigDisplay;    // Short display rig label (e.g., "B&K 5128", "GRAS 43AG", "")
    std::string relFolderPath; // Canonical UTF-8 relative folder ("<source>/<rigFolder>/<leaf>")

    std::string searchCompact;     // Lowercased, diacritic-folded, space/hyphen stripped
    std::string searchWords;       // Lowercased, diacritic-folded with spaces (legacy compat)
    std::string searchNameWords;   // Name-only with letter<->digit boundary splits ("HD490" -> "hd 490")
    std::string searchSourceWords; // Source-only without digit splits ("oratory1990" stays intact!)
    std::string dedupKey;          // Model dedup key preserving '+' ("CCA CRA+" != "CCA CRA")

    HeadphoneFormFactor formFactor = HeadphoneFormFactor::OverEar;
    uint8_t authority = 50;
    float targetBassDb = 6.0f;
    bool isRecommended = false;
    bool isCloudOnly = false;
    bool hasRawProfile = false;
    int hd650EntryIdx = -1;    // Index of exact same-(source, rig) Sennheiser HD 650 (-1 if none)

    RawAutoEqProfile raw{};
};

struct CloudIndexEntry {
    std::string displayName;
    std::string source;
    std::string rigFolder;
    std::string leafFolder;
    std::string relFolderPath;
    std::string encodedPeqRelUrl;
};

enum class AutoEqNetState : int {
    Idle = 0,
    FetchingIndex = 1,
    FetchingProfile = 2,
    Ready = 3,
    Error = 4
};

struct AutoEqNetStatus {
    AutoEqNetState state = AutoEqNetState::Idle;
    std::string message;
    int cloudAddedCount = 0;
    uint64_t completedProfileGen = 0;
    std::string completedProfileKey;
    bool completedProfileOk = false;
};

class AutoEqStore {
public:
    AutoEqStore() = default;
    ~AutoEqStore();

    AutoEqStore(const AutoEqStore&) = delete;
    AutoEqStore& operator=(const AutoEqStore&) = delete;

    void setSmokeTestMode(bool smoke) noexcept { smokeTestMode_ = smoke; }

    // Lazily loads the embedded Win32 RCDATA AutoEq database + local cached cloud overlay (<3 ms).
    bool ensureLoaded();
    bool isLoaded() const noexcept { return loaded_; }

    // Direct loaders (used by embedded RCDATA path & deterministic unit tests).
    bool loadFromMemory(const uint8_t* data, size_t size);
    bool loadFromFile(const std::wstring& path);

    void shutdown();

    // Thread-safe catalog queries (UI thread).
    int totalCount() const;
    uint64_t catalogEpoch() const noexcept { return catalogEpoch_.load(std::memory_order_acquire); }
    std::string embeddedCommitSha() const;
    bool findByKey(std::string_view key, AutoEqCatalogItem& outItem) const;
    bool findSameRigHd650(const AutoEqCatalogItem& item, RawAutoEqProfile& outHd650) const;

    // Form filter: 0 = All, 1 = Headband (OverEar + OnEar), 2 = In-Ear (InEar + Earbud).
    // Returns indices matching query sorted by relevance + measurement authority.
    std::vector<AutoEqCatalogItem> search(std::string_view query,
                                          int formFilter,
                                          bool deduplicateByModel,
                                          int maxResults = 60) const;

    // Explicit user-triggered online actions (NEVER called automatically!).
    // Returns monotonic request generation token.
    uint64_t requestOnlineIndexRefresh();
    uint64_t requestFetchCloudProfile(const std::string& key);
    AutoEqNetStatus pollNetStatus();

    // --- Pure static helpers (exposed for strict deterministic security/parser unit tests) ---
    static bool decompressLz4Block(const uint8_t* src, size_t srcLen,
                                   uint8_t* dst, size_t dstLen) noexcept;
    static uint32_t computeCrc32(const uint8_t* data, size_t len) noexcept;
    static std::string sha256Hex(std::string_view data);
    static std::string sanitizeDisplayUtf8(std::string_view raw, size_t maxBytes = 160);
    static std::string normalizeSearchString(std::string_view raw, bool stripSpaces);
    static std::string expandChineseBrandAliases(std::string_view query);

    // Decode-Once -> Segment-Validate (blocks traversal / NUL / control bytes) -> Strict RFC 3986 Re-Encode.
    static bool canonicalizeIndexLink(std::string_view mdRelUrl,
                                      std::string& outSource,
                                      std::string& outRigFolder,
                                      std::string& outLeafFolder,
                                      std::string& outEncodedPeqRelUrl);
    static std::vector<CloudIndexEntry> parseRemoteIndexMd(std::string_view mdText);
    static std::string percentEncodeRfc3986Segment(std::string_view seg);

private:
    struct PendingJob {
        enum class Kind { RefreshIndex, FetchProfile };
        Kind kind = Kind::RefreshIndex;
        uint64_t gen = 0;
        std::string key;
    };

    void ensureWorkerStarted();
    void workerLoop();
    bool winHttpFetchAutoEqPath(const std::string& encodedRelUrl,
                                size_t maxBytes,
                                int totalDeadlineMs,
                                std::string& outBody,
                                std::string& outErr);
    bool winHttpSingleGet(const std::wstring& host,
                          const std::wstring& path,
                          size_t maxBytes,
                          int totalDeadlineMs,
                          int& outStatusCode,
                          std::string& outBody,
                          std::string& outErr);

    std::wstring cacheDirPath() const;
    bool writeCacheFileAtomic(const std::wstring& finalPath, std::string_view payload) const;
    bool readCacheFileVerified(const std::wstring& path, size_t maxBytes, std::string& outPayload) const;
    void enforceCacheQuota() const;
    void loadLocalCachedOverlay();
    int mergeCloudIndexLocked(const std::vector<CloudIndexEntry>& cloudEntries);
    static void classifyRigMeta(const std::string& source, const std::string& rigFolder,
                                HeadphoneFormFactor& outForm, uint8_t& outAuth,
                                float& outTargetBassDb, std::string& outRigDisp);

    struct TransparentStrHash {
        using is_transparent = void;
        size_t operator()(std::string_view sv) const noexcept {
            return std::hash<std::string_view>{}(sv);
        }
        size_t operator()(const std::string& s) const noexcept {
            return std::hash<std::string_view>{}(s);
        }
    };

    mutable std::mutex dataMu_;
    std::vector<AutoEqCatalogItem> items_;
    std::unordered_map<std::string, size_t, TransparentStrHash, std::equal_to<>> keyIndex_;
    std::string commitSha_;
    std::atomic<uint64_t> catalogEpoch_{1};
    bool loaded_ = false;
    bool smokeTestMode_ = false;

    // Single persistent network worker thread (eliminates cross-thread WinHttpCloseHandle UAF & ABA races)
    std::mutex netMu_;
    std::condition_variable netCv_;
    bool workerStarted_ = false;
    bool stopWorker_ = false;
    bool hasPendingIndexJob_ = false;
    uint64_t pendingIndexGen_ = 0;
    bool hasPendingProfileJob_ = false;
    uint64_t pendingProfileGen_ = 0;
    std::string pendingProfileKey_;
    std::atomic<uint64_t> nextGen_{1};
    std::atomic<bool> primaryCdnTripped_{false};
    void* activeHttpRequest_ = nullptr; // HINTERNET cancelled strictly under netMu_ during shutdown
    AutoEqNetStatus netStatus_{};
    std::thread workerThread_;
};

}  // namespace spatial
