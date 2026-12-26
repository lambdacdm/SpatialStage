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

float clampBandQForType(int type, float q) noexcept {
    if (!std::isfinite(q)) return (type == 0) ? 1.00f : 0.71f;
    if (type == 0) return std::clamp(q, 0.30f, 12.00f);
    // Shelf Q strictly capped to [0.40, 2.00] to prevent +20 dB resonant shelf spikes!
    return std::clamp(q, 0.40f, 2.00f);
}

// Picks a clean gap frequency at least 0.25 octaves away from all existing bands (never stacks nodes on 1 kHz!).
float pickSmartNewBandFreq(const PeqBandSpec* bands, int count) noexcept {
    static constexpr float kCandidates[] = {
        1000.0f, 120.0f, 4000.0f, 350.0f, 8000.0f, 60.0f,
        2000.0f, 12000.0f, 250.0f, 6000.0f, 80.0f, 1500.0f, 500.0f, 3000.0f, 40.0f, 16000.0f
    };
    for (float cand : kCandidates) {
        const double lc = std::log2(static_cast<double>(cand));
        bool tooClose = false;
        for (int i = 0; i < count; ++i) {
            if (!bands[i].enabled) continue;
            const double lb = std::log2(std::max(static_cast<double>(bands[i].freqHz), 20.0));
            if (std::abs(lc - lb) < 0.25) {
                tooClose = true;
                break;
            }
        }
        if (!tooClose) return cand;
    }
    // Fallback: geometric midpoint of largest log-frequency gap across [30 Hz, 16 kHz]
    std::vector<double> sorted;
    sorted.reserve(static_cast<size_t>(count) + 2u);
    sorted.push_back(std::log2(30.0));
    sorted.push_back(std::log2(16000.0));
    for (int i = 0; i < count; ++i) {
        if (bands[i].enabled) {
            sorted.push_back(std::log2(std::clamp(static_cast<double>(bands[i].freqHz), 20.0, 20000.0)));
        }
    }
    std::sort(sorted.begin(), sorted.end());
    double bestGap = -1.0;
    double bestMid = std::log2(1000.0);
    for (size_t i = 0; i + 1 < sorted.size(); ++i) {
        const double g = sorted[i + 1] - sorted[i];
        if (g > bestGap) {
            bestGap = g;
            bestMid = 0.5 * (sorted[i] + sorted[i + 1]);
        }
    }
    return static_cast<float>(std::round(std::pow(2.0, bestMid)));
}

bool isStarterFlatTenBand(const SpatialParams& p) noexcept {
    if (p.hpCalPeqCount != kNumGraphicEqBands) return false;
    for (int i = 0; i < kNumGraphicEqBands; ++i) {
        const auto& b = p.hpCalPeq[i];
        if (!b.enabled || b.type != 0 ||
            std::abs(b.freqHz - kGraphicEqFreqs[i]) > 0.5f ||
            std::abs(b.gainDb) > 0.05f ||
            std::abs(b.q - 1.41f) > 0.03f) {
            return false;
        }
    }
    return true;
}

}  // namespace

