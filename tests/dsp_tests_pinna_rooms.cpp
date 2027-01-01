#include "dsp_test_common.h"

using namespace spatial;

void testV14NativeSofaImportAndHardening() {
    std::printf("\n=== Test 27: v1.4 Native AES69 .sofa Import, ITD/ILD, Hardening & 0.000e+00 OBR Parity ===\n");

    auto measureSpeakerItdIld = [](Discrete71Convolver& conv, int spkIdx,
                                   int& outPkL, int& outPkR, float& outIldLRDb, bool& outFinite) {
        std::array<float, 256> imp{};
        imp[0] = 1.0f;
        std::array<float, 256> oL{}, oR{};
        conv.resetRtState();
        double eL = 0.0, eR = 0.0;
        float maxL = 0.0f, maxR = 0.0f;
        outPkL = 0; outPkR = 0; outFinite = true;
        for (int b = 0; b < 12; ++b) {
            const float* ptrs[7] = {};
            if (b == 0) ptrs[spkIdx] = imp.data();
            conv.processBlock(ptrs, oL.data(), oR.data());
            for (int i = 0; i < 256; ++i) {
                if (!std::isfinite(oL[i]) || !std::isfinite(oR[i])) outFinite = false;
                const int g = b * 256 + i;
                if (std::abs(oL[i]) > maxL) { maxL = std::abs(oL[i]); outPkL = g; }
                if (std::abs(oR[i]) > maxR) { maxR = std::abs(oR[i]); outPkR = g; }
                eL += double(oL[i]) * oL[i];
                eR += double(oR[i]) * oR[i];
            }
        }
        outIldLRDb = static_cast<float>(10.0 * std::log10((eL + 1e-18) / (eR + 1e-18)));
    };

    auto measure7SpkEnergyDb = [](Discrete71Convolver& conv) -> float {
        std::array<float, 256> imp{};
        imp[0] = 1.0f;
        std::array<float, 256> oL{}, oR{};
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

    // 1. Unconditional adversarial & malformed buffer rejection (zero crash, clean Chinese error)
    {
        Discrete71Convolver conv;
        conv.prepare(48000, 1.0f);

        const auto rNull = conv.loadCustomSofaFromMemory(nullptr, 0, "null.sofa");
        const uint8_t tiny[4] = { 0x89, 'H', 'D', 'F' };
        const auto rTiny = conv.loadCustomSofaFromMemory(tiny, sizeof(tiny), "tiny.sofa");
        const char txt[] = "NOT_A_VALID_SOFA_OR_HDF5_FILE_CONTENT_1234567890";
        const auto rTxt = conv.loadCustomSofaFromMemory(reinterpret_cast<const uint8_t*>(txt), sizeof(txt), "bad.sofa");

        std::vector<uint8_t> truncHdf(48, 0xFF);
        const uint8_t hdfMagic[8] = { 0x89, 'H', 'D', 'F', '\r', '\n', 0x1A, '\n' };
        std::memcpy(truncHdf.data(), hdfMagic, 8);
        truncHdf[8] = 0; // Superblock version 0 with corrupt 0xFF fields
        const auto rTrunc = conv.loadCustomSofaFromMemory(truncHdf.data(), truncHdf.size(), "trunc_v0.sofa");

        std::vector<uint8_t> corruptV2(256, 0xFF);
        std::memcpy(corruptV2.data(), hdfMagic, 8);
        corruptV2[8] = 2; // Superblock version 2 with corrupt offsets
        corruptV2[9] = 8; // 8-byte offsets
        corruptV2[10] = 8; // 8-byte lengths
        const auto rV2 = conv.loadCustomSofaFromMemory(corruptV2.data(), corruptV2.size(), "corrupt_v2.sofa");

        const auto rMissing = conv.loadCustomFileFromPath(L"Z:\\nonexistent_dir_spatialstage\\missing.sofa");
        CHECK(!rNull.ok && !rTiny.ok && !rTxt.ok && !rTrunc.ok && !rV2.ok && !rMissing.ok &&
              !rTxt.errorMsg.empty() && !rTrunc.errorMsg.empty() && !conv.hasCustomWav(),
              "Malformed/truncated SOFA buffers & missing path rejected cleanly without crash");
    }

    // 2. Real AES69 SOFA fixtures from SPATIAL_MYSOFA_TEST_DIR
#ifdef SPATIAL_MYSOFA_TEST_DIR
    const std::filesystem::path mysofaDir(SPATIAL_MYSOFA_TEST_DIR);
    CHECK(std::filesystem::exists(mysofaDir), "SPATIAL_MYSOFA_TEST_DIR exists: %s", mysofaDir.string().c_str());

    const auto mitPath = mysofaDir / "share" / "MIT_KEMAR_normal_pinna.sofa";
    const auto cipicDelayPath = mysofaDir / "tests" / "CIPIC_subject_003_hrir_final_itdInDelayField.sofa";
    const auto pulsePath = mysofaDir / "tests" / "Pulse.sofa";
    const auto cve130Path = mysofaDir / "tests" / "fail-issue-130.sofa";
    const auto cve75Path = mysofaDir / "tests" / "fail-issue-75.sofa";

    // 2a. MIT_KEMAR_normal_pinna.sofa (44.1 kHz dry HRIR -> resampled to 48 kHz)
    {
        Discrete71Convolver conv;
        conv.prepare(48000, 1.0f);
        const auto lr = conv.loadCustomFileFromPath(mitPath.wstring());
        PinnaSlotMetrics mDirect{}, mAmbEr{};
        const bool bDirect = lr.ok && conv.buildAndPublishSlot(PinnaProfileId::CustomWav, RoomProfile::Direct, 1.0f, false, &mDirect);

        int pkSL_L = 0, pkSL_R = 0, pkSR_L = 0, pkSR_R = 0, pkFC_L = 0, pkFC_R = 0, pkFR_L = 0, pkFR_R = 0;
        float ildSL = 0, ildSR = 0, ildFC = 0, ildFR = 0;
        bool fSL = false, fSR = false, fFC = false, fFR = false;
        if (bDirect) {
            measureSpeakerItdIld(conv, 5, pkSL_L, pkSL_R, ildSL, fSL); // SL (+90)
            measureSpeakerItdIld(conv, 6, pkSR_L, pkSR_R, ildSR, fSR); // SR (-90)
            measureSpeakerItdIld(conv, 2, pkFC_L, pkFC_R, ildFC, fFC); // FC (0)
            measureSpeakerItdIld(conv, 1, pkFR_L, pkFR_R, ildFR, fFR); // FR (-30)
        }
        const int itdSL = pkSL_R - pkSL_L;
        const int itdSR = pkSR_L - pkSR_R;
        const int itdFR = pkFR_L - pkFR_R;
        const float eSofaDirect = bDirect ? measure7SpkEnergyDb(conv) : -99.0f;

        const bool bAmbEr = lr.ok && conv.buildAndPublishSlot(PinnaProfileId::CustomWav, RoomProfile::Ambient, 1.0f, true, &mAmbEr);
        const float eSofaAmbEr = bAmbEr ? measure7SpkEnergyDb(conv) : -99.0f;
        const bool bAmbTrim = lr.ok && conv.buildAndPublishSlot(PinnaProfileId::CustomWav, RoomProfile::Ambient, 0.35f, true);
        const float eSofaTrim = bAmbTrim ? measure7SpkEnergyDb(conv) : -99.0f;

        // Compare loudness parity against built-in KEMAR
        conv.buildAndPublishSlot(PinnaProfileId::Kemar, RoomProfile::Direct, 1.0f, false);
        const float eBuiltinKemar = measure7SpkEnergyDb(conv);

        CHECK(lr.ok && lr.isSofaFile && lr.origSampleRate == 44100 && lr.origChannels == 14 && lr.sofaMeasurements > 100 &&
              bDirect && mDirect.isSofaFile && mDirect.isDryHrir && mDirect.sampleRate == 48000 &&
              fSL && fSR && fFC && fFR &&
              itdSL >= 18 && itdSL <= 45 && ildSL > 2.0f &&
              itdSR >= 18 && itdSR <= 45 && ildSR < -2.0f &&
              itdFR >= 5 && ildFR < -0.3f &&
              std::abs(pkFC_L - pkFC_R) <= 3 && std::abs(ildFC) < 1.5f &&
              std::abs(eSofaDirect - eBuiltinKemar) < 1.8f &&
              bAmbEr && mAmbEr.activeTapCount > mDirect.activeTapCount &&
              std::abs(eSofaAmbEr - eSofaTrim) < 0.8f,
              "MIT_KEMAR .sofa: M=%d sr=%d dry=%d SL(ITD=%d ILD=%.1fdB) SR(ITD=%d ILD=%.1fdB) FR(ITD=%d) FC(d=%d ILD=%.2fdB) loudDelta=%.2fdB decayDelta=%.2fdB",
              lr.sofaMeasurements, lr.origSampleRate, mDirect.isDryHrir ? 1 : 0,
              itdSL, ildSL, itdSR, ildSR, itdFR, std::abs(pkFC_L - pkFC_R), ildFC,
              std::abs(eSofaDirect - eBuiltinKemar), std::abs(eSofaAmbEr - eSofaTrim));
    }

    // 2b. CIPIC_subject_003_hrir_final_itdInDelayField.sofa (Data.Delay fractional reconstruction + 20 deg gap!)
    {
        Discrete71Convolver conv;
        conv.prepare(48000, 1.0f);
        const auto lr = conv.loadCustomFileFromPath(cipicDelayPath.wstring());
        PinnaSlotMetrics m{};
        const bool built = lr.ok && conv.buildAndPublishSlot(PinnaProfileId::CustomWav, RoomProfile::Direct, 1.0f, false, &m);
        int pkSL_L = 0, pkSL_R = 0, pkSR_L = 0, pkSR_R = 0;
        float ildSL = 0, ildSR = 0;
        bool fSL = false, fSR = false;
        if (built) {
            measureSpeakerItdIld(conv, 5, pkSL_L, pkSL_R, ildSL, fSL);
            measureSpeakerItdIld(conv, 6, pkSR_L, pkSR_R, ildSR, fSR);
        }
        const int itdSL = pkSL_R - pkSL_L;
        const int itdSR = pkSR_L - pkSR_R;
        CHECK(lr.ok && lr.isSofaFile && built && fSL && fSR &&
              itdSL >= 15 && itdSL <= 48 && ildSL > 1.5f &&
              itdSR >= 15 && itdSR <= 48 && ildSR < -1.5f,
              "CIPIC itdInDelayField .sofa: Data.Delay reconstructed SL(ITD=%d smp ILD=%.1fdB) SR(ITD=%d smp ILD=%.1fdB)",
              itdSL, ildSL, itdSR, ildSR);
    }

    // 2c. Pulse.sofa deterministic load
    {
        Discrete71Convolver conv;
        conv.prepare(48000, 1.0f);
        const auto lr = conv.loadCustomFileFromPath(pulsePath.wstring());
        PinnaSlotMetrics m{};
        const bool built = lr.ok && conv.buildAndPublishSlot(PinnaProfileId::CustomWav, RoomProfile::Direct, 1.0f, false, &m);
        CHECK(lr.ok && lr.isSofaFile && built && m.isSofaFile,
              "Pulse.sofa loaded & built cleanly (M=%d sr=%d)", lr.sofaMeasurements, lr.origSampleRate);
    }

    // 2d. CVE malformed regression fixtures (fail-issue-130.sofa & fail-issue-75.sofa)
    {
        Discrete71Convolver conv;
        conv.prepare(48000, 1.0f);
        const auto r130 = conv.loadCustomFileFromPath(cve130Path.wstring());
        const auto r75  = conv.loadCustomFileFromPath(cve75Path.wstring());
        CHECK(!r130.ok && !r75.ok && !r130.errorMsg.empty() && !r75.errorMsg.empty(),
              "CVE fixtures rejected safely: fail-issue-130 (ok=%d), fail-issue-75 (ok=%d)",
              r130.ok ? 1 : 0, r75.ok ? 1 : 0);
    }

    // 2e. Unicode Chinese path loading + SOFA -> WAV -> clearCustomWav isSofaFile state transition
    {
        std::error_code ec;
        const auto tmpUnicode = std::filesystem::temp_directory_path(ec) / L"SpatialStage_测试耳模_人头.sofa";
        std::filesystem::copy_file(mitPath, tmpUnicode, std::filesystem::copy_options::overwrite_existing, ec);

        Discrete71Convolver conv;
        conv.prepare(48000, 1.0f);
        const auto rUni = conv.loadCustomFileFromPath(tmpUnicode.wstring());
        PinnaSlotMetrics mSofa{};
        const bool bSofa = rUni.ok && conv.buildAndPublishSlot(PinnaProfileId::CustomWav, RoomProfile::Direct, 1.0f, false, &mSofa);

        // Now load a minimal valid 14ch WAV over the SOFA slot and verify isSofaFile resets to false!
        constexpr int kF = 128, kC = 14;
        std::vector<uint8_t> wav(44 + kF * kC * 2, 0);
        auto w16 = [&](size_t o, uint16_t v) { wav[o] = v & 0xFF; wav[o + 1] = (v >> 8) & 0xFF; };
        auto w32 = [&](size_t o, uint32_t v) {
            wav[o] = v & 0xFF; wav[o + 1] = (v >> 8) & 0xFF;
            wav[o + 2] = (v >> 16) & 0xFF; wav[o + 3] = (v >> 24) & 0xFF;
        };
        std::memcpy(wav.data(), "RIFF", 4); w32(4, static_cast<uint32_t>(wav.size() - 8));
        std::memcpy(wav.data() + 8, "WAVEfmt ", 8);
        w32(16, 16); w16(20, 1); w16(22, kC); w32(24, 48000);
        w32(28, 48000 * kC * 2); w16(32, kC * 2); w16(34, 16);
        std::memcpy(wav.data() + 36, "data", 4); w32(40, kF * kC * 2);
        for (int c = 0; c < kC; ++c) w16(44 + (10 * kC + c) * 2, 16000);

        const auto rWav = conv.loadCustomWavFromMemory(wav.data(), wav.size(), "override.wav");
        PinnaSlotMetrics mWav{};
        const bool bWav = rWav.ok && conv.buildAndPublishSlot(PinnaProfileId::CustomWav, RoomProfile::Direct, 1.0f, false, &mWav);
        conv.clearCustomWav();
        std::filesystem::remove(tmpUnicode, ec);

        CHECK(rUni.ok && rUni.isSofaFile && bSofa && mSofa.isSofaFile &&
              rWav.ok && !rWav.isSofaFile && bWav && !mWav.isSofaFile && !conv.hasCustomWav(),
              "Unicode Chinese .sofa path & SOFA->WAV->Clear state toggle: uniOk=%d mSofa=%d mWav=%d cleared=%d",
              rUni.ok ? 1 : 0, mSofa.isSofaFile ? 1 : 0, mWav.isSofaFile ? 1 : 0, !conv.hasCustomWav() ? 1 : 0);
    }

    // 2f. Full SpatialEngine integration: 0 RT allocs in 2.0 & 7.1 + hot-swap + bit-exact 0.000e+00 OBR parity!
    {
        auto engRef = std::make_unique<SpatialEngine>();
        auto engTest = std::make_unique<SpatialEngine>();
        engRef->prepare(48000);
        engTest->prepare(48000);

        const auto lr = engTest->discreteConvolverMut().loadCustomFileFromPath(mitPath.wstring());
        const bool built = lr.ok && engTest->discreteConvolverMut().buildAndPublishSlot(
            PinnaProfileId::CustomWav, RoomProfile::Ambient, 0.75f, true);

        SpatialParams pSofa{};
        pSofa.spatialEnabled = true;
        pSofa.engineMode = EngineMode::WideStage3OA;
        pSofa.roomProfile = RoomProfile::Ambient;
        pSofa.pinnaProfileId = static_cast<int>(PinnaProfileId::CustomWav);
        pSofa.pinnaDecayPct = 0.75f;
        pSofa.pinnaEarlyRefEnabled = true;
        engTest->publishParams(pSofa);

        std::array<float, 256> inL{}, inR{}, oL{}, oR{};
        std::array<std::array<float, 256>, 8> in71{};
        const float* in71Ptrs[8] = {
            in71[0].data(), in71[1].data(), in71[2].data(), in71[3].data(),
            in71[4].data(), in71[5].data(), in71[6].data(), in71[7].data()
        };
        float* out2Ptrs[2] = { oL.data(), oR.data() };
        bool allFinite = true;
        double e20 = 0.0, e71 = 0.0;
        constexpr float kTwoPi = 6.28318530717958647692f;

        g_rtAllocCount = 0;
        g_forbidRtAlloc = true;
        // Stream 30 blocks of Stereo 2.0 (including 90 Hz LR4 crossover region + 1 kHz)
        for (int b = 0; b < 30; ++b) {
            for (int i = 0; i < 256; ++i) {
                const float t = static_cast<float>(b * 256 + i) / 48000.0f;
                inL[i] = 0.2f * std::sin(kTwoPi * 90.0f * t) + 0.15f * std::sin(kTwoPi * 1000.0f * t);
                inR[i] = 0.2f * std::sin(kTwoPi * 90.0f * t) + 0.15f * std::sin(kTwoPi * 1500.0f * t);
            }
            engTest->processStereoBlock(inL.data(), inR.data(), oL.data(), oR.data());
            for (int i = 0; i < 256; ++i) {
                if (!std::isfinite(oL[i]) || !std::isfinite(oR[i])) allFinite = false;
                e20 += double(oL[i]) * oL[i] + double(oR[i]) * oR[i];
            }
        }
        const int discActive20 = engTest->meters().activePinnaDiscrete.load();

        // Stream 30 blocks of Native 7.1 (with SL/SR + 90 Hz bass)
        for (int b = 0; b < 30; ++b) {
            for (auto& ch : in71) ch.fill(0.0f);
            for (int i = 0; i < 256; ++i) {
                const float t = static_cast<float>(b * 256 + i) / 48000.0f;
                in71[0][i] = 0.15f * std::sin(kTwoPi * 90.0f * t);
                in71[6][i] = 0.22f * std::sin(kTwoPi * 1200.0f * t); // SL
                in71[7][i] = 0.12f * std::sin(kTwoPi * 800.0f * t);  // SR
            }
            engTest->processBlock(in71Ptrs, 8, out2Ptrs, 2);
            for (int i = 0; i < 256; ++i) {
                if (!std::isfinite(oL[i]) || !std::isfinite(oR[i])) allFinite = false;
                e71 += double(oL[i]) * oL[i] + double(oR[i]) * oR[i];
            }
        }
        const int discActive71 = engTest->meters().activePinnaDiscrete.load();

        // Hot-switch back to ObrDefault while streaming (zero allocs, clickless!)
        SpatialParams pDef{};
        pDef.spatialEnabled = true;
        pDef.engineMode = EngineMode::WideStage3OA;
        pDef.roomProfile = RoomProfile::Ambient;
        pDef.pinnaProfileId = static_cast<int>(PinnaProfileId::ObrDefault);
        engTest->publishParams(pDef);
        for (int b = 0; b < 16; ++b) {
            engTest->processStereoBlock(inL.data(), inR.data(), oL.data(), oR.data());
            for (int i = 0; i < 256; ++i) {
                if (!std::isfinite(oL[i]) || !std::isfinite(oR[i])) allFinite = false;
            }
        }
        g_forbidRtAlloc = false;
        const int rtAllocs = g_rtAllocCount;
        const int discAfterOff = engTest->meters().activePinnaDiscrete.load();

        // Bit-exact 0.000e+00 OBR parity check vs untouched reference engine!
        engRef->publishParams(pDef);
        engRef->reset();
        engTest->reset();
        float maxDiff20 = 0.0f, maxDiff71 = 0.0f;
        std::array<float, 256> refL{}, refR{};
        float* ref2Ptrs[2] = { refL.data(), refR.data() };
        for (int b = 0; b < 24; ++b) {
            for (int i = 0; i < 256; ++i) {
                const float t = static_cast<float>(b * 256 + i) / 48000.0f;
                inL[i] = 0.25f * std::sin(kTwoPi * 440.0f * t) + 0.1f * std::sin(kTwoPi * 2600.0f * t);
                inR[i] = 0.25f * std::sin(kTwoPi * 660.0f * t) + 0.1f * std::sin(kTwoPi * 3100.0f * t);
            }
            engRef->processStereoBlock(inL.data(), inR.data(), refL.data(), refR.data());
            engTest->processStereoBlock(inL.data(), inR.data(), oL.data(), oR.data());
            for (int i = 0; i < 256; ++i) {
                maxDiff20 = std::max(maxDiff20, std::abs(refL[i] - oL[i]));
                maxDiff20 = std::max(maxDiff20, std::abs(refR[i] - oR[i]));
            }
        }
        engRef->reset();
        engTest->reset();
        for (int b = 0; b < 24; ++b) {
            for (auto& ch : in71) ch.fill(0.0f);
            for (int i = 0; i < 256; ++i) {
                const float t = static_cast<float>(b * 256 + i) / 48000.0f;
                in71[0][i] = 0.2f * std::sin(kTwoPi * 500.0f * t);
                in71[1][i] = 0.2f * std::sin(kTwoPi * 700.0f * t);
                in71[6][i] = 0.2f * std::sin(kTwoPi * 1100.0f * t);
                in71[7][i] = 0.2f * std::sin(kTwoPi * 1300.0f * t);
            }
            engRef->processBlock(in71Ptrs, 8, ref2Ptrs, 2);
            engTest->processBlock(in71Ptrs, 8, out2Ptrs, 2);
            for (int i = 0; i < 256; ++i) {
                maxDiff71 = std::max(maxDiff71, std::abs(refL[i] - oL[i]));
                maxDiff71 = std::max(maxDiff71, std::abs(refR[i] - oR[i]));
            }
        }
        CHECK(built && allFinite && rtAllocs == 0 && e20 > 1.0 && e71 > 1.0 &&
              discActive20 == 1 && discActive71 == 1 && discAfterOff == 0 &&
              maxDiff20 == 0.0f && maxDiff71 == 0.0f,
              "SpatialEngine SOFA integration + OBR bit-exact parity: rtAllocs=%d disc20=%d disc71=%d off=%d diff20=%.3e diff71=%.3e",
              rtAllocs, discActive20, discActive71, discAfterOff, maxDiff20, maxDiff71);
    }
#endif

    // 3. Optional local full-corpus torture sweep (when SPATIAL_SOFA_EXTRA_CORPUS_DIR env var is set)
    if (const char* extraDir = std::getenv("SPATIAL_SOFA_EXTRA_CORPUS_DIR"); extraDir && *extraDir) {
        std::printf("  [INFO] Running extended SOFA torture corpus in %s\n", extraDir);
        Discrete71Convolver conv;
        conv.prepare(48000, 1.0f);
        int totalFiles = 0, loadedOk = 0, failIssueTotal = 0, failIssueRejected = 0, badBuild = 0;
        std::vector<std::filesystem::path> files;
        for (const auto& ent : std::filesystem::directory_iterator(extraDir)) {
            if (ent.is_regular_file() && ent.path().extension() == ".sofa") {
                files.push_back(ent.path());
            }
        }
        std::sort(files.begin(), files.end());
        for (const auto& f : files) {
            ++totalFiles;
            const std::string fname = f.filename().string();
            const bool isFailIssue = (fname.rfind("fail-issue-", 0) == 0);
            const auto t0 = std::chrono::steady_clock::now();
            const auto lr = conv.loadCustomFileFromPath(f.wstring());
            const double loadMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
            if (isFailIssue) {
                ++failIssueTotal;
                if (!lr.ok) ++failIssueRejected;
                else std::printf("    [WARN] %s unexpectedly loaded!\n", fname.c_str());
                continue;
            }
            if (lr.ok) {
                ++loadedOk;
                PinnaSlotMetrics m{};
                const bool built = conv.buildAndPublishSlot(PinnaProfileId::CustomWav, RoomProfile::Direct, 1.0f, false, &m);
                int pkL = 0, pkR = 0;
                float ild = 0.0f;
                bool fin = false;
                if (built) measureSpeakerItdIld(conv, 5, pkL, pkR, ild, fin);
                if (!built || !fin) ++badBuild;
                std::printf("    [CORPUS OK] %-52s M=%5d sr=%5d N=%5d dry=%d load=%.1fms SL_ITD=%d ILD=%.1fdB\n",
                            fname.c_str(), lr.sofaMeasurements, lr.origSampleRate, lr.origFrames,
                            m.isDryHrir ? 1 : 0, loadMs, pkR - pkL, ild);
            } else {
                std::printf("    [CORPUS REJ] %-51s load=%.1fms msg=%s\n",
                            fname.c_str(), loadMs, lr.errorMsg.c_str());
            }
        }
        CHECK(totalFiles > 0 && failIssueRejected == failIssueTotal && badBuild == 0 && loadedOk >= 6,
              "Extended SOFA corpus sweep: total=%d loadedOk=%d badBuild=%d failIssuesRejected=%d/%d",
              totalFiles, loadedOk, badBuild, failIssueRejected, failIssueTotal);
    }
}

void testV15Phase2Sofa3OAMagLSAndRoom() {
    std::printf("\n=== Test 28: v1.5 Phase 2 Native .sofa -> 3OA MagLS, 3OA SH-Room & Full Engine Parity ===\n");

    // 1. Exact 16x24=384 Gauss-Legendre x Uniform-Azimuth quadrature orthogonality (< 1e-14)
    {
        const double orthoErr = CustomSofa3OADecoder::verifyQuadratureOrthogonalityError();
        CHECK(std::isfinite(orthoErr) && orthoErr < 1e-13,
              "384-pt Gauss-Legendre 3OA quadrature orthogonality error=%.3e (< 1e-13)", orthoErr);
    }

#ifdef SPATIAL_MYSOFA_TEST_DIR
    const std::filesystem::path testDir(SPATIAL_MYSOFA_TEST_DIR);
    const auto mitPath = testDir / "share" / "MIT_KEMAR_normal_pinna.sofa";
    const auto cipicDelayPath = testDir / "tests" / "CIPIC_subject_003_hrir_final_itdInDelayField.sofa";

    auto synthesizeDry3OADirImpulse = [](const DryEar3OASnapshot& snap, float azDeg, float elDeg,
                                         int outLen, std::vector<float>& outL, std::vector<float>& outR) {
        float sh[16]{};
        WideStage3OAUpmixer::computeFullSH3(azDeg * (kPi / 180.0f), elDeg * (kPi / 180.0f), sh);
        const size_t nIr = snap.shL[0].size();
        const size_t nOut = std::max(static_cast<size_t>(outLen), nIr);
        outL.assign(nOut, 0.0f);
        outR.assign(nOut, 0.0f);
        for (int q = 0; q < 16; ++q) {
            const float w = sh[q];
            const auto& sL = snap.shL[static_cast<size_t>(q)];
            const auto& sR = snap.shR[static_cast<size_t>(q)];
            for (size_t i = 0; i < std::min(nIr, sL.size()); ++i) {
                outL[i] += w * sL[i];
                outR[i] += w * sR[i];
            }
        }
    };

    auto measureAdj3OADirImpulse = [](AdjustableRoom3OADecoder& adj, const AdjustableRoomSpecKey& key,
                                      float azDeg, float elDeg, int numBlocks,
                                      std::vector<float>& outL, std::vector<float>& outR,
                                      AdjustableRoomMetrics* outMet = nullptr) {
        adj.resetRtState();
        AdjustableRoomMetrics met{};
        adj.prepareBlockRt(true, key, false, met);
        if (outMet) *outMet = met;
        float sh[16]{};
        WideStage3OAUpmixer::computeFullSH3(azDeg * (kPi / 180.0f), elDeg * (kPi / 180.0f), sh);
        std::array<std::array<float, 256>, 16> ambBuf{}, dirBuf{};
        const float* ambPtrs[16]{};
        const float* dirPtrs[16]{};
        for (int q = 0; q < 16; ++q) {
            ambPtrs[q] = ambBuf[static_cast<size_t>(q)].data();
            dirPtrs[q] = dirBuf[static_cast<size_t>(q)].data();
        }
        outL.assign(static_cast<size_t>(numBlocks) * 256u, 0.0f);
        outR.assign(static_cast<size_t>(numBlocks) * 256u, 0.0f);
        for (int b = 0; b < numBlocks; ++b) {
            for (int q = 0; q < 16; ++q) {
                ambBuf[static_cast<size_t>(q)].fill(0.0f);
                if (b == 0) ambBuf[static_cast<size_t>(q)][0] = sh[q];
            }
            adj.processDual3OA(ambPtrs, dirPtrs, false,
                               outL.data() + static_cast<size_t>(b) * 256u,
                               outR.data() + static_cast<size_t>(b) * 256u);
        }
    };

    auto analyzeImpulse = [](const std::vector<float>& L, const std::vector<float>& R,
                             int& pkL, int& pkR, int& lfItdSamples, float& ildDb, bool& allFinite) {
        pkL = 0; pkR = 0;
        float maxL = 0.0f, maxR = 0.0f;
        double eL = 0.0, eR = 0.0;
        allFinite = true;
        for (size_t i = 0; i < L.size(); ++i) {
            if (!std::isfinite(L[i]) || !std::isfinite(R[i])) allFinite = false;
            const float aL = std::abs(L[i]), aR = std::abs(R[i]);
            if (aL > maxL) { maxL = aL; pkL = static_cast<int>(i); }
            if (aR > maxR) { maxR = aR; pkR = static_cast<int>(i); }
            eL += double(L[i]) * L[i];
            eR += double(R[i]) * R[i];
        }
        ildDb = static_cast<float>(10.0 * std::log10((eL + 1e-18) / (eR + 1e-18)));

        // Perceptual low-frequency ITD (< 1.2 kHz 4th-order cascaded LPF cross-correlation,
        // Katz & Noisternig 2014 / Schorkhuber 2018): isolates Rayleigh ITD band cleanly even on
        // free-field pinna datasets with +8 dB 4-8 kHz concha resonance; lag > 0 => R after L (+az left!).
        const double w0 = 2.0 * double(kPi) * 1200.0 / 48000.0;
        const double cw = std::cos(w0), sw = std::sin(w0);
        const double alpha = sw / (2.0 * 0.70710678);
        const double a0 = 1.0 + alpha;
        const double b0 = (1.0 - cw) * 0.5 / a0, b1 = (1.0 - cw) / a0, b2 = b0;
        const double a1 = (-2.0 * cw) / a0, a2 = (1.0 - alpha) / a0;
        auto lpf = [&](const std::vector<float>& src) {
            std::vector<double> dst(src.size(), 0.0);
            double z1a = 0.0, z2a = 0.0, z1b = 0.0, z2b = 0.0;
            for (size_t i = 0; i < src.size(); ++i) {
                const double x = static_cast<double>(src[i]);
                const double y1 = b0 * x + z1a;
                z1a = b1 * x - a1 * y1 + z2a;
                z2a = b2 * x - a2 * y1;
                const double y2 = b0 * y1 + z1b;
                z1b = b1 * y1 - a1 * y2 + z2b;
                z2b = b2 * y1 - a2 * y2;
                dst[i] = y2;
            }
            return dst;
        };
        const auto lpL = lpf(L);
        const auto lpR = lpf(R);
        constexpr int kMaxLag = 64;
        int bestLag = 0;
        double bestCorr = -1e30;
        for (int lag = -kMaxLag; lag <= kMaxLag; ++lag) {
            double c = 0.0;
            for (size_t i = 0; i < lpL.size(); ++i) {
                const int j = static_cast<int>(i) + lag;
                if (j >= 0 && j < static_cast<int>(lpR.size())) c += lpL[i] * lpR[static_cast<size_t>(j)];
            }
            if (c > bestCorr) { bestCorr = c; bestLag = lag; }
        }
        lfItdSamples = bestLag;
    };

    auto measureAdj3OADiffuseBs1770 = [](AdjustableRoom3OADecoder& adj, const AdjustableRoomSpecKey& key) -> double {
        std::array<std::vector<float>, 16> shL, shR;
        std::array<std::array<float, 256>, 16> ambBuf{}, dirBuf{};
        const float* ambPtrs[16]{};
        const float* dirPtrs[16]{};
        for (int q = 0; q < 16; ++q) {
            ambPtrs[q] = ambBuf[static_cast<size_t>(q)].data();
            dirPtrs[q] = dirBuf[static_cast<size_t>(q)].data();
        }
        constexpr int kBlocks = 48; // 256 ms @ 48k
        AdjustableRoomMetrics met{};
        for (int q = 0; q < 16; ++q) {
            adj.resetRtState();
            adj.prepareBlockRt(true, key, false, met);
            shL[static_cast<size_t>(q)].assign(kBlocks * 256u, 0.0f);
            shR[static_cast<size_t>(q)].assign(kBlocks * 256u, 0.0f);
            for (int b = 0; b < kBlocks; ++b) {
                for (int k = 0; k < 16; ++k) ambBuf[static_cast<size_t>(k)].fill(0.0f);
                if (b == 0) ambBuf[static_cast<size_t>(q)][0] = 1.0f;
                adj.processDual3OA(ambPtrs, dirPtrs, false,
                                   shL[static_cast<size_t>(q)].data() + b * 256u,
                                   shR[static_cast<size_t>(q)].data() + b * 256u);
            }
        }
        return CustomSofa3OADecoder::measure3OABs1770DiffuseEnergy(shL, shR, 48000);
    };

    // 2. MIT_KEMAR_normal_pinna.sofa: 3OA MagLS compile, LF ITD & HF ILD, MagLS HF fidelity vs raw SOFA,
    //    3OA Room Reflections, non-mono center-vocal late tail, and exact OBR 3-room BS.1770 loudness parity!
    {
        auto eng = std::make_unique<SpatialEngine>();
        eng->prepare(48000);
        const auto t0 = std::chrono::steady_clock::now();
        const auto lr = eng->loadCustomPinnaFromPath(mitPath.wstring());
        const double loadMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();

        // Measure OBR KU100 3OA reference BS.1770 energies for {Ambient, Direct, Reverberant}
        Obr3OAPool obrRef;
        obrRef.prepare(48000, 256);
        double obrE[3] = { 1.0, 1.0, 1.0 };
        {
            std::array<std::vector<float>, 16> shL, shR;
            std::array<std::array<float, 256>, 16> ambBuf{}, dirBuf{};
            const float* ambPtrs[16]{};
            const float* dirPtrs[16]{};
            for (int q = 0; q < 16; ++q) {
                ambPtrs[q] = ambBuf[static_cast<size_t>(q)].data();
                dirPtrs[q] = dirBuf[static_cast<size_t>(q)].data();
            }
            for (int r = 0; r < 3; ++r) {
                const RoomProfile rp = static_cast<RoomProfile>(r);
                constexpr int kBlks = 48;
                for (int q = 0; q < 16; ++q) {
                    obrRef.clearProfileState(rp);
                    shL[static_cast<size_t>(q)].assign(kBlks * 256u, 0.0f);
                    shR[static_cast<size_t>(q)].assign(kBlks * 256u, 0.0f);
                    for (int b = 0; b < kBlks; ++b) {
                        for (int k = 0; k < 16; ++k) ambBuf[static_cast<size_t>(k)].fill(0.0f);
                        if (b == 0) ambBuf[static_cast<size_t>(q)][0] = 1.0f;
                        obrRef.decode3OA(rp, ambPtrs,
                                         shL[static_cast<size_t>(q)].data() + b * 256u,
                                         shR[static_cast<size_t>(q)].data() + b * 256u, false);
                    }
                }
                obrE[r] = CustomSofa3OADecoder::measure3OABs1770DiffuseEnergy(shL, shR, 48000);
            }
        }

        const auto snap = eng->customSofa3OA().copyDryEarSnapshot();
        const bool bDir = lr.ok && lr.supports3OA && (snap != nullptr) && !snap->shL[0].empty();

        std::vector<float> lP90, rP90, lM90, rM90, l0, r0;
        int pkL_p90 = 0, pkR_p90 = 0, pkL_m90 = 0, pkR_m90 = 0, pkL_0 = 0, pkR_0 = 0;
        int itdP90 = 0, itdM90 = 0, itd0 = 0;
        float ildP90 = 0.0f, ildM90 = 0.0f, ild0 = 0.0f;
        bool finP90 = false, finM90 = false, fin0 = false;
        if (bDir) {
            synthesizeDry3OADirImpulse(*snap, +90.0f, 0.0f, 2048, lP90, rP90);
            synthesizeDry3OADirImpulse(*snap, -90.0f, 0.0f, 2048, lM90, rM90);
            synthesizeDry3OADirImpulse(*snap,   0.0f, 0.0f, 2048, l0, r0);
            analyzeImpulse(lP90, rP90, pkL_p90, pkR_p90, itdP90, ildP90, finP90);
            analyzeImpulse(lM90, rM90, pkL_m90, pkR_m90, itdM90, ildM90, finM90);
            analyzeImpulse(l0, r0, pkL_0, pkR_0, itd0, ild0, fin0);
        }

        // MagLS HF Diffuse Fidelity: compare 3OA MagLS (4-12 kHz vs 300-1500 Hz) against raw SOFA diffuse field!
        double hfDeltaDb = -99.0;
        double rawSofaHfTiltDb = 0.0;
        if (bDir) {
            std::ifstream ifs(mitPath, std::ios::binary);
            std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
            ParsedSofaData parsed = parseSofaFromMemory(bytes.data(), bytes.size());
            if (parsed.ok) {
                constexpr int kN = 1024;
                std::vector<double> rawPow(kN / 2 + 1, 0.0);
                const size_t stride = std::max<size_t>(1u, parsed.shellMeas.size() / 96u);
                for (size_t i = 0; i < parsed.shellMeas.size(); i += stride) {
                    const size_t mi = parsed.shellMeas[i]->idx;
                    for (int ear = 0; ear < 2; ++ear) {
                        const float* ir = parsed.earIrPtr(mi, ear);
                        for (int bin = 1; bin <= kN / 2; ++bin) {
                            const double f = static_cast<double>(bin) * parsed.rawSr / kN;
                            if (f < 280.0 || f > 12500.0) continue;
                            double re = 0.0, im = 0.0;
                            const double w = -2.0 * double(kPi) * bin / kN;
                            for (size_t t = 0; t < std::min<size_t>(parsed.N, kN); ++t) {
                                re += ir[t] * std::cos(w * t);
                                im += ir[t] * std::sin(w * t);
                            }
                            rawPow[static_cast<size_t>(bin)] += re * re + im * im;
                        }
                    }
                }
                double rMid = 0.0, rHf = 0.0; int cM = 0, cH = 0;
                for (int bin = 1; bin <= kN / 2; ++bin) {
                    const double f = static_cast<double>(bin) * parsed.rawSr / kN;
                    if (f >= 300.0 && f <= 1500.0) { rMid += rawPow[static_cast<size_t>(bin)]; ++cM; }
                    else if (f >= 4000.0 && f <= 12000.0) { rHf += rawPow[static_cast<size_t>(bin)]; ++cH; }
                }
                rawSofaHfTiltDb = 10.0 * std::log10((rHf / std::max(1, cH) + 1e-18) / (rMid / std::max(1, cM) + 1e-18));
            }

            constexpr int kN = 1024;
            std::vector<double> powSpec(kN / 2 + 1, 0.0);
            for (int q = 0; q < 16; ++q) {
                const int ord = (q == 0) ? 0 : (q < 4 ? 1 : (q < 9 ? 2 : 3));
                const double sn3dW = 1.0 / static_cast<double>(2 * ord + 1);
                const auto& iL = snap->shL[static_cast<size_t>(q)];
                const auto& iR = snap->shR[static_cast<size_t>(q)];
                const int nLen = std::min<int>(kN, static_cast<int>(iL.size()));
                for (int bin = 1; bin <= kN / 2; ++bin) {
                    const double f = static_cast<double>(bin) * 48000.0 / kN;
                    if (f < 280.0 || f > 12500.0) continue;
                    double reL = 0, imL = 0, reR = 0, imR = 0;
                    const double w = -2.0 * double(kPi) * bin / kN;
                    for (int t = 0; t < nLen; ++t) {
                        const double c = std::cos(w * t), s = std::sin(w * t);
                        reL += iL[static_cast<size_t>(t)] * c; imL += iL[static_cast<size_t>(t)] * s;
                        reR += iR[static_cast<size_t>(t)] * c; imR += iR[static_cast<size_t>(t)] * s;
                    }
                    powSpec[static_cast<size_t>(bin)] += sn3dW * (reL * reL + imL * imL + reR * reR + imR * imR);
                }
            }
            double sumMid = 0.0, sumHf = 0.0;
            int cntMid = 0, cntHf = 0;
            for (int bin = 1; bin <= kN / 2; ++bin) {
                const double f = static_cast<double>(bin) * 48000.0 / kN;
                if (f >= 300.0 && f <= 1500.0) { sumMid += powSpec[static_cast<size_t>(bin)]; ++cntMid; }
                else if (f >= 4000.0 && f <= 12000.0) { sumHf += powSpec[static_cast<size_t>(bin)]; ++cntHf; }
            }
            hfDeltaDb = 10.0 * std::log10((sumHf / std::max(1, cntHf) + 1e-18) /
                                          (sumMid / std::max(1, cntMid) + 1e-18));
        }
        const double magLsHfErrDb = hfDeltaDb - rawSofaHfTiltDb;

        const double eDir = bDir ? CustomSofa3OADecoder::measure3OABs1770DiffuseEnergy(snap->shL, snap->shR, 48000) : 0.0;

        // Unified AdjustableRoom3OADecoder 3OA Room Reflections for custom 3D .sofa:
        // Direct, Ambient, Ambient 35% Decay, Reverberant + Non-Mono 0-deg Late Tail!
        AdjustableRoom3OADecoder adj;
        adj.prepare(48000, obrRef, static_cast<float>(obrE[static_cast<int>(RoomProfile::Ambient)]));
        if (bDir) adj.setCustomDryEar3OA(snap, 1u);

        auto buildRoom = [&](RoomProfile rp, float decayPct, bool erOn, AdjustableRoomSpecKey& outKey) {
            outKey = AdjustableRoomSpecKey{};
            outKey.earId = static_cast<int>(PinnaProfileId::CustomWav);
            outKey.earEpoch = 1u;
            outKey.room = VirtualRoom::ListeningRoom;
            outKey.profile = rp;
            outKey.distCm = 150;
            outKey.decayPctQ = static_cast<int>(std::lround(decayPct * 100.0f));
            outKey.earlyRefOn = erOn;
            adj.requestBuildAsync(VirtualRoom::ListeningRoom, rp, 1.5f, outKey.earId, 1u, decayPct, erOn);
            adj.waitForIdle();
        };

        AdjustableRoomMetrics mDir{}, mAmb{}, mAmbTrim{}, mRev{};
        AdjustableRoomSpecKey kDir{}, kAmb{}, kAmbTrim{}, kRev{};
        std::vector<float> tmpL, tmpR, amb0L, amb0R, rev0L, rev0R;
        double ambTailRelDb = -99.0, ambIaccLate = 1.0, revTailRelDb = -99.0, revIaccLate = 1.0;
        double eAmb = 0.0, eAmbTrim = 0.0, eRev = 0.0;

        if (bDir) {
            buildRoom(RoomProfile::Direct, 1.0f, false, kDir);
            measureAdj3OADirImpulse(adj, kDir, 0.0f, 0.0f, 8, tmpL, tmpR, &mDir);

            buildRoom(RoomProfile::Ambient, 1.0f, true, kAmb);
            eAmb = measureAdj3OADiffuseBs1770(adj, kAmb);
            measureAdj3OADirImpulse(adj, kAmb, 0.0f, 0.0f, 48, amb0L, amb0R, &mAmb);
            int pk0L = 0, pk0R = 0, i0 = 0; float d0 = 0.0f; bool f0 = false;
            analyzeImpulse(amb0L, amb0R, pk0L, pk0R, i0, d0, f0);
            const size_t tStart = static_cast<size_t>(std::max(pk0L, pk0R)) + 1152u;
            double eDirect = 0.0, eTailL = 0.0, eTailR = 0.0, cross = 0.0;
            for (size_t i = 0; i < std::min(tStart, amb0L.size()); ++i) {
                eDirect += double(amb0L[i]) * amb0L[i] + double(amb0R[i]) * amb0R[i];
            }
            for (size_t i = tStart; i < amb0L.size(); ++i) {
                eTailL += double(amb0L[i]) * amb0L[i];
                eTailR += double(amb0R[i]) * amb0R[i];
                cross  += double(amb0L[i]) * amb0R[i];
            }
            ambTailRelDb = 10.0 * std::log10((eTailL + eTailR + 1e-18) / (eDirect + 1e-18));
            ambIaccLate = std::abs(cross) / std::sqrt(std::max(eTailL * eTailR, 1e-24));

            buildRoom(RoomProfile::Ambient, 0.35f, true, kAmbTrim);
            eAmbTrim = measureAdj3OADiffuseBs1770(adj, kAmbTrim);
            measureAdj3OADirImpulse(adj, kAmbTrim, 0.0f, 0.0f, 8, tmpL, tmpR, &mAmbTrim);

            buildRoom(RoomProfile::Reverberant, 1.0f, true, kRev);
            eRev = measureAdj3OADiffuseBs1770(adj, kRev);
            measureAdj3OADirImpulse(adj, kRev, 0.0f, 0.0f, 64, rev0L, rev0R, &mRev);
            analyzeImpulse(rev0L, rev0R, pk0L, pk0R, i0, d0, f0);
            const size_t tStartR = static_cast<size_t>(std::max(pk0L, pk0R)) + 1152u;
            double eDirectR = 0.0, eTailLR = 0.0, eTailRR = 0.0, crossR = 0.0;
            for (size_t i = 0; i < std::min(tStartR, rev0L.size()); ++i) {
                eDirectR += double(rev0L[i]) * rev0L[i] + double(rev0R[i]) * rev0R[i];
            }
            for (size_t i = tStartR; i < rev0L.size(); ++i) {
                eTailLR += double(rev0L[i]) * rev0L[i];
                eTailRR += double(rev0R[i]) * rev0R[i];
                crossR  += double(rev0L[i]) * rev0R[i];
            }
            revTailRelDb = 10.0 * std::log10((eTailLR + eTailRR + 1e-18) / (eDirectR + 1e-18));
            revIaccLate = std::abs(crossR) / std::sqrt(std::max(eTailLR * eTailRR, 1e-24));
        }

        // Dry compiler locks to OBR Direct; unified AdjustableRoom3OADecoder locks ALL wet rooms to OBR Ambient (Parseval)!
        const double dDirVsObrDb  = 10.0 * std::log10((eDir + 1e-18) / (obrE[static_cast<int>(RoomProfile::Direct)] + 1e-18));
        const double dAmbVsObrDb  = 10.0 * std::log10((eAmb + 1e-18) / (obrE[static_cast<int>(RoomProfile::Ambient)] + 1e-18));
        const double dRevVsObrDb  = 10.0 * std::log10((eRev + 1e-18) / (obrE[static_cast<int>(RoomProfile::Ambient)] + 1e-18));
        const double dTrimAmbDb   = 10.0 * std::log10((eAmbTrim + 1e-18) / (eAmb + 1e-18));

        CHECK(lr.ok && lr.isSofaFile && lr.supports3OA && snap->sphereCoveragePct >= 75.0f && loadMs < 1500.0 &&
              bDir && finP90 && finM90 && fin0 &&
              itdP90 >= 18 && itdP90 <= 46 && ildP90 > 5.0f &&
              itdM90 <= -18 && itdM90 >= -46 && ildM90 < -5.0f &&
              std::abs(itd0) <= 3 && std::abs(ild0) < 1.5f &&
              std::abs(magLsHfErrDb) < 2.0 &&
              mDir.roomActiveTaps < mAmb.roomActiveTaps && mAmb.roomActiveTaps <= mRev.roomActiveTaps &&
              mAmbTrim.roomActiveTaps <= mAmb.roomActiveTaps &&
              ambTailRelDb > -42.0 && revTailRelDb > ambTailRelDb &&
              ambIaccLate < 0.45 && revIaccLate < 0.45 &&
              std::abs(dDirVsObrDb) < 0.6 && std::abs(dAmbVsObrDb) < 1.2 &&
              std::abs(dRevVsObrDb) < 1.2 && std::abs(dTrimAmbDb) < 0.8,
              "MIT_KEMAR 3OA MagLS+Room: load=%.1fms cov=%.0f%% +90(lfITD=%+d ILD=%+.1fdB) -90(lfITD=%+d ILD=%+.1fdB) 0(ITD=%d ILD=%.2f) "
              "HF(3OA=%+.1f raw=%+.1f err=%+.2fdB) taps(D=%d A=%d R=%d T35=%d) tail0(A=%.1fdB/IACC=%.2f R=%.1fdB/IACC=%.2f) "
              "vsOBR(D=%+.2f A=%+.2f R=%+.2f T35=%+.2f)",
              loadMs, snap->sphereCoveragePct, itdP90, ildP90, itdM90, ildM90, itd0, ild0,
              hfDeltaDb, rawSofaHfTiltDb, magLsHfErrDb,
              mDir.roomActiveTaps, mAmb.roomActiveTaps, mRev.roomActiveTaps, mAmbTrim.roomActiveTaps,
              ambTailRelDb, ambIaccLate, revTailRelDb, revIaccLate,
              dDirVsObrDb, dAmbVsObrDb, dRevVsObrDb, dTrimAmbDb);
    }

    // 3. CIPIC_subject_003_hrir_final_itdInDelayField.sofa: 3OA Data.Delay scaling + head-centered LF ITD & HF ILD!
    {
        auto eng = std::make_unique<SpatialEngine>();
        eng->prepare(48000);
        const auto lr = eng->loadCustomPinnaFromPath(cipicDelayPath.wstring());
        const auto snap = eng->customSofa3OA().copyDryEarSnapshot();
        const bool bDir = lr.ok && lr.supports3OA && (snap != nullptr) && !snap->shL[0].empty();
        std::vector<float> lP90, rP90, lM90, rM90;
        int pkL_p = 0, pkR_p = 0, pkL_m = 0, pkR_m = 0;
        int itdP = 0, itdM = 0;
        float ildP = 0.0f, ildM = 0.0f;
        bool finP = false, finM = false;
        if (bDir) {
            synthesizeDry3OADirImpulse(*snap, +90.0f, 0.0f, 2048, lP90, rP90);
            synthesizeDry3OADirImpulse(*snap, -90.0f, 0.0f, 2048, lM90, rM90);
            analyzeImpulse(lP90, rP90, pkL_p, pkR_p, itdP, ildP, finP);
            analyzeImpulse(lM90, rM90, pkL_m, pkR_m, itdM, ildM, finM);
        }
        CHECK(lr.ok && lr.supports3OA && bDir && finP && finM &&
              itdP >= 18 && itdP <= 48 && ildP > 5.0f &&
              itdM <= -18 && itdM >= -48 && ildM < -5.0f,
              "CIPIC itdInDelayField 3OA MagLS: +90(lfITD=%+d ILD=%+.1fdB) -90(lfITD=%+d ILD=%+.1fdB)",
              itdP, ildP, itdM, ildM);
    }

    // 4. Full SpatialEngine Integration: WideStage3OA + Workshop + Radar Audition + 0 RT Allocs + 0.000e+00 OBR Parity!
    {
        auto engRef = std::make_unique<SpatialEngine>();
        auto engTest = std::make_unique<SpatialEngine>();
        engRef->prepare(48000);
        engTest->prepare(48000);

        const auto lr = engTest->loadCustomPinnaFromPath(mitPath.wstring());
        const bool bDisc = lr.ok && engTest->discreteConvolverMut().buildAndPublishSlot(
            PinnaProfileId::CustomWav, RoomProfile::Ambient, 0.80f, true);
        const bool b3OA = lr.ok && lr.supports3OA;

        static constexpr const char* kSimpleWsScript = R"SSFX(-- @ssfx: 1.0
-- @title: Phase2 Test Orb
function update(t, dt, meter, out)
    out.add("C", 90.0, 15.0, 1.0, { room = 0.5 })
end
)SSFX";
        const auto wsRefRes = engRef->compileAndPublishWorkshopScript(kSimpleWsScript);
        const auto wsTestRes = engTest->compileAndPublishWorkshopScript(kSimpleWsScript);

        SpatialParams p3OA{};
        p3OA.spatialEnabled = true;
        p3OA.engineMode = EngineMode::WideStage3OA;
        p3OA.roomProfile = RoomProfile::Ambient;
        p3OA.pinnaProfileId = static_cast<int>(PinnaProfileId::CustomWav);
        p3OA.pinnaDecayPct = 0.80f;
        p3OA.pinnaEarlyRefEnabled = true;
        engTest->publishParams(p3OA);
        engTest->waitForAdjustableRoomIdle();

        std::array<float, 256> inL{}, inR{}, oL{}, oR{};
        constexpr float kTwoPi = 6.28318530717958647692f;
        bool allFinite = true;
        double e3OA = 0.0, eWsL = 0.0, eWsR = 0.0, eAud = 0.0;

        g_rtAllocCount = 0;
        g_forbidRtAlloc = true;

        // 4a. WideStage3OA with 3D SOFA
        for (int b = 0; b < 30; ++b) {
            for (int i = 0; i < 256; ++i) {
                const float t = static_cast<float>(b * 256 + i) / 48000.0f;
                inL[i] = 0.22f * std::sin(kTwoPi * 440.0f * t) + 0.12f * std::sin(kTwoPi * 1800.0f * t);
                inR[i] = 0.16f * std::sin(kTwoPi * 660.0f * t) + 0.12f * std::sin(kTwoPi * 2400.0f * t);
            }
            engTest->processStereoBlock(inL.data(), inR.data(), oL.data(), oR.data());
            for (int i = 0; i < 256; ++i) {
                if (!std::isfinite(oL[i]) || !std::isfinite(oR[i])) allFinite = false;
                e3OA += double(oL[i]) * oL[i] + double(oR[i]) * oR[i];
            }
        }
        const int active3OA_WS = engTest->meters().activeCustom3OA.load();
        const int activeDisc_WS = engTest->meters().activePinnaDiscrete.load();

        // 4b. Spatial Workshop with 3D SOFA (+90 deg orb with 1k+3k musical tone -> strong L > R head-shadow!)
        SpatialParams pWs = p3OA;
        pWs.workshopEnabled = true;
        g_forbidRtAlloc = false;
        engTest->publishParams(pWs);
        engTest->waitForAdjustableRoomIdle();
        g_forbidRtAlloc = true;
        for (int b = 0; b < 30; ++b) {
            for (int i = 0; i < 256; ++i) {
                const float t = static_cast<float>(b * 256 + i) / 48000.0f;
                const float s = 0.14f * std::sin(kTwoPi * 1000.0f * t) + 0.18f * std::sin(kTwoPi * 3000.0f * t);
                inL[i] = s; inR[i] = s;
            }
            engTest->processStereoBlock(inL.data(), inR.data(), oL.data(), oR.data());
            if (b >= 10) {
                for (int i = 0; i < 256; ++i) {
                    if (!std::isfinite(oL[i]) || !std::isfinite(oR[i])) allFinite = false;
                    eWsL += double(oL[i]) * oL[i];
                    eWsR += double(oR[i]) * oR[i];
                }
            }
        }
        const int active3OA_Wksp = engTest->meters().activeCustom3OA.load();

        // 4c. Radar Audition with 3D SOFA (silence input + click SL speaker 6 -> audible left-biased burst!)
        g_forbidRtAlloc = false;
        engTest->publishParams(p3OA);
        engTest->waitForAdjustableRoomIdle();
        g_forbidRtAlloc = true;
        engTest->radarAuditionMut().triggerSpeaker(6); // SL (+90 deg)
        inL.fill(0.0f); inR.fill(0.0f);
        for (int b = 0; b < 16; ++b) {
            engTest->processStereoBlock(inL.data(), inR.data(), oL.data(), oR.data());
            for (int i = 0; i < 256; ++i) {
                if (!std::isfinite(oL[i]) || !std::isfinite(oR[i])) allFinite = false;
                eAud += double(oL[i]) * oL[i] + double(oR[i]) * oR[i];
            }
        }
        engTest->radarAuditionMut().cancel();

        // 4d. Hot-switch back to ObrDefault under g_forbidRtAlloc = true
        SpatialParams pDef{};
        pDef.spatialEnabled = true;
        pDef.engineMode = EngineMode::WideStage3OA;
        pDef.roomProfile = RoomProfile::Ambient;
        pDef.pinnaProfileId = static_cast<int>(PinnaProfileId::ObrDefault);
        engTest->publishParams(pDef);
        for (int b = 0; b < 16; ++b) {
            for (int i = 0; i < 256; ++i) {
                const float t = static_cast<float>(b * 256 + i) / 48000.0f;
                inL[i] = 0.2f * std::sin(kTwoPi * 440.0f * t);
                inR[i] = 0.2f * std::sin(kTwoPi * 660.0f * t);
            }
            engTest->processStereoBlock(inL.data(), inR.data(), oL.data(), oR.data());
            for (int i = 0; i < 256; ++i) {
                if (!std::isfinite(oL[i]) || !std::isfinite(oR[i])) allFinite = false;
            }
        }
        g_forbidRtAlloc = false;
        const int rtAllocs = g_rtAllocCount;
        const int active3OA_AfterOff = engTest->meters().activeCustom3OA.load();

        // Clear custom pinna and check BIT-EXACT 0.000e+00 OBR parity across WideStage3OA, Native 7.1, AND Workshop!
        engTest->clearCustomPinna();
        engRef->publishParams(pDef);
        engTest->publishParams(pDef);
        engRef->reset();
        engTest->reset();
        float maxDiff20 = 0.0f, maxDiff71 = 0.0f, maxDiffWs = 0.0f;
        std::array<float, 256> refL{}, refR{};
        for (int b = 0; b < 24; ++b) {
            for (int i = 0; i < 256; ++i) {
                const float t = static_cast<float>(b * 256 + i) / 48000.0f;
                inL[i] = 0.25f * std::sin(kTwoPi * 440.0f * t) + 0.1f * std::sin(kTwoPi * 2600.0f * t);
                inR[i] = 0.25f * std::sin(kTwoPi * 660.0f * t) + 0.1f * std::sin(kTwoPi * 3100.0f * t);
            }
            engRef->processStereoBlock(inL.data(), inR.data(), refL.data(), refR.data());
            engTest->processStereoBlock(inL.data(), inR.data(), oL.data(), oR.data());
            for (int i = 0; i < 256; ++i) {
                maxDiff20 = std::max(maxDiff20, std::abs(refL[i] - oL[i]));
                maxDiff20 = std::max(maxDiff20, std::abs(refR[i] - oR[i]));
            }
        }

        // Native 7.1 OBR parity
        std::array<std::array<float, 256>, 8> in71{};
        const float* in71Ptrs[8] = {
            in71[0].data(), in71[1].data(), in71[2].data(), in71[3].data(),
            in71[4].data(), in71[5].data(), in71[6].data(), in71[7].data()
        };
        float* ref2Ptrs[2] = { refL.data(), refR.data() };
        float* out2Ptrs[2] = { oL.data(), oR.data() };
        engRef->reset();
        engTest->reset();
        for (int b = 0; b < 24; ++b) {
            for (auto& ch : in71) ch.fill(0.0f);
            for (int i = 0; i < 256; ++i) {
                const float t = static_cast<float>(b * 256 + i) / 48000.0f;
                in71[0][i] = 0.2f * std::sin(kTwoPi * 500.0f * t);
                in71[6][i] = 0.2f * std::sin(kTwoPi * 1100.0f * t);
                in71[7][i] = 0.2f * std::sin(kTwoPi * 1300.0f * t);
            }
            engRef->processBlock(in71Ptrs, 8, ref2Ptrs, 2);
            engTest->processBlock(in71Ptrs, 8, out2Ptrs, 2);
            for (int i = 0; i < 256; ++i) {
                maxDiff71 = std::max(maxDiff71, std::abs(refL[i] - oL[i]));
                maxDiff71 = std::max(maxDiff71, std::abs(refR[i] - oR[i]));
            }
        }

        // Workshop OBR bit-exact parity (fresh engine that loaded+built+cleared 3D SOFA vs untouched reference)
        auto engWsRef = std::make_unique<SpatialEngine>();
        auto engWsTest = std::make_unique<SpatialEngine>();
        engWsRef->prepare(48000);
        engWsTest->prepare(48000);
        const auto lrWs = engWsTest->loadCustomPinnaFromPath(mitPath.wstring());
        (void)lrWs;
        engWsTest->clearCustomPinna();
        SpatialParams pWsDef = pDef;
        pWsDef.workshopEnabled = true;
        engWsRef->compileAndPublishWorkshopScript(kSimpleWsScript);
        engWsTest->compileAndPublishWorkshopScript(kSimpleWsScript);
        engWsRef->publishParams(pWsDef);
        engWsTest->publishParams(pWsDef);
        engWsRef->reset();
        engWsTest->reset();
        for (int b = 0; b < 24; ++b) {
            for (int i = 0; i < 256; ++i) {
                const float t = static_cast<float>(b * 256 + i) / 48000.0f;
                const float s = 0.22f * std::sin(kTwoPi * 880.0f * t);
                inL[i] = s; inR[i] = s;
            }
            engWsRef->processStereoBlock(inL.data(), inR.data(), refL.data(), refR.data());
            engWsTest->processStereoBlock(inL.data(), inR.data(), oL.data(), oR.data());
            for (int i = 0; i < 256; ++i) {
                maxDiffWs = std::max(maxDiffWs, std::abs(refL[i] - oL[i]));
                maxDiffWs = std::max(maxDiffWs, std::abs(refR[i] - oR[i]));
            }
        }

        CHECK(bDisc && b3OA && wsRefRes.ok && wsTestRes.ok && allFinite && rtAllocs == 0 &&
              e3OA > 1.0 && eWsL > eWsR * 1.4 && eAud > 0.01 &&
              active3OA_WS == 1 && activeDisc_WS == 0 && active3OA_Wksp == 1 && active3OA_AfterOff == 0 &&
              maxDiff20 == 0.0f && maxDiff71 == 0.0f && maxDiffWs == 0.0f,
              "SpatialEngine Phase 2 (3OA+Workshop+Audition+OBR Parity): rtAllocs=%d 3oa(ws=%d wk=%d off=%d) "
              "wsL/R=%.2f audE=%.3f parity(20=%.3e 71=%.3e ws=%.3e)",
              rtAllocs, active3OA_WS, active3OA_Wksp, active3OA_AfterOff,
              eWsL / std::max(eWsR, 1e-12), eAud, maxDiff20, maxDiff71, maxDiffWs);
    }
#endif

    // 5. Optional extended 44-file corpus 3OA MagLS sweep (SPATIAL_SOFA_EXTRA_CORPUS_DIR)
    if (const char* extraDir = std::getenv("SPATIAL_SOFA_EXTRA_CORPUS_DIR"); extraDir && *extraDir) {
        std::printf("  [INFO] Running Phase 2 3OA MagLS corpus sweep in %s\n", extraDir);
        auto eng = std::make_unique<SpatialEngine>();
        eng->prepare(48000);
        int ok3OA = 0, bad3OA = 0;
        bool quHorizontalFallbackOk = false;
        bool dense41kFastOk = false;
        std::vector<std::filesystem::path> files;
        for (const auto& ent : std::filesystem::directory_iterator(extraDir)) {
            if (ent.is_regular_file() && ent.path().extension() == ".sofa") files.push_back(ent.path());
        }
        std::sort(files.begin(), files.end());
        for (const auto& f : files) {
            const std::string fname = f.filename().string();
            if (fname.rfind("fail-issue-", 0) == 0) continue;
            const auto t0 = std::chrono::steady_clock::now();
            const auto lr = eng->loadCustomPinnaFromPath(f.wstring());
            const double loadMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
            if (!lr.ok) continue;
            if (fname.find("TU-Berlin_QU_KEMAR") != std::string::npos) {
                quHorizontalFallbackOk = !lr.supports3OA;
            }
            if (lr.supports3OA) {
                const auto snap = eng->customSofa3OA().copyDryEarSnapshot();
                const bool built = (snap != nullptr && !snap->shL[0].empty());
                if (!built) ++bad3OA;
                else ++ok3OA;
                if (fname.find("latTestAziBeRTA_Resamp1_Fran") != std::string::npos) {
                    dense41kFastOk = built && (loadMs < 1500.0);
                }
                std::printf("    [3OA OK]   %-52s M=%5d cov=%3.0f%% load=%6.1fms dryTaps=%zu\n",
                            fname.c_str(), lr.sofaMeasurements, lr.sphereCoveragePct, loadMs,
                            snap ? snap->shL[0].size() : size_t(0));
            } else {
                std::printf("    [DISC-7.1] %-52s M=%5d load=%6.1fms (graceful discrete fallback)\n",
                            fname.c_str(), lr.sofaMeasurements, loadMs);
            }
        }
        CHECK(ok3OA >= 6 && bad3OA == 0 && quHorizontalFallbackOk && dense41kFastOk,
              "Extended corpus 3OA sweep: ok3OA=%d bad3OA=%d quHorizFallback=%d dense41kFast=%d",
              ok3OA, bad3OA, quHorizontalFallbackOk ? 1 : 0, dense41kFastOk ? 1 : 0);
    }
}


