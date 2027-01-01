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

constexpr int kDspTuningVersion = 18;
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

std::string sanitizeIniLine(std::string s) {
    for (char& ch : s) {
        if (ch == '\r' || ch == '\n') ch = ' ';
    }
    return s;
}

bool parsePeqBandCsv(const std::string& csv, PeqBandSpec& dst) noexcept {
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
}

void writeHeadphoneScene(std::ofstream& f, const std::string& pfx, const HeadphoneSceneConfig& h) {
    f << pfx << "eqEnabled=" << (h.eqEnabled ? 1 : 0) << "\n";
    f << pfx << "onlyWhenSpatialOn=" << (h.onlyWhenSpatialOn ? 1 : 0) << "\n";
    f << pfx << "bypassInHomeTheater=" << (h.bypassInHomeTheater ? 1 : 0) << "\n";
    f << pfx << "targetMode=" << std::clamp(h.targetMode, 0, 2) << "\n";
    f << pfx << "optStrength=" << (std::isfinite(h.optStrength) ? std::clamp(h.optStrength, 0.0f, 1.0f) : 1.0f) << "\n";
    f << pfx << "protectSpatialHf=" << (h.protectSpatialHf ? 1 : 0) << "\n";
    f << pfx << "keepSubBass=" << (h.keepSubBass ? 1 : 0) << "\n";
    f << pfx << "manualModified=" << (h.manualModified ? 1 : 0) << "\n";
    f << pfx << "selectedKey=" << sanitizeIniLine(h.selectedKey) << "\n";
    f << pfx << "selectedName=" << sanitizeIniLine(h.selectedName) << "\n";
    f << pfx << "selectedSource=" << sanitizeIniLine(h.selectedSource) << "\n";
    f << pfx << "customMode=" << (h.customMode ? 1 : 0) << "\n";
    f << pfx << "customLabel=" << sanitizeIniLine(h.customLabel) << "\n";
    f << pfx << "peqPreampDb=" << (std::isfinite(h.peqPreampDb) ? std::clamp(h.peqPreampDb, -24.0f, 0.0f) : 0.0f) << "\n";
    const int nPeq = std::clamp(h.peqCount, 0, kMaxCustomPeqBands);
    f << pfx << "peqCount=" << nPeq << "\n";
    for (int i = 0; i < nPeq; ++i) {
        const auto& b = h.peq[static_cast<size_t>(i)];
        f << pfx << "band" << i << "=" << (b.enabled ? 1 : 0) << "," << b.type << ","
          << b.freqHz << "," << b.gainDb << "," << b.q << "\n";
    }
    const int nBase = std::clamp(h.baseCount, 0, kMaxCustomPeqBands);
    f << pfx << "baseCount=" << nBase << "\n";
    for (int i = 0; i < nBase; ++i) {
        const auto& b = h.baseBands[static_cast<size_t>(i)];
        f << pfx << "baseBand" << i << "=" << (b.enabled ? 1 : 0) << "," << b.type << ","
          << b.freqHz << "," << b.gainDb << "," << b.q << "\n";
    }
    f << pfx << "customRawPreampDb=" << (std::isfinite(h.customRawPreampDb) ? std::clamp(h.customRawPreampDb, -24.0f, 0.0f) : 0.0f) << "\n";
    const int nRaw = std::clamp(h.customRawCount, 0, kMaxCustomPeqBands);
    f << pfx << "customRawCount=" << nRaw << "\n";
    for (int i = 0; i < nRaw; ++i) {
        const auto& b = h.customRawPeq[static_cast<size_t>(i)];
        f << pfx << "rawBand" << i << "=" << (b.enabled ? 1 : 0) << "," << b.type << ","
          << b.freqHz << "," << b.gainDb << "," << b.q << "\n";
    }
}

bool parseHeadphoneSceneField(HeadphoneSceneConfig& h, const std::string& field, const std::string& v) {
    auto asInt = [&]() { return std::atoi(v.c_str()); };
    auto asFlt = [&]() {
        const float f = static_cast<float>(std::atof(v.c_str()));
        return std::isfinite(f) ? f : 0.0f;
    };
    if (field == "eqEnabled") { h.eqEnabled = (asInt() != 0); return true; }
    if (field == "onlyWhenSpatialOn") { h.onlyWhenSpatialOn = (asInt() != 0); return true; }
    if (field == "bypassInHomeTheater") { h.bypassInHomeTheater = (asInt() != 0); return true; }
    if (field == "targetMode") { h.targetMode = std::clamp(asInt(), 0, 2); return true; }
    if (field == "optStrength") { h.optStrength = std::clamp(asFlt(), 0.0f, 1.0f); return true; }
    if (field == "protectSpatialHf") { h.protectSpatialHf = (asInt() != 0); return true; }
    if (field == "keepSubBass") { h.keepSubBass = (asInt() != 0); return true; }
    if (field == "manualModified") { h.manualModified = (asInt() != 0); return true; }
    if (field == "selectedKey") { h.selectedKey = v; return true; }
    if (field == "selectedName") { h.selectedName = v; return true; }
    if (field == "selectedSource") { h.selectedSource = v; return true; }
    if (field == "customMode") { h.customMode = (asInt() != 0); return true; }
    if (field == "customLabel") { h.customLabel = v; return true; }
    if (field == "peqPreampDb") { h.peqPreampDb = std::clamp(asFlt(), -24.0f, 0.0f); return true; }
    if (field == "peqCount") { h.peqCount = std::clamp(asInt(), 0, kMaxCustomPeqBands); return true; }
    if (field.rfind("band", 0) == 0) {
        const int idx = std::atoi(field.c_str() + 4);
        if (idx >= 0 && idx < kMaxCustomPeqBands) parsePeqBandCsv(v, h.peq[static_cast<size_t>(idx)]);
        return true;
    }
    if (field == "baseCount") { h.baseCount = std::clamp(asInt(), 0, kMaxCustomPeqBands); return true; }
    if (field.rfind("baseBand", 0) == 0) {
        const int idx = std::atoi(field.c_str() + 8);
        if (idx >= 0 && idx < kMaxCustomPeqBands) parsePeqBandCsv(v, h.baseBands[static_cast<size_t>(idx)]);
        return true;
    }
    if (field == "customRawPreampDb") { h.customRawPreampDb = std::clamp(asFlt(), -24.0f, 0.0f); return true; }
    if (field == "customRawCount") { h.customRawCount = std::clamp(asInt(), 0, kMaxCustomPeqBands); return true; }
    if (field.rfind("rawBand", 0) == 0) {
        const int idx = std::atoi(field.c_str() + 7);
        if (idx >= 0 && idx < kMaxCustomPeqBands) parsePeqBandCsv(v, h.customRawPeq[static_cast<size_t>(idx)]);
        return true;
    }
    return false;
}

void writeSceneProfile(std::ofstream& f, const std::string& pfx, const SceneProfile& s) {
    f << pfx << "engineMode=" << static_cast<int>(s.engineMode) << "\n";
    f << pfx << "roomProfile=" << static_cast<int>(s.roomProfile) << "\n";
    f << pfx << "virtualRoom=" << static_cast<int>(s.virtualRoom) << "\n";
    f << pfx << "listeningDistanceM=" << clampListeningDistanceM(s.virtualRoom, s.listeningDistanceM) << "\n";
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
    f << pfx << "eqMasterBypass=" << (s.eqMasterBypass ? 1 : 0) << "\n";
    f << pfx << "eqAutoLoud=" << (s.eqAutoLoudnessEnabled ? 1 : 0) << "\n";
    f << pfx << "flavorEqEnabled=" << (s.flavorEqEnabled ? 1 : 0) << "\n";
    f << pfx << "flavorPresetId=" << static_cast<int>(s.flavorPresetId) << "\n";
    f << pfx << "flavorManualModified=" << (s.flavorManualModified ? 1 : 0) << "\n";
    f << pfx << "movieEqAutoLinked=" << (s.movieEqAutoLinked ? 1 : 0) << "\n";
    f << pfx << "activeCustomEqSlot=" << s.activeCustomEqSlot << "\n";
    f << pfx << "flavorUserPreampDb=" << (std::isfinite(s.flavorUserPreampDb) ? std::clamp(s.flavorUserPreampDb, -12.0f, 12.0f) : 0.0f) << "\n";
    f << pfx << "savedManPre=" << (std::isfinite(s.savedManualPreampDb) ? std::clamp(s.savedManualPreampDb, -12.0f, 12.0f) : 0.0f) << "\n";
    const int nf = std::clamp(s.flavorPeqCount, 0, kMaxCustomPeqBands);
    f << pfx << "flavorPeqCount=" << nf << "\n";
    for (int i = 0; i < nf; ++i) {
        const auto& b = s.flavorPeq[static_cast<size_t>(i)];
        f << pfx << "flavorBand" << i << "=" << (b.enabled ? 1 : 0) << "," << b.type << ","
          << b.freqHz << "," << b.gainDb << "," << b.q << "\n";
    }
}

