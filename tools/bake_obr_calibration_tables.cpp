#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <vector>

#include "dsp/custom_sofa_3oa.h"
#include "dsp/obr_pool.h"
#include "dsp/spatial_types.h"

using namespace spatial;

namespace {

#pragma pack(push, 1)
struct RawRoomCalPod {
    float autoSideDeg;
    float autoRearDeg;
    float frontalLowFreqGain;
    float frontalVocalGain;
    float wDf[RoomHrirCal::kCalBins];
    float binauralGram[16][16];
};

struct RawSrCalPod {
    int32_t sampleRate;
    int32_t measuredPeakDelay;
    int32_t measuredLowFreqDelay;
    float ref3OAEnergy[3];
    RawRoomCalPod rooms[3];
};
#pragma pack(pop)

}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        std::fprintf(stderr, "Usage: bake_obr_calibration_tables <out_raw.bin>\n");
        return 1;
    }

    static constexpr int kStandardSrs[6] = { 44100, 48000, 88200, 96000, 176400, 192000 };
    static constexpr int kBlockSize = 256;

    std::ofstream out(argv[1], std::ios::binary | std::ios::trunc);
    if (!out.is_open()) {
        std::fprintf(stderr, "Failed to open output: %s\n", argv[1]);
        return 1;
    }

    const uint32_t count = 6;
    out.write(reinterpret_cast<const char*>(&count), sizeof(count));

    for (int sr : kStandardSrs) {
        Obr3OAPool pool;
        if (!pool.prepare(sr, kBlockSize, /*forceDynamicCalibration=*/true)) {
            std::fprintf(stderr, "Obr3OAPool::prepare(%d) failed!\n", sr);
            return 2;
        }

        RawSrCalPod pod{};
        pod.sampleRate = sr;
        pod.measuredPeakDelay = pool.measuredDirectPeakDelay();
        pod.measuredLowFreqDelay = pool.measuredLowFreqDelay();

        for (int r = 0; r < 3; ++r) {
            const auto& c = pool.roomCal(static_cast<RoomProfile>(r));
            pod.rooms[r].autoSideDeg = c.autoSideDeg;
            pod.rooms[r].autoRearDeg = c.autoRearDeg;
            pod.rooms[r].frontalLowFreqGain = c.frontalLowFreqGain;
            pod.rooms[r].frontalVocalGain = c.frontalVocalGain;
            std::memcpy(pod.rooms[r].wDf, c.wDf, sizeof(c.wDf));
            std::memcpy(pod.rooms[r].binauralGram, c.binauralGram, sizeof(c.binauralGram));
        }

        // Exact SpatialEngine::prepare unit-impulse BS.1770 3OA diffuse energy probe
        std::array<float, kBlockSize> impBlk{}, zeroBlk{}, oL{}, oR{};
        impBlk[0] = 1.0f;
        const float* inPtrs[16] = {};
        const int blocksRoom = std::clamp(static_cast<int>(std::ceil(0.180 * sr / kBlockSize)), 4, 160);
        const int blocksDirect = std::max(3, static_cast<int>(std::ceil(0.012 * sr / kBlockSize)) + 1);
        for (int r = 0; r < 3; ++r) {
            const auto rp = static_cast<RoomProfile>(r);
            const int nBlks = (rp == RoomProfile::Direct) ? blocksDirect : blocksRoom;
            std::array<std::vector<float>, 16> shL{}, shR{};
            for (int q = 0; q < 16; ++q) {
                shL[static_cast<size_t>(q)].assign(static_cast<size_t>(nBlks * kBlockSize), 0.0f);
                shR[static_cast<size_t>(q)].assign(static_cast<size_t>(nBlks * kBlockSize), 0.0f);
                pool.clearProfileState(rp);
                for (int b = 0; b < nBlks; ++b) {
                    for (int c = 0; c < 16; ++c) inPtrs[c] = (b == 0 && c == q) ? impBlk.data() : zeroBlk.data();
                    pool.decode3OA(rp, inPtrs, oL.data(), oR.data(), false);
                    std::memcpy(shL[static_cast<size_t>(q)].data() + static_cast<size_t>(b) * kBlockSize,
                                oL.data(), sizeof(float) * kBlockSize);
                    std::memcpy(shR[static_cast<size_t>(q)].data() + static_cast<size_t>(b) * kBlockSize,
                                oR.data(), sizeof(float) * kBlockSize);
                }
            }
            pod.ref3OAEnergy[r] = static_cast<float>(CustomSofa3OADecoder::measure3OABs1770DiffuseEnergy(shL, shR, sr));
        }

        out.write(reinterpret_cast<const char*>(&pod), sizeof(pod));
        std::printf("Baked %6d Hz: peak=%3d lf=%3d refE=[%.6f, %.6f, %.6f]\n",
                    sr, pod.measuredPeakDelay, pod.measuredLowFreqDelay,
                    pod.ref3OAEnergy[0], pod.ref3OAEnergy[1], pod.ref3OAEnergy[2]);
    }

    out.close();
    std::printf("Wrote %s (%zu bytes/SR)\n", argv[1], sizeof(RawSrCalPod));
    return 0;
}
