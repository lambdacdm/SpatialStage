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

namespace {

void formatDevProtoStatus(const SpatialParams& p, const DevProtoEligibility& elig,
                          bool activeIsProto, bool baseModified,
                          char* shortBuf, size_t shortSz,
                          char* tipBuf, size_t tipSz,
                          ImU32& outDotCol, ImVec4& outTxtCol,
                          bool compact = false) noexcept {
    outDotCol = kColTextMuted;
    outTxtCol = ImVec4(0.62f, 0.69f, 0.80f, 1.0f);
    auto appendAngleCalTag = [](const SpatialParams& sp, char* buf, size_t sz) noexcept {
        const size_t cur = std::strlen(buf);
        if (cur >= sz - 1) return;
        const char* loudTag = (sp.devAngleEqLoud == 2) ? " · 等响全平" : (sp.devAngleEqLoud == 1 ? " · 等响50%" : "");
        const char* brTag   = (sp.devAngleEqBright == 1) ? " · 等亮50%" : "";
        if (loudTag[0] || brTag[0]) {
            std::snprintf(buf + cur, sz - cur, "%s%s", loudTag, brTag);
        }
    };
    switch (elig.reason) {
        case DevProtoReason::ActiveDirect14:
        case DevProtoReason::ActiveUpmixOnly:
            if (!activeIsProto && !baseModified) {
                outDotCol = kColCyan;
                outTxtCol = ImVec4(0.38f, 0.88f, 1.0f, 1.0f);
                std::snprintf(shortBuf, shortSz, compact ? "生效 · 现版原厂" : "生效 · 现版基线 (OBR 原厂)");
                std::snprintf(tipBuf, tipSz,
                              "当前生效：现版基线（OBR 3OA 逐比特生产版：提亮开 · 仰角 0.0° · 0.0 dB · γ=0.50 · 丝滑门限）\n全局按 Win+Alt+N（或窗口内按 F9）切换对比；下方参数可直接独立调节");
            } else if (!activeIsProto && baseModified) {
                outDotCol = kColAmber;
                outTxtCol = ImVec4(0.98f, 0.82f, 0.42f, 1.0f);
                if (compact) {
                    std::snprintf(shortBuf, shortSz, "基线已调 · +%.1fdB", p.devDirLiftDb);
                } else {
                    std::snprintf(shortBuf, shortSz, "基线已调 · %s · %.1f° · +%.1fdB",
                                  p.devObrBright ? "OBR亮" : "平直",
                                  p.devHeightAmount * 12.0f, p.devDirLiftDb);
                    appendAngleCalTag(p, shortBuf, shortSz);
                }
                std::snprintf(tipBuf, tipSz,
                              "当前生效：现版基线 OBR 3OA（已自定义参数）\n%s · 后置仰角 %.1f° · 外围增益 +%.1f dB · γ=%.2f · %s%s%s%s\n点击「重置默认」可恢复逐比特生产版",
                              p.devObrBright ? "OBR v2 提亮开" : "OBR v2 提亮关 (纯平直)",
                              p.devHeightAmount * 12.0f, p.devDirLiftDb, p.devGamma,
                              p.devSoftGs ? "丝滑门限" : "原版门限",
                              (p.devAngleEqLoud == 2) ? " · 等响全平" : (p.devAngleEqLoud == 1 ? " · 等响50%" : ""),
                              (p.devAngleEqBright == 1) ? " · 等亮50%" : "",
                              p.devAutoEqLoud ? " · 物理等响" : "");
            } else if (elig.direct14Active) {
                outDotCol = kColGreen;
                outTxtCol = ImVec4(0.32f, 0.90f, 0.66f, 1.0f);
                const char* tailTag = (p.roomProfile == RoomProfile::Direct || p.devRoomTailMode == 0)
                    ? "纯干"
                    : (p.devRoomTailMode == 1 ? "吸声室" : (p.devObrBright ? "亮墙" : "自然尾"));
                if (compact) {
                    std::snprintf(shortBuf, shortSz, "生效 · 14ch %s", tailTag);
                } else {
                    std::snprintf(shortBuf, shortSz, "生效 · 14ch %s · %s", tailTag, p.devObrBright ? "OBR亮" : "平直");
                    appendAngleCalTag(p, shortBuf, shortSz);
                }
                std::snprintf(tipBuf, tipSz,
                              "当前生效：14ch 官方 SADIE-II D1 KU100 高清直达（3D 球面 + ITD 解耦）+ %s · %s\n外围增益 +%.1f dB · 展开曲线 γ=%.2f · %s%s%s%s",
                              (p.roomProfile == RoomProfile::Direct || p.devRoomTailMode == 0) ? "纯干直达"
                                  : (p.devRoomTailMode == 1 ? "物理吸声室尾音 (Miki 50mm + ISO 9613-1)"
                                                            : (p.devObrBright ? "原版 OBR 亮墙尾音" : "原版自然房间尾音")),
                              p.devObrBright ? "OBR v2 干湿同步提亮开" : "OBR v2 干湿提亮全关 (平直)",
                              p.devDirLiftDb, p.devGamma,
                              p.devSoftGs ? "丝滑门限" : "原版门限",
                              (p.devAngleEqLoud == 2) ? " · 等响全平" : (p.devAngleEqLoud == 1 ? " · 等响50%" : ""),
                              (p.devAngleEqBright == 1) ? " · 等亮50%" : "",
                              p.devAutoEqLoud ? " · 物理等响" : "");
            } else {
                outDotCol = kColAmber;
                outTxtCol = ImVec4(0.98f, 0.82f, 0.42f, 1.0f);
                if (compact) {
                    std::snprintf(shortBuf, shortSz, "原型OBR · +%.1fdB", p.devDirLiftDb);
                } else {
                    std::snprintf(shortBuf, shortSz, "原型OBR · %s · %.1f° · +%.1fdB",
                                  p.devObrBright ? "OBR亮" : "平直",
                                  p.devHeightAmount * 12.0f, p.devDirLiftDb);
                    appendAngleCalTag(p, shortBuf, shortSz);
                }
                if (elig.direct14SkipReason && elig.direct14SkipReason[0] != '\0') {
                    std::snprintf(tipBuf, tipSz,
                                  "当前生效：OBR 3OA + 实验参数（%s · 仰角 %.1f° · +%.1f dB · γ=%.2f · %s%s%s）\n%s",
                                  p.devObrBright ? "提亮开" : "平直",
                                  p.devHeightAmount * 12.0f,
                                  p.devDirLiftDb, p.devGamma, p.devSoftGs ? "丝滑门限" : "原版门限",
                                  (p.devAngleEqLoud == 2) ? " · 等响全平" : (p.devAngleEqLoud == 1 ? " · 等响50%" : ""),
                                  (p.devAngleEqBright == 1) ? " · 等亮50%" : "",
                                  elig.direct14SkipReason);
                } else {
                    std::snprintf(tipBuf, tipSz,
                                  "当前生效：实验原型 OBR 3OA（%s · 仰角 %.1f° · +%.1f dB · γ=%.2f · %s%s%s）",
                                  p.devObrBright ? "提亮开" : "平直",
                                  p.devHeightAmount * 12.0f,
                                  p.devDirLiftDb, p.devGamma, p.devSoftGs ? "丝滑门限" : "原版门限",
                                  (p.devAngleEqLoud == 2) ? " · 等响全平" : (p.devAngleEqLoud == 1 ? " · 等响50%" : ""),
                                  (p.devAngleEqBright == 1) ? " · 等亮50%" : "");
                }
            }
            break;
        case DevProtoReason::InactiveNoSink:
            std::snprintf(shortBuf, shortSz, "未装虚拟声卡");
            std::snprintf(tipBuf, tipSz, "需先安装虚拟声卡并开启环绕声后才生效");
            break;
        case DevProtoReason::InactiveOff:
            std::snprintf(shortBuf, shortSz, "环绕已关闭");
            std::snprintf(tipBuf, tipSz, "当前处于原声直通，实验原型暂未生效");
            break;
        case DevProtoReason::InactiveHt:
            std::snprintf(shortBuf, shortSz, "家庭影院不生效");
            std::snprintf(tipBuf, tipSz, "物理 5.1/7.1 家庭影院模式跳过耳机双耳渲染与上混实验");
            break;
        case DevProtoReason::InactiveNative:
            std::snprintf(shortBuf, shortSz, "原生多声道不生效");
            std::snprintf(tipBuf, tipSz, "原生 5.1/7.1 直通跳过立体声上混与 14ch 实验原型");
            break;
        case DevProtoReason::InactiveWorkshop:
            std::snprintf(shortBuf, shortSz, "创意工坊不生效");
            std::snprintf(tipBuf, tipSz, "创意工坊使用独立脚本管线，不套用实验台参数");
            break;
        case DevProtoReason::InactiveEngine:
            std::snprintf(shortBuf, shortSz, "当前引擎不生效");
            std::snprintf(tipBuf, tipSz, "仅「虚拟全景声 / 虚拟 7.1」模式支持实验台参数");
            break;
        case DevProtoReason::InactiveDiscrete:
        default:
            std::snprintf(shortBuf, shortSz, "离散耳模不生效");
            std::snprintf(tipBuf, tipSz, "当前离散 7.1 耳模直通路径不使用默认 KU100 实验原型");
            break;
    }
}

}  // namespace

// =============================================================================
// LEFT SCENE SIDEBAR (5 COMPLETELY PEER ITEMS + COMPACT DEVELOPER A/B CARD)
// =============================================================================
void SpatialStageApp::renderDeveloperSidebarCard(float width, float availH, bool tightCard) {
    const float cardW = std::max(dp(120.0f), width - dp(17.0f));
    const float cardPadX = dp(8.0f);
    const float cardPadY = dp(tightCard ? 7.0f : 9.0f);
    const float cardH = std::max(dp(100.0f), availH);

    ImGui::SetCursorPosX(dp(8.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(cardPadX, cardPadY));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(dp(4.0f), dp(tightCard ? 3.0f : 5.0f)));
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(16.0f / 255.0f, 22.0f / 255.0f, 36.0f / 255.0f, 0.92f));
    const bool devProto = config_.devActiveIsProto;
    const bool baseModified = !config_.devBaseSlot.isExactFactoryBaseline();
    ImGui::PushStyleColor(ImGuiCol_Border, devProto
        ? ImVec4(52.0f / 255.0f, 211.0f / 255.0f, 153.0f / 255.0f, 0.50f)
        : (baseModified ? ImVec4(250.0f / 255.0f, 196.0f / 255.0f, 72.0f / 255.0f, 0.48f)
                        : ImVec4(38.0f / 255.0f, 216.0f / 255.0f, 246.0f / 255.0f, 0.36f)));
    ImGui::PushStyleVar(ImGuiStyleVar_ChildBorderSize, 1.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, dp(10.0f));

    ImGui::BeginChild("##dev_sidebar_card", ImVec2(cardW, cardH), ImGuiChildFlags_Borders,
                      ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    {
        ImDrawList* dl = ImGui::GetWindowDrawList();
        const float innerW = ImGui::GetContentRegionAvail().x;
        const float baseX = ImGui::GetCursorPosX();

        // 1. Pinned Header: ● 开发者模式  [F9]
        {
            const float hdrY = ImGui::GetCursorPosY();
            ImGui::PushFont(fonts_.bold ? fonts_.bold : fonts_.regular, typo::kCaption);
            const float hdrH = ImGui::GetTextLineHeight();
            const ImVec2 scr = ImGui::GetCursorScreenPos();
            dl->AddCircleFilled(ImVec2(scr.x + dp(4.0f), scr.y + hdrH * 0.5f), dp(3.5f),
                                devProto ? kColGreen : kColCyan, 12);
            ImGui::SetCursorPos(ImVec2(baseX + dp(11.0f), hdrY));
            ImGui::TextColored(ImVec4(0.95f, 0.97f, 1.0f, 1.0f), "开发者模式");
            ImGui::PopFont();

            ImGui::PushFont(fonts_.mono ? fonts_.mono : fonts_.regular, typo::kAxisTick);
            const char* f9Lbl = "W+A+N";
            const ImVec2 f9Ts = ImGui::CalcTextSize(f9Lbl);
            const float tagW = f9Ts.x + dp(8.0f);
            const float tagH = f9Ts.y + dp(2.0f);
            const ImVec2 tagP0(scr.x + innerW - tagW, scr.y + (hdrH - tagH) * 0.5f);
            dl->AddRectFilled(tagP0, ImVec2(tagP0.x + tagW, tagP0.y + tagH), IM_COL32(255, 255, 255, 20), dp(4.0f));
            dl->AddText(ImVec2(tagP0.x + dp(4.0f), tagP0.y + dp(1.0f)), kColTextSecondary, f9Lbl);
            ImGui::SetCursorPos(ImVec2(baseX + innerW - tagW, hdrY));
            ImGui::InvisibleButton("##dev_f9_tip", ImVec2(tagW, hdrH));
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
                DolbyTooltip("全局任意窗口按 Win+Alt+N（或窗口聚焦按 F9）弹窗切换 新版原型 / 旧版基线\n按 Ctrl+Shift+D 展开/收起开发者模式", dpiScale_);
            }
            ImGui::PopFont();
            ImGui::SetCursorPos(ImVec2(baseX, hdrY + hdrH + dp(tightCard ? 3.0f : 5.0f)));
        }

        const DevProtoEligibility elig = computeDevProtoUiEligibility();

        // 2. Scrollable inner items container: quick A/B + floating Lab launcher
        const float footerH = dp(tightCard ? 19.0f : 22.0f);
        const float itemsAvailH = std::max(dp(44.0f), ImGui::GetContentRegionAvail().y - footerH - dp(3.0f));
        ImGui::BeginChild("##dev_items", ImVec2(innerW, itemsAvailH), ImGuiChildFlags_None);
        {
            const float iw = ImGui::GetContentRegionAvail().x;
            const float ix = ImGui::GetCursorPosX();
            const float btnH = dp(tightCard ? 25.0f : 28.0f);
            ImDrawList* idl = ImGui::GetWindowDrawList();
            ImGui::PushFont(fonts_.bold ? fonts_.bold : fonts_.regular, typo::kCaptionTight);

            auto drawDevOptionBtn = [&](const char* lbl, const char* idSuf, bool selected, ImU32 accent) -> bool {
                ImGui::SetCursorPosX(ix);
                const ImVec2 btnScr = ImGui::GetCursorScreenPos();
                char fullId[64];
                std::snprintf(fullId, sizeof(fullId), "   %s%s", lbl, idSuf);
                const bool hit = DolbyOutlineButton(fullId, ImVec2(iw, btnH), dpiScale_, selected, accent);
                const ImVec2 dotC(btnScr.x + dp(13.0f), btnScr.y + btnH * 0.5f);
                if (selected) {
                    idl->AddCircleFilled(dotC, dp(3.5f), accent, 12);
                } else {
                    idl->AddCircle(dotC, dp(3.3f), kColTextMuted, 12, 1.2f);
                }
                return hit;
            };

            if (drawDevOptionBtn(baseModified ? "现版基线 · OBR*" : "现版基线 · OBR", "##dev_base",
                                 !devProto, baseModified ? kColAmber : kColCyan)) {
                setDevProtoEnabled(false, false);
            }
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
                DolbyTooltip(baseModified
                                 ? "现版基线 OBR 3OA（已自定义参数，打开实验台可随时调参或恢复原厂）"
                                 : "现版基线 OBR 3OA（当前为逐比特生产版，打开实验台可自由调节其参数）",
                             dpiScale_);
            }

            if (drawDevOptionBtn(config_.devProtoSlot.useDirect14 ? "实验原型 · 14ch" : "实验原型 · OBR",
                                 "##dev_proto", devProto, kColGreen)) {
                setDevProtoEnabled(true, false);
            }
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
                DolbyTooltip("实验原型独立参数槽（默认 14ch 官方 SADIE-II D1 KU100 + 物理尾音 + OBR v2 提亮，也可切 OBR 3OA 做双配置对比）", dpiScale_);
            }
            ImGui::PopFont();

            ImGui::Dummy(ImVec2(0, dp(tightCard ? 2.0f : 4.0f)));
            ImGui::PushFont(fonts_.regular, typo::kCaptionTight);
            ImGui::SetCursorPosX(ix);
            const char* labBtnLbl = devLabWindowOpen_ ? "收起实验台##dev_lab_tog" : "实验台参数...##dev_lab_tog";
            if (DolbyOutlineButton(labBtnLbl, ImVec2(iw, dp(tightCard ? 24.0f : 27.0f)), dpiScale_,
                                   devLabWindowOpen_, devProto ? kColGreen : kColCyan)) {
                devLabWindowOpen_ = !devLabWindowOpen_;
                if (devLabWindowOpen_) {
                    engine_.prepareDevPrototype();
                } else {
                    devLabWindowFocused_ = false;
                }
            }
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
                DolbyTooltip("打开可拖动浮窗：调节直达渲染器、房间尾音、角度等响/等亮、外围增益与展开曲线 γ", dpiScale_);
            }
            ImGui::PopFont();
        }
        ImGui::EndChild();

        // 3. Pinned bottom honest active/inactive status strip
        ImDrawList* cdl = ImGui::GetWindowDrawList();
        const ImVec2 sepP = ImGui::GetCursorScreenPos();
        cdl->AddLine(ImVec2(sepP.x, sepP.y), ImVec2(sepP.x + innerW, sepP.y), kColHairline, 1.0f);
        ImGui::Dummy(ImVec2(0, dp(2.0f)));

        char shortSt[64];
        char fullTip[256];
        ImU32 dotCol = kColTextMuted;
        ImVec4 txtCol(0.62f, 0.69f, 0.80f, 1.0f);
        formatDevProtoStatus(config_.params, elig, devProto, baseModified,
                             shortSt, sizeof(shortSt), fullTip, sizeof(fullTip),
                             dotCol, txtCol, /*compact=*/true);

        ImGui::PushFont(fonts_.regular, typo::kAxisTick);
        const float stY = ImGui::GetCursorPosY();
        const float stH = ImGui::GetTextLineHeight();
        const ImVec2 stScr = ImGui::GetCursorScreenPos();
        cdl->AddCircleFilled(ImVec2(stScr.x + dp(4.0f), stScr.y + stH * 0.5f), dp(3.0f), dotCol, 10);
        const std::string dispSt = TruncateUtf8ToWidth(shortSt, std::max(dp(40.0f), innerW - dp(12.0f)));
        ImGui::SetCursorPos(ImVec2(baseX + dp(11.0f), stY));
        ImGui::TextColored(txtCol, "%s", dispSt.c_str());
        ImGui::SetCursorPos(ImVec2(baseX, stY));
        ImGui::InvisibleButton("##dev_st_tip", ImVec2(innerW, stH));
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
            DolbyTooltip(fullTip, dpiScale_);
        }
        ImGui::PopFont();
    }
    ImGui::EndChild();
    ImGui::PopStyleVar(4);
    ImGui::PopStyleColor(2);
}

