#include "app/gui_app.h"

#include <shellapi.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>

#include "app/ui_widgets.h"
#include "imgui.h"

namespace spatial {

using namespace ui;


// =============================================================================
// VIEW 2: 均衡器 (SUB-TABS: 自定义均衡 | 耳机优化 — PIXEL-SAFE AT 1020x670!)
// =============================================================================
void SpatialStageApp::renderPageEqualizer(float width, float height) {
    ImGui::BeginChild("##page_eq", ImVec2(width, height), ImGuiChildFlags_None,
                      ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    bool changed = false;

    const float padX = (width < dp(900.0f)) ? dp(28.0f) : dp(38.0f);
    const float contentW = width - padX * 2.0f;
    const float topY = dp(14.0f);
    const bool narrowTopBar = (contentW < dp(860.0f));

    // Top-left Dolby Segmented Sub-Tabs (reclaims +36 dp when narrow so Preamp never collides at 1020x670!)
    const float subTabW = narrowTopBar ? dp(212.0f) : dp(248.0f);
    const float subTabH = dp(36.0f);
    ImGui::SetCursorPos(ImVec2(padX, topY));
    const ImVec2 segScrP0 = ImGui::GetCursorScreenPos();
    const char* eqSubLbls[2] = { "自定义均衡", "耳机优化" };
    ImGui::PushFont(fonts_.regular, 18.0f);
    int nextSubTab = eqSubTab_;
    if (DolbySegmented("##eq_subtabs", eqSubLbls, 2, &nextSubTab, subTabW, subTabH, dpiScale_)) {
        commitPendingPreampEdit();
        eqSubTab_ = nextSubTab;
        if (eqSubTab_ == 1) autoEqStore_.ensureLoaded();
    }
    ImGui::PopFont();

    // Subtle live cyan indicator dot on the inactive sub-tab whenever its EQ is active!
    {
        ImDrawList* dl = ImGui::GetWindowDrawList();
        const float halfSeg = subTabW * 0.5f;
        const bool hpHasEffect = (config_.params.hpCalPeqCount > 0) || (std::abs(config_.params.hpCalUserPreampDb) > 0.01f);
        if (eqSubTab_ == 1 && config_.params.eqEnabled) {
            const ImVec2 dotC(segScrP0.x + halfSeg - dp(12.0f), segScrP0.y + dp(10.0f));
            dl->AddCircleFilled(dotC, dp(3.0f), kColCyan, 10);
        } else if (eqSubTab_ == 0 && config_.params.hpCalEqEnabled && hpHasEffect) {
            const ImVec2 dotC(segScrP0.x + subTabW - dp(12.0f), segScrP0.y + dp(10.0f));
            const bool hpPaused = (config_.params.outputTarget != OutputTarget::Headphones) ||
                                  (config_.params.hpCalOnlyWhenSpatialOn && !config_.params.spatialEnabled);
            dl->AddCircleFilled(dotC, dp(3.0f), hpPaused ? kColAmber : kColCyan, 10);
        }
    }

    const float subTabRightX = padX + subTabW;
    if (eqSubTab_ == 1) {
        renderEqualizerHeadphoneSubPage(width, height, padX, contentW, topY, subTabRightX, narrowTopBar);
        ImGui::EndChild();
        return;
    }

    // ---- SUB-TAB 0: 自定义均衡 (10-BAND GRAPHIC EQ + PERSONAL TONE + OPTION A PREAMP) ----
    ImGui::PushFont(fonts_.regular, 17.5f);
    const float bImpW = ImGui::CalcTextSize("导入 .txt").x + dp(narrowTopBar ? 18.0f : 22.0f);
    const float bSwW  = config_.params.useCustomPeq ? (ImGui::CalcTextSize("切回 10 段").x + dp(narrowTopBar ? 18.0f : 22.0f)) : 0.0f;
    const float bDefW = std::max(dp(narrowTopBar ? 58.0f : 74.0f), ImGui::CalcTextSize("默认").x + dp(narrowTopBar ? 22.0f : 28.0f));
    const float bGap  = dp(7.0f);
    const float bH    = dp(34.0f);
    const float rightBtnsW = bImpW + bGap + (bSwW > 0.0f ? (bSwW + bGap) : 0.0f) + bDefW;
    ImGui::PopFont();

    const float togX = subTabRightX + dp(narrowTopBar ? 10.0f : 16.0f);
    const char* togOnLbl  = narrowTopBar ? "开" : "已开启";
    const char* togOffLbl = narrowTopBar ? "关" : "已关闭";
    ImGui::SetCursorPos(ImVec2(togX, topY + dp(4.0f)));
    ImGui::PushFont(fonts_.regular, 18.5f);
    const float togW = CalcDolbyToggleWidth(togOnLbl, togOffLbl, dpiScale_);
    if (DolbyToggle("##eq_page_on", &config_.params.eqEnabled, togOnLbl, togOffLbl, dpiScale_)) {
        changed = true;
    }
    ImGui::PopFont();

    // Option A Preamp (Custom EQ independent user Preamp, -12.0 ~ +12.0 dB, IME-safe direct typing!)
    {
        ImGui::PushFont(fonts_.regular, 17.0f);
        const float preW = CalcDolbyPreampBoxWidth(dpiScale_);
        const float availLeft = togX + togW + dp(12.0f);
        const float availRight = padX + contentW - rightBtnsW - dp(12.0f);
        const float preX = std::clamp((availLeft + availRight - preW) * 0.5f,
                                      availLeft, std::max(availLeft, availRight - preW));
        ImGui::SetCursorPos(ImVec2(preX, topY + dp(2.0f)));
        bool preActive = false;
        if (DolbyPreampBox("##eq_preamp", &config_.params.eqUserPreampDb, -12.0f, 12.0f,
                           eqPreampBuf_, sizeof(eqPreampBuf_), preampEpoch_, fonts_.mono, dpiScale_, &preActive)) {
            pushParamsAndSave(true);
        }
        if (preActive) activePreampTab_ = 0;
        else if (activePreampTab_ == 0) activePreampTab_ = -1;
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
            DolbyTooltip("自定义均衡前置增益（-12.0 ~ +12.0 dB，独立于耳机优化）\n"
                         "点击直接输入数值，回车生效，滚轮 ±0.5 dB，双击 Preamp 归零", dpiScale_);
        }
        ImGui::PopFont();
    }

    ImGui::PushFont(fonts_.regular, 17.5f);
    ImGui::SetCursorPos(ImVec2(padX + contentW - rightBtnsW, topY + dp(1.0f)));
    if (DolbyOutlineButton("导入 .txt##eq_imp", ImVec2(bImpW, bH), dpiScale_)) {
        openPeqFileDialog();
    }
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
        DolbyTooltip("导入个人听感 PEQ 配置（Equalizer APO 格式）；\n耳机型号校准请切换到「耳机优化」页", dpiScale_);
    }
    ImGui::SameLine(0, bGap);
    if (config_.params.useCustomPeq) {
        if (DolbyOutlineButton("切回 10 段", ImVec2(bSwW, bH), dpiScale_)) {
            config_.params.useCustomPeq = false;
            changed = true;
        }
        ImGui::SameLine(0, bGap);
    }
    bool eqAtDefault = (std::abs(config_.params.bassShelfDb) <= 0.05f) &&
                       (std::abs(config_.params.trebleShelfDb) <= 0.05f) &&
                       (std::abs(config_.params.eqStrength - 1.0f) <= 0.005f) &&
                       (std::abs(config_.params.eqUserPreampDb) <= 0.05f);
    if (!config_.params.useCustomPeq && eqAtDefault) {
        for (float g : config_.params.graphicGainsDb) {
            if (std::abs(g) > 0.05f) {
                eqAtDefault = false;
                break;
            }
        }
    }
    if (eqAtDefault) ImGui::BeginDisabled();
    if (DolbyOutlineButton("默认##eq_reset", ImVec2(bDefW, bH), dpiScale_, !eqAtDefault)) {
        if (!config_.params.useCustomPeq) {
            for (float& g : config_.params.graphicGainsDb) g = 0.0f;
        }
        config_.params.bassShelfDb = 0.0f;
        config_.params.trebleShelfDb = 0.0f;
        config_.params.eqStrength = 1.0f;
        config_.params.eqUserPreampDb = 0.0f;
        FormatPreampText(0.0f, eqPreampBuf_, sizeof(eqPreampBuf_));
        ++preampEpoch_;
        if (activePreampTab_ == 0) activePreampTab_ = -1;
        pushParamsAndSave(true);
    }
    if (eqAtDefault) ImGui::EndDisabled();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled | ImGuiHoveredFlags_DelayShort)) {
        DolbyTooltip(eqAtDefault ? "当前自定义均衡参数已是默认设置"
                                 : (config_.params.useCustomPeq ? "恢复低音/高音、强度与 Preamp 为默认设置"
                                                                : "恢复 10 段均衡器、音调与 Preamp 为默认设置"),
                     dpiScale_);
    }
    ImGui::PopFont();

    const float plotY = topY + dp(44.0f);
    const float plotH = std::clamp(height * 0.17f, dp(76.0f), dp(104.0f));
    ImGui::SetCursorPos(ImVec2(padX, plotY));
    drawCombinedEqPlot(contentW, plotH);

    // Anchor bottom tone row neatly to page bottom & stretch 10 vertical sliders to use ALL remaining vertical space!
    ImGui::PushFont(fonts_.regular, 20.0f);
    const float toneLblH = ImGui::GetTextLineHeight();
    ImGui::PopFont();
    const float toneBlockH = toneLblH + dp(6.0f) + dp(28.0f);
    const float toneY = height - toneBlockH - dp(16.0f);
    const float sliderTopY = plotY + plotH + dp(28.0f);
    const float sliderH = std::max(dp(120.0f), toneY - sliderTopY - dp(38.0f));

    if (!config_.params.useCustomPeq) {
        ImGui::PushFont(fonts_.mono ? fonts_.mono : fonts_.regular, 16.5f);
        const float axisW = ImGui::CalcTextSize("-12 dB").x + dp(16.0f);
        const float colAreaW = contentW - axisW;
        const float colW = colAreaW / 10.0f;
        const ImVec2 baseScr = ImVec2(ImGui::GetWindowPos().x + padX, ImGui::GetWindowPos().y + sliderTopY);
        ImDrawList* dl = ImGui::GetWindowDrawList();

        const float padY = dp(14);
        const float trTop = baseScr.y + padY;
        const float trBot = baseScr.y + sliderH - padY;
        const float trH = trBot - trTop;
        const char* dbTicks[5] = { "12 dB", "6 dB", "0 dB", "-6 dB", "-12 dB" };
        for (int t = 0; t < 5; ++t) {
            const float y = trTop + (static_cast<float>(t) / 4.0f) * trH;
            const ImVec2 ts = ImGui::CalcTextSize(dbTicks[t]);
            dl->AddText(ImVec2(baseScr.x + axisW - ts.x - dp(10), y - ts.y * 0.5f), kColTextMuted, dbTicks[t]);
            if (t == 2) {
                dl->AddLine(ImVec2(baseScr.x + axisW, y), ImVec2(baseScr.x + contentW, y),
                            IM_COL32(255, 255, 255, 30), 1.0f);
            } else if (t == 1 || t == 3) {
                dl->AddLine(ImVec2(baseScr.x + axisW, y), ImVec2(baseScr.x + contentW, y),
                            IM_COL32(255, 255, 255, 13), 1.0f);
            }
        }
        ImGui::PopFont();

        const char* freqLbls[10] = { "32 Hz", "64 Hz", "125 Hz", "250 Hz", "500 Hz", "1 kHz", "2 kHz", "4 kHz", "8 kHz", "16 kHz" };
        for (int b = 0; b < 10; ++b) {
            const float colX = padX + axisW + b * colW;
            ImGui::SetCursorPos(ImVec2(colX, sliderTopY));
            ImGui::PushID(b + 200);
            if (DolbyVSlider("##eqv", ImVec2(colW, sliderH), &config_.params.graphicGainsDb[b],
                             -12.0f, 12.0f, 0.0f, dpiScale_)) {
                if (!config_.params.eqEnabled) config_.params.eqEnabled = true;
                changed = true;
            }
            const bool hovOrAct = ImGui::IsItemHovered() || ImGui::IsItemActive();
            if (ImGui::IsItemActive()) {
                DolbyTooltipFmt(dpiScale_, "%s  %+.1f dB", freqLbls[b], config_.params.graphicGainsDb[b]);
            }
            ImGui::PushFont(fonts_.mono ? fonts_.mono : fonts_.regular, 16.5f);
            if (hovOrAct || std::abs(config_.params.graphicGainsDb[b]) > 0.05f) {
                char gb[16];
                std::snprintf(gb, sizeof(gb), "%+.1f", config_.params.graphicGainsDb[b]);
                const ImVec2 gts = ImGui::CalcTextSize(gb);
                dl->AddText(ImVec2(baseScr.x + axisW + b * colW + (colW - gts.x) * 0.5f, baseScr.y - gts.y - dp(3)),
                            hovOrAct ? kColCyanBright : kColCyan, gb);
            }
            const ImVec2 flTs = ImGui::CalcTextSize(freqLbls[b]);
            dl->AddText(ImVec2(baseScr.x + axisW + b * colW + (colW - flTs.x) * 0.5f, baseScr.y + sliderH + dp(4)),
                        kColTextSecondary, freqLbls[b]);
            ImGui::PopFont();
            ImGui::PopID();
        }
    } else {
        ImGui::SetCursorPos(ImVec2(padX, sliderTopY + dp(20)));
        ImGui::Text("已载入自定义参数均衡器（PEQ）配置：%s",
                    AudioDeviceManager::wideToUtf8(std::filesystem::path(config_.customPeqPath).filename().wstring()).c_str());
        ImGui::SetCursorPosX(padX);
        ImGui::TextDisabled("已启用 %d 段自定义滤波器（可配合下方低音/高音与 EQ 强度微调）", config_.params.customPeqCount);
    }

    const float gap = dp(24);
    const float thirdW = (contentW - gap * 2.0f) / 3.0f;

    auto drawToneSlider = [&](int idx, const char* lbl, float* val, float vmin, float vmax, float vdef, const char* fmt) {
        const float x = padX + idx * (thirdW + gap);
        ImGui::SetCursorPos(ImVec2(x, toneY));
        ImGui::PushFont(fonts_.regular, 20.0f);
        ImGui::Text("%s", lbl);
        ImGui::PopFont();
        ImGui::SameLine();
        char vb[24];
        std::snprintf(vb, sizeof(vb), fmt, (vmax <= 1.01f ? (*val * 100.0f) : *val));
        ImGui::PushFont(fonts_.mono ? fonts_.mono : fonts_.regular, 18.5f);
        ImGui::SetCursorPosX(x + thirdW - ImGui::CalcTextSize(vb).x);
        ImGui::TextColored(ImVec4(0.15f, 0.85f, 0.96f, 1.0f), "%s", vb);
        ImGui::PopFont();
        ImGui::SetCursorPos(ImVec2(x, toneY + toneLblH + dp(6)));
        if (DolbyHSlider(lbl, thirdW, val, vmin, vmax, vdef, dpiScale_)) {
            if (!config_.params.eqEnabled) config_.params.eqEnabled = true;
            changed = true;
        }
    };
    drawToneSlider(0, "低音调节", &config_.params.bassShelfDb, -6.0f, 6.0f, 0.0f, "%+.1f dB");
    drawToneSlider(1, "高音调节", &config_.params.trebleShelfDb, -6.0f, 6.0f, 0.0f, "%+.1f dB");
    drawToneSlider(2, "EQ 强度",  &config_.params.eqStrength, 0.0f, 1.0f, 1.0f, "%.0f%%");

    if (changed) pushParamsAndSave(false);
    ImGui::EndChild();
}

