#include "app/gui_app.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>

#include "app/gui_eq_internal.h"
#include "app/ui_typography.h"
#include "app/ui_widgets.h"
#include "imgui.h"

namespace spatial {

using namespace ui;
using namespace eq_ui;

namespace {

// Bounded Win32 clipboard reader (checks GlobalSize & uses wcsnlen/strnlen -> zero OOB/OOM on huge clipboards!).
bool readBoundedClipboardUtf8(std::string& out, bool& outTooLarge) {
    out.clear();
    outTooLarge = false;
    if (!OpenClipboard(nullptr)) return false;

    bool ok = false;
    if (HANDLE hUni = GetClipboardData(CF_UNICODETEXT)) {
        const SIZE_T bytes = GlobalSize(hUni);
        if (bytes > kMaxImportTextBytes * 2u) {
            outTooLarge = true;
        } else if (const wchar_t* ws = static_cast<const wchar_t*>(GlobalLock(hUni))) {
            const size_t maxChars = bytes / sizeof(wchar_t);
            const size_t len = wcsnlen(ws, maxChars);
            if (len > 0) {
                const int need = WideCharToMultiByte(CP_UTF8, 0, ws, static_cast<int>(len), nullptr, 0, nullptr, nullptr);
                if (need > 0 && static_cast<size_t>(need) <= kMaxImportTextBytes) {
                    out.resize(static_cast<size_t>(need));
                    WideCharToMultiByte(CP_UTF8, 0, ws, static_cast<int>(len), out.data(), need, nullptr, nullptr);
                    ok = true;
                } else if (need > 0) {
                    outTooLarge = true;
                }
            }
            GlobalUnlock(hUni);
        }
    } else if (HANDLE hAnsi = GetClipboardData(CF_TEXT)) {
        const SIZE_T bytes = GlobalSize(hAnsi);
        if (bytes > kMaxImportTextBytes) {
            outTooLarge = true;
        } else if (const char* s = static_cast<const char*>(GlobalLock(hAnsi))) {
            const size_t len = strnlen(s, bytes);
            if (len > 0) {
                out.assign(s, len);
                ok = true;
            }
            GlobalUnlock(hAnsi);
        }
    }
    CloseClipboard();
    return ok;
}

const char* formFactorShortZh(HeadphoneFormFactor ff) noexcept {
    switch (ff) {
        case HeadphoneFormFactor::OverEar: return "头戴";
        case HeadphoneFormFactor::OnEar:   return "压耳";
        case HeadphoneFormFactor::InEar:   return "入耳";
        case HeadphoneFormFactor::Earbud:  return "平头";
        default:                           return "头戴";
    }
}

const char* formFactorFullZh(HeadphoneFormFactor ff) noexcept {
    switch (ff) {
        case HeadphoneFormFactor::OverEar: return "头戴式";
        case HeadphoneFormFactor::OnEar:   return "压耳式";
        case HeadphoneFormFactor::InEar:   return "入耳式";
        case HeadphoneFormFactor::Earbud:  return "半入耳 / 平头式";
        default:                           return "头戴式";
    }
}

}  // namespace

// =============================================================================
// SOUNDSTAGE CENTERED QUICK HEADPHONE SELECTOR + CLEAN IME-SAFE DROPDOWN POPUP
// =============================================================================
float SpatialStageApp::calcSoundstageHeadphoneClusterWidth(float maxPillW, float btnH, bool& outVisible,
                                                           std::string& outLabel, int& outState,
                                                           bool& outHasDetail) const {
    const auto& p = config_.params;
    const bool hpBound = !config_.hpCalSelectedKey.empty() || config_.hpCalCustomMode;
    const bool isHt = (p.outputTarget != OutputTarget::Headphones);
    const bool pausedBySpatial = hpBound && p.hpCalEqEnabled && p.hpCalOnlyWhenSpatialOn && !p.spatialEnabled;
    outHasDetail = true; // Always show detail button so the full-width headphone bar NEVER shifts length!

    // In Home Theater mode, hide unless a headphone preset is bound & enabled (so speaker users see bypass badge).
    outVisible = !(isHt && !(hpBound && p.hpCalEqEnabled));
    if (!outVisible) {
        outLabel.clear();
        outState = 0;
        return 0.0f;
    }

    if (!hpBound || !p.hpCalEqEnabled) {
        outLabel = "选择耳机";
        outState = 0;
    } else if (isHt) {
        outLabel = config_.hpCalSelectedName + " · 音箱旁路";
        outState = 2;
    } else if (pausedBySpatial) {
        outLabel = config_.hpCalSelectedName + " · 已暂停";
        outState = 2;
    } else {
        outLabel = config_.hpCalSelectedName;
        outState = 1;
    }

    ImGui::PushFont(fonts_.bold ? fonts_.bold : fonts_.regular, typo::kAction);
    const float pillW = CalcDolbyHeadphonePillWidth(outLabel.c_str(), maxPillW, dpiScale_);
    ImGui::PopFont();
    const float detailW = outHasDetail ? btnH : 0.0f;
    const float detailGap = outHasDetail ? dp(6.0f) : 0.0f;
    return pillW + detailGap + detailW;
}

void SpatialStageApp::renderSoundstageHeadphoneQuickBar(float clusterStartX, float topY, float maxPillW, float btnH) {
    bool visible = false;
    std::string pillLabel;
    int pillState = 0;
    bool hasSelection = false;
    const float clusterW = calcSoundstageHeadphoneClusterWidth(maxPillW, btnH, visible, pillLabel, pillState, hasSelection);
    if (!visible) return;

    const auto& p = config_.params;
    const bool hpBound = !config_.hpCalSelectedKey.empty() || config_.hpCalCustomMode;
    const bool isHt = (p.outputTarget != OutputTarget::Headphones);
    const bool pausedBySpatial = hpBound && p.hpCalEqEnabled && p.hpCalOnlyWhenSpatialOn && !p.spatialEnabled;
    const float detailW = btnH;
    const float detailGap = dp(6.0f);

    ImGui::PushFont(fonts_.bold ? fonts_.bold : fonts_.regular, typo::kAction);
    ImGui::SetCursorPos(ImVec2(clusterStartX, topY));
    const ImVec2 pillScrP0 = ImGui::GetCursorScreenPos();
    const ImVec2 vpSz = ImGui::GetMainViewport()->Size;
    const float availBelow = vpSz.y - (pillScrP0.y + btnH) - dp(14.0f);
    const float availAbove = pillScrP0.y - dp(18.0f);
    const bool openUpward = (availBelow < dp(320.0f)) && (availAbove > availBelow);
    float actualPillW = 0.0f;
    const bool pillClicked = DolbyHeadphonePill("##stage_hp_pill", pillLabel.c_str(), pillState, maxPillW, btnH,
                                                dpiScale_, &actualPillW, openUpward, /*fillFullWidth=*/true);
    ImGui::PopFont();
    ImGui::PushFont(fonts_.regular, typo::kAction);
    const ImVec2 pillScrP1(pillScrP0.x + actualPillW, pillScrP0.y + btnH);
    if (pillState == 2 && ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
        if (isHt) {
            DolbyTooltip("家庭影院模式下已旁路", dpiScale_);
        } else if (pausedBySpatial) {
            DolbyTooltip("开启空间音效后恢复", dpiScale_);
        }
    }

    const int curFrame = ImGui::GetFrameCount();
    const bool triggerOpen = (pillClicked && (curFrame - hpUi_.popupClosedFrame > 1)) ||
                             (smokeTestMode_ && hpUi_.smokeOpenPopupOnce);
    if (triggerOpen) {
        hpUi_.smokeOpenPopupOnce = false;
        autoEqStore_.ensureLoaded();
        hpUi_.popupQueryBuf[0] = '\0';
        hpUi_.popupSearchDirty = true;
        hpUi_.resetPopupScroll = true;
        ImGui::OpenPopup("##hp_quick_popup");
    }

    ImGui::SetCursorPos(ImVec2(clusterStartX + actualPillW + detailGap, topY));
    if (isHt) ImGui::BeginDisabled();
    if (DolbyIconButton("##stage_hp_detail", VectorIcon::Sliders, ImVec2(detailW, btnH), dpiScale_, pillState == 1)) {
        autoEqStore_.ensureLoaded();
        eqSubTab_ = static_cast<int>(EqSubTab::Headphone);
        activePage_ = AppPage::Equalizer;
    }
    if (isHt) ImGui::EndDisabled();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled | ImGuiHoveredFlags_DelayShort)) {
        DolbyTooltip(isHt ? "家庭影院模式下已旁路" : "耳机校准设置", dpiScale_);
    }

    // ---- SMART AUTO-FLIP DROPDOWN POPUP (OPENS UPWARD WHEN NEAR BOTTOM; 0.0 px FOOTER CLIP!) ----
    const float popW = std::clamp(actualPillW, dp(404.0f), dp(460.0f));
    const float popH = std::min(dp(436.0f), std::max(dp(268.0f), openUpward ? availAbove : availBelow));
    const float popCenterX = std::clamp(pillScrP0.x + actualPillW * 0.5f,
                                        popW * 0.5f + dp(12.0f),
                                        std::max(popW * 0.5f + dp(12.0f), vpSz.x - popW * 0.5f - dp(12.0f)));
    if (openUpward) {
        const float popBotY = std::max(dp(12.0f) + popH, pillScrP0.y - dp(6.0f));
        ImGui::SetNextWindowPos(ImVec2(popCenterX, popBotY), ImGuiCond_Appearing, ImVec2(0.5f, 1.0f));
    } else {
        const float popTopY = std::min(pillScrP1.y + dp(6.0f), std::max(dp(12.0f), vpSz.y - dp(8.0f) - popH));
        ImGui::SetNextWindowPos(ImVec2(popCenterX, popTopY), ImGuiCond_Appearing, ImVec2(0.5f, 0.0f));
    }
    ImGui::SetNextWindowSize(ImVec2(popW, popH), ImGuiCond_Always);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(dp(12.0f), dp(10.0f)));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, dp(10.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(dp(10.0f), dp(8.0f)));
    ImGui::PushStyleColor(ImGuiCol_PopupBg, ImVec4(0.067f, 0.086f, 0.133f, 0.985f));
    ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0.149f, 0.847f, 0.965f, 0.45f));

    const ImGuiWindowFlags popFlags = ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse |
                                      ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoResize;
    if (ImGui::BeginPopup("##hp_quick_popup", popFlags)) {
        hpUi_.popupClosedFrame = curFrame;
        const float innerW = ImGui::GetContentRegionAvail().x;
        const float itemSpY = ImGui::GetStyle().ItemSpacing.y;
        ImDrawList* pdl = ImGui::GetWindowDrawList();

        // 1. Auto-focused IME-safe search input
        ImGui::PushFont(fonts_.regular, typo::kAction);
        const bool wasEmptyBeforeInput = (hpUi_.popupQueryBuf[0] == '\0');
        ImGui::SetNextItemWidth(innerW);
        if (ImGui::IsWindowAppearing() && !smokeTestMode_) {
            ImGui::SetKeyboardFocusHere();
        }
        ImGui::PushStyleColor(ImGuiCol_FrameBg, ImVec4(0.10f, 0.13f, 0.20f, 0.96f));
        const bool enterPressed = ImGui::InputTextWithHint(
            "##hp_pop_q", "搜索型号，如 HD 490 / XM5 / 索尼",
            hpUi_.popupQueryBuf.data(), hpUi_.popupQueryBuf.size(),
            ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_EscapeClearsAll);
        ImGui::PopStyleColor();
        if (ImGui::IsItemEdited()) {
            hpUi_.popupSearchDirty = true;
            hpUi_.resetPopupScroll = true;
        }
        if (wasEmptyBeforeInput && ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
            ImGui::CloseCurrentPopup();
        }
        if (hpUi_.popupSearchDirty) {
            hpUi_.popupResults = autoEqStore_.search(hpUi_.popupQueryBuf.data(), /*formFilter=*/0,
                                                     /*deduplicateByModel=*/true, 40);
            hpUi_.popupSearchDirty = false;
        }
        if (enterPressed && hpUi_.popupQueryBuf[0] != '\0' && !hpUi_.popupResults.empty()) {
            selectHeadphoneCatalogItem(hpUi_.popupResults[0], /*autoEnable=*/true);
            ImGui::CloseCurrentPopup();
        }

        // 2. Clean Bold Row 0: Turn Off Headphone Optimization (NO orange box; crisp colored bold text!)
        {
            const float rowH = dp(38.0f);
            const ImVec2 rp0 = ImGui::GetCursorScreenPos();
            const bool offSel = !config_.params.hpCalEqEnabled || !hpBound;
            if (ImGui::InvisibleButton("##hp_pop_off", ImVec2(innerW, rowH))) {
                if (config_.params.hpCalEqEnabled) {
                    config_.params.hpCalEqEnabled = false;
                    pushParamsAndSave(true);
                }
                ImGui::CloseCurrentPopup();
            }
            const bool hov = ImGui::IsItemHovered();
            const ImVec2 rp1(rp0.x + innerW, rp0.y + rowH);
            const float rcy = rp0.y + rowH * 0.5f;
            const ImU32 offAccentCol = hov ? IM_COL32(253, 215, 102, 255) : kColAmber;

            if (offSel) {
                pdl->AddRectFilled(rp0, rp1, IM_COL32(38, 216, 246, hov ? 42 : 30), dp(6.0f));
                DrawVectorIcon(pdl, VectorIcon::Check, ImVec2(rp0.x + dp(11.0f), rcy), dp(5.8f), kColCyanBright, dpiScale_);
            } else {
                if (hov) {
                    pdl->AddRectFilled(rp0, rp1, IM_COL32(251, 191, 36, 22), dp(6.0f));
                }
                DrawVectorIcon(pdl, VectorIcon::CloseX, ImVec2(rp0.x + dp(11.0f), rcy), dp(5.5f),
                               offAccentCol, dpiScale_);
            }

            ImGui::PushFont(fonts_.bold ? fonts_.bold : fonts_.regular, typo::kControl);
            const char* offTxt = offSel ? "当前已关闭（耳机原声）" : "关闭耳机优化 · 还原耳机原声";
            const ImVec2 ots = ImGui::CalcTextSize(offTxt);
            pdl->AddText(ImVec2(rp0.x + dp(26.0f), rcy - ots.y * 0.5f),
                         offSel ? kColCyanBright : offAccentCol, offTxt);
            ImGui::PopFont();

            const float divY = rp1.y + (itemSpY + dp(4.0f)) * 0.5f;
            pdl->AddLine(ImVec2(rp0.x + dp(2.0f), divY), ImVec2(rp1.x - dp(2.0f), divY), kColHairlineMid, 1.0f);
            ImGui::SetCursorPosY(ImGui::GetCursorPosY() + dp(4.0f));
        }

        if (hpBound && (isHt || pausedBySpatial)) {
            ImGui::PushFont(fonts_.regular, typo::kCaption);
            ImGui::TextColored(ImVec4(0.98f, 0.78f, 0.30f, 0.95f), "%s",
                               isHt ? "当前为家庭影院模式，切换回耳机后自动生效"
                                    : "原声模式下已暂停，开启空间音效后自动生效");
            ImGui::PopFont();
        }

        // 3. Scrollable headphone list (with "最近使用" MRU pinned at top when search is empty!)
        const float footerBtnH = dp(36.0f);
        const float footerDivGap = dp(9.0f);
        const float footerReservedH = itemSpY + footerDivGap + footerBtnH;
        const float listH = std::max(dp(72.0f), ImGui::GetContentRegionAvail().y - footerReservedH);

        ImGui::BeginChild("##hp_pop_list", ImVec2(innerW, listH), ImGuiChildFlags_None);
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(dp(8.0f), dp(2.0f)));
        if (hpUi_.resetPopupScroll) {
            ImGui::SetScrollY(0.0f);
            hpUi_.resetPopupScroll = false;
        }
        const bool emptyQuery = (hpUi_.popupQueryBuf[0] == '\0');
        std::vector<AutoEqCatalogItem> recentItems;
        if (emptyQuery) {
            recentItems.reserve(4);
            for (const auto& rk : config_.hpCalRecentKeys) {
                if (recentItems.size() >= 4u) break;
                AutoEqCatalogItem ri{};
                if (autoEqStore_.findByKey(rk, ri)) {
                    recentItems.push_back(std::move(ri));
                }
            }
        }
        auto isInRecent = [&](const std::string& key) -> bool {
            for (const auto& ri : recentItems) {
                if (ri.key == key) return true;
            }
            return false;
        };

        if (hpUi_.popupResults.empty() && recentItems.empty()) {
            ImGui::SetCursorPosY(ImGui::GetCursorPosY() + dp(12.0f));
            ImGui::PushFont(fonts_.regular, typo::kAction);
            ImGui::TextDisabled("本地未找到匹配的耳机型号");
            ImGui::SetCursorPosY(ImGui::GetCursorPosY() + dp(4.0f));
            ImGui::PushFont(fonts_.regular, typo::kCaption);
            ImGui::TextDisabled("可点击下方「联网找新款」或前往详细调节粘贴配置");
            ImGui::PopFont();
            ImGui::PopFont();
        } else {
            const float listW = ImGui::GetContentRegionAvail().x;
            const float rowH = dp(38.0f);
            ImDrawList* ldl = ImGui::GetWindowDrawList();

            auto drawPopupHpRow = [&](const AutoEqCatalogItem& it, int pushId, bool recentBadge) {
                const bool isSel = config_.params.hpCalEqEnabled && !config_.hpCalCustomMode &&
                                   (config_.hpCalSelectedKey == it.key);
                ImGui::PushID(pushId);
                const ImVec2 rp0 = ImGui::GetCursorScreenPos();
                if (ImGui::InvisibleButton("##row", ImVec2(listW, rowH))) {
                    selectHeadphoneCatalogItem(it, /*autoEnable=*/true);
                    ImGui::CloseCurrentPopup();
                }
                const bool hov = ImGui::IsItemHovered();
                if (isSel) {
                    ldl->AddRectFilled(rp0, ImVec2(rp0.x + listW, rp0.y + rowH), IM_COL32(38, 216, 246, 34), dp(6.0f));
                } else if (hov) {
                    ldl->AddRectFilled(rp0, ImVec2(rp0.x + listW, rp0.y + rowH), IM_COL32(255, 255, 255, 16), dp(6.0f));
                }
                const float rcy = rp0.y + rowH * 0.5f;
                if (isSel) {
                    DrawVectorIcon(ldl, VectorIcon::Check, ImVec2(rp0.x + dp(11.0f), rcy), dp(5.8f), kColCyanBright, dpiScale_);
                } else if (recentBadge) {
                    ldl->AddCircleFilled(ImVec2(rp0.x + dp(11.0f), rcy), dp(3.0f), IM_COL32(38, 216, 246, 155), 10);
                }
                ImGui::PushFont(fonts_.regular, typo::kCaption);
                const std::string tag = it.isCloudOnly ? "云端" : std::string(formFactorShortZh(it.formFactor));
                const ImVec2 tts = ImGui::CalcTextSize(tag.c_str());
                const float tagPad = dp(8.0f);
                const float cloudSpace = it.isCloudOnly ? dp(14.0f) : 0.0f;
                const float tagRight = rp0.x + listW - dp(8.0f);
                ldl->AddText(ImVec2(tagRight - tts.x, rcy - tts.y * 0.5f),
                             it.isCloudOnly ? kColCyan : kColTextMuted, tag.c_str());
                if (it.isCloudOnly) {
                    DrawVectorIcon(ldl, VectorIcon::Cloud,
                                   ImVec2(tagRight - tts.x - dp(8.0f), rcy), dp(5.2f), kColCyan, dpiScale_);
                }
                ImGui::PopFont();

                const float nameX = rp0.x + dp(26.0f);
                const float maxNameW = std::max(dp(80.0f), (tagRight - tts.x - cloudSpace - tagPad) - nameX);
                const std::string dispName = TruncateUtf8ToWidth(it.name, maxNameW);
                const ImVec2 nts = ImGui::CalcTextSize(dispName.c_str());
                ldl->AddText(ImVec2(nameX, rcy - nts.y * 0.5f),
                             isSel ? kColCyanBright : kColTextPrimary, dispName.c_str());
                ImGui::PopID();
            };

            // Optional 1-click custom config restore when user turned off a custom imported/pasted EQ
            const bool showCustomRestore = emptyQuery && config_.hpCalCustomMode &&
                                           config_.hpCalBaseCount > 0 && !config_.params.hpCalEqEnabled;
            if (showCustomRestore || !recentItems.empty()) {
                ImGui::PushFont(fonts_.regular, typo::kAxisTick);
                ImGui::SetCursorPosY(ImGui::GetCursorPosY() + dp(2.0f));
                ImGui::TextColored(ImVec4(0.38f, 0.85f, 1.0f, 0.90f), "  最近使用");
                ImGui::PopFont();
                if (showCustomRestore) {
                    const ImVec2 rp0 = ImGui::GetCursorScreenPos();
                    if (ImGui::InvisibleButton("##pop_restore_custom", ImVec2(listW, rowH))) {
                        config_.params.hpCalEqEnabled = true;
                        pushParamsAndSave(true);
                        ImGui::CloseCurrentPopup();
                    }
                    const bool hov = ImGui::IsItemHovered();
                    if (hov) {
                        ldl->AddRectFilled(rp0, ImVec2(rp0.x + listW, rp0.y + rowH), IM_COL32(255, 255, 255, 16), dp(6.0f));
                    }
                    const float rcy = rp0.y + rowH * 0.5f;
                    ldl->AddCircleFilled(ImVec2(rp0.x + dp(11.0f), rcy), dp(3.0f), kColCyan, 10);
                    const std::string cLbl = "恢复自定义：" + (config_.hpCalCustomLabel.empty() ? "已导入配置" : config_.hpCalCustomLabel);
                    const std::string cDisp = TruncateUtf8ToWidth(cLbl, listW - dp(34.0f));
                    const ImVec2 cts = ImGui::CalcTextSize(cDisp.c_str());
                    ldl->AddText(ImVec2(rp0.x + dp(26.0f), rcy - cts.y * 0.5f), kColTextPrimary, cDisp.c_str());
                }
                for (int r = 0; r < static_cast<int>(recentItems.size()); ++r) {
                    drawPopupHpRow(recentItems[static_cast<size_t>(r)], 1000 + r, true);
                }
                const ImVec2 sepP = ImGui::GetCursorScreenPos();
                ldl->AddLine(ImVec2(sepP.x + dp(4.0f), sepP.y + dp(4.0f)),
                             ImVec2(sepP.x + listW - dp(4.0f), sepP.y + dp(4.0f)), kColHairlineMid, 1.0f);
                ImGui::SetCursorPosY(ImGui::GetCursorPosY() + dp(10.0f));
                ImGui::PushFont(fonts_.regular, typo::kAxisTick);
                ImGui::TextColored(ImVec4(0.56f, 0.64f, 0.76f, 0.90f), "  全部耳机");
                ImGui::PopFont();
            }

            for (int i = 0; i < static_cast<int>(hpUi_.popupResults.size()); ++i) {
                const auto& it = hpUi_.popupResults[static_cast<size_t>(i)];
                if (!recentItems.empty() && isInRecent(it.key)) continue;
                drawPopupHpRow(it, i, false);
            }
        }
        ImGui::PopStyleVar();
        ImGui::EndChild();

        // 4. Bottom Action Strip: [ 联网找新款 ] | [ 详细调节 ]
        const ImVec2 footScr = ImGui::GetCursorScreenPos();
        pdl->AddLine(ImVec2(footScr.x, footScr.y + dp(1.0f)),
                     ImVec2(footScr.x + innerW, footScr.y + dp(1.0f)), kColHairlineMid, 1.0f);
        ImGui::SetCursorPosY(ImGui::GetCursorPosY() + footerDivGap);
        const float bGap = dp(8.0f);
        const float halfW = std::floor((innerW - bGap) * 0.5f);
        ImGui::PushFont(fonts_.regular, typo::kBody);
        if (isHt) ImGui::BeginDisabled();
        if (DolbyOutlineButton("联网找新款##pop_online", ImVec2(halfW, footerBtnH), dpiScale_)) {
            std::snprintf(hpUi_.pageQueryBuf.data(), hpUi_.pageQueryBuf.size(), "%s", hpUi_.popupQueryBuf.data());
            hpUi_.pageSearchDirty = true;
            hpUi_.resetPageScroll = true;
            ImGui::CloseCurrentPopup();
            eqSubTab_ = static_cast<int>(EqSubTab::Headphone);
            activePage_ = AppPage::Equalizer;
            if (!hpUi_.cloudSyncedOnce) {
                autoEqStore_.requestOnlineIndexRefresh();
            }
        }
        ImGui::SameLine(0, bGap);
        if (DolbyOutlineButton("详细调节##pop_detail", ImVec2(halfW, footerBtnH), dpiScale_, true)) {
            ImGui::CloseCurrentPopup();
            eqSubTab_ = static_cast<int>(EqSubTab::Headphone);
            activePage_ = AppPage::Equalizer;
        }
        if (isHt) ImGui::EndDisabled();
        ImGui::PopFont();
        ImGui::PopFont();
        ImGui::EndPopup();
    }
    ImGui::PopStyleColor(2);
    ImGui::PopStyleVar(3);
    ImGui::PopFont();
}