// =============================================================================
// FLOATING DEVELOPER PROTOTYPE LAB WINDOW (RENDERED AFTER ##SpatialStageRoot!)
// =============================================================================
void SpatialStageApp::renderDeveloperLabWindow(float rootW, float rootH) {
    if (!config_.developerModeEnabled || !devLabWindowOpen_ ||
        earUi_.wizardOpen || earUi_.openWizardRequested) {
        devLabWindowFocused_ = false;
        return;
    }

    auto& p = config_.params;
    const bool devProto = config_.devActiveIsProto;
    const bool baseModified = !config_.devBaseSlot.isExactFactoryBaseline();
    DevLabSlotConfig& slot = devProto ? config_.devProtoSlot : config_.devBaseSlot;
    const DevProtoEligibility elig = computeDevProtoUiEligibility();
    const ImU32 activeAccent = devProto ? kColGreen : (baseModified ? kColAmber : kColCyan);

    const float labW = dp(348.0f);
    const float desiredH = dp(630.0f);
    const float labH = std::min(desiredH, std::max(dp(340.0f), rootH - dp(56.0f)));

    if (!devLabPosInited_) {
        const float defX = std::max(12.0f, (rootW / dpiScale_) - 348.0f - 22.0f);
        const float defY = std::min(118.0f, std::max(60.0f, (rootH / dpiScale_) - (labH / dpiScale_) - 12.0f));
        devLabPosDp_ = ImVec2(defX, defY);
        devLabPosInited_ = true;
    }
    const float minPosPx = dp(12.0f);
    const float maxPosX = std::max(minPosPx, rootW - labW - dp(12.0f));
    const float maxPosY = std::max(minPosPx, rootH - labH - dp(12.0f));
    ImVec2 posPx(std::clamp(std::round(devLabPosDp_.x * dpiScale_), minPosPx, maxPosX),
                 std::clamp(std::round(devLabPosDp_.y * dpiScale_), minPosPx, maxPosY));
    devLabPosDp_ = ImVec2(posPx.x / dpiScale_, posPx.y / dpiScale_);

    ImGui::SetNextWindowPos(posPx, ImGuiCond_Always);
    ImGui::SetNextWindowSize(ImVec2(labW, labH), ImGuiCond_Always);

    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, dp(12.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 1.25f);
    ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(13.0f / 255.0f, 18.0f / 255.0f, 30.0f / 255.0f, 0.97f));
    ImGui::PushStyleColor(ImGuiCol_Border, devProto
        ? ImVec4(52.0f / 255.0f, 211.0f / 255.0f, 153.0f / 255.0f, 0.56f)
        : (baseModified ? ImVec4(250.0f / 255.0f, 196.0f / 255.0f, 72.0f / 255.0f, 0.52f)
                        : ImVec4(38.0f / 255.0f, 216.0f / 255.0f, 246.0f / 255.0f, 0.45f)));

    const ImGuiWindowFlags labFlags = ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
                                      ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoMove |
                                      ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoScrollbar |
                                      ImGuiWindowFlags_NoScrollWithMouse;

    bool winOpen = ImGui::Begin("##DeveloperLabWindow", nullptr, labFlags);
    devLabWindowFocused_ = winOpen && ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows);

    if (winOpen) {
        ImDrawList* dl = ImGui::GetWindowDrawList();
        const ImVec2 winP0 = ImGui::GetWindowPos();
        const float padX = dp(14.0f);
        const float innerW = labW - padX * 2.0f;

        // ---- 1. PINNED HEADER WITH CUSTOM DRAG HANDLE ----
        const float hdrH = dp(42.0f);
        dl->AddRectFilled(winP0, ImVec2(winP0.x + labW, winP0.y + hdrH),
                          IM_COL32(20, 27, 44, 240), dp(12.0f), ImDrawFlags_RoundCornersTop);
        dl->AddLine(ImVec2(winP0.x, winP0.y + hdrH), ImVec2(winP0.x + labW, winP0.y + hdrH), kColHairlineMid, 1.0f);

        const float closeSz = dp(26.0f);
        const float dragW = labW - closeSz - dp(18.0f);
        ImGui::SetCursorPos(ImVec2(0.0f, 0.0f));
        ImGui::InvisibleButton("##dev_lab_drag", ImVec2(dragW, hdrH));
        if (ImGui::IsItemActive() && ImGui::IsMouseDragging(ImGuiMouseButton_Left, 0.0f)) {
            const ImVec2 delta = ImGui::GetIO().MouseDelta;
            devLabPosDp_.x += delta.x / dpiScale_;
            devLabPosDp_.y += delta.y / dpiScale_;
        }
        if (ImGui::IsItemHovered()) {
            ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeAll);
        }

        const float hdrCy = winP0.y + hdrH * 0.5f;
        dl->AddCircleFilled(ImVec2(winP0.x + padX + dp(4.0f), hdrCy), dp(4.0f),
                            activeAccent, 14);
        ImGui::PushFont(fonts_.bold ? fonts_.bold : fonts_.regular, typo::kControlStrong);
        const char* titleTxt = "开发者实验台";
        const ImVec2 titleTs = ImGui::CalcTextSize(titleTxt);
        dl->AddText(ImVec2(winP0.x + padX + dp(14.0f), hdrCy - titleTs.y * 0.5f), kColTextPrimary, titleTxt);
        ImGui::PopFont();

        ImGui::PushFont(fonts_.mono ? fonts_.mono : fonts_.regular, typo::kAxisTick);
        const char* f9Txt = "Win+Alt+N";
        const ImVec2 f9Ts = ImGui::CalcTextSize(f9Txt);
        const float f9W = f9Ts.x + dp(10.0f);
        const float f9H = f9Ts.y + dp(4.0f);
        const ImVec2 f9P0(winP0.x + labW - closeSz - dp(18.0f) - f9W, hdrCy - f9H * 0.5f);
        dl->AddRectFilled(f9P0, ImVec2(f9P0.x + f9W, f9P0.y + f9H), IM_COL32(255, 255, 255, 18), dp(4.5f));
        dl->AddText(ImVec2(f9P0.x + dp(5.0f), f9P0.y + dp(2.0f)), kColTextSecondary, f9Txt);
        ImGui::PopFont();

        ImGui::SetCursorPos(ImVec2(labW - closeSz - dp(10.0f), (hdrH - closeSz) * 0.5f));
        if (DolbyIconButton("##dev_lab_close", VectorIcon::CloseX, ImVec2(closeSz, closeSz), dpiScale_)) {
            devLabWindowOpen_ = false;
            devLabWindowFocused_ = false;
        }
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
            DolbyTooltip("收起实验台（保持当前对比状态）", dpiScale_);
        }

        // ---- 2. PINNED MASTER A/B BAR ----
        const float abTopY = hdrH + dp(10.0f);
        const float abBtnH = dp(32.0f);
        const float abGap = dp(8.0f);
        const float abBtnW = std::floor((innerW - abGap) * 0.5f);

        auto drawAbBtn = [&](float x, const char* lbl, const char* idSuf, bool selected, ImU32 accent) -> bool {
            ImGui::SetCursorPos(ImVec2(x, abTopY));
            const ImVec2 scr = ImGui::GetCursorScreenPos();
            char fullId[64];
            std::snprintf(fullId, sizeof(fullId), "   %s%s", lbl, idSuf);
            const bool hit = DolbyOutlineButton(fullId, ImVec2(abBtnW, abBtnH), dpiScale_, selected, accent);
            const ImVec2 dotC(scr.x + dp(14.0f), scr.y + abBtnH * 0.5f);
            if (selected) dl->AddCircleFilled(dotC, dp(3.8f), accent, 12);
            else          dl->AddCircle(dotC, dp(3.5f), kColTextMuted, 12, 1.2f);
            return hit;
        };

        ImGui::PushFont(fonts_.bold ? fonts_.bold : fonts_.regular, typo::kCaption);
        if (drawAbBtn(padX, baseModified ? "现版基线 (OBR*)" : "现版基线 (OBR)", "##lab_base",
                      !devProto, baseModified ? kColAmber : kColCyan)) {
            setDevProtoEnabled(false, false);
        }
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
            DolbyTooltip("A 槽 · 现版基线 (OBR 3OA)：所有适用参数（提亮、仰角、外围增益、γ、SoftGS）均可独立自由调节\n点「重置默认」可一键恢复逐比特原厂值 (Win+Alt+N / F9)", dpiScale_);
        }
        if (drawAbBtn(padX + abBtnW + abGap, "实验原型", "##lab_proto", devProto, kColGreen)) {
            setDevProtoEnabled(true, false);
        }
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
            DolbyTooltip("B 槽 · 实验原型：独立参数槽，与 A 槽即时无爆音 A/B 对比 (Win+Alt+N / F9)", dpiScale_);
        }
        ImGui::PopFont();

        const float abRow2Y = abTopY + abBtnH + dp(7.0f);
        const float abRow2H = dp(28.0f);
        ImGui::PushFont(fonts_.regular, typo::kCaption);
        const float eqTxtH = ImGui::GetTextLineHeight();
        ImGui::SetCursorPos(ImVec2(padX, abRow2Y + (abRow2H - eqTxtH) * 0.5f));
        ImGui::TextColored(ImVec4(0.78f, 0.85f, 0.95f, 1.0f), "等响对比");
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
            DolbyTooltip("开启：切到实验原型时自动对齐整体响度，避免响度差误导听感判断\n关闭：直接对比原始未补电平", dpiScale_);
        }
        const float eqLblW = ImGui::CalcTextSize("等响对比").x;
        ImGui::SetCursorPos(ImVec2(padX + eqLblW + dp(10.0f), abRow2Y));
        if (DolbyToggle("##lab_autoeq", &p.devAutoEqLoud, "", "", dpiScale_)) {
            pushDevLabParams(false);
        }

        const float rstW = dp(76.0f);
        const float rstH = dp(26.0f);
        ImGui::SetCursorPos(ImVec2(padX + innerW - rstW, abRow2Y + (abRow2H - rstH) * 0.5f));
        if (DolbyOutlineButton("重置默认##lab_rst", ImVec2(rstW, rstH), dpiScale_)) {
            resetDevLabToDefaults();
        }
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
            DolbyTooltip(devProto
                             ? "恢复当前「实验原型」槽位至第一性原理默认参数（不影响现版基线槽位）"
                             : "恢复当前「现版基线 (OBR)」槽位至逐比特生产版原厂参数（0.0 dB · 提亮开 · 仰角 0.0° · γ=0.50 · 丝滑门限）",
                         dpiScale_);
        }
        ImGui::PopFont();

        const float bodyTopY = abRow2Y + abRow2H + dp(8.0f);
        dl->AddLine(ImVec2(winP0.x + padX, winP0.y + bodyTopY),
                    ImVec2(winP0.x + labW - padX, winP0.y + bodyTopY), kColHairline, 1.0f);

        // ---- 3. MIDDLE SCROLLABLE BODY (SECTIONS ①..④) ----
        const float stBarH = dp(32.0f);
        const float bodyH = std::max(dp(120.0f), labH - bodyTopY - stBarH - dp(2.0f));
        ImGui::SetCursorPos(ImVec2(0.0f, bodyTopY + dp(2.0f)));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(padX, dp(8.0f)));
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(dp(6.0f), dp(5.0f)));
        ImGui::BeginChild("##dev_lab_body", ImVec2(labW, bodyH), ImGuiChildFlags_AlwaysUseWindowPadding);
        {
            const float bw = ImGui::GetContentRegionAvail().x;
            const float bx = ImGui::GetCursorPosX();
            bool editedAcoustic = false;

            auto drawSecHdr = [&](const char* numTxt, const char* secTitle) {
                ImGui::SetCursorPosX(bx);
                ImGui::PushFont(fonts_.bold ? fonts_.bold : fonts_.regular, typo::kCaption);
                ImGui::TextColored(ImVec4(0.36f, 0.85f, 0.96f, 0.95f), "%s", numTxt);
                ImGui::SameLine(0.0f, dp(6.0f));
                ImGui::TextColored(ImVec4(0.84f, 0.90f, 0.97f, 1.0f), "%s", secTitle);
                ImGui::PopFont();
            };

            const bool direct14CanRun = elig.direct14Eligible;
            const bool direct14Selected = devProto && slot.useDirect14;
            const float segH = dp(28.0f);

            // Section ①: Direct Renderer
            drawSecHdr("01", devProto ? "直达渲染器（实验原型）" : "直达渲染器（现版基线 · OBR）");
            {
                int renIdx = direct14Selected ? 1 : 0;
                const char* renLabels[2] = { "OBR 3OA (现版)", "14ch 高清直达" };
                ImGui::SetCursorPosX(bx);
                ImGui::PushFont(fonts_.regular, typo::kCaptionTight);
                if (!devProto) ImGui::BeginDisabled();
                if (DolbySegmented("##lab_ren", renLabels, 2, &renIdx, bw, segH, dpiScale_,
                                   nullptr, nullptr, activeAccent)) {
                    slot.useDirect14 = (renIdx == 1);
                    editedAcoustic = true;
                }
                if (!devProto) ImGui::EndDisabled();
                if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled | ImGuiHoveredFlags_DelayShort)) {
                    if (!devProto) {
                        DolbyTooltip("现版基线槽位固定使用 OBR 3OA，下方「角度等响 / 角度等亮 / OBR 提亮 / 后置仰角 / 上混分离调音」全部可直接自由调节\n如需切换 14ch，请点上方「实验原型」",
                                     dpiScale_);
                    } else {
                        DolbyTooltip("OBR 3OA：走原版 3 阶球谐耳模（支持独立调角度校准、提亮、仰角与上混参数，方便与 A 槽做双 OBR 对比）\n"
                                     "14ch 高清直达：绕过 3OA 空间糊化，用全分辨率 SADIE-II D1 KU100 直接渲染 7 个点声源",
                                     dpiScale_);
                    }
                }
                ImGui::PopFont();

                if (direct14Selected && !direct14CanRun && elig.direct14SkipReason && elig.direct14SkipReason[0] != '\0') {
                    ImGui::SetCursorPosX(bx);
                    ImGui::PushFont(fonts_.regular, typo::kAxisTick);
                    DrawWrappedTextUtf8(elig.direct14SkipReason, bw, ImVec4(0.98f, 0.78f, 0.34f, 0.95f), dp(1.5f));
                    ImGui::PopFont();
                }
            }

            ImGui::Dummy(ImVec2(0.0f, dp(2.0f)));

            // Section ②: Room Tail (14ch + Ambient only)
            const bool tailEnabled = direct14Selected && direct14CanRun && (p.roomProfile == RoomProfile::Ambient);
            drawSecHdr("02", "房间尾音（仅 14ch 听音室）");
            {
                int tailIdx = std::clamp(slot.roomTailMode, 0, 2);
                const char* tailLabels[3] = { "纯干", "物理吸声室", "原版亮墙" };
                ImGui::SetCursorPosX(bx);
                ImGui::PushFont(fonts_.regular, typo::kCaptionTight);
                if (!tailEnabled) ImGui::BeginDisabled();
                if (DolbySegmented("##lab_tail", tailLabels, 3, &tailIdx, bw, segH, dpiScale_,
                                   nullptr, nullptr, activeAccent)) {
                    slot.roomTailMode = tailIdx;
                    editedAcoustic = true;
                }
                if (!tailEnabled) ImGui::EndDisabled();
                if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled | ImGuiHoveredFlags_DelayShort)) {
                    if (!tailEnabled) {
                        DolbyTooltip(p.roomProfile != RoomProfile::Ambient
                                         ? "当前处于「纯干监听」或非标准听音室，房间尾音已自动关闭"
                                         : "仅 14ch 高清直达支持独立切换房间尾音（现版 OBR 使用内置固定房间）",
                                     dpiScale_);
                    } else {
                        DolbyTooltip("纯干：零房间反射，极限清晰与左右分离\n"
                                     "物理吸声室：基于未提亮自然尾音，按 Miki(1990) 50mm 吸音棉 + ISO 9613-1 空气衰减做物理时频衰减\n"
                                     "原版亮墙（默认）：与「OBR 提亮」干湿同步——开则含 7.6 kHz +1.8 dB 漫射提亮，关则切为纯自然无提亮尾音",
                                     dpiScale_);
                    }
                }
                ImGui::PopFont();
            }

            ImGui::Dummy(ImVec2(0.0f, dp(2.0f)));

            // Section ③: Acoustic Calibration, OBR Brightening & OBR Rear Elevation
            const bool angleCalEnabled = elig.angleCalEligible;
            const bool obrBrightEnabled = elig.obrFlatEligible;
            const bool obrHeightEnabled = !direct14Selected && elig.upmixEligible &&
                                          (p.engineMode == EngineMode::WideStage3OA) &&
                                          (p.stretchMaxDeg > 90.0f);
            drawSecHdr("03", "声学校准、提亮与仰角");
            {
                const float lblColW = dp(62.0f);
                const float ctrlW = std::max(dp(160.0f), bw - lblColW - dp(6.0f));
                const float rowH = dp(26.0f);
                ImGui::PushFont(fonts_.regular, typo::kCaptionTight);

                // Row A: 角度等响 (UNIFIED ON BOTH OBR 3OA/7.1 AND 14ch!)
                if (!angleCalEnabled) ImGui::BeginDisabled();
                const float yA = ImGui::GetCursorPosY();
                ImGui::SetCursorPos(ImVec2(bx, yA + (rowH - ImGui::GetTextLineHeight()) * 0.5f));
                ImGui::TextColored(ImVec4(0.76f, 0.83f, 0.93f, 1.0f), "角度等响");
                ImGui::SetCursorPos(ImVec2(bx + lblColW + dp(6.0f), yA));
                int eqLoudIdx = std::clamp(slot.angleEqLoud, 0, 2);
                const char* eqLoudLabels[3] = { "关", "适中 50%", "全平" };
                if (DolbySegmented("##lab_ang_loud", eqLoudLabels, 3, &eqLoudIdx, ctrlW, rowH, dpiScale_,
                                   nullptr, nullptr, activeAccent)) {
                    slot.angleEqLoud = eqLoudIdx;
                    editedAcoustic = true;
                }
                if (!angleCalEnabled) ImGui::EndDisabled();
                if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled | ImGuiHoveredFlags_DelayShort)) {
                    DolbyTooltip(angleCalEnabled
                                     ? "OBR 与 14ch 均可独立调节：\n• 关（默认 · 纯物理原味）：保留真实 KU100 耳廓天然方位响度，不做人工抹平\n• 适中 50% / 全平：按真实 BS.1770 响度矩阵解析压平各方位响度差"
                                     : "仅默认 KU100 标准听音室 / 干室 / 混响大厅支持逐角度等响调节",
                                 dpiScale_);
                }

                // Row B: 角度等亮 (UNIFIED ON BOTH OBR 3OA/7.1 AND 14ch!)
                if (!angleCalEnabled) ImGui::BeginDisabled();
                const float yB = ImGui::GetCursorPosY();
                ImGui::SetCursorPos(ImVec2(bx, yB + (rowH - ImGui::GetTextLineHeight()) * 0.5f));
                ImGui::TextColored(ImVec4(0.76f, 0.83f, 0.93f, 1.0f), "角度等亮");
                ImGui::SetCursorPos(ImVec2(bx + lblColW + dp(6.0f), yB));
                int eqBrIdx = std::clamp(slot.angleEqBright, 0, 1);
                const char* eqBrLabels[2] = { "关", "适中 50%" };
                if (DolbySegmented("##lab_ang_bright", eqBrLabels, 2, &eqBrIdx, ctrlW, rowH, dpiScale_,
                                   nullptr, nullptr, activeAccent)) {
                    slot.angleEqBright = eqBrIdx;
                    editedAcoustic = true;
                }
                if (!angleCalEnabled) ImGui::EndDisabled();
                if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled | ImGuiHoveredFlags_DelayShort)) {
                    DolbyTooltip(angleCalEnabled
                                     ? "OBR 与 14ch 均可独立调节：\n• 关（默认 · 纯物理原味）：保留真实后方耳廓前后定位阴影（1~5 kHz 遮挡）\n• 适中 50%：对后方（>90°）补回一半 2.6 kHz 耳廓遮挡亮度"
                                     : "仅默认 KU100 标准听音室 / 干室 / 混响大厅支持后方角度等亮调节",
                                 dpiScale_);
                }

                // Row C: OBR v2 官方高频提亮 (WORKS ON BOTH OBR 3OA AND 14ch!!)
                if (!obrBrightEnabled) ImGui::BeginDisabled();
                const float yC = ImGui::GetCursorPosY();
                ImGui::SetCursorPos(ImVec2(bx, yC + (rowH - ImGui::GetTextLineHeight()) * 0.5f));
                ImGui::TextColored(ImVec4(0.76f, 0.83f, 0.93f, 1.0f), "OBR 提亮");
                ImGui::SetCursorPos(ImVec2(bx + lblColW + dp(6.0f), yC));
                int obrBrIdx = slot.obrBright ? 1 : 0;
                const char* obrBrLabels[2] = { "关 (平直)", "开 (+1.5 dB)" };
                if (DolbySegmented("##lab_obr_bright", obrBrLabels, 2, &obrBrIdx, ctrlW, rowH, dpiScale_,
                                   nullptr, nullptr, activeAccent)) {
                    slot.obrBright = (obrBrIdx == 1);
                    editedAcoustic = true;
                }
                if (!obrBrightEnabled) ImGui::EndDisabled();
                if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled | ImGuiHoveredFlags_DelayShort)) {
                    DolbyTooltip(obrBrightEnabled
                                     ? "现版 OBR 与 14ch 均可独立无损开关 OBR v2 官方提亮：\n"
                                       "• 开（默认）：直达 5.5 kHz +1.5 dB 高架 + 漫射尾音 7.6 kHz +1.8 dB 提亮\n"
                                       "• 关（平直）：经精确代数逆滤波同步撤销干湿全部提亮，纯平直参考听感"
                                     : "仅默认 KU100 标准听音室 / 纯干档支持无损开关 OBR 提亮",
                                 dpiScale_);
                }

                ImGui::PopFont();

                // Row D: OBR 3OA Rear Elevation Slider (0.0..12.0 deg, default 2.4 deg; 0.0 deg saves ~9-20% CPU!)
                {
                    if (!obrHeightEnabled) ImGui::BeginDisabled();
                    const float yD = ImGui::GetCursorPosY();
                    ImGui::PushFont(fonts_.regular, typo::kCaptionTight);
                    ImGui::SetCursorPos(ImVec2(bx, yD));
                    ImGui::TextColored(ImVec4(0.78f, 0.85f, 0.94f, 1.0f), "后置仰角 (OBR)");
                    ImGui::PopFont();

                    const float degVal = std::clamp(slot.heightAmount, 0.0f, 1.0f) * 12.0f;
                    char degTxt[32];
                    if (degVal < 0.05f) {
                        std::snprintf(degTxt, sizeof(degTxt), "0.0° (默认 · 纯水平)");
                    } else {
                        std::snprintf(degTxt, sizeof(degTxt), "%.1f°", degVal);
                    }
                    ImGui::PushFont(fonts_.mono ? fonts_.mono : fonts_.regular, typo::kCaptionTight);
                    const float vw = ImGui::CalcTextSize(degTxt).x;
                    ImGui::SetCursorPos(ImVec2(bx + bw - vw, yD));
                    ImGui::TextColored(obrHeightEnabled
                                           ? (devProto ? ImVec4(0.32f, 0.90f, 0.66f, 1.0f)
                                                       : (baseModified ? ImVec4(0.98f, 0.82f, 0.42f, 1.0f)
                                                                       : ImVec4(0.38f, 0.88f, 1.0f, 1.0f)))
                                           : ImVec4(0.55f, 0.62f, 0.72f, 1.0f),
                                       "%s", degTxt);
                    ImGui::PopFont();

                    ImGui::SetCursorPosX(bx);
                    float htDeg = degVal;
                    if (DolbyHSlider("##lab_height", bw, &htDeg, 0.0f, 12.0f, 0.0f, dpiScale_)) {
                        // Snap to 0.6 deg steps (0.05 heightAmount -> exact 0.0°, 2.4°, 6.0°, 12.0°!)
                        slot.heightAmount = std::clamp(std::round(htDeg / 0.6f) * 0.05f, 0.0f, 1.0f);
                        editedAcoustic = true;
                    }
                    if (!obrHeightEnabled) ImGui::EndDisabled();
                    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled | ImGuiHoveredFlags_DelayShort)) {
                        DolbyTooltip(obrHeightEnabled
                                         ? "OBR 3OA 后置声道仰角（默认 0.0° 纯水平，自动跳过 5 个垂直球谐通道省 ~9%~20% CPU）\n"
                                           "可手动拉回 2.4° (height=0.20) 对比旧版听感与占用\n"
                                           "右键或双击滑块恢复默认 0.0°"
                                         : (direct14Selected
                                                ? "14ch 高清直达固定在水平面 (0°)，切至 OBR 3OA 时可调节后置仰角"
                                                : "仅在虚拟全景声且声场宽度 > 90°（含后置声道）时生效"),
                                     dpiScale_);
                    }
                }
            }

            ImGui::Dummy(ImVec2(0.0f, dp(2.0f)));

            // Section ④: Upmix Separation Tuning (ENABLED ON BOTH BASELINE OBR AND PROTOTYPE!)
            drawSecHdr("04", "上混分离调音（Upmix）");
            {
                const ImVec4 valCol = devProto
                    ? ImVec4(0.32f, 0.90f, 0.66f, 1.0f)
                    : (baseModified ? ImVec4(0.98f, 0.82f, 0.42f, 1.0f)
                                    : ImVec4(0.38f, 0.88f, 1.0f, 1.0f));
                // Slider A: 外围指向增益 [0.0, 2.0] dB (Baseline default +2.0 dB, Prototype default 0.0 dB)
                {
                    const float y0 = ImGui::GetCursorPosY();
                    ImGui::PushFont(fonts_.regular, typo::kCaptionTight);
                    ImGui::SetCursorPos(ImVec2(bx, y0));
                    ImGui::TextColored(ImVec4(0.78f, 0.85f, 0.94f, 1.0f), "外围指向增益");
                    ImGui::PopFont();

                    char valTxt[24];
                    std::snprintf(valTxt, sizeof(valTxt), "+%.1f dB", slot.dirLiftDb);
                    ImGui::PushFont(fonts_.mono ? fonts_.mono : fonts_.regular, typo::kCaptionTight);
                    const float vw = ImGui::CalcTextSize(valTxt).x;
                    ImGui::SetCursorPos(ImVec2(bx + bw - vw, y0));
                    ImGui::TextColored(valCol, "%s", valTxt);
                    ImGui::PopFont();

                    ImGui::SetCursorPosX(bx);
                    float liftVal = std::clamp(slot.dirLiftDb, 0.0f, 2.0f);
                    if (DolbyHSlider("##lab_dirlift", bw, &liftVal, 0.0f, 2.0f, 0.0f, dpiScale_)) {
                        slot.dirLiftDb = std::round(liftVal * 10.0f) * 0.1f;
                        editedAcoustic = true;
                    }
                    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
                        DolbyTooltip("第一性原理默认 0.0 dB（零人工外围抬升，音色更忠实；可拉至 +2.0 dB 对比旧版）\n右键或双击滑块恢复默认 0.0 dB",
                                     dpiScale_);
                    }
                }

                // Slider B: 展开曲线 γ [0.00, 1.50] (default 0.50)
                {
                    const float y0 = ImGui::GetCursorPosY();
                    ImGui::PushFont(fonts_.regular, typo::kCaptionTight);
                    ImGui::SetCursorPos(ImVec2(bx, y0));
                    ImGui::TextColored(ImVec4(0.78f, 0.85f, 0.94f, 1.0f), "展开曲线 γ（默认 0.50）");
                    ImGui::PopFont();

                    char valTxt[24];
                    std::snprintf(valTxt, sizeof(valTxt), "%.2f", slot.gamma);
                    ImGui::PushFont(fonts_.mono ? fonts_.mono : fonts_.regular, typo::kCaptionTight);
                    const float vw = ImGui::CalcTextSize(valTxt).x;
                    ImGui::SetCursorPos(ImVec2(bx + bw - vw, y0));
                    ImGui::TextColored(valCol, "%s", valTxt);
                    ImGui::PopFont();

                    ImGui::SetCursorPosX(bx);
                    float gamVal = std::clamp(slot.gamma, 0.0f, 1.5f);
                    if (DolbyHSlider("##lab_gamma", bw, &gamVal, 0.0f, 1.5f, 0.50f, dpiScale_)) {
                        slot.gamma = std::round(gamVal * 20.0f) * 0.05f;
                        editedAcoustic = true;
                    }
                    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
                        DolbyTooltip("控制轻微偏置声像从中央剥离的速度（现版 OBR 与实验原型独立记忆，不改写场景配置）：\n"
                                     "• 0.50（推荐）：能量守恒二次剥离 (r²)，中置稳固且无中偏鼓包\n"
                                     "• 0.00：纯线性剥离，分离度最极端但微偏人声容易拉裂\n"
                                     "右键或双击滑块恢复 0.50",
                                     dpiScale_);
                    }
                }

                // Row C: SoftGS toggle
                {
                    const float y0 = ImGui::GetCursorPosY();
                    const float togH = std::round(28.0f * dpiScale_);
                    const float togW = CalcDolbyToggleWidth("", "", dpiScale_);
                    ImGui::PushFont(fonts_.regular, typo::kCaptionTight);
                    ImGui::SetCursorPos(ImVec2(bx, y0 + std::max(0.0f, (togH - ImGui::GetTextLineHeight()) * 0.5f)));
                    ImGui::TextColored(ImVec4(0.78f, 0.85f, 0.94f, 1.0f), "丝滑正交门限 (SoftGS)");
                    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
                        DolbyTooltip("将弱声段 0.05 硬切换门限改为 [0.05, 0.15] C¹ 丝滑渐变，消除极轻段落的细微开关抖动\n（默认开，可手动关闭对比旧版硬门限）", dpiScale_);
                    }
                    ImGui::SetCursorPos(ImVec2(bx + bw - togW, y0));
                    if (DolbyToggle("##lab_softgs", &slot.softGs, "", "", dpiScale_)) {
                        editedAcoustic = true;
                    }
                    ImGui::PopFont();
                }
            }

            // Edit directly inside the currently selected slot (NEVER forcibly jumps Baseline -> Prototype!)
            if (editedAcoustic) {
                pushDevLabParams(false);
            }
        }
        ImGui::EndChild();
        ImGui::PopStyleVar(2);

        // ---- 4. PINNED BOTTOM STATUS STRIP ----
        const float stTopY = labH - stBarH;
        dl->AddLine(ImVec2(winP0.x, winP0.y + stTopY), ImVec2(winP0.x + labW, winP0.y + stTopY), kColHairline, 1.0f);
        dl->AddRectFilled(ImVec2(winP0.x, winP0.y + stTopY), ImVec2(winP0.x + labW, winP0.y + labH),
                          IM_COL32(10, 14, 24, 238), dp(12.0f), ImDrawFlags_RoundCornersBottom);

        char shortSt[80];
        char fullTip[256];
        ImU32 dotCol = kColTextMuted;
        ImVec4 txtCol(0.62f, 0.69f, 0.80f, 1.0f);
        formatDevProtoStatus(p, elig, devProto, baseModified,
                             shortSt, sizeof(shortSt), fullTip, sizeof(fullTip), dotCol, txtCol);

        ImGui::PushFont(fonts_.regular, typo::kAxisTick);
        const float stH = ImGui::GetTextLineHeight();
        const float stCy = winP0.y + stTopY + stBarH * 0.5f;
        dl->AddCircleFilled(ImVec2(winP0.x + padX + dp(4.0f), stCy), dp(3.4f), dotCol, 12);
        const std::string dispSt = TruncateUtf8ToWidth(shortSt, std::max(dp(80.0f), innerW - dp(14.0f)));
        dl->AddText(ImVec2(winP0.x + padX + dp(13.0f), stCy - stH * 0.5f),
                    ImGui::ColorConvertFloat4ToU32(txtCol), dispSt.c_str());
        ImGui::SetCursorPos(ImVec2(padX, stTopY));
        ImGui::InvisibleButton("##dev_lab_st_tip", ImVec2(innerW, stBarH));
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
            DolbyTooltip(fullTip, dpiScale_);
        }
        ImGui::PopFont();
    }
    ImGui::End();
    ImGui::PopStyleColor(2);
    ImGui::PopStyleVar(3);
}

