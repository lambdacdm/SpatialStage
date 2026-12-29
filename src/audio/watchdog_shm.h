#pragma once

#include <cstdint>

namespace spatial {

static constexpr uint32_t kWatchdogShmMagic = 0x53505354u; // "SPST"
static constexpr uint32_t kWatchdogShmVersion = 4;
static constexpr uint32_t kMaxWatchdogRoutes = 64;

struct WatchdogRouteEntry {
    uint32_t pid;
    uint32_t active;
    uint64_t creationTimeFileTime; // Verified before restoring to prevent PID reuse!
    wchar_t exeName[128];
    wchar_t appIdentity[260];      // Exact UWP AUMID or NT native image path (\Device\HarddiskVolumeX\...)
    wchar_t sinkGuid[48];          // Lowercase virtual-sink GUID for dead-PID registry scrub on crash!
};

struct WatchdogShmLayout {
    uint32_t magic;
    uint32_t version;
    uint32_t parentPid;
    volatile long cleanShutdown;    // 1 = parent cleanly restored everything; 0 = crash/kill!
    volatile long seqLock;          // Even = stable, odd = writer updating
    volatile long globalModeActive; // 1 = parent took over Windows Default Device; watchdog MUST restore!
    wchar_t originalDefaultConsoleId[128];
    wchar_t originalDefaultMultimediaId[128];
    uint32_t routeCount;
    WatchdogRouteEntry routes[kMaxWatchdogRoutes];
};

}  // namespace spatial
