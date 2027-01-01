#pragma once

#include <array>
#include <memory>
#include <mutex>
#include <vector>

#include "dsp/adjustable_room_3oa.h"
#include "dsp/binaural_seam.h"
#include "dsp/custom_sofa_3oa.h"
#include "dsp/dev_direct14_renderer.h"
#include "dsp/discrete_pinna.h"
#include "dsp/eq_bank.h"
#include "dsp/lr4_crossover.h"
#include "dsp/obr_pool.h"
#include "dsp/personal_hearing.h"
#include "dsp/spatial_types.h"
#include "dsp/true_peak_limiter.h"
#include "dsp/upmixer_widestage_3oa.h"
#include "dsp/volume_leveler.h"
#include "dsp/workshop_engine.h"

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

    // UI/Control thread publishes a new parameter snapshot (wait-free, strictly noexcept & 0-alloc!).
    void publishParams(const SpatialParams& params) noexcept {
        lastPublishedParams_ = params;
        syncAdjustableRoomAsync(params);
        publishedAlgoLatencySamples_.store(computePublishedAlgoLatency(params), std::memory_order_release);
        paramsBuf_.write(params);
    }

    // Early non-blocking shutdown signal for background room-builder worker thread.
    void beginShutdown() noexcept { adjustableRoom_.beginShutdown(); }
    // Deterministic synchronization barrier for unit tests & offline bench.
    void waitForAdjustableRoomIdle() { adjustableRoom_.waitForIdle(); }
    const AdjustableRoom3OADecoder& adjustableRoom() const noexcept { return adjustableRoom_; }

    // Off-RT lazy allocation of Developer Mode Prototype (14ch D1 KU100 Direct + OBR PureTail).
    // 0 bytes RAM & 0 ms boot cost on production startup; thread-safe & idempotent per sample rate.
    bool prepareDevPrototype();
    bool isDevPrototypePrepared() const noexcept {
        return devDirect14Rt_.load(std::memory_order_acquire) != nullptr && obrPool_.isPureTailReady();
    }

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
    int sampleRate() const noexcept { return atomicSampleRate_.load(std::memory_order_acquire); }
    int currentAlgoLatencySamples() const noexcept;
    bool isSilenceAutoSleepingRt() const noexcept { return silenceAutoSleeping_.load(std::memory_order_relaxed); }
    void clearFeedbackTrip() noexcept { limiter_.clearFeedbackTrip(); meters_.feedbackTripped.store(0, std::memory_order_relaxed); }

    // Spatial Workshop UI-thread compile/publish & lock-free telemetry read
    WorkshopCompileResult compileAndPublishWorkshopScript(std::string_view rawInput) {
        auto res = workshop_.compileAndPublishScript(rawInput);
        if (res.ok) {
            workshopCompileEpoch_.fetch_add(1, std::memory_order_release);
            if (lastPublishedParams_.workshopEnabled) {
                syncAdjustableRoomAsync(lastPublishedParams_);
            }
            publishedAlgoLatencySamples_.store(computePublishedAlgoLatency(lastPublishedParams_),
                                               std::memory_order_release);
        }
        return res;
    }
    WorkshopTelemetrySnapshot readWorkshopTelemetryUi() noexcept {
        return workshop_.readTelemetryUi();
    }
    WorkshopEngine& workshopEngineMut() noexcept { return workshop_; }
    const WorkshopEngine& workshopEngine() const noexcept { return workshop_; }

    // v1.3/v1.5 Personal Hearing, Discrete 14ch Pinna, Custom 3OA SOFA MagLS & Radar Audition
    Discrete71Convolver& discreteConvolverMut() noexcept { return discreteConvolver_; }
    const Discrete71Convolver& discreteConvolver() const noexcept { return discreteConvolver_; }
    const CustomSofa3OADecoder& customSofa3OA() const noexcept { return customSofa3OA_; }
    bool isPinna3OACapable(int pinnaProfileId) const noexcept {
        if (pinnaProfileId == static_cast<int>(PinnaProfileId::ObrDefault)) return true;
        if (pinnaProfileId >= static_cast<int>(PinnaProfileId::Kemar) &&
            pinnaProfileId <= static_cast<int>(PinnaProfileId::Sonicom)) return true;
        if (pinnaProfileId == static_cast<int>(PinnaProfileId::CustomWav)) {
            return customSofa3OA_.supports3OA();
        }
        return false;
    }
    PinnaWavLoadResult loadCustomPinnaFromPath(const std::wstring& widePath);
    PinnaWavLoadResult loadCustomPinnaFromMemory(const uint8_t* bytes, size_t size, const std::string& label);
    void clearCustomPinna();
    HearingTestGenerator& hearingTestMut() noexcept { return hearingTestGen_; }
    const HearingTestGenerator& hearingTest() const noexcept { return hearingTestGen_; }
    RadarAuditionGenerator& radarAuditionMut() noexcept { return radarAudition_; }

