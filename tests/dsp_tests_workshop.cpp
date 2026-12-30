#include "dsp_test_common.h"

using namespace spatial;

void testWorkshopOffBitExactInvariance() {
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
void testWorkshopSecuritySandboxAndLimiter() {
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
void testWorkshopZeroRtAllocAndEndurance() {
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
void testWorkshopPresetsRotationAndPasteExtractor() {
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
void testWorkshopBlindAiPromptsAndRedTeamRegressions() {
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
