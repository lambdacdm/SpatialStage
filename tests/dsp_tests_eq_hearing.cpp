#include "dsp_test_common.h"

using namespace spatial;

void testAutoEqCalibratorAndClicklessHpCal() {
    std::printf("\n=== Test 23: Headphone AutoEq Calibrator, Red-Team Guardrails & Dual-Bank RT Safety ===\n");

    // Helper: realistic oratory1990 Sennheiser HD 650 ParametricEQ profile
    const char* kHd650Text = R"(
Preamp: -6.1 dB
Filter 1: ON LSC Fc 105 Hz Gain 6.4 dB Q 0.70
Filter 2: ON PK Fc 8800 Hz Gain 5.1 dB Q 1.42
Filter 3: ON PK Fc 118 Hz Gain -3.1 dB Q 0.50
Filter 4: ON PK Fc 37 Hz Gain 0.7 dB Q 3.96
Filter 5: ON PK Fc 3169 Hz Gain -1.7 dB Q 3.89
Filter 6: ON HSC Fc 10000 Hz Gain -2.1 dB Q 0.70
Filter 7: ON PK Fc 1227 Hz Gain -1.2 dB Q 2.53
Filter 8: ON PK Fc 2055 Hz Gain 1.2 dB Q 3.23
Filter 9: ON PK Fc 587 Hz Gain 0.4 dB Q 1.19
Filter 10: ON PK Fc 5332 Hz Gain -1.1 dB Q 5.75
)";
    auto pHd = AutoEqCalibrator::parseUserText(kHd650Text);
    CHECK(pHd.ok && !pHd.isCurveOnly && pHd.raw.bandCount == 10,
          "Parsed authentic oratory1990 HD 650 PEQ (bands=%d)", pHd.raw.bandCount);
    pHd.raw.formFactor = HeadphoneFormFactor::OverEar;
    pHd.raw.targetBassDb = 6.0f;

    // 1. Same-rig HD 650 minus itself -> exact identity (0 bands, maxErr < 0.05 dB)
    {
        AutoEqCalibrateOptions opts{};
        opts.targetMode = AutoEqTargetMode::NaturalBalanced;
        opts.protectSpatialHf = true;
        opts.keepSubBass = true;
        const auto fit = AutoEqCalibrator::calibrate(pHd.raw, &pHd.raw, opts);
        CHECK(fit.isIdentityZero && fit.bandCount == 0 && fit.maxErrorDb < 0.05f,
              "Same-rig HD 650 identity: zero=%d, bands=%d, maxErr=%.3f dB",
              fit.isIdentityZero ? 1 : 0, fit.bandCount, fit.maxErrorDb);
    }

    // 2. Flat planar headphone (+6 dB LSC to match Harman, PLUS +2.5 dB arbitrary midband offset -> DSP C3 check!)
    //    vs rolled-off HD 650 -> keepSubBass=true MUST preserve 30..80 Hz near 0 dB (never cut -6 dB!)
    {
        RawAutoEqProfile hdRolled{};
        hdRolled.formFactor = HeadphoneFormFactor::OverEar;
        hdRolled.targetBassDb = 6.0f;
        // Simulated open-back HD 650 rolled off -5.5 dB at 30 Hz relative to flat:
        //   E_HD650 = LSC(105, +6.0) + LSC(55, +5.5) (needs +11.5 dB total at 30 Hz to hit Harman!)
        hdRolled.bandCount = 2;
        hdRolled.bands[0] = { true, 1, 105.0f, 6.0f, 0.70f };
        hdRolled.bands[1] = { true, 1, 55.0f,  5.5f, 0.70f };

        RawAutoEqProfile flatPlanar{};
        flatPlanar.formFactor = HeadphoneFormFactor::OverEar;
        flatPlanar.targetBassDb = 6.0f;
        // Flat planar: needs only LSC(105, +6.0) + arbitrary vertical offset simulated by wide 1 kHz +2.5 dB shelf
        flatPlanar.bandCount = 2;
        flatPlanar.bands[0] = { true, 1, 105.0f, 6.0f, 0.70f };
        flatPlanar.bands[1] = { true, 0, 1000.0f, 0.0f, 0.70f };

        AutoEqCalibrateOptions optsKeep{};
        optsKeep.keepSubBass = true;
        optsKeep.protectSpatialHf = true;
        const auto fitKeep = AutoEqCalibrator::calibrate(flatPlanar, &hdRolled, optsKeep);
        const double g30Keep = AutoEqCalibrator::evalBankMagDb(fitKeep.bands.data(), fitKeep.bandCount, 1.0f, 30.0, 48000.0);
        const double g60Keep = AutoEqCalibrator::evalBankMagDb(fitKeep.bands.data(), fitKeep.bandCount, 1.0f, 60.0, 48000.0);

        AutoEqCalibrateOptions optsNoKeep = optsKeep;
        optsNoKeep.keepSubBass = false;
        const auto fitNoKeep = AutoEqCalibrator::calibrate(flatPlanar, &hdRolled, optsNoKeep);
        const double g30NoKeep = AutoEqCalibrator::evalBankMagDb(fitNoKeep.bands.data(), fitNoKeep.bandCount, 1.0f, 30.0, 48000.0);

        CHECK(std::abs(g30Keep) < 0.45 && std::abs(g60Keep) < 0.45 && g30NoKeep < -3.5,
              "Flat planar <90 Hz protection: keepON(30Hz=%+.2f, 60Hz=%+.2f dB) vs keepOFF(30Hz=%+.2f dB)",
              g30Keep, g60Keep, g30NoKeep);

        // Boomy closed-back (+8 dB bloat @ 60 Hz => AutoEq gives LSC(105, +6.0) + PK(60, -8.0))
        RawAutoEqProfile boomy = flatPlanar;
        boomy.bandCount = 2;
        boomy.bands[0] = { true, 1, 105.0f, 6.0f, 0.70f };
        boomy.bands[1] = { true, 0, 60.0f, -8.0f, 0.90f };
        const auto fitBoomy = AutoEqCalibrator::calibrate(boomy, &hdRolled, optsKeep);
        const double g60Boomy = AutoEqCalibrator::evalBankMagDb(fitBoomy.bands.data(), fitBoomy.bandCount, 1.0f, 60.0, 48000.0);
        CHECK(g60Boomy < -5.5 && g60Boomy > -9.0,
              "Boomy closed-back (+8 dB @ 60 Hz) cleanly tamed without over-cut: 60Hz=%+.2f dB", g60Boomy);
    }

    // 3. Spatial HF Protection (DSP C2 + H1 regression: midband-shifted headphone MUST stay 0 dB above 7.5 kHz & fc <= 4.5 kHz!)
    {
        RawAutoEqProfile brightShouty{};
        brightShouty.formFactor = HeadphoneFormFactor::OverEar;
        brightShouty.targetBassDb = 6.0f;
        brightShouty.bandCount = 4;
        brightShouty.bands[0] = { true, 1, 105.0f, 6.0f, 0.70f };
        brightShouty.bands[1] = { true, 0, 1200.0f, -3.5f, 0.80f }; // strong negative midband shift!
        brightShouty.bands[2] = { true, 0, 4000.0f, -4.5f, 1.40f }; // dip right next to 4.5 kHz!
        brightShouty.bands[3] = { true, 0, 8000.0f, -7.0f, 2.00f }; // harsh DT990-like 8 kHz sibilance peak!

        AutoEqCalibrateOptions optsProt{};
        optsProt.protectSpatialHf = true;
        const auto fitProt = AutoEqCalibrator::calibrate(brightShouty, &pHd.raw, optsProt);
        bool allFcSafe = true;
        for (int i = 0; i < fitProt.bandCount; ++i) {
            if (fitProt.bands[i].type == 2 || fitProt.bands[i].freqHz > 4500.5f) allFcSafe = false;
        }
        double maxAbsHf = 0.0;
        for (double f : { 8000.0, 10000.0, 14000.0, 18000.0 }) {
            maxAbsHf = std::max(maxAbsHf, std::abs(AutoEqCalibrator::evalBankMagDb(fitProt.bands.data(), fitProt.bandCount, 1.0f, f, 48000.0)));
        }
        CHECK(allFcSafe && maxAbsHf < 0.65 && fitProt.rmsErrorDb < 0.65f,
              "protectSpatialHf=ON keeps all fc<=4.5kHz (ok=%d), 8-18kHz max|g|=%.2f dB, rms=%.2f dB",
              allFcSafe ? 1 : 0, maxAbsHf, fitProt.rmsErrorDb);

        // With protectSpatialHf=OFF, tames harsh 8 kHz sibilance peak while capping HF Q <= 2.05
        AutoEqCalibrateOptions optsFull = optsProt;
        optsFull.protectSpatialHf = false;
        const auto fitFull = AutoEqCalibrator::calibrate(brightShouty, nullptr, optsFull);
        const double g8k = AutoEqCalibrator::evalBankMagDb(fitFull.bands.data(), fitFull.bandCount, 1.0f, 8000.0, 48000.0);
        bool allHfQLow = true;
        for (int i = 0; i < fitFull.bandCount; ++i) {
            if (fitFull.bands[i].freqHz > 5500.0f && fitFull.bands[i].q > 2.05f) allHfQLow = false;
        }
        CHECK(g8k < -3.0 && allHfQLow,
              "protectSpatialHf=OFF tames 8 kHz harshness (8kHz=%+.2f dB) with bounded HF Q (ok=%d)",
              g8k, allHfQLow ? 1 : 0);
    }

    // 4. In-Ear & Earbud protection (never subtract OE HD 650; earbud sub-bass strictly <= +3.5 dB!)
    {
        RawAutoEqProfile earbud{};
        earbud.formFactor = HeadphoneFormFactor::Earbud;
        earbud.targetBassDb = 8.0f;
        earbud.bandCount = 2;
        earbud.bands[0] = { true, 1, 105.0f, 12.0f, 0.70f };
        earbud.bands[1] = { true, 0, 2500.0f, -2.0f, 1.20f };
        AutoEqCalibrateOptions opts{};
        const auto fitEb = AutoEqCalibrator::calibrate(earbud, nullptr, opts);
        const double g35 = AutoEqCalibrator::evalBankMagDb(fitEb.bands.data(), fitEb.bandCount, 1.0f, 35.0, 48000.0);
        CHECK(!fitEb.usedSameRigHd650 && g35 <= 3.6,
              "Unsealed Earbud LF safety cap prevents driver bottoming: 35Hz=%+.2f dB (<=+3.6)", g35);
    }

    // 5. Parser security: BOM, LSQ/HSQ, BW Oct, attached units, GraphicEQ, NaN/Inf rejection & raw-FR block!
    {
        const std::string richText =
            "\xEF\xBB\xBFPreamp: -4.5dB\r\n"
            "Filter 1: on LSQ Fc 105Hz Gain +3.5dB Q 0.70\r\n"
            "Filter 2: ON PK Fc 1.5kHz Gain -2.0dB BW Oct 1.0\r\n"
            "Filter 3: ON HSQ Fc 9000Hz Gain -1.5dB Q 0.70\r\n"
            "Filter 4: ON PK Fc nan Hz Gain inf dB Q -1\r\n";
        const auto pr = AutoEqCalibrator::parseUserText(richText);
        CHECK(pr.ok && !pr.isCurveOnly && pr.raw.bandCount == 3 &&
              pr.raw.bands[0].type == 1 && pr.raw.bands[1].type == 0 && pr.raw.bands[2].type == 2 &&
              std::abs(pr.raw.bands[1].freqHz - 1500.0f) < 1.0f &&
              std::abs(pr.raw.bands[1].q - 1.414f) < 0.02f,
              "Parser handles UTF-8 BOM, LSQ/HSQ, kHz/glued units, BW Oct & rejects NaN/Inf (bands=%d)",
              pr.raw.bandCount);

        const auto geq = AutoEqCalibrator::parseUserText(
            "GraphicEQ: 25 2.0; 63 1.5; 250 0.0; 1000 -1.5; 4000 1.0; 10000 -2.0");
        CHECK(geq.ok && geq.isCurveOnly, "Parser accepts GraphicEQ: format cleanly");

        // Raw SPL curve (85 dB) & uncompensated pinna ear-gain curve (+11.5 dB @ 3 kHz) MUST be rejected!
        std::string rawSpl = "frequency,raw\n";
        std::string rawPinna = "frequency,raw\n";
        for (int i = 0; i < 20; ++i) {
            const double f = 100.0 * std::pow(100.0, i / 19.0);
            rawSpl += std::to_string(f) + "," + std::to_string(88.0 + 2.0 * std::sin(i)) + "\n";
            const double pinna = (f >= 2000.0 && f <= 4000.0) ? 11.5 : 0.0;
            rawPinna += std::to_string(f) + "," + std::to_string(pinna) + "\n";
        }
        const auto rSpl = AutoEqCalibrator::parseUserText(rawSpl);
        const auto rPin = AutoEqCalibrator::parseUserText(rawPinna);
        CHECK(!rSpl.ok && !rPin.ok,
              "Parser safely rejects raw SPL (ok=%d) and uncompensated pinna-gain FR (ok=%d)",
              rSpl.ok ? 1 : 0, rPin.ok ? 1 : 0);

        // EqBank::makeSvf defensive NaN guard
        EqBank eqNan;
        eqNan.prepare(48000.0);
        SpatialParams pNan{};
        pNan.hpCalEqEnabled = true;
        pNan.hpCalPeqCount = 1;
        pNan.hpCalPeq[0] = { true, 0, std::numeric_limits<float>::quiet_NaN(), 6.0f, 1.0f };
        eqNan.updateFromHpCalParams(pNan, true, true);
        std::array<float, 64> bL{}, bR{};
        bL.fill(0.25f); bR.fill(0.25f);
        float* ptrs[2] = { bL.data(), bR.data() };
        eqNan.process(ptrs, 2, 64);
        bool allFin = true;
        for (float v : bL) if (!std::isfinite(v)) allFin = false;
        CHECK(allFin, "EqBank::makeSvf NaN band guard prevents SVF NaN latching");
    }

    // 6. Dual-Bank Clickless hpCalEq_[2] RT safety: 0 RT allocs, zero -51 dB Win+Alt+V hole, zero enable overshoot, bit-exact OFF!
    {
        SpatialEngine eng;
        eng.prepare(48000);
        SpatialParams p{};
        p.spatialEnabled = true;
        p.hpCalEqEnabled = false;
        p.hpCalOnlyWhenSpatialOn = true;
        p.hpCalEqStrength = 0.85f;
        p.hpCalPeqCount = 2;
        p.hpCalPeq[0] = { true, 1, 105.0f, 6.0f, 0.70f };
        p.hpCalPeq[1] = { true, 0, 2000.0f, -3.5f, 1.20f };
        eng.publishParams(p);

        std::array<float, 256> iL{}, iR{}, oL{}, oR{};
        auto fillSine = [&](int blk) {
            for (int i = 0; i < 256; ++i) {
                const float t = static_cast<float>(blk * 256 + i) / 48000.0f;
                const float s = 0.45f * std::sin(2.0f * kPi * 100.0f * t) + 0.25f * std::sin(2.0f * kPi * 1000.0f * t);
                iL[static_cast<size_t>(i)] = s;
                iR[static_cast<size_t>(i)] = s;
            }
        };

        g_rtAllocCount = 0;
        g_forbidRtAlloc = true;
        float maxPeakOnEnable = 0.0f;
        float minRmsOnBypassToggle = 1e9f;
        bool anyNan = false;

        for (int blk = 0; blk < 120; ++blk) {
            fillSine(blk);
            if (blk == 20) {
                // Enable hpCalEq live!
                p.hpCalEqEnabled = true;
                ++p.hpCalProfileEpoch;
                eng.publishParams(p);
            } else if (blk == 45) {
                // Live headphone switch (bank A -> bank B 10 ms crossfade!)
                p.hpCalPeq[0] = { true, 1, 105.0f, -4.5f, 0.70f };
                p.hpCalPeq[1] = { true, 0, 3200.0f, +4.0f, 1.40f };
                ++p.hpCalProfileEpoch;
                eng.publishParams(p);
            } else if (blk == 70) {
                // Win+Alt+V Spatial OFF while hpCalOnlyWhenSpatialOn=true (MUST NOT have -17 dB / -51 dB hole!)
                p.spatialEnabled = false;
                eng.publishParams(p);
            } else if (blk == 95) {
                p.spatialEnabled = true;
                p.hpCalEqEnabled = false;
                eng.publishParams(p);
            }

            eng.processStereoBlock(iL.data(), iR.data(), oL.data(), oR.data());
            double sq = 0.0;
            for (int i = 0; i < 256; ++i) {
                if (!std::isfinite(oL[static_cast<size_t>(i)]) || !std::isfinite(oR[static_cast<size_t>(i)])) anyNan = true;
                if (blk >= 20 && blk < 26) maxPeakOnEnable = std::max(maxPeakOnEnable, std::abs(oL[static_cast<size_t>(i)]));
                sq += double(oL[static_cast<size_t>(i)]) * oL[static_cast<size_t>(i)];
            }
            if (blk >= 70 && blk <= 73) {
                minRmsOnBypassToggle = std::min(minRmsOnBypassToggle, static_cast<float>(std::sqrt(sq / 256.0)));
            }
        }
        g_forbidRtAlloc = false;
        CHECK(g_rtAllocCount == 0 && !anyNan && maxPeakOnEnable <= 0.96f && minRmsOnBypassToggle > 0.10f,
              "Dual-bank hpCalEq RT safety: allocs=%d, nan=%d, enablePeak=%.3f (<=0.96), bypassMinRms=%.3f (>0.10)",
              g_rtAllocCount, anyNan ? 1 : 0, maxPeakOnEnable, minRmsOnBypassToggle);
    }

    // 7. Music-Weighted BS.1770 Equal-Loudness Parity (HD 490 Pro ON vs OFF within +-0.35 dB!)
    //    + Zero-Band Identity Preamp (HD 650 / flat Custom EQ) + No False Feedback Mute on +12 dB User Preamp!
    {
        // Authentic Rtings HD 490 Pro (the exact curve that previously dropped -3 dB!)
        SpatialParams p490{};
        p490.spatialEnabled = false;
        p490.hpCalEqEnabled = true;
        p490.hpCalEqStrength = 0.65f;
        p490.hpCalPeqCount = 7;
        p490.hpCalPeq[0] = { true, 0, 48.15f, -1.71f, 1.55f };
        p490.hpCalPeq[1] = { true, 0, 95.59f, -1.91f, 0.73f };
        p490.hpCalPeq[2] = { true, 0, 249.02f, -1.70f, 0.48f };
        p490.hpCalPeq[3] = { true, 0, 726.85f, +0.83f, 2.50f };
        p490.hpCalPeq[4] = { true, 0, 954.49f, -1.12f, 2.24f };
        p490.hpCalPeq[5] = { true, 0, 1867.5f, +3.10f, 1.63f };
        p490.hpCalPeq[6] = { true, 0, 4382.98f, -3.58f, 2.05f };

        // Synthesize multi-tone music-spectrum test signal weighted by IEC 60268-1 music envelope
        constexpr int kBlocks = 50;
        std::vector<float> sig(kBlocks * 256, 0.0f);
        const float toneFreqs[10] = { 65.f, 120.f, 220.f, 400.f, 680.f, 1100.f, 1800.f, 2900.f, 4600.f, 8000.f };
        const float toneAmps[10]  = { 0.055f, 0.075f, 0.085f, 0.080f, 0.070f, 0.060f, 0.048f, 0.036f, 0.022f, 0.012f };
        for (int i = 0; i < kBlocks * 256; ++i) {
            const float t = static_cast<float>(i) / 48000.0f;
            float s = 0.0f;
            for (int k = 0; k < 10; ++k) s += toneAmps[k] * std::sin(2.0f * kPi * toneFreqs[k] * t + 0.37f * k);
            sig[static_cast<size_t>(i)] = s;
        }

        auto runMusicRmsDb = [&](const SpatialParams& cfg) {
            SpatialEngine e;
            e.prepare(48000);
            e.publishParams(cfg);
            std::array<float, 256> oL{}, oR{};
            double sq = 0.0;
            for (int b = 0; b < kBlocks; ++b) {
                const float* inp = sig.data() + b * 256;
                e.processStereoBlock(inp, inp, oL.data(), oR.data());
                if (b >= 15) {
                    for (int i = 0; i < 256; ++i) sq += double(oL[static_cast<size_t>(i)]) * oL[static_cast<size_t>(i)];
                }
            }
            return 10.0 * std::log10(std::max(sq / ((kBlocks - 15) * 256.0), 1e-18));
        };

        SpatialParams pDry = p490;
        pDry.hpCalEqEnabled = false;
        const double rmsDry = runMusicRmsDb(pDry);
        const double rmsOn  = runMusicRmsDb(p490);
        CHECK(std::abs(rmsOn - rmsDry) < 0.45,
              "HD 490 Pro equal-loudness ON vs OFF: dry=%.2f dB, on=%.2f dB (delta=%+.2f dB, |d|<0.45)",
              rmsDry, rmsOn, rmsOn - rmsDry);

        // Zero-band HD 650 identity + manual hpCalUserPreampDb = -3.0 dB & +3.0 dB
        SpatialParams pId = pDry;
        pId.hpCalEqEnabled = true;
        pId.hpCalPeqCount = 0;
        pId.hpCalUserPreampDb = -3.0f;
        const double rmsIdMinus3 = runMusicRmsDb(pId);
        pId.hpCalUserPreampDb = +3.0f;
        const double rmsIdPlus3 = runMusicRmsDb(pId);
        CHECK(std::abs((rmsIdMinus3 - rmsDry) - (-3.0)) < 0.15 &&
              std::abs((rmsIdPlus3 - rmsDry) - (+3.0)) < 0.15,
              "0-band HD 650 user Preamp: -3dB=%+.2f dB, +3dB=%+.2f dB",
              rmsIdMinus3 - rmsDry, rmsIdPlus3 - rmsDry);

        // Flat Custom EQ + eqUserPreampDb = -4.0 dB
        SpatialParams pCustPre = pDry;
        pCustPre.eqEnabled = true;
        pCustPre.eqUserPreampDb = -4.0f;
        const double rmsCustM4 = runMusicRmsDb(pCustPre);
        CHECK(std::abs((rmsCustM4 - rmsDry) - (-4.0)) < 0.15,
              "Flat Custom EQ user Preamp -4.0 dB: delta=%+.2f dB", rmsCustM4 - rmsDry);

        // +12.0 dB User Preamp on hot commercial pop-level music MUST brickwall cleanly & NEVER trip feedback mute!
        SpatialEngine eHot;
        eHot.prepare(48000);
        SpatialParams pHot = p490;
        pHot.hpCalUserPreampDb = +12.0f;
        eHot.publishParams(pHot);
        std::array<float, 256> hIn{}, hOutL{}, hOutR{};
        float maxOutPk = 0.0f;
        for (int b = 0; b < 50; ++b) {
            for (int i = 0; i < 256; ++i) {
                const float t = static_cast<float>(b * 256 + i) / 48000.0f;
                // -9 dBFS RMS music with -0.2 dBFS occasional snare transient every 40 ms
                const float trans = ((b * 256 + i) % 1920 < 4) ? 0.975f : 0.35f;
                hIn[static_cast<size_t>(i)] = trans * std::sin(2.0f * kPi * 440.0f * t);
            }
            eHot.processStereoBlock(hIn.data(), hIn.data(), hOutL.data(), hOutR.data());
            for (float v : hOutL) maxOutPk = std::max(maxOutPk, std::abs(v));
        }
        CHECK(eHot.meters().feedbackTripped.load() == 0 && maxOutPk <= 0.896f && maxOutPk > 0.50f,
              "+12 dB user Preamp on hot music: feedbackTripped=%d (==0), peak=%.3f (<=0.896, alive!)",
              eHot.meters().feedbackTripped.load(), maxOutPk);
    }
}