// =============================================================================
// EQUALIZER SUB-TAB 1: 耳机优化 (AutoEq — 3-TARGET TRANSPARENT PANEL & ENLARGED FONTS!)
// =============================================================================
void SpatialStageApp::renderEqualizerHeadphoneSubPage(float width, float height,
                                                      float padX, float contentW,
                                                      float topY, bool narrowTopBar) {
    (void)width;
    autoEqStore_.ensureLoaded();
    auto& p = config_.params;
    const bool hasSelection = !config_.hpCalSelectedKey.empty() || config_.hpCalCustomMode;
    const bool isFetching = (hpUi_.lastNetStatus.state == AutoEqNetState::FetchingIndex ||
                             hpUi_.lastNetStatus.state == AutoEqNetState::FetchingProfile);

    // 1. Right-Aligned Action Buttons: [导入 .txt] [粘贴] [还原] (Toggle & Preamp live in shared top bar!)
    ImGui::PushFont(fonts_.regular, narrowTopBar ? typo::kCaption : typo::kAction);
    const float bImpW = ImGui::CalcTextSize("导入 .txt").x + dp(narrowTopBar ? 16.0f : 22.0f);
    const float bPstW = ImGui::CalcTextSize("粘贴").x + dp(narrowTopBar ? 16.0f : 22.0f);
    const float bDefW = std::max(dp(narrowTopBar ? 58.0f : 72.0f),
                                 ImGui::CalcTextSize("还原").x + dp(narrowTopBar ? 20.0f : 26.0f));
    const float bGap  = dp(7.0f);
    const float bH    = dp(36.0f);
    const float rightBtnsW = bImpW + bGap + bPstW + bGap + bDefW;

    const float bx0 = padX + contentW - rightBtnsW;
    ImGui::SetCursorPos(ImVec2(bx0, topY + dp(1.0f)));
    if (DolbyOutlineButton("导入 .txt##hp_imp", ImVec2(bImpW, bH), dpiScale_)) {
        openHpCalFileDialog(/*asHeadphonePreset=*/true);
    }

    ImGui::SetCursorPos(ImVec2(bx0 + bImpW + bGap, topY + dp(1.0f)));
    if (DolbyOutlineButton("粘贴##hp_paste", ImVec2(bPstW, bH), dpiScale_)) {
        std::string clip;
        bool tooLarge = false;
        if (readBoundedClipboardUtf8(clip, tooLarge)) {
            applyCustomHpCalText(clip, "剪贴板配置", /*asHeadphonePreset=*/true);
        } else if (tooLarge) {
            setHpCalToast("剪贴板文本超过 256 KB 上限，请确认复制的是 EQ 配置", kColAmber);
        } else {
            setHpCalToast("剪贴板中没有可用的文本内容", kColAmber);
        }
    }

    const bool knobsAtDefault = (std::abs(config_.hpCalOptStrength - 1.00f) <= 0.005f) &&
                                (config_.hpCalTargetMode == 0) &&
                                config_.hpCalProtectSpatialHf &&
                                config_.hpCalKeepSubBass &&
                                !p.hpCalOnlyWhenSpatialOn &&
                                !config_.hpCalManualModified &&
                                (std::abs(p.hpCalUserPreampDb) <= 0.05f);
    ImGui::SetCursorPos(ImVec2(bx0 + bImpW + bGap + bPstW + bGap, topY + dp(1.0f)));
    if (knobsAtDefault) ImGui::BeginDisabled();
    if (DolbyOutlineButton("还原##hp_reset_knobs", ImVec2(bDefW, bH), dpiScale_, !knobsAtDefault)) {
        config_.hpCalOptStrength = 1.00f;
        p.hpCalUserPreampDb = 0.0f;
        config_.hpCalTargetMode = 0;
        config_.hpCalProtectSpatialHf = true;
        config_.hpCalKeepSubBass = true;
        p.hpCalOnlyWhenSpatialOn = false;
        if (hasSelection && !config_.hpCalCustomMode) {
            applySelectedHeadphoneCalibration(p.hpCalEqEnabled, /*saveToDisk=*/true);
        } else if (config_.hpCalCustomMode) {
            rebuildActiveEqFromBaseBands(p.hpCalEqEnabled, /*saveToDisk=*/true, /*bumpEpoch=*/true);
        } else {
            pushParamsAndSave(true);
        }
        setHpCalToast("已还原为推荐默认优化参数（保留当前耳机）", kColCyan);
    }
    if (knobsAtDefault) ImGui::EndDisabled();
    if (!knobsAtDefault && ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
        DolbyTooltip("还原默认参数", dpiScale_);
    }
    ImGui::PopFont();

    // 2. Live FR Curve Plot (slightly taller vertical span while preserving zero-scrollbar cards at 1020x670!)
    const float plotY = topY + dp(46.0f);
    const bool compactPageH = (height < dp(560.0f));
    const float plotH = std::clamp(height * (compactPageH ? 0.155f : 0.180f), dp(76.0f), dp(116.0f));
    ImGui::SetCursorPos(ImVec2(padX, plotY));
    drawHpCalEqPlot(contentW, plotH);

    // 3. Lower Two-Column Glass Cards
    const float cardsY = plotY + plotH + dp(compactPageH ? 8.0f : 12.0f);
    const float cardsH = std::max(dp(180.0f), height - cardsY - dp(10.0f));
    const float colGap = dp(16.0f);
    const float leftW = std::floor((contentW - colGap) * 0.52f);
    const float rightW = contentW - colGap - leftW;

    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 winP0 = ImGui::GetWindowPos();

    // ---- LEFT GLASS CARD: MODEL SEARCH & SOURCE LIST ----
    {
        const ImVec2 lc0(winP0.x + padX, winP0.y + cardsY);
        const ImVec2 lc1(lc0.x + leftW, lc0.y + cardsH);
        dl->AddRectFilled(lc0, lc1, kColGlassBg, dp(10.0f));
        dl->AddRect(lc0, lc1, kColHairlineMid, dp(10.0f), 0, 1.0f);

        const float cPad = dp(13.0f);
        ImGui::SetCursorPos(ImVec2(padX + cPad, cardsY + cPad));
        ImGui::BeginChild("##hp_left_card", ImVec2(leftW - cPad * 2.0f, cardsH - cPad * 2.0f),
                          ImGuiChildFlags_None, ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
        const float lw = ImGui::GetContentRegionAvail().x;

        ImGui::PushFont(fonts_.regular, typo::kAction);
        const float inputH = ImGui::GetFrameHeight();
        const float netBtnW = ImGui::CalcTextSize("联网搜新款").x + dp(22.0f);
        const float sGap = dp(8.0f);
        ImGui::SetNextItemWidth(std::max(dp(110.0f), lw - netBtnW - sGap));
        ImGui::PushStyleColor(ImGuiCol_FrameBg, ImVec4(0.08f, 0.11f, 0.17f, 0.95f));
        ImGui::InputTextWithHint("##hp_page_q", "搜索型号，如 HD 490 / XM5 / 索尼",
                                 hpUi_.pageQueryBuf.data(), hpUi_.pageQueryBuf.size());
        ImGui::PopStyleColor();
        if (ImGui::IsItemEdited()) {
            hpUi_.pageSearchDirty = true;
            hpUi_.resetPageScroll = true;
        }
        ImGui::SameLine(0, sGap);
        if (isFetching) ImGui::BeginDisabled();
        if (DolbyOutlineButton(isFetching ? "同步中...##hp_sync" : "联网搜新款##hp_sync",
                               ImVec2(netBtnW, inputH), dpiScale_, !hpUi_.cloudSyncedOnce)) {
            autoEqStore_.requestOnlineIndexRefresh();
        }
        if (isFetching) ImGui::EndDisabled();
        ImGui::PopFont();

        ImGui::PushFont(fonts_.regular, typo::kBody);
        const char* fLbls[3] = { "全部", "头戴", "入耳" };
        if (DolbySegmented("##hp_form_flt", fLbls, 3, &hpUi_.formFilter, dp(232.0f), dp(34.0f), dpiScale_)) {
            hpUi_.pageSearchDirty = true;
            hpUi_.resetPageScroll = true;
        }
        ImGui::PushFont(fonts_.regular, typo::kCaption);
        char cntBuf[48];
        std::snprintf(cntBuf, sizeof(cntBuf), "本地 %d 条", autoEqStore_.totalCount());
        const float cntW = ImGui::CalcTextSize(cntBuf).x;
        if (lw - dp(240.0f) >= cntW) {
            ImGui::SameLine();
            ImGui::SetCursorPosX(lw - cntW);
            ImGui::SetCursorPosY(ImGui::GetCursorPosY() + dp(5.0f));
            ImGui::TextDisabled("%s", cntBuf);
        }
        ImGui::PopFont();
        ImGui::PopFont();

        if (hpUi_.pageSearchDirty) {
            hpUi_.pageResults = autoEqStore_.search(hpUi_.pageQueryBuf.data(), hpUi_.formFilter,
                                                    /*deduplicateByModel=*/false, 80);
            hpUi_.pageSearchDirty = false;
        }

        const float listH = std::max(dp(60.0f), ImGui::GetContentRegionAvail().y);
        ImGui::BeginChild("##hp_page_list", ImVec2(lw, listH), ImGuiChildFlags_None);
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(dp(8.0f), dp(2.0f)));
        if (hpUi_.resetPageScroll) {
            ImGui::SetScrollY(0.0f);
            hpUi_.resetPageScroll = false;
        }
        if (hpUi_.pageResults.empty()) {
            ImGui::SetCursorPosY(ImGui::GetCursorPosY() + dp(12.0f));
            ImGui::PushFont(fonts_.regular, typo::kAction);
            ImGui::TextDisabled("未在本地找到「%s」", hpUi_.pageQueryBuf.data());
            ImGui::SetCursorPosY(ImGui::GetCursorPosY() + dp(8.0f));
            if (!isFetching && DolbyOutlineButton("联网查找云端新款##hp_empty_net", ImVec2(dp(196.0f), dp(36.0f)), dpiScale_, true)) {
                autoEqStore_.requestOnlineIndexRefresh();
            }
            ImGui::PopFont();
        } else {
            const float rowW = ImGui::GetContentRegionAvail().x;
            const float rowH = dp(38.0f);
            ImDrawList* ldl = ImGui::GetWindowDrawList();

            auto drawPageHpRow = [&](const AutoEqCatalogItem& it, int pushId) {
                const bool isSel = !config_.hpCalCustomMode && (config_.hpCalSelectedKey == it.key);
                ImGui::PushID(pushId);
                const ImVec2 rp0 = ImGui::GetCursorScreenPos();
                if (ImGui::InvisibleButton("##hprow", ImVec2(rowW, rowH))) {
                    selectHeadphoneCatalogItem(it, /*autoEnable=*/true);
                }
                const bool hov = ImGui::IsItemHovered();
                if (isSel) {
                    ldl->AddRectFilled(rp0, ImVec2(rp0.x + rowW, rp0.y + rowH), IM_COL32(38, 216, 246, 34), dp(6.0f));
                    ldl->AddRectFilled(rp0, ImVec2(rp0.x + dp(3.0f), rp0.y + rowH), kColCyan, 1.5f);
                } else if (hov) {
                    ldl->AddRectFilled(rp0, ImVec2(rp0.x + rowW, rp0.y + rowH), IM_COL32(255, 255, 255, 16), dp(6.0f));
                }

                const float rcy = rp0.y + rowH * 0.5f;
                ImGui::PushFont(fonts_.regular, typo::kCaption);
                std::string meta = it.source;
                if (it.isRecommended) meta += " · 推荐";
                else if (it.isCloudOnly) meta += " · 云端";
                const ImVec2 mts = ImGui::CalcTextSize(meta.c_str());
                const float metaRight = rp0.x + rowW - dp(8.0f);
                const float cloudW = it.isCloudOnly ? dp(14.0f) : 0.0f;
                ldl->AddText(ImVec2(metaRight - mts.x, rcy - mts.y * 0.5f),
                             it.isRecommended ? IM_COL32(56, 189, 248, 225) : kColTextMuted, meta.c_str());
                if (it.isCloudOnly) {
                    DrawVectorIcon(ldl, VectorIcon::Cloud, ImVec2(metaRight - mts.x - dp(8.0f), rcy),
                                   dp(5.2f), kColCyan, dpiScale_);
                }
                ImGui::PopFont();

                ImGui::PushFont(fonts_.regular, typo::kControl);
                const float nameX = rp0.x + dp(11.0f);
                const float maxNameW = std::max(dp(70.0f), (metaRight - mts.x - cloudW - dp(10.0f)) - nameX);
                const std::string dispName = TruncateUtf8ToWidth(it.name, maxNameW);
                const ImVec2 nts = ImGui::CalcTextSize(dispName.c_str());
                ldl->AddText(ImVec2(nameX, rcy - nts.y * 0.5f),
                             isSel ? kColCyanBright : kColTextPrimary, dispName.c_str());
                ImGui::PopFont();
                ImGui::PopID();
            };

            std::vector<AutoEqCatalogItem> pageRecent;
            if (hpUi_.pageQueryBuf[0] == '\0' && hpUi_.formFilter == 0) {
                for (const auto& rk : config_.hpCalRecentKeys) {
                    if (pageRecent.size() >= 4u) break;
                    AutoEqCatalogItem ri{};
                    if (autoEqStore_.findByKey(rk, ri)) pageRecent.push_back(std::move(ri));
                }
            }
            if (!pageRecent.empty()) {
                ImGui::PushFont(fonts_.regular, typo::kAxisTick);
                ImGui::SetCursorPosY(ImGui::GetCursorPosY() + dp(2.0f));
                ImGui::TextColored(ImVec4(0.38f, 0.85f, 1.0f, 0.90f), "  最近使用");
                ImGui::PopFont();
                for (int r = 0; r < static_cast<int>(pageRecent.size()); ++r) {
                    drawPageHpRow(pageRecent[static_cast<size_t>(r)], 2000 + r);
                }
                const ImVec2 sepP = ImGui::GetCursorScreenPos();
                ldl->AddLine(ImVec2(sepP.x + dp(4.0f), sepP.y + dp(4.0f)),
                             ImVec2(sepP.x + rowW - dp(4.0f), sepP.y + dp(4.0f)), kColHairlineMid, 1.0f);
                ImGui::SetCursorPosY(ImGui::GetCursorPosY() + dp(10.0f));
                ImGui::PushFont(fonts_.regular, typo::kAxisTick);
                ImGui::TextColored(ImVec4(0.56f, 0.64f, 0.76f, 0.90f), "  全部型号");
                ImGui::PopFont();
            }

            for (int i = 0; i < static_cast<int>(hpUi_.pageResults.size()); ++i) {
                const auto& it = hpUi_.pageResults[static_cast<size_t>(i)];
                bool dupRecent = false;
                for (const auto& ri : pageRecent) {
                    if (ri.key == it.key) { dupRecent = true; break; }
                }
                if (dupRecent) continue;
                drawPageHpRow(it, i);
            }
        }
        ImGui::PopStyleVar();
        ImGui::EndChild();
        ImGui::EndChild();
    }

    // ---- RIGHT GLASS CARD: SPACIOUS PROPORTIONAL 3-TARGET SECTION + TUNING & GUARDRAILS ----
    {
        const float rx = padX + leftW + colGap;
        const ImVec2 rc0(winP0.x + rx, winP0.y + cardsY);
        const ImVec2 rc1(rc0.x + rightW, rc0.y + cardsH);
        dl->AddRectFilled(rc0, rc1, kColGlassBg, dp(10.0f));
        dl->AddRect(rc0, rc1, kColHairlineMid, dp(10.0f), 0, 1.0f);

        // Smooth continuous vertical breathing room: scrollbar-free at BOTH 1020x670 and 1320x840+ (with 4 toggles!)
        const float air = std::clamp((cardsH - dp(328.0f)) / dp(110.0f), 0.0f, 1.0f);
        const bool tightV = (air < 0.25f);
        const float cPad = dp(9.0f + 5.0f * air);
        const float cardInnerH = cardsH - cPad * 2.0f;
        ImGui::SetCursorPos(ImVec2(rx + cPad, cardsY + cPad));
        ImGui::BeginChild("##hp_right_card", ImVec2(rightW - cPad * 2.0f, cardInnerH), ImGuiChildFlags_None);
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(dp(8.0f), dp(2.0f + 3.0f * air)));
        const float rw = ImGui::GetContentRegionAvail().x;
        const float secGap = dp(2.0f + 7.0f * air);

        if (hpUi_.toastTimerSec > 0.0f && !hpUi_.toastText.empty()) {
            ImGui::PushFont(fonts_.regular, typo::kCaptionTight);
            const ImVec2 tp0 = ImGui::GetCursorScreenPos();
            const float padT = dp(6.0f);
            const float txtH = ImGui::CalcTextSize(hpUi_.toastText.c_str(), nullptr, false, rw - padT * 2.0f).y;
            const float boxH = txtH + padT * 2.0f;
            ImDrawList* rdl = ImGui::GetWindowDrawList();
            rdl->AddRectFilled(tp0, ImVec2(tp0.x + rw, tp0.y + boxH), (hpUi_.toastCol & 0x00FFFFFFu) | (28u << 24), dp(6.0f));
            rdl->AddRect(tp0, ImVec2(tp0.x + rw, tp0.y + boxH), (hpUi_.toastCol & 0x00FFFFFFu) | (135u << 24), dp(6.0f));
            ImGui::SetCursorPos(ImVec2(ImGui::GetCursorPosX() + padT, ImGui::GetCursorPosY() + padT));
            DrawWrappedTextUtf8(hpUi_.toastText.c_str(), rw - padT * 2.0f, ImGui::ColorConvertU32ToFloat4(hpUi_.toastCol), dp(1.5f));
            ImGui::SetCursorPosY(ImGui::GetCursorPosY() + padT + dp(3.0f));
            ImGui::PopFont();
        }

        // Selected model header (24.5f bold + 18.5f subtitle)
        ImGui::PushFont(fonts_.bold ? fonts_.bold : fonts_.regular, tightV ? typo::kBrandTitle : typo::kCardTitleLg);
        if (hasSelection) {
            const std::string title = TruncateUtf8ToWidth(config_.hpCalSelectedName, rw);
            ImGui::TextUnformatted(title.c_str());
        } else {
            ImGui::TextDisabled("尚未选择耳机");
        }
        ImGui::PopFont();

        ImGui::PushFont(fonts_.regular, tightV ? typo::kCaption : typo::kBody);
        if (config_.hpCalCustomMode) {
            char cBuf[128];
            std::snprintf(cBuf, sizeof(cBuf), "自定义导入配置 · %d 段滤波%s",
                          config_.hpCalCustomRawCount, config_.hpCalManualModified ? "（已微调）" : "");
            ImGui::TextColored(ImVec4(0.56f, 0.80f, 0.94f, 0.95f), "%s", TruncateUtf8ToWidth(cBuf, rw).c_str());
        } else if (hasSelection) {
            std::string subRaw = std::string(formFactorFullZh(hpUi_.activeFormFactor)) +
                                 " · 数据来自 " + config_.hpCalSelectedSource;
            if (config_.hpCalManualModified) subRaw += " · 画布已微调";
            ImGui::TextDisabled("%s", TruncateUtf8ToWidth(subRaw, rw).c_str());
        } else {
            const std::string emptyHint = config_.hpCalApplyAllScenes
                ? std::string("从左侧搜索你的耳机，或切到「曲线」自由调 Q")
                : (std::string("当前场景（") + ConfigStore::sceneDisplayName(activeSceneSlot()) + "）尚未指定耳机");
            ImGui::TextDisabled("%s", TruncateUtf8ToWidth(emptyHint, rw).c_str());
        }
        ImGui::PopFont();

        ImGui::SetCursorPosY(ImGui::GetCursorPosY() + secGap);
        if (!hasSelection) ImGui::BeginDisabled();

        // ---- DEDICATED TARGET CURVE SECTION (FORM-FACTOR ADAPTIVE, NO HOVER POPUP!) ----
        {
            const bool isInEarLike = hasSelection && !config_.hpCalCustomMode &&
                                     (hpUi_.activeFormFactor == HeadphoneFormFactor::InEar ||
                                      hpUi_.activeFormFactor == HeadphoneFormFactor::Earbud);

            ImGui::PushFont(fonts_.regular, tightV ? typo::kControl : typo::kSectionHeader);
            ImGui::TextColored(ImVec4(0.88f, 0.93f, 0.99f, 1.0f), "目标曲线");
            ImGui::PopFont();

            const char* hintTxt = config_.hpCalCustomMode ? "自定义配置已锁定"
                                                          : (isInEarLike ? "开环绕推荐 JM-1" : "开环绕推荐 HD 650");
            ImGui::PushFont(fonts_.regular, (rw < dp(360.0f)) ? typo::kCaptionTight : typo::kAction);
            const float hw = ImGui::CalcTextSize(hintTxt).x;
            ImGui::SameLine();
            ImGui::SetCursorPosX(std::max(ImGui::GetCursorPosX() + dp(6.0f), rw - hw));
            ImGui::SetCursorPosY(ImGui::GetCursorPosY() + dp(1.0f));
            ImGui::TextColored(config_.hpCalCustomMode ? ImVec4(0.55f, 0.62f, 0.74f, 0.9f)
                                                       : ImVec4(0.30f, 0.84f, 0.96f, 0.98f), "%s", hintTxt);
            ImGui::PopFont();

            const bool disableTarget = !hasSelection || config_.hpCalCustomMode;
            if (disableTarget && hasSelection) ImGui::BeginDisabled();
            ImGui::PushFont(fonts_.regular, tightV ? typo::kBody : typo::kControl);
            const char* tgtLbls[3] = {
                isInEarLike ? "JM-1" : "HD 650",
                "哈曼",
                "扩散场"
            };
            const float tgtSegH = dp(29.0f + 7.0f * air);
            if (DolbySegmented("##hp_target_mode", tgtLbls, 3, &config_.hpCalTargetMode, rw, tgtSegH, dpiScale_)) {
                applySelectedHeadphoneCalibration(p.hpCalEqEnabled, /*saveToDisk=*/true);
            }
            ImGui::PopFont();
            if (disableTarget && hasSelection) ImGui::EndDisabled();

            // Transparent 1-line dynamic live algorithm readout (NO hover popup!)
            std::string algLine;
            if (!hasSelection) {
                algLine = "选定耳机后自动校准（独立于「曲线」层）";
            } else if (config_.hpCalCustomMode) {
                algLine = "当前直接运行导入的耳机校准（与「曲线」独立串联）";
            } else if (config_.hpCalTargetMode == 1) {
                algLine = isInEarLike ? "对齐 AutoEq 哈曼曲线（入耳版）"
                                      : "对齐 AutoEq 哈曼曲线（头戴版）";
            } else if (config_.hpCalTargetMode == 2) {
                algLine = "剥离低音架 · 对齐扩散场监听参考";
            } else if (isInEarLike) {
                algLine = "入耳形态 · 自动对齐 JM-1 参考（不减头戴 HD 650）";
            } else if (hpUi_.activeHasSameRigHd650) {
                if (config_.hpCalBaseCount == 0) {
                    algLine = "本身即 HD 650 基准 · 原声 0 dB 对齐（" + config_.hpCalSelectedSource + "）";
                } else {
                    algLine = "同台对齐 HD 650（" + config_.hpCalSelectedSource + "）· 避免跨台误差";
                }
            } else {
                algLine = "该台无同台 HD 650 · 对齐中性低频参考";
            }
            ImGui::PushFont(fonts_.regular, tightV ? typo::kCaptionTight : typo::kCaption);
            const std::string truncAlg = TruncateUtf8ToWidth(algLine, rw);
            ImGui::TextColored(ImVec4(0.66f, 0.76f, 0.88f, 0.94f), "%s", truncAlg.c_str());
            ImGui::PopFont();
        }

        ImGui::SetCursorPosY(ImGui::GetCursorPosY() + secGap);

        // Optimization Strength Slider (scales immutable hpCalBaseBands -> WYSIWYG params.hpCalPeq!)
        ImGui::PushFont(fonts_.regular, tightV ? typo::kAction : typo::kControlStrong);
        ImGui::Text("优化强度");
        const int pct = static_cast<int>(std::lround(config_.hpCalOptStrength * 100.0f));
        char sBuf[24];
        if (pct == 100) std::snprintf(sBuf, sizeof(sBuf), "100%% (推荐)");
        else std::snprintf(sBuf, sizeof(sBuf), "%d%%", pct);
        ImGui::SameLine();
        ImGui::PushFont(fonts_.mono ? fonts_.mono : fonts_.regular, tightV ? typo::kCaption : typo::kAction);
        ImGui::SetCursorPosX(rw - ImGui::CalcTextSize(sBuf).x);
        ImGui::TextColored(ImVec4(0.15f, 0.85f, 0.96f, 1.0f), "%s", sBuf);
        ImGui::PopFont();
        ImGui::PopFont();
        if (DolbyHSlider("##hp_strength", rw, &config_.hpCalOptStrength, 0.0f, 1.0f, 1.00f, dpiScale_)) {
            rebuildActiveEqFromBaseBands(p.hpCalEqEnabled, /*saveToDisk=*/false, /*bumpEpoch=*/false);
        }
        if (ImGui::IsItemDeactivatedAfterEdit()) {
            pushParamsAndSave(true);
        }
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
            DolbyTooltip("双击恢复 100%", dpiScale_);
        }

        ImGui::SetCursorPosY(ImGui::GetCursorPosY() + secGap);

        // 3 Protection Toggles + "应用于所有声场预设" (default ON; always interactive even before picking a headphone!)
        ImGui::PushFont(fonts_.regular, tightV ? typo::kBody : typo::kControlStrong);
        const float togWRow = CalcDolbyToggleWidth("开", "关", dpiScale_);
        const float togH = dp(24.0f + 3.5f * air);
        const float rowGap = dp(2.0f + 5.0f * air);
        auto drawGuardRow = [&](const char* id, const char* label, const char* tip, bool* val, bool disabledRow) -> bool {
            if (disabledRow && hasSelection) ImGui::BeginDisabled();
            const float rowY = ImGui::GetCursorPosY();
            const float lblH = ImGui::GetTextLineHeight();
            ImGui::SetCursorPosY(rowY + (togH - lblH) * 0.5f);
            ImGui::Text("%s", label);
            if (tip && *tip && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled | ImGuiHoveredFlags_DelayShort)) {
                DolbyTooltip(tip, dpiScale_);
            }
            ImGui::SameLine();
            ImGui::SetCursorPos(ImVec2(std::max(ImGui::GetCursorPosX() + dp(6.0f), rw - togWRow), rowY));
            const bool chg = DolbyToggle(id, val, "开", "关", dpiScale_);
            if (tip && *tip && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled | ImGuiHoveredFlags_DelayShort)) {
                DolbyTooltip(tip, dpiScale_);
            }
            if (disabledRow && hasSelection) ImGui::EndDisabled();
            ImGui::SetCursorPosY(rowY + togH + rowGap);
            return chg;
        };

        if (drawGuardRow("##hp_guard_hf", "保护高频空间定位",
                         "淡出高频校准，保留空间定位",
                         &config_.hpCalProtectSpatialHf, config_.hpCalCustomMode)) {
            applySelectedHeadphoneCalibration(p.hpCalEqEnabled, /*saveToDisk=*/true);
        }

        const bool subBassApplicable = !config_.hpCalCustomMode &&
                                       (config_.hpCalTargetMode == 0) &&
                                       (hpUi_.activeFormFactor == HeadphoneFormFactor::OverEar ||
                                        hpUi_.activeFormFactor == HeadphoneFormFactor::OnEar) &&
                                       hpUi_.activeHasSameRigHd650;
        if (drawGuardRow("##hp_guard_sub", "保留原耳机低频下潜",
                         "不削弱 90 Hz 以下低频",
                         &config_.hpCalKeepSubBass, !subBassApplicable)) {
            applySelectedHeadphoneCalibration(p.hpCalEqEnabled, /*saveToDisk=*/true);
        }

        if (drawGuardRow("##hp_only_spatial", "仅开启空间音效时生效",
                         nullptr,
                         &p.hpCalOnlyWhenSpatialOn, false)) {
            pushParamsAndSave(true);
        }

        if (drawGuardRow("##hp_apply_all_scenes", "应用于所有声场预设",
                         "关闭后可按场景指定耳机",
                         &config_.hpCalApplyAllScenes, false)) {
            // Both ON->OFF (seed all scenes smoothly from current headphone) and OFF->ON
            // (unify all scenes to currently viewed scene's headphone) mirror current live headphone cleanly!
            ConfigStore::mirrorLiveHeadphoneToAllScenes(config_);
            pushParamsAndSave(true);
        }
        ImGui::PopFont();

        if (!hasSelection) ImGui::EndDisabled();

        // Anchor MIT attribution cleanly near bottom of card when vertical space permits!
        ImGui::PushFont(fonts_.regular, tightV ? typo::kAxisTick : typo::kCaptionTight);
        const float mitH = ImGui::GetTextLineHeight();
        const float minMitY = ImGui::GetCursorPosY() + dp(2.0f);
        const float bottomMitY = cardInnerH - mitH - dp(2.0f);
        ImGui::SetCursorPosY(std::max(minMitY, bottomMitY));
        const std::string mitTxt = TruncateUtf8ToWidth("数据基于开源 AutoEq (MIT) · 仅点击联网按钮时访问网络", rw);
        ImGui::TextColored(ImVec4(0.58f, 0.66f, 0.78f, 0.88f), "%s", mitTxt.c_str());
        ImGui::PopFont();

        ImGui::PopStyleVar();
        ImGui::EndChild();
    }
}

}  // namespace spatial
