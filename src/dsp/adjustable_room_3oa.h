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

#include "dsp/custom_sofa_3oa.h"
#include "dsp/fft_wrapper.h"
#include "dsp/obr_pool.h"
#include "dsp/spatial_types.h"

namespace spatial {

struct AdjustableRoomSpecKey {
    int earId = 0;           // PinnaProfileId: 0=KU100, 1=MIT KEMAR, 2=SADIE H20, 3=SADIE D2, 4=Custom 3D SOFA
    uint32_t earEpoch = 0;   // Monotonic epoch bumped whenever custom 3D .sofa changes
    VirtualRoom room = VirtualRoom::ListeningRoom;
    RoomProfile profile = RoomProfile::Ambient;
    int distCm = 150;
    int decayPctQ = 100;     // Quantized round(clamp(decayPct, 0.20..1.00) * 100)
    bool earlyRefOn = false;

    bool operator==(const AdjustableRoomSpecKey&) const noexcept = default;
};

struct AdjustableRoomMetrics {
    int sampleRate = 48000;
    int builtEarId = 0;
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
    int roomActiveTaps = 4096;
};

// First-Principles Lock-Free, Zero-RT-Allocation Unified Two-Stage Partitioned 3OA Binaural Room Decoder
//
// Unified Multi-Ear + Physical Room Architecture (0-Sample Extra Latency, Flat RT CPU):
//  - Default KU100 ListeningRoom @ 1.5 m (and KU100 Direct across all 3 rooms) bypasses this
//    class completely -> 0.000e+00 bit-exact native OBR parity & 0 bytes of audio RAM allocated!
//  - Supports BOTH KU100 fast-path (earId == 0) AND real measured 3OA ear models (MIT KEMAR,
//    SADIE II H20, SADIE II D2, and user-imported 3D .sofa dry ears) across ALL virtual rooms
//    (ListeningRoom, physical Lebedev-86 CinemaHall & ConcertHall), distances (0.8..10.0 m),
//    Direct/Ambient/Reverberant, Decay trim (20..100%), and Early Reflections!
//  - Stage 1 (Uniform Head): B_head = 256, N_fft = 512, kHeadParts = 16 (samples [0..4095]).
//    Each KernelSlot owns BOTH its Stage 1 headSpecL/R AND directSpecL/R (kMaxDirectParts = 8,
//    covering 512 taps @ 48 kHz up to 2048 taps @ 192 kHz -> 0 UAF across live ear switches!).
//  - Stage 2 (Amortized Long Tail): B_tail = 2048, N_fft = 4096 (samples [4096..end], up to
//    1.707 s @ 48/96 kHz). Uses 4 immutable KU100 base banks + 4 immutable dynamic ear tail banks
//    tracked by monotonic uint64_t tailBankId (reclaimed ONLY when no owned KernelSlot references
//    it!). Amortized 2 SH channels per 256-sample sub-block (zero CPU spikes, exact 0-sample seam).
//  - Continuous Ear-Room Acoustic Assembly (100% decoupled from the 4096-sample FFT boundary):
//    non-KU100 wet rooms assemble full-length continuous physical room IRs filtered from t=0 by
//    causal min-phase diffuse-field ear transfer W_DF(f), smoothly crossfaded over physical mixing
//    time with 1st+2nd-order shoebox mirror early reflections convolved on the target ear's 3OA
//    HRIR, then frequency-dependent Decay trimmed, then sliced into Stage 1 + Stage 2!
//  - Exact Horizontal-Equator Parseval BS.1770-4 * IEC 60268-1 diffuse loudness lock to OBR
//    Ambient across all ears, rooms, profiles, distances, and Decay settings.
class AdjustableRoom3OADecoder {
public:
    static constexpr int kNumSH = 16;
    static constexpr int kBlockSize = 256;
    static constexpr int kFftSize = 512;
    static constexpr int kMaxDirectParts = 8;      // Up to 2048 taps (512 @ 48k, 1024 @ 96k, 2048 @ 192k)
    static constexpr int kHeadParts = 16;          // Exact Stage 1 span: [0..4095]
    static constexpr int kTailStartSample = kHeadParts * kBlockSize; // 4096 (MUST never derive from pruned parts!)
    static constexpr int kTailBlockSize = 2048;    // 8 x 256 sub-blocks
    static constexpr int kTailFftSize = 4096;      // 2x OLS FFT for Stage 2 tail
    static constexpr int kHardMaxTailParts = 84;   // Full 1.707 s @ 44.1/48/96 kHz (38 @ 48k, 78 @ 96k), 917 ms @ 192k
    static constexpr int kNumSlots = 4;
    static constexpr int kNumBases = 4;            // 0=ObrAmb, 1=ObrRev, 2=CinemaHall, 3=ConcertHall (KU100 immutable)
    static constexpr int kNumDynTailBanks = 4;     // 4 immutable dynamic ear tail banks (bankSlot = 4..7)

