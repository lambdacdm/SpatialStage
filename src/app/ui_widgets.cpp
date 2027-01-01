#include "app/ui_widgets.h"

#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <unordered_map>
#include <vector>

#include "app/ui_typography.h"
#include "imgui_internal.h"

namespace spatial::ui {

namespace {
bool g_anyWidgetAnimating = false;
bool g_tooltipRenderedThisFrame = false;

struct InlineFilterFlags {
    bool allowSign = true;
    bool allowKilo = false;
};

int inlineFloatCharFilterCallback(ImGuiInputTextCallbackData* data) {
    const auto* fl = static_cast<const InlineFilterFlags*>(data->UserData);
    ImWchar ch = data->EventChar;
    if (ch >= 0xFF01 && ch <= 0xFF5E) {
        ch = static_cast<ImWchar>(ch - 0xFEE0);
    }
    if (ch == 0x3002 || ch == 0x3001 || ch == ',') {
        ch = '.';
    } else if (ch == 0x2212 || ch == 0x2013 || ch == 0x2014) {
        ch = '-';
    }
    if ((ch >= '0' && ch <= '9') || ch == '.') {
        data->EventChar = ch;
        return 0;
    }
    if (fl && fl->allowSign && (ch == '-' || ch == '+')) {
        data->EventChar = ch;
        return 0;
    }
    if (fl && fl->allowKilo && (ch == 'k' || ch == 'K')) {
        data->EventChar = 'k';
        return 0;
    }
    return 1;
}

// 2-slot double-buffered active tracker for ImGui InputText wrappers.
// Handles both A->B and reverse-order B->A same-frame focus transfers without heap allocations
// or unbounded static maps, and auto-expires if a widget is unmounted or its resetEpoch changes.
struct InputActiveSlot {
    ImGuiID id = 0;
    int frame = -10;
    int epoch = -1;
};

struct InputActiveTracker {
    InputActiveSlot prev{};
    InputActiveSlot curr{};

    bool wasActivePrevFrame(ImGuiID id, int curFrame, int epoch = 0) const noexcept {
        const int wantFrame = curFrame - 1;
        return (curr.id == id && curr.frame == wantFrame && curr.epoch == epoch) ||
               (prev.id == id && prev.frame == wantFrame && prev.epoch == epoch);
    }

    void record(ImGuiID id, bool isActive, int curFrame, int epoch = 0) noexcept {
        if (!isActive) return;
        if (curr.frame != curFrame) {
            prev = curr;
        }
        curr = { id, curFrame, epoch };
    }
};

// Respect ImGui::BeginDisabled() / style alpha cleanly across ALL custom ImDrawList widgets!
inline ImU32 ApplyStyleAlpha(ImU32 col) noexcept {
    const float a = ImGui::GetStyle().Alpha;
    if (a >= 0.999f) return col;
    const uint32_t origA = (col >> 24) & 0xFFu;
    const uint32_t newA = static_cast<uint32_t>(std::clamp(std::round(origA * a), 0.0f, 255.0f));
    return (col & 0x00FFFFFFu) | (newA << 24);
}
inline bool IsDisabledStyle() noexcept {
    return ImGui::GetStyle().Alpha < 0.95f;
}
}  // namespace

void BeginWidgetAnimFrame() noexcept {
    g_anyWidgetAnimating = false;
    g_tooltipRenderedThisFrame = false;
}

bool HasActiveWidgetAnimations() noexcept {
    return g_anyWidgetAnimating;
}

bool WasTooltipRenderedThisFrame() noexcept {
    return g_tooltipRenderedThisFrame;
}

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
    const float th = std::max(1.25f, 1.55f * s);
    constexpr float kPi = 3.1415926535f;

    switch (icon) {
        case VectorIcon::Logo:
            dl->AddCircle(c, r, kColCyan, 28, 1.85f * s);
            dl->AddCircle(c, r * 0.62f, IM_COL32(96, 165, 250, 220), 24, 1.45f * s);
            dl->AddCircleFilled(c, r * 0.28f, kColGreen, 16);
            break;

        case VectorIcon::Headphones:
            dl->PathClear();
            dl->PathArcTo(ImVec2(c.x, c.y + r * 0.1f), r * 0.78f, kPi, 2.0f * kPi, 16);
            dl->PathStroke(col, th, 0);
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

        case VectorIcon::MusicNote:
            dl->AddCircleFilled(ImVec2(c.x - r * 0.38f, c.y + r * 0.48f), r * 0.26f, col, 12);
            dl->AddCircleFilled(ImVec2(c.x + r * 0.42f, c.y + r * 0.34f), r * 0.26f, col, 12);
            dl->AddLine(ImVec2(c.x - r * 0.16f, c.y + r * 0.45f), ImVec2(c.x - r * 0.16f, c.y - r * 0.58f), col, th);
            dl->AddLine(ImVec2(c.x + r * 0.64f, c.y + r * 0.30f), ImVec2(c.x + r * 0.64f, c.y - r * 0.72f), col, th);
            dl->AddLine(ImVec2(c.x - r * 0.16f, c.y - r * 0.58f), ImVec2(c.x + r * 0.64f, c.y - r * 0.72f), col, th * 1.4f);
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
            dl->AddLine(ImVec2(c.x - r * 0.54f, c.y), ImVec2(c.x - r * 0.22f, c.y), col, th);
            dl->AddLine(ImVec2(c.x - r * 0.38f, c.y - r * 0.16f), ImVec2(c.x - r * 0.38f, c.y + r * 0.16f), col, th);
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

        case VectorIcon::Check:
            dl->AddLine(ImVec2(c.x - r * 0.65f, c.y + r * 0.05f),
                        ImVec2(c.x - r * 0.15f, c.y + r * 0.55f), col, th * 1.15f);
            dl->AddLine(ImVec2(c.x - r * 0.15f, c.y + r * 0.55f),
                        ImVec2(c.x + r * 0.72f, c.y - r * 0.48f), col, th * 1.15f);
            break;

        case VectorIcon::ChevronLeft:
            dl->AddLine(ImVec2(c.x + r * 0.30f, c.y - r * 0.56f),
                        ImVec2(c.x - r * 0.36f, c.y), col, th);
            dl->AddLine(ImVec2(c.x - r * 0.36f, c.y),
                        ImVec2(c.x + r * 0.30f, c.y + r * 0.56f), col, th);
            break;

        case VectorIcon::ChevronRight:
            dl->AddLine(ImVec2(c.x - r * 0.30f, c.y - r * 0.56f),
                        ImVec2(c.x + r * 0.36f, c.y), col, th);
            dl->AddLine(ImVec2(c.x + r * 0.36f, c.y),
                        ImVec2(c.x - r * 0.30f, c.y + r * 0.56f), col, th);
            break;

        case VectorIcon::ChevronDown:
            dl->AddLine(ImVec2(c.x - r * 0.52f, c.y - r * 0.24f),
                        ImVec2(c.x, c.y + r * 0.34f), col, th);
            dl->AddLine(ImVec2(c.x, c.y + r * 0.34f),
                        ImVec2(c.x + r * 0.52f, c.y - r * 0.24f), col, th);
            break;

        case VectorIcon::ChevronUp:
            dl->AddLine(ImVec2(c.x - r * 0.52f, c.y + r * 0.24f),
                        ImVec2(c.x, c.y - r * 0.34f), col, th);
            dl->AddLine(ImVec2(c.x, c.y - r * 0.34f),
                        ImVec2(c.x + r * 0.52f, c.y + r * 0.24f), col, th);
            break;

        case VectorIcon::Cloud: {
            // Crisp minimal vector cloud outline (zero emoji tofu!)
            const float yBase = c.y + r * 0.44f;
            dl->AddLine(ImVec2(c.x - r * 0.58f, yBase), ImVec2(c.x + r * 0.60f, yBase), col, th * 0.95f);
            dl->PathClear();
            dl->PathArcTo(ImVec2(c.x - r * 0.52f, yBase - r * 0.28f), r * 0.28f, kPi * 0.5f, kPi * 1.55f, 10);
            dl->PathStroke(col, th * 0.95f, 0);
            dl->PathClear();
            dl->PathArcTo(ImVec2(c.x - r * 0.04f, yBase - r * 0.50f), r * 0.44f, kPi * 1.05f, kPi * 1.92f, 12);
            dl->PathStroke(col, th * 0.95f, 0);
            dl->PathClear();
            dl->PathArcTo(ImVec2(c.x + r * 0.54f, yBase - r * 0.26f), r * 0.26f, -kPi * 0.48f, kPi * 0.5f, 10);
            dl->PathStroke(col, th * 0.95f, 0);
            break;
        }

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

        case VectorIcon::Sparkle: {
            // Crisp 4-point aurora diamond star (zero emoji tofu!)
            const float outer = r * 0.96f;
            const float inner = r * 0.28f;
            ImVec2 pts[8] = {
                ImVec2(c.x, c.y - outer),
                ImVec2(c.x + inner, c.y - inner),
                ImVec2(c.x + outer, c.y),
                ImVec2(c.x + inner, c.y + inner),
                ImVec2(c.x, c.y + outer),
                ImVec2(c.x - inner, c.y + inner),
                ImVec2(c.x - outer, c.y),
                ImVec2(c.x - inner, c.y - inner)
            };
            dl->AddConcavePolyFilled(pts, 8, (col & 0x00FFFFFFu) | (195u << 24));
            dl->AddPolyline(pts, 8, col, ImDrawFlags_Closed, th * 0.9f);
            break;
        }
    }
}

float CalcDolbyToggleWidth(const char* txtOn, const char* txtOff, float s) {
    const float w = std::round(52.0f * s);
    float maxLblW = 0.0f;
    if (txtOn && *txtOn)   maxLblW = std::max(maxLblW, ImGui::CalcTextSize(txtOn).x);
    if (txtOff && *txtOff) maxLblW = std::max(maxLblW, ImGui::CalcTextSize(txtOff).x);
    return w + (maxLblW > 0.0f ? (maxLblW + std::round(11.0f * s)) : 0.0f);
}

bool DolbyToggle(const char* id, bool* v, const char* txtOn, const char* txtOff, float s) {
    ImGui::PushID(id);
    const float w = std::round(52.0f * s);
    const float h = std::round(28.0f * s);
    const float r = h * 0.5f;
    const char* lbl = (*v) ? txtOn : txtOff;
    const float lblW = (lbl && *lbl) ? (ImGui::CalcTextSize(lbl).x + std::round(11.0f * s)) : 0.0f;

    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    const bool clicked = ImGui::InvisibleButton("##tog", ImVec2(w + lblW, h));
    if (clicked) *v = !(*v);
    const bool hovered = ImGui::IsItemHovered();

    struct ToggleAnim {
        float t = 0.0f;
        int lastFrame = 0;
    };
    static std::unordered_map<ImGuiID, ToggleAnim> animMap;
    const int curFrame = ImGui::GetFrameCount();
    const ImGuiID itemId = ImGui::GetItemID();
    const float target = *v ? 1.0f : 0.0f;
    auto [animIt, inserted] = animMap.try_emplace(itemId, ToggleAnim{ target, curFrame });
    (void)inserted;
    float& t = animIt->second.t;
    animIt->second.lastFrame = curFrame;
    if (std::abs(target - t) < 0.002f) {
        t = target;
    } else {
        t += (target - t) * std::min(1.0f, ImGui::GetIO().DeltaTime * 15.0f);
        if (std::abs(target - t) < 0.002f) {
            t = target;
        } else {
            g_anyWidgetAnimating = true;
        }
    }
    if (animMap.size() > 64u) {
        for (auto it = animMap.begin(); it != animMap.end(); ) {
            if (curFrame - it->second.lastFrame > 120) {
                it = animMap.erase(it);
            } else {
                ++it;
            }
        }
    }

    ImDrawList* dl = ImGui::GetWindowDrawList();
    const bool dis = IsDisabledStyle();
    const ImVec2 p1(p0.x + w, p0.y + h);
    if (*v) {
        dl->AddRectFilled(p0, p1, ApplyStyleAlpha(IM_COL32(12, 26, 40, 245)), r);
        dl->AddRect(p0, p1, ApplyStyleAlpha(dis ? IM_COL32(126, 140, 166, 170) : (hovered ? kColCyanBright : IM_COL32(38, 216, 246, 215))), r, 0, 1.55f * s);
    } else {
        dl->AddRectFilled(p0, p1, ApplyStyleAlpha(hovered ? IM_COL32(255, 255, 255, 22) : IM_COL32(255, 255, 255, 10)), r);
        dl->AddRect(p0, p1, ApplyStyleAlpha(hovered ? IM_COL32(175, 190, 215, 215) : IM_COL32(126, 140, 166, 180)), r, 0, 1.4f * s);
    }

    const float pad = 4.0f * s;
    const float knobR = std::max(3.2f, r - pad);
    const float cx = (p0.x + r) + t * (w - 2.0f * r);
    const float cy = p0.y + r;
    if (*v && !dis) {
        dl->AddCircleFilled(ImVec2(cx, cy), knobR + 2.6f * s, IM_COL32(38, 216, 246, 48), 20);
    }
    dl->AddCircleFilled(ImVec2(cx, cy), knobR, ApplyStyleAlpha((*v && !dis) ? kColCyan : IM_COL32(174, 188, 210, 235)), 24);

    if (lbl && *lbl) {
        const ImVec2 ts = ImGui::CalcTextSize(lbl);
        dl->AddText(ImVec2(p1.x + std::round(11.0f * s), p0.y + (h - ts.y) * 0.5f),
                    ApplyStyleAlpha(*v ? kColTextPrimary : kColTextSecondary), lbl);
    }
    ImGui::PopID();
    return clicked;
}

