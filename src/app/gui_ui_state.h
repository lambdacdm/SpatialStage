#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <string>
#include <vector>

#include "app/autoeq_store.h"
#include "app/config_store.h"
#include "app/gui_eq_internal.h"
#include "app/workshop_presets.h"
#include "dsp/discrete_pinna.h"
#include "dsp/personal_hearing.h"
#include "dsp/spatial_types.h"
#include "dsp/workshop_types.h"
#include "imgui.h"

namespace spatial {

enum class AppPage : int {
    Soundstage = 0, // 空间声场 (5 Peer Scenes: 音乐 / 电影 / 游戏 / 自定义 / 创意工坊)
    Equalizer = 1,  // 均衡 (2 Sub-Tabs: 曲线 / 耳机; Home Theater hides 耳机)
    Hearing = 2,    // 听觉 (Standalone Headphones-only Personal Hearing Calibration + 7.1 Pinna/BRIR)
    AppsGlobal = 3, // 应用 (Per-App Routing + Game Auto-Presets + Audio Diagnostics)
    Settings = 4,   // 设置 (General, Hotkeys, 2-step Beginner Guide, Version & Update)
    Count = 5
};

enum class EqSubTab : int {
    Curve = 0,     // 曲线 (Stage-B Scene Flavor / Manual Pro-Q Canvas)
    Headphone = 1, // 耳机 (Stage-A Global Headphone AutoEq Calibration)
    Count = 2
};

enum class DomeDragAxis : int {
    None = 0,
    Width = 1,
    Distance = 2,
    DistanceDimmed = 3
};

// Shared ear-calibration accents used by both main Hearing page & Automated Wizard modal
inline constexpr ImU32 kColEarLeft  = IM_COL32(38, 216, 246, 245);  // Cyan
inline constexpr ImU32 kColEarRight = IM_COL32(251, 146, 60, 245);  // Coral-Orange

// Continuous EMA + 2.5 Hz (400 ms) text latch + deadband -> ZERO telemetry ghosting!
struct TelemetryDisplayState {
    float latEma = 0.0f, cpuEma = 0.0f, ppmEma = 0.0f, outDbEma = -60.0f;
    float outPeakLEma = 0.0f, outPeakREma = 0.0f;
    float radarEma[kRadarSectors] = {};
    bool initialized = false;

    float dispLatMs = 0.0f, dispCpuPct = 0.0f, dispPpm = 0.0f, dispOutDb = -60.0f;
    float latchTimerSec = 0.0f;

