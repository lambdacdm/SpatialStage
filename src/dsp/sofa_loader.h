#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

struct MYSOFA_HRTF;

namespace spatial {

struct SofaMeasGeom {
    size_t idx = 0;
    double azDeg = 0.0;
    double elDeg = 0.0;
    double r = 0.0;
    std::array<double, 3> unit{ 1.0, 0.0, 0.0 };
};

// Single-pass RAII parsed AES69 SimpleFreeFieldHRIR SOFA container shared by
// Discrete71Convolver (Phase 1) and CustomSofa3OADecoder (Phase 2) so each file
// is HDF5-decompressed and coordinate-validated strictly ONCE.
struct ParsedSofaData {
    struct HrtfDeleter {
        void operator()(MYSOFA_HRTF* p) const noexcept;
    };

    bool ok = false;
    std::string errorMsg;

    std::unique_ptr<MYSOFA_HRTF, HrtfDeleter> hrtf;
    size_t M = 0;
    size_t N = 0;
    double rawSr = 48000.0;
    int origSrInt = 48000;
    int delayMode = 0; // 0 = none, 1 = global (I,R), 2 = per-measurement (M,R)

    double rShell = 1.0;
    std::vector<SofaMeasGeom> validMeas;
    std::vector<const SofaMeasGeom*> shellMeas; // pointers into validMeas on selected radius shell

    double readEarDelay(size_t mIdx, int ear) const noexcept;
    const float* earIrPtr(size_t mIdx, int ear) const noexcept;
};

// Parse & validate an AES69 SimpleFreeFieldHRIR .sofa buffer in memory (<= 64 MiB).
ParsedSofaData parseSofaFromMemory(const uint8_t* bytes, size_t size);

// Snap a floating-point sample rate within +-2 Hz of standard audio rates (22.05..192 kHz).
int snapSofaSampleRate(double rawSr) noexcept;

// Guard against coprime sample rates that inflate obr::Resampler polyphase tables.
int sanitizeResampleSourceRate(int origSrInt, int targetSr) noexcept;

}  // namespace spatial
