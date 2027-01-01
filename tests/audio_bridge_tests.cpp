// Automated Verification Suite for Phase 2 & Phase 4 Audio Infrastructure:
//  1. 16-tap Kaiser Polyphase Sinc Drift Resampler under +/-200 ppm clock skew +
//     10 ms loopback packet bursts + 500 ms capture stall recovery (0 NaN, locked PPM, <10 ms fade).
//  2. Home Theater 7.1 Speaker Decoder offline 8ch channel verification (Center -> C,
//     Hard-Pan L 90 deg -> SL, Hard-Pan L 135 deg -> RL, 60 Hz sub -> LFE + -10 dB AVR trim).
//  3. ProcessSentinel SessionIdentifier parser + Voice Exclusion + GameConfigStore scan.
//  4. Watchdog out-of-process crash recovery smoke test (verifies clean build & self-route guard).

#include <windows.h>
#include <roapi.h>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <vector>

#include "audio/bridge_low_latency.h"
#include "audio/game_preset_engine.h"
#include "audio/process_sentinel.h"
#include "audio/ring_buffer.h"

#ifndef SPATIAL_AUDIO_BRIDGE_STANDALONE_TEST
#include "app/autoeq_store.h"
#include "app/config_store.h"
#include "app/scene_osd_coordinator.h"
#include "app/update_checker.h"
#include "audio/app_router.h"
#include "audio/audio_control_worker.h"
#include "audio/audio_transport.h"
#include "dsp/spatial_engine.h"
#endif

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

static void testDriftResamplerSoak(double ppmSkew) {
    std::printf("\n=== Drift Resampler Soak Test (%+.0f ppm + 10ms bursts + 500ms stall) ===\n", ppmSkew);
    const int sr = 48000;
    MultiChannelSpscRing ring;
    ring.prepare(16384, 2);

    KaiserDriftResampler resamp;
    resamp.prepare(sr, 2, 768);
    DriftTelemetry tel;

    const double inputRateFactor = 1.0 + ppmSkew * 1e-6;
    const double freq = 1000.0;
    double prodAccum = 0.0;
    uint64_t prodSample = 0;

    std::vector<float> burst(480 * 2, 0.0f);
    std::vector<float> outL(256), outR(256);
    float* outPtrs[2] = { outL.data(), outR.data() };

    bool hasNaN = false;
    int maxFillSeen = 0;
    double settledPpmSum = 0.0;
    int settledCount = 0;
    double maxAbsStepAfterLock = 0.0;
    float prevSample = 0.0f;
    bool wasLocked = false;

    // Simulate 55 seconds of audio (10312 render blocks of 256 samples = 55.0s)
    // With a deliberate 500 ms capture stall at t = 42.0s..42.5s!
    const int totalBlocks = 10312;
    for (int b = 0; b < totalBlocks; ++b) {
        const double tSec = static_cast<double>(b * 256) / sr;
        const bool inStall = (tSec >= 42.0 && tSec < 42.5);

        if (!inStall) {
            prodAccum += 256.0 * inputRateFactor;
            // Deliver in realistic 480-frame (10 ms) legacy loopback packets!
            while (prodAccum >= 480.0) {
                for (int i = 0; i < 480; ++i) {
                    const float s = 0.5f * static_cast<float>(std::sin(6.283185307179586 * freq * static_cast<double>(prodSample) / sr));
                    burst[2 * i] = s;
                    burst[2 * i + 1] = -s;
                    ++prodSample;
                }
                ring.pushInterleaved(burst.data(), 480, 2);
                prodAccum -= 480.0;
            }
        }

        resamp.pullPlanar(ring, outPtrs, 256, &tel);

        const bool lockedNow = (resamp.state() == DriftFsmState::Locked);
        for (int i = 0; i < 256; ++i) {
            if (!std::isfinite(outL[i]) || !std::isfinite(outR[i])) hasNaN = true;
            if (lockedNow && wasLocked && tSec >= 15.0 && tSec < 41.5) {
                const double step = std::abs(outL[i] - prevSample);
                if (step > maxAbsStepAfterLock) maxAbsStepAfterLock = step;
            }
            prevSample = outL[i];
        }
        wasLocked = lockedNow;

        if (tSec >= 32.0 && tSec < 41.5) {
            settledPpmSum += resamp.currentPpm();
            ++settledCount;
            maxFillSeen = std::max(maxFillSeen, ring.availableRead());
        }
    }

    const double avgPpm = settledPpmSum / std::max(settledCount, 1);
    const double ppmErr = std::abs(avgPpm - ppmSkew);
    // For 1 kHz sine of amplitude 0.5 at 48 kHz, exact max sample-to-sample step is 0.5 * 2*pi*1000/48000 = 0.0654
    CHECK(!hasNaN, "Zero NaN/Inf across 35s soak including 500ms stall");
    CHECK(ppmErr < 8.0, "Locked PPM = %+.1f (target %+.0f, err=%.2f < 8.0 ppm)", avgPpm, ppmSkew, ppmErr);
    CHECK(resamp.state() == DriftFsmState::Locked, "Cleanly recovered to LOCKED state after 500ms stall");
    CHECK(maxAbsStepAfterLock < 0.085, "Glitch-free 1 kHz waveform while locked (max delta=%.4f < 0.085)", maxAbsStepAfterLock);
    CHECK(tel.overruns.load() == 0, "Zero overruns during 35s run (maxFill=%d)", maxFillSeen);
}

#ifndef SPATIAL_AUDIO_BRIDGE_STANDALONE_TEST
static void testHomeTheater71Channels() {
    std::printf("\n=== Home Theater 7.1 Speaker Matrix & LFE Verification ===\n");
    SpatialEngine eng;
    eng.prepare(48000);

    auto measure71Rms = [&](const SpatialParams& p, float freqHz, float ampL, float ampR, double chDb[8]) {
        eng.reset();
        eng.publishParams(p);
        std::array<std::vector<float>, 8> inB, outB;
        float* inP[8]; float* outP[8];
        for (int c = 0; c < 8; ++c) {
            inB[c].assign(256, 0.0f); outB[c].assign(256, 0.0f);
            inP[c] = inB[c].data(); outP[c] = outB[c].data();
        }
        double e[8] = {};
        for (int b = 0; b < 45; ++b) {
            for (int i = 0; i < 256; ++i) {
                const float s = 0.25f * std::sin(6.283185307f * freqHz * static_cast<float>(b * 256 + i) / 48000.0f);
                inB[0][i] = s * ampL;
                inB[1][i] = s * ampR;
            }
            eng.processBlock(inP, 2, outP, 8);
            if (b >= 25) {
                for (int c = 0; c < 8; ++c)
                    for (int i = 0; i < 256; ++i)
                        e[c] += double(outB[c][i]) * outB[c][i];
            }
        }
        for (int c = 0; c < 8; ++c) chDb[c] = 10.0 * std::log10(std::max(e[c] / (20 * 256), 1e-12));
    };

    SpatialParams p;
    p.spatialEnabled = true;
    p.outputTarget = OutputTarget::HomeTheater71;
    p.engineMode = EngineMode::WideStage3OA;
    p.ambienceAmount = 0.0f;
    p.bassBypassEnabled = true;
    p.bassBypassHz = 100.0f;

    // 1. Centered 1 kHz mono -> C (slot 2) dominates over RL/RR/SL/SR
    double cDb[8];
    measure71Rms(p, 1000.0f, 1.0f, 1.0f, cDb);
    CHECK(cDb[2] > cDb[4] + 8.0 && cDb[2] > cDb[6] + 8.0,
          "Center 1kHz: C=%.1fdB vs SL=%.1fdB, RL=%.1fdB (>8dB front isolation)", cDb[2], cDb[6], cDb[4]);

    // 2. Hard-pan Left 1 kHz at stretch=90 deg -> SL (slot 6) dominates over SR (slot 7) & FR (slot 1)!
    p.stretchMaxDeg = 90.0f;
    double slDb[8];
    measure71Rms(p, 1000.0f, 1.0f, 0.0f, slDb);
    CHECK(slDb[6] > slDb[7] + 10.0 && slDb[6] > slDb[1] + 6.0,
          "Hard-Pan L (90 deg): SL=%.1fdB vs SR=%.1fdB, FR=%.1fdB (exact Win 7.1 slot 6!)", slDb[6], slDb[7], slDb[1]);

    // 3. Hard-pan Left 1 kHz at stretch=135 deg -> RL (slot 4) dominates over RR (slot 5)!
    p.stretchMaxDeg = 135.0f;
    double rlDb[8];
    measure71Rms(p, 1000.0f, 1.0f, 0.0f, rlDb);
    CHECK(rlDb[4] > rlDb[5] + 10.0,
          "Hard-Pan L (135 deg): RL=%.1fdB vs RR=%.1fdB (exact Win 7.1 slot 4!)", rlDb[4], rlDb[5]);

    // 4. 60 Hz Sub-bass -> LFE (slot 3) active & -10 dB AVR trim drops LFE by exact 10.0 dB
    double sub0[8], sub10[8];
    p.lfeTrimMinus10Db = false;
    measure71Rms(p, 60.0f, 1.0f, 1.0f, sub0);
    p.lfeTrimMinus10Db = true;
    measure71Rms(p, 60.0f, 1.0f, 1.0f, sub10);
    const double lfeDelta = sub0[3] - sub10[3];
    CHECK(sub0[3] > -25.0 && std::abs(lfeDelta - 10.0) < 0.2,
          "60 Hz LFE active (%.1fdB) & -10dB AVR trim delta = %.2f dB (expected 10.0)", sub0[3], lfeDelta);
}
#endif // !SPATIAL_AUDIO_BRIDGE_STANDALONE_TEST

static void testSessionIdAndVoiceFilter() {
    std::printf("\n=== ProcessSentinel Zero-OpenProcess Parser & Voice Exclusion ===\n");
    const std::wstring sid =
        L"{0.0.0.00000000}.{12345678-1234-1234-1234-1234567890ab}|\\Device\\HarddiskVolume3\\Users\\me\\AppData\\Roaming\\Spotify\\Spotify.exe%b{00000000-0000-0000-0000-000000000000}";
    const std::wstring exe = ProcessSentinel::extractExeFromSessionId(sid);
    CHECK(exe == L"Spotify.exe", "Extracted exe from SessionIdentifier = %ls", exe.c_str());
    CHECK(ProcessSentinel::isVoiceExcludedExe(L"Discord.exe") &&
          ProcessSentinel::isVoiceExcludedExe(L"Weixin.exe") &&
          ProcessSentinel::isVoiceExcludedExe(L"wemeetapp.exe") &&
          !ProcessSentinel::isVoiceExcludedExe(L"Spotify.exe"),
          "Voice Exclusion List blocks Discord/Weixin/wemeetapp while allowing Spotify");

    // Category precedence: Video/Music/Browser beat accidental GameConfigStore flag; Steam path heuristic catches games!
    CHECK(ProcessSentinel::classifyApp(L"chrome.exe", false, true, false) == AppCategory::Unknown &&
          ProcessSentinel::classifyApp(L"vlc.exe", false, true, false) == AppCategory::Movie &&
          ProcessSentinel::classifyApp(L"Spotify.exe", false, true, false) == AppCategory::Music &&
          ProcessSentinel::classifyApp(L"Cyberpunk2077.exe", false, true, false) == AppCategory::Game &&
          ProcessSentinel::classifyApp(L"Discord.exe", true, true, true) == AppCategory::Voice,
          "AppCategory precedence beats accidental GameConfigStore entries on browsers/media/voice");

    const std::wstring gameSid =
        L"{0.0.0.00000000}.{12345678-1234-1234-1234-1234567890ab}|\\Device\\HarddiskVolume4\\SteamLibrary\\steamapps\\common\\EldenRing\\Game\\eldenring.exe%b{0}";
    CHECK(ProcessSentinel::isGameSessionPathHint(gameSid, L"eldenring.exe") &&
          !ProcessSentinel::isGameSessionPathHint(gameSid, L"steamwebhelper.exe") &&
          ProcessSentinel::isGameSessionPathHint(L"", L"Palworld-Win64-Shipping.exe"),
          "Zero-OpenProcess game path & UE shipping heuristic works without flagging launchers");

    // Step 2 Red Team #3 fixes: '!' directory names, .exe suffix check, sessionPath extraction, helpers, Chinese dirs
    const std::wstring bangSid =
        L"{0.0.0.00000000}.{1234}|\\Device\\HarddiskVolume4\\Games\\Overcooked! 2\\Overcooked2.exe%b{0}";
    const std::wstring osuSid =
        L"{0.0.0.00000000}.{1234}|\\Device\\HarddiskVolume4\\Games\\osu!\\osu!.exe%b{0}";
    const std::wstring fakeExtSid =
        L"{0.0.0.00000000}.{1234}|\\Device\\HarddiskVolume4\\foo.exe.backup%b{0}";
    const std::wstring cnGameSid =
        L"{0.0.0.00000000}.{1234}|\\Device\\HarddiskVolume4\\WeGameApps\\Delta Force\\Client-Win64-Shipping.exe%b{0}";
    CHECK(ProcessSentinel::extractExeFromSessionId(bangSid) == L"Overcooked2.exe" &&
          ProcessSentinel::extractExeFromSessionId(osuSid) == L"osu!.exe" &&
          ProcessSentinel::extractExeFromSessionId(fakeExtSid).empty() &&
          ProcessSentinel::extractSessionPathFromSessionId(cnGameSid).find(L"\\Delta Force\\") != std::wstring::npos,
          "SessionIdentifier handles '!' folders (Overcooked! 2 / osu!), strict .exe suffix & sessionPath extraction");

    CHECK(ProcessSentinel::isNonGameHelperExe(L"WeGame.exe") &&
          ProcessSentinel::isNonGameHelperExe(L"HoYoPlay.exe") &&
          ProcessSentinel::isNonGameHelperExe(L"Overwolf.exe") &&
          ProcessSentinel::isNonGameHelperExe(L"LosslessScaling.exe") &&
          ProcessSentinel::classifyApp(L"WeGame.exe", false, true, true) == AppCategory::Unknown &&
          ProcessSentinel::classifyApp(L"WeGame.exe", true, false, false) == AppCategory::Game &&
          ProcessSentinel::isGameSessionPathHint(cnGameSid, L"Client-Win64-Shipping.exe"),
          "Non-game helper filter blocks launchers/overlays from GameConfigStore while recognizing Chinese game dirs");
}

#ifndef SPATIAL_AUDIO_BRIDGE_STANDALONE_TEST
static void testUpdateCheckerParsingAndSemVer() {
    std::printf("\n=== UpdateChecker SemVer 2.0, Depth-1 JSON & URL Sanitizer ===\n");
    CHECK(UpdateChecker::compareSemVer("v1.0.0", "v1.1.0") < 0 &&
          UpdateChecker::compareSemVer("v1.2.0", "v1.10.0") < 0 &&
          UpdateChecker::compareSemVer("v1.1.0-beta.1", "v1.1.0") < 0 &&
          UpdateChecker::compareSemVer("v1.1.0-beta.1", "v1.0.0") > 0 &&
          UpdateChecker::compareSemVer("v1.1.0-beta.2", "v1.1.0-beta.10") < 0 &&
          UpdateChecker::compareSemVer("1.1.0", "v1.1.0") == 0 &&
          UpdateChecker::compareSemVer("v2.0.0", "v1.9.9") > 0,
          "SemVer 2.0 comparison handles v-prefix, multi-digit minor, pre-release, and DevAhead ordering");

    const std::string fakeJson = R"({
      "author": { "login": "lambdacdm", "html_url": "https://github.com/lambdacdm" },
      "tag_name": "v1.2.0",
      "body": "Notes with escaped \"html_url\": \"https://evil.example/x\" inside string",
      "assets": [ { "uploader": { "html_url": "https://github.com/actions" } } ],
      "html_url": "https://github.com/lambdacdm/SpatialStage/releases/tag/v1.2.0"
    })";
    std::string tag, url;
    CHECK(UpdateChecker::parseLatestReleaseJson(fakeJson, tag, url) &&
          tag == "v1.2.0" &&
          url == "https://github.com/lambdacdm/SpatialStage/releases/tag/v1.2.0",
          "Depth-1 JSON parser ignores nested author/asset/body html_url (got tag=%s, url=%s)",
          tag.c_str(), url.c_str());

    CHECK(UpdateChecker::sanitizeReleaseUrl("https://github.com/lambdacdm/SpatialStage/releases/tag/v1.2.0") ==
              "https://github.com/lambdacdm/SpatialStage/releases/tag/v1.2.0" &&
          UpdateChecker::sanitizeReleaseUrl("file:///C:/Windows/System32/calc.exe") == UpdateChecker::kLatestReleaseUrl &&
          UpdateChecker::sanitizeReleaseUrl("https://evil.example/lambdacdm/SpatialStage") == UpdateChecker::kLatestReleaseUrl &&
          UpdateChecker::sanitizeReleaseUrl("https://github.com/lambdacdm/SpatialStage/../other") == UpdateChecker::kLatestReleaseUrl,
          "URL sanitizer strictly blocks non-repo schemes, phishing domains, and traversal");
}

static void testConfigStoreBlueGreenDefaults() {
    std::printf("\n=== ConfigStore Blue/Green 8-Slot Defaults & Dirty Check ===\n");
    AppConfig cfg{};
    ConfigStore::initDefaultScenes(cfg);
    for (int i = 0; i < 4; ++i) {
        const auto slot = static_cast<SceneSlot>(i);
        CHECK(ConfigStore::isSceneAtDefault(false, slot, cfg.blueScenes[static_cast<size_t>(i)]) &&
              ConfigStore::isSceneAtDefault(true, slot, cfg.greenScenes[static_cast<size_t>(i)]) &&
              cfg.blueScenes[static_cast<size_t>(i)].levelerStrength == LevelerStrength::Off &&
              cfg.greenScenes[static_cast<size_t>(i)].levelerStrength == LevelerStrength::Off,
              "Slot %d Blue & Green defaults report clean atDefault=true & VolumeLeveler=Off", i);
    }
    // Enabling VolumeLeveler on any scene must immediately mark that scene dirty (lights up [默认] button)
    {
        auto bCust = cfg.blueScenes[static_cast<size_t>(SceneSlot::Custom)];
        bCust.levelerStrength = LevelerStrength::Medium;
        CHECK(!ConfigStore::isSceneAtDefault(false, SceneSlot::Custom, bCust),
              "Enabling VolumeLeveler marks Custom scene dirty (atDefault=false)");
    }
    // Legacy pre-v9 MovieLowLatency (levelerStrength=Light) must migrate cleanly to Off
    {
        wchar_t tmpDir0[MAX_PATH] = {};
        GetTempPathW(MAX_PATH, tmpDir0);
        const std::wstring v8Path = std::wstring(tmpDir0) + L"spatialstage_v8_movie_lv_test.ini";
        {
            std::ofstream f(v8Path, std::ios::trunc);
            f << "dspTuningVersion=8\nactivePreset=3\nlevelerStrength=1\n";
        }
        AppConfig mig8{};
        const bool ok8 = ConfigStore::loadFromPath(v8Path, mig8, true);
        CHECK(ok8 && mig8.blueScenes[static_cast<size_t>(SceneSlot::Movie)].levelerStrength == LevelerStrength::Off,
              "Pre-v9 MovieLowLatency legacy Light leveler migrates cleanly to Off");
        DeleteFileW(v8Path.c_str());
    }
    // Mutating Green LFE gain must mark Green dirty, while mutating LFE gain on a Blue profile must NOT dirty Blue!
    auto gGame = cfg.greenScenes[static_cast<size_t>(SceneSlot::Game)];
    gGame.nativeLfeGainDb = +2.5f;
    auto bGame = cfg.blueScenes[static_cast<size_t>(SceneSlot::Game)];
    bGame.nativeLfeGainDb = +2.5f;
    CHECK(!ConfigStore::isSceneAtDefault(true, SceneSlot::Game, gGame) &&
          ConfigStore::isSceneAtDefault(false, SceneSlot::Game, bGame),
          "Plane-aware isSceneAtDefault detects Green LFE change without polluting Blue check");
    // Mutating Blue stretchMaxDeg must dirty Blue while leaving a Green profile with changed stretchMaxDeg clean!
    auto bMusic = cfg.blueScenes[static_cast<size_t>(SceneSlot::Music)];
    bMusic.stretchMaxDeg = 90.0f;
    auto gMusic = cfg.greenScenes[static_cast<size_t>(SceneSlot::Music)];
    gMusic.stretchMaxDeg = 90.0f;
    CHECK(!ConfigStore::isSceneAtDefault(false, SceneSlot::Music, bMusic) &&
          ConfigStore::isSceneAtDefault(true, SceneSlot::Music, gMusic),
          "Plane-aware isSceneAtDefault detects Blue stretch change without polluting Green check");

    // Isolated temp-file v9 -> v11 migration test (NEVER touches live config.ini!)
    wchar_t tmpDir[MAX_PATH] = {};
    GetTempPathW(MAX_PATH, tmpDir);
    const std::wstring tmpPath = std::wstring(tmpDir) + L"spatialstage_v11_migration_test.ini";
    {
        std::ofstream f(tmpPath, std::ios::trunc);
        f << "dspTuningVersion=9\n"
          << "activeBlueScene=0\n"
          << "b0_stretchCurve=0.90\nb0_bassBypassHz=100.0\nb0_rearAirDb=1.20\nb0_heightAmount=0.80\n"
          << "b1_stretchCurve=0.95\nb1_bassBypassHz=115.0\nb1_heightAmount=0.90\nb1_vocalDirectMix=0.50\n"
          << "b2_stretchCurve=0.95\nb2_bassBypassHz=100.0\nb2_vocalDirectMix=0.15\n"
          << "b3_stretchCurve=0.40\nb3_bassBypassHz=80.0\n"
          << "g2_stretchCurve=0.95\ng2_bassBypassHz=100.0\n";
    }
    AppConfig mig{};
    const bool loaded = ConfigStore::loadFromPath(tmpPath, mig, true);
    CHECK(loaded &&
          std::abs(mig.blueScenes[0].stretchCurve - 0.50f) < 1e-3f &&
          std::abs(mig.blueScenes[0].bassBypassHz - 80.0f) < 0.1f &&
          std::abs(mig.blueScenes[0].rearAirDb - 0.00f) < 1e-3f &&
          std::abs(mig.blueScenes[0].heightAmount - 0.00f) < 1e-3f &&
          ConfigStore::isSceneAtDefault(false, SceneSlot::Music, mig.blueScenes[0]) &&
          std::abs(mig.blueScenes[1].stretchCurve - 0.50f) < 1e-3f &&
          std::abs(mig.blueScenes[1].bassBypassHz - 115.0f) < 0.1f &&
          std::abs(mig.blueScenes[1].heightAmount - 0.00f) < 1e-3f &&
          std::abs(mig.blueScenes[1].vocalDirectMix - 0.50f) < 1e-3f &&
          std::abs(mig.blueScenes[2].vocalDirectMix - 0.00f) < 1e-3f &&
          ConfigStore::isSceneAtDefault(false, SceneSlot::Game, mig.blueScenes[2]) &&
          std::abs(mig.blueScenes[3].stretchCurve - 0.50f) < 1e-3f &&
          std::abs(mig.greenScenes[2].stretchCurve - 0.50f) < 1e-3f,
          "v9->v18 migration: pruned hidden fields reset per-slot (Movie h=%.2f, custom bassHz=%.0f/voc=%.2f preserved, Game voc 0.15->%.2f)",
          mig.blueScenes[1].heightAmount, mig.blueScenes[1].bassBypassHz,
          mig.blueScenes[1].vocalDirectMix, mig.blueScenes[2].vocalDirectMix);
    DeleteFileW(tmpPath.c_str());
}

