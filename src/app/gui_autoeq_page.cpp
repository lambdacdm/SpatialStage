#include "app/gui_app.h"

#include <commdlg.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>

#include "app/ui_widgets.h"
#include "imgui.h"

namespace spatial {

using namespace ui;

namespace {

constexpr size_t kMaxImportTextBytes = 262144u; // 256 KB hard cap on file / clipboard import

// Bounded Win32 clipboard reader (checks GlobalSize & uses wcsnlen/strnlen -> zero OOB/OOM on huge clipboards!).
bool readBoundedClipboardUtf8(std::string& out, bool& outTooLarge) {
    out.clear();
    outTooLarge = false;
    if (!OpenClipboard(nullptr)) return false;

    bool ok = false;
    if (HANDLE hUni = GetClipboardData(CF_UNICODETEXT)) {
        const SIZE_T bytes = GlobalSize(hUni);
        if (bytes > kMaxImportTextBytes * 2u) {
            outTooLarge = true;
        } else if (const wchar_t* ws = static_cast<const wchar_t*>(GlobalLock(hUni))) {
            const size_t maxChars = bytes / sizeof(wchar_t);
            const size_t len = wcsnlen(ws, maxChars);
            if (len > 0) {
                const int need = WideCharToMultiByte(CP_UTF8, 0, ws, static_cast<int>(len), nullptr, 0, nullptr, nullptr);
                if (need > 0 && static_cast<size_t>(need) <= kMaxImportTextBytes) {
                    out.resize(static_cast<size_t>(need));
                    WideCharToMultiByte(CP_UTF8, 0, ws, static_cast<int>(len), out.data(), need, nullptr, nullptr);
                    ok = true;
                } else if (need > 0) {
                    outTooLarge = true;
                }
            }
            GlobalUnlock(hUni);
        }
    } else if (HANDLE hAnsi = GetClipboardData(CF_TEXT)) {
        const SIZE_T bytes = GlobalSize(hAnsi);
        if (bytes > kMaxImportTextBytes) {
            outTooLarge = true;
        } else if (const char* s = static_cast<const char*>(GlobalLock(hAnsi))) {
            const size_t len = strnlen(s, bytes);
            if (len > 0) {
                out.assign(s, len);
                ok = true;
            }
            GlobalUnlock(hAnsi);
        }
    }
    CloseClipboard();
    return ok;
}

const char* formFactorShortZh(HeadphoneFormFactor ff) noexcept {
    switch (ff) {
        case HeadphoneFormFactor::OverEar: return "头戴";
        case HeadphoneFormFactor::OnEar:   return "压耳";
        case HeadphoneFormFactor::InEar:   return "入耳";
        case HeadphoneFormFactor::Earbud:  return "平头";
        default:                           return "头戴";
    }
}

const char* formFactorFullZh(HeadphoneFormFactor ff) noexcept {
    switch (ff) {
        case HeadphoneFormFactor::OverEar: return "头戴式";
        case HeadphoneFormFactor::OnEar:   return "压耳式";
        case HeadphoneFormFactor::InEar:   return "入耳式";
        case HeadphoneFormFactor::Earbud:  return "半入耳 / 平头式";
        default:                           return "头戴式";
    }
}

}  // namespace

void SpatialStageApp::initAutoEqUi() {
    autoEqStore_.setSmokeTestMode(smokeTestMode_);
    // Lazy loading: keep startup strictly <5 ms! Only load embedded catalog immediately if a saved model needs resolution.
    if (!config_.hpCalSelectedKey.empty() && !config_.hpCalCustomMode) {
        if (autoEqStore_.ensureLoaded()) {
            AutoEqCatalogItem item{};
            if (autoEqStore_.findByKey(config_.hpCalSelectedKey, item)) {
                hpUi_.activeFormFactor = item.formFactor;
                hpUi_.activeHasSameRigHd650 = (item.hd650EntryIdx >= 0);
                if (config_.params.hpCalPeqCount == 0 && item.hasRawProfile) {
                    applySelectedHeadphoneCalibration(config_.params.hpCalEqEnabled, false);
                }
            }
        }
    } else if (config_.hpCalCustomMode && config_.hpCalCustomRawCount > 0 && config_.params.hpCalPeqCount == 0) {
        // Restore active bands from saved raw custom PEQ non-destructively
        config_.params.hpCalPeqCount = config_.hpCalCustomRawCount;
        config_.params.hpCalPeqPreampDb = config_.hpCalCustomRawPreampDb;
        for (int i = 0; i < config_.hpCalCustomRawCount; ++i) {
            config_.params.hpCalPeq[i] = config_.hpCalCustomRawPeq[static_cast<size_t>(i)];
        }
    }
    hpUi_.popupSearchDirty = true;
    hpUi_.pageSearchDirty = true;
}

void SpatialStageApp::setHpCalToast(const std::string& msg, ImU32 col) {
    hpUi_.toastText = msg;
    hpUi_.toastCol = col;
    hpUi_.toastTimerSec = 4.0f;
}

void SpatialStageApp::smokeSelectHeadphoneByQuery(std::string_view query) {
    if (!smokeTestMode_) return;
    if (!autoEqStore_.ensureLoaded()) return;
    const auto matches = autoEqStore_.search(query, 0, true, 5);
    if (!matches.empty()) {
        selectHeadphoneCatalogItem(matches[0], /*autoEnable=*/true);
    }
}

void SpatialStageApp::tickAutoEqOnlineStatus() {
    if (hpUi_.toastTimerSec > 0.0f) {
        hpUi_.toastTimerSec = std::max(0.0f, hpUi_.toastTimerSec - ImGui::GetIO().DeltaTime);
    }

    const AutoEqNetStatus st = autoEqStore_.pollNetStatus();
    const bool stateChanged = (st.state != hpUi_.lastNetStatus.state ||
                               st.message != hpUi_.lastNetStatus.message ||
                               st.completedProfileGen != hpUi_.lastNetStatus.completedProfileGen);
    if (!stateChanged) return;

    if (st.state == AutoEqNetState::Ready && st.cloudAddedCount != hpUi_.lastNetStatus.cloudAddedCount) {
        hpUi_.popupSearchDirty = true;
        hpUi_.pageSearchDirty = true;
        hpUi_.cloudSyncedOnce = true;
        setHpCalToast(st.message, kColGreen);
    } else if (st.state == AutoEqNetState::Ready &&
               hpUi_.lastNetStatus.state == AutoEqNetState::FetchingIndex) {
        hpUi_.popupSearchDirty = true;
        hpUi_.pageSearchDirty = true;
        hpUi_.cloudSyncedOnce = true;
        setHpCalToast(st.message, kColCyan);
    } else if (st.state == AutoEqNetState::Error && st.message != hpUi_.lastNetStatus.message) {
        setHpCalToast(st.message, kColAmber);
    }

    if (st.completedProfileGen != 0 &&
        st.completedProfileGen != hpUi_.lastHandledProfileGen &&
        st.completedProfileGen == hpUi_.pendingCloudGen) {
        hpUi_.lastHandledProfileGen = st.completedProfileGen;
        hpUi_.pendingCloudGen = 0;
        hpUi_.popupSearchDirty = true;
        hpUi_.pageSearchDirty = true;
        if (st.completedProfileOk && st.completedProfileKey == config_.hpCalSelectedKey) {
            applySelectedHeadphoneCalibration(/*autoEnable=*/true, /*saveToDisk=*/true);
            setHpCalToast("已下载并启用：" + config_.hpCalSelectedName, kColGreen);
        } else if (!st.completedProfileOk) {
            setHpCalToast(st.message.empty() ? "云端配置下载失败，请稍后重试" : st.message, kColAmber);
        }
    }

    hpUi_.lastNetStatus = st;
}

void SpatialStageApp::selectHeadphoneCatalogItem(const AutoEqCatalogItem& item, bool autoEnable) {
    config_.hpCalCustomMode = false;
    config_.hpCalCustomLabel.clear();
    config_.hpCalCustomRawCount = 0;
    config_.hpCalCustomRawPreampDb = 0.0f;
    config_.hpCalSelectedKey = item.key;
    config_.hpCalSelectedName = item.name;
    config_.hpCalSelectedSource = item.source;
    hpUi_.activeFormFactor = item.formFactor;
    hpUi_.activeHasSameRigHd650 = (item.hd650EntryIdx >= 0);

    if (item.hasRawProfile && item.raw.bandCount > 0) {
        applySelectedHeadphoneCalibration(autoEnable, /*saveToDisk=*/true);
    } else {
        // Cloud-only entry discovered via online index -> fetch asynchronously & cache locally!
        hpUi_.pendingCloudGen = autoEqStore_.requestFetchCloudProfile(item.key);
        setHpCalToast("正在下载 " + item.name + " 的校准数据...", kColCyan);
    }
}

void SpatialStageApp::applySelectedHeadphoneCalibration(bool autoEnable, bool saveToDisk) {
    if (config_.hpCalCustomMode) {
        // Custom imported/pasted PEQ is applied faithfully as-is (locked, never double-transformed!)
        config_.params.hpCalPeqCount = std::clamp(config_.hpCalCustomRawCount, 0, kMaxCustomPeqBands);
        config_.params.hpCalPeqPreampDb = config_.hpCalCustomRawPreampDb;
        for (int i = 0; i < config_.params.hpCalPeqCount; ++i) {
            config_.params.hpCalPeq[i] = config_.hpCalCustomRawPeq[static_cast<size_t>(i)];
        }
        if (autoEnable && config_.params.hpCalPeqCount > 0) {
            config_.params.hpCalEqEnabled = true;
        }
        ++config_.params.hpCalProfileEpoch;
        pushParamsAndSave(saveToDisk);
        return;
    }

    if (config_.hpCalSelectedKey.empty()) return;
    if (!autoEqStore_.ensureLoaded()) return;

    AutoEqCatalogItem item{};
    if (!autoEqStore_.findByKey(config_.hpCalSelectedKey, item) || !item.hasRawProfile) return;

    hpUi_.activeFormFactor = item.formFactor;
    hpUi_.activeHasSameRigHd650 = (item.hd650EntryIdx >= 0);

    RawAutoEqProfile hd650{};
    const RawAutoEqProfile* hd650Ptr = nullptr;
    if ((item.formFactor == HeadphoneFormFactor::OverEar || item.formFactor == HeadphoneFormFactor::OnEar) &&
        autoEqStore_.findSameRigHd650(item, hd650)) {
        hd650Ptr = &hd650;
    }

    AutoEqCalibrateOptions opts{};
    opts.targetMode = (config_.hpCalTargetMode == 1) ? AutoEqTargetMode::FullBass : AutoEqTargetMode::NaturalBalanced;
    opts.protectSpatialHf = config_.hpCalProtectSpatialHf;
    opts.keepSubBass = config_.hpCalKeepSubBass;
    opts.targetSampleRate = static_cast<double>(std::max(engine_.sampleRate(), 44100));

    const AutoEqFitResult fit = AutoEqCalibrator::calibrate(item.raw, hd650Ptr, opts);
    config_.params.hpCalPeqCount = std::clamp(fit.bandCount, 0, kMaxCustomPeqBands);
    // Always clear explicit preamp after refit so EqBank computes exact peak headroom (DSP Red Team H5!)
    config_.params.hpCalPeqPreampDb = 0.0f;
    for (int i = 0; i < kMaxCustomPeqBands; ++i) {
        config_.params.hpCalPeq[i] = (i < config_.params.hpCalPeqCount) ? fit.bands[static_cast<size_t>(i)] : PeqBandSpec{};
    }
    if (autoEnable) {
        config_.params.hpCalEqEnabled = true;
    }
    ++config_.params.hpCalProfileEpoch;
    pushParamsAndSave(saveToDisk);
}

bool SpatialStageApp::applyCustomHpCalText(std::string_view text, const std::string& label) {
    const AutoEqParseResult parsed = AutoEqCalibrator::parseUserText(text);
    if (!parsed.ok) {
        setHpCalToast(parsed.errorMsg.empty() ? "无法识别该 EQ 配置文本" : parsed.errorMsg, kColAmber);
        return false;
    }

    config_.hpCalCustomMode = true;
    config_.hpCalCustomLabel = AutoEqStore::sanitizeDisplayUtf8(label, 80);
    if (config_.hpCalCustomLabel.empty()) config_.hpCalCustomLabel = "自定义配置";
    config_.hpCalSelectedKey.clear();
    config_.hpCalSelectedName = config_.hpCalCustomLabel;
    config_.hpCalSelectedSource = "自定义导入";

    if (parsed.isCurveOnly) {
        // GraphicEQ: or validated 2-col EQ delta -> fit into <=8 clean low-Q bands
        AutoEqCalibrateOptions opts{};
        opts.protectSpatialHf = config_.hpCalProtectSpatialHf;
        opts.targetSampleRate = static_cast<double>(std::max(engine_.sampleRate(), 44100));
        const AutoEqFitResult fit = AutoEqCalibrator::calibrateDirectCurve(parsed.curveDb, opts);
        config_.hpCalCustomRawCount = std::clamp(fit.bandCount, 0, kMaxCustomPeqBands);
        config_.hpCalCustomRawPreampDb = 0.0f;
        for (int i = 0; i < kMaxCustomPeqBands; ++i) {
            config_.hpCalCustomRawPeq[static_cast<size_t>(i)] =
                (i < config_.hpCalCustomRawCount) ? fit.bands[static_cast<size_t>(i)] : PeqBandSpec{};
        }
    } else {
        config_.hpCalCustomRawCount = std::clamp(parsed.raw.bandCount, 0, kMaxCustomPeqBands);
        config_.hpCalCustomRawPreampDb = parsed.raw.preampDb;
        for (int i = 0; i < kMaxCustomPeqBands; ++i) {
            config_.hpCalCustomRawPeq[static_cast<size_t>(i)] =
                (i < config_.hpCalCustomRawCount) ? parsed.raw.bands[static_cast<size_t>(i)] : PeqBandSpec{};
        }
    }

    if (config_.hpCalCustomRawCount <= 0) {
        setHpCalToast("该配置中没有需要调整的频段（全频为 0 dB）", kColAmber);
        return false;
    }

    applySelectedHeadphoneCalibration(/*autoEnable=*/true, /*saveToDisk=*/true);
    if (!parsed.warningMsg.empty()) {
        setHpCalToast(parsed.warningMsg, kColAmber);
    } else {
        setHpCalToast("已启用自定义配置：" + config_.hpCalCustomLabel +
                      "（" + std::to_string(config_.hpCalCustomRawCount) + " 段滤波）", kColGreen);
    }
    return true;
}

bool SpatialStageApp::openHpCalFileDialog() {
    std::wstring fileBuf(4096, L'\0');
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = hwnd_;
    ofn.lpstrFilter = L"耳机 EQ 配置 (*.txt)\0*.txt\0所有文件 (*.*)\0*.*\0";
    ofn.lpstrFile = fileBuf.data();
    ofn.nMaxFile = static_cast<DWORD>(fileBuf.size());
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
    if (!GetOpenFileNameW(&ofn)) return false;

    const std::filesystem::path fpath(fileBuf.c_str());
    std::error_code ec;
    if (!std::filesystem::is_regular_file(fpath, ec)) {
        setHpCalToast("无法打开所选文件", kColAmber);
        return false;
    }
    const auto fsize = std::filesystem::file_size(fpath, ec);
    if (ec || fsize == 0 || fsize > kMaxImportTextBytes) {
        setHpCalToast("文件为空或超过 256 KB 上限，请确认是有效的 EQ 文本文件", kColAmber);
        return false;
    }

    std::ifstream ifs(fpath, std::ios::binary);
    if (!ifs) {
        setHpCalToast("读取文件失败", kColAmber);
        return false;
    }
    std::string content(static_cast<size_t>(fsize), '\0');
    ifs.read(content.data(), static_cast<std::streamsize>(content.size()));
    const auto got = ifs.gcount();
    if (got <= 0) {
        setHpCalToast("读取文件失败", kColAmber);
        return false;
    }
    content.resize(static_cast<size_t>(got));

    const std::string label = AudioDeviceManager::wideToUtf8(fpath.stem().wstring());
    return applyCustomHpCalText(content, label);
}

// =============================================================================
// SOUNDSTAGE CENTERED QUICK HEADPHONE SELECTOR + IME-SAFE DROPDOWN POPUP
// =============================================================================
float SpatialStageApp::calcSoundstageHeadphoneClusterWidth(float maxPillW, bool& outVisible,
                                                           std::string& outLabel, int& outState,
                                                           bool& outHasDetail) const {
    const auto& p = config_.params;
    const bool isHt = (p.outputTarget != OutputTarget::Headphones);
    const bool pausedBySpatial = p.hpCalEqEnabled && p.hpCalOnlyWhenSpatialOn && !p.spatialEnabled;
    outHasDetail = !config_.hpCalSelectedName.empty() || config_.hpCalCustomMode;

    // In Home Theater mode, hide when OFF so speaker users see zero headphone clutter;
    // when ON, show dimmed bypass badge so users transparently know it is bypassed!
    outVisible = !(isHt && !p.hpCalEqEnabled);
    if (!outVisible) {
        outLabel.clear();
        outState = 0;
        return 0.0f;
    }

    if (!p.hpCalEqEnabled) {
        outLabel = "选择耳机";
        outState = 0;
    } else if (isHt) {
        outLabel = (config_.hpCalSelectedName.empty() ? "已校准" : config_.hpCalSelectedName) + " · 音箱旁路";
        outState = 2;
    } else if (pausedBySpatial) {
        outLabel = (config_.hpCalSelectedName.empty() ? "已校准" : config_.hpCalSelectedName) + " · 已暂停";
        outState = 2;
    } else {
        outLabel = config_.hpCalSelectedName.empty() ? "已开启优化" : config_.hpCalSelectedName;
        outState = 1;
    }

    ImGui::PushFont(fonts_.regular, 18.0f);
    const float pillW = CalcDolbyHeadphonePillWidth(outLabel.c_str(), maxPillW, dpiScale_);
    ImGui::PopFont();
    const float detailW = outHasDetail ? dp(34.0f) : 0.0f;
    const float detailGap = outHasDetail ? dp(6.0f) : 0.0f;
    return pillW + detailGap + detailW;
}

void SpatialStageApp::renderSoundstageHeadphoneQuickBar(float clusterStartX, float topY, float maxPillW) {
    bool visible = false;
    std::string pillLabel;
    int pillState = 0;
    bool hasSelection = false;
    const float clusterW = calcSoundstageHeadphoneClusterWidth(maxPillW, visible, pillLabel, pillState, hasSelection);
    if (!visible) return;

    const auto& p = config_.params;
    const bool isHt = (p.outputTarget != OutputTarget::Headphones);
    const bool pausedBySpatial = p.hpCalEqEnabled && p.hpCalOnlyWhenSpatialOn && !p.spatialEnabled;
    const float btnH = dp(34.0f);
    const float detailW = hasSelection ? dp(34.0f) : 0.0f;
    const float detailGap = hasSelection ? dp(6.0f) : 0.0f;

    ImGui::PushFont(fonts_.regular, 18.0f);
    ImGui::SetCursorPos(ImVec2(clusterStartX, topY));
    const ImVec2 pillScrP0 = ImGui::GetCursorScreenPos();
    float actualPillW = 0.0f;
    const bool pillClicked = DolbyHeadphonePill("##stage_hp_pill", pillLabel.c_str(), pillState, maxPillW, btnH,
                                                dpiScale_, &actualPillW);
    const ImVec2 pillScrP1(pillScrP0.x + actualPillW, pillScrP0.y + btnH);
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
        if (pillState == 2 && isHt) {
            DolbyTooltip("当前为家庭影院音箱模式，耳机优化已自动旁路；切回耳机后自动恢复", dpiScale_);
        } else if (pillState == 2 && pausedBySpatial) {
            DolbyTooltip("已开启「仅开启空间音效时生效」，开启空间音效后自动恢复耳机优化", dpiScale_);
        } else if (pillState == 1) {
            DolbyTooltipFmt(dpiScale_, "当前耳机优化：%s（强度 %.0f%%）\n点击切换耳机或关闭优化",
                            config_.hpCalSelectedName.c_str(), p.hpCalEqStrength * 100.0f);
        } else {
            DolbyTooltip("选择你的耳机型号，自动修正音色偏色并保留自然空间定位", dpiScale_);
        }
    }

