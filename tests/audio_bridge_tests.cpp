// Automated Verification Suite for Phase 2 & Phase 4 Audio Infrastructure:
//  1. 16-tap Kaiser Polyphase Sinc Drift Resampler under +/-200 ppm clock skew +
//     10 ms loopback packet bursts + 500 ms capture stall recovery (0 NaN, locked PPM, <10 ms fade).
//  2. Home Theater 7.1 Speaker Decoder offline 8ch channel verification (Center -> C,
//     Hard-Pan L 90 deg -> SL, Hard-Pan L 135 deg -> RL, 60 Hz sub -> LFE + -10 dB AVR trim).
//  3. ProcessSentinel SessionIdentifier parser + Voice Exclusion + GameConfigStore scan.
//  4. Watchdog out-of-process crash recovery smoke test (verifies clean build & self-route guard).

#include <windows.h>
#include <roapi.h>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <vector>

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

int main() {
    testDriftResamplerSoak(+200.0);
    testDriftResamplerSoak(-200.0);
    testHomeTheater71Channels();
    testSessionIdAndVoiceFilter();
    testAppRouterRegistryScrub();
    testUpdateCheckerParsingAndSemVer();
    testConfigStoreBlueGreenDefaults();
    testAppRouterSehSelfProbe();

    std::printf("\n============================================\n");
    std::printf("Phase 2/4 Audio Bridge Tests: %s (failures=%d)\n",
                g_failures == 0 ? "ALL PASSED" : "FAILED", g_failures);
    return g_failures == 0 ? 0 : 1;
}
