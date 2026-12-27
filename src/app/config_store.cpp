#include "app/config_store.h"

#include <windows.h>
#include <shlobj.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>

#include "audio/audio_device.h"
#include "dsp/eq_bank.h"

namespace spatial {

namespace {

std::atomic<bool> s_smokeTestMode{ false };

std::string joinWList(const std::vector<std::wstring>& v) {
    std::string out;
    for (size_t i = 0; i < v.size(); ++i) {
        if (i > 0) out += ';';
        out += AudioDeviceManager::wideToUtf8(v[i]);
    }
    return out;
}

std::vector<std::wstring> splitWList(const std::string& s) {
    std::vector<std::wstring> out;
    std::stringstream ss(s);
    std::string item;
    while (std::getline(ss, item, ';')) {
        if (!item.empty()) out.push_back(AudioDeviceManager::utf8ToWide(item));
    }
    return out;
}

void writeSceneProfile(std::ofstream& f, const std::string& pfx, const SceneProfile& s) {
    f << pfx << "engineMode=" << static_cast<int>(s.engineMode) << "\n";
    f << pfx << "roomProfile=" << static_cast<int>(s.roomProfile) << "\n";
    f << pfx << "latencyMode=" << static_cast<int>(s.latencyMode) << "\n";
    f << pfx << "stretchMaxDeg=" << s.stretchMaxDeg << "\n";
    f << pfx << "stretchCurve=" << s.stretchCurve << "\n";
    f << pfx << "ambienceAmount=" << s.ambienceAmount << "\n";
    f << pfx << "heightAmount=" << s.heightAmount << "\n";
    f << pfx << "leakCenter=" << s.leakCenter << "\n";
    f << pfx << "vocalDirectMix=" << s.vocalDirectMix << "\n";
    f << pfx << "diffuseAmbientSend=" << s.diffuseAmbientSend << "\n";
    f << pfx << "rearAirDb=" << s.rearAirDb << "\n";
    f << pfx << "bassBypassEnabled=" << (s.bassBypassEnabled ? 1 : 0) << "\n";
    f << pfx << "bassBypassHz=" << s.bassBypassHz << "\n";
    f << pfx << "earyLeakCenter=" << s.earyLeakCenter << "\n";
    f << pfx << "earyCrosstalk=" << s.earyCrosstalk << "\n";
    f << pfx << "earyRearBias=" << s.earyRearBias << "\n";
    f << pfx << "earyLfeCutoffHz=" << s.earyLfeCutoffHz << "\n";
    f << pfx << "earyLfeLevelDb=" << s.earyLfeLevelDb << "\n";
    f << pfx << "nativeLfeDryBypass=" << (s.nativeLfeDryBypass ? 1 : 0) << "\n";
    f << pfx << "nativeLfeGainDb=" << s.nativeLfeGainDb << "\n";
    f << pfx << "nativeSurroundTrimDb=" << s.nativeSurroundTrimDb << "\n";
    f << pfx << "levelerStrength=" << static_cast<int>(s.levelerStrength) << "\n";
    f << pfx << "eqEnabled=" << (s.eqEnabled ? 1 : 0) << "\n";
}

bool parseSceneField(SceneProfile& s, const std::string& field, const std::string& v) {
    auto asInt = [&]() { return std::atoi(v.c_str()); };
    auto asFlt = [&]() { return static_cast<float>(std::atof(v.c_str())); };

    if (field == "engineMode") {
        s.engineMode = static_cast<EngineMode>(std::clamp(asInt(), 0, 3));
#ifndef SPATIALSTAGE_INTERNAL_AB_BENCH
        if (s.engineMode == EngineMode::EaryRef) s.engineMode = EngineMode::WideStage71OBR;
#endif
        return true;
    }
    if (field == "roomProfile") { s.roomProfile = static_cast<RoomProfile>(std::clamp(asInt(), 0, 2)); return true; }
    if (field == "latencyMode") { s.latencyMode = static_cast<LatencyMode>(std::clamp(asInt(), 0, 2)); return true; }
    if (field == "stretchMaxDeg") { s.stretchMaxDeg = std::clamp(asFlt(), 30.0f, 135.0f); return true; }
    if (field == "stretchCurve") { s.stretchCurve = std::clamp(asFlt(), 0.40f, 1.50f); return true; }
    if (field == "ambienceAmount") { s.ambienceAmount = std::clamp(asFlt(), 0.0f, 1.5f); return true; }
    if (field == "heightAmount") { s.heightAmount = std::clamp(asFlt(), 0.0f, 1.0f); return true; }
    if (field == "leakCenter") { s.leakCenter = std::clamp(asFlt(), 0.0f, 1.5f); return true; }
    if (field == "vocalDirectMix") { s.vocalDirectMix = std::clamp(asFlt(), 0.0f, 1.0f); return true; }
    if (field == "diffuseAmbientSend") { s.diffuseAmbientSend = std::clamp(asFlt(), 0.0f, 1.0f); return true; }
    if (field == "rearAirDb") { s.rearAirDb = std::clamp(asFlt(), 0.0f, 1.5f); return true; }
    if (field == "bassBypassEnabled") { s.bassBypassEnabled = (asInt() != 0); return true; }
    if (field == "bassBypassHz") { s.bassBypassHz = std::clamp(asFlt(), 60.0f, 150.0f); return true; }
    if (field == "earyLeakCenter") { s.earyLeakCenter = std::clamp(asFlt(), 0.0f, 1.5f); return true; }
    if (field == "earyCrosstalk") { s.earyCrosstalk = std::clamp(asFlt(), 0.0f, 0.5f); return true; }
    if (field == "earyRearBias") { s.earyRearBias = std::clamp(asFlt(), 0.0f, 1.0f); return true; }
    if (field == "earyLfeCutoffHz") { s.earyLfeCutoffHz = std::clamp(asFlt(), 40.0f, 200.0f); return true; }
    if (field == "earyLfeLevelDb") { s.earyLfeLevelDb = std::clamp(asFlt(), -12.1f, 12.0f); return true; }
    if (field == "nativeLfeDryBypass") { s.nativeLfeDryBypass = (asInt() != 0); return true; }
    if (field == "nativeLfeGainDb") { s.nativeLfeGainDb = std::clamp(asFlt(), -6.0f, 6.0f); return true; }
    if (field == "nativeSurroundTrimDb") { s.nativeSurroundTrimDb = std::clamp(asFlt(), -3.0f, 6.0f); return true; }
    if (field == "levelerStrength") { s.levelerStrength = static_cast<LevelerStrength>(std::clamp(asInt(), 0, 3)); return true; }
    if (field == "eqEnabled") { s.eqEnabled = (asInt() != 0); return true; }
    return false;
}

}  // namespace

std::wstring ConfigStore::getConfigDir() {
    wchar_t* appData = nullptr;
    std::wstring dir;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &appData)) && appData) {
        dir = std::wstring(appData) + L"\\SpatialStage";
        CoTaskMemFree(appData);
    } else {
        dir = L".";
    }
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    return dir;
}

std::wstring ConfigStore::getConfigPath() {
    return getConfigDir() + L"\\config.ini";
}