    const int curFrame = ImGui::GetFrameCount();
    const bool triggerOpen = (pillClicked && (curFrame - hpUi_.popupClosedFrame > 1)) ||
                             (smokeTestMode_ && hpUi_.smokeOpenPopupOnce);
    if (triggerOpen) {
        hpUi_.smokeOpenPopupOnce = false;
        autoEqStore_.ensureLoaded();
        hpUi_.popupQueryBuf[0] = '\0';
        hpUi_.popupSearchDirty = true;
        hpUi_.resetPopupScroll = true;
        ImGui::OpenPopup("##hp_quick_popup");
    }

    if (hasSelection) {
        ImGui::SetCursorPos(ImVec2(clusterStartX + actualPillW + detailGap, topY));
        if (DolbyIconButton("##stage_hp_detail", VectorIcon::Sliders, ImVec2(detailW, btnH), dpiScale_, pillState == 1)) {
            autoEqStore_.ensureLoaded();
            eqSubTab_ = 1;
            activePage_ = AppPage::Equalizer;
        }
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
            DolbyTooltip("前往「均衡器 → 耳机优化」查看频响曲线、等响补偿与 Preamp", dpiScale_);
        }
    }

    // ---- IME-SAFE CENTER-ALIGNED DROPDOWN POPUP (0.0 px DPI-INVARIANT FOOTER MATH!) ----
    const ImVec2 vpSz = ImGui::GetMainViewport()->Size;
    const float popW = dp(374.0f);
    const float availBelow = vpSz.y - pillScrP1.y - dp(14.0f);
    const float popH = std::min(dp(420.0f), std::max(dp(220.0f), availBelow));
    const float popCenterX = std::clamp(pillScrP0.x + clusterW * 0.5f,
                                        popW * 0.5f + dp(12.0f),
                                        std::max(popW * 0.5f + dp(12.0f), vpSz.x - popW * 0.5f - dp(12.0f)));
    const float popTopY = std::min(pillScrP1.y + dp(6.0f), std::max(dp(12.0f), vpSz.y - dp(8.0f) - popH));
    ImGui::SetNextWindowPos(ImVec2(popCenterX, popTopY), ImGuiCond_Appearing, ImVec2(0.5f, 0.0f));
    ImGui::SetNextWindowSize(ImVec2(popW, popH), ImGuiCond_Always);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(dp(12.0f), dp(10.0f)));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, dp(10.0f));
    ImGui::PushStyleColor(ImGuiCol_PopupBg, ImVec4(0.067f, 0.086f, 0.133f, 0.985f));
    ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0.149f, 0.847f, 0.965f, 0.45f));

    const ImGuiWindowFlags popFlags = ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse |
                                      ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoResize;
    if (ImGui::BeginPopup("##hp_quick_popup", popFlags)) {
        hpUi_.popupClosedFrame = curFrame;
        const float innerW = ImGui::GetContentRegionAvail().x;
        const float itemSpY = ImGui::GetStyle().ItemSpacing.y;
        ImDrawList* pdl = ImGui::GetWindowDrawList();

        // 1. Auto-focused IME-safe search input (1st Esc clears typed query, Esc on empty closes popup!)
        ImGui::PushFont(fonts_.regular, 18.0f);
        const bool wasEmptyBeforeInput = (hpUi_.popupQueryBuf[0] == '\0');
        ImGui::SetNextItemWidth(innerW);
        if (ImGui::IsWindowAppearing() && !smokeTestMode_) {
            ImGui::SetKeyboardFocusHere();
        }
        ImGui::PushStyleColor(ImGuiCol_FrameBg, ImVec4(0.10f, 0.13f, 0.20f, 0.96f));
        const bool enterPressed = ImGui::InputTextWithHint(
            "##hp_pop_q", "搜索型号，如 HD 490 / XM5 / 索尼",
            hpUi_.popupQueryBuf.data(), hpUi_.popupQueryBuf.size(),
            ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_EscapeClearsAll);
        ImGui::PopStyleColor();
        if (ImGui::IsItemEdited()) {
            hpUi_.popupSearchDirty = true;
            hpUi_.resetPopupScroll = true;
        }
        if (wasEmptyBeforeInput && ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
            ImGui::CloseCurrentPopup();
        }
        if (hpUi_.popupSearchDirty) {
            hpUi_.popupResults = autoEqStore_.search(hpUi_.popupQueryBuf.data(), /*formFilter=*/0,
                                                     /*deduplicateByModel=*/true, 40);
            hpUi_.popupSearchDirty = false;
        }
        if (enterPressed && hpUi_.popupQueryBuf[0] != '\0' && !hpUi_.popupResults.empty()) {
            selectHeadphoneCatalogItem(hpUi_.popupResults[0], /*autoEnable=*/true);
            ImGui::CloseCurrentPopup();
        }

        // 2. Prominent Fixed Row 0: Turn Off Headphone Optimization (warm amber highlight + bold when ON!)
        {
            const float rowH = dp(38.0f);
            const ImVec2 rp0 = ImGui::GetCursorScreenPos();
            const bool offSel = !config_.params.hpCalEqEnabled;
            if (ImGui::InvisibleButton("##hp_pop_off", ImVec2(innerW, rowH))) {
                if (config_.params.hpCalEqEnabled) {
                    config_.params.hpCalEqEnabled = false;
                    pushParamsAndSave(true);
                }
                ImGui::CloseCurrentPopup();
            }
            const bool hov = ImGui::IsItemHovered();
            const ImVec2 rp1(rp0.x + innerW, rp0.y + rowH);
            const float rcy = rp0.y + rowH * 0.5f;

            if (offSel) {
                pdl->AddRectFilled(rp0, rp1, IM_COL32(38, 216, 246, hov ? 48 : 34), dp(7.5f));
                pdl->AddRect(rp0, rp1, IM_COL32(38, 216, 246, 155), dp(7.5f), 0, 1.2f);
                DrawVectorIcon(pdl, VectorIcon::Check, ImVec2(rp0.x + dp(15.0f), rcy), dp(6.2f), kColCyanBright, dpiScale_);
            } else {
                // High-visibility warm orange-amber action pill so users can turn OFF optimization in one glance!
                pdl->AddRectFilled(rp0, rp1, hov ? IM_COL32(249, 115, 22, 82) : IM_COL32(249, 115, 22, 46), dp(7.5f));
                pdl->AddRect(rp0, rp1, hov ? IM_COL32(253, 186, 116, 235) : IM_COL32(251, 146, 60, 195), dp(7.5f), 0, 1.35f);
                DrawVectorIcon(pdl, VectorIcon::CloseX, ImVec2(rp0.x + dp(15.0f), rcy), dp(5.8f),
                               IM_COL32(253, 186, 116, 255), dpiScale_);
            }

            ImGui::PushFont(fonts_.bold ? fonts_.bold : fonts_.regular, 18.0f);
            const char* offTxt = offSel ? "当前已关闭（耳机原声）" : "关闭耳机优化 · 还原耳机原声";
            const ImVec2 ots = ImGui::CalcTextSize(offTxt);
            pdl->AddText(ImVec2(rp0.x + dp(31.0f), rcy - ots.y * 0.5f),
                         offSel ? kColCyanBright : IM_COL32(255, 232, 206, 255), offTxt);
            ImGui::PopFont();

            // Crisp hairline divider drawn directly via DrawList (zero extra ImGui::Separator ItemSpacing drift!)
            const float divY = rp1.y + (itemSpY + dp(4.0f)) * 0.5f;
            pdl->AddLine(ImVec2(rp0.x + dp(2.0f), divY), ImVec2(rp1.x - dp(2.0f), divY), kColHairlineMid, 1.0f);
            ImGui::SetCursorPosY(ImGui::GetCursorPosY() + dp(4.0f));
        }

        // Optional slim amber context notice when bypassed in Home Theater or paused in Stereo mode
        if (isHt || pausedBySpatial) {
            ImGui::PushFont(fonts_.regular, 14.5f);
            ImGui::TextColored(ImVec4(0.98f, 0.78f, 0.30f, 0.95f), "%s",
                               isHt ? "当前为家庭影院模式，切换回耳机后自动生效"
                                    : "原声模式下已暂停，开启空间音效后自动生效");
            ImGui::PopFont();
        }

        // 3. Scrollable deduplicated top-40 headphone list (exact pixel-exact footer budget!)
        const float footerBtnH = dp(34.0f);
        const float footerDivGap = dp(9.0f);
        const float footerReservedH = itemSpY + footerDivGap + footerBtnH;
        const float listH = std::max(dp(72.0f), ImGui::GetContentRegionAvail().y - footerReservedH);

        ImGui::BeginChild("##hp_pop_list", ImVec2(innerW, listH), ImGuiChildFlags_None);
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(dp(8.0f), dp(2.0f)));
        if (hpUi_.resetPopupScroll) {
            ImGui::SetScrollY(0.0f);
            hpUi_.resetPopupScroll = false;
        }
        if (hpUi_.popupResults.empty()) {
            ImGui::SetCursorPosY(ImGui::GetCursorPosY() + dp(12.0f));
            ImGui::PushFont(fonts_.regular, 17.0f);
            ImGui::TextDisabled("本地未找到匹配的耳机型号");
            ImGui::SetCursorPosY(ImGui::GetCursorPosY() + dp(4.0f));
            ImGui::PushFont(fonts_.regular, 15.5f);
            ImGui::TextDisabled("可点击下方「联网找新款」或前往详细调节粘贴配置");
            ImGui::PopFont();
            ImGui::PopFont();
        } else {
            const float listW = ImGui::GetContentRegionAvail().x;
            const float rowH = dp(36.0f);
            ImDrawList* ldl = ImGui::GetWindowDrawList();
            for (int i = 0; i < static_cast<int>(hpUi_.popupResults.size()); ++i) {
                const auto& it = hpUi_.popupResults[static_cast<size_t>(i)];
                const bool isSel = config_.params.hpCalEqEnabled && !config_.hpCalCustomMode &&
                                   (config_.hpCalSelectedKey == it.key);
                ImGui::PushID(i);
                const ImVec2 rp0 = ImGui::GetCursorScreenPos();
                if (ImGui::InvisibleButton("##row", ImVec2(listW, rowH))) {
                    selectHeadphoneCatalogItem(it, /*autoEnable=*/true);
                    ImGui::CloseCurrentPopup();
                }
                const bool hov = ImGui::IsItemHovered();
                if (isSel) {
                    ldl->AddRectFilled(rp0, ImVec2(rp0.x + listW, rp0.y + rowH), IM_COL32(38, 216, 246, 34), dp(6.0f));
                } else if (hov) {
                    ldl->AddRectFilled(rp0, ImVec2(rp0.x + listW, rp0.y + rowH), IM_COL32(255, 255, 255, 16), dp(6.0f));
                }
                const float rcy = rp0.y + rowH * 0.5f;
                if (isSel) {
                    DrawVectorIcon(ldl, VectorIcon::Check, ImVec2(rp0.x + dp(11.0f), rcy), dp(5.8f), kColCyanBright, dpiScale_);
                }
                ImGui::PushFont(fonts_.regular, 15.5f);
                const std::string tag = it.isCloudOnly ? "云端" : std::string(formFactorShortZh(it.formFactor));
                const ImVec2 tts = ImGui::CalcTextSize(tag.c_str());
                const float tagPad = dp(8.0f);
                const float cloudSpace = it.isCloudOnly ? dp(14.0f) : 0.0f;
                const float tagRight = rp0.x + listW - dp(8.0f);
                ldl->AddText(ImVec2(tagRight - tts.x, rcy - tts.y * 0.5f),
                             it.isCloudOnly ? kColCyan : kColTextMuted, tag.c_str());
                if (it.isCloudOnly) {
                    DrawVectorIcon(ldl, VectorIcon::Cloud,
                                   ImVec2(tagRight - tts.x - dp(8.0f), rcy), dp(5.2f), kColCyan, dpiScale_);
                }
                ImGui::PopFont();

                const float nameX = rp0.x + dp(26.0f);
                const float maxNameW = std::max(dp(80.0f), (tagRight - tts.x - cloudSpace - tagPad) - nameX);
                const std::string dispName = TruncateUtf8ToWidth(it.name, maxNameW);
                const ImVec2 nts = ImGui::CalcTextSize(dispName.c_str());
                ldl->AddText(ImVec2(nameX, rcy - nts.y * 0.5f),
                             isSel ? kColCyanBright : kColTextPrimary, dispName.c_str());

                if (hov && ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
                    DolbyTooltipFmt(dpiScale_, "%s\n%s · 数据来源：%s%s",
                                    it.name.c_str(), formFactorFullZh(it.formFactor), it.source.c_str(),
                                    it.rigDisplay.empty() ? "" : (" (" + it.rigDisplay + ")").c_str());
                }
                ImGui::PopID();
            }
        }
        ImGui::PopStyleVar();
        ImGui::EndChild();

        // 4. Bottom Action Strip: [ 联网找新款 ] | [ 详细调节 ] — 0.0 px clipping at every DPI!
        const ImVec2 footScr = ImGui::GetCursorScreenPos();
        pdl->AddLine(ImVec2(footScr.x, footScr.y + dp(1.0f)),
                     ImVec2(footScr.x + innerW, footScr.y + dp(1.0f)), kColHairlineMid, 1.0f);
        ImGui::SetCursorPosY(ImGui::GetCursorPosY() + footerDivGap);
        const float bGap = dp(8.0f);
        const float halfW = std::floor((innerW - bGap) * 0.5f);
        ImGui::PushFont(fonts_.regular, 17.5f);
        if (DolbyOutlineButton("联网找新款##pop_online", ImVec2(halfW, footerBtnH), dpiScale_)) {
            std::snprintf(hpUi_.pageQueryBuf.data(), hpUi_.pageQueryBuf.size(), "%s", hpUi_.popupQueryBuf.data());
            hpUi_.pageSearchDirty = true;
            hpUi_.resetPageScroll = true;
            ImGui::CloseCurrentPopup();
            eqSubTab_ = 1;
            activePage_ = AppPage::Equalizer;
            if (!hpUi_.cloudSyncedOnce) {
                autoEqStore_.requestOnlineIndexRefresh();
            }
        }
        ImGui::SameLine(0, bGap);
        if (DolbyOutlineButton("详细调节##pop_detail", ImVec2(halfW, footerBtnH), dpiScale_, true)) {
            ImGui::CloseCurrentPopup();
            eqSubTab_ = 1;
            activePage_ = AppPage::Equalizer;
        }
        ImGui::PopFont();
        ImGui::PopFont();
        ImGui::EndPopup();
    }
    ImGui::PopStyleColor(2);
    ImGui::PopStyleVar(2);
    ImGui::PopFont();
}

