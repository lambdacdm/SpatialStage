#include "dsp_test_common.h"

#include <cstring>

// Single authoritative Zero-RT-Allocation Guard + failure counter across all 5 TUs
thread_local bool g_forbidRtAlloc = false;
thread_local int g_rtAllocCount = 0;
int g_failures = 0;

void* operator new(std::size_t sz) {
    if (g_forbidRtAlloc) {
        ++g_rtAllocCount;
    }
    void* p = std::malloc(sz ? sz : 1);
    if (!p) throw std::bad_alloc();
    return p;
}
void* operator new[](std::size_t sz) {
    return ::operator new(sz);
}
void* operator new(std::size_t sz, std::align_val_t al) {
    if (g_forbidRtAlloc) {
        ++g_rtAllocCount;
    }
    const std::size_t align = static_cast<std::size_t>(al);
    const std::size_t req = sz ? sz : 1;
#if defined(_MSC_VER)
    void* p = _aligned_malloc(req, align);
#else
    void* p = std::aligned_alloc(align, ((req + align - 1) / align) * align);
#endif
    if (!p) throw std::bad_alloc();
    return p;
}
void* operator new[](std::size_t sz, std::align_val_t al) {
    return ::operator new(sz, al);
}
void operator delete(void* p) noexcept { std::free(p); }
void operator delete(void* p, std::size_t) noexcept { std::free(p); }
void operator delete[](void* p) noexcept { std::free(p); }
void operator delete[](void* p, std::size_t) noexcept { std::free(p); }
void operator delete(void* p, std::align_val_t) noexcept {
#if defined(_MSC_VER)
    _aligned_free(p);
#else
    std::free(p);
#endif
}
void operator delete(void* p, std::size_t, std::align_val_t al) noexcept {
    ::operator delete(p, al);
}
void operator delete[](void* p, std::align_val_t al) noexcept {
    ::operator delete(p, al);
}
void operator delete[](void* p, std::size_t, std::align_val_t al) noexcept {
    ::operator delete(p, al);
}

using namespace spatial;

