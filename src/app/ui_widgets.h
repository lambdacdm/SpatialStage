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
constexpr ImU32 kColViolet        = IM_COL32(139, 92, 246, 255);
constexpr ImU32 kColGreen         = IM_COL32(52, 211, 153, 255);
constexpr ImU32 kColAmber         = IM_COL32(251, 191, 36, 255);
constexpr ImU32 kColRed           = IM_COL32(248, 113, 113, 255);
constexpr ImU32 kColTextPrimary   = IM_COL32(244, 247, 254, 255);
constexpr ImU32 kColTextSecondary = IM_COL32(178, 190, 212, 255);
constexpr ImU32 kColTextMuted     = IM_COL32(126, 140, 166, 255);

enum class VectorIcon {
    Logo,
    Headphones,
    HomeTheater,
    MusicNote,
    FilmClapper,
    Gamepad,
    Sliders,
    Check,
    ChevronLeft,
    ChevronRight,
    ChevronDown,
    ChevronUp,
    Cloud,
    Shield,
    GlobalGlobe,
    CloseX,
    Sparkle
};

// Per-frame widget animation / tooltip tracking for smart idle frame pacing.
void BeginWidgetAnimFrame() noexcept;
bool HasActiveWidgetAnimations() noexcept;
bool WasTooltipRenderedThisFrame() noexcept;

// Multi-stop dark twilight-aurora ambient canvas (0 custom shader cost!)
void DrawAuroraBackground(ImDrawList* dl, ImVec2 p0, ImVec2 size);

// Crisp anti-aliased vector icon (eliminates all missing-glyph `?` / emoji tofu!)
void DrawVectorIcon(ImDrawList* dl, VectorIcon icon, ImVec2 center, float radius, ImU32 col, float s);

// Exact width helper so right-aligned toggles never clip or shift
float CalcDolbyToggleWidth(const char* txtOn, const char* txtOff, float s);

// Dolby Access signature capsule pill toggle switch ([● 开] / [○ 关])
bool DolbyToggle(const char* id, bool* v, const char* txtOn, const char* txtOff, float s);

// Dolby Access ultra-thin vertical EQ slider with hollow ring + solid center dot handle (◎)
bool DolbyVSlider(const char* id, ImVec2 size, float* v, float vMin, float vMax, float defaultVal, float s,
                  float step = 0.5f, bool requireDragNearKnob = false, bool blockWheelDown = false,
                  bool dimmed = false);

// Sleek thin glowing-track horizontal slider with ◎ ring handle & double-click reset
bool DolbyHSlider(const char* id, float width, float* v, float vMin, float vMax, float defaultVal, float s);

// Translucent glass segmented pill selector (optional per-item disabledMask + AllowWhenDisabled tooltips)
bool DolbySegmented(const char* id, const char* const* labels, int count, int* selected,
                    float totalWidth, float height, float s,
                    const uint8_t* disabledMask = nullptr,
                    const char* const* disabledTips = nullptr,
                    ImU32 accentCol = kColCyan);

// Custom styled radio row for modals (replaces raw ImGui RadioButton)
bool DolbyRadioRow(const char* id, const char* primaryText, const char* tagText,
                   bool selected, bool dimmed, ImU32 tagCol, float width, float s);

// Exact rendered width of DolbyNumberCapsule (single source of truth for centered capsule layout!)
float CalcDolbyNumberCapsuleWidth(const char* label, const char* unit, float s, bool compact = false);

// Editable numeric capsule with obvious recessed input field ("声场宽度 [ 135 ] °" / "听音距离 [ 10.0 ] m")
// IME-safe decimal editing, Escape cancel, mouse wheel, right-click reset, disabled/dimmed gating & compact sizing.
bool DolbyNumberCapsule(const char* id, const char* label, const char* unit,
                        float* val, float vMin, float vMax, float defaultVal, float wheelStep,
                        char* buf, size_t bufSize, ImU32 accentCol, float s,
                        bool* outHoveredOrActive = nullptr, float* outWidth = nullptr,
                        int decimals = 0, bool dimmed = false, bool compact = false);

// Clean minimalist outline button (matches Dolby Access "默认" button)
bool DolbyOutlineButton(const char* label, ImVec2 size, float s, bool highlighted = false,
                        ImU32 accentCol = kColCyan);

// Compact vector-icon outline button (e.g. 34x34 dp "详细调节" next to Soundstage headphone pill)
bool DolbyIconButton(const char* id, VectorIcon icon, ImVec2 size, float s, bool highlighted = false);

// Exact rendered width of DolbyHeadphonePill (single source of truth for centered header layout!)
float CalcDolbyHeadphonePillWidth(const char* text, float maxWidth, float s);