static void testAppRouterSehSelfProbe() {
    std::printf("\n=== AppRouter SEH Self-Probe Smoke Test ===\n");
    const HRESULT hrRo = RoInitialize(RO_INIT_MULTITHREADED);
    int32_t probeHr = 0;
    bool faulted = false;
    uint32_t excCode = 0;
    std::string reason;
    const bool ready = AppRouter::probePolicyInterface(&probeHr, &faulted, &excCode, &reason);
    CHECK(ready && !faulted,
          "AppRouter SEH self-probe succeeded cleanly (ready=%d, hr=0x%08X, faulted=%d, exc=0x%08X)",
          ready ? 1 : 0, static_cast<unsigned>(probeHr), faulted ? 1 : 0, static_cast<unsigned>(excCode));
    if (SUCCEEDED(hrRo)) RoUninitialize();
}

static void testAppRouterRegistryScrub() {
    std::printf("\n=== AppRouter Dead-PID Virtual-Sink Registry Scrub Test ===\n");
    constexpr const wchar_t* kTestSub = L"Software\\Microsoft\\Multimedia\\Audio\\DefaultEndpoint\\spatialstage_selftest_0";
    constexpr const wchar_t* kOtherSub = L"Software\\Microsoft\\Multimedia\\Audio\\DefaultEndpoint\\spatialstage_selftest_other_0";
    const std::wstring fakeVirtId = L"{0.0.0.00000000}.{11111111-2222-3333-4444-555555555555}";
    const std::wstring fakeVirtSwd = AppRouter::formatSwdRenderId(fakeVirtId);
    const std::wstring fakePhysSwd = L"\\\\?\\SWD#MMDEVAPI#{0.0.0.00000000}.{aaaaaaaa-bbbb-cccc-dddd-eeeeeeeeeeee}#{e6327cad-dcec-4949-ae8a-991e976a79d2}";

    auto writeStr = [](HKEY hk, const wchar_t* name, const std::wstring& val) {
        RegSetValueExW(hk, name, 0, REG_SZ,
                       reinterpret_cast<const BYTE*>(val.c_str()),
                       static_cast<DWORD>((val.size() + 1) * sizeof(wchar_t)));
    };
    auto valExists = [](const wchar_t* sub, const wchar_t* name) -> bool {
        HKEY hk = nullptr;
        if (RegOpenKeyExW(HKEY_CURRENT_USER, sub, 0, KEY_READ, &hk) != ERROR_SUCCESS) return false;
        const bool ok = (RegQueryValueExW(hk, name, nullptr, nullptr, nullptr, nullptr) == ERROR_SUCCESS);
        RegCloseKey(hk);
        return ok;
    };

    HKEY h1 = nullptr, h2 = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, kTestSub, 0, nullptr, 0, KEY_WRITE, nullptr, &h1, nullptr) == ERROR_SUCCESS &&
        RegCreateKeyExW(HKEY_CURRENT_USER, kOtherSub, 0, nullptr, 0, KEY_WRITE, nullptr, &h2, nullptr) == ERROR_SUCCESS) {
        writeStr(h1, nullptr, L"\\Device\\HarddiskVolume3\\Users\\test\\FakeSpotify.exe");
        writeStr(h1, L"000_000", fakeVirtSwd);
        writeStr(h1, L"000_000_p", L"{155C3628-33D9-4004-A074-74994A5E719C}");
        writeStr(h1, L"001_000", fakeVirtSwd);
        writeStr(h1, L"001_000_p", L"{155C3628-33D9-4004-A074-74994A5E719C}");
        writeStr(h1, L"002_000", fakePhysSwd); // Physical route must NEVER be touched!

        writeStr(h2, nullptr, L"\\Device\\HarddiskVolume3\\Users\\test\\OtherApp.exe");
        writeStr(h2, L"000_000", fakeVirtSwd); // Unrelated app must NEVER be touched!
        RegCloseKey(h1);
        RegCloseKey(h2);

        const int removed = AppRouter::scrubRegistryRoutesForExe(L"FakeSpotify.exe", { fakeVirtId });
        CHECK(removed == 2, "Scrubbed exact 2 virtual-sink values for FakeSpotify.exe (got %d)", removed);
        CHECK(!valExists(kTestSub, L"000_000") && !valExists(kTestSub, L"000_000_p") &&
              !valExists(kTestSub, L"001_000") && !valExists(kTestSub, L"001_000_p"),
              "Removed both 000_000/001_000 and companion *_p tags cleanly");
        CHECK(valExists(kTestSub, L"002_000"), "Preserved non-virtual physical route untouched");
        CHECK(valExists(kOtherSub, L"000_000"), "Preserved unrelated app route untouched");
    } else {
        if (h1) RegCloseKey(h1);
        if (h2) RegCloseKey(h2);
        CHECK(false, "Created temporary HKCU test keys");
    }
    RegDeleteKeyW(HKEY_CURRENT_USER, kTestSub);
    RegDeleteKeyW(HKEY_CURRENT_USER, kOtherSub);
}

static void testAutoEqStoreSecurityAndConfigPersistence() {
    std::printf("\n=== AutoEqStore Embedded LZ4 DB, Chinese Search, URL Security & ConfigStore Tests ===\n");

    // 1. Embedded Win32 RCDATA database load (<15 ms, >=8000 entries, exact same-rig HD 650!)
    // Hard check: verify RCDATA resource 401 is genuinely embedded in the PE binary (not disk fallback!).
    const HRSRC hEmbeddedDb = FindResourceW(nullptr, MAKEINTRESOURCEW(kAutoEqResourceId), MAKEINTRESOURCEW(10));
    CHECK(hEmbeddedDb != nullptr && SizeofResource(nullptr, hEmbeddedDb) >= 1024u,
          "AutoEq RCDATA resource #%d is genuinely embedded in PE executable (bytes=%lu)",
          kAutoEqResourceId, hEmbeddedDb ? SizeofResource(nullptr, hEmbeddedDb) : 0ul);

    AutoEqStore store;
    store.setSmokeTestMode(true); // Guarantees ZERO disk cache writes or WinHTTP calls!
    const auto t0 = std::chrono::steady_clock::now();
    const bool loaded = store.ensureLoaded();
    const double loadMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    AutoEqCatalogItem byKeyItem{};
    const bool foundByKey = store.findByKey("oratory1990|GRAS 43AG-7 over-ear|Sennheiser HD 650", byKeyItem) ||
                            store.findByKey("oratory1990|over-ear|Sennheiser HD 650", byKeyItem);
    CHECK(loaded && store.totalCount() >= 8000 && store.embeddedCommitSha().size() == 40,
          "Embedded AutoEq LZ4 RCDATA loaded: ok=%d, count=%d, sha=%.12s, %.2f ms (findByKey probe=%d)",
          loaded ? 1 : 0, store.totalCount(), store.embeddedCommitSha().c_str(), loadMs, foundByKey ? 1 : 0);

    // 2. Corrupt LZ4 / CRC32 rejection
    {
        uint8_t bad[80] = {};
        std::memcpy(bad, "SSAEQDB1", 8);
        bad[8] = 1; bad[12] = 1; bad[16] = 100; bad[20] = 8;
        AutoEqStore badStore;
        badStore.setSmokeTestMode(true);
        CHECK(!badStore.loadFromMemory(bad, sizeof(bad)), "Corrupted AutoEq binary blob rejected cleanly");
    }

    // 3. Chinese brand alias + diacritic + space-insensitive search & authority ranking
    {
        const auto s0 = std::chrono::steady_clock::now();
        const auto rHd = store.search("森海塞尔 650", 1, true, 10);
        const double searchMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - s0).count();
        RawAutoEqProfile hdRef{};
        const bool hasRef = !rHd.empty() && store.findSameRigHd650(rHd[0], hdRef);
        CHECK(!rHd.empty() && rHd[0].name == "Sennheiser HD 650" && rHd[0].source == "oratory1990" && hasRef,
              "Chinese alias '森海塞尔 650' -> top='%s' (%s), sameRigHD650=%d, %.2f ms",
              rHd.empty() ? "" : rHd[0].name.c_str(), rHd.empty() ? "" : rHd[0].source.c_str(),
              hasRef ? 1 : 0, searchMs);

        const auto rSony = store.search("索尼 xm5", 0, true, 10);
        const auto rMdrp = store.search("水月雨 blessing", 2, true, 10);
        const auto rDia  = store.search("focal celestee", 1, true, 10);
        const auto rAll  = store.search("Sennheiser HD 650", 1, false, 20);
        CHECK(!rSony.empty() && !rMdrp.empty() && !rDia.empty() && rAll.size() >= 5,
              "Aliases & diacritics: sony=%zu, moondrop=%zu, celestee=%zu, multi-source HD650=%zu",
              rSony.size(), rMdrp.size(), rDia.size(), rAll.size());

        // HD 490 vs HD490 deduplication & authority fix: MUST surface oratory1990 (same-rig HD 650!) at #1
        const auto r490Mix = store.search("hd 490 pro mixing", 0, true, 10);
        const auto r490Full = store.search("hd 490 pro mixing", 0, false, 10);
        const auto r490Prod = store.search("hd 490 pro producing", 0, true, 10);
        CHECK(!r490Mix.empty() && r490Mix[0].source == "oratory1990" && r490Mix[0].hd650EntryIdx >= 0 &&
              !r490Full.empty() && r490Full[0].source == "oratory1990" &&
              !r490Prod.empty() && r490Prod[0].source == "oratory1990" && r490Prod[0].hd650EntryIdx >= 0,
              "HD 490 Pro search selects oratory1990 (same-rig HD650): mix=%s(hd=%d) prod=%s(hd=%d)",
              r490Mix.empty() ? "" : r490Mix[0].source.c_str(), r490Mix.empty() ? -1 : r490Mix[0].hd650EntryIdx,
              r490Prod.empty() ? "" : r490Prod[0].source.c_str(), r490Prod.empty() ? -1 : r490Prod[0].hd650EntryIdx);

        // Zero false-positive pollution from source digits / broken token adjacency ("dt990", "ie600", "xm5")
        const auto rDt990 = store.search("dt990", 0, true, 40);
        bool badDt1770 = false;
        for (const auto& x : rDt990) if (x.name.find("1770") != std::string::npos) badDt1770 = true;
        const auto rIe600 = store.search("ie600", 0, true, 40);
        bool badHd600 = false;
        for (const auto& x : rIe600) if (x.name.find("HD 600") != std::string::npos) badHd600 = true;
        const auto rXm5 = store.search("xm5", 0, true, 40);
        bool badM50x = false;
        for (const auto& x : rXm5) if (x.name.find("M50x") != std::string::npos) badM50x = true;
        CHECK(!badDt1770 && !badHd600 && !badM50x,
              "Contiguous token gate prevents false matches: dt1770=%d, hd600=%d, m50x=%d",
              badDt1770 ? 1 : 0, badHd600 ? 1 : 0, badM50x ? 1 : 0);

        // '+' model preservation during deduplication (CCA CRA vs CCA CRA+)
        const auto rCra = store.search("cca cra", 0, true, 20);
        bool hasCraBase = false, hasCraPlus = false;
        for (const auto& x : rCra) {
            if (x.name == "CCA CRA") hasCraBase = true;
            if (x.name == "CCA CRA+") hasCraPlus = true;
        }
        CHECK(hasCraBase && hasCraPlus,
              "Model dedup preserves '+' variants cleanly: CCA CRA=%d, CCA CRA+=%d",
              hasCraBase ? 1 : 0, hasCraPlus ? 1 : 0);
    }

    // 4. Security: nested parentheses INDEX.md parser, RFC 3986 encoding, & path-traversal rejection!
    {
        const char* sampleMd =
            "- [1MORE Aero (ANC Off)](./HypetheSonics/GRAS%20RA0045%20in-ear/1MORE%20Aero%20(ANC%20Off)) by HypetheSonics\n"
            "- [Focal Célestee](./oratory1990/over-ear/Focal%20C%C3%A9lestee) by oratory1990\n"
            "- [B&W P7 #1?%20test](./Rtings/Bruel%20&%20Kjaer%205128%20over-ear/B&W%20P7%20#1?%20test) by Rtings\n"
            "- [Evil Traversal 1](./../etc/passwd) by evil\n"
            "- [Evil Traversal 2](./a/%2e%2e/b/c) by evil\n"
            "- [Evil Backslash](./a\\b/c/d) by evil\n"
            "- [Evil NUL](./a/b/c%00d) by evil\n"
            "- [Evil Absolute](https://evil.com/a/b/c) by evil\n";
        const auto parsed = AutoEqStore::parseRemoteIndexMd(sampleMd);
        CHECK(parsed.size() == 3 &&
              parsed[0].leafFolder == "1MORE Aero (ANC Off)" &&
              parsed[0].encodedPeqRelUrl.find("%28ANC%20Off%29%20ParametricEQ.txt") != std::string::npos &&
              parsed[1].encodedPeqRelUrl.find("C%C3%A9lestee") != std::string::npos &&
              parsed[2].encodedPeqRelUrl.find("Bruel%20%26%20Kjaer") != std::string::npos &&
              parsed[2].encodedPeqRelUrl.find("%231%3F") != std::string::npos,
              "INDEX.md parser handles nested (), Unicode, &/#/? and blocks all 5 traversal attacks (valid=%zu)",
              parsed.size());
    }

    // 5. ConfigStore non-destructive hpCal* persistence + CRLF/newline sanitization + empty invariant
    {
        wchar_t tmpDir[MAX_PATH] = {};
        GetTempPathW(MAX_PATH, tmpDir);
        const std::wstring cfgPath = std::wstring(tmpDir) + L"spatialstage_autoeq_cfg_test.ini";

        AppConfig outCfg{};
        ConfigStore::initDefaultScenes(outCfg);
        outCfg.params.eqUserPreampDb = -2.5f;
        outCfg.params.hpCalUserPreampDb = +1.5f;
        outCfg.params.hpCalEqEnabled = true;
        outCfg.params.hpCalOnlyWhenSpatialOn = true;
        outCfg.params.hpCalEqStrength = 0.72f;
        outCfg.params.hpCalPeqCount = 2;
        outCfg.params.hpCalPeq[0] = { true, 1, 105.0f, 3.25f, 0.70f };
        outCfg.params.hpCalPeq[1] = { true, 0, 2400.0f, -1.80f, 1.35f };
        outCfg.hpCalTargetMode = 1;
        outCfg.hpCalProtectSpatialHf = false;
        outCfg.hpCalKeepSubBass = true;
        outCfg.hpCalSelectedKey = "oratory1990|over-ear|Sennheiser HD 600\r\ninjected=1";
        outCfg.hpCalSelectedName = "Sennheiser HD 600";
        outCfg.hpCalSelectedSource = "oratory1990";
        outCfg.hpCalCustomRawCount = 1;
        outCfg.hpCalCustomRawPeq[0] = { true, 0, 3000.0f, 2.5f, 1.5f };

        CHECK(ConfigStore::saveToPath(cfgPath, outCfg), "Saved AutoEq AppConfig to temp path");

        AppConfig inCfg{};
        CHECK(ConfigStore::loadFromPath(cfgPath, inCfg, false) &&
              std::abs(inCfg.params.eqUserPreampDb - (-2.5f)) < 0.01f &&
              std::abs(inCfg.params.hpCalUserPreampDb - (+1.5f)) < 0.01f &&
              inCfg.params.hpCalEqEnabled &&
              inCfg.params.hpCalOnlyWhenSpatialOn &&
              std::abs(inCfg.params.hpCalEqStrength - 0.72f) < 0.005f &&
              inCfg.params.hpCalPeqCount == 2 &&
              std::abs(inCfg.params.hpCalPeq[1].gainDb - (-1.80f)) < 0.01f &&
              inCfg.hpCalTargetMode == 1 &&
              !inCfg.hpCalProtectSpatialHf &&
              inCfg.hpCalSelectedKey.find('\n') == std::string::npos &&
              inCfg.hpCalSelectedKey.find('\r') == std::string::npos &&
              inCfg.hpCalCustomRawCount == 1,
              "ConfigStore AutoEq round-trip & newline sanitization verified");
        DeleteFileW(cfgPath.c_str());
    }

    // 6. v12 Unified EQ Persistence Round-Trip (TargetMode=2, OptStrength, ManualModified, BypassHT, BaseBands)
    {
        wchar_t tmpDir[MAX_PATH] = {};
        GetTempPathW(MAX_PATH, tmpDir);
        const std::wstring cfgPath = std::wstring(tmpDir) + L"spatialstage_v12_unified_test.ini";

        AppConfig outCfg{};
        ConfigStore::initDefaultScenes(outCfg);
        outCfg.hpCalTargetMode = 2; // FlatDiffuseField
        outCfg.hpCalOptStrength = 0.78f;
        outCfg.hpCalManualModified = true;
        outCfg.params.hpCalBypassInHomeTheater = false;
        outCfg.params.hpCalEqEnabled = true;
        outCfg.params.hpCalEqStrength = 1.0f;
        outCfg.hpCalBaseCount = 2;
        outCfg.hpCalBaseBands[0] = { true, 1, 105.0f, +4.2f, 0.70f };
        outCfg.hpCalBaseBands[1] = { true, 0, 3200.0f, -2.6f, 1.85f };
        outCfg.params.hpCalPeqCount = 1;
        outCfg.params.hpCalPeq[0] = { true, 0, 1500.0f, +3.1f, 2.20f };

        CHECK(ConfigStore::saveToPath(cfgPath, outCfg), "Saved v12 Unified EQ AppConfig");
        AppConfig inCfg{};
        CHECK(ConfigStore::loadFromPath(cfgPath, inCfg, false) &&
              inCfg.hpCalTargetMode == 2 &&
              std::abs(inCfg.hpCalOptStrength - 0.78f) < 0.005f &&
              inCfg.hpCalManualModified &&
              !inCfg.params.hpCalBypassInHomeTheater &&
              inCfg.hpCalBaseCount == 2 &&
              std::abs(inCfg.hpCalBaseBands[0].gainDb - 4.2f) < 0.01f &&
              std::abs(inCfg.hpCalBaseBands[1].q - 1.85f) < 0.01f &&
              inCfg.params.hpCalPeqCount == 1 &&
              std::abs(inCfg.params.hpCalPeq[0].gainDb - 3.1f) < 0.01f,
              "v12 Unified EQ persistence round-trip verified (TargetMode=2, OptStrength, BaseBands, BypassHT)");
        DeleteFileW(cfgPath.c_str());
    }

    // 7. Lossless v11 -> v12 Headphone Preset Migration (pre-scales active bands by old hpCalEqStrength, keeps unscaled base)
    {
        wchar_t tmpDir[MAX_PATH] = {};
        GetTempPathW(MAX_PATH, tmpDir);
        const std::wstring cfgPath = std::wstring(tmpDir) + L"spatialstage_v11_hp_mig.ini";
        {
            std::ofstream ofs(std::filesystem::path(cfgPath), std::ios::binary | std::ios::trunc);
            ofs << "[General]\n"
                << "dspTuningVersion=11\n"
                << "hpCalEqEnabled=1\n"
                << "hpCalEqStrength=0.65\n"
                << "hpCalUserPreampDb=-1.2\n"
                << "hpCalSelectedKey=oratory1990|over-ear|TestHP\n"
                << "hpCalSelectedName=TestHP\n"
                << "hpCalPeqCount=2\n"
                << "hpCalBand0=1,1,105.0,10.0,0.70\n"
                << "hpCalBand1=1,0,2500.0,-4.0,1.50\n";
        }
        AppConfig inCfg{};
        const bool ok = ConfigStore::loadFromPath(cfgPath, inCfg, false);
        // v11 -> v15 upgrades untouched old default 0.65 -> 1.00 (while custom strengths like 0.78 above stay untouched!)
        CHECK(ok &&
              inCfg.params.hpCalEqEnabled &&
              inCfg.params.hpCalBypassInHomeTheater &&
              std::abs(inCfg.hpCalOptStrength - 1.00f) < 0.005f &&
              std::abs(inCfg.params.hpCalEqStrength - 1.0f) < 0.005f &&
              inCfg.hpCalBaseCount == 2 &&
              std::abs(inCfg.hpCalBaseBands[0].gainDb - 10.0f) < 0.02f &&
              std::abs(inCfg.params.hpCalPeq[0].gainDb - 10.0f) < 0.02f &&
              std::abs(inCfg.params.hpCalPeq[1].gainDb - (-4.0f)) < 0.02f,
              "v11->v15 HP migration (0.65->1.00 default upgrade): optStr=%.2f, eqStr=%.2f, base0=%+.2f, active0=%+.2f, active1=%+.2f",
              inCfg.hpCalOptStrength, inCfg.params.hpCalEqStrength,
              inCfg.hpCalBaseBands[0].gainDb, inCfg.params.hpCalPeq[0].gainDb, inCfg.params.hpCalPeq[1].gainDb);
        DeleteFileW(cfgPath.c_str());
    }

    // 8. Lossless v11 -> v12 Legacy Custom EQ Migration & Full 8-Scene Ghost-EQ Scrub
    {
        wchar_t tmpDir[MAX_PATH] = {};
        GetTempPathW(MAX_PATH, tmpDir);
        const std::wstring cfgPath = std::wstring(tmpDir) + L"spatialstage_v11_geq_mig.ini";
        {
            std::ofstream ofs(std::filesystem::path(cfgPath), std::ios::binary | std::ios::trunc);
            ofs << "[General]\n"
                << "dspTuningVersion=11\n"
                << "hpCalEqEnabled=0\n"
                << "eqEnabled=1\n"
                << "eqStrength=1.0\n"
                << "eqUserPreampDb=-1.8\n"
                << "bassShelfDb=4.0\n"
                << "trebleShelfDb=-1.5\n"
                << "geq0=3.5\n"
                << "geq5=-2.0\n"
                << "b0_eqEnabled=1\n"
                << "b1_eqEnabled=1\n"
                << "g0_eqEnabled=1\n";
        }
        AppConfig inCfg{};
        const bool ok = ConfigStore::loadFromPath(cfgPath, inCfg, false);
        bool anyGhostEq = inCfg.params.eqEnabled;
        for (int i = 0; i < 4; ++i) {
            if (inCfg.blueScenes[i].eqEnabled || inCfg.greenScenes[i].eqEnabled) anyGhostEq = true;
        }
        // In v14->v17, legacy unbound GEQ+Shelves migrates cleanly into Stage-B flavorEq (with hpCalEq OFF -> zero double-EQ!)
        // and legacy manual Preamp (-1.8 dB) is preserved in savedManualPreampDb while Auto-Loudness keeps flavorUserPreampDb=0.0!
        CHECK(ok &&
              !inCfg.params.hpCalEqEnabled &&
              inCfg.params.flavorEqEnabled &&
              inCfg.params.eqAutoLoudnessEnabled &&
              std::abs(inCfg.params.flavorUserPreampDb) < 0.01f &&
              std::abs(inCfg.blueScenes[0].savedManualPreampDb - (-1.8f)) < 0.02f &&
              inCfg.params.flavorPeqCount >= 12 &&
              std::abs(inCfg.params.flavorPeq[0].gainDb - 3.5f) < 0.02f &&
              std::abs(inCfg.params.flavorPeq[5].gainDb - (-2.0f)) < 0.02f &&
              !anyGhostEq,
              "v11->v17 Legacy GEQ+Shelves -> Stage-B flavorEq migration: bands=%d, b0=%+.2f, b5=%+.2f, savedPre=%+.2f, hpOn=%d, ghostEq=%d",
              inCfg.params.flavorPeqCount, inCfg.params.flavorPeq[0].gainDb, inCfg.params.flavorPeq[5].gainDb,
              inCfg.blueScenes[0].savedManualPreampDb, inCfg.params.hpCalEqEnabled ? 1 : 0, anyGhostEq ? 1 : 0);
        DeleteFileW(cfgPath.c_str());
    }

    // 9. Step 4 Low-Latency Bridge & Per-Game Preset Rule persistence round-trip (+ INI injection sanitization)
    {
        wchar_t tmpDir[MAX_PATH] = {};
        GetTempPathW(MAX_PATH, tmpDir);
        const std::wstring cfgPath = std::wstring(tmpDir) + L"spatialstage_step4_game_rules_test.ini";

        AppConfig outCfg{};
        ConfigStore::initDefaultScenes(outCfg);
        outCfg.bridgeLatencyProfile = BridgeLatencyProfile::LowLatency;
        outCfg.gameAutoPresetEnabled = false;
        outCfg.params.personalBalanceDb = -2.3f;
        GamePresetRule r1{};
        r1.exeKey = L"CS2.exe\r\ninject=1|bad";
        r1.mode = GamePresetMode::CompetitiveFps;
        r1.bridgeLatencyPref = GameBridgeLatencyPref::ExclusiveLowLatency;
        r1.autoRoute71 = true;
        GamePresetRule r2{};
        r2.exeKey = L"osu!.exe";
        r2.mode = GamePresetMode::Off;
        r2.bridgeLatencyPref = GameBridgeLatencyPref::Standard;
        r2.autoRoute71 = false;
        outCfg.gamePresetRules = { r1, r2 };

        CHECK(ConfigStore::saveToPath(cfgPath, outCfg), "Saved Step 4 bridge & game preset rules config");
        AppConfig inCfg{};
        CHECK(ConfigStore::loadFromPath(cfgPath, inCfg, false) &&
              inCfg.bridgeLatencyProfile == BridgeLatencyProfile::LowLatency &&
              !inCfg.gameAutoPresetEnabled &&
              std::abs(inCfg.params.personalBalanceDb - (-2.3f)) < 0.01f &&
              inCfg.gamePresetRules.size() == 2 &&
              inCfg.gamePresetRules[0].exeKey == L"cs2.exeinject1bad" &&
              inCfg.gamePresetRules[0].mode == GamePresetMode::CompetitiveFps &&
              inCfg.gamePresetRules[0].bridgeLatencyPref == GameBridgeLatencyPref::ExclusiveLowLatency &&
              inCfg.gamePresetRules[0].autoRoute71 &&
              inCfg.gamePresetRules[1].exeKey == L"osu!.exe" &&
              inCfg.gamePresetRules[1].mode == GamePresetMode::Off,
              "Step 4 ConfigStore bridgeLatencyProfile & gamePresetRules round-trip + INI sanitization passed");
        DeleteFileW(cfgPath.c_str());
    }
}
#endif // !SPATIAL_AUDIO_BRIDGE_STANDALONE_TEST

