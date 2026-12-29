#include "app/workshop_presets.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>

#include "app/config_store.h"
#include "audio/audio_device.h"
#include "dsp/workshop_sandbox.h"

namespace spatial {

namespace {

static std::string formatCompactFloat(float v) {
    char buf[32];
    if (std::abs(v - std::round(v)) < 1e-4f && std::abs(v) < 100000.0f) {
        std::snprintf(buf, sizeof(buf), "%.0f", std::round(v));
    } else {
        std::snprintf(buf, sizeof(buf), "%.3f", v);
        std::string s(buf);
        while (s.size() > 1 && s.back() == '0') s.pop_back();
        if (!s.empty() && s.back() == '.') s.push_back('0');
        return s;
    }
    return std::string(buf);
}

static std::wstring sanitizeFileNameW(const std::string& utf8Title) {
    std::wstring w = AudioDeviceManager::utf8ToWide(utf8Title);
    std::wstring out;
    out.reserve(w.size());
    for (wchar_t c : w) {
        if (c == L'\\' || c == L'/' || c == L':' || c == L'*' ||
            c == L'?'  || c == L'"' || c == L'<' || c == L'>' || c == L'|') {
            out.push_back(L'_');
        } else if (c >= 32) {
            out.push_back(c);
        }
    }
    while (!out.empty() && (out.back() == L' ' || out.back() == L'.')) out.pop_back();
    if (out.empty()) out = L"custom_effect";
    if (out.size() > 48) out.resize(48);
    return out;
}

}  // namespace

const std::vector<WorkshopPresetEntry>& getBuiltinWorkshopPresets() {
    static const std::vector<WorkshopPresetEntry> kPresets = {
        // 1. Default Flagship: Classic 8D Dual Speaker Orbit (60° focused sweet spot, brisk speed!)
        {
            "builtin_8d_cruise",
            "颅内双箱巡航",
            "双箱 8D",
            "SpatialStage 官方",
            "空间轨迹",
            "两只虚拟监听音箱以 60° 黄金夹角绕头顺时针丝滑旋转，定位鲜明带感不晕不爆音。",
            R"SSFX(-- @ssfx: 1.0
-- @title: 颅内双箱巡航
-- @author: SpatialStage 官方
-- @category: 空间轨迹
-- @desc: 两只虚拟监听音箱以 60° 黄金夹角绕头顺时针丝滑旋转，定位鲜明带感不晕不爆音。

param("speed",  "旋转速度 (圈/秒)", 0.32, -0.90, 0.90)
param("spread", "音箱夹角 (度)",    60,    30,   180)
param("elev",   "轨道仰角 (度)",    6.0,  -30.0, 55.0)
param("room",   "空间混响融合",     0.65,  0.0,  1.0)

local phase = 0

function update(t, dt, meter, out)
    phase = (phase - dt * p.speed * 360.0) % 360.0
    local half = p.spread * 0.5
    -- 夹角收窄时自动微调增益，保证 30°~180° 全程等响对齐默认听感
    local norm = math.lerp(0.76, 0.92, math.clamp((p.spread - 30.0) / 90.0, 0.0, 1.0))
    out.add("L", phase + half, p.elev, norm, { room = p.room })
    out.add("R", phase - half, p.elev, norm, { room = p.room })
end
)SSFX",
            true,
            L""
        },

        // 2. Vocal-Locked 3D Orbit
        {
            "builtin_vocal_orbit",
            "人声锁定 · 3D 星轨",
            "人声星轨",
            "SpatialStage 官方",
            "空间轨迹",
            "主唱稳居正前不晕头，左右伴奏沿头顶 ∞ 字立体星轨丝滑环绕。",
            R"SSFX(-- @ssfx: 1.0
-- @title: 人声锁定 · 3D 星轨
-- @author: SpatialStage 官方
-- @category: 空间轨迹
-- @desc: 主唱稳居正前不晕头，左右伴奏沿头顶 ∞ 字立体星轨丝滑环绕。

param("speed", "星轨速度 (圈/秒)", 0.26, 0.04, 0.80)
param("elev",  "头顶仰角 (度)",    34.0, 0.0,  65.0)
param("width", "环绕跨度 (度)",    110,  45,   150)
param("vocal", "人声聚焦增益",     0.94, 0.60, 1.40)

local phase = 0

function update(t, dt, meter, out)
    phase = (phase + dt * p.speed * 360.0) % 360.0
    local rad = math.rad(phase)
    local az  = math.sin(rad) * p.width
    local el  = p.elev * math.sin(rad * 2.0)

    out.add("C",     0,       0,            p.vocal)
    out.add("SideL", az + 32, math.max(-15, el + p.elev * 0.45), 0.94)
    out.add("SideR", az - 32, math.max(-15, -el + p.elev * 0.45), 0.94)
    out.add("DiffL",  120,    22,           0.52)
    out.add("DiffR", -120,    22,           0.52)
end
)SSFX",
            true,
            L""
        },

        // 3. Beat-Reactive Breathing Soundstage
        {
            "builtin_beat_breath",
            "鼓点呼吸声场",
            "鼓点呼吸",
            "SpatialStage 官方",
            "律动联动",
            "底鼓重击瞬间声场向两侧与脑后澎湃扩张，安静主歌自然收拢贴耳。",
            R"SSFX(-- @ssfx: 1.0
-- @title: 鼓点呼吸声场
-- @author: SpatialStage 官方
-- @category: 律动联动
-- @desc: 底鼓重击瞬间声场向两侧与脑后澎湃扩张，安静主歌自然收拢贴耳。

param("base_deg", "基础宽度 (度)",  52,   30,   95)
param("expand",   "鼓点扩张幅度",   72,   0,    95)
param("punch",    "脑后重拍冲击",   0.70, 0.0,  1.30)
param("lift",     "高潮仰角抬升",   22,   0,    55)

local env = 0

function update(t, dt, meter, out)
    local tgt = meter.bass
    local rate = (tgt > env) and 18.0 or 5.5
    env = env + (tgt - env) * math.min(1.0, dt * rate)

    local w  = math.clamp(p.base_deg + env * p.expand, 25, 145)
    local el = env * p.lift
    local rearG = 0.30 + meter.onset * p.punch

    out.add("C",     0,    0,       0.92)
    out.add("SideL",  w,   el,      0.95)
    out.add("SideR", -w,   el,      0.95)
    out.add("DiffL",  140, 18 + el, rearG)
    out.add("DiffR", -140, 18 + el, rearG)
end
)SSFX",
            true,
            L""
        },

        // 4. Desk Vintage Radio (Lo-Fi Physical Illusion)
        {
            "builtin_desk_radio",
            "桌角老式收音机",
            "桌面收音",
            "SpatialStage 官方",
            "物理临场",
            "把音乐变成右前方 45 度书桌上一台温暖泛黄的木壳晶体管小收音机。",
            R"SSFX(-- @ssfx: 1.0
-- @title: 桌角老式收音机
-- @author: SpatialStage 官方
-- @category: 物理临场
-- @desc: 把音乐变成右前方 45 度书桌上一台温暖泛黄的木壳晶体管小收音机。

param("angle", "摆放方位 (度)", -45,  -120, 120)
param("retro", "复古滤波质感",  0.70,  0.0, 1.0)
param("room",  "桌面房间距离",  0.82,  0.0, 1.0)

function update(t, dt, meter, out)
    out.bassBypass(false)
    local hpf = math.lerp(120, 420,  p.retro)
    local lpf = math.lerp(9500, 2900, p.retro)
    local dly = p.room * 4.5
    local comp = math.lerp(1.02, 1.38, p.retro)
    out.add("Mono", p.angle, -14, comp, {
        hpf = hpf,
        lpf = lpf,
        room = p.room,
        delayMs = dly
    })
end
)SSFX",
            true,
            L""
        },

        // 5. Cinema Row 8 Off-Left Seat (Fixed 2.0 orthogonal energy parity!)
        {
            "builtin_cinema_row8",
            "影院八排偏左座",
            "影院偏座",
            "SpatialStage 官方",
            "物理临场",
            "还原电影院第 8 排靠左走道微偏视角、非对称哈斯声程差与影厅大厅包围感。",
            R"SSFX(-- @ssfx: 1.0
-- @title: 影院八排偏左座
-- @author: SpatialStage 官方
-- @category: 物理临场
-- @desc: 还原电影院第 8 排靠左走道微偏视角、非对称哈斯声程差与影厅大厅包围感。

param("seat_off", "偏左坐席视角 (度)", 14,   -30, 30)
param("row",      "观影排数 (距离)",    8,    3,  16)
param("hall",     "影厅环绕包围",       0.78, 0.2, 1.3)

function update(t, dt, meter, out)
    out.room("reverberant")
    local off  = p.seat_off
    local span = math.lerp(42, 22, (p.row - 3.0) / 13.0)
    local dtMs = math.abs(off) * 0.14
    local dL   = (off >= 0) and 4.0 or (4.0 + dtMs)
    local dR   = (off >= 0) and (4.0 + dtMs) or 4.0

    out.add("C",     -off,        8,  0.92, { room = 0.86, delayMs = 5.0 + dtMs * 0.4 })
    out.add("SideL", span - off,  8,  0.86, { room = 0.88, delayMs = dL })
    out.add("SideR",-span - off,  8,  0.82, { room = 0.88, delayMs = dR })
    out.add("DiffL",  115,        20, 0.68 * p.hall, { room = 1.0, delayMs = 15.0 })
    out.add("DiffR", -115,        20, 0.64 * p.hall, { room = 1.0, delayMs = 18.0 })
end
)SSFX",
            true,
            L""
        },

        // 6. Three-Band Vertical Sky Stage (3OA Elevation Showcase!)
        {
            "builtin_sky_layers",
            "三频垂直天空舞台",
            "天空三频",
            "SpatialStage 官方",
            "物理临场",
            "低音下沉脚底基石，人声与中频平视环绕，高频泛音如星尘悬浮头顶天幕。",
            R"SSFX(-- @ssfx: 1.0
-- @title: 三频垂直天空舞台
-- @author: SpatialStage 官方
-- @category: 物理临场
-- @desc: 低音下沉脚底基石，人声与中频平视环绕，高频泛音如星尘悬浮头顶天幕。

param("high_el", "高频天幕高度 (度)", 58,   15,  82)
param("low_el",  "低频下潜角度 (度)", -42, -75,   0)
param("drift",   "天幕星尘飘移速度",  0.22, 0.0, 0.65)
param("width",   "中频舞台宽度 (度)", 85,   40, 130)

local phase = 0

function update(t, dt, meter, out)
    out.bassBypass(false)
    phase = (phase + dt * p.drift * 360.0) % 360.0

    out.add("Mono",   0,          p.low_el,  1.02, { lpf = 150, room = 0.55 })
    out.add("C",      0,          0,         0.92, { hpf = 150, lpf = 3600 })
    out.add("SideL",  p.width,    4,         0.92, { hpf = 150, lpf = 3600 })
    out.add("SideR", -p.width,    4,         0.92, { hpf = 150, lpf = 3600 })
    out.add("L",      phase + 55, p.high_el, 0.96, { hpf = 3600, room = 0.88 })
    out.add("R",      phase - 55, p.high_el, 0.96, { hpf = 3600, room = 0.88 })
end
)SSFX",
            true,
            L""
        },

        // 7. Vocal Spotlight / KTV Karaoke Isolator (Zero-delay crisp focus!)
        {
            "builtin_vocal_ktv",
            "人声聚光 / 伴奏模式",
            "人声聚光",
            "SpatialStage 官方",
            "实用听音",
            "向右推让人声贴前清亮；向左推一键压低原唱秒变立体声 KTV 伴奏。",
            R"SSFX(-- @ssfx: 1.0
-- @title: 人声聚光 / 伴奏模式
-- @author: SpatialStage 官方
-- @category: 实用听音
-- @desc: 向右推让人声贴前清亮；向左推一键压低原唱秒变立体声 KTV 伴奏。

param("vocal",   "人声音量 (左消/右强)", 1.05, 0.05, 1.50)
param("bgm",     "伴奏音量",             0.78, 0.15, 1.40)
param("bgm_sp",  "伴奏外扩宽度",         0.65, 0.0,  1.0)
param("dry_voc", "人声贴耳干爽度",       0.78, 0.0,  1.0)

function update(t, dt, meter, out)
    local vocRoom = 1.0 - p.dry_voc
    local bgmW    = math.lerp(42, 108, p.bgm_sp)

    out.add("C",      0,     0,  p.vocal, { room = vocRoom })
    out.add("SideL",  bgmW,  6,  p.bgm,   { room = 0.65 + 0.30 * p.bgm_sp })
    out.add("SideR", -bgmW,  6,  p.bgm,   { room = 0.65 + 0.30 * p.bgm_sp })
    out.add("DiffL",  135,  16,  p.bgm * 0.60, { room = 1.0 })
    out.add("DiffR", -135,  16,  p.bgm * 0.60, { room = 1.0 })
end
)SSFX",
            true,
            L""
        },

        // 8. Deep Mountain Canyon Echo (320ms..975ms true distant valley cliff reflections!)
        {
            "builtin_canyon_echo",
            "群山空谷 · 远山回音",
            "山谷回音",
            "SpatialStage 官方",
            "物理临场",
            "站在百米深谷眺望远山：320~975ms 真实远距崖壁四重非对称回荡，声浪随空气层层变暖变远。",
            R"SSFX(-- @ssfx: 1.0
-- @title: 群山空谷 · 远山回音
-- @author: SpatialStage 官方
-- @category: 物理临场
-- @desc: 站在百米深谷眺望远山：320~975ms 真实远距崖壁四重非对称回荡，声浪随空气层层变暖变远。

param("echo_ms", "首峰回声距离(ms)", 320,  120,  420)
param("decay",   "远山回荡浓度",     0.62, 0.15, 0.85)
param("tone",    "空气高频吸收(Hz)", 2400, 900,  5500)
param("stage",   "前方开阔宽度(度)", 56,   25,   110)

function update(t, dt, meter, out)
    out.room("reverberant")
    -- 真实山谷四重崖壁（首峰 ~55m -> 远峰 ~168m），柔和衰减让远山 3/4 声清晰可闻
    local g1 = p.decay
    local g2 = g1 * (0.64 + 0.14 * p.decay)
    local g3 = g2 * (0.64 + 0.14 * p.decay)
    local g4 = g3 * (0.66 + 0.14 * p.decay)
    local norm = 0.90 / math.sqrt(1.0 + 0.42 * (g1 * g1 + g2 * g2 + g3 * g3 + g4 * g4))
    local hw = p.stage * 0.5

    out.add("L",  hw, 4, norm, { room = 0.52 })
    out.add("R", -hw, 4, norm, { room = 0.52 })

    local d1 = math.min(990, p.echo_ms * 1.00)
    local d2 = math.min(990, p.echo_ms * 1.68)
    local d3 = math.min(990, p.echo_ms * 2.38)
    local d4 = math.min(990, p.echo_ms * 3.05)

    out.add("Mono",   62, 18, g1 * norm, { delayMs = d1, hpf = 200, lpf = p.tone,        room = 1.0 })
    out.add("Mono", -108, 26, g2 * norm, { delayMs = d2, hpf = 240, lpf = p.tone * 0.70, room = 1.0 })
    out.add("Mono",  146, 34, g3 * norm, { delayMs = d3, hpf = 280, lpf = p.tone * 0.50, room = 1.0 })
    out.add("Mono", -160, 42, g4 * norm, { delayMs = d4, hpf = 320, lpf = p.tone * 0.36, room = 1.0 })
end
)SSFX",
            true,
            L""
        }
    };
    return kPresets;
}

