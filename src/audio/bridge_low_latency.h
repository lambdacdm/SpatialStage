#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <numeric>

namespace spatial {

inline constexpr int sanitizeBridgeSampleRate(int rawSr) noexcept {
    switch (rawSr) {
        case 44100:
        case 48000:
        case 88200:
        case 96000:
        case 176400:
        case 192000:
            return rawSr;
        default:
            return 48000;
    }
}

inline int scaleFramesFrom48k(int frames48, int sampleRate) noexcept {
    if (sampleRate == 48000) return frames48;
    const int sr = std::clamp(sampleRate, 22050, 192000);
    return std::max(1, static_cast<int>(std::llround(
        static_cast<double>(frames48) * static_cast<double>(sr) / 48000.0)));
}

// Bridge latency mode orthogonal to DSP upmixer LatencyMode:
//  - Standard            : 100% unchanged ultra-robust shared bridge (1056+ frame ring, 1.5 ms poll)
//  - LowLatency          : IAudioClient3 EVENTCALLBACK low-period virtual keepalive + exact minimum
//                          phase-slip-safe watermark + 0.5 ms poll + deferred Auto-Backoff
//  - ExclusiveLowLatency : Same capture/watermark tuning + optional WASAPI Exclusive Event-Driven
//                          physical DAC output (auto-falls back to Shared LowLatency on any safety/init gate)
enum class BridgeLatencyProfile : int {
    Standard = 0,
    LowLatency = 1,
    ExclusiveLowLatency = 2,
    Count = 3
};

enum class BridgeOutputFormat : int {
    Float32 = 0,
    Int32 = 1,
    Int24In32 = 2,
    Int24Packed = 3,
    Int16 = 4
};

enum class ExclusiveFallbackReason : int {
    None = 0,
    NotRequested = 1,
    HomeTheaterMultiCh = 2,
    VoiceOrSharedBlocked = 3,
    DeviceInUse = 4,
    ExclusiveNotAllowed = 5,
    FormatUnsupported = 6,
    SlowerThanShared = 7,
    InitFailed = 8
};

struct WatermarkPlan {
    int baseTargetFrames = 1056;
    int minFloorFrames = 640;
    int lockBiasFrames = 0;
    int standardTargetFrames = 1056;
    int stagingAvgFrames = 128;
};

struct LatencyBreakdown {
    float ringTargetMs = 0.0f;
    float stagingMs = 0.0f;
    float dspAlgoMs = 0.0f;
    float renderBufferMs = 0.0f;
    float captureLoopbackMs = 0.0f;
    float totalBridgeLatencyMs = 0.0f;
    float totalE2ELatencyMs = 0.0f;
};

// Exact sample-level watermark derivation (Red Team #2 verified):
//  - Standard mode keeps the exact original formula: max(1056, max(480, capP) + renderBurst + 80), floor 640.
//  - LowLatency / ExclusiveLowLatency enforces exact phase-slip & stageBuf excursion floor:
//      T_min = (B/2 + 16) + (renP - gcd(renP,B))/2 + (capP + g_cr)/2 + pollJitter + schedAndSkewMargin
//    plus lockBiasFrames = (B/2) + deltaRen + (capP/2) so Priming/Recovering locks at true steady-state mean
//    with 0 Callback #1 underruns and 0 initial PI droop!
inline WatermarkPlan computeWatermarkPlan(BridgeLatencyProfile profile,
                                          int capPeriodFrames,
                                          int renderPeriodFrames,
                                          int blockSize,
                                          bool fastCapturePoll,
                                          int sampleRate = 48000) noexcept {
    WatermarkPlan plan{};
    const int sr = std::clamp(sampleRate, 22050, 192000);
    const int B = std::max(blockSize, 64);
    const int maxCapClamp = std::max(960, scaleFramesFrom48k(960, sr));
    const int maxRenClamp = std::max(1920, scaleFramesFrom48k(1920, sr));
    const int capP = std::clamp(capPeriodFrames, 64, maxCapClamp);
    const int renP = std::clamp(renderPeriodFrames, 64, maxRenClamp);

    const int renderBurst = ((renP + B - 1) / B) * B;
    const int gRb = std::gcd(renP, B);
    const int stdBase = scaleFramesFrom48k(1056, sr);
    const int stdCapFloor = scaleFramesFrom48k(480, sr);
    const int stdMargin = scaleFramesFrom48k(80, sr);
    const int standardTarget = std::max(stdBase, std::max(stdCapFloor, capP) + renderBurst + stdMargin);

    plan.standardTargetFrames = standardTarget;
    plan.stagingAvgFrames = (B - gRb) / 2;

    if (profile == BridgeLatencyProfile::Standard) {
        plan.baseTargetFrames = standardTarget;
        plan.minFloorFrames = scaleFramesFrom48k(640, sr);
        plan.lockBiasFrames = 0;
        return plan;
    }

    const int gCr = (renP < B && (B % renP) == 0) ? std::gcd(capP, B) : std::gcd(capP, renP);
    const int deltaRen = (renP - gRb) / 2;
    const int deltaCap = (capP + gCr) / 2;
    const int pollJitterFrames = scaleFramesFrom48k(fastCapturePoll ? 24 : 72, sr); // 0.5 ms vs 1.5 ms timer
    const int schedAndSkewMargin = scaleFramesFrom48k(48, sr);                      // 1.00 ms
    const int lowBiasPad = scaleFramesFrom48k(16, sr);

    const int rawLow = (B / 2) + lowBiasPad + deltaRen + deltaCap + pollJitterFrames + schedAndSkewMargin;
    plan.minFloorFrames = std::max(B + 80, scaleFramesFrom48k(336, sr));
    plan.baseTargetFrames = std::clamp(rawLow, plan.minFloorFrames, standardTarget);
    plan.lockBiasFrames = (B / 2) + deltaRen + (capP / 2);
    return plan;
}

// Computes the target Shared-mode WASAPI render buffer fill ceiling (frames).
//  - Standard profile or non-low-period fallback: returns full `renderBufferFrames` (100% legacy behavior).
//  - LowLatency / ExclusiveLowLatency (when Shared fallback runs) with IAudioClient3 low-period active:
//    Windows typically allocates `bufFrames ~= 2*minP + ~1.4 ms` (e.g. 738 frames for minP=336 on SMSL).
//    Since EVENTCALLBACK wakes right after each `minP` pull and our DSP takes <0.3 ms, capping the prefill
//    & refill ceiling to `minP + 1.33 ms` cuts real physical render buffering by ~1 full period
//    while preserving >1.3 ms cushion against USB/engine framing jitter across 44.1..192 kHz.
inline int computeSharedRenderTargetPad(BridgeLatencyProfile profile,
                                        int renderPeriodFrames,
                                        int renderBufferFrames,
                                        bool usedLowPeriod,
                                        int sampleRate = 48000) noexcept {
    const int buf = std::max(renderBufferFrames, 64);
    if (profile == BridgeLatencyProfile::Standard || !usedLowPeriod) {
        return buf;
    }
    const int renP = std::clamp(renderPeriodFrames, 32, buf);
    const int sharedSafetyMargin = scaleFramesFrom48k(64, sampleRate); // 1.33 ms
    const int minSaveMargin = scaleFramesFrom48k(32, sampleRate);
    const int capped = renP + sharedSafetyMargin;
    if (capped + minSaveMargin < buf) {
        return capped;
    }
    return buf;
}

// Honest Little's Law latency breakdown (never hides Exclusive 2x ping-pong or loopback packetization!).
inline LatencyBreakdown computeLatencyBreakdown(int sampleRate,
                                                int targetFillFrames,
                                                int blockSize,
                                                int renderPeriodFrames,
                                                int renderBufferFrames,
                                                bool exclusiveActive,
                                                int algoLatencySamples,
                                                int capPeriodFrames,
                                                bool fastCapturePoll) noexcept {
    LatencyBreakdown out{};
    const int srInt = std::max(sampleRate, 8000);
    const float sr = static_cast<float>(srInt);
    const int B = std::max(blockSize, 64);
    const int renP = std::clamp(renderPeriodFrames, 32, std::max(4096, scaleFramesFrom48k(4096, srInt)));
    const int capP = std::clamp(capPeriodFrames, 32, std::max(2048, scaleFramesFrom48k(2048, srInt)));
    const int gRb = std::gcd(renP, B);

    // Kaiser 16-tap FIR contributes 8 samples group delay
    out.ringTargetMs = 1000.0f * static_cast<float>(targetFillFrames + 8) / sr;
    out.stagingMs = 1000.0f * (0.5f * static_cast<float>(B - gRb)) / sr;
    out.dspAlgoMs = 1000.0f * static_cast<float>(std::max(0, algoLatencySamples)) / sr;

    if (exclusiveActive) {
        out.renderBufferMs = 1000.0f * (1.5f * static_cast<float>(renP)) / sr;
    } else {
        const float effShared = std::max<float>(0.5f * static_cast<float>(renP),
                                                static_cast<float>(renderBufferFrames) - 0.5f * static_cast<float>(renP));
        out.renderBufferMs = 1000.0f * effShared / sr;
    }

    const float pollAvgFrames = sr * (fastCapturePoll ? 0.00025f : 0.00075f); // 0.25 ms vs 0.75 ms average wait
    out.captureLoopbackMs = 1000.0f * (0.5f * static_cast<float>(capP) + pollAvgFrames) / sr;
    out.totalBridgeLatencyMs = out.ringTargetMs + out.stagingMs + out.dspAlgoMs + out.renderBufferMs;
    out.totalE2ELatencyMs = out.totalBridgeLatencyMs + out.captureLoopbackMs;
    return out;
}

// Tracks dominant (mode) loopback capture packet size over a 16-packet sliding window.
// Rejects coalesced multi-packet bursts (> ~20 ms) and partial startup packets.
class DominantPacketTracker {
public:
    void reset(int initialEstimate = 480, int sampleRate = 48000) noexcept {
        count_ = 0;
        writeIdx_ = 0;
        minFrames_ = std::max(64, scaleFramesFrom48k(64, sampleRate));
        maxFrames_ = std::max(960, scaleFramesFrom48k(960, sampleRate));
        dominant_ = std::clamp(initialEstimate, minFrames_, maxFrames_);
        hist_.fill(dominant_);
    }