// =============================================================================
// VIEW 3: 应用 (WRAPPED HERO CARD + DYNAMIC PILLS + LARGE TYPOGRAPHY)
// =============================================================================
void SpatialStageApp::renderPageAppsGlobal(float width, float height) {
    ImGui::BeginChild("##page_apps", ImVec2(width, height), ImGuiChildFlags_None);
    ImDrawList* dl = ImGui::GetWindowDrawList();

    const float padX = dp(40.0f);
    const float contentW = width - padX * 2.0f;
    const bool globalOn = uiSnap_.globalModeRunning;

    ImGui::PushFont(fonts_.regular, 19.5f);
    const float togW = CalcDolbyToggleWidth("已开启", "已关闭", dpiScale_);
    ImGui::PopFont();
    const float textLeftOff = dp(68.0f);
    const float textMaxW = std::max(dp(240.0f), contentW - textLeftOff - togW - dp(36.0f));
    const char* heroDesc = globalOn
        ? "浏览器、音乐播放器与 7.1 游戏全部自动生效；通话与专业音频软件自动直通保护，退出时自动还原系统默认设备。"
        : "开启后无需逐个勾选应用，全电脑影音与游戏即刻进入空间环绕声（通话与专业音频软件仍自动直通保护）。";

    ImGui::PushFont(fonts_.regular, 18.0f);
    const float descH = ImGui::CalcTextSize(heroDesc, nullptr, false, textMaxW).y;
    ImGui::PopFont();
    const float heroH = std::max(dp(106.0f), dp(66.0f) + descH + dp(18.0f));

    ImGui::SetCursorPos(ImVec2(padX, dp(18)));
    const ImVec2 hp0 = ImGui::GetCursorScreenPos();
    dl->AddRectFilled(hp0, ImVec2(hp0.x + contentW, hp0.y + heroH),
                      globalOn ? IM_COL32(16, 42, 58, 215) : kColGlassBgStrong, dp(12));
    dl->AddRect(hp0, ImVec2(hp0.x + contentW, hp0.y + heroH),
                globalOn ? IM_COL32(38, 216, 246, 170) : kColHairlineMid, dp(12), 0, 1.2f);

    DrawVectorIcon(dl, VectorIcon::GlobalGlobe, ImVec2(hp0.x + dp(36), hp0.y + heroH * 0.5f), dp(16),
                   globalOn ? kColCyanBright : kColTextSecondary, dpiScale_);

    ImGui::SetCursorPos(ImVec2(padX + textLeftOff, dp(30)));
    ImGui::PushFont(fonts_.bold ? fonts_.bold : fonts_.regular, 24.5f);
    ImGui::Text("一键全局应用");
    ImGui::PopFont();
    ImGui::SameLine(0, dp(14));
    ImGui::PushFont(fonts_.regular, 17.0f);
    DrawStatusPill(dl, ImVec2(ImGui::GetCursorScreenPos().x, ImGui::GetCursorScreenPos().y + dp(3)),
                   globalOn ? "全局生效中 · 音量键同步调节" : "当前为单应用模式",
                   globalOn ? kColGreen : kColTextSecondary, dpiScale_);
    ImGui::PopFont();

    ImGui::SetCursorPos(ImVec2(padX + textLeftOff, dp(68)));
    ImGui::PushFont(fonts_.regular, 18.0f);
    ImGui::PushTextWrapPos(padX + textLeftOff + textMaxW);
    ImGui::TextColored(ImVec4(0.76f, 0.82f, 0.91f, 1.0f), "%s", heroDesc);
    ImGui::PopTextWrapPos();
    ImGui::PopFont();

    ImGui::SetCursorPos(ImVec2(padX + contentW - togW - dp(18), dp(18) + (heroH - dp(28.0f)) * 0.5f));
    bool gm = globalOn;
    ImGui::PushFont(fonts_.regular, 19.5f);
    if (DolbyToggle("##card_global_tog", &gm, "已开启", "已关闭", dpiScale_)) {
        requestGlobalSpatialMode(gm, true);
    }
    ImGui::PopFont();

    // 2. Sub-tabs + Right-Aligned Dynamic Action Buttons
    const float subY = dp(18) + heroH + dp(16);
    ImGui::SetCursorPos(ImVec2(padX, subY));
    const char* subLbls[2] = { "正在播放的应用", "游戏 7.1 自动预设" };
    ImGui::PushFont(fonts_.regular, 19.0f);
    DolbySegmented("##apps_subtab", subLbls, 2, &appsSubTab_, dp(404), dp(40), dpiScale_);
    ImGui::PopFont();

    ImGui::PushFont(fonts_.regular, 18.0f);
    const float bRefW = ImGui::CalcTextSize("刷新列表").x + dp(24.0f);
    const float bAllW = ImGui::CalcTextSize("全部接入").x + dp(24.0f);
    const float bResW = ImGui::CalcTextSize("全部还原").x + dp(24.0f);
    const float bGap  = dp(8.0f);
    const float bH    = dp(36.0f);
    if (!globalOn && !uiSnap_.routerPolicyDegraded && appsSubTab_ == 0) {
        const float bx0 = padX + contentW - (bRefW + bAllW + bResW + bGap * 2.0f);
        ImGui::SetCursorPos(ImVec2(bx0, subY + dp(2)));
        if (DolbyOutlineButton("刷新列表", ImVec2(bRefW, bH), dpiScale_)) {
            postControlTask([this]() { workerRefreshSessions(); });
        }
        ImGui::SetCursorPos(ImVec2(bx0 + bRefW + bGap, subY + dp(2)));
        if (DolbyOutlineButton("全部接入", ImVec2(bAllW, bH), dpiScale_, true)) {
            auto appsCopy = uiSnap_.sessions;
            for (const auto& s : appsCopy) {
                if (!s.isVoiceExcluded) toggleInWList(config_.autoRouteApps, s.exeName, true);
            }
            configDirty_ = true;
            auto listCopy = config_.autoRouteApps;
            postControlTask([this, appsCopy, listCopy]() {
                wAutoRouteApps_ = listCopy;
                for (const auto& s : appsCopy) {
                    if (!s.isVoiceExcluded && !wActiveVirtualId_.empty()) {
                        router_.routeProcessGroup(s.allPids, s.exeName, wActiveVirtualId_, false);
                    }
                }
                workerRefreshSessions();
            });
        }
        ImGui::SetCursorPos(ImVec2(bx0 + bRefW + bAllW + bGap * 2.0f, subY + dp(2)));
        if (DolbyOutlineButton("全部还原", ImVec2(bResW, bH), dpiScale_)) {
            config_.autoRouteApps.clear();
            configDirty_ = true;
            postControlTask([this]() {
                wAutoRouteApps_.clear();
                router_.unrouteAll(true);
                workerRefreshSessions();
            });
        }
    } else {
        ImGui::SetCursorPos(ImVec2(padX + contentW - bRefW, subY + dp(2)));
        if (DolbyOutlineButton("刷新列表", ImVec2(bRefW, bH), dpiScale_)) {
            postControlTask([this]() { workerRefreshSessions(); });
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
            ImGui::PushFont(fonts_.regular, 17.5f);
            ImGui::PushTextWrapPos(ImGui::GetContentRegionAvail().x - dp(12));
            ImGui::TextColored(ImVec4(0.98f, 0.78f, 0.30f, 1.0f), "%s",
                               uiSnap_.routerPolicyReason.empty()
                                   ? "当前系统暂不支持单应用路由，请使用上方「一键全局应用」。"
                                   : uiSnap_.routerPolicyReason.c_str());
            ImGui::PopTextWrapPos();
            ImGui::PopFont();
            ImGui::Dummy(ImVec2(0, dp(8)));
        }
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
                const float rowH = dp(54);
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

                ImGui::PushFont(fonts_.regular, 16.5f);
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
                ImGui::PushFont(fonts_.regular, 16.5f);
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
                        auto pidsCopy = s.allPids;
                        auto exeCopy = s.exeName;
                        auto listCopy = config_.autoRouteApps;
                        postControlTask([this, routed, pidsCopy, exeCopy, listCopy]() {
                            wAutoRouteApps_ = listCopy;
                            if (routed && !wActiveVirtualId_.empty()) {
                                router_.routeProcessGroup(pidsCopy, exeCopy, wActiveVirtualId_, false);
                            } else {
                                router_.unrouteProcessGroup(pidsCopy, exeCopy);
                            }
                            workerRefreshSessions();
                        });
                    }
                    ImGui::PopID();
                }
                ImGui::SetCursorPos(ImVec2(0, rowTopLocal + rowH));
                ImGui::Dummy(ImVec2(0, 0));
            }
        }
    } else {
        ImGui::PushTextWrapPos(ImGui::GetContentRegionAvail().x - dp(10));
        ImGui::PushFont(fonts_.regular, 18.0f);
        ImGui::TextDisabled("开启“一键全局应用”时，全部 7.1 游戏会自动进入多声道直通；单应用模式下也可在此预设需要自动接入的游戏：");
        ImGui::PopFont();
        ImGui::PopTextWrapPos();
        ImGui::Dummy(ImVec2(0, dp(10)));
        if (uiSnap_.installedGames.empty()) {
            ImGui::TextDisabled("暂未扫描到已安装的游戏记录。");
        } else {
            const float gmTogW = CalcDolbyToggleWidth("自动 7.1", "关闭", dpiScale_);
            for (size_t i = 0; i < uiSnap_.installedGames.size(); ++i) {
                auto& g = uiSnap_.installedGames[i];
                const float rowH = dp(50);
                const ImVec2 rp0 = ImGui::GetCursorScreenPos();
                const float rw = ImGui::GetContentRegionAvail().x;
                const float rowTopLocal = rp0.y - ImGui::GetWindowPos().y;
                if (ImGui::IsMouseHoveringRect(rp0, ImVec2(rp0.x + rw, rp0.y + rowH))) {
                    sdl->AddRectFilled(rp0, ImVec2(rp0.x + rw, rp0.y + rowH), IM_COL32(255, 255, 255, 8), dp(6));
                }
                sdl->AddLine(ImVec2(rp0.x, rp0.y + rowH - 1.0f), ImVec2(rp0.x + rw, rp0.y + rowH - 1.0f), kColHairline, 1.0f);
                const std::string gName = TruncateUtf8ToWidth(AudioDeviceManager::wideToUtf8(g.exeName),
                                                              std::max(dp(120.0f), rw - gmTogW - dp(24.0f)));
                ImGui::SetCursorPos(ImVec2(dp(10), rowTopLocal + (rowH - ImGui::GetTextLineHeight()) * 0.5f));
                ImGui::Text("%s", gName.c_str());

                ImGui::SetCursorPos(ImVec2(rw - gmTogW - dp(6), rowTopLocal + (rowH - dp(27.0f)) * 0.5f));
                ImGui::PushID(static_cast<int>(i + 8000));
                bool en = g.autoRoute71;
                if (DolbyToggle("##gm_tog", &en, "自动 7.1", "关闭", dpiScale_)) {
                    g.autoRoute71 = en;
                    toggleInWList(config_.gameProfiles71, g.exeName, en);
                    configDirty_ = true;
                    auto gpCopy = config_.gameProfiles71;
                    postControlTask([this, gpCopy]() {
                        wGameProfiles71_ = gpCopy;
                        for (auto& wg : wInstalledGames_) wg.autoRoute71 = containsW(wGameProfiles71_, wg.exeName);
                        publishSnapshotFromWorker();
                    });
                }
                ImGui::PopID();
                ImGui::SetCursorPos(ImVec2(0, rowTopLocal + rowH));
                ImGui::Dummy(ImVec2(0, 0));
            }
        }
    }
    ImGui::EndChild();
    ImGui::EndChild();
}

