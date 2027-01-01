// Phase 1 Real-Music Ear Gate (Offline LUFS-Matched WAV Audition Bench)
// Usage:
//   render_wav_bench.exe <input_stereo.wav> <output_dir>
// Supports 16-bit PCM, 24-bit PCM, and 32-bit IEEE float WAV files.
// Exports equal-loudness blind A/B files for HD 490 Pro auditioning:
//   01_dry.wav
//   02_widestage_90_music.wav   (default sweet spot, 1024 STFT)
//   03_widestage_90_video.wav   (low-latency asymmetric STFT 2.67ms)
//   04_widestage_135_full.wav   (360 deg Eary-like stretch)
//   05_widestage_30_hall.wav    (Auro/concert hall conservative)
//   06_eary_ref.wav             (local Eary baseline reference)
//   07_stereo20_monitor.wav     (pure 2.0 virtual studio monitors)

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "dsp/spatial_engine.h"

using namespace spatial;
namespace fs = std::filesystem;

static bool readWavStereo(const std::string& path, int& outSr,
                          std::vector<float>& L, std::vector<float>& R) {
    std::ifstream f(path, std::ios::binary);
    if (!f) return false;
    char riff[4]; uint32_t riffSize; char wave[4];
    f.read(riff, 4); f.read(reinterpret_cast<char*>(&riffSize), 4); f.read(wave, 4);
    if (std::memcmp(riff, "RIFF", 4) != 0 || std::memcmp(wave, "WAVE", 4) != 0) return false;

    uint16_t audioFmt = 0, numCh = 0, bitsPerSample = 0;
    uint32_t sampleRate = 0;
    std::vector<uint8_t> rawData;

    while (f && !f.eof()) {
        char id[4]; uint32_t sz = 0;
        if (!f.read(id, 4) || !f.read(reinterpret_cast<char*>(&sz), 4)) break;
        if (std::memcmp(id, "fmt ", 4) == 0) {
            std::vector<uint8_t> fmt(sz);
            f.read(reinterpret_cast<char*>(fmt.data()), sz);
            std::memcpy(&audioFmt, fmt.data() + 0, 2);
            std::memcpy(&numCh, fmt.data() + 2, 2);
            std::memcpy(&sampleRate, fmt.data() + 4, 4);
            std::memcpy(&bitsPerSample, fmt.data() + 14, 2);
            if (audioFmt == 0xFFFE && sz >= 40) {
                uint16_t subFmt = 0;
                std::memcpy(&subFmt, fmt.data() + 24, 2);
                audioFmt = subFmt;
            }
        } else if (std::memcmp(id, "data", 4) == 0) {
            rawData.resize(sz);
            f.read(reinterpret_cast<char*>(rawData.data()), sz);
        } else {
            f.seekg(sz, std::ios::cur);
        }
        if (sz & 1) f.seekg(1, std::ios::cur);
    }

    if (numCh < 1 || sampleRate == 0 || rawData.empty()) return false;
    outSr = static_cast<int>(sampleRate);
    const int bytesPerSample = bitsPerSample / 8;
    const size_t nFrames = rawData.size() / (static_cast<size_t>(numCh) * bytesPerSample);
    L.resize(nFrames); R.resize(nFrames);

    auto readSample = [&](const uint8_t* p) -> float {
        if (audioFmt == 3 && bitsPerSample == 32) {
            float v; std::memcpy(&v, p, 4); return v;
        }
        if (audioFmt == 1 && bitsPerSample == 16) {
            int16_t v; std::memcpy(&v, p, 2); return static_cast<float>(v) / 32768.0f;
        }
        if (audioFmt == 1 && bitsPerSample == 24) {
            int32_t v = (p[0] << 8) | (p[1] << 16) | (p[2] << 24);
            return static_cast<float>(v >> 8) / 8388608.0f;
        }
        if (audioFmt == 1 && bitsPerSample == 32) {
            int32_t v; std::memcpy(&v, p, 4); return static_cast<float>(v) / 2147483648.0f;
        }
        return 0.0f;
    };

    for (size_t i = 0; i < nFrames; ++i) {
        const uint8_t* frame = rawData.data() + i * numCh * bytesPerSample;
        L[i] = readSample(frame);
        R[i] = (numCh >= 2) ? readSample(frame + bytesPerSample) : L[i];
    }
    return true;
}