const char* ConfigStore::sceneDisplayName(SceneSlot slot) noexcept {
    switch (slot) {
        case SceneSlot::Music:    return "音乐";
        case SceneSlot::Movie:    return "电影";
        case SceneSlot::Game:     return "游戏";
        case SceneSlot::Workshop: return "创意工坊";
        case SceneSlot::Custom:
        default:                  return "自定义";
    }
}

SceneSlot ConfigStore::legacyPresetToScene(PresetId preset) noexcept {
    switch (preset) {
        case PresetId::MusicWideStage:  return SceneSlot::Music;
        case PresetId::MovieLowLatency: return SceneSlot::Movie;
        case PresetId::Game71Precision: return SceneSlot::Game;
        case PresetId::MusicConcertHall:
        case PresetId::MusicFull360:
        case PresetId::Custom:
        default:                        return SceneSlot::Custom;
    }
}

SceneProfile ConfigStore::defaultSceneProfile(bool isGreen, SceneSlot slot) noexcept {
    SceneProfile s{};
    s.nativeLfeDryBypass = true;
    s.nativeLfeGainDb = 0.0f;
    s.nativeSurroundTrimDb = 0.0f;
    s.levelerStrength = LevelerStrength::Off;
    s.eqEnabled = false;

    switch (slot) {
        case SceneSlot::Music:
            // FP11.4 default Music scene (Constant-Power u^1.50 arc + 80 Hz stereo bass bypass)
            s.engineMode = EngineMode::WideStage3OA;
            s.roomProfile = RoomProfile::Ambient;
            s.latencyMode = LatencyMode::MusicBalanced;
            s.stretchMaxDeg = 135.0f;
            s.stretchCurve = 0.50f;
            s.ambienceAmount = 1.00f;
            s.heightAmount = 0.20f;
            s.leakCenter = 0.00f;
            s.vocalDirectMix = 0.00f;
            s.diffuseAmbientSend = 1.00f;
            s.rearAirDb = 0.00f;
            s.bassBypassEnabled = true;
            s.bassBypassHz = 80.0f;
            break;

        case SceneSlot::Movie:
            s.engineMode = EngineMode::WideStage3OA;
            s.roomProfile = RoomProfile::Ambient;
            s.latencyMode = LatencyMode::VideoLowLatency;
            s.stretchMaxDeg = 90.0f;
            s.stretchCurve = 0.50f;
            s.ambienceAmount = 0.95f;
            s.heightAmount = 0.25f;
            s.leakCenter = 0.00f;
            s.vocalDirectMix = isGreen ? 0.00f : 0.20f;
            s.diffuseAmbientSend = 0.95f;
            s.rearAirDb = 0.00f;
            s.bassBypassEnabled = true;
            s.bassBypassHz = 80.0f;
            break;

        case SceneSlot::Game:
            s.engineMode = EngineMode::WideStage3OA;
            s.roomProfile = RoomProfile::Direct;
            s.latencyMode = LatencyMode::VideoLowLatency;
            s.stretchMaxDeg = 90.0f;
            s.stretchCurve = 0.50f;
            s.ambienceAmount = 0.70f;
            s.heightAmount = 0.20f;
            s.leakCenter = 0.00f;
            s.vocalDirectMix = 0.00f;
            s.diffuseAmbientSend = 1.00f;
            s.rearAirDb = 0.00f;
            s.bassBypassEnabled = true;
            s.bassBypassHz = 80.0f;
            break;

        case SceneSlot::Workshop:
        case SceneSlot::Custom:
        default:
            s.engineMode = EngineMode::WideStage3OA;
            s.roomProfile = RoomProfile::Ambient;
            s.latencyMode = LatencyMode::MusicBalanced;
            s.stretchMaxDeg = 135.0f;
            s.stretchCurve = 0.50f;
            s.ambienceAmount = 1.00f;
            s.heightAmount = 0.20f;
            s.leakCenter = 0.00f;
            s.vocalDirectMix = 0.00f;
            s.diffuseAmbientSend = 1.00f;
            s.rearAirDb = 0.00f;
            s.bassBypassEnabled = true;
            s.bassBypassHz = 80.0f;
            break;
    }
    return s;
}

void ConfigStore::initDefaultScenes(AppConfig& cfg) noexcept {
    for (int i = 0; i < static_cast<int>(SceneSlot::Count); ++i) {
        const auto slot = static_cast<SceneSlot>(i);
        cfg.blueScenes[static_cast<size_t>(i)]  = defaultSceneProfile(false, slot);
        cfg.greenScenes[static_cast<size_t>(i)] = defaultSceneProfile(true, slot);
    }
}

void ConfigStore::applySceneProfile(SpatialParams& dst, const SceneProfile& src) noexcept {
    dst.engineMode = src.engineMode;
    dst.roomProfile = src.roomProfile;
    dst.latencyMode = src.latencyMode;
    dst.stretchMaxDeg = src.stretchMaxDeg;
    dst.stretchCurve = src.stretchCurve;
    dst.ambienceAmount = src.ambienceAmount;
    dst.heightAmount = src.heightAmount;
    dst.leakCenter = src.leakCenter;
    dst.vocalDirectMix = src.vocalDirectMix;
    dst.diffuseAmbientSend = src.diffuseAmbientSend;
    dst.rearAirDb = src.rearAirDb;
    dst.bassBypassEnabled = src.bassBypassEnabled;
    dst.bassBypassHz = src.bassBypassHz;
    dst.earyLeakCenter = src.earyLeakCenter;
    dst.earyCrosstalk = src.earyCrosstalk;
    dst.earyRearBias = src.earyRearBias;
    dst.earyLfeCutoffHz = src.earyLfeCutoffHz;
    dst.earyLfeLevelDb = src.earyLfeLevelDb;
    dst.nativeLfeDryBypass = src.nativeLfeDryBypass;
    dst.nativeLfeGainDb = src.nativeLfeGainDb;
    dst.nativeSurroundTrimDb = src.nativeSurroundTrimDb;
    dst.levelerStrength = src.levelerStrength;
    dst.eqEnabled = src.eqEnabled;
}

void ConfigStore::captureSceneProfile(SceneProfile& dst, const SpatialParams& src) noexcept {
    dst.engineMode = src.engineMode;
    dst.roomProfile = src.roomProfile;
    dst.latencyMode = src.latencyMode;
    dst.stretchMaxDeg = src.stretchMaxDeg;
    dst.stretchCurve = src.stretchCurve;
    dst.ambienceAmount = src.ambienceAmount;
    dst.heightAmount = src.heightAmount;
    dst.leakCenter = src.leakCenter;
    dst.vocalDirectMix = src.vocalDirectMix;
    dst.diffuseAmbientSend = src.diffuseAmbientSend;
    dst.rearAirDb = src.rearAirDb;
    dst.bassBypassEnabled = src.bassBypassEnabled;
    dst.bassBypassHz = src.bassBypassHz;
    dst.earyLeakCenter = src.earyLeakCenter;
    dst.earyCrosstalk = src.earyCrosstalk;
    dst.earyRearBias = src.earyRearBias;
    dst.earyLfeCutoffHz = src.earyLfeCutoffHz;
    dst.earyLfeLevelDb = src.earyLfeLevelDb;
    dst.nativeLfeDryBypass = src.nativeLfeDryBypass;
    dst.nativeLfeGainDb = src.nativeLfeGainDb;
    dst.nativeSurroundTrimDb = src.nativeSurroundTrimDb;
    dst.levelerStrength = src.levelerStrength;
    dst.eqEnabled = src.eqEnabled;
}

