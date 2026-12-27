// SpatialStage — "人耳" Sub-Tab: Personal Left/Right Hearing Calibration (1:1 HP Sound Calibration)
// + Discrete 14-Channel 7.1 Pinna / BRIR Decay & Hot-Swap Manager

#include "app/gui_app.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <string>

#include "app/gui_eq_internal.h"
#include "app/ui_typography.h"
#include "app/ui_widgets.h"
#include "app/win32_shell_utils.h"
#include "imgui.h"

namespace spatial {

using namespace ui;

namespace {

constexpr ImU32 kColEarLeft  = IM_COL32(38, 216, 246, 245);  // Cyan
constexpr ImU32 kColEarRight = IM_COL32(251, 146, 60, 245);  // Coral-Orange

static const char* kFreqLabels[kHearingBands] = { "250", "500", "1k", "2k", "4k", "8k" };
static const char* kFreqFullLabels[kHearingBands] = { "250 Hz", "500 Hz", "1 kHz", "2 kHz", "4 kHz", "8 kHz" };
static const char* kCenterFreqLabels[kCenterAlignBands] = { "500 Hz (人声主体)", "2 kHz (辅音定位)", "6 kHz (高频空间)" };

static constexpr const char* kMedicalDisclaimer =
    "免责声明：本测试仅用于个人耳机听感微调与娱乐参考，不构成医疗诊断或专业听力评估；"
    "若感到明显听力下降、耳鸣或双耳严重失衡，请前往正规医院耳鼻喉科检查。";

float earFreqToX(float freqHz, float x0, float w) noexcept {
    const float logMin = std::log(180.0f);
    const float logMax = std::log(11000.0f);
    const float u = (std::log(std::clamp(freqHz, 180.0f, 11000.0f)) - logMin) / (logMax - logMin);
    return x0 + std::clamp(u, 0.0f, 1.0f) * w;
}

float earDbToY(float db, float y0, float h) noexcept {
    // [-6.5, +6.5] dB range
    const float u = (6.5f - std::clamp(db, -6.5f, 6.5f)) / 13.0f;
    return y0 + u * h;
}

float earYToDb(float y, float y0, float h) noexcept {
    if (h <= 1.0f) return 0.0f;
    const float u = std::clamp((y - y0) / h, 0.0f, 1.0f);
    return std::clamp(6.5f - u * 13.0f, -6.0f, 6.0f);
}

}  // namespace

void SpatialStageApp::setEarToast(const std::string& msg, ImU32 col) {
    earUi_.toastText = msg;
    earUi_.toastCol = col;
    earUi_.toastTimerSec = 4.2f;
}

void SpatialStageApp::recomputePersonalHearingFromProfile(bool autoEnable, bool saveToDisk) {
    float compL[kHearingBands]{};
    float compR[kHearingBands]{};
    computeHearingCompensation(config_.hearingProfile.rawThreshLDbfs.data(),
                               config_.hearingProfile.rawThreshRDbfs.data(),
                               config_.hearingProfile.hasCenterAlign,
                               config_.hearingProfile.centerBalanceDb.data(),
                               compL, compR);
    for (int i = 0; i < kHearingBands; ++i) {
        config_.params.personalLeftDb[i] = compL[i];
        config_.params.personalRightDb[i] = compR[i];
    }
    if (autoEnable) config_.params.personalHearingEnabled = true;
    config_.params.personalHearingAbBypass = false;
    ++config_.params.personalHearingEpoch;
    pushParamsAndSave(saveToDisk);
}

void SpatialStageApp::rebuildActivePinnaSlot(bool publishParams) {
    const auto pid = static_cast<PinnaProfileId>(
        std::clamp(config_.params.pinnaProfileId, 0, static_cast<int>(PinnaProfileId::Count) - 1));
    if (pid == PinnaProfileId::ObrDefault) {
        earUi_.pinnaMetrics = PinnaSlotMetrics{};
        earUi_.lastBuiltPinnaRoom = config_.params.roomProfile;
        if (publishParams) engine_.publishParams(config_.params);
        return;
    }
    if (pid == PinnaProfileId::CustomWav && !engine_.discreteConvolver().hasCustomWav()) {
        config_.params.pinnaProfileId = static_cast<int>(PinnaProfileId::ObrDefault);
        earUi_.pinnaMetrics = PinnaSlotMetrics{};
        if (publishParams) engine_.publishParams(config_.params);
        return;
    }
    PinnaSlotMetrics m{};
    if (engine_.discreteConvolverMut().buildAndPublishSlot(
            pid, config_.params.roomProfile,
            config_.params.pinnaDecayPct,
            config_.params.pinnaEarlyRefEnabled, &m)) {
        earUi_.pinnaMetrics = m;
        earUi_.lastBuiltPinnaRoom = config_.params.roomProfile;
    }
    if (publishParams) {
        engine_.publishParams(config_.params);
    }
}

void SpatialStageApp::applyPinnaSelection(PinnaProfileId id, bool rebuildSlot, bool saveToDisk) {
    if (id == PinnaProfileId::CustomWav && !engine_.discreteConvolver().hasCustomWav()) {
        setEarToast("请先导入本地 14ch 或 7ch HeSuVi/Impulcifer .wav 文件", kColAmber);
        return;
    }
    config_.params.pinnaProfileId = static_cast<int>(id);
    if (rebuildSlot) {
        rebuildActivePinnaSlot(false);
    }
    pushParamsAndSave(saveToDisk);
}

bool SpatialStageApp::openPinnaWavFileDialog() {
    const auto picked = shell_utils::showOpenFileDialog({
        hwnd_,
        L"导入 14ch / 7ch 离散耳模或房间 BRIR (.wav)",
        { { L"HeSuVi / Impulcifer WAV (*.wav)", L"*.wav" }, { L"所有文件 (*.*)", L"*.*" } }
    });
    if (!picked) return false;

    const std::wstring& wpath = *picked;
    std::wstring ext = std::filesystem::path(wpath).extension().wstring();
    for (auto& c : ext) if (c >= L'A' && c <= L'Z') c = static_cast<wchar_t>(c - L'A' + L'a');
    if (ext == L".sofa") {
        setEarToast("当前离线版暂不直接解析 HDF5 .sofa，请使用 HeSuVi / SOFA2WAV 导出 14ch .wav 后导入", kColAmber);
        return false;
    }

    const auto res = engine_.discreteConvolverMut().loadCustomWavFromPath(wpath);
    if (!res.ok) {
        setEarToast(res.errorMsg.empty() ? "WAV 导入失败：请确认是 14ch 或 7ch PCM/Float WAV" : res.errorMsg, kColRed);
        return false;
    }

    config_.pinnaCustomWavPath = wpath;
    config_.pinnaCustomWavName = res.displayName;
    config_.params.pinnaProfileId = static_cast<int>(PinnaProfileId::CustomWav);
    rebuildActivePinnaSlot(false);
    pushParamsAndSave(true);

    char msg[160];
    std::snprintf(msg, sizeof(msg), "已加载 %s（%dch · %.0f ms）",
                  res.displayName.c_str(), res.origChannels,
                  earUi_.pinnaMetrics.origDurationMs);
    setEarToast(msg, kColGreen);
    return true;
}

// =============================================================================
// "耳朵" SUB-PAGE: TOP INTERACTIVE L/R CURVE + SCORE BADGE, BOTTOM 2-COLUMN DUAL CORE
// Strictly fits 1020x670 (mainW=824, bodyH=463 -> availH=385 dp) with ZERO scrollbar!
// =============================================================================
void SpatialStageApp::renderEarCalibrationSubPage(float width, float height, float padX,
                                                  float contentW, float topY, bool narrowTopBar) {
    (void)width;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 winP0 = ImGui::GetWindowPos();

    // 1. Right-Aligned Top-Bar Action: [还原] (aligned to exact pixel with 均衡 [清空] & 耳机 [还原]!)
    {
        auto& p = config_.params;
        bool curveFlat = true;
        for (int i = 0; i < kHearingBands; ++i) {
            if (std::abs(p.personalLeftDb[i]) > 0.05f || std::abs(p.personalRightDb[i]) > 0.05f) {
                curveFlat = false;
                break;
            }
        }
        const bool earAtDefault = curveFlat &&
                                  std::abs(p.personalBalanceDb) <= 0.05f &&
                                  std::abs(p.personalHearingStrength - 1.00f) <= 0.005f &&
                                  !p.personalHearingAbBypass &&
                                  (p.pinnaProfileId == static_cast<int>(PinnaProfileId::ObrDefault)) &&
                                  std::abs(p.pinnaDecayPct - 1.0f) <= 0.005f &&
                                  !p.pinnaEarlyRefEnabled;

        ImGui::PushFont(fonts_.regular, narrowTopBar ? typo::kCaption : typo::kAction);
        const float bDefW = std::max(dp(narrowTopBar ? 58.0f : 72.0f),
                                     ImGui::CalcTextSize("还原").x + dp(narrowTopBar ? 20.0f : 26.0f));
        const float bH = dp(36.0f);
        ImGui::SetCursorPos(ImVec2(padX + contentW - bDefW, topY + dp(1.0f)));
        if (earAtDefault) ImGui::BeginDisabled();
        if (DolbyOutlineButton("还原##ear_reset_all", ImVec2(bDefW, bH), dpiScale_, !earAtDefault)) {
            for (int i = 0; i < kHearingBands; ++i) {
                p.personalLeftDb[i] = 0.0f;
                p.personalRightDb[i] = 0.0f;
            }
            p.personalBalanceDb = 0.0f;
            p.personalHearingStrength = 1.00f;
            p.personalHearingAbBypass = false;
            p.pinnaProfileId = static_cast<int>(PinnaProfileId::ObrDefault);
            p.pinnaDecayPct = 1.0f;
            p.pinnaEarlyRefEnabled = false;
            ++p.personalHearingEpoch;
            rebuildActivePinnaSlot(false);
            pushParamsAndSave(true);
            setEarToast("已还原默认参数", kColCyan);
        }
        if (earAtDefault) ImGui::EndDisabled();
        if (!earAtDefault && ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
            DolbyTooltip("还原默认设置", dpiScale_);
        }
        ImGui::PopFont();
    }

    const float bodyTopY = topY + dp(46.0f);
    const float availH = std::max(dp(320.0f), height - bodyTopY - dp(12.0f));
    const bool compact = (availH < dp(450.0f));

    const float gapY = compact ? dp(10.0f) : dp(12.0f);
    const bool hasCustomWavRow = engine_.discreteConvolver().hasCustomWav();
    const bool hasImpWarnRow = (config_.params.pinnaProfileId == static_cast<int>(PinnaProfileId::CustomWav)) &&
                               config_.params.hpCalEqEnabled;
    const float botDesired = (compact ? dp(192.0f) : dp(212.0f)) +
                             (hasCustomWavRow ? dp(28.0f) : 0.0f) +
                             (hasImpWarnRow ? dp(22.0f) : 0.0f);
    const float botH = std::min(availH * 0.54f, botDesired);
    const float topCardH = std::max(dp(136.0f), availH - botH - gapY);

    const bool isHt = (config_.params.outputTarget != OutputTarget::Headphones);
    if (earUi_.auditionPreviewOn) {
        if (isHt || earUi_.wizardOpen || uiSnap_.preferredPhysicalUnplugged) {
            earUi_.auditionPreviewOn = false;
            if (!earUi_.wizardOpen) engine_.hearingTestMut().stopImmediate();
        } else {
            engine_.hearingTestMut().keepAlive(HearingTestMode::AuditionPreview, 3, 1000.0f, -20.0f, 0.0f);
        }
    }
    EarUiState::EarScoreCacheKey scKey{};
    scKey.hasMeasurement = config_.hearingProfile.hasMeasurement;
    for (int i = 0; i < kHearingBands; ++i) {
        scKey.rawLBits[static_cast<size_t>(i)] = eq_ui::canonFloatBits(config_.hearingProfile.rawThreshLDbfs[static_cast<size_t>(i)]);
        scKey.rawRBits[static_cast<size_t>(i)] = eq_ui::canonFloatBits(config_.hearingProfile.rawThreshRDbfs[static_cast<size_t>(i)]);
    }
    if (!earUi_.scoreCacheValid || !(earUi_.scoreCacheKey == scKey)) {
        earUi_.cachedScore = computeHearingScore(
            config_.hearingProfile.rawThreshLDbfs.data(),
            config_.hearingProfile.rawThreshRDbfs.data(),
            config_.hearingProfile.hasMeasurement);
        earUi_.scoreCacheKey = scKey;
        earUi_.scoreCacheValid = true;
    }
    const HearingScoreResult& score = earUi_.cachedScore;

    // =========================================================================
    // TOP CARD: Left Interactive L/R Audiogram Drag + Right 3-Tier Score Card
    // =========================================================================
    const float scoreW = compact ? dp(196.0f) : dp(228.0f);
    const float topGapX = dp(12.0f);
    const float curveCardW = std::max(dp(360.0f), contentW - scoreW - topGapX);

    const ImVec2 tcP0(winP0.x + padX, winP0.y + bodyTopY);
    const ImVec2 tcP1(tcP0.x + curveCardW, tcP0.y + topCardH);
    dl->AddRectFilled(tcP0, tcP1, kColGlassBg, dp(12.0f));
    dl->AddRect(tcP0, tcP1, kColHairline, dp(12.0f), 0, 1.0f);

    // Enlarged Curve Header Row: optically aligned to single centerline hdrCy (0px plot overlap!)
    const float cardPad = compact ? dp(12.0f) : dp(16.0f);
    const float hdrCtrlH = compact ? dp(28.0f) : dp(30.0f);
    const float hdrCy = tcP0.y + (compact ? dp(21.0f) : dp(23.0f));

    ImGui::PushFont(fonts_.bold ? fonts_.bold : fonts_.regular, typo::kSectionHeader);
    const ImVec2 titleTs = ImGui::CalcTextSize("左右耳频响补偿曲线");
    dl->AddText(ImVec2(tcP0.x + cardPad, hdrCy - titleTs.y * 0.5f), kColTextPrimary, "左右耳频响补偿曲线");
    const float titleEndX = tcP0.x + cardPad + titleTs.x + dp(12.0f);
    ImGui::PopFont();

    ImGui::PushFont(fonts_.regular, typo::kBody);
    const ImVec2 lTs = ImGui::CalcTextSize("左耳");
    dl->AddCircleFilled(ImVec2(titleEndX + dp(4.5f), hdrCy), dp(4.0f), kColEarLeft, 12);
    dl->AddText(ImVec2(titleEndX + dp(12.0f), hdrCy - lTs.y * 0.5f), kColTextSecondary, "左耳");
    const float rLegX = titleEndX + dp(12.0f) + lTs.x + dp(10.0f);
    dl->AddCircleFilled(ImVec2(rLegX + dp(4.5f), hdrCy), dp(4.0f), kColEarRight, 12);
    dl->AddText(ImVec2(rLegX + dp(12.0f), hdrCy - lTs.y * 0.5f), kColTextSecondary, "右耳");
    ImGui::PopFont();

    // Right-aligned [左耳 | 右耳 | 同步] edit target pill + [归零] (enlarged kBody!)
    const float resetBtnW = dp(54.0f);
    const float earSegW = dp(156.0f);
    const float hdrCtrlLocalY = (hdrCy - winP0.y) - hdrCtrlH * 0.5f;

    ImGui::PushFont(fonts_.regular, typo::kBody);
    ImGui::SetCursorPos(ImVec2(padX + curveCardW - cardPad - resetBtnW - dp(6.0f) - earSegW, hdrCtrlLocalY));
    const char* earEditLabels[3] = { "左耳", "右耳", "同步" };
    DolbySegmented("##ear_edit_sel", earEditLabels, 3, &earUi_.editEar, earSegW, hdrCtrlH, dpiScale_);
    ImGui::SameLine(0, dp(6.0f));
    if (DolbyOutlineButton("归零##ear_zero", ImVec2(resetBtnW, hdrCtrlH), dpiScale_)) {
        for (int i = 0; i < kHearingBands; ++i) {
            config_.params.personalLeftDb[i] = 0.0f;
            config_.params.personalRightDb[i] = 0.0f;
        }
        config_.params.personalBalanceDb = 0.0f;
        ++config_.params.personalHearingEpoch;
        pushParamsAndSave(true);
    }
    ImGui::PopFont();

    // Interactive L/R Dual Curve Canvas (cleanly shifted below enlarged header!)
    const float plotX0 = tcP0.x + cardPad + dp(24.0f);
    const float plotY0 = tcP0.y + (compact ? dp(41.0f) : dp(45.0f));
    const float plotW = std::max(dp(200.0f), curveCardW - cardPad * 2.0f - dp(30.0f));
    const float plotH = std::max(dp(56.0f), topCardH - (compact ? dp(61.0f) : dp(69.0f)));

    dl->AddRectFilled(ImVec2(plotX0, plotY0), ImVec2(plotX0 + plotW, plotY0 + plotH),
                      IM_COL32(10, 14, 24, 155), dp(6.0f));

    // Horizontal dB grid (+6 / 0 / -6 dB)
    ImGui::PushFont(fonts_.mono ? fonts_.mono : fonts_.regular, typo::kAxisTick);
    const float dbLines[3] = { 6.0f, 0.0f, -6.0f };
    const char* dbTxt[3]   = { "+6", "0", "-6" };
    for (int i = 0; i < 3; ++i) {
        const float gy = earDbToY(dbLines[i], plotY0, plotH);
        dl->AddLine(ImVec2(plotX0, gy), ImVec2(plotX0 + plotW, gy),
                    i == 1 ? IM_COL32(255, 255, 255, 38) : IM_COL32(255, 255, 255, 16), 1.0f);
        const ImVec2 ts = ImGui::CalcTextSize(dbTxt[i]);
        dl->AddText(ImVec2(plotX0 - ts.x - dp(5.0f), gy - ts.y * 0.5f), kColTextMuted, dbTxt[i]);
    }
    // Vertical 6-band frequency grid + bottom ticks
    for (int b = 0; b < kHearingBands; ++b) {
        const float gx = earFreqToX(kHearingFreqsHz[b], plotX0, plotW);
        dl->AddLine(ImVec2(gx, plotY0), ImVec2(gx, plotY0 + plotH), IM_COL32(255, 255, 255, 16), 1.0f);
        const ImVec2 ts = ImGui::CalcTextSize(kFreqLabels[b]);
        dl->AddText(ImVec2(gx - ts.x * 0.5f, plotY0 + plotH + dp(2.0f)), kColTextMuted, kFreqLabels[b]);
    }
    ImGui::PopFont();

    const float effStrength = std::clamp(config_.params.personalHearingStrength, 0.0f, 1.0f);
    const float balDb = std::clamp(config_.params.personalBalanceDb, -6.0f, 6.0f);
    const float balL = -0.5f * balDb;
    const float balR = +0.5f * balDb;

    // 1. Handle direct 6-band node dragging FIRST (before sampling polylines -> ZERO 1-frame curve-vs-node lag!)
    ImGui::SetCursorScreenPos(ImVec2(plotX0, plotY0));
    ImGui::InvisibleButton("##ear_curve_canvas", ImVec2(plotW, plotH));
    const bool plotHovered = ImGui::IsItemHovered();
    const ImVec2 mp = ImGui::GetIO().MousePos;

    int hoveredBand = -1;
    int hoveredEar = (earUi_.editEar == 1) ? 1 : 0;
    float bestDist = dp(20.0f);
    if (plotHovered || earUi_.draggingBand >= 0) {
        for (int b = 0; b < kHearingBands; ++b) {
            const float nx = earFreqToX(kHearingFreqsHz[b], plotX0, plotW);
            const float nyL = earDbToY(std::clamp(config_.params.personalLeftDb[b] * effStrength, -6.0f, 6.0f) + balL, plotY0, plotH);
            const float nyR = earDbToY(std::clamp(config_.params.personalRightDb[b] * effStrength, -6.0f, 6.0f) + balR, plotY0, plotH);
            if (earUi_.editEar == 0 || earUi_.editEar == 2) {
                const float d = std::hypot(mp.x - nx, mp.y - nyL);
                if (d < bestDist) { bestDist = d; hoveredBand = b; hoveredEar = 0; }
            }
            if (earUi_.editEar == 1 || earUi_.editEar == 2) {
                const float d = std::hypot(mp.x - nx, mp.y - nyR);
                if (d < bestDist) { bestDist = d; hoveredBand = b; hoveredEar = 1; }
            }
        }
    }

    if (plotHovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
        if (hoveredBand >= 0) {
            earUi_.draggingBand = hoveredBand;
            earUi_.draggingEar = hoveredEar;
        } else {
            int nearest = 0;
            float minDx = 1e9f;
            for (int b = 0; b < kHearingBands; ++b) {
                const float dx = std::abs(mp.x - earFreqToX(kHearingFreqsHz[b], plotX0, plotW));
                if (dx < minDx) { minDx = dx; nearest = b; }
            }
            earUi_.draggingBand = nearest;
            earUi_.draggingEar = (earUi_.editEar == 1) ? 1 : 0;
        }
    }
    if (plotHovered && hoveredBand >= 0 &&
        (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left) || ImGui::IsMouseClicked(ImGuiMouseButton_Right))) {
        if (earUi_.editEar == 0 || earUi_.editEar == 2) config_.params.personalLeftDb[hoveredBand] = 0.0f;
        if (earUi_.editEar == 1 || earUi_.editEar == 2) config_.params.personalRightDb[hoveredBand] = 0.0f;
        ++config_.params.personalHearingEpoch;
        pushParamsAndSave(true);
        earUi_.draggingBand = -1;
    }

