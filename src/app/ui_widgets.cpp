#include "app/ui_widgets.h"

#include <algorithm>
#include <cmath>
#include <unordered_map>

namespace spatial::ui {

void DrawAuroraBackground(ImDrawList* dl, ImVec2 p0, ImVec2 size) {
    const ImVec2 p1(p0.x + size.x, p0.y + size.y);
    // Diagonal dark twilight indigo-violet -> midnight Dolby cyan -> deep obsidian
    dl->AddRectFilledMultiColor(
        p0, p1,
        IM_COL32(25, 20, 48, 255),  // Top-left: rich twilight violet
        IM_COL32(12, 32, 52, 255),  // Top-right: glacial Dolby cyan
        IM_COL32(10, 14, 22, 255),  // Bottom-right: deep obsidian
        IM_COL32(11, 13, 21, 255)); // Bottom-left: deep obsidian

    // Soft ambient radial aurora glows (translucent concentric discs)
    const ImVec2 c1(p0.x + size.x * 0.14f, p0.y + size.y * 0.06f);
    for (int i = 5; i >= 1; --i) {
        dl->AddCircleFilled(c1, size.x * (0.11f + 0.065f * i), IM_COL32(142, 96, 250, 5), 48);
    }
    const ImVec2 c2(p0.x + size.x * 0.84f, p0.y + size.y * 0.08f);
    for (int i = 5; i >= 1; --i) {
        dl->AddCircleFilled(c2, size.x * (0.10f + 0.060f * i), IM_COL32(34, 211, 238, 5), 48);
    }
}

void DrawVectorIcon(ImDrawList* dl, VectorIcon icon, ImVec2 c, float r, ImU32 col, float s) {
    const float th = std::max(1.2f, 1.5f * s);
    constexpr float kPi = 3.1415926535f;

    switch (icon) {
        case VectorIcon::Logo:
            dl->AddCircle(c, r, kColCyan, 28, 1.8f * s);
            dl->AddCircle(c, r * 0.62f, IM_COL32(96, 165, 250, 220), 24, 1.4f * s);
            dl->AddCircleFilled(c, r * 0.28f, kColGreen, 16);
            break;

        case VectorIcon::Headphones:
            dl->PathClear();
            dl->PathArcTo(ImVec2(c.x, c.y + r * 0.1f), r * 0.78f, kPi, 2.0f * kPi, 16);
            dl->PathStroke(col, 0, th);
            dl->AddRectFilled(ImVec2(c.x - r * 0.92f, c.y + r * 0.05f),
                              ImVec2(c.x - r * 0.56f, c.y + r * 0.78f), col, 2.0f * s);
            dl->AddRectFilled(ImVec2(c.x + r * 0.56f, c.y + r * 0.05f),
                              ImVec2(c.x + r * 0.92f, c.y + r * 0.78f), col, 2.0f * s);
            break;

        case VectorIcon::HomeTheater:
            dl->AddRect(ImVec2(c.x - r * 0.55f, c.y - r * 0.85f),
                        ImVec2(c.x + r * 0.55f, c.y + r * 0.85f), col, 2.0f * s, 0, th);
            dl->AddCircleFilled(ImVec2(c.x, c.y - r * 0.35f), r * 0.18f, col, 12);
            dl->AddCircle(ImVec2(c.x, c.y + r * 0.30f), r * 0.30f, col, 16, th);
            break;

        case VectorIcon::WideStage:
            // Expanding soundstage arc + listener dot
            dl->PathClear();
            dl->PathArcTo(ImVec2(c.x, c.y + r * 0.45f), r * 0.95f, -kPi * 0.86f, -kPi * 0.14f, 16);
            dl->PathStroke(col, 0, th);
            dl->PathClear();
            dl->PathArcTo(ImVec2(c.x, c.y + r * 0.45f), r * 0.56f, -kPi * 0.82f, -kPi * 0.18f, 12);
            dl->PathStroke(col, 0, th * 0.85f);
            dl->AddCircleFilled(ImVec2(c.x, c.y + r * 0.45f), r * 0.22f, col, 12);
            break;

        case VectorIcon::MusicNote:
            dl->AddCircleFilled(ImVec2(c.x - r * 0.38f, c.y + r * 0.48f), r * 0.26f, col, 12);
            dl->AddCircleFilled(ImVec2(c.x + r * 0.42f, c.y + r * 0.34f), r * 0.26f, col, 12);
            dl->AddLine(ImVec2(c.x - r * 0.16f, c.y + r * 0.45f), ImVec2(c.x - r * 0.16f, c.y - r * 0.58f), col, th);
            dl->AddLine(ImVec2(c.x + r * 0.64f, c.y + r * 0.30f), ImVec2(c.x + r * 0.64f, c.y - r * 0.72f), col, th);
            dl->AddLine(ImVec2(c.x - r * 0.16f, c.y - r * 0.58f), ImVec2(c.x + r * 0.64f, c.y - r * 0.72f), col, th * 1.4f);
            break;

        case VectorIcon::Orbit360:
            dl->AddCircle(c, r * 0.82f, col, 20, th);
            dl->AddEllipse(c, ImVec2(r * 0.92f, r * 0.36f), col, 0.0f, 20, th * 0.85f);
            dl->AddCircleFilled(c, r * 0.20f, col, 12);
            break;

        case VectorIcon::FilmClapper:
            dl->AddRect(ImVec2(c.x - r * 0.82f, c.y - r * 0.62f),
                        ImVec2(c.x + r * 0.82f, c.y + r * 0.68f), col, 2.0f * s, 0, th);
            dl->AddLine(ImVec2(c.x - r * 0.80f, c.y - r * 0.18f),
                        ImVec2(c.x + r * 0.80f, c.y - r * 0.18f), col, th);
            dl->AddLine(ImVec2(c.x - r * 0.32f, c.y - r * 0.60f),
                        ImVec2(c.x - r * 0.10f, c.y - r * 0.18f), col, th);
            dl->AddLine(ImVec2(c.x + r * 0.22f, c.y - r * 0.60f),
                        ImVec2(c.x + r * 0.44f, c.y - r * 0.18f), col, th);
            break;

        case VectorIcon::Gamepad:
            dl->AddRect(ImVec2(c.x - r * 0.92f, c.y - r * 0.48f),
                        ImVec2(c.x + r * 0.92f, c.y + r * 0.48f), col, r * 0.36f, 0, th);
            // D-pad on left
            dl->AddLine(ImVec2(c.x - r * 0.54f, c.y), ImVec2(c.x - r * 0.22f, c.y), col, th);
            dl->AddLine(ImVec2(c.x - r * 0.38f, c.y - r * 0.16f), ImVec2(c.x - r * 0.38f, c.y + r * 0.16f), col, th);
            // 2 buttons on right
            dl->AddCircleFilled(ImVec2(c.x + r * 0.32f, c.y + r * 0.10f), r * 0.11f, col, 10);
            dl->AddCircleFilled(ImVec2(c.x + r * 0.54f, c.y - r * 0.10f), r * 0.11f, col, 10);
            break;

        case VectorIcon::Sliders:
            for (int k = -1; k <= 1; ++k) {
                const float x = c.x + k * r * 0.56f;
                dl->AddLine(ImVec2(x, c.y - r * 0.72f), ImVec2(x, c.y + r * 0.72f), col, th * 0.9f);
                const float ky = c.y + (k == 0 ? -r * 0.24f : r * 0.22f);
                dl->AddCircleFilled(ImVec2(x, ky), r * 0.20f, col, 12);
            }
            break;

        case VectorIcon::MoreDots:
            dl->AddCircle(c, r * 0.88f, col, 20, th * 0.9f);
            dl->AddCircleFilled(ImVec2(c.x - r * 0.38f, c.y), r * 0.12f, col, 10);
            dl->AddCircleFilled(c, r * 0.12f, col, 10);
            dl->AddCircleFilled(ImVec2(c.x + r * 0.38f, c.y), r * 0.12f, col, 10);
            break;

        case VectorIcon::Gear:
            dl->AddCircle(c, r * 0.42f, col, 16, th);
            for (int i = 0; i < 6; ++i) {
                const float a = static_cast<float>(i) * (kPi / 3.0f);
                dl->AddLine(ImVec2(c.x + std::cos(a) * r * 0.52f, c.y + std::sin(a) * r * 0.52f),
                            ImVec2(c.x + std::cos(a) * r * 0.86f, c.y + std::sin(a) * r * 0.86f), col, th * 1.1f);
            }
            break;

        case VectorIcon::Check:
            dl->AddLine(ImVec2(c.x - r * 0.65f, c.y + r * 0.05f),
                        ImVec2(c.x - r * 0.15f, c.y + r * 0.55f), col, th * 1.15f);
            dl->AddLine(ImVec2(c.x - r * 0.15f, c.y + r * 0.55f),
                        ImVec2(c.x + r * 0.72f, c.y - r * 0.48f), col, th * 1.15f);
            break;

        case VectorIcon::ChevronRight:
            dl->AddLine(ImVec2(c.x - r * 0.30f, c.y - r * 0.56f),
                        ImVec2(c.x + r * 0.36f, c.y), col, th);
            dl->AddLine(ImVec2(c.x + r * 0.36f, c.y),
                        ImVec2(c.x - r * 0.30f, c.y + r * 0.56f), col, th);
            break;

        case VectorIcon::Shield:
            dl->AddTriangle(ImVec2(c.x - r * 0.68f, c.y - r * 0.45f),
                            ImVec2(c.x + r * 0.68f, c.y - r * 0.45f),
                            ImVec2(c.x, c.y + r * 0.82f), col, th);
            break;

        case VectorIcon::GlobalGlobe:
            dl->AddCircle(c, r * 0.82f, col, 20, th);
            dl->AddEllipse(c, ImVec2(r * 0.38f, r * 0.82f), col, 0.0f, 16, th * 0.8f);
            dl->AddLine(ImVec2(c.x - r * 0.78f, c.y), ImVec2(c.x + r * 0.78f, c.y), col, th * 0.8f);
            break;

        case VectorIcon::CloseX:
            dl->AddLine(ImVec2(c.x - r * 0.55f, c.y - r * 0.55f), ImVec2(c.x + r * 0.55f, c.y + r * 0.55f), col, th);
            dl->AddLine(ImVec2(c.x + r * 0.55f, c.y - r * 0.55f), ImVec2(c.x - r * 0.55f, c.y + r * 0.55f), col, th);
            break;
    }
}

bool DolbyToggle(const char* id, bool* v, const char* txtOn, const char* txtOff, float s) {
    ImGui::PushID(id);
    const float w = std::round(44.0f * s);
    const float h = std::round(23.0f * s);
    const float r = h * 0.5f;
    const char* lbl = (*v) ? txtOn : txtOff;
    const float lblW = (lbl && *lbl) ? (ImGui::CalcTextSize(lbl).x + std::round(9.0f * s)) : 0.0f;

    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    const bool clicked = ImGui::InvisibleButton("##tog", ImVec2(w + lblW, h));
    if (clicked) *v = !(*v);
    const bool hovered = ImGui::IsItemHovered();

    static std::unordered_map<ImGuiID, float> animMap;
    float& t = animMap[ImGui::GetItemID()];
    const float target = *v ? 1.0f : 0.0f;
    t += (target - t) * std::min(1.0f, ImGui::GetIO().DeltaTime * 15.0f);

    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 p1(p0.x + w, p0.y + h);
    if (*v) {
        dl->AddRectFilled(p0, p1, IM_COL32(12, 26, 40, 245), r);
        dl->AddRect(p0, p1, hovered ? kColCyanBright : IM_COL32(38, 216, 246, 215), r, 0, 1.5f * s);
    } else {
        dl->AddRectFilled(p0, p1, hovered ? IM_COL32(255, 255, 255, 20) : IM_COL32(255, 255, 255, 8), r);
        dl->AddRect(p0, p1, hovered ? IM_COL32(175, 190, 215, 210) : IM_COL32(120, 134, 158, 175), r, 0, 1.4f * s);
    }

    const float pad = 3.8f * s;
    const float knobR = std::max(3.0f, r - pad);
    const float cx = (p0.x + r) + t * (w - 2.0f * r);
    const float cy = p0.y + r;
    if (*v) {
        dl->AddCircleFilled(ImVec2(cx, cy), knobR + 2.5f * s, IM_COL32(38, 216, 246, 45), 20);
    }
    dl->AddCircleFilled(ImVec2(cx, cy), knobR, *v ? kColCyan : IM_COL32(168, 180, 202, 235), 24);

    if (lbl && *lbl) {
        const ImVec2 ts = ImGui::CalcTextSize(lbl);
        dl->AddText(ImVec2(p1.x + std::round(9.0f * s), p0.y + (h - ts.y) * 0.5f),
                    *v ? kColTextPrimary : kColTextSecondary, lbl);
    }
    ImGui::PopID();
    return clicked;
}

bool DolbyVSlider(const char* id, ImVec2 size, float* v, float vMin, float vMax, float defaultVal, float s) {
    ImGui::PushID(id);
    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    ImGui::InvisibleButton("##vsl", size);
    const bool active = ImGui::IsItemActive();
    const bool hovered = ImGui::IsItemHovered();
    bool changed = false;

    const float padY = std::round(12.0f * s);
    const float trackTop = p0.y + padY;
    const float trackBot = p0.y + size.y - padY;
    const float trackH = std::max(1.0f, trackBot - trackTop);

    if (hovered && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
        *v = defaultVal;
        changed = true;
    } else if ((active && ImGui::IsMouseDragging(ImGuiMouseButton_Left, 0.0f)) ||
               (hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left))) {
        const float my = ImGui::GetIO().MousePos.y;
        const float norm = std::clamp(1.0f - (my - trackTop) / trackH, 0.0f, 1.0f);
        const float next = std::round((vMin + norm * (vMax - vMin)) * 2.0f) * 0.5f;
        if (next != *v) { *v = next; changed = true; }
    }

    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float cx = std::round(p0.x + size.x * 0.5f);
    const float norm = std::clamp((*v - vMin) / (vMax - vMin), 0.0f, 1.0f);
    const float zeroNorm = std::clamp((0.0f - vMin) / (vMax - vMin), 0.0f, 1.0f);
    const float knobY = trackBot - norm * trackH;
    const float zeroY = trackBot - zeroNorm * trackH;

