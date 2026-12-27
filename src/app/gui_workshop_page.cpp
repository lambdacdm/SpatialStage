#include "app/gui_app.h"

#include <commdlg.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "app/ui_typography.h"
#include "app/ui_widgets.h"
#include "dsp/workshop_sandbox.h"
#include "imgui.h"

namespace spatial {

using namespace ui;

namespace {

static void copyStringToBuf(const std::string& src, char* dst, size_t dstCap) noexcept {
    if (!dst || dstCap == 0) return;
    const size_t n = std::min(src.size(), dstCap - 1);
    if (n > 0) std::memcpy(dst, src.data(), n);
    dst[n] = '\0';
}

static std::string readWin32ClipboardUtf8(HWND hwnd) {
    if (!OpenClipboard(hwnd)) return {};
    std::string out;
    if (HANDLE h = GetClipboardData(CF_UNICODETEXT)) {
        if (const wchar_t* ws = static_cast<const wchar_t*>(GlobalLock(h))) {
            out = AudioDeviceManager::wideToUtf8(ws);
            GlobalUnlock(h);
        }
    } else if (HANDLE h = GetClipboardData(CF_TEXT)) {
        if (const char* s = static_cast<const char*>(GlobalLock(h))) {
            out = s;
            GlobalUnlock(h);
        }
    }
    CloseClipboard();
    return out;
}

static bool writeWin32ClipboardUtf8(HWND hwnd, const std::string& utf8) {
    const std::wstring wide = AudioDeviceManager::utf8ToWide(utf8);
    if (!OpenClipboard(hwnd)) return false;
    EmptyClipboard();
    const size_t bytes = (wide.size() + 1) * sizeof(wchar_t);
    HGLOBAL hMem = GlobalAlloc(GMEM_MOVEABLE, bytes);
    if (!hMem) {
        CloseClipboard();
        return false;
    }
    if (void* ptr = GlobalLock(hMem)) {
        std::memcpy(ptr, wide.c_str(), bytes);
        GlobalUnlock(hMem);
    }
    SetClipboardData(CF_UNICODETEXT, hMem);
    CloseClipboard();
    return true;
}

static std::string formatAzimuthChinese(float azDeg) {
    float a = std::remainder(azDeg, 360.0f);
    if (a <= -179.5f) a = 180.0f;
    const int deg = static_cast<int>(std::lround(std::abs(a)));
    char buf[32];
    if (deg <= 5) return "正前 0°";
    if (deg >= 175) return "正后 180°";
    if (deg >= 85 && deg <= 95) return (a > 0.0f) ? "正左 90°" : "正右 90°";
    const char* dir = (a > 0.0f) ? ((deg < 90) ? "左前" : "左后")
                                 : ((deg < 90) ? "右前" : "右后");
    std::snprintf(buf, sizeof(buf), "%s %d°", dir, deg);
    return std::string(buf);
}

static std::string computeWorkshopParamSig(const std::string& title,
                                           const std::vector<WorkshopParamSpec>& params) {
    std::string sig = title;
    sig.push_back('|');
    for (size_t i = 0; i < params.size(); ++i) {
        if (i > 0) sig.push_back(',');
        sig += params[i].id;
    }
    return sig;
}

}  // namespace

// =============================================================================
// INITIALIZATION, PRESET MANAGEMENT & SCRIPT COMPILATION HELPERS
// =============================================================================

std::string SpatialStageApp::activeWorkshopTitle() const {
    return wsUi_.activeTitle.empty() ? "自定义空间音效" : wsUi_.activeTitle;
}

void SpatialStageApp::refreshUserWorkshopPresets() {
    wsUi_.userPresets = loadUserWorkshopPresets();
}

void SpatialStageApp::resetWorkshopOrbOffsets() noexcept {
    config_.params.workshopOrbAzOffsetDeg.fill(0.0f);
    config_.params.workshopOrbElOffsetDeg.fill(0.0f);
    config_.params.workshopOrbGainMul.fill(1.0f);
    wsUi_.draggingOrb = -1;
}

bool SpatialStageApp::isWorkshopModifiedFromDefault() const noexcept {
    for (size_t i = 0; i < wsUi_.activeParams.size() && i < static_cast<size_t>(kMaxWorkshopParams); ++i) {
        const float defV = wsUi_.activeParams[i].defaultVal;
        const float curV = config_.params.workshopParams[i];
        const float span = std::max(0.01f, std::abs(wsUi_.activeParams[i].maxVal - wsUi_.activeParams[i].minVal));
        if (std::abs(curV - defV) > span * 0.002f) return true;
    }
    for (size_t m = 0; m < static_cast<size_t>(kMaxWorkshopObjects); ++m) {
        if (std::abs(config_.params.workshopOrbAzOffsetDeg[m]) >= 0.25f) return true;
        if (std::abs(config_.params.workshopOrbElOffsetDeg[m]) >= 0.25f) return true;
        if (std::abs(config_.params.workshopOrbGainMul[m] - 1.0f) >= 0.01f) return true;
    }
    return false;
}

void SpatialStageApp::initWorkshopUi() {
    copyStringToBuf(config_.workshopUserPrompt, wsUi_.promptBuf.data(), wsUi_.promptBuf.size());

    if (!smokeTestMode_) {
        refreshUserWorkshopPresets();
        wsUi_.hasDraft = loadWorkshopDraftCode(wsUi_.draftCode);
    } else {
        wsUi_.userPresets.clear();
        wsUi_.hasDraft = false;
    }

    const auto& builtins = getBuiltinWorkshopPresets();
    const int savedIdx = config_.workshopPresetIndex;
    const bool preserveSavedParams = config_.workshopHasSavedParams;

    bool loadedOk = false;
    if (savedIdx == -1 && wsUi_.hasDraft && !wsUi_.draftCode.empty()) {
        loadedOk = applyWorkshopScriptText(wsUi_.draftCode, /*autoEnable=*/false, /*saveAsDraft=*/false, preserveSavedParams);
    } else if (savedIdx >= static_cast<int>(builtins.size())) {
        const size_t uIdx = static_cast<size_t>(savedIdx - static_cast<int>(builtins.size()));
        if (uIdx < wsUi_.userPresets.size()) {
            loadedOk = applyWorkshopScriptText(wsUi_.userPresets[uIdx].code, false, false, preserveSavedParams);
        }
    } else if (savedIdx >= 0 && savedIdx < static_cast<int>(builtins.size())) {
        config_.workshopPresetIndex = savedIdx;
        loadedOk = applyWorkshopScriptText(builtins[static_cast<size_t>(savedIdx)].code, false, false, preserveSavedParams);
    }

    if (!loadedOk) {
        config_.workshopPresetIndex = 0;
        applyWorkshopScriptText(builtins[0].code, false, false, /*preserveParamValues=*/false);
    }
}

void SpatialStageApp::loadWorkshopPresetByIndex(int idx, bool autoEnable) {
    const auto& builtins = getBuiltinWorkshopPresets();
    std::string codeToLoad;
    std::string fallbackTitle, fallbackAuthor, fallbackCategory, fallbackDesc;

    if (idx == -1 && wsUi_.hasDraft && !wsUi_.draftCode.empty()) {
        codeToLoad = wsUi_.draftCode;
        fallbackTitle = "我的最新创作";
        fallbackAuthor = "自动暂存";
        fallbackCategory = "我的创作";
    } else if (idx >= 0 && idx < static_cast<int>(builtins.size())) {
        const auto& bp = builtins[static_cast<size_t>(idx)];
        codeToLoad       = bp.code;
        fallbackTitle    = bp.title;
        fallbackAuthor   = bp.author;
        fallbackCategory = bp.category;
        fallbackDesc     = bp.desc;
    } else {
        const int uIdx = idx - static_cast<int>(builtins.size());
        if (uIdx < 0 || uIdx >= static_cast<int>(wsUi_.userPresets.size())) return;
        const auto& up   = wsUi_.userPresets[static_cast<size_t>(uIdx)];
        codeToLoad       = up.code;
        fallbackTitle    = up.title;
        fallbackAuthor   = up.author;
        fallbackCategory = up.category;
        fallbackDesc     = up.desc;
    }

    if (applyWorkshopScriptText(codeToLoad, autoEnable, /*saveAsDraft=*/false, /*preserveParamValues=*/false)) {
        wsUi_.activeDevPresetIdx = -1;
        config_.workshopPresetIndex = idx;
        if (wsUi_.activeTitle.empty() && !fallbackTitle.empty()) wsUi_.activeTitle = fallbackTitle;
        if (wsUi_.activeAuthor.empty() && !fallbackAuthor.empty()) wsUi_.activeAuthor = fallbackAuthor;
        if (wsUi_.activeCategory.empty() && !fallbackCategory.empty()) wsUi_.activeCategory = fallbackCategory;
        if (wsUi_.activeDesc.empty() && !fallbackDesc.empty()) wsUi_.activeDesc = fallbackDesc;
        config_.workshopHasSavedParams = true;
        pushParamsAndSave(false);
    }
}

void SpatialStageApp::loadWorkshopDevPresetByIndex(int devIdx, bool autoEnable) {
    const auto& devs = getDevBenchmarkWorkshopPresets();
    if (devIdx < 0 || devIdx >= static_cast<int>(devs.size())) return;
    const auto& dpItem = devs[static_cast<size_t>(devIdx)];
    if (applyWorkshopScriptText(dpItem.code, autoEnable, /*saveAsDraft=*/false,
                                /*preserveParamValues=*/false, /*persistSavedParams=*/false)) {
        wsUi_.activeDevPresetIdx = devIdx;
        copyStringToBuf(dpItem.userPrompt, wsUi_.promptBuf.data(), wsUi_.promptBuf.size());
        ++wsUi_.promptEpoch;
        config_.workshopUserPrompt = dpItem.userPrompt;
        wsUi_.toastText     = std::string("正在试听 ") + dpItem.id + " · " + dpItem.title;
        wsUi_.toastCol      = dpItem.isBoundaryApprox ? kColAmber : kColCyanBright;
        wsUi_.toastTimerSec = 3.5f;
        pushParamsAndSave(false);
    }
}

bool SpatialStageApp::applyWorkshopScriptText(std::string_view raw,
                                              bool autoEnable,
                                              bool saveAsDraft,
                                              bool preserveParamValues,
                                              bool persistSavedParams) {
    WorkshopCompileResult res = engine_.compileAndPublishWorkshopScript(raw);
    if (!res.ok) {
        wsUi_.lastCompileOk = false;
        wsUi_.lastErrorLine = res.errorLine;
        wsUi_.lastErrorMsg  = res.errorMsg;
        const std::string& inspectCode = !res.cleanCode.empty() ? res.cleanCode : std::string(raw);
        if (!inspectCode.empty()) {
            copyStringToBuf(inspectCode, wsUi_.codeBuf.data(), wsUi_.codeBuf.size());
            ++wsUi_.codeEpoch;
            wsUi_.codeDirty = true;
        }
        wsUi_.toastText     = res.errorLine > 0
            ? ("第 " + std::to_string(res.errorLine) + " 行有误，已保持上一健康音效继续播放")
            : ("脚本校验未通过，已保持上一健康音效继续播放");
        wsUi_.toastCol      = kColRed;
        wsUi_.toastTimerSec = 4.5f;
        return false;
    }

    wsUi_.lastCompileOk = true;
    wsUi_.lastErrorLine = 0;
    wsUi_.lastErrorMsg.clear();
    wsUi_.activeTitle    = !res.metaTitle.empty()    ? res.metaTitle    : "自定义空间音效";
    wsUi_.activeAuthor   = !res.metaAuthor.empty()   ? res.metaAuthor   : "AI / 创意工坊";
    wsUi_.activeCategory = !res.metaCategory.empty() ? res.metaCategory : "自定义";
    wsUi_.activeDesc     = !res.metaDesc.empty()     ? res.metaDesc     : "已加载自定义 3D 空间脚本，可在左侧拖动声源或滑块微调。";
    wsUi_.activeCleanCode = res.cleanCode;
    wsUi_.activeParams   = res.params;
    wsUi_.highlightPasteStep = false;
    wsUi_.draggingOrb = -1;

    copyStringToBuf(res.cleanCode, wsUi_.codeBuf.data(), wsUi_.codeBuf.size());
    ++wsUi_.codeEpoch;
    wsUi_.codeDirty = false;

    const std::string curSig = computeWorkshopParamSig(wsUi_.activeTitle, wsUi_.activeParams);
    const bool canRestoreSaved = preserveParamValues &&
                                 config_.workshopHasSavedParams &&
                                 !config_.workshopParamSig.empty() &&
                                 (config_.workshopParamSig == curSig);

    for (int i = 0; i < kMaxWorkshopParams; ++i) {
        if (i < static_cast<int>(wsUi_.activeParams.size())) {
            const auto& sp = wsUi_.activeParams[static_cast<size_t>(i)];
            float val = sp.defaultVal;
            if (canRestoreSaved) {
                const float prev = config_.workshopSavedParams[static_cast<size_t>(i)];
                if (std::isfinite(prev)) val = std::clamp(prev, sp.minVal, sp.maxVal);
            }
            config_.params.workshopParams[static_cast<size_t>(i)] = val;
            if (persistSavedParams) {
                config_.workshopSavedParams[static_cast<size_t>(i)] = val;
            }
        } else {
            config_.params.workshopParams[static_cast<size_t>(i)] = 0.0f;
            if (persistSavedParams) {
                config_.workshopSavedParams[static_cast<size_t>(i)] = 0.0f;
            }
        }
    }
    if (persistSavedParams) {
        config_.workshopHasSavedParams = true;
        config_.workshopParamSig = curSig;
    }

    if (!preserveParamValues) {
        parseWorkshopOrbOffsets(raw,
                                config_.params.workshopOrbAzOffsetDeg,
                                config_.params.workshopOrbElOffsetDeg,
                                config_.params.workshopOrbGainMul);
    }

    if (saveAsDraft) {
        wsUi_.activeDevPresetIdx = -1;
        wsUi_.draftCode = res.cleanCode;
        wsUi_.hasDraft = true;
        config_.workshopPresetIndex = -1;
        if (!smokeTestMode_) {
            saveWorkshopDraftCode(wsUi_.draftCode);
        }
    }

    if (autoEnable) {
        if (gameOverlayEngaged_) {
            gamePresetResolver_.notifyUserManualWorkshopChange(true, appMonotonicMs());
            gameOverlayEngaged_ = false;
        }
        if (activeSceneSlot() != SceneSlot::Workshop) {
            if (uiIsGreenMode_) {
                config_.activeGreenScene = SceneSlot::Workshop;
                greenManualOverride_ = true;
            } else {
                config_.activeBlueScene = SceneSlot::Workshop;
            }
        }
        applyActiveSceneToParams();
    }
    pushParamsAndSave(false);
    return true;
}

bool SpatialStageApp::openWorkshopSsfxFileDialog() {
    wchar_t fileBuf[MAX_PATH] = {};
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner   = hwnd_;
    ofn.lpstrFilter = L"SpatialStage 创意工坊脚本 (*.ssfx;*.lua)\0*.ssfx;*.lua\0All Files (*.*)\0*.*\0";
    ofn.lpstrFile   = fileBuf;
    ofn.nMaxFile    = MAX_PATH;
    ofn.Flags       = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST;
    if (!GetOpenFileNameW(&ofn)) return false;

    std::ifstream ifs(fileBuf, std::ios::binary);
    if (!ifs) return false;
    std::stringstream ss;
    ss << ifs.rdbuf();
    if (applyWorkshopScriptText(ss.str(), /*autoEnable=*/true, /*saveAsDraft=*/true, /*preserveParamValues=*/false)) {
        wsUi_.toastText     = "已导入并启用：" + wsUi_.activeTitle;
        wsUi_.toastCol      = kColGreen;
        wsUi_.toastTimerSec = 3.5f;
        return true;
    }
    return false;
}

bool SpatialStageApp::saveWorkshopSsfxFileDialog() {
    wchar_t fileBuf[MAX_PATH] = {};
    std::wstring initName = AudioDeviceManager::utf8ToWide(activeWorkshopTitle()) + L".ssfx";
    for (wchar_t& c : initName) {
        if (c == L'\\' || c == L'/' || c == L':' || c == L'*' || c == L'?' || c == L'"' || c == L'<' || c == L'>' || c == L'|') c = L'_';
    }
    std::wcsncpy(fileBuf, initName.c_str(), MAX_PATH - 1);

    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner   = hwnd_;
    ofn.lpstrFilter = L"SpatialStage 创意工坊脚本 (*.ssfx)\0*.ssfx\0Lua Script (*.lua)\0*.lua\0";
    ofn.lpstrFile   = fileBuf;
    ofn.nMaxFile    = MAX_PATH;
    ofn.lpstrDefExt = L"ssfx";
    ofn.Flags       = OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST;
    if (!GetSaveFileNameW(&ofn)) return false;

    const std::string& exportSrc = !wsUi_.activeCleanCode.empty() ? wsUi_.activeCleanCode : std::string(wsUi_.codeBuf.data());
    const std::string shareCard = exportWorkshopShareCard(
        exportSrc, wsUi_.activeTitle, wsUi_.activeAuthor,
        wsUi_.activeCategory, wsUi_.activeDesc,
        wsUi_.activeParams, config_.params.workshopParams,
        &config_.params.workshopOrbAzOffsetDeg,
        &config_.params.workshopOrbElOffsetDeg,
        &config_.params.workshopOrbGainMul);
    std::ofstream ofs(fileBuf, std::ios::binary | std::ios::trunc);
    if (!ofs) return false;
    ofs.write(shareCard.data(), static_cast<std::streamsize>(shareCard.size()));
    wsUi_.toastText     = "已导出 .ssfx 音效脚本文件";
    wsUi_.toastCol      = kColGreen;
    wsUi_.toastTimerSec = 3.2f;
    return true;
}

// =============================================================================
// INTERACTIVE 3D ORBITAL SOUND DOME (DRAGGABLE 3D ORBS + ELEVATION + WHEEL GAIN)
// =============================================================================

bool SpatialStageApp::drawWorkshopDome(float width, float height) {
    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    ImGui::InvisibleButton("##ws_3d_dome", ImVec2(width, height),
                           ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight);
    const bool domeHovered = ImGui::IsItemHovered();
    ImDrawList* dl = ImGui::GetWindowDrawList();

    constexpr float kPi      = 3.1415926535f;
    constexpr float kDeg2Rad = kPi / 180.0f;
    constexpr float kTiltSin = 0.80901699f;
    constexpr float kTiltCos = 0.58778525f;

    const bool wsOn = config_.params.workshopEnabled && config_.params.spatialEnabled;

    const float hintH   = dp(26.0f);
    const float topPad  = dp(22.0f);
    const float botPad  = dp(18.0f) + hintH;
    const float sidePad = dp(28.0f);
    const float R = std::max(dp(48.0f),
        std::min((width - 2.0f * sidePad) / 2.26f,
                 (height - topPad - botPad) / (1.02f + 1.08f * kTiltSin)));
    const ImVec2 c(std::round(p0.x + width * 0.5f),
                   std::round(p0.y + topPad + 0.98f * R));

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

    const uint32_t objN = std::min<uint32_t>(wsUi_.liveTel.objectCount, static_cast<uint32_t>(kMaxWorkshopObjects));

    std::array<ImVec2, kMaxWorkshopObjects> orbPts{};
    struct OrbDraw { uint32_t idx; float depthY; };
    std::array<OrbDraw, kMaxWorkshopObjects> order{};
    for (uint32_t m = 0; m < objN; ++m) {
        const auto& ob = wsUi_.liveTel.objects[m];
        const float az = ob.azDeg * kDeg2Rad;
        const float el = ob.elDeg * kDeg2Rad;
        orbPts[m] = projSphere(az, el, 0.96f);
        order[m] = { m, std::cos(az) * std::cos(el) };
    }
    std::sort(order.begin(), order.begin() + static_cast<std::ptrdiff_t>(objN),
              [](const OrbDraw& a, const OrbDraw& b) { return a.depthY > b.depthY; });

    bool changed = false;
    const ImVec2 mousePos = ImGui::GetIO().MousePos;
    int hitOrb = -1;
    if (domeHovered && objN > 0) {
        const float hitR = dp(18.0f);
        float bestD = hitR + 1.0f;
        for (int k = static_cast<int>(objN) - 1; k >= 0; --k) {
            const uint32_t m = order[static_cast<size_t>(k)].idx;
            if (!wsUi_.liveTel.objects[m].active) continue;
            const float d = std::hypot(mousePos.x - orbPts[m].x, mousePos.y - orbPts[m].y);
            if (d <= hitR && d < bestD) {
                bestD = d;
                hitOrb = static_cast<int>(m);
            }
        }
    }
    wsUi_.hoveredOrb = hitOrb;

    if (wsUi_.draggingOrb >= static_cast<int>(objN)) {
        wsUi_.draggingOrb = -1;
    }

    auto resumeWorkshopIfSuspended = [&]() {
        if (gameOverlayEngaged_) {
            gamePresetResolver_.notifyUserManualWorkshopChange(true, appMonotonicMs());
            gameOverlayEngaged_ = false;
            applyActiveSceneToParams();
        }
    };

    if (hitOrb >= 0 && domeHovered) {
        if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
            const size_t u = static_cast<size_t>(hitOrb);
            config_.params.workshopOrbAzOffsetDeg[u] = 0.0f;
            config_.params.workshopOrbElOffsetDeg[u] = 0.0f;
            config_.params.workshopOrbGainMul[u]     = 1.0f;
            resumeWorkshopIfSuspended();
            wsUi_.draggingOrb = -1;
            changed = true;
        } else {
            const float wheel = ImGui::GetIO().MouseWheel;
            if (std::abs(wheel) > 0.01f) {
                const size_t u = static_cast<size_t>(hitOrb);
                config_.params.workshopOrbGainMul[u] =
                    std::clamp(config_.params.workshopOrbGainMul[u] + wheel * 0.08f, 0.0f, 2.0f);
                resumeWorkshopIfSuspended();
                changed = true;
            }
            const bool lClick = ImGui::IsMouseClicked(ImGuiMouseButton_Left);
            const bool rClick = ImGui::IsMouseClicked(ImGuiMouseButton_Right);
            if (lClick || rClick) {
                const auto& ob = wsUi_.liveTel.objects[static_cast<size_t>(hitOrb)];
                wsUi_.draggingOrb = hitOrb;
                wsUi_.dragElevMode = rClick || ImGui::GetIO().KeyShift;
                wsUi_.dragGrabOffset = ImVec2(orbPts[static_cast<size_t>(hitOrb)].x - mousePos.x,
                                              orbPts[static_cast<size_t>(hitOrb)].y - mousePos.y);
                wsUi_.dragLastMouse = mousePos;
                wsUi_.dragTargetAzDeg = ob.azDeg;
                wsUi_.dragTargetElDeg = ob.elDeg;
                if (gameOverlayEngaged_) {
                    resumeWorkshopIfSuspended();
                    changed = true;
                }
            }
        }
    }