    AdjustableRoom3OADecoder() = default;
    ~AdjustableRoom3OADecoder();

    AdjustableRoom3OADecoder(const AdjustableRoom3OADecoder&) = delete;
    AdjustableRoom3OADecoder& operator=(const AdjustableRoom3OADecoder&) = delete;

    void prepare(int sampleRate, const Obr3OAPool& obrPool, float obrRefAmbientEnergy);
    void beginShutdown() noexcept;
    void shutdown();

    // Control/UI thread: install or clear compiled dry 3D .sofa snapshot (earId == 4).
    void setCustomDryEar3OA(std::shared_ptr<const DryEar3OASnapshot> snap, uint32_t epoch);

    // Control/UI thread: enqueue latest (room, profile, distM, earId, earEpoch, decayPct, earlyRefOn) — noexcept & 0-alloc!
    void requestBuildAsync(VirtualRoom room, RoomProfile profile, float distanceM,
                           int earId = 0, uint32_t earEpoch = 0,
                           float decayPct = 1.0f, bool earlyRefOn = false) noexcept;
    void markNativeOrBypassed() noexcept;
    void waitForIdle();

    // Lock-free UI-safe queries for SpatialEngine::computePublishedAlgoLatency() & Ear UI readout.
    int publishedPeakDelaySamples() const noexcept {
        return publishedPeakDelaySamples_.load(std::memory_order_acquire);
    }
    int publishedActiveTaps() const noexcept {
        return publishedActiveTaps_.load(std::memory_order_acquire);
    }

    // RT-safe state reset, block entry gate, and combined 2-stage dual-3OA processor (0-alloc, 0-lock!)
    void resetRtState() noexcept;
    int allocatedMaxTailParts() const noexcept { return allocatedMaxTailParts_; }
    bool hasActiveTransitionOrPendingRt(bool wantDir) const noexcept {
        if (!poolAllocated_.load(std::memory_order_acquire) || !rt_) return true;
        const auto& r = *rt_;
        return (r.rtPrevSlot >= 0) ||
               (r.rtStagedSlot >= 0) ||
               (r.tailStageState != TailStageState::Idle) ||
               r.tailStageReady ||
               (!wantDir && r.dirDrainBlocks > 0) ||
               (pendingPacked_.load(std::memory_order_acquire) != kEmptyPending);
    }
    // O(1) lockstep FDL & Stage-2 sub-block phase ticker during tray-idle silence auto-sleep
    // (guarantees exact 0.000e+00 wakeup parity by keeping tailSub / headFdlHead / tailFdlHead aligned!).
    void advanceSilentBlockRt() noexcept {
        if (!poolAllocated_.load(std::memory_order_acquire) || !rt_) return;
        auto& r = *rt_;
        r.headFdlHead = (r.headFdlHead + 1) % kHeadParts;
        if (r.dirDrainBlocks > 0) {
            r.dirFdlHead = (r.dirFdlHead + 1) % kMaxDirectParts;
        }
        if (r.tailSub == 7) {
            r.tailWorkIdx = (r.tailWorkIdx + 1) % 3;
            if (allocatedMaxTailParts_ > 0) {
                r.tailFdlHead = (r.tailFdlHead + 1) % allocatedMaxTailParts_;
            }
        }
        r.tailSub = (r.tailSub + 1) & 7;
    }
    bool prepareBlockRt(bool wantAdjustable, const AdjustableRoomSpecKey& reqKey,
                        bool wasUsingAdjustable,
                        AdjustableRoomMetrics& outMetrics,
                        bool deferResetOnExit = false) noexcept;
    // Backward-compatible KU100 overload (used by direct unit tests).
    bool prepareBlockRt(bool wantAdjustable, VirtualRoom room, RoomProfile profile,
                        int wantDistCm, bool wasUsingAdjustable,
                        AdjustableRoomMetrics& outMetrics) noexcept {
        AdjustableRoomSpecKey key{};
        key.earId = 0;
        key.earEpoch = 0;
        key.room = room;
        key.profile = profile;
        key.distCm = wantDistCm;
        key.decayPctQ = 100;
        key.earlyRefOn = false;
        return prepareBlockRt(wantAdjustable, key, wasUsingAdjustable, outMetrics);
    }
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