    // Ultra-thin 2.5 dp vertical rail (exact Dolby Access proportion!)
    const float railHalf = std::max(1.0f, 1.25f * s);
    dl->AddRectFilled(ImVec2(cx - railHalf, trackTop), ImVec2(cx + railHalf, trackBot),
                      IM_COL32(72, 92, 122, 185), railHalf);

    if (std::abs(knobY - zeroY) > 1.0f) {
        dl->AddRectFilled(ImVec2(cx - railHalf, std::min(knobY, zeroY)),
                          ImVec2(cx + railHalf, std::max(knobY, zeroY)),
                          IM_COL32(38, 216, 246, 235), railHalf);
    }

    // Hollow outer ring + solid inner dot (◎)
    const float outerR = (active ? 10.0f : (hovered ? 9.5f : 8.5f)) * s;
    const float coreR  = 3.4f * s;
    if (active || hovered) {
        dl->AddCircleFilled(ImVec2(cx, knobY), outerR + 4.5f * s, IM_COL32(38, 216, 246, 36), 28);
    }
    dl->AddCircleFilled(ImVec2(cx, knobY), outerR, IM_COL32(15, 21, 34, 242), 28);
    dl->AddCircle(ImVec2(cx, knobY), outerR,
                  (active || hovered) ? kColCyanBright : IM_COL32(118, 168, 206, 235),
                  28, 1.75f * s);
    dl->AddCircleFilled(ImVec2(cx, knobY), coreR,
                        (active || hovered || std::abs(*v) > 0.05f) ? kColCyan : IM_COL32(152, 188, 216, 235), 20);

