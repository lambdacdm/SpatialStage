// SpatialStage — "设置" Page: General Preferences, Hotkeys, Beginner Guide & Version/Update Checker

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
// VIEW 5: 设置 (常规与快捷键 + 新手 2 步开声指南 + 版本信息与 GitHub 检查更新)
// =============================================================================
void SpatialStageApp::renderPageSettings(float width, float height) {
    ImGui::BeginChild("##page_settings", ImVec2(width, height), ImGuiChildFlags_None);
    bool changed = false;

    const bool compactSet = (height < dp(565.0f));
    const float padX = compactSet ? dp(28.0f) : dp(36.0f);
    const float contentW = width - padX * 2.0f;
    const float topY = compactSet ? dp(12.0f) : dp(18.0f);

    ImGui::SetCursorPos(ImVec2(padX, topY));
    ImGui::PushFont(fonts_.bold ? fonts_.bold : fonts_.regular, compactSet ? typo::kPageTitleTight : typo::kPageTitle);
    const float pageTitleH = ImGui::GetTextLineHeight();
    ImGui::Text("设置");
    ImGui::PopFont();

    // Right-aligned global app-exit + Developer Mode mirror on the Settings header row (0 vertical cost!)
    {
        ImGui::PushFont(fonts_.regular, compactSet ? typo::kCaption : typo::kBody);
        const char* exitLbl = "完全退出并还原所有音频路由";
        const float exitBtnW = ImGui::CalcTextSize(exitLbl).x + dp(24.0f);
        const float exitBtnH = dp(compactSet ? 30.0f : 34.0f);
        const bool devOn = config_.developerModeEnabled;
        const bool devProto = config_.devActiveIsProto || !config_.devBaseSlot.isExactFactoryBaseline();
        const char* devLbl = devOn ? "开发者模式：已开" : (devProto ? "开发者模式 (实验生效中)" : "开发者模式");
        const float devBtnW = ImGui::CalcTextSize(devLbl).x + dp(24.0f);
        const float btnGap = dp(10.0f);
        const float exitX = padX + contentW - exitBtnW;
        const float devX = exitX - btnGap - devBtnW;
        const float btnY = topY + (pageTitleH - exitBtnH) * 0.5f;

        ImGui::SetCursorPos(ImVec2(devX, btnY));
        char devId[64];
        std::snprintf(devId, sizeof(devId), "%s##set_dev_mode", devLbl);
        if (DolbyOutlineButton(devId, ImVec2(devBtnW, exitBtnH), dpiScale_, devOn || devProto,
                               devProto ? kColAmber : kColCyan)) {
            toggleDeveloperMode(true);
        }
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
            DolbyTooltip("在左侧栏底部显示开发者实时对比与实验台入口 (Ctrl+Shift+D)", dpiScale_);
        }

        ImGui::SetCursorPos(ImVec2(exitX, btnY));
        if (DolbyOutlineButton("完全退出并还原所有音频路由##set_exit", ImVec2(exitBtnW, exitBtnH), dpiScale_)) {
            requestExit();
            PostMessageW(hwnd_, WM_CLOSE, 0, 0);
        }
        ImGui::PopFont();
    }

    const float colY = compactSet ? dp(54.0f) : dp(68.0f);
    const float availH = std::max(dp(340.0f), height - colY - dp(12.0f));
    const float colGap = compactSet ? dp(16.0f) : dp(22.0f);
    const float leftW = std::floor((contentW - colGap) * 0.48f);
    const float rightX = padX + leftW + colGap;
    const float rightW = contentW - leftW - colGap;
    const float cardPadX = dp(compactSet ? 16.0f : 20.0f);
    const float cardPadY = dp(compactSet ? 12.0f : 18.0f);
    const float cardGapV = dp(compactSet ? 10.0f : 14.0f);
    const float topRowH = std::max(dp(compactSet ? 242.0f : 316.0f),
                                   std::floor((availH - cardGapV) * (compactSet ? 0.625f : 0.605f)));
    const float botRowH = std::max(dp(132.0f), availH - cardGapV - topRowH);

    auto beginGlassCard = [&](const char* id, ImVec2 pos, ImVec2 sz, ImGuiWindowFlags extraFlags = 0,
                              float customPadY = -1.0f, float customItemSpY = -1.0f) {
        ImGui::SetCursorPos(pos);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding,
                            ImVec2(cardPadX, (customPadY >= 0.0f) ? customPadY : cardPadY));
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing,
                            ImVec2(dp(8.0f), (customItemSpY >= 0.0f) ? customItemSpY : dp(compactSet ? 4.0f : 8.0f)));
        ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(20.0f / 255.0f, 26.0f / 255.0f, 42.0f / 255.0f, 0.84f));
        ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(1.0f, 1.0f, 1.0f, 0.15f));
        ImGui::PushStyleVar(ImGuiStyleVar_ChildBorderSize, 1.0f);
        ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, dp(12.0f));
        ImGui::BeginChild(id, sz, ImGuiChildFlags_Borders, extraFlags);
    };
    auto endGlassCard = []() {
        ImGui::EndChild();
        ImGui::PopStyleVar(4);
        ImGui::PopStyleColor(2);
    };

    // ---- LEFT TOP CARD: 常规与快捷键 (aligned 1:1 with Right-Top 新手上手指南) ----
    beginGlassCard("##set_left_card", ImVec2(padX, colY), ImVec2(leftW, topRowH), 0,
                   dp(compactSet ? 10.0f : 15.0f), dp(compactSet ? 2.5f : 4.5f));
    {
        const float baseX = ImGui::GetCursorPosX();
        const float topPadL = ImGui::GetCursorPosY();
        const float lw = ImGui::GetContentRegionAvail().x;
        const float cardInnerH = ImGui::GetContentRegionAvail().y;
        ImGui::PushFont(fonts_.bold ? fonts_.bold : fonts_.regular, compactSet ? typo::kCardTitleCompact : typo::kCardTitle);
        ImGui::Text("常规与快捷键");
        ImGui::PopFont();
        ImGui::Dummy(ImVec2(0, compactSet ? dp(2) : dp(5)));

        ImGui::PushFont(fonts_.regular, compactSet ? typo::kBody : typo::kControl);
        const float togW = CalcDolbyToggleWidth("开", "关", dpiScale_);
        auto settingToggleRow = [&](const char* id, const char* title, bool* val) -> bool {
            const float rowY = ImGui::GetCursorPosY();
            const float maxLblW = std::max(dp(120.0f), lw - togW - dp(12.0f));
            const std::string disp = TruncateUtf8ToWidth(title, maxLblW);
            ImGui::SetCursorPos(ImVec2(baseX, rowY + dp(2.0f)));
            ImGui::TextColored(ImVec4(0.88f, 0.92f, 0.98f, 1.0f), "%s", disp.c_str());
            ImGui::SameLine();
            ImGui::SetCursorPos(ImVec2(baseX + lw - togW, rowY));
            const bool hit = DolbyToggle(id, val, "开", "关", dpiScale_);
            ImGui::Dummy(ImVec2(0, compactSet ? dp(1) : dp(3)));
            return hit;
        };

        if (settingToggleRow("##set_osd", "切换时显示桌面提示弹窗 (OSD)", &config_.osdEnabled)) {
            audioCtrl_.setOsdEnabled(config_.osdEnabled);
            changed = true;
        }
        if (settingToggleRow("##set_tray", "关闭窗口时最小化到托盘", &config_.closeToTray)) {
            changed = true;
        }
        if (settingToggleRow("##set_boot", "开机自动启动并静默进托盘", &config_.launchAtLogin)) {
            ConfigStore::setLaunchAtLogin(config_.launchAtLogin);
            changed = true;
        }
        ImGui::PopFont();

        ImGui::Dummy(ImVec2(0, compactSet ? dp(1) : dp(2)));
        ImGui::Separator();
        ImGui::Dummy(ImVec2(0, compactSet ? dp(2) : dp(4)));

        ImGui::SetCursorPosX(baseX);
        ImGui::PushFont(fonts_.regular, compactSet ? typo::kBody : typo::kControlStrong);
        ImGui::Text("环绕声虚拟开关快捷键");
        ImGui::SameLine();
        ImGui::PushFont(fonts_.mono ? fonts_.mono : fonts_.regular, compactSet ? typo::kCaption : typo::kAction);
        const std::string hkNow = TrayAndHotkey::formatHotkeyLabel(config_.hotkeyModifiers, config_.hotkeyVk);
        ImGui::SetCursorPosX(baseX + lw - ImGui::CalcTextSize(hkNow.c_str()).x);
        ImGui::TextColored(hotkeyConflict_ ? ImVec4(1.0f, 0.45f, 0.45f, 1.0f) : ImVec4(0.15f, 0.85f, 0.96f, 1.0f),
                           "%s", hkNow.c_str());
        ImGui::PopFont();
        ImGui::PopFont();
        ImGui::Dummy(ImVec2(0, dp(2)));

        ImGui::PushFont(fonts_.regular, compactSet ? typo::kCaptionTight : typo::kBody);
        const float hkGap = dp(8.0f);
        const float hkBtnW = std::floor((lw - hkGap * 2.0f) / 3.0f);
        const float setBtnH = dp(compactSet ? 26.0f : 31.0f);
        ImGui::SetCursorPosX(baseX);
        if (DolbyOutlineButton("Win+Alt+V", ImVec2(hkBtnW, setBtnH), dpiScale_,
                               config_.hotkeyVk == 'V' && (config_.hotkeyModifiers & MOD_WIN))) {
            config_.hotkeyModifiers = MOD_WIN | MOD_ALT;
            config_.hotkeyVk = 'V';
            if (!smokeTestMode_) hotkeyConflict_ = !trayHotkey_.registerHotkey(hwnd_, config_.hotkeyModifiers, config_.hotkeyVk);
            changed = true;
        }
        ImGui::SameLine(0, hkGap);
        if (DolbyOutlineButton("Win+Alt+S", ImVec2(hkBtnW, setBtnH), dpiScale_,
                               config_.hotkeyVk == 'S' && (config_.hotkeyModifiers & MOD_WIN))) {
            config_.hotkeyModifiers = MOD_WIN | MOD_ALT;
            config_.hotkeyVk = 'S';
            if (!smokeTestMode_) hotkeyConflict_ = !trayHotkey_.registerHotkey(hwnd_, config_.hotkeyModifiers, config_.hotkeyVk);
            changed = true;
        }
        ImGui::SameLine(0, hkGap);
        if (DolbyOutlineButton("Ctrl+Alt+V", ImVec2(lw - (hkBtnW + hkGap) * 2.0f, setBtnH), dpiScale_,
                               config_.hotkeyVk == 'V' && (config_.hotkeyModifiers & MOD_CONTROL))) {
            config_.hotkeyModifiers = MOD_CONTROL | MOD_ALT;
            config_.hotkeyVk = 'V';
            if (!smokeTestMode_) hotkeyConflict_ = !trayHotkey_.registerHotkey(hwnd_, config_.hotkeyModifiers, config_.hotkeyVk);
            changed = true;
        }

        const float testBtnY = std::max(ImGui::GetCursorPosY() + dp(compactSet ? 5.0f : 8.0f),
                                        topPadL + cardInnerH - setBtnH);
        ImGui::SetCursorPos(ImVec2(baseX, testBtnY));
        if (DolbyOutlineButton("测试桌面提示弹窗##set_test_osd", ImVec2(lw, setBtnH), dpiScale_)) {
            osd_.showToast(L"空间环绕声已启用", L"音乐  |  135° 全景空间声场", true);
        }
        ImGui::PopFont();
    }
    endGlassCard();

    // ---- LEFT BOTTOM CARD: 音频引擎 (STANDALONE GLASS CAPSULE ALIGNED 1:1 WITH RIGHT-BOTTOM ABOUT CARD!) ----
    beginGlassCard("##set_engine_card", ImVec2(padX, colY + topRowH + cardGapV), ImVec2(leftW, botRowH), 0,
                   dp(compactSet ? 10.0f : 15.0f), dp(compactSet ? 2.0f : 5.0f));
    {
        const float baseX = ImGui::GetCursorPosX();
        const float lw = ImGui::GetContentRegionAvail().x;
        ImGui::PushFont(fonts_.bold ? fonts_.bold : fonts_.regular, compactSet ? typo::kCardTitleCompact : typo::kCardTitle);
        ImGui::Text("音频引擎");
        ImGui::PopFont();
        ImGui::Dummy(ImVec2(0, compactSet ? dp(3) : dp(8)));

        // 1) 音频桥接延迟档
        {
            const auto& tel = audioCtrl_.telemetry();
            const bool exclNow = (tel.exclusiveActive.load(std::memory_order_relaxed) != 0);
            const auto fbReason = static_cast<ExclusiveFallbackReason>(
                tel.exclusiveFallbackReason.load(std::memory_order_relaxed));
            const float hdrY = ImGui::GetCursorPosY();
            ImGui::SetCursorPosX(baseX);
            ImGui::PushFont(fonts_.regular, compactSet ? typo::kCaption : typo::kBody);
            const float hdrLineH = ImGui::GetTextLineHeight();
            ImGui::TextColored(ImVec4(0.84f, 0.89f, 0.96f, 1.0f), "音频桥接延迟档");
            ImGui::PopFont();

            ImGui::PushFont(fonts_.regular, typo::kCaptionTight);
            const char* bTag = exclNow ? "独占直出中"
                             : (config_.bridgeLatencyProfile == BridgeLatencyProfile::ExclusiveLowLatency &&
                                fbReason != ExclusiveFallbackReason::None && fbReason != ExclusiveFallbackReason::NotRequested)
                                   ? "已安全回落共享"
                                   : (audioCtrl_.latencyProfile() == BridgeLatencyProfile::LowLatency ? "低延迟运行中" : "标准稳健");
            const ImVec4 bTagCol = exclNow ? ImVec4(0.20f, 0.86f, 0.58f, 1.0f)
                                 : (config_.bridgeLatencyProfile == BridgeLatencyProfile::ExclusiveLowLatency && !exclNow)
                                       ? ImVec4(0.98f, 0.78f, 0.30f, 1.0f)
                                       : ImVec4(0.38f, 0.85f, 1.0f, 1.0f);
            ImGui::SetCursorPos(ImVec2(baseX + lw - ImGui::CalcTextSize(bTag).x,
                                       hdrY + (hdrLineH - ImGui::GetTextLineHeight()) * 0.5f));
            ImGui::TextColored(bTagCol, "%s", bTag);
            ImGui::PopFont();

            ImGui::SetCursorPos(ImVec2(baseX, hdrY + hdrLineH + dp(compactSet ? 2.5f : 5.0f)));
            const bool tightSeg = (lw < dp(330.0f));
            ImGui::PushFont(fonts_.regular, tightSeg ? typo::kCaptionTight : typo::kCaption);
            const char* brItemsShort[3] = { "标准", "低延迟", "独占" };
            const char* brItemsFull[3] = { "标准稳健", "竞技低延迟", "独占低延迟" };
            int brIdx = static_cast<int>(config_.bridgeLatencyProfile);
            if (DolbySegmented("##set_bridge_lat", tightSeg ? brItemsShort : brItemsFull, 3, &brIdx,
                               lw, dp(compactSet ? 27.0f : 34.0f), dpiScale_)) {
                applyBridgeLatencyProfile(static_cast<BridgeLatencyProfile>(brIdx), /*isManual=*/true, true);
            }
            ImGui::PopFont();
        }

        ImGui::Dummy(ImVec2(0, compactSet ? dp(4) : dp(10)));

        // 2) 输入声道模式
        {
            const float hdrY = ImGui::GetCursorPosY();
            ImGui::SetCursorPosX(baseX);
            ImGui::PushFont(fonts_.regular, compactSet ? typo::kCaption : typo::kBody);
            const float hdrLineH = ImGui::GetTextLineHeight();
            ImGui::TextColored(ImVec4(0.84f, 0.89f, 0.96f, 1.0f), "输入声道模式");
            ImGui::PopFont();

            ImGui::SetCursorPos(ImVec2(baseX, hdrY + hdrLineH + dp(compactSet ? 2.5f : 5.0f)));
            const bool tightIn = (lw < dp(345.0f));
            ImGui::PushFont(fonts_.regular, tightIn ? typo::kCaptionTight : typo::kCaption);
            const char* inItemsShort[3] = { "自动", "强制 2.0", "强制 7.1" };
            const char* inItemsFull[3] = { "自动识别", "强制立体声", "强制原生 7.1" };
            int inIdx = static_cast<int>(config_.params.inputOverride);
            if (DolbySegmented("##set_in_mode", tightIn ? inItemsShort : inItemsFull, 3, &inIdx,
                               lw, dp(compactSet ? 27.0f : 34.0f), dpiScale_)) {
                config_.params.inputOverride = static_cast<InputOverride>(inIdx);
                changed = true;
            }
            ImGui::PopFont();
        }
    }
    endGlassCard();

    // ---- RIGHT TOP CARD: 新手上手指南（与主界面一致的极简 2 步 + 采样率备注） ----
    const float guideH = topRowH;
    const float aboutH = botRowH;

    beginGlassCard("##set_guide_card", ImVec2(rightX, colY), ImVec2(rightW, guideH));
    {
        const float leftPad = ImGui::GetCursorPosX();
        const float rw = ImGui::GetContentRegionAvail().x;
        ImDrawList* gdl = ImGui::GetWindowDrawList();
        ImGui::PushFont(fonts_.bold ? fonts_.bold : fonts_.regular, compactSet ? typo::kCardTitleCompact : typo::kCardTitle);
        ImGui::Text("新手上手指南");
        const ImVec2 hdrMin = ImGui::GetItemRectMin();
        const ImVec2 hdrMax = ImGui::GetItemRectMax();
        const float afterHdrY = ImGui::GetCursorPosY();
        ImGui::PopFont();

        ImGui::PushFont(fonts_.regular, compactSet ? typo::kCaptionTight : typo::kBody);
        const bool drvReady = uiSnap_.audioInitialized && uiSnap_.preflight.hasVirtualSink &&
                              uiSnap_.preflight.virtualSinkPassesAudio;
        const char* drvBadge = !uiSnap_.audioInitialized ? "检测驱动中..."
                             : (drvReady ? "虚拟驱动已就绪"
                             : (uiSnap_.preflight.hasVirtualSink ? "虚拟通道待配置" : "需安装虚拟声卡"));
        const ImU32 drvCol = !uiSnap_.audioInitialized ? kColTextSecondary
                           : (drvReady ? kColGreen : kColAmber);
        const float pillH = ImGui::GetTextLineHeight() + dp(7.0f);
        const float pillY = hdrMin.y + ((hdrMax.y - hdrMin.y) - pillH) * 0.5f;
        DrawStatusPill(gdl, ImVec2(hdrMax.x + dp(12.0f), pillY), drvBadge, drvCol, dpiScale_);
        ImGui::PopFont();

        ImGui::SetCursorPos(ImVec2(leftPad, afterHdrY + dp(compactSet ? 8.0f : 14.0f)));
        ImGui::PushFont(fonts_.regular, compactSet ? typo::kCaption : typo::kControl);
        const float badgeD = dp(compactSet ? 23.0f : 25.0f);
        const float txtX = leftPad + badgeD + dp(10.0f);
        const float txtMaxW = std::max(dp(120.0f), rw - badgeD - dp(10.0f));
        const float stepLineH = ImGui::GetTextLineHeight();
        auto drawGuideStep = [&](const char* num, const char* body) {
            const float rowY = ImGui::GetCursorPosY();
            ImGui::SetCursorPos(ImVec2(leftPad, rowY));
            const ImVec2 sp = ImGui::GetCursorScreenPos();
            const ImVec2 c(sp.x + badgeD * 0.5f, sp.y + stepLineH * 0.5f);
            gdl->AddCircleFilled(c, badgeD * 0.5f, IM_COL32(38, 216, 246, 36), 20);
            gdl->AddCircle(c, badgeD * 0.5f, IM_COL32(38, 216, 246, 170), 20, 1.0f);
            ImGui::PushFont(fonts_.mono ? fonts_.mono : fonts_.regular, compactSet ? typo::kAxisTick : typo::kCaption);
            const ImVec2 nts = ImGui::CalcTextSize(num);
            gdl->AddText(ImVec2(c.x - nts.x * 0.5f, c.y - nts.y * 0.5f), kColCyanBright, num);
            ImGui::PopFont();

            ImGui::SetCursorPos(ImVec2(txtX, rowY));
            DrawWrappedTextUtf8(body, txtMaxW, ImVec4(0.86f, 0.91f, 0.98f, 1.0f), dp(compactSet ? 2.0f : 3.0f));
            ImGui::Dummy(ImVec2(0, compactSet ? dp(5) : dp(10)));
        };

        drawGuideStep("1", "下载并安装免费 VB-Cable（或 Voicemeeter），装完自动识别，无需常驻打开。");
        drawGuideStep("2", "玩原生 7.1 游戏时，打开下方声音面板，右键虚拟声卡 →「配置扬声器」选 7.1 环绕。");

        ImGui::Dummy(ImVec2(0, compactSet ? dp(6) : dp(10)));
        ImGui::SetCursorPosX(leftPad);
        ImGui::PushFont(fonts_.regular, compactSet ? typo::kCaption : typo::kAction);
        const float bGap = dp(10.0f);
        const float bHalf = std::floor((rw - bGap) * 0.5f);
        const float gBtnH = dp(compactSet ? 34.0f : 38.0f);
        if (DolbyOutlineButton("下载免费 VB-Cable##set_vbc", ImVec2(bHalf, gBtnH), dpiScale_, !drvReady)) {
            ShellExecuteW(nullptr, L"open", L"https://vb-audio.com/Cable/", nullptr, nullptr, SW_SHOWNORMAL);
        }
        ImGui::SameLine(0, bGap);
        if (DolbyOutlineButton("打开系统声音面板##set_cpl", ImVec2(bHalf, gBtnH), dpiScale_)) {
            ShellExecuteW(nullptr, L"open", L"control.exe", L"mmsys.cpl,,0", nullptr, SW_SHOWNORMAL);
        }
        ImGui::PopFont();
        ImGui::PopFont();
    }
    endGlassCard();

    // ---- RIGHT BOTTOM CARD: SpatialStage 版本与检查更新 ----
    beginGlassCard("##set_about_card", ImVec2(rightX, colY + guideH + cardGapV), ImVec2(rightW, aboutH));
    {
        const float leftPad = ImGui::GetCursorPosX();
        const float topPad = ImGui::GetCursorPosY();
        const float rw = ImGui::GetContentRegionAvail().x;
        const float cardInnerH = ImGui::GetContentRegionAvail().y;
        ImDrawList* adl = ImGui::GetWindowDrawList();
        const std::string verStr = appVersionString();
        const UpdateCheckResult upd = updateChecker_.snapshot();
        const bool isChecking = (upd.status == UpdateCheckStatus::Checking);

        ImGui::PushFont(fonts_.bold ? fonts_.bold : fonts_.regular, compactSet ? typo::kCardTitleCompact : typo::kCardTitle);
        const float titleH = ImGui::GetTextLineHeight();
        ImGui::PopFont();
        const float chkBtnH = dp(compactSet ? 30.0f : 34.0f);
        const float hdrRowH = std::max(titleH, chkBtnH);

        ImGui::SetCursorPos(ImVec2(leftPad, topPad + (hdrRowH - titleH) * 0.5f));
        ImGui::PushFont(fonts_.bold ? fonts_.bold : fonts_.regular, compactSet ? typo::kCardTitleCompact : typo::kCardTitle);
        ImGui::Text("SpatialStage");
        const ImVec2 hdrMin = ImGui::GetItemRectMin();
        const ImVec2 hdrMax = ImGui::GetItemRectMax();
        ImGui::PopFont();

        ImGui::PushFont(fonts_.mono ? fonts_.mono : fonts_.regular, compactSet ? typo::kCaptionTight : typo::kBody);
        const float pillH = ImGui::GetTextLineHeight() + dp(7.0f);
        const float pillY = hdrMin.y + ((hdrMax.y - hdrMin.y) - pillH) * 0.5f;
        DrawStatusPill(adl, ImVec2(hdrMax.x + dp(12.0f), pillY), verStr.c_str(), kColCyan, dpiScale_);
        ImGui::PopFont();

        ImGui::PushFont(fonts_.regular, compactSet ? typo::kCaptionTight : typo::kBody);
        const char* chkLbl = isChecking ? "正在检查更新..." : "检查更新";
        const float chkW = ImGui::CalcTextSize(chkLbl).x + dp(26.0f);
        ImGui::SetCursorPos(ImVec2(leftPad + rw - chkW, topPad + (hdrRowH - chkBtnH) * 0.5f));
        if (isChecking) ImGui::BeginDisabled();
        if (DolbyOutlineButton(isChecking ? "正在检查更新...##upd_chk" : "检查更新##upd_chk",
                               ImVec2(chkW, chkBtnH), dpiScale_, !isChecking)) {
            if (!smokeTestMode_) updateChecker_.startCheck(verStr);
        }
        if (isChecking) ImGui::EndDisabled();

        ImGui::SetCursorPos(ImVec2(leftPad, topPad + hdrRowH + dp(8.0f)));
        ImGui::TextDisabled("开源实时空间环绕声与双耳渲染引擎 · MIT 协议");

        if (!upd.message.empty() || upd.status == UpdateCheckStatus::UpdateAvailable) {
            ImGui::Dummy(ImVec2(0, dp(8.0f)));
            const float msgRowY = ImGui::GetCursorPosY();
            ImVec4 msgCol(0.76f, 0.82f, 0.92f, 1.0f);
            if (upd.status == UpdateCheckStatus::UpToDate) msgCol = ImVec4(0.20f, 0.86f, 0.58f, 1.0f);
            else if (upd.status == UpdateCheckStatus::UpdateAvailable ||
                     upd.status == UpdateCheckStatus::DevAhead) msgCol = ImVec4(0.38f, 0.88f, 1.0f, 1.0f);
            else if (upd.status == UpdateCheckStatus::Error || upd.status == UpdateCheckStatus::RateLimited) {
                msgCol = ImVec4(0.98f, 0.78f, 0.30f, 1.0f);
            }

            if (upd.status == UpdateCheckStatus::UpdateAvailable) {
                const float dlW = ImGui::CalcTextSize("前往下载").x + dp(22.0f);
                const float dlH = dp(28.0f);
                const float msgMaxW = std::max(dp(120.0f), rw - dlW - dp(10.0f));
                ImGui::SetCursorPos(ImVec2(leftPad, msgRowY + dp(3.0f)));
                const float msgH = upd.message.empty()
                    ? dp(20.0f)
                    : DrawWrappedTextUtf8(upd.message.c_str(), msgMaxW, msgCol, dp(2.0f));
                ImGui::SetCursorPos(ImVec2(leftPad + rw - dlW, msgRowY + std::max(0.0f, (msgH - dlH) * 0.5f)));
                if (DolbyOutlineButton("前往下载##upd_dl", ImVec2(dlW, dlH), dpiScale_, true)) {
                    const std::wstring wUrl = AudioDeviceManager::utf8ToWide(
                        UpdateChecker::sanitizeReleaseUrl(upd.releaseUrl));
                    ShellExecuteW(nullptr, L"open", wUrl.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
                }
                ImGui::SetCursorPos(ImVec2(leftPad, msgRowY + std::max(msgH + dp(3.0f), dlH)));
            } else {
                ImGui::SetCursorPos(ImVec2(leftPad, msgRowY));
                DrawWrappedTextUtf8(upd.message.c_str(), rw, msgCol, dp(2.0f));
            }
        }

        const float linkBtnH = dp(34.0f);
        const float bottomLinksY = std::max(ImGui::GetCursorPosY() + dp(10.0f),
                                            topPad + cardInnerH - linkBtnH);
        ImGui::SetCursorPos(ImVec2(leftPad, bottomLinksY));
        const float lGap = dp(8.0f);
        const float lBtnW = std::floor((rw - lGap * 2.0f) / 3.0f);
        if (DolbyOutlineButton("GitHub 主页##lnk_gh", ImVec2(lBtnW, linkBtnH), dpiScale_)) {
            ShellExecuteW(nullptr, L"open", L"https://github.com/lambdacdm/SpatialStage", nullptr, nullptr, SW_SHOWNORMAL);
        }
        ImGui::SameLine(0, lGap);
        if (DolbyOutlineButton("Releases 下载##lnk_rel", ImVec2(lBtnW, linkBtnH), dpiScale_)) {
            ShellExecuteW(nullptr, L"open", L"https://github.com/lambdacdm/SpatialStage/releases", nullptr, nullptr, SW_SHOWNORMAL);
        }
        ImGui::SameLine(0, lGap);
        if (DolbyOutlineButton("问题反馈##lnk_iss", ImVec2(lBtnW, linkBtnH), dpiScale_)) {
            ShellExecuteW(nullptr, L"open", L"https://github.com/lambdacdm/SpatialStage/issues", nullptr, nullptr, SW_SHOWNORMAL);
        }
        ImGui::PopFont();
    }
    endGlassCard();

    if (changed) pushParamsAndSave(true);
    ImGui::EndChild();
}

}  // namespace spatial
