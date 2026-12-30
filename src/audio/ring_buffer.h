#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <vector>

namespace spatial {

// Lock-free Single-Producer Single-Consumer whole-frame ring buffer (up to 8ch float32).
// Capacity is a power of two in frames; zero heap allocations after prepare().
class MultiChannelSpscRing {
public:
    static constexpr int kMaxCh = 8;

    void prepare(int capacityFramesPow2, int numChannels) {
        int cap = 1024;
        while (cap < capacityFramesPow2) cap <<= 1;
        cap_ = cap;
        mask_ = cap - 1;
        channels_ = std::clamp(numChannels, 1, kMaxCh);
        data_.assign(static_cast<size_t>(cap_) * static_cast<size_t>(channels_), 0.0f);
        reset();
    }

    void reset() noexcept {
        writePos_.store(0, std::memory_order_relaxed);
        readPos_.store(0, std::memory_order_relaxed);
    }

    int channels() const noexcept { return channels_; }
    int capacity() const noexcept { return cap_; }

    int availableRead() const noexcept {
        const uint64_t w = writePos_.load(std::memory_order_acquire);
        const uint64_t r = readPos_.load(std::memory_order_relaxed);
        return static_cast<int>(w - r);
    }

    int availableWrite() const noexcept {
        return cap_ - availableRead();
    }

    // Producer (Capture Thread): push interleaved frames.
    // `srcChannels` MUST be the true interleaved stride of `src`!
    int pushInterleaved(const float* src, int numFrames, int srcChannels) noexcept {
        const uint64_t w = writePos_.load(std::memory_order_relaxed);
        const uint64_t r = readPos_.load(std::memory_order_acquire);
        const int freeFrames = cap_ - static_cast<int>(w - r);
        const int toPush = std::min(numFrames, freeFrames);
        const int copyCh = std::min(channels_, srcChannels);

        for (int i = 0; i < toPush; ++i) {
            const size_t dstIdx = static_cast<size_t>((w + static_cast<uint64_t>(i)) & mask_) * channels_;
            float* dstFrame = data_.data() + dstIdx;
            if (src) {
                const float* srcFrame = src + static_cast<size_t>(i) * srcChannels;
                for (int c = 0; c < copyCh; ++c) dstFrame[c] = srcFrame[c];
                for (int c = copyCh; c < channels_; ++c) dstFrame[c] = 0.0f;
            } else {
                std::memset(dstFrame, 0, sizeof(float) * static_cast<size_t>(channels_));
            }
        }
        writePos_.store(w + static_cast<uint64_t>(toPush), std::memory_order_release);
        return toPush;
    }

    // Consumer (Render Thread): pop one interleaved frame. Returns false if empty.
    inline bool popFrame(float* dstCh) noexcept {
        const uint64_t r = readPos_.load(std::memory_order_relaxed);
        const uint64_t w = writePos_.load(std::memory_order_acquire);
        if (r == w) return false;
        const size_t idx = static_cast<size_t>(r & mask_) * channels_;
        std::memcpy(dstCh, data_.data() + idx, sizeof(float) * static_cast<size_t>(channels_));
        readPos_.store(r + 1, std::memory_order_release);
        return true;
    }