    ImGui::PopID();
    return changed;
}

bool DolbyHSlider(const char* id, float width, float* v, float vMin, float vMax, float defaultVal, float s) {
    ImGui::PushID(id);
    const float h = std::round(24.0f * s);
    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    ImGui::InvisibleButton("##hsl", ImVec2(width, h));
    const bool active = ImGui::IsItemActive();
    const bool hovered = ImGui::IsItemHovered();
    bool changed = false;

    const float padX = std::round(10.0f * s);
    const float leftX = p0.x + padX;
    const float rightX = p0.x + width - padX;
    const float trackW = std::max(1.0f, rightX - leftX);

    if (hovered && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
        *v = defaultVal;
        changed = true;
    } else if ((active && ImGui::IsMouseDragging(ImGuiMouseButton_Left, 0.0f)) ||
               (hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left))) {
        const float mx = ImGui::GetIO().MousePos.x;
        const float norm = std::clamp((mx - leftX) / trackW, 0.0f, 1.0f);
        const float next = vMin + norm * (vMax - vMin);
        if (std::abs(next - *v) > 1e-5f) { *v = next; changed = true; }
    }

    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float cy = std::round(p0.y + h * 0.5f);
    const float norm = std::clamp((*v - vMin) / (vMax - vMin), 0.0f, 1.0f);
    const float knobX = leftX + norm * trackW;
    const float railH = std::max(1.2f, 1.6f * s);

    dl->AddRectFilled(ImVec2(leftX, cy - railH), ImVec2(rightX, cy + railH),
                      IM_COL32(66, 82, 110, 175), railH);
    if (knobX > leftX + 1.0f) {
        dl->AddRectFilled(ImVec2(leftX, cy - railH), ImVec2(knobX, cy + railH),
                          IM_COL32(38, 216, 246, 235), railH);
    }

    const float outerR = (active ? 9.5f : (hovered ? 9.0f : 8.0f)) * s;
    const float coreR = 3.2f * s;
    if (active || hovered) {
        dl->AddCircleFilled(ImVec2(knobX, cy), outerR + 4.0f * s, IM_COL32(38, 216, 246, 36), 24);
    }
    dl->AddCircleFilled(ImVec2(knobX, cy), outerR, IM_COL32(15, 21, 34, 245), 24);
    dl->AddCircle(ImVec2(knobX, cy), outerR,
                  (active || hovered) ? kColCyanBright : IM_COL32(118, 168, 206, 235),
                  24, 1.7f * s);
    dl->AddCircleFilled(ImVec2(knobX, cy), coreR, kColCyan, 16);

    ImGui::PopID();
    return changed;
}

