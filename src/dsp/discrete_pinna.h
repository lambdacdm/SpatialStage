#pragma once

#include <array>
#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "dsp/fft_wrapper.h"
#include "dsp/sofa_loader.h"
#include "dsp/spatial_types.h"

namespace spatial {

enum class PinnaProfileId : int {
    ObrDefault = 0, // Default OBR v2 KU100 (untouched 3OA pool -> 0.000e+00 parity!)
    Kemar = 1,      // Built-in DF-equalized MIT KEMAR anthropometric discrete 7.1 pinna
    SadieII = 2,    // Built-in DF-equalized York SADIE II spacious discrete 7.1 pinna
    Sonicom = 3,    // Built-in DF-equalized SONICOM compact modern discrete 7.1 pinna
    CustomWav = 4,  // User-imported HeSuVi / Impulcifer 14ch or 7ch WAV BRIR/HRIR
    Count = 5
};

struct PinnaSlotMetrics {
    int sampleRate = 48000;
    int origTapCount = 0;       // Original IR length before Decay trim
    int activeTapCount = 0;     // Active IR length after Decay trim & tail prune
    int activePartitions = 0;   // Number of 256-sample OLS partitions
    int peakDelaySamples = 64;  // Direct-sound peak delay (samples)
    int lowFreqDelaySamples = 64; // 40-80 Hz group delay (samples) for LFE / LR4 bass alignment
    float frontalLowFreqGain = 0.60f; // Signed 60 Hz frontal binaural gain for bass bypass alignment
    bool isDryHrir = true;      // True if source IR <= 512 taps (anechoic HRIR vs room BRIR)
    bool isCustomFile = false;  // True if loaded from local WAV / SOFA
    bool isSofaFile = false;    // True if loaded from AES69 .sofa (excludes Impulcifer WAV EQ warning)
    int sourceChannels = 14;    // 7 or 14
    float origDurationMs = 0.0f;
};

struct PinnaWavLoadResult {
    bool ok = false;
    std::string errorMsg;
    std::string displayName;
    int origSampleRate = 48000;
    int origChannels = 0;
    int origFrames = 0;
    bool isDryHrir = false;
    bool isSofaFile = false;
    bool supports3OA = false;
    float sphereCoveragePct = 0.0f;
    int sofaMeasurements = 0;
};

// Zero-RT-allocation 14-channel (7 directional speakers x 2 ears) Overlap-Save Partitioned FDL Convolver.
// Red Team #1 [C1/C2/C3/C5/M1/M2/M3] hardened:
//  - All FDL & 4-slot kernel storage heap-allocated inside prepare() (zero stack overflow!)
//  - Wait-free 4-slot pool: UI/worker can rebuild slots at 120 Hz Decay drag with ZERO data race & ZERO RT alloc!
//  - Overlap-Save (N_fft=512, hop=256, P<=64 -> up to 16384 taps = 341.3 ms @ 48 kHz) via unordered PFFFT
//    `pffft_zconvolve_accumulate`: ZERO OLA Block-0 click on crossfade, <1.0% single-core CPU!
//  - Speaker order (7 directional speakers): 0:FL, 1:FR, 2:C, 3:RL, 4:RR, 5:SL, 6:SR
//    (matches Windows 7.1 channels [0, 1, 2, 4, 5, 6, 7], with LFE=3 handled cleanly by SpatialEngine!)
class Discrete71Convolver {
public:
    static constexpr int kNumSpeakers = 7; // FL, FR, C, RL, RR, SL, SR
    static constexpr int kBlockSize   = 256;
    static constexpr int kFftSize     = 512;
    static constexpr int kMaxParts    = 64;   // 64 * 256 = 16384 taps (341.3 ms @ 48 kHz)
    static constexpr int kMaxIrTaps   = kMaxParts * kBlockSize;
    static constexpr int kNumSlots    = 4;    // Wait-free 4-slot pool (cur + prev + pending + free)

    Discrete71Convolver() = default;
    ~Discrete71Convolver() = default;

    Discrete71Convolver(const Discrete71Convolver&) = delete;
    Discrete71Convolver& operator=(const Discrete71Convolver&) = delete;

    // Allocates all aligned FDL & 4-slot buffers off RT thread and locks reference loudness to OBR KU100.
    bool prepare(int sampleRate, float refBinauralEnergy = 0.0f);
    void resetRtState() noexcept;

