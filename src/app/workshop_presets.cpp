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
        // =====================================================================
        // 核心重点推荐 (0..5): T01, T20, T23, T49, T11, T62
        // =====================================================================

        // 1. T01 — Flagship Dual-Speaker 8D Orbit (60° sweet spot)
        {
            "builtin_8d_cruise",
            "颅内双箱巡航",
            "双箱绕头",
            "SpatialStage 官方",
            "空间轨迹",
            "两只虚拟监听音箱以 60° 夹角绕头顺时针丝滑旋转，定位鲜明不晕耳。",
            "让听歌时声音像两只虚拟音箱以 60° 夹角围着我的脑袋顺时针丝滑转圈，可以调旋转速度、双箱夹角和仰角",
            R"SSFX(-- @ssfx: 1.0
-- @title: 颅内双箱巡航
-- @author: SpatialStage 官方
-- @category: 空间轨迹
-- @desc: 两只虚拟监听音箱以 60° 夹角绕头顺时针丝滑旋转，定位鲜明不晕耳。

param("speed",  "旋转速度 (圈/秒)", 0.32, -0.90, 0.90)
param("spread", "双箱夹角 (度)",    60,    30,   180)
param("elev",   "轨道仰角 (度)",    6.0,  -30.0, 55.0)
param("room",   "空间混响",         0.65,  0.0,  1.0)

local phase = 0

function update(t, dt, meter, out)
    phase = (phase - dt * p.speed * 360.0) % 360.0
    local half = p.spread * 0.5
    local norm = math.lerp(0.76, 0.92, math.clamp((p.spread - 30.0) / 90.0, 0.0, 1.0))
    out.add("L", phase + half, p.elev, norm, { room = p.room })
    out.add("R", phase - half, p.elev, norm, { room = p.room })
end
)SSFX",
            true,
            L""
        },

        // 2. T20 — Deep Mountain Canyon Echo
        {
            "builtin_canyon_echo",
            "群山空谷回音",
            "山谷回音",
            "SpatialStage 官方",
            "空间声场",
            "立于深谷眺望远山，四重远距崖壁回声随空气层层变暖变远。",
            "模拟站在空旷深谷眺望远山，主声在正前方，四周远山崖壁依次传来四重由近及远、层层变暖变柔和的回声",
            R"SSFX(-- @ssfx: 1.0
-- @title: 群山空谷回音
-- @author: SpatialStage 官方
-- @category: 空间声场
-- @desc: 立于深谷眺望远山，四重远距崖壁回声随空气层层变暖变远。

param("echo_ms", "首峰距离 (ms)",     320,  120,  420)
param("decay",   "回荡浓度",          0.62, 0.15, 0.85)
param("tone",    "空气高频吸收 (Hz)", 2400, 900,  5500)
param("stage",   "前方宽度 (度)",     56,   25,   110)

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
)SSFX",
            true,
            L""
        },

        // 3. T23 — Near-Far Physical Doppler Surge
        {
            "builtin_doppler_flyby",
            "多普勒往返穿越",
            "多普勒",
            "SpatialStage 官方",
            "空间轨迹",
            "声音由远及近高速冲来再退远，连续声程变化带来鲜明的物理多普勒变调。",
            "让声音像呼啸冲来的声浪一样由远及近再退远周期往返，利用连续声程延迟触发鲜明的物理多普勒变调效应，同时联动响度、高频空气吸收与声场宽窄变化",
            R"SSFX(-- @ssfx: 1.0
-- @title: 多普勒往返穿越
-- @author: SpatialStage 官方
-- @category: 空间轨迹
-- @desc: 声音由远及近高速冲来再退远，连续声程变化带来鲜明的物理多普勒变调。

param("speed",   "多普勒往返速度",     0.28, 0.0,  0.75)
param("manual",  "手动距离 (0近/1远)", 0.0,  0.0,  1.0)
param("dir_pos", "来向方位 (左/右)",   0,   -120, 120)

local phase = 0

function update(t, dt, meter, out)
    out.room("reverberant")
    phase = (phase + dt * p.speed * 2.0 * math.pi) % (2.0 * math.pi)
    local autoD = 0.5 - 0.5 * math.cos(phase)
    local d = (p.speed > 0.005) and autoD or p.manual

    local az    = -p.dir_pos
    local gain  = math.lerp(1.36, 0.64, d)
    local lpf   = 19000.0 * ((2600.0 / 19000.0) ^ (d ^ 1.25))
    local room  = math.lerp(0.06, 0.98, d)
    local dly   = d * 38.0
    local halfW = math.lerp(52, 8, d)
    local distM = math.lerp(0.8, 10.0, d)

    out.add("L", az + halfW, d * 10, gain, { id = 1, lpf = lpf, room = room, delayMs = dly, dist = distM })
    out.add("R", az - halfW, d * 10, gain, { id = 2, lpf = lpf, room = room, delayMs = dly, dist = distM })
end
)SSFX",
            true,
            L""
        },

        // 4. T49 — Beat-Synced 8-Direction Compass
        {
            "builtin_beat_compass",
            "节拍八方位罗盘",
            "节拍罗盘",
            "SpatialStage 官方",
            "空间轨迹",
            "随音乐鼓点每拍顺时针步进 45°，八拍走完四周八方位，也可手动定格。",
            "识别音乐鼓点，每踩一拍让声音顺时针干脆跳进 45°（1/8 圆），八拍精准走完四周八个方位，也可以手动定格测试各个方向",
            R"SSFX(-- @ssfx: 1.0
-- @title: 节拍八方位罗盘
-- @author: SpatialStage 官方
-- @category: 空间轨迹
-- @desc: 随音乐鼓点每拍顺时针步进 45°，八拍走完四周八方位，也可手动定格。

param("div",      "节拍倍率",         1.0,  0.5,  2.0)
param("manual",   "定格方位 (0踩拍)", 0.0,  0.0,  8.0)
param("room_mix", "空间混响",         0.45, 0.0,  1.0)
param("snap",     "切换干脆度",       0.80, 0.20, 1.0)

local stepIdx = 0
local beatCount = 0
local prevHalf = 0
local curAz = 0.0

function update(t, dt, meter, out)
    out.room("hall")
    out.bassBypass(true)

    local dtc = math.min(dt, 0.025)
    local targetAz
    if p.manual >= 0.5 then
        local idx = math.clamp(math.floor(p.manual + 0.5) - 1, 0, 7)
        targetAz = -idx * 45.0
    else
        if p.div > 1.5 then
            local halfIdx = (meter.beatPhase >= 0.5) and 1 or 0
            if meter.beatConf > 0.15 and halfIdx ~= prevHalf then
                stepIdx = (stepIdx + 1) % 8
            end
            prevHalf = halfIdx
        elseif meter.beat > 0.5 then
            beatCount = beatCount + 1
            if p.div < 0.75 then
                if (beatCount % 2) == 0 then stepIdx = (stepIdx + 1) % 8 end
            else
                stepIdx = (stepIdx + 1) % 8
            end
        end
        targetAz = -stepIdx * 45.0
    end

    local diff = ((targetAz - curAz + 180.0) % 360.0) - 180.0
    local tau  = math.lerp(0.110, 0.024, p.snap)
    local alpha = 1.0 - math.exp(-dtc / tau)
    curAz = ((curAz + diff * alpha + 180.0) % 360.0) - 180.0

    out.add("L", curAz + 14.0, 4.0, 0.87, { id = 1, room = p.room_mix })
    out.add("R", curAz - 14.0, 4.0, 0.87, { id = 2, room = p.room_mix })
end
)SSFX",
            true,
            L""
        },

        // 5. T11 — Ultra-Close Ear-Proximity ASMR Whisper
        {
            "builtin_asmr_whisper",
            "ASMR 耳畔轻唱",
            "ASMR",
            "SpatialStage 官方",
            "贴耳低音",
            "歌手贴近耳畔轻声吟唱，深邃单耳头影与远处空间氛围拉开亲密反差。",
            "模拟歌手极近贴在我左耳或右耳边轻轻唱歌，强烈单耳头影与远处柔和空间氛围拉开亲密反差",
            R"SSFX(-- @ssfx: 1.0
-- @title: ASMR 耳畔轻唱
-- @author: SpatialStage 官方
-- @category: 贴耳低音
-- @desc: 歌手贴近耳畔轻声吟唱，深邃单耳头影与远处空间氛围拉开亲密反差。

param("ear_pos", "贴耳方位 (左/右)", -90,  -95,  95)
param("near",    "贴耳近距",          0.98, 0.0, 1.0)
param("singer",  "人声音量",          1.00, 0.5, 1.4)
param("bgm",     "远端氛围",          0.34, 0.0, 1.0)

function update(t, dt, meter, out)
    out.room("reverberant")
    out.bassBypass(false)
    local az = -p.ear_pos
    out.add("Mono", az,         0,  1.06 * p.singer, { id = 1, near = p.near, room = 0.0, hpf = 38 })
    out.add("Mono", az,         2,  0.24 * p.singer, { id = 2, near = p.near, room = 0.0, hpf = 3600 })
    if p.bgm > 0.01 then
        out.add("Side", -az * 0.72, 14, 0.56 * p.bgm, { id = 3, room = 0.94, lpf = 4600, delayMs = 24.0 })
        out.add("Side", -az,        22, 0.30 * p.bgm, { id = 4, room = 1.00, lpf = 2600, delayMs = 42.0 })
    end
end
)SSFX",
            true,
            L""
        },

        // 6. T62 — Cathedral Dome <-> Silent Chamber
        {
            "builtin_dome_anechoic",
            "教堂穹顶与无声密室",
            "教堂穹顶",
            "SpatialStage 官方",
            "空间声场",
            "单滑块在宏伟空灵的教堂穹顶与极干零回声的无声密室之间无缝穿梭。",
            "做一个神秘的声学空间对比效果，用一个滑块在宏伟头顶聚声的教堂穹顶与极干零回声的无声密室之间无缝切换",
            R"SSFX(-- @ssfx: 1.0
-- @title: 教堂穹顶与无声密室
-- @author: SpatialStage 官方
-- @category: 空间声场
-- @desc: 单滑块在宏伟空灵的教堂穹顶与极干零回声的无声密室之间无缝穿梭。

param("anechoic", "教堂 ↔ 无声密室", 0.00, 0.00, 1.00)
param("dome",     "穹顶聚声感",      0.92, 0.15, 1.30)
param("bright",   "石壁明亮光泽",    0.78, 0.20, 1.20)
param("stage",    "舞台宽度 (度)",   44.0, 16.0, 80.0)

function update(t, dt, meter, out)
    out.room("concert", 10.0)
    out.bassBypass(true)

    local w     = math.clamp(p.anechoic, 0.0, 1.0)
    local stone = 1.0 - w
    local dm    = p.dome * stone

    local rAmp = 0.33 * dm
    local norm = math.lerp(1.12 / math.sqrt(1.0 + 2.2 * rAmp * rAmp), 1.02, w)
    local hw   = p.stage * 0.5 * math.lerp(1.0, 0.68, w)

    local dirRoom = math.clamp(0.68 * stone, 0.0, 1.0)
    local dirLpf  = math.lerp(19200.0, 6800.0, w ^ 1.2)
    local dirNear = (w ^ 1.6) * 0.26
    local distM   = math.lerp(5.2, 0.9, w)

    out.add("L",  hw, 0.0, norm, { id = 1, room = dirRoom, near = dirNear, lpf = dirLpf, dist = distM })
    out.add("R", -hw, 0.0, norm, { id = 2, room = dirRoom, near = dirNear, lpf = dirLpf, dist = distM })

    if dm > 0.02 then
        local hiLpf = math.lerp(4200.0, 9600.0, math.clamp(p.bright, 0.0, 1.2) / 1.2)
        local g1 = norm * rAmp * 1.05
        local g2 = norm * rAmp * 0.85
        local g3 = norm * rAmp * 0.68

        out.add("L",     68.0, 56.0, g1,        { id = 3, delayMs =  43.0, hpf = 240, lpf = hiLpf,        room = 1.0, dist = 8.5 })
        out.add("R",    -68.0, 56.0, g1,        { id = 4, delayMs =  49.0, hpf = 240, lpf = hiLpf,        room = 1.0, dist = 8.5 })
        out.add("Mono",   0.0, 82.0, g1 * 0.95, { id = 5, delayMs =  67.0, hpf = 280, lpf = hiLpf * 0.92, room = 1.0, dist = 9.5 })
        out.add("Side", 132.0, 62.0, g2,        { id = 6, delayMs =  89.0, hpf = 260, lpf = hiLpf * 0.82, room = 1.0, dist = 10.0 })
        out.add("Side",-132.0, 62.0, g2,        { id = 7, delayMs =  97.0, hpf = 260, lpf = hiLpf * 0.82, room = 1.0, dist = 10.0 })
        out.add("Mono", 180.0, 48.0, g3,        { id = 8, delayMs = 138.0, hpf = 280, lpf = hiLpf * 0.68, room = 1.0, dist = 10.0 })
    end
end
)SSFX",
            true,
            L""
        },

        // =====================================================================
        // 更多精选 (6..13): T03, T55, T44, T40, T09, T06, T42, T33
        // =====================================================================

        // 6. T03 — Frontal Pendulum Swing
        {
            "builtin_pendulum",
            "面前钟摆摇晃",
            "钟摆摇晃",
            "SpatialStage 官方",
            "空间轨迹",
            "声像如大摆钟在左前与右前弧面明快摆荡，两端微微上扬。",
            "让声音像一只大摆钟一样在我面前的左前与右前弧面明快摇晃，摆到两侧端点时微微上扬",
            R"SSFX(-- @ssfx: 1.0
-- @title: 面前钟摆摇晃
-- @author: SpatialStage 官方
-- @category: 空间轨迹
-- @desc: 声像如大摆钟在左前与右前弧面明快摆荡，两端微微上扬。

param("speed",  "摆动频率 (次/秒)", 0.30, 0.05, 0.90)
param("swing",  "左右摆幅 (度)",    82,   20,   125)
param("arc",    "摆锤仰角 (度)",    22,   0,    45)
param("spread", "立体声宽度 (度)",  28,   0,    60)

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
)SSFX",
            true,
            L""
        },

        // 7. T55 — 3D Spherical Spiral Ribbon
        {
            "builtin_3d_spiral",
            "3D 球面螺旋",
            "球面螺旋",
            "SpatialStage 官方",
            "空间轨迹",
            "水平环绕同时在脚底与头顶间大幅起伏，配合对侧高频光带拉满立体感。",
            "让声音在水平绕头旋转的同时，在脚底和头顶之间大幅上下起伏画螺旋轨迹，对侧配一条反向高频光带拉满立体感",
            R"SSFX(-- @ssfx: 1.0
-- @title: 3D 球面螺旋
-- @author: SpatialStage 官方
-- @category: 空间轨迹
-- @desc: 水平环绕同时在脚底与头顶间大幅起伏，配合对侧高频光带拉满立体感。

param("az_spd", "水平旋转速度", 0.30, -0.80, 0.80)
param("el_spd", "上下起伏速度", 0.22,  0.04, 0.65)
param("ribbon", "对侧高频光带", 0.55,  0.00, 1.00)
param("room",   "空间混响",     0.60,  0.00, 1.00)

local azPh = 0
local elPh = 0

function update(t, dt, meter, out)
    out.room("ambient")
    out.bassBypass(true)

    azPh = (azPh - dt * p.az_spd * 360.0) % 360.0
    elPh = (elPh + dt * p.el_spd * 2.0 * math.pi) % (2.0 * math.pi)

    local s    = math.sin(elPh)
    local el   = 11.0 + 69.0 * s
    local inv  = 11.0 - 69.0 * s
    local norm = 0.84 / math.sqrt(1.0 + 0.28 * p.ribbon * p.ribbon)

    out.add("L", azPh + 30.0, el, norm, { id = 1, room = p.room })
    out.add("R", azPh - 30.0, el, norm, { id = 2, room = p.room })

    if p.ribbon > 0.02 then
        local rg = 0.44 * p.ribbon * norm
        out.add("R", azPh + 150.0, inv, rg, { id = 3, hpf = 1800, lpf = 14000, room = 0.88, delayMs = 46.0 })
        out.add("L", azPh - 150.0, inv, rg, { id = 4, hpf = 1800, lpf = 14000, room = 0.88, delayMs = 58.0 })
    end
end
)SSFX",
            true,
            L""
        },

        // 8. T44 — Panoramic Rotating Cinema (Native 7.1 + Clean 2.0)
        {
            "builtin_71_cinema_rot",
            "全景旋转影院",
            "全景旋转",
            "SpatialStage 官方",
            "空间轨迹",
            "整套环绕音箱阵围绕头部平稳公转，多声道直取独立声道，立体声清澈通透。",
            "让整套影院环绕音箱阵围绕头部平稳公转，多声道直取各路独立声道，并可一键开关是否把正前对白锁定在正前方",
            R"SSFX(-- @ssfx: 1.0
-- @title: 全景旋转影院
-- @author: SpatialStage 官方
-- @category: 空间轨迹
-- @desc: 整套环绕音箱阵围绕头部平稳公转，多声道直取独立声道，立体声清澈通透。

param("speed",   "旋转速度 (圈/秒)", 0.33, -0.90, 0.90)
param("lock_fc", "锁定正前对白",     0,     0,    1)
param("elev",    "环绕仰角 (度)",    8,    -20,   45)
param("room",    "影院混响",         0.38,  0.0,  1.0)

local phase = 0

function update(t, dt, meter, out)
    phase = (phase - dt * p.speed * 360.0) % 360.0
    local fcAz = (p.lock_fc > 0.5) and 0.0 or phase
    local fcRm = (p.lock_fc > 0.5) and (p.room * 0.28) or p.room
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
        if p.lock_fc > 0.5 then
            out.add("Mono", 0.0,         0,          0.56, { id = 1, room = p.room * 0.24 })
            out.add("L",    phase + 56,  p.elev,     0.54, { id = 2, room = p.room * 0.85 })
            out.add("R",    phase - 56,  p.elev,     0.54, { id = 3, room = p.room * 0.85 })
            out.add("Side", phase + 140, p.elev + 6, 0.34, { id = 4, hpf = 240, room = math.min(1.0, p.room + 0.22) })
        else
            out.add("L",    phase + 40,  p.elev,     0.94, { id = 1, room = p.room })
            out.add("R",    phase - 40,  p.elev,     0.94, { id = 2, room = p.room })
            out.add("Side", phase + 135, p.elev + 6, 0.34, { id = 3, hpf = 240, room = math.min(1.0, p.room + 0.25) })
        end
    end
end
)SSFX",
            true,
            L""
        },

        // 10. T40 — Spiral Stairwell Echo
        {
            "builtin_spiral_stairwell",
            "螺旋楼梯井回声",
            "螺旋楼梯",
            "SpatialStage 官方",
            "空间声场",
            "前方保留干脆原声，七级延迟回声沿旋转台阶一圈圈盘旋升向天顶。",
            "前方保留干脆原声，七级延迟回声沿着旋转楼梯井一圈圈盘旋升上头顶天顶，可以切换向上或向下盘旋",
            R"SSFX(-- @ssfx: 1.0
-- @title: 螺旋楼梯井回声
-- @author: SpatialStage 官方
-- @category: 空间声场
-- @desc: 前方保留干脆原声，七级延迟回声沿旋转台阶一圈圈盘旋升向天顶。

param("echo",   "回声浓度",      0.56, 0.15, 0.95)
param("stepMs", "每层延时 (ms)", 44,   20,   80)
param("upward", "向上盘旋",      1,    0,    1)
param("bright", "墙面明暗",      0.65, 0.2,  1.0)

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
)SSFX",
            true,
            L""
        },

        // 11. T09 — Next-Door Room / Through-the-Wall Music
        {
            "builtin_next_door",
            "隔壁房间放歌",
            "隔壁放歌",
            "SpatialStage 官方",
            "生活场景",
            "模拟声音穿透墙体并从门缝渗入，高频发闷、方位偏置一侧带走廊余韵。",
            "模拟隔壁房间在放歌，隔着一堵墙从一侧传来高频发闷的音乐，同时从门缝走廊渗入一点混响回声",
            R"SSFX(-- @ssfx: 1.0
-- @title: 隔壁房间放歌
-- @author: SpatialStage 官方
-- @category: 生活场景
-- @desc: 模拟声音穿透墙体并从门缝渗入，高频发闷、方位偏置一侧带走廊余韵。

param("wall_pos", "墙面方位 (左/右)", -58,  -135, 135)
param("muffle",   "墙体厚重感",        0.75, 0.2,  1.0)
param("hallway",  "门缝回声",          0.45, 0.0,  1.0)

function update(t, dt, meter, out)
    out.bassBypass(false)
    out.room("reverberant")
    local wallAz = -p.wall_pos
    local wallLpf = math.lerp(1800, 460, p.muffle)
    out.add("Mono", wallAz,       -4, 0.92, { lpf = wallLpf, room = 0.92 })
    out.add("Bass", wallAz * 0.7, -15, 0.78, { lpf = 140, room = 0.80 })
    local doorAz = wallAz + (wallAz >= 0 and -32 or 32)
    out.add("Mono", doorAz,       0,  0.32 * p.hallway, { hpf = 240, lpf = wallLpf * 2.2, room = 1.0, delayMs = 24.0 })
end
)SSFX",
            true,
            L""
        },

        // 12. T06 — Desk Vintage Radio (Pure Single Point)
        {
            "builtin_desk_radio",
            "桌角老式收音机",
            "桌角收音机",
            "SpatialStage 官方",
            "生活场景",
            "还原右前桌角一台温暖泛黄的木壳小收音机，可在雷达图上随意拖动摆放。",
            "把声音变成放在右前方 45° 书桌角落的一台老式木壳小收音机，单点声源带温暖复古滤波，可以拖动换摆放位置",
            R"SSFX(-- @ssfx: 1.0
-- @title: 桌角老式收音机
-- @author: SpatialStage 官方
-- @category: 生活场景
-- @desc: 还原右前桌角一台温暖泛黄的木壳小收音机，可在雷达图上随意拖动摆放。

param("desk_pos", "摆放方位 (左/右)", 45,  -120, 120)
param("retro",    "复古质感",         0.72, 0.0, 1.0)
param("room",     "桌面距离",         0.82, 0.0, 1.0)

function update(t, dt, meter, out)
    out.bassBypass(false)
    local az   = -p.desk_pos
    local hpf  = math.lerp(130, 420,  p.retro)
    local lpf  = math.lerp(9500, 2900, p.retro)
    local comp = math.lerp(1.02, 1.38, p.retro)
    out.add("Mono", az, -14, comp, { hpf = hpf, lpf = lpf, room = p.room })
end
)SSFX",
            true,
            L""
        },

        // 13. T42 — Campus Playground Horn Speakers
        {
            "builtin_campus_horn",
            "校园操场高音喇叭",
            "操场喇叭",
            "SpatialStage 官方",
            "生活场景",
            "两根错位高杆号角喇叭搭配教学楼远距回声，瞬间回到夏日操场广播现场。",
            "模拟中学操场两根错位高杆高音号角喇叭在空中放歌，远处教学楼墙面传来清晰回声",
            R"SSFX(-- @ssfx: 1.0
-- @title: 校园操场高音喇叭
-- @author: SpatialStage 官方
-- @category: 生活场景
-- @desc: 两根错位高杆号角喇叭搭配教学楼远距回声，瞬间回到夏日操场广播现场。

param("el",     "喇叭高度 (度)", 42,   15,  72)
param("offset", "双杆延时 (ms)", 38,   0,   95)
param("bldg",   "教学楼回声",    0.58, 0.0, 1.0)
param("horn",   "号角质感",      0.75, 0.2, 1.0)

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
)SSFX",
            true,
            L""
        },

        // 14. T33 — Downstairs Party Floor Sub-Bass
        {
            "builtin_downstairs_bass",
            "楼下开趴震地板",
            "楼下震地",
            "SpatialStage 官方",
            "贴耳低音",
            "楼下派对重低音从脚底楼板轰隆震起，右侧窗缝飘进室外清亮歌声。",
            "深夜躺在楼上卧室，楼下派对的超重低音从脚底楼板轰隆震起，右侧窗缝飘进室外清亮的歌声",
            R"SSFX(-- @ssfx: 1.0
-- @title: 楼下开趴震地板
-- @author: SpatialStage 官方
-- @category: 贴耳低音
-- @desc: 楼下派对重低音从脚底楼板轰隆震起，右侧窗缝飘进室外清亮歌声。

param("window", "右侧开窗",   0.46, 0.0, 1.0)
param("floor",  "楼板隔音",   0.68, 0.2, 1.0)
param("thump",  "脚底重低音", 1.55, 0.5, 2.0)

function update(t, dt, meter, out)
    out.bassBypass(true)
    out.room("ambient")
    local flLpf = math.lerp(1050, 340, p.floor)
    out.add("Bass",  0,   -80, math.clamp(p.thump * (1.12 + meter.bass * 0.25), 0.0, 2.0), { id = 1, room = 0.16, near = 0.22 })
    out.add("Mono",  0,   -68, math.clamp(p.thump * 0.98, 0.0, 1.8), { id = 2, hpf = 80, lpf = 175, room = 0.22 })
    out.add("L",     48,  -46, 0.52, { id = 3, hpf = 165, lpf = flLpf, room = 0.48 })
    out.add("R",    -48,  -46, 0.52, { id = 4, hpf = 165, lpf = flLpf, room = 0.48 })
    local winG   = 0.28 + p.window * 0.66
    local winLpf = math.lerp(3400, 12000, p.window)
    out.add("Mono", -72,   14, winG,            { id = 5, hpf = 340, lpf = winLpf, room = 0.48, delayMs = 16.0 })
    out.add("L",    104,    8, p.window * 0.24, { id = 6, hpf = 400, lpf = 3200,   room = 0.82, delayMs = 30.0 })
end
)SSFX",
            true,
            L""
        }
    };
    return kPresets;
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
   - meter（只读包络 0..1）：rms, rmsL, rmsR, bass(低频鼓点), mid(中频), high(高频), onset(瞬态重击), beat(锁相精准节拍单帧脉冲 0/1), beatPhase(当前拍相位 0..1), bpm(实时估计BPM), beatConf(节拍锁定置信度 0..1), channels(2/6/8)
   - out.add(source, azDeg, elDeg, gain [, opts])  -- 每帧最多 12 个虚拟声源
     * source: "L", "R", "Mono", "C"(剥离出的中置人声), "SideL", "SideR"(去人声左右伴奏),
               "Diff", "DiffL", "DiffR"(去人声环境漫射), "Bass"(<100Hz低频)
               （原生 5.1/7.1 多声道输入时还可选直接读取独立声道: "FL","FR","FC","LFE","SL","SR","RL","RR"，2.0 下自动回落）
     * azDeg(水平角，左正右负！): 0=正前, +45=左前, +90=正左, -45=右前, -90=正右, ±180=正后；顺时针旋转=角度递减（若做左右方位滑块，建议滑块设为左负右正，传入 out.add 时取负号 `-p.pos`，符合拖左往左、拖右往右的直觉）
     * elDeg(垂直仰角): -90=脚下 .. 0=平视 .. +90=头顶
     * gain: 0.0..2.0
     * opts(可选表): { room=0..1(0极干..1房间混响), near=0..1(3~5cm贴耳ASMR近场直连), lpf=40..20000(低通Hz), hpf=20..12000(高通Hz), delayMs=0..1000(延迟毫秒), dist=0.8..10(雷达纵深) }
   - out.bassBypass(bool): 默认 true(保留<80Hz直通防旋转晕头)；做收音机/电话/隔墙/单耳/低音定位移动时必设为 false
   - out.room(mode [, distM]): 可选切换声学空间 "ambient"(默认听音室) | "direct"(消声室贴耳) | "reverberant"(混响大厅) | "cinema"(IMAX影院, 0.8~6.5m) | "concert"(35米物理音乐厅, 0.8~10m)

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
