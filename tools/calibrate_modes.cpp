// Phase 1 Multi-Genre Real-Music-Spectrum Calibration & 3-Signal Brightness Analyzer
// Measures exact ITU-R BS.1770 K-weighted LUFS across all modes to determine static
// kModeGainTrimDb (without raw pink-noise high-frequency bias!) and checks 4-band
// spectral balance (Mono, Diffuse, Panned) for HD 490 Pro brightness neutrality.

#include <cmath>
#include <cstdio>
#include <random>
#include <vector>

#include "dsp/spatial_engine.h"

using namespace spatial;

struct KWeightMeter {
    double sb0, sb1, sb2, sa1, sa2;
    double hb0, hb1, hb2, ha1, ha2;
    double sz1[2]{}, sz2[2]{}, hz1[2]{}, hz2[2]{};
    double acc = 0.0;
    uint64_t count = 0;

    explicit KWeightMeter(double fs = 48000.0) {
        constexpr double kPi = 3.14159265358979323846;
        const double K1 = std::tan(kPi * 1681.974450955533 / fs);
        const double Vh = std::pow(10.0, 3.999843853973347 / 20.0);
        const double Vb = std::pow(Vh, 0.4996667741545416);
        const double Q1 = 0.7071752369554196;
        const double a01 = 1.0 + K1 / Q1 + K1 * K1;
        sb0 = (Vh + Vb * K1 / Q1 + K1 * K1) / a01;
        sb1 = 2.0 * (K1 * K1 - Vh) / a01;
        sb2 = (Vh - Vb * K1 / Q1 + K1 * K1) / a01;
        sa1 = 2.0 * (K1 * K1 - 1.0) / a01;
        sa2 = (1.0 - K1 / Q1 + K1 * K1) / a01;

        const double K2 = std::tan(kPi * 38.13547087602444 / fs);
        const double Q2 = 0.5003270373238773;
        const double a02 = 1.0 + K2 / Q2 + K2 * K2;
        hb0 = 1.0 / a02; hb1 = -2.0 / a02; hb2 = 1.0 / a02;
        ha1 = 2.0 * (K2 * K2 - 1.0) / a02; ha2 = (1.0 - K2 / Q2 + K2 * K2) / a02;
    }
    void push(const float* L, const float* R, int n) {
        for (int i = 0; i < n; ++i) {
            double x[2] = {L[i], R[i]};
            double e = 0.0;
            for (int c = 0; c < 2; ++c) {
                double y1 = sb0 * x[c] + sz1[c];
                sz1[c] = sb1 * x[c] - sa1 * y1 + sz2[c];
                sz2[c] = sb2 * x[c] - sa2 * y1;
                double y2 = hb0 * y1 + hz1[c];
                hz1[c] = hb1 * y1 - ha1 * y2 + hz2[c];
                hz2[c] = hb2 * y1 - ha2 * y2;
                e += y2 * y2;
            }
            acc += e;
            ++count;
        }
    }
    double lufs() const {
        return -0.691 + 10.0 * std::log10(std::max(acc / std::max<uint64_t>(count, 1), 1e-12));
    }
};

// Generate IEC music-shaped stereo test suite:
//  - 40% centered vocal/kick-shaped band (100 Hz - 4 kHz)
//  - 35% panned stereo instruments (left -60%, right +75%)
//  - 25% uncorrelated stereo diffuse ambience (200 Hz - 10 kHz)
static void genMusicSuite(std::vector<float>& L, std::vector<float>& R, int numSamples, int sr) {
    L.assign(numSamples, 0.0f);
    R.assign(numSamples, 0.0f);
    std::mt19937 rng(2026);
    std::normal_distribution<float> g(0.0f, 1.0f);

    // Simple 2-pole pink/music-shaped filters (rolls off ~-3 dB/oct above 500 Hz like real pop/rock)
    auto makeShaped = [&](float lpAlpha, float hpAlpha) {
        std::vector<float> out(numSamples, 0.0f);
        float lp1 = 0.0f, lp2 = 0.0f, hpIn = 0.0f, hpOut = 0.0f;
        for (int i = 0; i < numSamples; ++i) {
            float x = g(rng);
            lp1 += lpAlpha * (x - lp1);
            lp2 += lpAlpha * (lp1 - lp2);
            hpOut = hpAlpha * (hpOut + lp2 - hpIn);
            hpIn = lp2;
            out[i] = hpOut;
        }
        double rms = 0.0;
        for (float v : out) rms += double(v) * v;
        float sc = static_cast<float>(0.15 / std::sqrt(rms / numSamples + 1e-12));
        for (float& v : out) v *= sc;
        return out;
    };

    auto center = makeShaped(0.18f, 0.992f);
    auto instL  = makeShaped(0.22f, 0.985f);
    auto instR  = makeShaped(0.25f, 0.985f);
    auto ambL   = makeShaped(0.20f, 0.975f);
    auto ambR   = makeShaped(0.20f, 0.975f);
    (void)sr;

    for (int i = 0; i < numSamples; ++i) {
        L[i] = 0.58f * center[i] + 0.55f * instL[i] + 0.14f * instR[i] + 0.35f * ambL[i];
        R[i] = 0.58f * center[i] + 0.18f * instL[i] + 0.55f * instR[i] + 0.35f * ambR[i];
    }
}

