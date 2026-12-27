// SpatialStage — Interactive 3D Orbital Sound Dome for Spatial Workshop
// Supports draggable 3D sound orbs (left-drag azimuth, right/Shift-drag elevation,
// scroll-wheel gain, double-click reset) with comet motion trails.

#include "app/gui_app.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <string>

#include "app/ui_typography.h"
#include "app/ui_widgets.h"
#include "imgui.h"

namespace spatial {

using namespace ui;

namespace {

static std::string formatAzimuthChinese(float azDeg) {
    float a = std::remainder(azDeg, 360.0f);
    if (a <= -179.5f) a = 180.0f;
    const int deg = static_cast<int>(std::lround(std::abs(a)));
    char buf[32];
    if (deg <= 5) return "正前 0°";
    if (deg >= 175) return "正后 180°";
    if (deg >= 85 && deg <= 95) return (a > 0.0f) ? "正左 90°" : "正右 90°";
    const char* dir = (a > 0.0f) ? ((deg < 90) ? "左前" : "左后")
                                 : ((deg < 90) ? "右前" : "右后");
    std::snprintf(buf, sizeof(buf), "%s %d°", dir, deg);
    return std::string(buf);
}

}  // namespace

// =============================================================================
// INTERACTIVE 3D ORBITAL SOUND DOME (DRAGGABLE 3D ORBS + ELEVATION + WHEEL GAIN)
// =============================================================================
bool SpatialStageApp::drawWorkshopDome(float width, float height) {
    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    ImGui::InvisibleButton("##ws_3d_dome", ImVec2(width, height),
                           ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight);
    const bool domeHovered = ImGui::IsItemHovered();
    ImDrawList* dl = ImGui::GetWindowDrawList();

    constexpr float kPi      = 3.1415926535f;
    constexpr float kDeg2Rad = kPi / 180.0f;
    constexpr float kTiltSin = 0.80901699f;
    constexpr float kTiltCos = 0.58778525f;

    const bool wsOn = config_.params.workshopEnabled && config_.params.spatialEnabled;

    const float hintH   = dp(26.0f);
    const float topPad  = dp(22.0f);
    const float botPad  = dp(18.0f) + hintH;
    const float sidePad = dp(28.0f);
    const float R = std::max(dp(48.0f),
        std::min((width - 2.0f * sidePad) / 2.26f,
                 (height - topPad - botPad) / (1.02f + 1.08f * kTiltSin)));
    const ImVec2 c(std::round(p0.x + width * 0.5f),
                   std::round(p0.y + topPad + 0.98f * R));

    auto proj3D = [&](float xw, float yw, float zw) -> ImVec2 {
        return ImVec2(c.x + R * xw, c.y - R * (yw * kTiltSin + zw * kTiltCos));
    };
    auto projFloor = [&](float azRad, float rNorm) -> ImVec2 {
        return proj3D(-std::sin(azRad) * rNorm, std::cos(azRad) * rNorm, 0.0f);
    };
    auto projSphere = [&](float azRad, float elRad, float rNorm = 1.0f) -> ImVec2 {
        const float ce = std::cos(elRad);
        return proj3D(-std::sin(azRad) * ce * rNorm, std::cos(azRad) * ce * rNorm, std::sin(elRad) * rNorm);
    };

    const uint32_t objN = std::min<uint32_t>(wsUi_.liveTel.objectCount, static_cast<uint32_t>(kMaxWorkshopObjects));

    std::array<ImVec2, kMaxWorkshopObjects> orbPts{};
    struct OrbDraw { uint32_t idx; float depthY; };
    std::array<OrbDraw, kMaxWorkshopObjects> order{};
    for (uint32_t m = 0; m < objN; ++m) {
        const auto& ob = wsUi_.liveTel.objects[m];
        const float az = ob.azDeg * kDeg2Rad;
        const float el = ob.elDeg * kDeg2Rad;
        orbPts[m] = projSphere(az, el, 0.96f);
        order[m] = { m, std::cos(az) * std::cos(el) };
    }
    std::sort(order.begin(), order.begin() + static_cast<std::ptrdiff_t>(objN),
              [](const OrbDraw& a, const OrbDraw& b) { return a.depthY > b.depthY; });

    bool changed = false;
    const ImVec2 mousePos = ImGui::GetIO().MousePos;
    int hitOrb = -1;
    if (domeHovered && objN > 0) {
        const float hitR = dp(18.0f);
        float bestD = hitR + 1.0f;
        for (int k = static_cast<int>(objN) - 1; k >= 0; --k) {
            const uint32_t m = order[static_cast<size_t>(k)].idx;
            if (!wsUi_.liveTel.objects[m].active) continue;
            const float d = std::hypot(mousePos.x - orbPts[m].x, mousePos.y - orbPts[m].y);
            if (d <= hitR && d < bestD) {
                bestD = d;
                hitOrb = static_cast<int>(m);
            }
        }
    }
    wsUi_.hoveredOrb = hitOrb;

    if (wsUi_.draggingOrb >= static_cast<int>(objN)) {
        wsUi_.draggingOrb = -1;
    }

    auto resumeWorkshopIfSuspended = [&]() {
        if (gameOverlayEngaged_) {
            gamePresetResolver_.notifyUserManualWorkshopChange(true, appMonotonicMs());
            gamePresetDirty_ = true;
            gameOverlayEngaged_ = false;
            applyActiveSceneToParams();
        }
    };

    if (hitOrb >= 0 && domeHovered) {
        if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
            const size_t u = static_cast<size_t>(hitOrb);
            config_.params.workshopOrbAzOffsetDeg[u] = 0.0f;
            config_.params.workshopOrbElOffsetDeg[u] = 0.0f;
            config_.params.workshopOrbGainMul[u]     = 1.0f;
            resumeWorkshopIfSuspended();
            wsUi_.draggingOrb = -1;
            changed = true;
        } else {
            const float wheel = ImGui::GetIO().MouseWheel;
            if (std::abs(wheel) > 0.01f) {
                const size_t u = static_cast<size_t>(hitOrb);
                config_.params.workshopOrbGainMul[u] =
                    std::clamp(config_.params.workshopOrbGainMul[u] + wheel * 0.08f, 0.0f, 2.0f);
                resumeWorkshopIfSuspended();
                changed = true;
            }
            const bool lClick = ImGui::IsMouseClicked(ImGuiMouseButton_Left);
            const bool rClick = ImGui::IsMouseClicked(ImGuiMouseButton_Right);
            if (lClick || rClick) {
                const auto& ob = wsUi_.liveTel.objects[static_cast<size_t>(hitOrb)];
                wsUi_.draggingOrb = hitOrb;
                wsUi_.dragElevMode = rClick || ImGui::GetIO().KeyShift;
                wsUi_.dragGrabOffset = ImVec2(orbPts[static_cast<size_t>(hitOrb)].x - mousePos.x,
                                              orbPts[static_cast<size_t>(hitOrb)].y - mousePos.y);
                wsUi_.dragLastMouse = mousePos;
                wsUi_.dragTargetAzDeg = ob.azDeg;
                wsUi_.dragTargetElDeg = ob.elDeg;
                if (gameOverlayEngaged_) {
                    resumeWorkshopIfSuspended();
                    changed = true;
                }
            }
        }
    }