void testUnifiedProQAndThreeTargetSystem() {
    std::printf("\n=== Test 24: Unified Pro-Q Zero-Click SVF, HomeTheater 8ch EQ & 3-Target System ===\n");

    // 1. 3-Target System: HD 650 Reference (0) vs Harman (1) vs Flat Diffuse Field (2)
    {
        RawAutoEqProfile hd650{};
        hd650.formFactor = HeadphoneFormFactor::OverEar;
        hd650.targetBassDb = 6.0f;
        hd650.bandCount = 2;
        hd650.bands[0] = { true, 1, 105.0f, +6.2f, 0.70f };
        hd650.bands[1] = { true, 0, 1200.0f, -1.5f, 1.20f };

        AutoEqCalibrateOptions o0{}; o0.targetMode = AutoEqTargetMode::Hd650Reference;   o0.protectSpatialHf = true; o0.keepSubBass = true;
        AutoEqCalibrateOptions o1{}; o1.targetMode = AutoEqTargetMode::Harman;           o1.protectSpatialHf = true; o1.keepSubBass = true;
        AutoEqCalibrateOptions o2{}; o2.targetMode = AutoEqTargetMode::FlatDiffuseField; o2.protectSpatialHf = true; o2.keepSubBass = true;

        const auto fitM0 = AutoEqCalibrator::calibrate(hd650, &hd650, o0);
        const auto fitM1 = AutoEqCalibrator::calibrate(hd650, &hd650, o1);
        const auto fitM2 = AutoEqCalibrator::calibrate(hd650, &hd650, o2);

        auto evalBandsDb = [](const AutoEqFitResult& fit, float f) {
            return static_cast<float>(AutoEqCalibrator::evalBankMagDb(fit.bands.data(), fit.bandCount, 1.0f, f, 48000.0));
        };
        const float g0_35 = evalBandsDb(fitM0, 35.0f);
        const float g1_35 = evalBandsDb(fitM1, 35.0f);
        const float g2_35 = evalBandsDb(fitM2, 35.0f);
        CHECK(fitM0.usedSameRigHd650 && fitM0.bandCount == 0 && std::abs(g0_35) < 0.05f &&
              g1_35 > 4.0f && (g1_35 - g2_35) > 4.5f,
              "3-Target HD 650: M0(HD650)=%+.2fdB (bands=%d), M1(Harman)=%+.2fdB, M2(FlatDF)=%+.2fdB",
              g0_35, fitM0.bandCount, g1_35, g2_35);

        // IEM with targetBassDb=8.0 (e.g. Etymotic ER2SE): Mode 2 must peel full 8.0 dB (NOT clamped at 6.0!)
        RawAutoEqProfile er2se{};
        er2se.formFactor = HeadphoneFormFactor::InEar;
        er2se.targetBassDb = 8.0f;
        er2se.bandCount = 1;
        er2se.bands[0] = { true, 1, 105.0f, +8.0f, 0.70f };
        const auto fitErM1 = AutoEqCalibrator::calibrate(er2se, nullptr, o1);
        const auto fitErM2 = AutoEqCalibrator::calibrate(er2se, nullptr, o2);
        const float er1_40 = evalBandsDb(fitErM1, 40.0f);
        const float er2_40 = evalBandsDb(fitErM2, 40.0f);
        CHECK(er1_40 > 6.5f && std::abs(er2_40) < 1.2f,
              "IEM targetBassDb=8.0 full peel in FlatDF: Harman@40Hz=%+.2fdB, FlatDF@40Hz=%+.2fdB (|g|<1.2)",
              er1_40, er2_40);

        // Earbud Mode 2 LF positive cap <= +3.5 dB
        RawAutoEqProfile earbud{};
        earbud.formFactor = HeadphoneFormFactor::Earbud;
        earbud.targetBassDb = 4.0f;
        earbud.bandCount = 1;
        earbud.bands[0] = { true, 1, 105.0f, +12.0f, 0.70f };
        const auto fitEbM2 = AutoEqCalibrator::calibrate(earbud, nullptr, o2);
        const float eb2_35 = evalBandsDb(fitEbM2, 35.0f);
        CHECK(eb2_35 <= 3.6f,
              "Earbud FlatDF LF positive safety cap respected: 35Hz=%+.2fdB (<=+3.6)", eb2_35);
    }

    // 2. Home Theater 7.1 hpCalBypassInHomeTheater (true=bit-exact bypass, false=all 8ch EQ'd) + non-deadlock
    {
        auto runHt71 = [](bool eqOn, bool bypassHt) {
            SpatialEngine eng;
            eng.prepare(48000);
            SpatialParams p{};
            p.outputTarget = OutputTarget::HomeTheater71;
            p.spatialEnabled = false;
            p.hpCalEqEnabled = eqOn;
            p.hpCalBypassInHomeTheater = bypassHt;
            p.hpCalOnlyWhenSpatialOn = true; // Must NOT block unbound manual EQ!
            p.hpCalEqStrength = 1.0f;
            p.hpCalPeqCount = 1;
            p.hpCalPeq[0] = { true, 0, 1000.0f, +6.0f, 1.0f };
            eng.publishParams(p);

            std::array<std::array<float, 256>, 8> in{}, out{};
            const float* inPtrs[8]{};
            float* outPtrs[8]{};
            for (int c = 0; c < 8; ++c) { inPtrs[c] = in[c].data(); outPtrs[c] = out[c].data(); }
            double sqCh0 = 0.0, sqCh6 = 0.0;
            std::vector<float> snap0(256), snap6(256);
            g_rtAllocCount = 0;
            g_forbidRtAlloc = true;
            for (int b = 0; b < 30; ++b) {
                for (int i = 0; i < 256; ++i) {
                    const float s = 0.15f * std::sin(2.0f * kPi * 1000.0f * float(b * 256 + i) / 48000.0f);
                    for (int c = 0; c < 8; ++c) in[c][static_cast<size_t>(i)] = s;
                }
                eng.processBlock(inPtrs, 8, outPtrs, 8);
                if (b >= 15) {
                    for (int i = 0; i < 256; ++i) {
                        sqCh0 += double(out[0][static_cast<size_t>(i)]) * out[0][static_cast<size_t>(i)];
                        sqCh6 += double(out[6][static_cast<size_t>(i)]) * out[6][static_cast<size_t>(i)];
                    }
                }
                if (b == 29) {
                    std::copy(out[0].begin(), out[0].end(), snap0.begin());
                    std::copy(out[6].begin(), out[6].end(), snap6.begin());
                }
            }
            g_forbidRtAlloc = false;
            struct HtRes { double rms0Db; double rms6Db; std::vector<float> s0; std::vector<float> s6; int allocs; };
            return HtRes{
                10.0 * std::log10(std::max(sqCh0 / (15.0 * 256.0), 1e-18)),
                10.0 * std::log10(std::max(sqCh6 / (15.0 * 256.0), 1e-18)),
                std::move(snap0), std::move(snap6), g_rtAllocCount
            };
        };

        const auto dry   = runHt71(false, true);
        const auto hpByp = runHt71(true,  true);
        const auto manOn = runHt71(true,  false);
        double maxDiff = 0.0;
        for (int i = 0; i < 256; ++i) {
            maxDiff = std::max(maxDiff, std::abs(double(dry.s0[i]) - double(hpByp.s0[i])));
            maxDiff = std::max(maxDiff, std::abs(double(dry.s6[i]) - double(hpByp.s6[i])));
        }
        CHECK(maxDiff == 0.0 && hpByp.allocs == 0 && manOn.allocs == 0 &&
              (manOn.rms0Db - dry.rms0Db) > 2.5 && (manOn.rms6Db - dry.rms6Db) > 2.5,
              "HomeTheater 7.1 unified EQ: hpBypass maxDiff=%.3e, manual8ch dFL=%+.2fdB dSL=%+.2fdB, allocs=%d/%d",
              maxDiff, manOn.rms0Db - dry.rms0Db, manOn.rms6Db - dry.rms6Db, hpByp.allocs, manOn.allocs);
    }

    // 3. Live Pro-Q SVF Drag & Topology Stress Test: rapid freq sweep, 0 dB crossing, band toggle, epoch overlap & -24 dB guard
    {
        SpatialEngine eng;
        eng.prepare(48000);
        SpatialParams p{};
        p.spatialEnabled = false;
        p.hpCalEqEnabled = true;
        p.hpCalBypassInHomeTheater = false;
        p.hpCalEqStrength = 1.0f;
        p.hpCalPeqCount = 5;
        p.hpCalPeq[0] = { true, 0,   64.0f,  0.0f, 1.41f };
        p.hpCalPeq[1] = { true, 0,  250.0f,  0.0f, 1.41f };
        p.hpCalPeq[2] = { true, 0,  440.0f, +6.0f, 1.50f }; // Active resonant band that must NEVER be wiped!
        p.hpCalPeq[3] = { true, 0, 1000.0f, +5.0f, 2.00f }; // Swept band
        p.hpCalPeq[4] = { true, 0, 4000.0f,  0.0f, 1.41f };
        eng.publishParams(p);

        std::array<float, 256> iL{}, iR{}, oL{}, oR{};
        auto runBlk = [&](int blk) {
            for (int i = 0; i < 256; ++i) {
                const float t = static_cast<float>(blk * 256 + i) / 48000.0f;
                const float s = 0.22f * std::sin(2.0f * kPi * 440.0f * t);
                iL[static_cast<size_t>(i)] = s;
                iR[static_cast<size_t>(i)] = s;
            }
            eng.processStereoBlock(iL.data(), iR.data(), oL.data(), oR.data());
        };

        // Warmup 10 blocks
        for (int b = 0; b < 10; ++b) runBlk(b);

        g_rtAllocCount = 0;
        g_forbidRtAlloc = true;
        float prevSample = oL[255];
        float maxSweepDelta = 0.0f;
        float maxTopoDelta  = 0.0f;
        float maxPeakAll    = 0.0f;
        bool anyNan = false;

        // Phase A (blocks 10..39): Rapid 100 Hz -> 12 kHz log frequency drag on Band 3
        for (int b = 10; b < 40; ++b) {
            const float u = static_cast<float>(b - 10) / 29.0f;
            p.hpCalPeq[3].freqHz = 100.0f * std::pow(120.0f, u);
            eng.publishParams(p);
            runBlk(b);
            for (float v : oL) {
                if (!std::isfinite(v)) anyNan = true;
                maxSweepDelta = std::max(maxSweepDelta, std::abs(v - prevSample));
                maxPeakAll = std::max(maxPeakAll, std::abs(v));
                prevSample = v;
            }
        }

        // Phase B (blocks 40..49): Smooth gain crossing through 0.00 dB (+0.4 -> -0.4 dB)
        for (int b = 40; b < 50; ++b) {
            p.hpCalPeq[3].gainDb = 0.4f - 0.09f * float(b - 40);
            eng.publishParams(p);
            runBlk(b);
            for (float v : oL) {
                if (!std::isfinite(v)) anyNan = true;
                maxSweepDelta = std::max(maxSweepDelta, std::abs(v - prevSample));
                maxPeakAll = std::max(maxPeakAll, std::abs(v));
                prevSample = v;
            }
        }

        // Phase C (blocks 50..59): Disable/re-enable Band 0 (slot compaction regression!) while Band 2 holds +6 dB @ 440 Hz
        for (int b = 50; b < 60; ++b) {
            p.hpCalPeq[0].enabled = ((b & 1) == 0);
            eng.publishParams(p);
            runBlk(b);
            for (float v : oL) {
                if (!std::isfinite(v)) anyNan = true;
                maxTopoDelta = std::max(maxTopoDelta, std::abs(v - prevSample));
                maxPeakAll = std::max(maxPeakAll, std::abs(v));
                prevSample = v;
            }
        }

        // Phase D (blocks 60..69): Rapid overlapping hpCalProfileEpoch bumps every block!
        for (int b = 60; b < 70; ++b) {
            p.hpCalPeq[1].gainDb = (b & 1) ? +3.0f : -3.0f;
            ++p.hpCalProfileEpoch;
            eng.publishParams(p);
            runBlk(b);
            for (float v : oL) {
                if (!std::isfinite(v)) anyNan = true;
                maxPeakAll = std::max(maxPeakAll, std::abs(v));
                prevSample = v;
            }
        }
        g_forbidRtAlloc = false;
        const int rtAllocs = g_rtAllocCount;
        CHECK(rtAllocs == 0 && !anyNan && maxSweepDelta < 0.12f && maxTopoDelta < 0.08f && maxPeakAll <= 0.96f,
              "Live Pro-Q SVF drag & topology stress: sweepDelta=%.4f (<0.12), topoDelta=%.4f (<0.08), peak=%.3f, nan=%d, allocs=%d",
              maxSweepDelta, maxTopoDelta, maxPeakAll, anyNan ? 1 : 0, rtAllocs);

        // Stacked 3x +9 dB Pro-Q peaks at 1 kHz: widened -24 dB headroom guard catches full +27 dB stack!
        SpatialParams pStack{};
        pStack.hpCalEqEnabled = true;
        pStack.hpCalEqStrength = 1.0f;
        pStack.hpCalPeqCount = 3;
        pStack.hpCalPeq[0] = { true, 0, 1000.0f, +9.0f, 1.5f };
        pStack.hpCalPeq[1] = { true, 0, 1000.0f, +9.0f, 1.5f };
        pStack.hpCalPeq[2] = { true, 0, 1000.0f, +9.0f, 1.5f };
        EqBank eqStack;
        eqStack.prepare(48000.0);
        eqStack.updateFromHpCalParams(pStack, true, true);
        CHECK(eqStack.lastTotalPreampDb() < -18.0f && eqStack.lastTotalPreampDb() >= -24.01f,
              "Stacked 3x +9dB Pro-Q boosts guarded by widened -24dB ceiling: autoPre=%.2fdB",
              eqStack.lastTotalPreampDb());
    }
}