bool DolbyVSlider(const char* id, ImVec2 size, float* v, float vMin, float vMax, float defaultVal, float s,
                  float step, bool requireDragNearKnob, bool blockWheelDown, bool dimmed) {
    ImGui::PushID(id);
    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    ImGui::InvisibleButton("##vsl", size);
    const bool dis = IsDisabledStyle();
    const bool active = !dis && ImGui::IsItemActive();
    const bool hovered = !dis && ImGui::IsItemHovered();
    bool changed = false;

    const float padY = std::round(11.0f * s);
    const float trackTop = p0.y + padY;
    const float trackBot = p0.y + size.y - padY;
    const float trackH = std::max(1.0f, trackBot - trackTop);
    const float qStep = (step > 1e-4f) ? step : 0.5f;

    const float curNorm = std::clamp((*v - vMin) / (vMax - vMin), 0.0f, 1.0f);
    const float curKnobY = trackBot - curNorm * trackH;
    const float my = ImGui::GetIO().MousePos.y;
    const bool dragActive = active && ImGui::IsMouseDragging(
        ImGuiMouseButton_Left, requireDragNearKnob ? std::round(2.0f * s) : 0.0f);
    const bool clickTrack = hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left) &&
                            (!requireDragNearKnob || std::abs(my - curKnobY) > std::round(12.0f * s));

    if (hovered && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
        if (std::abs(*v - defaultVal) > 1e-5f) {
            *v = defaultVal;
            changed = true;
        }
    } else if (dragActive || clickTrack) {
        const float norm = std::clamp(1.0f - (my - trackTop) / trackH, 0.0f, 1.0f);
        float next = std::round((vMin + norm * (vMax - vMin)) / qStep) * qStep;
        next = std::clamp(next, vMin, vMax);
        if (std::abs(next) < qStep * 0.5f && vMin < 0.0f && vMax > 0.0f) next = 0.0f;
        if (std::abs(next - *v) > 1e-5f) { *v = next; changed = true; }
    } else if (hovered && !active) {
        const float wheel = ImGui::GetIO().MouseWheel;
        if (std::abs(wheel) > 0.01f) {
            ImGui::SetItemKeyOwner(ImGuiKey_MouseWheelY);
            if (!(blockWheelDown && wheel < 0.0f)) {
                float next = std::clamp(*v + (wheel > 0.0f ? 0.5f : -0.5f), vMin, vMax);
                next = std::round(next * 10.0f) * 0.1f;
                if (std::abs(next) < 0.05f && vMin < 0.0f && vMax > 0.0f) next = 0.0f;
                if (std::abs(next - *v) > 1e-5f) { *v = next; changed = true; }
            }
        }
    }

    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float cx = std::round(p0.x + size.x * 0.5f);
    const float norm = std::clamp((*v - vMin) / (vMax - vMin), 0.0f, 1.0f);
    const float zeroNorm = std::clamp((0.0f - vMin) / (vMax - vMin), 0.0f, 1.0f);
    const float knobY = trackBot - norm * trackH;
    const float zeroY = trackBot - zeroNorm * trackH;

    const float railHalf = std::max(1.2f, 1.55f * s);
    dl->AddRectFilled(ImVec2(cx - railHalf, trackTop), ImVec2(cx + railHalf, trackBot),
                      ApplyStyleAlpha(IM_COL32(72, 92, 122, 185)), railHalf);

    if (vMin < -1e-4f && vMax > 1e-4f) {
        dl->AddLine(ImVec2(cx - std::round(6.0f * s), zeroY), ImVec2(cx + std::round(6.0f * s), zeroY),
                    ApplyStyleAlpha(IM_COL32(150, 172, 206, 145)), std::max(1.0f, 1.2f * s));
    }

    const bool mutedVis = dis || dimmed;
    if (std::abs(knobY - zeroY) > 1.0f) {
        dl->AddRectFilled(ImVec2(cx - railHalf, std::min(knobY, zeroY)),
                          ImVec2(cx + railHalf, std::max(knobY, zeroY)),
                          ApplyStyleAlpha(mutedVis ? IM_COL32(120, 134, 158, 175) : IM_COL32(38, 216, 246, 235)), railHalf);
    }

    const float outerR = (active ? 9.8f : (hovered ? 9.2f : 8.2f)) * s;
    const float coreR  = 3.2f * s;
    if ((active || hovered) && !dis) {
        dl->AddCircleFilled(ImVec2(cx, knobY), outerR + 4.2f * s,
                            dimmed ? IM_COL32(170, 188, 214, 28) : IM_COL32(38, 216, 246, 36), 28);
    }
    dl->AddCircleFilled(ImVec2(cx, knobY), outerR, ApplyStyleAlpha(IM_COL32(15, 21, 34, 244)), 28);
    dl->AddCircle(ImVec2(cx, knobY), outerR,
                  ApplyStyleAlpha(mutedVis ? ((active || hovered) && !dis ? IM_COL32(168, 184, 210, 210) : IM_COL32(120, 134, 158, 170))
                                           : ((active || hovered) ? kColCyanBright : IM_COL32(118, 168, 206, 235))),
                  28, 1.7f * s);
    dl->AddCircleFilled(ImVec2(cx, knobY), coreR,
                        ApplyStyleAlpha(mutedVis ? IM_COL32(130, 144, 168, 180)
                                                 : ((active || hovered || std::abs(*v) > 0.05f) ? kColCyan : IM_COL32(152, 188, 216, 235))),
                        20);

    if (changed) ImGui::MarkItemEdited(ImGui::GetItemID());
    ImGui::PopID();
    return changed;
}

bool DolbyHSlider(const char* id, float width, float* v, float vMin, float vMax, float defaultVal, float s) {
    ImGui::PushID(id);
    const float h = std::round(28.0f * s);
    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    ImGui::InvisibleButton("##hsl", ImVec2(width, h));
    const bool dis = IsDisabledStyle();
    const bool active = !dis && ImGui::IsItemActive();
    const bool hovered = !dis && ImGui::IsItemHovered();
    bool changed = false;

    const float padX = std::round(10.0f * s);
    const float leftX = p0.x + padX;
    const float rightX = p0.x + width - padX;
    const float trackW = std::max(1.0f, rightX - leftX);
    const float clampedDef = std::clamp(defaultVal, vMin, vMax);

    if (hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Right)) {
        if (std::abs(*v - clampedDef) > 1e-5f) { *v = clampedDef; changed = true; }
        if (active) ImGui::ClearActiveID();
    } else if (hovered && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
        if (std::abs(*v - clampedDef) > 1e-5f) { *v = clampedDef; changed = true; }
        ImGui::ClearActiveID();
    } else if ((active && ImGui::IsMouseDragging(ImGuiMouseButton_Left, 0.0f)) ||
               (hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left))) {
        const float mx = ImGui::GetIO().MousePos.x;
        const float norm = std::clamp((mx - leftX) / trackW, 0.0f, 1.0f);
        const float next = vMin + norm * (vMax - vMin);
        if (std::abs(next - *v) > 1e-5f) { *v = next; changed = true; }
    }
    if (changed) ImGui::MarkItemEdited(ImGui::GetItemID());

    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float cy = std::round(p0.y + h * 0.5f);
    const float norm = std::clamp((*v - vMin) / (vMax - vMin), 0.0f, 1.0f);
    const float knobX = leftX + norm * trackW;
    const float railH = std::max(1.3f, 1.7f * s);

    dl->AddRectFilled(ImVec2(leftX, cy - railH), ImVec2(rightX, cy + railH),
                      ApplyStyleAlpha(IM_COL32(66, 82, 110, 175)), railH);
    const bool isBipolar = (vMin < -1e-4f && vMax > 1e-4f);
    if (isBipolar) {
        const float zeroNorm = std::clamp((0.0f - vMin) / (vMax - vMin), 0.0f, 1.0f);
        const float zeroX = leftX + zeroNorm * trackW;
        dl->AddLine(ImVec2(zeroX, cy - std::round(5.5f * s)), ImVec2(zeroX, cy + std::round(5.5f * s)),
                    ApplyStyleAlpha(IM_COL32(150, 172, 206, 130)), std::max(1.0f, 1.2f * s));
        if (std::abs(knobX - zeroX) > 1.0f) {
            dl->AddRectFilled(ImVec2(std::min(zeroX, knobX), cy - railH),
                              ImVec2(std::max(zeroX, knobX), cy + railH),
                              ApplyStyleAlpha(dis ? IM_COL32(120, 134, 158, 175) : IM_COL32(38, 216, 246, 235)), railH);
        }
    } else if (knobX > leftX + 1.0f) {
        dl->AddRectFilled(ImVec2(leftX, cy - railH), ImVec2(knobX, cy + railH),
                          ApplyStyleAlpha(dis ? IM_COL32(120, 134, 158, 175) : IM_COL32(38, 216, 246, 235)), railH);
    }

    const float outerR = (active ? 9.8f : (hovered ? 9.2f : 8.2f)) * s;
    const float coreR = 3.3f * s;
    if ((active || hovered) && !dis) {
        dl->AddCircleFilled(ImVec2(knobX, cy), outerR + 4.0f * s, IM_COL32(38, 216, 246, 36), 24);
    }
    dl->AddCircleFilled(ImVec2(knobX, cy), outerR, ApplyStyleAlpha(IM_COL32(15, 21, 34, 245)), 24);
    dl->AddCircle(ImVec2(knobX, cy), outerR,
                  ApplyStyleAlpha(dis ? IM_COL32(120, 134, 158, 170) : ((active || hovered) ? kColCyanBright : IM_COL32(118, 168, 206, 235))),
                  24, 1.7f * s);
    dl->AddCircleFilled(ImVec2(knobX, cy), coreR, ApplyStyleAlpha(dis ? IM_COL32(130, 144, 168, 180) : kColCyan), 16);

    ImGui::PopID();
    return changed;
}