    if (wsUi_.draggingOrb >= 0) {
        const bool lDown = ImGui::IsMouseDown(ImGuiMouseButton_Left);
        const bool rDown = ImGui::IsMouseDown(ImGuiMouseButton_Right);
        if (!lDown && !rDown) {
            wsUi_.draggingOrb = -1;
            wsUi_.dragElevMode = false;
        } else {
            const size_t d = static_cast<size_t>(wsUi_.draggingOrb);
            const auto& ob = wsUi_.liveTel.objects[d];
            const bool elevMode = rDown || ImGui::GetIO().KeyShift;
            wsUi_.dragElevMode = elevMode;

            if (elevMode) {
                const float dyPx = -(mousePos.y - wsUi_.dragLastMouse.y);
                wsUi_.dragTargetElDeg = std::clamp(
                    wsUi_.dragTargetElDeg + (dyPx / std::max(dp(1.0f), 1.0f)) * 0.65f, -90.0f, 90.0f);
                if (std::abs(wsUi_.dragTargetElDeg) < 2.2f) wsUi_.dragTargetElDeg = 0.0f;
            } else {
                const ImVec2 adj(mousePos.x + wsUi_.dragGrabOffset.x,
                                 mousePos.y + wsUi_.dragGrabOffset.y);
                const float zLiftPx = R * 0.96f * std::sin(wsUi_.dragTargetElDeg * kDeg2Rad) * kTiltCos;
                const float cosEl = std::max(0.18f, std::cos(wsUi_.dragTargetElDeg * kDeg2Rad));
                const float dx = (adj.x - c.x) / (R * 0.96f * cosEl);
                const float dy = -(adj.y - (c.y - zLiftPx)) / (R * 0.96f * cosEl * kTiltSin);
                if (std::hypot(dx, dy) > 0.08f) {
                    const float rawPlaneR = std::hypot(adj.x - c.x, (adj.y - (c.y - zLiftPx)) / kTiltSin);
                    if (std::abs(wsUi_.dragTargetElDeg) > 78.0f && rawPlaneR > R * 0.28f) {
                        wsUi_.dragTargetElDeg = (wsUi_.dragTargetElDeg >= 0.0f) ? 72.0f : -72.0f;
                    }
                    float azDeg = std::atan2(-dx, dy) * (180.0f / kPi);
                    for (float snapPt : { 0.0f, 90.0f, -90.0f, 180.0f, -180.0f }) {
                        if (std::abs(std::remainder(azDeg - snapPt, 360.0f)) < 2.0f) {
                            azDeg = snapPt;
                            break;
                        }
                    }
                    wsUi_.dragTargetAzDeg = azDeg;
                }
            }
            wsUi_.dragLastMouse = mousePos;

            config_.params.workshopOrbAzOffsetDeg[d] =
                std::remainder(wsUi_.dragTargetAzDeg - ob.rawAzDeg, 360.0f);
            config_.params.workshopOrbElOffsetDeg[d] =
                std::clamp(wsUi_.dragTargetElDeg - ob.rawElDeg, -180.0f, 180.0f);
            changed = true;
        }
    }