    if (wsUi_.draggingOrb >= 0) {
        const bool lDown = ImGui::IsMouseDown(ImGuiMouseButton_Left);
        const bool rDown = ImGui::IsMouseDown(ImGuiMouseButton_Right);
        if (!lDown && !rDown) {
            wsUi_.draggingOrb = -1;
            wsUi_.dragElevMode = false;
        } else {
            const size_t d = static_cast<size_t>(wsUi_.draggingOrb);
            const auto& ob = wsUi_.liveTel.objects[d];
            const bool elevMode = rDown || ImGui::GetIO().KeyShift;
            wsUi_.dragElevMode = elevMode;

            if (elevMode) {
                const float dyPx = -(mousePos.y - wsUi_.dragLastMouse.y);
                wsUi_.dragTargetElDeg = std::clamp(
                    wsUi_.dragTargetElDeg + (dyPx / std::max(dp(1.0f), 1.0f)) * 0.65f, -90.0f, 90.0f);
                if (std::abs(wsUi_.dragTargetElDeg) < 2.2f) wsUi_.dragTargetElDeg = 0.0f;
            } else {
                const ImVec2 adj(mousePos.x + wsUi_.dragGrabOffset.x,
                                 mousePos.y + wsUi_.dragGrabOffset.y);
                const float zLiftPx = R * 0.96f * std::sin(wsUi_.dragTargetElDeg * kDeg2Rad) * kTiltCos;
                const float cosEl = std::max(0.18f, std::cos(wsUi_.dragTargetElDeg * kDeg2Rad));
                const float dx = (adj.x - c.x) / (R * 0.96f * cosEl);
                const float dy = -(adj.y - (c.y - zLiftPx)) / (R * 0.96f * cosEl * kTiltSin);
                if (std::hypot(dx, dy) > 0.08f) {
                    const float rawPlaneR = std::hypot(adj.x - c.x, (adj.y - (c.y - zLiftPx)) / kTiltSin);
                    if (std::abs(wsUi_.dragTargetElDeg) > 78.0f && rawPlaneR > R * 0.28f) {
                        wsUi_.dragTargetElDeg = (wsUi_.dragTargetElDeg >= 0.0f) ? 72.0f : -72.0f;
                    }
                    float azDeg = std::atan2(-dx, dy) * (180.0f / kPi);
                    for (float snapPt : { 0.0f, 90.0f, -90.0f, 180.0f, -180.0f }) {
                        if (std::abs(std::remainder(azDeg - snapPt, 360.0f)) < 2.0f) {
                            azDeg = snapPt;
                            break;
                        }
                    }
                    wsUi_.dragTargetAzDeg = azDeg;
                }
            }
            wsUi_.dragLastMouse = mousePos;

            config_.params.workshopOrbAzOffsetDeg[d] =
                std::remainder(wsUi_.dragTargetAzDeg - ob.rawAzDeg, 360.0f);
            config_.params.workshopOrbElOffsetDeg[d] =
                std::clamp(wsUi_.dragTargetElDeg - ob.rawElDeg, -180.0f, 180.0f);
            changed = true;
        }
    }