// =============================================================================
// VIEW 4: 高级调音 (SPLIT MODE vs 7.1 ENGINE + RESET TO DEFAULT + DIAGNOSTICS)
// =============================================================================
void SpatialStageApp::renderPageAdvanced(float width, float height) {
    ImGui::BeginChild("##page_adv", ImVec2(width, height), ImGuiChildFlags_None,
                      ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    bool changed = false;

    const float padX = dp(40.0f);
    const float contentW = width - padX * 2.0f;
    const bool isNative = (engine_.meters().activeNativeSurround.load(std::memory_order_relaxed) != 0);
    const bool isHt = (config_.params.outputTarget != OutputTarget::Headphones);
    const bool isGreen = uiIsGreenMode_ && !isHt;

    // Header Row: Title + Right-Aligned Dolby-style "默认" Button (disabled when at default!)
    const float topY = dp(16.0f);
    ImGui::SetCursorPos(ImVec2(padX, topY));
    ImGui::PushFont(fonts_.bold ? fonts_.bold : fonts_.regular, 32.0f);
    ImGui::Text("高级调音与音频诊断");
    ImGui::PopFont();

    SceneProfile liveScene{};
    ConfigStore::captureSceneProfile(liveScene, config_.params);
    const bool advAtDefault =
        ConfigStore::isSceneAtDefault(isGreen, activeSceneSlot(), liveScene) &&
#ifdef SPATIALSTAGE_INTERNAL_AB_BENCH
        (preferred71Engine_ == EngineMode::WideStage71OBR) &&
#endif
        (config_.params.inputOverride == InputOverride::Auto) &&
        (std::abs(config_.params.userTrimDb) <= 0.05f) &&
        (!isHt || !config_.params.lfeTrimMinus10Db);

    ImGui::PushFont(fonts_.regular, 18.0f);
    const float resetBtnW = std::max(dp(82.0f), ImGui::CalcTextSize("默认").x + dp(34.0f));
    ImGui::SetCursorPos(ImVec2(padX + contentW - resetBtnW, topY + dp(4.0f)));
    if (advAtDefault) ImGui::BeginDisabled();
    if (DolbyOutlineButton("默认##adv_reset", ImVec2(resetBtnW, dp(34.0f)), dpiScale_, !advAtDefault)) {
        // Mutate global overrides BEFORE resetCurrentSceneToDefault() so pushParamsAndSave(true) commits atomically!
        preferred71Engine_ = EngineMode::WideStage71OBR;
        config_.params.inputOverride = InputOverride::Auto;
        config_.params.userTrimDb = 0.0f;
        if (isHt) config_.params.lfeTrimMinus10Db = false;
        resetCurrentSceneToDefault();
    }
    if (advAtDefault) ImGui::EndDisabled();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled | ImGuiHoveredFlags_DelayShort)) {
        DolbyTooltip(advAtDefault ? "当前场景与高级调音参数已是默认设置"
                                  : "恢复当前场景与高级调音参数为默认设置",
                     dpiScale_);
    }
    ImGui::PopFont();

    const float colY = dp(68);
    const float availH = std::max(dp(280.0f), height - colY - dp(14.0f));
    const float colGap = dp(24.0f);
    const float leftW = std::floor((contentW - colGap) * 0.55f);
    const float rightX = padX + leftW + colGap;
    const float rightW = contentW - leftW - colGap;

    // Left Scrollable Tuning Column
    ImGui::SetCursorPos(ImVec2(padX, colY));
    ImGui::BeginChild("##adv_left_scroll", ImVec2(leftW, availH), ImGuiChildFlags_None);
    const float lw = ImGui::GetContentRegionAvail().x - dp(8.0f);

    // 1) Independent Row 1: 虚拟声场模式 (全景声 | 虚拟 7.1 | 虚拟 2.0 音箱) — Synced with main page!
    const bool modeLocked = isNative || isHt;
    ImGui::PushFont(fonts_.regular, 19.5f);
    ImGui::TextColored(ImVec4(0.84f, 0.89f, 0.96f, 1.0f), "虚拟声场模式");
    if (isNative) {
        ImGui::SameLine();
        ImGui::PushFont(fonts_.regular, 16.5f);
        const char* nt = "原生多声道直通中";
        ImGui::SetCursorPosX(lw - ImGui::CalcTextSize(nt).x);
        ImGui::TextColored(ImVec4(0.20f, 0.86f, 0.58f, 1.0f), "%s", nt);
        ImGui::PopFont();
    }
    ImGui::PopFont();
    if (modeLocked) ImGui::BeginDisabled();
    ImGui::PushFont(fonts_.regular, 18.0f);
    const char* advModeLbls[3] = { "全景声", "虚拟 7.1", "虚拟 2.0 音箱" };
    int advModeIdx = 0;
    if (config_.params.engineMode == EngineMode::WideStage71OBR || config_.params.engineMode == EngineMode::EaryRef) {
        advModeIdx = 1;
    } else if (config_.params.engineMode == EngineMode::VirtualStereo20) {
        advModeIdx = 2;
    }
    if (DolbySegmented("##adv_mode", advModeLbls, 3, &advModeIdx, lw, dp(38), dpiScale_)) {
        if (advModeIdx == 0)      config_.params.engineMode = EngineMode::WideStage3OA;
        else if (advModeIdx == 1) config_.params.engineMode = preferred71Engine_;
        else                      config_.params.engineMode = EngineMode::VirtualStereo20;
        changed = true;
    }
    ImGui::PopFont();
    if (modeLocked) ImGui::EndDisabled();

    ImGui::Dummy(ImVec2(0, dp(10)));