    // UI/Worker thread: load a HeSuVi / Impulcifer 14ch or 7ch WAV OR standard AES69 SimpleFreeFieldHRIR .sofa!
    // Automatically dispatches by extension / magic bytes and resamples to internal sampleRate.
    PinnaWavLoadResult loadCustomFileFromPath(const std::wstring& widePath);
    PinnaWavLoadResult loadCustomWavFromPath(const std::wstring& widePath);
    PinnaWavLoadResult loadCustomWavFromMemory(const uint8_t* bytes, size_t size, const std::string& label);
    PinnaWavLoadResult loadCustomSofaFromPath(const std::wstring& widePath);
    PinnaWavLoadResult loadCustomSofaFromMemory(const uint8_t* bytes, size_t size, const std::string& label);
    PinnaWavLoadResult loadCustomSofaFromParsed(const ParsedSofaData& parsed, const std::string& label);
    void clearCustomWav();
    bool hasCustomWav() const noexcept;
    std::string customWavName() const;
    bool copyCustomRawIr14(std::array<std::vector<float>, 14>& out14) const;

    // UI/Worker thread: build & publish a new kernel slot for (profile, room, decayPct [0.2..1.0], earlyRefOn,
    // optional virtualRoom & listeningDistanceM).
    // Thread-safe & wait-free vs RT audio thread; returns published slot metrics.
    bool buildAndPublishSlot(PinnaProfileId profile, RoomProfile room,
                             float decayPct, bool earlyRefOn,
                             PinnaSlotMetrics* outMetrics = nullptr,
                             VirtualRoom virtualRoom = VirtualRoom::ListeningRoom,
                             float listeningDistanceM = 1.5f);

    // RT audio thread: process 7 directional speaker blocks (each 256 samples; any nullptr treated as silence)
    // into stereo planar `outL`, `outR`. Strictly ZERO heap allocations, ZERO mutexes!
    void processBlock(const float* const spk7[kNumSpeakers], float* outL, float* outR) noexcept;

    // RT-safe read of active slot timing & bass alignment metrics (published atomically with slot!).
    PinnaSlotMetrics activeMetricsRt() const noexcept;
    bool hasPendingOrFadeRt() const noexcept {
        return (rtFadeRem_ > 0) || (pendingSlot_.load(std::memory_order_acquire) >= 0);
    }
    void advanceSilentBlockRt() noexcept {
        fdlHead_ = (fdlHead_ + 1) & (kMaxParts - 1);
    }
    // Diagnostic helper verifying lazy RAM deferral (false on default KU100 boot until first build!).
    bool isRtAllocated() const noexcept { return rtReady_.load(std::memory_order_acquire); }

    // Helper: expose 14ch raw HeSuVi WAV channel mapping test entry point
    static const char* profileDisplayName(PinnaProfileId id) noexcept;
    static const char* profileShortName(PinnaProfileId id) noexcept;
    static const char* profileSubtitle(PinnaProfileId id) noexcept;

private:
    struct KernelSlot {
        // 7 speakers x 2 ears x kMaxParts x kFftSize unordered PFFFT spectra (heap-allocated!)
        AlignedFloatBuf specL[kNumSpeakers]; // each size = kMaxParts * kFftSize
        AlignedFloatBuf specR[kNumSpeakers];
        int numParts = 1;
        PinnaSlotMetrics metrics{};
        std::atomic<bool> inUseByRt{false};
    };

    struct RtPool {
        RealFFT rtFft;
        AlignedFloatBuf prevIn[kNumSpeakers];   // 256 samples per speaker
        AlignedFloatBuf olsTime;                // 512 samples
        AlignedFloatBuf fdlRing[kNumSpeakers];  // kMaxParts * kFftSize per speaker
        AlignedFloatBuf accL;                   // 512 samples
        AlignedFloatBuf accR;                   // 512 samples
        AlignedFloatBuf ifftOutL;               // 512 samples
        AlignedFloatBuf ifftOutR;               // 512 samples
        std::unique_ptr<KernelSlot> slots[kNumSlots];
    };