    void update(float dt, float rawLatMs, float rawCpuPct, float rawPpm,
                float rawOutDb, const SpatialMeters& m) noexcept {
        dt = std::clamp(dt, 0.001f, 0.25f);
        rawOutDb = std::clamp(rawOutDb, -60.0f, 0.0f);
        auto alpha = [&](float tau) { return 1.0f - std::exp(-dt / tau); };

        if (!initialized) {
            latEma = dispLatMs = rawLatMs;
            cpuEma = dispCpuPct = rawCpuPct;
            ppmEma = dispPpm = rawPpm;
            outDbEma = dispOutDb = rawOutDb;
            initialized = true;
        } else {
            latEma += alpha(0.40f) * (rawLatMs - latEma);
            cpuEma += alpha(0.60f) * (rawCpuPct - cpuEma);
            ppmEma += alpha(0.80f) * (rawPpm - ppmEma);
            const float dbTau = (rawOutDb > outDbEma) ? 0.06f : 0.35f;
            outDbEma += alpha(dbTau) * (rawOutDb - outDbEma);
        }

        // Perceptual dB mapping (-54..0 dBFS -> [0, 1]) for Spatial-OFF stereo L/R bars
        auto peakToNorm = [](float pk) noexcept {
            if (pk <= 1e-5f) return 0.0f;
            const float db = 20.0f * std::log10(pk);
            return std::clamp((db + 54.0f) / 54.0f, 0.0f, 1.0f);
        };
        const float tgtL = peakToNorm(m.outPeakL.load(std::memory_order_relaxed));
        const float tgtR = peakToNorm(m.outPeakR.load(std::memory_order_relaxed));
        outPeakLEma += alpha(tgtL > outPeakLEma ? 0.035f : 0.22f) * (tgtL - outPeakLEma);
        outPeakREma += alpha(tgtR > outPeakREma ? 0.035f : 0.22f) * (tgtR - outPeakREma);

        for (int s = 0; s < kRadarSectors; ++s) {
            const float raw = m.radarSector[s].load(std::memory_order_relaxed);
            const float target = std::clamp(std::sqrt(raw * 7.5f), 0.0f, 1.0f);
            const float tau = (target > radarEma[s]) ? 0.045f : 0.24f;
            radarEma[s] += alpha(tau) * (target - radarEma[s]);
        }

        latchTimerSec += dt;
        if (latchTimerSec >= 0.40f) {
            latchTimerSec = 0.0f;
            if (std::abs(latEma - dispLatMs) >= 0.2f)  dispLatMs = latEma;
            if (std::abs(cpuEma - dispCpuPct) >= 0.2f) dispCpuPct = cpuEma;
            if (std::abs(ppmEma - dispPpm) >= 2.0f)    dispPpm = ppmEma;
            if (std::abs(outDbEma - dispOutDb) >= 1.0f || outDbEma <= -59.5f) dispOutDb = outDbEma;
        }
    }
};

struct UiFonts {
    ImFont* regular = nullptr;
    ImFont* bold = nullptr;
    ImFont* mono = nullptr;
};

// Cheap POD snapshot of UI-visible async state for true 0-FPS idle frame pacing.
struct UiFrameFingerprint {
    uint64_t snapVersion = 0;
    int bridgeState = 0;
    int captureCh = 0;
    int renderCh = 0;
    int activeSampleRate = 48000;
    bool renderRaw = false;
    bool exclusiveActive = false;
    bool feedbackTripped = false;
    bool activeNativeSurround = false;
    bool activePinnaDiscrete = false;
    bool activeCustom3OA = false;
    bool isGreenMode = false;
    bool gameOverlayEngaged = false;
    bool gameEqOverlayActive = false;
    int autoEqNetState = 0;
    uint64_t autoEqProfileGen = 0;
    uint64_t autoEqCatalogEpoch = 0;
    int updateCheckStatus = 0;
    bool hasAnyToast = false;
    bool openDeviceModal = false;
    bool openEarWizard = false;
    int activePage = 0;
    int activeScene = 0;
    int roomProfile = 0;
    int virtualRoom = 0;
    uint32_t listeningDistanceBits = 0;
    bool spatialEnabled = false;
    bool soundstageAdvOpen = false;
    bool eqMasterBypass = false;
    bool eqAutoLoudnessEnabled = true;
    uint32_t flavorUserPreampBits = 0;
    bool hpCalEqEnabled = false;
    bool flavorEqEnabled = false;
    uint32_t flavorProfileEpoch = 0;
    uint32_t hpCalProfileEpoch = 0;
    int eqSubTab = 0;
    int outputTarget = 0;
    int levelerStrength = 0;
    bool personalHearingEnabled = false;
    uint32_t personalHearingEpoch = 0;
    bool workshopPostEditSync = false;
    bool workshopScriptCompiled = false;
    bool developerModeEnabled = false;
    bool devProtoEnabled = false;
    bool devLabWindowOpen = false;
    uint64_t devLabParamsHash = 0;
    int devLabEffectState = 0;

    bool operator==(const UiFrameFingerprint&) const noexcept = default;
};

// Unified Pro-Q Interactive Parametric Canvas & Scrollable Multi-Row Band Table state
struct ProQUiState {
    struct BandEditBuf {
        char freq[24] = "1000";
        char gain[24] = "0.0";
        char q[24] = "1.41";
    };
    int selectedBand = -1;
    int yRangeMode = 0; // 0=Auto (±9 default, ±12 when plotH>=360dp), 1=±6, 2=±9, 3=±12
    bool hideTotalCurve = false;
    bool hideHpCurve = false;
    bool hideFlavorCurve = false;
    int hoveredRowBand = -1;
    int dragCandidateBand = -1;
    int draggingBand = -1;
    bool dragMoved = false;
    bool dragUsedShift = false;
    ImVec2 dragStartMouse{};
    ImVec2 lastDragMouse{};
    double dragLogFreq = 0.0;
    float dragGainDb = 0.0f;
    float dragStartFreqHz = 1000.0f;
    bool dragLockedX = false;
    int contextBand = -1;
    int presetLibTab = 0;          // 0 = 音乐, 1 = 电影, 2 = 游戏
    int presetLibClosedFrame = -10;
    bool smokeOpenPresetLibOnce = false;