bool DolbySegmented(const char* id, const char* const* labels, int count, int* selected,
                    float totalWidth, float height, float s) {
    ImGui::PushID(id);
    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    const float r = std::round(7.0f * s);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(p0, ImVec2(p0.x + totalWidth, p0.y + height), IM_COL32(14, 19, 30, 195), r);
    dl->AddRect(p0, ImVec2(p0.x + totalWidth, p0.y + height), kColHairlineMid, r, 0, 1.0f);

    bool changed = false;
    const float segW = totalWidth / static_cast<float>(std::max(1, count));
    const float pad = std::round(3.0f * s);
    for (int i = 0; i < count; ++i) {
        ImGui::SetCursorScreenPos(ImVec2(p0.x + i * segW, p0.y));
        ImGui::PushID(i);
        if (ImGui::InvisibleButton("##seg", ImVec2(segW, height))) {
            if (*selected != i) { *selected = i; changed = true; }
        }
        const bool hov = ImGui::IsItemHovered();
        const bool sel = (*selected == i);
        const ImVec2 a(p0.x + i * segW + pad, p0.y + pad);
        const ImVec2 b(p0.x + (i + 1) * segW - pad, p0.y + height - pad);
        if (sel) {
            dl->AddRectFilled(a, b, IM_COL32(38, 216, 246, 48), r - 1.5f);
            dl->AddRect(a, b, IM_COL32(38, 216, 246, 175), r - 1.5f, 0, 1.2f);
        } else if (hov) {
            dl->AddRectFilled(a, b, IM_COL32(255, 255, 255, 14), r - 1.5f);
        }
        const ImVec2 ts = ImGui::CalcTextSize(labels[i]);
        dl->AddText(ImVec2(a.x + (b.x - a.x - ts.x) * 0.5f, a.y + (b.y - a.y - ts.y) * 0.5f),
                    sel ? kColTextPrimary : kColTextSecondary, labels[i]);
        ImGui::PopID();
    }
    ImGui::SetCursorScreenPos(ImVec2(p0.x, p0.y + height));
    ImGui::Dummy(ImVec2(0, 0));
    ImGui::PopID();
    return changed;
}

