#pragma once

#include <algorithm>
#include <memory>

#include "dsp/spatial_types.h"
#include "obr/ambisonic_binaural_decoder/ambisonic_binaural_decoder.h"
#include "obr/ambisonic_binaural_decoder/fft_manager.h"
#include "obr/audio_buffer/audio_buffer.h"

namespace spatial {

// Unified, Zero-Lock, Zero-RT-Alloc 3-Profile 3OA Binaural Decoder Pool built directly
// on AOMedia OAR's authentic OBR v2 SH-HRIR/SH-BRIR assets + patched shared-FDL 2-IFFT decoder!
//
// Red-Team Hardened advantages:
//  - Total RAM @ 48 kHz: ~7.5 MiB for ALL THREE profiles (Direct, Ambient, Reverberant) combined!
//  - Zero `absl::Mutex` locking on the audio thread.
//  - Zero retained duplicate `sh_hrirs_L_/R_` after initialization.
//  - Mode & room switching is 100% allocation-free (uses ClearSignalState() + 10 ms crossfade).
//  - Static precomputed ACN/SN3D encoding matrices for Stereo20, Native 5.1, and Native 7.1
//    (automatically remapping Windows 7.1 RL/RR <-> IAMF SL/SR order!).
// Layer-3 Renderer-Only HRIR Calibration auto-derived once at prepare() from OBR SH-HRIR assets:
//  - autoSideDeg: frontal-hemisphere azimuth in [50..80 deg] maximizing ILD(1-8k) * |ITD| (~58-61 deg on KU100)
//  - autoRearDeg: rear-hemisphere azimuth in [105..145 deg] maximizing ILD(1-8k) * |ITD| * FB_diff (~120-122 deg on KU100)
//  - wDf[kCalBins]: textbook SN3D 3OA isotropic diffuse-field equalization W_DF(f) with C^1
//    smoothstep ramps to unity below 100-200 Hz (LR4 crossover lock) and above 18-22 kHz (96k safe)
//  - binauralGram[16][16]: pink (1/f * W_DF^2) weighted 150-6000 Hz binaural HRIR Gram matrix
//    normalized by G[0][0], enabling exact HRIR-coupled stretch equal-loudness (30..135 deg)
struct RoomHrirCal {
    static constexpr int kCalBins = 2049;
    float autoSideDeg = 58.0f;
    float autoRearDeg = 120.0f;
    float frontalLowFreqGain = 0.60f; // pol * |H_0(60 Hz)| matched to measuredLowFreqDelay()
    float frontalVocalGain = 0.60f;   // pink (1/f) 200-4000 Hz frontal 0-deg binaural RMS gain
    float wDf[kCalBins];
    float binauralGram[16][16];

    RoomHrirCal() noexcept {
        for (int i = 0; i < kCalBins; ++i) wDf[i] = 1.0f;
        for (int p = 0; p < 16; ++p)
            for (int q = 0; q < 16; ++q)
                binauralGram[p][q] = (p == q) ? 1.0f : 0.0f;
    }
};

class Obr3OAPool {
public:
    static constexpr int kNumSH = 16;

    Obr3OAPool() = default;
    ~Obr3OAPool() = default;

    Obr3OAPool(const Obr3OAPool&) = delete;
    Obr3OAPool& operator=(const Obr3OAPool&) = delete;

    bool prepare(int sampleRate, int blockSize, bool forceDynamicCalibration = false);

    int sampleRate() const noexcept { return sampleRate_; }
    int blockSize() const noexcept { return blockSize_; }
    int measuredDirectPeakDelay() const noexcept { return measuredPeakDelay_; }
    int measuredLowFreqDelay() const noexcept { return measuredLowFreqDelay_; }
    int profilePartitions(RoomProfile profile) const noexcept {
        const int idx = std::clamp(static_cast<int>(profile), 0, 2);
        return numPartitions_[idx];
    }
    const RoomHrirCal& roomCal(RoomProfile profile) const noexcept {
        const int idx = std::clamp(static_cast<int>(profile), 0, 2);
        return roomCal_[idx];
    }