    BandEditBuf rowBufs[kMaxCustomPeqBands]{};
    int activeField = -1; // -1=none, 0=freq, 1=gain, 2=Q
    int activeBand = -1;
    int inspectorEpoch = 0;

    // Value-keyed UI curve caches (0 transcendental calls/frame when idle!)
    static constexpr int kProQCurvePts = 220;
    bool sumCacheValid = false;
    eq_ui::EqBankCurveKey sumCacheKey{};
    std::array<double, kProQCurvePts> sumCacheDb{};

    bool focusCacheValid = false;
    eq_ui::EqFocusCurveKey focusCacheKey{};
    std::array<double, kProQCurvePts> focusCacheDb{};

    bool hpOverlayCacheValid = false;
    bool hpOverlayNonFlat = false;
    eq_ui::EqBankCurveKey hpOverlayCacheKey{};
    std::array<double, kProQCurvePts> hpOverlayCacheDb{};
};

// Shared value-keyed Preamp Breakdown, Headphone Preview Plot & Custom EQ Mini-Curve caches
struct EqPlotCaches {
    bool preampValid = false;
    eq_ui::EqPreampCacheKey preampKey{};
    float autoLoudDb = 0.0f;
    float totalPreDb = 0.0f;

    bool flavorPreampValid = false;
    eq_ui::EqPreampCacheKey flavorPreampKey{};
    float flavorAutoLoudDb = 0.0f;
    float flavorTotalPreDb = 0.0f;

    bool combinedPreampValid = false;
    eq_ui::EqCombinedPreampCacheKey combinedPreampKey{};
    float combinedAutoLoudDb = 0.0f;
    float combinedTotalPreDb = 0.0f;

    static constexpr int kHpPlotPts = 180;
    bool hpPlotValid = false;
    eq_ui::EqBankCurveKey hpPlotKey{};
    std::array<double, kHpPlotPts> hpPlotDb{};

    static constexpr int kCustomMiniPts = 28;
    struct CustomSlotMiniCache {
        bool valid = false;
        int bandCount = 0;
        std::array<uint32_t, kMaxCustomPeqBands * 4> bandBits{};
        std::array<float, kCustomMiniPts> db{};
    };
    std::array<CustomSlotMiniCache, 3> customMiniCaches{};
};

// v1.3 Personal Hearing Calibration & Discrete 14ch 7.1 Pinna UI state
struct EarUiState {
    int editEar = 0;          // 0 = 左耳, 1 = 右耳, 2 = 双耳同步
    int draggingBand = -1;    // 0..5 while dragging node on L/R audiogram
    int draggingEar = 0;      // 0 = L, 1 = R

    // Value-keyed pure-dB curve & score caches (projected linearly to current plot rect -> 0 resize/DPI drift!)
    static constexpr int kEarCurvePts = 64;
    struct EarCurveCacheKey {
        std::array<uint32_t, kHearingBands> leftBits{};
        std::array<uint32_t, kHearingBands> rightBits{};
        uint32_t strengthBits = 0;
        uint32_t balanceBits = 0;
        int sampleRate = 48000;
        bool operator==(const EarCurveCacheKey&) const noexcept = default;
    };
    bool curveCacheValid = false;
    EarCurveCacheKey curveCacheKey{};
    std::array<float, kEarCurvePts> curveDbL{};
    std::array<float, kEarCurvePts> curveDbR{};

    struct EarScoreCacheKey {
        bool hasMeasurement = false;
        std::array<uint32_t, kHearingBands> rawLBits{};
        std::array<uint32_t, kHearingBands> rawRBits{};
        bool operator==(const EarScoreCacheKey&) const noexcept = default;
    };
    bool scoreCacheValid = false;
    EarScoreCacheKey scoreCacheKey{};
    HearingScoreResult cachedScore{};

