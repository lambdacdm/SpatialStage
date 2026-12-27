// SpatialStage — "应用" Page: Global Mode Hero Card, Per-App Audio Routing & Per-Game 7.1 Auto-Presets

#include "app/gui_app.h"

#include <algorithm>
#include <cmath>
#include <string>

#include "app/ui_typography.h"
#include "app/ui_widgets.h"
#include "imgui.h"

namespace spatial {

using namespace ui;

// =============================================================================
// VIEW 3: 应用 (WRAPPED HERO CARD + DYNAMIC PILLS + LARGE TYPOGRAPHY)
// =============================================================================
void SpatialStageApp::renderPageAppsGlobal(float width, float height) {
    ImGui::BeginChild("##page_apps", ImVec2(width, height), ImGuiChildFlags_None);
    ImDrawList* dl = ImGui::GetWindowDrawList();

    const float padX = dp(40.0f);
    const float contentW = width - padX * 2.0f;
    const bool globalOn = uiSnap_.globalModeRunning;

    ImGui::PushFont(fonts_.regular, typo::kControl);
    const float togW = CalcDolbyToggleWidth("已开启", "已关闭", dpiScale_);
    ImGui::PopFont();
    const float textLeftOff = dp(68.0f);
    const float textMaxW = std::max(dp(240.0f), contentW - textLeftOff - togW - dp(36.0f));
    const char* heroDesc = globalOn
        ? "浏览器、音乐播放器与 7.1 游戏全部自动生效；通话与专业音频软件自动直通保护，退出时自动还原系统默认设备。"
        : "开启后无需逐个勾选应用，全电脑影音与游戏即刻进入空间环绕声（通话与专业音频软件仍自动直通保护）。";

    ImGui::PushFont(fonts_.regular, typo::kAction);
    const float descH = ImGui::CalcTextSize(heroDesc, nullptr, false, textMaxW).y;
    ImGui::PopFont();
    const float heroH = std::max(dp(110.0f), dp(68.0f) + descH + dp(18.0f));

    ImGui::SetCursorPos(ImVec2(padX, dp(18)));
    const ImVec2 hp0 = ImGui::GetCursorScreenPos();
    dl->AddRectFilled(hp0, ImVec2(hp0.x + contentW, hp0.y + heroH),
                      globalOn ? IM_COL32(16, 42, 58, 215) : kColGlassBgStrong, dp(12));
    dl->AddRect(hp0, ImVec2(hp0.x + contentW, hp0.y + heroH),
                globalOn ? IM_COL32(38, 216, 246, 170) : kColHairlineMid, dp(12), 0, 1.2f);

    DrawVectorIcon(dl, VectorIcon::GlobalGlobe, ImVec2(hp0.x + dp(36), hp0.y + heroH * 0.5f), dp(16),
                   globalOn ? kColCyanBright : kColTextSecondary, dpiScale_);

    ImGui::SetCursorPos(ImVec2(padX + textLeftOff, dp(28)));
    ImGui::PushFont(fonts_.bold ? fonts_.bold : fonts_.regular, typo::kCardTitleLg);
    ImGui::Text("一键全局应用");
    ImGui::PopFont();
    ImGui::SameLine(0, dp(14));
    ImGui::PushFont(fonts_.regular, typo::kBody);
    DrawStatusPill(dl, ImVec2(ImGui::GetCursorScreenPos().x, ImGui::GetCursorScreenPos().y + dp(2)),
                   globalOn ? "全局生效中 · 音量键同步调节" : "当前为单应用模式",
                   globalOn ? kColGreen : kColTextSecondary, dpiScale_);
    ImGui::PopFont();

    ImGui::SetCursorPos(ImVec2(padX + textLeftOff, dp(68)));
    ImGui::PushFont(fonts_.regular, typo::kAction);
    ImGui::PushTextWrapPos(padX + textLeftOff + textMaxW);
    ImGui::TextColored(ImVec4(0.76f, 0.82f, 0.91f, 1.0f), "%s", heroDesc);
    ImGui::PopTextWrapPos();
    ImGui::PopFont();

    ImGui::SetCursorPos(ImVec2(padX + contentW - togW - dp(18), dp(18) + (heroH - dp(28.0f)) * 0.5f));
    bool gm = globalOn;
    ImGui::PushFont(fonts_.regular, typo::kControl);
    if (DolbyToggle("##card_global_tog", &gm, "已开启", "已关闭", dpiScale_)) {
        requestGlobalSpatialMode(gm, true);
    }
    ImGui::PopFont();

    // 2. Sub-tabs + Right-Aligned Dynamic Action Buttons
    const float subY = dp(18) + heroH + dp(16);
    ImGui::SetCursorPos(ImVec2(padX, subY));
    const char* subLbls[2] = { "正在播放的应用", "游戏 7.1 自动预设" };
    ImGui::PushFont(fonts_.regular, typo::kControlStrong);
    DolbySegmented("##apps_subtab", subLbls, 2, &appsSubTab_, dp(432), dp(40), dpiScale_);
    ImGui::PopFont();

    ImGui::PushFont(fonts_.regular, typo::kAction);
    const float bRefW = ImGui::CalcTextSize("刷新列表").x + dp(24.0f);
    const float bAllW = ImGui::CalcTextSize("全部接入").x + dp(24.0f);
    const float bResW = ImGui::CalcTextSize("全部还原").x + dp(24.0f);
    const float bGap  = dp(8.0f);
    const float bH    = dp(38.0f);
    if (!globalOn && !uiSnap_.routerPolicyDegraded && appsSubTab_ == 0) {
        const float bx0 = padX + contentW - (bRefW + bAllW + bResW + bGap * 2.0f);
        ImGui::SetCursorPos(ImVec2(bx0, subY + dp(2)));
        if (DolbyOutlineButton("刷新列表", ImVec2(bRefW, bH), dpiScale_)) {
            audioCtrl_.requestSessionRefresh(/*coalesced=*/false);
        }
        ImGui::SetCursorPos(ImVec2(bx0 + bRefW + bGap, subY + dp(2)));
        if (DolbyOutlineButton("全部接入", ImVec2(bAllW, bH), dpiScale_, true)) {
            auto appsCopy = uiSnap_.sessions;
            for (const auto& s : appsCopy) {
                if (!s.isVoiceExcluded) toggleInWList(config_.autoRouteApps, s.exeName, true);
            }
            configDirty_ = true;
            audioCtrl_.routeAllEligibleApps(std::move(appsCopy), config_.autoRouteApps);
        }
        ImGui::SetCursorPos(ImVec2(bx0 + bRefW + bAllW + bGap * 2.0f, subY + dp(2)));
        if (DolbyOutlineButton("全部还原", ImVec2(bResW, bH), dpiScale_)) {
            config_.autoRouteApps.clear();
            configDirty_ = true;
            audioCtrl_.unrouteAllApps();
        }
    } else {
        ImGui::SetCursorPos(ImVec2(padX + contentW - bRefW, subY + dp(2)));
        if (DolbyOutlineButton("刷新列表", ImVec2(bRefW, bH), dpiScale_)) {
            audioCtrl_.requestSessionRefresh(/*coalesced=*/false);
        }
    }
    ImGui::PopFont();

    // 3. Scrollable App / Game List
    const float listTop = subY + dp(50);
    const float listH = std::max(dp(160), height - listTop - dp(16));
    ImGui::SetCursorPos(ImVec2(padX, listTop));
    ImGui::BeginChild("##apps_scroll", ImVec2(contentW, listH), ImGuiChildFlags_None);
    ImDrawList* sdl = ImGui::GetWindowDrawList();

    if (appsSubTab_ == 0) {
        if (uiSnap_.routerPolicyDegraded && !globalOn) {
            ImGui::SetCursorPos(ImVec2(dp(8), dp(6)));
            ImGui::PushFont(fonts_.regular, typo::kBody);
            ImGui::PushTextWrapPos(ImGui::GetContentRegionAvail().x - dp(12));
            ImGui::TextColored(ImVec4(0.98f, 0.78f, 0.30f, 1.0f), "%s",
                               uiSnap_.routerPolicyReason.empty()
                                   ? "当前系统暂不支持单应用路由，请使用上方「一键全局应用」。"
                                   : uiSnap_.routerPolicyReason.c_str());
            ImGui::PopTextWrapPos();
            ImGui::PopFont();
            ImGui::Dummy(ImVec2(0, dp(8)));
        }
        ImGui::PushFont(fonts_.regular, typo::kControl);
        if (uiSnap_.sessions.empty()) {
            ImGui::SetCursorPos(ImVec2(dp(10), dp(18)));
            ImGui::PushTextWrapPos(ImGui::GetContentRegionAvail().x - dp(12));
            ImGui::TextDisabled(uiSnap_.audioInitialized
                                    ? "暂未检测到正在发声的应用。打开音乐播放器、浏览器或游戏后会自动出现在这里。"
                                    : "正在后台扫描音频会话...");
            ImGui::PopTextWrapPos();
        } else {
            const float appTogW = CalcDolbyToggleWidth("已接入", "直通", dpiScale_);
            for (size_t i = 0; i < uiSnap_.sessions.size(); ++i) {
                const auto& s = uiSnap_.sessions[i];
                const float rowH = dp(56);
                const ImVec2 rp0 = ImGui::GetCursorScreenPos();
                const float rw = ImGui::GetContentRegionAvail().x;
                const float rowTopLocal = rp0.y - ImGui::GetWindowPos().y;
                const float rcy = rp0.y + rowH * 0.5f;

                if (ImGui::IsMouseHoveringRect(rp0, ImVec2(rp0.x + rw, rp0.y + rowH))) {
                    sdl->AddRectFilled(rp0, ImVec2(rp0.x + rw, rp0.y + rowH), IM_COL32(255, 255, 255, 8), dp(6));
                }
                sdl->AddLine(ImVec2(rp0.x, rp0.y + rowH - 1.0f), ImVec2(rp0.x + rw, rp0.y + rowH - 1.0f), kColHairline, 1.0f);
                sdl->AddCircleFilled(ImVec2(rp0.x + dp(14), rcy), dp(4.8f),
                                     s.isActive ? kColGreen : IM_COL32(106, 120, 144, 165), 12);

                float rightCtrlW = appTogW + dp(10);
                if (s.isVoiceExcluded) rightCtrlW = ImGui::CalcTextSize("物理直通").x + dp(16);
                else if (globalOn)     rightCtrlW = ImGui::CalcTextSize("全局已接入").x + dp(16);

                ImGui::PushFont(fonts_.regular, typo::kBody);
                float pillsTotalW = 0.0f;
                const bool showPlayPill = !s.isVoiceExcluded && s.isActive;
                const bool showRestartPill = !s.isVoiceExcluded && !globalOn && s.isRoutedToVirtual && s.isActive && !s.activeStreamOnVirtual;
                if (s.isVoiceExcluded) {
                    pillsTotalW = ImGui::CalcTextSize("通话 / 专业音频直通").x + dp(34);
                } else {
                    if (showPlayPill)    pillsTotalW += ImGui::CalcTextSize("播放中").x + dp(34);
                    if (showRestartPill) pillsTotalW += ImGui::CalcTextSize("请暂停再播放生效").x + dp(34);
                }
                ImGui::PopFont();

                const std::string exeUtf8 = AudioDeviceManager::wideToUtf8(s.exeName);
                const float nameMaxW = std::max(dp(100.0f), rw - dp(32.0f) - rightCtrlW - pillsTotalW - dp(16.0f));
                const std::string dispExe = TruncateUtf8ToWidth(exeUtf8, nameMaxW);

                ImGui::SetCursorPos(ImVec2(dp(32), rowTopLocal + (rowH - ImGui::GetTextLineHeight()) * 0.5f));
                ImGui::Text("%s", dispExe.c_str());

                float pillX = rp0.x + dp(32) + ImGui::CalcTextSize(dispExe.c_str()).x + dp(14);
                ImGui::PushFont(fonts_.regular, typo::kBody);
                const float pillY = rcy - (ImGui::GetTextLineHeight() + dp(7.0f)) * 0.5f;
                if (s.isVoiceExcluded) {
                    DrawStatusPill(sdl, ImVec2(pillX, pillY), "通话 / 专业音频直通", kColAmber, dpiScale_);
                } else {
                    if (showPlayPill) {
                        float pw = 0.0f;
                        DrawStatusPill(sdl, ImVec2(pillX, pillY), "播放中", kColGreen, dpiScale_, &pw);
                        pillX += pw + dp(8);
                    }
                    if (showRestartPill) {
                        DrawStatusPill(sdl, ImVec2(pillX, pillY), "请暂停再播放生效", kColAmber, dpiScale_);
                    }
                }
                ImGui::PopFont();

                if (s.isVoiceExcluded) {
                    const float tw = ImGui::CalcTextSize("物理直通").x;
                    ImGui::SetCursorPos(ImVec2(rw - tw - dp(8), rowTopLocal + (rowH - ImGui::GetTextLineHeight()) * 0.5f));
                    ImGui::TextDisabled("物理直通");
                } else if (globalOn) {
                    const float tw = ImGui::CalcTextSize("全局已接入").x;
                    ImGui::SetCursorPos(ImVec2(rw - tw - dp(8), rowTopLocal + (rowH - ImGui::GetTextLineHeight()) * 0.5f));
                    ImGui::TextColored(ImVec4(0.20f, 0.86f, 0.58f, 1.0f), "全局已接入");
                } else if (uiSnap_.routerPolicyDegraded) {
                    const float tw = ImGui::CalcTextSize("请开全局应用").x;
                    ImGui::SetCursorPos(ImVec2(rw - tw - dp(8), rowTopLocal + (rowH - ImGui::GetTextLineHeight()) * 0.5f));
                    ImGui::TextColored(ImVec4(0.96f, 0.74f, 0.28f, 0.92f), "请开全局应用");
                } else {
                    ImGui::SetCursorPos(ImVec2(rw - appTogW - dp(6), rowTopLocal + (rowH - dp(27.0f)) * 0.5f));
                    ImGui::PushID(static_cast<int>(i + 500));
                    bool routed = s.isRoutedToVirtual;
                    if (DolbyToggle("##app_tog", &routed, "已接入", "直通", dpiScale_)) {
                        toggleInWList(config_.autoRouteApps, s.exeName, routed);
                        configDirty_ = true;
                        audioCtrl_.setAppRouted(s.allPids, s.exeName, routed, config_.autoRouteApps);
                    }
                    ImGui::PopID();
                }
                ImGui::SetCursorPos(ImVec2(0, rowTopLocal + rowH));
                ImGui::Dummy(ImVec2(0, 0));
            }
        }
        ImGui::PopFont();
    } else {
        // Master toggle for automatic per-game preset & low-latency bridge switching
        {
            const float hdrY = ImGui::GetCursorPosY();
            const float availW = ImGui::GetContentRegionAvail().x;
            ImGui::PushFont(fonts_.regular, typo::kControl);
            const float autoTogW = CalcDolbyToggleWidth("自动切换：开", "自动切换：关", dpiScale_);
            ImGui::PopFont();
            ImGui::PushFont(fonts_.regular, typo::kBody);
            ImGui::PushTextWrapPos(std::max(dp(180.0f), availW - autoTogW - dp(16.0f)));
            ImGui::TextDisabled("启动游戏时自动应用对应定位预设与低延迟桥接；退出后自动还原音乐预设（语音软件保持直通保护）：");
            ImGui::PopTextWrapPos();
            ImGui::PopFont();
            const float afterWrapY = ImGui::GetCursorPosY();
            ImGui::SetCursorPos(ImVec2(availW - autoTogW - dp(6.0f), hdrY));
            ImGui::PushFont(fonts_.regular, typo::kControl);
            if (DolbyToggle("##gm_auto_master", &config_.gameAutoPresetEnabled, "自动切换：开", "自动切换：关", dpiScale_)) {
                configDirty_ = true;
            }
            ImGui::PopFont();
            ImGui::SetCursorPosY(std::max(afterWrapY, hdrY + dp(32.0f)));
        }
        ImGui::Dummy(ImVec2(0, dp(8)));
        ImGui::PushFont(fonts_.regular, typo::kControl);
        if (uiSnap_.installedGames.empty()) {
            ImGui::TextDisabled("暂未扫描到已安装的游戏记录。");
        } else {
            const float gmTogW = CalcDolbyToggleWidth("自动 7.1", "关闭", dpiScale_);
            const float modeSegW = dp(248.0f);
            for (size_t i = 0; i < uiSnap_.installedGames.size(); ++i) {
                auto& g = uiSnap_.installedGames[i];
                const float rowH = dp(52);
                const ImVec2 rp0 = ImGui::GetCursorScreenPos();
                const float rw = ImGui::GetContentRegionAvail().x;
                const float rowTopLocal = rp0.y - ImGui::GetWindowPos().y;
                if (ImGui::IsMouseHoveringRect(rp0, ImVec2(rp0.x + rw, rp0.y + rowH))) {
                    sdl->AddRectFilled(rp0, ImVec2(rp0.x + rw, rp0.y + rowH), IM_COL32(255, 255, 255, 8), dp(6));
                }
                sdl->AddLine(ImVec2(rp0.x, rp0.y + rowH - 1.0f), ImVec2(rp0.x + rw, rp0.y + rowH - 1.0f), kColHairline, 1.0f);

                const std::wstring exeKey = game_preset_util::canonicalizeExeKey(g.exeName);
                const GamePresetRule* existingRule = gamePresetResolver_.findRule(exeKey);
                GamePresetRule curRule = existingRule ? *existingRule : GamePresetRule{};
                curRule.exeKey = exeKey;
                curRule.autoRoute71 = g.autoRoute71;

                int modeIdx = 0;
                if (curRule.mode == GamePresetMode::CompetitiveFps) modeIdx = 1;
                else if (curRule.mode == GamePresetMode::Immersive3A) modeIdx = 2;
                else if (curRule.mode == GamePresetMode::Off) modeIdx = 3;

                const float rightTotalW = modeSegW + dp(12.0f) + gmTogW + dp(12.0f);
                const std::string gName = TruncateUtf8ToWidth(AudioDeviceManager::wideToUtf8(g.exeName),
                                                              std::max(dp(100.0f), rw - rightTotalW - dp(16.0f)));
                ImGui::SetCursorPos(ImVec2(dp(10), rowTopLocal + (rowH - ImGui::GetTextLineHeight()) * 0.5f));
                ImGui::Text("%s", gName.c_str());

                ImGui::PushID(static_cast<int>(i + 8000));
                ImGui::SetCursorPos(ImVec2(rw - gmTogW - modeSegW - dp(18.0f), rowTopLocal + (rowH - dp(30.0f)) * 0.5f));
                ImGui::PushFont(fonts_.regular, typo::kCaption);
                const char* gmModeLbls[4] = { "自动", "FPS", "3A", "关" };
                if (DolbySegmented("##gm_mode_seg", gmModeLbls, 4, &modeIdx, modeSegW, dp(30.0f), dpiScale_)) {
                    curRule.mode = (modeIdx == 1) ? GamePresetMode::CompetitiveFps
                                 : (modeIdx == 2) ? GamePresetMode::Immersive3A
                                 : (modeIdx == 3) ? GamePresetMode::Off
                                                  : GamePresetMode::Auto;
                    upsertGamePresetRuleUi(curRule);
                }
                if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
                    const GameGenreHint gh = game_preset_util::classifyGameGenreHint(g.exeName, g.fullPath);
                    const char* hintStr = (gh == GameGenreHint::CompetitiveFps) ? "自动识别：竞技 FPS（无反射 + 低延迟）"
                                        : (gh == GameGenreHint::Immersive3A)    ? "自动识别：3A 沉浸（宽声场 + 低延迟）"
                                        : (gh == GameGenreHint::RhythmOptOut)   ? "自动识别：音游（自动跳过不改动声场）"
                                                                                : "自动识别：通用游戏（3A 沉浸 + 低延迟）";
                    DolbyTooltip(hintStr, dpiScale_);
                }
                ImGui::PopFont();

                ImGui::SetCursorPos(ImVec2(rw - gmTogW - dp(6), rowTopLocal + (rowH - dp(27.0f)) * 0.5f));
                bool en = g.autoRoute71;
                if (DolbyToggle("##gm_tog", &en, "自动 7.1", "关闭", dpiScale_)) {
                    g.autoRoute71 = en;
                    curRule.autoRoute71 = en;
                    upsertGamePresetRuleUi(curRule);
                    toggleInWList(config_.gameProfiles71, g.exeName, en);
                    configDirty_ = true;
                    audioCtrl_.setGameProfiles71(config_.gameProfiles71);
                }
                ImGui::PopID();
                ImGui::SetCursorPos(ImVec2(0, rowTopLocal + rowH));
                ImGui::Dummy(ImVec2(0, 0));
            }
        }
        ImGui::PopFont();
    }
    ImGui::EndChild();
    ImGui::EndChild();
}

}  // namespace spatial