    const int focusOrb = (wsUi_.draggingOrb >= 0) ? wsUi_.draggingOrb : wsUi_.hoveredOrb;
    if (focusOrb >= 0) {
        ImGui::SetMouseCursor((wsUi_.draggingOrb >= 0 && wsUi_.dragElevMode)
                                  ? ImGuiMouseCursor_ResizeNS
                                  : ImGuiMouseCursor_Hand);
    }

    // 1. Ambient backdrop disc & floor rings
    dl->AddEllipseFilled(c, ImVec2(R * 1.04f, R * 1.04f * kTiltSin), IM_COL32(12, 17, 30, 178), 0.0f, 64);
    dl->AddEllipse(c, ImVec2(R * 1.00f, R * 1.00f * kTiltSin),
                   wsOn ? IM_COL32(139, 92, 246, 130) : IM_COL32(120, 136, 168, 72), 0.0f, 64, dp(1.4f));
    dl->AddEllipse(c, ImVec2(R * 0.55f, R * 0.55f * kTiltSin), IM_COL32(255, 255, 255, 20), 0.0f, 48, dp(1.0f));

    dl->AddLine(projFloor(0.0f, 1.0f), projFloor(kPi, 1.0f), IM_COL32(255, 255, 255, 20), dp(1.0f));
    dl->AddLine(projFloor(kPi * 0.5f, 1.0f), projFloor(-kPi * 0.5f, 1.0f), IM_COL32(255, 255, 255, 20), dp(1.0f));

