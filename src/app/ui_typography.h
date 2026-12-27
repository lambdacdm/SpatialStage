#pragma once

// =============================================================================
// SpatialStage Unified UI Typography Scale (v1.3 Gentle Refinement)
// Subtle -1.0..-1.5 dp nudge (preserving generous readability while creating
// crisp hierarchy & breathing room for Dolby 4-tile blocks & Ear Calibration UI).
// =============================================================================
namespace spatial::ui::typo {

// Page & Hero Display Titles
inline constexpr float kPageTitle        = 30.5f; // Standard desktop page title (was 32.0)
inline constexpr float kPageTitleCompact = 27.5f; // Compact Soundstage header (<565 dp H)
inline constexpr float kPageTitleTight   = 26.5f; // Compact Settings header (<565 dp H)

// Card & Section Headings
inline constexpr float kHeroTitle        = 23.5f; // Soundstage hero toggle header (was 25.0)
inline constexpr float kCardTitleLg      = 23.0f; // Equalizer Headphone right-card model title
inline constexpr float kCardTitleDiag    = 22.5f; // Advanced diagnostics card title
inline constexpr float kCardTitle        = 22.0f; // Settings card titles
inline constexpr float kBrandTitle       = 21.5f; // Top-left SpatialStage brand & compact hero/title
inline constexpr float kNavPrimary       = 20.5f; // Unified Top Nav Tabs & Left Preset Sidebar items (Bold)
inline constexpr float kModalSection     = 20.5f; // Device picker modal headings
inline constexpr float kCardTitleCompact = 20.0f; // Compact Settings card titles

// Primary Controls, Segmented Bars & Lists
inline constexpr float kSectionHeader    = 19.0f; // Section labels, active output ribbon, Pro-Q/HP headers
inline constexpr float kControlStrong    = 18.5f; // Primary toggles, sub-tabs, left sidebar title, sliders
inline constexpr float kControl          = 18.0f; // Standard rows, toggles, segmented pills, radio rows
inline constexpr float kAction           = 17.5f; // Outline buttons, headphone pill, numeric readouts, search

// Secondary Copy, Captions & Badges
inline constexpr float kBody             = 17.0f; // Banners, footer, status pills, secondary hints, tooltips
inline constexpr float kCaption          = 16.5f; // Subtitles, form-factor tags, tooltips, grid subtitles
inline constexpr float kCaptionTight     = 16.0f; // Tight/compact badges, floating Pro-Q readout, room badges
inline constexpr float kLegendCompact    = 15.5f; // Narrow canvas header legend & compact Dolby tile labels
inline constexpr float kAxisTick         = 15.5f; // Chart/radar/EQ axis ticks & compact badges (Red Team #3 floor!)
inline constexpr float kNodeBadge        = 14.0f; // Circular Pro-Q band numeral inside 9.5 dp handle (Red Team #3 floor!)

}  // namespace spatial::ui::typo