// =============================================================================
// EQUALIZER SUB-TAB 1: 耳机优化 (AutoEq — ENLARGED TYPOGRAPHY & PIXEL-SAFE!)
// =============================================================================
void SpatialStageApp::renderEqualizerHeadphoneSubPage(float width, float height,
                                                      float padX, float contentW,
                                                      float topY, float subTabRightX,
                                                      bool narrowTopBar) {
    (void)width;
    autoEqStore_.ensureLoaded();
    auto& p = config_.params;
    const bool hasSelection = !config_.hpCalSelectedKey.empty() || config_.hpCalCustomMode;
    const bool isFetching = (hpUi_.lastNetStatus.state == AutoEqNetState::FetchingIndex ||
                             hpUi_.lastNetStatus.state == AutoEqNetState::FetchingProfile);

    // 1. Top Row: inline toggle + Option A Preamp + right-aligned [导入 .txt] [粘贴] [默认]
    ImGui::PushFont(fonts_.regular, 17.5f);
    const float bImpW = ImGui::CalcTextSize("导入 .txt").x + dp(narrowTopBar ? 18.0f : 22.0f);
    const float bPstW = ImGui::CalcTextSize("粘贴").x + dp(narrowTopBar ? 18.0f : 22.0f);
    const float bDefW = std::max(dp(narrowTopBar ? 58.0f : 72.0f),
                                 ImGui::CalcTextSize("默认").x + dp(narrowTopBar ? 22.0f : 28.0f));
    const float bGap  = dp(7.0f);
    const float bH    = dp(34.0f);
    const float rightBtnsW = bImpW + bGap + bPstW + bGap + bDefW;
    ImGui::PopFont();

    const float togX = subTabRightX + dp(narrowTopBar ? 10.0f : 16.0f);
    const char* togOnLbl  = narrowTopBar ? "开" : "已开启";
    const char* togOffLbl = narrowTopBar ? "关" : "已关闭";
    ImGui::SetCursorPos(ImVec2(togX, topY + dp(4.0f)));
    ImGui::PushFont(fonts_.regular, 18.5f);
    const float togW = CalcDolbyToggleWidth(togOnLbl, togOffLbl, dpiScale_);
    if (!hasSelection) ImGui::BeginDisabled();
    if (DolbyToggle("##hp_page_on", &p.hpCalEqEnabled, togOnLbl, togOffLbl, dpiScale_)) {
        if (p.hpCalEqEnabled && p.hpCalPeqCount == 0 && !config_.hpCalCustomMode) {
            applySelectedHeadphoneCalibration(/*autoEnable=*/true, /*saveToDisk=*/true);
        } else {
            pushParamsAndSave(true);
        }
    }
    if (!hasSelection) {
        ImGui::EndDisabled();
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled | ImGuiHoveredFlags_DelayShort)) {
            DolbyTooltip("请先在左侧列表选择你的耳机型号，或点击右侧导入/粘贴配置", dpiScale_);
        }
    }
    ImGui::PopFont();

    // Option A Preamp (Headphone Optimization independent user Preamp, stacks cleanly on equal-loudness!)
    {
        ImGui::PushFont(fonts_.regular, 17.0f);
        const float preW = CalcDolbyPreampBoxWidth(dpiScale_);
        const float availLeft = togX + togW + dp(12.0f);
        const float availRight = padX + contentW - rightBtnsW - dp(12.0f);
        const float preX = std::clamp((availLeft + availRight - preW) * 0.5f,
                                      availLeft, std::max(availLeft, availRight - preW));
        ImGui::SetCursorPos(ImVec2(preX, topY + dp(2.0f)));
        if (!hasSelection) ImGui::BeginDisabled();
        bool preActive = false;
        if (DolbyPreampBox("##hp_preamp", &p.hpCalUserPreampDb, -12.0f, 12.0f,
                           hpPreampBuf_, sizeof(hpPreampBuf_), preampEpoch_, fonts_.mono, dpiScale_, &preActive)) {
            // Do NOT bump hpCalProfileEpoch -> 10 ms smoothPreamp_ glides clicklessly without bank swap!
            pushParamsAndSave(true);
        }
        if (preActive) activePreampTab_ = 1;
        else if (activePreampTab_ == 1) activePreampTab_ = -1;
        if (!hasSelection) ImGui::EndDisabled();
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled | ImGuiHoveredFlags_DelayShort)) {
            DolbyTooltip(hasSelection
                             ? "耳机优化手动前置增益（-12.0 ~ +12.0 dB，叠加在自动等响补偿之上）\n"
                               "点击直接输入数值，回车生效，滚轮 ±0.5 dB，双击 Preamp 归零"
                             : "请先选择耳机型号或导入配置后再调节 Preamp",
                         dpiScale_);
        }
        ImGui::PopFont();
    }

    // Right-aligned action buttons
    ImGui::PushFont(fonts_.regular, 17.5f);
    const float bx0 = padX + contentW - rightBtnsW;
    ImGui::SetCursorPos(ImVec2(bx0, topY + dp(1.0f)));
    if (DolbyOutlineButton("导入 .txt##hp_imp", ImVec2(bImpW, bH), dpiScale_)) {
        openHpCalFileDialog();
    }
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
        DolbyTooltip("导入本地 EQ 配置文件（支持 AutoEq / Squiglink / Equalizer APO .txt）", dpiScale_);
    }

    ImGui::SetCursorPos(ImVec2(bx0 + bImpW + bGap, topY + dp(1.0f)));
    if (DolbyOutlineButton("粘贴##hp_paste", ImVec2(bPstW, bH), dpiScale_)) {
        std::string clip;
        bool tooLarge = false;
        if (readBoundedClipboardUtf8(clip, tooLarge)) {
            applyCustomHpCalText(clip, "剪贴板配置");
        } else if (tooLarge) {
            setHpCalToast("剪贴板文本超过 256 KB 上限，请确认复制的是 EQ 配置", kColAmber);
        } else {
            setHpCalToast("剪贴板中没有可用的文本内容", kColAmber);
        }
    }
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
        DolbyTooltip("从剪贴板直接粘贴在 AutoEq 或 Squiglink 复制的 EQ 文本", dpiScale_);
    }

    const bool knobsAtDefault = (std::abs(p.hpCalEqStrength - 0.65f) <= 0.005f) &&
                                (config_.hpCalTargetMode == 0) &&
                                config_.hpCalProtectSpatialHf &&
                                config_.hpCalKeepSubBass &&
                                !p.hpCalOnlyWhenSpatialOn &&
                                (std::abs(p.hpCalUserPreampDb) <= 0.05f);
    ImGui::SetCursorPos(ImVec2(bx0 + bImpW + bGap + bPstW + bGap, topY + dp(1.0f)));
    if (knobsAtDefault) ImGui::BeginDisabled();
    if (DolbyOutlineButton("默认##hp_reset_knobs", ImVec2(bDefW, bH), dpiScale_, !knobsAtDefault)) {
        p.hpCalEqStrength = 0.65f;
        p.hpCalUserPreampDb = 0.0f;
        FormatPreampText(0.0f, hpPreampBuf_, sizeof(hpPreampBuf_));
        ++preampEpoch_;
        if (activePreampTab_ == 1) activePreampTab_ = -1;
        config_.hpCalTargetMode = 0;
        config_.hpCalProtectSpatialHf = true;
        config_.hpCalKeepSubBass = true;
        p.hpCalOnlyWhenSpatialOn = false;
        if (hasSelection && !config_.hpCalCustomMode) {
            applySelectedHeadphoneCalibration(p.hpCalEqEnabled, /*saveToDisk=*/true);
        } else {
            pushParamsAndSave(true);
        }
        setHpCalToast("已恢复默认优化参数（保留当前耳机）", kColCyan);
    }
    if (knobsAtDefault) ImGui::EndDisabled();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled | ImGuiHoveredFlags_DelayShort)) {
        DolbyTooltip(knobsAtDefault ? "当前耳机优化参数已是推荐默认设置"
                                    : "恢复强度 (65%)、Preamp (0.0 dB)、调音风格与保护开关为推荐默认值（不影响已选耳机）",
                     dpiScale_);
    }
    ImGui::PopFont();

    // 2. High-Resolution Live FR Curve Plot (tuned 72..92 dp height leaves generous room for upscaled typography!)
    const float plotY = topY + dp(44.0f);
    const float plotH = std::clamp(height * 0.15f, dp(72.0f), dp(92.0f));
    ImGui::SetCursorPos(ImVec2(padX, plotY));
    drawHpCalEqPlot(contentW, plotH);

    // 3. Lower Two-Column Glass Cards (verified zero-scrollbar at 1320x840 & 125% 1080p!)
    const float cardsY = plotY + plotH + dp(12.0f);
    const float cardsH = std::max(dp(180.0f), height - cardsY - dp(12.0f));
    const float colGap = dp(16.0f);
    const float leftW = std::floor((contentW - colGap) * 0.54f);
    const float rightW = contentW - colGap - leftW;

    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 winP0 = ImGui::GetWindowPos();

    // ---- LEFT GLASS CARD: MODEL SEARCH & SOURCE LIST (ENLARGED 18/16.5/15.5 px!) ----
    {
        const ImVec2 lc0(winP0.x + padX, winP0.y + cardsY);
        const ImVec2 lc1(lc0.x + leftW, lc0.y + cardsH);
        dl->AddRectFilled(lc0, lc1, kColGlassBg, dp(10.0f));
        dl->AddRect(lc0, lc1, kColHairlineMid, dp(10.0f), 0, 1.0f);

        const float cPad = dp(12.0f);
        ImGui::SetCursorPos(ImVec2(padX + cPad, cardsY + cPad));
        ImGui::BeginChild("##hp_left_card", ImVec2(leftW - cPad * 2.0f, cardsH - cPad * 2.0f),
                          ImGuiChildFlags_None, ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
        const float lw = ImGui::GetContentRegionAvail().x;

        // Search box + [联网搜新款] (matched GetFrameHeight() at EVERY DPI!)
        ImGui::PushFont(fonts_.regular, 18.0f);
        const float inputH = ImGui::GetFrameHeight();
        const float netBtnW = ImGui::CalcTextSize("联网搜新款").x + dp(22.0f);
        const float sGap = dp(8.0f);
        ImGui::SetNextItemWidth(std::max(dp(110.0f), lw - netBtnW - sGap));
        ImGui::PushStyleColor(ImGuiCol_FrameBg, ImVec4(0.08f, 0.11f, 0.17f, 0.95f));
        ImGui::InputTextWithHint("##hp_page_q", "搜索型号，如 HD 490 / XM5 / 索尼",
                                 hpUi_.pageQueryBuf.data(), hpUi_.pageQueryBuf.size());
        ImGui::PopStyleColor();
        if (ImGui::IsItemEdited()) {
            hpUi_.pageSearchDirty = true;
            hpUi_.resetPageScroll = true;
        }
        ImGui::SameLine(0, sGap);
        if (isFetching) ImGui::BeginDisabled();
        if (DolbyOutlineButton(isFetching ? "同步中...##hp_sync" : "联网搜新款##hp_sync",
                               ImVec2(netBtnW, inputH), dpiScale_, !hpUi_.cloudSyncedOnce)) {
            autoEqStore_.requestOnlineIndexRefresh();
        }
        if (isFetching) ImGui::EndDisabled();
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled | ImGuiHoveredFlags_DelayShort)) {
            DolbyTooltip("联网检查 AutoEq 官方最新型号目录并缓存到本地（仅在你点击时联网）", dpiScale_);
        }
        ImGui::PopFont();

        // Filter row: [ 全部 | 头戴 | 入耳 ] + subtle count (rely on ItemSpacing.y -> no extra Dummy!)
        ImGui::PushFont(fonts_.regular, 16.5f);
        const char* fLbls[3] = { "全部", "头戴", "入耳" };
        if (DolbySegmented("##hp_form_flt", fLbls, 3, &hpUi_.formFilter, dp(216.0f), dp(32.0f), dpiScale_)) {
            hpUi_.pageSearchDirty = true;
            hpUi_.resetPageScroll = true;
        }
        ImGui::PushFont(fonts_.regular, 15.5f);
        char cntBuf[48];
        std::snprintf(cntBuf, sizeof(cntBuf), "本地 %d 条", autoEqStore_.totalCount());
        const float cntW = ImGui::CalcTextSize(cntBuf).x;
        if (lw - dp(224.0f) >= cntW) {
            ImGui::SameLine();
            ImGui::SetCursorPosX(lw - cntW);
            ImGui::SetCursorPosY(ImGui::GetCursorPosY() + dp(6.0f));
            ImGui::TextDisabled("%s", cntBuf);
        }
        ImGui::PopFont();
        ImGui::PopFont();

        if (hpUi_.pageSearchDirty) {
            hpUi_.pageResults = autoEqStore_.search(hpUi_.pageQueryBuf.data(), hpUi_.formFilter,
                                                    /*deduplicateByModel=*/false, 80);
            hpUi_.pageSearchDirty = false;
        }

        // Scrollable full results list (36 dp rows, 18.0f model names, 15.5f lab attribution!)
        const float listH = std::max(dp(60.0f), ImGui::GetContentRegionAvail().y);
        ImGui::BeginChild("##hp_page_list", ImVec2(lw, listH), ImGuiChildFlags_None);
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(dp(8.0f), dp(2.0f)));
        if (hpUi_.resetPageScroll) {
            ImGui::SetScrollY(0.0f);
            hpUi_.resetPageScroll = false;
        }
        if (hpUi_.pageResults.empty()) {
            ImGui::SetCursorPosY(ImGui::GetCursorPosY() + dp(12.0f));
            ImGui::PushFont(fonts_.regular, 18.0f);
            ImGui::TextDisabled("未在本地找到「%s」", hpUi_.pageQueryBuf.data());
            ImGui::SetCursorPosY(ImGui::GetCursorPosY() + dp(8.0f));
            if (!isFetching && DolbyOutlineButton("联网查找云端新款##hp_empty_net", ImVec2(dp(184.0f), dp(34.0f)), dpiScale_, true)) {
                autoEqStore_.requestOnlineIndexRefresh();
            }
            ImGui::PopFont();
        } else {
            const float rowW = ImGui::GetContentRegionAvail().x;
            const float rowH = dp(36.0f);
            ImDrawList* ldl = ImGui::GetWindowDrawList();
            for (int i = 0; i < static_cast<int>(hpUi_.pageResults.size()); ++i) {
                const auto& it = hpUi_.pageResults[static_cast<size_t>(i)];
                const bool isSel = !config_.hpCalCustomMode && (config_.hpCalSelectedKey == it.key);
                ImGui::PushID(i);
                const ImVec2 rp0 = ImGui::GetCursorScreenPos();
                if (ImGui::InvisibleButton("##hprow", ImVec2(rowW, rowH))) {
                    selectHeadphoneCatalogItem(it, /*autoEnable=*/true);
                }
                const bool hov = ImGui::IsItemHovered();
                if (isSel) {
                    ldl->AddRectFilled(rp0, ImVec2(rp0.x + rowW, rp0.y + rowH), IM_COL32(38, 216, 246, 34), dp(6.0f));
                    ldl->AddRectFilled(rp0, ImVec2(rp0.x + dp(3.0f), rp0.y + rowH), kColCyan, 1.5f);
                } else if (hov) {
                    ldl->AddRectFilled(rp0, ImVec2(rp0.x + rowW, rp0.y + rowH), IM_COL32(255, 255, 255, 16), dp(6.0f));
                }

                const float rcy = rp0.y + rowH * 0.5f;
                ImGui::PushFont(fonts_.regular, 15.5f);
                std::string meta = it.source;
                if (it.isRecommended) meta += " · 推荐";
                else if (it.isCloudOnly) meta += " · 云端";
                const ImVec2 mts = ImGui::CalcTextSize(meta.c_str());
                const float metaRight = rp0.x + rowW - dp(8.0f);
                const float cloudW = it.isCloudOnly ? dp(14.0f) : 0.0f;
                ldl->AddText(ImVec2(metaRight - mts.x, rcy - mts.y * 0.5f),
                             it.isRecommended ? IM_COL32(56, 189, 248, 225) : kColTextMuted, meta.c_str());
                if (it.isCloudOnly) {
                    DrawVectorIcon(ldl, VectorIcon::Cloud, ImVec2(metaRight - mts.x - dp(8.0f), rcy),
                                   dp(5.2f), kColCyan, dpiScale_);
                }
                ImGui::PopFont();

                ImGui::PushFont(fonts_.regular, 18.0f);
                const float nameX = rp0.x + dp(11.0f);
                const float maxNameW = std::max(dp(70.0f), (metaRight - mts.x - cloudW - dp(10.0f)) - nameX);
                const std::string dispName = TruncateUtf8ToWidth(it.name, maxNameW);
                const ImVec2 nts = ImGui::CalcTextSize(dispName.c_str());
                ldl->AddText(ImVec2(nameX, rcy - nts.y * 0.5f),
                             isSel ? kColCyanBright : kColTextPrimary, dispName.c_str());
                ImGui::PopFont();

                if (hov && ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
                    DolbyTooltipFmt(dpiScale_, "%s\n%s · 数据来源：%s%s",
                                    it.name.c_str(), formFactorFullZh(it.formFactor), it.source.c_str(),
                                    it.rigDisplay.empty() ? "" : (" (" + it.rigDisplay + ")").c_str());
                }
                ImGui::PopID();
            }
        }
        ImGui::PopStyleVar();
        ImGui::EndChild();
        ImGui::EndChild();
    }

    // ---- RIGHT GLASS CARD: ENLARGED TYPOGRAPHY & ZERO-SCROLLBAR VERTICAL BUDGET (~303 dp!) ----
    {
        const float rx = padX + leftW + colGap;
        const ImVec2 rc0(winP0.x + rx, winP0.y + cardsY);
        const ImVec2 rc1(rc0.x + rightW, rc0.y + cardsH);
        dl->AddRectFilled(rc0, rc1, kColGlassBg, dp(10.0f));
        dl->AddRect(rc0, rc1, kColHairlineMid, dp(10.0f), 0, 1.0f);

        const float cPad = dp(12.0f);
        ImGui::SetCursorPos(ImVec2(rx + cPad, cardsY + cPad));
        ImGui::BeginChild("##hp_right_card", ImVec2(rightW - cPad * 2.0f, cardsH - cPad * 2.0f), ImGuiChildFlags_None);
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(dp(8.0f), dp(5.0f)));
        const float rw = ImGui::GetContentRegionAvail().x;

        // Inline toast notification (if active)
        if (hpUi_.toastTimerSec > 0.0f && !hpUi_.toastText.empty()) {
            ImGui::PushFont(fonts_.regular, 16.0f);
            const ImVec2 tp0 = ImGui::GetCursorScreenPos();
            const float padT = dp(6.0f);
            const float txtH = ImGui::CalcTextSize(hpUi_.toastText.c_str(), nullptr, false, rw - padT * 2.0f).y;
            const float boxH = txtH + padT * 2.0f;
            ImDrawList* rdl = ImGui::GetWindowDrawList();
            rdl->AddRectFilled(tp0, ImVec2(tp0.x + rw, tp0.y + boxH), (hpUi_.toastCol & 0x00FFFFFFu) | (28u << 24), dp(6.0f));
            rdl->AddRect(tp0, ImVec2(tp0.x + rw, tp0.y + boxH), (hpUi_.toastCol & 0x00FFFFFFu) | (135u << 24), dp(6.0f));
            ImGui::SetCursorPos(ImVec2(ImGui::GetCursorPosX() + padT, ImGui::GetCursorPosY() + padT));
            DrawWrappedTextUtf8(hpUi_.toastText.c_str(), rw - padT * 2.0f, ImGui::ColorConvertU32ToFloat4(hpUi_.toastCol), dp(1.5f));
            ImGui::SetCursorPosY(ImGui::GetCursorPosY() + padT + dp(4.0f));
            ImGui::PopFont();
        }

        // Legacy v1.1 Double-AutoEq Warning Guard (Red Team UX C3!)
        if (p.useCustomPeq && p.eqEnabled && p.hpCalEqEnabled) {
            ImGui::PushFont(fonts_.regular, 15.5f);
            const ImVec2 wp0 = ImGui::GetCursorScreenPos();
            ImDrawList* rdl = ImGui::GetWindowDrawList();
            const float btnW = dp(90.0f);
            const float msgW = std::max(dp(100.0f), rw - btnW - dp(24.0f));
            const char* wTxt = "「自定义均衡」已导入外部 PEQ，可能与耳机优化重复叠加。";
            const float wh = std::max(dp(36.0f), ImGui::CalcTextSize(wTxt, nullptr, false, msgW).y + dp(12.0f));
            rdl->AddRectFilled(wp0, ImVec2(wp0.x + rw, wp0.y + wh), IM_COL32(251, 191, 36, 26), dp(7.0f));
            rdl->AddRect(wp0, ImVec2(wp0.x + rw, wp0.y + wh), IM_COL32(251, 191, 36, 135), dp(7.0f));
            const float curY0 = ImGui::GetCursorPosY();
            ImGui::SetCursorPos(ImVec2(dp(8.0f), curY0 + dp(6.0f)));
            DrawWrappedTextUtf8(wTxt, msgW, ImVec4(0.99f, 0.84f, 0.42f, 1.0f), dp(1.5f));
            ImGui::SetCursorPos(ImVec2(rw - btnW - dp(6.0f), curY0 + (wh - dp(28.0f)) * 0.5f));
            if (DolbyOutlineButton("切回 10 段##hp_fix_dbl", ImVec2(btnW, dp(28.0f)), dpiScale_)) {
                p.useCustomPeq = false;
                pushParamsAndSave(true);
            }
            ImGui::SetCursorPos(ImVec2(0.0f, curY0 + wh + dp(8.0f)));
            ImGui::PopFont();
        }

        // Selected model header (22.0f bold + 16.0f truncated subtitle!)
        ImGui::PushFont(fonts_.bold ? fonts_.bold : fonts_.regular, 22.0f);
        if (hasSelection) {
            const std::string title = TruncateUtf8ToWidth(config_.hpCalSelectedName, rw);
            ImGui::TextUnformatted(title.c_str());
        } else {
            ImGui::TextDisabled("尚未选择耳机");
        }
        ImGui::PopFont();

        ImGui::PushFont(fonts_.regular, 16.0f);
        if (config_.hpCalCustomMode) {
            char cBuf[128];
            std::snprintf(cBuf, sizeof(cBuf), "自定义导入配置 · %d 段滤波已锁定", config_.hpCalCustomRawCount);
            const std::string sub = TruncateUtf8ToWidth(cBuf, rw);
            ImGui::TextColored(ImVec4(0.56f, 0.80f, 0.94f, 0.95f), "%s", sub.c_str());
        } else if (hasSelection) {
            const std::string subRaw = std::string(formFactorFullZh(hpUi_.activeFormFactor)) +
                                       " · 数据来自 " + config_.hpCalSelectedSource;
            const std::string sub = TruncateUtf8ToWidth(subRaw, rw);
            ImGui::TextDisabled("%s", sub.c_str());
        } else {
            const std::string sub = TruncateUtf8ToWidth("从左侧搜索你的耳机，或点击上方导入/粘贴配置", rw);
            ImGui::TextDisabled("%s", sub.c_str());
        }
        ImGui::PopFont();

        ImGui::SetCursorPosY(ImGui::GetCursorPosY() + dp(5.0f));

        if (!hasSelection) ImGui::BeginDisabled();

        // Target Style: 自然均衡 | 丰满低音 (18.0f, 34 dp tall!)
        ImGui::PushFont(fonts_.regular, 18.0f);
        ImGui::TextColored(ImVec4(0.84f, 0.89f, 0.96f, 1.0f), "调音风格");
        ImGui::SameLine(0, dp(8.0f));
        ImGui::PushFont(fonts_.regular, 15.5f);
        ImGui::SetCursorPosY(ImGui::GetCursorPosY() + dp(2.0f));
        ImGui::TextDisabled(config_.hpCalCustomMode ? "（自定义配置已锁定）" : "· 推荐自然均衡");
        ImGui::PopFont();
        ImGui::PopFont();

        const bool disableStyle = !hasSelection || config_.hpCalCustomMode;
        if (disableStyle && hasSelection) ImGui::BeginDisabled();
        ImGui::PushFont(fonts_.regular, 18.0f);
        const char* styleLbls[2] = { "自然均衡", "丰满低音" };
        if (DolbySegmented("##hp_style", styleLbls, 2, &config_.hpCalTargetMode, rw, dp(34.0f), dpiScale_)) {
            applySelectedHeadphoneCalibration(p.hpCalEqEnabled, /*saveToDisk=*/true);
        }
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled | ImGuiHoveredFlags_DelayShort)) {
            if (config_.hpCalCustomMode) {
                DolbyTooltip("导入或粘贴的自定义配置已自带目标曲线，仅内置耳机库支持切换调音风格", dpiScale_);
            } else {
                DolbyTooltip("自然均衡（推荐）：专为空间音效优化，修平耳机偏色且避免与虚拟听音室叠加发闷。\n"
                             "丰满低音：偏向流行音乐的饱满低音听感风格（Harman 偏好曲线）。", dpiScale_);
            }
        }
        ImGui::PopFont();
        if (disableStyle && hasSelection) ImGui::EndDisabled();

        ImGui::SetCursorPosY(ImGui::GetCursorPosY() + dp(5.0f));

        // Optimization Strength Slider (18.0f label, 17.0f mono readout, default 65%)
        ImGui::PushFont(fonts_.regular, 18.0f);
        ImGui::Text("优化强度");
        const int pct = static_cast<int>(std::lround(p.hpCalEqStrength * 100.0f));
        char sBuf[24];
        if (pct == 65) std::snprintf(sBuf, sizeof(sBuf), "65%% (推荐)");
        else std::snprintf(sBuf, sizeof(sBuf), "%d%%", pct);
        ImGui::SameLine();
        ImGui::PushFont(fonts_.mono ? fonts_.mono : fonts_.regular, 17.0f);
        ImGui::SetCursorPosX(rw - ImGui::CalcTextSize(sBuf).x);
        ImGui::TextColored(ImVec4(0.15f, 0.85f, 0.96f, 1.0f), "%s", sBuf);
        ImGui::PopFont();
        ImGui::PopFont();
        if (DolbyHSlider("##hp_strength", rw, &p.hpCalEqStrength, 0.0f, 1.0f, 0.65f, dpiScale_)) {
            pushParamsAndSave(false);
        }
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
            DolbyTooltip("默认 65% 兼顾音色修正与耳机原本韵味，容错率最高（双击滑块恢复 65%）", dpiScale_);
        }

        ImGui::SetCursorPosY(ImGui::GetCursorPosY() + dp(5.0f));

        // 3 Clean Protection Toggles (18.0f labels, short 开/关 -> crisp & roomy even at 1020x670!)
        ImGui::PushFont(fonts_.regular, 18.0f);
        const float togWRow = CalcDolbyToggleWidth("开", "关", dpiScale_);
        const float togH = dp(28.0f);
        auto drawGuardRow = [&](const char* id, const char* label, const char* tip, bool* val, bool disabledRow) -> bool {
            if (disabledRow && hasSelection) ImGui::BeginDisabled();
            const float rowY = ImGui::GetCursorPosY();
            const float lblH = ImGui::GetTextLineHeight();
            ImGui::SetCursorPosY(rowY + (togH - lblH) * 0.5f);
            ImGui::Text("%s", label);
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled | ImGuiHoveredFlags_DelayShort)) {
                DolbyTooltip(tip, dpiScale_);
            }
            ImGui::SameLine();
            ImGui::SetCursorPos(ImVec2(std::max(ImGui::GetCursorPosX() + dp(6.0f), rw - togWRow), rowY));
            const bool chg = DolbyToggle(id, val, "开", "关", dpiScale_);
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled | ImGuiHoveredFlags_DelayShort)) {
                DolbyTooltip(tip, dpiScale_);
            }
            if (disabledRow && hasSelection) ImGui::EndDisabled();
            ImGui::SetCursorPosY(rowY + togH + dp(7.0f));
            return chg;
        };

        if (drawGuardRow("##hp_guard_hf", "保护空间定位感",
                         "默认开启：重点校准人声与乐器核心频段，4.5 kHz 以上平滑淡出，\n"
                         "避免因个体耳型差异改动高频而影响前后与头顶的空间定位感。",
                         &config_.hpCalProtectSpatialHf, config_.hpCalCustomMode)) {
            applySelectedHeadphoneCalibration(p.hpCalEqEnabled, /*saveToDisk=*/true);
        }

        const bool subBassApplicable = !config_.hpCalCustomMode &&
                                       (config_.hpCalTargetMode == 0) &&
                                       (hpUi_.activeFormFactor == HeadphoneFormFactor::OverEar ||
                                        hpUi_.activeFormFactor == HeadphoneFormFactor::OnEar) &&
                                       hpUi_.activeHasSameRigHd650;
        if (drawGuardRow("##hp_guard_sub", "保留原耳机低频下潜",
                         "默认开启：只压制多余的轰头低频，绝不削弱平板或优质耳机原本干净的超低频下潜\n"
                         "（仅头戴式耳机在「自然均衡」模式下生效）。",
                         &config_.hpCalKeepSubBass, !subBassApplicable)) {
            applySelectedHeadphoneCalibration(p.hpCalEqEnabled, /*saveToDisk=*/true);
        }

        if (drawGuardRow("##hp_only_spatial", "仅开启空间音效时生效",
                         "默认关闭：开/关空间音效时保持同一耳机校准，方便公平对比。\n"
                         "开启后，切回原声立体声时会同步暂停耳机优化，还原耳机出厂原声。",
                         &p.hpCalOnlyWhenSpatialOn, false)) {
            pushParamsAndSave(true);
        }
        ImGui::PopFont();

        if (!hasSelection) ImGui::EndDisabled();

        ImGui::SetCursorPosY(ImGui::GetCursorPosY() + dp(2.0f));
        ImGui::PushFont(fonts_.regular, 15.0f);
        DrawWrappedTextUtf8("数据基于开源 AutoEq (MIT) · 仅点击联网按钮时访问网络",
                            rw, ImVec4(0.55f, 0.62f, 0.74f, 0.85f), dp(2.0f));
        ImGui::PopFont();

        ImGui::PopStyleVar();
        ImGui::EndChild();
    }
}

}  // namespace spatial