    struct TailBank {
        uint64_t id = 0;
        int numParts = 0;
        std::array<AlignedBuf, kNumSH> specL{};
        std::array<AlignedBuf, kNumSH> specR{};
    };

    struct KernelSlot {
        int headNumParts = 2;       // <= kHeadParts (16)
        int directNumParts = 2;     // <= kMaxDirectParts (8)
        int tailBankSlot = -1;      // -1=none, 0..3=bases_[0..3], 4..7=dynTailBanks_[0..3]
        uint64_t tailBankId = 0;    // Monotonic immutable tail bank identity (0 = no tail)
        int tailNumParts = 0;       // <= allocatedMaxTailParts_
        float tailGain = 0.0f;      // exact wRoom scalar applied to Stage 2 tail
        AdjustableRoomSpecKey specKey{};
        uint64_t slotGen = 0;
        AdjustableRoomMetrics metrics{};
        std::array<AlignedBuf, kNumSH> headSpecL{};
        std::array<AlignedBuf, kNumSH> headSpecR{};
        std::array<AlignedBuf, kNumSH> directSpecL{};
        std::array<AlignedBuf, kNumSH> directSpecR{};
        std::atomic<bool> owned{ false };
    };

    // Pre-FFT'd base room + O(1) quadratic metrics (used for KU100 bases_[0..3] AND cached dynamic ear base!)
    struct PrecomputedBase {
        int dirNumParts = 2;        // <= kMaxDirectParts
        int headRoomNumParts = 16;  // <= kHeadParts
        int tailNumParts = 0;       // <= maxTailParts_
        int tailBankSlot = -1;      // 0..3 for KU100 bases, 4..7 for dynTailBanks_, -1 for dry/none
        uint64_t tailBankId = 0;
        int peakDelaySamples = 104;
        int lowFreqDelaySamples = 79;
        float directLowFreqGain = 0.60f;
        float directVocalGain = 0.60f;
        int roomActiveTaps = 512;
        std::array<AlignedBuf, kNumSH> dirSpecL{};
        std::array<AlignedBuf, kNumSH> dirSpecR{};
        std::array<AlignedBuf, kNumSH> headRoomSpecL{};
        std::array<AlignedBuf, kNumSH> headRoomSpecR{};
        std::array<AlignedBuf, kNumSH> tailSpecL{}; // Only used by immutable KU100 bases_[0..3]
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

    struct DynCacheKey {
        int earId = -1;
        uint32_t earEpoch = 0;
        VirtualRoom room = VirtualRoom::ListeningRoom;
        RoomProfile profile = RoomProfile::Ambient;
        int decayPctQ = 100;
        bool earlyRefOn = false;
        bool operator==(const DynCacheKey&) const noexcept = default;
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
        int rtTailBankSlot = -1;
        uint64_t rtTailBankId = 0;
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
        AdjustableRoomSpecKey key{};
        uint64_t gen = 0;
    };

    static constexpr uint64_t kEmptyPending = 7ULL; // slotIdx=7 sentinel

    // Pack slotIdx (3 bits) + gen (61 bits); full specKey lives immutably in slots_[slotIdx]!
    static uint64_t packPending(int slotIdx, uint64_t gen) noexcept {
        return (static_cast<uint64_t>(slotIdx & 7)) | (gen << 3);
    }
    static int unpackSlotIdx(uint64_t p) noexcept { return static_cast<int>(p & 7ULL); }
    static uint64_t unpackGen(uint64_t p) noexcept { return (p >> 3); }

