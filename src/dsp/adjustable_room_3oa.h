#pragma once

#include <array>
#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

#include "dsp/fft_wrapper.h"
#include "dsp/obr_pool.h"
#include "dsp/spatial_types.h"

namespace spatial {

struct AdjustableRoomMetrics {
    int sampleRate = 48000;
    VirtualRoom builtRoom = VirtualRoom::ListeningRoom;
    RoomProfile builtProfile = RoomProfile::Ambient;
    float builtDistanceM = 1.5f;
    int peakDelaySamples = 104;
    int lowFreqDelaySamples = 79;
    float frontalLowFreqGain = 0.60f;
    float frontalVocalGain = 0.60f;
    float directLowFreqGain = 0.60f;
    float directVocalGain = 0.60f;
    int roomNumParts = 16;
};

// First-Principles Lock-Free, Zero-RT-Allocation Two-Stage Partitioned 3OA Binaural Room Decoder
//
// Red-Team Hardened Two-Stage Architecture (0-Sample Extra Latency, Flat RT CPU):
//  - Default KU100 ListeningRoom @ 1.5 m (and ANY Direct mode across all 3 rooms) bypasses this
//    class completely -> 0.000e+00 bit-exact native OBR parity & 0 bytes of audio RAM allocated!
//  - Stage 1 (Uniform Head): B_head = 256, N_fft = 512, kHeadParts = 16 (samples [0..4095],
//    85.3 ms @ 48 kHz). Worker blends ONLY these 16 partitions (< 0.15 ms drag rebuild!).
//  - Stage 2 (Amortized Long Tail): B_tail = 2048, N_fft = 4096 (samples [4096..end], up to
//    1.707 s @ 48/96 kHz). Since direct sound ends at <= 1024 samples, tail is pure scalar
//    tailGain * base.tailSpec (ZERO tail copies in the 4 KernelSlots!). Amortized 2 SH channels
//    per 256-sample sub-block (zero CPU spikes, exact 0-sample seam alignment at sample 4096).
//  - Dual-Tail Cross-Base State Machine: same-base drags crossfade immediately over 10 ms;
//    cross-base switches (e.g. Cinema <-> Concert, LR Amb <-> Rev) warm altTail for 1 full
//    2048-sample chunk and promote atomically at sub-block 0 (rtFadeTotal <= 1920 <= 2048 across
//    44.1..192 kHz -> zero mid-chunk Frankenspectrum, zero 2048-sample boundary clicks!).
//  - Lazy Concert Hall base loading (bases_[3] stays 0 bytes until ConcertHall is first requested);
//    rt_->tailFdl is pre-allocated once to max(Cinema, Concert) depth so RT never reallocates.
//  - Exact Horizontal-Equator Parseval BS.1770-4 * IEC 60268-1 diffuse loudness lock to OBR
//    Ambient across all rooms (ListeningRoom / Cinema / Concert), profiles & distances (0.8..10 m).
class AdjustableRoom3OADecoder {
public:
    static constexpr int kNumSH = 16;
    static constexpr int kBlockSize = 256;
    static constexpr int kFftSize = 512;
    static constexpr int kMaxDirectParts = 4;      // Up to 1024 taps (256 @ 48k, 512 @ 96k, 1024 @ 192k)
    static constexpr int kHeadParts = 16;          // Exact Stage 1 span: [0..4095]
    static constexpr int kTailStartSample = kHeadParts * kBlockSize; // 4096 (MUST never derive from pruned parts!)
    static constexpr int kTailBlockSize = 2048;    // 8 x 256 sub-blocks
    static constexpr int kTailFftSize = 4096;      // 2x OLS FFT for Stage 2 tail
    static constexpr int kHardMaxTailParts = 84;   // Full 1.707 s @ 44.1/48/96 kHz (38 @ 48k, 78 @ 96k), 917 ms @ 192k
    static constexpr int kNumSlots = 4;
    static constexpr int kNumBases = 4;            // 0=ObrAmb, 1=ObrRev, 2=CinemaHall, 3=ConcertHall

    AdjustableRoom3OADecoder() = default;
    ~AdjustableRoom3OADecoder();

