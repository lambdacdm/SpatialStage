#pragma once

#include <atomic>
#include <functional>
#include <string>
#include <vector>

namespace spatial {

struct AudioEndpointInfo {
    std::wstring id;
    std::wstring friendlyName;
    bool isDefaultConsole = false;
    bool isDefaultMultimedia = false;
    bool isVirtualSink = false;
    bool loopbackVerified = true;   // True unless active loopback probe proved dead zeroes (e.g. closed VBMatrix)
    bool loopbackProbed = false;
    bool loopbackIsPostVolume = false;
    int channels = 2;
    int sampleRate = 48000;
    int minPeriodFrames = 480;
    int defPeriodFrames = 480;
    bool supportsRaw = false;
    bool sysFxDisabled = true;      // Accurately read from HKLM ...\FxProperties Disable_SysFx
    bool isMuted = false;
    float volumeScalar = 1.0f;
};

struct AudioPreflightReport {
    bool hasVirtualSink = false;
    bool virtualSinkPassesAudio = true;
    bool virtualSinkIsPostVolume = false;
    bool virtualSinkIs71 = false;
    bool virtualSinkWasMutedOrLow = false;
    bool vbMatrixOrVoicemeeterRunning = false;
    std::string runningRouterName;
    bool physicalHasSysFxEnabled = false;
    bool physicalIsMultichannel = false; // True if >= 6ch (Home Theater eligible)
    std::string preferredVirtualName;
    std::string preferredPhysicalName;
};

// Utility for WASAPI endpoint discovery, active loopback health probing,
// startup Audio Stack Pre-Flight Audit, Global Default-Device takeover + Volume Mirroring,
// and IMMNotificationClient hot-plug events.
class AudioDeviceManager {
public:
    AudioDeviceManager() = default;
    ~AudioDeviceManager();

    AudioDeviceManager(const AudioDeviceManager&) = delete;
    AudioDeviceManager& operator=(const AudioDeviceManager&) = delete;

    // Enumerate all active Render endpoints (requires COM initialized on calling thread).
    static std::vector<AudioEndpointInfo> enumerateRenderEndpoints();

    // Enumerate ALL virtual sink IDs including DISABLED & UNPLUGGED (used for WAL recovery & registry scrubbing).
    static std::vector<std::wstring> enumerateAllVirtualSinkIds();

    // Hard classifier: prevents virtual sinks from ever appearing as physical DAC output.
    static bool isVirtualAudioName(const std::wstring& friendlyName);

    // Active ~140 ms inaudible (-54 dBFS) 440 Hz loopback probe:
    //  - Proves whether the virtual sink actually passes audio through WASAPI Loopback
    //    (catches dead black-hole sinks like VBMatrix In 1 when VBMatrix.exe is closed!).
    //  - Also detects whether loopback is pre-volume (like Voicemeeter VAIO -> needs Volume Mirroring!)
    //    or post-volume.
    //  - Optional `cancelFlag` aborts within 2 ms during Windows shutdown/stop!
    static bool probeVirtualSinkLoopback(const std::wstring& endpointId,
                                         bool* outPassesAudio,
                                         bool* outIsPostVolume = nullptr,
                                         const std::atomic<bool>* cancelFlag = nullptr);

    // Pick best working virtual sink (probes candidates to reject dead black-hole sinks!).
    static std::wstring chooseBestVirtualSink(std::vector<AudioEndpointInfo>& endpoints,
                                              const std::atomic<bool>* cancelFlag = nullptr);

    // Pick best physical output (prefers default console if physical, else first physical).
    static std::wstring chooseBestPhysicalOutput(const std::vector<AudioEndpointInfo>& endpoints);

    // Ensure virtual sink is unmuted and at 100% volume (only used when NOT mirroring).
    static bool ensureSinkUnityVolume(const std::wstring& endpointId, bool* wasFixed = nullptr);

    // Set Windows Default Render Endpoint for eConsole & eMultimedia ONLY
    // (NEVER touches eCommunications so Discord/WeChat/Teams voice calls stay on headset!).
    static bool setDefaultRenderEndpoint(const std::wstring& endpointId);

    // Query current default render endpoints (eConsole & eMultimedia).
    static bool getDefaultRenderEndpoints(std::wstring& outConsoleId, std::wstring& outMultimediaId);

    // Run startup Audio Stack Pre-Flight Audit (reads real FxProperties Disable_SysFx!).
    static AudioPreflightReport runPreflightAudit(const std::vector<AudioEndpointInfo>& endpoints,
                                                  const std::wstring& selectedVirtualId,
                                                  const std::wstring& selectedPhysicalId);

    // Check if a given process executable (case-insensitive) is running.
    static bool isProcessRunning(const std::wstring& exeName);

    // Snapshot & restore default playback/recording endpoints (used around VB-Cable install).
    struct DefaultEndpointSnapshot {
        std::wstring defaultRenderId;
        std::wstring defaultCaptureId;
        bool valid = false;
    };
    static DefaultEndpointSnapshot captureDefaultSnapshot();
    static bool restoreDefaultSnapshot(const DefaultEndpointSnapshot& snap);

    // Register IMMNotificationClient hot-plug callback (invoked on Windows notification thread).
    using DeviceEventCallback = std::function<void(const std::wstring& deviceId, int eventType)>;
    // eventType: 0 = StateChanged/Removed, 1 = Added, 2 = DefaultChanged, 3 = Format/SpeakerPropertyChanged
    bool startHotplugMonitor(DeviceEventCallback cb);
    void stopHotplugMonitor();

    // Live Taskbar/Keyboard Volume & Mute Mirroring (Global Mode when sink loopback is pre-volume):
    // Mirrors volume/mute adjustments made on `virtualSinkId` directly onto `physicalOutputId`.
    bool startVolumeMirror(const std::wstring& virtualSinkId, const std::wstring& physicalOutputId);
    void stopVolumeMirror();

    // UTF-16 <-> UTF-8 helpers
    static std::string wideToUtf8(const std::wstring& w);
    static std::wstring utf8ToWide(const std::string& s);

private:
    struct Impl;
    Impl* impl_ = nullptr;
    struct VolMirrorImpl;
    VolMirrorImpl* volImpl_ = nullptr;
};

}  // namespace spatial
