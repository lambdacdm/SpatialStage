#include "app/gui_app.h"

#include <commdlg.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>

#include "app/gui_eq_internal.h"
#include "app/ui_typography.h"
#include "app/ui_widgets.h"
#include "dsp/eq_bank.h"
#include "imgui.h"

namespace spatial {

using namespace ui;
using namespace eq_ui;

void SpatialStageApp::initAutoEqUi() {
    autoEqStore_.setSmokeTestMode(smokeTestMode_);
    config_.params.hpCalEqStrength = 1.0f; // WYSIWYG nodes on Pro-Q canvas!
    // Headphone page uses pure BS.1770 auto-loudness (no manual Preamp UI -> enforce 0 dB at startup!)
    config_.params.hpCalUserPreampDb = 0.0f;

    const bool hpBound = !config_.hpCalSelectedKey.empty() || config_.hpCalCustomMode;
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

    if (config_.params.flavorPeqCount > 0) {
        proQ_.selectedBand = std::clamp(proQ_.selectedBand, 0, config_.params.flavorPeqCount - 1);
    } else {
        proQ_.selectedBand = -1;
    }
    hpUi_.popupSearchDirty = true;
    hpUi_.pageSearchDirty = true;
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
    proQ_.hpOverlayCacheValid = false;
}

// =============================================================================
// VIEW 2: 均衡 (HEADPHONES: 曲线 | 耳机  ·  HOME THEATER: 均衡 ONLY!)
// =============================================================================
void SpatialStageApp::renderPageEqualizer(float width, float height) {
    ImGui::BeginChild("##page_eq", ImVec2(width, height), ImGuiChildFlags_None,
                      ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);

    const float padX = (width < dp(900.0f)) ? dp(22.0f) : dp(34.0f);
    const float contentW = width - padX * 2.0f;
    const float topY = dp(12.0f);
    const bool narrowTopBar = (contentW < dp(860.0f));
    const bool isHt = (config_.params.outputTarget != OutputTarget::Headphones);

    if (isHt && eqSubTab_ != 0) {
        eqSubTab_ = 0;
    }

    // 1) Sub-Navigation: Headphones -> [ 曲线 | 耳机 ]; Home Theater -> Clean "音箱均衡" badge!
    const float subTabH = dp(36.0f);
    float leftCtrlW = 0.0f;
    if (isHt) {
        const char* htBadge = narrowTopBar ? "均衡" : "音箱均衡";
        ImGui::PushFont(fonts_.bold ? fonts_.bold : fonts_.regular, narrowTopBar ? typo::kAction : typo::kControlStrong);
        const ImVec2 ts = ImGui::CalcTextSize(htBadge);
        leftCtrlW = ts.x + dp(28.0f);
        ImGui::SetCursorPos(ImVec2(padX, topY));
        const ImVec2 p0 = ImGui::GetCursorScreenPos();
        const ImVec2 p1(p0.x + leftCtrlW, p0.y + subTabH);
        ImDrawList* dl = ImGui::GetWindowDrawList();
        dl->AddRectFilled(p0, p1, IM_COL32(38, 216, 246, 36), dp(8.0f));
        dl->AddRect(p0, p1, IM_COL32(38, 216, 246, 155), dp(8.0f), 0, 1.15f);
        dl->AddText(ImVec2(p0.x + (leftCtrlW - ts.x) * 0.5f, p0.y + (subTabH - ts.y) * 0.5f),
                    kColTextPrimary, htBadge);
        ImGui::Dummy(ImVec2(leftCtrlW, subTabH));
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
            DolbyTooltip("作用于多声道物理音箱", dpiScale_);
        }
        ImGui::PopFont();
    } else {
        const float subTabW = narrowTopBar ? dp(148.0f) : dp(164.0f);
        leftCtrlW = subTabW;
        ImGui::SetCursorPos(ImVec2(padX, topY));
        const ImVec2 segScrP0 = ImGui::GetCursorScreenPos();
        const char* eqSubLbls[2] = { "曲线", "耳机" };
        ImGui::PushFont(fonts_.bold ? fonts_.bold : fonts_.regular,
                        narrowTopBar ? typo::kAction : typo::kControlStrong);
        int nextSubTab = std::clamp(eqSubTab_, 0, 1);
        if (DolbySegmented("##eq_subtabs", eqSubLbls, 2, &nextSubTab, subTabW, subTabH, dpiScale_)) {
            commitPendingFlavorPreampEdit();
            commitPendingInspectorEdit();
            eqSubTab_ = nextSubTab;
            if (eqSubTab_ == static_cast<int>(EqSubTab::Headphone)) {
                autoEqStore_.ensureLoaded();
            }
        }
        ImGui::PopFont();

        // Subtle status indicator dots on inactive tab when its orthogonal EQ stage is active!
        ImDrawList* dl = ImGui::GetWindowDrawList();
        const float eachW = subTabW * 0.5f;
        const float dotY = segScrP0.y + dp(9.0f);
        if (eqSubTab_ != 0 && config_.params.flavorEqEnabled) {
            dl->AddCircleFilled(ImVec2(segScrP0.x + eachW - dp(10.0f), dotY), dp(3.0f), kColCyan, 10);
        }
        const bool hpBound = !config_.hpCalSelectedKey.empty() || config_.hpCalCustomMode;
        if (eqSubTab_ != 1 && hpBound && config_.params.hpCalEqEnabled) {
            const bool hpPaused = (config_.params.hpCalBypassInHomeTheater &&
                                   config_.params.hpCalOnlyWhenSpatialOn && !config_.params.spatialEnabled);
            dl->AddCircleFilled(ImVec2(segScrP0.x + subTabW - dp(10.0f), dotY), dp(3.0f),
                                hpPaused ? kColAmber : kColCyan, 10);
        }
    }

