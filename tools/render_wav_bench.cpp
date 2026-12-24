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

    for (uint32_t i = 0; i < nFrames; ++i) {
        f.write(reinterpret_cast<const char*>(&L[i]), 4);
        f.write(reinterpret_cast<const char*>(&R[i]), 4);
    }
    return true;
}

static void renderPreset(const std::string& outPath, int sr,
                         const std::vector<float>& inL, const std::vector<float>& inR,
                         const SpatialParams& params) {
    SpatialEngine eng;
    eng.prepare(sr);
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
    const float ambOverride = (argc >= 4) ? static_cast<float>(std::atof(argv[3])) : 1.0f;
    const float deg90Override = (argc >= 5) ? static_cast<float>(std::atof(argv[4])) : 90.0f;
    writeWavFloat32(dir + "/01_dry.wav", sr, inL, inR);

    SpatialParams p;
    p.spatialEnabled = true;
    p.roomProfile = RoomProfile::Ambient;
    p.ambienceAmount = ambOverride;

    p.engineMode = EngineMode::WideStage3OA; p.latencyMode = LatencyMode::MusicBalanced; p.stretchMaxDeg = deg90Override;
    renderPreset(dir + "/02_widestage_90_music.wav", sr, inL, inR, p);

    p.latencyMode = LatencyMode::VideoLowLatency; p.stretchMaxDeg = 90.0f;
    renderPreset(dir + "/03_widestage_90_video.wav", sr, inL, inR, p);

    p.latencyMode = LatencyMode::MusicBalanced; p.stretchMaxDeg = 135.0f; p.stretchCurve = 0.88f; p.rearAirDb = 0.00f;
    renderPreset(dir + "/04_widestage_135_full.wav", sr, inL, inR, p);

    p.engineMode = EngineMode::WideStage71OBR; p.stretchMaxDeg = 135.0f;
    renderPreset(dir + "/05_widestage_71obr_135.wav", sr, inL, inR, p);

#ifdef SPATIALSTAGE_INTERNAL_AB_BENCH
    p.engineMode = EngineMode::EaryRef; p.stretchMaxDeg = 135.0f;
    renderPreset(dir + "/06_eary_ref.wav", sr, inL, inR, p);
#endif

    p.engineMode = EngineMode::VirtualStereo20;
    renderPreset(dir + "/07_stereo20_monitor.wav", sr, inL, inR, p);

    std::printf("Done! Audition files in %s on HD 490 Pro.\n", dir.c_str());
    return 0;
}
