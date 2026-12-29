#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <string>

#include "dsp/spatial_types.h"

namespace spatial {

// Scene-aware authoritative EQ preset catalog (pure POD, zero ImGui/Win32 deps).
// Red Team #2 [CRITICAL-6] hardened:
//  - Oratory1990 / Apple 10-band / ISO 226 / GadgetryTech-Sonar disciplined parametric curves
//    (4-6 smooth low-Q bands: LS/HS Q=0.71, PK Q=0.75..1.35)
//  - Safe headroom under WideStage3OA + OBR Ambient (+1.5 dB @ 5.5k / +1.8 dB @ 7.6k):
//    never boosts >5 kHz by more than +2.0 dB (Q<=1.2), zero sibilance & zero pinna collapse!
enum class EqPresetId : int {
    None = 0, // Flat / Off

    // ---- Music Genres (4 primary Dolby tiles + 6 extended library items) ----
    MusicPop = 1,          // 流行 (Apple Pop / modern vocal-forward smile)
    MusicVocalAcg = 2,     // 人声/ACG (Apple Vocal Booster disciplined for bright female/anime vocals)
    MusicRockEdm = 3,      // 摇滚/电音 (Apple Rock/Electronic tight punchy V-shape)
    MusicClassicalJazz = 4,// 古典/爵士 (Apple Jazz/Classical warm body + airy strings)
    MusicAcoustic = 5,     // 民谣/原声 (Apple Acoustic natural guitar/wood warmth)
    MusicRnbHiphop = 6,    // R&B/说唱 (Oratory1990 105Hz sub-bass shelf, clean vocal pocket)
    MusicBassBoost = 7,    // 动感低音 (Oratory1990 clean 100Hz Low Shelf + 250Hz de-mud)
    MusicWarm = 8,         // 温暖耐听 (Dolby Warm / Oratory tilt: +low shelf, gentle HF de-sibilance)
    MusicDetailed = 9,     // 细腻解析 (Dolby Detailed / crisp air without >5k fatigue)
    MusicLateNight = 10,   // 深夜等响 (ISO 226 low-SPL contour: subtle bass & speech lift)

    // ---- Movie Tones (4 primary Dolby tiles, smart-linked with 观影风格) ----
    MovieCinema = 11,      // 影院震撼 (Controlled sub-bass authority + clean mids)
    MovieDialogue = 12,    // 人声对白 (Rumble cut + 2.5 kHz consonant intelligibility)
    MovieLive = 13,        // 演唱会 Live (Venue warmth + airy crowd/cymbal shimmer)
    MovieLateNight = 14,   // 深夜等响 (ISO 226 headphone whisper-volume warmth & speech + fatigue cut)

    // ---- Popular Games (4 primary Dolby tiles + 6 extended competitive games) ----
    GameCs2 = 15,          // CS2 (GadgetryTech/Sonar: rumble cut + 220Hz body + 2.8kHz scuff + 6k AK tame)
    GameValorant = 16,     // 瓦罗兰特 (Sonar Valorant: ability de-clutter + 2.2k/4.2k footsteps/spike)
    GamePubg = 17,         // PUBG (Sonar PUBG: heavy vehicle/plane <110Hz cut + 3.2k steps + 7.5k gunshot guard)
    GameAaaCinema = 18,    // 3A 影院 (Oratory warm immersive cinematic low-end + airy ambiance)
    GameApex = 19,         // Apex 英雄 (Mid-chaos scoop + 3.2kHz zipline/shield/footstep clarity)
    GameDeltaForce = 20,   // 三角洲行动 (Tactical extraction: sub-rumble trim + 2.6k-4k footstep focus)
    GameTarkov = 21,       // 逃离塔科夫 (Wind/ambient rumble cut + crisp 2.5k-4.5k bush/gravel cues)
    GameRainbow6 = 22,     // 彩虹六号 (Tight 95Hz roll-off + 1.8k-3.8k close-quarter wall/floor cues)
    GameNaraka = 23,       // 永劫无间 (Crisp clash/parry 2.5k-4.5k chime + controlled low-end punch)
    GameMoba = 24,         // MOBA 清晰 (Balanced midrange skill/callout focus, zero listening fatigue)