bool DolbySegmented(const char* id, const char* const* labels, int count, int* selected,
                    float totalWidth, float height, float s,
                    const uint8_t* disabledMask,
                    const char* const* disabledTips,
                    ImU32 accentCol) {
    ImGui::PushID(id);
    ImGui::BeginGroup();
    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    const float r = std::round(8.0f * s);
    const bool dis = IsDisabledStyle();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(p0, ImVec2(p0.x + totalWidth, p0.y + height), ApplyStyleAlpha(IM_COL32(14, 19, 30, 195)), r);
    dl->AddRect(p0, ImVec2(p0.x + totalWidth, p0.y + height), ApplyStyleAlpha(kColHairlineMid), r, 0, 1.0f);

    bool changed = false;
    const float segW = totalWidth / static_cast<float>(std::max(1, count));
    const float pad = std::round(3.0f * s);
    for (int i = 0; i < count; ++i) {
        const bool segDis = (disabledMask != nullptr && disabledMask[i] != 0);
        ImGui::SetCursorScreenPos(ImVec2(p0.x + i * segW, p0.y));
        ImGui::PushID(i);
        if (segDis && !dis) ImGui::BeginDisabled();
        if (ImGui::InvisibleButton("##seg", ImVec2(segW, height))) {
            if (!segDis && *selected != i) { *selected = i; changed = true; }
        }
        if (segDis && !dis) ImGui::EndDisabled();

        const bool hov = !dis && !segDis && ImGui::IsItemHovered();
        // Per-item disabled tooltip triggers ONLY when outer bar is enabled (Red Team UI-M1!)
        if (!dis && segDis && disabledTips && disabledTips[i] && *disabledTips[i] &&
            ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled | ImGuiHoveredFlags_DelayShort)) {
            DolbyTooltip(disabledTips[i], s);
        }

        const bool sel = !segDis && (*selected == i);
        const ImVec2 a(p0.x + i * segW + pad, p0.y + pad);
        const ImVec2 b(p0.x + (i + 1) * segW - pad, p0.y + height - pad);
        if (sel) {
            dl->AddRectFilled(a, b, ApplyStyleAlpha(dis ? IM_COL32(130, 144, 168, 36) : ((accentCol & 0x00FFFFFFu) | (48u << 24))), r - 1.5f);
            dl->AddRect(a, b, ApplyStyleAlpha(dis ? IM_COL32(130, 144, 168, 120) : ((accentCol & 0x00FFFFFFu) | (185u << 24))), r - 1.5f, 0, 1.25f);
        } else if (segDis && !dis) {
            dl->AddRectFilled(a, b, ApplyStyleAlpha(IM_COL32(8, 11, 18, 85)), r - 1.5f);
        } else if (hov) {
            dl->AddRectFilled(a, b, ApplyStyleAlpha(IM_COL32(255, 255, 255, 16)), r - 1.5f);
        }
        const ImVec2 ts = ImGui::CalcTextSize(labels[i]);
        const ImU32 txtCol = segDis
            ? ApplyStyleAlpha(IM_COL32(98, 110, 134, 155))
            : ApplyStyleAlpha(sel ? kColTextPrimary : (hov ? kColTextPrimary : kColTextSecondary));
        dl->AddText(ImVec2(a.x + (b.x - a.x - ts.x) * 0.5f, a.y + (b.y - a.y - ts.y) * 0.5f),
                    txtCol, labels[i]);
        ImGui::PopID();
    }
    ImGui::EndGroup();
    ImGui::PopID();
    return changed;
}

bool DolbyRadioRow(const char* id, const char* primaryText, const char* tagText,
                   bool selected, bool dimmed, ImU32 tagCol, float width, float s) {
    ImGui::PushID(id);
    const float h = std::round(46.0f * s);
    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    const bool clicked = ImGui::InvisibleButton("##rrow", ImVec2(width, h));
    const bool hov = ImGui::IsItemHovered();

    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 p1(p0.x + width, p0.y + h);
    const float r = std::round(8.0f * s);
    const ImU32 bg = selected ? IM_COL32(20, 44, 62, 220)
                              : (hov ? IM_COL32(28, 38, 58, 200) : IM_COL32(15, 20, 32, 175));
    const ImU32 bd = selected ? IM_COL32(38, 216, 246, 185)
                              : (hov ? IM_COL32(155, 175, 205, 110) : kColHairline);
    dl->AddRectFilled(p0, p1, bg, r);
    dl->AddRect(p0, p1, bd, r, 0, selected ? 1.3f : 1.0f);

    const float cy = p0.y + h * 0.5f;
    const float radCx = p0.x + std::round(19.0f * s);
    const float radR = std::round(7.5f * s);
    dl->AddCircle(ImVec2(radCx, cy), radR,
                  selected ? kColCyanBright : (dimmed ? kColTextMuted : kColTextSecondary),
                  20, 1.55f * s);
    if (selected) {
        dl->AddCircleFilled(ImVec2(radCx, cy), radR * 0.50f, kColCyan, 16);
    }

    float tagW = 0.0f;
    if (tagText && *tagText) {
        ImGui::PushFont(nullptr, typo::kBody);
        tagW = ImGui::CalcTextSize(tagText).x + std::round(24.0f * s);
        ImGui::PopFont();
    }

    const float textX = p0.x + std::round(36.0f * s);
    const float maxNameW = std::max(std::round(80.0f * s), width - std::round(48.0f * s) - tagW);
    const std::string dispName = TruncateUtf8ToWidth(primaryText ? primaryText : "", maxNameW);
    const ImVec2 nts = ImGui::CalcTextSize(dispName.c_str());
    dl->AddText(ImVec2(textX, cy - nts.y * 0.5f),
                dimmed ? kColTextMuted : (selected ? kColTextPrimary : kColTextSecondary),
                dispName.c_str());

    if (tagText && *tagText) {
        ImGui::PushFont(nullptr, typo::kBody);
        const ImVec2 tts = ImGui::CalcTextSize(tagText);
        const float px = std::round(9.0f * s), py = std::round(3.0f * s);
        const float pw = tts.x + 2.0f * px, ph = tts.y + 2.0f * py;
        const ImVec2 tp(p1.x - pw - std::round(10.0f * s), cy - ph * 0.5f);
        dl->AddRectFilled(tp, ImVec2(tp.x + pw, tp.y + ph), (tagCol & 0x00FFFFFFu) | (32u << 24), ph * 0.5f);
        dl->AddText(ImVec2(tp.x + px, tp.y + py), tagCol, tagText);
        ImGui::PopFont();
    }

    ImGui::PopID();
    return clicked;
}

float CalcDolbyNumberCapsuleWidth(const char* label, const char* unit, float s, bool compact) {
    const ImVec2 lblTs = ImGui::CalcTextSize(label ? label : "");
    const ImVec2 unitTs = (unit && *unit) ? ImGui::CalcTextSize(unit) : ImVec2(0, 0);
    const float padX = std::round((compact ? 9.0f : 13.0f) * s);
    const float boxW = std::round((compact ? 52.0f : 64.0f) * s);
    const float gap1 = std::round((compact ? 6.0f : 9.0f) * s);
    const float gap2 = (unitTs.x > 0.0f) ? std::round((compact ? 4.0f : 5.0f) * s) : 0.0f;
    return padX + lblTs.x + gap1 + boxW + gap2 + unitTs.x + padX;
}

bool DolbyNumberCapsule(const char* id, const char* label, const char* unit,
                        float* val, float vMin, float vMax, float defaultVal, float wheelStep,
                        char* buf, size_t bufSize, ImU32 accentCol, float s,
                        bool* outHoveredOrActive, float* outWidth,
                        int decimals, bool dimmed, bool compact) {
    ImGui::PushID(id);
    const bool dis = IsDisabledStyle() || dimmed;
    const ImVec2 lblTs = ImGui::CalcTextSize(label);
    const ImVec2 unitTs = (unit && *unit) ? ImGui::CalcTextSize(unit) : ImVec2(0, 0);
    const float padX = std::round((compact ? 9.0f : 13.0f) * s);
    const float boxW = std::round((compact ? 52.0f : 64.0f) * s);
    const float boxH = std::max(ImGui::GetTextLineHeight() + std::round((compact ? 4.0f : 6.0f) * s),
                                std::round((compact ? 25.0f : 30.0f) * s));
    const float capH = boxH + std::round((compact ? 8.0f : 10.0f) * s);
    const float gap1 = std::round((compact ? 6.0f : 9.0f) * s);
    const float gap2 = (unitTs.x > 0.0f) ? std::round((compact ? 4.0f : 5.0f) * s) : 0.0f;
    const float capW = padX + lblTs.x + gap1 + boxW + gap2 + unitTs.x + padX;
    if (outWidth) *outWidth = capW;

    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    const ImVec2 p1(p0.x + capW, p0.y + capH);
    const float cy = p0.y + capH * 0.5f;
    const ImVec2 boxP0(p0.x + padX + lblTs.x + gap1, cy - boxH * 0.5f);
    const ImVec2 boxP1(boxP0.x + boxW, boxP0.y + boxH);

    // Reserve outer capsule bounds & render recessed InputText directly inside boxP0..boxP1
    ImGui::SetCursorScreenPos(boxP0);
    ImGui::PushStyleColor(ImGuiCol_FrameBg, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_FrameBgActive, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_Text, dis ? ImVec4(0.56f, 0.62f, 0.72f, 0.75f) : ImVec4(0.96f, 0.98f, 1.0f, 1.0f));
    ImVec4 selBg = ImGui::ColorConvertU32ToFloat4(accentCol);
    selBg.w = 0.35f;
    ImGui::PushStyleColor(ImGuiCol_TextSelectedBg, selBg);
    const float padV = std::max(1.0f, (boxH - ImGui::GetTextLineHeight()) * 0.5f);
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(std::round((compact ? 4.0f : 6.0f) * s), padV));
    ImGui::SetNextItemWidth(boxW);

    const ImGuiInputTextFlags flags = ImGuiInputTextFlags_CallbackCharFilter |
                                      ImGuiInputTextFlags_AutoSelectAll |
                                      ImGuiInputTextFlags_EnterReturnsTrue;
    InlineFilterFlags fl{ vMin < 0.0f, false };

    // Draw background BEFORE InputText so text & caret appear cleanly on top!
    ImDrawList* dl = ImGui::GetWindowDrawList();
    static InputActiveTracker capActiveTracker;
    const int curFrame = ImGui::GetFrameCount();
    const bool winHov = ImGui::IsWindowHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem);
    const bool capHov = !dis && winHov && ImGui::IsMouseHoveringRect(p0, p1);
    const ImGuiID inputId = ImGui::GetID("##num_in");
    const bool wasActive = !dis && capActiveTracker.wasActivePrevFrame(inputId, curFrame);
    const bool boxHov = !dis && winHov && ImGui::IsMouseHoveringRect(boxP0, boxP1);

    const float dimMul = dis ? 0.55f : 1.0f;
    auto colA = [&](ImU32 c) -> ImU32 {
        ImU32 out = ApplyStyleAlpha(c);
        if (dis) {
            const uint32_t a = static_cast<uint32_t>(std::round(((out >> 24) & 0xFFu) * dimMul));
            out = (out & 0x00FFFFFFu) | (a << 24);
        }
        return out;
    };

    const ImU32 capBg = (wasActive || capHov) ? IM_COL32(22, 34, 52, 225) : kColGlassBg;
    const ImU32 capBd = wasActive ? accentCol
                                  : (capHov ? ((accentCol & 0x00FFFFFFu) | (165u << 24)) : kColHairlineMid);
    dl->AddRectFilled(p0, p1, colA(capBg), capH * 0.5f);
    dl->AddRect(p0, p1, colA(capBd), capH * 0.5f, 0, wasActive ? 1.4f : 1.0f);

    if (wasActive) {
        dl->AddRectFilled(ImVec2(boxP0.x - std::round(2.0f * s), boxP0.y - std::round(2.0f * s)),
                          ImVec2(boxP1.x + std::round(2.0f * s), boxP1.y + std::round(2.0f * s)),
                          colA((accentCol & 0x00FFFFFFu) | (42u << 24)), std::round(8.0f * s));
    }
    dl->AddRectFilled(boxP0, boxP1, colA(IM_COL32(7, 11, 20, 240)), std::round(6.0f * s));
    const ImU32 boxBd = wasActive ? kColCyanBright
                                  : (boxHov ? ((accentCol & 0x00FFFFFFu) | (215u << 24))
                                            : IM_COL32(132, 160, 198, 135));
    dl->AddRect(boxP0, boxP1, colA(boxBd), std::round(6.0f * s), 0, wasActive ? 1.6f * s : 1.15f);
    dl->AddLine(ImVec2(boxP0.x + std::round(5.0f * s), boxP1.y - 1.0f),
                ImVec2(boxP1.x - std::round(5.0f * s), boxP1.y - 1.0f),
                colA(wasActive ? kColCyanBright : (dis ? kColTextMuted : ((accentCol & 0x00FFFFFFu) | (175u << 24)))),
                std::max(1.2f, 1.5f * s));

    dl->AddText(ImVec2(p0.x + padX, cy - lblTs.y * 0.5f), colA(kColTextSecondary), label);
    if (unit && *unit) {
        dl->AddText(ImVec2(boxP1.x + gap2, cy - unitTs.y * 0.5f), colA(kColTextSecondary), unit);
    }

    if (!wasActive) {
        FormatInlineFloatText(*val, decimals, /*showPlusSign=*/false, buf, bufSize);
    }
    const bool pushedDis = dimmed && !IsDisabledStyle();
    if (pushedDis) ImGui::BeginDisabled();
    const bool enterPressed = ImGui::InputText("##num_in", buf, bufSize, flags, inlineFloatCharFilterCallback, &fl);
    const bool isActive = !dis && ImGui::IsItemActive();
    capActiveTracker.record(inputId, isActive, curFrame);
    const bool escPressed = isActive && ImGui::IsKeyPressed(ImGuiKey_Escape);
    const bool deactivatedAfterEdit = !dis && ImGui::IsItemDeactivatedAfterEdit();
    if (pushedDis) ImGui::EndDisabled();

    ImGui::PopStyleVar();
    ImGui::PopStyleColor(5);

    const float scale = (decimals <= 0) ? 1.0f : ((decimals == 1) ? 10.0f : 100.0f);
    const float eps = (decimals <= 0) ? 0.01f : (0.1f / scale);
    bool changed = false;
    if (escPressed) {
        FormatInlineFloatText(*val, decimals, false, buf, bufSize);
        ImGui::ClearActiveID();
    } else if (!dis && (enterPressed || deactivatedAfterEdit)) {
        float parsed = *val;
        if (ParseInlineFloatText(buf, vMin, vMax, decimals, /*allowKiloSuffix=*/false, parsed)) {
            if (std::abs(parsed - *val) > eps) {
                *val = parsed;
                changed = true;
            }
        }
        FormatInlineFloatText(*val, decimals, false, buf, bufSize);
    }

    // Advance layout cursor cleanly past full capsule rectangle
    ImGui::SetCursorScreenPos(p0);
    ImGui::Dummy(ImVec2(capW, capH));

    // Wheel fine-tune & right-click reset ONLY when enabled, window-hovered, and not actively typing!
    if (capHov && !isActive && !dis) {
        ImGui::SetItemKeyOwner(ImGuiKey_MouseWheelY);
        const float wheel = ImGui::GetIO().MouseWheel;
        if (std::abs(wheel) > 0.01f) {
            const float raw = *val + (wheel > 0.0f ? wheelStep : -wheelStep);
            const float next = std::clamp(std::round(raw * scale) / scale, vMin, vMax);
            if (std::abs(next - *val) > eps) {
                *val = next;
                FormatInlineFloatText(*val, decimals, false, buf, bufSize);
                changed = true;
            }
        }
        if (ImGui::IsMouseClicked(ImGuiMouseButton_Right)) {
            const float defQ = std::clamp(std::round(defaultVal * scale) / scale, vMin, vMax);
            if (std::abs(*val - defQ) > eps) {
                *val = defQ;
                FormatInlineFloatText(*val, decimals, false, buf, bufSize);
                changed = true;
            }
        }
    }

    if (outHoveredOrActive) *outHoveredOrActive = !dis && (capHov || isActive);
    ImGui::PopID();
    return changed;
}

