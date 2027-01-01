#include "dsp_test_common.h"

#include <complex>
#include <cstring>

#include "dsp/room_asset_registry.h"

using namespace spatial;

void testUnifiedLowLatencyDirectBypass() {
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


void testStep1BugFixesAndRegressions() {
    std::printf("\n=== Test 32: Step 1 Regressions (Workshop+AdjustableRoom Audition, Published Latency, HT 192k Dry Delay) ===\n");
    {
        auto eng = std::make_unique<SpatialEngine>();
        eng->prepare(48000);
        const std::string lua =
            "-- @ssfx: 1.0\n"
            "-- @title: TestConcert\n"
            "function update(t, dt, meter, out)\n"
            "    out.room(\"concert\", 6.0)\n"
            "    out.add(\"L\",  45, 0, 0.85, { id = 1, room = 1.0 })\n"
            "    out.add(\"R\", -45, 0, 0.85, { id = 2, room = 1.0 })\n"
            "end\n";
        auto cr = eng->compileAndPublishWorkshopScript(lua);
        CHECK(cr.ok, "Workshop ConcertHall script compiled cleanly");

        SpatialParams p{};
        p.spatialEnabled = true;
        p.workshopEnabled = true;
        p.outputTarget = OutputTarget::Headphones;
        p.pinnaProfileId = 0;
        eng->publishParams(p);
        eng->waitForAdjustableRoomIdle();

        const int pubLat = eng->currentAlgoLatencySamples();
        CHECK(pubLat >= 96, "Published algo latency with Workshop+AdjustableRoom valid (%d smp)", pubLat);

        eng->radarAuditionMut().triggerSpeaker(0);
        std::array<float, 256> z{}, oL{}, oR{};
        double eL = 0.0, eR = 0.0;
        {
            ScopedForbidRtAlloc guard;
            for (int b = 0; b < 30; ++b) {
                eng->processStereoBlock(z.data(), z.data(), oL.data(), oR.data());
                for (int i = 0; i < 256; ++i) {
                    eL += double(oL[i]) * oL[i];
                    eR += double(oR[i]) * oR[i];
                }
            }
        }
        CHECK(g_rtAllocCount == 0 && eL > 1e-4 && eR > 1e-4 && eL > eR,
              "Workshop+AdjustableRoom FL radar audition active & localized (eL=%.5f eR=%.5f allocs=%d)",
              eL, eR, g_rtAllocCount);
    }
    {
        auto eng = std::make_unique<SpatialEngine>();
        eng->prepare(192000);
        SpatialParams p{};
        p.spatialEnabled = true;
        p.outputTarget = OutputTarget::HomeTheater71;
        p.engineMode = EngineMode::WideStage3OA;
        p.latencyMode = LatencyMode::MusicHighRes;
        eng->publishParams(p);
        std::array<std::array<float, 256>, 8> in{}, out{};
        const float* inP[8]; float* outP[8];
        for (int c = 0; c < 8; ++c) { inP[c] = in[c].data(); outP[c] = out[c].data(); }
        bool nan192 = false;
        {
            ScopedForbidRtAlloc guard;
            for (int b = 0; b < 10; ++b) {
                for (int i = 0; i < 256; ++i) {
                    in[0][i] = 0.1f * std::sin(2.0f * kPi * 440.0f * float(b * 256 + i) / 192000.0f);
                    in[1][i] = in[0][i];
                }
                eng->processBlock(inP, 2, outP, 8);
                for (int c = 0; c < 8; ++c)
                    for (int i = 0; i < 256; ++i)
                        if (!std::isfinite(out[c][i])) nan192 = true;
            }
        }
        CHECK(g_rtAllocCount == 0 && !nan192,
              "Home Theater 7.1 @ 192 kHz MusicHighRes zero-alloc & finite (allocs=%d nan=%d)",
              g_rtAllocCount, nan192 ? 1 : 0);
    }
}

void testV18MultiSampleRateEngineAndDirectSleep() {
    std::printf("\n=== Test 34: v1.8 Multi-Sample-Rate Engine Re-Prepare (44.1 / 96 / 192 kHz) + Multi-Ear + DirectSleep ===\n");
    auto engP = std::make_unique<SpatialEngine>();
    auto& eng = *engP;
    std::array<float, 256> iL{}, iR{}, oL{}, oR{};

    for (int sr : { 44100, 96000, 192000 }) {
        eng.prepare(sr);
        CHECK(eng.sampleRate() == sr, "SpatialEngine::prepare(%d) sets atomic sampleRate()=%d", sr, eng.sampleRate());

        // 1. Default OBR KU100 WideStage 3OA Ambient + DirectSleep OFF->ON wake
        SpatialParams p{};
        p.spatialEnabled = true;
        p.engineMode = EngineMode::WideStage3OA;
        p.roomProfile = RoomProfile::Ambient;
        p.virtualRoom = VirtualRoom::ListeningRoom;
        p.listeningDistanceM = 1.5f;
        p.pinnaProfileId = static_cast<int>(PinnaProfileId::ObrDefault);
        eng.publishParams(p);

        bool anyNan = false;
        double eActive = 0.0;
        {
            ScopedForbidRtAlloc guard;
            for (int b = 0; b < 80; ++b) {
                for (int i = 0; i < 256; ++i) {
                    const float t = static_cast<float>(b * 256 + i) / static_cast<float>(sr);
                    iL[static_cast<size_t>(i)] = 0.25f * std::sin(2.0f * kPi * 440.0f * t);
                    iR[static_cast<size_t>(i)] = 0.25f * std::sin(2.0f * kPi * 660.0f * t);
                }
                if (b == 30) { p.spatialEnabled = false; eng.publishParams(p); }
                if (b == 50) { p.spatialEnabled = true;  eng.publishParams(p); }
                eng.processStereoBlock(iL.data(), iR.data(), oL.data(), oR.data());
                for (int i = 0; i < 256; ++i) {
                    if (!std::isfinite(oL[static_cast<size_t>(i)]) || !std::isfinite(oR[static_cast<size_t>(i)])) anyNan = true;
                    if (b >= 65) eActive += double(oL[static_cast<size_t>(i)]) * oL[static_cast<size_t>(i)]
                                          + double(oR[static_cast<size_t>(i)]) * oR[static_cast<size_t>(i)];
                }
            }
        }
        CHECK(g_rtAllocCount == 0 && !anyNan && eActive > 0.5,
              "%d Hz OBR Ambient + DirectSleep OFF->ON: eActive=%.3f (>0.5), nan=%d, allocs=%d",
              sr, eActive, anyNan ? 1 : 0, g_rtAllocCount);

        // 2. Measured Built-in Ear (SADIE H20) + Physical Cinema Hall @ 44.1 / 96 / 192 kHz
        p.spatialEnabled = true;
        p.pinnaProfileId = static_cast<int>(PinnaProfileId::SadieII);
        p.virtualRoom = VirtualRoom::CinemaHall;
        p.listeningDistanceM = 4.5f;
        eng.publishParams(p);
        eng.waitForAdjustableRoomIdle();

        bool anyNanHall = false;
        double eHall = 0.0;
        {
            ScopedForbidRtAlloc guard;
            for (int b = 0; b < 32; ++b) {
                for (int i = 0; i < 256; ++i) {
                    const float t = static_cast<float>(b * 256 + i) / static_cast<float>(sr);
                    iL[static_cast<size_t>(i)] = 0.20f * std::sin(2.0f * kPi * 500.0f * t);
                    iR[static_cast<size_t>(i)] = 0.20f * std::sin(2.0f * kPi * 750.0f * t);
                }
                eng.processStereoBlock(iL.data(), iR.data(), oL.data(), oR.data());
                for (int i = 0; i < 256; ++i) {
                    if (!std::isfinite(oL[static_cast<size_t>(i)]) || !std::isfinite(oR[static_cast<size_t>(i)])) anyNanHall = true;
                    if (b >= 16) eHall += double(oL[static_cast<size_t>(i)]) * oL[static_cast<size_t>(i)]
                                        + double(oR[static_cast<size_t>(i)]) * oR[static_cast<size_t>(i)];
                }
            }
        }
        CHECK(g_rtAllocCount == 0 && !anyNanHall && eHall > 0.2 && eng.adjustableRoom().publishedActiveTaps() > 8000,
              "%d Hz SADIE H20 + Physical Cinema Hall: eHall=%.3f (>0.2), taps=%d (>8000), nan=%d, allocs=%d",
              sr, eHall, eng.adjustableRoom().publishedActiveTaps(), anyNanHall ? 1 : 0, g_rtAllocCount);
    }
}

void testStep3ColdStartTablesLazyRamAndRoomAssets() {
    std::printf("\n=== Test 35: Step 3 0-ULP Cold-Start Tables, Wait-Free Lazy RAM & Lossless Compressed Room Assets ===\n");

    // 1. 0-ULP IEEE-754 bit-exact parity: Baked OBR calibration table vs Dynamic FFT derivation
    for (int sr : { 44100, 48000, 96000, 192000 }) {
        Obr3OAPool bakedPool, dynPool;
        CHECK(bakedPool.prepare(sr, 256, /*forceDynamicCalibration=*/false) &&
              dynPool.prepare(sr, 256, /*forceDynamicCalibration=*/true),
              "Obr3OAPool baked & dynamic prepare(%d) succeeded", sr);

        bool exact = (bakedPool.measuredDirectPeakDelay() == dynPool.measuredDirectPeakDelay()) &&
                     (bakedPool.measuredLowFreqDelay() == dynPool.measuredLowFreqDelay());
        for (int r = 0; r < 3; ++r) {
            const auto& cb = bakedPool.roomCal(static_cast<RoomProfile>(r));
            const auto& cd = dynPool.roomCal(static_cast<RoomProfile>(r));
            if (std::memcmp(&cb.autoSideDeg, &cd.autoSideDeg, sizeof(float)) != 0 ||
                std::memcmp(&cb.autoRearDeg, &cd.autoRearDeg, sizeof(float)) != 0 ||
                std::memcmp(&cb.frontalLowFreqGain, &cd.frontalLowFreqGain, sizeof(float)) != 0 ||
                std::memcmp(&cb.frontalVocalGain, &cd.frontalVocalGain, sizeof(float)) != 0 ||
                std::memcmp(cb.wDf, cd.wDf, sizeof(cb.wDf)) != 0 ||
                std::memcmp(cb.binauralGram, cd.binauralGram, sizeof(cb.binauralGram)) != 0) {
                exact = false;
            }
        }
        CHECK(exact, "Obr3OAPool @ %d Hz baked calibration matches dynamic FFT derivation 0-ULP (memcmp==0)", sr);
    }

    // 2. Cold SpatialEngine::prepare(48000) latency + Wait-Free Lazy RAM deferral (~14.2 MiB saved on default boot!)
    {
        auto engP = std::make_unique<SpatialEngine>();
        auto& eng = *engP;
        const auto t0 = std::chrono::steady_clock::now();
        CHECK(eng.prepare(48000), "SpatialEngine::prepare(48000) succeeded");
        const double prepMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();

        const bool discLazy = !eng.discreteConvolver().isRtAllocated();
        const bool wsLazy = !eng.workshopEngine().isRtAllocated();
        CHECK(discLazy && wsLazy,
              "Cold boot lazy RAM verified: discreteAllocated=%d workshopAllocated=%d (both 0, prepare=%.1f ms)",
              discLazy ? 0 : 1, wsLazy ? 0 : 1, prepMs);

        // Calling RT processBlock before Workshop/Discrete allocation must stay 0-alloc & finite!
        std::array<float, 256> iL{}, iR{}, oL{}, oR{};
        for (int i = 0; i < 256; ++i) { iL[static_cast<size_t>(i)] = 0.2f * std::sin(0.05f * i); iR[static_cast<size_t>(i)] = -iL[static_cast<size_t>(i)]; }
        SpatialParams p{};
        p.spatialEnabled = true;
        p.workshopEnabled = true;
        eng.publishParams(p);
        bool allFinite = true;
        {
            ScopedForbidRtAlloc guard;
            eng.processStereoBlock(iL.data(), iR.data(), oL.data(), oR.data());
            for (int i = 0; i < 256; ++i) {
                if (!std::isfinite(oL[static_cast<size_t>(i)]) || !std::isfinite(oR[static_cast<size_t>(i)])) allFinite = false;
            }
        }
        CHECK(g_rtAllocCount == 0 && allFinite && !eng.workshopEngine().isRtAllocated(),
              "Unallocated Workshop RT guard outputs clean silence with 0 RT allocs (allocs=%d)", g_rtAllocCount);

        // Compile Workshop script -> lazily allocates Workshop RT buffers AND immediately seeds static t=0 telemetry!
        const char* lua =
            "-- @ssfx: 1.0\n-- @title: LazySeed\n"
            "function update(t, dt, meter, out)\n"
            "  out.add(\"L\",  45, 0, 0.9)\n"
            "  out.add(\"R\", -45, 0, 0.9)\n"
            "end\n";
        const auto cr = eng.compileAndPublishWorkshopScript(lua);
        const auto initTel = eng.readWorkshopTelemetryUi();
        CHECK(cr.ok && eng.workshopEngine().isRtAllocated() && initTel.objectCount == 2u,
              "Workshop lazy activation + static t=0 telemetry seed: ok=%d rtAlloc=%d initOrbs=%u (expected 2)",
              cr.ok ? 1 : 0, eng.workshopEngine().isRtAllocated() ? 1 : 0, initTel.objectCount);

        // Build discrete slot -> lazily allocates Discrete71Convolver RT pool & runs 0-alloc RT!
        CHECK(eng.discreteConvolverMut().buildAndPublishSlot(PinnaProfileId::Kemar, RoomProfile::Direct, 1.0f, false) &&
              eng.discreteConvolver().isRtAllocated(),
              "Discrete71Convolver lazy activation on first buildAndPublishSlot succeeded");
    }

    // 3. Lossless compressed Win32 RCDATA Room Assets (Cinema 402 & Concert 403)
    {
        const auto bCin = assets::findBlob(assets::RoomAssetId::Cinema48k);
        const auto bCon = assets::findBlob(assets::RoomAssetId::Concert48k);
        std::array<std::vector<float>, 16> cinL{}, cinR{}, conL{}, conR{};
        cinema_asset::unpackCinemaRoomOnly48k(cinL, cinR);
        concert_asset::unpackConcertRoomOnly48k(conL, conR);

        double cinE = 0.0, conE = 0.0;
        bool finiteOk = true;
        for (int q = 0; q < 16; ++q) {
            for (float v : cinL[static_cast<size_t>(q)]) { if (!std::isfinite(v)) finiteOk = false; cinE += double(v) * v; }
            for (float v : conL[static_cast<size_t>(q)]) { if (!std::isfinite(v)) finiteOk = false; conE += double(v) * v; }
        }
        CHECK(bCin.data != nullptr && bCin.size > 2000000u &&
              bCon.data != nullptr && bCon.size > 4000000u &&
              finiteOk && cinE > 0.01 && conE > 0.01 &&
              cinL[0].size() == static_cast<size_t>(cinema_asset::kNumFrames) &&
              conL[0].size() == static_cast<size_t>(concert_asset::kNumFrames),
              "RCDATA compressed rooms registered & lossless unpacked: cin=%zuB (E=%.4f) con=%zuB (E=%.4f)",
              bCin.size, cinE, bCon.size, conE);
    }
}

void testV18PolishSilenceSleepAndFusedMac() {
    std::printf("\n=== Test 36: v1.9 — Airtight Silence Auto-Sleep (0.000e+00 Parity + Tray-Idle CPU) & AVX2 Dual-Ear MAC ===\n");

    double ciScale = 1.0;
    if (const char* envLim = std::getenv("SPATIALSTAGE_CI_CPU_LIMIT_PCT")) {
        const double parsed = std::atof(envLim);
        if (parsed > 10.0 && parsed <= 80.0) ciScale = parsed / 10.0;
    }
    const double obrIdleBudget = 0.5 * ciScale;
    const double hallIdleBudget = 0.8 * ciScale;

    std::array<float, 256> z{}, iL{}, iR{}, oL{}, oR{}, rL{}, rR{};

    // 1. Cold-boot silence (eng sleeps) -> music wakeup MUST be literal 0.000e+00 vs fresh never-sleeping ref!
    {
        auto engP = std::make_unique<SpatialEngine>();
        auto refP = std::make_unique<SpatialEngine>();
        engP->prepare(48000);
        refP->prepare(48000);

        SpatialParams p{};
        p.spatialEnabled = true;
        p.engineMode = EngineMode::WideStage3OA;
        p.roomProfile = RoomProfile::Ambient;
        p.virtualRoom = VirtualRoom::ListeningRoom;
        p.listeningDistanceM = 1.5f;
        engP->publishParams(p);
        refP->publishParams(p);

        // Feed 200 silent blocks (~1.07s) -> must enter Silence Auto-Sleep cleanly
        for (int b = 0; b < 200; ++b) {
            engP->processStereoBlock(z.data(), z.data(), oL.data(), oR.data());
        }
        const bool enteredObrSleep = engP->isSilenceAutoSleepingRt();
        const int sleepLat = engP->currentAlgoLatencySamples();

        // Benchmark tray-idle CPU during OBR Ambient Silence Auto-Sleep (2000 blocks = 10.67 s audio)
        double obrIdleCpuPct = 100.0;
        {
            ScopedForbidRtAlloc guard;
            const auto t0 = std::chrono::steady_clock::now();
            for (int b = 0; b < 2000; ++b) {
                engP->processStereoBlock(z.data(), z.data(), oL.data(), oR.data());
            }
            const double sec = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
            obrIdleCpuPct = 100.0 * sec / (2000.0 * 256.0 / 48000.0);
        }
        const int idleAllocs = g_rtAllocCount;
        const bool stillSleeping = engP->isSilenceAutoSleepingRt();

        // Wake up with real multi-tone stereo audio -> must match fresh ref 0.000e+00 bit-for-bit!
        float maxWakeDiff = 0.0f;
        bool wokeOnBlock0 = false;
        for (int b = 0; b < 80; ++b) {
            for (int i = 0; i < 256; ++i) {
                const float t = static_cast<float>(b * 256 + i) / 48000.0f;
                iL[static_cast<size_t>(i)] = 0.25f * std::sin(2.0f * kPi * 330.0f * t) + 0.10f * std::sin(2.0f * kPi * 1200.0f * t);
                iR[static_cast<size_t>(i)] = 0.25f * std::sin(2.0f * kPi * 440.0f * t) - 0.10f * std::sin(2.0f * kPi * 2400.0f * t);
            }
            engP->processStereoBlock(iL.data(), iR.data(), oL.data(), oR.data());
            refP->processStereoBlock(iL.data(), iR.data(), rL.data(), rR.data());
            if (b == 0) wokeOnBlock0 = !engP->isSilenceAutoSleepingRt();
            for (int i = 0; i < 256; ++i) {
                maxWakeDiff = std::max(maxWakeDiff, std::max(std::abs(oL[static_cast<size_t>(i)] - rL[static_cast<size_t>(i)]),
                                                             std::abs(oR[static_cast<size_t>(i)] - rR[static_cast<size_t>(i)])));
            }
        }
        CHECK(enteredObrSleep && stillSleeping && wokeOnBlock0 && idleAllocs == 0 &&
              obrIdleCpuPct < obrIdleBudget && maxWakeDiff == 0.0f && sleepLat > 900,
              "OBR Ambient Silence Auto-Sleep: slept=%d/%d woke0=%d idleCPU=%.3f%% (<%.2f%%) allocs=%d lat=%d wakeDiff=%.3e (==0)",
              enteredObrSleep ? 1 : 0, stillSleeping ? 1 : 0, wokeOnBlock0 ? 1 : 0,
              obrIdleCpuPct, obrIdleBudget, idleAllocs, sleepLat, maxWakeDiff);

        // Now play music -> 3.0s silence -> wake via live param change & via NaN guard
        for (int b = 0; b < 560; ++b) engP->processStereoBlock(z.data(), z.data(), oL.data(), oR.data());
        const bool reSleptAfterMusic = engP->isSilenceAutoSleepingRt();

        // Param change during sleep wakes immediately on that exact block!
        p.stretchMaxDeg = 110.0f;
        engP->publishParams(p);
        engP->processStereoBlock(z.data(), z.data(), oL.data(), oR.data());
        const bool wokeOnParam = !engP->isSilenceAutoSleepingRt();

        // Re-sleep -> inject single NaN sample -> MUST wake immediately (NaN != 0.0f) & sanitize output!
        for (int b = 0; b < 200; ++b) engP->processStereoBlock(z.data(), z.data(), oL.data(), oR.data());
        const bool sleptBeforeNan = engP->isSilenceAutoSleepingRt();
        iL.fill(0.0f); iR.fill(0.0f);
        iL[17] = std::numeric_limits<float>::quiet_NaN();
        engP->processStereoBlock(iL.data(), iR.data(), oL.data(), oR.data());
        const bool wokeOnNan = !engP->isSilenceAutoSleepingRt();
        bool nanSanitized = true;
        for (int i = 0; i < 256; ++i) {
            if (!std::isfinite(oL[static_cast<size_t>(i)]) || !std::isfinite(oR[static_cast<size_t>(i)])) nanSanitized = false;
        }
        CHECK(reSleptAfterMusic && wokeOnParam && sleptBeforeNan && wokeOnNan && nanSanitized,
              "Post-music re-sleep=%d, param-change wake=%d, NaN-guard wake=%d (sanitized=%d)",
              reSleptAfterMusic ? 1 : 0, wokeOnParam ? 1 : 0, wokeOnNan ? 1 : 0, nanSanitized ? 1 : 0);
    }

    // 2. Workshop MUST NEVER enter Silence Auto-Sleep (Lua scriptTimeSec & live 3D UI orbs need continuous ticks!)
    {
        auto engP = std::make_unique<SpatialEngine>();
        engP->prepare(48000);
        const std::string lua =
            "-- @ssfx: 1.0\n-- @title: OrbitCheck\n"
            "function update(t, dt, meter, out)\n"
            "  out.add(\"L\",  45 + t * 10, 0, 0.8)\n"
            "  out.add(\"R\", -45 - t * 10, 0, 0.8)\n"
            "end\n";
        auto cr = engP->compileAndPublishWorkshopScript(lua);
        SpatialParams p{};
        p.spatialEnabled = true;
        p.workshopEnabled = true;
        engP->publishParams(p);
        for (int b = 0; b < 300; ++b) {
            engP->processStereoBlock(z.data(), z.data(), oL.data(), oR.data());
        }
        CHECK(cr.ok && !engP->isSilenceAutoSleepingRt(),
              "Workshop NEVER enters Silence Auto-Sleep during 1.6s silence (sleeping=%d)",
              engP->isSilenceAutoSleepingRt() ? 1 : 0);
    }

    // 3. ConcertHall 6.0m (48 kHz & 96 kHz): AVX2 Fused Dual-Ear 2x-Unrolled MAC Active CPU + Silence Auto-Sleep Idle CPU!
    //    Enable production RT audio-thread FTZ/DAZ (matches wasapi_bridge.cpp) for realistic CPU measurements.
    SpatialEngine::enableAudioThreadFtzDaz();
    for (int sr : { 48000, 96000 }) {
        auto engP = std::make_unique<SpatialEngine>();
        engP->prepare(sr);
        SpatialParams p{};
        p.spatialEnabled = true;
        p.engineMode = EngineMode::WideStage3OA;
        p.roomProfile = RoomProfile::Ambient;
        p.virtualRoom = VirtualRoom::ConcertHall;
        p.listeningDistanceM = 6.0f;
        engP->publishParams(p);
        engP->waitForAdjustableRoomIdle();

        // Warmup 32 active blocks, then benchmark 800 active blocks
        for (int b = 0; b < 32; ++b) {
            for (int i = 0; i < 256; ++i) {
                const float t = static_cast<float>(b * 256 + i) / static_cast<float>(sr);
                iL[static_cast<size_t>(i)] = 0.2f * std::sin(2.0f * kPi * 440.0f * t);
                iR[static_cast<size_t>(i)] = 0.2f * std::sin(2.0f * kPi * 660.0f * t);
            }
            engP->processStereoBlock(iL.data(), iR.data(), oL.data(), oR.data());
        }
        double activeCpuPct = 100.0;
        bool activeFinite = true;
        double activeE = 0.0;
        {
            ScopedForbidRtAlloc guard;
            const auto t0 = std::chrono::steady_clock::now();
            for (int b = 0; b < 800; ++b) {
                engP->processStereoBlock(iL.data(), iR.data(), oL.data(), oR.data());
                for (int i = 0; i < 256; ++i) {
                    if (!std::isfinite(oL[static_cast<size_t>(i)]) || !std::isfinite(oR[static_cast<size_t>(i)])) activeFinite = false;
                    activeE += double(oL[static_cast<size_t>(i)]) * oL[static_cast<size_t>(i)];
                }
            }
            const double sec = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
            activeCpuPct = 100.0 * sec / (800.0 * 256.0 / static_cast<double>(sr));
        }
        const int activeAllocs = g_rtAllocCount;

        // Drain into ConcertHall Silence Auto-Sleep (~2.5s silence) and measure idle CPU
        const int drainBlocks = static_cast<int>(std::ceil(3.0 * static_cast<double>(sr) / 256.0));
        for (int b = 0; b < drainBlocks; ++b) {
            engP->processStereoBlock(z.data(), z.data(), oL.data(), oR.data());
        }
        const bool hallSlept = engP->isSilenceAutoSleepingRt();
        double hallIdleCpuPct = 100.0;
        {
            ScopedForbidRtAlloc guard;
            const auto t0 = std::chrono::steady_clock::now();
            for (int b = 0; b < 1000; ++b) {
                engP->processStereoBlock(z.data(), z.data(), oL.data(), oR.data());
            }
            const double sec = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
            hallIdleCpuPct = 100.0 * sec / (1000.0 * 256.0 / static_cast<double>(sr));
        }
        const int hallIdleAllocs = g_rtAllocCount;

        // Wake back up and verify instant audio restoration
        engP->processStereoBlock(iL.data(), iR.data(), oL.data(), oR.data());
        const bool hallWoke = !engP->isSilenceAutoSleepingRt();
        const double maxActiveBudget = ((sr <= 48000) ? 8.0 : 20.0) * ciScale;
        CHECK(activeFinite && activeE > 1.0 && activeAllocs == 0 && activeCpuPct < maxActiveBudget &&
              hallSlept && hallWoke && hallIdleAllocs == 0 && hallIdleCpuPct < hallIdleBudget,
              "ConcertHall 6.0m @ %d Hz AVX2 Dual-Ear MAC: activeCPU=%.2f%% (<%.1f%%) idleSleep=%d idleCPU=%.3f%% (<%.2f%%) woke=%d allocs=%d/%d",
              sr, activeCpuPct, maxActiveBudget, hallSlept ? 1 : 0, hallIdleCpuPct, hallIdleBudget,
              hallWoke ? 1 : 0, activeAllocs, hallIdleAllocs);
    }
}

void testClicklessSceneAndRoomTransitions() {
    std::printf("\n=== Test 37: Clickless Scene & Room Transitions (Music<->Movie, Music<->Game, OBR<->Cinema, Spam-Switch) ===\n");

    auto makeToneBlock = [](int blk, std::array<float, 256>& L, std::array<float, 256>& R) {
        // Low-frequency rich stereo tone (220 Hz + 330 Hz) where any 1-sample cliff causes a massive |dy| pop!
        // Natural max sample-to-sample step for 0.35 * sin(2*pi*330/48000) is ~0.015; a hard cut jumps ~0.35-0.60!
        for (int i = 0; i < 256; ++i) {
            const float t = static_cast<float>(blk * 256 + i) / 48000.0f;
            L[static_cast<size_t>(i)] = 0.30f * std::sin(2.0f * kPi * 220.0f * t) + 0.15f * std::sin(2.0f * kPi * 330.0f * t);
            R[static_cast<size_t>(i)] = 0.30f * std::sin(2.0f * kPi * 220.0f * t + 0.8f) + 0.15f * std::sin(2.0f * kPi * 330.0f * t);
        }
    };

    auto applyMusic = [](SpatialParams& p) {
        p.engineMode = EngineMode::WideStage3OA;
        p.roomProfile = RoomProfile::Ambient;
        p.virtualRoom = VirtualRoom::ListeningRoom;
        p.listeningDistanceM = 1.5f;
        p.latencyMode = LatencyMode::MusicBalanced;
        p.stretchMaxDeg = 135.0f;
        p.ambienceAmount = 1.00f;
        p.heightAmount = 0.00f;
        p.vocalDirectMix = 0.00f;
        p.diffuseAmbientSend = 1.00f;
    };
    auto applyMovie = [](SpatialParams& p) {
        p.engineMode = EngineMode::WideStage3OA;
        p.roomProfile = RoomProfile::Ambient;
        p.virtualRoom = VirtualRoom::CinemaHall;
        p.listeningDistanceM = 4.5f;
        p.latencyMode = LatencyMode::VideoLowLatency;
        p.stretchMaxDeg = 90.0f;
        p.ambienceAmount = 0.95f;
        p.heightAmount = 0.00f;
        p.vocalDirectMix = 0.20f;
        p.diffuseAmbientSend = 0.95f;
    };
    auto applyGame = [](SpatialParams& p) {
        p.engineMode = EngineMode::WideStage3OA;
        p.roomProfile = RoomProfile::Direct;
        p.virtualRoom = VirtualRoom::ListeningRoom;
        p.listeningDistanceM = 1.5f;
        p.latencyMode = LatencyMode::VideoLowLatency;
        p.stretchMaxDeg = 90.0f;
        p.ambienceAmount = 0.70f;
        p.heightAmount = 0.00f;
        p.vocalDirectMix = 0.00f;
        p.diffuseAmbientSend = 1.00f;
    };

    // 1. Music -> Movie (including async CinemaHall arrival!) -> Music -> Game -> Music: ZERO click/pop!
    {
        auto engP = std::make_unique<SpatialEngine>();
        auto& eng = *engP;
        eng.prepare(48000);
        SpatialParams p{};
        applyMusic(p);
        eng.publishParams(p);

        std::array<float, 256> iL{}, iR{}, oL{}, oR{};
        float prevL = 0.0f, prevR = 0.0f;
        float steadyMaxStep = 0.0f;
        float maxStepMusicToMovie = 0.0f;
        float maxStepMovieAsyncArrival = 0.0f;
        float maxStepMovieToMusic = 0.0f;
        float maxStepMusicToGame = 0.0f;
        bool allFinite = true;

        auto runBlocks = [&](int startB, int count, float& trackMaxStep) {
            for (int k = 0; k < count; ++k) {
                makeToneBlock(startB + k, iL, iR);
                eng.processStereoBlock(iL.data(), iR.data(), oL.data(), oR.data());
                for (int i = 0; i < 256; ++i) {
                    const float curL = oL[static_cast<size_t>(i)];
                    const float curR = oR[static_cast<size_t>(i)];
                    if (!std::isfinite(curL) || !std::isfinite(curR)) allFinite = false;
                    const float d = std::max(std::abs(curL - prevL), std::abs(curR - prevR));
                    if (startB + k >= 20) trackMaxStep = std::max(trackMaxStep, d);
                    prevL = curL;
                    prevR = curR;
                }
            }
        };

        // Warm up in Music (blocks 0..60)
        runBlocks(0, 60, steadyMaxStep);

        // Switch Music -> Movie (first click: latencyMode changes immediately, CinemaHall arrives async!)
        applyMovie(p);
        eng.publishParams(p);
        runBlocks(60, 20, maxStepMusicToMovie);

        // Ensure CinemaHall finished building on worker thread, then run 30 more blocks covering async ObrToAdj handoff!
        eng.waitForAdjustableRoomIdle();
        runBlocks(80, 30, maxStepMovieAsyncArrival);

        // Switch Movie -> Music
        applyMusic(p);
        eng.publishParams(p);
        runBlocks(110, 30, maxStepMovieToMusic);

        // Switch Music -> Game
        applyGame(p);
        eng.publishParams(p);
        runBlocks(140, 30, maxStepMusicToGame);

        // Natural steady-state step on 220/330 Hz is ~0.018; old bug jumped > 0.30! Require < 0.055 across ALL transitions!
        CHECK(allFinite &&
              maxStepMusicToMovie < 0.055f &&
              maxStepMovieAsyncArrival < 0.055f &&
              maxStepMovieToMusic < 0.055f &&
              maxStepMusicToGame < 0.055f,
              "Clickless scene switches (steady=%.4f): Mus->Mov=%.4f asyncCin=%.4f Mov->Mus=%.4f Mus->Gam=%.4f (all < 0.055)",
              steadyMaxStep, maxStepMusicToMovie, maxStepMovieAsyncArrival,
              maxStepMovieToMusic, maxStepMusicToGame);
    }

    // 2. Tier-1 Seamless Dual-Renderer Handoffs: OBR 1.5m <-> 1.6m (Adj) AND Ambient <-> Direct <-> Reverberant (0 gap, 0 pop!)
    {
        auto engP = std::make_unique<SpatialEngine>();
        auto& eng = *engP;
        eng.prepare(48000);
        SpatialParams p{};
        applyMusic(p);
        eng.publishParams(p);

        std::array<float, 256> iL{}, iR{}, oL{}, oR{};
        float prevL = 0.0f, prevR = 0.0f;
        float maxStepObrToAdj = 0.0f, maxStepAdjToObr = 0.0f, maxStepObrToObr = 0.0f;
        float minRmsObrToAdj = 10.0f, minRmsAdjToObr = 10.0f, minRmsObrToObr = 10.0f;

        auto stepRun = [&](int startB, int count, float& maxStep, float& minRms) {
            for (int k = 0; k < count; ++k) {
                makeToneBlock(startB + k, iL, iR);
                eng.processStereoBlock(iL.data(), iR.data(), oL.data(), oR.data());
                double e = 0.0;
                for (int i = 0; i < 256; ++i) {
                    const float curL = oL[static_cast<size_t>(i)];
                    const float curR = oR[static_cast<size_t>(i)];
                    if (startB + k >= 20) {
                        maxStep = std::max(maxStep, std::max(std::abs(curL - prevL), std::abs(curR - prevR)));
                    }
                    e += 0.5 * (double(curL) * curL + double(curR) * curR);
                    prevL = curL; prevR = curR;
                }
                if (startB + k >= 20) minRms = std::min(minRms, static_cast<float>(std::sqrt(e / 256.0)));
            }
        };

        float dummyStep = 0.0f, dummyRms = 10.0f;
        stepRun(0, 50, dummyStep, dummyRms);

        // Pre-warm CinemaHall @ 4.5m at MusicBalanced, then test OBR -> CinemaHall (ObrToAdj)
        p.virtualRoom = VirtualRoom::CinemaHall;
        p.listeningDistanceM = 4.5f;
        eng.publishParams(p);
        eng.waitForAdjustableRoomIdle();
        {
            ScopedForbidRtAlloc guard;
            stepRun(50, 20, maxStepObrToAdj, minRmsObrToAdj);
        }
        const int allocs1 = g_rtAllocCount;

        // Test CinemaHall -> OBR 1.5m (AdjToObr)
        p.virtualRoom = VirtualRoom::ListeningRoom;
        p.listeningDistanceM = 1.5f;
        eng.publishParams(p);
        {
            ScopedForbidRtAlloc guard;
            stepRun(70, 20, maxStepAdjToObr, minRmsAdjToObr);
        }
        const int allocs2 = g_rtAllocCount;

        // Test OBR Ambient -> OBR Direct -> OBR Reverberant (ObrToObr)
        p.roomProfile = RoomProfile::Direct;
        eng.publishParams(p);
        {
            ScopedForbidRtAlloc guard;
            stepRun(90, 15, maxStepObrToObr, minRmsObrToObr);
            p.roomProfile = RoomProfile::Reverberant;
            eng.publishParams(p);
            stepRun(105, 15, maxStepObrToObr, minRmsObrToObr);
        }
        const int allocs3 = g_rtAllocCount;

        CHECK(allocs1 == 0 && allocs2 == 0 && allocs3 == 0 &&
              maxStepObrToAdj < 0.055f && minRmsObrToAdj > 0.10f &&
              maxStepAdjToObr < 0.055f && minRmsAdjToObr > 0.10f &&
              maxStepObrToObr < 0.055f && minRmsObrToObr > 0.10f,
              "Tier-1 seamless 0-gap handoffs: Obr->Adj(step=%.4f minRms=%.3f) Adj->Obr(step=%.4f minRms=%.3f) Obr->Obr(step=%.4f minRms=%.3f) allocs=%d/%d/%d",
              maxStepObrToAdj, minRmsObrToAdj, maxStepAdjToObr, minRmsAdjToObr,
              maxStepObrToObr, minRmsObrToObr, allocs1, allocs2, allocs3);
    }

    // 3. Rapid spam-clicking Music <-> Movie <-> Game every 2 blocks: 0 RT allocs, 0 NaN, bounded step!
    {
        auto engP = std::make_unique<SpatialEngine>();
        auto& eng = *engP;
        eng.prepare(48000);
        SpatialParams p{};
        applyMovie(p);
        eng.publishParams(p);
        eng.waitForAdjustableRoomIdle(); // ensure worker pool allocated off-RT
        applyMusic(p);
        eng.publishParams(p);

        std::array<float, 256> iL{}, iR{}, oL{}, oR{};
        float prevL = 0.0f, prevR = 0.0f, maxSpamStep = 0.0f;
        bool finiteOk = true;
        {
            ScopedForbidRtAlloc guard;
            for (int b = 0; b < 120; ++b) {
                if (b % 3 == 0) {
                    const int s = (b / 3) % 3;
                    if (s == 0) applyMusic(p);
                    else if (s == 1) applyMovie(p);
                    else applyGame(p);
                    eng.publishParams(p);
                }
                makeToneBlock(b, iL, iR);
                eng.processStereoBlock(iL.data(), iR.data(), oL.data(), oR.data());
                for (int i = 0; i < 256; ++i) {
                    if (!std::isfinite(oL[static_cast<size_t>(i)]) || !std::isfinite(oR[static_cast<size_t>(i)])) finiteOk = false;
                    if (b >= 10) {
                        maxSpamStep = std::max(maxSpamStep, std::max(std::abs(oL[static_cast<size_t>(i)] - prevL),
                                                                     std::abs(oR[static_cast<size_t>(i)] - prevR)));
                    }
                    prevL = oL[static_cast<size_t>(i)];
                    prevR = oR[static_cast<size_t>(i)];
                }
            }
        }
        CHECK(g_rtAllocCount == 0 && finiteOk && maxSpamStep < 0.075f,
              "Rapid 2-block Music/Movie/Game spam-switch torture: allocs=%d finite=%d maxStep=%.4f (<0.075)",
              g_rtAllocCount, finiteOk ? 1 : 0, maxSpamStep);
    }
}

void testDevDirLiftZeroAndSoftGs() {
    std::printf("\n=== Test 38: Developer Mode 0 dB Peripheral Lift + C^1 SoftGS (Parity, AVX2, Isolation, Clickless, Sleep) ===\n");

    auto makeRichStereo = [](int blk, int sr, std::array<float, 256>& L, std::array<float, 256>& R) {
        for (int i = 0; i < 256; ++i) {
            const float t = static_cast<float>(blk * 256 + i) / static_cast<float>(sr);
            const float c = 0.22f * std::sin(2.0f * kPi * 310.0f * t) + 0.10f * std::sin(2.0f * kPi * 1180.0f * t);
            const float pL = 0.16f * std::sin(2.0f * kPi * 520.0f * t + 0.3f) + 0.04f * std::sin(2.0f * kPi * 2400.0f * t);
            const float pR = 0.07f * std::sin(2.0f * kPi * 790.0f * t + 1.1f);
            // Include a subtle ~8-12% near-mono harmonic to exercise the [0.05, 0.15] SoftGS transition ramp!
            const float sNear = 0.12f * std::sin(2.0f * kPi * 440.0f * t);
            L[static_cast<size_t>(i)] = c + pL + sNear * 1.09f;
            R[static_cast<size_t>(i)] = c + pR + sNear * 1.00f;
        }
    };

    // 1. Non-dev 0.000e+00 bit-exact parity (48 & 192 kHz, even when inner dev* fields are scrambled while devProtoEnabled=false)
    //    + live F9 toggle-to-14ch-prototype-and-back exact recovery!
    for (int sr : { 48000, 192000 }) {
        auto engA = std::make_unique<SpatialEngine>();
        auto engB = std::make_unique<SpatialEngine>();
        engA->prepare(sr);
        engB->prepare(sr);
        CHECK(!engA->isDevPrototypePrepared(), "Cold production prepare @ %d Hz leaves DevPrototype lazy/unallocated", sr);

        SpatialParams pDef{};
        pDef.spatialEnabled = true;
        pDef.engineMode = EngineMode::WideStage3OA;
        pDef.roomProfile = RoomProfile::Ambient;
        pDef.stretchMaxDeg = 135.0f;
        pDef.devProtoEnabled = false;

        SpatialParams pScrambledOff = pDef;
        pScrambledOff.devProtoEnabled = false;
        pScrambledOff.devUseDirect14 = true;
        pScrambledOff.devRoomTailMode = 0;
        pScrambledOff.devAngleEqLoud = 2;
        pScrambledOff.devAngleEqBright = 1;
        pScrambledOff.devObrBright = false;
        pScrambledOff.devHeightAmount = 0.80f;
        pScrambledOff.devDirLiftDb = 2.0f;
        pScrambledOff.devGamma = 0.0f;
        pScrambledOff.devSoftGs = false;
        pScrambledOff.devAutoEqLoud = false;

        engA->publishParams(pDef);
        engB->publishParams(pScrambledOff);

        std::array<float, 256> iL{}, iR{}, oAL{}, oAR{}, oBL{}, oBR{};
        double defDiff = 0.0;
        for (int b = 0; b < 40; ++b) {
            makeRichStereo(b, sr, iL, iR);
            engA->processStereoBlock(iL.data(), iR.data(), oAL.data(), oAR.data());
            engB->processStereoBlock(iL.data(), iR.data(), oBL.data(), oBR.data());
            for (int i = 0; i < 256; ++i) {
                defDiff = std::max(defDiff, std::max(std::abs(double(oAL[static_cast<size_t>(i)]) - oBL[static_cast<size_t>(i)]),
                                                     std::abs(double(oAR[static_cast<size_t>(i)]) - oBR[static_cast<size_t>(i)])));
            }
        }
        // Prepare dev prototype off-RT on engB, flip to 14ch prototype, then back to Baseline and verify convergence!
        CHECK(engB->prepareDevPrototype() && engB->isDevPrototypePrepared(),
              "Lazy prepareDevPrototype() succeeds @ %d Hz", sr);
        SpatialParams pProto = pDef;
        pProto.devProtoEnabled = true;
        engB->publishParams(pProto);
        for (int b = 40; b < 75; ++b) {
            makeRichStereo(b, sr, iL, iR);
            engA->processStereoBlock(iL.data(), iR.data(), oAL.data(), oAR.data());
            engB->processStereoBlock(iL.data(), iR.data(), oBL.data(), oBR.data());
        }
        engB->publishParams(pDef);
        const int settleBlks = static_cast<int>(std::ceil(0.35 * static_cast<double>(sr) / 256.0));
        for (int b = 75; b < 75 + settleBlks; ++b) {
            makeRichStereo(b, sr, iL, iR);
            engA->processStereoBlock(iL.data(), iR.data(), oAL.data(), oAR.data());
            engB->processStereoBlock(iL.data(), iR.data(), oBL.data(), oBR.data());
        }
        double backDiff = 0.0;
        for (int b = 75 + settleBlks; b < 85 + settleBlks; ++b) {
            makeRichStereo(b, sr, iL, iR);
            engA->processStereoBlock(iL.data(), iR.data(), oAL.data(), oAR.data());
            engB->processStereoBlock(iL.data(), iR.data(), oBL.data(), oBR.data());
            for (int i = 0; i < 256; ++i) {
                backDiff = std::max(backDiff, std::max(std::abs(double(oAL[static_cast<size_t>(i)]) - oBL[static_cast<size_t>(i)]),
                                                       std::abs(double(oAR[static_cast<size_t>(i)]) - oBR[static_cast<size_t>(i)])));
            }
        }
        CHECK(defDiff == 0.0 && backDiff < 5e-5,
              "Non-dev 0.000e+00 parity & 14ch toggle-back recovery @ %d Hz: defDiff=%.3e (==0) backDiff=%.3e (<5e-5)",
              sr, defDiff, backDiff);
    }

    // 2. Scalar vs AVX2 parity across devGamma, devDirLiftDb, devSoftGs & custom DevDirect14 Gram!
    {
        Obr3OAPool pool;
        pool.prepare(48000, 256);
        DevDirect14Renderer d14;
        CHECK(d14.prepare(48000) && d14.isReady(), "DevDirect14Renderer prepares @ 48 kHz");
        d14.syncConfigRt(135.0f, 0.0f, 1, 1);

        WideStage3OAUpmixer upmAvx, upmSca;
        upmAvx.prepare(48000.0, LatencyMode::MusicBalanced, 256);
        upmSca.prepare(48000.0, LatencyMode::MusicBalanced, 256);
        upmAvx.setRoomCalibrations(pool);
        upmSca.setRoomCalibrations(pool);
        upmSca.disableAvx2ForTest();

        std::array<std::array<float, 256>, 16> aAmb{}, aDir{}, sAmb{}, sDir{};
        std::array<float*, 16> aAmbP{}, aDirP{}, sAmbP{}, sDirP{};
        for (int q = 0; q < 16; ++q) {
            aAmbP[static_cast<size_t>(q)] = aAmb[static_cast<size_t>(q)].data();
            aDirP[static_cast<size_t>(q)] = aDir[static_cast<size_t>(q)].data();
            sAmbP[static_cast<size_t>(q)] = sAmb[static_cast<size_t>(q)].data();
            sDirP[static_cast<size_t>(q)] = sDir[static_cast<size_t>(q)].data();
        }
        std::array<std::array<float, 256>, 7> aS7{}, sS7{};
        std::array<float*, 7> aS7P{}, sS7P{};
        for (int s = 0; s < 7; ++s) {
            aS7P[static_cast<size_t>(s)] = aS7[static_cast<size_t>(s)].data();
            sS7P[static_cast<size_t>(s)] = sS7[static_cast<size_t>(s)].data();
        }
        std::array<std::array<float, 256>, 8> aW71{}, sW71{};
        std::array<float*, 8> aW71P{}, sW71P{};
        for (int c = 0; c < 8; ++c) {
            aW71P[static_cast<size_t>(c)] = aW71[static_cast<size_t>(c)].data();
            sW71P[static_cast<size_t>(c)] = sW71[static_cast<size_t>(c)].data();
        }

        double max3oaDiff = 0.0, maxS7Diff = 0.0, max71Diff = 0.0;
        std::array<float, 256> iL{}, iR{};
        const float gammas[3] = { 0.0f, 0.25f, 0.50f };
        const float lifts[2] = { 0.0f, 1.0f };
        const float testGain7[7] = { 1.0f, 0.88f, 0.88f, 0.90f, 0.90f, 1.08f, 1.08f };
        for (float gam : gammas) {
            for (float lft : lifts) {
                SpatialParams p{};
                p.stretchMaxDeg = 135.0f;
                p.ambienceAmount = 0.85f;
                p.rearAirDb = 0.5f;
                p.devProtoEnabled = true;
                p.devDirLiftDb = lft;
                p.devGamma = gam;
                p.devSoftGs = (lft < 0.5f);
                const float testRearBr = (lft < 0.5f) ? 1.85f : 0.0f;
                upmAvx.reset();
                upmSca.reset();
                for (int b = 0; b < 28; ++b) {
                    makeRichStereo(b, 48000, iL, iR);
                    upmAvx.process(iL.data(), iR.data(), aAmbP.data(), aDirP.data(), 256, p, nullptr, true,
                                   1.0f, 1.0f, aS7P.data(), &d14.binauralCorrGram19Rt(), d14.optimalSideDeg(),
                                   testGain7, testRearBr);
                    upmSca.process(iL.data(), iR.data(), sAmbP.data(), sDirP.data(), 256, p, nullptr, true,
                                   1.0f, 1.0f, sS7P.data(), &d14.binauralCorrGram19Rt(), d14.optimalSideDeg(),
                                   testGain7, testRearBr);
                    for (int q = 0; q < 16; ++q) {
                        for (int i = 0; i < 256; ++i) {
                            max3oaDiff = std::max(max3oaDiff,
                                std::abs(double(aAmb[static_cast<size_t>(q)][static_cast<size_t>(i)]) -
                                         sAmb[static_cast<size_t>(q)][static_cast<size_t>(i)]));
                        }
                    }
                    for (int s = 0; s < 7; ++s) {
                        for (int i = 0; i < 256; ++i) {
                            maxS7Diff = std::max(maxS7Diff,
                                std::abs(double(aS7[static_cast<size_t>(s)][static_cast<size_t>(i)]) -
                                         sS7[static_cast<size_t>(s)][static_cast<size_t>(i)]));
                        }
                    }
                }
                upmAvx.reset();
                upmSca.reset();
                for (int b = 0; b < 20; ++b) {
                    makeRichStereo(b, 48000, iL, iR);
                    upmAvx.processToWin71(iL.data(), iR.data(), aW71P.data(), 256, p, nullptr, true, testGain7, testRearBr);
                    upmSca.processToWin71(iL.data(), iR.data(), sW71P.data(), 256, p, nullptr, true, testGain7, testRearBr);
                    for (int c = 0; c < 8; ++c) {
                        for (int i = 0; i < 256; ++i) {
                            max71Diff = std::max(max71Diff,
                                std::abs(double(aW71[static_cast<size_t>(c)][static_cast<size_t>(i)]) -
                                         sW71[static_cast<size_t>(c)][static_cast<size_t>(i)]));
                        }
                    }
                }
            }
        }
        CHECK(max3oaDiff < 1e-5 && maxS7Diff < 1e-5 && max71Diff < 1e-5,
              "Scalar vs AVX2 parity (gamma/lift/SoftGS/customGram, avx=%d): 3OA=%.3e S7=%.3e 7.1=%.3e (<1e-5)",
              upmAvx.isUsingAvx2() ? 1 : 0, max3oaDiff, maxS7Diff, max71Diff);
    }

    // 3. Mode x Backend Strict Isolation Matrix (0.000e+00 on non-eligible paths; active on WideStage3OA & 71OBR)
    {
        auto checkStereoExactZero = [&](const char* label, const SpatialParams& baseP) {
            auto eA = std::make_unique<SpatialEngine>();
            auto eB = std::make_unique<SpatialEngine>();
            eA->prepare(48000);
            eB->prepare(48000);
            eB->prepareDevPrototype();
            SpatialParams pA = baseP;
            pA.devProtoEnabled = false;
            SpatialParams pB = baseP;
            pB.devProtoEnabled = true;
            pB.devUseDirect14 = true;
            pB.devDirLiftDb = 0.0f;
            pB.devGamma = 0.0f;
            pB.devAutoEqLoud = true;
            eA->publishParams(pA);
            eB->publishParams(pB);
            std::array<float, 256> iL{}, iR{}, oAL{}, oAR{}, oBL{}, oBR{};
            double d = 0.0;
            for (int b = 0; b < 32; ++b) {
                makeRichStereo(b, 48000, iL, iR);
                eA->processStereoBlock(iL.data(), iR.data(), oAL.data(), oAR.data());
                eB->processStereoBlock(iL.data(), iR.data(), oBL.data(), oBR.data());
                for (int i = 0; i < 256; ++i) {
                    d = std::max(d, std::max(std::abs(double(oAL[static_cast<size_t>(i)]) - oBL[static_cast<size_t>(i)]),
                                             std::abs(double(oAR[static_cast<size_t>(i)]) - oBR[static_cast<size_t>(i)])));
                }
            }
            CHECK(d == 0.0, "Strict isolation (%s): devProtoEnabled maxDiff=%.3e (==0)", label, d);
        };

        SpatialParams pV20{};
        pV20.engineMode = EngineMode::VirtualStereo20;
        checkStereoExactZero("VirtualStereo20", pV20);

        SpatialParams pDisc{};
        pDisc.engineMode = EngineMode::WideStage71OBR;
        pDisc.roomProfile = RoomProfile::Direct;
        pDisc.pinnaProfileId = static_cast<int>(PinnaProfileId::Kemar);
        pDisc.pinnaEarlyRefEnabled = false;
        {
            auto eA = std::make_unique<SpatialEngine>();
            auto eB = std::make_unique<SpatialEngine>();
            eA->prepare(48000);
            eB->prepare(48000);
            eB->prepareDevPrototype();
            eA->discreteConvolverMut().buildAndPublishSlot(PinnaProfileId::Kemar, RoomProfile::Direct, 1.0f, false);
            eB->discreteConvolverMut().buildAndPublishSlot(PinnaProfileId::Kemar, RoomProfile::Direct, 1.0f, false);
            SpatialParams pA = pDisc; pA.devProtoEnabled = false;
            SpatialParams pB = pDisc; pB.devProtoEnabled = true; pB.devGamma = 0.0f; pB.devDirLiftDb = 2.0f; pB.devSoftGs = false;
            eA->publishParams(pA);
            eB->publishParams(pB);
            std::array<float, 256> iL{}, iR{}, oAL{}, oAR{}, oBL{}, oBR{};
            double d = 0.0, sq = 0.0;
            for (int b = 0; b < 32; ++b) {
                makeRichStereo(b, 48000, iL, iR);
                eA->processStereoBlock(iL.data(), iR.data(), oAL.data(), oAR.data());
                eB->processStereoBlock(iL.data(), iR.data(), oBL.data(), oBR.data());
                for (int i = 0; i < 256; ++i) {
                    sq += double(oAL[static_cast<size_t>(i)]) * oAL[static_cast<size_t>(i)];
                    d = std::max(d, std::max(std::abs(double(oAL[static_cast<size_t>(i)]) - oBL[static_cast<size_t>(i)]),
                                             std::abs(double(oAR[static_cast<size_t>(i)]) - oBR[static_cast<size_t>(i)])));
                }
            }
            const double rms = std::sqrt(sq / (32.0 * 256.0));
            CHECK(d == 0.0 && rms > 0.01, "Strict isolation (DiscretePinna KEMAR+Direct+71OBR, non-silent rms=%.3f): maxDiff=%.3e (==0)", rms, d);
        }

        SpatialParams pWs{};
        pWs.workshopEnabled = true;
        checkStereoExactZero("SpatialWorkshop", pWs);

        // HomeTheater 7.1 (2.0 upmix) & Native 7.1 Headphones isolation
        {
            auto eA = std::make_unique<SpatialEngine>();
            auto eB = std::make_unique<SpatialEngine>();
            eA->prepare(48000);
            eB->prepare(48000);
            eB->prepareDevPrototype();
            SpatialParams pA{};
            pA.outputTarget = OutputTarget::HomeTheater71;
            pA.devProtoEnabled = false;
            SpatialParams pB = pA;
            pB.devProtoEnabled = true;
            pB.devGamma = 0.0f;
            pB.devDirLiftDb = 2.0f;
            pB.devSoftGs = false;
            eA->publishParams(pA);
            eB->publishParams(pB);
            std::array<std::array<float, 256>, 8> inBuf{}, outA{}, outB{};
            std::array<const float*, 8> inP{};
            std::array<float*, 8> outAP{}, outBP{};
            for (int c = 0; c < 8; ++c) {
                inP[static_cast<size_t>(c)] = inBuf[static_cast<size_t>(c)].data();
                outAP[static_cast<size_t>(c)] = outA[static_cast<size_t>(c)].data();
                outBP[static_cast<size_t>(c)] = outB[static_cast<size_t>(c)].data();
            }
            double dHt = 0.0;
            for (int b = 0; b < 32; ++b) {
                makeRichStereo(b, 48000, inBuf[0], inBuf[1]);
                eA->processBlock(inP.data(), 2, outAP.data(), 8);
                eB->processBlock(inP.data(), 2, outBP.data(), 8);
                for (int c = 0; c < 8; ++c)
                    for (int i = 0; i < 256; ++i)
                        dHt = std::max(dHt, std::abs(double(outA[static_cast<size_t>(c)][static_cast<size_t>(i)]) -
                                                     outB[static_cast<size_t>(c)][static_cast<size_t>(i)]));
            }
            CHECK(dHt == 0.0, "Strict isolation (HomeTheater 7.1 2.0-upmix): maxDiff=%.3e (==0)", dHt);

            // Native 7.1 Headphones isolation
            eA->reset(); eB->reset();
            SpatialParams pNatA{};
            pNatA.inputOverride = InputOverride::ForceNativeSurround;
            pNatA.devProtoEnabled = false;
            SpatialParams pNatB = pNatA;
            pNatB.devProtoEnabled = true;
            eA->publishParams(pNatA);
            eB->publishParams(pNatB);
            double dNat = 0.0;
            for (int b = 0; b < 32; ++b) {
                makeRichStereo(b, 48000, inBuf[0], inBuf[1]);
                for (int c = 2; c < 8; ++c) std::memcpy(inBuf[static_cast<size_t>(c)].data(), inBuf[0].data(), sizeof(float) * 256);
                eA->processBlock(inP.data(), 8, outAP.data(), 2);
                eB->processBlock(inP.data(), 8, outBP.data(), 2);
                for (int c = 0; c < 2; ++c)
                    for (int i = 0; i < 256; ++i)
                        dNat = std::max(dNat, std::abs(double(outA[static_cast<size_t>(c)][static_cast<size_t>(i)]) -
                                                       outB[static_cast<size_t>(c)][static_cast<size_t>(i)]));
            }
            CHECK(dNat == 0.0, "Strict isolation (Native 7.1 Headphones): maxDiff=%.3e (==0)", dNat);
        }

        // Verify WideStage3OA (14ch) & OBR overrides (3OA + 71OBR: factory OBR parity == 0, non-default knobs active!)
        for (EngineMode em : { EngineMode::WideStage3OA, EngineMode::WideStage71OBR }) {
            auto eA = std::make_unique<SpatialEngine>();
            auto eB = std::make_unique<SpatialEngine>();
            eA->prepare(48000);
            eB->prepare(48000);
            eB->prepareDevPrototype();
            SpatialParams p{};
            p.engineMode = em;
            p.stretchMaxDeg = 135.0f;
            p.devProtoEnabled = false;
            eA->publishParams(p);

            // (a) Factory OBR devProtoEnabled=true, devUseDirect14=false matches production 0.000e+00!
            SpatialParams pObrDef = p;
            pObrDef.devProtoEnabled = true;
            pObrDef.devUseDirect14 = false;
            eB->publishParams(pObrDef);
            std::array<float, 256> iL{}, iR{}, oAL{}, oAR{}, oBL{}, oBR{};
            double dDef = 0.0;
            for (int b = 0; b < 32; ++b) {
                makeRichStereo(b, 48000, iL, iR);
                eA->processStereoBlock(iL.data(), iR.data(), oAL.data(), oAR.data());
                eB->processStereoBlock(iL.data(), iR.data(), oBL.data(), oBR.data());
                for (int i = 0; i < 256; ++i)
                    dDef = std::max(dDef, std::abs(double(oAL[static_cast<size_t>(i)]) - oBL[static_cast<size_t>(i)]));
            }
            CHECK(dDef == 0.0, "Factory-default OBR devProtoEnabled=true parity on %s: maxDiff=%.3e (==0)",
                  (em == EngineMode::WideStage3OA) ? "WideStage3OA" : "WideStage71OBR", dDef);

            // (b) Active dev override (14ch on 3OA; legacy +2 dB + angleEqLoud=2 + angleEqBright=1 on 71OBR) takes effect!
            eA->reset(); eB->reset();
            eA->publishParams(p);
            SpatialParams pAct = p;
            pAct.devProtoEnabled = true;
            if (em == EngineMode::WideStage3OA) {
                pAct.devUseDirect14 = true;
            } else {
                pAct.devUseDirect14 = false;
                pAct.devAngleEqLoud = 2;
                pAct.devAngleEqBright = 1;
            }
            eB->publishParams(pAct);
            double dAct = 0.0;
            for (int b = 0; b < 32; ++b) {
                makeRichStereo(b, 48000, iL, iR);
                eA->processStereoBlock(iL.data(), iR.data(), oAL.data(), oAR.data());
                eB->processStereoBlock(iL.data(), iR.data(), oBL.data(), oBR.data());
                for (int i = 0; i < 256; ++i)
                    dAct = std::max(dAct, std::abs(double(oAL[static_cast<size_t>(i)]) - oBL[static_cast<size_t>(i)]));
            }
            CHECK(dAct > 0.005, "Active prototype takes effect on %s: maxDiff=%.4f (>0.005)",
                  (em == EngineMode::WideStage3OA) ? "WideStage3OA(14ch)" : "WideStage71OBR(OBR+AngleCal)", dAct);
        }
    }

    // 4. Clickless live F9 (ObrToDev/DevToObr) + live knob sweeps + Bypass FSM + NaN guard + 0 RT heap allocs!
    {
        auto engP = std::make_unique<SpatialEngine>();
        auto& eng = *engP;
        eng.prepare(48000);
        eng.prepareDevPrototype();
        SpatialParams p{};
        p.spatialEnabled = true;
        p.engineMode = EngineMode::WideStage3OA;
        p.roomProfile = RoomProfile::Ambient;
        p.latencyMode = LatencyMode::MusicBalanced;
        p.stretchMaxDeg = 135.0f;
        p.devProtoEnabled = false;
        eng.publishParams(p);

        std::array<float, 256> iL{}, iR{}, oL{}, oR{};
        float prevL = 0.0f, prevR = 0.0f, maxStep = 0.0f;
        bool finiteOk = true;
        {
            ScopedForbidRtAlloc guard;
            for (int b = 0; b < 220; ++b) {
                if (b == 25 || b == 60 || b == 95) {
                    p.devProtoEnabled = !p.devProtoEnabled; // Live F9 ObrToDev <-> DevToObr!
                    eng.publishParams(p);
                } else if (b == 110) {
                    p.devRoomTailMode = 0; // Pure dry
                    eng.publishParams(p);
                } else if (b == 120) {
                    p.devRoomTailMode = 2; // Original OBR bright tail
                    eng.publishParams(p);
                } else if (b == 130) {
                    p.devRoomTailMode = 1; // Studio 4.5 kHz damped tail
                    p.devAngleEqLoud = 2;
                    p.devAngleEqBright = 0;
                    p.devObrBright = false;
                    p.stretchMaxDeg = 90.0f;
                    eng.publishParams(p);
                } else if (b == 145) {
                    p.devAngleEqLoud = 1;
                    p.devAngleEqBright = 1;
                    p.devObrBright = true;
                    p.stretchMaxDeg = 135.0f;
                    p.devGamma = 0.0f;
                    p.devDirLiftDb = 1.5f;
                    eng.publishParams(p);
                } else if (b == 160) {
                    p.spatialEnabled = false; // Bypass FSM test
                    eng.publishParams(p);
                } else if (b == 168) {
                    p.spatialEnabled = true;
                    p.stretchMaxDeg = std::numeric_limits<float>::quiet_NaN();
                    p.devGamma = std::numeric_limits<float>::quiet_NaN();
                    p.devDirLiftDb = std::numeric_limits<float>::quiet_NaN();
                    eng.publishParams(p);
                } else if (b == 180) {
                    p.stretchMaxDeg = 135.0f;
                    p.devGamma = 0.50f;
                    p.devDirLiftDb = 0.0f;
                    p.devProtoEnabled = false;
                    eng.publishParams(p);
                }
                for (int i = 0; i < 256; ++i) {
                    const float t = static_cast<float>(b * 256 + i) / 48000.0f;
                    iL[static_cast<size_t>(i)] = 0.25f * std::sin(2.0f * kPi * 220.0f * t) + 0.14f * std::sin(2.0f * kPi * 330.0f * t);
                    iR[static_cast<size_t>(i)] = 0.25f * std::sin(2.0f * kPi * 220.0f * t) + 0.03f * std::sin(2.0f * kPi * 330.0f * t);
                }
                eng.processStereoBlock(iL.data(), iR.data(), oL.data(), oR.data());
                for (int i = 0; i < 256; ++i) {
                    if (!std::isfinite(oL[static_cast<size_t>(i)]) || !std::isfinite(oR[static_cast<size_t>(i)])) finiteOk = false;
                    if (b >= 15 && b < 160) {
                        maxStep = std::max(maxStep, std::max(std::abs(oL[static_cast<size_t>(i)] - prevL),
                                                             std::abs(oR[static_cast<size_t>(i)] - prevR)));
                    }
                    prevL = oL[static_cast<size_t>(i)];
                    prevR = oR[static_cast<size_t>(i)];
                }
            }
        }
        CHECK(g_rtAllocCount == 0 && finiteOk && maxStep < 0.055f,
              "Clickless live F9 (ObrToDev/DevToObr) + knob sweeps + NaN guard: allocs=%d finite=%d maxStep=%.4f (<0.055)",
              g_rtAllocCount, finiteOk ? 1 : 0, maxStep);
    }

    // 5. Silence Auto-Sleep wakeup on F9 toggle, re-sleep (incl. 3 kHz tail LPF drain), & 0.000e+00 cold-proto parity
    {
        auto engP = std::make_unique<SpatialEngine>();
        engP->prepare(48000);
        engP->prepareDevPrototype();
        SpatialParams p{};
        p.spatialEnabled = true;
        p.engineMode = EngineMode::WideStage3OA;
        p.roomProfile = RoomProfile::Ambient;
        p.stretchMaxDeg = 135.0f;
        p.devProtoEnabled = false;
        engP->publishParams(p);

        std::array<float, 256> z{}, iL{}, iR{}, oL{}, oR{}, rL{}, rR{};
        for (int b = 0; b < 160; ++b) engP->processStereoBlock(z.data(), z.data(), oL.data(), oR.data());
        const bool slept1 = engP->isSilenceAutoSleepingRt();

        // Toggle devProtoEnabled=true while asleep -> must wake immediately, finish handoff, then re-enter sleep!
        p.devProtoEnabled = true;
        engP->publishParams(p);
        engP->processStereoBlock(z.data(), z.data(), oL.data(), oR.data());
        const bool wokeOnToggle = !engP->isSilenceAutoSleepingRt();
        for (int b = 0; b < 180; ++b) engP->processStereoBlock(z.data(), z.data(), oL.data(), oR.data());
        const bool reSlept = engP->isSilenceAutoSleepingRt();

        // Cold-boot silence at 14ch Prototype (Ambient + StudioTail) -> music wakeup MUST match fresh ref literal 0.000e+00!
        auto engC = std::make_unique<SpatialEngine>();
        auto refC = std::make_unique<SpatialEngine>();
        engC->prepare(48000); engC->prepareDevPrototype();
        refC->prepare(48000); refC->prepareDevPrototype();
        SpatialParams pAmb{};
        pAmb.spatialEnabled = true;
        pAmb.engineMode = EngineMode::WideStage3OA;
        pAmb.roomProfile = RoomProfile::Ambient;
        pAmb.stretchMaxDeg = 135.0f;
        pAmb.devProtoEnabled = true;
        engC->publishParams(pAmb);
        refC->publishParams(pAmb);
        for (int b = 0; b < 200; ++b) engC->processStereoBlock(z.data(), z.data(), oL.data(), oR.data());
        const bool coldSlept = engC->isSilenceAutoSleepingRt();
        double wakeDiff = 0.0;
        for (int b = 0; b < 40; ++b) {
            makeRichStereo(b, 48000, iL, iR);
            engC->processStereoBlock(iL.data(), iR.data(), oL.data(), oR.data());
            refC->processStereoBlock(iL.data(), iR.data(), rL.data(), rR.data());
            for (int i = 0; i < 256; ++i) {
                wakeDiff = std::max(wakeDiff, std::max(std::abs(double(oL[static_cast<size_t>(i)]) - rL[static_cast<size_t>(i)]),
                                                       std::abs(double(oR[static_cast<size_t>(i)]) - rR[static_cast<size_t>(i)])));
            }
        }
        CHECK(slept1 && wokeOnToggle && reSlept && coldSlept && wakeDiff == 0.0,
              "Silence Auto-Sleep 14ch wakeup & 0.000e+00 cold-proto parity: slept1=%d woke=%d reSlept=%d coldSlept=%d wakeDiff=%.3e (==0)",
              slept1 ? 1 : 0, wokeOnToggle ? 1 : 0, reSlept ? 1 : 0, coldSlept ? 1 : 0, wakeDiff);
    }

    // 6. Multi-SR (44.1 / 48 / 96 / 192 kHz) DevDirect14 + PureTail finite, RMS & 80 Hz crossover sanity
    for (int sr : { 44100, 48000, 96000, 192000 }) {
        auto engP = std::make_unique<SpatialEngine>();
        const bool okPrep = engP->prepare(sr) && engP->prepareDevPrototype();
        SpatialParams p{};
        p.spatialEnabled = true;
        p.engineMode = EngineMode::WideStage3OA;
        p.roomProfile = RoomProfile::Ambient;
        p.stretchMaxDeg = 135.0f;
        p.devProtoEnabled = true;
        engP->publishParams(p);

        std::array<float, 256> iL{}, iR{}, oL{}, oR{};
        bool fin = true;
        double eOut = 0.0, eIn = 0.0;
        const int nBlks = std::max(40, static_cast<int>(std::ceil(0.35 * sr / 256.0)));
        for (int b = 0; b < nBlks; ++b) {
            for (int i = 0; i < 256; ++i) {
                const float t = static_cast<float>(b * 256 + i) / static_cast<float>(sr);
                // Mix 65 Hz sub-bass (below LR4) + 1 kHz mid (above LR4)
                const float v = 0.18f * std::sin(2.0f * kPi * 65.0f * t) + 0.18f * std::sin(2.0f * kPi * 1000.0f * t);
                iL[static_cast<size_t>(i)] = v;
                iR[static_cast<size_t>(i)] = v * 0.5f;
            }
            engP->processStereoBlock(iL.data(), iR.data(), oL.data(), oR.data());
            for (int i = 0; i < 256; ++i) {
                if (!std::isfinite(oL[static_cast<size_t>(i)]) || !std::isfinite(oR[static_cast<size_t>(i)])) fin = false;
                if (b >= nBlks / 2) {
                    eIn  += 0.5 * (double(iL[static_cast<size_t>(i)]) * iL[static_cast<size_t>(i)] +
                                   double(iR[static_cast<size_t>(i)]) * iR[static_cast<size_t>(i)]);
                    eOut += 0.5 * (double(oL[static_cast<size_t>(i)]) * oL[static_cast<size_t>(i)] +
                                   double(oR[static_cast<size_t>(i)]) * oR[static_cast<size_t>(i)]);
                }
            }
        }
        const double gainDb = 10.0 * std::log10((eOut + 1e-20) / (eIn + 1e-20));
        CHECK(okPrep && fin && gainDb > -4.0 && gainDb < +4.0,
              "Multi-SR 14ch+PureTail @ %d Hz: prep=%d finite=%d relGain=%+.2f dB ([-4,+4])",
              sr, okPrep ? 1 : 0, fin ? 1 : 0, gainDb);
    }

    // 7. Acoustic Gates on Default Optimal Prototype (14ch D1 + StudioTail + Eq50/Bright50 + 0 dB + γ=0.50 + SoftGS)
    {
        auto engP = std::make_unique<SpatialEngine>();
        auto& eng = *engP;
        eng.prepare(48000);
        eng.prepareDevPrototype();
        SpatialParams p{};
        p.spatialEnabled = true;
        p.engineMode = EngineMode::WideStage3OA;
        p.roomProfile = RoomProfile::Ambient;
        p.latencyMode = LatencyMode::MusicBalanced;
        p.stretchMaxDeg = 90.0f;
        p.devProtoEnabled = true; // Factory optimal defaults!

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

        // +1.5 dB subtle-pan gate at 135 deg (< 2.2 dB -> zero mid-pan bulge!)
        {
            SpatialParams p15 = p;
            p15.stretchMaxDeg = 135.0f;
            eng.reset();
            eng.publishParams(p15);
            const float gR15 = std::pow(10.0f, -1.5f / 20.0f);
            const float sc15 = std::sqrt(2.0f / (1.0f + gR15 * gR15));
            double eL = 0.0, eR = 0.0;
            for (int b = 0; b < nBlocks; ++b) {
                for (int i = 0; i < 256; ++i) {
                    const float s = s1[static_cast<size_t>(b * 256 + i)] * sc15;
                    inL[static_cast<size_t>(i)] = s;
                    inR[static_cast<size_t>(i)] = s * gR15;
                }
                eng.processStereoBlock(inL.data(), inR.data(), outL.data(), outR.data());
                if (b >= 30) {
                    for (int i = 0; i < 256; ++i) {
                        eL += double(outL[static_cast<size_t>(i)]) * outL[static_cast<size_t>(i)];
                        eR += double(outR[static_cast<size_t>(i)]) * outR[static_cast<size_t>(i)];
                    }
                }
            }
            const float ild15 = static_cast<float>(10.0 * std::log10((eL + 1e-20) / (eR + 1e-20)));
            CHECK(ild15 > 0.8f && ild15 < 2.6f,
                  "Default 14ch Proto (pure angleEq=0) 135-deg +1.5 dB subtle-pan ILD = %+.2f dB ([0.8, 2.6])", ild15);
        }

        // 90-deg monotonic broadband (300..8000 Hz) pan ladder — tests full-res pinna shadow cleanly!
        auto makeBroadbandNoise = [&](int seedOffset) {
            std::mt19937 g(991 + seedOffset);
            std::vector<float> x(static_cast<size_t>(nTot), 0.0f);
            float lp = 0.0f, hpIn = 0.0f, hpOut = 0.0f;
            for (int i = 0; i < nTot; ++i) {
                const float w = norm(g);
                lp += 0.65f * (w - lp);           // ~8 kHz upper shelf
                hpOut = 0.96f * (hpOut + lp - hpIn); // ~300 Hz lower HPF
                hpIn = lp;
                x[static_cast<size_t>(i)] = hpOut * 0.22f;
            }
            return x;
        };
        const auto sBb = makeBroadbandNoise(3);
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
                    const float s = sBb[static_cast<size_t>(b * 256 + i)] * sc;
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
        const bool mono0 = (ilds[1] > ilds[0] + 1.2f) && (ilds[2] > ilds[1] + 1.5f) &&
                           (ilds[3] > ilds[2] + 1.5f) && (ilds[4] > ilds[3] + 0.5f) && (ilds[4] > 12.5f);
        CHECK(mono0, "Default 14ch Proto 90-deg Monotonic Broadband ILD = %.2f / %+.2f / %+.2f / %+.2f / %+.2f dB (>12.5)",
              ilds[0], ilds[1], ilds[2], ilds[3], ilds[4]);

        for (float stDeg : { 90.0f, 135.0f }) {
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
            const double minFootDb  = (stDeg < 100.0f) ? 11.0 : 9.5;
            CHECK(std::abs(dialBiasDb) < 1.0 && footIldDb > minFootDb,
                  "Default 14ch Proto %.0f-deg Dual Dialogue+Footstep: DialogueBias=%+.2f dB (<1.0), FootstepILD=%+.2f dB (>%.1f)",
                  stDeg, dialBiasDb, footIldDb, minFootDb);
        }
    }

    // 8. Exact OBR v2 Direct EQ Forensic Verification (RBJ High-Shelf 5500 Hz, +1.5 dB, Q = 0.8 @ 48 kHz)
    {
        DevDirect14Renderer dOff, dOn;
        CHECK(dOff.prepare(48000) && dOn.prepare(48000), "DevDirect14Renderer prepares for OBR v2 brightening forensic check");
        dOff.syncConfigRt(135.0f, 0.0f, 1, 1, /*obrBright=*/false);
        dOn.syncConfigRt(135.0f, 0.0f, 1, 1, /*obrBright=*/true);
        // Snap crossfade so Block-0 forensic impulse measures steady-state slot directly
        dOff.resetRtState();
        dOn.resetRtState();

        constexpr int kN = 1024;
        std::array<float, 256> z{}, imp{};
        imp[0] = 1.0f;
        std::vector<float> hOff(kN, 0.0f), hOn(kN, 0.0f), tmpR(256, 0.0f);
        for (int b = 0; b < 4; ++b) {
            const float* in7[7] = { (b == 0 ? imp.data() : z.data()), z.data(), z.data(), z.data(), z.data(), z.data(), z.data() };
            dOff.processBlockRt(in7, hOff.data() + b * 256, tmpR.data());
            dOn.processBlockRt(in7, hOn.data() + b * 256, tmpR.data());
        }
        RealFFT fft;
        fft.prepare(kN);
        std::vector<float> spOff(kN, 0.0f), spOn(kN, 0.0f);
        fft.forward(hOff.data(), spOff.data());
        fft.forward(hOn.data(), spOn.data());

        // Exact RBJ High-Shelf reference: f0=5500, G=+1.5 dB, Q=0.8 @ fs=48000
        const double A = std::pow(10.0, 1.5 / 40.0);
        const double w0 = 2.0 * double(kPi) * 5500.0 / 48000.0;
        const double cw = std::cos(w0), sw = std::sin(w0);
        const double al = sw / (2.0 * 0.8);
        const double tsa = 2.0 * std::sqrt(A) * al;
        const double a0 = (A + 1.0) - (A - 1.0) * cw + tsa;
        const double b0 = (A * ((A + 1.0) + (A - 1.0) * cw + tsa)) / a0;
        const double b1 = (-2.0 * A * ((A - 1.0) + (A + 1.0) * cw)) / a0;
        const double b2 = (A * ((A + 1.0) + (A - 1.0) * cw - tsa)) / a0;
        const double a1 = (2.0 * ((A - 1.0) - (A + 1.0) * cw)) / a0;
        const double a2 = ((A + 1.0) - (A - 1.0) * cw - tsa) / a0;

        double maxMagErrDb = 0.0, maxPhsErrDeg = 0.0;
        for (double fHz : { 500.0, 1000.0, 2000.0, 4000.0, 5500.0, 8000.0, 10000.0, 12000.0, 16000.0 }) {
            const int k = static_cast<int>(std::lround(fHz * kN / 48000.0));
            const double fBin = static_cast<double>(k) * 48000.0 / kN;
            const std::complex<double> cOff(spOff[2 * k], spOff[2 * k + 1]);
            const std::complex<double> cOn(spOn[2 * k], spOn[2 * k + 1]);
            const std::complex<double> meas = cOn / cOff;
            const std::complex<double> z1 = std::exp(std::complex<double>(0.0, -2.0 * double(kPi) * fBin / 48000.0));
            const std::complex<double> z2 = z1 * z1;
            const std::complex<double> ref = (b0 + b1 * z1 + b2 * z2) / (1.0 + a1 * z1 + a2 * z2);
            const double errDb = std::abs(20.0 * std::log10(std::abs(meas)) - 20.0 * std::log10(std::abs(ref)));
            const double errDeg = std::abs(std::arg(meas / ref)) * (180.0 / double(kPi));
            maxMagErrDb = std::max(maxMagErrDb, errDb);
            maxPhsErrDeg = std::max(maxPhsErrDeg, errDeg);
        }
        CHECK(maxMagErrDb < 0.03 && maxPhsErrDeg < 0.25,
              "OBR v2 Direct High-Shelf (5.5k +1.5dB Q=0.8) exact parity: maxMagErr=%.4f dB (<0.03), maxPhsErr=%.3f deg (<0.25)",
              maxMagErrDb, maxPhsErrDeg);
    }

    // 9. ITD-Decoupled Fractional-Delay Arbitrary-Angle Comb-Free Verification (midpoint 72.5 deg between 70 & 75 deg!)
    {
        DevDirect14Renderer d70, d725, d75;
        CHECK(d70.prepare(48000) && d725.prepare(48000) && d75.prepare(48000),
              "DevDirect14Renderer prepares for ITD-decoupled interpolation test");
        // For optimalSideDeg = 65: sideDeg(st) = 65 + ((st - 90)/45) * 25
        //   st =  99.0 deg -> sideDeg = 70.0 deg
        //   st = 103.5 deg -> sideDeg = 72.5 deg (exact midpoint between 70 & 75 deg!)
        //   st = 108.0 deg -> sideDeg = 75.0 deg
        d70.syncConfigRt(99.0f,   0.0f, 0, 0, true);  d70.resetRtState();
        d725.syncConfigRt(103.5f, 0.0f, 0, 0, true);  d725.resetRtState();
        d75.syncConfigRt(108.0f,  0.0f, 0, 0, true);  d75.resetRtState();

        auto captureSideStream = [](DevDirect14Renderer& ren, std::vector<float>& outL, std::vector<float>& outR) {
            constexpr int kN = 1024;
            outL.assign(kN, 0.0f);
            outR.assign(kN, 0.0f);
            std::array<float, 256> z{}, imp{};
            imp[0] = 1.0f;
            for (int b = 0; b < 4; ++b) {
                const float* in7[7] = { z.data(), z.data(), z.data(),
                                        (b == 0 ? imp.data() : z.data()),
                                        z.data(), z.data(), z.data() };
                ren.processBlockRt(in7, outL.data() + b * 256, outR.data() + b * 256);
            }
        };
        std::vector<float> l70, r70, l725, r725, l75, r75;
        captureSideStream(d70,  l70,  r70);
        captureSideStream(d725, l725, r725);
        captureSideStream(d75,  l75,  r75);

        RealFFT fft;
        fft.prepare(1024);
        auto bandPower10to15k = [&](const std::vector<float>& h) -> double {
            std::vector<float> sp(1024, 0.0f);
            fft.forward(h.data(), sp.data());
            const int kLo = static_cast<int>(std::ceil(10000.0 * 1024.0 / 48000.0));
            const int kHi = static_cast<int>(std::floor(15000.0 * 1024.0 / 48000.0));
            double p = 0.0;
            for (int k = kLo; k <= kHi; ++k) {
                const double re = sp[2 * k], im = sp[2 * k + 1];
                p += re * re + im * im;
            }
            return p / static_cast<double>(kHi - kLo + 1);
        };
        const double pFar70  = bandPower10to15k(r70);
        const double pFar725 = bandPower10to15k(r725);
        const double pFar75  = bandPower10to15k(r75);
        const double combDiffDb = 10.0 * std::log10((pFar725 + 1e-24) / (0.5 * (pFar70 + pFar75) + 1e-24));

        // Measure sub-sample bandlimited (150..2000 Hz) cross-correlation ITD at 72.5 deg
        std::vector<float> spL(1024, 0.0f), spR(1024, 0.0f), xSp(1024, 0.0f), xC(1024, 0.0f);
        fft.forward(l725.data(), spL.data());
        fft.forward(r725.data(), spR.data());
        for (int k = 3; k <= 43; ++k) {
            xSp[2 * k]     = spR[2 * k] * spL[2 * k] + spR[2 * k + 1] * spL[2 * k + 1];
            xSp[2 * k + 1] = spR[2 * k + 1] * spL[2 * k] - spR[2 * k] * spL[2 * k + 1];
        }
        fft.inverse(xSp.data(), xC.data());
        int bestLag = 0;
        float bestVal = -1e30f;
        for (int lag = 0; lag <= 64; ++lag) {
            if (xC[lag] > bestVal) { bestVal = xC[lag]; bestLag = lag; }
        }
        double subLag = static_cast<double>(bestLag);
        if (bestLag > 0 && bestLag < 64) {
            const double yM = xC[bestLag - 1], y0 = xC[bestLag], yP = xC[bestLag + 1];
            const double denom = yM - 2.0 * y0 + yP;
            if (std::abs(denom) > 1e-18) subLag += std::clamp(0.5 * (yM - yP) / denom, -0.5, 0.5);
        }
        const double measItdUs = subLag * (1e6 / 48000.0);
        const double expItdUs  = 0.5 * (double(ku100_d1_asset::kPhysItdSec[14]) + double(ku100_d1_asset::kPhysItdSec[15])) * 1e6;
        const double itdErrUs  = std::abs(measItdUs - expItdUs);
        CHECK(combDiffDb > -1.5 && itdErrUs < 15.0,
              "ITD-Decoupled 72.5-deg midpoint: Far 10-15kHz combDiff=%+.2f dB (>-1.5), ITD=%.1f us vs exp=%.1f us (err=%.1f us <15)",
              combDiffDb, measItdUs, expItdUs, itdErrUs);
    }

    // 10. Dry/Wet OBR Brightening Tail Consistency + Miki (1990) Physical Studio Decay Verification
    {
        Obr3OAPool pool;
        CHECK(pool.prepare(48000, 256) && pool.ensurePureTailPrepared(),
              "Obr3OAPool prepares all 3 physical PureTail decoders + BS.1770 analytic Gram");
        CHECK(pool.analyticLoudRef().valid, "Obr3OAPool analyticLoudRef is populated and valid");

        auto captureTail = [&](PureTailKind kind, std::vector<float>& outL, std::vector<float>& outR) {
            constexpr int kBlks = 40; // 10,240 samples (~213 ms)
            outL.assign(kBlks * 256, 0.0f);
            outR.assign(kBlks * 256, 0.0f);
            pool.clearAllPureTailStates();
            float sh0[16] = {};
            WideStage3OAUpmixer::computeHorizontalSH3(0.0f, sh0);
            std::array<std::array<float, 256>, 16> shBuf{};
            const float* ptrs[16] = {};
            for (int q = 0; q < 16; ++q) ptrs[q] = shBuf[q].data();
            for (int b = 0; b < kBlks; ++b) {
                for (int q = 0; q < 16; ++q) {
                    shBuf[q].fill(0.0f);
                    if (b == 0) shBuf[q][0] = sh0[q];
                }
                pool.decodePureTail(kind, ptrs, outL.data() + b * 256, outR.data() + b * 256, false);
            }
        };
        std::vector<float> brL, brR, natL, natR, stL, stR;
        captureTail(PureTailKind::ObrBright,      brL,  brR);
        captureTail(PureTailKind::ObrNatural,     natL, natR);
        captureTail(PureTailKind::StudioPhysical, stL,  stR);

        RealFFT fft8k;
        fft8k.prepare(8192);
        auto bandEnergy = [&](const std::vector<float>& hL, const std::vector<float>& hR,
                              int s0, int s1, double fLo, double fHi) -> double {
            std::vector<float> tL(8192, 0.0f), tR(8192, 0.0f), pL(8192, 0.0f), pR(8192, 0.0f);
            const int n = std::min(8192, std::max(0, s1 - s0));
            for (int i = 0; i < n; ++i) {
                tL[i] = hL[static_cast<size_t>(s0 + i)];
                tR[i] = hR[static_cast<size_t>(s0 + i)];
            }
            fft8k.forward(tL.data(), pL.data());
            fft8k.forward(tR.data(), pR.data());
            const int kLo = std::max(1, static_cast<int>(std::ceil(fLo * 8192.0 / 48000.0)));
            const int kHi = std::min(4095, static_cast<int>(std::floor(fHi * 8192.0 / 48000.0)));
            double e = 0.0;
            for (int k = kLo; k <= kHi; ++k) {
                e += double(pL[2 * k]) * pL[2 * k] + double(pL[2 * k + 1]) * pL[2 * k + 1]
                   + double(pR[2 * k]) * pR[2 * k] + double(pR[2 * k + 1]) * pR[2 * k + 1];
            }
            return std::max(e, 1e-24);
        };

        // 1. ObrBright vs ObrNatural: 6.5-9.0 kHz peak > +1.0 dB, midband 300-2000 Hz matched within 0.6 dB!
        const double brMid  = bandEnergy(brL,  brR,  176, 8192, 300.0, 2000.0);
        const double natMid = bandEnergy(natL, natR, 176, 8192, 300.0, 2000.0);
        const double br7k   = bandEnergy(brL,  brR,  176, 8192, 6500.0, 9000.0);
        const double nat7k  = bandEnergy(natL, natR, 176, 8192, 6500.0, 9000.0);
        const double midDiffDb = 10.0 * std::log10(brMid / natMid);
        const double peak7kDb  = 10.0 * std::log10(br7k / nat7k);
        CHECK(std::abs(midDiffDb) < 0.6 && peak7kDb > 1.0,
              "ObrBright vs ObrNatural tail: mid(300-2k) diff=%+.2f dB (<0.6), 7.6kHz peak=%+.2f dB (>+1.0)",
              midDiffDb, peak7kDb);

        // 2. StudioPhysical vs ObrNatural: Miki(1990) + ISO 9613-1 decays late tail (60-150 ms) >> early (4-15 ms) at 6-12 kHz!
        const double earlyRatioDb = 10.0 * std::log10(
            bandEnergy(stL, stR, 192, 720, 6000.0, 12000.0) /
            bandEnergy(natL, natR, 192, 720, 6000.0, 12000.0));
        const double lateRatioDb = 10.0 * std::log10(
            bandEnergy(stL, stR, 2880, 7200, 6000.0, 12000.0) /
            bandEnergy(natL, natR, 2880, 7200, 6000.0, 12000.0));
        const double timeDependentDropDb = earlyRatioDb - lateRatioDb;
        CHECK(earlyRatioDb > -5.0 && lateRatioDb < -12.0 && timeDependentDropDb > 8.0,
              "StudioPhysical Miki+ISO9613-1 6-12kHz decay: early(4-15ms)=%+.2f dB (>-5), late(60-150ms)=%+.2f dB (<-12), delta=%.2f dB (>8)",
              earlyRatioDb, lateRatioDb, timeDependentDropDb);

        // 3. Exact Algebraic OBR Flat De-Brightening (DirectFlat & AmbientFlat for Tunable OBR Baseline!)
        auto captureObr = [&](RoomProfile rp, bool flat, std::vector<float>& outL, std::vector<float>& outR) {
            constexpr int kBlks = 40;
            outL.assign(kBlks * 256, 0.0f);
            outR.assign(kBlks * 256, 0.0f);
            pool.clearAllStates();
            float sh0[16] = {};
            WideStage3OAUpmixer::computeHorizontalSH3(0.0f, sh0);
            std::array<std::array<float, 256>, 16> shBuf{};
            const float* ptrs[16] = {};
            for (int q = 0; q < 16; ++q) ptrs[q] = shBuf[q].data();
            for (int b = 0; b < kBlks; ++b) {
                for (int q = 0; q < 16; ++q) {
                    shBuf[q].fill(0.0f);
                    if (b == 0) shBuf[q][0] = sh0[q];
                }
                if (flat) pool.decode3OAFlat(rp, ptrs, outL.data() + b * 256, outR.data() + b * 256, false);
                else      pool.decode3OA(rp, ptrs, outL.data() + b * 256, outR.data() + b * 256, false);
            }
        };
        std::vector<float> dBrL, dBrR, dFlL, dFlR, aBrL, aBrR, aFlL, aFlR;
        captureObr(RoomProfile::Direct,  false, dBrL, dBrR);
        captureObr(RoomProfile::Direct,  true,  dFlL, dFlR);
        captureObr(RoomProfile::Ambient, false, aBrL, aBrR);
        captureObr(RoomProfile::Ambient, true,  aFlL, aFlR);

        const double dirMidDiff = 10.0 * std::log10(bandEnergy(dFlL, dFlR, 0, 512, 200.0, 1500.0) /
                                                    bandEnergy(dBrL, dBrR, 0, 512, 200.0, 1500.0));
        const double dirHfDrop  = 10.0 * std::log10(bandEnergy(dFlL, dFlR, 0, 512, 8000.0, 16000.0) /
                                                    bandEnergy(dBrL, dBrR, 0, 512, 8000.0, 16000.0));
        const double ambMidDiff = 10.0 * std::log10(bandEnergy(aFlL, aFlR, 0, 8192, 200.0, 1500.0) /
                                                    bandEnergy(aBrL, aBrR, 0, 8192, 200.0, 1500.0));
        const double ambHfDrop  = 10.0 * std::log10(bandEnergy(aFlL, aFlR, 0, 8192, 8000.0, 16000.0) /
                                                    bandEnergy(aBrL, aBrR, 0, 8192, 8000.0, 16000.0));
        CHECK(std::abs(dirMidDiff) < 0.08 && dirHfDrop < -1.25 && dirHfDrop > -1.75,
              "OBR DirectFlat algebraic inverse: mid(200-1.5k)=%+.3f dB (<0.08), HF(8-16k)=%+.2f dB ([-1.75,-1.25])",
              dirMidDiff, dirHfDrop);
        CHECK(std::abs(ambMidDiff) < 0.10 && ambHfDrop < -1.25 && ambHfDrop > -1.85,
              "OBR AmbientFlat algebraic inverse: mid(200-1.5k)=%+.3f dB (<0.10), HF(8-16k)=%+.2f dB ([-1.85,-1.25])",
              ambMidDiff, ambHfDrop);

        // 4. Live Tunable OBR Baseline transitions + Unified OBR Angle Equal-Loudness & Angle Equal-Brightness!
        auto engT = std::make_unique<SpatialEngine>();
        engT->prepare(48000);
        engT->prepareDevPrototype();
        SpatialParams pT{};
        pT.spatialEnabled = true;
        pT.engineMode = EngineMode::WideStage3OA;
        pT.roomProfile = RoomProfile::Ambient;
        pT.stretchMaxDeg = 135.0f;
        pT.devProtoEnabled = true;
        pT.devUseDirect14 = false;
        pT.devObrBright = true;
        pT.devHeightAmount = 0.00f;
        pT.devDirLiftDb = 0.0f;
        pT.devGamma = 0.50f;
        pT.devSoftGs = true;
        pT.devAngleEqLoud = 0;
        pT.devAngleEqBright = 0;
        pT.devAutoEqLoud = true;
        engT->publishParams(pT);

        // Verify exact analytical 0.00 dB auto-loudness at NEW factory OBR Baseline (0 dB / 0 deg / SoftGS ON),
        // positive trim when OBR Bright OFF, negative trim when dialing back legacy +2.0 dB / 2.4 deg / SoftGS OFF,
        // and non-zero physical OBR angle calibration (angleEqLoud=2, angleEqBright=1)!
        const double autoFactoryDb = DevDirect14Renderer::computeAnalyticalAutoEqDbRt(
            pool.analyticLoudRef(), pool.roomCal(RoomProfile::Ambient), RoomProfile::Ambient,
            false, 2, true, 135.0f, 0.0f, 0.0f, 0.50f, nullptr, 0.00f, true);
        const double autoFlatDb = DevDirect14Renderer::computeAnalyticalAutoEqDbRt(
            pool.analyticLoudRef(), pool.roomCal(RoomProfile::Ambient), RoomProfile::Ambient,
            false, 2, false, 135.0f, 0.0f, 0.0f, 0.50f, nullptr, 0.00f, true);
        const double autoLegacyDb = DevDirect14Renderer::computeAnalyticalAutoEqDbRt(
            pool.analyticLoudRef(), pool.roomCal(RoomProfile::Ambient), RoomProfile::Ambient,
            false, 2, true, 135.0f, 0.0f, 2.0f, 0.50f, nullptr, 0.20f, false);
        CHECK(std::abs(autoFactoryDb) < 1e-4 &&
              autoFlatDb > 0.05 && autoFlatDb < 1.2 &&
              autoLegacyDb < -0.25 && autoLegacyDb > -1.5,
              "Analytical BS.1770 auto-loudness on tunable OBR: newFactory=%+.5f dB (==0), flat=%+.2f dB, legacy+2dB=%+.2f dB",
              autoFactoryDb, autoFlatDb, autoLegacyDb);

        // Verify first-principles OBR angle calibration physics (computeObrAngleCalibration) across Ambient & Direct!
        const UnifiedAngleCal calObrAmb = computeObrAngleCalibration(
            pool.analyticLoudRef(), obrAnalyticGramIndex(RoomProfile::Ambient, false),
            135.0f, pool.roomCal(RoomProfile::Ambient).autoSideDeg, 0.0f, 0.0f, false, 2, 1);
        const UnifiedAngleCal calObrDir = computeObrAngleCalibration(
            pool.analyticLoudRef(), obrAnalyticGramIndex(RoomProfile::Direct, false),
            135.0f, pool.roomCal(RoomProfile::Direct).autoSideDeg, 0.0f, 0.0f, false, 2, 1);
        const double autoObrEqLoudDb = DevDirect14Renderer::computeAnalyticalAutoEqDbRt(
            pool.analyticLoudRef(), pool.roomCal(RoomProfile::Ambient), RoomProfile::Ambient,
            false, 2, true, 135.0f, 0.0f, 0.0f, 0.50f, nullptr, 0.00f, true,
            calObrAmb.streamGain.data(), calObrAmb.rearBrightAlpha);
        CHECK(calObrAmb.hasNonUnityGain && calObrDir.hasNonUnityGain &&
              calObrAmb.streamGain[0] == 1.0f &&
              calObrAmb.streamGain[1] < 0.99f && calObrAmb.streamGain[1] > 0.70f &&
              calObrDir.rearBrightDb > 0.3f && calObrDir.rearBrightDb <= 3.0f &&
              std::isfinite(autoObrEqLoudDb) && std::abs(autoObrEqLoudDb) < 2.0,
              "Unified OBR angle calibration: Amb gMid=%.3f gSide=%.3f gRear=%.3f br=+%.2fdB | Dir br=+%.2fdB | autoEq=%+.2fdB",
              calObrAmb.streamGain[1], calObrAmb.streamGain[3], calObrAmb.streamGain[5],
              calObrAmb.rearBrightDb, calObrDir.rearBrightDb, autoObrEqLoudDb);

        // Verify live OBR angleEqLoud (0->1->2->0), angleEqBright (0->1->0), OBR Bright<->Flat, height, & OBR<->14ch
        // transitions are 100% clickless with 0 RT heap allocations!
        std::vector<float> iL(256), iR(256), oL(256), oR(256);
        float maxStep = 0.0f, prevL = 0.0f, prevR = 0.0f;
        bool allFin = true;
        {
            ScopedForbidRtAlloc guard;
            for (int b = 0; b < 120; ++b) {
                if (b == 15) { pT.devAngleEqLoud = 1; engT->publishParams(pT); }
                if (b == 25) { pT.devAngleEqLoud = 2; pT.devAngleEqBright = 1; engT->publishParams(pT); }
                if (b == 40) { pT.devObrBright = false; engT->publishParams(pT); }          // OBR Bright -> OBR Flat
                if (b == 55) { pT.devHeightAmount = 0.20f; pT.devDirLiftDb = 2.0f; pT.devSoftGs = false; engT->publishParams(pT); }
                if (b == 70) { pT.devUseDirect14 = true; engT->publishParams(pT); }         // OBR Flat (with angleEq) -> 14ch
                if (b == 85) { pT.devUseDirect14 = false; pT.devObrBright = false; engT->publishParams(pT); } // 14ch -> OBR Flat
                if (b == 100){ pT.devObrBright = true; pT.devHeightAmount = 0.00f; pT.devDirLiftDb = 0.0f;
                               pT.devSoftGs = true; pT.devAngleEqLoud = 0; pT.devAngleEqBright = 0; engT->publishParams(pT); }
                for (int i = 0; i < 256; ++i) {
                    const double t = static_cast<double>(b * 256 + i) / 48000.0;
                    iL[i] = static_cast<float>(0.22 * std::sin(2.0 * 3.14159265358979323846 * 440.0 * t));
                    iR[i] = static_cast<float>(0.18 * std::sin(2.0 * 3.14159265358979323846 * 660.0 * t));
                }
                engT->processStereoBlock(iL.data(), iR.data(), oL.data(), oR.data());
                for (int i = 0; i < 256; ++i) {
                    if (!std::isfinite(oL[i]) || !std::isfinite(oR[i])) allFin = false;
                    if (b > 5) {
                        maxStep = std::max(maxStep, std::max(std::abs(oL[i] - prevL), std::abs(oR[i] - prevR)));
                    }
                    prevL = oL[i]; prevR = oR[i];
                }
            }
        }
        CHECK(allFin && maxStep < 0.08f,
              "Live OBR AngleCal + Bright<->Flat<->14ch & height sweep clickless (0 RT allocs): finite=%d maxStep=%.4f (<0.08)",
              allFin ? 1 : 0, maxStep);
    }
}