    void ensureRtPoolAllocatedLocked();
    void synthesizeBuiltIn14ch(PinnaProfileId profile, int sampleRate,
                               std::array<std::vector<float>, 14>& out14) const;
    void applyDryEarlyReflections(std::array<std::vector<float>, 14>& ir14,
                                  RoomProfile room, bool earlyRefOn,
                                  PinnaProfileId profile,
                                  VirtualRoom virtualRoom = VirtualRoom::ListeningRoom,
                                  float listeningDistanceM = 1.5f) const;
    void applyDecayAndNormalize(std::array<std::vector<float>, 14>& ir14,
                                float decayPct, bool isDryHrir,
                                PinnaSlotMetrics& metrics) const;
    void compileSlotFromIr14(KernelSlot& slot,
                             const std::array<std::vector<float>, 14>& ir14,
                             const PinnaSlotMetrics& metrics);
    void runSlotFdl(const KernelSlot& slot, float* outL, float* outR) noexcept;

    int sampleRate_ = 48000;
    int fadeTotal_ = 480;
    float refBinauralEnergy_ = 1.0f;
    bool prepared_ = false;
    bool buildFftPrepared_ = false;

    // Lazy heap-allocated RT pool (~7.88 MiB saved on default OBR KU100 boot!).
    // Published once via rtReady_ release/acquire barrier -> 100% wait-free & 0 RT allocs!
    RealFFT buildFft_;
    std::unique_ptr<RtPool> rtPool_;
    std::atomic<bool> rtReady_{false};
    std::array<float, kBlockSize> tmpOutL_{};
    std::array<float, kBlockSize> tmpOutR_{};
    int fdlHead_ = 0;

    // Wait-free 4-slot kernel pool indices
    std::atomic<int> pendingSlot_{-1};
    int rtCurSlot_ = 0;
    int rtPrevSlot_ = -1;
    int rtFadeRem_ = 0;
    std::atomic<int> publishedCurSlot_{0};

    // UI/Worker-only raw custom WAV cache (protected by buildMu_, NEVER touched on RT thread!)
    mutable std::mutex buildMu_;
    std::array<std::vector<float>, 14> customRawIr14_{};
    bool hasCustomWav_ = false;
    bool customIsDry_ = false;
    bool customIsSofa_ = false;
    int customOrigChannels_ = 14;
    std::string customWavName_;
};

// Lock-free Radar Virtual Speaker Click-to-Audition Burst Generator (Red Team #1 [C8]):
//  - Triggered via atomic sequence increment (re-clicking same speaker smoothly retriggers!)
//  - Generates 0.50 s band-limited pink noise (250 Hz..12 kHz; 30..100 Hz for LFE) at -18 dBFS RMS
//    with 20 ms raised-cosine ramps, injected POST-upmixer directly into OBR / Discrete / HT renderer!
class RadarAuditionGenerator {
public:
    void prepare(int sampleRate) noexcept;
    void reset() noexcept;

    // UI thread: speakerWinIdx in Windows 7.1 order [0:FL, 1:FR, 2:C, 3:LFE, 4:RL, 5:RR, 6:SL, 7:SR]
    void triggerSpeaker(int speakerWinIdx) noexcept;
    void cancel() noexcept;

    // RT audio thread: fills `outMono[0..numSamples-1]` and returns active Windows 7.1 speaker index (0..7),
    // or returns -1 when idle (0% CPU bypass!).
    int generateBlock(float* outMono, int numSamples, bool allowAudition) noexcept;

private:
    float nextPink() noexcept;
    void configFilter(bool isLfe) noexcept;

    int sampleRate_ = 48000;
    int totalSamples_ = 24000; // 0.50 s @ 48 kHz
    int rampSamples_ = 960;    // 20 ms cosine ramp

    std::atomic<uint32_t> triggerSeq_{0};
    std::atomic<int> triggerCh_{-1};
    std::atomic<uint32_t> cancelSeq_{0};

    uint32_t lastSeenSeq_ = 0;
    uint32_t lastSeenCancel_ = 0;
    int activeCh_ = -1;
    int samplePos_ = 0;

    uint32_t rng_ = 0x51F3A9D1u;
    float b0_ = 0.0f, b1_ = 0.0f, b2_ = 0.0f, b3_ = 0.0f, b4_ = 0.0f, b5_ = 0.0f, b6_ = 0.0f;
    // 1-pole HPF (~250 Hz) + LPF (~12 kHz or ~100 Hz for LFE)
    float hpAlpha_ = 0.968f, hpPrevX_ = 0.0f, hpPrevY_ = 0.0f;
    float lpAlpha_ = 0.60f, lpPrevY_ = 0.0f;
    bool curIsLfe_ = false;
};

}  // namespace spatial