bool DolbyOutlineButton(const char* label, ImVec2 size, float s, bool highlighted, ImU32 accentCol) {
    const char* hashPos = std::strstr(label, "##");
    const ImVec2 dispTs = hashPos ? ImGui::CalcTextSize(label, hashPos) : ImGui::CalcTextSize(label);
    const float w = (size.x > 0.0f) ? size.x : (dispTs.x + std::round(28.0f * s));
    const float h = (size.y > 0.0f) ? size.y : std::round(36.0f * s);
    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    const bool clicked = ImGui::InvisibleButton(label, ImVec2(w, h));
    const bool dis = IsDisabledStyle();
    const bool hov = !dis && ImGui::IsItemHovered();
    const bool act = !dis && ImGui::IsItemActive();

    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 p1(p0.x + w, p0.y + h);
    const float r = std::round(7.0f * s);
    const ImU32 accentBright = (accentCol == kColCyan) ? kColCyanBright : accentCol;
    const ImU32 bg = act ? ((accentCol & 0x00FFFFFFu) | (55u << 24))
                         : ((highlighted && !dis) ? ((accentCol & 0x00FFFFFFu) | ((hov ? 48u : 30u) << 24))
                                                  : (hov ? IM_COL32(255, 255, 255, 22) : IM_COL32(255, 255, 255, 10)));
    const ImU32 bd = (highlighted && !dis) ? ((accentCol & 0x00FFFFFFu) | (195u << 24))
                                           : (hov ? IM_COL32(200, 214, 236, 155) : IM_COL32(130, 146, 174, 115));
    dl->AddRectFilled(p0, p1, ApplyStyleAlpha(bg), r);
    dl->AddRect(p0, p1, ApplyStyleAlpha(bd), r, 0, 1.15f);

    dl->AddText(ImVec2(p0.x + (w - dispTs.x) * 0.5f, p0.y + (h - dispTs.y) * 0.5f),
                ApplyStyleAlpha((highlighted && !dis) ? accentBright : kColTextPrimary),
                label, hashPos ? hashPos : nullptr);
    return clicked;
}

bool DolbyIconButton(const char* id, VectorIcon icon, ImVec2 size, float s, bool highlighted) {
    const float w = (size.x > 0.0f) ? size.x : std::round(34.0f * s);
    const float h = (size.y > 0.0f) ? size.y : std::round(34.0f * s);
    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    const bool clicked = ImGui::InvisibleButton(id, ImVec2(w, h));
    const bool dis = IsDisabledStyle();
    const bool hov = !dis && ImGui::IsItemHovered();
    const bool act = !dis && ImGui::IsItemActive();

    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 p1(p0.x + w, p0.y + h);
    const float r = std::round(7.0f * s);
    const ImU32 bg = act ? IM_COL32(38, 216, 246, 55)
                         : ((highlighted && !dis) ? IM_COL32(38, 216, 246, hov ? 48 : 30)
                                                  : (hov ? IM_COL32(255, 255, 255, 22) : IM_COL32(255, 255, 255, 10)));
    const ImU32 bd = (highlighted && !dis) ? IM_COL32(38, 216, 246, 195)
                                           : (hov ? IM_COL32(200, 214, 236, 155) : IM_COL32(130, 146, 174, 115));
    dl->AddRectFilled(p0, p1, ApplyStyleAlpha(bg), r);
    dl->AddRect(p0, p1, ApplyStyleAlpha(bd), r, 0, 1.15f);

    const ImU32 ic = (highlighted && !dis) ? kColCyanBright : (hov ? kColTextPrimary : kColTextSecondary);
    DrawVectorIcon(dl, icon, ImVec2(p0.x + w * 0.5f, p0.y + h * 0.5f), std::round(7.5f * s), ApplyStyleAlpha(ic), s);
    return clicked;
}

float CalcDolbyHeadphonePillWidth(const char* text, float maxWidth, float s) {
    const float padL = std::round(11.0f * s);
    const float padR = std::round(10.0f * s);
    const float iconR = std::round(6.8f * s);
    const float gapL = std::round(7.5f * s);
    const float gapR = std::round(7.0f * s);
    const float chevR = std::round(4.6f * s);
    const float chromeW = padL + iconR * 2.0f + gapL + gapR + chevR * 2.0f + padR;
    const float maxTextW = std::max(std::round(42.0f * s), maxWidth - chromeW);
    const std::string disp = TruncateUtf8ToWidth(text ? text : "", maxTextW);
    const ImVec2 ts = ImGui::CalcTextSize(disp.c_str());
    return std::min(maxWidth, chromeW + ts.x);
}

bool DolbyHeadphonePill(const char* id, const char* text, int state, float maxWidth, float height, float s,
                        float* outActualWidth, bool chevronUp, bool fillFullWidth) {
    ImGui::PushID(id);
    const float padL = std::round(11.0f * s);
    const float padR = std::round(10.0f * s);
    const float iconR = std::round(6.8f * s);
    const float gapL = std::round(7.5f * s);
    const float gapR = std::round(7.0f * s);
    const float chevR = std::round(4.6f * s);
    const float chromeW = padL + iconR * 2.0f + gapL + gapR + chevR * 2.0f + padR;
    const float maxTextW = std::max(std::round(42.0f * s), maxWidth - chromeW);
    const std::string disp = TruncateUtf8ToWidth(text ? text : "", maxTextW);
    const ImVec2 ts = ImGui::CalcTextSize(disp.c_str());
    const float w = fillFullWidth ? maxWidth : std::min(maxWidth, chromeW + ts.x);
    const float h = (height > 0.0f) ? height : std::round(34.0f * s);
    if (outActualWidth) *outActualWidth = w;

    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    const bool clicked = ImGui::InvisibleButton("##hp_pill", ImVec2(w, h));
    const bool dis = IsDisabledStyle();
    const bool hov = !dis && ImGui::IsItemHovered();
    const bool act = !dis && ImGui::IsItemActive();

    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 p1(p0.x + w, p0.y + h);
    const float r = std::round(7.5f * s);

    // State 0 ("选择耳机" default): prominent luminous cyan-tinted call-to-action pill (never dim/grey!)
    ImU32 bg = act ? IM_COL32(38, 216, 246, 62) : IM_COL32(28, 128, 168, hov ? 64 : 42);
    ImU32 bd = IM_COL32(38, 216, 246, hov ? 235 : 178);
    ImU32 icCol = kColCyanBright;
    ImU32 txtCol = kColTextPrimary;
    ImU32 chevCol = kColCyanBright;
    float bdThickness = 1.25f;
    if (dis) {
        bg = IM_COL32(255, 255, 255, 10);
        bd = IM_COL32(130, 146, 174, 90);
        icCol = kColTextMuted;
        txtCol = kColTextMuted;
        chevCol = kColTextMuted;
        bdThickness = 1.0f;
    } else if (state == 1) {
        // Active bound headphone: vivid cyan glass fill + crisp highlight border + bottom glow bar
        bg = act ? IM_COL32(38, 216, 246, 74) : IM_COL32(38, 216, 246, hov ? 62 : 44);
        bd = IM_COL32(82, 230, 255, hov ? 245 : 210);
        icCol = kColCyanBright;
        txtCol = kColTextPrimary;
        chevCol = kColCyanBright;
        bdThickness = 1.35f;
    } else if (state == 2) {
        bg = IM_COL32(251, 191, 36, hov ? 38 : 24);
        bd = IM_COL32(251, 191, 36, hov ? 190 : 145);
        icCol = kColAmber;
        txtCol = IM_COL32(236, 224, 196, 245);
        chevCol = kColAmber;
    } else if (state == 3) {
        bg = IM_COL32(255, 255, 255, hov ? 18 : 9);
        bd = IM_COL32(130, 146, 174, hov ? 165 : 115);
        icCol = kColTextMuted;
        txtCol = kColTextSecondary;
        chevCol = kColTextMuted;
        bdThickness = 1.15f;
    }

    dl->AddRectFilled(p0, p1, ApplyStyleAlpha(bg), r);
    dl->AddRect(p0, p1, ApplyStyleAlpha(bd), r, 0, bdThickness);
    if (!dis && state == 1) {
        const float glowW = std::min(w * 0.50f, std::round(92.0f * s));
        dl->AddRectFilled(ImVec2(p0.x + (w - glowW) * 0.5f, p1.y - std::round(2.4f * s)),
                          ImVec2(p0.x + (w + glowW) * 0.5f, p1.y),
                          ApplyStyleAlpha(kColCyanBright), 1.2f);
    }

    const float cy = p0.y + h * 0.5f;
    DrawVectorIcon(dl, VectorIcon::Headphones, ImVec2(p0.x + padL + iconR, cy), iconR, ApplyStyleAlpha(icCol), s);
    dl->AddText(ImVec2(p0.x + padL + iconR * 2.0f + gapL, cy - ts.y * 0.5f), ApplyStyleAlpha(txtCol), disp.c_str());
    DrawVectorIcon(dl, chevronUp ? VectorIcon::ChevronUp : VectorIcon::ChevronDown,
                   ImVec2(p1.x - padR - chevR, cy + std::round(chevronUp ? -0.5f * s : 0.5f * s)),
                   chevR, ApplyStyleAlpha(chevCol), s);

    ImGui::PopID();
    return clicked;
}