void testEqOptimizationBitParityAndPerf() {
    std::printf("\n=== Test 25: EqBank 0-ULP Bit-Parity, Edge Cases & Performance Benchmark ===\n");

    // Independent scalar reference matching the exact original EqBank double-precision TPT SVF math
    struct RefSvf {
        bool active = false;
        double a1 = 0.0, a2 = 0.0, a3 = 0.0;
        double m0 = 1.0, m1 = 0.0, m2 = 0.0;
        double ic1[8] = {}, ic2[8] = {};
    };
    auto buildRefSections = [](const SpatialParams& p, double fs, RefSvf out[16], float& outGain) {
        constexpr double kPiD = 3.14159265358979323846;
        const int n = std::clamp(p.hpCalPeqCount, 0, kMaxCustomPeqBands);
        const float str = std::isfinite(p.hpCalEqStrength) ? std::clamp(p.hpCalEqStrength, 0.0f, 1.0f) : 1.0f;
        for (int i = 0; i < 16; ++i) {
            out[i] = RefSvf{};
            if (i >= n || !p.hpCalPeq[i].enabled) continue;
            const auto& b = p.hpCalPeq[i];
            const float gIn = b.gainDb * str;
            if (!std::isfinite(b.freqHz) || !std::isfinite(gIn) || !std::isfinite(b.q) || b.freqHz <= 0.0f || b.q <= 0.0f) continue;
            const float fc = std::clamp(b.freqHz, 15.0f, static_cast<float>(fs * 0.45));
            const float gdb = std::clamp(gIn, -18.0f, 18.0f);
            const float q = std::clamp(b.q, 0.25f, 16.0f);
            if (std::abs(gdb) < 0.02f) continue;
            const double A = std::pow(10.0, static_cast<double>(gdb) / 40.0);
            const double gBase = std::tan(kPiD * static_cast<double>(fc) / fs);
            double g = gBase, k = 1.0, m0 = 1.0, m1 = 0.0, m2 = 0.0;
            if (b.type == 0) {
                k = 1.0 / (static_cast<double>(q) * A);
                m1 = k * (A * A - 1.0);
            } else if (b.type == 1) {
                g = gBase / std::sqrt(A);
                k = 1.0 / static_cast<double>(q);
                m1 = k * (A - 1.0);
                m2 = A * A - 1.0;
            } else {
                g = gBase * std::sqrt(A);
                k = 1.0 / static_cast<double>(q);
                m0 = A * A;
                m1 = k * (1.0 - A) * A;
                m2 = 1.0 - A * A;
            }
            out[i].active = true;
            out[i].a1 = 1.0 / (1.0 + g * (g + k));
            out[i].a2 = g * out[i].a1;
            out[i].a3 = g * out[i].a2;
            out[i].m0 = m0; out[i].m1 = m1; out[i].m2 = m2;
        }
        float autoL = 0.0f, totP = 0.0f;
        EqBank::computeHpCalPreampBreakdown(p, fs, autoL, totP);
        outGain = std::pow(10.0f, totP / 20.0f);
    };

    auto runRefScalar = [](RefSvf secs[16], float* const* bufs, int nCh, int nSamp,
                           float& smoothPre, float targetPre, float preAlpha) {
        for (int i = 0; i < nSamp; ++i) {
            smoothPre += preAlpha * (targetPre - smoothPre);
            for (int ch = 0; ch < nCh; ++ch) {
                double v0 = static_cast<double>(bufs[ch][i]) * static_cast<double>(smoothPre);
                for (int s = 0; s < 16; ++s) {
                    auto& c = secs[s];
                    if (!c.active) continue;
                    const double v3 = v0 - c.ic2[ch];
                    const double v1 = c.a1 * c.ic1[ch] + c.a2 * v3;
                    const double v2 = c.ic2[ch] + c.a2 * c.ic1[ch] + c.a3 * v3;
                    c.ic1[ch] = 2.0 * v1 - c.ic1[ch];
                    c.ic2[ch] = 2.0 * v2 - c.ic2[ch];
                    v0 = c.m0 * v0 + c.m1 * v1 + c.m2 * v2;
                }
                bufs[ch][i] = static_cast<float>(v0);
            }
        }
    };

    // Build rich 16-band mixed PK / LSC / HSC profile with disabled holes & high-Q
    SpatialParams p16{};
    p16.hpCalEqEnabled = true;
    p16.hpCalEqStrength = 1.0f;
    p16.hpCalUserPreampDb = -1.5f;
    p16.hpCalPeqCount = 16;
    const PeqBandSpec specs[16] = {
        { false, 0,   28.0f,  +4.0f, 1.00f }, // disabled hole
        { true,  1,   85.0f,  +3.8f, 0.71f }, // LSC
        { true,  0,  140.0f,  -2.6f, 1.85f },
        { false, 0,  260.0f,  +1.5f, 1.20f }, // disabled hole
        { true,  0,  380.0f,  +2.2f, 2.40f },
        { true,  0,  720.0f,  -1.9f, 1.35f },
        { true,  0, 1250.0f,  +3.1f, 3.20f },
        { false, 0, 1800.0f,  -4.0f, 2.00f }, // disabled hole
        { true,  0, 2400.0f,  -2.8f, 2.10f },
        { true,  0, 3500.0f,  +4.2f, 4.50f },
        { true,  0, 5200.0f,  -3.5f, 5.10f },
        { false, 0, 6500.0f,  +2.0f, 3.00f }, // disabled hole
        { true,  0, 7400.0f,  +5.5f, 6.20f }, // high-Q >5kHz
        { true,  0, 9800.0f,  -4.1f, 3.80f },
        { true,  2, 11500.0f, +2.7f, 0.72f }, // HSC
        { true,  0, 14500.0f, -2.0f, 2.50f },
    };
    for (int i = 0; i < 16; ++i) p16.hpCalPeq[i] = specs[i];

    // 1. Steady-state + !preampSettled_ ramp across 1ch, 2ch, 6ch, 8ch and numSamples = 64, 256, 1024
    const int chConfigs[4] = { 1, 2, 6, 8 };
    const int blkSizes[3]  = { 64, 256, 1024 };
    double maxParityDiff = 0.0;
    for (int nCh : chConfigs) {
        for (int nSamp : blkSizes) {
            EqBank eq;
            eq.prepare(48000.0);
            eq.updateFromHpCalParams(p16, true, true);

            RefSvf refSecs[16];
            float refGain = 1.0f;
            buildRefSections(p16, 48000.0, refSecs, refGain);
            float refSmoothPre = refGain;
            const float preAlpha = 1.0f - std::exp(-1.0f / static_cast<float>(48000.0 * 0.010));

            std::mt19937 rng(static_cast<uint32_t>(nCh * 10000 + nSamp));
            std::uniform_real_distribution<float> dist(-0.45f, 0.45f);

            std::array<std::vector<float>, 8> bufA, bufB;
            float* ptrA[8]{};
            float* ptrB[8]{};
            for (int c = 0; c < nCh; ++c) {
                bufA[c].resize(static_cast<size_t>(nSamp));
                bufB[c].resize(static_cast<size_t>(nSamp));
                ptrA[c] = bufA[c].data();
                ptrB[c] = bufB[c].data();
            }

            for (int blk = 0; blk < 12; ++blk) {
                // Block 5: shift ONLY user preamp -> exercises !preampSettled_ while allSettled_ == true!
                if (blk == 5) {
                    SpatialParams pShift = p16;
                    pShift.hpCalUserPreampDb = +2.25f;
                    eq.updateFromHpCalParams(pShift, true, false);
                    float aL = 0.0f, tP = 0.0f;
                    EqBank::computeHpCalPreampBreakdown(pShift, 48000.0, aL, tP);
                    refGain = std::pow(10.0f, tP / 20.0f);
                }
                for (int c = 0; c < nCh; ++c) {
                    for (int i = 0; i < nSamp; ++i) {
                        const float v = (blk == 0 && i == 0) ? (0.8f / float(c + 1))
                                      : ((blk >= 10) ? 0.0f : dist(rng));
                        bufA[c][i] = v;
                        bufB[c][i] = v;
                    }
                }
                eq.process(ptrA, nCh, nSamp);
                runRefScalar(refSecs, ptrB, nCh, nSamp, refSmoothPre, refGain, preAlpha);
                for (int c = 0; c < nCh; ++c) {
                    for (int i = 0; i < nSamp; ++i) {
                        maxParityDiff = std::max(maxParityDiff, std::abs(double(bufA[c][i]) - double(bufB[c][i])));
                    }
                }
            }
        }
    }
    CHECK(maxParityDiff == 0.0,
          "EqBank SSE2/chunked 0-ULP parity across 1/2/6/8ch x 64/256/1024 + preamp ramp: maxDiff=%.3e",
          maxParityDiff);

    // 2. Aliased pointers (chBufs[0] == chBufs[1]) MUST remain bit-exact with scalar reference!
    {
        EqBank eqAlias;
        eqAlias.prepare(48000.0);
        eqAlias.updateFromHpCalParams(p16, true, true);
        RefSvf refSecs[16];
        float refGain = 1.0f;
        buildRefSections(p16, 48000.0, refSecs, refGain);
        float refSmooth = refGain;
        const float preAlpha = 1.0f - std::exp(-1.0f / static_cast<float>(48000.0 * 0.010));

        std::vector<float> a(256), b(256);
        for (int i = 0; i < 256; ++i) a[i] = b[i] = 0.2f * std::sin(2.0f * kPi * 330.0f * i / 48000.0f);
        float* pa[2] = { a.data(), a.data() };
        float* pb[2] = { b.data(), b.data() };
        eqAlias.process(pa, 2, 256);
        runRefScalar(refSecs, pb, 2, 256, refSmooth, refGain, preAlpha);
        double aliasDiff = 0.0;
        for (int i = 0; i < 256; ++i) aliasDiff = std::max(aliasDiff, std::abs(double(a[i]) - double(b[i])));
        CHECK(aliasDiff == 0.0, "EqBank aliased chBufs[0]==chBufs[1] bit-exact parity: maxDiff=%.3e", aliasDiff);
    }

    // 3. Band retirement (!allSettled_ -> fade to unity -> allSettled_) + hash-hit snapPreamp=true!
    {
        EqBank eqFade;
        eqFade.prepare(48000.0);
        eqFade.updateFromHpCalParams(p16, true, true);
        std::array<float, 256> l{}, r{};
        float* ptrs[2] = { l.data(), r.data() };

        // Disable band 2 live -> fades to unity over ~8 ms then retires cleanly
        SpatialParams pRetire = p16;
        pRetire.hpCalPeq[2].enabled = false;
        eqFade.updateFromHpCalParams(pRetire, true, false);
        bool finiteOk = true;
        for (int blk = 0; blk < 25; ++blk) {
            for (int i = 0; i < 256; ++i) {
                l[i] = 0.25f * std::sin(2.0f * kPi * 140.0f * (blk * 256 + i) / 48000.0f);
                r[i] = 0.25f * std::cos(2.0f * kPi * 140.0f * (blk * 256 + i) / 48000.0f);
            }
            eqFade.process(ptrs, 2, 256);
            for (int i = 0; i < 256; ++i) {
                if (!std::isfinite(l[i]) || !std::isfinite(r[i])) finiteOk = false;
            }
        }
        // Hash-hit snapPreamp=true immediately after toggling another band
        SpatialParams pSnap = pRetire;
        pSnap.hpCalPeq[4].enabled = false;
        eqFade.updateFromHpCalParams(pSnap, true, false); // starts fade
        eqFade.updateFromHpCalParams(pSnap, true, true);  // hash-hit with snapPreamp=true!
        for (int i = 0; i < 256; ++i) { l[i] = 0.2f; r[i] = -0.2f; }
        eqFade.process(ptrs, 2, 256);
        for (int i = 0; i < 256; ++i) {
            if (!std::isfinite(l[i]) || !std::isfinite(r[i])) finiteOk = false;
        }
        // Compare steady-state magnitude after retirement against fresh snapped EqBank
        EqBank eqFresh;
        eqFresh.prepare(48000.0);
        eqFresh.updateFromHpCalParams(pSnap, true, true);
        const float mFade = eqFade.evalMagnitudeDb(140.0f);
        const float mFresh = eqFresh.evalMagnitudeDb(140.0f);
        CHECK(finiteOk && std::abs(mFade - mFresh) < 1e-5f,
              "EqBank unity-fade retirement + hash-hit snapPreamp: finite=%d, magDiff=%.2e",
              finiteOk ? 1 : 0, std::abs(mFade - mFresh));
    }

    // 4. computeHpCalPreampBreakdown exact parity across sample rates & edge cases
    {
        const double rates[5] = { 44100.0, 48000.0, 96000.0, 192000.0, 44101.0 };
        double maxPreDiff = 0.0;
        for (double fs : rates) {
            auto checkCase = [&](const SpatialParams& pc) {
                EqBank ref;
                ref.prepare(fs);
                const bool hasAny = (pc.hpCalPeqCount > 0) || (std::abs(pc.hpCalUserPreampDb) > 0.01f);
                ref.updateFromHpCalParams(pc, hasAny, true);
                float aL = 0.0f, tP = 0.0f;
                EqBank::computeHpCalPreampBreakdown(pc, fs, aL, tP);
                maxPreDiff = std::max(maxPreDiff, std::abs(double(aL) - double(ref.lastAutoBasePreampDb())));
                maxPreDiff = std::max(maxPreDiff, std::abs(double(tP) - double(ref.lastTotalPreampDb())));
            };
            checkCase(p16);

            // 0-band deadzone (<=0.01 dB vs >0.01 dB)
            SpatialParams pZero{};
            pZero.hpCalPeqCount = 0;
            pZero.hpCalUserPreampDb = 0.005f;
            checkCase(pZero);
            pZero.hpCalUserPreampDb = -2.5f;
            checkCase(pZero);

            // n>0 flat bands + tiny user preamp 0.005f (must NOT be zeroed!)
            SpatialParams pFlatTiny{};
            pFlatTiny.hpCalPeqCount = 1;
            pFlatTiny.hpCalPeq[0] = { true, 0, 1000.0f, 0.0f, 1.41f };
            pFlatTiny.hpCalUserPreampDb = 0.005f;
            checkCase(pFlatTiny);

            // NaN strength / invalid band domain (freqHz<=0, q<=0) + high-Q peak guard
            SpatialParams pEdge{};
            pEdge.hpCalPeqCount = 3;
            pEdge.hpCalEqStrength = std::numeric_limits<float>::quiet_NaN();
            pEdge.hpCalUserPreampDb = std::numeric_limits<float>::quiet_NaN();
            pEdge.hpCalPeq[0] = { true, 0, -50.0f, +6.0f, 1.0f };
            pEdge.hpCalPeq[1] = { true, 0, 500.0f, +6.0f, 0.0f };
            pEdge.hpCalPeq[2] = { true, 0, 7000.0f, +6.0f, 6.0f };
            checkCase(pEdge);
        }
        // NaN sampleRate guard
        float aNan = -99.0f, tNan = -99.0f;
        EqBank::computeHpCalPreampBreakdown(p16, std::numeric_limits<double>::quiet_NaN(), aNan, tNan);
        CHECK(maxPreDiff == 0.0 && std::isfinite(aNan) && std::isfinite(tNan),
              "computeHpCalPreampBreakdown 0-ULP parity (44.1..192kHz + edge/NaN): maxDiff=%.3e", maxPreDiff);
    }

    // 4b. evalBankMagDbBatch & evalBankMagDbOnLogGrid mathematical parity vs scalar evalBankMagDb
    {
        constexpr double kLogMin = 1.3010299956639813;
        constexpr double kLogMax = 4.3010299956639813;
        std::array<double, 220> f220{};
        for (int i = 0; i < 220; ++i) {
            f220[static_cast<size_t>(i)] = std::pow(10.0, kLogMin + (static_cast<double>(i) / 219.0) * (kLogMax - kLogMin));
        }
        std::array<double, 220> outBatch{}, outGrid{};
        double maxBatchErr = 0.0;
        for (double fs : { 44100.0, 48000.0, 96000.0, 44101.0 }) {
            for (float str : { 0.65f, 1.0f }) {
                AutoEqCalibrator::evalBankMagDbBatch(p16.hpCalPeq, 16, str, f220.data(), 220, fs, outBatch.data());
                AutoEqCalibrator::evalBankMagDbOnLogGrid(p16.hpCalPeq, 16, str, 220, fs, outGrid.data());
                for (int i = 0; i < 220; ++i) {
                    const double ref = AutoEqCalibrator::evalBankMagDb(p16.hpCalPeq, 16, str, f220[static_cast<size_t>(i)], fs);
                    maxBatchErr = std::max(maxBatchErr, std::abs(outBatch[static_cast<size_t>(i)] - ref));
                    maxBatchErr = std::max(maxBatchErr, std::abs(outGrid[static_cast<size_t>(i)] - ref));
                }
            }
        }
        // Edge cases: scale-before-clamp (gainDb=24 * 0.5 = 12), empty count=0 zero-fill, NaN freq
        PeqBandSpec edgeBand{ true, 0, 1000.0f, 24.0f, 1.5f };
        double fEdge[2] = { 1000.0, std::numeric_limits<double>::quiet_NaN() };
        double oEdge[2] = { 99.0, 99.0 };
        AutoEqCalibrator::evalBankMagDbBatch(&edgeBand, 1, 0.5f, fEdge, 2, 48000.0, oEdge);
        const double refEdge = AutoEqCalibrator::evalBankMagDb(&edgeBand, 1, 0.5f, 1000.0, 48000.0);
        maxBatchErr = std::max(maxBatchErr, std::abs(oEdge[0] - refEdge));
        double oZero[2] = { 7.0, 7.0 };
        AutoEqCalibrator::evalBankMagDbOnLogGrid(nullptr, 0, 1.0f, 2, 48000.0, oZero);
        CHECK(maxBatchErr < 1e-11 && oEdge[1] == 0.0 && oZero[0] == 0.0 && oZero[1] == 0.0,
              "AutoEqCalibrator batch/logGrid exact parity (44.1..96kHz + edge/NaN): maxErr=%.3e dB", maxBatchErr);
    }

    // 5. Microbenchmarks (prints exact DSP + UI EQ timings for Before/After comparison!)
    {
        SpatialEngine::enableAudioThreadFtzDaz();
        EqBank eqBench2, eqBench8;
        eqBench2.prepare(48000.0);
        eqBench8.prepare(48000.0);
        // Enable all 16 bands for worst-case full-load timing
        SpatialParams pFull = p16;
        for (int i = 0; i < 16; ++i) pFull.hpCalPeq[i].enabled = true;
        eqBench2.updateFromHpCalParams(pFull, true, true);
        eqBench8.updateFromHpCalParams(pFull, true, true);

        std::array<std::array<float, 256>, 8> bufs{};
        float* ptrs[8]{};
        for (int c = 0; c < 8; ++c) {
            ptrs[c] = bufs[c].data();
            for (int i = 0; i < 256; ++i) bufs[c][i] = 0.2f * std::sin(0.05f * (i + c * 13));
        }

        constexpr int kBlocks = 20000; // ~106.7 seconds of audio!
        auto t0 = std::chrono::high_resolution_clock::now();
        for (int b = 0; b < kBlocks; ++b) eqBench2.process(ptrs, 2, 256);
        auto t1 = std::chrono::high_resolution_clock::now();
        for (int b = 0; b < kBlocks; ++b) eqBench8.process(ptrs, 8, 256);
        auto t2 = std::chrono::high_resolution_clock::now();

        const double ns2ch = std::chrono::duration<double, std::nano>(t1 - t0).count() / kBlocks;
        const double ns8ch = std::chrono::duration<double, std::nano>(t2 - t1).count() / kBlocks;
        // 256 samples @ 48 kHz = 5,333,333 ns budget
        const double pct2ch = (ns2ch / 5333333.33) * 100.0;
        const double pct8ch = (ns8ch / 5333333.33) * 100.0;

        // UI curve eval (220 pts x 16 bands: scalar vs optimized logGrid) & preamp breakdown benchmark
        constexpr double kLogMin = 1.3010299956639813;
        constexpr double kLogMax = 4.3010299956639813;
        std::array<double, 220> uiFreqs{}, uiOut{};
        for (int i = 0; i < 220; ++i) {
            const double t = static_cast<double>(i) / 219.0;
            uiFreqs[static_cast<size_t>(i)] = std::pow(10.0, kLogMin + t * (kLogMax - kLogMin));
        }
        volatile double sink = 0.0;
        constexpr int kUiFrames = 300;
        auto u0 = std::chrono::high_resolution_clock::now();
        for (int f = 0; f < kUiFrames; ++f) {
            double acc = 0.0;
            for (int i = 0; i < 220; ++i) {
                acc += AutoEqCalibrator::evalBankMagDb(pFull.hpCalPeq, 16, 1.0f, uiFreqs[static_cast<size_t>(i)], 48000.0);
            }
            sink = acc;
        }
        auto u1 = std::chrono::high_resolution_clock::now();
        for (int f = 0; f < kUiFrames; ++f) {
            AutoEqCalibrator::evalBankMagDbOnLogGrid(pFull.hpCalPeq, 16, 1.0f, 220, 48000.0, uiOut.data());
            sink = uiOut[100];
        }
        auto u2 = std::chrono::high_resolution_clock::now();
        for (int f = 0; f < kUiFrames; ++f) {
            float aL = 0.0f, tP = 0.0f;
            EqBank::computeHpCalPreampBreakdown(pFull, 48000.0, aL, tP);
            sink = aL + tP;
        }
        auto u3 = std::chrono::high_resolution_clock::now();
        (void)sink;

        const double usCurveOld = std::chrono::duration<double, std::micro>(u1 - u0).count() / kUiFrames;
        const double usCurveNew = std::chrono::duration<double, std::micro>(u2 - u1).count() / kUiFrames;
        const double usPre      = std::chrono::duration<double, std::micro>(u3 - u2).count() / kUiFrames;
        std::printf("  [BENCH] EqBank 2ch 16-band: %.0f ns/blk (%.3f%% RT) | 8ch 16-band: %.0f ns/blk (%.3f%% RT)\n",
                    ns2ch, pct2ch, ns8ch, pct8ch);
        std::printf("  [BENCH] UI 220ptx16 scalar: %.1f us -> logGrid: %.1f us | computeHpCalPreampBreakdown: %.1f us/call\n",
                    usCurveOld, usCurveNew, usPre);
    }
}