void SpatialStageApp::renderLeftPresetSidebar(float width, float height) {
    ImGui::BeginChild("##left_sidebar", ImVec2(width, height), ImGuiChildFlags_None,
                      ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 p0 = ImGui::GetWindowPos();
    dl->AddLine(ImVec2(p0.x + width - 1.0f, p0.y), ImVec2(p0.x + width - 1.0f, p0.y + height), kColHairline, 1.0f);

    const bool devOn = config_.developerModeEnabled;
    const bool tightH = (height < dp(450.0f));
    const bool devUltraTight = devOn && (height < dp(430.0f));
    const bool devCompact = devOn && (height < dp(560.0f));

    if (devOn) {
        const float spY = devUltraTight ? dp(2.0f) : (devCompact ? dp(3.0f) : dp(5.0f));
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(dp(8.0f), spY));
    }

    const float topPadY = devOn
        ? (devUltraTight ? dp(8.0f) : (devCompact ? dp(10.0f) : dp(16.0f)))
        : (tightH ? dp(14.0f) : dp(22.0f));
    ImGui::SetCursorPos(ImVec2(dp(16), topPadY));
    ImGui::PushFont(fonts_.bold ? fonts_.bold : fonts_.regular, typo::kControlStrong);
    ImGui::TextColored(ImVec4(0.60f, 0.68f, 0.79f, 1.0f), "%s", uiIsGreenMode_ ? "多声道场景" : "声场预设");
    ImGui::PopFont();
    ImGui::Dummy(ImVec2(0, devOn ? (devUltraTight ? dp(1.0f) : dp(3.0f)) : (tightH ? dp(4.0f) : dp(10.0f))));

    struct SbScene { SceneSlot slot; VectorIcon icon; const char* label; };
    const SbScene items[5] = {
        { SceneSlot::Music,    VectorIcon::MusicNote,   "音乐" },
        { SceneSlot::Movie,    VectorIcon::FilmClapper, "电影" },
        { SceneSlot::Game,     VectorIcon::Gamepad,     "游戏" },
        { SceneSlot::Custom,   VectorIcon::Sliders,     "自定义" },
        { SceneSlot::Workshop, VectorIcon::Sparkle,     "创意工坊" }
    };

    const bool missingVirtualSink = uiSnap_.audioInitialized && !uiSnap_.preflight.hasVirtualSink;
    const SceneSlot curSlot = activeSceneSlot();
    const float itemH = devOn
        ? (devUltraTight ? dp(34.0f) : (devCompact ? dp(39.0f) : dp(48.0f)))
        : (tightH ? dp(46.0f) : dp(52.0f));
    ImGui::PushFont(fonts_.bold ? fonts_.bold : fonts_.regular, typo::kNavPrimary);
    if (missingVirtualSink) ImGui::BeginDisabled();
    for (int i = 0; i < 5; ++i) {
        const auto& it = items[i];
        const bool sel = !missingVirtualSink && (curSlot == it.slot);
        ImGui::SetCursorPosX(dp(4));
        if (DolbySidebarItem(it.label, it.icon, it.label, sel, width - dp(14), itemH, dpiScale_)) {
            selectScene(it.slot, /*isManual=*/true, false);
        }
        if (missingVirtualSink && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled | ImGuiHoveredFlags_DelayShort)) {
            DolbyTooltip("需先安装虚拟声卡", dpiScale_);
        }
    }
    if (missingVirtualSink) ImGui::EndDisabled();
    ImGui::PopFont();

    if (devOn) {
        ImGui::PopStyleVar();
        const float curY = ImGui::GetCursorPosY();
        const float botPad = dp(10.0f);
        const float gapTop = dp(devUltraTight ? 4.0f : 8.0f);
        const float maxCardH = std::max(dp(100.0f), height - curY - gapTop - botPad);
        const float prefCardH = dp(devUltraTight ? 176.0f : 196.0f);
        const float useCardH = std::min(prefCardH, maxCardH);
        const float cardY = std::max(curY + gapTop, height - botPad - useCardH);
        ImGui::SetCursorPosY(cardY);
        renderDeveloperSidebarCard(width, useCardH, devUltraTight || (useCardH < dp(184.0f)));
    }

    ImGui::EndChild();
}

// =============================================================================
// COMPACT 1-ROW LIVE RUNNING APP STRIP (TOP AUDIO-ROUTING BAR FOR ALL 4 SCENES!)
// 2-tier owned-value cache: 0 allocs / sorts / UTF-8 / CalcTextSize per 60 FPS frame!
// =============================================================================
void SpatialStageApp::renderLiveSceneAppStrip(SceneSlot slot, bool isGreen, float width, float stripH) {
    const bool globalOn = uiSnap_.globalModeRunning;
    const bool tightStrip = (width < dp(350.0f));

    // Tier 1: Rebuild owned session summary ONLY when snapshot version or scene slot changes
    if (!stripCache_.matchValid || stripCache_.matchSnapVer != lastReadSnapVersion_ || stripCache_.matchSlot != slot) {
        stripCache_.hasMatch = false;
        stripCache_.hasVoiceIso = false;
        stripCache_.voiceTooltip.clear();

        auto stripExeSuffix = [](std::string& s) {
            if (s.size() > 4) {
                const char* tail = s.c_str() + (s.size() - 4);
                if ((tail[0] == '.') &&
                    (tail[1] == 'e' || tail[1] == 'E') &&
                    (tail[2] == 'x' || tail[2] == 'X') &&
                    (tail[3] == 'e' || tail[3] == 'E')) {
                    s.resize(s.size() - 4);
                }
            }
        };

        auto isBetterMatch = [](const AudioSessionEntry& a, const AudioSessionEntry& b) noexcept -> bool {
            if (a.activeStreamOnVirtual != b.activeStreamOnVirtual) return a.activeStreamOnVirtual;
            if (a.isActive != b.isActive) return a.isActive;
            if (a.isRoutedToVirtual != b.isRoutedToVirtual) return a.isRoutedToVirtual;
            return a.exeName < b.exeName;
        };

        int bestIdx = -1;
        size_t matchCount = 0;
        for (size_t i = 0; i < uiSnap_.sessions.size(); ++i) {
            const auto& s = uiSnap_.sessions[i];
            if (s.isVoiceExcluded) {
                if (slot == SceneSlot::Game && s.isActive && !stripCache_.hasVoiceIso) {
                    std::string vn = AudioDeviceManager::wideToUtf8(s.exeName);
                    stripExeSuffix(vn);
                    stripCache_.hasVoiceIso = true;
                    stripCache_.voiceTooltip = "语音已隔离直通：" + vn;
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
            } else {
                // SceneSlot::Custom: match any non-voice active/routed audio application!
                match = (s.category != AppCategory::Voice);
            }
            if (match) {
                ++matchCount;
                if (bestIdx < 0 || isBetterMatch(s, uiSnap_.sessions[static_cast<size_t>(bestIdx)])) {
                    bestIdx = static_cast<int>(i);
                }
            }
        }

        if (bestIdx >= 0) {
            const auto& top = uiSnap_.sessions[static_cast<size_t>(bestIdx)];
            stripCache_.hasMatch = true;
            stripCache_.topIsActive = top.isActive;
            stripCache_.topIsRoutedToVirtual = top.isRoutedToVirtual;
            stripCache_.topActiveStreamOnVirtual = top.activeStreamOnVirtual;
            stripCache_.topExeName = top.exeName;
            stripCache_.topAllPids = top.allPids;

            std::string appName = AudioDeviceManager::wideToUtf8(top.exeName);
            stripExeSuffix(appName);
            if (matchCount > 1) {
                appName += " +" + std::to_string(matchCount - 1);
            }
            stripCache_.fullAppName = std::move(appName);
        } else {
            stripCache_.topIsActive = false;
            stripCache_.topIsRoutedToVirtual = false;
            stripCache_.topActiveStreamOnVirtual = false;
            stripCache_.topExeName.clear();
            stripCache_.topAllPids.clear();
            stripCache_.fullAppName.clear();
        }

        stripCache_.matchValid = true;
        stripCache_.matchSnapVer = lastReadSnapVersion_;
        stripCache_.matchSlot = slot;
        stripCache_.layoutValid = false;
    }

    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    const ImVec2 p1(p0.x + width, p0.y + stripH);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(p0, p1, IM_COL32(10, 15, 25, 190), dp(8.0f));
    dl->AddRect(p0, p1, kColHairline, dp(8.0f), 0, 1.0f);

    const float cy = p0.y + stripH * 0.5f;
    const float localY0 = ImGui::GetCursorPosY();
    const float localX0 = ImGui::GetCursorPosX();

    ImGui::PushFont(fonts_.regular, tightStrip ? typo::kCaption : typo::kBody);

    // Tier 2: Recompute font-dependent measurements & truncations ONLY when layout inputs change
    const uint32_t wBits = eq_ui::canonFloatBits(width);
    const uint32_t dBits = eq_ui::canonFloatBits(dpiScale_);
    if (!stripCache_.layoutValid ||
        stripCache_.layoutSnapVer != lastReadSnapVersion_ ||
        stripCache_.layoutSlot != slot ||
        stripCache_.layoutIsGreen != isGreen ||
        stripCache_.layoutGlobalOn != globalOn ||
        stripCache_.layoutPolicyDegraded != uiSnap_.routerPolicyDegraded ||
        stripCache_.layoutWidthBits != wBits ||
        stripCache_.layoutDpiBits != dBits) {
        stripCache_.tightStrip = tightStrip;
        stripCache_.prefix = tightStrip
                                 ? ((slot == SceneSlot::Music) ? "音乐"
                                    : (slot == SceneSlot::Movie) ? "视频"
                                    : (slot == SceneSlot::Game)  ? "游戏" : "应用")
                                 : ((slot == SceneSlot::Music) ? "当前音乐"
                                    : (slot == SceneSlot::Movie) ? "当前视频"
                                    : (slot == SceneSlot::Game)  ? "当前游戏" : "当前应用");
        stripCache_.pfxTs = ImGui::CalcTextSize(stripCache_.prefix);
        const float curXRel = dp(10.0f) + stripCache_.pfxTs.x + dp(9.0f);

        if (!stripCache_.hasMatch) {
            const char* emptyTxt = tightStrip
                                       ? ((slot == SceneSlot::Music) ? "暂无音乐应用"
                                          : (slot == SceneSlot::Movie) ? "暂无视频应用"
                                          : (slot == SceneSlot::Game)  ? "暂无游戏运行" : "暂无活跃应用")
                                       : ((slot == SceneSlot::Music) ? "未检测到运行中的音乐播放器"
                                          : (slot == SceneSlot::Movie) ? "未检测到运行中的视频播放器"
                                          : (slot == SceneSlot::Game)  ? "未检测到运行中的游戏" : "暂无活跃音频应用");
            float rightEndRel = width - dp(10.0f);
            if (stripCache_.hasVoiceIso) {
                rightEndRel = width - dp(8.0f) - dp(22.0f) - dp(6.0f);
            }
            const float maxW = std::max(0.0f, rightEndRel - curXRel);
            stripCache_.hasEmptyDisp = (maxW >= dp(24.0f));
            if (stripCache_.hasEmptyDisp) {
                stripCache_.dispEmptyTxt = TruncateUtf8ToWidth(emptyTxt, maxW);
                stripCache_.emptyTs = ImGui::CalcTextSize(stripCache_.dispEmptyTxt.c_str());
            } else {
                stripCache_.dispEmptyTxt.clear();
                stripCache_.emptyTs = ImVec2(0.0f, 0.0f);
            }
            stripCache_.canInlineToggle = false;
            stripCache_.actBtnW = 0.0f;
            stripCache_.stateTag = "";
            stripCache_.tagW = 0.0f;
            stripCache_.tts = ImVec2(0.0f, 0.0f);
            stripCache_.useVoiceIconOnly = true;
            stripCache_.voiceW = stripCache_.hasVoiceIso ? dp(22.0f) : 0.0f;
            stripCache_.vts = ImVec2(0.0f, 0.0f);
            stripCache_.hasDispName = false;
            stripCache_.dispName.clear();
            stripCache_.nts = ImVec2(0.0f, 0.0f);
        } else {
            const bool routed = globalOn || stripCache_.topIsRoutedToVirtual || stripCache_.topActiveStreamOnVirtual;
            const float curXNameRel = curXRel + dp(13.0f);

            float rightReservedW = dp(8.0f);
            stripCache_.canInlineToggle = !globalOn && !uiSnap_.routerPolicyDegraded;
            const char* btnLbl = routed ? "已接入" : "接入";
            stripCache_.actBtnW = stripCache_.canInlineToggle ? (ImGui::CalcTextSize(btnLbl).x + dp(18.0f)) : 0.0f;
            stripCache_.stateTag = isGreen ? "原生 7.1" : (uiSnap_.routerPolicyDegraded ? "需全局" : "");
            stripCache_.tts = (!stripCache_.canInlineToggle && *stripCache_.stateTag)
                                  ? ImGui::CalcTextSize(stripCache_.stateTag) : ImVec2(0.0f, 0.0f);
            stripCache_.tagW = (!stripCache_.canInlineToggle && *stripCache_.stateTag)
                                   ? (stripCache_.tts.x + dp(16.0f)) : 0.0f;
            rightReservedW += stripCache_.canInlineToggle
                                  ? (stripCache_.actBtnW + dp(6.0f))
                                  : (stripCache_.tagW > 0.0f ? (stripCache_.tagW + dp(6.0f)) : 0.0f);

            const char* voiceHint = stripCache_.hasVoiceIso ? "语音已隔离" : nullptr;
            stripCache_.vts = stripCache_.hasVoiceIso ? ImGui::CalcTextSize(voiceHint) : ImVec2(0.0f, 0.0f);
            const float fullVoiceW = stripCache_.hasVoiceIso ? (stripCache_.vts.x + dp(16.0f)) : 0.0f;
            const float iconVoiceW = stripCache_.hasVoiceIso ? dp(22.0f) : 0.0f;
            stripCache_.useVoiceIconOnly = stripCache_.hasVoiceIso &&
                                           ((width - rightReservedW - fullVoiceW - dp(6.0f) - curXNameRel) < dp(72.0f));
            stripCache_.voiceW = stripCache_.hasVoiceIso ? (stripCache_.useVoiceIconOnly ? iconVoiceW : fullVoiceW) : 0.0f;
            if (stripCache_.hasVoiceIso) rightReservedW += stripCache_.voiceW + dp(6.0f);

            const float maxNameW = std::max(0.0f, (width - rightReservedW) - curXNameRel);
            stripCache_.hasDispName = (maxNameW >= dp(18.0f));
            if (stripCache_.hasDispName) {
                stripCache_.dispName = TruncateUtf8ToWidth(stripCache_.fullAppName, maxNameW);
                stripCache_.nts = ImGui::CalcTextSize(stripCache_.dispName.c_str());
            } else {
                stripCache_.dispName.clear();
                stripCache_.nts = ImVec2(0.0f, 0.0f);
            }
        }

        stripCache_.layoutSnapVer = lastReadSnapVersion_;
        stripCache_.layoutSlot = slot;
        stripCache_.layoutIsGreen = isGreen;
        stripCache_.layoutGlobalOn = globalOn;
        stripCache_.layoutPolicyDegraded = uiSnap_.routerPolicyDegraded;
        stripCache_.layoutWidthBits = wBits;
        stripCache_.layoutDpiBits = dBits;
        stripCache_.layoutValid = true;
    }

    dl->AddText(ImVec2(p0.x + dp(10.0f), cy - stripCache_.pfxTs.y * 0.5f), kColTextMuted, stripCache_.prefix);
    float curX = p0.x + dp(10.0f) + stripCache_.pfxTs.x + dp(9.0f);
    dl->AddLine(ImVec2(curX - dp(4.5f), p0.y + dp(7.0f)),
                ImVec2(curX - dp(4.5f), p1.y - dp(7.0f)), kColHairlineMid, 1.0f);

    if (!stripCache_.hasMatch) {
        if (stripCache_.hasVoiceIso) {
            // Compact right-aligned shield badge so voice isolation status is NEVER truncated off!
            const float shW = dp(22.0f);
            const float shH = dp(20.0f);
            const ImVec2 sp0(p1.x - dp(8.0f) - shW, cy - shH * 0.5f);
            dl->AddRectFilled(sp0, ImVec2(sp0.x + shW, sp0.y + shH), (kColAmber & 0x00FFFFFFu) | (32u << 24), shH * 0.5f);
            DrawVectorIcon(dl, VectorIcon::Shield, ImVec2(sp0.x + shW * 0.5f, cy), dp(6.0f), kColAmber, dpiScale_);
            ImGui::SetCursorScreenPos(sp0);
            ImGui::InvisibleButton("##strip_voice_empty", ImVec2(shW, shH));
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
                DolbyTooltip(stripCache_.voiceTooltip.c_str(), dpiScale_);
            }
        }
        if (stripCache_.hasEmptyDisp) {
            dl->AddText(ImVec2(curX, cy - stripCache_.emptyTs.y * 0.5f), kColTextMuted, stripCache_.dispEmptyTxt.c_str());
        }
    } else {
        const bool routed = globalOn || stripCache_.topIsRoutedToVirtual || stripCache_.topActiveStreamOnVirtual;
        const ImU32 dotCol = stripCache_.topIsActive ? (routed ? kColGreen : kColAmber) : kColTextMuted;
        dl->AddCircleFilled(ImVec2(curX + dp(4.0f), cy), dp(3.8f), dotCol, 12);
        curX += dp(13.0f);

        if (stripCache_.hasDispName) {
            dl->AddText(ImVec2(curX, cy - stripCache_.nts.y * 0.5f), kColTextPrimary, stripCache_.dispName.c_str());
        }

        float rx = p1.x - dp(6.0f);
        if (stripCache_.canInlineToggle) {
            rx -= stripCache_.actBtnW;
            const float actBtnH = std::min(dp(24.0f), stripH - dp(4.0f));
            ImGui::SetCursorScreenPos(ImVec2(rx, cy - actBtnH * 0.5f));
            const bool wantRoute = !stripCache_.topIsRoutedToVirtual;
            if (DolbyOutlineButton(wantRoute ? "接入##strip_act" : "已接入##strip_act",
                                   ImVec2(stripCache_.actBtnW, actBtnH), dpiScale_, stripCache_.topIsRoutedToVirtual)) {
                auto pidsCopy = stripCache_.topAllPids;
                auto exeCopy = stripCache_.topExeName;
                toggleInWList(config_.autoRouteApps, exeCopy, wantRoute);
                configDirty_ = true;
                audioCtrl_.setAppRouted(std::move(pidsCopy), std::move(exeCopy), wantRoute, config_.autoRouteApps);
            }
            rx -= dp(6.0f);
        } else if (stripCache_.tagW > 0.0f) {
            rx -= stripCache_.tagW;
            const float ph = stripCache_.tts.y + dp(5.0f);
            const ImVec2 tp(rx, cy - ph * 0.5f);
            const ImU32 tc = isGreen ? kColGreen : kColAmber;
            dl->AddRectFilled(tp, ImVec2(tp.x + stripCache_.tagW, tp.y + ph), (tc & 0x00FFFFFFu) | (34u << 24), ph * 0.5f);
            dl->AddText(ImVec2(tp.x + (stripCache_.tagW - stripCache_.tts.x) * 0.5f,
                               tp.y + (ph - stripCache_.tts.y) * 0.5f), tc, stripCache_.stateTag);
            rx -= dp(6.0f);
        }

        if (stripCache_.hasVoiceIso) {
            rx -= stripCache_.voiceW;
            if (stripCache_.useVoiceIconOnly) {
                const float shH = dp(20.0f);
                const ImVec2 vp(rx, cy - shH * 0.5f);
                dl->AddRectFilled(vp, ImVec2(vp.x + stripCache_.voiceW, vp.y + shH),
                                  (kColAmber & 0x00FFFFFFu) | (32u << 24), shH * 0.5f);
                DrawVectorIcon(dl, VectorIcon::Shield, ImVec2(vp.x + stripCache_.voiceW * 0.5f, cy),
                               dp(6.0f), kColAmber, dpiScale_);
                ImGui::SetCursorScreenPos(vp);
                ImGui::InvisibleButton("##strip_voice_iso", ImVec2(stripCache_.voiceW, shH));
                if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
                    DolbyTooltip(stripCache_.voiceTooltip.c_str(), dpiScale_);
                }
            } else {
                const float ph = stripCache_.vts.y + dp(5.0f);
                const ImVec2 vp(rx, cy - ph * 0.5f);
                dl->AddRectFilled(vp, ImVec2(vp.x + stripCache_.voiceW, vp.y + ph),
                                  (kColAmber & 0x00FFFFFFu) | (28u << 24), ph * 0.5f);
                dl->AddText(ImVec2(vp.x + (stripCache_.voiceW - stripCache_.vts.x) * 0.5f,
                                   vp.y + (ph - stripCache_.vts.y) * 0.5f), kColAmber, "语音已隔离");
            }
        }
    }
    ImGui::PopFont();

    ImGui::SetCursorPos(ImVec2(localX0, localY0));
    ImGui::Dummy(ImVec2(width, stripH));
}