const std::vector<WorkshopDevPromptEntry>& getDevBenchmarkWorkshopPresets() {
    static const std::vector<WorkshopDevPromptEntry> kDev = {
        // ===== A. 空间运动与沉浸「8D / 轨迹」类 (T01-T05) =====
        {
            "T01", "A. 空间轨迹", "双音箱顺时针绕头旋转 (60°)",
            "让听歌时声音像是有两个音箱围着我的脑袋顺时针不断转圈",
            R"DEV30(-- @ssfx: 1.0
-- @title: [T01] 双音箱顺时针绕头旋转 (60°)
-- @category: 空间轨迹
-- @desc: 两只虚拟监听音箱以 60° 黄金夹角顺时针高速丝滑绕头旋转，定位鲜明带感。
param("speed",  "旋转速度 (圈/秒)", 0.32, -0.90, 0.90)
param("spread", "双箱夹角 (度)",    60,    30,   180)
param("elev",   "轨道仰角 (度)",    6,    -30,   55)
param("room",   "空间混响融合",     0.65,  0.0,  1.0)
local phase = 0
function update(t, dt, meter, out)
    phase = (phase - dt * p.speed * 360.0) % 360.0
    local half = p.spread * 0.5
    local norm = math.lerp(0.76, 0.92, math.clamp((p.spread - 30.0) / 90.0, 0.0, 1.0))
    out.add("L", phase + half, p.elev, norm, { room = p.room })
    out.add("R", phase - half, p.elev, norm, { room = p.room })
end
)DEV30", false
        },
        {
            "T02", "A. 空间轨迹", "主唱定前 · 头顶 8 字伴奏",
            "主唱固定在我正前方不动，左右伴奏围着头顶做 8 字形轨迹移动",
            R"DEV30(-- @ssfx: 1.0
-- @title: [T02] 主唱定前 · 头顶 8 字伴奏
-- @category: 空间轨迹
-- @desc: 主唱稳居正前方不晕头，左右伴奏沿头顶 ∞ 字立体星轨对称环绕。
param("speed", "星轨速度 (圈/秒)", 0.26, 0.04, 0.80)
param("elev",  "头顶仰角 (度)",    36,   10,   70)
param("width", "水平摆幅 (度)",    112,  45,   155)
param("vocal", "主唱人声音量",     0.94, 0.60, 1.40)
local phase = 0
function update(t, dt, meter, out)
    phase = (phase + dt * p.speed * 360.0) % 360.0
    local rad = math.rad(phase)
    local az  = math.sin(rad) * p.width
    local el  = p.elev * math.sin(rad * 2.0)
    out.add("C",     0,       0,                             p.vocal)
    out.add("SideL", az + 32, math.clamp(el + p.elev * 0.45, -20, 82), 0.94)
    out.add("SideR", az - 32, math.clamp(-el + p.elev * 0.45, -20, 82), 0.94)
    out.add("DiffL",  120,    22,                            0.52)
    out.add("DiffR", -120,    22,                            0.52)
end
)DEV30", false
        },
        {
            "T03", "A. 空间轨迹", "面前钟摆左右摇晃",
            "声音像钟摆一样在我面前左右摇晃",
            R"DEV30(-- @ssfx: 1.0
-- @title: [T03] 面前钟摆左右摇晃
-- @category: 空间轨迹
-- @desc: 声像如大摆钟般在左前与右前弧面明快摆荡，两端微微上扬。
param("speed", "摆动频率 (次/秒)", 0.30, 0.05, 0.90)
param("swing", "左右摆幅 (度)",    82,   20,   125)
param("arc",   "摆锤弧度仰角",     22,   0,    45)
param("spread","立体声宽度 (度)",  28,   0,    60)
local phase = 0
function update(t, dt, meter, out)
    phase = (phase + dt * p.speed * 2.0 * math.pi) % (2.0 * math.pi)
    local s  = math.sin(phase)
    local az = s * p.swing
    local el = (s * s) * p.arc - p.arc * 0.25
    local hw = p.spread * 0.5
    out.add("L", az + hw, el, 0.72, { room = 0.70 })
    out.add("R", az - hw, el, 0.72, { room = 0.70 })
end
)DEV30", false
        },
        {
            "T04", "A. 空间轨迹", "萤火虫伴奏漫游 · 人声居中",
            "让乐器像萤火虫一样在我周围随机飘移，但人声稳在中间",
            R"DEV30(-- @ssfx: 1.0
-- @title: [T04] 萤火虫伴奏漫游 · 人声居中
-- @category: 空间轨迹
-- @desc: 主唱稳锁正前，4 路伴奏与泛音化作流萤在 3D 球面轻盈游走。
param("drift", "流萤飘移速度", 0.28, 0.04, 0.80)
param("sky",   "头顶飞行高度", 38,   5,    70)
param("vocal", "人声锁定音量", 0.94, 0.60, 1.45)
param("room",  "夜空空间感",   0.75, 0.20, 1.0)
local ph = 0
function update(t, dt, meter, out)
    ph = (ph + dt * p.drift * 2.0 * math.pi) % (12.0 * math.pi)
    out.add("C", 0, 0, p.vocal, { room = p.room * 0.65 })

    local az1 =  55 + 68 * math.sin(ph * 0.71) + 28 * math.cos(ph * 1.13)
    local el1 =  p.sky * (0.45 + 0.55 * math.sin(ph * 0.53 + 0.8))
    local az2 = -55 + 68 * math.cos(ph * 0.63) - 28 * math.sin(ph * 1.27)
    local el2 =  p.sky * (0.45 + 0.55 * math.cos(ph * 0.47 + 1.4))
    local az3 =  135 * math.sin(ph * 0.37 + 2.1)
    local el3 =  p.sky * (0.65 + 0.35 * math.sin(ph * 0.89))
    local az4 = -135 * math.cos(ph * 0.41 + 0.5)
    local el4 =  p.sky * (0.65 + 0.35 * math.cos(ph * 0.83))

    out.add("SideL", az1, math.clamp(el1, -20, 82), 0.94, { room = p.room })
    out.add("SideR", az2, math.clamp(el2, -20, 82), 0.94, { room = p.room })
    out.add("DiffL", az3, math.clamp(el3, -10, 85), 0.68, { room = 1.0 })
    out.add("DiffR", az4, math.clamp(el4, -10, 85), 0.68, { room = 1.0 })
end
)DEV30", false
        },
        {
            "T05", "A. 空间轨迹", "前方过顶绕脑后垂直环绕",
            "声音从正前方飞到头顶，再绕到脑后回来",
            R"DEV30(-- @ssfx: 1.0
-- @title: [T05] 前方过顶绕脑后垂直环绕
-- @category: 空间轨迹
-- @desc: 声音沿纵切面从正前高速飞跃头顶、掠过脑后再由下方回归正前循环。
param("speed", "垂直飞行速度 (圈/秒)", 0.28, -0.80, 0.80)
param("width", "声场立体宽度 (度)",    28,    8,    65)
param("room",  "房间空间感",           0.65,  0.0,  1.0)
local phase = 0
function update(t, dt, meter, out)
    out.bassBypass(false)
    phase = (phase + dt * p.speed * 360.0) % 360.0
    local rad = math.rad(phase)
    local halfW = p.width * 0.5
    local azL = 90.0 - (90.0 - halfW) * math.cos(rad)
    local el  = (90.0 - halfW) * math.sin(rad)
    out.add("L",  azL, el, 0.86, { room = p.room })
    out.add("R", -azL, el, 0.86, { room = p.room })
end
)DEV30", false
        },

        // ===== B. 真实物理场景模拟类 (T06-T12) =====
        {
            "T06", "B. 物理场景", "右前 45° 桌角老式收音机（纯净单点）",
            "把声音变成放在右前方 45° 桌子上的老式收音机",
            R"DEV30(-- @ssfx: 1.0
-- @title: [T06] 右前 45° 桌角老式收音机
-- @category: 物理场景
-- @desc: 纯净单点声源 + 复古带通滤波，可在雷达图上直接拖着这台收音机满屋子摆放。
param("angle", "摆放方位 (度)", -45, -120, 120)
param("retro", "复古滤波质感",  0.72, 0.0, 1.0)
param("room",  "桌面房间距离",  0.82, 0.0, 1.0)
function update(t, dt, meter, out)
    out.bassBypass(false)
    local hpf = math.lerp(130, 420, p.retro)
    local lpf = math.lerp(9500, 2900, p.retro)
    local comp = math.lerp(1.02, 1.38, p.retro)
    out.add("Mono", p.angle, -14, comp, { hpf = hpf, lpf = lpf, room = p.room })
end
)DEV30", false
        },
        {
            "T07", "B. 物理场景", "电影院第 8 排偏左座位",
            "模拟坐在电影院第 8 排偏左的位置看电影",
            R"DEV30(-- @ssfx: 1.0
-- @title: [T07] 电影院第 8 排偏左座位
-- @category: 物理场景
-- @desc: 还原影院 8 排偏左视角、银幕哈斯声程差与大厅侧后环绕音箱阵。
param("seat_off", "偏左坐席视角 (度)", 14,   -30, 30)
param("row",      "观影排数 (距离)",    8,    3,  16)
param("hall",     "影厅环绕包围",       0.80, 0.2, 1.3)
function update(t, dt, meter, out)
    out.room("reverberant")
    local off  = p.seat_off
    local span = math.lerp(42, 22, (p.row - 3.0) / 13.0)
    local dtMs = math.abs(off) * 0.14
    local dL   = (off >= 0) and 4.0 or (4.0 + dtMs)
    local dR   = (off >= 0) and (4.0 + dtMs) or 4.0
    out.add("C",     -off,        8,  1.00, { room = 0.88, delayMs = 5.0 + dtMs * 0.4 })
    out.add("L",     span - off,  8,  0.96, { room = 0.90, delayMs = dL })
    out.add("R",    -span - off,  8,  0.92, { room = 0.90, delayMs = dR })
    out.add("SideL",  98,         18, 0.68 * p.hall, { room = 1.0, delayMs = 11.0 })
    out.add("SideR", -102,        18, 0.62 * p.hall, { room = 1.0, delayMs = 13.5 })
    out.add("DiffL",  142,        24, 0.60 * p.hall, { room = 1.0, delayMs = 19.0 })
    out.add("DiffR", -142,        24, 0.56 * p.hall, { room = 1.0, delayMs = 21.0 })
end
)DEV30", false
        },
        {
            "T08", "B. 物理场景", "Livehouse 前排演唱会现场",
            "模拟在 Livehouse 前排 / 演唱会现场听歌，主唱偏高在舞台上，观众氛围在四周",
            R"DEV30(-- @ssfx: 1.0
-- @title: [T08] Livehouse 前排演唱会现场
-- @category: 物理场景
-- @desc: 主唱立足正前高台，乐队 PA 音箱宽阔排开，场馆漫射与观众氛围铺满四周。
param("stage_el", "舞台仰望高度 (度)", 22,   5,   45)
param("pa_width", "舞台音箱宽度 (度)", 52,   30,  90)
param("crowd",    "四周场馆包围感",    0.90, 0.2, 1.4)
param("hall",     "大场地混响切换",    1,    0,   1)
function update(t, dt, meter, out)
    out.room(p.hall > 0.5 and "reverberant" or "ambient")
    out.add("C",      0,           p.stage_el,        1.08, { room = 0.62 })
    out.add("SideL",  p.pa_width,  p.stage_el * 0.7,  1.00, { room = 0.78, delayMs = 2.0 })
    out.add("SideR", -p.pa_width,  p.stage_el * 0.7,  1.00, { room = 0.78, delayMs = 2.0 })
    out.add("DiffL",  105,         16,                0.68 * p.crowd, { room = 1.0, delayMs = 14.0 })
    out.add("DiffR", -105,         16,                0.68 * p.crowd, { room = 1.0, delayMs = 16.0 })
    out.add("DiffL",  152,         26,                0.52 * p.crowd, { room = 1.0, delayMs = 28.0, lpf = 6500 })
    out.add("DiffR", -152,         26,                0.52 * p.crowd, { room = 1.0, delayMs = 31.0, lpf = 6500 })
end
)DEV30", false
        },
        {
            "T09", "B. 物理场景", "隔壁房间放歌 / 隔墙听音乐",
            "模拟隔壁房间在放歌 / 隔着一堵墙听音乐",
            R"DEV30(-- @ssfx: 1.0
-- @title: [T09] 隔壁房间放歌 / 隔墙听音乐
-- @category: 物理场景
-- @desc: 模拟声音穿透墙体并从门缝走廊渗入：高频大幅衰减发闷、方位偏置一侧带走廊回声。
param("wall_az", "隔壁墙面方位 (度)", 58,   -135, 135)
param("muffle",  "墙体厚重闷感",      0.75,  0.2,  1.0)
param("hallway", "门缝走廊回声",      0.45,  0.0,  1.0)
function update(t, dt, meter, out)
    out.bassBypass(false)
    out.room("reverberant")
    local wallLpf = math.lerp(1800, 460, p.muffle)
    out.add("Mono", p.wall_az,       -4, 0.92, { lpf = wallLpf, room = 0.92 })
    out.add("Bass", p.wall_az * 0.7, -15, 0.78, { lpf = 140, room = 0.80 })
    local doorAz = p.wall_az + (p.wall_az >= 0 and -32 or 32)
    out.add("Mono", doorAz,          0,  0.32 * p.hallway, { hpf = 240, lpf = wallLpf * 2.2, room = 1.0, delayMs = 24.0 })
end
)DEV30", false
        },
        {
            "T10", "B. 物理场景", "车厢 6 扬声器车载音响（默认左右平衡）",
            "模拟坐在汽车里听车载音响（默认居中平衡，可调左驾偏置）",
            R"DEV30(-- @ssfx: 1.0
-- @title: [T10] 车厢 6 扬声器车载音响
-- @category: 物理场景
-- @desc: 默认左右完全平衡的紧凑车厢四门喇叭 + 前挡反射 + 后备箱低音炮，推滑块可体验左驾位偏置。
param("bias",  "左驾座偏置(0平衡)", 0.0,  0.0, 1.0)
param("rear",  "后门喇叭补声",      0.58, 0.0, 1.0)
param("sub",   "后备箱低音炮",      1.05, 0.0, 1.6)
param("cabin", "车厢紧凑混响",      0.34, 0.05, 0.75)
function update(t, dt, meter, out)
    out.bassBypass(false)
    out.room("ambient")
    local o = p.bias
    out.add("L",     math.lerp(45, 62, o),   -15, math.lerp(0.92, 1.00, o), { hpf = 85,  room = p.cabin, delayMs = 0.0 })
    out.add("R",     math.lerp(-45, -35, o), -15, math.lerp(0.92, 0.85, o), { hpf = 85,  room = p.cabin, delayMs = 3.2 * o })
    out.add("L",     math.lerp(130, 140, o), -10, 0.50 * p.rear,            { hpf = 110, lpf = 7500, room = p.cabin, delayMs = 2.6 })
    out.add("R",     math.lerp(-130, -118, o),-10, 0.50 * p.rear * math.lerp(1.0, 0.88, o), { hpf = 110, lpf = 7500, room = p.cabin, delayMs = 2.6 + 2.0 * o })
    out.add("DiffL", math.lerp(28, 36, o),    14, 0.27,                     { hpf = 500, lpf = 6000, room = p.cabin, delayMs = 1.6 })
    out.add("DiffR", math.lerp(-28, -20, o),  14, 0.27,                     { hpf = 500, lpf = 6000, room = p.cabin, delayMs = 1.6 + 0.8 * o })
    out.add("Bass",  180,                    -32, p.sub,                    { lpf = 110, room = p.cabin * 0.45, delayMs = 4.5 })
end
)DEV30", false
        },
        {
            "T11", "B. 物理场景", "ASMR 极干耳畔轻唱（清澈去糊版）",
            "模拟歌手贴在我左耳/右耳边轻轻唱歌（ASMR 贴耳感）",
            R"DEV30(-- @ssfx: 1.0
-- @title: [T11] ASMR 极干耳畔轻唱
-- @category: 物理场景
-- @desc: 歌手极干零混响贴近耳畔并保留清澈气声齿音，伴奏退远至大厅深处拉满距离反差。
param("ear_az",  "贴耳方位 (正左/负右)", 86,  -95,  95)
param("vocal",   "耳畔人声音量",         0.95, 0.5, 1.4)
param("bgm",     "远处伴奏音量",         0.56, 0.0, 1.1)
param("bgm_wet", "伴奏大厅退远",         0.85, 0.1, 1.0)
function update(t, dt, meter, out)
    out.room("reverberant")
    out.add("C",    p.ear_az, 2, 0.72 * p.vocal, { room = 0.0, hpf = 85 })
    out.add("Mono", p.ear_az, 2, 0.34 * p.vocal, { room = 0.0, hpf = 1900 })
    local bDly = 12.0 + 18.0 * p.bgm_wet
    local bLpf = math.lerp(14000, 4200, p.bgm_wet)
    out.add("SideL", -p.ear_az * 0.45 + 22, -4, p.bgm, { room = p.bgm_wet, lpf = bLpf, delayMs = bDly })
    out.add("SideR", -p.ear_az * 0.45 - 22, -4, p.bgm, { room = p.bgm_wet, lpf = bLpf, delayMs = bDly + 6.0 })
    out.add("Diff",  -p.ear_az,             14, p.bgm * 0.45, { room = 1.0, lpf = bLpf * 0.85, delayMs = bDly + 16.0 })
end
)DEV30", false
        },
        {
            "T12", "B. 物理场景", "老式电话听筒 / 校园广播喇叭",
            "模拟老式电话听筒 / 对讲机 / 广播喇叭的声音效果",
            R"DEV30(-- @ssfx: 1.0
-- @title: [T12] 老式电话听筒 / 校园广播喇叭
-- @category: 物理场景
-- @desc: 强中频窄带通滤波，一键在「贴右耳老式电话」与「头顶高处校园广播喇叭」间切换。
param("pa_mode", "校园广播喇叭模式",  0,    0,    1)
param("az",      "方位角度 (度)",    -82,  -120, 120)
param("narrow",  "听筒窄带程度",      0.75, 0.2,  1.0)
function update(t, dt, meter, out)
    out.bassBypass(false)
    local isPa = p.pa_mode > 0.5
    out.room(isPa and "reverberant" or "direct")
    local hpf = math.lerp(300, 560, p.narrow)
    local lpf = math.lerp(4200, 2300, p.narrow)
    if isPa then
        out.add("Mono", p.az * 0.4,  48, 1.15, { hpf = hpf, lpf = lpf, room = 0.92 })
        out.add("Mono", -p.az * 0.6, 40, 0.45, { hpf = hpf + 120, lpf = lpf * 0.78, room = 1.0, delayMs = 135 })
    else
        out.add("Mono", p.az, 0, 1.18, { hpf = hpf, lpf = lpf, room = 0.0 })
    end
end
)DEV30", false
        },

        // ===== C. 音乐节拍 / 能量联动类 (T13-T15) =====
        {
            "T13", "C. 节拍联动", "低音鼓点呼吸声场",
            "根据音乐的低音鼓点让声场宽度自动呼吸扩张，安静时收窄回来",
            R"DEV30(-- @ssfx: 1.0
-- @title: [T13] 低音鼓点呼吸声场
-- @category: 律动联动
-- @desc: 主唱稳锁正前，底鼓重击瞬间声场向两侧与脑后呼吸扩张，安静段落自然收拢。
param("base_deg", "基础宽度 (度)",  46,   25,   90)
param("expand",   "鼓点扩张幅度",   82,   0,    100)
param("punch",    "脑后重拍冲击",   0.78, 0.0,  1.30)
param("lift",     "高潮仰角抬升",   22,   0,    55)
local env = 0
function update(t, dt, meter, out)
    local tgt = meter.bass
    local rate = (tgt > env) and 18.0 or 5.2
    env = env + (tgt - env) * math.min(1.0, dt * rate)
    local w  = math.clamp(p.base_deg + env * p.expand, 22, 145)
    local el = env * p.lift
    out.add("C",     0,    0,       1.00)
    out.add("SideL",  w,   el,      1.04)
    out.add("SideR", -w,   el,      1.04)
    out.add("DiffL",  140, 18 + el, 0.32 + meter.onset * p.punch)
    out.add("DiffR", -140, 18 + el, 0.32 + meter.onset * p.punch)
end
)DEV30", false
        },
        {
            "T14", "C. 节拍联动", "副歌头顶绽放 · 主歌收拢正前",
            "副歌音量变大时，背景伴奏自动升到头顶包围我；主歌安静时收回到正前方",
            R"DEV30(-- @ssfx: 1.0
-- @title: [T14] 副歌头顶绽放 · 主歌收拢正前
-- @category: 律动联动
-- @desc: 实时跟踪歌曲响度：主歌安静时伴奏温柔聚拢眼前，进入副歌自动拉升至头顶全景包围。
param("sens",    "副歌触发灵敏度",   1.45, 0.5, 3.0)
param("max_el",  "副歌头顶仰角 (度)", 66,   20,  82)
param("max_w",   "副歌展开宽度 (度)", 128,  60,  155)
param("smooth",  "过渡柔和度",       2.6,  0.8, 8.0)
local energy = 0
function update(t, dt, meter, out)
    local raw = math.clamp((meter.rms * 0.72 + meter.high * 0.28) * p.sens - 0.12, 0.0, 1.0)
    local r = (raw > energy) and (p.smooth * 1.6) or (p.smooth * 0.7)
    energy = math.lerp(energy, raw, math.clamp(dt * r, 0.0, 1.0))

    local w  = math.lerp(32, p.max_w, energy)
    local el = math.lerp(0,  p.max_el, energy)
    out.add("C",      0,   0,       1.02, { room = math.lerp(0.45, 0.80, energy) })
    out.add("SideL",  w,   el,      math.lerp(0.92, 1.12, energy), { room = math.lerp(0.45, 0.95, energy) })
    out.add("SideR", -w,   el,      math.lerp(0.92, 1.12, energy), { room = math.lerp(0.45, 0.95, energy) })
    out.add("DiffL",  135, el + 12, 0.25 + energy * 0.65, { room = 1.0 })
    out.add("DiffR", -135, el + 12, 0.25 + energy * 0.65, { room = 1.0 })
end
)DEV30", false
        },
        {
            "T15", "C. 节拍联动", "重拍脑后双侧空间闪烁冲击",
            "每次鼓点重击时，在左后和右后闪一下空间冲击感",
            R"DEV30(-- @ssfx: 1.0
-- @title: [T15] 重拍脑后双侧空间闪烁冲击
-- @category: 律动联动
-- @desc: 前方舞台稳定清晰，每当瞬态重鼓落下时在左后与右后触发干脆的空间冲击波。
param("impact",  "后方冲击强度",   1.25, 0.2, 1.8)
param("decay",   "闪烁衰减速度",   9.0,  3.0, 22.0)
param("rear_az", "后方冲击角 (度)", 138,  100, 170)
param("stage",   "前方舞台宽度",   58,   30,  95)
local flash = 0
function update(t, dt, meter, out)
    local hit = math.clamp(meter.onset * 1.35 + meter.bass * 0.25, 0.0, 1.0)
    if hit > flash then
        flash = math.lerp(flash, hit, math.clamp(dt * 40.0, 0.0, 1.0))
    else
        flash = math.lerp(flash, 0.0, math.clamp(dt * p.decay, 0.0, 1.0))
    end
    out.add("C",      0,         0,  1.00, { room = 0.55 })
    out.add("SideL",  p.stage,   4,  0.96, { room = 0.65 })
    out.add("SideR", -p.stage,   4,  0.96, { room = 0.65 })
    local rg = math.clamp(0.18 + flash * p.impact, 0.0, 1.85)
    out.add("DiffL",  p.rear_az, 18 + flash * 20, rg, { room = 0.95, delayMs = 6.0 })
    out.add("DiffR", -p.rear_az, 18 + flash * 20, rg, { room = 0.95, delayMs = 8.0 })
end
)DEV30", false
        },

        // ===== D. 实用听音习惯与功能定制类 (T16-T19) =====
        {
            "T16", "D. 实用听音", "简易 KTV 消人声伴奏模式",
            "把原唱压低一点，突出伴奏（简易 KTV 消人声模式）",
            R"DEV30(-- @ssfx: 1.0
-- @title: [T16] 简易 KTV 消人声伴奏模式
-- @category: 实用听音
-- @desc: 压低拆流中置原唱，拉宽并抬升立体声伴奏，附带 KTV 包厢混响氛围。
param("vocal", "原唱保留量",     0.18, 0.0,  1.0)
param("bgm",   "伴奏增强音量",   1.28, 0.5,  1.8)
param("width", "伴奏环绕宽度",   75,   30,   125)
param("hall",  "KTV 包厢混响",   0.55, 0.0,  1.0)
function update(t, dt, meter, out)
    out.room(p.hall > 0.5 and "reverberant" or "ambient")
    out.add("C",      0,        0,  p.vocal, { room = p.hall * 0.65 })
    out.add("SideL",  p.width,  4,  p.bgm,   { room = 0.40 + p.hall * 0.50 })
    out.add("SideR", -p.width,  4,  p.bgm,   { room = 0.40 + p.hall * 0.50 })
    out.add("DiffL",  120,     16,  0.55 * p.hall, { room = 1.0, delayMs = 16.0 })
    out.add("DiffR", -120,     16,  0.55 * p.hall, { room = 1.0, delayMs = 22.0 })
end
)DEV30", false
        },
        {
            "T17", "D. 实用听音", "播客 / 网课人声聚光清晰（零延迟净音版）",
            "把播客 / 网课 / 会议里的人声拉到正前方并且更清晰，背景音乐压低放远",
            R"DEV30(-- @ssfx: 1.0
-- @title: [T17] 播客 / 网课人声聚光清晰
-- @category: 实用听音
-- @desc: 零延迟纯时域聚光：滤除低频桌震轰鸣，主声干爽清晰贴前，彻底告别 STFT 拆流发糊。
param("focus",  "正前人声聚光度", 0.72, 0.2, 1.0)
param("dry",    "干爽清晰度",     0.85, 0.0, 1.0)
param("lowcut", "去低频轰鸣(Hz)", 110,  40,  260)
param("air",    "字迹清亮度",     0.35, 0.0, 0.8)
function update(t, dt, meter, out)
    out.bassBypass(false)
    local rm = (1.0 - p.dry) * 0.55
    local monoG = math.lerp(0.45, 0.96, p.focus)
    local sideG = math.lerp(0.62, 0.24, p.focus)
    local norm  = 0.79 / math.sqrt(monoG * monoG + sideG * sideG * 1.4 + p.air * p.air * 0.35)
    out.add("Mono",   0, 0, monoG * norm, { hpf = p.lowcut, room = rm })
    out.add("L",     34, 0, sideG * norm, { hpf = p.lowcut + 40, room = rm + 0.18 })
    out.add("R",    -34, 0, sideG * norm, { hpf = p.lowcut + 40, room = rm + 0.18 })
    if p.air > 0.02 then
        out.add("Mono", 0, 6, p.air * 0.58 * norm, { hpf = 2400, room = 0.0 })
    end
end
)DEV30", false
        },
        {
            "T18", "D. 实用听音", "深夜小音量护耳近场听歌",
            "深夜小音量听歌：人声贴近清晰、低音柔和不轰头、声场紧凑不刺耳",
            R"DEV30(-- @ssfx: 1.0
-- @title: [T18] 深夜小音量护耳近场听歌
-- @category: 实用听音
-- @desc: 紧凑温暖的近场声场，柔化刺耳极高频与轰头超低频，深夜小声听歌久听不累。
param("width",  "近场紧凑宽度 (度)", 42,    20,   75)
param("warmth", "高音柔化护耳",      0.55,  0.0,  1.0)
param("vocal",  "人声贴近清晰",      1.15,  0.8,  1.5)
param("room",   "柔和卧室空间",      0.50,  0.1,  0.9)
function update(t, dt, meter, out)
    out.bassBypass(false)
    local lpf = math.lerp(18000, 8200, p.warmth)
    out.add("C",      0,        0,  p.vocal, { hpf = 65, lpf = lpf, room = p.room * 0.65 })
    out.add("SideL",  p.width,  2,  0.92,    { hpf = 75, lpf = lpf, room = p.room })
    out.add("SideR", -p.width,  2,  0.92,    { hpf = 75, lpf = lpf, room = p.room })
    out.add("Bass",   0,       -20, 0.72,    { room = 0.25 })
end
)DEV30", false
        },
        {
            "T19", "D. 实用听音", "单耳佩戴智能空间合声（右耳）",
            "我只戴了一只右耳耳机，把左右声道智能合到右耳，但保留一点空间纵深感不发闷",
            R"DEV30(-- @ssfx: 1.0
-- @title: [T19] 单耳佩戴智能空间合声
-- @category: 实用听音
-- @desc: 只戴单边耳机时不丢失另一声道乐器，通过微错位声程差保持自然纵深与空气感。
param("left_ear", "切换为左耳佩戴", 0,    0,    1)
param("depth",    "空间纵深感",     0.65, 0.0,  1.0)
param("room",     "房间透气感",     0.55, 0.0,  1.0)
function update(t, dt, meter, out)
    out.bassBypass(false)
    local sgn = (p.left_ear > 0.5) and 1.0 or -1.0
    out.add("Mono",  sgn * 58,   0,  0.96, { room = p.room * 0.6 })
    out.add("SideL", sgn * 84,  10,  0.34 * p.depth, { hpf = 220, room = p.room, delayMs = 6.5 * p.depth })
    out.add("SideR", sgn * 96, -10,  0.34 * p.depth, { hpf = 220, room = p.room, delayMs = 9.5 * p.depth })
    out.add("Diff",  sgn * 118, 18,  0.34 * p.depth, { hpf = 300, room = 1.0,    delayMs = 14.0 * p.depth })
end
)DEV30", false
        },

        // ===== E. 小扩展解锁玩法类 (T20-T23) =====
        {
            "T20", "E. 扩展玩法", "群山空谷 · 远山四重回音",
            "模拟山谷回音 / 远山崖壁空旷回荡",
            R"DEV30(-- @ssfx: 1.0
-- @title: [T20] 群山空谷 · 远山回音
-- @category: 物理临场
-- @desc: 站在百米深谷眺望远山：320~975ms 真实远距崖壁四重非对称回荡，声浪随空气层层变暖变远。
param("echo_ms", "首峰回声距离(ms)", 320,  120,  420)
param("decay",   "远山回荡浓度",     0.62, 0.15, 0.85)
param("tone",    "空气高频吸收(Hz)", 2400, 900,  5500)
param("stage",   "前方开阔宽度(度)", 56,   25,   110)
function update(t, dt, meter, out)
    out.room("reverberant")
    local g1 = p.decay
    local g2 = g1 * (0.64 + 0.14 * p.decay)
    local g3 = g2 * (0.64 + 0.14 * p.decay)
    local g4 = g3 * (0.66 + 0.14 * p.decay)
    local norm = 0.90 / math.sqrt(1.0 + 0.42 * (g1 * g1 + g2 * g2 + g3 * g3 + g4 * g4))
    local hw = p.stage * 0.5
    out.add("L",  hw, 4, norm, { room = 0.52 })
    out.add("R", -hw, 4, norm, { room = 0.52 })
    local d1 = math.min(990, p.echo_ms * 1.00)
    local d2 = math.min(990, p.echo_ms * 1.68)
    local d3 = math.min(990, p.echo_ms * 2.38)
    local d4 = math.min(990, p.echo_ms * 3.05)
    out.add("Mono",   62, 18, g1 * norm, { delayMs = d1, hpf = 200, lpf = p.tone,        room = 1.0 })
    out.add("Mono", -108, 26, g2 * norm, { delayMs = d2, hpf = 240, lpf = p.tone * 0.70, room = 1.0 })
    out.add("Mono",  146, 34, g3 * norm, { delayMs = d3, hpf = 280, lpf = p.tone * 0.50, room = 1.0 })
    out.add("Mono", -160, 42, g4 * norm, { delayMs = d4, hpf = 320, lpf = p.tone * 0.36, room = 1.0 })
end
)DEV30", false
        },
        {
            "T21", "E. 扩展玩法", "三频垂直天空舞台（脚底/耳边/星空）",
            "让低音沉在脚底下，中频乐器在耳边，高频像星星一样飘在头顶",
            R"DEV30(-- @ssfx: 1.0
-- @title: [T21] 三频垂直天空舞台
-- @category: 物理临场
-- @desc: 超低音沉于脚底基石，中频乐器环绕耳边，高频化作 4 颗星辰在头顶缓慢闪烁飘浮。
param("high_el", "高频星空高度 (度)", 64,   20,  84)
param("low_el",  "低音下沉角度 (度)", -68, -88,  0)
param("drift",   "星空飘移速度",      0.08, 0.0, 0.35)
param("width",   "耳边中频宽度 (度)", 84,   40,  120)
local phase = 0
function update(t, dt, meter, out)
    out.bassBypass(false)
    phase = (phase + dt * p.drift * 2.0 * math.pi) % (2.0 * math.pi)
    out.add("Bass",  0,        p.low_el, 1.18, { room = 0.20 })
    out.add("Mono",  0,        p.low_el + 10, 0.55, { hpf = 85, lpf = 220, room = 0.25 })
    out.add("C",     0,        0,        1.00, { hpf = 220, lpf = 3400 })
    out.add("SideL", p.width,  2,        1.00, { hpf = 220, lpf = 3400 })
    out.add("SideR",-p.width,  2,        1.00, { hpf = 220, lpf = 3400 })
    local tw = 1.0 + meter.high * 0.35
    out.add("L",     60 * math.sin(phase),        p.high_el,      0.95 * tw, { hpf = 3400, room = 0.85 })
    out.add("R",    -60 * math.cos(phase),        p.high_el + 4,  0.95 * tw, { hpf = 3400, room = 0.85 })
    out.add("DiffL", 120 * math.sin(phase + 1.2), p.high_el + 10, 0.70 * tw, { hpf = 5200, room = 1.0 })
    out.add("DiffR",-120 * math.cos(phase + 0.9), p.high_el + 10, 0.70 * tw, { hpf = 5200, room = 1.0 })
end
)DEV30", false
        },
        {
            "T22", "E. 扩展玩法", "三声学空间实时对比台（消声/监听/大厅）",
            "切换成大教堂 / 音乐厅 / 消声黑屋 / 专业监听室",
            R"DEV30(-- @ssfx: 1.0
-- @title: [T22] 声学空间对比台（消声 / 监听 / 音乐厅）
-- @category: 物理临场
-- @desc: 拖动「空间类型」实时对比：0=消声黑屋贴耳，1=BS.1116 专业监听室，2=大教堂音乐厅。
param("space", "空间(0消声/1监听/2大厅)", 2,    0,   2)
param("wet",   "房间混响融合度",          0.88, 0.0, 1.0)
param("width", "声场宽度 (度)",           72,   30,  135)
function update(t, dt, meter, out)
    if p.space < 0.5 then
        out.room("direct")
    elseif p.space < 1.5 then
        out.room("ambient")
    else
        out.room("reverberant")
    end
    out.add("C",      0,        4,  1.00, { room = p.wet * 0.85 })
    out.add("SideL",  p.width,  6,  1.00, { room = p.wet })
    out.add("SideR", -p.width,  6,  1.00, { room = p.wet })
    out.add("DiffL",  130,     20,  0.65 * p.wet, { room = 1.0 })
    out.add("DiffR", -130,     20,  0.65 * p.wet, { room = 1.0 })
end
)DEV30", false
        },
        {
            "T23", "E. 扩展玩法", "由远及近动态穿越呼吸",
            "声音由远及近冲过来，再慢慢远去",
            R"DEV30(-- @ssfx: 1.0
-- @title: [T23] 由远及近动态穿越呼吸
-- @category: 空间轨迹
-- @desc: 联动漫射湿声、对数高频空气吸收、响度与声程延迟，让音乐快速周期性从远方奔涌贴耳再退远。
param("speed",  "往返呼吸速度",      0.28, 0.0,  0.75)
param("manual", "手动距离(0近/1远)", 0.0,  0.0,  1.0)
param("az",     "来向方位 (度)",     0,   -120, 120)
local phase = 0
function update(t, dt, meter, out)
    out.room("reverberant")
    phase = (phase + dt * p.speed * 2.0 * math.pi) % (2.0 * math.pi)
    local autoD = 0.5 - 0.5 * math.cos(phase)
    local d = (p.speed > 0.005) and autoD or p.manual

    local gain  = math.lerp(1.36, 0.64, d)
    local lpf   = 19000.0 * ((2600.0 / 19000.0) ^ (d ^ 1.25))
    local room  = math.lerp(0.06, 0.98, d)
    local dly   = d * 38.0
    local halfW = math.lerp(52, 8, d)

    out.add("L", p.az + halfW, d * 10, gain, { id = 1, lpf = lpf, room = room, delayMs = dly })
    out.add("R", p.az - halfW, d * 10, gain, { id = 2, lpf = lpf, room = room, delayMs = dly })
end
)DEV30", false
        },

        // ===== F. 能力边界诚实近似演示 (T24-T30) =====
        {
            "T24", "F. 边界近似", "雨夜书房头顶空气幕（无合成雨声）",
            "帮我加一点轻微的雨声/粉红噪音在头顶，配着音乐学习助眠",
            R"DEV30(-- @ssfx: 1.0
-- @title: [T24 边界近似] 雨夜书房头顶空气幕
-- @category: 边界近似
-- @desc: 【能力边界】沙盒不独立合成雨声/白噪音；用高频柔化环境声在头顶织出绵密雨棚空气感，主乐温暖贴近。
param("canopy", "头顶雨棚空气感", 0.78, 0.0, 1.4)
param("warm",   "书房温暖护耳",   0.50, 0.0, 1.0)
param("stage",  "音乐聚拢宽度",   48,   25,  90)
local ph = 0
function update(t, dt, meter, out)
    ph = (ph + dt * 0.25) % (2.0 * math.pi)
    local lpf = math.lerp(16000, 7200, p.warm)
    out.add("C",      0,         0,  1.00, { lpf = lpf, room = 0.48 })
    out.add("SideL",  p.stage,   0,  0.92, { lpf = lpf, room = 0.55 })
    out.add("SideR", -p.stage,   0,  0.92, { lpf = lpf, room = 0.55 })
    out.add("DiffL",  60 * math.sin(ph),  76, p.canopy, { hpf = 2400, lpf = 11000, room = 1.0, delayMs = 14 })
    out.add("DiffR", -60 * math.cos(ph),  78, p.canopy, { hpf = 2400, lpf = 11000, room = 1.0, delayMs = 21 })
end
)DEV30", true
        },
        {
            "T25", "F. 边界近似", "专注微脉动包裹场（无 40Hz 纯音）",
            "在背景里加一个 40Hz 专注双耳节拍（Binaural Beats）",
            R"DEV30(-- @ssfx: 1.0
-- @title: [T25 边界近似] 专注微脉动包裹场
-- @category: 边界近似
-- @desc: 【能力边界】引擎不独立合成 40Hz 纯音振荡；近似方案将主乐稳锁前方，并在背景漫射施加柔和节律微脉动。
param("rate",  "温和节律速率 (Hz)", 4.0,  0.5, 12.0)
param("depth", "脉动微幅深度",      0.22, 0.0, 0.50)
param("focus", "前方专注收束",      44,   20,  80)
local ph = 0
function update(t, dt, meter, out)
    ph = (ph + dt * p.rate * 2.0 * math.pi) % (2.0 * math.pi)
    local modL = 1.0 + p.depth * math.sin(ph)
    local modR = 1.0 - p.depth * math.sin(ph)
    out.add("C",      0,       0,  1.02, { room = 0.42 })
    out.add("SideL",  p.focus, 4,  0.94, { room = 0.55 })
    out.add("SideR", -p.focus, 4,  0.94, { room = 0.55 })
    out.add("DiffL",  110,    32,  0.55 * modL, { hpf = 300, lpf = 6000, room = 0.90 })
    out.add("DiffR", -110,    32,  0.55 * modR, { hpf = 300, lpf = 6000, room = 0.90 })
end
)DEV30", true
        },
        {
            "T26", "F. 边界近似", "乐队空间方位近似摆位（无 AI 分轨）",
            "把吉他放左后方、钢琴放右边、鼓放后面、贝斯放脚下",
            R"DEV30(-- @ssfx: 1.0
-- @title: [T26 边界近似] 乐队空间方位分频摆位
-- @category: 边界近似
-- @desc: 【能力边界】不支持吉他/钢琴/鼓 AI 分轨；近似用真实低频放脚下、左伴奏放左后、右伴奏放右、瞬态放脑后。
param("bass_g",   "脚下贝斯低音",   1.18, 0.0, 1.8)
param("guitar_g", "左后近似吉他",   1.05, 0.0, 1.6)
param("piano_g",  "右侧近似钢琴",   1.05, 0.0, 1.6)
param("drum_g",   "脑后瞬态鼓感",   0.90, 0.0, 1.6)
local hit = 0
function update(t, dt, meter, out)
    out.bassBypass(false)
    local c = (meter.onset > hit) and math.clamp(dt * 25, 0, 1) or math.clamp(dt * 6, 0, 1)
    hit = math.lerp(hit, meter.onset, c)
    out.add("Bass",  0,   -84, p.bass_g,   { room = 0.20 })
    out.add("C",     0,     0, 0.92,       { hpf = 180, room = 0.52 })
    out.add("SideL", 135,   0, p.guitar_g, { hpf = 200, lpf = 5500, room = 0.72 })
    out.add("SideR", -90,   6, p.piano_g,  { hpf = 190, lpf = 10000, room = 0.72 })
    out.add("Diff",  180,   8, math.clamp(p.drum_g * (0.65 + hit * 0.70), 0, 2.0), { hpf = 160, room = 0.85 })
end
)DEV30", true
        },
        {
            "T27", "F. 边界近似", "Slowed + Reverb 梦境大混响（无变速）",
            "把这首歌变慢 0.8 倍做 Slowed + Reverb / 升调变成 Nightcore",
            R"DEV30(-- @ssfx: 1.0
-- @title: [T27 边界近似] 梦境丝绒 Reverb 氛围
-- @category: 边界近似
-- @desc: 【能力边界】实时系统流无法变速变调；本脚本用宏大大厅、丝绒暖低通与双层慢拍拖尾还原梦幻感。
param("velvet", "丝绒暖闷程度", 0.55, 0.0, 1.0)
param("dream",  "梦幻拖尾回声", 0.45, 0.0, 0.85)
param("width",  "梦境环绕跨度", 118,  55,  155)
function update(t, dt, meter, out)
    out.room("reverberant")
    local lpf = math.lerp(16000, 4200, p.velvet)
    out.add("C",      0,        8,  0.94, { lpf = lpf, room = 0.85 })
    out.add("SideL",  p.width,  18, 0.96, { lpf = lpf, room = 1.0 })
    out.add("SideR", -p.width,  18, 0.96, { lpf = lpf, room = 1.0 })
    out.add("DiffL",  148,      36, p.dream,        { lpf = lpf * 0.75, room = 1.0, delayMs = 140 })
    out.add("DiffR", -148,      36, p.dream * 0.88, { lpf = lpf * 0.65, room = 1.0, delayMs = 215 })
end
)DEV30", true
        },
        {
            "T28", "F. 边界近似", "太空舱金属共振通话（无变声电音）",
            "把歌手的声音变成机器人电音 / 男声变女声",
            R"DEV30(-- @ssfx: 1.0
-- @title: [T28 边界近似] 太空舱金属共振通话
-- @category: 边界近似
-- @desc: 【能力边界】引擎不含声码器/变声/修音；近似用超短梳状微延迟与窄带通在头盔内营造科幻金属共振。
param("metal", "金属梳状共振感", 0.75, 0.0, 1.0)
param("delay", "共振谐振延时(ms)", 15,  6,   32)
param("band",  "头盔带通质感",   0.65, 0.0, 1.0)
function update(t, dt, meter, out)
    out.bassBypass(false)
    out.room("direct")
    local hpf = math.lerp(180, 480, p.band)
    local lpf = math.lerp(12000, 3800, p.band)
    out.add("C",      0,    0,  1.00, { hpf = hpf, lpf = lpf, room = 0.05 })
    out.add("C",     45,   15,  0.55 * p.metal, { hpf = hpf, lpf = lpf, room = 0.10, delayMs = p.delay })
    out.add("C",    -45,   15,  0.48 * p.metal, { hpf = hpf, lpf = lpf, room = 0.10, delayMs = p.delay * 1.62 })
    out.add("SideL",  80,   0,  0.75, { hpf = 200, room = 0.25 })
    out.add("SideR", -80,   0,  0.75, { hpf = 200, room = 0.25 })
end
)DEV30", true
        },
        {
            "T29", "F. 边界近似", "手动模拟转头锁定前方舞台（无陀螺仪）",
            "我转头的时候，声音始终固定在电脑屏幕正前方不动",
            R"DEV30(-- @ssfx: 1.0
-- @title: [T29 边界近似] 手动“转头”前方锁定舞台
-- @category: 边界近似
-- @desc: 【能力边界】无耳机陀螺仪/头部追踪输入；拖动「模拟转头」滑块可手动体验声场死锁屏幕正前的效果！
param("head_yaw", "模拟转头(正左/负右)", 0,    -180, 180)
param("stage",    "屏幕音箱夹角 (度)",   35,    15,   75)
param("room",     "房间真实感",          0.85,  0.0,  1.0)
function update(t, dt, meter, out)
    local base = -p.head_yaw
    out.add("L",     base + p.stage,  0,  1.00, { room = p.room })
    out.add("R",     base - p.stage,  0,  1.00, { room = p.room })
    out.add("DiffL", base + 95,      12,  0.35, { room = 1.0 })
    out.add("DiffR", base - 95,      12,  0.35, { room = 1.0 })
end
)DEV30", true
        },
        {
            "T30", "F. 边界近似", "动态情绪声场：安静退远·高潮炸开（无歌词识别）",
            "听懂歌词意思，唱到悲伤的时候声音变远，高潮的时候炸开",
            R"DEV30(-- @ssfx: 1.0
-- @title: [T30 边界近似] 动态情绪：安静退远 · 高潮炸开
-- @category: 边界近似
-- @desc: 【能力边界】无法识别歌词语义；用实时响度与低频能量映射情绪：轻唱时忧郁退远变暗，高潮瞬间贴脸全景炸开。
param("sens",     "情绪灵敏度",     1.50, 0.5, 3.0)
param("quiet_far","安静退远深度",   0.78, 0.1, 1.0)
param("boom",     "高潮炸开环绕",   1.15, 0.4, 1.6)
local mood = 0.5
function update(t, dt, meter, out)
    out.room("reverberant")
    local e = math.clamp((meter.rms * 0.65 + meter.bass * 0.35) * p.sens - 0.08, 0.0, 1.0)
    local spd = (e > mood) and 5.5 or 1.6
    mood = math.lerp(mood, e, math.clamp(dt * spd, 0.0, 1.0))

    local far = (1.0 - mood) * p.quiet_far
    local vocLpf = math.lerp(18000, 3200, far)
    local w      = math.lerp(24, 138, mood)
    local el     = math.lerp(-4, 34, mood)

    out.add("C",      0,   0,  math.lerp(0.75, 1.15, mood), { lpf = vocLpf, room = math.lerp(0.95, 0.45, mood), delayMs = far * 18.0 })
    out.add("SideL",  w,   el, math.lerp(0.68, 1.12, mood), { lpf = vocLpf, room = math.lerp(0.95, 0.85, mood), delayMs = far * 14.0 })
    out.add("SideR", -w,   el, math.lerp(0.68, 1.12, mood), { lpf = vocLpf, room = math.lerp(0.95, 0.85, mood), delayMs = far * 14.0 })
    out.add("DiffL",  145, 22 + el * 0.5, mood * p.boom, { room = 1.0 })
    out.add("DiffR", -145, 22 + el * 0.5, mood * p.boom, { room = 1.0 })
end
)DEV30", true
        },

        // ===== G. 脑暴全新原创创意 (T31-T43) =====
        {
            "T31", "G. 脑暴新创意", "推开酒吧玻璃门（互动进场）",
            "拖动滑块从冷清街边推开厚玻璃门步入温暖木质现场酒吧，门缝泄声还会撞上身后对街大楼弹回",
            R"DEV30(-- @ssfx: 1.0
-- @title: [T31] 推开酒吧玻璃门
-- @category: 脑暴新创意
-- @desc: 推「推门进场」滑块从门外闷响走到门缝斜涌+身后对街大楼 85ms 回弹，再彻底步入温暖木质现场！
param("door",   "推门进场(0外→1内)", 0.35, 0.0, 1.0)
param("street", "身后对街大楼回弹",  0.75, 0.0, 1.3)
param("wood",   "室内木质温暖度",    0.65, 0.0, 1.0)
function update(t, dt, meter, out)
    out.bassBypass(false)
    out.room("ambient")
    local d = p.door
    local outG   = math.clamp(1.0 - d * 1.75, 0.0, 1.0)
    local crackG = math.clamp(math.sin(d * math.pi), 0.0, 1.0)
    local inG    = math.clamp((d - 0.32) / 0.68, 0.0, 1.0)

    if outG > 0.01 then
        out.add("L",     16, -4, 0.92 * outG, { id = 1, lpf = math.lerp(280, 900, d), room = 0.72 })
        out.add("R",    -16, -4, 0.92 * outG, { id = 2, lpf = math.lerp(280, 900, d), room = 0.72 })
        out.add("Bass",   0,-16, 0.85 * outG, { id = 3, lpf = 140, room = 0.55 })
    end
    if crackG > 0.01 then
        out.add("Mono", -22,  0, 0.95 * crackG, { id = 4, hpf = 160, lpf = math.lerp(3200, 14000, d), room = 0.32 })
        out.add("Mono", 156, 12, 0.42 * crackG * p.street, { id = 5, hpf = 380, lpf = 4400, room = 0.85, delayMs = 85.0 })
    end
    if inG > 0.01 then
        local wLpf = math.lerp(6200, 2600, p.wood)
        out.add("L",     50,  4, 0.98 * inG, { id = 6, room = 0.45 })
        out.add("R",    -50,  4, 0.98 * inG, { id = 7, room = 0.45 })
        out.add("DiffL", 92, 12, 0.34 * inG, { id = 8, lpf = wLpf, room = 0.80, delayMs = 15.0 })
        out.add("DiffR",-92, 12, 0.34 * inG, { id = 9, lpf = wLpf, room = 0.80, delayMs = 21.0 })
        out.add("DiffL",138, 18, 0.25 * inG, { id = 10, lpf = wLpf * 0.8, room = 0.95, delayMs = 28.0 })
        out.add("DiffR",-138,18, 0.25 * inG, { id = 11, lpf = wLpf * 0.8, room = 0.95, delayMs = 31.0 })
    end
end
)DEV30", false
        },
        {
            "T32", "G. 脑暴新创意", "泳池仰浮半入水",
            "仰浮在瓷砖室内泳池中，一侧耳入水极干极闷，另一侧露水听清亮高顶瓷砖大厅回声",
            R"DEV30(-- @ssfx: 1.0
-- @title: [T32] 泳池仰浮半入水
-- @category: 脑暴新创意
-- @desc: 仅用极干闷厚入水耳 vs 极湿清亮瓷砖池厅的极限反差模拟仰浮半入水，推「潜深」可一头潜入水底！
param("depth", "下潜深度(0水上→1水底)", 0.48, 0.0, 1.0)
param("wave",  "水面波浪轻晃速度",     0.14, 0.0, 0.45)
param("hall",  "瓷砖泳池大厅回声",     0.85, 0.2, 1.3)
local ph = 0
function update(t, dt, meter, out)
    out.bassBypass(false)
    out.room("reverberant")
    ph = (ph + dt * p.wave * 2.0 * math.pi) % (2.0 * math.pi)
    local sway = (p.wave > 0.005) and (math.sin(ph) * 0.30) or 0.0
    local subL = math.clamp(p.depth + sway, 0.0, 1.0)
    local subR = math.clamp(p.depth - sway, 0.0, 1.0)
    local airL = 1.0 - subL
    local airR = 1.0 - subR
    local airAvg = 0.5 * (airL + airR)

    out.add("L",  82, -12, 1.05 * subL, { lpf = 300, room = 0.04 })
    out.add("R", -82, -12, 1.05 * subR, { lpf = 300, room = 0.04 })
    out.add("L",  36,  46, 0.96 * airL, { hpf = 320, lpf = 7600, room = 0.82 })
    out.add("R", -36,  46, 0.96 * airR, { hpf = 320, lpf = 7600, room = 0.82 })

    if airAvg > 0.02 then
        local eh = airAvg * p.hall
        out.add("Mono",  105, 58, 0.42 * eh, { hpf = 450, lpf = 5200, room = 0.95, delayMs = 46.0 })
        out.add("Mono", -110, 62, 0.34 * eh, { hpf = 480, lpf = 4400, room = 0.98, delayMs = 88.0 })
        out.add("DiffL", 148, 48, 0.28 * eh, { hpf = 420, lpf = 3600, room = 1.00, delayMs = 132.0 })
        out.add("DiffR",-148, 48, 0.24 * eh, { hpf = 420, lpf = 3200, room = 1.00, delayMs = 168.0 })
    end
end
)DEV30", false
        },
        {
            "T33", "G. 脑暴新创意", "楼下开趴震地板（同相超重低音版）",
            "深夜躺在楼上卧室，楼下派对超重低音从脚底楼板咚咚猛震，右侧窗缝清晰飘进室外歌声",
            R"DEV30(-- @ssfx: 1.0
-- @title: [T33] 楼下开趴震地板
-- @category: 脑暴新创意
-- @desc: 修正低频反相抵消：同相 <80Hz 地板猛震 + 85~200Hz 咚咚砸胸鼓点 + 右侧清晰窗缝，重低音比原声高 +5 dB！
param("window", "右侧开窗透气",   0.48, 0.0, 1.0)
param("floor",  "楼板隔音厚度",   0.68, 0.2, 1.0)
param("thump",  "脚底重低音震感", 1.35, 0.5, 1.8)
function update(t, dt, meter, out)
    -- 显式保留 <80Hz 同相低频直通基底，再叠脚底同相 Bass 猛震（彻底消除 1阶LPF 与 LR4 相位抵消！）
    out.bassBypass(true)
    out.room("ambient")
    local flLpf = math.lerp(1100, 380, p.floor)
    -- 1. 脚底同相超重低音 (<80Hz，与 bassBypass 严丝合缝同相叠加 -> 60Hz 狂猛震楼！)
    out.add("Bass",  0,   -78, math.clamp(p.thump * (0.95 + meter.bass * 0.28), 0.0, 1.8), { room = 0.72 })
    -- 2. 楼板 85~200Hz 咚咚砸胸鼓点层（加 hpf=85 不侵入 <80Hz，零相位抵消！）
    out.add("Mono",  0,   -64, math.clamp(p.thump * 0.85, 0.0, 1.6), { hpf = 85, lpf = 210, room = 0.42 })
    -- 3. 楼板穿透闷厚中低频
    out.add("L",     48,  -46, 0.62, { hpf = 160, lpf = flLpf, room = 0.55 })
    out.add("R",    -48,  -46, 0.62, { hpf = 160, lpf = flLpf, room = 0.55 })
    -- 4. 右侧窗缝清亮歌声（衬托脚底狂猛重低音）
    local winG   = 0.36 + p.window * 0.72
    local winLpf = math.lerp(3400, 12000, p.window)
    out.add("Mono", -72,   14, winG,            { hpf = 340, lpf = winLpf, room = 0.48, delayMs = 16.0 })
    out.add("L",    104,    8, p.window * 0.28, { hpf = 400, lpf = 3200,   room = 0.82, delayMs = 30.0 })
end
)DEV30", false
        },
        {
            "T34", "G. 脑暴新创意", "午夜隔湖听现场",
            "夏夜坐在湖岸听对岸露天音乐会，乐声顺水面波纹荡漾飘来，身后远山送回悠长回声",
            R"DEV30(-- @ssfx: 1.0
-- @title: [T34] 午夜隔湖听现场
-- @category: 脑暴新创意
-- @desc: 对岸柔美乐声配合斜下方 -24° 极慢水波分数延迟反射与身后远山 240~820ms 悠长回声，深夜极治愈。
param("lake",   "湖面远近距离", 0.52, 0.1, 1.0)
param("ripple", "水波微澜摇曳", 0.65, 0.0, 1.0)
param("hills",  "身后远山回声", 0.70, 0.0, 1.2)
local ph = 0
function update(t, dt, meter, out)
    out.room("reverberant")
    ph = (ph + dt * 0.35 * 2.0 * math.pi) % (2.0 * math.pi)
    local mainLpf = math.lerp(11000, 3800, p.lake)
    local span    = math.lerp(26, 12, p.lake)
    out.add("L",  span, -3, 0.96, { lpf = mainLpf, room = 0.36 })
    out.add("R", -span, -3, 0.96, { lpf = mainLpf, room = 0.36 })

    local dL = 8.5 + math.sin(ph) * 1.6 * p.ripple
    local dR = 9.2 + math.cos(ph * 0.87) * 1.6 * p.ripple
    out.add("L",  span + 8, -24, 0.36, { hpf = 280, lpf = 4800, room = 0.38, delayMs = dL })
    out.add("R", -span - 8, -24, 0.36, { hpf = 280, lpf = 4800, room = 0.38, delayMs = dR })

    local h = p.hills
    if h > 0.02 then
        out.add("Mono",  118, 22, 0.44 * h, { hpf = 200, lpf = 2600, room = 1.0, delayMs = 240.0 })
        out.add("Mono", -124, 24, 0.36 * h, { hpf = 220, lpf = 2000, room = 1.0, delayMs = 415.0 })
        out.add("DiffL", 160, 28, 0.28 * h, { hpf = 240, lpf = 1450, room = 1.0, delayMs = 610.0 })
        out.add("DiffR",-166, 30, 0.22 * h, { hpf = 260, lpf = 1100, room = 1.0, delayMs = 820.0 })
    end
end
)DEV30", false
        },
        {
            "T35", "G. 脑暴新创意", "回音壁贴耳穹顶",
            "站在天坛回音壁穹顶内，脑后弧壁滑过极干清晰的贴耳回响，头顶回荡深邃穹顶余韵",
            R"DEV30(-- @ssfx: 1.0
-- @title: [T35] 回音壁贴耳穹顶
-- @category: 脑暴新创意
-- @desc: 天坛回音壁声学悖论：脑后弧形石壁传来 70~100ms 延迟却极干贴耳的爬壁耳语，头顶叠加宏大穹顶余韵。
param("whisper", "贴壁耳语清晰度", 0.72, 0.1, 1.2)
param("dome_sz", "穹顶跨度缩放",   1.0,  0.5, 1.6)
param("ceiling", "头顶穹顶余韵",   0.68, 0.0, 1.2)
function update(t, dt, meter, out)
    out.room("reverberant")
    out.add("L",  28,  0, 0.96, { room = 0.22 })
    out.add("R", -28,  0, 0.96, { room = 0.22 })
    -- 交叉贴壁爬行波：长延迟但 room=0.05 极干，形成诡异清晰贴耳石壁感！
    out.add("R",  128,  4, 0.56 * p.whisper, { hpf = 750, lpf = 6500, room = 0.05, delayMs = 68.0 * p.dome_sz })
    out.add("L", -128,  4, 0.56 * p.whisper, { hpf = 750, lpf = 6500, room = 0.05, delayMs = 96.0 * p.dome_sz })
    -- 头顶深邃极湿穹顶反射
    out.add("DiffL",  45, 80, 0.48 * p.ceiling, { hpf = 180, lpf = 2200, room = 1.0, delayMs = 205.0 * p.dome_sz })
    out.add("DiffR", -45, 80, 0.46 * p.ceiling, { hpf = 180, lpf = 2100, room = 1.0, delayMs = 248.0 * p.dome_sz })
end
)DEV30", false
        },
        {
            "T36", "G. 脑暴新创意", "鼓点飞轮剧场（惯性绕头滑行）",
            "立体声双箱装在低摩擦惯性飞轮上，每次鼓点加速推动绕头滑行并拉出紫色尾迹，安静时自然滑停",
            R"DEV30(-- @ssfx: 1.0
-- @title: [T36] 鼓点飞轮剧场
-- @category: 脑暴新创意
-- @desc: 完整保真 L/R 装在物理惯性飞轮上：重鼓推着它加速绕头并扬起紫色气动尾迹，间奏安静时靠阻尼滑停！
param("kick",   "鼓点推动力矩", 1.25, 0.2, 2.6)
param("damp",   "飞轮滑行阻尼", 1.25, 0.3, 4.0)
param("spread", "双箱夹角 (度)", 110,  45,  160)
param("trail",  "紫色气动尾迹", 0.58, 0.0, 1.1)
local theta = 0
local omega = 0
local dir   = -1
local beats = 0
local cd    = 0
function update(t, dt, meter, out)
    cd = math.max(0.0, cd - dt)
    local hit = meter.onset * 0.7 + meter.bass * 0.45
    if hit > 0.38 and cd <= 0.0 then
        beats = beats + 1
        if beats >= 16 then
            beats = 0
            dir = -dir
        end
        omega = math.clamp(omega + dir * (48.0 + hit * 95.0) * p.kick, -220.0, 220.0)
        cd = 0.16
    end
    omega = omega * math.max(0.0, 1.0 - p.damp * dt)
    theta = (theta + omega * dt) % 360.0

    local spdNorm = math.clamp(math.abs(omega) / 140.0, 0.0, 1.0)
    local el   = spdNorm * 26.0
    local half = p.spread * 0.5
    out.add("L", theta + half, el, 0.93, { room = 0.42 })
    out.add("R", theta - half, el, 0.93, { room = 0.42 })

    if p.trail > 0.02 and spdNorm > 0.05 then
        local sgn = (omega >= 0.0) and 1.0 or -1.0
        local trailAz = theta - sgn * 55.0
        out.add("Diff", trailAz, el + 14.0, p.trail * spdNorm * 0.72, {
            id = 3, hpf = 450, lpf = 3800, room = 0.70, delayMs = 135.0
        })
    end
end
)DEV30", false
        },
        {
            "T37", "G. 脑暴新创意", "时空残影游龙（历史轨迹定格）",
            "前方原声稳固清晰，一条 6 节青紫回声长龙绕头游走，龙身每一节都定格在龙头当年飞过的 3D 坐标",
            R"DEV30(-- @ssfx: 1.0
-- @title: [T37] 时空残影游龙
-- @category: 脑暴新创意
-- @desc: 前方 L/R 保真不动，外围 6 节青紫龙珠绕头游弋——每节龙身延迟严格对应龙头旧 3D 坐标，视觉极其催眠！
param("speed", "游龙飞行速度", 0.16, 0.03, 0.45)
param("tail",  "龙身残影浓度", 0.58, 0.1,  1.0)
param("warm",  "龙尾渐暗暖度", 0.60, 0.0,  1.0)
param("stage", "前方原声宽度", 38,   20,   75)
local histAz = {}
local histEl = {}
for i = 1, 64 do histAz[i] = 0; histEl[i] = 20 end
local wIdx  = 1
local phase = 0
function update(t, dt, meter, out)
    out.room("ambient")
    out.add("L",  p.stage, 0, 0.96, { room = 0.20 })
    out.add("R", -p.stage, 0, 0.96, { room = 0.20 })

    phase = (phase - dt * p.speed * 360.0) % 360.0
    local rad = math.rad(phase)
    local hAz = phase
    local hEl = math.clamp(24.0 + 26.0 * math.sin(rad * 2.0) + meter.high * 14.0, -25, 78)
    histAz[wIdx] = hAz
    histEl[wIdx] = hEl

    local baseLpf = math.lerp(9500, 5200, p.warm)
    out.add("Mono", hAz, hEl, 0.34 * p.tail, { hpf = 1100, lpf = baseLpf, room = 0.35, delayMs = 42.0 })

    for s = 1, 5 do
        local rIdx = ((wIdx - 1 - s * 10) % 64) + 1
        local az   = histAz[rIdx]
        local el   = histEl[rIdx]
        local g    = (0.30 - s * 0.042) * p.tail
        local lpf  = math.max(1400, baseLpf * (1.0 - s * 0.13))
        local src  = (s % 2 == 1) and "Diff" or "Mono"
        out.add(src, az, el, g, {
            hpf = 900, lpf = lpf, room = math.clamp(0.40 + s * 0.11, 0.0, 1.0),
            delayMs = 42.0 + s * 53.3
        })
    end
    wIdx = (wIdx % 64) + 1
end
)DEV30", false
        },
        {
            "T38", "G. 脑暴新创意", "声学引力透镜（黑洞高速掰弯舞台）",
            "一颗紫色黑洞高速绕头公转，划过舞台正前方时把笔直的 L/R 音箱迅速掰弯拉开再弹性回拢",
            R"DEV30(-- @ssfx: 1.0
-- @title: [T38] 声学引力透镜（黑洞）
-- @category: 脑暴新创意
-- @desc: 紫色黑洞高速公转（转速拉 0 可手动拖方位），经过前方时瞬间将 L/R 音箱大幅掰弯拉开并点亮光环！
param("speed",  "黑洞公转速度",     0.34, 0.0,   0.85)
param("pull",   "引力掰弯强度",     1.20, 0.2,   1.6)
param("ring",   "爱因斯坦光环",     0.48, 0.0,   1.0)
param("manual", "手动黑洞方位(度)", 0,   -180,  180)
local bhPh   = 0
local ringPh = 0
function update(t, dt, meter, out)
    out.room("ambient")
    bhPh   = (bhPh - dt * p.speed * 360.0) % 360.0
    ringPh = (ringPh + dt * 220.0) % 360.0
    local bhAz = (p.speed > 0.005) and ((bhPh > 180) and (bhPh - 360) or bhPh) or p.manual

    -- 当黑洞高速掠过前方时，斥力场把笔直的 L/R 音箱向两侧猛烈掰弯再迅速弹回
    local dist = math.abs(bhAz) / 68.0
    local warp = math.exp(-dist * dist) * p.pull
    local azL  = math.clamp(30.0 + warp * 68.0, 26, 136)
    local azR  = -math.clamp(30.0 + warp * 68.0, 26, 136)
    local elW  = warp * 18.0

    out.add("L", azL,  elW,       0.88, { id = 1, room = 0.34 })
    out.add("R", azR, -elW * 0.5, 0.88, { id = 2, room = 0.34 })

    -- 紫色黑洞奇点本体
    out.add("Diff", bhAz, 10, 0.40 * (0.5 + 0.5 * warp), { id = 3, lpf = 880, room = 0.88, delayMs = 82.0 })

    -- 围绕黑洞高速旋转的青/紫爱因斯坦光环
    if p.ring > 0.02 then
        local rRad = math.rad(ringPh)
        local rg = 0.25 * p.ring * (0.45 + 0.65 * warp)
        out.add("L",     bhAz + 24 * math.cos(rRad), 10 + 22 * math.sin(rRad), rg,        { id = 4, hpf = 1800, room = 0.65, delayMs = 62.0 })
        out.add("R",     bhAz - 24 * math.cos(rRad), 10 - 22 * math.sin(rRad), rg,        { id = 5, hpf = 1800, room = 0.65, delayMs = 96.0 })
        out.add("DiffL", bhAz + 28 * math.sin(rRad), 14 - 24 * math.cos(rRad), rg * 0.85, { id = 6, hpf = 2200, room = 0.85, delayMs = 128.0 })
    end
end
)DEV30", false
        },
        {
            "T39", "G. 脑暴新创意", "声压 U 型滑道（左右能量重力摆）",
            "利用左右声道实时响度差当推力，把完整舞台拉上 U 型高墙再借弹簧重力荡回对侧",
            R"DEV30(-- @ssfx: 1.0
-- @title: [T39] 声压 U 型滑道
-- @category: 脑暴新创意
-- @desc: 左右声道哪边更响就把整个完整 L/R 舞台拉向哪侧高墙爬升，重力回弹荡向对侧并激起高墙紫色反光！
param("drive",  "声压推力强度", 1.50, 0.3, 3.0)
param("spring", "滑道回弹弹性", 5.5,  1.5, 12.0)
param("wall",   "高墙紫色反光", 0.55, 0.0, 1.1)
param("width",  "舞台立体宽度", 60,   30,  95)
local pos   = 0
local vel   = 0
local glintL = 0
local glintR = 0
function update(t, dt, meter, out)
    local diff = (meter.rmsL - meter.rmsR) * p.drive
    local kick = (meter.onset > 0.45) and ((diff >= 0 and 1 or -1) * meter.onset * 35.0) or 0.0
    local acc  = diff * 420.0 + kick - p.spring * pos - 1.6 * vel
    local prevVel = vel
    vel = math.clamp(vel + acc * dt, -260.0, 260.0)
    pos = math.clamp(pos + vel * dt, -68.0, 68.0)

    if prevVel > 0 and vel <= 0 and pos > 18.0 then glintL = 1.0 end
    if prevVel < 0 and vel >= 0 and pos < -18.0 then glintR = 1.0 end
    glintL = math.max(0.0, glintL - dt * 2.4)
    glintR = math.max(0.0, glintR - dt * 2.4)

    local el = (pos * pos) * 0.0095
    local hw = p.width * 0.5
    out.add("L", pos + hw, el + pos * 0.08, 1.0, { id = 1, room = 0.35 })
    out.add("R", pos - hw, el - pos * 0.08, 1.0, { id = 2, room = 0.35 })

    if glintL > 0.02 and p.wall > 0.01 then
        out.add("DiffL",  86, 32, glintL * 0.55 * p.wall, { id = 3, hpf = 850, lpf = 4800, room = 0.72, delayMs = 112.0 })
    end
    if glintR > 0.02 and p.wall > 0.01 then
        out.add("DiffR", -86, 32, glintR * 0.55 * p.wall, { id = 4, hpf = 850, lpf = 4800, room = 0.72, delayMs = 112.0 })
    end
end
)DEV30", false
        },
        {
            "T40", "G. 脑暴新创意", "螺旋楼梯井回声（盘旋升上天顶）",
            "正前干脆直达 L/R，7 颗回声光球沿着混凝土旋转楼梯井一圈圈盘旋爬升至头顶深处",
            R"DEV30(-- @ssfx: 1.0
-- @title: [T40] 螺旋楼梯井回声
-- @category: 脑暴新创意
-- @desc: 前方保留干脆利落原声，7 级延迟回声沿着 3D 螺旋台阶从 +14° 一圈圈盘旋爬升至 +84° 天顶！
param("echo",   "螺旋回声浓度",   0.56, 0.15, 0.95)
param("stepMs", "每层延时(ms)",   44,   20,   80)
param("upward", "向上盘旋(0下/1上)", 1, 0,    1)
param("bright", "混凝土墙体明暗", 0.65, 0.2,  1.0)
function update(t, dt, meter, out)
    out.room("reverberant")
    local norm = 0.76 / math.sqrt(1.0 + 0.65 * p.echo * p.echo)
    out.add("L",  22, -6, norm, { room = 0.16 })
    out.add("R", -22, -6, norm, { room = 0.16 })

    local sgn = (p.upward > 0.5) and 1.0 or -1.0
    local topLpf = math.lerp(4200, 9200, p.bright)
    for k = 1, 7 do
        local az  = (k * 68.0 * sgn) % 360.0
        local el  = sgn * (12.0 + k * 10.2)
        local g   = p.echo * (0.82 ^ k) * (1.0 + meter.onset * 0.18) * norm
        local lpf = math.max(1300, topLpf * (0.83 ^ k))
        local src = (k % 2 == 0) and "Diff" or "Mono"
        out.add(src, az, math.clamp(el, -82, 84), math.clamp(g, 0.0, 1.5), {
            hpf = 220 + k * 35, lpf = lpf,
            room = math.clamp(0.32 + k * 0.10, 0.0, 1.0),
            delayMs = math.clamp(k * p.stepMs, 0, 950)
        })
    end
end
)DEV30", false
        },
        {
            "T41", "G. 脑暴新创意", "以为手机外放（默认正前左右平衡）",
            "把耳机递给朋友听，像蓝牙断了手机正在桌前正中公放（默认左右完全平衡，可自由拖方位）",
            R"DEV30(-- @ssfx: 1.0
-- @title: [T41] 以为手机外放（桌前公放）
-- @category: 脑暴新创意
-- @desc: 默认正前 0° 左右完全平衡的桌前手机公放窄频与对称桌面近距反射（推方位滑块可挪至桌角）。
param("az",   "手机桌面方位 (0居中)", 0,   -90, 90)
param("el",   "低头桌面仰角 (度)",   -28,  -55, 10)
param("thin", "手机喇叭单薄度",       0.78, 0.2, 1.0)
param("desk", "桌面反射真实感",       0.60, 0.0, 1.0)
function update(t, dt, meter, out)
    out.bassBypass(false)
    out.room("ambient")
    local hpf = math.lerp(300, 720, p.thin)
    local lpf = math.lerp(7600, 4200, p.thin)
    out.add("Mono", p.az,       p.el,      1.32, { id = 1, hpf = hpf, lpf = lpf, room = 0.24 })
    out.add("Mono", p.az,       p.el - 18, 0.30 * p.desk, { id = 2, hpf = hpf + 160, lpf = 3400, room = 0.42, delayMs = 2.0 })
    -- 对称桌面左右泛反射，保证 az=0 时 100% 左右平衡
    out.add("L",    p.az + 42, -12,        0.16 * p.desk, { id = 3, hpf = 450, lpf = 2600, room = 0.82, delayMs = 12.0 })
    out.add("R",    p.az - 42, -12,        0.16 * p.desk, { id = 4, hpf = 450, lpf = 2600, room = 0.82, delayMs = 12.0 })
end
)DEV30", false
        },
        {
            "T42", "G. 脑暴新创意", "校园操场高音喇叭",
            "两根错位高杆操场号角喇叭 + 远处教学楼回声，放任何说唱/二次元/燃曲瞬间穿越中学操场",
            R"DEV30(-- @ssfx: 1.0
-- @title: [T42] 校园操场高音喇叭
-- @category: 脑暴新创意
-- @desc: 两根错位 38ms 的操场高杆号角喇叭 + 教学楼墙面 190/340ms 回声，响度对齐日常听歌！
param("el",     "喇叭铁杆高度 (度)", 42,   15,  72)
param("offset", "双杆错位延时(ms)",  38,   0,   95)
param("bldg",   "教学楼回声浓度",    0.58, 0.0, 1.0)
param("horn",   "号角复古质感",      0.75, 0.2, 1.0)
function update(t, dt, meter, out)
    out.bassBypass(false)
    out.room("reverberant")
    local hpf  = math.lerp(280, 520, p.horn)
    local lpf  = math.lerp(5600, 3400, p.horn)
    local comp = math.lerp(1.12, 1.48, p.horn)
    out.add("Mono", -42,  p.el,     0.98 * comp, { hpf = hpf, lpf = lpf, room = 0.72, delayMs = 0.0 })
    out.add("Mono",  58,  p.el - 6, 0.78 * comp, { hpf = hpf, lpf = lpf, room = 0.80, delayMs = p.offset })
    out.add("DiffL",-135, 18,       0.46 * p.bldg * comp, { hpf = 360, lpf = 1900, room = 1.0, delayMs = 190.0 })
    out.add("DiffR", 145, 20,       0.36 * p.bldg * comp, { hpf = 360, lpf = 1350, room = 1.0, delayMs = 340.0 })
end
)DEV30", false
        },
        {
            "T43", "G. 脑暴新创意", "天花板助眠云（防惊醒柔化）",
            "睡前躺听时声音化作柔软声云浮在头顶天花板缓缓垂落，遇到突发大声/鼓点自动柔压防惊醒",
            R"DEV30(-- @ssfx: 1.0
-- @title: [T43] 天花板助眠云
-- @category: 脑暴新创意
-- @desc: 躺姿专用助眠云：声音轻柔悬浮于头顶天花板，且遇突发重鼓或广告自动柔化压低、绝不惊醒！
param("el",       "天花板高度 (度)", 62,   25,  84)
param("soft",     "云朵柔化温暖",    0.65, 0.0, 1.0)
param("duck",     "防惊醒柔压力度",  0.72, 0.0, 1.0)
param("bass_lvl", "轻柔低频保留",    0.68, 0.2, 1.0)
local guard = 0
function update(t, dt, meter, out)
    out.bassBypass(false)
    out.room("ambient")
    local spike = math.clamp((meter.onset * 0.75 + meter.rms * 0.45) - 0.35, 0.0, 1.0)
    local rate  = (spike > guard) and 28.0 or 1.8
    guard = math.lerp(guard, spike, math.clamp(dt * rate, 0.0, 1.0))

    local duckG = 1.0 - guard * 0.48 * p.duck
    local lpf   = math.lerp(11500, 4400, p.soft) * (1.0 - guard * 0.32 * p.duck)

    out.add("L",     34, p.el,      0.92 * duckG, { hpf = 75, lpf = lpf, room = 0.65 })
    out.add("R",    -34, p.el,      0.92 * duckG, { hpf = 75, lpf = lpf, room = 0.65 })
    out.add("DiffL", 72, p.el + 12, 0.48 * duckG, { hpf = 200, lpf = 3600, room = 0.92, delayMs = 22.0 })
    out.add("DiffR",-72, p.el + 12, 0.48 * duckG, { hpf = 200, lpf = 3600, room = 0.92, delayMs = 29.0 })
    out.add("Bass",   0, 20,        p.bass_lvl * duckG, { room = 0.35 })
end
)DEV30", false
        },
        {
            "T44", "G. 脑暴新创意", "7.1 原生全景旋转影院（清澈等响版）",
            "保留 7.1 电影/游戏原本的 8 路独立声道分离度，整间影院高速绕头旋转（可锁中置对白），2.0 下零梳状滤波清澈等响",
            R"DEV30(-- @ssfx: 1.0
-- @title: [T44] 7.1 原生全景旋转影院
-- @category: 脑暴新创意
-- @desc: 原生 5.1/7.1 零延迟直取 8 路独立声道整体绕头公转；2.0 立体声采用无重复延迟正交环绕，清澈不糊！
param("speed",   "整房旋转速度 (圈/秒)", 0.26, -0.75, 0.75)
param("lock_fc", "锁定纯净中置对白正前", 1,     0,    1)
param("elev",    "环绕高度仰角 (度)",    8,    -20,   45)
param("room",    "影院混响融合",         0.52,  0.0,  1.0)
local phase = 0
function update(t, dt, meter, out)
    phase = (phase - dt * p.speed * 360.0) % 360.0
    local fcAz = (p.lock_fc > 0.5) and 0.0 or phase
    local fcRm = (p.lock_fc > 0.5) and (p.room * 0.32) or p.room
    if meter.channels >= 6 then
        out.add("FC",  fcAz,         0,      1.0, { room = fcRm })
        out.add("FL",  phase + 30,   p.elev, 1.0, { room = p.room })
        out.add("FR",  phase - 30,   p.elev, 1.0, { room = p.room })
        out.add("SL",  phase + 90,   p.elev, 1.0, { room = p.room })
        out.add("SR",  phase - 90,   p.elev, 1.0, { room = p.room })
        if meter.channels ~= 6 then
            out.add("RL", phase + 135, p.elev, 1.0, { room = p.room })
            out.add("RR", phase - 135, p.elev, 1.0, { room = p.room })
        end
        out.add("LFE", 0, -30, 1.0, { lpf = 120, room = 0.15 })
    else
        -- 2.0 立体声模式：去掉旧版 Side 重复 5ms 延迟导致的梳状发糊，保持严格正交分路清澈通透！
        out.add("C",     fcAz,        0,      0.92, { room = fcRm })
        out.add("SideL", phase + 58,  p.elev, 0.94, { room = p.room * 0.80 })
        out.add("SideR", phase - 58,  p.elev, 0.94, { room = p.room * 0.80 })
        out.add("DiffL", phase + 135, p.elev, 0.84, { room = math.min(1.0, p.room + 0.30) })
        out.add("DiffR", phase - 135, p.elev, 0.84, { room = math.min(1.0, p.room + 0.30) })
    end
end
)DEV30", false
        },

        // =====================================================================
        // H. 视频灵感实验室（源自 B 站路径追踪 & HRTF 多场景双视频声学实测）
        // =====================================================================
        {
            "T45", "H. 视频灵感实验室", "声学建筑与材质沙盒（等响校准版）",
            "按物理声速 343m/s 实时模拟房间尺寸、墙面材质（羊毛吸音/木屋/石窟/紫水晶高频反射）与退至墙外门缝衍射，全程等响校准",
            R"DEV30(-- @ssfx: 1.0
-- @title: [T45] 声学建筑与材质沙盒
-- @category: 视频灵感实验室
-- @desc: 实时调节房间尺寸(3~40m)、墙面材质(0羊毛吸音→1木屋→2石窟→3紫水晶亮反射)与走出门外隔墙衍射，全程对齐默认响度！
param("size",     "房间尺寸 (米)",        12.0,  3.0,  40.0)
param("material", "材质 0毛/1木/2石/3晶",  2.0,  0.0,   3.0)
param("occlude",  "退至墙外 / 门缝衍射",   0.0,  0.0,   1.0)
param("direct",   "直达声清晰度",          1.0,  0.4,   1.4)

function update(t, dt, meter, out)
    out.room("hall")
    local m = math.clamp(p.material, 0.0, 3.0)
    local rGain, rHpf, rLpf, rWet
    if m <= 1.0 then
        rGain = math.lerp(0.0,  0.30, m)
        rHpf  = math.lerp(120,  150,  m)
        rLpf  = math.lerp(1200, 2400, m)
        rWet  = math.lerp(0.0,  0.34, m)
    elseif m <= 2.0 then
        local u = m - 1.0
        rGain = math.lerp(0.30, 0.50, u)
        rHpf  = math.lerp(150,  230,  u)
        rLpf  = math.lerp(2400, 6800, u)
        rWet  = math.lerp(0.34, 0.72, u)
    else
        local u = m - 2.0
        rGain = math.lerp(0.50, 0.58,  u)
        rHpf  = math.lerp(230,  1050,  u)
        rLpf  = math.lerp(6800, 17500, u)
        rWet  = math.lerp(0.72, 0.94,  u)
    end

    local dSide  = (p.size * 0.62) / 343.0 * 1000.0
    local dCeil  = (p.size * 0.52) / 343.0 * 1000.0
    local dFloor = (p.size * 0.28) / 343.0 * 1000.0
    local dRearL = (p.size * 1.18) / 343.0 * 1000.0
    local dRearR = (p.size * 1.37) / 343.0 * 1000.0

    local distAtten = 1.0 / (1.0 + math.max(0.0, p.size - 5.0) * 0.022)
    local sizeWet   = math.clamp((p.size - 3.0) / 37.0, 0.0, 1.0)
    local effWet    = math.clamp(rWet * (0.45 + 0.55 * sizeWet), 0.0, 0.98)

    local occ     = math.clamp(p.occlude, 0.0, 1.0)
    local inside  = 1.0 - 0.72 * occ
    local g1Raw   = rGain * distAtten * inside
    local g2Raw   = g1Raw * math.min(0.85, rGain * 1.25)

    -- 能量守恒等响归一：羊毛/木屋/石窟/紫水晶全程稳定对齐默认音乐响度 (~-0.5 dB)
    local reflPow = 1.0 + g1Raw * g1Raw * 0.36 + g2Raw * g2Raw * 0.22
    local norm    = 0.93 / math.sqrt(reflPow)
    local g1      = g1Raw * norm
    local g2      = g2Raw * norm

    local dirGain = p.direct * math.lerp(1.0, 0.24, occ) * norm
    local dirLpf  = 19200.0 * ((320.0 / 19200.0) ^ occ)
    local dirRoom = math.lerp(effWet * 0.65, 0.16, occ)
    out.add("L",  28, 0, dirGain, { id = 1, room = dirRoom, lpf = dirLpf })
    out.add("R", -28, 0, dirGain, { id = 2, room = dirRoom, lpf = dirLpf })

    out.add("L",     88,   4, g1,        { id = 3, room = effWet, hpf = rHpf, lpf = rLpf, delayMs = dSide })
    out.add("R",    -88,   4, g1,        { id = 4, room = effWet, hpf = rHpf, lpf = rLpf, delayMs = dSide * 1.07 })
    out.add("Mono",   0,  70, g1 * 0.68, { id = 5, room = effWet, hpf = rHpf, lpf = rLpf, delayMs = dCeil })
    out.add("Mono",   0, -55, g1 * 0.52, { id = 6, room = effWet * 0.75, hpf = rHpf, lpf = math.min(rLpf, 4800), delayMs = dFloor })

    out.add("R",  142, 14, g2, { id = 7, room = math.min(1.0, effWet + 0.10), hpf = rHpf, lpf = math.max(900, rLpf * 0.68), delayMs = dRearL })
    out.add("L", -142, 14, g2, { id = 8, room = math.min(1.0, effWet + 0.10), hpf = rHpf, lpf = math.max(900, rLpf * 0.68), delayMs = dRearR })

    if occ > 0.01 then
        local doorLpf = math.lerp(4200, 2400, occ)
        out.add("L",     68,   0, 0.64 * occ, { id = 9,  room = 0.86, hpf = 180, lpf = doorLpf, delayMs = dSide * 0.65 + 14.0 })
        out.add("R",     54,   0, 0.56 * occ, { id = 10, room = 0.86, hpf = 180, lpf = doorLpf, delayMs = dSide * 0.65 + 21.0 })
        out.add("Bass",   0, -16, 0.72 * occ, { id = 11, room = 0.18 })
    end
end
)DEV30", false
        },
        {
            "T46", "H. 视频灵感实验室", "强头影 · 呼吸变速 8D（高速等响版）",
            "超低频死锁正中、窄声束高速扫过 ±90° 吃满头影与 ITD、对侧颅外混响光环 + 随副歌能量呼吸加速",
            R"DEV30(-- @ssfx: 1.0
-- @title: [T46] 强头影 · 呼吸变速 8D
-- @category: 视频灵感实验室
-- @desc: 超低音死锁居中不晕头，紧凑声束高速扫过 ±90° 吃满单耳头影与时间差，副歌自然呼吸再加速！
param("speed",  "基础巡航速度 (圈/秒)", 0.24, -0.75, 0.75)
param("spread", "声束聚焦夹角 (度)",    36.0,  10.0, 110.0)
param("breath", "副歌/鼓点呼吸加速",    0.65,   0.0,   1.5)
param("halo",   "颅外空间包络感",       0.75,   0.0,   1.2)

local phase = 0
local env = 0

function update(t, dt, meter, out)
    out.room("hall")
    out.bassBypass(true)

    local targetEnv = math.clamp(meter.rms * 1.25 + meter.onset * 0.45, 0.0, 1.2)
    local alpha = 1.0 - math.exp(-dt / 0.30)
    env = env + alpha * (targetEnv - env)

    local effSpeed = p.speed * (1.0 + p.breath * env)
    phase = (phase - dt * effSpeed * 360.0) % 360.0

    local rad = math.rad(phase)
    local backAmt = math.clamp((-math.cos(rad) + 0.15) / 1.15, 0.0, 1.0)
    local beamLpf = math.lerp(19200.0, 10800.0, backAmt)
    local beamEl  = math.lerp(8.0, -4.0, backAmt)
    local half    = p.spread * 0.5
    local mainRm  = math.clamp(0.14 + 0.22 * p.halo, 0.0, 0.55)
    local haloG   = 0.28 * p.halo
    local norm    = 0.87 / math.sqrt(1.0 + haloG * haloG)

    out.add("L", phase + half, beamEl, norm, { id = 1, room = mainRm, lpf = beamLpf })
    out.add("R", phase - half, beamEl, norm, { id = 2, room = mainRm, lpf = beamLpf })

    if haloG > 0.01 then
        out.add("R", phase + 142, 16, haloG * norm, { id = 3, room = 1.0, hpf = 240, lpf = 4600, delayMs = 23.0 })
        out.add("L", phase - 142, 16, haloG * norm, { id = 4, room = 1.0, hpf = 240, lpf = 4600, delayMs = 31.0 })
    end
end
)DEV30", false
        },
        {
            "T47", "H. 视频灵感实验室", "物理多普勒 · 近圆椭圆飞掠",
            "柔和近圆椭圆轨道（离心率约 0.42）：前方近距高速呼啸掠过触发真多普勒变调，后方自然舒缓转弯绝不拖沓！",
            R"DEV30(-- @ssfx: 1.0
-- @title: [T47] 物理多普勒 · 椭圆飞掠
-- @category: 视频灵感实验室
-- @desc: 柔和近圆椭圆轨道(离心率 0.42)：前方高速俯冲掠过触发真多普勒音高下滑，后方舒缓绕回绝不拖沓！
param("speed",   "公转频率 (圈/秒)",       0.26, 0.08, 0.65)
param("doppler", "多普勒变调强度",         1.00, 0.00, 2.00)
param("height",  "掠过高度 (0赛道 1战机)", 0.35, 0.00, 1.00)
param("width",   "声像紧凑度 (度)",        30.0, 12.0, 90.0)

local th = 0

function update(t, dt, meter, out)
    out.room("hall")
    out.bassBypass(true)

    -- 柔和近圆椭圆 (a=14.4m, b=13.1m, c=6.0m, 离心率 e=0.42, 最近 8.4m / 最远 20.4m -> 仅 2.4x 节奏差!)
    th = (th + dt * p.speed * 2.0 * math.pi) % (2.0 * math.pi)
    local xw = 13.1 * math.sin(th)
    local yw = -6.0 + 14.4 * math.cos(th)
    local zw = p.height * (2.5 + 11.5 * (0.5 + 0.5 * math.cos(th)))

    local horiz = math.sqrt(xw * xw + yw * yw)
    local dist  = math.sqrt(horiz * horiz + zw * zw)
    local az    = math.deg(math.atan(-xw, yw))
    local el    = math.deg(math.atan(zw, math.max(horiz, 0.01)))

    -- 真物理声程传播延时 (24ms <-> 60ms 平滑连续变化 -> 干脆利落的多普勒呼啸!)
    local delayMs = 3.0 + (dist / 343.0) * 1000.0 * p.doppler
    local prox    = math.clamp((21.0 - dist) / 12.6, 0.0, 1.0)
    local gain    = math.lerp(0.64, 0.98, prox ^ 0.65)
    local lpf     = 5200.0 * ((19200.0 / 5200.0) ^ (prox ^ 0.65))
    local roomMix = math.lerp(0.84, 0.14, prox ^ 0.70)

    local half = p.width * 0.5 * (0.52 + 0.48 * prox)
    out.add("L", az + half, el, gain, { id = 1, room = roomMix, lpf = lpf, delayMs = delayMs })
    out.add("R", az - half, el, gain, { id = 2, room = roomMix, lpf = lpf, delayMs = delayMs })
end
)DEV30", false
        },
        {
            "T48", "H. 视频灵感实验室", "虚拟理发店 · 贴耳低语与远端乐队",
            "复刻经典虚拟理发店的极致距离反差：主唱极干清澈沿椅背在左右耳畔明快踱步，伴奏乐队推远至右前大厅",
            R"DEV30(-- @ssfx: 1.0
-- @title: [T48] 虚拟理发店 · 贴耳低语与远端乐队
-- @category: 视频灵感实验室
-- @desc: 极干清澈人声沿椅背在左右耳畔明快踱步（带零延迟气声补清），伴奏乐队推远至右前大厅！
param("walk_spd",  "绕椅踱步速度 (0固定)", 0.18,   0.0,  0.55)
param("ear_pos",   "固定方位 (+左/-右)",   88.0, -135.0, 135.0)
param("band_dist", "远处乐队退远程度",     0.72,   0.1,  1.00)
param("vocal",     "贴耳人声干度增益",     0.96,   0.5,  1.40)

local walkPhase = 0

function update(t, dt, meter, out)
    out.room("hall")
    local vocalAz
    if p.walk_spd > 0.005 then
        walkPhase = (walkPhase + dt * p.walk_spd * 2.0 * math.pi) % (2.0 * math.pi)
        vocalAz = 180.0 - 88.0 * math.sin(walkPhase)
    else
        vocalAz = p.ear_pos
    end

    out.add("C",    vocalAz, 4.0, 0.72 * p.vocal, { id = 1, room = 0.0, hpf = 85 })
    out.add("Mono", vocalAz, 4.0, 0.34 * p.vocal, { id = 6, room = 0.0, hpf = 2000 })

    local d         = math.clamp(p.band_dist, 0.1, 1.0)
    local bandLpf   = 14000.0 * ((2400.0 / 14000.0) ^ d)
    local bandGain  = math.lerp(0.86, 0.50, d)
    local bandDelay = math.lerp(10.0, 32.0, d)
    out.add("SideL", -26, -2, bandGain, { id = 2, room = 0.94, lpf = bandLpf, delayMs = bandDelay })
    out.add("SideR", -52, -2, bandGain, { id = 3, room = 0.94, lpf = bandLpf, delayMs = bandDelay + 7.0 })
    out.add("DiffL",  118, 16, 0.34 * d, { id = 4, room = 1.0, hpf = 240, lpf = bandLpf * 0.85, delayMs = bandDelay + 24.0 })
    out.add("DiffR", -125, 16, 0.38 * d, { id = 5, room = 1.0, hpf = 240, lpf = bandLpf * 0.85, delayMs = bandDelay + 31.0 })
end
)DEV30", false
        },
        {
            "T49", "H. 视频灵感实验室", "8 方位声学罗盘巡检（方位自测）",
            "复刻 8 方位点名演示：让音乐依次在正前/右前/正右/右后/正后/左后/正左/左前干脆驻留，可手动定格并对比消声与大厅",
            R"DEV30(-- @ssfx: 1.0
-- @title: [T49] 8 方位声学罗盘巡检
-- @category: 视频灵感实验室
-- @desc: 顺时针干脆驻留 8 大标准环绕方位（正前→右前→正右→右后→正后→左后→正左→左前），用任意歌曲自测 3D 定位！
param("step_sec",  "每方位驻留 (秒)",     0.75, 0.25, 4.0)
param("manual",    "手动定格 (0自动 1-8)", 0.0,  0.0,  8.0)
param("room_mix",  "空间混响 (0消声 1厅)", 0.45, 0.0,  1.0)
param("lock_bass", "超低音居中锁定",       1.0,  0.0,  1.0)

local timer = 0
local curAz = 0

function update(t, dt, meter, out)
    out.room("hall")
    out.bassBypass(p.lock_bass > 0.5)

    local targetAz
    if p.manual >= 0.5 then
        local idx = math.clamp(math.floor(p.manual + 0.5) - 1, 0, 7)
        targetAz = -idx * 45.0
    else
        timer = timer + dt
        local idx = math.floor(timer / math.max(p.step_sec, 0.15)) % 8
        targetAz = -idx * 45.0
    end

    local diff = ((targetAz - curAz + 180.0) % 360.0) - 180.0
    local alpha = 1.0 - math.exp(-dt / 0.030)
    curAz = curAz + diff * alpha

    out.add("L", curAz + 14.0, 4.0, 0.87, { id = 1, room = p.room_mix })
    out.add("R", curAz - 14.0, 4.0, 0.87, { id = 2, room = p.room_mix })
end
)DEV30", false
        },

        // =====================================================================
        // I. 垂直高度实验室（利用耳廓高频扫频 + 左右冠状面过顶 + 物理重力，最大化高度感）
        // =====================================================================
        {
            "T50", "I. 垂直高度实验室", "垂直摩天轮 / 彩虹过顶摆（零前后混淆）",
            "把双箱旋转竖过来 90° 放到「左耳↔头顶↔右耳↔脚底」冠状面，彻底消除前后混淆，高度感极度鲜明",
            R"DEV30(-- @ssfx: 1.0
-- @title: [T50] 垂直摩天轮 / 彩虹过顶摆
-- @category: 垂直高度实验室
-- @desc: 沿「左耳→头顶正上方→右耳→脚底」垂直冠状面飞旋，可一键切「360° 摩天轮」或「过顶彩虹钟摆」，零前后混淆！
param("speed",  "运行速度 (圈/秒)",     0.28, -0.80, 0.80)
param("mode",   "模式 (0摩天轮 1彩虹摆)", 0,     0,    1)
param("spread", "双箱夹角 (度)",        60.0,  20.0, 140.0)
param("room",   "空间混响融合",         0.52,  0.0,  1.0)

local phase = 0

local function coronalToSph(deg)
    local r = math.rad(deg)
    local xw = -math.cos(r)
    local zw =  math.sin(r)
    local yw =  0.22
    local h  = math.sqrt(xw * xw + yw * yw)
    return math.deg(math.atan(-xw, yw)), math.deg(math.atan(zw, h))
end

function update(t, dt, meter, out)
    out.room("ambient")
    out.bassBypass(true)

    local aL, aR
    local half = p.spread * 0.5
    if p.mode > 0.5 then
        phase = (phase + dt * p.speed * 2.0 * math.pi) % (2.0 * math.pi)
        local center = 90.0 + 86.0 * math.sin(phase)
        aL = center - half * 0.65
        aR = center + half * 0.65
    else
        phase = (phase + dt * p.speed * 360.0) % 360.0
        aL = phase - half
        aR = phase + half
    end

    local azL, elL = coronalToSph(aL)
    local azR, elR = coronalToSph(aR)
    local norm = math.lerp(0.78, 0.92, math.clamp((p.spread - 20.0) / 100.0, 0.0, 1.0))
    if p.mode > 0.5 then norm = norm * 0.89 end

    -- 过顶保持极亮空气感，落到脚底略微变暖，强化大脑上下高度锚定
    local lpfL = math.lerp(11500.0, 19200.0, math.clamp((elL + 80.0) / 160.0, 0.0, 1.0))
    local lpfR = math.lerp(11500.0, 19200.0, math.clamp((elR + 80.0) / 160.0, 0.0, 1.0))

    out.add("L", azL, elL, norm, { id = 1, room = p.room, lpf = lpfL })
    out.add("R", azR, elR, norm, { id = 2, room = p.room, lpf = lpfR })
end
)DEV30", false
        },
        {
            "T51", "I. 垂直高度实验室", "天顶落瀑 · 重力星雨（头顶倾泻）",
            "前方保留平视主舞台作参照，6 股高频泛音雨滴按重力加速度从正头顶 +84° 不断向四周坠落至脚底",
            R"DEV30(-- @ssfx: 1.0
-- @title: [T51] 天顶落瀑 · 重力星雨
-- @category: 垂直高度实验室
-- @desc: 平视主舞台作稳定高度参照，6 股晶莹高频星雨按真实重力加速度从头顶 +84° 源源不断倾泻坠向脚底！
param("speed",  "星雨下落速度",    0.38, 0.10, 1.10)
param("rain",   "落瀑水幕浓度",    0.72, 0.15, 1.25)
param("bright", "星雨起频 (Hz)",   2400, 1000, 4800)
param("room",   "空灵空间感",      0.85, 0.10, 1.00)

local fallPh = 0
local dropAz = { 0, 60, 120, 180, -120, -60 }

function update(t, dt, meter, out)
    out.room("reverberant")
    fallPh = (fallPh + dt * p.speed) % 1.0

    local norm = 0.88 / math.sqrt(1.0 + 0.36 * p.rain * p.rain)
    -- 1-2: 平视参照主舞台（极干清晰，衬托头顶落瀑高度差）
    out.add("L",  26, -4, norm, { id = 1, room = 0.24 })
    out.add("R", -26, -4, norm, { id = 2, room = 0.24 })

    -- 3-8: 6 股交错下落的纯高频重力雨滴（精确踩中 2.4k~16kHz 耳廓高度敏感区）
    for k = 1, 6 do
        local u    = (fallPh + (k - 1) / 6.0) % 1.0
        local grav = u * u
        local el   = math.lerp(84.0, -68.0, grav)
        local env  = math.sin(math.pi * u)
        local src  = (k % 2 == 1) and "L" or "R"
        local g    = 0.56 * p.rain * env * norm
        local lpf  = math.lerp(17500.0, 5200.0, grav)
        out.add(src, dropAz[k], el, g, {
            id = 2 + k, hpf = p.bright, lpf = lpf,
            room = p.room, delayMs = 52.0 + k * 38.0
        })
    end
end
)DEV30", false
        },
        {
            "T52", "I. 垂直高度实验室", "节拍垂直喷泉 · 烟花升空",
            "每当重鼓或强拍落下，4 颗高频声光球受推力垂直发射冲上头顶 +85° 天顶，再按物理重力优雅回落耳边",
            R"DEV30(-- @ssfx: 1.0
-- @title: [T52] 节拍垂直喷泉 · 烟花升空
-- @category: 垂直高度实验室
-- @desc: 音频联动重力喷泉：每一下重拍把高频星火垂直发射冲向 +86° 头顶，到顶点后再随重力缓缓坠落！
param("power", "喷泉发射高度", 1.10, 0.40, 1.80)
param("grav",  "重力回落快慢", 1.00, 0.35, 2.20)
param("spark", "头顶烟花亮度", 0.78, 0.15, 1.30)
param("spin",  "喷泉慢转速度", 0.14, 0.00, 0.50)

local jetH  = { 0, 0, 0, 0 }
local jetV  = { 0, 0, 0, 0 }
local nextJ = 1
local cd    = 0
local spinP = 0

function update(t, dt, meter, out)
    out.room("reverberant")
    spinP = (spinP - dt * p.spin * 360.0) % 360.0
    cd = math.max(0.0, cd - dt)

    local hit = meter.onset * 0.75 + meter.bass * 0.35 + meter.high * 0.25
    if hit > 0.34 and cd <= 0.0 then
        jetV[nextJ] = (145.0 + hit * 95.0) * p.power
        nextJ = (nextJ % 4) + 1
        cd = 0.13
    end

    local norm = 0.74 / math.sqrt(1.0 + 0.32 * p.spark * p.spark)
    out.add("L",  30, -8, norm, { id = 1, room = 0.28 })
    out.add("R", -30, -8, norm, { id = 2, room = 0.28 })

    local baseAz = { 42, -42, 132, -132 }
    for k = 1, 4 do
        jetV[k] = jetV[k] - 250.0 * p.grav * dt
        jetH[k] = jetH[k] + jetV[k] * dt
        if jetH[k] < 0.0 then
            jetH[k] = 0.0
            jetV[k] = 0.0
        elseif jetH[k] > 105.0 then
            jetH[k] = 105.0
            jetV[k] = math.min(jetV[k], 0.0)
        end

        local hNorm = math.clamp(jetH[k] / 90.0 + meter.high * 0.18, 0.0, 1.0)
        local el    = math.lerp(-18.0, 86.0, hNorm)
        local g     = (0.20 + 0.56 * hNorm) * p.spark * norm
        local src   = (k % 2 == 1) and "L" or "R"
        out.add(src, spinP + baseAz[k], el, g, {
            id = 2 + k, hpf = 1600, lpf = math.lerp(6500.0, 18500.0, hNorm),
            room = math.lerp(0.45, 0.95, hNorm), delayMs = 30.0 + k * 24.0
        })
    end
end
)DEV30", false
        },
        {
            "T53", "I. 垂直高度实验室", "垂直升降梯 · 自由落体多普勒",
            "把多普勒竖起来！声场始终在正前竖井内从头顶 +72° 贴脸高速俯冲穿过耳边坠至脚底 -72°（可切向上升空）",
            R"DEV30(-- @ssfx: 1.0
-- @title: [T53] 垂直升降梯 · 自由落体多普勒
-- @category: 垂直高度实验室
-- @desc: 始终位于正前竖井（零前后混淆）：声场从头顶 +72° 贴脸俯冲至脚底 -72° 触发真垂直多普勒变调，可一键切火箭升空！
param("speed",   "升降频率 (圈/秒)",       0.26, 0.08, 0.65)
param("doppler", "垂直多普勒变调",         1.00, 0.00, 2.00)
param("upward",  "贴脸方向 (0俯冲 1升空)", 0,    0,    1)
param("width",   "声像宽度 (度)",          36.0, 14.0, 85.0)

local ph = 0

function update(t, dt, meter, out)
    out.room("hall")
    out.bassBypass(true)

    local dir = (p.upward > 0.5) and -1.0 or 1.0
    ph = (ph + dir * dt * p.speed * 2.0 * math.pi) % (2.0 * math.pi)

    -- 正前 Y-Z 纵切竖井椭圆：始终在前方 (yw>0 杜绝前后混淆)，ph=pi 贴脸 2.2m 极速穿过，ph=0 在 9.8m 处柔和回返
    local yw   = 6.0 + 3.8 * math.cos(ph)
    local zw   = 11.2 * math.sin(ph)
    local dist = math.sqrt(yw * yw + zw * zw)
    local el   = math.deg(math.atan(zw, math.max(yw, 0.1)))

    local delayMs = 3.0 + (dist / 343.0) * 1000.0 * p.doppler
    local prox    = math.clamp((13.0 - dist) / 10.8, 0.0, 1.0)
    local gain    = math.lerp(0.84, 1.34, prox ^ 0.65)
    local lpf     = 4800.0 * ((19200.0 / 4800.0) ^ (prox ^ 0.65))
    local roomMix = math.lerp(0.86, 0.12, prox ^ 0.72)

    local half = p.width * 0.5 * (0.55 + 0.45 * prox)
    out.add("L",  half, el, gain, { id = 1, room = roomMix, lpf = lpf, delayMs = delayMs })
    out.add("R", -half, el, gain, { id = 2, room = roomMix, lpf = lpf, delayMs = delayMs })
end
)DEV30", false
        },
        {
            "T54", "I. 垂直高度实验室", "阁楼天窗乐队（楼上版 T33）",
            "T33 楼下开趴的楼上镜像：乐队在正头顶二楼天花板上方演奏，拉动「推开天窗」滑块清亮歌声瞬间从斜上方倾泻下来",
            R"DEV30(-- @ssfx: 1.0
-- @title: [T54] 阁楼天窗乐队（楼上版）
-- @category: 垂直高度实验室
-- @desc: T33 的楼上镜像：头顶 +76° 天花板传来温暖阁楼乐声，推开「斜上方天窗」清亮歌声瞬间如阳光倾泻而下！
param("skylight", "推开斜上方天窗", 0.55, 0.0, 1.0)
param("ceiling",  "天花板隔音厚度", 0.62, 0.1, 1.0)
param("sky_az",   "天窗方位 (度)",  24.0, -90.0, 90.0)
param("room",     "房间回响感",     0.58, 0.1, 1.0)

function update(t, dt, meter, out)
    out.bassBypass(false)
    out.room("ambient")

    local ceilLpf = math.lerp(2200, 680, p.ceiling)
    local open    = math.clamp(p.skylight, 0.0, 1.0)
    local norm    = 0.94 / math.sqrt(1.0 + 0.62 * open * open)

    -- 1-3: 正头顶天花板穿透层 (+68° ~ +84° 高空压顶感)
    out.add("L",     40, 68, 0.78 * norm, { id = 1, lpf = ceilLpf, room = p.room })
    out.add("R",    -40, 68, 0.78 * norm, { id = 2, lpf = ceilLpf, room = p.room })
    out.add("Mono",   0, 84, 0.58 * norm, { id = 3, lpf = 260,     room = 0.45 })

    -- 4-5: 斜上方天窗清亮倾泻层 (+54° 高位直达清亮高频)
    local skyG   = (0.18 + 0.92 * open) * norm
    local skyLpf = math.lerp(3000, 16500, open)
    out.add("L", p.sky_az + 14, 54, skyG, { id = 4, hpf = 280, lpf = skyLpf, room = p.room * 0.72, delayMs = 9.0 })
    out.add("R", p.sky_az - 14, 54, skyG, { id = 5, hpf = 280, lpf = skyLpf, room = p.room * 0.72, delayMs = 11.0 })

    -- 6: 脚底微弱地板反射（拉出“声源在高空、反射在地面”的强垂直纵深）
    out.add("Mono", -p.sky_az, -46, 0.28 * open * norm, { id = 6, hpf = 420, lpf = 3200, room = 0.88, delayMs = 26.0 })
end
)DEV30", false
        },
        {
            "T55", "I. 垂直高度实验室", "3D 球面螺旋丝带（水平+垂直双轴）",
            "水平高速绕头的同时，仰角在脚底 -58° 与头顶 +80° 之间大幅上下编织，并配一条反向高频光带拉满上下立体对比",
            R"DEV30(-- @ssfx: 1.0
-- @title: [T55] 3D 球面螺旋丝带
-- @category: 垂直高度实验室
-- @desc: 水平 60° 双箱高速绕头的同时在 -58° 脚底与 +80° 头顶间大幅螺旋起伏，对侧反向高频光带实时拉满上下立体感！
param("az_spd", "水平旋转速度", 0.30, -0.80, 0.80)
param("el_spd", "上下起伏速度", 0.22,  0.04, 0.65)
param("ribbon", "反向高频光带", 0.55,  0.00, 1.00)
param("room",   "空间混响融合", 0.60,  0.00, 1.00)

local azPh = 0
local elPh = 0

function update(t, dt, meter, out)
    out.room("ambient")
    out.bassBypass(true)

    azPh = (azPh - dt * p.az_spd * 360.0) % 360.0
    elPh = (elPh + dt * p.el_spd * 2.0 * math.pi) % (2.0 * math.pi)

    local s   = math.sin(elPh)
    local el  = 11.0 + 69.0 * s        -- -58° (脚底) <-> +80° (头顶)
    local inv = 11.0 - 69.0 * s        -- 反向高度对照光带！
    local norm = 0.84 / math.sqrt(1.0 + 0.28 * p.ribbon * p.ribbon)

    out.add("L", azPh + 30.0, el, norm, { id = 1, room = p.room })
    out.add("R", azPh - 30.0, el, norm, { id = 2, room = p.room })

    if p.ribbon > 0.02 then
        local rg = 0.44 * p.ribbon * norm
        out.add("R", azPh + 150.0, inv, rg, { id = 3, hpf = 1800, lpf = 14000, room = 0.88, delayMs = 46.0 })
        out.add("L", azPh - 150.0, inv, rg, { id = 4, hpf = 1800, lpf = 14000, room = 0.88, delayMs = 58.0 })
    end
end
)DEV30", false
        }
    };
    return kDev;
}