    Count = 25
};

enum class EqPresetGroup : int {
    Music = 0,
    Movie = 1,
    Game = 2
};

struct EqPresetDef {
    EqPresetId id = EqPresetId::None;
    EqPresetGroup group = EqPresetGroup::Music;
    const char* shortLabel = "";   // Fits cleanly inside 89..130 dp Dolby tile (<= 4 CJK chars)
    const char* fullLabel = "";    // Full name for dropdown / Pro-Q badge
    const char* sourceHint = "";   // Honest acoustic attribution shown in tooltip
    int bandCount = 0;
    std::array<PeqBandSpec, 6> bands{};
};

// User-saved private Custom EQ slot (stored in AppConfig, NEVER inside POD SpatialParams!)
struct UserEqSlot {
    std::string name;
    bool hasData = false;
    int bandCount = 0;
    bool eqAutoLoudnessEnabled = true;
    float userPreampDb = 0.0f;
    std::array<PeqBandSpec, kMaxCustomPeqBands> bands{};
};

namespace eq_presets {

inline const std::array<EqPresetDef, static_cast<size_t>(EqPresetId::Count)>& catalog() noexcept {
    static const std::array<EqPresetDef, static_cast<size_t>(EqPresetId::Count)> kDefs = {{
        // 0: None (Flat)
        { EqPresetId::None, EqPresetGroup::Music, "原声", "原声平坦", "0 dB 直通", 0, {} },

        // ---- MUSIC GENRES ----
        // 1: Pop (Apple Pop / Oratory disciplined: tight bass + forward vocal pop presence)
        { EqPresetId::MusicPop, EqPresetGroup::Music, "流行", "流行 (Pop)",
          "参考 Apple 10 段流行曲线与 Oratory 宽 Q 优化：节奏明快、主唱靠前", 4, {{
            { true, 1,  95.0f, +2.2f, 0.71f },
            { true, 0, 280.0f, -1.2f, 0.90f },
            { true, 0, 2400.0f, +2.0f, 1.00f },
            { true, 2, 9000.0f, +1.5f, 0.71f }
        }} },

        // 2: Vocal / ACG (Apple Vocal Booster refined: crisp female/anime vocals, zero nasal honk)
        { EqPresetId::MusicVocalAcg, EqPresetGroup::Music, "人声ACG", "人声 / ACG",
          "参考 Apple Vocal Booster 精调：轻收低频闷声，突出清澈人声与齿音保护", 4, {{
            { true, 1, 100.0f, -1.5f, 0.71f },
            { true, 0, 260.0f, -1.5f, 0.95f },
            { true, 0, 2200.0f, +2.8f, 0.95f },
            { true, 0, 6200.0f, -1.0f, 1.30f }
        }} },

        // 3: Rock / Electronic (Apple Rock + Electronic punchy V-shape, zero >5k harshness)
        { EqPresetId::MusicRockEdm, EqPresetGroup::Music, "摇滚电音", "摇滚 / 电音",
          "参考 Apple 摇滚与电音曲线：紧凑鼓点低频 + 吉他/合成器张力，中低频去浑浊", 4, {{
            { true, 1,  95.0f, +3.2f, 0.71f },
            { true, 0, 380.0f, -1.8f, 0.85f },
            { true, 0, 3200.0f, +1.8f, 1.05f },
            { true, 2, 9500.0f, +1.8f, 0.71f }
        }} },

        // 4: Classical / Jazz (Apple Jazz/Classical warm wooden body + airy string extension)
        { EqPresetId::MusicClassicalJazz, EqPresetGroup::Music, "古典爵士", "古典 / 爵士",
          "参考 Apple 古典与爵士曲线：温润弦乐与木管厚度，保留厅堂空气感", 4, {{
            { true, 1, 110.0f, +2.0f, 0.71f },
            { true, 0, 650.0f, -1.4f, 0.90f },
            { true, 0, 3600.0f, +1.2f, 1.00f },
            { true, 2, 10000.0f, +1.8f, 0.71f }
        }} },

        // 5: Acoustic / Folk
        { EqPresetId::MusicAcoustic, EqPresetGroup::Music, "民谣原声", "民谣 / 原声",
          "参考 Apple Acoustic：自然原声吉他泛音与轻柔中低频厚度", 4, {{
            { true, 1, 120.0f, +1.8f, 0.71f },
            { true, 0, 520.0f, -1.0f, 0.90f },
            { true, 0, 2800.0f, +1.4f, 1.00f },
            { true, 2, 9500.0f, +1.4f, 0.71f }
        }} },

        // 6: R&B / Hip-Hop
        { EqPresetId::MusicRnbHiphop, EqPresetGroup::Music, "R&B说唱", "R&B / 说唱",
          "参考 Oratory1990 105 Hz 低架：下潜弹性充沛且不糊说唱人声", 4, {{
            { true, 1, 105.0f, +3.5f, 0.71f },
            { true, 0, 260.0f, -1.4f, 0.95f },
            { true, 0, 1800.0f, +1.2f, 1.05f },
            { true, 2, 8500.0f, +1.0f, 0.71f }
        }} },

        // 7: Clean Bass Boost (Oratory1990 preference low shelf)
        { EqPresetId::MusicBassBoost, EqPresetGroup::Music, "动感低音", "动感低音 (Oratory)",
          "参考 Oratory1990 偏好低频架：纯净弹性下潜，不遮蔽中频人声", 3, {{
            { true, 1, 100.0f, +3.5f, 0.71f },
            { true, 0, 250.0f, -1.0f, 1.00f },
            { true, 2, 9000.0f, +0.5f, 0.71f }
        }} },

        // 8: Warm / Smooth (Dolby Warm / Oratory tilt)
        { EqPresetId::MusicWarm, EqPresetGroup::Music, "温暖耐听", "温暖耐听",
          "参考 Dolby Warm / Oratory 暖声斜率：柔和久听不累、缓解齿音干刺", 3, {{
            { true, 1, 115.0f, +2.5f, 0.71f },
            { true, 0, 3200.0f, -1.0f, 0.90f },
            { true, 2, 7000.0f, -2.0f, 0.71f }
        }} },

        // 9: Detailed / Crisp (Dolby Detailed)
        { EqPresetId::MusicDetailed, EqPresetGroup::Music, "细腻解析", "细腻解析",
          "参考 Dolby Detailed：收紧中低频浑浊，增强乐器微细节与通透感", 4, {{
            { true, 1,  90.0f, -0.8f, 0.71f },
            { true, 0, 300.0f, -1.5f, 0.90f },
            { true, 0, 3500.0f, +1.8f, 1.00f },
            { true, 2, 10000.0f, +2.0f, 0.71f }
        }} },

        // 10: Music Late Night (ISO 226 low-SPL)
        { EqPresetId::MusicLateNight, EqPresetGroup::Music, "深夜等响", "深夜等响 (ISO 226)",
          "参考 ISO 226 等响曲线：小音量听歌时温和补足低频氛围与人声清晰度", 3, {{
            { true, 1,  85.0f, +2.5f, 0.71f },
            { true, 0, 2400.0f, +1.4f, 0.95f },
            { true, 2, 8500.0f, +1.0f, 0.71f }
        }} },

        // ---- MOVIE TONES ----
        // 11: Movie Cinema
        { EqPresetId::MovieCinema, EqPresetGroup::Movie, "影院震撼", "影院震撼",
          "适度增强影院超低频氛围，收紧中低频轰鸣，保持宏大临场感", 3, {{
            { true, 1,  90.0f, +2.8f, 0.71f },
            { true, 0, 260.0f, -1.2f, 0.95f },
            { true, 2, 8500.0f, +1.2f, 0.71f }
        }} },

        // 12: Movie Dialogue (Red Team #2 verified)
        { EqPresetId::MovieDialogue, EqPresetGroup::Movie, "人声对白", "人声对白清晰",
          "衰减低频环境轰鸣 + 精准突出 2.5 kHz 对白辅音清晰度 + 7 kHz 柔化齿音", 3, {{
            { true, 1, 110.0f, -2.5f, 0.71f },
            { true, 0, 2500.0f, +2.8f, 0.85f },
            { true, 0, 7000.0f, -1.0f, 1.20f }
        }} },

        // 13: Concert Live
        { EqPresetId::MovieLive, EqPresetGroup::Movie, "现场Live", "演唱会 Live",
          "保留鼓点与厅堂低频厚度，提升主唱临场与现场空气泛音", 4, {{
            { true, 1, 100.0f, +2.2f, 0.71f },
            { true, 0, 350.0f, -1.2f, 0.90f },
            { true, 0, 2800.0f, +1.6f, 1.00f },
            { true, 2, 9500.0f, +1.8f, 0.71f }
        }} },

        // 14: Movie Late Night (Red Team #2 ISO 226 headphone whisper tuning)
        { EqPresetId::MovieLateNight, EqPresetGroup::Movie, "深夜等响", "深夜护耳等响",
          "针对耳机小音量观影：ISO 226 温和补暖 + 提亮低音量对白 + 衰减刺耳高频", 3, {{
            { true, 1,  90.0f, +2.0f, 0.71f },
            { true, 0, 2400.0f, +1.8f, 0.90f },
            { true, 2, 7500.0f, -1.8f, 0.71f }
        }} },

        // ---- POPULAR GAMES (GadgetryTech / SteelSeries Sonar disciplined, pinna-safe) ----
        // 15: CS2
        { EqPresetId::GameCs2, EqPresetGroup::Game, "CS2", "CS2 · 反恐精英 2",
          "参考 GadgetryTech / Sonar CS2：削减爆破轰鸣，突出 2.8 kHz 砂石脚步与压枪保护", 4, {{
            { true, 1,  95.0f, -3.5f, 0.71f },
            { true, 0, 220.0f, +1.5f, 1.20f },
            { true, 0, 2800.0f, +3.0f, 1.00f },
            { true, 0, 6000.0f, -1.5f, 1.40f }
        }} },

        // 16: Valorant
        { EqPresetId::GameValorant, EqPresetGroup::Game, "瓦罗兰特", "瓦罗兰特 (Valorant)",
          "参考 Sonar Valorant：净化技能低中频干扰，强化 2.2k/4.2k 脚步与下包拆包声", 4, {{
            { true, 1, 110.0f, -3.5f, 0.71f },
            { true, 0, 2200.0f, +2.5f, 0.90f },
            { true, 0, 4200.0f, +2.0f, 1.20f },
            { true, 0, 7500.0f, -1.5f, 1.30f }
        }} },

        // 17: PUBG
        { EqPresetId::GamePubg, EqPresetGroup::Game, "PUBG", "PUBG · 绝地求生",
          "参考 Sonar PUBG：大幅削弱载具/飞机轰鸣，突出草地脚步并保护高音量枪声耳朵", 3, {{
            { true, 1, 110.0f, -4.5f, 0.71f },
            { true, 0, 3200.0f, +3.0f, 1.00f },
            { true, 0, 7500.0f, -2.0f, 1.20f }
        }} },

        // 18: 3A Cinema
        { EqPresetId::GameAaaCinema, EqPresetGroup::Game, "3A 影院", "3A 大作 · 沉浸影院",
          "适合黑神话 / 赛博朋克 / 艾尔登法环：浑厚史诗低频与开阔环境细节", 3, {{
            { true, 1,  95.0f, +2.5f, 0.71f },
            { true, 0, 280.0f, -1.0f, 1.00f },
            { true, 2, 8500.0f, +1.5f, 0.71f }
        }} },

        // 19: Apex Legends
        { EqPresetId::GameApex, EqPresetGroup::Game, "Apex", "Apex 英雄",
          "参考 Sonar Apex：削减混战中频堆叠，突出滑铲、绳索与破甲音效", 4, {{
            { true, 1, 100.0f, -3.0f, 0.71f },
            { true, 0, 950.0f, -1.5f, 1.10f },
            { true, 0, 3400.0f, +3.0f, 1.00f },
            { true, 0, 7200.0f, -1.5f, 1.25f }
        }} },

        // 20: Delta Force
        { EqPresetId::GameDeltaForce, EqPresetGroup::Game, "三角洲", "三角洲行动",
          "搜打撤战术听音：收紧炮火载具低频，聚焦 2.6–4 kHz 脚步与开关门线索", 4, {{
            { true, 1, 105.0f, -3.5f, 0.71f },
            { true, 0, 250.0f, +1.0f, 1.10f },
            { true, 0, 3000.0f, +3.0f, 0.95f },
            { true, 0, 6800.0f, -1.5f, 1.30f }
        }} },

        // 21: Escape from Tarkov
        { EqPresetId::GameTarkov, EqPresetGroup::Game, "塔科夫", "逃离塔科夫",
          "压低风噪与环境低频，精准捕捉灌木摩擦、换弹与远距微弱脚步", 4, {{
            { true, 1, 120.0f, -4.0f, 0.71f },
            { true, 0, 400.0f, -1.2f, 1.00f },
            { true, 0, 3200.0f, +3.2f, 0.95f },
            { true, 0, 7500.0f, -1.8f, 1.25f }
        }} },

        // 22: Rainbow Six Siege
        { EqPresetId::GameRainbow6, EqPresetGroup::Game, "彩虹六号", "彩虹六号：围攻",
          "针对室内隔墙/楼层听声辨位：紧致低频 + 1.8–3.8 kHz 近距脚步强化", 4, {{
            { true, 1,  95.0f, -3.0f, 0.71f },
            { true, 0, 200.0f, +1.2f, 1.15f },
            { true, 0, 2600.0f, +2.8f, 0.95f },
            { true, 0, 6500.0f, -1.2f, 1.30f }
        }} },

        // 23: Naraka: Bladepoint
        { EqPresetId::GameNaraka, EqPresetGroup::Game, "永劫无间", "永劫无间",
          "清晰呈现蓄力叮声、振刀与飞索方位，同时保留打击低频质感", 3, {{
            { true, 1,  95.0f, +1.2f, 0.71f },
            { true, 0, 3200.0f, +2.6f, 1.00f },
            { true, 0, 7200.0f, -1.2f, 1.30f }
        }} },

        // 24: MOBA Clarity
        { EqPresetId::GameMoba, EqPresetGroup::Game, "MOBA", "MOBA 团战清晰",
          "适合 LOL / DOTA2：团战技能音轨分离更清晰，长时间排位不累耳", 3, {{
            { true, 1, 100.0f, -1.2f, 0.71f },
            { true, 0, 2400.0f, +1.8f, 0.90f },
            { true, 2, 7500.0f, -1.0f, 0.71f }
        }} }
    }};
    return kDefs;
}

inline const EqPresetDef& get(EqPresetId id) noexcept {
    const int idx = std::clamp(static_cast<int>(id), 0, static_cast<int>(EqPresetId::Count) - 1);
    return catalog()[static_cast<size_t>(idx)];
}

inline bool isMusicPreset(EqPresetId id) noexcept {
    return id >= EqPresetId::MusicPop && id <= EqPresetId::MusicLateNight;
}

inline bool isMoviePreset(EqPresetId id) noexcept {
    return id >= EqPresetId::MovieCinema && id <= EqPresetId::MovieLateNight;
}

inline bool isGamePreset(EqPresetId id) noexcept {
    return id >= EqPresetId::GameCs2 && id <= EqPresetId::GameMoba;
}

// Analytical RBJ/TPT magnitude response in dB at `freqHz` for fast UI mini-curve rendering (zero ImGui deps!).
inline float evalBandsMagDb(const PeqBandSpec* bands, int count, float freqHz, double sampleRate = 48000.0) noexcept {
    if (!bands || count <= 0) return 0.0f;
    constexpr double kPi = 3.14159265358979323846;
    const double fs = std::clamp(sampleRate, 22050.0, 192000.0);
    const double f = std::clamp(static_cast<double>(freqHz), 20.0, fs * 0.45);
    const double t = std::tan(kPi * f / fs);
    const double t2 = t * t;
    double totalSq = 1.0;

    for (int i = 0; i < count; ++i) {
        const auto& b = bands[i];
        if (!b.enabled || !std::isfinite(b.freqHz) || !std::isfinite(b.gainDb) || !std::isfinite(b.q)) continue;
        if (std::abs(b.gainDb) < 1e-4f) continue;

        const double fc = std::clamp(static_cast<double>(b.freqHz), 20.0, fs * 0.45);
        const double A  = std::pow(10.0, std::clamp(static_cast<double>(b.gainDb), -18.0, 18.0) / 40.0);
        const double qMin = (b.type == 0) ? 0.30 : 0.40;
        const double qMax = (b.type == 0) ? 12.0 : 2.0;
        const double Q  = std::clamp(static_cast<double>(b.q), qMin, qMax);

        double g = std::tan(kPi * fc / fs);
        double k = 1.0 / Q;
        double m0 = 1.0, m1 = 0.0, m2 = 0.0;
        if (b.type == 0) {
            k = 1.0 / (Q * A);
            m0 = 1.0; m1 = k * (A * A - 1.0); m2 = 0.0;
        } else if (b.type == 1) {
            g /= std::sqrt(A);
            k = 1.0 / Q;
            m0 = 1.0; m1 = k * (A - 1.0); m2 = A * A - 1.0;
        } else {
            g *= std::sqrt(A);
            k = 1.0 / Q;
            m0 = A * A; m1 = k * (1.0 - A) * A; m2 = 1.0 - A * A;
        }

        const double g2 = g * g;
        const double dRe = g2 - t2;
        const double dIm = g * k * t;
        const double nRe = m0 * g2 + m2 * g2 - m0 * t2;
        const double nIm = (m0 * k + m1) * g * t;
        const double den = dRe * dRe + dIm * dIm;
        if (den > 1e-30) {
            totalSq *= (nRe * nRe + nIm * nIm) / den;
        }
    }
    return static_cast<float>(10.0 * std::log10(std::max(totalSq, 1e-12)));
}

inline void samplePresetMiniCurve(EqPresetId id, float* outDb, int numPts) noexcept {
    if (!outDb || numPts <= 1) return;
    const auto& def = get(id);
    if (def.bandCount <= 0) {
        for (int i = 0; i < numPts; ++i) outDb[i] = 0.0f;
        return;
    }
    const double logMin = std::log(30.0);
    const double logMax = std::log(16000.0);
    for (int i = 0; i < numPts; ++i) {
        const double u = static_cast<double>(i) / static_cast<double>(numPts - 1);
        const float f = static_cast<float>(std::exp(logMin + (logMax - logMin) * u));
        outDb[i] = evalBandsMagDb(def.bands.data(), def.bandCount, f, 48000.0);
    }
}

inline void applyPresetToPeq(EqPresetId id, PeqBandSpec* dstBands, int& dstCount) noexcept {
    if (!dstBands) return;
    const auto& def = get(id);
    dstCount = std::clamp(def.bandCount, 0, kMaxCustomPeqBands);
    for (int i = 0; i < kMaxCustomPeqBands; ++i) {
        dstBands[i] = (i < dstCount) ? def.bands[static_cast<size_t>(i)] : PeqBandSpec{};
    }
}

}  // namespace eq_presets

}  // namespace spatial
