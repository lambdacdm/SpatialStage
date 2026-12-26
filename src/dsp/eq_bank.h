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

    void prepare(double sampleRate);
    void reset() noexcept;

    // Update coefficients from SpatialParams (zero heap allocations!).
    // Returns computed Auto-Preamp in dB (<= 0.0 dB).
    float updateFromParams(const SpatialParams& params) noexcept;

    // Update coefficients from dedicated post-binaural 2ch Headphone Calibration EQ params.
    // Preserves authentic AutoEq Q without clamping HF driver-dip fills; supports explicit effectiveEnabled
    // and snapPreamp (eliminates transient overshoot when crossfading an incoming calibration bank!).
    float updateFromHpCalParams(const SpatialParams& params) noexcept;
    float updateFromHpCalParams(const SpatialParams& params, bool effectiveEnabled, bool snapPreamp = false) noexcept;

    // Process stereo or multichannel buffers in-place (zero RT allocations).
    void process(float* const* chBufs, int numCh, int numSamples) noexcept;

    // Parse an Equalizer APO / AutoEq / squig.link ParametricEQ .txt string into SpatialParams.
    // Returns number of active bands parsed.
    static int parseAutoEqText(const std::string& text, SpatialParams& dstParams);

    // Evaluate combined magnitude response (dB) at `freqHz` for UI plotting.
    float evalMagnitudeDb(float freqHz) const noexcept;

private:
    struct SvfCoeffs {
        bool active = false;
        double a1 = 0.0, a2 = 0.0, a3 = 0.0;
        double m0 = 1.0, m1 = 0.0, m2 = 0.0;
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

    void makeSvf(SvfCoeffs& c, int type, float freqHz, float gainDb, float q) const noexcept;
    void computeAutoPreamp() noexcept;

    double sampleRate_ = 48000.0;
    bool enabled_ = false;
    bool anyActive_ = false;
    int numActive_ = 0;
    float autoPreampGain_ = 1.0f;
    float autoPreampDb_ = 0.0f;
    float smoothPreamp_ = 1.0f;
    float preampAlpha_ = 0.00208f;
    uint64_t lastParamHash_ = 0;
    bool hashValid_ = false;

    std::array<SvfCoeffs, kMaxSections> sections_{};
    std::array<std::array<SvfState, kMaxSections>, 8> state_{};
};

}  // namespace spatial