    // 2. Translucent 3D upper hemisphere meridian arches
    auto drawMeridianArch = [&](float azDeg, ImU32 col) {
        const float az = azDeg * kDeg2Rad;
        ImVec2 pts[25];
        for (int i = 0; i <= 24; ++i) {
            const float el = (static_cast<float>(i) / 24.0f) * kPi;
            pts[i] = projSphere(az, el, 1.0f);
        }
        dl->AddPolyline(pts, 25, col, 0, dp(1.0f));
    };
    drawMeridianArch(0.0f,  IM_COL32(139, 92, 246, wsOn ? 46 : 22));
    drawMeridianArch(90.0f, IM_COL32(38, 216, 246, wsOn ? 46 : 22));

    {
        ImVec2 lat[49];
        for (int i = 0; i <= 48; ++i) {
            const float az = (static_cast<float>(i) / 48.0f) * 2.0f * kPi;
            lat[i] = projSphere(az, 45.0f * kDeg2Rad, 1.0f);
        }
        dl->AddPolyline(lat, 49, IM_COL32(255, 255, 255, wsOn ? 24 : 12), 0, dp(1.0f));
    }

    // 3. Real-time 32-sector acoustic energy polar glow
    if (wsOn) {
        const ImVec2 uv = ImGui::GetFontTexUvWhitePixel();
        const ImU32 colCenter = IM_COL32(139, 92, 246, 52);
        const ImU32 colEdge   = IM_COL32(38, 216, 246, 128);
        ImVec2 poly[kRadarSectors];
        for (int s = 0; s < kRadarSectors; ++s) {
            const float az = static_cast<float>(s) * (2.0f * kPi / static_cast<float>(kRadarSectors));
            const float e  = std::clamp(telDisp_.radarEma[s], 0.0f, 1.0f);
            poly[s] = projFloor(az, 0.14f + 0.84f * e);
        }
        dl->PrimReserve(kRadarSectors * 3, kRadarSectors + 1);
        const ImDrawIdx cIdx = static_cast<ImDrawIdx>(dl->_VtxCurrentIdx);
        dl->PrimWriteVtx(c, uv, colCenter);
        for (int s = 0; s < kRadarSectors; ++s) dl->PrimWriteVtx(poly[s], uv, colEdge);
        for (int s = 0; s < kRadarSectors; ++s) {
            const ImDrawIdx v1 = static_cast<ImDrawIdx>(cIdx + 1 + s);
            const ImDrawIdx v2 = static_cast<ImDrawIdx>(cIdx + 1 + ((s + 1) % kRadarSectors));
            dl->PrimWriteIdx(cIdx); dl->PrimWriteIdx(v1); dl->PrimWriteIdx(v2);
        }
        dl->AddPolyline(poly, kRadarSectors, IM_COL32(100, 232, 255, 190), ImDrawFlags_Closed, dp(1.5f));
    }

    // 4. Central listener head icon
    dl->AddCircleFilled(c, dp(9.5f), IM_COL32(18, 25, 42, 245), 24);
    dl->AddCircle(c, dp(9.5f), wsOn ? kColCyanBright : kColTextMuted, 24, dp(1.5f));
    const ImVec2 noseTip = proj3D(0.0f, 0.14f, 0.0f);
    dl->AddCircleFilled(noseTip, dp(2.4f), wsOn ? kColCyanBright : kColTextMuted, 10);