void testV17AdjustableRoomCinemaAndDistance() {
    std::printf("\n=== Test V1.7: First-Principles Cinema/Concert Hall, Two-Stage DSP & Bit-Exact OBR Parity ===\n");

    auto makeStereoStim = [](int blockIdx, int sampleRate, std::array<float, 256>& l, std::array<float, 256>& r) {
        // Sample-rate-invariant broadband IEC 60268-1 music-shaped stereo stimulus (96 log-spaced components
        // 55 Hz..14 kHz: 40% frontal mono + 60% decorrelated wide stereo -> zero comb-bin aliasing across 44.1/48/96k!)
        struct Tone { double freq; float amp; float phM; float phL; float phR; };
        static const std::array<Tone, 96> kTones = []() {
            std::array<Tone, 96> arr{};
            uint32_t st = 0x243F6A88u;
            auto rng = [&]() -> float {
                st ^= st << 13; st ^= st >> 17; st ^= st << 5;
                return static_cast<float>(st & 0xFFFFFFu) * (6.2831853071795864f / 16777216.0f);
            };
            const double logLo = std::log(55.0);
            const double logHi = std::log(14000.0);
            double normSq = 0.0;
            for (size_t k = 0; k < 96; ++k) {
                const double f = std::exp(logLo + (logHi - logLo) * (static_cast<double>(k) / 95.0));
                const double pIec = 1.0 / ((1.0 + (40.0 / f) * (40.0 / f)) * (1.0 + (f / 2000.0) * (f / 2000.0)));
                arr[k] = { f, static_cast<float>(std::sqrt(pIec)), rng(), rng(), rng() };
                normSq += pIec;
            }
            const float sc = static_cast<float>(0.18 / std::sqrt(normSq));
            for (auto& t : arr) t.amp *= sc;
            return arr;
        }();
        const double invSr = 1.0 / static_cast<double>(sampleRate);
        const double twoPi = 6.28318530717958647692;
        constexpr float wM = 0.63245553f; // sqrt(0.40)
        constexpr float wS = 0.77459667f; // sqrt(0.60)
        for (int i = 0; i < 256; ++i) {
            const double t = static_cast<double>(blockIdx * 256 + i) * invSr;
            float sL = 0.0f, sR = 0.0f;
            for (const auto& tn : kTones) {
                const float ang = static_cast<float>(twoPi * tn.freq * t);
                const float m = std::sin(ang + tn.phM);
                sL += tn.amp * (wM * m + wS * std::sin(ang + tn.phL));
                sR += tn.amp * (wM * m + wS * std::sin(ang + tn.phR));
            }
            l[static_cast<size_t>(i)] = sL;
            r[static_cast<size_t>(i)] = sR;
        }
    };

    // Exact sample-rate-invariant ITU-R BS.1770-4 K-weighting stereo loudness meter (Stage 1 shelf + Stage 2 HPF)
    struct KWeightMeter {
        struct Bq {
            double b0 = 1.0, b1 = 0.0, b2 = 0.0, a1 = 0.0, a2 = 0.0;
            double z1 = 0.0, z2 = 0.0;
            float tick(float x) {
                const double y = b0 * x + z1;
                z1 = b1 * x - a1 * y + z2;
                z2 = b2 * x - a2 * y;
                return static_cast<float>(y);
            }
        };
        Bq s1L, s1R, s2L, s2R;
        double eSum = 0.0;
        int count = 0;
        explicit KWeightMeter(int sr) {
            const double fs = static_cast<double>(sr);
            const double pi = 3.14159265358979323846;
            // Stage 1: +4 dB high-shelf @ 1681.97 Hz
            const double vH = std::pow(10.0, 3.999843853973347 / 20.0);
            const double vB = std::pow(vH, 0.4996667741545416);
            const double k1 = std::tan(pi * 1681.974450955533 / fs);
            const double q1 = 0.7071752369554196;
            const double a0_1 = 1.0 + k1 / q1 + k1 * k1;
            s1L.b0 = (vH + vB * k1 / q1 + k1 * k1) / a0_1;
            s1L.b1 = 2.0 * (k1 * k1 - vH) / a0_1;
            s1L.b2 = (vH - vB * k1 / q1 + k1 * k1) / a0_1;
            s1L.a1 = 2.0 * (k1 * k1 - 1.0) / a0_1;
            s1L.a2 = (1.0 - k1 / q1 + k1 * k1) / a0_1;
            s1R = s1L;
            // Stage 2: 38.14 Hz RLB HPF
            const double k2 = std::tan(pi * 38.13547087602444 / fs);
            const double q2 = 0.5003270373238773;
            const double a0_2 = 1.0 + k2 / q2 + k2 * k2;
            s2L.b0 = 1.0 / a0_2;
            s2L.b1 = -2.0 / a0_2;
            s2L.b2 = 1.0 / a0_2;
            s2L.a1 = 2.0 * (k2 * k2 - 1.0) / a0_2;
            s2L.a2 = (1.0 - k2 / q2 + k2 * k2) / a0_2;
            s2R = s2L;
        }
        void push(const float* l, const float* r, int n, bool accumulate) {
            for (int i = 0; i < n; ++i) {
                const float kl = s2L.tick(s1L.tick(l[i]));
                const float kr = s2R.tick(s1R.tick(r[i]));
                if (accumulate) {
                    eSum += 0.5 * (double(kl) * kl + double(kr) * kr);
                    ++count;
                }
            }
        }
        double lufsRelDb() const { return 10.0 * std::log10(eSum / std::max(1, count) + 1e-18); }
    };

    // T_DIST_1: Ironclad 0.000e+00 bit-exact parity for default OBR paths
    {
        auto engRefP = std::make_unique<SpatialEngine>();
        auto engTestP = std::make_unique<SpatialEngine>();
        engRefP->prepare(48000);
        engTestP->prepare(48000);

        // First exercise both Commercial CinemaHall AND ConcertHall (2-stage) on engTestP, then reset & return to OBR paths!
        std::array<float, 256> iL{}, iR{}, oL1{}, oR1{}, oL2{}, oR2{};
        for (int warm = 0; warm < 2; ++warm) {
            SpatialParams pWarm{};
            pWarm.virtualRoom = (warm == 0) ? VirtualRoom::CinemaHall : VirtualRoom::ConcertHall;
            pWarm.roomProfile = RoomProfile::Reverberant;
            pWarm.listeningDistanceM = (warm == 0) ? 6.5f : 10.0f;
            engTestP->publishParams(pWarm);
            engTestP->waitForAdjustableRoomIdle();
            for (int b = 0; b < 12; ++b) {
                makeStereoStim(b, 48000, iL, iR);
                engTestP->processStereoBlock(iL.data(), iR.data(), oL2.data(), oR2.data());
            }
        }

        // Now reset both and compare default Ambient @ 1.5 m, Reverberant @ 1.5 m, CinemaHall Direct, & ConcertHall Direct!
        for (int mode = 0; mode < 4; ++mode) {
            engRefP->reset();
            engTestP->reset();
            SpatialParams pRef{}, pTst{};
            if (mode == 0) {
                pRef.roomProfile = RoomProfile::Ambient;
                pTst.roomProfile = RoomProfile::Ambient;
                pTst.virtualRoom = VirtualRoom::ListeningRoom;
                pTst.listeningDistanceM = 1.5f;
            } else if (mode == 1) {
                pRef.roomProfile = RoomProfile::Reverberant;
                pTst.roomProfile = RoomProfile::Reverberant;
                pTst.virtualRoom = VirtualRoom::ListeningRoom;
                pTst.listeningDistanceM = 1.5f;
            } else if (mode == 2) {
                pRef.roomProfile = RoomProfile::Direct;
                pTst.roomProfile = RoomProfile::Direct;
                pTst.virtualRoom = VirtualRoom::CinemaHall;
                pTst.listeningDistanceM = 6.2f;
            } else {
                pRef.roomProfile = RoomProfile::Direct;
                pTst.roomProfile = RoomProfile::Direct;
                pTst.virtualRoom = VirtualRoom::ConcertHall;
                pTst.listeningDistanceM = 8.5f;
            }
            engRefP->publishParams(pRef);
            engTestP->publishParams(pTst);
            engTestP->waitForAdjustableRoomIdle();

            float maxDiff = 0.0f;
            for (int b = 0; b < 32; ++b) {
                makeStereoStim(b, 48000, iL, iR);
                engRefP->processStereoBlock(iL.data(), iR.data(), oL1.data(), oR1.data());
                engTestP->processStereoBlock(iL.data(), iR.data(), oL2.data(), oR2.data());
                for (int i = 0; i < 256; ++i) {
                    maxDiff = std::max(maxDiff, std::abs(oL1[static_cast<size_t>(i)] - oL2[static_cast<size_t>(i)]));
                    maxDiff = std::max(maxDiff, std::abs(oR1[static_cast<size_t>(i)] - oR2[static_cast<size_t>(i)]));
                }
            }
            const char* lbl = (mode == 0) ? "Default ListeningRoom Ambient @ 1.5m"
                            : (mode == 1) ? "ListeningRoom Reverberant @ 1.5m"
                            : (mode == 2) ? "CinemaHall Direct @ 6.2m"
                                          : "ConcertHall Direct @ 8.5m";
            CHECK(maxDiff == 0.0f, "T_DIST_1 bit-exact OBR parity (%s): maxDiff=%.3e", lbl, maxDiff);
        }
    }

    // T_DIST_2: Mechanical Zero-RT-Allocation Guard across cold lazy CinemaHall + ConcertHall loads, distance sweeps & profile flips
    {
        auto engP = std::make_unique<SpatialEngine>();
        engP->prepare(48000);
        SpatialParams p{};
        p.virtualRoom = VirtualRoom::ListeningRoom;
        p.roomProfile = RoomProfile::Ambient;
        p.listeningDistanceM = 1.8f;
        engP->publishParams(p);
        engP->waitForAdjustableRoomIdle();

        std::array<float, 256> iL{}, iR{}, oL{}, oR{};
        g_rtAllocCount = 0;
        g_forbidRtAlloc = true;
        for (int b = 0; b < 155; ++b) {
            // Cold lazy load of Commercial CinemaHall (bases_[2]) on worker thread -> 0 RT allocs!
            if (b == 10)  { p.virtualRoom = VirtualRoom::CinemaHall; p.listeningDistanceM = 4.5f; engP->publishParams(p); }
            if (b == 30)  { p.listeningDistanceM = 6.5f; engP->publishParams(p); }
            if (b == 45)  { p.roomProfile = RoomProfile::Reverberant; engP->publishParams(p); }
            // Cold lazy load of ConcertHall (bases_[3]) on worker thread -> 0 RT allocs!
            if (b == 60)  { p.virtualRoom = VirtualRoom::ConcertHall; p.roomProfile = RoomProfile::Ambient; p.listeningDistanceM = 6.0f; engP->publishParams(p); }
            if (b == 85)  { p.listeningDistanceM = 10.0f; engP->publishParams(p); }
            if (b == 100) { p.roomProfile = RoomProfile::Reverberant; engP->publishParams(p); }
            if (b == 120) { p.virtualRoom = VirtualRoom::ListeningRoom; p.roomProfile = RoomProfile::Ambient; p.listeningDistanceM = 2.0f; engP->publishParams(p); }
            if (b == 140) { p.listeningDistanceM = 1.5f; engP->publishParams(p); }
            makeStereoStim(b, 48000, iL, iR);
            engP->processStereoBlock(iL.data(), iR.data(), oL.data(), oR.data());
        }
        g_forbidRtAlloc = false;
        const int rtAllocs = g_rtAllocCount;
        engP->waitForAdjustableRoomIdle();
        CHECK(rtAllocs == 0, "T_DIST_2 mechanical zero-RT-alloc guard (cold lazy Cinema + Concert + sweeps): allocs=%d", rtAllocs);
    }

    // T_DIST_3: BS.1770 K-Weighted Equal-Loudness Lock across ALL 3 Rooms x Profiles x Distances (<= 0.45 dB vs OBR Ambient)
    {
        auto measureLufsDb = [&](VirtualRoom vr, RoomProfile rp, float distM, EngineMode em = EngineMode::WideStage3OA) -> double {
            auto engP = std::make_unique<SpatialEngine>();
            engP->prepare(48000);
            SpatialParams p{};
            p.engineMode = em;
            p.virtualRoom = vr;
            p.roomProfile = rp;
            p.listeningDistanceM = distM;
            engP->publishParams(p);
            engP->waitForAdjustableRoomIdle();
            std::array<float, 256> iL{}, iR{}, oL{}, oR{};
            KWeightMeter kw(48000);
            // Warm up > full IR tail (ConcertHall=1.707s -> 340 blks; Commercial Cinema=939ms -> 200 blks; LR -> 120 blks)
            const int warmBlks = (vr == VirtualRoom::ConcertHall) ? 340
                               : ((vr == VirtualRoom::CinemaHall) ? 200 : 120);
            const int totBlks = warmBlks + 100;
            for (int b = 0; b < totBlks; ++b) {
                makeStereoStim(b, 48000, iL, iR);
                engP->processStereoBlock(iL.data(), iR.data(), oL.data(), oR.data());
                kw.push(oL.data(), oR.data(), 256, b >= warmBlks);
            }
            return kw.lufsRelDb();
        };

        const double refDb = measureLufsDb(VirtualRoom::ListeningRoom, RoomProfile::Ambient, 1.5f);
        struct Case { VirtualRoom vr; RoomProfile rp; float d; const char* name; };
        const Case cases[] = {
            { VirtualRoom::ListeningRoom, RoomProfile::Ambient,     0.8f,  "LR Amb 0.8m" },
            { VirtualRoom::ListeningRoom, RoomProfile::Ambient,     2.2f,  "LR Amb 2.2m" },
            { VirtualRoom::ListeningRoom, RoomProfile::Reverberant, 1.5f,  "LR Rev 1.5m*" },
            { VirtualRoom::ListeningRoom, RoomProfile::Reverberant, 1.6f,  "LR Rev 1.6m" },
            { VirtualRoom::ListeningRoom, RoomProfile::Reverberant, 2.2f,  "LR Rev 2.2m" },
            { VirtualRoom::CinemaHall,    RoomProfile::Ambient,     0.8f,  "Cin Amb 0.8m" },
            { VirtualRoom::CinemaHall,    RoomProfile::Ambient,     2.0f,  "Cin Amb 2.0m" },
            { VirtualRoom::CinemaHall,    RoomProfile::Ambient,     4.5f,  "Cin Amb 4.5m" },
            { VirtualRoom::CinemaHall,    RoomProfile::Ambient,     6.5f,  "Cin Amb 6.5m" },
            { VirtualRoom::CinemaHall,    RoomProfile::Reverberant, 4.5f,  "Cin Rev 4.5m" },
            { VirtualRoom::CinemaHall,    RoomProfile::Reverberant, 6.5f,  "Cin Rev 6.5m" },
            { VirtualRoom::ConcertHall,   RoomProfile::Ambient,     0.8f,  "Con Amb 0.8m" },
            { VirtualRoom::ConcertHall,   RoomProfile::Ambient,     6.0f,  "Con Amb 6.0m" },
            { VirtualRoom::ConcertHall,   RoomProfile::Ambient,     10.0f, "Con Amb 10.0m" },
            { VirtualRoom::ConcertHall,   RoomProfile::Reverberant, 6.0f,  "Con Rev 6.0m" },
            { VirtualRoom::ConcertHall,   RoomProfile::Reverberant, 10.0f, "Con Rev 10.0m" },
        };
        double maxErrDb = 0.0;
        for (const auto& c : cases) {
            const double delta = measureLufsDb(c.vr, c.rp, c.d) - refDb;
            maxErrDb = std::max(maxErrDb, std::abs(delta));
            std::printf("    [BS.1770] %-14s : %+.2f dB vs OBR Ambient 1.5m\n", c.name, delta);
        }
        CHECK(maxErrDb <= 0.45, "T_DIST_3 BS.1770 equal-loudness across all 3 rooms/profiles/distances: maxErr=%.2f dB (<= 0.45)", maxErrDb);
    }

    // T_DIST_4: Monotonic First-Principles Distance Physics & Strict 3-Tier Room Differentiation (LR < Cinema < Concert)
    {
        auto measureTailRatio = [&](VirtualRoom vr, RoomProfile rp, float distM, int tailStartSamp, int numBlocks) -> double {
            auto engP = std::make_unique<SpatialEngine>();
            engP->prepare(48000);
            SpatialParams p{};
            p.engineMode = EngineMode::VirtualStereo20; // Pure 3OA binaural impulse response (zero STFT smearing)
            p.virtualRoom = vr;
            p.roomProfile = rp;
            p.listeningDistanceM = distM;
            engP->publishParams(p);
            engP->waitForAdjustableRoomIdle();

            std::vector<float> outL, outR;
            outL.reserve(static_cast<size_t>(numBlocks) * 256);
            outR.reserve(static_cast<size_t>(numBlocks) * 256);
            std::array<float, 256> iL{}, iR{}, oL{}, oR{};
            for (int b = 0; b < numBlocks; ++b) {
                iL.fill(0.0f); iR.fill(0.0f);
                if (b == 2) { iL[0] = 0.5f; iR[0] = 0.5f; }
                engP->processStereoBlock(iL.data(), iR.data(), oL.data(), oR.data());
                outL.insert(outL.end(), oL.begin(), oL.end());
                outR.insert(outR.end(), oR.begin(), oR.end());
            }
            // Locate direct peak
            int pk = 0;
            float pkVal = 0.0f;
            for (int i = 0; i < 4096; ++i) {
                const float v = std::abs(outL[static_cast<size_t>(i)]);
                if (v > pkVal) { pkVal = v; pk = i; }
            }
            double eDir = 0.0, eTail = 0.0;
            for (int i = std::max(0, pk - 64); i < std::min(static_cast<int>(outL.size()), pk + 256); ++i) {
                eDir += 0.5 * (double(outL[static_cast<size_t>(i)]) * outL[static_cast<size_t>(i)] +
                               double(outR[static_cast<size_t>(i)]) * outR[static_cast<size_t>(i)]);
            }
            for (int i = pk + tailStartSamp; i < static_cast<int>(outL.size()); ++i) {
                eTail += 0.5 * (double(outL[static_cast<size_t>(i)]) * outL[static_cast<size_t>(i)] +
                                double(outR[static_cast<size_t>(i)]) * outR[static_cast<size_t>(i)]);
            }
            return 10.0 * std::log10((eTail + 1e-18) / (eDir + 1e-18));
        };

        const double lr08 = measureTailRatio(VirtualRoom::ListeningRoom, RoomProfile::Ambient, 0.8f, 480, 96);
        const double lr15 = measureTailRatio(VirtualRoom::ListeningRoom, RoomProfile::Ambient, 1.5f, 480, 96);
        const double lr22 = measureTailRatio(VirtualRoom::ListeningRoom, RoomProfile::Ambient, 2.2f, 480, 96);
        CHECK(lr08 < lr15 - 1.5 && lr15 < lr22 - 1.5,
              "T_DIST_4a ListeningRoom monotonic distance tail/dir: 0.8m=%.2f < 1.5m=%.2f < 2.2m=%.2f dB",
              lr08, lr15, lr22);

        const double cin08 = measureTailRatio(VirtualRoom::CinemaHall, RoomProfile::Ambient, 0.8f, 960, 192);
        const double cin45 = measureTailRatio(VirtualRoom::CinemaHall, RoomProfile::Ambient, 4.5f, 960, 192);
        const double cin65 = measureTailRatio(VirtualRoom::CinemaHall, RoomProfile::Ambient, 6.5f, 960, 192);
        CHECK(cin08 < cin45 - 5.0 && cin45 < cin65 - 1.5,
              "T_DIST_4b Commercial Cinema monotonic distance tail/dir: 0.8m=%.2f < 4.5m=%.2f < 6.5m=%.2f dB",
              cin08, cin45, cin65);

        const double lrLate40  = measureTailRatio(VirtualRoom::ListeningRoom, RoomProfile::Ambient, 1.5f, 1920, 128);
        const double cinLate40 = measureTailRatio(VirtualRoom::CinemaHall, RoomProfile::Ambient, 4.5f, 1920, 192);
        const double conLate40 = measureTailRatio(VirtualRoom::ConcertHall, RoomProfile::Ambient, 6.0f, 1920, 360);
        const double cinRev45  = measureTailRatio(VirtualRoom::CinemaHall, RoomProfile::Reverberant, 4.5f, 960, 192);
        CHECK(cinLate40 > lrLate40 + 6.0 && conLate40 > cinLate40 + 2.0 && cinRev45 > cin45 + 3.0,
              "T_DIST_4c 3-tier late (>40ms) ladder LR < Cinema < Concert & CinRev > CinAmb: LR40=%.2f Cin40=%.2f Con40=%.2f CinRev=%.2f dB",
              lrLate40, cinLate40, conLate40, cinRev45);

        const double con08 = measureTailRatio(VirtualRoom::ConcertHall, RoomProfile::Ambient, 0.8f, 1920, 360);
        const double con60 = measureTailRatio(VirtualRoom::ConcertHall, RoomProfile::Ambient, 6.0f, 1920, 360);
        const double con10 = measureTailRatio(VirtualRoom::ConcertHall, RoomProfile::Ambient, 10.0f, 1920, 360);
        CHECK(con08 < con60 - 6.0 && con60 < con10 - 2.0,
              "T_DIST_4d ConcertHall monotonic distance tail/dir: 0.8m=%.2f < 6.0m=%.2f < 10.0m=%.2f dB",
              con08, con60, con10);

        const double lrLate150  = measureTailRatio(VirtualRoom::ListeningRoom, RoomProfile::Ambient, 1.5f, 7200, 128);
        const double cinLate150 = measureTailRatio(VirtualRoom::CinemaHall, RoomProfile::Ambient, 4.5f, 7200, 192);
        const double conLate150 = measureTailRatio(VirtualRoom::ConcertHall, RoomProfile::Ambient, 6.0f, 7200, 360);
        const double conRev60   = measureTailRatio(VirtualRoom::ConcertHall, RoomProfile::Reverberant, 6.0f, 1920, 360);
        CHECK(cinLate150 > lrLate150 + 10.0 && conLate150 > cinLate150 + 6.0 && conRev60 > con60 + 3.0,
              "T_DIST_4e 3-tier late (>150ms) ladder LR < Cinema < Concert & ConRev > ConAmb: LR150=%.2f Cin150=%.2f Con150=%.2f ConRev=%.2f dB",
              lrLate150, cinLate150, conLate150, conRev60);
    }

    // T_DIST_5: Clickless Live Cross-Base Crossfade (incl. Dual-Tail Warmup) + 44.1 kHz / 96 kHz Re-Prepare Parity
    {
        auto engP = std::make_unique<SpatialEngine>();
        engP->prepare(48000);
        SpatialParams p{};
        p.virtualRoom = VirtualRoom::CinemaHall;
        p.roomProfile = RoomProfile::Ambient;
        p.listeningDistanceM = 4.5f;
        engP->publishParams(p);
        engP->waitForAdjustableRoomIdle();

        std::array<float, 256> iL{}, iR{}, oL{}, oR{};
        float maxStep = 0.0f;
        float prevL = 0.0f;
        bool hasNan = false;
        // Each cross-base switch gets >= 25 blocks (> 8-block dual-tail warmup + atomic s==0 promotion + 10ms crossfade!)
        for (int b = 0; b < 145; ++b) {
            if (b == 15)  { p.listeningDistanceM = 6.5f; engP->publishParams(p); engP->waitForAdjustableRoomIdle(); }
            if (b == 30)  { p.virtualRoom = VirtualRoom::ConcertHall; p.roomProfile = RoomProfile::Ambient; p.listeningDistanceM = 6.0f; engP->publishParams(p); engP->waitForAdjustableRoomIdle(); }
            if (b == 60)  { p.listeningDistanceM = 10.0f; engP->publishParams(p); engP->waitForAdjustableRoomIdle(); }
            if (b == 80)  { p.roomProfile = RoomProfile::Reverberant; p.listeningDistanceM = 6.0f; engP->publishParams(p); engP->waitForAdjustableRoomIdle(); }
            if (b == 105) { p.virtualRoom = VirtualRoom::ListeningRoom; p.roomProfile = RoomProfile::Ambient; p.listeningDistanceM = 2.0f; engP->publishParams(p); engP->waitForAdjustableRoomIdle(); }
            for (int i = 0; i < 256; ++i) {
                const float t = static_cast<float>(b * 256 + i) / 48000.0f;
                const float s = 0.12f * std::sin(2.0f * kPi * 440.0f * t);
                iL[static_cast<size_t>(i)] = s;
                iR[static_cast<size_t>(i)] = s;
            }
            engP->processStereoBlock(iL.data(), iR.data(), oL.data(), oR.data());
            for (int i = 0; i < 256; ++i) {
                if (!std::isfinite(oL[static_cast<size_t>(i)]) || !std::isfinite(oR[static_cast<size_t>(i)])) hasNan = true;
                if (b >= 6) maxStep = std::max(maxStep, std::abs(oL[static_cast<size_t>(i)] - prevL));
                prevL = oL[static_cast<size_t>(i)];
            }
        }
        CHECK(!hasNan && maxStep < 0.08f,
              "T_DIST_5a Clickless live Cinema <-> Concert <-> ListeningRoom cross-base & drag crossfade: hasNan=%d maxStep=%.4f (< 0.08)",
              hasNan ? 1 : 0, maxStep);

        // Re-prepare SAME SpatialEngine across 44.1 kHz -> 96 kHz for BOTH Commercial Cinema AND ConcertHall!
        for (int sr : { 44100, 96000 }) {
            const bool okPrep = engP->prepare(sr);
            const int warmBase = std::max(96,  static_cast<int>(std::ceil(0.65 * sr / 256.0)));
            const int warmCin  = std::max(200, static_cast<int>(std::ceil(1.05 * sr / 256.0)));
            const int warmCon  = std::max(320, static_cast<int>(std::ceil(1.80 * sr / 256.0)));
            const int measBlks = std::max(64,  static_cast<int>(std::ceil(0.45 * sr / 256.0)));

            SpatialParams pBase{};
            engP->publishParams(pBase);
            KWeightMeter kwBase(sr), kwCin(sr), kwCon(sr);
            for (int b = 0; b < warmBase + measBlks; ++b) {
                makeStereoStim(b, sr, iL, iR);
                engP->processStereoBlock(iL.data(), iR.data(), oL.data(), oR.data());
                kwBase.push(oL.data(), oR.data(), 256, b >= warmBase);
            }
            engP->reset();
            SpatialParams pC{};
            pC.virtualRoom = VirtualRoom::CinemaHall;
            pC.roomProfile = RoomProfile::Ambient;
            pC.listeningDistanceM = 4.5f;
            engP->publishParams(pC);
            engP->waitForAdjustableRoomIdle();
            bool srNan = false;
            for (int b = 0; b < warmCin + measBlks; ++b) {
                makeStereoStim(b, sr, iL, iR);
                engP->processStereoBlock(iL.data(), iR.data(), oL.data(), oR.data());
                for (int i = 0; i < 256; ++i) {
                    if (!std::isfinite(oL[static_cast<size_t>(i)]) || !std::isfinite(oR[static_cast<size_t>(i)])) srNan = true;
                }
                kwCin.push(oL.data(), oR.data(), 256, b >= warmCin);
            }
            engP->reset();
            SpatialParams pH{};
            pH.virtualRoom = VirtualRoom::ConcertHall;
            pH.roomProfile = RoomProfile::Ambient;
            pH.listeningDistanceM = 6.0f;
            engP->publishParams(pH);
            engP->waitForAdjustableRoomIdle();
            for (int b = 0; b < warmCon + measBlks; ++b) {
                makeStereoStim(b, sr, iL, iR);
                engP->processStereoBlock(iL.data(), iR.data(), oL.data(), oR.data());
                for (int i = 0; i < 256; ++i) {
                    if (!std::isfinite(oL[static_cast<size_t>(i)]) || !std::isfinite(oR[static_cast<size_t>(i)])) srNan = true;
                }
                kwCon.push(oL.data(), oR.data(), 256, b >= warmCon);
            }
            const double deltaCin = kwCin.lufsRelDb() - kwBase.lufsRelDb();
            const double deltaCon = kwCon.lufsRelDb() - kwBase.lufsRelDb();
            CHECK(okPrep && !srNan && std::abs(deltaCin) <= 0.45 && std::abs(deltaCon) <= 0.45,
                  "T_DIST_5b Re-prepare @ %d Hz equal-loudness vs OBR: Cinema=%+.2f dB, Concert=%+.2f dB (<= 0.45)",
                  sr, deltaCin, deltaCon);
        }
    }

    // T_DIST_6: Order-Independent Config Persistence (all 3 rooms), Commercial Cinema Defaults & One-Time 3.0->4.5 Migration
    {
        const std::filesystem::path tmpIni = std::filesystem::temp_directory_path() / "spatialstage_test_dist_order.ini";
        {
            std::ofstream f(tmpIni);
            f << "configVersion=9\n";
            f << "dspTuningVersion=17\n";
            // Deliberately write listeningDistanceM BEFORE virtualRoom (alphabetical order trap!)
            f << "b0_listeningDistanceM=5.5\n";
            f << "b0_virtualRoom=1\n";
            f << "b0_roomProfile=2\n";
            // Out-of-range ListeningRoom distance should clamp cleanly to 2.2
            f << "b1_virtualRoom=0\n";
            f << "b1_listeningDistanceM=4.1\n";
            // ConcertHall order-independent load (8.5 m BEFORE virtualRoom=2!)
            f << "b2_listeningDistanceM=8.5\n";
            f << "b2_virtualRoom=2\n";
            // ConcertHall out-of-range clamp (14.0 m -> 10.0 m)
            f << "b3_virtualRoom=2\n";
            f << "b3_listeningDistanceM=14.0\n";
            // CinemaHall out-of-range clamp (8.0 m -> 6.5 m)
            f << "g0_virtualRoom=1\n";
            f << "g0_listeningDistanceM=8.0\n";
        }
        AppConfig loaded{};
        const bool okLoad = ConfigStore::loadFromPath(tmpIni.wstring(), loaded, /*persistMigration=*/false);
        std::error_code ec;
        std::filesystem::remove(tmpIni, ec);
        const auto& b0 = loaded.blueScenes[static_cast<size_t>(SceneSlot::Music)];
        const auto& b1 = loaded.blueScenes[static_cast<size_t>(SceneSlot::Movie)];
        const auto& b2 = loaded.blueScenes[static_cast<size_t>(SceneSlot::Game)];
        const auto& b3 = loaded.blueScenes[static_cast<size_t>(SceneSlot::Custom)];
        const auto& g0 = loaded.greenScenes[static_cast<size_t>(SceneSlot::Music)];
        const auto& g1 = loaded.greenScenes[static_cast<size_t>(SceneSlot::Movie)];
        const auto defMov = ConfigStore::defaultSceneProfile(false, SceneSlot::Movie);
        const auto p3A = GameAcousticProfile::immersive3A();
        CHECK(okLoad &&
              b0.virtualRoom == VirtualRoom::CinemaHall &&
              std::abs(b0.listeningDistanceM - 5.5f) < 1e-3f &&
              b0.roomProfile == RoomProfile::Reverberant &&
              b1.virtualRoom == VirtualRoom::ListeningRoom &&
              std::abs(b1.listeningDistanceM - 2.2f) < 1e-3f &&
              b2.virtualRoom == VirtualRoom::ConcertHall &&
              std::abs(b2.listeningDistanceM - 8.5f) < 1e-3f &&
              b3.virtualRoom == VirtualRoom::ConcertHall &&
              std::abs(b3.listeningDistanceM - 10.0f) < 1e-3f &&
              g0.virtualRoom == VirtualRoom::CinemaHall &&
              std::abs(g0.listeningDistanceM - 6.5f) < 1e-3f &&
              defMov.virtualRoom == VirtualRoom::CinemaHall &&
              std::abs(defMov.listeningDistanceM - 4.5f) < 1e-3f &&
              g1.virtualRoom == VirtualRoom::CinemaHall &&
              std::abs(g1.listeningDistanceM - 4.5f) < 1e-3f &&
              p3A.virtualRoom == 1 &&
              std::abs(p3A.listeningDistanceM - 4.5f) < 1e-3f,
              "T_DIST_6 order-independent INI persistence (all 3 rooms): b0=(%d,%.2fm) b1=(%d,%.2fm) b2=(%d,%.2fm) b3=(%d,%.2fm) g0=(%d,%.2fm)",
              static_cast<int>(b0.virtualRoom), b0.listeningDistanceM,
              static_cast<int>(b1.virtualRoom), b1.listeningDistanceM,
              static_cast<int>(b2.virtualRoom), b2.listeningDistanceM,
              static_cast<int>(b3.virtualRoom), b3.listeningDistanceM,
              static_cast<int>(g0.virtualRoom), g0.listeningDistanceM);

        // Verify one-time cinemaRefMigrated migration: legacy 3.0 m Movie -> 4.5 m; post-migration intentional 3.0 m preserved!
        const std::filesystem::path migIni = std::filesystem::temp_directory_path() / "spatialstage_test_cin_mig.ini";
        {
            std::ofstream f(migIni);
            f << "dspTuningVersion=17\nb1_virtualRoom=1\nb1_listeningDistanceM=3.0\n";
        }
        AppConfig migA{};
        const bool okA = ConfigStore::loadFromPath(migIni.wstring(), migA, /*persistMigration=*/false);
        {
            std::ofstream f(migIni);
            f << "dspTuningVersion=17\ncinemaRefMigrated=1\nb1_virtualRoom=1\nb1_listeningDistanceM=3.0\n";
        }
        AppConfig migB{};
        const bool okB = ConfigStore::loadFromPath(migIni.wstring(), migB, /*persistMigration=*/false);
        std::filesystem::remove(migIni, ec);
        CHECK(okA && okB &&
              std::abs(migA.blueScenes[static_cast<size_t>(SceneSlot::Movie)].listeningDistanceM - 4.5f) < 1e-3f &&
              std::abs(migB.blueScenes[static_cast<size_t>(SceneSlot::Movie)].listeningDistanceM - 3.0f) < 1e-3f,
              "T_DIST_6b One-time Cinema 3.0->4.5 migration (unmigrated=%.2fm, migrated intentional=%.2fm)",
              migA.blueScenes[static_cast<size_t>(SceneSlot::Movie)].listeningDistanceM,
              migB.blueScenes[static_cast<size_t>(SceneSlot::Movie)].listeningDistanceM);
    }

    // T_DIST_7: Exact Two-Stage Seam Alignment Proof (BOTH CinemaHall & ConcertHall) + 48 kHz RT CPU Benchmark
    {
        // T_DIST_7a: Drive AdjustableRoom3OADecoder directly with unit impulses at BOTH s0=0 (q=0) AND
        // s0=777 (q=5, crossing sub-block & 2048-sample chunk boundaries!) for BOTH CinemaHall (45056) & ConcertHall (81920)
        Obr3OAPool pool;
        pool.prepare(48000, 256);
        AdjustableRoom3OADecoder dec;
        dec.prepare(48000, pool, 0.40f);

        struct RoomSeamSpec { VirtualRoom vr; float r0; int distCm; int numFrames; int totalBlocks; const char* name; };
        const RoomSeamSpec roomSpecs[] = {
            { VirtualRoom::CinemaHall,  4.5f, 450, cinema_asset::kNumFrames,  192, "CinemaHall(45056)" },
            { VirtualRoom::ConcertHall, 6.0f, 600, concert_asset::kNumFrames, 340, "ConcertHall(81920)" },
        };
        struct SeamProbe { int s0; int ch; };
        const SeamProbe probes[] = { { 0, 0 }, { 777, 5 } };

        for (const auto& rs : roomSpecs) {
            dec.requestBuildAsync(rs.vr, RoomProfile::Reverberant, rs.r0);
            dec.waitForIdle();

            std::array<std::vector<float>, 16> rawL, rawR;
            if (rs.vr == VirtualRoom::CinemaHall) cinema_asset::unpackCinemaRoomOnly48k(rawL, rawR);
            else                                  concert_asset::unpackConcertRoomOnly48k(rawL, rawR);

            double worstRelErr = 0.0;
            double worstSeamErr = 0.0;
            double worstPostTail = 0.0;
            for (const auto& pr : probes) {
                dec.resetRtState();
                AdjustableRoomMetrics met{};
                std::vector<float> capL(static_cast<size_t>(rs.totalBlocks) * 256, 0.0f);
                std::vector<float> capR(static_cast<size_t>(rs.totalBlocks) * 256, 0.0f);
                std::array<std::array<float, 256>, 16> shBuf{};
                const float* shPtrs[16];
                for (int q = 0; q < 16; ++q) shPtrs[q] = shBuf[static_cast<size_t>(q)].data();

                for (int b = 0; b < rs.totalBlocks; ++b) {
                    const bool ready = dec.prepareBlockRt(true, rs.vr, RoomProfile::Reverberant,
                                                          rs.distCm, b > 0, met);
                    (void)ready;
                    for (int q = 0; q < 16; ++q) shBuf[static_cast<size_t>(q)].fill(0.0f);
                    const int blkStart = b * 256;
                    if (pr.s0 >= blkStart && pr.s0 < blkStart + 256) {
                        shBuf[static_cast<size_t>(pr.ch)][static_cast<size_t>(pr.s0 - blkStart)] = 1.0f;
                    }
                    dec.processDual3OA(shPtrs, nullptr, false,
                                       capL.data() + static_cast<size_t>(blkStart),
                                       capR.data() + static_cast<size_t>(blkStart));
                }
                double dot = 0.0, norm = 0.0;
                for (int n = 300; n < 4096; ++n) {
                    const double rL = rawL[static_cast<size_t>(pr.ch)][static_cast<size_t>(n)];
                    const double rR = rawR[static_cast<size_t>(pr.ch)][static_cast<size_t>(n)];
                    const double yL = capL[static_cast<size_t>(pr.s0 + n)];
                    const double yR = capR[static_cast<size_t>(pr.s0 + n)];
                    dot += yL * rL + yR * rR;
                    norm += rL * rL + rR * rR;
                }
                const double gainEst = (norm > 1e-18) ? (dot / norm) : 0.0;
                double errSq = 0.0, refSq = 0.0;
                for (int n = 300; n < rs.numFrames; ++n) {
                    const double eL = capL[static_cast<size_t>(pr.s0 + n)] - gainEst * rawL[static_cast<size_t>(pr.ch)][static_cast<size_t>(n)];
                    const double eR = capR[static_cast<size_t>(pr.s0 + n)] - gainEst * rawR[static_cast<size_t>(pr.ch)][static_cast<size_t>(n)];
                    const double tL = gainEst * rawL[static_cast<size_t>(pr.ch)][static_cast<size_t>(n)];
                    const double tR = gainEst * rawR[static_cast<size_t>(pr.ch)][static_cast<size_t>(n)];
                    errSq += eL * eL + eR * eR;
                    refSq += tL * tL + tR * tR;
                    if (n >= 4080 && n <= 4112) {
                        worstSeamErr = std::max(worstSeamErr, std::max(std::abs(eL), std::abs(eR)));
                    }
                }
                worstRelErr = std::max(worstRelErr, std::sqrt(errSq / std::max(refSq, 1e-18)));
                for (int n = rs.numFrames + 16; pr.s0 + n < rs.totalBlocks * 256; ++n) {
                    worstPostTail = std::max(worstPostTail,
                                             static_cast<double>(std::max(std::abs(capL[static_cast<size_t>(pr.s0 + n)]),
                                                                          std::abs(capR[static_cast<size_t>(pr.s0 + n)]))));
                }
            }
            CHECK(worstRelErr < 1e-4 && worstSeamErr < 5e-5 && worstPostTail < 1e-5,
                  "T_DIST_7a Exact Two-Stage seam parity %s (s0=0,q=0 & s0=777,q=5): relErr=%.2e seamMax=%.2e postTail=%.2e",
                  rs.name, worstRelErr, worstSeamErr, worstPostTail);
        }
        dec.shutdown();

        // T_DIST_7b: Commercial Cinema & ConcertHall 48 kHz Real-Time CPU Load Benchmark (1000 blocks = 5.33 s audio)
        for (int bi = 0; bi < 2; ++bi) {
            SpatialEngine::enableAudioThreadFtzDaz();
            auto engCpuP = std::make_unique<SpatialEngine>();
            engCpuP->prepare(48000);
            SpatialParams pCpu{};
            pCpu.engineMode = EngineMode::WideStage3OA;
            pCpu.virtualRoom = (bi == 0) ? VirtualRoom::CinemaHall : VirtualRoom::ConcertHall;
            pCpu.roomProfile = RoomProfile::Ambient;
            pCpu.listeningDistanceM = (bi == 0) ? 4.5f : 6.0f;
            engCpuP->publishParams(pCpu);
            engCpuP->waitForAdjustableRoomIdle();

            std::array<float, 256> iL{}, iR{}, oL{}, oR{};
            makeStereoStim(0, 48000, iL, iR);
            for (int b = 0; b < 64; ++b) engCpuP->processStereoBlock(iL.data(), iR.data(), oL.data(), oR.data());

            constexpr int kBenchBlocks = 1000;
            const auto t0 = std::chrono::steady_clock::now();
            double sink = 0.0;
            for (int b = 0; b < kBenchBlocks; ++b) {
                engCpuP->processStereoBlock(iL.data(), iR.data(), oL.data(), oR.data());
                sink += oL[0] + oR[255];
            }
            const double elapsedSec = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
            const double audioSec = static_cast<double>(kBenchBlocks * 256) / 48000.0;
            const double cpuPct = 100.0 * elapsedSec / audioSec;
            double hallCpuLimit = 10.0;
            if (const char* envLim = std::getenv("SPATIALSTAGE_CI_CPU_LIMIT_PCT")) {
                const double parsed = std::atof(envLim);
                if (parsed > 10.0 && parsed <= 80.0) hallCpuLimit = parsed;
            }
            CHECK(std::isfinite(sink) && cpuPct < hallCpuLimit,
                  "T_DIST_7b %s 48 kHz WideStage3OA RT CPU load: %.2f%% of 1 core (%.1f ms / %.2f s audio, < %.1f%%)",
                  (bi == 0) ? "Commercial Cinema" : "ConcertHall", cpuPct, elapsedSec * 1000.0, audioSec, hallCpuLimit);
        }
    }
}