    // Push a packet frame count; returns true if the steady dominant size changed.
    bool push(int frames) noexcept {
        if (frames < minFrames_ || frames > maxFrames_) return false;
        hist_[static_cast<size_t>(writeIdx_)] = frames;
        writeIdx_ = (writeIdx_ + 1) % kWindow;
        if (count_ < kWindow) ++count_;
        if (count_ < 8) return false; // Wait for at least 8 packets before changing initial estimate

        int bestVal = dominant_;
        int bestFreq = 0;
        for (int i = 0; i < count_; ++i) {
            const int v = hist_[static_cast<size_t>(i)];
            int f = 0;
            for (int j = 0; j < count_; ++j) {
                if (hist_[static_cast<size_t>(j)] == v) ++f;
            }
            // Conservative tie-break: prefer larger packet size so watermark never undershoots!
            if (f > bestFreq || (f == bestFreq && v > bestVal)) {
                bestFreq = f;
                bestVal = v;
            }
        }
        // Require clear majority (>= 50%) before publishing a new dominant size
        if (bestFreq * 2 >= count_ && bestVal != dominant_) {
            dominant_ = bestVal;
            return true;
        }
        return false;
    }

    int dominant() const noexcept { return dominant_; }
    int sampleCount() const noexcept { return count_; }

private:
    static constexpr int kWindow = 16;
    std::array<int, kWindow> hist_{};
    int count_ = 0;
    int writeIdx_ = 0;
    int minFrames_ = 64;
    int maxFrames_ = 960;
    int dominant_ = 480;
};

// Deferred Auto-Backoff Controller (Red Team #2 [FATAL-3] hardened):
//  - Defers the +1.33 ms frame bump decision until the next capture packet arrives (or recovery finishes),
//    because WASAPI only sets DATA_DISCONTINUITY on the FIRST packet AFTER a stall resumes!
//  - Vetoes bumps caused by genuine capture stalls (> max(3.5*capMs, 35ms)), DATA_DISCONTINUITY,
//    device recoveries, or unplug pauses -> zero permanent latency ratchet!
//  - Enforces >= 1.0 s initial lock stability and >= 2.0 s cooldown between increments.
class DeferredAutoBackoff {
public:
    static constexpr int kStepFrames = 64; // Nominal 48 kHz step (scaled by sampleRate in reset())
    static constexpr double kMinLockedSecBeforeArm = 1.0;
    static constexpr double kCooldownLockedSec = 2.0;