    AdjustableRoom3OADecoder(const AdjustableRoom3OADecoder&) = delete;
    AdjustableRoom3OADecoder& operator=(const AdjustableRoom3OADecoder&) = delete;

    void prepare(int sampleRate, const Obr3OAPool& obrPool, float obrRefAmbientEnergy);
    void beginShutdown() noexcept;
    void shutdown();

    // Control/UI thread: enqueue latest (VirtualRoom, RoomProfile, distanceM) — noexcept & 0-alloc!
    void requestBuildAsync(VirtualRoom room, RoomProfile profile, float distanceM) noexcept;
    void markNativeOrBypassed() noexcept;
    void waitForIdle();

    // Lock-free UI-safe peak delay query for SpatialEngine::computePublishedAlgoLatency().
    int publishedPeakDelaySamples() const noexcept {
        return publishedPeakDelaySamples_.load(std::memory_order_acquire);
    }

    // RT-safe state reset, block entry gate, and combined 2-stage dual-3OA processor (0-alloc, 0-lock!)
    void resetRtState() noexcept;
    bool prepareBlockRt(bool wantAdjustable, VirtualRoom room, RoomProfile profile,
                        int wantDistCm, bool wasUsingAdjustable,
                        AdjustableRoomMetrics& outMetrics) noexcept;
    void processDual3OA(const float* const* shAmb,
                        const float* const* shDir,
                        bool hasDir,
                        float* outL, float* outR) noexcept;

private:
    struct AlignedBuf {
        float* ptr = nullptr;
        size_t count = 0;

        AlignedBuf() = default;
        ~AlignedBuf() { reset(); }
        AlignedBuf(const AlignedBuf&) = delete;
        AlignedBuf& operator=(const AlignedBuf&) = delete;

        void allocate(size_t n);
        void zero() noexcept;
        void reset() noexcept;
        void swapWith(AlignedBuf& other) noexcept {
            std::swap(ptr, other.ptr);
            std::swap(count, other.count);
        }
        float* data() noexcept { return ptr; }
        const float* data() const noexcept { return ptr; }
    };

    struct KernelSlot {
        int headNumParts = 2;       // <= kHeadParts (16)
        int tailBaseIdx = 0;        // 0..3 -> read-only bases_[tailBaseIdx].tailSpecL/R
        int tailNumParts = 0;       // <= allocatedMaxTailParts_
        float tailGain = 0.0f;      // exact wRoom scalar applied to Stage 2 tail
        int builtDistCm = 150;
        AdjustableRoomMetrics metrics{};
        std::array<AlignedBuf, kNumSH> headSpecL{};
        std::array<AlignedBuf, kNumSH> headSpecR{};
        std::atomic<bool> owned{ false };
    };

    // Pre-FFT'd base room (0=ObrAmb, 1=ObrRev, 2=CinemaHall, 3=ConcertHall[lazy]) + O(1) quadratic metrics
    struct PrecomputedBase {
        int dirNumParts = 2;        // <= kMaxDirectParts
        int headRoomNumParts = 16;  // <= kHeadParts
        int tailNumParts = 0;       // <= maxTailParts_
        std::array<AlignedBuf, kNumSH> dirSpecL{};
        std::array<AlignedBuf, kNumSH> dirSpecR{};
        std::array<AlignedBuf, kNumSH> headRoomSpecL{};
        std::array<AlignedBuf, kNumSH> headRoomSpecR{};
        std::array<AlignedBuf, kNumSH> tailSpecL{};
        std::array<AlignedBuf, kNumSH> tailSpecR{};
        // Exact full-spectrum Horizontal-Equator Parseval BS.1770-4 * IEC 60268-1 quadratic form
        double eDD = 0.40;
        double eDR = 0.0;
        double eRR = 0.05;
        // Exact 200-4000 Hz 1/f frontal 0-deg vocal quadratic form
        double vDD = 0.36;
        double vDR = 0.0;
        double vRR = 0.02;
        // Direct-locked 60 Hz signed frontal gain & room 60 Hz projection
        double lfDirSigned = 0.60;
        double lfRoomProj = 0.0;
    };

    enum class TailStageState : uint8_t {
        Idle = 0,
        WaitingChunkStart = 1,
        WarmingAltTail = 2
    };