// =============================================================================
// COMPACT PINNA QUICK PILL + POPUP (BESIDE "虚拟声场" / "虚拟听音室" / "观影风格" / "游戏模式")
// =============================================================================
void SpatialStageApp::renderPinnaQuickPill(float rightEdgeX, float topY, float maxPillW,
                                           const char* idSuffix, bool compactRow,
                                           const char* customLabel) {
    const int curId = std::clamp(config_.params.pinnaProfileId, 0, static_cast<int>(PinnaProfileId::Count) - 1);
    const auto pid = static_cast<PinnaProfileId>(curId);
    const bool customSupports3OA = engine_.customSofa3OA().supports3OA();
    const bool isCustomOrDiscrete = (pid != PinnaProfileId::ObrDefault);
    std::string rawLbl;
    if (customLabel && *customLabel) {
        rawLbl = customLabel;
    } else if (pid == PinnaProfileId::ObrDefault) {
        rawLbl = "耳模：内置 KU100";
    } else if (pid == PinnaProfileId::CustomWav) {
        const std::string shortNm = config_.pinnaCustomWavName.empty()
                                        ? std::string("本地耳模")
                                        : config_.pinnaCustomWavName;
        if (customSupports3OA) {
            rawLbl = "3D 耳模：" + shortNm;
        } else if (!earUi_.pinnaMetrics.isDryHrir) {
            rawLbl = "BRIR：" + shortNm;
        } else {
            rawLbl = "离散耳模：" + shortNm;
        }
    } else {
        rawLbl = std::string("3D 耳模：") + Discrete71Convolver::profileShortName(pid);
    }

    const char* suf = (idSuffix && *idSuffix) ? idSuffix : "def";
    char btnId[192];
    char popId[64];
    std::snprintf(popId, sizeof(popId), "##pinna_quick_pop_%s", suf);

    ImGui::PushFont(fonts_.regular, typo::kCaption);
    const std::string lbl = TruncateUtf8ToWidth(rawLbl, std::max(dp(64.0f), maxPillW - dp(18.0f)));
    std::snprintf(btnId, sizeof(btnId), "%s##pinna_quick_pill_%s", lbl.c_str(), suf);
    const float pillW = std::min(maxPillW, ImGui::CalcTextSize(lbl.c_str()).x + dp(18.0f));
    const float pillH = compactRow ? dp(20.0f) : dp(22.0f);
    ImGui::SetCursorPos(ImVec2(rightEdgeX - pillW, topY - dp(1.5f)));
    if (DolbyOutlineButton(btnId, ImVec2(pillW, pillH), dpiScale_, isCustomOrDiscrete)) {
        ImGui::OpenPopup(popId);
    }

    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(dp(12.0f), dp(10.0f)));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, dp(10.0f));
    ImGui::PushStyleColor(ImGuiCol_PopupBg, ImVec4(0.068f, 0.088f, 0.136f, 0.985f));
    ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0.20f, 0.83f, 0.60f, 0.55f));
    if (ImGui::BeginPopup(popId)) {
        const float popW = dp(266.0f);
        ImGui::PushFont(fonts_.bold ? fonts_.bold : fonts_.regular, typo::kBody);
        ImGui::TextColored(ImVec4(0.32f, 0.88f, 0.68f, 1.0f), "耳模快速切换");
        ImGui::PopFont();
        ImGui::Dummy(ImVec2(0, dp(4.0f)));

        ImGui::PushFont(fonts_.regular, typo::kCaption);
        if (DolbyOutlineButton("默认空间引擎（内置 KU100 · 全景声）##gpp_0",
                               ImVec2(popW, dp(26.0f)), dpiScale_, curId == 0)) {
            applyPinnaSelection(PinnaProfileId::ObrDefault, true, true);
        }
        ImGui::Dummy(ImVec2(0, dp(3.0f)));
        for (int i = 1; i < 4; ++i) {
            const auto pItem = static_cast<PinnaProfileId>(i);
            char bid[64];
            std::snprintf(bid, sizeof(bid), "%s##gpp_%d", Discrete71Convolver::profileDisplayName(pItem), i);
            if (DolbyOutlineButton(bid, ImVec2(popW, dp(26.0f)), dpiScale_, curId == i)) {
                applyPinnaSelection(pItem, true, true);
            }
            ImGui::Dummy(ImVec2(0, dp(3.0f)));
        }
        if (engine_.discreteConvolver().hasCustomWav()) {
            const char* kindTag = customSupports3OA
                                      ? " [3D]"
                                      : (!earUi_.pinnaMetrics.isDryHrir ? " [BRIR]" : " [离散]");
            const float fixW = ImGui::CalcTextSize("本地：").x + ImGui::CalcTextSize(kindTag).x;
            const std::string cLbl = "本地：" + TruncateUtf8ToWidth(
                config_.pinnaCustomWavName.empty() ? "本地耳模" : config_.pinnaCustomWavName,
                std::max(dp(40.0f), popW - fixW - dp(18.0f))) + kindTag;
            if (DolbyOutlineButton((cLbl + "##gpp_c").c_str(), ImVec2(popW, dp(26.0f)), dpiScale_,
                                   curId == static_cast<int>(PinnaProfileId::CustomWav))) {
                applyPinnaSelection(PinnaProfileId::CustomWav, true, true);
            }
            ImGui::Dummy(ImVec2(0, dp(4.0f)));
        }

        const bool active3OA = (curId != 0) && isPinna3OACapable(pid);
        const bool decayEn = (curId != 0) &&
                             (active3OA ? (config_.params.roomProfile != RoomProfile::Direct || config_.params.pinnaEarlyRefEnabled)
                                        : (!earUi_.pinnaMetrics.isDryHrir || config_.params.pinnaEarlyRefEnabled));
        ImGui::Separator();
        ImGui::Dummy(ImVec2(0, dp(4.0f)));
        ImGui::TextColored(decayEn ? ImVec4(0.84f, 0.90f, 0.96f, 1.0f) : ImVec4(0.50f, 0.56f, 0.66f, 0.9f),
                           "房间残响尾长：%.0f%%", config_.params.pinnaDecayPct * 100.0f);
        if (!decayEn) ImGui::BeginDisabled();
        float dPct = config_.params.pinnaDecayPct * 100.0f;
        if (DolbyHSlider("##gpp_dec", popW, &dPct, 20.0f, 100.0f, 65.0f, dpiScale_)) {
            config_.params.pinnaDecayPct = std::clamp(dPct * 0.01f, 0.20f, 1.0f);
            rebuildActivePinnaSlot(false);
            pushParamsAndSave(false);
        }
        if (ImGui::IsItemDeactivatedAfterEdit()) pushParamsAndSave(true);
        if (!decayEn) ImGui::EndDisabled();

        ImGui::Dummy(ImVec2(0, dp(6.0f)));
        if (DolbyOutlineButton("前往「听觉」管理 / 导入耳模 >##gpp_go", ImVec2(popW, dp(28.0f)), dpiScale_, true)) {
            ImGui::CloseCurrentPopup();
            navigateToPage(AppPage::Hearing);
        }
        ImGui::PopFont();
        ImGui::EndPopup();
    }
    ImGui::PopStyleColor(2);
    ImGui::PopStyleVar(2);
    ImGui::PopFont();
}

// =============================================================================
// INDEPENDENT SCENE EQ SECTION (UNBOXED HEADER MATCHING "环绕声虚拟" + 4 DIRECT DOLBY TILES!)
// =============================================================================
void SpatialStageApp::renderSceneEqPresetBlock(SceneSlot slot, bool isGreen, float width, bool compact,
                                               float peerHeadingSize) {
    (void)isGreen;
    const auto& sp = activeSceneProfile();
    auto& p = config_.params;
    const float baseX = ImGui::GetCursorPosX();
    const float hdrY = ImGui::GetCursorPosY();
    const float tileGap = dp(7.0f);
    const float tileW = std::floor((width - tileGap * 3.0f) * 0.25f);
    const float tileH = (slot == SceneSlot::Custom)
                            ? (compact ? dp(34.0f) : dp(44.0f))
                            : (compact ? dp(42.0f) : dp(52.0f));
    const float togH = std::round(28.0f * dpiScale_);

    // Determine currently highlighted preset ID (respecting unified EQ Master & live Game Auto-EQ overlay!)
    const bool eqMasterOn = isEqMasterOn();
    EqPresetId activeId = EqPresetId::None;
    if (!p.eqMasterBypass && p.flavorEqEnabled) {
        if (gameEqOverlayActive_ && lastGameDecision_.effectiveGameEqId > 0) {
            activeId = static_cast<EqPresetId>(lastGameDecision_.effectiveGameEqId);
        } else if (!sp.flavorManualModified && sp.activeCustomEqSlot < 0) {
            activeId = sp.flavorPresetId;
        }
    }

    // Header row (unboxed, peer-level bold heading matching "环绕声虚拟" / "音量调节器" / "个性化校准" / "耳机"!):
    // Left [ 均衡器 + Unified Master Toggle + optional "自动" tag ] | Right [更多曲风/游戏 >] + [均衡曲线]
    const char* blockTitle = "均衡器";
    ImGui::PushFont(fonts_.bold ? fonts_.bold : fonts_.regular, peerHeadingSize);
    const float titleH = ImGui::GetTextLineHeight();
    const float titleW = ImGui::CalcTextSize(blockTitle).x;
    const float rowH = std::max(titleH, togH);
    const float tilesYAdj = hdrY + rowH + (compact ? dp(5.0f) : dp(7.0f));
    const float blockHAdj = (tilesYAdj - hdrY) + tileH;
    ImGui::SetCursorPos(ImVec2(baseX, hdrY + (rowH - titleH) * 0.5f));
    ImGui::TextColored(ImVec4(0.95f, 0.97f, 1.0f, 1.0f), "%s", blockTitle);
    ImGui::PopFont();

    ImGui::SetCursorPos(ImVec2(baseX + titleW + dp(12.0f), hdrY + (rowH - togH) * 0.5f));
    ImGui::PushFont(fonts_.regular, typo::kControl);
    const float eqTogW = CalcDolbyToggleWidth("开", "关", dpiScale_);
    bool quickEqOn = eqMasterOn;
    if (DolbyToggle("##quick_eq", &quickEqOn, "开", "关", dpiScale_)) {
        setEqMasterOn(quickEqOn);
    }
    ImGui::PopFont();

    ImGui::PushFont(fonts_.regular, typo::kCaption);
    if (slot == SceneSlot::Game && gameEqOverlayActive_ && !p.eqMasterBypass) {
        const float pillX = baseX + titleW + dp(12.0f) + eqTogW + dp(8.0f);
        const ImVec2 winP0 = ImGui::GetWindowPos();
        const char* autoTxt = "自动";
        const ImVec2 ats = ImGui::CalcTextSize(autoTxt);
        const float pw = ats.x + dp(12.0f);
        const float ph = dp(20.0f);
        const ImVec2 ap0(winP0.x + pillX, winP0.y + hdrY + (rowH - ph) * 0.5f);
        ImDrawList* rdl = ImGui::GetWindowDrawList();
        rdl->AddRectFilled(ap0, ImVec2(ap0.x + pw, ap0.y + ph), IM_COL32(38, 216, 246, 36), ph * 0.5f);
        rdl->AddText(ImVec2(ap0.x + (pw - ats.x) * 0.5f, ap0.y + (ph - ats.y) * 0.5f), kColCyanBright, autoTxt);
    }

    // Right-side compact links: [更多曲风/游戏 >] + [均衡曲线]
    const float btnH = dp(25.0f);
    const float btnY = hdrY + (rowH - btnH) * 0.5f;
    const float goBtnW = ImGui::CalcTextSize("均衡曲线").x + dp(16.0f);
    float rx = baseX + width - goBtnW;
    ImGui::SetCursorPos(ImVec2(rx, btnY));
    if (DolbyOutlineButton("均衡曲线##go_eq", ImVec2(goBtnW, btnH), dpiScale_)) {
        eqSubTab_ = static_cast<int>(EqSubTab::Curve);
        navigateToPage(AppPage::Equalizer);
    }

    if (slot == SceneSlot::Music || slot == SceneSlot::Game) {
        const char* moreLbl = (slot == SceneSlot::Music) ? "更多曲风 >##eq_more_btn" : "更多游戏 >##eq_more_btn";
        const char* moreTxt = (slot == SceneSlot::Music) ? "更多曲风 >" : "更多游戏 >";
        const float moreW = ImGui::CalcTextSize(moreTxt).x + dp(14.0f);
        rx -= (moreW + dp(6.0f));
        ImGui::SetCursorPos(ImVec2(rx, btnY));
        if (DolbyOutlineButton(moreLbl, ImVec2(moreW, btnH), dpiScale_)) {
            ImGui::OpenPopup("##stage_eq_more_pop");
        }
    }
    ImGui::PopFont();
    const float tilesYUse = tilesYAdj;
    const float blockHUse = blockHAdj;

    // Render 4 Dolby tiles directly spanning full width (NO outer box, NO hover tooltips!)
    constexpr int kMiniPts = EqPlotCaches::kCustomMiniPts;
    static const std::array<float, kMiniPts> kMiniFreqs = []() {
        std::array<float, kMiniPts> freqs{};
        const double logMin = std::log(30.0);
        const double logMax = std::log(16000.0);
        for (int k = 0; k < kMiniPts; ++k) {
            freqs[static_cast<size_t>(k)] = static_cast<float>(
                std::exp(logMin + (logMax - logMin) * (static_cast<double>(k) / (kMiniPts - 1))));
        }
        return freqs;
    }();
    static const std::array<std::array<float, kMiniPts>, static_cast<size_t>(EqPresetId::Count)> kBuiltinMiniCurves = []() {
        std::array<std::array<float, kMiniPts>, static_cast<size_t>(EqPresetId::Count)> tbl{};
        for (size_t id = 0; id < tbl.size(); ++id) {
            eq_presets::samplePresetMiniCurve(static_cast<EqPresetId>(id), tbl[id].data(), kMiniPts);
        }
        return tbl;
    }();

    ImGui::PushFont(fonts_.regular, compact ? typo::kCaption : typo::kBody);
    if (slot == SceneSlot::Custom) {
        for (int s = 0; s < 3; ++s) {
            const auto& uSlot = config_.userEqSlots[static_cast<size_t>(s)];
            const std::string lbl = uSlot.name.empty() ? ("调音 " + std::to_string(s + 1)) : uSlot.name;
            const bool sel = !p.eqMasterBypass && p.flavorEqEnabled && !gameEqOverlayActive_ &&
                             (sp.activeCustomEqSlot == s) && !sp.flavorManualModified;
            char tid[32];
            std::snprintf(tid, sizeof(tid), "##cust_slot_%d", s);
            ImGui::SetCursorPos(ImVec2(baseX + s * (tileW + tileGap), tilesYUse));
            const float* curvePtr = nullptr;
            if (uSlot.hasData && uSlot.bandCount > 0 && !compact) {
                auto& cache = eqCaches_.customMiniCaches[static_cast<size_t>(s)];
                const int bCnt = std::clamp(uSlot.bandCount, 0, kMaxCustomPeqBands);
                std::array<uint32_t, kMaxCustomPeqBands * 4> curBits{};
                for (int b = 0; b < bCnt; ++b) {
                    const auto& bd = uSlot.bands[static_cast<size_t>(b)];
                    const size_t base = static_cast<size_t>(b) * 4u;
                    curBits[base + 0] = (bd.enabled ? 1u : 0u) | (static_cast<uint32_t>(bd.type) << 1);
                    curBits[base + 1] = eq_ui::canonFloatBits(bd.freqHz);
                    curBits[base + 2] = eq_ui::canonFloatBits(bd.gainDb);
                    curBits[base + 3] = eq_ui::canonFloatBits(bd.q);
                }
                if (!cache.valid || cache.bandCount != bCnt || cache.bandBits != curBits) {
                    const double srD = static_cast<double>(std::max(8000, engine_.sampleRate()));
                    for (int k = 0; k < kMiniPts; ++k) {
                        cache.db[static_cast<size_t>(k)] =
                            eq_presets::evalBandsMagDb(uSlot.bands.data(), bCnt, kMiniFreqs[static_cast<size_t>(k)], srD);
                    }
                    cache.bandCount = bCnt;
                    cache.bandBits = curBits;
                    cache.valid = true;
                }
                curvePtr = cache.db.data();
            }
            if (DolbyEqPresetTile(tid, lbl.c_str(), curvePtr, kMiniPts, sel, !uSlot.hasData, tileW, tileH, dpiScale_)) {
                applyUserEqSlot(s);
            }
        }
        // 4th Custom tile: [全部预设]
        ImGui::SetCursorPos(ImVec2(baseX + 3.0f * (tileW + tileGap), tilesYUse));
        const bool anyPresetOn = !p.eqMasterBypass && p.flavorEqEnabled && (sp.flavorPresetId != EqPresetId::None);
        const char* fourthLbl = anyPresetOn ? eq_presets::get(sp.flavorPresetId).shortLabel : "全部预设";
        if (DolbyEqPresetTile("##cust_all_pre", fourthLbl, nullptr, 0, anyPresetOn, false, tileW, tileH, dpiScale_)) {
            ImGui::OpenPopup("##stage_eq_more_pop");
        }
    } else {
        EqPresetId ids[4]{};
        if (slot == SceneSlot::Music) {
            ids[0] = EqPresetId::MusicPop;
            ids[1] = EqPresetId::MusicVocalAcg;
            ids[2] = EqPresetId::MusicRockEdm;
            ids[3] = eq_presets::isMusicPreset(config_.pinnedMusicExtraPreset)
                         ? config_.pinnedMusicExtraPreset
                         : EqPresetId::MusicClassicalJazz;
        } else if (slot == SceneSlot::Movie) {
            ids[0] = EqPresetId::MovieCinema;
            ids[1] = EqPresetId::MovieDialogue;
            ids[2] = EqPresetId::MovieLive;
            ids[3] = EqPresetId::MovieLateNight;
        } else {
            ids[0] = EqPresetId::GameCs2;
            ids[1] = EqPresetId::GameValorant;
            ids[2] = EqPresetId::GamePubg;
            ids[3] = eq_presets::isGamePreset(config_.pinnedGameExtraPreset)
                         ? config_.pinnedGameExtraPreset
                         : EqPresetId::GameAaaCinema;
        }

        for (int i = 0; i < 4; ++i) {
            const auto& def = eq_presets::get(ids[i]);
            const float* miniCurvePtr = kBuiltinMiniCurves[static_cast<size_t>(ids[i])].data();
            const bool sel = (activeId == ids[i]);
            char tid[32];
            std::snprintf(tid, sizeof(tid), "##eq_tile_%d", i);
            ImGui::SetCursorPos(ImVec2(baseX + i * (tileW + tileGap), tilesYUse));
            if (DolbyEqPresetTile(tid, def.shortLabel, miniCurvePtr, kMiniPts, sel, false, tileW, tileH, dpiScale_)) {
                toggleOrApplySceneFlavorPreset(ids[i]);
            }
        }
    }
    ImGui::PopFont();

    // Extended Dropdown Popup ("更多曲风 >" / "更多游戏 >" / Custom "全部预设")
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(dp(10.0f), dp(8.0f)));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, dp(8.0f));
    ImGui::PushStyleColor(ImGuiCol_PopupBg, ImVec4(0.072f, 0.094f, 0.146f, 0.985f));
    ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0.149f, 0.847f, 0.965f, 0.45f));
    if (ImGui::BeginPopup("##stage_eq_more_pop")) {
        ImGui::PushFont(fonts_.regular, typo::kBody);
        const bool hasHpInHpMode = isHeadphoneBound() && (p.outputTarget == OutputTarget::Headphones);
        if (ImGui::MenuItem(hasHpInHpMode ? "清空场景风格均衡（保留耳机校准）" : "关闭场景风格均衡 (原声平坦)",
                            nullptr, !p.flavorEqEnabled)) {
            applySceneFlavorPreset(EqPresetId::None, true, true);
        }
        ImGui::Separator();
        auto renderGroupItems = [&](EqPresetId first, EqPresetId last) {
            for (int id = static_cast<int>(first); id <= static_cast<int>(last); ++id) {
                const auto pid = static_cast<EqPresetId>(id);
                const auto& def = eq_presets::get(pid);
                if (ImGui::MenuItem(def.fullLabel, nullptr, activeId == pid)) {
                    applySceneFlavorPreset(pid, true, true);
                }
            }
        };
        if (slot == SceneSlot::Music) {
            renderGroupItems(EqPresetId::MusicClassicalJazz, EqPresetId::MusicLateNight);
        } else if (slot == SceneSlot::Game) {
            renderGroupItems(EqPresetId::GameAaaCinema, EqPresetId::GameMoba);
        } else {
            if (ImGui::BeginMenu("音乐曲风")) {
                renderGroupItems(EqPresetId::MusicPop, EqPresetId::MusicLateNight);
                ImGui::EndMenu();
            }
            if (ImGui::BeginMenu("电影 / 影院")) {
                renderGroupItems(EqPresetId::MovieCinema, EqPresetId::MovieLateNight);
                ImGui::EndMenu();
            }
            if (ImGui::BeginMenu("热门游戏")) {
                renderGroupItems(EqPresetId::GameCs2, EqPresetId::GameMoba);
                ImGui::EndMenu();
            }
        }
        ImGui::PopFont();
        ImGui::EndPopup();
    }
    ImGui::PopStyleColor(2);
    ImGui::PopStyleVar(2);

    ImGui::SetCursorPos(ImVec2(baseX, hdrY + blockHUse));
}