    const int focusOrb = (wsUi_.draggingOrb >= 0) ? wsUi_.draggingOrb : wsUi_.hoveredOrb;
    if (focusOrb >= 0) {
        ImGui::SetMouseCursor((wsUi_.draggingOrb >= 0 && wsUi_.dragElevMode)
                                  ? ImGuiMouseCursor_ResizeNS
                                  : ImGuiMouseCursor_Hand);
    }

    // 1. Ambient backdrop disc & floor rings
    dl->AddEllipseFilled(c, ImVec2(R * 1.04f, R * 1.04f * kTiltSin), IM_COL32(12, 17, 30, 178), 0.0f, 64);
    dl->AddEllipse(c, ImVec2(R * 1.00f, R * 1.00f * kTiltSin),
                   wsOn ? IM_COL32(139, 92, 246, 130) : IM_COL32(120, 136, 168, 72), 0.0f, 64, dp(1.4f));
    dl->AddEllipse(c, ImVec2(R * 0.55f, R * 0.55f * kTiltSin), IM_COL32(255, 255, 255, 20), 0.0f, 48, dp(1.0f));

    dl->AddLine(projFloor(0.0f, 1.0f), projFloor(kPi, 1.0f), IM_COL32(255, 255, 255, 20), dp(1.0f));
    dl->AddLine(projFloor(kPi * 0.5f, 1.0f), projFloor(-kPi * 0.5f, 1.0f), IM_COL32(255, 255, 255, 20), dp(1.0f));

    // 2. Translucent 3D upper hemisphere meridian arches
    auto drawMeridianArch = [&](float azDeg, ImU32 col) {
        const float az = azDeg * kDeg2Rad;
        ImVec2 pts[25];
        for (int i = 0; i <= 24; ++i) {
            const float el = (static_cast<float>(i) / 24.0f) * kPi;
            pts[i] = projSphere(az, el, 1.0f);
        }
        dl->AddPolyline(pts, 25, col, 0, dp(1.0f));
    };
    drawMeridianArch(0.0f,  IM_COL32(139, 92, 246, wsOn ? 46 : 22));
    drawMeridianArch(90.0f, IM_COL32(38, 216, 246, wsOn ? 46 : 22));

    {
        ImVec2 lat[49];
        for (int i = 0; i <= 48; ++i) {
            const float az = (static_cast<float>(i) / 48.0f) * 2.0f * kPi;
            lat[i] = projSphere(az, 45.0f * kDeg2Rad, 1.0f);
        }
        dl->AddPolyline(lat, 49, IM_COL32(255, 255, 255, wsOn ? 24 : 12), 0, dp(1.0f));
    }

    // 3. Real-time 32-sector acoustic energy polar glow
    if (wsOn) {
        const ImVec2 uv = ImGui::GetFontTexUvWhitePixel();
        const ImU32 colCenter = IM_COL32(139, 92, 246, 52);
        const ImU32 colEdge   = IM_COL32(38, 216, 246, 128);
        ImVec2 poly[kRadarSectors];
        for (int s = 0; s < kRadarSectors; ++s) {
            const float az = static_cast<float>(s) * (2.0f * kPi / static_cast<float>(kRadarSectors));
            const float e  = std::clamp(telDisp_.radarEma[s], 0.0f, 1.0f);
            poly[s] = projFloor(az, 0.14f + 0.84f * e);
        }
        dl->PrimReserve(kRadarSectors * 3, kRadarSectors + 1);
        const ImDrawIdx cIdx = static_cast<ImDrawIdx>(dl->_VtxCurrentIdx);
        dl->PrimWriteVtx(c, uv, colCenter);
        for (int s = 0; s < kRadarSectors; ++s) dl->PrimWriteVtx(poly[s], uv, colEdge);
        for (int s = 0; s < kRadarSectors; ++s) {
            const ImDrawIdx v1 = static_cast<ImDrawIdx>(cIdx + 1 + s);
            const ImDrawIdx v2 = static_cast<ImDrawIdx>(cIdx + 1 + ((s + 1) % kRadarSectors));
            dl->PrimWriteIdx(cIdx); dl->PrimWriteIdx(v1); dl->PrimWriteIdx(v2);
        }
        dl->AddPolyline(poly, kRadarSectors, IM_COL32(100, 232, 255, 190), ImDrawFlags_Closed, dp(1.5f));
    }

    // 4. Central listener head icon
    dl->AddCircleFilled(c, dp(9.5f), IM_COL32(18, 25, 42, 245), 24);
    dl->AddCircle(c, dp(9.5f), wsOn ? kColCyanBright : kColTextMuted, 24, dp(1.5f));
    const ImVec2 noseTip = proj3D(0.0f, 0.14f, 0.0f);
    dl->AddCircleFilled(noseTip, dp(2.4f), wsOn ? kColCyanBright : kColTextMuted, 10);

    // 5. Cardinal labels
    ImGui::PushFont(fonts_.regular, typo::kCaption);
    auto drawCardLbl = [&](float azDeg, const char* txt) {
        const ImVec2 pt = projFloor(azDeg * kDeg2Rad, 1.14f);
        const ImVec2 ts = ImGui::CalcTextSize(txt);
        dl->AddText(ImVec2(pt.x - ts.x * 0.5f, pt.y - ts.y * 0.5f), kColTextSecondary, txt);
    };
    drawCardLbl(  0.0f, "前");
    drawCardLbl( 90.0f, "左");
    drawCardLbl(-90.0f, "右");
    drawCardLbl(180.0f, "后");
    ImGui::PopFont();

    // 6. Live 3D Floating Virtual Sound Orbs + Elevation Drop-Stems + Comet Trails
    auto orbColorForGroup = [&](uint8_t grp) -> ImU32 {
        if (!wsOn) return IM_COL32(130, 144, 170, 140);
        if (grp == 0) return kColTextPrimary;
        if (grp == 2) return kColViolet;
        return kColCyan;
    };

    if (wsOn && objN > 0) {
        for (uint32_t m = 0; m < objN; ++m) {
            if (static_cast<int>(m) == wsUi_.draggingOrb) continue;
            const ImU32 baseCol = orbColorForGroup(wsUi_.liveTel.objects[m].colorGroup);
            for (int step = 1; step < WorkshopUiState::kTrailLen; ++step) {
                const int hIdx = (wsUi_.orbHistoryHead - step + WorkshopUiState::kTrailLen) % WorkshopUiState::kTrailLen;
                const auto& past = wsUi_.orbHistory[static_cast<size_t>(hIdx)][m];
                if (!past.active) continue;
                const ImVec2 pt = projSphere(past.azDeg * kDeg2Rad, past.elDeg * kDeg2Rad, 0.96f);
                const float frac = 1.0f - static_cast<float>(step) / static_cast<float>(WorkshopUiState::kTrailLen);
                const ImU32 tCol = (baseCol & 0x00FFFFFFu) | (static_cast<ImU32>(74.0f * frac) << 24);
                dl->AddCircleFilled(pt, dp(2.4f + 2.2f * frac), tCol, 12);
            }
        }
    }

    for (uint32_t k = 0; k < objN; ++k) {
        const uint32_t m = order[k].idx;
        const auto& ob = wsUi_.liveTel.objects[m];
        if (!ob.active) continue;

        const bool isFocused = (static_cast<int>(m) == focusOrb);
        const bool isCustom =
            std::abs(config_.params.workshopOrbAzOffsetDeg[m]) >= 0.5f ||
            std::abs(config_.params.workshopOrbElOffsetDeg[m]) >= 0.5f ||
            std::abs(config_.params.workshopOrbGainMul[m] - 1.0f) >= 0.02f;

        const float azRad = ob.azDeg * kDeg2Rad;
        const float elRad = ob.elDeg * kDeg2Rad;
        const ImVec2 orbPt   = orbPts[m];
        const ImVec2 floorPt = proj3D(-std::sin(azRad) * std::cos(elRad) * 0.96f,
                                       std::cos(azRad) * std::cos(elRad) * 0.96f, 0.0f);
        const ImU32 col = orbColorForGroup(ob.colorGroup);

        if (std::abs(std::sin(elRad)) > 0.052f) {
            const ImU32 stemCol = (col & 0x00FFFFFFu) | ((isFocused ? 175u : 96u) << 24);
            dl->AddLine(floorPt, orbPt, stemCol, isFocused ? dp(1.6f) : dp(1.15f));
            dl->AddCircleFilled(floorPt, dp(2.5f), (col & 0x00FFFFFFu) | (125u << 24), 10);
        }

        const bool muted = (ob.gain < 0.02f);
        const float rOrb = dp(5.8f + std::clamp(ob.gain, 0.15f, 1.5f) * 2.2f) + (isFocused ? dp(1.6f) : 0.0f);

        if (wsOn && !muted) {
            dl->AddCircleFilled(orbPt, rOrb * (isFocused ? 2.5f : 2.0f),
                                (col & 0x00FFFFFFu) | ((isFocused ? 64u : 38u) << 24), 20);
        }
        if (muted) {
            dl->AddCircleFilled(orbPt, rOrb, IM_COL32(18, 24, 38, 210), 18);
            dl->AddCircle(orbPt, rOrb, IM_COL32(160, 175, 200, 180), 18, dp(1.5f));
        } else {
            dl->AddCircleFilled(orbPt, rOrb, col, 18);
            dl->AddCircle(orbPt, rOrb + dp(1.0f),
                          IM_COL32(255, 255, 255, isFocused ? 245 : (wsOn ? 185 : 80)),
                          18, isFocused ? dp(1.8f) : dp(1.0f));
        }
        if (isFocused) {
            dl->AddCircle(orbPt, rOrb + dp(5.0f), kColCyanBright, 24, dp(1.5f));
        } else if (isCustom && wsOn) {
            dl->AddCircle(orbPt, rOrb + dp(3.8f), IM_COL32(167, 139, 250, 175), 20, dp(1.15f));
        }
    }

