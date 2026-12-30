#include "app/gui_app.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <span>

#include "app/ui_typography.h"
#include "app/ui_widgets.h"
#include "imgui.h"

namespace spatial {

using namespace ui;

// =============================================================================
// 2.5D INTERACTIVE TRANSLUCENT ACOUSTIC DOME (DUAL-AXIS: WIDTH ARC + DISTANCE RING)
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
    constexpr float kDistMinR = 1.04f;       // Always clear of R=1.00 width arc & anchored to 180° grip!
    constexpr float kDistMaxR = 1.26f;

    const bool missingVirtualSink = uiSnap_.audioInitialized && !uiSnap_.preflight.hasVirtualSink;
    const bool enabled = config_.params.spatialEnabled && !missingVirtualSink;
    const bool isNative = smokeForceGreen_ || (engine_.meters().activeNativeSurround.load(std::memory_order_relaxed) != 0);
    const bool isHt = (config_.params.outputTarget != OutputTarget::Headphones);
    const bool isStereo20 = !isNative && !isHt && (config_.params.engineMode == EngineMode::VirtualStereo20);
    const int curPinnaId = std::clamp(config_.params.pinnaProfileId, 0, static_cast<int>(PinnaProfileId::Count) - 1);
    const auto curPinna = static_cast<PinnaProfileId>(curPinnaId);
    const bool pinna3OA = isPinna3OACapable(curPinna);
    const bool isWetBrirActive = !isHt && (curPinna != PinnaProfileId::ObrDefault) && !pinna3OA && !earUi_.pinnaMetrics.isDryHrir;
    const bool isCustom3OA = !isNative && !isHt &&
                             (curPinna != PinnaProfileId::ObrDefault) &&
                             pinna3OA &&
                             (config_.params.engineMode == EngineMode::WideStage3OA);
    const bool discretePinnaActive = !isHt &&
                                     (curPinna != PinnaProfileId::ObrDefault) &&
                                     !isCustom3OA &&
                                     (!pinna3OA || (config_.params.roomProfile == RoomProfile::Direct && !config_.params.pinnaEarlyRefEnabled));
    const bool isContinuous3OA = !isNative && !isHt &&
                                 (config_.params.engineMode == EngineMode::WideStage3OA) &&
                                 !discretePinnaActive;
    const bool is51 = (isNative && audioCtrl_.telemetry().captureChannels.load(std::memory_order_relaxed) == 6) ||
                      (isHt && config_.params.outputTarget == OutputTarget::HomeTheater51);

    const SceneSlot curSlot = activeSceneSlot();
    const bool allowSceneDrag = (curSlot != SceneSlot::Workshop);
    const bool canDragWidth = enabled && !isNative && !isStereo20 && allowSceneDrag;
    const bool showDistRing = enabled && !isHt && !isWetBrirActive;
    const bool canDragDist = showDistRing;

    const VirtualRoom curVr = config_.params.virtualRoom;
    const float distMinM = virtualRoomMinDistanceM(curVr);
    const float distMaxM = virtualRoomMaxDistanceM(curVr);
    const float distDefM = virtualRoomDefaultDistanceM(curVr);
    const float distValM = clampListeningDistanceM(curVr, config_.params.listeningDistanceM);
    const float distFrac = std::clamp((distValM - distMinM) / std::max(distMaxM - distMinM, 0.1f), 0.0f, 1.0f);

    // Non-square dome canvas sizing: guaranteed zero clipping for dome apex, max distance ring, 180 deg grip & labels
    const float topPad = dp(28.0f);
    const float botPad = dp(24.0f);
    const float sidePad = dp(32.0f);
    const float R = std::max(dp(64.0f),
        std::min((width - 2.0f * sidePad) / (2.0f * kDistMaxR),
                 (height - topPad - botPad) / (1.00f + kDistMaxR * kTiltSin)));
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
    const float rDist = kDistMinR + (kDistMaxR - kDistMinR) * distFrac;