    // Heap-allocated RT-only state (keeps sizeof(AdjustableRoom3OADecoder) small & stack-safe)
    struct RtState {
        RealFFT headFft;
        RealFFT tailFft;
        int rtCurSlot = -1;
        int rtPrevSlot = -1;
        int rtStagedSlot = -1; // Mutually exclusive with rtPrevSlot (preserves 4-slot proof!)
        int rtTailBase = -1;
        int rtFadePos = 480;
        int rtFadeTotal = 480;
        TailStageState tailStageState = TailStageState::Idle;
        bool tailStageReady = false;

        // Stage 1 (B_head = 256, N_fft = 512)
        int headFdlHead = 0;
        int dirFdlHead = 0;
        int dirDrainBlocks = 0;
        std::array<std::array<float, kBlockSize>, kNumSH> headPrevIn{};
        std::array<std::array<float, kBlockSize>, kNumSH> dirPrevIn{};
        std::array<AlignedBuf, kNumSH> headFdl{};
        std::array<AlignedBuf, kNumSH> dirFdl{};
        AlignedBuf headTimeBuf{};
        AlignedBuf headAccL{};
        AlignedBuf headAccR{};
        AlignedBuf headPrevAccL{};
        AlignedBuf headPrevAccR{};
        AlignedBuf headOutL{};
        AlignedBuf headOutR{};
        AlignedBuf headPrevOutL{};
        AlignedBuf headPrevOutR{};

        // Stage 2 (Amortized B_tail = 2048, N_fft = 4096, zero-copy 3-buffer ring!)
        int tailSub = 0;       // 0..7
        int tailWorkIdx = 0;   // 0..2: stage=tailWorkIdx, cur=(+2)%3, prev=(+1)%3
        int tailFdlHead = 0;
        std::array<std::array<AlignedBuf, kNumSH>, 3> tailInRing{}; // each kTailBlockSize (2048)
        std::array<AlignedBuf, kNumSH> tailFdl{};                   // each allocatedMaxTailParts_ * kTailFftSize
        AlignedBuf tailTimeBuf{};   // 4096
        AlignedBuf tailAccL{};      // 4096
        AlignedBuf tailAccR{};      // 4096
        AlignedBuf altTailAccL{};   // 4096
        AlignedBuf altTailAccR{};   // 4096
        AlignedBuf tailIfftOutL{};  // 4096 (OLS writes full 4096; valid linear output = [2048..4095]!)
        AlignedBuf tailIfftOutR{};  // 4096
        AlignedBuf tailEmitL{};     // 2048
        AlignedBuf tailEmitR{};     // 2048
        AlignedBuf prevTailEmitL{}; // 2048
        AlignedBuf prevTailEmitR{}; // 2048
        AlignedBuf altTailEmitL{};  // 2048
        AlignedBuf altTailEmitR{};  // 2048
    };

    struct BuildRequest {
        VirtualRoom room = VirtualRoom::ListeningRoom;
        RoomProfile profile = RoomProfile::Ambient;
        int distCm = 150;
        uint64_t gen = 0;
    };

    static constexpr uint64_t kEmptyPending = 7ULL; // slotIdx=7 sentinel
    static constexpr uint64_t kInvalidReqKey = ~0ULL;

    // 12-bit distCm (0..4095 cm = 0.00..40.95 m), 2-bit room (0..3), 2-bit profile (0..3), 45-bit gen
    static uint64_t packPending(int slotIdx, VirtualRoom room, RoomProfile profile, int distCm, uint64_t gen) noexcept {
        return (static_cast<uint64_t>(slotIdx & 7)) |
               (static_cast<uint64_t>(static_cast<int>(room) & 3) << 3) |
               (static_cast<uint64_t>(static_cast<int>(profile) & 3) << 5) |
               (static_cast<uint64_t>(distCm & 4095) << 7) |
               ((gen & ((1ULL << 45) - 1ULL)) << 19);
    }
    static int unpackSlotIdx(uint64_t p) noexcept { return static_cast<int>(p & 7ULL); }
    static VirtualRoom unpackRoom(uint64_t p) noexcept { return static_cast<VirtualRoom>((p >> 3) & 3ULL); }
    static RoomProfile unpackProfile(uint64_t p) noexcept { return static_cast<RoomProfile>((p >> 5) & 3ULL); }
    static int unpackDistCm(uint64_t p) noexcept { return static_cast<int>((p >> 7) & 4095ULL); }
    static uint64_t unpackGen(uint64_t p) noexcept { return (p >> 19); }