    void reset(int sampleRate = 48000) noexcept {
        stepFrames_ = scaleFramesFrom48k(kStepFrames, sampleRate);
        backoffFrames_ = 0;
        continuousLockedSec_ = 0.0;
        sinceLastBumpLockedSec_ = kCooldownLockedSec;
        pendingCheck_ = false;
        sawDiscontinuity_ = false;
        underrunUs_ = 0;
        lastPushUsAtUnderrun_ = 0;
        recoveriesAtUnderrun_ = 0;
    }

    void onLockedTick(double dtSec) noexcept {
        if (dtSec > 0.0 && dtSec < 1.0) {
            continuousLockedSec_ += dtSec;
            sinceLastBumpLockedSec_ += dtSec;
        }
    }

    void onUnderrun(int64_t nowUs, int64_t lastCapturePushUs, uint64_t deviceRecoveries) noexcept {
        const bool eligible = (continuousLockedSec_ >= kMinLockedSecBeforeArm) &&
                              (sinceLastBumpLockedSec_ >= kCooldownLockedSec);
        continuousLockedSec_ = 0.0;
        if (!eligible || pendingCheck_) return;

        pendingCheck_ = true;
        sawDiscontinuity_ = false;
        underrunUs_ = nowUs;
        lastPushUsAtUnderrun_ = lastCapturePushUs;
        recoveriesAtUnderrun_ = deviceRecoveries;
    }

