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
    std::string author;
    std::string category;
    std::string desc;
    std::string code;
    bool isBuiltIn = true;
    std::wstring filePath; // Non-empty for user-saved .ssfx presets
};

struct WorkshopInspirationChip {
    const char* shortLabel;
    const char* promptText;
};

// Returns the 8 curated built-in factory showcase presets (3-4 clean params each, dt phase-integrated).
const std::vector<WorkshopPresetEntry>& getBuiltinWorkshopPresets();

// Returns 4 clickable inspiration chips for the default zero-code-intimidation view.
const std::array<WorkshopInspirationChip, 4>& getWorkshopInspirationChips();

// Builds the battle-hardened 42-line Chinese AI Prompt Template with the user's idea embedded.
std::string buildWorkshopAiPrompt(std::string_view userIdea);

// Exports a clean, social-friendly .ssfx / clipboard share card (plain Lua with -- @title/@desc headers),
// automatically baking the user's currently tuned slider values into each `param(...)` default!
std::string exportWorkshopShareCard(std::string_view cleanCode,
                                    std::string_view title,
                                    std::string_view author,
                                    std::string_view category,
                                    std::string_view desc,
                                    const std::vector<WorkshopParamSpec>& params,
                                    const std::array<float, kMaxWorkshopParams>& liveParamVals);

// User library persistence under %LOCALAPPDATA%\SpatialStage\workshop\*.ssfx
std::wstring getWorkshopUserDir();
std::wstring getWorkshopDraftPath();
std::vector<WorkshopPresetEntry> loadUserWorkshopPresets();
bool saveUserWorkshopPreset(const std::string& title, const std::string& shareCardCode, std::wstring* outSavedPath = nullptr);
bool deleteUserWorkshopPreset(const std::wstring& filePath);
bool saveWorkshopDraftCode(const std::string& code);
bool loadWorkshopDraftCode(std::string& outCode);

}  // namespace spatial