void testV18MultiEarUnified3OAPhysicalRooms() {
    std::printf("\n=== Test 33: v1.8 Step 2B Real Measured Multi-Ear 3OA + Physical Cinema/Concert Hall + .sofa ===\n");

    auto makeMusicBlk = [](int blk, int sr, std::array<float, 256>& L, std::array<float, 256>& R) {
        constexpr float kTwoPi = 6.28318530717958647692f;
        for (int i = 0; i < 256; ++i) {
            const float t = static_cast<float>(blk * 256 + i) / static_cast<float>(sr);
            L[static_cast<size_t>(i)] =
                0.14f * std::sin(kTwoPi * 110.0f * t) +
                0.12f * std::sin(kTwoPi * 440.0f * t) +
                0.08f * std::sin(kTwoPi * 1850.0f * t) +
                0.05f * std::sin(kTwoPi * 4200.0f * t);
            R[static_cast<size_t>(i)] =
                0.14f * std::sin(kTwoPi * 110.0f * t) +
                0.12f * std::sin(kTwoPi * 554.0f * t) +
                0.08f * std::sin(kTwoPi * 2300.0f * t) +
                0.05f * std::sin(kTwoPi * 5100.0f * t);
        }
    };

    // 1. All 3 built-in real measured ears (MIT KEMAR, SADIE H20, SADIE D2) in WideStage3OA + Physical Cinema/Concert Hall
    //    + live ear switch + live distance drag + live decay trim -> 0 RT allocs, finite, loud parity, real long tail!
    {
        auto eng = std::make_unique<SpatialEngine>();
        eng->prepare(48000);

        auto measureCaseDb = [&](int earId, VirtualRoom vr, RoomProfile rp, float distM, float decay,
                                 int& outCustom3OA, int& outActiveTaps) -> double {
            SpatialParams p{};
            p.spatialEnabled = true;
            p.engineMode = EngineMode::WideStage3OA;
            p.virtualRoom = vr;
            p.roomProfile = rp;
            p.listeningDistanceM = distM;
            p.pinnaProfileId = earId;
            p.pinnaDecayPct = decay;
            p.pinnaEarlyRefEnabled = false;
            eng->publishParams(p);
            eng->waitForAdjustableRoomIdle();
            eng->reset();

            std::array<float, 256> iL{}, iR{}, oL{}, oR{};
            double sq = 0.0;
            bool fin = true;
            for (int b = 0; b < 64; ++b) {
                makeMusicBlk(b, 48000, iL, iR);
                eng->processStereoBlock(iL.data(), iR.data(), oL.data(), oR.data());
                if (b >= 24) {
                    for (int i = 0; i < 256; ++i) {
                        if (!std::isfinite(oL[static_cast<size_t>(i)]) || !std::isfinite(oR[static_cast<size_t>(i)])) fin = false;
                        sq += 0.5 * (double(oL[static_cast<size_t>(i)]) * oL[static_cast<size_t>(i)] +
                                     double(oR[static_cast<size_t>(i)]) * oR[static_cast<size_t>(i)]);
                    }
                }
            }
            outCustom3OA = eng->meters().activeCustom3OA.load();
            outActiveTaps = eng->adjustableRoom().publishedActiveTaps();
            return fin ? (10.0 * std::log10(sq / (40.0 * 256.0) + 1e-18)) : -999.0;
        };

        int cKu = 0, tKu = 0, cKemCin = 0, tKemCin = 0, cH20Con = 0, tH20Con = 0, cD2Dir = 0, tD2Dir = 0, cH20Dec = 0, tH20Dec = 0;
        const double dbKuCin  = measureCaseDb(0, VirtualRoom::CinemaHall,  RoomProfile::Ambient, 4.5f, 1.0f, cKu, tKu);
        const double dbKemCin = measureCaseDb(1, VirtualRoom::CinemaHall,  RoomProfile::Ambient, 4.5f, 1.0f, cKemCin, tKemCin);
        const double dbH20Con = measureCaseDb(2, VirtualRoom::ConcertHall, RoomProfile::Reverberant, 6.0f, 1.0f, cH20Con, tH20Con);
        const double dbH20Dec = measureCaseDb(2, VirtualRoom::ConcertHall, RoomProfile::Reverberant, 6.0f, 0.35f, cH20Dec, tH20Dec);
        const double dbD2Dir  = measureCaseDb(3, VirtualRoom::ListeningRoom, RoomProfile::Direct, 1.5f, 1.0f, cD2Dir, tD2Dir);

        const double maxLoudDelta = std::max({ std::abs(dbKemCin - dbKuCin),
                                               std::abs(dbH20Con - dbKuCin),
                                               std::abs(dbH20Dec - dbKuCin),
                                               std::abs(dbD2Dir  - dbKuCin) });
        CHECK(cKu == 0 && cKemCin == 1 && cH20Con == 1 && cH20Dec == 1 && cD2Dir == 1 &&
              tKemCin > 16000 && tH20Con > 40000 && tH20Dec < tH20Con && tD2Dir <= 1024 &&
              maxLoudDelta < 2.9,
              "Multi-ear 3OA Physical Halls (4-tone chord): KU=%.2f KEMAR_Cin=%.2f(t=%d) H20_Con=%.2f(t=%d->dec35=%d) D2_Dir=%.2f(t=%d) maxDelta=%.2fdB",
              dbKuCin, dbKemCin, tKemCin, dbH20Con, tH20Con, tH20Dec, dbD2Dir, tD2Dir, maxLoudDelta);

        // Live streaming ear + room + distance switching under ScopedForbidRtAlloc (0 RT allocs, zero NaN!)
        SpatialParams p{};
        p.spatialEnabled = true;
        p.engineMode = EngineMode::WideStage3OA;
        p.virtualRoom = VirtualRoom::CinemaHall;
        p.roomProfile = RoomProfile::Ambient;
        p.listeningDistanceM = 4.5f;
        p.pinnaProfileId = 1;
        p.vocalDirectMix = 0.35f; // Exercises per-slot directSpecL/R crossfade across ear switches!
        eng->publishParams(p);
        eng->waitForAdjustableRoomIdle();

        std::array<float, 256> iL{}, iR{}, oL{}, oR{};
        bool allFin = true;
        int rtAllocs = 0;
        for (int b = 0; b < 80; ++b) {
            if (b == 15) { p.listeningDistanceM = 6.2f; eng->publishParams(p); eng->waitForAdjustableRoomIdle(); }
            if (b == 30) { p.pinnaProfileId = 2; p.virtualRoom = VirtualRoom::ConcertHall; p.listeningDistanceM = 6.0f; eng->publishParams(p); eng->waitForAdjustableRoomIdle(); }
            if (b == 50) { p.pinnaProfileId = 3; p.roomProfile = RoomProfile::Direct; eng->publishParams(p); eng->waitForAdjustableRoomIdle(); }
            if (b == 65) { p.pinnaProfileId = 0; p.virtualRoom = VirtualRoom::ListeningRoom; p.roomProfile = RoomProfile::Ambient; p.listeningDistanceM = 1.5f; eng->publishParams(p); }
            makeMusicBlk(b, 48000, iL, iR);
            {
                ScopedForbidRtAlloc guard;
                eng->processStereoBlock(iL.data(), iR.data(), oL.data(), oR.data());
                rtAllocs += g_rtAllocCount;
            }
            for (int i = 0; i < 256; ++i) {
                if (!std::isfinite(oL[static_cast<size_t>(i)]) || !std::isfinite(oR[static_cast<size_t>(i)])) allFin = false;
            }
        }
        CHECK(allFin && rtAllocs == 0,
              "Live multi-ear + Cinema<->Concert<->Direct + vocalDirectMix streaming: finite=%d rtAllocs=%d",
              allFin ? 1 : 0, rtAllocs);
    }

    // 2. Native 7.1 routing: MIT KEMAR + Direct -> 14ch Discrete; MIT KEMAR + CinemaHall -> 3OA Physical Hall!
    {
        auto eng = std::make_unique<SpatialEngine>();
        eng->prepare(48000);
        eng->discreteConvolverMut().buildAndPublishSlot(PinnaProfileId::Kemar, RoomProfile::Direct, 1.0f, false);

        std::array<std::array<float, 256>, 8> in71{};
        const float* inPtrs[8] = {
            in71[0].data(), in71[1].data(), in71[2].data(), in71[3].data(),
            in71[4].data(), in71[5].data(), in71[6].data(), in71[7].data()
        };
        std::array<float, 256> oL{}, oR{};
        float* outPtrs[2] = { oL.data(), oR.data() };
        constexpr float kTwoPi = 6.28318530717958647692f;

        SpatialParams p{};
        p.spatialEnabled = true;
        p.inputOverride = InputOverride::ForceNativeSurround;
        p.pinnaProfileId = static_cast<int>(PinnaProfileId::Kemar);
        p.roomProfile = RoomProfile::Direct;
        p.pinnaEarlyRefEnabled = false;
        eng->publishParams(p);

        for (int b = 0; b < 12; ++b) {
            for (auto& c : in71) c.fill(0.0f);
            for (int i = 0; i < 256; ++i) in71[6][static_cast<size_t>(i)] = 0.25f * std::sin(kTwoPi * 900.0f * (b * 256 + i) / 48000.0f);
            eng->processBlock(inPtrs, 8, outPtrs, 2);
        }
        const int discOnDirect = eng->meters().activePinnaDiscrete.load();
        const int c3OnDirect   = eng->meters().activeCustom3OA.load();

        p.virtualRoom = VirtualRoom::CinemaHall;
        p.roomProfile = RoomProfile::Ambient;
        p.listeningDistanceM = 4.5f;
        eng->publishParams(p);
        eng->waitForAdjustableRoomIdle();
        for (int b = 0; b < 12; ++b) {
            for (auto& c : in71) c.fill(0.0f);
            for (int i = 0; i < 256; ++i) in71[6][static_cast<size_t>(i)] = 0.25f * std::sin(kTwoPi * 900.0f * (b * 256 + i) / 48000.0f);
            eng->processBlock(inPtrs, 8, outPtrs, 2);
        }
        const int discOnCinema = eng->meters().activePinnaDiscrete.load();
        const int c3OnCinema   = eng->meters().activeCustom3OA.load();
        CHECK(discOnDirect == 1 && c3OnDirect == 0 && discOnCinema == 0 && c3OnCinema == 1,
              "Native 7.1 MIT KEMAR routing: Direct(disc=%d 3oa=%d) -> CinemaHall(disc=%d 3oa=%d)",
              discOnDirect, c3OnDirect, discOnCinema, c3OnCinema);
    }

    // 3. User 3D .sofa -> Real Physical Concert Hall (> 800 ms true Lebedev-86 hall tail!) + 0.000e+00 OBR parity
#ifdef SPATIAL_MYSOFA_TEST_DIR
    {
        const std::filesystem::path mitPath = std::filesystem::path(SPATIAL_MYSOFA_TEST_DIR) / "share" / "MIT_KEMAR_normal_pinna.sofa";
        auto eng = std::make_unique<SpatialEngine>();
        eng->prepare(48000);
        const auto lr = eng->loadCustomPinnaFromPath(mitPath.wstring());
        SpatialParams p{};
        p.spatialEnabled = true;
        p.engineMode = EngineMode::WideStage3OA;
        p.virtualRoom = VirtualRoom::ConcertHall;
        p.roomProfile = RoomProfile::Reverberant;
        p.listeningDistanceM = 6.0f;
        p.pinnaProfileId = static_cast<int>(PinnaProfileId::CustomWav);
        p.pinnaDecayPct = 1.0f;
        eng->publishParams(p);
        eng->waitForAdjustableRoomIdle();

        // Feed a 100 ms burst then measure physical reverb tail energy at 350..650 ms (impossible under old 280 ms synthetic cap!)
        std::array<float, 256> iL{}, iR{}, oL{}, oR{};
        double eBurst = 0.0, eLateTail = 0.0;
        bool fin = true;
        for (int b = 0; b < 140; ++b) {
            if (b < 20) makeMusicBlk(b, 48000, iL, iR);
            else { iL.fill(0.0f); iR.fill(0.0f); }
            eng->processStereoBlock(iL.data(), iR.data(), oL.data(), oR.data());
            for (int i = 0; i < 256; ++i) {
                if (!std::isfinite(oL[static_cast<size_t>(i)]) || !std::isfinite(oR[static_cast<size_t>(i)])) fin = false;
                const double e = double(oL[static_cast<size_t>(i)]) * oL[static_cast<size_t>(i)] +
                                 double(oR[static_cast<size_t>(i)]) * oR[static_cast<size_t>(i)];
                if (b < 25) eBurst += e;
                else if (b >= 68 && b < 120) eLateTail += e; // ~360..640 ms post-onset!
            }
        }
        const double lateRelDb = 10.0 * std::log10((eLateTail + 1e-18) / (eBurst + 1e-18));
        const int taps = eng->adjustableRoom().publishedActiveTaps();
        CHECK(lr.ok && lr.supports3OA && fin && eng->meters().activeCustom3OA.load() == 1 &&
              taps > 40000 && lateRelDb > -48.0,
              "3D .sofa + Physical Concert Hall: activeTaps=%d (>40000), lateTail(360..640ms)=%.1f dB (>-48 dB)",
              taps, lateRelDb);
    }
#endif
}

