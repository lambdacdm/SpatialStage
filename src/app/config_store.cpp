#include "app/config_store.h"

#include <windows.h>
#include <shlobj.h>

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>

#include "audio/audio_device.h"
#include "dsp/eq_bank.h"

namespace spatial {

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

const char* ConfigStore::presetDisplayName(PresetId preset) {
    switch (preset) {
        case PresetId::MusicWideStage:   return "音乐";
        case PresetId::MovieLowLatency:  return "电影";
        case PresetId::Game71Precision:  return "游戏";
        case PresetId::MusicConcertHall:
        case PresetId::MusicFull360:
        case PresetId::Custom:
        default:                         return "自定义";
    }
}

void ConfigStore::copySoundstagePresetFields(SpatialParams& dst, const SpatialParams& src) noexcept {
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
}

void ConfigStore::applyPreset(PresetId preset, SpatialParams& p) {
    // Preserve independent tools & global settings (EQ, Volume Leveler, output target, trim, bypass)
    const bool keepEq = p.eqEnabled;
    const bool keepCustomPeq = p.useCustomPeq;
    const float keepEqStr = p.eqStrength;
    const float keepBass = p.bassShelfDb;
    const float keepTreble = p.trebleShelfDb;
    const LevelerStrength keepLeveler = p.levelerStrength;
    const OutputTarget keepTarget = p.outputTarget;
    const bool keepLfe = p.lfeTrimMinus10Db;
    const float keepTrim = p.userTrimDb;

    switch (preset) {
        case PresetId::MusicWideStage:
            p.engineMode = EngineMode::WideStage3OA;
            p.roomProfile = RoomProfile::Ambient;
            p.latencyMode = LatencyMode::MusicBalanced;
            p.stretchMaxDeg = 135.0f;
            p.stretchCurve = 0.90f;
            p.ambienceAmount = 1.00f;
            p.heightAmount = 0.20f;
            p.leakCenter = 0.00f;
            p.vocalDirectMix = 0.00f;
            p.diffuseAmbientSend = 1.00f;
            p.rearAirDb = 0.00f;
            p.bassBypassEnabled = true;
            p.bassBypassHz = 100.0f;
            break;

        case PresetId::MusicConcertHall:
            p.engineMode = EngineMode::WideStage3OA;
            p.roomProfile = RoomProfile::Ambient;
            p.latencyMode = LatencyMode::MusicHighRes;
            p.stretchMaxDeg = 45.0f;
            p.stretchCurve = 1.05f;
            p.ambienceAmount = 1.00f;
            p.heightAmount = 0.20f;
            p.leakCenter = 0.15f;
            p.vocalDirectMix = 0.00f;
            p.diffuseAmbientSend = 1.00f;
            p.rearAirDb = 0.00f;
            p.bassBypassEnabled = true;
            p.bassBypassHz = 100.0f;
            break;

        case PresetId::MusicFull360:
            p.engineMode = EngineMode::WideStage3OA;
            p.roomProfile = RoomProfile::Ambient;
            p.latencyMode = LatencyMode::MusicBalanced;
            p.stretchMaxDeg = 135.0f;
            p.stretchCurve = 0.88f;
            p.ambienceAmount = 1.40f;
            p.heightAmount = 0.20f;
            p.leakCenter = 0.00f;
            p.vocalDirectMix = 0.00f;
            p.diffuseAmbientSend = 1.00f;
            p.rearAirDb = 0.00f;
            p.bassBypassEnabled = true;
            p.bassBypassHz = 100.0f;
            break;

        case PresetId::MovieLowLatency:
            p.engineMode = EngineMode::WideStage3OA;
            p.roomProfile = RoomProfile::Ambient;
            p.latencyMode = LatencyMode::VideoLowLatency;
            p.stretchMaxDeg = 90.0f;
            p.stretchCurve = 0.90f;
            p.ambienceAmount = 0.95f;
            p.heightAmount = 0.25f;
            p.leakCenter = 0.00f;
            p.vocalDirectMix = 0.20f;
            p.diffuseAmbientSend = 0.95f;
            p.rearAirDb = 0.00f;
            p.bassBypassEnabled = true;
            p.bassBypassHz = 100.0f;
            break;

        case PresetId::Game71Precision:
            p.engineMode = EngineMode::WideStage3OA;
            p.roomProfile = RoomProfile::Direct;
            p.latencyMode = LatencyMode::VideoLowLatency;
            p.stretchMaxDeg = 135.0f;
            p.stretchCurve = 1.00f;
            p.ambienceAmount = 0.70f;
            p.heightAmount = 0.20f;
            p.leakCenter = 0.00f;
            p.vocalDirectMix = 0.15f;
            p.diffuseAmbientSend = 1.00f;
            p.rearAirDb = 0.00f;
            p.bassBypassEnabled = true;
            p.bassBypassHz = 100.0f;
            break;

        case PresetId::Custom:
        default:
            break;
    }

    p.eqEnabled = keepEq;
    p.useCustomPeq = keepCustomPeq;
    p.eqStrength = keepEqStr;
    p.bassShelfDb = keepBass;
    p.trebleShelfDb = keepTreble;
    p.levelerStrength = keepLeveler;
    p.outputTarget = keepTarget;
    p.lfeTrimMinus10Db = keepLfe;
    p.userTrimDb = keepTrim;
}

static std::string joinWList(const std::vector<std::wstring>& v) {
    std::string out;
    for (size_t i = 0; i < v.size(); ++i) {
        if (i > 0) out += ';';
        out += AudioDeviceManager::wideToUtf8(v[i]);
    }
    return out;
}

static std::vector<std::wstring> splitWList(const std::string& s) {
    std::vector<std::wstring> out;
    std::stringstream ss(s);
    std::string item;
    while (std::getline(ss, item, ';')) {
        if (!item.empty()) out.push_back(AudioDeviceManager::utf8ToWide(item));
    }
    return out;
}

bool ConfigStore::save(const AppConfig& cfg) {
    std::ofstream f(getConfigPath(), std::ios::trunc);
    if (!f) return false;
    const auto& p = cfg.params;

    f << "dspTuningVersion=8\n";
    f << "activePreset=" << static_cast<int>(cfg.activePreset) << "\n";
    f << "spatialEnabled=" << (p.spatialEnabled ? 1 : 0) << "\n";
    f << "engineMode=" << static_cast<int>(p.engineMode) << "\n";
    f << "roomProfile=" << static_cast<int>(p.roomProfile) << "\n";
    f << "latencyMode=" << static_cast<int>(p.latencyMode) << "\n";
    f << "inputOverride=" << static_cast<int>(p.inputOverride) << "\n";
    f << "outputTarget=" << static_cast<int>(p.outputTarget) << "\n";

    f << "stretchMaxDeg=" << p.stretchMaxDeg << "\n";
    f << "stretchCurve=" << p.stretchCurve << "\n";
    f << "ambienceAmount=" << p.ambienceAmount << "\n";
    f << "heightAmount=" << p.heightAmount << "\n";
    f << "leakCenter=" << p.leakCenter << "\n";
    f << "vocalDirectMix=" << p.vocalDirectMix << "\n";
    f << "diffuseAmbientSend=" << p.diffuseAmbientSend << "\n";
    f << "rearAirDb=" << p.rearAirDb << "\n";
    f << "bassBypassEnabled=" << (p.bassBypassEnabled ? 1 : 0) << "\n";
    f << "bassBypassHz=" << p.bassBypassHz << "\n";
    f << "earyLeakCenter=" << p.earyLeakCenter << "\n";
    f << "earyCrosstalk=" << p.earyCrosstalk << "\n";
    f << "earyRearBias=" << p.earyRearBias << "\n";
    f << "earyLfeCutoffHz=" << p.earyLfeCutoffHz << "\n";
    f << "earyLfeLevelDb=" << p.earyLfeLevelDb << "\n";

    f << "levelerStrength=" << static_cast<int>(p.levelerStrength) << "\n";
    f << "eqEnabled=" << (p.eqEnabled ? 1 : 0) << "\n";
    f << "useCustomPeq=" << (p.useCustomPeq ? 1 : 0) << "\n";
    f << "eqStrength=" << p.eqStrength << "\n";
    f << "bassShelfDb=" << p.bassShelfDb << "\n";
    f << "trebleShelfDb=" << p.trebleShelfDb << "\n";
    for (int i = 0; i < kNumGraphicEqBands; ++i) {
        f << "geq" << i << "=" << p.graphicGainsDb[i] << "\n";
    }
    f << "userTrimDb=" << p.userTrimDb << "\n";
    f << "lfeTrimMinus10Db=" << (p.lfeTrimMinus10Db ? 1 : 0) << "\n";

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

    // Persist dedicated Custom preset snapshot so switching Music/Movie/Game -> Custom restores user's tweaks!
    if (cfg.hasCustomParams) {
        const auto& cp = cfg.customParams;
        f << "custom_saved=1\n";
        f << "custom_engineMode=" << static_cast<int>(cp.engineMode) << "\n";
        f << "custom_roomProfile=" << static_cast<int>(cp.roomProfile) << "\n";
        f << "custom_latencyMode=" << static_cast<int>(cp.latencyMode) << "\n";
        f << "custom_stretchMaxDeg=" << cp.stretchMaxDeg << "\n";
        f << "custom_stretchCurve=" << cp.stretchCurve << "\n";
        f << "custom_ambienceAmount=" << cp.ambienceAmount << "\n";
        f << "custom_heightAmount=" << cp.heightAmount << "\n";
        f << "custom_leakCenter=" << cp.leakCenter << "\n";
        f << "custom_vocalDirectMix=" << cp.vocalDirectMix << "\n";
        f << "custom_diffuseAmbientSend=" << cp.diffuseAmbientSend << "\n";
        f << "custom_rearAirDb=" << cp.rearAirDb << "\n";
        f << "custom_bassBypassEnabled=" << (cp.bassBypassEnabled ? 1 : 0) << "\n";
        f << "custom_bassBypassHz=" << cp.bassBypassHz << "\n";
        f << "custom_earyLeakCenter=" << cp.earyLeakCenter << "\n";
        f << "custom_earyCrosstalk=" << cp.earyCrosstalk << "\n";
        f << "custom_earyRearBias=" << cp.earyRearBias << "\n";
        f << "custom_earyLfeCutoffHz=" << cp.earyLfeCutoffHz << "\n";
        f << "custom_earyLfeLevelDb=" << cp.earyLfeLevelDb << "\n";
    }
    return true;
}

bool ConfigStore::load(AppConfig& cfg) {
    std::ifstream f(getConfigPath());
    if (!f) {
        cfg.activePreset = PresetId::MusicWideStage;
        applyPreset(PresetId::MusicWideStage, cfg.params);
        copySoundstagePresetFields(cfg.customParams, cfg.params);
        cfg.hasCustomParams = false;
        cfg.launchAtLogin = isLaunchAtLoginEnabled();
        return false;
    }

    std::string line;
    auto& p = cfg.params;
    auto& cp = cfg.customParams;
    cfg.hasCustomParams = false;
    int dspTuningVersion = 1;
    while (std::getline(f, line)) {
        const size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        const std::string k = line.substr(0, eq);
        const std::string v = line.substr(eq + 1);
        auto asInt = [&]() { return std::atoi(v.c_str()); };
        auto asFlt = [&]() { return static_cast<float>(std::atof(v.c_str())); };

        if (k == "dspTuningVersion") dspTuningVersion = asInt();
        else if (k == "activePreset") cfg.activePreset = static_cast<PresetId>(std::clamp(asInt(), 0, 5));
        else if (k == "spatialEnabled") p.spatialEnabled = (asInt() != 0);
        else if (k == "engineMode") {
            p.engineMode = static_cast<EngineMode>(std::clamp(asInt(), 0, 3));
#ifndef SPATIALSTAGE_INTERNAL_AB_BENCH
            if (p.engineMode == EngineMode::EaryRef) p.engineMode = EngineMode::WideStage71OBR;
#endif
        }
        else if (k == "roomProfile") p.roomProfile = static_cast<RoomProfile>(std::clamp(asInt(), 0, 2));
        else if (k == "latencyMode") p.latencyMode = static_cast<LatencyMode>(std::clamp(asInt(), 0, 2));
        else if (k == "inputOverride") p.inputOverride = static_cast<InputOverride>(std::clamp(asInt(), 0, 2));
        else if (k == "outputTarget") p.outputTarget = static_cast<OutputTarget>(std::clamp(asInt(), 0, 2));
        else if (k == "stretchMaxDeg") p.stretchMaxDeg = std::clamp(asFlt(), 30.0f, 135.0f);
        else if (k == "stretchCurve") p.stretchCurve = std::clamp(asFlt(), 0.50f, 1.60f);
        else if (k == "ambienceAmount") p.ambienceAmount = std::clamp(asFlt(), 0.0f, 1.5f);
        else if (k == "heightAmount") p.heightAmount = std::clamp(asFlt(), 0.0f, 1.0f);
        else if (k == "leakCenter") p.leakCenter = std::clamp(asFlt(), 0.0f, 1.5f);
        else if (k == "vocalDirectMix") p.vocalDirectMix = std::clamp(asFlt(), 0.0f, 1.0f);
        else if (k == "diffuseAmbientSend") p.diffuseAmbientSend = std::clamp(asFlt(), 0.0f, 1.0f);
        else if (k == "rearAirDb") p.rearAirDb = std::clamp(asFlt(), 0.0f, 1.5f);
        else if (k == "bassBypassEnabled") p.bassBypassEnabled = (asInt() != 0);
        else if (k == "bassBypassHz") p.bassBypassHz = std::clamp(asFlt(), 60.0f, 150.0f);
        else if (k == "earyLeakCenter") p.earyLeakCenter = std::clamp(asFlt(), 0.0f, 1.5f);
        else if (k == "earyCrosstalk") p.earyCrosstalk = std::clamp(asFlt(), 0.0f, 0.5f);
        else if (k == "earyRearBias") p.earyRearBias = std::clamp(asFlt(), 0.0f, 1.0f);
        else if (k == "earyLfeCutoffHz") p.earyLfeCutoffHz = std::clamp(asFlt(), 40.0f, 200.0f);
        else if (k == "earyLfeLevelDb") p.earyLfeLevelDb = std::clamp(asFlt(), -12.1f, 12.0f);
        else if (k == "levelerStrength") p.levelerStrength = static_cast<LevelerStrength>(std::clamp(asInt(), 0, 3));
        else if (k == "eqEnabled") p.eqEnabled = (asInt() != 0);
        else if (k == "useCustomPeq") p.useCustomPeq = (asInt() != 0);
        else if (k == "eqStrength") p.eqStrength = std::clamp(asFlt(), 0.0f, 1.0f);
        else if (k == "bassShelfDb") p.bassShelfDb = std::clamp(asFlt(), -6.0f, 6.0f);
        else if (k == "trebleShelfDb") p.trebleShelfDb = std::clamp(asFlt(), -6.0f, 6.0f);
        else if (k == "userTrimDb") p.userTrimDb = std::clamp(asFlt(), -12.0f, 6.0f);
        else if (k == "lfeTrimMinus10Db") p.lfeTrimMinus10Db = (asInt() != 0);
        else if (k.rfind("geq", 0) == 0 && k.size() == 4) {
            int idx = k[3] - '0';
            if (idx >= 0 && idx < kNumGraphicEqBands) p.graphicGainsDb[idx] = std::clamp(asFlt(), -12.0f, 12.0f);
        } else if (k == "preferredVirtualSinkId") cfg.preferredVirtualSinkId = AudioDeviceManager::utf8ToWide(v);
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
        else if (k == "custom_saved") cfg.hasCustomParams = (asInt() != 0);
        else if (k == "custom_engineMode") {
            cp.engineMode = static_cast<EngineMode>(std::clamp(asInt(), 0, 3));
#ifndef SPATIALSTAGE_INTERNAL_AB_BENCH
            if (cp.engineMode == EngineMode::EaryRef) cp.engineMode = EngineMode::WideStage71OBR;
#endif
        }
        else if (k == "custom_roomProfile") cp.roomProfile = static_cast<RoomProfile>(std::clamp(asInt(), 0, 2));
        else if (k == "custom_latencyMode") cp.latencyMode = static_cast<LatencyMode>(std::clamp(asInt(), 0, 2));
        else if (k == "custom_stretchMaxDeg") cp.stretchMaxDeg = std::clamp(asFlt(), 30.0f, 135.0f);
        else if (k == "custom_stretchCurve") cp.stretchCurve = std::clamp(asFlt(), 0.50f, 1.60f);
        else if (k == "custom_ambienceAmount") cp.ambienceAmount = std::clamp(asFlt(), 0.0f, 1.5f);
        else if (k == "custom_heightAmount") cp.heightAmount = std::clamp(asFlt(), 0.0f, 1.0f);
        else if (k == "custom_leakCenter") cp.leakCenter = std::clamp(asFlt(), 0.0f, 1.5f);
        else if (k == "custom_vocalDirectMix") cp.vocalDirectMix = std::clamp(asFlt(), 0.0f, 1.0f);
        else if (k == "custom_diffuseAmbientSend") cp.diffuseAmbientSend = std::clamp(asFlt(), 0.0f, 1.0f);
        else if (k == "custom_rearAirDb") cp.rearAirDb = std::clamp(asFlt(), 0.0f, 1.5f);
        else if (k == "custom_bassBypassEnabled") cp.bassBypassEnabled = (asInt() != 0);
        else if (k == "custom_bassBypassHz") cp.bassBypassHz = std::clamp(asFlt(), 60.0f, 150.0f);
        else if (k == "custom_earyLeakCenter") cp.earyLeakCenter = std::clamp(asFlt(), 0.0f, 1.5f);
        else if (k == "custom_earyCrosstalk") cp.earyCrosstalk = std::clamp(asFlt(), 0.0f, 0.5f);
        else if (k == "custom_earyRearBias") cp.earyRearBias = std::clamp(asFlt(), 0.0f, 1.0f);
        else if (k == "custom_earyLfeCutoffHz") cp.earyLfeCutoffHz = std::clamp(asFlt(), 40.0f, 200.0f);
        else if (k == "custom_earyLfeLevelDb") cp.earyLfeLevelDb = std::clamp(asFlt(), -12.1f, 12.0f);
    }

    // Legacy config migration for Custom snapshot
    if (!cfg.hasCustomParams) {
        copySoundstagePresetFields(cfg.customParams, cfg.params);
        if (cfg.activePreset == PresetId::Custom ||
            cfg.activePreset == PresetId::MusicConcertHall ||
            cfg.activePreset == PresetId::MusicFull360) {
            cfg.activePreset = PresetId::Custom;
            cfg.hasCustomParams = true;
        }
    }

    // Auto-migrate older config.ini DSP defaults cleanly (v8: MovieLowLatency -> 90 deg lateral focus)
    // (preserves user's engineMode, roomProfile, devices, EQ, hotkeys, Global Mode & apps!)
    if (dspTuningVersion < 8) {
        if (dspTuningVersion < 7) {
            if (dspTuningVersion < 6) {
                p.stretchCurve = 0.90f;
                p.ambienceAmount = 1.00f;
                p.leakCenter = 0.00f;
                p.vocalDirectMix = 0.00f;
                p.diffuseAmbientSend = 1.00f;
                p.heightAmount = 0.20f;
                p.rearAirDb = 0.00f;
                if (dspTuningVersion < 2) p.engineMode = EngineMode::WideStage3OA;
            }
            if (cfg.activePreset != PresetId::MovieLowLatency &&
                std::abs(p.stretchMaxDeg - 90.0f) < 1.0f) {
                p.stretchMaxDeg = 135.0f;
            }
        }
        if (cfg.activePreset == PresetId::MovieLowLatency &&
            std::abs(p.stretchMaxDeg - 125.0f) < 1.0f) {
            p.stretchMaxDeg = 90.0f;
        }
        save(cfg);
    }

    // Reload saved custom PEQ file if present
    if (!cfg.customPeqPath.empty() && std::filesystem::exists(cfg.customPeqPath)) {
        std::ifstream pf(cfg.customPeqPath);
        if (pf) {
            std::stringstream ss;
            ss << pf.rdbuf();
            EqBank::parseAutoEqText(ss.str(), p);
        }
    }
    cfg.launchAtLogin = isLaunchAtLoginEnabled();
    return true;
}

bool ConfigStore::setLaunchAtLogin(bool enable) {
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
