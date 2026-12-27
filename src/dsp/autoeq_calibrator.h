#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <string_view>

#include "dsp/spatial_types.h"

namespace spatial {

enum class HeadphoneFormFactor : uint8_t {
    OverEar = 0,
    OnEar   = 1,
    InEar   = 2,
    Earbud  = 3
};

enum class AutoEqTargetMode : int {
    Hd650Reference   = 0, // Recommended for Spatial Surround (OE: same-rig HD 650 + <90Hz sub-bass guard; IE: DF/JM-1 neutral)
    Harman           = 1, // AutoEq native Harman consumer preference shelf (+6 dB OE / +8 dB IE)
    FlatDiffuseField = 2, // Pure Diffuse Field studio monitor reference (strips full authored Harman bass shelf)
    // Backward-compatible aliases for existing tests
    NaturalBalanced  = 0,
    FullBass         = 1
};

struct RawAutoEqProfile {
    std::array<PeqBandSpec, kMaxCustomPeqBands> bands{};
    int bandCount = 0;
    float preampDb = 0.0f;
    HeadphoneFormFactor formFactor = HeadphoneFormFactor::OverEar;
    float targetBassDb = 6.0f; // AutoEq authored 105 Hz Q=0.70 bass shelf gain (6.0 OE, 8.0 IE, 6.5 B&K 5128/4620)
};

struct AutoEqCalibrateOptions {
    AutoEqTargetMode targetMode = AutoEqTargetMode::NaturalBalanced;
    bool protectSpatialHf = true;   // Default ON: smooth taper 4.5->7.5 kHz to 0 dB + fc <= 4.5 kHz
    bool keepSubBass      = true;   // Default ON: one-sided <90 Hz sub-bass roll-off guard
    double targetSampleRate = 48000.0;
};

struct AutoEqFitResult {
    static constexpr int kGridPoints = 256;

    std::array<PeqBandSpec, kMaxCustomPeqBands> bands{};
    int bandCount = 0;
    float rmsErrorDb = 0.0f;
    float maxErrorDb = 0.0f;
    bool usedSameRigHd650 = false;
    bool isIdentityZero = false;
    std::array<float, kGridPoints> targetCurveDb{};
    std::array<float, kGridPoints> fittedCurveDb{};
};

struct AutoEqParseResult {
    bool ok = false;
    bool isCurveOnly = false; // true for GraphicEQ: or valid 2-col EQ delta curve
    RawAutoEqProfile raw{};
    std::array<float, AutoEqFitResult::kGridPoints> curveDb{};
    int skippedUnsupported = 0;
    int truncatedBands = 0;
    std::string warningMsg;
    std::string errorMsg;
};

class AutoEqCalibrator {
public:
    static constexpr int kGridPoints = AutoEqFitResult::kGridPoints;
    static constexpr double kMinFreqHz = 20.0;
    static constexpr double kMaxFreqHz = 20000.0;

    // Log-spaced frequency for grid index i in [0, kGridPoints).
    static double gridFreqHz(int idx) noexcept;

    // Exact Cytomic TPT SVF transfer magnitude (dB) matching EqBank::evalMagnitudeDb bit-for-bit.
    static double evalBandMagDb(const PeqBandSpec& b, double freqHz, double sampleRate) noexcept;
    static double evalBankMagDb(const PeqBandSpec* bands, int count, float strength,
                                double freqHz, double sampleRate) noexcept;

    // High-speed batch evaluators (precompute band coefficients once outside the frequency loop!).
    // Mathematically identical to evalBandMagDb / evalBankMagDb across all edge cases.
    static void evalBandMagDbBatch(const PeqBandSpec& b, const double* freqsHz, int numFreqs,
                                   double sampleRate, double* outDb) noexcept;
    static void evalBankMagDbBatch(const PeqBandSpec* bands, int count, float strength,
                                   const double* freqsHz, int numFreqs,
                                   double sampleRate, double* outDb) noexcept;
    // Ultra-fast UI log-grid evaluators (20 Hz..20 kHz, cached tan(pi*f/fs) per standard sample rate -> 0 pow/tan per point!).
    static void evalBandMagDbOnLogGrid(const PeqBandSpec& b, int numFreqs,
                                       double sampleRate, double* outDb) noexcept;
    static void evalBankMagDbOnLogGrid(const PeqBandSpec* bands, int count, float strength,
                                       int numFreqs, double sampleRate, double* outDb) noexcept;

    // Parse user-imported or clipboard-pasted EQ text (strictly off RT thread!).
    // Supports:
    //   - Equalizer APO / AutoEq / squig.link Filter lines (PK/PEQ/Modal, LSC/LS/LSQ, HSC/HS/HSQ, BW Oct, UTF-8/16LE BOM)
    //   - GraphicEQ: f1 g1; f2 g2; ... correction curves
    //   - 2-column Freq, dB correction curves (rejects raw SPL / uncompensated pinna-gain FR with helpful Chinese error)
    static AutoEqParseResult parseUserText(std::string_view text);

    // Core first-principles acoustic calibration + hardened low-Q <=8-band Levenberg-Marquardt refitter.
    // `sameRigHd650` MUST only be non-null when it comes from the exact same (source, rig) bucket.
    static AutoEqFitResult calibrate(const RawAutoEqProfile& hp,
                                     const RawAutoEqProfile* sameRigHd650,
                                     const AutoEqCalibrateOptions& opts);

    // Refit a pre-evaluated direct EQ curve (e.g., GraphicEQ: or validated 2-col EQ delta) into <=8 clean low-Q bands.
    static AutoEqFitResult calibrateDirectCurve(const std::array<float, kGridPoints>& rawDeltaDb,
                                                const AutoEqCalibrateOptions& opts);

    // Low-level LM refitter (exposed for deterministic unit tests).
    static AutoEqFitResult fitCurveToPeq(const std::array<float, kGridPoints>& targetDb,
                                         bool protectSpatialHf,
                                         double targetSampleRate);
};

}  // namespace spatial