    // 2) Master Toggle (aligned at exact same X on both 曲线 & 耳机; vertical Preamp lives inside 曲线 canvas!)
    {
        auto& p = config_.params;
        const bool isCurve = (eqSubTab_ == static_cast<int>(EqSubTab::Curve));
        const float togX = padX + leftCtrlW + dp(narrowTopBar ? 10.0f : 14.0f);
        const char* togOnLbl  = narrowTopBar ? "开" : "已开启";
        const char* togOffLbl = narrowTopBar ? "关" : "已关闭";
        ImGui::SetCursorPos(ImVec2(togX, topY + dp(4.0f)));
        ImGui::PushFont(fonts_.regular, typo::kControl);
        if (isCurve) {
            if (DolbyToggle("##eq_flavor_on", &p.flavorEqEnabled, togOnLbl, togOffLbl, dpiScale_)) {
                if (gameEqOverlayActive_) {
                    gameEqOverlayActive_ = false;
                    gamePresetResolver_.notifyUserManualEqChange(appMonotonicMs());
                }
                pushParamsAndSave(true);
            }
        } else {
            if (DolbyToggle("##eq_hp_on", &p.hpCalEqEnabled, togOnLbl, togOffLbl, dpiScale_)) {
                pushParamsAndSave(true);
            }
        }
        ImGui::PopFont();
    }

