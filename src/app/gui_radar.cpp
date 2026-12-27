#include "app/gui_app.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

#include "app/ui_widgets.h"
#include "imgui.h"

namespace spatial {

using namespace ui;

namespace {

float biquadMagDb(int type, float fc, float gainDb, float q, float fHz, float fs = 48000.0f) {
    if (std::abs(gainDb) < 0.01f) return 0.0f;
    const double A = std::pow(10.0, static_cast<double>(gainDb) / 40.0);
    const double w0 = 2.0 * 3.14159265358979323846 * static_cast<double>(fc) / fs;
    const double cw = std::cos(w0);
    const double sw = std::sin(w0);
    const double alpha = sw / (2.0 * std::max<double>(q, 0.1));
    double b0 = 1, b1 = 0, b2 = 0, a0 = 1, a1 = 0, a2 = 0;

    if (type == 0) {
        b0 = 1.0 + alpha * A; b1 = -2.0 * cw; b2 = 1.0 - alpha * A;
        a0 = 1.0 + alpha / A; a1 = -2.0 * cw; a2 = 1.0 - alpha / A;
    } else if (type == 1) {
        const double sq = 2.0 * std::sqrt(A) * alpha;
        b0 = A * ((A + 1.0) - (A - 1.0) * cw + sq);
        b1 = 2.0 * A * ((A - 1.0) - (A + 1.0) * cw);
        b2 = A * ((A + 1.0) - (A - 1.0) * cw - sq);
        a0 = (A + 1.0) + (A - 1.0) * cw + sq;
        a1 = -2.0 * ((A - 1.0) + (A + 1.0) * cw);
        a2 = (A + 1.0) + (A - 1.0) * cw - sq;
    } else {
        const double sq = 2.0 * std::sqrt(A) * alpha;
        b0 = A * ((A + 1.0) + (A - 1.0) * cw + sq);
        b1 = -2.0 * A * ((A - 1.0) + (A + 1.0) * cw);
        b2 = A * ((A + 1.0) + (A - 1.0) * cw - sq);
        a0 = (A + 1.0) - (A - 1.0) * cw + sq;
        a1 = 2.0 * ((A - 1.0) - (A + 1.0) * cw);
        a2 = (A + 1.0) - (A - 1.0) * cw - sq;
    }
    const double w = 2.0 * 3.14159265358979323846 * static_cast<double>(fHz) / fs;
    const double c1 = std::cos(w), s1 = std::sin(w);
    const double c2 = std::cos(2.0 * w), s2 = std::sin(2.0 * w);
    const double numRe = b0 + b1 * c1 + b2 * c2;
    const double numIm = -b1 * s1 - b2 * s2;
    const double denRe = a0 + a1 * c1 + a2 * c2;
    const double denIm = -a1 * s1 - a2 * s2;
    const double mag2 = (numRe * numRe + numIm * numIm) / std::max(denRe * denRe + denIm * denIm, 1e-18);
    return static_cast<float>(10.0 * std::log10(std::max(mag2, 1e-12)));
}

}  // namespace

// =============================================================================
// 2.5D INTERACTIVE TRANSLUCENT ACOUSTIC DOME (DUAL-AXIS: WIDTH ARC + AMBIENCE HALO)
// =============================================================================
bool SpatialStageApp::drawSpatialRadar(float width, float height) {
    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    ImGui::InvisibleButton("##spatial_dome", ImVec2(width, height));
    const bool hovered = ImGui::IsItemHovered();
    const bool active = ImGui::IsItemActive();
    const bool activated = ImGui::IsItemActivated();
    ImDrawList* dl = ImGui::GetWindowDrawList();

    constexpr float kPi = 3.1415926535f;
    constexpr float kDeg2Rad = kPi / 180.0f;
    constexpr float kTiltSin = 0.80901699f;  // sin(54 deg) — nearly circular floor (1 : 0.81)
    constexpr float kTiltCos = 0.58778525f;  // cos(54 deg) — clear 3D dome crown arch
    constexpr float kAmbMinR = 1.00f;
    constexpr float kAmbMaxR = 1.26f;

    const bool missingVirtualSink = uiSnap_.audioInitialized && !uiSnap_.preflight.hasVirtualSink;
    const bool enabled = config_.params.spatialEnabled && !missingVirtualSink;
    const bool isNative = (engine_.meters().activeNativeSurround.load(std::memory_order_relaxed) != 0);
    const bool isHt = (config_.params.outputTarget != OutputTarget::Headphones);
    const bool isStereo20 = !isNative && !isHt && (config_.params.engineMode == EngineMode::VirtualStereo20);
    const bool isContinuous3OA = !isNative && !isHt && (config_.params.engineMode == EngineMode::WideStage3OA);
    const bool isEaryMode = !isNative && !isHt && (config_.params.engineMode == EngineMode::EaryRef);
    const bool is51 = (isNative && bridge_.telemetry().captureChannels.load(std::memory_order_relaxed) == 6) ||
                      (isHt && config_.params.outputTarget == OutputTarget::HomeTheater51);

    const SceneSlot curSlot = activeSceneSlot();
    const bool allowSceneDrag = (curSlot == SceneSlot::Music || curSlot == SceneSlot::Custom);
    const bool canDragWidth = enabled && !isNative && !isStereo20 && allowSceneDrag;
    const bool canDragAmb = enabled && !isNative && !isStereo20 && !isEaryMode && allowSceneDrag;

    // Non-square dome canvas sizing: guaranteed zero clipping for dome apex, 150% halo, 180 deg grip & labels
    const float topPad = dp(28.0f);
    const float botPad = dp(24.0f);
    const float sidePad = dp(32.0f);
    const float R = std::max(dp(64.0f),
        std::min((width - 2.0f * sidePad) / (2.0f * kAmbMaxR),
                 (height - topPad - botPad) / (1.00f + kAmbMaxR * kTiltSin)));
    const ImVec2 c(std::round(p0.x + width * 0.5f),
                   std::round(p0.y + topPad + 1.00f * R));

    // Exact 2.5D orthographic projection: az=0 Front (+Y), +az Left (-X), -az Right (+X), z>=0 Up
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

    const float displayDeg = isNative ? 135.0f : (isStereo20 ? 30.0f : config_.params.stretchMaxDeg);
    const float ambVal = std::clamp(config_.params.ambienceAmount, 0.0f, 1.5f);
    const float rAmb = kAmbMinR + (kAmbMaxR - kAmbMinR) * (ambVal / 1.5f);
    const float ambGripR = std::max(1.045f, rAmb);

    const ImVec2 hWidthL = projFloor( displayDeg * kDeg2Rad, 1.00f);
    const ImVec2 hWidthR = projFloor(-displayDeg * kDeg2Rad, 1.00f);
    const ImVec2 hAmbBot = projFloor(kPi, ambGripR);

    // Inverse plane hit-testing (Voronoi nearest-ring + latched drag axis)
    auto dist2D = [](ImVec2 a, ImVec2 b) -> float {
        return std::hypot(a.x - b.x, a.y - b.y);
    };
    auto hitTestAxis = [&](ImVec2 mp) -> DomeDragAxis {
        const float dx = (mp.x - c.x) / R;
        const float dy = -(mp.y - c.y) / (R * kTiltSin);
        const float rPlane = std::hypot(dx, dy);
        const float absDeg = std::abs(std::atan2(-dx, dy)) * (180.0f / kPi);

        // Priority 1: Prominent ◎ Width handles
        if (canDragWidth && (dist2D(mp, hWidthL) <= dp(17.0f) || dist2D(mp, hWidthR) <= dp(17.0f))) {
            return DomeDragAxis::Width;
        }
        // Priority 2: Dedicated 180° bottom radial Ambience grip ↕
        if (canDragAmb && dist2D(mp, hAmbBot) <= dp(19.0f)) {
            return DomeDragAxis::Ambience;
        }
        // Priority 3: Voronoi nearest-ring arbitration between Width arc (1.00) and Ambience halo (rAmb)
        const float dW = std::abs(rPlane - 1.00f);
        const float dA = std::abs(rPlane - rAmb);
        const bool nearWidthArc = canDragWidth && dW < 0.11f && absDeg <= displayDeg + 8.0f && absDeg >= 20.0f;
        const bool nearAmbRing = canDragAmb && dA < 0.11f && (rAmb > 1.035f || absDeg > displayDeg + 12.0f);
        if (nearWidthArc && nearAmbRing) {
            return (dW <= dA) ? DomeDragAxis::Width : DomeDragAxis::Ambience;
        }
        if (nearWidthArc) return DomeDragAxis::Width;
        if (nearAmbRing)  return DomeDragAxis::Ambience;
        return DomeDragAxis::None;
    };

    bool changed = false;
    const ImVec2 mousePos = ImGui::GetIO().MousePos;
    DomeDragAxis hoverAxis = hovered ? hitTestAxis(mousePos) : DomeDragAxis::None;

    if (hovered && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
        const SceneProfile defProf = ConfigStore::defaultSceneProfile(uiIsGreenMode_, curSlot);
        if (hoverAxis == DomeDragAxis::Width && canDragWidth) {
            config_.params.stretchMaxDeg = defProf.stretchMaxDeg;
            changed = true;
            domeDragAxis_ = DomeDragAxis::None;
        } else if (hoverAxis == DomeDragAxis::Ambience && canDragAmb) {
            config_.params.ambienceAmount = defProf.ambienceAmount;
            changed = true;
            domeDragAxis_ = DomeDragAxis::None;
        }
    } else if (activated) {
        domeDragAxis_ = hitTestAxis(mousePos);
    }

    if (!active ||
        (domeDragAxis_ == DomeDragAxis::Width && !canDragWidth) ||
        (domeDragAxis_ == DomeDragAxis::Ambience && !canDragAmb)) {
        domeDragAxis_ = DomeDragAxis::None;
    } else if (domeDragAxis_ != DomeDragAxis::None && ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
        const float dx = (mousePos.x - c.x) / R;
        const float dy = -(mousePos.y - c.y) / (R * kTiltSin);
        const float rPlane = std::hypot(dx, dy);
        if (domeDragAxis_ == DomeDragAxis::Width && canDragWidth && rPlane >= 0.15f) {
            const float rawDeg = std::clamp(std::abs(std::atan2(-dx, dy)) * (180.0f / kPi), 30.0f, 135.0f);
            float snapped = std::round(rawDeg);
            for (float snapPt : { 30.0f, 45.0f, 90.0f, 135.0f }) {
                if (std::abs(rawDeg - snapPt) < 1.8f) { snapped = snapPt; break; }
            }
            if (std::abs(snapped - config_.params.stretchMaxDeg) > 0.05f) {
                config_.params.stretchMaxDeg = snapped;
                changed = true;
            }
        } else if (domeDragAxis_ == DomeDragAxis::Ambience && canDragAmb) {
            const float normAmb = std::clamp((rPlane - kAmbMinR) / (kAmbMaxR - kAmbMinR), 0.0f, 1.0f);
            float pct = std::round(normAmb * 150.0f);
            if (std::abs(pct - 100.0f) < 2.2f) pct = 100.0f;
            const float nextAmb = pct * 0.01f;
            if (std::abs(nextAmb - config_.params.ambienceAmount) > 0.002f) {
                config_.params.ambienceAmount = nextAmb;
                changed = true;
            }
        }
    }

    const DomeDragAxis focusAxis = (domeDragAxis_ != DomeDragAxis::None) ? domeDragAxis_ : hoverAxis;
    const bool hiWidth = (focusAxis == DomeDragAxis::Width) || hoverReadoutWidth_;
    const bool hiAmb = (focusAxis == DomeDragAxis::Ambience) || hoverReadoutAmb_;

    // Independent per-axis hover dwell timer (decoupled from single-widget ##spatial_dome HoveredIdTimer
    // and immune to hoverReadoutWidth_/hoverReadoutAmb_ capsule cross-triggering!)
    if (domeDragAxis_ != DomeDragAxis::None || !hovered || hoverAxis == DomeDragAxis::None) {
        domeHoverAxis_ = DomeDragAxis::None;
        domeHoverSec_ = 0.0f;
    } else if (hoverAxis != domeHoverAxis_) {
        domeHoverAxis_ = hoverAxis;
        domeHoverSec_ = 0.0f;
    } else {
        domeHoverSec_ += std::clamp(ImGui::GetIO().DeltaTime, 0.001f, 0.05f);
    }

    if (hovered || domeDragAxis_ != DomeDragAxis::None) {
        if (focusAxis == DomeDragAxis::Width) {
            ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        } else if (focusAxis == DomeDragAxis::Ambience) {
            ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeNS);
        }
    }

