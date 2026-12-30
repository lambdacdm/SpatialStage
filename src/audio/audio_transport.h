#pragma once

#include <atomic>
#include <cstdint>
#include <string>

#include "audio/bridge_low_latency.h"
#include "audio/ring_buffer.h"
#include "dsp/spatial_types.h"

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
    std::atomic<int> activeSampleRate{48000};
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

// Razor-thin control-plane audio transport interface (ZERO virtual calls on RT audio threads).
// Thread-safety contract for implementations (WasapiBridge, future System-Level APO transport, mocks):
//   - setLatencyProfile(), latencyProfile(), setExclusiveAllowed(), isRunning(), and telemetry()
//     MUST be lock-free / thread-safe for concurrent STA GUI + MTA control-worker access.
//   - start(), stop(), requestReconnect(), and pauseForUnplug() are invoked sequentially by the
//     control worker (or teardown).
class IAudioTransport {
public:
    virtual ~IAudioTransport() = default;

    virtual bool start(const std::wstring& virtualSinkId,
                       const std::wstring& physicalOutputId,
                       OutputTarget outputTarget = OutputTarget::Headphones) = 0;
    // Non-blocking wake signal so audio threads begin releasing Shared/Exclusive streams immediately.
    virtual void signalStop() noexcept = 0;
    virtual void stop() = 0;
    virtual void requestReconnect() = 0;
    virtual void pauseForUnplug() = 0;

    virtual void setLatencyProfile(BridgeLatencyProfile profile) = 0;
    virtual BridgeLatencyProfile latencyProfile() const noexcept = 0;
    virtual void setExclusiveAllowed(bool allowed) = 0;

    virtual bool isRunning() const noexcept = 0;
    virtual const BridgeTelemetry& telemetry() const noexcept = 0;
};

}  // namespace spatial
