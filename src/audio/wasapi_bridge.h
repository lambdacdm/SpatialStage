#pragma once

#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>

#include "audio/bridge_low_latency.h"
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
    std::atomic<int> renderBufferFrames{480};
    std::atomic<int> renderRawMode{0};
    std::atomic<int> activeProfile{0};              // BridgeLatencyProfile
    std::atomic<int> exclusiveActive{0};            // 1 when physical DAC is running WASAPI Exclusive Mode
    std::atomic<int> exclusiveFallbackReason{1};    // ExclusiveFallbackReason (1 = NotRequested)
    std::atomic<int32_t> exclusiveLastHr{0};        // Last HRESULT from Exclusive probe/init for diagnostics
    std::atomic<int> activeOutputFormat{0};         // BridgeOutputFormat
    std::atomic<int> exclusiveHardwareVolume{1};    // 1 if DAC supports HW volume+mute
    std::atomic<int> exclusiveUsesSoftwareVolume{0};// 1 if bridge applies smoothed SW volume/mute in Exclusive
    std::atomic<int> keepaliveLowPeriodActive{0};   // 1 if virtual sink EVENTCALLBACK minP keepalive is active
    std::atomic<float> ringTargetMs{0.0f};
    std::atomic<float> stagingMs{0.0f};
    std::atomic<float> dspAlgoMs{0.0f};
    std::atomic<float> renderBufferMs{0.0f};
    std::atomic<float> captureLoopbackMs{0.0f};
    std::atomic<float> totalBridgeLatencyMs{0.0f};
    std::atomic<float> totalLatencyMs{0.0f};        // Honest end-to-end latency (bridge + capture loopback)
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

    // Switch bridge latency profile (Standard / LowLatency / ExclusiveLowLatency).
    // Default is Standard (100% identical to original behavior). Triggers a clean reconnect if running.
    void setLatencyProfile(BridgeLatencyProfile profile);
    BridgeLatencyProfile latencyProfile() const noexcept {
        return static_cast<BridgeLatencyProfile>(requestedProfile_.load(std::memory_order_acquire));
    }

    // External safety gate for Exclusive Mode (e.g., set false when Discord/WeChat or non-routed apps
    // occupy the physical DAC). When false, ExclusiveLowLatency automatically demotes to Shared LowLatency.
    void setExclusiveAllowed(bool allowed);
    bool exclusiveAllowed() const noexcept { return exclusiveAllowed_.load(std::memory_order_acquire); }

    // Software volume/mute scalar applied ONLY in Exclusive Mode when physical DAC lacks HW volume/mute
    // (prevents 0 dBFS ear-blast when Windows taskbar volume/mute is bypassed by Exclusive Mode!).
    void setSoftwareVolume(float linearGain, bool muted) noexcept {
        swVolumeGain_.store(std::clamp(linearGain, 0.0f, 1.0f), std::memory_order_relaxed);
        swVolumeMuted_.store(muted, std::memory_order_relaxed);
    }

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
    std::atomic<bool> captureReconnectRequested_{false};
    std::atomic<bool> renderReconnectRequested_{false};
    std::atomic<bool> pausedForUnplug_{false};
    std::atomic<bool> captureDiscontinuity_{false};
    std::atomic<int> requestedProfile_{static_cast<int>(BridgeLatencyProfile::Standard)};
    std::atomic<bool> exclusiveAllowed_{true};
    std::atomic<float> swVolumeGain_{1.0f};
    std::atomic<bool> swVolumeMuted_{false};
    std::atomic<uint32_t> capturePeriodEpoch_{0};
    std::atomic<int64_t> lastCapturePushUs_{0};
    void* stopEvent_ = nullptr; // Manual-reset Win32 event for instant <1 ms stop()!

    MultiChannelSpscRing spscRing_;
    KaiserDriftResampler resampler_;

    std::thread captureThread_;
    std::thread renderThread_;
};

}  // namespace spatial
