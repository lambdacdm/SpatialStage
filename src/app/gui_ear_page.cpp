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

static const char* kFreqLabels[kHearingBands] = { "250", "500", "1k", "2k", "4k", "8k" };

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

void SpatialStageApp::rebuildActivePinnaSlot(bool publishParams, RoomProfile* overrideRoom) {
    const RoomProfile targetRoom = overrideRoom ? *overrideRoom : config_.params.roomProfile;
    const auto pid = static_cast<PinnaProfileId>(
        std::clamp(config_.params.pinnaProfileId, 0, static_cast<int>(PinnaProfileId::Count) - 1));
    if (pid == PinnaProfileId::ObrDefault) {
        earUi_.pinnaMetrics = PinnaSlotMetrics{};
        earUi_.custom3OAMetrics = CustomSofa3OAMetrics{};
        earUi_.lastBuiltPinnaRoom = targetRoom;
        if (publishParams) engine_.publishParams(config_.params);
        return;
    }
    if (pid == PinnaProfileId::CustomWav && !engine_.discreteConvolver().hasCustomWav()) {
        config_.params.pinnaProfileId = static_cast<int>(PinnaProfileId::ObrDefault);
        earUi_.pinnaMetrics = PinnaSlotMetrics{};
        earUi_.custom3OAMetrics = CustomSofa3OAMetrics{};
        if (publishParams) engine_.publishParams(config_.params);
        return;
    }
    PinnaSlotMetrics m{};
    if (engine_.discreteConvolverMut().buildAndPublishSlot(
            pid, targetRoom,
            config_.params.pinnaDecayPct,
            config_.params.pinnaEarlyRefEnabled, &m)) {
        earUi_.pinnaMetrics = m;
        earUi_.lastBuiltPinnaRoom = targetRoom;
    }
    if (pid == PinnaProfileId::CustomWav && engine_.customSofa3OA().supports3OA()) {
        CustomSofa3OAMetrics c3m{};
        if (engine_.customSofa3OAMut().buildAndPublishSlot(
                targetRoom,
                config_.params.pinnaDecayPct,
                config_.params.pinnaEarlyRefEnabled, &c3m)) {
            earUi_.custom3OAMetrics = c3m;
        }
    }
    if (publishParams) {
        engine_.publishParams(config_.params);
    }
}