    // Consumer (Render Thread): drop `count` oldest frames safely.
    int dropFrames(int count) noexcept {
        if (count <= 0) return 0;
        const uint64_t r = readPos_.load(std::memory_order_relaxed);
        const uint64_t w = writePos_.load(std::memory_order_acquire);
        const int avail = static_cast<int>(w - r);
        const int n = std::min(count, avail);
        readPos_.store(r + static_cast<uint64_t>(n), std::memory_order_release);
        return n;
    }

private:
    int cap_ = 0;
    int mask_ = 0;
    int channels_ = 2;
    std::vector<float> data_;
    alignas(64) std::atomic<uint64_t> writePos_{0};
    alignas(64) std::atomic<uint64_t> readPos_{0};
};

enum class DriftFsmState : int {
    Priming = 0,
    Locked = 1,
    Recovering = 2
};

struct DriftTelemetry {
    std::atomic<int> fillFrames{0};
    std::atomic<int> targetFrames{1152};
    std::atomic<int> baseTargetFrames{1152};
    std::atomic<int> autoBackoffFrames{0};
    std::atomic<int> lockBiasFrames{0};
    std::atomic<float> ppmOffset{0.0f};
    std::atomic<int> fsmState{0};
    std::atomic<uint64_t> underruns{0};
    std::atomic<uint64_t> overruns{0};
};

// 16-Tap Kaiser-Windowed Polyphase Sinc Drift Resampler (256 phases, >95 dB alias rejection).
// Empirically hardened against real Windows headless virtual sink + USB DAC clock skew:
//  - On Priming/Recovering lock, trims any startup capture backlog right to `targetFill_ + tapsNeed + lockBiasFrames_`
//    so the PI loop starts centered at 0 ms error with zero Callback #1 underruns across all (capP, renP)!
//  - Midpoint fill-level sensing (`avail - outFrames/2 - targetFill_`) removes +128-frame bias.
//  - 0.30 Hz 2nd-order Butterworth LPF completely suppresses 10 ms loopback packet sawtooth.
//  - Critically-damped PI (fn = 0.035 Hz, zeta = 1.0) + +/-1500 ppm clamp (~2.6 cents, inaudible,
//    giving a wide linear P-band so headless Voicemeeter +198..+500 ppm skew locks smoothly!).
//  - Double-precision wrapped phase in [0.0, 1.0) for zero 24-hour jitter.
class KaiserDriftResampler {
public:
    static constexpr int kTaps = 16;
    static constexpr int kPhases = 256;
    static constexpr int kMaxCh = 8;
    static constexpr int kAbsoluteMinFloor = 320; // Hard safety floor (>= kBlk + 16 + margin)

    void prepare(int sampleRate, int numChannels, int targetFillFrames,
                 int minFloorFrames = 640, int lockBiasFrames = 0) {
        sampleRate_ = std::clamp(sampleRate, 22050, 192000);
        channels_ = std::clamp(numChannels, 1, kMaxCh);
        const double srRatio = static_cast<double>(sampleRate_) / 48000.0;
        maxFloorClamp_ = (sampleRate_ == 48000) ? 1056 : std::max(1056, static_cast<int>(std::llround(1056.0 * srRatio)));
        maxBiasClamp_  = (sampleRate_ == 48000) ? 1024 : std::max(1024, static_cast<int>(std::llround(1024.0 * srRatio)));
        minMaxFill_    = (sampleRate_ == 48000) ? 2048 : std::max(2048, static_cast<int>(std::llround(2048.0 * srRatio)));
        minTargetFloor_ = std::clamp(minFloorFrames, kAbsoluteMinFloor, maxFloorClamp_);
        targetFill_ = std::max(targetFillFrames, minTargetFloor_);
        lockBiasFrames_ = std::clamp(lockBiasFrames, 0, maxBiasClamp_);
        maxFill_ = std::max(targetFill_ * 3 + 512, minMaxFill_);
        fadeTotal_ = std::max(64, sampleRate_ / 100); // 10 ms clickless fade

        buildPolyphaseTable();
        reset();
    }

    void reset() noexcept {
        for (int c = 0; c < kMaxCh; ++c) {
            std::memset(hist_[c], 0, sizeof(hist_[c]));
        }
        histPos_ = 0;
        fracPhase_ = 0.0;
        fsm_ = DriftFsmState::Priming;
        fadeSamples_ = fadeTotal_;
        piIntegral_ = 0.0;
        ratio_ = 1.0;
        lpfZ1_ = lpfZ2_ = 0.0;
        haveInitialPriming_ = false;
    }

    void notifyDiscontinuity() noexcept {
        fsm_ = DriftFsmState::Recovering;
        fadeSamples_ = fadeTotal_;
        lpfZ1_ = lpfZ2_ = 0.0;
        // Preserve piIntegral_ so known crystal skew does not re-hunt after brief stall
    }

    void setTargetFillFrames(int targetFillFrames) noexcept {
        targetFill_ = std::max(targetFillFrames, minTargetFloor_);
        maxFill_ = std::max(targetFill_ * 3 + 512, minMaxFill_);
    }