static void testLowLatencyBridgeMatrixAndPhaseSlip() {
    std::printf("\n=== Step 1: Low-Latency Watermark Matrix, StageBuf Multi-Pull, Phase-Slip & Skew ===\n");
    constexpr int kSr = 48000;
    constexpr int kBlk = 256;

    // 1. Standard profile MUST stay 100% identical to original watermark formula
    {
        const WatermarkPlan stdPlan = computeWatermarkPlan(BridgeLatencyProfile::Standard, 480, 336, kBlk, false);
        CHECK(stdPlan.baseTargetFrames == 1072 && stdPlan.minFloorFrames == 640 && stdPlan.lockBiasFrames == 0,
              "Standard profile preserves exact legacy watermark (target=%d, floor=%d, lockBias=%d)",
              stdPlan.baseTargetFrames, stdPlan.minFloorFrames, stdPlan.lockBiasFrames);
    }

    // Helper: simulate exact WasapiBridge renderThreadMain stageBuf + multi-pull + capture packetization + polling jitter
    auto runBridgeSim = [&](int capP, int renP, double ppmSkew, double durationSec, int jitterFrames,
                            uint64_t& outUnderruns, uint64_t& outOverruns, double& outEndPpm, bool& outNaN) {
        MultiChannelSpscRing ring;
        ring.prepare(16384, 2);
        const WatermarkPlan plan = computeWatermarkPlan(BridgeLatencyProfile::LowLatency, capP, renP, kBlk, true);

        KaiserDriftResampler resamp;
        resamp.prepare(kSr, 2, plan.baseTargetFrames, plan.minFloorFrames, plan.lockBiasFrames);
        DriftTelemetry tel;

        const double inFactor = 1.0 + ppmSkew * 1e-6;
        double capAccum = 0.0;
        int stageCount = 0;
        uint32_t rng = 0x12345678u;
        int curJitter = 0;

        std::vector<float> pkt(static_cast<size_t>(capP) * 2, 0.25f);
        std::vector<float> outL(kBlk), outR(kBlk);
        float* outPtrs[2] = { outL.data(), outR.data() };

        outNaN = false;
        double ppmTailSum = 0.0;
        int ppmTailCnt = 0;
        const int totalCallbacks = static_cast<int>(std::ceil((durationSec * kSr) / renP));
        const int tailStartCb = static_cast<int>(std::ceil(((durationSec - 5.0) * kSr) / renP));
        for (int cb = 0; cb < totalCallbacks; ++cb) {
            capAccum += static_cast<double>(renP) * inFactor;
            // Synthetic bounded capture polling jitter in [0, jitterFrames]
            rng ^= rng << 13; rng ^= rng >> 17; rng ^= rng << 5;
            curJitter = (jitterFrames > 0) ? static_cast<int>(rng % static_cast<uint32_t>(jitterFrames + 1)) : 0;
            while (capAccum >= static_cast<double>(capP + curJitter)) {
                ring.pushInterleaved(pkt.data(), capP, 2);
                capAccum -= static_cast<double>(capP);
            }
            while (stageCount < renP) {
                resamp.pullPlanar(ring, outPtrs, kBlk, &tel);
                for (int i = 0; i < kBlk; ++i) {
                    if (!std::isfinite(outL[i]) || !std::isfinite(outR[i])) outNaN = true;
                }
                stageCount += kBlk;
            }
            stageCount -= renP;
            if (cb >= tailStartCb) {
                ppmTailSum += resamp.currentPpm();
                ++ppmTailCnt;
            }
        }
        outUnderruns = tel.underruns.load();
        outOverruns = tel.overruns.load();
        outEndPpm = (ppmTailCnt > 0) ? (ppmTailSum / ppmTailCnt) : resamp.currentPpm();
    };

    // 2. Full (capP, renP) matrix with 0.5 ms (24-frame) polling jitter -> 0 underruns, 0 overruns, 0 NaN
    const int pairs[][2] = {
        {128, 128}, {144, 144}, {240, 128}, {480, 128}, {480, 144}, {480, 336}, {480, 480}
    };
    bool matrixAllClean = true;
    for (const auto& pr : pairs) {
        uint64_t u = 0, o = 0;
        double ppm = 0.0;
        bool nan = false;
        runBridgeSim(pr[0], pr[1], +200.0, 12.0, 24, u, o, ppm, nan);
        if (u != 0 || o != 0 || nan) {
            matrixAllClean = false;
            std::printf("    [DETAIL] pair (%d,%d) failed: underruns=%llu, overruns=%llu, nan=%d\n",
                        pr[0], pr[1], static_cast<unsigned long long>(u), static_cast<unsigned long long>(o), nan ? 1 : 0);
        }
    }
    CHECK(matrixAllClean, "All 7 (capP,renP) pairs with stageBuf multi-pull & 0.5ms jitter: 0 underruns, 0 overruns, 0 NaN");

    // 3. Slow phase-slip test (-10 ppm over 45 s across capture boundary slip at (144,144) and (480,480))
    {
        uint64_t u1 = 0, o1 = 0, u2 = 0, o2 = 0;
        double ppm1 = 0.0, ppm2 = 0.0;
        bool nan1 = false, nan2 = false;
        runBridgeSim(144, 144, -10.0, 45.0, 24, u1, o1, ppm1, nan1);
        runBridgeSim(480, 480, -10.0, 45.0, 24, u2, o2, ppm2, nan2);
        CHECK(u1 == 0 && o1 == 0 && !nan1 && u2 == 0 && o2 == 0 && !nan2,
              "Slow -10 ppm phase-slip immunity over 45s: (144,144) u=%llu o=%llu, (480,480) u=%llu o=%llu",
              static_cast<unsigned long long>(u1), static_cast<unsigned long long>(o1),
              static_cast<unsigned long long>(u2), static_cast<unsigned long long>(o2));
    }

    // 4. Cold-start +/-500 ppm Voicemeeter skew (0 startup underruns & clean lock over 55s settle)
    {
        uint64_t uP = 0, oP = 0, uN = 0, oN = 0;
        double ppmP = 0.0, ppmN = 0.0;
        bool nanP = false, nanN = false;
        runBridgeSim(480, 336, +500.0, 55.0, 24, uP, oP, ppmP, nanP);
        runBridgeSim(480, 336, -500.0, 55.0, 24, uN, oN, ppmN, nanN);
        CHECK(uP == 0 && oP == 0 && std::abs(ppmP - 500.0) < 15.0 &&
              uN == 0 && oN == 0 && std::abs(ppmN + 500.0) < 15.0,
              "Cold-start +/-500 ppm Voicemeeter skew: (+500 u=%llu ppm=%+.1f), (-500 u=%llu ppm=%+.1f)",
              static_cast<unsigned long long>(uP), ppmP, static_cast<unsigned long long>(uN), ppmN);
    }

    // 5. Honest LatencyBreakdown verification (<= 22 ms Native 7.1 at low-period Exclusive, honest Exclusive 1.5*P & stageBuf)
    {
        const WatermarkPlan p128 = computeWatermarkPlan(BridgeLatencyProfile::ExclusiveLowLatency, 128, 128, kBlk, true);
        const LatencyBreakdown lb128 = computeLatencyBreakdown(kSr, p128.baseTargetFrames, kBlk, 128, 128, true, 200, 128, true);
        const WatermarkPlan p144 = computeWatermarkPlan(BridgeLatencyProfile::ExclusiveLowLatency, 144, 144, kBlk, true);
        const LatencyBreakdown lb144 = computeLatencyBreakdown(kSr, p144.baseTargetFrames, kBlk, 144, 144, true, 200, 144, true);
        const WatermarkPlan p240 = computeWatermarkPlan(BridgeLatencyProfile::ExclusiveLowLatency, 240, 128, kBlk, true);
        const LatencyBreakdown lb240 = computeLatencyBreakdown(kSr, p240.baseTargetFrames, kBlk, 128, 128, true, 200, 240, true);
        CHECK(lb128.totalE2ELatencyMs <= 22.0f && lb144.totalE2ELatencyMs <= 22.0f && lb240.totalE2ELatencyMs <= 22.0f &&
              std::abs(lb128.stagingMs - 1.333f) < 0.02f &&
              std::abs(lb128.renderBufferMs - 4.000f) < 0.02f,
              "Honest E2E Native 7.1 Exclusive: (128,128)=%.2fms, (144,144)=%.2fms, (240,128)=%.2fms (all <= 22 ms!)",
              lb128.totalE2ELatencyMs, lb144.totalE2ELatencyMs, lb240.totalE2ELatencyMs);
    }

    // 6. Shared Render Buffer Watermark Cap (SMSL low-period 336/738 -> 400; fallback 336/738 -> 480 RAW / 738 SRC; Standard -> 738)
    {
        const int padStd = computeSharedRenderTargetPad(BridgeLatencyProfile::Standard, 336, 738, true);
        const int padNoLowP = computeSharedRenderTargetPad(BridgeLatencyProfile::LowLatency, 336, 738, false);
        const int padNoLowPSrc = computeSharedRenderTargetPad(BridgeLatencyProfile::LowLatency, 336, 738, false, 48000, true);
        const int padLowSmsl = computeSharedRenderTargetPad(BridgeLatencyProfile::LowLatency, 336, 738, true);
        const int padExclFb = computeSharedRenderTargetPad(BridgeLatencyProfile::ExclusiveLowLatency, 336, 738, true);
        const int padLow128 = computeSharedRenderTargetPad(BridgeLatencyProfile::LowLatency, 128, 280, true);
        const int padTight = computeSharedRenderTargetPad(BridgeLatencyProfile::LowLatency, 480, 480, true);

        const WatermarkPlan wpStd = computeWatermarkPlan(BridgeLatencyProfile::Standard, 480, 336, kBlk, false);
        const WatermarkPlan wpLow = computeWatermarkPlan(BridgeLatencyProfile::LowLatency, 480, 336, kBlk, true);
        const LatencyBreakdown lbStdSmsl = computeLatencyBreakdown(kSr, wpStd.baseTargetFrames, kBlk, 336, padStd, false, 1160, 480, false);
        const LatencyBreakdown lbLowSmslMusic = computeLatencyBreakdown(kSr, wpLow.baseTargetFrames, kBlk, 336, padLowSmsl, false, 1160, 480, true);
        const LatencyBreakdown lbLowSmsl71 = computeLatencyBreakdown(kSr, wpLow.baseTargetFrames, kBlk, 336, padLowSmsl, false, 200, 480, true);

        CHECK(padStd == 738 && padNoLowP == 480 && padNoLowPSrc == 738 && padLowSmsl == 400 && padExclFb == 400 &&
              padLow128 == 192 && padTight == 480 &&
              std::abs(lbStdSmsl.renderBufferMs - 11.875f) < 0.02f &&
              std::abs(lbLowSmslMusic.renderBufferMs - 4.833f) < 0.02f &&
              std::abs((lbStdSmsl.renderBufferMs - lbLowSmslMusic.renderBufferMs) - 7.042f) < 0.05f &&
              lbLowSmslMusic.totalBridgeLatencyMs < 46.0f &&
              lbLowSmsl71.totalE2ELatencyMs < 31.0f,
              "Shared render cap: SMSL Standard=%.2fms vs LowLatency=%.2fms (-%.2fms render; Music bridge=%.2fms, 7.1 E2E=%.2fms)",
              lbStdSmsl.renderBufferMs, lbLowSmslMusic.renderBufferMs,
              lbStdSmsl.renderBufferMs - lbLowSmslMusic.renderBufferMs,
              lbLowSmslMusic.totalBridgeLatencyMs, lbLowSmsl71.totalE2ELatencyMs);
    }
}

static void testDeferredAutoBackoffAndPcmPacker() {
    std::printf("\n=== Step 1: Deferred Auto-Backoff, DominantPacketTracker & UB-Free PCM Packer ===\n");

    // 1. Positive Auto-Backoff (true scheduling jitter -> +64 bump, 2.0 s cooldown, ceiling clamp)
    {
        DeferredAutoBackoff ab;
        ab.reset();
        auto feedLocked = [&](double sec) {
            const int n = static_cast<int>(std::ceil(sec / 0.01));
            for (int i = 0; i < n; ++i) ab.onLockedTick(0.01);
        };
        feedLocked(1.2); // >= 1.0 s armed (realistic 10 ms ticks)
        ab.onUnderrun(2000000, 1995000, 0);
        // Normal capture packet arrives 10 ms after previous push (no stall, no discontinuity)
        const int b1 = ab.evaluate(2006000, 2005000, 0, false, 10.0, 640, 1056);
        // Immediate second underrun inside 2.0 s cooldown must NOT bump
        feedLocked(0.5);
        ab.onUnderrun(2500000, 2495000, 0);
        const int bCooldown = ab.evaluate(2506000, 2505000, 0, false, 10.0, 640, 1056);
        // After >= 2.0 s locked, another jitter underrun bumps to 128
        feedLocked(2.1);
        ab.onUnderrun(4700000, 4695000, 0);
        const int b2 = ab.evaluate(4706000, 4705000, 0, false, 10.0, 640, 1056);
        CHECK(b1 == 64 && bCooldown == -1 && b2 == 128 && ab.backoffFrames() == 128,
              "Deferred Auto-Backoff positive: b1=%d, cooldown=%d, b2=%d", b1, bCooldown, b2);
    }

    // 2. Negative Auto-Backoff (500 ms capture stall + delayed DATA_DISCONTINUITY -> MUST VETO!)
    {
        DeferredAutoBackoff ab;
        ab.reset();
        auto feedLocked = [&](double sec) {
            const int n = static_cast<int>(std::ceil(sec / 0.01));
            for (int i = 0; i < n; ++i) ab.onLockedTick(0.01);
        };
        feedLocked(2.5);
        ab.onUnderrun(3012000, 3000000, 0);
        // Capture resumes 500 ms later with DATA_DISCONTINUITY
        ab.noteDiscontinuity();
        const int bDisc = ab.evaluate(3505000, 3500000, 0, false, 10.0, 640, 1056);

        // Also test pure stall gap (> 35 ms) even WITHOUT DATA_DISCONTINUITY flag -> MUST VETO!
        feedLocked(2.5);
        ab.onUnderrun(6012000, 6000000, 0);
        const int bStall = ab.evaluate(6085000, 6080000, 0, false, 10.0, 640, 1056);
        CHECK(bDisc == -1 && bStall == -1 && ab.backoffFrames() == 0,
              "Deferred Auto-Backoff vetoes DATA_DISCONTINUITY & >35ms capture stalls (backoff=%d)", ab.backoffFrames());
    }

    // 3. DominantPacketTracker ignores partial startup and coalesced >960 bursts
    {
        DominantPacketTracker tr;
        tr.reset(480);
        tr.push(48);   // partial startup ignored
        tr.push(1440); // coalesced burst ignored
        bool changed = false;
        for (int i = 0; i < 10; ++i) {
            if (tr.push(144)) changed = true;
        }
        CHECK(changed && tr.dominant() == 144,
              "DominantPacketTracker cleanly converges to steady 144 frames while rejecting 48/1440 outliers");
    }

    // 4. UB-free PCM Packer: +1.0f / -1.0f / NaN / +Inf across Float32, Int32, Int24In32, Int24Packed, Int16 + SW volume
    {
        const float qNaN = std::numeric_limits<float>::quiet_NaN();
        const float pInf = std::numeric_limits<float>::infinity();
        const float inL[4] = { +1.0f, -1.0f, qNaN, +1.5f };
        const float inR[4] = { 0.0f,  +0.5f, pInf, -1.5f };
        const float* ptrs[2] = { inL, inR };

        // Int32: +1.0f MUST clamp to +2147483647 (NEVER INT32_MIN UB wrap!), NaN/Inf -> 0
        PcmFormatPacker p32;
        p32.prepare(48000, BridgeOutputFormat::Int32, false);
        int32_t out32[8] = {};
        p32.packPlanar(ptrs, 2, 4, reinterpret_cast<uint8_t*>(out32));
        CHECK(out32[0] == INT32_MAX && out32[1] == 0 &&
              out32[2] == INT32_MIN && out32[3] == 1073741824 &&
              out32[4] == 0 && out32[5] == 0 &&
              out32[6] == INT32_MAX && out32[7] == INT32_MIN,
              "Int32 packer has 0 UB wraparound at +1.0f/+1.5f & sanitizes NaN/Inf");

        // Int24In32: MUST be MSB-aligned (low byte 0x00)
        PcmFormatPacker p24c;
        p24c.prepare(48000, BridgeOutputFormat::Int24In32, false);
        uint32_t out24c[8] = {};
        p24c.packPlanar(ptrs, 2, 4, reinterpret_cast<uint8_t*>(out24c));
        CHECK(out24c[0] == 0x7FFFFF00u && out24c[2] == 0x80000000u &&
              (out24c[3] & 0xFFu) == 0u && out24c[4] == 0u,
              "Int24-in-32 packer is exact MSB-aligned (0x%08X / 0x%08X)", out24c[0], out24c[2]);

        // Int24Packed: 3-byte little-endian (+1.0 -> 0x7FFFFF, -1.0 -> 0x800000)
        PcmFormatPacker p24p;
        p24p.prepare(48000, BridgeOutputFormat::Int24Packed, false);
        uint8_t out24p[24] = {};
        p24p.packPlanar(ptrs, 2, 4, out24p);
        const uint32_t s0 = uint32_t(out24p[0]) | (uint32_t(out24p[1]) << 8) | (uint32_t(out24p[2]) << 16);
        const uint32_t s2 = uint32_t(out24p[6]) | (uint32_t(out24p[7]) << 8) | (uint32_t(out24p[8]) << 16);
        CHECK(s0 == 0x7FFFFFu && s2 == 0x800000u,
              "Int24-packed 3-byte little-endian exact (+1.0=0x%06X, -1.0=0x%06X)", s0, s2);

        // Int16 TPDF dither + Exclusive SW volume mute safety
        PcmFormatPacker p16;
        p16.prepare(48000, BridgeOutputFormat::Int16, true);
        std::vector<float> zL(2048, 0.0f), zR(2048, 1.0f);
        const float* zPtrs[2] = { zL.data(), zR.data() };
        std::vector<int16_t> out16(4096, 0);
        p16.packPlanar(zPtrs, 2, 2048, reinterpret_cast<uint8_t*>(out16.data()), 0.5f, false);
        double meanZeroCh = 0.0;
        bool ditherWithin1Lsb = true;
        for (int i = 0; i < 2048; ++i) {
            meanZeroCh += out16[2 * i];
            if (std::abs(out16[2 * i]) > 1) ditherWithin1Lsb = false;
        }
        meanZeroCh /= 2048.0;
        // Now test mute engages cleanly to exact 0 (ear-blast guard!)
        std::vector<int16_t> outMuted(4096, 0);
        p16.packPlanar(zPtrs, 2, 2048, reinterpret_cast<uint8_t*>(outMuted.data()), 1.0f, true);
        CHECK(ditherWithin1Lsb && std::abs(meanZeroCh) < 0.15 &&
              std::abs(out16[2 * 2047 + 1] - 16384) <= 2 &&
              std::abs(outMuted[2 * 2047 + 1]) <= 1,
              "Int16 TPDF dither (mean=%.3f, <=1 LSB) & Exclusive SW vol/mute (0.5=%d, muted=%d)",
              meanZeroCh, static_cast<int>(out16[2 * 2047 + 1]), static_cast<int>(outMuted[2 * 2047 + 1]));
    }
}