void SpatialStageApp::applyPinnaSelection(PinnaProfileId id, bool rebuildSlot, bool saveToDisk) {
    if (id == PinnaProfileId::CustomWav && !engine_.discreteConvolver().hasCustomWav()) {
        setEarToast("请先导入本地 14ch/7ch WAV 或标准 HRIR .sofa 耳模文件", kColAmber);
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
        L"导入耳模或空间 BRIR (.wav / .sofa)",
        {
            { L"耳模 / BRIR (*.wav;*.sofa)", L"*.wav;*.sofa" },
            { L"SOFA 空间耳模 (*.sofa)", L"*.sofa" },
            { L"HeSuVi / Impulcifer WAV (*.wav)", L"*.wav" },
            { L"所有文件 (*.*)", L"*.*" }
        }
    });
    if (!picked) return false;

    const std::wstring& wpath = *picked;
    const auto res = engine_.loadCustomPinnaFromPath(wpath);
    if (!res.ok) {
        setEarToast(res.errorMsg.empty() ? "耳模导入失败：请确认是 14ch/7ch WAV 或标准 HRIR .sofa" : res.errorMsg, kColRed);
        return false;
    }

    config_.pinnaCustomWavPath = wpath;
    config_.pinnaCustomWavName = res.displayName;
    earUi_.customSupports3OA = res.supports3OA;
    config_.params.pinnaProfileId = static_cast<int>(PinnaProfileId::CustomWav);
    rebuildActivePinnaSlot(false);
    pushParamsAndSave(true);

    char msg[192];
    if (res.isSofaFile) {
        const double rawMs = (res.origSampleRate > 0)
            ? (static_cast<double>(res.origFrames) * 1000.0 / static_cast<double>(res.origSampleRate))
            : static_cast<double>(earUi_.pinnaMetrics.origDurationMs);
        const char* kind = res.supports3OA ? "3D 全景声 SOFA" : (res.isDryHrir ? "离散 7.1 SOFA" : "房间 BRIR SOFA");
        if (rawMs < 10.0) {
            std::snprintf(msg, sizeof(msg), "已加载 %s（%s · %d Hz · %.1f ms）",
                          res.displayName.c_str(), kind, res.origSampleRate, rawMs);
        } else {
            std::snprintf(msg, sizeof(msg), "已加载 %s（%s · %d Hz · %.0f ms）",
                          res.displayName.c_str(), kind, res.origSampleRate, rawMs);
        }
    } else {
        std::snprintf(msg, sizeof(msg), "已加载 %s（%dch WAV · %.0f ms）",
                      res.displayName.c_str(), res.origChannels,
                      earUi_.pinnaMetrics.origDurationMs);
    }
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

    // Red Team UI-F2 verified height budget:
    //   1020x670 (availH=393): botH=221, topCardH=162 (>=162 preserves Score Card Tier 2 with all 4 bars!)
    //   1320x840 (availH=563): botH=256 (+44 dp taller for 2-tier ear-model card), topCardH=295 (Tier 1!)
    const float gapY = compact ? dp(10.0f) : dp(12.0f);
    const float botDesired = compact ? dp(221.0f) : dp(256.0f);
    const float maxBotH = std::max(dp(160.0f), availH - dp(136.0f) - gapY);
    const float botH = std::min(maxBotH, botDesired);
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
        const float lp = compact ? dp(13.0f) : dp(16.0f);
        const float lw = leftW - lp * 2.0f;
        float cy = compact ? dp(10.0f) : dp(13.0f);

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
        cy += compact ? dp(28.0f) : dp(31.0f);

        // Row 2: Primary CTA button — aligned horizontally with right card's Default Spatial Engine button!
        ImGui::SetCursorPos(ImVec2(lp, cy));
        ImGui::PushFont(fonts_.bold ? fonts_.bold : fonts_.regular, typo::kControl);
        if (isHt) ImGui::BeginDisabled();
        const char* ctaLabel = config_.hearingProfile.hasMeasurement
                                   ? "重新进行听音校准##ear_wiz"
                                   : "开始听音校准##ear_wiz";
        if (DolbyOutlineButton(ctaLabel, ImVec2(lw, compact ? dp(30.0f) : dp(34.0f)), dpiScale_, true)) {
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
        cy += compact ? dp(36.0f) : dp(42.0f);

        // Row 3: Full-Width Slider 1 — 补偿强度 (0..100%)
        ImGui::SetCursorPos(ImVec2(lp, cy));
        ImGui::PushFont(fonts_.regular, compact ? typo::kBody : typo::kControl);
        ImGui::TextColored(ImVec4(0.84f, 0.88f, 0.95f, 1.0f), "补偿强度");
        ImGui::PopFont();

        char strVal[24];
        std::snprintf(strVal, sizeof(strVal), "%.0f%%", config_.params.personalHearingStrength * 100.0f);
        ImGui::PushFont(fonts_.mono ? fonts_.mono : fonts_.regular, typo::kCaption);
        const float svW = ImGui::CalcTextSize(strVal).x;
        ImGui::SetCursorPos(ImVec2(lp + lw - svW, cy + dp(1.5f)));
        ImGui::TextColored(ImVec4(0.38f, 0.85f, 1.0f, 1.0f), "%s", strVal);
        ImGui::PopFont();
        cy += compact ? dp(18.0f) : dp(20.0f);

        ImGui::SetCursorPos(ImVec2(lp, cy));
        float pct = config_.params.personalHearingStrength * 100.0f;
        if (DolbyHSlider("##ear_str", lw, &pct, 0.0f, 100.0f, 100.0f, dpiScale_)) {
            config_.params.personalHearingStrength = std::clamp(pct * 0.01f, 0.0f, 1.0f);
            ++config_.params.personalHearingEpoch;
            pushParamsAndSave(false);
        }
        if (ImGui::IsItemDeactivatedAfterEdit()) pushParamsAndSave(true);
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
            DolbyTooltip("双击重置为 100%", dpiScale_);
        }
        cy += compact ? dp(31.0f) : dp(35.0f);

        // Row 4: Full-Width Slider 2 — 左右平衡 (-6..+6 dB)
        ImGui::SetCursorPos(ImVec2(lp, cy));
        ImGui::PushFont(fonts_.regular, compact ? typo::kBody : typo::kControl);
        ImGui::TextColored(ImVec4(0.84f, 0.88f, 0.95f, 1.0f), "左右平衡");
        ImGui::PopFont();

        char balVal[24];
        if (std::abs(config_.params.personalBalanceDb) < 0.05f) {
            std::snprintf(balVal, sizeof(balVal), "居中");
        } else if (config_.params.personalBalanceDb < 0.0f) {
            std::snprintf(balVal, sizeof(balVal), "左 %.1f dB", -config_.params.personalBalanceDb);
        } else {
            std::snprintf(balVal, sizeof(balVal), "右 %.1f dB", config_.params.personalBalanceDb);
        }
        ImGui::PushFont(fonts_.mono ? fonts_.mono : fonts_.regular, typo::kCaption);
        const float bvW = ImGui::CalcTextSize(balVal).x;
        ImGui::SetCursorPos(ImVec2(lp + lw - bvW, cy + dp(1.5f)));
        ImGui::TextColored(std::abs(config_.params.personalBalanceDb) < 0.05f
                               ? ImVec4(0.60f, 0.68f, 0.80f, 0.95f)
                               : ImVec4(0.38f, 0.85f, 1.0f, 1.0f),
                           "%s", balVal);
        ImGui::PopFont();
        cy += compact ? dp(18.0f) : dp(20.0f);

        ImGui::SetCursorPos(ImVec2(lp, cy));
        float balEdit = config_.params.personalBalanceDb;
        if (DolbyHSlider("##ear_bal", lw, &balEdit, -6.0f, 6.0f, 0.0f, dpiScale_)) {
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
        cy += compact ? dp(30.0f) : dp(34.0f);

        // Row 5: Headphone mismatch guard OR vocal centering hint OR non-medical disclaimer note
        const bool hpMismatch =
            config_.hearingProfile.hasMeasurement &&
            ((!config_.hearingProfile.boundHpKey.empty() && config_.hearingProfile.boundHpKey != config_.hpCalSelectedKey) ||
             (!config_.hearingProfile.boundPhysicalId.empty() && !uiSnap_.activePhysicalId.empty() &&
              config_.hearingProfile.boundPhysicalId != uiSnap_.activePhysicalId));

        ImGui::SetCursorPos(ImVec2(lp, cy + dp(compact ? 2.0f : 6.0f)));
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

    // ---- BOTTOM-RIGHT CARD: 2-Tier Ear-Model & Unified Local File Row (Zero Hotkey Clutter!) ----
    const ImVec2 brP0(blP1.x + colGap, blP0.y);
    const ImVec2 brP1(brP0.x + rightW, blP1.y);
    dl->AddRectFilled(brP0, brP1, kColGlassBg, dp(12.0f));
    dl->AddRect(brP0, brP1, kColHairline, dp(12.0f), 0, 1.0f);

    ImGui::SetCursorPos(ImVec2(padX + leftW + colGap, botTopY));
    ImGui::BeginChild("##ear_right_card", ImVec2(rightW, botH), ImGuiChildFlags_None,
                      ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    {
        const int curPinna = config_.params.pinnaProfileId;
        const bool hasLocalFile = engine_.discreteConvolver().hasCustomWav();
        const bool nonDefaultActive = (curPinna != static_cast<int>(PinnaProfileId::ObrDefault));
        const bool active3OA = (curPinna == static_cast<int>(PinnaProfileId::CustomWav)) &&
                               earUi_.customSupports3OA &&
                               (engine_.meters().activeCustom3OA.load(std::memory_order_relaxed) != 0);

        const float rp = compact ? dp(13.0f) : dp(16.0f);
        const float rw = rightW - rp * 2.0f;
        float cy = compact ? dp(10.0f) : dp(13.0f);
        ImDrawList* rdl = ImGui::GetWindowDrawList();

        // Row 1: Title + Live Active Engine Badge (matches left card Row 1 height for exact Row 2 alignment!)
        ImGui::SetCursorPos(ImVec2(rp, cy + dp(2.0f)));
        ImGui::PushFont(fonts_.bold ? fonts_.bold : fonts_.regular, typo::kSectionHeader);
        ImGui::TextColored(ImVec4(0.96f, 0.97f, 1.0f, 1.0f), "耳模与空间 BRIR");
        ImGui::PopFont();

        ImGui::PushFont(fonts_.regular, typo::kCaption);
        const char* activeTag = !nonDefaultActive ? "OBR 3OA 原生"
                              : (active3OA ? "3D 球谐 MagLS"
                                           : (earUi_.pinnaMetrics.isDryHrir ? "14ch 离散干声" : "14ch 房间 BRIR"));
        const float tagW = ImGui::CalcTextSize(activeTag).x;
        ImGui::SetCursorPos(ImVec2(rightW - rp - tagW, cy + dp(4.0f)));
        ImGui::TextColored(active3OA ? ImVec4(0.32f, 0.88f, 0.68f, 0.96f)
                                     : (nonDefaultActive ? ImVec4(0.38f, 0.85f, 1.0f, 0.95f)
                                                         : ImVec4(0.56f, 0.64f, 0.76f, 0.92f)),
                           "%s", activeTag);
        cy += compact ? dp(28.0f) : dp(31.0f);

        // Row 2: Full-width Default Spatial Engine (exact horizontal alignment with left card [开始听音校准]!)
        const float rowBtnH = compact ? dp(26.0f) : dp(30.0f);
        const float rowGapP = compact ? dp(5.0f) : dp(7.0f);
        ImGui::SetCursorPos(ImVec2(rp, cy));
        const bool isDefaultEngine = (curPinna == static_cast<int>(PinnaProfileId::ObrDefault));
        if (DolbyOutlineButton("默认空间引擎（内置 KU100 · 全景声）##pinna_0",
                               ImVec2(rw, rowBtnH), dpiScale_, isDefaultEngine)) {
            applyPinnaSelection(PinnaProfileId::ObrDefault, true, true);
        }
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
            DolbyTooltip("关闭自定义耳模覆盖，使用 Google OBR 原生 3OA 全景声引擎与三套内置听音室", dpiScale_, 380.0f);
        }
        cy += rowBtnH + rowGapP;

        // Row 3: 3-column Built-in Discrete Ear-Model row
        const float gap3 = dp(6.0f);
        const float col3W = std::floor((rw - gap3 * 2.0f) / 3.0f);
        static constexpr const char* kBuiltin3Lbls[3] = { "MIT KEMAR", "SADIE II", "SONICOM" };
        static constexpr const char* kBuiltin3Tips[3] = {
            "内置离散耳模 · MIT KEMAR（锐利前后定位 · 仅 7.1 / 2.0）",
            "内置离散耳模 · York SADIE II（开阔自然 · 仅 7.1 / 2.0）",
            "内置离散耳模 · SONICOM（现代紧凑耳廓 · 仅 7.1 / 2.0）"
        };
        for (int i = 0; i < 3; ++i) {
            const int pidInt = i + 1;
            const auto pid = static_cast<PinnaProfileId>(pidInt);
            const float bw = (i == 2) ? (rw - (col3W + gap3) * 2.0f) : col3W;
            ImGui::SetCursorPos(ImVec2(rp + i * (col3W + gap3), cy));
            char btnId[48];
            std::snprintf(btnId, sizeof(btnId), "%s##pinna_%d", kBuiltin3Lbls[i], pidInt);
            if (DolbyOutlineButton(btnId, ImVec2(bw, rowBtnH), dpiScale_, curPinna == pidInt)) {
                applyPinnaSelection(pid, true, true);
            }
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
                DolbyTooltip(kBuiltin3Tips[i], dpiScale_, 360.0f);
            }
        }
        cy += rowBtnH + (compact ? dp(7.0f) : dp(10.0f));

        // Row 4: Unified Local Ear-Model Row — Non-button status LEFT + Paired [导入耳模] / [启用][替换][×] RIGHT!
        const float locH = compact ? dp(24.0f) : dp(26.0f);
        const float textH = ImGui::GetTextLineHeight();
        const float textY = cy + (locH - textH) * 0.5f;
        if (!hasLocalFile) {
            const float impW = dp(82.0f);
            ImGui::SetCursorPos(ImVec2(rp, textY));
            const std::string emptyLbl = TruncateUtf8ToWidth("本地耳模：未导入", std::max(dp(64.0f), rw - impW - dp(8.0f)));
            ImGui::TextColored(ImVec4(0.54f, 0.61f, 0.72f, 0.90f), "%s", emptyLbl.c_str());

            ImGui::SetCursorPos(ImVec2(rightW - rp - impW, cy));
            if (DolbyOutlineButton("导入耳模##pinna_imp", ImVec2(impW, locH), dpiScale_)) {
                openPinnaWavFileDialog();
            }
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
                DolbyTooltip("导入标准 3D/离散 .sofa 或 14ch/7ch WAV\n兼容 SONICOM / SADIE II / KEMAR / CIPIC / Mesh2HRTF",
                             dpiScale_, 410.0f);
            }
        } else {
            const bool customSel = (curPinna == static_cast<int>(PinnaProfileId::CustomWav));
            const float clrW = locH;
            const float repW = dp(48.0f);
            const float useW = customSel ? 0.0f : dp(48.0f);
            const float bGap = dp(5.0f);
            const float rightActsW = clrW + bGap + repW + (customSel ? 0.0f : (bGap + useW));
            const float leftMaxW = std::max(dp(72.0f), rw - rightActsW - dp(8.0f));

            // Left status dot + truncated filename + preserved mode tag (pure non-button text!)
            const float dotR = dp(3.2f);
            const float dotSpan = dp(12.0f);
            ImGui::SetCursorPos(ImVec2(rp, cy));
            const ImVec2 rowScr = ImGui::GetCursorScreenPos();
            const ImVec2 dotC(rowScr.x + dotR + dp(1.0f), rowScr.y + locH * 0.5f);
            if (customSel) {
                rdl->AddCircleFilled(dotC, dotR, earUi_.customSupports3OA ? kColGreen : kColCyan, 12);
            } else {
                rdl->AddCircle(dotC, dotR, IM_COL32(130, 146, 172, 185), 12, 1.3f);
            }

            const std::string rawName = config_.pinnaCustomWavName.empty() ? std::string("本地耳模") : config_.pinnaCustomWavName;
            const char* kindTag = earUi_.customSupports3OA
                                      ? " · 3D 全景声"
                                      : (!earUi_.pinnaMetrics.isDryHrir ? " · 房间 BRIR" : " · 离散 7.1");
            const float tagTxtW = ImGui::CalcTextSize(kindTag).x;
            const float nameMaxW = std::max(dp(36.0f), leftMaxW - dotSpan - tagTxtW);
            const std::string shortNm = TruncateUtf8ToWidth(rawName, nameMaxW);
            const float shortNmW = ImGui::CalcTextSize(shortNm.c_str()).x;

            ImGui::SetCursorPos(ImVec2(rp + dotSpan, textY));
            ImGui::TextColored(customSel ? ImVec4(0.92f, 0.96f, 1.0f, 1.0f) : ImVec4(0.72f, 0.78f, 0.88f, 0.92f),
                               "%s", shortNm.c_str());
            ImGui::SetCursorPos(ImVec2(rp + dotSpan + shortNmW, textY));
            ImGui::TextColored(earUi_.customSupports3OA ? ImVec4(0.32f, 0.88f, 0.68f, 0.95f)
                                                        : (!earUi_.pinnaMetrics.isDryHrir
                                                               ? ImVec4(0.98f, 0.78f, 0.35f, 0.95f)
                                                               : ImVec4(0.42f, 0.82f, 0.98f, 0.92f)),
                               "%s", kindTag);

            // Hovering over the filename area shows complete untruncated filename + acoustic metadata
            if (ImGui::IsWindowHovered(ImGuiHoveredFlags_AllowWhenBlockedByPopup) &&
                ImGui::IsMouseHoveringRect(rowScr, ImVec2(rowScr.x + leftMaxW, rowScr.y + locH))) {
                char fullTip[384];
                if (earUi_.customSupports3OA) {
                    std::snprintf(fullTip, sizeof(fullTip), "%s\n模式：3D 全景声（3OA MagLS · 球面覆盖 %.0f%%）",
                                  rawName.c_str(), earUi_.custom3OAMetrics.sphereCoveragePct);
                } else if (!earUi_.pinnaMetrics.isDryHrir) {
                    std::snprintf(fullTip, sizeof(fullTip), "%s\n模式：14ch 离散房间 BRIR（保留文件自带混响）",
                                  rawName.c_str());
                } else {
                    std::snprintf(fullTip, sizeof(fullTip), "%s\n模式：14ch 离散干声 HRIR（适用于 7.1 / 2.0）",
                                  rawName.c_str());
                }
                DolbyTooltip(fullTip, dpiScale_, 420.0f);
            }

            // Right paired action buttons: [启用] (when inactive) + [替换] + [×]
            float rx = rightW - rp - clrW;
            ImGui::SetCursorPos(ImVec2(rx, cy));
            if (DolbyIconButton("##pinna_clr", VectorIcon::CloseX, ImVec2(clrW, locH), dpiScale_)) {
                // Red Team DSP-F7: switch to ObrDefault BEFORE clearing custom3OA to avoid 1-block RT bounce!
                config_.pinnaCustomWavPath.clear();
                config_.pinnaCustomWavName.clear();
                earUi_.customSupports3OA = false;
                if (config_.params.pinnaProfileId == static_cast<int>(PinnaProfileId::CustomWav)) {
                    applyPinnaSelection(PinnaProfileId::ObrDefault, true, true);
                } else {
                    pushParamsAndSave(true);
                }
                engine_.clearCustomPinna();
            }
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
                DolbyTooltip("清除本地耳模", dpiScale_);
            }

            rx -= (bGap + repW);
            ImGui::SetCursorPos(ImVec2(rx, cy));
            if (DolbyOutlineButton("替换##pinna_imp", ImVec2(repW, locH), dpiScale_)) {
                openPinnaWavFileDialog();
            }
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
                DolbyTooltip("导入新的 .sofa / .wav 替换当前本地耳模", dpiScale_);
            }

            if (!customSel) {
                rx -= (bGap + useW);
                ImGui::SetCursorPos(ImVec2(rx, cy));
                if (DolbyOutlineButton("启用##pinna_use", ImVec2(useW, locH), dpiScale_, true)) {
                    applyPinnaSelection(PinnaProfileId::CustomWav, true, true);
                }
                if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
                    DolbyTooltip("切换使用此本地耳模", dpiScale_);
                }
            }
        }
        ImGui::PopFont();
        cy += locH + (compact ? dp(8.0f) : dp(12.0f));

        // Row 5: Room Decay Slider (20..100%, auto-loudness locked; synced to active 3OA or Discrete taps!)
        const bool decayEnabled = nonDefaultActive &&
                                  (!earUi_.pinnaMetrics.isDryHrir ||
                                   config_.params.roomProfile != RoomProfile::Direct ||
                                   config_.params.pinnaEarlyRefEnabled);

        ImGui::SetCursorPos(ImVec2(rp, cy));
        ImGui::PushFont(fonts_.regular, compact ? typo::kBody : typo::kControl);
        ImGui::TextColored(decayEnabled ? ImVec4(0.84f, 0.88f, 0.95f, 1.0f) : ImVec4(0.48f, 0.54f, 0.65f, 0.9f),
                           "房间残响尾长");
        ImGui::PopFont();

        char decBuf[44];
        if (!nonDefaultActive) {
            std::snprintf(decBuf, sizeof(decBuf), "默认 OBR 原生");
        } else if (!decayEnabled) {
            std::snprintf(decBuf, sizeof(decBuf), "干声直通");
        } else {
            const int sr = active3OA ? earUi_.custom3OAMetrics.sampleRate : earUi_.pinnaMetrics.sampleRate;
            const int taps = active3OA ? earUi_.custom3OAMetrics.roomActiveTaps : earUi_.pinnaMetrics.activeTapCount;
            const float activeMs = (sr > 0) ? (static_cast<float>(taps) * 1000.0f / static_cast<float>(sr)) : 0.0f;
            std::snprintf(decBuf, sizeof(decBuf), "%.0f%% (%.0fms)", config_.params.pinnaDecayPct * 100.0f, activeMs);
        }
        ImGui::PushFont(fonts_.mono ? fonts_.mono : fonts_.regular, typo::kCaption);
        const float dbW = ImGui::CalcTextSize(decBuf).x;
        ImGui::SetCursorPos(ImVec2(rightW - rp - dbW, cy + dp(1.5f)));
        ImGui::TextColored(decayEnabled ? ImVec4(0.38f, 0.85f, 1.0f, 1.0f) : ImVec4(0.48f, 0.54f, 0.65f, 0.9f),
                           "%s", decBuf);
        ImGui::PopFont();
        cy += compact ? dp(18.0f) : dp(20.0f);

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
                DolbyTooltip(nonDefaultActive ? "切至音乐室/混响大厅或开启「早反射外化」后可调"
                                              : "切换内置离散耳模或导入本地耳模后可调", dpiScale_);
            }
        } else if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
            DolbyTooltip("裁剪空间残响尾长（双击重置）", dpiScale_);
        }
        cy += compact ? dp(30.0f) : dp(34.0f);

        // Row 6: Footer — Left: 早反射外化 toggle | Right: Impulcifer WAV AutoEq conflict OR transient toast!
        ImGui::PushFont(fonts_.regular, typo::kCaption);
        const bool erApplicable = nonDefaultActive && earUi_.pinnaMetrics.isDryHrir;
        ImGui::SetCursorPos(ImVec2(rp, cy + dp(4.0f)));
        ImGui::TextColored(erApplicable ? ImVec4(0.76f, 0.82f, 0.92f, 1.0f) : ImVec4(0.48f, 0.54f, 0.65f, 0.85f),
                           "早反射外化");
        const float erLblW = ImGui::CalcTextSize("早反射外化").x;
        const float erTogX = rp + erLblW + dp(6.0f);
        ImGui::SetCursorPos(ImVec2(erTogX, cy));
        if (!erApplicable) ImGui::BeginDisabled();
        if (DolbyToggle("##pinna_er", &config_.params.pinnaEarlyRefEnabled, "开", "关", dpiScale_)) {
            if (nonDefaultActive) rebuildActivePinnaSlot(false);
            pushParamsAndSave(true);
        }
        if (!erApplicable) {
            ImGui::EndDisabled();
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled | ImGuiHoveredFlags_DelayShort)) {
                DolbyTooltip(!nonDefaultActive ? "切换干声耳模后可用" : "当前文件已自带房间混响，无需早反射外化", dpiScale_);
            }
        } else if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
            DolbyTooltip("在「无反射监听」模式下为干声耳模补充轻度早反射", dpiScale_);
        }

        const float erEndX = erTogX + CalcDolbyToggleWidth("开", "关", dpiScale_) + dp(10.0f);
        const float rightMsgAvailW = (rightW - rp) - erEndX;
        const bool impulciferConflict =
            (curPinna == static_cast<int>(PinnaProfileId::CustomWav)) &&
            config_.params.hpCalEqEnabled &&
            !earUi_.pinnaMetrics.isDryHrir &&
            !earUi_.pinnaMetrics.isSofaFile;
        if (impulciferConflict && rightMsgAvailW >= dp(90.0f)) {
            const float pauseW = ImGui::CalcTextSize("暂停耳机优化").x + dp(14.0f);
            ImGui::SetCursorPos(ImVec2(rightW - rp - pauseW, cy + dp(2.0f)));
            if (DolbyOutlineButton("暂停耳机优化##imp_off", ImVec2(pauseW, dp(24.0f)), dpiScale_)) {
                config_.params.hpCalEqEnabled = false;
                pushParamsAndSave(true);
            }
            const float warnMaxW = rightMsgAvailW - pauseW - dp(6.0f);
            if (warnMaxW >= dp(60.0f)) {
                const std::string wTxt = TruncateUtf8ToWidth("可能已含耳机校准", warnMaxW);
                const float wW = ImGui::CalcTextSize(wTxt.c_str()).x;
                ImGui::SetCursorPos(ImVec2(rightW - rp - pauseW - dp(6.0f) - wW, cy + dp(5.0f)));
                ImGui::TextColored(ImVec4(0.98f, 0.78f, 0.35f, 0.96f), "%s", wTxt.c_str());
            }
        } else if (earUi_.toastTimerSec > 0.0f && !earUi_.toastText.empty() && rightMsgAvailW >= dp(60.0f)) {
            const ImVec4 tc = ImGui::ColorConvertU32ToFloat4(earUi_.toastCol ? earUi_.toastCol : kColCyan);
            const std::string tDisp = TruncateUtf8ToWidth(earUi_.toastText, rightMsgAvailW);
            const float tW = ImGui::CalcTextSize(tDisp.c_str()).x;
            ImGui::SetCursorPos(ImVec2(rightW - rp - tW, cy + dp(5.0f)));
            ImGui::TextColored(tc, "%s", tDisp.c_str());
        }
        ImGui::PopFont();
    }
    ImGui::EndChild();
}

}  // namespace spatial
