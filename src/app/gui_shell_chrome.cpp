// SpatialStage — Top Shell Chrome, Output Mode Ribbon, Conditional Banners,
// Cached Zero-Allocation Status Footer & Device Picker Modal

#include "app/gui_app.h"

#include <shellapi.h>

#include <algorithm>
#include <cmath>
#include <string>

#include "app/ui_typography.h"
#include "app/ui_widgets.h"
#include "imgui.h"

namespace spatial {

using namespace ui;

// =============================================================================
// TOP HEADER BAR (DOLBY-SYMMETRIC: LOGO + 5 CLEAN TABS, UNIFIED 22PT BOLD!)
// =============================================================================
void SpatialStageApp::renderTopHeader() {
    const float h = dp(56.0f);
    ImGui::BeginChild("##top_hdr", ImVec2(0, h), ImGuiChildFlags_None,
                      ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);

    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 winP0 = ImGui::GetWindowPos();
    const float winW = ImGui::GetWindowWidth();

    const float cy = winP0.y + h * 0.5f;
    DrawVectorIcon(dl, VectorIcon::Logo, ImVec2(winP0.x + dp(34), cy), dp(13.0f), kColCyan, dpiScale_);
    ImGui::PushFont(fonts_.bold ? fonts_.bold : fonts_.regular, typo::kBrandTitle);
    const ImVec2 brandTs = ImGui::CalcTextSize("SpatialStage");
    dl->AddText(ImVec2(winP0.x + dp(56), cy - brandTs.y * 0.5f), kColTextPrimary, "SpatialStage");
    ImGui::PopFont();

    const bool devOpen = config_.developerModeEnabled;
    const bool devActiveProto = config_.devActiveIsProto;
    const bool devBaseEdited = !config_.devBaseSlot.isExactFactoryBaseline();
    const bool devProto = devActiveProto || devBaseEdited;
    const char* devPillLbl = devActiveProto ? "DEV · 实验"
                           : (devBaseEdited ? "DEV · 基线*" : (devOpen ? "DEV · 基线" : "DEV"));
    ImGui::PushFont(fonts_.mono ? fonts_.mono : fonts_.regular, typo::kCaptionTight);
    const float devBtnW = std::max(dp(56.0f), ImGui::CalcTextSize(devPillLbl).x + dp(20.0f));
    const float devBtnH = dp(28.0f);
    ImGui::PopFont();
    const float rightClusterW = dp(20.0f) + devBtnW + dp(12.0f);
    static constexpr int kTabCount = static_cast<int>(AppPage::Count);
    const char* tabLabels[kTabCount] = { "空间声场", "均衡", "听觉", "应用", "设置" };
    ImGui::PushFont(fonts_.bold ? fonts_.bold : fonts_.regular, typo::kNavPrimary);
    float pureTabsW = 0.0f;
    for (int i = 0; i < kTabCount; ++i) pureTabsW += ImGui::CalcTextSize(tabLabels[i]).x + dp(20.0f);
    const float minTabStart = dp(216.0f);
    const float availForTabs = std::max(dp(420.0f), winW - minTabStart - rightClusterW - dp(12.0f));
    const float tabGap = std::clamp((availForTabs - pureTabsW) / static_cast<float>(kTabCount - 1), dp(12.0f), dp(28.0f));
    const float totalTabsW = pureTabsW + tabGap * static_cast<float>(kTabCount - 1);

    const float maxTabEnd = std::max(minTabStart + totalTabsW, winW - rightClusterW - dp(12.0f));
    const float centeredX = std::clamp((winW - totalTabsW) * 0.5f, minTabStart,
                                       std::max(minTabStart, maxTabEnd - totalTabsW));
    const bool missingVirtualSink = uiSnap_.audioInitialized && !uiSnap_.preflight.hasVirtualSink;
    const bool isHt = (config_.params.outputTarget != OutputTarget::Headphones);
    ImGui::SetCursorPos(ImVec2(centeredX, 0));
    for (int i = 0; i < kTabCount; ++i) {
        const auto nextPage = static_cast<AppPage>(i);
        const bool disabledForMissingSink = missingVirtualSink &&
                                            nextPage != AppPage::Soundstage &&
                                            nextPage != AppPage::Settings;
        const bool disabledForHt = isHt && (nextPage == AppPage::Hearing);
        const bool tabDisabled = disabledForMissingSink || disabledForHt;
        if (tabDisabled) ImGui::BeginDisabled();
        if (DolbyNavTab(tabLabels[i], activePage_ == nextPage, h, dpiScale_)) {
            navigateToPage(nextPage);
        }
        if (tabDisabled) {
            ImGui::EndDisabled();
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled | ImGuiHoveredFlags_DelayShort)) {
                DolbyTooltip(disabledForMissingSink ? "需先安装虚拟声卡" : "仅适用于耳机模式", dpiScale_);
            }
        }
        if (i < kTabCount - 1) ImGui::SameLine(0, tabGap);
    }
    ImGui::PopFont();

    // Right-edge Developer Mode pill (shows amber "DEV · 实验" whenever prototype is active even if collapsed!)
    {
        const float devX = winW - dp(20.0f) - devBtnW;
        const float devY = (h - devBtnH) * 0.5f;
        ImGui::SetCursorPos(ImVec2(devX, devY));
        ImGui::PushFont(fonts_.mono ? fonts_.mono : fonts_.regular, typo::kCaptionTight);
        const bool highlighted = devOpen || devProto;
        const ImU32 accent = devProto ? kColAmber : kColCyan;
        if (!highlighted) ImGui::PushStyleVar(ImGuiStyleVar_Alpha, 0.58f);
        char devBtnId[64];
        std::snprintf(devBtnId, sizeof(devBtnId), "%s##hdr_dev_pill", devPillLbl);
        if (DolbyOutlineButton(devBtnId, ImVec2(devBtnW, devBtnH), dpiScale_, highlighted, accent)) {
            toggleDeveloperMode(false);
        }
        if (!highlighted) ImGui::PopStyleVar();
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
            if (devProto && !devOpen) {
                DolbyTooltip("开发者实验原型生效中（14ch 高清直达 / 实验参数）\n点击展开开发者面板 (Ctrl+Shift+D)", dpiScale_);
            } else if (devOpen) {
                DolbyTooltip("开发者模式已展开 · 点击收起 (Ctrl+Shift+D)\n窗口聚焦时可按 F9 快速对比 现版基线 / 实验原型", dpiScale_);
            } else {
                DolbyTooltip("开启开发者实验模式 (Ctrl+Shift+D)\n实时明牌对比 现版基线 (OBR) 与 14ch 实验原型", dpiScale_);
            }
        }
        ImGui::PopFont();
    }

    ImGui::EndChild();
}

