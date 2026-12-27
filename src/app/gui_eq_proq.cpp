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
    if (p.hpCalPeqCount != kNumGraphicEqBands) return false;
    for (int i = 0; i < kNumGraphicEqBands; ++i) {
        const auto& b = p.hpCalPeq[i];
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
        proQ_.activeBand < config_.params.hpCalPeqCount &&
        proQ_.activeBand < kMaxCustomPeqBands) {
        auto& b = config_.params.hpCalPeq[proQ_.activeBand];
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
            if (!config_.hpCalSelectedKey.empty() || config_.hpCalCustomMode) {
                config_.hpCalManualModified = true;
            }
            if (!config_.params.hpCalEqEnabled && std::abs(b.gainDb) > 0.05f) {
                config_.params.hpCalEqEnabled = true;
            }
            pushParamsAndSave(true);
        }
    }
    proQ_.activeField = -1;
    proQ_.activeBand = -1;
    ++proQ_.inspectorEpoch;
}

// =============================================================================
// EQUALIZER SUB-TAB 0: 自定义均衡 (PRO-Q INTERACTIVE PARAMETRIC CANVAS + NODE INSPECTOR)
// =============================================================================
void SpatialStageApp::renderEqualizerProQSubPage(float width, float height,
                                                 float padX, float contentW,
                                                 float topY, bool narrowTopBar) {
    (void)width;
    auto& p = config_.params;
    const bool hpBound = !config_.hpCalSelectedKey.empty() || config_.hpCalCustomMode;
    const bool isHtBypassed = (p.outputTarget != OutputTarget::Headphones) && p.hpCalBypassInHomeTheater;
    const bool pausedBySpatial = p.hpCalEqEnabled && p.hpCalBypassInHomeTheater && p.hpCalOnlyWhenSpatialOn && !p.spatialEnabled;
    const bool activelyRunning = p.hpCalEqEnabled &&
                                 (p.hpCalPeqCount > 0 || std::abs(p.hpCalUserPreampDb) > 0.01f) &&
                                 !isHtBypassed && !pausedBySpatial;

    // 1. Right-Aligned Top-Bar Actions: [导入 .txt] [清空] ([还原] when headphone bound!)
    ImGui::PushFont(fonts_.regular, narrowTopBar ? typo::kCaption : typo::kAction);
    const float bImpW = ImGui::CalcTextSize("导入 .txt").x + dp(narrowTopBar ? 16.0f : 22.0f);
    const float bClrW = std::max(dp(narrowTopBar ? 58.0f : 72.0f),
                                 ImGui::CalcTextSize("清空").x + dp(narrowTopBar ? 20.0f : 26.0f));
    const float bRstW = hpBound
        ? std::max(dp(narrowTopBar ? 58.0f : 72.0f), ImGui::CalcTextSize("还原").x + dp(narrowTopBar ? 20.0f : 26.0f))
        : 0.0f;
    const float bGap  = dp(7.0f);
    const float bH    = dp(36.0f);
    const float rightBtnsW = bImpW + bGap + bClrW + (hpBound ? (bGap + bRstW) : 0.0f);
    const float bx0 = padX + contentW - rightBtnsW;

    ImGui::SetCursorPos(ImVec2(bx0, topY + dp(1.0f)));
    if (DolbyOutlineButton("导入 .txt##proq_imp", ImVec2(bImpW, bH), dpiScale_)) {
        openHpCalFileDialog(/*asHeadphonePreset=*/false);
    }

    const bool clearDisabled = !hpBound && isStarterFlatTenBand(p) && std::abs(p.hpCalUserPreampDb) <= 0.05f;
    ImGui::SetCursorPos(ImVec2(bx0 + bImpW + bGap, topY + dp(1.0f)));
    if (clearDisabled) ImGui::BeginDisabled();
    if (DolbyOutlineButton("清空##proq_clear", ImVec2(bClrW, bH), dpiScale_, false)) {
        seedStarterTenBandEq(/*resetPreamp=*/true, /*saveToDisk=*/true);
        setHpCalToast("已清空为 10 段 0 dB 平直画布", kColCyan);
    }
    if (clearDisabled) ImGui::EndDisabled();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled | ImGuiHoveredFlags_DelayShort)) {
        DolbyTooltip("清空为 10 段平直曲线并归零 Preamp", dpiScale_);
    }

    if (hpBound) {
        const bool canRevert = config_.hpCalManualModified || std::abs(p.hpCalUserPreampDb) > 0.05f;
        ImGui::SetCursorPos(ImVec2(bx0 + bImpW + bGap + bClrW + bGap, topY + dp(1.0f)));
        if (!canRevert) ImGui::BeginDisabled();
        if (DolbyOutlineButton("还原##proq_revert", ImVec2(bRstW, bH), dpiScale_, canRevert)) {
            commitPendingInspectorEdit();
            commitPendingPreampEdit();
            p.hpCalUserPreampDb = 0.0f;
            FormatPreampText(0.0f, hpPreampBuf_, sizeof(hpPreampBuf_));
            ++preampEpoch_;
            rebuildActiveEqFromBaseBands(p.hpCalEqEnabled, /*saveToDisk=*/true, /*bumpEpoch=*/true);
            setHpCalToast("已还原为 " + config_.hpCalSelectedName + " 原始校准曲线", kColCyan);
        }
        if (!canRevert) ImGui::EndDisabled();
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled | ImGuiHoveredFlags_DelayShort)) {
            DolbyTooltip(canRevert ? "还原为当前耳机原始曲线" : "已是当前耳机原始曲线", dpiScale_);
        }
    }
    ImGui::PopFont();

    // Clamp selected band cleanly
    if (p.hpCalPeqCount <= 0) {
        proQ_.selectedBand = -1;
    } else if (proQ_.selectedBand < 0 || proQ_.selectedBand >= p.hpCalPeqCount) {
        proQ_.selectedBand = 0;
    }

    // 2. Large Interactive FabFilter Pro-Q Style Parametric Canvas (pinned on top; multi-row band list scrolls below!)
    const float bottomPad = dp(10.0f);
    const float canvasGap = dp(10.0f);
    const float canvasY = topY + dp(46.0f);
    const float availH = std::max(dp(340.0f), height - canvasY - bottomPad);
    const float canvasH = std::clamp(std::floor(availH * 0.54f), dp(205.0f), dp(360.0f));
    const float tableH  = std::max(dp(135.0f), availH - canvasH - canvasGap);

    ImGui::SetCursorPos(ImVec2(padX, canvasY));
    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    const ImVec2 p1(p0.x + contentW, p0.y + canvasH);
    ImGui::InvisibleButton("##proq_canvas", ImVec2(contentW, canvasH));
    const bool canvasHov = ImGui::IsItemHovered();
    ImDrawList* dl = ImGui::GetWindowDrawList();

    // Exact inner plot gutters (generous room for enlarged 16.5pt axis ticks & 18pt header!)
    const float plotL = p0.x + dp(60.0f);
    const float plotR = p1.x - dp(16.0f);
    const float plotT = p0.y + dp(42.0f);
    const float plotB = p1.y - dp(32.0f);
    const float plotW = std::max(dp(120.0f), plotR - plotL);
    const float plotH = std::max(dp(80.0f), plotB - plotT);
    const float midY  = plotT + plotH * 0.5f;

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
    auto gainToY = [&](float db) -> float {
        const float c = std::clamp(db, -12.0f, 12.0f);
        return midY - (c / 12.0f) * (plotH * 0.5f);
    };
    auto yToGain = [&](float y) -> float {
        const float db = ((midY - y) / (plotH * 0.5f)) * 12.0f;
        return std::clamp(std::round(db * 10.0f) * 0.1f, -12.0f, 12.0f);
    };

    // Canvas glass background & subtle protection zones (when unedited headphone preset uses them)
    dl->AddRectFilled(p0, p1, IM_COL32(11, 15, 25, 205), dp(10.0f));
    dl->AddRect(p0, p1, kColHairlineMid, dp(10.0f), 0, 1.0f);

    const bool subBassZone = hpBound && !config_.hpCalCustomMode && !config_.hpCalManualModified &&
                             config_.hpCalKeepSubBass && (config_.hpCalTargetMode == 0) &&
                             (hpUi_.activeFormFactor == HeadphoneFormFactor::OverEar ||
                              hpUi_.activeFormFactor == HeadphoneFormFactor::OnEar) &&
                             hpUi_.activeHasSameRigHd650;
    if (hpBound && !config_.hpCalCustomMode && !config_.hpCalManualModified && config_.hpCalProtectSpatialHf) {
        const float x45 = freqToX(4500.0f);
        dl->AddRectFilled(ImVec2(x45, plotT), ImVec2(plotR, plotB), IM_COL32(56, 189, 248, 12));
        dl->AddLine(ImVec2(x45, plotT), ImVec2(x45, plotB), IM_COL32(56, 189, 248, 55), 1.0f);
    }
    if (subBassZone) {
        const float x90 = freqToX(90.0f);
        dl->AddRectFilled(ImVec2(plotL, plotT), ImVec2(x90, plotB), IM_COL32(52, 211, 153, 12));
        dl->AddLine(ImVec2(x90, plotT), ImVec2(x90, plotB), IM_COL32(52, 211, 153, 50), 1.0f);
    }

    // Horizontal dB gridlines (+12 / +6 / 0 / -6 / -12) & Y-axis labels
    ImGui::PushFont(fonts_.mono ? fonts_.mono : fonts_.regular, typo::kAxisTick);
    const std::pair<float, const char*> yTicks[5] = {
        { +12.0f, "+12" }, { +6.0f, "+6" }, { 0.0f, "0 dB" }, { -6.0f, "-6" }, { -12.0f, "-12" }
    };
    for (const auto& yt : yTicks) {
        const float y = gainToY(yt.first);
        const ImU32 lineCol = (yt.first == 0.0f) ? IM_COL32(255, 255, 255, 44) : IM_COL32(255, 255, 255, 16);
        dl->AddLine(ImVec2(plotL, y), ImVec2(plotR, y), lineCol, 1.0f);
        const ImVec2 ts = ImGui::CalcTextSize(yt.second);
        dl->AddText(ImVec2(plotL - ts.x - dp(7.0f), y - ts.y * 0.5f),
                    (yt.first == 0.0f) ? kColTextSecondary : kColTextMuted, yt.second);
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

    // ---- HIT-TESTING & PRO-Q MOUSE/KEYBOARD GESTURES ----
    const ImGuiIO& io = ImGui::GetIO();
    const ImVec2 mp = io.MousePos;
    const bool anyPopupOpen = ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId);
    const float hitR = dp(14.0f);
    int hoveredBand = -1;
    if (canvasHov && !anyPopupOpen && proQ_.draggingBand < 0) {
        float bestDist = hitR;
        for (int i = 0; i < p.hpCalPeqCount; ++i) {
            const auto& b = p.hpCalPeq[i];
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
        if (hpBound) config_.hpCalManualModified = true;
        if (autoEnableIfNonZero && !p.hpCalEqEnabled &&
            bandIdx >= 0 && bandIdx < p.hpCalPeqCount && std::abs(p.hpCalPeq[bandIdx].gainDb) > 0.05f) {
            p.hpCalEqEnabled = true;
        }
    };

    if (canvasHov && !anyPopupOpen) {
        // Double-click: on node -> zero gain; on blank canvas -> insert new PK node!
        if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
            proQ_.dragCandidateBand = -1;
            proQ_.draggingBand = -1;
            if (hoveredBand >= 0) {
                commitPendingInspectorEdit();
                proQ_.selectedBand = hoveredBand;
                p.hpCalPeq[hoveredBand].gainDb = 0.0f;
                markManualEdit(false, hoveredBand);
                ++proQ_.inspectorEpoch;
                pushParamsAndSave(true);
            } else if (mp.x >= plotL && mp.x <= plotR && mp.y >= plotT && mp.y <= plotB) {
                if (p.hpCalPeqCount < kMaxCustomPeqBands) {
                    commitPendingInspectorEdit();
                    const int idx = p.hpCalPeqCount++;
                    p.hpCalPeq[idx] = { true, 0, std::round(xToFreq(mp.x)), yToGain(mp.y), 1.41f };
                    proQ_.selectedBand = idx;
                    proQ_.scrollToBand = idx;
                    markManualEdit(true, idx);
                    ++proQ_.inspectorEpoch;
                    ++p.hpCalProfileEpoch;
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
                proQ_.dragStartFreqHz = p.hpCalPeq[hoveredBand].freqHz;
                proQ_.dragLockedX = true;
                proQ_.dragLogFreq = std::log10(std::clamp(static_cast<double>(p.hpCalPeq[hoveredBand].freqHz), 20.0, 20000.0));
                proQ_.dragGainDb = p.hpCalPeq[hoveredBand].gainDb;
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

        // Mouse wheel -> adjust Q of hovered (or selected) node cleanly!
        const int wheelBand = (hoveredBand >= 0) ? hoveredBand : proQ_.selectedBand;
        if (wheelBand >= 0 && wheelBand < p.hpCalPeqCount && std::abs(io.MouseWheel) > 0.01f) {
            ImGui::SetItemKeyOwner(ImGuiKey_MouseWheelY);
            commitPendingInspectorEdit();
            auto& b = p.hpCalPeq[wheelBand];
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
        }
    }

    // Active drag state machine (2 dp deadzone + zero-teleport Shift fine-drag + 0 disk writes mid-drag!)
    if (proQ_.dragCandidateBand >= 0 && ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
        const int bi = proQ_.dragCandidateBand;
        if (bi < p.hpCalPeqCount) {
            if (proQ_.draggingBand < 0 && std::hypot(mp.x - proQ_.dragStartMouse.x, mp.y - proQ_.dragStartMouse.y) >= dp(2.0f)) {
                proQ_.draggingBand = bi;
                proQ_.lastDragMouse = mp;
            }
            if (proQ_.draggingBand == bi) {
                auto& b = p.hpCalPeq[bi];
                if (io.KeyShift) proQ_.dragUsedShift = true;
                // Gentle vertical anti-wiggle snap (Route B): dragging up/down within 10 dp keeps frequency locked;
                // dragging horizontally past 10 dp unlocks smoothly; holding Ctrl locks frequency strictly!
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
                    proQ_.dragGainDb = std::clamp(proQ_.dragGainDb - (dy / (plotH * 0.5f)) * 12.0f, -12.0f, 12.0f);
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
                    // Pure real-time publish during drag (ZERO disk writes at 60 fps!)
                    engine_.publishParams(config_.params);
                }
            }
        }
    } else if (proQ_.dragCandidateBand >= 0 || proQ_.draggingBand >= 0) {
        if (proQ_.dragMoved) {
            pushParamsAndSave(true); // Single clean disk write on mouse release!
        }
        proQ_.dragCandidateBand = -1;
        proQ_.draggingBand = -1;
        proQ_.dragMoved = false;
        proQ_.dragUsedShift = false;
        proQ_.dragLockedX = false;
    }

    // Delete/Backspace key deletes selected band (strictly guarded against active InputText!)
    if (!io.WantTextInput && !ImGui::IsAnyItemActive() && !anyPopupOpen &&
        proQ_.selectedBand >= 0 && proQ_.selectedBand < p.hpCalPeqCount &&
        (ImGui::IsKeyPressed(ImGuiKey_Delete, false) || ImGui::IsKeyPressed(ImGuiKey_Backspace, false))) {
        commitPendingInspectorEdit();
        if (p.hpCalPeqCount > 1) {
            for (int i = proQ_.selectedBand; i + 1 < p.hpCalPeqCount; ++i) {
                p.hpCalPeq[i] = p.hpCalPeq[i + 1];
            }
            --p.hpCalPeqCount;
            p.hpCalPeq[p.hpCalPeqCount] = PeqBandSpec{};
            proQ_.selectedBand = std::min(proQ_.selectedBand, p.hpCalPeqCount - 1);
            if (hpBound) config_.hpCalManualModified = true;
            ++proQ_.inspectorEpoch;
            ++p.hpCalProfileEpoch;
            pushParamsAndSave(true);
        } else {
            p.hpCalPeq[0].gainDb = 0.0f;
            if (hpBound) config_.hpCalManualModified = true;
            ++proQ_.inspectorEpoch;
            pushParamsAndSave(true);
        }
    }

    // ---- RENDER CACHED ANALYTICAL CYTOMIC TPT SVF CURVES (0 TRANSCENDENTALS/FRAME WHEN IDLE!) ----
    const double fs = static_cast<double>(std::max(engine_.sampleRate(), 44100));
    constexpr int kCurvePts = ProQUiState::kProQCurvePts;
    const int focusBand = (proQ_.draggingBand >= 0) ? proQ_.draggingBand
                        : ((hoveredBand >= 0) ? hoveredBand
                        : ((proQ_.hoveredRowBand >= 0 && proQ_.hoveredRowBand < p.hpCalPeqCount) ? proQ_.hoveredRowBand
                                                                                                 : proQ_.selectedBand));
    const bool drawSelFill = (focusBand >= 0 && focusBand < p.hpCalPeqCount &&
                              p.hpCalPeq[focusBand].enabled && std::abs(p.hpCalPeq[focusBand].gainDb) >= 0.05f);

    const EqBankCurveKey sumKey = EqBankCurveKey::make(p.hpCalPeq, p.hpCalPeqCount, 1.0f, fs);
    if (!proQ_.sumCacheValid || !(proQ_.sumCacheKey == sumKey)) {
        AutoEqCalibrator::evalBankMagDbOnLogGrid(p.hpCalPeq, p.hpCalPeqCount, 1.0f,
                                                 kCurvePts, fs, proQ_.sumCacheDb.data());
        proQ_.sumCacheKey = sumKey;
        proQ_.sumCacheValid = true;
    }

    const PeqBandSpec dummySpec{};
    const EqFocusCurveKey focusKey = EqFocusCurveKey::make(
        drawSelFill, drawSelFill ? p.hpCalPeq[focusBand] : dummySpec, fs);
    if (!proQ_.focusCacheValid || !(proQ_.focusCacheKey == focusKey)) {
        if (drawSelFill) {
            AutoEqCalibrator::evalBandMagDbOnLogGrid(p.hpCalPeq[focusBand], kCurvePts, fs, proQ_.focusCacheDb.data());
        } else {
            proQ_.focusCacheDb.fill(0.0);
        }
        proQ_.focusCacheKey = focusKey;
        proQ_.focusCacheValid = true;
    }

    ImVec2 sumPts[kCurvePts];
    ImVec2 selPts[kCurvePts];
    constexpr float kInvPts = 1.0f / static_cast<float>(kCurvePts - 1);
    for (int i = 0; i < kCurvePts; ++i) {
        const float x = plotL + (static_cast<float>(i) * kInvPts) * plotW;
        sumPts[i] = ImVec2(x, gainToY(static_cast<float>(proQ_.sumCacheDb[static_cast<size_t>(i)])));
        if (drawSelFill) {
            selPts[i] = ImVec2(x, gainToY(static_cast<float>(proQ_.focusCacheDb[static_cast<size_t>(i)])));
        }
    }

    dl->PushClipRect(ImVec2(plotL - dp(12.0f), plotT - dp(12.0f)), ImVec2(plotR + dp(12.0f), plotB + dp(12.0f)), true);

    // Individual focused band translucent bell/shelf fill (disable AA fill ONLY on contiguous quads to avoid seam stripes!)
    const ImDrawListFlags prevDlFlags = dl->Flags;
    if (drawSelFill) {
        dl->Flags &= ~ImDrawListFlags_AntiAliasedFill;
        for (int i = 0; i < kCurvePts - 1; ++i) {
            dl->AddQuadFilled(selPts[i], selPts[i + 1], ImVec2(selPts[i + 1].x, midY), ImVec2(selPts[i].x, midY),
                              IM_COL32(139, 92, 246, 38));
        }
        dl->Flags = prevDlFlags;
        dl->AddPolyline(selPts, kCurvePts, IM_COL32(167, 139, 250, 155), dp(1.4f), 0);
    }

    // Combined EQ curve area wash & luminous stroke
    if (activelyRunning) {
        dl->Flags &= ~ImDrawListFlags_AntiAliasedFill;
        for (int i = 0; i < kCurvePts - 1; ++i) {
            dl->AddQuadFilled(sumPts[i], sumPts[i + 1], ImVec2(sumPts[i + 1].x, midY), ImVec2(sumPts[i].x, midY),
                              IM_COL32(38, 216, 246, 32));
        }
        dl->Flags = prevDlFlags;
        dl->AddPolyline(sumPts, kCurvePts, kColCyan, dp(2.4f), 0);
    } else if (isHtBypassed || pausedBySpatial) {
        dl->AddPolyline(sumPts, kCurvePts, IM_COL32(251, 191, 36, 155), dp(2.0f), 0);
    } else {
        dl->AddPolyline(sumPts, kCurvePts, IM_COL32(130, 146, 174, 145), dp(2.0f), 0);
    }

    // Interactive circular control handles (draw selected node LAST so it's always topmost!)
    auto drawNodeHandle = [&](int i) {
        const auto& b = p.hpCalPeq[i];
        const ImVec2 nc(freqToX(b.freqHz), gainToY(b.gainDb));
        const bool isSel = (i == proQ_.selectedBand);
        const bool isHov = (i == hoveredBand || i == proQ_.draggingBand || i == proQ_.hoveredRowBand);
        const bool nonZero = b.enabled && (std::abs(b.gainDb) >= 0.05f);
        const float r = isSel ? dp(11.5f) : (isHov ? dp(10.6f) : dp(9.5f));

        if (isSel || isHov) {
            dl->AddCircleFilled(nc, r + dp(5.0f),
                                !b.enabled ? IM_COL32(150, 165, 190, 26)
                                           : (isSel ? IM_COL32(38, 216, 246, 52) : IM_COL32(255, 255, 255, 28)), 24);
        }
        const ImU32 fillCol = !b.enabled ? IM_COL32(14, 18, 28, 175)
                                         : (isSel ? IM_COL32(18, 44, 64, 245)
                                                  : (nonZero ? IM_COL32(16, 32, 50, 238) : IM_COL32(18, 24, 38, 220)));
        const ImU32 rimCol  = !b.enabled ? IM_COL32(110, 124, 148, 130)
                                         : (isSel ? kColCyanBright
                                                  : (nonZero ? kColCyan : IM_COL32(142, 160, 190, 185)));
        dl->AddCircleFilled(nc, r, fillCol, 24);
        dl->AddCircle(nc, r, rimCol, 24, isSel ? dp(2.0f) : dp(1.4f));

        // Crisp band number inside circle
        ImGui::PushFont(fonts_.mono ? fonts_.mono : fonts_.regular, typo::kNodeBadge);
        char nBuf[8];
        std::snprintf(nBuf, sizeof(nBuf), "%d", i + 1);
        const ImVec2 nts = ImGui::CalcTextSize(nBuf);
        dl->AddText(ImVec2(nc.x - nts.x * 0.5f, nc.y - nts.y * 0.5f),
                    !b.enabled ? IM_COL32(115, 128, 150, 165)
                               : (isSel ? kColCyanBright : (nonZero ? kColTextPrimary : kColTextSecondary)), nBuf);
        ImGui::PopFont();
    };
    for (int i = 0; i < p.hpCalPeqCount; ++i) {
        if (i != proQ_.selectedBand) drawNodeHandle(i);
    }
    if (proQ_.selectedBand >= 0 && proQ_.selectedBand < p.hpCalPeqCount) {
        drawNodeHandle(proQ_.selectedBand);
    }
    dl->PopClipRect();

    // Floating live readout pill right above hovered/dragged node
    const int tipBand = (proQ_.draggingBand >= 0) ? proQ_.draggingBand : hoveredBand;
    if (tipBand >= 0 && tipBand < p.hpCalPeqCount && !anyPopupOpen) {
        const auto& b = p.hpCalPeq[tipBand];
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
        dl->AddRectFilled(ImVec2(bx, by), ImVec2(bx + bw, by + bh), IM_COL32(10, 16, 28, 240), dp(6.0f));
        dl->AddRect(ImVec2(bx, by), ImVec2(bx + bw, by + bh), IM_COL32(38, 216, 246, 175), dp(6.0f));
        dl->AddText(ImVec2(bx + dp(8.0f), by + dp(4.0f)), kColCyanBright, tipBuf);
        ImGui::PopFont();
    }

    // Top-left gesture legend & top-right transparent status pill inside canvas header (large & crisp!)
    const char* legendTxt = (plotW < dp(820.0f))
        ? "拖圆点调频点/增益 · 滚轮调 Q · 双击加点"
        : "拖圆点调频点/增益 · 滚轮调 Q · 双击空白加点 · 右键更多";
    ImGui::PushFont(fonts_.regular, (plotW < dp(820.0f)) ? typo::kLegendCompact : typo::kCaption);
    const float legendW = ImGui::CalcTextSize(legendTxt).x;
    dl->AddText(ImVec2(plotL, p0.y + dp(8.0f)), IM_COL32(154, 170, 196, 225), legendTxt);
    ImGui::PopFont();

    ImGui::PushFont(fonts_.regular, (plotW < dp(820.0f)) ? typo::kLegendCompact : typo::kCaption);
    const float maxPillTotalW = std::max(dp(180.0f), (p1.x - dp(10.0f)) - (plotL + legendW + dp(12.0f)));
    std::string pillMsg;
    ImU32 pillCol = kColTextMuted;
    if (isHtBypassed && p.hpCalEqEnabled) {
        pillMsg = "家庭影院模式 · 耳机校准已旁路";
        pillCol = kColAmber;
    } else if (pausedBySpatial) {
        pillMsg = "原声模式 · 耳机优化已暂停";
        pillCol = kColAmber;
    } else if (activelyRunning) {
        float autoLoudDb = 0.0f, totalPreDb = 0.0f;
        getCachedHpCalPreampBreakdown(fs, autoLoudDb, totalPreDb);
        if (std::abs(autoLoudDb) < 0.05f) autoLoudDb = 0.0f;
        const float userPre = std::isfinite(p.hpCalUserPreampDb) ? p.hpCalUserPreampDb : 0.0f;
        char gBuf[64];
        if (std::abs(userPre) >= 0.05f) {
            std::snprintf(gBuf, sizeof(gBuf), "等响 %+.1f · Preamp %+.1f dB", autoLoudDb, userPre);
        } else {
            std::snprintf(gBuf, sizeof(gBuf), "自动等响 %+.1f dB", autoLoudDb);
        }
        if (hpBound) {
            const std::string suffix = std::string(config_.hpCalManualModified ? " (已微调) · " : " · ") + gBuf;
            const float availHpW = std::max(dp(120.0f), maxPillTotalW - dp(22.0f) - ImGui::CalcTextSize(suffix.c_str()).x);
            pillMsg = TruncateUtf8ToWidth(config_.hpCalSelectedName, availHpW) + suffix;
        } else {
            pillMsg = gBuf;
        }
        pillCol = kColCyan;
    } else if (hpBound) {
        const std::string suffix = " · 已关闭（预览）";
        const float availHpW = std::max(dp(120.0f), maxPillTotalW - dp(22.0f) - ImGui::CalcTextSize(suffix.c_str()).x);
        pillMsg = TruncateUtf8ToWidth(config_.hpCalSelectedName, availHpW) + suffix;
        pillCol = kColTextMuted;
    } else {
        pillMsg = "已关闭 · 拖动任意节点自动开启";
        pillCol = kColTextMuted;
    }
    const float pillW = ImGui::CalcTextSize(pillMsg.c_str()).x + dp(22.0f);
    DrawStatusPill(dl, ImVec2(p1.x - pillW - dp(10.0f), p0.y + dp(6.0f)), pillMsg.c_str(), pillCol, dpiScale_);
    ImGui::PopFont();

    // Right-click node context popup
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(dp(10.0f), dp(8.0f)));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, dp(8.0f));
    ImGui::PushStyleColor(ImGuiCol_PopupBg, ImVec4(0.075f, 0.098f, 0.150f, 0.985f));
    ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0.149f, 0.847f, 0.965f, 0.45f));
    if (ImGui::BeginPopup("##proq_node_ctx")) {
        const int ci = proQ_.contextBand;
        if (ci >= 0 && ci < p.hpCalPeqCount) {
            auto& cb = p.hpCalPeq[ci];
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
                    ++p.hpCalProfileEpoch;
                    pushParamsAndSave(true);
                }
            }
            if (ImGui::MenuItem("低架滤波 (LS)", nullptr, cb.type == 1)) {
                if (cb.type != 1) {
                    cb.type = 1;
                    cb.q = (cb.q > 2.0f) ? 0.71f : clampBandQForType(1, cb.q);
                    markManualEdit(false, ci);
                    ++proQ_.inspectorEpoch;
                    ++p.hpCalProfileEpoch;
                    pushParamsAndSave(true);
                }
            }
            if (ImGui::MenuItem("高架滤波 (HS)", nullptr, cb.type == 2)) {
                if (cb.type != 2) {
                    cb.type = 2;
                    cb.q = (cb.q > 2.0f) ? 0.71f : clampBandQForType(2, cb.q);
                    markManualEdit(false, ci);
                    ++proQ_.inspectorEpoch;
                    ++p.hpCalProfileEpoch;
                    pushParamsAndSave(true);
                }
            }
            ImGui::Separator();
            if (ImGui::MenuItem("删除此频段", nullptr, false, p.hpCalPeqCount > 1)) {
                for (int i = ci; i + 1 < p.hpCalPeqCount; ++i) p.hpCalPeq[i] = p.hpCalPeq[i + 1];
                --p.hpCalPeqCount;
                p.hpCalPeq[p.hpCalPeqCount] = PeqBandSpec{};
                proQ_.selectedBand = std::min(proQ_.selectedBand, p.hpCalPeqCount - 1);
                if (hpBound) config_.hpCalManualModified = true;
                ++proQ_.inspectorEpoch;
                ++p.hpCalProfileEpoch;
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
    const float hdrH = dp(42.0f);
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
        const float addBtnH = dp(30.0f);
        const float addBtnX = padX + contentW - padInX - addBtnW;
        const bool canAdd = (p.hpCalPeqCount < kMaxCustomPeqBands);
        ImGui::SetCursorPos(ImVec2(addBtnX, tableY + (hdrH - addBtnH) * 0.5f));
        if (!canAdd) ImGui::BeginDisabled();
        if (DolbyOutlineButton(addLbl, ImVec2(addBtnW, addBtnH), dpiScale_, p.hpCalPeqCount == 0)) {
            commitPendingInspectorEdit();
            const int idx = p.hpCalPeqCount++;
            const float nf = pickSmartNewBandFreq(p.hpCalPeq, idx);
            p.hpCalPeq[idx] = { true, 0, nf, 0.0f, 1.41f };
            proQ_.selectedBand = idx;
            proQ_.scrollToBand = idx;
            if (hpBound) config_.hpCalManualModified = true;
            ++proQ_.inspectorEpoch;
            ++p.hpCalProfileEpoch;
            pushParamsAndSave(true);
        }
        if (!canAdd) ImGui::EndDisabled();
        ImGui::PopFont();

        ImGui::PushFont(fonts_.mono ? fonts_.mono : fonts_.regular, typo::kCaptionTight);
        char cntBuf[24];
        std::snprintf(cntBuf, sizeof(cntBuf), "%d / %d", p.hpCalPeqCount, kMaxCustomPeqBands);
        const ImVec2 cntTs = ImGui::CalcTextSize(cntBuf);
        dl->AddText(ImVec2(winP0.x + addBtnX - cntTs.x - dp(10.0f),
                           winP0.y + hdrMidY - cntTs.y * 0.5f),
                    kColTextMuted, cntBuf);
        ImGui::PopFont();

        dl->AddLine(ImVec2(tc0.x + padInX, tc0.y + hdrH),
                    ImVec2(tc1.x - padInX, tc0.y + hdrH), kColHairlineMid, 1.0f);
    }

    // ---- SCROLLABLE MULTI-ROW BAND LIST ----
    const float listTopY = tableY + hdrH + dp(4.0f);
    const float listH = std::max(dp(64.0f), tableH - hdrH - dp(10.0f));
    ImGui::SetCursorPos(ImVec2(padX + padInX, listTopY));
    ImGui::BeginChild("##proq_band_rows", ImVec2(innerW, listH), ImGuiChildFlags_None);
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(dp(6.0f), dp(2.0f)));

    int nextHoveredRow = -1;
    int nextActiveBand = -1;
    int nextActiveField = -1;
    int deleteRowIdx = -1;

    if (p.hpCalPeqCount <= 0) {
        ImGui::PushFont(fonts_.regular, typo::kBody);
        ImGui::SetCursorPosY(ImGui::GetCursorPosY() + dp(12.0f));
        ImGui::TextDisabled("当前没有频段，双击画布空白处或点击右上角「+ 新增频段」添加");
        ImGui::PopFont();
    } else {
        ImDrawList* rdl = ImGui::GetWindowDrawList();
        const float fullRowW = ImGui::GetContentRegionAvail().x;
        const float rowH = dp(42.0f);
        const bool childHov = ImGui::IsWindowHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem);

        for (int i = 0; i < p.hpCalPeqCount; ++i) {
            auto& b = p.hpCalPeq[i];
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

            // Row background wash + selected cyan left rail
            if (isSel) {
                rdl->AddRectFilled(rp0, rp1, IM_COL32(38, 216, 246, 26), dp(7.0f));
                rdl->AddRectFilled(ImVec2(rp0.x, rp0.y + dp(4.0f)),
                                   ImVec2(rp0.x + dp(3.0f), rp1.y - dp(4.0f)), kColCyan, dp(1.5f));
            } else if (rowHov) {
                rdl->AddRectFilled(rp0, rp1, IM_COL32(255, 255, 255, 13), dp(7.0f));
            }

            // 1. Clickable #N Band Badge (selects band & scrolls/focuses on canvas)
            {
                const float bh = dp(26.0f);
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
                                             : (isSel ? IM_COL32(38, 216, 246, 40)
                                                      : (bHov ? IM_COL32(255, 255, 255, 22) : IM_COL32(255, 255, 255, 10)));
                const ImU32 bBd = !b.enabled ? IM_COL32(100, 114, 138, 100)
                                             : (isSel ? IM_COL32(38, 216, 246, 175) : IM_COL32(130, 148, 178, 105));
                rdl->AddRectFilled(bp0, bp1, bBg, dp(6.0f));
                rdl->AddRect(bp0, bp1, bBd, dp(6.0f));
                ImGui::PushFont(fonts_.mono ? fonts_.mono : fonts_.regular, typo::kCaptionTight);
                char bLbl[8];
                std::snprintf(bLbl, sizeof(bLbl), "#%d", i + 1);
                const ImVec2 bts = ImGui::CalcTextSize(bLbl);
                rdl->AddText(ImVec2(bp0.x + (colBadgeW - bts.x) * 0.5f, bp0.y + (bh - bts.y) * 0.5f),
                             !b.enabled ? kColTextMuted : (isSel ? kColCyanBright : kColTextPrimary), bLbl);
                ImGui::PopFont();
            }

            // 2. Compact Per-Band Enable/Bypass Pill Switch (0-click smooth SVF fade!)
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
                const ImU32 sBg = b.enabled ? IM_COL32(20, 145, 172, sHov ? 235 : 205)
                                            : IM_COL32(36, 44, 62, sHov ? 220 : 185);
                const ImU32 sBd = b.enabled ? kColCyan : IM_COL32(115, 130, 156, 135);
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
                const float segH = dp(30.0f);
                ImGui::SetCursorPos(ImVec2(rowLocalStart.x + xType, rowLocalStart.y + (rowH - segH) * 0.5f));
                const char* typeLbls[3] = { "峰值", "低架", "高架" };
                int tIdx = std::clamp(b.type, 0, 2);
                if (DolbySegmented("##row_type", typeLbls, 3, &tIdx, colTypeW, segH, dpiScale_)) {
                    commitPendingInspectorEdit();
                    proQ_.selectedBand = i;
                    if (b.type != tIdx) {
                        b.type = tIdx;
                        if (tIdx != 0) b.q = (b.q > 2.0f) ? 0.71f : clampBandQForType(tIdx, b.q);
                        markManualEdit(false, i);
                        ++proQ_.inspectorEpoch;
                        ++p.hpCalProfileEpoch;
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
                                    fonts_.mono, dpiScale_, &fAct, nullptr)) {
                proQ_.selectedBand = i;
                markManualEdit(false, i);
                pushParamsAndSave(true);
            }

            ImGui::SetCursorPos(ImVec2(rowLocalStart.x + xGain, boxTopY));
            if (DolbyInlineFloatBox("##row_gn", nullptr, "dB", &b.gainDb, -12.0f, 12.0f, 0.0f,
                                    1, true, false, 0.0f, 0.0f, colGainBoxW,
                                    rb.gain, sizeof(rb.gain), proQ_.inspectorEpoch,
                                    fonts_.mono, dpiScale_, &gAct, nullptr)) {
                proQ_.selectedBand = i;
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
                                    fonts_.mono, dpiScale_, &qAct, nullptr)) {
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
                const float actH = dp(30.0f);
                const float actY = rowLocalStart.y + (rowH - actH) * 0.5f;
                const bool isFlat = (std::abs(b.gainDb) < 0.05f);
                ImGui::SetCursorPos(ImVec2(rowLocalStart.x + xZero, actY));
                if (isFlat) ImGui::BeginDisabled();
                if (DolbyOutlineButton("归零##row_z", ImVec2(colZeroW, actH), dpiScale_)) {
                    commitPendingInspectorEdit();
                    b.gainDb = 0.0f;
                    proQ_.selectedBand = i;
                    markManualEdit(false, i);
                    ++proQ_.inspectorEpoch;
                    pushParamsAndSave(true);
                }
                if (isFlat) ImGui::EndDisabled();

                ImGui::SetCursorPos(ImVec2(rowLocalStart.x + xDel, actY));
                const bool canDel = (p.hpCalPeqCount > 1);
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

    // Deferred band deletion (never mutates array during ImGui row iteration!)
    if (deleteRowIdx >= 0 && deleteRowIdx < p.hpCalPeqCount && p.hpCalPeqCount > 1) {
        commitPendingInspectorEdit();
        for (int i = deleteRowIdx; i + 1 < p.hpCalPeqCount; ++i) {
            p.hpCalPeq[i] = p.hpCalPeq[i + 1];
        }
        --p.hpCalPeqCount;
        p.hpCalPeq[p.hpCalPeqCount] = PeqBandSpec{};
        if (proQ_.selectedBand >= p.hpCalPeqCount) {
            proQ_.selectedBand = p.hpCalPeqCount - 1;
        } else if (proQ_.selectedBand > deleteRowIdx) {
            --proQ_.selectedBand;
        }
        if (hpBound) config_.hpCalManualModified = true;
        ++proQ_.inspectorEpoch;
        ++p.hpCalProfileEpoch;
        pushParamsAndSave(true);
    }
}

}  // namespace spatial
