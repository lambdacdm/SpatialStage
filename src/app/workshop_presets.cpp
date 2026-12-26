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
        // 1. Default Hero: Vocal-Locked 3D Orbit (non-dizzy flagship!)
        {
            "builtin_vocal_orbit",
            "人声锁定 · 3D 星轨",
            "SpatialStage 官方",
            "空间轨迹",
            "主唱稳居正前不晕头，左右伴奏沿头顶 ∞ 字立体星轨丝滑环绕。",
            R"SSFX(-- @ssfx: 1.0
-- @title: 人声锁定 · 3D 星轨
-- @author: SpatialStage 官方
-- @category: 空间轨迹
-- @desc: 主唱稳居正前不晕头，左右伴奏沿头顶 ∞ 字立体星轨丝滑环绕。

param("speed", "星轨速度 (圈/秒)", 0.12, 0.02, 0.50)
param("elev",  "头顶仰角 (度)",    34.0, 0.0,  65.0)
param("width", "环绕跨度 (度)",    110,  45,   150)
param("vocal", "人声聚焦增益",     1.02, 0.60, 1.40)

local phase = 0

function update(t, dt, meter, out)
    phase = (phase + dt * p.speed * 360.0) % 360.0
    local rad = math.rad(phase)
    local az  = math.sin(rad) * p.width
    local el  = p.elev * math.sin(rad * 2.0)

    out.add("C",     0,       0,            p.vocal)
    out.add("SideL", az + 32, math.max(-15, el + p.elev * 0.45), 1.00)
    out.add("SideR", az - 32, math.max(-15, -el + p.elev * 0.45), 1.00)
    out.add("DiffL",  120,    22,           0.58)
    out.add("DiffR", -120,    22,           0.58)
end
)SSFX",
            true,
            L""
        },

        // 2. Classic 8D Dual Speaker Orbit
        {
            "builtin_8d_cruise",
            "颅内双箱巡航",
            "SpatialStage 官方",
            "空间轨迹",
            "两只虚拟监听音箱绕着头部 360 度丝滑匀速旋转，经典 8D 满血进阶版。",
            R"SSFX(-- @ssfx: 1.0
-- @title: 颅内双箱巡航
-- @author: SpatialStage 官方
-- @category: 空间轨迹
-- @desc: 两只虚拟监听音箱绕着头部 360 度丝滑匀速旋转，经典 8D 满血进阶版。

param("speed",  "旋转速度 (圈/秒)", 0.15, -0.60, 0.60)
param("spread", "音箱夹角 (度)",    120,   60,   180)
param("elev",   "轨道仰角 (度)",    8.0,  -30.0, 55.0)
param("room",   "空间混响融合",     0.85,  0.0,  1.0)

local phase = 0

function update(t, dt, meter, out)
    phase = (phase - dt * p.speed * 360.0) % 360.0
    local half = p.spread * 0.5
    out.add("L", phase + half, p.elev, 1.0, { room = p.room })
    out.add("R", phase - half, p.elev, 1.0, { room = p.room })
end
)SSFX",
            true,
            L""
        },

        // 3. Beat-Reactive Breathing Soundstage
        {
            "builtin_beat_breath",
            "鼓点呼吸声场",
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
param("punch",    "脑后重拍冲击",   0.75, 0.0,  1.30)
param("lift",     "高潮仰角抬升",   22,   0,    55)

local env = 0

function update(t, dt, meter, out)
    local tgt = meter.bass
    local rate = (tgt > env) and 18.0 or 5.5
    env = env + (tgt - env) * math.min(1.0, dt * rate)

    local w  = math.clamp(p.base_deg + env * p.expand, 25, 145)
    local el = env * p.lift
    local rearG = 0.35 + meter.onset * p.punch

    out.add("C",     0,    0,       1.00)
    out.add("SideL",  w,   el,      1.02)
    out.add("SideR", -w,   el,      1.02)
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
param("room",  "桌面房间距离",  0.85,  0.0, 1.0)

function update(t, dt, meter, out)
    out.bassBypass(false)
    local hpf = math.lerp(120, 420,  p.retro)
    local lpf = math.lerp(9500, 2900, p.retro)
    local dly = p.room * 4.5
    out.add("Mono", p.angle, -14, 1.08, {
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

        // 5. Cinema Row 8 Off-Left Seat
        {
            "builtin_cinema_row8",
            "影院八排偏左座",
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
)SSFX",
            true,
            L""
        },

        // 6. Three-Band Vertical Sky Stage (3OA Elevation Showcase!)
        {
            "builtin_sky_layers",
            "三频垂直天空舞台",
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
param("drift",   "天幕星尘微飘速度",  0.07, 0.0, 0.35)
param("width",   "中频舞台宽度 (度)", 85,   40, 130)

local phase = 0

function update(t, dt, meter, out)
    out.bassBypass(false)
    phase = (phase + dt * p.drift * 360.0) % 360.0

    out.add("Mono",   0,          p.low_el,  1.12, { lpf = 150, room = 0.55 })
    out.add("C",      0,          0,         1.00, { hpf = 150, lpf = 3600 })
    out.add("SideL",  p.width,    4,         1.00, { hpf = 150, lpf = 3600 })
    out.add("SideR", -p.width,    4,         1.00, { hpf = 150, lpf = 3600 })
    out.add("L",      phase + 55, p.high_el, 1.12, { hpf = 3600, room = 0.90 })
    out.add("R",      phase - 55, p.high_el, 1.12, { hpf = 3600, room = 0.90 })
end
)SSFX",
            true,
            L""
        },

        // 7. Vocal Spotlight / KTV Karaoke Isolator
        {
            "builtin_vocal_ktv",
            "人声聚光 / 伴奏模式",
            "SpatialStage 官方",
            "实用听音",
            "向右推让播客网课人声贴前清亮；向左推一键压低原唱秒变立体声 KTV 伴奏。",
            R"SSFX(-- @ssfx: 1.0
-- @title: 人声聚光 / 伴奏模式
-- @author: SpatialStage 官方
-- @category: 实用听音
-- @desc: 向右推让播客网课人声贴前清亮；向左推一键压低原唱秒变立体声 KTV 伴奏。

param("vocal",   "人声音量 (左消/右强)", 1.25, 0.05, 1.65)
param("bgm",     "伴奏音量",             0.75, 0.15, 1.40)
param("bgm_sp",  "伴奏外扩退远",         0.80, 0.0,  1.0)
param("dry_voc", "人声贴耳干爽度",       0.80, 0.0,  1.0)

function update(t, dt, meter, out)
    local vocRoom = 1.0 - p.dry_voc
    local bgmW    = math.lerp(45, 115, p.bgm_sp)
    local bgmDly  = p.bgm_sp * 10.0

    out.add("C",      0,     0,  p.vocal, { room = vocRoom })
    out.add("SideL",  bgmW,  8,  p.bgm,   { room = 0.75 + 0.25 * p.bgm_sp, delayMs = bgmDly })
    out.add("SideR", -bgmW,  8,  p.bgm,   { room = 0.75 + 0.25 * p.bgm_sp, delayMs = bgmDly })
    out.add("DiffL",  135,  18,  p.bgm * 0.72, { room = 1.0, delayMs = bgmDly + 6.0 })
    out.add("DiffR", -135,  18,  p.bgm * 0.72, { room = 1.0, delayMs = bgmDly + 6.0 })
end
)SSFX",
            true,
            L""
        },

        // 8. Canyon / Stadium Multi-Tap 3D Echo
        {
            "builtin_canyon_echo",
            "群山回谷 · 体育场",
            "SpatialStage 官方",
            "物理临场",
            "前方主舞台之外，四周远山与看台依次传来层层柔化递减的四重 3D 空间回声。",
            R"SSFX(-- @ssfx: 1.0
-- @title: 群山回谷 · 体育场
-- @author: SpatialStage 官方
-- @category: 物理临场
-- @desc: 前方主舞台之外，四周远山与看台依次传来层层柔化递减的四重 3D 空间回声。

param("echo_ms", "回声间隔 (毫秒)", 175,  55,  240)
param("decay",   "回声衰减浓度",    0.52, 0.10, 0.78)
param("tone",    "远山柔化滤波",    2800, 1200, 6500)
param("stage",   "主舞台宽度 (度)", 68,   30,   115)

function update(t, dt, meter, out)
    out.room("reverberant")
    local g1 = p.decay
    local g2 = g1 * p.decay
    local g3 = g2 * p.decay
    local g4 = g3 * p.decay

    out.add("C",     0,        5,  0.96, { room = 0.55 })
    out.add("SideL",  p.stage, 5,  0.94, { room = 0.65 })
    out.add("SideR", -p.stage, 5,  0.94, { room = 0.65 })

    out.add("Mono",   68, 16, g1, { delayMs = p.echo_ms * 1.0, hpf = 180, lpf = p.tone,        room = 1.0 })
    out.add("Mono",  -78, 22, g2, { delayMs = p.echo_ms * 2.0, hpf = 220, lpf = p.tone * 0.72, room = 1.0 })
    out.add("Mono",  138, 30, g3, { delayMs = p.echo_ms * 3.0, hpf = 260, lpf = p.tone * 0.52, room = 1.0 })
    out.add("Mono", -148, 36, g4, { delayMs = p.echo_ms * 4.0, hpf = 300, lpf = p.tone * 0.40, room = 1.0 })
end
)SSFX",
            true,
            L""
        }
    };
    return kPresets;
}

