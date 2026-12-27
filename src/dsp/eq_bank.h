#pragma once

#include <array>
#include <string>
#include <vector>

#include "dsp/spatial_types.h"

namespace spatial {

// Unconditionally stable Cytomic/Zavalishin TPT SVF 10-band Graphic EQ +
// Bass/Treble shelves + Equalizer APO / AutoEq .txt PEQ importer.
// - Linear dB Strength scaling (never parallel wet/dry mix -> zero phase comb!)
// - Exact automatic negative Auto-Preamp scanning 20 Hz .. 20 kHz (prevents clipping).
class EqBank {
public:
    static constexpr int kMaxSections = 18; // 10 graphic (or 16 custom) + 2 macro shelves
    static constexpr int kLoudnessGridPoints = 128;

    EqBank() noexcept = default;

    void prepare(double sampleRate);
    void reset() noexcept;

    // Update coefficients from SpatialParams (zero heap allocations!).
    // Returns net applied preamp in dB (anti-clipping auto-preamp + user eqUserPreampDb).
    float updateFromParams(const SpatialParams& params) noexcept;

    // Update coefficients from dedicated post-binaural 2ch Headphone Calibration EQ params.
    // Preserves authentic AutoEq Q without clamping HF driver-dip fills; applies Music-Weighted
    // BS.1770-4 Equal-Loudness Compensation + soft peak-headroom guard + user hpCalUserPreampDb.
    float updateFromHpCalParams(const SpatialParams& params) noexcept;
    float updateFromHpCalParams(const SpatialParams& params, bool effectiveEnabled, bool snapPreamp = false,
                                bool useExternalPreamp = false, float externalPreampDb = 0.0f) noexcept;

    // Fixed 1:1 16-slot clickless PEQ updater shared by both Headphone Calibration & Scene Flavor EQ!
    float updateFromPeqSlots(const PeqBandSpec* bands, int count, float strength,
                             float userPreampDb, bool effectiveEnabled, bool snapPreamp = false,
                             bool useExternalPreamp = false, float externalPreampDb = 0.0f) noexcept;

    // Process stereo or multichannel buffers in-place (zero RT allocations).
    void process(float* const* chBufs, int numCh, int numSamples) noexcept;

    // Parse an Equalizer APO / AutoEq / squig.link ParametricEQ .txt string into SpatialParams.
    // Returns number of active bands parsed.
    static int parseAutoEqText(const std::string& text, SpatialParams& dstParams);

    // Evaluate combined magnitude response (dB) at `freqHz` for UI plotting.
    float evalMagnitudeDb(float freqHz) const noexcept;

    // Pure-CPU deterministic helper so UI plots report exact RT equal-loudness & user preamp even when idle!
    static void computeHpCalPreampBreakdown(const SpatialParams& params, double sampleRate,
                                            float& outAutoLoudnessDb, float& outTotalPreampDb) noexcept;
    static void computePeqSlotsPreampBreakdown(const PeqBandSpec* bands, int count,
                                               float strength, float userPreampDb, double sampleRate,
                                               float& outAutoLoudnessDb, float& outTotalPreampDb) noexcept;
    // Unified single-pass equal-loudness + net-peak preamp across two cascaded PEQ banks (0 RT heap allocs, small stack).
    // Canonical order: bandsA (Flavor) then bandsB (Headphone) — shared 1:1 between RT DSP and UI!
    static void computeCombinedPeqPreampBreakdown(const PeqBandSpec* bandsA, int countA, float strengthA,
                                                  const PeqBandSpec* bandsB, int countB, float strengthB,
                                                  float userPreampDb, double sampleRate,
                                                  float& outAutoLoudnessDb, float& outTotalPreampDb) noexcept;