    if (earUi_.draggingBand >= 0) {
        if (ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
            const float dispDb = earYToDb(mp.y, plotY0, plotH);
            const float denom = std::max(0.20f, effStrength);
            if (earUi_.editEar == 2) {
                const float grabBal = (earUi_.draggingEar == 1) ? balR : balL;
                const float rawDb = std::clamp((dispDb - grabBal) / denom, -6.0f, 6.0f);
                config_.params.personalLeftDb[earUi_.draggingBand] = rawDb;
                config_.params.personalRightDb[earUi_.draggingBand] = rawDb;
            } else if (earUi_.draggingEar == 0) {
                config_.params.personalLeftDb[earUi_.draggingBand] = std::clamp((dispDb - balL) / denom, -6.0f, 6.0f);
            } else {
                config_.params.personalRightDb[earUi_.draggingBand] = std::clamp((dispDb - balR) / denom, -6.0f, 6.0f);
            }
            if (!config_.params.personalHearingEnabled) config_.params.personalHearingEnabled = true;
            ++config_.params.personalHearingEpoch;
            pushParamsAndSave(false);
        } else {
            earUi_.draggingBand = -1;
            pushParamsAndSave(true);
        }
    }

    // 2. Sample smooth analytical curves using POST-DRAG state with pure-dB value cache
    //    (0 transcendental evals/frame when idle; linear screen projection stays 100% resize/DPI exact!)
    const bool curveActive = config_.params.personalHearingEnabled && !config_.params.personalHearingAbBypass && !isHt;
    const float alphaMul = curveActive ? 1.0f : 0.42f;

    constexpr int kPts = EarUiState::kEarCurvePts;
    static const std::array<float, kPts> kEarCurveFreqs = []() {
        std::array<float, kPts> freqs{};
        const float logMin = std::log(180.0f);
        const float logMax = std::log(11000.0f);
        for (int i = 0; i < kPts; ++i) {
            const float u = static_cast<float>(i) / static_cast<float>(kPts - 1);
            freqs[static_cast<size_t>(i)] = std::exp(logMin + (logMax - logMin) * u);
        }
        return freqs;
    }();

    EarUiState::EarCurveCacheKey curveKey{};
    for (int i = 0; i < kHearingBands; ++i) {
        curveKey.leftBits[static_cast<size_t>(i)] = eq_ui::canonFloatBits(config_.params.personalLeftDb[i]);
        curveKey.rightBits[static_cast<size_t>(i)] = eq_ui::canonFloatBits(config_.params.personalRightDb[i]);
    }
    curveKey.strengthBits = eq_ui::canonFloatBits(effStrength);
    curveKey.balanceBits = eq_ui::canonFloatBits(balDb);
    if (!earUi_.curveCacheValid || !(earUi_.curveCacheKey == curveKey)) {
        for (int i = 0; i < kPts; ++i) {
            const float f = kEarCurveFreqs[static_cast<size_t>(i)];
            earUi_.curveDbL[static_cast<size_t>(i)] =
                PersonalHearingEq::evalCurveDb(config_.params.personalLeftDb, effStrength, f, 48000.0, balL);
            earUi_.curveDbR[static_cast<size_t>(i)] =
                PersonalHearingEq::evalCurveDb(config_.params.personalRightDb, effStrength, f, 48000.0, balR);
        }
        earUi_.curveCacheKey = curveKey;
        earUi_.curveCacheValid = true;
    }

    ImVec2 ptsL[kPts], ptsR[kPts];
    constexpr float kInvEarPts = 1.0f / static_cast<float>(kPts - 1);
    for (int i = 0; i < kPts; ++i) {
        const float u = static_cast<float>(i) * kInvEarPts;
        const float x = plotX0 + u * plotW;
        ptsL[i] = ImVec2(x, earDbToY(earUi_.curveDbL[static_cast<size_t>(i)], plotY0, plotH));
        ptsR[i] = ImVec2(x, earDbToY(earUi_.curveDbR[static_cast<size_t>(i)], plotY0, plotH));
    }

    auto scaleAlpha = [&](ImU32 col, float mul) noexcept -> ImU32 {
        const int a = std::clamp(static_cast<int>(((col >> 24) & 0xFF) * mul), 12, 255);
        return (col & 0x00FFFFFFu) | (static_cast<ImU32>(a) << 24);
    };

    dl->AddPolyline(ptsR, kPts, scaleAlpha(kColEarRight, alphaMul * (earUi_.editEar == 0 ? 0.68f : 1.0f)),
                    dp(2.0f), ImDrawFlags_None);
    dl->AddPolyline(ptsL, kPts, scaleAlpha(kColEarLeft, alphaMul * (earUi_.editEar == 1 ? 0.68f : 1.0f)),
                    dp(2.0f), ImDrawFlags_None);

    // 3. Render 6 L/R interactive node handles + direct zero-collision on-node value labels (NO hover tooltip!)
    auto fmtEarVal = [](char earCh, float v, char* buf, size_t sz) noexcept {
        float r = std::isfinite(v) ? (std::round(v * 10.0f) * 0.1f) : 0.0f;
        if (std::abs(r) < 0.05f) std::snprintf(buf, sz, "%c:0.0", earCh);
        else std::snprintf(buf, sz, "%c:%+.1f", earCh, r);
    };

    for (int b = 0; b < kHearingBands; ++b) {
        const float nx = earFreqToX(kHearingFreqsHz[b], plotX0, plotW);
        const float effL = std::clamp(config_.params.personalLeftDb[b] * effStrength, -6.0f, 6.0f) + balL;
        const float effR = std::clamp(config_.params.personalRightDb[b] * effStrength, -6.0f, 6.0f) + balR;
        const float nyL = earDbToY(effL, plotY0, plotH);
        const float nyR = earDbToY(effR, plotY0, plotH);
        const bool hlL = (earUi_.draggingBand == b && (earUi_.draggingEar == 0 || earUi_.editEar == 2)) ||
                         (hoveredBand == b && (hoveredEar == 0 || earUi_.editEar == 2));
        const bool hlR = (earUi_.draggingBand == b && (earUi_.draggingEar == 1 || earUi_.editEar == 2)) ||
                         (hoveredBand == b && (hoveredEar == 1 || earUi_.editEar == 2));

        auto drawNode = [&](float y, ImU32 col, bool activeEar, bool hl) {
            const float r = hl ? dp(5.8f) : (activeEar ? dp(4.5f) : dp(3.4f));
            if (hl) dl->AddCircleFilled(ImVec2(nx, y), r + dp(4.0f), scaleAlpha(col, 0.25f), 16);
            dl->AddCircleFilled(ImVec2(nx, y), r, IM_COL32(14, 18, 30, 240), 16);
            dl->AddCircle(ImVec2(nx, y), r, scaleAlpha(col, activeEar ? alphaMul : alphaMul * 0.60f), 16, dp(1.8f));
        };
        if (earUi_.editEar == 1) {
            drawNode(nyL, kColEarLeft, false, hlL);
            drawNode(nyR, kColEarRight, true, hlR);
        } else {
            drawNode(nyR, kColEarRight, earUi_.editEar == 2, hlR);
            drawNode(nyL, kColEarLeft, true, hlL);
        }
    }

    // Draw direct on-node value pills AFTER all nodes so text is never occluded by curves or handles!
    ImGui::PushFont(fonts_.mono ? fonts_.mono : fonts_.regular, typo::kNodeBadge);
    const float lblPadX = dp(4.0f);
    const float lblPadY = dp(1.0f);
    const float lineH = ImGui::GetTextLineHeight();
    const float singlePillH = lineH + lblPadY * 2.0f;
    const float plotMinY = plotY0 + dp(2.0f);
    const float plotMaxY = plotY0 + plotH - dp(2.0f);
    const float plotMinX = plotX0 + dp(2.0f);
    const float plotMaxX = plotX0 + plotW - dp(2.0f);

    auto drawSinglePill = [&](float nx, float ny, float nodeR, const char* txt, ImU32 col, bool hl, int preferSide) {
        // preferSide: 0 = auto (prefer above), -1 = force above if possible, +1 = force below if possible
        const ImVec2 ts = ImGui::CalcTextSize(txt);
        const float pw = ts.x + lblPadX * 2.0f;
        const float ph = singlePillH;
        const float px = std::clamp(nx - pw * 0.5f, plotMinX, std::max(plotMinX, plotMaxX - pw));
        const float aboveY = ny - nodeR - dp(3.0f) - ph;
        const float belowY = ny + nodeR + dp(3.0f);
        float py = aboveY;
        if (preferSide > 0) {
            py = (belowY + ph <= plotMaxY) ? belowY : aboveY;
        } else {
            py = (aboveY >= plotMinY) ? aboveY : belowY;
        }
        py = std::clamp(py, plotMinY, std::max(plotMinY, plotMaxY - ph));
        dl->AddRectFilled(ImVec2(px, py), ImVec2(px + pw, py + ph),
                          hl ? IM_COL32(14, 22, 38, 235) : IM_COL32(10, 14, 24, 206), dp(3.5f));
        if (hl) {
            dl->AddRect(ImVec2(px, py), ImVec2(px + pw, py + ph), scaleAlpha(col, 0.70f), dp(3.5f), 0, 1.0f);
        }
        dl->AddText(ImVec2(px + lblPadX, py + lblPadY), scaleAlpha(col, hl ? 1.0f : std::max(0.65f, alphaMul)), txt);
    };