// =============================================================================
// FULL-WIDTH INSET OUTPUT-TARGET GLASS RIBBON (🎧 耳机空间音效 | 🔊 家庭影院)
// =============================================================================
void SpatialStageApp::renderOutputModeRibbon() {
    const float outerH = dp(56.0f);
    ImGui::BeginChild("##out_ribbon", ImVec2(0, outerH), ImGuiChildFlags_None,
                      ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);

    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 winP0 = ImGui::GetWindowPos();
    const float winW = ImGui::GetWindowWidth();
    const float padX = dp(22.0f);
    const float barW = std::max(dp(400.0f), winW - padX * 2.0f);
    const float barH = dp(44.0f);
    const float halfW = barW * 0.5f;
    const float r = dp(10.0f);

    const float barYOff = dp(6.0f);
    const ImVec2 barP0(winP0.x + padX, winP0.y + barYOff);
    const ImVec2 barP1(barP0.x + barW, barP0.y + barH);
    const float midX = std::round(barP0.x + halfW);
    const float cy = barP0.y + barH * 0.5f;

    const bool isHp = (config_.params.outputTarget == OutputTarget::Headphones);
    const bool canHt = uiSnap_.preflight.physicalIsMultichannel;

    // Outer translucent dark glass rail
    dl->AddRectFilled(barP0, barP1, IM_COL32(13, 18, 30, 198), r);
    dl->AddRect(barP0, barP1, kColHairlineMid, r, 0, 1.0f);

    // ---- LEFT HALF: 🎧 耳机空间音效 ----
    ImGui::SetCursorPos(ImVec2(padX, barYOff));
    if (ImGui::InvisibleButton("##ribbon_hp", ImVec2(halfW, barH))) {
        if (!isHp) {
            config_.params.outputTarget = OutputTarget::Headphones;
            pushParamsAndSave(true);
            audioCtrl_.setOutputTarget(OutputTarget::Headphones);
        }
    }
    const bool hpHov = ImGui::IsItemHovered();

    const ImVec2 leftP0 = barP0;
    const ImVec2 leftP1(midX, barP1.y);
    if (isHp) {
        dl->AddRectFilled(leftP0, leftP1, IM_COL32(28, 128, 168, 66), r, ImDrawFlags_RoundCornersLeft);
        dl->AddRect(leftP0, leftP1, IM_COL32(38, 216, 246, 178), r, ImDrawFlags_RoundCornersLeft, 1.25f);
        const float glowW = std::min(halfW * 0.44f, dp(210.0f));
        dl->AddRectFilled(ImVec2(leftP0.x + (halfW - glowW) * 0.5f, barP1.y - dp(2.8f)),
                          ImVec2(leftP0.x + (halfW + glowW) * 0.5f, barP1.y),
                          kColCyan, 1.5f);
    } else if (hpHov) {
        dl->AddRectFilled(leftP0, leftP1, IM_COL32(255, 255, 255, 16), r, ImDrawFlags_RoundCornersLeft);
    }

    ImGui::PushFont(isHp && fonts_.bold ? fonts_.bold : fonts_.regular, isHp ? typo::kSectionHeader : typo::kControl);
    const char* hpLbl = "耳机空间音效";
    const ImVec2 hpTs = ImGui::CalcTextSize(hpLbl);
    const float hpIconR = dp(9.5f);
    const float hpGap = dp(11.0f);
    const float hpGroupW = hpIconR * 2.0f + hpGap + hpTs.x;
    const float hpStartX = leftP0.x + (halfW - hpGroupW) * 0.5f;
    DrawVectorIcon(dl, VectorIcon::Headphones, ImVec2(hpStartX + hpIconR, cy), hpIconR,
                   isHp ? kColCyanBright : (hpHov ? kColTextPrimary : kColTextSecondary), dpiScale_);
    dl->AddText(ImVec2(hpStartX + hpIconR * 2.0f + hpGap, cy - hpTs.y * 0.5f),
                isHp ? kColTextPrimary : (hpHov ? kColTextPrimary : kColTextSecondary), hpLbl);
    ImGui::PopFont();

    // ---- RIGHT HALF: 🔊 家庭影院 ----
    ImGui::SetCursorPos(ImVec2(padX + halfW, barYOff));
    if (ImGui::InvisibleButton("##ribbon_ht", ImVec2(halfW, barH))) {
        if (canHt) {
            if (isHp) {
                abortHearingTest();
                config_.params.personalHearingAbBypass = false;
                eqSubTab_ = 0;
                if (activePage_ == AppPage::Hearing) {
                    activePage_ = AppPage::Equalizer;
                }
                config_.params.outputTarget = OutputTarget::HomeTheater71;
                pushParamsAndSave(true);
                audioCtrl_.setOutputTarget(OutputTarget::HomeTheater71);
            }
        } else {
            openDeviceModal_ = true;
        }
    }
    const bool htHov = ImGui::IsItemHovered();
    if (!canHt && ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
        DolbyTooltip("未检测到多声道音箱（点击切换设备）", dpiScale_);
    }

    const ImVec2 rightP0(midX, barP0.y);
    const ImVec2 rightP1 = barP1;
    const bool htActive = !isHp && canHt;
    if (htActive) {
        dl->AddRectFilled(rightP0, rightP1, IM_COL32(28, 128, 168, 66), r, ImDrawFlags_RoundCornersRight);
        dl->AddRect(rightP0, rightP1, IM_COL32(38, 216, 246, 178), r, ImDrawFlags_RoundCornersRight, 1.25f);
        const float glowW = std::min(halfW * 0.44f, dp(210.0f));
        dl->AddRectFilled(ImVec2(rightP0.x + (halfW - glowW) * 0.5f, barP1.y - dp(2.8f)),
                          ImVec2(rightP0.x + (halfW + glowW) * 0.5f, barP1.y),
                          kColCyan, 1.5f);
    } else if (htHov) {
        dl->AddRectFilled(rightP0, rightP1, IM_COL32(255, 255, 255, canHt ? 16 : 10), r, ImDrawFlags_RoundCornersRight);
    }

    dl->AddLine(ImVec2(midX, barP0.y + dp(6.0f)), ImVec2(midX, barP1.y - dp(6.0f)),
                IM_COL32(255, 255, 255, 28), 1.0f);

    const char* htLbl = canHt ? "家庭影院（多声道音箱）" : "家庭影院";
    const char* htSub = canHt ? nullptr : "未接入多声道音箱";
    ImGui::PushFont(htActive && fonts_.bold ? fonts_.bold : fonts_.regular, htActive ? typo::kSectionHeader : typo::kControl);
    const ImVec2 htTs = ImGui::CalcTextSize(htLbl);
    ImGui::PopFont();

    float subPillW = 0.0f, subPillH = 0.0f;
    ImVec2 subTs(0, 0);
    if (htSub) {
        ImGui::PushFont(fonts_.regular, typo::kCaption);
        subTs = ImGui::CalcTextSize(htSub);
        subPillW = subTs.x + dp(16.0f);
        subPillH = subTs.y + dp(5.0f);
        ImGui::PopFont();
    }

    const float htIconR = dp(9.2f);
    const float htGap1 = dp(10.0f);
    const float htGap2 = htSub ? dp(10.0f) : 0.0f;
    const float htGroupW = htIconR * 2.0f + htGap1 + htTs.x + htGap2 + subPillW;
    const float htStartX = rightP0.x + (halfW - htGroupW) * 0.5f;

    const ImU32 htIconCol = htActive ? kColCyanBright
                                     : (canHt ? (htHov ? kColTextPrimary : kColTextSecondary)
                                              : (htHov ? kColTextSecondary : IM_COL32(126, 140, 166, 165)));
    const ImU32 htTxtCol  = htActive ? kColTextPrimary
                                     : (canHt ? (htHov ? kColTextPrimary : kColTextSecondary)
                                              : (htHov ? IM_COL32(184, 196, 218, 225) : IM_COL32(142, 156, 180, 188)));
    DrawVectorIcon(dl, VectorIcon::HomeTheater, ImVec2(htStartX + htIconR, cy), htIconR, htIconCol, dpiScale_);

    ImGui::PushFont(htActive && fonts_.bold ? fonts_.bold : fonts_.regular, htActive ? typo::kSectionHeader : typo::kControl);
    dl->AddText(ImVec2(htStartX + htIconR * 2.0f + htGap1, cy - htTs.y * 0.5f), htTxtCol, htLbl);
    ImGui::PopFont();

    if (htSub) {
        const ImVec2 sp0(htStartX + htIconR * 2.0f + htGap1 + htTs.x + htGap2, cy - subPillH * 0.5f);
        dl->AddRectFilled(sp0, ImVec2(sp0.x + subPillW, sp0.y + subPillH), IM_COL32(255, 255, 255, 13), subPillH * 0.5f);
        ImGui::PushFont(fonts_.regular, typo::kCaption);
        dl->AddText(ImVec2(sp0.x + dp(8.0f), cy - subTs.y * 0.5f),
                    htHov ? kColTextSecondary : IM_COL32(138, 152, 178, 190), htSub);
        ImGui::PopFont();
    }

    dl->AddLine(ImVec2(winP0.x, winP0.y + outerH - 1.0f), ImVec2(winP0.x + winW, winP0.y + outerH - 1.0f), kColHairline, 1.0f);

    ImGui::EndChild();
}

