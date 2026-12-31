#include "dsp_test_common.h"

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
        p.heightAmount = 0.20f;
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
        p.heightAmount = 0.25f;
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
        p.heightAmount = 0.20f;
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