static void testGamePresetResolverStateMachine() {
    std::printf("\n=== Step 2: Per-Game Auto-Preset Resolver State Machine (All Red Team #3 Cases) ===\n");
    const std::wstring kVirt = L"{0.0.0.00000000}.{virt-sink}";
    const std::wstring kPhys = L"{0.0.0.00000000}.{phys-smsl}";

    auto makeSession = [&](uint32_t pid, const wchar_t* exe, AppCategory cat, bool active,
                           bool activeOnVirt, bool routedToVirt,
                           std::vector<std::wstring> endpoints, const wchar_t* path = L"") {
        AudioSessionEntry s{};
        s.pid = pid;
        s.allPids = { pid };
        s.exeName = exe;
        s.displayName = exe;
        s.category = cat;
        s.isKnownGame = (cat == AppCategory::Game);
        s.isVoiceExcluded = (cat == AppCategory::Voice);
        s.isActive = active;
        s.activeStreamOnVirtual = activeOnVirt;
        s.isRoutedToVirtual = routedToVirt;
        s.allEndpointIds = std::move(endpoints);
        s.endpointId = s.allEndpointIds.empty() ? L"" : s.allEndpointIds.front();
        s.sessionPath = path;
        return s;
    };

    // 1. Built-in zero-OpenProcess genre heuristics + UE folder-token fallback + Rhythm opt-out + INI/NaN sanitize
    {
        CHECK(game_preset_util::classifyGameGenreHint(L"cs2.exe") == GameGenreHint::CompetitiveFps &&
              game_preset_util::classifyGameGenreHint(L"eldenring.exe") == GameGenreHint::Immersive3A &&
              game_preset_util::classifyGameGenreHint(L"osu!.exe") == GameGenreHint::RhythmOptOut &&
              game_preset_util::classifyGameGenreHint(L"Client-Win64-Shipping.exe",
                  L"\\Device\\HarddiskVolume4\\WeGameApps\\Delta Force\\Client-Win64-Shipping.exe") == GameGenreHint::CompetitiveFps &&
              game_preset_util::classifyGameGenreHint(L"Client-Win64-Shipping.exe",
                  L"\\Device\\HarddiskVolume4\\Kuro Games\\Wuthering Waves\\Client-Win64-Shipping.exe") == GameGenreHint::Immersive3A &&
              game_preset_util::canonicalizeExeKey(L" CS2.exe\r\ninject=1 ") == L"cs2.exeinject1",
              "Genre heuristics (FPS/3A/Rhythm/UE folder tokens) & INI-safe canonicalizeExeKey passed");

        GameAcousticProfile bad{};
        bad.roomProfile = 99;
        bad.virtualRoom = 9;
        bad.listeningDistanceM = 15.0f;
        bad.stretchMaxDeg = std::numeric_limits<float>::quiet_NaN();
        bad.nativeLfeGainDb = +99.0f;
        bad.nativeSurroundTrimDb = -50.0f;
        bad.sanitize();
        GameAcousticProfile badCin{};
        badCin.virtualRoom = 1;
        badCin.listeningDistanceM = 8.0f;
        badCin.sanitize();
        GameAcousticProfile badCinNan{};
        badCinNan.virtualRoom = 1;
        badCinNan.listeningDistanceM = std::numeric_limits<float>::quiet_NaN();
        badCinNan.sanitize();
        GameAcousticProfile badCon{};
        badCon.virtualRoom = 2;
        badCon.listeningDistanceM = std::numeric_limits<float>::quiet_NaN();
        badCon.sanitize();
        CHECK(bad.roomProfile == 2 && bad.virtualRoom == 2 &&
              std::abs(bad.listeningDistanceM - 10.0f) < 1e-3f &&
              badCin.virtualRoom == 1 && std::abs(badCin.listeningDistanceM - 6.5f) < 1e-3f &&
              badCinNan.virtualRoom == 1 && std::abs(badCinNan.listeningDistanceM - 4.5f) < 1e-3f &&
              badCon.virtualRoom == 2 && std::abs(badCon.listeningDistanceM - 6.0f) < 1e-3f &&
              std::isfinite(bad.stretchMaxDeg) &&
              bad.nativeLfeGainDb == 6.0f && bad.nativeSurroundTrimDb == -3.0f,
              "GameAcousticProfile::sanitize clamps out-of-range & NaN values (Cinema 0.8..6.5m, Concert 0.8..10.0m) safely");
    }

    // 2. Per-App vs Global Mode eligibility + Heuristic FPS never auto-Exclusive + Rhythm Opt-Out no-op
    {
        GamePresetResolver r;
        GameResolverInput in{};
        in.virtualEndpointId = kVirt;
        in.physicalEndpointId = kPhys;
        in.globalModeRunning = false; // Per-App Mode
        in.currentSceneSlot = 0; // Music
        in.currentBridgeLatency = BridgeLatencyProfile::Standard;
        in.sessions = {
            makeSession(100, L"Spotify.exe", AppCategory::Music, true, true, true, { kVirt }),
            makeSession(200, L"cs2.exe", AppCategory::Game, true, false, false, { kPhys }) // Unrouted on physical!
        };
        auto d1 = r.tick(in, 1000);
        CHECK(!d1.isEngaged, "Per-App Mode: unrouted physical game does NOT hijack routed Spotify");

        // Rhythm game on virtual sink -> Opt-Out no-op!
        in.sessions = { makeSession(300, L"osu!.exe", AppCategory::Game, true, true, true, { kVirt }) };
        auto dOsu = r.tick(in, 2000);
        CHECK(!dOsu.isEngaged, "Rhythm game (osu!.exe) defaults to Off opt-out and never hijacks audio");

        // Global Mode (isRoutedToVirtual == false!) with CS2 on virtual sink -> engages FPS + LowLatency (NEVER auto-Exclusive!)
        // Also verify zero-copy sessionsPtr path produces identical engagement with empty in.sessions!
        in.globalModeRunning = true;
        const std::vector<AudioSessionEntry> cs2Sessions = {
            makeSession(200, L"cs2.exe", AppCategory::Game, true, true, false, { kVirt })
        };
        in.sessions.clear();
        in.sessionsPtr = &cs2Sessions;
        auto d2 = r.tick(in, 3000);
        in.sessionsPtr = nullptr;
        CHECK(d2.isEngaged && d2.effectiveMode == GamePresetMode::CompetitiveFps &&
              d2.effectiveAcoustic.roomProfile == 1 &&
              d2.effectiveBridgeLatency == BridgeLatencyProfile::LowLatency &&
              d2.acousticChanged && d2.bridgeLatencyChanged && d2.osdEvent == GameOsdEvent::Engaged,
              "Global Mode CS2 (zero-copy sessionsPtr) engages CompetitiveFps + LowLatency (never auto-Exclusive!)");
    }

    // 3. Hard Voice-Exclusive Safety Gate (multi-endpoint inactive Discord + 30s anti-flap cooldown + Per-App block)
    {
        GamePresetResolver r;
        GamePresetRule rule{};
        rule.exeKey = L"cs2.exe";
        rule.mode = GamePresetMode::CompetitiveFps;
        rule.bridgeLatencyPref = GameBridgeLatencyPref::ExclusiveLowLatency;
        r.upsertRule(rule);

        GameResolverInput in{};
        in.virtualEndpointId = kVirt;
        in.physicalEndpointId = kPhys;
        in.globalModeRunning = true;
        in.currentBridgeLatency = BridgeLatencyProfile::Standard;
        in.sessions = { makeSession(200, L"cs2.exe", AppCategory::Game, true, true, false, { kVirt }) };
        auto dExcl = r.tick(in, 1000);

        // Mid-match: INACTIVE Discord sits on BOTH virtual & physical endpoints (tests multi-endpoint dedup fix!)
        in.sessions.push_back(makeSession(900, L"Discord.exe", AppCategory::Voice, false, false, false, { kVirt, kPhys }));
        auto dDown = r.tick(in, 2000);

        // Discord closes at t=3000 -> MUST stay downgraded during 30s anti-flap cooldown!
        in.sessions.pop_back();
        auto dCool = r.tick(in, 15000);
        // After 30s cooldown (t=33000) -> safely re-promotes to ExclusiveLowLatency!
        auto dPromo = r.tick(in, 33000);

        // Switching to Per-App Mode MUST immediately block Exclusive!
        in.globalModeRunning = false;
        in.sessions[0].isRoutedToVirtual = true;
        auto dPerApp = r.tick(in, 34000);

        CHECK(dExcl.effectiveBridgeLatency == BridgeLatencyProfile::ExclusiveLowLatency &&
              dDown.effectiveBridgeLatency == BridgeLatencyProfile::LowLatency &&
              dDown.bridgeLatencyChanged &&
              dDown.exclusiveDowngradeReason == ExclusiveDowngradeReason::VoiceAppOnPhysical &&
              dDown.blockingVoiceExe == L"Discord.exe" &&
              dCool.effectiveBridgeLatency == BridgeLatencyProfile::LowLatency &&
              dCool.exclusiveDowngradeReason == ExclusiveDowngradeReason::VoiceCooldownActive &&
              dPromo.effectiveBridgeLatency == BridgeLatencyProfile::ExclusiveLowLatency &&
              dPromo.bridgeLatencyChanged &&
              dPerApp.effectiveBridgeLatency == BridgeLatencyProfile::LowLatency &&
              dPerApp.exclusiveDowngradeReason == ExclusiveDowngradeReason::PerAppModeBlocked,
              "Voice-Exclusive Safety Gate (inactive multi-ep Discord, 30s cooldown, Per-App block) passed");
    }

    // 4. Dual-Plane Blue (2.0) <-> Green (7.1) Cutscene Flips (no override reset, no bridge restart, no OSD spam!)
    {
        GamePresetResolver r;
        GameResolverInput in{};
        in.virtualEndpointId = kVirt;
        in.physicalEndpointId = kPhys;
        in.globalModeRunning = true;
        in.isNativeSurround = false; // Blue 2.0 intro video
        in.sessions = { makeSession(500, L"eldenring.exe", AppCategory::Game, true, true, false, { kVirt }) };
        auto dBlue = r.tick(in, 1000);
        in.currentBridgeLatency = dBlue.effectiveBridgeLatency;

        // Flip to Green 7.1 gameplay
        in.isNativeSurround = true;
        auto dGreen = r.tick(in, 2000);
        // Steady Green tick -> idempotent (no redundant change!)
        auto dSteady = r.tick(in, 3000);

        CHECK(dBlue.isEngaged && dBlue.effectiveMode == GamePresetMode::Immersive3A &&
              dGreen.isEngaged && dGreen.acousticChanged && !dGreen.bridgeLatencyChanged &&
              dGreen.osdEvent == GameOsdEvent::None &&
              std::abs(dGreen.effectiveAcoustic.nativeLfeGainDb - 1.5f) < 0.01f &&
              !dSteady.acousticChanged && !dSteady.bridgeLatencyChanged,
              "Blue <-> Green cutscene flip re-applies plane overlay with 0 bridge restart & 0 OSD spam");
    }

    // 5. Dual-Condition Hysteresis (4s process exit vs 60s silent cutscene vs 20s Alt-Tab with Spotify)
    {
        GamePresetResolver r;
        GameResolverInput in{};
        in.virtualEndpointId = kVirt;
        in.physicalEndpointId = kPhys;
        in.globalModeRunning = true;
        in.currentSceneSlot = 0; // Music
        in.currentBridgeLatency = BridgeLatencyProfile::Standard;
        in.currentWorkshopEnabled = true; // Verify Workshop suspend + restore!
        in.sessions = { makeSession(600, L"cs2.exe", AppCategory::Game, true, true, false, { kVirt }) };

        auto dStart = r.tick(in, 1000);
        in.currentBridgeLatency = dStart.effectiveBridgeLatency;
        in.currentWorkshopEnabled = false;

        // Silent 35s cutscene with NO competing audio -> MUST HOLD (< 60s)!
        in.sessions[0].isActive = false;
        in.sessions[0].activeStreamOnVirtual = false;
        auto dCut35 = r.tick(in, 36000);

        // User Alt-Tabs and starts Spotify -> yields at 20s from silent start!
        in.sessions.push_back(makeSession(100, L"Spotify.exe", AppCategory::Music, true, true, false, { kVirt }));
        auto dAltTab = r.tick(in, 37000); // silentSince=36000 -> wait, silentSince was set at t=36000; check t=56000!
        auto dAltTabDone = r.tick(in, 56000);

        CHECK(dStart.shouldSuspendWorkshop && dCut35.isEngaged && dAltTab.isEngaged &&
              !dAltTabDone.isEngaged && dAltTabDone.shouldRestorePriorScene &&
              dAltTabDone.shouldRestorePriorBridgeLatency && dAltTabDone.shouldRestoreWorkshop &&
              dAltTabDone.restoreSceneSlot == 0 && dAltTabDone.restoreBridgeLatency == BridgeLatencyProfile::Standard,
              "Silent cutscene holds 35s, Alt-Tab with Spotify yields at 20s & restores Music/Standard/Workshop");

        // Fast process exit (session completely gone) -> restores in 4s (NOT 20s!)
        in.currentBridgeLatency = BridgeLatencyProfile::Standard;
        in.sessions = { makeSession(601, L"cs2.exe", AppCategory::Game, true, true, false, { kVirt }) };
        r.tick(in, 60000);
        in.sessions.clear();
        auto dExit2s = r.tick(in, 62000);
        auto dExit5s = r.tick(in, 66500);
        CHECK(dExit2s.isEngaged && !dExit5s.isEngaged && dExit5s.shouldRestorePriorScene,
              "Process exit restores cleanly after 4s handoff grace (not 20s stale delay)");
    }

    // 6. Independent Scene/Latency Overrides + PID-tracked Alt-Tab vs Restart + Multi-Game Tie-Break
    {
        GamePresetResolver r;
        GameResolverInput in{};
        in.virtualEndpointId = kVirt;
        in.physicalEndpointId = kPhys;
        in.globalModeRunning = true;
        in.currentSceneSlot = 0;
        in.currentBridgeLatency = BridgeLatencyProfile::Standard;
        in.sessions = { makeSession(1000, L"cs2.exe", AppCategory::Game, true, true, false, { kVirt }) };
        auto d0 = r.tick(in, 1000);
        in.currentBridgeLatency = d0.effectiveBridgeLatency;

        // User manually selects Movie scene (does NOT override bridge latency!)
        r.notifyUserManualSceneChange(2000);
        auto dMan = r.tick(in, 3000);

        // User Alt-Tabs to Spotify past 20s yield (PID 1000 still alive!) -> exits WITHOUT yanking Movie back to Music,
        // yet STILL restores bridge latency back to Standard!
        in.sessions = {
            makeSession(1000, L"cs2.exe", AppCategory::Game, false, false, false, { kVirt }),
            makeSession(100, L"Spotify.exe", AppCategory::Music, true, true, false, { kVirt })
        };
        r.tick(in, 4000);
        auto dYield = r.tick(in, 25000);
        in.currentBridgeLatency = dYield.effectiveBridgeLatency;

        // Alt-Tab BACK to SAME PID 1000 -> MUST remember sceneOverriddenByUser!
        in.sessions = { makeSession(1000, L"cs2.exe", AppCategory::Game, true, true, false, { kVirt }) };
        auto dReturnSamePid = r.tick(in, 26000);

        // Close CS2 and relaunch with BRAND-NEW PID 5000 -> MUST reset manual override & engage automatically!
        in.sessions.clear();
        r.tick(in, 27000);
        r.tick(in, 32000);
        in.sessions = { makeSession(5000, L"cs2.exe", AppCategory::Game, true, true, false, { kVirt }) };
        auto dRestartNewPid = r.tick(in, 33000);

        // Multi-game tie-break: brand-new launch of eldenring.exe (PID 7000) beats steady incumbent cs2.exe!
        in.sessions.push_back(makeSession(7000, L"eldenring.exe", AppCategory::Game, true, true, false, { kVirt }));
        auto dNewGameWins = r.tick(in, 34000);
        // Next steady tick keeps incumbent eldenring.exe (no ping-pong!)
        auto dNoPingPong = r.tick(in, 35000);

        CHECK(dMan.sceneOverriddenByUser && !dMan.acousticActive &&
              !dYield.shouldRestorePriorScene && dYield.shouldRestorePriorBridgeLatency &&
              dReturnSamePid.sceneOverriddenByUser && !dReturnSamePid.acousticActive &&
              !dRestartNewPid.sceneOverriddenByUser && dRestartNewPid.acousticActive &&
              dNewGameWins.activeGameKey == L"eldenring.exe" && dNewGameWins.osdEvent == GameOsdEvent::SwitchedGame &&
              dNoPingPong.activeGameKey == L"eldenring.exe" && dNoPingPong.osdEvent == GameOsdEvent::None,
              "Independent overrides, Alt-Tab same-PID memory, restart new-PID reset & multi-game tie-break passed");
    }

    // 7. Remembered tweaks & Master toggle OFF clean disengage
    {
        GamePresetResolver r;
        GameAcousticProfile customFps = GameAcousticProfile::competitiveFps();
        customFps.nativeSurroundTrimDb = +4.0f;
        r.recordGameTweaks(L"cs2.exe", GamePresetMode::CompetitiveFps, customFps);

        GameResolverInput in{};
        in.virtualEndpointId = kVirt;
        in.physicalEndpointId = kPhys;
        in.globalModeRunning = true;
        in.isNativeSurround = true;
        in.sessions = { makeSession(800, L"cs2.exe", AppCategory::Game, true, true, false, { kVirt }) };
        auto dTw = r.tick(in, 1000);
        in.autoPresetMasterEnabled = false;
        auto dOff = r.tick(in, 2000);

        CHECK(dTw.isEngaged && std::abs(dTw.effectiveAcoustic.nativeSurroundTrimDb - 4.0f) < 0.01f &&
              dTw.needsBackgroundSessionPoll &&
              !dOff.isEngaged && dOff.shouldRestorePriorScene && !dOff.needsBackgroundSessionPoll,
              "Remembered per-game tweaks overlay & Master toggle OFF clean restore passed");
    }

    // 8. v1.3 Per-Game EQ Preset Classification + Non-Destructive EQ Override & Restore
    {
        CHECK(game_preset_util::classifyGameEqPresetId(L"cs2.exe") == 15 &&
              game_preset_util::classifyGameEqPresetId(L"VALORANT-Win64-Shipping.exe") == 16 &&
              game_preset_util::classifyGameEqPresetId(L"TslGame.exe") == 17 &&
              game_preset_util::classifyGameEqPresetId(L"Cyberpunk2077.exe") == 18 &&
              game_preset_util::classifyGameEqPresetId(L"osu!.exe") == 0,
              "classifyGameEqPresetId maps CS2/Valorant/PUBG/3A cleanly and skips rhythm games");

        GamePresetResolver r;
        GameResolverInput in{};
        in.virtualEndpointId = kVirt;
        in.physicalEndpointId = kPhys;
        in.globalModeRunning = true;
        in.sessions = { makeSession(901, L"cs2.exe", AppCategory::Game, true, true, false, { kVirt }) };
        auto dEnter = r.tick(in, 1000);
        // User overrides EQ manually -> resolver yields and never fights!
        r.notifyUserManualEqChange(1500);
        auto dAfterMan = r.tick(in, 2000);
        // Relaunch with new PID -> auto-EQ engages again and restores cleanly on exit!
        in.sessions.clear();
        r.tick(in, 2500);
        r.tick(in, 7000);
        in.sessions = { makeSession(902, L"TslGame.exe", AppCategory::Game, true, true, false, { kVirt }) };
        auto dPubg = r.tick(in, 8000);
        in.sessions.clear();
        r.tick(in, 9000);
        auto dExit = r.tick(in, 14000);
        CHECK(dEnter.gameEqChanged && dEnter.effectiveGameEqId == 15 &&
              dAfterMan.eqOverriddenByUser && !dAfterMan.gameEqChanged &&
              dPubg.gameEqChanged && dPubg.effectiveGameEqId == 17 &&
              dExit.shouldRestorePriorEq && dExit.gameEqChanged,
              "Game EQ overlay auto-engage, manual-override respect, new-PID reset & clean exit restore passed");
    }
}