    for (int b = 0; b < kHearingBands; ++b) {
        const float nx = earFreqToX(kHearingFreqsHz[b], plotX0, plotW);
        const float effL = std::clamp(config_.params.personalLeftDb[b] * effStrength, -6.0f, 6.0f) + balL;
        const float effR = std::clamp(config_.params.personalRightDb[b] * effStrength, -6.0f, 6.0f) + balR;
        const float nyL = earDbToY(effL, plotY0, plotH);
        const float nyR = earDbToY(effR, plotY0, plotH);
        const bool hlL = (earUi_.draggingBand == b && (earUi_.draggingEar == 0 || earUi_.editEar == 2)) ||
                         (hoveredBand == b && (hoveredEar == 0 || earUi_.editEar == 2));
        const bool hlR = (earUi_.draggingBand == b && (earUi_.draggingEar == 1 || earUi_.editEar == 2)) ||
                         (hoveredBand == b && (hoveredEar == 1 || earUi_.editEar == 2));

        char bufL[16], bufR[16];
        fmtEarVal('L', effL, bufL, sizeof(bufL));
        fmtEarVal('R', effR, bufR, sizeof(bufR));

        if (earUi_.editEar == 0) {
            drawSinglePill(nx, nyL, hlL ? dp(5.8f) : dp(4.5f), bufL, kColEarLeft, hlL, 0);
        } else if (earUi_.editEar == 1) {
            drawSinglePill(nx, nyR, hlR ? dp(5.8f) : dp(4.5f), bufR, kColEarRight, hlR, 0);
        } else {
            // Sync mode ("同步"): ALWAYS display BOTH L and R with strict zero-collision placement!
            const float sepY = std::abs(nyL - nyR);
            if (sepY >= singlePillH + dp(12.0f)) {
                // Well-separated vertically -> place upper ear label above its node, lower ear below its node
                const int sideL = (nyL <= nyR) ? -1 : +1;
                const int sideR = -sideL;
                drawSinglePill(nx, nyL, hlL ? dp(5.8f) : dp(4.5f), bufL, kColEarLeft, hlL, sideL);
                drawSinglePill(nx, nyR, hlR ? dp(5.8f) : dp(4.5f), bufR, kColEarRight, hlR, sideR);
            } else {
                // Close or coincident -> compact 2-line stacked micro-pill placed in max-clearance zone!
                const ImVec2 tsL = ImGui::CalcTextSize(bufL);
                const ImVec2 tsR = ImGui::CalcTextSize(bufR);
                const float pw = std::max(tsL.x, tsR.x) + lblPadX * 2.0f;
                const float ph = lineH * 2.0f + lblPadY * 2.0f;
                const float topNodeY = std::min(nyL, nyR);
                const float botNodeY = std::max(nyL, nyR);
                const float nodeR = (hlL || hlR) ? dp(5.8f) : dp(4.5f);
                const float clearAbove = (topNodeY - nodeR - dp(3.0f)) - plotMinY;
                const float clearBelow = plotMaxY - (botNodeY + nodeR + dp(3.0f));
                float py = (clearAbove >= ph || clearAbove >= clearBelow)
                               ? (topNodeY - nodeR - dp(3.0f) - ph)
                               : (botNodeY + nodeR + dp(3.0f));
                py = std::clamp(py, plotMinY, std::max(plotMinY, plotMaxY - ph));
                const float px = std::clamp(nx - pw * 0.5f, plotMinX, std::max(plotMinX, plotMaxX - pw));
                const bool anyHl = hlL || hlR;
                dl->AddRectFilled(ImVec2(px, py), ImVec2(px + pw, py + ph),
                                  anyHl ? IM_COL32(14, 22, 38, 238) : IM_COL32(10, 14, 24, 212), dp(4.0f));
                if (anyHl) {
                    dl->AddRect(ImVec2(px, py), ImVec2(px + pw, py + ph), IM_COL32(38, 216, 246, 150), dp(4.0f), 0, 1.0f);
                }
                const float txtA = anyHl ? 1.0f : std::max(0.65f, alphaMul);
                dl->AddText(ImVec2(px + (pw - tsL.x) * 0.5f, py + lblPadY), scaleAlpha(kColEarLeft, txtA), bufL);
                dl->AddText(ImVec2(px + (pw - tsR.x) * 0.5f, py + lblPadY + lineH), scaleAlpha(kColEarRight, txtA), bufR);
            }
        }
    }
    ImGui::PopFont();

    // ---- TOP-RIGHT CARD: 3-Tier Responsive 听觉评分 + 4 Orthogonal Sub-Metric Bars ----
    const ImVec2 scP0(tcP1.x + topGapX, tcP0.y);
    const ImVec2 scP1(scP0.x + scoreW, tcP1.y);
    dl->AddRectFilled(scP0, scP1, kColGlassBg, dp(12.0f));
    const ImU32 scBd = (score.validity == HearingScoreValidity::Valid)
                           ? IM_COL32(38, 216, 246, 92)
                           : kColHairline;
    dl->AddRect(scP0, scP1, scBd, dp(12.0f), 0, 1.0f);

    const float scCx = (scP0.x + scP1.x) * 0.5f;
    const float scPadX = compact ? dp(12.0f) : dp(16.0f);
    const float scInnerW = scoreW - scPadX * 2.0f;
    // 3 responsive tiers proven by UX pixel audit (0px overflow at 1020x670 + rich at 1320x840!)
    const int scoreTier = (topCardH >= dp(236.0f)) ? 1 : ((topCardH >= dp(162.0f)) ? 2 : 3);

    // Peer-level bold title "听觉评分" (exact same kSectionHeader Bold as "个人听力校准" & "左右耳频响补偿曲线"!)
    ImGui::PushFont(fonts_.bold ? fonts_.bold : fonts_.regular, typo::kSectionHeader);
    const char* scTitle = "听觉评分";
    const ImVec2 stTs = ImGui::CalcTextSize(scTitle);
    const float scTitleY = (scoreTier == 3) ? (scP0.y + dp(6.0f)) : (hdrCy - stTs.y * 0.5f);
    dl->AddText(ImVec2(scCx - stTs.x * 0.5f, scTitleY), kColTextPrimary, scTitle);
    ImGui::PopFont();

    auto subBarColor = [](int pct) noexcept -> ImU32 {
        if (pct >= 88) return kColCyanBright;
        if (pct >= 74) return kColGreen;
        return kColAmber;
    };

    const float scBodyTop = scTitleY + stTs.y + (scoreTier == 1 ? dp(10.0f) : dp(4.0f));
    const float scBodyBot = scP1.y - (scoreTier == 1 ? dp(12.0f) : dp(7.0f));
    const float scBodyH = std::max(dp(60.0f), scBodyBot - scBodyTop);

    if (score.validity == HearingScoreValidity::Valid) {
        const ImU32 scoreCol = (score.score >= 90) ? kColCyanBright
                             : (score.score >= 78) ? kColGreen : kColAmber;
        char numBuf[16];
        std::snprintf(numBuf, sizeof(numBuf), "%d", score.score);

        const float numFontSz = (scoreTier == 1) ? 38.0f : ((scoreTier == 2) ? 30.0f : 25.0f);
        const float pillH = (scoreTier == 1) ? dp(24.0f) : ((scoreTier == 2) ? dp(21.0f) : dp(19.0f));
        const float metricH = (scoreTier == 1) ? dp(116.0f) : ((scoreTier == 2) ? dp(48.0f) : dp(34.0f));
        const float totalBlkH = dp(numFontSz) + dp(scoreTier == 1 ? 8.0f : 4.0f) + pillH +
                                dp(scoreTier == 1 ? 14.0f : 7.0f) + metricH;
        float curY = scBodyTop + std::max(0.0f, (scBodyH - totalBlkH) * 0.45f);

        // Big score number + /100
        ImGui::PushFont(fonts_.mono ? fonts_.mono : fonts_.bold, numFontSz);
        const ImVec2 nTs = ImGui::CalcTextSize(numBuf);
        ImGui::PopFont();
        ImGui::PushFont(fonts_.regular, typo::kCaption);
        const ImVec2 uTs = ImGui::CalcTextSize("/100");
        ImGui::PopFont();
        const float pairW = nTs.x + dp(3.0f) + uTs.x;
        const float pairX0 = scCx - pairW * 0.5f;

        ImGui::PushFont(fonts_.mono ? fonts_.mono : fonts_.bold, numFontSz);
        dl->AddText(ImVec2(pairX0, curY), scoreCol, numBuf);
        ImGui::PopFont();
        ImGui::PushFont(fonts_.regular, typo::kCaption);
        dl->AddText(ImVec2(pairX0 + nTs.x + dp(3.0f), curY + nTs.y - uTs.y - dp(3.0f)), kColTextMuted, "/100");
        ImGui::PopFont();
        curY += nTs.y + dp(scoreTier == 1 ? 6.0f : 3.0f);

        // Rank pill (clamped & truncated safely so text NEVER overflows card!)
        ImGui::PushFont(fonts_.bold ? fonts_.bold : fonts_.regular, typo::kCaption);
        const float maxPillW = scoreW - dp(16.0f);
        const std::string rankSafe = TruncateUtf8ToWidth(score.rankTitle, maxPillW - dp(16.0f));
        const ImVec2 rTs = ImGui::CalcTextSize(rankSafe.c_str());
        const float pillW = std::min(maxPillW, rTs.x + dp(18.0f));
        dl->AddRectFilled(ImVec2(scCx - pillW * 0.5f, curY), ImVec2(scCx + pillW * 0.5f, curY + pillH),
                          (scoreCol & 0x00FFFFFFu) | (30u << 24), pillH * 0.5f);
        dl->AddRect(ImVec2(scCx - pillW * 0.5f, curY), ImVec2(scCx + pillW * 0.5f, curY + pillH),
                    (scoreCol & 0x00FFFFFFu) | (120u << 24), pillH * 0.5f, 0, 1.0f);
        dl->AddText(ImVec2(scCx - rTs.x * 0.5f, curY + (pillH - rTs.y) * 0.5f), scoreCol, rankSafe.c_str());
        ImGui::PopFont();
        curY += pillH + dp(scoreTier == 1 ? 12.0f : 6.0f);

        struct SubMetric { const char* full; const char* brief; int val; };
        const SubMetric metrics[4] = {
            { "双耳对称", "对称", score.symmetryPct },
            { "高频延伸", "高频", score.hfClarityPct },
            { "人声中频", "人声", score.vocalMidPct },
            { "全频均衡", "均衡", score.flatnessPct }
        };

        if (scoreTier == 1) {
            // Tier 1 (1320x840): Subtle divider + 4 stacked full-label rows with thin progress bars!
            dl->AddLine(ImVec2(scP0.x + scPadX, curY - dp(5.0f)),
                        ImVec2(scP1.x - scPadX, curY - dp(5.0f)), kColHairline, 1.0f);
            curY += dp(2.0f);
            const float rowStride = std::min(dp(30.0f), (scBodyBot - curY) / 4.0f);
            const float barH = dp(4.0f);
            for (int m = 0; m < 4; ++m) {
                const float ry = curY + m * rowStride;
                const ImU32 mc = subBarColor(metrics[m].val);
                ImGui::PushFont(fonts_.regular, typo::kAxisTick);
                dl->AddText(ImVec2(scP0.x + scPadX, ry), kColTextSecondary, metrics[m].full);
                ImGui::PopFont();

                char vb[20];
                std::snprintf(vb, sizeof(vb), "%d/100", metrics[m].val);
                ImGui::PushFont(fonts_.mono ? fonts_.mono : fonts_.regular, typo::kAxisTick);
                const ImVec2 vTs = ImGui::CalcTextSize(vb);
                dl->AddText(ImVec2(scP1.x - scPadX - vTs.x, ry), mc, vb);
                ImGui::PopFont();

                const float by = ry + dp(18.0f);
                const float frac = std::clamp(static_cast<float>(metrics[m].val) / 100.0f, 0.04f, 1.0f);
                dl->AddRectFilled(ImVec2(scP0.x + scPadX, by), ImVec2(scP1.x - scPadX, by + barH),
                                  IM_COL32(255, 255, 255, 18), barH * 0.5f);
                dl->AddRectFilled(ImVec2(scP0.x + scPadX, by), ImVec2(scP0.x + scPadX + scInnerW * frac, by + barH),
                                  mc, barH * 0.5f);
            }
        } else {
            // Tier 2 (1020x670 normal/WAV: 2x2 grid WITH 3.5dp bars) / Tier 3 (extreme banner: 2x2 text-only)
            const bool withBars = (scoreTier == 2);
            const float colGapS = dp(10.0f);
            const float cellW = (scInnerW - colGapS) * 0.5f;
            const float rowStep = withBars ? dp(24.0f) : dp(17.5f);
            const float barH = dp(3.0f);
            for (int m = 0; m < 4; ++m) {
                const int r = m / 2;
                const int c = m % 2;
                const float cx0 = scP0.x + scPadX + c * (cellW + colGapS);
                const float ry = curY + r * rowStep;
                const ImU32 mc = subBarColor(metrics[m].val);

                ImGui::PushFont(fonts_.regular, typo::kAxisTick);
                dl->AddText(ImVec2(cx0, ry), kColTextSecondary, metrics[m].brief);
                ImGui::PopFont();

                char vb[16];
                std::snprintf(vb, sizeof(vb), "%d", metrics[m].val);
                ImGui::PushFont(fonts_.mono ? fonts_.mono : fonts_.regular, typo::kAxisTick);
                const ImVec2 vTs = ImGui::CalcTextSize(vb);
                dl->AddText(ImVec2(cx0 + cellW - vTs.x, ry), mc, vb);
                ImGui::PopFont();

                if (withBars) {
                    const float by = ry + dp(16.5f);
                    const float frac = std::clamp(static_cast<float>(metrics[m].val) / 100.0f, 0.04f, 1.0f);
                    dl->AddRectFilled(ImVec2(cx0, by), ImVec2(cx0 + cellW, by + barH),
                                      IM_COL32(255, 255, 255, 18), barH * 0.5f);
                    dl->AddRectFilled(ImVec2(cx0, by), ImVec2(cx0 + cellW * frac, by + barH),
                                      mc, barH * 0.5f);
                }
            }
        }
    } else {
        // Unmeasured / Invalid clean centered empty state
        const float empH = (scoreTier == 1) ? dp(108.0f) : dp(82.0f);
        const float empY = scBodyTop + std::max(0.0f, (scBodyH - empH) * 0.45f);
        ImGui::PushFont(fonts_.mono ? fonts_.mono : fonts_.bold, compact ? 28.0f : 36.0f);
        const char* dash = "--";
        const ImVec2 dTs = ImGui::CalcTextSize(dash);
        dl->AddText(ImVec2(scCx - dTs.x * 0.5f, empY), kColTextMuted, dash);
        ImGui::PopFont();

        ImGui::PushFont(fonts_.regular, typo::kBody);
        const std::string rankSafe = TruncateUtf8ToWidth(score.rankTitle, scInnerW);
        const ImVec2 rTs = ImGui::CalcTextSize(rankSafe.c_str());
        const float rankY = empY + dTs.y + dp(8.0f);
        dl->AddText(ImVec2(scCx - rTs.x * 0.5f, rankY),
                    score.validity == HearingScoreValidity::Unmeasured ? kColTextSecondary : kColAmber,
                    rankSafe.c_str());
        ImGui::PopFont();

        ImGui::PushFont(fonts_.regular, typo::kCaption);
        const char* subHint = (score.validity == HearingScoreValidity::Unmeasured) ? "点击左下角开始测试" : "建议调整音量复测";
        const ImVec2 hTs = ImGui::CalcTextSize(subHint);
        dl->AddText(ImVec2(scCx - hTs.x * 0.5f, rankY + dp(24.0f)), kColTextMuted, subHint);
        ImGui::PopFont();
    }

