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
    const bool masterOn = isEqMasterOn();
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
    //    Fixed 3-Row Non-Scrolling Parametric Card below (Row 1: 1..N band pills, Row 2: optional HP row, Row 3: single selected band / empty row)
    const bool showHpRow = hpBound && !isHt;
    const float bottomPad = dp(10.0f);
    const float canvasGap = dp(9.0f);
    const float canvasY = topY + dp(46.0f);
    const float availH = std::max(dp(240.0f), height - canvasY - bottomPad);
    const float cardPadV = dp(8.0f);
    const float rowGap = dp(4.0f);
    const float tblRowH = dp(36.0f);
    const int fixedRowCount = showHpRow ? 3 : 2;
    const float tableH = cardPadV * 2.0f + static_cast<float>(fixedRowCount) * tblRowH +
                         static_cast<float>(fixedRowCount - 1) * rowGap;
    const float canvasH = std::max(dp(135.0f), availH - tableH - canvasGap);

    const float presetColW = narrowTopBar ? dp(96.0f) : dp(112.0f);
    const float presetGap  = dp(8.0f);
    const float canvasW    = std::max(dp(260.0f), contentW - presetColW - presetGap);
    const float preColW    = dp(86.0f);

    ImGui::SetCursorPos(ImVec2(padX, canvasY));
    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    const ImVec2 p1(p0.x + canvasW, p0.y + canvasH);
    const float preDivX = p1.x - preColW;
    ImDrawList* dl = ImGui::GetWindowDrawList();

    // Exact inner plot gutters (right-side strip inside same glass panel hosts vertical Preamp!)
    const float plotL = p0.x + dp(60.0f);
    const float plotR = preDivX - dp(12.0f);
    const float plotT = p0.y + dp(44.0f);
    const float plotB = p1.y - dp(36.0f);
    const float plotW = std::max(dp(120.0f), plotR - plotL);
    const float plotH = std::max(dp(80.0f), plotB - plotT);
    const float midY  = plotT + plotH * 0.5f;

    // Paint canvas glass background FIRST so top-right Auto-Loudness toggle sits cleanly on top with zero hit-test conflict!
    dl->AddRectFilled(p0, p1, IM_COL32(11, 15, 25, 205), dp(10.0f));
    dl->AddRect(p0, p1, kColHairlineMid, dp(10.0f), 0, 1.0f);

    // Top-left gesture legend & top-right clickable Auto-Loudness toggle button (submitted BEFORE ##proq_canvas!)
    {
        const char* legendTxt = (plotW < dp(820.0f))
            ? "拖点调频/增益 · 滚轮调 Q/缩放 · 双击加点"
            : "拖圆点调频点/增益 · 滚轮调 Q（空白滚轮缩放纵轴）· 双击加点 · 右键更多";
        ImGui::PushFont(fonts_.regular, (plotW < dp(820.0f)) ? typo::kLegendCompact : typo::kCaption);
        dl->AddText(ImVec2(plotL, p0.y + dp(10.0f)), IM_COL32(154, 170, 196, 225), legendTxt);
        ImGui::PopFont();

        ImGui::PushFont(fonts_.regular, typo::kCaption);
        const bool alOn = p.eqAutoLoudnessEnabled;
        const char* alDisp = alOn ? "取消等响补偿" : "进行等响补偿";
        const char* alId   = alOn ? "取消等响补偿##proq_autoloud" : "进行等响补偿##proq_autoloud";
        const float alBtnW = ImGui::CalcTextSize(alDisp).x + dp(20.0f);
        const float alBtnH = dp(24.0f);
        ImGui::SetCursorScreenPos(ImVec2(preDivX - alBtnW - dp(10.0f), p0.y + dp(6.0f)));
        if (!masterOn) ImGui::PushStyleVar(ImGuiStyleVar_Alpha, ImGui::GetStyle().Alpha * 0.68f);
        if (DolbyOutlineButton(alId, ImVec2(alBtnW, alBtnH), dpiScale_, masterOn && alOn, kColCyan)) {
            commitPendingInspectorEdit();
            commitPendingFlavorPreampEdit();
            auto& spMut = activeSceneProfileMut();
            if (p.eqAutoLoudnessEnabled) {
                // Disable Auto-Loudness -> restore user's last saved manual Preamp
                p.eqAutoLoudnessEnabled = false;
                const float restored = std::isfinite(spMut.savedManualPreampDb)
                    ? std::clamp(spMut.savedManualPreampDb, -12.0f, 12.0f) : 0.0f;
                p.flavorUserPreampDb = restored;
                if (!hpLayerActive && std::abs(restored) >= 0.05f) {
                    p.flavorEqEnabled = true;
                }
            } else {
                // Re-enable Auto-Loudness -> save current manual Preamp & engage BS.1770 equal-loudness
                spMut.savedManualPreampDb = std::isfinite(p.flavorUserPreampDb)
                    ? std::clamp(p.flavorUserPreampDb, -12.0f, 12.0f) : 0.0f;
                p.eqAutoLoudnessEnabled = true;
                p.flavorUserPreampDb = 0.0f;
            }
            if (gameEqOverlayActive_) {
                gameEqOverlayActive_ = false;
                gamePresetResolver_.notifyUserManualEqChange(appMonotonicMs());
                gamePresetDirty_ = true;
            }
            eqCaches_.flavorPreampValid = false;
            eqCaches_.combinedPreampValid = false;
            flavorPreampInputActive_ = false;
            flavorPreampUserEdited_ = false;
            ++flavorPreampEpoch_;
            pushParamsAndSave(true);
        }
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
            DolbyTooltip(p.eqAutoLoudnessEnabled ? "关闭自动等响，恢复上次手动 Preamp"
                                                 : "启用 BS.1770 自动等响补偿",
                         dpiScale_);
        }
        if (!masterOn) ImGui::PopStyleVar();
        ImGui::PopFont();
    }

    // Hit rect covers ONLY the frequency plot below the 32 dp top header & left of Preamp strip (zero click theft!)
    const float canvasHitTop = dp(32.0f);
    ImGui::SetCursorScreenPos(ImVec2(p0.x, p0.y + canvasHitTop));
    ImGui::InvisibleButton("##proq_canvas",
                           ImVec2(std::max(dp(120.0f), canvasW - preColW),
                                  std::max(dp(80.0f), canvasH - canvasHitTop)));
    const bool canvasHov = ImGui::IsItemHovered();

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

    // Re-check flavor sum cache & live flags in case drag/edit/toggle modified state earlier in this frame!
    const EqBankCurveKey sumKeyAfter = EqBankCurveKey::make(p.flavorPeq, p.flavorPeqCount, 1.0f, fs);
    if (!proQ_.sumCacheValid || !(proQ_.sumCacheKey == sumKeyAfter)) {
        AutoEqCalibrator::evalBankMagDbOnLogGrid(p.flavorPeq, p.flavorPeqCount, 1.0f,
                                                 kCurvePts, fs, proQ_.sumCacheDb.data());
        proQ_.sumCacheKey = sumKeyAfter;
        proQ_.sumCacheValid = true;
    }
    bool flavorCurveNonFlatNow = false;
    for (int i = 0; i < kCurvePts; ++i) {
        if (std::abs(proQ_.sumCacheDb[static_cast<size_t>(i)]) >= 0.05) {
            flavorCurveNonFlatNow = true;
            break;
        }
    }
    const bool masterOnNow = isEqMasterOn();
    const bool hpPausedNow = !isHt && hpBound && p.hpCalEqEnabled && p.hpCalOnlyWhenSpatialOn && !p.spatialEnabled;
    const bool hpLayerNow = !isHt && hpBound && p.hpCalEqEnabled && !hpPausedNow;
    const bool hpRunningNow = masterOnNow && hpLayerNow;
    const bool flavorRunningNow = masterOnNow && p.flavorEqEnabled &&
                                  (p.flavorPeqCount > 0 || std::abs(p.flavorUserPreampDb) > 0.01f);
    const bool anyEqRunningNow = hpRunningNow || flavorRunningNow;
    const bool hasFlavorCompNow = p.flavorEqEnabled && flavorCurveNonFlatNow;
    const bool multiCurveNow = hasHpComp && hasFlavorCompNow;
    const bool hasLegendNow = hasHpComp || hasFlavorCompNow;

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
        if (!multiCurveNow) {
            dl->AddPolyline(selPts, kCurvePts, IM_COL32(167, 139, 250, 125), dp(1.3f), 0);
        }
    }

    // Layer B & C: Component curves (drawn ONLY when distinct from Total Curve & not hidden via legend!)
    if (multiCurveNow) {
        if (!proQ_.hideHpCurve) {
            drawDashedPolyline(dl, hpPts, kCurvePts, colHpDash, dp(1.55f), dp(6.0f), dp(4.5f));
        }
        if (!proQ_.hideFlavorCurve) {
            dl->AddPolyline(flavorPts, kCurvePts, colFlvLine, dp(1.65f), 0);
        }
    }

    // Layer D (HERO): Total Composite EQ Curve (hidden cleanly if user clicked Total in legend!)
    const bool drawTotalLine = !hasLegendNow || !proQ_.hideTotalCurve;
    if (drawTotalLine) {
        if (anyEqRunningNow) {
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

    // ---- VERTICAL PREAMP STRIP INSIDE RIGHT EDGE OF CANVAS (WYSIWYG AUTO-LOUDNESS / MANUAL PREAMP!) ----
    {
        dl->AddLine(ImVec2(preDivX, p0.y + dp(8.0f)), ImVec2(preDivX, p1.y - dp(8.0f)), kColHairlineMid, 1.0f);
        const float preCx = preDivX + preColW * 0.5f;

        float autoLoudDb = 0.0f, totalPreDb = 0.0f;
        getCachedCombinedEqPreampBreakdown(fs, p.flavorEqEnabled, hpLayerNow, autoLoudDb, totalPreDb);
        if (std::abs(autoLoudDb) < 0.05f) autoLoudDb = 0.0f;
        const float activePreampDb = p.eqAutoLoudnessEnabled
            ? autoLoudDb
            : (std::isfinite(p.flavorUserPreampDb) ? std::clamp(p.flavorUserPreampDb, -12.0f, 12.0f) : 0.0f);
        const bool preNonZero = (std::abs(activePreampDb) >= 0.05f);
        const bool autoBelowMin = p.eqAutoLoudnessEnabled && (activePreampDb < -12.05f);

        auto commitManualPreampVal = [&](float rawVal, bool saveToDisk) {
            float v = std::round(rawVal * 10.0f) * 0.1f;
            if (std::abs(v) < 0.05f) v = 0.0f;
            v = std::clamp(v, -12.0f, 12.0f);
            p.eqAutoLoudnessEnabled = false;
            p.flavorUserPreampDb = v;
            activeSceneProfileMut().savedManualPreampDb = v;
            FormatPreampText(v, flavorPreampBuf_, sizeof(flavorPreampBuf_));
            flavorPreampInputActive_ = false;
            flavorPreampUserEdited_ = false;
            ++flavorPreampEpoch_;
            eqCaches_.flavorPreampValid = false;
            eqCaches_.combinedPreampValid = false;
            activeSceneProfileMut().flavorManualModified = true;
            p.eqMasterBypass = false;
            if (!hpLayerNow && std::abs(v) >= 0.05f) {
                p.flavorEqEnabled = true;
            }
            if (gameEqOverlayActive_) {
                gameEqOverlayActive_ = false;
                gamePresetResolver_.notifyUserManualEqChange(appMonotonicMs());
                gamePresetDirty_ = true;
            }
            if (saveToDisk) {
                pushParamsAndSave(true);
            } else {
                syncActiveParamsToCurrentScene();
                engine_.publishParams(config_.params);
            }
        };

        // Top "Preamp" label (double-click resets cleanly to manual 0.0 dB)
        ImGui::PushFont(fonts_.regular, typo::kCaption);
        const char* preHdr = "Preamp";
        const ImVec2 preTs = ImGui::CalcTextSize(preHdr);
        const ImVec2 preHdrPos(preCx - preTs.x * 0.5f, p0.y + dp(10.0f));
        dl->AddText(preHdrPos,
                    masterOnNow ? (preNonZero ? kColCyanBright : kColTextSecondary) : kColTextMuted,
                    preHdr);
        ImGui::SetCursorScreenPos(ImVec2(preDivX + dp(4.0f), p0.y + dp(4.0f)));
        ImGui::InvisibleButton("##proq_pre_hdr", ImVec2(preColW - dp(8.0f), dp(26.0f)));
        if (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
            if (preNonZero) {
                commitManualPreampVal(0.0f, true);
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
        float preSlVal = std::clamp(activePreampDb, -12.0f, 12.0f);
        const bool vChanged = DolbyVSlider("##proq_pre_vsl", ImVec2(vSlW, vSlH), &preSlVal, -12.0f, 12.0f, 0.0f,
                                           dpiScale_, /*step=*/0.1f,
                                           /*requireDragNearKnob=*/p.eqAutoLoudnessEnabled,
                                           /*blockWheelDown=*/autoBelowMin,
                                           /*dimmed=*/!masterOnNow);
        const bool vReleased = ImGui::IsItemDeactivatedAfterEdit();
        if (autoBelowMin) {
            DrawVectorIcon(dl, VectorIcon::ChevronDown,
                           ImVec2(preCx + dp(16.0f), plotB), dp(3.5f),
                           masterOnNow ? kColAmber : kColTextMuted, dpiScale_);
        }
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
            DolbyTooltip(p.eqAutoLoudnessEnabled ? "自动等响中 · 拖动切为手动" : "双击归零 0.0 dB", dpiScale_);
        }
        if (vChanged) {
            commitManualPreampVal(preSlVal, false);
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
        float preBoxVal = activePreampDb;
        bool preActive = false;
        bool preWasEdited = false;
        ImGui::PushID(flavorPreampEpoch_);
        if (DolbyPreampBox("##proq_pre_box", &preBoxVal, -12.0f, 12.0f,
                           flavorPreampBuf_, sizeof(flavorPreampBuf_), flavorPreampEpoch_,
                           fonts_.mono, dpiScale_, &preActive, nullptr,
                           /*showLabel=*/false, /*compact=*/true,
                           &preWasEdited, /*blockWheelDown=*/autoBelowMin,
                           /*dimmed=*/!masterOnNow)) {
            commitManualPreampVal(preBoxVal, true);
        }
        ImGui::PopID();
        flavorPreampInputActive_ = preActive;
        flavorPreampUserEdited_ = preActive ? (flavorPreampUserEdited_ || preWasEdited) : false;
    }

    // ---- VERTICAL QUICK PRESET COLUMN ON RIGHT SIDE OF CANVAS (NO BeginChild -> SAME POPUP ID STACK!) ----
    {
        static constexpr EqPresetId kQuickPool[] = {
            EqPresetId::MusicPop,           // 1. 流行
            EqPresetId::MusicVocalAcg,      // 2. 人声ACG
            EqPresetId::MusicRockEdm,       // 3. 摇滚电音
            EqPresetId::MovieCinema,        // 4. 影院震撼
            EqPresetId::GameCs2,            // 5. CS2
            EqPresetId::GameValorant,       // 6. 瓦罗兰特
            EqPresetId::MusicClassicalJazz, // 7. 古典爵士
            EqPresetId::MusicBassBoost,     // 8. 动感低音
            EqPresetId::MovieDialogue,      // 9. 人声对白
            EqPresetId::GamePubg,           // 10. PUBG
            EqPresetId::GameDeltaForce,     // 11. 三角洲
            EqPresetId::MusicWarm,          // 12. 温暖耐听
            EqPresetId::GameAaaCinema,      // 13. 3A 影院
            EqPresetId::MusicLateNight      // 14. 深夜等响
        };
        constexpr int kQuickPoolCount = static_cast<int>(std::size(kQuickPool));

        const EqPresetId curActiveId =
            (masterOnNow && p.flavorEqEnabled && !sp.flavorManualModified && sp.activeCustomEqSlot < 0)
                ? (gameEqOverlayActive_ && lastGameDecision_.effectiveGameEqId > 0
                       ? static_cast<EqPresetId>(lastGameDecision_.effectiveGameEqId)
                       : sp.flavorPresetId)
                : EqPresetId::None;
        const bool customSlotActive = masterOnNow && p.flavorEqEnabled && !sp.flavorManualModified &&
                                      !gameEqOverlayActive_ && (sp.activeCustomEqSlot >= 0);

        const float presetColX = padX + canvasW + presetGap;
        const ImVec2 winScrP0 = ImGui::GetWindowPos();
        const ImVec2 colP0(winScrP0.x + presetColX, winScrP0.y + canvasY);
        const ImVec2 colP1(colP0.x + presetColW, colP0.y + canvasH);

        // Unified Aurora Cyan selected accent across all EQ page controls
        const ImU32 presetAccent = kColCyan;
        const int curFrame = ImGui::GetFrameCount();
        const bool libPopupOpen = ImGui::IsPopupOpen("##proq_preset_menu");

        auto drawLeftChevronLibraryBtn = [&](ImVec2 size, bool highlighted) -> bool {
            const ImVec2 bp0 = ImGui::GetCursorScreenPos();
            const bool clicked = ImGui::InvisibleButton("##proq_presets", size);
            const bool hov = ImGui::IsItemHovered();
            const bool act = ImGui::IsItemActive();
            const ImVec2 bp1(bp0.x + size.x, bp0.y + size.y);
            const float r = dp(7.0f);
            const ImU32 bg = act ? IM_COL32(38, 216, 246, 55)
                                 : (highlighted ? IM_COL32(38, 216, 246, hov ? 48 : 30)
                                                : (hov ? IM_COL32(255, 255, 255, 22) : IM_COL32(255, 255, 255, 10)));
            const ImU32 bd = highlighted ? IM_COL32(38, 216, 246, 195)
                                         : (hov ? IM_COL32(200, 214, 236, 155) : IM_COL32(130, 146, 174, 115));
            dl->AddRectFilled(bp0, bp1, bg, r);
            dl->AddRect(bp0, bp1, bd, r, 0, 1.15f);

            const char* lbl = "预设库";
            const ImVec2 lts = ImGui::CalcTextSize(lbl);
            const float chevR = dp(6.2f);
            const float chevVisW = chevR * 0.85f;
            const float gapC = dp(5.0f);
            const float grpW = chevVisW + gapC + lts.x;
            const float gx = bp0.x + (size.x - grpW) * 0.5f;
            const float cy = bp0.y + size.y * 0.5f;
            const ImU32 fg = highlighted ? kColCyanBright : kColTextPrimary;
            DrawVectorIcon(dl, VectorIcon::ChevronLeft, ImVec2(gx + chevVisW * 0.5f, cy), chevR, fg, dpiScale_);
            dl->AddText(ImVec2(gx + chevVisW + gapC, cy - lts.y * 0.5f), fg, lbl);
            return clicked;
        };

        auto syncPresetLibTabOnOpen = [&]() {
            if (eq_presets::isMoviePreset(curActiveId)) {
                proQ_.presetLibTab = 1;
            } else if (eq_presets::isGamePreset(curActiveId)) {
                proQ_.presetLibTab = 2;
            } else if (eq_presets::isMusicPreset(curActiveId)) {
                proQ_.presetLibTab = 0;
            } else {
                const SceneSlot s = activeSceneSlot();
                proQ_.presetLibTab = (s == SceneSlot::Movie) ? 1 : ((s == SceneSlot::Game) ? 2 : 0);
            }
        };

        bool libClicked = false;
        if (canvasH >= dp(280.0f)) {
            // Spacious adaptive glass-framed column: expands preset count cleanly to eliminate dead space!
            dl->AddRectFilled(colP0, colP1, IM_COL32(11, 15, 25, 205), dp(10.0f));
            dl->AddRect(colP0, colP1, kColHairlineMid, dp(10.0f), 0, 1.0f);

            const float padIn   = dp(7.0f);
            const float btnW    = presetColW - padIn * 2.0f;
            const float hdrColH = dp(22.0f);
            const float pGap    = dp(5.0f);
            const float divZone = dp(12.0f);
            const float libBtnH = dp(32.0f);
            const float innerH  = canvasH - padIn * 2.0f;
            const float listBudgetH = std::max(dp(120.0f), innerH - hdrColH - divZone - libBtnH);
            const float targetPitch = dp(31.0f) + pGap;
            const int quickCount = std::clamp(
                static_cast<int>(std::floor((listBudgetH + pGap) / targetPitch)),
                6, kQuickPoolCount);
            const float btnH = std::clamp(
                std::floor((listBudgetH - static_cast<float>(quickCount - 1) * pGap) / static_cast<float>(quickCount)),
                dp(22.0f), dp(38.0f));

            bool inQuickPool = false;
            for (int i = 0; i < quickCount; ++i) {
                if (kQuickPool[i] == curActiveId) {
                    inQuickPool = true;
                    break;
                }
            }
            const bool libHighlighted = libPopupOpen || customSlotActive ||
                                        (curActiveId != EqPresetId::None && !inQuickPool);

            ImGui::PushFont(fonts_.regular, typo::kCaption);
            const char* colHdr = "快捷预设";
            const ImVec2 hts = ImGui::CalcTextSize(colHdr);
            dl->AddText(ImVec2(colP0.x + (presetColW - hts.x) * 0.5f,
                               colP0.y + padIn + (hdrColH - hts.y) * 0.5f),
                        kColTextSecondary, colHdr);
            ImGui::PopFont();

            ImGui::PushFont(fonts_.regular, narrowTopBar ? typo::kCaption : typo::kBody);
            float curY = canvasY + padIn + hdrColH;
            for (int i = 0; i < quickCount; ++i) {
                const auto& def = eq_presets::get(kQuickPool[i]);
                const bool isSel = (curActiveId == kQuickPool[i]);
                char pid[48];
                std::snprintf(pid, sizeof(pid), "%s##proq_qp_%d", def.shortLabel, i);
                ImGui::SetCursorPos(ImVec2(presetColX + padIn, curY));
                if (DolbyOutlineButton(pid, ImVec2(btnW, btnH), dpiScale_, isSel, presetAccent)) {
                    toggleOrApplySceneFlavorPreset(kQuickPool[i]);
                }
                curY += btnH + pGap;
            }

            const float libY = canvasY + canvasH - padIn - libBtnH;
            const float divY = winScrP0.y + 0.5f * ((curY - pGap) + libY);
            dl->AddLine(ImVec2(colP0.x + padIn + dp(2.0f), divY),
                        ImVec2(colP1.x - padIn - dp(2.0f), divY), kColHairlineMid, 1.0f);

            ImGui::SetCursorPos(ImVec2(presetColX + padIn, libY));
            libClicked = drawLeftChevronLibraryBtn(ImVec2(btnW, libBtnH), libHighlighted);
            ImGui::PopFont();
        } else {
            // Compact viewport (extreme height / banner active): exact 0.0px top-to-bottom snapped 7 slots!
            bool inQuickPool = false;
            for (int i = 0; i < 6; ++i) {
                if (kQuickPool[i] == curActiveId) {
                    inQuickPool = true;
                    break;
                }
            }
            const bool libHighlighted = libPopupOpen || customSlotActive ||
                                        (curActiveId != EqPresetId::None && !inQuickPool);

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
                    const auto& def = eq_presets::get(kQuickPool[i]);
                    const bool isSel = (curActiveId == kQuickPool[i]);
                    char pid[48];
                    std::snprintf(pid, sizeof(pid), "%s##proq_qp_%d", def.shortLabel, i);
                    if (DolbyOutlineButton(pid, ImVec2(presetColW, slotH), dpiScale_, isSel, presetAccent)) {
                        toggleOrApplySceneFlavorPreset(kQuickPool[i]);
                    }
                } else {
                    libClicked = drawLeftChevronLibraryBtn(ImVec2(presetColW, slotH), libHighlighted);
                }
                yAcc = nextY + pGap;
            }
            ImGui::PopFont();
        }

        const bool triggerLibOpen = (libClicked && (curFrame - proQ_.presetLibClosedFrame > 1)) ||
                                    (smokeTestMode_ && proQ_.smokeOpenPresetLibOnce);
        if (triggerLibOpen) {
            if (smokeTestMode_ && proQ_.smokeOpenPresetLibOnce) {
                proQ_.smokeOpenPresetLibOnce = false;
            } else {
                syncPresetLibTabOnOpen();
            }
            ImGui::OpenPopup("##proq_preset_menu");
        }

        // ---- LEFT-OPENING BESPOKE OBSIDIAN-AURORA PRESET LIBRARY GLASS PANEL ----
        // Anchored strictly to the LEFT of the 快捷预设 column, bottom-aligned with colP1.y ->
        // ZERO bottom clipping of 调音 1/2/3, ZERO cascading Win95 submenus, ZERO scrollbars!
        const ImVec2 vpSz = ImGui::GetMainViewport()->Size;
        const bool compactPop = (vpSz.y < dp(720.0f));
        const float popPadX = dp(14.0f);
        const float popPadY = dp(12.0f);
        const float popW = std::min(dp(compactPop ? 364.0f : 396.0f),
                                    std::max(dp(296.0f), colP0.x - dp(20.0f)));
        const float hdrH     = dp(26.0f);
        const float segH     = dp(compactPop ? 28.0f : 30.0f);
        const float cardH    = dp(compactPop ? 30.0f : 34.0f);
        const float cardGap  = dp(compactPop ? 5.0f : 6.0f);
        const float gridH    = 5.0f * cardH + 4.0f * cardGap;
        const float slotHdrH = dp(18.0f);
        const float slotH    = dp(compactPop ? 30.0f : 34.0f);
        const float popH     = popPadY * 2.0f + hdrH + dp(8.0f) + segH + dp(10.0f) + gridH +
                               dp(14.0f) + slotHdrH + dp(6.0f) + slotH;

        const float popRightX = std::max(popW + dp(12.0f), colP0.x - dp(10.0f));
        const float topSafeY  = winScrP0.y + topY;
        const float popBotY   = std::clamp(std::max(colP1.y, topSafeY + popH), popH + dp(12.0f),
                                           std::max(popH + dp(12.0f), vpSz.y - dp(12.0f)));

        ImGui::SetNextWindowPos(ImVec2(popRightX, popBotY), ImGuiCond_Always, ImVec2(1.0f, 1.0f));
        ImGui::SetNextWindowSize(ImVec2(popW, popH), ImGuiCond_Always);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(popPadX, popPadY));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, dp(12.0f));
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(dp(8.0f), dp(6.0f)));
        ImGui::PushStyleColor(ImGuiCol_PopupBg, ImVec4(0.055f, 0.074f, 0.122f, 0.985f));
        ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0.149f, 0.847f, 0.965f, 0.48f));
        const ImGuiWindowFlags libPopFlags = ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse |
                                             ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoResize;
        if (ImGui::BeginPopup("##proq_preset_menu", libPopFlags)) {
            proQ_.presetLibClosedFrame = curFrame;
            ImDrawList* pdl = ImGui::GetWindowDrawList();
            const ImVec2 pwP0 = ImGui::GetWindowPos();
            const ImVec2 pwSz = ImGui::GetWindowSize();
            // Subtle top glass rim sheen
            pdl->AddLine(ImVec2(pwP0.x + dp(16.0f), pwP0.y + 1.0f),
                         ImVec2(pwP0.x + pwSz.x - dp(16.0f), pwP0.y + 1.0f),
                         IM_COL32(255, 255, 255, 28), 1.0f);

            const float innerW = pwSz.x - popPadX * 2.0f;
            float py = popPadY;

            // 1. Header Row: [预设库] ... [原声平坦/清空曲风] [×]
            ImGui::PushFont(fonts_.bold ? fonts_.bold : fonts_.regular, typo::kControlStrong);
            const float titleH = ImGui::GetTextLineHeight();
            ImGui::SetCursorPos(ImVec2(popPadX, py + (hdrH - titleH) * 0.5f));
            ImGui::TextColored(ImVec4(0.95f, 0.97f, 1.0f, 1.0f), "预设库");
            ImGui::PopFont();

            const float closeSz = hdrH;
            const float closeX = popPadX + innerW - closeSz;
            ImGui::SetCursorPos(ImVec2(closeX, py));
            if (DolbyIconButton("##preset_lib_close", VectorIcon::CloseX, ImVec2(closeSz, closeSz), dpiScale_)) {
                ImGui::CloseCurrentPopup();
            }

            ImGui::PushFont(fonts_.regular, typo::kCaption);
            const bool isFlatNow = !p.flavorEqEnabled || (curActiveId == EqPresetId::None && !customSlotActive && !sp.flavorManualModified);
            const char* flatLbl = (hpBound && !isHt) ? "清空曲风" : "原声平坦";
            const float flatW = ImGui::CalcTextSize(flatLbl).x + dp(16.0f);
            ImGui::SetCursorPos(ImVec2(closeX - dp(6.0f) - flatW, py));
            if (isFlatNow) ImGui::BeginDisabled();
            if (DolbyOutlineButton(hpBound && !isHt ? "清空曲风##lib_flat" : "原声平坦##lib_flat",
                                   ImVec2(flatW, hdrH), dpiScale_, false, kColCyan)) {
                applySceneFlavorPreset(EqPresetId::None, true, true);
            }
            if (isFlatNow) ImGui::EndDisabled();
            ImGui::PopFont();

            py += hdrH + dp(8.0f);

            // 2. 3-Way Category Segmented Bar (音乐 | 电影 | 游戏)
            ImGui::PushFont(fonts_.regular, compactPop ? typo::kCaption : typo::kBody);
            ImGui::SetCursorPos(ImVec2(popPadX, py));
            const char* libTabs[3] = { "音乐", "电影", "游戏" };
            proQ_.presetLibTab = std::clamp(proQ_.presetLibTab, 0, 2);
            DolbySegmented("##preset_lib_tabs", libTabs, 3, &proQ_.presetLibTab, innerW, segH, dpiScale_,
                           nullptr, nullptr, kColCyan);
            ImGui::PopFont();
            py += segH + dp(10.0f);

            // 3. Preset Cards Grid (FIXED gridH across all 3 tabs -> ZERO jump when switching tabs!)
            constexpr int kLibMiniPts = 24;
            static const std::array<std::array<float, kLibMiniPts>, static_cast<size_t>(EqPresetId::Count)> kLibMiniCurves = []() {
                std::array<std::array<float, kLibMiniPts>, static_cast<size_t>(EqPresetId::Count)> tbl{};
                for (size_t id = 0; id < tbl.size(); ++id) {
                    eq_presets::samplePresetMiniCurve(static_cast<EqPresetId>(id), tbl[id].data(), kLibMiniPts);
                }
                return tbl;
            }();

            auto drawLibPresetCard = [&](EqPresetId pid, float x, float y, float w, float h, bool wideRow) {
                const auto& def = eq_presets::get(pid);
                const bool sel = (curActiveId == pid);
                ImGui::SetCursorPos(ImVec2(x, y));
                const ImVec2 cp0 = ImGui::GetCursorScreenPos();
                const ImVec2 cp1(cp0.x + w, cp0.y + h);
                char cid[40];
                std::snprintf(cid, sizeof(cid), "##lib_card_%d", static_cast<int>(pid));
                const bool clicked = ImGui::InvisibleButton(cid, ImVec2(w, h));
                const bool hov = ImGui::IsItemHovered();
                const bool act = ImGui::IsItemActive();

                const float r = dp(7.0f);
                const ImU32 bg = act ? IM_COL32(38, 216, 246, 56)
                                     : (sel ? IM_COL32(38, 216, 246, hov ? 44 : 30)
                                            : (hov ? IM_COL32(30, 42, 66, 215) : IM_COL32(19, 26, 40, 185)));
                const ImU32 bd = sel ? IM_COL32(38, 216, 246, 200)
                                     : (hov ? IM_COL32(190, 210, 236, 130) : IM_COL32(255, 255, 255, 26));
                pdl->AddRectFilled(cp0, cp1, bg, r);
                pdl->AddRect(cp0, cp1, bd, r, 0, sel ? 1.25f : 1.0f);
                if (sel) {
                    const float railPad = dp(5.0f);
                    pdl->AddRectFilled(ImVec2(cp0.x + dp(2.0f), cp0.y + railPad),
                                       ImVec2(cp0.x + dp(4.6f), cp1.y - railPad),
                                       kColCyanBright, dp(1.3f));
                }

                // Inline live mini EQ sparkline on the right
                const float sparkW = wideRow ? dp(74.0f) : dp(40.0f);
                const float sparkH = std::min(h - dp(10.0f), dp(18.0f));
                const float sparkR = cp1.x - dp(10.0f);
                const float sparkL = sparkR - sparkW;
                const float sparkMidY = cp0.y + h * 0.5f;
                pdl->AddLine(ImVec2(sparkL, sparkMidY), ImVec2(sparkR, sparkMidY),
                             IM_COL32(255, 255, 255, 26), 1.0f);
                const auto& curve = kLibMiniCurves[static_cast<size_t>(pid)];
                ImVec2 pts[kLibMiniPts];
                for (int k = 0; k < kLibMiniPts; ++k) {
                    const float u = static_cast<float>(k) / static_cast<float>(kLibMiniPts - 1);
                    const float normDb = std::clamp(curve[static_cast<size_t>(k)] / 5.2f, -1.0f, 1.0f);
                    pts[k] = ImVec2(sparkL + u * sparkW, sparkMidY - normDb * (sparkH * 0.48f));
                }
                const ImU32 curveCol = sel ? kColCyanBright
                                           : (hov ? IM_COL32(178, 202, 230, 215) : IM_COL32(130, 152, 184, 155));
                pdl->AddPolyline(pts, kLibMiniPts, curveCol, ImDrawFlags_None, sel ? 1.6f : 1.25f);

                // Clean label on the left (prefers fullLabel if it fits without crowding sparkline, else shortLabel!)
                const float txtL = cp0.x + (sel ? dp(10.0f) : dp(9.0f));
                const float maxTxtW = std::max(dp(40.0f), sparkL - txtL - dp(9.0f));
                const char* chosenLbl = (ImGui::CalcTextSize(def.fullLabel).x <= maxTxtW)
                                            ? def.fullLabel : def.shortLabel;
                const std::string dispLbl = TruncateUtf8ToWidth(chosenLbl, maxTxtW);
                const float lH = ImGui::GetTextLineHeight();
                pdl->AddText(ImVec2(txtL, cp0.y + (h - lH) * 0.5f),
                             sel ? kColCyanBright : (hov ? kColTextPrimary : IM_COL32(224, 233, 246, 242)),
                             dispLbl.c_str());

                if (clicked) {
                    toggleOrApplySceneFlavorPreset(pid);
                }
            };

            ImGui::PushFont(fonts_.regular, compactPop ? typo::kCaption : typo::kBody);
            if (proQ_.presetLibTab == 0) {
                // Music: 10 presets -> 2 columns x 5 rows
                const float colGap = dp(7.0f);
                const float colW = std::floor((innerW - colGap) * 0.5f);
                for (int i = 0; i < 10; ++i) {
                    const int row = i / 2;
                    const int col = i % 2;
                    const float cx = popPadX + (col == 0 ? 0.0f : (colW + colGap));
                    const float cw = (col == 0) ? colW : (innerW - colW - colGap);
                    const float cy = py + static_cast<float>(row) * (cardH + cardGap);
                    const auto pid = static_cast<EqPresetId>(static_cast<int>(EqPresetId::MusicPop) + i);
                    drawLibPresetCard(pid, cx, cy, cw, cardH, false);
                }
            } else if (proQ_.presetLibTab == 1) {
                // Movie: 4 presets -> 1 column x 4 generous rows matching exact gridH!
                const float mGap = dp(compactPop ? 6.0f : 7.0f);
                const float mRowH = std::floor((gridH - 3.0f * mGap) * 0.25f);
                for (int i = 0; i < 4; ++i) {
                    const float cy = py + static_cast<float>(i) * (mRowH + mGap);
                    const auto pid = static_cast<EqPresetId>(static_cast<int>(EqPresetId::MovieCinema) + i);
                    drawLibPresetCard(pid, popPadX, cy, innerW, mRowH, true);
                }
            } else {
                // Game: 10 presets -> 2 columns x 5 rows
                const float colGap = dp(7.0f);
                const float colW = std::floor((innerW - colGap) * 0.5f);
                for (int i = 0; i < 10; ++i) {
                    const int row = i / 2;
                    const int col = i % 2;
                    const float cx = popPadX + (col == 0 ? 0.0f : (colW + colGap));
                    const float cw = (col == 0) ? colW : (innerW - colW - colGap);
                    const float cy = py + static_cast<float>(row) * (cardH + cardGap);
                    const auto pid = static_cast<EqPresetId>(static_cast<int>(EqPresetId::GameCs2) + i);
                    drawLibPresetCard(pid, cx, cy, cw, cardH, false);
                }
            }
            ImGui::PopFont();
            py += gridH + dp(7.0f);

            // Hairline divider above personal user slots
            pdl->AddLine(ImVec2(pwP0.x + popPadX, pwP0.y + py),
                         ImVec2(pwP0.x + popPadX + innerW, pwP0.y + py),
                         kColHairlineMid, 1.0f);
            py += dp(7.0f);

            // 4. 个人槽位: 3-column horizontal strip [调音 1] [调音 2] [调音 3] (NEVER clipped!)
            ImGui::PushFont(fonts_.regular, typo::kCaption);
            ImGui::SetCursorPos(ImVec2(popPadX, py));
            ImGui::TextColored(ImVec4(0.64f, 0.71f, 0.82f, 0.95f), "个人槽位");
            ImGui::PopFont();
            py += slotHdrH + dp(6.0f);

            ImGui::PushFont(fonts_.regular, compactPop ? typo::kCaption : typo::kBody);
            const float sGap = dp(7.0f);
            const float sW = std::floor((innerW - sGap * 2.0f) / 3.0f);
            for (int s = 0; s < 3; ++s) {
                const auto& slot = config_.userEqSlots[static_cast<size_t>(s)];
                const float sx = popPadX + static_cast<float>(s) * (sW + sGap);
                const float sw = (s == 2) ? (innerW - (sW + sGap) * 2.0f) : sW;
                const bool isSlotSel = customSlotActive && (sp.activeCustomEqSlot == s);
                const std::string baseNm = slot.name.empty() ? ("调音 " + std::to_string(s + 1)) : slot.name;
                const std::string rawLbl = slot.hasData ? baseNm : (baseNm + " · 空");
                const std::string dispLbl = TruncateUtf8ToWidth(rawLbl, sw - dp(12.0f));
                char sid[48];
                std::snprintf(sid, sizeof(sid), "%s##lib_slot_%d", dispLbl.c_str(), s);

                ImGui::SetCursorPos(ImVec2(sx, py));
                if (!slot.hasData) ImGui::BeginDisabled();
                if (DolbyOutlineButton(sid, ImVec2(sw, slotH), dpiScale_, isSlotSel, kColCyan)) {
                    applyUserEqSlot(s);
                }
                if (!slot.hasData) ImGui::EndDisabled();
            }
            ImGui::PopFont();

            ImGui::EndPopup();
        }
        ImGui::PopStyleColor(2);
        ImGui::PopStyleVar(3);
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

    // 3. Fixed 3-Row Non-Scrolling Parametric Control Card (APL Virtuoso pill selector + HP row + single selected band)
    const float tableY = canvasY + canvasH + canvasGap;
    const ImVec2 winP0 = ImGui::GetWindowPos();
    const ImVec2 tc0(winP0.x + padX, winP0.y + tableY);
    const ImVec2 tc1(tc0.x + contentW, tc0.y + tableH);
    dl->AddRectFilled(tc0, tc1, kColGlassBg, dp(10.0f));
    dl->AddRect(tc0, tc1, kColHairlineMid, dp(10.0f), 0, 1.0f);

    const float padInX = dp(12.0f);
    const bool wideTbl = (contentW >= dp(900.0f));
    const float rowWorkW = std::max(dp(560.0f), contentW - padInX * 2.0f);

    // Aligned responsive column geometry (shared by Headphone Row & Selected Band Row; ZERO scrollbar reserve!)
    const float colBadgeW   = dp(46.0f);
    const float colTogW     = dp(36.0f);
    const float colTypeW    = dp(wideTbl ? 182.0f : 154.0f);
    const float colFreqBoxW = dp(wideTbl ? 82.0f : 70.0f);
    const float colGainBoxW = dp(wideTbl ? 78.0f : 68.0f);
    const float colQBoxW    = dp(wideTbl ? 74.0f : 64.0f);
    const float unitHzW     = dp(28.0f);
    const float unitDbW     = dp(28.0f);
    const float qPrefixW    = dp(18.0f);
    const float colZeroW    = dp(wideTbl ? 62.0f : 54.0f);
    const float colDelW     = dp(30.0f);
    const float actInnerGap = dp(6.0f);
    const float rightActW   = colZeroW + actInnerGap + colDelW;

    const float baseColsW = colBadgeW + colTogW + colTypeW + (colFreqBoxW + unitHzW) +
                            (colGainBoxW + unitDbW) + (qPrefixW + colQBoxW) + rightActW;
    const float extraSp = std::max(0.0f, rowWorkW - baseColsW);
    const float colGap  = std::clamp(std::floor(extraSp / 6.5f), dp(6.0f), dp(26.0f));

    const float xBadge = dp(8.0f);
    const float xTog   = xBadge + colBadgeW + colGap * 0.7f;
    const float xType  = xTog + colTogW + colGap;
    const float xFreq  = xType + colTypeW + colGap;
    const float xGain  = xFreq + colFreqBoxW + unitHzW + colGap;
    const float xQ     = xGain + colGainBoxW + unitDbW + colGap;
    const float xZero  = std::max(xQ + qPrefixW + colQBoxW + dp(8.0f), rowWorkW - rightActW - dp(4.0f));
    const float xDel   = xZero + colZeroW + actInnerGap;

    int nextHoveredRow = -1;
    int nextActiveBand = -1;
    int nextActiveField = -1;
    int deleteRowIdx = -1;
    bool wantOpenHpSettings = false;
    bool wantCancelHp = false;

    const float rowBaseX = padX + padInX;
    const float rowH = tblRowH;

    // ---- ROW 1: COMPACT BAND PILL SELECTOR [1] [2] ... [N] + COUNT + [+ 新增频段] ----
    const float row1Y = tableY + cardPadV;
    {
        const float rowMidY = row1Y + rowH * 0.5f;

        // Right-aligned [+ 新增频段] + count "N / 16"
        ImGui::PushFont(fonts_.regular, wideTbl ? typo::kBody : typo::kCaption);
        const char* addDisp = wideTbl ? "+ 新增频段" : "+ 新增";
        const char* addId   = wideTbl ? "+ 新增频段##proq_add" : "+ 新增##proq_add";
        const float addBtnW = ImGui::CalcTextSize(addDisp).x + dp(20.0f);
        const float addBtnH = dp(26.0f);
        const float addBtnX = padX + contentW - padInX - addBtnW;
        const bool canAdd = (p.flavorPeqCount < kMaxCustomPeqBands);
        ImGui::SetCursorPos(ImVec2(addBtnX, row1Y + (rowH - addBtnH) * 0.5f));
        if (!canAdd) ImGui::BeginDisabled();
        if (DolbyOutlineButton(addId, ImVec2(addBtnW, addBtnH), dpiScale_, p.flavorPeqCount == 0, kColCyan)) {
            commitPendingInspectorEdit();
            const int idx = p.flavorPeqCount++;
            const float nf = pickSmartNewBandFreq(p.flavorPeq, idx);
            p.flavorPeq[idx] = { true, 0, nf, 0.0f, 1.41f };
            proQ_.selectedBand = idx;
            proQ_.hideFlavorCurve = false;
            proQ_.hideTotalCurve = false;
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
        const float cntLocalX = addBtnX - cntTs.x - dp(10.0f);
        dl->AddText(ImVec2(winP0.x + cntLocalX, winP0.y + rowMidY - cntTs.y * 0.5f), kColTextMuted, cntBuf);

        // Left-aligned bare-numeral pills [1]..[N] (guaranteed zero overflow even at 16 bands on 1020 px!)
        const float pillGap = dp(4.0f);
        const float pillH   = dp(26.0f);
        const float pillY   = row1Y + (rowH - pillH) * 0.5f;
        const float availPillsW = std::max(dp(120.0f), (cntLocalX - dp(10.0f)) - rowBaseX);
        const float pillW   = std::clamp(std::floor((availPillsW - 15.0f * pillGap) / 16.0f),
                                         dp(28.0f), dp(36.0f));
        for (int i = 0; i < p.flavorPeqCount; ++i) {
            const auto& b = p.flavorPeq[i];
            const bool isSel = (i == proQ_.selectedBand);
            const bool nonZero = b.enabled && (std::abs(b.gainDb) >= 0.05f);
            const float px = rowBaseX + static_cast<float>(i) * (pillW + pillGap);

            ImGui::PushID(i);
            ImGui::SetCursorPos(ImVec2(px, pillY));
            const ImVec2 bp0 = ImGui::GetCursorScreenPos();
            const ImVec2 bp1(bp0.x + pillW, bp0.y + pillH);
            if (ImGui::InvisibleButton("##band_pill", ImVec2(pillW, pillH))) {
                commitPendingInspectorEdit();
                if (proQ_.selectedBand == i) {
                    proQ_.selectedBand = -1; // Click already-selected pill -> deselect to clean empty Row 3
                } else {
                    proQ_.selectedBand = i;
                    proQ_.hideFlavorCurve = false;
                    proQ_.hideTotalCurve = false;
                }
                ++proQ_.inspectorEpoch;
            }
            const bool pHov = ImGui::IsItemHovered();
            if (pHov) nextHoveredRow = i;

            const bool pillLit = masterOnNow && b.enabled;
            const ImU32 pBg = !b.enabled
                ? IM_COL32(22, 28, 42, pHov ? 185 : 145)
                : (isSel ? (pillLit ? IM_COL32(38, 216, 246, pHov ? 60 : 46)
                                    : IM_COL32(255, 255, 255, pHov ? 36 : 24))
                         : (pHov ? IM_COL32(255, 255, 255, 22) : IM_COL32(255, 255, 255, 10)));
            const ImU32 pBd = !b.enabled
                ? IM_COL32(100, 114, 138, 85)
                : (isSel ? (pillLit ? kColCyan : IM_COL32(178, 194, 218, 185))
                         : (pHov ? IM_COL32(162, 184, 216, 175) : IM_COL32(130, 148, 178, 105)));
            dl->AddRectFilled(bp0, bp1, pBg, dp(6.0f));
            dl->AddRect(bp0, bp1, pBd, dp(6.0f), 0, isSel ? 1.35f : 1.0f);

            // Subtle 12x2 dp bottom bar indicating an active non-zero band (dims to slate when Master OFF!)
            if (nonZero) {
                const float barW = std::min(dp(12.0f), pillW - dp(10.0f));
                const float bx = bp0.x + (pillW - barW) * 0.5f;
                const ImU32 barCol = masterOnNow
                    ? (isSel ? kColCyanBright : IM_COL32(38, 216, 246, 210))
                    : IM_COL32(138, 154, 178, 145);
                dl->AddRectFilled(ImVec2(bx, bp1.y - dp(3.0f)),
                                  ImVec2(bx + barW, bp1.y - dp(1.0f)),
                                  barCol, dp(1.0f));
            }

            char pLbl[8];
            std::snprintf(pLbl, sizeof(pLbl), "%d", i + 1);
            const ImVec2 pts = ImGui::CalcTextSize(pLbl);
            const ImU32 pTxt = !b.enabled
                ? kColTextMuted
                : (isSel ? (pillLit ? kColCyanBright : kColTextPrimary)
                         : (nonZero && masterOnNow ? kColTextPrimary : kColTextSecondary));
            dl->AddText(ImVec2(bp0.x + (pillW - pts.x) * 0.5f,
                               bp0.y + (pillH - pts.y) * 0.5f - (nonZero ? dp(0.5f) : 0.0f)),
                        pTxt, pLbl);
            ImGui::PopID();
        }
        ImGui::PopFont();
    }

    // Hairline separator below Row 1
    {
        const float sepY = winP0.y + row1Y + rowH + rowGap * 0.5f;
        dl->AddLine(ImVec2(tc0.x + padInX, sepY), ImVec2(tc1.x - padInX, sepY), kColHairline, 1.0f);
    }

    // ---- ROW 2 (OPTIONAL): MERGED HEADPHONE CALIBRATION ROW (FULL-ROW AURORA CYAN LIT WHEN ACTIVE; GREY WHEN OFF!) ----
    float nextRowY = row1Y + rowH + rowGap;
    if (showHpRow) {
        ImGui::PushID("##hp_cal_row");
        const ImVec2 rowLocalStart(rowBaseX, nextRowY);
        const ImVec2 rp0(winP0.x + rowBaseX, winP0.y + nextRowY);
        const ImVec2 rp1(rp0.x + rowWorkW, rp0.y + rowH);
        const bool hpRowLive = masterOnNow && p.hpCalEqEnabled && !hpPausedNow;
        const bool rowHov = ImGui::IsMouseHoveringRect(rp0, rp1);

        // Exact 1:1 canvas-matching 3 px leftmost semantic rail:
        //   Gold (multi-curve & HP curve visible) / Cyan (single-curve HP visible) / Grey (off/paused/hidden)
        const ImU32 hpRailCol = (hpRunningNow && multiCurveNow && !proQ_.hideHpCurve)
            ? IM_COL32(242, 196, 108, 230)
            : ((hpRunningNow && !multiCurveNow && (hasHpComp || !hasFlavorCompNow) && !(hasLegendNow && proQ_.hideTotalCurve))
                   ? kColCyan
                   : IM_COL32(126, 148, 174, 155));

        // Full-row Aurora Cyan luminous wash when active; calm dark neutral when EQ Master OFF or HP OFF/paused!
        dl->AddRectFilled(rp0, rp1,
                          hpRowLive ? IM_COL32(38, 216, 246, rowHov ? 36 : 24)
                                    : IM_COL32(255, 255, 255, rowHov ? 14 : 7), dp(7.0f));
        dl->AddRectFilled(ImVec2(rp0.x, rp0.y + dp(4.0f)),
                          ImVec2(rp0.x + dp(3.0f), rp1.y - dp(4.0f)),
                          hpRailCol, dp(1.5f));

        // 1. Headphone Vector Icon Badge (unified Aurora Cyan)
        {
            const float bh = dp(24.0f);
            ImGui::SetCursorPos(ImVec2(rowLocalStart.x + xBadge, rowLocalStart.y + (rowH - bh) * 0.5f));
            const ImVec2 bp0 = ImGui::GetCursorScreenPos();
            const ImVec2 bp1(bp0.x + colBadgeW, bp0.y + bh);
            if (ImGui::InvisibleButton("##hp_row_badge", ImVec2(colBadgeW, bh))) {
                wantOpenHpSettings = true;
            }
            const bool bHov = ImGui::IsItemHovered();
            dl->AddRectFilled(bp0, bp1, hpRowLive ? IM_COL32(38, 216, 246, bHov ? 48 : 32)
                                                  : IM_COL32(255, 255, 255, bHov ? 20 : 10), dp(6.0f));
            dl->AddRect(bp0, bp1, hpRowLive ? IM_COL32(38, 216, 246, 180) : IM_COL32(130, 148, 178, 105), dp(6.0f));
            DrawVectorIcon(dl, VectorIcon::Headphones,
                           ImVec2(bp0.x + colBadgeW * 0.5f, bp0.y + bh * 0.5f), dp(6.2f),
                           hpRowLive ? kColCyanBright : kColTextMuted, dpiScale_);
        }

        // 2. Per-Layer Headphone Toggle (independent of Equalizer Master switch!)
        {
            const float swW = dp(34.0f);
            const float swH = dp(19.0f);
            ImGui::SetCursorPos(ImVec2(rowLocalStart.x + xTog, rowLocalStart.y + (rowH - swH) * 0.5f));
            const ImVec2 sp0 = ImGui::GetCursorScreenPos();
            const ImVec2 sp1(sp0.x + swW, sp0.y + swH);
            if (ImGui::InvisibleButton("##hp_row_en", ImVec2(swW, swH))) {
                commitPendingInspectorEdit();
                const bool wasMasterOn = isEqMasterOn();
                p.hpCalEqEnabled = !p.hpCalEqEnabled;
                if (p.hpCalEqEnabled) {
                    p.eqMasterBypass = false;
                } else if (wasMasterOn && !p.flavorEqEnabled) {
                    // Turning off Headphone calibration MUST NOT shut off the top Equalizer Master switch!
                    p.flavorEqEnabled = true;
                }
                eqCaches_.combinedPreampValid = false;
                pushParamsAndSave(true);
            }
            const bool sHov = ImGui::IsItemHovered();
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
                DolbyTooltip("开启 / 旁路耳机校准", dpiScale_);
            }
            const bool swVisualOn = p.hpCalEqEnabled && masterOnNow;
            const ImU32 sBg = swVisualOn ? IM_COL32(20, 145, 172, sHov ? 235 : 205)
                                         : (p.hpCalEqEnabled ? IM_COL32(42, 62, 82, 165)
                                                             : IM_COL32(36, 44, 62, sHov ? 220 : 185));
            const ImU32 sBd = swVisualOn ? kColCyan : IM_COL32(115, 130, 156, 135);
            dl->AddRectFilled(sp0, sp1, sBg, swH * 0.5f);
            dl->AddRect(sp0, sp1, sBd, swH * 0.5f);
            const float knobR = swH * 0.5f - dp(2.5f);
            const float knobX = p.hpCalEqEnabled ? (sp1.x - knobR - dp(2.5f)) : (sp0.x + knobR + dp(2.5f));
            dl->AddCircleFilled(ImVec2(knobX, sp0.y + swH * 0.5f), knobR,
                                swVisualOn ? kColTextPrimary : IM_COL32(170, 182, 202, 220), 16);
        }

        // 3..6. Merged Model Name + Target/Strength/Band Summary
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
            } else if (!masterOnNow) {
                metaStr = "总开关已关（耳机原声）";
            } else if (!p.hpCalEqEnabled) {
                metaStr = "已临时关闭";
            } else if (hpPausedNow) {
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
            dl->AddText(ImVec2(summaryX, rcy - nts.y * 0.5f),
                        hpRowLive ? IM_COL32(236, 248, 255, 255) : kColTextSecondary, dispName.c_str());
            ImGui::PopFont();

            const float metaX = summaryX + nts.x + dp(12.0f);
            const float metaAvailW = (summaryX + summaryMaxW) - metaX;
            if (metaAvailW >= dp(48.0f)) {
                ImGui::PushFont(fonts_.regular, typo::kCaption);
                const std::string dispMeta = TruncateUtf8ToWidth(metaStr, metaAvailW);
                const ImVec2 mts = ImGui::CalcTextSize(dispMeta.c_str());
                dl->AddText(ImVec2(metaX, rcy - mts.y * 0.5f),
                            hpPausedNow ? kColAmber : (hpRowLive ? IM_COL32(194, 224, 240, 238) : kColTextMuted),
                            dispMeta.c_str());
                ImGui::PopFont();
            }
        }

        // 7. Right Actions: [ 设置 ] + [ × 取消耳机 ] (unified Aurora Cyan!)
        ImGui::PushFont(fonts_.regular, wideTbl ? typo::kBody : typo::kCaptionTight);
        const float actH = dp(26.0f);
        const float actY = rowLocalStart.y + (rowH - actH) * 0.5f;
        ImGui::SetCursorPos(ImVec2(rowLocalStart.x + xZero, actY));
        if (DolbyOutlineButton("设置##hp_row_cfg", ImVec2(colZeroW, actH), dpiScale_, hpRowLive, kColCyan)) {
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

        ImGui::PopID();

        // Hairline separator below Row 2
        const float sep2Y = winP0.y + nextRowY + rowH + rowGap * 0.5f;
        dl->AddLine(ImVec2(tc0.x + padInX, sep2Y), ImVec2(tc1.x - padInX, sep2Y), kColHairline, 1.0f);
        nextRowY += rowH + rowGap;
    }

    // ---- ROW 3 (ALWAYS FIXED HEIGHT): SINGLE SELECTED MANUAL BAND OR CLEAN EMPTY ROW (SCHEME B!) ----
    if (proQ_.selectedBand >= 0 && proQ_.selectedBand < p.flavorPeqCount) {
        const int i = proQ_.selectedBand;
        auto& b = p.flavorPeq[i];
        auto& rb = proQ_.rowBufs[i];

        ImGui::PushID(i);
        const ImVec2 rowLocalStart(rowBaseX, nextRowY);
        const ImVec2 rp0(winP0.x + rowBaseX, winP0.y + nextRowY);
        const ImVec2 rp1(rp0.x + rowWorkW, rp0.y + rowH);
        const bool rowHov = ImGui::IsMouseHoveringRect(rp0, rp1);
        if (rowHov) nextHoveredRow = i;

        // Scheme B visual semantics:
        //  - Master ON & band enabled -> controls bright Aurora Cyan (immediately editable!)
        //  - Master OFF               -> entire row & controls muted slate-grey (consistent standby!)
        //  - Band itself bypassed     -> dimmed controls
        //  - Full-row cyan wash lights up when flavor curve is actively shaping audio
        //  - Leftmost 3 px rail strictly matches exact flavor curve color on canvas
        const bool row3Editable = masterOnNow && b.enabled;
        const bool row3CurveLit = masterOnNow && p.flavorEqEnabled && b.enabled && hasFlavorCompNow;
        const ImU32 row3Accent  = row3Editable ? kColCyan : IM_COL32(126, 148, 174, 195);

        const ImU32 flvRailCol = (flavorRunningNow && multiCurveNow && !proQ_.hideFlavorCurve)
            ? IM_COL32(178, 152, 255, b.enabled ? 235 : 95)
            : ((flavorRunningNow && !multiCurveNow && (hasFlavorCompNow || !hasHpComp) && !(hasLegendNow && proQ_.hideTotalCurve))
                   ? IM_COL32(38, 216, 246, b.enabled ? 255 : 95)
                   : IM_COL32(126, 148, 174, 155));

        dl->AddRectFilled(rp0, rp1,
                          row3CurveLit ? IM_COL32(38, 216, 246, rowHov ? 30 : 20)
                                       : IM_COL32(255, 255, 255, rowHov ? 14 : 7), dp(7.0f));
        dl->AddRectFilled(ImVec2(rp0.x, rp0.y + dp(4.0f)),
                          ImVec2(rp0.x + dp(3.0f), rp1.y - dp(4.0f)),
                          flvRailCol, dp(1.5f));

        // 1. #N Selected Band Badge
        {
            const float bh = dp(24.0f);
            ImGui::SetCursorPos(ImVec2(rowLocalStart.x + xBadge, rowLocalStart.y + (rowH - bh) * 0.5f));
            const ImVec2 bp0 = ImGui::GetCursorScreenPos();
            const ImVec2 bp1(bp0.x + colBadgeW, bp0.y + bh);
            ImGui::Dummy(ImVec2(colBadgeW, bh));
            const ImU32 bBg = !b.enabled ? IM_COL32(22, 28, 42, 165)
                                         : (masterOnNow ? IM_COL32(38, 216, 246, 42) : IM_COL32(255, 255, 255, 16));
            const ImU32 bBd = !b.enabled ? IM_COL32(100, 114, 138, 100)
                                         : (masterOnNow ? IM_COL32(38, 216, 246, 180) : IM_COL32(130, 148, 178, 115));
            dl->AddRectFilled(bp0, bp1, bBg, dp(6.0f));
            dl->AddRect(bp0, bp1, bBd, dp(6.0f));
            ImGui::PushFont(fonts_.mono ? fonts_.mono : fonts_.regular, typo::kCaptionTight);
            char bLbl[8];
            std::snprintf(bLbl, sizeof(bLbl), "#%d", i + 1);
            const ImVec2 bts = ImGui::CalcTextSize(bLbl);
            dl->AddText(ImVec2(bp0.x + (colBadgeW - bts.x) * 0.5f, bp0.y + (bh - bts.y) * 0.5f),
                        !b.enabled ? kColTextMuted : (masterOnNow ? kColCyanBright : kColTextSecondary), bLbl);
            ImGui::PopFont();
        }

        // 2. Per-Band Enable/Bypass Pill Switch (dims smoothly when EQ Master is OFF!)
        {
            const float swW = dp(34.0f);
            const float swH = dp(19.0f);
            ImGui::SetCursorPos(ImVec2(rowLocalStart.x + xTog, rowLocalStart.y + (rowH - swH) * 0.5f));
            const ImVec2 sp0 = ImGui::GetCursorScreenPos();
            const ImVec2 sp1(sp0.x + swW, sp0.y + swH);
            if (ImGui::InvisibleButton("##row_en", ImVec2(swW, swH))) {
                b.enabled = !b.enabled;
                markManualEdit(false, i);
                pushParamsAndSave(true);
            }
            const bool sHov = ImGui::IsItemHovered();
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
                DolbyTooltip("启用 / 旁路此频段", dpiScale_);
            }
            const bool swVisualOn = b.enabled && masterOnNow;
            const ImU32 sBg = swVisualOn ? IM_COL32(20, 145, 172, sHov ? 235 : 205)
                                         : (b.enabled ? IM_COL32(42, 62, 82, 165)
                                                      : IM_COL32(36, 44, 62, sHov ? 220 : 185));
            const ImU32 sBd = swVisualOn ? kColCyan : IM_COL32(115, 130, 156, 135);
            dl->AddRectFilled(sp0, sp1, sBg, swH * 0.5f);
            dl->AddRect(sp0, sp1, sBd, swH * 0.5f);
            const float knobR = swH * 0.5f - dp(2.5f);
            const float knobX = b.enabled ? (sp1.x - knobR - dp(2.5f)) : (sp0.x + knobR + dp(2.5f));
            dl->AddCircleFilled(ImVec2(knobX, sp0.y + swH * 0.5f), knobR,
                                swVisualOn ? kColTextPrimary : IM_COL32(170, 182, 202, 220), 16);
        }

        // Dim parameter editors visually when band is bypassed OR Equalizer Master is OFF
        const float rowDimMul = !b.enabled ? 0.52f : (!masterOnNow ? 0.78f : 1.0f);
        if (rowDimMul < 0.99f) ImGui::PushStyleVar(ImGuiStyleVar_Alpha, ImGui::GetStyle().Alpha * rowDimMul);

        // 3. Filter Type Segmented: [ 峰值 | 低架 | 高架 ]
        ImGui::PushFont(fonts_.regular, wideTbl ? typo::kBody : typo::kCaptionTight);
        {
            const float segH = dp(26.0f);
            ImGui::SetCursorPos(ImVec2(rowLocalStart.x + xType, rowLocalStart.y + (rowH - segH) * 0.5f));
            const char* typeLbls[3] = { "峰值", "低架", "高架" };
            int tIdx = std::clamp(b.type, 0, 2);
            if (DolbySegmented("##row_type", typeLbls, 3, &tIdx, colTypeW, segH, dpiScale_,
                               nullptr, nullptr, row3Accent)) {
                commitPendingInspectorEdit();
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

        // 4, 5, 6. IME-Safe Numeric Fields (with explicit "Q" label prefix since header row is removed!)
        ImGui::PushID(proQ_.inspectorEpoch);
        const float boxTopY = rowLocalStart.y + (rowH - dp(34.0f)) * 0.5f;
        bool fAct = false, gAct = false, qAct = false;

        ImGui::SetCursorPos(ImVec2(rowLocalStart.x + xFreq, boxTopY));
        if (DolbyInlineFloatBox("##row_fc", nullptr, "Hz", &b.freqHz, 20.0f, 20000.0f, 1000.0f,
                                0, false, true, 0.0f, 0.0f, colFreqBoxW,
                                rb.freq, sizeof(rb.freq), proQ_.inspectorEpoch,
                                fonts_.mono, dpiScale_, &fAct, nullptr, row3Accent)) {
            markManualEdit(false, i);
            pushParamsAndSave(true);
        }

        ImGui::SetCursorPos(ImVec2(rowLocalStart.x + xGain, boxTopY));
        if (DolbyInlineFloatBox("##row_gn", nullptr, "dB", &b.gainDb, -12.0f, 12.0f, 0.0f,
                                1, true, false, 0.0f, 0.0f, colGainBoxW,
                                rb.gain, sizeof(rb.gain), proQ_.inspectorEpoch,
                                fonts_.mono, dpiScale_, &gAct, nullptr, row3Accent)) {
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
        if (DolbyInlineFloatBox("##row_q", "Q", nullptr, &b.q, qMin, qMax, qDef,
                                2, false, false, 0.0f, 0.0f, colQBoxW,
                                rb.q, sizeof(rb.q), proQ_.inspectorEpoch,
                                fonts_.mono, dpiScale_, &qAct, nullptr, row3Accent)) {
            markManualEdit(false, i);
            pushParamsAndSave(true);
        }
        ImGui::PopID();

        if (fAct)      { nextActiveBand = i; nextActiveField = 0; }
        else if (gAct) { nextActiveBand = i; nextActiveField = 1; }
        else if (qAct) { nextActiveBand = i; nextActiveField = 2; }

        if (rowDimMul < 0.99f) ImGui::PopStyleVar();

        // 7. Row Actions: [ 归零 ] + [ × 删除 ]
        {
            const float actH = dp(26.0f);
            const float actY = rowLocalStart.y + (rowH - actH) * 0.5f;
            const bool isFlat = (std::abs(b.gainDb) < 0.05f);
            ImGui::SetCursorPos(ImVec2(rowLocalStart.x + xZero, actY));
            if (isFlat) ImGui::BeginDisabled();
            if (DolbyOutlineButton("归零##row_z", ImVec2(colZeroW, actH), dpiScale_, row3Editable && !isFlat, row3Accent)) {
                commitPendingInspectorEdit();
                b.gainDb = 0.0f;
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
            if (canDel && ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
                DolbyTooltip("删除此频段", dpiScale_);
            }
            if (!canDel) ImGui::EndDisabled();
        }
        ImGui::PopFont();
        ImGui::PopID();
    } else {
        // Clean empty Row 3 of identical fixed height when no node is selected (zero canvas jump!)
        ImGui::SetCursorPos(ImVec2(rowBaseX, nextRowY));
        ImGui::Dummy(ImVec2(rowWorkW, rowH));
    }

    proQ_.hoveredRowBand = nextHoveredRow;
    proQ_.activeBand = nextActiveBand;
    proQ_.activeField = nextActiveField;

    // Deferred Row 2 headphone actions
    if (wantOpenHpSettings) {
        commitPendingFlavorPreampEdit();
        commitPendingInspectorEdit();
        autoEqStore_.ensureLoaded();
        eqSubTab_ = static_cast<int>(EqSubTab::Headphone);
    } else if (wantCancelHp) {
        clearHeadphoneSelection(/*saveToDisk=*/true);
    }

    // Deferred band deletion (discard pending inspector edit if deleting activeBand!)
    if (deleteRowIdx >= 0 && deleteRowIdx < p.flavorPeqCount && p.flavorPeqCount > 1) {
        if (proQ_.activeBand == deleteRowIdx) {
            proQ_.activeField = -1;
            proQ_.activeBand = -1;
        } else {
            commitPendingInspectorEdit();
        }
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