    void noteDiscontinuity() noexcept {
        if (pendingCheck_) sawDiscontinuity_ = true;
    }

    // Call each render loop iteration while pendingCheck_ is active.
    // Returns >= 0 (new total backoffFrames) ONLY when a bump should be applied; returns -1 otherwise.
    int evaluate(int64_t nowUs,
                 int64_t latestCapturePushUs,
                 uint64_t currentRecoveries,
                 bool pausedForUnplug,
                 double capPeriodMs,
                 int baseTarget,
                 int ceilingTarget) noexcept {
        if (!pendingCheck_) return -1;

        if (pausedForUnplug || currentRecoveries != recoveriesAtUnderrun_ || sawDiscontinuity_) {
            pendingCheck_ = false;
            return -1;
        }

        const double stallThresholdUs = std::max(3.5 * std::max(capPeriodMs, 2.0) * 1000.0, 35000.0);

        // If capture has remained silent past the stall threshold, this is a capture stall — veto!
        if (latestCapturePushUs <= lastPushUsAtUnderrun_) {
            if (lastPushUsAtUnderrun_ > 0 && static_cast<double>(nowUs - lastPushUsAtUnderrun_) > stallThresholdUs) {
                pendingCheck_ = false;
            } else if (static_cast<double>(nowUs - underrunUs_) > 150000.0) {
                pendingCheck_ = false;
            }
            return -1;
        }

        // Next capture packet has arrived! Check inter-push gap for stall vs scheduling jitter.
        pendingCheck_ = false;
        if (lastPushUsAtUnderrun_ > 0 &&
            static_cast<double>(latestCapturePushUs - lastPushUsAtUnderrun_) > stallThresholdUs) {
            return -1;
        }

        const int maxBackoff = std::max(0, ceilingTarget - baseTarget);
        if (backoffFrames_ >= maxBackoff) return -1;

        backoffFrames_ = std::min(backoffFrames_ + stepFrames_, maxBackoff);
        sinceLastBumpLockedSec_ = 0.0;
        return backoffFrames_;
    }