    // 5. Cardinal labels
    ImGui::PushFont(fonts_.regular, typo::kCaption);
    auto drawCardLbl = [&](float azDeg, const char* txt) {
        const ImVec2 pt = projFloor(azDeg * kDeg2Rad, 1.14f);
        const ImVec2 ts = ImGui::CalcTextSize(txt);
        dl->AddText(ImVec2(pt.x - ts.x * 0.5f, pt.y - ts.y * 0.5f), kColTextSecondary, txt);
    };
    drawCardLbl(  0.0f, "前");
    drawCardLbl( 90.0f, "左");
    drawCardLbl(-90.0f, "右");
    drawCardLbl(180.0f, "后");
    ImGui::PopFont();

    // 6. Live 3D Floating Virtual Sound Orbs + Elevation Drop-Stems + Comet Trails
    auto orbColorForGroup = [&](uint8_t grp) -> ImU32 {
        if (!wsOn) return IM_COL32(130, 144, 170, 140);
        if (grp == 0) return kColTextPrimary;
        if (grp == 2) return kColViolet;
        return kColCyan;
    };

    if (wsOn && objN > 0) {
        for (uint32_t m = 0; m < objN; ++m) {
            if (static_cast<int>(m) == wsUi_.draggingOrb) continue;
            const ImU32 baseCol = orbColorForGroup(wsUi_.liveTel.objects[m].colorGroup);
            for (int step = 1; step < WorkshopUiState::kTrailLen; ++step) {
                const int hIdx = (wsUi_.orbHistoryHead - step + WorkshopUiState::kTrailLen) % WorkshopUiState::kTrailLen;
                const auto& past = wsUi_.orbHistory[static_cast<size_t>(hIdx)][m];
                if (!past.active) continue;
                const ImVec2 pt = projSphere(past.azDeg * kDeg2Rad, past.elDeg * kDeg2Rad, 0.96f);
                const float frac = 1.0f - static_cast<float>(step) / static_cast<float>(WorkshopUiState::kTrailLen);
                const ImU32 tCol = (baseCol & 0x00FFFFFFu) | (static_cast<ImU32>(74.0f * frac) << 24);
                dl->AddCircleFilled(pt, dp(2.4f + 2.2f * frac), tCol, 12);
            }
        }
    }

    for (uint32_t k = 0; k < objN; ++k) {
        const uint32_t m = order[k].idx;
        const auto& ob = wsUi_.liveTel.objects[m];
        if (!ob.active) continue;

        const bool isFocused = (static_cast<int>(m) == focusOrb);
        const bool isCustom =
            std::abs(config_.params.workshopOrbAzOffsetDeg[m]) >= 0.5f ||
            std::abs(config_.params.workshopOrbElOffsetDeg[m]) >= 0.5f ||
            std::abs(config_.params.workshopOrbGainMul[m] - 1.0f) >= 0.02f;

        const float azRad = ob.azDeg * kDeg2Rad;
        const float elRad = ob.elDeg * kDeg2Rad;
        const ImVec2 orbPt   = orbPts[m];
        const ImVec2 floorPt = proj3D(-std::sin(azRad) * std::cos(elRad) * 0.96f,
                                       std::cos(azRad) * std::cos(elRad) * 0.96f, 0.0f);
        const ImU32 col = orbColorForGroup(ob.colorGroup);

        if (std::abs(std::sin(elRad)) > 0.052f) {
            const ImU32 stemCol = (col & 0x00FFFFFFu) | ((isFocused ? 175u : 96u) << 24);
            dl->AddLine(floorPt, orbPt, stemCol, isFocused ? dp(1.6f) : dp(1.15f));
            dl->AddCircleFilled(floorPt, dp(2.5f), (col & 0x00FFFFFFu) | (125u << 24), 10);
        }

        const bool muted = (ob.gain < 0.02f);
        const float rOrb = dp(5.8f + std::clamp(ob.gain, 0.15f, 1.5f) * 2.2f) + (isFocused ? dp(1.6f) : 0.0f);

        if (wsOn && !muted) {
            dl->AddCircleFilled(orbPt, rOrb * (isFocused ? 2.5f : 2.0f),
                                (col & 0x00FFFFFFu) | ((isFocused ? 64u : 38u) << 24), 20);
        }
        if (muted) {
            dl->AddCircleFilled(orbPt, rOrb, IM_COL32(18, 24, 38, 210), 18);
            dl->AddCircle(orbPt, rOrb, IM_COL32(160, 175, 200, 180), 18, dp(1.5f));
        } else {
            dl->AddCircleFilled(orbPt, rOrb, col, 18);
            dl->AddCircle(orbPt, rOrb + dp(1.0f),
                          IM_COL32(255, 255, 255, isFocused ? 245 : (wsOn ? 185 : 80)),
                          18, isFocused ? dp(1.8f) : dp(1.0f));
        }
        if (isFocused) {
            dl->AddCircle(orbPt, rOrb + dp(5.0f), kColCyanBright, 24, dp(1.5f));
        } else if (isCustom && wsOn) {
            dl->AddCircle(orbPt, rOrb + dp(3.8f), IM_COL32(167, 139, 250, 175), 20, dp(1.15f));
        }
    }