void testShAccuracy() {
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

void testStftLatencyAndCola() {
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

void testPhaseSweepZeroSingularity() {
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

void testAllPassDiffuseIsotropyAndFlatness() {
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

void testLr4CrossoverAlignment() {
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

void testZeroRtAllocAndCpu() {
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

void testHrirSelfDerivation() {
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

void testMovieDirectionalAndDualSource() {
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

void testAntiPhaseStability() {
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

void testNative71BypassAndHotExplosionGuard() {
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

void testNative71LfeDryAndPhaseAlignment() {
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

void testNative71SurroundTrimAndDialogueBoost() {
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

void testPostBinauralHpCalEqIsolationAndBitExactMusic() {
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
void testDolbyVolumeLeveler() {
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
void testZeroOvershootLookaheadLimiter() {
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

void testVocalDirectMixAndEqStrengthFixes() {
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

void testFullEngineOffInvarianceAndLevelerRtSafety() {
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

int main(int argc, char** argv) {
    std::string filter;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--filter") == 0 && i + 1 < argc) {
            filter = argv[++i];
        } else if (std::strncmp(argv[i], "--filter=", 9) == 0) {
            filter = argv[i] + 9;
        }
    }

    struct TestEntry { const char* name; void (*fn)(); };
    static const TestEntry kTests[] = {
        { "testShAccuracy", testShAccuracy },
        { "testStftLatencyAndCola", testStftLatencyAndCola },
        { "testPhaseSweepZeroSingularity", testPhaseSweepZeroSingularity },
        { "testAllPassDiffuseIsotropyAndFlatness", testAllPassDiffuseIsotropyAndFlatness },
        { "testLr4CrossoverAlignment", testLr4CrossoverAlignment },
        { "testZeroRtAllocAndCpu", testZeroRtAllocAndCpu },
        { "testHrirSelfDerivation", testHrirSelfDerivation },
        { "testMovieDirectionalAndDualSource", testMovieDirectionalAndDualSource },
        { "testAntiPhaseStability", testAntiPhaseStability },
        { "testNative71BypassAndHotExplosionGuard", testNative71BypassAndHotExplosionGuard },
        { "testNative71LfeDryAndPhaseAlignment", testNative71LfeDryAndPhaseAlignment },
        { "testNative71SurroundTrimAndDialogueBoost", testNative71SurroundTrimAndDialogueBoost },
        { "testPostBinauralHpCalEqIsolationAndBitExactMusic", testPostBinauralHpCalEqIsolationAndBitExactMusic },
        { "testDolbyVolumeLeveler", testDolbyVolumeLeveler },
        { "testZeroOvershootLookaheadLimiter", testZeroOvershootLookaheadLimiter },
        { "testVocalDirectMixAndEqStrengthFixes", testVocalDirectMixAndEqStrengthFixes },
        { "testFullEngineOffInvarianceAndLevelerRtSafety", testFullEngineOffInvarianceAndLevelerRtSafety },
        { "testWorkshopOffBitExactInvariance", testWorkshopOffBitExactInvariance },
        { "testWorkshopSecuritySandboxAndLimiter", testWorkshopSecuritySandboxAndLimiter },
        { "testWorkshopZeroRtAllocAndEndurance", testWorkshopZeroRtAllocAndEndurance },
        { "testWorkshopPresetsRotationAndPasteExtractor", testWorkshopPresetsRotationAndPasteExtractor },
        { "testWorkshopBlindAiPromptsAndRedTeamRegressions", testWorkshopBlindAiPromptsAndRedTeamRegressions },
        { "testAutoEqCalibratorAndClicklessHpCal", testAutoEqCalibratorAndClicklessHpCal },
        { "testUnifiedProQAndThreeTargetSystem", testUnifiedProQAndThreeTargetSystem },
        { "testEqOptimizationBitParityAndPerf", testEqOptimizationBitParityAndPerf },
        { "testV13ThreeLayerEqPersonalHearingAndDiscretePinna", testV13ThreeLayerEqPersonalHearingAndDiscretePinna },
        { "testV14NativeSofaImportAndHardening", testV14NativeSofaImportAndHardening },
        { "testV15Phase2Sofa3OAMagLSAndRoom", testV15Phase2Sofa3OAMagLSAndRoom },
        { "testV16UnifiedEqMasterAndCombinedPreamp", testV16UnifiedEqMasterAndCombinedPreamp },
        { "testV17AdjustableRoomCinemaAndDistance", testV17AdjustableRoomCinemaAndDistance },
        { "testV18MultiEarUnified3OAPhysicalRooms", testV18MultiEarUnified3OAPhysicalRooms },
        { "testUnifiedLowLatencyDirectBypass", testUnifiedLowLatencyDirectBypass },
        { "testStep1BugFixesAndRegressions", testStep1BugFixesAndRegressions },
        { "testV18MultiSampleRateEngineAndDirectSleep", testV18MultiSampleRateEngineAndDirectSleep },
        { "testStep3ColdStartTablesLazyRamAndRoomAssets", testStep3ColdStartTablesLazyRamAndRoomAssets },
        { "testV18PolishSilenceSleepAndFusedMac", testV18PolishSilenceSleepAndFusedMac },
        { "testClicklessSceneAndRoomTransitions", testClicklessSceneAndRoomTransitions },
        { "testDevDirLiftZeroAndSoftGs", testDevDirLiftZeroAndSoftGs },
    };

    int ran = 0;
    for (const auto& t : kTests) {
        if (!filter.empty() && std::strstr(t.name, filter.c_str()) == nullptr) {
            continue;
        }
        ++ran;
        t.fn();
    }
    if (!filter.empty() && ran == 0) {
        std::printf("\n[FAIL] --filter '%s' matched 0 tests!\n", filter.c_str());
        return 1;
    }

    std::printf("\n============================================\n");
    std::printf("Phase 1+P0+Workshop+AutoEq+SOFA DSP Objective Tests: %s (ran=%d, failures=%d)\n",
                g_failures == 0 ? "ALL PASSED" : "FAILED", ran, g_failures);
    return g_failures == 0 ? 0 : 1;
}
