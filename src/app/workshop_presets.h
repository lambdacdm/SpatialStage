#pragma once

#include <array>
#include <string>
#include <string_view>
#include <vector>

#include "dsp/workshop_types.h"

namespace spatial {

struct WorkshopPresetEntry {
    std::string id;
    std::string title;
    std::string shortLabel; // Concise 4-5 char label for 1-click direct-run pills
    std::string author;
    std::string category;
    std::string desc;
    std::string code;
    bool isBuiltIn = true;
    std::wstring filePath; // Non-empty for user-saved .ssfx presets
};

struct WorkshopDevPromptEntry {
    const char* id;
    const char* group;
    const char* title;
    const char* userPrompt;
    const char* code;
    bool isBoundaryApprox = false;
};

struct WorkshopInspirationChip {
    const char* shortLabel;
    const char* promptText;
};

// Returns the 8 curated built-in factory showcase presets (3-4 clean params each, dt phase-integrated).
const std::vector<WorkshopPresetEntry>& getBuiltinWorkshopPresets();

// Returns all 30 user-prompt benchmark implementations (T01-T30) for Developer Audition Mode.
const std::vector<WorkshopDevPromptEntry>& getDevBenchmarkWorkshopPresets();

// Returns 6 inspiration prompt examples (kept for API compatibility / tooling).
const std::array<WorkshopInspirationChip, 6>& getWorkshopInspirationChips();

// Builds the battle-hardened 42-line Chinese AI Prompt Template with the user's idea embedded.
std::string buildWorkshopAiPrompt(std::string_view userIdea);

// Exports a clean, social-friendly .ssfx / clipboard share card (plain Lua with -- @title/@desc headers),
// automatically baking the user's currently tuned slider values into each `param(...)` default
// and optional per-orb drag offsets into `-- @orb_offset: idx,dAz,dEl,gainMul` header lines!
std::string exportWorkshopShareCard(std::string_view cleanCode,
                                    std::string_view title,
                                    std::string_view author,
                                    std::string_view category,
                                    std::string_view desc,
                                    const std::vector<WorkshopParamSpec>& params,
                                    const std::array<float, kMaxWorkshopParams>& liveParamVals,
                                    const std::array<float, kMaxWorkshopObjects>* orbAzOff = nullptr,
                                    const std::array<float, kMaxWorkshopObjects>* orbElOff = nullptr,
                                    const std::array<float, kMaxWorkshopObjects>* orbGainMul = nullptr);

// Parses optional `-- @orb_offset: idx,dAz,dEl,gainMul` header lines from a .ssfx / pasted script.
// Always resets output arrays to defaults (0, 0, 1.0) first.
void parseWorkshopOrbOffsets(std::string_view rawCode,
                             std::array<float, kMaxWorkshopObjects>& outAz,
                             std::array<float, kMaxWorkshopObjects>& outEl,
                             std::array<float, kMaxWorkshopObjects>& outGainMul) noexcept;

// User library persistence under %LOCALAPPDATA%\SpatialStage\workshop\*.ssfx
std::wstring getWorkshopUserDir();
std::wstring getWorkshopDraftPath();
std::vector<WorkshopPresetEntry> loadUserWorkshopPresets();
bool saveUserWorkshopPreset(const std::string& title, const std::string& shareCardCode, std::wstring* outSavedPath = nullptr);
bool deleteUserWorkshopPreset(const std::wstring& filePath);
bool saveWorkshopDraftCode(const std::string& code);
bool loadWorkshopDraftCode(std::string& outCode);

}  // namespace spatial