namespace {

int preampCharFilterCallback(ImGuiInputTextCallbackData* data) {
    ImWchar ch = data->EventChar;
    // Map full-width ASCII (U+FF01..U+FF5E: －＋．０-９) -> ASCII
    if (ch >= 0xFF01 && ch <= 0xFF5E) {
        ch = static_cast<ImWchar>(ch - 0xFEE0);
    }
    // Map Chinese Pinyin decimal & minus keys so typing "-2.5" with Chinese IME NEVER drops '.'!
    if (ch == 0x3002 || ch == 0x3001 || ch == ',') {
        ch = '.';
    } else if (ch == 0x2212 || ch == 0x2013 || ch == 0x2014) {
        ch = '-';
    }
    if ((ch >= '0' && ch <= '9') || ch == '.' || ch == '-' || ch == '+') {
        data->EventChar = ch;
        return 0;
    }
    return 1; // Reject all other characters (including '*', '/', spaces, letters)
}

}  // namespace

bool ParsePreampInputText(const char* buf, float vMin, float vMax, float& outClamped) noexcept {
    if (!buf || !*buf) return false;
    // Skip leading whitespace
    const char* s = buf;
    while (*s == ' ' || *s == '\t') ++s;
    if (!*s) return false;
    char* endPtr = nullptr;
    const float parsed = std::strtof(s, &endPtr);
    if (endPtr == s || !std::isfinite(parsed)) return false;
    while (*endPtr == ' ' || *endPtr == '\t') ++endPtr;
    if (*endPtr != '\0') return false; // Reject garbage like "+-3" or "2.5.3"
    float clamped = std::clamp(parsed, vMin, vMax);
    clamped = std::round(clamped * 10.0f) * 0.1f;
    if (std::abs(clamped) < 0.05f) clamped = 0.0f;
    outClamped = clamped;
    return true;
}

void FormatPreampText(float val, char* buf, size_t bufSize) noexcept {
    if (!buf || bufSize == 0) return;
    float v = std::isfinite(val) ? (std::round(val * 10.0f) * 0.1f) : 0.0f;
    if (std::abs(v) < 0.05f) {
        std::snprintf(buf, bufSize, "0.0");
    } else {
        std::snprintf(buf, bufSize, "%+.1f", v);
    }
}

bool DolbyPreampBox(const char* id, float* val, float vMin, float vMax,
                    char* buf, size_t bufSize, int resetEpoch,
                    ImFont* monoFont, float s,
                    bool* outIsActive, float* outWidth,
                    bool showLabel, bool compact,
                    bool* outWasEdited, bool blockWheelDown, bool dimmed) {
    ImGui::PushID(id);
    const bool dis = IsDisabledStyle();
    const float capH = std::round((compact ? 27.0f : 34.0f) * s);
    const float boxH = std::round((compact ? 22.0f : 26.0f) * s);
    const float boxW = std::round((compact ? 49.0f : 62.0f) * s);
    const float padX = std::round(compact ? 4.0f * s : (showLabel ? 8.0f * s : 5.0f * s));
    const float gap1 = showLabel ? std::round(6.0f * s) : 0.0f;
    const float gap2 = std::round((compact ? 3.0f : 5.0f) * s);

    const ImVec2 lblTs = showLabel ? ImGui::CalcTextSize("Preamp") : ImVec2(0.0f, 0.0f);
    if (compact) ImGui::PushFont(nullptr, typo::kAxisTick);
    const ImVec2 unitTs = ImGui::CalcTextSize("dB");
    if (compact) ImGui::PopFont();
    const float capW = padX + lblTs.x + gap1 + boxW + gap2 + unitTs.x + padX;
    if (outWidth) *outWidth = capW;

    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    const ImVec2 p1(p0.x + capW, p0.y + capH);
    const float cy = p0.y + capH * 0.5f;
    const ImVec2 lblP0(p0.x, p0.y);
    const ImVec2 lblP1(p0.x + padX + lblTs.x + gap1 * 0.5f, p1.y);
    const ImVec2 boxP0(p0.x + padX + lblTs.x + gap1, cy - boxH * 0.5f);
    const ImVec2 boxP1(boxP0.x + boxW, boxP0.y + boxH);

    static InputActiveTracker preampActiveTracker;
    const int curFrame = ImGui::GetFrameCount();
    const ImGuiID inputId = ImGui::GetID("##pre_in");
    const bool wasActive = !dis && preampActiveTracker.wasActivePrevFrame(inputId, curFrame, resetEpoch);

    const bool winHov = ImGui::IsWindowHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem);
    const bool capHov = !dis && winHov && ImGui::IsMouseHoveringRect(p0, p1);
    const bool boxHov = !dis && winHov && ImGui::IsMouseHoveringRect(boxP0, boxP1);
    const bool lblHov = showLabel && !dis && winHov && ImGui::IsMouseHoveringRect(lblP0, lblP1);
    const bool nonZero = (std::abs(*val) >= 0.05f);

    ImDrawList* dl = ImGui::GetWindowDrawList();
    const bool showCyan = !dimmed && !dis;
    const ImU32 accent = (showCyan && nonZero) ? kColCyan : IM_COL32(126, 144, 174, 185);
    const ImU32 capBg = (wasActive || capHov) ? IM_COL32(22, 34, 52, 222) : IM_COL32(14, 20, 32, 185);
    const ImU32 capBd = wasActive ? kColCyan
                                  : (capHov ? (showCyan ? IM_COL32(38, 216, 246, 165) : IM_COL32(162, 180, 208, 155))
                                            : ((showCyan && nonZero) ? IM_COL32(38, 216, 246, 125) : kColHairlineMid));
    const float r = std::round(7.5f * s);
    dl->AddRectFilled(p0, p1, ApplyStyleAlpha(capBg), r);
    dl->AddRect(p0, p1, ApplyStyleAlpha(capBd), r, 0, wasActive ? 1.35f : 1.05f);

    if (wasActive) {
        dl->AddRectFilled(ImVec2(boxP0.x - std::round(1.5f * s), boxP0.y - std::round(1.5f * s)),
                          ImVec2(boxP1.x + std::round(1.5f * s), boxP1.y + std::round(1.5f * s)),
                          IM_COL32(38, 216, 246, 40), std::round(6.0f * s));
    }
    dl->AddRectFilled(boxP0, boxP1, ApplyStyleAlpha(IM_COL32(7, 11, 20, 242)), std::round(5.0f * s));
    const ImU32 boxBd = wasActive ? kColCyanBright
                                  : (boxHov ? (showCyan ? IM_COL32(38, 216, 246, 205) : IM_COL32(162, 180, 208, 165))
                                            : IM_COL32(120, 140, 172, dimmed ? 100 : 130));
    dl->AddRect(boxP0, boxP1, ApplyStyleAlpha(boxBd), std::round(5.0f * s), 0, wasActive ? 1.5f : 1.05f);
    dl->AddLine(ImVec2(boxP0.x + std::round(5.0f * s), boxP1.y - 1.0f),
                ImVec2(boxP1.x - std::round(5.0f * s), boxP1.y - 1.0f),
                ApplyStyleAlpha(wasActive ? kColCyanBright : ((accent & 0x00FFFFFFu) | ((dimmed ? 115u : 165u) << 24))),
                std::max(1.1f, 1.35f * s));

    if (showLabel) {
        dl->AddText(ImVec2(p0.x + padX, cy - lblTs.y * 0.5f),
                    ApplyStyleAlpha(lblHov ? kColTextPrimary : kColTextSecondary), "Preamp");
    }
    if (compact) ImGui::PushFont(nullptr, typo::kAxisTick);
    dl->AddText(ImVec2(boxP1.x + gap2, cy - unitTs.y * 0.5f),
                ApplyStyleAlpha(dimmed ? kColTextMuted : kColTextSecondary), "dB");
    if (compact) ImGui::PopFont();

    if (!wasActive) {
        FormatPreampText(*val, buf, bufSize);
    }

    ImGui::SetCursorScreenPos(boxP0);
    if (monoFont) ImGui::PushFont(monoFont, compact ? typo::kCaptionTight : typo::kBody);
    ImGui::PushStyleColor(ImGuiCol_FrameBg, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_FrameBgActive, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_Text,
                          wasActive ? ImVec4(0.96f, 0.98f, 1.0f, 1.0f)
                                    : (dimmed ? ImVec4(0.62f, 0.69f, 0.80f, 0.92f)
                                              : (nonZero ? ImVec4(0.30f, 0.92f, 1.0f, 1.0f) : ImVec4(0.96f, 0.98f, 1.0f, 1.0f))));
    ImGui::PushStyleColor(ImGuiCol_TextSelectedBg, ImVec4(0.15f, 0.85f, 0.96f, 0.35f));
    const float padV = std::max(1.0f, (boxH - ImGui::GetTextLineHeight()) * 0.5f);
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(std::round((compact ? 4.0f : 5.0f) * s), padV));
    ImGui::SetNextItemWidth(boxW);

    const ImGuiInputTextFlags flags = ImGuiInputTextFlags_AutoSelectAll |
                                      ImGuiInputTextFlags_EnterReturnsTrue |
                                      ImGuiInputTextFlags_CallbackCharFilter;
    const bool enterPressed = ImGui::InputText("##pre_in", buf, bufSize, flags, preampCharFilterCallback);
    const bool isActive = !dis && ImGui::IsItemActive();
    const bool isEdited = !dis && ImGui::IsItemEdited();
    const bool deactivatedAfterEdit = !dis && ImGui::IsItemDeactivatedAfterEdit();
    preampActiveTracker.record(inputId, isActive, curFrame, resetEpoch);

    static std::unordered_map<ImGuiID, bool> s_preampSessionEdited;
    if (!wasActive) {
        s_preampSessionEdited[inputId] = isEdited;
    } else if (isEdited) {
        s_preampSessionEdited[inputId] = true;
    }
    const bool sessionEdited = s_preampSessionEdited[inputId] || isEdited || deactivatedAfterEdit;
    if (!isActive) {
        s_preampSessionEdited[inputId] = false;
    }

    ImGui::PopStyleVar();
    ImGui::PopStyleColor(5);
    if (monoFont) ImGui::PopFont();

    bool changed = false;
    const bool escCancelled = ImGui::IsKeyPressed(ImGuiKey_Escape, false);
    if (!dis && wasActive && (enterPressed || deactivatedAfterEdit) && !escCancelled) {
        if (sessionEdited) {
            float nextVal = *val;
            if (ParsePreampInputText(buf, vMin, vMax, nextVal)) {
                if (std::abs(nextVal - *val) > 0.01f) {
                    *val = nextVal;
                    changed = true;
                }
            }
        }
        FormatPreampText(*val, buf, bufSize);
    } else if (!dis && escCancelled && wasActive) {
        FormatPreampText(*val, buf, bufSize);
    }

    // Double-click "Preamp" label (NOT inside text input!) resets cleanly to 0.0 dB
    if (lblHov && !isActive && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
        if (std::abs(*val) > 0.01f) {
            *val = 0.0f;
            FormatPreampText(0.0f, buf, bufSize);
            changed = true;
        }
    }

    // Mouse wheel +-0.5 dB stepping when hovered & inactive
    if (capHov && !isActive) {
        ImGui::SetItemKeyOwner(ImGuiKey_MouseWheelY);
        const float wheel = ImGui::GetIO().MouseWheel;
        if (std::abs(wheel) > 0.01f) {
            if (!(blockWheelDown && wheel < 0.0f)) {
                float nextVal = std::clamp(*val + (wheel > 0.0f ? 0.5f : -0.5f), vMin, vMax);
                nextVal = std::round(nextVal * 10.0f) * 0.1f;
                if (std::abs(nextVal) < 0.05f) nextVal = 0.0f;
                if (std::abs(nextVal - *val) > 0.01f) {
                    *val = nextVal;
                    FormatPreampText(*val, buf, bufSize);
                    changed = true;
                }
            }
        }
    }

    // Advance layout cursor cleanly past full capsule rectangle
    ImGui::SetCursorScreenPos(p0);
    ImGui::Dummy(ImVec2(capW, capH));

    if (outIsActive) *outIsActive = isActive;
    if (outWasEdited) *outWasEdited = sessionEdited;
    ImGui::PopID();
    return changed;
}