    // Helper: feathered annulus quad-strip on floor plane (using exact TexUvWhitePixel)
    auto drawAmbienceHalf = [&](bool backHalf) {
        if (!canDragAmb) return;
        const ImVec2 uv = ImGui::GetFontTexUvWhitePixel();
        constexpr int kSteps = 44;
        const float aStart = backHalf ? -kPi * 0.5f : kPi * 0.5f;
        const float aEnd   = backHalf ?  kPi * 0.5f : kPi * 1.5f;

        if (rAmb > 1.005f) {
            const float boost = hiAmb ? 1.45f : 1.0f;
            const float amtFrac = std::clamp(ambVal / 1.5f, 0.0f, 1.0f);
            const ImU32 innerA = static_cast<ImU32>(std::clamp((18.0f + 44.0f * amtFrac) * boost, 0.0f, 120.0f));
            const ImU32 outerA = static_cast<ImU32>(std::clamp((4.0f + 14.0f * amtFrac) * boost, 0.0f, 45.0f));
            const ImU32 colIn  = IM_COL32(56, 198, 246, innerA);
            const ImU32 colOut = IM_COL32(124, 108, 246, outerA);

            dl->PrimReserve(kSteps * 6, (kSteps + 1) * 2);
            const ImDrawIdx base = static_cast<ImDrawIdx>(dl->_VtxCurrentIdx);
            for (int i = 0; i <= kSteps; ++i) {
                const float az = aStart + (aEnd - aStart) * (static_cast<float>(i) / kSteps);
                dl->PrimWriteVtx(projFloor(az, 1.00f), uv, colIn);
                dl->PrimWriteVtx(projFloor(az, rAmb),  uv, colOut);
            }
            for (int i = 0; i < kSteps; ++i) {
                const ImDrawIdx v0 = static_cast<ImDrawIdx>(base + i * 2);
                const ImDrawIdx v1 = static_cast<ImDrawIdx>(v0 + 1);
                const ImDrawIdx v2 = static_cast<ImDrawIdx>(v0 + 2);
                const ImDrawIdx v3 = static_cast<ImDrawIdx>(v0 + 3);
                dl->PrimWriteIdx(v0); dl->PrimWriteIdx(v1); dl->PrimWriteIdx(v3);
                dl->PrimWriteIdx(v0); dl->PrimWriteIdx(v3); dl->PrimWriteIdx(v2);
            }
        }

        // Delicate dashed luminous outer boundary ring
        constexpr int kDashes = 44;
        const ImU32 dashCol = hiAmb
            ? IM_COL32(120, 236, 255, 225)
            : (rAmb > 1.005f ? IM_COL32(94, 210, 246, 120) : IM_COL32(128, 152, 186, 65));
        const float dashTh = hiAmb ? dp(1.8f) : dp(1.2f);
        for (int d = 0; d < kDashes; ++d) {
            const float a0 = (static_cast<float>(d) / kDashes) * 2.0f * kPi;
            const float a1 = ((static_cast<float>(d) + 0.56f) / kDashes) * 2.0f * kPi;
            const float mid = 0.5f * (a0 + a1);
            const bool isBack = (std::cos(mid) > 0.0f);
            if (isBack != backHalf) continue;
            // Leave tiny clean gap right where the bottom 180 deg grip sits
            if (!backHalf && std::abs(std::sin(mid)) < 0.10f && std::cos(mid) < 0.0f) continue;
            ImVec2 dpts[4];
            for (int j = 0; j < 4; ++j) {
                dpts[j] = projFloor(a0 + (a1 - a0) * (j / 3.0f), rAmb);
            }
            dl->AddPolyline(dpts, 4, dashCol, dashTh, 0);
        }
    };