private:
    struct BiquadLpf {
        double b0 = 1.0, b1 = 0.0, b2 = 0.0, a1 = 0.0, a2 = 0.0;
        double z1 = 0.0, z2 = 0.0;

        void prepare(double sampleRate, double cutoffHz) noexcept {
            constexpr double kPi = 3.14159265358979323846;
            const double fc = std::clamp(cutoffHz, 20.0, sampleRate * 0.45);
            const double k = std::tan(kPi * fc / sampleRate);
            const double k2 = k * k;
            const double sqrt2K = 1.41421356237309504880 * k;
            const double norm = 1.0 / (1.0 + sqrt2K + k2);
            b0 = k2 * norm;
            b1 = 2.0 * b0;
            b2 = b0;
            a1 = 2.0 * (k2 - 1.0) * norm;
            a2 = (1.0 - sqrt2K + k2) * norm;
            reset();
        }
        void reset() noexcept { z1 = z2 = 0.0; }
        bool isZero() const noexcept { return (z1 == 0.0 && z2 == 0.0); }
        inline float tick(float x) noexcept {
            if (x == 0.0f && z1 == 0.0 && z2 == 0.0) return 0.0f;
            const double in = static_cast<double>(x);
            const double y = b0 * in + z1;
            z1 = b1 * in - a1 * y + z2;
            z2 = b2 * in - a2 * y;
            return static_cast<float>(y);
        }
    };

    enum class SpatialBypassState : int {
        Active = 0,          // spatialEnabled==true, spatialWetMix_==1.0f (0.000e+00 bit-exact!)
        FadingToDirect = 1,  // spatialEnabled==false, 10 ms crossfade wet -> zero-latency dry
        DirectSleep = 2,     // spatialEnabled==false, spatializers skipped (0% spatial CPU, 2.0 ms algo latency)
        WarmingToActive = 3, // spatialEnabled==true, priming spatializers while outputting 100% continuous dry
        FadingToActive = 4   // spatialEnabled==true, 10 ms crossfade zero-latency dry -> warm wet
    };

    enum class RoomHandoffMode : int {
        None = 0,
        ObrToAdj = 1, // Outgoing: obrPool_ (handoffObrProfile_), Incoming: adjustableRoom_
        AdjToObr = 2, // Outgoing: adjustableRoom_, Incoming: obrPool_ (p.roomProfile)
        ObrToObr = 3, // Outgoing: obrPool_ (handoffObrProfile_), Incoming: obrPool_ (p.roomProfile)
        ObrToDev = 4, // Outgoing: obrPool_ (handoffObrProfile_), Incoming: DevDirect14 + PureTail
        DevToObr = 5  // Outgoing: DevDirect14 + PureTail, Incoming: obrPool_ (p.roomProfile)
    };

    void updateInputDetector(const float* const* inCh, int numInCh, const SpatialParams& p) noexcept;
    void writeDryDelay(const float* inL, const float* inR,
                       float* delL, float* delR, int delaySamples) noexcept;
    void writeHtDryDelay(int numCh, int delaySamples) noexcept;
    void applyUnifiedEq(float* const* chBufs, int numCh, const SpatialParams& p,
                        bool homeTheaterOut, bool spatialActiveForHpCal) noexcept;
    void applyFlavorEq(float* const* chBufs, int numCh, const SpatialParams& p) noexcept;
    template <typename UpdateFn>
    void runDualBankEq(EqBank eqPair[2], int& activeBank, float& wetMix, int& swapFade,
                       bool& lastEffectiveOn, uint32_t& lastEpoch, uint32_t curEpoch,
                       bool effectiveOn, float* const* chBufs, int eqCh, UpdateFn&& updateFn) noexcept;
    void injectRadarAudition3OA(int audCh, float* const* shDst, bool clearBeforeAdd, float* radar16) noexcept;
    void addRadarAuditionLfe(float* wetL, float* wetR, float* radar16) noexcept;
    void mixBlockConstantStereoLowBass(float gRoom, float* wetL, float* wetR) const noexcept;
    void publishBlockMetersAndLatency(float pkInL, float pkInR, float* const* outCh, int nOut,
                                      int reportedLat, bool monoGuard, bool zeroEqPreampMeters,
                                      bool zeroPersonalMeter, const float* radar16OrNull) noexcept;
    void applyUnifiedPostEqPreamp(float* const* chBufs, int numCh, const SpatialParams& p,
                                  bool homeTheaterOut, HearingTestRouteState htRoute,
                                  bool spatialActiveForHpCal) noexcept;
    int computePublishedAlgoLatency(const SpatialParams& p) const noexcept;
    int computeWakeupWarmupSamples(const SpatialParams& p, bool homeTheaterOut,
                                   bool workshopActive, bool useAdjustableRoom,
                                   int upmixLatency, int obrPeak, int activeLfDelay,
                                   bool workshopScriptChanged) const noexcept;
    void clearDirtySpatializersRt() noexcept;
    void cancelRoomHandoffRt(bool useAdjustableRoomNow, bool useDevDirect14Now = false) noexcept;
    void decodeOutgoingRoomHandoffRt(bool hasDir, DevDirect14Renderer* dev14, const SpatialParams& p) noexcept;
    void blendRoomHandoffRt(float curRoomTrimDb, double curExtraTrimGain = 1.0) noexcept;
    void renderDevDirect14WithTailRt(DevDirect14Renderer* dev14, const SpatialParams& p,
                                     float* dstL, float* dstR, bool updateTailTargets) noexcept;
    const UnifiedAngleCal& computeObrAngleCalRt(const SpatialParams& p,
                                                const DevProtoEligibility& devElig,
                                                bool useDevDirect14,
                                                bool useObrFlat,
                                                bool is71Mode) const noexcept;
    double computeDevAutoEqTrimGain(const SpatialParams& p,
                                    const DevProtoEligibility& devElig,
                                    bool blockUsedDevUpmix,
                                    bool useDevDirect14,
                                    bool useObrFlat,
                                    const DevDirect14Renderer* dev14,
                                    const DevDirect14Metrics& dev14Metrics,
                                    const UnifiedAngleCal& obrAngleCal) const noexcept;
    void resetPostChainForTargetSwitch() noexcept;
    static void downmixSurroundBS775(const float* const* ch, int numCh,
                                     float* outL, float* outR, int numSamples) noexcept;

    void syncAdjustableRoomAsync(const SpatialParams& params) noexcept {
        if (params.outputTarget != OutputTarget::Headphones) {
            adjustableRoom_.markNativeOrBypassed();
            return;
        }
        const int earId = std::clamp(params.pinnaProfileId, 0, static_cast<int>(PinnaProfileId::Count) - 1);
        const bool pinna3OA = isPinna3OACapable(earId);
        const uint32_t earEpoch = (earId == static_cast<int>(PinnaProfileId::CustomWav))
            ? customDryEarEpoch_.load(std::memory_order_acquire) : 0u;
        if (params.workshopEnabled) {
            VirtualRoom wsVr = VirtualRoom::ListeningRoom;
            RoomProfile wsProf = RoomProfile::Ambient;
            float wsDistM = 1.5f;
            workshop_.desiredRoomSpec(wsVr, wsProf, wsDistM);
            const int wsEar = pinna3OA ? earId : 0;
            if (wsEar != 0 || !isNativeObrRoomPath(wsVr, wsProf, wsDistM)) {
                adjustableRoom_.requestBuildAsync(wsVr, wsProf, wsDistM, wsEar, earEpoch,
                                                  params.pinnaDecayPct, params.pinnaEarlyRefEnabled);
            } else {
                adjustableRoom_.markNativeOrBypassed();
            }
        } else if (earId == 0) {
            adjustableRoom_.requestBuildAsync(params.virtualRoom, params.roomProfile, params.listeningDistanceM,
                                              0, 0u, 1.0f, false);
        } else if (pinna3OA) {
            adjustableRoom_.requestBuildAsync(params.virtualRoom, params.roomProfile, params.listeningDistanceM,
                                              earId, earEpoch, params.pinnaDecayPct, params.pinnaEarlyRefEnabled);
        } else {
            adjustableRoom_.markNativeOrBypassed();
        }
    }

    int sampleRate_ = 48000;
    std::atomic<int> atomicSampleRate_{48000};
    TripleBuffer<SpatialParams> paramsBuf_;
    SpatialParams lastPublishedParams_{};
    SpatialParams activeParams_{};
    SpatialMeters meters_{};

    // Pre-allocated engines (switching latency mode / engine / room = 0 heap allocs!)
    Obr3OAPool obrPool_;
    AdjustableRoom3OADecoder adjustableRoom_;
    std::mutex devProtoPrepMutex_;
    std::unique_ptr<DevDirect14Renderer> devDirect14Owner_;
    std::atomic<DevDirect14Renderer*> devDirect14Rt_{ nullptr };
    bool devProtoPreparedEver_ = false;
    WideStage3OAUpmixer upmixers_[3]; // 0=VideoLowLatency, 1=MusicBalanced, 2=MusicHighRes
    LR4Crossover lr4_;
    EqBank eq_;
    EqBank hpCalEq_[2];               // Dual-bank post-binaural 2ch Headphone Calibration EQ (10 ms clickless swap!)
    EqBank flavorEq_[2];              // Dual-bank Scene Flavor / Manual Pro-Q EQ (orthogonal to hpCalEq_!)
    PersonalHearingEq personalHearing_; // Stereo-linked 6-band L/R independent ear calibration EQ (Headphones only)
    HearingTestGenerator hearingTestGen_; // Lock-free 240 ms lease-guarded audiometry stimulus generator
    Discrete71Convolver discreteConvolver_; // Heap-backed 4-slot wait-free 14ch OLS PFFFT convolver
    CustomSofa3OADecoder customSofa3OA_;    // Stateless offline .sofa -> Dry 3OA MagLS compiler (fed into AdjustableRoom3OADecoder)
    RadarAuditionGenerator radarAudition_;  // Lock-free 0.50 s radar virtual speaker click-to-audition
    VolumeLeveler leveler_;
    TruePeakSafetyLimiter limiter_;
    BiquadLpf lfeLpf_;                // Zero-alloc 2nd-order Butterworth 120 Hz LPF for native dry LFE
    WorkshopEngine workshop_;         // Independent opt-in Spatial Workshop engine (0 CPU when OFF)