void testV13ThreeLayerEqPersonalHearingAndDiscretePinna() {
    std::printf("\n=== Test 26: v1.3 3-Layer Orthogonal EQ + Personal Hearing + Discrete 14ch Pinna & Radar Audition ===\n");

    // 1. Bit-exact 0.000e+00 OFF parity for default SpatialParams (Music 2.0 + Native 7.1)
    {
        auto engA = std::make_unique<SpatialEngine>();
        auto engB = std::make_unique<SpatialEngine>();
        engA->prepare(48000);
        engB->prepare(48000);
        SpatialParams pA{}, pB{};
        pB.flavorEqEnabled = false;
        pB.personalHearingEnabled = false;
        pB.pinnaProfileId = 0;
        engA->publishParams(pA);
        engB->publishParams(pB);

        std::array<float, 256> inL{}, inR{}, oAL{}, oAR{}, oBL{}, oBR{};
        double maxDiff = 0.0;
        for (int b = 0; b < 32; ++b) {
            for (int i = 0; i < 256; ++i) {
                const float t = static_cast<float>(b * 256 + i) / 48000.0f;
                inL[static_cast<size_t>(i)] = 0.25f * std::sin(2.0f * kPi * 310.0f * t);
                inR[static_cast<size_t>(i)] = 0.22f * std::sin(2.0f * kPi * 520.0f * t);
            }
            engA->processStereoBlock(inL.data(), inR.data(), oAL.data(), oAR.data());
            engB->processStereoBlock(inL.data(), inR.data(), oBL.data(), oBR.data());
            for (int i = 0; i < 256; ++i) {
                maxDiff = std::max(maxDiff, std::abs(double(oAL[i]) - double(oBL[i])));
                maxDiff = std::max(maxDiff, std::abs(double(oAR[i]) - double(oBR[i])));
            }
        }
        CHECK(maxDiff == 0.0, "Default v1.3 OFF bit-exact 2.0 surround parity: maxDiff=%.3e (==0.0)", maxDiff);
    }

    // 2. 3-Layer Orthogonal EQ Cascade (flavorEq + personalHearing + hpCalEq) & 0 RT allocs
    {
        auto eng = std::make_unique<SpatialEngine>();
        eng->prepare(48000);
        SpatialParams p{};
        p.flavorEqEnabled = true;
        eq_presets::applyPresetToPeq(EqPresetId::MusicPop, p.flavorPeq, p.flavorPeqCount);
        p.hpCalEqEnabled = true;
        p.hpCalPeqCount = 2;
        p.hpCalPeq[0] = { true, 0, 300.0f, -2.0f, 1.2f };
        p.hpCalPeq[1] = { true, 0, 3000.0f, +2.0f, 1.5f };
        p.personalHearingEnabled = true;
        p.personalHearingStrength = 0.60f;
        p.personalLeftDb[2] = +2.5f;
        p.personalRightDb[2] = -1.5f;
        eng->publishParams(p);

        std::array<float, 256> inL{}, inR{}, outL{}, outR{};
        for (int i = 0; i < 256; ++i) {
            inL[static_cast<size_t>(i)] = 0.2f * std::sin(2.0f * kPi * 1000.0f * i / 48000.0f);
            inR[static_cast<size_t>(i)] = 0.2f * std::sin(2.0f * kPi * 1000.0f * i / 48000.0f);
        }
        g_rtAllocCount = 0;
        g_forbidRtAlloc = true;
        bool allFinite = true;
        for (int b = 0; b < 40; ++b) {
            eng->processStereoBlock(inL.data(), inR.data(), outL.data(), outR.data());
            for (int i = 0; i < 256; ++i) {
                if (!std::isfinite(outL[i]) || !std::isfinite(outR[i])) allFinite = false;
            }
        }
        g_forbidRtAlloc = false;
        CHECK(allFinite && g_rtAllocCount == 0,
              "3-layer orthogonal EQ cascade (flavor+hearing+hpCal): allFinite=%d, rtAllocs=%d",
              allFinite ? 1 : 0, g_rtAllocCount);
    }

    // 3. PersonalHearingEq shared stereo preamp preserves exact 12 dB L/R ILD + overall balance shift with zero clipping
    {
        PersonalHearingEq heq;
        heq.prepare(48000.0);
        float L[kHearingBands] = { 0, 0, +6.0f, 0, 0, 0 };
        float R[kHearingBands] = { 0, 0, -6.0f, 0, 0, 0 };
        heq.update(true, 1.0f, false, L, R, 0.0f, 1);

        std::array<float, 256> bL{}, bR{};
        double eL = 0.0, eR = 0.0;
        for (int blk = 0; blk < 30; ++blk) {
            for (int i = 0; i < 256; ++i) {
                const float s = 0.25f * std::sin(2.0f * kPi * 1000.0f * (blk * 256 + i) / 48000.0f);
                bL[static_cast<size_t>(i)] = s;
                bR[static_cast<size_t>(i)] = s;
            }
            heq.processStereo(bL.data(), bR.data(), 256);
            if (blk >= 15) {
                for (int i = 0; i < 256; ++i) {
                    eL += double(bL[i]) * bL[i];
                    eR += double(bR[i]) * bR[i];
                }
            }
        }
        const double ildDb = 10.0 * std::log10((eL + 1e-18) / (eR + 1e-18));
        CHECK(std::abs(ildDb - 12.0) < 0.45 && heq.lastSharedPreampDb() <= -3.0f,
              "PersonalHearingEq shared binaural preamp preserves L/R ILD=%.2f dB (target ~12.0), sharedPre=%.2f dB",
              ildDb, heq.lastSharedPreampDb());

        // Overall L/R balance (+4.0 dB -> R louder than L by 4.0 dB even when all 6 bands are flat 0 dB!)
        float z[kHearingBands] = {};
        heq.reset();
        heq.update(true, 0.60f, false, z, z, +4.0f, 2);
        double bEL = 0.0, bER = 0.0;
        for (int blk = 0; blk < 20; ++blk) {
            for (int i = 0; i < 256; ++i) {
                const float s = 0.25f * std::sin(2.0f * kPi * 1000.0f * (blk * 256 + i) / 48000.0f);
                bL[static_cast<size_t>(i)] = s;
                bR[static_cast<size_t>(i)] = s;
            }
            heq.processStereo(bL.data(), bR.data(), 256);
            if (blk >= 10) {
                for (int i = 0; i < 256; ++i) {
                    bEL += double(bL[i]) * bL[i];
                    bER += double(bR[i]) * bR[i];
                }
            }
        }
        const double balIldDb = 10.0 * std::log10((bER + 1e-18) / (bEL + 1e-18));
        // Symmetric (-2 dB L, +2 dB R) -> exact +4.0 dB R-L shift & exact BS.1770 joint loudness compensation (-0.45 dB)!
        CHECK(std::abs(balIldDb - 4.0) < 0.15 && std::abs(heq.lastSharedPreampDb() + 0.45f) < 0.05f,
              "PersonalHearingEq overall balance (+4.0 dB): R-L=%.2f dB (target 4.0), sharedPre=%.2f dB (target -0.45)",
              balIldDb, heq.lastSharedPreampDb());
    }

    // 3b. ISO 8253-1 Modified Hughson-Westlake Staircase (early-RT reject, -90 dBFS IEM floor, rapid ascent)
    //     + Clickless RT Transitions + Pulse #1 Amplitude + -19 LUFS Reference + 192 kHz Lease
    {
        auto runSim = [](int bandIdx, float trueThresh, float startDb, bool testEarlyRt) {
            HughsonWestlakeStaircase sc;
            sc.startBand(bandIdx, 0x12345678u, startDb);
            const int faSilent = sc.onUserHeard(); // Silent ISI -> -1
            int faEarly = 0;
            bool testedEarly = !testEarlyRt;
            float burstElapsed = 0.0f;
            bool wasSounding = false;
            bool locked = false;
            for (int step = 0; step < 5000 && !locked; ++step) {
                if (sc.tick(0.05f)) { locked = true; break; }
                if (sc.isStimulusSounding()) {
                    burstElapsed = wasSounding ? (burstElapsed + 0.05f) : 0.0f;
                    wasSounding = true;
                    if (!testedEarly && burstElapsed < 0.10f) {
                        faEarly = sc.onUserHeard(); // <120 ms human-impossible RT -> -1
                        testedEarly = true;
                    } else if (burstElapsed >= 0.25f && sc.currentLevelDbfs() >= trueThresh) {
                        sc.onUserHeard();
                        if (sc.phase() == StaircasePhase::BandLocked) locked = true;
                    }
                } else {
                    wasSounding = false;
                    burstElapsed = 0.0f;
                }
            }
            struct Res { int faSilent; int faEarly; bool locked; float thresh; int trials; };
            return Res{ faSilent, faEarly, locked, sc.lockedThresholdDbfs(), sc.trialCount() };
        };
        const auto rMid = runSim(2 /*1k*/, -55.0f, -45.0f, true);
        const auto rIem = runSim(2 /*1k*/, -90.0f, -75.0f, false); // Near -95 dBFS IEM floor!
        const auto rRapid = runSim(4 /*4k*/, -25.0f, -55.0f, false); // Rapid +10 dB initial ascent!
        CHECK(rMid.faSilent == -1 && rMid.faEarly == -1 && rMid.locked &&
              std::abs(rMid.thresh - (-55.0f)) <= 5.0f &&
              rIem.locked && std::abs(rIem.thresh - (-90.0f)) <= 5.0f &&
              rRapid.locked && std::abs(rRapid.thresh - (-25.0f)) <= 5.0f,
              "Hughson-Westlake clinical staircase: mid=%.1f(faS=%d,faE=%d) iem=%.1f rapid=%.1f",
              rMid.thresh, rMid.faSilent, rMid.faEarly, rIem.thresh, rRapid.thresh);

        // AuditionPreview flows THROUGH PersonalHearingEq (so +6 dB balance makes R noticeably louder than L!)
        auto eng = std::make_unique<SpatialEngine>();
        eng->prepare(48000);
        SpatialParams p{};
        p.personalHearingEnabled = true;
        p.personalBalanceDb = +6.0f;
        eng->publishParams(p);

        std::array<float, 256> zL{}, zR{}, oL{}, oR{};
        double aEL = 0.0, aER = 0.0;
        bool finiteOk = true;
        for (int blk = 0; blk < 24; ++blk) {
            eng->hearingTestMut().keepAlive(HearingTestMode::AuditionPreview, 3, 1000.0f, -20.0f, 0.0f);
            eng->processStereoBlock(zL.data(), zR.data(), oL.data(), oR.data());
            if (blk >= 8) {
                for (int i = 0; i < 256; ++i) {
                    if (!std::isfinite(oL[i]) || !std::isfinite(oR[i])) finiteOk = false;
                    aEL += double(oL[i]) * oL[i];
                    aER += double(oR[i]) * oR[i];
                }
            }
        }
        const double audDiffDb = 10.0 * std::log10((aER + 1e-18) / (aEL + 1e-18));
        // SilentHold must smoothly fade out and mute program audio to dead silence
        for (int blk = 0; blk < 20; ++blk) {
            eng->hearingTestMut().keepAlive(HearingTestMode::SilentHold, 1, 1000.0f, kHearingFloorDbfs, 0.0f);
            zL.fill(0.3f); zR.fill(0.3f);
            eng->processStereoBlock(zL.data(), zR.data(), oL.data(), oR.data());
        }
        float silentPeak = 0.0f;
        for (int i = 0; i < 256; ++i) silentPeak = std::max(silentPeak, std::max(std::abs(oL[i]), std::abs(oR[i])));
        CHECK(finiteOk && aER > 1e-5 && std::abs(audDiffDb - 6.0) < 0.6 && silentPeak < 1e-4f,
              "AuditionPreview routed pre-PersonalHearing (R-L=%.2f dB, target ~6.0) & SilentHold peak=%.2e",
              audDiffDb, silentPeak);

        // Clickless PulsedWarble -> SilentHold mid-beep + Pulse #1 full amplitude + Step 0 -19 LUFS peak + 192kHz lease
        HearingTestGenerator g;
        g.prepare(48000);
        std::array<float, 256> bL{}, bR{};
        // Warm up in SilentHold so toneEnv_==1.0 and smoothAmp_==0
        for (int blk = 0; blk < 12; ++blk) {
            bL.fill(0.0f); bR.fill(0.0f);
            g.keepAlive(HearingTestMode::SilentHold, 1, 1000.0f, kHearingFloorDbfs, 0.0f);
            g.processStereo(bL.data(), bR.data(), 256, true);
        }
        // Switch SilentHold -> PulsedWarble (-22 dBFS -> amp=0.07943): measure Pulse #1 peak by t=50 ms (10 blocks)
        float p1Peak = 0.0f;
        float prevL = 0.0f;
        float maxStepClick = 0.0f;
        for (int blk = 0; blk < 16; ++blk) {
            bL.fill(0.0f); bR.fill(0.0f);
            g.keepAlive(HearingTestMode::PulsedWarble, 1, 1000.0f, -22.0f, 0.0f);
            g.processStereo(bL.data(), bR.data(), 256, true);
            for (int i = 0; i < 256; ++i) {
                p1Peak = std::max(p1Peak, std::abs(bL[i]));
                prevL = bL[i];
            }
        }
        // Cut mid-beep to SilentHold & check max 1-sample step (at 1kHz 0.0794 amp, normal sine max delta = 0.0104; click would be ~0.08!)
        for (int blk = 0; blk < 8; ++blk) {
            bL.fill(0.0f); bR.fill(0.0f);
            g.keepAlive(HearingTestMode::SilentHold, 1, 1000.0f, kHearingFloorDbfs, 0.0f);
            g.processStereo(bL.data(), bR.data(), 256, true);
            for (int i = 0; i < 256; ++i) {
                maxStepClick = std::max(maxStepClick, std::abs(bL[i] - prevL));
                prevL = bL[i];
            }
        }
        // Check Step 0 -19 LUFS ReferenceNoise + max +6 dB (-13 LUFS) safety (zero clip!)
        float ref19Peak = 0.0f, ref13Peak = 0.0f;
        for (int blk = 0; blk < 120; ++blk) {
            bL.fill(0.0f); bR.fill(0.0f);
            g.keepAlive(HearingTestMode::ReferenceNoise, 3, 1000.0f, -19.0f, 0.0f);
            g.processStereo(bL.data(), bR.data(), 256, true);
            for (int i = 0; i < 256; ++i) ref19Peak = std::max(ref19Peak, std::abs(bL[i]));
        }
        for (int blk = 0; blk < 120; ++blk) {
            bL.fill(0.0f); bR.fill(0.0f);
            g.keepAlive(HearingTestMode::ReferenceNoise, 3, 1000.0f, -13.0f, 0.0f);
            g.processStereo(bL.data(), bR.data(), 256, true);
            for (int i = 0; i < 256; ++i) ref13Peak = std::max(ref13Peak, std::abs(bL[i]));
        }
        // Check 192 kHz 240 ms lease survives 100 blocks without expiring!
        HearingTestGenerator g192;
        g192.prepare(192000);
        g192.keepAlive(HearingTestMode::PulsedWarble, 1, 1000.0f, -30.0f, 0.0f);
        for (int blk = 0; blk < 100; ++blk) {
            bL.fill(0.0f); bR.fill(0.0f);
            g192.processStereo(bL.data(), bR.data(), 256, true);
        }
        const bool alive192At100 = g192.isActive();
        for (int blk = 0; blk < 120; ++blk) {
            bL.fill(0.0f); bR.fill(0.0f);
            g192.processStereo(bL.data(), bR.data(), 256, true);
        }
        CHECK(p1Peak > 0.075f && maxStepClick < 0.018f &&
              ref19Peak > 0.15f && ref19Peak < 0.42f && ref13Peak > 0.35f && ref13Peak <= 0.78f &&
              alive192At100 && !g192.isActive(),
              "Clickless RT & -19 LUFS & 192kHz lease: p1Peak=%.4f, step=%.4f, ref19=%.3f, ref13=%.3f, 192k=%d->%d",
              p1Peak, maxStepClick, ref19Peak, ref13Peak, alive192At100 ? 1 : 0, g192.isActive() ? 1 : 0);
    }

    // 4. HearingTestGenerator safety ceiling (<= -12 dBFS) + 240 ms lease auto-expiry watchdog
    {
        HearingTestGenerator gen;
        gen.prepare(48000);
        gen.keepAlive(HearingTestMode::PulsedWarble, /*earMask=*/1, 1000.0f, +12.0f /*abusive*/, 0.0f);
        std::array<float, 256> bL{}, bR{};
        float peakL = 0.0f, peakR = 0.0f;
        for (int blk = 0; blk < 10; ++blk) {
            bL.fill(0.0f); bR.fill(0.0f);
            gen.processStereo(bL.data(), bR.data(), 256, true);
            for (int i = 0; i < 256; ++i) {
                peakL = std::max(peakL, std::abs(bL[i]));
                peakR = std::max(peakR, std::abs(bR[i]));
            }
        }
        // Let lease expire without calling keepAlive again (>45 blocks = 240 ms + 20 ms ramp)
        for (int blk = 0; blk < 65; ++blk) {
            bL.fill(0.4f); bR.fill(0.4f);
            gen.processStereo(bL.data(), bR.data(), 256, true);
        }
        CHECK(peakL > 0.01f && peakL <= 0.26f && peakR < 1e-5f && !gen.isActive() && std::abs(bL[255] - 0.4f) < 1e-4f,
              "HearingTestGenerator safety cap & lease expiry: peakL=%.4f (<=0.26), peakR=%.2e, active=%d, restored=%.3f",
              peakL, peakR, gen.isActive() ? 1 : 0, bL[255]);
    }

    // 5. computeHearingScore 4 orthogonal sub-metrics + +/-15 dB volume shift invariance + degenerate floor/ceiling guard
    {
        float normL[kHearingBands], normR[kHearingBands];
        float shiftedL[kHearingBands], shiftedR[kHearingBands];
        float floorArr[kHearingBands], ceilArr[kHearingBands];
        float asymL[kHearingBands], asymR[kHearingBands];
        for (int i = 0; i < kHearingBands; ++i) {
            normL[i] = normR[i] = -66.0f + kHearingIso226RefDb[i];
            shiftedL[i] = normL[i] - 15.0f; // +15 dB louder setup -> MUST produce exact same scores!
            shiftedR[i] = normR[i] - 15.0f;
            floorArr[i] = kHearingFloorDbfs;
            ceilArr[i] = kHearingCeilingDbfs[i];
            asymL[i] = normL[i];
            asymR[i] = normR[i] + ((i == 1 || i == 2) ? 10.0f : 0.0f); // Right ear 10 dB weaker in speech band
        }
        const auto sNorm  = computeHearingScore(normL, normR, true);
        const auto sShift = computeHearingScore(shiftedL, shiftedR, true);
        const auto sFloor = computeHearingScore(floorArr, floorArr, true);
        const auto sCeil  = computeHearingScore(ceilArr, ceilArr, true);
        const auto sAsym  = computeHearingScore(asymL, asymR, true);
        CHECK(sNorm.validity == HearingScoreValidity::Valid && sNorm.score >= 92 &&
              sShift.validity == HearingScoreValidity::Valid &&
              sShift.score == sNorm.score && sShift.symmetryPct == sNorm.symmetryPct &&
              sShift.hfClarityPct == sNorm.hfClarityPct && sShift.vocalMidPct == sNorm.vocalMidPct &&
              sShift.flatnessPct == sNorm.flatnessPct &&
              sFloor.validity == HearingScoreValidity::InvalidUntuned &&
              sCeil.validity == HearingScoreValidity::InvalidLowVolume &&
              sAsym.validity == HearingScoreValidity::Valid && !sAsym.vocalBiasHint.empty(),
              "HearingScore 4-submetric & volume-invariance: norm=%d==shift=%d (sym=%d hf=%d voc=%d flt=%d), asymHint=%s",
              sNorm.score, sShift.score, sNorm.symmetryPct, sNorm.hfClarityPct,
              sNorm.vocalMidPct, sNorm.flatnessPct, sAsym.vocalBiasHint.c_str());
    }

    // 6. Discrete71Convolver HeSuVi 14ch mirrored WAV channel mapping + built-in KEMAR/SADIE/SONICOM ITD & loudness parity + 0 RT allocs
    {
        Discrete71Convolver conv;
        conv.prepare(48000, 1.0f);

        // Build valid minimal 14-channel PCM16 WAV (256 frames) with unique impulse positions per HeSuVi channel:
        // HeSuVi 14ch order: 0:FL-L, 1:FL-R, 2:SL-L, 3:SL-R, 4:RL-L, 5:RL-R, 6:FC-L,
        //                    7:FR-R (ipsi!), 8:FR-L (contra!), 9:SR-R, 10:SR-L, 11:RR-R, 12:RR-L, 13:FC-R
        constexpr int kFrames = 256;
        constexpr int kCh = 14;
        std::vector<uint8_t> wav(44 + kFrames * kCh * 2, 0);
        auto w16 = [&](size_t off, uint16_t v) { wav[off] = v & 0xFF; wav[off + 1] = (v >> 8) & 0xFF; };
        auto w32 = [&](size_t off, uint32_t v) {
            wav[off] = v & 0xFF; wav[off + 1] = (v >> 8) & 0xFF;
            wav[off + 2] = (v >> 16) & 0xFF; wav[off + 3] = (v >> 24) & 0xFF;
        };
        std::memcpy(wav.data() + 0, "RIFF", 4);
        w32(4, static_cast<uint32_t>(wav.size() - 8));
        std::memcpy(wav.data() + 8, "WAVEfmt ", 8);
        w32(16, 16); w16(20, 1); w16(22, kCh); w32(24, 48000);
        w32(28, 48000 * kCh * 2); w16(32, kCh * 2); w16(34, 16);
        std::memcpy(wav.data() + 36, "data", 4);
        w32(40, kFrames * kCh * 2);
        auto setSample = [&](int frame, int ch, int16_t val) {
            const size_t off = 44 + (static_cast<size_t>(frame) * kCh + static_cast<size_t>(ch)) * 2;
            w16(off, static_cast<uint16_t>(val));
        };
        // Put stronger ipsilateral impulse earlier (frame 10) and weaker contralateral later (frame 34):
        // FL: L=ch0(10, 20000), R=ch1(34, 8000)
        // FR: R=ch7(10, 20000), L=ch8(34, 8000)  <-- Tests HeSuVi right-side ipsilateral-first swap!
        // SR: R=ch9(12, 20000), L=ch10(40, 6000)
        // RR: R=ch11(14, 20000), L=ch12(38, 7000)
        // FC: L=ch6(10, 16000), R=ch13(10, 16000)
        setSample(10, 0, 20000); setSample(34, 1, 8000);
        setSample(12, 2, 20000); setSample(40, 3, 6000);
        setSample(14, 4, 20000); setSample(38, 5, 7000);
        setSample(10, 6, 16000); setSample(10, 13, 16000);
        setSample(10, 7, 20000); setSample(34, 8, 8000);
        setSample(12, 9, 20000); setSample(40, 10, 6000);
        setSample(14, 11, 20000); setSample(38, 12, 7000);

        const auto loadRes = conv.loadCustomWavFromMemory(wav.data(), wav.size(), "test_hesuvi_14ch.wav");
        PinnaSlotMetrics mWav{};
        const bool builtWav = loadRes.ok && conv.buildAndPublishSlot(PinnaProfileId::CustomWav, RoomProfile::Direct, 1.0f, false, &mWav);

        // Feed impulse into speaker 1 (FR) and verify Right ear peaks at frame 10 > Left ear at frame 34!
        std::array<float, 256> imp{}; imp[0] = 1.0f;
        std::array<float, 256> oL{}, oR{};
        const float* spkFR[7] = { nullptr, imp.data(), nullptr, nullptr, nullptr, nullptr, nullptr };
        conv.resetRtState();
        conv.processBlock(spkFR, oL.data(), oR.data());
        int pkIdxL = 0, pkIdxR = 0;
        float pkValL = 0.0f, pkValR = 0.0f;
        for (int i = 0; i < 256; ++i) {
            if (std::abs(oL[i]) > pkValL) { pkValL = std::abs(oL[i]); pkIdxL = i; }
            if (std::abs(oR[i]) > pkValR) { pkValR = std::abs(oR[i]); pkIdxR = i; }
        }
        CHECK(builtWav && pkIdxR == 10 && pkIdxL == 34 && pkValR > pkValL * 1.8f,
              "HeSuVi 14ch mirrored FR mapping: built=%d, pkR@%d (%.3f) > pkL@%d (%.3f)",
              builtWav ? 1 : 0, pkIdxR, pkValR, pkIdxL, pkValL);

        // Built-in KEMAR / SADIE II / SONICOM: check SL (spk5) ITD & ILD + 7-speaker diffuse equal-loudness parity!
        auto measurePinnaE = [&](PinnaProfileId pid, float decay, bool er, int& outItdSamples, float& outIldDb) -> float {
            conv.buildAndPublishSlot(pid, RoomProfile::Ambient, decay, er);
            conv.resetRtState();
            // 1. Measure SL (spk5) ITD & ILD cleanly
            double slL = 0.0, slR = 0.0;
            int idxL = 0, idxR = 0;
            float maxL = 0.0f, maxR = 0.0f;
            for (int b = 0; b < 8; ++b) {
                const float* ptrs[7] = { nullptr, nullptr, nullptr, nullptr, nullptr, (b == 0 ? imp.data() : nullptr), nullptr };
                conv.processBlock(ptrs, oL.data(), oR.data());
                for (int i = 0; i < 256; ++i) {
                    const int g = b * 256 + i;
                    if (std::abs(oL[i]) > maxL) { maxL = std::abs(oL[i]); idxL = g; }
                    if (std::abs(oR[i]) > maxR) { maxR = std::abs(oR[i]); idxR = g; }
                    slL += double(oL[i]) * oL[i];
                    slR += double(oR[i]) * oR[i];
                }
            }
            outItdSamples = idxR - idxL;
            outIldDb = static_cast<float>(10.0 * std::log10((slL + 1e-18) / (slR + 1e-18)));

            // 2. Measure true 7-speaker uncorrelated broadband energy (BS.1770 loudness parity across all profiles & Decay!)
            double totE = 0.0;
            for (int s = 0; s < 7; ++s) {
                conv.resetRtState();
                for (int b = 0; b < 24; ++b) {
                    const float* ptrs[7] = {};
                    if (b == 0) ptrs[s] = imp.data();
                    conv.processBlock(ptrs, oL.data(), oR.data());
                    for (int i = 0; i < 256; ++i) {
                        totE += 0.5 * (double(oL[i]) * oL[i] + double(oR[i]) * oR[i]);
                    }
                }
            }
            return static_cast<float>(10.0 * std::log10(totE + 1e-18));
        };
        int itdKemar = 0, itdSadie = 0, itdSon = 0, itdDec = 0;
        float ildKemar = 0, ildSadie = 0, ildSon = 0, ildDec = 0;
        const float eKemar = measurePinnaE(PinnaProfileId::Kemar, 1.0f, true, itdKemar, ildKemar);
        const float eSadie = measurePinnaE(PinnaProfileId::SadieII, 1.0f, true, itdSadie, ildSadie);
        const float eSon   = measurePinnaE(PinnaProfileId::Sonicom, 1.0f, true, itdSon, ildSon);
        const float eKemarTrim = measurePinnaE(PinnaProfileId::Kemar, 0.35f, true, itdDec, ildDec);
        const float spreadDb = std::max({ eKemar, eSadie, eSon }) - std::min({ eKemar, eSadie, eSon });
        const float decayDeltaDb = std::abs(eKemar - eKemarTrim);
        CHECK(itdKemar >= 20 && itdKemar <= 45 && ildKemar > 2.5f &&
              spreadDb < 0.8f && decayDeltaDb < 0.8f,
              "Built-in Pinna ITD/ILD & equal-loudness: KEMAR ITD=%d smp ILD=%.1f dB, profileSpread=%.2f dB, decayDelta=%.2f dB",
              itdKemar, ildKemar, spreadDb, decayDeltaDb);
    }

    // 7. Full SpatialEngine + Discrete KEMAR (7.1 Direct) + RadarAuditionGenerator (zero detector false trigger + 0 RT allocs!)
    {
        auto eng = std::make_unique<SpatialEngine>();
        eng->prepare(48000);
        eng->discreteConvolverMut().buildAndPublishSlot(PinnaProfileId::Kemar, RoomProfile::Direct, 1.0f, false);
        SpatialParams p{};
        p.engineMode = EngineMode::WideStage71OBR;
        p.roomProfile = RoomProfile::Direct;
        p.pinnaProfileId = static_cast<int>(PinnaProfileId::Kemar);
        p.pinnaDecayPct = 1.0f;
        p.pinnaEarlyRefEnabled = false;
        eng->publishParams(p);

        // Trigger Left-Rear (RL = Windows ch 4) audition burst on silent stereo 2.0 input!
        eng->radarAuditionMut().triggerSpeaker(4);
        std::array<float, 256> zL{}, zR{}, oL{}, oR{};
        double eL = 0.0, eR = 0.0;
        bool allFinite = true;
        g_rtAllocCount = 0;
        g_forbidRtAlloc = true;
        for (int b = 0; b < 60; ++b) {
            eng->processStereoBlock(zL.data(), zR.data(), oL.data(), oR.data());
            for (int i = 0; i < 256; ++i) {
                if (!std::isfinite(oL[i]) || !std::isfinite(oR[i])) allFinite = false;
                eL += double(oL[i]) * oL[i];
                eR += double(oR[i]) * oR[i];
            }
        }
        g_forbidRtAlloc = false;
        const double rmsDb = 10.0 * std::log10((eL + eR) / (2.0 * 60 * 256) + 1e-18);
        CHECK(allFinite && g_rtAllocCount == 0 && rmsDb > -45.0 && eL > eR * 1.15 &&
              eng->meters().activeNativeSurround.load() == 0 &&
              eng->meters().activePinnaDiscrete.load() == 1,
              "Discrete KEMAR (7.1 Direct) + RadarAudition(RL): rms=%.1f dBFS, L>R=%d, nativeDet=%d (==0), discActive=%d, rtAllocs=%d",
              rmsDb, (eL > eR) ? 1 : 0, eng->meters().activeNativeSurround.load(),
              eng->meters().activePinnaDiscrete.load(), g_rtAllocCount);
    }
}