    // Helper: APL Virtuoso-style 3D oriented miniature studio monitor facing center (0,0,0)
    auto drawSpeaker3D = [&](float azDeg, float energy, ImU32 accentCol) {
        const float az = azDeg * kDeg2Rad;
        const float rSpk = 1.115f;  // Cleanly outside R=1.00 width arc & ◎ handles (zero overlap at ±30°/±90°/±135°!)
        const float px = -std::sin(az) * rSpk;
        const float py =  std::cos(az) * rSpk;
        // Forward inward toward listener & tangent right
        const float fx =  std::sin(az), fy = -std::cos(az);
        const float tx =  std::cos(az), ty =  std::sin(az);

        const float hw = 0.072f;
        const float hd = 0.048f;
        const float zBot = -0.015f;
        const float zTop =  0.112f;

        auto corner = [&](float sT, float sF, float z) -> ImVec2 {
            return proj3D(px + tx * (sT * hw) + fx * (sF * hd),
                          py + ty * (sT * hw) + fy * (sF * hd), z);
        };

        // Front face (+hd inward), Back face (-hd outward)
        const ImVec2 flB = corner(-1, +1, zBot), frB = corner(+1, +1, zBot);
        const ImVec2 flT = corner(-1, +1, zTop), frT = corner(+1, +1, zTop);
        const ImVec2 blB = corner(-1, -1, zBot), brB = corner(+1, -1, zBot);
        const ImVec2 blT = corner(-1, -1, zTop), brT = corner(+1, -1, zTop);

        const float glow = std::clamp(energy, 0.0f, 1.0f);
        const ImU32 cabDark  = IM_COL32(20, 28, 44, 246);
        const ImU32 cabSide  = IM_COL32(28, 39, 60, 246);
        const ImU32 cabTop   = IM_COL32(40, 54, 80, 246);
        const ImU32 cabLine  = IM_COL32(132, 162, 204, 195);
        const ImU32 edgeCol  = (accentCol & 0x00FFFFFFu) | (static_cast<ImU32>(145 + 110 * glow) << 24);
        const ImU32 glowFill = (accentCol & 0x00FFFFFFu) | (static_cast<ImU32>(80 + 175 * glow) << 24);

        // Soft floor contact shadow
        dl->AddEllipseFilled(proj3D(px, py, 0.0f), ImVec2(R * 0.092f, R * 0.060f), IM_COL32(4, 7, 14, 145), 0.0f, 16);

        // Determine visible vertical side faces based on orthographic view direction (looking from -Y, +Z toward +Y)
        const bool frontClear = (fy < -0.25f);  // Front speakers (C, FL, FR) show full front baffle
        const bool backVisible = (fy > -0.15f);

        if (backVisible) {
            dl->AddQuadFilled(blB, brB, brT, blT, cabDark);
            dl->AddQuad(blB, brB, brT, blT, IM_COL32(102, 126, 162, 165), dp(1.0f));
        }
        // Left & right side walls (draw both with subtle outline so side speakers SL/SR pop cleanly!)
        dl->AddQuadFilled(blB, flB, flT, blT, cabSide);
        dl->AddQuad(blB, flB, flT, blT, IM_COL32(102, 126, 162, 150), dp(1.0f));
        dl->AddQuadFilled(brB, frB, frT, brT, cabSide);
        dl->AddQuad(brB, frB, frT, brT, IM_COL32(102, 126, 162, 150), dp(1.0f));

        // Top cabinet face (always visible from 54 deg above)
        dl->AddQuadFilled(flT, frT, brT, blT, cabTop);
        dl->AddQuad(flT, frT, brT, blT, cabLine, dp(1.1f));

        // Front acoustic baffle (glowing studio monitor face pointing inward)
        if (frontClear) {
            dl->AddQuadFilled(flB, frB, frT, flT, IM_COL32(14, 24, 40, 250));
            dl->AddQuad(flB, frB, frT, flT, edgeCol, dp(1.45f));
            const ImVec2 midF = proj3D(px + fx * hd, py + fy * hd, 0.5f * (zBot + zTop));
            if (glow > 0.06f) {
                dl->AddCircleFilled(midF, dp(6.5f + 4.5f * glow), (accentCol & 0x00FFFFFFu) | (static_cast<ImU32>(46 * glow) << 24), 16);
            }
            dl->AddCircleFilled(midF, dp(3.0f + 1.1f * glow), glowFill, 14);
            dl->AddCircle(midF, dp(4.5f), edgeCol, 14, dp(1.05f));
        } else {
            // Side (SL/SR) & Rear (RL/RR) speakers: crisp APL-style glowing inward rim + directional top chevron!
            if (fy < 0.20f) {
                dl->AddQuadFilled(flB, frB, frT, flT, IM_COL32(16, 28, 46, 248));
                dl->AddQuad(flB, frB, frT, flT, edgeCol, dp(1.35f));
            }
            dl->AddLine(flT, frT, edgeCol, dp(2.2f));
            const ImVec2 tip = proj3D(px + fx * (hd * 0.68f), py + fy * (hd * 0.68f), zTop);
            const ImVec2 bL  = proj3D(px - tx * (hw * 0.48f) - fx * (hd * 0.28f), py - ty * (hw * 0.48f) - fy * (hd * 0.28f), zTop);
            const ImVec2 bR  = proj3D(px + tx * (hw * 0.48f) - fx * (hd * 0.28f), py + ty * (hw * 0.48f) - fy * (hd * 0.28f), zTop);
            dl->AddTriangleFilled(tip, bL, bR, glowFill);
        }
    };