#ifndef SPATIAL_AUDIO_BRIDGE_STANDALONE_TEST
static void testConfigStoreV14RoundTripAndCollisionGuard() {
    std::printf("\n=== Audio Test: ConfigStore v14 FlavorEQ / Hearing / Pinna / Hotkey Collision Guard ===\n");
    const std::wstring tmpPath = (std::filesystem::temp_directory_path() / L"spatialstage_v14_roundtrip_test.ini").wstring();
    std::error_code ec;
    std::filesystem::remove(tmpPath, ec);

    AppConfig outCfg{};
    ConfigStore::initDefaultScenes(outCfg);
    outCfg.blueScenes[static_cast<size_t>(SceneSlot::Music)].flavorEqEnabled = true;
    outCfg.blueScenes[static_cast<size_t>(SceneSlot::Music)].flavorPresetId = EqPresetId::MusicVocalAcg;
    outCfg.blueScenes[static_cast<size_t>(SceneSlot::Music)].flavorPeqCount = 2;
    outCfg.blueScenes[static_cast<size_t>(SceneSlot::Music)].flavorPeq[0] = { true, 0, 2200.0f, 2.8f, 0.95f };
    outCfg.blueScenes[static_cast<size_t>(SceneSlot::Music)].flavorPeq[1] = { true, 1, 100.0f, -1.5f, 0.71f };
    outCfg.blueScenes[static_cast<size_t>(SceneSlot::Music)].eqAutoLoudnessEnabled = false;
    outCfg.blueScenes[static_cast<size_t>(SceneSlot::Music)].flavorUserPreampDb = -1.5f;
    outCfg.blueScenes[static_cast<size_t>(SceneSlot::Music)].savedManualPreampDb = -1.5f;
    outCfg.userEqSlots[0].name = "深夜人声";
    outCfg.userEqSlots[0].hasData = true;
    outCfg.userEqSlots[0].bandCount = 1;
    outCfg.userEqSlots[0].bands[0] = { true, 0, 2500.0f, 2.2f, 1.0f };
    outCfg.pinnedMusicExtraPreset = EqPresetId::MusicWarm;
    outCfg.pinnedGameExtraPreset = EqPresetId::GameTarkov;
    outCfg.params.personalHearingEnabled = true;
    outCfg.params.personalHearingStrength = 0.75f;
    outCfg.params.personalLeftDb[2] = +2.5f;
    outCfg.params.personalRightDb[2] = -1.5f;
    outCfg.hpCalRecentKeys = {
        "oratory1990|over-ear|Sennheiser HD 650",
        "oratory1990|over-ear|Sony WH-1000XM5",
        "oratory1990|over-ear|AKG K701",
        "oratory1990|over-ear|HIFIMAN Sundara",
        "oratory1990|over-ear|Extra Fifth Should Truncate"
    };
    outCfg.hearingProfile.hasMeasurement = true;
    outCfg.hearingProfile.rawThreshLDbfs = { -55.0f, -58.0f, -92.0f, -63.0f, -60.0f, -54.0f };
    outCfg.hearingProfile.rawThreshRDbfs = { -56.0f, -59.0f, -91.5f, -64.0f, -61.0f, -55.0f };
    outCfg.params.pinnaProfileId = static_cast<int>(PinnaProfileId::SadieII);
    outCfg.params.pinnaDecayPct = 0.45f;
    outCfg.params.pinnaEarlyRefEnabled = true;
    {
        WorkshopPresetMemory m1{};
        m1.paramSig = "颅内双箱巡航|speed,spread,elev,room";
        m1.params[0] = 0.52f;
        m1.params[1] = 120.0f;
        m1.orbAzOffsetDeg[0] = -25.0f;
        m1.orbElOffsetDeg[0] = +15.0f;
        m1.orbGainMul[0] = 1.25f;
        outCfg.workshopPresetMemory["builtin_8d_cruise"] = m1;

        WorkshopPresetMemory m2{};
        m2.paramSig = "教堂穹顶与无声密室|anechoic,dome,bright,stage";
        m2.params[0] = 0.85f;
        outCfg.workshopPresetMemory["builtin_dome_anechoic"] = m2;
    }
    outCfg.hotkeyModifiers = 0x0001 | 0x0008;
    outCfg.hotkeyVk = 'V';
    ConfigStore::applySceneProfile(outCfg.params, outCfg.blueScenes[static_cast<size_t>(SceneSlot::Music)]);

    const bool saved = ConfigStore::saveToPath(tmpPath, outCfg);
    // Append legacy v1.3/v1.4 pinnaHotkey* keys to verify clean backward-compatible INI loading!
    {
        std::ofstream af(std::filesystem::path(tmpPath), std::ios::app);
        af << "pinnaHotkeyEnabled=1\npinnaHotkeyModifiers=9\npinnaHotkeyVk=86\n";
    }
    AppConfig inCfg{};
    const bool loaded = ConfigStore::loadFromPath(tmpPath, inCfg, false);
    std::filesystem::remove(tmpPath, ec);

    const auto& mus = inCfg.blueScenes[static_cast<size_t>(SceneSlot::Music)];
    const auto itWs1 = inCfg.workshopPresetMemory.find("builtin_8d_cruise");
    const auto itWs2 = inCfg.workshopPresetMemory.find("builtin_dome_anechoic");
    const bool wsMemOk = (itWs1 != inCfg.workshopPresetMemory.end()) &&
                         (itWs2 != inCfg.workshopPresetMemory.end()) &&
                         (itWs1->second.paramSig == "颅内双箱巡航|speed,spread,elev,room") &&
                         (std::abs(itWs1->second.params[0] - 0.52f) < 0.005f) &&
                         (std::abs(itWs1->second.params[1] - 120.0f) < 0.01f) &&
                         (std::abs(itWs1->second.orbAzOffsetDeg[0] - (-25.0f)) < 0.05f) &&
                         (std::abs(itWs1->second.orbElOffsetDeg[0] - 15.0f) < 0.05f) &&
                         (std::abs(itWs1->second.orbGainMul[0] - 1.25f) < 0.01f) &&
                         (itWs2->second.paramSig == "教堂穹顶与无声密室|anechoic,dome,bright,stage") &&
                         (std::abs(itWs2->second.params[0] - 0.85f) < 0.005f);
    CHECK(saved && loaded && wsMemOk &&
          mus.flavorEqEnabled && mus.flavorPresetId == EqPresetId::MusicVocalAcg &&
          mus.flavorPeqCount == 2 && std::abs(mus.flavorUserPreampDb + 1.5f) < 0.01f &&
          inCfg.userEqSlots[0].hasData && inCfg.userEqSlots[0].name == "深夜人声" &&
          inCfg.pinnedMusicExtraPreset == EqPresetId::MusicWarm &&
          inCfg.pinnedGameExtraPreset == EqPresetId::GameTarkov &&
          inCfg.params.personalHearingEnabled &&
          std::abs(inCfg.params.personalHearingStrength - 0.75f) < 0.01f &&
          std::abs(inCfg.params.personalLeftDb[2] - 2.5f) < 0.01f &&
          inCfg.hearingProfile.hasMeasurement &&
          inCfg.hpCalRecentKeys.size() == 4 &&
          inCfg.hpCalRecentKeys[0] == "oratory1990|over-ear|Sennheiser HD 650" &&
          inCfg.hpCalRecentKeys[3] == "oratory1990|over-ear|HIFIMAN Sundara" &&
          std::abs(inCfg.hearingProfile.rawThreshLDbfs[2] - (-92.0f)) < 0.05f &&
          std::abs(inCfg.hearingProfile.rawThreshRDbfs[2] - (-91.5f)) < 0.05f &&
          inCfg.params.pinnaProfileId == static_cast<int>(PinnaProfileId::SadieII) &&
          std::abs(inCfg.params.pinnaDecayPct - 0.45f) < 0.01f &&
          inCfg.params.pinnaEarlyRefEnabled &&
          inCfg.hotkeyVk == 'V',
          "ConfigStore v14+v15 round-trip & legacy pinnaHotkey INI tolerance passed");

    // Verify v15 -> v16 migration: untouched 0.60 ear strength upgrades to 1.00, custom 0.75 preserved,
    // legacy headphone manual Preamp scrubbed to 0.0, and fresh initDefaultScenes defaults to 1.00!
    {
        AppConfig fresh{};
        ConfigStore::initDefaultScenes(fresh);
        CHECK(std::abs(fresh.params.personalHearingStrength - 1.00f) < 0.005f,
              "initDefaultScenes defaults personalHearingStrength to 1.00f (zero-DSP-touch)");

        const std::wstring migPath = std::filesystem::temp_directory_path() / L"spatialstage_v15_mig_test.ini";
        {
            std::ofstream mf(migPath, std::ios::trunc);
            mf << "dspTuningVersion=15\n"
               << "personalHearingStrength=0.60\n"
               << "hpCalUserPreampDb=-6.0\n";
        }
        AppConfig migCfg{};
        const bool ok1 = ConfigStore::loadFromPath(migPath, migCfg, false);
        std::filesystem::remove(migPath, ec);
        CHECK(ok1 &&
              std::abs(migCfg.params.personalHearingStrength - 1.00f) < 0.005f &&
              std::abs(migCfg.params.hpCalUserPreampDb) < 0.005f,
              "v15 -> v16 migration upgrades 0.60 ear strength -> 1.00 and scrubs legacy hpCalUserPreampDb");

        const std::wstring custPath = std::filesystem::temp_directory_path() / L"spatialstage_v15_cust_test.ini";
        {
            std::ofstream cf(custPath, std::ios::trunc);
            cf << "dspTuningVersion=15\n"
               << "personalHearingStrength=0.75\n";
        }
        AppConfig custCfg{};
        const bool ok2 = ConfigStore::loadFromPath(custPath, custCfg, false);
        std::filesystem::remove(custPath, ec);
        CHECK(ok2 && std::abs(custCfg.params.personalHearingStrength - 0.75f) < 0.005f,
              "v15 -> v16 migration preserves custom non-0.60 personalHearingStrength (0.75)");
    }

    // Verify per-scene headphone storage ("应用于所有声场预设" ON vs OFF) + backward compat with old config.ini
    {
        const std::wstring hpScPath = std::filesystem::temp_directory_path() / L"spatialstage_hp_scene_test.ini";
        AppConfig outHp{};
        ConfigStore::initDefaultScenes(outHp);
        CHECK(outHp.hpCalApplyAllScenes, "hpCalApplyAllScenes defaults to true");

        outHp.hpCalApplyAllScenes = false;
        outHp.activeBlueScene = SceneSlot::Music;
        auto& hpMus = outHp.sceneHeadphones[static_cast<size_t>(SceneSlot::Music)];
        hpMus.eqEnabled = true;
        hpMus.selectedKey = "oratory1990|over-ear|Sennheiser HD 650";
        hpMus.selectedName = "Sennheiser HD 650";
        hpMus.peqCount = 1;
        hpMus.peq[0] = { true, 0, 100.0f, 3.0f, 1.0f };

        auto& hpGame = outHp.sceneHeadphones[static_cast<size_t>(SceneSlot::Game)];
        hpGame.eqEnabled = true;
        hpGame.selectedKey = "oratory1990|in-ear|Moondrop Blessing 3";
        hpGame.selectedName = "Moondrop Blessing 3";
        hpGame.targetMode = 1;
        hpGame.optStrength = 0.80f;
        hpGame.peqCount = 1;
        hpGame.peq[0] = { true, 0, 3000.0f, -2.5f, 2.0f };

        ConfigStore::applyHeadphoneConfig(outHp, hpMus);
        const bool okSave = ConfigStore::saveToPath(hpScPath, outHp);
        AppConfig inHp{};
        const bool okLoad = ConfigStore::loadFromPath(hpScPath, inHp, false);
        std::filesystem::remove(hpScPath, ec);

        const uint32_t epBeforeSame = inHp.params.hpCalProfileEpoch;
        const bool chgSame = ConfigStore::applyHeadphoneConfig(inHp, inHp.sceneHeadphones[static_cast<size_t>(SceneSlot::Music)]);
        const uint32_t epAfterSame = inHp.params.hpCalProfileEpoch;
        const bool chgGame = ConfigStore::applyHeadphoneConfig(inHp, inHp.sceneHeadphones[static_cast<size_t>(SceneSlot::Game)]);
        const uint32_t epAfterGame = inHp.params.hpCalProfileEpoch;

        CHECK(okSave && okLoad &&
              !inHp.hpCalApplyAllScenes &&
              inHp.sceneHeadphones[static_cast<size_t>(SceneSlot::Music)].selectedName == "Sennheiser HD 650" &&
              inHp.sceneHeadphones[static_cast<size_t>(SceneSlot::Game)].selectedName == "Moondrop Blessing 3" &&
              !chgSame && (epAfterSame == epBeforeSame) &&
              chgGame && (epAfterGame == epBeforeSame + 1u) &&
              inHp.hpCalSelectedName == "Moondrop Blessing 3" &&
              inHp.hpCalTargetMode == 1 &&
              std::abs(inHp.hpCalOptStrength - 0.80f) < 0.01f &&
              inHp.params.hpCalPeqCount == 1 &&
              std::abs(inHp.params.hpCalPeq[0].gainDb + 2.5f) < 0.01f,
              "Per-scene headphone persistence, scene switch, and zero-glitch identical-epoch guard passed");
    }
}