// =============================================================================
// PAGE 0 HELPERS: ONBOARDING CARD & ADVANCED SURROUND SLIDERS (STEP 3E SLICE)
// =============================================================================
void SpatialStageApp::renderSoundstageOnboardingCard(ImDrawList* rdl, float colPadX,
                                                     float colPadTop, float rw) {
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

    drawOnboardStep("1", "下载并安装免费 VB-Cable（或 Voicemeeter），装完无需常驻打开。");
    drawOnboardStep("2", "装完点下方「刷新检测」即可使用；玩原生 7.1 游戏可在声音面板右键虚拟声卡 →「配置扬声器」选 7.1 环绕。");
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
        audioCtrl_.capturePreInstallDefaults();
        ShellExecuteW(nullptr, L"open", L"https://vb-audio.com/Cable/", nullptr, nullptr, SW_SHOWNORMAL);
    }

    ImGui::Dummy(ImVec2(0, dp(10)));
    ImGui::PushFont(fonts_.regular, typo::kBody);
    ImGui::SetCursorPosX(cardX + cardPadX);
    if (DolbyOutlineButton("刷新检测##ob_ref", ImVec2(bHalfW, bSecH), dpiScale_, onboardingDownloadClicked_)) {
        audioCtrl_.restorePreInstallDefaultsAndRefresh();
    }
    ImGui::SameLine(0, bGap);
    if (DolbyOutlineButton("打开系统声音面板 (7.1)##ob_cpl", ImVec2(bHalfW, bSecH), dpiScale_)) {
        ShellExecuteW(nullptr, L"open", L"control.exe", L"mmsys.cpl,,0", nullptr, SW_SHOWNORMAL);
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
    DrawWrappedTextUtf8("装好后顶部「均衡 / 听觉 / 应用」与左侧预设将自动解锁；「设置」页随时可用。",
                        rw - dp(8.0f), ImVec4(0.55f, 0.62f, 0.74f, 0.92f), dp(2.0f));
    ImGui::PopFont();
}

void SpatialStageApp::renderSoundstageAdvancedSliders(const SoundstageAdvSliderCtx& ctx, bool& changed) {
    const float px = ctx.px;
    const float inW = ctx.inW;
    const float segBtnH = ctx.segBtnH;
    const bool compact = ctx.compact;
    const SceneSlot curSlot = ctx.curSlot;
    const bool isGreen = ctx.isGreen;
    const bool enabled = ctx.enabled;
    const bool isNative = ctx.isNative;
    const bool isHt = ctx.isHt;
    const bool isEaryMode = ctx.isEaryMode;
    const bool isDiscreteOnlyPinna = ctx.isDiscreteOnlyPinna;
    const bool isWetBrirActive = ctx.isWetBrirActive;
    const VirtualRoom curVr = ctx.curVr;
    const bool isStereo20 = !isHt && !isNative && (config_.params.engineMode == EngineMode::VirtualStereo20);

    // Quantized 0.1 m Listening Distance slider inside Advanced Drawer (always accessible in all scenes!)
    if (!isHt) {
        const bool advDistActive = enabled && !isWetBrirActive;
        const float dRowY = ImGui::GetCursorPosY();
        ImGui::SetCursorPosX(px);
        ImGui::PushFont(fonts_.regular, compact ? typo::kBody : typo::kControlStrong);
        ImGui::TextColored(advDistActive ? ImVec4(0.84f, 0.89f, 0.96f, 1.0f) : ImVec4(0.50f, 0.56f, 0.66f, 1.0f), "听音距离");
        ImGui::PopFont();
        char dBuf[24];
        std::snprintf(dBuf, sizeof(dBuf), "%.1f m", clampListeningDistanceM(curVr, config_.params.listeningDistanceM));
        ImGui::PushFont(fonts_.mono ? fonts_.mono : fonts_.regular, typo::kBody);
        ImGui::SetCursorPos(ImVec2(px + inW - ImGui::CalcTextSize(dBuf).x, dRowY));
        ImGui::TextColored(advDistActive ? ImVec4(0.15f, 0.85f, 0.96f, 1.0f) : ImVec4(0.50f, 0.56f, 0.66f, 0.9f), "%s", dBuf);
        ImGui::PopFont();
        if (!advDistActive) ImGui::BeginDisabled();
        ImGui::SetCursorPosX(px);
        float dVal = clampListeningDistanceM(curVr, config_.params.listeningDistanceM);
        if (DolbyHSlider("##adv_dist", inW, &dVal, ctx.distMinM, ctx.distMaxM, ctx.distDefM, dpiScale_)) {
            const float qDist = std::clamp(std::round(dVal * 10.0f) / 10.0f, ctx.distMinM, ctx.distMaxM);
            if (std::abs(qDist - config_.params.listeningDistanceM) > 0.005f) {
                config_.params.listeningDistanceM = qDist;
                ++capsuleEpoch_;
                changed = true;
            }
        }
        if (ImGui::IsItemDeactivatedAfterEdit()) {
            syncPinnaRoomIfNeeded(config_.params.roomProfile, nullptr, nullptr, /*isDragging=*/false);
        }
        if (!advDistActive) ImGui::EndDisabled();
        ImGui::Dummy(ImVec2(0, compact ? dp(4.0f) : dp(6.0f)));
    }

#ifdef SPATIALSTAGE_INTERNAL_AB_BENCH
    {
        const bool in71Mode = enabled && !isNative && !isHt &&
                              (config_.params.engineMode == EngineMode::WideStage71OBR ||
                               config_.params.engineMode == EngineMode::EaryRef ||
                               isDiscreteOnlyPinna);
        const float algY = ImGui::GetCursorPosY();
        ImGui::SetCursorPosX(px);
        ImGui::PushFont(fonts_.regular, compact ? typo::kBody : typo::kControlStrong);
        ImGui::TextColored(enabled ? ImVec4(0.84f, 0.89f, 0.96f, 1.0f) : ImVec4(0.50f, 0.56f, 0.66f, 1.0f), "7.1 环绕算法");
        ImGui::PopFont();
        ImGui::PushFont(fonts_.regular, typo::kCaption);
        const char* algNote = in71Mode ? "当前生效" : "虚拟 7.1 时生效";
        ImGui::SetCursorPos(ImVec2(px + inW - ImGui::CalcTextSize(algNote).x, algY + dp(1.0f)));
        if (in71Mode) ImGui::TextColored(ImVec4(0.15f, 0.85f, 0.96f, 1.0f), "%s", algNote);
        else          ImGui::TextDisabled("%s", algNote);
        ImGui::PopFont();

        ImGui::SetCursorPos(ImVec2(px, algY + (compact ? dp(21.0f) : dp(24.0f))));
        if (!enabled || isNative || isHt) ImGui::BeginDisabled();
        ImGui::PushFont(fonts_.regular, compact ? typo::kAction : typo::kControl);
        const char* algLbls[2] = {
            "SpatialStage",
            (inW < dp(430.0f)) ? "Eary Expander" : "Eary's Spatial Expander"
        };
        int algIdx = (preferred71Engine_ == EngineMode::EaryRef) ? 1 : 0;
        if (DolbySegmented("##adv_71_alg", algLbls, 2, &algIdx, inW, segBtnH, dpiScale_)) {
            preferred71Engine_ = (algIdx == 1) ? EngineMode::EaryRef : EngineMode::WideStage71OBR;
            if (in71Mode) {
                config_.params.engineMode = preferred71Engine_;
                changed = true;
            }
        }
        ImGui::PopFont();
        if (!enabled || isNative || isHt) ImGui::EndDisabled();
        ImGui::Dummy(ImVec2(0, compact ? dp(5.0f) : dp(8.0f)));
    }
#endif

    // Latency & Resolution Mode
    const bool latDisabled = !enabled || isNative || isStereo20 || isEaryMode;
    {
        const float latY = ImGui::GetCursorPosY();
        ImGui::SetCursorPosX(px);
        ImGui::PushFont(fonts_.regular, compact ? typo::kBody : typo::kControlStrong);
        ImGui::TextColored(latDisabled ? ImVec4(0.50f, 0.56f, 0.66f, 1.0f) : ImVec4(0.84f, 0.89f, 0.96f, 1.0f),
                           "延迟与解析模式");
        ImGui::PopFont();
        ImGui::SetCursorPos(ImVec2(px, latY + (compact ? dp(21.0f) : dp(24.0f))));
        if (latDisabled) ImGui::BeginDisabled();
        ImGui::PushFont(fonts_.regular, compact ? typo::kAction : typo::kControl);
        const char* latLbls[3] = { "低延迟 9.3ms", "平衡 20ms", "高解析 40ms" };
        int latIdx = static_cast<int>(config_.params.latencyMode);
        if (DolbySegmented("##adv_lat", latLbls, 3, &latIdx, inW, segBtnH, dpiScale_)) {
            config_.params.latencyMode = static_cast<LatencyMode>(latIdx);
            changed = true;
        }
        ImGui::PopFont();
        if (latDisabled) ImGui::EndDisabled();
        ImGui::Dummy(ImVec2(0, compact ? dp(6.0f) : dp(9.0f)));
    }

    // Surround Acoustic Fine-Tuning Sliders
    const SceneProfile defProf = ConfigStore::defaultSceneProfile(isGreen, curSlot);
    auto advSlider = [&](const char* sliderId, const char* lbl, const char* tip,
                         float* val, float vmin, float vmax, float vdef, const char* fmt, bool pctScale) {
        const float sRowY = ImGui::GetCursorPosY();
        ImGui::SetCursorPosX(px);
        ImGui::PushFont(fonts_.regular, compact ? typo::kBody : typo::kControlStrong);
        ImGui::Text("%s", lbl);
        if (tip && *tip && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled | ImGuiHoveredFlags_DelayShort)) {
            DolbyTooltip(tip, dpiScale_);
        }
        ImGui::PopFont();
        char vb[28];
        std::snprintf(vb, sizeof(vb), fmt, pctScale ? (*val * 100.0f) : *val);
        ImGui::PushFont(fonts_.mono ? fonts_.mono : fonts_.regular, typo::kBody);
        ImGui::SetCursorPos(ImVec2(px + inW - ImGui::CalcTextSize(vb).x, sRowY));
        ImGui::TextColored(ImVec4(0.15f, 0.85f, 0.96f, 1.0f), "%s", vb);
        ImGui::PopFont();
        ImGui::SetCursorPosX(px);
        if (DolbyHSlider(sliderId, inW, val, vmin, vmax, vdef, dpiScale_)) {
            changed = true;
        }
        if (tip && *tip && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled | ImGuiHoveredFlags_DelayShort)) {
            DolbyTooltip(tip, dpiScale_);
        }
        ImGui::Dummy(ImVec2(0, compact ? dp(4.0f) : dp(6.0f)));
    };

    if (isEaryMode) {
        if (!enabled) ImGui::BeginDisabled();
        advSlider("##adv_eary_leak", "中置泄漏", "正中能量向左右前场铺开",
                  &config_.params.earyLeakCenter, 0.0f, 1.5f, 0.00f, "%.2f", false);
        advSlider("##adv_eary_xtalk", "Crosstalk（串扰平滑）", "相邻声道轻微串扰过渡",
                  &config_.params.earyCrosstalk, 0.0f, 0.5f, 0.10f, "%.2f", false);
        advSlider("##adv_eary_rear", "Rear Bias（后置偏置）", "侧向与后置环绕能量倾向",
                  &config_.params.earyRearBias, 0.0f, 1.0f, 0.50f, "%.2f", false);
        advSlider("##adv_eary_lfe_hz", "LFE 分频点", nullptr,
                  &config_.params.earyLfeCutoffHz, 40.0f, 200.0f, 80.0f, "%.0f Hz", false);
        advSlider("##adv_eary_lfe_db", "LFE 增益", nullptr,
                  &config_.params.earyLfeLevelDb, -12.1f, 12.0f, 0.0f, "%+.1f dB", false);
        if (!enabled) ImGui::EndDisabled();
    } else {
        const bool isWideMode = enabled && !isNative &&
                                (isHt || config_.params.engineMode == EngineMode::WideStage3OA ||
                                 config_.params.engineMode == EngineMode::WideStage71OBR);
        const bool vocActive = enabled && (isWideMode || (isNative && !isHt));
        const bool diffAmbActive = enabled && !isNative && !isHt && !isDiscreteOnlyPinna &&
                                   (config_.params.engineMode == EngineMode::WideStage3OA) &&
                                   (config_.params.roomProfile != RoomProfile::Direct);

        if (!isWideMode) ImGui::BeginDisabled();
        advSlider("##adv_leak", "中置泄漏",
                  isWideMode ? "正中人声向左右前场铺开"
                             : (!enabled ? "开启环绕声虚拟后可调" : "仅全景声 / 虚拟 7.1 模式生效"),
                  &config_.params.leakCenter, 0.0f, 1.5f, defProf.leakCenter, "%.2f", false);
        if (!isWideMode) ImGui::EndDisabled();

        if (curSlot != SceneSlot::Movie) {
            if (!vocActive) ImGui::BeginDisabled();
            advSlider("##adv_voc", "人声直达清晰度",
                      vocActive ? "提升正中人声清晰度"
                                : (!enabled ? "开启环绕声虚拟后可调" : "仅全景声 / 虚拟 7.1 / 原生多声道生效"),
                      &config_.params.vocalDirectMix, 0.0f, 1.0f, defProf.vocalDirectMix, "%.0f%%", true);
            if (!vocActive) ImGui::EndDisabled();
        }

        if (!diffAmbActive) ImGui::BeginDisabled();
        advSlider("##adv_diff_amb", "房间混响融合度",
                  diffAmbActive ? "侧后方声场进入虚拟房间的混响比例"
                                : (!enabled ? "开启环绕声虚拟后可调" : "仅全景声 + 环境反射 / 混响生效"),
                  &config_.params.diffuseAmbientSend, 0.0f, 1.0f, defProf.diffuseAmbientSend, "%.0f%%", true);
        if (!diffAmbActive) ImGui::EndDisabled();

        ImGui::Dummy(ImVec2(0, dp(2.0f)));
        const bool shortTogLbl = (inW < dp(360.0f));
        if (!isWideMode) ImGui::BeginDisabled();
        ImGui::SetCursorPosX(px);
        ImGui::PushFont(fonts_.regular, compact ? typo::kBody : typo::kControl);
        if (DolbyToggle("##adv_bass_bp", &config_.params.bassBypassEnabled,
                        shortTogLbl ? "低频纯净保护 (80Hz)：已开" : "低频纯净保护（80Hz 立体声直达）：已开",
                        shortTogLbl ? "低频纯净保护 (80Hz)：已关" : "低频纯净保护（80Hz 立体声直达）：已关",
                        dpiScale_)) {
            changed = true;
        }
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled | ImGuiHoveredFlags_DelayShort)) {
            DolbyTooltip(isWideMode ? "80Hz 以下低频立体声直出，避免低音发散"
                                    : (!enabled ? "开启环绕声虚拟后可调" : "仅全景声 / 虚拟 7.1 上混模式生效"),
                         dpiScale_);
        }
        ImGui::PopFont();
        if (!isWideMode) ImGui::EndDisabled();
    }

    if (!isHt) {
        ImGui::Dummy(ImVec2(0, dp(6.0f)));
        const bool natLfeActive = enabled && isNative;
        const bool shortTogLbl = (inW < dp(360.0f));
        if (!natLfeActive) ImGui::BeginDisabled();
        ImGui::SetCursorPosX(px);
        ImGui::PushFont(fonts_.regular, compact ? typo::kBody : typo::kControl);
        if (DolbyToggle("##adv_lfe_dry", &config_.params.nativeLfeDryBypass,
                        shortTogLbl ? "原生 7.1 低音干声直出：已开" : "原生 7.1 低音干声直出（去房间混响尾）：已开",
                        shortTogLbl ? "原生 7.1 低音干声直出：已关" : "原生 7.1 低音干声直出（去房间混响尾）：已关",
                        dpiScale_)) {
            changed = true;
        }
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled | ImGuiHoveredFlags_DelayShort)) {
            DolbyTooltip(natLfeActive ? "低音炮声道绕过房间混响，保持紧实下潜"
                                      : (!enabled ? "开启环绕声虚拟后可调" : "接入原生 5.1/7.1 音频时生效"),
                         dpiScale_);
        }
        ImGui::PopFont();
        if (!natLfeActive) ImGui::EndDisabled();
    }

    if (isHt) {
        ImGui::Dummy(ImVec2(0, dp(6.0f)));
        const bool lfeTrimActive = enabled && !isNative && config_.params.bassBypassEnabled;
        if (!lfeTrimActive) ImGui::BeginDisabled();
        ImGui::SetCursorPosX(px);
        ImGui::PushFont(fonts_.regular, compact ? typo::kBody : typo::kControl);
        if (DolbyToggle("##adv_lfe_trim", &config_.params.lfeTrimMinus10Db,
                        "HDMI 功放 LFE -10 dB 校准：已开", "HDMI 功放 LFE -10 dB 校准：已关", dpiScale_)) {
            changed = true;
        }
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled | ImGuiHoveredFlags_DelayShort)) {
            DolbyTooltip(lfeTrimActive ? "适配 +10 dB 解码 LFE 的 AV 功放"
                                       : "仅家庭影院 2.0 上混模式生效",
                         dpiScale_);
        }
        ImGui::PopFont();
        if (!lfeTrimActive) ImGui::EndDisabled();
    }
}