bool ParseInlineFloatText(const char* buf, float vMin, float vMax, int decimals,
                          bool allowKiloSuffix, float& outClamped) noexcept {
    if (!buf || !*buf) return false;
    const char* s = buf;
    while (*s == ' ' || *s == '\t') ++s;
    if (!*s) return false;
    char* endPtr = nullptr;
    float parsed = std::strtof(s, &endPtr);
    if (endPtr == s || !std::isfinite(parsed)) return false;
    if (allowKiloSuffix && (*endPtr == 'k' || *endPtr == 'K')) {
        parsed *= 1000.0f;
        ++endPtr;
    }
    while (*endPtr == ' ' || *endPtr == '\t') ++endPtr;
    if (*endPtr != '\0') return false;
    float clamped = std::clamp(parsed, vMin, vMax);
    const float scale = (decimals <= 0) ? 1.0f : ((decimals == 1) ? 10.0f : 100.0f);
    clamped = std::round(clamped * scale) / scale;
    if (std::abs(clamped) < (0.5f / scale)) clamped = 0.0f;
    outClamped = clamped;
    return true;
}

void FormatInlineFloatText(float val, int decimals, bool showPlusSign, char* buf, size_t bufSize) noexcept {
    if (!buf || bufSize == 0) return;
    const float scale = (decimals <= 0) ? 1.0f : ((decimals == 1) ? 10.0f : 100.0f);
    float v = std::isfinite(val) ? (std::round(val * scale) / scale) : 0.0f;
    if (std::abs(v) < (0.5f / scale)) v = 0.0f;
    if (decimals <= 0) {
        std::snprintf(buf, bufSize, "%.0f", v);
    } else if (decimals == 1) {
        if (v == 0.0f) std::snprintf(buf, bufSize, "0.0");
        else std::snprintf(buf, bufSize, showPlusSign ? "%+.1f" : "%.1f", v);
    } else {
        std::snprintf(buf, bufSize, showPlusSign ? "%+.2f" : "%.2f", v);
    }
}

bool DolbyInlineFloatBox(const char* id, const char* label, const char* unit,
                         float* val, float vMin, float vMax, float defaultVal,
                         int decimals, bool showPlusSign, bool allowKiloSuffix,
                         float wheelStep, float wheelMul, float boxW,
                         char* buf, size_t bufSize, int resetEpoch,
                         ImFont* monoFont, float s,
                         bool* outIsActive, float* outTotalWidth,
                         ImU32 accentCol) {
    ImGui::PushID(id);
    const bool dis = IsDisabledStyle();
    const float rowH = std::round(34.0f * s);
    const float boxH = std::round(30.0f * s);
    const float gap1 = (label && *label) ? std::round(5.0f * s) : 0.0f;
    const float gap2 = (unit && *unit) ? std::round(4.0f * s) : 0.0f;
    const ImVec2 lblTs = (label && *label) ? ImGui::CalcTextSize(label) : ImVec2(0, 0);
    const ImVec2 unitTs = (unit && *unit) ? ImGui::CalcTextSize(unit) : ImVec2(0, 0);
    const float totalW = lblTs.x + gap1 + boxW + gap2 + unitTs.x;
    if (outTotalWidth) *outTotalWidth = totalW;

    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    const ImVec2 p1(p0.x + totalW, p0.y + rowH);
    const float cy = p0.y + rowH * 0.5f;
    const ImVec2 lblP0(p0.x, p0.y);
    const ImVec2 lblP1(p0.x + lblTs.x + gap1 * 0.5f, p1.y);
    const ImVec2 boxP0(p0.x + lblTs.x + gap1, cy - boxH * 0.5f);
    const ImVec2 boxP1(boxP0.x + boxW, boxP0.y + boxH);

    static InputActiveTracker inlineActiveTracker;
    const int curFrame = ImGui::GetFrameCount();
    const ImGuiID inputId = ImGui::GetID("##if_in");
    const bool wasActive = !dis && inlineActiveTracker.wasActivePrevFrame(inputId, curFrame, resetEpoch);

    const bool winHov = ImGui::IsWindowHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem);
    const bool allHov = !dis && winHov && ImGui::IsMouseHoveringRect(p0, p1);
    const bool boxHov = !dis && winHov && ImGui::IsMouseHoveringRect(boxP0, boxP1);
    const bool lblHov = !dis && winHov && (lblTs.x > 0.0f) && ImGui::IsMouseHoveringRect(lblP0, lblP1);

    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImU32 accentBright = (accentCol == kColCyan) ? kColCyanBright : accentCol;
    if (wasActive) {
        dl->AddRectFilled(ImVec2(boxP0.x - std::round(1.5f * s), boxP0.y - std::round(1.5f * s)),
                          ImVec2(boxP1.x + std::round(1.5f * s), boxP1.y + std::round(1.5f * s)),
                          (accentCol & 0x00FFFFFFu) | (38u << 24), std::round(6.5f * s));
    }
    dl->AddRectFilled(boxP0, boxP1, ApplyStyleAlpha(IM_COL32(8, 12, 22, 244)), std::round(6.0f * s));
    const ImU32 boxBd = wasActive ? accentBright
                                  : (boxHov ? ((accentCol & 0x00FFFFFFu) | (200u << 24)) : IM_COL32(130, 156, 194, 130));
    dl->AddRect(boxP0, boxP1, ApplyStyleAlpha(boxBd), std::round(6.0f * s), 0, wasActive ? 1.5f : 1.05f);
    dl->AddLine(ImVec2(boxP0.x + std::round(5.0f * s), boxP1.y - 1.0f),
                ImVec2(boxP1.x - std::round(5.0f * s), boxP1.y - 1.0f),
                ApplyStyleAlpha(wasActive ? accentBright : ((accentCol & 0x00FFFFFFu) | (145u << 24))),
                std::max(1.1f, 1.3f * s));

    if (lblTs.x > 0.0f) {
        dl->AddText(ImVec2(p0.x, cy - lblTs.y * 0.5f),
                    ApplyStyleAlpha(lblHov ? kColTextPrimary : kColTextSecondary), label);
    }
    if (unitTs.x > 0.0f) {
        dl->AddText(ImVec2(boxP1.x + gap2, cy - unitTs.y * 0.5f), ApplyStyleAlpha(kColTextMuted), unit);
    }

    if (!wasActive) {
        FormatInlineFloatText(*val, decimals, showPlusSign, buf, bufSize);
    }

    ImGui::SetCursorScreenPos(boxP0);
    if (monoFont) ImGui::PushFont(monoFont, typo::kBody);
    ImGui::PushStyleColor(ImGuiCol_FrameBg, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_FrameBgActive, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.96f, 0.98f, 1.0f, 1.0f));
    ImVec4 selBg = ImGui::ColorConvertU32ToFloat4(accentCol);
    selBg.w = 0.35f;
    ImGui::PushStyleColor(ImGuiCol_TextSelectedBg, selBg);
    const float padV = std::max(1.0f, (boxH - ImGui::GetTextLineHeight()) * 0.5f);
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(std::round(5.0f * s), padV));
    ImGui::SetNextItemWidth(boxW);

    InlineFilterFlags fFlags{ vMin < 0.0f, allowKiloSuffix };
    const ImGuiInputTextFlags flags = ImGuiInputTextFlags_AutoSelectAll |
                                      ImGuiInputTextFlags_EnterReturnsTrue |
                                      ImGuiInputTextFlags_CallbackCharFilter;
    const bool enterPressed = ImGui::InputText("##if_in", buf, bufSize, flags,
                                               inlineFloatCharFilterCallback, &fFlags);
    const bool isActive = !dis && ImGui::IsItemActive();
    const bool deactivatedAfterEdit = !dis && ImGui::IsItemDeactivatedAfterEdit();
    inlineActiveTracker.record(inputId, isActive, curFrame, resetEpoch);

    ImGui::PopStyleVar();
    ImGui::PopStyleColor(5);
    if (monoFont) ImGui::PopFont();

    bool changed = false;
    const bool escCancelled = ImGui::IsKeyPressed(ImGuiKey_Escape, false);
    if (!dis && (enterPressed || deactivatedAfterEdit) && !escCancelled) {
        float nextVal = *val;
        if (ParseInlineFloatText(buf, vMin, vMax, decimals, allowKiloSuffix, nextVal)) {
            if (std::abs(nextVal - *val) > 1e-4f) {
                *val = nextVal;
                changed = true;
            }
        }
        FormatInlineFloatText(*val, decimals, showPlusSign, buf, bufSize);
    } else if (!dis && escCancelled && wasActive) {
        FormatInlineFloatText(*val, decimals, showPlusSign, buf, bufSize);
    }

    if (lblHov && !isActive && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
        if (std::abs(*val - defaultVal) > 1e-4f) {
            *val = defaultVal;
            FormatInlineFloatText(*val, decimals, showPlusSign, buf, bufSize);
            changed = true;
        }
    }

    if (allHov && !isActive && (wheelStep > 0.0f || wheelMul > 1.001f)) {
        ImGui::SetItemKeyOwner(ImGuiKey_MouseWheelY);
        const float wheel = ImGui::GetIO().MouseWheel;
        if (std::abs(wheel) > 0.01f) {
            float nextVal = *val;
            if (wheelMul > 1.001f) {
                nextVal = (wheel > 0.0f) ? (*val * wheelMul) : (*val / wheelMul);
            } else {
                nextVal = *val + ((wheel > 0.0f) ? wheelStep : -wheelStep);
            }
            nextVal = std::clamp(nextVal, vMin, vMax);
            const float scale = (decimals <= 0) ? 1.0f : ((decimals == 1) ? 10.0f : 100.0f);
            nextVal = std::round(nextVal * scale) / scale;
            if (std::abs(nextVal) < (0.5f / scale)) nextVal = 0.0f;
            if (std::abs(nextVal - *val) > 1e-4f) {
                *val = nextVal;
                FormatInlineFloatText(*val, decimals, showPlusSign, buf, bufSize);
                changed = true;
            }
        }
    }

    ImGui::SetCursorScreenPos(p0);
    ImGui::Dummy(ImVec2(totalW, rowH));
    if (outIsActive) *outIsActive = isActive;
    ImGui::PopID();
    return changed;
}