    void clearProfileState(RoomProfile profile) noexcept;
    void clearAllStates() noexcept;

    // Decode a 16-channel ACN/SN3D 3OA block (length = blockSize_) through `profile`
    // into stereo planar `outL`, `outR` (accumulates if accumulate=true).
    void decode3OA(RoomProfile profile, const float* const* inSH16,
                   float* outL, float* outR, bool accumulate = false) noexcept;

    // Static SN3D encoders (exact bit-for-bit match to obr::AmbisonicEncoder):
    // Encode stereo pair at ±30 deg (VirtualStereo20) into 16-ch 3OA.
    void encodeStereoTo3OA(const float* inL, const float* inR,
                           float* const* outSH16, int numSamples,
                           bool accumulate = false) const noexcept;

    // Encode Windows 7.1 (L, R, C, LFE, RL, RR, SL, SR) into 16-ch 3OA with exact IAMF angles!
    // If `is51Layout=true`, maps ch4/5 to ±110 deg (5.1 surround) and ignores ch6/7.
    // If `skipLfe=true`, skips channel 3 (LFE) so dry LFE can bypass room BRIR cleanly.
    void encodeWindowsSurroundTo3OA(const float* const* winCh, int numCh,
                                    bool is51Layout, float* const* outSH16,
                                    int numSamples, bool skipLfe = false) const noexcept;

    // Helper: inject mono sub-bass (LR4_LP) into ACN 0 (W) of an existing 16-ch 3OA buffer.
    static void injectMonoSubToW(const float* lpL, const float* lpR,
                                 float* shW, int numSamples) noexcept;

    // Home Theater 5.1 / 7.1 max-rE 3OA speaker decoder (Windows channel order:
    //   5.1: FL(0), FR(1), C(2), LFE(3), RL/SL(4), RR/SR(5)
    //   7.1: FL(0), FR(1), C(2), LFE(3), RL(4), RR(5), SL(6), SR(7) )
    void decode3OAToSpeakers(const float* const* inSH16,
                             const float* subL, const float* subR,
                             float* const* outWinCh, int numOutCh,
                             int numSamples, bool lfeMinus10Db) const noexcept;

private:
    bool buildDecoder(int idx, const char* assetPrefix, bool deriveRoomCal);
    void buildEncodingMatrices();
    void measureDirectPeakDelay();

    int sampleRate_ = 48000;
    int blockSize_ = 256;
    int measuredPeakDelay_ = 104;
    int measuredLowFreqDelay_ = 79;

    std::unique_ptr<obr::FftManager> fftManager_;
    std::unique_ptr<obr::AmbisonicBinauralDecoder> decoders_[3]; // 0=Ambient, 1=Direct, 2=Reverberant
    int numPartitions_[3] = { 32, 2, 32 };
    RoomHrirCal roomCal_[3];
    double h0_60_re_[3] = {};
    double h0_60_im_[3] = {};

    // Pre-allocated OBR AudioBuffers (zero heap allocations during RT decode!)
    obr::AudioBuffer shInBuf_;
    obr::AudioBuffer binOutBuf_;

    // Precomputed static ACN/SN3D matrices:
    //  stereoMat_[2][16]  -> L(+30°), R(-30°)
    //  sur51Mat_[6][16]   -> FL(+30°), FR(-30°), C(0°), LFE(0°,-30°), SL(+110°), SR(-110°)
    //  sur71Mat_[8][16]   -> Win order: FL(+30°), FR(-30°), C(0°), LFE(0°,-30°), RL(+135°), RR(-135°), SL(+90°), SR(-90°)
    float stereoMat_[2][kNumSH] = {};
    float sur51Mat_[6][kNumSH]  = {};
    float sur71Mat_[8][kNumSH]  = {};

    // Precomputed max-rE 3OA horizontal speaker decoding matrices (Windows ch order)
    float dec51Mat_[6][kNumSH]  = {};
    float dec71Mat_[8][kNumSH]  = {};
};

}  // namespace spatial