    // =========================================================================
    // LAYER 1 (FAR): Back-half of outer atmosphere halo ring (behind glass dome)
    // =========================================================================
    drawAmbienceHalf(true);

    // =========================================================================
    // LAYER 2: Obsidian floor disc + concentric grids + subtle cross-axes
    // =========================================================================
    const float floorRx = R;
    const float floorRy = R * kTiltSin;
    if (enabled) {
        dl->AddEllipseFilled(c, ImVec2(floorRx + dp(10), floorRy + dp(8)),
                             isNative ? IM_COL32(52, 211, 153, 12) : IM_COL32(38, 216, 246, 12), 0.0f, 64);
    }
    dl->AddEllipseFilled(c, ImVec2(floorRx, floorRy), IM_COL32(11, 16, 26, 224), 0.0f, 64);
    dl->AddEllipse(c, ImVec2(floorRx, floorRy),
                   enabled ? IM_COL32(255, 255, 255, 38) : IM_COL32(255, 255, 255, 24), 0.0f, 64, dp(1.2f));
    dl->AddEllipse(c, ImVec2(floorRx * 0.66f, floorRy * 0.66f), IM_COL32(255, 255, 255, 18), 0.0f, 52, 1.0f);
    dl->AddEllipse(c, ImVec2(floorRx * 0.33f, floorRy * 0.33f), IM_COL32(255, 255, 255, 14), 0.0f, 36, 1.0f);
    dl->AddLine(proj3D(-1.0f, 0.0f, 0.0f), proj3D(1.0f, 0.0f, 0.0f), IM_COL32(255, 255, 255, 14), 1.0f);
    dl->AddLine(proj3D(0.0f, -1.0f, 0.0f), proj3D(0.0f, 1.0f, 0.0f), IM_COL32(255, 255, 255, 14), 1.0f);

    // =========================================================================
    // LAYER 3: 2.5D Translucent Glass Dome Shell (Back ribs + dome arch silhouette)
    // =========================================================================
    const bool showDomeShell = enabled && !isStereo20;
    if (showDomeShell) {
        const ImU32 domeRimCol = isContinuous3OA ? IM_COL32(126, 214, 250, 56) : IM_COL32(160, 185, 220, 26);
        const ImU32 domeLatCol = isContinuous3OA ? IM_COL32(142, 178, 250, 34) : IM_COL32(150, 175, 210, 16);
        const ImU32 domeRibCol = isContinuous3OA ? IM_COL32(142, 182, 250, 28) : IM_COL32(150, 175, 210, 14);

        // Outer glass dome silhouette semicircle arching overhead from (-R, 0) to (+R, 0)
        dl->PathClear();
        dl->PathArcTo(c, R, kPi, 2.0f * kPi, 48);
        dl->PathStroke(domeRimCol, dp(1.25f), 0);

        // Two translucent upper latitude rings (el = 32 deg, 62 deg)
        for (float elDeg : { 32.0f, 62.0f }) {
            const float el = elDeg * kDeg2Rad;
            const float ce = std::cos(el);
            const float se = std::sin(el);
            const ImVec2 latC(c.x, c.y - R * se * kTiltCos);
            dl->AddEllipse(latC, ImVec2(R * ce, R * ce * kTiltSin), domeLatCol, 0.0f, 48, 1.0f);
        }

        // Subtle meridian ribs curving up to dome zenith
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

    // Explicit speaker layouts with exact radarEma sector binding (C4 fix!)
    struct SpkSpec { float deg; int secIdx; };
    std::vector<SpkSpec> speakers;
    const ImU32 spkAccent = isNative ? kColGreen : kColCyan;
    if (enabled && !isContinuous3OA) {
        if (isStereo20) {
            speakers = { { 30.0f, 3 }, { -30.0f, 29 } };
        } else if (is51) {
            speakers = { { 0.0f, 0 }, { 30.0f, 3 }, { -30.0f, 29 }, { 110.0f, 8 }, { -110.0f, 24 } };
        } else {
            speakers = { { 0.0f, 0 }, { 30.0f, 3 }, { -30.0f, 29 }, { 90.0f, 8 }, { -90.0f, 24 }, { 135.0f, 12 }, { -135.0f, 20 } };
        }
    }

    // =========================================================================
    // LAYER 4: Back-half oriented APL speakers (y_w > 0: C, FL, FR)
    // =========================================================================
    for (const auto& sp : speakers) {
        if (std::cos(sp.deg * kDeg2Rad) > 0.05f) {
            drawSpeaker3D(sp.deg, telDisp_.radarEma[sp.secIdx], spkAccent);
        }
    }

    // =========================================================================
    // LAYER 5: Active Soundfield Energy OR Spatial-OFF Horizontal L/R Bars
    // =========================================================================
    if (!enabled) {
        // Honest Spatial-OFF visual: NO 3OA/7.1 grey surround field!
        // Symmetric horizontal L/R real-time capsule level bars radiating from earcups along centerline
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
                // Tapered gentle height profile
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
    } else if (isContinuous3OA) {
        // WideStage 3OA: Continuous 96-point Catmull-Rom polar aurora cloud + 3D upper dome height veil!
        constexpr int kSmoothPts = 96;
        ImVec2 floorPts[kSmoothPts];
        ImVec2 upperPts[kSmoothPts];
        ImU32  floorCols[kSmoothPts];
        ImU32  upperCols[kSmoothPts];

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
            return std::clamp(v, 0.0f, 1.0f);  // M2 fix: prevent negative-radius bow-tie overshoot!
        };

        float maxEnergy = 0.0f;
        const float heightLift = 0.14f + 0.42f * std::clamp(config_.params.heightAmount, 0.0f, 1.0f);
        for (int i = 0; i < kSmoothPts; ++i) {
            const float frac = static_cast<float>(i) / kSmoothPts;
            const float az = frac * 2.0f * kPi;
            const float val = sampleCatmull(frac * kRadarSectors);
            maxEnergy = std::max(maxEnergy, val);

            const float rFloor = 0.14f + 0.82f * val;
            floorPts[i] = projFloor(az, rFloor);
            floorCols[i] = IM_COL32(38, 216, 246, static_cast<ImU32>(22 + 128 * val));

            // 3D dome elevation crest: lifts energy smoothly upward inside the glass dome
            const float rUpper = 0.10f + 0.62f * val;
            const float zUpper = heightLift * (0.20f + 0.80f * val);
            upperPts[i] = proj3D(-std::sin(az) * rUpper, std::cos(az) * rUpper, zUpper);
            upperCols[i] = IM_COL32(132, 128, 250, static_cast<ImU32>(10 + 72 * val));
        }

        if (maxEnergy > 0.015f) {
            const ImVec2 uv = ImGui::GetFontTexUvWhitePixel();
            const float envA = std::clamp(maxEnergy * 3.5f, 0.0f, 1.0f);

            // 1) Floor radial-gradient triangle fan (translucent center -> luminous cyan perimeter)
            {
                dl->PrimReserve(kSmoothPts * 3, kSmoothPts + 1);
                const ImDrawIdx base = static_cast<ImDrawIdx>(dl->_VtxCurrentIdx);
                dl->PrimWriteVtx(c, uv, IM_COL32(38, 216, 246, static_cast<ImU32>(16 * envA)));
                for (int i = 0; i < kSmoothPts; ++i) dl->PrimWriteVtx(floorPts[i], uv, floorCols[i]);
                for (int i = 0; i < kSmoothPts; ++i) {
                    dl->PrimWriteIdx(base);
                    dl->PrimWriteIdx(static_cast<ImDrawIdx>(base + 1 + i));
                    dl->PrimWriteIdx(static_cast<ImDrawIdx>(base + 1 + ((i + 1) % kSmoothPts)));
                }
            }

            // 2) Crisp anti-aliased glowing aurora rim + soft outer bloom
            dl->AddPolyline(floorPts, kSmoothPts, IM_COL32(38, 216, 246, static_cast<ImU32>(48 * envA)), dp(5.0f), ImDrawFlags_Closed);
            dl->AddPolyline(floorPts, kSmoothPts, IM_COL32(106, 236, 255, static_cast<ImU32>(210 * envA)), dp(1.8f), ImDrawFlags_Closed);

            // 3) 3D upper-dome translucent violet-cyan height veil (native 3D sphere representation!)
            const ImVec2 domeCrestC = proj3D(0.0f, 0.0f, heightLift * (0.45f + 0.55f * maxEnergy));
            {
                dl->PrimReserve(kSmoothPts * 3, kSmoothPts + 1);
                const ImDrawIdx base = static_cast<ImDrawIdx>(dl->_VtxCurrentIdx);
                dl->PrimWriteVtx(domeCrestC, uv, IM_COL32(160, 152, 255, static_cast<ImU32>(42 * envA)));
                for (int i = 0; i < kSmoothPts; ++i) dl->PrimWriteVtx(upperPts[i], uv, upperCols[i]);
                for (int i = 0; i < kSmoothPts; ++i) {
                    dl->PrimWriteIdx(base);
                    dl->PrimWriteIdx(static_cast<ImDrawIdx>(base + 1 + i));
                    dl->PrimWriteIdx(static_cast<ImDrawIdx>(base + 1 + ((i + 1) % kSmoothPts)));
                }
            }
            dl->AddPolyline(upperPts, kSmoothPts, IM_COL32(168, 178, 255, static_cast<ImU32>(105 * envA)), dp(1.25f), ImDrawFlags_Closed);
        }
    } else {
        // Discrete multi-speaker modes (7.1 / 5.1 / 2.0): clean radial-gradient wide speaker wedges
        const ImVec2 uv = ImGui::GetFontTexUvWhitePixel();
        const float halfW = (isStereo20 ? 15.0f : 11.5f) * kDeg2Rad;
        constexpr int kWedgeSegs = 10;
        const ImU32 baseRgb = isNative ? IM_COL32(52, 211, 153, 0) : IM_COL32(38, 216, 246, 0);

        for (const auto& sp : speakers) {
            const float norm = telDisp_.radarEma[sp.secIdx];
            if (norm < 0.02f) continue;
            const float azC = sp.deg * kDeg2Rad;
            const float rLen = 0.22f + 0.75f * norm;
            const ImU32 colC = baseRgb | (static_cast<ImU32>(18 + 25 * norm) << 24);
            const ImU32 colE = baseRgb | (static_cast<ImU32>(52 + 135 * norm) << 24);

            dl->PrimReserve(kWedgeSegs * 3, kWedgeSegs + 2);
            const ImDrawIdx base = static_cast<ImDrawIdx>(dl->_VtxCurrentIdx);
            dl->PrimWriteVtx(c, uv, colC);
            ImVec2 arcPts[kWedgeSegs + 1];
            for (int i = 0; i <= kWedgeSegs; ++i) {
                const float a = (azC - halfW) + (2.0f * halfW) * (static_cast<float>(i) / kWedgeSegs);
                arcPts[i] = projFloor(a, rLen);
                dl->PrimWriteVtx(arcPts[i], uv, colE);
            }
            for (int i = 0; i < kWedgeSegs; ++i) {
                dl->PrimWriteIdx(base);
                dl->PrimWriteIdx(static_cast<ImDrawIdx>(base + 1 + i));
                dl->PrimWriteIdx(static_cast<ImDrawIdx>(base + 2 + i));
            }
            dl->AddPolyline(arcPts, kWedgeSegs + 1, baseRgb | (static_cast<ImU32>(110 + 130 * norm) << 24), dp(1.6f), 0);
        }
    }