bool DolbySidebarItem(const char* id, VectorIcon icon, const char* label, bool selected,
                      float width, float height, float s) {
    ImGui::PushID(id);
    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    const bool clicked = ImGui::InvisibleButton("##sb", ImVec2(width, height));
    const bool dis = IsDisabledStyle();
    const bool hov = !dis && ImGui::IsItemHovered();

    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 p1(p0.x + width, p0.y + height);
    if (selected) {
        dl->AddRectFilled(p0, p1, ApplyStyleAlpha(kColCyanSoft), std::round(6.0f * s));
        dl->AddRectFilled(p0, ImVec2(p0.x + std::round(3.5f * s), p1.y), ApplyStyleAlpha(kColCyan), 1.5f);
    } else if (hov) {
        dl->AddRectFilled(p0, p1, ApplyStyleAlpha(IM_COL32(255, 255, 255, 14)), std::round(6.0f * s));
    }

    const float cy = p0.y + height * 0.5f;
    if (selected) {
        DrawVectorIcon(dl, VectorIcon::Check, ImVec2(p0.x + std::round(15.0f * s), cy), 5.6f * s,
                       ApplyStyleAlpha(kColCyan), s);
    }
    const ImU32 iconCol = ApplyStyleAlpha(selected ? kColCyanBright : (hov ? kColTextPrimary : kColTextSecondary));
    DrawVectorIcon(dl, icon, ImVec2(p0.x + std::round(36.0f * s), cy), 8.6f * s, iconCol, s);

    const ImVec2 ts = ImGui::CalcTextSize(label);
    dl->AddText(ImVec2(p0.x + std::round(56.0f * s), cy - ts.y * 0.5f),
                ApplyStyleAlpha(selected ? kColTextPrimary : (hov ? kColTextPrimary : kColTextSecondary)), label);

    ImGui::PopID();
    return clicked;
}

bool DolbyNavTab(const char* label, bool active, float height, float s) {
    const ImVec2 ts = ImGui::CalcTextSize(label);
    const float w = ts.x + std::round(20.0f * s);
    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    const bool clicked = ImGui::InvisibleButton(label, ImVec2(w, height));
    const bool dis = IsDisabledStyle();
    const bool hov = !dis && ImGui::IsItemHovered();

    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddText(ImVec2(p0.x + (w - ts.x) * 0.5f, p0.y + (height - ts.y) * 0.5f - std::round(1.0f * s)),
                ApplyStyleAlpha(active ? kColTextPrimary : (hov ? kColTextPrimary : kColTextSecondary)), label);
    if (active) {
        const float lineY = p0.y + height - std::round(3.0f * s);
        dl->AddRectFilled(ImVec2(p0.x + std::round(6.0f * s), lineY - std::round(1.5f * s)),
                          ImVec2(p0.x + w - std::round(6.0f * s), lineY + std::round(1.5f * s)),
                          ApplyStyleAlpha(kColCyan), 1.5f);
    }
    return clicked;
}

void DrawStatusPill(ImDrawList* dl, ImVec2 pos, const char* text, ImU32 accentCol, float s, float* outWidth) {
    const ImVec2 ts = ImGui::CalcTextSize(text);
    const float padX = std::round(11.0f * s);
    const float padY = std::round(3.5f * s);
    const float w = ts.x + 2.0f * padX;
    const float h = ts.y + 2.0f * padY;
    const ImU32 bg = (accentCol & 0x00FFFFFFu) | (34u << 24);
    const ImU32 bd = (accentCol & 0x00FFFFFFu) | (155u << 24);
    dl->AddRectFilled(pos, ImVec2(pos.x + w, pos.y + h), bg, h * 0.5f);
    dl->AddRect(pos, ImVec2(pos.x + w, pos.y + h), bd, h * 0.5f, 0, 1.0f);
    dl->AddText(ImVec2(pos.x + padX, pos.y + padY), accentCol, text);
    if (outWidth) *outWidth = w;
}

void DolbyTooltip(const char* text, float s, float maxWidth) {
    if (!text || !*text) return;
    g_tooltipRenderedThisFrame = true;

    // Smooth ~100ms ease-in animation whenever a tooltip newly appears
    static float sTipAlpha = 0.0f;
    static int sLastTipFrame = -10;
    const int curFrame = ImGui::GetFrameCount();
    if (curFrame - sLastTipFrame > 1) {
        sTipAlpha = 0.14f;
    } else if (curFrame != sLastTipFrame) {
        sTipAlpha = std::min(1.0f, sTipAlpha + std::clamp(ImGui::GetIO().DeltaTime, 0.001f, 0.05f) * 10.5f);
    }
    sLastTipFrame = curFrame;
    if (sTipAlpha < 0.999f) {
        g_anyWidgetAnimating = true;
    }

    // Split text into lines so multi-line tooltips get clear title/body & bullet hierarchy
    std::vector<std::string> lines;
    {
        const char* p = text;
        while (*p) {
            const char* nl = std::strchr(p, '\n');
            if (nl) {
                lines.emplace_back(p, static_cast<size_t>(nl - p));
                p = nl + 1;
            } else {
                lines.emplace_back(p);
                break;
            }
        }
    }
    if (lines.empty()) return;

    const float padX = std::round(12.0f * s);
    const float padY = std::round(7.0f * s);
    const float shadowPadX = std::round(9.0f * s);
    const float shadowPadY = std::round(9.0f * s);
    const float wrapW = std::round(maxWidth * s);

    ImGui::PushStyleVar(ImGuiStyleVar_Alpha, sTipAlpha);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(padX + shadowPadX, padY + shadowPadY));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(std::round(6.0f * s), std::round(5.0f * s)));
    ImGui::PushStyleColor(ImGuiCol_PopupBg, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
    ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));

    if (ImGui::BeginTooltip()) {
        ImDrawList* dl = ImGui::GetWindowDrawList();
        ImFont* regularFont = (ImGui::GetIO().Fonts && ImGui::GetIO().Fonts->Fonts.Size > 0)
                                  ? ImGui::GetIO().Fonts->Fonts[0]
                                  : nullptr;
        const bool multiLine = (lines.size() > 1);
        const float groupStartX = ImGui::GetCursorPosX();

        dl->ChannelsSplit(2);
        dl->ChannelsSetCurrent(1);  // Foreground channel: text & bullets

        ImGui::BeginGroup();
        for (size_t i = 0; i < lines.size(); ++i) {
            const std::string& line = lines[i];
            if (line.empty()) {
                ImGui::Dummy(ImVec2(0.0f, std::round(2.0f * s)));
                continue;
            }

            // Detect UTF-8 bullet prefix "• " (\xE2\x80\xA2 )
            const bool isBullet = (line.size() >= 4 &&
                                   static_cast<unsigned char>(line[0]) == 0xE2 &&
                                   static_cast<unsigned char>(line[1]) == 0x80 &&
                                   static_cast<unsigned char>(line[2]) == 0xA2 &&
                                   line[3] == ' ');
            if (isBullet) {
                const float indent = std::round(14.0f * s);
                ImGui::PushFont(regularFont, typo::kCaption);
                const float lineH = ImGui::GetTextLineHeight();
                const ImVec2 dotBase = ImGui::GetCursorScreenPos();
                dl->AddCircleFilled(ImVec2(dotBase.x + std::round(4.5f * s), dotBase.y + lineH * 0.52f),
                                    std::round(2.5f * s), ApplyStyleAlpha(kColCyan), 12);
                ImGui::SetCursorPosX(groupStartX + indent);
                DrawWrappedTextUtf8(line.c_str() + 4, std::max(40.0f, wrapW - indent),
                                    ImVec4(0.84f, 0.90f, 0.97f, 0.98f), std::round(2.0f * s));
                ImGui::PopFont();
            } else {
                const bool isHeader = multiLine && (i == 0);
                const float fSize = isHeader ? typo::kAction : (multiLine ? typo::kCaption : typo::kBody);
                const ImVec4 tCol = isHeader ? ImVec4(0.97f, 0.98f, 1.00f, 1.00f)
                                             : (multiLine ? ImVec4(0.75f, 0.82f, 0.92f, 0.98f)
                                                          : ImVec4(0.93f, 0.96f, 1.00f, 1.00f));
                ImGui::PushFont(regularFont, fSize);
                ImGui::SetCursorPosX(groupStartX);
                DrawWrappedTextUtf8(line.c_str(), wrapW, tCol, std::round(2.0f * s));
                ImGui::PopFont();
            }
        }
        ImGui::EndGroup();

        // Exact frame-1 measured card bounds (zero 1-frame size glitch!)
        const ImVec2 cMin = ImGui::GetItemRectMin();
        const ImVec2 cMax = ImGui::GetItemRectMax();
        const ImVec2 cardP0(std::floor(cMin.x - padX), std::floor(cMin.y - padY));
        const ImVec2 cardP1(std::ceil(cMax.x + padX), std::ceil(cMax.y + padY));
        const float r = std::round(10.0f * s);

        dl->ChannelsSetCurrent(0);  // Background channel: soft elevation shadow + frosted obsidian card

        // 1) Multi-layer soft downward elevation shadow
        const float shOffY = std::round(2.5f * s);
        const float shSpr[4] = { 7.5f * s, 5.2f * s, 3.0f * s, 1.4f * s };
        const ImU32 shAlp[4] = { 12u, 22u, 36u, 56u };
        for (int k = 0; k < 4; ++k) {
            dl->AddRectFilled(ImVec2(cardP0.x - shSpr[k], cardP0.y - shSpr[k] * 0.55f + shOffY),
                              ImVec2(cardP1.x + shSpr[k], cardP1.y + shSpr[k] + shOffY),
                              ApplyStyleAlpha(IM_COL32(2, 5, 14, shAlp[k])), r + shSpr[k] * 0.5f);
        }

        // 2) Deep frosted obsidian glass fill + subtle cool top glaze
        dl->AddRectFilled(cardP0, cardP1, ApplyStyleAlpha(IM_COL32(14, 21, 36, 246)), r);
        const float glazeH = std::min((cardP1.y - cardP0.y) * 0.45f, std::round(26.0f * s));
        dl->AddRectFilled(cardP0, ImVec2(cardP1.x, cardP0.y + glazeH),
                          ApplyStyleAlpha(IM_COL32(42, 174, 228, 18)), r, ImDrawFlags_RoundCornersTop);

        // 3) Luminous glass rim + crisp top specular hairline
        dl->AddRect(cardP0, cardP1, ApplyStyleAlpha(IM_COL32(92, 198, 236, 132)), r, 0, 1.15f);
        dl->AddLine(ImVec2(cardP0.x + r, cardP0.y + 1.0f), ImVec2(cardP1.x - r, cardP0.y + 1.0f),
                    ApplyStyleAlpha(IM_COL32(196, 240, 255, 62)), 1.0f);

        // 4) Signature cyan left accent pill rail
        const float railPad = std::min((cardP1.y - cardP0.y) * 0.22f, std::round(8.0f * s));
        dl->AddRectFilled(ImVec2(cardP0.x, cardP0.y + railPad),
                          ImVec2(cardP0.x + std::round(2.8f * s), cardP1.y - railPad),
                          ApplyStyleAlpha(IM_COL32(38, 216, 246, 224)), 1.5f);

        dl->ChannelsMerge();
        ImGui::EndTooltip();
    }

    ImGui::PopStyleColor(2);
    ImGui::PopStyleVar(5);
}