// Soundstage quick headphone selector pill (vector Headphones + truncated model + ChevronDown; ZERO emoji tofu!)
// state: 0 = Off/Unselected, 1 = Active (cyan glow), 2 = Paused/Spatial-only (amber), 3 = Bypassed/Muted (slate)
bool DolbyHeadphonePill(const char* id, const char* text, int state, float maxWidth, float height, float s,
                        float* outActualWidth = nullptr, bool chevronUp = false, bool fillFullWidth = false);

// Compact IME-safe editable numeric Preamp capsule ("Preamp [ 0.0 ] dB", ~147 dp wide, 32 dp tall).
// Maps Chinese IME punctuation (。/、/full-width digits/minus), commits on Enter/blur, Esc cancels,
// wheel steps +-0.5 dB, double-click "Preamp" label resets to 0.0 dB.
bool ParsePreampInputText(const char* buf, float vMin, float vMax, float& outClamped) noexcept;
void FormatPreampText(float val, char* buf, size_t bufSize) noexcept;
bool DolbyPreampBox(const char* id, float* val, float vMin, float vMax,
                    char* buf, size_t bufSize, int resetEpoch,
                    ImFont* monoFont, float s,
                    bool* outIsActive = nullptr, float* outWidth = nullptr,
                    bool showLabel = true, bool compact = false,
                    bool* outWasEdited = nullptr, bool blockWheelDown = false,
                    bool dimmed = false);

// Compact IME-safe inline numeric input for Pro-Q Node Inspector ("频率 [ 2012 ] Hz", "增益 [ +2.5 ] dB", "Q [ 0.90 ]").
// - allowNegative: false rejects +/- for Hz and Q
// - allowKiloSuffix: true parses "2.5k" -> 2500 Hz
// - wheelMul > 1.0 uses multiplicative stepping (for Hz/Q); otherwise uses additive wheelStep (for dB)
bool ParseInlineFloatText(const char* buf, float vMin, float vMax, int decimals,
                          bool allowKiloSuffix, float& outClamped) noexcept;
void FormatInlineFloatText(float val, int decimals, bool showPlusSign, char* buf, size_t bufSize) noexcept;
bool DolbyInlineFloatBox(const char* id, const char* label, const char* unit,
                         float* val, float vMin, float vMax, float defaultVal,
                         int decimals, bool showPlusSign, bool allowKiloSuffix,
                         float wheelStep, float wheelMul, float boxW,
                         char* buf, size_t bufSize, int resetEpoch,
                         ImFont* monoFont, float s,
                         bool* outIsActive = nullptr, float* outTotalWidth = nullptr,
                         ImU32 accentCol = kColCyan);

// Dolby Access-inspired rectangular EQ Preset Tile with authentic live mini frequency-curve preview!
//  - `curveDb[curvePts]` in [-6..+6 dB] renders a delicate luminous vector EQ silhouette above the centered label
//  - If `curveDb == nullptr`, draws a clean compact text-only slot tile (ideal for Custom user slots)
bool DolbyEqPresetTile(const char* id, const char* label, const float* curveDb, int curvePts,
                       bool selected, bool dimmed, float width, float height, float s,
                       ImU32 accentCol = kColCyan);

// Dolby Access left sidebar preset item (cyan left rail + checkmark + vector icon + wash)
bool DolbySidebarItem(const char* id, VectorIcon icon, const char* label, bool selected,
                      float width, float height, float s);

// Top-bar Dolby underline navigation tab ("空间声场", "均衡器", "应用", "高级调音", "设置")
bool DolbyNavTab(const char* label, bool active, float height, float s);

// Compact rounded status pill badge (e.g. "全景空间声场" or "游戏多声道直通")
void DrawStatusPill(ImDrawList* dl, ImVec2 pos, const char* text, ImU32 accentCol, float s, float* outWidth = nullptr);

// Obsidian-Aurora frosted glass hover tooltip (soft elevation shadow, luminous rim, left cyan accent,
// clean wrapping, multi-line hierarchy, bullet formatting, and smooth 100ms fade-in)
void DolbyTooltip(const char* text, float s, float maxWidth = 340.0f);
void DolbyTooltipFmt(float s, const char* fmt, ...);

// UTF-8 codepoint-boundary-safe text truncation (guarantees zero footer/row overflow!)
std::string TruncateUtf8ToWidth(const std::string& text, float maxWidth);

// CJK + English mixed typography-aware UTF-8 line wrapper (breaks cleanly between CJK chars
// without splitting English words like "VB-Cable" or stranding punctuation at line start/end).
// Advances ImGui layout cursor by exact rendered height and returns total height drawn.
float DrawWrappedTextUtf8(const char* text, float maxWidth, ImVec4 color, float lineGap = 2.0f);

}  // namespace spatial::ui