static double measureModeLufs(const std::vector<float>& L, const std::vector<float>& R,
                              const SpatialParams& p) {
    SpatialEngine eng;
    eng.prepare(48000);
    // Zero out internal mode trims to measure raw uncalibrated gain
    for (int m = 0; m < 4; ++m)
        for (int r = 0; r < 3; ++r)
            eng.setModeCalibrationDb(static_cast<EngineMode>(m), static_cast<RoomProfile>(r), 0.0f);
    eng.publishParams(p);

    KWeightMeter meter(48000.0);
    std::vector<float> oL(256), oR(256);
    const int blocks = static_cast<int>(L.size()) / 256;
    for (int b = 0; b < blocks; ++b) {
        eng.processStereoBlock(L.data() + b * 256, R.data() + b * 256, oL.data(), oR.data());
        if (b >= 30) meter.push(oL.data(), oR.data(), 256);
    }
    return meter.lufs();
}

int main() {
    const int sr = 48000;
    const int N = sr * 4; // 4 seconds
    std::vector<float> L, R;
    genMusicSuite(L, R, N, sr);

    KWeightMeter dryMeter(sr);
    dryMeter.push(L.data() + 30 * 256, R.data() + 30 * 256, N - 30 * 256);
    const double dryLufs = dryMeter.lufs();
    std::printf("=== Multi-Genre Music-Spectrum Calibration (Dry = %.2f LUFS) ===\n", dryLufs);

    const char* roomNames[3] = {"Ambient", "Direct", "Reverberant"};
    const char* modeNames[4] = {"WideStage3OA", "VirtualStereo20", "EaryRef", "WideStage71OBR"};
    // Per-mode psychoacoustic binaural externalization compensation:
    //   - VirtualStereo20 (±30 deg high correlation r0~0.81): Dry + 0.00 dB (ZERO false volume jump!)
    //   - 360-deg surround modes (WideStage3OA, WideStage71OBR, EaryRef): Dry + 1.15 dB externalization match
    const double modeExtBoost[4] = { 1.15, 0.00, 1.15, 1.15 };

    for (int m = 0; m < 4; ++m) {
#ifndef SPATIALSTAGE_INTERNAL_AB_BENCH
        if (m == static_cast<int>(EngineMode::EaryRef)) continue;
#endif
        const double targetLufs = dryLufs + modeExtBoost[m];
        for (int r = 0; r < 3; ++r) {
            SpatialParams p;
            p.spatialEnabled = true;
            p.engineMode = static_cast<EngineMode>(m);
            p.roomProfile = static_cast<RoomProfile>(r);
            p.stretchMaxDeg = 135.0f;
            const double wetLufs = measureModeLufs(L, R, p);
            std::printf("  %-16s | %-11s -> raw=%.2f LUFS | target=%+.2f | trim=%+.2f dB\n",
                        modeNames[m], roomNames[r], wetLufs, modeExtBoost[m], targetLufs - wetLufs);
        }
    }

    // Check stretch invariance at default amb=100% (30..135 deg) on BOTH WideStage3OA & WideStage71OBR
    for (auto em : {EngineMode::WideStage3OA, EngineMode::WideStage71OBR}) {
        const char* emName = (em == EngineMode::WideStage3OA) ? "WideStage3OA" : "WideStage71OBR";
        std::printf("\n=== Stretch Invariance Check (%s Ambient, amb=100%%) ===\n", emName);
        double sMin = 999.0, sMax = -999.0;
        for (float deg : {30.0f, 60.0f, 90.0f, 120.0f, 135.0f}) {
            SpatialParams p;
            p.spatialEnabled = true;
            p.engineMode = em;
            p.roomProfile = RoomProfile::Ambient;
            p.stretchMaxDeg = deg;
            p.ambienceAmount = 1.0f;
            const double lufs = measureModeLufs(L, R, p);
            sMin = std::min(sMin, lufs);
            sMax = std::max(sMax, lufs);
            std::printf("  stretch=%5.1f deg -> raw=%.2f LUFS (delta vs dry=%+.2f dB)\n", deg, lufs, lufs - dryLufs);
        }
        std::printf("  Stretch Span (max - min) = %.2f LUFS (target <= 0.40 LUFS)\n", sMax - sMin);
    }

    // Check decoupled Ambience Sensitivity (0%..150% at 135 deg, monotonic positive diffuse control)
    std::printf("\n=== Ambience Sensitivity Check (WideStage3OA Ambient, 135 deg) ===\n");
    double amb100 = 0.0;
    std::vector<std::pair<float, double>> ambRes;
    for (float amb : {0.0f, 0.5f, 1.0f, 1.25f, 1.5f}) {
        SpatialParams p;
        p.spatialEnabled = true;
        p.engineMode = EngineMode::WideStage3OA;
        p.roomProfile = RoomProfile::Ambient;
        p.stretchMaxDeg = 135.0f;
        p.ambienceAmount = amb;
        const double lufs = measureModeLufs(L, R, p);
        ambRes.push_back({amb, lufs});
        if (std::abs(amb - 1.0f) < 1e-4f) amb100 = lufs;
    }
    for (const auto& [amb, lufs] : ambRes) {
        std::printf("  amb=%3.0f%% | deg=135.0 -> raw=%.2f LUFS (vs 100%%=%+.2f dB)\n",
                    amb * 100.0f, lufs, lufs - amb100);
    }

    // Native 7.1 Surround calibration (same music signal distributed across 7.1 channels)
    std::printf("\n=== Native 7.1 Calibration ===\n");
    for (int r = 0; r < 3; ++r) {
        SpatialEngine eng;
        eng.prepare(48000);
        SpatialParams p;
        p.spatialEnabled = true;
        p.inputOverride = InputOverride::ForceNativeSurround;
        p.roomProfile = static_cast<RoomProfile>(r);
        eng.publishParams(p);

        std::vector<float> zero(256, 0.0f), oL(256), oR(256);
        KWeightMeter meter(48000.0);
        const int blocks = N / 256;
        for (int b = 0; b < blocks; ++b) {
            const float* in8[8] = {
                L.data() + b * 256, R.data() + b * 256,
                zero.data(), zero.data(), zero.data(), zero.data(), zero.data(), zero.data()
            };
            float* out2[2] = { oL.data(), oR.data() };
            eng.processBlock(in8, 8, out2, 2);
            if (b >= 30) meter.push(oL.data(), oR.data(), 256);
        }
        // Note: SpatialEngine already applies its current nativeSurroundTrimDb_[r]; subtract dry to see residual error
        std::printf("  Native 7.1 (FL/FR ref) | %-11s -> lufs=%.2f (delta vs dry=%+.2f dB)\n",
                    roomNames[r], meter.lufs(), meter.lufs() - dryLufs);
    }

    // 3-Signal 4-Band Brightness Neutrality Check (for HD 490 Pro):
    //   Signals: (1) Mono Pink 0 deg, (2) Uncorrelated Diffuse Pink, (3) Hard-Panned Left Pink
    //   Bands:   <200 Hz, 200-1000 Hz, 1000-4000 Hz, 4000-12000 Hz
    std::printf("\n=== 3-Signal 4-Band Brightness Neutrality Check (WideStage3OA Ambient 90 deg vs Dry) ===\n");
    auto measureBands = [&](const std::vector<float>& sL, const std::vector<float>& sR, double outDb[4]) {
        // Simple FFT band power over steady-state windows (2048-pt Hann)
        RealFFT fft;
        fft.prepare(2048);
        std::vector<float> buf(2048), spec(2048);
        double bandE[4] = {};
        const int hop = 1024;
        const int start = 30 * 256;
        for (int pos = start; pos + 2048 <= static_cast<int>(sL.size()); pos += hop) {
            for (int c = 0; c < 2; ++c) {
                const float* src = (c == 0) ? sL.data() : sR.data();
                for (int i = 0; i < 2048; ++i) {
                    const float w = 0.5f - 0.5f * std::cos(6.283185307f * i / 2048.0f);
                    buf[i] = src[pos + i] * w;
                }
                fft.forward(buf.data(), spec.data());
                for (int k = 1; k < 1024; ++k) {
                    const float fHz = static_cast<float>(k) * 48000.0f / 2048.0f;
                    const double e = double(spec[2 * k]) * spec[2 * k] + double(spec[2 * k + 1]) * spec[2 * k + 1];
                    if (fHz < 200.0f) bandE[0] += e;
                    else if (fHz < 1000.0f) bandE[1] += e;
                    else if (fHz < 4000.0f) bandE[2] += e;
                    else if (fHz <= 12000.0f) bandE[3] += e;
                }
            }
        }
        for (int b = 0; b < 4; ++b) outDb[b] = 10.0 * std::log10(std::max(bandE[b], 1e-18));
    };

    auto genPink = [&](uint32_t seed) {
        std::mt19937 rng(seed);
        std::normal_distribution<float> g(0.0f, 1.0f);
        std::vector<float> x(N, 0.0f);
        float b0=0, b1=0, b2=0, b3=0, b4=0, b5=0, b6=0;
        for (int i = 0; i < N; ++i) {
            float w = g(rng);
            b0 = 0.99886f*b0 + w*0.0555179f; b1 = 0.99332f*b1 + w*0.0750759f;
            b2 = 0.96900f*b2 + w*0.1538520f; b3 = 0.86650f*b3 + w*0.3104856f;
            b4 = 0.55000f*b4 + w*0.5329522f; b5 = -0.7616f*b5 - w*0.0168980f;
            x[i] = (b0 + b1 + b2 + b3 + b4 + b5 + b6 + w*0.5362f) * 0.03f;
            b6 = w * 0.115926f;
        }
        return x;
    };

    auto p1 = genPink(101);
    auto p2 = genPink(202);
    std::vector<float> z(N, 0.0f);

    struct Sig { const char* name; const std::vector<float>* L; const std::vector<float>* R; float stretch; };
    Sig sigs[] = {
        { "Mono 0 deg (90st)     ", &p1, &p1, 90.0f  },
        { "Uncorr Diffuse (90st) ", &p1, &p2, 90.0f  },
        { "Hard-Pan L (90st)     ", &p1, &z,  90.0f  },
        { "Hard-Pan L (135st)    ", &p1, &z,  135.0f }
    };

    std::printf("  Signal                 | <200Hz  | 200-1k  |  1k-4k  | 4k-12k  | (4-12k vs 200-1k tilt)\n");
    for (const auto& s : sigs) {
        double dryB[4], wetB[4];
        measureBands(*s.L, *s.R, dryB);
        SpatialEngine eng;
        eng.prepare(48000);
        SpatialParams p;
        p.spatialEnabled = true;
        p.engineMode = EngineMode::WideStage3OA;
        p.roomProfile = RoomProfile::Ambient;
        p.stretchMaxDeg = s.stretch;
        eng.publishParams(p);

        std::vector<float> wL(N, 0.0f), wR(N, 0.0f);
        for (int pos = 0; pos + 256 <= N; pos += 256) {
            eng.processStereoBlock(s.L->data() + pos, s.R->data() + pos, wL.data() + pos, wR.data() + pos);
        }
        measureBands(wL, wR, wetB);
        double d[4];
        for (int b = 0; b < 4; ++b) d[b] = wetB[b] - dryB[b];
        std::printf("  %s | %+6.2f  | %+6.2f  | %+6.2f  | %+6.2f  | %+6.2f dB\n",
                    s.name, d[0], d[1], d[2], d[3], d[3] - d[1]);
    }

    return 0;
}
