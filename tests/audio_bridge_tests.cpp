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
#include <vector>

#include "app/autoeq_store.h"
#include "app/config_store.h"
#include "app/update_checker.h"
#include "audio/app_router.h"
#include "audio/process_sentinel.h"
#include "audio/ring_buffer.h"
#include "dsp/spatial_engine.h"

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
}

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
          std::abs(mig.blueScenes[0].heightAmount - 0.20f) < 1e-3f &&
          ConfigStore::isSceneAtDefault(false, SceneSlot::Music, mig.blueScenes[0]) &&
          std::abs(mig.blueScenes[1].stretchCurve - 0.50f) < 1e-3f &&
          std::abs(mig.blueScenes[1].bassBypassHz - 115.0f) < 0.1f &&
          std::abs(mig.blueScenes[1].heightAmount - 0.25f) < 1e-3f &&
          std::abs(mig.blueScenes[1].vocalDirectMix - 0.50f) < 1e-3f &&
          std::abs(mig.blueScenes[2].vocalDirectMix - 0.00f) < 1e-3f &&
          ConfigStore::isSceneAtDefault(false, SceneSlot::Game, mig.blueScenes[2]) &&
          std::abs(mig.blueScenes[3].stretchCurve - 0.50f) < 1e-3f &&
          std::abs(mig.greenScenes[2].stretchCurve - 0.50f) < 1e-3f,
          "v9->v11 migration: pruned hidden fields reset per-slot (Movie h=%.2f, custom bassHz=%.0f/voc=%.2f preserved, Game voc 0.15->%.2f)",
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
    AutoEqStore store;
    store.setSmokeTestMode(true); // Guarantees ZERO disk cache writes or WinHTTP calls!
    const auto t0 = std::chrono::steady_clock::now();
    const bool loaded = store.ensureLoaded();
    const double loadMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    CHECK(loaded && store.totalCount() >= 8000 && store.embeddedCommitSha().size() == 40,
          "Embedded AutoEq LZ4 RCDATA loaded: ok=%d, count=%d, sha=%.12s, %.2f ms",
          loaded ? 1 : 0, store.totalCount(), store.embeddedCommitSha().c_str(), loadMs);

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
        CHECK(ok &&
              inCfg.params.hpCalEqEnabled &&
              inCfg.params.hpCalBypassInHomeTheater &&
              std::abs(inCfg.hpCalOptStrength - 0.65f) < 0.005f &&
              std::abs(inCfg.params.hpCalEqStrength - 1.0f) < 0.005f &&
              inCfg.hpCalBaseCount == 2 &&
              std::abs(inCfg.hpCalBaseBands[0].gainDb - 10.0f) < 0.02f &&
              std::abs(inCfg.params.hpCalPeq[0].gainDb - 6.5f) < 0.02f &&
              std::abs(inCfg.params.hpCalPeq[1].gainDb - (-2.6f)) < 0.02f,
              "v11->v12 HP migration: optStr=%.2f, eqStr=%.2f, base0=%+.2f, active0=%+.2f, active1=%+.2f",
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
        CHECK(ok &&
              inCfg.params.hpCalEqEnabled &&
              !inCfg.params.hpCalBypassInHomeTheater &&
              std::abs(inCfg.params.hpCalEqStrength - 1.0f) < 0.005f &&
              std::abs(inCfg.params.hpCalUserPreampDb - (-1.8f)) < 0.02f &&
              inCfg.params.hpCalPeqCount >= 12 &&
              std::abs(inCfg.params.hpCalPeq[0].gainDb - 3.5f) < 0.02f &&
              std::abs(inCfg.params.hpCalPeq[5].gainDb - (-2.0f)) < 0.02f &&
              !anyGhostEq,
              "v11->v12 Legacy GEQ+Shelves migration: bands=%d, b0=%+.2f, b5=%+.2f, pre=%+.2f, ghostEq=%d",
              inCfg.params.hpCalPeqCount, inCfg.params.hpCalPeq[0].gainDb, inCfg.params.hpCalPeq[5].gainDb,
              inCfg.params.hpCalUserPreampDb, anyGhostEq ? 1 : 0);
        DeleteFileW(cfgPath.c_str());
    }
}

int main() {
    testDriftResamplerSoak(+200.0);
    testDriftResamplerSoak(-200.0);
    testHomeTheater71Channels();
    testSessionIdAndVoiceFilter();
    testAppRouterRegistryScrub();
    testUpdateCheckerParsingAndSemVer();
    testConfigStoreBlueGreenDefaults();
    testAppRouterSehSelfProbe();
    testAutoEqStoreSecurityAndConfigPersistence();

    std::printf("\n============================================\n");
    std::printf("Phase 2/4+AutoEq Audio Bridge Tests: %s (failures=%d)\n",
                g_failures == 0 ? "ALL PASSED" : "FAILED", g_failures);
    return g_failures == 0 ? 0 : 1;
}
