#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <string_view>

#include "dsp/workshop_types.h"

struct lua_State;

namespace spatial {

// Strictly Zero-OS-Heap-Allocation Two-Tier Fixed Pool Allocator (512 KB per VM slot).
//   - Tier 1 [0..256 KB): 8 headerless segregated slabs (32..512 B), O(1) alloc/free, 0% fragmentation.
//   - Tier 2 [256..512 KB): 16-byte aligned boundary-tag immediate-coalescing allocator.
//   - Honors Lua 5.4 lmem.c shrink invariant: shrinking (nsize <= oldCap) NEVER returns nullptr.
class FixedPoolAllocator {
public:
    static constexpr size_t kSlabRegionBytes = 32 * 1024; // 1 << 15
    static constexpr size_t kNumClasses      = 8;
    static constexpr size_t kTier1Bytes      = kNumClasses * kSlabRegionBytes; // 256 KB
    static constexpr size_t kTotalBytes      = 512 * 1024;                     // 512 KB
    static constexpr uint32_t kMagic         = 0x5353424Bu;

    static constexpr uint16_t kClassBytes[kNumClasses] = { 32, 48, 64, 96, 128, 192, 256, 512 };
    static constexpr uint16_t kClassCaps[kNumClasses]  = { 1024, 682, 512, 341, 256, 170, 128, 64 };
    static constexpr uint8_t kSizeToClass[33] = {
        0, 0,0, 1, 2, 3,3, 4,4, 5,5,5,5, 6,6,6,6,
        7,7,7,7,7,7,7,7,7,7,7,7,7,7,7,7
    };

    FixedPoolAllocator() noexcept { hardReset(); }

    void hardReset() noexcept {
        freeHead_.fill(nullptr);
        bump_.fill(0);
        liveBytes_ = 0;
        peakBytes_ = 0;
        allocCalls_ = 0;
        oomCount_ = 0;

        auto* first = reinterpret_cast<BlockHdr*>(buf_.data() + kTier1Bytes);
        constexpr uint32_t kTier2Usable = static_cast<uint32_t>(kTotalBytes - kTier1Bytes - 32);
        first->size      = kTier2Usable;
        first->prevTotal = 0;
        first->isFree    = 1;
        first->magic     = kMagic;

        auto* endSentinel = reinterpret_cast<BlockHdr*>(buf_.data() + kTotalBytes - sizeof(BlockHdr));
        endSentinel->size      = 0;
        endSentinel->prevTotal = static_cast<uint32_t>(sizeof(BlockHdr) + kTier2Usable);
        endSentinel->isFree    = 0;
        endSentinel->magic     = kMagic;

        tier2FreeHead_ = first;
        links(first)->prev = nullptr;
        links(first)->next = nullptr;
    }

    static void* luaAllocThunk(void* ud, void* ptr, size_t osize, size_t nsize) noexcept {
        return static_cast<FixedPoolAllocator*>(ud)->reallocImpl(ptr, osize, nsize);
    }

    void* reallocImpl(void* ptr, size_t osize, size_t nsize) noexcept {
        ++allocCalls_;
        if (nsize == 0) {
            if (ptr) freeBlock(ptr);
            return nullptr;
        }
        if (!ptr) {
            return allocBlock(nsize);
        }

        const size_t oldCap = blockCapacity(ptr);
        if (nsize <= oldCap) {
            if (isTier1(ptr)) {
                const uint8_t curCls = static_cast<uint8_t>((static_cast<uint8_t*>(ptr) - buf_.data()) >> 15);
                const uint8_t newCls = kSizeToClass[(nsize + 15) >> 4];
                if (newCls == curCls) return ptr;
                if (void* smaller = allocTier1(newCls)) {
                    std::memcpy(smaller, ptr, nsize);
                    freeTier1(ptr, curCls);
                    return smaller;
                }
                return ptr; // MUST NOT fail on shrink (Lua 5.4 lmem.c invariant)
            }
            shrinkTier2InPlace(ptr, align16(nsize));
            return ptr;
        }

        if (!isTier1(ptr) && nsize <= (kTotalBytes - kTier1Bytes - 32) && tryGrowTier2InPlace(ptr, align16(nsize))) {
            return ptr;
        }
        void* next = allocBlock(nsize);
        if (!next) return nullptr; // Keep original ptr intact for Lua OOM recovery
        const size_t copyBytes = std::min(std::min(osize, nsize), oldCap);
        std::memcpy(next, ptr, copyBytes);
        freeBlock(ptr);
        return next;
    }

    size_t liveBytes() const noexcept { return liveBytes_; }
    size_t peakBytes() const noexcept { return peakBytes_; }
    uint64_t allocCalls() const noexcept { return allocCalls_; }
    uint32_t oomCount() const noexcept { return oomCount_; }

private:
    struct alignas(16) BlockHdr {
        uint32_t size;
        uint32_t prevTotal;
        uint32_t isFree;
        uint32_t magic;
    };
    struct FreeLinks { BlockHdr* prev; BlockHdr* next; };