bool ConfigStore::isSceneAtDefault(bool isGreen, SceneSlot slot, const SceneProfile& cur) noexcept {
    const SceneProfile def = defaultSceneProfile(isGreen, slot);
    auto nearF = [](float a, float b, float eps) noexcept { return std::abs(a - b) <= eps; };

    if (slot == SceneSlot::Workshop) {
        return cur.roomProfile == def.roomProfile && cur.levelerStrength == def.levelerStrength;
    }

    if (cur.roomProfile != def.roomProfile) return false;
    if (cur.levelerStrength != def.levelerStrength) return false;
    if (cur.eqEnabled != def.eqEnabled) return false;
    if (!nearF(cur.vocalDirectMix, def.vocalDirectMix, 0.005f)) return false;

    if (isGreen) {
        if (cur.nativeLfeDryBypass != def.nativeLfeDryBypass) return false;
        if (!nearF(cur.nativeLfeGainDb, def.nativeLfeGainDb, 0.05f)) return false;
        if (!nearF(cur.nativeSurroundTrimDb, def.nativeSurroundTrimDb, 0.05f)) return false;
        return true;
    }

    // Blue (2.0 upmix) plane fields (hidden pruned knobs stretchCurve/heightAmount/rearAirDb omitted)
    if (cur.engineMode != def.engineMode) return false;
    if (cur.latencyMode != def.latencyMode) return false;
    if (!nearF(cur.stretchMaxDeg, def.stretchMaxDeg, 0.5f)) return false;
    if (!nearF(cur.ambienceAmount, def.ambienceAmount, 0.005f)) return false;
    if (!nearF(cur.leakCenter, def.leakCenter, 0.005f)) return false;
    if (!nearF(cur.diffuseAmbientSend, def.diffuseAmbientSend, 0.005f)) return false;
    if (cur.bassBypassEnabled != def.bassBypassEnabled) return false;
    if (!nearF(cur.bassBypassHz, def.bassBypassHz, 0.5f)) return false;
    return true;
}

void ConfigStore::applyPreset(PresetId preset, SpatialParams& p) {
    const bool keepEq = p.eqEnabled;
    const LevelerStrength keepLv = p.levelerStrength;
    const SceneSlot slot = legacyPresetToScene(preset);
    applySceneProfile(p, defaultSceneProfile(false, slot));
    p.eqEnabled = keepEq;
    p.levelerStrength = keepLv;
}

void ConfigStore::setSmokeTestMode(bool enable) noexcept {
    s_smokeTestMode.store(enable, std::memory_order_release);
}

bool ConfigStore::isSmokeTestMode() noexcept {
    return s_smokeTestMode.load(std::memory_order_acquire);
}

bool ConfigStore::save(const AppConfig& cfg) {
    if (isSmokeTestMode()) return true;
    return saveToPath(getConfigPath(), cfg);
}