void SpatialStageApp::initAutoEqUi() {
    autoEqStore_.setSmokeTestMode(smokeTestMode_);
    config_.params.hpCalEqStrength = 1.0f; // WYSIWYG nodes on Pro-Q canvas!
    FormatPreampText(config_.params.hpCalUserPreampDb, hpPreampBuf_, sizeof(hpPreampBuf_));

    const bool hpBound = !config_.hpCalSelectedKey.empty() || config_.hpCalCustomMode;
    config_.params.hpCalBypassInHomeTheater = hpBound;

    // Lazy loading: keep startup strictly <5 ms! Only load embedded catalog immediately if a saved model needs resolution.
    if (!config_.hpCalSelectedKey.empty() && !config_.hpCalCustomMode) {
        if (autoEqStore_.ensureLoaded()) {
            AutoEqCatalogItem item{};
            if (autoEqStore_.findByKey(config_.hpCalSelectedKey, item)) {
                hpUi_.activeFormFactor = item.formFactor;
                hpUi_.activeHasSameRigHd650 = (item.hd650EntryIdx >= 0);
                if (config_.hpCalBaseCount == 0 && item.hasRawProfile && !config_.hpCalManualModified) {
                    applySelectedHeadphoneCalibration(config_.params.hpCalEqEnabled, false);
                }
            }
        }
    } else if (config_.hpCalCustomMode && config_.hpCalCustomRawCount > 0) {
        if (config_.hpCalBaseCount == 0) {
            config_.hpCalBaseCount = std::clamp(config_.hpCalCustomRawCount, 0, kMaxCustomPeqBands);
            for (int i = 0; i < config_.hpCalBaseCount; ++i) {
                config_.hpCalBaseBands[static_cast<size_t>(i)] = config_.hpCalCustomRawPeq[static_cast<size_t>(i)];
            }
        }
        if (config_.params.hpCalPeqCount == 0 && !config_.hpCalManualModified) {
            rebuildActiveEqFromBaseBands(config_.params.hpCalEqEnabled, false, false);
        }
    } else if (!hpBound && config_.params.hpCalPeqCount == 0) {
        // Fresh unbound install -> seed friendly 10-band flat starter nodes (bit-exact 0 dB bypass!)
        seedStarterTenBandEq(/*resetPreamp=*/false, /*saveToDisk=*/false);
    }

    if (config_.params.hpCalPeqCount > 0) {
        proQ_.selectedBand = std::clamp(proQ_.selectedBand, 0, config_.params.hpCalPeqCount - 1);
    } else {
        proQ_.selectedBand = -1;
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

void SpatialStageApp::commitPendingInspectorEdit() {
    if (proQ_.activeField >= 0 && proQ_.activeBand >= 0 &&
        proQ_.activeBand < config_.params.hpCalPeqCount &&
        proQ_.activeBand < kMaxCustomPeqBands) {
        auto& b = config_.params.hpCalPeq[proQ_.activeBand];
        const auto& rb = proQ_.rowBufs[proQ_.activeBand];
        bool changed = false;
        if (proQ_.activeField == 0) {
            float v = b.freqHz;
            if (ParseInlineFloatText(rb.freq, 20.0f, 20000.0f, 0, true, v) &&
                std::abs(v - b.freqHz) > 0.1f) {
                b.freqHz = v;
                changed = true;
            }
        } else if (proQ_.activeField == 1) {
            float v = b.gainDb;
            if (ParseInlineFloatText(rb.gain, -12.0f, 12.0f, 1, false, v) &&
                std::abs(v - b.gainDb) > 0.01f) {
                b.gainDb = v;
                changed = true;
            }
        } else if (proQ_.activeField == 2) {
            const float qMin = (b.type == 0) ? 0.30f : 0.40f;
            const float qMax = (b.type == 0) ? 12.00f : 2.00f;
            float v = b.q;
            if (ParseInlineFloatText(rb.q, qMin, qMax, 2, false, v) &&
                std::abs(v - b.q) > 0.002f) {
                b.q = v;
                changed = true;
            }
        }
        if (changed) {
            if (!config_.hpCalSelectedKey.empty() || config_.hpCalCustomMode) {
                config_.hpCalManualModified = true;
            }
            if (!config_.params.hpCalEqEnabled && std::abs(b.gainDb) > 0.05f) {
                config_.params.hpCalEqEnabled = true;
            }
            pushParamsAndSave(true);
        }
    }
    proQ_.activeField = -1;
    proQ_.activeBand = -1;
    ++proQ_.inspectorEpoch;
}

void SpatialStageApp::rebuildActiveEqFromBaseBands(bool autoEnable, bool saveToDisk, bool bumpEpoch) {
    commitPendingInspectorEdit();
    const float str = std::clamp(config_.hpCalOptStrength, 0.0f, 1.0f);
    const int n = std::clamp(config_.hpCalBaseCount, 0, kMaxCustomPeqBands);
    config_.params.hpCalPeqCount = n;
    config_.params.hpCalEqStrength = 1.0f; // WYSIWYG nodes on Pro-Q canvas!
    config_.params.hpCalPeqPreampDb = 0.0f;
    config_.params.hpCalBypassInHomeTheater = (!config_.hpCalSelectedKey.empty() || config_.hpCalCustomMode);
    for (int i = 0; i < kMaxCustomPeqBands; ++i) {
        if (i < n) {
            PeqBandSpec b = config_.hpCalBaseBands[static_cast<size_t>(i)];
            b.gainDb = std::clamp(b.gainDb * str, -18.0f, 18.0f);
            b.q = clampBandQForType(b.type, b.q);
            config_.params.hpCalPeq[i] = b;
        } else {
            config_.params.hpCalPeq[i] = PeqBandSpec{};
        }
    }
    config_.hpCalManualModified = false;
    if (autoEnable) {
        config_.params.hpCalEqEnabled = true;
    }
    proQ_.selectedBand = (n > 0) ? std::clamp(proQ_.selectedBand, 0, n - 1) : -1;
    ++proQ_.inspectorEpoch;
    if (bumpEpoch) {
        ++config_.params.hpCalProfileEpoch;
    }
    pushParamsAndSave(saveToDisk);
}

void SpatialStageApp::seedStarterTenBandEq(bool resetPreamp, bool saveToDisk) {
    commitPendingInspectorEdit();
    commitPendingPreampEdit();
    config_.hpCalSelectedKey.clear();
    config_.hpCalSelectedName.clear();
    config_.hpCalSelectedSource.clear();
    config_.hpCalCustomMode = false;
    config_.hpCalCustomLabel.clear();
    config_.hpCalCustomRawCount = 0;
    config_.hpCalCustomRawPreampDb = 0.0f;
    config_.hpCalBaseCount = 0;
    config_.hpCalManualModified = false;

    config_.params.hpCalEqStrength = 1.0f;
    config_.params.hpCalBypassInHomeTheater = false; // Manual EQ works on BOTH headphones & Home Theater!
    config_.params.hpCalPeqPreampDb = 0.0f;
    config_.params.hpCalPeqCount = kNumGraphicEqBands;
    for (int i = 0; i < kMaxCustomPeqBands; ++i) {
        if (i < kNumGraphicEqBands) {
            config_.params.hpCalPeq[i] = { true, 0, kGraphicEqFreqs[i], 0.0f, 1.41f };
        } else {
            config_.params.hpCalPeq[i] = PeqBandSpec{};
        }
    }
    if (resetPreamp) {
        config_.params.hpCalUserPreampDb = 0.0f;
        FormatPreampText(0.0f, hpPreampBuf_, sizeof(hpPreampBuf_));
        ++preampEpoch_;
    }
    proQ_.selectedBand = 0;
    ++proQ_.inspectorEpoch;
    ++config_.params.hpCalProfileEpoch;
    pushParamsAndSave(saveToDisk);
}

void SpatialStageApp::selectHeadphoneCatalogItem(const AutoEqCatalogItem& item, bool autoEnable) {
    commitPendingInspectorEdit();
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
    commitPendingInspectorEdit();
    if (config_.hpCalCustomMode) {
        // Custom imported/pasted PEQ is scaled by hpCalOptStrength from immutable hpCalBaseBands
        config_.hpCalBaseCount = std::clamp(config_.hpCalCustomRawCount, 0, kMaxCustomPeqBands);
        for (int i = 0; i < kMaxCustomPeqBands; ++i) {
            config_.hpCalBaseBands[static_cast<size_t>(i)] =
                (i < config_.hpCalBaseCount) ? config_.hpCalCustomRawPeq[static_cast<size_t>(i)] : PeqBandSpec{};
        }
        rebuildActiveEqFromBaseBands(autoEnable && config_.hpCalBaseCount > 0, saveToDisk, /*bumpEpoch=*/true);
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
    if (config_.hpCalTargetMode == 1) opts.targetMode = AutoEqTargetMode::Harman;
    else if (config_.hpCalTargetMode == 2) opts.targetMode = AutoEqTargetMode::FlatDiffuseField;
    else opts.targetMode = AutoEqTargetMode::Hd650Reference;
    opts.protectSpatialHf = config_.hpCalProtectSpatialHf;
    opts.keepSubBass = config_.hpCalKeepSubBass;
    opts.targetSampleRate = static_cast<double>(std::max(engine_.sampleRate(), 44100));

    const AutoEqFitResult fit = AutoEqCalibrator::calibrate(item.raw, hd650Ptr, opts);
    config_.hpCalBaseCount = std::clamp(fit.bandCount, 0, kMaxCustomPeqBands);
    for (int i = 0; i < kMaxCustomPeqBands; ++i) {
        config_.hpCalBaseBands[static_cast<size_t>(i)] =
            (i < config_.hpCalBaseCount) ? fit.bands[static_cast<size_t>(i)] : PeqBandSpec{};
    }
    rebuildActiveEqFromBaseBands(autoEnable, saveToDisk, /*bumpEpoch=*/true);
}

bool SpatialStageApp::applyCustomHpCalText(std::string_view text, const std::string& label, bool asHeadphonePreset) {
    commitPendingInspectorEdit();
    const AutoEqParseResult parsed = AutoEqCalibrator::parseUserText(text);
    if (!parsed.ok) {
        setHpCalToast(parsed.errorMsg.empty() ? "无法识别该 EQ 配置文本" : parsed.errorMsg, kColAmber);
        return false;
    }

    std::array<PeqBandSpec, kMaxCustomPeqBands> imported{};
    int importedCount = 0;
    if (parsed.isCurveOnly) {
        AutoEqCalibrateOptions opts{};
        opts.protectSpatialHf = asHeadphonePreset ? config_.hpCalProtectSpatialHf : false;
        opts.targetSampleRate = static_cast<double>(std::max(engine_.sampleRate(), 44100));
        const AutoEqFitResult fit = AutoEqCalibrator::calibrateDirectCurve(parsed.curveDb, opts);
        importedCount = std::clamp(fit.bandCount, 0, kMaxCustomPeqBands);
        for (int i = 0; i < importedCount; ++i) imported[static_cast<size_t>(i)] = fit.bands[static_cast<size_t>(i)];
    } else {
        importedCount = std::clamp(parsed.raw.bandCount, 0, kMaxCustomPeqBands);
        for (int i = 0; i < importedCount; ++i) imported[static_cast<size_t>(i)] = parsed.raw.bands[static_cast<size_t>(i)];
    }

    if (importedCount <= 0) {
        setHpCalToast("该配置中没有需要调整的频段（全频为 0 dB）", kColAmber);
        return false;
    }

    const std::string cleanLabel = AutoEqStore::sanitizeDisplayUtf8(label, 80);
    if (asHeadphonePreset) {
        config_.hpCalCustomMode = true;
        config_.hpCalCustomLabel = cleanLabel.empty() ? "自定义配置" : cleanLabel;
        config_.hpCalSelectedKey.clear();
        config_.hpCalSelectedName = config_.hpCalCustomLabel;
        config_.hpCalSelectedSource = "自定义导入";
        config_.hpCalCustomRawCount = importedCount;
        config_.hpCalCustomRawPreampDb = parsed.raw.preampDb;
        config_.hpCalCustomRawPeq = imported;
        config_.hpCalOptStrength = 1.0f; // Imported .txt applied faithfully at 100% WYSIWYG!
        applySelectedHeadphoneCalibration(/*autoEnable=*/true, /*saveToDisk=*/true);
    } else {
        // Imported directly on 自定义均衡 Pro-Q canvas -> unbound WYSIWYG manual PEQ (works on speakers & headphones!)
        config_.hpCalSelectedKey.clear();
        config_.hpCalSelectedName.clear();
        config_.hpCalSelectedSource.clear();
        config_.hpCalCustomMode = false;
        config_.hpCalCustomLabel.clear();
        config_.hpCalBaseCount = 0;
        config_.hpCalManualModified = false;
        config_.params.hpCalEqStrength = 1.0f;
        config_.params.hpCalBypassInHomeTheater = false;
        config_.params.hpCalPeqCount = importedCount;
        for (int i = 0; i < kMaxCustomPeqBands; ++i) {
            PeqBandSpec b = (i < importedCount) ? imported[static_cast<size_t>(i)] : PeqBandSpec{};
            if (i < importedCount) b.q = clampBandQForType(b.type, b.q);
            config_.params.hpCalPeq[i] = b;
        }
        config_.params.hpCalEqEnabled = true;
        proQ_.selectedBand = 0;
        ++proQ_.inspectorEpoch;
        ++config_.params.hpCalProfileEpoch;
        pushParamsAndSave(true);
    }

    if (!parsed.warningMsg.empty()) {
        setHpCalToast(parsed.warningMsg, kColAmber);
    } else {
        setHpCalToast("已启用配置：" + (cleanLabel.empty() ? std::string("自定义配置") : cleanLabel) +
                      "（" + std::to_string(importedCount) + " 段滤波）", kColGreen);
    }
    return true;
}

bool SpatialStageApp::openHpCalFileDialog(bool asHeadphonePreset) {
    std::wstring fileBuf(4096, L'\0');
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = hwnd_;
    ofn.lpstrFilter = L"EQ 配置文件 (*.txt)\0*.txt\0所有文件 (*.*)\0*.*\0";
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
    return applyCustomHpCalText(content, label, asHeadphonePreset);
}

// =============================================================================
// SOUNDSTAGE CENTERED QUICK HEADPHONE SELECTOR + CLEAN IME-SAFE DROPDOWN POPUP
// =============================================================================
float SpatialStageApp::calcSoundstageHeadphoneClusterWidth(float maxPillW, bool& outVisible,
                                                           std::string& outLabel, int& outState,
                                                           bool& outHasDetail) const {
    const auto& p = config_.params;
    const bool hpBound = !config_.hpCalSelectedKey.empty() || config_.hpCalCustomMode;
    const bool isHt = (p.outputTarget != OutputTarget::Headphones);
    const bool pausedBySpatial = hpBound && p.hpCalEqEnabled && p.hpCalOnlyWhenSpatialOn && !p.spatialEnabled;
    outHasDetail = hpBound;

    // In Home Theater mode, hide unless a headphone preset is bound & enabled (so speaker users see bypass badge).
    outVisible = !(isHt && !(hpBound && p.hpCalEqEnabled));
    if (!outVisible) {
        outLabel.clear();
        outState = 0;
        return 0.0f;
    }

    if (!hpBound || !p.hpCalEqEnabled) {
        outLabel = "选择耳机";
        outState = 0;
    } else if (isHt) {
        outLabel = config_.hpCalSelectedName + " · 音箱旁路";
        outState = 2;
    } else if (pausedBySpatial) {
        outLabel = config_.hpCalSelectedName + " · 已暂停";
        outState = 2;
    } else {
        outLabel = config_.hpCalSelectedName;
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
    const bool hpBound = hasSelection;
    const bool isHt = (p.outputTarget != OutputTarget::Headphones);
    const bool pausedBySpatial = hpBound && p.hpCalEqEnabled && p.hpCalOnlyWhenSpatialOn && !p.spatialEnabled;
    const float btnH = dp(34.0f);
    const float detailW = hpBound ? dp(34.0f) : 0.0f;
    const float detailGap = hpBound ? dp(6.0f) : 0.0f;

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
                            config_.hpCalSelectedName.c_str(), config_.hpCalOptStrength * 100.0f);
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

    if (hpBound) {
        ImGui::SetCursorPos(ImVec2(clusterStartX + actualPillW + detailGap, topY));
        if (DolbyIconButton("##stage_hp_detail", VectorIcon::Sliders, ImVec2(detailW, btnH), dpiScale_, pillState == 1)) {
            autoEqStore_.ensureLoaded();
            eqSubTab_ = 1;
            activePage_ = AppPage::Equalizer;
        }
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
            DolbyTooltip("前往「均衡器 → 耳机优化」查看频响曲线、目标曲线与精调", dpiScale_);
        }
    }

    // ---- IME-SAFE CENTER-ALIGNED DROPDOWN POPUP (0.0 px DPI-INVARIANT FOOTER MATH!) ----
    const ImVec2 vpSz = ImGui::GetMainViewport()->Size;
    const float popW = dp(380.0f);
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

        // 1. Auto-focused IME-safe search input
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

        // 2. Clean Bold Row 0: Turn Off Headphone Optimization (NO orange box; crisp current-palette bold text!)
        {
            const float rowH = dp(36.0f);
            const ImVec2 rp0 = ImGui::GetCursorScreenPos();
            const bool offSel = !config_.params.hpCalEqEnabled || !hpBound;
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
                pdl->AddRectFilled(rp0, rp1, IM_COL32(38, 216, 246, hov ? 42 : 30), dp(6.0f));
                DrawVectorIcon(pdl, VectorIcon::Check, ImVec2(rp0.x + dp(11.0f), rcy), dp(5.8f), kColCyanBright, dpiScale_);
            } else {
                if (hov) {
                    pdl->AddRectFilled(rp0, rp1, IM_COL32(255, 255, 255, 18), dp(6.0f));
                }
                DrawVectorIcon(pdl, VectorIcon::CloseX, ImVec2(rp0.x + dp(11.0f), rcy), dp(5.5f),
                               hov ? kColTextPrimary : kColTextSecondary, dpiScale_);
            }

            ImGui::PushFont(fonts_.bold ? fonts_.bold : fonts_.regular, 18.0f);
            const char* offTxt = offSel ? "当前已关闭（耳机原声）" : "关闭耳机优化 · 还原耳机原声";
            const ImVec2 ots = ImGui::CalcTextSize(offTxt);
            pdl->AddText(ImVec2(rp0.x + dp(26.0f), rcy - ots.y * 0.5f),
                         offSel ? kColCyanBright : kColTextPrimary, offTxt);
            ImGui::PopFont();

            const float divY = rp1.y + (itemSpY + dp(4.0f)) * 0.5f;
            pdl->AddLine(ImVec2(rp0.x + dp(2.0f), divY), ImVec2(rp1.x - dp(2.0f), divY), kColHairlineMid, 1.0f);
            ImGui::SetCursorPosY(ImGui::GetCursorPosY() + dp(4.0f));
        }

        if (hpBound && (isHt || pausedBySpatial)) {
            ImGui::PushFont(fonts_.regular, 14.5f);
            ImGui::TextColored(ImVec4(0.98f, 0.78f, 0.30f, 0.95f), "%s",
                               isHt ? "当前为家庭影院模式，切换回耳机后自动生效"
                                    : "原声模式下已暂停，开启空间音效后自动生效");
            ImGui::PopFont();
        }

        // 3. Scrollable deduplicated top-40 headphone list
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

        // 4. Bottom Action Strip: [ 联网找新款 ] | [ 详细调节 ]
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
// EQUALIZER SUB-TAB 0: 自定义均衡 (PRO-Q INTERACTIVE PARAMETRIC CANVAS + NODE INSPECTOR)
// =============================================================================
void SpatialStageApp::renderEqualizerProQSubPage(float width, float height,
                                                 float padX, float contentW,
                                                 float topY, bool narrowTopBar) {
    (void)width;
    auto& p = config_.params;
    const bool hpBound = !config_.hpCalSelectedKey.empty() || config_.hpCalCustomMode;
    const bool isHtBypassed = (p.outputTarget != OutputTarget::Headphones) && p.hpCalBypassInHomeTheater;
    const bool pausedBySpatial = p.hpCalEqEnabled && p.hpCalBypassInHomeTheater && p.hpCalOnlyWhenSpatialOn && !p.spatialEnabled;
    const bool activelyRunning = p.hpCalEqEnabled &&
                                 (p.hpCalPeqCount > 0 || std::abs(p.hpCalUserPreampDb) > 0.01f) &&
                                 !isHtBypassed && !pausedBySpatial;

    // 1. Right-Aligned Top-Bar Actions: [导入 .txt] [清空] ([还原] when headphone bound!)
    ImGui::PushFont(fonts_.regular, 17.5f);
    const float bImpW = ImGui::CalcTextSize("导入 .txt").x + dp(narrowTopBar ? 16.0f : 22.0f);
    const float bClrW = std::max(dp(narrowTopBar ? 56.0f : 68.0f),
                                 ImGui::CalcTextSize("清空").x + dp(narrowTopBar ? 20.0f : 26.0f));
    const float bRstW = hpBound
        ? std::max(dp(narrowTopBar ? 56.0f : 68.0f), ImGui::CalcTextSize("还原").x + dp(narrowTopBar ? 20.0f : 26.0f))
        : 0.0f;
    const float bGap  = dp(7.0f);
    const float bH    = dp(34.0f);
    const float rightBtnsW = bImpW + bGap + bClrW + (hpBound ? (bGap + bRstW) : 0.0f);
    const float bx0 = padX + contentW - rightBtnsW;

    ImGui::SetCursorPos(ImVec2(bx0, topY + dp(1.0f)));
    if (DolbyOutlineButton("导入 .txt##proq_imp", ImVec2(bImpW, bH), dpiScale_)) {
        openHpCalFileDialog(/*asHeadphonePreset=*/false);
    }
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
        DolbyTooltip("导入 Equalizer APO / AutoEq / Squiglink .txt 参量配置到当前画布", dpiScale_);
    }

    const bool clearDisabled = !hpBound && isStarterFlatTenBand(p) && std::abs(p.hpCalUserPreampDb) <= 0.05f;
    ImGui::SetCursorPos(ImVec2(bx0 + bImpW + bGap, topY + dp(1.0f)));
    if (clearDisabled) ImGui::BeginDisabled();
    if (DolbyOutlineButton("清空##proq_clear", ImVec2(bClrW, bH), dpiScale_, false)) {
        seedStarterTenBandEq(/*resetPreamp=*/true, /*saveToDisk=*/true);
        setHpCalToast("已清空为 10 段 0 dB 平直画布", kColCyan);
    }
    if (clearDisabled) ImGui::EndDisabled();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled | ImGuiHoveredFlags_DelayShort)) {
        DolbyTooltip(hpBound ? "解除当前耳机预设并清空为 10 段 0 dB 平直画布（Preamp 同步归零）"
                             : "将所有频段与 Preamp 归零为 10 段 0 dB 平直画布",
                     dpiScale_);
    }

    if (hpBound) {
        const bool canRevert = config_.hpCalManualModified || std::abs(p.hpCalUserPreampDb) > 0.05f;
        ImGui::SetCursorPos(ImVec2(bx0 + bImpW + bGap + bClrW + bGap, topY + dp(1.0f)));
        if (!canRevert) ImGui::BeginDisabled();
        if (DolbyOutlineButton("还原##proq_revert", ImVec2(bRstW, bH), dpiScale_, canRevert)) {
            commitPendingInspectorEdit();
            commitPendingPreampEdit();
            p.hpCalUserPreampDb = 0.0f;
            FormatPreampText(0.0f, hpPreampBuf_, sizeof(hpPreampBuf_));
            ++preampEpoch_;
            rebuildActiveEqFromBaseBands(p.hpCalEqEnabled, /*saveToDisk=*/true, /*bumpEpoch=*/true);
            setHpCalToast("已还原为 " + config_.hpCalSelectedName + " 原始校准曲线", kColCyan);
        }
        if (!canRevert) ImGui::EndDisabled();
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled | ImGuiHoveredFlags_DelayShort)) {
            DolbyTooltip(canRevert ? "撤销画布上的手动微调，恢复回当前耳机的初始校准曲线"
                                   : "当前已是该耳机的初始校准曲线",
                         dpiScale_);
        }
    }
    ImGui::PopFont();

    // Clamp selected band cleanly
    if (p.hpCalPeqCount <= 0) {
        proQ_.selectedBand = -1;
    } else if (proQ_.selectedBand < 0 || proQ_.selectedBand >= p.hpCalPeqCount) {
        proQ_.selectedBand = 0;
    }

    // 2. Large Interactive FabFilter Pro-Q Style Parametric Canvas (pinned on top; multi-row band list scrolls below!)
    const float bottomPad = dp(10.0f);
    const float canvasGap = dp(10.0f);
    const float canvasY = topY + dp(44.0f);
    const float availH = std::max(dp(340.0f), height - canvasY - bottomPad);
    const float canvasH = std::clamp(std::floor(availH * 0.54f), dp(205.0f), dp(360.0f));
    const float tableH  = std::max(dp(135.0f), availH - canvasH - canvasGap);

    ImGui::SetCursorPos(ImVec2(padX, canvasY));
    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    const ImVec2 p1(p0.x + contentW, p0.y + canvasH);
    ImGui::InvisibleButton("##proq_canvas", ImVec2(contentW, canvasH));
    const bool canvasHov = ImGui::IsItemHovered();
    ImDrawList* dl = ImGui::GetWindowDrawList();

    // Exact inner plot gutters (guarantees 20 Hz / 20 kHz / ±12 dB halos never clip labels!)
    const float plotL = p0.x + dp(48.0f);
    const float plotR = p1.x - dp(16.0f);
    const float plotT = p0.y + dp(34.0f);
    const float plotB = p1.y - dp(28.0f);
    const float plotW = std::max(dp(120.0f), plotR - plotL);
    const float plotH = std::max(dp(80.0f), plotB - plotT);
    const float midY  = plotT + plotH * 0.5f;

    constexpr double kLogMin = 1.3010299956639813; // log10(20)
    constexpr double kLogMax = 4.3010299956639813; // log10(20000)
    auto freqToX = [&](float fHz) -> float {
        const double lf = std::log10(std::clamp(static_cast<double>(fHz), 20.0, 20000.0));
        const float t = static_cast<float>((lf - kLogMin) / (kLogMax - kLogMin));
        return plotL + t * plotW;
    };
    auto xToFreq = [&](float x) -> float {
        const float t = std::clamp((x - plotL) / plotW, 0.0f, 1.0f);
        const double f = std::pow(10.0, kLogMin + static_cast<double>(t) * (kLogMax - kLogMin));
        return static_cast<float>(std::clamp(f, 20.0, 20000.0));
    };
    auto gainToY = [&](float db) -> float {
        const float c = std::clamp(db, -12.0f, 12.0f);
        return midY - (c / 12.0f) * (plotH * 0.5f);
    };
    auto yToGain = [&](float y) -> float {
        const float db = ((midY - y) / (plotH * 0.5f)) * 12.0f;
        return std::clamp(std::round(db * 10.0f) * 0.1f, -12.0f, 12.0f);
    };

    // Canvas glass background & subtle protection zones (when unedited headphone preset uses them)
    dl->AddRectFilled(p0, p1, IM_COL32(11, 15, 25, 205), dp(10.0f));
    dl->AddRect(p0, p1, kColHairlineMid, dp(10.0f), 0, 1.0f);

    const bool subBassZone = hpBound && !config_.hpCalCustomMode && !config_.hpCalManualModified &&
                             config_.hpCalKeepSubBass && (config_.hpCalTargetMode == 0) &&
                             (hpUi_.activeFormFactor == HeadphoneFormFactor::OverEar ||
                              hpUi_.activeFormFactor == HeadphoneFormFactor::OnEar) &&
                             hpUi_.activeHasSameRigHd650;
    if (hpBound && !config_.hpCalCustomMode && !config_.hpCalManualModified && config_.hpCalProtectSpatialHf) {
        const float x45 = freqToX(4500.0f);
        dl->AddRectFilled(ImVec2(x45, plotT), ImVec2(plotR, plotB), IM_COL32(56, 189, 248, 12));
        dl->AddLine(ImVec2(x45, plotT), ImVec2(x45, plotB), IM_COL32(56, 189, 248, 55), 1.0f);
    }
    if (subBassZone) {
        const float x90 = freqToX(90.0f);
        dl->AddRectFilled(ImVec2(plotL, plotT), ImVec2(x90, plotB), IM_COL32(52, 211, 153, 12));
        dl->AddLine(ImVec2(x90, plotT), ImVec2(x90, plotB), IM_COL32(52, 211, 153, 50), 1.0f);
    }

    // Horizontal dB gridlines (+12 / +6 / 0 / -6 / -12) & Y-axis labels
    ImGui::PushFont(fonts_.mono ? fonts_.mono : fonts_.regular, 13.5f);
    const std::pair<float, const char*> yTicks[5] = {
        { +12.0f, "+12" }, { +6.0f, "+6" }, { 0.0f, "0 dB" }, { -6.0f, "-6" }, { -12.0f, "-12" }
    };
    for (const auto& yt : yTicks) {
        const float y = gainToY(yt.first);
        const ImU32 lineCol = (yt.first == 0.0f) ? IM_COL32(255, 255, 255, 44) : IM_COL32(255, 255, 255, 16);
        dl->AddLine(ImVec2(plotL, y), ImVec2(plotR, y), lineCol, 1.0f);
        const ImVec2 ts = ImGui::CalcTextSize(yt.second);
        dl->AddText(ImVec2(plotL - ts.x - dp(7.0f), y - ts.y * 0.5f),
                    (yt.first == 0.0f) ? kColTextSecondary : kColTextMuted, yt.second);
    }

    // Vertical octave gridlines (32..16k Hz) & X-axis labels
    const std::pair<float, const char*> xTicks[10] = {
        { 32.0f, "32" }, { 64.0f, "64" }, { 125.0f, "125" }, { 250.0f, "250" }, { 500.0f, "500" },
        { 1000.0f, "1k" }, { 2000.0f, "2k" }, { 4000.0f, "4k" }, { 8000.0f, "8k" }, { 16000.0f, "16k" }
    };
    for (const auto& xt : xTicks) {
        const float x = freqToX(xt.first);
        dl->AddLine(ImVec2(x, plotT), ImVec2(x, plotB), IM_COL32(255, 255, 255, 15), 1.0f);
        const ImVec2 ts = ImGui::CalcTextSize(xt.second);
        dl->AddText(ImVec2(x - ts.x * 0.5f, plotB + dp(6.0f)), kColTextMuted, xt.second);
    }
    ImGui::PopFont();

    // ---- HIT-TESTING & PRO-Q MOUSE/KEYBOARD GESTURES ----
    const ImGuiIO& io = ImGui::GetIO();
    const ImVec2 mp = io.MousePos;
    const bool anyPopupOpen = ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId);
    const float hitR = dp(14.0f);
    int hoveredBand = -1;
    if (canvasHov && !anyPopupOpen && proQ_.draggingBand < 0) {
        float bestDist = hitR;
        for (int i = 0; i < p.hpCalPeqCount; ++i) {
            const auto& b = p.hpCalPeq[i];
            const ImVec2 nc(freqToX(b.freqHz), gainToY(b.gainDb));
            const float d = std::hypot(mp.x - nc.x, mp.y - nc.y);
            if (d <= bestDist + dp(1.5f)) {
                const bool prefer = (hoveredBand < 0) ||
                                    (d + dp(1.5f) < bestDist) ||
                                    (std::abs(d - bestDist) <= dp(1.5f) && (i == proQ_.selectedBand || i > hoveredBand));
                if (prefer) {
                    bestDist = d;
                    hoveredBand = i;
                }
            }
        }
    }

    auto markManualEdit = [&](bool autoEnableIfNonZero, int bandIdx) {
        if (hpBound) config_.hpCalManualModified = true;
        if (autoEnableIfNonZero && !p.hpCalEqEnabled &&
            bandIdx >= 0 && bandIdx < p.hpCalPeqCount && std::abs(p.hpCalPeq[bandIdx].gainDb) > 0.05f) {
            p.hpCalEqEnabled = true;
        }
    };

    if (canvasHov && !anyPopupOpen) {
        // Double-click: on node -> zero gain; on blank canvas -> insert new PK node!
        if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
            proQ_.dragCandidateBand = -1;
            proQ_.draggingBand = -1;
            if (hoveredBand >= 0) {
                commitPendingInspectorEdit();
                proQ_.selectedBand = hoveredBand;
                p.hpCalPeq[hoveredBand].gainDb = 0.0f;
                markManualEdit(false, hoveredBand);
                ++proQ_.inspectorEpoch;
                pushParamsAndSave(true);
            } else if (mp.x >= plotL && mp.x <= plotR && mp.y >= plotT && mp.y <= plotB) {
                if (p.hpCalPeqCount < kMaxCustomPeqBands) {
                    commitPendingInspectorEdit();
                    const int idx = p.hpCalPeqCount++;
                    p.hpCalPeq[idx] = { true, 0, std::round(xToFreq(mp.x)), yToGain(mp.y), 1.41f };
                    proQ_.selectedBand = idx;
                    proQ_.scrollToBand = idx;
                    markManualEdit(true, idx);
                    ++proQ_.inspectorEpoch;
                    ++p.hpCalProfileEpoch;
                    pushParamsAndSave(true);
                } else {
                    setHpCalToast("最多支持 16 个参量频段", kColAmber);
                }
            }
        } else if (ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
            if (hoveredBand >= 0) {
                if (hoveredBand != proQ_.selectedBand) {
                    commitPendingInspectorEdit();
                    proQ_.selectedBand = hoveredBand;
                    ++proQ_.inspectorEpoch;
                }
                proQ_.scrollToBand = hoveredBand;
                proQ_.dragCandidateBand = hoveredBand;
                proQ_.dragStartMouse = mp;
                proQ_.lastDragMouse = mp;
                proQ_.dragMoved = false;
                proQ_.dragUsedShift = false;
                proQ_.dragLogFreq = std::log10(std::clamp(static_cast<double>(p.hpCalPeq[hoveredBand].freqHz), 20.0, 20000.0));
                proQ_.dragGainDb = p.hpCalPeq[hoveredBand].gainDb;
            }
        }

        // Right-click node -> clean context popup (zero accidental deletion!)
        if (ImGui::IsMouseClicked(ImGuiMouseButton_Right) && proQ_.draggingBand < 0 && hoveredBand >= 0) {
            commitPendingInspectorEdit();
            proQ_.selectedBand = hoveredBand;
            proQ_.contextBand = hoveredBand;
            ++proQ_.inspectorEpoch;
            ImGui::OpenPopup("##proq_node_ctx");
        }

        // Mouse wheel -> adjust Q of hovered (or selected) node cleanly!
        const int wheelBand = (hoveredBand >= 0) ? hoveredBand : proQ_.selectedBand;
        if (wheelBand >= 0 && wheelBand < p.hpCalPeqCount && std::abs(io.MouseWheel) > 0.01f) {
            ImGui::SetItemKeyOwner(ImGuiKey_MouseWheelY);
            commitPendingInspectorEdit();
            auto& b = p.hpCalPeq[wheelBand];
            const bool isShelf = (b.type != 0);
            const float stepMul = isShelf ? (io.KeyShift ? 1.02f : 1.08f) : (io.KeyShift ? 1.03f : 1.12f);
            float nextQ = (io.MouseWheel > 0.0f) ? (b.q * stepMul) : (b.q / stepMul);
            nextQ = clampBandQForType(b.type, std::round(nextQ * 100.0f) * 0.01f);
            if (std::abs(nextQ - b.q) > 0.002f) {
                b.q = nextQ;
                proQ_.selectedBand = wheelBand;
                markManualEdit(false, wheelBand);
                ++proQ_.inspectorEpoch;
                pushParamsAndSave(false);
            }
        }
    }

    // Active drag state machine (2 dp deadzone + zero-teleport Shift fine-drag + 0 disk writes mid-drag!)
    if (proQ_.dragCandidateBand >= 0 && ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
        const int bi = proQ_.dragCandidateBand;
        if (bi < p.hpCalPeqCount) {
            if (proQ_.draggingBand < 0 && std::hypot(mp.x - proQ_.dragStartMouse.x, mp.y - proQ_.dragStartMouse.y) >= dp(2.0f)) {
                proQ_.draggingBand = bi;
                proQ_.lastDragMouse = mp;
            }
            if (proQ_.draggingBand == bi) {
                auto& b = p.hpCalPeq[bi];
                if (io.KeyShift) proQ_.dragUsedShift = true;
                if (!proQ_.dragUsedShift) {
                    proQ_.dragLogFreq = std::log10(std::clamp(static_cast<double>(xToFreq(mp.x)), 20.0, 20000.0));
                    proQ_.dragGainDb = yToGain(mp.y);
                } else {
                    const float sens = io.KeyShift ? 0.18f : 1.0f;
                    const float dx = (mp.x - proQ_.lastDragMouse.x) * sens;
                    const float dy = (mp.y - proQ_.lastDragMouse.y) * sens;
                    proQ_.dragLogFreq = std::clamp(proQ_.dragLogFreq + (dx / plotW) * (kLogMax - kLogMin), kLogMin, kLogMax);
                    proQ_.dragGainDb = std::clamp(proQ_.dragGainDb - (dy / (plotH * 0.5f)) * 12.0f, -12.0f, 12.0f);
                }
                proQ_.lastDragMouse = mp;
                const float nextFc = static_cast<float>(std::round(std::pow(10.0, proQ_.dragLogFreq)));
                const float nextG  = std::round(proQ_.dragGainDb * 10.0f) * 0.1f;
                if (std::abs(nextFc - b.freqHz) > 0.4f || std::abs(nextG - b.gainDb) > 0.04f) {
                    b.freqHz = std::clamp(nextFc, 20.0f, 20000.0f);
                    b.gainDb = std::clamp(nextG, -12.0f, 12.0f);
                    proQ_.dragMoved = true;
                    markManualEdit(true, bi);
                    ++proQ_.inspectorEpoch;
                    // Pure real-time publish during drag (ZERO disk writes at 60 fps!)
                    engine_.publishParams(config_.params);
                }
            }
        }
    } else if (proQ_.dragCandidateBand >= 0 || proQ_.draggingBand >= 0) {
        if (proQ_.dragMoved) {
            pushParamsAndSave(true); // Single clean disk write on mouse release!
        }
        proQ_.dragCandidateBand = -1;
        proQ_.draggingBand = -1;
        proQ_.dragMoved = false;
        proQ_.dragUsedShift = false;
    }

    // Delete/Backspace key deletes selected band (strictly guarded against active InputText!)
    if (!io.WantTextInput && !ImGui::IsAnyItemActive() && !anyPopupOpen &&
        proQ_.selectedBand >= 0 && proQ_.selectedBand < p.hpCalPeqCount &&
        (ImGui::IsKeyPressed(ImGuiKey_Delete, false) || ImGui::IsKeyPressed(ImGuiKey_Backspace, false))) {
        commitPendingInspectorEdit();
        if (p.hpCalPeqCount > 1) {
            for (int i = proQ_.selectedBand; i + 1 < p.hpCalPeqCount; ++i) {
                p.hpCalPeq[i] = p.hpCalPeq[i + 1];
            }
            --p.hpCalPeqCount;
            p.hpCalPeq[p.hpCalPeqCount] = PeqBandSpec{};
            proQ_.selectedBand = std::min(proQ_.selectedBand, p.hpCalPeqCount - 1);
            if (hpBound) config_.hpCalManualModified = true;
            ++proQ_.inspectorEpoch;
            ++p.hpCalProfileEpoch;
            pushParamsAndSave(true);
        } else {
            p.hpCalPeq[0].gainDb = 0.0f;
            if (hpBound) config_.hpCalManualModified = true;
            ++proQ_.inspectorEpoch;
            pushParamsAndSave(true);
        }
    }

    // ---- RENDER ANALYTICAL CYTOMIC TPT SVF CURVES (100% BIT-EXACT WITH RT EqBank!) ----
    const double fs = static_cast<double>(std::max(engine_.sampleRate(), 44100));
    constexpr int kCurvePts = 220;
    ImVec2 sumPts[kCurvePts];
    ImVec2 selPts[kCurvePts];
    const int focusBand = (proQ_.draggingBand >= 0) ? proQ_.draggingBand
                        : ((hoveredBand >= 0) ? hoveredBand
                        : ((proQ_.hoveredRowBand >= 0 && proQ_.hoveredRowBand < p.hpCalPeqCount) ? proQ_.hoveredRowBand
                                                                                                 : proQ_.selectedBand));
    const bool drawSelFill = (focusBand >= 0 && focusBand < p.hpCalPeqCount &&
                              p.hpCalPeq[focusBand].enabled && std::abs(p.hpCalPeq[focusBand].gainDb) >= 0.05f);

    for (int i = 0; i < kCurvePts; ++i) {
        const float t = static_cast<float>(i) / static_cast<float>(kCurvePts - 1);
        const double fHz = std::pow(10.0, kLogMin + static_cast<double>(t) * (kLogMax - kLogMin));
        const float sumDb = static_cast<float>(AutoEqCalibrator::evalBankMagDb(p.hpCalPeq, p.hpCalPeqCount, 1.0f, fHz, fs));
        sumPts[i] = ImVec2(plotL + t * plotW, gainToY(sumDb));
        if (drawSelFill) {
            const float bDb = static_cast<float>(AutoEqCalibrator::evalBandMagDb(p.hpCalPeq[focusBand], fHz, fs));
            selPts[i] = ImVec2(plotL + t * plotW, gainToY(bDb));
        }
    }

    dl->PushClipRect(ImVec2(plotL - dp(12.0f), plotT - dp(12.0f)), ImVec2(plotR + dp(12.0f), plotB + dp(12.0f)), true);

    // Individual focused band translucent bell/shelf fill (disable AA fill ONLY on contiguous quads to avoid seam stripes!)
    const ImDrawListFlags prevDlFlags = dl->Flags;
    if (drawSelFill) {
        dl->Flags &= ~ImDrawListFlags_AntiAliasedFill;
        for (int i = 0; i < kCurvePts - 1; ++i) {
            dl->AddQuadFilled(selPts[i], selPts[i + 1], ImVec2(selPts[i + 1].x, midY), ImVec2(selPts[i].x, midY),
                              IM_COL32(139, 92, 246, 38));
        }
        dl->Flags = prevDlFlags;
        dl->AddPolyline(selPts, kCurvePts, IM_COL32(167, 139, 250, 155), dp(1.4f), 0);
    }

    // Combined EQ curve area wash & luminous stroke
    if (activelyRunning) {
        dl->Flags &= ~ImDrawListFlags_AntiAliasedFill;
        for (int i = 0; i < kCurvePts - 1; ++i) {
            dl->AddQuadFilled(sumPts[i], sumPts[i + 1], ImVec2(sumPts[i + 1].x, midY), ImVec2(sumPts[i].x, midY),
                              IM_COL32(38, 216, 246, 32));
        }
        dl->Flags = prevDlFlags;
        dl->AddPolyline(sumPts, kCurvePts, kColCyan, dp(2.4f), 0);
    } else if (isHtBypassed || pausedBySpatial) {
        dl->AddPolyline(sumPts, kCurvePts, IM_COL32(251, 191, 36, 155), dp(2.0f), 0);
    } else {
        dl->AddPolyline(sumPts, kCurvePts, IM_COL32(130, 146, 174, 145), dp(2.0f), 0);
    }

    // Interactive circular control handles (draw selected node LAST so it's always topmost!)
    auto drawNodeHandle = [&](int i) {
        const auto& b = p.hpCalPeq[i];
        const ImVec2 nc(freqToX(b.freqHz), gainToY(b.gainDb));
        const bool isSel = (i == proQ_.selectedBand);
        const bool isHov = (i == hoveredBand || i == proQ_.draggingBand || i == proQ_.hoveredRowBand);
        const bool nonZero = b.enabled && (std::abs(b.gainDb) >= 0.05f);
        const float r = isSel ? dp(9.5f) : (isHov ? dp(9.0f) : dp(7.8f));

        if (isSel || isHov) {
            dl->AddCircleFilled(nc, r + dp(5.0f),
                                !b.enabled ? IM_COL32(150, 165, 190, 26)
                                           : (isSel ? IM_COL32(38, 216, 246, 52) : IM_COL32(255, 255, 255, 28)), 24);
        }
        const ImU32 fillCol = !b.enabled ? IM_COL32(14, 18, 28, 175)
                                         : (isSel ? IM_COL32(18, 44, 64, 245)
                                                  : (nonZero ? IM_COL32(16, 32, 50, 238) : IM_COL32(18, 24, 38, 220)));
        const ImU32 rimCol  = !b.enabled ? IM_COL32(110, 124, 148, 130)
                                         : (isSel ? kColCyanBright
                                                  : (nonZero ? kColCyan : IM_COL32(142, 160, 190, 185)));
        dl->AddCircleFilled(nc, r, fillCol, 24);
        dl->AddCircle(nc, r, rimCol, 24, isSel ? dp(2.0f) : dp(1.4f));

        // Crisp band number inside circle
        ImGui::PushFont(fonts_.mono ? fonts_.mono : fonts_.regular, 11.5f);
        char nBuf[8];
        std::snprintf(nBuf, sizeof(nBuf), "%d", i + 1);
        const ImVec2 nts = ImGui::CalcTextSize(nBuf);
        dl->AddText(ImVec2(nc.x - nts.x * 0.5f, nc.y - nts.y * 0.5f),
                    !b.enabled ? IM_COL32(115, 128, 150, 165)
                               : (isSel ? kColCyanBright : (nonZero ? kColTextPrimary : kColTextSecondary)), nBuf);
        ImGui::PopFont();
    };
    for (int i = 0; i < p.hpCalPeqCount; ++i) {
        if (i != proQ_.selectedBand) drawNodeHandle(i);
    }
    if (proQ_.selectedBand >= 0 && proQ_.selectedBand < p.hpCalPeqCount) {
        drawNodeHandle(proQ_.selectedBand);
    }
    dl->PopClipRect();

    // Floating live readout pill right above hovered/dragged node
    const int tipBand = (proQ_.draggingBand >= 0) ? proQ_.draggingBand : hoveredBand;
    if (tipBand >= 0 && tipBand < p.hpCalPeqCount && !anyPopupOpen) {
        const auto& b = p.hpCalPeq[tipBand];
        const ImVec2 nc(freqToX(b.freqHz), gainToY(b.gainDb));
        const char* tStr = (b.type == 1) ? "LS" : ((b.type == 2) ? "HS" : "PK");
        char tipBuf[64];
        if (b.freqHz >= 1000.0f) {
            std::snprintf(tipBuf, sizeof(tipBuf), "#%d %s · %.2f kHz · %+.1f dB · Q %.2f",
                          tipBand + 1, tStr, b.freqHz * 0.001f, b.gainDb, b.q);
        } else {
            std::snprintf(tipBuf, sizeof(tipBuf), "#%d %s · %.0f Hz · %+.1f dB · Q %.2f",
                          tipBand + 1, tStr, b.freqHz, b.gainDb, b.q);
        }
        ImGui::PushFont(fonts_.mono ? fonts_.mono : fonts_.regular, 13.5f);
        const ImVec2 tts = ImGui::CalcTextSize(tipBuf);
        const float bw = tts.x + dp(16.0f);
        const float bh = tts.y + dp(8.0f);
        const float bx = std::clamp(nc.x - bw * 0.5f, plotL, std::max(plotL, plotR - bw));
        float by = nc.y - dp(16.0f) - bh;
        if (by < plotT) by = nc.y + dp(16.0f);
        dl->AddRectFilled(ImVec2(bx, by), ImVec2(bx + bw, by + bh), IM_COL32(10, 16, 28, 240), dp(6.0f));
        dl->AddRect(ImVec2(bx, by), ImVec2(bx + bw, by + bh), IM_COL32(38, 216, 246, 175), dp(6.0f));
        dl->AddText(ImVec2(bx + dp(8.0f), by + dp(4.0f)), kColCyanBright, tipBuf);
        ImGui::PopFont();
    }

    // Top-left subtle gesture legend & top-right transparent status pill inside canvas header
    const char* legendTxt = "拖圆点调频点/增益 · 滚轮调 Q · 双击空白加点 · 右键更多";
    ImGui::PushFont(fonts_.regular, 14.0f);
    const float legendW = ImGui::CalcTextSize(legendTxt).x;
    dl->AddText(ImVec2(plotL, p0.y + dp(9.0f)), IM_COL32(128, 144, 170, 185), legendTxt);
    ImGui::PopFont();

    ImGui::PushFont(fonts_.regular, 14.5f);
    const float maxPillTotalW = std::max(dp(180.0f), (p1.x - dp(10.0f)) - (plotL + legendW + dp(14.0f)));
    std::string pillMsg;
    ImU32 pillCol = kColTextMuted;
    if (isHtBypassed && p.hpCalEqEnabled) {
        pillMsg = "家庭影院模式 · 耳机校准已旁路";
        pillCol = kColAmber;
    } else if (pausedBySpatial) {
        pillMsg = "原声模式 · 耳机优化已暂停";
        pillCol = kColAmber;
    } else if (activelyRunning) {
        float autoLoudDb = 0.0f, totalPreDb = 0.0f;
        EqBank::computeHpCalPreampBreakdown(p, fs, autoLoudDb, totalPreDb);
        if (std::abs(autoLoudDb) < 0.05f) autoLoudDb = 0.0f;
        const float userPre = std::isfinite(p.hpCalUserPreampDb) ? p.hpCalUserPreampDb : 0.0f;
        char gBuf[64];
        if (std::abs(userPre) >= 0.05f) {
            std::snprintf(gBuf, sizeof(gBuf), "等响 %+.1f · Preamp %+.1f dB", autoLoudDb, userPre);
        } else {
            std::snprintf(gBuf, sizeof(gBuf), "自动等响 %+.1f dB", autoLoudDb);
        }
        if (hpBound) {
            const std::string suffix = std::string(config_.hpCalManualModified ? " (已微调) · " : " · ") + gBuf;
            const float availHpW = std::max(dp(120.0f), maxPillTotalW - dp(22.0f) - ImGui::CalcTextSize(suffix.c_str()).x);
            pillMsg = TruncateUtf8ToWidth(config_.hpCalSelectedName, availHpW) + suffix;
        } else {
            pillMsg = gBuf;
        }
        pillCol = kColCyan;
    } else if (hpBound) {
        const std::string suffix = " · 已关闭（预览）";
        const float availHpW = std::max(dp(120.0f), maxPillTotalW - dp(22.0f) - ImGui::CalcTextSize(suffix.c_str()).x);
        pillMsg = TruncateUtf8ToWidth(config_.hpCalSelectedName, availHpW) + suffix;
        pillCol = kColTextMuted;
    } else {
        pillMsg = "已关闭 · 拖动任意节点自动开启";
        pillCol = kColTextMuted;
    }
    const float pillW = ImGui::CalcTextSize(pillMsg.c_str()).x + dp(22.0f);
    DrawStatusPill(dl, ImVec2(p1.x - pillW - dp(10.0f), p0.y + dp(6.0f)), pillMsg.c_str(), pillCol, dpiScale_);
    ImGui::PopFont();

    // Right-click node context popup
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(dp(10.0f), dp(8.0f)));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, dp(8.0f));
    ImGui::PushStyleColor(ImGuiCol_PopupBg, ImVec4(0.075f, 0.098f, 0.150f, 0.985f));
    ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0.149f, 0.847f, 0.965f, 0.45f));
    if (ImGui::BeginPopup("##proq_node_ctx")) {
        const int ci = proQ_.contextBand;
        if (ci >= 0 && ci < p.hpCalPeqCount) {
            auto& cb = p.hpCalPeq[ci];
            ImGui::PushFont(fonts_.regular, 16.0f);
            ImGui::TextDisabled("频段 #%d（%.0f Hz）", ci + 1, cb.freqHz);
            ImGui::Separator();
            if (ImGui::MenuItem(cb.enabled ? "临时旁路此频段" : "重新启用此频段")) {
                cb.enabled = !cb.enabled;
                markManualEdit(false, ci);
                ++proQ_.inspectorEpoch;
                pushParamsAndSave(true);
            }
            if (ImGui::MenuItem("归零增益 (0.0 dB)")) {
                cb.gainDb = 0.0f;
                markManualEdit(false, ci);
                ++proQ_.inspectorEpoch;
                pushParamsAndSave(true);
            }
            if (ImGui::MenuItem("峰值滤波 (PK)", nullptr, cb.type == 0)) {
                if (cb.type != 0) {
                    cb.type = 0;
                    markManualEdit(false, ci);
                    ++proQ_.inspectorEpoch;
                    ++p.hpCalProfileEpoch;
                    pushParamsAndSave(true);
                }
            }
            if (ImGui::MenuItem("低架滤波 (LS)", nullptr, cb.type == 1)) {
                if (cb.type != 1) {
                    cb.type = 1;
                    cb.q = (cb.q > 2.0f) ? 0.71f : clampBandQForType(1, cb.q);
                    markManualEdit(false, ci);
                    ++proQ_.inspectorEpoch;
                    ++p.hpCalProfileEpoch;
                    pushParamsAndSave(true);
                }
            }
            if (ImGui::MenuItem("高架滤波 (HS)", nullptr, cb.type == 2)) {
                if (cb.type != 2) {
                    cb.type = 2;
                    cb.q = (cb.q > 2.0f) ? 0.71f : clampBandQForType(2, cb.q);
                    markManualEdit(false, ci);
                    ++proQ_.inspectorEpoch;
                    ++p.hpCalProfileEpoch;
                    pushParamsAndSave(true);
                }
            }
            ImGui::Separator();
            if (ImGui::MenuItem("删除此频段", nullptr, false, p.hpCalPeqCount > 1)) {
                for (int i = ci; i + 1 < p.hpCalPeqCount; ++i) p.hpCalPeq[i] = p.hpCalPeq[i + 1];
                --p.hpCalPeqCount;
                p.hpCalPeq[p.hpCalPeqCount] = PeqBandSpec{};
                proQ_.selectedBand = std::min(proQ_.selectedBand, p.hpCalPeqCount - 1);
                if (hpBound) config_.hpCalManualModified = true;
                ++proQ_.inspectorEpoch;
                ++p.hpCalProfileEpoch;
                pushParamsAndSave(true);
            }
            ImGui::PopFont();
        }
        ImGui::EndPopup();
    }
    ImGui::PopStyleColor(2);
    ImGui::PopStyleVar(2);

    // 3. Scrollable Multi-Row Parametric Band Table Card (all bands #1..#N visible & mouse-wheel scrollable!)
    const float tableY = canvasY + canvasH + canvasGap;
    const ImVec2 winP0 = ImGui::GetWindowPos();
    const ImVec2 tc0(winP0.x + padX, winP0.y + tableY);
    const ImVec2 tc1(tc0.x + contentW, tc0.y + tableH);
    dl->AddRectFilled(tc0, tc1, kColGlassBg, dp(10.0f));
    dl->AddRect(tc0, tc1, kColHairlineMid, dp(10.0f), 0, 1.0f);

    const float padInX = dp(12.0f);
    const float hdrH = dp(38.0f);
    const bool wideTbl = (contentW >= dp(900.0f));
    const float innerW = contentW - padInX * 2.0f;
    const float scrollReserve = dp(14.0f);
    const float rowWorkW = std::max(dp(560.0f), innerW - scrollReserve);

    // Aligned responsive column geometry (shared by sticky header & every scrolled row!)
    const float colBadgeW = dp(38.0f);
    const float colTogW   = dp(36.0f);
    const float colTypeW  = dp(wideTbl ? 162.0f : 138.0f);
    const float colFreqBoxW = dp(wideTbl ? 72.0f : 62.0f);
    const float colGainBoxW = dp(wideTbl ? 68.0f : 60.0f);
    const float colQBoxW    = dp(wideTbl ? 64.0f : 58.0f);
    const float unitHzW     = dp(24.0f);
    const float unitDbW     = dp(24.0f);
    const float colZeroW    = dp(wideTbl ? 52.0f : 46.0f);
    const float colDelW     = dp(28.0f);
    const float actInnerGap = dp(6.0f);
    const float rightActW   = colZeroW + actInnerGap + colDelW;

    const float baseColsW = colBadgeW + colTogW + colTypeW + (colFreqBoxW + unitHzW) +
                            (colGainBoxW + unitDbW) + colQBoxW + rightActW;
    const float extraSp = std::max(0.0f, rowWorkW - baseColsW);
    const float colGap  = std::clamp(std::floor(extraSp / 6.5f), dp(8.0f), dp(26.0f));

    const float xBadge = dp(8.0f);
    const float xTog   = xBadge + colBadgeW + colGap * 0.7f;
    const float xType  = xTog + colTogW + colGap;
    const float xFreq  = xType + colTypeW + colGap;
    const float xGain  = xFreq + colFreqBoxW + unitHzW + colGap;
    const float xQ     = xGain + colGainBoxW + unitDbW + colGap;
    const float xZero  = std::max(xQ + colQBoxW + dp(10.0f), rowWorkW - rightActW - dp(4.0f));
    const float xDel   = xZero + colZeroW + actInnerGap;

    // ---- STICKY TABLE HEADER BAR ----
    {
        const float hdrMidY = tableY + hdrH * 0.5f;
        ImGui::PushFont(fonts_.regular, 14.5f);
        const float txtY = winP0.y + hdrMidY - ImGui::GetTextLineHeight() * 0.5f;
        const float hdrBaseX = winP0.x + padX + padInX;
        dl->AddText(ImVec2(hdrBaseX + xBadge + dp(3.0f), txtY), kColTextMuted, "频段");
        dl->AddText(ImVec2(hdrBaseX + xTog + dp(2.0f),   txtY), kColTextMuted, "开关");
        dl->AddText(ImVec2(hdrBaseX + xType + dp(4.0f),  txtY), kColTextMuted, "滤波器类型");
        dl->AddText(ImVec2(hdrBaseX + xFreq + dp(2.0f),  txtY), kColTextMuted, "频率");
        dl->AddText(ImVec2(hdrBaseX + xGain + dp(2.0f),  txtY), kColTextMuted, "增益");
        dl->AddText(ImVec2(hdrBaseX + xQ + dp(2.0f),     txtY), kColTextMuted, "Q 值");
        ImGui::PopFont();

        // Right-aligned band count + [+ 新增频段]
        ImGui::PushFont(fonts_.regular, 15.5f);
        const char* addLbl = wideTbl ? "+ 新增频段##proq_add" : "+ 新增##proq_add";
        const float addBtnW = ImGui::CalcTextSize(wideTbl ? "+ 新增频段" : "+ 新增").x + dp(18.0f);
        const float addBtnH = dp(28.0f);
        const float addBtnX = padX + contentW - padInX - addBtnW;
        const bool canAdd = (p.hpCalPeqCount < kMaxCustomPeqBands);
        ImGui::SetCursorPos(ImVec2(addBtnX, tableY + (hdrH - addBtnH) * 0.5f));
        if (!canAdd) ImGui::BeginDisabled();
        if (DolbyOutlineButton(addLbl, ImVec2(addBtnW, addBtnH), dpiScale_, p.hpCalPeqCount == 0)) {
            commitPendingInspectorEdit();
            const int idx = p.hpCalPeqCount++;
            const float nf = pickSmartNewBandFreq(p.hpCalPeq, idx);
            p.hpCalPeq[idx] = { true, 0, nf, 0.0f, 1.41f };
            proQ_.selectedBand = idx;
            proQ_.scrollToBand = idx;
            if (hpBound) config_.hpCalManualModified = true;
            ++proQ_.inspectorEpoch;
            ++p.hpCalProfileEpoch;
            pushParamsAndSave(true);
        }
        if (!canAdd) ImGui::EndDisabled();
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled | ImGuiHoveredFlags_DelayShort)) {
            DolbyTooltip(canAdd ? "在空闲频点新增一个参量滤波频段（最多 16 段）" : "已达到 16 段上限", dpiScale_);
        }
        ImGui::PopFont();

        ImGui::PushFont(fonts_.mono ? fonts_.mono : fonts_.regular, 13.5f);
        char cntBuf[24];
        std::snprintf(cntBuf, sizeof(cntBuf), "%d / %d", p.hpCalPeqCount, kMaxCustomPeqBands);
        const ImVec2 cntTs = ImGui::CalcTextSize(cntBuf);
        dl->AddText(ImVec2(winP0.x + addBtnX - cntTs.x - dp(10.0f),
                           winP0.y + hdrMidY - cntTs.y * 0.5f),
                    kColTextMuted, cntBuf);
        ImGui::PopFont();

        dl->AddLine(ImVec2(tc0.x + padInX, tc0.y + hdrH),
                    ImVec2(tc1.x - padInX, tc0.y + hdrH), kColHairlineMid, 1.0f);
    }

    // ---- SCROLLABLE MULTI-ROW BAND LIST ----
    const float listTopY = tableY + hdrH + dp(4.0f);
    const float listH = std::max(dp(64.0f), tableH - hdrH - dp(10.0f));
    ImGui::SetCursorPos(ImVec2(padX + padInX, listTopY));
    ImGui::BeginChild("##proq_band_rows", ImVec2(innerW, listH), ImGuiChildFlags_None);
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(dp(6.0f), dp(2.0f)));

    int nextHoveredRow = -1;
    int nextActiveBand = -1;
    int nextActiveField = -1;
    int deleteRowIdx = -1;

    if (p.hpCalPeqCount <= 0) {
        ImGui::PushFont(fonts_.regular, 16.5f);
        ImGui::SetCursorPosY(ImGui::GetCursorPosY() + dp(12.0f));
        ImGui::TextDisabled("当前没有频段，双击画布空白处或点击右上角「+ 新增频段」添加");
        ImGui::PopFont();
    } else {
        ImDrawList* rdl = ImGui::GetWindowDrawList();
        const float fullRowW = ImGui::GetContentRegionAvail().x;
        const float rowH = dp(38.0f);
        const bool childHov = ImGui::IsWindowHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem);

        for (int i = 0; i < p.hpCalPeqCount; ++i) {
            auto& b = p.hpCalPeq[i];
            auto& rb = proQ_.rowBufs[i];
            const bool isSel = (i == proQ_.selectedBand);

            ImGui::PushID(i);
            const ImVec2 rowLocalStart = ImGui::GetCursorPos();
            const ImVec2 rp0 = ImGui::GetCursorScreenPos();
            const ImVec2 rp1(rp0.x + fullRowW, rp0.y + rowH);
            const float rcy = rp0.y + rowH * 0.5f;

            if (proQ_.scrollToBand == i) {
                ImGui::SetScrollHereY(0.5f);
                proQ_.scrollToBand = -1;
            }

            const bool rowHov = childHov && ImGui::IsMouseHoveringRect(rp0, rp1);
            if (rowHov) nextHoveredRow = i;

            // Row background wash + selected cyan left rail
            if (isSel) {
                rdl->AddRectFilled(rp0, rp1, IM_COL32(38, 216, 246, 26), dp(7.0f));
                rdl->AddRectFilled(ImVec2(rp0.x, rp0.y + dp(4.0f)),
                                   ImVec2(rp0.x + dp(3.0f), rp1.y - dp(4.0f)), kColCyan, dp(1.5f));
            } else if (rowHov) {
                rdl->AddRectFilled(rp0, rp1, IM_COL32(255, 255, 255, 13), dp(7.0f));
            }

            // 1. Clickable #N Band Badge (selects band & scrolls/focuses on canvas)
            {
                const float bh = dp(26.0f);
                ImGui::SetCursorPos(ImVec2(rowLocalStart.x + xBadge, rowLocalStart.y + (rowH - bh) * 0.5f));
                const ImVec2 bp0 = ImGui::GetCursorScreenPos();
                const ImVec2 bp1(bp0.x + colBadgeW, bp0.y + bh);
                if (ImGui::InvisibleButton("##row_sel", ImVec2(colBadgeW, bh))) {
                    if (proQ_.selectedBand != i) {
                        commitPendingInspectorEdit();
                        proQ_.selectedBand = i;
                        ++proQ_.inspectorEpoch;
                    }
                }
                const bool bHov = ImGui::IsItemHovered();
                const ImU32 bBg = !b.enabled ? IM_COL32(22, 28, 42, 165)
                                             : (isSel ? IM_COL32(38, 216, 246, 40)
                                                      : (bHov ? IM_COL32(255, 255, 255, 22) : IM_COL32(255, 255, 255, 10)));
                const ImU32 bBd = !b.enabled ? IM_COL32(100, 114, 138, 100)
                                             : (isSel ? IM_COL32(38, 216, 246, 175) : IM_COL32(130, 148, 178, 105));
                rdl->AddRectFilled(bp0, bp1, bBg, dp(6.0f));
                rdl->AddRect(bp0, bp1, bBd, dp(6.0f));
                ImGui::PushFont(fonts_.mono ? fonts_.mono : fonts_.regular, 14.5f);
                char bLbl[8];
                std::snprintf(bLbl, sizeof(bLbl), "#%d", i + 1);
                const ImVec2 bts = ImGui::CalcTextSize(bLbl);
                rdl->AddText(ImVec2(bp0.x + (colBadgeW - bts.x) * 0.5f, bp0.y + (bh - bts.y) * 0.5f),
                             !b.enabled ? kColTextMuted : (isSel ? kColCyanBright : kColTextPrimary), bLbl);
                ImGui::PopFont();
            }

            // 2. Compact Per-Band Enable/Bypass Pill Switch (0-click smooth SVF fade!)
            {
                const float swW = dp(34.0f);
                const float swH = dp(19.0f);
                ImGui::SetCursorPos(ImVec2(rowLocalStart.x + xTog, rowLocalStart.y + (rowH - swH) * 0.5f));
                const ImVec2 sp0 = ImGui::GetCursorScreenPos();
                const ImVec2 sp1(sp0.x + swW, sp0.y + swH);
                if (ImGui::InvisibleButton("##row_en", ImVec2(swW, swH))) {
                    b.enabled = !b.enabled;
                    proQ_.selectedBand = i;
                    markManualEdit(false, i);
                    pushParamsAndSave(true);
                }
                const bool sHov = ImGui::IsItemHovered();
                const ImU32 sBg = b.enabled ? IM_COL32(20, 145, 172, sHov ? 235 : 205)
                                            : IM_COL32(36, 44, 62, sHov ? 220 : 185);
                const ImU32 sBd = b.enabled ? kColCyan : IM_COL32(115, 130, 156, 135);
                rdl->AddRectFilled(sp0, sp1, sBg, swH * 0.5f);
                rdl->AddRect(sp0, sp1, sBd, swH * 0.5f);
                const float knobR = swH * 0.5f - dp(2.5f);
                const float knobX = b.enabled ? (sp1.x - knobR - dp(2.5f)) : (sp0.x + knobR + dp(2.5f));
                rdl->AddCircleFilled(ImVec2(knobX, sp0.y + swH * 0.5f), knobR,
                                     b.enabled ? kColTextPrimary : IM_COL32(170, 182, 202, 220), 16);
                if (sHov && ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
                    DolbyTooltip(b.enabled ? "点击临时旁路此频段（保留参数）" : "点击重新启用此频段", dpiScale_);
                }
            }

            // Dim parameter editors visually when this band is bypassed
            const bool dimBand = !b.enabled;
            if (dimBand) ImGui::PushStyleVar(ImGuiStyleVar_Alpha, ImGui::GetStyle().Alpha * 0.52f);

            // 3. Filter Type Segmented: [ 峰值 | 低架 | 高架 ]
            ImGui::PushFont(fonts_.regular, wideTbl ? 15.5f : 14.5f);
            {
                const float segH = dp(28.0f);
                ImGui::SetCursorPos(ImVec2(rowLocalStart.x + xType, rowLocalStart.y + (rowH - segH) * 0.5f));
                const char* typeLbls[3] = { "峰值", "低架", "高架" };
                int tIdx = std::clamp(b.type, 0, 2);
                if (DolbySegmented("##row_type", typeLbls, 3, &tIdx, colTypeW, segH, dpiScale_)) {
                    commitPendingInspectorEdit();
                    proQ_.selectedBand = i;
                    if (b.type != tIdx) {
                        b.type = tIdx;
                        if (tIdx != 0) b.q = (b.q > 2.0f) ? 0.71f : clampBandQForType(tIdx, b.q);
                        markManualEdit(false, i);
                        ++proQ_.inspectorEpoch;
                        ++p.hpCalProfileEpoch;
                        pushParamsAndSave(true);
                    }
                }
            }

            // 4, 5, 6. IME-Safe Numeric Fields (wheelStep=0, wheelMul=0 -> NEVER hijacks table scroll!)
            ImGui::PushID(proQ_.inspectorEpoch);
            const float boxTopY = rowLocalStart.y + (rowH - dp(32.0f)) * 0.5f;
            bool fAct = false, gAct = false, qAct = false;

            ImGui::SetCursorPos(ImVec2(rowLocalStart.x + xFreq, boxTopY));
            if (DolbyInlineFloatBox("##row_fc", nullptr, "Hz", &b.freqHz, 20.0f, 20000.0f, 1000.0f,
                                    0, false, true, 0.0f, 0.0f, colFreqBoxW,
                                    rb.freq, sizeof(rb.freq), proQ_.inspectorEpoch,
                                    fonts_.mono, dpiScale_, &fAct, nullptr)) {
                proQ_.selectedBand = i;
                markManualEdit(false, i);
                pushParamsAndSave(true);
            }
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
                DolbyTooltip("中心频率（20 ~ 20000 Hz，支持输入如 2.5k）", dpiScale_);
            }

            ImGui::SetCursorPos(ImVec2(rowLocalStart.x + xGain, boxTopY));
            if (DolbyInlineFloatBox("##row_gn", nullptr, "dB", &b.gainDb, -12.0f, 12.0f, 0.0f,
                                    1, true, false, 0.0f, 0.0f, colGainBoxW,
                                    rb.gain, sizeof(rb.gain), proQ_.inspectorEpoch,
                                    fonts_.mono, dpiScale_, &gAct, nullptr)) {
                proQ_.selectedBand = i;
                markManualEdit(true, i);
                pushParamsAndSave(true);
            }
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
                DolbyTooltip("频段增益（-12.0 ~ +12.0 dB）", dpiScale_);
            }

            const float qMin = (b.type == 0) ? 0.30f : 0.40f;
            const float qMax = (b.type == 0) ? 12.00f : 2.00f;
            const float qDef = (b.type == 0) ? 1.41f : 0.71f;
            ImGui::SetCursorPos(ImVec2(rowLocalStart.x + xQ, boxTopY));
            if (DolbyInlineFloatBox("##row_q", nullptr, nullptr, &b.q, qMin, qMax, qDef,
                                    2, false, false, 0.0f, 0.0f, colQBoxW,
                                    rb.q, sizeof(rb.q), proQ_.inspectorEpoch,
                                    fonts_.mono, dpiScale_, &qAct, nullptr)) {
                proQ_.selectedBand = i;
                markManualEdit(false, i);
                pushParamsAndSave(true);
            }
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
                DolbyTooltip(b.type == 0
                                 ? "带宽系数 Q（0.30 ~ 12.00，值越大峰/谷越窄）"
                                 : "架式坡度 Q（0.40 ~ 2.00，默认 0.71 平滑过渡）",
                             dpiScale_);
            }
            ImGui::PopID();

            if (fAct) { nextActiveBand = i; nextActiveField = 0; proQ_.selectedBand = i; }
            else if (gAct) { nextActiveBand = i; nextActiveField = 1; proQ_.selectedBand = i; }
            else if (qAct) { nextActiveBand = i; nextActiveField = 2; proQ_.selectedBand = i; }

            if (dimBand) ImGui::PopStyleVar();

            // 7. Row Actions: [ 归零 ] + [ × 删除 ]
            {
                const float actH = dp(28.0f);
                const float actY = rowLocalStart.y + (rowH - actH) * 0.5f;
                const bool isFlat = (std::abs(b.gainDb) < 0.05f);
                ImGui::SetCursorPos(ImVec2(rowLocalStart.x + xZero, actY));
                if (isFlat) ImGui::BeginDisabled();
                if (DolbyOutlineButton("归零##row_z", ImVec2(colZeroW, actH), dpiScale_)) {
                    commitPendingInspectorEdit();
                    b.gainDb = 0.0f;
                    proQ_.selectedBand = i;
                    markManualEdit(false, i);
                    ++proQ_.inspectorEpoch;
                    pushParamsAndSave(true);
                }
                if (isFlat) ImGui::EndDisabled();

                ImGui::SetCursorPos(ImVec2(rowLocalStart.x + xDel, actY));
                const bool canDel = (p.hpCalPeqCount > 1);
                if (!canDel) ImGui::BeginDisabled();
                if (DolbyIconButton("##row_del", VectorIcon::CloseX, ImVec2(colDelW, actH), dpiScale_)) {
                    deleteRowIdx = i;
                }
                if (!canDel) ImGui::EndDisabled();
                if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled | ImGuiHoveredFlags_DelayShort)) {
                    DolbyTooltip(canDel ? "删除此频段" : "至少保留 1 个频段", dpiScale_);
                }
            }
            ImGui::PopFont();

            // Click on empty row space selects band cleanly
            if (rowHov && ImGui::IsMouseClicked(ImGuiMouseButton_Left) && !ImGui::IsAnyItemHovered()) {
                if (proQ_.selectedBand != i) {
                    commitPendingInspectorEdit();
                    proQ_.selectedBand = i;
                    ++proQ_.inspectorEpoch;
                }
            }

            // Advance cursor cleanly to bottom of row
            ImGui::SetCursorPos(ImVec2(rowLocalStart.x, rowLocalStart.y + rowH));
            ImGui::Dummy(ImVec2(1.0f, 0.0f));
            (void)rcy;
            ImGui::PopID();
        }
    }

    ImGui::PopStyleVar();
    ImGui::EndChild();

    proQ_.hoveredRowBand = nextHoveredRow;
    proQ_.activeBand = nextActiveBand;
    proQ_.activeField = nextActiveField;

    // Deferred band deletion (never mutates array during ImGui row iteration!)
    if (deleteRowIdx >= 0 && deleteRowIdx < p.hpCalPeqCount && p.hpCalPeqCount > 1) {
        commitPendingInspectorEdit();
        for (int i = deleteRowIdx; i + 1 < p.hpCalPeqCount; ++i) {
            p.hpCalPeq[i] = p.hpCalPeq[i + 1];
        }
        --p.hpCalPeqCount;
        p.hpCalPeq[p.hpCalPeqCount] = PeqBandSpec{};
        if (proQ_.selectedBand >= p.hpCalPeqCount) {
            proQ_.selectedBand = p.hpCalPeqCount - 1;
        } else if (proQ_.selectedBand > deleteRowIdx) {
            --proQ_.selectedBand;
        }
        if (hpBound) config_.hpCalManualModified = true;
        ++proQ_.inspectorEpoch;
        ++p.hpCalProfileEpoch;
        pushParamsAndSave(true);
    }
}