// =============================================================================
// VIEW 1: 空间声场 (CONTEXT-AWARE 4-SCENE BLUE/GREEN HERO INTERFACE)
// =============================================================================
void SpatialStageApp::renderPageSoundstage(float width, float height) {
    ImGui::BeginChild("##page_stage", ImVec2(width, height), ImGuiChildFlags_None,
                      ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    ImDrawList* dl = ImGui::GetWindowDrawList();

    const bool compact = (height < dp(595.0f));
    const bool narrow = (width < dp(900.0f));
    const float padX = narrow ? dp(22.0f) : dp(34.0f);
    const float contentW = width - padX * 2.0f;
    const bool enabled = config_.params.spatialEnabled;
    const bool isHt = (config_.params.outputTarget != OutputTarget::Headphones);
    const bool missingVirtualSink = uiSnap_.audioInitialized && !uiSnap_.preflight.hasVirtualSink;
    const bool isNative = smokeForceGreen_ || (engine_.meters().activeNativeSurround.load(std::memory_order_relaxed) != 0);
    const bool isGreen = uiIsGreenMode_ && !isHt;
    const bool isStereo20 = !isNative && !isHt && (config_.params.engineMode == EngineMode::VirtualStereo20);
    const bool isEaryMode = !isNative && !isHt && (config_.params.engineMode == EngineMode::EaryRef);
    const SceneSlot curSlot = activeSceneSlot();

    // 1. Unified Page Header: Left [ Scene Title + Status Pill ] | Center [ Live App Strip + 全局应用 ] | Right [ 默认 ]
    const float topY = compact ? dp(12.0f) : dp(16.0f);
    const float hdrH = dp(36.0f);
    const float hdrCy = topY + hdrH * 0.5f;
    const float togH = std::round(28.0f * dpiScale_);

    const char* titleStr = missingVirtualSink ? "首次配置" : ConfigStore::sceneDisplayName(curSlot);
    ImGui::PushFont(fonts_.bold ? fonts_.bold : fonts_.regular, compact ? typo::kPageTitleCompact : typo::kPageTitle);
    const float titleW = ImGui::CalcTextSize(titleStr).x;
    const float titleH = ImGui::GetTextLineHeight();
    ImGui::SetCursorPos(ImVec2(padX, hdrCy - titleH * 0.5f));
    ImGui::Text("%s", titleStr);
    ImGui::PopFont();

    const int curPinnaId = std::clamp(config_.params.pinnaProfileId, 0, static_cast<int>(PinnaProfileId::Count) - 1);
    const auto curPinna = static_cast<PinnaProfileId>(curPinnaId);
    const bool hasCustomOrDiscPinna = !isHt && (curPinna != PinnaProfileId::ObrDefault);
    const bool hasCustom3OA = hasCustomOrDiscPinna && isPinna3OACapable(curPinna);
    const bool isDiscreteOnlyPinna = hasCustomOrDiscPinna && !hasCustom3OA;
    const bool isWetBrirActive = hasCustomOrDiscPinna && !hasCustom3OA && !earUi_.pinnaMetrics.isDryHrir;

    const std::string rawModeTag = missingVirtualSink ? std::string("未检测到虚拟声卡")
                        : (!enabled ? std::string("原声立体声直通")
                        : (isNative ? std::string("原生多声道直通")
                        : (isHt ? std::string("家庭影院多声道")
                        : (config_.params.engineMode == EngineMode::WideStage71OBR
                               ? std::string(hasCustomOrDiscPinna ? "离散 7.1 环绕" : "虚拟 7.1 环绕")
                        : (config_.params.engineMode == EngineMode::EaryRef
                               ? std::string("虚拟 7.1 · Eary's Spatial Expander")
                        : (config_.params.engineMode == EngineMode::VirtualStereo20
                               ? std::string(hasCustomOrDiscPinna ? "离散 2.0 音箱" : "虚拟 2.0 音箱")
                               : std::string(hasCustom3OA ? "3D 耳模全景声"
                                             : (isDiscreteOnlyPinna ? "离散 7.1 环绕" : "全景空间声场"))))))));

    float defW = 0.0f;
    float gmTotalW = 0.0f;
    float gmLblW = 0.0f;
    float gmLblH = 0.0f;
    const float gmGap = dp(8.0f);
    const float defGap = dp(16.0f);
    const float stripToGmGap = dp(14.0f);
    if (!missingVirtualSink) {
        SceneProfile liveScene{};
        ConfigStore::captureSceneProfile(liveScene, config_.params);
        const bool atDefault = ConfigStore::isSceneAtDefault(isGreen, curSlot, liveScene) &&
#ifdef SPATIALSTAGE_INTERNAL_AB_BENCH
                               (preferred71Engine_ == EngineMode::WideStage71OBR) &&
#endif
                               (!isHt || !config_.params.lfeTrimMinus10Db);
        ImGui::PushFont(fonts_.regular, typo::kAction);
        defW = std::max(dp(84.0f), ImGui::CalcTextSize("默认").x + dp(34.0f));
        ImGui::SetCursorPos(ImVec2(padX + contentW - defW, topY));
        if (atDefault) ImGui::BeginDisabled();
        if (DolbyOutlineButton("默认##scene_reset_btn", ImVec2(defW, hdrH), dpiScale_, !atDefault)) {
            resetCurrentSceneToDefault();
        }
        if (atDefault) ImGui::EndDisabled();
        ImGui::PopFont();

        ImGui::PushFont(fonts_.regular, typo::kControl);
        gmLblW = ImGui::CalcTextSize("全局应用").x;
        gmLblH = ImGui::GetTextLineHeight();
        const float gmTogW = CalcDolbyToggleWidth("", "", dpiScale_);
        gmTotalW = gmLblW + gmGap + gmTogW;
        ImGui::PopFont();
    }

    // Status pill right of Scene Title (arbitrated cleanly against centered App+Global routing cluster!)
    const float pillStartLocalX = titleW + dp(12.0f);
    const float minCenterClusterBudget = missingVirtualSink ? 0.0f : (dp(220.0f) + stripToGmGap + gmTotalW);
    const float maxPillTotalW = std::max(dp(96.0f), contentW - pillStartLocalX - dp(16.0f) - minCenterClusterBudget - defW - defGap);
    float actualPillW = 0.0f;
    ImGui::PushFont(fonts_.regular, typo::kBody);
    const float pillH = ImGui::GetTextLineHeight() + dp(7.0f);
    const ImVec2 winP0 = ImGui::GetWindowPos();
    const ImVec2 pillPos(winP0.x + padX + pillStartLocalX, winP0.y + hdrCy - pillH * 0.5f);
    const std::string modeTag = TruncateUtf8ToWidth(rawModeTag, std::max(dp(64.0f), maxPillTotalW - dp(22.0f)));
    const ImU32 pillCol = missingVirtualSink ? kColAmber
                        : (!enabled ? kColTextSecondary : (isNative ? kColGreen : kColCyan));
    DrawStatusPill(dl, pillPos, modeTag.c_str(), pillCol, dpiScale_, &actualPillW);
    ImGui::PopFont();

    // Centered Routing Cluster: [ Live Scene App Strip (wider up to 520dp!) ] + [ 全局应用 Toggle ]!
    if (!missingVirtualSink) {
        const float leftBound  = padX + pillStartLocalX + actualPillW + dp(16.0f);
        const float rightBound = padX + contentW - defW - defGap;
        const float maxClusterW = std::max(dp(220.0f), rightBound - leftBound);
        const float stripW = std::clamp(maxClusterW - gmTotalW - stripToGmGap, dp(180.0f), dp(520.0f));
        const float clusterW = stripW + stripToGmGap + gmTotalW;
        const float idealX = padX + (contentW - clusterW) * 0.5f;
        const float clusterX = std::clamp(idealX, leftBound, std::max(leftBound, rightBound - clusterW));

        const float stripH = dp(34.0f);
        ImGui::SetCursorPos(ImVec2(clusterX, hdrCy - stripH * 0.5f));
        renderLiveSceneAppStrip(curSlot, isGreen, stripW, stripH);

        const float gmX = clusterX + stripW + stripToGmGap;
        ImGui::PushFont(fonts_.regular, typo::kControl);
        ImGui::SetCursorPos(ImVec2(gmX, hdrCy - gmLblH * 0.5f));
        ImGui::TextColored(uiSnap_.globalModeRunning ? ImVec4(0.90f, 0.95f, 1.0f, 1.0f) : ImVec4(0.68f, 0.75f, 0.86f, 1.0f),
                           "全局应用");
        const char* globalTip = "接管全部系统音频；关闭则仅作用于已接入应用";
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
            DolbyTooltip(globalTip, dpiScale_);
        }
        ImGui::SetCursorPos(ImVec2(gmX + gmLblW + gmGap, hdrCy - togH * 0.5f));
        bool gmOn = uiSnap_.globalModeRunning;
        if (DolbyToggle("##hero_global_tog", &gmOn, "", "", dpiScale_)) {
            requestGlobalSpatialMode(gmOn, true);
        }
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
            DolbyTooltip(globalTip, dpiScale_);
        }
        ImGui::PopFont();
    }

    // 2. Two-Column Balanced Body: Left 2.5D Interactive Dome (42.5% narrow / 45% wide) | Right Scene Controls
    const float bodyY = compact ? dp(54.0f) : dp(70.0f);
    const float colGap = narrow ? dp(22.0f) : dp(36.0f);
    const float leftW = std::clamp((contentW - colGap) * (narrow ? 0.425f : 0.445f), dp(290.0f), dp(445.0f));
    const float rightX = padX + leftW + colGap;
    const float rightW = std::max(dp(340.0f), contentW - leftW - colGap);
    const float bodyAvailH = std::max(dp(320.0f), height - bodyY - dp(10.0f));

    bool changed = false;

    // ---- LEFT HERO: 2.5D Acoustic Dome (ALWAYS present across all 4 scenes!) ----
    const bool showEditableUpmixCapsules = !missingVirtualSink && enabled && !isNative && !isStereo20;
    const bool showExtraDistCapsule = !missingVirtualSink && enabled && !isHt && !isWetBrirActive && !showEditableUpmixCapsules;
    const float inputBlockH = showEditableUpmixCapsules
        ? (isEaryMode ? (compact ? dp(62.0f) : dp(74.0f)) : (compact ? dp(98.0f) : dp(116.0f)))
        : (showExtraDistCapsule ? (compact ? dp(80.0f) : dp(88.0f)) : dp(56.0f));
    const float domeH = std::clamp(bodyAvailH - inputBlockH - dp(8.0f), dp(215.0f), dp(392.0f));
    const float leftTopOffset = std::max(0.0f, (bodyAvailH - (domeH + inputBlockH + dp(8.0f))) * 0.42f);
    ImGui::SetCursorPos(ImVec2(padX, bodyY + leftTopOffset));
    if (drawSpatialRadar(leftW, domeH)) {
        changed = true;
    }

    // Bottom status / editable numeric capsules under dome
    hoverReadoutWidth_ = false;
    hoverReadoutDist_ = false;
    hoverReadoutAmb_ = false;
    const float readoutY = bodyY + leftTopOffset + domeH + dp(5.0f);
    const VirtualRoom curVr = config_.params.virtualRoom;
    const float distMinM = virtualRoomMinDistanceM(curVr);
    const float distMaxM = virtualRoomMaxDistanceM(curVr);
    const float distDefM = virtualRoomDefaultDistanceM(curVr);
    const bool distDimmed = isHt || isWetBrirActive;
    const bool useCompactCaps = compact || (leftW < dp(385.0f));

    auto drawCenterPill = [&](const char* txt, ImU32 bg, ImU32 bd, ImU32 fg, float yPos, float ph) {
        ImGui::PushFont(fonts_.regular, compact ? typo::kCaption : typo::kBody);
        const ImVec2 ts = ImGui::CalcTextSize(txt);
        const float pw = std::min(leftW, ts.x + dp(24.0f));
        ImGui::SetCursorPos(ImVec2(padX + (leftW - pw) * 0.5f, yPos));
        const ImVec2 cp0 = ImGui::GetCursorScreenPos();
        dl->AddRectFilled(cp0, ImVec2(cp0.x + pw, cp0.y + ph), bg, ph * 0.5f);
        dl->AddRect(cp0, ImVec2(cp0.x + pw, cp0.y + ph), bd, ph * 0.5f);
        dl->AddText(ImVec2(cp0.x + (pw - ts.x) * 0.5f, cp0.y + (ph - ts.y) * 0.5f), fg, txt);
        ImGui::PopFont();
    };

    auto drawStandaloneDistCapsule = [&](float yPos) {
        if (!showExtraDistCapsule) return;
        ImGui::PushID(capsuleEpoch_);
        ImGui::PushFont(fonts_.mono ? fonts_.mono : fonts_.regular, useCompactCaps ? typo::kCaption : typo::kAction);
        const float estW = CalcDolbyNumberCapsuleWidth("听音距离", "m", dpiScale_, useCompactCaps);
        const float distWheelStep = (curVr == VirtualRoom::ConcertHall) ? 0.2f : 0.1f;
        ImGui::SetCursorPos(ImVec2(padX + std::max(0.0f, (leftW - estW) * 0.5f), yPos));
        bool hovD = false;
        if (DolbyNumberCapsule("##in_dist_sub", "听音距离", "m",
                               &config_.params.listeningDistanceM, distMinM, distMaxM, distDefM, distWheelStep,
                               distInputBuf_, sizeof(distInputBuf_), isNative ? kColGreen : kColCyan, dpiScale_,
                               &hovD, nullptr, /*decimals=*/1, /*dimmed=*/distDimmed, /*compact=*/useCompactCaps)) {
            changed = true;
        }
        if (!distDimmed) hoverReadoutDist_ = hovD;
        ImGui::PopFont();
        ImGui::PopID();
    };

    if (missingVirtualSink) {
        drawCenterPill("安装虚拟声卡后点亮空间声场",
                       IM_COL32(62, 46, 18, 185), IM_COL32(251, 191, 36, 155), kColAmber, readoutY + dp(6.0f), dp(36.0f));
    } else if (!enabled) {
        const std::string offTxt = "原声立体声直通  ·  按 " +
            TrayAndHotkey::formatHotkeyLabel(config_.hotkeyModifiers, config_.hotkeyVk) + " 开启环绕";
        drawCenterPill(offTxt.c_str(), kColGlassBg, kColHairline, kColTextSecondary, readoutY + dp(6.0f), dp(36.0f));
    } else if (isNative) {
        const float ph = compact ? dp(30.0f) : dp(34.0f);
        drawCenterPill("检测到原生多声道 · 已跳过上混零延迟直通",
                       IM_COL32(20, 56, 44, 185), IM_COL32(52, 211, 153, 160), kColGreen,
                       showExtraDistCapsule ? readoutY : (readoutY + dp(6.0f)), ph);
        drawStandaloneDistCapsule(readoutY + ph + dp(7.0f));
    } else if (isStereo20) {
        const float ph = compact ? dp(30.0f) : dp(34.0f);
        drawCenterPill("声场宽度  ±30°（模拟前方双音箱）", kColGlassBg, kColHairlineMid, kColTextSecondary,
                       showExtraDistCapsule ? readoutY : (readoutY + dp(6.0f)), ph);
        drawStandaloneDistCapsule(readoutY + ph + dp(7.0f));
    } else {
        // Unified Blue 2.0 stereo upmix controls across ALL 4 scenes (Music / Movie / Game / Custom):
        //   Row 1 (Radar-draggable pair): [声场宽度 °] + [听音距离 m]
        //   Row 2 (Numerical control):    [空间氛围 %]
        const SceneProfile defProf = ConfigStore::defaultSceneProfile(false, curSlot);
        const bool isGame3A = (curSlot == SceneSlot::Game && config_.params.roomProfile == RoomProfile::Ambient);
        const float defWidthDeg = isGame3A ? 125.0f : defProf.stretchMaxDeg;
        const float defAmbPct = isGame3A ? 105.0f : std::round(defProf.ambienceAmount * 100.0f);
        const bool canAmb = !isEaryMode;
        const bool showDistCap = !isHt && !isWetBrirActive;
        ImGui::PushID(capsuleEpoch_);
        ImGui::PushFont(fonts_.mono ? fonts_.mono : fonts_.regular, useCompactCaps ? typo::kCaption : typo::kAction);
        const float estW1 = CalcDolbyNumberCapsuleWidth("声场宽度", "°", dpiScale_, useCompactCaps);
        const float estW2 = showDistCap ? CalcDolbyNumberCapsuleWidth("听音距离", "m", dpiScale_, useCompactCaps) : 0.0f;
        const float gapC  = showDistCap ? dp(useCompactCaps ? 8.0f : 10.0f) : 0.0f;
        const float totW  = estW1 + gapC + estW2;
        const float startX = padX + std::max(0.0f, (leftW - totW) * 0.5f);

        float actualW1 = estW1;
        ImGui::SetCursorPos(ImVec2(startX, readoutY));
        if (DolbyNumberCapsule("##in_width", "声场宽度", "°",
                               &config_.params.stretchMaxDeg, 30.0f, 135.0f, defWidthDeg, 5.0f,
                               widthInputBuf_, sizeof(widthInputBuf_), kColCyan, dpiScale_,
                               &hoverReadoutWidth_, &actualW1, /*decimals=*/0, /*dimmed=*/false, /*compact=*/useCompactCaps)) {
            changed = true;
        }

        if (showDistCap) {
            bool hovD = false;
            const float distWheelStep = (curVr == VirtualRoom::ConcertHall) ? 0.2f : 0.1f;
            ImGui::SetCursorPos(ImVec2(startX + actualW1 + gapC, readoutY));
            if (DolbyNumberCapsule("##in_dist", "听音距离", "m",
                                   &config_.params.listeningDistanceM, distMinM, distMaxM, distDefM, distWheelStep,
                                   distInputBuf_, sizeof(distInputBuf_), kColCyanBright, dpiScale_,
                                   &hovD, nullptr, /*decimals=*/1, /*dimmed=*/distDimmed, /*compact=*/useCompactCaps)) {
                changed = true;
            }
            if (!distDimmed) hoverReadoutDist_ = hovD;
        }

        const float capRowH = useCompactCaps ? dp(33.0f) : dp(40.0f);
        float hintY = readoutY + capRowH + dp(6.0f);
        if (canAmb) {
            const float row2Y = readoutY + capRowH + dp(useCompactCaps ? 6.0f : 8.0f);
            const float estAmbW = CalcDolbyNumberCapsuleWidth("空间氛围", "%", dpiScale_, useCompactCaps);
            float ambPct = std::round(config_.params.ambienceAmount * 100.0f);
            ImGui::SetCursorPos(ImVec2(padX + std::max(0.0f, (leftW - estAmbW) * 0.5f), row2Y));
            if (DolbyNumberCapsule("##in_amb", "空间氛围", "%",
                                   &ambPct, 0.0f, 150.0f, defAmbPct, 5.0f,
                                   ambInputBuf_, sizeof(ambInputBuf_), kColViolet, dpiScale_,
                                   &hoverReadoutAmb_, nullptr, /*decimals=*/0, /*dimmed=*/false, /*compact=*/useCompactCaps)) {
                config_.params.ambienceAmount = std::clamp(ambPct * 0.01f, 0.0f, 1.5f);
                changed = true;
            }
            hintY = row2Y + capRowH + dp(5.0f);
        }
        ImGui::PopFont();
        ImGui::PopID();

        ImGui::PushFont(fonts_.regular, useCompactCaps ? typo::kAxisTick : typo::kCaption);
        const char* hintTxt = showDistCap ? "拖动蓝弧调宽度 · 虚环调距离 · 点击数值输入"
                                          : "拖动蓝弧调宽度 · 点击数值直接输入";
        const ImVec2 hts = ImGui::CalcTextSize(hintTxt);
        ImGui::SetCursorPos(ImVec2(padX + std::max(0.0f, (leftW - hts.x) * 0.5f), hintY));
        ImGui::TextColored(ImVec4(0.56f, 0.64f, 0.76f, 0.92f), "%s", hintTxt);
        ImGui::PopFont();
    }

    // ---- RIGHT COLUMN: Stable top-anchored layout (fallback scroll only if tiny height + banners) ----
    // Oversize the child clip rect slightly so 1.55px strokes & glow on top/bottom toggles NEVER clip!
    const float colPadX = dp(2.0f);
    const float colPadTop = compact ? dp(4.0f) : dp(6.0f);
    const float rightStartY = bodyY + (compact ? dp(2.0f) : dp(8.0f));
    const float rightAvailH = std::max(dp(260.0f), height - rightStartY - dp(10.0f));
    const ImGuiWindowFlags rightColFlags = soundstageAdvOpen_
        ? (ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse)
        : ImGuiWindowFlags_None;
    ImGui::SetCursorPos(ImVec2(rightX - colPadX, rightStartY - colPadTop));
    ImGui::BeginChild("##stage_right_col", ImVec2(rightW + colPadX * 2.0f, rightAvailH + colPadTop),
                      ImGuiChildFlags_None, rightColFlags);
    if (compact) ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(dp(8.0f), dp(4.0f)));
    ImDrawList* rdl = ImGui::GetWindowDrawList();
    const float rw = std::max(dp(200.0f), ImGui::GetContentRegionAvail().x - colPadX * 2.0f);

    // ---- MISSING VIRTUAL SINK: REPLACE RIGHT CONTROL PANEL WITH SPACIOUS 3-STEP ONBOARDING CARD ----
    if (missingVirtualSink) {
        renderSoundstageOnboardingCard(rdl, colPadX, colPadTop, rw);
        if (compact) ImGui::PopStyleVar();
        ImGui::EndChild();
        ImGui::EndChild();
        return;
    }

    // ---- ROW 1: SURROUND MASTER ROW + SLIM SUBTITLE + RIGHT-ALIGNED [高级调音]/[收起高级] DRAWER TOGGLE ----
    // Calibrated for 3-row Surround glass card with ZERO scrollbar at 1020x670, 595dp cliff, 1080p@125% & 1320x840@100%!
    const float air = std::clamp((rightAvailH - dp(470.0f)) / dp(115.0f), 0.0f, 1.0f);
    const float secGap = compact ? dp(7.0f) : dp(12.0f + 16.0f * air);
    const float peerHeadingSize = (compact || narrow) ? typo::kBrandTitle : typo::kHeroTitle;
    const char* masterTitle = isHt ? "家庭影院环绕" : "环绕声虚拟";
    const float masterRowY = colPadTop + (compact ? 0.0f : dp(8.0f * air));
    ImGui::PushFont(fonts_.bold ? fonts_.bold : fonts_.regular, peerHeadingSize);
    const float masterTitleH = ImGui::GetTextLineHeight();
    const float masterTitleW = ImGui::CalcTextSize(masterTitle).x;
    const float masterRowH = std::max(masterTitleH, togH);
    ImGui::SetCursorPos(ImVec2(colPadX, masterRowY + (masterRowH - masterTitleH) * 0.5f));
    ImGui::Text("%s", masterTitle);
    ImGui::PopFont();

    ImGui::SetCursorPos(ImVec2(colPadX + masterTitleW + dp(12.0f), masterRowY + (masterRowH - togH) * 0.5f));
    bool spOn = config_.params.spatialEnabled;
    ImGui::PushFont(fonts_.regular, typo::kControl);
    if (DolbyToggle("##hero_master_sp", &spOn, "开", "关", dpiScale_)) {
        toggleSpatialEnabled(true);
    }
    ImGui::PopFont();

    // Right-aligned [高级调音 ▾] / [收起高级 ▴] drawer toggle button (crisp vector chevron, zero Unicode tofu!)
    {
        const SceneProfile defScene = ConfigStore::defaultSceneProfile(isGreen, curSlot);
        const VirtualRoom expectedVr = (curSlot == SceneSlot::Game && config_.params.roomProfile == RoomProfile::Ambient)
            ? VirtualRoom::CinemaHall : defScene.virtualRoom;
        const float expectedDistM = (curSlot == SceneSlot::Game && config_.params.roomProfile == RoomProfile::Ambient)
            ? virtualRoomDefaultDistanceM(VirtualRoom::CinemaHall) : defScene.listeningDistanceM;
        const bool advHasMods =
            (!isHt && !isNative && (config_.params.latencyMode != defScene.latencyMode)) ||
            (!isHt && !isNative && std::abs(config_.params.leakCenter - defScene.leakCenter) > 0.01f) ||
            (!isHt && std::abs(config_.params.diffuseAmbientSend - defScene.diffuseAmbientSend) > 0.01f) ||
            (!isHt && (curSlot == SceneSlot::Movie || curSlot == SceneSlot::Game) &&
             (config_.params.virtualRoom != expectedVr ||
              std::abs(config_.params.listeningDistanceM - expectedDistM) > 0.02f ||
              (!isNative && config_.params.engineMode != defScene.engineMode))) ||
            (config_.params.bassBypassEnabled != defScene.bassBypassEnabled) ||
            (!isHt && config_.params.nativeLfeDryBypass != defScene.nativeLfeDryBypass) ||
            (isHt && config_.params.lfeTrimMinus10Db) ||
            (config_.params.engineMode == EngineMode::EaryRef);

        const char* advLbl = soundstageAdvOpen_ ? "收起高级" : "高级调音";
        ImGui::PushFont(fonts_.regular, typo::kCaption);
        const ImVec2 lblTs = ImGui::CalcTextSize(advLbl);
        const float chevSpan = dp(14.0f);
        const float advBtnW = lblTs.x + dp(20.0f) + chevSpan;
        const float advBtnH = dp(26.0f);
        const float advBtnX = colPadX + rw - advBtnW;
        const float advBtnY = masterRowY + (masterRowH - advBtnH) * 0.5f;
        ImGui::SetCursorPos(ImVec2(advBtnX, advBtnY));
        const ImVec2 bp0 = ImGui::GetCursorScreenPos();
        const ImVec2 bp1(bp0.x + advBtnW, bp0.y + advBtnH);
        const bool advClicked = ImGui::InvisibleButton("##stage_adv_toggle", ImVec2(advBtnW, advBtnH));
        const bool advHov = ImGui::IsItemHovered();
        const bool advAct = ImGui::IsItemActive();
        const bool advHl = soundstageAdvOpen_ || advHasMods;
        const ImU32 bgCol = advAct ? IM_COL32(38, 216, 246, 56)
                          : (advHl ? IM_COL32(38, 216, 246, advHov ? 46 : 30)
                                   : (advHov ? IM_COL32(255, 255, 255, 20) : IM_COL32(255, 255, 255, 9)));
        const ImU32 bdCol = advHl ? IM_COL32(38, 216, 246, advHov ? 225 : 175)
                                  : (advHov ? IM_COL32(255, 255, 255, 110) : kColHairlineMid);
        const ImU32 fgCol = advHl ? kColCyanBright : (advHov ? kColTextPrimary : kColTextSecondary);
        const float r = dp(7.0f);
        rdl->AddRectFilled(bp0, bp1, bgCol, r);
        rdl->AddRect(bp0, bp1, bdCol, r, 0, 1.0f);
        const float contentTotalW = lblTs.x + dp(5.0f) + dp(9.0f);
        const float contentStartX = bp0.x + (advBtnW - contentTotalW) * 0.5f;
        const float bcy = bp0.y + advBtnH * 0.5f;
        rdl->AddText(ImVec2(contentStartX, bcy - lblTs.y * 0.5f), fgCol, advLbl);
        DrawVectorIcon(rdl, soundstageAdvOpen_ ? VectorIcon::ChevronUp : VectorIcon::ChevronDown,
                       ImVec2(contentStartX + lblTs.x + dp(9.5f), bcy), dp(4.8f), fgCol, dpiScale_);
        if (advHov) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        if (advClicked) {
            soundstageAdvOpen_ = !soundstageAdvOpen_;
        }
        ImGui::PopFont();
    }

    // Slim listening reminder directly underneath 环绕声虚拟 (keeps right edge free for [高级调音]!)
    const float subY = masterRowY + masterRowH + dp(2.0f);
    const float subH = compact ? dp(16.0f) : dp(17.0f);
    {
        ImGui::PushFont(fonts_.regular, compact ? typo::kAxisTick : typo::kCaptionTight);
        const float hintH = ImGui::GetTextLineHeight();
        const float textY = subY + (subH - hintH) * 0.5f;
        const float iconSpan = dp(17.0f);
        ImGui::SetCursorPos(ImVec2(colPadX, textY));
        const ImVec2 subScr = ImGui::GetCursorScreenPos();
        if (!isHt) {
            DrawVectorIcon(rdl, VectorIcon::Headphones, ImVec2(subScr.x + dp(6.0f), subScr.y + hintH * 0.50f),
                           dp(5.5f), enabled ? kColCyan : kColTextMuted, dpiScale_);
            ImGui::SetCursorPos(ImVec2(colPadX + iconSpan, textY));
            ImGui::TextColored(enabled ? ImVec4(0.68f, 0.80f, 0.92f, 0.96f) : ImVec4(0.56f, 0.64f, 0.76f, 0.90f),
                               "开启时必须佩戴耳机聆听");
        } else {
            DrawVectorIcon(rdl, VectorIcon::HomeTheater, ImVec2(subScr.x + dp(6.0f), subScr.y + hintH * 0.50f),
                           dp(5.5f), enabled ? kColCyan : kColTextMuted, dpiScale_);
            ImGui::SetCursorPos(ImVec2(colPadX + iconSpan, textY));
            ImGui::TextColored(ImVec4(0.62f, 0.72f, 0.84f, 0.95f), "输出至多声道物理音箱");
        }
        ImGui::PopFont();
    }

    // ---- ROW 2: CONTEXT-AWARE SURROUND GLASS CARD (EXPANDABLE INTO FULL-HEIGHT ADVANCED DRAWER!) ----
    const float cardInPad = compact ? dp(12.0f) : dp(15.0f);
    const float grpPadY = compact ? dp(7.0f) : dp(10.0f);
    const float lblToSeg = compact ? dp(19.0f) : dp(22.0f);
    const float segBtnH = compact ? dp(28.0f) : dp(33.0f);
    const float interRowGap = compact ? dp(7.0f) : dp(9.0f);
    const float grpStartY = subY + subH + (compact ? dp(3.0f) : dp(4.0f + 6.0f * air));
    const ImVec2 grpScrP0 = ImVec2(ImGui::GetWindowPos().x + colPadX, ImGui::GetWindowPos().y + grpStartY);

    // Explicit UI-order mapping for 房间反射 [直达声(0) | 环境反射(1) | 混响(2)] <-> RoomProfile { Ambient=0, Direct=1, Reverberant=2 }
    auto roomProfileToUiIndex = [](RoomProfile rp) noexcept -> int {
        switch (rp) {
            case RoomProfile::Direct:      return 0;
            case RoomProfile::Ambient:     return 1;
            case RoomProfile::Reverberant: return 2;
            default:                       return 1;
        }
    };
    auto uiIndexToRoomProfile = [](int idx) noexcept -> RoomProfile {
        switch (idx) {
            case 0:  return RoomProfile::Direct;
            case 2:  return RoomProfile::Reverberant;
            default: return RoomProfile::Ambient;
        }
    };

    // Shared helper: Virtual Soundstage selector (exact SetCursorPosY layout -> zero ItemSpacing bloat!)
    auto drawVirtualSoundstageSelector = [&](float px, float inW, bool showPinnaPill) {
        const bool modeDisabled = !enabled || isNative || isHt;
        const float modeLblY = ImGui::GetCursorPosY();
        ImGui::SetCursorPosX(px);
        ImGui::PushFont(fonts_.regular, compact ? typo::kBody : typo::kControlStrong);
        ImGui::TextColored(modeDisabled ? ImVec4(0.50f, 0.56f, 0.66f, 1.0f) : ImVec4(0.84f, 0.89f, 0.96f, 1.0f), "虚拟声场");
        ImGui::PopFont();
        if (enabled && isNative) {
            ImGui::PushFont(fonts_.regular, typo::kCaption);
            const char* nt = "原生多声道直通中，无需上混";
            ImGui::SetCursorPos(ImVec2(px + inW - ImGui::CalcTextSize(nt).x, modeLblY + dp(1.0f)));
            ImGui::TextColored(ImVec4(0.20f, 0.86f, 0.58f, 1.0f), "%s", nt);
            ImGui::PopFont();
        } else if (showPinnaPill && !isHt && !isNative && hasCustomOrDiscPinna) {
            renderPinnaQuickPill(px + inW, modeLblY,
                                 std::min(dp(220.0f), inW - dp(84.0f)), "mode", compact);
        }
        ImGui::SetCursorPos(ImVec2(px, modeLblY + lblToSeg));
        if (modeDisabled) ImGui::BeginDisabled();
        ImGui::PushFont(fonts_.regular, compact ? typo::kAction : typo::kControl);
        const char* modeLbls[3] = { "全景声", "虚拟 7.1", "虚拟 2.0 音箱" };
        int modeUiIdx = 0;
        if (config_.params.engineMode == EngineMode::WideStage71OBR || config_.params.engineMode == EngineMode::EaryRef) {
            modeUiIdx = 1;
        } else if (config_.params.engineMode == EngineMode::VirtualStereo20) {
            modeUiIdx = 2;
        } else if (isDiscreteOnlyPinna) {
            modeUiIdx = 1;
        }
        const uint8_t modeDisMask[3] = { static_cast<uint8_t>(isDiscreteOnlyPinna ? 1 : 0), 0, 0 };
        const char* modeDisTips[3] = {
            "离散耳模仅支持 7.1 / 2.0，需默认引擎或球面 .sofa",
            nullptr, nullptr
        };
        if (DolbySegmented("##hero_mode_seg", modeLbls, 3, &modeUiIdx, inW, segBtnH, dpiScale_,
                           isDiscreteOnlyPinna ? modeDisMask : nullptr,
                           isDiscreteOnlyPinna ? modeDisTips : nullptr)) {
            if (modeUiIdx == 0)      config_.params.engineMode = EngineMode::WideStage3OA;
            else if (modeUiIdx == 1) config_.params.engineMode = preferred71Engine_;
            else                     config_.params.engineMode = EngineMode::VirtualStereo20;
            changed = true;
        }
        ImGui::PopFont();
        if (modeDisabled) ImGui::EndDisabled();
        ImGui::SetCursorPos(ImVec2(px, modeLblY + lblToSeg + segBtnH));
    };

    // Shared helper: Row 2「虚拟房间」[听音室 | 影院 | 音乐厅] + Row 3「房间反射」[直达声 | 环境反射 | 混响]
    auto drawCompactRoomCards = [&](float px, float inW, bool showPinnaPill) {
        const bool roomDisabled = !enabled || isHt;

        // ---- Row A: 虚拟房间 (听音室 | 影院 | 音乐厅) — completely decoupled from RoomProfile::Direct! ----
        const float vrLblY = ImGui::GetCursorPosY();
        ImGui::SetCursorPosX(px);
        ImGui::PushFont(fonts_.regular, compact ? typo::kBody : typo::kControlStrong);
        ImGui::TextColored(roomDisabled ? ImVec4(0.50f, 0.56f, 0.66f, 1.0f) : ImVec4(0.84f, 0.89f, 0.96f, 1.0f), "虚拟房间");
        ImGui::PopFont();
        if (showPinnaPill && isGreen) {
            renderPinnaQuickPill(px + inW, vrLblY,
                                 std::min(dp(210.0f), inW - dp(92.0f)), "room", compact);
        }
        ImGui::SetCursorPos(ImVec2(px, vrLblY + lblToSeg));
        if (roomDisabled) ImGui::BeginDisabled();
        ImGui::PushFont(fonts_.regular, compact ? typo::kAction : typo::kControl);
        const char* vrLbls[3] = { "听音室", "影院", "音乐厅" };
        int vrUiIdx = std::clamp(static_cast<int>(config_.params.virtualRoom), 0, 2);
        const uint8_t vrDisMask[3] = { 1, 1, 1 };
        const char* brirVrTip = "BRIR 已含房间混响，可在「听觉」页调尾长";
        const char* vrDisTips[3] = { brirVrTip, brirVrTip, brirVrTip };
        if (DolbySegmented("##hero_vroom_seg", vrLbls, 3, &vrUiIdx, inW, segBtnH, dpiScale_,
                           isWetBrirActive ? vrDisMask : nullptr,
                           isWetBrirActive ? vrDisTips : nullptr)) {
            switchVirtualRoom(static_cast<VirtualRoom>(std::clamp(vrUiIdx, 0, 2)));
            changed = true;
        }
        ImGui::PopFont();
        if (roomDisabled) ImGui::EndDisabled();

        // ---- Row B: 房间反射 (直达声 | 环境反射 | 混响) ----
        const float rfLblY = vrLblY + lblToSeg + segBtnH + interRowGap;
        ImGui::SetCursorPos(ImVec2(px, rfLblY));
        ImGui::PushFont(fonts_.regular, compact ? typo::kBody : typo::kControlStrong);
        ImGui::TextColored(roomDisabled ? ImVec4(0.50f, 0.56f, 0.66f, 1.0f) : ImVec4(0.84f, 0.89f, 0.96f, 1.0f), "房间反射");
        ImGui::PopFont();
        if (!isHt && hasCustomOrDiscPinna) {
            ImGui::PushFont(fonts_.regular, typo::kCaption);
            const char* rTag = isWetBrirActive
                                   ? "文件自带房间混响"
                                   : (hasCustom3OA
                                          ? "3D 耳模 · 物理房间"
                                          : "干声耳模 · 合成早反射");
            const std::string rDisp = TruncateUtf8ToWidth(rTag, std::max(dp(72.0f), inW - dp(96.0f)));
            ImGui::SetCursorPos(ImVec2(px + inW - ImGui::CalcTextSize(rDisp.c_str()).x, rfLblY + dp(1.0f)));
            ImGui::TextColored(isWetBrirActive ? ImVec4(0.98f, 0.78f, 0.35f, 0.96f)
                                               : ImVec4(0.52f, 0.80f, 0.95f, 0.92f), "%s", rDisp.c_str());
            ImGui::PopFont();
        }
        ImGui::SetCursorPos(ImVec2(px, rfLblY + lblToSeg));
        if (roomDisabled) ImGui::BeginDisabled();
        ImGui::PushFont(fonts_.regular, compact ? typo::kAction : typo::kControl);
        const char* refLbls[3] = { "直达声", "环境反射", "混响" };
        int refUiIdx = roomProfileToUiIndex(config_.params.roomProfile);
        const uint8_t brirDisMask[3] = { 1, 1, 1 };
        const char* brirTip = "BRIR 已含房间混响，可在「听觉」页调尾长";
        const char* brirDisTips[3] = { brirTip, brirTip, brirTip };
        if (DolbySegmented("##hero_room_seg", refLbls, 3, &refUiIdx, inW, segBtnH, dpiScale_,
                           isWetBrirActive ? brirDisMask : nullptr,
                           isWetBrirActive ? brirDisTips : nullptr)) {
            config_.params.roomProfile = uiIndexToRoomProfile(refUiIdx);
            changed = true;
        }
        ImGui::PopFont();
        if (roomDisabled) ImGui::EndDisabled();
        ImGui::SetCursorPos(ImVec2(px, rfLblY + lblToSeg + segBtnH));
    };

    // Shared helper: 2-Column Side-by-Side Native 7.1 Bass & Surround Trim Sliders
    auto drawNative71Sliders = [&](float px, float inW) {
        const float slGap = dp(16.0f);
        const float halfW = std::floor((inW - slGap) * 0.5f);
        const float rowY = ImGui::GetCursorPosY();
        if (!enabled) ImGui::BeginDisabled();

        ImGui::SetCursorPos(ImVec2(px, rowY));
        ImGui::PushFont(fonts_.regular, typo::kControl);
        ImGui::Text("重低音音量");
        ImGui::PopFont();
        char bBuf[20];
        std::snprintf(bBuf, sizeof(bBuf), "%+.1f dB", config_.params.nativeLfeGainDb);
        ImGui::PushFont(fonts_.mono ? fonts_.mono : fonts_.regular, typo::kBody);
        ImGui::SameLine();
        ImGui::SetCursorPosX(px + halfW - ImGui::CalcTextSize(bBuf).x);
        ImGui::TextColored(ImVec4(0.20f, 0.86f, 0.58f, 1.0f), "%s", bBuf);
        ImGui::PopFont();
        ImGui::SetCursorPos(ImVec2(px, rowY + dp(25.0f)));
        if (DolbyHSlider("##n71_lfe", halfW, &config_.params.nativeLfeGainDb, -6.0f, 6.0f, 0.0f, dpiScale_)) {
            changed = true;
        }

        const float rx2 = px + halfW + slGap;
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

    // Shared helper: Primary Scene Surround Controls (exact SetCursorPosY spacing -> zero ItemSpacing bloat!)
    auto drawPrimarySceneControls = [&](float px, float inW, bool expanded) {
        if (curSlot == SceneSlot::Music) {
            drawVirtualSoundstageSelector(px, inW, true);
            ImGui::SetCursorPosY(ImGui::GetCursorPosY() + interRowGap);
            drawCompactRoomCards(px, inW, true);
        } else if (curSlot == SceneSlot::Movie) {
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
            const float movLblY = ImGui::GetCursorPosY();
            ImGui::SetCursorPosX(px);
            ImGui::PushFont(fonts_.regular, compact ? typo::kBody : typo::kControlStrong);
            ImGui::TextColored(!movStyleDisabled ? ImVec4(0.84f, 0.89f, 0.96f, 1.0f) : ImVec4(0.50f, 0.56f, 0.66f, 1.0f), "观影风格");
            ImGui::PopFont();
            if (isGreen || hasCustomOrDiscPinna) {
                renderPinnaQuickPill(px + inW, movLblY,
                                     std::min(dp(210.0f), inW - dp(84.0f)), "mov", compact);
            }
            ImGui::SetCursorPos(ImVec2(px, movLblY + (compact ? dp(21.0f) : dp(24.0f))));
            if (movStyleDisabled) ImGui::BeginDisabled();
            ImGui::PushFont(fonts_.regular, compact ? typo::kAction : typo::kControl);
            const char* movLbls[3] = { "标准影院", "清晰对白", "深夜模式" };
            if (DolbySegmented("##mov_style", movLbls, 3, &movIdx, inW, segBtnH, dpiScale_)) {
                config_.params.roomProfile = RoomProfile::Ambient;
                if (!isGreen) {
                    config_.params.latencyMode = LatencyMode::VideoLowLatency;
                    config_.params.stretchMaxDeg = 90.0f;
                }
                auto& spMov = activeSceneProfileMut();
                const bool canAutoLink = !config_.params.flavorEqEnabled || spMov.movieEqAutoLinked;
                if (movIdx == 0) {
                    config_.params.vocalDirectMix = stdVoc;
                    config_.params.levelerStrength = LevelerStrength::Off;
                    if (spMov.movieEqAutoLinked) {
                        applySceneFlavorPreset(EqPresetId::None, false, false);
                    }
                } else if (movIdx == 1) {
                    config_.params.vocalDirectMix = 0.60f;
                    config_.params.levelerStrength = LevelerStrength::Off;
                    if (canAutoLink) {
                        applySceneFlavorPreset(EqPresetId::MovieDialogue, false, false);
                        activeSceneProfileMut().movieEqAutoLinked = true;
                    }
                } else {
                    config_.params.vocalDirectMix = isGreen ? 0.25f : 0.30f;
                    config_.params.levelerStrength = LevelerStrength::Medium;
                    if (canAutoLink) {
                        applySceneFlavorPreset(EqPresetId::MovieLateNight, false, false);
                        activeSceneProfileMut().movieEqAutoLinked = true;
                    }
                }
                changed = true;
            }
            ImGui::PopFont();
            if (movStyleDisabled) ImGui::EndDisabled();

            const bool movVocDisabled = !enabled || isStereo20 || isEaryMode || (isHt && isNative);
            const char* movVocDisabledTip = !enabled ? "开启环绕声虚拟后可调" : "开启全景声或虚拟 7.1 后可调";
            ImGui::Dummy(ImVec2(0, compact ? dp(6.0f) : dp(10.0f)));
            if (movVocDisabled) ImGui::BeginDisabled();
            ImGui::SetCursorPosX(px);
            ImGui::PushFont(fonts_.regular, compact ? typo::kBody : typo::kControlStrong);
            ImGui::Text("人声对白增强");
            if (movVocDisabled && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled | ImGuiHoveredFlags_DelayShort)) {
                DolbyTooltip(movVocDisabledTip, dpiScale_);
            }
            ImGui::PopFont();
            char vBuf[16];
            std::snprintf(vBuf, sizeof(vBuf), "%.0f%%", config_.params.vocalDirectMix * 100.0f);
            ImGui::SameLine();
            ImGui::PushFont(fonts_.mono ? fonts_.mono : fonts_.regular, typo::kBody);
            ImGui::SetCursorPosX(px + inW - ImGui::CalcTextSize(vBuf).x);
            ImGui::TextColored(ImVec4(0.15f, 0.85f, 0.96f, 1.0f), "%s", vBuf);
            ImGui::PopFont();
            ImGui::SetCursorPosX(px);
            if (DolbyHSlider("##mov_voc", inW, &config_.params.vocalDirectMix, 0.0f, 1.0f, stdVoc, dpiScale_)) {
                changed = true;
            }
            if (movVocDisabled && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled | ImGuiHoveredFlags_DelayShort)) {
                DolbyTooltip(movVocDisabledTip, dpiScale_);
            }
            if (movVocDisabled) ImGui::EndDisabled();
        } else if (curSlot == SceneSlot::Game) {
            const float gmLblY = ImGui::GetCursorPosY();
            ImGui::SetCursorPosX(px);
            ImGui::PushFont(fonts_.regular, compact ? typo::kBody : typo::kControlStrong);
            ImGui::TextColored(enabled ? ImVec4(0.84f, 0.89f, 0.96f, 1.0f) : ImVec4(0.50f, 0.56f, 0.66f, 1.0f), "游戏模式");
            ImGui::PopFont();
            if (isGreen || hasCustomOrDiscPinna) {
                renderPinnaQuickPill(px + inW, gmLblY,
                                     std::min(dp(210.0f), inW - dp(84.0f)), "game", compact);
            }
            ImGui::SetCursorPos(ImVec2(px, gmLblY + (compact ? dp(21.0f) : dp(24.0f))));

            const bool gameRoomDisabled = !enabled || isHt;
            if (gameRoomDisabled) ImGui::BeginDisabled();
            ImGui::PushFont(fonts_.regular, compact ? typo::kAction : typo::kControl);
            const char* gmLbls[2] = { "竞技定位", "3A 沉浸" };
            int gmIdx = (config_.params.roomProfile == RoomProfile::Direct) ? 0
                      : ((config_.params.roomProfile == RoomProfile::Ambient) ? 1 : -1);
            const uint8_t gameBrirMask[2] = { 1, 1 };
            const char* gameBrirTip = "BRIR 已含房间混响，可在「听觉」页调尾长";
            const char* gameBrirTips[2] = { gameBrirTip, gameBrirTip };
            if (DolbySegmented("##game_style", gmLbls, 2, &gmIdx, inW, segBtnH, dpiScale_,
                               isWetBrirActive ? gameBrirMask : nullptr,
                               isWetBrirActive ? gameBrirTips : nullptr)) {
                if (gmIdx == 0) {
                    config_.params.roomProfile = RoomProfile::Direct;
                    config_.params.virtualRoom = VirtualRoom::ListeningRoom;
                    config_.params.listeningDistanceM = virtualRoomDefaultDistanceM(VirtualRoom::ListeningRoom);
                    if (!isGreen) {
                        config_.params.latencyMode = LatencyMode::VideoLowLatency;
                        config_.params.stretchMaxDeg = 90.0f;
                        config_.params.ambienceAmount = 0.70f;
                    }
                } else {
                    config_.params.roomProfile = RoomProfile::Ambient;
                    config_.params.virtualRoom = VirtualRoom::CinemaHall;
                    config_.params.listeningDistanceM = virtualRoomDefaultDistanceM(VirtualRoom::CinemaHall);
                    if (!isGreen) {
                        config_.params.latencyMode = LatencyMode::VideoLowLatency;
                        config_.params.stretchMaxDeg = 125.0f;
                        config_.params.ambienceAmount = 1.05f;
                    }
                }
                seedLastDistForActiveScene();
                ++capsuleEpoch_;
                changed = true;
            }
            ImGui::PopFont();
            if (gameRoomDisabled) ImGui::EndDisabled();

            if (isGreen) {
                ImGui::Dummy(ImVec2(0, compact ? dp(6.0f) : dp(10.0f)));
                drawNative71Sliders(px, inW);
                if (!isHt && !expanded) {
                    ImGui::Dummy(ImVec2(0, compact ? dp(4.0f) : dp(6.0f)));
                    ImGui::SetCursorPosX(px);
                    ImGui::PushFont(fonts_.regular, typo::kCaption);
                    DrawWrappedTextUtf8("请勿与游戏内置 3D 音频或 Windows 空间音效同时开启",
                                        inW, ImVec4(0.56f, 0.64f, 0.76f, 0.90f), dp(2.0f));
                    ImGui::PopFont();
                }
            } else if (!isHt && !expanded) {
                ImGui::Dummy(ImVec2(0, compact ? dp(5.0f) : dp(8.0f)));
                ImGui::SetCursorPosX(px);
                ImGui::PushFont(fonts_.regular, typo::kCaption);
                DrawWrappedTextUtf8("关闭环绕声虚拟可获最低延迟；开启可获最佳定位\n"
                                    "请勿与游戏内置 3D 音频或 Windows 空间音效同时开启",
                                    inW, ImVec4(0.56f, 0.64f, 0.76f, 0.90f), dp(3.0f));
                ImGui::PopFont();
            }
        } else {
            if (!isGreen) {
                drawVirtualSoundstageSelector(px, inW, true);
                ImGui::SetCursorPosY(ImGui::GetCursorPosY() + interRowGap);
                drawCompactRoomCards(px, inW, true);
            } else {
                drawCompactRoomCards(px, inW, true);
                ImGui::SetCursorPosY(ImGui::GetCursorPosY() + interRowGap);
                drawNative71Sliders(px, inW);
            }
        }
    };

    // ---- EXPANDED SURROUND ADVANCED DRAWER (FILLS RIGHT COLUMN; SKIPS CHANNELS-SPLIT & HIDES ROWS 2..4!) ----
    if (soundstageAdvOpen_) {
        const float drawerH = std::max(dp(180.0f), (rightAvailH + colPadTop) - grpStartY - dp(2.0f));
        rdl->AddRectFilled(grpScrP0, ImVec2(grpScrP0.x + rw, grpScrP0.y + drawerH),
                           enabled ? IM_COL32(16, 22, 36, 190) : IM_COL32(14, 18, 28, 140), dp(12.0f));
        rdl->AddRect(grpScrP0, ImVec2(grpScrP0.x + rw, grpScrP0.y + drawerH),
                     enabled ? (isGreen ? IM_COL32(52, 211, 153, 105) : IM_COL32(38, 216, 246, 95)) : kColHairlineMid, dp(12.0f));
        rdl->AddRectFilled(ImVec2(grpScrP0.x, grpScrP0.y + dp(12.0f)),
                           ImVec2(grpScrP0.x + dp(3.0f), grpScrP0.y + drawerH - dp(12.0f)),
                           enabled ? (isGreen ? kColGreen : kColCyan) : IM_COL32(110, 124, 148, 80), 1.5f);

        ImGui::SetCursorPos(ImVec2(colPadX + dp(1.0f), grpStartY + dp(1.0f)));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(cardInPad, grpPadY));
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(dp(8.0f), compact ? dp(4.0f) : dp(6.0f)));
        ImGui::BeginChild("##stage_adv_drawer", ImVec2(rw - dp(2.0f), drawerH - dp(2.0f)),
                          ImGuiChildFlags_AlwaysUseWindowPadding);
        {
            const float px = ImGui::GetCursorPosX();
            const float inW = std::max(dp(180.0f), ImGui::GetContentRegionAvail().x - dp(4.0f));

            drawPrimarySceneControls(px, inW, /*expanded=*/true);

            // Hairline divider separating quick scene selectors from Surround Fine-Tuning parameters
            ImGui::Dummy(ImVec2(0, compact ? dp(6.0f) : dp(10.0f)));
            ImGui::SetCursorPosX(px);
            ImGui::Separator();
            ImGui::Dummy(ImVec2(0, compact ? dp(4.0f) : dp(6.0f)));

            {
                const float hdrY = ImGui::GetCursorPosY();
                ImGui::SetCursorPosX(px);
                ImGui::PushFont(fonts_.bold ? fonts_.bold : fonts_.regular, typo::kBody);
                ImGui::TextColored(ImVec4(0.38f, 0.85f, 1.0f, 0.96f), "高级环绕调音");
                ImGui::PopFont();
                ImGui::PushFont(fonts_.regular, typo::kCaptionTight);
                const char* rstHint = "双击滑块恢复默认";
                ImGui::SetCursorPos(ImVec2(px + inW - ImGui::CalcTextSize(rstHint).x, hdrY + dp(1.0f)));
                ImGui::TextDisabled("%s", rstHint);
                ImGui::PopFont();
            }
            ImGui::Dummy(ImVec2(0, compact ? dp(4.0f) : dp(6.0f)));

            // Movie & Game expose Virtual Soundstage, Virtual Room & Room Reflection here
            if (curSlot == SceneSlot::Movie || curSlot == SceneSlot::Game) {
                drawVirtualSoundstageSelector(px, inW, /*showPinnaPill=*/false);
                ImGui::SetCursorPosY(ImGui::GetCursorPosY() + interRowGap);
                drawCompactRoomCards(px, inW, /*showPinnaPill=*/false);
                ImGui::Dummy(ImVec2(0, compact ? dp(5.0f) : dp(8.0f)));
            }

            SoundstageAdvSliderCtx sCtx{};
            sCtx.px = px;
            sCtx.inW = inW;
            sCtx.segBtnH = segBtnH;
            sCtx.compact = compact;
            sCtx.curSlot = curSlot;
            sCtx.isGreen = isGreen;
            sCtx.enabled = enabled;
            sCtx.isNative = isNative;
            sCtx.isHt = isHt;
            sCtx.isEaryMode = isEaryMode;
            sCtx.isDiscreteOnlyPinna = isDiscreteOnlyPinna;
            sCtx.isWetBrirActive = isWetBrirActive;
            sCtx.curVr = curVr;
            sCtx.distMinM = distMinM;
            sCtx.distMaxM = distMaxM;
            sCtx.distDefM = distDefM;
            renderSoundstageAdvancedSliders(sCtx, changed);

            ImGui::Dummy(ImVec2(0, dp(8.0f)));
        }
        ImGui::EndChild();
        ImGui::PopStyleVar(2);

        if (compact) ImGui::PopStyleVar();
        ImGui::EndChild();
        if (changed) pushParamsAndSave(false);
        ImGui::EndChild();
        return;
    }

    // ---- COLLAPSED SURROUND GLASS CARD ----
    const float grpPadX = colPadX + cardInPad;
    const float grpInnerW = rw - cardInPad * 2.0f;
    ImGui::SetCursorPos(ImVec2(colPadX, grpStartY));

    rdl->ChannelsSplit(2);
    rdl->ChannelsSetCurrent(1);

    ImGui::SetCursorPos(ImVec2(grpPadX, grpStartY + grpPadY));
    drawPrimarySceneControls(grpPadX, grpInnerW, /*expanded=*/false);

    // Measure exact bottom of Surround card & paint perfectly-fitted glass container on channel 0!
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

    // ---- ROW 2: INDEPENDENT EQ SECTION (4 DOLBY TILES + FULL-WIDTH HEADPHONE BAR DIRECTLY BELOW!) ----
    const float eqCardY = grpStartY + actualGrpH + secGap;
    ImGui::SetCursorPos(ImVec2(colPadX, eqCardY));
    renderSceneEqPresetBlock(curSlot, isGreen, rw, compact, peerHeadingSize);
    float afterEqSectionY = ImGui::GetCursorPosY();

    // Full-width constant-length Headphone AutoEq bar grouped directly below EQ tiles (opens UPWARD, stays active even when flavor EQ is OFF!)
    {
        const float hpBtnH = compact ? dp(31.0f) : dp(36.0f);
        bool hpVisible = false;
        std::string hpLabel;
        int hpState = 0;
        bool hpHasDetail = false;
        (void)calcSoundstageHeadphoneClusterWidth(rw, hpBtnH, hpVisible, hpLabel, hpState, hpHasDetail);
        if (hpVisible) {
            const float hpRowY = afterEqSectionY + (compact ? dp(5.0f) : dp(6.0f + 4.0f * air));
            const float detailExtra = dp(6.0f) + hpBtnH;
            const float fullPillW = std::max(dp(180.0f), rw - detailExtra);
            renderSoundstageHeadphoneQuickBar(colPadX, hpRowY, fullPillW, hpBtnH);
            afterEqSectionY = hpRowY + hpBtnH;
        }
    }

    // ---- ROW 3 (MERGED BOTTOM ROW): FLUSH-LEFT 音量调节器 + FLUSH-RIGHT 听觉校准 (CONCISE HOVER TOOLTIPS!) ----
    const float botRowY = afterEqSectionY + secGap;
    {
        bool hasPersonalCurve = config_.hearingProfile.hasMeasurement ||
                                (std::abs(config_.params.personalBalanceDb) >= 0.05f);
        if (!hasPersonalCurve) {
            for (int b = 0; b < kHearingBands; ++b) {
                if (std::abs(config_.params.personalLeftDb[b]) >= 0.05f ||
                    std::abs(config_.params.personalRightDb[b]) >= 0.05f) {
                    hasPersonalCurve = true;
                    break;
                }
            }
        }

        ImGui::PushFont(fonts_.bold ? fonts_.bold : fonts_.regular, peerHeadingSize);
        const float rowTitleH = ImGui::GetTextLineHeight();
        const float lvLblW = ImGui::CalcTextSize("音量调节器").x;
        const float phLblW = ImGui::CalcTextSize("听觉校准").x;
        ImGui::PopFont();

        ImGui::PushFont(fonts_.regular, typo::kControl);
        const float togW = CalcDolbyToggleWidth("开", "关", dpiScale_);
        ImGui::PopFont();

        const float botRowH = std::max(rowTitleH, togH);
        const float grpGap = dp(12.0f);
        const float lvGroupW = lvLblW + grpGap + togW;
        // Split width evenly in half (aligning 听觉校准 with the 3rd EQ tile's left edge!)
        const float rightHalfX = colPadX + std::floor((rw + dp(7.0f)) * 0.5f);
        const float phGroupX = std::max(colPadX + lvGroupW + dp(16.0f), rightHalfX);

        // Left group: 音量调节器 [开/关]
        ImGui::SetCursorPos(ImVec2(colPadX, botRowY));
        ImGui::BeginGroup();
        {
            ImGui::PushFont(fonts_.bold ? fonts_.bold : fonts_.regular, peerHeadingSize);
            ImGui::SetCursorPos(ImVec2(colPadX, botRowY + (botRowH - rowTitleH) * 0.5f));
            ImGui::TextColored(isHt ? ImVec4(0.50f, 0.56f, 0.66f, 1.0f) : ImVec4(0.95f, 0.97f, 1.0f, 1.0f), "音量调节器");
            ImGui::PopFont();

            bool lvOn = (config_.params.levelerStrength != LevelerStrength::Off);
            ImGui::SetCursorPos(ImVec2(colPadX + lvLblW + grpGap, botRowY + (botRowH - togH) * 0.5f));
            ImGui::PushFont(fonts_.regular, typo::kControl);
            if (isHt) ImGui::BeginDisabled();
            if (DolbyToggle("##quick_lv", &lvOn, "开", "关", dpiScale_)) {
                config_.params.levelerStrength = lvOn ? LevelerStrength::Medium : LevelerStrength::Off;
                changed = true;
            }
            if (isHt) ImGui::EndDisabled();
            ImGui::PopFont();
        }
        ImGui::EndGroup();
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled | ImGuiHoveredFlags_DelayShort)) {
            DolbyTooltip(isHt ? "家庭影院模式下自动直通" : "平滑响度落差", dpiScale_);
        }

        // Right group: 听觉校准 [开/关] (flush-right!)
        ImGui::SetCursorPos(ImVec2(phGroupX, botRowY));
        ImGui::BeginGroup();
        {
            ImGui::PushFont(fonts_.bold ? fonts_.bold : fonts_.regular, peerHeadingSize);
            ImGui::SetCursorPos(ImVec2(phGroupX, botRowY + (botRowH - rowTitleH) * 0.5f));
            ImGui::TextColored(isHt ? ImVec4(0.50f, 0.56f, 0.66f, 1.0f) : ImVec4(0.95f, 0.97f, 1.0f, 1.0f), "听觉校准");
            ImGui::PopFont();

            bool phOn = config_.params.personalHearingEnabled && !config_.params.personalHearingAbBypass;
            ImGui::SetCursorPos(ImVec2(phGroupX + phLblW + grpGap, botRowY + (botRowH - togH) * 0.5f));
            ImGui::PushFont(fonts_.regular, typo::kControl);
            if (isHt) ImGui::BeginDisabled();
            if (DolbyToggle("##quick_ph", &phOn, "开", "关", dpiScale_)) {
                if (phOn && !hasPersonalCurve) {
                    navigateToPage(AppPage::Hearing);
                    setEarToast("尚未创建个人听觉曲线，请先开始听音校准或拖动曲线节点", kColCyan);
                } else {
                    config_.params.personalHearingEnabled = phOn;
                    config_.params.personalHearingAbBypass = false;
                    ++config_.params.personalHearingEpoch;
                    pushParamsAndSave(true);
                }
            }
            if (isHt) ImGui::EndDisabled();
            ImGui::PopFont();
        }
        ImGui::EndGroup();
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled | ImGuiHoveredFlags_DelayShort)) {
            const char* phTip = isHt ? "家庭影院模式下自动旁通"
                                     : (hasPersonalCurve ? "个人左右耳听感平衡补偿"
                                                         : "前往「听觉」完成 1 分钟听力校准");
            DolbyTooltip(phTip, dpiScale_);
        }
    }

    if (compact) ImGui::PopStyleVar();

    ImGui::EndChild();

    if (changed) pushParamsAndSave(false);
    ImGui::EndChild();
}

}  // namespace spatial