    // Concise score card hover tooltip (only when calibrated!)
    if (score.validity == HearingScoreValidity::Valid) {
        ImGui::SetCursorScreenPos(scP0);
        ImGui::InvisibleButton("##ear_score_tip", ImVec2(scoreW, topCardH));
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
            std::string tip = score.comment;
            if (!score.vocalBiasHint.empty()) tip += "\n" + score.vocalBiasHint;
            tip += "\n仅供参考，非医疗建议";
            DolbyTooltip(tip.c_str(), dpiScale_, 300.0f);
        }
    }

    // =========================================================================
    // BOTTOM DUAL-CORE SPLIT: Left = 个人听力校准 | Right = 7.1 耳模 & BRIR Decay
    // =========================================================================
    const float colGap = dp(12.0f);
    const float leftW = std::floor((contentW - colGap) * 0.49f);
    const float rightW = contentW - colGap - leftW;
    const float botTopY = bodyTopY + topCardH + gapY;

    // ---- BOTTOM-LEFT CARD: 个人听觉校准 ----
    const ImVec2 blP0(winP0.x + padX, winP0.y + botTopY);
    const ImVec2 blP1(blP0.x + leftW, blP0.y + botH);
    dl->AddRectFilled(blP0, blP1, kColGlassBg, dp(12.0f));
    dl->AddRect(blP0, blP1, kColHairline, dp(12.0f), 0, 1.0f);

    ImGui::SetCursorPos(ImVec2(padX, botTopY));
    ImGui::BeginChild("##ear_left_card", ImVec2(leftW, botH), ImGuiChildFlags_None,
                      ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    {
        const float lp = compact ? dp(12.0f) : dp(16.0f);
        const float lw = leftW - lp * 2.0f;
        float cy = compact ? dp(10.0f) : dp(14.0f);

        // Row 1: Section title + [试听] Audition Preview + [A/B对比] (Master toggle lives in shared top bar!)
        ImGui::SetCursorPos(ImVec2(lp, cy + dp(2.0f)));
        ImGui::PushFont(fonts_.bold ? fonts_.bold : fonts_.regular, typo::kSectionHeader);
        ImGui::TextColored(ImVec4(0.96f, 0.97f, 1.0f, 1.0f), "个人听力校准");
        ImGui::PopFont();

        ImGui::PushFont(fonts_.regular, typo::kCaption);
        const float abW = dp(64.0f);
        const float audW = dp(56.0f);
        const float gapR = dp(6.0f);

        ImGui::SetCursorPos(ImVec2(leftW - lp - abW - audW - gapR, cy + dp(1.0f)));
        if (isHt) ImGui::BeginDisabled();
        if (DolbyOutlineButton(earUi_.auditionPreviewOn ? "停止##ear_aud" : "试听##ear_aud",
                               ImVec2(audW, dp(24.0f)), dpiScale_, earUi_.auditionPreviewOn)) {
            earUi_.auditionPreviewOn = !earUi_.auditionPreviewOn;
            if (earUi_.auditionPreviewOn) {
                engine_.hearingTestMut().keepAlive(HearingTestMode::AuditionPreview, 3, 1000.0f, -20.0f, 0.0f);
            } else {
                engine_.hearingTestMut().stopImmediate();
            }
        }
        if (isHt) ImGui::EndDisabled();

        ImGui::SetCursorPos(ImVec2(leftW - lp - abW, cy + dp(1.0f)));
        const bool abActive = config_.params.personalHearingAbBypass;
        if (DolbyOutlineButton(abActive ? "原声中##ear_ab" : "A/B对比##ear_ab", ImVec2(abW, dp(24.0f)), dpiScale_, abActive)) {
            config_.params.personalHearingAbBypass = !config_.params.personalHearingAbBypass;
            pushParamsAndSave(false);
        }
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
            DolbyTooltip("临时旁通对比原声", dpiScale_);
        }
        ImGui::PopFont();
        cy += dp(32.0f);

        // Row 2: Primary CTA button — Launch HP/Apple-style Automated Hearing Calibration Wizard!
        ImGui::SetCursorPos(ImVec2(lp, cy));
        ImGui::PushFont(fonts_.bold ? fonts_.bold : fonts_.regular, typo::kControl);
        if (isHt) ImGui::BeginDisabled();
        const char* ctaLabel = config_.hearingProfile.hasMeasurement
                                   ? "重新进行听音校准##ear_wiz"
                                   : "开始听音校准##ear_wiz";
        if (DolbyOutlineButton(ctaLabel, ImVec2(lw, compact ? dp(34.0f) : dp(38.0f)), dpiScale_, true)) {
            earUi_.auditionPreviewOn = false;
            earUi_.draftThreshL = config_.hearingProfile.rawThreshLDbfs;
            earUi_.draftThreshR = config_.hearingProfile.rawThreshRDbfs;
            earUi_.draftCenterBal = config_.hearingProfile.centerBalanceDb;
            earUi_.draftHasCenter = config_.hearingProfile.hasCenterAlign;
            if (!config_.hearingProfile.hasMeasurement) {
                earUi_.draftThreshL.fill(kHearingFloorDbfs);
                earUi_.draftThreshR.fill(kHearingFloorDbfs);
                earUi_.draftCenterBal.fill(0.0f);
                earUi_.draftHasCenter = false;
            }
            earUi_.wizardStep = 0;
            earUi_.wizardBandIdx = 0;
            earUi_.wizardMuted = false;
            earUi_.wizardEarInterlude = false;
            earUi_.wizardInterludeGuardSec = 0.0f;
            earUi_.wizardBandGuardSec = 0.0f;
            earUi_.wizardTotalFalseAlarms = 0;
            earUi_.testRefOffsetDb = 0.0f;
            earUi_.draftMeasuredL.fill(false);
            earUi_.draftMeasuredR.fill(false);
            earUi_.openWizardRequested = true;
        }
        if (isHt) {
            ImGui::EndDisabled();
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled | ImGuiHoveredFlags_DelayShort)) {
                DolbyTooltip("仅适用于耳机模式", dpiScale_);
            }
        }
        ImGui::PopFont();
        cy += (compact ? dp(40.0f) : dp(46.0f));

        // Row 3: Side-by-Side 2-Column Sliders — 补偿强度 (0..100%) | 左右平衡 (-6..+6 dB) (1:1 HP Sound Calibration!)
        const float slGap = dp(14.0f);
        const float halfW = std::floor((lw - slGap) * 0.5f);
        const float rx2 = lp + halfW + slGap;

        // Left: 补偿强度
        ImGui::SetCursorPos(ImVec2(lp, cy));
        ImGui::PushFont(fonts_.regular, compact ? typo::kBody : typo::kControl);
        ImGui::TextColored(ImVec4(0.84f, 0.88f, 0.95f, 1.0f), "补偿强度");
        ImGui::PopFont();

        char strVal[24];
        std::snprintf(strVal, sizeof(strVal), "%.0f%%", config_.params.personalHearingStrength * 100.0f);
        ImGui::PushFont(fonts_.mono ? fonts_.mono : fonts_.regular, typo::kCaption);
        const float svW = ImGui::CalcTextSize(strVal).x;
        ImGui::SetCursorPos(ImVec2(lp + halfW - svW, cy + dp(2.0f)));
        ImGui::TextColored(ImVec4(0.38f, 0.85f, 1.0f, 1.0f), "%s", strVal);
        ImGui::PopFont();

        // Right: 左右平衡
        ImGui::SetCursorPos(ImVec2(rx2, cy));
        ImGui::PushFont(fonts_.regular, compact ? typo::kBody : typo::kControl);
        ImGui::TextColored(ImVec4(0.84f, 0.88f, 0.95f, 1.0f), "左右平衡");
        ImGui::PopFont();

        char balVal[24];
        if (std::abs(config_.params.personalBalanceDb) < 0.05f) {
            std::snprintf(balVal, sizeof(balVal), "居中");
        } else if (config_.params.personalBalanceDb < 0.0f) {
            std::snprintf(balVal, sizeof(balVal), "左 %.1f", -config_.params.personalBalanceDb);
        } else {
            std::snprintf(balVal, sizeof(balVal), "右 %.1f", config_.params.personalBalanceDb);
        }
        ImGui::PushFont(fonts_.mono ? fonts_.mono : fonts_.regular, typo::kCaption);
        const float bvW = ImGui::CalcTextSize(balVal).x;
        ImGui::SetCursorPos(ImVec2(rx2 + halfW - bvW, cy + dp(2.0f)));
        ImGui::TextColored(std::abs(config_.params.personalBalanceDb) < 0.05f
                               ? ImVec4(0.60f, 0.68f, 0.80f, 0.95f)
                               : ImVec4(0.38f, 0.85f, 1.0f, 1.0f),
                           "%s", balVal);
        ImGui::PopFont();
        cy += dp(20.0f);

        ImGui::SetCursorPos(ImVec2(lp, cy));
        float pct = config_.params.personalHearingStrength * 100.0f;
        if (DolbyHSlider("##ear_str", halfW, &pct, 0.0f, 100.0f, 100.0f, dpiScale_)) {
            config_.params.personalHearingStrength = std::clamp(pct * 0.01f, 0.0f, 1.0f);
            ++config_.params.personalHearingEpoch;
            pushParamsAndSave(false);
        }
        if (ImGui::IsItemDeactivatedAfterEdit()) pushParamsAndSave(true);
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
            DolbyTooltip("双击重置为 100%", dpiScale_);
        }

        ImGui::SetCursorPos(ImVec2(rx2, cy));
        float balEdit = config_.params.personalBalanceDb;
        if (DolbyHSlider("##ear_bal", halfW, &balEdit, -6.0f, 6.0f, 0.0f, dpiScale_)) {
            config_.params.personalBalanceDb = std::clamp(std::round(balEdit * 10.0f) * 0.1f, -6.0f, 6.0f);
            if (!config_.params.personalHearingEnabled && std::abs(config_.params.personalBalanceDb) > 0.05f) {
                config_.params.personalHearingEnabled = true;
            }
            ++config_.params.personalHearingEpoch;
            pushParamsAndSave(false);
        }
        if (ImGui::IsItemDeactivatedAfterEdit()) pushParamsAndSave(true);
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
            DolbyTooltip("双击归零居中", dpiScale_);
        }
        cy += (compact ? dp(28.0f) : dp(34.0f));

        // Row 4: Headphone mismatch guard OR vocal centering hint OR non-medical disclaimer note
        const bool hpMismatch =
            config_.hearingProfile.hasMeasurement &&
            ((!config_.hearingProfile.boundHpKey.empty() && config_.hearingProfile.boundHpKey != config_.hpCalSelectedKey) ||
             (!config_.hearingProfile.boundPhysicalId.empty() && !uiSnap_.activePhysicalId.empty() &&
              config_.hearingProfile.boundPhysicalId != uiSnap_.activePhysicalId));

        ImGui::SetCursorPos(ImVec2(lp, cy));
        ImGui::PushFont(fonts_.regular, typo::kCaption);
        if (isHt) {
            DrawWrappedTextUtf8("当前为家庭影院模式，个人耳机听力补偿已自动旁通。",
                                lw, ImVec4(0.98f, 0.78f, 0.35f, 0.95f), dp(2.0f));
        } else if (hpMismatch) {
            DrawWrappedTextUtf8("检测到当前耳机与上次校准时不同，建议重测以免叠加偏差。",
                                lw, ImVec4(0.98f, 0.78f, 0.35f, 0.95f), dp(2.0f));
        } else if (!score.vocalBiasHint.empty()) {
            DrawWrappedTextUtf8(score.vocalBiasHint.c_str(),
                                lw, ImVec4(0.38f, 0.88f, 1.0f, 0.95f), dp(2.0f));
        } else {
            DrawWrappedTextUtf8("直接拖动上方曲线节点或运行 1 分钟测试。仅供参考，非医疗建议。",
                                lw, ImVec4(0.58f, 0.65f, 0.76f, 0.92f), dp(2.0f));
        }
        ImGui::PopFont();
    }
    ImGui::EndChild();

    // ---- BOTTOM-RIGHT CARD: 7.1 离散耳模 & BRIR Decay + Hot-Swap ----
    const ImVec2 brP0(blP1.x + colGap, blP0.y);
    const ImVec2 brP1(brP0.x + rightW, blP1.y);
    dl->AddRectFilled(brP0, brP1, kColGlassBg, dp(12.0f));
    dl->AddRect(brP0, brP1, kColHairline, dp(12.0f), 0, 1.0f);

    ImGui::SetCursorPos(ImVec2(padX + leftW + colGap, botTopY));
    ImGui::BeginChild("##ear_right_card", ImVec2(rightW, botH), ImGuiChildFlags_None,
                      ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    {
        const float rp = compact ? dp(12.0f) : dp(16.0f);
        const float rw = rightW - rp * 2.0f;
        float cy = compact ? dp(10.0f) : dp(14.0f);

        // Row 1: Title + [导入 .wav] button
        ImGui::SetCursorPos(ImVec2(rp, cy + dp(2.0f)));
        ImGui::PushFont(fonts_.bold ? fonts_.bold : fonts_.regular, typo::kSectionHeader);
        ImGui::TextColored(ImVec4(0.96f, 0.97f, 1.0f, 1.0f), "7.1 耳模与空间 BRIR");
        ImGui::PopFont();

        ImGui::PushFont(fonts_.regular, typo::kCaption);
        const float impW = dp(86.0f);
        ImGui::SetCursorPos(ImVec2(rightW - rp - impW, cy));
        if (DolbyOutlineButton("导入 .wav##pinna_imp", ImVec2(impW, dp(25.0f)), dpiScale_)) {
            openPinnaWavFileDialog();
        }
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
            DolbyTooltip("支持 14ch / 7ch HeSuVi WAV", dpiScale_);
        }
        ImGui::PopFont();
        cy += dp(31.0f);

        // Row 2: 2x2 Built-in Open-Source Pinna Selector Grid (+ optional compact Custom WAV row)
        const int curPinna = config_.params.pinnaProfileId;
        const float tileGap = dp(6.0f);
        const float tileW = std::floor((rw - tileGap) * 0.5f);
        const float tileH = compact ? dp(26.0f) : dp(30.0f);

        ImGui::PushFont(fonts_.regular, typo::kCaption);
        for (int i = 0; i < 4; ++i) {
            const auto pid = static_cast<PinnaProfileId>(i);
            const int row = i / 2;
            const int col = i % 2;
            ImGui::SetCursorPos(ImVec2(rp + col * (tileW + tileGap), cy + row * (tileH + dp(5.0f))));
            const bool sel = (curPinna == i);
            char btnId[64];
            std::snprintf(btnId, sizeof(btnId), "%s##pinna_%d", Discrete71Convolver::profileDisplayName(pid), i);
            if (DolbyOutlineButton(btnId, ImVec2(tileW, tileH), dpiScale_, sel)) {
                applyPinnaSelection(pid, true, true);
            }
        }
        cy += tileH * 2.0f + dp(10.0f);

        // Optional custom WAV pill row when loaded
        if (engine_.discreteConvolver().hasCustomWav()) {
            const bool customSel = (curPinna == static_cast<int>(PinnaProfileId::CustomWav));
            const float clrW = dp(34.0f);
            const float wavW = rw - clrW - dp(6.0f);
            const std::string wavLbl = "自定义：" + TruncateUtf8ToWidth(
                config_.pinnaCustomWavName.empty() ? "本地 BRIR.wav" : config_.pinnaCustomWavName,
                wavW - dp(58.0f));
            ImGui::SetCursorPos(ImVec2(rp, cy));
            if (DolbyOutlineButton((wavLbl + "##pinna_custom").c_str(), ImVec2(wavW, dp(24.0f)), dpiScale_, customSel)) {
                applyPinnaSelection(PinnaProfileId::CustomWav, true, true);
            }
            ImGui::SameLine(0, dp(6.0f));
            if (DolbyOutlineButton("清除##pinna_clr", ImVec2(clrW + dp(12.0f), dp(24.0f)), dpiScale_)) {
                engine_.discreteConvolverMut().clearCustomWav();
                config_.pinnaCustomWavPath.clear();
                config_.pinnaCustomWavName.clear();
                if (config_.params.pinnaProfileId == static_cast<int>(PinnaProfileId::CustomWav)) {
                    applyPinnaSelection(PinnaProfileId::ObrDefault, true, true);
                } else {
                    pushParamsAndSave(true);
                }
            }
            cy += dp(29.0f);
        }
        ImGui::PopFont();

        // Row 3: BRIR Decay Slider (20..100%, auto-loudness locked!)
        const bool discreteActive = (config_.params.pinnaProfileId != static_cast<int>(PinnaProfileId::ObrDefault));
        const bool decayEnabled = discreteActive && (!earUi_.pinnaMetrics.isDryHrir || config_.params.pinnaEarlyRefEnabled);

        ImGui::SetCursorPos(ImVec2(rp, cy));
        ImGui::PushFont(fonts_.regular, typo::kControl);
        ImGui::TextColored(decayEnabled ? ImVec4(0.84f, 0.88f, 0.95f, 1.0f) : ImVec4(0.48f, 0.54f, 0.65f, 0.9f),
                           "房间残响尾长");
        ImGui::PopFont();

        char decBuf[40];
        if (!discreteActive) {
            std::snprintf(decBuf, sizeof(decBuf), "OBR 原生");
        } else if (!decayEnabled) {
            std::snprintf(decBuf, sizeof(decBuf), "干声直通");
        } else {
            const float activeMs = (earUi_.pinnaMetrics.sampleRate > 0)
                                       ? (static_cast<float>(earUi_.pinnaMetrics.activeTapCount) * 1000.0f /
                                          static_cast<float>(earUi_.pinnaMetrics.sampleRate))
                                       : 0.0f;
            std::snprintf(decBuf, sizeof(decBuf), "%.0f%% (%.0fms)", config_.params.pinnaDecayPct * 100.0f, activeMs);
        }
        ImGui::PushFont(fonts_.mono ? fonts_.mono : fonts_.regular, typo::kCaption);
        const float dbW = ImGui::CalcTextSize(decBuf).x;
        ImGui::SetCursorPos(ImVec2(rightW - rp - dbW, cy + dp(2.0f)));
        ImGui::TextColored(decayEnabled ? ImVec4(0.38f, 0.85f, 1.0f, 1.0f) : ImVec4(0.48f, 0.54f, 0.65f, 0.9f),
                           "%s", decBuf);
        ImGui::PopFont();
        cy += dp(20.0f);

        ImGui::SetCursorPos(ImVec2(rp, cy));
        if (!decayEnabled) ImGui::BeginDisabled();
        float decayPct = config_.params.pinnaDecayPct * 100.0f;
        if (DolbyHSlider("##pinna_decay", rw, &decayPct, 20.0f, 100.0f, 65.0f, dpiScale_)) {
            config_.params.pinnaDecayPct = std::clamp(decayPct * 0.01f, 0.20f, 1.0f);
            rebuildActivePinnaSlot(false);
            pushParamsAndSave(false);
        }
        if (ImGui::IsItemDeactivatedAfterEdit()) pushParamsAndSave(true);
        if (!decayEnabled) {
            ImGui::EndDisabled();
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled | ImGuiHoveredFlags_DelayShort)) {
                DolbyTooltip(discreteActive ? "开启「早反射外化」后可调" : "切换离散耳模或导入 WAV 后可调", dpiScale_);
            }
        } else if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
            DolbyTooltip("裁剪空间残响（双击重置）", dpiScale_);
        }
        cy += (compact ? dp(26.0f) : dp(30.0f));

        // Row 4: Early Reflection Externalization toggle + In-Game Hot-Swap (Win+Alt+H) toggle
        ImGui::PushFont(fonts_.regular, typo::kCaption);
        const float miniTogW = CalcDolbyToggleWidth("开", "关", dpiScale_);

        // Left: 早反射外化
        ImGui::SetCursorPos(ImVec2(rp, cy + dp(3.0f)));
        ImGui::TextColored(ImVec4(0.76f, 0.82f, 0.92f, 1.0f), "早反射外化");
        const float erLblW = ImGui::CalcTextSize("早反射外化").x;
        ImGui::SetCursorPos(ImVec2(rp + erLblW + dp(6.0f), cy));
        if (DolbyToggle("##pinna_er", &config_.params.pinnaEarlyRefEnabled, "开", "关", dpiScale_)) {
            if (discreteActive) rebuildActivePinnaSlot(false);
            pushParamsAndSave(true);
        }
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
            DolbyTooltip("为干声耳模补充空间早反射", dpiScale_);
        }

        // Right: 热切热键
        const std::string hkShort = TrayAndHotkey::formatHotkeyLabel(config_.pinnaHotkeyModifiers, config_.pinnaHotkeyVk);
        const std::string hkLbl = "热切 " + hkShort;
        const float hkLblW = ImGui::CalcTextSize(hkLbl.c_str()).x;
        ImGui::SetCursorPos(ImVec2(rightW - rp - miniTogW - hkLblW - dp(6.0f), cy + dp(3.0f)));
        ImGui::TextColored(pinnaHotkeyConflict_ ? ImVec4(0.98f, 0.65f, 0.30f, 1.0f) : ImVec4(0.76f, 0.82f, 0.92f, 1.0f),
                           "%s", hkLbl.c_str());
        ImGui::SetCursorPos(ImVec2(rightW - rp - miniTogW, cy));
        if (DolbyToggle("##pinna_hk", &config_.pinnaHotkeyEnabled, "开", "关", dpiScale_)) {
            updatePinnaHotkeyRegistration();
            pushParamsAndSave(true);
        }
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
            DolbyTooltip(pinnaHotkeyConflict_ ? "快捷键与系统热键冲突" : "游戏中快捷键循环切换耳模", dpiScale_);
        }
        cy += dp(28.0f);

        // Conditional Impulcifer AutoEq conflict warning OR transient ear toast
        const bool impulciferConflict =
            (config_.params.pinnaProfileId == static_cast<int>(PinnaProfileId::CustomWav)) &&
            config_.params.hpCalEqEnabled;
        if (impulciferConflict && (cy + dp(20.0f) <= botH)) {
            const float pauseW = dp(86.0f);
            ImGui::SetCursorPos(ImVec2(rp, cy + dp(2.0f)));
            ImGui::TextColored(ImVec4(0.98f, 0.78f, 0.35f, 0.96f), "本地 BRIR 可能已含耳机校准");
            ImGui::SetCursorPos(ImVec2(rightW - rp - pauseW, cy));
            if (DolbyOutlineButton("暂停耳机优化##imp_off", ImVec2(pauseW, dp(22.0f)), dpiScale_)) {
                config_.params.hpCalEqEnabled = false;
                pushParamsAndSave(true);
            }
        } else if (earUi_.toastTimerSec > 0.0f && !earUi_.toastText.empty() && (cy + dp(18.0f) <= botH)) {
            const ImVec4 tc = ImGui::ColorConvertU32ToFloat4(earUi_.toastCol ? earUi_.toastCol : kColCyan);
            ImGui::SetCursorPos(ImVec2(rp, cy + dp(2.0f)));
            ImGui::TextColored(tc, "%s", TruncateUtf8ToWidth(earUi_.toastText, rw).c_str());
        }
        ImGui::PopFont();
    }
    ImGui::EndChild();
}