    int backoffFrames() const noexcept { return backoffFrames_; }
    bool hasPendingCheck() const noexcept { return pendingCheck_; }

private:
    int stepFrames_ = kStepFrames;
    int backoffFrames_ = 0;
    double continuousLockedSec_ = 0.0;
    double sinceLastBumpLockedSec_ = kCooldownLockedSec;
    bool pendingCheck_ = false;
    bool sawDiscontinuity_ = false;
    int64_t underrunUs_ = 0;
    int64_t lastPushUsAtUnderrun_ = 0;
    uint64_t recoveriesAtUnderrun_ = 0;
};

// Zero-allocation, UB-free float32 -> WASAPI PCM/Float packer (Red Team #1 [FATAL #3 & #7] hardened):
//  - Double-precision scaling + std::llrint + integer clamping (eliminates 2147483647.0f -> INT32_MIN pop!)
//  - Exact WASAPI MSB-aligned int24-in-32 (`<< 8`, low byte 0)
//  - Full little-endian 3-byte int24-packed support for USB Audio 2.0 / XMOS DACs
//  - Zero-alloc per-channel xorshift32 TPDF dither when outputting int16
//  - Optional 10 ms smoothed software volume/mute for Exclusive DACs without HW volume/mute
class PcmFormatPacker {
public:
    static constexpr int kMaxCh = 8;

    void prepare(int sampleRate, BridgeOutputFormat fmt, bool useSoftwareVolume) noexcept {
        fmt_ = fmt;
        useSwVol_ = useSoftwareVolume;
        const double sr = static_cast<double>(std::max(sampleRate, 8000));
        volAlpha_ = static_cast<float>(1.0 - std::exp(-1.0 / (sr * 0.003))); // 3 ms clickless volume/mute smoother (<1 LSB in 35 ms)
        smoothGain_ = 1.0f;
        gainInited_ = false;
        for (int c = 0; c < kMaxCh; ++c) {
            rng_[static_cast<size_t>(c)] = 0x9E3779B9u ^ (static_cast<uint32_t>(c + 1) * 0x85EBCA6Bu);
        }
    }

    static size_t bytesPerSample(BridgeOutputFormat fmt) noexcept {
        switch (fmt) {
            case BridgeOutputFormat::Float32:     return 4;
            case BridgeOutputFormat::Int32:       return 4;
            case BridgeOutputFormat::Int24In32:   return 4;
            case BridgeOutputFormat::Int24Packed: return 3;
            case BridgeOutputFormat::Int16:       return 2;
        }
        return 4;
    }

