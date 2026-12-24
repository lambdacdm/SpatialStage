#pragma once

#include <array>
#include <vector>

#include "dsp/eq_bank.h"
#include "dsp/lr4_crossover.h"
#include "dsp/obr_pool.h"
#include "dsp/spatial_types.h"
#include "dsp/true_peak_limiter.h"
#include "dsp/upmixer_widestage_3oa.h"
#include "dsp/volume_leveler.h"

#ifdef SPATIALSTAGE_INTERNAL_AB_BENCH
#include "dsp/upmixer_eary_ref.h"
#endif

namespace spatial {

// Complete Lock-Free, Zero-RT-Allocation Spatial Audio DSP Engine.
// Fixed internal block size = 256 samples (optimal for OBR PFFFT + STFT hops).
class SpatialEngine {
public:
    static constexpr int kBlockSize = 256;
    static constexpr int kMaxCh = 8;

    bool prepare(int sampleRate = 48000);
    void reset() noexcept;

    // Call once on the RT audio thread entry to prevent x86 subnormal CPU spikes.
    static void enableAudioThreadFtzDaz() noexcept;

    // UI/Control thread publishes a new parameter snapshot (wait-free).
    void publishParams(const SpatialParams& params) noexcept { paramsBuf_.write(params); }

    // Set calibrated static makeup gains (dB) measured by calibrate_modes.exe.
    void setModeCalibrationDb(EngineMode mode, RoomProfile room, float gainDb) noexcept;
    float getModeCalibrationDb(EngineMode mode, RoomProfile room) const noexcept;

    // RT audio thread processes exactly `kBlockSize` frames.
    // `inCh[0..numInCh-1]` (2, 6, or 8 planar channels) -> `outCh[0..numOutCh-1]` (2 for Headphones).
    // Strictly ZERO heap allocations, ZERO mutexes!
    void processBlock(const float* const* inCh, int numInCh,
                      float* const* outCh, int numOutCh) noexcept;

    // Convenience stereo helper for tests / offline WAV rendering.
    void processStereoBlock(const float* inL, const float* inR,
                            float* outL, float* outR) noexcept;

    const SpatialMeters& meters() const noexcept { return meters_; }
    SpatialMeters& metersMut() noexcept { return meters_; }
    int sampleRate() const noexcept { return sampleRate_; }
    int currentAlgoLatencySamples() const noexcept;
    void clearFeedbackTrip() noexcept { limiter_.clearFeedbackTrip(); meters_.feedbackTripped.store(0, std::memory_order_relaxed); }

private:
    void updateInputDetector(const float* const* inCh, int numInCh, const SpatialParams& p) noexcept;
    void writeDryDelay(const float* inL, const float* inR,
                       float* delL, float* delR, int delaySamples) noexcept;

    int sampleRate_ = 48000;
    TripleBuffer<SpatialParams> paramsBuf_;
    SpatialParams activeParams_{};
    SpatialMeters meters_{};

    // Pre-allocated engines (switching latency mode / engine / room = 0 heap allocs!)
    Obr3OAPool obrPool_;
    WideStage3OAUpmixer upmixers_[3]; // 0=VideoLowLatency, 1=MusicBalanced, 2=MusicHighRes
    LR4Crossover lr4_;
    EqBank eq_;
    VolumeLeveler leveler_;
    TruePeakSafetyLimiter limiter_;

#ifdef SPATIALSTAGE_INTERNAL_AB_BENCH
    EaryRefUpmixer earyRef_;
#endif

    // Static mode calibration table [EngineMode][RoomProfile] in dB
    // Empirically calibrated across multi-genre music spectrum + real pop A/B parity:
    //   - VirtualStereo20 (±30 deg): exact real-music Dry + 0.00 dB (ZERO volume jump vs bypass!)
    //   - 360-deg surround modes (WideStage3OA, WideStage71OBR, EaryRef, Native 7.1): Dry + 1.2 dB
    //     binaural externalization match so switching surround ON/OFF or between engines stays level-matched.
    float modeTrimDb_[4][3] = {
        // Ambient, Direct, Reverberant (locked to 0.0 dB mean vs Dry across 7 real stereo masters + exact 3-room match!)
        {  0.48f,  0.62f, -1.11f }, // 0: WideStage3OA Pure-FP11 Löwdin Orthogonal Full-Arc (+ Gram stretch eq + auto W_DF)
        {  0.00f,  0.02f, -2.08f }, // 1: VirtualStereo20 (exact real-music Dry 0.0 dB match!)
        { -3.27f, -3.17f, -4.76f }, // 2: EaryRef (100% faithful Eary 7.1 -> OBR, exact 0.0 dB real-music match!)
        {  0.50f,  0.63f, -1.10f }, // 3: WideStage71OBR Pure-FP11 Löwdin Orthogonal Full-Arc (7-stream -> 7.1 -> OBR)
    };
    float nativeSurroundTrimDb_[3] = { 1.62f, 1.64f, -0.46f };

    // Sticky 2.0 vs 5.1/7.1 detector state
    bool detectedNativeSurround_ = false;
    bool detectedIs51_ = false;
    int surroundActiveBlocks_ = 0;
    int surroundSilentBlocks_ = 0;

    // Crossfade & glitch-free transition state
    float spatialWetMix_ = 1.0f;       // Smoothly ramps 0 <-> 1 over 10 ms on Win+Alt+V
    int transitionFadeSamples_ = 0;    // Clean 10 ms fade-in after mode/latency switch
    int transitionFadeTotal_ = 480;
    EngineMode lastEngineMode_ = EngineMode::WideStage3OA;
    RoomProfile lastRoomProfile_ = RoomProfile::Ambient;
    LatencyMode lastLatencyMode_ = LatencyMode::MusicBalanced;
    OutputTarget lastOutputTarget_ = OutputTarget::Headphones;
    bool lastNativeSurround_ = false;
    int directDrainBlocks_ = 0;

    // Pre-allocated RT scratch buffers (ZERO heap allocations in processBlock!)
    float curSubBloomK_ = -1.0f;
    float subBloomSH_[16] = {};
    std::array<std::array<float, kBlockSize>, kMaxCh> workIn_{};
    std::array<float*, kMaxCh> workInPtrs_{};
    std::array<float, kBlockSize> preObrDryL_{};
    std::array<float, kBlockSize> preObrDryR_{};
    std::array<float, kBlockSize> delayedDryL_{};
    std::array<float, kBlockSize> delayedDryR_{};
    std::array<float, kBlockSize> hiL_{};
    std::array<float, kBlockSize> hiR_{};
    std::array<float, kBlockSize> loDelL_{};
    std::array<float, kBlockSize> loDelR_{};
    std::array<float, kBlockSize> wetL_{};
    std::array<float, kBlockSize> wetR_{};

    std::array<std::array<float, kBlockSize>, 16> shAmb_{};
    std::array<std::array<float, kBlockSize>, 16> shDir_{};
    std::array<float*, 16> shAmbPtrs_{};
    std::array<float*, 16> shDirPtrs_{};
    std::array<std::array<float, kBlockSize>, 8> earyWin8_{};
    std::array<float*, 8> earyWin8Ptrs_{};

    // Delay-matched dry ring buffer for clickless/echoless A/B Bypass crossfade
    static constexpr int kDryDelayMax = 16384;
    std::vector<float> dryRingL_;
    std::vector<float> dryRingR_;
    int dryRingWrite_ = 0;

    // Smoothed RMS meter states
    float inRmsAcc_ = 0.0f;
    float outRmsAcc_ = 0.0f;
};

}  // namespace spatial
