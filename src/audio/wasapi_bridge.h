#pragma once

#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>

#include "audio/audio_transport.h"
#include "dsp/spatial_engine.h"

namespace spatial {

// 2-Thread Real-Time WASAPI Audio Bridge:
//   Thread 1: Loopback Capture (48 kHz AUTOCONVERTPCM) + Silent Keepalive Render Client on Virtual Sink
//   Thread 2: Event-Driven Physical Output (IAudioClient3 minPeriod + RAW + 48 kHz AUTOCONVERTPCM)
//             running KaiserDriftResampler + SpatialEngine::processBlock() INLINE!
// Zero 3rd DSP thread (eliminates an entire buffer period of unnecessary latency & jitter).
class WasapiBridge final : public IAudioTransport {
public:
    explicit WasapiBridge(SpatialEngine& engine);
    ~WasapiBridge() override;

    WasapiBridge(const WasapiBridge&) = delete;
    WasapiBridge& operator=(const WasapiBridge&) = delete;

    // Start (or restart) streaming from `virtualSinkId` to `physicalOutputId`.
    // Enforces hard self-loop & virtual-output blocklist invariants!
    bool start(const std::wstring& virtualSinkId, const std::wstring& physicalOutputId,
               OutputTarget outputTarget = OutputTarget::Headphones) override;

    void signalStop() noexcept override;
    void stop() override;

    // Trigger clean reconnect (e.g., after hot-plug DAC replug or WM_POWERBROADCAST resume).
    void requestReconnect() override;

    // Pause output temporarily when preferred physical DAC is unplugged.
    void pauseForUnplug() override;

    // Switch bridge latency profile (Standard / LowLatency / ExclusiveLowLatency).
    // Default is Standard (100% identical to original behavior). Triggers a clean reconnect if running.
    void setLatencyProfile(BridgeLatencyProfile profile) override;
    BridgeLatencyProfile latencyProfile() const noexcept override {
        return static_cast<BridgeLatencyProfile>(requestedProfile_.load(std::memory_order_acquire));
    }

    // External safety gate for Exclusive Mode (e.g., set false when Discord/WeChat or non-routed apps
    // occupy the physical DAC). When false, ExclusiveLowLatency automatically demotes to Shared LowLatency.
    void setExclusiveAllowed(bool allowed) override;
    bool exclusiveAllowed() const noexcept { return exclusiveAllowed_.load(std::memory_order_acquire); }

    // Software volume/mute scalar applied ONLY in Exclusive Mode when physical DAC lacks HW volume/mute
    // (prevents 0 dBFS ear-blast when Windows taskbar volume/mute is bypassed by Exclusive Mode!).
    void setSoftwareVolume(float linearGain, bool muted) noexcept {
        swVolumeGain_.store(std::clamp(linearGain, 0.0f, 1.0f), std::memory_order_relaxed);
        swVolumeMuted_.store(muted, std::memory_order_relaxed);
    }

    bool isRunning() const noexcept override {
        const auto s = static_cast<BridgeState>(telemetry_.state.load(std::memory_order_relaxed));
        return s == BridgeState::Running || s == BridgeState::Starting;
    }

    const BridgeTelemetry& telemetry() const noexcept override { return telemetry_; }
    std::string lastError() const;

    std::wstring currentVirtualId() const;
    std::wstring currentPhysicalId() const;

private:
    void captureThreadMain();
    void renderThreadMain();
    void setError(const std::string& msg);
    bool waitInterruptible(uint32_t ms) const noexcept;

    SpatialEngine& engine_;
    BridgeTelemetry telemetry_;

    mutable std::mutex cfgMu_;
    std::wstring virtualId_;
    std::wstring physicalId_;
    OutputTarget outputTarget_ = OutputTarget::Headphones;
    int bridgeSampleRate_ = 48000;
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