// =============================================================================
// EQUALIZER SUB-TAB 1: 耳机优化 (AutoEq — 3-TARGET TRANSPARENT PANEL & ENLARGED FONTS!)
// =============================================================================
void SpatialStageApp::renderEqualizerHeadphoneSubPage(float width, float height,
                                                      float padX, float contentW,
                                                      float topY, bool narrowTopBar) {
    (void)width;
    autoEqStore_.ensureLoaded();
    auto& p = config_.params;
    const bool hasSelection = !config_.hpCalSelectedKey.empty() || config_.hpCalCustomMode;
    const bool isFetching = (hpUi_.lastNetStatus.state == AutoEqNetState::FetchingIndex ||
                             hpUi_.lastNetStatus.state == AutoEqNetState::FetchingProfile);

    // 1. Right-Aligned Action Buttons: [导入 .txt] [粘贴] [还原] (Toggle & Preamp live in shared top bar!)
    ImGui::PushFont(fonts_.regular, 17.5f);
    const float bImpW = ImGui::CalcTextSize("导入 .txt").x + dp(narrowTopBar ? 16.0f : 22.0f);
    const float bPstW = ImGui::CalcTextSize("粘贴").x + dp(narrowTopBar ? 16.0f : 22.0f);
    const float bDefW = std::max(dp(narrowTopBar ? 56.0f : 68.0f),
                                 ImGui::CalcTextSize("还原").x + dp(narrowTopBar ? 20.0f : 26.0f));
    const float bGap  = dp(7.0f);
    const float bH    = dp(34.0f);
    const float rightBtnsW = bImpW + bGap + bPstW + bGap + bDefW;

    const float bx0 = padX + contentW - rightBtnsW;
    ImGui::SetCursorPos(ImVec2(bx0, topY + dp(1.0f)));
    if (DolbyOutlineButton("导入 .txt##hp_imp", ImVec2(bImpW, bH), dpiScale_)) {
        openHpCalFileDialog(/*asHeadphonePreset=*/true);
    }
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
        DolbyTooltip("导入耳机 EQ 配置文件（支持 AutoEq / Squiglink / Equalizer APO .txt）", dpiScale_);
    }

    ImGui::SetCursorPos(ImVec2(bx0 + bImpW + bGap, topY + dp(1.0f)));
    if (DolbyOutlineButton("粘贴##hp_paste", ImVec2(bPstW, bH), dpiScale_)) {
        std::string clip;
        bool tooLarge = false;
        if (readBoundedClipboardUtf8(clip, tooLarge)) {
            applyCustomHpCalText(clip, "剪贴板配置", /*asHeadphonePreset=*/true);
        } else if (tooLarge) {
            setHpCalToast("剪贴板文本超过 256 KB 上限，请确认复制的是 EQ 配置", kColAmber);
        } else {
            setHpCalToast("剪贴板中没有可用的文本内容", kColAmber);
        }
    }
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
        DolbyTooltip("从剪贴板直接粘贴在 AutoEq 或 Squiglink 复制的 EQ 文本", dpiScale_);
    }

    const bool knobsAtDefault = (std::abs(config_.hpCalOptStrength - 0.65f) <= 0.005f) &&
                                (config_.hpCalTargetMode == 0) &&
                                config_.hpCalProtectSpatialHf &&
                                config_.hpCalKeepSubBass &&
                                !p.hpCalOnlyWhenSpatialOn &&
                                !config_.hpCalManualModified &&
                                (std::abs(p.hpCalUserPreampDb) <= 0.05f);
    ImGui::SetCursorPos(ImVec2(bx0 + bImpW + bGap + bPstW + bGap, topY + dp(1.0f)));
    if (knobsAtDefault) ImGui::BeginDisabled();
    if (DolbyOutlineButton("还原##hp_reset_knobs", ImVec2(bDefW, bH), dpiScale_, !knobsAtDefault)) {
        commitPendingPreampEdit();
        config_.hpCalOptStrength = 0.65f;
        p.hpCalUserPreampDb = 0.0f;
        FormatPreampText(0.0f, hpPreampBuf_, sizeof(hpPreampBuf_));
        ++preampEpoch_;
        config_.hpCalTargetMode = 0;
        config_.hpCalProtectSpatialHf = true;
        config_.hpCalKeepSubBass = true;
        p.hpCalOnlyWhenSpatialOn = false;
        if (hasSelection && !config_.hpCalCustomMode) {
            applySelectedHeadphoneCalibration(p.hpCalEqEnabled, /*saveToDisk=*/true);
        } else if (config_.hpCalCustomMode) {
            rebuildActiveEqFromBaseBands(p.hpCalEqEnabled, /*saveToDisk=*/true, /*bumpEpoch=*/true);
        } else {
            pushParamsAndSave(true);
        }
        setHpCalToast("已还原为推荐默认优化参数（保留当前耳机）", kColCyan);
    }
    if (knobsAtDefault) ImGui::EndDisabled();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled | ImGuiHoveredFlags_DelayShort)) {
        DolbyTooltip(knobsAtDefault ? "当前耳机优化参数已是推荐默认设置"
                                    : "还原目标曲线 (HD 650)、强度 (65%)、Preamp 与保护开关为推荐默认值（保留当前耳机）",
                     dpiScale_);
    }
    ImGui::PopFont();

    // 2. Live FR Curve Plot
    const float plotY = topY + dp(44.0f);
    const bool compactPageH = (height < dp(560.0f));
    const float plotH = std::clamp(height * (compactPageH ? 0.130f : 0.145f), dp(64.0f), dp(90.0f));
    ImGui::SetCursorPos(ImVec2(padX, plotY));
    drawHpCalEqPlot(contentW, plotH);

    // 3. Lower Two-Column Glass Cards
    const float cardsY = plotY + plotH + dp(compactPageH ? 9.0f : 12.0f);
    const float cardsH = std::max(dp(180.0f), height - cardsY - dp(10.0f));
    const float colGap = dp(16.0f);
    const float leftW = std::floor((contentW - colGap) * 0.52f);
    const float rightW = contentW - colGap - leftW;

    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 winP0 = ImGui::GetWindowPos();

    // ---- LEFT GLASS CARD: MODEL SEARCH & SOURCE LIST ----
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

    // ---- RIGHT GLASS CARD: DEDICATED 3-TARGET SECTION + TUNING & GUARDRAILS ----
    {
        const float rx = padX + leftW + colGap;
        const ImVec2 rc0(winP0.x + rx, winP0.y + cardsY);
        const ImVec2 rc1(rc0.x + rightW, rc0.y + cardsH);
        dl->AddRectFilled(rc0, rc1, kColGlassBg, dp(10.0f));
        dl->AddRect(rc0, rc1, kColHairlineMid, dp(10.0f), 0, 1.0f);

        const bool tightV = (cardsH < dp(410.0f));
        const float cPad = dp(tightV ? 9.0f : 12.0f);
        ImGui::SetCursorPos(ImVec2(rx + cPad, cardsY + cPad));
        ImGui::BeginChild("##hp_right_card", ImVec2(rightW - cPad * 2.0f, cardsH - cPad * 2.0f), ImGuiChildFlags_None);
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(dp(8.0f), dp(tightV ? 2.5f : 5.0f)));
        const float rw = ImGui::GetContentRegionAvail().x;
        const float secGap = dp(tightV ? 1.5f : 5.0f);

        if (hpUi_.toastTimerSec > 0.0f && !hpUi_.toastText.empty()) {
            ImGui::PushFont(fonts_.regular, 15.5f);
            const ImVec2 tp0 = ImGui::GetCursorScreenPos();
            const float padT = dp(6.0f);
            const float txtH = ImGui::CalcTextSize(hpUi_.toastText.c_str(), nullptr, false, rw - padT * 2.0f).y;
            const float boxH = txtH + padT * 2.0f;
            ImDrawList* rdl = ImGui::GetWindowDrawList();
            rdl->AddRectFilled(tp0, ImVec2(tp0.x + rw, tp0.y + boxH), (hpUi_.toastCol & 0x00FFFFFFu) | (28u << 24), dp(6.0f));
            rdl->AddRect(tp0, ImVec2(tp0.x + rw, tp0.y + boxH), (hpUi_.toastCol & 0x00FFFFFFu) | (135u << 24), dp(6.0f));
            ImGui::SetCursorPos(ImVec2(ImGui::GetCursorPosX() + padT, ImGui::GetCursorPosY() + padT));
            DrawWrappedTextUtf8(hpUi_.toastText.c_str(), rw - padT * 2.0f, ImGui::ColorConvertU32ToFloat4(hpUi_.toastCol), dp(1.5f));
            ImGui::SetCursorPosY(ImGui::GetCursorPosY() + padT + dp(3.0f));
            ImGui::PopFont();
        }

        // Selected model header (22.0f bold + 16.0f subtitle)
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
            std::snprintf(cBuf, sizeof(cBuf), "自定义导入配置 · %d 段滤波%s",
                          config_.hpCalCustomRawCount, config_.hpCalManualModified ? "（已微调）" : "");
            ImGui::TextColored(ImVec4(0.56f, 0.80f, 0.94f, 0.95f), "%s", TruncateUtf8ToWidth(cBuf, rw).c_str());
        } else if (hasSelection) {
            std::string subRaw = std::string(formFactorFullZh(hpUi_.activeFormFactor)) +
                                 " · 数据来自 " + config_.hpCalSelectedSource;
            if (config_.hpCalManualModified) subRaw += " · 画布已微调";
            ImGui::TextDisabled("%s", TruncateUtf8ToWidth(subRaw, rw).c_str());
        } else {
            ImGui::TextDisabled("%s", TruncateUtf8ToWidth("从左侧搜索你的耳机，或切到「自定义均衡」自由调 Q", rw).c_str());
        }
        ImGui::PopFont();

        ImGui::SetCursorPosY(ImGui::GetCursorPosY() + secGap);
        if (!hasSelection) ImGui::BeginDisabled();

        // ---- DEDICATED TARGET CURVE SECTION (TRANSPARENT, ZERO BLACK BOX!) ----
        {
            ImGui::PushFont(fonts_.regular, 18.0f);
            ImGui::TextColored(ImVec4(0.86f, 0.91f, 0.98f, 1.0f), "目标曲线 (Target)");
            ImGui::PopFont();

            const char* hintTxt = config_.hpCalCustomMode ? "自定义配置已锁定" : "开环绕推荐 HD 650";
            ImGui::PushFont(fonts_.regular, 15.0f);
            const float hw = ImGui::CalcTextSize(hintTxt).x;
            ImGui::SameLine();
            ImGui::SetCursorPosX(std::max(ImGui::GetCursorPosX() + dp(6.0f), rw - hw));
            ImGui::SetCursorPosY(ImGui::GetCursorPosY() + dp(2.0f));
            ImGui::TextColored(config_.hpCalCustomMode ? ImVec4(0.55f, 0.62f, 0.74f, 0.9f)
                                                       : ImVec4(0.30f, 0.84f, 0.96f, 0.95f), "%s", hintTxt);
            ImGui::PopFont();

            const bool disableTarget = !hasSelection || config_.hpCalCustomMode;
            if (disableTarget && hasSelection) ImGui::BeginDisabled();
            ImGui::PushFont(fonts_.regular, (rw < dp(360.0f)) ? 16.5f : 17.5f);
            const char* tgtLbls[3] = {
                "HD 650",
                "Harman",
                (rw < dp(360.0f)) ? "平坦 (DF)" : "平坦监听 (DF)"
            };
            if (DolbySegmented("##hp_target_mode", tgtLbls, 3, &config_.hpCalTargetMode, rw, dp(tightV ? 30.0f : 34.0f), dpiScale_)) {
                applySelectedHeadphoneCalibration(p.hpCalEqEnabled, /*saveToDisk=*/true);
            }
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled | ImGuiHoveredFlags_DelayShort)) {
                if (config_.hpCalCustomMode) {
                    DolbyTooltip("导入或粘贴的自定义配置自带目标曲线，仅内置耳机库支持切换目标曲线", dpiScale_);
                } else {
                    DolbyTooltip("HD 650：开环绕首选，匹配空间声场基准（头戴优先同台对齐 HD 650，入耳自动对齐 DF/JM-1）\n"
                                 "Harman：AutoEq 原生低音增强曲线，流行与影音氛围更饱满\n"
                                 "平坦监听 (DF)：剥离低音加厚架，纯净扩散场参考，适合纯立体声监听", dpiScale_);
                }
            }
            ImGui::PopFont();
            if (disableTarget && hasSelection) ImGui::EndDisabled();

            // Transparent 1-line dynamic live algorithm readout (so audiophiles always know what is running!)
            std::string algLine;
            if (!hasSelection) {
                algLine = "选定耳机后自动生成 8 段以内参量滤波，并同步显示到「自定义均衡」";
            } else if (config_.hpCalCustomMode) {
                algLine = "当前直接运行导入的参量配置（可前往「自定义均衡」微调任意节点）";
            } else if (config_.hpCalTargetMode == 1) {
                algLine = "对齐 AutoEq 原生 Harman 曲线（保留完整低音架）";
            } else if (config_.hpCalTargetMode == 2) {
                algLine = "剥离低音架 · 对齐平坦扩散场 (DF) 监听参考";
            } else if (hpUi_.activeFormFactor == HeadphoneFormFactor::InEar ||
                       hpUi_.activeFormFactor == HeadphoneFormFactor::Earbud) {
                algLine = "入耳形态 · 自动对齐 DF / JM-1 中性参考（不减头戴 HD 650）";
            } else if (hpUi_.activeHasSameRigHd650) {
                if (config_.hpCalBaseCount == 0) {
                    algLine = "本身即 HD 650 基准 · 原声 0 dB 对齐（" + config_.hpCalSelectedSource + "）";
                } else {
                    algLine = "同台对齐 HD 650（" + config_.hpCalSelectedSource + "）· 避免跨台误差";
                }
            } else {
                algLine = "该台无同台 HD 650 · 自动对齐中性低频参考（严禁跨台相减）";
            }
            ImGui::PushFont(fonts_.regular, 15.0f);
            const std::string truncAlg = TruncateUtf8ToWidth(algLine, rw);
            ImGui::TextColored(ImVec4(0.62f, 0.72f, 0.85f, 0.92f), "%s", truncAlg.c_str());
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled | ImGuiHoveredFlags_DelayShort)) {
                DolbyTooltip(algLine.c_str(), dpiScale_);
            }
            ImGui::PopFont();
        }

        ImGui::SetCursorPosY(ImGui::GetCursorPosY() + secGap);

        // Optimization Strength Slider (scales immutable hpCalBaseBands -> WYSIWYG params.hpCalPeq!)
        ImGui::PushFont(fonts_.regular, 18.0f);
        ImGui::Text("优化强度");
        const int pct = static_cast<int>(std::lround(config_.hpCalOptStrength * 100.0f));
        char sBuf[24];
        if (pct == 65) std::snprintf(sBuf, sizeof(sBuf), "65%% (推荐)");
        else std::snprintf(sBuf, sizeof(sBuf), "%d%%", pct);
        ImGui::SameLine();
        ImGui::PushFont(fonts_.mono ? fonts_.mono : fonts_.regular, 17.0f);
        ImGui::SetCursorPosX(rw - ImGui::CalcTextSize(sBuf).x);
        ImGui::TextColored(ImVec4(0.15f, 0.85f, 0.96f, 1.0f), "%s", sBuf);
        ImGui::PopFont();
        ImGui::PopFont();
        if (DolbyHSlider("##hp_strength", rw, &config_.hpCalOptStrength, 0.0f, 1.0f, 0.65f, dpiScale_)) {
            rebuildActiveEqFromBaseBands(p.hpCalEqEnabled, /*saveToDisk=*/false, /*bumpEpoch=*/false);
        }
        if (ImGui::IsItemDeactivatedAfterEdit()) {
            pushParamsAndSave(true);
        }
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
            DolbyTooltip("默认 65% 兼顾音色修正与耳机原本韵味，容错率最高（拖动同步更新画布节点，双击恢复 65%）", dpiScale_);
        }

        ImGui::SetCursorPosY(ImGui::GetCursorPosY() + secGap);

        // 3 Protection Toggles
        ImGui::PushFont(fonts_.regular, tightV ? 17.0f : 18.0f);
        const float togWRow = CalcDolbyToggleWidth("开", "关", dpiScale_);
        const float togH = dp(tightV ? 25.0f : 28.0f);
        const float rowGap = dp(tightV ? 2.5f : 7.0f);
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
            ImGui::SetCursorPosY(rowY + togH + rowGap);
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
                         "（仅头戴式耳机在「HD 650」目标曲线且同台具备 HD 650 基准时生效）。",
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

        ImGui::SetCursorPosY(ImGui::GetCursorPosY() + dp(1.0f));
        ImGui::PushFont(fonts_.regular, 15.0f);
        DrawWrappedTextUtf8("数据基于开源 AutoEq (MIT) · 仅点击联网按钮时访问网络",
                            rw, ImVec4(0.55f, 0.62f, 0.74f, 0.85f), dp(2.0f));
        ImGui::PopFont();

        ImGui::PopStyleVar();
        ImGui::EndChild();
    }
}

}  // namespace spatial
