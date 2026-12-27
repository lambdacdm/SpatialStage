#include "app/gui_app.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

#include "app/gui_eq_internal.h"
#include "app/ui_typography.h"
#include "app/ui_widgets.h"
#include "dsp/eq_bank.h"
#include "imgui.h"

namespace spatial {

using namespace ui;
using namespace eq_ui;

namespace {

// Picks a clean gap frequency at least 0.25 octaves away from all existing bands (never stacks nodes on 1 kHz!).
float pickSmartNewBandFreq(const PeqBandSpec* bands, int count) noexcept {
    static constexpr float kCandidates[] = {
        1000.0f, 120.0f, 4000.0f, 350.0f, 8000.0f, 60.0f,
        2000.0f, 12000.0f, 250.0f, 6000.0f, 80.0f, 1500.0f, 500.0f, 3000.0f, 40.0f, 16000.0f
    };
    for (float cand : kCandidates) {
        const double lc = std::log2(static_cast<double>(cand));
        bool tooClose = false;
        for (int i = 0; i < count; ++i) {
            if (!bands[i].enabled) continue;
            const double lb = std::log2(std::max(static_cast<double>(bands[i].freqHz), 20.0));
            if (std::abs(lc - lb) < 0.25) {
                tooClose = true;
                break;
            }
        }
        if (!tooClose) return cand;
    }
    // Fallback: geometric midpoint of largest log-frequency gap across [30 Hz, 16 kHz]
    std::vector<double> sorted;
    sorted.reserve(static_cast<size_t>(count) + 2u);
    sorted.push_back(std::log2(30.0));
    sorted.push_back(std::log2(16000.0));
    for (int i = 0; i < count; ++i) {
        if (bands[i].enabled) {
            sorted.push_back(std::log2(std::clamp(static_cast<double>(bands[i].freqHz), 20.0, 20000.0)));
        }
    }
    std::sort(sorted.begin(), sorted.end());
    double bestGap = -1.0;
    double bestMid = std::log2(1000.0);
    for (size_t i = 0; i + 1 < sorted.size(); ++i) {
        const double g = sorted[i + 1] - sorted[i];
        if (g > bestGap) {
            bestGap = g;
            bestMid = 0.5 * (sorted[i] + sorted[i + 1]);
        }
    }
    return static_cast<float>(std::round(std::pow(2.0, bestMid)));
}

bool isStarterFlatTenBand(const SpatialParams& p) noexcept {
    if (p.flavorPeqCount != kNumGraphicEqBands) return false;
    for (int i = 0; i < kNumGraphicEqBands; ++i) {
        const auto& b = p.flavorPeq[i];
        if (!b.enabled || b.type != 0 ||
            std::abs(b.freqHz - kGraphicEqFreqs[i]) > 0.5f ||
            std::abs(b.gainDb) > 0.05f ||
            std::abs(b.q - 1.41f) > 0.03f) {
            return false;
        }
    }
    return true;
}

}  // namespace

void SpatialStageApp::commitPendingInspectorEdit() {
    if (proQ_.activeField >= 0 && proQ_.activeBand >= 0 &&
        proQ_.activeBand < config_.params.flavorPeqCount &&
        proQ_.activeBand < kMaxCustomPeqBands) {
        auto& b = config_.params.flavorPeq[proQ_.activeBand];
        const auto& rb = proQ_.rowBufs[proQ_.activeBand];
        bool changed = false;
        if (proQ_.activeField == 0) {
            float v = b.freqHz;
            if (ParseInlineFloatText(rb.freq, 20.0f, 20000.0f, 0, true, v) &&
                std::abs(v - b.freqHz) > 0.1f) {
                b.freqHz = v;
                changed = true;
            }
        } else if (proQ_.activeField == 1) {
            float v = b.gainDb;
            if (ParseInlineFloatText(rb.gain, -12.0f, 12.0f, 1, false, v) &&
                std::abs(v - b.gainDb) > 0.01f) {
                b.gainDb = v;
                if (std::abs(v) > 9.01f) {
                    proQ_.yRangeMode = 3; // Auto-expand canvas to ±12 dB so edited node stays visible!
                } else if (std::abs(v) > 6.01f && proQ_.yRangeMode == 1) {
                    proQ_.yRangeMode = 2;
                }
                changed = true;
            }
        } else if (proQ_.activeField == 2) {
            const float qMin = (b.type == 0) ? 0.30f : 0.40f;
            const float qMax = (b.type == 0) ? 12.00f : 2.00f;
            float v = b.q;
            if (ParseInlineFloatText(rb.q, qMin, qMax, 2, false, v) &&
                std::abs(v - b.q) > 0.002f) {
                b.q = v;
                changed = true;
            }
        }
        if (changed) {
            if (gameEqOverlayActive_) {
                gameEqOverlayActive_ = false;
                gamePresetResolver_.notifyUserManualEqChange(appMonotonicMs());
            }
            activeSceneProfileMut().flavorManualModified = true;
            if (std::abs(b.gainDb) > 0.05f) {
                config_.params.flavorEqEnabled = true;
                config_.params.eqMasterBypass = false;
                proQ_.hideFlavorCurve = false;
                proQ_.hideTotalCurve = false;
            }
            pushParamsAndSave(true);
        }
    }
    proQ_.activeField = -1;
    proQ_.activeBand = -1;
    ++proQ_.inspectorEpoch;
}

// =============================================================================
// EQUALIZER SUB-TAB 0: 均衡 (STAGE-B SCENE FLAVOR / MANUAL PRO-Q CANVAS — ORTHOGONAL TO HEADPHONE AUTOEQ!)
// =============================================================================
void SpatialStageApp::renderEqualizerProQSubPage(float width, float height,
                                                 float padX, float contentW,
                                                 float topY, bool narrowTopBar) {
    (void)width;
    auto& p = config_.params;
    const auto& sp = activeSceneProfile();
    const bool isHt = (p.outputTarget != OutputTarget::Headphones);
    const bool hpBound = isHeadphoneBound();
    const bool masterOn = !p.eqMasterBypass;
    const bool hpPausedBySpatial = !isHt && hpBound && p.hpCalEqEnabled && p.hpCalOnlyWhenSpatialOn && !p.spatialEnabled;
    const bool hpLayerActive = !isHt && hpBound && p.hpCalEqEnabled && !hpPausedBySpatial;
    const bool hpRunning = masterOn && hpLayerActive;
    const bool flavorRunning = masterOn && p.flavorEqEnabled &&
                               (p.flavorPeqCount > 0 || std::abs(p.flavorUserPreampDb) > 0.01f);
    const bool anyEqRunning = hpRunning || flavorRunning;

    // 1. Right-Aligned Top-Bar Actions: [存为槽位] [导入 .txt] [清空]
    ImGui::PushFont(fonts_.regular, narrowTopBar ? typo::kCaption : typo::kAction);
    const char* savTxt = narrowTopBar ? "存为" : "存为槽位";
    const float bSavW = ImGui::CalcTextSize(savTxt).x + dp(narrowTopBar ? 16.0f : 22.0f);
    const float bImpW = ImGui::CalcTextSize(narrowTopBar ? "导入" : "导入 .txt").x + dp(narrowTopBar ? 16.0f : 22.0f);
    const float bClrW = std::max(dp(narrowTopBar ? 54.0f : 66.0f),
                                 ImGui::CalcTextSize("清空").x + dp(narrowTopBar ? 16.0f : 22.0f));
    const float bGap  = dp(6.0f);
    const float bH    = dp(36.0f);
    const float rightBtnsW = bSavW + bGap + bImpW + bGap + bClrW;
    const float bx0 = padX + contentW - rightBtnsW;

    ImGui::SetCursorPos(ImVec2(bx0, topY));
    if (DolbyOutlineButton(narrowTopBar ? "存为##proq_save_slot" : "存为槽位##proq_save_slot", ImVec2(bSavW, bH), dpiScale_)) {
        ImGui::OpenPopup("##proq_save_menu");
    }

    ImGui::SetCursorPos(ImVec2(bx0 + bSavW + bGap, topY));
    if (DolbyOutlineButton(narrowTopBar ? "导入##proq_imp" : "导入 .txt##proq_imp", ImVec2(bImpW, bH), dpiScale_)) {
        openHpCalFileDialog(/*asHeadphonePreset=*/false);
    }

    const bool clearDisabled = isStarterFlatTenBand(p) && std::abs(p.flavorUserPreampDb) <= 0.05f &&
                               (sp.flavorPresetId == EqPresetId::None) && (sp.activeCustomEqSlot < 0);
    ImGui::SetCursorPos(ImVec2(bx0 + bSavW + bGap + bImpW + bGap, topY));
    if (clearDisabled) ImGui::BeginDisabled();
    if (DolbyOutlineButton("清空##proq_clear", ImVec2(bClrW, bH), dpiScale_, false)) {
        seedStarterTenBandEq(/*resetPreamp=*/true, /*saveToDisk=*/true);
    }
    if (clearDisabled) ImGui::EndDisabled();
    if (!clearDisabled && ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
        DolbyTooltip(hpBound && !isHt ? "清空手动/预设曲线（保留耳机校准）" : "重置为 10 段 0 dB", dpiScale_);
    }
    ImGui::PopFont();

    // Save-to-slot popup (opened from top-bar [存为槽位])
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(dp(10.0f), dp(8.0f)));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, dp(8.0f));
    ImGui::PushStyleColor(ImGuiCol_PopupBg, ImVec4(0.075f, 0.098f, 0.150f, 0.985f));
    ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0.149f, 0.847f, 0.965f, 0.45f));
    if (ImGui::BeginPopup("##proq_save_menu")) {
        ImGui::PushFont(fonts_.regular, typo::kBody);
        ImGui::TextDisabled("保存当前画布到个人槽位");
        ImGui::Separator();
        for (int s = 0; s < 3; ++s) {
            const auto& slot = config_.userEqSlots[static_cast<size_t>(s)];
            const std::string lbl = "存为 " + (slot.name.empty() ? ("调音 " + std::to_string(s + 1)) : slot.name) +
                                    (slot.hasData ? " (覆盖)" : "");
            if (ImGui::MenuItem(lbl.c_str())) {
                saveCurrentFlavorToUserSlot(s);
            }
        }
        ImGui::PopFont();
        ImGui::EndPopup();
    }
    ImGui::PopStyleColor(2);
    ImGui::PopStyleVar(2);

    // Keep selectedBand == -1 valid (blank unselected state enables mouse-wheel Y-axis zoom!)
    if (p.flavorPeqCount <= 0 || proQ_.selectedBand >= p.flavorPeqCount) {
        proQ_.selectedBand = -1;
    }

    // 2. Interactive 3-Curve Pro-Q Canvas (Left) + Vertical Quick Preset Column (Right)
    //    Adaptive bottom table: 4.0 visible rows on standard/large viewports (Row 0 HP + #1..#3),
    //    3.0 visible rows on compact 1020x670 so canvas always keeps generous vertical headroom!
    const float bottomPad = dp(10.0f);
    const float canvasGap = dp(9.0f);
    const float canvasY = topY + dp(46.0f);
    const float availH = std::max(dp(300.0f), height - canvasY - bottomPad);
    const float visibleRows = (availH >= dp(490.0f)) ? 4.0f : 3.0f;
    const float tblHdrH = dp(38.0f);
    const float tblRowH = dp(38.0f);
    const float targetTableH = tblHdrH + visibleRows * tblRowH + (visibleRows - 1.0f) * dp(2.0f) + dp(8.0f);
    const float canvasH = std::max(dp(170.0f), availH - targetTableH - canvasGap);
    const float tableH  = std::max(dp(118.0f), availH - canvasH - canvasGap);

    const float presetColW = narrowTopBar ? dp(96.0f) : dp(112.0f);
    const float presetGap  = dp(8.0f);
    const float canvasW    = std::max(dp(260.0f), contentW - presetColW - presetGap);
    const float preColW    = dp(86.0f);

    ImGui::SetCursorPos(ImVec2(padX, canvasY));
    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    const ImVec2 p1(p0.x + canvasW, p0.y + canvasH);
    const float preDivX = p1.x - preColW;
    // Hit rect covers ONLY the frequency plot left of the vertical Preamp strip (zero click theft!)
    ImGui::InvisibleButton("##proq_canvas", ImVec2(std::max(dp(120.0f), canvasW - preColW), canvasH));
    const bool canvasHov = ImGui::IsItemHovered();
    ImDrawList* dl = ImGui::GetWindowDrawList();

    // Exact inner plot gutters (right-side strip inside same glass panel hosts vertical Preamp!)
    const float plotL = p0.x + dp(60.0f);
    const float plotR = preDivX - dp(12.0f);
    const float plotT = p0.y + dp(42.0f);
    const float plotB = p1.y - dp(36.0f);
    const float plotW = std::max(dp(120.0f), plotR - plotL);
    const float plotH = std::max(dp(80.0f), plotB - plotT);
    const float midY  = plotT + plotH * 0.5f;

    // Adaptive Y-axis vertical range:
    //   Auto (0): ±12 dB when window/canvas is large (plotH >= 360 dp) OR any manual band exceeds ±9 dB; else ±9 dB.
    //   Manual (1/2/3): ±6 / ±9 / ±12 dB via mouse wheel on blank canvas or left Y-axis ruler strip!
    float maxBandAbsDb = 0.0f;
    for (int i = 0; i < p.flavorPeqCount; ++i) {
        if (p.flavorPeq[i].enabled) {
            maxBandAbsDb = std::max(maxBandAbsDb, std::abs(p.flavorPeq[i].gainDb));
        }
    }
    const float autoMaxDb = (plotH >= dp(360.0f) || maxBandAbsDb > 9.05f) ? 12.0f : 9.0f;
    const float curMaxDb = (proQ_.yRangeMode == 1) ? 6.0f
                         : ((proQ_.yRangeMode == 2) ? 9.0f
                         : ((proQ_.yRangeMode == 3) ? 12.0f : autoMaxDb));

    constexpr double kLogMin = 1.3010299956639813; // log10(20)
    constexpr double kLogMax = 4.3010299956639813; // log10(20000)
    auto freqToX = [&](float fHz) -> float {
        const double lf = std::log10(std::clamp(static_cast<double>(fHz), 20.0, 20000.0));
        const float t = static_cast<float>((lf - kLogMin) / (kLogMax - kLogMin));
        return plotL + t * plotW;
    };
    auto xToFreq = [&](float x) -> float {
        const float t = std::clamp((x - plotL) / plotW, 0.0f, 1.0f);
        const double f = std::pow(10.0, kLogMin + static_cast<double>(t) * (kLogMax - kLogMin));
        return static_cast<float>(std::clamp(f, 20.0, 20000.0));
    };
    auto gainToYUnclamped = [&](float db) -> float {
        return midY - (db / curMaxDb) * (plotH * 0.5f);
    };
    auto gainToY = [&](float db) -> float {
        const float c = std::clamp(db, -curMaxDb, curMaxDb);
        return midY - (c / curMaxDb) * (plotH * 0.5f);
    };
    auto yToGain = [&](float y) -> float {
        const float db = ((midY - y) / (plotH * 0.5f)) * curMaxDb;
        return std::clamp(std::round(db * 10.0f) * 0.1f, -12.0f, 12.0f);
    };

    // Canvas glass background
    dl->AddRectFilled(p0, p1, IM_COL32(11, 15, 25, 205), dp(10.0f));
    dl->AddRect(p0, p1, kColHairlineMid, dp(10.0f), 0, 1.0f);

    // ---- LEFT Y-AXIS RULER STRIP INTERACTION (WHEEL/CLICK CYCLES ±6/±9/±12; DOUBLE-CLICK RESETS AUTO) ----
    const ImGuiIO& io = ImGui::GetIO();
    const ImVec2 mp = io.MousePos;
    const bool anyPopupOpen = ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId);
    const bool rulerHov = canvasHov && !anyPopupOpen && proQ_.draggingBand < 0 &&
                          (mp.x >= p0.x && mp.x < plotL && mp.y >= plotT - dp(10.0f) && mp.y <= plotB + dp(10.0f));
    auto stepYRange = [&](int dir) {
        // dir > 0 -> zoom in (12 -> 9 -> 6); dir < 0 -> zoom out (6 -> 9 -> 12)
        int idx = (curMaxDb <= 6.5f) ? 1 : ((curMaxDb <= 9.5f) ? 2 : 3);
        idx = std::clamp(idx - dir, 1, 3);
        proQ_.yRangeMode = idx;
    };
    if (rulerHov) {
        dl->AddRectFilled(ImVec2(p0.x + dp(3.0f), plotT - dp(8.0f)),
                          ImVec2(plotL - dp(2.0f), plotB + dp(8.0f)),
                          IM_COL32(38, 216, 246, 18), dp(6.0f));
        if (std::abs(io.MouseWheel) > 0.01f) {
            ImGui::SetItemKeyOwner(ImGuiKey_MouseWheelY);
            stepYRange(io.MouseWheel > 0.0f ? +1 : -1);
        } else if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
            proQ_.yRangeMode = 0; // Reset to Auto
        } else if (ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
            int curIdx = (curMaxDb <= 6.5f) ? 1 : ((curMaxDb <= 9.5f) ? 2 : 3);
            proQ_.yRangeMode = (curIdx % 3) + 1;
        }
        DolbyTooltip(proQ_.yRangeMode == 0
                         ? "滚轮或点击切换纵轴量程 (±6 / ±9 / ±12 dB)"
                         : "滚轮或点击切换纵轴量程 · 双击恢复自动",
                     dpiScale_);
    }

    // Horizontal dB gridlines (dynamic ticks for ±6 / ±9 / ±12 dB!)
    ImGui::PushFont(fonts_.mono ? fonts_.mono : fonts_.regular, typo::kAxisTick);
    static constexpr std::pair<float, const char*> kTicks6[5] = {
        { +6.0f, "+6" }, { +3.0f, "+3" }, { 0.0f, "0 dB" }, { -3.0f, "-3" }, { -6.0f, "-6" }
    };
    static constexpr std::pair<float, const char*> kTicks9[7] = {
        { +9.0f, "+9" }, { +6.0f, "+6" }, { +3.0f, "+3" }, { 0.0f, "0 dB" },
        { -3.0f, "-3" }, { -6.0f, "-6" }, { -9.0f, "-9" }
    };
    static constexpr std::pair<float, const char*> kTicks12Fine[9] = {
        { +12.0f, "+12" }, { +9.0f, "+9" }, { +6.0f, "+6" }, { +3.0f, "+3" }, { 0.0f, "0 dB" },
        { -3.0f, "-3" }, { -6.0f, "-6" }, { -9.0f, "-9" }, { -12.0f, "-12" }
    };
    static constexpr std::pair<float, const char*> kTicks12Coarse[5] = {
        { +12.0f, "+12" }, { +6.0f, "+6" }, { 0.0f, "0 dB" }, { -6.0f, "-6" }, { -12.0f, "-12" }
    };
    const std::pair<float, const char*>* yTicksPtr = kTicks9;
    int yTicksCnt = 7;
    if (curMaxDb <= 6.5f) {
        yTicksPtr = kTicks6;
        yTicksCnt = 5;
    } else if (curMaxDb >= 11.5f) {
        if (plotH >= dp(280.0f)) { yTicksPtr = kTicks12Fine; yTicksCnt = 9; }
        else                     { yTicksPtr = kTicks12Coarse; yTicksCnt = 5; }
    }
    for (int ti = 0; ti < yTicksCnt; ++ti) {
        const auto& yt = yTicksPtr[ti];
        const float y = gainToY(yt.first);
        const bool isZero = (yt.first == 0.0f);
        const bool isMajor = isZero || (std::abs(yt.first) == curMaxDb) || (std::abs(yt.first) == 6.0f);
        const ImU32 lineCol = isZero ? IM_COL32(255, 255, 255, 44)
                                     : (isMajor ? IM_COL32(255, 255, 255, 17) : IM_COL32(255, 255, 255, 11));
        dl->AddLine(ImVec2(plotL, y), ImVec2(plotR, y), lineCol, 1.0f);
        const ImVec2 ts = ImGui::CalcTextSize(yt.second);
        const ImU32 txtCol = isZero ? kColTextSecondary
                                    : (rulerHov ? kColCyanBright : kColTextMuted);
        dl->AddText(ImVec2(plotL - ts.x - dp(7.0f), y - ts.y * 0.5f), txtCol, yt.second);
    }

    // Vertical octave gridlines (32..16k Hz) & X-axis labels
    const std::pair<float, const char*> xTicks[10] = {
        { 32.0f, "32" }, { 64.0f, "64" }, { 125.0f, "125" }, { 250.0f, "250" }, { 500.0f, "500" },
        { 1000.0f, "1k" }, { 2000.0f, "2k" }, { 4000.0f, "4k" }, { 8000.0f, "8k" }, { 16000.0f, "16k" }
    };
    for (const auto& xt : xTicks) {
        const float x = freqToX(xt.first);
        dl->AddLine(ImVec2(x, plotT), ImVec2(x, plotB), IM_COL32(255, 255, 255, 15), 1.0f);
        const ImVec2 ts = ImGui::CalcTextSize(xt.second);
        dl->AddText(ImVec2(x - ts.x * 0.5f, plotB + dp(6.0f)), kColTextMuted, xt.second);
    }
    ImGui::PopFont();

    // ---- EVALUATE CACHED CURVES EARLY (0 TRANSCENDENTALS WHEN IDLE) SO INTERACTIVE LEGEND HIT-TESTS BEFORE CANVAS ----
    const double fs = static_cast<double>(std::max(engine_.sampleRate(), 44100));
    constexpr int kCurvePts = ProQUiState::kProQCurvePts;

    const EqBankCurveKey sumKey = EqBankCurveKey::make(p.flavorPeq, p.flavorPeqCount, 1.0f, fs);
    if (!proQ_.sumCacheValid || !(proQ_.sumCacheKey == sumKey)) {
        AutoEqCalibrator::evalBankMagDbOnLogGrid(p.flavorPeq, p.flavorPeqCount, 1.0f,
                                                 kCurvePts, fs, proQ_.sumCacheDb.data());
        proQ_.sumCacheKey = sumKey;
        proQ_.sumCacheValid = true;
    }
    bool flavorCurveNonFlat = false;
    for (int i = 0; i < kCurvePts; ++i) {
        if (std::abs(proQ_.sumCacheDb[static_cast<size_t>(i)]) >= 0.05) {
            flavorCurveNonFlat = true;
            break;
        }
    }

    const bool evalHpCurve = hpLayerActive && (p.hpCalPeqCount > 0);
    if (evalHpCurve) {
        const float hpStr = std::clamp(p.hpCalEqStrength, 0.0f, 1.0f);
        const EqBankCurveKey hpKey = EqBankCurveKey::make(p.hpCalPeq, p.hpCalPeqCount, hpStr, fs);
        if (!proQ_.hpOverlayCacheValid || !(proQ_.hpOverlayCacheKey == hpKey)) {
            AutoEqCalibrator::evalBankMagDbOnLogGrid(p.hpCalPeq, p.hpCalPeqCount, hpStr,
                                                     kCurvePts, fs, proQ_.hpOverlayCacheDb.data());
            bool nonFlat = false;
            for (int i = 0; i < kCurvePts; ++i) {
                if (std::abs(proQ_.hpOverlayCacheDb[static_cast<size_t>(i)]) >= 0.05) {
                    nonFlat = true;
                    break;
                }
            }
            proQ_.hpOverlayNonFlat = nonFlat;
            proQ_.hpOverlayCacheKey = hpKey;
            proQ_.hpOverlayCacheValid = true;
        }
    }

    const bool hasHpComp = evalHpCurve && proQ_.hpOverlayNonFlat;
    const bool hasFlavorComp = p.flavorEqEnabled && flavorCurveNonFlat;
    const bool multiCurve = hasHpComp && hasFlavorComp;
    const bool hasLegend = hasHpComp || hasFlavorComp;

    const ImU32 colHpDash  = IM_COL32(242, 196, 108, masterOn ? 185 : 82);
    const ImU32 colFlvLine = IM_COL32(178, 152, 255, masterOn ? 225 : 95);
    const ImU32 colTotDim  = IM_COL32(126, 148, 174, 155);

    // Pre-compute interactive bottom-right legend geometry & per-item hit rects (intercepts hover/click BEFORE canvas!)
    struct LegEntry { const char* txt; ImU32 col; bool dashed; float lw; bool* hiddenPtr; };
    LegEntry legItems[3]{};
    int legCnt = 0;
    float legLblWs[3]{};
    ImVec2 legItemP0[3]{};
    ImVec2 legItemP1[3]{};
    ImVec2 legChipP0{}, legChipP1{};
    const float legSwW = dp(14.0f);
    const float legSwGap = dp(5.0f);
    const float legItemPadX = dp(6.0f);
    const float legChipPadX = dp(4.0f);
    const float legChipPadY = dp(3.0f);
    const float legItemGap = dp(2.0f);
    float legTextH = 0.0f;

    if (hasLegend) {
        const bool compactLeg = (plotW < dp(620.0f));
        if (multiCurve) {
            legItems[legCnt++] = { compactLeg ? "总" : "总曲线", anyEqRunning ? kColCyan : colTotDim, false, dp(2.2f), &proQ_.hideTotalCurve };
            legItems[legCnt++] = { compactLeg ? "耳机" : "耳机校准", colHpDash, true, dp(1.6f), &proQ_.hideHpCurve };
            legItems[legCnt++] = { compactLeg ? "自调" : "风格/自调", colFlvLine, false, dp(1.6f), &proQ_.hideFlavorCurve };
        } else if (hasHpComp) {
            legItems[legCnt++] = { compactLeg ? "总曲线(耳机)" : "总曲线（耳机校准）",
                                   anyEqRunning ? kColCyan : colTotDim, false, dp(2.2f), &proQ_.hideTotalCurve };
        } else {
            legItems[legCnt++] = { "总曲线", anyEqRunning ? kColCyan : colTotDim, false, dp(2.2f), &proQ_.hideTotalCurve };
        }

        ImGui::PushFont(fonts_.regular, typo::kAxisTick);
        legTextH = ImGui::GetTextLineHeight();
        float chipW = legChipPadX * 2.0f;
        for (int k = 0; k < legCnt; ++k) {
            legLblWs[k] = ImGui::CalcTextSize(legItems[k].txt).x;
            chipW += legItemPadX * 2.0f + legSwW + legSwGap + legLblWs[k];
            if (k + 1 < legCnt) chipW += legItemGap;
        }
        const float chipH = legTextH + legChipPadY * 2.0f + dp(2.0f);
        legChipP0 = ImVec2(plotR - chipW - dp(8.0f), plotB - chipH - dp(6.0f));
        legChipP1 = ImVec2(legChipP0.x + chipW, legChipP0.y + chipH);
        float ix = legChipP0.x + legChipPadX;
        for (int k = 0; k < legCnt; ++k) {
            const float iw = legItemPadX * 2.0f + legSwW + legSwGap + legLblWs[k];
            legItemP0[k] = ImVec2(ix, legChipP0.y + dp(1.5f));
            legItemP1[k] = ImVec2(ix + iw, legChipP1.y - dp(1.5f));
            ix += iw + legItemGap;
        }
        ImGui::PopFont();
    }

    int legendHoveredIdx = -1;
    bool legendHov = false;
    if (hasLegend && canvasHov && !anyPopupOpen && !rulerHov && proQ_.draggingBand < 0 &&
        mp.x >= legChipP0.x && mp.x <= legChipP1.x && mp.y >= legChipP0.y && mp.y <= legChipP1.y) {
        legendHov = true;
        for (int k = 0; k < legCnt; ++k) {
            if (mp.x >= legItemP0[k].x && mp.x <= legItemP1[k].x &&
                mp.y >= legChipP0.y && mp.y <= legChipP1.y) {
                legendHoveredIdx = k;
                break;
            }
        }
        if (legendHoveredIdx >= 0) {
            ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
            if (ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
                bool& hiddenFlag = *legItems[legendHoveredIdx].hiddenPtr;
                hiddenFlag = !hiddenFlag;
                const bool nodesNowHidden = multiCurve ? proQ_.hideFlavorCurve
                                                       : (hasFlavorComp && !hasHpComp && proQ_.hideTotalCurve);
                if (nodesNowHidden && proQ_.selectedBand >= 0) {
                    commitPendingInspectorEdit();
                    proQ_.selectedBand = -1;
                    ++proQ_.inspectorEpoch;
                }
            }
        }
    }

    const bool nodesVisible = multiCurve ? !proQ_.hideFlavorCurve
                                         : !(hasFlavorComp && !hasHpComp && proQ_.hideTotalCurve);

    // ---- HIT-TESTING & PRO-Q MOUSE/KEYBOARD GESTURES ----
    const float hitR = dp(14.0f);
    int hoveredBand = -1;
    if (canvasHov && !anyPopupOpen && !rulerHov && !legendHov && nodesVisible && proQ_.draggingBand < 0) {
        float bestDist = hitR;
        for (int i = 0; i < p.flavorPeqCount; ++i) {
            const auto& b = p.flavorPeq[i];
            const ImVec2 nc(freqToX(b.freqHz), gainToY(b.gainDb));
            const float d = std::hypot(mp.x - nc.x, mp.y - nc.y);
            if (d <= bestDist + dp(1.5f)) {
                const bool prefer = (hoveredBand < 0) ||
                                    (d + dp(1.5f) < bestDist) ||
                                    (std::abs(d - bestDist) <= dp(1.5f) && (i == proQ_.selectedBand || i > hoveredBand));
                if (prefer) {
                    bestDist = d;
                    hoveredBand = i;
                }
            }
        }
    }

    auto markManualEdit = [&](bool autoEnableIfNonZero, int bandIdx) {
        if (gameEqOverlayActive_) {
            gameEqOverlayActive_ = false;
            gamePresetResolver_.notifyUserManualEqChange(appMonotonicMs());
        }
        activeSceneProfileMut().flavorManualModified = true;
        if (autoEnableIfNonZero &&
            bandIdx >= 0 && bandIdx < p.flavorPeqCount && std::abs(p.flavorPeq[bandIdx].gainDb) > 0.05f) {
            p.flavorEqEnabled = true;
            p.eqMasterBypass = false;
            proQ_.hideFlavorCurve = false;
            proQ_.hideTotalCurve = false;
        }
    };

    if (canvasHov && !anyPopupOpen && !rulerHov && !legendHov) {
        // Double-click: on node -> zero gain; on blank canvas -> insert new PK node!
        if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
            proQ_.dragCandidateBand = -1;
            proQ_.draggingBand = -1;
            if (hoveredBand >= 0) {
                commitPendingInspectorEdit();
                proQ_.selectedBand = hoveredBand;
                p.flavorPeq[hoveredBand].gainDb = 0.0f;
                markManualEdit(false, hoveredBand);
                ++proQ_.inspectorEpoch;
                pushParamsAndSave(true);
            } else if (nodesVisible && mp.x >= plotL && mp.x <= plotR && mp.y >= plotT && mp.y <= plotB) {
                if (p.flavorPeqCount < kMaxCustomPeqBands) {
                    commitPendingInspectorEdit();
                    const int idx = p.flavorPeqCount++;
                    p.flavorPeq[idx] = { true, 0, std::round(xToFreq(mp.x)), yToGain(mp.y), 1.41f };
                    proQ_.selectedBand = idx;
                    proQ_.scrollToBand = idx;
                    markManualEdit(true, idx);
                    ++proQ_.inspectorEpoch;
                    ++p.flavorProfileEpoch;
                    pushParamsAndSave(true);
                } else {
                    setHpCalToast("最多支持 16 个参量频段", kColAmber);
                }
            }
        } else if (ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
            if (hoveredBand >= 0) {
                if (hoveredBand != proQ_.selectedBand) {
                    commitPendingInspectorEdit();
                    proQ_.selectedBand = hoveredBand;
                    ++proQ_.inspectorEpoch;
                }
                proQ_.scrollToBand = hoveredBand;
                proQ_.dragCandidateBand = hoveredBand;
                proQ_.dragStartMouse = mp;
                proQ_.lastDragMouse = mp;
                proQ_.dragMoved = false;
                proQ_.dragUsedShift = false;
                proQ_.dragStartFreqHz = p.flavorPeq[hoveredBand].freqHz;
                proQ_.dragLockedX = true;
                proQ_.dragLogFreq = std::log10(std::clamp(static_cast<double>(p.flavorPeq[hoveredBand].freqHz), 20.0, 20000.0));
                proQ_.dragGainDb = p.flavorPeq[hoveredBand].gainDb;
            } else if (mp.x >= plotL && mp.x <= plotR && mp.y >= plotT && mp.y <= plotB) {
                // Click blank canvas -> deselect node (restores mouse-wheel Y-axis zoom!)
                if (proQ_.selectedBand >= 0) {
                    commitPendingInspectorEdit();
                    proQ_.selectedBand = -1;
                    ++proQ_.inspectorEpoch;
                }
            }
        }

        // Right-click node -> clean context popup (zero accidental deletion!)
        if (ImGui::IsMouseClicked(ImGuiMouseButton_Right) && proQ_.draggingBand < 0 && hoveredBand >= 0) {
            commitPendingInspectorEdit();
            proQ_.selectedBand = hoveredBand;
            proQ_.contextBand = hoveredBand;
            ++proQ_.inspectorEpoch;
            ImGui::OpenPopup("##proq_node_ctx");
        }

        // Mouse wheel: adjust Q when hovering/selecting a node; zoom Y-axis (±6/±9/±12 dB) when NO node selected!
        if (std::abs(io.MouseWheel) > 0.01f) {
            const int wheelBand = nodesVisible ? ((hoveredBand >= 0) ? hoveredBand : proQ_.selectedBand) : -1;
            if (wheelBand >= 0 && wheelBand < p.flavorPeqCount) {
                ImGui::SetItemKeyOwner(ImGuiKey_MouseWheelY);
                commitPendingInspectorEdit();
                auto& b = p.flavorPeq[wheelBand];
                const bool isShelf = (b.type != 0);
                const float stepMul = isShelf ? (io.KeyShift ? 1.02f : 1.08f) : (io.KeyShift ? 1.03f : 1.12f);
                float nextQ = (io.MouseWheel > 0.0f) ? (b.q * stepMul) : (b.q / stepMul);
                nextQ = clampBandQForType(b.type, std::round(nextQ * 100.0f) * 0.01f);
                if (std::abs(nextQ - b.q) > 0.002f) {
                    b.q = nextQ;
                    proQ_.selectedBand = wheelBand;
                    markManualEdit(false, wheelBand);
                    ++proQ_.inspectorEpoch;
                    pushParamsAndSave(false);
                }
            } else {
                ImGui::SetItemKeyOwner(ImGuiKey_MouseWheelY);
                stepYRange(io.MouseWheel > 0.0f ? +1 : -1);
            }
        }
    }

    // Active drag state machine (2 dp deadzone + zero-teleport Shift fine-drag + 0 disk writes mid-drag!)
    if (proQ_.dragCandidateBand >= 0 && ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
        const int bi = proQ_.dragCandidateBand;
        if (bi < p.flavorPeqCount) {
            if (proQ_.draggingBand < 0 && std::hypot(mp.x - proQ_.dragStartMouse.x, mp.y - proQ_.dragStartMouse.y) >= dp(2.0f)) {
                proQ_.draggingBand = bi;
                proQ_.lastDragMouse = mp;
            }
            if (proQ_.draggingBand == bi) {
                auto& b = p.flavorPeq[bi];
                if (io.KeyShift) proQ_.dragUsedShift = true;
                if (proQ_.dragLockedX && !io.KeyCtrl && std::abs(mp.x - proQ_.dragStartMouse.x) >= dp(10.0f)) {
                    proQ_.dragLockedX = false;
                }
                const bool lockFreqNow = io.KeyCtrl || proQ_.dragLockedX;
                if (!proQ_.dragUsedShift) {
                    const float targetF = lockFreqNow ? proQ_.dragStartFreqHz : xToFreq(mp.x);
                    proQ_.dragLogFreq = std::log10(std::clamp(static_cast<double>(targetF), 20.0, 20000.0));
                    proQ_.dragGainDb = yToGain(mp.y);
                } else {
                    const float sens = io.KeyShift ? 0.18f : 1.0f;
                    const float dx = lockFreqNow ? 0.0f : ((mp.x - proQ_.lastDragMouse.x) * sens);
                    const float dy = (mp.y - proQ_.lastDragMouse.y) * sens;
                    proQ_.dragLogFreq = std::clamp(proQ_.dragLogFreq + (dx / plotW) * (kLogMax - kLogMin), kLogMin, kLogMax);
                    proQ_.dragGainDb = std::clamp(proQ_.dragGainDb - (dy / (plotH * 0.5f)) * curMaxDb, -curMaxDb, curMaxDb);
                }
                proQ_.lastDragMouse = mp;
                const float nextFc = lockFreqNow
                    ? proQ_.dragStartFreqHz
                    : static_cast<float>(std::round(std::pow(10.0, proQ_.dragLogFreq)));
                const float nextG  = std::round(proQ_.dragGainDb * 10.0f) * 0.1f;
                if (std::abs(nextFc - b.freqHz) > 0.4f || std::abs(nextG - b.gainDb) > 0.04f) {
                    b.freqHz = std::clamp(nextFc, 20.0f, 20000.0f);
                    b.gainDb = std::clamp(nextG, -12.0f, 12.0f);
                    proQ_.dragMoved = true;
                    markManualEdit(true, bi);
                    ++proQ_.inspectorEpoch;
                    engine_.publishParams(config_.params);
                }
            }
        }
    } else if (proQ_.dragCandidateBand >= 0 || proQ_.draggingBand >= 0) {
        if (proQ_.dragMoved) {
            pushParamsAndSave(true);
        }
        proQ_.dragCandidateBand = -1;
        proQ_.draggingBand = -1;
        proQ_.dragMoved = false;
        proQ_.dragUsedShift = false;
        proQ_.dragLockedX = false;
    }

    // Delete/Backspace key deletes selected band (strictly guarded against active InputText!)
    if (!io.WantTextInput && !ImGui::IsAnyItemActive() && !anyPopupOpen && nodesVisible &&
        proQ_.selectedBand >= 0 && proQ_.selectedBand < p.flavorPeqCount &&
        (ImGui::IsKeyPressed(ImGuiKey_Delete, false) || ImGui::IsKeyPressed(ImGuiKey_Backspace, false))) {
        commitPendingInspectorEdit();
        if (p.flavorPeqCount > 1) {
            for (int i = proQ_.selectedBand; i + 1 < p.flavorPeqCount; ++i) {
                p.flavorPeq[i] = p.flavorPeq[i + 1];
            }
            --p.flavorPeqCount;
            p.flavorPeq[p.flavorPeqCount] = PeqBandSpec{};
            proQ_.selectedBand = std::min(proQ_.selectedBand, p.flavorPeqCount - 1);
            markManualEdit(false, proQ_.selectedBand);
            ++proQ_.inspectorEpoch;
            ++p.flavorProfileEpoch;
            pushParamsAndSave(true);
        } else {
            p.flavorPeq[0].gainDb = 0.0f;
            markManualEdit(false, 0);
            ++proQ_.inspectorEpoch;
            pushParamsAndSave(true);
        }
    }

    // ---- RENDER 3-CURVE ANALYTICAL CYTOMIC TPT SVF RESPONSE (RESPECTING PER-CURVE LEGEND VISIBILITY!) ----
    const int focusBand = (proQ_.draggingBand >= 0) ? proQ_.draggingBand
                        : ((hoveredBand >= 0) ? hoveredBand
                        : ((proQ_.hoveredRowBand >= 0 && proQ_.hoveredRowBand < p.flavorPeqCount) ? proQ_.hoveredRowBand
                                                                                                  : proQ_.selectedBand));
    const bool drawSelFill = nodesVisible && flavorRunning &&
                             (focusBand >= 0 && focusBand < p.flavorPeqCount &&
                              p.flavorPeq[focusBand].enabled && std::abs(p.flavorPeq[focusBand].gainDb) >= 0.05f);

    // Re-check flavor sum cache in case drag/edit modified a band earlier in this frame!
    const EqBankCurveKey sumKeyAfter = EqBankCurveKey::make(p.flavorPeq, p.flavorPeqCount, 1.0f, fs);
    if (!proQ_.sumCacheValid || !(proQ_.sumCacheKey == sumKeyAfter)) {
        AutoEqCalibrator::evalBankMagDbOnLogGrid(p.flavorPeq, p.flavorPeqCount, 1.0f,
                                                 kCurvePts, fs, proQ_.sumCacheDb.data());
        proQ_.sumCacheKey = sumKeyAfter;
        proQ_.sumCacheValid = true;
    }

    const PeqBandSpec dummySpec{};
    const EqFocusCurveKey focusKey = EqFocusCurveKey::make(
        drawSelFill, drawSelFill ? p.flavorPeq[focusBand] : dummySpec, fs);
    if (!proQ_.focusCacheValid || !(proQ_.focusCacheKey == focusKey)) {
        if (drawSelFill) {
            AutoEqCalibrator::evalBandMagDbOnLogGrid(p.flavorPeq[focusBand], kCurvePts, fs, proQ_.focusCacheDb.data());
        } else {
            proQ_.focusCacheDb.fill(0.0);
        }
        proQ_.focusCacheKey = focusKey;
        proQ_.focusCacheValid = true;
    }

    ImVec2 totalPts[kCurvePts];
    ImVec2 flavorPts[kCurvePts];
    ImVec2 selPts[kCurvePts];
    ImVec2 hpPts[kCurvePts];
    constexpr float kInvPts = 1.0f / static_cast<float>(kCurvePts - 1);
    for (int i = 0; i < kCurvePts; ++i) {
        const float x = plotL + (static_cast<float>(i) * kInvPts) * plotW;
        const float flvDb = p.flavorEqEnabled ? static_cast<float>(proQ_.sumCacheDb[static_cast<size_t>(i)]) : 0.0f;
        const float hpDb  = hasHpComp ? static_cast<float>(proQ_.hpOverlayCacheDb[static_cast<size_t>(i)]) : 0.0f;
        const float totDb = flvDb + hpDb;
        // ALL curves projected unclamped inside strict plot clip rect -> zero fake flat shelves when zoomed!
        totalPts[i]  = ImVec2(x, gainToYUnclamped(totDb));
        flavorPts[i] = ImVec2(x, gainToYUnclamped(static_cast<float>(proQ_.sumCacheDb[static_cast<size_t>(i)])));
        if (drawSelFill) {
            selPts[i] = ImVec2(x, gainToYUnclamped(static_cast<float>(proQ_.focusCacheDb[static_cast<size_t>(i)])));
        }
        if (hasHpComp) {
            hpPts[i] = ImVec2(x, gainToYUnclamped(hpDb));
        }
    }

    auto drawDashedPolyline = [](ImDrawList* drawList, const ImVec2* pts, int n,
                                 ImU32 col, float thickness, float dashLen, float gapLen) {
        if (!pts || n < 2 || dashLen <= 0.5f || gapLen <= 0.5f) return;
        ImVec2 seg[24];
        int cnt = 0;
        bool drawing = true;
        float rem = dashLen;
        auto flush = [&]() {
            if (cnt >= 2) drawList->AddPolyline(seg, cnt, col, thickness, 0);
            cnt = 0;
        };
        seg[cnt++] = pts[0];
        for (int i = 0; i + 1 < n; ++i) {
            const ImVec2 a = pts[i], b = pts[i + 1];
            const float len = std::hypot(b.x - a.x, b.y - a.y);
            if (len < 1e-4f) continue;
            float pos = 0.0f;
            while (pos < len - 1e-4f) {
                const float step = std::min(rem, len - pos);
                pos += step;
                const float t = pos / len;
                const ImVec2 pt(a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t);
                if (drawing) {
                    if (cnt == 24) {
                        const ImVec2 last = seg[cnt - 1];
                        flush();
                        seg[cnt++] = last;
                    }
                    if (cnt == 0 || std::hypot(pt.x - seg[cnt - 1].x, pt.y - seg[cnt - 1].y) > 0.05f) {
                        seg[cnt++] = pt;
                    }
                }
                rem -= step;
                if (rem <= 1e-3f) {
                    if (drawing) flush();
                    drawing = !drawing;
                    rem = drawing ? dashLen : gapLen;
                    if (drawing) { cnt = 0; seg[cnt++] = pt; }
                }
            }
        }
        if (drawing) flush();
    };

    // 3-Curve Strict Inner Plot Clip (prevents any curve overshooting ticks or bottom axis when zoomed!)
    dl->PushClipRect(ImVec2(plotL, plotT), ImVec2(plotR, plotB), true);
    const ImDrawListFlags prevDlFlags = dl->Flags;

    // Layer A: Individual focused band translucent fill ONLY (zero stroke collision with #B298FF!)
    if (drawSelFill) {
        dl->Flags &= ~ImDrawListFlags_AntiAliasedFill;
        for (int i = 0; i < kCurvePts - 1; ++i) {
            dl->AddQuadFilled(selPts[i], selPts[i + 1], ImVec2(selPts[i + 1].x, midY), ImVec2(selPts[i].x, midY),
                              IM_COL32(167, 139, 250, 28));
        }
        dl->Flags = prevDlFlags;
        if (!multiCurve) {
            dl->AddPolyline(selPts, kCurvePts, IM_COL32(167, 139, 250, 125), dp(1.3f), 0);
        }
    }

    // Layer B & C: Component curves (drawn ONLY when distinct from Total Curve & not hidden via legend!)
    if (multiCurve) {
        if (!proQ_.hideHpCurve) {
            drawDashedPolyline(dl, hpPts, kCurvePts, colHpDash, dp(1.55f), dp(6.0f), dp(4.5f));
        }
        if (!proQ_.hideFlavorCurve) {
            dl->AddPolyline(flavorPts, kCurvePts, colFlvLine, dp(1.65f), 0);
        }
    }

    // Layer D (HERO): Total Composite EQ Curve (hidden cleanly if user clicked Total in legend!)
    const bool drawTotalLine = !hasLegend || !proQ_.hideTotalCurve;
    if (drawTotalLine) {
        if (anyEqRunning) {
            dl->Flags &= ~ImDrawListFlags_AntiAliasedFill;
            for (int i = 0; i < kCurvePts - 1; ++i) {
                dl->AddQuadFilled(totalPts[i], totalPts[i + 1], ImVec2(totalPts[i + 1].x, midY), ImVec2(totalPts[i].x, midY),
                                  IM_COL32(38, 216, 246, 34));
            }
            dl->Flags = prevDlFlags;
            dl->AddPolyline(totalPts, kCurvePts, kColCyan, dp(2.6f), 0);
        } else {
            dl->AddPolyline(totalPts, kCurvePts, colTotDim, dp(1.9f), 0);
        }
    }
    dl->PopClipRect();

    // Node & Legend Clip (slightly padded around plot frame so circular node handles never get shaved!)
    dl->PushClipRect(ImVec2(plotL - dp(12.0f), plotT - dp(12.0f)), ImVec2(plotR + dp(12.0f), plotB + dp(12.0f)), true);

    // Interactive circular control handles (hidden when Manual/Preset curve is toggled off in legend!)
    auto drawNodeHandle = [&](int i) {
        const auto& b = p.flavorPeq[i];
        const ImVec2 nc(freqToX(b.freqHz), gainToY(b.gainDb));
        const bool isClippedHi = (b.gainDb > curMaxDb + 0.05f);
        const bool isClippedLo = (b.gainDb < -curMaxDb - 0.05f);
        const bool isSel = (i == proQ_.selectedBand);
        const bool isHov = (i == hoveredBand || i == proQ_.draggingBand || i == proQ_.hoveredRowBand);
        const bool nodeLive = flavorRunning && b.enabled;
        const bool nonZero = nodeLive && (std::abs(b.gainDb) >= 0.05f);
        const float r = isSel ? dp(11.5f) : (isHov ? dp(10.6f) : dp(9.5f));
        const ImU32 accentRim = hpLayerActive ? colFlvLine : kColCyan;
        const ImU32 accentBright = hpLayerActive ? IM_COL32(210, 192, 255, 255) : kColCyanBright;

        if (isSel || isHov) {
            dl->AddCircleFilled(nc, r + dp(5.0f),
                                !nodeLive ? IM_COL32(150, 165, 190, 22)
                                          : (isSel ? ((accentRim & 0x00FFFFFFu) | (52u << 24)) : IM_COL32(255, 255, 255, 28)), 24);
        }
        const ImU32 fillCol = !nodeLive ? IM_COL32(14, 18, 28, 175)
                                        : (isSel ? IM_COL32(22, 38, 64, 245)
                                                 : (nonZero ? IM_COL32(18, 28, 50, 238) : IM_COL32(18, 24, 38, 220)));
        const ImU32 rimCol  = !nodeLive ? IM_COL32(110, 124, 148, 130)
                                        : (isSel ? accentBright
                                                 : (nonZero ? accentRim : IM_COL32(142, 160, 190, 185)));
        dl->AddCircleFilled(nc, r, fillCol, 24);
        dl->AddCircle(nc, r, rimCol, 24, isSel ? dp(2.0f) : dp(1.4f));
        if (isClippedHi || isClippedLo) {
            const float dy = isClippedHi ? -(r + dp(3.0f)) : (r + dp(3.0f));
            DrawVectorIcon(dl, isClippedHi ? VectorIcon::ChevronUp : VectorIcon::ChevronDown,
                           ImVec2(nc.x, nc.y + dy), dp(3.5f), kColAmber, dpiScale_);
        }

        ImGui::PushFont(fonts_.mono ? fonts_.mono : fonts_.regular, typo::kNodeBadge);
        char nBuf[8];
        std::snprintf(nBuf, sizeof(nBuf), "%d", i + 1);
        const ImVec2 nts = ImGui::CalcTextSize(nBuf);
        dl->AddText(ImVec2(nc.x - nts.x * 0.5f, nc.y - nts.y * 0.5f),
                    !nodeLive ? IM_COL32(115, 128, 150, 165)
                              : (isSel ? accentBright : (nonZero ? kColTextPrimary : kColTextSecondary)), nBuf);
        ImGui::PopFont();
    };
    if (nodesVisible) {
        for (int i = 0; i < p.flavorPeqCount; ++i) {
            if (i != proQ_.selectedBand) drawNodeHandle(i);
        }
        if (proQ_.selectedBand >= 0 && proQ_.selectedBand < p.flavorPeqCount) {
            drawNodeHandle(proQ_.selectedBand);
        }
    }

    // Interactive Bottom-Right Legend Chip (per-item hover dims ONLY hovered item; click toggles curve visibility!)
    if (hasLegend) {
        ImGui::PushFont(fonts_.regular, typo::kAxisTick);
        // Only fade entire chip during active node dragging near the chip so normal clicks never fight fade!
        bool dragNearChip = false;
        if (proQ_.draggingBand >= 0 && proQ_.draggingBand < p.flavorPeqCount) {
            const ImVec2 pad0(legChipP0.x - dp(14.0f), legChipP0.y - dp(14.0f));
            const ImVec2 pad1(legChipP1.x + dp(14.0f), legChipP1.y + dp(14.0f));
            const ImVec2 dnc(freqToX(p.flavorPeq[proQ_.draggingBand].freqHz),
                             gainToY(p.flavorPeq[proQ_.draggingBand].gainDb));
            dragNearChip = (mp.x >= pad0.x && mp.x <= pad1.x && mp.y >= pad0.y && mp.y <= pad1.y) ||
                           (dnc.x >= pad0.x && dnc.x <= pad1.x && dnc.y >= pad0.y && dnc.y <= pad1.y);
        }
        const float chipAlpha = dragNearChip ? 0.22f : 1.0f;
        auto scaleAlpha = [&](ImU32 c) -> ImU32 {
            const uint32_t a = static_cast<uint32_t>(std::round(((c >> 24) & 0xFFu) * chipAlpha));
            return (c & 0x00FFFFFFu) | (a << 24);
        };

        dl->AddRectFilled(legChipP0, legChipP1, scaleAlpha(IM_COL32(11, 15, 25, 214)), dp(6.0f));
        dl->AddRect(legChipP0, legChipP1, scaleAlpha(IM_COL32(148, 174, 212, 66)), dp(6.0f), 0, 1.0f);

        const float sy = (legChipP0.y + legChipP1.y) * 0.5f;
        const float ty = sy - legTextH * 0.5f;
        for (int k = 0; k < legCnt; ++k) {
            const bool isHidden = *legItems[k].hiddenPtr;
            const bool isHovItem = (legendHoveredIdx == k);

            if (isHovItem) {
                dl->AddRectFilled(legItemP0[k], legItemP1[k],
                                  scaleAlpha(isHidden ? IM_COL32(255, 255, 255, 22) : IM_COL32(255, 255, 255, 14)),
                                  dp(4.0f));
            }

            // Per-item visual state:
            //  - Visible & idle: vivid curve color
            //  - Visible & hovered: ONLY this item turns grey (previewing hide!)
            //  - Hidden & idle: ONLY this item stays grey
            //  - Hidden & hovered: slightly lifted slate-grey (signals click to restore)
            ImU32 swCol = legItems[k].col;
            ImU32 txCol = IM_COL32(228, 236, 248, 238);
            if (!isHidden && isHovItem) {
                swCol = IM_COL32(118, 132, 154, 152);
                txCol = IM_COL32(138, 150, 170, 168);
            } else if (isHidden && !isHovItem) {
                swCol = IM_COL32(102, 114, 134, 128);
                txCol = IM_COL32(118, 130, 150, 142);
            } else if (isHidden && isHovItem) {
                swCol = IM_COL32(156, 170, 192, 198);
                txCol = IM_COL32(184, 196, 216, 218);
            }
            swCol = scaleAlpha(swCol);
            txCol = scaleAlpha(txCol);

            const float sx = legItemP0[k].x + legItemPadX;
            if (legItems[k].dashed) {
                dl->AddLine(ImVec2(sx, sy), ImVec2(sx + dp(5.5f), sy), swCol, legItems[k].lw);
                dl->AddLine(ImVec2(sx + dp(8.5f), sy), ImVec2(sx + legSwW, sy), swCol, legItems[k].lw);
            } else {
                dl->AddLine(ImVec2(sx, sy), ImVec2(sx + legSwW, sy), swCol, legItems[k].lw);
            }
            dl->AddText(ImVec2(sx + legSwW + legSwGap, ty), txCol, legItems[k].txt);
        }
        ImGui::PopFont();
    }

    // Translucent Toast Overlay Chip inside Pro-Q canvas (bottom-left) so save/clear/cancel toasts are clearly visible!
    if (hpUi_.toastTimerSec > 0.0f && !hpUi_.toastText.empty()) {
        ImGui::PushFont(fonts_.regular, typo::kCaptionTight);
        const float fadeT = std::clamp(hpUi_.toastTimerSec / 0.45f, 0.0f, 1.0f);
        const float maxToastW = std::max(dp(120.0f), plotW * 0.55f);
        const std::string tDisp = TruncateUtf8ToWidth(hpUi_.toastText, maxToastW - dp(20.0f));
        const ImVec2 tts = ImGui::CalcTextSize(tDisp.c_str());
        const float tw = tts.x + dp(18.0f);
        const float th = tts.y + dp(8.0f);
        const ImVec2 tp0(plotL + dp(8.0f), plotB - th - dp(6.0f));
        const ImVec2 tp1(tp0.x + tw, tp0.y + th);
        const ImU32 baseCol = hpUi_.toastCol ? hpUi_.toastCol : kColCyan;
        const uint32_t bgA = static_cast<uint32_t>(std::round(220.0f * fadeT));
        const uint32_t bdA = static_cast<uint32_t>(std::round(150.0f * fadeT));
        const uint32_t txA = static_cast<uint32_t>(std::round(245.0f * fadeT));
        dl->AddRectFilled(tp0, tp1, IM_COL32(10, 16, 28, bgA), dp(6.0f));
        dl->AddRect(tp0, tp1, (baseCol & 0x00FFFFFFu) | (bdA << 24), dp(6.0f), 0, 1.1f);
        dl->AddText(ImVec2(tp0.x + dp(9.0f), tp0.y + dp(4.0f)), (baseCol & 0x00FFFFFFu) | (txA << 24), tDisp.c_str());
        ImGui::PopFont();
    }
    dl->PopClipRect();

    // Floating live readout pill right above hovered/dragged node
    const int tipBand = (proQ_.draggingBand >= 0) ? proQ_.draggingBand : hoveredBand;
    if (tipBand >= 0 && tipBand < p.flavorPeqCount && !anyPopupOpen) {
        const auto& b = p.flavorPeq[tipBand];
        const ImVec2 nc(freqToX(b.freqHz), gainToY(b.gainDb));
        const char* tStr = (b.type == 1) ? "LS" : ((b.type == 2) ? "HS" : "PK");
        char tipBuf[64];
        if (b.freqHz >= 1000.0f) {
            std::snprintf(tipBuf, sizeof(tipBuf), "#%d %s · %.2f kHz · %+.1f dB · Q %.2f",
                          tipBand + 1, tStr, b.freqHz * 0.001f, b.gainDb, b.q);
        } else {
            std::snprintf(tipBuf, sizeof(tipBuf), "#%d %s · %.0f Hz · %+.1f dB · Q %.2f",
                          tipBand + 1, tStr, b.freqHz, b.gainDb, b.q);
        }
        ImGui::PushFont(fonts_.mono ? fonts_.mono : fonts_.regular, typo::kCaptionTight);
        const ImVec2 tts = ImGui::CalcTextSize(tipBuf);
        const float bw = tts.x + dp(16.0f);
        const float bh = tts.y + dp(8.0f);
        const float bx = std::clamp(nc.x - bw * 0.5f, plotL, std::max(plotL, plotR - bw));
        float by = nc.y - dp(16.0f) - bh;
        if (by < plotT) by = nc.y + dp(16.0f);
        const ImU32 tipBorder = hpLayerActive ? IM_COL32(178, 152, 255, 185) : IM_COL32(38, 216, 246, 175);
        const ImU32 tipText   = hpLayerActive ? IM_COL32(212, 196, 255, 255) : kColCyanBright;
        dl->AddRectFilled(ImVec2(bx, by), ImVec2(bx + bw, by + bh), IM_COL32(10, 16, 28, 240), dp(6.0f));
        dl->AddRect(ImVec2(bx, by), ImVec2(bx + bw, by + bh), tipBorder, dp(6.0f));
        dl->AddText(ImVec2(bx + dp(8.0f), by + dp(4.0f)), tipText, tipBuf);
        ImGui::PopFont();
    }

    // Top-left gesture legend & top-right unified combined Auto-Preamp status pill
    const char* legendTxt = (plotW < dp(820.0f))
        ? "拖点调频/增益 · 滚轮调 Q/缩放 · 双击加点"
        : "拖圆点调频点/增益 · 滚轮调 Q（空白滚轮缩放纵轴）· 双击加点 · 右键更多";
    ImGui::PushFont(fonts_.regular, (plotW < dp(820.0f)) ? typo::kLegendCompact : typo::kCaption);
    const float legendW = ImGui::CalcTextSize(legendTxt).x;
    dl->AddText(ImVec2(plotL, p0.y + dp(8.0f)), IM_COL32(154, 170, 196, 225), legendTxt);
    ImGui::PopFont();

    ImGui::PushFont(fonts_.regular, (plotW < dp(820.0f)) ? typo::kLegendCompact : typo::kCaption);
    const float maxPillTotalW = (preDivX - dp(10.0f)) - (plotL + legendW + dp(10.0f));
    if (maxPillTotalW >= dp(96.0f)) {
        std::string pillMsg;
        ImU32 pillCol = kColTextMuted;
        std::string flvName;
        if (gameEqOverlayActive_ && lastGameDecision_.effectiveGameEqId > 0) {
            flvName = std::string("游戏自动: ") + eq_presets::get(static_cast<EqPresetId>(lastGameDecision_.effectiveGameEqId)).shortLabel;
        } else if (sp.activeCustomEqSlot >= 0 && sp.activeCustomEqSlot < 3) {
            const auto& sl = config_.userEqSlots[static_cast<size_t>(sp.activeCustomEqSlot)];
            flvName = sl.name.empty() ? ("调音 " + std::to_string(sp.activeCustomEqSlot + 1)) : sl.name;
        } else if (sp.flavorPresetId != EqPresetId::None) {
            flvName = eq_presets::get(sp.flavorPresetId).shortLabel;
        } else if (sp.flavorManualModified) {
            flvName = "手动微调";
        }
        if (sp.flavorManualModified && sp.flavorPresetId != EqPresetId::None && !gameEqOverlayActive_) {
            flvName += "(微调)";
        }

        if (anyEqRunning) {
            float autoLoudDb = 0.0f, totalPreDb = 0.0f;
            getCachedCombinedEqPreampBreakdown(fs, flavorRunning, hpRunning, autoLoudDb, totalPreDb);
            if (std::abs(autoLoudDb) < 0.05f) autoLoudDb = 0.0f;
            const float userPre = std::isfinite(p.flavorUserPreampDb) ? p.flavorUserPreampDb : 0.0f;
            char gBuf[72];
            if (std::abs(userPre) >= 0.05f) {
                std::snprintf(gBuf, sizeof(gBuf), "等响 %+.1f · Pre %+.1f dB", autoLoudDb, userPre);
            } else {
                std::snprintf(gBuf, sizeof(gBuf), "自动等响 %+.1f dB", autoLoudDb);
            }
            std::string prefix;
            if (hpRunning && flavorRunning && !flvName.empty())      prefix = "耳机 + " + flvName;
            else if (hpRunning && flavorRunning && flavorCurveNonFlat) prefix = "耳机 + 自调";
            else if (hpRunning)                                       prefix = "耳机校准";
            else if (!flvName.empty())                                prefix = flvName;
            else                                                      prefix = ConfigStore::sceneDisplayName(activeSceneSlot());
            std::string fullMsg = prefix + " · " + gBuf;
            pillMsg = TruncateUtf8ToWidth(fullMsg, maxPillTotalW - dp(22.0f));
            pillCol = kColCyan;
        } else if (!masterOn && (hpLayerActive || p.flavorEqEnabled)) {
            pillMsg = TruncateUtf8ToWidth("均衡器已关闭（原声直通）", maxPillTotalW - dp(22.0f));
            pillCol = kColTextMuted;
        } else if (hpPausedBySpatial && masterOn) {
            pillMsg = TruncateUtf8ToWidth("原声模式 · 耳机校准已暂停", maxPillTotalW - dp(22.0f));
            pillCol = kColAmber;
        } else {
            std::string fullMsg = (flvName.empty() ? std::string(ConfigStore::sceneDisplayName(activeSceneSlot())) : flvName) + " · 已关闭";
            pillMsg = TruncateUtf8ToWidth(fullMsg, maxPillTotalW - dp(22.0f));
            pillCol = kColTextMuted;
        }
        const float pillW = ImGui::CalcTextSize(pillMsg.c_str()).x + dp(22.0f);
        DrawStatusPill(dl, ImVec2(preDivX - pillW - dp(10.0f), p0.y + dp(6.0f)), pillMsg.c_str(), pillCol, dpiScale_);
    }
    ImGui::PopFont();

    // ---- VERTICAL PREAMP STRIP INSIDE RIGHT EDGE OF CANVAS (ALIGNED 1:1 WITH +12..0..-12 dB GRID!) ----
    {
        dl->AddLine(ImVec2(preDivX, p0.y + dp(8.0f)), ImVec2(preDivX, p1.y - dp(8.0f)), kColHairlineMid, 1.0f);
        const float preCx = preDivX + preColW * 0.5f;
        const bool preNonZero = (std::abs(p.flavorUserPreampDb) >= 0.05f);

        // Top "Preamp" label (double-click resets cleanly to 0.0 dB)
        ImGui::PushFont(fonts_.regular, typo::kCaption);
        const char* preHdr = "Preamp";
        const ImVec2 preTs = ImGui::CalcTextSize(preHdr);
        const ImVec2 preHdrPos(preCx - preTs.x * 0.5f, p0.y + dp(10.0f));
        dl->AddText(preHdrPos, preNonZero ? kColCyanBright : kColTextSecondary, preHdr);
        ImGui::SetCursorScreenPos(ImVec2(preDivX + dp(4.0f), p0.y + dp(4.0f)));
        ImGui::InvisibleButton("##proq_pre_hdr", ImVec2(preColW - dp(8.0f), dp(26.0f)));
        if (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
            if (preNonZero) {
                p.flavorUserPreampDb = 0.0f;
                FormatPreampText(0.0f, flavorPreampBuf_, sizeof(flavorPreampBuf_));
                flavorPreampInputActive_ = false;
                ++flavorPreampEpoch_;
                activeSceneProfileMut().flavorManualModified = true;
                pushParamsAndSave(true);
            }
        }
        ImGui::PopFont();

        // Subtle miniature reference ticks aligned with the Preamp slider's own +12..0..-12 dB travel!
        for (float tDb : { +12.0f, +6.0f, 0.0f, -6.0f, -12.0f }) {
            const float ty = midY - (tDb / 12.0f) * (plotH * 0.5f);
            const float halfT = (tDb == 0.0f) ? dp(10.0f) : dp(5.0f);
            const ImU32 tc = (tDb == 0.0f) ? IM_COL32(255, 255, 255, 52) : IM_COL32(255, 255, 255, 24);
            dl->AddLine(ImVec2(preCx - halfT - dp(6.0f), ty), ImVec2(preCx - dp(6.0f), ty), tc, 1.0f);
            dl->AddLine(ImVec2(preCx + dp(6.0f), ty), ImVec2(preCx + halfT + dp(6.0f), ty), tc, 1.0f);
        }

        // Vertical bipolar slider: padY = round(11*s) so trackTop == plotT (+12 dB) & trackBot == plotB (-12 dB)!
        const float vPadY = std::round(11.0f * dpiScale_);
        const float vSlW  = dp(36.0f);
        const float vSlH  = plotH + vPadY * 2.0f;
        ImGui::SetCursorScreenPos(ImVec2(preCx - vSlW * 0.5f, plotT - vPadY));
        float preSlVal = p.flavorUserPreampDb;
        const bool vChanged = DolbyVSlider("##proq_pre_vsl", ImVec2(vSlW, vSlH), &preSlVal, -12.0f, 12.0f, 0.0f,
                                           dpiScale_, /*step=*/0.1f);
        const bool vReleased = ImGui::IsItemDeactivatedAfterEdit();
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
            DolbyTooltip("双击归零 0.0 dB", dpiScale_);
        }
        if (vChanged) {
            float v = std::round(preSlVal * 10.0f) * 0.1f;
            if (std::abs(v) < 0.05f) v = 0.0f;
            p.flavorUserPreampDb = std::clamp(v, -12.0f, 12.0f);
            FormatPreampText(p.flavorUserPreampDb, flavorPreampBuf_, sizeof(flavorPreampBuf_));
            flavorPreampInputActive_ = false;
            ++flavorPreampEpoch_;
            activeSceneProfileMut().flavorManualModified = true;
            if (std::abs(p.flavorUserPreampDb) >= 0.05f) {
                p.flavorEqEnabled = true;
                p.eqMasterBypass = false;
            }
            if (gameEqOverlayActive_) {
                gameEqOverlayActive_ = false;
                gamePresetResolver_.notifyUserManualEqChange(appMonotonicMs());
            }
            syncActiveParamsToCurrentScene();
            engine_.publishParams(config_.params);
        }
        if (vReleased) {
            pushParamsAndSave(true);
        }

        // Compact exact numeric input box directly below vertical slider (inside p0..p1 footer gutter!)
        ImGui::PushFont(fonts_.regular, typo::kAxisTick);
        const float unitW = ImGui::CalcTextSize("dB").x;
        ImGui::PopFont();
        const float estCapW = std::round(4.0f * dpiScale_) * 2.0f + std::round(49.0f * dpiScale_) +
                              std::round(3.0f * dpiScale_) + unitW;
        const float boxCapH = std::round(27.0f * dpiScale_);
        const float boxY = std::min(p1.y - boxCapH - dp(4.0f), plotB + dp(5.0f));
        ImGui::SetCursorScreenPos(ImVec2(preCx - estCapW * 0.5f, boxY));
        bool preActive = false;
        ImGui::PushID(flavorPreampEpoch_);
        if (DolbyPreampBox("##proq_pre_box", &p.flavorUserPreampDb, -12.0f, 12.0f,
                           flavorPreampBuf_, sizeof(flavorPreampBuf_), flavorPreampEpoch_,
                           fonts_.mono, dpiScale_, &preActive, nullptr,
                           /*showLabel=*/false, /*compact=*/true)) {
            activeSceneProfileMut().flavorManualModified = true;
            if (std::abs(p.flavorUserPreampDb) >= 0.05f) {
                p.flavorEqEnabled = true;
                p.eqMasterBypass = false;
            }
            if (gameEqOverlayActive_) {
                gameEqOverlayActive_ = false;
                gamePresetResolver_.notifyUserManualEqChange(appMonotonicMs());
            }
            pushParamsAndSave(true);
        }
        ImGui::PopID();
        flavorPreampInputActive_ = preActive;
    }

    // ---- VERTICAL QUICK PRESET COLUMN ON RIGHT SIDE OF CANVAS (NO BeginChild -> SAME POPUP ID STACK!) ----
    {
        static constexpr EqPresetId kQuickIds[6] = {
            EqPresetId::MusicPop,
            EqPresetId::MusicVocalAcg,
            EqPresetId::MusicRockEdm,
            EqPresetId::MovieCinema,
            EqPresetId::GameCs2,
            EqPresetId::GameValorant
        };
        const EqPresetId curActiveId =
            (masterOn && p.flavorEqEnabled && !sp.flavorManualModified && sp.activeCustomEqSlot < 0)
                ? (gameEqOverlayActive_ && lastGameDecision_.effectiveGameEqId > 0
                       ? static_cast<EqPresetId>(lastGameDecision_.effectiveGameEqId)
                       : sp.flavorPresetId)
                : EqPresetId::None;
        const bool nonQuickActive = (curActiveId != EqPresetId::None) &&
                                    std::none_of(std::begin(kQuickIds), std::end(kQuickIds),
                                                 [&](EqPresetId q) { return q == curActiveId; });

        const float presetColX = padX + canvasW + presetGap;
        const ImVec2 winScrP0 = ImGui::GetWindowPos();
        const ImVec2 colP0(winScrP0.x + presetColX, winScrP0.y + canvasY);
        const ImVec2 colP1(colP0.x + presetColW, colP0.y + canvasH);
        ImVec2 libBtnP1(colP1.x, colP1.y);

        const ImU32 presetAccent = hpLayerActive ? IM_COL32(178, 152, 255, 255) : kColCyan;

        if (canvasH >= dp(280.0f)) {
            // Spacious glass-framed column (1320x840+): header + capped buttons + hairline + bottom [预设库 >]
            dl->AddRectFilled(colP0, colP1, IM_COL32(11, 15, 25, 205), dp(10.0f));
            dl->AddRect(colP0, colP1, kColHairlineMid, dp(10.0f), 0, 1.0f);

            const float padIn = dp(7.0f);
            const float btnW = presetColW - padIn * 2.0f;
            const float hdrColH = dp(22.0f);
            const float pGap = dp(5.0f);
            const float divZone = dp(10.0f);
            const float innerH = canvasH - padIn * 2.0f;
            const float availBtnH = std::max(dp(140.0f), innerH - hdrColH - divZone - 5.0f * pGap);
            const float btnH = std::clamp(std::floor(availBtnH / 7.0f), dp(26.0f), dp(38.0f));

            ImGui::PushFont(fonts_.regular, typo::kCaption);
            const char* colHdr = "快捷预设";
            const ImVec2 hts = ImGui::CalcTextSize(colHdr);
            dl->AddText(ImVec2(colP0.x + (presetColW - hts.x) * 0.5f,
                               colP0.y + padIn + (hdrColH - hts.y) * 0.5f),
                        kColTextSecondary, colHdr);
            ImGui::PopFont();

            ImGui::PushFont(fonts_.regular, narrowTopBar ? typo::kCaption : typo::kBody);
            float curY = canvasY + padIn + hdrColH;
            for (int i = 0; i < 6; ++i) {
                const auto& def = eq_presets::get(kQuickIds[i]);
                const bool isSel = (curActiveId == kQuickIds[i]);
                char pid[48];
                std::snprintf(pid, sizeof(pid), "%s##proq_qp_%d", def.shortLabel, i);
                ImGui::SetCursorPos(ImVec2(presetColX + padIn, curY));
                if (DolbyOutlineButton(pid, ImVec2(btnW, btnH), dpiScale_, isSel, presetAccent)) {
                    toggleOrApplySceneFlavorPreset(kQuickIds[i]);
                }
                curY += btnH + pGap;
            }

            const float libY = canvasY + canvasH - padIn - btnH;
            const float divY = winScrP0.y + 0.5f * ((curY - pGap) + libY);
            dl->AddLine(ImVec2(colP0.x + padIn + dp(2.0f), divY),
                        ImVec2(colP1.x - padIn - dp(2.0f), divY), kColHairlineMid, 1.0f);

            ImGui::SetCursorPos(ImVec2(presetColX + padIn, libY));
            libBtnP1 = ImVec2(colP0.x + padIn + btnW, winScrP0.y + libY + btnH);
            if (DolbyOutlineButton("预设库 >##proq_presets", ImVec2(btnW, btnH), dpiScale_, nonQuickActive, presetAccent)) {
                ImGui::OpenPopup("##proq_preset_menu");
            }
            ImGui::PopFont();
        } else {
            // Compact viewport (1020x670 / 125% DPI / banner active): exact 0.0px top-to-bottom snapped 7 slots!
            const float pGap = (canvasH < dp(200.0f)) ? dp(3.0f) : dp(4.0f);
            const float totalBtnH = std::max(dp(126.0f), canvasH - 6.0f * pGap);
            const float fontSz = (canvasH < dp(200.0f)) ? typo::kCaptionTight : typo::kCaption;
            ImGui::PushFont(fonts_.regular, fontSz);

            float yAcc = 0.0f;
            for (int i = 0; i < 7; ++i) {
                const float nextY = (i == 6) ? canvasH : std::round((totalBtnH * static_cast<float>(i + 1) / 7.0f) + static_cast<float>(i) * pGap);
                const float slotTop = canvasY + yAcc;
                const float slotH = std::max(dp(18.0f), nextY - yAcc);
                ImGui::SetCursorPos(ImVec2(presetColX, slotTop));
                if (i < 6) {
                    const auto& def = eq_presets::get(kQuickIds[i]);
                    const bool isSel = (curActiveId == kQuickIds[i]);
                    char pid[48];
                    std::snprintf(pid, sizeof(pid), "%s##proq_qp_%d", def.shortLabel, i);
                    if (DolbyOutlineButton(pid, ImVec2(presetColW, slotH), dpiScale_, isSel, presetAccent)) {
                        toggleOrApplySceneFlavorPreset(kQuickIds[i]);
                    }
                } else {
                    libBtnP1 = ImVec2(colP0.x + presetColW, winScrP0.y + slotTop + slotH);
                    if (DolbyOutlineButton("预设库 >##proq_presets", ImVec2(presetColW, slotH), dpiScale_, nonQuickActive, presetAccent)) {
                        ImGui::OpenPopup("##proq_preset_menu");
                    }
                }
                yAcc = nextY + pGap;
            }
            ImGui::PopFont();
        }

        // Right-anchored Preset Picker Popup (stays cleanly inside right edge of window!)
        ImGui::SetNextWindowPos(ImVec2(libBtnP1.x, libBtnP1.y + dp(4.0f)), ImGuiCond_Appearing, ImVec2(1.0f, 0.0f));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(dp(10.0f), dp(8.0f)));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, dp(8.0f));
        ImGui::PushStyleColor(ImGuiCol_PopupBg, ImVec4(0.075f, 0.098f, 0.150f, 0.985f));
        ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0.149f, 0.847f, 0.965f, 0.45f));
        if (ImGui::BeginPopup("##proq_preset_menu")) {
            ImGui::PushFont(fonts_.regular, typo::kBody);
            const char* clrPreLbl = (hpBound && !isHt) ? "清空风格均衡（保留耳机校准）" : "关闭风格均衡 (原声平坦)";
            if (ImGui::MenuItem(clrPreLbl, nullptr, !p.flavorEqEnabled)) {
                applySceneFlavorPreset(EqPresetId::None, true, true);
            }
            ImGui::Separator();
            if (ImGui::BeginMenu("音乐曲风")) {
                for (int id = static_cast<int>(EqPresetId::MusicPop); id <= static_cast<int>(EqPresetId::MusicLateNight); ++id) {
                    const auto pid = static_cast<EqPresetId>(id);
                    const auto& def = eq_presets::get(pid);
                    if (ImGui::MenuItem(def.fullLabel, nullptr, p.flavorEqEnabled && sp.flavorPresetId == pid)) {
                        applySceneFlavorPreset(pid, true, true);
                    }
                }
                ImGui::EndMenu();
            }
            if (ImGui::BeginMenu("电影 / 影院")) {
                for (int id = static_cast<int>(EqPresetId::MovieCinema); id <= static_cast<int>(EqPresetId::MovieLateNight); ++id) {
                    const auto pid = static_cast<EqPresetId>(id);
                    const auto& def = eq_presets::get(pid);
                    if (ImGui::MenuItem(def.fullLabel, nullptr, p.flavorEqEnabled && sp.flavorPresetId == pid)) {
                        applySceneFlavorPreset(pid, true, true);
                    }
                }
                ImGui::EndMenu();
            }
            if (ImGui::BeginMenu("热门游戏听声辨位")) {
                for (int id = static_cast<int>(EqPresetId::GameCs2); id <= static_cast<int>(EqPresetId::GameMoba); ++id) {
                    const auto pid = static_cast<EqPresetId>(id);
                    const auto& def = eq_presets::get(pid);
                    if (ImGui::MenuItem(def.fullLabel, nullptr, p.flavorEqEnabled && sp.flavorPresetId == pid)) {
                        applySceneFlavorPreset(pid, true, true);
                    }
                }
                ImGui::EndMenu();
            }
            ImGui::Separator();
            for (int s = 0; s < 3; ++s) {
                const auto& slot = config_.userEqSlots[static_cast<size_t>(s)];
                const std::string lbl = (slot.name.empty() ? ("调音 " + std::to_string(s + 1)) : slot.name) +
                                        (slot.hasData ? "" : " (空)");
                if (ImGui::MenuItem(lbl.c_str(), nullptr, p.flavorEqEnabled && sp.activeCustomEqSlot == s, slot.hasData)) {
                    applyUserEqSlot(s);
                }
            }
            ImGui::PopFont();
            ImGui::EndPopup();
        }
        ImGui::PopStyleColor(2);
        ImGui::PopStyleVar(2);
    }

    // Right-click node context popup
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(dp(10.0f), dp(8.0f)));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, dp(8.0f));
    ImGui::PushStyleColor(ImGuiCol_PopupBg, ImVec4(0.075f, 0.098f, 0.150f, 0.985f));
    ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0.149f, 0.847f, 0.965f, 0.45f));
    if (ImGui::BeginPopup("##proq_node_ctx")) {
        const int ci = proQ_.contextBand;
        if (ci >= 0 && ci < p.flavorPeqCount) {
            auto& cb = p.flavorPeq[ci];
            ImGui::PushFont(fonts_.regular, typo::kBody);
            ImGui::TextDisabled("频段 #%d（%.0f Hz）", ci + 1, cb.freqHz);
            ImGui::Separator();
            if (ImGui::MenuItem(cb.enabled ? "临时旁路此频段" : "重新启用此频段")) {
                cb.enabled = !cb.enabled;
                markManualEdit(false, ci);
                ++proQ_.inspectorEpoch;
                pushParamsAndSave(true);
            }
            if (ImGui::MenuItem("归零增益 (0.0 dB)")) {
                cb.gainDb = 0.0f;
                markManualEdit(false, ci);
                ++proQ_.inspectorEpoch;
                pushParamsAndSave(true);
            }
            if (ImGui::MenuItem("峰值滤波 (PK)", nullptr, cb.type == 0)) {
                if (cb.type != 0) {
                    cb.type = 0;
                    markManualEdit(false, ci);
                    ++proQ_.inspectorEpoch;
                    ++p.flavorProfileEpoch;
                    pushParamsAndSave(true);
                }
            }
            if (ImGui::MenuItem("低架滤波 (LS)", nullptr, cb.type == 1)) {
                if (cb.type != 1) {
                    cb.type = 1;
                    cb.q = (cb.q > 2.0f) ? 0.71f : clampBandQForType(1, cb.q);
                    markManualEdit(false, ci);
                    ++proQ_.inspectorEpoch;
                    ++p.flavorProfileEpoch;
                    pushParamsAndSave(true);
                }
            }
            if (ImGui::MenuItem("高架滤波 (HS)", nullptr, cb.type == 2)) {
                if (cb.type != 2) {
                    cb.type = 2;
                    cb.q = (cb.q > 2.0f) ? 0.71f : clampBandQForType(2, cb.q);
                    markManualEdit(false, ci);
                    ++proQ_.inspectorEpoch;
                    ++p.flavorProfileEpoch;
                    pushParamsAndSave(true);
                }
            }
            ImGui::Separator();
            if (ImGui::MenuItem("删除此频段", nullptr, false, p.flavorPeqCount > 1)) {
                for (int i = ci; i + 1 < p.flavorPeqCount; ++i) p.flavorPeq[i] = p.flavorPeq[i + 1];
                --p.flavorPeqCount;
                p.flavorPeq[p.flavorPeqCount] = PeqBandSpec{};
                proQ_.selectedBand = std::min(proQ_.selectedBand, p.flavorPeqCount - 1);
                markManualEdit(false, proQ_.selectedBand);
                ++proQ_.inspectorEpoch;
                ++p.flavorProfileEpoch;
                pushParamsAndSave(true);
            }
            ImGui::PopFont();
        }
        ImGui::EndPopup();
    }
    ImGui::PopStyleColor(2);
    ImGui::PopStyleVar(2);

    // 3. Scrollable Multi-Row Parametric Band Table Card (all bands #1..#N visible & mouse-wheel scrollable!)
    const float tableY = canvasY + canvasH + canvasGap;
    const ImVec2 winP0 = ImGui::GetWindowPos();
    const ImVec2 tc0(winP0.x + padX, winP0.y + tableY);
    const ImVec2 tc1(tc0.x + contentW, tc0.y + tableH);
    dl->AddRectFilled(tc0, tc1, kColGlassBg, dp(10.0f));
    dl->AddRect(tc0, tc1, kColHairlineMid, dp(10.0f), 0, 1.0f);

    const float padInX = dp(12.0f);
    const float hdrH = tblHdrH;
    const bool wideTbl = (contentW >= dp(900.0f));
    const float innerW = contentW - padInX * 2.0f;
    const float scrollReserve = dp(14.0f);
    const float rowWorkW = std::max(dp(560.0f), innerW - scrollReserve);

    // Aligned responsive column geometry (shared by sticky header & every scrolled row!)
    const float colBadgeW = dp(46.0f);
    const float colTogW   = dp(36.0f);
    const float colTypeW  = dp(wideTbl ? 182.0f : 154.0f);
    const float colFreqBoxW = dp(wideTbl ? 82.0f : 70.0f);
    const float colGainBoxW = dp(wideTbl ? 78.0f : 68.0f);
    const float colQBoxW    = dp(wideTbl ? 74.0f : 64.0f);
    const float unitHzW     = dp(28.0f);
    const float unitDbW     = dp(28.0f);
    const float colZeroW    = dp(wideTbl ? 62.0f : 54.0f);
    const float colDelW     = dp(30.0f);
    const float actInnerGap = dp(6.0f);
    const float rightActW   = colZeroW + actInnerGap + colDelW;

    const float baseColsW = colBadgeW + colTogW + colTypeW + (colFreqBoxW + unitHzW) +
                            (colGainBoxW + unitDbW) + colQBoxW + rightActW;
    const float extraSp = std::max(0.0f, rowWorkW - baseColsW);
    const float colGap  = std::clamp(std::floor(extraSp / 6.5f), dp(6.0f), dp(26.0f));

    const float xBadge = dp(6.0f);
    const float xTog   = xBadge + colBadgeW + colGap * 0.7f;
    const float xType  = xTog + colTogW + colGap;
    const float xFreq  = xType + colTypeW + colGap;
    const float xGain  = xFreq + colFreqBoxW + unitHzW + colGap;
    const float xQ     = xGain + colGainBoxW + unitDbW + colGap;
    const float xZero  = std::max(xQ + colQBoxW + dp(8.0f), rowWorkW - rightActW - dp(4.0f));
    const float xDel   = xZero + colZeroW + actInnerGap;

    // ---- STICKY TABLE HEADER BAR ----
    {
        const float hdrMidY = tableY + hdrH * 0.5f;
        ImGui::PushFont(fonts_.regular, typo::kCaption);
        const float txtY = winP0.y + hdrMidY - ImGui::GetTextLineHeight() * 0.5f;
        const float hdrBaseX = winP0.x + padX + padInX;
        dl->AddText(ImVec2(hdrBaseX + xBadge + dp(3.0f), txtY), kColTextMuted, "频段");
        dl->AddText(ImVec2(hdrBaseX + xTog + dp(2.0f),   txtY), kColTextMuted, "开关");
        dl->AddText(ImVec2(hdrBaseX + xType + dp(4.0f),  txtY), kColTextMuted, "滤波器类型");
        dl->AddText(ImVec2(hdrBaseX + xFreq + dp(2.0f),  txtY), kColTextMuted, "频率");
        dl->AddText(ImVec2(hdrBaseX + xGain + dp(2.0f),  txtY), kColTextMuted, "增益");
        dl->AddText(ImVec2(hdrBaseX + xQ + dp(2.0f),     txtY), kColTextMuted, "Q 值");
        ImGui::PopFont();

        // Right-aligned band count + [+ 新增频段]
        ImGui::PushFont(fonts_.regular, typo::kBody);
        const char* addLbl = wideTbl ? "+ 新增频段##proq_add" : "+ 新增##proq_add";
        const float addBtnW = ImGui::CalcTextSize(wideTbl ? "+ 新增频段" : "+ 新增").x + dp(20.0f);
        const float addBtnH = dp(28.0f);
        const float addBtnX = padX + contentW - padInX - addBtnW;
        const bool canAdd = (p.flavorPeqCount < kMaxCustomPeqBands);
        ImGui::SetCursorPos(ImVec2(addBtnX, tableY + (hdrH - addBtnH) * 0.5f));
        if (!canAdd) ImGui::BeginDisabled();
        if (DolbyOutlineButton(addLbl, ImVec2(addBtnW, addBtnH), dpiScale_, p.flavorPeqCount == 0)) {
            commitPendingInspectorEdit();
            const int idx = p.flavorPeqCount++;
            const float nf = pickSmartNewBandFreq(p.flavorPeq, idx);
            p.flavorPeq[idx] = { true, 0, nf, 0.0f, 1.41f };
            proQ_.selectedBand = idx;
            proQ_.scrollToBand = idx;
            proQ_.hideFlavorCurve = false;
            markManualEdit(false, idx);
            ++proQ_.inspectorEpoch;
            ++p.flavorProfileEpoch;
            pushParamsAndSave(true);
        }
        if (!canAdd) ImGui::EndDisabled();
        ImGui::PopFont();

        ImGui::PushFont(fonts_.mono ? fonts_.mono : fonts_.regular, typo::kCaptionTight);
        char cntBuf[24];
        std::snprintf(cntBuf, sizeof(cntBuf), "%d / %d", p.flavorPeqCount, kMaxCustomPeqBands);
        const ImVec2 cntTs = ImGui::CalcTextSize(cntBuf);
        dl->AddText(ImVec2(winP0.x + addBtnX - cntTs.x - dp(10.0f),
                           winP0.y + hdrMidY - cntTs.y * 0.5f),
                    kColTextMuted, cntBuf);
        ImGui::PopFont();

        dl->AddLine(ImVec2(tc0.x + padInX, tc0.y + hdrH),
                    ImVec2(tc1.x - padInX, tc0.y + hdrH), kColHairlineMid, 1.0f);
    }

    // ---- SCROLLABLE MULTI-ROW BAND LIST (ROW 0: MERGED HEADPHONE ROW + #1..#N MANUAL BANDS!) ----
    const float listTopY = tableY + hdrH + dp(4.0f);
    const float listH = std::max(dp(64.0f), tableH - hdrH - dp(8.0f));
    ImGui::SetCursorPos(ImVec2(padX + padInX, listTopY));
    ImGui::BeginChild("##proq_band_rows", ImVec2(innerW, listH), ImGuiChildFlags_None);
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(dp(6.0f), dp(2.0f)));

    int nextHoveredRow = -1;
    int nextActiveBand = -1;
    int nextActiveField = -1;
    int deleteRowIdx = -1;
    bool wantOpenHpSettings = false;
    bool wantCancelHp = false;

    ImDrawList* rdl = ImGui::GetWindowDrawList();
    const float fullRowW = ImGui::GetContentRegionAvail().x;
    const float rowH = tblRowH;
    const bool childHov = ImGui::IsWindowHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem);

    // Merged Row 0: Active Headphone Calibration Layer (rendered BEFORE flavorPeqCount check; never eats 10/16 slots!)
    if (hpBound && !isHt) {
        ImGui::PushID("##hp_cal_row");
        const ImVec2 rowLocalStart = ImGui::GetCursorPos();
        const ImVec2 rp0 = ImGui::GetCursorScreenPos();
        const ImVec2 rp1(rp0.x + fullRowW, rp0.y + rowH);
        const bool hpRowLive = masterOn && p.hpCalEqEnabled && !hpPausedBySpatial;
        const bool rowHov = childHov && ImGui::IsMouseHoveringRect(rp0, rp1);

        // Warm champagne-gold tint + left accent rail matching dashed gold curve identity!
        rdl->AddRectFilled(rp0, rp1,
                           IM_COL32(242, 196, 108, hpRowLive ? (rowHov ? 30 : 20) : (rowHov ? 18 : 10)), dp(7.0f));
        rdl->AddRectFilled(ImVec2(rp0.x, rp0.y + dp(4.0f)),
                           ImVec2(rp0.x + dp(3.0f), rp1.y - dp(4.0f)),
                           IM_COL32(242, 196, 108, hpRowLive ? 225 : 90), dp(1.5f));

        // 1. Headphone Vector Icon Badge (aligned with #1..#N badge column)
        {
            const float bh = dp(24.0f);
            ImGui::SetCursorPos(ImVec2(rowLocalStart.x + xBadge, rowLocalStart.y + (rowH - bh) * 0.5f));
            const ImVec2 bp0 = ImGui::GetCursorScreenPos();
            const ImVec2 bp1(bp0.x + colBadgeW, bp0.y + bh);
            if (ImGui::InvisibleButton("##hp_row_badge", ImVec2(colBadgeW, bh))) {
                wantOpenHpSettings = true;
            }
            const bool bHov = ImGui::IsItemHovered();
            rdl->AddRectFilled(bp0, bp1, IM_COL32(242, 196, 108, hpRowLive ? (bHov ? 46 : 30) : 16), dp(6.0f));
            rdl->AddRect(bp0, bp1, IM_COL32(242, 196, 108, hpRowLive ? 168 : 85), dp(6.0f));
            DrawVectorIcon(rdl, VectorIcon::Headphones,
                           ImVec2(bp0.x + colBadgeW * 0.5f, bp0.y + bh * 0.5f), dp(6.2f),
                           hpRowLive ? IM_COL32(246, 206, 126, 250) : kColTextMuted, dpiScale_);
        }

        // 2. Per-Layer Headphone Toggle (aligned with band enable switch column)
        {
            const float swW = dp(34.0f);
            const float swH = dp(19.0f);
            ImGui::SetCursorPos(ImVec2(rowLocalStart.x + xTog, rowLocalStart.y + (rowH - swH) * 0.5f));
            const ImVec2 sp0 = ImGui::GetCursorScreenPos();
            const ImVec2 sp1(sp0.x + swW, sp0.y + swH);
            if (ImGui::InvisibleButton("##hp_row_en", ImVec2(swW, swH))) {
                p.hpCalEqEnabled = !p.hpCalEqEnabled;
                if (p.hpCalEqEnabled) {
                    p.eqMasterBypass = false;
                }
                eqCaches_.combinedPreampValid = false;
                pushParamsAndSave(true);
            }
            const bool sHov = ImGui::IsItemHovered();
            const bool swVisualOn = p.hpCalEqEnabled && masterOn;
            const ImU32 sBg = swVisualOn ? IM_COL32(182, 144, 62, sHov ? 235 : 205)
                                         : (p.hpCalEqEnabled ? IM_COL32(92, 82, 60, 175)
                                                             : IM_COL32(36, 44, 62, sHov ? 220 : 185));
            const ImU32 sBd = swVisualOn ? IM_COL32(242, 196, 108, 240) : IM_COL32(115, 130, 156, 135);
            rdl->AddRectFilled(sp0, sp1, sBg, swH * 0.5f);
            rdl->AddRect(sp0, sp1, sBd, swH * 0.5f);
            const float knobR = swH * 0.5f - dp(2.5f);
            const float knobX = p.hpCalEqEnabled ? (sp1.x - knobR - dp(2.5f)) : (sp0.x + knobR + dp(2.5f));
            rdl->AddCircleFilled(ImVec2(knobX, sp0.y + swH * 0.5f), knobR,
                                 swVisualOn ? kColTextPrimary : IM_COL32(170, 182, 202, 220), 16);
        }

        // 3..6. Merged Model Name + Target/Strength/Band Summary (covers ALL 5 headphone states!)
        {
            const float summaryX = rp0.x + xType;
            const float summaryMaxW = std::max(dp(120.0f), (rp0.x + xZero - dp(10.0f)) - summaryX);
            const int pct = static_cast<int>(std::lround(config_.hpCalOptStrength * 100.0f));
            const bool isInEarLike = !config_.hpCalCustomMode &&
                                     (hpUi_.activeFormFactor == HeadphoneFormFactor::InEar ||
                                      hpUi_.activeFormFactor == HeadphoneFormFactor::Earbud);
            const char* tgtName = (config_.hpCalTargetMode == 1) ? "哈曼"
                                : ((config_.hpCalTargetMode == 2) ? "扩散场"
                                                                  : (isInEarLike ? "JM-1" : "HD 650"));

            std::string metaStr;
            char mBuf[128];
            if (hpUi_.pendingCloudGen != 0) {
                metaStr = "云端配置下载中...";
            } else if (!masterOn) {
                metaStr = "总开关已关（耳机原声）";
            } else if (!p.hpCalEqEnabled) {
                metaStr = "已临时关闭";
            } else if (hpPausedBySpatial) {
                metaStr = "仅环绕时生效 · 已暂停";
            } else if (config_.hpCalCustomMode) {
                std::snprintf(mBuf, sizeof(mBuf), "自定义导入 · %d%% · %d 段", pct, p.hpCalPeqCount);
                metaStr = mBuf;
            } else if (p.hpCalPeqCount == 0) {
                std::snprintf(mBuf, sizeof(mBuf), "%s 基准 · 原声 0 dB 对齐", tgtName);
                metaStr = mBuf;
            } else {
                std::snprintf(mBuf, sizeof(mBuf), "%s 目标 · %d%% · %d 段", tgtName, pct, p.hpCalPeqCount);
                metaStr = mBuf;
            }

            ImGui::PushFont(fonts_.bold ? fonts_.bold : fonts_.regular, wideTbl ? typo::kBody : typo::kCaption);
            const std::string hpLabel = "耳机：" + config_.hpCalSelectedName;
            const float maxNameW = std::min(summaryMaxW * 0.56f, summaryMaxW - dp(80.0f));
            const std::string dispName = TruncateUtf8ToWidth(hpLabel, std::max(dp(72.0f), maxNameW));
            const ImVec2 nts = ImGui::CalcTextSize(dispName.c_str());
            const float rcy = rp0.y + rowH * 0.5f;
            rdl->AddText(ImVec2(summaryX, rcy - nts.y * 0.5f),
                         hpRowLive ? IM_COL32(246, 220, 162, 250) : kColTextSecondary, dispName.c_str());
            ImGui::PopFont();

            const float metaX = summaryX + nts.x + dp(12.0f);
            const float metaAvailW = (summaryX + summaryMaxW) - metaX;
            if (metaAvailW >= dp(48.0f)) {
                ImGui::PushFont(fonts_.regular, typo::kCaption);
                const std::string dispMeta = TruncateUtf8ToWidth(metaStr, metaAvailW);
                const ImVec2 mts = ImGui::CalcTextSize(dispMeta.c_str());
                rdl->AddText(ImVec2(metaX, rcy - mts.y * 0.5f),
                             hpPausedBySpatial ? kColAmber : (hpRowLive ? kColTextSecondary : kColTextMuted),
                             dispMeta.c_str());
                ImGui::PopFont();
            }
        }

        // 7. Right Actions: [ 设置 ] + [ × 取消耳机 ] (exact column alignment with [归零] + [×]!)
        ImGui::PushFont(fonts_.regular, wideTbl ? typo::kBody : typo::kCaptionTight);
        const float actH = dp(28.0f);
        const float actY = rowLocalStart.y + (rowH - actH) * 0.5f;
        ImGui::SetCursorPos(ImVec2(rowLocalStart.x + xZero, actY));
        if (DolbyOutlineButton("设置##hp_row_cfg", ImVec2(colZeroW, actH), dpiScale_,
                               hpRowLive, IM_COL32(242, 196, 108, 255))) {
            wantOpenHpSettings = true;
        }
        ImGui::SetCursorPos(ImVec2(rowLocalStart.x + xDel, actY));
        if (DolbyIconButton("##hp_row_clr", VectorIcon::CloseX, ImVec2(colDelW, actH), dpiScale_)) {
            wantCancelHp = true;
        }
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
            DolbyTooltip("取消耳机", dpiScale_);
        }
        ImGui::PopFont();

        ImGui::SetCursorPos(ImVec2(rowLocalStart.x, rowLocalStart.y + rowH));
        ImGui::Dummy(ImVec2(1.0f, 0.0f));
        ImGui::PopID();
    }

    if (p.flavorPeqCount <= 0) {
        ImGui::PushFont(fonts_.regular, typo::kBody);
        ImGui::SetCursorPosY(ImGui::GetCursorPosY() + dp(12.0f));
        ImGui::TextDisabled("当前没有频段，双击画布空白处或点击右上角「+ 新增频段」添加");
        ImGui::PopFont();
    } else {
        // Harmonize custom/manual rows (#1..#N) with canvas curve identity:
        //   - Headphone calibration active -> Lavender-Violet (matches 风格/自调 violet curve; Row 0 is Gold, Total is Cyan!)
        //   - No headphone calibration     -> Classic Cyan (matches single Cyan curve!)
        const bool useVioletRow = hpLayerActive;
        const ImU32 rowAccent       = useVioletRow ? IM_COL32(178, 152, 255, 255) : kColCyan;
        const ImU32 rowAccentBright = useVioletRow ? IM_COL32(212, 196, 255, 255) : kColCyanBright;

        for (int i = 0; i < p.flavorPeqCount; ++i) {
            auto& b = p.flavorPeq[i];
            auto& rb = proQ_.rowBufs[i];
            const bool isSel = (i == proQ_.selectedBand);

            ImGui::PushID(i);
            const ImVec2 rowLocalStart = ImGui::GetCursorPos();
            const ImVec2 rp0 = ImGui::GetCursorScreenPos();
            const ImVec2 rp1(rp0.x + fullRowW, rp0.y + rowH);
            const float rcy = rp0.y + rowH * 0.5f;

            if (proQ_.scrollToBand == i) {
                ImGui::SetScrollHereY(0.5f);
                proQ_.scrollToBand = -1;
            }

            const bool rowHov = childHov && ImGui::IsMouseHoveringRect(rp0, rp1);
            if (rowHov) nextHoveredRow = i;

            // Row background wash + selected accent left rail
            if (isSel) {
                rdl->AddRectFilled(rp0, rp1, (rowAccent & 0x00FFFFFFu) | (28u << 24), dp(7.0f));
                rdl->AddRectFilled(ImVec2(rp0.x, rp0.y + dp(4.0f)),
                                   ImVec2(rp0.x + dp(3.0f), rp1.y - dp(4.0f)), rowAccent, dp(1.5f));
            } else if (rowHov) {
                rdl->AddRectFilled(rp0, rp1, IM_COL32(255, 255, 255, 13), dp(7.0f));
            }

            // 1. Clickable #N Band Badge (selects band & scrolls/focuses on canvas)
            {
                const float bh = dp(24.0f);
                ImGui::SetCursorPos(ImVec2(rowLocalStart.x + xBadge, rowLocalStart.y + (rowH - bh) * 0.5f));
                const ImVec2 bp0 = ImGui::GetCursorScreenPos();
                const ImVec2 bp1(bp0.x + colBadgeW, bp0.y + bh);
                if (ImGui::InvisibleButton("##row_sel", ImVec2(colBadgeW, bh))) {
                    if (proQ_.selectedBand != i) {
                        commitPendingInspectorEdit();
                        proQ_.selectedBand = i;
                        ++proQ_.inspectorEpoch;
                    }
                }
                const bool bHov = ImGui::IsItemHovered();
                const ImU32 bBg = !b.enabled ? IM_COL32(22, 28, 42, 165)
                                             : (isSel ? ((rowAccent & 0x00FFFFFFu) | (42u << 24))
                                                      : (bHov ? IM_COL32(255, 255, 255, 22) : IM_COL32(255, 255, 255, 10)));
                const ImU32 bBd = !b.enabled ? IM_COL32(100, 114, 138, 100)
                                             : (isSel ? ((rowAccent & 0x00FFFFFFu) | (180u << 24)) : IM_COL32(130, 148, 178, 105));
                rdl->AddRectFilled(bp0, bp1, bBg, dp(6.0f));
                rdl->AddRect(bp0, bp1, bBd, dp(6.0f));
                ImGui::PushFont(fonts_.mono ? fonts_.mono : fonts_.regular, typo::kCaptionTight);
                char bLbl[8];
                std::snprintf(bLbl, sizeof(bLbl), "#%d", i + 1);
                const ImVec2 bts = ImGui::CalcTextSize(bLbl);
                rdl->AddText(ImVec2(bp0.x + (colBadgeW - bts.x) * 0.5f, bp0.y + (bh - bts.y) * 0.5f),
                             !b.enabled ? kColTextMuted : (isSel ? rowAccentBright : kColTextPrimary), bLbl);
                ImGui::PopFont();
            }

            // 2. Compact Per-Band Enable/Bypass Pill Switch (Violet when HP active, Cyan when HP inactive!)
            {
                const float swW = dp(34.0f);
                const float swH = dp(19.0f);
                ImGui::SetCursorPos(ImVec2(rowLocalStart.x + xTog, rowLocalStart.y + (rowH - swH) * 0.5f));
                const ImVec2 sp0 = ImGui::GetCursorScreenPos();
                const ImVec2 sp1(sp0.x + swW, sp0.y + swH);
                if (ImGui::InvisibleButton("##row_en", ImVec2(swW, swH))) {
                    b.enabled = !b.enabled;
                    proQ_.selectedBand = i;
                    markManualEdit(false, i);
                    pushParamsAndSave(true);
                }
                const bool sHov = ImGui::IsItemHovered();
                const ImU32 onFill = useVioletRow ? IM_COL32(114, 86, 198, sHov ? 240 : 210)
                                                  : IM_COL32(20, 145, 172, sHov ? 235 : 205);
                const ImU32 sBg = b.enabled ? onFill : IM_COL32(36, 44, 62, sHov ? 220 : 185);
                const ImU32 sBd = b.enabled ? rowAccent : IM_COL32(115, 130, 156, 135);
                rdl->AddRectFilled(sp0, sp1, sBg, swH * 0.5f);
                rdl->AddRect(sp0, sp1, sBd, swH * 0.5f);
                const float knobR = swH * 0.5f - dp(2.5f);
                const float knobX = b.enabled ? (sp1.x - knobR - dp(2.5f)) : (sp0.x + knobR + dp(2.5f));
                rdl->AddCircleFilled(ImVec2(knobX, sp0.y + swH * 0.5f), knobR,
                                     b.enabled ? kColTextPrimary : IM_COL32(170, 182, 202, 220), 16);
            }

            // Dim parameter editors visually when this band is bypassed
            const bool dimBand = !b.enabled;
            if (dimBand) ImGui::PushStyleVar(ImGuiStyleVar_Alpha, ImGui::GetStyle().Alpha * 0.52f);

            // 3. Filter Type Segmented: [ 峰值 | 低架 | 高架 ]
            ImGui::PushFont(fonts_.regular, wideTbl ? typo::kBody : typo::kCaptionTight);
            {
                const float segH = dp(28.0f);
                ImGui::SetCursorPos(ImVec2(rowLocalStart.x + xType, rowLocalStart.y + (rowH - segH) * 0.5f));
                const char* typeLbls[3] = { "峰值", "低架", "高架" };
                int tIdx = std::clamp(b.type, 0, 2);
                if (DolbySegmented("##row_type", typeLbls, 3, &tIdx, colTypeW, segH, dpiScale_,
                                   nullptr, nullptr, rowAccent)) {
                    commitPendingInspectorEdit();
                    proQ_.selectedBand = i;
                    if (b.type != tIdx) {
                        b.type = tIdx;
                        if (tIdx != 0) b.q = (b.q > 2.0f) ? 0.71f : clampBandQForType(tIdx, b.q);
                        markManualEdit(false, i);
                        ++proQ_.inspectorEpoch;
                        ++p.flavorProfileEpoch;
                        pushParamsAndSave(true);
                    }
                }
            }

            // 4, 5, 6. IME-Safe Numeric Fields (wheelStep=0, wheelMul=0 -> NEVER hijacks table scroll!)
            ImGui::PushID(proQ_.inspectorEpoch);
            const float boxTopY = rowLocalStart.y + (rowH - dp(34.0f)) * 0.5f;
            bool fAct = false, gAct = false, qAct = false;

            ImGui::SetCursorPos(ImVec2(rowLocalStart.x + xFreq, boxTopY));
            if (DolbyInlineFloatBox("##row_fc", nullptr, "Hz", &b.freqHz, 20.0f, 20000.0f, 1000.0f,
                                    0, false, true, 0.0f, 0.0f, colFreqBoxW,
                                    rb.freq, sizeof(rb.freq), proQ_.inspectorEpoch,
                                    fonts_.mono, dpiScale_, &fAct, nullptr, rowAccent)) {
                proQ_.selectedBand = i;
                markManualEdit(false, i);
                pushParamsAndSave(true);
            }

            ImGui::SetCursorPos(ImVec2(rowLocalStart.x + xGain, boxTopY));
            if (DolbyInlineFloatBox("##row_gn", nullptr, "dB", &b.gainDb, -12.0f, 12.0f, 0.0f,
                                    1, true, false, 0.0f, 0.0f, colGainBoxW,
                                    rb.gain, sizeof(rb.gain), proQ_.inspectorEpoch,
                                    fonts_.mono, dpiScale_, &gAct, nullptr, rowAccent)) {
                proQ_.selectedBand = i;
                if (std::abs(b.gainDb) > 9.01f) {
                    proQ_.yRangeMode = 3; // Auto-expand canvas to ±12 dB!
                } else if (std::abs(b.gainDb) > 6.01f && proQ_.yRangeMode == 1) {
                    proQ_.yRangeMode = 2;
                }
                markManualEdit(true, i);
                pushParamsAndSave(true);
            }

            const float qMin = (b.type == 0) ? 0.30f : 0.40f;
            const float qMax = (b.type == 0) ? 12.00f : 2.00f;
            const float qDef = (b.type == 0) ? 1.41f : 0.71f;
            ImGui::SetCursorPos(ImVec2(rowLocalStart.x + xQ, boxTopY));
            if (DolbyInlineFloatBox("##row_q", nullptr, nullptr, &b.q, qMin, qMax, qDef,
                                    2, false, false, 0.0f, 0.0f, colQBoxW,
                                    rb.q, sizeof(rb.q), proQ_.inspectorEpoch,
                                    fonts_.mono, dpiScale_, &qAct, nullptr, rowAccent)) {
                proQ_.selectedBand = i;
                markManualEdit(false, i);
                pushParamsAndSave(true);
            }
            ImGui::PopID();

            if (fAct) { nextActiveBand = i; nextActiveField = 0; proQ_.selectedBand = i; }
            else if (gAct) { nextActiveBand = i; nextActiveField = 1; proQ_.selectedBand = i; }
            else if (qAct) { nextActiveBand = i; nextActiveField = 2; proQ_.selectedBand = i; }

            if (dimBand) ImGui::PopStyleVar();

            // 7. Row Actions: [ 归零 ] + [ × 删除 ]
            {
                const float actH = dp(28.0f);
                const float actY = rowLocalStart.y + (rowH - actH) * 0.5f;
                const bool isFlat = (std::abs(b.gainDb) < 0.05f);
                ImGui::SetCursorPos(ImVec2(rowLocalStart.x + xZero, actY));
                if (isFlat) ImGui::BeginDisabled();
                if (DolbyOutlineButton("归零##row_z", ImVec2(colZeroW, actH), dpiScale_, !isFlat, rowAccent)) {
                    commitPendingInspectorEdit();
                    b.gainDb = 0.0f;
                    proQ_.selectedBand = i;
                    markManualEdit(false, i);
                    ++proQ_.inspectorEpoch;
                    pushParamsAndSave(true);
                }
                if (isFlat) ImGui::EndDisabled();

                ImGui::SetCursorPos(ImVec2(rowLocalStart.x + xDel, actY));
                const bool canDel = (p.flavorPeqCount > 1);
                if (!canDel) ImGui::BeginDisabled();
                if (DolbyIconButton("##row_del", VectorIcon::CloseX, ImVec2(colDelW, actH), dpiScale_)) {
                    deleteRowIdx = i;
                }
                if (!canDel) ImGui::EndDisabled();
            }
            ImGui::PopFont();

            // Click on empty row space selects band cleanly
            if (rowHov && ImGui::IsMouseClicked(ImGuiMouseButton_Left) && !ImGui::IsAnyItemHovered()) {
                if (proQ_.selectedBand != i) {
                    commitPendingInspectorEdit();
                    proQ_.selectedBand = i;
                    ++proQ_.inspectorEpoch;
                }
            }

            // Advance cursor cleanly to bottom of row
            ImGui::SetCursorPos(ImVec2(rowLocalStart.x, rowLocalStart.y + rowH));
            ImGui::Dummy(ImVec2(1.0f, 0.0f));
            (void)rcy;
            ImGui::PopID();
        }
    }

    ImGui::PopStyleVar();
    ImGui::EndChild();

    proQ_.hoveredRowBand = nextHoveredRow;
    proQ_.activeBand = nextActiveBand;
    proQ_.activeField = nextActiveField;

    // Deferred Row 0 headphone actions (safely outside ##proq_band_rows EndChild!)
    if (wantOpenHpSettings) {
        commitPendingFlavorPreampEdit();
        commitPendingInspectorEdit();
        autoEqStore_.ensureLoaded();
        eqSubTab_ = static_cast<int>(EqSubTab::Headphone);
    } else if (wantCancelHp) {
        clearHeadphoneSelection(/*saveToDisk=*/true);
    }

    // Deferred band deletion (never mutates array during ImGui row iteration!)
    if (deleteRowIdx >= 0 && deleteRowIdx < p.flavorPeqCount && p.flavorPeqCount > 1) {
        commitPendingInspectorEdit();
        for (int i = deleteRowIdx; i + 1 < p.flavorPeqCount; ++i) {
            p.flavorPeq[i] = p.flavorPeq[i + 1];
        }
        --p.flavorPeqCount;
        p.flavorPeq[p.flavorPeqCount] = PeqBandSpec{};
        if (proQ_.selectedBand >= p.flavorPeqCount) {
            proQ_.selectedBand = p.flavorPeqCount - 1;
        } else if (proQ_.selectedBand > deleteRowIdx) {
            --proQ_.selectedBand;
        }
        markManualEdit(false, proQ_.selectedBand);
        ++proQ_.inspectorEpoch;
        ++p.flavorProfileEpoch;
        pushParamsAndSave(true);
    }
}

}  // namespace spatial