// =============================================================================
// CONDITIONAL SLIM BANNERS (DYNAMIC WRAPPED HEIGHT — ZERO BUTTON CLIPPING!)
// =============================================================================
void SpatialStageApp::renderSlimBanners() {
    auto drawBanner = [&](const char* id, ImU32 bgCol, ImU32 bdCol, ImVec4 txtCol,
                          const std::string& msg, const char* actLabel, auto onAct, bool* dismissFlag) {
        ImGui::PushFont(fonts_.regular, typo::kBody);
        const float banW = std::max(dp(300.0f), ImGui::GetContentRegionAvail().x - dp(32.0f));
        const float actW = (actLabel && *actLabel) ? (ImGui::CalcTextSize(actLabel).x + dp(26.0f)) : 0.0f;
        const float closeW = dismissFlag ? dp(30.0f) : 0.0f;
        const float rightCtrlW = actW + (actW > 0.0f && closeW > 0.0f ? dp(8.0f) : 0.0f) + closeW;
        const float availMsgW = std::max(dp(180.0f), banW - dp(28.0f) - rightCtrlW - (rightCtrlW > 0.0f ? dp(14.0f) : 0.0f));
        const float wrappedH = ImGui::CalcTextSize(msg.c_str(), nullptr, false, availMsgW).y;
        const float bh = std::max(dp(46.0f), wrappedH + dp(18.0f));

        ImGui::SetCursorPosX(dp(16));
        ImGui::BeginChild(id, ImVec2(banW, bh), ImGuiChildFlags_None,
                          ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
        ImDrawList* dl = ImGui::GetWindowDrawList();
        const ImVec2 p0 = ImGui::GetWindowPos();
        const ImVec2 sz = ImGui::GetWindowSize();
        dl->AddRectFilled(p0, ImVec2(p0.x + sz.x, p0.y + sz.y), bgCol, dp(8));
        dl->AddRect(p0, ImVec2(p0.x + sz.x, p0.y + sz.y), bdCol, dp(8));

        const float textY = (bh - wrappedH) * 0.5f;
        ImGui::SetCursorPos(ImVec2(dp(14), textY));
        ImGui::PushTextWrapPos(dp(14) + availMsgW);
        ImGui::TextColored(txtCol, "%s", msg.c_str());
        ImGui::PopTextWrapPos();

        float rx = sz.x - dp(12);
        if (dismissFlag) {
            rx -= dp(26);
            ImGui::SetCursorPos(ImVec2(rx, (bh - dp(26)) * 0.5f));
            const ImVec2 xp = ImGui::GetCursorScreenPos();
            if (ImGui::InvisibleButton("##cls", ImVec2(dp(26), dp(26)))) *dismissFlag = true;
            DrawVectorIcon(dl, VectorIcon::CloseX, ImVec2(xp.x + dp(13), xp.y + dp(13)), dp(6.2f),
                           ImGui::IsItemHovered() ? kColTextPrimary : kColTextSecondary, dpiScale_);
            rx -= dp(8);
        }
        if (actLabel && *actLabel) {
            rx -= actW;
            ImGui::SetCursorPos(ImVec2(rx, (bh - dp(32.0f)) * 0.5f));
            if (DolbyOutlineButton(actLabel, ImVec2(actW, dp(32)), dpiScale_)) {
                onAct();
            }
        }
        ImGui::EndChild();
        ImGui::PopFont();
        ImGui::Dummy(ImVec2(0, dp(4)));
    };

    if (engine_.meters().feedbackTripped.load(std::memory_order_relaxed)) {
        drawBanner("##fb_ban", IM_COL32(95, 22, 26, 220), IM_COL32(248, 113, 113, 190),
                   ImVec4(1.0f, 0.85f, 0.85f, 1.0f),
                   "安全熔断已触发：检测到持续满幅回环信号，输出已静音保护耳机。",
                   "解除静音", [this]() { engine_.clearFeedbackTrip(); }, nullptr);
    }
    if (!uiSnap_.audioInitialized) return;
    if (!uiSnap_.preflight.hasVirtualSink) {
        return;
    }
    if (!uiSnap_.preflight.virtualSinkPassesAudio) {
        drawBanner("##dead_ban", IM_COL32(82, 34, 20, 210), IM_COL32(251, 146, 60, 175),
                   ImVec4(1.0f, 0.86f, 0.65f, 1.0f),
                   "所选虚拟通道当前无回环信号（例如 VB-Matrix / Voicemeeter 未启动或未配置），请启动对应程序或切换至正常通道（如 CABLE Input / Voicemeeter Input）。",
                   "切换设备", [this]() { openDeviceModal_ = true; }, nullptr);
    }
    if (uiSnap_.preferredPhysicalUnplugged) {
        drawBanner("##unplug_ban", IM_COL32(72, 48, 18, 210), IM_COL32(251, 191, 36, 160),
                   ImVec4(1.0f, 0.88f, 0.55f, 1.0f),
                   "锁定输出设备（" + uiSnap_.preflight.preferredPhysicalName + "）已断开，输出已暂停；重新连接后将自动恢复。",
                   "改选输出", [this]() { openDeviceModal_ = true; }, nullptr);
    }
    if (uiSnap_.preflight.vbMatrixOrVoicemeeterRunning && !dismissRouterWarn_) {
        drawBanner("##vb_ban", IM_COL32(66, 46, 18, 200), IM_COL32(251, 191, 36, 140),
                   ImVec4(1.0f, 0.88f, 0.55f, 1.0f),
                   "检测到 " + uiSnap_.preflight.runningRouterName + " 正在运行，若其同时将该通道转发到耳机可能产生重音。",
                   "切换通道", [this]() { openDeviceModal_ = true; }, &dismissRouterWarn_);
    }
    if (uiSnap_.preflight.physicalHasSysFxEnabled && !dismissSysFxWarn_) {
        drawBanner("##sfx_ban", IM_COL32(62, 44, 18, 195), IM_COL32(251, 191, 36, 130),
                   ImVec4(1.0f, 0.88f, 0.58f, 1.0f),
                   "输出设备开启了 Windows 自带音频增强或空间音效，建议关闭以免重复处理导致声音发闷。",
                   "声音面板", []() { ShellExecuteW(nullptr, L"open", L"control.exe", L"mmsys.cpl,,0", nullptr, SW_SHOWNORMAL); },
                   &dismissSysFxWarn_);
    }
    if (uiSnap_.routerPolicyDegraded && !dismissPolicyWarn_) {
        drawBanner("##pol_ban", IM_COL32(68, 44, 20, 205), IM_COL32(251, 191, 36, 150),
                   ImVec4(1.0f, 0.88f, 0.58f, 1.0f),
                   uiSnap_.routerPolicyReason.empty()
                       ? "单应用路由暂不可用，请开启「全局应用」继续使用空间音效（通话/DAW 直通保护暂不可用）。"
                       : uiSnap_.routerPolicyReason,
                   uiSnap_.globalModeRunning ? "" : "开启全局应用",
                   [this]() { requestGlobalSpatialMode(true, true); }, &dismissPolicyWarn_);
    }
    if (hotkeyConflict_) {
        drawBanner("##hk_ban", IM_COL32(64, 40, 22, 200), IM_COL32(251, 146, 60, 140),
                   ImVec4(1.0f, 0.85f, 0.60f, 1.0f),
                   "快捷键 " + TrayAndHotkey::formatHotkeyLabel(config_.hotkeyModifiers, config_.hotkeyVk) + " 已被其他程序占用，可一键更换。",
                   "改为 Win+Alt+S", [this]() {
                       config_.hotkeyModifiers = MOD_WIN | MOD_ALT;
                       config_.hotkeyVk = 'S';
                       if (!smokeTestMode_) {
                           hotkeyConflict_ = !trayHotkey_.registerHotkey(hwnd_, config_.hotkeyModifiers, config_.hotkeyVk);
                       }
                       pushParamsAndSave(true);
                   }, nullptr);
    }
}

// =============================================================================
// CACHED ZERO-ALLOCATION STATUS FOOTER (60 FPS HOT-PATH CLEAN!)
// =============================================================================
void SpatialStageApp::renderStatusFooter() {
    const float h = dp(56.0f);
    ImGui::BeginChild("##footer", ImVec2(0, h), ImGuiChildFlags_None,
                      ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 p0 = ImGui::GetWindowPos();
    const float w = ImGui::GetWindowWidth();
    const float cy = p0.y + h * 0.5f;

    dl->AddRectFilled(p0, ImVec2(p0.x + w, p0.y + h), IM_COL32(10, 13, 22, 200));
    dl->AddLine(p0, ImVec2(p0.x + w, p0.y), kColHairline, 1.0f);

    const uint32_t dpiBits = eq_ui::canonFloatBits(dpiScale_);
    ImGui::PushFont(fonts_.regular, typo::kBody);
    if (!footerCache_.btnValid || footerCache_.btnDpiBits != dpiBits) {
        footerCache_.btn1W = ImGui::CalcTextSize("切换设备").x + dp(26.0f);
        footerCache_.btn2W = ImGui::CalcTextSize("声音面板").x + dp(26.0f);
        footerCache_.rightBlockW = footerCache_.btn1W + footerCache_.btn2W + dp(32) + dp(34);
        footerCache_.btnDpiBits = dpiBits;
        footerCache_.btnValid = true;
    }
    const float btn1W = footerCache_.btn1W;
    const float btn2W = footerCache_.btn2W;
    const float rightBlockW = footerCache_.rightBlockW;

    const auto& tel = audioCtrl_.telemetry();
    const auto st = static_cast<BridgeState>(tel.state.load(std::memory_order_relaxed));
    const int capCh = tel.captureChannels.load(std::memory_order_relaxed);
    const int renCh = tel.renderChannels.load(std::memory_order_relaxed);
    const bool ok = (st == BridgeState::Running && uiSnap_.preflight.virtualSinkPassesAudio);
    const ImU32 dotCol = !uiSnap_.audioInitialized ? kColCyan
                                                   : (ok ? kColGreen : (st == BridgeState::DeviceLost ? kColAmber : kColRed));

    const float chainHitW = std::max(dp(40.0f), w - rightBlockW - dp(20.0f));
    const bool missingVirtualSink = uiSnap_.audioInitialized && !uiSnap_.preflight.hasVirtualSink;
    const bool canClickDiag = uiSnap_.audioInitialized && !missingVirtualSink;
    bool chainTipHov = false;
    if (uiSnap_.audioInitialized) {
        ImGui::SetCursorPos(ImVec2(dp(12), 0));
        const bool chainClicked = ImGui::InvisibleButton("##chain_tip", ImVec2(chainHitW, h));
        const bool chainHov = ImGui::IsItemHovered();
        chainTipHov = ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort);
        if (chainHov && canClickDiag) {
            dl->AddRectFilled(ImVec2(p0.x + dp(10.0f), p0.y + dp(8.0f)),
                              ImVec2(p0.x + dp(12.0f) + chainHitW, p0.y + h - dp(8.0f)),
                              IM_COL32(255, 255, 255, 11), dp(8.0f));
            ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        }
        if (chainClicked && canClickDiag) {
            navigateToPage(AppPage::AppsGlobal);
        }
    }

    float curX = p0.x + dp(20);
    dl->AddCircleFilled(ImVec2(curX + dp(4.8f), cy), dp(4.8f), dotCol, 12);
    curX += dp(20);

    const char* stTxt = !uiSnap_.audioInitialized
                            ? "初始化音频引擎..."
                            : (ok ? "运行中" : (!uiSnap_.preflight.virtualSinkPassesAudio ? "通道无信号" : "等待重连"));
    const ImVec2 stTs = ImGui::CalcTextSize(stTxt);
    dl->AddText(ImVec2(curX, cy - stTs.y * 0.5f), ok ? kColGreen : (!uiSnap_.audioInitialized ? kColCyan : kColAmber), stTxt);
    curX += stTs.x + dp(18);

    if (uiSnap_.audioInitialized) {
        const float chainMaxW = std::max(dp(120), w - rightBlockW - (curX - p0.x) - dp(24));
        const uint32_t maxWBits = eq_ui::canonFloatBits(chainMaxW);

        const bool fullChanged = !footerCache_.fullValid ||
                                 footerCache_.fullSnapVer != lastReadSnapVersion_ ||
                                 footerCache_.fullAudioInit != uiSnap_.audioInitialized ||
                                 footerCache_.fullCapCh != capCh ||
                                 footerCache_.fullRenCh != renCh;
        if (fullChanged) {
            footerCache_.fullVirt = (uiSnap_.preflight.preferredVirtualName.empty() ? "无虚拟通道" : uiSnap_.preflight.preferredVirtualName) +
                                    " (" + std::to_string(capCh) + "ch)";
            footerCache_.fullPhys = (uiSnap_.preflight.preferredPhysicalName.empty() ? "无输出设备" : uiSnap_.preflight.preferredPhysicalName) +
                                    " (" + std::to_string(renCh) + "ch)";
            footerCache_.fullSnapVer = lastReadSnapVersion_;
            footerCache_.fullAudioInit = uiSnap_.audioInitialized;
            footerCache_.fullCapCh = capCh;
            footerCache_.fullRenCh = renCh;
            footerCache_.fullValid = true;
            footerCache_.truncValid = false;
        }
        if (!footerCache_.truncValid ||
            footerCache_.truncMaxWBits != maxWBits ||
            footerCache_.truncDpiBits != dpiBits) {
            const float chevSpace = dp(28);
            const float virtMaxW = (chainMaxW - chevSpace) * 0.46f;
            const float physMaxW = (chainMaxW - chevSpace) * 0.54f;
            footerCache_.dispVirt = TruncateUtf8ToWidth(footerCache_.fullVirt, virtMaxW);
            footerCache_.dispPhys = TruncateUtf8ToWidth(footerCache_.fullPhys, physMaxW);
            footerCache_.vtTs = ImGui::CalcTextSize(footerCache_.dispVirt.c_str());
            footerCache_.ptTs = ImGui::CalcTextSize(footerCache_.dispPhys.c_str());
            footerCache_.truncMaxWBits = maxWBits;
            footerCache_.truncDpiBits = dpiBits;
            footerCache_.truncValid = true;
        }

        dl->AddText(ImVec2(curX, cy - footerCache_.vtTs.y * 0.5f), IM_COL32(198, 210, 230, 240), footerCache_.dispVirt.c_str());
        curX += footerCache_.vtTs.x + dp(14);

        DrawVectorIcon(dl, VectorIcon::ChevronRight, ImVec2(curX, cy), dp(6.0f), kColCyan, dpiScale_);
        curX += dp(14);

        dl->AddText(ImVec2(curX, cy - footerCache_.ptTs.y * 0.5f), kColTextPrimary, footerCache_.dispPhys.c_str());

        if (chainTipHov) {
            const bool showClickHint = canClickDiag && (activePage_ != AppPage::AppsGlobal);
            DolbyTooltipFmt(dpiScale_, "%s  →  %s%s%s",
                            footerCache_.fullVirt.c_str(), footerCache_.fullPhys.c_str(),
                            tel.renderRawMode.load(std::memory_order_relaxed) ? " (RAW)" : "",
                            showClickHint ? "\n点击查看音频诊断" : "");
        }
    }

    ImGui::SetCursorPos(ImVec2(w - rightBlockW, (h - dp(36)) * 0.5f));
    if (DolbyOutlineButton("切换设备##ft_dev", ImVec2(btn1W, dp(36)), dpiScale_)) {
        openDeviceModal_ = true;
    }
    ImGui::SameLine(0, dp(8));
    if (DolbyOutlineButton("声音面板##ft_cpl", ImVec2(btn2W, dp(36)), dpiScale_)) {
        ShellExecuteW(nullptr, L"open", L"control.exe", L"mmsys.cpl,,0", nullptr, SW_SHOWNORMAL);
    }
    ImGui::PopFont();

    const bool isHp = (config_.params.outputTarget == OutputTarget::Headphones);
    DrawVectorIcon(dl, isHp ? VectorIcon::Headphones : VectorIcon::HomeTheater,
                   ImVec2(p0.x + w - dp(24), cy), dp(8.8f), kColCyan, dpiScale_);

    ImGui::EndChild();
}

void SpatialStageApp::renderDevicePickerModal() {
    if (openDeviceModal_) {
        audioCtrl_.requestProbeAllVirtualSinks();
        ImGui::OpenPopup("音频通道设备选择");
        openDeviceModal_ = false;
    }
    const ImVec2 vpSz = ImGui::GetMainViewport()->Size;
    ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    const float modalW = std::clamp(dp(640.0f), dp(500.0f), vpSz.x - dp(40.0f));
    const float maxModalH = std::max(dp(380.0f), vpSz.y * 0.84f);
    ImGui::SetNextWindowSizeConstraints(ImVec2(modalW, dp(280.0f)), ImVec2(modalW, maxModalH));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(dp(24), dp(20)));
    if (ImGui::BeginPopupModal("音频通道设备选择", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        const float innerW = modalW - dp(48.0f);
        const float listMaxH = std::max(dp(200.0f), maxModalH - dp(128.0f));

        ImGui::BeginChild("##dev_scroll", ImVec2(innerW, std::min(listMaxH, dp(460.0f))), ImGuiChildFlags_None);
        const float rowW = ImGui::GetContentRegionAvail().x - dp(6.0f);

        ImGui::PushFont(fonts_.bold ? fonts_.bold : fonts_.regular, typo::kModalSection);
        ImGui::Text("① 虚拟输入通道");
        ImGui::PopFont();
        if (uiSnap_.probingDevices) {
            ImGui::SameLine(0, dp(12));
            ImGui::PushFont(fonts_.regular, typo::kBody);
            ImGui::TextColored(ImVec4(0.38f, 0.85f, 1.0f, 1.0f), "正在后台检测回环信号...");
            ImGui::PopFont();
        }
        ImGui::Dummy(ImVec2(0, dp(8)));

        ImGui::PushFont(fonts_.regular, typo::kControl);
        int vIdx = 0;
        for (const auto& ep : uiSnap_.endpoints) {
            if (!ep.isVirtualSink) continue;
            const bool sel = (ep.id == uiSnap_.activeVirtualId);
            const bool dead = (ep.loopbackProbed && !ep.loopbackVerified);
            const std::string title = AudioDeviceManager::wideToUtf8(ep.friendlyName) +
                                      "  (" + std::to_string(ep.channels) + "ch / " + std::to_string(ep.sampleRate / 1000) + "kHz)";
            const char* tag = ep.loopbackProbed ? (ep.loopbackVerified ? "信号正常" : "无回环信号") : nullptr;
            const ImU32 tagCol = ep.loopbackVerified ? kColGreen : kColAmber;
            ImGui::PushID(vIdx++);
            if (DolbyRadioRow("##vrow", title.c_str(), tag, sel, dead, tagCol, rowW, dpiScale_)) {
                config_.preferredVirtualSinkId = ep.id;
                pushParamsAndSave(true);
                audioCtrl_.selectPreferredVirtualSink(ep.id);
            }
            ImGui::PopID();
            ImGui::Dummy(ImVec2(0, dp(5)));
        }
        ImGui::PopFont();

        ImGui::Dummy(ImVec2(0, dp(10)));
        ImGui::Separator();
        ImGui::Dummy(ImVec2(0, dp(12)));

        ImGui::PushFont(fonts_.bold ? fonts_.bold : fonts_.regular, typo::kModalSection);
        ImGui::Text("② 耳机 / 音箱输出设备");
        ImGui::PopFont();
        ImGui::Dummy(ImVec2(0, dp(8)));

        ImGui::PushFont(fonts_.regular, typo::kControl);
        int pIdx = 0;
        for (const auto& ep : uiSnap_.endpoints) {
            if (ep.isVirtualSink) continue;
            const bool sel = (ep.id == uiSnap_.activePhysicalId);
            const std::string title = AudioDeviceManager::wideToUtf8(ep.friendlyName) +
                                      "  (" + std::to_string(ep.channels) + "ch)";
            const char* tag = ep.supportsRaw ? "RAW" : nullptr;
            ImGui::PushID(1000 + pIdx++);
            if (DolbyRadioRow("##prow", title.c_str(), tag, sel, false, kColCyan, rowW, dpiScale_)) {
                config_.preferredPhysicalOutputId = ep.id;
                pushParamsAndSave(true);
                audioCtrl_.selectPreferredPhysicalOutput(ep.id);
            }
            ImGui::PopID();
            ImGui::Dummy(ImVec2(0, dp(5)));
        }
        ImGui::PopFont();
        ImGui::EndChild();

        ImGui::Dummy(ImVec2(0, dp(10)));
        ImGui::Separator();
        ImGui::Dummy(ImVec2(0, dp(10)));
        ImGui::PushFont(fonts_.regular, typo::kAction);
        ImGui::SetCursorPosX(innerW - dp(86.0f));
        if (DolbyOutlineButton("完成", ImVec2(dp(108), dp(38)), dpiScale_, true)) {
            ImGui::CloseCurrentPopup();
        }
        ImGui::PopFont();
        ImGui::EndPopup();
    }
    ImGui::PopStyleVar();
}

}  // namespace spatial
