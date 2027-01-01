#pragma once

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <limits>
#include <new>
#include <random>
#include <string>
#include <vector>

#include "app/config_store.h"
#include "app/workshop_presets.h"
#include "dsp/allpass_diffuse_3oa.h"
#include "dsp/autoeq_calibrator.h"
#include "dsp/cinema_room_asset.h"
#include "dsp/concert_room_asset.h"
#include "dsp/spatial_engine.h"
#include "dsp/upmixer_widestage_3oa.h"
#include "dsp/workshop_sandbox.h"
#include "obr/ambisonic_encoder/ambisonic_encoder.h"

// Single shared Mechanical Zero-RT-Allocation Guard across all dsp_tests translation units!
// Defined ONCE in tests/dsp_tests_main.cpp alongside global operator new/new[]/aligned new.
extern thread_local bool g_forbidRtAlloc;
extern thread_local int g_rtAllocCount;
extern int g_failures;

inline constexpr float kPi = 3.14159265358979323846f;

struct ScopedForbidRtAlloc {
    ScopedForbidRtAlloc() noexcept {
        g_rtAllocCount = 0;
        g_forbidRtAlloc = true;
    }
    ~ScopedForbidRtAlloc() noexcept {
        g_forbidRtAlloc = false;
    }
    ScopedForbidRtAlloc(const ScopedForbidRtAlloc&) = delete;
    ScopedForbidRtAlloc& operator=(const ScopedForbidRtAlloc&) = delete;
};

#define CHECK(cond, fmt, ...)                                                   \
    do {                                                                        \
        if (!(cond)) {                                                          \
            std::printf("  [FAIL] " fmt "\n", ##__VA_ARGS__);                   \
            ++g_failures;                                                       \
        } else {                                                                \
            std::printf("  [PASS] " fmt "\n", ##__VA_ARGS__);                   \
        }                                                                       \
    } while (0)

// Sharded test declarations
void testShAccuracy();
void testStftLatencyAndCola();
void testPhaseSweepZeroSingularity();
void testAllPassDiffuseIsotropyAndFlatness();
void testLr4CrossoverAlignment();
void testZeroRtAllocAndCpu();
void testHrirSelfDerivation();
void testMovieDirectionalAndDualSource();
void testAntiPhaseStability();
void testNative71BypassAndHotExplosionGuard();
void testNative71LfeDryAndPhaseAlignment();
void testNative71SurroundTrimAndDialogueBoost();
void testPostBinauralHpCalEqIsolationAndBitExactMusic();
void testDolbyVolumeLeveler();
void testZeroOvershootLookaheadLimiter();
void testVocalDirectMixAndEqStrengthFixes();
void testFullEngineOffInvarianceAndLevelerRtSafety();

void testWorkshopOffBitExactInvariance();
void testWorkshopSecuritySandboxAndLimiter();
void testWorkshopZeroRtAllocAndEndurance();
void testWorkshopPresetsRotationAndPasteExtractor();
void testWorkshopBlindAiPromptsAndRedTeamRegressions();

void testAutoEqCalibratorAndClicklessHpCal();
void testUnifiedProQAndThreeTargetSystem();
void testEqOptimizationBitParityAndPerf();
void testV13ThreeLayerEqPersonalHearingAndDiscretePinna();
void testV16UnifiedEqMasterAndCombinedPreamp();

void testV14NativeSofaImportAndHardening();
void testV15Phase2Sofa3OAMagLSAndRoom();
void testV17AdjustableRoomCinemaAndDistance();
void testV18MultiEarUnified3OAPhysicalRooms();

void testUnifiedLowLatencyDirectBypass();
void testStep1BugFixesAndRegressions();
void testV18MultiSampleRateEngineAndDirectSleep();
void testStep3ColdStartTablesLazyRamAndRoomAssets();
void testV18PolishSilenceSleepAndFusedMac();
void testClicklessSceneAndRoomTransitions();
void testDevDirLiftZeroAndSoftGs();