static bool writeWavFloat32(const std::string& path, int sr,
                            const std::vector<float>& L, const std::vector<float>& R) {
    std::ofstream f(path, std::ios::binary);
    if (!f) return false;
    const uint32_t nFrames = static_cast<uint32_t>(L.size());
    const uint32_t dataSize = nFrames * 2 * 4;
    const uint32_t riffSize = 36 + dataSize;
    const uint16_t fmtTag = 3, ch = 2, blockAlign = 8, bits = 32;
    const uint32_t fmtSize = 16, sampleRate = static_cast<uint32_t>(sr), byteRate = sampleRate * blockAlign;

    f.write("RIFF", 4); f.write(reinterpret_cast<const char*>(&riffSize), 4); f.write("WAVE", 4);
    f.write("fmt ", 4); f.write(reinterpret_cast<const char*>(&fmtSize), 4);
    f.write(reinterpret_cast<const char*>(&fmtTag), 2);
    f.write(reinterpret_cast<const char*>(&ch), 2);
    f.write(reinterpret_cast<const char*>(&sampleRate), 4);
    f.write(reinterpret_cast<const char*>(&byteRate), 4);
    f.write(reinterpret_cast<const char*>(&blockAlign), 2);
    f.write(reinterpret_cast<const char*>(&bits), 2);
    f.write("data", 4); f.write(reinterpret_cast<const char*>(&dataSize), 4);

    std::vector<float> interleaved(static_cast<size_t>(nFrames) * 2);
    for (uint32_t i = 0; i < nFrames; ++i) {
        interleaved[static_cast<size_t>(i) * 2]     = L[i];
        interleaved[static_cast<size_t>(i) * 2 + 1] = R[i];
    }
    f.write(reinterpret_cast<const char*>(interleaved.data()), static_cast<std::streamsize>(dataSize));
    return true;
}

static void renderPreset(const std::string& outPath, int sr,
                         const std::vector<float>& inL, const std::vector<float>& inR,
                         const SpatialParams& params) {
    SpatialEngine eng;
    eng.prepare(sr);
    if (params.devProtoEnabled) {
        eng.prepareDevPrototype();
    }
    eng.publishParams(params);

    const size_t n = inL.size();
    const size_t pad = ((n + 255) / 256) * 256;
    std::vector<float> pL(pad, 0.0f), pR(pad, 0.0f), oL(pad, 0.0f), oR(pad, 0.0f);
    std::memcpy(pL.data(), inL.data(), n * sizeof(float));
    std::memcpy(pR.data(), inR.data(), n * sizeof(float));

    for (size_t pos = 0; pos < pad; pos += 256) {
        eng.processStereoBlock(pL.data() + pos, pR.data() + pos, oL.data() + pos, oR.data() + pos);
    }
    oL.resize(n); oR.resize(n);
    writeWavFloat32(outPath, sr, oL, oR);
    std::printf("  Wrote %s\n", outPath.c_str());
}

