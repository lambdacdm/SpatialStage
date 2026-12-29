#include "app/gui_app.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <string>

#include "app/gui_eq_internal.h"
#include "app/ui_typography.h"
#include "app/ui_widgets.h"
#include "app/win32_shell_utils.h"
#include "dsp/eq_bank.h"
#include "imgui.h"

namespace spatial {

using namespace ui;
using namespace eq_ui;

void SpatialStageApp::initAutoEqUi() {
    autoEqStore_.setSmokeTestMode(smokeTestMode_);
    const bool savedMasterBypass = config_.params.eqMasterBypass;
    config_.params.hpCalEqStrength = 1.0f; // WYSIWYG nodes on Pro-Q canvas!
    // Headphone page uses pure BS.1770 auto-loudness (no manual Preamp UI -> enforce 0 dB at startup!)
    config_.params.hpCalUserPreampDb = 0.0f;

    const bool hpBound = isHeadphoneBound();
    config_.params.hpCalBypassInHomeTheater = hpBound;

    // Lazy loading: keep startup strictly <5 ms! Only load embedded catalog immediately if a saved model needs resolution.
    if (!config_.hpCalSelectedKey.empty() && !config_.hpCalCustomMode) {
        if (autoEqStore_.ensureLoaded()) {
            AutoEqCatalogItem item{};
            if (autoEqStore_.findByKey(config_.hpCalSelectedKey, item)) {
                hpUi_.activeFormFactor = item.formFactor;
                hpUi_.activeHasSameRigHd650 = (item.hd650EntryIdx >= 0);
                if (config_.hpCalBaseCount == 0 && item.hasRawProfile && !config_.hpCalManualModified) {
                    applySelectedHeadphoneCalibration(config_.params.hpCalEqEnabled, false);
                }
            }
        }
    } else if (config_.hpCalCustomMode && config_.hpCalCustomRawCount > 0) {
        if (config_.hpCalBaseCount == 0) {
            config_.hpCalBaseCount = std::clamp(config_.hpCalCustomRawCount, 0, kMaxCustomPeqBands);
            for (int i = 0; i < config_.hpCalBaseCount; ++i) {
                config_.hpCalBaseBands[static_cast<size_t>(i)] = config_.hpCalCustomRawPeq[static_cast<size_t>(i)];
            }
        }
        if (config_.params.hpCalPeqCount == 0 && !config_.hpCalManualModified) {
            rebuildActiveEqFromBaseBands(config_.params.hpCalEqEnabled, false, false);
        }
    }

    // Ensure Stage-B Flavor Pro-Q canvas always opens with 10 clean 0 dB nodes if empty (bit-exact bypass when 0 dB!)
    if (config_.params.flavorPeqCount == 0) {
        seedStarterTenBandEq(/*resetPreamp=*/false, /*saveToDisk=*/false);
    }
    FormatPreampText(config_.params.flavorUserPreampDb, flavorPreampBuf_, sizeof(flavorPreampBuf_));

    // Preserve persisted Master Bypass state cleanly across startup init
    config_.params.eqMasterBypass = savedMasterBypass;
    engine_.publishParams(config_.params);

    // Default to no band selected so mouse wheel on blank canvas zooms Y-axis immediately!
    proQ_.selectedBand = -1;
    hpUi_.popupSearchDirty = true;
    hpUi_.pageSearchDirty = true;
}

bool SpatialStageApp::isHeadphoneBound() const noexcept {
    return !config_.hpCalSelectedKey.empty() || config_.hpCalCustomMode;
}

bool SpatialStageApp::isEqMasterOn() const noexcept {
    const auto& p = config_.params;
    const bool isHt = (p.outputTarget != OutputTarget::Headphones);
    const bool hpOn = !isHt && isHeadphoneBound() && p.hpCalEqEnabled;
    return !p.eqMasterBypass && (p.flavorEqEnabled || hpOn);
}

void SpatialStageApp::setEqMasterOn(bool on) {
    commitPendingInspectorEdit();
    commitPendingFlavorPreampEdit();
    auto& p = config_.params;
    const bool isHt = (p.outputTarget != OutputTarget::Headphones);
    if (gameEqOverlayActive_) {
        gameEqOverlayActive_ = false;
        gamePresetResolver_.notifyUserManualEqChange(appMonotonicMs());
        gamePresetDirty_ = true;
    }
    if (!on) {
        p.eqMasterBypass = true;
    } else {
        p.eqMasterBypass = false;
        const bool hpActiveLayer = !isHt && isHeadphoneBound() && p.hpCalEqEnabled;
        if (!p.flavorEqEnabled && !hpActiveLayer) {
            if (!isHt && isHeadphoneBound()) {
                p.hpCalEqEnabled = true;
            } else {
                p.flavorEqEnabled = true;
            }
        }
    }
    eqCaches_.combinedPreampValid = false;
    pushParamsAndSave(true);
}

void SpatialStageApp::clearHeadphoneSelection(bool saveToDisk) {
    commitPendingInspectorEdit();
    hpUi_.pendingCloudGen = 0; // Cancel any in-flight cloud download cleanly!
    config_.hpCalSelectedKey.clear();
    config_.hpCalSelectedName.clear();
    config_.hpCalSelectedSource.clear();
    config_.hpCalCustomMode = false;
    config_.hpCalCustomLabel.clear();
    config_.hpCalCustomRawCount = 0;
    config_.hpCalCustomRawPreampDb = 0.0f;
    config_.hpCalBaseCount = 0;
    config_.hpCalBaseBands.fill(PeqBandSpec{});
    config_.hpCalCustomRawPeq.fill(PeqBandSpec{});
    config_.hpCalManualModified = false;
    hpUi_.activeFormFactor = HeadphoneFormFactor::OverEar;
    hpUi_.activeHasSameRigHd650 = false;

    auto& p = config_.params;
    p.hpCalEqEnabled = false;
    p.hpCalPeqCount = 0;
    for (int i = 0; i < kMaxCustomPeqBands; ++i) p.hpCalPeq[i] = PeqBandSpec{};
    p.hpCalPeqPreampDb = 0.0f;
    p.hpCalUserPreampDb = 0.0f;
    p.hpCalBypassInHomeTheater = false;
    ++p.hpCalProfileEpoch;

    // If no manual/preset flavor EQ is active, cleanly return EQ Master to OFF
    // (avoid leaking headphone-only manual Preamp into flavor state when flavorEqEnabled is false!)
    const auto& sp = activeSceneProfile();
    bool hasNonFlatFlavor = (p.flavorEqEnabled && std::abs(p.flavorUserPreampDb) >= 0.05f) ||
                            (sp.flavorPresetId != EqPresetId::None) ||
                            (sp.activeCustomEqSlot >= 0) ||
                            gameEqOverlayActive_;
    if (!hasNonFlatFlavor) {
        for (int i = 0; i < p.flavorPeqCount; ++i) {
            if (p.flavorPeq[i].enabled && std::abs(p.flavorPeq[i].gainDb) >= 0.05f) {
                hasNonFlatFlavor = true;
                break;
            }
        }
    }
    if (!hasNonFlatFlavor) {
        p.flavorEqEnabled = false;
        p.flavorUserPreampDb = 0.0f;
        p.eqMasterBypass = false;
    }

    if (config_.hpCalApplyAllScenes) {
        ConfigStore::mirrorLiveHeadphoneToAllScenes(config_);
    } else {
        ConfigStore::captureHeadphoneConfig(
            config_.sceneHeadphones[static_cast<size_t>(activeSceneSlot())], config_);
    }
    eqCaches_.hpPlotValid = false;
    eqCaches_.preampValid = false;
    eqCaches_.combinedPreampValid = false;
    proQ_.hpOverlayCacheValid = false;
    proQ_.hideHpCurve = false;
    proQ_.hideFlavorCurve = false;
    pushParamsAndSave(saveToDisk);
}

void SpatialStageApp::syncHeadphoneUiAfterSceneChange() {
    hpUi_.activeFormFactor = HeadphoneFormFactor::OverEar;
    hpUi_.activeHasSameRigHd650 = false;
    if (!config_.hpCalSelectedKey.empty() && !config_.hpCalCustomMode) {
        if (autoEqStore_.ensureLoaded()) {
            AutoEqCatalogItem item{};
            if (autoEqStore_.findByKey(config_.hpCalSelectedKey, item)) {
                hpUi_.activeFormFactor = item.formFactor;
                hpUi_.activeHasSameRigHd650 = (item.hd650EntryIdx >= 0);
            }
        }
    }
    eqCaches_.hpPlotValid = false;
    eqCaches_.preampValid = false;
    eqCaches_.combinedPreampValid = false;
    proQ_.hpOverlayCacheValid = false;
}

// =============================================================================
// VIEW 2: 均衡 (UNIFIED MASTER HEADER + PROMINENT HEADPHONE ENTRY & CANCEL BUTTON)
// =============================================================================
void SpatialStageApp::renderPageEqualizer(float width, float height) {
    ImGui::BeginChild("##page_eq", ImVec2(width, height), ImGuiChildFlags_None,
                      ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);

    const float padX = (width < dp(900.0f)) ? dp(22.0f) : dp(34.0f);
    const float contentW = width - padX * 2.0f;
    const float topY = dp(12.0f);
    const bool narrowTopBar = (contentW < dp(920.0f));
    const bool isHt = (config_.params.outputTarget != OutputTarget::Headphones);

    if (isHt && eqSubTab_ != 0) {
        eqSubTab_ = 0;
    }

    const bool isHeadphoneView = (eqSubTab_ == static_cast<int>(EqSubTab::Headphone));
    const bool hpBound = isHeadphoneBound();
    const float hdrH = dp(36.0f);
    const float togH = std::round(28.0f * dpiScale_);

    // Pre-compute exact right-side action cluster width so the prominent Headphone CTA button NEVER collides!
    float rightBtnsW = 0.0f;
    ImGui::PushFont(fonts_.regular, narrowTopBar ? typo::kCaption : typo::kAction);
    if (isHeadphoneView) {
        const float bImpW = ImGui::CalcTextSize(narrowTopBar ? "导入" : "导入 .txt").x + dp(narrowTopBar ? 16.0f : 22.0f);
        const float bPstW = ImGui::CalcTextSize("粘贴").x + dp(narrowTopBar ? 16.0f : 22.0f);
        const float bDefW = std::max(dp(narrowTopBar ? 58.0f : 72.0f),
                                     ImGui::CalcTextSize("还原").x + dp(narrowTopBar ? 20.0f : 26.0f));
        rightBtnsW = bImpW + dp(7.0f) + bPstW + dp(7.0f) + bDefW;
    } else {
        const float bSavW = ImGui::CalcTextSize(narrowTopBar ? "存为" : "存为槽位").x + dp(narrowTopBar ? 16.0f : 22.0f);
        const float bImpW = ImGui::CalcTextSize(narrowTopBar ? "导入" : "导入 .txt").x + dp(narrowTopBar ? 16.0f : 22.0f);
        const float bClrW = std::max(dp(narrowTopBar ? 54.0f : 66.0f),
                                     ImGui::CalcTextSize("清空").x + dp(narrowTopBar ? 16.0f : 22.0f));
        rightBtnsW = bSavW + dp(6.0f) + bImpW + dp(6.0f) + bClrW;
    }
    ImGui::PopFont();

    // 1) Left Bold Page Title (matches 听觉校准 header hierarchy!)
    const char* pageTitle = isHt ? "音箱均衡" : "均衡器";
    ImGui::PushFont(fonts_.bold ? fonts_.bold : fonts_.regular, typo::kCardTitle);
    const float titleW = ImGui::CalcTextSize(pageTitle).x;
    const float titleH = ImGui::GetTextLineHeight();
    ImGui::SetCursorPos(ImVec2(padX, topY + (hdrH - titleH) * 0.5f));
    ImGui::TextColored(ImVec4(0.96f, 0.98f, 1.0f, 1.0f), "%s", pageTitle);
    if (isHt && ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
        DolbyTooltip("作用于多声道物理音箱", dpiScale_);
    }
    ImGui::PopFont();

    // 2) Unified EQ Master Toggle (controls BOTH Headphone EQ & Curve/Preset EQ seamlessly!)
    const float togX = padX + titleW + dp(narrowTopBar ? 10.0f : 14.0f);
    const char* togOnLbl  = narrowTopBar ? "开" : "已开启";
    const char* togOffLbl = narrowTopBar ? "关" : "已关闭";
    ImGui::PushFont(fonts_.regular, typo::kControl);
    const float togW = CalcDolbyToggleWidth(togOnLbl, togOffLbl, dpiScale_);
    ImGui::SetCursorPos(ImVec2(togX, topY + (hdrH - togH) * 0.5f));
    bool masterOn = isEqMasterOn();
    if (DolbyToggle("##eq_master_on", &masterOn, togOnLbl, togOffLbl, dpiScale_)) {
        setEqMasterOn(masterOn);
    }
    ImGui::PopFont();

    // 3) Horizontally Centered Fixed-Width Cyan Navigation Button (EXACT same X/Y/Width on BOTH views; NO hover tip!)
    if (!isHt) {
        const float minNavX = togX + togW + dp(narrowTopBar ? 10.0f : 14.0f);
        const float rightLimitX = padX + contentW - rightBtnsW - dp(10.0f);
        const float maxNavW = std::max(dp(150.0f), rightLimitX - minNavX);
        const float desiredNavW = dp(narrowTopBar ? 204.0f : 230.0f);
        const float navW = std::min(desiredNavW, maxNavW);
        const float centeredNavX = std::round(padX + (contentW - navW) * 0.5f);
        const float navX = std::clamp(centeredNavX, minNavX, std::max(minNavX, rightLimitX - navW));

        const float iconR = dp(6.6f);
        const float chevR = dp(4.5f);
        const float gapIcon = dp(7.5f);
        const float gapChev = dp(7.0f);

        ImGui::PushFont(fonts_.bold ? fonts_.bold : fonts_.regular, narrowTopBar ? typo::kCaption : typo::kAction);
        const char* navLbl = isHeadphoneView ? "返回均衡器" : "进入耳机优化设置";
        const ImVec2 lts = ImGui::CalcTextSize(navLbl);

        ImGui::SetCursorPos(ImVec2(navX, topY));
        const ImVec2 bp0 = ImGui::GetCursorScreenPos();
        const ImVec2 bp1(bp0.x + navW, bp0.y + hdrH);
        const bool navClicked = ImGui::InvisibleButton("##eq_hp_nav_btn", ImVec2(navW, hdrH));
        const bool navHov = ImGui::IsItemHovered();
        const bool navAct = ImGui::IsItemActive();

        ImDrawList* dl = ImGui::GetWindowDrawList();
        const bool hpActiveVisual = hpBound && config_.params.hpCalEqEnabled && !config_.params.eqMasterBypass;
        const bool hpPausedVisual = hpActiveVisual && config_.params.hpCalOnlyWhenSpatialOn && !config_.params.spatialEnabled;
        const ImU32 bgCol = navAct ? IM_COL32(38, 216, 246, 74)
                                   : IM_COL32(28, 134, 174, navHov ? 68 : 46);
        const ImU32 bdCol = IM_COL32(78, 228, 255, navHov ? 248 : 202);
        const ImU32 icCol = kColCyanBright;
        const ImU32 txCol = kColTextPrimary;

        dl->AddRectFilled(bp0, bp1, bgCol, dp(8.0f));
        dl->AddRect(bp0, bp1, bdCol, dp(8.0f), 0, 1.3f);
        if (!isHeadphoneView && hpActiveVisual && !hpPausedVisual) {
            const float glowW = std::min(navW * 0.48f, dp(88.0f));
            dl->AddRectFilled(ImVec2(bp0.x + (navW - glowW) * 0.5f, bp1.y - dp(2.2f)),
                              ImVec2(bp0.x + (navW + glowW) * 0.5f, bp1.y), kColCyanBright, 1.2f);
        }

        const float cy = bp0.y + hdrH * 0.5f;
        if (isHeadphoneView) {
            const float grpW = chevR * 2.0f + gapIcon + lts.x;
            const float gx = bp0.x + (navW - grpW) * 0.5f;
            DrawVectorIcon(dl, VectorIcon::ChevronLeft, ImVec2(gx + chevR, cy), chevR, icCol, dpiScale_);
            dl->AddText(ImVec2(gx + chevR * 2.0f + gapIcon, cy - lts.y * 0.5f), txCol, navLbl);
        } else {
            const float grpW = iconR * 2.0f + gapIcon + lts.x + gapChev + chevR * 2.0f;
            const float gx = bp0.x + (navW - grpW) * 0.5f;
            DrawVectorIcon(dl, VectorIcon::Headphones, ImVec2(gx + iconR, cy), iconR, icCol, dpiScale_);
            const float tx = gx + iconR * 2.0f + gapIcon;
            dl->AddText(ImVec2(tx, cy - lts.y * 0.5f), txCol, navLbl);
            DrawVectorIcon(dl, VectorIcon::ChevronRight, ImVec2(tx + lts.x + gapChev + chevR, cy), chevR, icCol, dpiScale_);
        }
        ImGui::PopFont();

        if (navClicked) {
            commitPendingFlavorPreampEdit();
            commitPendingInspectorEdit();
            eqSubTab_ = isHeadphoneView ? static_cast<int>(EqSubTab::Curve)
                                        : static_cast<int>(EqSubTab::Headphone);
            if (eqSubTab_ == static_cast<int>(EqSubTab::Headphone)) {
                autoEqStore_.ensureLoaded();
            }
        }
    }

    if (isHeadphoneView) {
        renderEqualizerHeadphoneSubPage(width, height, padX, contentW, topY, narrowTopBar);
    } else {
        renderEqualizerProQSubPage(width, height, padX, contentW, topY, narrowTopBar);
    }
    ImGui::EndChild();
}

// =============================================================================
// VIEW 3: 听觉 (STANDALONE PERSONAL HEARING CALIBRATION + 7.1 PINNA/BRIR PAGE!)
// =============================================================================
void SpatialStageApp::renderPageHearing(float width, float height) {
    ImGui::BeginChild("##page_hearing", ImVec2(width, height), ImGuiChildFlags_None,
                      ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);

    const float padX = (width < dp(900.0f)) ? dp(22.0f) : dp(34.0f);
    const float contentW = width - padX * 2.0f;
    const float topY = dp(12.0f);
    const bool narrowTopBar = (contentW < dp(860.0f));

    // Clean standalone header: Bold "听觉校准" + Master Switch (NO sub-tab clutter!)
    {
        const float hdrH = dp(36.0f);
        const float togH = std::round(28.0f * dpiScale_);
        ImGui::PushFont(fonts_.bold ? fonts_.bold : fonts_.regular, typo::kCardTitle);
        const char* hTitle = "听觉校准";
        const float hTitleW = ImGui::CalcTextSize(hTitle).x;
        const float hTitleH = ImGui::GetTextLineHeight();
        ImGui::SetCursorPos(ImVec2(padX, topY + (hdrH - hTitleH) * 0.5f));
        ImGui::TextColored(ImVec4(0.96f, 0.98f, 1.0f, 1.0f), "%s", hTitle);
        ImGui::PopFont();

        const char* togOnLbl  = narrowTopBar ? "开" : "已开启";
        const char* togOffLbl = narrowTopBar ? "关" : "已关闭";
        ImGui::SetCursorPos(ImVec2(padX + hTitleW + dp(14.0f), topY + (hdrH - togH) * 0.5f));
        ImGui::PushFont(fonts_.regular, typo::kControl);
        if (DolbyToggle("##hear_master_on", &config_.params.personalHearingEnabled, togOnLbl, togOffLbl, dpiScale_)) {
            config_.params.personalHearingAbBypass = false;
            ++config_.params.personalHearingEpoch;
            pushParamsAndSave(true);
        }
        ImGui::PopFont();
    }

    renderEarCalibrationSubPage(width, height, padX, contentW, topY, narrowTopBar);
    ImGui::EndChild();
}

void SpatialStageApp::setHpCalToast(const std::string& msg, ImU32 col) {
    hpUi_.toastText = msg;
    hpUi_.toastCol = col;
    hpUi_.toastTimerSec = 4.0f;
}

void SpatialStageApp::smokeSelectHeadphoneByQuery(std::string_view query) {
    if (!smokeTestMode_) return;
    if (!autoEqStore_.ensureLoaded()) return;
    const auto matches = autoEqStore_.search(query, 0, true, 5);
    if (!matches.empty()) {
        selectHeadphoneCatalogItem(matches[0], /*autoEnable=*/true);
    }
}

void SpatialStageApp::tickAutoEqOnlineStatus() {
    const AutoEqNetStatus st = autoEqStore_.pollNetStatus();
    const bool stateChanged = (st.state != hpUi_.lastNetStatus.state ||
                               st.message != hpUi_.lastNetStatus.message ||
                               st.completedProfileGen != hpUi_.lastNetStatus.completedProfileGen);
    if (!stateChanged) return;

    if (st.state == AutoEqNetState::Ready && st.cloudAddedCount != hpUi_.lastNetStatus.cloudAddedCount) {
        hpUi_.popupSearchDirty = true;
        hpUi_.pageSearchDirty = true;
        hpUi_.cloudSyncedOnce = true;
        setHpCalToast(st.message, kColGreen);
    } else if (st.state == AutoEqNetState::Ready &&
               hpUi_.lastNetStatus.state == AutoEqNetState::FetchingIndex) {
        hpUi_.popupSearchDirty = true;
        hpUi_.pageSearchDirty = true;
        hpUi_.cloudSyncedOnce = true;
        setHpCalToast(st.message, kColCyan);
    } else if (st.state == AutoEqNetState::Error && st.message != hpUi_.lastNetStatus.message) {
        setHpCalToast(st.message, kColAmber);
    }

    if (st.completedProfileGen != 0 &&
        st.completedProfileGen != hpUi_.lastHandledProfileGen &&
        st.completedProfileGen == hpUi_.pendingCloudGen) {
        hpUi_.lastHandledProfileGen = st.completedProfileGen;
        hpUi_.pendingCloudGen = 0;
        hpUi_.popupSearchDirty = true;
        hpUi_.pageSearchDirty = true;
        if (st.completedProfileOk && st.completedProfileKey == config_.hpCalSelectedKey) {
            applySelectedHeadphoneCalibration(/*autoEnable=*/true, /*saveToDisk=*/true);
        } else if (!st.completedProfileOk) {
            setHpCalToast(st.message.empty() ? "云端配置下载失败，请稍后重试" : st.message, kColAmber);
        }
    }

    hpUi_.lastNetStatus = st;
}

void SpatialStageApp::getCachedHpCalPreampBreakdown(double sampleRate,
                                                    float& outAutoLoudDb,
                                                    float& outTotalPreDb) noexcept {
    const EqPreampCacheKey key = EqPreampCacheKey::make(config_.params, sampleRate);
    if (!eqCaches_.preampValid || !(eqCaches_.preampKey == key)) {
        EqBank::computeHpCalPreampBreakdown(config_.params, sampleRate,
                                            eqCaches_.autoLoudDb, eqCaches_.totalPreDb);
        eqCaches_.preampKey = key;
        eqCaches_.preampValid = true;
    }
    outAutoLoudDb = eqCaches_.autoLoudDb;
    outTotalPreDb = eqCaches_.totalPreDb;
}

void SpatialStageApp::getCachedFlavorPreampBreakdown(double sampleRate,
                                                     float& outAutoLoudDb,
                                                     float& outTotalPreDb) noexcept {
    const EqPreampCacheKey key = EqPreampCacheKey::makeFlavor(config_.params, sampleRate);
    if (!eqCaches_.flavorPreampValid || !(eqCaches_.flavorPreampKey == key)) {
        EqBank::computePeqSlotsPreampBreakdown(config_.params.flavorPeq, config_.params.flavorPeqCount,
                                              1.0f, config_.params.flavorUserPreampDb, sampleRate,
                                              eqCaches_.flavorAutoLoudDb, eqCaches_.flavorTotalPreDb);
        eqCaches_.flavorPreampKey = key;
        eqCaches_.flavorPreampValid = true;
    }
    outAutoLoudDb = eqCaches_.flavorAutoLoudDb;
    outTotalPreDb = eqCaches_.flavorTotalPreDb;
}

void SpatialStageApp::getCachedCombinedEqPreampBreakdown(double sampleRate,
                                                         bool includeFlavor,
                                                         bool includeHp,
                                                         float& outAutoLoudDb,
                                                         float& outTotalPreDb) noexcept {
    const auto& p = config_.params;
    const EqCombinedPreampCacheKey key =
        EqCombinedPreampCacheKey::make(p, sampleRate, includeFlavor, includeHp);
    if (!eqCaches_.combinedPreampValid || !(eqCaches_.combinedPreampKey == key)) {
        if (p.eqAutoLoudnessEnabled) {
            const PeqBandSpec* fSpec = includeFlavor ? p.flavorPeq : nullptr;
            const int fCnt = includeFlavor ? p.flavorPeqCount : 0;
            const PeqBandSpec* hSpec = includeHp ? p.hpCalPeq : nullptr;
            const int hCnt = includeHp ? p.hpCalPeqCount : 0;
            const float hStr = includeHp ? p.hpCalEqStrength : 0.0f;
            EqBank::computeCombinedPeqPreampBreakdown(
                fSpec, fCnt, 1.0f,
                hSpec, hCnt, hStr,
                0.0f, sampleRate,
                eqCaches_.combinedAutoLoudDb, eqCaches_.combinedTotalPreDb);
        } else {
            const float uPre = std::isfinite(p.flavorUserPreampDb)
                ? std::clamp(p.flavorUserPreampDb, -12.0f, 12.0f) : 0.0f;
            eqCaches_.combinedAutoLoudDb = 0.0f;
            eqCaches_.combinedTotalPreDb = uPre;
        }
        eqCaches_.combinedPreampKey = key;
        eqCaches_.combinedPreampValid = true;
    }
    outAutoLoudDb = eqCaches_.combinedAutoLoudDb;
    outTotalPreDb = eqCaches_.combinedTotalPreDb;
}

void SpatialStageApp::applySceneFlavorPreset(EqPresetId id, bool fromUserClick, bool saveToDisk) {
    commitPendingInspectorEdit();
    commitPendingFlavorPreampEdit();
    if (fromUserClick) {
        gameEqOverlayActive_ = false;
        gamePresetResolver_.notifyUserManualEqChange(appMonotonicMs());
        gamePresetDirty_ = true;
    }

    auto& sp = activeSceneProfileMut();
    if (id == EqPresetId::None) {
        // Canceling a preset resets the Scene EQ canvas cleanly to flat 10-band 0 dB
        // (leaving active Headphone Calibration & manual Auto-Loudness choice respected!)
        config_.params.flavorEqEnabled = false;
        const bool hpLayerNow = (config_.params.outputTarget == OutputTarget::Headphones) &&
                                isHeadphoneBound() && config_.params.hpCalEqEnabled;
        if (!hpLayerNow) {
            config_.params.eqMasterBypass = false;
            config_.params.flavorUserPreampDb = 0.0f;
        } else if (config_.params.eqAutoLoudnessEnabled) {
            config_.params.flavorUserPreampDb = 0.0f;
        }
        config_.params.flavorPeqCount = kNumGraphicEqBands;
        for (int i = 0; i < kMaxCustomPeqBands; ++i) {
            config_.params.flavorPeq[i] = (i < kNumGraphicEqBands)
                ? PeqBandSpec{ true, 0, kGraphicEqFreqs[i], 0.0f, 1.41f }
                : PeqBandSpec{};
        }
        ++config_.params.flavorProfileEpoch;
        sp.flavorPresetId = EqPresetId::None;
        sp.flavorManualModified = false;
        sp.activeCustomEqSlot = -1;
        sp.movieEqAutoLinked = false;
    } else {
        eq_presets::applyPresetToPeq(id, config_.params.flavorPeq, config_.params.flavorPeqCount);
        config_.params.flavorEqEnabled = true;
        config_.params.eqMasterBypass = false;
        proQ_.hideFlavorCurve = false;
        proQ_.hideTotalCurve = false;
        if (config_.params.eqAutoLoudnessEnabled) {
            config_.params.flavorUserPreampDb = 0.0f;
        }
        ++config_.params.flavorProfileEpoch;
        sp.flavorPresetId = id;
        sp.flavorManualModified = false;
        sp.activeCustomEqSlot = -1;
        if (fromUserClick && activeSceneSlot() == SceneSlot::Movie) {
            sp.movieEqAutoLinked = false;
        }
        // Pin extended dropdown choices to the 4th Dolby tile automatically!
        if (eq_presets::isMusicPreset(id) &&
            id != EqPresetId::MusicPop && id != EqPresetId::MusicVocalAcg && id != EqPresetId::MusicRockEdm) {
            config_.pinnedMusicExtraPreset = id;
        } else if (eq_presets::isGamePreset(id) &&
                   id != EqPresetId::GameCs2 && id != EqPresetId::GameValorant && id != EqPresetId::GamePubg) {
            config_.pinnedGameExtraPreset = id;
        }
    }
    syncFlavorUiAfterSceneChange();
    pushParamsAndSave(saveToDisk);
}

void SpatialStageApp::toggleOrApplySceneFlavorPreset(EqPresetId id) {
    const auto& sp = activeSceneProfile();
    const bool alreadyActive = !config_.params.eqMasterBypass &&
                               config_.params.flavorEqEnabled &&
                               !gameEqOverlayActive_ &&
                               (sp.flavorPresetId == id) &&
                               !sp.flavorManualModified &&
                               (sp.activeCustomEqSlot < 0);
    if (alreadyActive) {
        applySceneFlavorPreset(EqPresetId::None, true, true);
    } else {
        applySceneFlavorPreset(id, true, true);
    }
}

void SpatialStageApp::saveCurrentFlavorToUserSlot(int slotIdx) {
    if (slotIdx < 0 || slotIdx >= 3) return;
    commitPendingInspectorEdit();
    commitPendingFlavorPreampEdit();
    auto& slot = config_.userEqSlots[static_cast<size_t>(slotIdx)];
    if (slot.name.empty()) {
        slot.name = "调音 " + std::to_string(slotIdx + 1);
    }
    slot.hasData = true;
    slot.bandCount = std::clamp(config_.params.flavorPeqCount, 0, kMaxCustomPeqBands);
    slot.eqAutoLoudnessEnabled = config_.params.eqAutoLoudnessEnabled;
    slot.userPreampDb = config_.params.eqAutoLoudnessEnabled ? 0.0f : config_.params.flavorUserPreampDb;
    for (int i = 0; i < kMaxCustomPeqBands; ++i) {
        slot.bands[static_cast<size_t>(i)] =
            (i < slot.bandCount) ? config_.params.flavorPeq[i] : PeqBandSpec{};
    }
    activeSceneProfileMut().activeCustomEqSlot = slotIdx;
    activeSceneProfileMut().flavorPresetId = EqPresetId::None;
    activeSceneProfileMut().flavorManualModified = false;
    pushParamsAndSave(true);
    setHpCalToast("已保存到 " + slot.name + "（可在「自定义」场景主界面一键调用）", kColGreen);
}

void SpatialStageApp::applyUserEqSlot(int slotIdx) {
    if (slotIdx < 0 || slotIdx >= 3) return;
    const auto& slot = config_.userEqSlots[static_cast<size_t>(slotIdx)];
    if (!slot.hasData || slot.bandCount <= 0) {
        eqSubTab_ = static_cast<int>(EqSubTab::Curve);
        navigateToPage(AppPage::Equalizer);
        setHpCalToast("调音 " + std::to_string(slotIdx + 1) + " 尚未保存曲线，请在画布调好后点「存为槽位」保存", kColCyan);
        return;
    }

    auto& sp = activeSceneProfileMut();
    const bool alreadyActive = !config_.params.eqMasterBypass &&
                               config_.params.flavorEqEnabled &&
                               !gameEqOverlayActive_ &&
                               (sp.activeCustomEqSlot == slotIdx) &&
                               !sp.flavorManualModified;
    if (alreadyActive) {
        applySceneFlavorPreset(EqPresetId::None, true, true);
        return;
    }

    gameEqOverlayActive_ = false;
    gamePresetResolver_.notifyUserManualEqChange(appMonotonicMs());
    gamePresetDirty_ = true;
    config_.params.flavorPeqCount = std::clamp(slot.bandCount, 0, kMaxCustomPeqBands);
    config_.params.eqAutoLoudnessEnabled = slot.eqAutoLoudnessEnabled;
    config_.params.flavorUserPreampDb = slot.eqAutoLoudnessEnabled ? 0.0f : slot.userPreampDb;
    if (!slot.eqAutoLoudnessEnabled) {
        sp.savedManualPreampDb = config_.params.flavorUserPreampDb;
    }
    for (int i = 0; i < kMaxCustomPeqBands; ++i) {
        config_.params.flavorPeq[i] =
            (i < config_.params.flavorPeqCount) ? slot.bands[static_cast<size_t>(i)] : PeqBandSpec{};
    }
    config_.params.flavorEqEnabled = true;
    config_.params.eqMasterBypass = false;
    proQ_.hideFlavorCurve = false;
    proQ_.hideTotalCurve = false;
    ++config_.params.flavorProfileEpoch;
    sp.activeCustomEqSlot = slotIdx;
    sp.flavorPresetId = EqPresetId::None;
    sp.flavorManualModified = false;
    syncFlavorUiAfterSceneChange();
    pushParamsAndSave(true);
}

void SpatialStageApp::rebuildActiveEqFromBaseBands(bool autoEnable, bool saveToDisk, bool bumpEpoch) {
    commitPendingInspectorEdit();
    const float str = std::clamp(config_.hpCalOptStrength, 0.0f, 1.0f);
    const int n = std::clamp(config_.hpCalBaseCount, 0, kMaxCustomPeqBands);
    config_.params.hpCalPeqCount = n;
    config_.params.hpCalEqStrength = 1.0f; // WYSIWYG nodes on Pro-Q canvas!
    config_.params.hpCalPeqPreampDb = 0.0f;
    config_.params.hpCalBypassInHomeTheater = isHeadphoneBound();
    for (int i = 0; i < kMaxCustomPeqBands; ++i) {
        if (i < n) {
            PeqBandSpec b = config_.hpCalBaseBands[static_cast<size_t>(i)];
            b.gainDb = std::clamp(b.gainDb * str, -18.0f, 18.0f);
            b.q = clampBandQForType(b.type, b.q);
            config_.params.hpCalPeq[i] = b;
        } else {
            config_.params.hpCalPeq[i] = PeqBandSpec{};
        }
    }
    config_.hpCalManualModified = false;
    if (autoEnable) {
        config_.params.hpCalEqEnabled = true;
        config_.params.eqMasterBypass = false;
    }
    eqCaches_.hpPlotValid = false;
    eqCaches_.preampValid = false;
    eqCaches_.combinedPreampValid = false;
    proQ_.hpOverlayCacheValid = false;
    if (bumpEpoch) {
        ++config_.params.hpCalProfileEpoch;
    }
    pushParamsAndSave(saveToDisk);
}

void SpatialStageApp::seedStarterTenBandEq(bool resetPreamp, bool saveToDisk) {
    commitPendingInspectorEdit();
    const bool wasMasterOn = isEqMasterOn();
    if (resetPreamp) {
        flavorPreampInputActive_ = false;
    } else {
        commitPendingFlavorPreampEdit();
    }
    if (gameEqOverlayActive_) {
        gameEqOverlayActive_ = false;
        gamePresetResolver_.notifyUserManualEqChange(appMonotonicMs());
        gamePresetDirty_ = true;
    }

    config_.params.flavorPeqCount = kNumGraphicEqBands;
    for (int i = 0; i < kMaxCustomPeqBands; ++i) {
        if (i < kNumGraphicEqBands) {
            config_.params.flavorPeq[i] = { true, 0, kGraphicEqFreqs[i], 0.0f, 1.41f };
        } else {
            config_.params.flavorPeq[i] = PeqBandSpec{};
        }
    }
    if (resetPreamp) {
        config_.params.flavorUserPreampDb = 0.0f;
        activeSceneProfileMut().savedManualPreampDb = 0.0f;
        const bool hpActive = (config_.params.outputTarget == OutputTarget::Headphones) &&
                              isHeadphoneBound() && config_.params.hpCalEqEnabled;
        // Preserve user's explicit Equalizer Master ON state when clearing to flat 10-band 0 dB!
        config_.params.flavorEqEnabled = wasMasterOn && !hpActive;
        if (!hpActive) {
            config_.params.eqAutoLoudnessEnabled = true;
            if (wasMasterOn) config_.params.eqMasterBypass = false;
        }
    }
    auto& sp = activeSceneProfileMut();
    sp.flavorPresetId = EqPresetId::None;
    sp.flavorManualModified = false;
    sp.activeCustomEqSlot = -1;
    ++config_.params.flavorProfileEpoch;
    syncFlavorUiAfterSceneChange();
    pushParamsAndSave(saveToDisk);
}

void SpatialStageApp::selectHeadphoneCatalogItem(const AutoEqCatalogItem& item, bool autoEnable) {
    commitPendingInspectorEdit();
    config_.hpCalCustomMode = false;
    config_.hpCalCustomLabel.clear();
    config_.hpCalCustomRawCount = 0;
    config_.hpCalCustomRawPreampDb = 0.0f;
    config_.hpCalSelectedKey = item.key;
    config_.hpCalSelectedName = item.name;
    config_.hpCalSelectedSource = item.source;
    // Record in persistent MRU history (up to 4 recent headphones for 1-click re-selection!)
    if (!item.key.empty()) {
        auto& rk = config_.hpCalRecentKeys;
        rk.erase(std::remove(rk.begin(), rk.end(), item.key), rk.end());
        rk.insert(rk.begin(), item.key);
        if (rk.size() > 4u) rk.resize(4u);
    }
    hpUi_.activeFormFactor = item.formFactor;
    hpUi_.activeHasSameRigHd650 = (item.hd650EntryIdx >= 0);

    if (item.hasRawProfile && item.raw.bandCount > 0) {
        applySelectedHeadphoneCalibration(autoEnable, /*saveToDisk=*/true);
    } else {
        // Cloud-only entry discovered via online index -> fetch asynchronously & cache locally!
        hpUi_.pendingCloudGen = autoEqStore_.requestFetchCloudProfile(item.key);
        setHpCalToast("正在下载 " + item.name + " 的校准数据...", kColCyan);
    }
}

void SpatialStageApp::applySelectedHeadphoneCalibration(bool autoEnable, bool saveToDisk) {
    commitPendingInspectorEdit();
    if (config_.hpCalCustomMode) {
        // Custom imported/pasted PEQ is scaled by hpCalOptStrength from immutable hpCalBaseBands
        config_.hpCalBaseCount = std::clamp(config_.hpCalCustomRawCount, 0, kMaxCustomPeqBands);
        for (int i = 0; i < kMaxCustomPeqBands; ++i) {
            config_.hpCalBaseBands[static_cast<size_t>(i)] =
                (i < config_.hpCalBaseCount) ? config_.hpCalCustomRawPeq[static_cast<size_t>(i)] : PeqBandSpec{};
        }
        rebuildActiveEqFromBaseBands(autoEnable && config_.hpCalBaseCount > 0, saveToDisk, /*bumpEpoch=*/true);
        return;
    }

    if (config_.hpCalSelectedKey.empty()) return;
    if (!autoEqStore_.ensureLoaded()) return;

    AutoEqCatalogItem item{};
    if (!autoEqStore_.findByKey(config_.hpCalSelectedKey, item) || !item.hasRawProfile) return;

    hpUi_.activeFormFactor = item.formFactor;
    hpUi_.activeHasSameRigHd650 = (item.hd650EntryIdx >= 0);

    RawAutoEqProfile hd650{};
    const RawAutoEqProfile* hd650Ptr = nullptr;
    if ((item.formFactor == HeadphoneFormFactor::OverEar || item.formFactor == HeadphoneFormFactor::OnEar) &&
        autoEqStore_.findSameRigHd650(item, hd650)) {
        hd650Ptr = &hd650;
    }

    AutoEqCalibrateOptions opts{};
    if (config_.hpCalTargetMode == 1) opts.targetMode = AutoEqTargetMode::Harman;
    else if (config_.hpCalTargetMode == 2) opts.targetMode = AutoEqTargetMode::FlatDiffuseField;
    else opts.targetMode = AutoEqTargetMode::Hd650Reference;
    opts.protectSpatialHf = config_.hpCalProtectSpatialHf;
    opts.keepSubBass = config_.hpCalKeepSubBass;
    opts.targetSampleRate = static_cast<double>(std::max(engine_.sampleRate(), 44100));

    // 16-entry LRU calibration fit cache keyed with catalogEpoch & hasSameRigHd650 (instant 0 ms target A/B!).
    AutoEqCalCacheKey cacheKey{};
    cacheKey.modelKey = item.key;
    cacheKey.targetMode = opts.targetMode;
    cacheKey.protectSpatialHf = opts.protectSpatialHf;
    cacheKey.keepSubBass = opts.keepSubBass;
    cacheKey.fsBits = canonDoubleBits(opts.targetSampleRate);
    cacheKey.hasSameRigHd650 = (hd650Ptr != nullptr);
    cacheKey.catalogEpoch = autoEqStore_.catalogEpoch();

    AutoEqFitResult fit{};
    bool cacheHit = false;
    int lruSlot = 0;
    uint64_t oldestTick = UINT64_MAX;
    for (int i = 0; i < AutoEqUiState::kCalLruCap; ++i) {
        auto& e = hpUi_.calLru[static_cast<size_t>(i)];
        if (e.valid && e.key == cacheKey) {
            e.lastUseTick = ++hpUi_.calLruClock;
            fit = e.result;
            cacheHit = true;
            break;
        }
        if (!e.valid) {
            lruSlot = i;
            oldestTick = 0;
        } else if (e.lastUseTick < oldestTick) {
            oldestTick = e.lastUseTick;
            lruSlot = i;
        }
    }
    if (!cacheHit) {
        fit = AutoEqCalibrator::calibrate(item.raw, hd650Ptr, opts);
        auto& slot = hpUi_.calLru[static_cast<size_t>(lruSlot)];
        slot.key = std::move(cacheKey);
        slot.result = fit;
        slot.lastUseTick = ++hpUi_.calLruClock;
        slot.valid = true;
    }

    config_.hpCalBaseCount = std::clamp(fit.bandCount, 0, kMaxCustomPeqBands);
    for (int i = 0; i < kMaxCustomPeqBands; ++i) {
        config_.hpCalBaseBands[static_cast<size_t>(i)] =
            (i < config_.hpCalBaseCount) ? fit.bands[static_cast<size_t>(i)] : PeqBandSpec{};
    }
    rebuildActiveEqFromBaseBands(autoEnable, saveToDisk, /*bumpEpoch=*/true);
}

bool SpatialStageApp::applyCustomHpCalText(std::string_view text, const std::string& label, bool asHeadphonePreset) {
    commitPendingInspectorEdit();
    const AutoEqParseResult parsed = AutoEqCalibrator::parseUserText(text);
    if (!parsed.ok) {
        setHpCalToast(parsed.errorMsg.empty() ? "无法识别该 EQ 配置文本" : parsed.errorMsg, kColAmber);
        return false;
    }

    std::array<PeqBandSpec, kMaxCustomPeqBands> imported{};
    int importedCount = 0;
    if (parsed.isCurveOnly) {
        AutoEqCalibrateOptions opts{};
        opts.protectSpatialHf = asHeadphonePreset ? config_.hpCalProtectSpatialHf : false;
        opts.targetSampleRate = static_cast<double>(std::max(engine_.sampleRate(), 44100));
        const AutoEqFitResult fit = AutoEqCalibrator::calibrateDirectCurve(parsed.curveDb, opts);
        importedCount = std::clamp(fit.bandCount, 0, kMaxCustomPeqBands);
        for (int i = 0; i < importedCount; ++i) imported[static_cast<size_t>(i)] = fit.bands[static_cast<size_t>(i)];
    } else {
        importedCount = std::clamp(parsed.raw.bandCount, 0, kMaxCustomPeqBands);
        for (int i = 0; i < importedCount; ++i) imported[static_cast<size_t>(i)] = parsed.raw.bands[static_cast<size_t>(i)];
    }

    if (importedCount <= 0) {
        setHpCalToast("该配置中没有需要调整的频段（全频为 0 dB）", kColAmber);
        return false;
    }

    const std::string cleanLabel = AutoEqStore::sanitizeDisplayUtf8(label, 80);
    if (asHeadphonePreset) {
        config_.hpCalCustomMode = true;
        config_.hpCalCustomLabel = cleanLabel.empty() ? "自定义配置" : cleanLabel;
        config_.hpCalSelectedKey.clear();
        config_.hpCalSelectedName = config_.hpCalCustomLabel;
        config_.hpCalSelectedSource = "自定义导入";
        config_.hpCalCustomRawCount = importedCount;
        config_.hpCalCustomRawPreampDb = parsed.raw.preampDb;
        config_.hpCalCustomRawPeq = imported;
        config_.hpCalOptStrength = 1.0f; // Imported .txt applied faithfully at 100% WYSIWYG!
        applySelectedHeadphoneCalibration(/*autoEnable=*/true, /*saveToDisk=*/true);
    } else {
        // Imported directly on 均衡 Pro-Q canvas -> Stage-B Flavor EQ (strictly orthogonal to Headphone AutoEq!)
        gameEqOverlayActive_ = false;
        gamePresetResolver_.notifyUserManualEqChange(appMonotonicMs());
        gamePresetDirty_ = true;
        config_.params.flavorPeqCount = importedCount;
        for (int i = 0; i < kMaxCustomPeqBands; ++i) {
            PeqBandSpec b = (i < importedCount) ? imported[static_cast<size_t>(i)] : PeqBandSpec{};
            if (i < importedCount) b.q = clampBandQForType(b.type, b.q);
            config_.params.flavorPeq[i] = b;
        }
        config_.params.flavorEqEnabled = true;
        config_.params.eqMasterBypass = false;
        auto& sp = activeSceneProfileMut();
        sp.flavorPresetId = EqPresetId::None;
        sp.flavorManualModified = true;
        sp.activeCustomEqSlot = -1;
        ++config_.params.flavorProfileEpoch;
        syncFlavorUiAfterSceneChange();
        pushParamsAndSave(true);
    }

    if (!parsed.warningMsg.empty()) {
        setHpCalToast(parsed.warningMsg, kColAmber);
    }
    return true;
}

bool SpatialStageApp::openHpCalFileDialog(bool asHeadphonePreset) {
    const auto picked = shell_utils::showOpenFileDialog({
        hwnd_,
        nullptr,
        { { L"EQ 配置文件 (*.txt)", L"*.txt" }, { L"所有文件 (*.*)", L"*.*" } }
    });
    if (!picked) return false;

    const std::filesystem::path fpath(*picked);
    std::string content;
    const auto st = shell_utils::readTextFileBounded(fpath, kMaxImportTextBytes, content);
    if (st == shell_utils::TextReadStatus::TooLarge || st == shell_utils::TextReadStatus::Empty) {
        setHpCalToast("文件为空或超过 256 KB 上限，请确认是有效的 EQ 文本文件", kColAmber);
        return false;
    }
    if (st != shell_utils::TextReadStatus::Ok) {
        setHpCalToast("无法打开所选文件", kColAmber);
        return false;
    }

    const std::string label = AudioDeviceManager::wideToUtf8(fpath.stem().wstring());
    return applyCustomHpCalText(content, label, asHeadphonePreset);
}

}  // namespace spatial
