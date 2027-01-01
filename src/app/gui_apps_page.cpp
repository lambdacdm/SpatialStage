// SpatialStage — "应用" Page: Full-Width Global Hero Card + 60/40 Split
// Top: Full-width "一键全局应用" Hero Card
// Bottom-Left (~60%): Per-App Audio Routing & Per-Game 7.1 Auto-Presets
// Bottom-Right (~40%): Pure Live Audio Status & Diagnostics Glass Card

#include "app/gui_app.h"

#include <shellapi.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>

#include "app/ui_typography.h"
#include "app/ui_widgets.h"
#include "imgui.h"

namespace spatial {

using namespace ui;

// =============================================================================
// VIEW 4: 应用与音频诊断 (FULL-WIDTH GLOBAL HERO + 60/40 LOWER SPLIT)
// =============================================================================
void SpatialStageApp::renderPageAppsGlobal(float width, float height) {
    ImGui::BeginChild("##page_apps", ImVec2(width, height), ImGuiChildFlags_None,
                      ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    ImDrawList* dl = ImGui::GetWindowDrawList();

    const bool narrowApps = (width < dp(960.0f));
    const bool compactH = (height < dp(540.0f));
    const float padX = narrowApps ? dp(20.0f) : dp(32.0f);
    const float topY = compactH ? dp(12.0f) : dp(16.0f);
    const float colGap = narrowApps ? dp(14.0f) : dp(20.0f);
    const float contentW = std::max(dp(440.0f), width - padX * 2.0f);
    const bool globalOn = uiSnap_.globalModeRunning;

    // =========================================================================
    // TOP ROW (FULL WIDTH): 一键全局应用 HERO CARD
    // =========================================================================
    ImGui::PushFont(fonts_.regular, typo::kControl);
    const float togW = CalcDolbyToggleWidth("已开启", "已关闭", dpiScale_);
    ImGui::PopFont();

    const float textLeftOff = narrowApps ? dp(58.0f) : dp(66.0f);
    const float textMaxW = std::max(dp(240.0f), contentW - textLeftOff - togW - dp(36.0f));
    const char* heroDesc = globalOn
        ? "浏览器、音乐播放器与 7.1 游戏全部自动生效；通话与专业音频软件自动直通保护，退出时自动还原系统默认设备。"
        : "开启后无需逐个勾选应用，全电脑影音与游戏即刻进入空间环绕声（通话与专业音频软件仍自动直通保护）。";

    ImGui::PushFont(fonts_.regular, narrowApps ? typo::kBody : typo::kAction);
    const float descH = ImGui::CalcTextSize(heroDesc, nullptr, false, textMaxW).y;
    ImGui::PopFont();
    const float titleTopOff = compactH ? dp(11.0f) : dp(13.0f);
    const float descTopOff = compactH ? dp(43.0f) : dp(48.0f);
    const float heroH = std::max(compactH ? dp(82.0f) : dp(92.0f), descTopOff + descH + dp(14.0f));

    ImGui::SetCursorPos(ImVec2(padX, topY));
    const ImVec2 hp0 = ImGui::GetCursorScreenPos();
    dl->AddRectFilled(hp0, ImVec2(hp0.x + contentW, hp0.y + heroH),
                      globalOn ? IM_COL32(16, 42, 58, 215) : kColGlassBgStrong, dp(12));
    dl->AddRect(hp0, ImVec2(hp0.x + contentW, hp0.y + heroH),
                globalOn ? IM_COL32(38, 216, 246, 170) : kColHairlineMid, dp(12), 0, 1.2f);

    DrawVectorIcon(dl, VectorIcon::GlobalGlobe,
                   ImVec2(hp0.x + (narrowApps ? dp(30.0f) : dp(35.0f)), hp0.y + heroH * 0.5f),
                   narrowApps ? dp(14.0f) : dp(15.5f),
                   globalOn ? kColCyanBright : kColTextSecondary, dpiScale_);

    const float toggleLocalX = padX + contentW - togW - dp(18.0f);
    ImGui::SetCursorPos(ImVec2(padX + textLeftOff, topY + titleTopOff));
    ImGui::PushFont(fonts_.bold ? fonts_.bold : fonts_.regular, narrowApps ? typo::kCardTitle : typo::kCardTitleLg);
    const float titleW = ImGui::CalcTextSize("一键全局应用").x;
    const float titleH = ImGui::GetTextLineHeight();
    ImGui::Text("一键全局应用");
    ImGui::PopFont();

    // Right-bounded status pill beside hero title
    {
        const float pillLocalX = padX + textLeftOff + titleW + dp(12.0f);
        const float maxPillTotalW = toggleLocalX - pillLocalX - dp(12.0f);
        if (maxPillTotalW >= dp(60.0f)) {
            ImGui::PushFont(fonts_.regular, typo::kBody);
            const char* rawPill = globalOn ? "全局生效中 · 音量键同步调节" : "当前为单应用模式";
            const std::string dispPill = TruncateUtf8ToWidth(rawPill, std::max(dp(36.0f), maxPillTotalW - dp(20.0f)));
            const float ph = ImGui::GetTextLineHeight() + dp(7.0f);
            const ImVec2 winP0 = ImGui::GetWindowPos();
            DrawStatusPill(dl, ImVec2(winP0.x + pillLocalX, winP0.y + topY + titleTopOff + (titleH - ph) * 0.5f),
                           dispPill.c_str(), globalOn ? kColGreen : kColTextSecondary, dpiScale_);
            ImGui::PopFont();
        }
    }

    ImGui::SetCursorPos(ImVec2(padX + textLeftOff, topY + descTopOff));
    ImGui::PushFont(fonts_.regular, narrowApps ? typo::kBody : typo::kAction);
    DrawWrappedTextUtf8(heroDesc, textMaxW, ImVec4(0.76f, 0.82f, 0.91f, 1.0f), dp(2.0f));
    ImGui::PopFont();

    ImGui::SetCursorPos(ImVec2(toggleLocalX, topY + (heroH - dp(28.0f)) * 0.5f));
    bool gm = globalOn;
    ImGui::PushFont(fonts_.regular, typo::kControl);
    if (DolbyToggle("##card_global_tog", &gm, "已开启", "已关闭", dpiScale_)) {
        requestGlobalSpatialMode(gm, true);
    }
    ImGui::PopFont();

    // =========================================================================
    // LOWER 60/40 SPLIT: LEFT (APPS & GAMES LIST) | RIGHT (AUDIO DIAGNOSTICS)
    // =========================================================================
    const float bodyY = topY + heroH + (compactH ? dp(12.0f) : dp(16.0f));
    const float bodyH = std::max(dp(200.0f), height - bodyY - dp(12.0f));
    const float rightW = std::clamp(std::floor((contentW - colGap) * 0.40f), dp(312.0f), dp(424.0f));
    const float leftW = std::max(dp(360.0f), contentW - colGap - rightW);
    const float rightX = padX + leftW + colGap;

    // ---- LEFT COLUMN (~60%): SUB-TABS + COMPACT TOOLBAR + SCROLL LIST ----
    const float subH = dp(36.0f);
    ImGui::SetCursorPos(ImVec2(padX, bodyY));
    const char* subLbls[2] = { "正在播放的应用", "游戏 7.1 自动预设" };
    ImGui::PushFont(fonts_.regular, narrowApps ? typo::kControl : typo::kControlStrong);
    DolbySegmented("##apps_subtab", subLbls, 2, &appsSubTab_, leftW, subH, dpiScale_);
    ImGui::PopFont();

    const float toolY = bodyY + subH + dp(8.0f);
    const float toolH = dp(30.0f);
    ImGui::PushFont(fonts_.regular, (leftW < dp(520.0f)) ? typo::kCaption : typo::kBody);
    const float bRefW = ImGui::CalcTextSize("刷新列表").x + dp(20.0f);
    const float bAllW = ImGui::CalcTextSize("全部接入").x + dp(20.0f);
    const float bResW = ImGui::CalcTextSize("全部还原").x + dp(20.0f);
    const float bGap = dp(6.0f);

    float rightBtnsStartX = padX + leftW - bRefW;
    if (!globalOn && !uiSnap_.routerPolicyDegraded && appsSubTab_ == 0) {
        rightBtnsStartX = padX + leftW - (bRefW + bAllW + bResW + bGap * 2.0f);
        ImGui::SetCursorPos(ImVec2(rightBtnsStartX, toolY));
        if (DolbyOutlineButton("刷新列表", ImVec2(bRefW, toolH), dpiScale_)) {
            audioCtrl_.requestSessionRefresh(/*coalesced=*/false);
        }
        ImGui::SetCursorPos(ImVec2(rightBtnsStartX + bRefW + bGap, toolY));
        if (DolbyOutlineButton("全部接入", ImVec2(bAllW, toolH), dpiScale_, true)) {
            auto appsCopy = uiSnap_.sessions;
            for (const auto& s : appsCopy) {
                if (!s.isVoiceExcluded) toggleInWList(config_.autoRouteApps, s.exeName, true);
            }
            configDirty_ = true;
            audioCtrl_.routeAllEligibleApps(std::move(appsCopy), config_.autoRouteApps);
        }
        ImGui::SetCursorPos(ImVec2(rightBtnsStartX + bRefW + bAllW + bGap * 2.0f, toolY));
        if (DolbyOutlineButton("全部还原", ImVec2(bResW, toolH), dpiScale_)) {
            config_.autoRouteApps.clear();
            configDirty_ = true;
            audioCtrl_.unrouteAllApps();
        }
    } else {
        ImGui::SetCursorPos(ImVec2(rightBtnsStartX, toolY));
        if (DolbyOutlineButton("刷新列表", ImVec2(bRefW, toolH), dpiScale_)) {
            audioCtrl_.requestSessionRefresh(/*coalesced=*/false);
        }
    }
    ImGui::PopFont();

    const float toolLeftMaxW = std::max(dp(60.0f), rightBtnsStartX - padX - dp(10.0f));
    if (appsSubTab_ == 0) {
        ImGui::PushFont(fonts_.regular, typo::kCaption);
        const std::string cntStr = uiSnap_.sessions.empty()
            ? std::string("应用音频路由")
            : ("检测到 " + std::to_string(uiSnap_.sessions.size()) + " 个音频应用");
        const std::string trCnt = TruncateUtf8ToWidth(cntStr, toolLeftMaxW);
        ImGui::SetCursorPos(ImVec2(padX + dp(2.0f), toolY + (toolH - ImGui::GetTextLineHeight()) * 0.5f));
        ImGui::TextDisabled("%s", trCnt.c_str());
        ImGui::PopFont();
    } else {
        ImGui::SetCursorPos(ImVec2(padX + dp(2.0f), toolY + (toolH - dp(27.0f)) * 0.5f));
        ImGui::PushFont(fonts_.regular, (leftW < dp(500.0f)) ? typo::kBody : typo::kControl);
        if (DolbyToggle("##gm_auto_master", &config_.gameAutoPresetEnabled, "自动切换：开", "自动切换：关", dpiScale_)) {
            configDirty_ = true;
        }
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
            DolbyTooltip("启动游戏时自动切至对应定位预设与低延迟桥接，退出自动还原", dpiScale_);
        }
        ImGui::PopFont();
    }

    const float listTop = toolY + toolH + dp(8.0f);
    const float listH = std::max(dp(110.0f), (bodyY + bodyH) - listTop);
    ImGui::SetCursorPos(ImVec2(padX, listTop));
    ImGui::BeginChild("##apps_scroll", ImVec2(leftW, listH), ImGuiChildFlags_None);
    ImDrawList* sdl = ImGui::GetWindowDrawList();

    if (appsSubTab_ == 0) {
        if (uiSnap_.routerPolicyDegraded && !globalOn) {
            ImGui::SetCursorPos(ImVec2(dp(4), dp(4)));
            ImGui::PushFont(fonts_.regular, typo::kCaption);
            ImGui::PushTextWrapPos(ImGui::GetContentRegionAvail().x - dp(8));
            ImGui::TextColored(ImVec4(0.98f, 0.78f, 0.30f, 1.0f), "%s",
                               uiSnap_.routerPolicyReason.empty()
                                   ? "当前系统暂不支持单应用路由，请使用上方「一键全局应用」。"
                                   : uiSnap_.routerPolicyReason.c_str());
            ImGui::PopTextWrapPos();
            ImGui::PopFont();
            ImGui::Dummy(ImVec2(0, dp(6)));
        }
        ImGui::PushFont(fonts_.regular, narrowApps ? typo::kAction : typo::kControl);
        if (uiSnap_.sessions.empty()) {
            ImGui::SetCursorPos(ImVec2(dp(6), dp(14)));
            ImGui::PushTextWrapPos(ImGui::GetContentRegionAvail().x - dp(10));
            ImGui::TextDisabled(uiSnap_.audioInitialized
                                    ? "暂未检测到正在发声的应用。打开音乐播放器、浏览器或游戏后会自动出现在这里。"
                                    : "正在后台扫描音频会话...");
            ImGui::PopTextWrapPos();
        } else {
            for (size_t i = 0; i < uiSnap_.sessions.size(); ++i) {
                const auto& s = uiSnap_.sessions[i];
                const float rowH = dp(50);
                const ImVec2 rp0 = ImGui::GetCursorScreenPos();
                const float rw = ImGui::GetContentRegionAvail().x;
                const bool compactRow = (rw < dp(520.0f));
                const char* aOnTxt = compactRow ? "接入" : "已接入";
                const float appTogW = CalcDolbyToggleWidth(aOnTxt, "直通", dpiScale_);
                const float rowTopLocal = ImGui::GetCursorPosY();
                const float rcy = rp0.y + rowH * 0.5f;

                if (ImGui::IsWindowHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem) &&
                    ImGui::IsMouseHoveringRect(rp0, ImVec2(rp0.x + rw, rp0.y + rowH))) {
                    sdl->AddRectFilled(rp0, ImVec2(rp0.x + rw, rp0.y + rowH), IM_COL32(255, 255, 255, 8), dp(6));
                }
                sdl->AddLine(ImVec2(rp0.x, rp0.y + rowH - 1.0f), ImVec2(rp0.x + rw, rp0.y + rowH - 1.0f), kColHairline, 1.0f);
                sdl->AddCircleFilled(ImVec2(rp0.x + dp(12), rcy), dp(4.4f),
                                     s.isActive ? kColGreen : IM_COL32(106, 120, 144, 165), 12);

                float rightCtrlW = appTogW + dp(10);
                if (s.isVoiceExcluded)                 rightCtrlW = ImGui::CalcTextSize("物理直通").x + dp(14);
                else if (globalOn)                     rightCtrlW = ImGui::CalcTextSize("全局已接入").x + dp(14);
                else if (uiSnap_.routerPolicyDegraded) rightCtrlW = ImGui::CalcTextSize("请开全局应用").x + dp(14);

                const char* voicePillTxt = compactRow ? "语音/专业直通" : "通话 / 专业音频直通";
                const char* restartPillTxt = compactRow ? "暂停再播生效" : "请暂停再播放生效";
                const bool showRestartPill = !s.isVoiceExcluded && !globalOn && s.isRoutedToVirtual && s.isActive && !s.activeStreamOnVirtual;
                const bool showPlayPill = !s.isVoiceExcluded && s.isActive && !(compactRow && showRestartPill);

                ImGui::PushFont(fonts_.regular, compactRow ? typo::kCaption : typo::kBody);
                float pillsTotalW = 0.0f;
                if (s.isVoiceExcluded) {
                    pillsTotalW = ImGui::CalcTextSize(voicePillTxt).x + dp(28);
                } else {
                    if (showPlayPill)    pillsTotalW += ImGui::CalcTextSize("播放中").x + dp(26);
                    if (showRestartPill) pillsTotalW += ImGui::CalcTextSize(restartPillTxt).x + dp(28);
                }
                ImGui::PopFont();

                const std::string exeUtf8 = AudioDeviceManager::wideToUtf8(s.exeName);
                const float nameMaxW = std::max(dp(56.0f), rw - dp(28.0f) - rightCtrlW - pillsTotalW - dp(12.0f));
                const std::string dispExe = TruncateUtf8ToWidth(exeUtf8, nameMaxW);

                ImGui::SetCursorPos(ImVec2(dp(26), rowTopLocal + (rowH - ImGui::GetTextLineHeight()) * 0.5f));
                ImGui::Text("%s", dispExe.c_str());

                float pillX = rp0.x + dp(26) + ImGui::CalcTextSize(dispExe.c_str()).x + dp(10);
                const float maxPillRight = rp0.x + rw - rightCtrlW - dp(6);
                ImGui::PushFont(fonts_.regular, compactRow ? typo::kCaption : typo::kBody);
                const float pillY = rcy - (ImGui::GetTextLineHeight() + dp(7.0f)) * 0.5f;
                if (s.isVoiceExcluded) {
                    if (pillX + dp(40) < maxPillRight) {
                        DrawStatusPill(sdl, ImVec2(pillX, pillY), voicePillTxt, kColAmber, dpiScale_);
                    }
                } else {
                    if (showPlayPill && pillX + dp(34) < maxPillRight) {
                        float pw = 0.0f;
                        DrawStatusPill(sdl, ImVec2(pillX, pillY), "播放中", kColGreen, dpiScale_, &pw);
                        pillX += pw + dp(6);
                    }
                    if (showRestartPill && pillX + dp(44) < maxPillRight) {
                        DrawStatusPill(sdl, ImVec2(pillX, pillY), restartPillTxt, kColAmber, dpiScale_);
                    }
                }
                ImGui::PopFont();

                if (s.isVoiceExcluded) {
                    const float tw = ImGui::CalcTextSize("物理直通").x;
                    ImGui::SetCursorPos(ImVec2(rw - tw - dp(6), rowTopLocal + (rowH - ImGui::GetTextLineHeight()) * 0.5f));
                    ImGui::TextDisabled("物理直通");
                } else if (globalOn) {
                    const float tw = ImGui::CalcTextSize("全局已接入").x;
                    ImGui::SetCursorPos(ImVec2(rw - tw - dp(6), rowTopLocal + (rowH - ImGui::GetTextLineHeight()) * 0.5f));
                    ImGui::TextColored(ImVec4(0.20f, 0.86f, 0.58f, 1.0f), "全局已接入");
                } else if (uiSnap_.routerPolicyDegraded) {
                    const float tw = ImGui::CalcTextSize("请开全局应用").x;
                    ImGui::SetCursorPos(ImVec2(rw - tw - dp(6), rowTopLocal + (rowH - ImGui::GetTextLineHeight()) * 0.5f));
                    ImGui::TextColored(ImVec4(0.96f, 0.74f, 0.28f, 0.92f), "请开全局应用");
                } else {
                    ImGui::SetCursorPos(ImVec2(rw - appTogW - dp(4), rowTopLocal + (rowH - dp(27.0f)) * 0.5f));
                    ImGui::PushID(static_cast<int>(i + 500));
                    bool routed = s.isRoutedToVirtual;
                    if (DolbyToggle("##app_tog", &routed, aOnTxt, "直通", dpiScale_)) {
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
        ImGui::PushFont(fonts_.regular, narrowApps ? typo::kAction : typo::kControl);
        if (uiSnap_.installedGames.empty()) {
            ImGui::SetCursorPos(ImVec2(dp(6), dp(14)));
            ImGui::TextDisabled("暂未扫描到已安装的游戏记录。");
        } else {
            for (size_t i = 0; i < uiSnap_.installedGames.size(); ++i) {
                auto& g = uiSnap_.installedGames[i];
                const float rowH = dp(48);
                const ImVec2 rp0 = ImGui::GetCursorScreenPos();
                const float rw = ImGui::GetContentRegionAvail().x;
                const bool compactRow = (rw < dp(540.0f));
                const char* gOnTxt = compactRow ? "7.1" : "自动 7.1";
                const char* gOffTxt = compactRow ? "关" : "关闭";
                const float gmTogW = CalcDolbyToggleWidth(gOnTxt, gOffTxt, dpiScale_);
                const float modeSegW = compactRow ? dp(164.0f) : dp(208.0f);
                const float rowTopLocal = ImGui::GetCursorPosY();
                if (ImGui::IsWindowHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem) &&
                    ImGui::IsMouseHoveringRect(rp0, ImVec2(rp0.x + rw, rp0.y + rowH))) {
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

                const float rightTotalW = modeSegW + dp(10.0f) + gmTogW + dp(10.0f);
                const std::string gName = TruncateUtf8ToWidth(AudioDeviceManager::wideToUtf8(g.exeName),
                                                              std::max(dp(64.0f), rw - rightTotalW - dp(12.0f)));
                ImGui::SetCursorPos(ImVec2(dp(8), rowTopLocal + (rowH - ImGui::GetTextLineHeight()) * 0.5f));
                ImGui::Text("%s", gName.c_str());

                ImGui::PushID(static_cast<int>(i + 8000));
                ImGui::SetCursorPos(ImVec2(rw - gmTogW - modeSegW - dp(14.0f), rowTopLocal + (rowH - dp(28.0f)) * 0.5f));
                ImGui::PushFont(fonts_.regular, typo::kCaptionTight);
                const char* gmModeLbls[4] = { "自动", "FPS", "3A", "关" };
                if (DolbySegmented("##gm_mode_seg", gmModeLbls, 4, &modeIdx, modeSegW, dp(28.0f), dpiScale_)) {
                    curRule.mode = (modeIdx == 1) ? GamePresetMode::CompetitiveFps
                                 : (modeIdx == 2) ? GamePresetMode::Immersive3A
                                 : (modeIdx == 3) ? GamePresetMode::Off
                                                  : GamePresetMode::Auto;
                    upsertGamePresetRuleUi(curRule);
                }
                if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
                    const GameGenreHint gh = game_preset_util::classifyGameGenreHint(g.exeName, g.fullPath);
                    const char* hintStr = (gh == GameGenreHint::CompetitiveFps) ? "自动识别：竞技 FPS（直达声 + 低延迟）"
                                        : (gh == GameGenreHint::Immersive3A)    ? "自动识别：3A 沉浸（宽声场 + 低延迟）"
                                        : (gh == GameGenreHint::RhythmOptOut)   ? "自动识别：音游（自动跳过）"
                                                                                : "自动识别：通用游戏（3A 沉浸 + 低延迟）";
                    DolbyTooltip(hintStr, dpiScale_);
                }
                ImGui::PopFont();

                ImGui::SetCursorPos(ImVec2(rw - gmTogW - dp(4), rowTopLocal + (rowH - dp(27.0f)) * 0.5f));
                bool en = g.autoRoute71;
                if (DolbyToggle("##gm_tog", &en, gOnTxt, gOffTxt, dpiScale_)) {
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

    // ---- RIGHT COLUMN (~40%): PURE AUDIO STATUS & DIAGNOSTICS GLASS CARD ----
    const float cardPadX = dp(rightW < dp(360.0f) ? 14.0f : 18.0f);
    const float cardPadY = dp(compactH ? 12.0f : 16.0f);
    ImGui::SetCursorPos(ImVec2(rightX, bodyY));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(cardPadX, cardPadY));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(dp(8.0f), compactH ? dp(3.0f) : dp(5.0f)));
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(22.0f / 255.0f, 28.0f / 255.0f, 44.0f / 255.0f, 0.84f));
    ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(1.0f, 1.0f, 1.0f, 0.16f));
    ImGui::PushStyleVar(ImGuiStyleVar_ChildBorderSize, 1.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, dp(12.0f));
    ImGui::BeginChild("##apps_diag_card", ImVec2(rightW, bodyH), ImGuiChildFlags_Borders);
    {
        const auto& tel = audioCtrl_.telemetry();
        const auto st = static_cast<BridgeState>(tel.state.load(std::memory_order_relaxed));
        const float baseX = ImGui::GetCursorPosX();
        const float topPad = ImGui::GetCursorPosY();
        const float innerW = ImGui::GetContentRegionAvail().x;
        const float innerH = ImGui::GetContentRegionAvail().y;

        ImGui::PushFont(fonts_.bold ? fonts_.bold : fonts_.regular, narrowApps ? typo::kCardTitleCompact : typo::kCardTitleDiag);
        ImGui::Text("音频状态与诊断");
        ImGui::PopFont();
        ImGui::Dummy(ImVec2(0, compactH ? dp(3.0f) : dp(8.0f)));

        auto diagRow = [&](const char* k, const std::string& v, ImVec4 vc) {
            ImGui::SetCursorPosX(baseX);
            ImGui::PushFont(fonts_.regular, compactH ? typo::kBody : typo::kAction);
            ImGui::TextDisabled("%s", k);
            const float keyW = ImGui::CalcTextSize(k).x;
            ImGui::PopFont();
            ImGui::SameLine();
            ImGui::PushFont(fonts_.mono ? fonts_.mono : fonts_.regular, compactH ? typo::kCaption : typo::kBody);
            const std::string tr = TruncateUtf8ToWidth(v, std::max(dp(72.0f), innerW - keyW - dp(12.0f)));
            ImGui::SetCursorPosX(baseX + innerW - ImGui::CalcTextSize(tr.c_str()).x);
            ImGui::TextColored(vc, "%s", tr.c_str());
            ImGui::PopFont();
            ImGui::Dummy(ImVec2(0, compactH ? dp(1.0f) : dp(4.0f)));
        };

        diagRow("运行状态", st == BridgeState::Running ? "实时运行中" : (uiSnap_.probingDevices ? "后台检测中" : "等待重连"),
                st == BridgeState::Running ? ImVec4(0.20f, 0.86f, 0.58f, 1.0f) : ImVec4(0.98f, 0.75f, 0.22f, 1.0f));
        diagRow("虚拟输入", uiSnap_.preflight.preferredVirtualName + " (" + std::to_string(tel.captureChannels.load()) + "ch)",
                uiSnap_.preflight.virtualSinkPassesAudio ? ImVec4(0.92f, 0.95f, 1.0f, 1.0f) : ImVec4(1.0f, 0.45f, 0.45f, 1.0f));
        diagRow("回环检测", !uiSnap_.audioInitialized ? "检测中..." : (uiSnap_.preflight.virtualSinkPassesAudio ? "正常" : "无回环信号"),
                uiSnap_.preflight.virtualSinkPassesAudio ? ImVec4(0.20f, 0.86f, 0.58f, 1.0f) : ImVec4(1.0f, 0.45f, 0.45f, 1.0f));

        const bool exclNow = (tel.exclusiveActive.load(std::memory_order_relaxed) != 0);
        const auto outFmtNow = static_cast<BridgeOutputFormat>(tel.activeOutputFormat.load(std::memory_order_relaxed));
        const char* fmtTag = (outFmtNow == BridgeOutputFormat::Int32)       ? "32b"
                           : (outFmtNow == BridgeOutputFormat::Int24In32)   ? "24/32b"
                           : (outFmtNow == BridgeOutputFormat::Int24Packed) ? "24b"
                           : (outFmtNow == BridgeOutputFormat::Int16)       ? "16b"
                                                                            : "F32";
        const int activeSr = std::max(8000, tel.activeSampleRate.load(std::memory_order_relaxed));
        char srTag[32];
        if (activeSr % 1000 == 0) std::snprintf(srTag, sizeof(srTag), "%d kHz", activeSr / 1000);
        else std::snprintf(srTag, sizeof(srTag), "%.1f kHz", activeSr / 1000.0);
        diagRow("物理输出", uiSnap_.preflight.preferredPhysicalName + " (" + std::to_string(tel.renderChannels.load()) + "ch " +
                srTag + (exclNow ? (std::string(" 独占 ") + fmtTag + ")") : (tel.renderRawMode.load() ? " RAW)" : ")")),
                exclNow ? ImVec4(0.20f, 0.86f, 0.58f, 1.0f) : ImVec4(0.92f, 0.95f, 1.0f, 1.0f));

        char buf[96];
        const float bridgeOnlyMs = tel.totalBridgeLatencyMs.load(std::memory_order_relaxed);
        const float capLoopMs = tel.captureLoopbackMs.load(std::memory_order_relaxed);
        const int backoffF = tel.drift.autoBackoffFrames.load(std::memory_order_relaxed);
        if (bridgeOnlyMs > 0.1f) {
            std::snprintf(buf, sizeof(buf), "%.1f ms (桥 %.1f + 环 %.1f)",
                          telDisp_.dispLatMs, bridgeOnlyMs, capLoopMs);
        } else {
            std::snprintf(buf, sizeof(buf), "%.1f ms (算法 %d 帧)",
                          telDisp_.dispLatMs, engine_.currentAlgoLatencySamples());
        }
        diagRow("端到端延迟", buf, ImVec4(0.38f, 0.85f, 1.0f, 1.0f));
        if (backoffF > 0) {
            const float backoffMs = static_cast<float>(backoffF) * 1000.0f / static_cast<float>(activeSr);
            std::snprintf(buf, sizeof(buf), "+%d 帧 (+%.1f ms 自动防欠载)", backoffF, backoffMs);
            diagRow("缓冲保护", buf, ImVec4(0.98f, 0.78f, 0.30f, 1.0f));
        }

        std::snprintf(buf, sizeof(buf), "%.1f%% 单核", telDisp_.dispCpuPct);
        diagRow("DSP 占用", buf, ImVec4(0.88f, 0.92f, 0.98f, 1.0f));

        std::snprintf(buf, sizeof(buf), "%+.0f ppm (%llu/%llu)",
                      telDisp_.dispPpm,
                      static_cast<unsigned long long>(tel.drift.underruns.load()),
                      static_cast<unsigned long long>(tel.drift.overruns.load()));
        diagRow("时钟同步", buf, ImVec4(0.88f, 0.92f, 0.98f, 1.0f));

        std::snprintf(buf, sizeof(buf), "%.1f dB", engine_.meters().limiterGrDb.load(std::memory_order_relaxed));
        diagRow("防破音保护", buf, ImVec4(0.88f, 0.92f, 0.98f, 1.0f));

        std::snprintf(buf, sizeof(buf), "%.0f dBFS", telDisp_.dispOutDb);
        diagRow("实时输出", buf, ImVec4(0.88f, 0.92f, 0.98f, 1.0f));

        const float btnH = dp(compactH ? 32.0f : 36.0f);
        const float btnsY = std::max(ImGui::GetCursorPosY() + dp(compactH ? 6.0f : 12.0f),
                                     topPad + innerH - btnH);
        ImGui::SetCursorPos(ImVec2(baseX, btnsY));
        ImGui::PushFont(fonts_.regular, compactH ? typo::kBody : typo::kAction);
        const float btnHalfW = std::floor((innerW - dp(8.0f)) * 0.5f);
        if (DolbyOutlineButton("切换设备##diag_dev", ImVec2(btnHalfW, btnH), dpiScale_, true)) {
            openDeviceModal_ = true;
        }
        ImGui::SameLine(0, dp(8.0f));
        if (DolbyOutlineButton("声音面板##diag_cpl", ImVec2(innerW - btnHalfW - dp(8.0f), btnH), dpiScale_)) {
            ShellExecuteW(nullptr, L"open", L"control.exe", L"mmsys.cpl,,0", nullptr, SW_SHOWNORMAL);
        }
        ImGui::PopFont();
    }
    ImGui::EndChild();
    ImGui::PopStyleVar(4);
    ImGui::PopStyleColor(2);

    ImGui::EndChild();
}

}  // namespace spatial