    float lastAutoBasePreampDb() const noexcept { return autoBasePreampDb_; }
    float lastTotalPreampDb() const noexcept { return autoPreampDb_; }
    bool isBitExactBypassed() const noexcept {
        return !enabled_ && !anyRunning_ && std::abs(smoothPreamp_ - 1.0f) < 1e-6f;
    }

private:
    struct SvfCoeffs {
        bool active = false;      // Target active flag (for analytical magnitude/preamp eval)
        bool running = false;     // Live RT flag (stays true while smoothly fading to unity -> zero clicks!)
        bool settled = true;      // True when smoothed c* == target t* (0% extra steady-state CPU!)
        double a1 = 0.0, a2 = 0.0, a3 = 0.0;
        double m0 = 1.0, m1 = 0.0, m2 = 0.0;
        // Analytical target bilinear parameters
        double g = 0.0;
        double k = 1.0;
        double tM0 = 1.0, tM1 = 0.0, tM2 = 0.0;
        // Live smoothed bilinear parameters (geometric g smoothing + linear k/m smoothing!)
        double cG = 0.0;
        double cK = 1.0;
        // Raw spec for analytical magnitude plotting
        int type = 0; // 0=PK, 1=LSC, 2=HSC
        float freqHz = 1000.0f;
        float gainDb = 0.0f;
        float q = 1.0f;
    };

    struct SvfState {
        double ic1eq = 0.0;
        double ic2eq = 0.0;
        void reset() noexcept { ic1eq = ic2eq = 0.0; }
    };

    struct SvfMagEval {
        double g = 0.0;
        double k = 1.0;
        double tM0 = 1.0, tM1 = 0.0, tM2 = 0.0;
        float freqHz = 1000.0f;
        bool active = false;
    };

    struct LoudnessGrid {
        std::array<double, kLoudnessGridPoints> tanHalf{};
        std::array<double, kLoudnessGridPoints> weights{};
    };

    static LoudnessGrid buildLoudnessGrid(double sampleRate) noexcept;
    static const LoudnessGrid* getLoudnessGrid(double sampleRate, LoudnessGrid& stackFallback) noexcept;
    static const LoudnessGrid* getCachedStdLoudnessGrid(double sampleRate) noexcept;
    static void makeSvfStatic(SvfCoeffs& c, int type, float freqHz, float gainDb, float q,
                              double sampleRate, bool snap) noexcept;
    static void makeSvfMagEvalStatic(SvfMagEval& c, int type, float freqHz, float gainDb, float q,
                                     double sampleRate) noexcept;
    static double evalSectionsMagSqAtTanHalf(const SvfCoeffs* sections, int numSections,
                                             double tanHalf) noexcept;
    static double evalMagEvalsMagSqAtTanHalf(const SvfMagEval* sections, int numSections,
                                             double tanHalf) noexcept;
    static void evalHpCalLoudnessPreamp(const SvfCoeffs* sections, int numSections, bool anyActive,
                                        double sampleRate, float userPreampDb,
                                        float& outBaseDb, float& outTotalDb) noexcept;
    static void evalMagEvalsLoudnessPreamp(const SvfMagEval* sections, int numSections, bool anyActive,
                                           double sampleRate, float userPreampDb,
                                           float& outBaseDb, float& outTotalDb) noexcept;

    void makeSvf(SvfCoeffs& c, int type, float freqHz, float gainDb, float q, bool snap) const noexcept;
    void makeSvfUnityTarget(SvfCoeffs& c, bool snap) const noexcept;
    void rebuildActiveList() noexcept;
    double evalMagSqAtTanHalf(double tanHalf) const noexcept;
    void computeAutoPreamp(float userPreampDb) noexcept;
    void computeHpCalLoudnessPreamp(float userPreampDb) noexcept;

    double sampleRate_ = 48000.0;
    bool enabled_ = false;
    bool anyActive_ = false;
    bool anyRunning_ = false;
    bool allSettled_ = true;
    bool preampSettled_ = true;
    int numActive_ = 0;
    int activeCount_ = 0;
    float autoPreampGain_ = 1.0f;
    float autoPreampDb_ = 0.0f;      // Total net preamp (base auto + user manual Preamp)
    float autoBasePreampDb_ = 0.0f;  // Pure automatic component (peak headroom or equal-loudness)
    float smoothPreamp_ = 1.0f;
    float preampAlpha_ = 0.00208f;
    double coeffAlpha_ = 0.00208;    // 8 ms coefficient glide for clickless Pro-Q drag
    uint64_t lastParamHash_ = 0;
    bool hashValid_ = false;

    std::array<int, kMaxSections> activeList_{};
    std::array<SvfCoeffs, kMaxSections> sections_{};
    std::array<std::array<SvfState, kMaxSections>, 8> state_{};
};

}  // namespace spatial