bool parseSceneField(SceneProfile& s, const std::string& field, const std::string& v) {
    auto asInt = [&]() { return std::atoi(v.c_str()); };
    auto asFlt = [&]() {
        const float f = static_cast<float>(std::atof(v.c_str()));
        return std::isfinite(f) ? f : 0.0f;
    };

    if (field == "engineMode") {
        s.engineMode = static_cast<EngineMode>(std::clamp(asInt(), 0, 3));
#ifndef SPATIALSTAGE_INTERNAL_AB_BENCH
        if (s.engineMode == EngineMode::EaryRef) s.engineMode = EngineMode::WideStage71OBR;
#endif
        return true;
    }
    if (field == "roomProfile") { s.roomProfile = static_cast<RoomProfile>(std::clamp(asInt(), 0, 2)); return true; }
    if (field == "virtualRoom") { s.virtualRoom = static_cast<VirtualRoom>(std::clamp(asInt(), 0, static_cast<int>(VirtualRoom::Count) - 1)); return true; }
    if (field == "listeningDistanceM") {
        // Broad union clamp [0.8, max(ConcertHall)] here; per-room clamp runs AFTER full INI parse (order-independent!).
        const float raw = static_cast<float>(std::atof(v.c_str()));
        const float maxUnion = virtualRoomMaxDistanceM(VirtualRoom::ConcertHall);
        s.listeningDistanceM = std::isfinite(raw) ? std::clamp(raw, 0.8f, maxUnion) : 1.5f;
        return true;
    }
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
    if (field == "eqMasterBypass") { s.eqMasterBypass = (asInt() != 0); return true; }
    if (field == "eqAutoLoud") { s.eqAutoLoudnessEnabled = (asInt() != 0); return true; }
    if (field == "flavorEqEnabled") { s.flavorEqEnabled = (asInt() != 0); return true; }
    if (field == "flavorPresetId") {
        s.flavorPresetId = static_cast<EqPresetId>(std::clamp(asInt(), 0, static_cast<int>(EqPresetId::Count) - 1));
        return true;
    }
    if (field == "flavorManualModified") { s.flavorManualModified = (asInt() != 0); return true; }
    if (field == "movieEqAutoLinked") { s.movieEqAutoLinked = (asInt() != 0); return true; }
    if (field == "activeCustomEqSlot") { s.activeCustomEqSlot = std::clamp(asInt(), -1, 2); return true; }
    if (field == "flavorUserPreampDb") { s.flavorUserPreampDb = std::clamp(asFlt(), -12.0f, 12.0f); return true; }
    if (field == "savedManPre") { s.savedManualPreampDb = std::clamp(asFlt(), -12.0f, 12.0f); return true; }
    if (field == "flavorPeqCount") { s.flavorPeqCount = std::clamp(asInt(), 0, kMaxCustomPeqBands); return true; }
    if (field.rfind("flavorBand", 0) == 0) {
        const int idx = std::atoi(field.c_str() + 10);
        if (idx >= 0 && idx < kMaxCustomPeqBands) {
            int en = 0, ty = 0;
            float fc = 0.0f, gn = 0.0f, qv = 0.0f;
            if (std::sscanf(v.c_str(), "%d,%d,%f,%f,%f", &en, &ty, &fc, &gn, &qv) == 5 &&
                std::isfinite(fc) && std::isfinite(gn) && std::isfinite(qv) &&
                fc >= 10.0f && fc <= 24000.0f && qv >= 0.1f && qv <= 25.0f && gn >= -30.0f && gn <= 30.0f) {
                auto& dst = s.flavorPeq[static_cast<size_t>(idx)];
                dst.enabled = (en != 0);
                dst.type = std::clamp(ty, 0, 2);
                dst.freqHz = fc;
                dst.gainDb = gn;
                dst.q = qv;
            }
        }
        return true;
    }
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

    // Seed clean 10-band flat (0 dB) starter EQ matching the "清空" button (flavorEqEnabled=false -> 0% CPU!)
    s.flavorEqEnabled = false;
    s.flavorPresetId = EqPresetId::None;
    s.flavorManualModified = false;
    s.flavorPeqCount = kNumGraphicEqBands;
    for (int i = 0; i < kNumGraphicEqBands; ++i) {
        s.flavorPeq[static_cast<size_t>(i)] = { true, 0, kGraphicEqFreqs[i], 0.0f, 1.41f };
    }

    switch (slot) {
        case SceneSlot::Music:
            // First-principles default Music scene (0 dB lift, 0 deg horizon, SoftGS ON, gamma=0.50, 80 Hz stereo bass)
            s.engineMode = EngineMode::WideStage3OA;
            s.roomProfile = RoomProfile::Ambient;
            s.latencyMode = LatencyMode::MusicBalanced;
            s.stretchMaxDeg = 135.0f;
            s.stretchCurve = 0.50f;
            s.ambienceAmount = 1.00f;
            s.heightAmount = 0.00f;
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
            s.virtualRoom = VirtualRoom::CinemaHall;
            s.listeningDistanceM = virtualRoomDefaultDistanceM(VirtualRoom::CinemaHall);
            s.latencyMode = LatencyMode::VideoLowLatency;
            s.stretchMaxDeg = 90.0f;
            s.stretchCurve = 0.50f;
            s.ambienceAmount = 0.95f;
            s.heightAmount = 0.00f;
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
            s.heightAmount = 0.00f;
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
            s.heightAmount = 0.00f;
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
    const char* slotNames[3] = { "调音 1", "调音 2", "调音 3" };
    for (int i = 0; i < 3; ++i) {
        if (cfg.userEqSlots[static_cast<size_t>(i)].name.empty()) {
            cfg.userEqSlots[static_cast<size_t>(i)].name = slotNames[i];
        }
    }
    // v16 UI calibration default: 100% strength (zero-DSP-touch default initialized at config layer!)
    cfg.params.personalHearingStrength = 1.00f;
    mirrorLiveHeadphoneToAllScenes(cfg);
}

void ConfigStore::captureHeadphoneConfig(HeadphoneSceneConfig& dst, const AppConfig& src) noexcept {
    const auto& p = src.params;
    dst.eqEnabled = p.hpCalEqEnabled;
    dst.onlyWhenSpatialOn = p.hpCalOnlyWhenSpatialOn;
    dst.bypassInHomeTheater = p.hpCalBypassInHomeTheater;
    dst.targetMode = std::clamp(src.hpCalTargetMode, 0, 2);
    dst.optStrength = std::isfinite(src.hpCalOptStrength) ? std::clamp(src.hpCalOptStrength, 0.0f, 1.0f) : 1.0f;
    dst.protectSpatialHf = src.hpCalProtectSpatialHf;
    dst.keepSubBass = src.hpCalKeepSubBass;
    dst.manualModified = src.hpCalManualModified;
    dst.selectedKey = src.hpCalSelectedKey;
    dst.selectedName = src.hpCalSelectedName;
    dst.selectedSource = src.hpCalSelectedSource;
    dst.customMode = src.hpCalCustomMode;
    dst.customLabel = src.hpCalCustomLabel;
    dst.peqCount = std::clamp(p.hpCalPeqCount, 0, kMaxCustomPeqBands);
    dst.peqPreampDb = std::isfinite(p.hpCalPeqPreampDb) ? p.hpCalPeqPreampDb : 0.0f;
    for (int i = 0; i < kMaxCustomPeqBands; ++i) {
        dst.peq[static_cast<size_t>(i)] = (i < dst.peqCount) ? p.hpCalPeq[i] : PeqBandSpec{};
    }
    dst.baseCount = std::clamp(src.hpCalBaseCount, 0, kMaxCustomPeqBands);
    for (int i = 0; i < kMaxCustomPeqBands; ++i) {
        dst.baseBands[static_cast<size_t>(i)] = (i < dst.baseCount) ? src.hpCalBaseBands[static_cast<size_t>(i)] : PeqBandSpec{};
    }
    dst.customRawCount = std::clamp(src.hpCalCustomRawCount, 0, kMaxCustomPeqBands);
    dst.customRawPreampDb = std::isfinite(src.hpCalCustomRawPreampDb) ? src.hpCalCustomRawPreampDb : 0.0f;
    for (int i = 0; i < kMaxCustomPeqBands; ++i) {
        dst.customRawPeq[static_cast<size_t>(i)] = (i < dst.customRawCount) ? src.hpCalCustomRawPeq[static_cast<size_t>(i)] : PeqBandSpec{};
    }
}

bool ConfigStore::applyHeadphoneConfig(AppConfig& dst, const HeadphoneSceneConfig& src) noexcept {
    auto& p = dst.params;
    const int nextCnt = std::clamp(src.peqCount, 0, kMaxCustomPeqBands);
    bool acousticChanged = (p.hpCalEqEnabled != src.eqEnabled) ||
                           (p.hpCalOnlyWhenSpatialOn != src.onlyWhenSpatialOn) ||
                           (p.hpCalBypassInHomeTheater != src.bypassInHomeTheater) ||
                           (p.hpCalPeqCount != nextCnt);
    if (!acousticChanged) {
        for (int i = 0; i < nextCnt; ++i) {
            const auto& a = p.hpCalPeq[i];
            const auto& b = src.peq[static_cast<size_t>(i)];
            if (a.enabled != b.enabled || a.type != b.type ||
                std::abs(a.freqHz - b.freqHz) > 0.05f ||
                std::abs(a.gainDb - b.gainDb) > 0.005f ||
                std::abs(a.q - b.q) > 0.002f) {
                acousticChanged = true;
                break;
            }
        }
    }

    p.hpCalEqEnabled = src.eqEnabled;
    p.hpCalOnlyWhenSpatialOn = src.onlyWhenSpatialOn;
    p.hpCalBypassInHomeTheater = src.bypassInHomeTheater || (!src.selectedKey.empty() || src.customMode);
    p.hpCalEqStrength = 1.0f;
    p.hpCalUserPreampDb = 0.0f;
    p.hpCalPeqPreampDb = std::isfinite(src.peqPreampDb) ? src.peqPreampDb : 0.0f;
    p.hpCalPeqCount = nextCnt;
    for (int i = 0; i < kMaxCustomPeqBands; ++i) {
        p.hpCalPeq[i] = (i < nextCnt) ? src.peq[static_cast<size_t>(i)] : PeqBandSpec{};
    }

    dst.hpCalTargetMode = std::clamp(src.targetMode, 0, 2);
    dst.hpCalOptStrength = std::isfinite(src.optStrength) ? std::clamp(src.optStrength, 0.0f, 1.0f) : 1.0f;
    dst.hpCalProtectSpatialHf = src.protectSpatialHf;
    dst.hpCalKeepSubBass = src.keepSubBass;
    dst.hpCalManualModified = src.manualModified;
    dst.hpCalSelectedKey = src.selectedKey;
    dst.hpCalSelectedName = src.selectedName;
    dst.hpCalSelectedSource = src.selectedSource;
    dst.hpCalCustomMode = src.customMode;
    dst.hpCalCustomLabel = src.customLabel;
    dst.hpCalBaseCount = std::clamp(src.baseCount, 0, kMaxCustomPeqBands);
    for (int i = 0; i < kMaxCustomPeqBands; ++i) {
        dst.hpCalBaseBands[static_cast<size_t>(i)] = (i < dst.hpCalBaseCount) ? src.baseBands[static_cast<size_t>(i)] : PeqBandSpec{};
    }
    dst.hpCalCustomRawCount = std::clamp(src.customRawCount, 0, kMaxCustomPeqBands);
    dst.hpCalCustomRawPreampDb = std::isfinite(src.customRawPreampDb) ? src.customRawPreampDb : 0.0f;
    for (int i = 0; i < kMaxCustomPeqBands; ++i) {
        dst.hpCalCustomRawPeq[static_cast<size_t>(i)] = (i < dst.hpCalCustomRawCount) ? src.customRawPeq[static_cast<size_t>(i)] : PeqBandSpec{};
    }
    if (acousticChanged) {
        ++p.hpCalProfileEpoch;
    }
    return acousticChanged;
}

void ConfigStore::mirrorLiveHeadphoneToAllScenes(AppConfig& cfg) noexcept {
    HeadphoneSceneConfig snap{};
    captureHeadphoneConfig(snap, cfg);
    for (auto& s : cfg.sceneHeadphones) {
        s = snap;
    }
}

void ConfigStore::applySceneProfile(SpatialParams& dst, const SceneProfile& src) noexcept {
    dst.engineMode = src.engineMode;
    dst.roomProfile = src.roomProfile;
    dst.virtualRoom = src.virtualRoom;
    dst.listeningDistanceM = clampListeningDistanceM(src.virtualRoom, src.listeningDistanceM);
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

    // Stage-B Scene Flavor EQ & Unified Master Bypass / Auto-Loudness sync
    dst.eqMasterBypass = src.eqMasterBypass;
    dst.eqAutoLoudnessEnabled = src.eqAutoLoudnessEnabled;
    dst.flavorEqEnabled = src.flavorEqEnabled;
    dst.flavorPeqCount = std::clamp(src.flavorPeqCount, 0, kMaxCustomPeqBands);
    dst.flavorUserPreampDb = src.eqAutoLoudnessEnabled
        ? 0.0f
        : (std::isfinite(src.flavorUserPreampDb) ? std::clamp(src.flavorUserPreampDb, -12.0f, 12.0f) : 0.0f);
    for (int i = 0; i < kMaxCustomPeqBands; ++i) {
        dst.flavorPeq[i] = (i < dst.flavorPeqCount) ? src.flavorPeq[static_cast<size_t>(i)] : PeqBandSpec{};
    }
    ++dst.flavorProfileEpoch;
}

void ConfigStore::captureSceneProfile(SceneProfile& dst, const SpatialParams& src) noexcept {
    dst.engineMode = src.engineMode;
    dst.roomProfile = src.roomProfile;
    dst.virtualRoom = src.virtualRoom;
    dst.listeningDistanceM = clampListeningDistanceM(src.virtualRoom, src.listeningDistanceM);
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

    dst.eqMasterBypass = src.eqMasterBypass;
    dst.eqAutoLoudnessEnabled = src.eqAutoLoudnessEnabled;
    dst.flavorEqEnabled = src.flavorEqEnabled;
    dst.flavorPeqCount = std::clamp(src.flavorPeqCount, 0, kMaxCustomPeqBands);
    dst.flavorUserPreampDb = src.eqAutoLoudnessEnabled
        ? 0.0f
        : (std::isfinite(src.flavorUserPreampDb) ? std::clamp(src.flavorUserPreampDb, -12.0f, 12.0f) : 0.0f);
    if (!src.eqAutoLoudnessEnabled) {
        dst.savedManualPreampDb = dst.flavorUserPreampDb;
    }
    for (int i = 0; i < kMaxCustomPeqBands; ++i) {
        dst.flavorPeq[static_cast<size_t>(i)] = (i < dst.flavorPeqCount) ? src.flavorPeq[i] : PeqBandSpec{};
    }
}

void ConfigStore::syncActiveDevSlotToParams(AppConfig& cfg) noexcept {
    cfg.devSlotsManaged = true;
    cfg.devBaseSlot.useDirect14 = false; // A-slot is strictly OBR 3OA Baseline
    auto& p = cfg.params;
    if (cfg.devActiveIsProto) {
        const auto& s = cfg.devProtoSlot;
        p.devProtoEnabled  = true;
        p.devUseDirect14   = s.useDirect14;
        p.devRoomTailMode  = std::clamp(s.roomTailMode, 0, 2);
        p.devAngleEqLoud   = std::clamp(s.angleEqLoud, 0, 2);
        p.devAngleEqBright = std::clamp(s.angleEqBright, 0, 1);
        p.devObrBright     = s.obrBright;
        p.devHeightAmount  = std::isfinite(s.heightAmount) ? std::clamp(s.heightAmount, 0.0f, 1.0f) : 0.00f;
        p.devDirLiftDb     = std::isfinite(s.dirLiftDb) ? std::clamp(s.dirLiftDb, 0.0f, 2.0f) : 0.0f;
        p.devGamma         = std::isfinite(s.gamma) ? std::clamp(s.gamma, 0.0f, 1.50f) : 0.50f;
        p.devSoftGs        = s.softGs;
    } else if (!cfg.devBaseSlot.isExactFactoryBaseline()) {
        const auto& s = cfg.devBaseSlot;
        p.devProtoEnabled  = true;
        p.devUseDirect14   = false;
        p.devRoomTailMode  = 2;
        p.devAngleEqLoud   = std::clamp(s.angleEqLoud, 0, 2);
        p.devAngleEqBright = std::clamp(s.angleEqBright, 0, 1);
        p.devObrBright     = s.obrBright;
        p.devHeightAmount  = std::isfinite(s.heightAmount) ? std::clamp(s.heightAmount, 0.0f, 1.0f) : 0.00f;
        p.devDirLiftDb     = std::isfinite(s.dirLiftDb) ? std::clamp(s.dirLiftDb, 0.0f, 2.0f) : 0.0f;
        p.devGamma         = std::isfinite(s.gamma) ? std::clamp(s.gamma, 0.0f, 1.50f) : 0.50f;
        p.devSoftGs        = s.softGs;
    } else {
        // Exact factory Baseline OBR -> single DSP gate OFF (0.000e+00 bit-exact production parity!).
        const auto& s = cfg.devProtoSlot;
        p.devProtoEnabled  = false;
        p.devUseDirect14   = s.useDirect14;
        p.devRoomTailMode  = std::clamp(s.roomTailMode, 0, 2);
        p.devAngleEqLoud   = std::clamp(s.angleEqLoud, 0, 2);
        p.devAngleEqBright = std::clamp(s.angleEqBright, 0, 1);
        p.devObrBright     = s.obrBright;
        p.devHeightAmount  = std::isfinite(s.heightAmount) ? std::clamp(s.heightAmount, 0.0f, 1.0f) : 0.00f;
        p.devDirLiftDb     = std::isfinite(s.dirLiftDb) ? std::clamp(s.dirLiftDb, 0.0f, 2.0f) : 0.0f;
        p.devGamma         = std::isfinite(s.gamma) ? std::clamp(s.gamma, 0.0f, 1.50f) : 0.50f;
        p.devSoftGs        = s.softGs;
    }
}

bool ConfigStore::isSceneAtDefault(bool isGreen, SceneSlot slot, const SceneProfile& cur) noexcept {
    const SceneProfile def = defaultSceneProfile(isGreen, slot);
    auto nearF = [](float a, float b, float eps) noexcept { return std::abs(a - b) <= eps; };

    if (slot == SceneSlot::Workshop) {
        return cur.roomProfile == def.roomProfile && cur.levelerStrength == def.levelerStrength;
    }

    if (cur.roomProfile != def.roomProfile) return false;
    if (cur.virtualRoom != def.virtualRoom) return false;
    if (!nearF(cur.listeningDistanceM, def.listeningDistanceM, 0.02f)) return false;
    if (cur.levelerStrength != def.levelerStrength) return false;
    if (cur.eqEnabled != def.eqEnabled) return false;
    if (cur.eqAutoLoudnessEnabled != def.eqAutoLoudnessEnabled) return false;
    if (cur.flavorEqEnabled != def.flavorEqEnabled) return false;
    if (cur.flavorPresetId != def.flavorPresetId) return false;
    if (!nearF(cur.flavorUserPreampDb, def.flavorUserPreampDb, 0.05f)) return false;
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

void ConfigStore::setSmokeTestMode(bool enable) noexcept {
    s_smokeTestMode.store(enable, std::memory_order_release);
}

bool ConfigStore::isSmokeTestMode() noexcept {
    return s_smokeTestMode.load(std::memory_order_acquire);
}

bool ConfigStore::save(const AppConfig& cfg, bool writeThrough) {
    if (isSmokeTestMode()) return true;
    return saveToPath(getConfigPath(), cfg, writeThrough);
}

bool ConfigStore::saveToPath(const std::wstring& path, const AppConfig& cfg, bool writeThrough) {
    if (path.empty()) return false;

    const std::filesystem::path dstPath(path);
    const std::filesystem::path parentDir = dstPath.parent_path();
    if (!parentDir.empty()) {
        std::error_code ec;
        std::filesystem::create_directories(parentDir, ec);
    }

    static std::atomic<uint32_t> s_tmpSeq{1};
    const uint32_t tag = (GetCurrentThreadId() & 0xFFFFu) ^ (s_tmpSeq.fetch_add(1, std::memory_order_relaxed) << 16);
    wchar_t suf[20];
    std::swprintf(suf, 20, L".t%08x.tmp", static_cast<unsigned>(tag));
    const std::wstring tmpPath = path + suf;

    {
        std::ofstream f(std::filesystem::path(tmpPath), std::ios::trunc);
    if (!f) return false;
    const auto& p = cfg.params;

    f << "dspTuningVersion=" << kDspTuningVersion << "\n";
    f << "cinemaRefMigrated=1\n";
    f << "activeBlueScene=" << static_cast<int>(cfg.activeBlueScene) << "\n";
    f << "activeGreenScene=" << static_cast<int>(cfg.activeGreenScene) << "\n";
    f << "spatialEnabled=" << (p.spatialEnabled ? 1 : 0) << "\n";
    f << "eqAutoLoudnessEnabled=" << (p.eqAutoLoudnessEnabled ? 1 : 0) << "\n";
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
    f << "developerMode=" << (cfg.developerModeEnabled ? 1 : 0) << "\n";
    const bool activeProtoOut = cfg.devSlotsManaged ? cfg.devActiveIsProto : p.devProtoEnabled;
    DevLabSlotConfig protoOut = cfg.devProtoSlot;
    if (!cfg.devSlotsManaged) {
        protoOut.useDirect14   = p.devUseDirect14;
        protoOut.roomTailMode  = p.devRoomTailMode;
        protoOut.angleEqLoud   = p.devAngleEqLoud;
        protoOut.angleEqBright = p.devAngleEqBright;
        protoOut.obrBright     = p.devObrBright;
        protoOut.heightAmount  = p.devHeightAmount;
        protoOut.dirLiftDb     = p.devDirLiftDb;
        protoOut.gamma         = p.devGamma;
        protoOut.softGs        = p.devSoftGs;
    }
    const DevLabSlotConfig& baseOut = cfg.devBaseSlot;
    f << "devProtoEnabled=" << (activeProtoOut ? 1 : 0) << "\n";
    f << "devUseDirect14=" << (protoOut.useDirect14 ? 1 : 0) << "\n";
    f << "devRoomTailMode=" << std::clamp(protoOut.roomTailMode, 0, 2) << "\n";
    f << "devAngleEqLoud=" << std::clamp(protoOut.angleEqLoud, 0, 2) << "\n";
    f << "devAngleEqBright=" << std::clamp(protoOut.angleEqBright, 0, 1) << "\n";
    f << "devObrBright=" << (protoOut.obrBright ? 1 : 0) << "\n";
    f << "devHeightAmount=" << (std::isfinite(protoOut.heightAmount) ? std::clamp(protoOut.heightAmount, 0.0f, 1.0f) : 0.00f) << "\n";
    f << "devDirLiftDb=" << (std::isfinite(protoOut.dirLiftDb) ? std::clamp(protoOut.dirLiftDb, 0.0f, 2.0f) : 0.0f) << "\n";
    f << "devGamma=" << (std::isfinite(protoOut.gamma) ? std::clamp(protoOut.gamma, 0.0f, 1.5f) : 0.50f) << "\n";
    f << "devSoftGs=" << (protoOut.softGs ? 1 : 0) << "\n";
    f << "devAutoEqLoud=" << (p.devAutoEqLoud ? 1 : 0) << "\n";
    f << "devBaseAngleEqLoud=" << std::clamp(baseOut.angleEqLoud, 0, 2) << "\n";
    f << "devBaseAngleEqBright=" << std::clamp(baseOut.angleEqBright, 0, 1) << "\n";
    f << "devBaseObrBright=" << (baseOut.obrBright ? 1 : 0) << "\n";
    f << "devBaseHeightAmount=" << (std::isfinite(baseOut.heightAmount) ? std::clamp(baseOut.heightAmount, 0.0f, 1.0f) : 0.00f) << "\n";
    f << "devBaseDirLiftDb=" << (std::isfinite(baseOut.dirLiftDb) ? std::clamp(baseOut.dirLiftDb, 0.0f, 2.0f) : 0.0f) << "\n";
    f << "devBaseGamma=" << (std::isfinite(baseOut.gamma) ? std::clamp(baseOut.gamma, 0.0f, 1.5f) : 0.50f) << "\n";
    f << "devBaseSoftGs=" << (baseOut.softGs ? 1 : 0) << "\n";
    f << "autoRouteApps=" << joinWList(cfg.autoRouteApps) << "\n";
    f << "gameProfiles71=" << joinWList(cfg.gameProfiles71) << "\n";

    // Spatial Workshop preferences (always backward-compatible with v11/v12 configs)
    f << "workshopEnabled=" << (p.workshopEnabled ? 1 : 0) << "\n";
    f << "workshopPresetIndex=" << cfg.workshopPresetIndex << "\n";
    f << "workshopShowCodeView=" << (cfg.workshopShowCodeView ? 1 : 0) << "\n";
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
    // Per-preset remembered Workshop sliders & radar orb offsets (capped to 64 entries)
    {
        int memCount = 0;
        for (const auto& kv : cfg.workshopPresetMemory) {
            if (memCount >= 64) break;
            std::string safeKey;
            safeKey.reserve(kv.first.size());
            for (char ch : kv.first) {
                if (ch != '\r' && ch != '\n' && ch != '=') safeKey.push_back(ch);
            }
            if (safeKey.empty()) continue;
            const auto& m = kv.second;
            std::string safeSig = m.paramSig;
            for (char& ch : safeSig) {
                if (ch == '\r' || ch == '\n') ch = ' ';
            }
            f << "wsMem_" << safeKey << "=";
            for (int i = 0; i < 8; ++i) {
                if (i > 0) f << ",";
                const float pv = m.params[static_cast<size_t>(i)];
                f << (std::isfinite(pv) ? pv : 0.0f);
            }
            f << "|";
            bool firstOrb = true;
            for (int i = 0; i < 12; ++i) {
                const size_t u = static_cast<size_t>(i);
                const float dAz = std::isfinite(m.orbAzOffsetDeg[u]) ? m.orbAzOffsetDeg[u] : 0.0f;
                const float dEl = std::isfinite(m.orbElOffsetDeg[u]) ? m.orbElOffsetDeg[u] : 0.0f;
                const float gMul = std::isfinite(m.orbGainMul[u]) ? std::clamp(m.orbGainMul[u], 0.0f, 2.0f) : 1.0f;
                if (std::abs(dAz) >= 0.25f || std::abs(dEl) >= 0.25f || std::abs(gMul - 1.0f) >= 0.01f) {
                    if (!firstOrb) f << ";";
                    f << i << ":" << dAz << "," << dEl << "," << gMul;
                    firstOrb = false;
                }
            }
            f << "|" << safeSig << "\n";
            ++memCount;
        }
    }

    // Headphone Optimization (AutoEq) preferences & validated active/raw PEQ bands
    auto sanitizeLine = [](std::string s) { return sanitizeIniLine(std::move(s)); };
    f << "hpCalApplyAllScenes=" << (cfg.hpCalApplyAllScenes ? 1 : 0) << "\n";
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
    const size_t nRecentHp = std::min<size_t>(cfg.hpCalRecentKeys.size(), 4u);
    f << "hpCalRecentCount=" << nRecentHp << "\n";
    for (size_t i = 0; i < nRecentHp; ++i) {
        const std::string cleanRk = sanitizeLine(cfg.hpCalRecentKeys[i]);
        if (!cleanRk.empty()) f << "hpCalRecent" << i << "=" << cleanRk << "\n";
    }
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
    f << "lastPhysicalSampleRate=" << sanitizeBridgeSampleRate(cfg.lastPhysicalSampleRate) << "\n";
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

    // v1.3 Custom User EQ Slots (3 private slots) & pinned 4th tile presets
    f << "pinnedMusicExtraPreset=" << static_cast<int>(cfg.pinnedMusicExtraPreset) << "\n";
    f << "pinnedGameExtraPreset=" << static_cast<int>(cfg.pinnedGameExtraPreset) << "\n";
    for (int s = 0; s < 3; ++s) {
        const auto& slot = cfg.userEqSlots[static_cast<size_t>(s)];
        const std::string spfx = "userEq" + std::to_string(s) + "_";
        f << spfx << "name=" << sanitizeLine(slot.name) << "\n";
        f << spfx << "hasData=" << (slot.hasData ? 1 : 0) << "\n";
        f << spfx << "autoLoud=" << (slot.eqAutoLoudnessEnabled ? 1 : 0) << "\n";
        f << spfx << "preamp=" << (std::isfinite(slot.userPreampDb) ? std::clamp(slot.userPreampDb, -12.0f, 12.0f) : 0.0f) << "\n";
        const int cnt = std::clamp(slot.bandCount, 0, kMaxCustomPeqBands);
        f << spfx << "count=" << cnt << "\n";
        for (int bIdx = 0; bIdx < cnt; ++bIdx) {
            const auto& b = slot.bands[static_cast<size_t>(bIdx)];
            f << spfx << "band" << bIdx << "=" << (b.enabled ? 1 : 0) << "," << b.type << ","
              << b.freqHz << "," << b.gainDb << "," << b.q << "\n";
        }
    }

    // v1.3 Personal Left/Right Hearing Calibration & 7.1 Discrete Pinna / BRIR preferences
    f << "personalHearingEnabled=" << (p.personalHearingEnabled ? 1 : 0) << "\n";
    f << "personalHearingStrength=" << (std::isfinite(p.personalHearingStrength) ? std::clamp(p.personalHearingStrength, 0.0f, 1.0f) : 1.00f) << "\n";
    f << "personalBalanceDb=" << (std::isfinite(p.personalBalanceDb) ? std::clamp(p.personalBalanceDb, -6.0f, 6.0f) : 0.0f) << "\n";
    for (int i = 0; i < kHearingBands; ++i) {
        const float l = std::isfinite(p.personalLeftDb[i]) ? std::clamp(p.personalLeftDb[i], -6.0f, 6.0f) : 0.0f;
        const float r = std::isfinite(p.personalRightDb[i]) ? std::clamp(p.personalRightDb[i], -6.0f, 6.0f) : 0.0f;
        f << "personalBand" << i << "=" << l << "," << r << "\n";
    }
    const auto& hp = cfg.hearingProfile;
    f << "hearingHasMeasurement=" << (hp.hasMeasurement ? 1 : 0) << "\n";
    f << "hearingHasCenterAlign=" << (hp.hasCenterAlign ? 1 : 0) << "\n";
    for (int i = 0; i < kHearingBands; ++i) {
        const float tl = std::isfinite(hp.rawThreshLDbfs[static_cast<size_t>(i)]) ? hp.rawThreshLDbfs[static_cast<size_t>(i)] : -60.0f;
        const float tr = std::isfinite(hp.rawThreshRDbfs[static_cast<size_t>(i)]) ? hp.rawThreshRDbfs[static_cast<size_t>(i)] : -60.0f;
        f << "hearingRaw" << i << "=" << tl << "," << tr << "\n";
    }
    for (int i = 0; i < kCenterAlignBands; ++i) {
        const float cb = std::isfinite(hp.centerBalanceDb[static_cast<size_t>(i)]) ? std::clamp(hp.centerBalanceDb[static_cast<size_t>(i)], -6.0f, 6.0f) : 0.0f;
        f << "hearingCenter" << i << "=" << cb << "\n";
    }
    f << "hearingBoundHpKey=" << sanitizeLine(hp.boundHpKey) << "\n";
    f << "hearingBoundHpName=" << sanitizeLine(hp.boundHpName) << "\n";
    f << "hearingBoundHpWasEnabled=" << (hp.boundHpWasEnabled ? 1 : 0) << "\n";
    f << "hearingBoundPhysicalId=" << AudioDeviceManager::wideToUtf8(hp.boundPhysicalId) << "\n";

    f << "pinnaProfileId=" << std::clamp(p.pinnaProfileId, 0, static_cast<int>(PinnaProfileId::Count) - 1) << "\n";
    f << "pinnaDecayPct=" << (std::isfinite(p.pinnaDecayPct) ? std::clamp(p.pinnaDecayPct, 0.20f, 1.0f) : 1.0f) << "\n";
    f << "pinnaEarlyRefEnabled=" << (p.pinnaEarlyRefEnabled ? 1 : 0) << "\n";
    f << "pinnaCustomWavPath=" << AudioDeviceManager::wideToUtf8(cfg.pinnaCustomWavPath) << "\n";
    f << "pinnaCustomWavName=" << sanitizeLine(cfg.pinnaCustomWavName) << "\n";

    // Parallel Scene Slots (5 Blue 2.0 + 5 Green 5.1/7.1) & Per-Scene Headphone Slots (5 scenes)
    for (int i = 0; i < static_cast<int>(SceneSlot::Count); ++i) {
        writeSceneProfile(f, "b" + std::to_string(i) + "_", cfg.blueScenes[static_cast<size_t>(i)]);
        writeSceneProfile(f, "g" + std::to_string(i) + "_", cfg.greenScenes[static_cast<size_t>(i)]);
        writeHeadphoneScene(f, "hp" + std::to_string(i) + "_", cfg.sceneHeadphones[static_cast<size_t>(i)]);
    }
        f.flush();
        const bool writeOk = static_cast<bool>(f);
        f.close();
        if (!writeOk || f.fail()) {
            DeleteFileW(tmpPath.c_str());
            return false;
        }
    }

    const DWORD moveFlags = MOVEFILE_REPLACE_EXISTING | (writeThrough ? MOVEFILE_WRITE_THROUGH : 0u);
    for (int attempt = 0; attempt < 3; ++attempt) {
        if (MoveFileExW(tmpPath.c_str(), path.c_str(), moveFlags)) {
            return true;
        }
        const DWORD err = GetLastError();
        if (err != ERROR_SHARING_VIOLATION && err != ERROR_ACCESS_DENIED) {
            break;
        }
        Sleep(2);
    }
    DeleteFileW(tmpPath.c_str());
    return false;
}

bool ConfigStore::load(AppConfig& cfg, bool persistMigration) {
    if (isSmokeTestMode()) {
        // Pure in-memory factory defaults: never read user config.ini, custom PEQ files, or HKCU Run!
        cfg = AppConfig{};
        initDefaultScenes(cfg);
        cfg.activeBlueScene = SceneSlot::Music;
        cfg.activeGreenScene = SceneSlot::Game;
        cfg.devActiveIsProto = false;
        cfg.devBaseSlot  = DevLabSlotConfig::factoryBaseline();
        cfg.devProtoSlot = DevLabSlotConfig::factoryPrototype();
        syncActiveDevSlotToParams(cfg);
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
    cfg.devActiveIsProto = false;
    cfg.devBaseSlot  = DevLabSlotConfig::factoryBaseline();
    cfg.devProtoSlot = DevLabSlotConfig::factoryPrototype();
    cfg.params.userTrimDb = 0.0f; // UI removed; unconditionally scrub legacy global trim to unity 0.0 dB

    std::ifstream f{std::filesystem::path(path)};
    if (!f) {
        syncActiveDevSlotToParams(cfg);
        applySceneProfile(cfg.params, cfg.blueScenes[static_cast<size_t>(cfg.activeBlueScene)]);
        cfg.params.workshopEnabled = (cfg.activeBlueScene == SceneSlot::Workshop);
        cfg.launchAtLogin = isLaunchAtLoginEnabled();
        return false;
    }

    std::string line;
    auto& p = cfg.params;
    int dspTuningVersion = 1;
    bool anySceneHpLoaded = false;
    bool hasNewDevProtoKey = false;
    bool hasLegacyDevDisable = false;
    bool legacyDevDisableVal = false;
    bool hasLegacyDevEqLoud = false;
    bool legacyDevEqLoudVal = true;

    // Separate temporaries for legacy v<=8 migration so v9 slot fields are never clobbered!
    PresetId legacyPreset = PresetId::MusicWideStage;
    SceneProfile legacyActive = defaultSceneProfile(false, SceneSlot::Music);
    SceneProfile legacyCustom = defaultSceneProfile(false, SceneSlot::Custom);
    bool legacyHasCustom = false;
    bool cinemaRefMigrated = false;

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
            return parsePeqBandCsv(csv, dst);
        };

        if (k == "dspTuningVersion") dspTuningVersion = asInt();
        else if (k == "cinemaRefMigrated") cinemaRefMigrated = (asInt() != 0);
        else if (k == "activeBlueScene") cfg.activeBlueScene = static_cast<SceneSlot>(std::clamp(asInt(), 0, static_cast<int>(SceneSlot::Count) - 1));
        else if (k == "activeGreenScene") cfg.activeGreenScene = static_cast<SceneSlot>(std::clamp(asInt(), 0, static_cast<int>(SceneSlot::Count) - 1));
        else if (k == "activePreset") legacyPreset = static_cast<PresetId>(std::clamp(asInt(), 0, 5));
        else if (k == "spatialEnabled") p.spatialEnabled = (asInt() != 0);
        else if (k == "eqAutoLoudnessEnabled") p.eqAutoLoudnessEnabled = (asInt() != 0);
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
        else if (k == "userTrimDb") { /* Legacy global trim UI removed (scrubbed to 0.0 dB); ignore cleanly */ }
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
        else if (k == "developerMode") cfg.developerModeEnabled = (asInt() != 0);
        else if (k == "devProtoEnabled") { cfg.devActiveIsProto = (asInt() != 0); hasNewDevProtoKey = true; }
        else if (k == "devUseDirect14")  { cfg.devProtoSlot.useDirect14   = (asInt() != 0); hasNewDevProtoKey = true; }
        else if (k == "devRoomTailMode") { cfg.devProtoSlot.roomTailMode  = std::clamp(asInt(), 0, 2); hasNewDevProtoKey = true; }
        else if (k == "devAngleEqLoud")  { cfg.devProtoSlot.angleEqLoud   = std::clamp(asInt(), 0, 2); hasNewDevProtoKey = true; }
        else if (k == "devAngleEqBright"){ cfg.devProtoSlot.angleEqBright = std::clamp(asInt(), 0, 1); hasNewDevProtoKey = true; }
        else if (k == "devObrBright")    { cfg.devProtoSlot.obrBright     = (asInt() != 0); hasNewDevProtoKey = true; }
        else if (k == "devHeightAmount") {
            const float val = asFlt();
            if (std::isfinite(val)) cfg.devProtoSlot.heightAmount = std::clamp(val, 0.0f, 1.0f);
            hasNewDevProtoKey = true;
        }
        else if (k == "devDirLiftDb") {
            const float val = asFlt();
            if (std::isfinite(val)) cfg.devProtoSlot.dirLiftDb = std::clamp(val, 0.0f, 2.0f);
            hasNewDevProtoKey = true;
        }
        else if (k == "devGamma") {
            const float val = asFlt();
            if (std::isfinite(val)) cfg.devProtoSlot.gamma = std::clamp(val, 0.0f, 1.5f);
            hasNewDevProtoKey = true;
        }
        else if (k == "devSoftGs")     { cfg.devProtoSlot.softGs = (asInt() != 0); hasNewDevProtoKey = true; }
        else if (k == "devAutoEqLoud") { p.devAutoEqLoud = (asInt() != 0); hasNewDevProtoKey = true; }
        else if (k == "devBaseAngleEqLoud")   { cfg.devBaseSlot.angleEqLoud   = std::clamp(asInt(), 0, 2); hasNewDevProtoKey = true; }
        else if (k == "devBaseAngleEqBright") { cfg.devBaseSlot.angleEqBright = std::clamp(asInt(), 0, 1); hasNewDevProtoKey = true; }
        else if (k == "devBaseObrBright")     { cfg.devBaseSlot.obrBright     = (asInt() != 0); hasNewDevProtoKey = true; }
        else if (k == "devBaseHeightAmount") {
            const float val = asFlt();
            if (std::isfinite(val)) cfg.devBaseSlot.heightAmount = std::clamp(val, 0.0f, 1.0f);
            hasNewDevProtoKey = true;
        }
        else if (k == "devBaseDirLiftDb") {
            const float val = asFlt();
            if (std::isfinite(val)) cfg.devBaseSlot.dirLiftDb = std::clamp(val, 0.0f, 2.0f);
            hasNewDevProtoKey = true;
        }
        else if (k == "devBaseGamma") {
            const float val = asFlt();
            if (std::isfinite(val)) cfg.devBaseSlot.gamma = std::clamp(val, 0.0f, 1.5f);
            hasNewDevProtoKey = true;
        }
        else if (k == "devBaseSoftGs") { cfg.devBaseSlot.softGs = (asInt() != 0); hasNewDevProtoKey = true; }
        else if (k == "devDisableDirLift") { hasLegacyDevDisable = true; legacyDevDisableVal = (asInt() != 0); }
        else if (k == "devDirLiftEqLoud")  { hasLegacyDevEqLoud  = true; legacyDevEqLoudVal  = (asInt() != 0); }
        else if (k == "showAdvancedDrawer" || k == "showEqExpanded") { /* Retired legacy UI flags; ignore cleanly */ }
        else if (k == "autoRouteApps") cfg.autoRouteApps = splitWList(v);
        else if (k == "gameProfiles71") cfg.gameProfiles71 = splitWList(v);
        else if (k == "workshopEnabled") p.workshopEnabled = (asInt() != 0);
        else if (k == "workshopPresetIndex") cfg.workshopPresetIndex = std::clamp(asInt(), -1, 256);
        else if (k == "workshopShowCodeView") cfg.workshopShowCodeView = (asInt() != 0);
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
        else if (k.rfind("wsMem_", 0) == 0 && k.size() > 6 && cfg.workshopPresetMemory.size() < 64) {
            const std::string memKey = k.substr(6);
            const size_t sep1 = v.find('|');
            const size_t sep2 = (sep1 != std::string::npos) ? v.find('|', sep1 + 1) : std::string::npos;
            if (!memKey.empty() && sep1 != std::string::npos && sep2 != std::string::npos) {
                WorkshopPresetMemory mem{};
                mem.paramSig = v.substr(sep2 + 1);
                // Parse 8 comma-separated parameter floats
                const std::string pPart = v.substr(0, sep1);
                size_t pos = 0;
                for (int pi = 0; pi < 8 && pos <= pPart.size(); ++pi) {
                    const size_t comma = pPart.find(',', pos);
                    const std::string tok = (comma == std::string::npos) ? pPart.substr(pos) : pPart.substr(pos, comma - pos);
                    try {
                        const float fv = std::stof(tok);
                        if (std::isfinite(fv)) mem.params[static_cast<size_t>(pi)] = fv;
                    } catch (...) {}
                    if (comma == std::string::npos) break;
                    pos = comma + 1;
                }
                // Parse optional semicolon-separated orb offsets: idx:az,el,g
                const std::string oPart = v.substr(sep1 + 1, sep2 - sep1 - 1);
                size_t opos = 0;
                while (opos < oPart.size()) {
                    const size_t semi = oPart.find(';', opos);
                    const std::string item = (semi == std::string::npos) ? oPart.substr(opos) : oPart.substr(opos, semi - opos);
                    int oi = -1;
                    float dAz = 0.0f, dEl = 0.0f, gMul = 1.0f;
                    if (std::sscanf(item.c_str(), "%d:%f,%f,%f", &oi, &dAz, &dEl, &gMul) == 4 &&
                        oi >= 0 && oi < 12 && std::isfinite(dAz) && std::isfinite(dEl) && std::isfinite(gMul)) {
                        const size_t u = static_cast<size_t>(oi);
                        mem.orbAzOffsetDeg[u] = std::remainder(dAz, 360.0f);
                        mem.orbElOffsetDeg[u] = std::clamp(dEl, -180.0f, 180.0f);
                        mem.orbGainMul[u]     = std::clamp(gMul, 0.0f, 2.0f);
                    }
                    if (semi == std::string::npos) break;
                    opos = semi + 1;
                }
                cfg.workshopPresetMemory[memKey] = std::move(mem);
            }
        }
        else if (k == "hpCalApplyAllScenes") cfg.hpCalApplyAllScenes = (asInt() != 0);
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
        else if (k.rfind("hpCalRecent", 0) == 0 && k != "hpCalRecentCount") {
            if (!v.empty() && cfg.hpCalRecentKeys.size() < 4u &&
                std::find(cfg.hpCalRecentKeys.begin(), cfg.hpCalRecentKeys.end(), v) == cfg.hpCalRecentKeys.end()) {
                cfg.hpCalRecentKeys.push_back(v.substr(0, 256));
            }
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
        else if (k == "lastPhysicalSampleRate") {
            cfg.lastPhysicalSampleRate = sanitizeBridgeSampleRate(asInt());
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
        else if (k == "pinnedMusicExtraPreset") {
            const auto id = static_cast<EqPresetId>(std::clamp(asInt(), 0, static_cast<int>(EqPresetId::Count) - 1));
            if (eq_presets::isMusicPreset(id)) cfg.pinnedMusicExtraPreset = id;
        }
        else if (k == "pinnedGameExtraPreset") {
            const auto id = static_cast<EqPresetId>(std::clamp(asInt(), 0, static_cast<int>(EqPresetId::Count) - 1));
            if (eq_presets::isGamePreset(id)) cfg.pinnedGameExtraPreset = id;
        }
        else if (k.rfind("userEq", 0) == 0 && k.size() > 8 && k[6] >= '0' && k[6] <= '2' && k[7] == '_') {
            auto& slot = cfg.userEqSlots[static_cast<size_t>(k[6] - '0')];
            const std::string sub = k.substr(8);
            if (sub == "name" && !v.empty()) slot.name = v.substr(0, 32);
            else if (sub == "hasData") slot.hasData = (asInt() != 0);
            else if (sub == "autoLoud") slot.eqAutoLoudnessEnabled = (asInt() != 0);
            else if (sub == "preamp") {
                const float pre = asFlt();
                if (std::isfinite(pre)) slot.userPreampDb = std::clamp(pre, -12.0f, 12.0f);
            }
            else if (sub == "count") slot.bandCount = std::clamp(asInt(), 0, kMaxCustomPeqBands);
            else if (sub.rfind("band", 0) == 0) {
                const int bIdx = std::atoi(sub.c_str() + 4);
                if (bIdx >= 0 && bIdx < kMaxCustomPeqBands) parseBandCsv(v, slot.bands[static_cast<size_t>(bIdx)]);
            }
        }
        else if (k == "personalHearingEnabled") p.personalHearingEnabled = (asInt() != 0);
        else if (k == "personalHearingStrength") {
            const float s = asFlt();
            if (std::isfinite(s)) p.personalHearingStrength = std::clamp(s, 0.0f, 1.0f);
        }
        else if (k == "personalBalanceDb") {
            const float b = asFlt();
            if (std::isfinite(b)) p.personalBalanceDb = std::clamp(b, -6.0f, 6.0f);
        }
        else if (k.rfind("personalBand", 0) == 0 && k.size() == 13 && k[12] >= '0' && k[12] < '6') {
            float l = 0.0f, r = 0.0f;
            if (std::sscanf(v.c_str(), "%f,%f", &l, &r) == 2 && std::isfinite(l) && std::isfinite(r)) {
                const int idx = k[12] - '0';
                p.personalLeftDb[idx] = std::clamp(l, -6.0f, 6.0f);
                p.personalRightDb[idx] = std::clamp(r, -6.0f, 6.0f);
            }
        }
        else if (k == "hearingHasMeasurement") cfg.hearingProfile.hasMeasurement = (asInt() != 0);
        else if (k == "hearingHasCenterAlign") cfg.hearingProfile.hasCenterAlign = (asInt() != 0);
        else if (k.rfind("hearingRaw", 0) == 0 && k.size() == 11 && k[10] >= '0' && k[10] < '6') {
            float l = -60.0f, r = -60.0f;
            if (std::sscanf(v.c_str(), "%f,%f", &l, &r) == 2 && std::isfinite(l) && std::isfinite(r)) {
                const size_t idx = static_cast<size_t>(k[10] - '0');
                cfg.hearingProfile.rawThreshLDbfs[idx] = std::clamp(l, kHearingFloorDbfs, kHearingCeilingDbfs[idx]);
                cfg.hearingProfile.rawThreshRDbfs[idx] = std::clamp(r, kHearingFloorDbfs, kHearingCeilingDbfs[idx]);
            }
        }
        else if (k.rfind("hearingCenter", 0) == 0 && k.size() == 14 && k[13] >= '0' && k[13] < '3') {
            const float cb = asFlt();
            if (std::isfinite(cb)) cfg.hearingProfile.centerBalanceDb[static_cast<size_t>(k[13] - '0')] = std::clamp(cb, -6.0f, 6.0f);
        }
        else if (k == "hearingBoundHpKey") cfg.hearingProfile.boundHpKey = v;
        else if (k == "hearingBoundHpName") cfg.hearingProfile.boundHpName = v;
        else if (k == "hearingBoundHpWasEnabled") cfg.hearingProfile.boundHpWasEnabled = (asInt() != 0);
        else if (k == "hearingBoundPhysicalId") cfg.hearingProfile.boundPhysicalId = AudioDeviceManager::utf8ToWide(v);
        else if (k == "pinnaProfileId") {
            p.pinnaProfileId = std::clamp(asInt(), 0, static_cast<int>(PinnaProfileId::Count) - 1);
        }
        else if (k == "pinnaDecayPct") {
            const float d = asFlt();
            if (std::isfinite(d)) p.pinnaDecayPct = std::clamp(d, 0.20f, 1.0f);
        }
        else if (k == "pinnaEarlyRefEnabled") p.pinnaEarlyRefEnabled = (asInt() != 0);
        else if (k == "pinnaCustomWavPath") cfg.pinnaCustomWavPath = AudioDeviceManager::utf8ToWide(v);
        else if (k == "pinnaCustomWavName") cfg.pinnaCustomWavName = v;
        else if (k == "pinnaHotkeyEnabled" || k == "pinnaHotkeyModifiers" || k == "pinnaHotkeyVk") {
            // Legacy v1.3/v1.4 pinna hotkey removed in v1.5; ignore cleanly for backward INI compatibility
        }
        else if (k.size() > 4 && k[0] == 'h' && k[1] == 'p' &&
                 k[2] >= '0' && k[2] < static_cast<char>('0' + static_cast<int>(SceneSlot::Count)) && k[3] == '_') {
            const size_t slotIdx = static_cast<size_t>(k[2] - '0');
            if (parseHeadphoneSceneField(cfg.sceneHeadphones[slotIdx], k.substr(4), v)) {
                anySceneHpLoaded = true;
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
    // Close read handle BEFORE migration may atomically replace `path` via MoveFileExW!
    f.close();

    // Lossless fallback migration from legacy 2-flag Developer Mode (devDisableDirLift / devDirLiftEqLoud)
    // ONLY when none of the new canonical devProto* keys were present in config.ini!
    if (!hasNewDevProtoKey && (hasLegacyDevDisable || hasLegacyDevEqLoud)) {
        if (legacyDevDisableVal) {
            cfg.devActiveIsProto           = true;
            cfg.devProtoSlot.useDirect14   = false;
            cfg.devProtoSlot.roomTailMode  = 2;
            cfg.devProtoSlot.angleEqLoud   = 0;
            cfg.devProtoSlot.angleEqBright = 0;
            cfg.devProtoSlot.obrBright     = true;
            cfg.devProtoSlot.heightAmount  = 0.00f;
            cfg.devProtoSlot.dirLiftDb     = 0.0f;
            cfg.devProtoSlot.gamma         = 0.50f;
            cfg.devProtoSlot.softGs        = true;
        }
        if (hasLegacyDevEqLoud) {
            p.devAutoEqLoud = legacyDevEqLoudVal;
        }
    }

    // Seamless single-pass migration: v<=8 -> v9 -> ... -> v18 (first-principles 0 dB / 0 deg / SoftGS defaults)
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
                    legacyActive.heightAmount = 0.00f;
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
            cfg.hpCalOptStrength = 1.00f;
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

    if (dspTuningVersion < 14) {
        // v14: Additive migration separating global AutoEq (hpCalEq) from per-scene Flavor/Pro-Q EQ (flavorEq).
        // If user had pure manual Pro-Q curves without a bound headphone model, migrate them into Custom scene flavorEq!
        const bool hpBound = !cfg.hpCalSelectedKey.empty() || cfg.hpCalCustomMode;
        if (!hpBound && p.hpCalEqEnabled && p.hpCalPeqCount > 0) {
            bool anyNonFlat = (std::abs(p.hpCalUserPreampDb) > 0.05f);
            for (int i = 0; i < std::clamp(p.hpCalPeqCount, 0, kMaxCustomPeqBands); ++i) {
                if (p.hpCalPeq[i].enabled && std::abs(p.hpCalPeq[i].gainDb) > 0.05f) {
                    anyNonFlat = true;
                    break;
                }
            }
            if (anyNonFlat) {
                auto& dstScene = cfg.blueScenes[static_cast<size_t>(cfg.activeBlueScene)];
                dstScene.flavorEqEnabled = true;
                dstScene.flavorPeqCount = std::clamp(p.hpCalPeqCount, 0, kMaxCustomPeqBands);
                dstScene.flavorUserPreampDb = std::clamp(p.hpCalUserPreampDb, -12.0f, 12.0f);
                for (int i = 0; i < dstScene.flavorPeqCount; ++i) {
                    dstScene.flavorPeq[static_cast<size_t>(i)] = p.hpCalPeq[i];
                }
                p.hpCalEqEnabled = false;
                p.hpCalPeqCount = 0;
                p.hpCalUserPreampDb = 0.0f;
            }
        }
        migrated = true;
    }

    if (dspTuningVersion < 15) {
        // v15: Upgrade old untouched 65% headphone optimization strength default -> 100% (with HF & sub-bass guardrails ON)
        if (std::abs(cfg.hpCalOptStrength - 0.65f) <= 0.005f) {
            cfg.hpCalOptStrength = 1.00f;
            const bool hpBound = !cfg.hpCalSelectedKey.empty() || cfg.hpCalCustomMode;
            if (hpBound && !cfg.hpCalManualModified && cfg.hpCalBaseCount > 0) {
                const int n = std::clamp(cfg.hpCalBaseCount, 0, kMaxCustomPeqBands);
                p.hpCalPeqCount = n;
                for (int i = 0; i < n; ++i) {
                    p.hpCalPeq[i] = cfg.hpCalBaseBands[static_cast<size_t>(i)];
                    p.hpCalPeq[i].gainDb = std::clamp(p.hpCalPeq[i].gainDb, -18.0f, 18.0f);
                }
            }
        }
        if (anySceneHpLoaded) {
            for (auto& sh : cfg.sceneHeadphones) {
                if (std::abs(sh.optStrength - 0.65f) <= 0.005f) {
                    sh.optStrength = 1.00f;
                    const bool shBound = !sh.selectedKey.empty() || sh.customMode;
                    if (shBound && !sh.manualModified && sh.baseCount > 0) {
                        const int n = std::clamp(sh.baseCount, 0, kMaxCustomPeqBands);
                        sh.peqCount = n;
                        for (int i = 0; i < n; ++i) {
                            sh.peq[static_cast<size_t>(i)] = sh.baseBands[static_cast<size_t>(i)];
                            sh.peq[static_cast<size_t>(i)].gainDb =
                                std::clamp(sh.peq[static_cast<size_t>(i)].gainDb, -18.0f, 18.0f);
                        }
                    }
                }
            }
        }
        migrated = true;
    }

    // v16 migration: unify all calibration default strength to 100% (preserving custom ear strength)
    // and scrub legacy headphone manual Preamp now that Headphone page relies purely on auto-loudness!
    if (dspTuningVersion < 16) {
        if (std::abs(p.personalHearingStrength - 0.60f) <= 0.005f) {
            p.personalHearingStrength = 1.00f;
        }
        p.hpCalUserPreampDb = 0.0f;
        migrated = true;
    }

    // v17 migration: Unified WYSIWYG Preamp <-> Auto-Loudness toggle.
    // Preserve any legacy manual Preamp in savedManualPreampDb (and keep userEqSlots' explicit manual Preamp).
    if (dspTuningVersion < 17) {
        for (int i = 0; i < static_cast<int>(SceneSlot::Count); ++i) {
            auto migrateV17Slot = [](SceneProfile& s) noexcept {
                if (std::isfinite(s.flavorUserPreampDb) && std::abs(s.flavorUserPreampDb) >= 0.05f) {
                    s.savedManualPreampDb = std::clamp(s.flavorUserPreampDb, -12.0f, 12.0f);
                    s.flavorUserPreampDb = 0.0f;
                }
                s.eqAutoLoudnessEnabled = true;
            };
            migrateV17Slot(cfg.blueScenes[static_cast<size_t>(i)]);
            migrateV17Slot(cfg.greenScenes[static_cast<size_t>(i)]);
        }
        for (auto& slot : cfg.userEqSlots) {
            if (slot.hasData && std::isfinite(slot.userPreampDb) && std::abs(slot.userPreampDb) >= 0.05f) {
                slot.eqAutoLoudnessEnabled = false;
                slot.userPreampDb = std::clamp(slot.userPreampDb, -12.0f, 12.0f);
            } else {
                slot.eqAutoLoudnessEnabled = true;
                slot.userPreampDb = 0.0f;
            }
        }
        migrated = true;
    }

    // v18 migration: First-principles production defaults (0.0 dB dirLift, 0.0 deg horizon, SoftGS ON).
    // Upgrades ONLY untouched legacy v<=17 defaults so custom user heights & explicit Dev Lab tweaks survive!
    if (dspTuningVersion < 18) {
        for (int i = 0; i < static_cast<int>(SceneSlot::Count); ++i) {
            const auto slot = static_cast<SceneSlot>(i);
            auto migrateV18Height = [slot](SceneProfile& s) noexcept {
                const bool isUntouchedOld = (slot == SceneSlot::Movie)
                    ? (std::abs(s.heightAmount - 0.25f) <= 0.005f || std::abs(s.heightAmount - 0.20f) <= 0.005f)
                    : (std::abs(s.heightAmount - 0.20f) <= 0.005f);
                if (isUntouchedOld) s.heightAmount = 0.00f;
            };
            migrateV18Height(cfg.blueScenes[static_cast<size_t>(i)]);
            migrateV18Height(cfg.greenScenes[static_cast<size_t>(i)]);
        }
        const auto& b = cfg.devBaseSlot;
        const bool isUntouchedV17Base =
            !b.useDirect14 && b.obrBright && !b.softGs &&
            b.angleEqLoud == 0 && b.angleEqBright == 0 &&
            std::abs(b.heightAmount - 0.20f) <= 0.005f &&
            std::abs(b.dirLiftDb - 2.0f) <= 0.01f &&
            std::abs(b.gamma - 0.50f) <= 0.005f;
        if (isUntouchedV17Base) {
            cfg.devBaseSlot = DevLabSlotConfig::factoryBaseline();
        }
        if (cfg.devProtoSlot.useDirect14 && std::abs(cfg.devProtoSlot.heightAmount - 0.20f) <= 0.005f) {
            cfg.devProtoSlot.heightAmount = 0.00f;
        }
        migrated = true;
    }

    // Sync Dev Lab A/B slot -> live SpatialParams STRICTLY AFTER v18 migration settles!
    syncActiveDevSlotToParams(cfg);

    // Unconditional invariant on EVERY load (including hand-edited INI):
    // when eqAutoLoudnessEnabled == true, flavorUserPreampDb MUST be 0.0 dB so no stale offset stacks!
    auto enforceAutoLoudInvariant = [](SceneProfile& s) noexcept {
        if (!std::isfinite(s.flavorUserPreampDb)) s.flavorUserPreampDb = 0.0f;
        s.flavorUserPreampDb = std::clamp(s.flavorUserPreampDb, -12.0f, 12.0f);
        if (!std::isfinite(s.savedManualPreampDb)) s.savedManualPreampDb = 0.0f;
        s.savedManualPreampDb = std::clamp(s.savedManualPreampDb, -12.0f, 12.0f);
        if (s.eqAutoLoudnessEnabled) {
            if (std::abs(s.flavorUserPreampDb) >= 0.05f) {
                if (std::abs(s.savedManualPreampDb) < 0.05f) {
                    s.savedManualPreampDb = s.flavorUserPreampDb;
                }
                s.flavorUserPreampDb = 0.0f;
            }
        }
    };
    for (int i = 0; i < static_cast<int>(SceneSlot::Count); ++i) {
        enforceAutoLoudInvariant(cfg.blueScenes[static_cast<size_t>(i)]);
        enforceAutoLoudInvariant(cfg.greenScenes[static_cast<size_t>(i)]);
    }
    for (auto& slot : cfg.userEqSlots) {
        if (!std::isfinite(slot.userPreampDb)) slot.userPreampDb = 0.0f;
        slot.userPreampDb = std::clamp(slot.userPreampDb, -12.0f, 12.0f);
        if (slot.eqAutoLoudnessEnabled) slot.userPreampDb = 0.0f;
    }

    // One-time orthogonal migration for commercial IMAX/Dolby Cinema upgrade (r0: 3.0 m -> 4.5 m)
    // Keeps dspTuningVersion=17 intact while upgrading ONLY untouched legacy 3.0 m Movie / 3A Cinema defaults!
    if (!cinemaRefMigrated) {
        auto migrateOldCinemaDefault = [](SceneProfile& s, bool requireAmbient) noexcept -> bool {
            if (s.virtualRoom == VirtualRoom::CinemaHall &&
                (!requireAmbient || s.roomProfile == RoomProfile::Ambient) &&
                std::abs(s.listeningDistanceM - 3.0f) <= 0.02f) {
                s.listeningDistanceM = virtualRoomDefaultDistanceM(VirtualRoom::CinemaHall);
                return true;
            }
            return false;
        };
        const size_t movIdx = static_cast<size_t>(SceneSlot::Movie);
        const size_t gamIdx = static_cast<size_t>(SceneSlot::Game);
        if (migrateOldCinemaDefault(cfg.blueScenes[movIdx], false)) migrated = true;
        if (migrateOldCinemaDefault(cfg.greenScenes[movIdx], false)) migrated = true;
        if (migrateOldCinemaDefault(cfg.blueScenes[gamIdx], true)) migrated = true;
        if (migrateOldCinemaDefault(cfg.greenScenes[gamIdx], true)) migrated = true;
    }

    // Ensure every scene slot has at least the 10-band flat starter EQ (never opens an empty Pro-Q canvas!)
    auto ensureStarterTenBand = [](SceneProfile& s) noexcept {
        if (s.flavorPeqCount <= 0) {
            s.flavorPeqCount = kNumGraphicEqBands;
            for (int i = 0; i < kMaxCustomPeqBands; ++i) {
                s.flavorPeq[static_cast<size_t>(i)] = (i < kNumGraphicEqBands)
                    ? PeqBandSpec{ true, 0, kGraphicEqFreqs[i], 0.0f, 1.41f }
                    : PeqBandSpec{};
            }
        }
    };
    for (int i = 0; i < static_cast<int>(SceneSlot::Count); ++i) {
        ensureStarterTenBand(cfg.blueScenes[static_cast<size_t>(i)]);
        ensureStarterTenBand(cfg.greenScenes[static_cast<size_t>(i)]);
        auto& bs = cfg.blueScenes[static_cast<size_t>(i)];
        auto& gs = cfg.greenScenes[static_cast<size_t>(i)];
        bs.listeningDistanceM = clampListeningDistanceM(bs.virtualRoom, bs.listeningDistanceM);
        gs.listeningDistanceM = clampListeningDistanceM(gs.virtualRoom, gs.listeningDistanceM);
    }

    // ALWAYS boot into Blue plane (bridge hasn't detected native 5.1/7.1 yet; tickPeriodic switches
    // to greenScenes within ~150ms if a 5.1/7.1 source is live!).
    applySceneProfile(cfg.params, cfg.blueScenes[static_cast<size_t>(cfg.activeBlueScene)]);
    cfg.params.workshopEnabled = (cfg.activeBlueScene == SceneSlot::Workshop);

    // Sync per-scene headphone slots (backward-compatible: old config.ini mirrors global headphone to all 5 scenes)
    if (cfg.hpCalApplyAllScenes || !anySceneHpLoaded) {
        mirrorLiveHeadphoneToAllScenes(cfg);
    } else {
        applyHeadphoneConfig(cfg, cfg.sceneHeadphones[static_cast<size_t>(cfg.activeBlueScene)]);
    }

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
        if (cfg.hpCalApplyAllScenes) {
            mirrorLiveHeadphoneToAllScenes(cfg);
        } else {
            captureHeadphoneConfig(cfg.sceneHeadphones[static_cast<size_t>(cfg.activeBlueScene)], cfg);
        }
    }
    if (cfg.hpCalRecentKeys.empty() && !cfg.hpCalSelectedKey.empty()) {
        cfg.hpCalRecentKeys.push_back(cfg.hpCalSelectedKey);
    }

    // Persist migrated config ONLY AFTER all scene/headphone/distance sanitizers have settled,
    // and STRICTLY BEFORE reading live host HKCU launchAtLogin registry state!
    if (migrated && persistMigration) {
        saveToPath(path, cfg);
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
