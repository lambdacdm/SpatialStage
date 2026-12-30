#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "dsp/fft_wrapper.h"
#include "dsp/sofa_loader.h"
#include "dsp/spatial_types.h"

namespace spatial {

struct CustomSofa3OAMetrics {
    int sampleRate = 48000;
    RoomProfile builtRoom = RoomProfile::Direct;
    int peakDelaySamples = 64;
    int lowFreqDelaySamples = 64;
    float frontalLowFreqGain = 0.60f;   // Active room signed 60 Hz frontal gain (polarity locked to Direct)
    float frontalVocalGain = 0.60f;     // Active room 200-4000 Hz 1/f frontal RMS gain
    float directLowFreqGain = 0.60f;    // Direct kernel signed 60 Hz frontal gain
    float directVocalGain = 0.60f;      // Direct kernel 200-4000 Hz 1/f frontal RMS gain
    int roomActiveTaps = 512;
    int directActiveTaps = 512;
    float sphereCoveragePct = 0.0f;     // Un-extrapolated spherical coverage %
    double compileMs = 0.0;
};

struct CustomSofa3OACompileResult {
    bool ok = false;
    bool supports3OA = false;
    float sphereCoveragePct = 0.0f;
    double compileMs = 0.0;
    std::string reason;
};

// Immutable snapshot of a compiled dry 3OA MagLS ear model (built-in measured OR user 3D .sofa)
// safe to hand across threads to AdjustableRoom3OADecoder's background worker!
struct DryEar3OASnapshot {
    int sampleRate = 48000;
    int peakDelaySamples = 64;
    int lowFreqDelaySamples = 64;
    float directLowFreqGain = 0.60f;
    float directVocalGain = 0.60f;
    float sphereCoveragePct = 100.0f;
    std::array<std::vector<float>, 16> shL{};
    std::array<std::vector<float>, 16> shR{};
};

// Phase 2 Native AES69 .sofa -> 3OA MagLS Binaural Decoder + 3D Spherical-Harmonic Room Reflections
//
// Red-Team Hardened Architecture:
//  - Zero changes to Obr3OAPool (bit-exact 0.000e+00 parity when ObrDefault is active!).
//  - Lazy one-time fixed-size 4-slot lock-free pool allocation (0 extra RAM until a 3D .sofa is loaded).
//  - Exact 16x24 Gauss-Legendre x Uniform-Azimuth full-sphere quadrature (Y^T W Y = diag(1/(2n+1)) to 1e-15).
//  - Un-extrapolated coverage gate (>= 65% sphere coverage, eigen ratio > 5e-4) + smooth missing-cap extrapolation.
//  - Schorkhuber 2018 + Hold 2019 MagLS with head-center delay alignment, target-phase blending (1.4-2.8 kHz),
//    strictly real Nyquist, shared L+R diffuse-field HF energy restoration, and BS.1770 loudness lock to OBR.
//  - Offline 3D shoebox Mirror+Rotation early reflections + 24-direction isotropic velvet-noise diffuse tail
//    (exact physical head IACC(f) even on mono center vocals, ZERO extra RT CPU!).
//  - Combined 2-IFFT Shared-FDL RT engine: 0 RT heap allocs, 0 RT mutexes, 10 ms clickless slot crossfade.
class CustomSofa3OADecoder {
public:
    static constexpr int kNumSH = 16;
    static constexpr int kBlockSize = 256;
    static constexpr int kFftSize = 512;
    static constexpr int kMaxRoomParts = 128;  // Lazy-allocated: up to 682 ms @ 48 kHz (fits <= 32768 nFft)
    static constexpr int kMaxDirectParts = 4;  // 512 taps @ <=48k, 1024 taps @ >48k
    static constexpr int kNumSlots = 4;

    CustomSofa3OADecoder() = default;
    ~CustomSofa3OADecoder() = default;

    CustomSofa3OADecoder(const CustomSofa3OADecoder&) = delete;
    CustomSofa3OADecoder& operator=(const CustomSofa3OADecoder&) = delete;

    // Configure target sample rate & OBR BS.1770 3OA diffuse reference energies for {Ambient, Direct, Reverberant}.
    // Calling with a different sample rate invalidates any previously compiled custom 3OA cache.
    void prepare(int sampleRate, const float obrRef3OAEnergy[3]);

    // Compile dry 3OA MagLS base kernels from a pre-parsed SOFA (runs off RT thread under buildMu_).
    // If the SOFA lacks 3D spherical coverage (e.g., horizontal-only ring) or is a wet BRIR,
    // cleanly returns supports3OA=false without disturbing Discrete71Convolver.
    CustomSofa3OACompileResult compileFromParsedSofa(const ParsedSofaData& sofa, bool isDryHrir);

    // Convenience standalone wrapper (for unit tests).
    CustomSofa3OACompileResult compileFromSofaMemory(const uint8_t* bytes, size_t size);

    // Build and wait-free publish active room (Direct / Ambient / Reverberant + Decay + EarlyRef
    // + optional VirtualRoom & listeningDistanceM) and Direct split kernel into a free slot.
    bool buildAndPublishSlot(RoomProfile room, float decayPct, bool earlyRefOn,
                             CustomSofa3OAMetrics* outMetrics = nullptr,
                             VirtualRoom virtualRoom = VirtualRoom::ListeningRoom,
                             float listeningDistanceM = 1.5f);