    static constexpr size_t align16(size_t n) noexcept { return (n + 15u) & ~size_t(15u); }
    static FreeLinks* links(BlockHdr* h) noexcept { return reinterpret_cast<FreeLinks*>(h + 1); }
    static BlockHdr* nextPhys(BlockHdr* h) noexcept {
        return reinterpret_cast<BlockHdr*>(reinterpret_cast<uint8_t*>(h + 1) + h->size);
    }

    bool isTier1(const void* p) const noexcept {
        return static_cast<size_t>(static_cast<const uint8_t*>(p) - buf_.data()) < kTier1Bytes;
    }

    size_t blockCapacity(const void* p) const noexcept {
        const size_t off = static_cast<size_t>(static_cast<const uint8_t*>(p) - buf_.data());
        if (off < kTier1Bytes) return kClassBytes[off >> 15];
        const auto* h = reinterpret_cast<const BlockHdr*>(p) - 1;
        return h->size;
    }

    void* allocTier1(uint8_t cls) noexcept {
        void* p = freeHead_[cls];
        if (p) {
            freeHead_[cls] = *reinterpret_cast<void**>(p);
        } else if (bump_[cls] < kClassCaps[cls]) {
            p = buf_.data() + (static_cast<size_t>(cls) << 15) +
                static_cast<size_t>(bump_[cls]++) * kClassBytes[cls];
        } else {
            return nullptr;
        }
        liveBytes_ += kClassBytes[cls];
        peakBytes_ = std::max(peakBytes_, liveBytes_);
        return p;
    }

    void freeTier1(void* p, uint8_t cls) noexcept {
        *reinterpret_cast<void**>(p) = freeHead_[cls];
        freeHead_[cls] = p;
        liveBytes_ -= kClassBytes[cls];
    }

    void* allocBlock(size_t nsize) noexcept {
        if (nsize > kTotalBytes - kTier1Bytes - 32) { ++oomCount_; return nullptr; }
        if (nsize <= 512) {
            if (void* p = allocTier1(kSizeToClass[(nsize + 15) >> 4])) return p;
        }
        const uint32_t need = static_cast<uint32_t>(std::max<size_t>(16, align16(nsize)));
        for (BlockHdr* h = tier2FreeHead_; h; h = links(h)->next) {
            if (h->size >= need) {
                unlinkFree(h);
                splitIfRemainder(h, need);
                h->isFree = 0;
                liveBytes_ += sizeof(BlockHdr) + h->size;
                peakBytes_ = std::max(peakBytes_, liveBytes_);
                return h + 1;
            }
        }
        ++oomCount_;
        return nullptr;
    }

    void freeBlock(void* p) noexcept {
        const size_t off = static_cast<size_t>(static_cast<const uint8_t*>(p) - buf_.data());
        if (off < kTier1Bytes) {
            freeTier1(p, static_cast<uint8_t>(off >> 15));
            return;
        }
        BlockHdr* h = reinterpret_cast<BlockHdr*>(p) - 1;
        liveBytes_ -= sizeof(BlockHdr) + h->size;
        h->isFree = 1;
        coalesceAndInsert(h);
    }

    void unlinkFree(BlockHdr* h) noexcept {
        auto* l = links(h);
        if (l->prev) links(l->prev)->next = l->next; else tier2FreeHead_ = l->next;
        if (l->next) links(l->next)->prev = l->prev;
    }
    void pushFree(BlockHdr* h) noexcept {
        h->isFree = 1;
        links(h)->prev = nullptr;
        links(h)->next = tier2FreeHead_;
        if (tier2FreeHead_) links(tier2FreeHead_)->prev = h;
        tier2FreeHead_ = h;
    }
    void splitIfRemainder(BlockHdr* h, uint32_t need) noexcept {
        if (h->size >= need + 32u) {
            const uint32_t remSize = h->size - need - static_cast<uint32_t>(sizeof(BlockHdr));
            h->size = need;
            BlockHdr* rem = nextPhys(h);
            rem->size      = remSize;
            rem->prevTotal = static_cast<uint32_t>(sizeof(BlockHdr)) + need;
            rem->magic     = kMagic;
            nextPhys(rem)->prevTotal = static_cast<uint32_t>(sizeof(BlockHdr)) + remSize;
            pushFree(rem);
        }
    }
    void coalesceAndInsert(BlockHdr* h) noexcept {
        BlockHdr* right = nextPhys(h);
        if (right->isFree) {
            unlinkFree(right);
            h->size += static_cast<uint32_t>(sizeof(BlockHdr)) + right->size;
        }
        if (h->prevTotal != 0) {
            auto* left = reinterpret_cast<BlockHdr*>(reinterpret_cast<uint8_t*>(h) - h->prevTotal);
            if (left->isFree) {
                unlinkFree(left);
                left->size += static_cast<uint32_t>(sizeof(BlockHdr)) + h->size;
                h = left;
            }
        }
        nextPhys(h)->prevTotal = static_cast<uint32_t>(sizeof(BlockHdr)) + h->size;
        pushFree(h);
    }
    void shrinkTier2InPlace(void* p, size_t needAligned) noexcept {
        BlockHdr* h = reinterpret_cast<BlockHdr*>(p) - 1;
        const uint32_t need = static_cast<uint32_t>(std::max<size_t>(16, needAligned));
        if (h->size >= need + 32u) {
            const uint32_t oldSize = h->size;
            const uint32_t remSize = oldSize - need - static_cast<uint32_t>(sizeof(BlockHdr));
            h->size = need;
            liveBytes_ -= (oldSize - need);
            BlockHdr* rem = nextPhys(h);
            rem->size      = remSize;
            rem->prevTotal = static_cast<uint32_t>(sizeof(BlockHdr)) + need;
            rem->isFree    = 1;
            rem->magic     = kMagic;
            coalesceAndInsert(rem);
        }
    }
    bool tryGrowTier2InPlace(void* p, size_t needAligned) noexcept {
        BlockHdr* h = reinterpret_cast<BlockHdr*>(p) - 1;
        BlockHdr* right = nextPhys(h);
        const uint32_t combined = h->size + (right->isFree ? (static_cast<uint32_t>(sizeof(BlockHdr)) + right->size) : 0u);
        if (!right->isFree || combined < needAligned) return false;
        unlinkFree(right);
        const uint32_t oldSize = h->size;
        h->size = combined;
        splitIfRemainder(h, static_cast<uint32_t>(needAligned));
        nextPhys(h)->prevTotal = static_cast<uint32_t>(sizeof(BlockHdr)) + h->size;
        liveBytes_ += (h->size - oldSize);
        peakBytes_ = std::max(peakBytes_, liveBytes_);
        return true;
    }