bool DolbyOutlineButton(const char* label, ImVec2 size, float s, bool highlighted) {
    const ImVec2 ts = ImGui::CalcTextSize(label, nullptr, true);
    const float w = (size.x > 0.0f) ? size.x : (ts.x + std::round(24.0f * s));
    const float h = (size.y > 0.0f) ? size.y : std::round(30.0f * s);
    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    const bool clicked = ImGui::InvisibleButton(label, ImVec2(w, h));
    const bool hov = ImGui::IsItemHovered();
    const bool act = ImGui::IsItemActive();

    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 p1(p0.x + w, p0.y + h);
    const float r = std::round(6.0f * s);
    const ImU32 bg = act ? IM_COL32(38, 216, 246, 55)
                         : (highlighted ? IM_COL32(38, 216, 246, hov ? 48 : 30)
                                        : (hov ? IM_COL32(255, 255, 255, 20) : IM_COL32(255, 255, 255, 8)));
    const ImU32 bd = highlighted ? IM_COL32(38, 216, 246, 190)
                                 : (hov ? IM_COL32(200, 214, 236, 150) : IM_COL32(130, 146, 174, 110));
    dl->AddRectFilled(p0, p1, bg, r);
    dl->AddRect(p0, p1, bd, r, 0, 1.15f);

    // Strip optional ##id suffix for rendered display text
    const char* hashPos = strstr(label, "##");
    const ImVec2 dispTs = hashPos ? ImGui::CalcTextSize(label, hashPos) : ts;
    dl->AddText(ImVec2(p0.x + (w - dispTs.x) * 0.5f, p0.y + (h - dispTs.y) * 0.5f),
                highlighted ? kColCyanBright : kColTextPrimary,
                label, hashPos ? hashPos : nullptr);
    return clicked;
}