    static uint64_t makeReqKey(VirtualRoom room, RoomProfile profile, int distCm) noexcept {
        return (static_cast<uint64_t>(static_cast<int>(room) & 3)) |
               (static_cast<uint64_t>(static_cast<int>(profile) & 3) << 2) |
               (static_cast<uint64_t>(distCm & 4095) << 4);
    }

    void workerLoop();
    bool ensureBaseAssetsLoadedLocked();
    bool ensureCinemaBaseLoadedLocked();
    bool ensureConcertBaseLoadedLocked();
    void ensurePoolAllocatedLocked();
    void prepBaseLocked(int bIdx,
                        const std::array<std::vector<float>, kNumSH>& bDirL,
                        const std::array<std::vector<float>, kNumSH>& bDirR,
                        const std::array<std::vector<float>, kNumSH>& bRoomL,
                        const std::array<std::vector<float>, kNumSH>& bRoomR);
    int claimSlotLocked() noexcept;
    void buildAndPublishLocked(const BuildRequest& req);
    void adoptPendingSlotRt(bool forceImmediate) noexcept;
    void accumulateHeadFdl(const AlignedBuf* specL, const AlignedBuf* specR,
                           const std::array<AlignedBuf, kNumSH>& fdl,
                           int head, int numParts, int maxParts,
                           float* accL, float* accR, bool clearAcc) noexcept;
    void accumulateTailChannel(int baseIdx, int q, int fdlHead,
                               float* accL, float* accR) noexcept;

    int sampleRate_ = 48000;
    float obrRefAmbEnergy_ = 0.40f;
    int obrDirectPeakDelay_ = 104;
    int obrLowFreqDelay_ = 79;
    float obrDirectLowFreqGain_ = 0.60f;
    float obrDirectVocalGain_ = 0.60f;
    int maxTailParts_ = 38;
    int directNumParts_ = 2;

    mutable std::mutex reqMu_;
    std::condition_variable reqCv_;
    std::condition_variable idleCv_;
    std::thread worker_;
    bool workerRunning_ = false;
    bool stopWorker_ = false;
    uint64_t reqSeq_ = 0;
    uint64_t doneSeq_ = 0;
    uint64_t lastReqKey_ = kInvalidReqKey;
    BuildRequest latestReq_{};

    std::atomic<bool> cancelRequested_{ false };
    std::atomic<bool> desiredIsNative_{ true };
    std::atomic<uint64_t> entryMinGen_{ 0 };
    std::atomic<int> publishedPeakDelaySamples_{ 104 };

    // Lazy worker-only assets (0 bytes until first adjustable request; bases_[2]/[3] lazy until Cinema/Concert!)
    bool baseAssetsLoaded_ = false;
    bool cinemaBaseLoaded_ = false;
    bool concertBaseLoaded_ = false;
    RealFFT buildHeadFft_;
    RealFFT buildTailFft_;
    std::array<std::vector<float>, kNumSH> obrDirTimeL_{}; // Cached for lazy Cinema/Concert BS.1770 metric build
    std::array<std::vector<float>, kNumSH> obrDirTimeR_{};
    std::array<AlignedBuf, kNumSH> staticDirectSpecL_{};
    std::array<AlignedBuf, kNumSH> staticDirectSpecR_{};
    std::array<PrecomputedBase, kNumBases> bases_{}; // 0=ObrAmb, 1=ObrRev, 2=CinemaHall, 3=ConcertHall

    // Lazy one-time allocated 4-slot lock-free pool + heap RtState
    std::atomic<bool> poolAllocated_{ false };
    int allocatedMaxTailParts_ = 0;
    std::array<std::unique_ptr<KernelSlot>, kNumSlots> slots_{};
    std::unique_ptr<RtState> rt_{};
    std::atomic<uint64_t> pendingPacked_{ kEmptyPending };
    std::array<uint64_t, kNumSlots> slotGen_{};
};

}  // namespace spatial