    // Pack `numFrames` interleaved samples read from circular planar `stageBuf` into `dstBytes`.
    // `stageCapMask` must be (power-of-two capacity - 1).
    template <size_t StageCap>
    void packFromStageRing(const std::array<std::array<float, StageCap>, kMaxCh>& stageBuf,
                           int& stageRead,
                           int numCh,
                           int numFrames,
                           uint8_t* dstBytes,
                           float targetSwGain,
                           bool swMuted) noexcept {
        constexpr int kMask = static_cast<int>(StageCap - 1);
        const int chCount = std::clamp(numCh, 1, kMaxCh);
        const float targetG = (!useSwVol_) ? 1.0f
                            : (swMuted ? 0.0f : std::clamp(std::isfinite(targetSwGain) ? targetSwGain : 1.0f, 0.0f, 1.0f));
        if (!gainInited_) {
            smoothGain_ = targetG;
            gainInited_ = true;
        }

        // Fast bit-exact path for standard Shared Float32 (zero audio alteration!)
        if (fmt_ == BridgeOutputFormat::Float32 && !useSwVol_) {
            float* dst = reinterpret_cast<float*>(dstBytes);
            for (int i = 0; i < numFrames; ++i) {
                const int r = stageRead;
                for (int c = 0; c < chCount; ++c) {
                    const float x = stageBuf[static_cast<size_t>(c)][static_cast<size_t>(r)];
                    *dst++ = std::isfinite(x) ? x : 0.0f;
                }
                stageRead = (r + 1) & kMask;
            }
            return;
        }

        for (int i = 0; i < numFrames; ++i) {
            const int r = stageRead;
            if (useSwVol_) {
                smoothGain_ += volAlpha_ * (targetG - smoothGain_);
                if (targetG == 0.0f && smoothGain_ < 1e-6f) smoothGain_ = 0.0f;
            }
            const double gain = useSwVol_ ? static_cast<double>(smoothGain_) : 1.0;

            for (int c = 0; c < chCount; ++c) {
                const float raw = stageBuf[static_cast<size_t>(c)][static_cast<size_t>(r)];
                const double x = std::isfinite(raw) ? std::clamp(static_cast<double>(raw) * gain, -1.0, 1.0) : 0.0;
                writeSample(dstBytes, c, x);
            }
            stageRead = (r + 1) & kMask;
        }
    }

    // Pack `numFrames` interleaved samples from heap-backed power-of-two planar stage ring into `dstBytes`.
    void packFromStageRingPtrs(const float* const stagePtrs[kMaxCh],
                               int stageMask,
                               int& stageRead,
                               int numCh,
                               int numFrames,
                               uint8_t* dstBytes,
                               float targetSwGain,
                               bool swMuted) noexcept {
        const int chCount = std::clamp(numCh, 1, kMaxCh);
        const float targetG = (!useSwVol_) ? 1.0f
                            : (swMuted ? 0.0f : std::clamp(std::isfinite(targetSwGain) ? targetSwGain : 1.0f, 0.0f, 1.0f));
        if (!gainInited_) {
            smoothGain_ = targetG;
            gainInited_ = true;
        }

        if (fmt_ == BridgeOutputFormat::Float32 && !useSwVol_) {
            float* dst = reinterpret_cast<float*>(dstBytes);
            for (int i = 0; i < numFrames; ++i) {
                const int r = stageRead;
                for (int c = 0; c < chCount; ++c) {
                    const float x = stagePtrs[c][static_cast<size_t>(r)];
                    *dst++ = std::isfinite(x) ? x : 0.0f;
                }
                stageRead = (r + 1) & stageMask;
            }
            return;
        }

        for (int i = 0; i < numFrames; ++i) {
            const int r = stageRead;
            if (useSwVol_) {
                smoothGain_ += volAlpha_ * (targetG - smoothGain_);
                if (targetG == 0.0f && smoothGain_ < 1e-6f) smoothGain_ = 0.0f;
            }
            const double gain = useSwVol_ ? static_cast<double>(smoothGain_) : 1.0;
            for (int c = 0; c < chCount; ++c) {
                const float raw = stagePtrs[c][static_cast<size_t>(r)];
                const double x = std::isfinite(raw) ? std::clamp(static_cast<double>(raw) * gain, -1.0, 1.0) : 0.0;
                writeSample(dstBytes, c, x);
            }
            stageRead = (r + 1) & stageMask;
        }
    }