    // 7. Clean bottom readout capsule or subtle 1-line hint
    {
        ImGui::PushFont(fonts_.regular, typo::kCaptionTight);
        std::string bottomTxt;
        bool highlightPill = false;
        if (focusOrb >= 0 && static_cast<uint32_t>(focusOrb) < objN) {
            const auto& ob = wsUi_.liveTel.objects[static_cast<size_t>(focusOrb)];
            const char* sName = workshopSourceDisplayName(static_cast<WorkshopSource>(ob.source));
            const int elInt = static_cast<int>(std::lround(ob.elDeg));
            const int gPct  = static_cast<int>(std::lround(config_.params.workshopOrbGainMul[static_cast<size_t>(focusOrb)] * 100.0f));
            char buf[128];
            std::snprintf(buf, sizeof(buf), "%s · %s · 仰角 %+d° · 音量 %d%%",
                          sName, formatAzimuthChinese(ob.azDeg).c_str(), elInt, gPct);
            bottomTxt = buf;
            highlightPill = true;
        } else if (!wsOn) {
            if (gameOverlayEngaged_) {
                bottomTxt = "游戏自动预设生效中 · 拖动圆点或滑块立即切回工坊";
            } else {
                bottomTxt = "空间音效已关闭（原声直通）· 点左上角或按快捷键开启";
            }
        } else {
            bottomTxt = (width < dp(380.0f))
                ? "左键拖方向 · 右键拖高度 · 滚轮音量 · 双击归位"
                : "左键拖动圆点调方向 · 右键拖高度 · 滚轮调音量 · 双击归位";
        }

        const std::string trTxt = TruncateUtf8ToWidth(bottomTxt, width - dp(12.0f));
        const ImVec2 ts = ImGui::CalcTextSize(trTxt.c_str());
        const float yBot = p0.y + height - hintH + (hintH - ts.y) * 0.5f;
        const float xBot = p0.x + (width - ts.x) * 0.5f;
        if (highlightPill) {
            const float padH = dp(12.0f), padV = dp(4.0f);
            const ImVec2 bp0(xBot - padH, yBot - padV);
            const ImVec2 bp1(xBot + ts.x + padH, yBot + ts.y + padV);
            dl->AddRectFilled(bp0, bp1, IM_COL32(20, 32, 54, 225), (bp1.y - bp0.y) * 0.5f);
            dl->AddRect(bp0, bp1, IM_COL32(38, 216, 246, 155), (bp1.y - bp0.y) * 0.5f);
            dl->AddText(ImVec2(xBot, yBot), kColCyanBright, trTxt.c_str());
        } else {
            dl->AddText(ImVec2(xBot, yBot), kColTextMuted, trTxt.c_str());
        }
        ImGui::PopFont();
    }

    return changed;
}

// =============================================================================
// CLEAN TWO-COLUMN WORKSHOP PAGE (5TH PEER SCENE + GUIDED 2-STEP AI STUDIO)
// =============================================================================