bool DolbySidebarItem(const char* id, VectorIcon icon, const char* label, bool selected,
                      float width, float height, float s) {
    ImGui::PushID(id);
    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    const bool clicked = ImGui::InvisibleButton("##sb", ImVec2(width, height));
    const bool hov = ImGui::IsItemHovered();

    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 p1(p0.x + width, p0.y + height);
    if (selected) {
        dl->AddRectFilled(p0, p1, kColCyanSoft, std::round(4.0f * s));
        dl->AddRectFilled(p0, ImVec2(p0.x + std::round(3.5f * s), p1.y), kColCyan, 1.5f);
    } else if (hov) {
        dl->AddRectFilled(p0, p1, IM_COL32(255, 255, 255, 14), std::round(4.0f * s));
    }

    const float cy = p0.y + height * 0.5f;
    // Left checkmark when active (matches Dolby Access sidebar!)
    if (selected) {
        DrawVectorIcon(dl, VectorIcon::Check, ImVec2(p0.x + std::round(16.0f * s), cy), 5.0f * s, kColCyan, s);
    }
    const ImU32 iconCol = selected ? kColCyanBright : (hov ? kColTextPrimary : kColTextSecondary);
    DrawVectorIcon(dl, icon, ImVec2(p0.x + std::round(36.0f * s), cy), 7.2f * s, iconCol, s);

    const ImVec2 ts = ImGui::CalcTextSize(label);
    dl->AddText(ImVec2(p0.x + std::round(54.0f * s), cy - ts.y * 0.5f),
                selected ? kColTextPrimary : (hov ? kColTextPrimary : kColTextSecondary), label);

    ImGui::PopID();
    return clicked;
}