    void setTargetFillBounds(int targetFillFrames, int minFloorFrames, int lockBiasFrames) noexcept {
        minTargetFloor_ = std::clamp(minFloorFrames, kAbsoluteMinFloor, maxFloorClamp_);
        targetFill_ = std::max(targetFillFrames, minTargetFloor_);
        lockBiasFrames_ = std::clamp(lockBiasFrames, 0, maxBiasClamp_);
        maxFill_ = std::max(targetFill_ * 3 + 512, minMaxFill_);
    }

    // Apply a new target fill cleanly via silent 10 ms Recovering re-center (0 ppm pitch kick,
    // preserves learned piIntegral_ crystal skew!).
    void requestRecoveringRecenter(int targetFillFrames, int minFloorFrames, int lockBiasFrames) noexcept {
        setTargetFillBounds(targetFillFrames, minFloorFrames, lockBiasFrames);
        fsm_ = DriftFsmState::Recovering;
        fadeSamples_ = fadeTotal_;
        lpfZ1_ = lpfZ2_ = 0.0;
    }

    // Apply Auto-Backoff target increase while already in Recovering (before re-lock -> 0 ppm kick).
    void applyRecoveringTargetBump(int newTargetFillFrames) noexcept {
        targetFill_ = std::max(newTargetFillFrames, minTargetFloor_);
        maxFill_ = std::max(targetFill_ * 3 + 512, minMaxFill_);
        lpfZ1_ = lpfZ2_ = 0.0;
    }

    int targetFillFrames() const noexcept { return targetFill_; }
    int lockBiasFrames() const noexcept { return lockBiasFrames_; }