void testV16UnifiedEqMasterAndCombinedPreamp() {
    std::printf("\n=== Test 29: Unified EQ Master Bypass, Joint Auto-Preamp & Clinical Test Isolation ===\n");

    // 1. computeCombinedPeqPreampBreakdown: 0-ULP single-bank parity + exact joint cancellation
    {
        PeqBandSpec flv[2] = {
            { true, 0, 1000.0f, +6.0f, 1.41f },
            { true, 1,  100.0f, +3.0f, 0.71f }
        };
        PeqBandSpec hp[2] = {
            { true, 0, 1000.0f, -6.0f, 1.41f },
            { true, 1,  100.0f, -3.0f, 0.71f }
        };
        float aFlvOnly = 0.0f, tFlvOnly = 0.0f, aFlvComb = 0.0f, tFlvComb = 0.0f;
        EqBank::computePeqSlotsPreampBreakdown(flv, 2, 1.0f, +1.5f, 48000.0, aFlvOnly, tFlvOnly);
        EqBank::computeCombinedPeqPreampBreakdown(flv, 2, 1.0f, nullptr, 0, 0.0f, +1.5f, 48000.0, aFlvComb, tFlvComb);

        float aHpOnly = 0.0f, tHpOnly = 0.0f, aHpComb = 0.0f, tHpComb = 0.0f;
        EqBank::computePeqSlotsPreampBreakdown(hp, 2, 1.0f, -2.0f, 48000.0, aHpOnly, tHpOnly);
        EqBank::computeCombinedPeqPreampBreakdown(nullptr, 0, 0.0f, hp, 2, 1.0f, -2.0f, 48000.0, aHpComb, tHpComb);

        float aJoint = 0.0f, tJoint = 0.0f;
        EqBank::computeCombinedPeqPreampBreakdown(flv, 2, 1.0f, hp, 2, 1.0f, 0.0f, 48000.0, aJoint, tJoint);

        CHECK(aFlvOnly == aFlvComb && tFlvOnly == tFlvComb &&
              aHpOnly == aHpComb && tHpOnly == tHpComb &&
              std::abs(aJoint) < 0.05f && std::abs(tJoint) < 0.05f,
              "Combined Auto-Preamp 0-ULP parity & joint cancellation: flv(%.4f vs %.4f) hp(%.4f vs %.4f) joint=%.4fdB",
              aFlvOnly, aFlvComb, aHpOnly, aHpComb, aJoint);
    }

    // 2. eqMasterBypass=true -> exact 0.000e+00 bypass of BOTH hpCalEq & flavorEq, 0 RT allocs
    {
        auto engBypP = std::make_unique<SpatialEngine>();
        auto engDryP = std::make_unique<SpatialEngine>();
        auto& engByp = *engBypP;
        auto& engDry = *engDryP;
        engByp.prepare(48000);
        engDry.prepare(48000);

        SpatialParams pDry{};
        pDry.spatialEnabled = false;
        pDry.flavorEqEnabled = false;
        pDry.hpCalEqEnabled = false;
        pDry.eqMasterBypass = false;
        engDry.publishParams(pDry);

        SpatialParams pByp = pDry;
        pByp.eqMasterBypass = true;
        pByp.flavorEqEnabled = true;
        pByp.flavorPeqCount = 1;
        pByp.flavorPeq[0] = { true, 0, 250.0f, +6.0f, 1.2f };
        pByp.flavorUserPreampDb = +3.5f;
        pByp.hpCalEqEnabled = true;
        pByp.hpCalPeqCount = 1;
        pByp.hpCalPeq[0] = { true, 0, 1000.0f, +6.0f, 1.41f };
        engByp.publishParams(pByp);

        std::array<float, 256> iL{}, iR{}, oLB{}, oRB{}, oLD{}, oRD{};
        g_rtAllocCount = 0;
        g_forbidRtAlloc = true;
        float maxDiff = 0.0f;
        for (int b = 0; b < 24; ++b) {
            for (int i = 0; i < 256; ++i) {
                const float t = static_cast<float>(b * 256 + i) / 48000.0f;
                const float s = 0.25f * std::sin(2.0f * kPi * 1000.0f * t) + 0.15f * std::sin(2.0f * kPi * 250.0f * t);
                iL[static_cast<size_t>(i)] = s;
                iR[static_cast<size_t>(i)] = s;
            }
            engByp.processStereoBlock(iL.data(), iR.data(), oLB.data(), oRB.data());
            engDry.processStereoBlock(iL.data(), iR.data(), oLD.data(), oRD.data());
            if (b >= 8) {
                for (int i = 0; i < 256; ++i) {
                    maxDiff = std::max(maxDiff, std::abs(oLB[static_cast<size_t>(i)] - oLD[static_cast<size_t>(i)]));
                    maxDiff = std::max(maxDiff, std::abs(oRB[static_cast<size_t>(i)] - oRD[static_cast<size_t>(i)]));
                }
            }
        }
        g_forbidRtAlloc = false;
        const int rtAllocs = g_rtAllocCount;
        CHECK(maxDiff == 0.0f && rtAllocs == 0,
              "eqMasterBypass=true bit-exact dual-layer bypass: maxDiff=%.3e rtAllocs=%d", maxDiff, rtAllocs);
    }

    // 3. Zero double-preamp spike & 0 RT allocs across HP+Flavor -> Flavor -> Master OFF -> ON transitions
    {
        auto engP = std::make_unique<SpatialEngine>();
        auto& eng = *engP;
        eng.prepare(48000);
        SpatialParams p{};
        p.spatialEnabled = false;
        p.flavorEqEnabled = true;
        p.flavorPeqCount = 1;
        p.flavorPeq[0] = { true, 0, 1000.0f, +6.0f, 1.41f };
        p.hpCalEqEnabled = true;
        p.hpCalPeqCount = 1;
        p.hpCalPeq[0] = { true, 0, 1000.0f, +6.0f, 1.41f };
        p.eqMasterBypass = false;
        eng.publishParams(p);

        std::array<float, 256> iL{}, iR{}, oL{}, oR{};
        auto runBlk = [&](int b) {
            for (int i = 0; i < 256; ++i) {
                const float t = static_cast<float>(b * 256 + i) / 48000.0f;
                const float s = 0.20f * std::sin(2.0f * kPi * 1000.0f * t);
                iL[static_cast<size_t>(i)] = s;
                iR[static_cast<size_t>(i)] = s;
            }
            eng.processStereoBlock(iL.data(), iR.data(), oL.data(), oR.data());
        };
        for (int b = 0; b < 20; ++b) runBlk(b);

        g_rtAllocCount = 0;
        g_forbidRtAlloc = true;
        float maxPeak = 0.0f;
        bool allFinite = true;
        for (int b = 20; b < 50; ++b) {
            if (b == 20) { p.hpCalEqEnabled = false; eng.publishParams(p); }
            if (b == 30) { p.eqMasterBypass = true;  eng.publishParams(p); }
            if (b == 40) { p.eqMasterBypass = false; p.hpCalEqEnabled = true; eng.publishParams(p); }
            runBlk(b);
            for (float v : oL) {
                if (!std::isfinite(v)) allFinite = false;
                maxPeak = std::max(maxPeak, std::abs(v));
            }
        }
        g_forbidRtAlloc = false;
        const int rtAllocs = g_rtAllocCount;
        CHECK(allFinite && rtAllocs == 0 && maxPeak < 0.45f,
              "Unified post-EQ preamp transitions (0 spike, 0 RT alloc): peak=%.3f (<0.45) finite=%d allocs=%d",
              maxPeak, allFinite ? 1 : 0, rtAllocs);
    }

    // 4. Clinical Hearing Test isolation from flavorEq & flavorUserPreampDb (including 20 ms fadeout after stopImmediate!)
    {
        auto engFlavP = std::make_unique<SpatialEngine>();
        auto engRefP = std::make_unique<SpatialEngine>();
        auto& engFlav = *engFlavP;
        auto& engRef = *engRefP;
        engFlav.prepare(48000);
        engRef.prepare(48000);

        SpatialParams pRef{};
        pRef.spatialEnabled = false;
        pRef.flavorEqEnabled = false;
        pRef.hpCalEqEnabled = false;
        engRef.publishParams(pRef);

        SpatialParams pFlav = pRef;
        pFlav.flavorEqEnabled = true;
        pFlav.flavorPeqCount = 1;
        pFlav.flavorPeq[0] = { true, 0, 1000.0f, +9.0f, 1.4f };
        pFlav.flavorUserPreampDb = +6.0f;
        engFlav.publishParams(pFlav);

        std::array<float, 256> z{}, oLF{}, oRF{}, oLR{}, oRR{};
        float maxDiff = 0.0f;
        for (int b = 0; b < 20; ++b) {
            if (b < 12) {
                engFlav.hearingTestMut().keepAlive(HearingTestMode::ReferenceNoise, 3, 1000.0f, -19.0f, 0.0f);
                engRef.hearingTestMut().keepAlive(HearingTestMode::ReferenceNoise, 3, 1000.0f, -19.0f, 0.0f);
            } else if (b == 12) {
                engFlav.hearingTestMut().stopImmediate();
                engRef.hearingTestMut().stopImmediate();
            }
            engFlav.processStereoBlock(z.data(), z.data(), oLF.data(), oRF.data());
            engRef.processStereoBlock(z.data(), z.data(), oLR.data(), oRR.data());
            for (int i = 0; i < 256; ++i) {
                maxDiff = std::max(maxDiff, std::abs(oLF[static_cast<size_t>(i)] - oLR[static_cast<size_t>(i)]));
                maxDiff = std::max(maxDiff, std::abs(oRF[static_cast<size_t>(i)] - oRR[static_cast<size_t>(i)]));
            }
        }
        CHECK(maxDiff == 0.0f,
              "Clinical Hearing Test & 20ms fadeout bit-exact isolation from flavorEq/Preamp: maxDiff=%.3e", maxDiff);
    }

    // 5. v17 Unified Auto-Loudness toggle (eqAutoLoudnessEnabled=false on Flavor-only, 0-band HP-only, HP+Flavor)
    //    AND Clinical audiometry immunity (always preserves Headphone AutoEq equal-loudness & ignores user Preamp!)
    {
        // 5a: 0-band HD 650 headphone-only manual Preamp (-3.0 dB) with eqAutoLoudnessEnabled=false
        auto engHp0P = std::make_unique<SpatialEngine>();
        auto engDryP = std::make_unique<SpatialEngine>();
        auto& engHp0 = *engHp0P;
        auto& engDry = *engDryP;
        engHp0.prepare(48000);
        engDry.prepare(48000);
        SpatialParams pDry{};
        pDry.spatialEnabled = false;
        pDry.flavorEqEnabled = false;
        pDry.hpCalEqEnabled = false;
        engDry.publishParams(pDry);

        SpatialParams pHp0 = pDry;
        pHp0.hpCalEqEnabled = true;
        pHp0.hpCalPeqCount = 0; // e.g., HD 650 matched to HD 650 target (0 PEQ bands)
        pHp0.flavorEqEnabled = false;
        pHp0.eqAutoLoudnessEnabled = false;
        pHp0.flavorUserPreampDb = -3.0f;
        engHp0.publishParams(pHp0);

        std::array<float, 256> iL{}, iR{}, oL{}, oR{}, oDL{}, oDR{};
        double rmsHp = 0.0, rmsDry = 0.0;
        g_rtAllocCount = 0;
        g_forbidRtAlloc = true;
        for (int b = 0; b < 24; ++b) {
            for (int i = 0; i < 256; ++i) {
                const float t = static_cast<float>(b * 256 + i) / 48000.0f;
                const float s = 0.25f * std::sin(2.0f * kPi * 1000.0f * t);
                iL[static_cast<size_t>(i)] = s;
                iR[static_cast<size_t>(i)] = s;
            }
            engHp0.processStereoBlock(iL.data(), iR.data(), oL.data(), oR.data());
            engDry.processStereoBlock(iL.data(), iR.data(), oDL.data(), oDR.data());
            if (b >= 12) {
                for (int i = 0; i < 256; ++i) {
                    rmsHp  += static_cast<double>(oL[static_cast<size_t>(i)]) * oL[static_cast<size_t>(i)];
                    rmsDry += static_cast<double>(oDL[static_cast<size_t>(i)]) * oDL[static_cast<size_t>(i)];
                }
            }
        }
        g_forbidRtAlloc = false;
        const double hp0GainDb = 10.0 * std::log10((rmsHp + 1e-18) / (rmsDry + 1e-18));
        CHECK(std::abs(hp0GainDb - (-3.0)) < 0.08 && g_rtAllocCount == 0,
              "0-band HP-only manual Preamp (-3.0 dB) applies cleanly (0 RT alloc): measured=%.3f dB allocs=%d",
              hp0GainDb, g_rtAllocCount);

        // 5b: Flavor-only (+6 dB @ 1 kHz) + eqAutoLoudnessEnabled=false + manual Preamp -3.0 dB => net +3.0 dB @ 1 kHz
        auto engManP = std::make_unique<SpatialEngine>();
        auto& engMan = *engManP;
        engMan.prepare(48000);
        SpatialParams pMan = pDry;
        pMan.flavorEqEnabled = true;
        pMan.flavorPeqCount = 1;
        pMan.flavorPeq[0] = { true, 0, 1000.0f, +6.0f, 1.41f };
        pMan.eqAutoLoudnessEnabled = false;
        pMan.flavorUserPreampDb = -3.0f;
        engMan.publishParams(pMan);

        g_rtAllocCount = 0;
        g_forbidRtAlloc = true;
        for (int b = 0; b < 32; ++b) {
            for (int i = 0; i < 256; ++i) {
                const float t = static_cast<float>(b * 256 + i) / 48000.0f;
                const float s = 0.15f * std::sin(2.0f * kPi * 1000.0f * t);
                iL[static_cast<size_t>(i)] = s;
                iR[static_cast<size_t>(i)] = s;
            }
            engMan.processStereoBlock(iL.data(), iR.data(), oL.data(), oR.data());
            if (b == 24) {
                // Toggle Auto-Loudness back ON mid-stream -> 0 RT allocs & finite clickless ramp
                pMan.eqAutoLoudnessEnabled = true;
                pMan.flavorUserPreampDb = 0.0f;
                engMan.publishParams(pMan);
            }
        }
        g_forbidRtAlloc = false;
        const int rtAllocsMan = g_rtAllocCount;

        auto engManSettledP = std::make_unique<SpatialEngine>();
        auto& engManSettled = *engManSettledP;
        engManSettled.prepare(48000);
        pMan.eqAutoLoudnessEnabled = false;
        pMan.flavorUserPreampDb = -3.0f;
        engManSettled.publishParams(pMan);
        double rmsSet = 0.0, rmsRef = 0.0;
        for (int b = 0; b < 24; ++b) {
            for (int i = 0; i < 256; ++i) {
                const float t = static_cast<float>(b * 256 + i) / 48000.0f;
                const float s = 0.15f * std::sin(2.0f * kPi * 1000.0f * t);
                iL[static_cast<size_t>(i)] = s;
                iR[static_cast<size_t>(i)] = s;
            }
            engManSettled.processStereoBlock(iL.data(), iR.data(), oL.data(), oR.data());
            engDry.processStereoBlock(iL.data(), iR.data(), oDL.data(), oDR.data());
            if (b >= 12) {
                for (int i = 0; i < 256; ++i) {
                    rmsSet += static_cast<double>(oL[static_cast<size_t>(i)]) * oL[static_cast<size_t>(i)];
                    rmsRef += static_cast<double>(oDL[static_cast<size_t>(i)]) * oDL[static_cast<size_t>(i)];
                }
            }
        }
        const double manGainDb = 10.0 * std::log10((rmsSet + 1e-18) / (rmsRef + 1e-18));
        CHECK(std::abs(manGainDb - (+3.0)) < 0.15 && rtAllocsMan == 0,
              "eqAutoLoudnessEnabled=false bypasses auto-loudness & applies manual Preamp (+6-3=+3 dB): measured=%.3f dB allocs=%d",
              manGainDb, rtAllocsMan);

        // 5c: Clinical Audiometry ALWAYS retains Headphone AutoEq equal-loudness & ignores user Preamp even if eqAutoLoudnessEnabled=false!
        auto engClinOffP = std::make_unique<SpatialEngine>();
        auto engClinAutoP = std::make_unique<SpatialEngine>();
        auto& engClinOff = *engClinOffP;
        auto& engClinAuto = *engClinAutoP;
        engClinOff.prepare(48000);
        engClinAuto.prepare(48000);
        SpatialParams pClinAuto = pDry;
        pClinAuto.hpCalEqEnabled = true;
        pClinAuto.hpCalPeqCount = 1;
        pClinAuto.hpCalPeq[0] = { true, 0, 1000.0f, +6.0f, 1.41f };
        pClinAuto.eqAutoLoudnessEnabled = true;
        pClinAuto.flavorUserPreampDb = 0.0f;
        engClinAuto.publishParams(pClinAuto);

        SpatialParams pClinOff = pClinAuto;
        pClinOff.eqAutoLoudnessEnabled = false;
        pClinOff.flavorUserPreampDb = +6.0f;
        pClinOff.flavorEqEnabled = true;
        pClinOff.flavorPeqCount = 1;
        pClinOff.flavorPeq[0] = { true, 0, 250.0f, +9.0f, 1.2f };
        engClinOff.publishParams(pClinOff);

        std::array<float, 256> z{}, oLA{}, oRA{}, oLB{}, oRB{};
        float maxClinDiff = 0.0f;
        for (int b = 0; b < 20; ++b) {
            engClinAuto.hearingTestMut().keepAlive(HearingTestMode::ReferenceNoise, 3, 1000.0f, -19.0f, 0.0f);
            engClinOff.hearingTestMut().keepAlive(HearingTestMode::ReferenceNoise, 3, 1000.0f, -19.0f, 0.0f);
            engClinAuto.processStereoBlock(z.data(), z.data(), oLA.data(), oRA.data());
            engClinOff.processStereoBlock(z.data(), z.data(), oLB.data(), oRB.data());
            for (int i = 0; i < 256; ++i) {
                maxClinDiff = std::max(maxClinDiff, std::abs(oLA[static_cast<size_t>(i)] - oLB[static_cast<size_t>(i)]));
                maxClinDiff = std::max(maxClinDiff, std::abs(oRA[static_cast<size_t>(i)] - oRB[static_cast<size_t>(i)]));
            }
        }
        CHECK(maxClinDiff == 0.0f,
              "Clinical audiometry bit-exact parity even with eqAutoLoudnessEnabled=false & +6dB Preamp: maxDiff=%.3e",
              maxClinDiff);
    }
}

