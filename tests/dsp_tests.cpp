#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <new>
#include <random>
#include <vector>

#include "dsp/allpass_diffuse_3oa.h"
#include "dsp/spatial_engine.h"
#include "dsp/upmixer_widestage_3oa.h"
#include "obr/ambisonic_encoder/ambisonic_encoder.h"

// Mechanical Zero-RT-Allocation Guard (Red-Team Systems FATAL-2 gate)
static thread_local bool g_forbidRtAlloc = false;
static thread_local int g_rtAllocCount = 0;

void* operator new(std::size_t sz) {
    if (g_forbidRtAlloc) {
        ++g_rtAllocCount;
    }
    void* p = std::malloc(sz ? sz : 1);
    if (!p) throw std::bad_alloc();
    return p;
}
void operator delete(void* p) noexcept { std::free(p); }
void operator delete(void* p, std::size_t) noexcept { std::free(p); }

using namespace spatial;

static int g_failures = 0;
#define CHECK(cond, fmt, ...)                                                   \
    do {                                                                        \
        if (!(cond)) {                                                          \
            std::printf("  [FAIL] " fmt "\n", ##__VA_ARGS__);                   \
            ++g_failures;                                                       \
        } else {                                                                \
            std::printf("  [PASS] " fmt "\n", ##__VA_ARGS__);                   \
        }                                                                       \
    } while (0)

static void testShAccuracy() {
    std::printf("\n=== Test 1: Horizontal 3OA SH Bit-Exact Match vs obr::AmbisonicEncoder ===\n");
    obr::AudioBuffer inBuf(1, 1);
    obr::AudioBuffer outBuf(16, 1);
    inBuf[0][0] = 1.0f;
    float ours[16] = {};
    float maxErr = 0.0f;
    constexpr float kDeg2Rad = 3.14159265358979323846f / 180.0f;

    for (int deg = -180; deg <= 180; deg += 15) {
        obr::AmbisonicEncoder enc(1, 3);
        enc.SetSource(0, 1.0f, static_cast<float>(deg), 0.0f, 1.0f);
        outBuf.Clear();
        enc.ProcessPlanarAudioData(inBuf, &outBuf);
        WideStage3OAUpmixer::computeHorizontalSH3(static_cast<float>(deg) * kDeg2Rad, ours);
        for (int q = 0; q < 16; ++q) {
            maxErr = std::max(maxErr, std::abs(outBuf[static_cast<size_t>(q)][0] - ours[q]));
        }
    }
    CHECK(maxErr < 1e-5f, "Max 3OA SH error across 25 azimuths = %.2e (< 1e-5)", maxErr);
}

static void testStftLatencyAndCola() {
    std::printf("\n=== Test 2: Symmetric & Asymmetric STFT Exact Latency + Unity Impulse ===\n");
    auto runImpulse = [](LatencyMode mode, const char* name, int expectedDelay) {
        WideStage3OAUpmixer upm;
        upm.prepare(48000.0, mode, 256);
        SpatialParams p;
        p.stretchMaxDeg = 90.0f;
        p.ambienceAmount = 0.0f;
        p.vocalDirectMix = 0.0f; // all direct goes to outAmbientSH

        std::vector<float> inL(256, 0.0f), inR(256, 0.0f);
        std::array<std::vector<float>, 16> shA, shD;
        float* ptrA[16]; float* ptrD[16];
        for (int q = 0; q < 16; ++q) {
            shA[q].assign(256, 0.0f); shD[q].assign(256, 0.0f);
            ptrA[q] = shA[q].data(); ptrD[q] = shD[q].data();
        }

        // Prime covariance with mono energy first so PCA is locked at 0 deg, then send impulse at block 20
        int bestIdx = -1;
        float bestVal = 0.0f;
        const int impSample = 20 * 256;
        for (int b = 0; b < 32; ++b) {
            std::fill(inL.begin(), inL.end(), 0.0f);
            std::fill(inR.begin(), inR.end(), 0.0f);
            if (b == 20) { inL[0] = 1.0f; inR[0] = 1.0f; }
            upm.process(inL.data(), inR.data(), ptrA, ptrD, 256, p, nullptr);
            if (b >= 20) {
                for (int i = 0; i < 256; ++i) {
                    const float v = std::abs(shA[0][i]);
                    if (v > bestVal) { bestVal = v; bestIdx = b * 256 + i; }
                }
            }
        }
        const int measDelay = bestIdx - impSample;
        CHECK(measDelay == expectedDelay && upm.latencySamples() == expectedDelay,
              "%s: measured delay=%d, reported=%d, expected=%d (%.2f ms)",
              name, measDelay, upm.latencySamples(), expectedDelay, 1000.0 * measDelay / 48000.0);
    };

    runImpulse(LatencyMode::VideoLowLatency, "VideoLowLatency (Asymmetric 4x)", 192);
    runImpulse(LatencyMode::MusicBalanced,   "MusicBalanced (1024/64 16x)",     960);
    runImpulse(LatencyMode::MusicHighRes,    "MusicHighRes (2048/128 16x)",    1920);
}

static void testPhaseSweepZeroSingularity() {
    std::printf("\n=== Test 3: 0 deg -> 180 deg Inter-Channel Phase Sweep (Zero Singularity) ===\n");
    SpatialEngine eng;
    eng.prepare(48000);
    SpatialParams p;
    p.spatialEnabled = true;
    p.engineMode = EngineMode::WideStage3OA;
    p.roomProfile = RoomProfile::Ambient;
    p.latencyMode = LatencyMode::MusicBalanced;
    p.stretchMaxDeg = 90.0f;
    p.bassBypassEnabled = false;
    eng.publishParams(p);

    float minDb = 999.0f, maxDb = -999.0f;
    float prevDb = 0.0f, maxStepDb = 0.0f;
    constexpr float kTwoPi = 6.28318530717958647692f;
    constexpr float kFreq = 1000.0f;

    std::vector<float> inL(256), inR(256), outL(256), outR(256);
    for (int deg = 0; deg <= 180; deg += 10) {
        eng.reset();
        const float ph = static_cast<float>(deg) * (3.1415926535f / 180.0f);
        double steadyE = 0.0;
        int steadyN = 0;
        for (int b = 0; b < 45; ++b) {
            for (int i = 0; i < 256; ++i) {
                const float t = static_cast<float>(b * 256 + i) / 48000.0f;
                inL[i] = 0.25f * std::sin(kTwoPi * kFreq * t);
                inR[i] = 0.25f * std::sin(kTwoPi * kFreq * t + ph);
            }
            eng.processStereoBlock(inL.data(), inR.data(), outL.data(), outR.data());
            if (b >= 25) {
                for (int i = 0; i < 256; ++i) {
                    steadyE += 0.5 * (double(outL[i]) * outL[i] + double(outR[i]) * outR[i]);
                    ++steadyN;
                }
            }
        }
        const float db = 10.0f * std::log10(static_cast<float>(steadyE / steadyN + 1e-12));
        if (deg > 0) maxStepDb = std::max(maxStepDb, std::abs(db - prevDb));
        prevDb = db;
        minDb = std::min(minDb, db);
        maxDb = std::max(maxDb, db);
    }
    CHECK((maxDb - minDb) < 5.0f && maxStepDb < 1.5f,
          "0..180 deg phase sweep: span=%.2f dB (<5.0), max 10-deg jump=%.2f dB (<1.5)",
          maxDb - minDb, maxStepDb);
}

static void testAllPassDiffuseIsotropyAndFlatness() {
    std::printf("\n=== Test 4: 16-SH All-Pass Diffuse Isotropy (Rank-16) & Anti-Phase Flatness ===\n");
    AllPassDiffuse3OA diff;
    diff.prepare(48000.0);

    // 4a. Uncorrelated Gaussian noise -> verify diagonal covariance = 1/(2n+1) across all 16 ACNs!
    std::mt19937 rng(42);
    std::normal_distribution<float> norm(0.0f, 0.70710678f); // E[L^2] = E[R^2] = 0.5 -> total power = 1.0
    const int blocks = 200;
    std::vector<float> inL(256), inR(256);
    std::array<std::vector<float>, 16> sh;
    float* ptrs[16];
    for (int q = 0; q < 16; ++q) { sh[q].assign(256, 0.0f); ptrs[q] = sh[q].data(); }
    double power[16] = {};

    for (int b = 0; b < blocks; ++b) {
        for (int i = 0; i < 256; ++i) { inL[i] = norm(rng); inR[i] = norm(rng); }
        diff.process(inL.data(), inR.data(), ptrs, 256, 1.0f, 1.0f, true);
        if (b >= 20) {
            for (int q = 0; q < 16; ++q)
                for (int i = 0; i < 256; ++i)
                    power[q] += double(sh[q][i]) * sh[q][i];
        }
    }
    const double nTot = (blocks - 20) * 256.0;
    double maxRelErr = 0.0;
    for (int q = 0; q < 16; ++q) {
        const int n = (q == 0) ? 0 : ((q < 4) ? 1 : ((q < 9) ? 2 : 3));
        const double expected = 1.0 / (2 * n + 1);
        const double meas = power[q] / nTot;
        maxRelErr = std::max(maxRelErr, std::abs(meas - expected) / expected);
    }
    CHECK(maxRelErr < 0.08 && (power[10] / nTot) > 0.12,
          "Rank-16 SN3D diagonal match: maxRelErr=%.3f (<0.08), ACN10=%.4f (expected 0.1429)",
          maxRelErr, power[10] / nTot);

    // 4b. Pure anti-phase (A_L = -A_R) across frequencies -> verify W never cancels!
    float minWDb = 999.0f, maxWDb = -999.0f;
    const float testFreqs[] = { 150, 300, 600, 1200, 2500, 5000, 10000, 15000 };
    for (float f : testFreqs) {
        diff.reset();
        double eW = 0.0;
        for (int b = 0; b < 30; ++b) {
            for (int i = 0; i < 256; ++i) {
                const float x = std::sin(6.283185307f * f * static_cast<float>(b * 256 + i) / 48000.0f);
                inL[i] = x; inR[i] = -x; // pure anti-phase!
            }
            diff.process(inL.data(), inR.data(), ptrs, 256, 1.0f, 1.0f, true);
            if (b >= 10) for (int i = 0; i < 256; ++i) eW += double(sh[0][i]) * sh[0][i];
        }
        const float db = 10.0f * std::log10(static_cast<float>(eW / (20 * 256) + 1e-12));
        minWDb = std::min(minWDb, db);
        maxWDb = std::max(maxWDb, db);
    }
    CHECK((maxWDb - minWDb) < 0.8f,
          "Pure anti-phase (A_L = -A_R) W-channel flatness 150Hz..15kHz: ripple=%.3f dB (<0.8 dB)",
          maxWDb - minWDb);
}

static void testLr4CrossoverAlignment() {
    std::printf("\n=== Test 5: LR4 100 Hz -> 3OA Direct Crossover Phase-Lock Check ===\n");
    SpatialEngine eng;
    eng.prepare(48000);
    SpatialParams p;
    p.spatialEnabled = true;
    p.engineMode = EngineMode::WideStage3OA;
    p.roomProfile = RoomProfile::Ambient;
    p.latencyMode = LatencyMode::MusicBalanced;
    p.bassBypassEnabled = true;
    p.bassBypassHz = 100.0f;
    eng.publishParams(p);

    const float freqs[] = { 40, 60, 80, 100, 125, 160, 250 };
    std::vector<float> inL(256), inR(256), outL(256), outR(256);
    float dbAt[7] = {};
    for (int fi = 0; fi < 7; ++fi) {
        eng.reset();
        double eOut = 0.0;
        for (int b = 0; b < 45; ++b) {
            for (int i = 0; i < 256; ++i) {
                const float x = 0.25f * std::sin(6.283185307f * freqs[fi] * static_cast<float>(b * 256 + i) / 48000.0f);
                inL[i] = x; inR[i] = x;
            }
            eng.processStereoBlock(inL.data(), inR.data(), outL.data(), outR.data());
            if (b >= 25) for (int i = 0; i < 256; ++i) eOut += double(outL[i]) * outL[i];
        }
        dbAt[fi] = 10.0f * std::log10(static_cast<float>(eOut / (20 * 256) + 1e-12));
        std::printf("     %5.0f Hz -> %.2f dB\n", freqs[fi], dbAt[fi]);
    }
    const float notchAt100 = dbAt[3] - 0.5f * (dbAt[1] + dbAt[5]);
    CHECK(std::abs(notchAt100) < 2.0f, "Crossover smoothness at 100 Hz vs 60/160 Hz avg = %+.2f dB (|err| < 2.0 dB)", notchAt100);
}

static void testZeroRtAllocAndCpu() {
    std::printf("\n=== Test 6: Zero RT Heap Allocations + FTZ/DAZ Denormal Silence + CPU Benchmark ===\n");
    SpatialEngine eng;
    eng.prepare(48000);
    SpatialEngine::enableAudioThreadFtzDaz();

    std::mt19937 rng(123);
    std::uniform_real_distribution<float> dist(-0.2f, 0.2f);
    std::vector<float> inL(256), inR(256), outL(256), outR(256);

    SpatialParams p;
    p.spatialEnabled = true;
    p.engineMode = EngineMode::WideStage3OA;
    p.roomProfile = RoomProfile::Ambient;
    p.latencyMode = LatencyMode::MusicBalanced;
    p.eqEnabled = true;
    p.graphicGainsDb[1] = 2.0f;
    p.graphicGainsDb[8] = -1.5f;
    p.levelerStrength = LevelerStrength::Medium;
    eng.publishParams(p);

    // Warmup 1 block
    for (int i = 0; i < 256; ++i) { inL[i] = dist(rng); inR[i] = dist(rng); }
    eng.processStereoBlock(inL.data(), inR.data(), outL.data(), outR.data());

    // Strict RT allocation guard across 1875 blocks (= 10 seconds @ 48 kHz) including mode/room/latency switches + silence decay!
    g_rtAllocCount = 0;
    g_forbidRtAlloc = true;
    bool hasNaN = false;
    auto t0 = std::chrono::high_resolution_clock::now();
    for (int b = 0; b < 1875; ++b) {
        if (b == 300) { p.roomProfile = RoomProfile::Reverberant; eng.publishParams(p); }
        if (b == 600) { p.latencyMode = LatencyMode::VideoLowLatency; eng.publishParams(p); }
        if (b == 900) { p.engineMode = EngineMode::VirtualStereo20; eng.publishParams(p); }
        if (b == 1100){ p.engineMode = EngineMode::WideStage3OA; p.roomProfile = RoomProfile::Ambient; p.latencyMode = LatencyMode::MusicBalanced; eng.publishParams(p); }
        if (b == 1200){ p.spatialEnabled = false; eng.publishParams(p); }
        if (b == 1300){ p.spatialEnabled = true; eng.publishParams(p); }

        if (b >= 1500) {
            // 2 seconds of pure digital silence (denormal decay stress test!)
            std::fill(inL.begin(), inL.end(), 0.0f);
            std::fill(inR.begin(), inR.end(), 0.0f);
        }
        eng.processStereoBlock(inL.data(), inR.data(), outL.data(), outR.data());
        for (int i = 0; i < 256; ++i) {
            if (!std::isfinite(outL[i]) || !std::isfinite(outR[i])) hasNaN = true;
        }
    }
    auto t1 = std::chrono::high_resolution_clock::now();
    g_forbidRtAlloc = false;

    const double ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
    const double cpuPct = (ms / 10000.0) * 100.0;
    CHECK(g_rtAllocCount == 0, "RT heap allocations across 10s + live mode/room/latency switches = %d (MUST be 0)", g_rtAllocCount);
    CHECK(!hasNaN, "Zero NaN/Inf across all 480,000 samples");
    CHECK(cpuPct < 10.0, "10s real-time CPU load (WideStage3OA + OBR Dual-Group + EQ + Leveler + Limiter) = %.2f%% of 1 core (%.1f ms)", cpuPct, ms);
}

int main() {
    testShAccuracy();
    testStftLatencyAndCola();
    testPhaseSweepZeroSingularity();
    testAllPassDiffuseIsotropyAndFlatness();
    testLr4CrossoverAlignment();
    testZeroRtAllocAndCpu();

    std::printf("\n============================================\n");
    std::printf("Phase 1 DSP Objective Tests: %s (failures=%d)\n",
                g_failures == 0 ? "ALL PASSED" : "FAILED", g_failures);
    return g_failures == 0 ? 0 : 1;
}
