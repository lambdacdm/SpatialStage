#pragma once

#include <array>
#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string_view>
#include <vector>

#include "dsp/fft_wrapper.h"
#include "dsp/lr4_crossover.h"
#include "dsp/obr_pool.h"
#include "dsp/spatial_types.h"
#include "dsp/workshop_sandbox.h"
#include "dsp/workshop_types.h"

namespace spatial {

// Completely independent, zero-RT-allocation Spatial Workshop DSP + Lua Engine.
// Never modifies WideStage3OAUpmixer or Obr3OAPool; consumes stereo input and produces
// 16-channel 3OA (shAmb + shDir) + optional phase-aligned <80 Hz stereo bass bypass + 32-sector radar.
class WorkshopEngine {
public:
    static constexpr int kBlockSize = 256;
    static constexpr int kNumSH     = 16;
    static constexpr int kMaxVoices = 24; // 12 active + up to 12 1-block fade-out tails

    WorkshopEngine() = default;
    ~WorkshopEngine();

    WorkshopEngine(const WorkshopEngine&) = delete;
    WorkshopEngine& operator=(const WorkshopEngine&) = delete;

    void prepare(int sampleRate, const Obr3OAPool& obrPool);

    // Clears audio/filter/delay/STFT/crossfade DSP states ONLY — preserves compiled Lua VM slot!
    // O(1) ring clear (zero RT memset stall); safe to call on headphone hot-plug or 2.0 <-> 7.1 flips.
    void resetDspStateOnly(bool nativeSurround = false) noexcept;

    // UI/Control thread compiles a Lua script into a free VM slot (4-block dry-run + pristine rebuild)
    // and publishes atomically to the RT thread. Never blocks RT, never disturbs active script on error.
    WorkshopCompileResult compileAndPublishScript(std::string_view rawInput);

    // RT audio thread entry: executes active Lua slot (<= 1500 instructions), renders 3D objects into
    // 16-ch 3OA shAmb + shDir, and reports effective room profile, bass bypass flag, room trim dB, and radar.
    // Strictly ZERO OS heap allocations and ZERO mutexes!
    struct BlockOutputInfo {
        RoomProfile activeRoom = RoomProfile::Ambient;
        VirtualRoom virtualRoom = VirtualRoom::ListeningRoom;
        float roomDistanceM = 1.5f;
        bool useBassBypass = true;
        bool hasDirectSignal = false;
        bool hasNearSignal = false;
        float roomTrimDb = 0.0f;
        float dirGainMatch = 1.0f;
        int activeStftLatency = 0;
    };

    // Wait-free compiled room spec (safe from UI & RT threads, 0 locks, 0 allocs)
    void desiredRoomSpec(VirtualRoom& outVr, RoomProfile& outProf, float& outDistM) const noexcept {
        const uint32_t packed = compiledRoomSpec_.load(std::memory_order_acquire);
        outVr = static_cast<VirtualRoom>(packed & 3u);
        outProf = static_cast<RoomProfile>((packed >> 2) & 3u);
        outDistM = static_cast<float>((packed >> 4) & 4095u) * 0.01f;
    }

    void processBlock(const float* inL, const float* inR,
                      const std::array<float, kMaxWorkshopParams>& paramVals,
                      RoomProfile fallbackRoom,
                      float* const* outShAmb,
                      float* const* outShDir,
                      float* outLoDelL,
                      float* outLoDelR,
                      float* outRadar32,
                      BlockOutputInfo& outInfo,
                      const Obr3OAPool& obrPool,
                      bool includeObrBassDelay = true,
                      const std::array<float, kMaxWorkshopObjects>* orbAzOffsetDeg = nullptr,
                      const std::array<float, kMaxWorkshopObjects>* orbElOffsetDeg = nullptr,
                      const std::array<float, kMaxWorkshopObjects>* orbGainMul = nullptr,
                      const float* const* nativeCh = nullptr,
                      int nativeChCount = 0,
                      bool nativeIs51 = false,
                      float* outHtLfe = nullptr,
                      int overrideBassDelaySamples = -1,
                      float overrideDirGainMatch = -1.0f,
                      float* outNearL = nullptr,
                      float* outNearR = nullptr,
                      int obrPeakDelaySamples = -1) noexcept;