    // 7. Clean bottom readout capsule or subtle 1-line hint
    {
        ImGui::PushFont(fonts_.regular, typo::kCaptionTight);
        std::string bottomTxt;
        bool highlightPill = false;
        if (focusOrb >= 0 && static_cast<uint32_t>(focusOrb) < objN) {
            const auto& ob = wsUi_.liveTel.objects[static_cast<size_t>(focusOrb)];
            const char* sName = workshopSourceDisplayName(static_cast<WorkshopSource>(ob.source));
            const int elInt = static_cast<int>(std::lround(ob.elDeg));
            const int gPct  = static_cast<int>(std::lround(config_.params.workshopOrbGainMul[static_cast<size_t>(focusOrb)] * 100.0f));
            char buf[128];
            std::snprintf(buf, sizeof(buf), "%s · %s · 仰角 %+d° · 音量 %d%%",
                          sName, formatAzimuthChinese(ob.azDeg).c_str(), elInt, gPct);
            bottomTxt = buf;
            highlightPill = true;
        } else if (!wsOn) {
            if (gameOverlayEngaged_) {
                bottomTxt = "游戏自动预设生效中 · 拖动圆点或滑块立即切回工坊";
            } else {
                bottomTxt = "空间音效已关闭（原声直通）· 点左上角或按快捷键开启";
            }
        } else {
            bottomTxt = (width < dp(380.0f))
                ? "左键拖方向 · 右键拖高度 · 滚轮音量 · 双击归位"
                : "左键拖动圆点调方向 · 右键拖高度 · 滚轮调音量 · 双击归位";
        }

        const std::string trTxt = TruncateUtf8ToWidth(bottomTxt, width - dp(12.0f));
        const ImVec2 ts = ImGui::CalcTextSize(trTxt.c_str());
        const float yBot = p0.y + height - hintH + (hintH - ts.y) * 0.5f;
        const float xBot = p0.x + (width - ts.x) * 0.5f;
        if (highlightPill) {
            const float padH = dp(12.0f), padV = dp(4.0f);
            const ImVec2 bp0(xBot - padH, yBot - padV);
            const ImVec2 bp1(xBot + ts.x + padH, yBot + ts.y + padV);
            dl->AddRectFilled(bp0, bp1, IM_COL32(20, 32, 54, 225), (bp1.y - bp0.y) * 0.5f);
            dl->AddRect(bp0, bp1, IM_COL32(38, 216, 246, 155), (bp1.y - bp0.y) * 0.5f);
            dl->AddText(ImVec2(xBot, yBot), kColCyanBright, trTxt.c_str());
        } else {
            dl->AddText(ImVec2(xBot, yBot), kColTextMuted, trTxt.c_str());
        }
        ImGui::PopFont();
    }

    return changed;
}

}  // namespace spatial