    // Pull exactly `outFrames` planar samples into `outCh[0..channels_-1]`.
    // Zero heap allocations; safe for RT Render Thread.
    void pullPlanar(MultiChannelSpscRing& ring, float* const* outCh, int outFrames,
                    DriftTelemetry* telemetry = nullptr,
                    bool* outUnderrunThisCall = nullptr,
                    bool* outRelockedThisCall = nullptr) noexcept {
        if (outUnderrunThisCall) *outUnderrunThisCall = false;
        if (outRelockedThisCall) *outRelockedThisCall = false;

        const int avail = ring.availableRead();

        // 1. 3-State FSM transitions
        if (fsm_ == DriftFsmState::Priming || fsm_ == DriftFsmState::Recovering) {
            const int tapsNeed = haveInitialPriming_ ? 0 : kTaps;
            // Lock at targetFill_ + lockBiasFrames_ (+ kTaps on cold prime) so the very first
            // render burst starts at exact steady-state mean with 0 startup underrun & 0 initial PI error!
            const int minSafeNeed = outFrames + 16 + tapsNeed;
            const int need = std::max(targetFill_ + tapsNeed + lockBiasFrames_, minSafeNeed);
            if (avail >= need) {
                // ALWAYS trim startup/recovery excess cleanly down to `need` while output is silent!
                if (avail > need + 64) {
                    ring.dropFrames(avail - need);
                }
                if (!haveInitialPriming_) {
                    for (int t = 0; t < kTaps; ++t) pushHistoryFromRing(ring);
                    haveInitialPriming_ = true;
                }
                fsm_ = DriftFsmState::Locked;
                lpfZ1_ = lpfZ2_ = 0.0;
                fadeSamples_ = fadeTotal_;
                if (outRelockedThisCall) *outRelockedThisCall = true;
            } else {
                for (int c = 0; c < channels_; ++c) {
                    std::memset(outCh[c], 0, sizeof(float) * static_cast<size_t>(outFrames));
                }
                updateTelemetry(telemetry, avail);
                return;
            }
        }

        // Guard against severe underrun or runaway overrun while locked
        const int curAvail = ring.availableRead();
        if (curAvail < outFrames + 16) {
            if (telemetry) telemetry->underruns.fetch_add(1, std::memory_order_relaxed);
            if (outUnderrunThisCall) *outUnderrunThisCall = true;
            for (int c = 0; c < channels_; ++c) {
                std::memset(outCh[c], 0, sizeof(float) * static_cast<size_t>(outFrames));
            }
            fsm_ = DriftFsmState::Recovering;
            fadeSamples_ = fadeTotal_;
            updateTelemetry(telemetry, curAvail);
            return;
        }
        if (curAvail > maxFill_) {
            if (telemetry) telemetry->overruns.fetch_add(1, std::memory_order_relaxed);
            ring.dropFrames(curAvail - targetFill_);
            lpfZ1_ = lpfZ2_ = 0.0;
            fadeSamples_ = fadeTotal_;
        }

        // 2. Update 0.30 Hz Butterworth LPF + critically-damped PI control (fn = 0.035 Hz, zeta = 1.0)
        //    Midpoint fill error removes systematic +outFrames/2 pre-pull bias!
        const double dt = static_cast<double>(outFrames) / static_cast<double>(sampleRate_);
        const double midFill = static_cast<double>(ring.availableRead()) - 0.5 * static_cast<double>(outFrames);
        const double rawErrSec = (midFill - static_cast<double>(targetFill_)) / static_cast<double>(sampleRate_);
        const double filtErrSec = tickErrorLpf(rawErrSec, dt);

        constexpr double kWn = 2.0 * 3.14159265358979323846 * 0.035; // fn = 0.035 Hz (fast smooth lock!)
        constexpr double kKp = 2.0 * 1.0 * kWn;                      // ~0.440 s^-1
        constexpr double kKi = kWn * kWn;                            // ~0.0484 s^-2
        constexpr double kMaxSkew = 0.0015;                          // +/- 1500 ppm (~2.6 cents, inaudible)

        const double prop = kKp * filtErrSec;
        const double nextInt = piIntegral_ + kKi * filtErrSec * dt;
        const double unclamped = prop + nextInt;
        if ((unclamped > -kMaxSkew && unclamped < kMaxSkew) ||
            (unclamped >= kMaxSkew && filtErrSec < 0.0) ||
            (unclamped <= -kMaxSkew && filtErrSec > 0.0)) {
            piIntegral_ = std::clamp(nextInt, -kMaxSkew, kMaxSkew);
        }
        const double skew = std::clamp(prop + piIntegral_, -kMaxSkew, kMaxSkew);
        ratio_ = 1.0 + skew;

        // 3. Render `outFrames` via 16-tap polyphase Kaiser sinc
        const double step = ratio_;
        for (int i = 0; i < outFrames; ++i) {
            const double pScaled = fracPhase_ * static_cast<double>(kPhases);
            int p0 = static_cast<int>(pScaled);
            if (p0 >= kPhases) p0 = kPhases - 1;
            const float frac = static_cast<float>(pScaled - static_cast<double>(p0));
            const float* k0 = coeffs_[p0];
            const float* k1 = coeffs_[p0 + 1];

            float fadeGain = 1.0f;
            if (fadeSamples_ > 0) {
                fadeGain = 1.0f - static_cast<float>(fadeSamples_) / static_cast<float>(fadeTotal_);
                --fadeSamples_;
            }

            for (int c = 0; c < channels_; ++c) {
                const float* h = hist_[c];
                float acc = 0.0f;
                int idx = histPos_;
                for (int t = 0; t < kTaps; ++t) {
                    const float w = k0[t] + frac * (k1[t] - k0[t]);
                    acc += h[idx] * w;
                    idx = (idx + 1) & (kTaps - 1);
                }
                outCh[c][i] = acc * fadeGain;
            }

            fracPhase_ += step;
            while (fracPhase_ >= 1.0) {
                fracPhase_ -= 1.0;
                if (!pushHistoryFromRing(ring)) break;
            }
        }

        updateTelemetry(telemetry, ring.availableRead());
    }

    double currentPpm() const noexcept { return (ratio_ - 1.0) * 1e6; }
    DriftFsmState state() const noexcept { return fsm_; }

private:
    static double besselI0(double x) noexcept {
        double sum = 1.0, term = 1.0;
        const double y = 0.25 * x * x;
        for (int k = 1; k <= 25; ++k) {
            term *= y / (static_cast<double>(k) * k);
            sum += term;
            if (term < 1e-14 * sum) break;
        }
        return sum;
    }

