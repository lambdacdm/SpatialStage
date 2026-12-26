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
        config_.workshopPresetIndex = idx;
        if (wsUi_.activeTitle.empty() && !fallbackTitle.empty()) wsUi_.activeTitle = fallbackTitle;
        if (wsUi_.activeAuthor.empty() && !fallbackAuthor.empty()) wsUi_.activeAuthor = fallbackAuthor;
        if (wsUi_.activeCategory.empty() && !fallbackCategory.empty()) wsUi_.activeCategory = fallbackCategory;
        if (wsUi_.activeDesc.empty() && !fallbackDesc.empty()) wsUi_.activeDesc = fallbackDesc;
        config_.workshopHasSavedParams = true;
        pushParamsAndSave(false);
    }
}

bool SpatialStageApp::applyWorkshopScriptText(std::string_view raw,
                                              bool autoEnable,
                                              bool saveAsDraft,
                                              bool preserveParamValues) {
    WorkshopCompileResult res = engine_.compileAndPublishWorkshopScript(raw);
    if (!res.ok) {
        wsUi_.lastCompileOk = false;
        wsUi_.lastErrorLine = res.errorLine;
        wsUi_.lastErrorMsg  = res.errorMsg;
        // Put the pasted/failed script into codeBuf (with fresh codeEpoch) so switching to Code view shows the exact failing line!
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
    wsUi_.activeDesc     = !res.metaDesc.empty()     ? res.metaDesc     : "已加载自定义 3D 空间脚本，可在左侧实时微调参数。";
    wsUi_.activeCleanCode = res.cleanCode;
    wsUi_.activeParams   = res.params;

    // Populate clean code into the editor buffer with incremented codeEpoch (prevents ImGui deactivated-state clobber!)
    copyStringToBuf(res.cleanCode, wsUi_.codeBuf.data(), wsUi_.codeBuf.size());
    ++wsUi_.codeEpoch;
    wsUi_.codeDirty = false;

    // Sync parameter defaults (or preserve saved/clamped values on startup reload)
    for (int i = 0; i < kMaxWorkshopParams; ++i) {
        if (i < static_cast<int>(wsUi_.activeParams.size())) {
            const auto& sp = wsUi_.activeParams[static_cast<size_t>(i)];
            float val = sp.defaultVal;
            if (preserveParamValues) {
                const float prev = config_.params.workshopParams[static_cast<size_t>(i)];
                if (std::isfinite(prev)) val = std::clamp(prev, sp.minVal, sp.maxVal);
            }
            config_.params.workshopParams[static_cast<size_t>(i)] = val;
            config_.workshopSavedParams[static_cast<size_t>(i)] = val;
        } else {
            config_.params.workshopParams[static_cast<size_t>(i)] = 0.0f;
            config_.workshopSavedParams[static_cast<size_t>(i)] = 0.0f;
        }
    }
    config_.workshopHasSavedParams = true;

    if (saveAsDraft) {
        wsUi_.draftCode = res.cleanCode;
        wsUi_.hasDraft = true;
        config_.workshopPresetIndex = -1;
        if (!smokeTestMode_) {
            saveWorkshopDraftCode(wsUi_.draftCode);
        }
    }

    if (autoEnable) {
        config_.params.workshopEnabled = true;
        config_.params.spatialEnabled = true; // Never leave user wondering why sound didn't activate when global bypass was off!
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
        wsUi_.activeParams, config_.params.workshopParams);
    std::ofstream ofs(fileBuf, std::ios::binary | std::ios::trunc);
    if (!ofs) return false;
    ofs.write(shareCard.data(), static_cast<std::streamsize>(shareCard.size()));
    wsUi_.toastText     = "已导出 .ssfx 音效脚本文件";
    wsUi_.toastCol      = kColGreen;
    wsUi_.toastTimerSec = 3.2f;
    return true;
}

// =============================================================================
// 3D ORBITAL SOUND DOME VISUALIZER (LIVE 3D FLOATING ORBS + DROP STEMS + TRAILS)
// =============================================================================

void SpatialStageApp::drawWorkshopDome(float width, float height) {
    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    ImGui::InvisibleButton("##ws_3d_dome", ImVec2(width, height));
    ImDrawList* dl = ImGui::GetWindowDrawList();

    constexpr float kPi      = 3.1415926535f;
    constexpr float kDeg2Rad = kPi / 180.0f;
    constexpr float kTiltSin = 0.80901699f; // Matches gui_radar.cpp 54 deg studio dome
    constexpr float kTiltCos = 0.58778525f;

    const bool isNative = (engine_.meters().activeNativeSurround.load(std::memory_order_relaxed) != 0);
    const bool isHt     = (config_.params.outputTarget != OutputTarget::Headphones);
    const bool wsOn     = config_.params.workshopEnabled && config_.params.spatialEnabled && !(isNative && !isHt);

    const float topPad  = dp(24.0f);
    const float botPad  = dp(22.0f);
    const float sidePad = dp(28.0f);
    const float R = std::max(dp(58.0f),
        std::min((width - 2.0f * sidePad) / 2.24f,
                 (height - topPad - botPad) / (1.02f + 1.06f * kTiltSin)));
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

    // 1. Ambient backdrop disc & floor rings
    dl->AddEllipseFilled(c, ImVec2(R * 1.04f, R * 1.04f * kTiltSin), IM_COL32(12, 17, 30, 175), 0.0f, 64);
    dl->AddEllipse(c, ImVec2(R * 1.00f, R * 1.00f * kTiltSin),
                   wsOn ? IM_COL32(139, 92, 246, 125) : IM_COL32(120, 136, 168, 70), 0.0f, 64, dp(1.35f));
    dl->AddEllipse(c, ImVec2(R * 0.55f, R * 0.55f * kTiltSin), IM_COL32(255, 255, 255, 20), 0.0f, 48, dp(1.0f));

    // Subtle horizontal crosshairs (Front-Back & Left-Right)
    dl->AddLine(projFloor(0.0f, 1.0f), projFloor(kPi, 1.0f), IM_COL32(255, 255, 255, 20), dp(1.0f));
    dl->AddLine(projFloor(kPi * 0.5f, 1.0f), projFloor(-kPi * 0.5f, 1.0f), IM_COL32(255, 255, 255, 20), dp(1.0f));

    // 2. Translucent 3D upper hemisphere meridian arches (shows overhead dome curvature!)
    auto drawMeridianArch = [&](float azDeg, ImU32 col) {
        const float az = azDeg * kDeg2Rad;
        ImVec2 pts[25];
        for (int i = 0; i <= 24; ++i) {
            const float el = (static_cast<float>(i) / 24.0f) * kPi; // 0 -> +90 -> 180
            pts[i] = projSphere(az, el, 1.0f);
        }
        dl->AddPolyline(pts, 25, col, 0, dp(1.0f));
    };
    drawMeridianArch(0.0f,  IM_COL32(139, 92, 246, wsOn ? 44 : 20));
    drawMeridianArch(90.0f, IM_COL32(38, 216, 246, wsOn ? 44 : 20));

    // Upper 45 deg latitude halo ring
    {
        ImVec2 lat[49];
        for (int i = 0; i <= 48; ++i) {
            const float az = (static_cast<float>(i) / 48.0f) * 2.0f * kPi;
            lat[i] = projSphere(az, 45.0f * kDeg2Rad, 1.0f);
        }
        dl->AddPolyline(lat, 49, IM_COL32(255, 255, 255, wsOn ? 24 : 12), 0, dp(1.0f));
    }

    // 3. Real-time 32-sector acoustic energy polar glow on the floor plane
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
    dl->AddCircleFilled(c, dp(9.0f), IM_COL32(18, 25, 42, 245), 24);
    dl->AddCircle(c, dp(9.0f), wsOn ? kColCyanBright : kColTextMuted, 24, dp(1.5f));
    // Tiny nose pointer facing front (0 deg)
    const ImVec2 noseTip = proj3D(0.0f, 0.14f, 0.0f);
    dl->AddCircleFilled(noseTip, dp(2.2f), wsOn ? kColCyanBright : kColTextMuted, 10);

    // 5. Cardinal labels (Front / Left / Right / Rear)
    ImGui::PushFont(fonts_.regular, 14.5f);
    auto drawCardLbl = [&](float azDeg, const char* txt) {
        const ImVec2 pt = projFloor(azDeg * kDeg2Rad, 1.13f);
        const ImVec2 ts = ImGui::CalcTextSize(txt);
        dl->AddText(ImVec2(pt.x - ts.x * 0.5f, pt.y - ts.y * 0.5f), kColTextMuted, txt);
    };
    drawCardLbl(  0.0f, "前");
    drawCardLbl( 90.0f, "左");
    drawCardLbl(-90.0f, "右");
    drawCardLbl(180.0f, "后");
    ImGui::PopFont();

    // 6. Live 3D Floating Virtual Sound Orbs + Elevation Drop-Stems + 3-Frame Comet Trails
    auto orbColorForGroup = [&](uint8_t grp) -> ImU32 {
        if (!wsOn) return IM_COL32(130, 144, 170, 140);
        if (grp == 0) return kColTextPrimary; // Vocal C = luminous white-cyan core
        if (grp == 2) return kColViolet;      // Diff / Bass = aurora violet
        return kColCyan;                      // L / R / Side / Mono = electric cyan
    };

    const uint32_t objN = std::min<uint32_t>(wsUi_.liveTel.objectCount, static_cast<uint32_t>(kMaxWorkshopObjects));

    // Draw subtle motion trails first
    if (wsOn && objN > 0) {
        for (uint32_t m = 0; m < objN; ++m) {
            const ImU32 baseCol = orbColorForGroup(wsUi_.liveTel.objects[m].colorGroup);
            for (int step = 1; step < WorkshopUiState::kTrailLen; ++step) {
                const int hIdx = (wsUi_.orbHistoryHead - step + WorkshopUiState::kTrailLen) % WorkshopUiState::kTrailLen;
                const auto& past = wsUi_.orbHistory[static_cast<size_t>(hIdx)][m];
                if (!past.active) continue;
                const ImVec2 pt = projSphere(past.azDeg * kDeg2Rad, past.elDeg * kDeg2Rad, 0.96f);
                const float frac = 1.0f - static_cast<float>(step) / static_cast<float>(WorkshopUiState::kTrailLen);
                const ImU32 tCol = (baseCol & 0x00FFFFFFu) | (static_cast<ImU32>(78.0f * frac) << 24);
                dl->AddCircleFilled(pt, dp(2.4f + 2.2f * frac), tCol, 12);
            }
        }
    }

    // Sort active orbs back-to-front by world Y (depth) so front orbs cleanly occlude rear orbs
    struct OrbDraw { uint32_t idx; float depthY; };
    std::array<OrbDraw, kMaxWorkshopObjects> order{};
    for (uint32_t m = 0; m < objN; ++m) {
        const float az = wsUi_.liveTel.objects[m].azDeg * kDeg2Rad;
        const float el = wsUi_.liveTel.objects[m].elDeg * kDeg2Rad;
        order[m] = { m, std::cos(az) * std::cos(el) };
    }
    std::sort(order.begin(), order.begin() + static_cast<std::ptrdiff_t>(objN),
              [](const OrbDraw& a, const OrbDraw& b) { return a.depthY > b.depthY; });

    for (uint32_t k = 0; k < objN; ++k) {
        const auto& ob = wsUi_.liveTel.objects[order[k].idx];
        if (!ob.active || ob.gain < 0.01f) continue;

        const float azRad = ob.azDeg * kDeg2Rad;
        const float elRad = ob.elDeg * kDeg2Rad;
        const ImVec2 orbPt   = projSphere(azRad, elRad, 0.96f);
        const ImVec2 floorPt = proj3D(-std::sin(azRad) * std::cos(elRad) * 0.96f,
                                       std::cos(azRad) * std::cos(elRad) * 0.96f, 0.0f);
        const ImU32 col = orbColorForGroup(ob.colorGroup);

        // Vertical drop-stem + floor shadow dot when elevated/depressed (|el| > 3 deg)
        if (std::abs(std::sin(elRad)) > 0.052f) {
            const ImU32 stemCol = (col & 0x00FFFFFFu) | (92u << 24);
            dl->AddLine(floorPt, orbPt, stemCol, dp(1.15f));
            dl->AddCircleFilled(floorPt, dp(2.3f), (col & 0x00FFFFFFu) | (115u << 24), 10);
        }

        const float rOrb = dp(4.5f + std::clamp(ob.gain, 0.2f, 1.5f) * 2.2f);
        if (wsOn) {
            dl->AddCircleFilled(orbPt, rOrb * 2.1f, (col & 0x00FFFFFFu) | (38u << 24), 16);
        }
        dl->AddCircleFilled(orbPt, rOrb, col, 16);
        dl->AddCircle(orbPt, rOrb + dp(1.0f), IM_COL32(255, 255, 255, wsOn ? 180 : 70), 16, dp(1.0f));
    }

    // 7. Top-right active acoustic room micro-badge inside dome canvas
    {
        const char* roomName = (wsUi_.liveTel.activeRoom == RoomProfile::Direct) ? "声学空间: 消声贴耳"
                             : (wsUi_.liveTel.activeRoom == RoomProfile::Reverberant) ? "声学空间: 混响大厅"
                                                                                      : "声学空间: 监听室";
        ImGui::PushFont(fonts_.regular, 14.5f);
        const ImVec2 ts = ImGui::CalcTextSize(roomName);
        const float bw = ts.x + dp(16.0f);
        const float bh = ts.y + dp(6.0f);
        const ImVec2 bp(p0.x + width - bw - dp(6.0f), p0.y + dp(4.0f));
        dl->AddRectFilled(bp, ImVec2(bp.x + bw, bp.y + bh), IM_COL32(14, 20, 34, 185), bh * 0.5f);
        dl->AddRect(bp, ImVec2(bp.x + bw, bp.y + bh), kColHairline, bh * 0.5f);
        dl->AddText(ImVec2(bp.x + dp(8.0f), bp.y + dp(3.0f)), kColTextSecondary, roomName);
        ImGui::PopFont();
    }
}

// =============================================================================
// FULL-WIDTH ANTI-BLOAT WORKSHOP PAGE (LEFT 44% 3D STAGE | RIGHT 56% AI CABIN)
// =============================================================================

void SpatialStageApp::renderPageWorkshop(float width, float height) {
    // Poll lock-free RT telemetry & sample motion trail at ~20 Hz (50 ms interval -> 150-200 ms comet tail)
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

    const bool compact  = (height < dp(565.0f));
    const bool narrow   = (width < dp(1120.0f));
    const float padX    = narrow ? dp(22.0f) : dp(34.0f);
    const float contentW = std::max(dp(600.0f), width - padX * 2.0f);

    const bool isNative = (engine_.meters().activeNativeSurround.load(std::memory_order_relaxed) != 0);
    const bool isHt     = (config_.params.outputTarget != OutputTarget::Headphones);
    const bool suspendedByGreen = config_.params.workshopEnabled && isNative && !isHt;
    const bool bypassedGlobal   = config_.params.workshopEnabled && !config_.params.spatialEnabled;
    const bool wsRunning        = config_.params.workshopEnabled && config_.params.spatialEnabled && !suspendedByGreen;

    // =========================================================================
    // 1. TOP PAGE HEADER (48 dp): Title + Live Status Pill | [Reset] + Master Toggle
    // =========================================================================
    const float topY = compact ? dp(10.0f) : dp(14.0f);
    ImGui::SetCursorPos(ImVec2(padX, topY));
    ImGui::PushFont(fonts_.bold ? fonts_.bold : fonts_.regular, compact ? 27.0f : 30.0f);
    ImGui::Text("创意工坊");
    ImGui::PopFont();

    ImGui::SameLine(0, dp(14.0f));
    ImGui::PushFont(fonts_.regular, 16.5f);
    const ImVec2 pillPos(ImGui::GetCursorScreenPos().x, ImGui::GetCursorScreenPos().y + dp(5.0f));
    std::string statusTxt;
    ImU32 statusCol = kColTextSecondary;
    if (!wsUi_.lastCompileOk || wsUi_.liveTel.faulted) {
        statusTxt = wsUi_.lastErrorLine > 0
            ? ("第 " + std::to_string(wsUi_.lastErrorLine) + " 行有误 · 已保持上一健康音效")
            : "脚本运行保护中 · 已保持上一健康音效";
        statusCol = kColRed;
    } else if (!config_.params.workshopEnabled) {
        statusTxt = "未启用 · 点击任意预设或开启开关立即体验";
        statusCol = kColTextSecondary;
    } else if (suspendedByGreen) {
        statusTxt = "原生 7.1 游戏直通保护中 · 退出游戏后自动恢复";
        statusCol = kColGreen;
    } else if (bypassedGlobal) {
        statusTxt = "已全局旁路 (" + TrayAndHotkey::formatHotkeyLabel(config_.hotkeyModifiers, config_.hotkeyVk) + ")";
        statusCol = kColAmber;
    } else if (wsUi_.liveTel.limited) {
        statusTxt = "运行中 · " + std::to_string(wsUi_.liveTel.objectCount) + " 个 3D 声源（自动响度保护）";
        statusCol = kColAmber;
    } else {
        statusTxt = "运行中 · " + std::to_string(wsUi_.liveTel.objectCount) + " 个 3D 声源" +
                    (isHt ? "（家庭影院）" : "");
        statusCol = kColViolet;
    }
    DrawStatusPill(dl, pillPos, statusTxt.c_str(), statusCol, dpiScale_);
    ImGui::PopFont();

    // Right side of header: [重置] + Master Workshop Toggle
    ImGui::PushFont(fonts_.regular, 18.0f);
    const float toggleW = CalcDolbyToggleWidth("已开启", "已关闭", dpiScale_);
    const float resetW  = std::max(dp(76.0f), ImGui::CalcTextSize("重置").x + dp(28.0f));
    const float rightStartX = padX + contentW - toggleW - resetW - dp(12.0f);

    ImGui::SetCursorPos(ImVec2(rightStartX, topY + dp(3.0f)));
    if (DolbyOutlineButton("重置##ws_reset", ImVec2(resetW, dp(34.0f)), dpiScale_)) {
        if (config_.workshopPresetIndex >= 0) {
            loadWorkshopPresetByIndex(config_.workshopPresetIndex, config_.params.workshopEnabled);
        } else {
            for (size_t i = 0; i < wsUi_.activeParams.size() && i < static_cast<size_t>(kMaxWorkshopParams); ++i) {
                config_.params.workshopParams[i] = wsUi_.activeParams[i].defaultVal;
                config_.workshopSavedParams[i]   = wsUi_.activeParams[i].defaultVal;
            }
            pushParamsAndSave(false);
        }
        wsUi_.toastText     = "已恢复当前音效默认参数";
        wsUi_.toastCol      = kColCyan;
        wsUi_.toastTimerSec = 2.5f;
    }
    ImGui::SetCursorPos(ImVec2(rightStartX + resetW + dp(12.0f), topY + dp(4.0f)));
    if (DolbyToggle("##ws_master_toggle", &config_.params.workshopEnabled, "已开启", "已关闭", dpiScale_)) {
        if (config_.params.workshopEnabled) config_.params.spatialEnabled = true;
        pushParamsAndSave(true);
    }
    ImGui::PopFont();

    // =========================================================================
    // 2. TWO-COLUMN BODY (LEFT 44% 3D DOME + PARAMS | RIGHT 56% PRESETS + AI)
    // =========================================================================
    const float bodyY      = compact ? dp(54.0f) : dp(64.0f);
    const float bodyH      = std::max(dp(300.0f), height - bodyY - dp(12.0f));
    const float colGap     = narrow ? dp(20.0f) : dp(28.0f);
    const float leftW      = std::round((contentW - colGap) * 0.44f);
    const float rightX     = padX + leftW + colGap;
    const float rightW     = std::max(dp(340.0f), contentW - leftW - colGap);

    // ---- LEFT COLUMN: 3D ORBITAL DOME + DYNAMIC MACRO PARAMETERS ----
    const size_t nPCheck = wsUi_.activeParams.size();
    const bool twoColsP  = (nPCheck > 2);
    const int pRows      = (nPCheck == 0) ? 1 : (twoColsP ? static_cast<int>((nPCheck + 1) / 2) : static_cast<int>(nPCheck));
    const float paramCardH = compact ? dp(156.0f) : dp(176.0f);
    const float domeGap    = dp(10.0f);
    const float domeH      = std::max(dp(150.0f), bodyH - paramCardH - domeGap);

    ImGui::SetCursorPos(ImVec2(padX, bodyY));
    drawWorkshopDome(leftW, domeH);

    // Dynamic Macro Parameters Glass Card (2x2 clean grid for 3-4 params -> zero overlap; scroll only for 5-8 params!)
    const float pCardY = bodyY + domeH + domeGap;
    ImGui::SetCursorPos(ImVec2(padX, pCardY));
    const ImGuiWindowFlags pCardFlags = (pRows > 2)
        ? ImGuiWindowFlags_None
        : (ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    ImGui::BeginChild("##ws_params_card", ImVec2(leftW, paramCardH), ImGuiChildFlags_None, pCardFlags);
    {
        ImDrawList* pdl = ImGui::GetWindowDrawList();
        const ImVec2 p0 = ImGui::GetWindowPos();
        const ImVec2 p1(p0.x + leftW, p0.y + paramCardH);
        pdl->AddRectFilled(p0, p1, kColGlassBg, dp(12.0f));
        pdl->AddRect(p0, p1, wsRunning ? IM_COL32(139, 92, 246, 86) : kColHairline, dp(12.0f));

        const float padInX = dp(16.0f);
        const float padInY = dp(11.0f);
        ImGui::SetCursorPos(ImVec2(padInX, padInY));
        ImGui::PushFont(fonts_.bold ? fonts_.bold : fonts_.regular, 17.0f);
        ImGui::TextColored(ImVec4(0.92f, 0.95f, 1.0f, 1.0f), "当前音效实时微调");
        ImGui::PopFont();
        ImGui::SameLine();
        ImGui::PushFont(fonts_.regular, 14.0f);
        const char* dblTip = "双击滑块可恢复默认";
        ImGui::SetCursorPosX(leftW - padInX - ImGui::CalcTextSize(dblTip).x);
        ImGui::TextDisabled("%s", dblTip);
        ImGui::PopFont();

        const size_t nP = wsUi_.activeParams.size();
        const float innerW = leftW - padInX * 2.0f - (pRows > 2 ? dp(10.0f) : 0.0f);
        if (nP == 0) {
            ImGui::SetCursorPos(ImVec2(padInX, padInY + dp(38.0f)));
            ImGui::PushFont(fonts_.regular, 15.5f);
            DrawWrappedTextUtf8("当前脚本未声明可调滑块（可在脚本顶部用 param(...) 添加）",
                                innerW, ImVec4(0.54f, 0.60f, 0.70f, 0.95f), dp(2.0f));
            ImGui::PopFont();
        } else {
            const float colGapP = dp(18.0f);
            const float colW   = twoColsP ? (innerW - colGapP) * 0.5f : innerW;
            const float startY = padInY + dp(30.0f);
            const float rowH   = (pRows <= 2)
                ? std::max(dp(48.0f), (paramCardH - startY - dp(8.0f)) / static_cast<float>(std::max(1, pRows)))
                : dp(48.0f);
            bool paramChanged  = false;

            for (size_t i = 0; i < nP && i < static_cast<size_t>(kMaxWorkshopParams); ++i) {
                const auto& sp = wsUi_.activeParams[i];
                const int col  = twoColsP ? static_cast<int>(i % 2) : 0;
                const int row  = twoColsP ? static_cast<int>(i / 2) : static_cast<int>(i);
                const float x0 = padInX + col * (colW + colGapP);
                const float y0 = startY + row * rowH;

                ImGui::PushID(static_cast<int>(i));
                float& val = config_.params.workshopParams[i];
                ImGui::SetCursorPos(ImVec2(x0, y0));
                ImGui::PushFont(fonts_.regular, twoColsP ? 15.5f : 16.5f);
                const std::string lbl = TruncateUtf8ToWidth(sp.label, colW - dp(58.0f));
                ImGui::TextColored(ImVec4(0.84f, 0.89f, 0.96f, 1.0f), "%s", lbl.c_str());

                if (sp.isToggle) {
                    bool bVal = (val > 0.5f);
                    const float tw = CalcDolbyToggleWidth("开", "关", dpiScale_);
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
                    ImGui::SameLine();
                    ImGui::SetCursorPosX(x0 + colW - ImGui::CalcTextSize(vbuf).x);
                    ImGui::TextColored(ImVec4(0.38f, 0.86f, 0.98f, 1.0f), "%s", vbuf);

                    ImGui::SetCursorPos(ImVec2(x0, y0 + dp(18.0f)));
                    if (DolbyHSlider("##ws_psld", colW, &val, sp.minVal, sp.maxVal, sp.defaultVal, dpiScale_)) {
                        paramChanged = true;
                    }
                }
                ImGui::PopFont();
                ImGui::PopID();
            }
            if (pRows > 2) {
                ImGui::SetCursorPos(ImVec2(padInX, startY + pRows * rowH));
                ImGui::Dummy(ImVec2(1.0f, dp(6.0f)));
            }

            if (paramChanged) {
                config_.workshopSavedParams = config_.params.workshopParams;
                config_.workshopHasSavedParams = true;
                pushParamsAndSave(false);
            }
        }
    }
    ImGui::EndChild();

    // ---- RIGHT COLUMN: TOP PRESET BAR + BOTTOM PROGRESSIVE AI CREATION CABIN ----
    const float presetCardH = compact ? dp(82.0f) : dp(90.0f);
    const float rightGap    = dp(10.0f);
    const float cabinCardH  = std::max(dp(190.0f), bodyH - presetCardH - rightGap);

    // A. Top Preset & Viral Share Card
    ImGui::SetCursorPos(ImVec2(rightX, bodyY));
    ImGui::BeginChild("##ws_preset_card", ImVec2(rightW, presetCardH), ImGuiChildFlags_None,
                      ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    {
        ImDrawList* rdl = ImGui::GetWindowDrawList();
        const ImVec2 p0 = ImGui::GetWindowPos();
        const ImVec2 p1(p0.x + rightW, p0.y + presetCardH);
        rdl->AddRectFilled(p0, p1, kColGlassBg, dp(12.0f));
        rdl->AddRect(p0, p1, kColHairlineMid, dp(12.0f));

        const float px = dp(16.0f);
        const float py = compact ? dp(10.0f) : dp(12.0f);
        const float innerW = rightW - px * 2.0f;
        const auto& builtins = getBuiltinWorkshopPresets();
        const bool isUserPresetSelected = (config_.workshopPresetIndex >= static_cast<int>(builtins.size()));

        ImGui::PushFont(fonts_.regular, 16.5f);
        const float btnH      = ImGui::GetFrameHeight();
        const float btnSaveW  = std::max(dp(60.0f), ImGui::CalcTextSize("收藏").x + dp(20.0f));
        const float btnShareW = std::max(dp(60.0f), ImGui::CalcTextSize("分享").x + dp(20.0f));
        const float btnFileW  = std::max(dp(60.0f), ImGui::CalcTextSize("文件").x + dp(20.0f));
        const float btnDelW   = isUserPresetSelected ? std::max(dp(56.0f), ImGui::CalcTextSize("删除").x + dp(16.0f)) : 0.0f;
        const float gapB = dp(6.0f);
        const float rightBtnsW = btnSaveW + btnShareW + btnFileW + (isUserPresetSelected ? (btnDelW + gapB) : 0.0f) + gapB * 2.0f;
        const float comboW = std::max(dp(160.0f), innerW - rightBtnsW - dp(10.0f));

        // Preset dropdown combo (with proper popup padding & crisp frame border!)
        ImGui::SetCursorPos(ImVec2(px, py));
        ImGui::SetNextItemWidth(comboW);
        ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 1.0f);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(dp(10.0f), dp(8.0f)));
        const std::string previewLbl = "[" + wsUi_.activeCategory + "]  " + activeWorkshopTitle();
        if (ImGui::BeginCombo("##ws_preset_combo", previewLbl.c_str(), ImGuiComboFlags_HeightLarge)) {
            if (wsUi_.hasDraft) {
                const bool sel = (config_.workshopPresetIndex == -1);
                if (ImGui::Selectable("我的最新创作（自动暂存）##ws_draft", sel)) {
                    loadWorkshopPresetByIndex(-1, /*autoEnable=*/true);
                }
                ImGui::Separator();
            }
            ImGui::TextDisabled("官方精选（8 套开箱即玩）");
            for (int i = 0; i < static_cast<int>(builtins.size()); ++i) {
                const auto& bp = builtins[static_cast<size_t>(i)];
                const std::string itemLbl = "[" + bp.category + "]  " + bp.title + "##ws_bi_" + std::to_string(i);
                const bool sel = (config_.workshopPresetIndex == i);
                if (ImGui::Selectable(itemLbl.c_str(), sel)) {
                    loadWorkshopPresetByIndex(i, /*autoEnable=*/true);
                }
            }
            if (!wsUi_.userPresets.empty()) {
                ImGui::Separator();
                ImGui::TextDisabled("我的收藏");
                for (int u = 0; u < static_cast<int>(wsUi_.userPresets.size()); ++u) {
                    const int idx = static_cast<int>(builtins.size()) + u;
                    const auto& up = wsUi_.userPresets[static_cast<size_t>(u)];
                    const std::string itemLbl = "[收藏]  " + up.title + "##ws_usr_" + std::to_string(u);
                    const bool sel = (config_.workshopPresetIndex == idx);
                    if (ImGui::Selectable(itemLbl.c_str(), sel)) {
                        loadWorkshopPresetByIndex(idx, /*autoEnable=*/true);
                    }
                }
            }
            ImGui::EndCombo();
        }
        ImGui::PopStyleVar(2);

        // Action buttons: [收藏] [删除?] [分享] [文件] (height matched to combo frame height!)
        const std::string& exportSrc = !wsUi_.activeCleanCode.empty() ? wsUi_.activeCleanCode : std::string(wsUi_.codeBuf.data());
        float bx = px + comboW + dp(10.0f);
        ImGui::SetCursorPos(ImVec2(bx, py));
        if (DolbyOutlineButton("收藏##ws_fav", ImVec2(btnSaveW, btnH), dpiScale_)) {
            const std::string card = exportWorkshopShareCard(
                exportSrc, wsUi_.activeTitle, "我的收藏",
                "我的收藏", wsUi_.activeDesc,
                wsUi_.activeParams, config_.params.workshopParams);
            std::wstring savedPath;
            if (!smokeTestMode_ && saveUserWorkshopPreset(activeWorkshopTitle(), card, &savedPath)) {
                refreshUserWorkshopPresets();
                for (size_t u = 0; u < wsUi_.userPresets.size(); ++u) {
                    if (wsUi_.userPresets[u].filePath == savedPath) {
                        config_.workshopPresetIndex = static_cast<int>(builtins.size() + u);
                        break;
                    }
                }
                wsUi_.activeCategory = "我的收藏";
                wsUi_.activeAuthor   = "我的收藏";
                pushParamsAndSave(true);
                wsUi_.toastText     = "已收藏到「我的收藏」：" + activeWorkshopTitle();
                wsUi_.toastCol      = kColGreen;
                wsUi_.toastTimerSec = 3.2f;
            }
        }
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
            DolbyTooltip("将当前脚本与微调好的滑块数值收藏到本地预设库", dpiScale_);
        }
        bx += btnSaveW + gapB;

        if (isUserPresetSelected) {
            ImGui::SetCursorPos(ImVec2(bx, py));
            if (DolbyOutlineButton("删除##ws_del", ImVec2(btnDelW, btnH), dpiScale_)) {
                const size_t uIdx = static_cast<size_t>(config_.workshopPresetIndex - static_cast<int>(builtins.size()));
                if (uIdx < wsUi_.userPresets.size()) {
                    if (!smokeTestMode_) deleteUserWorkshopPreset(wsUi_.userPresets[uIdx].filePath);
                    refreshUserWorkshopPresets();
                    loadWorkshopPresetByIndex(0, config_.params.workshopEnabled);
                    wsUi_.toastText     = "已删除收藏预设";
                    wsUi_.toastCol      = kColAmber;
                    wsUi_.toastTimerSec = 2.5f;
                }
            }
            bx += btnDelW + gapB;
        }

        ImGui::SetCursorPos(ImVec2(bx, py));
        if (DolbyOutlineButton("分享##ws_share", ImVec2(btnShareW, btnH), dpiScale_)) {
            const std::string card = exportWorkshopShareCard(
                exportSrc, wsUi_.activeTitle, wsUi_.activeAuthor,
                wsUi_.activeCategory, wsUi_.activeDesc,
                wsUi_.activeParams, config_.params.workshopParams);
            if (writeWin32ClipboardUtf8(hwnd_, card)) {
                wsUi_.toastText     = "已复制音效分享卡，可直接发给好友或粘贴到社区";
                wsUi_.toastCol      = kColCyan;
                wsUi_.toastTimerSec = 3.5f;
            }
        }
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
            DolbyTooltip("复制纯文本音效分享卡（自带当前滑块甜点值），好友整段粘贴即可同款听歌", dpiScale_);
        }
        bx += btnShareW + gapB;

        ImGui::SetCursorPos(ImVec2(bx, py));
        if (DolbyOutlineButton("文件##ws_file", ImVec2(btnFileW, btnH), dpiScale_)) {
            ImGui::OpenPopup("##ws_file_menu");
        }
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(dp(10.0f), dp(8.0f)));
        if (ImGui::BeginPopup("##ws_file_menu")) {
            if (ImGui::MenuItem("导入本地 .ssfx / .lua 文件...")) {
                openWorkshopSsfxFileDialog();
            }
            if (ImGui::MenuItem("导出当前音效为 .ssfx 文件...")) {
                saveWorkshopSsfxFileDialog();
            }
            ImGui::EndPopup();
        }
        ImGui::PopStyleVar();
        ImGui::PopFont();

        // Second row: 1-line evocative description
        ImGui::SetCursorPos(ImVec2(px, py + btnH + dp(9.0f)));
        ImGui::PushFont(fonts_.regular, 15.5f);
        const std::string descLine = TruncateUtf8ToWidth(wsUi_.activeDesc, innerW);
        ImGui::TextColored(ImVec4(0.74f, 0.81f, 0.91f, 0.98f), "%s", descLine.c_str());
        ImGui::PopFont();
    }
    ImGui::EndChild();

    // B. Bottom Progressive AI Creation Cabin (Always-Visible AI Bar + Toggleable Inspiration / Code)
    const float cabinY = bodyY + presetCardH + rightGap;
    ImGui::SetCursorPos(ImVec2(rightX, cabinY));
    ImGui::BeginChild("##ws_cabin_card", ImVec2(rightW, cabinCardH), ImGuiChildFlags_None,
                      ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    {
        ImDrawList* cdl = ImGui::GetWindowDrawList();
        const ImVec2 p0 = ImGui::GetWindowPos();
        const ImVec2 p1(p0.x + rightW, p0.y + cabinCardH);
        cdl->AddRectFilled(p0, p1, kColGlassBg, dp(12.0f));
        cdl->AddRect(p0, p1, kColHairlineMid, dp(12.0f));

        const float px = dp(16.0f);
        const float py = compact ? dp(10.0f) : dp(13.0f);
        const float innerW = rightW - px * 2.0f;

        // 1) AI 1-Sentence Header + inline transient toast feedback (zero MessageBox popups!)
        ImGui::SetCursorPos(ImVec2(px, py));
        const ImVec2 iconC(p0.x + px + dp(8.0f), p0.y + py + dp(10.0f));
        DrawVectorIcon(cdl, VectorIcon::Sparkle, iconC, dp(7.5f), kColViolet, dpiScale_);
        ImGui::SetCursorPos(ImVec2(px + dp(22.0f), py));
        ImGui::PushFont(fonts_.bold ? fonts_.bold : fonts_.regular, 17.5f);
        ImGui::Text("AI 一句话生成专属空间音效");
        ImGui::PopFont();

        if (wsUi_.toastTimerSec > 0.0f && !wsUi_.toastText.empty()) {
            ImGui::SameLine();
            ImGui::PushFont(fonts_.regular, 14.5f);
            const std::string trToast = TruncateUtf8ToWidth(wsUi_.toastText, innerW * 0.56f);
            const float tw = ImGui::CalcTextSize(trToast.c_str()).x;
            ImGui::SetCursorPos(ImVec2(rightW - px - tw, py + dp(2.0f)));
            ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(wsUi_.toastCol), "%s", trToast.c_str());
            ImGui::PopFont();
        }

        // 2) Single-line natural language input + [复制 AI 提示词] + [粘贴并运行]
        const float row2Y = py + (compact ? dp(26.0f) : dp(29.0f));
        ImGui::PushFont(fonts_.regular, 16.5f);
        const float row2H  = ImGui::GetFrameHeight();
        const float copyW  = std::max(dp(124.0f), ImGui::CalcTextSize("复制 AI 提示词").x + dp(22.0f));
        const float pasteW = std::max(dp(102.0f), ImGui::CalcTextSize("粘贴并运行").x + dp(22.0f));
        const float gapA   = dp(8.0f);
        const float inW    = std::max(dp(130.0f), innerW - copyW - pasteW - gapA * 2.0f);

        ImGui::SetCursorPos(ImVec2(px, row2Y));
        ImGui::SetNextItemWidth(inW);
        ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 1.0f);
        if (ImGui::InputTextWithHint("##ws_ai_prompt",
                                     "写下想法，如：两只音箱绕着我的头顺时针转圈...",
                                     wsUi_.promptBuf.data(), wsUi_.promptBuf.size())) {
            config_.workshopUserPrompt = wsUi_.promptBuf.data();
            configDirty_ = true;
        }
        ImGui::PopStyleVar();

        ImGui::SetCursorPos(ImVec2(px + inW + gapA, row2Y));
        if (DolbyOutlineButton("复制 AI 提示词##ws_copy_prompt", ImVec2(copyW, row2H), dpiScale_, true)) {
            const std::string prompt = buildWorkshopAiPrompt(wsUi_.promptBuf.data());
            if (writeWin32ClipboardUtf8(hwnd_, prompt)) {
                wsUi_.toastText     = "已复制提示词，发给任意 AI（DeepSeek/ChatGPT/豆包）即可";
                wsUi_.toastCol      = kColCyanBright;
                wsUi_.toastTimerSec = 4.0f;
            }
        }

        ImGui::SetCursorPos(ImVec2(px + inW + gapA + copyW + gapA, row2Y));
        if (DolbyOutlineButton("粘贴并运行##ws_paste_run", ImVec2(pasteW, row2H), dpiScale_)) {
            const std::string clip = readWin32ClipboardUtf8(hwnd_);
            if (clip.empty()) {
                wsUi_.toastText     = "剪贴板为空，请先复制 AI 回复或好友的音效卡";
                wsUi_.toastCol      = kColAmber;
                wsUi_.toastTimerSec = 3.2f;
            } else if (applyWorkshopScriptText(clip, /*autoEnable=*/true, /*saveAsDraft=*/true, /*preserveParamValues=*/false)) {
                wsUi_.toastText     = "已自动提取并启用：" + activeWorkshopTitle();
                wsUi_.toastCol      = kColGreen;
                wsUi_.toastTimerSec = 3.8f;
            }
        }
        ImGui::PopFont();

        // 3) Mode Switcher: [ 灵感与律动 | 脚本源码 ]
        const float segY = row2Y + row2H + (compact ? dp(9.0f) : dp(12.0f));
        ImGui::SetCursorPos(ImVec2(px, segY));
        ImGui::PushFont(fonts_.regular, 16.0f);
        const char* viewLabels[2] = { "灵感与律动", "脚本源码" };
        int viewIdx = config_.workshopShowCodeView ? 1 : 0;
        if (DolbySegmented("##ws_view_seg", viewLabels, 2, &viewIdx, std::min(dp(248.0f), innerW), dp(30.0f), dpiScale_)) {
            config_.workshopShowCodeView = (viewIdx == 1);
            configDirty_ = true;
        }
        ImGui::PopFont();

        // Right of mode switcher: concise engine telemetry (eval ms & stem mode)
        {
            ImGui::PushFont(fonts_.regular, 14.0f);
            char statBuf[96];
            std::snprintf(statBuf, sizeof(statBuf), "%s · %.2f ms",
                          wsUi_.liveTel.usesStft ? "人声/伴奏拆流" : "零延迟直通",
                          wsUi_.liveTel.evalTimeUs * 0.001f);
            const float sw = ImGui::CalcTextSize(statBuf).x;
            ImGui::SetCursorPos(ImVec2(rightW - px - sw, segY + dp(6.0f)));
            ImGui::TextDisabled("%s", statBuf);
            ImGui::PopFont();
        }

        const float bodyAreaY = segY + (compact ? dp(36.0f) : dp(40.0f));
        const float bodyAreaH = std::max(dp(64.0f), cabinCardH - bodyAreaY - dp(10.0f));

        if (!config_.workshopShowCodeView) {
            // =================================================================
            // DEFAULT CONSUMER VIEW: Zero Code Intimidation + Inline Error Repair Helper!
            // =================================================================
            float curY = bodyAreaY;

            // If last compile/runtime failed, show clear inline error box + 1-click [复制报错给 AI 修复]
            if (!wsUi_.lastCompileOk || wsUi_.liveTel.faulted) {
                const std::string& errDetail = !wsUi_.lastCompileOk
                    ? wsUi_.lastErrorMsg
                    : std::string(wsUi_.liveTel.faultMsg);
                const float errH = dp(34.0f);
                const ImVec2 ep0(p0.x + px, p0.y + curY);
                const ImVec2 ep1(ep0.x + innerW, ep0.y + errH);
                cdl->AddRectFilled(ep0, ep1, IM_COL32(92, 24, 28, 190), dp(8.0f));
                cdl->AddRect(ep0, ep1, IM_COL32(248, 113, 113, 150), dp(8.0f));

                ImGui::PushFont(fonts_.regular, 14.5f);
                const float fixBtnW = std::max(dp(120.0f), ImGui::CalcTextSize("复制报错给 AI 修复").x + dp(18.0f));
                const float errTxtMaxW = std::max(dp(80.0f), innerW - fixBtnW - dp(24.0f));
                const std::string trErr = TruncateUtf8ToWidth("脚本报错：" + errDetail, errTxtMaxW);
                ImGui::SetCursorPos(ImVec2(px + dp(10.0f), curY + dp(8.0f)));
                ImGui::TextColored(ImVec4(1.0f, 0.80f, 0.80f, 1.0f), "%s", trErr.c_str());
                if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
                    DolbyTooltip(errDetail.c_str(), dpiScale_, 460.0f);
                }

                ImGui::SetCursorPos(ImVec2(px + innerW - fixBtnW - dp(5.0f), curY + dp(4.0f)));
                if (DolbyOutlineButton("复制报错给 AI 修复##ws_copy_err", ImVec2(fixBtnW, dp(26.0f)), dpiScale_)) {
                    std::string fixPrompt = "刚才在 SpatialStage 创意工坊运行脚本时报错：\n" + errDetail +
                                            "\n\n请修复下面的 Lua 脚本并只输出一个可直接运行的 ```lua 代码块：\n```lua\n" +
                                            std::string(wsUi_.codeBuf.data()) + "\n```";
                    if (writeWin32ClipboardUtf8(hwnd_, fixPrompt)) {
                        wsUi_.toastText     = "已复制报错与代码，直接发给 AI 即可自动修复";
                        wsUi_.toastCol      = kColCyanBright;
                        wsUi_.toastTimerSec = 3.8f;
                    }
                }
                ImGui::PopFont();
                curY += errH + dp(8.0f);
            }

            ImGui::SetCursorPos(ImVec2(px, curY));
            ImGui::PushFont(fonts_.regular, 15.0f);
            ImGui::TextDisabled("点一下填入灵感想法：");
            ImGui::PopFont();

            const auto& chips = getWorkshopInspirationChips();
            const float chipY = curY + dp(21.0f);
            const float chipGap = dp(8.0f);
            const float chipW = (innerW - chipGap * 3.0f) * 0.25f;
            ImGui::PushFont(fonts_.regular, 15.0f);
            for (int i = 0; i < 4; ++i) {
                ImGui::SetCursorPos(ImVec2(px + i * (chipW + chipGap), chipY));
                const std::string cLbl = std::string(chips[static_cast<size_t>(i)].shortLabel) + "##ws_chip_" + std::to_string(i);
                if (DolbyOutlineButton(cLbl.c_str(), ImVec2(chipW, dp(28.0f)), dpiScale_)) {
                    copyStringToBuf(chips[static_cast<size_t>(i)].promptText, wsUi_.promptBuf.data(), wsUi_.promptBuf.size());
                    config_.workshopUserPrompt = wsUi_.promptBuf.data();
                    configDirty_ = true;
                    wsUi_.toastText     = "已填入想法，点击「复制 AI 提示词」即可发给 AI";
                    wsUi_.toastCol      = kColCyan;
                    wsUi_.toastTimerSec = 3.0f;
                }
            }
            ImGui::PopFont();

            // Concise 3-step micro-guide (captures exact wrapped height!)
            const float stepY = chipY + dp(35.0f);
            float stepH = 0.0f;
            if (stepY + dp(52.0f) < bodyAreaY + bodyAreaH) {
                ImGui::SetCursorPos(ImVec2(px, stepY));
                ImGui::PushFont(fonts_.regular, 15.0f);
                stepH = DrawWrappedTextUtf8("玩法三步：1. 写下想法并点「复制 AI 提示词」 → 2. 发给任意 AI 生成脚本 → 3. 整段复制回复回来点「粘贴并运行」。",
                                            innerW, ImVec4(0.68f, 0.75f, 0.86f, 0.95f), dp(2.0f));
                ImGui::PopFont();
            }

            // 4-band real-time audio pulse bars (dynamically positioned so NEVER clipped at 1020x670!)
            const float barBlockH = dp(34.0f);
            const float minMeterY = stepY + (stepH > 0.0f ? (stepH + dp(8.0f)) : dp(4.0f));
            const float idealMeterY = bodyAreaY + bodyAreaH - barBlockH - dp(2.0f);
            const float meterY = std::min(std::max(minMeterY, idealMeterY), bodyAreaY + bodyAreaH - barBlockH);
            if (meterY >= curY + dp(46.0f)) {
                const float barGap = dp(12.0f);
                const float barW   = (innerW - barGap * 3.0f) * 0.25f;
                struct PulseBar { const char* name; float val; ImU32 col; };
                const PulseBar bars[4] = {
                    { "低频鼓点 Bass",  wsUi_.liveTel.meter.bass,  kColViolet },
                    { "人声中频 Mid",   wsUi_.liveTel.meter.mid,   kColCyan },
                    { "高频空气 High",  wsUi_.liveTel.meter.high,  kColCyanBright },
                    { "节拍瞬态 Onset", wsUi_.liveTel.meter.onset, kColGreen }
                };

                ImGui::PushFont(fonts_.regular, 14.0f);
                for (int i = 0; i < 4; ++i) {
                    const float bx = px + i * (barW + barGap);
                    ImGui::SetCursorPos(ImVec2(bx, meterY));
                    const std::string bn = TruncateUtf8ToWidth(bars[i].name, barW);
                    ImGui::TextDisabled("%s", bn.c_str());

                    const ImVec2 track0(p0.x + bx, p0.y + meterY + dp(22.0f));
                    const ImVec2 track1(track0.x + barW, track0.y + dp(7.0f));
                    cdl->AddRectFilled(track0, track1, IM_COL32(255, 255, 255, 16), dp(3.5f));
                    const float fillW = std::max(dp(4.0f), barW * std::clamp(bars[i].val, 0.0f, 1.0f));
                    cdl->AddRectFilled(track0, ImVec2(track0.x + fillW, track1.y), bars[i].col, dp(3.5f));
                }
                ImGui::PopFont();
            }
        } else {
            // =================================================================
            // CREATOR CODE VIEW: Clean Recessed CascadiaMono Editor + Single Status Bar
            // =================================================================
            const float statusBarH = dp(34.0f);
            const float editorH    = std::max(dp(44.0f), cabinCardH - bodyAreaY - statusBarH - dp(16.0f));

            ImGui::SetCursorPos(ImVec2(px, bodyAreaY));
            ImGui::PushID(wsUi_.codeEpoch);
            ImGui::PushFont(fonts_.mono ? fonts_.mono : fonts_.regular, 16.0f);
            ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 1.0f);
            ImGui::PushStyleColor(ImGuiCol_FrameBg, IM_COL32(10, 14, 24, 230));
            const bool edited = ImGui::InputTextMultiline(
                "##ws_lua_editor",
                wsUi_.codeBuf.data(), wsUi_.codeBuf.size(),
                ImVec2(innerW, editorH),
                ImGuiInputTextFlags_AllowTabInput);
            ImGui::PopStyleColor();
            ImGui::PopStyleVar();
            const bool ctrlEnter = ImGui::IsItemFocused() && ImGui::GetIO().KeyCtrl &&
                                   (ImGui::IsKeyPressed(ImGuiKey_Enter, false) ||
                                    ImGui::IsKeyPressed(ImGuiKey_KeypadEnter, false));
            ImGui::PopFont();
            ImGui::PopID();

            if (edited) wsUi_.codeDirty = true;

            // Single-line bottom status & [应用脚本 (Ctrl+Enter)]
            const float sbY = bodyAreaY + editorH + dp(6.0f);
            ImGui::PushFont(fonts_.regular, 15.5f);
            const float applyW = std::max(dp(144.0f), ImGui::CalcTextSize("应用脚本 (Ctrl+Enter)").x + dp(22.0f));
            const float msgMaxW = std::max(dp(100.0f), innerW - applyW - dp(12.0f));

            ImGui::SetCursorPos(ImVec2(px, sbY + dp(5.0f)));
            if (!wsUi_.lastCompileOk) {
                const std::string errTxt = TruncateUtf8ToWidth("错误：" + wsUi_.lastErrorMsg, msgMaxW);
                ImGui::TextColored(ImVec4(0.98f, 0.45f, 0.45f, 1.0f), "%s", errTxt.c_str());
                if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
                    DolbyTooltip(wsUi_.lastErrorMsg.c_str(), dpiScale_, 460.0f);
                }
            } else if (wsUi_.liveTel.faulted) {
                const std::string fTxt = TruncateUtf8ToWidth(std::string("运行中止：") + wsUi_.liveTel.faultMsg, msgMaxW);
                ImGui::TextColored(ImVec4(0.98f, 0.45f, 0.45f, 1.0f), "%s", fTxt.c_str());
            } else if (wsUi_.codeDirty) {
                ImGui::TextColored(ImVec4(0.98f, 0.78f, 0.25f, 1.0f), "代码已修改，按 Ctrl+Enter 或点击右侧应用");
            } else {
                ImGui::TextColored(ImVec4(0.32f, 0.86f, 0.64f, 1.0f), "脚本运行正常 · 0 实时堆分配沙盒保护");
            }

            ImGui::SetCursorPos(ImVec2(px + innerW - applyW, sbY));
            if (DolbyOutlineButton("应用脚本 (Ctrl+Enter)##ws_apply", ImVec2(applyW, dp(30.0f)), dpiScale_, wsUi_.codeDirty) || ctrlEnter) {
                if (applyWorkshopScriptText(wsUi_.codeBuf.data(), /*autoEnable=*/true, /*saveAsDraft=*/true, /*preserveParamValues=*/false)) {
                    wsUi_.toastText     = "脚本编译成功并已平滑生效";
                    wsUi_.toastCol      = kColGreen;
                    wsUi_.toastTimerSec = 3.0f;
                }
            }
            ImGui::PopFont();
        }
    }
    ImGui::EndChild();

    ImGui::EndChild();
}

}  // namespace spatial