    void workerLoop();
    bool ensureBaseAssetsLoadedLocked();
    bool ensureCinemaBaseLoadedLocked();
    bool ensureConcertBaseLoadedLocked();
    bool ensureDynBaseLoadedLocked(const AdjustableRoomSpecKey& key);
    void ensurePoolAllocatedLocked();
    int claimDynTailBankLocked(int avoidBankSlot) noexcept;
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
    void accumulateTailChannel(int bankSlot, int q, int fdlHead,
                               float* accL, float* accR) noexcept;
    int tailNumPartsForBank(int bankSlot) const noexcept;

    int sampleRate_ = 48000;
    float obrRefAmbEnergy_ = 0.40f;
    int obrDirectPeakDelay_ = 104;
    int obrLowFreqDelay_ = 79;
    float obrDirectLowFreqGain_ = 0.60f;
    float obrDirectVocalGain_ = 0.60f;
    int maxTailParts_ = 38;

    mutable std::mutex reqMu_;
    std::condition_variable reqCv_;
    std::condition_variable idleCv_;
    std::thread worker_;
    bool workerRunning_ = false;
    bool stopWorker_ = false;
    uint64_t reqSeq_ = 0;
    uint64_t doneSeq_ = 0;
    bool hasLastReqKey_ = false;
    AdjustableRoomSpecKey lastReqKey_{};
    BuildRequest latestReq_{};

    // Custom 3D .sofa dry ear snapshot (protected by reqMu_)
    std::shared_ptr<const DryEar3OASnapshot> customDryEar_{};
    uint32_t customDryEarEpoch_ = 0;

    std::atomic<bool> cancelRequested_{ false };
    std::atomic<bool> desiredIsNative_{ true };
    std::atomic<uint64_t> entryMinGen_{ 0 };
    std::atomic<int> publishedPeakDelaySamples_{ 104 };
    std::atomic<int> publishedActiveTaps_{ 4096 };

    // Lazy worker-only assets (0 bytes until first adjustable request; bases_[2]/[3] lazy until Cinema/Concert!)
    bool baseAssetsLoaded_ = false;
    bool cinemaBaseLoaded_ = false;
    bool concertBaseLoaded_ = false;
    RealFFT buildHeadFft_;
    RealFFT buildTailFft_;
    std::array<std::vector<float>, kNumSH> obrDirTimeL_{};
    std::array<std::vector<float>, kNumSH> obrDirTimeR_{};
    std::array<std::vector<float>, kNumSH> obrAmbRoomTimeL_{};
    std::array<std::vector<float>, kNumSH> obrAmbRoomTimeR_{};
    std::array<std::vector<float>, kNumSH> obrRevRoomTimeL_{};
    std::array<std::vector<float>, kNumSH> obrRevRoomTimeR_{};
    std::array<std::vector<float>, kNumSH> cinRoomTimeL_{};
    std::array<std::vector<float>, kNumSH> cinRoomTimeR_{};
    std::array<std::vector<float>, kNumSH> conRoomTimeL_{};
    std::array<std::vector<float>, kNumSH> conRoomTimeR_{};
    std::vector<double> ku100DfPower_{}; // Cached 2048-pt 3OA diffuse power of OBR KU100 Direct
    std::array<PrecomputedBase, kNumBases> bases_{}; // 0=ObrAmb, 1=ObrRev, 2=CinemaHall, 3=ConcertHall

    // Cached dynamic ear-room base (enables <0.15 ms distance drags on MIT KEMAR / SADIE H20 / D2 / 3D .sofa!)
    bool dynCacheValid_ = false;
    DynCacheKey dynCacheKey_{};
    PrecomputedBase dynBase_{};
    uint64_t nextDynTailBankId_ = 100ULL;
    std::array<TailBank, kNumDynTailBanks> dynTailBanks_{}; // bankSlot = 4..7

    // Lazy one-time allocated 4-slot lock-free pool + heap RtState
    std::atomic<bool> poolAllocated_{ false };
    int allocatedMaxTailParts_ = 0;
    std::array<std::unique_ptr<KernelSlot>, kNumSlots> slots_{};
    std::unique_ptr<RtState> rt_{};
    std::atomic<uint64_t> pendingPacked_{ kEmptyPending };
};

}  // namespace spatial