// =============================================================================
// APPLE / B&O-STYLE FRAMELESS ACOUSTIC HEARING TEST MODAL
// Strictly uses ISO 8253-1 Modified Hughson-Westlake Automated Staircase:
//  - Zero manual slider fallback, zero trial-count / dB / stimulus-state leaks!
//  - Custom frameless dark-glass container + circular acoustic listening pad
// =============================================================================
void SpatialStageApp::renderHearingTestWizardModal() {
    if (earUi_.openWizardRequested) {
        earUi_.openWizardRequested = false;
        earUi_.auditionPreviewOn = false;
        earUi_.wizardOpen = true;
        ImGui::OpenPopup("##hearing_cal_modal");
    }

    const ImVec2 vpSz = ImGui::GetMainViewport()->Size;
    ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    const float modalW = std::clamp(dp(548.0f), dp(460.0f), vpSz.x - dp(40.0f));
    const float modalH = std::clamp(dp(468.0f), dp(400.0f), vpSz.y - dp(40.0f));
    ImGui::SetNextWindowSize(ImVec2(modalW, modalH), ImGuiCond_Always);

    const bool isRightStep = (earUi_.wizardStep == 2);
    const ImU32 stageAccentU32 = isRightStep ? kColEarRight : kColEarLeft;
    const ImVec4 stageBorder = isRightStep ? ImVec4(0.98f, 0.58f, 0.24f, 0.42f)
                                           : ImVec4(0.15f, 0.85f, 0.96f, 0.40f);

    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_PopupRounding, dp(16.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, dp(16.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_PopupBorderSize, 1.25f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 1.25f);
    ImGui::PushStyleColor(ImGuiCol_PopupBg, ImVec4(0.055f, 0.075f, 0.122f, 0.99f));
    ImGui::PushStyleColor(ImGuiCol_Border, stageBorder);
    ImGui::PushStyleColor(ImGuiCol_ModalWindowDimBg, ImVec4(0.020f, 0.028f, 0.055f, 0.72f));

    bool openFlag = earUi_.wizardOpen;
    if (ImGui::BeginPopupModal("##hearing_cal_modal", &openFlag,
                               ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
                               ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse)) {
        if (!openFlag || config_.params.outputTarget != OutputTarget::Headphones || uiSnap_.preferredPhysicalUnplugged ||
            ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
            abortHearingTest();
            ImGui::CloseCurrentPopup();
            ImGui::EndPopup();
            ImGui::PopStyleColor(3);
            ImGui::PopStyleVar(5);
            return;
        }

        const ImVec2 winP0 = ImGui::GetWindowPos();
        ImDrawList* dl = ImGui::GetWindowDrawList();
        const float padX = dp(28.0f);
        const float innerW = modalW - padX * 2.0f;
        const float timeSec = static_cast<float>(ImGui::GetTime());
        const float dt = std::clamp(ImGui::GetIO().DeltaTime, 0.0f, 0.10f);

        if (earUi_.wizardInterludeGuardSec > 0.0f) {
            earUi_.wizardInterludeGuardSec = std::max(0.0f, earUi_.wizardInterludeGuardSec - dt);
        }
        if (earUi_.wizardBandGuardSec > 0.0f) {
            earUi_.wizardBandGuardSec = std::max(0.0f, earUi_.wizardBandGuardSec - dt);
        }

        // Subtle ambient top aura inside the frameless dark-glass modal
        const bool showRightAccent = (earUi_.wizardStep == 2) && !earUi_.wizardEarInterlude;
        const ImU32 auraTop = earUi_.wizardEarInterlude ? IM_COL32(52, 211, 153, 28)
                            : (showRightAccent ? IM_COL32(251, 146, 60, 26) : IM_COL32(38, 216, 246, 26));
        const ImU32 auraBot = IM_COL32(14, 19, 31, 0);
        dl->AddRectFilledMultiColor(winP0, ImVec2(winP0.x + modalW, winP0.y + dp(128.0f)),
                                    auraTop, auraTop, auraBot, auraBot);

        // Per-ear adjacent-band clinical anchor calculator (1k -> 2k -> 4k -> 8k -> 500 -> 250 Hz!)
        auto computeClinicalStartDb = [&](int step, int seqIdx) noexcept -> float {
            const int freqIdx = kHearingClinicalOrder[std::clamp(seqIdx, 0, kHearingBands - 1)];
            const auto& arr = (step == 1) ? earUi_.draftThreshL : earUi_.draftThreshR;
            const auto& meas = (step == 1) ? earUi_.draftMeasuredL : earUi_.draftMeasuredR;
            if (seqIdx == 0) {
                // 1 kHz familiarization (~45-50 dB HL = -30 dBFS peak = -33 dBFS RMS, clearly audible yet gentle!):
                // Right ear anchors safely to Left 1k + 20 dB (capped <= -25 dBFS for ear safety!).
                if (step == 2 && earUi_.draftMeasuredL[2]) {
                    return std::clamp(earUi_.draftThreshL[2] + 20.0f, -65.0f, -25.0f);
                }
                return std::clamp(-30.0f + earUi_.testRefOffsetDb, -75.0f, -20.0f);
            }
            // Adjacent parent along clinical branching tree: 2k<-1k, 4k<-2k, 8k<-4k, 500<-1k, 250<-500
            static constexpr int kParentBand[kHearingBands] = { 1, 2, 2, 2, 3, 4 };
            const int parentIdx = kParentBand[freqIdx];
            if (meas[parentIdx]) {
                return arr[parentIdx] + 20.0f + 0.5f * (kHearingIso226RefDb[freqIdx] - kHearingIso226RefDb[parentIdx]);
            }
            return -30.0f + earUi_.testRefOffsetDb + 0.5f * kHearingIso226RefDb[freqIdx];
        };

        auto startStaircaseForCurrentBand = [&]() {
            const int seqIdx = std::clamp(earUi_.wizardBandIdx, 0, kHearingBands - 1);
            const int freqIdx = kHearingClinicalOrder[seqIdx];
            const float startDb = computeClinicalStartDb(earUi_.wizardStep, seqIdx);
            earUi_.staircaseSeed = earUi_.staircaseSeed * 1664525u + 1013904223u;
            earUi_.staircase.startBand(freqIdx,
                                       earUi_.staircaseSeed ^ static_cast<uint32_t>(earUi_.wizardStep * 37 + freqIdx * 131),
                                       startDb);
            earUi_.wizardBandGuardSec = 0.35f; // Prevent accidental Space double-tap on band lock!
        };

        auto advanceBand = [&](bool saveStaircaseResult) {
            const int seqIdx = std::clamp(earUi_.wizardBandIdx, 0, kHearingBands - 1);
            const int freqIdx = kHearingClinicalOrder[seqIdx];
            earUi_.wizardTotalFalseAlarms += earUi_.staircase.falseAlarmCount();
            if (saveStaircaseResult) {
                if (earUi_.wizardStep == 1) {
                    earUi_.draftThreshL[freqIdx] = earUi_.staircase.lockedThresholdDbfs();
                    earUi_.draftMeasuredL[freqIdx] = true;
                } else if (earUi_.wizardStep == 2) {
                    earUi_.draftThreshR[freqIdx] = earUi_.staircase.lockedThresholdDbfs();
                    earUi_.draftMeasuredR[freqIdx] = true;
                }
            }
            if (earUi_.wizardBandIdx + 1 < kHearingBands) {
                ++earUi_.wizardBandIdx;
                startStaircaseForCurrentBand();
            } else if (earUi_.wizardStep == 1) {
                // Enter calm Ear Transition Interlude before Right ear (keep external audio muted!)
                earUi_.wizardEarInterlude = true;
                earUi_.wizardInterludeGuardSec = 0.65f;
                engine_.hearingTestMut().keepAlive(HearingTestMode::SilentHold, 3, 1000.0f, kHearingFloorDbfs, 0.0f);
            } else {
                earUi_.wizardStep = 3;
                earUi_.wizardBandIdx = 0;
            }
        };

        // Tick Modified Hughson-Westlake automated staircase BEFORE driving RT keepAlive!
        if ((earUi_.wizardStep == 1 || earUi_.wizardStep == 2) && !earUi_.wizardEarInterlude && !earUi_.wizardMuted) {
            const int seqIdx = std::clamp(earUi_.wizardBandIdx, 0, kHearingBands - 1);
            const int freqIdx = kHearingClinicalOrder[seqIdx];
            if (earUi_.staircase.phase() == StaircasePhase::Idle || earUi_.staircase.bandIndex() != freqIdx) {
                startStaircaseForCurrentBand();
            }
            if (earUi_.staircase.tick(dt) || earUi_.staircase.phase() == StaircasePhase::BandLocked) {
                advanceBand(true);
            }
        }

        // Refresh 240 ms RT watchdog lease EVERY rendered frame while modal is active!
        // Keep external program audio muted (SilentHold) throughout Pause, Ear Interlude,
        // and Step 4 Report so background music never jumpscares the user mid-calibration;
        // closing/applying/canceling calls abortHearingTest() for a smooth 20 ms restore.
        if (!earUi_.wizardMuted && !earUi_.wizardEarInterlude && earUi_.wizardStep <= 3) {
            if (earUi_.wizardStep == 0) {
                // True BS.1770-4 -19.0 LUFS (= Spotify Quiet/Low) + in-app slider [-18, +6] dB!
                engine_.hearingTestMut().keepAlive(HearingTestMode::ReferenceNoise, 3, 1000.0f,
                                                   -19.0f + earUi_.testRefOffsetDb, 0.0f);
            } else if (earUi_.wizardStep == 1 || earUi_.wizardStep == 2) {
                const int earMask = (earUi_.wizardStep == 1) ? 1 : 2;
                const int seqIdx = std::clamp(earUi_.wizardBandIdx, 0, kHearingBands - 1);
                const int freqIdx = kHearingClinicalOrder[seqIdx];
                if (earUi_.staircase.isStimulusSounding()) {
                    engine_.hearingTestMut().keepAlive(HearingTestMode::PulsedWarble, earMask,
                                                       kHearingFreqsHz[freqIdx], earUi_.staircase.currentLevelDbfs(), 0.0f);
                } else {
                    engine_.hearingTestMut().keepAlive(HearingTestMode::SilentHold, earMask,
                                                       kHearingFreqsHz[freqIdx], kHearingFloorDbfs, 0.0f);
                }
            } else if (earUi_.wizardStep == 3) {
                const int idx = std::clamp(earUi_.wizardBandIdx, 0, kCenterAlignBands - 1);
                const float centerLvl = std::clamp(-32.0f + earUi_.testRefOffsetDb, -56.0f, -20.0f);
                engine_.hearingTestMut().keepAlive(HearingTestMode::CenterNoise, 3,
                                                   kCenterAlignFreqsHz[idx], centerLvl, earUi_.draftCenterBal[idx]);
            }
        } else {
            engine_.hearingTestMut().keepAlive(HearingTestMode::SilentHold, 3, 1000.0f, kHearingFloorDbfs, 0.0f);
        }

        // ---- CUSTOM FRAMELESS HEADER (Icon + Title + Stage Badge + Clean Close [X]) ----
        const ImU32 hdrAccentU32 = earUi_.wizardEarInterlude ? kColGreen : stageAccentU32;
        const float hdrY = dp(20.0f);
        const float hdrCy = winP0.y + hdrY + dp(15.0f);
        DrawVectorIcon(dl, VectorIcon::Headphones, ImVec2(winP0.x + padX + dp(9.0f), hdrCy),
                       dp(9.0f), hdrAccentU32, dpiScale_);
        ImGui::PushFont(fonts_.bold ? fonts_.bold : fonts_.regular, typo::kCardTitle);
        const char* modalTitle = "听音校准";
        const ImVec2 mtTs = ImGui::CalcTextSize(modalTitle);
        dl->AddText(ImVec2(winP0.x + padX + dp(26.0f), hdrCy - mtTs.y * 0.5f), kColTextPrimary, modalTitle);
        ImGui::PopFont();

        const char* stageName = earUi_.wizardEarInterlude ? "准备右耳"
                              : (earUi_.wizardStep == 0) ? "基准音量"
                              : (earUi_.wizardStep == 1) ? "左耳测听"
                              : (earUi_.wizardStep == 2) ? "右耳测听"
                              : (earUi_.wizardStep == 3) ? "声像居中"
                                                         : "校准报告";
        ImGui::PushFont(fonts_.regular, typo::kCaption);
        const ImVec2 snTs = ImGui::CalcTextSize(stageName);
        const float pillX = winP0.x + padX + dp(26.0f) + mtTs.x + dp(12.0f);
        const float pillW = snTs.x + dp(16.0f);
        const float pillH = dp(22.0f);
        dl->AddRectFilled(ImVec2(pillX, hdrCy - pillH * 0.5f), ImVec2(pillX + pillW, hdrCy + pillH * 0.5f),
                          (hdrAccentU32 & 0x00FFFFFFu) | (30u << 24), pillH * 0.5f);
        dl->AddText(ImVec2(pillX + (pillW - snTs.x) * 0.5f, hdrCy - snTs.y * 0.5f), hdrAccentU32, stageName);
        ImGui::PopFont();

        const float closeSz = dp(30.0f);
        ImGui::SetCursorPos(ImVec2(modalW - padX - closeSz, hdrY));
        if (DolbyIconButton("##wiz_close_x", VectorIcon::CloseX, ImVec2(closeSz, closeSz), dpiScale_)) {
            abortHearingTest();
            ImGui::CloseCurrentPopup();
            ImGui::EndPopup();
            ImGui::PopStyleColor(3);
            ImGui::PopStyleVar(5);
            return;
        }

        // ---- SLEEK 4-SEGMENT PROGRESS TRACK ----
        const float progY = winP0.y + dp(62.0f);
        const float segGap = dp(6.0f);
        const float segW = (innerW - segGap * 3.0f) * 0.25f;
        const float segH = dp(4.0f);
        for (int s = 0; s < 4; ++s) {
            const float sx = winP0.x + padX + s * (segW + segGap);
            dl->AddRectFilled(ImVec2(sx, progY), ImVec2(sx + segW, progY + segH),
                              IM_COL32(255, 255, 255, 22), segH * 0.5f);
            float fillFrac = 0.0f;
            ImU32 fillCol = kColCyan;
            if (earUi_.wizardEarInterlude) {
                if (s <= 1) { fillFrac = 1.0f; fillCol = kColGreen; }
            } else if (earUi_.wizardStep > s) {
                fillFrac = 1.0f;
                fillCol = (earUi_.wizardStep == 4) ? kColCyanBright : kColGreen;
            } else if (earUi_.wizardStep == s) {
                if (s == 1 || s == 2) {
                    fillFrac = std::clamp((static_cast<float>(earUi_.wizardBandIdx) + 0.5f) / static_cast<float>(kHearingBands), 0.12f, 0.96f);
                    fillCol = (s == 2) ? kColEarRight : kColEarLeft;
                } else if (s == 3) {
                    fillFrac = std::clamp((static_cast<float>(earUi_.wizardBandIdx) + 0.5f) / static_cast<float>(kCenterAlignBands), 0.20f, 0.95f);
                    fillCol = kColCyan;
                } else {
                    fillFrac = 1.0f;
                    fillCol = kColCyan;
                }
            }
            if (fillFrac > 0.0f) {
                dl->AddRectFilled(ImVec2(sx, progY), ImVec2(sx + segW * fillFrac, progY + segH),
                                  fillCol, segH * 0.5f);
            }
        }

        const float bodyTopY = dp(82.0f);
        const float footerY = modalH - dp(60.0f);
        const float footerH = dp(38.0f);

        // =====================================================================
        // STEP 0: -19 LUFS Reference Chord + In-App Test Volume Slider (0px overflow!)
        // =====================================================================
        if (earUi_.wizardStep == 0) {
            const float cx = winP0.x + modalW * 0.5f;
            const float cy = winP0.y + bodyTopY + dp(56.0f);
            const float breath = earUi_.wizardMuted ? 0.0f : (0.5f + 0.5f * std::sin(timeSec * 2.4f));

            dl->AddCircle(ImVec2(cx, cy), dp(48.0f) + dp(6.0f) * breath,
                          IM_COL32(38, 216, 246, static_cast<int>(24 + 22 * (1.0f - breath))), 48, dp(1.2f));
            dl->AddCircle(ImVec2(cx, cy), dp(39.0f) + dp(3.0f) * breath,
                          IM_COL32(38, 216, 246, 54), 48, dp(1.3f));
            dl->AddCircleFilled(ImVec2(cx, cy), dp(32.0f), IM_COL32(18, 42, 64, 215), 48);
            dl->AddCircle(ImVec2(cx, cy), dp(32.0f), IM_COL32(38, 216, 246, 170), 48, dp(1.6f));
            DrawVectorIcon(dl, VectorIcon::Headphones, ImVec2(cx, cy), dp(14.0f),
                           earUi_.wizardMuted ? kColTextMuted : kColCyanBright, dpiScale_);

            ImGui::PushFont(fonts_.bold ? fonts_.bold : fonts_.regular, typo::kCardTitle);
            const char* h0 = "确认舒适的测听基准音量";
            const ImVec2 h0Ts = ImGui::CalcTextSize(h0);
            dl->AddText(ImVec2(cx - h0Ts.x * 0.5f, winP0.y + bodyTopY + dp(116.0f)), kColTextPrimary, h0);
            ImGui::PopFont();

            ImGui::PushFont(fonts_.regular, typo::kBody);
            const char* s0 = "当前播放轻柔参考和弦 · 若接近平时听歌音量直接开始即可";
            const ImVec2 s0Ts = ImGui::CalcTextSize(s0);
            dl->AddText(ImVec2(cx - s0Ts.x * 0.5f, winP0.y + bodyTopY + dp(146.0f)), kColTextSecondary, s0);
            ImGui::PopFont();

            // Clean glass slider card for in-app test volume (-18 .. +6 dB, 0 dB = -19 LUFS)
            const float cardY = winP0.y + bodyTopY + dp(178.0f);
            const float cardH = dp(88.0f);
            const float cPad = dp(16.0f);
            dl->AddRectFilled(ImVec2(winP0.x + padX, cardY), ImVec2(winP0.x + modalW - padX, cardY + cardH),
                              IM_COL32(10, 15, 26, 185), dp(12.0f));
            dl->AddRect(ImVec2(winP0.x + padX, cardY), ImVec2(winP0.x + modalW - padX, cardY + cardH),
                        kColHairline, dp(12.0f));

            ImGui::PushFont(fonts_.regular, typo::kBody);
            dl->AddText(ImVec2(winP0.x + padX + cPad, cardY + dp(10.0f)), kColTextPrimary, "测试基准音量");
            ImGui::PopFont();

            char refVal[36];
            if (std::abs(earUi_.testRefOffsetDb) < 0.25f) {
                std::snprintf(refVal, sizeof(refVal), "标准 (-19 LUFS)");
            } else {
                std::snprintf(refVal, sizeof(refVal), "%+.0f dB (%.0f LUFS)",
                              earUi_.testRefOffsetDb, -19.0f + earUi_.testRefOffsetDb);
            }
            ImGui::PushFont(fonts_.mono ? fonts_.mono : fonts_.regular, typo::kAxisTick);
            const ImVec2 rvTs = ImGui::CalcTextSize(refVal);
            dl->AddText(ImVec2(winP0.x + modalW - padX - cPad - rvTs.x, cardY + dp(11.0f)), kColCyanBright, refVal);
            ImGui::PopFont();

            const float slW = innerW - cPad * 2.0f;
            const float slLocalY = bodyTopY + dp(212.0f);
            // Subtle 0 dB center notch at (0 - (-18)) / 24 = 0.75 of track
            const float zeroNotchX = winP0.x + padX + cPad + slW * (18.0f / 24.0f);
            dl->AddLine(ImVec2(zeroNotchX, winP0.y + slLocalY + dp(5.0f)),
                        ImVec2(zeroNotchX, winP0.y + slLocalY + dp(21.0f)), IM_COL32(255, 255, 255, 52), dp(1.2f));
            ImGui::SetCursorPos(ImVec2(padX + cPad, slLocalY));
            if (DolbyHSlider("##wiz_ref_vol", slW, &earUi_.testRefOffsetDb, -18.0f, 6.0f, 0.0f, dpiScale_)) {
                earUi_.testRefOffsetDb = std::clamp(std::round(earUi_.testRefOffsetDb), -18.0f, 6.0f);
                earUi_.wizardMuted = false; // Instant audition feedback when dragging!
            }
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
                DolbyTooltip("双击恢复标准 (-19 LUFS)", dpiScale_);
            }

            ImGui::PushFont(fonts_.regular, typo::kAxisTick);
            const float tickY = cardY + dp(62.0f);
            dl->AddText(ImVec2(winP0.x + padX + cPad, tickY), kColTextMuted, "更轻 (-18 dB)");
            const char* midLbl = "标准";
            const ImVec2 mlTs = ImGui::CalcTextSize(midLbl);
            dl->AddText(ImVec2(zeroNotchX - mlTs.x * 0.5f, tickY), kColTextMuted, midLbl);
            const char* hiLbl = "更响 (+6 dB)";
            const ImVec2 hlTs = ImGui::CalcTextSize(hiLbl);
            dl->AddText(ImVec2(winP0.x + modalW - padX - cPad - hlTs.x, tickY), kColTextMuted, hiLbl);
            ImGui::PopFont();

            // Gentle 1-line extreme DAC/amp hint
            ImGui::PushFont(fonts_.regular, typo::kAxisTick);
            const char* dacHint = "若拉到头仍偏轻或偏响，再微调耳放或系统音量 · 测听中请保持音量不变";
            const ImVec2 dhTs = ImGui::CalcTextSize(dacHint);
            dl->AddText(ImVec2(cx - dhTs.x * 0.5f, cardY + cardH + dp(14.0f)), kColTextMuted, dacHint);
            ImGui::PopFont();

            // Clean footer: [取消] [暂停/恢复] ... [开始左耳测听]
            ImGui::SetCursorPos(ImVec2(padX, footerY));
            ImGui::PushFont(fonts_.regular, typo::kAction);
            if (DolbyOutlineButton("取消##wiz_c0", ImVec2(dp(84.0f), footerH), dpiScale_)) {
                abortHearingTest();
                ImGui::CloseCurrentPopup();
            }
            ImGui::SameLine(0, dp(10.0f));
            if (DolbyOutlineButton(earUi_.wizardMuted ? "恢复试听##wiz_mute" : "暂停试听##wiz_mute",
                                   ImVec2(dp(104.0f), footerH), dpiScale_, earUi_.wizardMuted)) {
                earUi_.wizardMuted = !earUi_.wizardMuted;
            }
            const float goW = dp(164.0f);
            ImGui::SameLine(0, std::max(dp(10.0f), innerW - dp(84.0f) - dp(10.0f) - dp(104.0f) - goW));
            if (DolbyOutlineButton("开始左耳测听##wiz_n0", ImVec2(goW, footerH), dpiScale_, true)) {
                earUi_.wizardStep = 1;
                earUi_.wizardBandIdx = 0;
                earUi_.wizardMuted = false;
                earUi_.wizardEarInterlude = false;
                earUi_.wizardTotalFalseAlarms = 0;
                earUi_.draftMeasuredL.fill(false);
                earUi_.draftMeasuredR.fill(false);
                startStaircaseForCurrentBand();
            }
            ImGui::PopFont();
        }
        // =====================================================================
        // EAR TRANSITION INTERLUDE (Calm 0.65s-guarded rest between Left & Right)
        // =====================================================================
        else if (earUi_.wizardEarInterlude) {
            const float cx = winP0.x + modalW * 0.5f;
            const float cy = winP0.y + bodyTopY + dp(108.0f);

            dl->AddCircleFilled(ImVec2(cx, cy), dp(46.0f), IM_COL32(20, 74, 62, 195), 48);
            dl->AddCircle(ImVec2(cx, cy), dp(46.0f), kColGreen, 48, dp(2.0f));
            DrawVectorIcon(dl, VectorIcon::Check, ImVec2(cx, cy), dp(18.0f), kColGreen, dpiScale_);

            ImGui::PushFont(fonts_.bold ? fonts_.bold : fonts_.regular, typo::kPageTitleCompact);
            const char* itH = "左耳测听已完成";
            const ImVec2 ihTs = ImGui::CalcTextSize(itH);
            dl->AddText(ImVec2(cx - ihTs.x * 0.5f, cy + dp(68.0f)), kColTextPrimary, itH);
            ImGui::PopFont();

            ImGui::PushFont(fonts_.regular, typo::kBody);
            const char* itS = "放松片刻，接下来将用相同方式测试右耳（按空格或点击开始）";
            const ImVec2 isTs = ImGui::CalcTextSize(itS);
            dl->AddText(ImVec2(cx - isTs.x * 0.5f, cy + dp(108.0f)), kColTextSecondary, itS);
            ImGui::PopFont();

            const bool guardReady = (earUi_.wizardInterludeGuardSec <= 0.0f);
            auto enterRightEar = [&]() {
                earUi_.wizardEarInterlude = false;
                earUi_.wizardStep = 2;
                earUi_.wizardBandIdx = 0;
                earUi_.wizardMuted = false;
                startStaircaseForCurrentBand();
            };
            if (guardReady && (ImGui::IsKeyPressed(ImGuiKey_Space, false) || ImGui::IsKeyPressed(ImGuiKey_Enter, false))) {
                enterRightEar();
            }

            ImGui::SetCursorPos(ImVec2(padX, footerY));
            ImGui::PushFont(fonts_.regular, typo::kAction);
            if (DolbyOutlineButton("重测左耳末点##wiz_back_l", ImVec2(dp(136.0f), footerH), dpiScale_)) {
                earUi_.wizardEarInterlude = false;
                earUi_.wizardStep = 1;
                earUi_.wizardBandIdx = kHearingBands - 1;
                startStaircaseForCurrentBand();
            }
            const float rGoW = dp(168.0f);
            ImGui::SameLine(0, innerW - dp(136.0f) - rGoW);
            if (!guardReady) ImGui::BeginDisabled();
            if (DolbyOutlineButton("开始右耳测听##wiz_go_r", ImVec2(rGoW, footerH), dpiScale_, true)) {
                enterRightEar();
            }
            if (!guardReady) ImGui::EndDisabled();
            ImGui::PopFont();
        }
        // =====================================================================
        // STEP 1 & 2: Left / Right Ear — Clinical Order (1k->2k->4k->8k->500->250)
        // Clean circular tactile listening pad (ZERO round count / dB / cue leaks!)
        // =====================================================================
        else if (earUi_.wizardStep == 1 || earUi_.wizardStep == 2) {
            const bool isLeft = (earUi_.wizardStep == 1);
            const int seqIdx = std::clamp(earUi_.wizardBandIdx, 0, kHearingBands - 1);
            const int freqIdx = kHearingClinicalOrder[seqIdx];
            const ImU32 earCol = isLeft ? kColEarLeft : kColEarRight;

            // Top sub-bar: Left [Frequency + "· X / 6"] | Right [6 Clean Progress Dots]
            const float infoY = winP0.y + bodyTopY + dp(4.0f);
            ImGui::PushFont(fonts_.bold ? fonts_.bold : fonts_.regular, typo::kCardTitle);
            const char* fLbl = kFreqFullLabels[freqIdx];
            const ImVec2 fTs = ImGui::CalcTextSize(fLbl);
            dl->AddText(ImVec2(winP0.x + padX, infoY), earCol, fLbl);
            ImGui::PopFont();

            char seqTag[24];
            std::snprintf(seqTag, sizeof(seqTag), "·  %d / %d", seqIdx + 1, kHearingBands);
            ImGui::PushFont(fonts_.regular, typo::kCaption);
            const ImVec2 sqTs = ImGui::CalcTextSize(seqTag);
            dl->AddText(ImVec2(winP0.x + padX + fTs.x + dp(10.0f), infoY + (fTs.y - sqTs.y) * 0.55f),
                        kColTextMuted, seqTag);
            ImGui::PopFont();

            const float dotGap = dp(14.0f);
            const float dotsStartX = winP0.x + modalW - padX - (kHearingBands - 1) * dotGap - dp(5.0f);
            const float dotCy = infoY + fTs.y * 0.5f;
            for (int b = 0; b < kHearingBands; ++b) {
                const float dx = dotsStartX + b * dotGap;
                if (b < seqIdx) {
                    dl->AddCircleFilled(ImVec2(dx, dotCy), dp(4.2f), kColGreen, 16);
                } else if (b == seqIdx) {
                    dl->AddCircleFilled(ImVec2(dx, dotCy), dp(8.5f), (earCol & 0x00FFFFFFu) | (46u << 24), 18);
                    dl->AddCircleFilled(ImVec2(dx, dotCy), dp(4.8f), earCol, 18);
                } else {
                    dl->AddCircle(ImVec2(dx, dotCy), dp(3.8f), IM_COL32(255, 255, 255, 48), 16, dp(1.2f));
                }
            }

            // Centerpiece: Large Circular Tactile Acoustic Listening Pad
            // Ambient breathing is strictly continuous sine (NEVER synced to tone playback!)
            const float padR = dp(82.0f);
            const float padDia = padR * 2.0f;
            const float padCx = winP0.x + modalW * 0.5f;
            const float padCy = winP0.y + bodyTopY + dp(148.0f);

            ImGui::SetCursorScreenPos(ImVec2(padCx - padR, padCy - padR));
            const bool rawClick = ImGui::InvisibleButton("##wiz_heard_circle", ImVec2(padDia, padDia));
            const ImVec2 mp = ImGui::GetIO().MousePos;
            const bool insideCircle = (std::hypot(mp.x - padCx, mp.y - padCy) <= padR + dp(6.0f));
            const bool padHov = ImGui::IsItemHovered() && insideCircle;
            const bool padAct = ImGui::IsItemActive() && insideCircle;

            const bool inputReady = !earUi_.wizardMuted && (earUi_.wizardBandGuardSec <= 0.0f);
            const bool spaceHit = inputReady && ImGui::IsKeyPressed(ImGuiKey_Space, false);
            if (((rawClick && insideCircle) || spaceHit) && inputReady) {
                earUi_.staircase.onUserHeard();
                if (earUi_.staircase.phase() == StaircasePhase::BandLocked) {
                    advanceBand(true);
                }
            }

            const float hitRem = earUi_.staircase.hitFlashSec();
            const float faRem = earUi_.staircase.falseAlarmFlashSec();
            const bool hitFlash = (hitRem > 0.0f);
            const bool faFlash = (faRem > 0.0f);

            if (!earUi_.wizardMuted) {
                const float breath = 0.5f + 0.5f * std::sin(timeSec * 2.0f);
                dl->AddCircle(ImVec2(padCx, padCy), padR + dp(16.0f) + dp(5.0f) * breath,
                              (earCol & 0x00FFFFFFu) | (static_cast<ImU32>(18 + 14 * (1.0f - breath)) << 24), 64, dp(1.1f));
                dl->AddCircle(ImVec2(padCx, padCy), padR + dp(7.0f),
                              (earCol & 0x00FFFFFFu) | (46u << 24), 64, dp(1.2f));
            }
            if (hitFlash) {
                const float prog = 1.0f - std::clamp(hitRem / 0.35f, 0.0f, 1.0f);
                const float ripR = padR + dp(6.0f) + dp(26.0f) * prog;
                const int ripA = static_cast<int>(180.0f * (1.0f - prog));
                dl->AddCircle(ImVec2(padCx, padCy), ripR,
                              (kColGreen & 0x00FFFFFFu) | (static_cast<ImU32>(ripA) << 24), 64, dp(2.2f));
            }

            const ImU32 discFill = earUi_.wizardMuted
                                       ? IM_COL32(20, 26, 40, 195)
                                       : (hitFlash ? IM_COL32(20, 74, 62, 230)
                                                   : (faFlash ? IM_COL32(66, 46, 22, 215)
                                                              : (padAct ? (isLeft ? IM_COL32(22, 86, 114, 235) : IM_COL32(102, 56, 26, 235))
                                                                        : (padHov ? (isLeft ? IM_COL32(20, 62, 86, 230) : IM_COL32(82, 46, 24, 230))
                                                                                  : (isLeft ? IM_COL32(15, 38, 58, 225) : IM_COL32(52, 32, 22, 225))))));
            const ImU32 discEdge = earUi_.wizardMuted
                                       ? kColHairlineMid
                                       : (hitFlash ? kColGreen : (faFlash ? kColAmber : earCol));
            dl->AddCircleFilled(ImVec2(padCx, padCy), padR, discFill, 64);
            dl->AddCircle(ImVec2(padCx, padCy), padR - dp(6.0f),
                          IM_COL32(255, 255, 255, earUi_.wizardMuted ? 10 : 20), 64, dp(1.0f));
            dl->AddCircle(ImVec2(padCx, padCy), padR, discEdge, 64, dp(padHov || hitFlash ? 2.4f : 1.8f));

            const char* mainTxt = earUi_.wizardMuted ? "已暂停" : "听到了";
            const char* subTxt  = earUi_.wizardMuted ? "点击下方继续" : "点击或按空格";
            ImGui::PushFont(fonts_.bold ? fonts_.bold : fonts_.regular, typo::kPageTitleCompact);
            const ImVec2 mTs = ImGui::CalcTextSize(mainTxt);
            dl->AddText(ImVec2(padCx - mTs.x * 0.5f, padCy - mTs.y * 0.68f),
                        earUi_.wizardMuted ? kColTextMuted : kColTextPrimary, mainTxt);
            ImGui::PopFont();

            ImGui::PushFont(fonts_.regular, typo::kCaption);
            const ImVec2 sTs = ImGui::CalcTextSize(subTxt);
            dl->AddText(ImVec2(padCx - sTs.x * 0.5f, padCy + dp(18.0f)),
                        earUi_.wizardMuted ? kColTextMuted : kColTextSecondary, subTxt);
            ImGui::PopFont();

            // Single calm whisper line below the circle (STRICTLY zero round/dB/stimulus info!)
            const char* whisper = earUi_.wizardMuted
                                      ? "测听已暂停"
                                      : (faFlash
                                             ? (earUi_.staircase.falseAlarmCount() >= 3
                                                    ? "提示音很轻，请放松耐心等待「滴-滴-滴」再按"
                                                    : "未发声，请听到轻微「滴-滴-滴」后再按")
                                             : (isLeft ? "专注聆听左耳，隐约听到「滴-滴-滴」即刻按下"
                                                       : "专注聆听右耳，隐约听到「滴-滴-滴」即刻按下"));
            const ImU32 whisperCol = earUi_.wizardMuted ? kColTextMuted
                                   : (faFlash ? kColAmber : kColTextSecondary);
            ImGui::PushFont(fonts_.regular, typo::kBody);
            const ImVec2 wTs = ImGui::CalcTextSize(whisper);
            dl->AddText(ImVec2(padCx - wTs.x * 0.5f, padCy + padR + dp(30.0f)), whisperCol, whisper);
            ImGui::PopFont();

            // Clean minimal footer bar
            ImGui::SetCursorPos(ImVec2(padX, footerY));
            ImGui::PushFont(fonts_.regular, typo::kAction);
            if (DolbyOutlineButton("返回##wiz_prev", ImVec2(dp(84.0f), footerH), dpiScale_)) {
                if (earUi_.wizardBandIdx > 0) {
                    --earUi_.wizardBandIdx;
                    startStaircaseForCurrentBand();
                } else if (earUi_.wizardStep == 2) {
                    // Return cleanly to the Ear Transition Interlude (keep external audio muted!)
                    earUi_.wizardEarInterlude = true;
                    earUi_.wizardInterludeGuardSec = 0.25f;
                    engine_.hearingTestMut().keepAlive(HearingTestMode::SilentHold, 3, 1000.0f, kHearingFloorDbfs, 0.0f);
                } else {
                    earUi_.wizardStep = 0;
                }
            }
            ImGui::SameLine(0, dp(10.0f));
            if (DolbyOutlineButton(earUi_.wizardMuted ? "继续##wiz_pause" : "暂停##wiz_pause",
                                   ImVec2(dp(84.0f), footerH), dpiScale_, earUi_.wizardMuted)) {
                earUi_.wizardMuted = !earUi_.wizardMuted;
                if (!earUi_.wizardMuted) startStaircaseForCurrentBand();
            }
            const float skipW = dp(112.0f);
            ImGui::SameLine(0, std::max(dp(10.0f), innerW - dp(84.0f) - dp(10.0f) - dp(84.0f) - skipW));
            if (DolbyOutlineButton("跳过频点##wiz_skip_b", ImVec2(skipW, footerH), dpiScale_)) {
                // Smart skip: if skipped before staircase converged, fill ISO 226 neutral anchored to this ear's 1 kHz!
                float skipVal = earUi_.staircase.currentLevelDbfs();
                if (earUi_.staircase.trialCount() < 2) {
                    const float ear1k = isLeft
                                            ? (earUi_.draftMeasuredL[2] ? earUi_.draftThreshL[2] : (-65.0f + earUi_.testRefOffsetDb))
                                            : (earUi_.draftMeasuredR[2] ? earUi_.draftThreshR[2] : (-65.0f + earUi_.testRefOffsetDb));
                    skipVal = std::clamp(ear1k + kHearingIso226RefDb[freqIdx],
                                         kHearingFloorDbfs, kHearingCeilingDbfs[freqIdx]);
                }
                if (isLeft) earUi_.draftThreshL[freqIdx] = skipVal;
                else        earUi_.draftThreshR[freqIdx] = skipVal;
                advanceBand(false);
            }
            ImGui::PopFont();
        }
        // =====================================================================
        // STEP 3: Optional Center-Imaging Alignment (Visual L --- ● --- R Gauge)
        // =====================================================================
        else if (earUi_.wizardStep == 3) {
            const int idx = std::clamp(earUi_.wizardBandIdx, 0, kCenterAlignBands - 1);
            float& bal = earUi_.draftCenterBal[idx];
            const float cx = winP0.x + modalW * 0.5f;

            // 3 sleek frequency pills
            ImGui::SetCursorPos(ImVec2(padX, bodyTopY + dp(8.0f)));
            ImGui::PushFont(fonts_.regular, typo::kCaption);
            const char* cLbls[3] = { "500 Hz · 人声", "2 kHz · 辅音", "6 kHz · 空间" };
            int cIdx = idx;
            if (DolbySegmented("##wiz_center_seg", cLbls, 3, &cIdx, innerW, dp(32.0f), dpiScale_)) {
                earUi_.wizardBandIdx = cIdx;
            }
            ImGui::PopFont();

            // Visual head-center stereo imaging gauge card
            const float gaugeY = winP0.y + bodyTopY + dp(62.0f);
            const float gaugeH = dp(84.0f);
            dl->AddRectFilled(ImVec2(winP0.x + padX, gaugeY), ImVec2(winP0.x + modalW - padX, gaugeY + gaugeH),
                              IM_COL32(10, 15, 26, 185), dp(12.0f));
            dl->AddRect(ImVec2(winP0.x + padX, gaugeY), ImVec2(winP0.x + modalW - padX, gaugeY + gaugeH),
                        kColHairline, dp(12.0f));

            const float trackX0 = winP0.x + padX + dp(46.0f);
            const float trackX1 = winP0.x + modalW - padX - dp(46.0f);
            const float trackY = gaugeY + gaugeH * 0.5f;
            dl->AddLine(ImVec2(trackX0, trackY), ImVec2(trackX1, trackY), IM_COL32(255, 255, 255, 36), dp(2.0f));
            dl->AddLine(ImVec2(cx, trackY - dp(12.0f)), ImVec2(cx, trackY + dp(12.0f)), IM_COL32(255, 255, 255, 65), dp(1.2f));

            const float normPos = std::clamp((bal + 6.0f) / 12.0f, 0.0f, 1.0f);
            const float orbX = trackX0 + normPos * (trackX1 - trackX0);
            dl->AddCircleFilled(ImVec2(orbX, trackY), dp(15.0f), IM_COL32(38, 216, 246, 38), 24);
            dl->AddCircleFilled(ImVec2(orbX, trackY), dp(7.5f), kColCyanBright, 24);

            ImGui::PushFont(fonts_.bold ? fonts_.bold : fonts_.regular, typo::kControl);
            dl->AddText(ImVec2(winP0.x + padX + dp(20.0f), trackY - dp(9.0f)), kColEarLeft, "L");
            dl->AddText(ImVec2(winP0.x + modalW - padX - dp(30.0f), trackY - dp(9.0f)), kColEarRight, "R");
            ImGui::PopFont();

            // Clean slider + guidance
            ImGui::PushFont(fonts_.regular, typo::kBody);
            const char* cHint = "微调滑块，使声音恰好稳稳停在眉心正中央（可选）";
            const ImVec2 chTs = ImGui::CalcTextSize(cHint);
            dl->AddText(ImVec2(cx - chTs.x * 0.5f, gaugeY + gaugeH + dp(20.0f)), kColTextSecondary, cHint);
            ImGui::PopFont();

            ImGui::SetCursorPos(ImVec2(padX, bodyTopY + dp(196.0f)));
            DolbyHSlider("##wiz_bal", innerW, &bal, -6.0f, 6.0f, 0.0f, dpiScale_);

            char bRead[32];
            if (std::abs(bal) < 0.05f) std::snprintf(bRead, sizeof(bRead), "正中 0.0 dB");
            else std::snprintf(bRead, sizeof(bRead), "%s %.1f dB", bal < 0.0f ? "偏左" : "偏右", std::abs(bal));
            ImGui::PushFont(fonts_.mono ? fonts_.mono : fonts_.regular, typo::kCaption);
            const ImVec2 brTs = ImGui::CalcTextSize(bRead);
            dl->AddText(ImVec2(cx - brTs.x * 0.5f, winP0.y + bodyTopY + dp(232.0f)), kColCyanBright, bRead);
            ImGui::PopFont();

            ImGui::SetCursorPos(ImVec2(padX, footerY));
            ImGui::PushFont(fonts_.regular, typo::kAction);
            if (DolbyOutlineButton("跳过看报告##wiz_skip", ImVec2(dp(124.0f), footerH), dpiScale_)) {
                earUi_.draftHasCenter = false;
                earUi_.wizardStep = 4;
                engine_.hearingTestMut().keepAlive(HearingTestMode::SilentHold, 3, 1000.0f, kHearingFloorDbfs, 0.0f);
            }
            const float cnW = dp(156.0f);
            ImGui::SameLine(0, innerW - dp(124.0f) - cnW);
            const char* cNext = (idx + 1 < kCenterAlignBands) ? "下一频段##wiz_cn" : "生成专属报告##wiz_cn";
            if (DolbyOutlineButton(cNext, ImVec2(cnW, footerH), dpiScale_, true)) {
                earUi_.draftHasCenter = true;
                if (idx + 1 < kCenterAlignBands) ++earUi_.wizardBandIdx;
                else {
                    earUi_.wizardStep = 4;
                    engine_.hearingTestMut().keepAlive(HearingTestMode::SilentHold, 3, 1000.0f, kHearingFloorDbfs, 0.0f);
                }
            }
            ImGui::PopFont();
        }
        // =====================================================================
        // STEP 4: Hero Circular Score Gauge Report + Apply
        // =====================================================================
        else {
            const HearingScoreResult res = computeHearingScore(
                earUi_.draftThreshL.data(), earUi_.draftThreshR.data(), true);
            const float cx = winP0.x + modalW * 0.5f;
            const float gaugeCy = winP0.y + bodyTopY + dp(62.0f);
            const float gaugeR = dp(50.0f);

            const bool isValid = (res.validity == HearingScoreValidity::Valid);
            const ImU32 ringCol = !isValid ? kColAmber
                                : (res.score >= 90 ? kColCyanBright : (res.score >= 78 ? kColGreen : kColAmber));

            // Glowing circular score arc
            dl->AddCircle(ImVec2(cx, gaugeCy), gaugeR, IM_COL32(255, 255, 255, 20), 64, dp(5.5f));
            if (isValid) {
                const float frac = std::clamp(static_cast<float>(res.score) / 100.0f, 0.05f, 1.0f);
                const float a0 = -3.14159265f * 0.5f;
                const float a1 = a0 + frac * 6.28318530f;
                dl->PathArcTo(ImVec2(cx, gaugeCy), gaugeR, a0, a1, 56);
                dl->PathStroke(ringCol, ImDrawFlags_None, dp(5.5f));
            }
            dl->AddCircleFilled(ImVec2(cx, gaugeCy), gaugeR - dp(5.5f), IM_COL32(12, 18, 32, 220), 56);

            if (isValid) {
                char numBuf[16];
                std::snprintf(numBuf, sizeof(numBuf), "%d", res.score);
                ImGui::PushFont(fonts_.mono ? fonts_.mono : fonts_.bold, 34.0f);
                const ImVec2 nTs = ImGui::CalcTextSize(numBuf);
                dl->AddText(ImVec2(cx - nTs.x * 0.5f, gaugeCy - nTs.y * 0.64f), ringCol, numBuf);
                ImGui::PopFont();
                ImGui::PushFont(fonts_.regular, typo::kCaption);
                const ImVec2 uTs = ImGui::CalcTextSize("/ 100");
                dl->AddText(ImVec2(cx - uTs.x * 0.5f, gaugeCy + dp(14.0f)), kColTextMuted, "/ 100");
                ImGui::PopFont();
            } else {
                ImGui::PushFont(fonts_.bold ? fonts_.bold : fonts_.regular, typo::kCardTitle);
                const ImVec2 uTs = ImGui::CalcTextSize("--");
                dl->AddText(ImVec2(cx - uTs.x * 0.5f, gaugeCy - uTs.y * 0.5f), kColAmber, "--");
                ImGui::PopFont();
            }

            // Rank pill directly below ring
            ImGui::PushFont(fonts_.bold ? fonts_.bold : fonts_.regular, typo::kBody);
            const ImVec2 rTs = ImGui::CalcTextSize(res.rankTitle);
            const float rPillW = rTs.x + dp(24.0f);
            const float rPillH = dp(24.0f);
            const float rPillY = gaugeCy + gaugeR + dp(12.0f);
            dl->AddRectFilled(ImVec2(cx - rPillW * 0.5f, rPillY), ImVec2(cx + rPillW * 0.5f, rPillY + rPillH),
                              (ringCol & 0x00FFFFFFu) | (32u << 24), rPillH * 0.5f);
            dl->AddRect(ImVec2(cx - rPillW * 0.5f, rPillY), ImVec2(cx + rPillW * 0.5f, rPillY + rPillH),
                        (ringCol & 0x00FFFFFFu) | (130u << 24), rPillH * 0.5f);
            dl->AddText(ImVec2(cx - rTs.x * 0.5f, rPillY + (rPillH - rTs.y) * 0.5f), ringCol, res.rankTitle);
            ImGui::PopFont();

            // 2x2 sleek 4-metric chip grid when valid
            float nextY = rPillY + rPillH + dp(12.0f);
            if (isValid) {
                char ms[4][36];
                std::snprintf(ms[0], sizeof(ms[0]), "双耳对称  %d/100", res.symmetryPct);
                std::snprintf(ms[1], sizeof(ms[1]), "高频延伸  %d/100", res.hfClarityPct);
                std::snprintf(ms[2], sizeof(ms[2]), "人声中频  %d/100", res.vocalMidPct);
                std::snprintf(ms[3], sizeof(ms[3]), "全频均衡  %d/100", res.flatnessPct);
                const float statW = dp(176.0f);
                const float statH = dp(28.0f);
                const float statGapX = dp(12.0f);
                const float statGapY = dp(8.0f);
                ImGui::PushFont(fonts_.regular, typo::kCaption);
                for (int k = 0; k < 4; ++k) {
                    const int r = k / 2;
                    const int c = k % 2;
                    const float sx = cx + (c == 0 ? (-statW - statGapX * 0.5f) : (statGapX * 0.5f));
                    const float sy = nextY + r * (statH + statGapY);
                    dl->AddRectFilled(ImVec2(sx, sy), ImVec2(sx + statW, sy + statH),
                                      IM_COL32(255, 255, 255, 10), dp(7.0f));
                    dl->AddRect(ImVec2(sx, sy), ImVec2(sx + statW, sy + statH), kColHairline, dp(7.0f));
                    const ImVec2 ts = ImGui::CalcTextSize(ms[k]);
                    dl->AddText(ImVec2(sx + (statW - ts.x) * 0.5f, sy + (statH - ts.y) * 0.5f),
                                kColTextPrimary, ms[k]);
                }
                ImGui::PopFont();
                nextY += statH * 2.0f + statGapY + dp(10.0f);
            }

            // Concise commentary (+ gentle false-alarm reliability note if needed)
            ImGui::PushFont(fonts_.regular, typo::kBody);
            std::string bodyMsg = !res.vocalBiasHint.empty()
                                      ? (std::string(res.comment) + " " + res.vocalBiasHint)
                                      : std::string(res.comment);
            if (isValid && earUi_.wizardTotalFalseAlarms >= 8) {
                bodyMsg += "（静默期误触稍多，若想更精准可在安静环境复测）";
            }
            const float msgW = ImGui::CalcTextSize(bodyMsg.c_str()).x;
            if (msgW <= innerW) {
                dl->AddText(ImVec2(cx - msgW * 0.5f, nextY), IM_COL32(214, 227, 245, 255), bodyMsg.c_str());
            } else {
                ImGui::SetCursorScreenPos(ImVec2(winP0.x + padX, nextY));
                DrawWrappedTextUtf8(bodyMsg.c_str(), innerW, ImVec4(0.84f, 0.89f, 0.96f, 1.0f), 2.0f);
            }
            ImGui::PopFont();

            ImGui::PushFont(fonts_.regular, typo::kAxisTick);
            const char* discShort = "结果仅用于个人耳机听感微调，不构成医疗诊断建议。";
            const ImVec2 dTs = ImGui::CalcTextSize(discShort);
            dl->AddText(ImVec2(cx - dTs.x * 0.5f, winP0.y + footerY - dp(24.0f)), kColTextMuted, discShort);
            ImGui::PopFont();

            ImGui::SetCursorPos(ImVec2(padX, footerY));
            ImGui::PushFont(fonts_.regular, typo::kAction);
            if (DolbyOutlineButton("重新测试##wiz_retry", ImVec2(dp(112.0f), footerH), dpiScale_)) {
                earUi_.wizardStep = 0;
                earUi_.wizardBandIdx = 0;
                earUi_.wizardMuted = false;
                earUi_.wizardEarInterlude = false;
                earUi_.wizardTotalFalseAlarms = 0;
                earUi_.draftMeasuredL.fill(false);
                earUi_.draftMeasuredR.fill(false);
            }
            const float appW = dp(172.0f);
            ImGui::SameLine(0, innerW - dp(112.0f) - appW);
            if (!isValid) ImGui::BeginDisabled();
            if (DolbyOutlineButton("应用专属曲线##wiz_apply", ImVec2(appW, footerH), dpiScale_, true)) {
                config_.hearingProfile.hasMeasurement = true;
                config_.hearingProfile.rawThreshLDbfs = earUi_.draftThreshL;
                config_.hearingProfile.rawThreshRDbfs = earUi_.draftThreshR;
                config_.hearingProfile.hasCenterAlign = earUi_.draftHasCenter;
                config_.hearingProfile.centerBalanceDb = earUi_.draftCenterBal;
                config_.hearingProfile.boundHpKey = config_.hpCalSelectedKey;
                config_.hearingProfile.boundHpName = config_.hpCalSelectedName;
                config_.hearingProfile.boundHpWasEnabled = config_.params.hpCalEqEnabled;
                config_.hearingProfile.boundPhysicalId = uiSnap_.activePhysicalId;
                recomputePersonalHearingFromProfile(true, true);
                abortHearingTest();
                setEarToast("已保存你的专属左右耳补偿曲线", kColGreen);
                ImGui::CloseCurrentPopup();
            }
            if (!isValid) ImGui::EndDisabled();
            ImGui::PopFont();
        }

        ImGui::EndPopup();
    } else if (earUi_.wizardOpen) {
        abortHearingTest();
    }
    ImGui::PopStyleColor(3);
    ImGui::PopStyleVar(5);
}

}  // namespace spatial