    // Current algorithmic STFT latency of the active workshop script (0 if pure time-domain stems or native 7.1 Play-B).
    int currentLatencySamples(bool nativeSurround = false) const noexcept {
        const bool u = nativeSurround
            ? activeUsesStftSurround_.load(std::memory_order_relaxed)
            : activeUsesStftStereo_.load(std::memory_order_relaxed);
        return u ? stftLatency_ : 0;
    }

    // Lock-free telemetry snapshot for UI 3D Orbital Sound Dome & 4-band pulse meters.
    WorkshopTelemetrySnapshot readTelemetryUi() noexcept { return telemetryBuf_.read(); }

    // Diagnostic stats for deterministic unit tests (RT alloc & GC endurance gates)
    bool isRtAllocated() const noexcept { return rtReady_.load(std::memory_order_acquire); }
    bool hasActiveSlot() const noexcept { return slots_ && rtSlot_ >= 0; }
    size_t activeSlotLiveBytes() const noexcept {
        return (slots_ && rtSlot_ >= 0) ? (*slots_)[static_cast<size_t>(rtSlot_)].pool.liveBytes() : 0;
    }
    size_t activeSlotBaselineBytes() const noexcept {
        return (slots_ && rtSlot_ >= 0) ? (*slots_)[static_cast<size_t>(rtSlot_)].baselineBytes : 0;
    }
    uint32_t activeSlotOomCount() const noexcept {
        return (slots_ && rtSlot_ >= 0) ? (*slots_)[static_cast<size_t>(rtSlot_)].pool.oomCount() : 0;
    }
    uint64_t activeSlotAllocCalls() const noexcept {
        return (slots_ && rtSlot_ >= 0) ? (*slots_)[static_cast<size_t>(rtSlot_)].pool.allocCalls() : 0;
    }
    float debugBeatBpm() const noexcept  { return (rtReady_.load(std::memory_order_acquire) && meterDet_.beatLocked) ? meterDet_.curBpm : 0.0f; }
    float debugBeatConf() const noexcept { return (rtReady_.load(std::memory_order_acquire) && meterDet_.beatLocked) ? meterDet_.beatConf : 0.0f; }

private:
    struct TptOnePole {
        float s = 0.0f;
        void reset() noexcept { s = 0.0f; }
        inline void tick(float x, float G, float& lp, float& hp) noexcept {
            const float v = (x - s) * G;
            lp = v + s;
            s  = lp + v;
            hp = x - lp;
        }
    };

    struct Voice {
        bool active = false;
        bool fadingOut = false;
        WorkshopSource source = WorkshopSource::L;
        int32_t optId = 0;
        int slotIdx = -1;

        float curDelaySamples = 0.0f;
        float tgtDelaySamples = 0.0f;
        float curLpfG = 1.0f;
        float curHpfG = 0.0f;
        bool  useLpf = false;
        bool  useHpf = false;
        TptOnePole lpf{};
        TptOnePole hpf{};

        float curDiffCos = 0.70710678f;
        float curDiffSin = 0.70710678f;

        float curShAmb[kNumSH] = {};
        float tgtShAmb[kNumSH] = {};
        float curShDir[kNumSH] = {};
        float tgtShDir[kNumSH] = {};
        float curLfeGain = 0.0f;
        float tgtLfeGain = 0.0f;

        // Workshop-only Near-Field Ear-Proximity Bypass (3-5cm ASMR, 0-alloc, bypassed when near==0)
        float curNearL = 0.0f;
        float tgtNearL = 0.0f;
        float curNearR = 0.0f;
        float tgtNearR = 0.0f;
        float curNearShadowG = 1.0f;
        float curNearItdSamp = 0.0f;
        float tgtNearItdSamp = 0.0f;
        bool  nearLeftCloser = true;
        TptOnePole nearShadowLpf{};
        TptOnePole nearProxLp{};
        std::array<float, 256> nearItdRing{};
        int nearItdWrite = 0;