    // Clear loaded 3OA profile (call AFTER publishing ObrDefault to avoid RT bounce).
    void clear();

    bool supports3OA() const noexcept { return hasCompiledDry_.load(std::memory_order_acquire); }
    bool hasReadySlotRt() const noexcept { return hasCustom3OAReady_.load(std::memory_order_acquire); }

    // Thread-safe immutable snapshot of the currently compiled dry 3OA MagLS ear model (returns nullptr if none).
    std::shared_ptr<const DryEar3OASnapshot> copyDryEarSnapshot() const;

    // RT-safe: resets FDL histories & atomically adopts any pending slot BEFORE activeMetricsRt() is read.
    void resetRtState() noexcept;

    // RT-safe: returns metrics of the active RT slot (never dereferences null slots!).
    CustomSofa3OAMetrics activeMetricsRt() const noexcept;

    // RT-safe combined 2-IFFT Shared-FDL dual-pass 3OA decoder:
    //   out = FDL(shAmb, roomSpec) + (hasDir ? FDL(shDir, directSpec) : drain)
    // Strictly ZERO heap allocs, ZERO mutex locks!
    void processDual3OA(const float* const* shAmb,
                        const float* const* shDir,
                        bool hasDir,
                        float* outL, float* outR,
                        bool forceDirectRoom = false) noexcept;

    // Exact SN3D 3OA isotropic BS.1770-4 diffuse-field energy helper (shared with SpatialEngine::prepare).
    static double measure3OABs1770DiffuseEnergy(const std::array<std::vector<float>, kNumSH>& shL,
                                                const std::array<std::vector<float>, kNumSH>& shR,
                                                int sampleRate);

    // Diagnostic helper for unit tests: verify exact quadrature orthogonality error (< 1e-14).
    static double verifyQuadratureOrthogonalityError();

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
        float* data() noexcept { return ptr; }
        const float* data() const noexcept { return ptr; }
    };

    struct KernelSlot {
        int roomNumParts = 2;
        int directNumParts = 2;
        CustomSofa3OAMetrics metrics{};
        std::array<AlignedBuf, kNumSH> roomSpecL{};
        std::array<AlignedBuf, kNumSH> roomSpecR{};
        std::array<AlignedBuf, kNumSH> directSpecL{};
        std::array<AlignedBuf, kNumSH> directSpecR{};
        std::atomic<bool> inUseByRt{ false };
    };

    void ensurePoolAllocatedLocked();
    void adoptPendingSlotRt() noexcept;
    void accumulateFdlChannel(const AlignedBuf* specL, const AlignedBuf* specR,
                              const std::array<AlignedBuf, kNumSH>& fdl,
                              int head, int numParts, int maxParts,
                              float* accL, float* accR, bool clearAcc) noexcept;

    int sampleRate_ = 48000;
    float obrRefEnergy_[3] = { 0.36f, 0.36f, 0.36f }; // 0=Ambient, 1=Direct, 2=Reverberant
    bool prepared_ = false;

    // Off-RT build state protected by buildMu_
    mutable std::mutex buildMu_;
    RealFFT buildFft_;
    std::array<std::vector<float>, kNumSH> dryShL_{};
    std::array<std::vector<float>, kNumSH> dryShR_{};
    CustomSofa3OAMetrics dryBaseMetrics_{};
    float sphereCoveragePct_ = 0.0f;
    double lastCompileMs_ = 0.0;
    bool poolAllocated_ = false;

    std::atomic<bool> hasCompiledDry_{ false };
    std::atomic<bool> hasCustom3OAReady_{ false };

    // Lazy one-time allocated 4-slot lock-free pool (never resized/freed until destructor)
    std::array<std::unique_ptr<KernelSlot>, kNumSlots> slots_{};
    std::atomic<int> pendingSlot_{ -1 };
    std::atomic<int> publishedCurSlot_{ -1 };

    // RT-only state (allocated once inside ensurePoolAllocatedLocked BEFORE hasCustom3OAReady_=true)
    RealFFT rtFft_;
    int rtCurSlot_ = -1;
    int rtPrevSlot_ = -1;
    int rtFadePos_ = 0;
    int rtFadeTotal_ = 480;
    int roomFdlHead_ = 0;
    int dirFdlHead_ = 0;
    int dirDrainBlocks_ = 0;

    std::array<std::array<float, kBlockSize>, kNumSH> roomPrevIn_{};
    std::array<std::array<float, kBlockSize>, kNumSH> dirPrevIn_{};
    std::array<AlignedBuf, kNumSH> roomFdl_{};
    std::array<AlignedBuf, kNumSH> dirFdl_{};
    AlignedBuf rtTimeBuf_{};
    AlignedBuf rtAccL_{};
    AlignedBuf rtAccR_{};
    AlignedBuf rtPrevAccL_{};
    AlignedBuf rtPrevAccR_{};
    AlignedBuf rtOutL_{};
    AlignedBuf rtOutR_{};
    AlignedBuf rtPrevOutL_{};
    AlignedBuf rtPrevOutR_{};
};

}  // namespace spatial
