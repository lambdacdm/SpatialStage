#include "app/gui_app.h"

#include <commdlg.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>

#include "app/gui_eq_internal.h"
#include "app/ui_widgets.h"
#include "dsp/eq_bank.h"
#include "imgui.h"

namespace spatial {

using namespace ui;
using namespace eq_ui;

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

void SpatialStageApp::getCachedHpCalPreampBreakdown(double sampleRate,
                                                    float& outAutoLoudDb,
                                                    float& outTotalPreDb) noexcept {
    const EqPreampCacheKey key = EqPreampCacheKey::make(config_.params, sampleRate);
    if (!eqCaches_.preampValid || !(eqCaches_.preampKey == key)) {
        EqBank::computeHpCalPreampBreakdown(config_.params, sampleRate,
                                            eqCaches_.autoLoudDb, eqCaches_.totalPreDb);
        eqCaches_.preampKey = key;
        eqCaches_.preampValid = true;
    }
    outAutoLoudDb = eqCaches_.autoLoudDb;
    outTotalPreDb = eqCaches_.totalPreDb;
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

    // 16-entry LRU calibration fit cache keyed with catalogEpoch & hasSameRigHd650 (instant 0 ms target A/B!).
    AutoEqCalCacheKey cacheKey{};
    cacheKey.modelKey = item.key;
    cacheKey.targetMode = opts.targetMode;
    cacheKey.protectSpatialHf = opts.protectSpatialHf;
    cacheKey.keepSubBass = opts.keepSubBass;
    cacheKey.fsBits = canonDoubleBits(opts.targetSampleRate);
    cacheKey.hasSameRigHd650 = (hd650Ptr != nullptr);
    cacheKey.catalogEpoch = autoEqStore_.catalogEpoch();

    AutoEqFitResult fit{};
    bool cacheHit = false;
    int lruSlot = 0;
    uint64_t oldestTick = UINT64_MAX;
    for (int i = 0; i < AutoEqUiState::kCalLruCap; ++i) {
        auto& e = hpUi_.calLru[static_cast<size_t>(i)];
        if (e.valid && e.key == cacheKey) {
            e.lastUseTick = ++hpUi_.calLruClock;
            fit = e.result;
            cacheHit = true;
            break;
        }
        if (!e.valid) {
            lruSlot = i;
            oldestTick = 0;
        } else if (e.lastUseTick < oldestTick) {
            oldestTick = e.lastUseTick;
            lruSlot = i;
        }
    }
    if (!cacheHit) {
        fit = AutoEqCalibrator::calibrate(item.raw, hd650Ptr, opts);
        auto& slot = hpUi_.calLru[static_cast<size_t>(lruSlot)];
        slot.key = std::move(cacheKey);
        slot.result = fit;
        slot.lastUseTick = ++hpUi_.calLruClock;
        slot.valid = true;
    }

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

}  // namespace spatial