        void reset() noexcept {
            active = false;
            fadingOut = false;
            slotIdx = -1;
            optId = 0;
            curDelaySamples = tgtDelaySamples = 0.0f;
            curLpfG = 1.0f;
            curHpfG = 0.0f;
            useLpf = useHpf = false;
            lpf.reset();
            hpf.reset();
            curDiffCos = curDiffSin = 0.70710678f;
            curLfeGain = tgtLfeGain = 0.0f;
            curNearL = tgtNearL = 0.0f;
            curNearR = tgtNearR = 0.0f;
            curNearShadowG = 1.0f;
            curNearItdSamp = tgtNearItdSamp = 0.0f;
            nearLeftCloser = true;
            nearShadowLpf.reset();
            nearProxLp.reset();
            nearItdRing.fill(0.0f);
            nearItdWrite = 0;
            for (int q = 0; q < kNumSH; ++q) {
                curShAmb[q] = tgtShAmb[q] = 0.0f;
                curShDir[q] = tgtShDir[q] = 0.0f;
            }
        }
    };

    struct DspBank {
        std::array<Voice, kMaxVoices> voices{};
        WorkshopSceneFrame lastFrame{};
        bool usesStft = false;
        float smoothEnergyGuard = 1.0f;

        void reset() noexcept {
            for (auto& v : voices) v.reset();
            lastFrame = WorkshopSceneFrame{};
            usesStft = false;
            smoothEnergyGuard = 1.0f;
        }
    };

    // Real-time 0-alloc perceptual meter, onset detector & causal BTrack-style beat tracker
    struct MeterDetector {
        static constexpr int kOdfHist    = 512; // ~5.46 s @ 93.75 Hz ODF frame rate
        static constexpr int kOdfMask    = kOdfHist - 1;
        static constexpr int kAcfFftSize = 1024;
        static constexpr int kLocalWin   = 24;  // ~0.256 s local mean whitening window

        float g120 = 0.01f;
        float g3000 = 0.2f;
        float atkAlpha = 0.5f;
        float relAlpha = 0.04f;
        float fastOnsetAlpha = 0.8f;
        float slowOnsetAlpha = 0.07f;

        TptOnePole split120L{}, split120R{};
        TptOnePole split3kL{}, split3kR{};

        float envRms = 0.0f, envL = 0.0f, envR = 0.0f;
        float envBass = 0.0f, envMid = 0.0f, envHigh = 0.0f;
        float fastFluxE = 0.0f, slowFluxE = 0.0f, envOnset = 0.0f;

        // Causal BTrack-style beat tracker (analysis-only: 0 ms audio path delay, 0 RT allocs)
        int beatSr = 48000;
        int beatFftSize = 1024;
        int beatHopBlocks = 2;
        int beatHopAccum = 0;
        float odfRateHz = 93.75f;
        int binKickLo = 1, binKickHi = 4;
        int binSnareLo = 4, binSnareMid = 13;
        int binSnareHi = 75, binHighHi = 213;

        RealFFT beatFft;
        RealFFT acfFft;
        AlignedFloatBuf beatMonoRing;   // 2 * beatFftSize mirrored ring
        AlignedFloatBuf beatWin;        // beatFftSize Hann window
        AlignedFloatBuf beatTime;       // beatFftSize scratch
        AlignedFloatBuf beatSpec;       // beatFftSize spectrum
        AlignedFloatBuf prevLogMag;     // beatFftSize/2 + 1
        AlignedFloatBuf curLogMag;      // beatFftSize/2 + 1
        AlignedFloatBuf odfRing;        // kOdfHist whitened ODF ring
        AlignedFloatBuf rawOdfRing;     // kLocalWin raw ODF circular mean buffer
        AlignedFloatBuf acfTime;        // kAcfFftSize
        AlignedFloatBuf acfSpec;        // kAcfFftSize
        AlignedFloatBuf tempoHist;      // kOdfHist/2 smoothed comb-score histogram

        int monoWrite = 0;
        int odfWrite = 0;
        int rawOdfWrite = 0;
        float rawOdfSum = 0.0f;
        int validOdfFrames = 0;
        int acfCountdown = 0;
        int silentOdfFrames = 0;
        bool hasPrevSpec = false;

        float slowRmsNorm = 0.05f;
        float odfPeakAvg = 0.6f;
        float prevOdfVal = 0.0f;
        float prev2OdfVal = 0.0f;

        float estPeriodFrames = 46.875f; // default 120 BPM @ 93.75 Hz
        float beatPhase = 0.0f;
        float beatConf = 0.0f;
        float curBpm = 0.0f;
        int framesSinceBeat = 999;
        int lockFrames = 0;
        int disagreeCount = 0;
        int lowConfFrames = 0;
        bool beatLocked = false;