bool ConfigStore::saveToPath(const std::wstring& path, const AppConfig& cfg) {
    std::ofstream f(path, std::ios::trunc);
    if (!f) return false;
    const auto& p = cfg.params;

    f << "dspTuningVersion=13\n";
    f << "activeBlueScene=" << static_cast<int>(cfg.activeBlueScene) << "\n";
    f << "activeGreenScene=" << static_cast<int>(cfg.activeGreenScene) << "\n";
    f << "spatialEnabled=" << (p.spatialEnabled ? 1 : 0) << "\n";
    f << "inputOverride=" << static_cast<int>(p.inputOverride) << "\n";
    f << "outputTarget=" << static_cast<int>(p.outputTarget) << "\n";

    // Global EQ curves & global output trims
    f << "useCustomPeq=" << (p.useCustomPeq ? 1 : 0) << "\n";
    f << "eqStrength=" << p.eqStrength << "\n";
    f << "bassShelfDb=" << p.bassShelfDb << "\n";
    f << "trebleShelfDb=" << p.trebleShelfDb << "\n";
    f << "eqUserPreampDb=" << (std::isfinite(p.eqUserPreampDb) ? std::clamp(p.eqUserPreampDb, -12.0f, 12.0f) : 0.0f) << "\n";
    for (int i = 0; i < kNumGraphicEqBands; ++i) {
        f << "geq" << i << "=" << p.graphicGainsDb[i] << "\n";
    }
    f << "userTrimDb=" << p.userTrimDb << "\n";
    f << "lfeTrimMinus10Db=" << (p.lfeTrimMinus10Db ? 1 : 0) << "\n";

    // Global hardware & UX preferences
    f << "preferredVirtualSinkId=" << AudioDeviceManager::wideToUtf8(cfg.preferredVirtualSinkId) << "\n";
    f << "preferredPhysicalOutputId=" << AudioDeviceManager::wideToUtf8(cfg.preferredPhysicalOutputId) << "\n";
    f << "customPeqPath=" << AudioDeviceManager::wideToUtf8(cfg.customPeqPath) << "\n";
    f << "hotkeyModifiers=" << cfg.hotkeyModifiers << "\n";
    f << "hotkeyVk=" << cfg.hotkeyVk << "\n";
    f << "osdEnabled=" << (cfg.osdEnabled ? 1 : 0) << "\n";
    f << "globalSpatialMode=" << (cfg.globalSpatialMode ? 1 : 0) << "\n";
    f << "closeToTray=" << (cfg.closeToTray ? 1 : 0) << "\n";
    f << "startMinimized=" << (cfg.startMinimized ? 1 : 0) << "\n";
    f << "launchAtLogin=" << (cfg.launchAtLogin ? 1 : 0) << "\n";
    f << "showAdvancedDrawer=" << (cfg.showAdvancedDrawer ? 1 : 0) << "\n";
    f << "showEqExpanded=" << (cfg.showEqExpanded ? 1 : 0) << "\n";
    f << "autoRouteApps=" << joinWList(cfg.autoRouteApps) << "\n";
    f << "gameProfiles71=" << joinWList(cfg.gameProfiles71) << "\n";

    // Spatial Workshop preferences (always backward-compatible with v11/v12 configs)
    f << "workshopEnabled=" << (p.workshopEnabled ? 1 : 0) << "\n";
    f << "workshopPresetIndex=" << cfg.workshopPresetIndex << "\n";
    f << "workshopShowCodeView=" << (cfg.workshopShowCodeView ? 1 : 0) << "\n";
    f << "workshopDevMode=" << (cfg.workshopDevMode ? 1 : 0) << "\n";
    {
        std::string safePrompt;
        safePrompt.reserve(cfg.workshopUserPrompt.size() + 16);
        for (char ch : cfg.workshopUserPrompt) {
            if (ch == '\r') continue;
            if (ch == '\\') { safePrompt += "\\\\"; }
            else if (ch == '\n') { safePrompt += "\\n"; }
            else { safePrompt.push_back(ch); }
        }
        f << "workshopUserPrompt=" << safePrompt << "\n";
    }
    f << "workshopHasSavedParams=" << (cfg.workshopHasSavedParams ? 1 : 0) << "\n";
    {
        std::string safeSig = cfg.workshopParamSig;
        for (char& ch : safeSig) {
            if (ch == '\r' || ch == '\n') ch = ' ';
        }
        f << "workshopParamSig=" << safeSig << "\n";
    }
    for (int i = 0; i < 8; ++i) {
        const float sv = cfg.workshopHasSavedParams ? cfg.workshopSavedParams[static_cast<size_t>(i)]
                                                    : p.workshopParams[static_cast<size_t>(i)];
        f << "wsParam" << i << "=" << (std::isfinite(sv) ? sv : 0.0f) << "\n";
    }
    for (int i = 0; i < 12; ++i) {
        const size_t k = static_cast<size_t>(i);
        const float dAz = std::isfinite(p.workshopOrbAzOffsetDeg[k]) ? p.workshopOrbAzOffsetDeg[k] : 0.0f;
        const float dEl = std::isfinite(p.workshopOrbElOffsetDeg[k]) ? p.workshopOrbElOffsetDeg[k] : 0.0f;
        const float gMul = std::isfinite(p.workshopOrbGainMul[k]) ? std::clamp(p.workshopOrbGainMul[k], 0.0f, 2.0f) : 1.0f;
        if (std::abs(dAz) >= 0.25f || std::abs(dEl) >= 0.25f || std::abs(gMul - 1.0f) >= 0.01f) {
            f << "wsOrb" << i << "=" << dAz << "," << dEl << "," << gMul << "\n";
        }
    }

    // Global Headphone Optimization (AutoEq) preferences & validated active/raw PEQ bands
    auto sanitizeLine = [](std::string s) {
        for (char& ch : s) {
            if (ch == '\r' || ch == '\n') ch = ' ';
        }
        return s;
    };
    f << "hpCalEqEnabled=" << (p.hpCalEqEnabled ? 1 : 0) << "\n";
    f << "hpCalOnlyWhenSpatialOn=" << (p.hpCalOnlyWhenSpatialOn ? 1 : 0) << "\n";
    f << "hpCalBypassInHomeTheater=" << (p.hpCalBypassInHomeTheater ? 1 : 0) << "\n";
    f << "hpCalEqStrength=" << std::clamp(p.hpCalEqStrength, 0.0f, 1.0f) << "\n";
    f << "hpCalOptStrength=" << std::clamp(cfg.hpCalOptStrength, 0.0f, 1.0f) << "\n";
    f << "hpCalTargetMode=" << std::clamp(cfg.hpCalTargetMode, 0, 2) << "\n";
    f << "hpCalProtectSpatialHf=" << (cfg.hpCalProtectSpatialHf ? 1 : 0) << "\n";
    f << "hpCalKeepSubBass=" << (cfg.hpCalKeepSubBass ? 1 : 0) << "\n";
    f << "hpCalManualModified=" << (cfg.hpCalManualModified ? 1 : 0) << "\n";
    f << "hpCalSelectedKey=" << sanitizeLine(cfg.hpCalSelectedKey) << "\n";
    f << "hpCalSelectedName=" << sanitizeLine(cfg.hpCalSelectedName) << "\n";
    f << "hpCalSelectedSource=" << sanitizeLine(cfg.hpCalSelectedSource) << "\n";
    f << "hpCalCustomMode=" << (cfg.hpCalCustomMode ? 1 : 0) << "\n";
    f << "hpCalCustomLabel=" << sanitizeLine(cfg.hpCalCustomLabel) << "\n";
    f << "hpCalPeqPreampDb=" << (std::isfinite(p.hpCalPeqPreampDb) ? p.hpCalPeqPreampDb : 0.0f) << "\n";
    f << "hpCalUserPreampDb=" << (std::isfinite(p.hpCalUserPreampDb) ? std::clamp(p.hpCalUserPreampDb, -12.0f, 12.0f) : 0.0f) << "\n";
    const int nHp = std::clamp(p.hpCalPeqCount, 0, kMaxCustomPeqBands);
    f << "hpCalPeqCount=" << nHp << "\n";
    for (int i = 0; i < nHp; ++i) {
        const auto& b = p.hpCalPeq[i];
        f << "hpCalBand" << i << "=" << (b.enabled ? 1 : 0) << "," << b.type << ","
          << b.freqHz << "," << b.gainDb << "," << b.q << "\n";
    }
    const int nBase = std::clamp(cfg.hpCalBaseCount, 0, kMaxCustomPeqBands);
    f << "hpCalBaseCount=" << nBase << "\n";
    for (int i = 0; i < nBase; ++i) {
        const auto& b = cfg.hpCalBaseBands[static_cast<size_t>(i)];
        f << "hpCalBaseBand" << i << "=" << (b.enabled ? 1 : 0) << "," << b.type << ","
          << b.freqHz << "," << b.gainDb << "," << b.q << "\n";
    }
    const int nRaw = std::clamp(cfg.hpCalCustomRawCount, 0, kMaxCustomPeqBands);
    f << "hpCalCustomRawPreampDb=" << (std::isfinite(cfg.hpCalCustomRawPreampDb) ? cfg.hpCalCustomRawPreampDb : 0.0f) << "\n";
    f << "hpCalCustomRawCount=" << nRaw << "\n";
    for (int i = 0; i < nRaw; ++i) {
        const auto& b = cfg.hpCalCustomRawPeq[static_cast<size_t>(i)];
        f << "hpCalRawBand" << i << "=" << (b.enabled ? 1 : 0) << "," << b.type << ","
          << b.freqHz << "," << b.gainDb << "," << b.q << "\n";
    }

    // Low-Latency Audio Bridge & Per-Game Auto-Preset preferences
    f << "bridgeLatencyProfile=" << static_cast<int>(cfg.bridgeLatencyProfile) << "\n";
    f << "gameAutoPresetEnabled=" << (cfg.gameAutoPresetEnabled ? 1 : 0) << "\n";
    const size_t nGameRules = std::min<size_t>(cfg.gamePresetRules.size(), 128u);
    f << "gameRuleCount=" << nGameRules << "\n";
    for (size_t i = 0; i < nGameRules; ++i) {
        const auto& r = cfg.gamePresetRules[i];
        const std::wstring cleanKey = game_preset_util::canonicalizeExeKey(r.exeKey);
        if (cleanKey.empty()) continue;
        f << "gameRule" << i << "=" << AudioDeviceManager::wideToUtf8(cleanKey) << "|"
          << static_cast<int>(r.mode) << "|"
          << static_cast<int>(r.bridgeLatencyPref) << "|"
          << (r.autoRoute71 ? 1 : 0) << "\n";
    }

    // 8 Parallel Scene Slots (4 Blue 2.0 + 4 Green 5.1/7.1)
    for (int i = 0; i < static_cast<int>(SceneSlot::Count); ++i) {
        writeSceneProfile(f, "b" + std::to_string(i) + "_", cfg.blueScenes[static_cast<size_t>(i)]);
        writeSceneProfile(f, "g" + std::to_string(i) + "_", cfg.greenScenes[static_cast<size_t>(i)]);
    }
    return true;
}