void SpatialStageApp::renderPageWorkshop(float width, float height) {
    wsUi_.liveTel = engine_.readWorkshopTelemetryUi();
    const float dtUi = std::clamp(ImGui::GetIO().DeltaTime, 0.001f, 0.1f);
    wsUi_.orbTrailAccumSec += dtUi;
    if (wsUi_.orbTrailAccumSec >= 0.045f) {
        wsUi_.orbTrailAccumSec = 0.0f;
        wsUi_.orbHistoryHead = (wsUi_.orbHistoryHead + 1) % WorkshopUiState::kTrailLen;
        wsUi_.orbHistory[static_cast<size_t>(wsUi_.orbHistoryHead)] = wsUi_.liveTel.objects;
    }
    if (wsUi_.toastTimerSec > 0.0f) {
        wsUi_.toastTimerSec = std::max(0.0f, wsUi_.toastTimerSec - dtUi);
    }

    ImGui::BeginChild("##page_workshop", ImVec2(width, height), ImGuiChildFlags_None,
                      ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    ImDrawList* dl = ImGui::GetWindowDrawList();

    const bool compact   = (height < dp(565.0f));
    const bool narrow    = (width < dp(960.0f));
    const float padX     = narrow ? dp(18.0f) : dp(30.0f);
    const float topY     = compact ? dp(10.0f) : dp(14.0f);
    const float botPad   = dp(12.0f);
    const float contentW = std::max(dp(580.0f), width - padX * 2.0f);
    const float colH     = std::max(dp(300.0f), height - topY - botPad);
    const float colGap   = narrow ? dp(16.0f) : dp(24.0f);
    const float leftW    = std::round((contentW - colGap) * (narrow ? 0.405f : 0.42f));
    const float rightX   = padX + leftW + colGap;
    const float rightW   = std::max(dp(360.0f), contentW - leftW - colGap);

    const bool bypassedGlobal = !config_.params.spatialEnabled;
    const bool wsRunning      = config_.params.workshopEnabled && config_.params.spatialEnabled && !gameOverlayEngaged_;

    const auto& builtins = getBuiltinWorkshopPresets();
    const bool isUserPresetSelected = (wsUi_.activeDevPresetIdx < 0) &&
                                      (config_.workshopPresetIndex >= static_cast<int>(builtins.size()));
    const std::string& exportSrc = !wsUi_.activeCleanCode.empty() ? wsUi_.activeCleanCode : std::string(wsUi_.codeBuf.data());

    auto resumeWorkshopIfSuspended = [&]() {
        if (gameOverlayEngaged_) {
            gamePresetResolver_.notifyUserManualWorkshopChange(true, appMonotonicMs());
            gameOverlayEngaged_ = false;
            applyActiveSceneToParams();
        }
    };

    // =========================================================================
    // LEFT COLUMN: [Global Spatial Toggle + Status + Reset] + 3D Interactive Dome + Params
    // =========================================================================
    {
        const float hdrH = dp(36.0f);
        ImGui::PushFont(fonts_.regular, typo::kControl);
        const char* togOnLbl  = (leftW < dp(370.0f)) ? "开" : "已开启";
        const char* togOffLbl = (leftW < dp(370.0f)) ? "关" : "已关闭";
        const float toggleW   = CalcDolbyToggleWidth(togOnLbl, togOffLbl, dpiScale_);
        bool spOn = config_.params.spatialEnabled;
        ImGui::SetCursorPos(ImVec2(padX, topY + (hdrH - dp(28.0f)) * 0.5f));
        if (DolbyToggle("##ws_global_spatial_toggle", &spOn, togOnLbl, togOffLbl, dpiScale_)) {
            toggleSpatialEnabled(true);
        }
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
            const std::string hkTip = "全局空间环绕声总开关（快捷键 " +
                TrayAndHotkey::formatHotkeyLabel(config_.hotkeyModifiers, config_.hotkeyVk) + "）";
            DolbyTooltip(hkTip.c_str(), dpiScale_);
        }
        ImGui::PopFont();

        ImGui::PushFont(fonts_.regular, typo::kAction);
        const float btnRstW = std::max(dp(64.0f), ImGui::CalcTextSize("重置").x + dp(22.0f));
        const bool hasMods  = isWorkshopModifiedFromDefault();
        ImGui::SetCursorPos(ImVec2(padX + leftW - btnRstW, topY + dp(1.0f)));
        if (!hasMods) ImGui::BeginDisabled();
        if (DolbyOutlineButton("重置##ws_reset", ImVec2(btnRstW, dp(34.0f)), dpiScale_, hasMods)) {
            resetWorkshopOrbOffsets();
            for (size_t i = 0; i < wsUi_.activeParams.size() && i < static_cast<size_t>(kMaxWorkshopParams); ++i) {
                config_.params.workshopParams[i] = wsUi_.activeParams[i].defaultVal;
                if (wsUi_.activeDevPresetIdx < 0) {
                    config_.workshopSavedParams[i] = wsUi_.activeParams[i].defaultVal;
                }
            }
            pushParamsAndSave(true);
            wsUi_.toastText     = "已恢复默认参数与声源位置";
            wsUi_.toastCol      = kColCyan;
            wsUi_.toastTimerSec = 2.5f;
        }
        if (!hasMods) ImGui::EndDisabled();
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled | ImGuiHoveredFlags_DelayShort)) {
            DolbyTooltip(hasMods ? "恢复当前预设默认滑块数值与声源位置" : "当前已是默认参数与声源位置", dpiScale_);
        }
        ImGui::PopFont();

        // Concise vertically-centered live status pill between Toggle and [重置]
        const float pillX = padX + toggleW + dp(10.0f);
        const float pillMaxW = (padX + leftW - btnRstW - dp(8.0f)) - pillX;
        if (pillMaxW >= dp(86.0f)) {
            ImGui::PushFont(fonts_.regular, typo::kCaptionTight);
            std::string statusTxt;
            ImU32 statusCol = kColTextSecondary;
            if (!wsUi_.lastCompileOk || wsUi_.liveTel.faulted) {
                statusTxt = "脚本异常 · 已保护";
                statusCol = kColRed;
            } else if (bypassedGlobal) {
                statusTxt = "原声直通 · 已关闭";
                statusCol = kColTextSecondary;
            } else if (gameOverlayEngaged_) {
                statusTxt = "游戏预设暂挂中";
                statusCol = kColAmber;
            } else if (wsUi_.liveTel.limited) {
                statusTxt = std::to_string(wsUi_.liveTel.objectCount) + " 声源 · 响度保护";
                statusCol = kColAmber;
            } else if (wsUi_.liveTel.inputChannels >= 6) {
                const std::string chPfx = (wsUi_.liveTel.inputChannels == 6) ? "5.1 · " : "7.1 · ";
                statusTxt = chPfx + std::to_string(wsUi_.liveTel.objectCount) + " 声源";
                statusCol = kColGreen;
            } else {
                statusTxt = std::to_string(wsUi_.liveTel.objectCount) + " 个 3D 声源";
                statusCol = kColViolet;
            }
            const std::string trPill = TruncateUtf8ToWidth(statusTxt, pillMaxW - dp(20.0f));
            const float pillH = ImGui::GetTextLineHeight() + dp(8.0f);
            const ImVec2 winP0 = ImGui::GetWindowPos();
            DrawStatusPill(dl, ImVec2(winP0.x + pillX, winP0.y + topY + (hdrH - pillH) * 0.5f),
                           trPill.c_str(), statusCol, dpiScale_);
            ImGui::PopFont();
        }

        const size_t nPCheck = wsUi_.activeParams.size();
        const bool twoColsP  = (nPCheck >= 3 && leftW >= dp(308.0f));
        const int pRows      = (nPCheck == 0) ? 1 : (twoColsP ? static_cast<int>((nPCheck + 1) / 2) : static_cast<int>(nPCheck));
        const float paramCardH = std::min(compact ? dp(164.0f) : dp(192.0f),
                                          std::max(dp(116.0f), colH * 0.42f));
        const float domeGap    = dp(8.0f);
        const float domeY      = topY + hdrH + dp(4.0f);
        const float domeH      = std::max(dp(128.0f), colH - (hdrH + dp(4.0f)) - paramCardH - domeGap);

        ImGui::SetCursorPos(ImVec2(padX, domeY));
        if (drawWorkshopDome(leftW, domeH)) {
            pushParamsAndSave(false);
        }

        // Left-Bottom Macro Parameters Card
        const float pCardY = domeY + domeH + domeGap;
        ImGui::SetCursorPos(ImVec2(padX, pCardY));
        const ImGuiWindowFlags pCardFlags = (pRows > 2)
            ? ImGuiWindowFlags_None
            : (ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
        if (!wsRunning) {
            ImGui::PushStyleVar(ImGuiStyleVar_Alpha, 0.76f);
        }
        ImGui::BeginChild("##ws_params_card", ImVec2(leftW, paramCardH), ImGuiChildFlags_None, pCardFlags);
        {
            ImDrawList* pdl = ImGui::GetWindowDrawList();
            const ImVec2 p0 = ImGui::GetWindowPos();
            const ImVec2 p1(p0.x + leftW, p0.y + paramCardH);
            pdl->AddRectFilled(p0, p1, kColGlassBg, dp(12.0f));
            pdl->AddRect(p0, p1, wsRunning ? IM_COL32(139, 92, 246, 92) : kColHairline, dp(12.0f));

            const float padInX = (leftW < dp(360.0f)) ? dp(12.0f) : dp(16.0f);
            const float padInY = dp(10.0f);
            ImGui::SetCursorPos(ImVec2(padInX, padInY));
            ImGui::PushFont(fonts_.bold ? fonts_.bold : fonts_.regular, typo::kSectionHeader);
            ImGui::TextColored(ImVec4(0.93f, 0.96f, 1.0f, 1.0f), "音效参数微调");
            ImGui::PopFont();

            ImGui::SameLine();
            ImGui::PushFont(fonts_.regular, typo::kCaptionTight);
            const char* dblTip = "双击滑块归位";
            const float tipW = ImGui::CalcTextSize(dblTip).x;
            ImGui::SetCursorPos(ImVec2(leftW - padInX - tipW, padInY + dp(3.0f)));
            ImGui::TextDisabled("%s", dblTip);
            ImGui::PopFont();

            const size_t nP = wsUi_.activeParams.size();
            const float innerW = leftW - padInX * 2.0f - (pRows > 2 ? dp(10.0f) : 0.0f);
            if (nP == 0) {
                ImGui::SetCursorPos(ImVec2(padInX, padInY + dp(40.0f)));
                ImGui::PushFont(fonts_.regular, typo::kBody);
                DrawWrappedTextUtf8("当前脚本未声明可调滑块（在脚本顶部写 param(...) 即可自动生成）",
                                    innerW, ImVec4(0.56f, 0.62f, 0.72f, 0.95f), dp(3.0f));
                ImGui::PopFont();
            } else {
                const float colGapP = (leftW < dp(360.0f)) ? dp(12.0f) : dp(18.0f);
                const float colW    = twoColsP ? (innerW - colGapP) * 0.5f : innerW;
                const float startY  = padInY + dp(32.0f);
                const float rowH    = (pRows <= 2)
                    ? std::max(dp(48.0f), (paramCardH - startY - dp(6.0f)) / static_cast<float>(std::max(1, pRows)))
                    : dp(54.0f);
                const float lblFont = (twoColsP && colW < dp(195.0f)) ? typo::kCaptionTight
                                    : ((twoColsP && leftW < dp(470.0f)) ? typo::kCaption : typo::kAction);
                bool paramChanged = false;

                for (size_t i = 0; i < nP && i < static_cast<size_t>(kMaxWorkshopParams); ++i) {
                    const auto& sp = wsUi_.activeParams[i];
                    const int col  = twoColsP ? static_cast<int>(i % 2) : 0;
                    const int row  = twoColsP ? static_cast<int>(i / 2) : static_cast<int>(i);
                    const float x0 = padInX + col * (colW + colGapP);
                    const float y0 = startY + row * rowH;

                    ImGui::PushID(static_cast<int>(i));
                    float& val = config_.params.workshopParams[i];
                    ImGui::SetCursorPos(ImVec2(x0, y0));
                    ImGui::PushFont(fonts_.regular, lblFont);

                    if (sp.isToggle) {
                        const float tw = CalcDolbyToggleWidth("开", "关", dpiScale_);
                        const std::string lbl = TruncateUtf8ToWidth(sp.label, std::max(dp(40.0f), colW - tw - dp(8.0f)));
                        ImGui::TextColored(ImVec4(0.86f, 0.91f, 0.98f, 1.0f), "%s", lbl.c_str());
                        if (lbl != sp.label && ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
                            DolbyTooltip(sp.label, dpiScale_);
                        }
                        bool bVal = (val > 0.5f);
                        ImGui::SameLine();
                        ImGui::SetCursorPos(ImVec2(x0 + colW - tw, y0 - dp(1.0f)));
                        if (DolbyToggle("##ws_ptog", &bVal, "开", "关", dpiScale_)) {
                            val = bVal ? 1.0f : 0.0f;
                            paramChanged = true;
                        }
                    } else {
                        char vbuf[32];
                        if (std::abs(sp.maxVal - sp.minVal) >= 20.0f) {
                            std::snprintf(vbuf, sizeof(vbuf), "%.0f", val);
                        } else {
                            std::snprintf(vbuf, sizeof(vbuf), "%.2f", val);
                        }
                        const float vw = ImGui::CalcTextSize(vbuf).x;
                        const std::string lbl = TruncateUtf8ToWidth(sp.label, std::max(dp(40.0f), colW - vw - dp(8.0f)));
                        ImGui::TextColored(ImVec4(0.86f, 0.91f, 0.98f, 1.0f), "%s", lbl.c_str());
                        if (lbl != sp.label && ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
                            DolbyTooltip(sp.label, dpiScale_);
                        }
                        ImGui::SameLine();
                        ImGui::SetCursorPosX(x0 + colW - vw);
                        ImGui::TextColored(ImVec4(0.38f, 0.86f, 0.98f, 1.0f), "%s", vbuf);

                        ImGui::SetCursorPos(ImVec2(x0, y0 + dp(23.0f)));
                        if (DolbyHSlider("##ws_psld", colW, &val, sp.minVal, sp.maxVal, sp.defaultVal, dpiScale_)) {
                            paramChanged = true;
                        }
                    }
                    ImGui::PopFont();
                    ImGui::PopID();
                }
                if (pRows > 2) {
                    ImGui::SetCursorPos(ImVec2(padInX, startY + pRows * rowH));
                    ImGui::Dummy(ImVec2(1.0f, dp(8.0f)));
                }

                if (paramChanged) {
                    resumeWorkshopIfSuspended();
                    if (wsUi_.activeDevPresetIdx < 0) {
                        config_.workshopSavedParams = config_.params.workshopParams;
                        config_.workshopHasSavedParams = true;
                        config_.workshopParamSig = computeWorkshopParamSig(wsUi_.activeTitle, wsUi_.activeParams);
                    }
                    pushParamsAndSave(false);
                }
            }
        }
        ImGui::EndChild();
        if (!wsRunning) {
            ImGui::PopStyleVar();
        }
    }

    // =========================================================================
    // RIGHT COLUMN: SINGLE UNIFIED STUDIO CARD
    //   ZONE 1: Ready-to-Run Presets (Dropdown + 1-click pills + optional DEV audition bar)
    //   ZONE 2: Clear 2-Step AI Workflow (① Large Word-Wrapped Prompt Box -> ② WYSIWYG Script Box)
    // =========================================================================
    ImGui::SetCursorPos(ImVec2(rightX, topY));
    ImGui::BeginChild("##ws_studio_card", ImVec2(rightW, colH), ImGuiChildFlags_None,
                      ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    {
        ImDrawList* cdl = ImGui::GetWindowDrawList();
        const ImVec2 p0 = ImGui::GetWindowPos();
        const ImVec2 p1(p0.x + rightW, p0.y + colH);
        cdl->AddRectFilled(p0, p1, kColGlassBg, dp(12.0f));
        cdl->AddRect(p0, p1, kColHairlineMid, dp(12.0f));

        const float px = narrow ? dp(14.0f) : dp(18.0f);
        const float py = compact ? dp(11.0f) : dp(15.0f);
        const float innerW = rightW - px * 2.0f;
        const bool tightRight = (innerW < dp(480.0f));
        float curY = py;

        // Helper: copy share card to clipboard (used by [分享] button or narrow [更多] menu)
        auto copyShareCard = [&]() {
            const std::string card = exportWorkshopShareCard(
                exportSrc, wsUi_.activeTitle, wsUi_.activeAuthor,
                wsUi_.activeCategory, wsUi_.activeDesc,
                wsUi_.activeParams, config_.params.workshopParams,
                &config_.params.workshopOrbAzOffsetDeg,
                &config_.params.workshopOrbElOffsetDeg,
                &config_.params.workshopOrbGainMul);
            if (writeWin32ClipboardUtf8(hwnd_, card)) {
                wsUi_.toastText     = "已复制分享卡，好友粘贴即可同款听歌";
                wsUi_.toastCol      = kColCyanBright;
                wsUi_.toastTimerSec = 3.5f;
            }
        };

        // Helper: crisp numbered circular step badge (1 / 2)
        auto drawStepBadge = [&](float localX, float localCenterY, const char* numStr, bool activeStep) -> float {
            const float r = dp(11.0f);
            const ImVec2 cc(p0.x + localX + r, p0.y + localCenterY);
            const ImU32 fillCol = activeStep ? IM_COL32(38, 216, 246, 56) : IM_COL32(139, 92, 246, 36);
            const ImU32 ringCol = activeStep ? IM_COL32(38, 216, 246, 220) : IM_COL32(167, 139, 250, 155);
            const ImU32 txtCol  = activeStep ? kColCyanBright : kColTextPrimary;
            cdl->AddCircleFilled(cc, r, fillCol, 20);
            cdl->AddCircle(cc, r, ringCol, 20, dp(1.2f));
            ImGui::PushFont(fonts_.mono ? fonts_.mono : fonts_.regular, typo::kCaptionTight);
            const ImVec2 nts = ImGui::CalcTextSize(numStr);
            cdl->AddText(ImVec2(cc.x - nts.x * 0.5f, cc.y - nts.y * 0.5f - dp(0.5f)), txtCol, numStr);
            ImGui::PopFont();
            return r * 2.0f;
        };

        // ---------------------------------------------------------------------
        // ZONE 1A: Preset Dropdown + [收藏] ([分享] on wide) [更多 ▾]
        //          ([删除] safely lives inside [更多] -> zero overlap even at 1020x670!)
        // ---------------------------------------------------------------------
        const bool showShareInline = (innerW >= dp(475.0f));
        ImGui::PushFont(fonts_.regular, typo::kCaption);
        const float bGap     = dp(6.0f);
        const float btnSaveW = std::max(dp(56.0f), ImGui::CalcTextSize("收藏").x + dp(18.0f));
        const float btnShrW  = showShareInline ? std::max(dp(56.0f), ImGui::CalcTextSize("分享").x + dp(18.0f)) : 0.0f;
        const float btnMoreW = std::max(dp(56.0f), ImGui::CalcTextSize("更多").x + dp(18.0f));
        const float rightActW = btnSaveW + bGap + (showShareInline ? (btnShrW + bGap) : 0.0f) + btnMoreW;
        ImGui::PopFont();

        ImGui::PushFont(fonts_.bold ? fonts_.bold : fonts_.regular, typo::kSectionHeader);
        const char* pTitle = "精选音效";
        const float pTitleW = ImGui::CalcTextSize(pTitle).x;
        const float pTitleH = ImGui::GetTextLineHeight();
        ImGui::PopFont();

        const float comboX = px + pTitleW + dp(10.0f);
        const float comboW = std::max(dp(96.0f), innerW - pTitleW - dp(10.0f) - rightActW - dp(8.0f));

        ImGui::PushFont(fonts_.regular, typo::kAction);
        ImGui::SetCursorPos(ImVec2(comboX, curY));
        ImGui::SetNextItemWidth(comboW);
        ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 1.0f);
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(dp(10.0f), dp(5.5f)));
        ImGui::PushStyleVar(ImGuiStyleVar_PopupRounding, dp(10.0f));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(dp(12.0f), dp(10.0f)));
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(dp(10.0f), dp(7.0f)));
        ImGui::PushStyleColor(ImGuiCol_PopupBg, ImVec4(0.067f, 0.086f, 0.133f, 0.985f));
        ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0.149f, 0.847f, 0.965f, 0.40f));
        const float topBtnH = ImGui::GetFrameHeight();
        const std::string previewLbl = activeWorkshopTitle();
        if (ImGui::BeginCombo("##ws_preset_combo", previewLbl.c_str(), ImGuiComboFlags_HeightLarge)) {
            if (wsUi_.hasDraft) {
                const bool sel = (wsUi_.activeDevPresetIdx < 0 && config_.workshopPresetIndex == -1);
                if (ImGui::Selectable("我的最新创作（自动暂存）##ws_draft", sel)) {
                    loadWorkshopPresetByIndex(-1, /*autoEnable=*/true);
                }
                ImGui::Separator();
            }
            ImGui::PushFont(fonts_.regular, typo::kCaptionTight);
            ImGui::TextDisabled("官方精选（点击即刻运行）");
            ImGui::PopFont();
            for (int i = 0; i < static_cast<int>(builtins.size()); ++i) {
                const auto& bp = builtins[static_cast<size_t>(i)];
                const std::string itemLbl = "[" + bp.category + "]  " + bp.title + "##ws_bi_" + std::to_string(i);
                const bool sel = (wsUi_.activeDevPresetIdx < 0 && config_.workshopPresetIndex == i);
                if (ImGui::Selectable(itemLbl.c_str(), sel)) {
                    loadWorkshopPresetByIndex(i, /*autoEnable=*/true);
                }
            }
            if (!wsUi_.userPresets.empty()) {
                ImGui::Separator();
                ImGui::PushFont(fonts_.regular, typo::kCaptionTight);
                ImGui::TextDisabled("我的收藏");
                ImGui::PopFont();
                for (int u = 0; u < static_cast<int>(wsUi_.userPresets.size()); ++u) {
                    const int idx = static_cast<int>(builtins.size()) + u;
                    const auto& up = wsUi_.userPresets[static_cast<size_t>(u)];
                    const std::string itemLbl = "[收藏]  " + up.title + "##ws_usr_" + std::to_string(u);
                    const bool sel = (wsUi_.activeDevPresetIdx < 0 && config_.workshopPresetIndex == idx);
                    if (ImGui::Selectable(itemLbl.c_str(), sel)) {
                        loadWorkshopPresetByIndex(idx, /*autoEnable=*/true);
                    }
                }
            }
            ImGui::EndCombo();
        }
        ImGui::PopStyleColor(2);
        ImGui::PopStyleVar(5);
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort) && !wsUi_.activeDesc.empty()) {
            DolbyTooltip(wsUi_.activeDesc.c_str(), dpiScale_, 420.0f);
        }
        ImGui::PopFont();

        // Vertically centered "精选音效" label
        ImGui::SetCursorPos(ImVec2(px, curY + (topBtnH - pTitleH) * 0.5f));
        ImGui::PushFont(fonts_.bold ? fonts_.bold : fonts_.regular, typo::kSectionHeader);
        ImGui::Text("%s", pTitle);
        ImGui::PopFont();

        // Compact right action cluster: [收藏] ([分享]) [更多]
        ImGui::PushFont(fonts_.regular, typo::kCaption);
        float rx = px + innerW - rightActW;
        ImGui::SetCursorPos(ImVec2(rx, curY));
        if (DolbyOutlineButton("收藏##ws_fav", ImVec2(btnSaveW, topBtnH), dpiScale_)) {
            const std::string card = exportWorkshopShareCard(
                exportSrc, wsUi_.activeTitle, "我的收藏",
                "我的收藏", wsUi_.activeDesc,
                wsUi_.activeParams, config_.params.workshopParams,
                &config_.params.workshopOrbAzOffsetDeg,
                &config_.params.workshopOrbElOffsetDeg,
                &config_.params.workshopOrbGainMul);
            std::wstring savedPath;
            if (!smokeTestMode_ && saveUserWorkshopPreset(activeWorkshopTitle(), card, &savedPath)) {
                refreshUserWorkshopPresets();
                for (size_t u = 0; u < wsUi_.userPresets.size(); ++u) {
                    if (wsUi_.userPresets[u].filePath == savedPath) {
                        config_.workshopPresetIndex = static_cast<int>(builtins.size() + u);
                        wsUi_.activeDevPresetIdx = -1;
                        break;
                    }
                }
                wsUi_.activeCategory = "我的收藏";
                wsUi_.activeAuthor   = "我的收藏";
                pushParamsAndSave(true);
                wsUi_.toastText     = "已收藏到「我的收藏」";
                wsUi_.toastCol      = kColGreen;
                wsUi_.toastTimerSec = 3.2f;
            }
        }
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
            DolbyTooltip("收藏当前脚本、滑块数值与声源摆位", dpiScale_);
        }
        rx += btnSaveW + bGap;

        if (showShareInline) {
            ImGui::SetCursorPos(ImVec2(rx, curY));
            if (DolbyOutlineButton("分享##ws_share", ImVec2(btnShrW, topBtnH), dpiScale_)) {
                copyShareCard();
            }
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
                DolbyTooltip("复制音效分享卡（含当前微调参数与拖拽摆位）", dpiScale_);
            }
            rx += btnShrW + bGap;
        }

        ImGui::SetCursorPos(ImVec2(rx, curY));
        if (DolbyOutlineButton("更多##ws_more", ImVec2(btnMoreW, topBtnH), dpiScale_, config_.workshopDevMode)) {
            ImGui::OpenPopup("##ws_more_menu");
        }
        ImGui::PushStyleVar(ImGuiStyleVar_PopupRounding, dp(10.0f));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(dp(12.0f), dp(10.0f)));
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(dp(10.0f), dp(8.0f)));
        ImGui::PushStyleColor(ImGuiCol_PopupBg, ImVec4(0.067f, 0.086f, 0.133f, 0.985f));
        ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0.149f, 0.847f, 0.965f, 0.40f));
        if (ImGui::BeginPopup("##ws_more_menu")) {
            if (!showShareInline) {
                if (ImGui::MenuItem("复制音效分享卡...")) {
                    copyShareCard();
                }
            }
            if (isUserPresetSelected) {
                ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.98f, 0.52f, 0.52f, 1.0f));
                if (ImGui::MenuItem("删除当前收藏预设")) {
                    const size_t uIdx = static_cast<size_t>(config_.workshopPresetIndex - static_cast<int>(builtins.size()));
                    if (uIdx < wsUi_.userPresets.size()) {
                        deleteUserWorkshopPreset(wsUi_.userPresets[uIdx].filePath);
                        refreshUserWorkshopPresets();
                        loadWorkshopPresetByIndex(0, /*autoEnable=*/true);
                        wsUi_.toastText     = "已删除收藏预设";
                        wsUi_.toastCol      = kColAmber;
                        wsUi_.toastTimerSec = 2.5f;
                    }
                }
                ImGui::PopStyleColor();
                ImGui::Separator();
            }
            if (ImGui::MenuItem("导入本地 .ssfx / .lua 文件...")) {
                openWorkshopSsfxFileDialog();
            }
            if (ImGui::MenuItem("导出当前音效为 .ssfx 文件...")) {
                saveWorkshopSsfxFileDialog();
            }
            ImGui::Separator();
            if (ImGui::MenuItem("开发者试听模式（全部 44 条提示词）", nullptr, config_.workshopDevMode)) {
                config_.workshopDevMode = !config_.workshopDevMode;
                pushParamsAndSave(true);
            }
            ImGui::EndPopup();
        }
        ImGui::PopStyleColor(2);
        ImGui::PopStyleVar(3);
        ImGui::PopFont();

        curY += topBtnH + (compact ? dp(8.0f) : dp(10.0f));

        // ---------------------------------------------------------------------
        // ZONE 1B: SINGLE UNIFIED SET OF 1-CLICK DIRECT-RUN GLASS PILLS!
        // ---------------------------------------------------------------------
        {
            const float pillH   = compact ? dp(28.0f) : dp(30.0f);
            const float pillGap = dp(7.0f);
            static constexpr int kQuickIdx[] = { 0, 1, 2, 3, 7, 5 };
            ImGui::PushFont(fonts_.regular, typo::kCaptionTight);

            float cx = px;
            const float maxRightX = px + innerW;
            for (int q : kQuickIdx) {
                if (q >= static_cast<int>(builtins.size())) continue;
                const auto& bp = builtins[static_cast<size_t>(q)];
                const char* sLbl = bp.shortLabel.empty() ? bp.title.c_str() : bp.shortLabel.c_str();
                const ImVec2 lts = ImGui::CalcTextSize(sLbl);
                const float pw = std::ceil(lts.x + dp(18.0f));
                if (cx + pw > maxRightX + dp(1.0f)) break;

                ImGui::SetCursorPos(ImVec2(cx, curY));
                const ImVec2 cp0 = ImGui::GetCursorScreenPos();
                const ImVec2 cp1(cp0.x + pw, cp0.y + pillH);
                const std::string bid = "##ws_run_pill_" + std::to_string(q);
                const bool clicked = ImGui::InvisibleButton(bid.c_str(), ImVec2(pw, pillH));
                const bool hov = ImGui::IsItemHovered();
                const bool isSel = (wsUi_.activeDevPresetIdx < 0) &&
                                   (config_.workshopPresetIndex == q) &&
                                   wsRunning;

                const ImU32 bgCol = isSel ? IM_COL32(139, 92, 246, hov ? 72 : 52)
                                  : (hov ? IM_COL32(38, 216, 246, 30) : IM_COL32(255, 255, 255, 11));
                const ImU32 bdCol = isSel ? IM_COL32(167, 139, 250, 195)
                                  : (hov ? IM_COL32(38, 216, 246, 155) : IM_COL32(255, 255, 255, 28));
                const ImU32 txCol = isSel ? kColTextPrimary
                                  : (hov ? kColCyanBright : kColTextSecondary);

                const float r = pillH * 0.5f;
                cdl->AddRectFilled(cp0, cp1, bgCol, r);
                cdl->AddRect(cp0, cp1, bdCol, r, 0, 1.0f);
                cdl->AddText(ImVec2(cp0.x + (pw - lts.x) * 0.5f, cp0.y + (pillH - lts.y) * 0.5f),
                             txCol, sLbl);

                if (hov) {
                    ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
                    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
                        DolbyTooltip(bp.desc.c_str(), dpiScale_, 380.0f);
                    }
                }
                if (clicked) {
                    loadWorkshopPresetByIndex(q, /*autoEnable=*/true);
                    wsUi_.toastText     = "已切换：" + bp.title;
                    wsUi_.toastCol      = kColGreen;
                    wsUi_.toastTimerSec = 2.6f;
                }
                cx += pw + pillGap;
            }
            ImGui::PopFont();
            curY += pillH + (compact ? dp(8.0f) : dp(10.0f));
        }

        // ---------------------------------------------------------------------
        // OPTIONAL DEVELOPER AUDITION BAR (ALL 44 BENCHMARK PROMPTS T01-T44!)
        // ---------------------------------------------------------------------
        if (config_.workshopDevMode) {
            const auto& devs = getDevBenchmarkWorkshopPresets();
            const int nDevs = static_cast<int>(devs.size());
            ImGui::PushFont(fonts_.regular, typo::kCaption);
            const float stepBtnW = dp(32.0f);
            const float badgeW   = dp(46.0f);
            const float devGap   = dp(6.0f);
            const float devComboW = std::max(dp(140.0f), innerW - badgeW - stepBtnW * 2.0f - devGap * 3.0f);

            std::string devPreview = "开发试听库（44 条全量实现，含 7.1 原生旋转...）";
            if (wsUi_.activeDevPresetIdx >= 0 && wsUi_.activeDevPresetIdx < nDevs) {
                const auto& curD = devs[static_cast<size_t>(wsUi_.activeDevPresetIdx)];
                devPreview = std::string(curD.id) + " · " + curD.title +
                             "  (" + std::to_string(wsUi_.activeDevPresetIdx + 1) + "/" + std::to_string(nDevs) + ")";
            }

            ImGui::SetCursorPos(ImVec2(px + badgeW + devGap, curY));
            ImGui::SetNextItemWidth(devComboW);
            ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 1.0f);
            ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(dp(10.0f), dp(5.0f)));
            ImGui::PushStyleVar(ImGuiStyleVar_PopupRounding, dp(10.0f));
            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(dp(12.0f), dp(10.0f)));
            ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(dp(10.0f), dp(6.0f)));
            ImGui::PushStyleColor(ImGuiCol_PopupBg, ImVec4(0.067f, 0.086f, 0.133f, 0.985f));
            ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0.984f, 0.749f, 0.141f, 0.55f));
            const float devFrameH = ImGui::GetFrameHeight();
            if (ImGui::BeginCombo("##ws_dev_combo", devPreview.c_str(), ImGuiComboFlags_HeightLargest)) {
                const char* lastGrp = nullptr;
                for (int i = 0; i < nDevs; ++i) {
                    const auto& d = devs[static_cast<size_t>(i)];
                    if (!lastGrp || std::strcmp(lastGrp, d.group) != 0) {
                        if (lastGrp) ImGui::Separator();
                        ImGui::PushFont(fonts_.regular, typo::kCaptionTight);
                        ImGui::TextColored(d.isBoundaryApprox ? ImVec4(0.98f, 0.78f, 0.34f, 1.0f)
                                                              : ImVec4(0.55f, 0.85f, 0.98f, 1.0f),
                                           "%s", d.group);
                        ImGui::PopFont();
                        lastGrp = d.group;
                    }
                    const std::string lbl = std::string(d.id) + "  " + d.title + "##dev_item_" + std::to_string(i);
                    const bool sel = (wsUi_.activeDevPresetIdx == i);
                    if (ImGui::Selectable(lbl.c_str(), sel)) {
                        loadWorkshopDevPresetByIndex(i, /*autoEnable=*/true);
                    }
                    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
                        DolbyTooltip(d.userPrompt, dpiScale_, 420.0f);
                    }
                }
                ImGui::EndCombo();
            }
            ImGui::PopStyleColor(2);
            ImGui::PopStyleVar(5);

            // Crisp amber DEV tag pill aligned to exact devFrameH
            const ImVec2 dp0(p0.x + px, p0.y + curY + dp(2.0f));
            const float devPillH = devFrameH - dp(4.0f);
            cdl->AddRectFilled(dp0, ImVec2(dp0.x + badgeW, dp0.y + devPillH), IM_COL32(251, 191, 36, 36), dp(6.0f));
            cdl->AddRect(dp0, ImVec2(dp0.x + badgeW, dp0.y + devPillH), IM_COL32(251, 191, 36, 150), dp(6.0f));
            const ImVec2 dts = ImGui::CalcTextSize("DEV");
            cdl->AddText(ImVec2(dp0.x + (badgeW - dts.x) * 0.5f, dp0.y + (devPillH - dts.y) * 0.5f),
                         kColAmber, "DEV");

            // Prev / Next 1-click audition step buttons (< / >)
            const float stepX = px + badgeW + devGap + devComboW + devGap;
            ImGui::SetCursorPos(ImVec2(stepX, curY));
            if (DolbyOutlineButton("<##ws_dev_prev", ImVec2(stepBtnW, devFrameH), dpiScale_)) {
                const int prev = (wsUi_.activeDevPresetIdx <= 0) ? (nDevs - 1) : (wsUi_.activeDevPresetIdx - 1);
                loadWorkshopDevPresetByIndex(prev, /*autoEnable=*/true);
            }
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) DolbyTooltip("试听上一条提示词", dpiScale_);

            ImGui::SetCursorPos(ImVec2(stepX + stepBtnW + devGap, curY));
            if (DolbyOutlineButton(">##ws_dev_next", ImVec2(stepBtnW, devFrameH), dpiScale_)) {
                const int next = (wsUi_.activeDevPresetIdx < 0 || wsUi_.activeDevPresetIdx + 1 >= nDevs)
                                     ? 0 : (wsUi_.activeDevPresetIdx + 1);
                loadWorkshopDevPresetByIndex(next, /*autoEnable=*/true);
            }
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) DolbyTooltip("试听下一条提示词", dpiScale_);

            ImGui::PopFont();
            curY += devFrameH + (compact ? dp(7.0f) : dp(9.0f));
        }

        // Crisp 1px Hairline Divider separating Ready-to-Run Presets from Guided 2-Step AI Studio
        cdl->AddLine(ImVec2(p0.x + px, p0.y + curY), ImVec2(p0.x + px + innerW, p0.y + curY), kColHairline, 1.0f);
        curY += (compact ? dp(8.0f) : dp(11.0f));

        // ---------------------------------------------------------------------
        // ZONE 2A: STEP 1 — Write idea in big scrollable box & Copy Prompt to AI
        // ---------------------------------------------------------------------
        const float stepHdrH = compact ? dp(32.0f) : dp(34.0f);
        const float stepFont = tightRight ? typo::kCaption : typo::kAction;
        const bool hasErrStrip = (!wsUi_.lastCompileOk || wsUi_.liveTel.faulted);

        ImGui::PushFont(fonts_.regular, stepFont);
        const float copyW = std::max(dp(112.0f), ImGui::CalcTextSize("复制提示词").x + dp(22.0f));
        const float badge1W = drawStepBadge(px, curY + stepHdrH * 0.5f, "1", !wsUi_.highlightPasteStep);
        const float s1TxtX = px + badge1W + dp(8.0f);
        const float s1TxtMaxW = std::max(dp(80.0f), (px + innerW - copyW - dp(8.0f)) - s1TxtX);
        const char* s1Full = tightRight ? "写下想法，复制发给任意 AI"
                                        : "写下你想要的效果，复制发给任意 AI";
        const std::string s1Disp = TruncateUtf8ToWidth(s1Full, s1TxtMaxW);
        ImGui::SetCursorPos(ImVec2(s1TxtX, curY + (stepHdrH - ImGui::GetTextLineHeight()) * 0.5f));
        ImGui::TextColored(ImVec4(0.92f, 0.95f, 1.0f, 1.0f), "%s", s1Disp.c_str());
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
            DolbyTooltip("写下你想听的空间声场描述，点右侧「复制提示词」发送给任意 AI（如 ChatGPT / DeepSeek / 豆包 / Gemini）", dpiScale_, 400.0f);
        }

        ImGui::SetCursorPos(ImVec2(px + innerW - copyW, curY));
        if (DolbyOutlineButton("复制提示词##ws_copy_prompt", ImVec2(copyW, stepHdrH), dpiScale_,
                               !wsUi_.highlightPasteStep)) {
            const std::string prompt = buildWorkshopAiPrompt(wsUi_.promptBuf.data());
            if (writeWin32ClipboardUtf8(hwnd_, prompt)) {
                wsUi_.highlightPasteStep = true;
                wsUi_.toastText     = "已复制提示词！发给任意 AI 后，把回复复制回来点第 ② 步「粘贴并运行」";
                wsUi_.toastCol      = kColCyanBright;
                wsUi_.toastTimerSec = 5.0f;
            }
        }
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
            DolbyTooltip("自动包装你的想法与引擎规则，复制到剪贴板发给任意 AI", dpiScale_);
        }
        ImGui::PopFont();
        curY += stepHdrH + (compact ? dp(6.0f) : dp(8.0f));

        // Adaptive Large Word-Wrapped Multi-Line Prompt Input Box (scrollable, reserves room for Step 2 + Lua editor!)
        const float step2Overhead = stepHdrH + (compact ? dp(14.0f) : dp(18.0f)) + (hasErrStrip ? dp(44.0f) : 0.0f);
        const float availTwoBoxes = std::max(dp(120.0f), (colH - curY - py) - step2Overhead);
        const float minEditorReserve = compact ? dp(104.0f) : dp(156.0f);
        const float desiredPromptH   = compact ? dp(80.0f)  : dp(106.0f);
        const float maxAllowedPromptH = std::max(dp(56.0f), availTwoBoxes - minEditorReserve);
        const float promptH = std::clamp(desiredPromptH, dp(56.0f), maxAllowedPromptH);

        ImGui::SetCursorPos(ImVec2(px, curY));
        ImGui::PushID(wsUi_.promptEpoch);
        ImGui::PushFont(fonts_.regular, typo::kBody);
        ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 1.0f);
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(dp(12.0f), dp(8.0f)));
        ImGui::PushStyleColor(ImGuiCol_FrameBg, IM_COL32(9, 13, 22, 232));
        if (ImGui::InputTextMultiline("##ws_ai_prompt",
                                      wsUi_.promptBuf.data(), wsUi_.promptBuf.size(),
                                      ImVec2(innerW, promptH),
                                      ImGuiInputTextFlags_WordWrap)) {
            config_.workshopUserPrompt = wsUi_.promptBuf.data();
            configDirty_ = true;
        }
        const bool promptActive = ImGui::IsItemActive();
        const ImVec2 prMin = ImGui::GetItemRectMin();
        const ImVec2 prMax = ImGui::GetItemRectMax();
        ImGui::PopStyleColor();
        ImGui::PopStyleVar(2);

        // Crisp clipped placeholder inside empty unfocused multiline box (never mutates layout cursor!)
        if (wsUi_.promptBuf[0] == '\0' && !promptActive) {
            const char* ph = "用自然语言描述你想听的空间效果，例如：主唱固定在正前方，伴奏像流星一样绕着头顶旋转，鼓点越重声场越宽...";
            const ImVec2 pad(dp(12.0f), dp(8.0f));
            const ImVec2 clipMin(prMin.x + pad.x, prMin.y + pad.y);
            const ImVec2 clipMax(prMax.x - pad.x, prMax.y - pad.y);
            cdl->PushClipRect(clipMin, clipMax, true);
            cdl->AddText(ImGui::GetFont(), ImGui::GetFontSize(), clipMin,
                         IM_COL32(126, 140, 166, 175), ph, nullptr, std::max(dp(40.0f), clipMax.x - clipMin.x));
            cdl->PopClipRect();
        }
        ImGui::PopFont();
        ImGui::PopID();

        curY += promptH + (compact ? dp(9.0f) : dp(12.0f));

        // ---------------------------------------------------------------------
        // ZONE 2B: STEP 2 — Paste AI Reply & Run + Always-Active [运行]
        // ---------------------------------------------------------------------
        ImGui::PushFont(fonts_.regular, stepFont);
        const float pasteW = std::max(dp(110.0f), ImGui::CalcTextSize("粘贴并运行").x + dp(20.0f));
        const float runW   = std::max(dp(60.0f),  ImGui::CalcTextSize("运行").x + dp(22.0f));
        const float actGap = dp(7.0f);
        const float rightScriptBtnsW = pasteW + actGap + runW;

        const float badge2W = drawStepBadge(px, curY + stepHdrH * 0.5f, "2", wsUi_.highlightPasteStep);
        const float s2TxtX = px + badge2W + dp(8.0f);
        const float s2TxtMaxW = std::max(dp(64.0f), (px + innerW - rightScriptBtnsW - dp(8.0f)) - s2TxtX);
        const char* s2Raw = wsUi_.codeDirty
            ? (tightRight ? "已编辑源码 · 点右侧运行" : "已编辑源码 · 点右侧运行 (Ctrl+Enter)")
            : (tightRight ? "粘贴 AI 回复运行" : "复制 AI 回复，点右侧粘贴并运行");
        const std::string s2Disp = TruncateUtf8ToWidth(s2Raw, s2TxtMaxW);
        ImGui::SetCursorPos(ImVec2(s2TxtX, curY + (stepHdrH - ImGui::GetTextLineHeight()) * 0.5f));
        ImGui::TextColored(wsUi_.codeDirty ? ImVec4(0.98f, 0.80f, 0.34f, 1.0f)
                                           : ImVec4(0.92f, 0.95f, 1.0f, 1.0f),
                           "%s", s2Disp.c_str());
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
            DolbyTooltip("复制 AI 回复的整段内容（可带中文说明），点右侧「粘贴并运行」即刻生效；下方源码也支持直接修改后点「运行」", dpiScale_, 420.0f);
        }

        bool triggerRun = false;
        ImGui::SetCursorPos(ImVec2(px + innerW - rightScriptBtnsW, curY));
        if (DolbyOutlineButton("粘贴并运行##ws_paste_run", ImVec2(pasteW, stepHdrH), dpiScale_,
                               wsUi_.highlightPasteStep)) {
            const std::string clip = readWin32ClipboardUtf8(hwnd_);
            if (clip.empty()) {
                wsUi_.toastText     = "剪贴板为空，请先复制 AI 回复或音效分享卡";
                wsUi_.toastCol      = kColAmber;
                wsUi_.toastTimerSec = 3.5f;
            } else if (applyWorkshopScriptText(clip, /*autoEnable=*/true, /*saveAsDraft=*/true, /*preserveParamValues=*/false)) {
                wsUi_.toastText     = "已提取并运行：" + activeWorkshopTitle();
                wsUi_.toastCol      = kColGreen;
                wsUi_.toastTimerSec = 3.6f;
            }
        }
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
            DolbyTooltip("读取剪贴板里的 AI 回复（可带中文说明），自动提取脚本并运行", dpiScale_);
        }

        // ALWAYS-ENABLED [运行] button (never grayed out!)
        ImGui::SetCursorPos(ImVec2(px + innerW - runW, curY));
        if (DolbyOutlineButton("运行##ws_run_now", ImVec2(runW, stepHdrH), dpiScale_,
                               wsUi_.codeDirty || !wsUi_.lastCompileOk)) {
            triggerRun = true;
        }
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
            DolbyTooltip("立即编译并运行下方脚本（快捷键 Ctrl+Enter）", dpiScale_);
        }
        ImGui::PopFont();
        curY += stepHdrH + (compact ? dp(6.0f) : dp(8.0f));

        // Optional Inline Error Repair Strip (0 height when healthy!)
        if (hasErrStrip) {
            const std::string& errDetail = !wsUi_.lastCompileOk
                ? wsUi_.lastErrorMsg
                : std::string(wsUi_.liveTel.faultMsg);
            const float errH = dp(36.0f);
            const ImVec2 ep0(p0.x + px, p0.y + curY);
            const ImVec2 ep1(ep0.x + innerW, ep0.y + errH);
            cdl->AddRectFilled(ep0, ep1, IM_COL32(92, 24, 28, 195), dp(8.0f));
            cdl->AddRect(ep0, ep1, IM_COL32(248, 113, 113, 160), dp(8.0f));

            ImGui::PushFont(fonts_.regular, typo::kCaptionTight);
            const float fixBtnW = std::max(dp(132.0f), ImGui::CalcTextSize("复制报错给 AI 修复").x + dp(20.0f));
            const float errTxtMaxW = std::max(dp(60.0f), innerW - fixBtnW - dp(24.0f));
            const std::string trErr = TruncateUtf8ToWidth("报错：" + errDetail, errTxtMaxW);
            ImGui::SetCursorPos(ImVec2(px + dp(12.0f), curY + (errH - ImGui::GetTextLineHeight()) * 0.5f));
            ImGui::TextColored(ImVec4(1.0f, 0.82f, 0.82f, 1.0f), "%s", trErr.c_str());
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
                DolbyTooltip(errDetail.c_str(), dpiScale_, 460.0f);
            }

            ImGui::SetCursorPos(ImVec2(px + innerW - fixBtnW - dp(5.0f), curY + dp(3.0f)));
            if (DolbyOutlineButton("复制报错给 AI 修复##ws_copy_err", ImVec2(fixBtnW, dp(30.0f)), dpiScale_)) {
                std::string fixPrompt = "刚才在 SpatialStage 创意工坊运行脚本时报错：\n" + errDetail +
                                        "\n\n请修复下面的 Lua 脚本并只输出一个可直接运行的 ```lua 代码块：\n```lua\n" +
                                        std::string(wsUi_.codeBuf.data()) + "\n```";
                if (writeWin32ClipboardUtf8(hwnd_, fixPrompt)) {
                    wsUi_.highlightPasteStep = true;
                    wsUi_.toastText     = "已复制报错与代码，发给 AI 修复后点「粘贴并运行」即可";
                    wsUi_.toastCol      = kColCyanBright;
                    wsUi_.toastTimerSec = 4.5f;
                }
            }
            ImGui::PopFont();
            curY += errH + dp(8.0f);
        }

        // ---------------------------------------------------------------------
        // ZONE 2C: Full-Height WYSIWYG Scrollable Script Box + Dedicated Non-Overlapping Toast Strip
        // ---------------------------------------------------------------------
        const bool showToastStrip = (wsUi_.toastTimerSec > 0.0f && !wsUi_.toastText.empty());
        const float toastStripH   = showToastStrip ? dp(30.0f) : 0.0f;
        const float toastGap      = showToastStrip ? dp(8.0f)  : 0.0f;
        const float editorH       = std::max(dp(64.0f), colH - curY - py - toastStripH - toastGap);

        ImGui::SetCursorPos(ImVec2(px, curY));
        ImGui::PushID(wsUi_.codeEpoch);
        ImGui::PushFont(fonts_.mono ? fonts_.mono : fonts_.regular, typo::kCaption);
        ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 1.0f);
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(dp(12.0f), dp(10.0f)));
        ImGui::PushStyleColor(ImGuiCol_FrameBg, IM_COL32(9, 13, 22, 232));
        const bool edited = ImGui::InputTextMultiline(
            "##ws_lua_editor",
            wsUi_.codeBuf.data(), wsUi_.codeBuf.size(),
            ImVec2(innerW, editorH),
            ImGuiInputTextFlags_AllowTabInput);
        ImGui::PopStyleColor();
        ImGui::PopStyleVar(2);
        const bool ctrlEnter = ImGui::IsItemFocused() && ImGui::GetIO().KeyCtrl &&
                               (ImGui::IsKeyPressed(ImGuiKey_Enter, false) ||
                                ImGui::IsKeyPressed(ImGuiKey_KeypadEnter, false));
        ImGui::PopFont();
        ImGui::PopID();

        // Dedicated in-flow status strip strictly BELOW the script box (0% overlap with any code or prompt text!)
        if (showToastStrip) {
            const float fadeAlpha = std::clamp(wsUi_.toastTimerSec / 0.40f, 0.0f, 1.0f);
            const float ty = curY + editorH + toastGap;
            const ImVec2 tp0(p0.x + px, p0.y + ty);
            const ImVec2 tp1(tp0.x + innerW, tp0.y + toastStripH);
            const ImU32 bgA = static_cast<ImU32>(34.0f * fadeAlpha) << 24;
            const ImU32 bdA = static_cast<ImU32>(145.0f * fadeAlpha) << 24;
            const ImU32 txA = static_cast<ImU32>(255.0f * fadeAlpha) << 24;
            cdl->AddRectFilled(tp0, tp1, (wsUi_.toastCol & 0x00FFFFFFu) | bgA, dp(7.0f));
            cdl->AddRect(tp0, tp1, (wsUi_.toastCol & 0x00FFFFFFu) | bdA, dp(7.0f), 0, 1.0f);

            ImGui::PushFont(fonts_.regular, typo::kCaptionTight);
            const std::string trToast = TruncateUtf8ToWidth(wsUi_.toastText, std::max(dp(80.0f), innerW - dp(24.0f)));
            const ImVec2 tts = ImGui::CalcTextSize(trToast.c_str());
            cdl->AddText(ImVec2(tp0.x + dp(12.0f), tp0.y + (toastStripH - tts.y) * 0.5f),
                         (wsUi_.toastCol & 0x00FFFFFFu) | txA, trToast.c_str());
            ImGui::PopFont();
        }

        if (edited) {
            wsUi_.codeDirty = true;
            if (std::strstr(wsUi_.codeBuf.data(), "```") != nullptr) {
                if (applyWorkshopScriptText(wsUi_.codeBuf.data(), /*autoEnable=*/true, /*saveAsDraft=*/true, /*preserveParamValues=*/false)) {
                    wsUi_.toastText     = "已自动提取并运行：" + activeWorkshopTitle();
                    wsUi_.toastCol      = kColGreen;
                    wsUi_.toastTimerSec = 3.8f;
                }
            }
        }
        if (triggerRun || ctrlEnter) {
            if (applyWorkshopScriptText(wsUi_.codeBuf.data(), /*autoEnable=*/true, /*saveAsDraft=*/true, /*preserveParamValues=*/false)) {
                wsUi_.toastText     = "已运行：" + activeWorkshopTitle();
                wsUi_.toastCol      = kColGreen;
                wsUi_.toastTimerSec = 3.0f;
            }
        }
    }
    ImGui::EndChild();

    ImGui::EndChild();
}

static std::string computeWorkshopParamSig(const std::string& title,
                                           const std::vector<WorkshopParamSpec>& params) {
    std::string sig = title;
    sig.push_back('|');
    for (size_t i = 0; i < params.size(); ++i) {
        if (i > 0) sig.push_back(',');
        sig += params[i].id;
    }
    return sig;
}

}  // namespace spatial