        void prepare(int sr);
        void reset() noexcept;
        void resetBeatState() noexcept;
        bool stepBeatOdfFrame(float blockRms) noexcept;
        void updateTempoEstimate() noexcept;
        WorkshopMeterSnapshot process(const float* inL, const float* inR, int n, float dt) noexcept;
    };

    // Independent 5-stem phase-intact STFT extractor (C, SideL, SideR, DiffL, DiffR)
    static constexpr int kNumStftStems = 5;
    // 0:L, 1:R, 2:Mono, 3:SideMono, 4:Bass, 5:C, 6:SideL, 7:SideR, 8:DiffL, 9:DiffR,
    // 10:FL, 11:FR, 12:FC, 13:LFE, 14:RL, 15:RR, 16:SL, 17:SR
    static constexpr int kNumRingCh    = 18;

    void prepareRtBuffersLocked();
    void prepareStft(int sampleRate);
    void resetStft() noexcept;
    void runStftBlock(const float* inL, const float* inR,
                      float* outC, float* outSideL, float* outSideR,
                      float* outDiffL, float* outDiffR) noexcept;
    void processStftFrame() noexcept;

    void updateBankTargets(DspBank& bank,
                           const WorkshopSceneFrame& frame,
                           RoomProfile activeRoom,
                           float dirGainMatch,
                           float nearCalGain,
                           bool hasNativeSurround,
                           bool isHomeTheater,
                           bool snapNonStftDelay,
                           bool isReusingFrozenFrame) noexcept;

    // Self-contained zero-alloc 4th-order Linkwitz-Riley (24 dB/oct) 80 Hz LP4 for pure "Bass" stem
    struct BassLp4 {
        double b0 = 1.0, b1 = 0.0, b2 = 0.0, a1 = 0.0, a2 = 0.0;
        double s1z1 = 0.0, s1z2 = 0.0;
        double s2z1 = 0.0, s2z2 = 0.0;

        void prepare(double sampleRate, double cutoffHz = 80.0) noexcept {
            constexpr double kPi = 3.14159265358979323846;
            constexpr double kQ  = 0.70710678118654752440;
            const double w0 = 2.0 * kPi * std::clamp(cutoffHz, 30.0, sampleRate * 0.2) / sampleRate;
            const double cosW = std::cos(w0);
            const double sinW = std::sin(w0);
            const double alpha = sinW / (2.0 * kQ);
            const double invA0 = 1.0 / (1.0 + alpha);
            b0 = ((1.0 - cosW) * 0.5) * invA0;
            b1 = (1.0 - cosW) * invA0;
            b2 = b0;
            a1 = (-2.0 * cosW) * invA0;
            a2 = (1.0 - alpha) * invA0;
            reset();
        }
        void reset() noexcept { s1z1 = s1z2 = s2z1 = s2z2 = 0.0; }
        inline float tick(float x) noexcept {
            const double in1 = static_cast<double>(x);
            const double y1 = b0 * in1 + s1z1;
            s1z1 = b1 * in1 - a1 * y1 + s1z2;
            s1z2 = b2 * in1 - a2 * y1;
            const double y2 = b0 * y1 + s2z1;
            s2z1 = b1 * y1 - a1 * y2 + s2z2;
            s2z2 = b2 * y1 - a2 * y2;
            return static_cast<float>(y2);
        }
    };

    bool renderBankToSH(DspBank& bank,
                        int ringWriteAtBlockStart,
                        int ringValidAtBlockStart,
                        bool hasNativeSurround,
                        float* const* shAmb,
                        float* const* shDir,
                        float* outHtLfe,
                        float* outNearL,
                        float* outNearR,
                        bool& wroteAnyNear,
                        bool accumulate,
                        bool applyXfade,
                        bool isFadeIn,
                        int xfadeRemStart) noexcept;

    int sampleRate_ = 48000;
    float centerScale_ = 1.60f; // Derived from Obr3OAPool binauralGram so C(0°) matches L(+30°)+R(-30°)
    float delaySmoothAlpha_ = 0.00083f;
    int xfadeTotalSamples_ = 720; // 15 ms