    // Convenience helper for deterministic unit tests (planar input arrays).
    void packPlanar(const float* const* inCh, int numCh, int numFrames,
                    uint8_t* dstBytes, float targetSwGain = 1.0f, bool swMuted = false) noexcept {
        const int chCount = std::clamp(numCh, 1, kMaxCh);
        const float targetG = (!useSwVol_) ? 1.0f
                            : (swMuted ? 0.0f : std::clamp(std::isfinite(targetSwGain) ? targetSwGain : 1.0f, 0.0f, 1.0f));
        if (!gainInited_) {
            smoothGain_ = targetG;
            gainInited_ = true;
        }
        for (int i = 0; i < numFrames; ++i) {
            if (useSwVol_) {
                smoothGain_ += volAlpha_ * (targetG - smoothGain_);
                if (targetG == 0.0f && smoothGain_ < 1e-6f) smoothGain_ = 0.0f;
            }
            const double gain = useSwVol_ ? static_cast<double>(smoothGain_) : 1.0;
            for (int c = 0; c < chCount; ++c) {
                const float raw = inCh[c][i];
                const double x = std::isfinite(raw) ? std::clamp(static_cast<double>(raw) * gain, -1.0, 1.0) : 0.0;
                writeSample(dstBytes, c, x);
            }
        }
    }

private:
    inline double nextUniform01(int ch) noexcept {
        uint32_t s = rng_[static_cast<size_t>(ch)];
        s ^= s << 13;
        s ^= s >> 17;
        s ^= s << 5;
        rng_[static_cast<size_t>(ch)] = s;
        return static_cast<double>(s) * (1.0 / 4294967296.0);
    }

    inline void writeSample(uint8_t*& dst, int ch, double x) noexcept {
        switch (fmt_) {
            case BridgeOutputFormat::Float32: {
                const float f = static_cast<float>(x);
                std::memcpy(dst, &f, 4);
                dst += 4;
                break;
            }
            case BridgeOutputFormat::Int32: {
                const long long q = std::clamp(std::llrint(x * 2147483648.0), -2147483648LL, 2147483647LL);
                const int32_t v = static_cast<int32_t>(q);
                std::memcpy(dst, &v, 4);
                dst += 4;
                break;
            }
            case BridgeOutputFormat::Int24In32: {
                const long long q = std::clamp(std::llrint(x * 8388608.0), -8388608LL, 8388607LL);
                // Per WASAPI spec: 24-bit valid in 32-bit container MUST be MSB-aligned (low byte 0).
                const uint32_t u = static_cast<uint32_t>(static_cast<int32_t>(q)) << 8;
                std::memcpy(dst, &u, 4);
                dst += 4;
                break;
            }
            case BridgeOutputFormat::Int24Packed: {
                const long long q = std::clamp(std::llrint(x * 8388608.0), -8388608LL, 8388607LL);
                const uint32_t u = static_cast<uint32_t>(static_cast<int32_t>(q));
                dst[0] = static_cast<uint8_t>(u & 0xFFu);
                dst[1] = static_cast<uint8_t>((u >> 8) & 0xFFu);
                dst[2] = static_cast<uint8_t>((u >> 16) & 0xFFu);
                dst += 3;
                break;
            }
            case BridgeOutputFormat::Int16: {
                // Zero-mean 1-LSB TPDF dither prevents quantization distortion on quiet OBR reverb tails.
                const double tpdf = nextUniform01(ch) - nextUniform01(ch);
                const long long q = std::clamp(std::llrint(x * 32768.0 + tpdf), -32768LL, 32767LL);
                const int16_t v = static_cast<int16_t>(q);
                std::memcpy(dst, &v, 2);
                dst += 2;
                break;
            }
        }
    }

    BridgeOutputFormat fmt_ = BridgeOutputFormat::Float32;
    bool useSwVol_ = false;
    float volAlpha_ = 0.002f;
    float smoothGain_ = 1.0f;
    bool gainInited_ = false;
    std::array<uint32_t, kMaxCh> rng_{};
};

}  // namespace spatial