    alignas(16) std::array<uint8_t, kTotalBytes> buf_{};
    std::array<void*, kNumClasses> freeHead_{};
    std::array<uint16_t, kNumClasses> bump_{};
    BlockHdr* tier2FreeHead_ = nullptr;
    size_t liveBytes_ = 0;
    size_t peakBytes_ = 0;
    uint64_t allocCalls_ = 0;
    uint32_t oomCount_ = 0;
};

enum class WorkshopSlotState : uint8_t {
    Free       = 0,
    UiBuilding = 1,
    Published  = 2,
    RtOwned    = 3
};

struct WorkshopVmSlot {
    std::atomic<WorkshopSlotState> state{WorkshopSlotState::Free};
    FixedPoolAllocator pool{};
    lua_State* L = nullptr;
    WorkshopMeterSnapshot* meterUd = nullptr;
    WorkshopSceneFrame* activeTargetFrame = nullptr;

    // Default global flags captured during top-level script load
    RoomProfile defaultRoom = RoomProfile::Ambient;
    VirtualRoom defaultVirtualRoom = VirtualRoom::ListeningRoom;
    float defaultRoomDistanceM = 1.5f;
    bool hasDefaultRoom = false;
    bool defaultBassBypass = true;
    bool hasDefaultBassBypass = false;

    size_t baselineBytes = 0;
    double scriptTimeSec = 0.0;
    int callArity = 4; // 3=(t,meter,out), 4=(t,dt,meter,out), 5=(t,dt,meter,out,p)
    bool inTopLevelInit = false;
    bool aborted = false;
    bool faulted = false;
    bool usesStftStereo = false;
    bool usesStftSurround = false;
    uint32_t paramCount = 0;
    std::array<WorkshopParamSpec, kMaxWorkshopParams> paramSpecs{};
    char lastError[128] = {};
};

// Extract pure Lua code + @title/@author/@category/@desc metadata from raw clipboard/chat/Markdown text.
// Also performs static guard checks (e.g. rejects `local x = param(...)` which freezes UI sliders).
WorkshopCompileResult extractAndSanitizeWorkshopScript(std::string_view rawInput);

// Parse source name string (case/separator-insensitive + common LLM aliases).
bool parseWorkshopSourceName(std::string_view name, WorkshopSource& outSource) noexcept;

// Parse room mode string (case-insensitive + common aliases).
bool parseWorkshopRoomName(std::string_view name, RoomProfile& outRoom) noexcept;
bool parseWorkshopRoomSpec(std::string_view name, RoomProfile& outRoom,
                           VirtualRoom& outVirtualRoom, float& outDefaultDistM) noexcept;

// Destroy any lua_State inside slot and hard-reset its FixedPoolAllocator.
void destroyWorkshopSlotVm(WorkshopVmSlot& slot) noexcept;

// Compile clean or raw Lua script into an exclusively UI-owned slot, run 4 extreme dry-run blocks,
// then rebuild a pristine state ready for RT execution (zero state pollution from dry-run!).
WorkshopCompileResult compileWorkshopScriptIntoSlot(WorkshopVmSlot& slot,
                                                    std::string_view rawInput,
                                                    double sampleRate);

// Execute one RT control block (256 samples) inside an RT-owned slot.
// Strictly noexcept, ZERO OS heap allocations, ZERO mutexes, bounded by LUA_MASKCOUNT = 1500.
bool evalWorkshopSlotRt(WorkshopVmSlot& slot,
                        double dtSec,
                        const WorkshopMeterSnapshot& meter,
                        const std::array<float, kMaxWorkshopParams>& paramVals,
                        WorkshopSceneFrame& outFrame) noexcept;

}  // namespace spatial