    // Lock-free 3-slot Lua VM hot-swap controller (lazily allocated on first Workshop compile -> saves ~6.3 MiB on boot!)
    std::mutex uiCompileMu_; // UI-thread only! RT thread NEVER touches this mutex.
    std::atomic<bool> rtReady_{false};
    std::unique_ptr<std::array<WorkshopVmSlot, 3>> slots_;
    std::atomic<int> pendingSlot_{-1};
    int rtSlot_ = -1;
    std::atomic<bool> activeUsesStftStereo_{false};
    std::atomic<bool> activeUsesStftSurround_{false};
    // Packed (vr:2 | prof:2 | distCm:12) default = ListeningRoom(0) | Ambient(0) | 150cm
    std::atomic<uint32_t> compiledRoomSpec_{150u << 4};

    // Dual ping-pong audio banks for clickless 15 ms equal-power script hot-swap
    std::array<DspBank, 2> banks_{};
    int activeBank_ = 0;
    int xfadeSamplesLeft_ = 0;
    WorkshopSceneFrame liveFrame_{};

    // Dedicated LR4 80 Hz crossover for Workshop (never touches SpatialEngine::lr4_!)
    LR4Crossover wsLr4_;
    BassLp4 bassLp4_;
    MeterDetector meterDet_;
    float bassBypassMix_ = 1.0f;
    bool bassBypassInited_ = false;
    int lastBassDelaySamp_ = 0;
    float nearProxG_ = 0.027f; // 210 Hz 1-pole proximity warmth shelf coefficient
    int nearDrainBlocks_ = 0;
    static constexpr int kNearAlignCap = 1024;
    std::array<float, kNearAlignCap> nearAlignL_{};
    std::array<float, kNearAlignCap> nearAlignR_{};
    int nearAlignWrite_ = 0;
    std::array<float, kBlockSize> nearRawL_{};
    std::array<float, kBlockSize> nearRawR_{};

    // 18-channel shared circular delay ring (0..1000 ms fractional delay) with O(1) validity reset
    int ringCap_ = 65536;
    int ringMask_ = 65535;
    int ringWrite_ = 0;
    int ringValidSamples_ = 0;
    std::array<std::vector<float>, kNumRingCh> ring_{};

    // Pre-allocated RT block scratch buffers (0 heap allocs!)
    std::array<float, kBlockSize> hiL_{};
    std::array<float, kBlockSize> hiR_{};
    std::array<float, kBlockSize> loL_{};
    std::array<float, kBlockSize> loR_{};
    std::array<float, kBlockSize> feedL_{};
    std::array<float, kBlockSize> feedR_{};
    std::array<float, kBlockSize> stftC_{};
    std::array<float, kBlockSize> stftSL_{};
    std::array<float, kBlockSize> stftSR_{};
    std::array<float, kBlockSize> stftDL_{};
    std::array<float, kBlockSize> stftDR_{};

    // Independent 5-stem WOLA STFT state
    int anaSize_ = 1024;
    int hopSize_ = 64;
    int fftSize_ = 2048;
    int stftLatency_ = 960;
    float covAlpha_ = 0.026f;
    float gainAlpha_ = 0.36f;
    RealFFT fft_;
    AlignedFloatBuf winAna_;
    AlignedFloatBuf winSyn_;
    AlignedFloatBuf inRingL_;
    AlignedFloatBuf inRingR_;
    int inWrite_ = 0;
    int inFill_ = 0;
    std::array<AlignedFloatBuf, kNumStftStems> ola_{};
    std::array<std::vector<float>, kNumStftStems> fifo_{};
    std::array<AlignedFloatBuf, kNumStftStems> specStem_{};
    int outCap_ = 2048;
    int outAvail_ = 0;
    AlignedFloatBuf tmpTime_;
    AlignedFloatBuf specL_;
    AlignedFloatBuf specR_;
    AlignedFloatBuf covLL_;
    AlignedFloatBuf covRR_;
    AlignedFloatBuf covLRRe_;
    AlignedFloatBuf gC_sm_;
    AlignedFloatBuf gDL_sm_;
    AlignedFloatBuf gDR_sm_;
    std::vector<uint8_t> binInited_;
    bool stftWasActive_ = false;

    // Smoothed 32-sector radar & lock-free UI telemetry
    float radarSmooth_[kRadarSectors] = {};
    TripleBuffer<WorkshopTelemetrySnapshot> telemetryBuf_;
};

}  // namespace spatial