    // =========================================================================
    // LAYER 6: Central Listener Head (+ Headphones unless Home Theater mode)
    // =========================================================================
    const float hr = dp(13.5f);
    dl->AddCircleFilled(c, hr, IM_COL32(20, 26, 40, 255), 28);
    dl->AddCircle(c, hr, enabled ? (isNative ? kColGreen : kColCyan) : IM_COL32(138, 152, 176, 195), 28, dp(1.65f));
    dl->AddTriangleFilled(ImVec2(c.x, c.y - hr - dp(4.8f)),
                          ImVec2(c.x - dp(4.0f), c.y - hr + dp(0.6f)),
                          ImVec2(c.x + dp(4.0f), c.y - hr + dp(0.6f)),
                          enabled ? (isNative ? kColGreen : kColCyanBright) : kColTextSecondary);
    if (!isHt) {
        const ImU32 cupCol = enabled ? IM_COL32(222, 234, 248, 232) : IM_COL32(182, 194, 214, 210);
        dl->AddRectFilled(ImVec2(c.x - hr - dp(4.4f), c.y - dp(6.0f)),
                          ImVec2(c.x - hr - dp(0.6f), c.y + dp(6.0f)), cupCol, dp(2.2f));
        dl->AddRectFilled(ImVec2(c.x + hr + dp(0.6f), c.y - dp(6.0f)),
                          ImVec2(c.x + hr + dp(4.4f), c.y + dp(6.0f)), cupCol, dp(2.2f));
    }

    // =========================================================================
    // LAYER 7: Front-half oriented APL speakers (y_w <= 0: SL, SR, RL, RR)
    // =========================================================================
    for (const auto& sp : speakers) {
        if (std::cos(sp.deg * kDeg2Rad) <= 0.05f) {
            drawSpeaker3D(sp.deg, telDisp_.radarEma[sp.secIdx], spkAccent);
        }
    }

    // =========================================================================
    // LAYER 8: Front-half of outer atmosphere halo ring (in front of floor)
    // =========================================================================
    drawAmbienceHalf(false);

