#pragma once

#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>

#include "audio/ring_buffer.h"
#include "dsp/spatial_engine.h"

namespace spatial {

enum class BridgeState : int {
    Stopped = 0,
    Starting = 1,
    Running = 2,
    DeviceLost = 3,
    Error = 4
};

struct BridgeTelemetry {
    std::atomic<int> state{0};
    std::atomic<int> captureChannels{2};
    std::atomic<int> renderChannels{2};
    std::atomic<int> capturePeriodFrames{480};
    std::atomic<int> renderPeriodFrames{480};
    std::atomic<int> renderRawMode{0};
    std::atomic<float> totalLatencyMs{0.0f};
    std::atomic<float> dspCpuPct{0.0f};
    std::atomic<uint64_t> capturePackets{0};
    std::atomic<uint64_t> renderCallbacks{0};
    std::atomic<uint64_t> deviceRecoveries{0};
    DriftTelemetry drift;
};

// 2-Thread Real-Time WASAPI Audio Bridge:
//   Thread 1: Loopback Capture (48 kHz AUTOCONVERTPCM) + Silent Keepalive Render Client on Virtual Sink
//   Thread 2: Event-Driven Physical Output (IAudioClient3 minPeriod + RAW + 48 kHz AUTOCONVERTPCM)
//             running KaiserDriftResampler + SpatialEngine::processBlock() INLINE!
// Zero 3rd DSP thread (eliminates an entire buffer period of unnecessary latency & jitter).
class WasapiBridge {
public:
    explicit WasapiBridge(SpatialEngine& engine);
    ~WasapiBridge();

    WasapiBridge(const WasapiBridge&) = delete;
    WasapiBridge& operator=(const WasapiBridge&) = delete;

    // Start (or restart) streaming from `virtualSinkId` to `physicalOutputId`.
    // Enforces hard self-loop & virtual-output blocklist invariants!
    bool start(const std::wstring& virtualSinkId, const std::wstring& physicalOutputId,
               OutputTarget outputTarget = OutputTarget::Headphones);

    void stop();

    // Trigger clean reconnect (e.g., after hot-plug DAC replug or WM_POWERBROADCAST resume).
    void requestReconnect();

    // Pause output temporarily when preferred physical DAC is unplugged.
    void pauseForUnplug();

    bool isRunning() const noexcept {
        const auto s = static_cast<BridgeState>(telemetry_.state.load(std::memory_order_relaxed));
        return s == BridgeState::Running || s == BridgeState::Starting;
    }

    const BridgeTelemetry& telemetry() const noexcept { return telemetry_; }
    std::string lastError() const;

    std::wstring currentVirtualId() const;
    std::wstring currentPhysicalId() const;

private:
    void captureThreadMain();
    void renderThreadMain();
    void setError(const std::string& msg);

    SpatialEngine& engine_;
    BridgeTelemetry telemetry_;

    mutable std::mutex cfgMu_;
    std::wstring virtualId_;
    std::wstring physicalId_;
    OutputTarget outputTarget_ = OutputTarget::Headphones;
    std::string lastError_;

    std::atomic<bool> stopRequested_{false};
    std::atomic<bool> reconnectRequested_{false};
    std::atomic<bool> pausedForUnplug_{false};
    std::atomic<bool> captureDiscontinuity_{false};
    void* stopEvent_ = nullptr; // Manual-reset Win32 event for instant <1 ms stop()!

    MultiChannelSpscRing spscRing_;
    KaiserDriftResampler resampler_;

    std::thread captureThread_;
    std::thread renderThread_;
};

}  // namespace spatial