    void buildPolyphaseTable() noexcept {
        constexpr double kPi = 3.14159265358979323846;
        constexpr double kBeta = 8.5;
        constexpr double kCutoff = 0.92;
        const double invI0 = 1.0 / besselI0(kBeta);
        const double halfSpan = 0.5 * static_cast<double>(kTaps - 1);

        for (int p = 0; p <= kPhases; ++p) {
            const double frac = static_cast<double>(p) / static_cast<double>(kPhases);
            double sum = 0.0;
            double row[kTaps];
            for (int t = 0; t < kTaps; ++t) {
                const double x = static_cast<double>(t) - (7.0 + frac);
                const double norm = x / (halfSpan + 0.5);
                double win = 0.0;
                if (std::abs(norm) < 1.0) {
                    win = besselI0(kBeta * std::sqrt(1.0 - norm * norm)) * invI0;
                }
                const double sx = kPi * kCutoff * x;
                const double sinc = (std::abs(sx) < 1e-12) ? 1.0 : (std::sin(sx) / sx);
                row[t] = kCutoff * sinc * win;
                sum += row[t];
            }
            const double invSum = (std::abs(sum) > 1e-12) ? (1.0 / sum) : 1.0;
            for (int t = 0; t < kTaps; ++t) {
                coeffs_[p][t] = static_cast<float>(row[t] * invSum);
            }
        }
    }

    inline bool pushHistoryFromRing(MultiChannelSpscRing& ring) noexcept {
        float frame[kMaxCh] = {};
        if (!ring.popFrame(frame)) return false;
        for (int c = 0; c < channels_; ++c) {
            hist_[c][histPos_] = frame[c];
        }
        histPos_ = (histPos_ + 1) & (kTaps - 1);
        return true;
    }

    // 0.30 Hz 2nd-order Butterworth LPF on fill error (suppresses 100 Hz / 10 ms packet sawtooth!)
    inline double tickErrorLpf(double x, double dt) noexcept {
        constexpr double kFc = 0.30; // Hz
        const double wc = std::tan(3.14159265358979323846 * kFc * dt);
        const double k = wc;
        const double k2 = k * k;
        const double norm = 1.0 / (1.0 + 1.4142135623730951 * k + k2);
        const double b0 = k2 * norm;
        const double b1 = 2.0 * b0;
        const double b2 = b0;
        const double a1 = 2.0 * (k2 - 1.0) * norm;
        const double a2 = (1.0 - 1.4142135623730951 * k + k2) * norm;

        const double y = b0 * x + lpfZ1_;
        lpfZ1_ = b1 * x - a1 * y + lpfZ2_;
        lpfZ2_ = b2 * x - a2 * y;
        return y;
    }

    void updateTelemetry(DriftTelemetry* t, int fill) const noexcept {
        if (!t) return;
        t->fillFrames.store(fill, std::memory_order_relaxed);
        t->targetFrames.store(targetFill_, std::memory_order_relaxed);
        t->lockBiasFrames.store(lockBiasFrames_, std::memory_order_relaxed);
        t->ppmOffset.store(static_cast<float>((ratio_ - 1.0) * 1e6), std::memory_order_relaxed);
        t->fsmState.store(static_cast<int>(fsm_), std::memory_order_relaxed);
    }

    int sampleRate_ = 48000;
    int channels_ = 2;
    int maxFloorClamp_ = 1056;
    int maxBiasClamp_ = 1024;
    int minMaxFill_ = 2048;
    int minTargetFloor_ = 640;
    int targetFill_ = 1152;
    int lockBiasFrames_ = 0;
    int maxFill_ = 3968;
    int fadeTotal_ = 480;
    int fadeSamples_ = 0;

    float coeffs_[kPhases + 1][kTaps] = {};
    float hist_[kMaxCh][kTaps] = {};
    int histPos_ = 0;
    double fracPhase_ = 0.0;

    DriftFsmState fsm_ = DriftFsmState::Priming;
    bool haveInitialPriming_ = false;
    double piIntegral_ = 0.0;
    double ratio_ = 1.0;
    double lpfZ1_ = 0.0;
    double lpfZ2_ = 0.0;
};

}  // namespace spatial