    // =========================================================================
    // LAYER 9: Interactive Width Arc (±stretchMaxDeg) + Topmost ◎ & ↕ Handles
    // =========================================================================
    if (enabled) {
        // Subtle dark track slot for full 30..135 deg adjustable span
        if (canDragWidth) {
            ImVec2 trPts[49];
            for (int i = 0; i <= 48; ++i) {
                const float deg = -135.0f + 270.0f * (static_cast<float>(i) / 48.0f);
                trPts[i] = projFloor(deg * kDeg2Rad, 1.00f);
            }
            dl->AddPolyline(trPts, 49, IM_COL32(120, 145, 180, hiWidth ? 95 : 52), dp(3.0f), 0);
        }

        // Glowing active expansion arc along equator
        const ImU32 arcCol = isNative ? kColGreen : (hiWidth ? kColCyanBright : kColCyan);
        constexpr int kArcSegs = 56;
        ImVec2 actPts[kArcSegs + 1];
        for (int i = 0; i <= kArcSegs; ++i) {
            const float deg = -displayDeg + (2.0f * displayDeg) * (static_cast<float>(i) / kArcSegs);
            actPts[i] = projFloor(deg * kDeg2Rad, 1.00f);
        }
        dl->AddPolyline(actPts, kArcSegs + 1, (arcCol & 0x00FFFFFFu) | (static_cast<ImU32>(hiWidth ? 90 : 52) << 24),
                        dp(hiWidth ? 7.5f : 5.5f), 0);
        dl->AddPolyline(actPts, kArcSegs + 1, arcCol, dp(hiWidth ? 3.2f : 2.5f), 0);

        // Soft reference angle ticks when hovering/dragging width
        if (canDragWidth && hiWidth) {
            ImGui::PushFont(fonts_.mono ? fonts_.mono : fonts_.regular, 15.0f);
            for (float tickDeg : { 30.0f, 90.0f, 135.0f }) {
                for (float sgn : { 1.0f, -1.0f }) {
                    const float a = sgn * tickDeg * kDeg2Rad;
                    dl->AddLine(projFloor(a, 0.94f), projFloor(a, 1.05f), IM_COL32(160, 226, 255, 155), dp(1.4f));
                }
            }
            ImGui::PopFont();
        }

        // Prominent ◎ draggable handles at both ends of Width arc (always topmost!)
        if (canDragWidth) {
            const float outR = dp(hiWidth ? 9.5f : 7.8f);
            const float inR  = dp(hiWidth ? 3.6f : 3.0f);
            for (const ImVec2& hp : { hWidthL, hWidthR }) {
                if (hiWidth) {
                    dl->AddCircleFilled(hp, outR + dp(4.5f), IM_COL32(38, 216, 246, 52), 24);
                }
                dl->AddCircleFilled(hp, outR, IM_COL32(14, 21, 34, 248), 24);
                dl->AddCircle(hp, outR, hiWidth ? kColCyanBright : kColCyan, 24, dp(1.85f));
                dl->AddCircleFilled(hp, inR, hiWidth ? kColCyanBright : kColCyan, 16);
            }
        }

        // Dedicated bottom 180° radial grip ↕ for outer Ambience halo ring
        if (canDragAmb) {
            const float pillW = dp(hiAmb ? 26.0f : 22.0f);
            const float pillH = dp(hiAmb ? 14.0f : 12.0f);
            const ImVec2 gp0(hAmbBot.x - pillW * 0.5f, hAmbBot.y - pillH * 0.5f);
            const ImVec2 gp1(hAmbBot.x + pillW * 0.5f, hAmbBot.y + pillH * 0.5f);
            if (hiAmb) {
                dl->AddRectFilled(ImVec2(gp0.x - dp(3), gp0.y - dp(3)), ImVec2(gp1.x + dp(3), gp1.y + dp(3)),
                                  IM_COL32(124, 152, 255, 52), pillH);
            }
            dl->AddRectFilled(gp0, gp1, IM_COL32(16, 23, 38, 245), pillH * 0.5f);
            dl->AddRect(gp0, gp1, hiAmb ? kColCyanBright : IM_COL32(118, 200, 245, 195), pillH * 0.5f, 0, dp(1.4f));
            // Subtle up/down radial chevrons inside grip
            const ImU32 chevCol = hiAmb ? kColCyanBright : IM_COL32(168, 216, 245, 220);
            const float cw = dp(3.6f), ch = dp(2.4f);
            dl->AddLine(ImVec2(hAmbBot.x - cw, hAmbBot.y - dp(1.2f)), ImVec2(hAmbBot.x, hAmbBot.y - dp(1.2f) - ch), chevCol, dp(1.3f));
            dl->AddLine(ImVec2(hAmbBot.x + cw, hAmbBot.y - dp(1.2f)), ImVec2(hAmbBot.x, hAmbBot.y - dp(1.2f) - ch), chevCol, dp(1.3f));
            dl->AddLine(ImVec2(hAmbBot.x - cw, hAmbBot.y + dp(1.2f)), ImVec2(hAmbBot.x, hAmbBot.y + dp(1.2f) + ch), chevCol, dp(1.3f));
            dl->AddLine(ImVec2(hAmbBot.x + cw, hAmbBot.y + dp(1.2f)), ImVec2(hAmbBot.x, hAmbBot.y + dp(1.2f) + ch), chevCol, dp(1.3f));
        }
    }

    // =========================================================================
    // LAYER 10: Compass Labels (Guaranteed outside dome apex & 150% halo!)
    // =========================================================================
    ImGui::PushFont(fonts_.mono ? fonts_.mono : fonts_.regular, 18.0f);
    const ImVec2 sz0 = ImGui::CalcTextSize("0°");
    const ImVec2 szL = ImGui::CalcTextSize("L");
    const ImVec2 szR = ImGui::CalcTextSize("R");
    const float topRimY = c.y - std::max(1.00f, kAmbMaxR * kTiltSin) * R;
    dl->AddText(ImVec2(c.x - sz0.x * 0.5f, topRimY - sz0.y - dp(5.0f)), kColTextSecondary, "0°");
    dl->AddText(ImVec2(c.x - kAmbMaxR * R - szL.x - dp(8.0f), c.y - szL.y * 0.5f), kColTextSecondary, "L");
    dl->AddText(ImVec2(c.x + kAmbMaxR * R + dp(8.0f), c.y - szR.y * 0.5f), kColTextSecondary, "R");
    ImGui::PopFont();

    // Tooltips: active drag shows label + live value; deliberate handle/ring hover shows exact handle name
    if (domeDragAxis_ == DomeDragAxis::Width && canDragWidth) {
        DolbyTooltipFmt(dpiScale_, "声场宽度  %.0f°", config_.params.stretchMaxDeg);
    } else if (domeDragAxis_ == DomeDragAxis::Ambience && canDragAmb) {
        DolbyTooltipFmt(dpiScale_, "空间氛围  %.0f%%", config_.params.ambienceAmount * 100.0f);
    } else if (domeHoverSec_ >= 0.10f) {
        if (domeHoverAxis_ == DomeDragAxis::Width && canDragWidth) {
            DolbyTooltip("声场宽度", dpiScale_);
        } else if (domeHoverAxis_ == DomeDragAxis::Ambience && canDragAmb) {
            DolbyTooltip("空间氛围", dpiScale_);
        }
    }

    return changed;
}

