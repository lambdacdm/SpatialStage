#include "app/gui_app.h"

#include <shellapi.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

#include "app/ui_typography.h"
#include "app/ui_widgets.h"
#include "imgui.h"

namespace spatial {

using namespace ui;

// =============================================================================
// LEFT SCENE SIDEBAR (ULTRA-CLEAN 4 ITEMS: 音乐 / 电影 / 游戏 / 自定义)
// =============================================================================
void SpatialStageApp::renderLeftPresetSidebar(float width, float height) {
    ImGui::BeginChild("##left_sidebar", ImVec2(width, height), ImGuiChildFlags_None,
                      ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 p0 = ImGui::GetWindowPos();
    dl->AddLine(ImVec2(p0.x + width - 1.0f, p0.y), ImVec2(p0.x + width - 1.0f, p0.y + height), kColHairline, 1.0f);

    ImGui::SetCursorPos(ImVec2(dp(16), dp(22)));
    ImGui::PushFont(fonts_.bold ? fonts_.bold : fonts_.regular, typo::kControlStrong);
    ImGui::TextColored(ImVec4(0.60f, 0.68f, 0.79f, 1.0f), "%s", uiIsGreenMode_ ? "多声道场景" : "声场预设");
    ImGui::PopFont();
    ImGui::Dummy(ImVec2(0, dp(10)));

    struct SbScene { SceneSlot slot; VectorIcon icon; const char* label; };
    const SbScene items[4] = {
        { SceneSlot::Music,  VectorIcon::MusicNote,   "音乐" },
        { SceneSlot::Movie,  VectorIcon::FilmClapper, "电影" },
        { SceneSlot::Game,   VectorIcon::Gamepad,     "游戏" },
        { SceneSlot::Custom, VectorIcon::Sliders,     "自定义" }
    };

    const bool missingVirtualSink = uiSnap_.audioInitialized && !uiSnap_.preflight.hasVirtualSink;
    const SceneSlot curSlot = activeSceneSlot();
    ImGui::PushFont(fonts_.bold ? fonts_.bold : fonts_.regular, typo::kNavPrimary);
    if (missingVirtualSink) ImGui::BeginDisabled();
    for (int i = 0; i < 4; ++i) {
        const auto& it = items[i];
        const bool sel = !missingVirtualSink && (curSlot == it.slot);
        ImGui::SetCursorPosX(dp(4));
        if (DolbySidebarItem(it.label, it.icon, it.label, sel, width - dp(14), dp(52), dpiScale_)) {
            selectScene(it.slot, /*isManual=*/true, false);
        }
        if (missingVirtualSink && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled | ImGuiHoveredFlags_DelayShort)) {
            DolbyTooltip("需先安装虚拟声卡（如 VB-Cable）后才能切换声场预设", dpiScale_);
        }
        ImGui::Dummy(ImVec2(0, dp(5)));
    }
    if (missingVirtualSink) ImGui::EndDisabled();
    ImGui::PopFont();

    ImGui::EndChild();
}

// =============================================================================
// COMPACT 1-ROW LIVE RUNNING APP STRIP INSIDE MUSIC / MOVIE / GAME CARDS
// =============================================================================
void SpatialStageApp::renderLiveSceneAppStrip(SceneSlot slot, bool isGreen, float width) {
    const bool globalOn = uiSnap_.globalModeRunning;

    // Collect sessions matching this scenario (prefer active & virtual-routed first)
    std::vector<const AudioSessionEntry*> matched;
    std::vector<std::string> isolatedVoiceNames;
    for (const auto& s : uiSnap_.sessions) {
        if (s.isVoiceExcluded) {
            if (s.isActive) {
                std::string vn = AudioDeviceManager::wideToUtf8(s.exeName);
                if (vn.size() > 4 && (vn.substr(vn.size() - 4) == ".exe" || vn.substr(vn.size() - 4) == ".EXE")) {
                    vn.resize(vn.size() - 4);
                }
                isolatedVoiceNames.push_back(vn);
            }
            continue;
        }
        bool match = false;
        if (slot == SceneSlot::Music) {
            match = (s.category == AppCategory::Music);
        } else if (slot == SceneSlot::Movie) {
            match = (s.category == AppCategory::Movie || (s.isBrowser && s.isActive));
        } else if (slot == SceneSlot::Game) {
            match = (s.category == AppCategory::Game || s.isKnownGame);
        }
        if (match) matched.push_back(&s);
    }

    std::sort(matched.begin(), matched.end(), [](const AudioSessionEntry* a, const AudioSessionEntry* b) {
        if (a->activeStreamOnVirtual != b->activeStreamOnVirtual) return a->activeStreamOnVirtual;
        if (a->isActive != b->isActive) return a->isActive;
        if (a->isRoutedToVirtual != b->isRoutedToVirtual) return a->isRoutedToVirtual;
        return a->exeName < b->exeName;
    });

    const float stripH = dp(36.0f);
    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    const ImVec2 p1(p0.x + width, p0.y + stripH);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(p0, p1, IM_COL32(10, 15, 25, 190), dp(8.0f));
    dl->AddRect(p0, p1, kColHairline, dp(8.0f), 0, 1.0f);

    const float cy = p0.y + stripH * 0.5f;
    const float localY0 = ImGui::GetCursorPosY();
    const float localX0 = ImGui::GetCursorPosX();

    ImGui::PushFont(fonts_.regular, typo::kBody);
    const char* prefix = (slot == SceneSlot::Music) ? "当前音乐"
                       : (slot == SceneSlot::Movie) ? "当前视频"
                                                    : "当前游戏";
    const ImVec2 pfxTs = ImGui::CalcTextSize(prefix);
    dl->AddText(ImVec2(p0.x + dp(11.0f), cy - pfxTs.y * 0.5f), kColTextMuted, prefix);
    float curX = p0.x + dp(11.0f) + pfxTs.x + dp(10.0f);
    dl->AddLine(ImVec2(curX - dp(5.0f), p0.y + dp(9.0f)),
                ImVec2(curX - dp(5.0f), p1.y - dp(9.0f)), kColHairlineMid, 1.0f);

    if (matched.empty()) {
        const char* emptyTxt = (slot == SceneSlot::Music) ? "未检测到运行中的音乐播放器"
                             : (slot == SceneSlot::Movie) ? "未检测到运行中的视频播放器"
                                                          : "未检测到运行中的游戏";
        std::string extra;
        if (slot == SceneSlot::Game && !isolatedVoiceNames.empty()) {
            extra = "  ·  语音已隔离 (" + isolatedVoiceNames[0] + ")";
        }
        const std::string full = std::string(emptyTxt) + extra;
        const float maxW = std::max(dp(80.0f), (p1.x - dp(10.0f)) - curX);
        const std::string tr = TruncateUtf8ToWidth(full, maxW);
        const ImVec2 ts = ImGui::CalcTextSize(tr.c_str());
        dl->AddText(ImVec2(curX, cy - ts.y * 0.5f), kColTextMuted, tr.c_str());
    } else {
        const AudioSessionEntry* top = matched[0];
        const bool routed = globalOn || top->isRoutedToVirtual || top->activeStreamOnVirtual;
        const ImU32 dotCol = top->isActive ? (routed ? kColGreen : kColAmber) : kColTextMuted;
        dl->AddCircleFilled(ImVec2(curX + dp(4.0f), cy), dp(3.8f), dotCol, 12);
        curX += dp(13.0f);

        // Right-side interactive control or compact status badge
        float rightReservedW = dp(10.0f);
        const bool canInlineToggle = !globalOn && !uiSnap_.routerPolicyDegraded;
        const char* voiceHint = (slot == SceneSlot::Game && !isolatedVoiceNames.empty()) ? "语音已隔离" : nullptr;
        float voiceW = 0.0f;
        if (voiceHint) {
            voiceW = ImGui::CalcTextSize(voiceHint).x + dp(18.0f);
            rightReservedW += voiceW + dp(6.0f);
        }

        const char* btnLbl = routed ? "已接入" : "接入";
        const float actBtnW = canInlineToggle ? (ImGui::CalcTextSize(btnLbl).x + dp(20.0f)) : 0.0f;
        const char* stateTag = isGreen ? "原生 7.1" : (globalOn ? "全局已接入" : (uiSnap_.routerPolicyDegraded ? "需全局应用" : ""));
        const float tagW = (!canInlineToggle && *stateTag) ? (ImGui::CalcTextSize(stateTag).x + dp(18.0f)) : 0.0f;
        rightReservedW += canInlineToggle ? (actBtnW + dp(6.0f)) : (tagW > 0.0f ? (tagW + dp(6.0f)) : 0.0f);

        std::string appName = AudioDeviceManager::wideToUtf8(top->exeName);
        if (appName.size() > 4) {
            const std::string tail = appName.substr(appName.size() - 4);
            if (tail == ".exe" || tail == ".EXE") appName.resize(appName.size() - 4);
        }
        if (matched.size() > 1) {
            appName += " +" + std::to_string(matched.size() - 1);
        }

        const float maxNameW = std::max(dp(60.0f), (p1.x - rightReservedW) - curX);
        const std::string dispName = TruncateUtf8ToWidth(appName, maxNameW);
        const ImVec2 nts = ImGui::CalcTextSize(dispName.c_str());
        dl->AddText(ImVec2(curX, cy - nts.y * 0.5f), kColTextPrimary, dispName.c_str());

        float rx = p1.x - dp(8.0f);
        if (canInlineToggle) {
            rx -= actBtnW;
            const float bxLocal = (rx - ImGui::GetWindowPos().x);
            const float byLocal = localY0 + (stripH - dp(26.0f)) * 0.5f;
            ImGui::SetCursorPos(ImVec2(bxLocal, byLocal));
            const bool wantRoute = !top->isRoutedToVirtual;
            if (DolbyOutlineButton(wantRoute ? "接入##strip_act" : "已接入##strip_act",
                                   ImVec2(actBtnW, dp(26.0f)), dpiScale_, top->isRoutedToVirtual)) {
                auto pidsCopy = top->allPids;
                auto exeCopy = top->exeName;
                toggleInWList(config_.autoRouteApps, exeCopy, wantRoute);
                configDirty_ = true;
                auto listCopy = config_.autoRouteApps;
                postControlTask([this, wantRoute, pidsCopy, exeCopy, listCopy]() {
                    wAutoRouteApps_ = listCopy;
                    if (wantRoute && !wActiveVirtualId_.empty()) {
                        router_.routeProcessGroup(pidsCopy, exeCopy, wActiveVirtualId_, false);
                    } else {
                        router_.unrouteProcessGroup(pidsCopy, exeCopy);
                    }
                    workerRefreshSessions();
                });
            }
            rx -= dp(6.0f);
        } else if (tagW > 0.0f) {
            rx -= tagW;
            const ImVec2 tts = ImGui::CalcTextSize(stateTag);
            const float ph = tts.y + dp(6.0f);
            const ImVec2 tp(rx, cy - ph * 0.5f);
            const ImU32 tc = (isGreen || globalOn) ? kColGreen : kColAmber;
            dl->AddRectFilled(tp, ImVec2(tp.x + tagW, tp.y + ph), (tc & 0x00FFFFFFu) | (34u << 24), ph * 0.5f);
            dl->AddText(ImVec2(tp.x + (tagW - tts.x) * 0.5f, tp.y + (ph - tts.y) * 0.5f), tc, stateTag);
            rx -= dp(6.0f);
        }

        if (voiceHint) {
            rx -= voiceW;
            const ImVec2 vts = ImGui::CalcTextSize(voiceHint);
            const float ph = vts.y + dp(6.0f);
            const ImVec2 vp(rx, cy - ph * 0.5f);
            dl->AddRectFilled(vp, ImVec2(vp.x + voiceW, vp.y + ph), (kColAmber & 0x00FFFFFFu) | (28u << 24), ph * 0.5f);
            dl->AddText(ImVec2(vp.x + (voiceW - vts.x) * 0.5f, vp.y + (ph - vts.y) * 0.5f), kColAmber, voiceHint);
        }
    }
    ImGui::PopFont();

    ImGui::SetCursorPos(ImVec2(localX0, localY0));
    ImGui::Dummy(ImVec2(width, stripH));
}

// =============================================================================
// VIEW 1: 空间声场 (CONTEXT-AWARE 4-SCENE BLUE/GREEN HERO INTERFACE)
// =============================================================================
void SpatialStageApp::renderPageSoundstage(float width, float height) {
    ImGui::BeginChild("##page_stage", ImVec2(width, height), ImGuiChildFlags_None,
                      ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    ImDrawList* dl = ImGui::GetWindowDrawList();

    const bool compact = (height < dp(565.0f));
    const bool narrow = (width < dp(900.0f));
    const float padX = narrow ? dp(28.0f) : dp(38.0f);
    const float contentW = width - padX * 2.0f;
    const bool enabled = config_.params.spatialEnabled;
    const bool isHt = (config_.params.outputTarget != OutputTarget::Headphones);
    const bool missingVirtualSink = uiSnap_.audioInitialized && !uiSnap_.preflight.hasVirtualSink;
    const bool isNative = (engine_.meters().activeNativeSurround.load(std::memory_order_relaxed) != 0);
    const bool isGreen = uiIsGreenMode_ && !isHt;
    const bool wsTakeover = config_.params.workshopEnabled && !(isNative && !isHt) && !missingVirtualSink;
    const bool isStereo20 = !isNative && !isHt && (config_.params.engineMode == EngineMode::VirtualStereo20);
    const bool isEaryMode = !isNative && !isHt && (config_.params.engineMode == EngineMode::EaryRef);
    const SceneSlot curSlot = activeSceneSlot();

    // 1. Page Header: Left [ Scene Title + Status Pill ] | Center [ Headphone Quick Pill ] | Right [ 默认 ]
    //    2-tier centered-then-clamped arbitration guarantees zero collision even at 1020x670 with long
    //    Workshop/Eary status pills, AND guarantees >= 48 dp separation from [默认]!
    const float topY = compact ? dp(12.0f) : dp(16.0f);
    const char* titleStr = missingVirtualSink ? "首次配置" : ConfigStore::sceneDisplayName(curSlot);
    ImGui::SetCursorPos(ImVec2(padX, topY));
    ImGui::PushFont(fonts_.bold ? fonts_.bold : fonts_.regular, compact ? typo::kPageTitleCompact : typo::kPageTitle);
    const float titleW = ImGui::CalcTextSize(titleStr).x;
    ImGui::Text("%s", titleStr);
    ImGui::PopFont();

    const std::string rawModeTag = missingVirtualSink ? std::string("未检测到虚拟声卡")
                        : (!enabled ? std::string("原声立体声直通")
                        : (wsTakeover ? ("创意工坊接管中 · " + activeWorkshopTitle())
                        : (isNative ? std::string("原生多声道直通")
                        : (isHt ? std::string("家庭影院多声道")
                        : (config_.params.engineMode == EngineMode::WideStage71OBR ? std::string("虚拟 7.1 环绕")
                        : (config_.params.engineMode == EngineMode::EaryRef        ? std::string("虚拟 7.1 · Eary's Spatial Expander")
                        : (config_.params.engineMode == EngineMode::VirtualStereo20 ? std::string("虚拟 2.0 音箱")
                                                                                    : std::string("全景空间声场"))))))));

    ImGui::PushFont(fonts_.regular, typo::kBody);
    const float natPillW = ImGui::CalcTextSize(rawModeTag.c_str()).x + dp(22.0f);
    ImGui::PopFont();

    float defW = 0.0f;
    bool hpVisible = false;
    std::string hpLabel;
    int hpState = 0;
    bool hpHasDetail = false;
    float hpClusterW = 0.0f;
    float dynMaxHpPillW = dp(440.0f);

    if (!missingVirtualSink) {
        SceneProfile liveScene{};
        ConfigStore::captureSceneProfile(liveScene, config_.params);
        const bool atDefault = ConfigStore::isSceneAtDefault(isGreen, curSlot, liveScene);
        ImGui::PushFont(fonts_.regular, typo::kAction);
        defW = std::max(dp(84.0f), ImGui::CalcTextSize("默认").x + dp(34.0f));
        const float defH = dp(36.0f);
        ImGui::SetCursorPos(ImVec2(padX + contentW - defW, topY + dp(4.0f)));
        if (atDefault) ImGui::BeginDisabled();
        if (DolbyOutlineButton("默认##scene_reset_btn", ImVec2(defW, defH), dpiScale_, !atDefault)) {
            resetCurrentSceneToDefault();
        }
        if (atDefault) ImGui::EndDisabled();
        ImGui::PopFont();
    }

    float maxPillTextW = std::max(dp(88.0f), contentW - titleW - defW - dp(56.0f));
    float hpClusterX = 0.0f;
    if (!missingVirtualSink) {
        // Fair width-arbitration: expand headphone pill dynamically up to dp(440.0f) when space permits,
        // while mathematically guaranteeing >= 16 dp left gap, no left-pill starvation, and >= 48 dp from [默认]!
        const float pillStartX  = titleW + dp(14.0f);
        const float minLeftGap  = dp(16.0f);
        const float minRightGap = dp(48.0f);
        const float hpRightMax  = contentW - defW - minRightGap;
        const float totalSpan   = std::max(dp(180.0f), hpRightMax - pillStartX - minLeftGap);
        const float natHpClusterW = calcSoundstageHeadphoneClusterWidth(dp(440.0f), hpVisible, hpLabel, hpState, hpHasDetail);
        if (hpVisible) {
            const float detailExtraW = hpHasDetail ? (dp(6.0f) + dp(34.0f)) : 0.0f;
            float allocLeft = natPillW;
            if (natPillW + natHpClusterW > totalSpan) {
                const float floorLeft = std::min(natPillW, dp(168.0f));
                const float floorHp   = std::min(natHpClusterW, dp(190.0f) + detailExtraW);
                if (floorLeft + floorHp <= totalSpan) {
                    const float surplus  = totalSpan - floorLeft - floorHp;
                    const float giveLeft = std::min(natPillW - floorLeft, surplus * 0.35f);
                    allocLeft = floorLeft + giveLeft;
                } else {
                    allocLeft = std::min(natPillW, totalSpan * 0.38f);
                }
                const float allocHp = std::min(natHpClusterW, std::max(dp(110.0f) + detailExtraW, totalSpan - allocLeft));
                allocLeft = std::min(natPillW, totalSpan - allocHp);
                dynMaxHpPillW = std::clamp(allocHp - detailExtraW, dp(110.0f), dp(440.0f));
            }
            hpClusterW = calcSoundstageHeadphoneClusterWidth(dynMaxHpPillW, hpVisible, hpLabel, hpState, hpHasDetail);
            const float minHpX = pillStartX + allocLeft + minLeftGap;
            const float maxHpX = std::max(minHpX, hpRightMax - hpClusterW);
            hpClusterX = std::clamp((contentW - hpClusterW) * 0.5f, minHpX, maxHpX);
            maxPillTextW = std::max(dp(80.0f), (hpClusterX - minLeftGap) - pillStartX - dp(22.0f));
        }
    }

    ImGui::PushFont(fonts_.regular, typo::kBody);
    const ImVec2 winP0 = ImGui::GetWindowPos();
    const ImVec2 pillPos(winP0.x + padX + titleW + dp(14.0f), winP0.y + topY + dp(6.0f));
    const std::string modeTag = TruncateUtf8ToWidth(rawModeTag, maxPillTextW);
    const ImU32 pillCol = missingVirtualSink ? kColAmber
                        : (!enabled ? kColTextSecondary : (wsTakeover ? kColViolet : (isNative ? kColGreen : kColCyan)));
    DrawStatusPill(dl, pillPos, modeTag.c_str(), pillCol, dpiScale_);
    ImGui::PopFont();

    if (!missingVirtualSink && hpVisible) {
        renderSoundstageHeadphoneQuickBar(padX + hpClusterX, topY + dp(4.0f), dynMaxHpPillW);
    }

    // 2. Two-Column Balanced Body: Left 2.5D Interactive Dome (45%) | Right Scene Controls (55%)
    const float bodyY = compact ? dp(60.0f) : dp(72.0f);
    const float colGap = narrow ? dp(30.0f) : dp(40.0f);
    const float leftW = std::clamp((contentW - colGap) * 0.45f, dp(300.0f), dp(455.0f));
    const float rightX = padX + leftW + colGap;
    const float rightW = std::max(dp(340.0f), contentW - leftW - colGap);
    const float bodyAvailH = std::max(dp(320.0f), height - bodyY - dp(14.0f));

    bool changed = false;

    // ---- LEFT HERO: 2.5D Acoustic Dome (ALWAYS present across all 4 scenes!) ----
    const float inputBlockH = dp(76.0f);
    const float domeH = std::clamp(bodyAvailH - inputBlockH - dp(10.0f), dp(220.0f), dp(392.0f));
    const float leftTopOffset = std::max(0.0f, (bodyAvailH - (domeH + inputBlockH + dp(10.0f))) * 0.42f);
    ImGui::SetCursorPos(ImVec2(padX, bodyY + leftTopOffset));
    if (drawSpatialRadar(leftW, domeH)) {
        changed = true;
    }

    // Bottom status / editable numeric capsules under dome
    hoverReadoutWidth_ = false;
    hoverReadoutAmb_ = false;
    const float readoutY = bodyY + leftTopOffset + domeH + dp(6.0f);
    auto drawCenterPill = [&](const char* txt, ImU32 bg, ImU32 bd, ImU32 fg) {
        ImGui::PushFont(fonts_.regular, typo::kBody);
        const ImVec2 ts = ImGui::CalcTextSize(txt);
        const float ph = dp(38.0f);
        const float pw = std::min(leftW, ts.x + dp(28.0f));
        ImGui::SetCursorPos(ImVec2(padX + (leftW - pw) * 0.5f, readoutY + dp(8.0f)));
        const ImVec2 cp0 = ImGui::GetCursorScreenPos();
        dl->AddRectFilled(cp0, ImVec2(cp0.x + pw, cp0.y + ph), bg, ph * 0.5f);
        dl->AddRect(cp0, ImVec2(cp0.x + pw, cp0.y + ph), bd, ph * 0.5f);
        dl->AddText(ImVec2(cp0.x + (pw - ts.x) * 0.5f, cp0.y + (ph - ts.y) * 0.5f), fg, txt);
        ImGui::PopFont();
    };

    if (missingVirtualSink) {
        drawCenterPill("安装虚拟声卡后点亮空间声场",
                       IM_COL32(62, 46, 18, 185), IM_COL32(251, 191, 36, 155), kColAmber);
    } else if (!enabled) {
        const std::string offTxt = "原声立体声直通  ·  按 " +
            TrayAndHotkey::formatHotkeyLabel(config_.hotkeyModifiers, config_.hotkeyVk) + " 开启环绕";
        drawCenterPill(offTxt.c_str(), kColGlassBg, kColHairline, kColTextSecondary);
    } else if (wsTakeover) {
        // Clear, one-click return to standard surround when Workshop is currently taking over
        ImGui::PushFont(fonts_.regular, typo::kBody);
        const std::string btnLbl = "创意工坊生效中 · 切回标准声场##ws_exit_pill";
        const float bw = std::min(leftW, ImGui::CalcTextSize("创意工坊生效中 · 切回标准声场").x + dp(34.0f));
        ImGui::SetCursorPos(ImVec2(padX + (leftW - bw) * 0.5f, readoutY + dp(6.0f)));
        if (DolbyOutlineButton(btnLbl.c_str(), ImVec2(bw, dp(36.0f)), dpiScale_, true)) {
            config_.params.workshopEnabled = false;
            pushParamsAndSave(true);
        }
        ImGui::PopFont();
        ImGui::PushFont(fonts_.regular, typo::kCaption);
        const std::string subHint = "当前预设：" + activeWorkshopTitle() + "（可在「创意工坊」中调节）";
        const std::string truncSub = TruncateUtf8ToWidth(subHint, leftW);
        const ImVec2 hts = ImGui::CalcTextSize(truncSub.c_str());
        ImGui::SetCursorPos(ImVec2(padX + (leftW - hts.x) * 0.5f, readoutY + dp(48.0f)));
        ImGui::TextColored(ImVec4(0.68f, 0.58f, 0.96f, 0.95f), "%s", truncSub.c_str());
        ImGui::PopFont();
    } else if (isNative) {
        drawCenterPill("检测到原生多声道 · 已跳过上混零延迟直通",
                       IM_COL32(20, 56, 44, 185), IM_COL32(52, 211, 153, 160), kColGreen);
    } else if (isStereo20) {
        drawCenterPill("声场宽度  ±30°（模拟前方双音箱）", kColGlassBg, kColHairlineMid, kColTextSecondary);
    } else if (curSlot == SceneSlot::Movie) {
        drawCenterPill("低延迟影院定位 · 90° 宽银幕声场", kColGlassBg, kColHairlineMid, kColCyanBright);
    } else if (curSlot == SceneSlot::Game) {
        drawCenterPill("2.0 游戏模式 · 90° 低延迟精准定位", kColGlassBg, kColHairlineMid, kColCyanBright);
    } else {
        // Music & Custom Blue: interactive editable Width + Ambience capsules (epoch-guarded!)
        const SceneProfile defProf = ConfigStore::defaultSceneProfile(false, curSlot);
        const bool canAmb = !isEaryMode;
        ImGui::PushID(capsuleEpoch_);
        ImGui::PushFont(fonts_.mono ? fonts_.mono : fonts_.regular, typo::kAction);
        const float padIn = dp(13.0f) * 2.0f + dp(62.0f) + dp(9.0f) + dp(5.0f);
        const float estW1 = ImGui::CalcTextSize("声场宽度").x + ImGui::CalcTextSize("°").x + padIn;
        const float estW2 = canAmb ? (ImGui::CalcTextSize("空间氛围").x + ImGui::CalcTextSize("%").x + padIn) : 0.0f;
        const float gapC  = canAmb ? dp(10.0f) : 0.0f;
        const float totW  = estW1 + gapC + estW2;
        const float startX = padX + std::max(0.0f, (leftW - totW) * 0.5f);

        float actualW1 = estW1;
        ImGui::SetCursorPos(ImVec2(startX, readoutY));
        if (DolbyNumberCapsule("##in_width", "声场宽度", "°",
                               &config_.params.stretchMaxDeg, 30.0f, 135.0f, defProf.stretchMaxDeg, 5.0f,
                               widthInputBuf_, sizeof(widthInputBuf_), kColCyan, dpiScale_,
                               &hoverReadoutWidth_, &actualW1)) {
            changed = true;
        }

        if (canAmb) {
            float ambPct = std::round(config_.params.ambienceAmount * 100.0f);
            ImGui::SetCursorPos(ImVec2(startX + actualW1 + gapC, readoutY));
            if (DolbyNumberCapsule("##in_amb", "空间氛围", "%",
                                   &ambPct, 0.0f, 150.0f, std::round(defProf.ambienceAmount * 100.0f), 5.0f,
                                   ambInputBuf_, sizeof(ambInputBuf_), kColViolet, dpiScale_,
                                   &hoverReadoutAmb_)) {
                config_.params.ambienceAmount = std::clamp(ambPct * 0.01f, 0.0f, 1.5f);
                changed = true;
            }
        }
        ImGui::PopFont();
        ImGui::PopID();

        ImGui::PushFont(fonts_.regular, typo::kBody);
        const char* hintTxt = canAmb ? "可拖动圆周蓝弧 / 外侧虚环，或点击数值直接输入"
                                     : "可拖动圆周蓝弧，或点击数值直接输入";
        const ImVec2 hts = ImGui::CalcTextSize(hintTxt);
        ImGui::SetCursorPos(ImVec2(padX + (leftW - hts.x) * 0.5f, readoutY + dp(46.0f)));
        ImGui::TextColored(ImVec4(0.56f, 0.64f, 0.76f, 0.92f), "%s", hintTxt);
        ImGui::PopFont();
    }

    // ---- RIGHT COLUMN: Stable top-anchored layout (fallback scroll only if tiny height + banners) ----
    // Oversize the child clip rect slightly (padX=2dp, padTop=6dp) so 1.55px strokes & glow on
    // top toggles (环绕声虚拟 / 全局应用), glass card border, and bottom toggles NEVER clip!
    const float colPadX = dp(2.0f);
    const float colPadTop = dp(6.0f);
    const float rightStartY = bodyY + (compact ? dp(2.0f) : dp(8.0f));
    const float rightAvailH = std::max(dp(260.0f), height - rightStartY - dp(10.0f));
    ImGui::SetCursorPos(ImVec2(rightX - colPadX, rightStartY - colPadTop));
    ImGui::BeginChild("##stage_right_col", ImVec2(rightW + colPadX * 2.0f, rightAvailH + colPadTop), ImGuiChildFlags_None);
    if (compact) ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(dp(8.0f), dp(4.0f)));
    ImDrawList* rdl = ImGui::GetWindowDrawList();
    const float rw = std::max(dp(200.0f), ImGui::GetContentRegionAvail().x - colPadX * 2.0f);

    // ---- MISSING VIRTUAL SINK: REPLACE RIGHT CONTROL PANEL WITH SPACIOUS 3-STEP ONBOARDING CARD ----
    if (missingVirtualSink) {
        const float cardX = colPadX;
        const float cardY = colPadTop;
        const float cardPadX = dp(22.0f);
        const float cardPadY = dp(20.0f);
        const float innerW = rw - cardPadX * 2.0f;
        const ImVec2 cardScrP0(ImGui::GetWindowPos().x + cardX, ImGui::GetWindowPos().y + cardY);

        rdl->ChannelsSplit(2);
        rdl->ChannelsSetCurrent(1);

        ImGui::SetCursorPos(ImVec2(cardX + cardPadX, cardY + cardPadY));
        ImGui::PushFont(fonts_.bold ? fonts_.bold : fonts_.regular, typo::kCardTitle);
        ImGui::TextColored(ImVec4(0.95f, 0.97f, 1.0f, 1.0f), "安装免费虚拟声卡，开启空间音效");
        ImGui::PopFont();

        ImGui::Dummy(ImVec2(0, dp(4)));
        ImGui::SetCursorPosX(cardX + cardPadX);
        ImGui::PushFont(fonts_.regular, typo::kBody);
        DrawWrappedTextUtf8("Windows 需要借助虚拟声卡将系统音频送入空间引擎，装一次永久免维护。",
                            innerW, ImVec4(0.70f, 0.78f, 0.88f, 1.0f), dp(2.0f));
        ImGui::PopFont();

        ImGui::Dummy(ImVec2(0, dp(16)));
        ImGui::PushFont(fonts_.regular, typo::kControl);
        const float badgeD = dp(26.0f);
        const float txtX = cardX + cardPadX + badgeD + dp(12.0f);
        const float txtMaxW = std::max(dp(120.0f), innerW - badgeD - dp(12.0f));
        const float stepLineH = ImGui::GetTextLineHeight();
        auto drawOnboardStep = [&](const char* num, const char* body) {
            const float rowY = ImGui::GetCursorPosY();
            ImGui::SetCursorPos(ImVec2(cardX + cardPadX, rowY));
            const ImVec2 sp = ImGui::GetCursorScreenPos();
            const ImVec2 c(sp.x + badgeD * 0.5f, sp.y + stepLineH * 0.5f);
            rdl->AddCircleFilled(c, badgeD * 0.5f, IM_COL32(38, 216, 246, 40), 20);
            rdl->AddCircle(c, badgeD * 0.5f, IM_COL32(38, 216, 246, 185), 20, 1.15f);
            ImGui::PushFont(fonts_.mono ? fonts_.mono : fonts_.regular, typo::kCaption);
            const ImVec2 nts = ImGui::CalcTextSize(num);
            rdl->AddText(ImVec2(c.x - nts.x * 0.5f, c.y - nts.y * 0.5f), kColCyanBright, num);
            ImGui::PopFont();

            ImGui::SetCursorPos(ImVec2(txtX, rowY));
            DrawWrappedTextUtf8(body, txtMaxW, ImVec4(0.88f, 0.93f, 0.99f, 1.0f), dp(3.0f));
            ImGui::Dummy(ImVec2(0, dp(12)));
        };

        drawOnboardStep("1", "下载并安装免费 VB-Cable：前往官网安装（也可使用 Voicemeeter），装完无需常驻打开。");
        drawOnboardStep("2", "安装后点击「刷新检测」即可开声；若玩原生 7.1 游戏，可在声音面板「配置」中选 7.1 环绕。");
        ImGui::PopFont();

        ImGui::Dummy(ImVec2(0, dp(8)));
        const float bGap = dp(12.0f);
        const float bHalfW = std::floor((innerW - bGap) * 0.5f);
        const float bPrimaryH = dp(44.0f);
        const float bSecH = dp(40.0f);
        ImGui::PushFont(fonts_.regular, typo::kAction);

        // Full-width primary CTA (blue highlight shifts cleanly to "安装后刷新检测" once user clicks download!)
        ImGui::SetCursorPosX(cardX + cardPadX);
        if (DolbyOutlineButton("下载免费 VB-Cable##ob_vbc", ImVec2(innerW, bPrimaryH), dpiScale_, !onboardingDownloadClicked_)) {
            onboardingDownloadClicked_ = true;
            postControlTask([this]() {
                if (!wPreInstallSnap_.valid) {
                    wPreInstallSnap_ = AudioDeviceManager::captureDefaultSnapshot();
                    publishSnapshotFromWorker();
                }
            });
            ShellExecuteW(nullptr, L"open", L"https://vb-audio.com/Cable/", nullptr, nullptr, SW_SHOWNORMAL);
        }

        ImGui::Dummy(ImVec2(0, dp(10)));
        ImGui::PushFont(fonts_.regular, typo::kBody);
        ImGui::SetCursorPosX(cardX + cardPadX);
        if (DolbyOutlineButton("刷新检测##ob_ref", ImVec2(bHalfW, bSecH), dpiScale_, onboardingDownloadClicked_)) {
            postControlTask([this]() {
                if (wPreInstallSnap_.valid) AudioDeviceManager::restoreDefaultSnapshot(wPreInstallSnap_);
                workerRefreshEndpoints(true, false);
            });
        }
        ImGui::SameLine(0, bGap);
        if (DolbyOutlineButton("打开系统声音面板 (7.1)##ob_cpl", ImVec2(bHalfW, bSecH), dpiScale_)) {
            ShellExecuteW(nullptr, L"open", L"mmsys.cpl", nullptr, nullptr, SW_SHOWNORMAL);
        }
        ImGui::PopFont();
        ImGui::PopFont();

        const float cardActualH = (ImGui::GetItemRectMax().y - cardScrP0.y) + cardPadY;
        rdl->ChannelsSetCurrent(0);
        rdl->AddRectFilled(cardScrP0, ImVec2(cardScrP0.x + rw, cardScrP0.y + cardActualH),
                           IM_COL32(16, 23, 38, 195), dp(12.0f));
        rdl->AddRect(cardScrP0, ImVec2(cardScrP0.x + rw, cardScrP0.y + cardActualH),
                     IM_COL32(38, 216, 246, 95), dp(12.0f));
        rdl->AddRectFilled(ImVec2(cardScrP0.x, cardScrP0.y + dp(12.0f)),
                           ImVec2(cardScrP0.x + dp(3.0f), cardScrP0.y + cardActualH - dp(12.0f)),
                           kColCyan, 1.5f);
        rdl->ChannelsMerge();

        ImGui::SetCursorPos(ImVec2(cardX + dp(4.0f), cardY + cardActualH + dp(12.0f)));
        ImGui::PushFont(fonts_.regular, typo::kCaption);
        ImGui::TextDisabled("装好后顶部「均衡器 / 应用 / 高级调音」与左侧预设将自动解锁；「设置」页随时可用。");
        ImGui::PopFont();

        ImGui::EndChild();
        ImGui::EndChild();
        return;
    }

    // ---- MASTER SWITCH ROW: 环绕声虚拟 [●──] 开      全局应用 [──●] (same row, NO redundant 开/关, NO inline hotkey!) ----
    const char* masterTitle = isHt ? "家庭影院环绕" : "环绕声虚拟";
    const float masterRowY = colPadTop;
    const float togH = std::round(28.0f * dpiScale_);
    ImGui::PushFont(fonts_.bold ? fonts_.bold : fonts_.regular, narrow ? typo::kBrandTitle : typo::kHeroTitle);
    const float masterTitleH = ImGui::GetTextLineHeight();
    const float masterRowH = std::max(masterTitleH, togH);
    ImGui::SetCursorPos(ImVec2(colPadX, masterRowY + (masterRowH - masterTitleH) * 0.5f));
    ImGui::Text("%s", masterTitle);
    ImGui::PopFont();

    ImGui::SameLine(0, dp(12.0f));
    ImGui::SetCursorPosY(masterRowY + (masterRowH - togH) * 0.5f);
    bool spOn = config_.params.spatialEnabled;
    ImGui::PushFont(fonts_.regular, typo::kControl);
    if (DolbyToggle("##hero_master_sp", &spOn, "开", "关", dpiScale_)) {
        toggleSpatialEnabled(true);
    }
    ImGui::PopFont();

    // Right-aligned 全局应用 [──●] (no redundant "开"/"关" text!)
    ImGui::PushFont(fonts_.regular, typo::kControl);
    const char* gmLbl = "全局应用";
    const float gmLblW = ImGui::CalcTextSize(gmLbl).x;
    const float gmTogW = CalcDolbyToggleWidth("", "", dpiScale_);
    const float gmGap = dp(9.0f);
    const float gmTotalW = gmLblW + gmGap + gmTogW;
    ImGui::SameLine();
    ImGui::SetCursorPos(ImVec2(std::max(ImGui::GetCursorPosX() + dp(8.0f), colPadX + rw - gmTotalW),
                               masterRowY + (masterRowH - ImGui::GetTextLineHeight()) * 0.5f));
    ImGui::TextColored(uiSnap_.globalModeRunning ? ImVec4(0.90f, 0.95f, 1.0f, 1.0f) : ImVec4(0.68f, 0.75f, 0.86f, 1.0f),
                       "%s", gmLbl);
    const char* globalTip = "全电脑音频自动应用空间音效\n关闭则仅对「应用」页勾选的软件生效";
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
        DolbyTooltip(globalTip, dpiScale_);
    }
    ImGui::SameLine(0, gmGap);
    ImGui::SetCursorPosY(masterRowY + (masterRowH - togH) * 0.5f);
    bool gmOn = uiSnap_.globalModeRunning;
    if (DolbyToggle("##hero_global_tog", &gmOn, "", "", dpiScale_)) {
        requestGlobalSpatialMode(gmOn, true);
    }
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
        DolbyTooltip(globalTip, dpiScale_);
    }
    ImGui::PopFont();

    // Concise 1-line listening reminder (removed "（使用外放音箱请关闭）")
    ImGui::SetCursorPos(ImVec2(colPadX, masterRowY + masterRowH + dp(4.0f)));
    ImGui::PushFont(fonts_.regular, typo::kBody);
    if (!isHt) {
        const ImVec2 subScr = ImGui::GetCursorScreenPos();
        const float subH = ImGui::GetTextLineHeight();
        DrawVectorIcon(rdl, VectorIcon::Headphones, ImVec2(subScr.x + dp(7.0f), subScr.y + subH * 0.50f),
                       dp(6.5f), enabled ? kColCyan : kColTextMuted, dpiScale_);
        ImGui::SetCursorPosX(colPadX + dp(20.0f));
        ImGui::TextColored(enabled ? ImVec4(0.68f, 0.80f, 0.92f, 0.98f) : ImVec4(0.56f, 0.64f, 0.76f, 0.92f),
                           "开启时必须佩戴耳机聆听");
    } else {
        ImGui::TextColored(ImVec4(0.62f, 0.72f, 0.84f, 0.96f), "将声音解码并输出至多声道物理音箱阵列");
    }
    ImGui::PopFont();

    ImGui::Dummy(ImVec2(0, compact ? dp(6.0f) : dp(12.0f)));

    // ---- CONTEXT-AWARE SCENE GLASS CARD (EXACT MEASURED HEIGHT VIA ChannelsSplit) ----
    const float grpPadX = colPadX + dp(15.0f);
    const float grpPadY = compact ? dp(9.0f) : dp(13.0f);
    const float segBtnH = compact ? dp(34.0f) : dp(38.0f);
    const float grpInnerW = rw - dp(30.0f);
    const float grpStartY = ImGui::GetCursorPosY();
    const ImVec2 grpScrP0 = ImVec2(ImGui::GetWindowPos().x + colPadX, ImGui::GetWindowPos().y + grpStartY);

    rdl->ChannelsSplit(2);
    rdl->ChannelsSetCurrent(1);

    ImGui::SetCursorPos(ImVec2(grpPadX, grpStartY + grpPadY));
    if (wsTakeover) ImGui::BeginDisabled();

    // Shared helper: Virtual Soundstage selector (Music & Custom-Blue)
    auto drawVirtualSoundstageSelector = [&]() {
        const bool modeDisabled = !enabled || isNative || isHt;
        ImGui::SetCursorPosX(grpPadX);
        ImGui::PushFont(fonts_.regular, compact ? typo::kControl : typo::kControlStrong);
        ImGui::TextColored(modeDisabled ? ImVec4(0.50f, 0.56f, 0.66f, 1.0f) : ImVec4(0.84f, 0.89f, 0.96f, 1.0f), "虚拟声场");
        if (enabled && isNative) {
            ImGui::SameLine();
            ImGui::PushFont(fonts_.regular, typo::kCaption);
            const char* nt = "原生多声道直通中，无需上混";
            ImGui::SetCursorPosX(grpPadX + grpInnerW - ImGui::CalcTextSize(nt).x);
            ImGui::TextColored(ImVec4(0.20f, 0.86f, 0.58f, 1.0f), "%s", nt);
            ImGui::PopFont();
        }
        ImGui::PopFont();
        ImGui::Dummy(ImVec2(0, dp(4)));
        if (modeDisabled) ImGui::BeginDisabled();
        ImGui::SetCursorPosX(grpPadX);
        ImGui::PushFont(fonts_.regular, compact ? typo::kAction : typo::kControl);
        const char* modeLbls[3] = { "全景声", "虚拟 7.1", "虚拟 2.0 音箱" };
        int modeUiIdx = 0;
        if (config_.params.engineMode == EngineMode::WideStage71OBR || config_.params.engineMode == EngineMode::EaryRef) {
            modeUiIdx = 1;
        } else if (config_.params.engineMode == EngineMode::VirtualStereo20) {
            modeUiIdx = 2;
        }
        if (DolbySegmented("##hero_mode_seg", modeLbls, 3, &modeUiIdx, grpInnerW, segBtnH, dpiScale_)) {
            if (modeUiIdx == 0)      config_.params.engineMode = EngineMode::WideStage3OA;
            else if (modeUiIdx == 1) config_.params.engineMode = preferred71Engine_;
            else                     config_.params.engineMode = EngineMode::VirtualStereo20;
            changed = true;
        }
        ImGui::PopFont();
        if (modeDisabled) ImGui::EndDisabled();
    };

    // Shared helper: Compact 38dp Virtual Listening Room Segmented Row (matches 虚拟声场 & 延迟模式!)
    // (Classic icon card widget DolbyRoomCard remains preserved in ui_widgets.cpp.)
    auto drawCompactRoomCards = [&]() {
        const bool roomDisabled = !enabled || isHt;
        ImGui::SetCursorPosX(grpPadX);
        ImGui::PushFont(fonts_.regular, compact ? typo::kControl : typo::kControlStrong);
        ImGui::TextColored(roomDisabled ? ImVec4(0.50f, 0.56f, 0.66f, 1.0f) : ImVec4(0.84f, 0.89f, 0.96f, 1.0f), "虚拟听音室");
        ImGui::PopFont();
        ImGui::Dummy(ImVec2(0, dp(4)));
        if (roomDisabled) ImGui::BeginDisabled();
        ImGui::SetCursorPosX(grpPadX);
        ImGui::PushFont(fonts_.regular, compact ? typo::kAction : typo::kControl);
        const char* roomLbls[3] = { "音乐室", "无反射监听", "混响大厅" };
        int roomUiIdx = static_cast<int>(config_.params.roomProfile);
        if (DolbySegmented("##hero_room_seg", roomLbls, 3, &roomUiIdx, grpInnerW, segBtnH, dpiScale_)) {
            config_.params.roomProfile = static_cast<RoomProfile>(roomUiIdx);
            changed = true;
        }
        ImGui::PopFont();
        if (roomDisabled) ImGui::EndDisabled();
    };

    // Shared helper: 2-Column Side-by-Side Native 7.1 Bass & Surround Trim Sliders (fits comfortably at 670dp!)
    auto drawNative71Sliders = [&]() {
        const float slGap = dp(16.0f);
        const float halfW = std::floor((grpInnerW - slGap) * 0.5f);
        const float rowY = ImGui::GetCursorPosY();
        if (!enabled) ImGui::BeginDisabled();

        // Left: 重低音音量 (-6 .. +6 dB)
        ImGui::SetCursorPos(ImVec2(grpPadX, rowY));
        ImGui::PushFont(fonts_.regular, typo::kControl);
        ImGui::Text("重低音音量");
        ImGui::PopFont();
        char bBuf[20];
        std::snprintf(bBuf, sizeof(bBuf), "%+.1f dB", config_.params.nativeLfeGainDb);
        ImGui::PushFont(fonts_.mono ? fonts_.mono : fonts_.regular, typo::kBody);
        ImGui::SameLine();
        ImGui::SetCursorPosX(grpPadX + halfW - ImGui::CalcTextSize(bBuf).x);
        ImGui::TextColored(ImVec4(0.20f, 0.86f, 0.58f, 1.0f), "%s", bBuf);
        ImGui::PopFont();
        ImGui::SetCursorPos(ImVec2(grpPadX, rowY + dp(25.0f)));
        if (DolbyHSlider("##n71_lfe", halfW, &config_.params.nativeLfeGainDb, -6.0f, 6.0f, 0.0f, dpiScale_)) {
            changed = true;
        }

        // Right: 侧后方音量 (-3 .. +6 dB)
        const float rx2 = grpPadX + halfW + slGap;
        ImGui::SetCursorPos(ImVec2(rx2, rowY));
        ImGui::PushFont(fonts_.regular, typo::kControl);
        ImGui::Text("侧后方音量");
        ImGui::PopFont();
        char sBuf[20];
        std::snprintf(sBuf, sizeof(sBuf), "%+.1f dB", config_.params.nativeSurroundTrimDb);
        ImGui::PushFont(fonts_.mono ? fonts_.mono : fonts_.regular, typo::kBody);
        ImGui::SameLine();
        ImGui::SetCursorPosX(rx2 + halfW - ImGui::CalcTextSize(sBuf).x);
        ImGui::TextColored(ImVec4(0.20f, 0.86f, 0.58f, 1.0f), "%s", sBuf);
        ImGui::PopFont();
        ImGui::SetCursorPos(ImVec2(rx2, rowY + dp(25.0f)));
        if (DolbyHSlider("##n71_sur", halfW, &config_.params.nativeSurroundTrimDb, -3.0f, 6.0f, 0.0f, dpiScale_)) {
            changed = true;
        }

        if (!enabled) ImGui::EndDisabled();
    };

    // ---- DISPATCH 4 SCENARIO CARDS ----
    if (curSlot == SceneSlot::Music) {
        ImGui::SetCursorPosX(grpPadX);
        renderLiveSceneAppStrip(SceneSlot::Music, isGreen, grpInnerW);
        ImGui::Dummy(ImVec2(0, compact ? dp(6.0f) : dp(10.0f)));
        drawVirtualSoundstageSelector();
        ImGui::Dummy(ImVec2(0, compact ? dp(6.0f) : dp(10.0f)));
        drawCompactRoomCards();
    } else if (curSlot == SceneSlot::Movie) {
        ImGui::SetCursorPosX(grpPadX);
        renderLiveSceneAppStrip(SceneSlot::Movie, isGreen, grpInnerW);
        ImGui::Dummy(ImVec2(0, dp(12)));

        // Movie Style: 标准影院 | 清晰对白 | 深夜模式 (tight match or -1 so any pill snaps back!)
        const float stdVoc = isGreen ? 0.00f : 0.20f;
        int movIdx = -1;
        if (config_.params.roomProfile == RoomProfile::Ambient) {
            if (config_.params.levelerStrength == LevelerStrength::Off &&
                std::abs(config_.params.vocalDirectMix - stdVoc) <= 0.03f) {
                movIdx = 0;
            } else if (config_.params.levelerStrength == LevelerStrength::Off &&
                       std::abs(config_.params.vocalDirectMix - 0.60f) <= 0.03f) {
                movIdx = 1;
            } else if (config_.params.levelerStrength != LevelerStrength::Off) {
                movIdx = 2;
            }
        }

        const bool movStyleDisabled = !enabled || (isHt && isNative);
        ImGui::SetCursorPosX(grpPadX);
        ImGui::PushFont(fonts_.regular, compact ? typo::kControl : typo::kControlStrong);
        ImGui::TextColored(!movStyleDisabled ? ImVec4(0.84f, 0.89f, 0.96f, 1.0f) : ImVec4(0.50f, 0.56f, 0.66f, 1.0f), "观影风格");
        ImGui::PopFont();
        ImGui::Dummy(ImVec2(0, dp(4)));
        if (movStyleDisabled) ImGui::BeginDisabled();
        ImGui::SetCursorPosX(grpPadX);
        ImGui::PushFont(fonts_.regular, compact ? typo::kAction : typo::kControl);
        const char* movLbls[3] = { "标准影院", "清晰对白", "深夜模式" };
        if (DolbySegmented("##mov_style", movLbls, 3, &movIdx, grpInnerW, dp(38.0f), dpiScale_)) {
            config_.params.roomProfile = RoomProfile::Ambient;
            if (!isGreen) {
                config_.params.latencyMode = LatencyMode::VideoLowLatency;
                config_.params.stretchMaxDeg = 90.0f;
            }
            if (movIdx == 0) {
                config_.params.vocalDirectMix = stdVoc;
                config_.params.levelerStrength = LevelerStrength::Off;
            } else if (movIdx == 1) {
                config_.params.vocalDirectMix = 0.60f;
                config_.params.levelerStrength = LevelerStrength::Off;
            } else {
                config_.params.vocalDirectMix = isGreen ? 0.25f : 0.30f;
                config_.params.levelerStrength = LevelerStrength::Medium;
            }
            changed = true;
        }
        ImGui::PopFont();
        if (movStyleDisabled) ImGui::EndDisabled();

        const bool movVocDisabled = !enabled || isStereo20 || isEaryMode || (isHt && isNative);
        const char* movVocDisabledTip = "仅在开启环绕且非虚拟 2.0 / 家庭影院原生直通时生效";
        ImGui::Dummy(ImVec2(0, dp(12)));
        if (movVocDisabled) ImGui::BeginDisabled();
        ImGui::SetCursorPosX(grpPadX);
        ImGui::PushFont(fonts_.regular, compact ? typo::kControl : typo::kControlStrong);
        ImGui::Text("人声对白增强");
        if (movVocDisabled && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled | ImGuiHoveredFlags_DelayShort)) {
            DolbyTooltip(movVocDisabledTip, dpiScale_);
        }
        ImGui::PopFont();
        char vBuf[16];
        std::snprintf(vBuf, sizeof(vBuf), "%.0f%%", config_.params.vocalDirectMix * 100.0f);
        ImGui::SameLine();
        ImGui::PushFont(fonts_.mono ? fonts_.mono : fonts_.regular, typo::kBody);
        ImGui::SetCursorPosX(grpPadX + grpInnerW - ImGui::CalcTextSize(vBuf).x);
        ImGui::TextColored(ImVec4(0.15f, 0.85f, 0.96f, 1.0f), "%s", vBuf);
        ImGui::PopFont();
        ImGui::SetCursorPosX(grpPadX);
        if (DolbyHSlider("##mov_voc", grpInnerW, &config_.params.vocalDirectMix, 0.0f, 1.0f, stdVoc, dpiScale_)) {
            changed = true;
        }
        if (movVocDisabled && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled | ImGuiHoveredFlags_DelayShort)) {
            DolbyTooltip(movVocDisabledTip, dpiScale_);
        }
        if (movVocDisabled) ImGui::EndDisabled();
    } else if (curSlot == SceneSlot::Game) {
        ImGui::SetCursorPosX(grpPadX);
        renderLiveSceneAppStrip(SceneSlot::Game, isGreen, grpInnerW);
        ImGui::Dummy(ImVec2(0, dp(12)));

        ImGui::SetCursorPosX(grpPadX);
        ImGui::PushFont(fonts_.regular, compact ? typo::kControl : typo::kControlStrong);
        ImGui::TextColored(enabled ? ImVec4(0.84f, 0.89f, 0.96f, 1.0f) : ImVec4(0.50f, 0.56f, 0.66f, 1.0f), "游戏模式");
        ImGui::PopFont();
        ImGui::Dummy(ImVec2(0, dp(4)));

        const bool gameRoomDisabled = !enabled || isHt;
        if (gameRoomDisabled) ImGui::BeginDisabled();
        ImGui::SetCursorPosX(grpPadX);
        ImGui::PushFont(fonts_.regular, compact ? typo::kAction : typo::kControl);
        const char* gmLbls[2] = { "竞技定位", "3A 沉浸" };
        int gmIdx = (config_.params.roomProfile == RoomProfile::Direct) ? 0
                  : ((config_.params.roomProfile == RoomProfile::Ambient) ? 1 : -1);
        if (DolbySegmented("##game_style", gmLbls, 2, &gmIdx, grpInnerW, dp(38.0f), dpiScale_)) {
            config_.params.roomProfile = (gmIdx == 0) ? RoomProfile::Direct : RoomProfile::Ambient;
            if (!isGreen) {
                config_.params.latencyMode = LatencyMode::VideoLowLatency;
                config_.params.stretchMaxDeg = 90.0f;
            }
            changed = true;
        }
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
            DolbyTooltip("竞技定位：干脆听声辨位 · 3A 沉浸：自然空间氛围", dpiScale_);
        }
        ImGui::PopFont();
        if (gameRoomDisabled) ImGui::EndDisabled();

        if (isGreen) {
            ImGui::Dummy(ImVec2(0, dp(12)));
            drawNative71Sliders();
        } else if (!isHt) {
            ImGui::Dummy(ImVec2(0, dp(10)));
            ImGui::SetCursorPosX(grpPadX);
            ImGui::PushFont(fonts_.regular, typo::kCaption);
            DrawWrappedTextUtf8("当前为 2.0 信号（接入原生 5.1/7.1 游戏时自动展开重低音与侧后方调节）",
                                grpInnerW, ImVec4(0.56f, 0.64f, 0.76f, 0.90f), dp(2.0f));
            ImGui::PopFont();
        }
    } else {
        // SceneSlot::Custom — Full lab controls (Blue: soundstage + rooms + latency; Green: badge + rooms + 7.1 sliders!)
        if (!isGreen) {
            drawVirtualSoundstageSelector();
            ImGui::Dummy(ImVec2(0, compact ? dp(6.0f) : dp(10.0f)));
            drawCompactRoomCards();
            ImGui::Dummy(ImVec2(0, compact ? dp(6.0f) : dp(10.0f)));

            const bool latDisabled = !enabled || isStereo20 || isEaryMode;
            ImGui::SetCursorPosX(grpPadX);
            ImGui::PushFont(fonts_.regular, compact ? typo::kControl : typo::kControlStrong);
            ImGui::TextColored(latDisabled ? ImVec4(0.50f, 0.56f, 0.66f, 1.0f) : ImVec4(0.84f, 0.89f, 0.96f, 1.0f), "延迟模式");
            ImGui::PopFont();
            ImGui::Dummy(ImVec2(0, dp(4)));
            if (latDisabled) ImGui::BeginDisabled();
            ImGui::SetCursorPosX(grpPadX);
            ImGui::PushFont(fonts_.regular, compact ? typo::kBody : typo::kControl);
            const char* latLbls[3] = { "低延迟 9.3ms", "平衡 20ms", "高解析 40ms" };
            int latIdx = static_cast<int>(config_.params.latencyMode);
            if (DolbySegmented("##cust_lat", latLbls, 3, &latIdx, grpInnerW, segBtnH, dpiScale_)) {
                config_.params.latencyMode = static_cast<LatencyMode>(latIdx);
                changed = true;
            }
            ImGui::PopFont();
            if (latDisabled) ImGui::EndDisabled();
        } else {
            // Custom-Green: skip disabled 2.0 controls so it fits comfortably even at 670dp min height!
            ImGui::SetCursorPosX(grpPadX);
            ImGui::PushFont(fonts_.regular, typo::kCaption);
            ImGui::TextColored(ImVec4(0.20f, 0.86f, 0.58f, 1.0f), "原生 5.1/7.1 多声道直通中 · 已跳过上混零延迟输出");
            ImGui::PopFont();
            ImGui::Dummy(ImVec2(0, dp(10)));
            drawCompactRoomCards();
            ImGui::Dummy(ImVec2(0, dp(12)));
            drawNative71Sliders();
        }
    }
    if (wsTakeover) ImGui::EndDisabled();

    // Measure exact bottom of scene card & paint perfectly-fitted glass container on channel 0!
    const float actualGrpH = (ImGui::GetItemRectMax().y - grpScrP0.y) + grpPadY;
    rdl->ChannelsSetCurrent(0);
    rdl->AddRectFilled(grpScrP0, ImVec2(grpScrP0.x + rw, grpScrP0.y + actualGrpH),
                       enabled ? IM_COL32(16, 22, 36, 165) : IM_COL32(14, 18, 28, 115), dp(12.0f));
    rdl->AddRect(grpScrP0, ImVec2(grpScrP0.x + rw, grpScrP0.y + actualGrpH),
                 enabled ? (isGreen ? IM_COL32(52, 211, 153, 85) : IM_COL32(38, 216, 246, 58)) : kColHairline, dp(12.0f));
    rdl->AddRectFilled(ImVec2(grpScrP0.x, grpScrP0.y + dp(12.0f)),
                       ImVec2(grpScrP0.x + dp(3.0f), grpScrP0.y + actualGrpH - dp(12.0f)),
                       enabled ? (isGreen ? kColGreen : IM_COL32(38, 216, 246, 175)) : IM_COL32(110, 124, 148, 80), 1.5f);
    rdl->ChannelsMerge();

    // ---- PER-SCENE BOTTOM TOOLS (音量调节器 & 均衡器 EQ, remembered per scene!) ----
    const char* lvTip = isHt ? "音量调节器仅在耳机模式下生效（家庭影院多声道模式自动直通）"
                             : "自动平滑声音的响度落差";
    ImGui::SetCursorPos(ImVec2(colPadX, grpStartY + actualGrpH + (compact ? dp(9.0f) : dp(18.0f))));
    const float eqColX = colPadX + rw * 0.42f;
    ImGui::PushFont(fonts_.regular, compact ? typo::kAction : typo::kControlStrong);
    ImGui::TextColored(isHt ? ImVec4(0.50f, 0.56f, 0.66f, 1.0f) : ImVec4(0.84f, 0.89f, 0.96f, 1.0f), "音量调节器");
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled | ImGuiHoveredFlags_DelayShort)) {
        DolbyTooltip(lvTip, dpiScale_);
    }
    ImGui::SameLine();
    ImGui::SetCursorPosX(eqColX);
    ImGui::TextColored(ImVec4(0.84f, 0.89f, 0.96f, 1.0f), "均衡器");
    ImGui::PopFont();
    ImGui::Dummy(ImVec2(0, compact ? dp(4.0f) : dp(6.0f)));

    ImGui::SetCursorPosX(colPadX);
    bool lvOn = (config_.params.levelerStrength != LevelerStrength::Off);
    ImGui::PushFont(fonts_.regular, typo::kControl);
    if (isHt) ImGui::BeginDisabled();
    if (DolbyToggle("##quick_lv", &lvOn, "开", "关", dpiScale_)) {
        config_.params.levelerStrength = lvOn ? LevelerStrength::Medium : LevelerStrength::Off;
        changed = true;
    }
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled | ImGuiHoveredFlags_DelayShort)) {
        DolbyTooltip(lvTip, dpiScale_);
    }
    if (isHt) ImGui::EndDisabled();

    ImGui::SameLine();
    ImGui::SetCursorPosX(eqColX);
    if (DolbyToggle("##quick_eq", &config_.params.hpCalEqEnabled, "开", "关", dpiScale_)) {
        changed = true;
    }
    ImGui::PopFont();
    ImGui::SameLine(0, dp(12));
    ImGui::PushFont(fonts_.regular, typo::kBody);
    if (DolbyOutlineButton("调整均衡器##go_eq", ImVec2(0, compact ? dp(32) : dp(36)), dpiScale_)) {
        eqSubTab_ = 0;
        activePage_ = AppPage::Equalizer;
    }
    ImGui::PopFont();
    if (!compact) ImGui::Dummy(ImVec2(0, dp(10)));
    if (compact) ImGui::PopStyleVar();

    ImGui::EndChild();

    if (changed) pushParamsAndSave(false);
    ImGui::EndChild();
}

}  // namespace spatial