bool ConfigStore::load(AppConfig& cfg, bool persistMigration) {
    if (isSmokeTestMode()) {
        // Pure in-memory factory defaults: never read user config.ini, custom PEQ files, or HKCU Run!
        cfg = AppConfig{};
        initDefaultScenes(cfg);
        cfg.activeBlueScene = SceneSlot::Music;
        cfg.activeGreenScene = SceneSlot::Game;
        applySceneProfile(cfg.params, cfg.blueScenes[static_cast<size_t>(cfg.activeBlueScene)]);
        cfg.params.workshopEnabled = (cfg.activeBlueScene == SceneSlot::Workshop);
        return false;
    }
    return loadFromPath(getConfigPath(), cfg, persistMigration);
}

bool ConfigStore::loadFromPath(const std::wstring& path, AppConfig& cfg, bool persistMigration) {
    initDefaultScenes(cfg);
    cfg.activeBlueScene = SceneSlot::Music;
    cfg.activeGreenScene = SceneSlot::Game;

    std::ifstream f(path);
    if (!f) {
        applySceneProfile(cfg.params, cfg.blueScenes[static_cast<size_t>(cfg.activeBlueScene)]);
        cfg.params.workshopEnabled = (cfg.activeBlueScene == SceneSlot::Workshop);
        cfg.launchAtLogin = isLaunchAtLoginEnabled();
        return false;
    }

    std::string line;
    auto& p = cfg.params;
    int dspTuningVersion = 1;

    // Separate temporaries for legacy v<=8 migration so v9 slot fields are never clobbered!
    PresetId legacyPreset = PresetId::MusicWideStage;
    SceneProfile legacyActive = defaultSceneProfile(false, SceneSlot::Music);
    SceneProfile legacyCustom = defaultSceneProfile(false, SceneSlot::Custom);
    bool legacyHasCustom = false;

    while (std::getline(f, line)) {
        // Strip trailing CR so Notepad-edited CRLF config.ini files never corrupt string values
        while (!line.empty() && line.back() == '\r') line.pop_back();
        const size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        const std::string k = line.substr(0, eq);
        const std::string v = line.substr(eq + 1);
        auto asInt = [&]() { return std::atoi(v.c_str()); };
        auto asFlt = [&]() { return static_cast<float>(std::atof(v.c_str())); };
        auto parseBandCsv = [](const std::string& csv, PeqBandSpec& dst) -> bool {
            int en = 0, ty = 0;
            float fc = 0.0f, gn = 0.0f, qv = 0.0f;
            if (std::sscanf(csv.c_str(), "%d,%d,%f,%f,%f", &en, &ty, &fc, &gn, &qv) != 5) return false;
            if (!std::isfinite(fc) || !std::isfinite(gn) || !std::isfinite(qv)) return false;
            if (fc < 10.0f || fc > 24000.0f || qv < 0.1f || qv > 25.0f || gn < -30.0f || gn > 30.0f) return false;
            dst.enabled = (en != 0);
            dst.type = std::clamp(ty, 0, 2);
            dst.freqHz = fc;
            dst.gainDb = gn;
            dst.q = qv;
            return true;
        };

        if (k == "dspTuningVersion") dspTuningVersion = asInt();
        else if (k == "activeBlueScene") cfg.activeBlueScene = static_cast<SceneSlot>(std::clamp(asInt(), 0, static_cast<int>(SceneSlot::Count) - 1));
        else if (k == "activeGreenScene") cfg.activeGreenScene = static_cast<SceneSlot>(std::clamp(asInt(), 0, static_cast<int>(SceneSlot::Count) - 1));
        else if (k == "activePreset") legacyPreset = static_cast<PresetId>(std::clamp(asInt(), 0, 5));
        else if (k == "spatialEnabled") p.spatialEnabled = (asInt() != 0);
        else if (k == "inputOverride") p.inputOverride = static_cast<InputOverride>(std::clamp(asInt(), 0, 2));
        else if (k == "outputTarget") p.outputTarget = static_cast<OutputTarget>(std::clamp(asInt(), 0, 2));
        else if (k == "useCustomPeq") p.useCustomPeq = (asInt() != 0);
        else if (k == "eqStrength") p.eqStrength = std::clamp(asFlt(), 0.0f, 1.0f);
        else if (k == "bassShelfDb") p.bassShelfDb = std::clamp(asFlt(), -6.0f, 6.0f);
        else if (k == "trebleShelfDb") p.trebleShelfDb = std::clamp(asFlt(), -6.0f, 6.0f);
        else if (k == "eqUserPreampDb") {
            const float pre = asFlt();
            if (std::isfinite(pre)) p.eqUserPreampDb = std::clamp(pre, -12.0f, 12.0f);
        }
        else if (k == "userTrimDb") p.userTrimDb = std::clamp(asFlt(), -12.0f, 6.0f);
        else if (k == "lfeTrimMinus10Db") p.lfeTrimMinus10Db = (asInt() != 0);
        else if (k.rfind("geq", 0) == 0 && k.size() == 4) {
            int idx = k[3] - '0';
            if (idx >= 0 && idx < kNumGraphicEqBands) p.graphicGainsDb[idx] = std::clamp(asFlt(), -12.0f, 12.0f);
        }
        else if (k == "preferredVirtualSinkId") cfg.preferredVirtualSinkId = AudioDeviceManager::utf8ToWide(v);
        else if (k == "preferredPhysicalOutputId") cfg.preferredPhysicalOutputId = AudioDeviceManager::utf8ToWide(v);
        else if (k == "customPeqPath") cfg.customPeqPath = AudioDeviceManager::utf8ToWide(v);
        else if (k == "hotkeyModifiers") cfg.hotkeyModifiers = static_cast<uint32_t>(asInt());
        else if (k == "hotkeyVk") cfg.hotkeyVk = static_cast<uint32_t>(asInt());
        else if (k == "osdEnabled") cfg.osdEnabled = (asInt() != 0);
        else if (k == "globalSpatialMode") cfg.globalSpatialMode = (asInt() != 0);
        else if (k == "closeToTray") cfg.closeToTray = (asInt() != 0);
        else if (k == "startMinimized") cfg.startMinimized = (asInt() != 0);
        else if (k == "launchAtLogin") cfg.launchAtLogin = (asInt() != 0);
        else if (k == "showAdvancedDrawer") cfg.showAdvancedDrawer = (asInt() != 0);
        else if (k == "showEqExpanded") cfg.showEqExpanded = (asInt() != 0);
        else if (k == "autoRouteApps") cfg.autoRouteApps = splitWList(v);
        else if (k == "gameProfiles71") cfg.gameProfiles71 = splitWList(v);
        else if (k == "workshopEnabled") p.workshopEnabled = (asInt() != 0);
        else if (k == "workshopPresetIndex") cfg.workshopPresetIndex = std::clamp(asInt(), -1, 256);
        else if (k == "workshopShowCodeView") cfg.workshopShowCodeView = (asInt() != 0);
        else if (k == "workshopDevMode") cfg.workshopDevMode = (asInt() != 0);
        else if (k == "workshopUserPrompt") {
            std::string decoded;
            decoded.reserve(v.size());
            for (size_t i = 0; i < v.size(); ++i) {
                if (v[i] == '\\' && i + 1 < v.size()) {
                    if (v[i + 1] == 'n') { decoded.push_back('\n'); ++i; continue; }
                    if (v[i + 1] == '\\') { decoded.push_back('\\'); ++i; continue; }
                }
                decoded.push_back(v[i]);
            }
            cfg.workshopUserPrompt = std::move(decoded);
        }
        else if (k == "workshopHasSavedParams") cfg.workshopHasSavedParams = (asInt() != 0);
        else if (k == "workshopParamSig") cfg.workshopParamSig = v;
        else if (k.rfind("wsParam", 0) == 0 && k.size() == 8 && k[7] >= '0' && k[7] <= '7') {
            const size_t idx = static_cast<size_t>(k[7] - '0');
            const float val = asFlt();
            if (std::isfinite(val)) {
                p.workshopParams[idx] = val;
                cfg.workshopSavedParams[idx] = val;
            }
        }
        else if (k.rfind("wsOrb", 0) == 0 && k.size() >= 6 && k.size() <= 7) {
            const int idx = std::atoi(k.c_str() + 5);
            if (idx >= 0 && idx < 12) {
                float dAz = 0.0f, dEl = 0.0f, gMul = 1.0f;
                if (std::sscanf(v.c_str(), "%f,%f,%f", &dAz, &dEl, &gMul) == 3 &&
                    std::isfinite(dAz) && std::isfinite(dEl) && std::isfinite(gMul)) {
                    const size_t u = static_cast<size_t>(idx);
                    p.workshopOrbAzOffsetDeg[u] = std::remainder(dAz, 360.0f);
                    p.workshopOrbElOffsetDeg[u] = std::clamp(dEl, -180.0f, 180.0f);
                    p.workshopOrbGainMul[u]     = std::clamp(gMul, 0.0f, 2.0f);
                }
            }
        }
        else if (k == "hpCalEqEnabled") p.hpCalEqEnabled = (asInt() != 0);
        else if (k == "hpCalOnlyWhenSpatialOn") p.hpCalOnlyWhenSpatialOn = (asInt() != 0);
        else if (k == "hpCalBypassInHomeTheater") p.hpCalBypassInHomeTheater = (asInt() != 0);
        else if (k == "hpCalEqStrength") {
            const float s = asFlt();
            if (std::isfinite(s)) p.hpCalEqStrength = std::clamp(s, 0.0f, 1.0f);
        }
        else if (k == "hpCalOptStrength") {
            const float s = asFlt();
            if (std::isfinite(s)) cfg.hpCalOptStrength = std::clamp(s, 0.0f, 1.0f);
        }
        else if (k == "hpCalTargetMode") cfg.hpCalTargetMode = std::clamp(asInt(), 0, 2);
        else if (k == "hpCalProtectSpatialHf") cfg.hpCalProtectSpatialHf = (asInt() != 0);
        else if (k == "hpCalKeepSubBass") cfg.hpCalKeepSubBass = (asInt() != 0);
        else if (k == "hpCalManualModified") cfg.hpCalManualModified = (asInt() != 0);
        else if (k == "hpCalSelectedKey") cfg.hpCalSelectedKey = v;
        else if (k == "hpCalSelectedName") cfg.hpCalSelectedName = v;
        else if (k == "hpCalSelectedSource") cfg.hpCalSelectedSource = v;
        else if (k == "hpCalCustomMode") cfg.hpCalCustomMode = (asInt() != 0);
        else if (k == "hpCalCustomLabel") cfg.hpCalCustomLabel = v;
        else if (k == "hpCalPeqPreampDb") {
            const float pre = asFlt();
            if (std::isfinite(pre)) p.hpCalPeqPreampDb = std::clamp(pre, -24.0f, 0.0f);
        }
        else if (k == "hpCalUserPreampDb") {
            const float pre = asFlt();
            if (std::isfinite(pre)) p.hpCalUserPreampDb = std::clamp(pre, -12.0f, 12.0f);
        }
        else if (k == "hpCalPeqCount") p.hpCalPeqCount = std::clamp(asInt(), 0, kMaxCustomPeqBands);
        else if (k.rfind("hpCalBand", 0) == 0) {
            const int idx = std::atoi(k.c_str() + 9);
            if (idx >= 0 && idx < kMaxCustomPeqBands) parseBandCsv(v, p.hpCalPeq[idx]);
        }
        else if (k == "hpCalBaseCount") cfg.hpCalBaseCount = std::clamp(asInt(), 0, kMaxCustomPeqBands);
        else if (k.rfind("hpCalBaseBand", 0) == 0) {
            const int idx = std::atoi(k.c_str() + 13);
            if (idx >= 0 && idx < kMaxCustomPeqBands) parseBandCsv(v, cfg.hpCalBaseBands[static_cast<size_t>(idx)]);
        }
        else if (k == "hpCalCustomRawPreampDb") {
            const float pre = asFlt();
            if (std::isfinite(pre)) cfg.hpCalCustomRawPreampDb = std::clamp(pre, -24.0f, 0.0f);
        }
        else if (k == "hpCalCustomRawCount") cfg.hpCalCustomRawCount = std::clamp(asInt(), 0, kMaxCustomPeqBands);
        else if (k.rfind("hpCalRawBand", 0) == 0) {
            const int idx = std::atoi(k.c_str() + 12);
            if (idx >= 0 && idx < kMaxCustomPeqBands) parseBandCsv(v, cfg.hpCalCustomRawPeq[static_cast<size_t>(idx)]);
        }
        else if (k == "bridgeLatencyProfile") {
            cfg.bridgeLatencyProfile = static_cast<BridgeLatencyProfile>(
                std::clamp(asInt(), 0, static_cast<int>(BridgeLatencyProfile::Count) - 1));
        }
        else if (k == "gameAutoPresetEnabled") {
            cfg.gameAutoPresetEnabled = (asInt() != 0);
        }
        else if (k.rfind("gameRule", 0) == 0 && k != "gameRuleCount") {
            const size_t p1 = v.find('|');
            if (p1 != std::string::npos) {
                const std::wstring exeKey = game_preset_util::canonicalizeExeKey(
                    AudioDeviceManager::utf8ToWide(v.substr(0, p1)));
                int m = 0, lp = 0, ar = 0;
                if (!exeKey.empty() && std::sscanf(v.c_str() + p1 + 1, "%d|%d|%d", &m, &lp, &ar) == 3) {
                    GamePresetRule rule{};
                    rule.exeKey = exeKey;
                    rule.mode = static_cast<GamePresetMode>(std::clamp(m, 0, 4));
                    rule.bridgeLatencyPref = static_cast<GameBridgeLatencyPref>(std::clamp(lp, 0, 3));
                    rule.autoRoute71 = (ar != 0);
                    auto it = std::find_if(cfg.gamePresetRules.begin(), cfg.gamePresetRules.end(),
                                           [&](const GamePresetRule& x) { return x.exeKey == exeKey; });
                    if (it != cfg.gamePresetRules.end()) *it = std::move(rule);
                    else if (cfg.gamePresetRules.size() < 128u) cfg.gamePresetRules.push_back(std::move(rule));
                }
            }
        }
        else if (k.size() > 3 && (k[0] == 'b' || k[0] == 'g') &&
                 k[1] >= '0' && k[1] < static_cast<char>('0' + static_cast<int>(SceneSlot::Count)) && k[2] == '_') {
            const size_t slotIdx = static_cast<size_t>(k[1] - '0');
            SceneProfile& dst = (k[0] == 'b') ? cfg.blueScenes[slotIdx] : cfg.greenScenes[slotIdx];
            parseSceneField(dst, k.substr(3), v);
        } else if (k == "custom_saved") {
            legacyHasCustom = (asInt() != 0);
        } else if (k.rfind("custom_", 0) == 0) {
            parseSceneField(legacyCustom, k.substr(7), v);
        } else {
            parseSceneField(legacyActive, k, v);
        }
    }

    // Seamless single-pass migration: v<=8 -> v9 (8-slot Blue/Green) -> v10 (FP11.4 Phase C defaults)
    bool migrated = false;
    if (dspTuningVersion < 9) {
        if (dspTuningVersion < 8) {
            if (dspTuningVersion < 7) {
                if (dspTuningVersion < 6) {
                    legacyActive.stretchCurve = 0.90f;
                    legacyActive.ambienceAmount = 1.00f;
                    legacyActive.leakCenter = 0.00f;
                    legacyActive.vocalDirectMix = 0.00f;
                    legacyActive.diffuseAmbientSend = 1.00f;
                    legacyActive.heightAmount = 0.20f;
                    legacyActive.rearAirDb = 0.00f;
                    if (dspTuningVersion < 2) legacyActive.engineMode = EngineMode::WideStage3OA;
                }
                if (legacyPreset != PresetId::MovieLowLatency &&
                    std::abs(legacyActive.stretchMaxDeg - 90.0f) < 1.0f) {
                    legacyActive.stretchMaxDeg = 135.0f;
                }
            }
            if (legacyPreset == PresetId::MovieLowLatency &&
                std::abs(legacyActive.stretchMaxDeg - 125.0f) < 1.0f) {
                legacyActive.stretchMaxDeg = 90.0f;
            }
        }

        // Pre-v9 MovieLowLatency defaulted to Light leveler; clear that legacy factory default so all scenes start Off
        if (legacyPreset == PresetId::MovieLowLatency &&
            legacyActive.levelerStrength == LevelerStrength::Light) {
            legacyActive.levelerStrength = LevelerStrength::Off;
        }

        cfg.activeBlueScene = legacyPresetToScene(legacyPreset);
        cfg.activeGreenScene = SceneSlot::Game;
        cfg.blueScenes[static_cast<size_t>(cfg.activeBlueScene)] = legacyActive;
        if (legacyHasCustom && cfg.activeBlueScene != SceneSlot::Custom) {
            legacyCustom.levelerStrength = legacyActive.levelerStrength;
            legacyCustom.eqEnabled = legacyActive.eqEnabled;
            cfg.blueScenes[static_cast<size_t>(SceneSlot::Custom)] = legacyCustom;
        }
        migrated = true;
    }

    if (dspTuningVersion < 10) {
        // Migrate ONLY untouched v9 factory defaults across all 8 Blue/Green slots:
        //  - stretchCurve: Game old default 0.95 (or v<=5 0.90) -> 0.50; Music/Movie/Custom old default 0.90 -> 0.50
        //  - bassBypassHz: old default 100.0 -> 80.0
        auto migrateSlotV10 = [](bool isGreen, SceneSlot slot, SceneProfile& s) {
            const SceneProfile def = defaultSceneProfile(isGreen, slot);
            const bool isOldCurve = (slot == SceneSlot::Game)
                ? (std::abs(s.stretchCurve - 0.95f) < 0.01f || std::abs(s.stretchCurve - 0.90f) < 0.01f)
                : (std::abs(s.stretchCurve - 0.90f) < 0.01f);
            if (isOldCurve) s.stretchCurve = def.stretchCurve;
            if (std::abs(s.bassBypassHz - 100.0f) < 0.5f) s.bassBypassHz = def.bassBypassHz;
        };
        for (int i = 0; i < static_cast<int>(SceneSlot::Count); ++i) {
            const auto slot = static_cast<SceneSlot>(i);
            migrateSlotV10(false, slot, cfg.blueScenes[static_cast<size_t>(i)]);
            migrateSlotV10(true,  slot, cfg.greenScenes[static_cast<size_t>(i)]);
        }
        migrated = true;
    }

    if (dspTuningVersion < 11) {
        // v11: Restore pruned UI fields (stretchCurve/heightAmount/rearAirDb) to exact per-slot defaults
        // and migrate untouched Game-Blue vocalDirectMix (0.15 -> 0.00, which was a no-op in Direct room).
        auto migrateSlotV11 = [](bool isGreen, SceneSlot slot, SceneProfile& s) {
            const SceneProfile def = defaultSceneProfile(isGreen, slot);
            s.stretchCurve = def.stretchCurve;
            s.heightAmount = def.heightAmount;
            s.rearAirDb    = def.rearAirDb;
            if (!isGreen && slot == SceneSlot::Game && std::abs(s.vocalDirectMix - 0.15f) < 0.01f) {
                s.vocalDirectMix = def.vocalDirectMix;
            }
        };
        for (int i = 0; i < static_cast<int>(SceneSlot::Count); ++i) {
            const auto slot = static_cast<SceneSlot>(i);
            migrateSlotV11(false, slot, cfg.blueScenes[static_cast<size_t>(i)]);
            migrateSlotV11(true,  slot, cfg.greenScenes[static_cast<size_t>(i)]);
        }
        migrated = true;
    }

    // Reload legacy custom PEQ file BEFORE v12 migration so v11 custom PEQ users migrate losslessly!
    if (!cfg.customPeqPath.empty() && dspTuningVersion < 12) {
        std::error_code ec;
        if (std::filesystem::is_regular_file(cfg.customPeqPath, ec) &&
            std::filesystem::file_size(cfg.customPeqPath, ec) <= 262144u && !ec) {
            std::ifstream pf(cfg.customPeqPath);
            if (pf) {
                std::stringstream ss;
                ss << pf.rdbuf();
                EqBank::parseAutoEqText(ss.str(), p);
            }
        }
    }

    if (dspTuningVersion < 12) {
        // v12: Unified Single-EQ migration (WYSIWYG Pro-Q nodes in hpCalPeq[] with hpCalEqStrength=1.0,
        //      headphone optimization strength preserved in hpCalOptStrength + hpCalBaseBands, zero ghost legacy EQ!)
        const bool hpBound = !cfg.hpCalSelectedKey.empty() || cfg.hpCalCustomMode;
        bool anySceneEqOn = false;
        for (int i = 0; i < static_cast<int>(SceneSlot::Count); ++i) {
            if (cfg.blueScenes[static_cast<size_t>(i)].eqEnabled ||
                cfg.greenScenes[static_cast<size_t>(i)].eqEnabled) {
                anySceneEqOn = true;
            }
        }
        const bool activeBlueEqOn = cfg.blueScenes[static_cast<size_t>(cfg.activeBlueScene)].eqEnabled;

        if (hpBound) {
            const float oldStr = std::clamp(p.hpCalEqStrength, 0.0f, 1.0f);
            cfg.hpCalOptStrength = oldStr;
            const int n = std::clamp(p.hpCalPeqCount, 0, kMaxCustomPeqBands);
            cfg.hpCalBaseCount = n;
            for (int i = 0; i < n; ++i) {
                cfg.hpCalBaseBands[static_cast<size_t>(i)] = p.hpCalPeq[i];
                p.hpCalPeq[i].gainDb = std::clamp(p.hpCalPeq[i].gainDb * oldStr, -18.0f, 18.0f);
            }
            p.hpCalEqStrength = 1.0f;
            p.hpCalBypassInHomeTheater = true;
        } else {
            bool hasLegacyGeq = (std::abs(p.bassShelfDb) > 0.05f || std::abs(p.trebleShelfDb) > 0.05f ||
                                 std::abs(p.eqUserPreampDb) > 0.05f);
            for (float g : p.graphicGainsDb) {
                if (std::abs(g) > 0.05f) { hasLegacyGeq = true; break; }
            }
            const bool hasLegacyCustom = p.useCustomPeq && (p.customPeqCount > 0);
            if (anySceneEqOn || hasLegacyGeq || hasLegacyCustom) {
                const float legStr = std::clamp(p.eqStrength, 0.0f, 1.0f);
                int outCnt = 0;
                if (hasLegacyCustom) {
                    const int cn = std::clamp(p.customPeqCount, 0, kMaxCustomPeqBands);
                    for (int i = 0; i < cn && outCnt < kMaxCustomPeqBands; ++i) {
                        PeqBandSpec b = p.customPeq[i];
                        b.gainDb = std::clamp(b.gainDb * legStr, -18.0f, 18.0f);
                        p.hpCalPeq[outCnt++] = b;
                    }
                } else {
                    for (int i = 0; i < kNumGraphicEqBands && outCnt < kMaxCustomPeqBands; ++i) {
                        PeqBandSpec b{};
                        b.enabled = true;
                        b.type = 0;
                        b.freqHz = kGraphicEqFreqs[i];
                        b.gainDb = std::clamp(p.graphicGainsDb[i] * legStr, -12.0f, 12.0f);
                        b.q = 1.41f;
                        p.hpCalPeq[outCnt++] = b;
                    }
                }
                if (std::abs(p.bassShelfDb * legStr) > 0.05f && outCnt < kMaxCustomPeqBands) {
                    p.hpCalPeq[outCnt++] = { true, 1, 105.0f, std::clamp(p.bassShelfDb * legStr, -12.0f, 12.0f), 0.707f };
                }
                if (std::abs(p.trebleShelfDb * legStr) > 0.05f && outCnt < kMaxCustomPeqBands) {
                    p.hpCalPeq[outCnt++] = { true, 2, 5000.0f, std::clamp(p.trebleShelfDb * legStr, -12.0f, 12.0f), 0.707f };
                }
                p.hpCalPeqCount = outCnt;
                p.hpCalUserPreampDb = std::clamp(p.eqUserPreampDb, -12.0f, 12.0f);
                p.hpCalEqEnabled = activeBlueEqOn;
            }
            p.hpCalEqStrength = 1.0f;
            cfg.hpCalOptStrength = 0.65f;
            p.hpCalBypassInHomeTheater = false;
        }

        // Scrub legacy Stage-3 EQ toggles across all 8 scene slots -> zero ghost double-EQ!
        for (int i = 0; i < static_cast<int>(SceneSlot::Count); ++i) {
            cfg.blueScenes[static_cast<size_t>(i)].eqEnabled = false;
            cfg.greenScenes[static_cast<size_t>(i)].eqEnabled = false;
        }
        p.eqEnabled = false;
        p.useCustomPeq = false;
        p.bassShelfDb = 0.0f;
        p.trebleShelfDb = 0.0f;
        p.eqStrength = 1.0f;
        p.eqUserPreampDb = 0.0f;
        for (float& g : p.graphicGainsDb) g = 0.0f;
        migrated = true;
    }

    if (dspTuningVersion < 13) {
        // v13: Spatial Workshop promoted to peer 5th SceneSlot (migrate legacy workshopEnabled=1 once!)
        if (p.workshopEnabled) {
            cfg.activeBlueScene = SceneSlot::Workshop;
        }
        migrated = true;
    }

    if (migrated && persistMigration) {
        saveToPath(path, cfg);
    }

    // ALWAYS boot into Blue plane (bridge hasn't detected native 5.1/7.1 yet; tickPeriodic switches
    // to greenScenes within ~150ms if a 5.1/7.1 source is live!).
    applySceneProfile(cfg.params, cfg.blueScenes[static_cast<size_t>(cfg.activeBlueScene)]);
    cfg.params.workshopEnabled = (cfg.activeBlueScene == SceneSlot::Workshop);

    // Enforce safe invariant: never show an active empty headphone calibration pill on boot
    int validHpBands = 0;
    for (int i = 0; i < std::clamp(p.hpCalPeqCount, 0, kMaxCustomPeqBands); ++i) {
        const auto& b = p.hpCalPeq[i];
        if (b.enabled && std::isfinite(b.freqHz) && b.freqHz >= 10.0f && std::isfinite(b.q) && b.q >= 0.1f) {
            ++validHpBands;
        }
    }
    if (validHpBands == 0 && std::abs(p.hpCalUserPreampDb) <= 0.01f &&
        cfg.hpCalSelectedKey.empty() && !cfg.hpCalCustomMode) {
        p.hpCalEqEnabled = false;
        p.hpCalPeqCount = 0;
    }
    cfg.launchAtLogin = isLaunchAtLoginEnabled();
    return true;
}