void SpatialStageApp::drawCombinedEqPlot(float width, float height) {
    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    ImGui::InvisibleButton("##eq_plot", ImVec2(width, height));
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 p1(p0.x + width, p0.y + height);

    dl->AddRectFilled(p0, p1, IM_COL32(12, 16, 26, 175), dp(8.0f));
    dl->AddRect(p0, p1, kColHairline, dp(8.0f));

    const float midY = p0.y + height * 0.5f;
    dl->AddLine(ImVec2(p0.x + dp(6), midY), ImVec2(p1.x - dp(6), midY), IM_COL32(255, 255, 255, 36), 1.0f);
    dl->AddLine(ImVec2(p0.x + dp(6), p0.y + height * 0.25f), ImVec2(p1.x - dp(6), p0.y + height * 0.25f), kColHairline, 1.0f);
    dl->AddLine(ImVec2(p0.x + dp(6), p0.y + height * 0.75f), ImVec2(p1.x - dp(6), p0.y + height * 0.75f), kColHairline, 1.0f);

    const float logMin = std::log10(20.0f), logMax = std::log10(20000.0f);
    for (float gf : {100.0f, 1000.0f, 10000.0f}) {
        const float tx = (std::log10(gf) - logMin) / (logMax - logMin);
        const float x = p0.x + tx * width;
        dl->AddLine(ImVec2(x, p0.y + dp(6)), ImVec2(x, p1.y - dp(6)), kColHairline, 1.0f);
    }

    const auto& p = config_.params;
    const float str = std::clamp(p.eqStrength, 0.0f, 1.0f);
    constexpr int N = 80;
    ImVec2 pts[N];
    for (int i = 0; i < N; ++i) {
        const float t = static_cast<float>(i) / static_cast<float>(N - 1);
        const float fHz = std::pow(10.0f, logMin + t * (logMax - logMin));
        float totalDb = 0.0f;
        if (p.eqEnabled) {
            if (p.useCustomPeq) {
                for (int b = 0; b < p.customPeqCount && b < kMaxCustomPeqBands; ++b) {
                    if (p.customPeq[b].enabled) {
                        totalDb += biquadMagDb(p.customPeq[b].type, p.customPeq[b].freqHz,
                                               p.customPeq[b].gainDb * str, p.customPeq[b].q, fHz);
                    }
                }
            } else {
                for (int b = 0; b < kNumGraphicEqBands; ++b) {
                    totalDb += biquadMagDb(0, kGraphicEqFreqs[b], p.graphicGainsDb[b] * str, 1.41f, fHz);
                }
            }
            totalDb += biquadMagDb(1, 105.0f, p.bassShelfDb * str, 0.707f, fHz);
            totalDb += biquadMagDb(2, 5000.0f, p.trebleShelfDb * str, 0.707f, fHz);
        }
        const float clamped = std::clamp(totalDb, -12.0f, 12.0f);
        pts[i] = ImVec2(p0.x + t * width, midY - (clamped / 12.0f) * (height * 0.44f));
    }

    if (p.eqEnabled) {
        for (int i = 0; i < N - 1; ++i) {
            dl->AddQuadFilled(pts[i], pts[i + 1], ImVec2(pts[i + 1].x, midY), ImVec2(pts[i].x, midY),
                              IM_COL32(38, 216, 246, 30));
        }
    }
    dl->AddPolyline(pts, N, p.eqEnabled ? kColCyan : IM_COL32(120, 134, 158, 130), dp(2.2f), 0);

    // Compact in-plot top-right status pill (matches RT auto-preamp + Option A user Preamp bit-for-bit!)
    ImGui::PushFont(fonts_.regular, 16.5f);
    if (p.eqEnabled) {
        const double fs = static_cast<double>(std::max(engine_.sampleRate(), 44100));
        float autoPeakDb = 0.0f, totalPreDb = 0.0f;
        EqBank::computeCustomEqPreampBreakdown(p, fs, autoPeakDb, totalPreDb);
        if (std::abs(autoPeakDb) < 0.05f) autoPeakDb = 0.0f;
        const float userPre = std::isfinite(p.eqUserPreampDb) ? p.eqUserPreampDb : 0.0f;
        char pBuf[64];
        if (std::abs(userPre) >= 0.05f) {
            std::snprintf(pBuf, sizeof(pBuf), "防破音 %+.1f · Preamp %+.1f dB", autoPeakDb, userPre);
        } else {
            std::snprintf(pBuf, sizeof(pBuf), "防破音衰减 %+.1f dB", autoPeakDb);
        }
        const float pw = ImGui::CalcTextSize(pBuf).x + dp(22.0f);
        DrawStatusPill(dl, ImVec2(p1.x - pw - dp(8.0f), p0.y + dp(6.0f)), pBuf, kColCyan, dpiScale_);
    } else {
        const char* offLbl = "默认关闭 · 保留原声";
        const float pw = ImGui::CalcTextSize(offLbl).x + dp(22.0f);
        DrawStatusPill(dl, ImVec2(p1.x - pw - dp(8.0f), p0.y + dp(6.0f)), offLbl, kColTextMuted, dpiScale_);
    }
    ImGui::PopFont();
}

