// SpatialStage — "高级" Page: DSP Fine-Tuning Controls & Live Audio Diagnostics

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
    const bool isWorkshop = (activeSceneSlot() == SceneSlot::Workshop) && !gameOverlayEngaged_;

    // Header Row: Title + Right-Aligned Dolby-style "默认" Button (disabled when at default!)
    const float topY = dp(16.0f);
    ImGui::SetCursorPos(ImVec2(padX, topY));
    ImGui::PushFont(fonts_.bold ? fonts_.bold : fonts_.regular, typo::kPageTitle);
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

    ImGui::PushFont(fonts_.regular, typo::kAction);
    const float resetBtnW = std::max(dp(84.0f), ImGui::CalcTextSize("默认").x + dp(34.0f));
    ImGui::SetCursorPos(ImVec2(padX + contentW - resetBtnW, topY + dp(4.0f)));
    if (advAtDefault) ImGui::BeginDisabled();
    if (DolbyOutlineButton("默认##adv_reset", ImVec2(resetBtnW, dp(36.0f)), dpiScale_, !advAtDefault)) {
        preferred71Engine_ = EngineMode::WideStage71OBR;
        config_.params.inputOverride = InputOverride::Auto;
        config_.params.userTrimDb = 0.0f;
        if (isHt) config_.params.lfeTrimMinus10Db = false;
        resetCurrentSceneToDefault();
    }
    if (advAtDefault) ImGui::EndDisabled();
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
    const bool hasCustomOrDiscPinna = !isHt && (config_.params.pinnaProfileId != static_cast<int>(PinnaProfileId::ObrDefault));
    const bool hasCustom3OA = hasCustomOrDiscPinna &&
                              (config_.params.pinnaProfileId == static_cast<int>(PinnaProfileId::CustomWav)) &&
                              earUi_.customSupports3OA;
    const bool isDiscreteOnlyPinna = hasCustomOrDiscPinna && !hasCustom3OA;
    const bool isWetBrirActive = hasCustomOrDiscPinna && !earUi_.pinnaMetrics.isDryHrir;

    const bool modeLocked = isNative || isHt || isWorkshop;
    ImGui::PushFont(fonts_.regular, typo::kSectionHeader);
    ImGui::TextColored(ImVec4(0.84f, 0.89f, 0.96f, 1.0f), "虚拟声场模式");
    if (isWorkshop || isNative) {
        ImGui::SameLine();
        ImGui::PushFont(fonts_.regular, typo::kBody);
        const char* nt = isWorkshop ? "创意工坊脚本接管中" : "原生多声道直通中";
        ImGui::SetCursorPosX(lw - ImGui::CalcTextSize(nt).x);
        ImGui::TextColored(isWorkshop ? ImVec4(0.68f, 0.58f, 0.98f, 1.0f) : ImVec4(0.20f, 0.86f, 0.58f, 1.0f), "%s", nt);
        ImGui::PopFont();
    } else if (hasCustomOrDiscPinna) {
        ImGui::SameLine();
        ImGui::PushFont(fonts_.regular, typo::kCaption);
        const auto pid = static_cast<PinnaProfileId>(std::clamp(config_.params.pinnaProfileId, 0, 4));
        const std::string nm = (pid == PinnaProfileId::CustomWav && !config_.pinnaCustomWavName.empty())
                                   ? config_.pinnaCustomWavName
                                   : std::string(Discrete71Convolver::profileShortName(pid));
        const std::string tag = (hasCustom3OA ? "3D 耳模：" : "离散耳模：") +
                                TruncateUtf8ToWidth(nm, std::max(dp(60.0f), lw - dp(190.0f)));
        ImGui::SetCursorPosX(lw - ImGui::CalcTextSize(tag.c_str()).x);
        ImGui::TextColored(ImVec4(0.38f, 0.85f, 1.0f, 0.96f), "%s", tag.c_str());
        ImGui::PopFont();
    }
    ImGui::PopFont();
    if (modeLocked) ImGui::BeginDisabled();
    ImGui::PushFont(fonts_.regular, typo::kControl);
    const char* advModeLbls[3] = { "全景声", "虚拟 7.1", "虚拟 2.0 音箱" };
    int advModeIdx = 0;
    if (config_.params.engineMode == EngineMode::WideStage71OBR || config_.params.engineMode == EngineMode::EaryRef) {
        advModeIdx = 1;
    } else if (config_.params.engineMode == EngineMode::VirtualStereo20) {
        advModeIdx = 2;
    } else if (isDiscreteOnlyPinna) {
        advModeIdx = 1;
    }
    const uint8_t advModeDisMask[3] = { static_cast<uint8_t>(isDiscreteOnlyPinna ? 1 : 0), 0, 0 };
    const char* advModeDisTips[3] = {
        "当前离散耳模仅支持 7.1 / 2.0，切回默认引擎或导入球面 .sofa 解锁全景声",
        nullptr, nullptr
    };
    if (DolbySegmented("##adv_mode", advModeLbls, 3, &advModeIdx, lw, dp(40), dpiScale_,
                       isDiscreteOnlyPinna ? advModeDisMask : nullptr,
                       isDiscreteOnlyPinna ? advModeDisTips : nullptr)) {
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
    ImGui::PushFont(fonts_.regular, typo::kSectionHeader);
    ImGui::TextColored(ImVec4(0.84f, 0.89f, 0.96f, 1.0f), "7.1 环绕算法");
    ImGui::SameLine();
    ImGui::PushFont(fonts_.regular, typo::kBody);
    const char* algNote = in71Mode ? "当前生效中" : "切至「虚拟 7.1」时生效";
    ImGui::SetCursorPosX(lw - ImGui::CalcTextSize(algNote).x);
    if (in71Mode) ImGui::TextColored(ImVec4(0.15f, 0.85f, 0.96f, 1.0f), "%s", algNote);
    else          ImGui::TextDisabled("%s", algNote);
    ImGui::PopFont();
    ImGui::PopFont();

    ImGui::PushFont(fonts_.regular, typo::kControl);
    const char* algLbls[2] = { "SpatialStage", "Eary's Spatial Expander" };
    int algIdx = (preferred71Engine_ == EngineMode::EaryRef) ? 1 : 0;
    if (DolbySegmented("##adv_71_alg", algLbls, 2, &algIdx, lw, dp(40), dpiScale_)) {
        preferred71Engine_ = (algIdx == 1) ? EngineMode::EaryRef : EngineMode::WideStage71OBR;
        if (in71Mode) {
            config_.params.engineMode = preferred71Engine_;
            changed = true;
        }
    }
    ImGui::PopFont();

    ImGui::Dummy(ImVec2(0, dp(10)));
#endif

    // 3) Virtual Listening Room (音乐室 | 无反射监听 | 混响大厅)
    const bool roomLocked = isHt;
    if (roomLocked) ImGui::BeginDisabled();
    ImGui::PushFont(fonts_.regular, typo::kSectionHeader);
    ImGui::TextColored(ImVec4(0.84f, 0.89f, 0.96f, 1.0f), "虚拟听音室");
    if (!isHt && hasCustomOrDiscPinna) {
        ImGui::SameLine();
        ImGui::PushFont(fonts_.regular, typo::kCaption);
        const char* rTag = isWetBrirActive
                               ? "文件自带房间混响"
                               : ((hasCustom3OA && config_.params.engineMode == EngineMode::WideStage3OA)
                                      ? "3D 耳模 · 球谐混响"
                                      : "干声耳模 · 合成早反射");
        ImGui::SetCursorPosX(lw - ImGui::CalcTextSize(rTag).x);
        ImGui::TextColored(isWetBrirActive ? ImVec4(0.98f, 0.78f, 0.35f, 0.96f) : ImVec4(0.52f, 0.80f, 0.95f, 0.92f),
                           "%s", rTag);
        ImGui::PopFont();
    }
    ImGui::PopFont();
    ImGui::PushFont(fonts_.regular, typo::kControl);
    const char* advRoomLbls[3] = { "音乐室", "无反射监听", "混响大厅" };
    int advRoomIdx = static_cast<int>(config_.params.roomProfile);
    const uint8_t advBrirMask[3] = { 1, 1, 1 };
    const char* advBrirTip = "当前 BRIR 文件已含真实房间混响，可在「听觉」页调节残响尾长";
    const char* advBrirTips[3] = { advBrirTip, advBrirTip, advBrirTip };
    if (DolbySegmented("##adv_room", advRoomLbls, 3, &advRoomIdx, lw, dp(40), dpiScale_,
                       isWetBrirActive ? advBrirMask : nullptr,
                       isWetBrirActive ? advBrirTips : nullptr)) {
        config_.params.roomProfile = static_cast<RoomProfile>(advRoomIdx);
        changed = true;
    }
    ImGui::PopFont();
    if (roomLocked) ImGui::EndDisabled();

    ImGui::Dummy(ImVec2(0, dp(10)));

    // 4) Latency & Resolution Mode
    const bool isEaryMode = !isNative && !isHt && !isWorkshop && (config_.params.engineMode == EngineMode::EaryRef);
    const bool isStereo20 = !isNative && !isHt && !isWorkshop && (config_.params.engineMode == EngineMode::VirtualStereo20);
    const bool isWideMode = !isNative && !isWorkshop && (isHt || config_.params.engineMode == EngineMode::WideStage3OA ||
                                          config_.params.engineMode == EngineMode::WideStage71OBR);
    const bool latDisabled = isNative || isStereo20 || isEaryMode || isWorkshop;
    if (latDisabled) ImGui::BeginDisabled();
    ImGui::PushFont(fonts_.regular, typo::kSectionHeader);
    ImGui::TextColored(ImVec4(0.84f, 0.89f, 0.96f, 1.0f), "延迟与解析模式");
    ImGui::PopFont();
    ImGui::PushFont(fonts_.regular, typo::kControl);
    const char* latLbls[3] = { "低延迟 9.3ms", "平衡 20ms", "高解析 40ms" };
    int latIdx = static_cast<int>(config_.params.latencyMode);
    if (DolbySegmented("##adv_lat", latLbls, 3, &latIdx, lw, dp(40), dpiScale_)) {
        config_.params.latencyMode = static_cast<LatencyMode>(latIdx);
        changed = true;
    }
    ImGui::PopFont();
    if (latDisabled) ImGui::EndDisabled();

    ImGui::Dummy(ImVec2(0, dp(10)));

    // 5) Input Channel Mode
    ImGui::PushFont(fonts_.regular, typo::kSectionHeader);
    ImGui::TextColored(ImVec4(0.84f, 0.89f, 0.96f, 1.0f), "输入声道模式");
    ImGui::PopFont();
    ImGui::PushFont(fonts_.regular, typo::kControl);
    const char* inItems[3] = { "自动识别", "强制立体声", "强制原生 7.1" };
    int inIdx = static_cast<int>(config_.params.inputOverride);
    if (DolbySegmented("##adv_in", inItems, 3, &inIdx, lw, dp(40), dpiScale_)) {
        config_.params.inputOverride = static_cast<InputOverride>(inIdx);
        changed = true;
    }
    ImGui::PopFont();

    ImGui::Dummy(ImVec2(0, dp(10)));

    // 5b) Audio Bridge Latency Profile (Standard / LowLatency / ExclusiveLowLatency)
    {
        const auto& btel = audioCtrl_.telemetry();
        const bool exclLive = (btel.exclusiveActive.load(std::memory_order_relaxed) != 0);
        const auto fbReason = static_cast<ExclusiveFallbackReason>(
            btel.exclusiveFallbackReason.load(std::memory_order_relaxed));
        ImGui::PushFont(fonts_.regular, typo::kSectionHeader);
        ImGui::TextColored(ImVec4(0.84f, 0.89f, 0.96f, 1.0f), "音频桥接延迟档");
        ImGui::SameLine();
        ImGui::PushFont(fonts_.regular, typo::kBody);
        const char* bTag = exclLive ? "独占直出中"
                         : (config_.bridgeLatencyProfile == BridgeLatencyProfile::ExclusiveLowLatency &&
                            fbReason != ExclusiveFallbackReason::None && fbReason != ExclusiveFallbackReason::NotRequested)
                               ? "已安全回落共享"
                               : (audioCtrl_.latencyProfile() == BridgeLatencyProfile::LowLatency ? "低延迟运行中" : "标准稳健");
        const ImVec4 bTagCol = exclLive ? ImVec4(0.20f, 0.86f, 0.58f, 1.0f)
                             : (config_.bridgeLatencyProfile == BridgeLatencyProfile::ExclusiveLowLatency && !exclLive)
                                   ? ImVec4(0.98f, 0.78f, 0.30f, 1.0f)
                                   : ImVec4(0.38f, 0.85f, 1.0f, 1.0f);
        ImGui::SetCursorPosX(lw - ImGui::CalcTextSize(bTag).x);
        ImGui::TextColored(bTagCol, "%s", bTag);
        ImGui::PopFont();
        ImGui::PopFont();

        ImGui::PushFont(fonts_.regular, typo::kControl);
        const char* brItems[3] = { "标准稳健", "竞技低延迟", "独占低延迟" };
        int brIdx = static_cast<int>(config_.bridgeLatencyProfile);
        if (DolbySegmented("##adv_bridge_lat", brItems, 3, &brIdx, lw, dp(40), dpiScale_)) {
            applyBridgeLatencyProfile(static_cast<BridgeLatencyProfile>(brIdx), /*isManual=*/true, true);
        }
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
            DolbyTooltip("标准：高缓冲稳健 · 竞技：自适应低延迟 · 独占：最低延迟", dpiScale_);
        }
        ImGui::PopFont();
    }

    ImGui::Dummy(ImVec2(0, dp(14)));
    ImGui::Separator();
    ImGui::Dummy(ImVec2(0, dp(10)));

    // 6) Detailed Acoustic Fine-Tuning Sliders
    const SceneProfile defProf = ConfigStore::defaultSceneProfile(uiIsGreenMode_, activeSceneSlot());
    auto advSlider = [&](const char* lbl, const char* tip, float* val, float vmin, float vmax, float vdef, const char* fmt, bool pctScale, bool affectsPreset = true) {
        ImGui::PushFont(fonts_.regular, typo::kControlStrong);
        ImGui::Text("%s", lbl);
        ImGui::PopFont();
        if (tip && *tip && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled | ImGuiHoveredFlags_DelayShort)) {
            DolbyTooltip(tip, dpiScale_);
        }
        ImGui::SameLine();
        char vb[28];
        std::snprintf(vb, sizeof(vb), fmt, pctScale ? (*val * 100.0f) : *val);
        ImGui::PushFont(fonts_.mono ? fonts_.mono : fonts_.regular, typo::kAction);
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
        ImGui::PushFont(fonts_.regular, typo::kCaption);
        ImGui::TextColored(ImVec4(0.38f, 0.85f, 1.0f, 1.0f), "Eary's Spatial Expander 参数（双击滑块恢复默认）");
        ImGui::PopFont();
        ImGui::Dummy(ImVec2(0, dp(6)));
        advSlider("中置泄漏", "中置能量向左右前场铺开", &config_.params.earyLeakCenter, 0.0f, 1.5f, 0.00f, "%.2f", false);
        advSlider("Crosstalk（串扰平滑）", "相邻声道轻微串扰过渡", &config_.params.earyCrosstalk, 0.0f, 0.5f, 0.10f, "%.2f", false);
        advSlider("Rear Bias（后置偏置）", "侧向与后置环绕能量倾向", &config_.params.earyRearBias, 0.0f, 1.0f, 0.50f, "%.2f", false);
        advSlider("LFE 分频点", nullptr, &config_.params.earyLfeCutoffHz, 40.0f, 200.0f, 80.0f, "%.0f Hz", false);
        advSlider("LFE 增益", nullptr, &config_.params.earyLfeLevelDb, -12.1f, 12.0f, 0.0f, "%+.1f dB", false);
    } else {
        const bool vocActive = !isWorkshop && (isWideMode || (isNative && !isHt));
        const bool diffAmbActive = !isWorkshop && !isNative && !isHt && !isDiscreteOnlyPinna &&
                                   (config_.params.engineMode == EngineMode::WideStage3OA) &&
                                   (config_.params.roomProfile != RoomProfile::Direct);

        if (!isWideMode) ImGui::BeginDisabled();
        advSlider("中置泄漏",
                  isWideMode ? "将正中人声向左右前场铺开（双击恢复默认）"
                             : (isWorkshop ? "创意工坊模式下由脚本控制" : "仅在全景声 / 虚拟 7.1 上混模式下生效"),
                  &config_.params.leakCenter, 0.0f, 1.5f, defProf.leakCenter, "%.2f", false);
        if (!isWideMode) ImGui::EndDisabled();

        if (!vocActive) ImGui::BeginDisabled();
        advSlider("人声直达清晰度",
                  vocActive ? "提升正中人声清晰度，不抬高底噪（双击恢复默认）"
                            : (isWorkshop ? "创意工坊模式下由脚本控制" : "仅在全景声 / 虚拟 7.1 / 原生 5.1/7.1 耳机模式下生效"),
                  &config_.params.vocalDirectMix, 0.0f, 1.0f, defProf.vocalDirectMix, "%.0f%%", true);
        if (!vocActive) ImGui::EndDisabled();

        if (!diffAmbActive) ImGui::BeginDisabled();
        advSlider("房间混响融合度",
                  diffAmbActive ? "调节侧后方声场进入虚拟房间的混响比例（双击恢复默认）"
                                : (isWorkshop ? "创意工坊模式下由脚本控制" : "仅在耳机「全景声」+「音乐室 / 混响大厅」下生效"),
                  &config_.params.diffuseAmbientSend, 0.0f, 1.0f, defProf.diffuseAmbientSend, "%.0f%%", true);
        if (!diffAmbActive) ImGui::EndDisabled();

        ImGui::Dummy(ImVec2(0, dp(4)));
        if (!isWideMode) ImGui::BeginDisabled();
        ImGui::PushFont(fonts_.regular, typo::kControl);
        if (DolbyToggle("##bass_bp", &config_.params.bassBypassEnabled,
                        "低频纯净保护（80Hz 立体声直达）：已开", "低频纯净保护（80Hz 立体声直达）：已关", dpiScale_)) {
            changed = true;
        }
        if (!isWideMode && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled | ImGuiHoveredFlags_DelayShort)) {
            DolbyTooltip(isWorkshop ? "创意工坊模式下由脚本控制" : "仅在全景声 / 虚拟 7.1 上混模式下生效", dpiScale_);
        }
        ImGui::PopFont();
        if (!isWideMode) ImGui::EndDisabled();
    }

    if (!isHt) {
        ImGui::Dummy(ImVec2(0, dp(8)));
        const bool natLfeActive = isNative && !isWorkshop;
        if (!natLfeActive) ImGui::BeginDisabled();
        ImGui::PushFont(fonts_.regular, typo::kControl);
        if (DolbyToggle("##adv_lfe_dry", &config_.params.nativeLfeDryBypass,
                        "原生 7.1 低音干声直出（去房间混响尾）：已开",
                        "原生 7.1 低音干声直出（去房间混响尾）：已关", dpiScale_)) {
            changed = true;
        }
        if (!natLfeActive && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled | ImGuiHoveredFlags_DelayShort)) {
            DolbyTooltip(isWorkshop ? "创意工坊模式下由脚本控制" : "接入原生 5.1/7.1 多声道音频时生效", dpiScale_);
        }
        ImGui::PopFont();
        if (!natLfeActive) ImGui::EndDisabled();
    }

    ImGui::Dummy(ImVec2(0, dp(10)));
    advSlider("输出音量微调",
              "全局总音量微调，独立于 EQ Preamp（双击归零）",
              &config_.params.userTrimDb, -12.0f, 6.0f, 0.0f, "%+.1f dB", false, false);

    if (isHt) {
        const bool lfeTrimActive = isWorkshop || (!isNative && config_.params.bassBypassEnabled);
        if (!lfeTrimActive) ImGui::BeginDisabled();
        ImGui::PushFont(fonts_.regular, typo::kControl);
        if (DolbyToggle("##lfe_trim", &config_.params.lfeTrimMinus10Db,
                        "HDMI 功放 LFE -10 dB 校准：已开", "HDMI 功放 LFE -10 dB 校准：已关", dpiScale_)) {
            changed = true;
        }
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled | ImGuiHoveredFlags_DelayShort)) {
            DolbyTooltip(lfeTrimActive ? "适配按 +10 dB 解码 LFE 声道的 AV 功放"
                                       : "仅在家庭影院 2.0 上混或创意工坊模式下生效", dpiScale_);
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

    const auto& tel = audioCtrl_.telemetry();
    const auto st = static_cast<BridgeState>(tel.state.load(std::memory_order_relaxed));
    const float innerW = ImGui::GetContentRegionAvail().x;

    ImGui::PushFont(fonts_.bold ? fonts_.bold : fonts_.regular, typo::kCardTitleDiag);
    ImGui::Text("音频状态与诊断");
    ImGui::PopFont();
    ImGui::Dummy(ImVec2(0, dp(10)));

    auto diagRow = [&](const char* k, const std::string& v, ImVec4 vc) {
        ImGui::PushFont(fonts_.regular, typo::kAction);
        ImGui::TextDisabled("%s", k);
        const float keyW = ImGui::CalcTextSize(k).x;
        ImGui::PopFont();
        ImGui::SameLine();
        ImGui::PushFont(fonts_.mono ? fonts_.mono : fonts_.regular, typo::kBody);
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
    const bool exclNow = (tel.exclusiveActive.load(std::memory_order_relaxed) != 0);
    const auto outFmtNow = static_cast<BridgeOutputFormat>(tel.activeOutputFormat.load(std::memory_order_relaxed));
    const char* fmtTag = (outFmtNow == BridgeOutputFormat::Int32)       ? "32b"
                       : (outFmtNow == BridgeOutputFormat::Int24In32)   ? "24/32b"
                       : (outFmtNow == BridgeOutputFormat::Int24Packed) ? "24b"
                       : (outFmtNow == BridgeOutputFormat::Int16)       ? "16b"
                                                                        : "F32";
    diagRow("物理输出", uiSnap_.preflight.preferredPhysicalName + " (" + std::to_string(tel.renderChannels.load()) + "ch " +
            (exclNow ? (std::string("独占 ") + fmtTag + ")") : (tel.renderRawMode.load() ? "RAW)" : ")")),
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
        std::snprintf(buf, sizeof(buf), "+%d 帧 (+%.1f ms 自动防欠载)", backoffF, backoffF / 48.0f);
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

    ImGui::Dummy(ImVec2(0, dp(16)));
    ImGui::PushFont(fonts_.regular, typo::kAction);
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

}  // namespace spatial