static void testWave2AtomicConfigAndAudioControlWorker() {
    std::printf("\n=== Wave 2: Atomic ConfigStore & Headless IAudioTransport / AudioControlWorker ===\n");

    // 1. Atomic ConfigStore::saveToPath + live migration persist (loadFromPath(..., persistMigration=true))
    {
        std::error_code ec;
        const auto testDir = std::filesystem::temp_directory_path() / L"spatialstage_wave2_atomic_cfg";
        std::filesystem::remove_all(testDir, ec);
        std::filesystem::create_directories(testDir, ec);
        const auto cfgFile = testDir / L"config.ini";

        {
            std::ofstream ofs(cfgFile, std::ios::binary | std::ios::trunc);
            ofs << "[General]\n"
                << "dspTuningVersion=15\n"
                << "personalHearingStrength=0.60\n"
                << "hpCalUserPreampDb=-4.5\n"
                << "userTrimDb=-6.0\n";
        }

        // Must close ifstream BEFORE atomic MoveFileExW so NTFS never hits ERROR_SHARING_VIOLATION!
        AppConfig migCfg{};
        migCfg.params.userTrimDb = -4.0f; // Pre-populated non-zero trim must also be scrubbed to 0.0 dB
        const bool loadOk = ConfigStore::loadFromPath(cfgFile.wstring(), migCfg, /*persistMigration=*/true);

        std::string rawAfterMig;
        {
            std::ifstream ifs(cfgFile, std::ios::binary);
            rawAfterMig.assign((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
        }
        const bool wroteV18 = (rawAfterMig.find("dspTuningVersion=18") != std::string::npos);
        const bool noUserTrimWritten = (rawAfterMig.find("userTrimDb=") == std::string::npos);

        // Verify both non-write-through (GUI hot path) and write-through (shutdown) + empty-path guard
        const bool saveFastOk = ConfigStore::saveToPath(cfgFile.wstring(), migCfg, /*writeThrough=*/false);
        const bool saveSyncOk = ConfigStore::saveToPath(cfgFile.wstring(), migCfg, /*writeThrough=*/true);
        const bool rejectEmpty = !ConfigStore::saveToPath(L"", migCfg, false);

        // Verify eqMasterBypass per-scene persistence & legacy default=false
        const bool legacyDefaultFalse = !migCfg.blueScenes[static_cast<size_t>(SceneSlot::Music)].eqMasterBypass &&
                                        !migCfg.params.eqMasterBypass;
        migCfg.blueScenes[static_cast<size_t>(SceneSlot::Music)].eqMasterBypass = true;
        migCfg.blueScenes[static_cast<size_t>(SceneSlot::Movie)].eqMasterBypass = false;
        migCfg.activeBlueScene = SceneSlot::Music;
        ConfigStore::applySceneProfile(migCfg.params, migCfg.blueScenes[static_cast<size_t>(SceneSlot::Music)]);
        const bool saveMasterOk = ConfigStore::saveToPath(cfgFile.wstring(), migCfg, /*writeThrough=*/true);
        AppConfig reloadCfg{};
        const bool reloadMasterOk = ConfigStore::loadFromPath(cfgFile.wstring(), reloadCfg, /*persistMigration=*/false);
        const bool masterRoundTripOk = reloadMasterOk &&
                                       reloadCfg.blueScenes[static_cast<size_t>(SceneSlot::Music)].eqMasterBypass &&
                                       !reloadCfg.blueScenes[static_cast<size_t>(SceneSlot::Movie)].eqMasterBypass &&
                                       reloadCfg.params.eqMasterBypass;

        int strayTmpFiles = 0;
        for (const auto& entry : std::filesystem::directory_iterator(testDir, ec)) {
            const std::wstring fn = entry.path().filename().wstring();
            if (fn.ends_with(L".tmp")) ++strayTmpFiles;
        }
        std::filesystem::remove_all(testDir, ec);

        CHECK(loadOk && wroteV18 && noUserTrimWritten && saveFastOk && saveSyncOk && rejectEmpty &&
              legacyDefaultFalse && saveMasterOk && masterRoundTripOk && strayTmpFiles == 0 &&
              std::abs(migCfg.params.personalHearingStrength - 1.00f) < 0.005f &&
              std::abs(migCfg.params.hpCalUserPreampDb) < 0.005f &&
              std::abs(migCfg.params.userTrimDb) < 1e-6f,
              "Atomic ConfigStore migration persist + eqMasterBypass round-trip + userTrimDb scrub + 0 stray .tmp files passed (wroteV18=%d, noTrim=%d, masterRT=%d, tmp=%d)",
              wroteV18 ? 1 : 0, noUserTrimWritten ? 1 : 0, masterRoundTripOk ? 1 : 0, strayTmpFiles);
    }

    // 2. Headless IAudioTransport polymorphism & AudioControlWorker decoupling (ZERO ImGui/GUI deps!)
    {
        class MockAudioTransport final : public IAudioTransport {
        public:
            bool start(const std::wstring& virtId, const std::wstring& physId,
                       OutputTarget target) override {
                lastVirt = virtId;
                lastPhys = physId;
                lastTarget = target;
                running.store(true, std::memory_order_release);
                tel.state.store(static_cast<int>(BridgeState::Running), std::memory_order_release);
                return true;
            }
            void signalStop() noexcept override {
                signalStopCount.fetch_add(1, std::memory_order_relaxed);
            }
            void stop() override {
                running.store(false, std::memory_order_release);
                tel.state.store(static_cast<int>(BridgeState::Stopped), std::memory_order_release);
            }
            void requestReconnect() override { ++reconnects; }
            void pauseForUnplug() override { unplugged = true; }
            void setLatencyProfile(BridgeLatencyProfile p) override { profile.store(p, std::memory_order_release); }
            BridgeLatencyProfile latencyProfile() const noexcept override { return profile.load(std::memory_order_acquire); }
            void setExclusiveAllowed(bool allowed) override { exclusiveAllowed = allowed; }
            bool isRunning() const noexcept override { return running.load(std::memory_order_acquire); }
            const BridgeTelemetry& telemetry() const noexcept override { return tel; }

            std::wstring lastVirt;
            std::wstring lastPhys;
            OutputTarget lastTarget = OutputTarget::Headphones;
            std::atomic<bool> running{false};
            std::atomic<int> signalStopCount{0};
            std::atomic<BridgeLatencyProfile> profile{BridgeLatencyProfile::Standard};
            bool exclusiveAllowed = false;
            bool unplugged = false;
            int reconnects = 0;
            BridgeTelemetry tel{};
        };

        MockAudioTransport mock;
        SpatialMeters meters{};
        AudioControlWorker worker(mock, meters);

        worker.setLatencyProfile(BridgeLatencyProfile::LowLatency);
        worker.setExclusiveAllowed(true);

        const bool startOk = mock.start(L"virt-mock", L"phys-mock", OutputTarget::Headphones);
        const bool sawRunning = worker.isBridgeRunning();
        const bool sameTel = (&worker.telemetry() == &mock.telemetry());
        mock.stop();
        const bool sawStopped = !worker.isBridgeRunning();

        // Safe no-op lifecycle when never started (matches --smoke-test path, zero real HKCU/watchdog touches)
        uint64_t snapVer = 0;
        AudioControlSnapshot snap{};
        WorkerPrefSync pref{};
        std::deque<PendingWorkerOsd> osds;
        worker.requestSessionRefresh(true);
        worker.detachWakeCallback();
        const bool noSnap = !worker.pollSnapshot(snapVer, snap);
        const bool noPref = !worker.consumePreferenceSync(pref);
        worker.drainPendingOsds(osds);
        worker.stop();
        worker.stopForSystemShutdown(500); // fast bounded OS-shutdown path
        worker.stop(); // idempotent

        CHECK(startOk && sawRunning && sawStopped && sameTel &&
              worker.latencyProfile() == BridgeLatencyProfile::LowLatency &&
              mock.exclusiveAllowed && mock.signalStopCount.load() >= 3 &&
              !worker.wasDetachedOnShutdown() && noSnap && noPref && osds.empty(),
              "Headless IAudioTransport + AudioControlWorker control-plane forwarding & bounded shutdown passed");
    }
}

static void testShutdownRecoveryAndRegistryHardening() {
    std::printf("\n=== Shutdown Recovery & Registry Scrub Hardening Tests ===\n");

    const wchar_t* kTestRegBase = L"Software\\SpatialStage_Test_ShutdownScrub";
    RegDeleteTreeW(HKEY_CURRENT_USER, kTestRegBase);

    const std::wstring fakeVirtId = L"{0.0.0.00000000}.{fd30cd0e-06e3-4e80-beaa-004d711b91c2}";
    const std::wstring fakePhysId = L"{0.0.0.00000000}.{b319ea64-b4d0-4452-abbc-86bd04216da0}";
    const std::wstring fakeVirtSwd = AppRouter::formatSwdRenderId(fakeVirtId);
    const std::wstring fakePhysSwd = AppRouter::formatSwdRenderId(fakePhysId);

    auto createSubkey = [&](const wchar_t* sub, const std::wstring& defVal) -> HKEY {
        HKEY h = nullptr;
        const std::wstring path = std::wstring(kTestRegBase) + L"\\" + sub;
        if (RegCreateKeyExW(HKEY_CURRENT_USER, path.c_str(), 0, nullptr, 0,
                            KEY_READ | KEY_WRITE, nullptr, &h, nullptr) != ERROR_SUCCESS) {
            return nullptr;
        }
        RegSetValueExW(h, nullptr, 0, REG_SZ,
                       reinterpret_cast<const BYTE*>(defVal.c_str()),
                       static_cast<DWORD>((defVal.size() + 1) * sizeof(wchar_t)));
        return h;
    };

    auto regValueExists = [&](const wchar_t* sub, const wchar_t* valName) -> bool {
        HKEY h = nullptr;
        const std::wstring path = std::wstring(kTestRegBase) + L"\\" + sub;
        if (RegOpenKeyExW(HKEY_CURRENT_USER, path.c_str(), 0, KEY_READ, &h) != ERROR_SUCCESS) return false;
        const LSTATUS st = RegQueryValueExW(h, valName, nullptr, nullptr, nullptr, nullptr);
        RegCloseKey(h);
        return st == ERROR_SUCCESS;
    };

    // Subkey 1: Spotify Desktop with >1500-byte REG_SZ (tests ERROR_MORE_DATA!), REG_MULTI_SZ, and physical comms!
    if (HKEY hSpot = createSubkey(L"spotify_sub", L"\\Device\\HarddiskVolume3\\Users\\test\\Spotify.exe")) {
        const std::wstring hugeVal = std::wstring(900, L'x') + fakeVirtSwd; // > 1800 bytes > old 1024-byte buffer!
        RegSetValueExW(hSpot, L"000_000", 0, REG_SZ,
                       reinterpret_cast<const BYTE*>(hugeVal.c_str()),
                       static_cast<DWORD>((hugeVal.size() + 1) * sizeof(wchar_t)));
        const DWORD ts = 12345;
        RegSetValueExW(hSpot, L"000_000_p", 0, REG_DWORD, reinterpret_cast<const BYTE*>(&ts), sizeof(ts));

        std::wstring multi = L"first_entry";
        multi.push_back(L'\0');
        multi += fakeVirtSwd;
        multi.push_back(L'\0');
        multi.push_back(L'\0');
        RegSetValueExW(hSpot, L"001_000", 0, REG_MULTI_SZ,
                       reinterpret_cast<const BYTE*>(multi.data()),
                       static_cast<DWORD>(multi.size() * sizeof(wchar_t)));
        RegSetValueExW(hSpot, L"001_000_p", 0, REG_DWORD, reinterpret_cast<const BYTE*>(&ts), sizeof(ts));

        // Physical headset comms route MUST survive untouched!
        RegSetValueExW(hSpot, L"002_000", 0, REG_SZ,
                       reinterpret_cast<const BYTE*>(fakePhysSwd.c_str()),
                       static_cast<DWORD>((fakePhysSwd.size() + 1) * sizeof(wchar_t)));
        RegCloseKey(hSpot);
    }

    // Subkey 2: Store/Game Pass codename AUMID where exe name differs from package name + REG_BINARY UTF-16LE!
    if (HKEY hStore = createSubkey(L"store_game_sub", L"Microsoft.Chelan_8wekyb3d8bbwe!App")) {
        RegSetValueExW(hStore, L"000_000", 0, REG_BINARY,
                       reinterpret_cast<const BYTE*>(fakeVirtSwd.c_str()),
                       static_cast<DWORD>((fakeVirtSwd.size() + 1) * sizeof(wchar_t)));
        const DWORD ts = 67890;
        RegSetValueExW(hStore, L"000_000_p", 0, REG_DWORD, reinterpret_cast<const BYTE*>(&ts), sizeof(ts));
        RegCloseKey(hStore);
    }

    // Subkey 3: Unrelated UWP app ending in !App (must NOT be hit by short stem "app.exe"!)
    if (HKEY hOther = createSubkey(L"uwp_other_sub", L"Contoso.MusicPlayer_8wekyb3d8bbwe!App")) {
        RegSetValueExW(hOther, L"000_000", 0, REG_SZ,
                       reinterpret_cast<const BYTE*>(fakeVirtSwd.c_str()),
                       static_cast<DWORD>((fakeVirtSwd.size() + 1) * sizeof(wchar_t)));
        RegCloseKey(hOther);
    }

    // 1. Short stem "app.exe" MUST NOT false-match "!App" UWP keys!
    const int shortFalseHits = AppRouter::scrubRegistryRoutesForExe(L"app.exe", { fakeVirtId }, L"", kTestRegBase);
    CHECK(shortFalseHits == 0 && regValueExists(L"uwp_other_sub", L"000_000"),
          "Short exe stem 'app.exe' does not false-match UWP '!App' keys (hits=%d)", shortFalseHits);

    // 2. Spotify scrub handles ERROR_MORE_DATA (>1800B) + REG_MULTI_SZ while preserving (Default) & physical 002_000!
    const int spotRemoved = AppRouter::scrubRegistryRoutesForExe(L"Spotify.exe", { fakeVirtId }, L"", kTestRegBase);
    CHECK(spotRemoved == 2 &&
          !regValueExists(L"spotify_sub", L"000_000") &&
          !regValueExists(L"spotify_sub", L"000_000_p") &&
          !regValueExists(L"spotify_sub", L"001_000") &&
          !regValueExists(L"spotify_sub", L"001_000_p") &&
          regValueExists(L"spotify_sub", L"002_000") &&
          regValueExists(L"spotify_sub", nullptr),
          "Spotify scrub handled >1800B ERROR_MORE_DATA + REG_MULTI_SZ while keeping (Default) & physical 002_000 (removed=%d)",
          spotRemoved);

    // 3. Exact AUMID appIdentity matches codename Store app & scrubs UTF-16LE REG_BINARY!
    const int storeRemoved = AppRouter::scrubRegistryRoutesForExe(
        L"MCC-Win64-Shipping.exe", { fakeVirtId }, L"Microsoft.Chelan_8wekyb3d8bbwe!App", kTestRegBase);
    CHECK(storeRemoved == 1 &&
          !regValueExists(L"store_game_sub", L"000_000") &&
          !regValueExists(L"store_game_sub", L"000_000_p") &&
          regValueExists(L"store_game_sub", nullptr),
          "Exact AUMID appIdentity scrubbed REG_BINARY UTF-16LE virtual route cleanly (removed=%d)", storeRemoved);

    // 4. recoverOrphanedRegistryRoutes sweeps remaining virtual route while preserving (Default)!
    std::vector<std::wstring> matchedExes;
    const int orphanRemoved = AppRouter::recoverOrphanedRegistryRoutes({ fakeVirtId }, &matchedExes, kTestRegBase);
    CHECK(orphanRemoved == 1 &&
          !regValueExists(L"uwp_other_sub", L"000_000") &&
          regValueExists(L"uwp_other_sub", nullptr),
          "recoverOrphanedRegistryRoutes scrubbed remaining virtual route & preserved (Default) (removed=%d)",
          orphanRemoved);

    RegDeleteTreeW(HKEY_CURRENT_USER, kTestRegBase);
}

static void testConfigStoreV17AutoLoudnessAndMigration() {
    std::printf("\n=== Test: ConfigStore v17 Auto-Loudness Migration, Invariants & Round-Trip ===\n");
    const std::filesystem::path tmpDir = std::filesystem::temp_directory_path();
    const std::wstring iniPath = (tmpDir / L"spatialstage_test_v17_autoloud.ini").wstring();
    std::error_code ec;
    std::filesystem::remove(iniPath, ec);

    // 1. Legacy v16 config with manual Preamp in scene & userEqSlot 0 -> v17 preserves savedManualPreampDb & slot manual mode!
    {
        std::ofstream f(std::filesystem::path(iniPath), std::ios::trunc);
        f << "dspTuningVersion=16\n";
        f << "activeBlueScene=0\n";
        f << "b0_flavorEqEnabled=1\n";
        f << "b0_flavorUserPreampDb=-2.5\n";
        f << "b0_flavorPeqCount=1\n";
        f << "b0_flavorBand0=1,0,1000,3.0,1.41\n";
        f << "userEq0_name=MySlot\n";
        f << "userEq0_hasData=1\n";
        f << "userEq0_preamp=-1.8\n";
        f << "userEq0_count=1\n";
        f << "userEq0_band0=1,0,500,2.5,1.0\n";
        f << "userEq1_name=FlatSlot\n";
        f << "userEq1_hasData=1\n";
        f << "userEq1_preamp=0.0\n";
        f << "userEq1_count=1\n";
        f << "userEq1_band0=1,0,1000,2.0,1.0\n";
    }
    AppConfig loaded{};
    const bool okMig = ConfigStore::loadFromPath(iniPath, loaded, /*persistMigration=*/true);
    const auto& b0 = loaded.blueScenes[0];
    CHECK(okMig &&
          b0.eqAutoLoudnessEnabled &&
          std::abs(b0.flavorUserPreampDb) < 1e-4f &&
          std::abs(b0.savedManualPreampDb - (-2.5f)) < 1e-3f &&
          loaded.params.eqAutoLoudnessEnabled &&
          std::abs(loaded.params.flavorUserPreampDb) < 1e-4f &&
          !loaded.userEqSlots[0].eqAutoLoudnessEnabled &&
          std::abs(loaded.userEqSlots[0].userPreampDb - (-1.8f)) < 1e-3f &&
          loaded.userEqSlots[1].eqAutoLoudnessEnabled &&
          std::abs(loaded.userEqSlots[1].userPreampDb) < 1e-4f,
          "v16->v17 migration preserves savedManualPreampDb (-2.5), enforces autoLoud=>0 preamp, preserves slot0 (-1.8)");

    // 2. Round-trip v17 save/load with manual mode on b0 and auto-loudness + savedManualPreampDb on b1
    loaded.blueScenes[0].eqAutoLoudnessEnabled = false;
    loaded.blueScenes[0].flavorUserPreampDb = -3.5f;
    loaded.blueScenes[0].savedManualPreampDb = -3.5f;
    loaded.blueScenes[1].eqAutoLoudnessEnabled = true;
    loaded.blueScenes[1].flavorUserPreampDb = 0.0f;
    loaded.blueScenes[1].savedManualPreampDb = +2.0f;
    ConfigStore::applySceneProfile(loaded.params, loaded.blueScenes[0]);
    CHECK(ConfigStore::saveToPath(iniPath, loaded, false), "v17 saveToPath succeeded");

    AppConfig rt{};
    CHECK(ConfigStore::loadFromPath(iniPath, rt, false), "v17 loadFromPath succeeded");
    CHECK(!rt.blueScenes[0].eqAutoLoudnessEnabled &&
          std::abs(rt.blueScenes[0].flavorUserPreampDb - (-3.5f)) < 1e-3f &&
          std::abs(rt.blueScenes[0].savedManualPreampDb - (-3.5f)) < 1e-3f &&
          rt.blueScenes[1].eqAutoLoudnessEnabled &&
          std::abs(rt.blueScenes[1].flavorUserPreampDb) < 1e-4f &&
          std::abs(rt.blueScenes[1].savedManualPreampDb - (+2.0f)) < 1e-3f &&
          !rt.userEqSlots[0].eqAutoLoudnessEnabled &&
          std::abs(rt.userEqSlots[0].userPreampDb - (-1.8f)) < 1e-3f,
          "v17 round-trip preserves eqAutoLoudnessEnabled, flavorUserPreampDb, savedManualPreampDb & userEqSlots");

    // 3. isSceneAtDefault detects eqAutoLoudnessEnabled=false & non-zero flavorUserPreampDb
    SceneProfile defMusic = ConfigStore::defaultSceneProfile(false, SceneSlot::Music);
    CHECK(ConfigStore::isSceneAtDefault(false, SceneSlot::Music, defMusic), "Default Music scene is at default");
    SceneProfile modAuto = defMusic;
    modAuto.eqAutoLoudnessEnabled = false;
    CHECK(!ConfigStore::isSceneAtDefault(false, SceneSlot::Music, modAuto),
          "isSceneAtDefault returns false when eqAutoLoudnessEnabled=false");
    SceneProfile modPre = defMusic;
    modPre.flavorUserPreampDb = -1.5f;
    CHECK(!ConfigStore::isSceneAtDefault(false, SceneSlot::Music, modPre),
          "isSceneAtDefault returns false when flavorUserPreampDb!=0");

    std::filesystem::remove(iniPath, ec);
}

static void testStep1ConfigMigrationSaveOrderRegression() {
    std::printf("\n=== Test: Step 1 ConfigStore Migration Save Order (Persists Mirrored hp0..hp4 & Clean Empty HP) ===\n");
    const std::filesystem::path tmpDir = std::filesystem::temp_directory_path();
    const std::wstring iniPath = (tmpDir / L"spatialstage_test_step1_mig_order.ini").wstring();
    std::error_code ec;
    std::filesystem::remove(iniPath, ec);

    // Legacy v11 config with a real headphone bound at top-level, NO hp0..hp4 blocks yet, and out-of-range distance
    {
        std::ofstream f(std::filesystem::path(iniPath), std::ios::trunc);
        f << "dspTuningVersion=11\n";
        f << "activeBlueScene=0\n";
        f << "hpCalEqEnabled=1\n";
        f << "hpCalSelectedKey=oratory1990/Sennheiser HD 650\n";
        f << "hpCalDisplayName=Sennheiser HD 650\n";
        f << "hpCalOptStrength=0.65\n";
        f << "hpCalBaseCount=1\n";
        f << "hpCalBaseBand0=1,0,100,4.0,1.41\n";
        f << "hpCalPeqCount=1\n";
        f << "hpCalBand0=1,0,100,2.6,1.41\n";
    }

    AppConfig mig{};
    CHECK(ConfigStore::loadFromPath(iniPath, mig, /*persistMigration=*/true), "v11 migration load+persist succeeded");

    // Re-read the persisted INI text directly and verify hp0..hp4 were persisted AFTER mirrorLiveHeadphoneToAllScenes!
    std::string iniText;
    {
        std::ifstream f(std::filesystem::path(iniPath), std::ios::binary);
        iniText.assign((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    }
    const bool hasHp0Key = (iniText.find("hp0_selectedKey=oratory1990/Sennheiser HD 650") != std::string::npos);
    const bool hasHp4Key = (iniText.find("hp4_selectedKey=oratory1990/Sennheiser HD 650") != std::string::npos);

    AppConfig reloaded{};
    CHECK(ConfigStore::loadFromPath(iniPath, reloaded, false), "Migrated INI re-read succeeded");
    CHECK(hasHp0Key && hasHp4Key &&
          reloaded.sceneHeadphones[0].selectedKey == "oratory1990/Sennheiser HD 650" &&
          reloaded.sceneHeadphones[4].selectedKey == "oratory1990/Sennheiser HD 650" &&
          std::abs(reloaded.sceneHeadphones[0].optStrength - 1.00f) < 1e-3f &&
          reloaded.params.hpCalEqEnabled,
          "Migration saveToPath persists mirrored hp0..hp4 & upgraded 1.00 strength cleanly (hp0=%d hp4=%d)",
          hasHp0Key ? 1 : 0, hasHp4Key ? 1 : 0);

    std::filesystem::remove(iniPath, ec);
}

static void testStep2MultiSampleRateBridgeAndConfig() {
    std::printf("\n=== Test: Step 2C Multi-Sample-Rate Bridge Math, Resampler Soak & Config Persistence ===\n");
    // 1. Sample rate sanitizer
    CHECK(sanitizeBridgeSampleRate(44100) == 44100 &&
          sanitizeBridgeSampleRate(48000) == 48000 &&
          sanitizeBridgeSampleRate(88200) == 88200 &&
          sanitizeBridgeSampleRate(96000) == 96000 &&
          sanitizeBridgeSampleRate(176400) == 176400 &&
          sanitizeBridgeSampleRate(192000) == 192000 &&
          sanitizeBridgeSampleRate(0) == 48000 &&
          sanitizeBridgeSampleRate(22050) == 48000 &&
          sanitizeBridgeSampleRate(384000) == 48000,
          "sanitizeBridgeSampleRate accepts {44.1,48,88.2,96,176.4,192} kHz and clamps unsupported SRs to 48 kHz");

    // 2. Exact integer identity at 48 kHz + proportional scaling across 44.1 / 96 / 192 kHz
    const auto wp48  = computeWatermarkPlan(BridgeLatencyProfile::LowLatency, 480, 144, 256, true, 48000);
    const auto wp48d = computeWatermarkPlan(BridgeLatencyProfile::LowLatency, 480, 144, 256, true);
    const auto wp96  = computeWatermarkPlan(BridgeLatencyProfile::LowLatency, 960, 288, 256, true, 96000);
    const auto wp192 = computeWatermarkPlan(BridgeLatencyProfile::LowLatency, 1920, 576, 256, true, 192000);
    const auto wp44  = computeWatermarkPlan(BridgeLatencyProfile::LowLatency, 441, 132, 256, true, 44100);
    const auto std48 = computeWatermarkPlan(BridgeLatencyProfile::Standard, 480, 480, 256, false, 48000);
    const auto std96 = computeWatermarkPlan(BridgeLatencyProfile::Standard, 960, 960, 256, false, 96000);
    CHECK(wp48.baseTargetFrames == wp48d.baseTargetFrames &&
          wp48.minFloorFrames == wp48d.minFloorFrames &&
          wp48.standardTargetFrames == wp48d.standardTargetFrames &&
          std48.baseTargetFrames == 1072 && std48.minFloorFrames == 640 &&
          std96.baseTargetFrames >= 2000 && std96.minFloorFrames == 1280 &&
          wp96.baseTargetFrames > wp48.baseTargetFrames &&
          wp192.baseTargetFrames > wp96.baseTargetFrames &&
          std::abs(wp44.baseTargetFrames * 1000.0 / 44100.0 - wp48.baseTargetFrames * 1000.0 / 48000.0) < 1.5,
          "WatermarkPlan: 48k exact (%d/%d), 96k (%d), 192k (%d), 44.1k (%d), std48=%d std96=%d",
          wp48.baseTargetFrames, wp48.minFloorFrames, wp96.baseTargetFrames, wp192.baseTargetFrames,
          wp44.baseTargetFrames, std48.baseTargetFrames, std96.baseTargetFrames);

    // 3. DominantPacketTracker, DeferredAutoBackoff & SharedRenderTargetPad @ 96 kHz
    DominantPacketTracker pkt96;
    pkt96.reset(960, 96000);
    for (int i = 0; i < 10; ++i) pkt96.push(960);
    const int pad96 = computeSharedRenderTargetPad(BridgeLatencyProfile::LowLatency, 672, 1476, true, 96000);
    DeferredAutoBackoff bo96;
    bo96.reset(96000);
    bo96.onLockedTick(0.8);
    bo96.onLockedTick(0.8);
    bo96.onUnderrun(5000000, 4995000, 0);
    const int bump96 = bo96.evaluate(5005000, 5004000, 0, false, 10.0, 900, 2200);
    const auto lb96 = computeLatencyBreakdown(96000, 960, 256, 288, 576, true, 960, 960, true);
    CHECK(pkt96.dominant() == 960 && pad96 == 672 + 128 && bump96 == 128 &&
          std::abs(lb96.dspAlgoMs - 10.0f) < 0.05f &&
          std::abs(lb96.renderBufferMs - 4.5f) < 0.05f &&
          std::abs(lb96.captureLoopbackMs - 5.25f) < 0.05f,
          "96 kHz tracker=%d pad=%d backoff=+%d lat(cap=%.2f ren=%.2f algo=%.1f ms)",
          pkt96.dominant(), pad96, bump96, lb96.captureLoopbackMs, lb96.renderBufferMs, lb96.dspAlgoMs);

    // 4. KaiserDriftResampler multi-SR soak at 44.1 kHz, 96 kHz, 192 kHz (+150 ppm skew + 10 ms packets)
    for (int sr : { 44100, 96000, 192000 }) {
        const int ringCap = (sr > 128000) ? 65536 : ((sr > 64000) ? 32768 : 16384);
        const int pktFrames = static_cast<int>(std::lround(sr * 0.010)); // 10 ms loopback packet
        const int targetFill = scaleFramesFrom48k(768, sr);
        MultiChannelSpscRing ring;
        ring.prepare(ringCap, 2);
        KaiserDriftResampler resamp;
        resamp.prepare(sr, 2, targetFill);
        DriftTelemetry tel{};

        constexpr double ppmSkew = +150.0;
        const double inputRateFactor = 1.0 + ppmSkew * 1e-6;
        double prodAccum = 0.0;
        uint64_t prodSample = 0;
        std::vector<float> burst(static_cast<size_t>(pktFrames * 2), 0.0f);
        std::vector<float> outL(256), outR(256);
        float* outPtrs[2] = { outL.data(), outR.data() };

        const int totalBlocks = static_cast<int>(std::lround(38.0 * sr / 256.0));
        const int settledStart = static_cast<int>(std::lround(28.0 * sr / 256.0));
        bool anyNan = false;
        double ppmSum = 0.0;
        int ppmCnt = 0;
        for (int b = 0; b < totalBlocks; ++b) {
            prodAccum += 256.0 * inputRateFactor;
            while (prodAccum >= static_cast<double>(pktFrames)) {
                for (int i = 0; i < pktFrames; ++i) {
                    const float s = 0.5f * static_cast<float>(
                        std::sin(6.283185307179586 * 1000.0 * static_cast<double>(prodSample) / sr));
                    burst[static_cast<size_t>(2 * i)] = s;
                    burst[static_cast<size_t>(2 * i + 1)] = -s;
                    ++prodSample;
                }
                ring.pushInterleaved(burst.data(), pktFrames, 2);
                prodAccum -= static_cast<double>(pktFrames);
            }
            resamp.pullPlanar(ring, outPtrs, 256, &tel);
            for (int i = 0; i < 256; ++i) {
                if (!std::isfinite(outL[static_cast<size_t>(i)]) || !std::isfinite(outR[static_cast<size_t>(i)])) {
                    anyNan = true;
                }
            }
            if (b >= settledStart) {
                ppmSum += resamp.currentPpm();
                ++ppmCnt;
            }
        }
        const double avgPpm = ppmSum / std::max(ppmCnt, 1);
        const double ppmErr = std::abs(avgPpm - ppmSkew);
        CHECK(!anyNan && resamp.state() == DriftFsmState::Locked && ppmErr < 15.0 &&
              tel.underruns.load() == 0 && tel.overruns.load() == 0,
              "KaiserDriftResampler @ %d Hz (+150 ppm): locked=%d avgPpm=%+.1f (err=%.1f <15) ur=%llu or=%llu nan=%d",
              sr, resamp.state() == DriftFsmState::Locked ? 1 : 0, avgPpm, ppmErr,
              static_cast<unsigned long long>(tel.underruns.load()),
              static_cast<unsigned long long>(tel.overruns.load()), anyNan ? 1 : 0);
    }

    // 5. ConfigStore lastPhysicalSampleRate round-trip & invalid SR sanitization
    const std::filesystem::path tmpDir = std::filesystem::temp_directory_path();
    const std::wstring iniPath = (tmpDir / L"spatialstage_test_step2_sr.ini").wstring();
    std::error_code ec;
    std::filesystem::remove(iniPath, ec);
    {
        AppConfig cfg{};
        ConfigStore::initDefaultScenes(cfg);
        cfg.lastPhysicalSampleRate = 96000;
        CHECK(ConfigStore::saveToPath(iniPath, cfg, false), "ConfigStore save lastPhysicalSampleRate=96000");
        AppConfig rt{};
        CHECK(ConfigStore::loadFromPath(iniPath, rt, false) && rt.lastPhysicalSampleRate == 96000,
              "ConfigStore round-trip lastPhysicalSampleRate=%d (expected 96000)", rt.lastPhysicalSampleRate);
    }
    {
        std::ofstream f(std::filesystem::path(iniPath), std::ios::trunc);
        f << "dspTuningVersion=17\nlastPhysicalSampleRate=32000\n";
    }
    {
        AppConfig bad{};
        CHECK(ConfigStore::loadFromPath(iniPath, bad, false) && bad.lastPhysicalSampleRate == 48000,
              "ConfigStore sanitizes unsupported lastPhysicalSampleRate=32000 -> %d", bad.lastPhysicalSampleRate);
    }
    std::filesystem::remove(iniPath, ec);
}
#endif

static void testSharedFallbackRenderCapAndGuard() {
    std::printf("\n=== Item 3: Non-Low-Period Shared Render Cap & Self-Healing Guard (All 6 SRs + Red-Team Soak) ===\n");

    // 1. All 6 standard SRs: typical 10 ms / ~22 ms Shared HDA buffer -> exact -9.0 ms (RAW) / -7.0 ms (non-RAW) win & 0 jitter bumps
    {
        constexpr int kSrs[6] = { 44100, 48000, 88200, 96000, 176400, 192000 };
        bool allOk = true;
        for (int sr : kSrs) {
            const int renP = scaleFramesFrom48k(480, sr);
            const int buf  = scaleFramesFrom48k(1056, sr);
            const int padStd = computeSharedRenderTargetPad(BridgeLatencyProfile::Standard, renP, buf, false, sr, false, true);
            const int padRaw = computeSharedRenderTargetPad(BridgeLatencyProfile::LowLatency, renP, buf, false, sr, false, true);
            const int padApo = computeSharedRenderTargetPad(BridgeLatencyProfile::LowLatency, renP, buf, false, sr, false, false);
            const int padSrc = computeSharedRenderTargetPad(BridgeLatencyProfile::LowLatency, renP, buf, false, sr, true, true);

            const LatencyBreakdown lbUncap = computeLatencyBreakdown(sr, 600, 256, renP, buf, false, 200, renP, true);
            const LatencyBreakdown lbRaw   = computeLatencyBreakdown(sr, 600, 256, renP, padRaw, false, 200, renP, true);
            const LatencyBreakdown lbApo   = computeLatencyBreakdown(sr, 600, 256, renP, padApo, false, 200, renP, true);
            const float rawSavedMs = lbUncap.renderBufferMs - lbRaw.renderBufferMs;
            const float apoSavedMs = lbUncap.renderBufferMs - lbApo.renderBufferMs;

            SharedRenderPadGuard g;
            g.prepare(BridgeLatencyProfile::LowLatency, renP, buf, false, sr, false, true);
            g.onPrefill(g.targetPad());
            bool steadyClean = (g.targetPad() == padRaw);
            const int jitter = std::max(1, scaleFramesFrom48k(16, sr));
            for (int cb = 0; cb < 1000; ++cb) {
                const int d = renP + ((cb % 2 == 0) ? jitter : -jitter);
                const int pad = std::max(1, g.targetPad() - d);
                const auto pl = g.onCallback(pad);
                if (pl.targetChanged || pl.leadingSilenceFrames != 0 || pl.framesToWrite != d) {
                    steadyClean = false;
                    break;
                }
            }
            if (!(padStd == buf && padSrc == buf &&
                  std::abs(rawSavedMs - 9.0f) < 0.15f &&
                  std::abs(apoSavedMs - 7.0f) < 0.15f &&
                  steadyClean)) {
                allOk = false;
                std::printf("  [DIAG] SR=%d rawSaved=%.2f apoSaved=%.2f steady=%d\n", sr, rawSavedMs, apoSavedMs, steadyClean ? 1 : 0);
            }
        }
        CHECK(allOk, "All 6 SRs (44.1..192 kHz): exact -9.0 ms RAW / -7.0 ms non-RAW cap, SRC/Standard refuse, 1000-cb +-16f jitter clean");
    }

    // 2. Hostile Bluetooth / Offload / Huge-Buffer / High-Period / Overflow rejection
    {
        const int btHuge = computeSharedRenderTargetPad(BridgeLatencyProfile::LowLatency, 480, 4800, false, 48000, false, true);
        const int bt43ms = computeSharedRenderTargetPad(BridgeLatencyProfile::LowLatency, 480, 2400, false, 48000, false, true);
        const int bt20ms = computeSharedRenderTargetPad(BridgeLatencyProfile::LowLatency, 960, 2112, false, 48000, false, true);
        const int hdmi30 = computeSharedRenderTargetPad(BridgeLatencyProfile::LowLatency, 480, 1440, false, 48000, false, false);
        const int tight15 = computeSharedRenderTargetPad(BridgeLatencyProfile::LowLatency, 480, 720, false, 48000, false, true);
        const int maxInt = computeSharedRenderTargetPad(BridgeLatencyProfile::LowLatency, 480, 2000000000, false, 48000, false, true);
        CHECK(btHuge == 4800 && bt43ms == 2400 && bt20ms == 2112 && hdmi30 == 720 && tight15 == 720 && maxInt == 2000000000,
              "Fallback safety gates: BT 4800/2400/20ms refused, 30ms HDMI capped 1440->%d (-15ms), tight 720 refused, int64 overflow safe",
              hdmi30);
    }

    // 3. Lying Bluetooth AAC burst (480/1440 draining 960/cb): 2-callback escape with leadingSilenceFrames (no stageCap blowup!)
    {
        SharedRenderPadGuard g;
        g.prepare(BridgeLatencyProfile::LowLatency, 480, 1440, false, 48000, false, true);
        CHECK(g.targetPad() == 624, "Initial 480/1440 RAW cap = %d (expected 624)", g.targetPad());
        g.onPrefill(624);

        const auto cb1 = g.onCallback(0); // cb #1 underrun: jumps 624 -> 768, pulls only 480 live audio + 288 leading silence
        const auto cb2 = g.onCallback(0); // cb #2 underrun: instant 2-strike escape straight to 1440!
        const auto cb3 = g.onCallback(1440 - 960); // steady at full 1440 buffer (padding=480)
        CHECK(cb1.targetChanged && cb1.currentTargetPad == 768 && cb1.audioFrames == 480 &&
              cb1.leadingSilenceFrames == 288 && cb1.fadeInFrames == 32 && cb1.vetoRingAutoBackoff &&
              cb2.targetChanged && cb2.escapedToFull && cb2.currentTargetPad == 1440 &&
              cb2.framesToWrite == 1440 && cb2.audioFrames == 480 && cb2.leadingSilenceFrames == 960 &&
              !cb3.targetChanged && cb3.framesToWrite == 960 && cb3.leadingSilenceFrames == 0,
              "2-cb startup escape (480/1440): cb1(pad=%d aud=%d sil=%d) -> cb2(pad=%d esc=%d aud=%d sil=%d) -> cb3(w=%d)",
              cb1.currentTargetPad, cb1.audioFrames, cb1.leadingSilenceFrames,
              cb2.currentTargetPad, cb2.escapedToFull ? 1 : 0, cb2.audioFrames, cb2.leadingSilenceFrames, cb3.framesToWrite);
    }

    // 4. Proactive oversized-drain smooth slew (pad > 0, no silence injected, ring-surplus gated!)
    {
        SharedRenderPadGuard g;
        g.prepare(BridgeLatencyProfile::LowLatency, 480, 1056, false, 48000, false, true);
        g.onPrefill(624);

        // Drain 560 frames (pad=64 > 0): desired = 560 + 144 = 704 -> slews +32/cb when ring has surplus, holds when tight!
        const auto held = g.onCallback(64, 560, 300); // ring tight -> holds at 624 without starving ring!
        const auto step1 = g.onCallback(64, 2000, 300); // ring has surplus -> slews 624 -> 656
        const auto step2 = g.onCallback(656 - 480, 2000, 300); // continues slew 656 -> 688
        const auto step3 = g.onCallback(688 - 480, 2000, 300); // finishes slew 688 -> 704
        CHECK(!held.targetChanged && held.currentTargetPad == 624 && held.leadingSilenceFrames == 0 &&
              step1.targetChanged && step1.currentTargetPad == 656 && step1.leadingSilenceFrames == 0 &&
              step2.targetChanged && step2.currentTargetPad == 688 && step2.leadingSilenceFrames == 0 &&
              step3.targetChanged && step3.currentTargetPad == 704 && step3.leadingSilenceFrames == 0,
              "Proactive oversized-drain smooth slew: ring-gated hold=%d -> %d -> %d -> %d (0 silence injected)",
              held.currentTargetPad, step1.currentTargetPad, step2.currentTargetPad, step3.currentTargetPad);
    }

    // 5. Spurious zero-drain wakeups, failed prefill, timeout reset, and Standard immutability
    {
        SharedRenderPadGuard g;
        g.prepare(BridgeLatencyProfile::LowLatency, 480, 1056, false, 48000, false, true);
        // Failed prefill: cb #1 at padding=0 must NOT falsely bump!
        const auto noPre = g.onCallback(0);
        // Spurious zero-drain wakeups at full targetPad must return 0 without incrementing counters
        const auto spur = g.onCallback(624);
        // Timeout reset must clear stale expectedPostFill so next callback doesn't synthesize fake drain
        g.onTimeoutOrReset();
        const auto postTo = g.onCallback(40);
        CHECK(!noPre.targetChanged && noPre.currentTargetPad == 624 && noPre.leadingSilenceFrames == 144 &&
              spur.framesToWrite == 0 && !spur.targetChanged &&
              !postTo.targetChanged && postTo.currentTargetPad == 624,
              "Edge immunity: failed-prefill=%d, spurious-wake=%d, post-timeout=%d (0 false bumps)",
              noPre.currentTargetPad, spur.framesToWrite, postTo.currentTargetPad);

        SharedRenderPadGuard gStd;
        gStd.prepare(BridgeLatencyProfile::Standard, 480, 1056, false, 48000, false, true);
        gStd.onPrefill(1056);
        const auto s1 = gStd.onCallback(0);
        CHECK(s1.framesToWrite == 1056 && s1.audioFrames == 1056 && s1.leadingSilenceFrames == 0 && !s1.targetChanged,
              "Standard profile remains 100%% immutable on padding==0");
    }

    // 6. End-to-End Red-Team Soak: A/B twin proof that SharedRenderPadGuard escape (624 -> 1056) causes
    //    LITERALLY 0.0 ppm PI disturbance, 0 spscRing underruns, and 0 false AutoBackoff on tight capP=128!
    {
        constexpr int kSr = 48000, kCapP = 128, kRenP = 480, kBuf = 1056, kBlk = 256;
        const WatermarkPlan wp = computeWatermarkPlan(BridgeLatencyProfile::LowLatency, kCapP, kRenP, kBlk, true, kSr);

        auto runTwin = [&](bool injectEscape, uint64_t& outRingUr, int& outAutoBo, bool& outEscaped,
                           bool& outLocked, std::vector<double>& ppmTrace) {
            MultiChannelSpscRing ring;
            ring.prepare(8192, 2);
            KaiserDriftResampler resamp;
            resamp.prepare(kSr, 2, wp.baseTargetFrames, wp.minFloorFrames, wp.lockBiasFrames);
            DriftTelemetry tel{};
            DeferredAutoBackoff autoBo;
            autoBo.reset(kSr);

            SharedRenderPadGuard padGuard;
            padGuard.prepare(BridgeLatencyProfile::LowLatency, kRenP, kBuf, false, kSr, false, true);
            padGuard.onPrefill(padGuard.targetPad());

            std::vector<float> capBuf(static_cast<size_t>(kCapP * 2), 0.1f);
            int stageCount = 0;
            std::array<float, kBlk> outL{}, outR{};
            float* outPtrs[2] = { outL.data(), outR.data() };
            double capAcc = 0.0;
            int64_t nowUs = 1000000;
            outEscaped = false;
            ppmTrace.clear();

            for (int cb = 1; cb <= 600; ++cb) {
                capAcc += static_cast<double>(kRenP) * 1.00005;
                while (capAcc >= static_cast<double>(kCapP)) {
                    ring.pushInterleaved(capBuf.data(), kCapP, 2);
                    capAcc -= static_cast<double>(kCapP);
                }
                nowUs += 10000;

                const bool forceUnderrun = injectEscape && (cb == 301 || cb == 303 || cb == 305);
                const int simPad = forceUnderrun ? 0 : std::max(0, padGuard.targetPad() - kRenP);
                const auto pl = padGuard.onCallback(simPad, ring.availableRead() + stageCount,
                                                    kBlk + KaiserDriftResampler::kTaps + 32);
                if (pl.escapedToFull) outEscaped = true;

                bool underrunHit = false;
                int dspProcessed = 0;
                while (stageCount < pl.audioFrames) {
                    bool blkU = false;
                    resamp.pullPlanar(ring, outPtrs, kBlk, &tel, &blkU, nullptr);
                    if (blkU) underrunHit = true;
                    stageCount += kBlk;
                    dspProcessed += kBlk;
                }
                stageCount -= pl.audioFrames;

                if (underrunHit && !pl.vetoRingAutoBackoff) {
                    autoBo.onUnderrun(nowUs, nowUs - 2000, 0);
                } else if (!underrunHit && resamp.state() == DriftFsmState::Locked && dspProcessed > 0) {
                    autoBo.onLockedTick(static_cast<double>(dspProcessed) / static_cast<double>(kSr));
                }
                if (autoBo.hasPendingCheck()) {
                    autoBo.evaluate(nowUs, nowUs - 2000, 0, false, 2.67, wp.baseTargetFrames, wp.standardTargetFrames);
                }
                if (cb >= 300) ppmTrace.push_back(resamp.currentPpm());
            }
            outRingUr = tel.underruns.load();
            outAutoBo = autoBo.backoffFrames();
            outLocked = (resamp.state() == DriftFsmState::Locked);
        };

        uint64_t urBase = 0, urEsc = 0;
        int boBase = 0, boEsc = 0;
        bool escBase = false, escRun = false, lkBase = false, lkEsc = false;
        std::vector<double> traceBase, traceEsc;
        runTwin(false, urBase, boBase, escBase, lkBase, traceBase);
        runTwin(true, urEsc, boEsc, escRun, lkEsc, traceEsc);

        double maxTwinPpmDiff = 0.0;
        for (size_t i = 0; i < traceBase.size() && i < traceEsc.size(); ++i) {
            maxTwinPpmDiff = std::max(maxTwinPpmDiff, std::abs(traceEsc[i] - traceBase[i]));
        }
        CHECK(!escBase && escRun && urEsc == 0 && boEsc == 0 && lkEsc && maxTwinPpmDiff < 1e-9,
              "Escape-hatch A/B twin soak (capP=128, 624->1056): escaped=%d ringUR=%llu autoBo=%d locked=%d maxPiKick=%.3e ppm (==0)",
              escRun ? 1 : 0, static_cast<unsigned long long>(urEsc), boEsc, lkEsc ? 1 : 0, maxTwinPpmDiff);
    }
}

#ifndef SPATIAL_AUDIO_BRIDGE_STANDALONE_TEST
static void testSceneOsdCoordinatorAndWorkerZeroWakeup() {
    std::printf("\n=== SceneOsdCoordinator (7 Deterministic Cases) & AudioControlWorker Zero-Wakeup Shutdown ===\n");

    // Case 1: Stale pre-launch snapshot defers Native 7.1 OSD -> fresh GamePreset suppresses duplicate toast
    {
        SceneOsdCoordinator c;
        const auto ent = c.onEnterGreen(1000, /*snapVer=*/10, true, false, true, true, SceneSlot::Custom, L"");
        const auto pStale = c.pollPendingNativeGreenOsd(1050, /*snapVer=*/10, true, true, true, L"");
        const auto rec = c.onGreenTick(1120, /*snapVer=*/11, SceneSlot::Custom, SceneSlot::Game, L"cs2.exe");
        c.onGamePresetOsdShown(L"cs2.exe", 1120);
        const auto pPost = c.pollPendingNativeGreenOsd(1120, /*snapVer=*/11, true, true, true, L"cs2.exe");
        CHECK(ent.shouldRequestSessionRefresh && !pStale.shouldShowToast &&
              rec.shouldSwitchScene && rec.newGreenScene == SceneSlot::Game &&
              !pPost.shouldShowToast && !c.hasPendingNativeGreenOsd(),
              "Case 1: Stale snap defers OSD -> fresh GamePreset reclassifies & suppresses duplicate toast");
    }

    // Case 2: Stale Spotify session on Green enter -> fresh 7.1 game snapshot replaces stale exe & shows single toast
    {
        SceneOsdCoordinator c;
        const auto ent = c.onEnterGreen(2000, /*snapVer=*/20, true, false, true, true, SceneSlot::Music, L"spotify.exe");
        const auto pStale = c.pollPendingNativeGreenOsd(2050, /*snapVer=*/20, true, true, true, L"spotify.exe");
        const auto rec = c.onGreenTick(2100, /*snapVer=*/21, SceneSlot::Music, SceneSlot::Game, L"bigwalk.exe");
        const auto pFresh = c.pollPendingNativeGreenOsd(2100, /*snapVer=*/21, true, true, true, L"bigwalk.exe");
        const auto pRepeat = c.pollPendingNativeGreenOsd(2150, /*snapVer=*/21, true, true, true, L"bigwalk.exe");
        CHECK(ent.shouldSwitchScene && ent.newGreenScene == SceneSlot::Music &&
              !pStale.shouldShowToast && rec.shouldSwitchScene && rec.newGreenScene == SceneSlot::Game &&
              pFresh.shouldShowToast && !pRepeat.shouldShowToast && c.lastGreenPrimaryExe() == L"bigwalk.exe",
              "Case 2: Stale Spotify snap ignored until fresh snap -> single Green toast for bigwalk.exe");
    }

    // Case 3: 5.1 movie dedup on quick re-entry (<60s), then clean re-arm after 65s absence
    {
        SceneOsdCoordinator c;
        c.onEnterGreen(1000, 1, true, false, true, true, SceneSlot::Movie, L"mpv.exe");
        const auto p1 = c.pollPendingNativeGreenOsd(1050, 2, true, true, true, L"mpv.exe");
        c.onExitGreen(5000, L"mpv.exe");
        // Quick re-entry 10s later -> deduped!
        c.onEnterGreen(15000, 3, true, false, true, true, SceneSlot::Movie, L"mpv.exe");
        const auto p2 = c.pollPendingNativeGreenOsd(15050, 4, true, true, true, L"mpv.exe");
        c.onExitGreen(20000, L"mpv.exe");
        // Long absence (65s later) -> clears lastGreenOsdExe_ -> re-arms!
        c.onEnterGreen(85000, 5, true, false, true, true, SceneSlot::Movie, L"mpv.exe");
        const auto p3 = c.pollPendingNativeGreenOsd(85050, 6, true, true, true, L"mpv.exe");
        CHECK(p1.shouldShowToast && !p2.shouldShowToast && p3.shouldShowToast,
              "Case 3: 5.1 movie OSD fires once, dedups within 10s, re-arms after 65s absence");
    }

    // Case 4: Anonymous 5.1 stream waits for exact 450 ms deadline -> fires once -> 30s anon dedup
    {
        SceneOsdCoordinator c;
        c.onEnterGreen(1000, 10, true, false, true, true, SceneSlot::Custom, L"");
        const auto pEarly = c.pollPendingNativeGreenOsd(1449, 11, true, true, true, L"");
        const auto pDue   = c.pollPendingNativeGreenOsd(1450, 11, true, true, true, L"");
        c.onExitGreen(2000, L"");
        c.onEnterGreen(10000, 12, true, false, true, true, SceneSlot::Custom, L"");
        const auto pDedup = c.pollPendingNativeGreenOsd(10500, 13, true, true, true, L"");
        CHECK(!pEarly.shouldShowToast && pDue.shouldShowToast && !pDedup.shouldShowToast,
              "Case 4: Anonymous 5.1 stream holds until 450 ms deadline, fires once, dedups within 30s");
    }

    // Case 5: Brief 100 ms Green glitch cancels pending toast cleanly
    {
        SceneOsdCoordinator c;
        c.onEnterGreen(1000, 10, true, false, true, true, SceneSlot::Custom, L"");
        c.onExitGreen(1100, L"");
        const auto pAfter = c.pollPendingNativeGreenOsd(1600, 11, true, true, true, L"");
        CHECK(!c.hasPendingNativeGreenOsd() && !pAfter.shouldShowToast,
              "Case 5: Brief 100 ms Green glitch cancels pending toast cleanly");
    }

    // Case 6: Cross-plane Green -> Blue 4s exit-grace restores BOTH planes independently
    {
        SceneOsdCoordinator c;
        SceneSlot activeBlue = SceneSlot::Music;
        SceneSlot activeGreen = SceneSlot::Movie;
        c.setGreenModeDirect(true);
        c.saveSceneBeforeGameSwitch(true, activeGreen);
        activeGreen = SceneSlot::Game;
        // During 4s exit grace, audio drops to 2.0 (Blue plane!) -> GamePreset switches Blue to Game too
        c.setGreenModeDirect(false);
        c.saveSceneBeforeGameSwitch(false, activeBlue);
        activeBlue = SceneSlot::Game;
        // Game exits -> MUST restore BOTH activeBlue==Music AND activeGreen==Movie!
        c.restoreSavedGameScenes(activeBlue, activeGreen, SceneSlot::Custom);
        CHECK(activeBlue == SceneSlot::Music && activeGreen == SceneSlot::Movie,
              "Case 6: Cross-plane Green->Blue exit restores both Blue=%d(Music) & Green=%d(Movie)",
              static_cast<int>(activeBlue), static_cast<int>(activeGreen));
    }

    // Case 7: Cross-plane Blue -> Green -> Green exit restores BOTH planes without clobbering Blue
    {
        SceneOsdCoordinator c;
        SceneSlot activeBlue = SceneSlot::Music;
        SceneSlot activeGreen = SceneSlot::Custom;
        c.setGreenModeDirect(false);
        c.saveSceneBeforeGameSwitch(false, activeBlue);
        activeBlue = SceneSlot::Game;
        // Game later opens 7.1 stream (Green plane!)
        c.setGreenModeDirect(true);
        c.saveSceneBeforeGameSwitch(true, activeGreen);
        activeGreen = SceneSlot::Game;
        c.restoreSavedGameScenes(activeBlue, activeGreen, SceneSlot::Movie);
        CHECK(activeBlue == SceneSlot::Music && activeGreen == SceneSlot::Custom,
              "Case 7: Cross-plane Blue->Green exit restores both Blue=%d(Music) & Green=%d(Custom)",
              static_cast<int>(activeBlue), static_cast<int>(activeGreen));
    }

    // Case 8: PendingWorkerOsd carries greenAccent flag cleanly & manual Scene selection cancels pending Green OSD
    {
        PendingWorkerOsd oDefault{};
        PendingWorkerOsd oGreen{ L"原生 7.1 环绕", L"已自动接入", true, true };
        SceneOsdCoordinator c;
        c.onEnterGreen(1000, 10, true, false, true, true, SceneSlot::Custom, L"");
        c.onManualSceneSelected();
        const auto rec = c.onGreenTick(1050, 11, SceneSlot::Custom, SceneSlot::Game, L"cs2.exe");
        const auto pol = c.pollPendingNativeGreenOsd(1500, 11, true, true, true, L"cs2.exe");
        CHECK(!oDefault.greenAccent && oGreen.greenAccent &&
              !c.hasPendingNativeGreenOsd() && !rec.shouldSwitchScene && !pol.shouldShowToast,
              "Case 8: PendingWorkerOsd::greenAccent & manual Green scene override suppress auto-reclassify/OSD");
    }
}

static void testDeveloperModeConfigPersistenceAndIsolation() {
    std::printf("\n=== Test: Developer Prototype Lab ConfigStore Persistence, Migration & Scene Isolation ===\n");
    const std::filesystem::path tmpDir = std::filesystem::temp_directory_path();
    const std::wstring iniPath = (tmpDir / L"spatialstage_test_dev_mode.ini").wstring();
    const std::wstring legacyPath = (tmpDir / L"spatialstage_test_dev_legacy.ini").wstring();
    std::error_code ec;
    std::filesystem::remove(iniPath, ec);
    std::filesystem::remove(legacyPath, ec);

    AppConfig saved{};
    ConfigStore::initDefaultScenes(saved);
    ConfigStore::applySceneProfile(saved.params, saved.blueScenes[static_cast<size_t>(SceneSlot::Music)]);
    saved.developerModeEnabled    = true;
    saved.params.devProtoEnabled  = true;
    saved.params.devUseDirect14   = true;
    saved.params.devRoomTailMode  = 0;
    saved.params.devAngleEqLoud   = 2;
    saved.params.devAngleEqBright = 0;
    saved.params.devObrBright     = false;
    saved.params.devDirLiftDb     = 0.8f;
    saved.params.devGamma         = 0.15f;
    saved.params.devSoftGs        = false;
    saved.params.devAutoEqLoud    = false;

    // 1. Scene-default check MUST remain untouched by all 10 global developer flags (stretchCurve stays 0.50)!
    SceneProfile captured{};
    ConfigStore::captureSceneProfile(captured, saved.params);
    CHECK(ConfigStore::isSceneAtDefault(false, SceneSlot::Music, captured) &&
          std::abs(captured.stretchCurve - 0.50f) < 1e-4f,
          "Music scene stays at default (stretchCurve=0.50) even when devProtoEnabled=true & devGamma=0.15");

    // 2. Round-trip save & reload preserves all 10 canonical keys cleanly!
    const bool okSave = ConfigStore::saveToPath(iniPath, saved, false);
    AppConfig loaded{};
    const bool okLoad = ConfigStore::loadFromPath(iniPath, loaded, false);
    CHECK(okSave && okLoad &&
          loaded.developerModeEnabled &&
          loaded.params.devProtoEnabled &&
          loaded.params.devUseDirect14 &&
          loaded.params.devRoomTailMode == 0 &&
          loaded.params.devAngleEqLoud == 2 &&
          loaded.params.devAngleEqBright == 0 &&
          !loaded.params.devObrBright &&
          std::abs(loaded.params.devDirLiftDb - 0.8f) < 0.01f &&
          std::abs(loaded.params.devGamma - 0.15f) < 0.01f &&
          !loaded.params.devSoftGs &&
          !loaded.params.devAutoEqLoud,
          "ConfigStore 10-key round-trip persisted devProto=%d direct14=%d tail=%d eqL=%d eqB=%d lift=%.1f gamma=%.2f softGs=%d autoEq=%d",
          loaded.params.devProtoEnabled ? 1 : 0, loaded.params.devUseDirect14 ? 1 : 0,
          loaded.params.devRoomTailMode, loaded.params.devAngleEqLoud, loaded.params.devAngleEqBright,
          loaded.params.devDirLiftDb, loaded.params.devGamma,
          loaded.params.devSoftGs ? 1 : 0, loaded.params.devAutoEqLoud ? 1 : 0);

    // 3. Lossless fallback migration from legacy 2-flag INI (devDisableDirLift=1 -> OBR + 0 dB + SoftGS + 0 deg)!
    {
        std::ofstream lf(std::filesystem::path(legacyPath), std::ios::trunc);
        lf << "dspTuningVersion=17\n"
           << "developerMode=1\n"
           << "devDisableDirLift=1\n"
           << "devDirLiftEqLoud=0\n";
    }
    AppConfig mig{};
    const bool okMig = ConfigStore::loadFromPath(legacyPath, mig, false);
    CHECK(okMig && mig.developerModeEnabled &&
          mig.params.devProtoEnabled &&
          !mig.params.devUseDirect14 &&
          mig.params.devRoomTailMode == 2 &&
          mig.params.devAngleEqLoud == 0 &&
          mig.params.devAngleEqBright == 0 &&
          mig.params.devObrBright &&
          std::abs(mig.params.devHeightAmount) < 1e-4f &&
          std::abs(mig.params.devDirLiftDb) < 0.01f &&
          std::abs(mig.params.devGamma - 0.50f) < 0.01f &&
          mig.params.devSoftGs &&
          !mig.params.devAutoEqLoud,
          "Legacy 2-flag INI migrates cleanly to devProto=1 direct14=0 height=0 lift=0.0 softGs=1 autoEq=0");

    // 4. Smoke-test isolation keeps factory defaults (dev OFF, proto OFF, 0 deg, 0 dB, gamma=0.50, SoftGS ON, AngleEq 0/0)!
    ConfigStore::setSmokeTestMode(true);
    AppConfig smokeCfg{};
    ConfigStore::load(smokeCfg, false);
    ConfigStore::setSmokeTestMode(false);
    CHECK(!smokeCfg.developerModeEnabled &&
          !smokeCfg.params.devProtoEnabled &&
          smokeCfg.params.devUseDirect14 &&
          smokeCfg.params.devRoomTailMode == 2 &&
          smokeCfg.params.devAngleEqLoud == 0 &&
          smokeCfg.params.devAngleEqBright == 0 &&
          smokeCfg.params.devObrBright &&
          std::abs(smokeCfg.params.heightAmount) < 1e-4f &&
          std::abs(smokeCfg.params.devHeightAmount) < 1e-4f &&
          std::abs(smokeCfg.params.devDirLiftDb) < 0.01f &&
          std::abs(smokeCfg.params.devGamma - 0.50f) < 0.01f &&
          smokeCfg.params.devSoftGs &&
          smokeCfg.params.devAutoEqLoud &&
          smokeCfg.devBaseSlot.isExactFactoryBaseline() &&
          smokeCfg.devBaseSlot.softGs &&
          std::abs(smokeCfg.devBaseSlot.dirLiftDb) < 1e-4f &&
          std::abs(smokeCfg.devBaseSlot.heightAmount) < 1e-4f,
          "Smoke-test isolation keeps developerMode=0 devProto=0 and pure first-principles factory defaults");

    // 5. Independent Dual-Slot Tunable Baseline (OBR + AngleEq) + Prototype persistence & exact factory reset parity!
    {
        AppConfig dual{};
        ConfigStore::initDefaultScenes(dual);
        ConfigStore::applySceneProfile(dual.params, dual.blueScenes[static_cast<size_t>(SceneSlot::Music)]);
        dual.developerModeEnabled       = true;
        dual.devActiveIsProto           = false; // Staying on A-slot (Baseline OBR)!
        dual.devBaseSlot.obrBright      = false;
        dual.devBaseSlot.angleEqLoud    = 2;
        dual.devBaseSlot.angleEqBright  = 1;
        dual.devBaseSlot.heightAmount   = 0.25f;
        dual.devBaseSlot.dirLiftDb      = 1.2f;
        dual.devBaseSlot.gamma          = 0.35f;
        dual.devBaseSlot.softGs         = false;
        dual.devProtoSlot.useDirect14   = true;
        dual.devProtoSlot.angleEqLoud   = 1;
        dual.devProtoSlot.angleEqBright = 0;
        dual.devProtoSlot.dirLiftDb     = 0.0f;
        dual.devProtoSlot.obrBright     = true;
        ConfigStore::syncActiveDevSlotToParams(dual);
        CHECK(dual.params.devProtoEnabled && !dual.params.devUseDirect14 &&
              !dual.params.devObrBright &&
              dual.params.devAngleEqLoud == 2 && dual.params.devAngleEqBright == 1 &&
              std::abs(dual.params.devHeightAmount - 0.25f) < 1e-4f &&
              std::abs(dual.params.devDirLiftDb - 1.2f) < 0.01f &&
              std::abs(dual.params.devGamma - 0.35f) < 0.01f && !dual.params.devSoftGs,
              "Tuned A-slot Baseline OBR engages DSP override (incl. angleEqLoud/Bright) with useDirect14=0");

        const bool okSave2 = ConfigStore::saveToPath(iniPath, dual, false);
        AppConfig dualLoaded{};
        const bool okLoad2 = ConfigStore::loadFromPath(iniPath, dualLoaded, false);
        CHECK(okSave2 && okLoad2 && !dualLoaded.devActiveIsProto &&
              !dualLoaded.devBaseSlot.obrBright &&
              dualLoaded.devBaseSlot.angleEqLoud == 2 && dualLoaded.devBaseSlot.angleEqBright == 1 &&
              std::abs(dualLoaded.devBaseSlot.heightAmount - 0.25f) < 1e-4f &&
              std::abs(dualLoaded.devBaseSlot.dirLiftDb - 1.2f) < 0.01f &&
              std::abs(dualLoaded.devBaseSlot.gamma - 0.35f) < 0.01f && !dualLoaded.devBaseSlot.softGs &&
              dualLoaded.devProtoSlot.useDirect14 && dualLoaded.devProtoSlot.obrBright &&
              dualLoaded.devProtoSlot.angleEqLoud == 1 && dualLoaded.devProtoSlot.angleEqBright == 0 &&
              std::abs(dualLoaded.devProtoSlot.dirLiftDb) < 0.01f &&
              dualLoaded.params.devProtoEnabled && !dualLoaded.params.devUseDirect14 &&
              dualLoaded.params.devAngleEqLoud == 2 && dualLoaded.params.devAngleEqBright == 1,
              "Dual-slot INI round-trip preserves tuned Baseline OBR (incl. angleEq) and Prototype independently");

        // Single-knob A-slot angleEq gating: ONLY enabling angleEqLoud or angleEqBright MUST engage devProtoEnabled!
        dualLoaded.devBaseSlot = DevLabSlotConfig::factoryBaseline();
        dualLoaded.devBaseSlot.angleEqLoud = 1;
        ConfigStore::syncActiveDevSlotToParams(dualLoaded);
        const bool eqLGateOk = !dualLoaded.devBaseSlot.isExactFactoryBaseline() &&
                               dualLoaded.params.devProtoEnabled && !dualLoaded.params.devUseDirect14 &&
                               dualLoaded.params.devAngleEqLoud == 1 && dualLoaded.params.devAngleEqBright == 0;
        dualLoaded.devBaseSlot = DevLabSlotConfig::factoryBaseline();
        dualLoaded.devBaseSlot.angleEqBright = 1;
        ConfigStore::syncActiveDevSlotToParams(dualLoaded);
        const bool eqBGateOk = !dualLoaded.devBaseSlot.isExactFactoryBaseline() &&
                               dualLoaded.params.devProtoEnabled && !dualLoaded.params.devUseDirect14 &&
                               dualLoaded.params.devAngleEqLoud == 0 && dualLoaded.params.devAngleEqBright == 1;
        CHECK(eqLGateOk && eqBGateOk,
              "Enabling ONLY angleEqLoud or ONLY angleEqBright on A-slot OBR flips devProtoEnabled=true cleanly");

        // Resetting A-slot back to factory restores exact devProtoEnabled=false (0.000e+00 production parity!)
        dualLoaded.devBaseSlot = DevLabSlotConfig::factoryBaseline();
        ConfigStore::syncActiveDevSlotToParams(dualLoaded);
        CHECK(!dualLoaded.devActiveIsProto && !dualLoaded.params.devProtoEnabled &&
              dualLoaded.devBaseSlot.isExactFactoryBaseline(),
              "Resetting A-slot Baseline OBR restores exact factory devProtoEnabled=false parity");
    }

    // 6. v17 -> v18 migration: untouched heights (incl. Movie 0.25) & legacy v17 devBaseSlot migrate cleanly,
    //    customized values survive, and post-v18 explicit legacy tweaks stay idempotent across reloads!
    {
        const std::wstring v17Path = (tmpDir / L"spatialstage_v17_mig_test.ini").wstring();
        {
            std::ofstream vf(std::filesystem::path(v17Path), std::ios::trunc);
            vf << "dspTuningVersion=17\n"
               << "cinemaRefMigrated=1\n"
               << "developerMode=0\n"
               << "b0_heightAmount=0.20\n"
               << "b1_heightAmount=0.25\n"
               << "g1_heightAmount=0.25\n"
               << "b2_heightAmount=0.20\n"
               << "b3_heightAmount=0.60\n"
               << "devProtoEnabled=0\n"
               << "devUseDirect14=1\n"
               << "devHeightAmount=0.20\n"
               << "devBaseObrBright=1\n"
               << "devBaseHeightAmount=0.20\n"
               << "devBaseDirLiftDb=2.0\n"
               << "devBaseGamma=0.50\n"
               << "devBaseSoftGs=0\n"
               << "autoRouteApps=spotify.exe;foobar2000.exe\n";
        }
        AppConfig v18{};
        const bool ok18 = ConfigStore::loadFromPath(v17Path, v18, /*persistMigration=*/true);
        CHECK(ok18 &&
              std::abs(v18.blueScenes[0].heightAmount) < 1e-4f &&
              std::abs(v18.blueScenes[1].heightAmount) < 1e-4f &&
              std::abs(v18.greenScenes[1].heightAmount) < 1e-4f &&
              std::abs(v18.blueScenes[2].heightAmount) < 1e-4f &&
              std::abs(v18.blueScenes[3].heightAmount - 0.60f) < 1e-4f &&
              v18.devBaseSlot.isExactFactoryBaseline() &&
              !v18.params.devProtoEnabled &&
              std::abs(v18.devProtoSlot.heightAmount) < 1e-4f &&
              v18.autoRouteApps.size() == 2,
              "v17->v18 migration upgrades untouched heights (0.20/Movie 0.25) & legacy devBaseSlot, preserves custom h=0.60 & apps");

        // Idempotency: an explicit v18 user dialing back legacy +2.0 dB / 2.4 deg / SoftGS OFF MUST survive reload!
        v18.devBaseSlot.dirLiftDb = 2.0f;
        v18.devBaseSlot.heightAmount = 0.20f;
        v18.devBaseSlot.softGs = false;
        v18.blueScenes[0].heightAmount = 0.20f;
        ConfigStore::saveToPath(v17Path, v18, false);
        AppConfig v18Reload{};
        const bool okIdemp = ConfigStore::loadFromPath(v17Path, v18Reload, false);
        CHECK(okIdemp &&
              std::abs(v18Reload.blueScenes[0].heightAmount - 0.20f) < 1e-4f &&
              std::abs(v18Reload.devBaseSlot.dirLiftDb - 2.0f) < 0.01f &&
              std::abs(v18Reload.devBaseSlot.heightAmount - 0.20f) < 1e-4f &&
              !v18Reload.devBaseSlot.softGs &&
              v18Reload.params.devProtoEnabled,
              "v18 migration is idempotent: explicit v18 user dialing back +2 dB / 2.4 deg / SoftGS=OFF survives reload");
        std::filesystem::remove(v17Path, ec);
    }

    std::filesystem::remove(iniPath, ec);
    std::filesystem::remove(legacyPath, ec);
}
#endif

int main() {
    testDriftResamplerSoak(+200.0);
    testDriftResamplerSoak(-200.0);
    testSessionIdAndVoiceFilter();
    testLowLatencyBridgeMatrixAndPhaseSlip();
    testDeferredAutoBackoffAndPcmPacker();
    testSharedFallbackRenderCapAndGuard();
    testGamePresetResolverStateMachine();
#ifndef SPATIAL_AUDIO_BRIDGE_STANDALONE_TEST
    testHomeTheater71Channels();
    testAppRouterRegistryScrub();
    testUpdateCheckerParsingAndSemVer();
    testConfigStoreBlueGreenDefaults();
    testAppRouterSehSelfProbe();
    testAutoEqStoreSecurityAndConfigPersistence();
    testConfigStoreV14RoundTripAndCollisionGuard();
    testWave2AtomicConfigAndAudioControlWorker();
    testShutdownRecoveryAndRegistryHardening();
    testConfigStoreV17AutoLoudnessAndMigration();
    testStep1ConfigMigrationSaveOrderRegression();
    testStep2MultiSampleRateBridgeAndConfig();
    testSceneOsdCoordinatorAndWorkerZeroWakeup();
    testDeveloperModeConfigPersistenceAndIsolation();
#endif

    std::printf("\n============================================\n");
    std::printf("Audio Bridge & Per-Game Preset Tests: %s (failures=%d)\n",
                g_failures == 0 ? "ALL PASSED" : "FAILED", g_failures);
    return g_failures == 0 ? 0 : 1;
}
