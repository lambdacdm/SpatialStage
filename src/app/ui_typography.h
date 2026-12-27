#pragma once

// =============================================================================
// SpatialStage Unified Non-Workshop UI Typography Scale
// Pure inline constexpr float tokens so font sizes stay globally consistent
// across Soundstage, Equalizer, Apps, Advanced, Settings, and Global Chrome
// with 0.0 pt drift on responsive compact/narrow layouts.
// =============================================================================
namespace spatial::ui::typo {

// Page & Hero Display Titles
inline constexpr float kPageTitle        = 32.0f; // Standard desktop page title
inline constexpr float kPageTitleCompact = 29.0f; // Compact Soundstage header (<565 dp H)
inline constexpr float kPageTitleTight   = 28.0f; // Compact Settings header (<565 dp H)

// Card & Section Headings
inline constexpr float kHeroTitle        = 25.0f; // Soundstage hero toggle header
inline constexpr float kCardTitleLg      = 24.5f; // Equalizer Headphone right-card model title
inline constexpr float kCardTitleDiag    = 24.0f; // Advanced diagnostics card title
inline constexpr float kCardTitle        = 23.5f; // Settings card titles
inline constexpr float kBrandTitle       = 23.0f; // Top-left SpatialStage brand & compact hero/title
inline constexpr float kNavPrimary       = 22.0f; // Unified Top Nav Tabs & Left Preset Sidebar items (Bold)
inline constexpr float kModalSection     = 22.0f; // Device picker modal headings
inline constexpr float kCardTitleCompact = 21.5f; // Compact Settings card titles

// Primary Controls, Segmented Bars & Lists
inline constexpr float kSectionHeader    = 20.5f; // Section labels, active output ribbon, Pro-Q/HP headers
inline constexpr float kControlStrong    = 20.0f; // Primary toggles, sub-tabs, left sidebar title, sliders
inline constexpr float kControl          = 19.5f; // Standard rows, toggles, segmented pills, radio rows
inline constexpr float kAction           = 19.0f; // Outline buttons, headphone pill, numeric readouts, search

// Secondary Copy, Captions & Badges
inline constexpr float kBody             = 18.5f; // Banners, footer, status pills, secondary hints, tooltips
inline constexpr float kCaption          = 18.0f; // Subtitles, form-factor tags, tooltips, grid subtitles
inline constexpr float kCaptionTight     = 17.5f; // Tight/compact badges, floating Pro-Q readout, room badges
inline constexpr float kLegendCompact    = 17.0f; // Narrow canvas header legend
inline constexpr float kAxisTick         = 16.5f; // Chart/radar/EQ axis ticks & compact badges
inline constexpr float kNodeBadge        = 14.5f; // Circular Pro-Q band numeral inside 9.5 dp handle

}  // namespace spatial::ui::typo
