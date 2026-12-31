#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "dsp/sofa_loader.h"

namespace spatial {

struct CustomSofa3OACompileResult {
    bool ok = false;
    bool supports3OA = false;
    float sphereCoveragePct = 0.0f;
    double compileMs = 0.0;
    std::string reason;
};

// Immutable snapshot of a compiled dry 3OA MagLS ear model (built-in measured OR user 3D .sofa)
// safe to hand across threads to AdjustableRoom3OADecoder's background worker!
struct DryEar3OASnapshot {
    int sampleRate = 48000;
    int peakDelaySamples = 64;
    int lowFreqDelaySamples = 64;
    float directLowFreqGain = 0.60f;
    float directVocalGain = 0.60f;
    float sphereCoveragePct = 100.0f;
    std::array<std::vector<float>, 16> shL{};
    std::array<std::vector<float>, 16> shR{};
};

// Offline Native AES69 .sofa -> Dry 3OA MagLS Ear Model Compiler
//
// Architecture:
//  - Zero changes to Obr3OAPool (bit-exact 0.000e+00 parity when ObrDefault is active!).
//  - Stateless offline compiler handing immutable DryEar3OASnapshot to AdjustableRoom3OADecoder
//    (unifying built-in measured ears + user 3D .sofa across ListeningRoom / Cinema / Concert Hall!).
//  - Exact 16x24 Gauss-Legendre x Uniform-Azimuth full-sphere quadrature (Y^T W Y = diag(1/(2n+1)) to 1e-15).
//  - Un-extrapolated coverage gate (>= 65% sphere coverage, eigen ratio > 5e-4) + smooth missing-cap extrapolation.
//  - Schorkhuber 2018 + Hold 2019 MagLS with head-center delay alignment, target-phase blending (1.4-2.8 kHz),
//    strictly real Nyquist, shared L+R diffuse-field HF energy restoration, and BS.1770 loudness lock to OBR.
class CustomSofa3OADecoder {
public:
    static constexpr int kNumSH = 16;

    CustomSofa3OADecoder() = default;
    ~CustomSofa3OADecoder() = default;

    CustomSofa3OADecoder(const CustomSofa3OADecoder&) = delete;
    CustomSofa3OADecoder& operator=(const CustomSofa3OADecoder&) = delete;

    // Configure target sample rate & OBR BS.1770 3OA diffuse reference energies for {Ambient, Direct, Reverberant}.
    // Calling with a different sample rate invalidates any previously compiled custom 3OA cache.
    void prepare(int sampleRate, const float obrRef3OAEnergy[3]);

    // Compile dry 3OA MagLS base kernels from a pre-parsed SOFA (runs off RT thread under buildMu_).
    // If the SOFA lacks 3D spherical coverage (e.g., horizontal-only ring) or is a wet BRIR,
    // cleanly returns supports3OA=false without disturbing Discrete71Convolver.
    CustomSofa3OACompileResult compileFromParsedSofa(const ParsedSofaData& sofa, bool isDryHrir);

    // Convenience standalone wrapper (for unit tests).
    CustomSofa3OACompileResult compileFromSofaMemory(const uint8_t* bytes, size_t size);

    // Clear loaded 3OA profile (call AFTER publishing ObrDefault to avoid RT bounce).
    void clear();

    bool supports3OA() const noexcept { return hasCompiledDry_.load(std::memory_order_acquire); }

    // Thread-safe immutable snapshot of the currently compiled dry 3OA MagLS ear model (returns nullptr if none).
    std::shared_ptr<const DryEar3OASnapshot> copyDryEarSnapshot() const;

    // Exact SN3D 3OA isotropic BS.1770-4 diffuse-field energy helper (shared with SpatialEngine::prepare).
    static double measure3OABs1770DiffuseEnergy(const std::array<std::vector<float>, kNumSH>& shL,
                                                const std::array<std::vector<float>, kNumSH>& shR,
                                                int sampleRate);

    // Diagnostic helper for unit tests: verify exact quadrature orthogonality error (< 1e-14).
    static double verifyQuadratureOrthogonalityError();

private:
    int sampleRate_ = 48000;
    float obrRefEnergy_[3] = { 0.36f, 0.36f, 0.36f }; // 0=Ambient, 1=Direct, 2=Reverberant
    bool prepared_ = false;

    // Off-RT build state protected by buildMu_
    mutable std::mutex buildMu_;
    std::array<std::vector<float>, kNumSH> dryShL_{};
    std::array<std::vector<float>, kNumSH> dryShR_{};
    int dryPeakDelaySamples_ = 64;
    int dryLowFreqDelaySamples_ = 64;
    float dryDirectLowFreqGain_ = 0.60f;
    float dryDirectVocalGain_ = 0.60f;
    float sphereCoveragePct_ = 0.0f;

    std::atomic<bool> hasCompiledDry_{ false };
};

}  // namespace spatial