    // 1:1 HP Sound Calibration Modal Wizard state
    // Strictly uses ISO 8253-1 Modified Hughson-Westlake Automated Staircase
    HughsonWestlakeStaircase staircase{};
    uint32_t staircaseSeed = 0x51A7E213u;
    float testRefOffsetDb = 0.0f;         // [-18, +6] dB in-app Step 0 volume slider (0 dB = -19 LUFS!)
    bool openWizardRequested = false;
    bool wizardOpen = false;
    int wizardStep = 0;                   // 0=RefVol, 1=Left6, 2=Right6, 3=Center3, 4=Result
    int wizardBandIdx = 0;                // Clinical sequence index 0..5 -> kHearingClinicalOrder[wizardBandIdx]
    bool wizardMuted = false;
    bool wizardEarInterlude = false;      // Calm rest card between Left Ear and Right Ear
    float wizardInterludeGuardSec = 0.0f; // 0.65 s anti-accidental-Space skip guard on interlude
    float wizardBandGuardSec = 0.0f;      // 0.35 s anti-double-tap guard right after band lock
    int wizardTotalFalseAlarms = 0;
    std::array<bool, kHearingBands> draftMeasuredL{};
    std::array<bool, kHearingBands> draftMeasuredR{};
    std::array<float, kHearingBands> draftThreshL{ -56.0f, -60.0f, -62.0f, -64.0f, -64.0f, -58.0f };
    std::array<float, kHearingBands> draftThreshR{ -56.0f, -60.0f, -62.0f, -64.0f, -64.0f, -58.0f };
    std::array<float, kCenterAlignBands> draftCenterBal{ 0.0f, 0.0f, 0.0f };
    bool draftHasCenter = false;

    // Cached active pinna / 3OA SOFA metrics & room sync tracker
    PinnaSlotMetrics pinnaMetrics{};
    float customSphereCoveragePct = 0.0f;
    bool customSupports3OA = false;
    RoomProfile lastBuiltPinnaRoom = RoomProfile::Ambient;
    VirtualRoom lastBuiltPinnaVirtualRoom = VirtualRoom::ListeningRoom;
    float lastBuiltPinnaDistanceM = 1.5f;
    std::chrono::steady_clock::time_point lastPinnaRebuildTime{};
    int lastRadarAuditionCh = -1;
    float radarAuditionGlowSec = 0.0f;

    std::string toastText;
    ImU32 toastCol = 0;
    float toastTimerSec = 0.0f;
};

// Headphone Optimization (AutoEq) UI state
struct AutoEqUiState {
    std::array<char, 128> popupQueryBuf{};
    std::array<char, 128> pageQueryBuf{};
    int formFilter = 0; // 0 = 全部, 1 = 头戴, 2 = 入耳
    bool popupSearchDirty = true;
    bool pageSearchDirty = true;
    bool resetPopupScroll = false;
    bool resetPageScroll = false;
    bool smokeOpenPopupOnce = false;
    int popupClosedFrame = -10;
    std::vector<AutoEqCatalogItem> popupResults;
    std::vector<AutoEqCatalogItem> pageResults;
    std::vector<std::string> cachedRecentKeys;
    uint64_t cachedRecentEpoch = 0;
    std::vector<AutoEqCatalogItem> cachedRecentItems;

    HeadphoneFormFactor activeFormFactor = HeadphoneFormFactor::OverEar;
    bool activeHasSameRigHd650 = false;

    // 16-entry LRU calibration fit cache (keyed with AutoEqStore::catalogEpoch & hasSameRigHd650)
    static constexpr int kCalLruCap = 16;
    std::array<eq_ui::AutoEqCalCacheEntry, kCalLruCap> calLru{};
    uint64_t calLruClock = 0;

    bool cloudSyncedOnce = false;
    uint64_t pendingCloudGen = 0;
    uint64_t lastHandledProfileGen = 0;
    AutoEqNetStatus lastNetStatus{};

    std::string toastText;
    ImU32 toastCol = 0;
    float toastTimerSec = 0.0f;
};

// Spatial Workshop UI state (completely isolated from standard 4-scene controls)
struct WorkshopUiState {
    std::vector<WorkshopPresetEntry> userPresets;
    std::string draftCode;
    bool hasDraft = false;

    std::string activeTitle = "颅内双箱巡航";
    std::string activeAuthor = "SpatialStage 官方";
    std::string activeCategory = "空间轨迹";
    std::string activeDesc = "两只虚拟监听音箱以 120° 黄金夹角绕头顺时针丝滑旋转，定位鲜明不晕不爆音。";
    std::string activeCleanCode;
    std::vector<WorkshopParamSpec> activeParams;