#ifdef SPATIALSTAGE_INTERNAL_AB_BENCH
    // 2) Independent Row 2: 7.1 环绕算法 (SpatialStage vs Eary's Spatial Expander) — Optional A/B benchmark build only
    const bool in71Mode = !modeLocked && (advModeIdx == 1);
    ImGui::PushFont(fonts_.regular, 19.5f);
    ImGui::TextColored(ImVec4(0.84f, 0.89f, 0.96f, 1.0f), "7.1 环绕算法");
    ImGui::SameLine();
    ImGui::PushFont(fonts_.regular, 16.5f);
    const char* algNote = in71Mode ? "当前生效中" : "切至「虚拟 7.1」时生效";
    ImGui::SetCursorPosX(lw - ImGui::CalcTextSize(algNote).x);
    if (in71Mode) ImGui::TextColored(ImVec4(0.15f, 0.85f, 0.96f, 1.0f), "%s", algNote);
    else          ImGui::TextDisabled("%s", algNote);
    ImGui::PopFont();
    ImGui::PopFont();

    ImGui::PushFont(fonts_.regular, 18.0f);
    const char* algLbls[2] = { "SpatialStage", "Eary's Spatial Expander" };
    int algIdx = (preferred71Engine_ == EngineMode::EaryRef) ? 1 : 0;
    if (DolbySegmented("##adv_71_alg", algLbls, 2, &algIdx, lw, dp(38), dpiScale_)) {
        preferred71Engine_ = (algIdx == 1) ? EngineMode::EaryRef : EngineMode::WideStage71OBR;
        if (in71Mode) {
            config_.params.engineMode = preferred71Engine_;
            changed = true;
        }
    }
    ImGui::PopFont();

    ImGui::Dummy(ImVec2(0, dp(10)));