    if (eqSubTab_ == static_cast<int>(EqSubTab::Headphone)) {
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
            if (config_.params.personalHearingEnabled) config_.params.personalHearingAbBypass = false;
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
    if (hpUi_.toastTimerSec > 0.0f) {
        hpUi_.toastTimerSec = std::max(0.0f, hpUi_.toastTimerSec - ImGui::GetIO().DeltaTime);
    }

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
            setHpCalToast("已下载并启用：" + config_.hpCalSelectedName, kColGreen);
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

void SpatialStageApp::applySceneFlavorPreset(EqPresetId id, bool fromUserClick, bool saveToDisk) {
    commitPendingInspectorEdit();
    commitPendingFlavorPreampEdit();
    if (fromUserClick) {
        gameEqOverlayActive_ = false;
        gamePresetResolver_.notifyUserManualEqChange(appMonotonicMs());
    }

    auto& sp = activeSceneProfileMut();
    if (id == EqPresetId::None) {
        // Canceling a preset resets the Scene EQ canvas cleanly to flat 10-band 0 dB
        // (leaving ONLY the dashed Headphone Calibration curve on the canvas, zero ghost preset!)
        config_.params.flavorEqEnabled = false;
        config_.params.flavorPeqCount = kNumGraphicEqBands;
        for (int i = 0; i < kMaxCustomPeqBands; ++i) {
            config_.params.flavorPeq[i] = (i < kNumGraphicEqBands)
                ? PeqBandSpec{ true, 0, kGraphicEqFreqs[i], 0.0f, 1.41f }
                : PeqBandSpec{};
        }
        config_.params.flavorUserPreampDb = 0.0f;
        ++config_.params.flavorProfileEpoch;
        sp.flavorPresetId = EqPresetId::None;
        sp.flavorManualModified = false;
        sp.activeCustomEqSlot = -1;
        sp.movieEqAutoLinked = false;
    } else {
        eq_presets::applyPresetToPeq(id, config_.params.flavorPeq, config_.params.flavorPeqCount);
        config_.params.flavorEqEnabled = true;
        config_.params.flavorUserPreampDb = 0.0f;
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
    const bool alreadyActive = config_.params.flavorEqEnabled &&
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
    slot.userPreampDb = config_.params.flavorUserPreampDb;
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
        activePage_ = AppPage::Equalizer;
        setHpCalToast("调音 " + std::to_string(slotIdx + 1) + " 尚未保存曲线，请在画布调好后点「存为槽位」保存", kColCyan);
        return;
    }

    auto& sp = activeSceneProfileMut();
    const bool alreadyActive = config_.params.flavorEqEnabled &&
                               !gameEqOverlayActive_ &&
                               (sp.activeCustomEqSlot == slotIdx) &&
                               !sp.flavorManualModified;
    if (alreadyActive) {
        applySceneFlavorPreset(EqPresetId::None, true, true);
        return;
    }

    gameEqOverlayActive_ = false;
    gamePresetResolver_.notifyUserManualEqChange(appMonotonicMs());
    config_.params.flavorPeqCount = std::clamp(slot.bandCount, 0, kMaxCustomPeqBands);
    config_.params.flavorUserPreampDb = slot.userPreampDb;
    for (int i = 0; i < kMaxCustomPeqBands; ++i) {
        config_.params.flavorPeq[i] =
            (i < config_.params.flavorPeqCount) ? slot.bands[static_cast<size_t>(i)] : PeqBandSpec{};
    }
    config_.params.flavorEqEnabled = true;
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
    config_.params.hpCalBypassInHomeTheater = (!config_.hpCalSelectedKey.empty() || config_.hpCalCustomMode);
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
    }
    proQ_.selectedBand = (n > 0) ? std::clamp(proQ_.selectedBand, 0, n - 1) : -1;
    ++proQ_.inspectorEpoch;
    if (bumpEpoch) {
        ++config_.params.hpCalProfileEpoch;
    }
    pushParamsAndSave(saveToDisk);
}

void SpatialStageApp::seedStarterTenBandEq(bool resetPreamp, bool saveToDisk) {
    commitPendingInspectorEdit();
    if (resetPreamp) {
        flavorPreampInputActive_ = false;
    } else {
        commitPendingFlavorPreampEdit();
    }
    if (gameEqOverlayActive_) {
        gameEqOverlayActive_ = false;
        gamePresetResolver_.notifyUserManualEqChange(appMonotonicMs());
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
        config_.params.flavorPeqCount = importedCount;
        for (int i = 0; i < kMaxCustomPeqBands; ++i) {
            PeqBandSpec b = (i < importedCount) ? imported[static_cast<size_t>(i)] : PeqBandSpec{};
            if (i < importedCount) b.q = clampBandQForType(b.type, b.q);
            config_.params.flavorPeq[i] = b;
        }
        config_.params.flavorEqEnabled = true;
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
    } else {
        setHpCalToast("已启用配置：" + (cleanLabel.empty() ? std::string("自定义配置") : cleanLabel) +
                      "（" + std::to_string(importedCount) + " 段滤波）", kColGreen);
    }
    return true;
}

bool SpatialStageApp::openHpCalFileDialog(bool asHeadphonePreset) {
    std::wstring fileBuf(4096, L'\0');
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = hwnd_;
    ofn.lpstrFilter = L"EQ 配置文件 (*.txt)\0*.txt\0所有文件 (*.*)\0*.*\0";
    ofn.lpstrFile = fileBuf.data();
    ofn.nMaxFile = static_cast<DWORD>(fileBuf.size());
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
    if (!GetOpenFileNameW(&ofn)) return false;

    const std::filesystem::path fpath(fileBuf.c_str());
    std::error_code ec;
    if (!std::filesystem::is_regular_file(fpath, ec)) {
        setHpCalToast("无法打开所选文件", kColAmber);
        return false;
    }
    const auto fsize = std::filesystem::file_size(fpath, ec);
    if (ec || fsize == 0 || fsize > kMaxImportTextBytes) {
        setHpCalToast("文件为空或超过 256 KB 上限，请确认是有效的 EQ 文本文件", kColAmber);
        return false;
    }

    std::ifstream ifs(fpath, std::ios::binary);
    if (!ifs) {
        setHpCalToast("读取文件失败", kColAmber);
        return false;
    }
    std::string content(static_cast<size_t>(fsize), '\0');
    ifs.read(content.data(), static_cast<std::streamsize>(content.size()));
    const auto got = ifs.gcount();
    if (got <= 0) {
        setHpCalToast("读取文件失败", kColAmber);
        return false;
    }
    content.resize(static_cast<size_t>(got));

    const std::string label = AudioDeviceManager::wideToUtf8(fpath.stem().wstring());
    return applyCustomHpCalText(content, label, asHeadphonePreset);
}

}  // namespace spatial