#ifdef SPATIALSTAGE_INTERNAL_AB_BENCH
    EaryRefUpmixer earyRef_;
#endif

    // Static mode calibration table [EngineMode][RoomProfile] in dB
    // Empirically calibrated across 7 real stereo music masters to exact 0.00 dB equal-LUFS vs Dry
    // (3-room parity locked so switching rooms or A/B Bypass produces ZERO loudness jump):
    float modeTrimDb_[4][3] = {
        // Ambient, Direct, Reverberant (locked to 0.00 dB mean vs Dry across 7 real stereo masters + exact 3-room match!)
        {  1.19f,  1.13f,  0.02f }, // 0: WideStage3OA FP12 (Gram-Schmidt/Wiener unilateral + quadratic peel + 58/90/135 + <80Hz c=0.15)
        {  0.00f,  0.02f, -2.08f }, // 1: VirtualStereo20 (exact real-music Dry 0.0 dB match!)
        { -3.27f, -3.17f, -4.76f }, // 2: EaryRef (100% faithful Eary 7.1 -> OBR, exact 0.0 dB real-music match!)
        {  1.27f,  1.22f,  0.09f }, // 3: WideStage71OBR FP12 (7.1 VBAP + Gram-Schmidt/Wiener unilateral + <80Hz c=0.15)
    };
    float nativeRoomCalDb_[3] = { 1.62f, 1.64f, -0.46f };

    // Sticky 2.0 vs 5.1/7.1 detector state
    bool detectedNativeSurround_ = false;
    bool detectedIs51_ = false;
    bool seen71SideCh_ = false;
    int surroundActiveBlocks_ = 0;
    int surroundSilentBlocks_ = 0;

    // Crossfade & glitch-free transition state
    float spatialWetMix_ = 1.0f;       // Smoothly ramps 0 <-> 1 over 10 ms on Win+Alt+V
    SpatialBypassState spatialState_ = SpatialBypassState::Active;
    bool spatialStateInited_ = false;
    int spatialWarmupRem_ = 0;
    int assumedWorkshopStft_ = 0;
    bool workshopWakeupPendingReconcile_ = false;
    bool nativeGainsInited_ = true;    // true on cold Active startup (0.000e+00 parity), false on wakeup from DirectSleep
    int transitionFadeSamples_ = 0;    // Clean 10 ms bloom after topology reset
    int transitionFadeTotal_ = 480;
    int topoDecayTotal_ = 240;         // 5 ms C1 raised-cosine release from last output (eliminates 1-sample cliff!)
    int topoDecayRem_ = 0;
    int topoWarmupRem_ = 0;            // Cold spatializer warmup hold before fade-in starts (eliminates post-hole step!)
    bool topoUseCosineFade_ = false;   // true on live switches (C1 cosine), false on cold Block-0 startup (legacy 0-ULP parity!)
    bool hasProcessedActiveBlock_ = false;
    float topoDecayL_ = 0.0f;
    float topoDecayR_ = 0.0f;
    float lastHpOutL_ = 0.0f;
    float lastHpOutR_ = 0.0f;
    std::array<float, kMaxCh> topoDecayHt_{};
    std::array<float, kMaxCh> lastHtOut_{};

    // Tier-1 seamless dual-renderer handoff (OBR <-> AdjustableRoom, OBR A <-> OBR B, OBR <-> DevDirect14)
    RoomHandoffMode roomHandoffMode_ = RoomHandoffMode::None;
    RoomProfile handoffObrProfile_ = RoomProfile::Ambient;
    bool handoffObrWasFlat_ = false;
    int handoffWarmupBlocks_ = 0;
    int handoffFadePos_ = 0;
    int handoffFadeTotal_ = 480;
    float handoffOldTrimGain_ = 1.0f;
    bool handoffHadDirect_ = false;
    int handoffOldBassDelay_ = 0;
    float handoffOldBassMidG_ = 0.82f;
    float handoffOldBassSideG_ = 0.57f;
    bool handoffOldBassActive_ = false;

    // Tray-idle Silence Auto-Sleep state (0.000e+00 bit-exact wakeup parity, zero RT allocs)
    int spatialSilentBlocks_ = 0;
    bool lastWetExactZero_ = true;
    uint64_t lastSpatialParamHash_ = 0;
    bool spatialParamHashInited_ = false;
    std::atomic<bool> silenceAutoSleeping_{ false };

    // Per-module dirty flags (eliminates double-resets & multi-MB 192 kHz RT memset spikes!)
    uint8_t dirtyObrMask_ = 0;         // bit 0=Ambient, 1=Direct, 2=Reverberant
    uint8_t dirtyUpmixerMask_ = 0;     // bit 0=VideoLowLatency, 1=MusicBalanced, 2=MusicHighRes
    bool dirtyAdjustableRoom_ = false;
    bool dirtyDevDirect_ = false;
    bool dirtyPureTail_ = false;
    bool dirtyObrFlat_ = false;
    bool dirtyDiscrete_ = false;
    bool dirtyWorkshop_ = false;
    bool dirtyLr4_ = false;
    bool dirtyLfe_ = false;
    bool dirtyEary_ = false;
    bool dirtyDryRing_ = false;
    bool dirtyHtDryRing_ = false;

    // Single-writer lock-free latency & workshop compile epoch atomics (zero UI<->RT data races!)
    std::atomic<int> rtAlgoLatencySamples_{0};
    std::atomic<int> publishedAlgoLatencySamples_{0};
    std::atomic<bool> rtLatencyValid_{false};
    std::atomic<uint32_t> workshopCompileEpoch_{0};
    std::atomic<uint32_t> customDryEarEpoch_{0};
    uint32_t lastRtWorkshopEpoch_ = 0;
    EngineMode lastEngineMode_ = EngineMode::WideStage3OA;
    RoomProfile lastRoomProfile_ = RoomProfile::Ambient;
    LatencyMode lastLatencyMode_ = LatencyMode::MusicBalanced;
    OutputTarget lastOutputTarget_ = OutputTarget::Headphones;
    bool lastNativeSurround_ = false;
    bool lastDetectedIs51_ = false;
    bool lastNativeLfeDryBypass_ = true;
    bool lastHpCalEffectiveOn_ = false;
    int hpCalActiveBank_ = 0;
    float hpCalWetMix_ = 0.0f;         // Smoothly ramps 0 <-> 1 over 10 ms (0.0 = bit-exact zero-cost bypass)
    int hpCalSwapFade_ = 0;            // 10 ms bank A -> bank B crossfade on live headphone/guardrail switch
    uint32_t lastHpCalProfileEpoch_ = 0;
    bool lastFlavorEffectiveOn_ = false;
    int flavorActiveBank_ = 0;
    float flavorWetMix_ = 0.0f;
    int flavorSwapFade_ = 0;
    uint32_t lastFlavorProfileEpoch_ = 0;

    // Unified single-pass post-EQ preamp smoother (10 ms linear dB ramp, 0 RT allocs, zero crossfade double-preamp!)
    float unifiedPreampDb_ = 0.0f;
    float unifiedPreampStartDb_ = 0.0f;
    float unifiedPreampTargetDb_ = 0.0f;
    float unifiedPreampGain_ = 1.0f;
    int unifiedPreampRampRem_ = 0;
    uint64_t unifiedPreampHash_ = 0;
    bool unifiedPreampHashValid_ = false;
    float cachedUnifiedAutoDb_ = 0.0f;
    float cachedUnifiedTotalDb_ = 0.0f;
    bool lastUseDiscretePinna_ = false;
    bool lastUseAdjustableRoom_ = false;
    bool lastUseDevDirect14_ = false;
    bool lastUseObrFlat_ = false;
    bool lastWorkshopActive_ = false;
    RoomProfile lastWorkshopRoom_ = RoomProfile::Ambient;
    int directDrainBlocks_ = 0;
    int nativeDirectDrainBlocks_ = 0;

    // Sample-rate-invariant 10 ms smoothing for native 5.1/7.1 controls
    float paramSmoothAlpha_ = 0.00208f;
    float smoothLfeGain_ = 1.0f;
    float smoothSurroundGain_ = 1.0f;
    float smoothNativeVocalBoost_ = 1.0f;
    int lfeLpfGdSamples_ = 106;
    static constexpr int kLfeDelayMax = 4096;
    std::vector<float> lfeDelayRing_;
    int lfeDelayWrite_ = 0;
    float nativeCenterSH_[16] = {};
    std::array<float, kBlockSize> audBuf_{};

    // Pre-allocated RT scratch buffers (ZERO heap allocations in processBlock!)
    float smoothBassMidG_ = 0.82f;
    float smoothBassSideG_ = 0.57f;
    bool bassGainInited_ = false;
    // Developer Mode Prototype 3-PureTail clickless 10 ms raised-cosine switcher (0 RT filter CPU, 0 RT allocs!)
    int activeTailIdx_ = -1;       // -1=None, 0=ObrBright, 1=ObrNatural, 2=StudioPhysical
    int prevTailIdx_ = -1;         // Outgoing tail during 10 ms raised-cosine crossfade
    int tailFadeRem_ = 0;          // Remaining crossfade samples
    int tailFadeTotal_ = 480;      // 10 ms @ sampleRate_
    bool devTailInited_ = false;
    double smoothDevAutoEqTrimG_ = 1.0;
    bool devAutoEqTrimInited_ = false;
    mutable uint64_t cachedDevAutoEqHash_ = 0;
    mutable bool cachedDevAutoEqValid_ = false;
    mutable double cachedDevAutoEqGain_ = 1.0;
    mutable bool cachedObrAngleCalValid_ = false;
    mutable uint64_t cachedObrAngleCalHash_ = 0;
    mutable UnifiedAngleCal cachedObrAngleCal_{};
    std::array<std::array<float, kBlockSize>, 7> devStreams7_{};
    std::array<float*, 7> devStreams7Ptrs_{};
    std::array<float, kBlockSize> devTailL_{};
    std::array<float, kBlockSize> devTailR_{};
    std::array<float, kBlockSize> devTailAltL_{};
    std::array<float, kBlockSize> devTailAltR_{};
    std::array<float, kBlockSize> loDelOldL_{};
    std::array<float, kBlockSize> loDelOldR_{};
    std::array<std::array<float, kBlockSize>, kMaxCh> workIn_{};
    std::array<float*, kMaxCh> workInPtrs_{};
    std::array<float, kBlockSize> rawInPeak_{};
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
    std::array<float, kBlockSize> altWetL_{};
    std::array<float, kBlockSize> altWetR_{};
    std::array<float, kBlockSize> wsNearL_{};
    std::array<float, kBlockSize> wsNearR_{};
    std::array<float, kBlockSize> lvlSideL_{};
    std::array<float, kBlockSize> lvlSideR_{};
    std::array<std::array<float, kBlockSize>, kMaxCh> hpCalWork_{};
    std::array<std::array<float, kBlockSize>, kMaxCh> hpCalAlt_{};
    std::array<float*, kMaxCh> hpCalWorkPtrs_{};
    std::array<float*, kMaxCh> hpCalAltPtrs_{};

    std::array<std::array<float, kBlockSize>, 16> shAmb_{};
    std::array<std::array<float, kBlockSize>, 16> shDir_{};
    std::array<std::array<float, kBlockSize>, 16> handoffSh_{};
    std::array<float*, 16> shAmbPtrs_{};
    std::array<float*, 16> shDirPtrs_{};
    std::array<float*, 16> handoffShPtrs_{};
    std::array<std::array<float, kBlockSize>, 8> earyWin8_{};
    std::array<float*, 8> earyWin8Ptrs_{};

    // Delay-matched dry ring buffer for clickless/echoless A/B Bypass crossfade
    static constexpr int kDryDelayMax = 16384;
    static constexpr int kHtDryDelayMax = 16384;
    std::vector<float> dryRingL_;
    std::vector<float> dryRingR_;
    int dryRingWrite_ = 0;
    std::array<std::vector<float>, kMaxCh> htDryRing_{};
    std::array<std::array<float, kBlockSize>, kMaxCh> htDelayedDry_{};
    std::array<float, kBlockSize> wsHtLfe_{};
    int htDryRingWrite_ = 0;

    // Smoothed RMS meter states
    float inRmsAcc_ = 0.0f;
    float outRmsAcc_ = 0.0f;
};

}  // namespace spatial