    std::array<char, 2048> promptBuf{};
    int promptEpoch = 0;
    std::array<char, 32768> codeBuf{};
    int codeEpoch = 0;
    bool codeDirty = false;
    bool scriptCompiled = false;
    bool lastCompileOk = true;
    int lastErrorLine = 0;
    std::string lastErrorMsg;

    std::string toastText;
    ImU32 toastCol = 0;
    float toastTimerSec = 0.0f;
    float postEditSyncSec = 0.0f;   // 0.20 s window after preset/slider/orb edit so 3D dome refreshes cleanly even while silent
    bool wasWorkshopSilent = true;  // Tracks silence -> active transitions to clear stale comet trails

    // Interactive 3D dome orb dragging & guidance state
    int hoveredOrb = -1;
    int draggingOrb = -1;
    bool dragElevMode = false;
    ImVec2 dragGrabOffset{};
    ImVec2 dragLastMouse{};
    float dragTargetAzDeg = 0.0f;
    float dragTargetElDeg = 0.0f;
    bool highlightPasteStep = false;

    // 3-frame comet motion trail history for 3D floating orbs
    static constexpr int kTrailLen = 4;
    std::array<std::array<WorkshopLiveObjectVis, kMaxWorkshopObjects>, kTrailLen> orbHistory{};
    int orbHistoryHead = 0;
    float orbTrailAccumSec = 0.0f;
    WorkshopTelemetrySnapshot liveTel{};
};

// 2-Tier owned-value cache for Soundstage Live Scene App Strip (0 allocs/sorts/UTF-8 per 60 FPS frame!).
struct LiveSceneStripCache {
    // Tier 1: matched session summary (owned values — ZERO dangling pointers into uiSnap_.sessions!)
    bool matchValid = false;
    uint64_t matchSnapVer = 0;
    SceneSlot matchSlot = SceneSlot::Music;
    bool hasMatch = false;
    bool topIsActive = false;
    bool topIsRoutedToVirtual = false;
    bool topActiveStreamOnVirtual = false;
    std::wstring topExeName;
    std::vector<uint32_t> topAllPids;
    std::string fullAppName;
    bool hasVoiceIso = false;
    std::string voiceTooltip;

    // Tier 2: font/width/DPI-dependent layout & truncated strings
    bool layoutValid = false;
    uint64_t layoutSnapVer = 0;
    SceneSlot layoutSlot = SceneSlot::Music;
    bool layoutIsGreen = false;
    bool layoutGlobalOn = false;
    bool layoutPolicyDegraded = false;
    uint32_t layoutWidthBits = 0;
    uint32_t layoutDpiBits = 0;

    bool tightStrip = false;
    const char* prefix = "";
    ImVec2 pfxTs{};
    bool hasEmptyDisp = false;
    std::string dispEmptyTxt;
    ImVec2 emptyTs{};
    bool canInlineToggle = false;
    float actBtnW = 0.0f;
    const char* stateTag = "";
    float tagW = 0.0f;
    ImVec2 tts{};
    bool useVoiceIconOnly = false;
    float voiceW = 0.0f;
    ImVec2 vts{};
    bool hasDispName = false;
    std::string dispName;
    ImVec2 nts{};

    void invalidateLayout() noexcept { layoutValid = false; }
};

// 2-Tier cache for Status Footer strings & button measurements (0 allocs per 60 FPS frame!).
struct StatusFooterCache {
    // Static right-button widths (keyed on DPI only)
    bool btnValid = false;
    uint32_t btnDpiBits = 0;
    float btn1W = 0.0f;
    float btn2W = 0.0f;
    float rightBlockW = 0.0f;

    // Full formatted chain strings
    bool fullValid = false;
    uint64_t fullSnapVer = 0;
    bool fullAudioInit = false;
    int fullCapCh = 0;
    int fullRenCh = 0;
    std::string fullVirt;
    std::string fullPhys;

    // Truncated chain strings (keyed on fullKey + chainMaxW + DPI)
    bool truncValid = false;
    uint32_t truncMaxWBits = 0;
    uint32_t truncDpiBits = 0;
    std::string dispVirt;
    std::string dispPhys;
    ImVec2 vtTs{};
    ImVec2 ptTs{};

    void invalidateForDpi() noexcept {
        btnValid = false;
        truncValid = false;
    }
};

}  // namespace spatial