bool DolbyNavTab(const char* label, bool active, float height, float s) {
    const ImVec2 ts = ImGui::CalcTextSize(label);
    const float w = ts.x + std::round(18.0f * s);
    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    const bool clicked = ImGui::InvisibleButton(label, ImVec2(w, height));
    const bool hov = ImGui::IsItemHovered();

    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddText(ImVec2(p0.x + (w - ts.x) * 0.5f, p0.y + (height - ts.y) * 0.5f - std::round(1.0f * s)),
                active ? kColTextPrimary : (hov ? kColTextPrimary : kColTextSecondary), label);
    if (active) {
        const float lineY = p0.y + height - std::round(3.0f * s);
        dl->AddRectFilled(ImVec2(p0.x + std::round(6.0f * s), lineY - std::round(1.5f * s)),
                          ImVec2(p0.x + w - std::round(6.0f * s), lineY + std::round(1.5f * s)),
                          kColCyan, 1.5f);
    }
    return clicked;
}

void DrawStatusPill(ImDrawList* dl, ImVec2 pos, const char* text, ImU32 accentCol, float s, float* outWidth) {
    const ImVec2 ts = ImGui::CalcTextSize(text);
    const float padX = std::round(10.0f * s);
    const float padY = std::round(3.5f * s);
    const float w = ts.x + 2.0f * padX;
    const float h = ts.y + 2.0f * padY;
    const ImU32 bg = (accentCol & 0x00FFFFFFu) | (34u << 24);
    const ImU32 bd = (accentCol & 0x00FFFFFFu) | (150u << 24);
    dl->AddRectFilled(pos, ImVec2(pos.x + w, pos.y + h), bg, h * 0.5f);
    dl->AddRect(pos, ImVec2(pos.x + w, pos.y + h), bd, h * 0.5f, 0, 1.0f);
    dl->AddText(ImVec2(pos.x + padX, pos.y + padY), accentCol, text);
    if (outWidth) *outWidth = w;
}

std::string TruncateUtf8ToWidth(const std::string& text, float maxWidth) {
    if (maxWidth <= 0.0f || ImGui::CalcTextSize(text.c_str()).x <= maxWidth) return text;
    const float ellW = ImGui::CalcTextSize("...").x;
    if (maxWidth <= ellW) return "...";
    size_t len = text.size();
    while (len > 0) {
        do { --len; } while (len > 0 && (static_cast<unsigned char>(text[len]) & 0xC0) == 0x80);
        if (ImGui::CalcTextSize(text.data(), text.data() + len).x + ellW <= maxWidth) {
            return text.substr(0, len) + "...";
        }
    }
    return "...";
}

}  // namespace spatial::ui