const std::array<WorkshopInspirationChip, 6>& getWorkshopInspirationChips() {
    static const std::array<WorkshopInspirationChip, 6> kChips = {{
        { "双箱绕头 8D", "让听歌时声音像是有两个音箱围着我的脑袋顺时针不断转圈，可以调速度和仰角" },
        { "车载音响",   "模拟坐在左舵汽车驾驶座听 6 扬声器车载音响，左前门略近、车厢低音饱满" },
        { "隔壁放歌",   "模拟隔壁房间在放歌，隔着一堵墙从左前方传过来，声音发闷带一点走廊回声" },
        { "ASMR 耳畔",  "模拟歌手极干零混响贴在我左耳边轻轻唱歌，伴奏温柔退远到周围" },
        { "鼓点呼吸",   "根据音乐的低音鼓点让声场宽度自动呼吸扩张，安静段落慢慢收窄回来" },
        { "山谷回音",   "模拟空旷山谷回音，主声在前方，四周远山依次传来 4 次逐渐变闷变弱的回声" }
    }};
    return kChips;
}

std::string buildWorkshopAiPrompt(std::string_view userIdea) {
    std::string idea(userIdea);
    while (!idea.empty() && (idea.front() == ' ' || idea.front() == '\t' || idea.front() == '\r' || idea.front() == '\n')) idea.erase(idea.begin());
    while (!idea.empty() && (idea.back() == ' ' || idea.back() == '\t' || idea.back() == '\r' || idea.back() == '\n')) idea.pop_back();
    if (idea.empty()) {
        idea = "（请把这里替换为你想听的空间效果，例如：主唱固定在正前方不动，左右伴奏像萤火虫一样在头顶缓慢飘动）";
    }

    std::string prompt;
    prompt.reserve(2400);
    prompt += "请为实时 3D 空间音频软件 SpatialStage「创意工坊」编写 Lua 脚本。\n";
    prompt += "【用户需求】" + idea + "\n\n";
    prompt += R"SSFX(【唯一可用 API（沙盒仅含标准 math 库及 math.clamp/lerp，严禁 io/os/死循环/编造未列出接口）】
1. 顶层声明滑块参数（最多 8 个，不返回值！严禁写 local x = param(...)，请在 update 内读 p.x）：
   param("id", "中文名", 默认值, 最小值, 最大值)  -- 开关可用 0, 0, 1，用 p.id > 0.5 判断
2. 每帧回调（每 5.3ms 调用一次，t=总秒数, dt=帧间隔秒）：
   function update(t, dt, meter, out)
   - meter（只读包络 0..1）：rms, rmsL, rmsR, bass(低频鼓点), mid(中频), high(高频), onset(瞬态重击), channels(2/6/8)
   - out.add(source, azDeg, elDeg, gain [, opts])  -- 每帧最多 12 个虚拟声源
     * source: "L", "R", "Mono", "C"(剥离出的中置人声), "SideL", "SideR"(去人声左右伴奏),
               "Diff", "DiffL", "DiffR"(去人声环境漫射), "Bass"(<100Hz低频)
               （原生 5.1/7.1 多声道输入时还可选直接读取独立声道: "FL","FR","FC","LFE","SL","SR","RL","RR"，2.0 下自动回落）
     * azDeg(水平角，左正右负！): 0=正前, +45=左前, +90=正左, -45=右前, -90=正右, ±180=正后；顺时针旋转=角度递减
     * elDeg(垂直仰角): -90=脚下 .. 0=平视 .. +90=头顶
     * gain: 0.0..2.0
     * opts(可选表): { room=0..1(0极干贴耳..1房间混响), lpf=40..20000(低通Hz), hpf=20..12000(高通Hz), delayMs=0..1000(延迟毫秒) }
   - out.bassBypass(bool): 默认 true(保留<80Hz直通防旋转晕头)；做收音机/电话/隔墙/单耳/低音定位移动时必设为 false
   - out.room(mode): 可选切换声学空间 "ambient"(默认听音室) | "direct"(消声室贴耳) | "reverberant"(混响大厅/影院)

【铁律、响度对齐与能力边界】
- 响度对齐（防止切预设音量骤增/骤降）：
  1. 以 `L@0.95 + R@0.95` 或 `Mono@0.95` 为 `0 dB` 标准基准；若叠加多路回声/墙壁反射，务必按能量守恒乘以 `norm = 0.90 / math.sqrt(1 + sum(g_refl^2))`，避免越叠越响。
  2. 严禁 2.0 重复叠加：`meter.channels <= 2` 时，`L/R`（及 `FL/FR`）已含完整信号，严禁与 `C/SideL/SideR/Diff` 同开 `1.0`（会双倍叠音暴涨 +4~6 dB）；写 7.1 脚本请用 `if meter.channels >= 6 then ... else ... end` 分支兼容。
  3. 窄带滤波补偿：重度低通/带通（收音机/隔墙/高音喇叭/震地板）会掉 3~5 dB 响度，可把保留频段增益适当补到 `1.15 ~ 1.45` 对齐日常听感。
- 音质与动感建议：
  1. 做「近耳极干 vs 远处混响」反差时，请用 `out.room("reverberant")` 并给近声 `room=0.0`、远声 `room=0.9`（注意 `out.room("direct")` 会强制全局 `room=0`！）；独奏人声避免把 `Side/Diff` 延迟 3~15ms 导致梳状发糊，可给贴耳声叠加少量高频 `Mono` (`hpf=2000, room=0`) 保持气声清晰。
  2. 旋转/摆动默认速度建议 `0.22 ~ 0.35 圈/秒`（过慢听感不明显），必须在顶层 `local phase = 0` 用 `dt` 积分（严禁用 `t * p.speed`！）；随机飘移用多频率 sin/cos 叠加，严禁每帧 `math.random()`。
- 诚实边界：引擎基于实时数学拆流与 3D 球面双耳渲染，不支持具体乐器(吉他/钢琴)AI分轨、变速变调(Slowed/Nightcore)、变声电音、头部追踪传感器、歌词语义识别或独立合成白噪音/纯音。若超出边界，必须在 @desc 和末尾诚实说明限制，并提供最接近的空间近似脚本。

【参考范例】
```lua
-- @title: 双音箱顺时针环绕
-- @desc: 人声可选锁定正前，伴奏围着头部顺时针高速平滑旋转，响度对齐、调速无跳变。
param("speed", "旋转速度 (圈/秒)", 0.30, 0.0, 1.0)
param("lock_c", "主唱固定正前", 1, 0, 1)
local phase = 0
function update(t, dt, meter, out)
    phase = (phase - dt * p.speed * 360) % 360
    if p.lock_c > 0.5 then
        out.add("C", 0, 0, 0.94)
        out.add("SideL", phase + 60, 10, 0.94)
        out.add("SideR", phase - 60, 10, 0.94)
        out.add("DiffL", 120, 20, 0.50)
        out.add("DiffR", -120, 20, 0.50)
    else
        out.add("L", phase + 60, 0, 0.95)
        out.add("R", phase - 60, 0, 0.95)
    end
end
```
【输出要求】仅输出一个可直接运行的 ```lua 代码块（前两行必须为 `-- @title:` 与 `-- @desc:`），代码块后最多附 2 句中文说明。)SSFX";
    return prompt;
}

std::string exportWorkshopShareCard(std::string_view cleanCode,
                                    std::string_view title,
                                    std::string_view author,
                                    std::string_view category,
                                    std::string_view desc,
                                    const std::vector<WorkshopParamSpec>& params,
                                    const std::array<float, kMaxWorkshopParams>& liveParamVals,
                                    const std::array<float, kMaxWorkshopObjects>* orbAzOff,
                                    const std::array<float, kMaxWorkshopObjects>* orbElOff,
                                    const std::array<float, kMaxWorkshopObjects>* orbGainMul) {
    // Strip existing top metadata header lines so we emit a single crisp canonical header
    std::string body;
    body.reserve(cleanCode.size() + 256);
    size_t pos = 0;
    while (pos <= cleanCode.size()) {
        size_t nl = cleanCode.find('\n', pos);
        if (nl == std::string_view::npos) nl = cleanCode.size();
        std::string line(cleanCode.substr(pos, nl - pos));
        if (!line.empty() && line.back() == '\r') line.pop_back();

        std::string trimmed = line;
        while (!trimmed.empty() && (trimmed.front() == ' ' || trimmed.front() == '\t')) trimmed.erase(trimmed.begin());
        const bool isMetaHdr =
            trimmed.rfind("-- [SpatialStage", 0) == 0 ||
            trimmed.rfind("-- @ssfx:", 0) == 0 ||
            trimmed.rfind("-- @title:", 0) == 0 ||
            trimmed.rfind("-- @author:", 0) == 0 ||
            trimmed.rfind("-- @category:", 0) == 0 ||
            trimmed.rfind("-- @desc:", 0) == 0 ||
            trimmed.rfind("-- @orb_offset:", 0) == 0;

        if (!isMetaHdr) {
            // Match ONLY exact first quoted argument of param("id" | 'id', ...) and escape label quotes!
            auto parseParamFirstArgId = [](std::string_view t, std::string& outId) -> bool {
                if (t.size() < 8 || t.rfind("param", 0) != 0) return false;
                size_t p = 5;
                while (p < t.size() && (t[p] == ' ' || t[p] == '\t')) ++p;
                if (p >= t.size() || t[p] != '(') return false;
                ++p;
                while (p < t.size() && (t[p] == ' ' || t[p] == '\t')) ++p;
                if (p >= t.size() || (t[p] != '"' && t[p] != '\'')) return false;
                const char q = t[p++];
                const size_t start = p;
                while (p < t.size() && t[p] != q) ++p;
                if (p >= t.size()) return false;
                outId.assign(t.substr(start, p - start));
                return true;
            };
            auto escapeLuaString = [](std::string_view s) {
                std::string esc;
                esc.reserve(s.size() + 4);
                for (char ch : s) {
                    if (ch == '\\' || ch == '"') esc.push_back('\\');
                    if (ch != '\r' && ch != '\n') esc.push_back(ch);
                }
                return esc;
            };
            std::string argId;
            if (parseParamFirstArgId(trimmed, argId)) {
                for (size_t i = 0; i < params.size() && i < static_cast<size_t>(kMaxWorkshopParams); ++i) {
                    if (argId == params[i].id) {
                        const float curVal = std::clamp(liveParamVals[i], params[i].minVal, params[i].maxVal);
                        line = std::string("param(\"") + params[i].id + "\", \"" + escapeLuaString(params[i].label) + "\", " +
                               formatCompactFloat(curVal) + ", " +
                               formatCompactFloat(params[i].minVal) + ", " +
                               formatCompactFloat(params[i].maxVal) + ")";
                        break;
                    }
                }
            }
            body += line;
            body.push_back('\n');
        }
        if (nl == cleanCode.size()) break;
        pos = nl + 1;
    }

    while (!body.empty() && (body.front() == '\n' || body.front() == '\r')) body.erase(body.begin());

    std::ostringstream oss;
    oss << "-- [SpatialStage 创意工坊音效卡] 复制整段文本，打开 SpatialStage 创意工坊点「粘贴并运行」即可同款听歌\n";
    oss << "-- @ssfx: 1.0\n";
    oss << "-- @title: "    << (title.empty() ? "自定义空间音效" : std::string(title)) << "\n";
    oss << "-- @author: "   << (author.empty() ? "创意工坊用户" : std::string(author)) << "\n";
    oss << "-- @category: " << (category.empty() ? "社区创作" : std::string(category)) << "\n";
    if (!desc.empty()) {
        oss << "-- @desc: " << desc << "\n";
    }
    if (orbAzOff || orbElOff || orbGainMul) {
        for (int i = 0; i < kMaxWorkshopObjects; ++i) {
            const float dAz = (orbAzOff && std::isfinite((*orbAzOff)[static_cast<size_t>(i)]))
                ? (*orbAzOff)[static_cast<size_t>(i)] : 0.0f;
            const float dEl = (orbElOff && std::isfinite((*orbElOff)[static_cast<size_t>(i)]))
                ? (*orbElOff)[static_cast<size_t>(i)] : 0.0f;
            const float gMul = (orbGainMul && std::isfinite((*orbGainMul)[static_cast<size_t>(i)]))
                ? std::clamp((*orbGainMul)[static_cast<size_t>(i)], 0.0f, 2.0f) : 1.0f;
            if (std::abs(dAz) >= 0.25f || std::abs(dEl) >= 0.25f || std::abs(gMul - 1.0f) >= 0.01f) {
                oss << "-- @orb_offset: " << i << ","
                    << formatCompactFloat(dAz) << ","
                    << formatCompactFloat(dEl) << ","
                    << formatCompactFloat(gMul) << "\n";
            }
        }
    }
    oss << "\n" << body;
    return oss.str();
}

void parseWorkshopOrbOffsets(std::string_view rawCode,
                             std::array<float, kMaxWorkshopObjects>& outAz,
                             std::array<float, kMaxWorkshopObjects>& outEl,
                             std::array<float, kMaxWorkshopObjects>& outGainMul) noexcept {
    outAz.fill(0.0f);
    outEl.fill(0.0f);
    outGainMul.fill(1.0f);

    size_t pos = 0;
    while (pos < rawCode.size()) {
        size_t nl = rawCode.find('\n', pos);
        if (nl == std::string_view::npos) nl = rawCode.size();
        std::string_view line = rawCode.substr(pos, nl - pos);
        while (!line.empty() && (line.front() == ' ' || line.front() == '\t')) line.remove_prefix(1);
        constexpr std::string_view kPrefix = "-- @orb_offset:";
        if (line.size() > kPrefix.size() && line.substr(0, kPrefix.size()) == kPrefix) {
            std::string rest(line.substr(kPrefix.size()));
            int idx = -1;
            float dAz = 0.0f, dEl = 0.0f, gMul = 1.0f;
            if (std::sscanf(rest.c_str(), " %d , %f , %f , %f", &idx, &dAz, &dEl, &gMul) == 4) {
                if (idx >= 0 && idx < kMaxWorkshopObjects &&
                    std::isfinite(dAz) && std::isfinite(dEl) && std::isfinite(gMul)) {
                    outAz[static_cast<size_t>(idx)] = std::remainder(dAz, 360.0f);
                    outEl[static_cast<size_t>(idx)] = std::clamp(dEl, -180.0f, 180.0f);
                    outGainMul[static_cast<size_t>(idx)] = std::clamp(gMul, 0.0f, 2.0f);
                }
            }
        }
        if (nl == rawCode.size()) break;
        pos = nl + 1;
    }
}

std::wstring getWorkshopUserDir() {
    std::wstring dir = ConfigStore::getConfigDir() + L"\\workshop";
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    return dir;
}

std::wstring getWorkshopDraftPath() {
    return ConfigStore::getConfigDir() + L"\\workshop_active.ssfx";
}

std::vector<WorkshopPresetEntry> loadUserWorkshopPresets() {
    std::vector<WorkshopPresetEntry> out;
    const std::wstring dir = getWorkshopUserDir();
    std::error_code ec;
    if (!std::filesystem::exists(dir, ec)) return out;

    for (const auto& entry : std::filesystem::directory_iterator(dir, ec)) {
        if (!entry.is_regular_file()) continue;
        const auto ext = entry.path().extension().wstring();
        if (ext != L".ssfx" && ext != L".lua") continue;

        std::ifstream ifs(entry.path(), std::ios::binary);
        if (!ifs) continue;
        std::stringstream ss;
        ss << ifs.rdbuf();
        const std::string content = ss.str();
        if (content.empty()) continue;

        WorkshopCompileResult parsed = extractAndSanitizeWorkshopScript(content);
        WorkshopPresetEntry p{};
        p.id        = "user_" + AudioDeviceManager::wideToUtf8(entry.path().stem().wstring());
        p.title     = !parsed.metaTitle.empty() ? parsed.metaTitle
                                                : AudioDeviceManager::wideToUtf8(entry.path().stem().wstring());
        p.author    = !parsed.metaAuthor.empty() ? parsed.metaAuthor : "我的收藏";
        p.category  = !parsed.metaCategory.empty() ? parsed.metaCategory : "我的收藏";
        p.desc      = !parsed.metaDesc.empty() ? parsed.metaDesc : "用户收藏的自定义空间音效脚本";
        p.code      = content;
        p.isBuiltIn = false;
        p.filePath  = entry.path().wstring();
        out.push_back(std::move(p));
    }

    std::sort(out.begin(), out.end(), [](const WorkshopPresetEntry& a, const WorkshopPresetEntry& b) {
        return a.title < b.title;
    });
    return out;
}

bool saveUserWorkshopPreset(const std::string& title, const std::string& shareCardCode, std::wstring* outSavedPath) {
    const std::wstring dir = getWorkshopUserDir();
    const std::wstring stem = sanitizeFileNameW(title);
    std::wstring path = dir + L"\\" + stem + L".ssfx";
    std::ofstream ofs(path, std::ios::binary | std::ios::trunc);
    if (!ofs) return false;
    ofs.write(shareCardCode.data(), static_cast<std::streamsize>(shareCardCode.size()));
    if (!ofs.good()) return false;
    if (outSavedPath) *outSavedPath = path;
    return true;
}

bool deleteUserWorkshopPreset(const std::wstring& filePath) {
    if (filePath.empty()) return false;
    std::error_code ec;
    return std::filesystem::remove(filePath, ec);
}

bool saveWorkshopDraftCode(const std::string& code) {
    std::ofstream ofs(getWorkshopDraftPath(), std::ios::binary | std::ios::trunc);
    if (!ofs) return false;
    ofs.write(code.data(), static_cast<std::streamsize>(code.size()));
    return ofs.good();
}

bool loadWorkshopDraftCode(std::string& outCode) {
    const std::wstring path = getWorkshopDraftPath();
    std::error_code ec;
    if (!std::filesystem::exists(path, ec)) return false;
    std::ifstream ifs(path, std::ios::binary);
    if (!ifs) return false;
    std::stringstream ss;
    ss << ifs.rdbuf();
    outCode = ss.str();
    return !outCode.empty();
}

}  // namespace spatial