int main(int argc, char** argv) {
    if (argc < 3) {
        std::printf("Usage: render_wav_bench.exe <input_stereo.wav> <output_dir>\n");
        return 1;
    }
    int sr = 48000;
    std::vector<float> inL, inR;
    if (!readWavStereo(argv[1], sr, inL, inR)) {
        std::printf("Failed to read WAV: %s\n", argv[1]);
        return 1;
    }
    fs::create_directories(argv[2]);
    std::printf("Loaded %s (%d Hz, %.2f s)\n", argv[1], sr, double(inL.size()) / sr);

    const std::string dir = argv[2];
    bool includeDev0Db = false;
    bool includeDevProto = false;
    bool includeDevMatrix = false;
    float ambOverride = 1.0f;
    float deg90Override = 90.0f;
    int posArg = 0;
    for (int a = 3; a < argc; ++a) {
        if (std::strcmp(argv[a], "--dev-0db") == 0) {
            includeDev0Db = true;
        } else if (std::strcmp(argv[a], "--dev-proto") == 0) {
            includeDevProto = true;
        } else if (std::strcmp(argv[a], "--dev-matrix") == 0) {
            includeDevMatrix = true;
        } else if (posArg == 0) {
            ambOverride = static_cast<float>(std::atof(argv[a]));
            ++posArg;
        } else if (posArg == 1) {
            deg90Override = static_cast<float>(std::atof(argv[a]));
            ++posArg;
        }
    }
    writeWavFloat32(dir + "/01_dry.wav", sr, inL, inR);

    SpatialParams p;
    p.spatialEnabled = true;
    p.roomProfile = RoomProfile::Ambient;
    p.ambienceAmount = ambOverride;

    p.engineMode = EngineMode::WideStage3OA; p.latencyMode = LatencyMode::MusicBalanced; p.stretchMaxDeg = deg90Override;
    renderPreset(dir + "/02_widestage_90_music.wav", sr, inL, inR, p);

    p.latencyMode = LatencyMode::VideoLowLatency; p.stretchMaxDeg = 90.0f;
    renderPreset(dir + "/03_widestage_90_video.wav", sr, inL, inR, p);

    p.latencyMode = LatencyMode::MusicBalanced; p.stretchMaxDeg = 135.0f; p.stretchCurve = 0.50f; p.rearAirDb = 0.00f;
    renderPreset(dir + "/04_widestage_135_full.wav", sr, inL, inR, p);

    p.engineMode = EngineMode::WideStage71OBR; p.stretchMaxDeg = 135.0f;
    renderPreset(dir + "/05_widestage_71obr_135.wav", sr, inL, inR, p);

#ifdef SPATIALSTAGE_INTERNAL_AB_BENCH
    p.engineMode = EngineMode::EaryRef; p.stretchMaxDeg = 135.0f;
    renderPreset(dir + "/06_eary_ref.wav", sr, inL, inR, p);
#endif

    p.engineMode = EngineMode::VirtualStereo20;
    renderPreset(dir + "/07_stereo20_monitor.wav", sr, inL, inR, p);

    if (includeDev0Db) {
        SpatialParams p0;
        p0.spatialEnabled = true;
        p0.roomProfile = RoomProfile::Ambient;
        p0.ambienceAmount = ambOverride;
        p0.engineMode = EngineMode::WideStage3OA;
        p0.latencyMode = LatencyMode::MusicBalanced;
        p0.stretchCurve = 0.50f;
        p0.rearAirDb = 0.00f;
        p0.devProtoEnabled = true;
        p0.devUseDirect14 = false;
        p0.devDirLiftDb = 0.0f;
        p0.devGamma = 0.50f;
        p0.devSoftGs = true;
        p0.devAutoEqLoud = true;

        p0.stretchMaxDeg = 135.0f;
        renderPreset(dir + "/08_widestage_135_dev0db.wav", sr, inL, inR, p0);

        p0.stretchMaxDeg = deg90Override;
        renderPreset(dir + "/09_widestage_90_dev0db.wav", sr, inL, inR, p0);

        p0.stretchMaxDeg = 135.0f;
        p0.devAutoEqLoud = false;
        renderPreset(dir + "/10_widestage_135_dev0db_raw.wav", sr, inL, inR, p0);
    }

    if (includeDevProto) {
        SpatialParams pp;
        pp.spatialEnabled = true;
        pp.roomProfile = RoomProfile::Ambient;
        pp.ambienceAmount = ambOverride;
        pp.engineMode = EngineMode::WideStage3OA;
        pp.latencyMode = LatencyMode::MusicBalanced;
        pp.stretchCurve = 0.50f;
        pp.rearAirDb = 0.00f;
        pp.devProtoEnabled = true; // Factory optimal defaults: 14ch D1 + StudioTail 3kHz + Eq50/Bright50 + 0 dB + γ=0.50 + SoftGS + AutoEq

        pp.stretchMaxDeg = 135.0f;
        renderPreset(dir + "/11_widestage_135_devproto.wav", sr, inL, inR, pp);

        pp.stretchMaxDeg = deg90Override;
        renderPreset(dir + "/12_widestage_90_devproto.wav", sr, inL, inR, pp);

        pp.stretchMaxDeg = 135.0f;
        pp.devAutoEqLoud = false;
        renderPreset(dir + "/13_widestage_135_devproto_raw.wav", sr, inL, inR, pp);

        pp.devAutoEqLoud = true;
        pp.devRoomTailMode = 0; // Pure dry 14ch D1
        renderPreset(dir + "/14_widestage_135_devproto_dry.wav", sr, inL, inR, pp);

        pp.devRoomTailMode = 1; // Studio 4.5 kHz damped tail for A/B comparison
        renderPreset(dir + "/15_widestage_135_devproto_studio.wav", sr, inL, inR, pp);
    }

    if (includeDevMatrix) {
        // Full 2x2 factorial attribution matrix (+ angleEqLoud & OBR-bright ablations) at 135 deg Music Ambient:
        //   (Renderer: Old OBR 3OA vs New 14ch KU100) x (Upmix Peripheral Lift: +2.0 dB vs 0.0 dB)
        // Rendered with devAutoEqLoud = false so post-analysis can inspect BOTH raw & equal-loudness-normalized!
        SpatialParams pm;
        pm.spatialEnabled = true;
        pm.roomProfile = RoomProfile::Ambient;
        pm.ambienceAmount = ambOverride;
        pm.engineMode = EngineMode::WideStage3OA;
        pm.latencyMode = LatencyMode::MusicBalanced;
        pm.stretchCurve = 0.50f;
        pm.rearAirDb = 0.00f;
        pm.stretchMaxDeg = 135.0f;
        pm.devProtoEnabled = true;
        pm.devAutoEqLoud = false;

        // Cell A: Old OBR + 2.0 dB (exact production baseline)
        {
            SpatialParams c = pm;
            c.devProtoEnabled = false;
            renderPreset(dir + "/mA_obr_2db.wav", sr, inL, inR, c);
        }
        // Cell B: Old OBR + 0.0 dB (only upmix 2dB -> 0dB, same OBR 3OA renderer)
        {
            SpatialParams c = pm;
            c.devUseDirect14 = false;
            c.devDirLiftDb = 0.0f;
            c.devSoftGs = true;
            renderPreset(dir + "/mB_obr_0db.wav", sr, inL, inR, c);
        }
        // Cell C: New 14ch (default EqLoud=50%, EqBright=50%, ObrBright=ON, ObrTail) + 2.0 dB upmix lift
        {
            SpatialParams c = pm;
            c.devUseDirect14 = true;
            c.devDirLiftDb = 2.0f;
            renderPreset(dir + "/mC_new14_2db.wav", sr, inL, inR, c);
        }
        // Cell D: New 14ch (default EqLoud=50%, EqBright=50%, ObrBright=ON, ObrTail) + 0.0 dB upmix lift (FULL NEW PROTO)
        {
            SpatialParams c = pm;
            c.devUseDirect14 = true;
            c.devDirLiftDb = 0.0f;
            renderPreset(dir + "/mD_new14_0db.wav", sr, inL, inR, c);
        }
        // Sub-ablation E: New 14ch with EqLoud=0% (OFF) + 2.0 dB (separates raw 14ch KU100 from AngleEqLoud!)
        {
            SpatialParams c = pm;
            c.devUseDirect14 = true;
            c.devAngleEqLoud = 0;
            c.devDirLiftDb = 2.0f;
            renderPreset(dir + "/mE_new14_eql0_2db.wav", sr, inL, inR, c);
        }
        // Sub-ablation F: New 14ch with EqLoud=0% (OFF) + 0.0 dB
        {
            SpatialParams c = pm;
            c.devUseDirect14 = true;
            c.devAngleEqLoud = 0;
            c.devDirLiftDb = 0.0f;
            renderPreset(dir + "/mF_new14_eql0_0db.wav", sr, inL, inR, c);
        }
        // Sub-ablation G: New 14ch with EqLoud=100% (Full flat) + 0.0 dB
        {
            SpatialParams c = pm;
            c.devUseDirect14 = true;
            c.devAngleEqLoud = 2;
            c.devDirLiftDb = 0.0f;
            renderPreset(dir + "/mG_new14_eql100_0db.wav", sr, inL, inR, c);
        }
    }

    std::printf("Done! Audition files in %s on HD 490 Pro.\n", dir.c_str());
    return 0;
}