bool ConfigStore::setLaunchAtLogin(bool enable) {
    if (isSmokeTestMode()) return true;
    HKEY hKey = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER,
                      L"Software\\Microsoft\\Windows\\CurrentVersion\\Run",
                      0, KEY_SET_VALUE, &hKey) != ERROR_SUCCESS) {
        return false;
    }
    bool ok = false;
    if (enable) {
        wchar_t exePath[MAX_PATH] = {};
        if (GetModuleFileNameW(nullptr, exePath, MAX_PATH) > 0) {
            std::wstring val = L"\"" + std::wstring(exePath) + L"\" --minimized";
            ok = (RegSetValueExW(hKey, L"SpatialStage", 0, REG_SZ,
                                 reinterpret_cast<const BYTE*>(val.c_str()),
                                 static_cast<DWORD>((val.size() + 1) * sizeof(wchar_t))) == ERROR_SUCCESS);
        }
    } else {
        LSTATUS st = RegDeleteValueW(hKey, L"SpatialStage");
        ok = (st == ERROR_SUCCESS || st == ERROR_FILE_NOT_FOUND);
    }
    RegCloseKey(hKey);
    return ok;
}

bool ConfigStore::isLaunchAtLoginEnabled() {
    HKEY hKey = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER,
                      L"Software\\Microsoft\\Windows\\CurrentVersion\\Run",
                      0, KEY_READ, &hKey) != ERROR_SUCCESS) {
        return false;
    }
    DWORD type = 0, sz = 0;
    const bool exists = (RegQueryValueExW(hKey, L"SpatialStage", nullptr, &type, nullptr, &sz) == ERROR_SUCCESS);
    RegCloseKey(hKey);
    return exists;
}

}  // namespace spatial