const std::array<WorkshopInspirationChip, 4>& getWorkshopInspirationChips() {
    static const std::array<WorkshopInspirationChip, 4> kChips = {{
        { "双音箱绕头 8D",   "让听歌时声音像是有两个音箱围着我的脑袋顺时针不断转圈，可以调速度和仰角" },
        { "主驾车载音响",   "模拟坐在左舵汽车驾驶座听 6 扬声器车载音响，左前门略近、车厢低音饱满" },
        { "隔壁房间放歌",   "模拟隔壁房间在放歌，隔着一堵墙从左前方传过来，声音发闷带一点走廊回声" },
        { "ASMR 耳畔轻唱",  "模拟歌手极干零混响贴在我左耳边轻轻唱歌，伴奏温柔退远到周围" }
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
   - meter（只读包络 0..1）：rms, rmsL, rmsR, bass(低频鼓点), mid(中频), high(高频), onset(瞬态重击)
   - out.add(source, azDeg, elDeg, gain [, opts])  -- 每帧最多 12 个虚拟声源
     * source: "L", "R", "Mono", "C"(剥离出的中置人声), "SideL", "SideR"(去人声左右伴奏),
               "Diff", "DiffL", "DiffR"(去人声环境漫射), "Bass"(<100Hz低频)
     * azDeg(水平角，左正右负！): 0=正前, +45=左前, +90=正左, -45=右前, -90=正右, ±180=正后；顺时针旋转=角度递减
     * elDeg(垂直仰角): -90=脚下 .. 0=平视 .. +90=头顶
     * gain: 0.0..2.0
     * opts(可选表): { room=0..1(0极干贴耳..1房间混响), lpf=40..20000(低通Hz), hpf=20..12000(高通Hz), delayMs=0..1000(延迟毫秒) }
   - out.bassBypass(bool): 默认 true(保留<80Hz直通防旋转晕头)；做收音机/电话/隔墙/单耳/低音定位移动时必设为 false
   - out.room(mode): 可选切换声学空间 "ambient"(默认听音室) | "direct"(消声室贴耳) | "reverberant"(混响大厅/影院)

【铁律与能力边界】
- 防调速跳变：周期旋转/摆动必须在顶层定义 `local phase = 0`，在 update 中用 `phase = (phase - dt * p.speed * 360) % 360` 积分（顺时针为减，严禁用 `t * p.speed`！）；随机飘移请用多频率 sin/cos 叠加，严禁每帧赋 math.random() 造成爆音。
- 诚实边界：引擎基于实时数学拆流与 3D 球面双耳渲染，不支持具体乐器(吉他/钢琴)AI分轨、变速变调(Slowed/Nightcore)、变声电音、头部追踪传感器、歌词语义识别或独立合成白噪音/纯音。若超出边界，必须在 @desc 和末尾诚实说明限制，并提供最接近的空间近似脚本。

【参考范例】
```lua
-- @title: 双音箱顺时针环绕
-- @desc: 人声可选锁定正前，伴奏围着头部顺时针平滑旋转，调速无跳变。
param("speed", "旋转速度 (圈/秒)", 0.15, 0.0, 1.0)
param("lock_c", "主唱固定正前", 1, 0, 1)
local phase = 0
function update(t, dt, meter, out)
    phase = (phase - dt * p.speed * 360) % 360
    if p.lock_c > 0.5 then
        out.add("C", 0, 0, 1.0)
        out.add("SideL", phase + 60, 10, 1.0)
        out.add("SideR", phase - 60, 10, 1.0)
    else
        out.add("L", phase + 90, 0, 1.0)
        out.add("R", phase - 90, 0, 1.0)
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
                                    const std::array<float, kMaxWorkshopParams>& liveParamVals) {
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
            trimmed.rfind("-- @desc:", 0) == 0;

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
    oss << "\n" << body;
    return oss.str();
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
