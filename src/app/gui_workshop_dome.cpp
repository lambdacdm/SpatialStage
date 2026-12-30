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

    const bool spatialOn = config_.params.spatialEnabled;
    const bool wsOn      = config_.params.workshopEnabled && spatialOn && !gameOverlayEngaged_;
    const bool isNative  = (wsUi_.liveTel.inputChannels >= 6);
    const bool isHt      = (config_.params.outputTarget != OutputTarget::Headphones);

    const float hintH   = dp(26.0f);
    const float topPad  = dp(26.0f);
    const float botPad  = dp(12.0f) + hintH;
    const float sidePad = dp(32.0f);
    const float R = std::max(dp(48.0f),
        std::min((width - 2.0f * sidePad) / 2.12f,
                 (height - topPad - botPad) / 2.02f));
    const ImVec2 c(std::round(p0.x + width * 0.5f),
                   std::round(p0.y + topPad + 1.00f * R));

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
        const float rOrbNorm = std::clamp(ob.visRadius, 0.22f, 1.02f);
        orbPts[m] = projSphere(az, el, rOrbNorm);
        order[m] = { m, std::cos(az) * std::cos(el) * rOrbNorm };
    }
    std::sort(order.begin(), order.begin() + static_cast<std::ptrdiff_t>(objN),
              [](const OrbDraw& a, const OrbDraw& b) { return a.depthY > b.depthY; });

    bool changed = false;
    const ImVec2 mousePos = ImGui::GetIO().MousePos;
    int hitOrb = -1;
    if (spatialOn && domeHovered && objN > 0) {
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

    if (!spatialOn || wsUi_.draggingOrb >= static_cast<int>(objN)) {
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
            wsUi_.postEditSyncSec = 0.20f;
            changed = true;
        } else {
            const float wheel = ImGui::GetIO().MouseWheel;
            if (std::abs(wheel) > 0.01f) {
                const size_t u = static_cast<size_t>(hitOrb);
                config_.params.workshopOrbGainMul[u] =
                    std::clamp(config_.params.workshopOrbGainMul[u] + wheel * 0.08f, 0.0f, 2.0f);
                resumeWorkshopIfSuspended();
                wsUi_.postEditSyncSec = 0.20f;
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
            wsUi_.postEditSyncSec = 0.20f;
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
                const float rDragNorm = std::clamp(ob.visRadius, 0.22f, 1.02f);
                const float zLiftPx = R * rDragNorm * std::sin(wsUi_.dragTargetElDeg * kDeg2Rad) * kTiltCos;
                const float cosEl = std::max(0.18f, std::cos(wsUi_.dragTargetElDeg * kDeg2Rad));
                const float dx = (adj.x - c.x) / (R * rDragNorm * cosEl);
                const float dy = -(adj.y - (c.y - zLiftPx)) / (R * rDragNorm * cosEl * kTiltSin);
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

    // 1. Unified Obsidian Floor Disc + Concentric Rings + Subtle Cross-Axes (matches gui_radar.cpp)
    const float floorRx = R;
    const float floorRy = R * kTiltSin;
    if (spatialOn) {
        dl->AddEllipseFilled(c, ImVec2(floorRx + dp(10.0f), floorRy + dp(8.0f)),
                             isNative ? IM_COL32(52, 211, 153, 12) : IM_COL32(38, 216, 246, 12), 0.0f, 64);
    }
    dl->AddEllipseFilled(c, ImVec2(floorRx, floorRy), IM_COL32(11, 16, 26, 224), 0.0f, 64);
    dl->AddEllipse(c, ImVec2(floorRx, floorRy),
                   spatialOn ? IM_COL32(255, 255, 255, 40) : IM_COL32(255, 255, 255, 24), 0.0f, 64, dp(1.2f));
    dl->AddEllipse(c, ImVec2(floorRx * 0.66f, floorRy * 0.66f), IM_COL32(255, 255, 255, 18), 0.0f, 52, 1.0f);
    dl->AddEllipse(c, ImVec2(floorRx * 0.33f, floorRy * 0.33f), IM_COL32(255, 255, 255, 14), 0.0f, 36, 1.0f);
    dl->AddLine(proj3D(-1.0f, 0.0f, 0.0f), proj3D(1.0f, 0.0f, 0.0f), IM_COL32(255, 255, 255, 14), 1.0f);
    dl->AddLine(proj3D(0.0f, -1.0f, 0.0f), proj3D(0.0f, 1.0f, 0.0f), IM_COL32(255, 255, 255, 14), 1.0f);

    // 2. Unified 2.5D Translucent Glass Dome Shell (Semicircle Arch + 32°/62° Latitudes + 4 Meridian Ribs)
    {
        const ImU32 domeRimCol = wsOn ? IM_COL32(126, 214, 250, 56) : IM_COL32(150, 175, 210, 26);
        const ImU32 domeLatCol = wsOn ? IM_COL32(142, 178, 250, 34) : IM_COL32(150, 175, 210, 16);
        const ImU32 domeRibCol = wsOn ? IM_COL32(142, 182, 250, 28) : IM_COL32(150, 175, 210, 14);

        dl->PathClear();
        dl->PathArcTo(c, R, kPi, 2.0f * kPi, 48);
        dl->PathStroke(domeRimCol, dp(1.25f), 0);

        for (float elDeg : { 32.0f, 62.0f }) {
            const float el = elDeg * kDeg2Rad;
            const float ce = std::cos(el);
            const float se = std::sin(el);
            const ImVec2 latC(c.x, c.y - R * se * kTiltCos);
            dl->AddEllipse(latC, ImVec2(R * ce, R * ce * kTiltSin), domeLatCol, 0.0f, 48, 1.0f);
        }

        const float ribDegs[4] = { 0.0f, 90.0f, -90.0f, 180.0f };
        for (float azD : ribDegs) {
            const float az = azD * kDeg2Rad;
            ImVec2 rpts[17];
            for (int i = 0; i <= 16; ++i) {
                rpts[i] = projSphere(az, (static_cast<float>(i) / 16.0f) * (kPi * 0.5f));
            }
            dl->AddPolyline(rpts, 17, domeRibCol, 1.0f, 0);
        }
    }

    // 3. Real-Time Smooth Catmull-Rom Acoustic Aurora OR Spatial-OFF Horizontal L/R Bars (matches gui_radar.cpp)
    if (!spatialOn) {
        const float earGap = dp(21.0f);
        const float maxBarW = std::max(dp(36.0f), R - earGap - dp(14.0f));
        const float barH = dp(10.0f);
        const float segGap = dp(3.0f);
        constexpr int kSegs = 10;
        const float segW = std::max(dp(3.0f), (maxBarW - segGap * (kSegs - 1)) / kSegs);

        auto drawLRBar = [&](float dirX, float normVal) {
            for (int i = 0; i < kSegs; ++i) {
                const float frac = static_cast<float>(i + 1) / kSegs;
                const float segStart = earGap + i * (segW + segGap);
                const float xA = c.x + dirX * segStart;
                const float xB = c.x + dirX * (segStart + segW);
                const float xMin = std::min(xA, xB);
                const float xMax = std::max(xA, xB);
                const float hScale = 1.0f - 0.18f * (static_cast<float>(i) / kSegs);
                const float hh = barH * 0.5f * hScale;

                const bool lit = (normVal >= frac - 0.04f);
                const float partial = std::clamp((normVal - (frac - 1.0f / kSegs)) * kSegs, 0.0f, 1.0f);
                ImU32 col = IM_COL32(255, 255, 255, 18);
                if (lit || partial > 0.05f) {
                    const float intensity = lit ? 1.0f : partial;
                    const int rC = static_cast<int>(185 + 45 * (1.0f - frac));
                    const int gC = static_cast<int>(200 + 35 * (1.0f - frac));
                    const int bC = static_cast<int>(222 + 25 * (1.0f - frac));
                    const int aC = static_cast<int>(55 + 175 * intensity);
                    col = IM_COL32(rC, gC, bC, aC);
                }
                dl->AddRectFilled(ImVec2(xMin, c.y - hh), ImVec2(xMax, c.y + hh), col, dp(2.5f));
            }
        };
        drawLRBar(-1.0f, telDisp_.outPeakLEma);
        drawLRBar(+1.0f, telDisp_.outPeakREma);
    } else if (wsOn) {
        constexpr int kSmoothPts = 96;
        ImVec2 floorPts[kSmoothPts];
        ImU32  floorCols[kSmoothPts];

        auto sampleCatmull = [&](float tSec) -> float {
            const int i1 = static_cast<int>(std::floor(tSec)) & (kRadarSectors - 1);
            const int i0 = (i1 - 1 + kRadarSectors) & (kRadarSectors - 1);
            const int i2 = (i1 + 1) & (kRadarSectors - 1);
            const int i3 = (i1 + 2) & (kRadarSectors - 1);
            const float f = tSec - std::floor(tSec);
            const float f2 = f * f, f3 = f2 * f;
            const float p0v = telDisp_.radarEma[i0];
            const float p1v = telDisp_.radarEma[i1];
            const float p2v = telDisp_.radarEma[i2];
            const float p3v = telDisp_.radarEma[i3];
            const float v = 0.5f * ((2.0f * p1v) +
                                    (-p0v + p2v) * f +
                                    (2.0f * p0v - 5.0f * p1v + 4.0f * p2v - p3v) * f2 +
                                    (-p0v + 3.0f * p1v - 3.0f * p2v + p3v) * f3);
            return std::clamp(v, 0.0f, 1.0f);
        };

        float maxEnergy = 0.0f;
        const ImU32 baseRgb = isNative ? IM_COL32(52, 211, 153, 0) : IM_COL32(38, 216, 246, 0);
        const ImU32 rimRgb  = isNative ? IM_COL32(110, 242, 194, 0) : IM_COL32(106, 236, 255, 0);
        for (int i = 0; i < kSmoothPts; ++i) {
            const float frac = static_cast<float>(i) / kSmoothPts;
            const float az = frac * 2.0f * kPi;
            const float val = sampleCatmull(frac * kRadarSectors);
            maxEnergy = std::max(maxEnergy, val);
            floorPts[i] = projFloor(az, 0.14f + 0.82f * val);
            floorCols[i] = baseRgb | (static_cast<ImU32>(22 + 124 * val) << 24);
        }

        if (maxEnergy > 0.015f) {
            const ImVec2 uv = ImGui::GetFontTexUvWhitePixel();
            const float envA = std::clamp(maxEnergy * 3.5f, 0.0f, 1.0f);
            dl->PrimReserve(kSmoothPts * 3, kSmoothPts + 1);
            const ImDrawIdx base = static_cast<ImDrawIdx>(dl->_VtxCurrentIdx);
            dl->PrimWriteVtx(c, uv, baseRgb | (static_cast<ImU32>(16 * envA) << 24));
            for (int i = 0; i < kSmoothPts; ++i) dl->PrimWriteVtx(floorPts[i], uv, floorCols[i]);
            for (int i = 0; i < kSmoothPts; ++i) {
                dl->PrimWriteIdx(base);
                dl->PrimWriteIdx(static_cast<ImDrawIdx>(base + 1 + i));
                dl->PrimWriteIdx(static_cast<ImDrawIdx>(base + 1 + ((i + 1) % kSmoothPts)));
            }
            dl->AddPolyline(floorPts, kSmoothPts, baseRgb | (static_cast<ImU32>(46 * envA) << 24), dp(4.5f), ImDrawFlags_Closed);
            dl->AddPolyline(floorPts, kSmoothPts, rimRgb  | (static_cast<ImU32>(205 * envA) << 24), dp(1.7f), ImDrawFlags_Closed);
        }
    }

    // 4. Unified Central Listener Head + Nose + Headphone Earcups (matches gui_radar.cpp)
    {
        const float hr = std::min(dp(13.5f), R * 0.165f);
        const float hrSc = hr / dp(13.5f);
        const ImU32 headAccent = spatialOn ? (isNative ? kColGreen : kColCyan) : IM_COL32(138, 152, 176, 195);
        const ImU32 noseCol    = spatialOn ? (isNative ? kColGreen : kColCyanBright) : kColTextSecondary;
        dl->AddCircleFilled(c, hr, IM_COL32(20, 26, 40, 255), 28);
        dl->AddCircle(c, hr, headAccent, 28, dp(1.65f));
        dl->AddTriangleFilled(ImVec2(c.x, c.y - hr - dp(4.8f) * hrSc),
                              ImVec2(c.x - dp(4.0f) * hrSc, c.y - hr + dp(0.6f) * hrSc),
                              ImVec2(c.x + dp(4.0f) * hrSc, c.y - hr + dp(0.6f) * hrSc),
                              noseCol);
        if (!isHt) {
            const ImU32 cupCol = spatialOn ? IM_COL32(222, 234, 248, 232) : IM_COL32(182, 194, 214, 210);
            dl->AddRectFilled(ImVec2(c.x - hr - dp(4.4f) * hrSc, c.y - dp(6.0f) * hrSc),
                              ImVec2(c.x - hr - dp(0.6f) * hrSc, c.y + dp(6.0f) * hrSc), cupCol, dp(2.2f));
            dl->AddRectFilled(ImVec2(c.x + hr + dp(0.6f) * hrSc, c.y - dp(6.0f) * hrSc),
                              ImVec2(c.x + hr + dp(4.4f) * hrSc, c.y + dp(6.0f) * hrSc), cupCol, dp(2.2f));
        }
    }

    // 5. Unified Compass Labels: 0° / L / R (matches gui_radar.cpp exact font, placement & color!)
    {
        ImGui::PushFont(fonts_.mono ? fonts_.mono : fonts_.regular, typo::kAction);
        const ImVec2 sz0 = ImGui::CalcTextSize("0°");
        const ImVec2 szL = ImGui::CalcTextSize("L");
        const ImVec2 szR = ImGui::CalcTextSize("R");
        const float topRimY = c.y - R;
        dl->AddText(ImVec2(c.x - sz0.x * 0.5f, topRimY - sz0.y - dp(5.0f)), kColTextSecondary, "0°");
        dl->AddText(ImVec2(c.x - R - szL.x - dp(10.0f), c.y - szL.y * 0.5f), kColTextSecondary, "L");
        dl->AddText(ImVec2(c.x + R + dp(10.0f), c.y - szR.y * 0.5f), kColTextSecondary, "R");
        ImGui::PopFont();
    }

    // 6. Live 3D Floating Virtual Sound Orbs + Elevation Drop-Stems + Comet Trails (hidden when global spatial OFF)
    auto orbColorForGroup = [&](uint8_t grp) -> ImU32 {
        if (!wsOn) return IM_COL32(130, 144, 170, 140);
        if (grp == 0) return kColTextPrimary;
        if (grp == 2) return kColViolet;
        return isNative ? kColGreen : kColCyan;
    };

    if (wsOn && objN > 0) {
        for (uint32_t m = 0; m < objN; ++m) {
            if (static_cast<int>(m) == wsUi_.draggingOrb) continue;
            const ImU32 baseCol = orbColorForGroup(wsUi_.liveTel.objects[m].colorGroup);
            for (int step = 1; step < WorkshopUiState::kTrailLen; ++step) {
                const int hIdx = (wsUi_.orbHistoryHead - step + WorkshopUiState::kTrailLen) % WorkshopUiState::kTrailLen;
                const auto& past = wsUi_.orbHistory[static_cast<size_t>(hIdx)][m];
                if (!past.active) continue;
                const float rPast = std::clamp(past.visRadius, 0.22f, 1.02f);
                const ImVec2 pt = projSphere(past.azDeg * kDeg2Rad, past.elDeg * kDeg2Rad, rPast);
                const float frac = 1.0f - static_cast<float>(step) / static_cast<float>(WorkshopUiState::kTrailLen);
                const ImU32 tCol = (baseCol & 0x00FFFFFFu) | (static_cast<ImU32>(74.0f * frac) << 24);
                dl->AddCircleFilled(pt, dp(2.4f + 2.2f * frac), tCol, 12);
            }
        }
    }

    const uint32_t drawObjN = spatialOn ? objN : 0u;
    for (uint32_t k = 0; k < drawObjN; ++k) {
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
        const float rOrbNorm = std::clamp(ob.visRadius, 0.22f, 1.02f);
        const ImVec2 orbPt   = orbPts[m];
        const ImVec2 floorPt = proj3D(-std::sin(azRad) * std::cos(elRad) * rOrbNorm,
                                       std::cos(azRad) * std::cos(elRad) * rOrbNorm, 0.0f);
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
