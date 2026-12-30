#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <limits>
#include <new>
#include <random>
#include <vector>

#include "app/config_store.h"
#include "app/workshop_presets.h"
#include "dsp/allpass_diffuse_3oa.h"
#include "dsp/autoeq_calibrator.h"
#include "dsp/cinema_room_asset.h"
#include "dsp/concert_room_asset.h"
#include "dsp/spatial_engine.h"
#include "dsp/upmixer_widestage_3oa.h"
#include "dsp/workshop_sandbox.h"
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
static constexpr float kPi = 3.14159265358979323846f;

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

    runImpulse(LatencyMode::VideoLowLatency, "VideoLowLatency (512/64 8x ZP)",   448);
    runImpulse(LatencyMode::MusicBalanced,   "MusicBalanced (1024/64 16x ZP)",   960);
    runImpulse(LatencyMode::MusicHighRes,    "MusicHighRes (2048/128 16x ZP)",   1920);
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
    std::printf("\n=== Test 5: FP11.4 LR4 80 Hz Stereo Bypass (3 Rooms, 96 kHz, Wide r=0, Hard-L Guard & Rev VocMix) ===\n");
    auto measureMonoCurve = [](int sr, EngineMode em, RoomProfile room, float vocMix, float fcHz,
                               const float* freqs, int nFreqs, float* outDb) {
        SpatialEngine eng;
        eng.prepare(sr);
        SpatialParams p;
        p.spatialEnabled = true;
        p.engineMode = em;
        p.roomProfile = room;
        p.latencyMode = LatencyMode::MusicBalanced;
        p.bassBypassEnabled = true;
        p.bassBypassHz = fcHz;
        p.vocalDirectMix = vocMix;
        eng.publishParams(p);

        const int blocks = (sr > 64000) ? 90 : 50;
        const int settle = blocks / 2;
        std::vector<float> inL(256), inR(256), outL(256), outR(256);
        for (int fi = 0; fi < nFreqs; ++fi) {
            eng.reset();
            double eOut = 0.0;
            for (int b = 0; b < blocks; ++b) {
                for (int i = 0; i < 256; ++i) {
                    const float x = 0.25f * std::sin(2.0f * kPi * freqs[fi] * static_cast<float>(b * 256 + i) / static_cast<float>(sr));
                    inL[static_cast<size_t>(i)] = x;
                    inR[static_cast<size_t>(i)] = x;
                }
                eng.processStereoBlock(inL.data(), inR.data(), outL.data(), outR.data());
                if (b >= settle) {
                    for (int i = 0; i < 256; ++i) eOut += double(outL[static_cast<size_t>(i)]) * outL[static_cast<size_t>(i)];
                }
            }
            outDb[fi] = 10.0f * std::log10(static_cast<float>(eOut / ((blocks - settle) * 256.0) + 1e-12));
        }
    };

    // 1. 48 kHz 3-room 80 Hz mono crossover smoothness (Ambient, Direct, Reverberant)
    const float freqs7[] = { 40, 60, 80, 100, 125, 160, 250 };
    const char* rNames[3] = { "Ambient", "Direct", "Reverberant" };
    for (int r = 0; r < 3; ++r) {
        float db[7] = {};
        measureMonoCurve(48000, EngineMode::WideStage3OA, static_cast<RoomProfile>(r), 0.0f, 80.0f, freqs7, 7, db);
        if (r == 0) {
            for (int fi = 0; fi < 7; ++fi) std::printf("     %5.0f Hz -> %.2f dB\n", freqs7[fi], db[fi]);
        }
        // Check 80 Hz vs (60, 100) Hz interpolation (avoids Reverberant's intrinsic 160 Hz room dip)
        const float notch80 = db[2] - 0.5f * (db[1] + db[3]);
        const float ripple4080 = std::max({db[0], db[1], db[2]}) - std::min({db[0], db[1], db[2]});
        CHECK(std::abs(notch80) < 0.8f && ripple4080 < 0.8f,
              "48k %-11s 80Hz mono crossover: notch=%+.2f dB (<0.8), 40..80Hz ripple=%.2f dB (<0.8)",
              rNames[r], notch80, ripple4080);
    }

    // 2. Reverberant + vocalDirectMix=1.0 (3OA blends Mid gain -> flat; 71OBR does NOT split -> also flat!)
    const float f3[3] = { 60.0f, 80.0f, 100.0f };
    {
        float db3[3] = {}, db71[3] = {};
        measureMonoCurve(48000, EngineMode::WideStage3OA, RoomProfile::Reverberant, 1.0f, 80.0f, f3, 3, db3);
        measureMonoCurve(48000, EngineMode::WideStage71OBR, RoomProfile::Reverberant, 1.0f, 80.0f, f3, 3, db71);
        const float n3  = db3[1] - 0.5f * (db3[0] + db3[2]);
        const float n71 = db71[1] - 0.5f * (db71[0] + db71[2]);
        const float step3  = db3[2] - db3[0];
        const float step71 = db71[2] - db71[0];
        CHECK(std::abs(n3) < 0.8f && std::abs(step3) < 0.8f && std::abs(n71) < 0.8f && std::abs(step71) < 0.8f,
              "Reverberant vocalDirectMix=1.0: 3OA(notch=%+.2f, step=%+.2f), 71OBR(notch=%+.2f, step=%+.2f)",
              n3, step3, n71, step71);
    }

    // 3. 96 kHz sample-rate invariance (permanent Red-Team C2-F1 guard: tau_lf = 171 + exact polarity!)
    {
        float db96[3] = {};
        measureMonoCurve(96000, EngineMode::WideStage3OA, RoomProfile::Ambient, 0.0f, 80.0f, f3, 3, db96);
        const float n96 = db96[1] - 0.5f * (db96[0] + db96[2]);
        const float s96 = db96[2] - db96[0];
        CHECK(std::abs(n96) < 0.8f && std::abs(s96) < 0.8f,
              "96 kHz Ambient 80Hz mono crossover (C2-F1 guard): notch=%+.2f dB, 100-60 step=%+.2f dB",
              n96, s96);
    }

    // 4. Wide stereo (r=0) 60 vs 120 Hz continuity & Hard-L 60 Hz bounded ILD (c=0.15 gentle crossfeed guard!)
    {
        SpatialEngine eng;
        eng.prepare(48000);
        SpatialParams p;
        p.spatialEnabled = true;
        p.engineMode = EngineMode::WideStage3OA;
        p.roomProfile = RoomProfile::Ambient;
        p.stretchMaxDeg = 135.0f;
        p.bassBypassEnabled = true;
        p.bassBypassHz = 80.0f;
        eng.publishParams(p);

        std::vector<float> inL(256), inR(256), outL(256), outR(256);
        // Wide uncorrelated bass (sin vs cos 90 deg quadrature -> exact r=0!) at 60 Hz vs 120 Hz
        auto measureQuadDb = [&](float fHz) {
            eng.reset();
            double e = 0.0;
            for (int b = 0; b < 55; ++b) {
                for (int i = 0; i < 256; ++i) {
                    const float ph = 2.0f * kPi * fHz * static_cast<float>(b * 256 + i) / 48000.0f;
                    inL[static_cast<size_t>(i)] = 0.25f * std::sin(ph);
                    inR[static_cast<size_t>(i)] = 0.25f * std::cos(ph);
                }
                eng.processStereoBlock(inL.data(), inR.data(), outL.data(), outR.data());
                if (b >= 30) {
                    for (int i = 0; i < 256; ++i) {
                        e += 0.5 * (double(outL[static_cast<size_t>(i)]) * outL[static_cast<size_t>(i)] +
                                    double(outR[static_cast<size_t>(i)]) * outR[static_cast<size_t>(i)]);
                    }
                }
            }
            return 10.0 * std::log10(e / (25 * 256.0) + 1e-12);
        };
        const double wide60  = measureQuadDb(60.0f);
        const double wide120 = measureQuadDb(120.0f);
        const double wideStep = wide120 - wide60;
        CHECK(std::abs(wideStep) < 2.8,
              "Wide stereo bass (r=0) 60->120 Hz continuity: 60Hz=%.2f, 120Hz=%.2f, step=%+.2f dB (<2.8, old cliff was 5.5)",
              wide60, wide120, wideStep);

        // Hard-L 60 Hz ILD: bounded by c=0.15 gentle crossfeed guard (no dead opposite ear!)
        eng.reset();
        double hlL = 0.0, hlR = 0.0;
        for (int b = 0; b < 50; ++b) {
            for (int i = 0; i < 256; ++i) {
                const float ph = 2.0f * kPi * 60.0f * static_cast<float>(b * 256 + i) / 48000.0f;
                inL[static_cast<size_t>(i)] = 0.25f * std::sin(ph);
                inR[static_cast<size_t>(i)] = 0.0f;
            }
            eng.processStereoBlock(inL.data(), inR.data(), outL.data(), outR.data());
            if (b >= 25) {
                for (int i = 0; i < 256; ++i) {
                    hlL += double(outL[static_cast<size_t>(i)]) * outL[static_cast<size_t>(i)];
                    hlR += double(outR[static_cast<size_t>(i)]) * outR[static_cast<size_t>(i)];
                }
            }
        }
        const double hlIld60 = 10.0 * std::log10((hlL + 1e-18) / (hlR + 1e-18));
        CHECK(hlIld60 > 7.0 && hlIld60 < 16.0,
              "Hard-L 60 Hz bounded ILD (c=0.15 crossfeed guard): %+.2f dB (7..16 dB, zero dead-ear tear)",
              hlIld60);
    }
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
    double cpuLimitPct = 10.0;
    if (const char* envLim = std::getenv("SPATIALSTAGE_CI_CPU_LIMIT_PCT")) {
        const double parsed = std::atof(envLim);
        if (parsed > 10.0 && parsed <= 80.0) cpuLimitPct = parsed;
    }
    CHECK(g_rtAllocCount == 0, "RT heap allocations across 10s + live mode/room/latency switches = %d (MUST be 0)", g_rtAllocCount);
    CHECK(!hasNaN, "Zero NaN/Inf across all 480,000 samples");
    CHECK(cpuPct < cpuLimitPct, "10s real-time CPU load (WideStage3OA + OBR Dual-Group + EQ + Leveler + Limiter) = %.2f%% of 1 core (%.1f ms, limit <%.1f%%)", cpuPct, ms, cpuLimitPct);
}

static void testHrirSelfDerivation() {
    std::printf("\n=== Test 7: Layer-3 HRIR Auto-Derived Side/Rear Anchors & 3-Room W_DF(f) (48k & 96k) ===\n");
    const char* names[3] = { "Ambient", "Direct", "Reverberant" };
    for (int sr : { 48000, 96000 }) {
        Obr3OAPool pool;
        CHECK(pool.prepare(sr, 256), "Obr3OAPool::prepare(%d, 256) succeeded", sr);
        for (int r = 0; r < 3; ++r) {
            const auto& cal = pool.roomCal(static_cast<RoomProfile>(r));
            const double nyq = 0.5 * static_cast<double>(sr);
            const int idx100 = static_cast<int>(std::floor(100.0 / nyq * (RoomHrirCal::kCalBins - 1)));
            const int idx10k = static_cast<int>(std::round(10000.0 / nyq * (RoomHrirCal::kCalBins - 1)));
            const int idxHi  = static_cast<int>(std::round(std::min(23000.0, nyq * 0.96) / nyq * (RoomHrirCal::kCalBins - 1)));
            const float w100  = cal.wDf[idx100];
            const float db10k = 20.0f * std::log10(std::max(cal.wDf[idx10k], 1e-6f));
            const float wHi   = cal.wDf[idxHi];
            const bool sideOk = (cal.autoSideDeg >= 55.0f && cal.autoSideDeg <= 70.0f);
            const bool rearOk = (cal.autoRearDeg >= 115.0f && cal.autoRearDeg <= 128.0f);
            const bool edgeOk = (std::abs(w100 - 1.0f) < 1e-4f) && (std::abs(wHi - 1.0f) < 1e-4f);
            const bool eqOk   = (r == 2) ? (db10k > -0.5f && db10k < 2.5f) : (db10k < -0.3f && db10k > -4.0f);
            const bool gramOk = (std::abs(cal.binauralGram[0][0] - 1.0f) < 1e-4f) &&
                                (cal.binauralGram[1][1] > 0.1f && cal.binauralGram[1][1] < 4.0f) &&
                                std::isfinite(cal.binauralGram[15][15]);
            CHECK(sideOk && rearOk && edgeOk && eqOk && gramOk,
                  "%dk %-11s: autoSide=%.0f deg, autoRear=%.0f deg, W_DF(100Hz)=%.4f, W_DF(10kHz)=%+.2f dB, G11=%.3f",
                  sr / 1000, names[r], cal.autoSideDeg, cal.autoRearDeg, w100, db10k, cal.binauralGram[1][1]);
        }
    }
}

static void testMovieDirectionalAndDualSource() {
    std::printf("\n=== Test 8: Movie 90-deg Lateral, 135-deg Rear Wrap & Dual-Scale Micro-ILD Stability ===\n");
    SpatialEngine eng;
    eng.prepare(48000);
    SpatialParams p;
    p.spatialEnabled = true;
    p.engineMode = EngineMode::WideStage3OA;
    p.roomProfile = RoomProfile::Ambient;
    p.latencyMode = LatencyMode::MusicBalanced;
    p.stretchMaxDeg = 90.0f;
    p.ambienceAmount = 1.0f;

    std::mt19937 rng(777);
    std::normal_distribution<float> norm(0.0f, 1.0f);
    const int nBlocks = 120;
    const int nTot = nBlocks * 256;
    auto makeBandNoise = [&](int seedOffset) {
        std::mt19937 g(777 + seedOffset);
        std::vector<float> x(static_cast<size_t>(nTot), 0.0f);
        float lp = 0.0f, hpIn = 0.0f, hpOut = 0.0f;
        for (int i = 0; i < nTot; ++i) {
            const float w = norm(g);
            lp += 0.28f * (w - lp);
            hpOut = 0.96f * (hpOut + lp - hpIn);
            hpIn = lp;
            x[static_cast<size_t>(i)] = hpOut * 0.25f;
        }
        return x;
    };

    const auto s1 = makeBandNoise(1);
    const auto s2 = makeBandNoise(2);
    std::vector<float> inL(256), inR(256), outL(256), outR(256);

    // 8a. 90-deg Movie Lateral Monotonic ILD across 0, +3.1, +6, +12 dB, Hard L (R2)
    const float gRs[5] = { 1.0f, 0.70f, 0.50f, 0.25f, 0.0f };
    float ilds[5] = {};
    for (int pi = 0; pi < 5; ++pi) {
        eng.reset();
        eng.publishParams(p);
        const float gR = gRs[pi];
        const float sc = std::sqrt(2.0f / (1.0f + gR * gR));
        double eL = 0.0, eR = 0.0;
        for (int b = 0; b < nBlocks; ++b) {
            for (int i = 0; i < 256; ++i) {
                const float s = s1[static_cast<size_t>(b * 256 + i)] * sc;
                inL[static_cast<size_t>(i)] = s;
                inR[static_cast<size_t>(i)] = s * gR;
            }
            eng.processStereoBlock(inL.data(), inR.data(), outL.data(), outR.data());
            if (b >= 30) {
                for (int i = 0; i < 256; ++i) {
                    eL += double(outL[static_cast<size_t>(i)]) * outL[static_cast<size_t>(i)];
                    eR += double(outR[static_cast<size_t>(i)]) * outR[static_cast<size_t>(i)];
                }
            }
        }
        ilds[pi] = static_cast<float>(10.0 * std::log10((eL + 1e-20) / (eR + 1e-20)));
    }
    const bool mono = (ilds[1] > ilds[0] + 1.5f) && (ilds[2] > ilds[1] + 1.5f) &&
                      (ilds[3] > ilds[2] + 1.5f) && (ilds[4] > ilds[3] + 0.5f) && (ilds[4] > 10.5f);
    CHECK(mono, "90-deg Movie Monotonic ILD (0/+3/+6/+12/HardL) = %.2f / %+.2f / %+.2f / %+.2f / %+.2f dB",
          ilds[0], ilds[1], ilds[2], ilds[3], ilds[4]);

    // 8b. Simultaneous Center Dialogue (s1) + Hard-Left Footstep (s2) at BOTH 90 deg & 135 deg + 135-deg Rear Wrap (R5)
    auto checkDual = [&](float stDeg, float minFootIld) {
        p.stretchMaxDeg = stDeg;
        eng.reset();
        eng.publishParams(p);
        std::vector<float> yL(static_cast<size_t>(nTot), 0.0f), yR(static_cast<size_t>(nTot), 0.0f);
        for (int b = 0; b < nBlocks; ++b) {
            for (int i = 0; i < 256; ++i) {
                const size_t idx = static_cast<size_t>(b * 256 + i);
                inL[static_cast<size_t>(i)] = 0.6f * (s1[idx] + s2[idx]);
                inR[static_cast<size_t>(i)] = 0.6f * s1[idx];
            }
            eng.processStereoBlock(inL.data(), inR.data(), yL.data() + b * 256, yR.data() + b * 256);
        }
        const int dEst = eng.currentAlgoLatencySamples();
        const int minLag = std::max(0, dEst - 128);
        const int maxLag = dEst + 256;
        double dPowL = 0.0, dPowR = 0.0, fPowL = 0.0, fPowR = 0.0;
        const int a = 30 * 256, bEnd = nTot - maxLag - 1;
        for (int lag = minLag; lag <= maxLag; lag += 2) {
            double c1L = 0.0, c1R = 0.0, c2L = 0.0, c2R = 0.0;
            for (int i = a; i < bEnd; ++i) {
                const float oL = yL[static_cast<size_t>(i + lag)];
                const float oR = yR[static_cast<size_t>(i + lag)];
                c1L += double(s1[static_cast<size_t>(i)]) * oL;
                c1R += double(s1[static_cast<size_t>(i)]) * oR;
                c2L += double(s2[static_cast<size_t>(i)]) * oL;
                c2R += double(s2[static_cast<size_t>(i)]) * oR;
            }
            dPowL += c1L * c1L; dPowR += c1R * c1R;
            fPowL += c2L * c2L; fPowR += c2R * c2R;
        }
        const double dialBiasDb = 10.0 * std::log10((dPowL + 1e-24) / (dPowR + 1e-24));
        const double footIldDb  = 10.0 * std::log10((fPowL + 1e-24) / (fPowR + 1e-24));
        CHECK(std::abs(dialBiasDb) < 1.0 && footIldDb > minFootIld,
              "%.0f-deg Dual Dialogue+Footstep: DialogueBias=%+.2f dB (<1.0), FootstepILD=%+.2f dB (>%.1f)",
              stDeg, dialBiasDb, footIldDb, minFootIld);
    };
    checkDual(90.0f, 8.5f);
    checkDual(135.0f, 8.0f);

    // 135-deg Hard-Pan L wraps to rear-left (~120 deg: sector 11=123.75 deg, sector 12=135 deg)
    // in continuous 32-sector 3OA max-rE polar radar while maintaining >7.5 dB rear separation (R5)
    {
        p.stretchMaxDeg = 135.0f;
        eng.reset();
        eng.publishParams(p);
        double eL = 0.0, eR = 0.0, rRearPeak = 0.0, rRear135 = 0.0, rSide90 = 0.0, rSide56 = 0.0;
        for (int b = 0; b < nBlocks; ++b) {
            for (int i = 0; i < 256; ++i) {
                inL[static_cast<size_t>(i)] = s1[static_cast<size_t>(b * 256 + i)] * 1.41421356f;
                inR[static_cast<size_t>(i)] = 0.0f;
            }
            eng.processStereoBlock(inL.data(), inR.data(), outL.data(), outR.data());
            if (b >= 30) {
                for (int i = 0; i < 256; ++i) {
                    eL += double(outL[static_cast<size_t>(i)]) * outL[static_cast<size_t>(i)];
                    eR += double(outR[static_cast<size_t>(i)]) * outR[static_cast<size_t>(i)];
                }
                rRearPeak += eng.meters().radarSector[11].load(); // +123.75 deg (autoRearDeg ~120 deg)
                rRear135  += eng.meters().radarSector[12].load(); // +135.00 deg
                rSide90   += eng.meters().radarSector[8].load();  //  +90.00 deg
                rSide56   += eng.meters().radarSector[5].load();  //  +56.25 deg (autoSideDeg ~58 deg)
            }
        }
        const float rearIld    = static_cast<float>(10.0 * std::log10((eL + 1e-20) / (eR + 1e-20)));
        const float rearVs56Db = static_cast<float>(20.0 * std::log10((rRearPeak + 1e-12) / (rSide56 + 1e-12)));
        const float rearVs90Db = static_cast<float>(20.0 * std::log10((rRear135 + 1e-12) / (rSide90 + 1e-12)));
        CHECK(rearIld > 7.5f && rearVs56Db > 10.0f && rearVs90Db > 1.5f,
              "135-deg Hard-Pan L Rear Wrap (R5): RearILD=%+.2f dB (>7.5), 3OA Radar 124/56=%+.1f dB (>10), 135/90=%+.1f dB (>1.5)",
              rearIld, rearVs56Db, rearVs90Db);
    }

    // 8d. Front-Arc FL/FR Density (PartCoh +3 dB, r=0.6) & Continuous 32-Sector 3OA Radar Sanity
    {
        p.stretchMaxDeg = 135.0f;
        eng.reset();
        eng.publishParams(p);
        const float gR = std::pow(10.0f, -3.0f / 20.0f);
        double radAcc[kRadarSectors] = {};
        for (int b = 0; b < nBlocks; ++b) {
            for (int i = 0; i < 256; ++i) {
                const size_t idx = static_cast<size_t>(b * 256 + i);
                inL[static_cast<size_t>(i)] = s1[idx];
                inR[static_cast<size_t>(i)] = (0.6f * s1[idx] + 0.8f * s2[idx]) * gR;
            }
            eng.processStereoBlock(inL.data(), inR.data(), outL.data(), outR.data());
            if (b >= 30) {
                for (int s = 0; s < kRadarSectors; ++s) radAcc[s] += eng.meters().radarSector[s].load();
            }
        }
        int activeSectors = 0;
        double maxRad = 0.0;
        for (int s = 0; s < kRadarSectors; ++s) maxRad = std::max(maxRad, radAcc[s]);
        for (int s = 0; s < kRadarSectors; ++s) {
            if (radAcc[s] > 0.15 * maxRad) ++activeSectors;
        }
        const float flVsRearDb = static_cast<float>(20.0 * std::log10((radAcc[3] + 1e-12) / (radAcc[11] + 1e-12)));
        CHECK(flVsRearDb > 0.5f && activeSectors >= 12,
              "135-deg Front-Arc FL Density & 3OA Radar (PartCoh +3dB r=0.6): FL(34)/RL(124)=%+.2f dB (>+0.5), activeSectors=%d/32 (>=12)",
              flVsRearDb, activeSectors);
    }

    // 8c. Micro-ILD Narrator Stability at BOTH 90 deg and 135 deg (R4)
    auto measureSmallTilt = [&](float stDeg, float tiltDb, float corr) {
        p.stretchMaxDeg = stDeg;
        eng.reset();
        eng.publishParams(p);
        const float gR = std::pow(10.0f, -tiltDb / 20.0f);
        const float sOrth = std::sqrt(std::max(0.0f, 1.0f - corr * corr));
        double eL = 0.0, eR = 0.0;
        for (int b = 0; b < nBlocks; ++b) {
            for (int i = 0; i < 256; ++i) {
                const size_t idx = static_cast<size_t>(b * 256 + i);
                inL[static_cast<size_t>(i)] = s1[idx];
                inR[static_cast<size_t>(i)] = (corr * s1[idx] + sOrth * s2[idx]) * gR;
            }
            eng.processStereoBlock(inL.data(), inR.data(), outL.data(), outR.data());
            if (b >= 30) {
                for (int i = 0; i < 256; ++i) {
                    eL += double(outL[static_cast<size_t>(i)]) * outL[static_cast<size_t>(i)];
                    eR += double(outR[static_cast<size_t>(i)]) * outR[static_cast<size_t>(i)];
                }
            }
        }
        return static_cast<float>(10.0 * std::log10((eL + 1e-20) / (eR + 1e-20)));
    };
    for (float stDeg : { 90.0f, 135.0f }) {
        const float tiltCoh1   = measureSmallTilt(stDeg, 1.0f, 1.0f);
        const float tiltRoom05 = measureSmallTilt(stDeg, 0.5f, 0.92f);
        // FP12: |C_0| = min(|L|,|R|) + quadratic peel keeps +1.0 dB micro-tilt rock-steady (~+0.25..+0.35 dB
        // via KU100 ITD incoherent power sum, matching 09_UPZhu narrator stability ~+0.37 dB!).
        CHECK(tiltCoh1 > 0.20f && tiltCoh1 < 2.2f && tiltRoom05 > 0.1f && tiltRoom05 < 1.0f,
              "%.0f-deg Micro-ILD Narrator Stability: +1.0dB(r=1.0)->%+.2f dB (0.20..2.2), +0.5dB(r=0.92)->%+.2f dB (<1.0)",
              stDeg, tiltCoh1, tiltRoom05);
    }

    // 8e. Phase B Regression Gates: SN3D Norm + Decoupled Symmetric Ambience + LeakCenter + 71OBR
    {
        auto measureRmsDb = [&](EngineMode em, float amb, int modeKind, float lk = 0.0f) {
            SpatialParams tp;
            tp.spatialEnabled = true;
            tp.engineMode = em;
            tp.roomProfile = RoomProfile::Ambient;
            tp.stretchMaxDeg = 135.0f;
            tp.ambienceAmount = amb;
            tp.leakCenter = lk;
            eng.reset();
            eng.publishParams(tp);
            double eL = 0.0, eR = 0.0;
            for (int b = 0; b < nBlocks; ++b) {
                for (int i = 0; i < 256; ++i) {
                    const size_t idx = static_cast<size_t>(b * 256 + i);
                    if (modeKind == 0) {
                        inL[static_cast<size_t>(i)] = s1[idx];
                        inR[static_cast<size_t>(i)] = s2[idx]; // pure uncorrelated diffuse (r=0)
                    } else {
                        inL[static_cast<size_t>(i)] = s1[idx];
                        inR[static_cast<size_t>(i)] = 0.0f;    // pure Hard-L (uMax=1)
                    }
                }
                eng.processStereoBlock(inL.data(), inR.data(), outL.data(), outR.data());
                if (b >= 30) {
                    for (int i = 0; i < 256; ++i) {
                        eL += double(outL[static_cast<size_t>(i)]) * outL[static_cast<size_t>(i)];
                        eR += double(outR[static_cast<size_t>(i)]) * outR[static_cast<size_t>(i)];
                    }
                }
            }
            return 10.0 * std::log10(0.5 * (eL + eR) / ((nBlocks - 30) * 256.0) + 1e-18);
        };

        const double diff100 = measureRmsDb(EngineMode::WideStage3OA, 1.0f, 0);
        const double diff0   = measureRmsDb(EngineMode::WideStage3OA, 0.0f, 0);
        const double diff150 = measureRmsDb(EngineMode::WideStage3OA, 1.5f, 0);
        CHECK((diff0 - diff100) <= -5.0 && (diff150 - diff100) >= 1.6 && (diff150 - diff100) <= 2.4,
              "Phase B Pure Diffuse Ambience Control: 0%%=%+.2f dB (<=-5.0), 150%%=%+.2f dB (+1.6..+2.4)",
              diff0 - diff100, diff150 - diff100);

        const double hl100 = measureRmsDb(EngineMode::WideStage3OA, 1.0f, 1);
        const double hl0   = measureRmsDb(EngineMode::WideStage3OA, 0.0f, 1);
        const double hl150 = measureRmsDb(EngineMode::WideStage3OA, 1.5f, 1);
        CHECK(std::abs(hl0 - hl100) < 0.25 && std::abs(hl150 - hl100) < 0.25,
              "Phase B Hard-L Ambience Invariance: 0%%=%+.2f dB, 150%%=%+.2f dB (|err|<0.25)",
              hl0 - hl100, hl150 - hl100);

        // Permanent Red-Team [FATAL-1] Guard: Noisy Dual-Source (Center dialogue + 2x Hard-L event + -3 dB diffuse)
        // Must NEVER pull centered dialogue off-center at amb=0%, 70% (Game default!), or 150%!
        const size_t totalS = s1.size();
        std::mt19937 rng8e(8881);
        std::normal_distribution<float> g8e(0.0f, 0.12f);
        std::vector<float> s3(totalS), s4(totalS);
        for (size_t i = 0; i < totalS; ++i) { s3[i] = g8e(rng8e); s4[i] = g8e(rng8e); }
        auto measureNoisyDualDialBias = [&](float amb) {
            SpatialParams tp;
            tp.spatialEnabled = true;
            tp.engineMode = EngineMode::WideStage3OA;
            tp.roomProfile = RoomProfile::Ambient;
            tp.stretchMaxDeg = 135.0f;
            tp.ambienceAmount = amb;
            eng.reset();
            eng.publishParams(tp);
            // Correlate output with centered dialogue s1 (orthogonal to s2/s3/s4) at exact engine delay!
            const int delay = eng.currentAlgoLatencySamples();
            double cL = 0.0, cR = 0.0, eS1 = 0.0;
            // Band-pass check via direct s1 correlation across steady blocks:
            // Compare total L/R power of (s1 + 2*HardL(s2) + 0.707*diff) minus (-s1 + 2*HardL(s2) + 0.707*diff) / 2!
            // Polarity-inversion exact isolation of centered dialogue s1 response (zero delay sensitivity!):
            std::vector<float> pOutL(totalS), pOutR(totalS), nOutL(totalS), nOutR(totalS);
            for (int sign = 0; sign < 2; ++sign) {
                const float sgn = (sign == 0) ? 1.0f : -1.0f;
                eng.reset();
                eng.publishParams(tp);
                for (int b = 0; b < nBlocks; ++b) {
                    for (int i = 0; i < 256; ++i) {
                        const size_t idx = static_cast<size_t>(b * 256 + i);
                        inL[static_cast<size_t>(i)] = 0.25f * (sgn * s1[idx] + 2.0f * s2[idx] + 0.707f * s3[idx]);
                        inR[static_cast<size_t>(i)] = 0.25f * (sgn * s1[idx] + 0.707f * s4[idx]);
                    }
                    eng.processStereoBlock(inL.data(), inR.data(), outL.data(), outR.data());
                    for (int i = 0; i < 256; ++i) {
                        const size_t idx = static_cast<size_t>(b * 256 + i);
                        if (sign == 0) { pOutL[idx] = outL[static_cast<size_t>(i)]; pOutR[idx] = outR[static_cast<size_t>(i)]; }
                        else           { nOutL[idx] = outL[static_cast<size_t>(i)]; nOutR[idx] = outR[static_cast<size_t>(i)]; }
                    }
                }
            }
            (void)delay; (void)eS1;
            for (size_t idx = 30 * 256; idx < totalS; ++idx) {
                const double dL = 0.5 * (double(pOutL[idx]) - double(nOutL[idx]));
                const double dR = 0.5 * (double(pOutR[idx]) - double(nOutR[idx]));
                cL += dL * dL;
                cR += dR * dR;
            }
            return 10.0 * std::log10((cL + 1e-18) / (cR + 1e-18));
        };
        const double db0   = measureNoisyDualDialBias(0.0f);
        const double db70  = measureNoisyDualDialBias(0.7f);
        const double db150 = measureNoisyDualDialBias(1.5f);
        CHECK(std::abs(db0) < 0.6 && std::abs(db70) < 0.6 && std::abs(db150) < 0.6,
              "Phase B Noisy Dual-Source Dialogue Balance (FATAL-1 Guard): 0%%=%+.2f, 70%%=%+.2f, 150%%=%+.2f dB (|err|<0.6)",
              db0, db70, db150);

        // leakCenter = 0.5 & 1.0 LR4 80 Hz crossover continuity for BOTH WideStage3OA and WideStage71OBR
        for (auto em : { EngineMode::WideStage3OA, EngineMode::WideStage71OBR }) {
            const char* emName = (em == EngineMode::WideStage3OA) ? "3OA" : "71OBR";
            for (float lk : { 0.5f, 1.0f }) {
                SpatialParams lp;
                lp.spatialEnabled = true;
                lp.engineMode = em;
                lp.roomProfile = RoomProfile::Ambient;
                lp.bassBypassEnabled = true;
                lp.bassBypassHz = 80.0f;
                lp.leakCenter = lk;
                float fDb[3] = {};
                const float fs3[3] = { 60.0f, 80.0f, 100.0f };
                for (int fi = 0; fi < 3; ++fi) {
                    eng.reset();
                    eng.publishParams(lp);
                    double e = 0.0;
                    for (int b = 0; b < 45; ++b) {
                        for (int i = 0; i < 256; ++i) {
                            const float x = 0.2f * std::sin(2.0f * kPi * fs3[fi] * static_cast<float>(b * 256 + i) / 48000.0f);
                            inL[static_cast<size_t>(i)] = x;
                            inR[static_cast<size_t>(i)] = x;
                        }
                        eng.processStereoBlock(inL.data(), inR.data(), outL.data(), outR.data());
                        if (b >= 25) for (int i = 0; i < 256; ++i) e += double(outL[static_cast<size_t>(i)]) * outL[static_cast<size_t>(i)];
                    }
                    fDb[fi] = 10.0f * std::log10(static_cast<float>(e / (20 * 256) + 1e-12));
                }
                const float notch = fDb[1] - 0.5f * (fDb[0] + fDb[2]);
                CHECK(std::abs(notch) < 1.5f,
                      "Phase B+C %s leakCenter=%.1f LR4 80Hz crossover notch = %+.2f dB (|err|<1.5)",
                      emName, lk, notch);
            }
        }

        // WideStage71OBR 0..180 deg phase sweep regression
        {
            SpatialParams pp;
            pp.spatialEnabled = true;
            pp.engineMode = EngineMode::WideStage71OBR;
            pp.roomProfile = RoomProfile::Ambient;
            pp.stretchMaxDeg = 90.0f;
            pp.bassBypassEnabled = false;
            float mn = 999.0f, mx = -999.0f, prev = 0.0f, maxStep = 0.0f;
            for (int deg = 0; deg <= 180; deg += 10) {
                eng.reset();
                eng.publishParams(pp);
                const float ph = static_cast<float>(deg) * (kPi / 180.0f);
                double e = 0.0;
                for (int b = 0; b < 45; ++b) {
                    for (int i = 0; i < 256; ++i) {
                        const float t = static_cast<float>(b * 256 + i) / 48000.0f;
                        inL[static_cast<size_t>(i)] = 0.25f * std::sin(2.0f * kPi * 1000.0f * t);
                        inR[static_cast<size_t>(i)] = 0.25f * std::sin(2.0f * kPi * 1000.0f * t + ph);
                    }
                    eng.processStereoBlock(inL.data(), inR.data(), outL.data(), outR.data());
                    if (b >= 25) {
                        for (int i = 0; i < 256; ++i) {
                            e += 0.5 * (double(outL[static_cast<size_t>(i)]) * outL[static_cast<size_t>(i)] +
                                        double(outR[static_cast<size_t>(i)]) * outR[static_cast<size_t>(i)]);
                        }
                    }
                }
                const float db = 10.0f * std::log10(static_cast<float>(e / (20 * 256) + 1e-12));
                if (deg > 0) maxStep = std::max(maxStep, std::abs(db - prev));
                prev = db; mn = std::min(mn, db); mx = std::max(mx, db);
            }
            CHECK((mx - mn) < 5.0f && maxStep < 1.5f,
                  "Phase B WideStage71OBR 0..180 phase sweep: span=%.2f dB (<5.0), maxStep=%.2f dB (<1.5)",
                  mx - mn, maxStep);
        }
    }
}

static void testAntiPhaseStability() {
    std::printf("\n=== Test 9: Pre-Widened Anti-Phase Guard (r_in = -0.45) ===\n");
    SpatialEngine eng;
    eng.prepare(48000);
    SpatialParams p;
    p.spatialEnabled = true;
    p.engineMode = EngineMode::WideStage3OA;
    p.roomProfile = RoomProfile::Ambient;
    p.ambienceAmount = 1.0f;
    eng.publishParams(p);

    std::mt19937 rng(999);
    std::normal_distribution<float> g(0.0f, 0.12f);
    std::vector<float> inL(256), inR(256), outL(256), outR(256);
    double eLL = 0.0, eRR = 0.0, eLR = 0.0;
    for (int b = 0; b < 100; ++b) {
        for (int i = 0; i < 256; ++i) {
            const float u = g(rng), v = g(rng);
            // Exact input correlation r_in = -0.45
            inL[static_cast<size_t>(i)] = u;
            inR[static_cast<size_t>(i)] = -0.45f * u + std::sqrt(1.0f - 0.45f * 0.45f) * v;
        }
        eng.processStereoBlock(inL.data(), inR.data(), outL.data(), outR.data());
        if (b >= 30) {
            for (int i = 0; i < 256; ++i) {
                eLL += double(outL[static_cast<size_t>(i)]) * outL[static_cast<size_t>(i)];
                eRR += double(outR[static_cast<size_t>(i)]) * outR[static_cast<size_t>(i)];
                eLR += double(outL[static_cast<size_t>(i)]) * outR[static_cast<size_t>(i)];
            }
        }
    }
    const double rOut = eLR / std::sqrt(std::max(eLL * eRR, 1e-24));
    CHECK(std::isfinite(rOut) && rOut > -0.70 && rOut < 0.10,
          "Pre-widened r_in=-0.45 -> bounded r_out=%+.3f (never explodes into hollow anti-phase)", rOut);
}

static void testNative71BypassAndHotExplosionGuard() {
    std::printf("\n=== Test 10: Native 7.1 BS.775 Bypass Downmix & Hot Explosion Feedback Guard ===\n");
    SpatialEngine eng;
    eng.prepare(48000);
    SpatialParams p;
    p.spatialEnabled = false; // Win+Alt+V Bypass!
    p.inputOverride = InputOverride::ForceNativeSurround;
    p.outputTarget = OutputTarget::Headphones;
    eng.publishParams(p);

    std::array<std::array<float, 256>, 8> inBuf{};
    std::array<const float*, 8> inPtrs{};
    for (int c = 0; c < 8; ++c) inPtrs[c] = inBuf[c].data();
    std::array<float, 256> outL{}, outR{};
    float* outPtrs[2] = { outL.data(), outR.data() };

    auto measureBypassCh = [&](int activeCh, float amp, double& dbL, double& dbR) {
        eng.reset();
        eng.publishParams(p);
        double eL = 0.0, eR = 0.0;
        for (int b = 0; b < 30; ++b) {
            for (int c = 0; c < 8; ++c) inBuf[c].fill(0.0f);
            for (int i = 0; i < 256; ++i) {
                const float ph = 2.0f * kPi * 500.0f * static_cast<float>(b * 256 + i) / 48000.0f;
                inBuf[static_cast<size_t>(activeCh)][static_cast<size_t>(i)] = amp * std::sin(ph);
            }
            eng.processBlock(inPtrs.data(), 8, outPtrs, 2);
            if (b >= 10) {
                for (int i = 0; i < 256; ++i) {
                    eL += double(outL[static_cast<size_t>(i)]) * outL[static_cast<size_t>(i)];
                    eR += double(outR[static_cast<size_t>(i)]) * outR[static_cast<size_t>(i)];
                }
            }
        }
        dbL = 10.0 * std::log10(std::max(eL / (20 * 256), 1e-12));
        dbR = 10.0 * std::log10(std::max(eR / (20 * 256), 1e-12));
    };

    double cL, cR, rlL, rlR, srL, srR;
    measureBypassCh(2, 0.25f, cL, cR);
    CHECK(cL > -22.0 && std::abs(cL - cR) < 0.2,
          "Bypass Center (ch 2) preserved cleanly: L=%.1f dB, R=%.1f dB", cL, cR);
    measureBypassCh(4, 0.25f, rlL, rlR);
    CHECK(rlL > -22.0 && rlL > rlR + 30.0,
          "Bypass Rear-Left (ch 4) preserved on Left: L=%.1f dB, R=%.1f dB", rlL, rlR);
    measureBypassCh(7, 0.25f, srL, srR);
    CHECK(srR > -22.0 && srR > srL + 30.0,
          "Bypass Side-Right (ch 7) preserved on Right: L=%.1f dB, R=%.1f dB", srL, srR);

    // 500 ms hot coherent 7.1 explosion (-3 dBFS/ch = 0.707 on all 8 channels) in Bypass must NOT trip feedback mute!
    eng.reset();
    eng.publishParams(p);
    float maxOutPeak = 0.0f;
    for (int b = 0; b < 100; ++b) {
        for (int i = 0; i < 256; ++i) {
            const float v = 0.707f * std::sin(2.0f * kPi * 60.0f * static_cast<float>(b * 256 + i) / 48000.0f);
            for (int c = 0; c < 8; ++c) inBuf[static_cast<size_t>(c)][static_cast<size_t>(i)] = v;
        }
        eng.processBlock(inPtrs.data(), 8, outPtrs, 2);
        for (int i = 0; i < 256; ++i) {
            maxOutPeak = std::max(maxOutPeak, std::max(std::abs(outL[static_cast<size_t>(i)]),
                                                        std::abs(outR[static_cast<size_t>(i)])));
        }
    }
    CHECK(eng.meters().feedbackTripped.load() == 0 && maxOutPeak <= 0.90f && maxOutPeak > 0.50f,
          "500 ms hot 7.1 explosion in Bypass: feedbackTripped=%d, bounded peak=%.3f (no false mute!)",
          eng.meters().feedbackTripped.load(), maxOutPeak);
}

static void testNative71LfeDryAndPhaseAlignment() {
    std::printf("\n=== Test 11: Native 7.1 LFE Dry Bypass (120 Hz LPF, 3-Room Parity & C+LFE Coherent Sum) ===\n");
    SpatialEngine eng;
    eng.prepare(48000);

    std::array<std::array<float, 256>, 8> inBuf{};
    std::array<const float*, 8> inPtrs{};
    for (int c = 0; c < 8; ++c) inPtrs[c] = inBuf[c].data();
    std::array<float, 256> outL{}, outR{};
    float* outPtrs[2] = { outL.data(), outR.data() };

    auto measureTone = [&](const SpatialParams& p, bool feedC, bool feedLfe, float freqHz) -> double {
        eng.reset();
        eng.publishParams(p);
        double e = 0.0;
        for (int b = 0; b < 45; ++b) {
            for (int c = 0; c < 8; ++c) inBuf[c].fill(0.0f);
            for (int i = 0; i < 256; ++i) {
                const float v = 0.15f * std::sin(2.0f * kPi * freqHz * static_cast<float>(b * 256 + i) / 48000.0f);
                if (feedC)   inBuf[2][static_cast<size_t>(i)] = v;
                if (feedLfe) inBuf[3][static_cast<size_t>(i)] = v;
            }
            eng.processBlock(inPtrs.data(), 8, outPtrs, 2);
            if (b >= 15) {
                for (int i = 0; i < 256; ++i) {
                    e += 0.5 * (double(outL[static_cast<size_t>(i)]) * outL[static_cast<size_t>(i)] +
                                double(outR[static_cast<size_t>(i)]) * outR[static_cast<size_t>(i)]);
                }
            }
        }
        return 10.0 * std::log10(std::max(e / (30 * 256), 1e-12));
    };

    SpatialParams p;
    p.spatialEnabled = true;
    p.inputOverride = InputOverride::ForceNativeSurround;
    p.outputTarget = OutputTarget::Headphones;
    p.roomProfile = RoomProfile::Ambient;
    p.nativeLfeDryBypass = true;
    p.nativeLfeGainDb = 0.0f;

    // 1. 120 Hz Butterworth LPF rolloff check
    const double lfe40  = measureTone(p, false, true, 40.0f);
    const double lfe120 = measureTone(p, false, true, 120.0f);
    const double lfe240 = measureTone(p, false, true, 240.0f);
    const double lfe480 = measureTone(p, false, true, 480.0f);
    CHECK(std::abs((lfe120 - lfe40) - (-3.0)) < 0.7 && (lfe240 - lfe40) < -11.5 && (lfe480 - lfe40) < -23.0,
          "LFE 120 Hz LPF rolloff: 40Hz=%.1f, 120Hz(%+.1f), 240Hz(%+.1f), 480Hz(%+.1f) dB",
          lfe40, lfe120 - lfe40, lfe240 - lfe40, lfe480 - lfe40);

    // 2. Room parity across Ambient / Direct / Reverberant (<0.2 dB spread!)
    p.roomProfile = RoomProfile::Direct;
    const double lfeDir = measureTone(p, false, true, 60.0f);
    p.roomProfile = RoomProfile::Reverberant;
    const double lfeRev = measureTone(p, false, true, 60.0f);
    p.roomProfile = RoomProfile::Ambient;
    const double lfeAmb = measureTone(p, false, true, 60.0f);
    const double roomSpan = std::max({lfeAmb, lfeDir, lfeRev}) - std::min({lfeAmb, lfeDir, lfeRev});
    CHECK(roomSpan < 0.25, "Dry LFE 60 Hz 3-room parity: Amb=%.2f, Dir=%.2f, Rev=%.2f (span=%.2f dB)",
          lfeAmb, lfeDir, lfeRev, roomSpan);

    // 3. Coherent C + LFE phase alignment (must sum constructively within 0.6 dB of linear sum at 40/60/80 Hz!)
    p.roomProfile = RoomProfile::Direct;
    for (float f : { 40.0f, 60.0f, 80.0f }) {
        const double dC   = measureTone(p, true, false, f);
        const double dLfe = measureTone(p, false, true, f);
        const double dSum = measureTone(p, true, true, f);
        const double expected = 20.0 * std::log10(std::pow(10.0, dC / 20.0) + std::pow(10.0, dLfe / 20.0));
        CHECK(std::abs(dSum - expected) < 0.6,
              "Coherent C+LFE @ %.0f Hz: actual=%.2f dB vs in-phase=%.2f dB (err=%+.2f dB)",
              f, dSum, expected, dSum - expected);
    }

    // 4. Gain slider accuracy (+6 dB and -6 dB)
    p.nativeLfeGainDb = +6.0f;
    const double lfePlus6 = measureTone(p, false, true, 60.0f);
    p.nativeLfeGainDb = -6.0f;
    const double lfeMinus6 = measureTone(p, false, true, 60.0f);
    CHECK(std::abs((lfePlus6 - lfeDir) - 6.0) < 0.3 && std::abs((lfeMinus6 - lfeDir) - (-6.0)) < 0.3,
          "LFE gain accuracy: +6dB -> %+.2f dB, -6dB -> %+.2f dB", lfePlus6 - lfeDir, lfeMinus6 - lfeDir);
}

static void testNative71SurroundTrimAndDialogueBoost() {
    std::printf("\n=== Test 12: Native 7.1 Surround Trim & Center Dialogue Clarity ===\n");
    SpatialEngine eng;
    eng.prepare(48000);

    std::array<std::array<float, 256>, 8> inBuf{};
    std::array<const float*, 8> inPtrs{};
    for (int c = 0; c < 8; ++c) inPtrs[c] = inBuf[c].data();
    std::array<float, 256> outL{}, outR{};
    float* outPtrs[2] = { outL.data(), outR.data() };

    auto measureCh = [&](const SpatialParams& p, int chIdx) -> double {
        eng.reset();
        eng.publishParams(p);
        double e = 0.0;
        for (int b = 0; b < 40; ++b) {
            for (int c = 0; c < 8; ++c) inBuf[c].fill(0.0f);
            for (int i = 0; i < 256; ++i) {
                inBuf[static_cast<size_t>(chIdx)][static_cast<size_t>(i)] =
                    0.15f * std::sin(2.0f * kPi * 1000.0f * static_cast<float>(b * 256 + i) / 48000.0f);
            }
            eng.processBlock(inPtrs.data(), 8, outPtrs, 2);
            if (b >= 15) {
                for (int i = 0; i < 256; ++i) {
                    e += 0.5 * (double(outL[static_cast<size_t>(i)]) * outL[static_cast<size_t>(i)] +
                                double(outR[static_cast<size_t>(i)]) * outR[static_cast<size_t>(i)]);
                }
            }
        }
        return 10.0 * std::log10(std::max(e / (25 * 256), 1e-12));
    };

    SpatialParams p;
    p.spatialEnabled = true;
    p.inputOverride = InputOverride::ForceNativeSurround;
    p.outputTarget = OutputTarget::Headphones;
    p.roomProfile = RoomProfile::Direct;
    p.nativeSurroundTrimDb = 0.0f;
    const double fl0 = measureCh(p, 0);
    const double sl0 = measureCh(p, 6);
    const double rl0 = measureCh(p, 4);

    p.nativeSurroundTrimDb = +6.0f;
    const double fl6 = measureCh(p, 0);
    const double sl6 = measureCh(p, 6);
    const double rl6 = measureCh(p, 4);
    CHECK(std::abs(fl6 - fl0) < 0.05 && std::abs((sl6 - sl0) - 6.0) < 0.25 && std::abs((rl6 - rl0) - 6.0) < 0.25,
          "Surround trim +6 dB: FL delta=%+.2f dB, SL delta=%+.2f dB, RL delta=%+.2f dB",
          fl6 - fl0, sl6 - sl0, rl6 - rl0);

    // Green 7.1 Center dialogue clarity (`vocalDirectMix`) boost check
    p.nativeSurroundTrimDb = 0.0f;
    p.roomProfile = RoomProfile::Ambient;
    p.vocalDirectMix = 0.0f;
    const double c0 = measureCh(p, 2);
    p.vocalDirectMix = 1.0f;
    const double c1 = measureCh(p, 2);
    CHECK((c1 - c0) > 2.5 && (c1 - c0) < 4.5,
          "Native 7.1 Center vocalDirectMix 0->100%% boosts dialogue by %+.2f dB (expected ~+3.5 dB)", c1 - c0);
}

static void testPostBinauralHpCalEqIsolationAndBitExactMusic() {
    std::printf("\n=== Test 13: Post-Binaural 2ch hpCalEq Isolation, High-Q AutoEq & WideStage3OA Bit-Exact Parity ===\n");
    SpatialEngine engA, engB;
    engA.prepare(48000);
    engB.prepare(48000);

    SpatialParams pOff;
    pOff.spatialEnabled = true;
    pOff.engineMode = EngineMode::WideStage3OA;
    pOff.roomProfile = RoomProfile::Ambient;
    pOff.hpCalEqEnabled = false;

    // 1. Bit-exact parity for WideStage3OA music when hpCalEqEnabled == false
    engA.publishParams(pOff);
    engB.publishParams(pOff);
    std::vector<float> inL(256), inR(256), outAL(256), outAR(256), outBL(256), outBR(256);
    double maxDiff = 0.0;
    for (int b = 0; b < 25; ++b) {
        for (int i = 0; i < 256; ++i) {
            const float t = static_cast<float>(b * 256 + i) / 48000.0f;
            inL[static_cast<size_t>(i)] = 0.2f * std::sin(2.0f * kPi * 440.0f * t);
            inR[static_cast<size_t>(i)] = 0.2f * std::sin(2.0f * kPi * 660.0f * t);
        }
        engA.processStereoBlock(inL.data(), inR.data(), outAL.data(), outAR.data());
        engB.processStereoBlock(inL.data(), inR.data(), outBL.data(), outBR.data());
        for (int i = 0; i < 256; ++i) {
            maxDiff = std::max(maxDiff, std::abs(double(outAL[static_cast<size_t>(i)]) - double(outBL[static_cast<size_t>(i)])));
            maxDiff = std::max(maxDiff, std::abs(double(outAR[static_cast<size_t>(i)]) - double(outBR[static_cast<size_t>(i)])));
        }
    }
    CHECK(maxDiff == 0.0, "WideStage3OA bit-exact with hpCalEqEnabled=false (maxDiff=%.3e)", maxDiff);

    // 2. High-Q AutoEq (>5 kHz, Q=6.0) preserved (no Q=2.5 clamp!) & headroom-guarded equal-loudness + 0 RT allocs!
    SpatialParams pOn = pOff;
    pOn.hpCalEqEnabled = true;
    pOn.hpCalEqStrength = 1.0f;
    pOn.hpCalPeqCount = 1;
    pOn.hpCalPeq[0] = { true, 0, 7000.0f, +6.0f, 6.0f };

    // Verify Q=6.0 skirt is truly preserved (narrower than Custom EQ's Q=2.5 clamp by > 1.7 dB at 8500 Hz!)
    EqBank hpBank, custBank;
    hpBank.prepare(48000.0);
    custBank.prepare(48000.0);
    hpBank.updateFromHpCalParams(pOn, true, true);
    SpatialParams pCust = pOff;
    pCust.eqEnabled = true;
    pCust.useCustomPeq = true;
    pCust.eqStrength = 1.0f;
    pCust.customPeqCount = 1;
    pCust.customPeq[0] = pOn.hpCalPeq[0];
    custBank.updateFromParams(pCust);
    const float hpMag7k = hpBank.evalMagnitudeDb(7000.0f);
    const float hpMag85 = hpBank.evalMagnitudeDb(8500.0f);
    const float custMag85 = custBank.evalMagnitudeDb(8500.0f);

    g_rtAllocCount = 0;
    g_forbidRtAlloc = true;
    engA.publishParams(pOn);
    for (int b = 0; b < 30; ++b) {
        for (int i = 0; i < 256; ++i) {
            const float t = static_cast<float>(b * 256 + i) / 48000.0f;
            inL[static_cast<size_t>(i)] = inR[static_cast<size_t>(i)] = 0.12f * std::sin(2.0f * kPi * 7000.0f * t);
        }
        engA.processStereoBlock(inL.data(), inR.data(), outAL.data(), outAR.data());
    }
    const float autoPre = engA.meters().hpCalAutoPreampDb.load();
    engA.publishParams(pOff); // Live disable ramp
    for (int b = 0; b < 5; ++b) {
        engA.processStereoBlock(inL.data(), inR.data(), outAL.data(), outAR.data());
    }
    g_forbidRtAlloc = false;
    const int rtAllocs = g_rtAllocCount;
    // With kMaxAutoNetPeakDb = +3.0 dB ceiling, a +6.0 dB peak gets -3.0 dB headroom guard!
    CHECK(rtAllocs == 0 && hpMag7k > 5.7f && (custMag85 - hpMag85) > 1.7f &&
          autoPre <= -2.9f && autoPre >= -3.3f,
          "hpCalEq high-Q 7kHz +6dB (Q=6): 7k=%+.2fdB, 8.5k skirt=%.2f vs clamped=%.2f, pre=%.2fdB, allocs=%d",
          hpMag7k, hpMag85, custMag85, autoPre, rtAllocs);
}

// -----------------------------------------------------------------------------
// Test 14: Dolby-Style Perceptual Volume Leveler (Bit-Exact Off, Full/Louder Lift,
//          Burst Taming, Noise-Floor/Silence Freeze, Stereo ILD Preservation, Peak Guard)
// -----------------------------------------------------------------------------
static void testDolbyVolumeLeveler() {
    std::printf("\n=== Test 14: Lightweight Transparent -14 LUFS Volume Leveler ===\n");
    constexpr double kFs = 48000.0;
    VolumeLeveler lv;
    lv.prepare(kFs);

    // 1. Bit-exact zero modification when Off
    {
        std::vector<float> wL(4800), wR(4800), dL(4800), dR(4800);
        for (int i = 0; i < 4800; ++i) {
            const float s = 0.15f * std::sin(2.0f * kPi * 1000.0f * float(i) / float(kFs));
            wL[static_cast<size_t>(i)] = dL[static_cast<size_t>(i)] = s;
            wR[static_cast<size_t>(i)] = dR[static_cast<size_t>(i)] = s * 0.5f;
        }
        lv.process(wL.data(), wR.data(), dL.data(), dR.data(), 4800, LevelerStrength::Off);
        double maxDiff = 0.0;
        for (int i = 0; i < 4800; ++i) {
            maxDiff = std::max(maxDiff, std::abs(double(wL[static_cast<size_t>(i)]) - double(dL[static_cast<size_t>(i)])));
            maxDiff = std::max(maxDiff, std::abs(double(wR[static_cast<size_t>(i)]) - double(dR[static_cast<size_t>(i)])));
        }
        CHECK(maxDiff == 0.0 && lv.lastGainDb() == 0.0f,
              "VolumeLeveler OFF is 100%% bit-exact 0-CPU transparent (maxDiff=%.3e)", maxDiff);
    }

    auto measureGainForAmp = [&](float amp, float lrRatio = 1.0f, double fs = 48000.0) {
        VolumeLeveler t;
        t.prepare(fs);
        const int kN = static_cast<int>(std::lround(fs * 2.0));  // 2.0 s settle
        std::vector<float> wL(static_cast<size_t>(kN)), wR(static_cast<size_t>(kN));
        std::vector<float> dL(static_cast<size_t>(kN)), dR(static_cast<size_t>(kN));
        for (int i = 0; i < kN; ++i) {
            const float s = amp * std::sin(2.0f * kPi * 1000.0f * float(i) / float(fs));
            wL[static_cast<size_t>(i)] = dL[static_cast<size_t>(i)] = s;
            wR[static_cast<size_t>(i)] = dR[static_cast<size_t>(i)] = s * lrRatio;
        }
        t.process(wL.data(), wR.data(), dL.data(), dR.data(), kN, LevelerStrength::Medium);
        double inSq = 0.0, outSq = 0.0, outLSq = 0.0, outRSq = 0.0;
        double maxDiff = 0.0;
        float maxPk = 0.0f;
        for (int i = kN / 2; i < kN; ++i) {
            const size_t k = static_cast<size_t>(i);
            inSq   += double(dL[k]) * dL[k] + double(dR[k]) * dR[k];
            outSq  += double(wL[k]) * wL[k] + double(wR[k]) * wR[k];
            outLSq += double(wL[k]) * wL[k];
            outRSq += double(wR[k]) * wR[k];
            maxDiff = std::max(maxDiff, std::abs(double(wL[k]) - double(dL[k])));
            maxDiff = std::max(maxDiff, std::abs(double(wR[k]) - double(dR[k])));
            maxPk = std::max(maxPk, std::max(std::abs(wL[k]), std::abs(wR[k])));
        }
        struct Res { double gainDb; double outIldDb; float maxPk; double maxDiff; };
        return Res{
            10.0 * std::log10(std::max(outSq, 1e-18) / std::max(inSq, 1e-18)),
            10.0 * std::log10(std::max(outLSq, 1e-18) / std::max(outRSq, 1e-18)),
            maxPk, maxDiff
        };
    };

    // 2. Transparent -14 LUFS deadzone ([-16.5, -11.5] LUFS): normal streaming music/videos are 100% untouched!
    const auto rApple   = measureGainForAmp(0.158f, 1.0f);  // ~ -16.06 LUFS (Apple Music norm)
    const auto rStream  = measureGainForAmp(0.180f, 1.0f);  // ~ -14.93 LUFS (Spotify/YouTube norm)
    const auto rHotPop  = measureGainForAmp(0.250f, 1.0f);  // ~ -12.08 LUFS (loud pop master)
    CHECK(rApple.maxDiff == 0.0 && rStream.maxDiff == 0.0 && rHotPop.maxDiff == 0.0,
          "Deadzone [-16.5..-11.5 LUFS] bit-exact 0.00 dB transparency: -16.1=%+.3f, -14.9=%+.3f, -12.1=%+.3f dB",
          rApple.gainDb, rStream.gainDb, rHotPop.gainDb);

    // 3. Normal -14 LUFS dynamic signal with -1.0 dBFS drum peaks must pass 100% bit-exact (boost-only peak guard!)
    {
        VolumeLeveler t;
        t.prepare(kFs);
        constexpr int kN = 96000;
        std::vector<float> wL(kN), wR(kN), dL(kN), dR(kN);
        for (int i = 0; i < kN; ++i) {
            const int cyc = i % 24000; // 120 BPM transient peak (-1.0 dBFS = 0.891) every 0.5 s over -15 LUFS bed
            const float env = (cyc < 240) ? 0.890f : 0.165f;
            const float s = env * std::sin(2.0f * kPi * 1000.0f * float(i) / float(kFs));
            wL[static_cast<size_t>(i)] = dL[static_cast<size_t>(i)] = s;
            wR[static_cast<size_t>(i)] = dR[static_cast<size_t>(i)] = s;
        }
        t.process(wL.data(), wR.data(), dL.data(), dR.data(), kN, LevelerStrength::Medium);
        double maxDiff = 0.0;
        for (int i = 0; i < kN; ++i) {
            maxDiff = std::max(maxDiff, std::abs(double(wL[static_cast<size_t>(i)]) - double(dL[static_cast<size_t>(i)])));
        }
        CHECK(maxDiff == 0.0,
              "Dynamic -14 LUFS music with -1.0 dBFS peaks passes 100%% bit-exact untouched (maxDiff=%.3e)", maxDiff);
    }

    // 4. Quiet dialogue lifted smoothly; high-DR music gently lifted with exact ILD; loud blasts tamed; hiss guarded
    const auto rQuiet   = measureGainForAmp(0.050f, 1.0f);  // ~ -26.06 LUFS quiet movie dialogue
    const auto rWhisper = measureGainForAmp(0.025f, 1.0f);  // ~ -32.08 LUFS very quiet speech
    const auto rPanned  = measureGainForAmp(0.140f, 0.5f);  // ~ -19.16 LUFS high-DR music with +6.02 dB L/R ILD
    const auto rLoud    = measureGainForAmp(0.650f, 1.0f);  // ~ -3.78 LUFS loud blast
    const auto rHiss    = measureGainForAmp(0.002f, 1.0f);  // ~ -54.02 LUFS background hiss

    CHECK(rQuiet.gainDb >= 4.0 && rQuiet.gainDb <= 5.5,
          "Quiet movie/dialogue (~-26 LUFS) smoothly lifted: %+.2f dB", rQuiet.gainDb);
    CHECK(rWhisper.gainDb >= 6.8 && rWhisper.gainDb <= 9.2,
          "Very quiet speech (~-32 LUFS) comfortably lifted: %+.2f dB", rWhisper.gainDb);
    CHECK(rPanned.gainDb >= 0.5 && rPanned.gainDb <= 1.3,
          "High-DR music (~-19.2 LUFS) gently touched without squashing dynamics: %+.2f dB", rPanned.gainDb);
    CHECK(std::abs(rPanned.outIldDb - 6.0206) < 0.02,
          "Stereo-linked processing preserves 3D binaural ILD exactly (%.3f dB vs 6.021 dB)", rPanned.outIldDb);
    CHECK(rLoud.gainDb < -3.5 && rLoud.maxPk < 0.90f,
          "Loud blast (~-3.8 LUFS) tamed cleanly without clipping: gain=%+.2f dB, peak=%.3f (<0.90)",
          rLoud.gainDb, rLoud.maxPk);
    CHECK(std::abs(rHiss.gainDb) < 0.5,
          "Noise-floor guard prevents boosting -54 LUFS hiss/hum: %+.2f dB (<0.5 dB)", rHiss.gainDb);

    // 5. Fast 20 dB loud-to-quiet drop recovery (-11 LUFS chorus -> -31 LUFS speech must lift > +3.0 dB within 3.0 s)
    {
        VolumeLeveler t;
        t.prepare(kFs);
        constexpr int kLoudN = 96000;   // 2.0 s @ -11 LUFS (amp=0.28)
        constexpr int kDropN = 144000;  // 3.0 s @ -31 LUFS (amp=0.028)
        std::vector<float> wL(kLoudN + kDropN), wR(kLoudN + kDropN), dL(kLoudN + kDropN), dR(kLoudN + kDropN);
        for (int i = 0; i < kLoudN + kDropN; ++i) {
            const float a = (i < kLoudN) ? 0.28f : 0.028f;
            const float s = a * std::sin(2.0f * kPi * 1000.0f * float(i) / float(kFs));
            wL[static_cast<size_t>(i)] = dL[static_cast<size_t>(i)] = s;
            wR[static_cast<size_t>(i)] = dR[static_cast<size_t>(i)] = s;
        }
        t.process(wL.data(), wR.data(), dL.data(), dR.data(), kLoudN + kDropN, LevelerStrength::Medium);
        const float gainAt3s = t.lastGainDb();
        CHECK(gainAt3s > 3.0f && gainAt3s < 9.1f,
              "20 dB drop (-11 -> -31 LUFS) recovers cleanly within 3.0 s: %+.2f dB (> +3.0 dB)", gainAt3s);
    }

    // 6. State-machine safety: OFF->ON after 3s silence, ON->OFF fast bypass in <=50ms, rapid ON->OFF->ON click-free,
    //    and exact bit-identical block-size invariance (numSamples = 17 vs 256)!
    {
        VolumeLeveler t;
        t.prepare(kFs);
        std::vector<float> z(48000, 0.0f);
        for (int s = 0; s < 3; ++s) {
            t.process(z.data(), z.data(), z.data(), z.data(), 48000, LevelerStrength::Medium);
        }
        // Now feed -16.0 LUFS after 3 s silence -> must remain exact 0.00 dB (zero cold-start false boost!)
        std::vector<float> wL(48000), wR(48000), dL(48000), dR(48000);
        for (int i = 0; i < 48000; ++i) {
            const float x = 0.158f * std::sin(2.0f * kPi * 1000.0f * float(i) / float(kFs));
            wL[static_cast<size_t>(i)] = dL[static_cast<size_t>(i)] = x;
            wR[static_cast<size_t>(i)] = dR[static_cast<size_t>(i)] = x;
        }
        t.process(wL.data(), wR.data(), dL.data(), dR.data(), 48000, LevelerStrength::Medium);
        CHECK(std::abs(t.lastGainDb()) < 0.05f,
              "OFF->ON during 3s silence then -16 LUFS audio: zero false boost (%+.3f dB)", t.lastGainDb());

        // Boost quiet signal, then toggle ON->OFF->ON mid-ramp (10ms) and verify zero click, then ON->OFF bit-exact in 50ms
        std::vector<float> qL(96000), qR(96000), qdL(96000), qdR(96000);
        for (int i = 0; i < 96000; ++i) {
            const float x = 0.04f * std::sin(2.0f * kPi * 440.0f * float(i) / float(kFs));
            qL[static_cast<size_t>(i)] = qdL[static_cast<size_t>(i)] = x;
            qR[static_cast<size_t>(i)] = qdR[static_cast<size_t>(i)] = x;
        }
        t.process(qL.data(), qR.data(), qdL.data(), qdR.data(), 72000, LevelerStrength::Medium);
        // 10 ms OFF (480 samples) then back ON (480 samples)
        t.process(qL.data() + 72000, qR.data() + 72000, qdL.data() + 72000, qdR.data() + 72000, 480, LevelerStrength::Off);
        t.process(qL.data() + 72480, qR.data() + 72480, qdL.data() + 72480, qdR.data() + 72480, 480, LevelerStrength::Medium);
        float maxStep = 0.0f;
        for (int i = 71990; i < 72960; ++i) {
            maxStep = std::max(maxStep, std::abs(qL[static_cast<size_t>(i)] - qL[static_cast<size_t>(i - 1)]));
        }
        // Now OFF for 50 ms (2400 samples) -> must reach exact bit-identical bypass after 30 ms!
        t.process(qL.data() + 72960, qR.data() + 72960, qdL.data() + 72960, qdR.data() + 72960, 2400, LevelerStrength::Off);
        double tailDiff = 0.0;
        for (int i = 72960 + 1600; i < 72960 + 2400; ++i) {
            tailDiff = std::max(tailDiff, std::abs(double(qL[static_cast<size_t>(i)]) - double(qdL[static_cast<size_t>(i)])));
        }
        CHECK(maxStep < 0.02f && tailDiff == 0.0 && t.lastGainDb() == 0.0f,
              "Rapid ON->OFF->ON click-free (maxStep=%.4f < 0.02) & ON->OFF exact bypass in 33ms (tailDiff=%.3e)",
              maxStep, tailDiff);

        // Non-multiple-of-32 block-size invariance (17 vs 256 samples -> exact bit-identical!)
        VolumeLeveler a, b;
        a.prepare(kFs); b.prepare(kFs);
        constexpr int kLen = 4096;
        std::vector<float> aL(kLen), aR(kLen), bL(kLen), bR(kLen), refL(kLen), refR(kLen);
        for (int i = 0; i < kLen; ++i) {
            const float x = 0.04f * std::sin(2.0f * kPi * 1000.0f * float(i) / float(kFs));
            aL[static_cast<size_t>(i)] = bL[static_cast<size_t>(i)] = refL[static_cast<size_t>(i)] = x;
            aR[static_cast<size_t>(i)] = bR[static_cast<size_t>(i)] = refR[static_cast<size_t>(i)] = x * 0.7f;
        }
        for (int p = 0; p < kLen; p += 256) {
            a.process(aL.data() + p, aR.data() + p, refL.data() + p, refR.data() + p, std::min(256, kLen - p), LevelerStrength::Medium);
        }
        for (int p = 0; p < kLen; p += 17) {
            b.process(bL.data() + p, bR.data() + p, refL.data() + p, refR.data() + p, std::min(17, kLen - p), LevelerStrength::Medium);
        }
        double blkDiff = 0.0;
        for (int i = 0; i < kLen; ++i) {
            blkDiff = std::max(blkDiff, std::abs(double(aL[static_cast<size_t>(i)]) - double(bL[static_cast<size_t>(i)])));
            blkDiff = std::max(blkDiff, std::abs(double(aR[static_cast<size_t>(i)]) - double(bR[static_cast<size_t>(i)])));
        }
        CHECK(blkDiff == 0.0, "Block-size invariance (17 vs 256 samples) is bit-exact (maxDiff=%.3e)", blkDiff);
    }
}

// -----------------------------------------------------------------------------
// Test 15: Phase A 2.0 ms Zero-Overshoot Lookahead True-Peak Safety Limiter
// -----------------------------------------------------------------------------
static void testZeroOvershootLookaheadLimiter() {
    std::printf("\n=== Test 15: Phase A 2.0 ms Zero-Overshoot Lookahead True-Peak Limiter ===\n");
    const float kCeil = std::pow(10.0f, -1.0f / 20.0f);

    // 1. Exact latency at 48 kHz (96 samples) & 96 kHz (192 samples) via Dirac impulse
    for (double fs : { 48000.0, 96000.0 }) {
        const int expected = static_cast<int>(std::lround(fs * 0.002));
        TruePeakSafetyLimiter lim;
        lim.prepare(fs, 2, -1.0f, 2.0f);
        std::vector<float> bL(512, 0.0f), bR(512, 0.0f);
        bL[32] = 0.5f;
        bR[32] = 0.5f;
        float* ptrs[2] = { bL.data(), bR.data() };
        lim.process(ptrs, 2, 512, true);
        int bestIdx = -1;
        float bestVal = 0.0f;
        for (int i = 0; i < 512; ++i) {
            if (std::abs(bL[static_cast<size_t>(i)]) > bestVal) {
                bestVal = std::abs(bL[static_cast<size_t>(i)]);
                bestIdx = i;
            }
        }
        CHECK(lim.latencySamples() == expected && (bestIdx - 32) == expected && std::abs(bestVal - 0.5f) == 0.0f,
              "Limiter %.0f Hz exact latency=%d (reported %d), bit-exact impulse amp=%.6f",
              fs, bestIdx - 32, lim.latencySamples(), bestVal);
    }

    // 2. Long-run bit-exact unity transparency on normal (-15 LUFS) stereo signal (no float boxcar drift!)
    {
        TruePeakSafetyLimiter lim;
        lim.prepare(48000.0, 2, -1.0f, 2.0f);
        const int L = lim.latencySamples();
        const int N = 48000; // 1.0 s
        std::vector<float> origL(N), origR(N), bufL(N), bufR(N);
        for (int i = 0; i < N; ++i) {
            origL[static_cast<size_t>(i)] = bufL[static_cast<size_t>(i)] = 0.25f * std::sin(2.0f * kPi * 440.0f * i / 48000.0f);
            origR[static_cast<size_t>(i)] = bufR[static_cast<size_t>(i)] = 0.20f * std::sin(2.0f * kPi * 733.0f * i / 48000.0f);
        }
        float* ptrs[2] = { bufL.data(), bufR.data() };
        lim.process(ptrs, 2, N, true);
        double maxDiff = 0.0;
        for (int i = L; i < N; ++i) {
            maxDiff = std::max(maxDiff, std::abs(double(bufL[static_cast<size_t>(i)]) - double(origL[static_cast<size_t>(i - L)])));
            maxDiff = std::max(maxDiff, std::abs(double(bufR[static_cast<size_t>(i)]) - double(origR[static_cast<size_t>(i - L)])));
        }
        CHECK(maxDiff == 0.0 && lim.hardClampHits() == 0,
              "Bit-exact unity transparency over 48k samples (maxDiff=%.3e, clampHits=%llu)",
              maxDiff, static_cast<unsigned long long>(lim.hardClampHits()));
    }

    // 3. Zero hard-clamp hits on brutal +8 dBFS step/impulse/chirp transients AND fs/4 inter-sample peaks + 0 RT allocs!
    {
        TruePeakSafetyLimiter lim;
        lim.prepare(48000.0, 8, -1.0f, 2.0f);
        std::array<std::vector<float>, 8> ch;
        float* ptrs[8];
        for (int c = 0; c < 8; ++c) { ch[c].assign(256, 0.0f); ptrs[c] = ch[c].data(); }

        std::mt19937 rng(777);
        std::normal_distribution<float> gn(0.0f, 0.85f);
        float maxSample = 0.0f;
        float maxInterp = 0.0f;
        float prev[8][3] = {};

        g_rtAllocCount = 0;
        g_forbidRtAlloc = true;
        for (int b = 0; b < 60; ++b) {
            for (int i = 0; i < 256; ++i) {
                const int gIdx = b * 256 + i;
                for (int c = 0; c < 8; ++c) {
                    float v = 0.0f;
                    if (b == 5 && i == 100 && c == 0) v = 2.50f;                     // +8 dBFS Dirac impulse
                    else if (b == 12 && i >= 64 && i < 128 && c == 1) v = 2.40f;     // +7.6 dBFS step
                    else if (b >= 20 && b < 30 && c < 2) {                           // fs/4 worst-case inter-sample peak (+A,+A,-A,-A)
                        v = (((gIdx >> 1) & 1) == 0 ? 1.80f : -1.80f);
                    } else if (b >= 35 && b < 55 && c < 2) {                         // dense hot broadband peaks
                        v = gn(rng);
                    }
                    ch[static_cast<size_t>(c)][static_cast<size_t>(i)] = v;
                }
            }
            lim.process(ptrs, 8, 256, false);
            for (int i = 0; i < 256; ++i) {
                for (int c = 0; c < 8; ++c) {
                    const float x3 = ch[static_cast<size_t>(c)][static_cast<size_t>(i)];
                    const float x2 = prev[c][0], x1 = prev[c][1], x0 = prev[c][2];
                    prev[c][2] = x1; prev[c][1] = x2; prev[c][0] = x3;
                    maxSample = std::max(maxSample, std::abs(x3));
                    const float a = -0.5f * x0 + 1.5f * x1 - 1.5f * x2 + 0.5f * x3;
                    const float bb = x0 - 2.5f * x1 + 2.0f * x2 - 0.5f * x3;
                    const float d = -0.5f * x0 + 0.5f * x2;
                    const float e = x1;
                    for (float t : { 0.25f, 0.50f, 0.75f }) {
                        const float yt = ((a * t + bb) * t + d) * t + e;
                        maxInterp = std::max(maxInterp, std::abs(yt));
                    }
                }
            }
        }
        g_forbidRtAlloc = false;
        const int rtAllocs = g_rtAllocCount;
        CHECK(lim.hardClampHits() == 0 && maxSample <= kCeil + 1e-5f && maxInterp <= kCeil + 2e-4f && rtAllocs == 0,
              "Brutal +8 dBFS transients & fs/4 TP: clampHits=%llu (==0), maxSample=%.5f, max4xTP=%.5f (ceil=%.5f), rtAllocs=%d",
              static_cast<unsigned long long>(lim.hardClampHits()), maxSample, maxInterp, kCeil, rtAllocs);
    }

    // 4. Dual-time-constant release: sustained hot 50 Hz bass envelope has low ripple (<0.20 dB) vs transient recovery
    {
        TruePeakSafetyLimiter lim;
        lim.prepare(48000.0, 2, -1.0f, 2.0f);
        const int N = 48000; // 1.0 s sustained +4 dBFS 50 Hz bass
        std::vector<float> bL(N), bR(N);
        for (int i = 0; i < N; ++i) {
            const float x = 1.60f * std::sin(2.0f * kPi * 50.0f * i / 48000.0f);
            bL[static_cast<size_t>(i)] = bR[static_cast<size_t>(i)] = x;
        }
        float* ptrs[2] = { bL.data(), bR.data() };
        lim.process(ptrs, 2, N, false);
        // Measure cycle-to-cycle peak envelope stability over last 0.5 s + zero hard clamps
        float minCyclePk = 999.0f, maxCyclePk = 0.0f;
        const int cyc = 960; // 48000 / 50
        for (int start = 24000; start + cyc <= N; start += cyc) {
            float pk = 0.0f;
            for (int i = start; i < start + cyc; ++i) pk = std::max(pk, std::abs(bL[static_cast<size_t>(i)]));
            minCyclePk = std::min(minCyclePk, pk);
            maxCyclePk = std::max(maxCyclePk, pk);
        }
        const float rippleDb = 20.0f * std::log10(maxCyclePk / std::max(minCyclePk, 1e-6f));
        CHECK(lim.hardClampHits() == 0 && rippleDb < 0.25f && maxCyclePk <= kCeil + 1e-5f,
              "Sustained +4 dBFS 50 Hz bass dual-release: clampHits=%llu, cycleRipple=%.3f dB (<0.25), pk=%.5f",
              static_cast<unsigned long long>(lim.hardClampHits()), rippleDb, maxCyclePk);
    }

    // 5. Thread-safe feedback trip/clear, NaN/Inf input sanitization, and SpatialEngine Hard-Bypass meter propagation!
    {
        TruePeakSafetyLimiter lim;
        lim.prepare(48000.0, 2, -1.0f, 2.0f);
        std::vector<float> bL(256, 1.2f), bR(256, 1.2f);
        float* ptrs[2] = { bL.data(), bR.data() };
        for (int b = 0; b < 15; ++b) {
            std::fill(bL.begin(), bL.end(), 1.2f);
            std::fill(bR.begin(), bR.end(), 1.2f);
            lim.process(ptrs, 2, 256, true);
        }
        const bool didTrip = lim.isFeedbackTripped();
        lim.clearFeedbackTrip();
        // Inject NaN + quiet valid sine -> verify recovery & zero NaN output
        for (int i = 0; i < 256; ++i) {
            bL[static_cast<size_t>(i)] = (i == 10) ? std::numeric_limits<float>::quiet_NaN() : 0.2f;
            bR[static_cast<size_t>(i)] = (i == 20) ? std::numeric_limits<float>::infinity()  : 0.2f;
        }
        lim.process(ptrs, 2, 256, true);
        bool allFinite = true;
        for (int i = 0; i < 256; ++i) {
            if (!std::isfinite(bL[static_cast<size_t>(i)]) || !std::isfinite(bR[static_cast<size_t>(i)])) allFinite = false;
        }
        CHECK(didTrip && !lim.isFeedbackTripped() && allFinite,
              "Feedback trip/clear + NaN/Inf sanitization: didTrip=%d, cleared=%d, allFinite=%d",
              didTrip ? 1 : 0, lim.isFeedbackTripped() ? 0 : 1, allFinite ? 1 : 0);

        // Verify SpatialEngine Hard-Bypass (`bypassAllEffects=true`) propagates feedbackTripped & output meters!
        SpatialEngine eng;
        eng.prepare(48000);
        SpatialParams bp;
        bp.bypassAllEffects = true;
        eng.publishParams(bp);
        std::vector<float> inL(256, 1.2f), inR(256, 1.2f), outL(256), outR(256);
        for (int b = 0; b < 15; ++b) eng.processStereoBlock(inL.data(), inR.data(), outL.data(), outR.data());
        const int trippedMeter = eng.meters().feedbackTripped.load();
        const float grMeter = eng.meters().limiterGrDb.load();
        CHECK(trippedMeter == 1 && grMeter < -1.0f,
              "Hard-Bypass propagates feedbackTripped=%d & limiterGrDb=%.2f dB to UI meters",
              trippedMeter, grMeter);
    }
}

static void testVocalDirectMixAndEqStrengthFixes() {
    std::printf("\n=== Test 16: 2.0 vocalDirectMix Clarity Lift (3 Rooms + 71OBR) & EqBank eqStrength Shelves ===\n");
    SpatialEngine eng;
    eng.prepare(48000);

    // 1. Centered vocal (220 + 880 + 2200 Hz harmonic speech) vs uncorrelated diffuse noise
    constexpr int kBlocks = 60, kSettle = 25;
    std::vector<float> voxL(kBlocks * 256), voxR(kBlocks * 256);
    std::vector<float> difL(kBlocks * 256), difR(kBlocks * 256);
    std::mt19937 rng(4242u);
    std::uniform_real_distribution<float> dist(-0.20f, 0.20f);
    for (int i = 0; i < kBlocks * 256; ++i) {
        const float t = static_cast<float>(i) / 48000.0f;
        const float v = 0.14f * std::sin(2.0f * kPi * 220.0f * t)
                      + 0.12f * std::sin(2.0f * kPi * 880.0f * t)
                      + 0.08f * std::sin(2.0f * kPi * 2200.0f * t);
        voxL[static_cast<size_t>(i)] = v;
        voxR[static_cast<size_t>(i)] = v;
        difL[static_cast<size_t>(i)] = dist(rng);
        difR[static_cast<size_t>(i)] = dist(rng);
    }

    auto measureRmsDb = [&](EngineMode em, RoomProfile room, float vocMix,
                            const std::vector<float>& inL, const std::vector<float>& inR) -> double {
        SpatialParams p;
        p.engineMode = em;
        p.roomProfile = room;
        p.latencyMode = LatencyMode::MusicBalanced;
        p.stretchMaxDeg = 135.0f;
        p.vocalDirectMix = vocMix;
        p.bassBypassEnabled = true;
        eng.reset();
        eng.publishParams(p);
        std::vector<float> oL(256), oR(256);
        double e = 0.0;
        for (int b = 0; b < kBlocks; ++b) {
            eng.processStereoBlock(inL.data() + b * 256, inR.data() + b * 256, oL.data(), oR.data());
            if (b >= kSettle) {
                for (int i = 0; i < 256; ++i) e += 0.5 * (double(oL[i]) * oL[i] + double(oR[i]) * oR[i]);
            }
        }
        return 10.0 * std::log10(e / ((kBlocks - kSettle) * 256.0) + 1e-24);
    };

    const struct { EngineMode em; RoomProfile r; const char* name; } modes[4] = {
        { EngineMode::WideStage3OA,   RoomProfile::Ambient,     "3OA Ambient" },
        { EngineMode::WideStage3OA,   RoomProfile::Direct,      "3OA Direct" },
        { EngineMode::WideStage3OA,   RoomProfile::Reverberant, "3OA Reverberant" },
        { EngineMode::WideStage71OBR, RoomProfile::Ambient,     "71OBR Ambient" },
    };
    for (const auto& m : modes) {
        const double v0 = measureRmsDb(m.em, m.r, 0.0f, voxL, voxR);
        const double v1 = measureRmsDb(m.em, m.r, 1.0f, voxL, voxR);
        const double d0 = measureRmsDb(m.em, m.r, 0.0f, difL, difR);
        const double d1 = measureRmsDb(m.em, m.r, 1.0f, difL, difR);
        CHECK((v1 - v0) > 2.5 && (v1 - v0) < 4.5 && std::abs(d1 - d0) < 0.35,
              "%-16s vocalDirectMix 0->100%%: vocal=%+.2f dB (+2.5..+4.5), diffuse=%+.2f dB (|d|<0.35)",
              m.name, v1 - v0, d1 - d0);
    }

    // 2. EqBank eqStrength scales Bass & Treble shelves linearly (0% -> 0.0 dB & 0 auto-preamp!)
    EqBank eq;
    eq.prepare(48000.0);
    SpatialParams pe{};
    pe.eqEnabled = true;
    pe.bassShelfDb = 6.0f;
    pe.trebleShelfDb = 6.0f;

    pe.eqStrength = 0.0f;
    const float pre0 = eq.updateFromParams(pe);
    const float lo0  = eq.evalMagnitudeDb(40.0f);
    const float hi0  = eq.evalMagnitudeDb(12000.0f);

    pe.eqStrength = 0.5f;
    const float pre5 = eq.updateFromParams(pe);
    const float lo5  = eq.evalMagnitudeDb(40.0f);
    const float hi5  = eq.evalMagnitudeDb(12000.0f);

    pe.eqStrength = 1.0f;
    const float pre1 = eq.updateFromParams(pe);
    const float lo1  = eq.evalMagnitudeDb(40.0f);
    const float hi1  = eq.evalMagnitudeDb(12000.0f);

    CHECK(std::abs(pre0) < 0.01f && std::abs(lo0) < 0.01f && std::abs(hi0) < 0.01f &&
          std::abs(lo5 - 2.75f) < 0.5f && std::abs(hi5 - 2.5f) < 0.6f &&
          std::abs(lo1 - 5.5f) < 0.7f && std::abs(hi1 - 5.0f) < 1.2f &&
          pre5 < -2.5f && pre1 < -5.5f,
          "EqBank eqStrength on shelves: 0%%(%.2f/%.2f pre=%.2f), 50%%(%.2f/%.2f pre=%.2f), 100%%(%.2f/%.2f pre=%.2f)",
          lo0, hi0, pre0, lo5, hi5, pre5, lo1, hi1, pre1);
}

static void testFullEngineOffInvarianceAndLevelerRtSafety() {
    std::printf("\n=== Test 17: Full-Engine Leveler OFF Invariance, RT Alloc Safety, Silence Freeze & 96kHz Parity ===\n");
    SpatialEngine engA, engB;
    engA.prepare(48000);
    engB.prepare(48000);

    // 1. Full SpatialEngine OFF bit-exact invariance across Music / Movie / Game / Native 7.1
    //    engA stays Leveler=Off throughout; engB toggles Medium->Off and settles -> tail MUST be bit-exact 0.000e+00!
    struct SceneCase {
        const char* name;
        RoomProfile room;
        LatencyMode lat;
        float maxDeg;
        bool native71;
    };
    const SceneCase cases[4] = {
        { "Music 3OA Ambient 135",    RoomProfile::Ambient, LatencyMode::MusicBalanced,   135.0f, false },
        { "Movie 3OA Ambient 90 LL",  RoomProfile::Ambient, LatencyMode::VideoLowLatency,  90.0f, false },
        { "Game 3OA Direct 90 LL",    RoomProfile::Direct,  LatencyMode::VideoLowLatency,  90.0f, false },
        { "Native 7.1 Green Direct",  RoomProfile::Direct,  LatencyMode::MusicBalanced,    90.0f, true  },
    };

    for (const auto& c : cases) {
        engA.reset();
        engB.reset();
        SpatialParams pOff{};
        pOff.spatialEnabled = true;
        pOff.engineMode = EngineMode::WideStage3OA;
        pOff.roomProfile = c.room;
        pOff.latencyMode = c.lat;
        pOff.stretchMaxDeg = c.maxDeg;
        pOff.inputOverride = c.native71 ? InputOverride::ForceNativeSurround : InputOverride::Auto;
        pOff.levelerStrength = LevelerStrength::Off;

        SpatialParams pOn = pOff;
        pOn.levelerStrength = LevelerStrength::Medium;

        engA.publishParams(pOff);
        engB.publishParams(pOn);

        std::array<std::array<float, 256>, 8> inBuf{};
        std::array<const float*, 8> inPtrs{};
        for (int ch = 0; ch < 8; ++ch) inPtrs[ch] = inBuf[ch].data();
        std::array<float, 256> aL{}, aR{}, bL{}, bR{};
        float* aPtrs[2] = { aL.data(), aR.data() };
        float* bPtrs[2] = { bL.data(), bR.data() };

        double tailDiff = 0.0;
        for (int blk = 0; blk < 90; ++blk) {
            if (blk == 30) engB.publishParams(pOff); // Toggle Medium -> Off at block 30 (~160 ms)
            for (int ch = 0; ch < 8; ++ch) inBuf[ch].fill(0.0f);
            for (int i = 0; i < 256; ++i) {
                const float t = static_cast<float>(blk * 256 + i) / 48000.0f;
                const float sL = 0.08f * std::sin(2.0f * kPi * 440.0f * t) + 0.05f * std::sin(2.0f * kPi * 1320.0f * t);
                const float sR = 0.06f * std::sin(2.0f * kPi * 660.0f * t) + 0.04f * std::sin(2.0f * kPi * 1320.0f * t);
                inBuf[0][static_cast<size_t>(i)] = sL;
                inBuf[1][static_cast<size_t>(i)] = sR;
                if (c.native71) {
                    inBuf[2][static_cast<size_t>(i)] = 0.05f * std::sin(2.0f * kPi * 880.0f * t);
                    inBuf[6][static_cast<size_t>(i)] = 0.04f * std::sin(2.0f * kPi * 520.0f * t);
                }
            }
            const int nIn = c.native71 ? 8 : 2;
            engA.processBlock(inPtrs.data(), nIn, aPtrs, 2);
            engB.processBlock(inPtrs.data(), nIn, bPtrs, 2);
            if (blk >= 60) {
                for (int i = 0; i < 256; ++i) {
                    tailDiff = std::max(tailDiff, std::abs(double(aL[static_cast<size_t>(i)]) - double(bL[static_cast<size_t>(i)])));
                    tailDiff = std::max(tailDiff, std::abs(double(aR[static_cast<size_t>(i)]) - double(bR[static_cast<size_t>(i)])));
                }
            }
        }
        CHECK(tailDiff == 0.0 && engA.meters().levelerGainDb.load() == 0.0f &&
              engB.meters().levelerGainDb.load() == 0.0f &&
              engA.currentAlgoLatencySamples() == engB.currentAlgoLatencySamples(),
              "%-24s OFF invariance + Medium->Off exact recovery: diff=%.3e, lvDb=%.2f, lat=%d",
              c.name, tailDiff, engB.meters().levelerGainDb.load(), engA.currentAlgoLatencySamples());
    }

    // 2. Zero RT heap allocations during live Off -> Medium -> Off -> Medium -> Off toggling
    {
        engA.reset();
        SpatialParams p{};
        p.spatialEnabled = true;
        p.levelerStrength = LevelerStrength::Off;
        engA.publishParams(p);
        std::vector<float> iL(256, 0.05f), iR(256, 0.05f), oL(256), oR(256);
        g_rtAllocCount = 0;
        g_forbidRtAlloc = true;
        for (int b = 0; b < 120; ++b) {
            if (b == 10 || b == 50) { p.levelerStrength = LevelerStrength::Medium; engA.publishParams(p); }
            if (b == 30 || b == 80) { p.levelerStrength = LevelerStrength::Off;    engA.publishParams(p); }
            engA.processStereoBlock(iL.data(), iR.data(), oL.data(), oR.data());
        }
        g_forbidRtAlloc = false;
        CHECK(g_rtAllocCount == 0, "Live Leveler Off<->Medium toggling allocates 0 RT heap bytes (allocs=%d)", g_rtAllocCount);
    }

    // 3. Pre-OBR dry sidechain silence freeze (wet reverb tail decays while dry is silent -> gain MUST stay frozen!)
    {
        VolumeLeveler lv;
        lv.prepare(48000.0);
        constexpr int kAct = 72000;  // 1.5 s quiet active signal (-26 LUFS)
        constexpr int kTail = 48000; // 1.0 s silent dry + faint decaying wet tail (-36..-50 LUFS)
        std::vector<float> wL(kAct + kTail), wR(kAct + kTail), dL(kAct + kTail, 0.0f), dR(kAct + kTail, 0.0f);
        for (int i = 0; i < kAct; ++i) {
            const float x = 0.05f * std::sin(2.0f * kPi * 1000.0f * float(i) / 48000.0f);
            wL[static_cast<size_t>(i)] = dL[static_cast<size_t>(i)] = x;
            wR[static_cast<size_t>(i)] = dR[static_cast<size_t>(i)] = x;
        }
        for (int i = 0; i < kTail; ++i) {
            const float decay = 0.015f * std::exp(-3.0f * float(i) / float(kTail));
            const float x = decay * std::sin(2.0f * kPi * 1000.0f * float(kAct + i) / 48000.0f);
            wL[static_cast<size_t>(kAct + i)] = wR[static_cast<size_t>(kAct + i)] = x;
        }
        lv.process(wL.data(), wR.data(), dL.data(), dR.data(), kAct, LevelerStrength::Medium);
        const float gBeforeTail = lv.lastGainDb();
        lv.process(wL.data() + kAct, wR.data() + kAct, dL.data() + kAct, dR.data() + kAct, kTail, LevelerStrength::Medium);
        const float gAfterTail = lv.lastGainDb();
        CHECK(std::abs(gAfterTail - gBeforeTail) < 0.25f,
              "Dry-sidechain silence freeze stops reverb-tail pumping: before=%+.2f dB, after 1s tail=%+.2f dB",
              gBeforeTail, gAfterTail);
    }

    // 4. 96 kHz sample-rate parity vs 48 kHz
    {
        auto runAtFs = [](double fs, float amp) {
            VolumeLeveler lv;
            lv.prepare(fs);
            const int n = static_cast<int>(std::lround(fs * 2.0));
            std::vector<float> wL(static_cast<size_t>(n)), wR(static_cast<size_t>(n));
            std::vector<float> dL(static_cast<size_t>(n)), dR(static_cast<size_t>(n));
            for (int i = 0; i < n; ++i) {
                const float x = amp * std::sin(2.0f * kPi * 1000.0f * float(i) / float(fs));
                wL[static_cast<size_t>(i)] = dL[static_cast<size_t>(i)] = x;
                wR[static_cast<size_t>(i)] = dR[static_cast<size_t>(i)] = x;
            }
            lv.process(wL.data(), wR.data(), dL.data(), dR.data(), n, LevelerStrength::Medium);
            return lv.lastGainDb();
        };
        const float g48Stream = runAtFs(48000.0, 0.18f);
        const float g96Stream = runAtFs(96000.0, 0.18f);
        const float g48Quiet  = runAtFs(48000.0, 0.05f);
        const float g96Quiet  = runAtFs(96000.0, 0.05f);
        CHECK(g48Stream == 0.0f && g96Stream == 0.0f && std::abs(g96Quiet - g48Quiet) < 0.25f,
              "96 kHz parity vs 48 kHz: -14.9 LUFS=(%.2f/%.2f dB), -26 LUFS=(%+.2f/%+.2f dB)",
              g48Stream, g96Stream, g48Quiet, g96Quiet);
    }
}

// =============================================================================
// Test 18: Spatial Workshop OFF Bit-Exact Non-Regression Gate (0.000e+00 diff!)
// =============================================================================
static void testWorkshopOffBitExactInvariance() {
    std::printf("\n=== Test 18: Spatial Workshop OFF Bit-Exact Non-Regression ===\n");
    SpatialEngine engClean, engAfterWs;
    engClean.prepare(48000);
    engAfterWs.prepare(48000);

    // Warm up engAfterWs WITH Workshop active first, then turn Workshop OFF & reset cleanly
    const auto& builtins = getBuiltinWorkshopPresets();
    auto compRes = engAfterWs.compileAndPublishWorkshopScript(builtins[0].code);
    CHECK(compRes.ok, "Built-in preset 0 compiles cleanly for toggle invariance test");

    SpatialParams pWs{};
    pWs.spatialEnabled = true;
    pWs.workshopEnabled = true;
    for (size_t i = 0; i < compRes.params.size() && i < 8; ++i) pWs.workshopParams[i] = compRes.params[i].defaultVal;
    engAfterWs.publishParams(pWs);

    std::vector<float> inL(256), inR(256), oL1(256), oR1(256), oL2(256), oR2(256);
    for (int b = 0; b < 40; ++b) {
        for (int i = 0; i < 256; ++i) {
            const float t = static_cast<float>(b * 256 + i) / 48000.0f;
            inL[i] = 0.35f * std::sin(2.0f * kPi * 440.0f * t) + 0.15f * std::sin(2.0f * kPi * 90.0f * t);
            inR[i] = 0.25f * std::sin(2.0f * kPi * 660.0f * t) + 0.15f * std::sin(2.0f * kPi * 90.0f * t);
        }
        engAfterWs.processStereoBlock(inL.data(), inR.data(), oL2.data(), oR2.data());
    }

    // Turn Workshop OFF and reset both engines -> verify bit-exact 0.000e+00 match across all 3 rooms!
    engClean.reset();
    engAfterWs.reset();
    float maxDiffAll = 0.0f;
    const RoomProfile rooms[3] = { RoomProfile::Ambient, RoomProfile::Direct, RoomProfile::Reverberant };
    for (RoomProfile rp : rooms) {
        SpatialParams pOff{};
        pOff.spatialEnabled = true;
        pOff.workshopEnabled = false;
        pOff.engineMode = EngineMode::WideStage3OA;
        pOff.roomProfile = rp;
        engClean.publishParams(pOff);
        engAfterWs.publishParams(pOff);
        for (int b = 0; b < 30; ++b) {
            for (int i = 0; i < 256; ++i) {
                const float t = static_cast<float>(b * 256 + i) / 48000.0f;
                inL[i] = 0.40f * std::sin(2.0f * kPi * 330.0f * t) + 0.20f * std::sin(2.0f * kPi * 70.0f * t);
                inR[i] = 0.30f * std::sin(2.0f * kPi * 523.0f * t) + 0.20f * std::sin(2.0f * kPi * 70.0f * t);
            }
            engClean.processStereoBlock(inL.data(), inR.data(), oL1.data(), oR1.data());
            engAfterWs.processStereoBlock(inL.data(), inR.data(), oL2.data(), oR2.data());
            for (int i = 0; i < 256; ++i) {
                maxDiffAll = std::max(maxDiffAll, std::abs(oL1[i] - oL2[i]));
                maxDiffAll = std::max(maxDiffAll, std::abs(oR1[i] - oR2[i]));
            }
        }
    }
    CHECK(maxDiffAll == 0.0f, "Workshop OFF bit-exact diff across 3 rooms = %.3e (must be 0.000e+00)", maxDiffAll);
}

// =============================================================================
// Test 19: Hostile Script Security Sandbox & Limiter Protection Suite (S01-S04)
// =============================================================================
static void testWorkshopSecuritySandboxAndLimiter() {
    std::printf("\n=== Test 19: Workshop Security Sandbox, Bytecode, Timeout & Limiter Guard ===\n");
    SpatialEngine eng;
    eng.prepare(48000);

    // 1. Binary Lua bytecode header must be rejected
    {
        const std::string binChunk("\x1bLua\x54\x00\x19\x93\r\n\x1a\n", 12);
        auto r = eng.compileAndPublishWorkshopScript(binChunk);
        CHECK(!r.ok, "Binary \\x1bLua bytecode chunk rejected cleanly");
    }

    // 2. Dangerous globals & standard libs must all be nil
    {
        const char* probe = R"(
function update(t, dt, meter, out)
    local bad = { os, io, package, debug, coroutine, string, table, load, dofile, loadfile,
                  pcall, xpcall, setmetatable, getmetatable, rawset, rawget, collectgarbage, print }
    if #bad > 0 then
        -- Force an error if ANY dangerous symbol exists
        local x = bad[1].explode()
    end
    out.add("L", 30, 0, 1.0)
    out.add("R", -30, 0, 1.0)
end
)";
        auto r = eng.compileAndPublishWorkshopScript(probe);
        CHECK(r.ok, "All 18 dangerous Lua globals/libs are strictly nil");
    }

    // 3. Read-only math/out/p tampering & `local x = param(...)` slider-freeze bug must all be blocked
    {
        auto r1 = eng.compileAndPublishWorkshopScript("function update(t, dt, m, out) math.sin = nil end");
        auto r2 = eng.compileAndPublishWorkshopScript("function update(t, dt, m, out) out.add = nil end");
        auto r3 = eng.compileAndPublishWorkshopScript("param('s','S',0.5,0,1)\nfunction update(t,dt,m,out) p.s = 1 end");
        auto r4 = eng.compileAndPublishWorkshopScript("local speed = param('speed','Speed',0.2,0,1)\nfunction update(t,dt,m,out) out.add('L',0,0,1) end");
        auto r5 = eng.compileAndPublishWorkshopScript("param('speed','Speed',0.2,0,1)\nfunction update(t,dt,m,out) out.add('L', p.speeed, 0, 1) end");
        CHECK(!r1.ok && !r2.ok && !r3.ok && !r4.ok && !r5.ok,
              "Tamper & footgun guards: math=%d out=%d pWrite=%d localParam=%d pTypo=%d (all rejected)",
              !r1.ok, !r2.ok, !r3.ok, !r4.ok, !r5.ok);
    }

    // 4. Immediate infinite loop rejected in dry-run; RT time-bomb caught in < 100 us without crash
    {
        auto rInf = eng.compileAndPublishWorkshopScript("function update(t,dt,m,out) while true do end end");
        CHECK(!rInf.ok, "Immediate infinite loop blocked in compile dry-run");

        const char* bomb = R"(
local frames = 0
function update(t, dt, meter, out)
    frames = frames + 1
    if frames == 12 then
        while true do end
    end
    out.add("L", 30, 0, 1.0)
    out.add("R", -30, 0, 1.0)
end
)";
        auto rBomb = eng.compileAndPublishWorkshopScript(bomb);
        CHECK(rBomb.ok, "Delayed RT time-bomb script passes dry-run to test RT circuit breaker");

        SpatialParams p{};
        p.spatialEnabled = true;
        p.workshopEnabled = true;
        eng.publishParams(p);

        std::vector<float> inL(256, 0.25f), inR(256, 0.25f), outL(256), outR(256);
        bool allFinite = true;
        double worstBombUs = 0.0;
        for (int b = 0; b < 24; ++b) {
            const auto t0 = std::chrono::steady_clock::now();
            eng.processStereoBlock(inL.data(), inR.data(), outL.data(), outR.data());
            const auto t1 = std::chrono::steady_clock::now();
            const double us = std::chrono::duration<double, std::micro>(t1 - t0).count();
            if (b == 11) worstBombUs = us;
            for (int i = 0; i < 256; ++i) {
                if (!std::isfinite(outL[i]) || !std::isfinite(outR[i])) allFinite = false;
            }
        }
        const auto tel = eng.readWorkshopTelemetryUi();
        CHECK(tel.faulted && allFinite && worstBombUs < 5000.0,
              "RT time-bomb tripped safely: faulted=%d finite=%d bombBlockTime=%.1f us",
              tel.faulted ? 1 : 0, allFinite ? 1 : 0, worstBombUs);
    }

    // 5. Extreme gain = 1e9 & NaN/Inf coordinates safely sanitized & capped by Q28 -1.0 dBTP limiter
    {
        const char* nasty = R"(
function update(t, dt, meter, out)
    out.bassBypass(false)
    out.add("Mono", 0/0, 1/0, 1e9, { room = 0/0, lpf = -500, hpf = 1e9, delayMs = -10 })
    out.add("L", 30, 0, 1e9)
    out.add("R", -30, 0, 1e9)
end
)";
        auto r = eng.compileAndPublishWorkshopScript(nasty);
        CHECK(r.ok, "NaN/Inf/1e9 stress script loads cleanly into sanitized runtime");
        SpatialParams p{};
        p.spatialEnabled = true;
        p.workshopEnabled = true;
        eng.publishParams(p);

        std::vector<float> inL(256), inR(256), outL(256), outR(256);
        float maxPk = 0.0f;
        bool finiteOk = true;
        for (int b = 0; b < 40; ++b) {
            for (int i = 0; i < 256; ++i) {
                const float s = 0.9f * std::sin(2.0f * kPi * 440.0f * static_cast<float>(b * 256 + i) / 48000.0f);
                inL[i] = inR[i] = s;
            }
            eng.processStereoBlock(inL.data(), inR.data(), outL.data(), outR.data());
            for (int i = 0; i < 256; ++i) {
                if (!std::isfinite(outL[i]) || !std::isfinite(outR[i])) finiteOk = false;
                maxPk = std::max(maxPk, std::max(std::abs(outL[i]), std::abs(outR[i])));
            }
        }
        const float maxDb = 20.0f * std::log10(std::max(maxPk, 1e-9f));
        CHECK(finiteOk && maxDb <= -0.95f,
              "NaN/1e9 output sanitized & brickwalled: finite=%d maxPeak=%+.2f dBFS (<= -0.95)",
              finiteOk ? 1 : 0, maxDb);
    }
}

// =============================================================================
// Test 20: Zero RT OS Heap Allocation & Zero-Fragmentation Endurance Gate
// =============================================================================
static void testWorkshopZeroRtAllocAndEndurance() {
    std::printf("\n=== Test 20: Workshop Zero RT OS Allocation & 10,000-Block GC Endurance ===\n");
    SpatialEngine eng;
    eng.prepare(48000);

    // Every single block allocates a fresh Lua { hpf, lpf, room, delayMs } table!
    const char* tableAllocScript = R"(
param("speed", "Speed", 0.2, 0.0, 1.0)
local phase = 0
function update(t, dt, meter, out)
    phase = (phase - dt * p.speed * 360.0) % 360.0
    out.add("Mono", phase, -10, 1.0, { hpf = 380, lpf = 3400, room = 0.85, delayMs = 120 })
end
)";
    auto r = eng.compileAndPublishWorkshopScript(tableAllocScript);
    CHECK(r.ok, "Per-block table-allocating script compiles cleanly");

    SpatialParams p{};
    p.spatialEnabled = true;
    p.workshopEnabled = true;
    p.workshopParams[0] = 0.25f;
    eng.publishParams(p);

    std::vector<float> inL(256), inR(256), outL(256), outR(256);
    for (int i = 0; i < 256; ++i) {
        inL[i] = 0.3f * std::sin(2.0f * kPi * 440.0f * static_cast<float>(i) / 48000.0f);
        inR[i] = 0.3f * std::cos(2.0f * kPi * 660.0f * static_cast<float>(i) / 48000.0f);
    }

    // Warm up 10 blocks, then enforce strict g_forbidRtAlloc = true across 10,000 blocks (~53.3s audio)
    for (int b = 0; b < 10; ++b) eng.processStereoBlock(inL.data(), inR.data(), outL.data(), outR.data());

    g_rtAllocCount = 0;
    g_forbidRtAlloc = true;
    const auto tStart = std::chrono::steady_clock::now();
    for (int b = 0; b < 10000; ++b) {
        eng.processStereoBlock(inL.data(), inR.data(), outL.data(), outR.data());
    }
    const auto tEnd = std::chrono::steady_clock::now();
    g_forbidRtAlloc = false;

    const double wallSec = std::chrono::duration<double>(tEnd - tStart).count();
    const double audioSec = 10000.0 * 256.0 / 48000.0;
    const double cpuPct = 100.0 * wallSec / audioSec;
    const size_t liveB = eng.workshopEngine().activeSlotLiveBytes();
    const size_t baseB = eng.workshopEngine().activeSlotBaselineBytes();
    const uint32_t ooms = eng.workshopEngine().activeSlotOomCount();

    const double cpuLimit = std::getenv("SPATIALSTAGE_CI_CPU_LIMIT_PCT")
        ? std::atof(std::getenv("SPATIALSTAGE_CI_CPU_LIMIT_PCT")) : 15.0;
    CHECK(g_rtAllocCount == 0 && ooms == 0 && liveB <= baseB + 8192 && cpuPct < cpuLimit,
          "10,000-block endurance: rtOsAllocs=%d ooms=%u live=%zu B (base=%zu B) cpu=%.2f%% (<%.1f%%)",
          g_rtAllocCount, ooms, liveB, baseB, cpuPct, cpuLimit);
}

// =============================================================================
// Test 21: 8 Built-In Presets, 360 deg/s Rotation Smoothness, Diff Stereo & Markdown Paste
// =============================================================================
static void testWorkshopPresetsRotationAndPasteExtractor() {
    std::printf("\n=== Test 21: 14 Built-In Presets, 360 deg/s Rotation, Diff Decorrelation & Markdown Paste ===\n");
    SpatialEngine eng;
    eng.prepare(48000);

    // 1. All 14 official built-in presets compile cleanly, render finite non-silent audio & pass copy hygiene
    const auto& builtins = getBuiltinWorkshopPresets();
    CHECK(builtins.size() == 14, "Exactly 14 built-in showcase presets registered (got %zu)", builtins.size());
    std::vector<float> inL(256), inR(256), outL(256), outR(256);
    int presetsOk = 0;
    int copyClean = 0;
    for (size_t idx = 0; idx < builtins.size(); ++idx) {
        const auto& bp = builtins[idx];
        auto hasForbidden = [](const std::string& s) {
            return s.find("版）") != std::string::npos ||
                   s.find("版)") != std::string::npos ||
                   s.find("视频复刻") != std::string::npos ||
                   s.find("羊毛") != std::string::npos ||
                   s.find("BV1") != std::string::npos ||
                   s.find("[T") != std::string::npos;
        };
        const bool textOk = !hasForbidden(bp.title) && !hasForbidden(bp.shortLabel) &&
                            !hasForbidden(bp.desc) && !hasForbidden(bp.userPrompt) &&
                            !bp.userPrompt.empty() && !hasForbidden(bp.code);
        if (textOk) ++copyClean;
        else std::printf("  [FAIL] Built-in preset %zu (%s) failed copy hygiene\n", idx, bp.title.c_str());

        auto cr = eng.compileAndPublishWorkshopScript(bp.code);
        if (!cr.ok) {
            std::printf("  [FAIL] Built-in preset %zu (%s) failed: %s\n", idx, bp.title.c_str(), cr.errorMsg.c_str());
            continue;
        }
        SpatialParams p{};
        p.spatialEnabled = true;
        p.workshopEnabled = true;
        for (size_t k = 0; k < cr.params.size() && k < 8; ++k) p.workshopParams[k] = cr.params[k].defaultVal;
        eng.publishParams(p);

        double outE = 0.0;
        bool finite = true;
        for (int b = 0; b < 25; ++b) {
            for (int i = 0; i < 256; ++i) {
                const float t = static_cast<float>(b * 256 + i) / 48000.0f;
                inL[i] = 0.25f * std::sin(2.0f * kPi * 440.0f * t) + 0.15f * std::sin(2.0f * kPi * 1200.0f * t);
                inR[i] = 0.25f * std::sin(2.0f * kPi * 440.0f * t) - 0.15f * std::sin(2.0f * kPi * 1500.0f * t);
            }
            eng.processStereoBlock(inL.data(), inR.data(), outL.data(), outR.data());
            for (int i = 0; i < 256; ++i) {
                if (!std::isfinite(outL[i]) || !std::isfinite(outR[i])) finite = false;
                outE += double(outL[i]) * outL[i] + double(outR[i]) * outR[i];
            }
        }
        if (finite && outE > 1e-3 && !eng.readWorkshopTelemetryUi().faulted) ++presetsOk;
    }
    CHECK(presetsOk == 14, "All 14/14 built-in showcase presets compile and render cleanly (passed=%d)", presetsOk);
    CHECK(copyClean == 14, "All 14/14 built-in showcase presets pass copy hygiene (clean=%d)", copyClean);

    // 2. 360 deg/s clockwise rotation smoothness & radar sector clockwise tracking + speed-drag phase continuity
    {
        const char* rotScript = R"(
param("speed", "Speed", 1.0, 0.0, 2.0)
local phase = 0
function update(t, dt, meter, out)
    out.bassBypass(false)
    phase = (phase - dt * p.speed * 360.0) % 360.0
    out.add("Mono", phase, 0, 1.0, { room = 0.0 })
end
)";
        auto cr = eng.compileAndPublishWorkshopScript(rotScript);
        CHECK(cr.ok, "360 deg/s rotation script compiles");
        SpatialParams p{};
        p.spatialEnabled = true;
        p.workshopEnabled = true;
        p.workshopParams[0] = 1.0f; // 1 rev/sec = 360 deg/s clockwise
        eng.publishParams(p);

        auto peakSector = [&]() -> int {
            int best = 0;
            float bestV = -1.0f;
            for (int s = 0; s < kRadarSectors; ++s) {
                const float v = eng.meters().radarSector[s].load(std::memory_order_relaxed);
                if (v > bestV) { bestV = v; best = s; }
            }
            return best;
        };

        int secAtQ1 = -1, secAtQ2 = -1, secAtQ3 = -1;
        float prevAzAfterDrag = 0.0f, nextAzAfterDrag = 0.0f;
        // 188 blocks ~= 1.003 s (1 full clockwise revolution: 0 -> -90 (sec 24) -> 180 (sec 16) -> +90 (sec 8))
        for (int b = 0; b < 220; ++b) {
            if (b == 195) {
                prevAzAfterDrag = eng.readWorkshopTelemetryUi().objects[0].azDeg;
                p.workshopParams[0] = 0.25f; // Sudden slider drag! Must NOT phase-jump!
                eng.publishParams(p);
            }
            for (int i = 0; i < 256; ++i) {
                const float s = 0.35f * std::sin(2.0f * kPi * 1000.0f * static_cast<float>(b * 256 + i) / 48000.0f);
                inL[i] = inR[i] = s;
            }
            eng.processStereoBlock(inL.data(), inR.data(), outL.data(), outR.data());
            if (b == 47)  secAtQ1 = peakSector(); // ~0.25 s -> -90 deg (sector ~24)
            if (b == 94)  secAtQ2 = peakSector(); // ~0.50 s -> 180 deg (sector ~16)
            if (b == 141) secAtQ3 = peakSector(); // ~0.75 s -> +90 deg (sector ~8)
            if (b == 196) nextAzAfterDrag = eng.readWorkshopTelemetryUi().objects[0].azDeg;
        }
        auto circDist = [](int a, int b) {
            int d = std::abs(a - b);
            return std::min(d, kRadarSectors - d);
        };
        float azDelta = std::abs(std::remainder(nextAzAfterDrag - prevAzAfterDrag, 360.0f));
        CHECK(circDist(secAtQ1, 24) <= 3 && circDist(secAtQ2, 16) <= 3 && circDist(secAtQ3, 8) <= 3 && azDelta < 5.0f,
              "Clockwise 360 deg/s radar sectors: Q1=%d(~24) Q2=%d(~16) Q3=%d(~8), slider-drag azStep=%.2f deg (<5)",
              secAtQ1, secAtQ2, secAtQ3, azDelta);
    }

    // 3. Symmetric Diff (+90/-90) must stay binaurally decorrelated (no mono collapse!)
    {
        const char* diffSym = R"(
function update(t, dt, meter, out)
    out.bassBypass(false)
    out.add("Diff",  90, 0, 1.0, { room = 0.0 })
    out.add("Diff", -90, 0, 1.0, { room = 0.0 })
end
)";
        auto cr = eng.compileAndPublishWorkshopScript(diffSym);
        CHECK(cr.ok, "Symmetric Diff script compiles");
        SpatialParams p{};
        p.spatialEnabled = true;
        p.workshopEnabled = true;
        eng.publishParams(p);

        std::mt19937 rng(12345);
        std::uniform_real_distribution<float> dist(-0.4f, 0.4f);
        double eL = 0.0, eR = 0.0, eLR = 0.0;
        for (int b = 0; b < 40; ++b) {
            for (int i = 0; i < 256; ++i) { inL[i] = dist(rng); inR[i] = dist(rng); }
            eng.processStereoBlock(inL.data(), inR.data(), outL.data(), outR.data());
            if (b >= 15) {
                for (int i = 0; i < 256; ++i) {
                    eL  += double(outL[i]) * outL[i];
                    eR  += double(outR[i]) * outR[i];
                    eLR += double(outL[i]) * outR[i];
                }
            }
        }
        const double corr = std::abs(eLR) / std::sqrt(std::max(eL * eR, 1e-18));
        CHECK(eL > 1e-3 && corr < 0.85,
              "Symmetric Diff(+-90) preserves stereo decorrelation: |corr|=%.3f (<0.85)", corr);
    }

    // 4. Markdown fenced AI reply + Chinese chatter + BOM + NBSP paste extraction (S01)
    {
        const std::string messyAiReply =
            "\xEF\xBB\xBF好的！这是为你生成的老式收音机空间音效脚本：\r\n\r\n"
            "```lua\r\n"
            "-- @title: 粘贴测试收音机\r\n"
            "-- @desc: 来自 AI 聊天整段复制的测试\r\n"
            "param(\"az\",\xC2\xA0\"方位\", -45, -90, 90)\r\n"
            "function update(t, meter, out)\r\n"
            "    out.bassBypass(false)\r\n"
            "    out.add(\"Mono\", p.az, -12, 1.0, { hpf = 400, lpf = 3200 })\r\n"
            "end\r\n"
            "```\r\n\r\n"
            "说明：这个脚本把声音放在右前方桌面上，并自动适配了 3 参数旧签名。\r\n";
        auto cr = eng.compileAndPublishWorkshopScript(messyAiReply);
        CHECK(cr.ok && cr.metaTitle == "粘贴测试收音机" && cr.params.size() == 1,
              "Messy Markdown+BOM+NBSP+3-arg paste extracts & compiles cleanly: ok=%d title='%s'",
              cr.ok ? 1 : 0, cr.metaTitle.c_str());
    }
}

// =============================================================================
// Test 22: 10/10 Verbatim Blind AI Replies & Post-Audit Red-Team Regressions
// =============================================================================
static void testWorkshopBlindAiPromptsAndRedTeamRegressions() {
    std::printf("\n=== Test 22: 10/10 Blind AI Prompt Replies & Red-Team Regressions (C1/C2/H1/H2/H3/U-H5) ===\n");
    SpatialEngine eng;
    eng.prepare(48000);

    // 1. 10 Verbatim Blind AI Replies (generated without source access using only buildWorkshopAiPrompt)
    struct BlindCase { const char* id; const char* reply; };
    const BlindCase blindCases[10] = {
        { "T01", R"BLIND(```lua
-- @title: 双音箱顺时针绕头旋转
-- @desc: 将左右声道作为两个虚拟音箱，围绕头部持续顺时针平滑转圈，支持实时调速与夹角调节且无跳变。
param("speed", "旋转速度 (圈/秒)", 0.15, 0.0, 1.0)
param("spread", "双音箱夹角 (度)", 180, 40, 180)
param("elev", "音箱高度 (度)", 0, -45, 45)
param("room", "房间混响", 0.35, 0.0, 1.0)

local phase = 0

function update(t, dt, meter, out)
    phase = (phase - dt * p.speed * 360) % 360
    local half = p.spread * 0.5
    out.add("L", phase + half, p.elev, 1.0, { room = p.room })
    out.add("R", phase - half, p.elev, 1.0, { room = p.room })
end
```
两个虚拟音箱默认呈 180° 对角分布并顺时针持续绕头旋转，拖动「旋转速度」滑块可随时平滑变速且不会跳变。)BLIND" },
        { "T02", R"BLIND(```lua
-- @title: 人声定前 · 头顶 8 字伴奏
-- @desc: 主唱人声锁定正前方不动，左右伴奏在头顶上方沿 8 字形轨迹对称游走。
param("speed", "轨迹速度 (周/秒)", 0.12, 0.0, 0.6)
param("az_span", "水平摆幅 (度)", 110, 30, 160)
param("base_el", "中心仰角 (度)", 55, 20, 75)
param("el_amp", "上下起伏 (度)", 22, 5, 35)
param("vocal", "人声音量", 1.0, 0.0, 1.6)
param("room", "空间混响", 0.35, 0.0, 1.0)

local phase = 0

function update(t, dt, meter, out)
    phase = (phase + dt * p.speed * 2 * math.pi) % (2 * math.pi)

    out.add("C", 0, 0, p.vocal, { room = p.room * 0.7 })

    local azL = math.sin(phase) * p.az_span
    local elL = math.clamp(p.base_el + math.sin(2 * phase) * p.el_amp, -85, 85)

    local phR = phase + math.pi
    local azR = math.sin(phR) * p.az_span
    local elR = math.clamp(p.base_el + math.sin(2 * phR) * p.el_amp, -85, 85)

    out.add("SideL", azL, elL, 1.05, { room = p.room })
    out.add("SideR", azR, elR, 1.05, { room = p.room })
end
```
脚本将拆流出的中置人声（C）稳稳固定在正前方，左右伴奏（SideL/SideR）则在头顶上方以对称相位描绘平滑的 8 字形轨迹。)BLIND" },
        { "T05", R"BLIND(```lua
-- @title: 前方过顶绕后垂直环绕
-- @desc: 声音从正前方缓缓抬升飞越头顶，再绕到脑后并从下方平滑回到前方循环。
param("speed", "飞行速度 (圈/秒)", 0.08, 0.0, 0.5)
param("width", "声场宽度 (度)", 24, 10, 60)
param("room", "房间混响", 0.35, 0.0, 1.0)

local phase = 0

function update(t, dt, meter, out)
    phase = (phase + dt * p.speed * 360) % 360
    local rad = math.rad(phase)
    local cosT = math.cos(rad)
    local sinT = math.sin(rad)

    local halfW = p.width * 0.5
    local azL = 90 - (90 - halfW) * cosT
    local el = (90 - halfW) * sinT

    out.add("L", azL, el, 1.0, { room = p.room })
    out.add("R", -azL, el, 1.0, { room = p.room })
end
```
左右声道保持自然的立体声宽度，沿「正前 → 头顶 → 脑后 → 下方回前」的垂直闭环平滑飞行，过顶时不会出现左右翻转跳变。)BLIND" },
        { "T06", R"BLIND(```lua
-- @title: 右前桌面老式收音机
-- @desc: 关闭低频直通，通过单声道带通滤波与微弱桌面反射，模拟放在右前方 45° 桌上的复古收音机。
param("az", "水平方位 (度)", -45, -90, 90)
param("el", "桌面仰角 (度)", -15, -45, 30)
param("hpf", "低切频率 (Hz)", 360, 120, 900)
param("lpf", "高切频率 (Hz)", 3200, 1200, 7500)
param("room", "房间混响", 0.45, 0.0, 1.0)
param("gain", "收音机音量", 1.15, 0.3, 1.8)

function update(t, dt, meter, out)
    out.bassBypass(false)
    out.room("ambient")

    out.add("Mono", p.az, p.el, p.gain, {
        hpf = p.hpf,
        lpf = p.lpf,
        room = p.room
    })

    local bounceEl = math.clamp(p.el - 18, -85, 85)
    local bounceLpf = math.clamp(p.lpf * 0.75, 400, 12000)
    out.add("Mono", p.az, bounceEl, p.gain * 0.22, {
        hpf = p.hpf + 120,
        lpf = bounceLpf,
        room = p.room,
        delayMs = 4.5
    })
end
```
脚本已关闭低频直通，将声音收束为位于右前方 45° 偏下方的单声道带通声源，并叠了一层 4.5ms 的桌面早期反射来还原小喇叭贴桌摆感。)BLIND" },
        { "T10", R"BLIND(```lua
-- @title: 驾驶座车载环绕音响
-- @desc: 模拟左驾位偏置的四门扬声器距离差、紧凑车厢反射与后备箱低音炮听感。
param("seat_bias", "左驾偏置程度", 1.0, 0.0, 1.0)
param("rear", "后门喇叭音量", 0.55, 0.0, 1.0)
param("sub", "后备箱低音炮", 0.95, 0.0, 1.6)
param("cabin", "车厢混响感", 0.28, 0.05, 0.7)
param("glass", "前挡玻璃反射", 0.25, 0.0, 0.6)

function update(t, dt, meter, out)
    out.bassBypass(false)
    out.room("ambient")

    local o = p.seat_bias
    local azFL = math.lerp(45, 62, o)
    local azFR = math.lerp(-45, -35, o)
    local azRL = math.lerp(130, 140, o)
    local azRR = math.lerp(-130, -118, o)

    out.add("L", azFL, -16, math.lerp(0.90, 0.98, o), {
        hpf = 85, room = p.cabin, delayMs = 0.0
    })
    out.add("R", azFR, -16, math.lerp(0.90, 0.84, o), {
        hpf = 85, room = p.cabin, delayMs = 3.2 * o
    })

    out.add("L", azRL, -12, 0.48 * p.rear, {
        hpf = 110, lpf = 7500, room = p.cabin, delayMs = 2.6
    })
    out.add("R", azRR, -12, 0.42 * p.rear, {
        hpf = 110, lpf = 7500, room = p.cabin, delayMs = 2.6 + 2.2 * o
    })

    out.add("DiffL", math.lerp(28, 36, o), 14, p.glass, {
        hpf = 500, lpf = 6000, room = p.cabin, delayMs = 1.6
    })
    out.add("DiffR", math.lerp(-28, -20, o), 14, p.glass, {
        hpf = 500, lpf = 6000, room = p.cabin, delayMs = 2.4
    })

    out.add("Bass", 180, -32, p.sub, {
        lpf = 110, room = p.cabin * 0.5, delayMs = 4.5
    })
end
```
脚本还原了坐在左驾驶位时左前门更近、右前门略远（带约 3.2ms 声程差）的真实声场偏置，并搭配后门补声、前挡风玻璃反射与后备箱低音炮。)BLIND" },
        { "T13", R"BLIND(```lua
-- @title: 低音鼓点呼吸声场
-- @desc: 主唱稳居正前，伴奏与环境声随低音鼓点瞬态自动向外扩张，安静时平滑收窄回拢。
param("min_w", "安静最窄宽度 (度)", 20, 5, 60)
param("max_w", "鼓点最宽宽度 (度)", 115, 50, 150)
param("sens", "鼓点灵敏度", 1.3, 0.4, 2.5)
param("release", "回缩速度", 3.2, 0.6, 10.0)
param("bloom", "外圈氛围绽放", 0.35, 0.0, 1.0)

local env = 0

function update(t, dt, meter, out)
    local drive = math.clamp((meter.bass * 0.85 + meter.onset * 0.35) * p.sens, 0, 1)
    local coeff = drive > env and math.clamp(dt * 20, 0, 1) or math.clamp(dt * p.release, 0, 1)
    env = math.lerp(env, drive, coeff)

    local w = math.lerp(p.min_w, p.max_w, env)
    local sideGain = math.clamp(0.92 + env * 0.28, 0, 2.0)
    local sideRoom = math.clamp(0.22 + env * 0.38, 0, 1.0)

    out.add("C", 0, 0, 1.0, { room = 0.2 })
    out.add("SideL", w, env * 10, sideGain, { room = sideRoom })
    out.add("SideR", -w, env * 10, sideGain, { room = sideRoom })

    local outerAz = math.clamp(w + 25, 0, 165)
    out.add("DiffL", outerAz, 18, p.bloom * env, { room = 0.72 })
    out.add("DiffR", -outerAz, 18, p.bloom * env, { room = 0.72 })
end
```
低音鼓点落下时包络快速响应，把左右伴奏与外圈漫射瞬间撑开形成呼吸感；音乐转轻时再按「回缩速度」平滑收拢到贴近中轴的位置。)BLIND" },
        { "T16", R"BLIND(```lua
-- @title: 简易 KTV 消人声伴奏模式
-- @desc: 压低中置拆流人声、提升左右伴奏并添加 KTV 包厢环绕氛围，适合跟唱练习。
param("vocal_lvl", "原唱保留量", 0.22, 0.0, 1.0)
param("inst_gain", "伴奏音量", 1.25, 0.5, 1.8)
param("width", "伴奏宽度 (度)", 55, 25, 110)
param("ktv_room", "包厢混响氛围", 0.45, 0.0, 1.0)
param("hall_mode", "大厅混响开关", 1, 0, 1)

function update(t, dt, meter, out)
    out.room(p.hall_mode > 0.5 and "reverberant" or "ambient")

    out.add("C", 0, 0, p.vocal_lvl, { room = p.ktv_room * 0.6 })
    out.add("SideL", p.width, 0, p.inst_gain, { room = p.ktv_room * 0.5 })
    out.add("SideR", -p.width, 0, p.inst_gain, { room = p.ktv_room * 0.5 })

    out.add("DiffL", 115, 15, 0.45 * p.ktv_room, { room = 0.85, delayMs = 18 })
    out.add("DiffR", -115, 15, 0.45 * p.ktv_room, { room = 0.85, delayMs = 24 })
end
```
通过降低中置人声通道（C）并拉高左右伴奏（SideL/SideR）与后方包厢漫射来实现 KTV 消人声效果。)BLIND" },
        { "T20", R"BLIND(```lua
-- @title: 空旷山谷四重回音
-- @desc: 主声位于正前方，四周山壁依次传来 4 次延时递增、音量递减且音色逐渐变闷的回声。
param("delay", "回声间隔 (ms)", 210, 80, 240)
param("echo_gain", "首声回音强度", 0.85, 0.0, 1.4)
param("decay", "逐次衰减率", 0.64, 0.35, 0.85)
param("damp", "变闷程度 (越低越闷)", 0.60, 0.35, 0.85)
param("width", "主声宽度 (度)", 24, 0, 60)

local dirs = {
    { 75, 15 },
    { -85, 20 },
    { 145, 25 },
    { -140, 30 }
}

function update(t, dt, meter, out)
    out.room("reverberant")

    out.add("L", p.width, 0, 1.0, { room = 0.35 })
    out.add("R", -p.width, 0, 1.0, { room = 0.35 })

    for i = 1, 4 do
        local g = math.clamp(p.echo_gain * (p.decay ^ i), 0.0, 2.0)
        local lpf = math.clamp(6000 * (p.damp ^ i), 450, 12000)
        local dly = math.clamp(p.delay * i, 0, 1000)
        local rm = math.clamp(0.55 + i * 0.11, 0.0, 1.0)
        out.add("Mono", dirs[i][1], dirs[i][2], g, {
            delayMs = dly,
            lpf = lpf,
            hpf = 160 + i * 35,
            room = rm
        })
    end
end
```
正前方保留清晰主声，左前、右、左后、右后四个高处方位会依次传来 4 次逐渐衰减且高频不断滚降变闷的山谷回声。)BLIND" },
        { "T21", R"BLIND(```lua
-- @title: 三频立体星空声场
-- @desc: 低音沉于脚下，中频乐器贴近双耳，高频化作 4 颗繁星在头顶缓慢漂浮闪烁。
param("bass_gain", "脚底低音", 1.15, 0.0, 1.8)
param("mid_gain", "耳边中频", 1.0, 0.0, 1.6)
param("high_gain", "头顶高频星群", 1.1, 0.0, 1.8)
param("drift", "星群飘移速度", 0.08, 0.0, 0.4)
param("twinkle", "高频闪烁感", 0.4, 0.0, 1.0)

local phase = 0

function update(t, dt, meter, out)
    out.bassBypass(false)
    phase = (phase + dt * p.drift * 2 * math.pi) % (2 * math.pi)

    out.add("Bass", 0, -85, p.bass_gain, { room = 0.15 })
    out.add("Mono", 0, -75, math.clamp(p.bass_gain * 0.55, 0, 2.0), {
        hpf = 95, lpf = 240, room = 0.2
    })

    out.add("L", 85, 0, p.mid_gain, { hpf = 240, lpf = 3200, room = 0.1 })
    out.add("R", -85, 0, p.mid_gain, { hpf = 240, lpf = 3200, room = 0.1 })

    local tw = 1.0 + p.twinkle * meter.high * 0.45
    local gMain = math.clamp(p.high_gain * 0.85 * tw, 0, 2.0)
    local gAir = math.clamp(p.high_gain * 0.65 * tw, 0, 2.0)

    out.add("L", 55 * math.sin(phase) + 25 * math.cos(3 * phase),
            64 + 18 * math.sin(2 * phase), gMain, {
        hpf = 3200, lpf = 8000, room = 0.55
    })
    out.add("R", -55 * math.cos(phase) - 25 * math.sin(3 * phase),
            66 + 18 * math.cos(2 * phase), gMain, {
        hpf = 3200, lpf = 8000, room = 0.55
    })
    out.add("DiffL", 120 * math.sin(phase + 1.1),
            72 + 14 * math.cos(3 * phase), gAir, {
        hpf = 5500, room = 0.75
    })
    out.add("DiffR", -120 * math.cos(phase + 0.8),
            74 + 14 * math.sin(3 * phase), gAir, {
        hpf = 5500, room = 0.75
    })
end
```
脚本关闭了低频直通以将超低频与低音真实定位于脚底，中频以极低混响贴近双耳，高频则拆成 4 路星点在头顶缓慢漂浮并随高频能量微微闪烁。)BLIND" },
        { "T26", R"BLIND(```lua
-- @title: 乐队空间方位近似摆位（无 AI 分轨限制版）
-- @desc: 【能力边界说明】引擎不支持吉他/钢琴/鼓等具体乐器的 AI 分轨；本脚本仅用实时频段与声道拆流做近似摆位：低频贝斯实置脚下，左伴奏中频近似吉他放左后、右伴奏近似钢琴放右、瞬态漫射近似鼓放脑后。
param("bass_gain", "脚下低频/贝斯", 1.15, 0.0, 1.8)
param("guitar_gain", "左后近似吉他(左伴奏)", 1.05, 0.0, 1.8)
param("piano_gain", "右侧近似钢琴(右伴奏)", 1.05, 0.0, 1.8)
param("drum_gain", "后方近似鼓组(瞬态)", 0.85, 0.0, 1.6)
param("vocal_gain", "前方主干/人声", 0.85, 0.0, 1.5)
param("room", "房间混响", 0.35, 0.0, 1.0)

local hit = 0

function update(t, dt, meter, out)
    out.bassBypass(false)

    local coeff = meter.onset > hit and math.clamp(dt * 25, 0, 1) or math.clamp(dt * 6, 0, 1)
    hit = math.lerp(hit, meter.onset, coeff)

    out.add("Bass", 0, -85, p.bass_gain, { room = 0.15 })
    out.add("Mono", 0, -78, math.clamp(p.bass_gain * 0.45, 0, 2.0), {
        hpf = 95, lpf = 190, room = 0.18
    })

    out.add("SideL", 135, 0, p.guitar_gain, {
        hpf = 200, lpf = 5500, room = p.room
    })

    out.add("SideR", -90, 5, p.piano_gain, {
        hpf = 190, lpf = 10000, room = p.room
    })

    local drumLvl = math.clamp(p.drum_gain * (0.7 + hit * 0.65), 0.0, 2.0)
    out.add("Diff", 180, 5, drumLvl, {
        hpf = 160, lpf = 12000, room = p.room * 0.8
    })

    out.add("C", 0, 0, p.vocal_gain, { hpf = 180, room = p.room * 0.6 })
end
```
说明：SpatialStage 基于实时数学拆流，无法像 AI 分轨那样精准单独提取吉他、钢琴或鼓组。)BLIND" }
    };

    std::vector<float> inL(256), inR(256), outL(256), outR(256);
    int blindPassed = 0;
    for (const auto& bc : blindCases) {
        auto cr = eng.compileAndPublishWorkshopScript(bc.reply);
        if (!cr.ok) {
            std::printf("  [FAIL] Blind prompt %s failed to compile: %s\n", bc.id, cr.errorMsg.c_str());
            continue;
        }
        SpatialParams p{};
        p.spatialEnabled = true;
        p.workshopEnabled = true;
        for (size_t k = 0; k < cr.params.size() && k < 8; ++k) p.workshopParams[k] = cr.params[k].defaultVal;
        eng.publishParams(p);

        double outE = 0.0;
        bool finite = true;
        for (int b = 0; b < 20; ++b) {
            for (int i = 0; i < 256; ++i) {
                const float t = static_cast<float>(b * 256 + i) / 48000.0f;
                inL[i] = 0.25f * std::sin(2.0f * kPi * 65.0f * t)
                       + 0.20f * std::sin(2.0f * kPi * 440.0f * t)
                       + 0.12f * std::sin(2.0f * kPi * 5200.0f * t);
                inR[i] = 0.25f * std::sin(2.0f * kPi * 65.0f * t)
                       + 0.20f * std::sin(2.0f * kPi * 660.0f * t)
                       - 0.12f * std::sin(2.0f * kPi * 6100.0f * t);
            }
            eng.processStereoBlock(inL.data(), inR.data(), outL.data(), outR.data());
            for (int i = 0; i < 256; ++i) {
                if (!std::isfinite(outL[i]) || !std::isfinite(outR[i])) finite = false;
                outE += double(outL[i]) * outL[i] + double(outR[i]) * outR[i];
            }
        }
        const bool faulted = eng.readWorkshopTelemetryUi().faulted;
        if (finite && outE > 1e-4 && !faulted) ++blindPassed;
        else std::printf("  [FAIL] Blind prompt %s runtime issue: finite=%d outE=%.3e faulted=%d\n", bc.id, finite, outE, faulted);
    }
    CHECK(blindPassed == 10, "10/10 Verbatim Blind AI Replies compile & render cleanly (passed=%d/10)", blindPassed);

    // 2. [C1] Forged non-table state passed to ipairs iterator must fail cleanly via Lua error (no process crash!)
    {
        const char* c1 = R"(
function update(t, dt, meter, out)
    local f = ipairs({})
    f(0x41414141, 0)
    out.add("L", 0, 0, 1.0)
end
)";
        auto cr = eng.compileAndPublishWorkshopScript(c1);
        CHECK(!cr.ok, "[C1] ipairs() forged non-table state rejected safely without crash");
    }

    // 3. [C2] Long unknown source string (>SSO) inside RT update() causes ZERO OS heap allocations & faults cleanly
    {
        const char* c2 = R"(
local n = 0
function update(t, dt, meter, out)
    n = n + 1
    if n == 12 then
        out.add("averyveryverylonginvalidstemsource_exceeding_sso_buffer_size_64", 0, 0, 1.0)
    else
        out.add("L", 30, 0, 1.0)
        out.add("R", -30, 0, 1.0)
    end
end
)";
        auto cr = eng.compileAndPublishWorkshopScript(c2);
        CHECK(cr.ok, "[C2] Delayed long invalid source script compiles");
        SpatialParams p{};
        p.spatialEnabled = true;
        p.workshopEnabled = true;
        eng.publishParams(p);

        g_rtAllocCount = 0;
        g_forbidRtAlloc = true;
        for (int b = 0; b < 20; ++b) {
            eng.processStereoBlock(inL.data(), inR.data(), outL.data(), outR.data());
        }
        g_forbidRtAlloc = false;
        const bool faulted = eng.readWorkshopTelemetryUi().faulted;
        CHECK(g_rtAllocCount == 0 && faulted,
              "[C2] Long >SSO invalid source in RT: rtOsAllocs=%d (==0), faulted=%d (==1)",
              g_rtAllocCount, faulted ? 1 : 0);
    }

    // 4. [H1] STFT stem script toggled ON -> OFF -> ON must NOT go silent (needsStft preserved across reset!)
    {
        const char* h1 = R"(
function update(t, dt, meter, out)
    out.bassBypass(false)
    out.add("C", 0, 0, 1.0, { room = 0.0 })
    out.add("SideL", 60, 0, 1.0, { room = 0.0 })
    out.add("SideR", -60, 0, 1.0, { room = 0.0 })
end
)";
        auto cr = eng.compileAndPublishWorkshopScript(h1);
        CHECK(cr.ok, "[H1] STFT C/SideL/SideR script compiles");
        SpatialParams pOn{};  pOn.spatialEnabled = true;  pOn.workshopEnabled = true;
        SpatialParams pOff{}; pOff.spatialEnabled = true; pOff.workshopEnabled = false;

        auto feedTone = [&](int blocks) {
            double e = 0.0;
            for (int b = 0; b < blocks; ++b) {
                for (int i = 0; i < 256; ++i) {
                    const float t = static_cast<float>(b * 256 + i) / 48000.0f;
                    inL[i] = 0.30f * std::sin(2.0f * kPi * 600.0f * t);
                    inR[i] = 0.30f * std::sin(2.0f * kPi * 600.0f * t);
                }
                eng.processStereoBlock(inL.data(), inR.data(), outL.data(), outR.data());
                if (b >= blocks - 10) {
                    for (int i = 0; i < 256; ++i) e += double(outL[i]) * outL[i] + double(outR[i]) * outR[i];
                }
            }
            return e;
        };
        eng.publishParams(pOn);  const double e1 = feedTone(25);
        eng.publishParams(pOff); (void)feedTone(10);
        eng.publishParams(pOn);  const double e2 = feedTone(30);
        CHECK(e1 > 1.0 && e2 > 1.0 && std::abs(10.0 * std::log10(e2 / e1)) < 1.5,
              "[H1] STFT script toggle ON->OFF->ON stays alive: e1=%.2f e2=%.2f (ratio=%.2f dB)",
              e1, e2, 10.0 * std::log10(std::max(e2, 1e-12) / std::max(e1, 1e-12)));
    }

    // 5. [H2] Bass source uses true 80 Hz LR4 LP4 (800 Hz vocal tone attenuated > 30 dB vs 60 Hz sub!)
    {
        const char* h2 = R"(
function update(t, dt, meter, out)
    out.bassBypass(false)
    out.add("Bass", 0, -85, 1.0, { room = 0.0 })
end
)";
        auto cr = eng.compileAndPublishWorkshopScript(h2);
        CHECK(cr.ok, "[H2] Pure Bass-source script compiles");
        SpatialParams p{};
        p.spatialEnabled = true;
        p.workshopEnabled = true;
        eng.publishParams(p);

        auto measureFreqRmsDb = [&](float freqHz) {
            eng.reset();
            eng.publishParams(p);
            double e = 0.0;
            for (int b = 0; b < 45; ++b) {
                for (int i = 0; i < 256; ++i) {
                    const float t = static_cast<float>(b * 256 + i) / 48000.0f;
                    inL[i] = inR[i] = 0.35f * std::sin(2.0f * kPi * freqHz * t);
                }
                eng.processStereoBlock(inL.data(), inR.data(), outL.data(), outR.data());
                if (b >= 20) {
                    for (int i = 0; i < 256; ++i) e += 0.5 * (double(outL[i]) * outL[i] + double(outR[i]) * outR[i]);
                }
            }
            return 10.0 * std::log10(std::max(e / (25 * 256.0), 1e-18));
        };
        const double db60  = measureFreqRmsDb(60.0f);
        const double db800 = measureFreqRmsDb(800.0f);
        CHECK((db60 - db800) > 30.0,
              "[H2] Bass source 80 Hz LR4 LP4 isolation: 60 Hz=%+.1f dB vs 800 Hz=%+.1f dB (rej=%.1f dB > 30 dB)",
              db60, db800, db60 - db800);
    }

    // 6. [H3] Single-argument math.randomseed(42) compiles & runs cleanly
    {
        const char* h3 = R"(
math.randomseed(42)
local jitter = math.random() * 10.0
function update(t, dt, meter, out)
    out.add("L", 30 + jitter, 0, 1.0)
    out.add("R", -30 - jitter, 0, 1.0)
end
)";
        auto cr = eng.compileAndPublishWorkshopScript(h3);
        CHECK(cr.ok, "[H3] Single-argument math.randomseed(42) compiles cleanly");
    }

    // 7. [U-H5] Single-quoted param('speed', '转速', 0.15, 0, 1) bakes live value 0.42f cleanly in share card
    {
        const char* src = "param('speed', '转速', 0.15, 0, 1)\nfunction update(t,dt,m,out) out.add('L', p.speed*90, 0, 1) end\n";
        auto cr0 = eng.compileAndPublishWorkshopScript(src);
        std::array<float, kMaxWorkshopParams> liveVals{};
        liveVals[0] = 0.42f;
        std::array<float, kMaxWorkshopObjects> azOff{}, elOff{}, gMul{};
        gMul.fill(1.0f);
        azOff[0] = -45.0f;
        elOff[0] = +18.5f;
        gMul[0]  = 1.25f;
        const std::string card = exportWorkshopShareCard(
            cr0.cleanCode, "测试\"卡片\"", "Tester", "测试", "描述", cr0.params, liveVals,
            &azOff, &elOff, &gMul);
        auto cr1 = eng.compileAndPublishWorkshopScript(card);
        std::array<float, kMaxWorkshopObjects> pAz{}, pEl{}, pGm{};
        parseWorkshopOrbOffsets(card, pAz, pEl, pGm);
        CHECK(cr0.ok && cr1.ok && cr1.params.size() == 1 && std::abs(cr1.params[0].defaultVal - 0.42f) < 0.005f &&
              std::abs(pAz[0] - (-45.0f)) < 0.1f && std::abs(pEl[0] - 18.5f) < 0.1f && std::abs(pGm[0] - 1.25f) < 0.02f,
              "[U-H5] Share-card param + @orb_offset round-trip: ok=%d def=%.3f az=%.1f el=%.1f gm=%.2f",
              cr1.ok ? 1 : 0, cr1.params.empty() ? -1.0f : cr1.params[0].defaultVal, pAz[0], pEl[0], pGm[0]);
    }

    // 8. Interactive 3D Dome Orb Drag Offset & Gain Multiplier (0 RT heap allocs, radar steering + mute)
    {
        const char* orbScript = R"(
function update(t, dt, meter, out)
    out.bassBypass(false)
    out.add("Mono", 0, 0, 1.0, { room = 0.0 })
end
)";
        auto cr = eng.compileAndPublishWorkshopScript(orbScript);
        CHECK(cr.ok, "Orb-drag test script compiles");
        SpatialParams p{};
        p.spatialEnabled = true;
        p.workshopEnabled = true;
        p.workshopOrbAzOffsetDeg[0] = -90.0f; // Drag front 0 deg -> Right -90 deg (sector ~24)
        p.workshopOrbElOffsetDeg[0] = 15.0f;
        eng.publishParams(p);

        g_rtAllocCount = 0;
        g_forbidRtAlloc = true;
        for (int b = 0; b < 30; ++b) {
            for (int i = 0; i < 256; ++i) {
                const float s = 0.35f * std::sin(2.0f * kPi * 1000.0f * static_cast<float>(b * 256 + i) / 48000.0f);
                inL[i] = inR[i] = s;
            }
            eng.processStereoBlock(inL.data(), inR.data(), outL.data(), outR.data());
        }
        g_forbidRtAlloc = false;

        int peakSec = 0;
        float bestV = -1.0f;
        for (int s = 0; s < kRadarSectors; ++s) {
            const float v = eng.meters().radarSector[s].load(std::memory_order_relaxed);
            if (v > bestV) { bestV = v; peakSec = s; }
        }
        const auto tel = eng.readWorkshopTelemetryUi();
        const int circErr = std::min(std::abs(peakSec - 24), kRadarSectors - std::abs(peakSec - 24));
        CHECK(g_rtAllocCount == 0 && circErr <= 2 &&
              std::abs(tel.objects[0].azDeg - (-90.0f)) < 0.1f &&
              std::abs(tel.objects[0].rawAzDeg) < 0.1f &&
              tel.objects[0].source == static_cast<uint8_t>(WorkshopSource::Mono),
              "Orb drag 0->-90 deg: rtAllocs=%d peakSec=%d(~24) az=%.1f rawAz=%.1f src=%u",
              g_rtAllocCount, peakSec, tel.objects[0].azDeg, tel.objects[0].rawAzDeg,
              static_cast<unsigned>(tel.objects[0].source));

        // Wheel gain multiplier 0.0 mutes orb 0 cleanly
        p.workshopOrbGainMul[0] = 0.0f;
        eng.publishParams(p);
        double muteE = 0.0;
        for (int b = 0; b < 15; ++b) {
            eng.processStereoBlock(inL.data(), inR.data(), outL.data(), outR.data());
            if (b >= 10) {
                for (int i = 0; i < 256; ++i) muteE += double(outL[i]) * outL[i] + double(outR[i]) * outR[i];
            }
        }
        CHECK(muteE < 1e-4, "Orb wheel gainMul=0.0 mutes source cleanly (muteE=%.3e)", muteE);
    }

    // 10. Full 360-deg click-free rotation regression on 颅内双箱巡航 (default flagship builtins[0])
    //     Regression for allLeft/allRight auto-bassBypass hard-switching pops every ~1.5s!
    {
        const auto& builtins = getBuiltinWorkshopPresets();
        CHECK(builtins[0].id == "builtin_8d_cruise", "Flagship preset 0 is 颅内双箱巡航 (120 deg)");
        auto cr = eng.compileAndPublishWorkshopScript(builtins[0].code); // 颅内双箱巡航 (spread=120, speed=0.15)
        CHECK(cr.ok, "8D Dual-Speaker Cruise compiles for full-revolution click test");
        SpatialParams p{};
        p.spatialEnabled = true;
        p.workshopEnabled = true;
        for (size_t k = 0; k < cr.params.size() && k < 8; ++k) p.workshopParams[k] = cr.params[k].defaultVal;
        eng.reset();
        eng.publishParams(p);

        float prevL1 = 0.0f, prevL2 = 0.0f, prevR1 = 0.0f, prevR2 = 0.0f;
        float maxD2 = 0.0f;
        // 1300 blocks ~= 6.93 s (> 1 full 360 deg revolution at 0.15 rev/s)
        for (int b = 0; b < 1300; ++b) {
            for (int i = 0; i < 256; ++i) {
                const float t = static_cast<float>(b * 256 + i) / 48000.0f;
                const float s = 0.35f * std::sin(2.0f * kPi * 60.0f * t)
                              + 0.20f * std::sin(2.0f * kPi * 440.0f * t);
                inL[i] = inR[i] = s;
            }
            eng.processStereoBlock(inL.data(), inR.data(), outL.data(), outR.data());
            for (int i = 0; i < 256; ++i) {
                const float xL = outL[i], xR = outR[i];
                if (b >= 30) {
                    maxD2 = std::max(maxD2, std::abs(xL - 2.0f * prevL1 + prevL2));
                    maxD2 = std::max(maxD2, std::abs(xR - 2.0f * prevR1 + prevR2));
                }
                prevL2 = prevL1; prevL1 = xL;
                prevR2 = prevR1; prevR1 = xR;
            }
        }
        CHECK(maxD2 < 0.015f, "Full 360-deg 颅内双箱巡航 click-free (max 2nd-diff=%.5f < 0.015)", maxD2);
    }

    // 11. Dynamic out.bassBypass(true -> false -> true) mid-playback uses 15 ms clickless ramp (0 RT allocs)
    {
        const char* toggleScript = R"(
param("bp", "BassBypass", 1, 0, 1)
function update(t, dt, meter, out)
    out.bassBypass(p.bp > 0.5)
    out.add("L",  30, 0, 1.0)
    out.add("R", -30, 0, 1.0)
end
)";
        auto cr = eng.compileAndPublishWorkshopScript(toggleScript);
        CHECK(cr.ok, "Dynamic bassBypass toggle script compiles");
        SpatialParams p{};
        p.spatialEnabled = true;
        p.workshopEnabled = true;
        p.workshopParams[0] = 1.0f;
        eng.reset();
        eng.publishParams(p);

        float prevL1 = 0.0f, prevL2 = 0.0f, prevR1 = 0.0f, prevR2 = 0.0f;
        float maxD2 = 0.0f;
        g_rtAllocCount = 0;
        g_forbidRtAlloc = true;
        for (int b = 0; b < 120; ++b) {
            if (b == 40) { p.workshopParams[0] = 0.0f; eng.publishParams(p); }
            if (b == 80) { p.workshopParams[0] = 1.0f; eng.publishParams(p); }
            for (int i = 0; i < 256; ++i) {
                const float t = static_cast<float>(b * 256 + i) / 48000.0f;
                inL[i] = inR[i] = 0.40f * std::sin(2.0f * kPi * 55.0f * t);
            }
            eng.processStereoBlock(inL.data(), inR.data(), outL.data(), outR.data());
            for (int i = 0; i < 256; ++i) {
                const float xL = outL[i], xR = outR[i];
                if (b >= 25) {
                    maxD2 = std::max(maxD2, std::abs(xL - 2.0f * prevL1 + prevL2));
                    maxD2 = std::max(maxD2, std::abs(xR - 2.0f * prevR1 + prevR2));
                }
                prevL2 = prevL1; prevL1 = xL;
                prevR2 = prevR1; prevR1 = xR;
            }
        }
        g_forbidRtAlloc = false;
        CHECK(g_rtAllocCount == 0 && maxD2 < 0.015f,
              "Dynamic bassBypass true->false->true on 55 Hz bass: rtAllocs=%d maxD2=%.5f (<0.015)",
              g_rtAllocCount, maxD2);
    }

    // 12. Native 7.1 Green Mode: Play-A BS.775 preserves FC/SL dialogue (even when FL=FR=0) & Workshop OFF stays bit-exact!
    {
        const auto& builtins = getBuiltinWorkshopPresets();
        auto cr = eng.compileAndPublishWorkshopScript(builtins[0].code); // Play-A L/R 颅内双箱巡航
        CHECK(cr.ok, "Play-A 8D Cruise compiles for Green 7.1 test");

        SpatialParams p{};
        p.spatialEnabled = true;
        p.workshopEnabled = true;
        p.inputOverride = InputOverride::ForceNativeSurround;
        for (size_t k = 0; k < cr.params.size() && k < 8; ++k) p.workshopParams[k] = cr.params[k].defaultVal;
        eng.reset();
        eng.publishParams(p);

        std::array<std::array<float, 256>, 8> in8{};
        const float* in8Ptrs[8];
        for (int c = 0; c < 8; ++c) in8Ptrs[c] = in8[c].data();
        float* out2Ptrs[2] = { outL.data(), outR.data() };

        double playAE = 0.0;
        g_rtAllocCount = 0;
        g_forbidRtAlloc = true;
        for (int b = 0; b < 45; ++b) {
            for (int c = 0; c < 8; ++c) in8[c].fill(0.0f);
            for (int i = 0; i < 256; ++i) {
                const float t = static_cast<float>(b * 256 + i) / 48000.0f;
                // FL=0, FR=0; ONLY Center (ch2) and Side-Left (ch6) have audio!
                in8[2][i] = 0.35f * std::sin(2.0f * kPi * 520.0f * t);
                in8[6][i] = 0.25f * std::sin(2.0f * kPi * 1200.0f * t);
            }
            eng.processBlock(in8Ptrs, 8, out2Ptrs, 2);
            if (b >= 35) {
                for (int i = 0; i < 256; ++i) playAE += double(outL[i]) * outL[i] + double(outR[i]) * outR[i];
            }
        }
        g_forbidRtAlloc = false;
        const auto telA = eng.readWorkshopTelemetryUi();
        CHECK(g_rtAllocCount == 0 && playAE > 1.0 && telA.inputChannels == 8 && !telA.faulted,
              "Green 7.1 Play-A BS.775 preserves FC+SL dialogue: rtAllocs=%d E=%.2f ch=%u",
              g_rtAllocCount, playAE, telA.inputChannels);
    }

    // 13. Native 7.1 & 5.1 Play-B (builtin_71_cinema_rot): 0 ms STFT latency, limited=false for 8ch@1.0, true 5.1 ch4->SL mapping!
    auto findBuiltinPreset = [](const char* id) -> const WorkshopPresetEntry* {
        for (const auto& bp : getBuiltinWorkshopPresets()) {
            if (bp.id == id) return &bp;
        }
        return nullptr;
    };
    {
        const auto* t44 = findBuiltinPreset("builtin_71_cinema_rot");
        CHECK(t44 != nullptr, "Play-B builtin_71_cinema_rot found in official catalog");
        auto cr = eng.compileAndPublishWorkshopScript(t44 ? t44->code : "");
        CHECK(cr.ok, "Play-B builtin_71_cinema_rot 7.1 discrete script compiles");

        SpatialParams p{};
        p.spatialEnabled = true;
        p.workshopEnabled = true;
        p.inputOverride = InputOverride::ForceNativeSurround;
        for (size_t k = 0; k < cr.params.size() && k < 8; ++k) p.workshopParams[k] = cr.params[k].defaultVal;
        eng.reset();
        eng.publishParams(p);

        std::array<std::array<float, 256>, 8> in8{};
        const float* in8Ptrs[8];
        for (int c = 0; c < 8; ++c) in8Ptrs[c] = in8[c].data();
        float* out2Ptrs[2] = { outL.data(), outR.data() };

        double e71 = 0.0;
        g_rtAllocCount = 0;
        g_forbidRtAlloc = true;
        for (int b = 0; b < 45; ++b) {
            for (int c = 0; c < 8; ++c) in8[c].fill(0.0f);
            for (int i = 0; i < 256; ++i) {
                const float t = static_cast<float>(b * 256 + i) / 48000.0f;
                in8[2][i] = 0.25f * std::sin(2.0f * kPi * 600.0f * t);
                in8[6][i] = 0.25f * std::sin(2.0f * kPi * 900.0f * t); // activates 7.1 (non-5.1)
            }
            eng.processBlock(in8Ptrs, 8, out2Ptrs, 2);
            if (b >= 35) {
                for (int i = 0; i < 256; ++i) e71 += double(outL[i]) * outL[i] + double(outR[i]) * outR[i];
            }
        }
        g_forbidRtAlloc = false;
        const auto tel71 = eng.readWorkshopTelemetryUi();
        const int lat71 = eng.currentAlgoLatencySamples();
        const int wsStftLat71 = eng.workshopEngine().currentLatencySamples(/*nativeSurround=*/true);
        CHECK(g_rtAllocCount == 0 && e71 > 1.0 && wsStftLat71 == 0 && !tel71.limited &&
              tel71.inputChannels == 8 && !tel71.usesStft && !tel71.faulted,
              "Green 7.1 Play-B T44: rtAllocs=%d E=%.2f wsStftLat=%d algoLat=%d limited=%d ch=%u",
              g_rtAllocCount, e71, wsStftLat71, lat71, tel71.limited ? 1 : 0, tel71.inputChannels);

        // 5.1 layout mapping (6ch input where ch4/ch5 = SL/SR -> T44 omits RL/RR & renders ch4 cleanly on SL!)
        eng.reset();
        eng.publishParams(p);
        double e51 = 0.0;
        for (int b = 0; b < 45; ++b) {
            for (int c = 0; c < 8; ++c) in8[c].fill(0.0f);
            for (int i = 0; i < 256; ++i) {
                const float t = static_cast<float>(b * 256 + i) / 48000.0f;
                in8[4][i] = 0.35f * std::sin(2.0f * kPi * 880.0f * t); // Windows 5.1 surround-left in ch4
            }
            eng.processBlock(in8Ptrs, 6, out2Ptrs, 2);
            if (b >= 35) {
                for (int i = 0; i < 256; ++i) e51 += double(outL[i]) * outL[i] + double(outR[i]) * outR[i];
            }
        }
        const auto tel51 = eng.readWorkshopTelemetryUi();
        CHECK(e51 > 0.5 && tel51.inputChannels == 6 && tel51.objectCount == 6 && !tel51.faulted,
              "Green 5.1 Play-B layout maps ch4->SL cleanly: E=%.2f ch=%u objs=%u",
              e51, tel51.inputChannels, tel51.objectCount);
    }

    // 14. Home Theater 7.1 + Native 7.1 + Workshop Play-B: physical subwoofer outCh[3] active & Win+Alt+V Bypass preserves ch2/ch4!
    {
        const auto* t44 = findBuiltinPreset("builtin_71_cinema_rot");
        auto cr = eng.compileAndPublishWorkshopScript(t44 ? t44->code : "");
        CHECK(cr.ok, "Play-B builtin_71_cinema_rot compiles for HomeTheater 7.1 test");

        SpatialParams p{};
        p.spatialEnabled = true;
        p.workshopEnabled = true;
        p.outputTarget = OutputTarget::HomeTheater71;
        p.inputOverride = InputOverride::ForceNativeSurround;
        for (size_t k = 0; k < cr.params.size() && k < 8; ++k) p.workshopParams[k] = cr.params[k].defaultVal;
        eng.reset();
        eng.publishParams(p);

        std::array<std::array<float, 256>, 8> in8{}, out8{};
        const float* in8Ptrs[8];
        float* out8Ptrs[8];
        for (int c = 0; c < 8; ++c) { in8Ptrs[c] = in8[c].data(); out8Ptrs[c] = out8[c].data(); }

        double subWetE = 0.0;
        g_rtAllocCount = 0;
        g_forbidRtAlloc = true;
        for (int b = 0; b < 45; ++b) {
            for (int c = 0; c < 8; ++c) in8[c].fill(0.0f);
            for (int i = 0; i < 256; ++i) {
                const float t = static_cast<float>(b * 256 + i) / 48000.0f;
                in8[2][i] = 0.30f * std::sin(2.0f * kPi * 700.0f * t); // FC
                in8[3][i] = 0.40f * std::sin(2.0f * kPi * 60.0f * t);  // LFE
                in8[4][i] = 0.30f * std::sin(2.0f * kPi * 1100.0f * t);// RL
                in8[6][i] = 0.20f * std::sin(2.0f * kPi * 1400.0f * t);// SL (marks 7.1)
            }
            eng.processBlock(in8Ptrs, 8, out8Ptrs, 8);
            if (b >= 35) {
                for (int i = 0; i < 256; ++i) subWetE += double(out8[3][i]) * out8[3][i];
            }
        }
        // Toggle Win+Alt+V Bypass (spatialEnabled = false): ALL 8 native speakers MUST pass through!
        p.spatialEnabled = false;
        eng.publishParams(p);
        double fcDryE = 0.0, lfeDryE = 0.0, rlDryE = 0.0;
        for (int b = 0; b < 25; ++b) {
            for (int c = 0; c < 8; ++c) in8[c].fill(0.0f);
            for (int i = 0; i < 256; ++i) {
                const float t = static_cast<float>((45 + b) * 256 + i) / 48000.0f;
                in8[2][i] = 0.30f * std::sin(2.0f * kPi * 700.0f * t);
                in8[3][i] = 0.40f * std::sin(2.0f * kPi * 60.0f * t);
                in8[4][i] = 0.30f * std::sin(2.0f * kPi * 1100.0f * t);
                in8[6][i] = 0.20f * std::sin(2.0f * kPi * 1400.0f * t);
            }
            eng.processBlock(in8Ptrs, 8, out8Ptrs, 8);
            if (b >= 15) {
                for (int i = 0; i < 256; ++i) {
                    fcDryE  += double(out8[2][i]) * out8[2][i];
                    lfeDryE += double(out8[3][i]) * out8[3][i];
                    rlDryE  += double(out8[4][i]) * out8[4][i];
                }
            }
        }
        g_forbidRtAlloc = false;
        CHECK(g_rtAllocCount == 0 && subWetE > 1.0 && fcDryE > 1.0 && lfeDryE > 1.0 && rlDryE > 1.0,
              "HomeTheater 7.1 Play-B LFE active (subE=%.2f) & Bypass preserves FC/LFE/RL (%.2f/%.2f/%.2f), allocs=%d",
              subWetE, fcDryE, lfeDryE, rlDryE, g_rtAllocCount);
    }

    // 15. ConfigStore v13: SceneSlot::Workshop b4/g4 persistence, multiline prompt escaping, & v12 migration safety!
    {
        const std::filesystem::path tmpIni = std::filesystem::temp_directory_path() / L"spatialstage_ws_v13_test.ini";
        AppConfig saved{};
        ConfigStore::initDefaultScenes(saved);
        saved.activeBlueScene  = SceneSlot::Music;
        saved.activeGreenScene = SceneSlot::Workshop;
        saved.blueScenes[static_cast<size_t>(SceneSlot::Workshop)].roomProfile = RoomProfile::Reverberant;
        saved.greenScenes[static_cast<size_t>(SceneSlot::Workshop)].roomProfile = RoomProfile::Direct;
        saved.params.workshopEnabled = true; // Simulate closing while in Green Workshop!
        saved.workshopUserPrompt = "第一行想法\n第二行\\带斜杠\n第三行结尾";
        CHECK(ConfigStore::saveToPath(tmpIni.wstring(), saved), "ConfigStore v13 writes temp config");

        AppConfig loaded{};
        CHECK(ConfigStore::loadFromPath(tmpIni.wstring(), loaded, false), "ConfigStore v13 reloads temp config");
        CHECK(loaded.activeBlueScene == SceneSlot::Music &&
              loaded.activeGreenScene == SceneSlot::Workshop &&
              !loaded.params.workshopEnabled &&
              loaded.blueScenes[static_cast<size_t>(SceneSlot::Workshop)].roomProfile == RoomProfile::Reverberant &&
              loaded.greenScenes[static_cast<size_t>(SceneSlot::Workshop)].roomProfile == RoomProfile::Direct &&
              loaded.workshopUserPrompt == saved.workshopUserPrompt,
              "ConfigStore v13 preserves Blue=Music, Green=Workshop, b4/g4 rooms & multiline prompt");

        // Legacy v12 config with workshopEnabled=1 migrates activeBlueScene -> Workshop cleanly
        {
            std::ofstream lf(tmpIni, std::ios::trunc);
            lf << "dspTuningVersion=12\nactiveBlueScene=0\nactiveGreenScene=2\nworkshopEnabled=1\n";
        }
        AppConfig mig{};
        CHECK(ConfigStore::loadFromPath(tmpIni.wstring(), mig, false), "ConfigStore loads legacy v12 config");
        CHECK(mig.activeBlueScene == SceneSlot::Workshop && mig.params.workshopEnabled,
              "Legacy v12 workshopEnabled=1 migrates activeBlueScene -> Workshop cleanly");

        std::error_code ec;
        std::filesystem::remove(tmpIni, ec);
    }

    // 16. Official Flagship Acoustic Physics Regressions (Cathedral Dome ConcertHall 10m, Doppler Surge, 3D Spiral, Near-Field ASMR, Beat Compass)
    {
        // 16a. Cathedral Dome <-> Silent Chamber (builtin_dome_anechoic): ConcertHall @ 10m, zero-STFT, 0 RT allocs & dome >> chamber tail!
        {
            const auto* dpDome = findBuiltinPreset("builtin_dome_anechoic");
            CHECK(dpDome != nullptr, "builtin_dome_anechoic found in official catalog");
            auto crDome = eng.compileAndPublishWorkshopScript(dpDome ? dpDome->code : "");
            CHECK(crDome.ok && !crDome.usesStftStems &&
                  crDome.virtualRoom == VirtualRoom::ConcertHall &&
                  std::abs(crDome.roomDistanceM - 10.0f) < 0.05f,
                  "Cathedral Dome compiles zero-STFT with ConcertHall @ 10.0m (ok=%d, vr=%d, dist=%.1f)",
                  crDome.ok ? 1 : 0, static_cast<int>(crDome.virtualRoom), crDome.roomDistanceM);

            auto measureDomeTail = [&](float anechoicVal, bool& outFinite, int& outAllocs) -> double {
                SpatialParams pD{};
                pD.spatialEnabled = true;
                pD.workshopEnabled = true;
                for (size_t k = 0; k < crDome.params.size() && k < 8; ++k) pD.workshopParams[k] = crDome.params[k].defaultVal;
                pD.workshopParams[0] = anechoicVal;
                eng.reset();
                eng.publishParams(pD);
                eng.waitForAdjustableRoomIdle();
                double tailE = 0.0;
                outFinite = true;
                g_rtAllocCount = 0;
                g_forbidRtAlloc = true;
                for (int b = 0; b < 90; ++b) {
                    const bool burst = (b < 14);
                    for (int i = 0; i < 256; ++i) {
                        const float t = static_cast<float>(b * 256 + i) / 48000.0f;
                        const float s = burst ? (0.26f * std::sin(2.0f * kPi * 440.0f * t) + 0.18f * std::sin(2.0f * kPi * 3200.0f * t)) : 0.0f;
                        inL[i] = inR[i] = s;
                    }
                    eng.processStereoBlock(inL.data(), inR.data(), outL.data(), outR.data());
                    for (int i = 0; i < 256; ++i) {
                        if (!std::isfinite(outL[i]) || !std::isfinite(outR[i])) outFinite = false;
                        if (b >= 22) tailE += double(outL[i]) * outL[i] + double(outR[i]) * outR[i];
                    }
                }
                g_forbidRtAlloc = false;
                outAllocs = g_rtAllocCount;
                return tailE;
            };
            bool finDome = true, finDry = true;
            int allocDome = 0, allocDry = 0;
            const double tailDome = measureDomeTail(0.0f, finDome, allocDome);
            const double tailDry  = measureDomeTail(1.0f, finDry,  allocDry);
            const double contrastDb = 10.0 * std::log10((tailDome + 1e-12) / (tailDry + 1e-12));
            CHECK(finDome && finDry && allocDome == 0 && allocDry == 0 && contrastDb > 12.0 && !eng.readWorkshopTelemetryUi().faulted,
                  "Cathedral Dome vs Silent Chamber tail contrast = %+.1f dB (>+12 dB), rtAllocs=%d/%d",
                  contrastDb, allocDome, allocDry);
        }

        // 16b. Doppler Near-Far Surge (builtin_doppler_flyby): full cycle click-free, genuine depth span & 0 RT allocs!
        {
            const auto* dpDop = findBuiltinPreset("builtin_doppler_flyby");
            auto crDop = eng.compileAndPublishWorkshopScript(dpDop ? dpDop->code : "");
            CHECK(crDop.ok && !crDop.usesStftStems, "builtin_doppler_flyby compiles zero-STFT");
            SpatialParams pDop{};
            pDop.spatialEnabled = true;
            pDop.workshopEnabled = true;
            for (size_t k = 0; k < crDop.params.size() && k < 8; ++k) pDop.workshopParams[k] = crDop.params[k].defaultVal;
            eng.reset();
            eng.publishParams(pDop);

            float prevL = 0.0f, prevR = 0.0f, maxJump = 0.0f;
            float minR = 2.0f, maxR = 0.0f;
            bool fin = true;
            double eDop = 0.0;
            g_rtAllocCount = 0;
            g_forbidRtAlloc = true;
            for (int b = 0; b < 760; ++b) {
                for (int i = 0; i < 256; ++i) {
                    const float t = static_cast<float>(b * 256 + i) / 48000.0f;
                    inL[i] = inR[i] = 0.24f * std::sin(2.0f * kPi * 440.0f * t);
                }
                eng.processStereoBlock(inL.data(), inR.data(), outL.data(), outR.data());
                for (int i = 0; i < 256; ++i) {
                    if (!std::isfinite(outL[i]) || !std::isfinite(outR[i])) fin = false;
                    if (b >= 25) {
                        maxJump = std::max(maxJump, std::max(std::abs(outL[i] - prevL), std::abs(outR[i] - prevR)));
                        eDop += double(outL[i]) * outL[i] + double(outR[i]) * outR[i];
                    }
                    prevL = outL[i]; prevR = outR[i];
                }
                if (b >= 25) {
                    const auto tel = eng.readWorkshopTelemetryUi();
                    if (tel.objectCount > 0) {
                        minR = std::min(minR, tel.objects[0].visRadius);
                        maxR = std::max(maxR, tel.objects[0].visRadius);
                    }
                }
            }
            g_forbidRtAlloc = false;
            CHECK(g_rtAllocCount == 0 && fin && eDop > 10.0 && maxJump < 0.09f && (maxR - minR) > 0.50f && !eng.readWorkshopTelemetryUi().faulted,
                  "Doppler Surge 4.0s full cycle click-free: maxJump=%.4f (<0.09), rSpan=%.2f, E=%.1f, rtAllocs=%d",
                  maxJump, maxR - minR, eDop, g_rtAllocCount);
        }

        // 16c. 3D Spherical Spiral Elevation (builtin_3d_spiral): full cycle click-free & 0 RT allocs!
        {
            const auto* dpSp = findBuiltinPreset("builtin_3d_spiral");
            auto crSp = eng.compileAndPublishWorkshopScript(dpSp ? dpSp->code : "");
            CHECK(crSp.ok && !crSp.usesStftStems, "builtin_3d_spiral compiles zero-STFT");
            SpatialParams pSp{};
            pSp.spatialEnabled = true;
            pSp.workshopEnabled = true;
            for (size_t k = 0; k < crSp.params.size() && k < 8; ++k) pSp.workshopParams[k] = crSp.params[k].defaultVal;
            eng.reset();
            eng.publishParams(pSp);

            float pL = 0.0f, pR = 0.0f, mj = 0.0f;
            bool fin = true;
            double eSum = 0.0;
            g_rtAllocCount = 0;
            g_forbidRtAlloc = true;
            for (int b = 0; b < 760; ++b) {
                for (int i = 0; i < 256; ++i) {
                    const float t = static_cast<float>(b * 256 + i) / 48000.0f;
                    inL[i] = inR[i] = 0.26f * std::sin(2.0f * kPi * 440.0f * t);
                }
                eng.processStereoBlock(inL.data(), inR.data(), outL.data(), outR.data());
                for (int i = 0; i < 256; ++i) {
                    if (!std::isfinite(outL[i]) || !std::isfinite(outR[i])) fin = false;
                    if (b >= 25) {
                        mj = std::max(mj, std::max(std::abs(outL[i] - pL), std::abs(outR[i] - pR)));
                        eSum += double(outL[i]) * outL[i] + double(outR[i]) * outR[i];
                    }
                    pL = outL[i]; pR = outR[i];
                }
            }
            g_forbidRtAlloc = false;
            CHECK(g_rtAllocCount == 0 && fin && eSum > 10.0 && mj < 0.09f && !eng.readWorkshopTelemetryUi().faulted,
                  "3D Spherical Spiral 4.0s full cycle click-free: maxJump=%.4f (<0.09), E=%.1f, rtAllocs=%d",
                  mj, eSum, g_rtAllocCount);
        }

        // 16d. Near-Field 1.5cm ASMR (builtin_asmr_whisper) & Zero-STFT 2.0 Clarity (builtin_71_cinema_rot)
        {
            const auto* dp11 = findBuiltinPreset("builtin_asmr_whisper");
            auto cr11 = eng.compileAndPublishWorkshopScript(dp11 ? dp11->code : "");
            CHECK(cr11.ok && !cr11.usesStftStems, "ASMR Whisper compiles zero-STFT (ok=%d, stft=%d)", cr11.ok ? 1 : 0, cr11.usesStftStems ? 1 : 0);
            SpatialParams p11{};
            p11.spatialEnabled = true;
            p11.workshopEnabled = true;
            for (size_t k = 0; k < cr11.params.size() && k < 8; ++k) p11.workshopParams[k] = cr11.params[k].defaultVal;
            eng.reset();
            eng.publishParams(p11);
            double eL = 0.0, eR = 0.0;
            float pL = 0.0f, pR = 0.0f, mj = 0.0f;
            bool fin = true;
            g_rtAllocCount = 0;
            g_forbidRtAlloc = true;
            for (int b = 0; b < 90; ++b) {
                for (int i = 0; i < 256; ++i) {
                    const float t = static_cast<float>(b * 256 + i) / 48000.0f;
                    const float s = 0.22f * std::sin(2.0f * kPi * 360.0f * t)
                                  + 0.14f * std::sin(2.0f * kPi * 1200.0f * t);
                    inL[i] = inR[i] = s;
                }
                eng.processStereoBlock(inL.data(), inR.data(), outL.data(), outR.data());
                for (int i = 0; i < 256; ++i) {
                    if (!std::isfinite(outL[i]) || !std::isfinite(outR[i])) fin = false;
                    if (b >= 30) {
                        mj = std::max(mj, std::max(std::abs(outL[i] - pL), std::abs(outR[i] - pR)));
                        eL += double(outL[i]) * outL[i];
                        eR += double(outR[i]) * outR[i];
                    }
                    pL = outL[i]; pR = outR[i];
                }
            }
            g_forbidRtAlloc = false;
            const double ild11 = 10.0 * std::log10((eL + 1e-18) / (eR + 1e-18));
            const auto tel11 = eng.readWorkshopTelemetryUi();
            CHECK(g_rtAllocCount == 0 && fin && ild11 > 12.5 && mj < 0.09f && tel11.objectCount > 0 && tel11.objects[0].visRadius < 0.35f,
                  "Near-Field ASMR 1.5cm: ILD=%+.2f dB (>12.5), maxJump=%.4f, visR=%.2f (<0.35), rtAllocs=%d",
                  ild11, mj, tel11.objectCount > 0 ? tel11.objects[0].visRadius : 1.0f, g_rtAllocCount);

            const auto* dp44 = findBuiltinPreset("builtin_71_cinema_rot");
            auto cr44 = eng.compileAndPublishWorkshopScript(dp44 ? dp44->code : "");
            CHECK(cr44.ok && !cr44.usesStftStems, "Panoramic Cinema compiles with 0-STFT 2.0 clarity (ok=%d, stft=%d)",
                  cr44.ok ? 1 : 0, cr44.usesStftStems ? 1 : 0);
        }

        // 16e. Beat-Locked 1/8-Circle 8-Direction Compass (builtin_beat_compass):
        //      verifies 0-STFT, 0 RT allocs, true 120-BPM Kick(1/3)+Snare(2/4)+8th-HiHat lock,
        //      clean 45-deg clockwise octant stepping (8 beats = full 360-deg orbit), & click-free glide!
        {
            const auto* dpB = findBuiltinPreset("builtin_beat_compass");
            auto crB = eng.compileAndPublishWorkshopScript(dpB ? dpB->code : "");
            CHECK(crB.ok && !crB.usesStftStems, "Beat 8-Direction Compass compiles zero-STFT (ok=%d, stft=%d)",
                  crB.ok ? 1 : 0, crB.usesStftStems ? 1 : 0);
            SpatialParams pB{};
            pB.spatialEnabled = true;
            pB.workshopEnabled = true;
            for (size_t k = 0; k < crB.params.size() && k < 8; ++k) pB.workshopParams[k] = crB.params[k].defaultVal;
            eng.reset();
            eng.publishParams(pB);

            std::mt19937 rngB(42);
            std::uniform_real_distribution<float> nDist(-1.0f, 1.0f);
            float pL = 0.0f, pR = 0.0f, mj = 0.0f;
            bool fin = true;
            double eSum = 0.0;
            int octantSteps = 0;
            int lastOct = -1;
            double kickAge = 9.0, snareAge = 9.0, hatAge = 9.0;
            int prevBeatIdx = -1;
            const double dtS = 1.0 / 48000.0;

            g_rtAllocCount = 0;
            g_forbidRtAlloc = true;
            for (int b = 0; b < 1125; ++b) {
                for (int i = 0; i < 256; ++i) {
                    const double t = double(b * 256 + i) * dtS;
                    const double beatPos = t * 2.0;
                    const int bIdx = static_cast<int>(std::floor(beatPos));
                    const double bFrac = beatPos - double(bIdx);
                    if (bIdx != prevBeatIdx) {
                        prevBeatIdx = bIdx;
                        if ((bIdx % 2) == 0) kickAge = 0.0; else snareAge = 0.0;
                        hatAge = 0.0;
                    }
                    if (std::abs(bFrac - 0.5) < 2.0 * dtS * 0.6) hatAge = 0.0;

                    const float kick  = (kickAge < 0.14) ? float(0.42 * std::exp(-kickAge * 26.0) * std::sin(2.0 * kPi * (52.0 + 105.0 * std::exp(-kickAge * 48.0)) * kickAge)) : 0.0f;
                    const float snare = (snareAge < 0.14) ? float(0.22 * std::exp(-snareAge * 32.0) * std::sin(2.0 * kPi * 210.0 * snareAge) + 0.30 * std::exp(-snareAge * 38.0) * nDist(rngB)) : 0.0f;
                    const float hat   = (hatAge < 0.04) ? float(0.10 * std::exp(-hatAge * 95.0) * nDist(rngB)) : 0.0f;
                    const float pad   = float(0.10 * std::sin(2.0 * kPi * 330.0 * t) + 0.07 * std::sin(2.0 * kPi * 660.0 * t));
                    inL[i] = kick + snare + hat + pad;
                    inR[i] = kick + snare + hat + 0.85f * pad;
                    kickAge += dtS; snareAge += dtS; hatAge += dtS;
                }
                eng.processStereoBlock(inL.data(), inR.data(), outL.data(), outR.data());
                for (int i = 0; i < 256; ++i) {
                    if (!std::isfinite(outL[i]) || !std::isfinite(outR[i])) fin = false;
                    if (b >= 30) {
                        eSum += double(outL[i]) * outL[i] + double(outR[i]) * outR[i];
                    }
                }
                if (b >= 450) {
                    const auto tel = eng.readWorkshopTelemetryUi();
                    if (tel.objectCount >= 2) {
                        const float dAz = std::remainder(tel.objects[0].azDeg - tel.objects[1].azDeg, 360.0f);
                        const float midAz = std::remainder(tel.objects[1].azDeg + 0.5f * dAz, 360.0f);
                        const int oct = (static_cast<int>(std::lround(-midAz / 45.0f)) % 8 + 8) % 8;
                        if (lastOct >= 0 && oct == (lastOct + 1) % 8) ++octantSteps;
                        lastOct = oct;
                    }
                }
            }
            g_forbidRtAlloc = false;
            const float lockedBpm = eng.workshopEngine().debugBeatBpm();
            CHECK(g_rtAllocCount == 0 && fin && eSum > 5.0 &&
                  std::abs(lockedBpm - 120.0f) < 2.5f &&
                  octantSteps >= 6 && octantSteps <= 8 &&
                  !eng.readWorkshopTelemetryUi().faulted,
                  "Beat Compass 120-BPM 1/8-circle octant step: bpm=%.1f (~120), cwSteps=%d (6..8), rtAllocs=%d",
                  lockedBpm, octantSteps, g_rtAllocCount);

            eng.reset();
            eng.publishParams(pB);
            pL = pR = mj = 0.0f;
            int tonalSteps = 0, tonalLastOct = -1;
            for (int b = 0; b < 900; ++b) {
                for (int i = 0; i < 256; ++i) {
                    const double t = double(b * 256 + i) * dtS;
                    const double bt = std::fmod(t, 0.50);
                    const float kick = (bt < 0.10) ? float(0.35 * std::exp(-bt * 30.0) * std::sin(2.0 * kPi * (55.0 + 95.0 * std::exp(-bt * 45.0)) * bt)) : 0.0f;
                    const float pad  = float(0.14 * std::sin(2.0 * kPi * 330.0 * t) + 0.08 * std::sin(2.0 * kPi * 660.0 * t));
                    inL[i] = kick + pad;
                    inR[i] = kick + 0.85f * pad;
                }
                eng.processStereoBlock(inL.data(), inR.data(), outL.data(), outR.data());
                for (int i = 0; i < 256; ++i) {
                    if (b >= 30) mj = std::max(mj, std::max(std::abs(outL[i] - pL), std::abs(outR[i] - pR)));
                    pL = outL[i]; pR = outR[i];
                }
                if (b >= 300) {
                    const auto tel = eng.readWorkshopTelemetryUi();
                    if (tel.objectCount >= 2) {
                        const float dAz = std::remainder(tel.objects[0].azDeg - tel.objects[1].azDeg, 360.0f);
                        const float midAz = std::remainder(tel.objects[1].azDeg + 0.5f * dAz, 360.0f);
                        const int oct = (static_cast<int>(std::lround(-midAz / 45.0f)) % 8 + 8) % 8;
                        if (tonalLastOct >= 0 && oct == (tonalLastOct + 1) % 8) ++tonalSteps;
                        tonalLastOct = oct;
                    }
                }
            }
            CHECK(tonalSteps >= 4 && mj < 0.06f,
                  "Beat Compass click-free 45-deg step glide on tonal kick+pad: cwSteps=%d (>=4), maxJump=%.4f (<0.06)",
                  tonalSteps, mj);
        }
    }
}

// =============================================================================
// Test 23: Headphone AutoEq Calibrator, Guardrails, Refitter & Clickless Dual-Bank RT Integration
// =============================================================================
static void testAutoEqCalibratorAndClicklessHpCal() {
    std::printf("\n=== Test 23: Headphone AutoEq Calibrator, Red-Team Guardrails & Dual-Bank RT Safety ===\n");

    // Helper: realistic oratory1990 Sennheiser HD 650 ParametricEQ profile
    const char* kHd650Text = R"(
Preamp: -6.1 dB
Filter 1: ON LSC Fc 105 Hz Gain 6.4 dB Q 0.70
Filter 2: ON PK Fc 8800 Hz Gain 5.1 dB Q 1.42
Filter 3: ON PK Fc 118 Hz Gain -3.1 dB Q 0.50
Filter 4: ON PK Fc 37 Hz Gain 0.7 dB Q 3.96
Filter 5: ON PK Fc 3169 Hz Gain -1.7 dB Q 3.89
Filter 6: ON HSC Fc 10000 Hz Gain -2.1 dB Q 0.70
Filter 7: ON PK Fc 1227 Hz Gain -1.2 dB Q 2.53
Filter 8: ON PK Fc 2055 Hz Gain 1.2 dB Q 3.23
Filter 9: ON PK Fc 587 Hz Gain 0.4 dB Q 1.19
Filter 10: ON PK Fc 5332 Hz Gain -1.1 dB Q 5.75
)";
    auto pHd = AutoEqCalibrator::parseUserText(kHd650Text);
    CHECK(pHd.ok && !pHd.isCurveOnly && pHd.raw.bandCount == 10,
          "Parsed authentic oratory1990 HD 650 PEQ (bands=%d)", pHd.raw.bandCount);
    pHd.raw.formFactor = HeadphoneFormFactor::OverEar;
    pHd.raw.targetBassDb = 6.0f;

    // 1. Same-rig HD 650 minus itself -> exact identity (0 bands, maxErr < 0.05 dB)
    {
        AutoEqCalibrateOptions opts{};
        opts.targetMode = AutoEqTargetMode::NaturalBalanced;
        opts.protectSpatialHf = true;
        opts.keepSubBass = true;
        const auto fit = AutoEqCalibrator::calibrate(pHd.raw, &pHd.raw, opts);
        CHECK(fit.isIdentityZero && fit.bandCount == 0 && fit.maxErrorDb < 0.05f,
              "Same-rig HD 650 identity: zero=%d, bands=%d, maxErr=%.3f dB",
              fit.isIdentityZero ? 1 : 0, fit.bandCount, fit.maxErrorDb);
    }

    // 2. Flat planar headphone (+6 dB LSC to match Harman, PLUS +2.5 dB arbitrary midband offset -> DSP C3 check!)
    //    vs rolled-off HD 650 -> keepSubBass=true MUST preserve 30..80 Hz near 0 dB (never cut -6 dB!)
    {
        RawAutoEqProfile hdRolled{};
        hdRolled.formFactor = HeadphoneFormFactor::OverEar;
        hdRolled.targetBassDb = 6.0f;
        // Simulated open-back HD 650 rolled off -5.5 dB at 30 Hz relative to flat:
        //   E_HD650 = LSC(105, +6.0) + LSC(55, +5.5) (needs +11.5 dB total at 30 Hz to hit Harman!)
        hdRolled.bandCount = 2;
        hdRolled.bands[0] = { true, 1, 105.0f, 6.0f, 0.70f };
        hdRolled.bands[1] = { true, 1, 55.0f,  5.5f, 0.70f };

        RawAutoEqProfile flatPlanar{};
        flatPlanar.formFactor = HeadphoneFormFactor::OverEar;
        flatPlanar.targetBassDb = 6.0f;
        // Flat planar: needs only LSC(105, +6.0) + arbitrary vertical offset simulated by wide 1 kHz +2.5 dB shelf
        flatPlanar.bandCount = 2;
        flatPlanar.bands[0] = { true, 1, 105.0f, 6.0f, 0.70f };
        flatPlanar.bands[1] = { true, 0, 1000.0f, 0.0f, 0.70f };

        AutoEqCalibrateOptions optsKeep{};
        optsKeep.keepSubBass = true;
        optsKeep.protectSpatialHf = true;
        const auto fitKeep = AutoEqCalibrator::calibrate(flatPlanar, &hdRolled, optsKeep);
        const double g30Keep = AutoEqCalibrator::evalBankMagDb(fitKeep.bands.data(), fitKeep.bandCount, 1.0f, 30.0, 48000.0);
        const double g60Keep = AutoEqCalibrator::evalBankMagDb(fitKeep.bands.data(), fitKeep.bandCount, 1.0f, 60.0, 48000.0);

        AutoEqCalibrateOptions optsNoKeep = optsKeep;
        optsNoKeep.keepSubBass = false;
        const auto fitNoKeep = AutoEqCalibrator::calibrate(flatPlanar, &hdRolled, optsNoKeep);
        const double g30NoKeep = AutoEqCalibrator::evalBankMagDb(fitNoKeep.bands.data(), fitNoKeep.bandCount, 1.0f, 30.0, 48000.0);

        CHECK(std::abs(g30Keep) < 0.45 && std::abs(g60Keep) < 0.45 && g30NoKeep < -3.5,
              "Flat planar <90 Hz protection: keepON(30Hz=%+.2f, 60Hz=%+.2f dB) vs keepOFF(30Hz=%+.2f dB)",
              g30Keep, g60Keep, g30NoKeep);

        // Boomy closed-back (+8 dB bloat @ 60 Hz => AutoEq gives LSC(105, +6.0) + PK(60, -8.0))
        RawAutoEqProfile boomy = flatPlanar;
        boomy.bandCount = 2;
        boomy.bands[0] = { true, 1, 105.0f, 6.0f, 0.70f };
        boomy.bands[1] = { true, 0, 60.0f, -8.0f, 0.90f };
        const auto fitBoomy = AutoEqCalibrator::calibrate(boomy, &hdRolled, optsKeep);
        const double g60Boomy = AutoEqCalibrator::evalBankMagDb(fitBoomy.bands.data(), fitBoomy.bandCount, 1.0f, 60.0, 48000.0);
        CHECK(g60Boomy < -5.5 && g60Boomy > -9.0,
              "Boomy closed-back (+8 dB @ 60 Hz) cleanly tamed without over-cut: 60Hz=%+.2f dB", g60Boomy);
    }

    // 3. Spatial HF Protection (DSP C2 + H1 regression: midband-shifted headphone MUST stay 0 dB above 7.5 kHz & fc <= 4.5 kHz!)
    {
        RawAutoEqProfile brightShouty{};
        brightShouty.formFactor = HeadphoneFormFactor::OverEar;
        brightShouty.targetBassDb = 6.0f;
        brightShouty.bandCount = 4;
        brightShouty.bands[0] = { true, 1, 105.0f, 6.0f, 0.70f };
        brightShouty.bands[1] = { true, 0, 1200.0f, -3.5f, 0.80f }; // strong negative midband shift!
        brightShouty.bands[2] = { true, 0, 4000.0f, -4.5f, 1.40f }; // dip right next to 4.5 kHz!
        brightShouty.bands[3] = { true, 0, 8000.0f, -7.0f, 2.00f }; // harsh DT990-like 8 kHz sibilance peak!

        AutoEqCalibrateOptions optsProt{};
        optsProt.protectSpatialHf = true;
        const auto fitProt = AutoEqCalibrator::calibrate(brightShouty, &pHd.raw, optsProt);
        bool allFcSafe = true;
        for (int i = 0; i < fitProt.bandCount; ++i) {
            if (fitProt.bands[i].type == 2 || fitProt.bands[i].freqHz > 4500.5f) allFcSafe = false;
        }
        double maxAbsHf = 0.0;
        for (double f : { 8000.0, 10000.0, 14000.0, 18000.0 }) {
            maxAbsHf = std::max(maxAbsHf, std::abs(AutoEqCalibrator::evalBankMagDb(fitProt.bands.data(), fitProt.bandCount, 1.0f, f, 48000.0)));
        }
        CHECK(allFcSafe && maxAbsHf < 0.65 && fitProt.rmsErrorDb < 0.65f,
              "protectSpatialHf=ON keeps all fc<=4.5kHz (ok=%d), 8-18kHz max|g|=%.2f dB, rms=%.2f dB",
              allFcSafe ? 1 : 0, maxAbsHf, fitProt.rmsErrorDb);

        // With protectSpatialHf=OFF, tames harsh 8 kHz sibilance peak while capping HF Q <= 2.05
        AutoEqCalibrateOptions optsFull = optsProt;
        optsFull.protectSpatialHf = false;
        const auto fitFull = AutoEqCalibrator::calibrate(brightShouty, nullptr, optsFull);
        const double g8k = AutoEqCalibrator::evalBankMagDb(fitFull.bands.data(), fitFull.bandCount, 1.0f, 8000.0, 48000.0);
        bool allHfQLow = true;
        for (int i = 0; i < fitFull.bandCount; ++i) {
            if (fitFull.bands[i].freqHz > 5500.0f && fitFull.bands[i].q > 2.05f) allHfQLow = false;
        }
        CHECK(g8k < -3.0 && allHfQLow,
              "protectSpatialHf=OFF tames 8 kHz harshness (8kHz=%+.2f dB) with bounded HF Q (ok=%d)",
              g8k, allHfQLow ? 1 : 0);
    }

    // 4. In-Ear & Earbud protection (never subtract OE HD 650; earbud sub-bass strictly <= +3.5 dB!)
    {
        RawAutoEqProfile earbud{};
        earbud.formFactor = HeadphoneFormFactor::Earbud;
        earbud.targetBassDb = 8.0f;
        earbud.bandCount = 2;
        earbud.bands[0] = { true, 1, 105.0f, 12.0f, 0.70f };
        earbud.bands[1] = { true, 0, 2500.0f, -2.0f, 1.20f };
        AutoEqCalibrateOptions opts{};
        const auto fitEb = AutoEqCalibrator::calibrate(earbud, nullptr, opts);
        const double g35 = AutoEqCalibrator::evalBankMagDb(fitEb.bands.data(), fitEb.bandCount, 1.0f, 35.0, 48000.0);
        CHECK(!fitEb.usedSameRigHd650 && g35 <= 3.6,
              "Unsealed Earbud LF safety cap prevents driver bottoming: 35Hz=%+.2f dB (<=+3.6)", g35);
    }

    // 5. Parser security: BOM, LSQ/HSQ, BW Oct, attached units, GraphicEQ, NaN/Inf rejection & raw-FR block!
    {
        const std::string richText =
            "\xEF\xBB\xBFPreamp: -4.5dB\r\n"
            "Filter 1: on LSQ Fc 105Hz Gain +3.5dB Q 0.70\r\n"
            "Filter 2: ON PK Fc 1.5kHz Gain -2.0dB BW Oct 1.0\r\n"
            "Filter 3: ON HSQ Fc 9000Hz Gain -1.5dB Q 0.70\r\n"
            "Filter 4: ON PK Fc nan Hz Gain inf dB Q -1\r\n";
        const auto pr = AutoEqCalibrator::parseUserText(richText);
        CHECK(pr.ok && !pr.isCurveOnly && pr.raw.bandCount == 3 &&
              pr.raw.bands[0].type == 1 && pr.raw.bands[1].type == 0 && pr.raw.bands[2].type == 2 &&
              std::abs(pr.raw.bands[1].freqHz - 1500.0f) < 1.0f &&
              std::abs(pr.raw.bands[1].q - 1.414f) < 0.02f,
              "Parser handles UTF-8 BOM, LSQ/HSQ, kHz/glued units, BW Oct & rejects NaN/Inf (bands=%d)",
              pr.raw.bandCount);

        const auto geq = AutoEqCalibrator::parseUserText(
            "GraphicEQ: 25 2.0; 63 1.5; 250 0.0; 1000 -1.5; 4000 1.0; 10000 -2.0");
        CHECK(geq.ok && geq.isCurveOnly, "Parser accepts GraphicEQ: format cleanly");

        // Raw SPL curve (85 dB) & uncompensated pinna ear-gain curve (+11.5 dB @ 3 kHz) MUST be rejected!
        std::string rawSpl = "frequency,raw\n";
        std::string rawPinna = "frequency,raw\n";
        for (int i = 0; i < 20; ++i) {
            const double f = 100.0 * std::pow(100.0, i / 19.0);
            rawSpl += std::to_string(f) + "," + std::to_string(88.0 + 2.0 * std::sin(i)) + "\n";
            const double pinna = (f >= 2000.0 && f <= 4000.0) ? 11.5 : 0.0;
            rawPinna += std::to_string(f) + "," + std::to_string(pinna) + "\n";
        }
        const auto rSpl = AutoEqCalibrator::parseUserText(rawSpl);
        const auto rPin = AutoEqCalibrator::parseUserText(rawPinna);
        CHECK(!rSpl.ok && !rPin.ok,
              "Parser safely rejects raw SPL (ok=%d) and uncompensated pinna-gain FR (ok=%d)",
              rSpl.ok ? 1 : 0, rPin.ok ? 1 : 0);

        // EqBank::makeSvf defensive NaN guard
        EqBank eqNan;
        eqNan.prepare(48000.0);
        SpatialParams pNan{};
        pNan.hpCalEqEnabled = true;
        pNan.hpCalPeqCount = 1;
        pNan.hpCalPeq[0] = { true, 0, std::numeric_limits<float>::quiet_NaN(), 6.0f, 1.0f };
        eqNan.updateFromHpCalParams(pNan, true, true);
        std::array<float, 64> bL{}, bR{};
        bL.fill(0.25f); bR.fill(0.25f);
        float* ptrs[2] = { bL.data(), bR.data() };
        eqNan.process(ptrs, 2, 64);
        bool allFin = true;
        for (float v : bL) if (!std::isfinite(v)) allFin = false;
        CHECK(allFin, "EqBank::makeSvf NaN band guard prevents SVF NaN latching");
    }

    // 6. Dual-Bank Clickless hpCalEq_[2] RT safety: 0 RT allocs, zero -51 dB Win+Alt+V hole, zero enable overshoot, bit-exact OFF!
    {
        SpatialEngine eng;
        eng.prepare(48000);
        SpatialParams p{};
        p.spatialEnabled = true;
        p.hpCalEqEnabled = false;
        p.hpCalOnlyWhenSpatialOn = true;
        p.hpCalEqStrength = 0.85f;
        p.hpCalPeqCount = 2;
        p.hpCalPeq[0] = { true, 1, 105.0f, 6.0f, 0.70f };
        p.hpCalPeq[1] = { true, 0, 2000.0f, -3.5f, 1.20f };
        eng.publishParams(p);

        std::array<float, 256> iL{}, iR{}, oL{}, oR{};
        auto fillSine = [&](int blk) {
            for (int i = 0; i < 256; ++i) {
                const float t = static_cast<float>(blk * 256 + i) / 48000.0f;
                const float s = 0.45f * std::sin(2.0f * kPi * 100.0f * t) + 0.25f * std::sin(2.0f * kPi * 1000.0f * t);
                iL[static_cast<size_t>(i)] = s;
                iR[static_cast<size_t>(i)] = s;
            }
        };

        g_rtAllocCount = 0;
        g_forbidRtAlloc = true;
        float maxPeakOnEnable = 0.0f;
        float minRmsOnBypassToggle = 1e9f;
        bool anyNan = false;

        for (int blk = 0; blk < 120; ++blk) {
            fillSine(blk);
            if (blk == 20) {
                // Enable hpCalEq live!
                p.hpCalEqEnabled = true;
                ++p.hpCalProfileEpoch;
                eng.publishParams(p);
            } else if (blk == 45) {
                // Live headphone switch (bank A -> bank B 10 ms crossfade!)
                p.hpCalPeq[0] = { true, 1, 105.0f, -4.5f, 0.70f };
                p.hpCalPeq[1] = { true, 0, 3200.0f, +4.0f, 1.40f };
                ++p.hpCalProfileEpoch;
                eng.publishParams(p);
            } else if (blk == 70) {
                // Win+Alt+V Spatial OFF while hpCalOnlyWhenSpatialOn=true (MUST NOT have -17 dB / -51 dB hole!)
                p.spatialEnabled = false;
                eng.publishParams(p);
            } else if (blk == 95) {
                p.spatialEnabled = true;
                p.hpCalEqEnabled = false;
                eng.publishParams(p);
            }

            eng.processStereoBlock(iL.data(), iR.data(), oL.data(), oR.data());
            double sq = 0.0;
            for (int i = 0; i < 256; ++i) {
                if (!std::isfinite(oL[static_cast<size_t>(i)]) || !std::isfinite(oR[static_cast<size_t>(i)])) anyNan = true;
                if (blk >= 20 && blk < 26) maxPeakOnEnable = std::max(maxPeakOnEnable, std::abs(oL[static_cast<size_t>(i)]));
                sq += double(oL[static_cast<size_t>(i)]) * oL[static_cast<size_t>(i)];
            }
            if (blk >= 70 && blk <= 73) {
                minRmsOnBypassToggle = std::min(minRmsOnBypassToggle, static_cast<float>(std::sqrt(sq / 256.0)));
            }
        }
        g_forbidRtAlloc = false;
        CHECK(g_rtAllocCount == 0 && !anyNan && maxPeakOnEnable <= 0.96f && minRmsOnBypassToggle > 0.10f,
              "Dual-bank hpCalEq RT safety: allocs=%d, nan=%d, enablePeak=%.3f (<=0.96), bypassMinRms=%.3f (>0.10)",
              g_rtAllocCount, anyNan ? 1 : 0, maxPeakOnEnable, minRmsOnBypassToggle);
    }

    // 7. Music-Weighted BS.1770 Equal-Loudness Parity (HD 490 Pro ON vs OFF within +-0.35 dB!)
    //    + Zero-Band Identity Preamp (HD 650 / flat Custom EQ) + No False Feedback Mute on +12 dB User Preamp!
    {
        // Authentic Rtings HD 490 Pro (the exact curve that previously dropped -3 dB!)
        SpatialParams p490{};
        p490.spatialEnabled = false;
        p490.hpCalEqEnabled = true;
        p490.hpCalEqStrength = 0.65f;
        p490.hpCalPeqCount = 7;
        p490.hpCalPeq[0] = { true, 0, 48.15f, -1.71f, 1.55f };
        p490.hpCalPeq[1] = { true, 0, 95.59f, -1.91f, 0.73f };
        p490.hpCalPeq[2] = { true, 0, 249.02f, -1.70f, 0.48f };
        p490.hpCalPeq[3] = { true, 0, 726.85f, +0.83f, 2.50f };
        p490.hpCalPeq[4] = { true, 0, 954.49f, -1.12f, 2.24f };
        p490.hpCalPeq[5] = { true, 0, 1867.5f, +3.10f, 1.63f };
        p490.hpCalPeq[6] = { true, 0, 4382.98f, -3.58f, 2.05f };

        // Synthesize multi-tone music-spectrum test signal weighted by IEC 60268-1 music envelope
        constexpr int kBlocks = 50;
        std::vector<float> sig(kBlocks * 256, 0.0f);
        const float toneFreqs[10] = { 65.f, 120.f, 220.f, 400.f, 680.f, 1100.f, 1800.f, 2900.f, 4600.f, 8000.f };
        const float toneAmps[10]  = { 0.055f, 0.075f, 0.085f, 0.080f, 0.070f, 0.060f, 0.048f, 0.036f, 0.022f, 0.012f };
        for (int i = 0; i < kBlocks * 256; ++i) {
            const float t = static_cast<float>(i) / 48000.0f;
            float s = 0.0f;
            for (int k = 0; k < 10; ++k) s += toneAmps[k] * std::sin(2.0f * kPi * toneFreqs[k] * t + 0.37f * k);
            sig[static_cast<size_t>(i)] = s;
        }

        auto runMusicRmsDb = [&](const SpatialParams& cfg) {
            SpatialEngine e;
            e.prepare(48000);
            e.publishParams(cfg);
            std::array<float, 256> oL{}, oR{};
            double sq = 0.0;
            for (int b = 0; b < kBlocks; ++b) {
                const float* inp = sig.data() + b * 256;
                e.processStereoBlock(inp, inp, oL.data(), oR.data());
                if (b >= 15) {
                    for (int i = 0; i < 256; ++i) sq += double(oL[static_cast<size_t>(i)]) * oL[static_cast<size_t>(i)];
                }
            }
            return 10.0 * std::log10(std::max(sq / ((kBlocks - 15) * 256.0), 1e-18));
        };

        SpatialParams pDry = p490;
        pDry.hpCalEqEnabled = false;
        const double rmsDry = runMusicRmsDb(pDry);
        const double rmsOn  = runMusicRmsDb(p490);
        CHECK(std::abs(rmsOn - rmsDry) < 0.45,
              "HD 490 Pro equal-loudness ON vs OFF: dry=%.2f dB, on=%.2f dB (delta=%+.2f dB, |d|<0.45)",
              rmsDry, rmsOn, rmsOn - rmsDry);

        // Zero-band HD 650 identity + manual hpCalUserPreampDb = -3.0 dB & +3.0 dB
        SpatialParams pId = pDry;
        pId.hpCalEqEnabled = true;
        pId.hpCalPeqCount = 0;
        pId.hpCalUserPreampDb = -3.0f;
        const double rmsIdMinus3 = runMusicRmsDb(pId);
        pId.hpCalUserPreampDb = +3.0f;
        const double rmsIdPlus3 = runMusicRmsDb(pId);
        CHECK(std::abs((rmsIdMinus3 - rmsDry) - (-3.0)) < 0.15 &&
              std::abs((rmsIdPlus3 - rmsDry) - (+3.0)) < 0.15,
              "0-band HD 650 user Preamp: -3dB=%+.2f dB, +3dB=%+.2f dB",
              rmsIdMinus3 - rmsDry, rmsIdPlus3 - rmsDry);

        // Flat Custom EQ + eqUserPreampDb = -4.0 dB
        SpatialParams pCustPre = pDry;
        pCustPre.eqEnabled = true;
        pCustPre.eqUserPreampDb = -4.0f;
        const double rmsCustM4 = runMusicRmsDb(pCustPre);
        CHECK(std::abs((rmsCustM4 - rmsDry) - (-4.0)) < 0.15,
              "Flat Custom EQ user Preamp -4.0 dB: delta=%+.2f dB", rmsCustM4 - rmsDry);

        // +12.0 dB User Preamp on hot commercial pop-level music MUST brickwall cleanly & NEVER trip feedback mute!
        SpatialEngine eHot;
        eHot.prepare(48000);
        SpatialParams pHot = p490;
        pHot.hpCalUserPreampDb = +12.0f;
        eHot.publishParams(pHot);
        std::array<float, 256> hIn{}, hOutL{}, hOutR{};
        float maxOutPk = 0.0f;
        for (int b = 0; b < 50; ++b) {
            for (int i = 0; i < 256; ++i) {
                const float t = static_cast<float>(b * 256 + i) / 48000.0f;
                // -9 dBFS RMS music with -0.2 dBFS occasional snare transient every 40 ms
                const float trans = ((b * 256 + i) % 1920 < 4) ? 0.975f : 0.35f;
                hIn[static_cast<size_t>(i)] = trans * std::sin(2.0f * kPi * 440.0f * t);
            }
            eHot.processStereoBlock(hIn.data(), hIn.data(), hOutL.data(), hOutR.data());
            for (float v : hOutL) maxOutPk = std::max(maxOutPk, std::abs(v));
        }
        CHECK(eHot.meters().feedbackTripped.load() == 0 && maxOutPk <= 0.896f && maxOutPk > 0.50f,
              "+12 dB user Preamp on hot music: feedbackTripped=%d (==0), peak=%.3f (<=0.896, alive!)",
              eHot.meters().feedbackTripped.load(), maxOutPk);
    }
}

static void testUnifiedProQAndThreeTargetSystem() {
    std::printf("\n=== Test 24: Unified Pro-Q Zero-Click SVF, HomeTheater 8ch EQ & 3-Target System ===\n");

    // 1. 3-Target System: HD 650 Reference (0) vs Harman (1) vs Flat Diffuse Field (2)
    {
        RawAutoEqProfile hd650{};
        hd650.formFactor = HeadphoneFormFactor::OverEar;
        hd650.targetBassDb = 6.0f;
        hd650.bandCount = 2;
        hd650.bands[0] = { true, 1, 105.0f, +6.2f, 0.70f };
        hd650.bands[1] = { true, 0, 1200.0f, -1.5f, 1.20f };

        AutoEqCalibrateOptions o0{}; o0.targetMode = AutoEqTargetMode::Hd650Reference;   o0.protectSpatialHf = true; o0.keepSubBass = true;
        AutoEqCalibrateOptions o1{}; o1.targetMode = AutoEqTargetMode::Harman;           o1.protectSpatialHf = true; o1.keepSubBass = true;
        AutoEqCalibrateOptions o2{}; o2.targetMode = AutoEqTargetMode::FlatDiffuseField; o2.protectSpatialHf = true; o2.keepSubBass = true;

        const auto fitM0 = AutoEqCalibrator::calibrate(hd650, &hd650, o0);
        const auto fitM1 = AutoEqCalibrator::calibrate(hd650, &hd650, o1);
        const auto fitM2 = AutoEqCalibrator::calibrate(hd650, &hd650, o2);

        auto evalBandsDb = [](const AutoEqFitResult& fit, float f) {
            return static_cast<float>(AutoEqCalibrator::evalBankMagDb(fit.bands.data(), fit.bandCount, 1.0f, f, 48000.0));
        };
        const float g0_35 = evalBandsDb(fitM0, 35.0f);
        const float g1_35 = evalBandsDb(fitM1, 35.0f);
        const float g2_35 = evalBandsDb(fitM2, 35.0f);
        CHECK(fitM0.usedSameRigHd650 && fitM0.bandCount == 0 && std::abs(g0_35) < 0.05f &&
              g1_35 > 4.0f && (g1_35 - g2_35) > 4.5f,
              "3-Target HD 650: M0(HD650)=%+.2fdB (bands=%d), M1(Harman)=%+.2fdB, M2(FlatDF)=%+.2fdB",
              g0_35, fitM0.bandCount, g1_35, g2_35);

        // IEM with targetBassDb=8.0 (e.g. Etymotic ER2SE): Mode 2 must peel full 8.0 dB (NOT clamped at 6.0!)
        RawAutoEqProfile er2se{};
        er2se.formFactor = HeadphoneFormFactor::InEar;
        er2se.targetBassDb = 8.0f;
        er2se.bandCount = 1;
        er2se.bands[0] = { true, 1, 105.0f, +8.0f, 0.70f };
        const auto fitErM1 = AutoEqCalibrator::calibrate(er2se, nullptr, o1);
        const auto fitErM2 = AutoEqCalibrator::calibrate(er2se, nullptr, o2);
        const float er1_40 = evalBandsDb(fitErM1, 40.0f);
        const float er2_40 = evalBandsDb(fitErM2, 40.0f);
        CHECK(er1_40 > 6.5f && std::abs(er2_40) < 1.2f,
              "IEM targetBassDb=8.0 full peel in FlatDF: Harman@40Hz=%+.2fdB, FlatDF@40Hz=%+.2fdB (|g|<1.2)",
              er1_40, er2_40);

        // Earbud Mode 2 LF positive cap <= +3.5 dB
        RawAutoEqProfile earbud{};
        earbud.formFactor = HeadphoneFormFactor::Earbud;
        earbud.targetBassDb = 4.0f;
        earbud.bandCount = 1;
        earbud.bands[0] = { true, 1, 105.0f, +12.0f, 0.70f };
        const auto fitEbM2 = AutoEqCalibrator::calibrate(earbud, nullptr, o2);
        const float eb2_35 = evalBandsDb(fitEbM2, 35.0f);
        CHECK(eb2_35 <= 3.6f,
              "Earbud FlatDF LF positive safety cap respected: 35Hz=%+.2fdB (<=+3.6)", eb2_35);
    }

    // 2. Home Theater 7.1 hpCalBypassInHomeTheater (true=bit-exact bypass, false=all 8ch EQ'd) + non-deadlock
    {
        auto runHt71 = [](bool eqOn, bool bypassHt) {
            SpatialEngine eng;
            eng.prepare(48000);
            SpatialParams p{};
            p.outputTarget = OutputTarget::HomeTheater71;
            p.spatialEnabled = false;
            p.hpCalEqEnabled = eqOn;
            p.hpCalBypassInHomeTheater = bypassHt;
            p.hpCalOnlyWhenSpatialOn = true; // Must NOT block unbound manual EQ!
            p.hpCalEqStrength = 1.0f;
            p.hpCalPeqCount = 1;
            p.hpCalPeq[0] = { true, 0, 1000.0f, +6.0f, 1.0f };
            eng.publishParams(p);

            std::array<std::array<float, 256>, 8> in{}, out{};
            const float* inPtrs[8]{};
            float* outPtrs[8]{};
            for (int c = 0; c < 8; ++c) { inPtrs[c] = in[c].data(); outPtrs[c] = out[c].data(); }
            double sqCh0 = 0.0, sqCh6 = 0.0;
            std::vector<float> snap0(256), snap6(256);
            g_rtAllocCount = 0;
            g_forbidRtAlloc = true;
            for (int b = 0; b < 30; ++b) {
                for (int i = 0; i < 256; ++i) {
                    const float s = 0.15f * std::sin(2.0f * kPi * 1000.0f * float(b * 256 + i) / 48000.0f);
                    for (int c = 0; c < 8; ++c) in[c][static_cast<size_t>(i)] = s;
                }
                eng.processBlock(inPtrs, 8, outPtrs, 8);
                if (b >= 15) {
                    for (int i = 0; i < 256; ++i) {
                        sqCh0 += double(out[0][static_cast<size_t>(i)]) * out[0][static_cast<size_t>(i)];
                        sqCh6 += double(out[6][static_cast<size_t>(i)]) * out[6][static_cast<size_t>(i)];
                    }
                }
                if (b == 29) {
                    std::copy(out[0].begin(), out[0].end(), snap0.begin());
                    std::copy(out[6].begin(), out[6].end(), snap6.begin());
                }
            }
            g_forbidRtAlloc = false;
            struct HtRes { double rms0Db; double rms6Db; std::vector<float> s0; std::vector<float> s6; int allocs; };
            return HtRes{
                10.0 * std::log10(std::max(sqCh0 / (15.0 * 256.0), 1e-18)),
                10.0 * std::log10(std::max(sqCh6 / (15.0 * 256.0), 1e-18)),
                std::move(snap0), std::move(snap6), g_rtAllocCount
            };
        };

        const auto dry   = runHt71(false, true);
        const auto hpByp = runHt71(true,  true);
        const auto manOn = runHt71(true,  false);
        double maxDiff = 0.0;
        for (int i = 0; i < 256; ++i) {
            maxDiff = std::max(maxDiff, std::abs(double(dry.s0[i]) - double(hpByp.s0[i])));
            maxDiff = std::max(maxDiff, std::abs(double(dry.s6[i]) - double(hpByp.s6[i])));
        }
        CHECK(maxDiff == 0.0 && hpByp.allocs == 0 && manOn.allocs == 0 &&
              (manOn.rms0Db - dry.rms0Db) > 2.5 && (manOn.rms6Db - dry.rms6Db) > 2.5,
              "HomeTheater 7.1 unified EQ: hpBypass maxDiff=%.3e, manual8ch dFL=%+.2fdB dSL=%+.2fdB, allocs=%d/%d",
              maxDiff, manOn.rms0Db - dry.rms0Db, manOn.rms6Db - dry.rms6Db, hpByp.allocs, manOn.allocs);
    }

    // 3. Live Pro-Q SVF Drag & Topology Stress Test: rapid freq sweep, 0 dB crossing, band toggle, epoch overlap & -24 dB guard
    {
        SpatialEngine eng;
        eng.prepare(48000);
        SpatialParams p{};
        p.spatialEnabled = false;
        p.hpCalEqEnabled = true;
        p.hpCalBypassInHomeTheater = false;
        p.hpCalEqStrength = 1.0f;
        p.hpCalPeqCount = 5;
        p.hpCalPeq[0] = { true, 0,   64.0f,  0.0f, 1.41f };
        p.hpCalPeq[1] = { true, 0,  250.0f,  0.0f, 1.41f };
        p.hpCalPeq[2] = { true, 0,  440.0f, +6.0f, 1.50f }; // Active resonant band that must NEVER be wiped!
        p.hpCalPeq[3] = { true, 0, 1000.0f, +5.0f, 2.00f }; // Swept band
        p.hpCalPeq[4] = { true, 0, 4000.0f,  0.0f, 1.41f };
        eng.publishParams(p);

        std::array<float, 256> iL{}, iR{}, oL{}, oR{};
        auto runBlk = [&](int blk) {
            for (int i = 0; i < 256; ++i) {
                const float t = static_cast<float>(blk * 256 + i) / 48000.0f;
                const float s = 0.22f * std::sin(2.0f * kPi * 440.0f * t);
                iL[static_cast<size_t>(i)] = s;
                iR[static_cast<size_t>(i)] = s;
            }
            eng.processStereoBlock(iL.data(), iR.data(), oL.data(), oR.data());
        };

        // Warmup 10 blocks
        for (int b = 0; b < 10; ++b) runBlk(b);

        g_rtAllocCount = 0;
        g_forbidRtAlloc = true;
        float prevSample = oL[255];
        float maxSweepDelta = 0.0f;
        float maxTopoDelta  = 0.0f;
        float maxPeakAll    = 0.0f;
        bool anyNan = false;

        // Phase A (blocks 10..39): Rapid 100 Hz -> 12 kHz log frequency drag on Band 3
        for (int b = 10; b < 40; ++b) {
            const float u = static_cast<float>(b - 10) / 29.0f;
            p.hpCalPeq[3].freqHz = 100.0f * std::pow(120.0f, u);
            eng.publishParams(p);
            runBlk(b);
            for (float v : oL) {
                if (!std::isfinite(v)) anyNan = true;
                maxSweepDelta = std::max(maxSweepDelta, std::abs(v - prevSample));
                maxPeakAll = std::max(maxPeakAll, std::abs(v));
                prevSample = v;
            }
        }

        // Phase B (blocks 40..49): Smooth gain crossing through 0.00 dB (+0.4 -> -0.4 dB)
        for (int b = 40; b < 50; ++b) {
            p.hpCalPeq[3].gainDb = 0.4f - 0.09f * float(b - 40);
            eng.publishParams(p);
            runBlk(b);
            for (float v : oL) {
                if (!std::isfinite(v)) anyNan = true;
                maxSweepDelta = std::max(maxSweepDelta, std::abs(v - prevSample));
                maxPeakAll = std::max(maxPeakAll, std::abs(v));
                prevSample = v;
            }
        }

        // Phase C (blocks 50..59): Disable/re-enable Band 0 (slot compaction regression!) while Band 2 holds +6 dB @ 440 Hz
        for (int b = 50; b < 60; ++b) {
            p.hpCalPeq[0].enabled = ((b & 1) == 0);
            eng.publishParams(p);
            runBlk(b);
            for (float v : oL) {
                if (!std::isfinite(v)) anyNan = true;
                maxTopoDelta = std::max(maxTopoDelta, std::abs(v - prevSample));
                maxPeakAll = std::max(maxPeakAll, std::abs(v));
                prevSample = v;
            }
        }

        // Phase D (blocks 60..69): Rapid overlapping hpCalProfileEpoch bumps every block!
        for (int b = 60; b < 70; ++b) {
            p.hpCalPeq[1].gainDb = (b & 1) ? +3.0f : -3.0f;
            ++p.hpCalProfileEpoch;
            eng.publishParams(p);
            runBlk(b);
            for (float v : oL) {
                if (!std::isfinite(v)) anyNan = true;
                maxPeakAll = std::max(maxPeakAll, std::abs(v));
                prevSample = v;
            }
        }
        g_forbidRtAlloc = false;
        const int rtAllocs = g_rtAllocCount;
        CHECK(rtAllocs == 0 && !anyNan && maxSweepDelta < 0.12f && maxTopoDelta < 0.08f && maxPeakAll <= 0.96f,
              "Live Pro-Q SVF drag & topology stress: sweepDelta=%.4f (<0.12), topoDelta=%.4f (<0.08), peak=%.3f, nan=%d, allocs=%d",
              maxSweepDelta, maxTopoDelta, maxPeakAll, anyNan ? 1 : 0, rtAllocs);

        // Stacked 3x +9 dB Pro-Q peaks at 1 kHz: widened -24 dB headroom guard catches full +27 dB stack!
        SpatialParams pStack{};
        pStack.hpCalEqEnabled = true;
        pStack.hpCalEqStrength = 1.0f;
        pStack.hpCalPeqCount = 3;
        pStack.hpCalPeq[0] = { true, 0, 1000.0f, +9.0f, 1.5f };
        pStack.hpCalPeq[1] = { true, 0, 1000.0f, +9.0f, 1.5f };
        pStack.hpCalPeq[2] = { true, 0, 1000.0f, +9.0f, 1.5f };
        EqBank eqStack;
        eqStack.prepare(48000.0);
        eqStack.updateFromHpCalParams(pStack, true, true);
        CHECK(eqStack.lastTotalPreampDb() < -18.0f && eqStack.lastTotalPreampDb() >= -24.01f,
              "Stacked 3x +9dB Pro-Q boosts guarded by widened -24dB ceiling: autoPre=%.2fdB",
              eqStack.lastTotalPreampDb());
    }
}

static void testEqOptimizationBitParityAndPerf() {
    std::printf("\n=== Test 25: EqBank 0-ULP Bit-Parity, Edge Cases & Performance Benchmark ===\n");

    // Independent scalar reference matching the exact original EqBank double-precision TPT SVF math
    struct RefSvf {
        bool active = false;
        double a1 = 0.0, a2 = 0.0, a3 = 0.0;
        double m0 = 1.0, m1 = 0.0, m2 = 0.0;
        double ic1[8] = {}, ic2[8] = {};
    };
    auto buildRefSections = [](const SpatialParams& p, double fs, RefSvf out[16], float& outGain) {
        constexpr double kPiD = 3.14159265358979323846;
        const int n = std::clamp(p.hpCalPeqCount, 0, kMaxCustomPeqBands);
        const float str = std::isfinite(p.hpCalEqStrength) ? std::clamp(p.hpCalEqStrength, 0.0f, 1.0f) : 1.0f;
        for (int i = 0; i < 16; ++i) {
            out[i] = RefSvf{};
            if (i >= n || !p.hpCalPeq[i].enabled) continue;
            const auto& b = p.hpCalPeq[i];
            const float gIn = b.gainDb * str;
            if (!std::isfinite(b.freqHz) || !std::isfinite(gIn) || !std::isfinite(b.q) || b.freqHz <= 0.0f || b.q <= 0.0f) continue;
            const float fc = std::clamp(b.freqHz, 15.0f, static_cast<float>(fs * 0.45));
            const float gdb = std::clamp(gIn, -18.0f, 18.0f);
            const float q = std::clamp(b.q, 0.25f, 16.0f);
            if (std::abs(gdb) < 0.02f) continue;
            const double A = std::pow(10.0, static_cast<double>(gdb) / 40.0);
            const double gBase = std::tan(kPiD * static_cast<double>(fc) / fs);
            double g = gBase, k = 1.0, m0 = 1.0, m1 = 0.0, m2 = 0.0;
            if (b.type == 0) {
                k = 1.0 / (static_cast<double>(q) * A);
                m1 = k * (A * A - 1.0);
            } else if (b.type == 1) {
                g = gBase / std::sqrt(A);
                k = 1.0 / static_cast<double>(q);
                m1 = k * (A - 1.0);
                m2 = A * A - 1.0;
            } else {
                g = gBase * std::sqrt(A);
                k = 1.0 / static_cast<double>(q);
                m0 = A * A;
                m1 = k * (1.0 - A) * A;
                m2 = 1.0 - A * A;
            }
            out[i].active = true;
            out[i].a1 = 1.0 / (1.0 + g * (g + k));
            out[i].a2 = g * out[i].a1;
            out[i].a3 = g * out[i].a2;
            out[i].m0 = m0; out[i].m1 = m1; out[i].m2 = m2;
        }
        float autoL = 0.0f, totP = 0.0f;
        EqBank::computeHpCalPreampBreakdown(p, fs, autoL, totP);
        outGain = std::pow(10.0f, totP / 20.0f);
    };

    auto runRefScalar = [](RefSvf secs[16], float* const* bufs, int nCh, int nSamp,
                           float& smoothPre, float targetPre, float preAlpha) {
        for (int i = 0; i < nSamp; ++i) {
            smoothPre += preAlpha * (targetPre - smoothPre);
            for (int ch = 0; ch < nCh; ++ch) {
                double v0 = static_cast<double>(bufs[ch][i]) * static_cast<double>(smoothPre);
                for (int s = 0; s < 16; ++s) {
                    auto& c = secs[s];
                    if (!c.active) continue;
                    const double v3 = v0 - c.ic2[ch];
                    const double v1 = c.a1 * c.ic1[ch] + c.a2 * v3;
                    const double v2 = c.ic2[ch] + c.a2 * c.ic1[ch] + c.a3 * v3;
                    c.ic1[ch] = 2.0 * v1 - c.ic1[ch];
                    c.ic2[ch] = 2.0 * v2 - c.ic2[ch];
                    v0 = c.m0 * v0 + c.m1 * v1 + c.m2 * v2;
                }
                bufs[ch][i] = static_cast<float>(v0);
            }
        }
    };

    // Build rich 16-band mixed PK / LSC / HSC profile with disabled holes & high-Q
    SpatialParams p16{};
    p16.hpCalEqEnabled = true;
    p16.hpCalEqStrength = 1.0f;
    p16.hpCalUserPreampDb = -1.5f;
    p16.hpCalPeqCount = 16;
    const PeqBandSpec specs[16] = {
        { false, 0,   28.0f,  +4.0f, 1.00f }, // disabled hole
        { true,  1,   85.0f,  +3.8f, 0.71f }, // LSC
        { true,  0,  140.0f,  -2.6f, 1.85f },
        { false, 0,  260.0f,  +1.5f, 1.20f }, // disabled hole
        { true,  0,  380.0f,  +2.2f, 2.40f },
        { true,  0,  720.0f,  -1.9f, 1.35f },
        { true,  0, 1250.0f,  +3.1f, 3.20f },
        { false, 0, 1800.0f,  -4.0f, 2.00f }, // disabled hole
        { true,  0, 2400.0f,  -2.8f, 2.10f },
        { true,  0, 3500.0f,  +4.2f, 4.50f },
        { true,  0, 5200.0f,  -3.5f, 5.10f },
        { false, 0, 6500.0f,  +2.0f, 3.00f }, // disabled hole
        { true,  0, 7400.0f,  +5.5f, 6.20f }, // high-Q >5kHz
        { true,  0, 9800.0f,  -4.1f, 3.80f },
        { true,  2, 11500.0f, +2.7f, 0.72f }, // HSC
        { true,  0, 14500.0f, -2.0f, 2.50f },
    };
    for (int i = 0; i < 16; ++i) p16.hpCalPeq[i] = specs[i];

    // 1. Steady-state + !preampSettled_ ramp across 1ch, 2ch, 6ch, 8ch and numSamples = 64, 256, 1024
    const int chConfigs[4] = { 1, 2, 6, 8 };
    const int blkSizes[3]  = { 64, 256, 1024 };
    double maxParityDiff = 0.0;
    for (int nCh : chConfigs) {
        for (int nSamp : blkSizes) {
            EqBank eq;
            eq.prepare(48000.0);
            eq.updateFromHpCalParams(p16, true, true);

            RefSvf refSecs[16];
            float refGain = 1.0f;
            buildRefSections(p16, 48000.0, refSecs, refGain);
            float refSmoothPre = refGain;
            const float preAlpha = 1.0f - std::exp(-1.0f / static_cast<float>(48000.0 * 0.010));

            std::mt19937 rng(static_cast<uint32_t>(nCh * 10000 + nSamp));
            std::uniform_real_distribution<float> dist(-0.45f, 0.45f);

            std::array<std::vector<float>, 8> bufA, bufB;
            float* ptrA[8]{};
            float* ptrB[8]{};
            for (int c = 0; c < nCh; ++c) {
                bufA[c].resize(static_cast<size_t>(nSamp));
                bufB[c].resize(static_cast<size_t>(nSamp));
                ptrA[c] = bufA[c].data();
                ptrB[c] = bufB[c].data();
            }

            for (int blk = 0; blk < 12; ++blk) {
                // Block 5: shift ONLY user preamp -> exercises !preampSettled_ while allSettled_ == true!
                if (blk == 5) {
                    SpatialParams pShift = p16;
                    pShift.hpCalUserPreampDb = +2.25f;
                    eq.updateFromHpCalParams(pShift, true, false);
                    float aL = 0.0f, tP = 0.0f;
                    EqBank::computeHpCalPreampBreakdown(pShift, 48000.0, aL, tP);
                    refGain = std::pow(10.0f, tP / 20.0f);
                }
                for (int c = 0; c < nCh; ++c) {
                    for (int i = 0; i < nSamp; ++i) {
                        const float v = (blk == 0 && i == 0) ? (0.8f / float(c + 1))
                                      : ((blk >= 10) ? 0.0f : dist(rng));
                        bufA[c][i] = v;
                        bufB[c][i] = v;
                    }
                }
                eq.process(ptrA, nCh, nSamp);
                runRefScalar(refSecs, ptrB, nCh, nSamp, refSmoothPre, refGain, preAlpha);
                for (int c = 0; c < nCh; ++c) {
                    for (int i = 0; i < nSamp; ++i) {
                        maxParityDiff = std::max(maxParityDiff, std::abs(double(bufA[c][i]) - double(bufB[c][i])));
                    }
                }
            }
        }
    }
    CHECK(maxParityDiff == 0.0,
          "EqBank SSE2/chunked 0-ULP parity across 1/2/6/8ch x 64/256/1024 + preamp ramp: maxDiff=%.3e",
          maxParityDiff);

    // 2. Aliased pointers (chBufs[0] == chBufs[1]) MUST remain bit-exact with scalar reference!
    {
        EqBank eqAlias;
        eqAlias.prepare(48000.0);
        eqAlias.updateFromHpCalParams(p16, true, true);
        RefSvf refSecs[16];
        float refGain = 1.0f;
        buildRefSections(p16, 48000.0, refSecs, refGain);
        float refSmooth = refGain;
        const float preAlpha = 1.0f - std::exp(-1.0f / static_cast<float>(48000.0 * 0.010));

        std::vector<float> a(256), b(256);
        for (int i = 0; i < 256; ++i) a[i] = b[i] = 0.2f * std::sin(2.0f * kPi * 330.0f * i / 48000.0f);
        float* pa[2] = { a.data(), a.data() };
        float* pb[2] = { b.data(), b.data() };
        eqAlias.process(pa, 2, 256);
        runRefScalar(refSecs, pb, 2, 256, refSmooth, refGain, preAlpha);
        double aliasDiff = 0.0;
        for (int i = 0; i < 256; ++i) aliasDiff = std::max(aliasDiff, std::abs(double(a[i]) - double(b[i])));
        CHECK(aliasDiff == 0.0, "EqBank aliased chBufs[0]==chBufs[1] bit-exact parity: maxDiff=%.3e", aliasDiff);
    }

    // 3. Band retirement (!allSettled_ -> fade to unity -> allSettled_) + hash-hit snapPreamp=true!
    {
        EqBank eqFade;
        eqFade.prepare(48000.0);
        eqFade.updateFromHpCalParams(p16, true, true);
        std::array<float, 256> l{}, r{};
        float* ptrs[2] = { l.data(), r.data() };

        // Disable band 2 live -> fades to unity over ~8 ms then retires cleanly
        SpatialParams pRetire = p16;
        pRetire.hpCalPeq[2].enabled = false;
        eqFade.updateFromHpCalParams(pRetire, true, false);
        bool finiteOk = true;
        for (int blk = 0; blk < 25; ++blk) {
            for (int i = 0; i < 256; ++i) {
                l[i] = 0.25f * std::sin(2.0f * kPi * 140.0f * (blk * 256 + i) / 48000.0f);
                r[i] = 0.25f * std::cos(2.0f * kPi * 140.0f * (blk * 256 + i) / 48000.0f);
            }
            eqFade.process(ptrs, 2, 256);
            for (int i = 0; i < 256; ++i) {
                if (!std::isfinite(l[i]) || !std::isfinite(r[i])) finiteOk = false;
            }
        }
        // Hash-hit snapPreamp=true immediately after toggling another band
        SpatialParams pSnap = pRetire;
        pSnap.hpCalPeq[4].enabled = false;
        eqFade.updateFromHpCalParams(pSnap, true, false); // starts fade
        eqFade.updateFromHpCalParams(pSnap, true, true);  // hash-hit with snapPreamp=true!
        for (int i = 0; i < 256; ++i) { l[i] = 0.2f; r[i] = -0.2f; }
        eqFade.process(ptrs, 2, 256);
        for (int i = 0; i < 256; ++i) {
            if (!std::isfinite(l[i]) || !std::isfinite(r[i])) finiteOk = false;
        }
        // Compare steady-state magnitude after retirement against fresh snapped EqBank
        EqBank eqFresh;
        eqFresh.prepare(48000.0);
        eqFresh.updateFromHpCalParams(pSnap, true, true);
        const float mFade = eqFade.evalMagnitudeDb(140.0f);
        const float mFresh = eqFresh.evalMagnitudeDb(140.0f);
        CHECK(finiteOk && std::abs(mFade - mFresh) < 1e-5f,
              "EqBank unity-fade retirement + hash-hit snapPreamp: finite=%d, magDiff=%.2e",
              finiteOk ? 1 : 0, std::abs(mFade - mFresh));
    }

    // 4. computeHpCalPreampBreakdown exact parity across sample rates & edge cases
    {
        const double rates[5] = { 44100.0, 48000.0, 96000.0, 192000.0, 44101.0 };
        double maxPreDiff = 0.0;
        for (double fs : rates) {
            auto checkCase = [&](const SpatialParams& pc) {
                EqBank ref;
                ref.prepare(fs);
                const bool hasAny = (pc.hpCalPeqCount > 0) || (std::abs(pc.hpCalUserPreampDb) > 0.01f);
                ref.updateFromHpCalParams(pc, hasAny, true);
                float aL = 0.0f, tP = 0.0f;
                EqBank::computeHpCalPreampBreakdown(pc, fs, aL, tP);
                maxPreDiff = std::max(maxPreDiff, std::abs(double(aL) - double(ref.lastAutoBasePreampDb())));
                maxPreDiff = std::max(maxPreDiff, std::abs(double(tP) - double(ref.lastTotalPreampDb())));
            };
            checkCase(p16);

            // 0-band deadzone (<=0.01 dB vs >0.01 dB)
            SpatialParams pZero{};
            pZero.hpCalPeqCount = 0;
            pZero.hpCalUserPreampDb = 0.005f;
            checkCase(pZero);
            pZero.hpCalUserPreampDb = -2.5f;
            checkCase(pZero);

            // n>0 flat bands + tiny user preamp 0.005f (must NOT be zeroed!)
            SpatialParams pFlatTiny{};
            pFlatTiny.hpCalPeqCount = 1;
            pFlatTiny.hpCalPeq[0] = { true, 0, 1000.0f, 0.0f, 1.41f };
            pFlatTiny.hpCalUserPreampDb = 0.005f;
            checkCase(pFlatTiny);

            // NaN strength / invalid band domain (freqHz<=0, q<=0) + high-Q peak guard
            SpatialParams pEdge{};
            pEdge.hpCalPeqCount = 3;
            pEdge.hpCalEqStrength = std::numeric_limits<float>::quiet_NaN();
            pEdge.hpCalUserPreampDb = std::numeric_limits<float>::quiet_NaN();
            pEdge.hpCalPeq[0] = { true, 0, -50.0f, +6.0f, 1.0f };
            pEdge.hpCalPeq[1] = { true, 0, 500.0f, +6.0f, 0.0f };
            pEdge.hpCalPeq[2] = { true, 0, 7000.0f, +6.0f, 6.0f };
            checkCase(pEdge);
        }
        // NaN sampleRate guard
        float aNan = -99.0f, tNan = -99.0f;
        EqBank::computeHpCalPreampBreakdown(p16, std::numeric_limits<double>::quiet_NaN(), aNan, tNan);
        CHECK(maxPreDiff == 0.0 && std::isfinite(aNan) && std::isfinite(tNan),
              "computeHpCalPreampBreakdown 0-ULP parity (44.1..192kHz + edge/NaN): maxDiff=%.3e", maxPreDiff);
    }

    // 4b. evalBankMagDbBatch & evalBankMagDbOnLogGrid mathematical parity vs scalar evalBankMagDb
    {
        constexpr double kLogMin = 1.3010299956639813;
        constexpr double kLogMax = 4.3010299956639813;
        std::array<double, 220> f220{};
        for (int i = 0; i < 220; ++i) {
            f220[static_cast<size_t>(i)] = std::pow(10.0, kLogMin + (static_cast<double>(i) / 219.0) * (kLogMax - kLogMin));
        }
        std::array<double, 220> outBatch{}, outGrid{};
        double maxBatchErr = 0.0;
        for (double fs : { 44100.0, 48000.0, 96000.0, 44101.0 }) {
            for (float str : { 0.65f, 1.0f }) {
                AutoEqCalibrator::evalBankMagDbBatch(p16.hpCalPeq, 16, str, f220.data(), 220, fs, outBatch.data());
                AutoEqCalibrator::evalBankMagDbOnLogGrid(p16.hpCalPeq, 16, str, 220, fs, outGrid.data());
                for (int i = 0; i < 220; ++i) {
                    const double ref = AutoEqCalibrator::evalBankMagDb(p16.hpCalPeq, 16, str, f220[static_cast<size_t>(i)], fs);
                    maxBatchErr = std::max(maxBatchErr, std::abs(outBatch[static_cast<size_t>(i)] - ref));
                    maxBatchErr = std::max(maxBatchErr, std::abs(outGrid[static_cast<size_t>(i)] - ref));
                }
            }
        }
        // Edge cases: scale-before-clamp (gainDb=24 * 0.5 = 12), empty count=0 zero-fill, NaN freq
        PeqBandSpec edgeBand{ true, 0, 1000.0f, 24.0f, 1.5f };
        double fEdge[2] = { 1000.0, std::numeric_limits<double>::quiet_NaN() };
        double oEdge[2] = { 99.0, 99.0 };
        AutoEqCalibrator::evalBankMagDbBatch(&edgeBand, 1, 0.5f, fEdge, 2, 48000.0, oEdge);
        const double refEdge = AutoEqCalibrator::evalBankMagDb(&edgeBand, 1, 0.5f, 1000.0, 48000.0);
        maxBatchErr = std::max(maxBatchErr, std::abs(oEdge[0] - refEdge));
        double oZero[2] = { 7.0, 7.0 };
        AutoEqCalibrator::evalBankMagDbOnLogGrid(nullptr, 0, 1.0f, 2, 48000.0, oZero);
        CHECK(maxBatchErr < 1e-11 && oEdge[1] == 0.0 && oZero[0] == 0.0 && oZero[1] == 0.0,
              "AutoEqCalibrator batch/logGrid exact parity (44.1..96kHz + edge/NaN): maxErr=%.3e dB", maxBatchErr);
    }

    // 5. Microbenchmarks (prints exact DSP + UI EQ timings for Before/After comparison!)
    {
        SpatialEngine::enableAudioThreadFtzDaz();
        EqBank eqBench2, eqBench8;
        eqBench2.prepare(48000.0);
        eqBench8.prepare(48000.0);
        // Enable all 16 bands for worst-case full-load timing
        SpatialParams pFull = p16;
        for (int i = 0; i < 16; ++i) pFull.hpCalPeq[i].enabled = true;
        eqBench2.updateFromHpCalParams(pFull, true, true);
        eqBench8.updateFromHpCalParams(pFull, true, true);

        std::array<std::array<float, 256>, 8> bufs{};
        float* ptrs[8]{};
        for (int c = 0; c < 8; ++c) {
            ptrs[c] = bufs[c].data();
            for (int i = 0; i < 256; ++i) bufs[c][i] = 0.2f * std::sin(0.05f * (i + c * 13));
        }

        constexpr int kBlocks = 20000; // ~106.7 seconds of audio!
        auto t0 = std::chrono::high_resolution_clock::now();
        for (int b = 0; b < kBlocks; ++b) eqBench2.process(ptrs, 2, 256);
        auto t1 = std::chrono::high_resolution_clock::now();
        for (int b = 0; b < kBlocks; ++b) eqBench8.process(ptrs, 8, 256);
        auto t2 = std::chrono::high_resolution_clock::now();

        const double ns2ch = std::chrono::duration<double, std::nano>(t1 - t0).count() / kBlocks;
        const double ns8ch = std::chrono::duration<double, std::nano>(t2 - t1).count() / kBlocks;
        // 256 samples @ 48 kHz = 5,333,333 ns budget
        const double pct2ch = (ns2ch / 5333333.33) * 100.0;
        const double pct8ch = (ns8ch / 5333333.33) * 100.0;

        // UI curve eval (220 pts x 16 bands: scalar vs optimized logGrid) & preamp breakdown benchmark
        constexpr double kLogMin = 1.3010299956639813;
        constexpr double kLogMax = 4.3010299956639813;
        std::array<double, 220> uiFreqs{}, uiOut{};
        for (int i = 0; i < 220; ++i) {
            const double t = static_cast<double>(i) / 219.0;
            uiFreqs[static_cast<size_t>(i)] = std::pow(10.0, kLogMin + t * (kLogMax - kLogMin));
        }
        volatile double sink = 0.0;
        constexpr int kUiFrames = 300;
        auto u0 = std::chrono::high_resolution_clock::now();
        for (int f = 0; f < kUiFrames; ++f) {
            double acc = 0.0;
            for (int i = 0; i < 220; ++i) {
                acc += AutoEqCalibrator::evalBankMagDb(pFull.hpCalPeq, 16, 1.0f, uiFreqs[static_cast<size_t>(i)], 48000.0);
            }
            sink = acc;
        }
        auto u1 = std::chrono::high_resolution_clock::now();
        for (int f = 0; f < kUiFrames; ++f) {
            AutoEqCalibrator::evalBankMagDbOnLogGrid(pFull.hpCalPeq, 16, 1.0f, 220, 48000.0, uiOut.data());
            sink = uiOut[100];
        }
        auto u2 = std::chrono::high_resolution_clock::now();
        for (int f = 0; f < kUiFrames; ++f) {
            float aL = 0.0f, tP = 0.0f;
            EqBank::computeHpCalPreampBreakdown(pFull, 48000.0, aL, tP);
            sink = aL + tP;
        }
        auto u3 = std::chrono::high_resolution_clock::now();
        (void)sink;

        const double usCurveOld = std::chrono::duration<double, std::micro>(u1 - u0).count() / kUiFrames;
        const double usCurveNew = std::chrono::duration<double, std::micro>(u2 - u1).count() / kUiFrames;
        const double usPre      = std::chrono::duration<double, std::micro>(u3 - u2).count() / kUiFrames;
        std::printf("  [BENCH] EqBank 2ch 16-band: %.0f ns/blk (%.3f%% RT) | 8ch 16-band: %.0f ns/blk (%.3f%% RT)\n",
                    ns2ch, pct2ch, ns8ch, pct8ch);
        std::printf("  [BENCH] UI 220ptx16 scalar: %.1f us -> logGrid: %.1f us | computeHpCalPreampBreakdown: %.1f us/call\n",
                    usCurveOld, usCurveNew, usPre);
    }
}

static void testV13ThreeLayerEqPersonalHearingAndDiscretePinna() {
    std::printf("\n=== Test 26: v1.3 3-Layer Orthogonal EQ + Personal Hearing + Discrete 14ch Pinna & Radar Audition ===\n");

    // 1. Bit-exact 0.000e+00 OFF parity for default SpatialParams (Music 2.0 + Native 7.1)
    {
        auto engA = std::make_unique<SpatialEngine>();
        auto engB = std::make_unique<SpatialEngine>();
        engA->prepare(48000);
        engB->prepare(48000);
        SpatialParams pA{}, pB{};
        pB.flavorEqEnabled = false;
        pB.personalHearingEnabled = false;
        pB.pinnaProfileId = 0;
        engA->publishParams(pA);
        engB->publishParams(pB);

        std::array<float, 256> inL{}, inR{}, oAL{}, oAR{}, oBL{}, oBR{};
        double maxDiff = 0.0;
        for (int b = 0; b < 32; ++b) {
            for (int i = 0; i < 256; ++i) {
                const float t = static_cast<float>(b * 256 + i) / 48000.0f;
                inL[static_cast<size_t>(i)] = 0.25f * std::sin(2.0f * kPi * 310.0f * t);
                inR[static_cast<size_t>(i)] = 0.22f * std::sin(2.0f * kPi * 520.0f * t);
            }
            engA->processStereoBlock(inL.data(), inR.data(), oAL.data(), oAR.data());
            engB->processStereoBlock(inL.data(), inR.data(), oBL.data(), oBR.data());
            for (int i = 0; i < 256; ++i) {
                maxDiff = std::max(maxDiff, std::abs(double(oAL[i]) - double(oBL[i])));
                maxDiff = std::max(maxDiff, std::abs(double(oAR[i]) - double(oBR[i])));
            }
        }
        CHECK(maxDiff == 0.0, "Default v1.3 OFF bit-exact 2.0 surround parity: maxDiff=%.3e (==0.0)", maxDiff);
    }

    // 2. 3-Layer Orthogonal EQ Cascade (flavorEq + personalHearing + hpCalEq) & 0 RT allocs
    {
        auto eng = std::make_unique<SpatialEngine>();
        eng->prepare(48000);
        SpatialParams p{};
        p.flavorEqEnabled = true;
        eq_presets::applyPresetToPeq(EqPresetId::MusicPop, p.flavorPeq, p.flavorPeqCount);
        p.hpCalEqEnabled = true;
        p.hpCalPeqCount = 2;
        p.hpCalPeq[0] = { true, 0, 300.0f, -2.0f, 1.2f };
        p.hpCalPeq[1] = { true, 0, 3000.0f, +2.0f, 1.5f };
        p.personalHearingEnabled = true;
        p.personalHearingStrength = 0.60f;
        p.personalLeftDb[2] = +2.5f;
        p.personalRightDb[2] = -1.5f;
        eng->publishParams(p);

        std::array<float, 256> inL{}, inR{}, outL{}, outR{};
        for (int i = 0; i < 256; ++i) {
            inL[static_cast<size_t>(i)] = 0.2f * std::sin(2.0f * kPi * 1000.0f * i / 48000.0f);
            inR[static_cast<size_t>(i)] = 0.2f * std::sin(2.0f * kPi * 1000.0f * i / 48000.0f);
        }
        g_rtAllocCount = 0;
        g_forbidRtAlloc = true;
        bool allFinite = true;
        for (int b = 0; b < 40; ++b) {
            eng->processStereoBlock(inL.data(), inR.data(), outL.data(), outR.data());
            for (int i = 0; i < 256; ++i) {
                if (!std::isfinite(outL[i]) || !std::isfinite(outR[i])) allFinite = false;
            }
        }
        g_forbidRtAlloc = false;
        CHECK(allFinite && g_rtAllocCount == 0,
              "3-layer orthogonal EQ cascade (flavor+hearing+hpCal): allFinite=%d, rtAllocs=%d",
              allFinite ? 1 : 0, g_rtAllocCount);
    }

    // 3. PersonalHearingEq shared stereo preamp preserves exact 12 dB L/R ILD + overall balance shift with zero clipping
    {
        PersonalHearingEq heq;
        heq.prepare(48000.0);
        float L[kHearingBands] = { 0, 0, +6.0f, 0, 0, 0 };
        float R[kHearingBands] = { 0, 0, -6.0f, 0, 0, 0 };
        heq.update(true, 1.0f, false, L, R, 0.0f, 1);

        std::array<float, 256> bL{}, bR{};
        double eL = 0.0, eR = 0.0;
        for (int blk = 0; blk < 30; ++blk) {
            for (int i = 0; i < 256; ++i) {
                const float s = 0.25f * std::sin(2.0f * kPi * 1000.0f * (blk * 256 + i) / 48000.0f);
                bL[static_cast<size_t>(i)] = s;
                bR[static_cast<size_t>(i)] = s;
            }
            heq.processStereo(bL.data(), bR.data(), 256);
            if (blk >= 15) {
                for (int i = 0; i < 256; ++i) {
                    eL += double(bL[i]) * bL[i];
                    eR += double(bR[i]) * bR[i];
                }
            }
        }
        const double ildDb = 10.0 * std::log10((eL + 1e-18) / (eR + 1e-18));
        CHECK(std::abs(ildDb - 12.0) < 0.45 && heq.lastSharedPreampDb() <= -3.0f,
              "PersonalHearingEq shared binaural preamp preserves L/R ILD=%.2f dB (target ~12.0), sharedPre=%.2f dB",
              ildDb, heq.lastSharedPreampDb());

        // Overall L/R balance (+4.0 dB -> R louder than L by 4.0 dB even when all 6 bands are flat 0 dB!)
        float z[kHearingBands] = {};
        heq.reset();
        heq.update(true, 0.60f, false, z, z, +4.0f, 2);
        double bEL = 0.0, bER = 0.0;
        for (int blk = 0; blk < 20; ++blk) {
            for (int i = 0; i < 256; ++i) {
                const float s = 0.25f * std::sin(2.0f * kPi * 1000.0f * (blk * 256 + i) / 48000.0f);
                bL[static_cast<size_t>(i)] = s;
                bR[static_cast<size_t>(i)] = s;
            }
            heq.processStereo(bL.data(), bR.data(), 256);
            if (blk >= 10) {
                for (int i = 0; i < 256; ++i) {
                    bEL += double(bL[i]) * bL[i];
                    bER += double(bR[i]) * bR[i];
                }
            }
        }
        const double balIldDb = 10.0 * std::log10((bER + 1e-18) / (bEL + 1e-18));
        // Symmetric (-2 dB L, +2 dB R) -> exact +4.0 dB R-L shift & exact BS.1770 joint loudness compensation (-0.45 dB)!
        CHECK(std::abs(balIldDb - 4.0) < 0.15 && std::abs(heq.lastSharedPreampDb() + 0.45f) < 0.05f,
              "PersonalHearingEq overall balance (+4.0 dB): R-L=%.2f dB (target 4.0), sharedPre=%.2f dB (target -0.45)",
              balIldDb, heq.lastSharedPreampDb());
    }

    // 3b. ISO 8253-1 Modified Hughson-Westlake Staircase (early-RT reject, -90 dBFS IEM floor, rapid ascent)
    //     + Clickless RT Transitions + Pulse #1 Amplitude + -19 LUFS Reference + 192 kHz Lease
    {
        auto runSim = [](int bandIdx, float trueThresh, float startDb, bool testEarlyRt) {
            HughsonWestlakeStaircase sc;
            sc.startBand(bandIdx, 0x12345678u, startDb);
            const int faSilent = sc.onUserHeard(); // Silent ISI -> -1
            int faEarly = 0;
            bool testedEarly = !testEarlyRt;
            float burstElapsed = 0.0f;
            bool wasSounding = false;
            bool locked = false;
            for (int step = 0; step < 5000 && !locked; ++step) {
                if (sc.tick(0.05f)) { locked = true; break; }
                if (sc.isStimulusSounding()) {
                    burstElapsed = wasSounding ? (burstElapsed + 0.05f) : 0.0f;
                    wasSounding = true;
                    if (!testedEarly && burstElapsed < 0.10f) {
                        faEarly = sc.onUserHeard(); // <120 ms human-impossible RT -> -1
                        testedEarly = true;
                    } else if (burstElapsed >= 0.25f && sc.currentLevelDbfs() >= trueThresh) {
                        sc.onUserHeard();
                        if (sc.phase() == StaircasePhase::BandLocked) locked = true;
                    }
                } else {
                    wasSounding = false;
                    burstElapsed = 0.0f;
                }
            }
            struct Res { int faSilent; int faEarly; bool locked; float thresh; int trials; };
            return Res{ faSilent, faEarly, locked, sc.lockedThresholdDbfs(), sc.trialCount() };
        };
        const auto rMid = runSim(2 /*1k*/, -55.0f, -45.0f, true);
        const auto rIem = runSim(2 /*1k*/, -90.0f, -75.0f, false); // Near -95 dBFS IEM floor!
        const auto rRapid = runSim(4 /*4k*/, -25.0f, -55.0f, false); // Rapid +10 dB initial ascent!
        CHECK(rMid.faSilent == -1 && rMid.faEarly == -1 && rMid.locked &&
              std::abs(rMid.thresh - (-55.0f)) <= 5.0f &&
              rIem.locked && std::abs(rIem.thresh - (-90.0f)) <= 5.0f &&
              rRapid.locked && std::abs(rRapid.thresh - (-25.0f)) <= 5.0f,
              "Hughson-Westlake clinical staircase: mid=%.1f(faS=%d,faE=%d) iem=%.1f rapid=%.1f",
              rMid.thresh, rMid.faSilent, rMid.faEarly, rIem.thresh, rRapid.thresh);

        // AuditionPreview flows THROUGH PersonalHearingEq (so +6 dB balance makes R noticeably louder than L!)
        auto eng = std::make_unique<SpatialEngine>();
        eng->prepare(48000);
        SpatialParams p{};
        p.personalHearingEnabled = true;
        p.personalBalanceDb = +6.0f;
        eng->publishParams(p);

        std::array<float, 256> zL{}, zR{}, oL{}, oR{};
        double aEL = 0.0, aER = 0.0;
        bool finiteOk = true;
        for (int blk = 0; blk < 24; ++blk) {
            eng->hearingTestMut().keepAlive(HearingTestMode::AuditionPreview, 3, 1000.0f, -20.0f, 0.0f);
            eng->processStereoBlock(zL.data(), zR.data(), oL.data(), oR.data());
            if (blk >= 8) {
                for (int i = 0; i < 256; ++i) {
                    if (!std::isfinite(oL[i]) || !std::isfinite(oR[i])) finiteOk = false;
                    aEL += double(oL[i]) * oL[i];
                    aER += double(oR[i]) * oR[i];
                }
            }
        }
        const double audDiffDb = 10.0 * std::log10((aER + 1e-18) / (aEL + 1e-18));
        // SilentHold must smoothly fade out and mute program audio to dead silence
        for (int blk = 0; blk < 20; ++blk) {
            eng->hearingTestMut().keepAlive(HearingTestMode::SilentHold, 1, 1000.0f, kHearingFloorDbfs, 0.0f);
            zL.fill(0.3f); zR.fill(0.3f);
            eng->processStereoBlock(zL.data(), zR.data(), oL.data(), oR.data());
        }
        float silentPeak = 0.0f;
        for (int i = 0; i < 256; ++i) silentPeak = std::max(silentPeak, std::max(std::abs(oL[i]), std::abs(oR[i])));
        CHECK(finiteOk && aER > 1e-5 && std::abs(audDiffDb - 6.0) < 0.6 && silentPeak < 1e-4f,
              "AuditionPreview routed pre-PersonalHearing (R-L=%.2f dB, target ~6.0) & SilentHold peak=%.2e",
              audDiffDb, silentPeak);

        // Clickless PulsedWarble -> SilentHold mid-beep + Pulse #1 full amplitude + Step 0 -19 LUFS peak + 192kHz lease
        HearingTestGenerator g;
        g.prepare(48000);
        std::array<float, 256> bL{}, bR{};
        // Warm up in SilentHold so toneEnv_==1.0 and smoothAmp_==0
        for (int blk = 0; blk < 12; ++blk) {
            bL.fill(0.0f); bR.fill(0.0f);
            g.keepAlive(HearingTestMode::SilentHold, 1, 1000.0f, kHearingFloorDbfs, 0.0f);
            g.processStereo(bL.data(), bR.data(), 256, true);
        }
        // Switch SilentHold -> PulsedWarble (-22 dBFS -> amp=0.07943): measure Pulse #1 peak by t=50 ms (10 blocks)
        float p1Peak = 0.0f;
        float prevL = 0.0f;
        float maxStepClick = 0.0f;
        for (int blk = 0; blk < 16; ++blk) {
            bL.fill(0.0f); bR.fill(0.0f);
            g.keepAlive(HearingTestMode::PulsedWarble, 1, 1000.0f, -22.0f, 0.0f);
            g.processStereo(bL.data(), bR.data(), 256, true);
            for (int i = 0; i < 256; ++i) {
                p1Peak = std::max(p1Peak, std::abs(bL[i]));
                prevL = bL[i];
            }
        }
        // Cut mid-beep to SilentHold & check max 1-sample step (at 1kHz 0.0794 amp, normal sine max delta = 0.0104; click would be ~0.08!)
        for (int blk = 0; blk < 8; ++blk) {
            bL.fill(0.0f); bR.fill(0.0f);
            g.keepAlive(HearingTestMode::SilentHold, 1, 1000.0f, kHearingFloorDbfs, 0.0f);
            g.processStereo(bL.data(), bR.data(), 256, true);
            for (int i = 0; i < 256; ++i) {
                maxStepClick = std::max(maxStepClick, std::abs(bL[i] - prevL));
                prevL = bL[i];
            }
        }
        // Check Step 0 -19 LUFS ReferenceNoise + max +6 dB (-13 LUFS) safety (zero clip!)
        float ref19Peak = 0.0f, ref13Peak = 0.0f;
        for (int blk = 0; blk < 120; ++blk) {
            bL.fill(0.0f); bR.fill(0.0f);
            g.keepAlive(HearingTestMode::ReferenceNoise, 3, 1000.0f, -19.0f, 0.0f);
            g.processStereo(bL.data(), bR.data(), 256, true);
            for (int i = 0; i < 256; ++i) ref19Peak = std::max(ref19Peak, std::abs(bL[i]));
        }
        for (int blk = 0; blk < 120; ++blk) {
            bL.fill(0.0f); bR.fill(0.0f);
            g.keepAlive(HearingTestMode::ReferenceNoise, 3, 1000.0f, -13.0f, 0.0f);
            g.processStereo(bL.data(), bR.data(), 256, true);
            for (int i = 0; i < 256; ++i) ref13Peak = std::max(ref13Peak, std::abs(bL[i]));
        }
        // Check 192 kHz 240 ms lease survives 100 blocks without expiring!
        HearingTestGenerator g192;
        g192.prepare(192000);
        g192.keepAlive(HearingTestMode::PulsedWarble, 1, 1000.0f, -30.0f, 0.0f);
        for (int blk = 0; blk < 100; ++blk) {
            bL.fill(0.0f); bR.fill(0.0f);
            g192.processStereo(bL.data(), bR.data(), 256, true);
        }
        const bool alive192At100 = g192.isActive();
        for (int blk = 0; blk < 120; ++blk) {
            bL.fill(0.0f); bR.fill(0.0f);
            g192.processStereo(bL.data(), bR.data(), 256, true);
        }
        CHECK(p1Peak > 0.075f && maxStepClick < 0.018f &&
              ref19Peak > 0.15f && ref19Peak < 0.42f && ref13Peak > 0.35f && ref13Peak <= 0.78f &&
              alive192At100 && !g192.isActive(),
              "Clickless RT & -19 LUFS & 192kHz lease: p1Peak=%.4f, step=%.4f, ref19=%.3f, ref13=%.3f, 192k=%d->%d",
              p1Peak, maxStepClick, ref19Peak, ref13Peak, alive192At100 ? 1 : 0, g192.isActive() ? 1 : 0);
    }

    // 4. HearingTestGenerator safety ceiling (<= -12 dBFS) + 240 ms lease auto-expiry watchdog
    {
        HearingTestGenerator gen;
        gen.prepare(48000);
        gen.keepAlive(HearingTestMode::PulsedWarble, /*earMask=*/1, 1000.0f, +12.0f /*abusive*/, 0.0f);
        std::array<float, 256> bL{}, bR{};
        float peakL = 0.0f, peakR = 0.0f;
        for (int blk = 0; blk < 10; ++blk) {
            bL.fill(0.0f); bR.fill(0.0f);
            gen.processStereo(bL.data(), bR.data(), 256, true);
            for (int i = 0; i < 256; ++i) {
                peakL = std::max(peakL, std::abs(bL[i]));
                peakR = std::max(peakR, std::abs(bR[i]));
            }
        }
        // Let lease expire without calling keepAlive again (>45 blocks = 240 ms + 20 ms ramp)
        for (int blk = 0; blk < 65; ++blk) {
            bL.fill(0.4f); bR.fill(0.4f);
            gen.processStereo(bL.data(), bR.data(), 256, true);
        }
        CHECK(peakL > 0.01f && peakL <= 0.26f && peakR < 1e-5f && !gen.isActive() && std::abs(bL[255] - 0.4f) < 1e-4f,
              "HearingTestGenerator safety cap & lease expiry: peakL=%.4f (<=0.26), peakR=%.2e, active=%d, restored=%.3f",
              peakL, peakR, gen.isActive() ? 1 : 0, bL[255]);
    }

    // 5. computeHearingScore 4 orthogonal sub-metrics + +/-15 dB volume shift invariance + degenerate floor/ceiling guard
    {
        float normL[kHearingBands], normR[kHearingBands];
        float shiftedL[kHearingBands], shiftedR[kHearingBands];
        float floorArr[kHearingBands], ceilArr[kHearingBands];
        float asymL[kHearingBands], asymR[kHearingBands];
        for (int i = 0; i < kHearingBands; ++i) {
            normL[i] = normR[i] = -66.0f + kHearingIso226RefDb[i];
            shiftedL[i] = normL[i] - 15.0f; // +15 dB louder setup -> MUST produce exact same scores!
            shiftedR[i] = normR[i] - 15.0f;
            floorArr[i] = kHearingFloorDbfs;
            ceilArr[i] = kHearingCeilingDbfs[i];
            asymL[i] = normL[i];
            asymR[i] = normR[i] + ((i == 1 || i == 2) ? 10.0f : 0.0f); // Right ear 10 dB weaker in speech band
        }
        const auto sNorm  = computeHearingScore(normL, normR, true);
        const auto sShift = computeHearingScore(shiftedL, shiftedR, true);
        const auto sFloor = computeHearingScore(floorArr, floorArr, true);
        const auto sCeil  = computeHearingScore(ceilArr, ceilArr, true);
        const auto sAsym  = computeHearingScore(asymL, asymR, true);
        CHECK(sNorm.validity == HearingScoreValidity::Valid && sNorm.score >= 92 &&
              sShift.validity == HearingScoreValidity::Valid &&
              sShift.score == sNorm.score && sShift.symmetryPct == sNorm.symmetryPct &&
              sShift.hfClarityPct == sNorm.hfClarityPct && sShift.vocalMidPct == sNorm.vocalMidPct &&
              sShift.flatnessPct == sNorm.flatnessPct &&
              sFloor.validity == HearingScoreValidity::InvalidUntuned &&
              sCeil.validity == HearingScoreValidity::InvalidLowVolume &&
              sAsym.validity == HearingScoreValidity::Valid && !sAsym.vocalBiasHint.empty(),
              "HearingScore 4-submetric & volume-invariance: norm=%d==shift=%d (sym=%d hf=%d voc=%d flt=%d), asymHint=%s",
              sNorm.score, sShift.score, sNorm.symmetryPct, sNorm.hfClarityPct,
              sNorm.vocalMidPct, sNorm.flatnessPct, sAsym.vocalBiasHint.c_str());
    }

    // 6. Discrete71Convolver HeSuVi 14ch mirrored WAV channel mapping + built-in KEMAR/SADIE/SONICOM ITD & loudness parity + 0 RT allocs
    {
        Discrete71Convolver conv;
        conv.prepare(48000, 1.0f);

        // Build valid minimal 14-channel PCM16 WAV (256 frames) with unique impulse positions per HeSuVi channel:
        // HeSuVi 14ch order: 0:FL-L, 1:FL-R, 2:SL-L, 3:SL-R, 4:RL-L, 5:RL-R, 6:FC-L,
        //                    7:FR-R (ipsi!), 8:FR-L (contra!), 9:SR-R, 10:SR-L, 11:RR-R, 12:RR-L, 13:FC-R
        constexpr int kFrames = 256;
        constexpr int kCh = 14;
        std::vector<uint8_t> wav(44 + kFrames * kCh * 2, 0);
        auto w16 = [&](size_t off, uint16_t v) { wav[off] = v & 0xFF; wav[off + 1] = (v >> 8) & 0xFF; };
        auto w32 = [&](size_t off, uint32_t v) {
            wav[off] = v & 0xFF; wav[off + 1] = (v >> 8) & 0xFF;
            wav[off + 2] = (v >> 16) & 0xFF; wav[off + 3] = (v >> 24) & 0xFF;
        };
        std::memcpy(wav.data() + 0, "RIFF", 4);
        w32(4, static_cast<uint32_t>(wav.size() - 8));
        std::memcpy(wav.data() + 8, "WAVEfmt ", 8);
        w32(16, 16); w16(20, 1); w16(22, kCh); w32(24, 48000);
        w32(28, 48000 * kCh * 2); w16(32, kCh * 2); w16(34, 16);
        std::memcpy(wav.data() + 36, "data", 4);
        w32(40, kFrames * kCh * 2);
        auto setSample = [&](int frame, int ch, int16_t val) {
            const size_t off = 44 + (static_cast<size_t>(frame) * kCh + static_cast<size_t>(ch)) * 2;
            w16(off, static_cast<uint16_t>(val));
        };
        // Put stronger ipsilateral impulse earlier (frame 10) and weaker contralateral later (frame 34):
        // FL: L=ch0(10, 20000), R=ch1(34, 8000)
        // FR: R=ch7(10, 20000), L=ch8(34, 8000)  <-- Tests HeSuVi right-side ipsilateral-first swap!
        // SR: R=ch9(12, 20000), L=ch10(40, 6000)
        // RR: R=ch11(14, 20000), L=ch12(38, 7000)
        // FC: L=ch6(10, 16000), R=ch13(10, 16000)
        setSample(10, 0, 20000); setSample(34, 1, 8000);
        setSample(12, 2, 20000); setSample(40, 3, 6000);
        setSample(14, 4, 20000); setSample(38, 5, 7000);
        setSample(10, 6, 16000); setSample(10, 13, 16000);
        setSample(10, 7, 20000); setSample(34, 8, 8000);
        setSample(12, 9, 20000); setSample(40, 10, 6000);
        setSample(14, 11, 20000); setSample(38, 12, 7000);

        const auto loadRes = conv.loadCustomWavFromMemory(wav.data(), wav.size(), "test_hesuvi_14ch.wav");
        PinnaSlotMetrics mWav{};
        const bool builtWav = loadRes.ok && conv.buildAndPublishSlot(PinnaProfileId::CustomWav, RoomProfile::Direct, 1.0f, false, &mWav);

        // Feed impulse into speaker 1 (FR) and verify Right ear peaks at frame 10 > Left ear at frame 34!
        std::array<float, 256> imp{}; imp[0] = 1.0f;
        std::array<float, 256> oL{}, oR{};
        const float* spkFR[7] = { nullptr, imp.data(), nullptr, nullptr, nullptr, nullptr, nullptr };
        conv.resetRtState();
        conv.processBlock(spkFR, oL.data(), oR.data());
        int pkIdxL = 0, pkIdxR = 0;
        float pkValL = 0.0f, pkValR = 0.0f;
        for (int i = 0; i < 256; ++i) {
            if (std::abs(oL[i]) > pkValL) { pkValL = std::abs(oL[i]); pkIdxL = i; }
            if (std::abs(oR[i]) > pkValR) { pkValR = std::abs(oR[i]); pkIdxR = i; }
        }
        CHECK(builtWav && pkIdxR == 10 && pkIdxL == 34 && pkValR > pkValL * 1.8f,
              "HeSuVi 14ch mirrored FR mapping: built=%d, pkR@%d (%.3f) > pkL@%d (%.3f)",
              builtWav ? 1 : 0, pkIdxR, pkValR, pkIdxL, pkValL);

        // Built-in KEMAR / SADIE II / SONICOM: check SL (spk5) ITD & ILD + 7-speaker diffuse equal-loudness parity!
        auto measurePinnaE = [&](PinnaProfileId pid, float decay, bool er, int& outItdSamples, float& outIldDb) -> float {
            conv.buildAndPublishSlot(pid, RoomProfile::Ambient, decay, er);
            conv.resetRtState();
            // 1. Measure SL (spk5) ITD & ILD cleanly
            double slL = 0.0, slR = 0.0;
            int idxL = 0, idxR = 0;
            float maxL = 0.0f, maxR = 0.0f;
            for (int b = 0; b < 8; ++b) {
                const float* ptrs[7] = { nullptr, nullptr, nullptr, nullptr, nullptr, (b == 0 ? imp.data() : nullptr), nullptr };
                conv.processBlock(ptrs, oL.data(), oR.data());
                for (int i = 0; i < 256; ++i) {
                    const int g = b * 256 + i;
                    if (std::abs(oL[i]) > maxL) { maxL = std::abs(oL[i]); idxL = g; }
                    if (std::abs(oR[i]) > maxR) { maxR = std::abs(oR[i]); idxR = g; }
                    slL += double(oL[i]) * oL[i];
                    slR += double(oR[i]) * oR[i];
                }
            }
            outItdSamples = idxR - idxL;
            outIldDb = static_cast<float>(10.0 * std::log10((slL + 1e-18) / (slR + 1e-18)));

            // 2. Measure true 7-speaker uncorrelated broadband energy (BS.1770 loudness parity across all profiles & Decay!)
            double totE = 0.0;
            for (int s = 0; s < 7; ++s) {
                conv.resetRtState();
                for (int b = 0; b < 24; ++b) {
                    const float* ptrs[7] = {};
                    if (b == 0) ptrs[s] = imp.data();
                    conv.processBlock(ptrs, oL.data(), oR.data());
                    for (int i = 0; i < 256; ++i) {
                        totE += 0.5 * (double(oL[i]) * oL[i] + double(oR[i]) * oR[i]);
                    }
                }
            }
            return static_cast<float>(10.0 * std::log10(totE + 1e-18));
        };
        int itdKemar = 0, itdSadie = 0, itdSon = 0, itdDec = 0;
        float ildKemar = 0, ildSadie = 0, ildSon = 0, ildDec = 0;
        const float eKemar = measurePinnaE(PinnaProfileId::Kemar, 1.0f, true, itdKemar, ildKemar);
        const float eSadie = measurePinnaE(PinnaProfileId::SadieII, 1.0f, true, itdSadie, ildSadie);
        const float eSon   = measurePinnaE(PinnaProfileId::Sonicom, 1.0f, true, itdSon, ildSon);
        const float eKemarTrim = measurePinnaE(PinnaProfileId::Kemar, 0.35f, true, itdDec, ildDec);
        const float spreadDb = std::max({ eKemar, eSadie, eSon }) - std::min({ eKemar, eSadie, eSon });
        const float decayDeltaDb = std::abs(eKemar - eKemarTrim);
        CHECK(itdKemar >= 20 && itdKemar <= 45 && ildKemar > 2.5f &&
              spreadDb < 0.8f && decayDeltaDb < 0.8f,
              "Built-in Pinna ITD/ILD & equal-loudness: KEMAR ITD=%d smp ILD=%.1f dB, profileSpread=%.2f dB, decayDelta=%.2f dB",
              itdKemar, ildKemar, spreadDb, decayDeltaDb);
    }

    // 7. Full SpatialEngine + Discrete KEMAR + RadarAuditionGenerator (2.0 mode -> zero detector false trigger + 0 RT allocs!)
    {
        auto eng = std::make_unique<SpatialEngine>();
        eng->prepare(48000);
        eng->discreteConvolverMut().buildAndPublishSlot(PinnaProfileId::Kemar, RoomProfile::Ambient, 0.65f, true);
        SpatialParams p{};
        p.pinnaProfileId = static_cast<int>(PinnaProfileId::Kemar);
        p.pinnaDecayPct = 0.65f;
        p.pinnaEarlyRefEnabled = true;
        eng->publishParams(p);

        // Trigger Left-Rear (RL = Windows ch 4) audition burst on silent stereo 2.0 input!
        eng->radarAuditionMut().triggerSpeaker(4);
        std::array<float, 256> zL{}, zR{}, oL{}, oR{};
        double eL = 0.0, eR = 0.0;
        bool allFinite = true;
        g_rtAllocCount = 0;
        g_forbidRtAlloc = true;
        for (int b = 0; b < 60; ++b) {
            eng->processStereoBlock(zL.data(), zR.data(), oL.data(), oR.data());
            for (int i = 0; i < 256; ++i) {
                if (!std::isfinite(oL[i]) || !std::isfinite(oR[i])) allFinite = false;
                eL += double(oL[i]) * oL[i];
                eR += double(oR[i]) * oR[i];
            }
        }
        g_forbidRtAlloc = false;
        const double rmsDb = 10.0 * std::log10((eL + eR) / (2.0 * 60 * 256) + 1e-18);
        CHECK(allFinite && g_rtAllocCount == 0 && rmsDb > -45.0 && eL > eR * 1.15 &&
              eng->meters().activeNativeSurround.load() == 0 &&
              eng->meters().activePinnaDiscrete.load() == 1,
              "Discrete KEMAR + RadarAudition(RL): rms=%.1f dBFS, L>R=%d, nativeDet=%d (==0), discActive=%d, rtAllocs=%d",
              rmsDb, (eL > eR) ? 1 : 0, eng->meters().activeNativeSurround.load(),
              eng->meters().activePinnaDiscrete.load(), g_rtAllocCount);
    }
}

static void testV14NativeSofaImportAndHardening() {
    std::printf("\n=== Test 27: v1.4 Native AES69 .sofa Import, ITD/ILD, Hardening & 0.000e+00 OBR Parity ===\n");

    auto measureSpeakerItdIld = [](Discrete71Convolver& conv, int spkIdx,
                                   int& outPkL, int& outPkR, float& outIldLRDb, bool& outFinite) {
        std::array<float, 256> imp{};
        imp[0] = 1.0f;
        std::array<float, 256> oL{}, oR{};
        conv.resetRtState();
        double eL = 0.0, eR = 0.0;
        float maxL = 0.0f, maxR = 0.0f;
        outPkL = 0; outPkR = 0; outFinite = true;
        for (int b = 0; b < 12; ++b) {
            const float* ptrs[7] = {};
            if (b == 0) ptrs[spkIdx] = imp.data();
            conv.processBlock(ptrs, oL.data(), oR.data());
            for (int i = 0; i < 256; ++i) {
                if (!std::isfinite(oL[i]) || !std::isfinite(oR[i])) outFinite = false;
                const int g = b * 256 + i;
                if (std::abs(oL[i]) > maxL) { maxL = std::abs(oL[i]); outPkL = g; }
                if (std::abs(oR[i]) > maxR) { maxR = std::abs(oR[i]); outPkR = g; }
                eL += double(oL[i]) * oL[i];
                eR += double(oR[i]) * oR[i];
            }
        }
        outIldLRDb = static_cast<float>(10.0 * std::log10((eL + 1e-18) / (eR + 1e-18)));
    };

    auto measure7SpkEnergyDb = [](Discrete71Convolver& conv) -> float {
        std::array<float, 256> imp{};
        imp[0] = 1.0f;
        std::array<float, 256> oL{}, oR{};
        double totE = 0.0;
        for (int s = 0; s < 7; ++s) {
            conv.resetRtState();
            for (int b = 0; b < 24; ++b) {
                const float* ptrs[7] = {};
                if (b == 0) ptrs[s] = imp.data();
                conv.processBlock(ptrs, oL.data(), oR.data());
                for (int i = 0; i < 256; ++i) {
                    totE += 0.5 * (double(oL[i]) * oL[i] + double(oR[i]) * oR[i]);
                }
            }
        }
        return static_cast<float>(10.0 * std::log10(totE + 1e-18));
    };

    // 1. Unconditional adversarial & malformed buffer rejection (zero crash, clean Chinese error)
    {
        Discrete71Convolver conv;
        conv.prepare(48000, 1.0f);

        const auto rNull = conv.loadCustomSofaFromMemory(nullptr, 0, "null.sofa");
        const uint8_t tiny[4] = { 0x89, 'H', 'D', 'F' };
        const auto rTiny = conv.loadCustomSofaFromMemory(tiny, sizeof(tiny), "tiny.sofa");
        const char txt[] = "NOT_A_VALID_SOFA_OR_HDF5_FILE_CONTENT_1234567890";
        const auto rTxt = conv.loadCustomSofaFromMemory(reinterpret_cast<const uint8_t*>(txt), sizeof(txt), "bad.sofa");

        std::vector<uint8_t> truncHdf(48, 0xFF);
        const uint8_t hdfMagic[8] = { 0x89, 'H', 'D', 'F', '\r', '\n', 0x1A, '\n' };
        std::memcpy(truncHdf.data(), hdfMagic, 8);
        truncHdf[8] = 0; // Superblock version 0 with corrupt 0xFF fields
        const auto rTrunc = conv.loadCustomSofaFromMemory(truncHdf.data(), truncHdf.size(), "trunc_v0.sofa");

        std::vector<uint8_t> corruptV2(256, 0xFF);
        std::memcpy(corruptV2.data(), hdfMagic, 8);
        corruptV2[8] = 2; // Superblock version 2 with corrupt offsets
        corruptV2[9] = 8; // 8-byte offsets
        corruptV2[10] = 8; // 8-byte lengths
        const auto rV2 = conv.loadCustomSofaFromMemory(corruptV2.data(), corruptV2.size(), "corrupt_v2.sofa");

        const auto rMissing = conv.loadCustomFileFromPath(L"Z:\\nonexistent_dir_spatialstage\\missing.sofa");
        CHECK(!rNull.ok && !rTiny.ok && !rTxt.ok && !rTrunc.ok && !rV2.ok && !rMissing.ok &&
              !rTxt.errorMsg.empty() && !rTrunc.errorMsg.empty() && !conv.hasCustomWav(),
              "Malformed/truncated SOFA buffers & missing path rejected cleanly without crash");
    }

    // 2. Real AES69 SOFA fixtures from SPATIAL_MYSOFA_TEST_DIR
#ifdef SPATIAL_MYSOFA_TEST_DIR
    const std::filesystem::path mysofaDir(SPATIAL_MYSOFA_TEST_DIR);
    CHECK(std::filesystem::exists(mysofaDir), "SPATIAL_MYSOFA_TEST_DIR exists: %s", mysofaDir.string().c_str());

    const auto mitPath = mysofaDir / "share" / "MIT_KEMAR_normal_pinna.sofa";
    const auto cipicDelayPath = mysofaDir / "tests" / "CIPIC_subject_003_hrir_final_itdInDelayField.sofa";
    const auto pulsePath = mysofaDir / "tests" / "Pulse.sofa";
    const auto cve130Path = mysofaDir / "tests" / "fail-issue-130.sofa";
    const auto cve75Path = mysofaDir / "tests" / "fail-issue-75.sofa";

    // 2a. MIT_KEMAR_normal_pinna.sofa (44.1 kHz dry HRIR -> resampled to 48 kHz)
    {
        Discrete71Convolver conv;
        conv.prepare(48000, 1.0f);
        const auto lr = conv.loadCustomFileFromPath(mitPath.wstring());
        PinnaSlotMetrics mDirect{}, mAmbEr{};
        const bool bDirect = lr.ok && conv.buildAndPublishSlot(PinnaProfileId::CustomWav, RoomProfile::Direct, 1.0f, false, &mDirect);

        int pkSL_L = 0, pkSL_R = 0, pkSR_L = 0, pkSR_R = 0, pkFC_L = 0, pkFC_R = 0, pkFR_L = 0, pkFR_R = 0;
        float ildSL = 0, ildSR = 0, ildFC = 0, ildFR = 0;
        bool fSL = false, fSR = false, fFC = false, fFR = false;
        if (bDirect) {
            measureSpeakerItdIld(conv, 5, pkSL_L, pkSL_R, ildSL, fSL); // SL (+90)
            measureSpeakerItdIld(conv, 6, pkSR_L, pkSR_R, ildSR, fSR); // SR (-90)
            measureSpeakerItdIld(conv, 2, pkFC_L, pkFC_R, ildFC, fFC); // FC (0)
            measureSpeakerItdIld(conv, 1, pkFR_L, pkFR_R, ildFR, fFR); // FR (-30)
        }
        const int itdSL = pkSL_R - pkSL_L;
        const int itdSR = pkSR_L - pkSR_R;
        const int itdFR = pkFR_L - pkFR_R;
        const float eSofaDirect = bDirect ? measure7SpkEnergyDb(conv) : -99.0f;

        const bool bAmbEr = lr.ok && conv.buildAndPublishSlot(PinnaProfileId::CustomWav, RoomProfile::Ambient, 1.0f, true, &mAmbEr);
        const float eSofaAmbEr = bAmbEr ? measure7SpkEnergyDb(conv) : -99.0f;
        const bool bAmbTrim = lr.ok && conv.buildAndPublishSlot(PinnaProfileId::CustomWav, RoomProfile::Ambient, 0.35f, true);
        const float eSofaTrim = bAmbTrim ? measure7SpkEnergyDb(conv) : -99.0f;

        // Compare loudness parity against built-in KEMAR
        conv.buildAndPublishSlot(PinnaProfileId::Kemar, RoomProfile::Direct, 1.0f, false);
        const float eBuiltinKemar = measure7SpkEnergyDb(conv);

        CHECK(lr.ok && lr.isSofaFile && lr.origSampleRate == 44100 && lr.origChannels == 14 && lr.sofaMeasurements > 100 &&
              bDirect && mDirect.isSofaFile && mDirect.isDryHrir && mDirect.sampleRate == 48000 &&
              fSL && fSR && fFC && fFR &&
              itdSL >= 18 && itdSL <= 45 && ildSL > 2.0f &&
              itdSR >= 18 && itdSR <= 45 && ildSR < -2.0f &&
              itdFR >= 5 && ildFR < -0.3f &&
              std::abs(pkFC_L - pkFC_R) <= 3 && std::abs(ildFC) < 1.5f &&
              std::abs(eSofaDirect - eBuiltinKemar) < 1.2f &&
              bAmbEr && mAmbEr.activeTapCount > mDirect.activeTapCount &&
              std::abs(eSofaAmbEr - eSofaTrim) < 0.8f,
              "MIT_KEMAR .sofa: M=%d sr=%d dry=%d SL(ITD=%d ILD=%.1fdB) SR(ITD=%d ILD=%.1fdB) FR(ITD=%d) FC(d=%d ILD=%.2fdB) loudDelta=%.2fdB decayDelta=%.2fdB",
              lr.sofaMeasurements, lr.origSampleRate, mDirect.isDryHrir ? 1 : 0,
              itdSL, ildSL, itdSR, ildSR, itdFR, std::abs(pkFC_L - pkFC_R), ildFC,
              std::abs(eSofaDirect - eBuiltinKemar), std::abs(eSofaAmbEr - eSofaTrim));
    }

    // 2b. CIPIC_subject_003_hrir_final_itdInDelayField.sofa (Data.Delay fractional reconstruction + 20 deg gap!)
    {
        Discrete71Convolver conv;
        conv.prepare(48000, 1.0f);
        const auto lr = conv.loadCustomFileFromPath(cipicDelayPath.wstring());
        PinnaSlotMetrics m{};
        const bool built = lr.ok && conv.buildAndPublishSlot(PinnaProfileId::CustomWav, RoomProfile::Direct, 1.0f, false, &m);
        int pkSL_L = 0, pkSL_R = 0, pkSR_L = 0, pkSR_R = 0;
        float ildSL = 0, ildSR = 0;
        bool fSL = false, fSR = false;
        if (built) {
            measureSpeakerItdIld(conv, 5, pkSL_L, pkSL_R, ildSL, fSL);
            measureSpeakerItdIld(conv, 6, pkSR_L, pkSR_R, ildSR, fSR);
        }
        const int itdSL = pkSL_R - pkSL_L;
        const int itdSR = pkSR_L - pkSR_R;
        CHECK(lr.ok && lr.isSofaFile && built && fSL && fSR &&
              itdSL >= 15 && itdSL <= 48 && ildSL > 1.5f &&
              itdSR >= 15 && itdSR <= 48 && ildSR < -1.5f,
              "CIPIC itdInDelayField .sofa: Data.Delay reconstructed SL(ITD=%d smp ILD=%.1fdB) SR(ITD=%d smp ILD=%.1fdB)",
              itdSL, ildSL, itdSR, ildSR);
    }

    // 2c. Pulse.sofa deterministic load
    {
        Discrete71Convolver conv;
        conv.prepare(48000, 1.0f);
        const auto lr = conv.loadCustomFileFromPath(pulsePath.wstring());
        PinnaSlotMetrics m{};
        const bool built = lr.ok && conv.buildAndPublishSlot(PinnaProfileId::CustomWav, RoomProfile::Direct, 1.0f, false, &m);
        CHECK(lr.ok && lr.isSofaFile && built && m.isSofaFile,
              "Pulse.sofa loaded & built cleanly (M=%d sr=%d)", lr.sofaMeasurements, lr.origSampleRate);
    }

    // 2d. CVE malformed regression fixtures (fail-issue-130.sofa & fail-issue-75.sofa)
    {
        Discrete71Convolver conv;
        conv.prepare(48000, 1.0f);
        const auto r130 = conv.loadCustomFileFromPath(cve130Path.wstring());
        const auto r75  = conv.loadCustomFileFromPath(cve75Path.wstring());
        CHECK(!r130.ok && !r75.ok && !r130.errorMsg.empty() && !r75.errorMsg.empty(),
              "CVE fixtures rejected safely: fail-issue-130 (ok=%d), fail-issue-75 (ok=%d)",
              r130.ok ? 1 : 0, r75.ok ? 1 : 0);
    }

    // 2e. Unicode Chinese path loading + SOFA -> WAV -> clearCustomWav isSofaFile state transition
    {
        std::error_code ec;
        const auto tmpUnicode = std::filesystem::temp_directory_path(ec) / L"SpatialStage_测试耳模_人头.sofa";
        std::filesystem::copy_file(mitPath, tmpUnicode, std::filesystem::copy_options::overwrite_existing, ec);

        Discrete71Convolver conv;
        conv.prepare(48000, 1.0f);
        const auto rUni = conv.loadCustomFileFromPath(tmpUnicode.wstring());
        PinnaSlotMetrics mSofa{};
        const bool bSofa = rUni.ok && conv.buildAndPublishSlot(PinnaProfileId::CustomWav, RoomProfile::Direct, 1.0f, false, &mSofa);

        // Now load a minimal valid 14ch WAV over the SOFA slot and verify isSofaFile resets to false!
        constexpr int kF = 128, kC = 14;
        std::vector<uint8_t> wav(44 + kF * kC * 2, 0);
        auto w16 = [&](size_t o, uint16_t v) { wav[o] = v & 0xFF; wav[o + 1] = (v >> 8) & 0xFF; };
        auto w32 = [&](size_t o, uint32_t v) {
            wav[o] = v & 0xFF; wav[o + 1] = (v >> 8) & 0xFF;
            wav[o + 2] = (v >> 16) & 0xFF; wav[o + 3] = (v >> 24) & 0xFF;
        };
        std::memcpy(wav.data(), "RIFF", 4); w32(4, static_cast<uint32_t>(wav.size() - 8));
        std::memcpy(wav.data() + 8, "WAVEfmt ", 8);
        w32(16, 16); w16(20, 1); w16(22, kC); w32(24, 48000);
        w32(28, 48000 * kC * 2); w16(32, kC * 2); w16(34, 16);
        std::memcpy(wav.data() + 36, "data", 4); w32(40, kF * kC * 2);
        for (int c = 0; c < kC; ++c) w16(44 + (10 * kC + c) * 2, 16000);

        const auto rWav = conv.loadCustomWavFromMemory(wav.data(), wav.size(), "override.wav");
        PinnaSlotMetrics mWav{};
        const bool bWav = rWav.ok && conv.buildAndPublishSlot(PinnaProfileId::CustomWav, RoomProfile::Direct, 1.0f, false, &mWav);
        conv.clearCustomWav();
        std::filesystem::remove(tmpUnicode, ec);

        CHECK(rUni.ok && rUni.isSofaFile && bSofa && mSofa.isSofaFile &&
              rWav.ok && !rWav.isSofaFile && bWav && !mWav.isSofaFile && !conv.hasCustomWav(),
              "Unicode Chinese .sofa path & SOFA->WAV->Clear state toggle: uniOk=%d mSofa=%d mWav=%d cleared=%d",
              rUni.ok ? 1 : 0, mSofa.isSofaFile ? 1 : 0, mWav.isSofaFile ? 1 : 0, !conv.hasCustomWav() ? 1 : 0);
    }

    // 2f. Full SpatialEngine integration: 0 RT allocs in 2.0 & 7.1 + hot-swap + bit-exact 0.000e+00 OBR parity!
    {
        auto engRef = std::make_unique<SpatialEngine>();
        auto engTest = std::make_unique<SpatialEngine>();
        engRef->prepare(48000);
        engTest->prepare(48000);

        const auto lr = engTest->discreteConvolverMut().loadCustomFileFromPath(mitPath.wstring());
        const bool built = lr.ok && engTest->discreteConvolverMut().buildAndPublishSlot(
            PinnaProfileId::CustomWav, RoomProfile::Ambient, 0.75f, true);

        SpatialParams pSofa{};
        pSofa.spatialEnabled = true;
        pSofa.engineMode = EngineMode::WideStage3OA;
        pSofa.roomProfile = RoomProfile::Ambient;
        pSofa.pinnaProfileId = static_cast<int>(PinnaProfileId::CustomWav);
        pSofa.pinnaDecayPct = 0.75f;
        pSofa.pinnaEarlyRefEnabled = true;
        engTest->publishParams(pSofa);

        std::array<float, 256> inL{}, inR{}, oL{}, oR{};
        std::array<std::array<float, 256>, 8> in71{};
        const float* in71Ptrs[8] = {
            in71[0].data(), in71[1].data(), in71[2].data(), in71[3].data(),
            in71[4].data(), in71[5].data(), in71[6].data(), in71[7].data()
        };
        float* out2Ptrs[2] = { oL.data(), oR.data() };
        bool allFinite = true;
        double e20 = 0.0, e71 = 0.0;
        constexpr float kTwoPi = 6.28318530717958647692f;

        g_rtAllocCount = 0;
        g_forbidRtAlloc = true;
        // Stream 30 blocks of Stereo 2.0 (including 90 Hz LR4 crossover region + 1 kHz)
        for (int b = 0; b < 30; ++b) {
            for (int i = 0; i < 256; ++i) {
                const float t = static_cast<float>(b * 256 + i) / 48000.0f;
                inL[i] = 0.2f * std::sin(kTwoPi * 90.0f * t) + 0.15f * std::sin(kTwoPi * 1000.0f * t);
                inR[i] = 0.2f * std::sin(kTwoPi * 90.0f * t) + 0.15f * std::sin(kTwoPi * 1500.0f * t);
            }
            engTest->processStereoBlock(inL.data(), inR.data(), oL.data(), oR.data());
            for (int i = 0; i < 256; ++i) {
                if (!std::isfinite(oL[i]) || !std::isfinite(oR[i])) allFinite = false;
                e20 += double(oL[i]) * oL[i] + double(oR[i]) * oR[i];
            }
        }
        const int discActive20 = engTest->meters().activePinnaDiscrete.load();

        // Stream 30 blocks of Native 7.1 (with SL/SR + 90 Hz bass)
        for (int b = 0; b < 30; ++b) {
            for (auto& ch : in71) ch.fill(0.0f);
            for (int i = 0; i < 256; ++i) {
                const float t = static_cast<float>(b * 256 + i) / 48000.0f;
                in71[0][i] = 0.15f * std::sin(kTwoPi * 90.0f * t);
                in71[6][i] = 0.22f * std::sin(kTwoPi * 1200.0f * t); // SL
                in71[7][i] = 0.12f * std::sin(kTwoPi * 800.0f * t);  // SR
            }
            engTest->processBlock(in71Ptrs, 8, out2Ptrs, 2);
            for (int i = 0; i < 256; ++i) {
                if (!std::isfinite(oL[i]) || !std::isfinite(oR[i])) allFinite = false;
                e71 += double(oL[i]) * oL[i] + double(oR[i]) * oR[i];
            }
        }
        const int discActive71 = engTest->meters().activePinnaDiscrete.load();

        // Hot-switch back to ObrDefault while streaming (zero allocs, clickless!)
        SpatialParams pDef{};
        pDef.spatialEnabled = true;
        pDef.engineMode = EngineMode::WideStage3OA;
        pDef.roomProfile = RoomProfile::Ambient;
        pDef.pinnaProfileId = static_cast<int>(PinnaProfileId::ObrDefault);
        engTest->publishParams(pDef);
        for (int b = 0; b < 16; ++b) {
            engTest->processStereoBlock(inL.data(), inR.data(), oL.data(), oR.data());
            for (int i = 0; i < 256; ++i) {
                if (!std::isfinite(oL[i]) || !std::isfinite(oR[i])) allFinite = false;
            }
        }
        g_forbidRtAlloc = false;
        const int rtAllocs = g_rtAllocCount;
        const int discAfterOff = engTest->meters().activePinnaDiscrete.load();

        // Bit-exact 0.000e+00 OBR parity check vs untouched reference engine!
        engRef->publishParams(pDef);
        engRef->reset();
        engTest->reset();
        float maxDiff20 = 0.0f, maxDiff71 = 0.0f;
        std::array<float, 256> refL{}, refR{};
        float* ref2Ptrs[2] = { refL.data(), refR.data() };
        for (int b = 0; b < 24; ++b) {
            for (int i = 0; i < 256; ++i) {
                const float t = static_cast<float>(b * 256 + i) / 48000.0f;
                inL[i] = 0.25f * std::sin(kTwoPi * 440.0f * t) + 0.1f * std::sin(kTwoPi * 2600.0f * t);
                inR[i] = 0.25f * std::sin(kTwoPi * 660.0f * t) + 0.1f * std::sin(kTwoPi * 3100.0f * t);
            }
            engRef->processStereoBlock(inL.data(), inR.data(), refL.data(), refR.data());
            engTest->processStereoBlock(inL.data(), inR.data(), oL.data(), oR.data());
            for (int i = 0; i < 256; ++i) {
                maxDiff20 = std::max(maxDiff20, std::abs(refL[i] - oL[i]));
                maxDiff20 = std::max(maxDiff20, std::abs(refR[i] - oR[i]));
            }
        }
        engRef->reset();
        engTest->reset();
        for (int b = 0; b < 24; ++b) {
            for (auto& ch : in71) ch.fill(0.0f);
            for (int i = 0; i < 256; ++i) {
                const float t = static_cast<float>(b * 256 + i) / 48000.0f;
                in71[0][i] = 0.2f * std::sin(kTwoPi * 500.0f * t);
                in71[1][i] = 0.2f * std::sin(kTwoPi * 700.0f * t);
                in71[6][i] = 0.2f * std::sin(kTwoPi * 1100.0f * t);
                in71[7][i] = 0.2f * std::sin(kTwoPi * 1300.0f * t);
            }
            engRef->processBlock(in71Ptrs, 8, ref2Ptrs, 2);
            engTest->processBlock(in71Ptrs, 8, out2Ptrs, 2);
            for (int i = 0; i < 256; ++i) {
                maxDiff71 = std::max(maxDiff71, std::abs(refL[i] - oL[i]));
                maxDiff71 = std::max(maxDiff71, std::abs(refR[i] - oR[i]));
            }
        }
        CHECK(built && allFinite && rtAllocs == 0 && e20 > 1.0 && e71 > 1.0 &&
              discActive20 == 1 && discActive71 == 1 && discAfterOff == 0 &&
              maxDiff20 == 0.0f && maxDiff71 == 0.0f,
              "SpatialEngine SOFA integration + OBR bit-exact parity: rtAllocs=%d disc20=%d disc71=%d off=%d diff20=%.3e diff71=%.3e",
              rtAllocs, discActive20, discActive71, discAfterOff, maxDiff20, maxDiff71);
    }
#endif

    // 3. Optional local full-corpus torture sweep (when SPATIAL_SOFA_EXTRA_CORPUS_DIR env var is set)
    if (const char* extraDir = std::getenv("SPATIAL_SOFA_EXTRA_CORPUS_DIR"); extraDir && *extraDir) {
        std::printf("  [INFO] Running extended SOFA torture corpus in %s\n", extraDir);
        Discrete71Convolver conv;
        conv.prepare(48000, 1.0f);
        int totalFiles = 0, loadedOk = 0, failIssueTotal = 0, failIssueRejected = 0, badBuild = 0;
        std::vector<std::filesystem::path> files;
        for (const auto& ent : std::filesystem::directory_iterator(extraDir)) {
            if (ent.is_regular_file() && ent.path().extension() == ".sofa") {
                files.push_back(ent.path());
            }
        }
        std::sort(files.begin(), files.end());
        for (const auto& f : files) {
            ++totalFiles;
            const std::string fname = f.filename().string();
            const bool isFailIssue = (fname.rfind("fail-issue-", 0) == 0);
            const auto t0 = std::chrono::steady_clock::now();
            const auto lr = conv.loadCustomFileFromPath(f.wstring());
            const double loadMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
            if (isFailIssue) {
                ++failIssueTotal;
                if (!lr.ok) ++failIssueRejected;
                else std::printf("    [WARN] %s unexpectedly loaded!\n", fname.c_str());
                continue;
            }
            if (lr.ok) {
                ++loadedOk;
                PinnaSlotMetrics m{};
                const bool built = conv.buildAndPublishSlot(PinnaProfileId::CustomWav, RoomProfile::Direct, 1.0f, false, &m);
                int pkL = 0, pkR = 0;
                float ild = 0.0f;
                bool fin = false;
                if (built) measureSpeakerItdIld(conv, 5, pkL, pkR, ild, fin);
                if (!built || !fin) ++badBuild;
                std::printf("    [CORPUS OK] %-52s M=%5d sr=%5d N=%5d dry=%d load=%.1fms SL_ITD=%d ILD=%.1fdB\n",
                            fname.c_str(), lr.sofaMeasurements, lr.origSampleRate, lr.origFrames,
                            m.isDryHrir ? 1 : 0, loadMs, pkR - pkL, ild);
            } else {
                std::printf("    [CORPUS REJ] %-51s load=%.1fms msg=%s\n",
                            fname.c_str(), loadMs, lr.errorMsg.c_str());
            }
        }
        CHECK(totalFiles > 0 && failIssueRejected == failIssueTotal && badBuild == 0 && loadedOk >= 6,
              "Extended SOFA corpus sweep: total=%d loadedOk=%d badBuild=%d failIssuesRejected=%d/%d",
              totalFiles, loadedOk, badBuild, failIssueRejected, failIssueTotal);
    }
}

static void testV15Phase2Sofa3OAMagLSAndRoom() {
    std::printf("\n=== Test 28: v1.5 Phase 2 Native .sofa -> 3OA MagLS, 3OA SH-Room & Full Engine Parity ===\n");

    // 1. Exact 16x24=384 Gauss-Legendre x Uniform-Azimuth quadrature orthogonality (< 1e-14)
    {
        const double orthoErr = CustomSofa3OADecoder::verifyQuadratureOrthogonalityError();
        CHECK(std::isfinite(orthoErr) && orthoErr < 1e-13,
              "384-pt Gauss-Legendre 3OA quadrature orthogonality error=%.3e (< 1e-13)", orthoErr);
    }

#ifdef SPATIAL_MYSOFA_TEST_DIR
    const std::filesystem::path testDir(SPATIAL_MYSOFA_TEST_DIR);
    const auto mitPath = testDir / "share" / "MIT_KEMAR_normal_pinna.sofa";
    const auto cipicDelayPath = testDir / "tests" / "CIPIC_subject_003_hrir_final_itdInDelayField.sofa";

    auto measure3OADirImpulse = [](CustomSofa3OADecoder& dec, float azDeg, float elDeg,
                                   int numBlocks, std::vector<float>& outL, std::vector<float>& outR) {
        dec.resetRtState();
        float sh[16]{};
        WideStage3OAUpmixer::computeFullSH3(azDeg * (kPi / 180.0f), elDeg * (kPi / 180.0f), sh);
        std::array<std::array<float, 256>, 16> ambBuf{}, dirBuf{};
        const float* ambPtrs[16]{};
        const float* dirPtrs[16]{};
        for (int q = 0; q < 16; ++q) {
            ambPtrs[q] = ambBuf[static_cast<size_t>(q)].data();
            dirPtrs[q] = dirBuf[static_cast<size_t>(q)].data();
        }
        outL.assign(static_cast<size_t>(numBlocks) * 256u, 0.0f);
        outR.assign(static_cast<size_t>(numBlocks) * 256u, 0.0f);
        for (int b = 0; b < numBlocks; ++b) {
            for (int q = 0; q < 16; ++q) {
                ambBuf[static_cast<size_t>(q)].fill(0.0f);
                if (b == 0) ambBuf[static_cast<size_t>(q)][0] = sh[q];
            }
            dec.processDual3OA(ambPtrs, dirPtrs, false,
                               outL.data() + static_cast<size_t>(b) * 256u,
                               outR.data() + static_cast<size_t>(b) * 256u,
                               false);
        }
    };

    auto analyzeImpulse = [](const std::vector<float>& L, const std::vector<float>& R,
                             int& pkL, int& pkR, int& lfItdSamples, float& ildDb, bool& allFinite) {
        pkL = 0; pkR = 0;
        float maxL = 0.0f, maxR = 0.0f;
        double eL = 0.0, eR = 0.0;
        allFinite = true;
        for (size_t i = 0; i < L.size(); ++i) {
            if (!std::isfinite(L[i]) || !std::isfinite(R[i])) allFinite = false;
            const float aL = std::abs(L[i]), aR = std::abs(R[i]);
            if (aL > maxL) { maxL = aL; pkL = static_cast<int>(i); }
            if (aR > maxR) { maxR = aR; pkR = static_cast<int>(i); }
            eL += double(L[i]) * L[i];
            eR += double(R[i]) * R[i];
        }
        ildDb = static_cast<float>(10.0 * std::log10((eL + 1e-18) / (eR + 1e-18)));

        // Perceptual low-frequency ITD (< 1.2 kHz 4th-order cascaded LPF cross-correlation,
        // Katz & Noisternig 2014 / Schorkhuber 2018): isolates Rayleigh ITD band cleanly even on
        // free-field pinna datasets with +8 dB 4-8 kHz concha resonance; lag > 0 => R after L (+az left!).
        const double w0 = 2.0 * double(kPi) * 1200.0 / 48000.0;
        const double cw = std::cos(w0), sw = std::sin(w0);
        const double alpha = sw / (2.0 * 0.70710678);
        const double a0 = 1.0 + alpha;
        const double b0 = (1.0 - cw) * 0.5 / a0, b1 = (1.0 - cw) / a0, b2 = b0;
        const double a1 = (-2.0 * cw) / a0, a2 = (1.0 - alpha) / a0;
        auto lpf = [&](const std::vector<float>& src) {
            std::vector<double> dst(src.size(), 0.0);
            double z1a = 0.0, z2a = 0.0, z1b = 0.0, z2b = 0.0;
            for (size_t i = 0; i < src.size(); ++i) {
                const double x = static_cast<double>(src[i]);
                const double y1 = b0 * x + z1a;
                z1a = b1 * x - a1 * y1 + z2a;
                z2a = b2 * x - a2 * y1;
                const double y2 = b0 * y1 + z1b;
                z1b = b1 * y1 - a1 * y2 + z2b;
                z2b = b2 * y1 - a2 * y2;
                dst[i] = y2;
            }
            return dst;
        };
        const auto lpL = lpf(L);
        const auto lpR = lpf(R);
        constexpr int kMaxLag = 64;
        int bestLag = 0;
        double bestCorr = -1e30;
        for (int lag = -kMaxLag; lag <= kMaxLag; ++lag) {
            double c = 0.0;
            for (size_t i = 0; i < lpL.size(); ++i) {
                const int j = static_cast<int>(i) + lag;
                if (j >= 0 && j < static_cast<int>(lpR.size())) c += lpL[i] * lpR[static_cast<size_t>(j)];
            }
            if (c > bestCorr) { bestCorr = c; bestLag = lag; }
        }
        lfItdSamples = bestLag;
    };

    auto measure3OADiffuseBs1770 = [](CustomSofa3OADecoder& dec) -> double {
        std::array<std::vector<float>, 16> shL, shR;
        std::array<std::array<float, 256>, 16> ambBuf{}, dirBuf{};
        const float* ambPtrs[16]{};
        const float* dirPtrs[16]{};
        for (int q = 0; q < 16; ++q) {
            ambPtrs[q] = ambBuf[static_cast<size_t>(q)].data();
            dirPtrs[q] = dirBuf[static_cast<size_t>(q)].data();
        }
        constexpr int kBlocks = 48; // 256 ms @ 48k
        for (int q = 0; q < 16; ++q) {
            dec.resetRtState();
            shL[static_cast<size_t>(q)].assign(kBlocks * 256u, 0.0f);
            shR[static_cast<size_t>(q)].assign(kBlocks * 256u, 0.0f);
            for (int b = 0; b < kBlocks; ++b) {
                for (int k = 0; k < 16; ++k) ambBuf[static_cast<size_t>(k)].fill(0.0f);
                if (b == 0) ambBuf[static_cast<size_t>(q)][0] = 1.0f;
                dec.processDual3OA(ambPtrs, dirPtrs, false,
                                   shL[static_cast<size_t>(q)].data() + b * 256u,
                                   shR[static_cast<size_t>(q)].data() + b * 256u,
                                   false);
            }
        }
        return CustomSofa3OADecoder::measure3OABs1770DiffuseEnergy(shL, shR, 48000);
    };

    // 2. MIT_KEMAR_normal_pinna.sofa: 3OA MagLS compile, LF ITD & HF ILD, MagLS HF fidelity vs raw SOFA,
    //    3OA Room Reflections, non-mono center-vocal late tail, and exact OBR 3-room BS.1770 loudness parity!
    {
        auto eng = std::make_unique<SpatialEngine>();
        eng->prepare(48000);
        const auto t0 = std::chrono::steady_clock::now();
        const auto lr = eng->loadCustomPinnaFromPath(mitPath.wstring());
        const double loadMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();

        // Measure OBR KU100 3OA reference BS.1770 energies for {Ambient, Direct, Reverberant}
        Obr3OAPool obrRef;
        obrRef.prepare(48000, 256);
        double obrE[3] = { 1.0, 1.0, 1.0 };
        {
            std::array<std::vector<float>, 16> shL, shR;
            std::array<std::array<float, 256>, 16> ambBuf{}, dirBuf{};
            const float* ambPtrs[16]{};
            const float* dirPtrs[16]{};
            for (int q = 0; q < 16; ++q) {
                ambPtrs[q] = ambBuf[static_cast<size_t>(q)].data();
                dirPtrs[q] = dirBuf[static_cast<size_t>(q)].data();
            }
            for (int r = 0; r < 3; ++r) {
                const RoomProfile rp = static_cast<RoomProfile>(r);
                constexpr int kBlks = 48;
                for (int q = 0; q < 16; ++q) {
                    obrRef.clearProfileState(rp);
                    shL[static_cast<size_t>(q)].assign(kBlks * 256u, 0.0f);
                    shR[static_cast<size_t>(q)].assign(kBlks * 256u, 0.0f);
                    for (int b = 0; b < kBlks; ++b) {
                        for (int k = 0; k < 16; ++k) ambBuf[static_cast<size_t>(k)].fill(0.0f);
                        if (b == 0) ambBuf[static_cast<size_t>(q)][0] = 1.0f;
                        obrRef.decode3OA(rp, ambPtrs,
                                         shL[static_cast<size_t>(q)].data() + b * 256u,
                                         shR[static_cast<size_t>(q)].data() + b * 256u, false);
                    }
                }
                obrE[r] = CustomSofa3OADecoder::measure3OABs1770DiffuseEnergy(shL, shR, 48000);
            }
        }

        auto& dec = eng->customSofa3OAMut();
        CustomSofa3OAMetrics mDir{}, mAmb{}, mRev{}, mAmbTrim{};
        const bool bDir = lr.ok && lr.supports3OA && dec.buildAndPublishSlot(RoomProfile::Direct, 1.0f, false, &mDir);

        std::vector<float> lP90, rP90, lM90, rM90, l0, r0;
        int pkL_p90 = 0, pkR_p90 = 0, pkL_m90 = 0, pkR_m90 = 0, pkL_0 = 0, pkR_0 = 0;
        int itdP90 = 0, itdM90 = 0, itd0 = 0;
        float ildP90 = 0.0f, ildM90 = 0.0f, ild0 = 0.0f;
        bool finP90 = false, finM90 = false, fin0 = false;
        if (bDir) {
            measure3OADirImpulse(dec, +90.0f, 0.0f, 8, lP90, rP90);
            measure3OADirImpulse(dec, -90.0f, 0.0f, 8, lM90, rM90);
            measure3OADirImpulse(dec,   0.0f, 0.0f, 8, l0, r0);
            analyzeImpulse(lP90, rP90, pkL_p90, pkR_p90, itdP90, ildP90, finP90);
            analyzeImpulse(lM90, rM90, pkL_m90, pkR_m90, itdM90, ildM90, finM90);
            analyzeImpulse(l0, r0, pkL_0, pkR_0, itd0, ild0, fin0);
        }

        // MagLS HF Diffuse Fidelity: compare 3OA MagLS (4-12 kHz vs 300-1500 Hz) against raw SOFA diffuse field!
        double hfDeltaDb = -99.0;
        double rawSofaHfTiltDb = 0.0;
        if (bDir) {
            // Measure true raw SOFA diffuse-field HF tilt across all measurements
            std::ifstream ifs(mitPath, std::ios::binary);
            std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
            ParsedSofaData parsed = parseSofaFromMemory(bytes.data(), bytes.size());
            if (parsed.ok) {
                constexpr int kN = 1024;
                std::vector<double> rawPow(kN / 2 + 1, 0.0);
                const size_t stride = std::max<size_t>(1u, parsed.shellMeas.size() / 96u);
                for (size_t i = 0; i < parsed.shellMeas.size(); i += stride) {
                    const size_t mi = parsed.shellMeas[i]->idx;
                    for (int ear = 0; ear < 2; ++ear) {
                        const float* ir = parsed.earIrPtr(mi, ear);
                        for (int bin = 1; bin <= kN / 2; ++bin) {
                            const double f = static_cast<double>(bin) * parsed.rawSr / kN;
                            if (f < 280.0 || f > 12500.0) continue;
                            double re = 0.0, im = 0.0;
                            const double w = -2.0 * double(kPi) * bin / kN;
                            for (size_t t = 0; t < std::min<size_t>(parsed.N, kN); ++t) {
                                re += ir[t] * std::cos(w * t);
                                im += ir[t] * std::sin(w * t);
                            }
                            rawPow[static_cast<size_t>(bin)] += re * re + im * im;
                        }
                    }
                }
                double rMid = 0.0, rHf = 0.0; int cM = 0, cH = 0;
                for (int bin = 1; bin <= kN / 2; ++bin) {
                    const double f = static_cast<double>(bin) * parsed.rawSr / kN;
                    if (f >= 300.0 && f <= 1500.0) { rMid += rawPow[static_cast<size_t>(bin)]; ++cM; }
                    else if (f >= 4000.0 && f <= 12000.0) { rHf += rawPow[static_cast<size_t>(bin)]; ++cH; }
                }
                rawSofaHfTiltDb = 10.0 * std::log10((rHf / std::max(1, cH) + 1e-18) / (rMid / std::max(1, cM) + 1e-18));
            }

            constexpr int kN = 1024;
            std::vector<double> powSpec(kN / 2 + 1, 0.0);
            std::array<std::array<float, 256>, 16> ambBuf{}, dirBuf{};
            const float* ambPtrs[16]{};
            const float* dirPtrs[16]{};
            for (int q = 0; q < 16; ++q) {
                ambPtrs[q] = ambBuf[static_cast<size_t>(q)].data();
                dirPtrs[q] = dirBuf[static_cast<size_t>(q)].data();
            }
            for (int q = 0; q < 16; ++q) {
                const int ord = (q == 0) ? 0 : (q < 4 ? 1 : (q < 9 ? 2 : 3));
                const double sn3dW = 1.0 / static_cast<double>(2 * ord + 1);
                dec.resetRtState();
                std::vector<float> iL(kN, 0.0f), iR(kN, 0.0f);
                for (int b = 0; b < 4; ++b) {
                    for (int k = 0; k < 16; ++k) ambBuf[static_cast<size_t>(k)].fill(0.0f);
                    if (b == 0) ambBuf[static_cast<size_t>(q)][0] = 1.0f;
                    dec.processDual3OA(ambPtrs, dirPtrs, false, iL.data() + b * 256, iR.data() + b * 256, false);
                }
                for (int bin = 1; bin <= kN / 2; ++bin) {
                    const double f = static_cast<double>(bin) * 48000.0 / kN;
                    if (f < 280.0 || f > 12500.0) continue;
                    double reL = 0, imL = 0, reR = 0, imR = 0;
                    const double w = -2.0 * double(kPi) * bin / kN;
                    for (int t = 0; t < kN; ++t) {
                        const double c = std::cos(w * t), s = std::sin(w * t);
                        reL += iL[static_cast<size_t>(t)] * c; imL += iL[static_cast<size_t>(t)] * s;
                        reR += iR[static_cast<size_t>(t)] * c; imR += iR[static_cast<size_t>(t)] * s;
                    }
                    powSpec[static_cast<size_t>(bin)] += sn3dW * (reL * reL + imL * imL + reR * reR + imR * imR);
                }
            }
            double sumMid = 0.0, sumHf = 0.0;
            int cntMid = 0, cntHf = 0;
            for (int bin = 1; bin <= kN / 2; ++bin) {
                const double f = static_cast<double>(bin) * 48000.0 / kN;
                if (f >= 300.0 && f <= 1500.0) { sumMid += powSpec[static_cast<size_t>(bin)]; ++cntMid; }
                else if (f >= 4000.0 && f <= 12000.0) { sumHf += powSpec[static_cast<size_t>(bin)]; ++cntHf; }
            }
            hfDeltaDb = 10.0 * std::log10((sumHf / std::max(1, cntHf) + 1e-18) /
                                          (sumMid / std::max(1, cntMid) + 1e-18));
        }
        const double magLsHfErrDb = hfDeltaDb - rawSofaHfTiltDb;

        const double eDir = bDir ? measure3OADiffuseBs1770(dec) : 0.0;

        // 3OA Room Reflections: Ambient, Reverberant, Ambient 35% Decay + Non-Mono 0-deg Late Tail!
        const bool bAmb = bDir && dec.buildAndPublishSlot(RoomProfile::Ambient, 1.0f, true, &mAmb);
        const double eAmb = bAmb ? measure3OADiffuseBs1770(dec) : 0.0;
        std::vector<float> amb0L, amb0R;
        double ambTailRelDb = -99.0, ambIaccLate = 1.0;
        if (bAmb) {
            measure3OADirImpulse(dec, 0.0f, 0.0f, 48, amb0L, amb0R);
            int pk0L = 0, pk0R = 0, i0 = 0; float d0 = 0.0f; bool f0 = false;
            analyzeImpulse(amb0L, amb0R, pk0L, pk0R, i0, d0, f0);
            const size_t tStart = static_cast<size_t>(std::max(pk0L, pk0R)) + 1152u; // +24 ms after direct peak
            double eDirect = 0.0, eTailL = 0.0, eTailR = 0.0, cross = 0.0;
            for (size_t i = 0; i < std::min(tStart, amb0L.size()); ++i) {
                eDirect += double(amb0L[i]) * amb0L[i] + double(amb0R[i]) * amb0R[i];
            }
            for (size_t i = tStart; i < amb0L.size(); ++i) {
                eTailL += double(amb0L[i]) * amb0L[i];
                eTailR += double(amb0R[i]) * amb0R[i];
                cross  += double(amb0L[i]) * amb0R[i];
            }
            ambTailRelDb = 10.0 * std::log10((eTailL + eTailR + 1e-18) / (eDirect + 1e-18));
            ambIaccLate = std::abs(cross) / std::sqrt(std::max(eTailL * eTailR, 1e-24));
        }

        const bool bAmbTrim = bDir && dec.buildAndPublishSlot(RoomProfile::Ambient, 0.35f, true, &mAmbTrim);
        const double eAmbTrim = bAmbTrim ? measure3OADiffuseBs1770(dec) : 0.0;

        const bool bRev = bDir && dec.buildAndPublishSlot(RoomProfile::Reverberant, 1.0f, true, &mRev);
        const double eRev = bRev ? measure3OADiffuseBs1770(dec) : 0.0;
        std::vector<float> rev0L, rev0R;
        double revTailRelDb = -99.0, revIaccLate = 1.0;
        if (bRev) {
            measure3OADirImpulse(dec, 0.0f, 0.0f, 64, rev0L, rev0R);
            int pk0L = 0, pk0R = 0, i0 = 0; float d0 = 0.0f; bool f0 = false;
            analyzeImpulse(rev0L, rev0R, pk0L, pk0R, i0, d0, f0);
            const size_t tStart = static_cast<size_t>(std::max(pk0L, pk0R)) + 1152u;
            double eDirect = 0.0, eTailL = 0.0, eTailR = 0.0, cross = 0.0;
            for (size_t i = 0; i < std::min(tStart, rev0L.size()); ++i) {
                eDirect += double(rev0L[i]) * rev0L[i] + double(rev0R[i]) * rev0R[i];
            }
            for (size_t i = tStart; i < rev0L.size(); ++i) {
                eTailL += double(rev0L[i]) * rev0L[i];
                eTailR += double(rev0R[i]) * rev0R[i];
                cross  += double(rev0L[i]) * rev0R[i];
            }
            revTailRelDb = 10.0 * std::log10((eTailL + eTailR + 1e-18) / (eDirect + 1e-18));
            revIaccLate = std::abs(cross) / std::sqrt(std::max(eTailL * eTailR, 1e-24));
        }

        // Exact BS.1770 loudness parity against OBR KU100 in EVERY room (Ambient / Direct / Reverberant) + Decay 35%!
        const double dDirVsObrDb  = 10.0 * std::log10((eDir + 1e-18) / (obrE[static_cast<int>(RoomProfile::Direct)] + 1e-18));
        const double dAmbVsObrDb  = 10.0 * std::log10((eAmb + 1e-18) / (obrE[static_cast<int>(RoomProfile::Ambient)] + 1e-18));
        const double dRevVsObrDb  = 10.0 * std::log10((eRev + 1e-18) / (obrE[static_cast<int>(RoomProfile::Reverberant)] + 1e-18));
        const double dTrimAmbDb   = 10.0 * std::log10((eAmbTrim + 1e-18) / (eAmb + 1e-18));

        CHECK(lr.ok && lr.isSofaFile && lr.supports3OA && mDir.sphereCoveragePct >= 75.0f && loadMs < 1500.0 &&
              bDir && finP90 && finM90 && fin0 &&
              itdP90 >= 18 && itdP90 <= 46 && ildP90 > 5.0f &&
              itdM90 <= -18 && itdM90 >= -46 && ildM90 < -5.0f &&
              std::abs(itd0) <= 3 && std::abs(ild0) < 1.5f &&
              std::abs(magLsHfErrDb) < 2.0 &&
              bAmb && bRev && bAmbTrim &&
              mDir.roomActiveTaps < mAmb.roomActiveTaps && mAmb.roomActiveTaps < mRev.roomActiveTaps &&
              mAmbTrim.roomActiveTaps <= mAmb.roomActiveTaps &&
              ambTailRelDb > -42.0 && revTailRelDb > ambTailRelDb &&
              ambIaccLate < 0.45 && revIaccLate < 0.45 &&
              std::abs(dDirVsObrDb) < 0.6 && std::abs(dAmbVsObrDb) < 0.6 &&
              std::abs(dRevVsObrDb) < 0.6 && std::abs(dTrimAmbDb) < 0.6,
              "MIT_KEMAR 3OA MagLS+Room: load=%.1fms cov=%.0f%% +90(lfITD=%+d ILD=%+.1fdB) -90(lfITD=%+d ILD=%+.1fdB) 0(ITD=%d ILD=%.2f) "
              "HF(3OA=%+.1f raw=%+.1f err=%+.2fdB) taps(D=%d A=%d R=%d T35=%d) tail0(A=%.1fdB/IACC=%.2f R=%.1fdB/IACC=%.2f) "
              "vsOBR(D=%+.2f A=%+.2f R=%+.2f T35=%+.2f)",
              loadMs, mDir.sphereCoveragePct, itdP90, ildP90, itdM90, ildM90, itd0, ild0,
              hfDeltaDb, rawSofaHfTiltDb, magLsHfErrDb,
              mDir.roomActiveTaps, mAmb.roomActiveTaps, mRev.roomActiveTaps, mAmbTrim.roomActiveTaps,
              ambTailRelDb, ambIaccLate, revTailRelDb, revIaccLate,
              dDirVsObrDb, dAmbVsObrDb, dRevVsObrDb, dTrimAmbDb);
    }

    // 3. CIPIC_subject_003_hrir_final_itdInDelayField.sofa: 3OA Data.Delay scaling + head-centered LF ITD & HF ILD!
    {
        auto eng = std::make_unique<SpatialEngine>();
        eng->prepare(48000);
        const auto lr = eng->loadCustomPinnaFromPath(cipicDelayPath.wstring());
        auto& dec = eng->customSofa3OAMut();
        const bool bDir = lr.ok && lr.supports3OA && dec.buildAndPublishSlot(RoomProfile::Direct, 1.0f, false);
        std::vector<float> lP90, rP90, lM90, rM90;
        int pkL_p = 0, pkR_p = 0, pkL_m = 0, pkR_m = 0;
        int itdP = 0, itdM = 0;
        float ildP = 0.0f, ildM = 0.0f;
        bool finP = false, finM = false;
        if (bDir) {
            measure3OADirImpulse(dec, +90.0f, 0.0f, 8, lP90, rP90);
            measure3OADirImpulse(dec, -90.0f, 0.0f, 8, lM90, rM90);
            analyzeImpulse(lP90, rP90, pkL_p, pkR_p, itdP, ildP, finP);
            analyzeImpulse(lM90, rM90, pkL_m, pkR_m, itdM, ildM, finM);
        }
        CHECK(lr.ok && lr.supports3OA && bDir && finP && finM &&
              itdP >= 18 && itdP <= 48 && ildP > 5.0f &&
              itdM <= -18 && itdM >= -48 && ildM < -5.0f,
              "CIPIC itdInDelayField 3OA MagLS: +90(lfITD=%+d ILD=%+.1fdB) -90(lfITD=%+d ILD=%+.1fdB)",
              itdP, ildP, itdM, ildM);
    }

    // 4. Full SpatialEngine Integration: WideStage3OA + Workshop + Radar Audition + 0 RT Allocs + 0.000e+00 OBR Parity!
    {
        auto engRef = std::make_unique<SpatialEngine>();
        auto engTest = std::make_unique<SpatialEngine>();
        engRef->prepare(48000);
        engTest->prepare(48000);

        const auto lr = engTest->loadCustomPinnaFromPath(mitPath.wstring());
        const bool bDisc = lr.ok && engTest->discreteConvolverMut().buildAndPublishSlot(
            PinnaProfileId::CustomWav, RoomProfile::Ambient, 0.80f, true);
        const bool b3OA = lr.ok && lr.supports3OA && engTest->customSofa3OAMut().buildAndPublishSlot(
            RoomProfile::Ambient, 0.80f, true);

        static constexpr const char* kSimpleWsScript = R"SSFX(-- @ssfx: 1.0
-- @title: Phase2 Test Orb
function update(t, dt, meter, out)
    out.add("C", 90.0, 15.0, 1.0, { room = 0.5 })
end
)SSFX";
        const auto wsRefRes = engRef->compileAndPublishWorkshopScript(kSimpleWsScript);
        const auto wsTestRes = engTest->compileAndPublishWorkshopScript(kSimpleWsScript);

        SpatialParams p3OA{};
        p3OA.spatialEnabled = true;
        p3OA.engineMode = EngineMode::WideStage3OA;
        p3OA.roomProfile = RoomProfile::Ambient;
        p3OA.pinnaProfileId = static_cast<int>(PinnaProfileId::CustomWav);
        p3OA.pinnaDecayPct = 0.80f;
        p3OA.pinnaEarlyRefEnabled = true;
        engTest->publishParams(p3OA);

        std::array<float, 256> inL{}, inR{}, oL{}, oR{};
        constexpr float kTwoPi = 6.28318530717958647692f;
        bool allFinite = true;
        double e3OA = 0.0, eWsL = 0.0, eWsR = 0.0, eAud = 0.0;

        g_rtAllocCount = 0;
        g_forbidRtAlloc = true;

        // 4a. WideStage3OA with 3D SOFA
        for (int b = 0; b < 30; ++b) {
            for (int i = 0; i < 256; ++i) {
                const float t = static_cast<float>(b * 256 + i) / 48000.0f;
                inL[i] = 0.22f * std::sin(kTwoPi * 440.0f * t) + 0.12f * std::sin(kTwoPi * 1800.0f * t);
                inR[i] = 0.16f * std::sin(kTwoPi * 660.0f * t) + 0.12f * std::sin(kTwoPi * 2400.0f * t);
            }
            engTest->processStereoBlock(inL.data(), inR.data(), oL.data(), oR.data());
            for (int i = 0; i < 256; ++i) {
                if (!std::isfinite(oL[i]) || !std::isfinite(oR[i])) allFinite = false;
                e3OA += double(oL[i]) * oL[i] + double(oR[i]) * oR[i];
            }
        }
        const int active3OA_WS = engTest->meters().activeCustom3OA.load();
        const int activeDisc_WS = engTest->meters().activePinnaDiscrete.load();

        // 4b. Spatial Workshop with 3D SOFA (+90 deg orb with 1k+3k musical tone -> strong L > R head-shadow!)
        SpatialParams pWs = p3OA;
        pWs.workshopEnabled = true;
        engTest->publishParams(pWs);
        for (int b = 0; b < 30; ++b) {
            for (int i = 0; i < 256; ++i) {
                const float t = static_cast<float>(b * 256 + i) / 48000.0f;
                const float s = 0.14f * std::sin(kTwoPi * 1000.0f * t) + 0.18f * std::sin(kTwoPi * 3000.0f * t);
                inL[i] = s; inR[i] = s;
            }
            engTest->processStereoBlock(inL.data(), inR.data(), oL.data(), oR.data());
            if (b >= 10) {
                for (int i = 0; i < 256; ++i) {
                    if (!std::isfinite(oL[i]) || !std::isfinite(oR[i])) allFinite = false;
                    eWsL += double(oL[i]) * oL[i];
                    eWsR += double(oR[i]) * oR[i];
                }
            }
        }
        const int active3OA_Wksp = engTest->meters().activeCustom3OA.load();

        // 4c. Radar Audition with 3D SOFA (silence input + click SL speaker 6 -> audible left-biased burst!)
        engTest->publishParams(p3OA);
        engTest->radarAuditionMut().triggerSpeaker(6); // SL (+90 deg)
        inL.fill(0.0f); inR.fill(0.0f);
        for (int b = 0; b < 16; ++b) {
            engTest->processStereoBlock(inL.data(), inR.data(), oL.data(), oR.data());
            for (int i = 0; i < 256; ++i) {
                if (!std::isfinite(oL[i]) || !std::isfinite(oR[i])) allFinite = false;
                eAud += double(oL[i]) * oL[i] + double(oR[i]) * oR[i];
            }
        }
        engTest->radarAuditionMut().cancel();

        // 4d. Hot-switch back to ObrDefault under g_forbidRtAlloc = true
        SpatialParams pDef{};
        pDef.spatialEnabled = true;
        pDef.engineMode = EngineMode::WideStage3OA;
        pDef.roomProfile = RoomProfile::Ambient;
        pDef.pinnaProfileId = static_cast<int>(PinnaProfileId::ObrDefault);
        engTest->publishParams(pDef);
        for (int b = 0; b < 16; ++b) {
            for (int i = 0; i < 256; ++i) {
                const float t = static_cast<float>(b * 256 + i) / 48000.0f;
                inL[i] = 0.2f * std::sin(kTwoPi * 440.0f * t);
                inR[i] = 0.2f * std::sin(kTwoPi * 660.0f * t);
            }
            engTest->processStereoBlock(inL.data(), inR.data(), oL.data(), oR.data());
            for (int i = 0; i < 256; ++i) {
                if (!std::isfinite(oL[i]) || !std::isfinite(oR[i])) allFinite = false;
            }
        }
        g_forbidRtAlloc = false;
        const int rtAllocs = g_rtAllocCount;
        const int active3OA_AfterOff = engTest->meters().activeCustom3OA.load();

        // Clear custom pinna and check BIT-EXACT 0.000e+00 OBR parity across WideStage3OA, Native 7.1, AND Workshop!
        engTest->clearCustomPinna();
        engRef->publishParams(pDef);
        engTest->publishParams(pDef);
        engRef->reset();
        engTest->reset();
        float maxDiff20 = 0.0f, maxDiff71 = 0.0f, maxDiffWs = 0.0f;
        std::array<float, 256> refL{}, refR{};
        for (int b = 0; b < 24; ++b) {
            for (int i = 0; i < 256; ++i) {
                const float t = static_cast<float>(b * 256 + i) / 48000.0f;
                inL[i] = 0.25f * std::sin(kTwoPi * 440.0f * t) + 0.1f * std::sin(kTwoPi * 2600.0f * t);
                inR[i] = 0.25f * std::sin(kTwoPi * 660.0f * t) + 0.1f * std::sin(kTwoPi * 3100.0f * t);
            }
            engRef->processStereoBlock(inL.data(), inR.data(), refL.data(), refR.data());
            engTest->processStereoBlock(inL.data(), inR.data(), oL.data(), oR.data());
            for (int i = 0; i < 256; ++i) {
                maxDiff20 = std::max(maxDiff20, std::abs(refL[i] - oL[i]));
                maxDiff20 = std::max(maxDiff20, std::abs(refR[i] - oR[i]));
            }
        }

        // Native 7.1 OBR parity
        std::array<std::array<float, 256>, 8> in71{};
        const float* in71Ptrs[8] = {
            in71[0].data(), in71[1].data(), in71[2].data(), in71[3].data(),
            in71[4].data(), in71[5].data(), in71[6].data(), in71[7].data()
        };
        float* ref2Ptrs[2] = { refL.data(), refR.data() };
        float* out2Ptrs[2] = { oL.data(), oR.data() };
        engRef->reset();
        engTest->reset();
        for (int b = 0; b < 24; ++b) {
            for (auto& ch : in71) ch.fill(0.0f);
            for (int i = 0; i < 256; ++i) {
                const float t = static_cast<float>(b * 256 + i) / 48000.0f;
                in71[0][i] = 0.2f * std::sin(kTwoPi * 500.0f * t);
                in71[6][i] = 0.2f * std::sin(kTwoPi * 1100.0f * t);
                in71[7][i] = 0.2f * std::sin(kTwoPi * 1300.0f * t);
            }
            engRef->processBlock(in71Ptrs, 8, ref2Ptrs, 2);
            engTest->processBlock(in71Ptrs, 8, out2Ptrs, 2);
            for (int i = 0; i < 256; ++i) {
                maxDiff71 = std::max(maxDiff71, std::abs(refL[i] - oL[i]));
                maxDiff71 = std::max(maxDiff71, std::abs(refR[i] - oR[i]));
            }
        }

        // Workshop OBR bit-exact parity (fresh engine that loaded+built+cleared 3D SOFA vs untouched reference)
        auto engWsRef = std::make_unique<SpatialEngine>();
        auto engWsTest = std::make_unique<SpatialEngine>();
        engWsRef->prepare(48000);
        engWsTest->prepare(48000);
        const auto lrWs = engWsTest->loadCustomPinnaFromPath(mitPath.wstring());
        if (lrWs.ok && lrWs.supports3OA) {
            engWsTest->customSofa3OAMut().buildAndPublishSlot(RoomProfile::Ambient, 0.80f, true);
        }
        engWsTest->clearCustomPinna();
        SpatialParams pWsDef = pDef;
        pWsDef.workshopEnabled = true;
        engWsRef->compileAndPublishWorkshopScript(kSimpleWsScript);
        engWsTest->compileAndPublishWorkshopScript(kSimpleWsScript);
        engWsRef->publishParams(pWsDef);
        engWsTest->publishParams(pWsDef);
        engWsRef->reset();
        engWsTest->reset();
        for (int b = 0; b < 24; ++b) {
            for (int i = 0; i < 256; ++i) {
                const float t = static_cast<float>(b * 256 + i) / 48000.0f;
                const float s = 0.22f * std::sin(kTwoPi * 880.0f * t);
                inL[i] = s; inR[i] = s;
            }
            engWsRef->processStereoBlock(inL.data(), inR.data(), refL.data(), refR.data());
            engWsTest->processStereoBlock(inL.data(), inR.data(), oL.data(), oR.data());
            for (int i = 0; i < 256; ++i) {
                maxDiffWs = std::max(maxDiffWs, std::abs(refL[i] - oL[i]));
                maxDiffWs = std::max(maxDiffWs, std::abs(refR[i] - oR[i]));
            }
        }

        CHECK(bDisc && b3OA && wsRefRes.ok && wsTestRes.ok && allFinite && rtAllocs == 0 &&
              e3OA > 1.0 && eWsL > eWsR * 1.4 && eAud > 0.01 &&
              active3OA_WS == 1 && activeDisc_WS == 0 && active3OA_Wksp == 1 && active3OA_AfterOff == 0 &&
              maxDiff20 == 0.0f && maxDiff71 == 0.0f && maxDiffWs == 0.0f,
              "SpatialEngine Phase 2 (3OA+Workshop+Audition+OBR Parity): rtAllocs=%d 3oa(ws=%d wk=%d off=%d) "
              "wsL/R=%.2f audE=%.3f parity(20=%.3e 71=%.3e ws=%.3e)",
              rtAllocs, active3OA_WS, active3OA_Wksp, active3OA_AfterOff,
              eWsL / std::max(eWsR, 1e-12), eAud, maxDiff20, maxDiff71, maxDiffWs);
    }
#endif

    // 5. Optional extended 44-file corpus 3OA MagLS sweep (SPATIAL_SOFA_EXTRA_CORPUS_DIR)
    if (const char* extraDir = std::getenv("SPATIAL_SOFA_EXTRA_CORPUS_DIR"); extraDir && *extraDir) {
        std::printf("  [INFO] Running Phase 2 3OA MagLS corpus sweep in %s\n", extraDir);
        auto eng = std::make_unique<SpatialEngine>();
        eng->prepare(48000);
        int ok3OA = 0, bad3OA = 0;
        bool quHorizontalFallbackOk = false;
        bool dense41kFastOk = false;
        std::vector<std::filesystem::path> files;
        for (const auto& ent : std::filesystem::directory_iterator(extraDir)) {
            if (ent.is_regular_file() && ent.path().extension() == ".sofa") files.push_back(ent.path());
        }
        std::sort(files.begin(), files.end());
        for (const auto& f : files) {
            const std::string fname = f.filename().string();
            if (fname.rfind("fail-issue-", 0) == 0) continue;
            const auto t0 = std::chrono::steady_clock::now();
            const auto lr = eng->loadCustomPinnaFromPath(f.wstring());
            const double loadMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
            if (!lr.ok) continue;
            if (fname.find("TU-Berlin_QU_KEMAR") != std::string::npos) {
                quHorizontalFallbackOk = !lr.supports3OA;
            }
            if (lr.supports3OA) {
                CustomSofa3OAMetrics m{};
                const bool built = eng->customSofa3OAMut().buildAndPublishSlot(RoomProfile::Ambient, 0.75f, true, &m);
                if (!built || m.roomActiveTaps <= 0) ++bad3OA;
                else ++ok3OA;
                if (fname.find("latTestAziBeRTA_Resamp1_Fran") != std::string::npos) {
                    dense41kFastOk = built && (loadMs < 1500.0);
                }
                std::printf("    [3OA OK]   %-52s M=%5d cov=%3.0f%% load=%6.1fms taps=%d\n",
                            fname.c_str(), lr.sofaMeasurements, m.sphereCoveragePct, loadMs, m.roomActiveTaps);
            } else {
                std::printf("    [DISC-7.1] %-52s M=%5d load=%6.1fms (graceful discrete fallback)\n",
                            fname.c_str(), lr.sofaMeasurements, loadMs);
            }
        }
        CHECK(ok3OA >= 6 && bad3OA == 0 && quHorizontalFallbackOk && dense41kFastOk,
              "Extended corpus 3OA sweep: ok3OA=%d bad3OA=%d quHorizFallback=%d dense41kFast=%d",
              ok3OA, bad3OA, quHorizontalFallbackOk ? 1 : 0, dense41kFastOk ? 1 : 0);
    }
}

static void testV16UnifiedEqMasterAndCombinedPreamp() {
    std::printf("\n=== Test 29: Unified EQ Master Bypass, Joint Auto-Preamp & Clinical Test Isolation ===\n");

    // 1. computeCombinedPeqPreampBreakdown: 0-ULP single-bank parity + exact joint cancellation
    {
        PeqBandSpec flv[2] = {
            { true, 0, 1000.0f, +6.0f, 1.41f },
            { true, 1,  100.0f, +3.0f, 0.71f }
        };
        PeqBandSpec hp[2] = {
            { true, 0, 1000.0f, -6.0f, 1.41f },
            { true, 1,  100.0f, -3.0f, 0.71f }
        };
        float aFlvOnly = 0.0f, tFlvOnly = 0.0f, aFlvComb = 0.0f, tFlvComb = 0.0f;
        EqBank::computePeqSlotsPreampBreakdown(flv, 2, 1.0f, +1.5f, 48000.0, aFlvOnly, tFlvOnly);
        EqBank::computeCombinedPeqPreampBreakdown(flv, 2, 1.0f, nullptr, 0, 0.0f, +1.5f, 48000.0, aFlvComb, tFlvComb);

        float aHpOnly = 0.0f, tHpOnly = 0.0f, aHpComb = 0.0f, tHpComb = 0.0f;
        EqBank::computePeqSlotsPreampBreakdown(hp, 2, 1.0f, -2.0f, 48000.0, aHpOnly, tHpOnly);
        EqBank::computeCombinedPeqPreampBreakdown(nullptr, 0, 0.0f, hp, 2, 1.0f, -2.0f, 48000.0, aHpComb, tHpComb);

        float aJoint = 0.0f, tJoint = 0.0f;
        EqBank::computeCombinedPeqPreampBreakdown(flv, 2, 1.0f, hp, 2, 1.0f, 0.0f, 48000.0, aJoint, tJoint);

        CHECK(aFlvOnly == aFlvComb && tFlvOnly == tFlvComb &&
              aHpOnly == aHpComb && tHpOnly == tHpComb &&
              std::abs(aJoint) < 0.05f && std::abs(tJoint) < 0.05f,
              "Combined Auto-Preamp 0-ULP parity & joint cancellation: flv(%.4f vs %.4f) hp(%.4f vs %.4f) joint=%.4fdB",
              aFlvOnly, aFlvComb, aHpOnly, aHpComb, aJoint);
    }

    // 2. eqMasterBypass=true -> exact 0.000e+00 bypass of BOTH hpCalEq & flavorEq, 0 RT allocs
    {
        auto engBypP = std::make_unique<SpatialEngine>();
        auto engDryP = std::make_unique<SpatialEngine>();
        auto& engByp = *engBypP;
        auto& engDry = *engDryP;
        engByp.prepare(48000);
        engDry.prepare(48000);

        SpatialParams pDry{};
        pDry.spatialEnabled = false;
        pDry.flavorEqEnabled = false;
        pDry.hpCalEqEnabled = false;
        pDry.eqMasterBypass = false;
        engDry.publishParams(pDry);

        SpatialParams pByp = pDry;
        pByp.eqMasterBypass = true;
        pByp.flavorEqEnabled = true;
        pByp.flavorPeqCount = 1;
        pByp.flavorPeq[0] = { true, 0, 250.0f, +6.0f, 1.2f };
        pByp.flavorUserPreampDb = +3.5f;
        pByp.hpCalEqEnabled = true;
        pByp.hpCalPeqCount = 1;
        pByp.hpCalPeq[0] = { true, 0, 1000.0f, +6.0f, 1.41f };
        engByp.publishParams(pByp);

        std::array<float, 256> iL{}, iR{}, oLB{}, oRB{}, oLD{}, oRD{};
        g_rtAllocCount = 0;
        g_forbidRtAlloc = true;
        float maxDiff = 0.0f;
        for (int b = 0; b < 24; ++b) {
            for (int i = 0; i < 256; ++i) {
                const float t = static_cast<float>(b * 256 + i) / 48000.0f;
                const float s = 0.25f * std::sin(2.0f * kPi * 1000.0f * t) + 0.15f * std::sin(2.0f * kPi * 250.0f * t);
                iL[static_cast<size_t>(i)] = s;
                iR[static_cast<size_t>(i)] = s;
            }
            engByp.processStereoBlock(iL.data(), iR.data(), oLB.data(), oRB.data());
            engDry.processStereoBlock(iL.data(), iR.data(), oLD.data(), oRD.data());
            if (b >= 8) {
                for (int i = 0; i < 256; ++i) {
                    maxDiff = std::max(maxDiff, std::abs(oLB[static_cast<size_t>(i)] - oLD[static_cast<size_t>(i)]));
                    maxDiff = std::max(maxDiff, std::abs(oRB[static_cast<size_t>(i)] - oRD[static_cast<size_t>(i)]));
                }
            }
        }
        g_forbidRtAlloc = false;
        const int rtAllocs = g_rtAllocCount;
        CHECK(maxDiff == 0.0f && rtAllocs == 0,
              "eqMasterBypass=true bit-exact dual-layer bypass: maxDiff=%.3e rtAllocs=%d", maxDiff, rtAllocs);
    }

    // 3. Zero double-preamp spike & 0 RT allocs across HP+Flavor -> Flavor -> Master OFF -> ON transitions
    {
        auto engP = std::make_unique<SpatialEngine>();
        auto& eng = *engP;
        eng.prepare(48000);
        SpatialParams p{};
        p.spatialEnabled = false;
        p.flavorEqEnabled = true;
        p.flavorPeqCount = 1;
        p.flavorPeq[0] = { true, 0, 1000.0f, +6.0f, 1.41f };
        p.hpCalEqEnabled = true;
        p.hpCalPeqCount = 1;
        p.hpCalPeq[0] = { true, 0, 1000.0f, +6.0f, 1.41f };
        p.eqMasterBypass = false;
        eng.publishParams(p);

        std::array<float, 256> iL{}, iR{}, oL{}, oR{};
        auto runBlk = [&](int b) {
            for (int i = 0; i < 256; ++i) {
                const float t = static_cast<float>(b * 256 + i) / 48000.0f;
                const float s = 0.20f * std::sin(2.0f * kPi * 1000.0f * t);
                iL[static_cast<size_t>(i)] = s;
                iR[static_cast<size_t>(i)] = s;
            }
            eng.processStereoBlock(iL.data(), iR.data(), oL.data(), oR.data());
        };
        for (int b = 0; b < 20; ++b) runBlk(b);

        g_rtAllocCount = 0;
        g_forbidRtAlloc = true;
        float maxPeak = 0.0f;
        bool allFinite = true;
        for (int b = 20; b < 50; ++b) {
            if (b == 20) { p.hpCalEqEnabled = false; eng.publishParams(p); }
            if (b == 30) { p.eqMasterBypass = true;  eng.publishParams(p); }
            if (b == 40) { p.eqMasterBypass = false; p.hpCalEqEnabled = true; eng.publishParams(p); }
            runBlk(b);
            for (float v : oL) {
                if (!std::isfinite(v)) allFinite = false;
                maxPeak = std::max(maxPeak, std::abs(v));
            }
        }
        g_forbidRtAlloc = false;
        const int rtAllocs = g_rtAllocCount;
        CHECK(allFinite && rtAllocs == 0 && maxPeak < 0.45f,
              "Unified post-EQ preamp transitions (0 spike, 0 RT alloc): peak=%.3f (<0.45) finite=%d allocs=%d",
              maxPeak, allFinite ? 1 : 0, rtAllocs);
    }

    // 4. Clinical Hearing Test isolation from flavorEq & flavorUserPreampDb (including 20 ms fadeout after stopImmediate!)
    {
        auto engFlavP = std::make_unique<SpatialEngine>();
        auto engRefP = std::make_unique<SpatialEngine>();
        auto& engFlav = *engFlavP;
        auto& engRef = *engRefP;
        engFlav.prepare(48000);
        engRef.prepare(48000);

        SpatialParams pRef{};
        pRef.spatialEnabled = false;
        pRef.flavorEqEnabled = false;
        pRef.hpCalEqEnabled = false;
        engRef.publishParams(pRef);

        SpatialParams pFlav = pRef;
        pFlav.flavorEqEnabled = true;
        pFlav.flavorPeqCount = 1;
        pFlav.flavorPeq[0] = { true, 0, 1000.0f, +9.0f, 1.4f };
        pFlav.flavorUserPreampDb = +6.0f;
        engFlav.publishParams(pFlav);

        std::array<float, 256> z{}, oLF{}, oRF{}, oLR{}, oRR{};
        float maxDiff = 0.0f;
        for (int b = 0; b < 20; ++b) {
            if (b < 12) {
                engFlav.hearingTestMut().keepAlive(HearingTestMode::ReferenceNoise, 3, 1000.0f, -19.0f, 0.0f);
                engRef.hearingTestMut().keepAlive(HearingTestMode::ReferenceNoise, 3, 1000.0f, -19.0f, 0.0f);
            } else if (b == 12) {
                engFlav.hearingTestMut().stopImmediate();
                engRef.hearingTestMut().stopImmediate();
            }
            engFlav.processStereoBlock(z.data(), z.data(), oLF.data(), oRF.data());
            engRef.processStereoBlock(z.data(), z.data(), oLR.data(), oRR.data());
            for (int i = 0; i < 256; ++i) {
                maxDiff = std::max(maxDiff, std::abs(oLF[static_cast<size_t>(i)] - oLR[static_cast<size_t>(i)]));
                maxDiff = std::max(maxDiff, std::abs(oRF[static_cast<size_t>(i)] - oRR[static_cast<size_t>(i)]));
            }
        }
        CHECK(maxDiff == 0.0f,
              "Clinical Hearing Test & 20ms fadeout bit-exact isolation from flavorEq/Preamp: maxDiff=%.3e", maxDiff);
    }

    // 5. v17 Unified Auto-Loudness toggle (eqAutoLoudnessEnabled=false on Flavor-only, 0-band HP-only, HP+Flavor)
    //    AND Clinical audiometry immunity (always preserves Headphone AutoEq equal-loudness & ignores user Preamp!)
    {
        // 5a: 0-band HD 650 headphone-only manual Preamp (-3.0 dB) with eqAutoLoudnessEnabled=false
        auto engHp0P = std::make_unique<SpatialEngine>();
        auto engDryP = std::make_unique<SpatialEngine>();
        auto& engHp0 = *engHp0P;
        auto& engDry = *engDryP;
        engHp0.prepare(48000);
        engDry.prepare(48000);
        SpatialParams pDry{};
        pDry.spatialEnabled = false;
        pDry.flavorEqEnabled = false;
        pDry.hpCalEqEnabled = false;
        engDry.publishParams(pDry);

        SpatialParams pHp0 = pDry;
        pHp0.hpCalEqEnabled = true;
        pHp0.hpCalPeqCount = 0; // e.g., HD 650 matched to HD 650 target (0 PEQ bands)
        pHp0.flavorEqEnabled = false;
        pHp0.eqAutoLoudnessEnabled = false;
        pHp0.flavorUserPreampDb = -3.0f;
        engHp0.publishParams(pHp0);

        std::array<float, 256> iL{}, iR{}, oL{}, oR{}, oDL{}, oDR{};
        double rmsHp = 0.0, rmsDry = 0.0;
        g_rtAllocCount = 0;
        g_forbidRtAlloc = true;
        for (int b = 0; b < 24; ++b) {
            for (int i = 0; i < 256; ++i) {
                const float t = static_cast<float>(b * 256 + i) / 48000.0f;
                const float s = 0.25f * std::sin(2.0f * kPi * 1000.0f * t);
                iL[static_cast<size_t>(i)] = s;
                iR[static_cast<size_t>(i)] = s;
            }
            engHp0.processStereoBlock(iL.data(), iR.data(), oL.data(), oR.data());
            engDry.processStereoBlock(iL.data(), iR.data(), oDL.data(), oDR.data());
            if (b >= 12) {
                for (int i = 0; i < 256; ++i) {
                    rmsHp  += static_cast<double>(oL[static_cast<size_t>(i)]) * oL[static_cast<size_t>(i)];
                    rmsDry += static_cast<double>(oDL[static_cast<size_t>(i)]) * oDL[static_cast<size_t>(i)];
                }
            }
        }
        g_forbidRtAlloc = false;
        const double hp0GainDb = 10.0 * std::log10((rmsHp + 1e-18) / (rmsDry + 1e-18));
        CHECK(std::abs(hp0GainDb - (-3.0)) < 0.08 && g_rtAllocCount == 0,
              "0-band HP-only manual Preamp (-3.0 dB) applies cleanly (0 RT alloc): measured=%.3f dB allocs=%d",
              hp0GainDb, g_rtAllocCount);

        // 5b: Flavor-only (+6 dB @ 1 kHz) + eqAutoLoudnessEnabled=false + manual Preamp -3.0 dB => net +3.0 dB @ 1 kHz
        auto engManP = std::make_unique<SpatialEngine>();
        auto& engMan = *engManP;
        engMan.prepare(48000);
        SpatialParams pMan = pDry;
        pMan.flavorEqEnabled = true;
        pMan.flavorPeqCount = 1;
        pMan.flavorPeq[0] = { true, 0, 1000.0f, +6.0f, 1.41f };
        pMan.eqAutoLoudnessEnabled = false;
        pMan.flavorUserPreampDb = -3.0f;
        engMan.publishParams(pMan);

        g_rtAllocCount = 0;
        g_forbidRtAlloc = true;
        for (int b = 0; b < 32; ++b) {
            for (int i = 0; i < 256; ++i) {
                const float t = static_cast<float>(b * 256 + i) / 48000.0f;
                const float s = 0.15f * std::sin(2.0f * kPi * 1000.0f * t);
                iL[static_cast<size_t>(i)] = s;
                iR[static_cast<size_t>(i)] = s;
            }
            engMan.processStereoBlock(iL.data(), iR.data(), oL.data(), oR.data());
            if (b == 24) {
                // Toggle Auto-Loudness back ON mid-stream -> 0 RT allocs & finite clickless ramp
                pMan.eqAutoLoudnessEnabled = true;
                pMan.flavorUserPreampDb = 0.0f;
                engMan.publishParams(pMan);
            }
        }
        g_forbidRtAlloc = false;
        const int rtAllocsMan = g_rtAllocCount;

        auto engManSettledP = std::make_unique<SpatialEngine>();
        auto& engManSettled = *engManSettledP;
        engManSettled.prepare(48000);
        pMan.eqAutoLoudnessEnabled = false;
        pMan.flavorUserPreampDb = -3.0f;
        engManSettled.publishParams(pMan);
        double rmsSet = 0.0, rmsRef = 0.0;
        for (int b = 0; b < 24; ++b) {
            for (int i = 0; i < 256; ++i) {
                const float t = static_cast<float>(b * 256 + i) / 48000.0f;
                const float s = 0.15f * std::sin(2.0f * kPi * 1000.0f * t);
                iL[static_cast<size_t>(i)] = s;
                iR[static_cast<size_t>(i)] = s;
            }
            engManSettled.processStereoBlock(iL.data(), iR.data(), oL.data(), oR.data());
            engDry.processStereoBlock(iL.data(), iR.data(), oDL.data(), oDR.data());
            if (b >= 12) {
                for (int i = 0; i < 256; ++i) {
                    rmsSet += static_cast<double>(oL[static_cast<size_t>(i)]) * oL[static_cast<size_t>(i)];
                    rmsRef += static_cast<double>(oDL[static_cast<size_t>(i)]) * oDL[static_cast<size_t>(i)];
                }
            }
        }
        const double manGainDb = 10.0 * std::log10((rmsSet + 1e-18) / (rmsRef + 1e-18));
        CHECK(std::abs(manGainDb - (+3.0)) < 0.15 && rtAllocsMan == 0,
              "eqAutoLoudnessEnabled=false bypasses auto-loudness & applies manual Preamp (+6-3=+3 dB): measured=%.3f dB allocs=%d",
              manGainDb, rtAllocsMan);

        // 5c: Clinical Audiometry ALWAYS retains Headphone AutoEq equal-loudness & ignores user Preamp even if eqAutoLoudnessEnabled=false!
        auto engClinOffP = std::make_unique<SpatialEngine>();
        auto engClinAutoP = std::make_unique<SpatialEngine>();
        auto& engClinOff = *engClinOffP;
        auto& engClinAuto = *engClinAutoP;
        engClinOff.prepare(48000);
        engClinAuto.prepare(48000);
        SpatialParams pClinAuto = pDry;
        pClinAuto.hpCalEqEnabled = true;
        pClinAuto.hpCalPeqCount = 1;
        pClinAuto.hpCalPeq[0] = { true, 0, 1000.0f, +6.0f, 1.41f };
        pClinAuto.eqAutoLoudnessEnabled = true;
        pClinAuto.flavorUserPreampDb = 0.0f;
        engClinAuto.publishParams(pClinAuto);

        SpatialParams pClinOff = pClinAuto;
        pClinOff.eqAutoLoudnessEnabled = false;
        pClinOff.flavorUserPreampDb = +6.0f;
        pClinOff.flavorEqEnabled = true;
        pClinOff.flavorPeqCount = 1;
        pClinOff.flavorPeq[0] = { true, 0, 250.0f, +9.0f, 1.2f };
        engClinOff.publishParams(pClinOff);

        std::array<float, 256> z{}, oLA{}, oRA{}, oLB{}, oRB{};
        float maxClinDiff = 0.0f;
        for (int b = 0; b < 20; ++b) {
            engClinAuto.hearingTestMut().keepAlive(HearingTestMode::ReferenceNoise, 3, 1000.0f, -19.0f, 0.0f);
            engClinOff.hearingTestMut().keepAlive(HearingTestMode::ReferenceNoise, 3, 1000.0f, -19.0f, 0.0f);
            engClinAuto.processStereoBlock(z.data(), z.data(), oLA.data(), oRA.data());
            engClinOff.processStereoBlock(z.data(), z.data(), oLB.data(), oRB.data());
            for (int i = 0; i < 256; ++i) {
                maxClinDiff = std::max(maxClinDiff, std::abs(oLA[static_cast<size_t>(i)] - oLB[static_cast<size_t>(i)]));
                maxClinDiff = std::max(maxClinDiff, std::abs(oRA[static_cast<size_t>(i)] - oRB[static_cast<size_t>(i)]));
            }
        }
        CHECK(maxClinDiff == 0.0f,
              "Clinical audiometry bit-exact parity even with eqAutoLoudnessEnabled=false & +6dB Preamp: maxDiff=%.3e",
              maxClinDiff);
    }
}

static void testV17AdjustableRoomCinemaAndDistance() {
    std::printf("\n=== Test V1.7: First-Principles Cinema/Concert Hall, Two-Stage DSP & Bit-Exact OBR Parity ===\n");

    auto makeStereoStim = [](int blockIdx, int sampleRate, std::array<float, 256>& l, std::array<float, 256>& r) {
        // Sample-rate-invariant broadband IEC 60268-1 music-shaped stereo stimulus (96 log-spaced components
        // 55 Hz..14 kHz: 40% frontal mono + 60% decorrelated wide stereo -> zero comb-bin aliasing across 44.1/48/96k!)
        struct Tone { double freq; float amp; float phM; float phL; float phR; };
        static const std::array<Tone, 96> kTones = []() {
            std::array<Tone, 96> arr{};
            uint32_t st = 0x243F6A88u;
            auto rng = [&]() -> float {
                st ^= st << 13; st ^= st >> 17; st ^= st << 5;
                return static_cast<float>(st & 0xFFFFFFu) * (6.2831853071795864f / 16777216.0f);
            };
            const double logLo = std::log(55.0);
            const double logHi = std::log(14000.0);
            double normSq = 0.0;
            for (size_t k = 0; k < 96; ++k) {
                const double f = std::exp(logLo + (logHi - logLo) * (static_cast<double>(k) / 95.0));
                const double pIec = 1.0 / ((1.0 + (40.0 / f) * (40.0 / f)) * (1.0 + (f / 2000.0) * (f / 2000.0)));
                arr[k] = { f, static_cast<float>(std::sqrt(pIec)), rng(), rng(), rng() };
                normSq += pIec;
            }
            const float sc = static_cast<float>(0.18 / std::sqrt(normSq));
            for (auto& t : arr) t.amp *= sc;
            return arr;
        }();
        const double invSr = 1.0 / static_cast<double>(sampleRate);
        const double twoPi = 6.28318530717958647692;
        constexpr float wM = 0.63245553f; // sqrt(0.40)
        constexpr float wS = 0.77459667f; // sqrt(0.60)
        for (int i = 0; i < 256; ++i) {
            const double t = static_cast<double>(blockIdx * 256 + i) * invSr;
            float sL = 0.0f, sR = 0.0f;
            for (const auto& tn : kTones) {
                const float ang = static_cast<float>(twoPi * tn.freq * t);
                const float m = std::sin(ang + tn.phM);
                sL += tn.amp * (wM * m + wS * std::sin(ang + tn.phL));
                sR += tn.amp * (wM * m + wS * std::sin(ang + tn.phR));
            }
            l[static_cast<size_t>(i)] = sL;
            r[static_cast<size_t>(i)] = sR;
        }
    };

    // Exact sample-rate-invariant ITU-R BS.1770-4 K-weighting stereo loudness meter (Stage 1 shelf + Stage 2 HPF)
    struct KWeightMeter {
        struct Bq {
            double b0 = 1.0, b1 = 0.0, b2 = 0.0, a1 = 0.0, a2 = 0.0;
            double z1 = 0.0, z2 = 0.0;
            float tick(float x) {
                const double y = b0 * x + z1;
                z1 = b1 * x - a1 * y + z2;
                z2 = b2 * x - a2 * y;
                return static_cast<float>(y);
            }
        };
        Bq s1L, s1R, s2L, s2R;
        double eSum = 0.0;
        int count = 0;
        explicit KWeightMeter(int sr) {
            const double fs = static_cast<double>(sr);
            const double pi = 3.14159265358979323846;
            // Stage 1: +4 dB high-shelf @ 1681.97 Hz
            const double vH = std::pow(10.0, 3.999843853973347 / 20.0);
            const double vB = std::pow(vH, 0.4996667741545416);
            const double k1 = std::tan(pi * 1681.974450955533 / fs);
            const double q1 = 0.7071752369554196;
            const double a0_1 = 1.0 + k1 / q1 + k1 * k1;
            s1L.b0 = (vH + vB * k1 / q1 + k1 * k1) / a0_1;
            s1L.b1 = 2.0 * (k1 * k1 - vH) / a0_1;
            s1L.b2 = (vH - vB * k1 / q1 + k1 * k1) / a0_1;
            s1L.a1 = 2.0 * (k1 * k1 - 1.0) / a0_1;
            s1L.a2 = (1.0 - k1 / q1 + k1 * k1) / a0_1;
            s1R = s1L;
            // Stage 2: 38.14 Hz RLB HPF
            const double k2 = std::tan(pi * 38.13547087602444 / fs);
            const double q2 = 0.5003270373238773;
            const double a0_2 = 1.0 + k2 / q2 + k2 * k2;
            s2L.b0 = 1.0 / a0_2;
            s2L.b1 = -2.0 / a0_2;
            s2L.b2 = 1.0 / a0_2;
            s2L.a1 = 2.0 * (k2 * k2 - 1.0) / a0_2;
            s2L.a2 = (1.0 - k2 / q2 + k2 * k2) / a0_2;
            s2R = s2L;
        }
        void push(const float* l, const float* r, int n, bool accumulate) {
            for (int i = 0; i < n; ++i) {
                const float kl = s2L.tick(s1L.tick(l[i]));
                const float kr = s2R.tick(s1R.tick(r[i]));
                if (accumulate) {
                    eSum += 0.5 * (double(kl) * kl + double(kr) * kr);
                    ++count;
                }
            }
        }
        double lufsRelDb() const { return 10.0 * std::log10(eSum / std::max(1, count) + 1e-18); }
    };

    // T_DIST_1: Ironclad 0.000e+00 bit-exact parity for default OBR paths
    {
        auto engRefP = std::make_unique<SpatialEngine>();
        auto engTestP = std::make_unique<SpatialEngine>();
        engRefP->prepare(48000);
        engTestP->prepare(48000);

        // First exercise both Commercial CinemaHall AND ConcertHall (2-stage) on engTestP, then reset & return to OBR paths!
        std::array<float, 256> iL{}, iR{}, oL1{}, oR1{}, oL2{}, oR2{};
        for (int warm = 0; warm < 2; ++warm) {
            SpatialParams pWarm{};
            pWarm.virtualRoom = (warm == 0) ? VirtualRoom::CinemaHall : VirtualRoom::ConcertHall;
            pWarm.roomProfile = RoomProfile::Reverberant;
            pWarm.listeningDistanceM = (warm == 0) ? 6.5f : 10.0f;
            engTestP->publishParams(pWarm);
            engTestP->waitForAdjustableRoomIdle();
            for (int b = 0; b < 12; ++b) {
                makeStereoStim(b, 48000, iL, iR);
                engTestP->processStereoBlock(iL.data(), iR.data(), oL2.data(), oR2.data());
            }
        }

        // Now reset both and compare default Ambient @ 1.5 m, Reverberant @ 1.5 m, CinemaHall Direct, & ConcertHall Direct!
        for (int mode = 0; mode < 4; ++mode) {
            engRefP->reset();
            engTestP->reset();
            SpatialParams pRef{}, pTst{};
            if (mode == 0) {
                pRef.roomProfile = RoomProfile::Ambient;
                pTst.roomProfile = RoomProfile::Ambient;
                pTst.virtualRoom = VirtualRoom::ListeningRoom;
                pTst.listeningDistanceM = 1.5f;
            } else if (mode == 1) {
                pRef.roomProfile = RoomProfile::Reverberant;
                pTst.roomProfile = RoomProfile::Reverberant;
                pTst.virtualRoom = VirtualRoom::ListeningRoom;
                pTst.listeningDistanceM = 1.5f;
            } else if (mode == 2) {
                pRef.roomProfile = RoomProfile::Direct;
                pTst.roomProfile = RoomProfile::Direct;
                pTst.virtualRoom = VirtualRoom::CinemaHall;
                pTst.listeningDistanceM = 6.2f;
            } else {
                pRef.roomProfile = RoomProfile::Direct;
                pTst.roomProfile = RoomProfile::Direct;
                pTst.virtualRoom = VirtualRoom::ConcertHall;
                pTst.listeningDistanceM = 8.5f;
            }
            engRefP->publishParams(pRef);
            engTestP->publishParams(pTst);
            engTestP->waitForAdjustableRoomIdle();

            float maxDiff = 0.0f;
            for (int b = 0; b < 32; ++b) {
                makeStereoStim(b, 48000, iL, iR);
                engRefP->processStereoBlock(iL.data(), iR.data(), oL1.data(), oR1.data());
                engTestP->processStereoBlock(iL.data(), iR.data(), oL2.data(), oR2.data());
                for (int i = 0; i < 256; ++i) {
                    maxDiff = std::max(maxDiff, std::abs(oL1[static_cast<size_t>(i)] - oL2[static_cast<size_t>(i)]));
                    maxDiff = std::max(maxDiff, std::abs(oR1[static_cast<size_t>(i)] - oR2[static_cast<size_t>(i)]));
                }
            }
            const char* lbl = (mode == 0) ? "Default ListeningRoom Ambient @ 1.5m"
                            : (mode == 1) ? "ListeningRoom Reverberant @ 1.5m"
                            : (mode == 2) ? "CinemaHall Direct @ 6.2m"
                                          : "ConcertHall Direct @ 8.5m";
            CHECK(maxDiff == 0.0f, "T_DIST_1 bit-exact OBR parity (%s): maxDiff=%.3e", lbl, maxDiff);
        }
    }

    // T_DIST_2: Mechanical Zero-RT-Allocation Guard across cold lazy CinemaHall + ConcertHall loads, distance sweeps & profile flips
    {
        auto engP = std::make_unique<SpatialEngine>();
        engP->prepare(48000);
        SpatialParams p{};
        p.virtualRoom = VirtualRoom::ListeningRoom;
        p.roomProfile = RoomProfile::Ambient;
        p.listeningDistanceM = 1.8f;
        engP->publishParams(p);
        engP->waitForAdjustableRoomIdle();

        std::array<float, 256> iL{}, iR{}, oL{}, oR{};
        g_rtAllocCount = 0;
        g_forbidRtAlloc = true;
        for (int b = 0; b < 155; ++b) {
            // Cold lazy load of Commercial CinemaHall (bases_[2]) on worker thread -> 0 RT allocs!
            if (b == 10)  { p.virtualRoom = VirtualRoom::CinemaHall; p.listeningDistanceM = 4.5f; engP->publishParams(p); }
            if (b == 30)  { p.listeningDistanceM = 6.5f; engP->publishParams(p); }
            if (b == 45)  { p.roomProfile = RoomProfile::Reverberant; engP->publishParams(p); }
            // Cold lazy load of ConcertHall (bases_[3]) on worker thread -> 0 RT allocs!
            if (b == 60)  { p.virtualRoom = VirtualRoom::ConcertHall; p.roomProfile = RoomProfile::Ambient; p.listeningDistanceM = 6.0f; engP->publishParams(p); }
            if (b == 85)  { p.listeningDistanceM = 10.0f; engP->publishParams(p); }
            if (b == 100) { p.roomProfile = RoomProfile::Reverberant; engP->publishParams(p); }
            if (b == 120) { p.virtualRoom = VirtualRoom::ListeningRoom; p.roomProfile = RoomProfile::Ambient; p.listeningDistanceM = 2.0f; engP->publishParams(p); }
            if (b == 140) { p.listeningDistanceM = 1.5f; engP->publishParams(p); }
            makeStereoStim(b, 48000, iL, iR);
            engP->processStereoBlock(iL.data(), iR.data(), oL.data(), oR.data());
        }
        g_forbidRtAlloc = false;
        const int rtAllocs = g_rtAllocCount;
        engP->waitForAdjustableRoomIdle();
        CHECK(rtAllocs == 0, "T_DIST_2 mechanical zero-RT-alloc guard (cold lazy Cinema + Concert + sweeps): allocs=%d", rtAllocs);
    }

    // T_DIST_3: BS.1770 K-Weighted Equal-Loudness Lock across ALL 3 Rooms x Profiles x Distances (<= 0.45 dB vs OBR Ambient)
    {
        auto measureLufsDb = [&](VirtualRoom vr, RoomProfile rp, float distM, EngineMode em = EngineMode::WideStage3OA) -> double {
            auto engP = std::make_unique<SpatialEngine>();
            engP->prepare(48000);
            SpatialParams p{};
            p.engineMode = em;
            p.virtualRoom = vr;
            p.roomProfile = rp;
            p.listeningDistanceM = distM;
            engP->publishParams(p);
            engP->waitForAdjustableRoomIdle();
            std::array<float, 256> iL{}, iR{}, oL{}, oR{};
            KWeightMeter kw(48000);
            // Warm up > full IR tail (ConcertHall=1.707s -> 340 blks; Commercial Cinema=939ms -> 200 blks; LR -> 120 blks)
            const int warmBlks = (vr == VirtualRoom::ConcertHall) ? 340
                               : ((vr == VirtualRoom::CinemaHall) ? 200 : 120);
            const int totBlks = warmBlks + 100;
            for (int b = 0; b < totBlks; ++b) {
                makeStereoStim(b, 48000, iL, iR);
                engP->processStereoBlock(iL.data(), iR.data(), oL.data(), oR.data());
                kw.push(oL.data(), oR.data(), 256, b >= warmBlks);
            }
            return kw.lufsRelDb();
        };

        const double refDb = measureLufsDb(VirtualRoom::ListeningRoom, RoomProfile::Ambient, 1.5f);
        struct Case { VirtualRoom vr; RoomProfile rp; float d; const char* name; };
        const Case cases[] = {
            { VirtualRoom::ListeningRoom, RoomProfile::Ambient,     0.8f,  "LR Amb 0.8m" },
            { VirtualRoom::ListeningRoom, RoomProfile::Ambient,     2.2f,  "LR Amb 2.2m" },
            { VirtualRoom::ListeningRoom, RoomProfile::Reverberant, 1.5f,  "LR Rev 1.5m*" },
            { VirtualRoom::ListeningRoom, RoomProfile::Reverberant, 1.6f,  "LR Rev 1.6m" },
            { VirtualRoom::ListeningRoom, RoomProfile::Reverberant, 2.2f,  "LR Rev 2.2m" },
            { VirtualRoom::CinemaHall,    RoomProfile::Ambient,     0.8f,  "Cin Amb 0.8m" },
            { VirtualRoom::CinemaHall,    RoomProfile::Ambient,     2.0f,  "Cin Amb 2.0m" },
            { VirtualRoom::CinemaHall,    RoomProfile::Ambient,     4.5f,  "Cin Amb 4.5m" },
            { VirtualRoom::CinemaHall,    RoomProfile::Ambient,     6.5f,  "Cin Amb 6.5m" },
            { VirtualRoom::CinemaHall,    RoomProfile::Reverberant, 4.5f,  "Cin Rev 4.5m" },
            { VirtualRoom::CinemaHall,    RoomProfile::Reverberant, 6.5f,  "Cin Rev 6.5m" },
            { VirtualRoom::ConcertHall,   RoomProfile::Ambient,     0.8f,  "Con Amb 0.8m" },
            { VirtualRoom::ConcertHall,   RoomProfile::Ambient,     6.0f,  "Con Amb 6.0m" },
            { VirtualRoom::ConcertHall,   RoomProfile::Ambient,     10.0f, "Con Amb 10.0m" },
            { VirtualRoom::ConcertHall,   RoomProfile::Reverberant, 6.0f,  "Con Rev 6.0m" },
            { VirtualRoom::ConcertHall,   RoomProfile::Reverberant, 10.0f, "Con Rev 10.0m" },
        };
        double maxErrDb = 0.0;
        for (const auto& c : cases) {
            const double delta = measureLufsDb(c.vr, c.rp, c.d) - refDb;
            maxErrDb = std::max(maxErrDb, std::abs(delta));
            std::printf("    [BS.1770] %-14s : %+.2f dB vs OBR Ambient 1.5m\n", c.name, delta);
        }
        CHECK(maxErrDb <= 0.45, "T_DIST_3 BS.1770 equal-loudness across all 3 rooms/profiles/distances: maxErr=%.2f dB (<= 0.45)", maxErrDb);
    }

    // T_DIST_4: Monotonic First-Principles Distance Physics & Strict 3-Tier Room Differentiation (LR < Cinema < Concert)
    {
        auto measureTailRatio = [&](VirtualRoom vr, RoomProfile rp, float distM, int tailStartSamp, int numBlocks) -> double {
            auto engP = std::make_unique<SpatialEngine>();
            engP->prepare(48000);
            SpatialParams p{};
            p.engineMode = EngineMode::VirtualStereo20; // Pure 3OA binaural impulse response (zero STFT smearing)
            p.virtualRoom = vr;
            p.roomProfile = rp;
            p.listeningDistanceM = distM;
            engP->publishParams(p);
            engP->waitForAdjustableRoomIdle();

            std::vector<float> outL, outR;
            outL.reserve(static_cast<size_t>(numBlocks) * 256);
            outR.reserve(static_cast<size_t>(numBlocks) * 256);
            std::array<float, 256> iL{}, iR{}, oL{}, oR{};
            for (int b = 0; b < numBlocks; ++b) {
                iL.fill(0.0f); iR.fill(0.0f);
                if (b == 2) { iL[0] = 0.5f; iR[0] = 0.5f; }
                engP->processStereoBlock(iL.data(), iR.data(), oL.data(), oR.data());
                outL.insert(outL.end(), oL.begin(), oL.end());
                outR.insert(outR.end(), oR.begin(), oR.end());
            }
            // Locate direct peak
            int pk = 0;
            float pkVal = 0.0f;
            for (int i = 0; i < 4096; ++i) {
                const float v = std::abs(outL[static_cast<size_t>(i)]);
                if (v > pkVal) { pkVal = v; pk = i; }
            }
            double eDir = 0.0, eTail = 0.0;
            for (int i = std::max(0, pk - 64); i < std::min(static_cast<int>(outL.size()), pk + 256); ++i) {
                eDir += 0.5 * (double(outL[static_cast<size_t>(i)]) * outL[static_cast<size_t>(i)] +
                               double(outR[static_cast<size_t>(i)]) * outR[static_cast<size_t>(i)]);
            }
            for (int i = pk + tailStartSamp; i < static_cast<int>(outL.size()); ++i) {
                eTail += 0.5 * (double(outL[static_cast<size_t>(i)]) * outL[static_cast<size_t>(i)] +
                                double(outR[static_cast<size_t>(i)]) * outR[static_cast<size_t>(i)]);
            }
            return 10.0 * std::log10((eTail + 1e-18) / (eDir + 1e-18));
        };

        const double lr08 = measureTailRatio(VirtualRoom::ListeningRoom, RoomProfile::Ambient, 0.8f, 480, 96);
        const double lr15 = measureTailRatio(VirtualRoom::ListeningRoom, RoomProfile::Ambient, 1.5f, 480, 96);
        const double lr22 = measureTailRatio(VirtualRoom::ListeningRoom, RoomProfile::Ambient, 2.2f, 480, 96);
        CHECK(lr08 < lr15 - 1.5 && lr15 < lr22 - 1.5,
              "T_DIST_4a ListeningRoom monotonic distance tail/dir: 0.8m=%.2f < 1.5m=%.2f < 2.2m=%.2f dB",
              lr08, lr15, lr22);

        const double cin08 = measureTailRatio(VirtualRoom::CinemaHall, RoomProfile::Ambient, 0.8f, 960, 192);
        const double cin45 = measureTailRatio(VirtualRoom::CinemaHall, RoomProfile::Ambient, 4.5f, 960, 192);
        const double cin65 = measureTailRatio(VirtualRoom::CinemaHall, RoomProfile::Ambient, 6.5f, 960, 192);
        CHECK(cin08 < cin45 - 5.0 && cin45 < cin65 - 1.5,
              "T_DIST_4b Commercial Cinema monotonic distance tail/dir: 0.8m=%.2f < 4.5m=%.2f < 6.5m=%.2f dB",
              cin08, cin45, cin65);

        const double lrLate40  = measureTailRatio(VirtualRoom::ListeningRoom, RoomProfile::Ambient, 1.5f, 1920, 128);
        const double cinLate40 = measureTailRatio(VirtualRoom::CinemaHall, RoomProfile::Ambient, 4.5f, 1920, 192);
        const double conLate40 = measureTailRatio(VirtualRoom::ConcertHall, RoomProfile::Ambient, 6.0f, 1920, 360);
        const double cinRev45  = measureTailRatio(VirtualRoom::CinemaHall, RoomProfile::Reverberant, 4.5f, 960, 192);
        CHECK(cinLate40 > lrLate40 + 6.0 && conLate40 > cinLate40 + 2.0 && cinRev45 > cin45 + 3.0,
              "T_DIST_4c 3-tier late (>40ms) ladder LR < Cinema < Concert & CinRev > CinAmb: LR40=%.2f Cin40=%.2f Con40=%.2f CinRev=%.2f dB",
              lrLate40, cinLate40, conLate40, cinRev45);

        const double con08 = measureTailRatio(VirtualRoom::ConcertHall, RoomProfile::Ambient, 0.8f, 1920, 360);
        const double con60 = measureTailRatio(VirtualRoom::ConcertHall, RoomProfile::Ambient, 6.0f, 1920, 360);
        const double con10 = measureTailRatio(VirtualRoom::ConcertHall, RoomProfile::Ambient, 10.0f, 1920, 360);
        CHECK(con08 < con60 - 6.0 && con60 < con10 - 2.0,
              "T_DIST_4d ConcertHall monotonic distance tail/dir: 0.8m=%.2f < 6.0m=%.2f < 10.0m=%.2f dB",
              con08, con60, con10);

        const double lrLate150  = measureTailRatio(VirtualRoom::ListeningRoom, RoomProfile::Ambient, 1.5f, 7200, 128);
        const double cinLate150 = measureTailRatio(VirtualRoom::CinemaHall, RoomProfile::Ambient, 4.5f, 7200, 192);
        const double conLate150 = measureTailRatio(VirtualRoom::ConcertHall, RoomProfile::Ambient, 6.0f, 7200, 360);
        const double conRev60   = measureTailRatio(VirtualRoom::ConcertHall, RoomProfile::Reverberant, 6.0f, 1920, 360);
        CHECK(cinLate150 > lrLate150 + 10.0 && conLate150 > cinLate150 + 6.0 && conRev60 > con60 + 3.0,
              "T_DIST_4e 3-tier late (>150ms) ladder LR < Cinema < Concert & ConRev > ConAmb: LR150=%.2f Cin150=%.2f Con150=%.2f ConRev=%.2f dB",
              lrLate150, cinLate150, conLate150, conRev60);
    }

    // T_DIST_5: Clickless Live Cross-Base Crossfade (incl. Dual-Tail Warmup) + 44.1 kHz / 96 kHz Re-Prepare Parity
    {
        auto engP = std::make_unique<SpatialEngine>();
        engP->prepare(48000);
        SpatialParams p{};
        p.virtualRoom = VirtualRoom::CinemaHall;
        p.roomProfile = RoomProfile::Ambient;
        p.listeningDistanceM = 4.5f;
        engP->publishParams(p);
        engP->waitForAdjustableRoomIdle();

        std::array<float, 256> iL{}, iR{}, oL{}, oR{};
        float maxStep = 0.0f;
        float prevL = 0.0f;
        bool hasNan = false;
        // Each cross-base switch gets >= 25 blocks (> 8-block dual-tail warmup + atomic s==0 promotion + 10ms crossfade!)
        for (int b = 0; b < 145; ++b) {
            if (b == 15)  { p.listeningDistanceM = 6.5f; engP->publishParams(p); engP->waitForAdjustableRoomIdle(); }
            if (b == 30)  { p.virtualRoom = VirtualRoom::ConcertHall; p.roomProfile = RoomProfile::Ambient; p.listeningDistanceM = 6.0f; engP->publishParams(p); engP->waitForAdjustableRoomIdle(); }
            if (b == 60)  { p.listeningDistanceM = 10.0f; engP->publishParams(p); engP->waitForAdjustableRoomIdle(); }
            if (b == 80)  { p.roomProfile = RoomProfile::Reverberant; p.listeningDistanceM = 6.0f; engP->publishParams(p); engP->waitForAdjustableRoomIdle(); }
            if (b == 105) { p.virtualRoom = VirtualRoom::ListeningRoom; p.roomProfile = RoomProfile::Ambient; p.listeningDistanceM = 2.0f; engP->publishParams(p); engP->waitForAdjustableRoomIdle(); }
            for (int i = 0; i < 256; ++i) {
                const float t = static_cast<float>(b * 256 + i) / 48000.0f;
                const float s = 0.12f * std::sin(2.0f * kPi * 440.0f * t);
                iL[static_cast<size_t>(i)] = s;
                iR[static_cast<size_t>(i)] = s;
            }
            engP->processStereoBlock(iL.data(), iR.data(), oL.data(), oR.data());
            for (int i = 0; i < 256; ++i) {
                if (!std::isfinite(oL[static_cast<size_t>(i)]) || !std::isfinite(oR[static_cast<size_t>(i)])) hasNan = true;
                if (b >= 6) maxStep = std::max(maxStep, std::abs(oL[static_cast<size_t>(i)] - prevL));
                prevL = oL[static_cast<size_t>(i)];
            }
        }
        CHECK(!hasNan && maxStep < 0.08f,
              "T_DIST_5a Clickless live Cinema <-> Concert <-> ListeningRoom cross-base & drag crossfade: hasNan=%d maxStep=%.4f (< 0.08)",
              hasNan ? 1 : 0, maxStep);

        // Re-prepare SAME SpatialEngine across 44.1 kHz -> 96 kHz for BOTH Commercial Cinema AND ConcertHall!
        for (int sr : { 44100, 96000 }) {
            const bool okPrep = engP->prepare(sr);
            const int warmBase = std::max(96,  static_cast<int>(std::ceil(0.65 * sr / 256.0)));
            const int warmCin  = std::max(200, static_cast<int>(std::ceil(1.05 * sr / 256.0)));
            const int warmCon  = std::max(320, static_cast<int>(std::ceil(1.80 * sr / 256.0)));
            const int measBlks = std::max(64,  static_cast<int>(std::ceil(0.45 * sr / 256.0)));

            SpatialParams pBase{};
            engP->publishParams(pBase);
            KWeightMeter kwBase(sr), kwCin(sr), kwCon(sr);
            for (int b = 0; b < warmBase + measBlks; ++b) {
                makeStereoStim(b, sr, iL, iR);
                engP->processStereoBlock(iL.data(), iR.data(), oL.data(), oR.data());
                kwBase.push(oL.data(), oR.data(), 256, b >= warmBase);
            }
            engP->reset();
            SpatialParams pC{};
            pC.virtualRoom = VirtualRoom::CinemaHall;
            pC.roomProfile = RoomProfile::Ambient;
            pC.listeningDistanceM = 4.5f;
            engP->publishParams(pC);
            engP->waitForAdjustableRoomIdle();
            bool srNan = false;
            for (int b = 0; b < warmCin + measBlks; ++b) {
                makeStereoStim(b, sr, iL, iR);
                engP->processStereoBlock(iL.data(), iR.data(), oL.data(), oR.data());
                for (int i = 0; i < 256; ++i) {
                    if (!std::isfinite(oL[static_cast<size_t>(i)]) || !std::isfinite(oR[static_cast<size_t>(i)])) srNan = true;
                }
                kwCin.push(oL.data(), oR.data(), 256, b >= warmCin);
            }
            engP->reset();
            SpatialParams pH{};
            pH.virtualRoom = VirtualRoom::ConcertHall;
            pH.roomProfile = RoomProfile::Ambient;
            pH.listeningDistanceM = 6.0f;
            engP->publishParams(pH);
            engP->waitForAdjustableRoomIdle();
            for (int b = 0; b < warmCon + measBlks; ++b) {
                makeStereoStim(b, sr, iL, iR);
                engP->processStereoBlock(iL.data(), iR.data(), oL.data(), oR.data());
                for (int i = 0; i < 256; ++i) {
                    if (!std::isfinite(oL[static_cast<size_t>(i)]) || !std::isfinite(oR[static_cast<size_t>(i)])) srNan = true;
                }
                kwCon.push(oL.data(), oR.data(), 256, b >= warmCon);
            }
            const double deltaCin = kwCin.lufsRelDb() - kwBase.lufsRelDb();
            const double deltaCon = kwCon.lufsRelDb() - kwBase.lufsRelDb();
            CHECK(okPrep && !srNan && std::abs(deltaCin) <= 0.45 && std::abs(deltaCon) <= 0.45,
                  "T_DIST_5b Re-prepare @ %d Hz equal-loudness vs OBR: Cinema=%+.2f dB, Concert=%+.2f dB (<= 0.45)",
                  sr, deltaCin, deltaCon);
        }
    }

    // T_DIST_6: Order-Independent Config Persistence (all 3 rooms), Commercial Cinema Defaults & One-Time 3.0->4.5 Migration
    {
        const std::filesystem::path tmpIni = std::filesystem::temp_directory_path() / "spatialstage_test_dist_order.ini";
        {
            std::ofstream f(tmpIni);
            f << "configVersion=9\n";
            f << "dspTuningVersion=17\n";
            // Deliberately write listeningDistanceM BEFORE virtualRoom (alphabetical order trap!)
            f << "b0_listeningDistanceM=5.5\n";
            f << "b0_virtualRoom=1\n";
            f << "b0_roomProfile=2\n";
            // Out-of-range ListeningRoom distance should clamp cleanly to 2.2
            f << "b1_virtualRoom=0\n";
            f << "b1_listeningDistanceM=4.1\n";
            // ConcertHall order-independent load (8.5 m BEFORE virtualRoom=2!)
            f << "b2_listeningDistanceM=8.5\n";
            f << "b2_virtualRoom=2\n";
            // ConcertHall out-of-range clamp (14.0 m -> 10.0 m)
            f << "b3_virtualRoom=2\n";
            f << "b3_listeningDistanceM=14.0\n";
            // CinemaHall out-of-range clamp (8.0 m -> 6.5 m)
            f << "g0_virtualRoom=1\n";
            f << "g0_listeningDistanceM=8.0\n";
        }
        AppConfig loaded{};
        const bool okLoad = ConfigStore::loadFromPath(tmpIni.wstring(), loaded, /*persistMigration=*/false);
        std::error_code ec;
        std::filesystem::remove(tmpIni, ec);
        const auto& b0 = loaded.blueScenes[static_cast<size_t>(SceneSlot::Music)];
        const auto& b1 = loaded.blueScenes[static_cast<size_t>(SceneSlot::Movie)];
        const auto& b2 = loaded.blueScenes[static_cast<size_t>(SceneSlot::Game)];
        const auto& b3 = loaded.blueScenes[static_cast<size_t>(SceneSlot::Custom)];
        const auto& g0 = loaded.greenScenes[static_cast<size_t>(SceneSlot::Music)];
        const auto& g1 = loaded.greenScenes[static_cast<size_t>(SceneSlot::Movie)];
        const auto defMov = ConfigStore::defaultSceneProfile(false, SceneSlot::Movie);
        const auto p3A = GameAcousticProfile::immersive3A();
        CHECK(okLoad &&
              b0.virtualRoom == VirtualRoom::CinemaHall &&
              std::abs(b0.listeningDistanceM - 5.5f) < 1e-3f &&
              b0.roomProfile == RoomProfile::Reverberant &&
              b1.virtualRoom == VirtualRoom::ListeningRoom &&
              std::abs(b1.listeningDistanceM - 2.2f) < 1e-3f &&
              b2.virtualRoom == VirtualRoom::ConcertHall &&
              std::abs(b2.listeningDistanceM - 8.5f) < 1e-3f &&
              b3.virtualRoom == VirtualRoom::ConcertHall &&
              std::abs(b3.listeningDistanceM - 10.0f) < 1e-3f &&
              g0.virtualRoom == VirtualRoom::CinemaHall &&
              std::abs(g0.listeningDistanceM - 6.5f) < 1e-3f &&
              defMov.virtualRoom == VirtualRoom::CinemaHall &&
              std::abs(defMov.listeningDistanceM - 4.5f) < 1e-3f &&
              g1.virtualRoom == VirtualRoom::CinemaHall &&
              std::abs(g1.listeningDistanceM - 4.5f) < 1e-3f &&
              p3A.virtualRoom == 1 &&
              std::abs(p3A.listeningDistanceM - 4.5f) < 1e-3f,
              "T_DIST_6 order-independent INI persistence (all 3 rooms): b0=(%d,%.2fm) b1=(%d,%.2fm) b2=(%d,%.2fm) b3=(%d,%.2fm) g0=(%d,%.2fm)",
              static_cast<int>(b0.virtualRoom), b0.listeningDistanceM,
              static_cast<int>(b1.virtualRoom), b1.listeningDistanceM,
              static_cast<int>(b2.virtualRoom), b2.listeningDistanceM,
              static_cast<int>(b3.virtualRoom), b3.listeningDistanceM,
              static_cast<int>(g0.virtualRoom), g0.listeningDistanceM);

        // Verify one-time cinemaRefMigrated migration: legacy 3.0 m Movie -> 4.5 m; post-migration intentional 3.0 m preserved!
        const std::filesystem::path migIni = std::filesystem::temp_directory_path() / "spatialstage_test_cin_mig.ini";
        {
            std::ofstream f(migIni);
            f << "dspTuningVersion=17\nb1_virtualRoom=1\nb1_listeningDistanceM=3.0\n";
        }
        AppConfig migA{};
        const bool okA = ConfigStore::loadFromPath(migIni.wstring(), migA, /*persistMigration=*/false);
        {
            std::ofstream f(migIni);
            f << "dspTuningVersion=17\ncinemaRefMigrated=1\nb1_virtualRoom=1\nb1_listeningDistanceM=3.0\n";
        }
        AppConfig migB{};
        const bool okB = ConfigStore::loadFromPath(migIni.wstring(), migB, /*persistMigration=*/false);
        std::filesystem::remove(migIni, ec);
        CHECK(okA && okB &&
              std::abs(migA.blueScenes[static_cast<size_t>(SceneSlot::Movie)].listeningDistanceM - 4.5f) < 1e-3f &&
              std::abs(migB.blueScenes[static_cast<size_t>(SceneSlot::Movie)].listeningDistanceM - 3.0f) < 1e-3f,
              "T_DIST_6b One-time Cinema 3.0->4.5 migration (unmigrated=%.2fm, migrated intentional=%.2fm)",
              migA.blueScenes[static_cast<size_t>(SceneSlot::Movie)].listeningDistanceM,
              migB.blueScenes[static_cast<size_t>(SceneSlot::Movie)].listeningDistanceM);
    }

    // T_DIST_7: Exact Two-Stage Seam Alignment Proof (BOTH CinemaHall & ConcertHall) + 48 kHz RT CPU Benchmark
    {
        // T_DIST_7a: Drive AdjustableRoom3OADecoder directly with unit impulses at BOTH s0=0 (q=0) AND
        // s0=777 (q=5, crossing sub-block & 2048-sample chunk boundaries!) for BOTH CinemaHall (45056) & ConcertHall (81920)
        Obr3OAPool pool;
        pool.prepare(48000, 256);
        AdjustableRoom3OADecoder dec;
        dec.prepare(48000, pool, 0.40f);

        struct RoomSeamSpec { VirtualRoom vr; float r0; int distCm; int numFrames; int totalBlocks; const char* name; };
        const RoomSeamSpec roomSpecs[] = {
            { VirtualRoom::CinemaHall,  4.5f, 450, cinema_asset::kNumFrames,  192, "CinemaHall(45056)" },
            { VirtualRoom::ConcertHall, 6.0f, 600, concert_asset::kNumFrames, 340, "ConcertHall(81920)" },
        };
        struct SeamProbe { int s0; int ch; };
        const SeamProbe probes[] = { { 0, 0 }, { 777, 5 } };

        for (const auto& rs : roomSpecs) {
            dec.requestBuildAsync(rs.vr, RoomProfile::Reverberant, rs.r0);
            dec.waitForIdle();

            std::array<std::vector<float>, 16> rawL, rawR;
            if (rs.vr == VirtualRoom::CinemaHall) cinema_asset::unpackCinemaRoomOnly48k(rawL, rawR);
            else                                  concert_asset::unpackConcertRoomOnly48k(rawL, rawR);

            double worstRelErr = 0.0;
            double worstSeamErr = 0.0;
            double worstPostTail = 0.0;
            for (const auto& pr : probes) {
                dec.resetRtState();
                AdjustableRoomMetrics met{};
                std::vector<float> capL(static_cast<size_t>(rs.totalBlocks) * 256, 0.0f);
                std::vector<float> capR(static_cast<size_t>(rs.totalBlocks) * 256, 0.0f);
                std::array<std::array<float, 256>, 16> shBuf{};
                const float* shPtrs[16];
                for (int q = 0; q < 16; ++q) shPtrs[q] = shBuf[static_cast<size_t>(q)].data();

                for (int b = 0; b < rs.totalBlocks; ++b) {
                    const bool ready = dec.prepareBlockRt(true, rs.vr, RoomProfile::Reverberant,
                                                          rs.distCm, b > 0, met);
                    (void)ready;
                    for (int q = 0; q < 16; ++q) shBuf[static_cast<size_t>(q)].fill(0.0f);
                    const int blkStart = b * 256;
                    if (pr.s0 >= blkStart && pr.s0 < blkStart + 256) {
                        shBuf[static_cast<size_t>(pr.ch)][static_cast<size_t>(pr.s0 - blkStart)] = 1.0f;
                    }
                    dec.processDual3OA(shPtrs, nullptr, false,
                                       capL.data() + static_cast<size_t>(blkStart),
                                       capR.data() + static_cast<size_t>(blkStart));
                }
                double dot = 0.0, norm = 0.0;
                for (int n = 300; n < 4096; ++n) {
                    const double rL = rawL[static_cast<size_t>(pr.ch)][static_cast<size_t>(n)];
                    const double rR = rawR[static_cast<size_t>(pr.ch)][static_cast<size_t>(n)];
                    const double yL = capL[static_cast<size_t>(pr.s0 + n)];
                    const double yR = capR[static_cast<size_t>(pr.s0 + n)];
                    dot += yL * rL + yR * rR;
                    norm += rL * rL + rR * rR;
                }
                const double gainEst = (norm > 1e-18) ? (dot / norm) : 0.0;
                double errSq = 0.0, refSq = 0.0;
                for (int n = 300; n < rs.numFrames; ++n) {
                    const double eL = capL[static_cast<size_t>(pr.s0 + n)] - gainEst * rawL[static_cast<size_t>(pr.ch)][static_cast<size_t>(n)];
                    const double eR = capR[static_cast<size_t>(pr.s0 + n)] - gainEst * rawR[static_cast<size_t>(pr.ch)][static_cast<size_t>(n)];
                    const double tL = gainEst * rawL[static_cast<size_t>(pr.ch)][static_cast<size_t>(n)];
                    const double tR = gainEst * rawR[static_cast<size_t>(pr.ch)][static_cast<size_t>(n)];
                    errSq += eL * eL + eR * eR;
                    refSq += tL * tL + tR * tR;
                    if (n >= 4080 && n <= 4112) {
                        worstSeamErr = std::max(worstSeamErr, std::max(std::abs(eL), std::abs(eR)));
                    }
                }
                worstRelErr = std::max(worstRelErr, std::sqrt(errSq / std::max(refSq, 1e-18)));
                for (int n = rs.numFrames + 16; pr.s0 + n < rs.totalBlocks * 256; ++n) {
                    worstPostTail = std::max(worstPostTail,
                                             static_cast<double>(std::max(std::abs(capL[static_cast<size_t>(pr.s0 + n)]),
                                                                          std::abs(capR[static_cast<size_t>(pr.s0 + n)]))));
                }
            }
            CHECK(worstRelErr < 1e-4 && worstSeamErr < 5e-5 && worstPostTail < 1e-5,
                  "T_DIST_7a Exact Two-Stage seam parity %s (s0=0,q=0 & s0=777,q=5): relErr=%.2e seamMax=%.2e postTail=%.2e",
                  rs.name, worstRelErr, worstSeamErr, worstPostTail);
        }
        dec.shutdown();

        // T_DIST_7b: Commercial Cinema & ConcertHall 48 kHz Real-Time CPU Load Benchmark (1000 blocks = 5.33 s audio)
        for (int bi = 0; bi < 2; ++bi) {
            auto engCpuP = std::make_unique<SpatialEngine>();
            engCpuP->prepare(48000);
            SpatialParams pCpu{};
            pCpu.engineMode = EngineMode::WideStage3OA;
            pCpu.virtualRoom = (bi == 0) ? VirtualRoom::CinemaHall : VirtualRoom::ConcertHall;
            pCpu.roomProfile = RoomProfile::Ambient;
            pCpu.listeningDistanceM = (bi == 0) ? 4.5f : 6.0f;
            engCpuP->publishParams(pCpu);
            engCpuP->waitForAdjustableRoomIdle();

            std::array<float, 256> iL{}, iR{}, oL{}, oR{};
            makeStereoStim(0, 48000, iL, iR);
            for (int b = 0; b < 64; ++b) engCpuP->processStereoBlock(iL.data(), iR.data(), oL.data(), oR.data());

            constexpr int kBenchBlocks = 1000;
            const auto t0 = std::chrono::steady_clock::now();
            double sink = 0.0;
            for (int b = 0; b < kBenchBlocks; ++b) {
                engCpuP->processStereoBlock(iL.data(), iR.data(), oL.data(), oR.data());
                sink += oL[0] + oR[255];
            }
            const double elapsedSec = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
            const double audioSec = static_cast<double>(kBenchBlocks * 256) / 48000.0;
            const double cpuPct = 100.0 * elapsedSec / audioSec;
            CHECK(std::isfinite(sink) && cpuPct < 10.0,
                  "T_DIST_7b %s 48 kHz WideStage3OA RT CPU load: %.2f%% of 1 core (%.1f ms / %.2f s audio, < 10%%)",
                  (bi == 0) ? "Commercial Cinema" : "ConcertHall", cpuPct, elapsedSec * 1000.0, audioSec);
        }
    }
}

static void testUnifiedLowLatencyDirectBypass() {
    std::printf("\n=== Test 31: Unified Win+Alt+V Low-Latency Direct Passthrough (5-State FSM & Red-Team Gates) ===\n");

    auto measureImpulsePeakLag = [](SpatialEngine& eng, const SpatialParams& p, int numInCh, int numOutCh, int totalBlocks) -> int {
        std::array<std::array<float, 256>, 8> inBuf{};
        std::array<std::array<float, 256>, 8> outBuf{};
        const float* inPtrs[8];
        float* outPtrs[8];
        for (int c = 0; c < 8; ++c) { inPtrs[c] = inBuf[c].data(); outPtrs[c] = outBuf[c].data(); }
        eng.publishParams(p);
        // Settle into target state (e.g. DirectSleep) with silence
        for (int b = 0; b < 12; ++b) {
            eng.processBlock(inPtrs, numInCh, outPtrs, numOutCh);
        }
        int bestIdx = -1;
        float bestVal = 0.0f;
        for (int b = 0; b < totalBlocks; ++b) {
            for (int c = 0; c < 8; ++c) inBuf[c].fill(0.0f);
            if (b == 0) {
                inBuf[0][0] = 0.5f;
                inBuf[1][0] = 0.5f;
            }
            eng.processBlock(inPtrs, numInCh, outPtrs, numOutCh);
            for (int i = 0; i < 256; ++i) {
                const float v = std::abs(outBuf[0][static_cast<size_t>(i)]);
                if (v > bestVal) {
                    bestVal = v;
                    bestIdx = b * 256 + i;
                }
            }
        }
        return bestIdx;
    };

    // 1. Pre-processBlock & Live Latency Drop across ALL modes + 48 kHz & 96 kHz + Impulse Measurement!
    {
        auto engP = std::make_unique<SpatialEngine>();
        auto& eng = *engP;
        eng.prepare(48000);
        const int lim48 = 96; // 2.0 ms @ 48 kHz

        // Pre-processBlock contract (mirrors dsp_tests.cpp:732 & UI pre-start queries)
        SpatialParams pPre{};
        pPre.spatialEnabled = true;
        pPre.latencyMode = LatencyMode::MusicBalanced;
        eng.reset();
        eng.publishParams(pPre);
        const int preOnLat = eng.currentAlgoLatencySamples();
        pPre.spatialEnabled = false;
        eng.publishParams(pPre);
        const int preOffLat = eng.currentAlgoLatencySamples();
        CHECK(preOnLat > 900 && preOffLat == lim48,
              "Pre-processBlock currentAlgoLatencySamples(): ON=%d (>900), OFF=%d (==%d)",
              preOnLat, preOffLat, lim48);

        struct LatCase {
            const char* name;
            LatencyMode lm;
            EngineMode em;
            InputOverride io;
            OutputTarget ot;
            int pinna;
            int nIn;
            int nOut;
        };
        const LatCase cases[] = {
            { "HP 2.0 VideoLowLatency", LatencyMode::VideoLowLatency, EngineMode::WideStage3OA,   InputOverride::ForceStereoUpmix,    OutputTarget::Headphones,    0, 2, 2 },
            { "HP 2.0 MusicBalanced",   LatencyMode::MusicBalanced,   EngineMode::WideStage3OA,   InputOverride::ForceStereoUpmix,    OutputTarget::Headphones,    0, 2, 2 },
            { "HP 2.0 MusicHighRes",    LatencyMode::MusicHighRes,    EngineMode::WideStage3OA,   InputOverride::ForceStereoUpmix,    OutputTarget::Headphones,    0, 2, 2 },
            { "HP 2.0 WideStage71OBR",  LatencyMode::MusicBalanced,   EngineMode::WideStage71OBR, InputOverride::ForceStereoUpmix,    OutputTarget::Headphones,    0, 2, 2 },
            { "HP 2.0 VirtualStereo20", LatencyMode::MusicBalanced,   EngineMode::VirtualStereo20,InputOverride::ForceStereoUpmix,    OutputTarget::Headphones,    0, 2, 2 },
            { "HP Native 7.1 OBR",      LatencyMode::MusicBalanced,   EngineMode::WideStage3OA,   InputOverride::ForceNativeSurround, OutputTarget::Headphones,    0, 8, 2 },
            { "HP Native 7.1 Discrete", LatencyMode::MusicBalanced,   EngineMode::WideStage3OA,   InputOverride::ForceNativeSurround, OutputTarget::Headphones,    1, 8, 2 },
            { "HT 7.1 2.0 Upmix",       LatencyMode::MusicHighRes,    EngineMode::WideStage3OA,   InputOverride::ForceStereoUpmix,    OutputTarget::HomeTheater71, 0, 2, 8 },
            { "HT 7.1 Native 7.1",      LatencyMode::MusicBalanced,   EngineMode::WideStage3OA,   InputOverride::ForceNativeSurround, OutputTarget::HomeTheater71, 0, 8, 8 },
        };
        bool allLatOk = true;
        for (const auto& c : cases) {
            eng.reset();
            SpatialParams p{};
            p.spatialEnabled = true;
            p.latencyMode = c.lm;
            p.engineMode = c.em;
            p.inputOverride = c.io;
            p.outputTarget = c.ot;
            p.pinnaProfileId = c.pinna;
            if (c.pinna != 0) {
                eng.discreteConvolverMut().buildAndPublishSlot(static_cast<PinnaProfileId>(c.pinna), RoomProfile::Ambient, 1.0f, false);
            }
            // Start Active, then toggle OFF via Win+Alt+V
            eng.publishParams(p);
            std::array<std::array<float, 256>, 8> z{}, o{};
            const float* zP[8]; float* oP[8];
            for (int ch = 0; ch < 8; ++ch) { zP[ch] = z[ch].data(); oP[ch] = o[ch].data(); }
            for (int b = 0; b < 6; ++b) eng.processBlock(zP, c.nIn, oP, c.nOut);

            p.spatialEnabled = false;
            const int measLag = measureImpulsePeakLag(eng, p, c.nIn, c.nOut, 16);
            const int repLat  = eng.currentAlgoLatencySamples();
            const int metLat  = eng.meters().algoLatencySamples.load(std::memory_order_relaxed);
            const bool ok = (repLat == lim48) && (metLat == lim48) && (std::abs(measLag - lim48) <= 2);
            if (!ok) allLatOk = false;
            CHECK(ok, "DirectSleep 48k [%s]: rep=%d met=%d measuredLag=%d (expected %d)",
                  c.name, repLat, metLat, measLag, lim48);
        }

        // 96 kHz MusicHighRes check (limiter = 192 samples = 2.0 ms, NOT 4048+192!)
        eng.prepare(96000);
        SpatialParams p96{};
        p96.spatialEnabled = false;
        p96.latencyMode = LatencyMode::MusicHighRes;
        const int lag96 = measureImpulsePeakLag(eng, p96, 2, 2, 24);
        CHECK(eng.currentAlgoLatencySamples() == 192 && std::abs(lag96 - 192) <= 2,
              "DirectSleep 96k MusicHighRes: rep=%d measuredLag=%d (expected 192)",
              eng.currentAlgoLatencySamples(), lag96);
        (void)allLatOk;
    }

    // 2. DirectSleep CPU Savings + Zero Stale Reverb/FDL Leakage on Wakeup
    {
        auto engP = std::make_unique<SpatialEngine>();
        auto& eng = *engP;
        eng.prepare(48000);
        SpatialParams p{};
        p.spatialEnabled = true;
        p.engineMode = EngineMode::WideStage3OA;
        p.roomProfile = RoomProfile::Reverberant;
        p.virtualRoom = VirtualRoom::CinemaHall;
        p.listeningDistanceM = 4.5f;
        p.latencyMode = LatencyMode::MusicHighRes;
        eng.publishParams(p);
        eng.waitForAdjustableRoomIdle();

        std::mt19937 rng(4242);
        std::uniform_real_distribution<float> dist(-0.45f, 0.45f);
        std::array<float, 256> iL{}, iR{}, oL{}, oR{};

        // Pump 1 second of loud broadband noise to fully saturate WOLA + AdjustableRoom Stage1/Stage2 FDL!
        for (int b = 0; b < 188; ++b) {
            for (int i = 0; i < 256; ++i) { iL[i] = dist(rng); iR[i] = dist(rng); }
            eng.processStereoBlock(iL.data(), iR.data(), oL.data(), oR.data());
        }

        // Toggle OFF -> run 1 second of pure digital silence (verifying DirectSleep CPU & clearing dirty FDLs)
        p.spatialEnabled = false;
        eng.publishParams(p);
        iL.fill(0.0f); iR.fill(0.0f);
        g_rtAllocCount = 0;
        g_forbidRtAlloc = true;
        for (int b = 0; b < 10; ++b) eng.processStereoBlock(iL.data(), iR.data(), oL.data(), oR.data());

        const auto t0 = std::chrono::steady_clock::now();
        for (int b = 0; b < 188; ++b) eng.processStereoBlock(iL.data(), iR.data(), oL.data(), oR.data());
        const double sleepCpuPct = 100.0 * std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count() / (188.0 * 256.0 / 48000.0);

        // Verify all 32 radar sectors are zeroed in DirectSleep (0-FPS idle gate!)
        float maxSleepRadar = 0.0f;
        for (int s = 0; s < kRadarSectors; ++s) {
            maxSleepRadar = std::max(maxSleepRadar, eng.meters().radarSector[s].load(std::memory_order_relaxed));
        }

        // Wake back up while STILL feeding pure digital silence -> MUST leak 0.0f stale reverb AND actually reach Active!
        p.spatialEnabled = true;
        eng.publishParams(p);
        float maxLeak = 0.0f;
        for (int b = 0; b < 60; ++b) {
            eng.processStereoBlock(iL.data(), iR.data(), oL.data(), oR.data());
            for (int i = 0; i < 256; ++i) {
                maxLeak = std::max(maxLeak, std::max(std::abs(oL[i]), std::abs(oR[i])));
            }
        }
        g_forbidRtAlloc = false;
        const int wakeLat = eng.currentAlgoLatencySamples();
        CHECK(g_rtAllocCount == 0 && maxSleepRadar == 0.0f && maxLeak < 1e-6f && sleepCpuPct < 1.5 && wakeLat > 2000,
              "DirectSleep idle CPU=%.2f%% (<1.5%%), radarMax=%.2e, wakeupStaleLeak=%.2e (<1e-6), wakeLat=%d (>2000), allocs=%d",
              sleepCpuPct, maxSleepRadar, maxLeak, wakeLat, g_rtAllocCount);
    }

    // 3. 60 Hz LR4 Sub-Bass + Broadband Continuity (Zero Micro-Pause / Silence Hole on ON -> OFF -> ON)
    {
        auto engP = std::make_unique<SpatialEngine>();
        auto& eng = *engP;
        eng.prepare(48000);
        SpatialParams p{};
        p.spatialEnabled = true;
        p.engineMode = EngineMode::WideStage3OA;
        p.roomProfile = RoomProfile::Ambient;
        p.latencyMode = LatencyMode::MusicBalanced;
        p.bassBypassEnabled = true;
        p.bassBypassHz = 80.0f;
        eng.publishParams(p);

        std::array<float, 256> iL{}, iR{}, oL{}, oR{};
        auto genBassBlock = [&](int blk) {
            for (int i = 0; i < 256; ++i) {
                const float t = static_cast<float>(blk * 256 + i) / 48000.0f;
                const float s = 0.35f * std::sin(2.0f * kPi * 60.0f * t);
                iL[i] = s; iR[i] = s;
            }
        };

        float minRmsSub = 1e9f;
        bool anyNan = false;
        g_rtAllocCount = 0;
        g_forbidRtAlloc = true;
        for (int b = 0; b < 140; ++b) {
            genBassBlock(b);
            if (b == 40) { p.spatialEnabled = false; eng.publishParams(p); }
            if (b == 70) { p.spatialEnabled = true;  eng.publishParams(p); }
            eng.processStereoBlock(iL.data(), iR.data(), oL.data(), oR.data());
            if (b >= 30) {
                double sq = 0.0;
                for (int i = 0; i < 256; ++i) {
                    if (!std::isfinite(oL[i]) || !std::isfinite(oR[i])) anyNan = true;
                    sq += 0.5 * (double(oL[i]) * oL[i] + double(oR[i]) * oR[i]);
                }
                minRmsSub = std::min(minRmsSub, static_cast<float>(std::sqrt(sq / 256.0)));
            }
        }
        g_forbidRtAlloc = false;
        // Dry 0.35 sine RMS = 0.2475; verify no sub-bass hole drops below 0.14 AND engine truly reached Active!
        const int subWakeLat = eng.currentAlgoLatencySamples();
        CHECK(g_rtAllocCount == 0 && !anyNan && minRmsSub > 0.14f && subWakeLat > 1000,
              "60 Hz LR4 Sub-Bass ON->OFF->ON continuity (zero silence hole): minBlockRms=%.4f (>0.14), wakeLat=%d (>1000), allocs=%d",
              minRmsSub, subWakeLat, g_rtAllocCount);
    }

    // 4. Workshop Sleep-Switch (Non-STFT -> STFT Script Compiled While Asleep) Wakeup 0-Silence-Hole Gate
    {
        auto engP = std::make_unique<SpatialEngine>();
        auto& eng = *engP;
        eng.prepare(48000);
        const char* nonStftScript = R"SSFX(-- @ssfx: 1.0
-- @title: Direct LR
function update(t, dt, meter, out)
    out.room("direct")
    out.add("L",  30, 0, 1.0)
    out.add("R", -30, 0, 1.0)
end
)SSFX";
        const char* stftScript = R"SSFX(-- @ssfx: 1.0
-- @title: STFT Center Side
function update(t, dt, meter, out)
    out.room("ambient")
    out.add("C",      0, 0, 1.0, { room = 0.4 })
    out.add("SideL", 90, 0, 1.0, { room = 0.6 })
    out.add("SideR",-90, 0, 1.0, { room = 0.6 })
end
)SSFX";

        auto c1 = eng.compileAndPublishWorkshopScript(nonStftScript);
        CHECK(c1.ok, "Workshop non-STFT script compiled");
        SpatialParams p{};
        p.spatialEnabled = true;
        p.workshopEnabled = true;
        eng.publishParams(p);

        std::array<float, 256> iL{}, iR{}, oL{}, oR{};
        auto genBroadband = [&](int blk) {
            for (int i = 0; i < 256; ++i) {
                const float t = static_cast<float>(blk * 256 + i) / 48000.0f;
                const float m = 0.18f * std::sin(2.0f * kPi * 350.0f * t) + 0.15f * std::sin(2.0f * kPi * 1100.0f * t);
                const float s = 0.12f * std::sin(2.0f * kPi * 720.0f * t);
                iL[i] = m + s; iR[i] = m - s;
            }
        };
        for (int b = 0; b < 25; ++b) {
            genBroadband(b);
            eng.processStereoBlock(iL.data(), iR.data(), oL.data(), oR.data());
        }
        // Enter DirectSleep
        p.spatialEnabled = false;
        eng.publishParams(p);
        for (int b = 25; b < 45; ++b) {
            genBroadband(b);
            eng.processStereoBlock(iL.data(), iR.data(), oL.data(), oR.data());
        }
        // Compile a brand-new STFT Workshop script while asleep!
        auto c2 = eng.compileAndPublishWorkshopScript(stftScript);
        CHECK(c2.ok, "Workshop STFT script compiled while in DirectSleep");

        p.spatialEnabled = true;
        eng.publishParams(p);
        float minWsRms = 1e9f;
        g_rtAllocCount = 0;
        g_forbidRtAlloc = true;
        for (int b = 45; b < 110; ++b) {
            genBroadband(b);
            eng.processStereoBlock(iL.data(), iR.data(), oL.data(), oR.data());
            double sq = 0.0;
            for (int i = 0; i < 256; ++i) sq += 0.5 * (double(oL[i]) * oL[i] + double(oR[i]) * oR[i]);
            minWsRms = std::min(minWsRms, static_cast<float>(std::sqrt(sq / 256.0)));
        }
        g_forbidRtAlloc = false;
        const int wsWakeLat = eng.currentAlgoLatencySamples();
        CHECK(g_rtAllocCount == 0 && minWsRms > 0.08f && wsWakeLat > 900,
              "Workshop sleep-switch (0-STFT -> STFT) wakeup continuity (0 silence pit): minBlockRms=%.4f (>0.08), wakeLat=%d (>900), allocs=%d",
              minWsRms, wsWakeLat, g_rtAllocCount);
    }

    // 5. AdjustableRoom3OADecoder Sleep-Switch (CinemaHall -> ConcertHall) Must Not Drop New Room!
    {
        auto engP = std::make_unique<SpatialEngine>();
        auto refP = std::make_unique<SpatialEngine>();
        engP->prepare(48000);
        refP->prepare(48000);

        SpatialParams p{};
        p.spatialEnabled = true;
        p.engineMode = EngineMode::WideStage3OA;
        p.roomProfile = RoomProfile::Ambient;
        p.virtualRoom = VirtualRoom::CinemaHall;
        p.listeningDistanceM = 4.5f;
        engP->publishParams(p);
        engP->waitForAdjustableRoomIdle();

        std::array<float, 256> iL{}, iR{}, oL{}, oR{}, rL{}, rR{};
        for (int i = 0; i < 256; ++i) {
            const float t = static_cast<float>(i) / 48000.0f;
            iL[i] = 0.25f * std::sin(2.0f * kPi * 440.0f * t);
            iR[i] = 0.25f * std::sin(2.0f * kPi * 660.0f * t);
        }
        for (int b = 0; b < 30; ++b) engP->processStereoBlock(iL.data(), iR.data(), oL.data(), oR.data());

        // Enter DirectSleep, then switch to ConcertHall while asleep!
        p.spatialEnabled = false;
        engP->publishParams(p);
        for (int b = 0; b < 15; ++b) engP->processStereoBlock(iL.data(), iR.data(), oL.data(), oR.data());

        p.virtualRoom = VirtualRoom::ConcertHall;
        p.listeningDistanceM = 6.0f;
        engP->publishParams(p);
        engP->waitForAdjustableRoomIdle();

        // Wake up -> must immediately adopt ConcertHall, matching a pristine ConcertHall engine!
        p.spatialEnabled = true;
        engP->publishParams(p);
        refP->publishParams(p);
        refP->waitForAdjustableRoomIdle();

        double diffE = 0.0, refE = 0.0;
        for (int b = 0; b < 120; ++b) {
            for (int i = 0; i < 256; ++i) {
                const float t = static_cast<float>(b * 256 + i) / 48000.0f;
                iL[i] = 0.20f * std::sin(2.0f * kPi * 440.0f * t);
                iR[i] = 0.20f * std::sin(2.0f * kPi * 660.0f * t);
            }
            engP->processStereoBlock(iL.data(), iR.data(), oL.data(), oR.data());
            refP->processStereoBlock(iL.data(), iR.data(), rL.data(), rR.data());
            if (b >= 90) {
                for (int i = 0; i < 256; ++i) {
                    const double dL = oL[i] - rL[i];
                    const double dR = oR[i] - rR[i];
                    diffE += dL * dL + dR * dR;
                    refE  += double(rL[i]) * rL[i] + double(rR[i]) * rR[i];
                }
            }
        }
        const double relErr = std::sqrt(diffE / std::max(refE, 1e-12));
        CHECK(relErr < 0.02,
              "AdjustableRoom sleep-switch CinemaHall -> ConcertHall adopted cleanly (vs pristine ConcertHall relErr=%.4f < 0.02)",
              relErr);
    }

    // 6. Post-Chain Retention (Pro-Q + PersonalHearing + VolumeLeveler) in DirectSleep & Wakeup Continuity
    {
        auto engP = std::make_unique<SpatialEngine>();
        auto& eng = *engP;
        eng.prepare(48000);

        SpatialParams p{};
        p.spatialEnabled = true;
        p.latencyMode = LatencyMode::MusicHighRes;
        p.levelerStrength = LevelerStrength::Strong;
        p.flavorEqEnabled = true;
        p.flavorPeqCount = 1;
        p.flavorPeq[0] = { true, 0, 2000.0f, +6.0f, 1.4f };
        p.personalHearingEnabled = true;
        p.personalHearingStrength = 1.0f;
        p.personalBalanceDb = -4.0f; // Left noticeably louder than Right
        eng.publishParams(p);

        std::array<float, 256> iL{}, iR{}, oL{}, oR{};
        auto genQuietDialogue = [&](int blk) {
            for (int i = 0; i < 256; ++i) {
                const float t = static_cast<float>(blk * 256 + i) / 48000.0f;
                // ~ -40 LUFS quiet speech-band signal
                const float s = 0.012f * std::sin(2.0f * kPi * 1000.0f * t) +
                                0.008f * std::sin(2.0f * kPi * 2000.0f * t);
                iL[i] = s; iR[i] = s;
            }
        };

        for (int b = 0; b < 120; ++b) {
            genQuietDialogue(b);
            eng.processStereoBlock(iL.data(), iR.data(), oL.data(), oR.data());
        }
        const float activeLvlDb = eng.meters().levelerGainDb.load(std::memory_order_relaxed);

        // Toggle OFF -> DirectSleep: EQ, PersonalHearing (L > R), and VolumeLeveler MUST stay active!
        p.spatialEnabled = false;
        eng.publishParams(p);
        double sleepEL = 0.0, sleepER = 0.0;
        for (int b = 120; b < 200; ++b) {
            genQuietDialogue(b);
            eng.processStereoBlock(iL.data(), iR.data(), oL.data(), oR.data());
            if (b >= 150) {
                for (int i = 0; i < 256; ++i) {
                    sleepEL += double(oL[i]) * oL[i];
                    sleepER += double(oR[i]) * oR[i];
                }
            }
        }
        const float sleepLvlDb = eng.meters().levelerGainDb.load(std::memory_order_relaxed);
        const double lrDiffDb = 10.0 * std::log10(std::max(sleepEL, 1e-18) / std::max(sleepER, 1e-18));

        // Wake back up into MusicHighRes -> verify leveler gain NEVER collapses due to empty dryRing!
        p.spatialEnabled = true;
        eng.publishParams(p);
        float minWakeLvlDb = 100.0f;
        for (int b = 200; b < 260; ++b) {
            genQuietDialogue(b);
            eng.processStereoBlock(iL.data(), iR.data(), oL.data(), oR.data());
            minWakeLvlDb = std::min(minWakeLvlDb, eng.meters().levelerGainDb.load(std::memory_order_relaxed));
        }
        const int lvlWakeLat = eng.currentAlgoLatencySamples();
        CHECK(sleepLvlDb > 2.0f && lrDiffDb > 2.5 && (sleepLvlDb - minWakeLvlDb) < 1.2f && lvlWakeLat > 2000,
              "DirectSleep retains Post-Chain (activeLvl=+%.2f dB, sleepLvl=+%.2f dB, minWakeLvl=+%.2f dB, earBal=%.2f dB, wakeLat=%d)",
              activeLvlDb, sleepLvlDb, minWakeLvlDb, lrDiffDb, lvlWakeLat);
    }

    // 7. Home Theater Native 7.1 Zero +3.01 dB Overshoot & Zero Deadlock
    {
        auto engP = std::make_unique<SpatialEngine>();
        auto& eng = *engP;
        eng.prepare(48000);
        SpatialParams p{};
        p.spatialEnabled = true;
        p.outputTarget = OutputTarget::HomeTheater71;
        p.inputOverride = InputOverride::ForceNativeSurround;
        eng.publishParams(p);

        std::array<std::array<float, 256>, 8> in8{}, out8{};
        const float* inP[8]; float* outP[8];
        for (int c = 0; c < 8; ++c) { inP[c] = in8[c].data(); outP[c] = out8[c].data(); }
        float maxPk = 0.0f;
        for (int b = 0; b < 40; ++b) {
            if (b == 10 || b == 25) { p.spatialEnabled = false; eng.publishParams(p); }
            if (b == 18 || b == 32) { p.spatialEnabled = true;  eng.publishParams(p); }
            for (int i = 0; i < 256; ++i) {
                const float s = 0.80f * std::sin(2.0f * kPi * 500.0f * static_cast<float>(b * 256 + i) / 48000.0f);
                for (int c = 0; c < 8; ++c) in8[c][i] = s;
            }
            eng.processBlock(inP, 8, outP, 8);
            for (int c = 0; c < 8; ++c) {
                for (int i = 0; i < 256; ++i) maxPk = std::max(maxPk, std::abs(out8[c][i]));
            }
        }
        CHECK(maxPk <= 0.82f && eng.currentAlgoLatencySamples() == 96,
              "HomeTheater Native 7.1 toggle: maxPeak=%.4f (<=0.82, zero +3 dB bump), lat=%d",
              maxPk, eng.currentAlgoLatencySamples());
    }

    // 8. hpCalOnlyWhenSpatialOn=true Lockstep Gate (Zero Phantom EQ Blip During WarmingToActive Double-Tap!)
    {
        auto engP = std::make_unique<SpatialEngine>();
        auto refP = std::make_unique<SpatialEngine>();
        engP->prepare(48000);
        refP->prepare(48000);

        SpatialParams p{};
        p.spatialEnabled = false;
        p.latencyMode = LatencyMode::MusicHighRes;
        p.hpCalEqEnabled = true;
        p.hpCalOnlyWhenSpatialOn = true;
        p.hpCalBypassInHomeTheater = true;
        p.hpCalPeqCount = 1;
        p.hpCalPeq[0] = { true, 0, 1000.0f, +6.0f, 1.4f };

        SpatialParams pRef = p;
        pRef.hpCalEqEnabled = false;
        engP->publishParams(p);
        refP->publishParams(pRef);

        std::array<float, 256> iL{}, iR{}, oL{}, oR{}, rL{}, rR{};
        float maxPhantomDiff = 0.0f;
        for (int b = 0; b < 30; ++b) {
            for (int i = 0; i < 256; ++i) {
                const float s = 0.25f * std::sin(2.0f * kPi * 1000.0f * static_cast<float>(b * 256 + i) / 48000.0f);
                iL[i] = s; iR[i] = s;
            }
            // Rapid OFF -> ON (only 3 blocks = 16 ms, strictly inside MusicHighRes 50 ms warmup!) -> OFF
            if (b == 10) { p.spatialEnabled = true;  engP->publishParams(p); }
            if (b == 13) { p.spatialEnabled = false; engP->publishParams(p); }
            engP->processStereoBlock(iL.data(), iR.data(), oL.data(), oR.data());
            refP->processStereoBlock(iL.data(), iR.data(), rL.data(), rR.data());
            for (int i = 0; i < 256; ++i) {
                maxPhantomDiff = std::max(maxPhantomDiff, std::max(std::abs(oL[i] - rL[i]), std::abs(oR[i] - rR[i])));
            }
        }
        CHECK(maxPhantomDiff < 1e-5f,
              "hpCalOnlyWhenSpatialOn rapid double-tap in WarmingToActive: maxPhantomDiff=%.2e (<1e-5, zero timbre blip)",
              maxPhantomDiff);
    }

    // 9. Torture Stress: Rapid 1/2-Block Toggling, Mid-Fade Topology Switches, Radar Ghost Drain, 22050 Hz Cascade, Mono nOut=1
    {
        auto engP = std::make_unique<SpatialEngine>();
        auto& eng = *engP;
        eng.prepare(48000);

        // 9a: Radar ghost-burst drain check across DirectSleep
        SpatialParams p{};
        p.spatialEnabled = false;
        eng.publishParams(p);
        std::array<float, 256> z{}, oL{}, oR{};
        eng.radarAuditionMut().triggerSpeaker(0); // Clicked while sleeping!
        for (int b = 0; b < 12; ++b) eng.processStereoBlock(z.data(), z.data(), oL.data(), oR.data());
        p.spatialEnabled = true;
        eng.publishParams(p);
        float maxGhostBurst = 0.0f;
        for (int b = 0; b < 40; ++b) {
            eng.processStereoBlock(z.data(), z.data(), oL.data(), oR.data());
            for (int i = 0; i < 256; ++i) maxGhostBurst = std::max(maxGhostBurst, std::max(std::abs(oL[i]), std::abs(oR[i])));
        }
        CHECK(maxGhostBurst < 1e-6f && eng.currentAlgoLatencySamples() > 1000,
              "Headphones DirectSleep drains RadarAudition trigger cleanly: ghostPeak=%.2e (<1e-6), wakeLat=%d",
              maxGhostBurst, eng.currentAlgoLatencySamples());

        // 9b: Rapid 1-block & 2-block toggling + simultaneous topology switches + mono output nOut=1
        std::mt19937 rng(7777);
        std::uniform_real_distribution<float> dist(-0.25f, 0.25f);
        std::array<std::array<float, 256>, 8> inBuf{}, outBuf{};
        const float* inP[8]; float* outP[8];
        for (int c = 0; c < 8; ++c) { inP[c] = inBuf[c].data(); outP[c] = outBuf[c].data(); }
        bool anyNan = false;
        g_rtAllocCount = 0;
        g_forbidRtAlloc = true;
        for (int b = 0; b < 240; ++b) {
            for (int i = 0; i < 256; ++i) { inBuf[0][i] = dist(rng); inBuf[1][i] = dist(rng); }
            if (b % 2 == 0) p.spatialEnabled = !p.spatialEnabled;
            if (b == 40) p.latencyMode = LatencyMode::VideoLowLatency;
            if (b == 80) p.roomProfile = RoomProfile::Direct;
            if (b == 120) p.engineMode = EngineMode::WideStage71OBR;
            if (b == 160) p.bypassAllEffects = true;
            if (b == 175) { p.bypassAllEffects = false; p.spatialEnabled = true; }
            eng.publishParams(p);
            const int nOutNow = (b >= 200) ? 1 : 2; // Tests mono nOut=1 guard cleanly!
            eng.processBlock(inP, 2, outP, nOutNow);
            for (int c = 0; c < nOutNow; ++c) {
                for (int i = 0; i < 256; ++i) {
                    if (!std::isfinite(outBuf[c][i])) anyNan = true;
                }
            }
        }
        g_forbidRtAlloc = false;
        CHECK(g_rtAllocCount == 0 && !anyNan,
              "Rapid 1/2-block toggle + mid-fade topology + bypassAllEffects + mono nOut=1: allocs=%d, nan=%d",
              g_rtAllocCount, anyNan ? 1 : 0);

        // 9c: 22050 Hz mid-block 3-state cascade (transitionFadeTotal_ = 220 < kBlockSize = 256)
        eng.prepare(22050);
        SpatialParams p22{};
        p22.spatialEnabled = false;
        p22.engineMode = EngineMode::VirtualStereo20;
        p22.roomProfile = RoomProfile::Direct;
        eng.publishParams(p22);
        for (int b = 0; b < 5; ++b) eng.processStereoBlock(z.data(), z.data(), oL.data(), oR.data());
        p22.spatialEnabled = true;
        eng.publishParams(p22);
        bool nan22 = false;
        for (int b = 0; b < 15; ++b) {
            for (int i = 0; i < 256; ++i) { z[i] = 0.2f * std::sin(2.0f * kPi * 400.0f * static_cast<float>(b * 256 + i) / 22050.0f); }
            eng.processStereoBlock(z.data(), z.data(), oL.data(), oR.data());
            for (int i = 0; i < 256; ++i) if (!std::isfinite(oL[i]) || !std::isfinite(oR[i])) nan22 = true;
        }
        CHECK(!nan22 && eng.currentAlgoLatencySamples() > 44,
              "22050 Hz mid-block WarmingToActive->FadingToActive->Active cascade: nan=%d, activeLat=%d",
              nan22 ? 1 : 0, eng.currentAlgoLatencySamples());
    }
}

int main() {
    testShAccuracy();
    testStftLatencyAndCola();
    testPhaseSweepZeroSingularity();
    testAllPassDiffuseIsotropyAndFlatness();
    testLr4CrossoverAlignment();
    testZeroRtAllocAndCpu();
    testHrirSelfDerivation();
    testMovieDirectionalAndDualSource();
    testAntiPhaseStability();
    testNative71BypassAndHotExplosionGuard();
    testNative71LfeDryAndPhaseAlignment();
    testNative71SurroundTrimAndDialogueBoost();
    testPostBinauralHpCalEqIsolationAndBitExactMusic();
    testDolbyVolumeLeveler();
    testZeroOvershootLookaheadLimiter();
    testVocalDirectMixAndEqStrengthFixes();
    testFullEngineOffInvarianceAndLevelerRtSafety();
    testWorkshopOffBitExactInvariance();
    testWorkshopSecuritySandboxAndLimiter();
    testWorkshopZeroRtAllocAndEndurance();
    testWorkshopPresetsRotationAndPasteExtractor();
    testWorkshopBlindAiPromptsAndRedTeamRegressions();
    testAutoEqCalibratorAndClicklessHpCal();
    testUnifiedProQAndThreeTargetSystem();
    testEqOptimizationBitParityAndPerf();
    testV13ThreeLayerEqPersonalHearingAndDiscretePinna();
    testV14NativeSofaImportAndHardening();
    testV15Phase2Sofa3OAMagLSAndRoom();
    testV16UnifiedEqMasterAndCombinedPreamp();
    testV17AdjustableRoomCinemaAndDistance();
    testUnifiedLowLatencyDirectBypass();

    std::printf("\n============================================\n");
    std::printf("Phase 1+P0+Workshop+AutoEq+SOFA DSP Objective Tests: %s (failures=%d)\n",
                g_failures == 0 ? "ALL PASSED" : "FAILED", g_failures);
    return g_failures == 0 ? 0 : 1;
}
