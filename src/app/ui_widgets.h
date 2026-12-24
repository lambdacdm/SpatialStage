#pragma once

#include <string>
#include "imgui.h"

namespace spatial::ui {

// Obsidian Aurora Palette Tokens (Dolby Access serenity x APL Virtuoso dark studio precision)
constexpr ImU32 kColGlassBg       = IM_COL32(18, 23, 36, 178);
constexpr ImU32 kColGlassBgStrong = IM_COL32(22, 28, 44, 215);
constexpr ImU32 kColGlassHover    = IM_COL32(32, 42, 64, 210);
constexpr ImU32 kColHairline      = IM_COL32(255, 255, 255, 24);
constexpr ImU32 kColHairlineMid   = IM_COL32(255, 255, 255, 42);
constexpr ImU32 kColCyan          = IM_COL32(38, 216, 246, 255);
constexpr ImU32 kColCyanBright    = IM_COL32(100, 232, 255, 255);
constexpr ImU32 kColCyanSoft      = IM_COL32(38, 216, 246, 36);
constexpr ImU32 kColGreen         = IM_COL32(52, 211, 153, 255);
constexpr ImU32 kColAmber         = IM_COL32(251, 191, 36, 255);
constexpr ImU32 kColRed           = IM_COL32(248, 113, 113, 255);
constexpr ImU32 kColTextPrimary   = IM_COL32(244, 247, 254, 255);
constexpr ImU32 kColTextSecondary = IM_COL32(168, 180, 202, 255);
constexpr ImU32 kColTextMuted     = IM_COL32(114, 128, 154, 255);

enum class VectorIcon {
    Logo,
    Headphones,
    HomeTheater,
    WideStage,
    MusicNote,
    Orbit360,
    FilmClapper,
    Gamepad,
    Sliders,
    MoreDots,
    Gear,
    Check,
    ChevronRight,
    Shield,
    GlobalGlobe,
    CloseX
};

// Multi-stop dark twilight-aurora ambient canvas (0 custom shader cost!)
void DrawAuroraBackground(ImDrawList* dl, ImVec2 p0, ImVec2 size);

// Crisp anti-aliased vector icon (eliminates all missing-glyph `?` / emoji tofu!)
void DrawVectorIcon(ImDrawList* dl, VectorIcon icon, ImVec2 center, float radius, ImU32 col, float s);

// Dolby Access signature capsule pill toggle switch ([● 开] / [○ 关])
bool DolbyToggle(const char* id, bool* v, const char* txtOn, const char* txtOff, float s);

// Dolby Access ultra-thin vertical EQ slider with hollow ring + solid center dot handle (◎)
bool DolbyVSlider(const char* id, ImVec2 size, float* v, float vMin, float vMax, float defaultVal, float s);

// Sleek thin glowing-track horizontal slider with ◎ ring handle & double-click reset
bool DolbyHSlider(const char* id, float width, float* v, float vMin, float vMax, float defaultVal, float s);

// Translucent glass segmented pill selector
bool DolbySegmented(const char* id, const char* const* labels, int count, int* selected,
                    float totalWidth, float height, float s);

// Clean minimalist outline button (matches Dolby Access "默认" button)
bool DolbyOutlineButton(const char* label, ImVec2 size, float s, bool highlighted = false);

// Dolby Access left sidebar preset item (cyan left rail + checkmark + vector icon + wash)
bool DolbySidebarItem(const char* id, VectorIcon icon, const char* label, bool selected,
                      float width, float height, float s);

// Top-bar Dolby underline navigation tab ("空间声场", "均衡器", "应用与全局", "高级调音")
bool DolbyNavTab(const char* label, bool active, float height, float s);

// Compact rounded status pill badge (e.g. "3OA 立体声上混" or "原生 7.1 直通")
void DrawStatusPill(ImDrawList* dl, ImVec2 pos, const char* text, ImU32 accentCol, float s, float* outWidth = nullptr);

// UTF-8 codepoint-boundary-safe text truncation (guarantees zero footer overflow!)
std::string TruncateUtf8ToWidth(const std::string& text, float maxWidth);

}  // namespace spatial::ui