#endif

    // 3) Virtual Listening Room (音乐室 | 无反射监听 | 混响大厅) — Synced with main page & active in Native 7.1!
    const bool roomLocked = isHt;
    if (roomLocked) ImGui::BeginDisabled();
    ImGui::PushFont(fonts_.regular, 19.5f);
    ImGui::TextColored(ImVec4(0.84f, 0.89f, 0.96f, 1.0f), "虚拟听音室");
    ImGui::PopFont();
    ImGui::PushFont(fonts_.regular, 18.0f);
    const char* advRoomLbls[3] = { "音乐室", "无反射监听", "混响大厅" };
    int advRoomIdx = static_cast<int>(config_.params.roomProfile);
    if (DolbySegmented("##adv_room", advRoomLbls, 3, &advRoomIdx, lw, dp(38), dpiScale_)) {
        config_.params.roomProfile = static_cast<RoomProfile>(advRoomIdx);
        changed = true;
    }
    ImGui::PopFont();
    if (roomLocked) ImGui::EndDisabled();

    ImGui::Dummy(ImVec2(0, dp(10)));

    // 4) Latency & Resolution Mode
    const bool isEaryMode = !isNative && !isHt && (config_.params.engineMode == EngineMode::EaryRef);
    const bool isStereo20 = !isNative && !isHt && (config_.params.engineMode == EngineMode::VirtualStereo20);
    const bool isWideMode = !isNative && (isHt || config_.params.engineMode == EngineMode::WideStage3OA ||
                                          config_.params.engineMode == EngineMode::WideStage71OBR);
    const bool latDisabled = isNative || isStereo20 || isEaryMode;
    if (latDisabled) ImGui::BeginDisabled();
    ImGui::PushFont(fonts_.regular, 19.5f);
    ImGui::TextColored(ImVec4(0.84f, 0.89f, 0.96f, 1.0f), "延迟与解析模式");
    ImGui::PopFont();
    ImGui::PushFont(fonts_.regular, 18.0f);
    const char* latLbls[3] = { "低延迟 9.3ms", "音乐平衡", "高解析 40ms" };
    int latIdx = static_cast<int>(config_.params.latencyMode);
    if (DolbySegmented("##adv_lat", latLbls, 3, &latIdx, lw, dp(38), dpiScale_)) {
        config_.params.latencyMode = static_cast<LatencyMode>(latIdx);
        changed = true;
    }
    ImGui::PopFont();
    if (latDisabled) ImGui::EndDisabled();

    ImGui::Dummy(ImVec2(0, dp(10)));

    // 5) Input Channel Mode (ALWAYS active so user can override Native 7.1 detection if desired)
    ImGui::PushFont(fonts_.regular, 19.5f);
    ImGui::TextColored(ImVec4(0.84f, 0.89f, 0.96f, 1.0f), "输入声道模式");
    ImGui::PopFont();
    ImGui::PushFont(fonts_.regular, 18.0f);
    const char* inItems[3] = { "自动识别", "强制立体声", "强制原生 7.1" };
    int inIdx = static_cast<int>(config_.params.inputOverride);
    if (DolbySegmented("##adv_in", inItems, 3, &inIdx, lw, dp(38), dpiScale_)) {
        config_.params.inputOverride = static_cast<InputOverride>(inIdx);
        changed = true;
    }
    ImGui::PopFont();

    ImGui::Dummy(ImVec2(0, dp(14)));
    ImGui::Separator();
    ImGui::Dummy(ImVec2(0, dp(10)));

    // 6) Detailed Acoustic Fine-Tuning Sliders (pruned of dead/inaudible knobs; honest mode disables)
    const SceneProfile defProf = ConfigStore::defaultSceneProfile(uiIsGreenMode_, activeSceneSlot());
    auto advSlider = [&](const char* lbl, const char* tip, float* val, float vmin, float vmax, float vdef, const char* fmt, bool pctScale, bool affectsPreset = true) {
        ImGui::PushFont(fonts_.regular, 19.0f);
        ImGui::Text("%s", lbl);
        ImGui::PopFont();
        if (tip && *tip && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled | ImGuiHoveredFlags_DelayShort)) {
            DolbyTooltip(tip, dpiScale_);
        }
        ImGui::SameLine();
        char vb[28];
        std::snprintf(vb, sizeof(vb), fmt, pctScale ? (*val * 100.0f) : *val);
        ImGui::PushFont(fonts_.mono ? fonts_.mono : fonts_.regular, 18.0f);
        ImGui::SetCursorPosX(lw - ImGui::CalcTextSize(vb).x);
        ImGui::TextColored(ImVec4(0.15f, 0.85f, 0.96f, 1.0f), "%s", vb);
        ImGui::PopFont();
        if (DolbyHSlider(lbl, lw, val, vmin, vmax, vdef, dpiScale_)) {
            (void)affectsPreset;
            changed = true;
        }
        if (tip && *tip && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled | ImGuiHoveredFlags_DelayShort)) {
            DolbyTooltip(tip, dpiScale_);
        }
        ImGui::Dummy(ImVec2(0, dp(5)));
    };

    if (isEaryMode) {
        ImGui::PushFont(fonts_.regular, 18.0f);
        ImGui::TextColored(ImVec4(0.38f, 0.85f, 1.0f, 1.0f), "Eary's Spatial Expander 参数（双击滑块恢复默认）");
        ImGui::PopFont();
        ImGui::Dummy(ImVec2(0, dp(6)));
        advSlider("Leak Center（中置泄漏）", "中置能量向左右前场铺开", &config_.params.earyLeakCenter, 0.0f, 1.5f, 0.00f, "%.2f", false);
        advSlider("Crosstalk（串扰平滑）", "相邻声道轻微串扰过渡", &config_.params.earyCrosstalk, 0.0f, 0.5f, 0.10f, "%.2f", false);
        advSlider("Rear Bias（后置偏置）", "侧向与后置环绕能量倾向", &config_.params.earyRearBias, 0.0f, 1.0f, 0.50f, "%.2f", false);
        advSlider("LFE 分频点", nullptr, &config_.params.earyLfeCutoffHz, 40.0f, 200.0f, 80.0f, "%.0f Hz", false);
        advSlider("LFE 增益", nullptr, &config_.params.earyLfeLevelDb, -12.1f, 12.0f, 0.0f, "%+.1f dB", false);
    } else {
        const bool vocActive = isWideMode || (isNative && !isHt);
        const bool diffAmbActive = !isNative && !isHt &&
                                   (config_.params.engineMode == EngineMode::WideStage3OA) &&
                                   (config_.params.roomProfile != RoomProfile::Direct);

        if (!isWideMode) ImGui::BeginDisabled();
        advSlider("Leak Center（中置泄漏）",
                  isWideMode ? "将正中人声向左右前场柔和铺开（等响保持，双击恢复默认）"
                             : "仅在全景声 / 虚拟 7.1 立体声上混模式下生效",
                  &config_.params.leakCenter, 0.0f, 1.5f, defProf.leakCenter, "%.2f", false);
        if (!isWideMode) ImGui::EndDisabled();

        if (!vocActive) ImGui::BeginDisabled();
        advSlider("人声直达清晰度",
                  vocActive ? "提升正中人声/台词清晰度与直达比例，不抬高底噪或重低音（双击恢复默认）"
                            : "仅在全景声 / 虚拟 7.1 / 原生 5.1/7.1 耳机模式下生效",
                  &config_.params.vocalDirectMix, 0.0f, 1.0f, defProf.vocalDirectMix, "%.0f%%", true);
        if (!vocActive) ImGui::EndDisabled();

        if (!diffAmbActive) ImGui::BeginDisabled();
        advSlider("房间混响融合度",
                  diffAmbActive ? "控制侧后方声场进入虚拟房间的混响比例（混响大厅下最明显，双击恢复默认）"
                                : "仅在耳机「全景声」+「音乐室 / 混响大厅」下生效",
                  &config_.params.diffuseAmbientSend, 0.0f, 1.0f, defProf.diffuseAmbientSend, "%.0f%%", true);
        if (!diffAmbActive) ImGui::EndDisabled();

        ImGui::Dummy(ImVec2(0, dp(4)));
        if (!isWideMode) ImGui::BeginDisabled();
        ImGui::PushFont(fonts_.regular, 18.5f);
        if (DolbyToggle("##bass_bp", &config_.params.bassBypassEnabled,
                        "低频纯净保护（80Hz 立体声直达）：已开", "低频纯净保护（80Hz 立体声直达）：已关", dpiScale_)) {
            changed = true;
        }
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled | ImGuiHoveredFlags_DelayShort)) {
            DolbyTooltip(isWideMode ? "80 Hz 以下低频绕过房间混响相位对齐直出，保持下潜干净有力"
                                    : "仅在全景声 / 虚拟 7.1 立体声上混模式下生效", dpiScale_);
        }
        ImGui::PopFont();
        if (!isWideMode) ImGui::EndDisabled();
    }

    if (!isHt) {
        ImGui::Dummy(ImVec2(0, dp(8)));
        const bool natLfeActive = isNative;
        if (!natLfeActive) ImGui::BeginDisabled();
        ImGui::PushFont(fonts_.regular, 18.5f);
        if (DolbyToggle("##adv_lfe_dry", &config_.params.nativeLfeDryBypass,
                        "原生 7.1 低音干声直出（去房间混响尾）：已开",
                        "原生 7.1 低音干声直出（去房间混响尾）：已关", dpiScale_)) {
            changed = true;
        }
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled | ImGuiHoveredFlags_DelayShort)) {
            DolbyTooltip(natLfeActive ? "原生 5.1/7.1 重低音轨绕过房间回声尾，干脆利落"
                                      : "接入原生 5.1/7.1 多声道音频时生效（当前为 2.0 立体声）", dpiScale_);
        }
        ImGui::PopFont();
        if (!natLfeActive) ImGui::EndDisabled();
    }

    ImGui::Dummy(ImVec2(0, dp(10)));
    advSlider("输出音量微调", "全局输出增益微调（双击恢复 0.0 dB）", &config_.params.userTrimDb, -12.0f, 6.0f, 0.0f, "%+.1f dB", false, false);

    if (isHt) {
        const bool lfeTrimActive = !isNative && config_.params.bassBypassEnabled;
        if (!lfeTrimActive) ImGui::BeginDisabled();
        ImGui::PushFont(fonts_.regular, 18.5f);
        if (DolbyToggle("##lfe_trim", &config_.params.lfeTrimMinus10Db,
                        "HDMI 功放 LFE -10 dB 校准：已开", "HDMI 功放 LFE -10 dB 校准：已关", dpiScale_)) {
            changed = true;
        }
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled | ImGuiHoveredFlags_DelayShort)) {
            DolbyTooltip(lfeTrimActive ? "适配按 +10 dB 解码 LFE 声道的 AV 功放"
                                       : "仅在家庭影院 2.0 上混且开启低频分频保护时生效", dpiScale_);
        }
        ImGui::PopFont();
        if (!lfeTrimActive) ImGui::EndDisabled();
    }
    ImGui::Dummy(ImVec2(0, dp(14)));
    ImGui::EndChild();

    // Right Scroll-Safe Glass Diagnostics Card
    ImGui::SetCursorPos(ImVec2(rightX, colY));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(dp(20), dp(18)));
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(22.0f / 255.0f, 28.0f / 255.0f, 44.0f / 255.0f, 0.84f));
    ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(1.0f, 1.0f, 1.0f, 0.16f));
    ImGui::PushStyleVar(ImGuiStyleVar_ChildBorderSize, 1.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, dp(12.0f));
    ImGui::BeginChild("##adv_diag_card", ImVec2(rightW, availH), ImGuiChildFlags_Borders);

    const auto& tel = bridge_.telemetry();
    const auto st = static_cast<BridgeState>(tel.state.load(std::memory_order_relaxed));
    const float innerW = ImGui::GetContentRegionAvail().x;

    ImGui::PushFont(fonts_.bold ? fonts_.bold : fonts_.regular, 22.5f);
    ImGui::Text("音频状态与诊断");
    ImGui::PopFont();
    ImGui::Dummy(ImVec2(0, dp(10)));

    auto diagRow = [&](const char* k, const std::string& v, ImVec4 vc) {
        ImGui::PushFont(fonts_.regular, 18.0f);
        ImGui::TextDisabled("%s", k);
        const float keyW = ImGui::CalcTextSize(k).x;
        ImGui::PopFont();
        ImGui::SameLine();
        ImGui::PushFont(fonts_.mono ? fonts_.mono : fonts_.regular, 17.5f);
        const std::string tr = TruncateUtf8ToWidth(v, std::max(dp(90.0f), innerW - keyW - dp(16.0f)));
        ImGui::SetCursorPosX(dp(20) + innerW - ImGui::CalcTextSize(tr.c_str()).x);
        ImGui::TextColored(vc, "%s", tr.c_str());
        ImGui::PopFont();
        ImGui::Dummy(ImVec2(0, dp(4)));
    };

    diagRow("运行状态", st == BridgeState::Running ? "实时运行中" : (uiSnap_.probingDevices ? "后台检测中" : "等待重连"),
            st == BridgeState::Running ? ImVec4(0.20f, 0.86f, 0.58f, 1.0f) : ImVec4(0.98f, 0.75f, 0.22f, 1.0f));
    diagRow("虚拟输入", uiSnap_.preflight.preferredVirtualName + " (" + std::to_string(tel.captureChannels.load()) + "ch)",
            uiSnap_.preflight.virtualSinkPassesAudio ? ImVec4(0.92f, 0.95f, 1.0f, 1.0f) : ImVec4(1.0f, 0.45f, 0.45f, 1.0f));
    diagRow("回环检测", !uiSnap_.audioInitialized ? "检测中..." : (uiSnap_.preflight.virtualSinkPassesAudio ? "正常" : "无回环信号"),
            uiSnap_.preflight.virtualSinkPassesAudio ? ImVec4(0.20f, 0.86f, 0.58f, 1.0f) : ImVec4(1.0f, 0.45f, 0.45f, 1.0f));
    diagRow("物理输出", uiSnap_.preflight.preferredPhysicalName + " (" + std::to_string(tel.renderChannels.load()) + "ch" +
            (tel.renderRawMode.load() ? " RAW)" : ")"), ImVec4(0.92f, 0.95f, 1.0f, 1.0f));

    char buf[64];
    std::snprintf(buf, sizeof(buf), "%.1f ms (算法 %d 帧)",
                  telDisp_.dispLatMs, engine_.currentAlgoLatencySamples());
    diagRow("端到端延迟", buf, ImVec4(0.38f, 0.85f, 1.0f, 1.0f));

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

    ImGui::Dummy(ImVec2(0, dp(16)));
    ImGui::PushFont(fonts_.regular, 18.0f);
    const float btnHalfW = (innerW - dp(10.0f)) * 0.5f;
    if (DolbyOutlineButton("切换设备##diag_dev", ImVec2(btnHalfW, dp(38)), dpiScale_, true)) {
        openDeviceModal_ = true;
    }
    ImGui::SameLine(0, dp(10));
    if (DolbyOutlineButton("声音面板##diag_cpl", ImVec2(btnHalfW, dp(38)), dpiScale_)) {
        ShellExecuteW(nullptr, L"open", L"mmsys.cpl", nullptr, nullptr, SW_SHOWNORMAL);
    }
    ImGui::PopFont();

    ImGui::EndChild();
    ImGui::PopStyleVar(3);
    ImGui::PopStyleColor(2);

    if (changed) pushParamsAndSave(false);
    ImGui::EndChild();
}