void SpatialStageApp::drawHpCalEqPlot(float width, float height) {
    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    ImGui::InvisibleButton("##hp_cal_plot", ImVec2(width, height));
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 p1(p0.x + width, p0.y + height);

    dl->AddRectFilled(p0, p1, IM_COL32(12, 16, 26, 182), dp(8.0f));
    dl->AddRect(p0, p1, kColHairline, dp(8.0f));

    const float logMin = std::log10(20.0f);
    const float logMax = std::log10(20000.0f);
    auto freqToX = [&](float fHz) {
        const float t = std::clamp((std::log10(std::max(fHz, 20.0f)) - logMin) / (logMax - logMin), 0.0f, 1.0f);
        return p0.x + t * width;
    };

    const auto& p = config_.params;
    const bool hpBound = !config_.hpCalSelectedKey.empty() || config_.hpCalCustomMode;
    const bool isHt = (p.outputTarget != OutputTarget::Headphones) && p.hpCalBypassInHomeTheater;
    const bool pausedBySpatial = p.hpCalEqEnabled && p.hpCalBypassInHomeTheater && p.hpCalOnlyWhenSpatialOn && !p.spatialEnabled;
    const bool hasActiveEffect = (p.hpCalPeqCount > 0) || (std::abs(p.hpCalUserPreampDb) > 0.01f);
    const bool activelyRunning = p.hpCalEqEnabled && hasActiveEffect && !isHt && !pausedBySpatial;

    // Subtle visual protection zones (strictly aligned with active headphone & target applicability!)
    const bool subBassApplicable = hpBound && !config_.hpCalCustomMode &&
                                   (config_.hpCalTargetMode == 0) &&
                                   (hpUi_.activeFormFactor == HeadphoneFormFactor::OverEar ||
                                    hpUi_.activeFormFactor == HeadphoneFormFactor::OnEar) &&
                                   hpUi_.activeHasSameRigHd650;
    if (hpBound && !config_.hpCalCustomMode && config_.hpCalProtectSpatialHf) {
        const float x45 = freqToX(4500.0f);
        dl->AddRectFilled(ImVec2(x45, p0.y + dp(1.5f)), ImVec2(p1.x - dp(1.5f), p1.y - dp(1.5f)),
                          IM_COL32(56, 189, 248, 16), dp(6.0f), ImDrawFlags_RoundCornersRight);
        dl->AddLine(ImVec2(x45, p0.y + dp(6.0f)), ImVec2(x45, p1.y - dp(6.0f)),
                    IM_COL32(56, 189, 248, 70), 1.0f);
    }
    if (subBassApplicable && config_.hpCalKeepSubBass) {
        const float x90 = freqToX(90.0f);
        dl->AddRectFilled(ImVec2(p0.x + dp(1.5f), p0.y + dp(1.5f)), ImVec2(x90, p1.y - dp(1.5f)),
                          IM_COL32(52, 211, 153, 14), dp(6.0f), ImDrawFlags_RoundCornersLeft);
        dl->AddLine(ImVec2(x90, p0.y + dp(6.0f)), ImVec2(x90, p1.y - dp(6.0f)),
                    IM_COL32(52, 211, 153, 60), 1.0f);
    }

    const float midY = p0.y + height * 0.5f;
    dl->AddLine(ImVec2(p0.x + dp(6), midY), ImVec2(p1.x - dp(6), midY), IM_COL32(255, 255, 255, 36), 1.0f);
    dl->AddLine(ImVec2(p0.x + dp(6), p0.y + height * 0.25f), ImVec2(p1.x - dp(6), p0.y + height * 0.25f), kColHairline, 1.0f);
    dl->AddLine(ImVec2(p0.x + dp(6), p0.y + height * 0.75f), ImVec2(p1.x - dp(6), p0.y + height * 0.75f), kColHairline, 1.0f);

    for (float gf : { 100.0f, 1000.0f, 10000.0f }) {
        const float x = freqToX(gf);
        dl->AddLine(ImVec2(x, p0.y + dp(6)), ImVec2(x, p1.y - dp(6)), kColHairline, 1.0f);
    }

    // Readable axis labels
    ImGui::PushFont(fonts_.mono ? fonts_.mono : fonts_.regular, 16.5f);
    dl->AddText(ImVec2(p0.x + dp(8), p0.y + dp(3)), IM_COL32(150, 166, 192, 190), "+12 dB");
    dl->AddText(ImVec2(p0.x + dp(8), p1.y - dp(21)), IM_COL32(150, 166, 192, 190), "-12 dB");
    const std::pair<float, const char*> fTicks[3] = { {100.0f, "100 Hz"}, {1000.0f, "1 kHz"}, {10000.0f, "10 kHz"} };
    for (const auto& ft : fTicks) {
        const float x = freqToX(ft.first);
        dl->AddText(ImVec2(x + dp(4), p1.y - dp(21)), IM_COL32(150, 166, 192, 185), ft.second);
    }
    ImGui::PopFont();

    // High-resolution N=180 Cytomic TPT SVF curve (matches RT EqBank bit-for-bit!)
    constexpr int N = 180;
    ImVec2 pts[N];
    const float str = std::clamp(p.hpCalEqStrength, 0.0f, 1.0f);
    const double fs = static_cast<double>(std::max(engine_.sampleRate(), 44100));
    const bool drawCurve = (p.hpCalPeqCount > 0) && (p.hpCalEqEnabled || !config_.hpCalSelectedKey.empty() || config_.hpCalCustomMode);
    for (int i = 0; i < N; ++i) {
        const float t = static_cast<float>(i) / static_cast<float>(N - 1);
        const float fHz = std::pow(10.0f, logMin + t * (logMax - logMin));
        float db = 0.0f;
        if (drawCurve) {
            db = static_cast<float>(AutoEqCalibrator::evalBankMagDb(p.hpCalPeq, p.hpCalPeqCount, str, fHz, fs));
        }
        const float clamped = std::clamp(db, -12.0f, 12.0f);
        pts[i] = ImVec2(p0.x + t * width, midY - (clamped / 12.0f) * (height * 0.43f));
    }

    if (activelyRunning) {
        const ImDrawListFlags prevFlags = dl->Flags;
        dl->Flags &= ~ImDrawListFlags_AntiAliasedFill;
        for (int i = 0; i < N - 1; ++i) {
            dl->AddQuadFilled(pts[i], pts[i + 1], ImVec2(pts[i + 1].x, midY), ImVec2(pts[i].x, midY),
                              IM_COL32(38, 216, 246, 32));
        }
        dl->Flags = prevFlags;
        dl->AddPolyline(pts, N, kColCyan, dp(2.2f), 0);
    } else if (drawCurve && (isHt || pausedBySpatial)) {
        dl->AddPolyline(pts, N, IM_COL32(251, 191, 36, 150), dp(1.9f), 0);
    } else {
        dl->AddPolyline(pts, N, IM_COL32(120, 134, 158, 120), dp(1.8f), 0);
    }

    // Top-right in-plot status badge (transparent equal-loudness + Option A user Preamp!)
    ImGui::PushFont(fonts_.regular, 17.5f);
    if (isHt && p.hpCalEqEnabled) {
        const char* htMsg = "家庭影院模式 · 已自动旁路";
        const float pw = ImGui::CalcTextSize(htMsg).x + dp(22.0f);
        DrawStatusPill(dl, ImVec2(p1.x - pw - dp(8.0f), p0.y + dp(6.0f)), htMsg, kColAmber, dpiScale_);
    } else if (pausedBySpatial) {
        const char* pMsg = "原声模式 · 耳机优化已暂停";
        const float pw = ImGui::CalcTextSize(pMsg).x + dp(22.0f);
        DrawStatusPill(dl, ImVec2(p1.x - pw - dp(8.0f), p0.y + dp(6.0f)), pMsg, kColAmber, dpiScale_);
    } else if (activelyRunning) {
        float autoLoudDb = 0.0f, totalPreDb = 0.0f;
        EqBank::computeHpCalPreampBreakdown(p, fs, autoLoudDb, totalPreDb);
        if (std::abs(autoLoudDb) < 0.05f) autoLoudDb = 0.0f;
        const float userPre = std::isfinite(p.hpCalUserPreampDb) ? p.hpCalUserPreampDb : 0.0f;
        char pBuf[64];
        if (std::abs(userPre) >= 0.05f) {
            std::snprintf(pBuf, sizeof(pBuf), "等响 %+.1f · Preamp %+.1f dB", autoLoudDb, userPre);
        } else {
            std::snprintf(pBuf, sizeof(pBuf), "自动等响 %+.1f dB", autoLoudDb);
        }
        const float pw = ImGui::CalcTextSize(pBuf).x + dp(22.0f);
        DrawStatusPill(dl, ImVec2(p1.x - pw - dp(8.0f), p0.y + dp(6.0f)), pBuf, kColCyan, dpiScale_);
    } else if (!config_.hpCalSelectedKey.empty() || config_.hpCalCustomMode) {
        const char* offMsg = "优化已关闭（预览曲线）";
        const float pw = ImGui::CalcTextSize(offMsg).x + dp(22.0f);
        DrawStatusPill(dl, ImVec2(p1.x - pw - dp(8.0f), p0.y + dp(6.0f)), offMsg, kColTextMuted, dpiScale_);
    } else {
        const char* noneMsg = "未选择耳机 · 保留出厂原声";
        const float pw = ImGui::CalcTextSize(noneMsg).x + dp(22.0f);
        DrawStatusPill(dl, ImVec2(p1.x - pw - dp(8.0f), p0.y + dp(6.0f)), noneMsg, kColTextMuted, dpiScale_);
    }
    ImGui::PopFont();
}

// =============================================================================

}  // namespace spatial