    const ImVec2 hWidthL = projFloor( displayDeg * kDeg2Rad, 1.00f);
    const ImVec2 hWidthR = projFloor(-displayDeg * kDeg2Rad, 1.00f);
    const ImVec2 hDistBot = projFloor(kPi, rDist);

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
        // Priority 2: Dedicated 180° bottom radial Distance grip ↕
        if (showDistRing && dist2D(mp, hDistBot) <= dp(19.0f)) {
            return canDragDist ? DomeDragAxis::Distance : DomeDragAxis::DistanceDimmed;
        }
        // Priority 3: Voronoi nearest-ring arbitration between Width arc (1.00) and Distance ring (rDist)
        const float dW = std::abs(rPlane - 1.00f);
        const float dD = std::abs(rPlane - rDist);
        const bool nearWidthArc = canDragWidth && dW < 0.10f && absDeg <= displayDeg + 8.0f && absDeg >= 20.0f;
        const bool nearDistRing = showDistRing && dD < 0.10f && (rDist > 1.05f || absDeg > displayDeg + 12.0f || !canDragWidth);
        if (nearWidthArc && nearDistRing) {
            return (dW <= dD) ? DomeDragAxis::Width
                              : (canDragDist ? DomeDragAxis::Distance : DomeDragAxis::DistanceDimmed);
        }
        if (nearWidthArc) return DomeDragAxis::Width;
        if (nearDistRing) return canDragDist ? DomeDragAxis::Distance : DomeDragAxis::DistanceDimmed;
        return DomeDragAxis::None;
    };

    // Explicit speaker layouts with exact radarEma sector & Windows 7.1 audition channel binding!
    // Static constexpr tables + std::span -> ZERO per-frame heap allocations!
    struct SpkSpec { float deg; int secIdx; int winCh; const char* chName; };
    static constexpr SpkSpec kSpk20[2] = {
        { 30.0f, 3, 0, "左前 (FL)" }, { -30.0f, 29, 1, "右前 (FR)" }
    };
    static constexpr SpkSpec kSpk51[5] = {
        { 0.0f, 0, 2, "正中 (C)" }, { 30.0f, 3, 0, "左前 (FL)" }, { -30.0f, 29, 1, "右前 (FR)" },
        { 110.0f, 8, 4, "左后环绕 (RL)" }, { -110.0f, 24, 5, "右后环绕 (RR)" }
    };
    static constexpr SpkSpec kSpk71[7] = {
        { 0.0f, 0, 2, "正中 (C)" }, { 30.0f, 3, 0, "左前 (FL)" }, { -30.0f, 29, 1, "右前 (FR)" },
        { 90.0f, 8, 6, "左侧环绕 (SL)" }, { -90.0f, 24, 7, "右侧环绕 (SR)" },
        { 135.0f, 12, 4, "左后置 (RL)" }, { -135.0f, 20, 5, "右后置 (RR)" }
    };
    std::span<const SpkSpec> speakers;
    const ImU32 spkAccent = isNative ? kColGreen : kColCyan;
    if (enabled && (!isContinuous3OA || discretePinnaActive)) {
        if (isStereo20) {
            speakers = kSpk20;
        } else if (is51) {
            speakers = kSpk51;
        } else {
            speakers = kSpk71;
        }
    }

    // APL Virtuoso Click-to-Audition speaker hit-testing (takes priority over dome ring drags!)
    int hoveredSpeakerIdx = -1;
    auto speakerScreenCenter = [&](float azDeg) -> ImVec2 {
        const float az = azDeg * kDeg2Rad;
        const float rSpk = 1.115f;
        return proj3D(-std::sin(az) * rSpk, std::cos(az) * rSpk, 0.05f);
    };
    const ImVec2 mousePos = ImGui::GetIO().MousePos;
    if (hovered && !speakers.empty() && domeDragAxis_ == DomeDragAxis::None) {
        float bestSpkDist = dp(18.0f);
        for (int si = 0; si < static_cast<int>(speakers.size()); ++si) {
            const float d = dist2D(mousePos, speakerScreenCenter(speakers[static_cast<size_t>(si)].deg));
            if (d < bestSpkDist) {
                bestSpkDist = d;
                hoveredSpeakerIdx = si;
            }
        }
    }
    if (hoveredSpeakerIdx >= 0 && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
        const int ch = speakers[static_cast<size_t>(hoveredSpeakerIdx)].winCh;
        engine_.radarAuditionMut().triggerSpeaker(ch);
        earUi_.lastRadarAuditionCh = ch;
        earUi_.radarAuditionGlowSec = 0.55f;
        domeDragAxis_ = DomeDragAxis::None;
    }

    bool changed = false;
    DomeDragAxis hoverAxis = (hovered && hoveredSpeakerIdx < 0) ? hitTestAxis(mousePos) : DomeDragAxis::None;
    const DomeDragAxis prevDragAxis = domeDragAxis_;

    if (hoveredSpeakerIdx < 0 && hovered && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
        const SceneProfile defProf = ConfigStore::defaultSceneProfile(uiIsGreenMode_, curSlot);
        const float defWidthDeg = (curSlot == SceneSlot::Game && config_.params.roomProfile == RoomProfile::Ambient)
            ? 125.0f : defProf.stretchMaxDeg;
        if (hoverAxis == DomeDragAxis::Width && canDragWidth) {
            config_.params.stretchMaxDeg = defWidthDeg;
            changed = true;
            domeDragAxis_ = DomeDragAxis::None;
        } else if (hoverAxis == DomeDragAxis::Distance && canDragDist) {
            // Double-click resets to CURRENT virtual room's physical reference distance (1.5 / 4.5 / 6.0 m)!
            config_.params.listeningDistanceM = distDefM;
            changed = true;
            domeDragAxis_ = DomeDragAxis::None;
        }
    } else if (activated && hoveredSpeakerIdx < 0) {
        const DomeDragAxis hit = hitTestAxis(mousePos);
        domeDragAxis_ = (hit == DomeDragAxis::DistanceDimmed) ? DomeDragAxis::None : hit;
    }

    if (!active ||
        (domeDragAxis_ == DomeDragAxis::Width && !canDragWidth) ||
        (domeDragAxis_ == DomeDragAxis::Distance && !canDragDist)) {
        domeDragAxis_ = DomeDragAxis::None;
        if (prevDragAxis == DomeDragAxis::Distance && canDragDist) {
            // Flush final throttled custom dry-pinna slot on drag release
            syncPinnaRoomIfNeeded(config_.params.roomProfile, nullptr, nullptr, /*isDragging=*/false);
        }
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
        } else if (domeDragAxis_ == DomeDragAxis::Distance && canDragDist) {
            const float normDist = std::clamp((rPlane - kDistMinR) / (kDistMaxR - kDistMinR), 0.0f, 1.0f);
            float rawM = distMinM + normDist * (distMaxM - distMinM);
            // Proportional magnetic snap onto physical reference distance r0 (1.5 / 4.5 / 6.0 m) + 0.1 m quantization!
            const float snapTolM = std::max(0.06f, 0.045f * (distMaxM - distMinM));
            if (std::abs(rawM - distDefM) < snapTolM) {
                rawM = distDefM;
            }
            const float nextM = std::clamp(std::round(rawM * 10.0f) / 10.0f, distMinM, distMaxM);
            if (std::abs(nextM - config_.params.listeningDistanceM) > 0.005f) {
                config_.params.listeningDistanceM = nextM;
                changed = true;
            }
        }
    }

    const DomeDragAxis focusAxis = (domeDragAxis_ != DomeDragAxis::None) ? domeDragAxis_ : hoverAxis;
    const bool hiWidth = (focusAxis == DomeDragAxis::Width) || hoverReadoutWidth_;
    const bool hiDist = (focusAxis == DomeDragAxis::Distance) || (canDragDist && hoverReadoutDist_);

    // Independent per-axis hover dwell timer (includes DistanceDimmed so 0-FPS idle sleep wakes for Direct tooltip!)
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
        if (hoveredSpeakerIdx >= 0 || focusAxis == DomeDragAxis::Width) {
            ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        } else if (focusAxis == DomeDragAxis::Distance) {
            ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeNS);
        }
    }

    // Helper: feathered listening-distance annulus & dashed outer ring (drawn BELOW 3D speakers so no overlap!)
    auto drawDistanceRing = [&](bool backHalf) {
        if (!showDistRing) return;
        const ImVec2 uv = ImGui::GetFontTexUvWhitePixel();
        constexpr int kSteps = 44;
        const float aStart = backHalf ? -kPi * 0.5f : kPi * 0.5f;
        const float aEnd   = backHalf ?  kPi * 0.5f : kPi * 1.5f;

        if (canDragDist && rDist > 1.005f) {
            const float boost = hiDist ? 1.45f : 1.0f;
            const ImU32 innerA = static_cast<ImU32>(std::clamp((16.0f + 42.0f * distFrac) * boost, 0.0f, 115.0f));
            const ImU32 outerA = static_cast<ImU32>(std::clamp((4.0f + 14.0f * distFrac) * boost, 0.0f, 44.0f));
            const ImU32 colIn  = isNative ? IM_COL32(52, 211, 153, innerA) : IM_COL32(56, 198, 246, innerA);
            const ImU32 colOut = IM_COL32(124, 108, 246, outerA);

            dl->PrimReserve(kSteps * 6, (kSteps + 1) * 2);
            const ImDrawIdx base = static_cast<ImDrawIdx>(dl->_VtxCurrentIdx);
            for (int i = 0; i <= kSteps; ++i) {
                const float az = aStart + (aEnd - aStart) * (static_cast<float>(i) / kSteps);
                dl->PrimWriteVtx(projFloor(az, 1.00f), uv, colIn);
                dl->PrimWriteVtx(projFloor(az, rDist), uv, colOut);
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

        // Delicate dashed luminous outer boundary ring (subtly dimmed when Direct room is active)
        constexpr int kDashes = 44;
        const ImU32 dashCol = !canDragDist
            ? IM_COL32(118, 132, 156, (focusAxis == DomeDragAxis::DistanceDimmed) ? 105 : 52)
            : (hiDist ? IM_COL32(120, 236, 255, 225) : IM_COL32(94, 210, 246, 128));
        const float dashTh = hiDist ? dp(1.8f) : dp(1.2f);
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
                dpts[j] = projFloor(a0 + (a1 - a0) * (j / 3.0f), rDist);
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
    // LAYER 1 (FAR): BOTH halves of outer listening-distance ring drawn BELOW 3D speakers!
    // (Prevents dashed ring from drawing across 3D monitor cabinets at rSpk = 1.115f!)
    // =========================================================================
    drawDistanceRing(true);
    drawDistanceRing(false);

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

    // =========================================================================
    // LAYER 4: Back-half oriented APL speakers (y_w > 0: C, FL, FR)
    // =========================================================================
    auto speakerEffectiveEnergy = [&](int si) -> float {
        const auto& sp = speakers[static_cast<size_t>(si)];
        float e = telDisp_.radarEma[sp.secIdx];
        if (earUi_.lastRadarAuditionCh == sp.winCh && earUi_.radarAuditionGlowSec > 0.0f) {
            e = std::max(e, std::clamp(earUi_.radarAuditionGlowSec / 0.55f, 0.35f, 1.0f));
        }
        if (hoveredSpeakerIdx == si) e = std::max(e, 0.65f);
        return e;
    };
    for (int si = 0; si < static_cast<int>(speakers.size()); ++si) {
        const auto& sp = speakers[static_cast<size_t>(si)];
        if (std::cos(sp.deg * kDeg2Rad) > 0.05f) {
            drawSpeaker3D(sp.deg, speakerEffectiveEnergy(si),
                          (hoveredSpeakerIdx == si || (earUi_.lastRadarAuditionCh == sp.winCh && earUi_.radarAuditionGlowSec > 0.0f))
                              ? kColCyanBright : spkAccent);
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
    for (int si = 0; si < static_cast<int>(speakers.size()); ++si) {
        const auto& sp = speakers[static_cast<size_t>(si)];
        if (std::cos(sp.deg * kDeg2Rad) <= 0.05f) {
            drawSpeaker3D(sp.deg, speakerEffectiveEnergy(si),
                          (hoveredSpeakerIdx == si || (earUi_.lastRadarAuditionCh == sp.winCh && earUi_.radarAuditionGlowSec > 0.0f))
                              ? kColCyanBright : spkAccent);
        }
    }

    // =========================================================================
    // LAYER 8: (Distance ring already drawn below speakers in LAYER 1 to avoid cabinet occlusion)
    // =========================================================================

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
            ImGui::PushFont(fonts_.mono ? fonts_.mono : fonts_.regular, typo::kAxisTick);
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

        // Dedicated bottom 180° radial grip ↕ for outer Listening Distance ring (clear of ±135° rear speakers!)
        if (showDistRing) {
            const float pillW = dp(hiDist ? 26.0f : 22.0f);
            const float pillH = dp(hiDist ? 14.0f : 12.0f);
            const ImVec2 gp0(hDistBot.x - pillW * 0.5f, hDistBot.y - pillH * 0.5f);
            const ImVec2 gp1(hDistBot.x + pillW * 0.5f, hDistBot.y + pillH * 0.5f);
            if (hiDist) {
                dl->AddRectFilled(ImVec2(gp0.x - dp(3), gp0.y - dp(3)), ImVec2(gp1.x + dp(3), gp1.y + dp(3)),
                                  IM_COL32(124, 152, 255, 52), pillH);
            }
            dl->AddRectFilled(gp0, gp1, canDragDist ? IM_COL32(16, 23, 38, 245) : IM_COL32(16, 20, 30, 175), pillH * 0.5f);
            dl->AddRect(gp0, gp1,
                        !canDragDist ? IM_COL32(110, 124, 148, 110)
                                     : (hiDist ? kColCyanBright : IM_COL32(118, 200, 245, 195)),
                        pillH * 0.5f, 0, dp(1.4f));
            const ImU32 chevCol = !canDragDist ? IM_COL32(126, 140, 166, 125)
                                               : (hiDist ? kColCyanBright : IM_COL32(168, 216, 245, 220));
            const float cw = dp(3.6f), ch = dp(2.4f);
            dl->AddLine(ImVec2(hDistBot.x - cw, hDistBot.y - dp(1.2f)), ImVec2(hDistBot.x, hDistBot.y - dp(1.2f) - ch), chevCol, dp(1.3f));
            dl->AddLine(ImVec2(hDistBot.x + cw, hDistBot.y - dp(1.2f)), ImVec2(hDistBot.x, hDistBot.y - dp(1.2f) - ch), chevCol, dp(1.3f));
            dl->AddLine(ImVec2(hDistBot.x - cw, hDistBot.y + dp(1.2f)), ImVec2(hDistBot.x, hDistBot.y + dp(1.2f) + ch), chevCol, dp(1.3f));
            dl->AddLine(ImVec2(hDistBot.x + cw, hDistBot.y + dp(1.2f)), ImVec2(hDistBot.x, hDistBot.y + dp(1.2f) + ch), chevCol, dp(1.3f));
        }
    }

    // =========================================================================
    // LAYER 10: Compass Labels (Guaranteed outside dome apex & max distance ring!)
    // =========================================================================
    ImGui::PushFont(fonts_.mono ? fonts_.mono : fonts_.regular, typo::kAction);
    const ImVec2 sz0 = ImGui::CalcTextSize("0°");
    const ImVec2 szL = ImGui::CalcTextSize("L");
    const ImVec2 szR = ImGui::CalcTextSize("R");
    const float topRimY = c.y - std::max(1.00f, kDistMaxR * kTiltSin) * R;
    dl->AddText(ImVec2(c.x - sz0.x * 0.5f, topRimY - sz0.y - dp(5.0f)), kColTextSecondary, "0°");
    dl->AddText(ImVec2(c.x - kDistMaxR * R - szL.x - dp(8.0f), c.y - szL.y * 0.5f), kColTextSecondary, "L");
    dl->AddText(ImVec2(c.x + kDistMaxR * R + dp(8.0f), c.y - szR.y * 0.5f), kColTextSecondary, "R");
    ImGui::PopFont();

    // Tooltips: speaker audition click hint > active drag live readout > instant hover on Width (◎) & Distance (↕) handles
    const bool overWidthHandle = hovered && hoveredSpeakerIdx < 0 && canDragWidth &&
        (dist2D(mousePos, hWidthL) <= dp(17.0f) || dist2D(mousePos, hWidthR) <= dp(17.0f));
    const bool overDistHandle = hovered && hoveredSpeakerIdx < 0 && showDistRing &&
        (dist2D(mousePos, hDistBot) <= dp(19.0f));
    if (hoveredSpeakerIdx >= 0 && hoveredSpeakerIdx < static_cast<int>(speakers.size())) {
        DolbyTooltipFmt(dpiScale_, "点击试听 %s 方位（0.5 秒定向粉噪）",
                        speakers[static_cast<size_t>(hoveredSpeakerIdx)].chName);
    } else if (domeDragAxis_ == DomeDragAxis::Width && canDragWidth) {
        DolbyTooltipFmt(dpiScale_, "声场宽度  %.0f°", config_.params.stretchMaxDeg);
    } else if (domeDragAxis_ == DomeDragAxis::Distance && canDragDist) {
        DolbyTooltipFmt(dpiScale_, "听音距离  %.1f m", config_.params.listeningDistanceM);
    } else if (domeDragAxis_ == DomeDragAxis::None) {
        if (overWidthHandle) {
            DolbyTooltip("声场宽度（拖动调节，双击恢复默认）", dpiScale_);
        } else if (overDistHandle && canDragDist) {
            DolbyTooltipFmt(dpiScale_, "听音距离  %.1f m（%.1f ~ %.1f m，双击恢复 %.1f m）",
                            distValM, distMinM, distMaxM, distDefM);
        }
    }

    return changed;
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
    const bool hpBound = isHeadphoneBound();
    const bool isHt = (p.outputTarget != OutputTarget::Headphones) && p.hpCalBypassInHomeTheater;
    const bool pausedBySpatial = p.hpCalEqEnabled && p.hpCalBypassInHomeTheater && p.hpCalOnlyWhenSpatialOn && !p.spatialEnabled;
    const bool bypassedByMaster = p.eqMasterBypass;
    const bool hasActiveEffect = (p.hpCalPeqCount > 0) || (std::abs(p.hpCalUserPreampDb) > 0.01f);
    const bool activelyRunning = !bypassedByMaster && p.hpCalEqEnabled && hasActiveEffect && !isHt && !pausedBySpatial;
    const bool showDimmedRemembered = bypassedByMaster && hpBound && p.hpCalEqEnabled && (p.hpCalPeqCount > 0) && !isHt && !pausedBySpatial;

    // Subtle visual protection zones (strictly shown ONLY while headphone calibration is actively running!)
    const bool subBassApplicable = activelyRunning && hpBound && !config_.hpCalCustomMode &&
                                   (config_.hpCalTargetMode == 0) &&
                                   (hpUi_.activeFormFactor == HeadphoneFormFactor::OverEar ||
                                    hpUi_.activeFormFactor == HeadphoneFormFactor::OnEar) &&
                                   hpUi_.activeHasSameRigHd650;
    if (activelyRunning && hpBound && !config_.hpCalCustomMode && config_.hpCalProtectSpatialHf) {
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
    ImGui::PushFont(fonts_.mono ? fonts_.mono : fonts_.regular, typo::kAxisTick);
    dl->AddText(ImVec2(p0.x + dp(8), p0.y + dp(3)), IM_COL32(150, 166, 192, 190), "+12 dB");
    dl->AddText(ImVec2(p0.x + dp(8), p1.y - dp(21)), IM_COL32(150, 166, 192, 190), "-12 dB");
    const std::pair<float, const char*> fTicks[3] = { {100.0f, "100 Hz"}, {1000.0f, "1 kHz"}, {10000.0f, "10 kHz"} };
    for (const auto& ft : fTicks) {
        const float x = freqToX(ft.first);
        dl->AddText(ImVec2(x + dp(4), p1.y - dp(21)), IM_COL32(150, 166, 192, 185), ft.second);
    }
    ImGui::PopFont();

    // Cached high-resolution N=180 Cytomic TPT SVF curve (0 transcendentals/frame when idle!)
    // Shows live curve when active; dimmed remembered curve when Master OFF; 0 dB when unselected/paused!
    constexpr int N = EqPlotCaches::kHpPlotPts;
    const float str = std::clamp(p.hpCalEqStrength, 0.0f, 1.0f);
    const double fs = static_cast<double>(std::max(engine_.sampleRate(), 44100));
    const bool drawCurve = (activelyRunning || showDimmedRemembered) && (p.hpCalPeqCount > 0);
    if (drawCurve) {
        const eq_ui::EqBankCurveKey plotKey = eq_ui::EqBankCurveKey::make(p.hpCalPeq, p.hpCalPeqCount, str, fs);
        if (!eqCaches_.hpPlotValid || !(eqCaches_.hpPlotKey == plotKey)) {
            AutoEqCalibrator::evalBankMagDbOnLogGrid(p.hpCalPeq, p.hpCalPeqCount, str,
                                                     N, fs, eqCaches_.hpPlotDb.data());
            eqCaches_.hpPlotKey = plotKey;
            eqCaches_.hpPlotValid = true;
        }
    }

    ImVec2 pts[N];
    constexpr float kInvN = 1.0f / static_cast<float>(N - 1);
    for (int i = 0; i < N; ++i) {
        const float t = static_cast<float>(i) * kInvN;
        const float db = drawCurve ? static_cast<float>(eqCaches_.hpPlotDb[static_cast<size_t>(i)]) : 0.0f;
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
    } else if (showDimmedRemembered) {
        dl->AddPolyline(pts, N, IM_COL32(126, 148, 174, 155), dp(1.8f), 0);
    } else if (!bypassedByMaster && p.hpCalEqEnabled && (isHt || pausedBySpatial)) {
        dl->AddLine(ImVec2(p0.x, midY), ImVec2(p1.x, midY), IM_COL32(251, 191, 36, 150), dp(1.9f));
    } else {
        dl->AddLine(ImVec2(p0.x, midY), ImVec2(p1.x, midY), IM_COL32(120, 134, 158, 120), dp(1.8f));
    }

    // Zero-layout-shift translucent overlay pill ONLY for genuine error/warning/network toasts
    if (hpUi_.toastTimerSec > 0.0f && !hpUi_.toastText.empty()) {
        ImGui::PushFont(fonts_.regular, typo::kCaptionTight);
        const float fadeT = std::clamp(hpUi_.toastTimerSec / 0.45f, 0.0f, 1.0f);
        const float maxToastW = std::max(dp(120.0f), width * 0.58f);
        const std::string tDisp = TruncateUtf8ToWidth(hpUi_.toastText, maxToastW - dp(20.0f));
        const ImVec2 tts = ImGui::CalcTextSize(tDisp.c_str());
        const float tw = tts.x + dp(18.0f);
        const float th = tts.y + dp(7.0f);
        const ImVec2 tp0(p0.x + dp(64.0f), p0.y + dp(6.0f));
        const ImVec2 tp1(tp0.x + tw, tp0.y + th);
        const ImU32 baseCol = hpUi_.toastCol ? hpUi_.toastCol : kColAmber;
        const uint32_t bgA = static_cast<uint32_t>(std::round(224.0f * fadeT));
        const uint32_t bdA = static_cast<uint32_t>(std::round(155.0f * fadeT));
        const uint32_t txA = static_cast<uint32_t>(std::round(245.0f * fadeT));
        dl->AddRectFilled(tp0, tp1, IM_COL32(10, 16, 28, bgA), dp(6.0f));
        dl->AddRect(tp0, tp1, (baseCol & 0x00FFFFFFu) | (bdA << 24), dp(6.0f), 0, 1.1f);
        dl->AddText(ImVec2(tp0.x + dp(9.0f), tp0.y + dp(3.5f)), (baseCol & 0x00FFFFFFu) | (txA << 24), tDisp.c_str());
        ImGui::PopFont();
    }
}

// =============================================================================

}  // namespace spatial