// =============================================================================
// VIEW 5: 设置 (常规与快捷键 + 新手 3 步开声指南 + 版本信息与 GitHub 检查更新)
// =============================================================================
void SpatialStageApp::renderPageSettings(float width, float height) {
    ImGui::BeginChild("##page_settings", ImVec2(width, height), ImGuiChildFlags_None);
    bool changed = false;

    const float padX = dp(36.0f);
    const float contentW = width - padX * 2.0f;
    const float topY = dp(18.0f);

    ImGui::SetCursorPos(ImVec2(padX, topY));
    ImGui::PushFont(fonts_.bold ? fonts_.bold : fonts_.regular, 32.0f);
    ImGui::Text("设置");
    ImGui::PopFont();

    const float colY = dp(68.0f);
    const float availH = std::max(dp(340.0f), height - colY - dp(16.0f));
    const float colGap = dp(22.0f);
    const float leftW = std::floor((contentW - colGap) * 0.48f);
    const float rightX = padX + leftW + colGap;
    const float rightW = contentW - leftW - colGap;

    auto beginGlassCard = [&](const char* id, ImVec2 pos, ImVec2 sz) {
        ImGui::SetCursorPos(pos);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(dp(20), dp(18)));
        ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(20.0f / 255.0f, 26.0f / 255.0f, 42.0f / 255.0f, 0.84f));
        ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(1.0f, 1.0f, 1.0f, 0.15f));
        ImGui::PushStyleVar(ImGuiStyleVar_ChildBorderSize, 1.0f);
        ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, dp(12.0f));
        ImGui::BeginChild(id, sz, ImGuiChildFlags_Borders);
    };
    auto endGlassCard = []() {
        ImGui::EndChild();
        ImGui::PopStyleVar(3);
        ImGui::PopStyleColor(2);
    };

    // ---- LEFT CARD: 常规与快捷键设置 ----
    beginGlassCard("##set_left_card", ImVec2(padX, colY), ImVec2(leftW, availH));
    {
        const float lw = ImGui::GetContentRegionAvail().x;
        ImGui::PushFont(fonts_.bold ? fonts_.bold : fonts_.regular, 21.5f);
        ImGui::Text("常规与快捷键");
        ImGui::PopFont();
        ImGui::Dummy(ImVec2(0, dp(12)));

        ImGui::PushFont(fonts_.regular, 18.5f);
        const float togW = CalcDolbyToggleWidth("开", "关", dpiScale_);
        auto settingToggleRow = [&](const char* id, const char* title, const char* tip, bool* val) -> bool {
            const float rowY = ImGui::GetCursorPosY();
            const float maxLblW = std::max(dp(120.0f), lw - togW - dp(12.0f));
            const std::string disp = TruncateUtf8ToWidth(title, maxLblW);
            ImGui::SetCursorPosY(rowY + dp(2.0f));
            ImGui::TextColored(ImVec4(0.88f, 0.92f, 0.98f, 1.0f), "%s", disp.c_str());
            if (tip && *tip && ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
                DolbyTooltip(tip, dpiScale_);
            }
            ImGui::SameLine();
            ImGui::SetCursorPos(ImVec2(dp(20) + lw - togW, rowY));
            const bool hit = DolbyToggle(id, val, "开", "关", dpiScale_);
            ImGui::Dummy(ImVec2(0, dp(10)));
            return hit;
        };

        if (settingToggleRow("##set_osd", "切换时显示桌面提示弹窗 (OSD)",
                             "按快捷键或切预设时在屏幕上弹出轻量半透明提示", &config_.osdEnabled)) {
            const bool en = config_.osdEnabled;
            postControlTask([this, en]() { wOsdEnabled_ = en; });
            changed = true;
        }
        if (settingToggleRow("##set_tray", "关闭窗口时最小化到托盘",
                             "关闭主窗口后继续在系统托盘后台运行空间音效", &config_.closeToTray)) {
            changed = true;
        }
        if (settingToggleRow("##set_boot", "开机自动启动并静默进托盘",
                             "开机后自动在后台启动，不弹出主窗口", &config_.launchAtLogin)) {
            ConfigStore::setLaunchAtLogin(config_.launchAtLogin);
            changed = true;
        }
        ImGui::PopFont();

        ImGui::Dummy(ImVec2(0, dp(4)));
        ImGui::Separator();
        ImGui::Dummy(ImVec2(0, dp(10)));

        ImGui::PushFont(fonts_.regular, 19.0f);
        ImGui::Text("环绕声虚拟开关快捷键");
        ImGui::SameLine();
        ImGui::PushFont(fonts_.mono ? fonts_.mono : fonts_.regular, 17.5f);
        const std::string hkNow = TrayAndHotkey::formatHotkeyLabel(config_.hotkeyModifiers, config_.hotkeyVk);
        ImGui::SetCursorPosX(dp(20) + lw - ImGui::CalcTextSize(hkNow.c_str()).x);
        ImGui::TextColored(hotkeyConflict_ ? ImVec4(1.0f, 0.45f, 0.45f, 1.0f) : ImVec4(0.15f, 0.85f, 0.96f, 1.0f),
                           "%s", hkNow.c_str());
        ImGui::PopFont();
        ImGui::PopFont();
        ImGui::Dummy(ImVec2(0, dp(8)));

        ImGui::PushFont(fonts_.regular, 17.5f);
        const float hkGap = dp(8.0f);
        const float hkBtnW = std::floor((lw - hkGap * 2.0f) / 3.0f);
        if (DolbyOutlineButton("Win+Alt+V", ImVec2(hkBtnW, dp(34)), dpiScale_,
                               config_.hotkeyVk == 'V' && (config_.hotkeyModifiers & MOD_WIN))) {
            config_.hotkeyModifiers = MOD_WIN | MOD_ALT;
            config_.hotkeyVk = 'V';
            if (!smokeTestMode_) hotkeyConflict_ = !trayHotkey_.registerHotkey(hwnd_, config_.hotkeyModifiers, config_.hotkeyVk);
            changed = true;
        }
        ImGui::SameLine(0, hkGap);
        if (DolbyOutlineButton("Win+Alt+S", ImVec2(hkBtnW, dp(34)), dpiScale_,
                               config_.hotkeyVk == 'S' && (config_.hotkeyModifiers & MOD_WIN))) {
            config_.hotkeyModifiers = MOD_WIN | MOD_ALT;
            config_.hotkeyVk = 'S';
            if (!smokeTestMode_) hotkeyConflict_ = !trayHotkey_.registerHotkey(hwnd_, config_.hotkeyModifiers, config_.hotkeyVk);
            changed = true;
        }
        ImGui::SameLine(0, hkGap);
        if (DolbyOutlineButton("Ctrl+Alt+V", ImVec2(hkBtnW, dp(34)), dpiScale_,
                               config_.hotkeyVk == 'V' && (config_.hotkeyModifiers & MOD_CONTROL))) {
            config_.hotkeyModifiers = MOD_CONTROL | MOD_ALT;
            config_.hotkeyVk = 'V';
            if (!smokeTestMode_) hotkeyConflict_ = !trayHotkey_.registerHotkey(hwnd_, config_.hotkeyModifiers, config_.hotkeyVk);
            changed = true;
        }

        ImGui::Dummy(ImVec2(0, dp(8)));
        if (DolbyOutlineButton("测试桌面提示弹窗##set_test_osd", ImVec2(lw, dp(34)), dpiScale_)) {
            osd_.showToast(L"空间环绕声已启用", L"音乐  |  135° 全景空间声场", true);
        }

        ImGui::Dummy(ImVec2(0, dp(10)));
        ImGui::Separator();
        ImGui::Dummy(ImVec2(0, dp(10)));

        if (DolbyOutlineButton("完全退出并还原所有音频路由##set_exit", ImVec2(lw, dp(36)), dpiScale_)) {
            requestExit();
            PostMessageW(hwnd_, WM_CLOSE, 0, 0);
        }
        ImGui::PopFont();
    }
    endGlassCard();

    // ---- RIGHT TOP CARD: 新手上手指南（与主界面一致的极简 2 步 + 采样率备注） ----
    const float cardGapV = dp(14.0f);
    const float guideH = std::max(dp(250.0f), std::floor((availH - cardGapV) * 0.59f));
    const float aboutH = std::max(dp(150.0f), availH - cardGapV - guideH);

    beginGlassCard("##set_guide_card", ImVec2(rightX, colY), ImVec2(rightW, guideH));
    {
        const float leftPad = ImGui::GetCursorPosX();
        const float rw = ImGui::GetContentRegionAvail().x;
        ImDrawList* gdl = ImGui::GetWindowDrawList();
        ImGui::PushFont(fonts_.bold ? fonts_.bold : fonts_.regular, 21.5f);
        ImGui::Text("新手上手指南");
        const ImVec2 hdrMin = ImGui::GetItemRectMin();
        const ImVec2 hdrMax = ImGui::GetItemRectMax();
        const float afterHdrY = ImGui::GetCursorPosY();
        ImGui::PopFont();

        ImGui::PushFont(fonts_.regular, 16.0f);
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

        ImGui::SetCursorPos(ImVec2(leftPad, afterHdrY + dp(16.0f)));
        ImGui::PushFont(fonts_.regular, 19.0f);
        const float badgeD = dp(24.0f);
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
            ImGui::PushFont(fonts_.mono ? fonts_.mono : fonts_.regular, 15.0f);
            const ImVec2 nts = ImGui::CalcTextSize(num);
            gdl->AddText(ImVec2(c.x - nts.x * 0.5f, c.y - nts.y * 0.5f), kColCyanBright, num);
            ImGui::PopFont();

            ImGui::SetCursorPos(ImVec2(txtX, rowY));
            DrawWrappedTextUtf8(body, txtMaxW, ImVec4(0.86f, 0.91f, 0.98f, 1.0f), dp(3.0f));
            ImGui::Dummy(ImVec2(0, dp(11)));
        };

        drawGuideStep("1", "下载并安装免费 VB-Cable：前往官网安装（也可使用 Voicemeeter），装完无需常驻打开。");
        drawGuideStep("2", "安装后点击「刷新检测」即可开声；若玩原生 7.1 游戏，可在声音面板「配置」中选 7.1 环绕。");

        ImGui::SetCursorPosX(leftPad);
        ImGui::PushFont(fonts_.regular, 17.0f);
        ImGui::TextDisabled("注：推荐使用 48000 Hz 采样率。");
        ImGui::PopFont();

        ImGui::Dummy(ImVec2(0, dp(12)));
        ImGui::SetCursorPosX(leftPad);
        ImGui::PushFont(fonts_.regular, 18.0f);
        const float bGap = dp(10.0f);
        const float bHalf = std::floor((rw - bGap) * 0.5f);
        if (DolbyOutlineButton("下载免费 VB-Cable##set_vbc", ImVec2(bHalf, dp(36)), dpiScale_, !drvReady)) {
            ShellExecuteW(nullptr, L"open", L"https://vb-audio.com/Cable/", nullptr, nullptr, SW_SHOWNORMAL);
        }
        ImGui::SameLine(0, bGap);
        if (DolbyOutlineButton("打开系统声音面板##set_cpl", ImVec2(bHalf, dp(36)), dpiScale_)) {
            ShellExecuteW(nullptr, L"open", L"mmsys.cpl", nullptr, nullptr, SW_SHOWNORMAL);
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

        // Row 1: "SpatialStage" [v1.1.0] (left)  +  [检查更新] (right-aligned)
        ImGui::PushFont(fonts_.bold ? fonts_.bold : fonts_.regular, 21.5f);
        const float titleH = ImGui::GetTextLineHeight();
        ImGui::PopFont();
        const float chkBtnH = dp(32.0f);
        const float hdrRowH = std::max(titleH, chkBtnH);

        ImGui::SetCursorPos(ImVec2(leftPad, topPad + (hdrRowH - titleH) * 0.5f));
        ImGui::PushFont(fonts_.bold ? fonts_.bold : fonts_.regular, 21.5f);
        ImGui::Text("SpatialStage");
        const ImVec2 hdrMin = ImGui::GetItemRectMin();
        const ImVec2 hdrMax = ImGui::GetItemRectMax();
        ImGui::PopFont();

        ImGui::PushFont(fonts_.mono ? fonts_.mono : fonts_.regular, 16.0f);
        const float pillH = ImGui::GetTextLineHeight() + dp(7.0f);
        const float pillY = hdrMin.y + ((hdrMax.y - hdrMin.y) - pillH) * 0.5f;
        DrawStatusPill(adl, ImVec2(hdrMax.x + dp(12.0f), pillY), verStr.c_str(), kColCyan, dpiScale_);
        ImGui::PopFont();

        ImGui::PushFont(fonts_.regular, 17.5f);
        const char* chkLbl = isChecking ? "正在检查更新..." : "检查更新";
        const float chkW = ImGui::CalcTextSize(chkLbl).x + dp(26.0f);
        ImGui::SetCursorPos(ImVec2(leftPad + rw - chkW, topPad + (hdrRowH - chkBtnH) * 0.5f));
        if (isChecking) ImGui::BeginDisabled();
        if (DolbyOutlineButton(isChecking ? "正在检查更新...##upd_chk" : "检查更新##upd_chk",
                               ImVec2(chkW, chkBtnH), dpiScale_, !isChecking)) {
            if (!smokeTestMode_) updateChecker_.startCheck(verStr);
        }
        if (isChecking) ImGui::EndDisabled();

        // Row 2: Concise subtitle
        ImGui::SetCursorPos(ImVec2(leftPad, topPad + hdrRowH + dp(8.0f)));
        ImGui::TextDisabled("开源实时空间环绕声与双耳渲染引擎 · MIT 协议");

        // Row 3: Full-width update status feedback (with inline [前往下载] when UpdateAvailable)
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

        // Row 4: Bottom-anchored project links (zero jump & zero scrollbar before/after update check!)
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