void DolbyTooltipFmt(float s, const char* fmt, ...) {
    char buf[1024];
    va_list args;
    va_start(args, fmt);
    std::vsnprintf(buf, sizeof(buf), fmt, args);
    va_end(args);
    DolbyTooltip(buf, s);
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

namespace {

inline const char* decodeUtf8Cp(const char* p, const char* end, uint32_t& cp) noexcept {
    if (p >= end) { cp = 0; return end; }
    const unsigned char c0 = static_cast<unsigned char>(*p);
    if (c0 < 0x80u) { cp = c0; return p + 1; }
    if ((c0 & 0xE0u) == 0xC0u && p + 1 < end) {
        cp = ((c0 & 0x1Fu) << 6) | (static_cast<unsigned char>(p[1]) & 0x3Fu);
        return p + 2;
    }
    if ((c0 & 0xF0u) == 0xE0u && p + 2 < end) {
        cp = ((c0 & 0x0Fu) << 12) |
             ((static_cast<unsigned char>(p[1]) & 0x3Fu) << 6) |
             (static_cast<unsigned char>(p[2]) & 0x3Fu);
        return p + 3;
    }
    if ((c0 & 0xF8u) == 0xF0u && p + 3 < end) {
        cp = ((c0 & 0x07u) << 18) |
             ((static_cast<unsigned char>(p[1]) & 0x3Fu) << 12) |
             ((static_cast<unsigned char>(p[2]) & 0x3Fu) << 6) |
             (static_cast<unsigned char>(p[3]) & 0x3Fu);
        return p + 4;
    }
    cp = c0;
    return p + 1;
}

inline bool isNoLineStartPunct(uint32_t cp) noexcept {
    switch (cp) {
        case ',': case '.': case ';': case ':': case '!': case '?':
        case ')': case ']': case '}': case '%':
        case 0x00B7u:  // ·
        case 0x2019u:  // ’
        case 0x201Du:  // ”
        case 0x3001u:  // 、
        case 0x3002u:  // 。
        case 0x300Bu:  // 》
        case 0x300Du:  // 」
        case 0x300Fu:  // 』
        case 0x3011u:  // 】
        case 0xFF01u:  // ！
        case 0xFF09u:  // ）
        case 0xFF0Cu:  // ，
        case 0xFF1Au:  // ：
        case 0xFF1Bu:  // ；
        case 0xFF1Fu:  // ？
            return true;
        default:
            return false;
    }
}

inline bool isNoLineEndPunct(uint32_t cp) noexcept {
    switch (cp) {
        case '(': case '[': case '{':
        case 0x2018u:  // ‘
        case 0x201Cu:  // “
        case 0x300Au:  // 《
        case 0x300Cu:  // 「
        case 0x300Eu:  // 『
        case 0x3010u:  // 【
        case 0xFF08u:  // （
            return true;
        default:
            return false;
    }
}

inline bool isAsciiWordChar(uint32_t cp) noexcept {
    return (cp >= '0' && cp <= '9') ||
           (cp >= 'A' && cp <= 'Z') ||
           (cp >= 'a' && cp <= 'z') ||
           cp == '-' || cp == '_' || cp == '.' || cp == '+' || cp == '/';
}

}  // namespace

float DrawWrappedTextUtf8(const char* text, float maxWidth, ImVec4 color, float lineGap) {
    const float lineH = ImGui::GetTextLineHeight();
    if (!text || !*text) {
        ImGui::Dummy(ImVec2(1.0f, lineH));
        return lineH;
    }
    const float limitW = std::max(24.0f, maxWidth);
    const char* const strEnd = text + std::strlen(text);

    struct Span { const char* b; const char* e; bool isSpace; };
    std::vector<std::string> wrappedLines;
    std::vector<Span> tokens;

    const char* p = text;
    while (p <= strEnd) {
        const char* nl = p;
        while (nl < strEnd && *nl != '\n') ++nl;

        tokens.clear();
        const char* q = p;
        while (q < nl) {
            uint32_t cp = 0;
            const char* nxt = decodeUtf8Cp(q, nl, cp);
            if (cp == ' ' || cp == '\t') {
                const char* sb = q;
                while (nxt < nl) {
                    uint32_t cp2 = 0;
                    const char* n2 = decodeUtf8Cp(nxt, nl, cp2);
                    if (cp2 != ' ' && cp2 != '\t') break;
                    nxt = n2;
                }
                tokens.push_back({ sb, nxt, true });
                q = nxt;
                continue;
            }

            const char* tb = q;
            // Absorb leading opening brackets/quotes so they never dangle at end of line
            while (q < nl) {
                uint32_t cOpening = 0;
                const char* nOpening = decodeUtf8Cp(q, nl, cOpening);
                if (!isNoLineEndPunct(cOpening)) break;
                q = nOpening;
            }
            if (q < nl) {
                uint32_t cBody = 0;
                const char* nBody = decodeUtf8Cp(q, nl, cBody);
                if (isAsciiWordChar(cBody)) {
                    q = nBody;
                    while (q < nl) {
                        uint32_t cW = 0;
                        const char* nW = decodeUtf8Cp(q, nl, cW);
                        if (!isAsciiWordChar(cW)) break;
                        q = nW;
                    }
                } else {
                    q = nBody;
                }
            }
            // Absorb trailing closing/stop punctuation so it never starts a wrapped line
            while (q < nl) {
                uint32_t cClose = 0;
                const char* nClose = decodeUtf8Cp(q, nl, cClose);
                if (!isNoLineStartPunct(cClose)) break;
                q = nClose;
            }
            tokens.push_back({ tb, q, false });
        }

        if (tokens.empty()) {
            wrappedLines.emplace_back();
        } else {
            std::string cur;
            for (const auto& tk : tokens) {
                if (cur.empty() && tk.isSpace) continue;
                std::string cand = cur;
                cand.append(tk.b, static_cast<size_t>(tk.e - tk.b));
                if (!cur.empty() && !tk.isSpace &&
                    ImGui::CalcTextSize(cand.c_str(), cand.c_str() + cand.size()).x > limitW) {
                    while (!cur.empty() && (cur.back() == ' ' || cur.back() == '\t')) cur.pop_back();
                    wrappedLines.push_back(std::move(cur));
                    cur.assign(tk.b, static_cast<size_t>(tk.e - tk.b));
                } else {
                    cur = std::move(cand);
                }
            }
            while (!cur.empty() && (cur.back() == ' ' || cur.back() == '\t')) cur.pop_back();
            wrappedLines.push_back(std::move(cur));
        }

        if (nl >= strEnd) break;
        p = nl + 1;
    }

    const ImVec2 startScr = ImGui::GetCursorScreenPos();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImU32 colU32 = ApplyStyleAlpha(ImGui::ColorConvertFloat4ToU32(color));
    const float stepY = lineH + lineGap;
    float maxDrawnW = 1.0f;
    for (size_t i = 0; i < wrappedLines.size(); ++i) {
        const auto& ln = wrappedLines[i];
        if (!ln.empty()) {
            const float w = ImGui::CalcTextSize(ln.c_str(), ln.c_str() + ln.size()).x;
            if (w > maxDrawnW) maxDrawnW = w;
            dl->AddText(ImVec2(startScr.x, startScr.y + static_cast<float>(i) * stepY),
                        colU32, ln.c_str(), ln.c_str() + ln.size());
        }
    }
    const float totalH = wrappedLines.empty()
                             ? lineH
                             : (static_cast<float>(wrappedLines.size()) * lineH +
                                static_cast<float>(wrappedLines.size() - 1) * lineGap);
    ImGui::Dummy(ImVec2(maxDrawnW, totalH));
    return totalH;
}

bool DolbyEqPresetTile(const char* id, const char* label, const float* curveDb, int curvePts,
                       bool selected, bool dimmed, float width, float height, float s,
                       ImU32 accentCol) {
    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    const ImVec2 sz(width, height);
    const bool clicked = ImGui::InvisibleButton(id, sz);
    const bool hov = ImGui::IsItemHovered();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 p1(p0.x + sz.x, p0.y + sz.y);
    const float r = std::round(8.0f * s);

    const ImU32 accRgb = accentCol & 0x00FFFFFFu;
    const ImU32 bg = selected ? (accRgb | (hov ? (52u << 24) : (38u << 24)))
                              : (hov ? IM_COL32(255, 255, 255, 22) : IM_COL32(14, 21, 35, dimmed ? 120 : 175));
    const ImU32 bd = selected ? accentCol
                              : (hov ? IM_COL32(148, 178, 218, 150) : kColHairlineMid);

    dl->AddRectFilled(p0, p1, ApplyStyleAlpha(bg), r);
    dl->AddRect(p0, p1, ApplyStyleAlpha(bd), r, 0, selected ? 1.45f : 1.0f);
    if (selected) {
        // Subtle luminous top accent bar inside selected Dolby tile
        dl->AddRectFilled(ImVec2(p0.x + std::round(10.0f * s), p0.y + 1.0f),
                          ImVec2(p1.x - std::round(10.0f * s), p0.y + std::round(3.0f * s)),
                          ApplyStyleAlpha(accentCol), 1.5f);
    }

    const float padX = std::round(4.0f * s);
    const float maxTxtW = std::max(16.0f, width - padX * 2.0f);
    const std::string disp = TruncateUtf8ToWidth(label ? label : "", maxTxtW);
    const ImVec2 ts = ImGui::CalcTextSize(disp.c_str());

    if (curveDb && curvePts >= 2 && height >= std::round(42.0f * s)) {
        // Upper zone: sleek glowing vector EQ mini-curve silhouette
        const float plotPadX = std::round(9.0f * s);
        const float plotTop  = p0.y + std::round(6.5f * s);
        const float plotBot  = p1.y - ts.y - std::round(6.5f * s);
        const float plotMidY = 0.5f * (plotTop + plotBot);
        const float plotHalfH = std::max(3.5f * s, (plotBot - plotTop) * 0.44f);
        const float plotW = std::max(10.0f, width - plotPadX * 2.0f);

        // Faint 0 dB center reference line
        dl->AddLine(ImVec2(p0.x + plotPadX, plotMidY), ImVec2(p1.x - plotPadX, plotMidY),
                    ApplyStyleAlpha(IM_COL32(255, 255, 255, selected ? 42 : 24)), 1.0f);

        constexpr int kMaxPts = 32;
        const int n = std::min(curvePts, kMaxPts);
        ImVec2 pts[kMaxPts];
        for (int i = 0; i < n; ++i) {
            const float u = static_cast<float>(i) / static_cast<float>(n - 1);
            const float db = std::clamp(curveDb[i], -5.5f, 5.5f);
            pts[i] = ImVec2(p0.x + plotPadX + u * plotW,
                            plotMidY - (db / 5.5f) * plotHalfH);
        }
        const ImU32 lineCol = selected ? accentCol
                                       : (hov ? IM_COL32(160, 212, 240, 210)
                                              : IM_COL32(118, 146, 184, dimmed ? 115 : 175));
        if (selected) {
            dl->AddPolyline(pts, n, ApplyStyleAlpha(accRgb | (60u << 24)), 0, std::max(2.6f, 3.2f * s));
        }
        dl->AddPolyline(pts, n, ApplyStyleAlpha(lineCol), 0, std::max(1.3f, 1.55f * s));

        // Lower centered title
        const float txtY = p1.y - ts.y - std::round(4.5f * s);
        const ImU32 txtCol = selected ? kColTextPrimary
                                      : (dimmed ? kColTextMuted : (hov ? kColTextPrimary : kColTextSecondary));
        dl->AddText(ImVec2(p0.x + (width - ts.x) * 0.5f, txtY), ApplyStyleAlpha(txtCol), disp.c_str());
    } else {
        // Compact centered single-line tile (for Custom user slots)
        const ImU32 txtCol = selected ? kColCyanBright
                                      : (dimmed ? kColTextMuted : (hov ? kColTextPrimary : kColTextSecondary));
        dl->AddText(ImVec2(p0.x + (width - ts.x) * 0.5f, p0.y + (height - ts.y) * 0.5f),
                    ApplyStyleAlpha(txtCol), disp.c_str());
    }

    return clicked;
}

}  // namespace spatial::ui
