#pragma once

#include <cstdint>

#include "dsp/obr_pool.h"

namespace spatial::obr_cal {

#pragma pack(push, 1)
struct BakedRoomCalPod {
    float autoSideDeg;
    float autoRearDeg;
    float frontalLowFreqGain;
    float frontalVocalGain;
    float wDf[RoomHrirCal::kCalBins];
    float binauralGram[16][16];
};

struct BakedObrSrCal {
    int32_t sampleRate;
    int32_t measuredPeakDelay;
    int32_t measuredLowFreqDelay;
    float ref3OAEnergy[3];
    BakedRoomCalPod rooms[3];
};
#pragma pack(pop)

static_assert(sizeof(BakedObrSrCal) == 27732u, "BakedObrSrCal layout mismatch");

// Returns true and fills `out` with 0-ULP bit-exact IEEE-754 OBR KU100 calibration
// for standard sample rates {44100, 48000, 88200, 96000, 176400, 192000} Hz.
// Returns false for non-table sample rates (caller falls back to dynamic derivation).
bool lookupBakedCalibration(int sampleRate, BakedObrSrCal& out) noexcept;

}  // namespace spatial::obr_cal
