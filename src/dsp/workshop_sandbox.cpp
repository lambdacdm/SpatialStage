#include "dsp/workshop_sandbox.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>

// IMPORTANT: lua54_sandbox is compiled as C++20 (LANGUAGE CXX), so we include
// Lua headers directly with C++ linkage (NEVER wrap in extern "C" / lua.hpp).
#include "lauxlib.h"
#include "lua.h"
#include "lualib.h"

namespace spatial {

namespace {

static constexpr size_t kMaxScriptBytes = 32 * 1024;
static constexpr int kRtInstructionQuota = 1500;
static constexpr int kInitInstructionQuota = 8000;

// Registry integer keys (O(1) lua_rawgeti, zero string hashing/allocation on RT path!)
enum RegKey : lua_Integer {
    kRegUpdateFn     = 1001,
    kRegMeterUd      = 1002,
    kRegOutProxy     = 1003,
    kRegParamBacking = 1004,
    kRegParamProxy   = 1005,
    kRegKeyRoom      = 1010,
    kRegKeyReverb    = 1011,
    kRegKeyWet       = 1012,
    kRegKeyLpf       = 1013,
    kRegKeyLowpass   = 1014,
    kRegKeyLp        = 1015,
    kRegKeyCutoff    = 1016,
    kRegKeyHpf       = 1017,
    kRegKeyHighpass  = 1018,
    kRegKeyHp        = 1019,
    kRegKeyDelayMs   = 1020,
    kRegKeyDelay     = 1021,
    kRegKeyDelayUs   = 1022,
    kRegKeyDistance  = 1023,
    kRegKeyDist      = 1024,
    kRegKeyId        = 1025,
    kRegKeyNear      = 1026,
    kRegKeyNearField = 1027,
    kRegKeyProximity = 1028,
    kRegKeyClose     = 1029,
    kRegParamKeyBase = 1100 // 1100..1107 pre-interned TString keys for up to 8 params
};

struct WorkshopLuaPanicException {};

static int luaPanicThrow(lua_State* /*L*/) {
    throw WorkshopLuaPanicException{};
}

static WorkshopVmSlot* getSlot(lua_State* L) noexcept {
    void* ud = nullptr;
    lua_getallocf(L, &ud);
    // ud points to &slot.pool; store slot pointer directly in Lua extra space!
    auto** extra = reinterpret_cast<WorkshopVmSlot**>(lua_getextraspace(L));
    return *extra;
}

static void quotaHook(lua_State* L, lua_Debug* /*ar*/) {
    WorkshopVmSlot* slot = getSlot(L);
    if (slot) slot->aborted = true;
    // Sticky 1-step hook guarantees immediate unwind even across nested calls
    lua_sethook(L, &quotaHook, LUA_MASKCALL | LUA_MASKRET | LUA_MASKCOUNT, 1);
    luaL_error(L, "脚本执行超时（检测到死循环或计算量过大）");
}

static void trimInPlace(std::string& s) {
    size_t a = 0;
    while (a < s.size() && (s[a] == ' ' || s[a] == '\t' || s[a] == '\r' || s[a] == '\n')) ++a;
    size_t b = s.size();
    while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\r' || s[b - 1] == '\n')) --b;
    if (a > 0 || b < s.size()) s = s.substr(a, b - a);
}

static bool normalizeLowerAlphaNumStack(std::string_view sv, char (&out)[24], size_t& outLen) noexcept {
    if (sv.size() > 64) return false;
    size_t n = 0;
    for (unsigned char c : sv) {
        if (c == '_' || c == '-' || c == ' ') continue;
        if (n >= 16) return false;
        out[n++] = static_cast<char>((c >= 'A' && c <= 'Z') ? (c - 'A' + 'a') : c);
    }
    out[n] = '\0';
    outLen = n;
    return true;
}

static bool isValidLuaIdentifier(std::string_view id) noexcept {
    if (id.empty() || id.size() >= 31) return false;
    const unsigned char c0 = static_cast<unsigned char>(id[0]);
    if (!std::isalpha(c0) && c0 != '_') return false;
    for (size_t i = 1; i < id.size(); ++i) {
        const unsigned char c = static_cast<unsigned char>(id[i]);
        if (!std::isalnum(c) && c != '_') return false;
    }
    return true;
}

static bool isReservedIdentifier(std::string_view id) noexcept {
    static constexpr const char* kReserved[] = {
        "and", "break", "do", "else", "elseif", "end", "false", "for", "function",
        "goto", "if", "in", "local", "nil", "not", "or", "repeat", "return",
        "then", "true", "until", "while",
        "math", "out", "meter", "p", "params", "param", "update",
        "ipairs", "pairs", "next", "tonumber", "type", "select", "_G", "_ENV"
    };
    for (const char* r : kReserved) {
        if (id == r) return true;
    }
    return false;
}

static int parseLuaErrorLine(const std::string& msg) noexcept {
    // Lua formats errors as: [string "=workshop"]:12: ...  or  workshop:12: ...
    size_t pos = msg.find("]:");
    if (pos != std::string::npos) {
        pos += 2;
    } else {
        pos = msg.find(':');
        if (pos != std::string::npos) ++pos;
    }
    if (pos == std::string::npos) return 0;
    int line = 0;
    while (pos < msg.size() && std::isdigit(static_cast<unsigned char>(msg[pos]))) {
        line = line * 10 + (msg[pos] - '0');
        ++pos;
    }
    return line;
}

// =============================================================================
// Safe Minimal Base & Extended Math C Functions (Zero OS / Zero I/O)
// =============================================================================

static int lSafeNext(lua_State* L) {
    luaL_checktype(L, 1, LUA_TTABLE);
    lua_settop(L, 2);
    if (lua_next(L, 1)) return 2;
    lua_pushnil(L);
    return 1;
}

static int lSafePairs(lua_State* L) {
    luaL_checktype(L, 1, LUA_TTABLE);
    lua_pushcfunction(L, lSafeNext);
    lua_pushvalue(L, 1);
    lua_pushnil(L);
    return 3;
}

static int lSafeIpairsAux(lua_State* L) {
    luaL_checktype(L, 1, LUA_TTABLE);
    const lua_Integer i = static_cast<lua_Integer>(
        static_cast<lua_Unsigned>(luaL_checkinteger(L, 2)) + 1u);
    lua_pushinteger(L, i);
    return (lua_rawgeti(L, 1, i) == LUA_TNIL) ? 1 : 2;
}

static int lSafeIpairs(lua_State* L) {
    luaL_checktype(L, 1, LUA_TTABLE);
    lua_pushcfunction(L, lSafeIpairsAux);
    lua_pushvalue(L, 1);
    lua_pushinteger(L, 0);
    return 3;
}

static int lSafeType(lua_State* L) {
    luaL_checkany(L, 1);
    lua_pushstring(L, luaL_typename(L, 1));
    return 1;
}

static int lSafeTonumber(lua_State* L) {
    if (lua_isnoneornil(L, 2)) {
        if (lua_type(L, 1) == LUA_TNUMBER) {
            lua_settop(L, 1);
            return 1;
        }
        size_t l = 0;
        const char* s = lua_tolstring(L, 1, &l);
        if (s != nullptr && lua_stringtonumber(L, s) == l + 1) return 1;
        luaL_checkany(L, 1);
    }
    lua_pushnil(L);
    return 1;
}

static int lSafeSelect(lua_State* L) {
    const int n = lua_gettop(L);
    if (lua_type(L, 1) == LUA_TSTRING && *lua_tostring(L, 1) == '#') {
        lua_pushinteger(L, n - 1);
        return 1;
    }
    lua_Integer i = luaL_checkinteger(L, 1);
    if (i < 0) i = n + i;
    else if (i > n) i = n;
    luaL_argcheck(L, 1 <= i, 1, "index out of range");
    return n - static_cast<int>(i);
}

static int lMathClamp(lua_State* L) {
    double x  = luaL_checknumber(L, 1);
    double lo = luaL_checknumber(L, 2);
    double hi = luaL_checknumber(L, 3);
    if (lo > hi) std::swap(lo, hi);
    if (!std::isfinite(x)) x = lo;
    lua_pushnumber(L, std::clamp(x, lo, hi));
    return 1;
}

static int lMathLerp(lua_State* L) {
    const double a = luaL_checknumber(L, 1);
    const double b = luaL_checknumber(L, 2);
    const double t = luaL_checknumber(L, 3);
    lua_pushnumber(L, a + (b - a) * t);
    return 1;
}

static int lMathSmoothstep(lua_State* L) {
    const double e0 = luaL_checknumber(L, 1);
    const double e1 = luaL_checknumber(L, 2);
    const double x  = luaL_checknumber(L, 3);
    double t = (std::abs(e1 - e0) > 1e-12) ? std::clamp((x - e0) / (e1 - e0), 0.0, 1.0) : (x >= e1 ? 1.0 : 0.0);
    lua_pushnumber(L, t * t * (3.0 - 2.0 * t));
    return 1;
}

static int lMathSign(lua_State* L) {
    const double x = luaL_checknumber(L, 1);
    lua_pushnumber(L, (x > 0.0) ? 1.0 : ((x < 0.0) ? -1.0 : 0.0));
    return 1;
}

static int lMathRound(lua_State* L) {
    const double x = luaL_checknumber(L, 1);
    lua_pushnumber(L, std::round(x));
    return 1;
}

// Deterministic math.randomseed override (never touches OS time() or ASLR pointers)
static int lMathRandomSeedDet(lua_State* L) {
    const int nargs = lua_gettop(L);
    const lua_Integer s1 = (nargs >= 1 && !lua_isnil(L, 1)) ? luaL_checkinteger(L, 1) : 0x53504154LL;
    const lua_Integer s2 = (nargs >= 2 && !lua_isnil(L, 2)) ? luaL_checkinteger(L, 2) : 0x53544147LL;
    lua_pushvalue(L, lua_upvalueindex(1)); // original math.randomseed
    lua_pushinteger(L, s1);
    lua_pushinteger(L, s2);
    lua_call(L, 2, 2);
    return 2;
}

static int lRejectReadonly(lua_State* L) {
    return luaL_error(L, "该内置对象为只读，禁止修改");
}

static int lRejectParamWrite(lua_State* L) {
    return luaL_error(L, "参数表 p 为只读；如需保存跨帧状态，请在顶层定义 local 变量");
}

static int lRejectRuntimeGlobal(lua_State* L) {
    const char* name = lua_tostring(L, 2);
    if (name) {
        return luaL_error(L, "禁止在 update() 中创建新全局变量 \"%s\"，请改用 local 变量", name);
    }
    return luaL_error(L, "禁止在 update() 中创建新全局变量，请改用 local 变量");
}

static int lParamProxyIndex(lua_State* L) {
    // Upvalue 1 = param backing table
    lua_pushvalue(L, 2);
    lua_rawget(L, lua_upvalueindex(1));
    if (!lua_isnil(L, -1)) return 1;
    const char* key = lua_tostring(L, 2);
    if (key) {
        return luaL_error(L, "读取了未声明的参数 \"p.%s\"（请先在顶层用 param(\"%s\", ...) 声明）", key, key);
    }
    return luaL_error(L, "读取了未声明的参数");
}

// =============================================================================
// Immutable Meter Userdata (__index O(1) switch, 0 allocs)
// =============================================================================

static int lMeterIndex(lua_State* L) {
    const auto* m = static_cast<const WorkshopMeterSnapshot*>(lua_touserdata(L, 1));
    size_t len = 0;
    const char* key = lua_tolstring(L, 2, &len);
    if (!m || !key || len == 0) {
        lua_pushnumber(L, 0.0);
        return 1;
    }
    switch (key[0]) {
        case 'r':
            if (len == 3 && std::memcmp(key, "rms", 3) == 0)  { lua_pushnumber(L, m->rms);  return 1; }
            if (len == 4 && std::memcmp(key, "rmsL", 4) == 0) { lua_pushnumber(L, m->rmsL); return 1; }
            if (len == 4 && std::memcmp(key, "rmsR", 4) == 0) { lua_pushnumber(L, m->rmsR); return 1; }
            break;
        case 'b':
            if (len == 4 && std::memcmp(key, "bass", 4) == 0)      { lua_pushnumber(L, m->bass);      return 1; }
            if (len == 4 && std::memcmp(key, "beat", 4) == 0)      { lua_pushnumber(L, m->beat);      return 1; }
            if (len == 3 && std::memcmp(key, "bpm", 3) == 0)       { lua_pushnumber(L, m->bpm);       return 1; }
            if (len == 9 && std::memcmp(key, "beatPhase", 9) == 0) { lua_pushnumber(L, m->beatPhase); return 1; }
            if (len == 8 && std::memcmp(key, "beatConf", 8) == 0)  { lua_pushnumber(L, m->beatConf);  return 1; }
            break;
        case 'm':
            if (len == 3 && std::memcmp(key, "mid", 3) == 0)  { lua_pushnumber(L, m->mid);  return 1; }
            break;
        case 'h':
            if (len == 4 && std::memcmp(key, "high", 4) == 0) { lua_pushnumber(L, m->high); return 1; }
            break;
        case 'o':
            if (len == 5 && std::memcmp(key, "onset", 5) == 0) { lua_pushnumber(L, m->onset); return 1; }
            break;
        case 'c':
            if (len == 8 && std::memcmp(key, "channels", 8) == 0) { lua_pushinteger(L, m->channels); return 1; }
            break;
        case 'd':
            if (len == 2 && std::memcmp(key, "dt", 2) == 0)   { lua_pushnumber(L, m->dt);   return 1; }
            break;
        case 't':
            if (len == 1)                                     { lua_pushnumber(L, m->t);    return 1; }
            break;
        default:
            break;
    }
    return luaL_error(L, "meter 不包含字段 \"%s\"（可用: rms, rmsL, rmsR, bass, mid, high, onset, beat, beatPhase, bpm, beatConf, channels）", key);
}

// =============================================================================
// Workshop DSL Bindings: param(...), out.add(...), out.room(...), out.bassBypass(...)
// =============================================================================

static int lWorkshopParam(lua_State* L) {
    WorkshopVmSlot* slot = getSlot(L);
    if (!slot || !slot->inTopLevelInit) {
        return luaL_error(L, "param() 只能在脚本顶层声明，不能在 update() 中调用");
    }
    if (slot->paramCount >= static_cast<uint32_t>(kMaxWorkshopParams)) {
        return luaL_error(L, "最多声明 %d 个 param 参数", kMaxWorkshopParams);
    }

    size_t idLen = 0;
    const char* idStr = luaL_checklstring(L, 1, &idLen);
    std::string_view idView(idStr, idLen);
    if (!isValidLuaIdentifier(idView)) {
        return luaL_error(L, "param 参数 ID \"%s\" 必须为英文字母/下划线开头的合法标识符", idStr);
    }
    if (isReservedIdentifier(idView)) {
        return luaL_error(L, "param 参数 ID \"%s\" 与保留字或内置对象冲突，请换一个名称", idStr);
    }
    for (uint32_t i = 0; i < slot->paramCount; ++i) {
        if (std::strcmp(slot->paramSpecs[i].id, idStr) == 0) {
            return luaL_error(L, "param 参数 ID \"%s\" 重复声明", idStr);
        }
    }

    size_t lblLen = 0;
    const char* lblStr = luaL_optlstring(L, 2, idStr, &lblLen);
    double defV = luaL_checknumber(L, 3);
    double minV = luaL_checknumber(L, 4);
    double maxV = luaL_checknumber(L, 5);
    if (!std::isfinite(defV) || !std::isfinite(minV) || !std::isfinite(maxV)) {
        return luaL_error(L, "param(\"%s\") 的默认值/范围必须为有限数值", idStr);
    }
    if (minV > maxV) std::swap(minV, maxV);
    if (std::abs(maxV - minV) < 1e-6) maxV = minV + 1.0;
    defV = std::clamp(defV, minV, maxV);

    const uint32_t idx = slot->paramCount++;
    WorkshopParamSpec& spec = slot->paramSpecs[idx];
    std::memset(&spec, 0, sizeof(spec));
    std::strncpy(spec.id, idStr, sizeof(spec.id) - 1);
    std::strncpy(spec.label, lblStr, sizeof(spec.label) - 1);
    spec.defaultVal = static_cast<float>(defV);
    spec.minVal     = static_cast<float>(minV);
    spec.maxVal     = static_cast<float>(maxV);
    spec.isToggle   = (std::abs(minV - 0.0) < 1e-5 && std::abs(maxV - 1.0) < 1e-5 &&
                       (std::abs(defV - 0.0) < 1e-5 || std::abs(defV - 1.0) < 1e-5));

    // Pre-intern TString key in Registry for 0-alloc RT updates
    lua_pushlstring(L, idStr, idLen);
    lua_rawseti(L, LUA_REGISTRYINDEX, kRegParamKeyBase + static_cast<lua_Integer>(idx));

    // Initialize in p backing table AND in _G (dual-track support: `p.speed` & `speed`)
    lua_rawgeti(L, LUA_REGISTRYINDEX, kRegParamBacking);
    lua_rawgeti(L, LUA_REGISTRYINDEX, kRegParamKeyBase + static_cast<lua_Integer>(idx));
    lua_pushnumber(L, defV);
    lua_rawset(L, -3);
    lua_pop(L, 1);

    lua_pushglobaltable(L);
    lua_rawgeti(L, LUA_REGISTRYINDEX, kRegParamKeyBase + static_cast<lua_Integer>(idx));
    lua_pushnumber(L, defV);
    lua_rawset(L, -3);
    lua_pop(L, 1);

    // Return 0 values (nil) intentionally so `local x = param(...)` cannot freeze silently
    return 0;
}

static bool readOptNumber(lua_State* L, int tblIdx, lua_Integer regKey, double& outVal) noexcept {
    lua_rawgeti(L, LUA_REGISTRYINDEX, regKey);
    const int t = lua_rawget(L, tblIdx);
    if (t == LUA_TNUMBER) {
        const double v = lua_tonumber(L, -1);
        lua_pop(L, 1);
        if (std::isfinite(v)) {
            outVal = v;
            return true;
        }
        return false;
    }
    lua_pop(L, 1);
    return false;
}

static int lOutAdd(lua_State* L) {
    WorkshopVmSlot* slot = getSlot(L);
    if (!slot || !slot->activeTargetFrame) {
        return luaL_error(L, "out.add() 只能在 update() 回调函数中调用");
    }

    WorkshopSceneFrame& frame = *slot->activeTargetFrame;
    if (frame.objectCount >= static_cast<uint32_t>(kMaxWorkshopObjects)) {
        frame.objectsTruncated = true;
        return 0;
    }

    size_t srcLen = 0;
    const char* srcStr = luaL_checklstring(L, 1, &srcLen);
    WorkshopSource src = WorkshopSource::L;
    if (!parseWorkshopSourceName(std::string_view(srcStr, srcLen), src)) {
        return luaL_error(L, "未知声源 \"%s\"（可用: L, R, Mono, C, SideL, SideR, Diff, DiffL, DiffR, Bass, FL, FR, FC, LFE, SL, SR, RL, RR）", srcStr);
    }
    const bool hasNative = (slot->meterUd && slot->meterUd->channels >= 6);
    if (hasNative) {
        if (workshopSourceNeedsStft(src, true)) slot->usesStftSurround = true;
    } else {
        if (workshopSourceNeedsStft(src, false)) slot->usesStftStereo = true;
    }

    double azDeg = luaL_checknumber(L, 2);
    double elDeg = luaL_checknumber(L, 3);
    double gain  = luaL_optnumber(L, 4, 1.0);

    if (!std::isfinite(azDeg)) azDeg = 0.0;
    if (!std::isfinite(elDeg)) elDeg = 0.0;
    if (!std::isfinite(gain))  gain  = 0.0;

    // Reduce angles in double precision (prevents 24h float32 ULP stepping!)
    // Intentionally DO NOT clamp elDeg to [-90, 90] so overhead loops (T05) work seamlessly!
    azDeg = std::remainder(azDeg, 360.0);
    elDeg = std::remainder(elDeg, 360.0);
    gain  = std::clamp(gain, 0.0, 2.0);

    WorkshopObjectCmd cmd{};
    cmd.source  = src;
    cmd.azDeg   = static_cast<float>(azDeg);
    cmd.elDeg   = static_cast<float>(elDeg);
    cmd.gain    = static_cast<float>(gain);
    cmd.room    = 1.0f;
    cmd.lpfHz   = 20000.0f;
    cmd.hpfHz   = 20.0f;
    cmd.delayMs = 0.0f;
    cmd.id      = 0;

    if (lua_istable(L, 5)) {
        double v = 0.0;
        bool hasRoom = false, hasLpf = false, hasDelay = false, hasDist = false;

        if (readOptNumber(L, 5, kRegKeyRoom, v) ||
            readOptNumber(L, 5, kRegKeyReverb, v) ||
            readOptNumber(L, 5, kRegKeyWet, v)) {
            cmd.room = static_cast<float>(std::clamp(v, 0.0, 1.0));
            hasRoom = true;
        } else {
            // Tolerate LLM accidentally passing room string in opts.room
            lua_rawgeti(L, LUA_REGISTRYINDEX, kRegKeyRoom);
            if (lua_rawget(L, 5) == LUA_TSTRING) {
                size_t rl = 0;
                const char* rs = lua_tolstring(L, -1, &rl);
                RoomProfile rp = RoomProfile::Ambient;
                if (rs && parseWorkshopRoomName(std::string_view(rs, rl), rp)) {
                    cmd.room = (rp == RoomProfile::Direct) ? 0.0f : 1.0f;
                    frame.roomProfile = rp;
                    frame.hasExplicitRoom = true;
                    hasRoom = true;
                }
            }
            lua_pop(L, 1);
        }

        if (readOptNumber(L, 5, kRegKeyLpf, v) ||
            readOptNumber(L, 5, kRegKeyLowpass, v) ||
            readOptNumber(L, 5, kRegKeyLp, v) ||
            readOptNumber(L, 5, kRegKeyCutoff, v)) {
            cmd.lpfHz = static_cast<float>(std::clamp(v, 40.0, 20000.0));
            hasLpf = true;
        }

        if (readOptNumber(L, 5, kRegKeyHpf, v) ||
            readOptNumber(L, 5, kRegKeyHighpass, v) ||
            readOptNumber(L, 5, kRegKeyHp, v)) {
            cmd.hpfHz = static_cast<float>(std::clamp(v, 20.0, 12000.0));
        }

        if (readOptNumber(L, 5, kRegKeyDelayMs, v) ||
            readOptNumber(L, 5, kRegKeyDelay, v) ||
            readOptNumber(L, 5, kRegKeyDelayUs, v)) {
            cmd.delayMs = static_cast<float>(std::clamp(v, 0.0, static_cast<double>(kMaxWorkshopDelayMs)));
            hasDelay = true;
        }

        // Hidden distance compatibility alias: gently fills un-specified lpf/room/delay without double-attenuating gain
        // Also maps explicit distance onto 3D radar visual depth radius [0.32..1.00]
        if (readOptNumber(L, 5, kRegKeyDistance, v) || readOptNumber(L, 5, kRegKeyDist, v)) {
            hasDist = true;
            const double d = std::clamp(v, 0.1, 30.0);
            const double farU = std::clamp((d - 1.0) / 14.0, 0.0, 1.0);
            if (!hasLpf && d > 1.0) {
                cmd.lpfHz = static_cast<float>(18000.0 - farU * 14500.0);
            }
            if (!hasRoom) {
                cmd.room = (d < 0.8) ? static_cast<float>(std::clamp(d * 0.5, 0.0, 1.0))
                                     : static_cast<float>(std::clamp(0.5 + farU * 0.5, 0.0, 1.0));
            }
            if (!hasDelay && d > 1.0) {
                cmd.delayMs = static_cast<float>(std::min(static_cast<double>(kMaxWorkshopDelayMs), (d - 1.0) * 2.91));
            }
            const double rNorm = 0.34 + 0.66 * std::clamp((d - 0.8) / 9.2, 0.0, 1.0);
            cmd.visRadius = static_cast<float>(rNorm);
        }

        if (readOptNumber(L, 5, kRegKeyNear, v) ||
            readOptNumber(L, 5, kRegKeyNearField, v) ||
            readOptNumber(L, 5, kRegKeyProximity, v) ||
            readOptNumber(L, 5, kRegKeyClose, v)) {
            cmd.nearAmt = static_cast<float>(std::clamp(v, 0.0, 1.0));
            if (!hasDist && cmd.nearAmt > 0.001f) {
                cmd.visRadius = 0.96f - 0.72f * cmd.nearAmt;
            }
        }

        if (readOptNumber(L, 5, kRegKeyId, v)) {
            cmd.id = static_cast<int32_t>(std::clamp(v, -1000000.0, 1000000.0));
        }
    }

    frame.objects[frame.objectCount++] = cmd;
    return 0;
}

static int lOutRoom(lua_State* L) {
    WorkshopVmSlot* slot = getSlot(L);
    if (!slot) return 0;

    RoomProfile rp = RoomProfile::Ambient;
    VirtualRoom vr = VirtualRoom::ListeningRoom;
    float distM = 1.5f;
    if (lua_type(L, 1) == LUA_TSTRING) {
        size_t len = 0;
        const char* s = lua_tolstring(L, 1, &len);
        if (!parseWorkshopRoomSpec(std::string_view(s, len), rp, vr, distM)) {
            return luaL_error(L, "未知房间模式 \"%s\"（可用: \"ambient\", \"direct\", \"reverberant\", \"cinema\", \"concert\"）", s);
        }
    } else if (lua_type(L, 1) == LUA_TNUMBER) {
        const double v = lua_tonumber(L, 1);
        rp = (v < 0.25) ? RoomProfile::Direct : ((v > 0.75) ? RoomProfile::Reverberant : RoomProfile::Ambient);
    } else {
        return luaL_error(L, "out.room() 需要传入 \"ambient\" | \"direct\" | \"reverberant\" | \"cinema\" | \"concert\"");
    }

    // Optional 2nd argument: explicit listening distance in meters (e.g. out.room("concert", 10.0))
    if (lua_type(L, 2) == LUA_TNUMBER) {
        const double d = lua_tonumber(L, 2);
        if (std::isfinite(d)) {
            distM = clampListeningDistanceM(vr, static_cast<float>(d));
        }
    }
    // Optional 3rd argument: explicit profile override ("ambient" | "reverberant")
    if (lua_type(L, 3) == LUA_TSTRING) {
        size_t plen = 0;
        const char* ps = lua_tolstring(L, 3, &plen);
        RoomProfile pr = rp;
        if (ps && parseWorkshopRoomName(std::string_view(ps, plen), pr) && pr != RoomProfile::Direct) {
            rp = pr;
        }
    }

    if (slot->activeTargetFrame) {
        slot->activeTargetFrame->roomProfile = rp;
        slot->activeTargetFrame->virtualRoom = vr;
        slot->activeTargetFrame->roomDistanceM = distM;
        slot->activeTargetFrame->hasExplicitRoom = true;
    } else if (slot->inTopLevelInit) {
        slot->defaultRoom = rp;
        slot->defaultVirtualRoom = vr;
        slot->defaultRoomDistanceM = distM;
        slot->hasDefaultRoom = true;
    }
    return 0;
}

static int lOutBassBypass(lua_State* L) {
    WorkshopVmSlot* slot = getSlot(L);
    if (!slot) return 0;
    const bool en = lua_toboolean(L, 1) != 0;
    if (slot->activeTargetFrame) {
        slot->activeTargetFrame->bassBypass = en;
        slot->activeTargetFrame->hasExplicitBassBypass = true;
    } else if (slot->inTopLevelInit) {
        slot->defaultBassBypass = en;
        slot->hasDefaultBassBypass = true;
    }
    return 0;
}

static void internOptKeys(lua_State* L) {
    auto intern = [&](lua_Integer key, const char* str) {
        lua_pushstring(L, str);
        lua_rawseti(L, LUA_REGISTRYINDEX, key);
    };
    intern(kRegKeyRoom,     "room");
    intern(kRegKeyReverb,   "reverb");
    intern(kRegKeyWet,      "wet");
    intern(kRegKeyLpf,      "lpf");
    intern(kRegKeyLowpass,  "lowpass");
    intern(kRegKeyLp,       "lp");
    intern(kRegKeyCutoff,   "cutoff");
    intern(kRegKeyHpf,      "hpf");
    intern(kRegKeyHighpass, "highpass");
    intern(kRegKeyHp,       "hp");
    intern(kRegKeyDelayMs,  "delayMs");
    intern(kRegKeyDelay,    "delay");
    intern(kRegKeyDelayUs,  "delay_ms");
    intern(kRegKeyDistance,  "distance");
    intern(kRegKeyDist,      "dist");
    intern(kRegKeyId,        "id");
    intern(kRegKeyNear,      "near");
    intern(kRegKeyNearField, "nearfield");
    intern(kRegKeyProximity, "proximity");
    intern(kRegKeyClose,     "close");
}

static bool buildFreshSandboxState(WorkshopVmSlot& slot,
                                   const std::string& cleanCode,
                                   WorkshopCompileResult& outRes) {
    destroyWorkshopSlotVm(slot);

    lua_State* L = lua_newstate(&FixedPoolAllocator::luaAllocThunk, &slot.pool);
    if (!L) {
        outRes.ok = false;
        outRes.errorMsg = "脚本沙盒内存初始化失败";
        return false;
    }
    lua_atpanic(L, &luaPanicThrow);
    *reinterpret_cast<WorkshopVmSlot**>(lua_getextraspace(L)) = &slot;
    slot.L = L;
    slot.paramCount = 0;
    slot.usesStftStereo = false;
    slot.usesStftSurround = false;
    slot.defaultRoom = RoomProfile::Ambient;
    slot.defaultVirtualRoom = VirtualRoom::ListeningRoom;
    slot.defaultRoomDistanceM = 1.5f;
    slot.hasDefaultRoom = false;
    slot.defaultBassBypass = true;
    slot.hasDefaultBassBypass = false;
    slot.aborted = false;
    slot.faulted = false;
    slot.inTopLevelInit = true;
    slot.activeTargetFrame = nullptr;

    try {
        internOptKeys(L);

        // 1. Safe whitelisted minimal globals
        lua_pushglobaltable(L); // [G]
        auto setGlobalFn = [&](const char* name, lua_CFunction fn) {
            lua_pushcfunction(L, fn);
            lua_setfield(L, -2, name);
        };
        setGlobalFn("ipairs",   lSafeIpairs);
        setGlobalFn("pairs",    lSafePairs);
        setGlobalFn("next",     lSafeNext);
        setGlobalFn("tonumber", lSafeTonumber);
        setGlobalFn("type",     lSafeType);
        setGlobalFn("select",   lSafeSelect);
        setGlobalFn("param",    lWorkshopParam);

        // 2. Hardened read-only math table + common shader/LuaJIT math helpers
        luaL_requiref(L, LUA_MATHLIBNAME, luaopen_math, 0); // [G, realMath]
        lua_pushcfunction(L, lMathClamp);      lua_setfield(L, -2, "clamp");
        lua_pushcfunction(L, lMathLerp);       lua_setfield(L, -2, "lerp");
        lua_pushcfunction(L, lMathLerp);       lua_setfield(L, -2, "mix");
        lua_pushcfunction(L, lMathSmoothstep); lua_setfield(L, -2, "smoothstep");
        lua_pushcfunction(L, lMathSign);       lua_setfield(L, -2, "sign");
        lua_pushcfunction(L, lMathRound);      lua_setfield(L, -2, "round");
        // Wrap math.randomseed for deterministic seeding without OS time()
        lua_getfield(L, -1, "randomseed");
        lua_pushcclosure(L, lMathRandomSeedDet, 1);
        lua_setfield(L, -2, "randomseed");
        // Seed PRNG once deterministically
        lua_getfield(L, -1, "randomseed");
        lua_call(L, 0, 0);

        // Build read-only proxy for math: mathProxy mt = { __index = realMath, __newindex = lRejectReadonly }
        lua_newtable(L); // [G, realMath, mathProxy]
        lua_newtable(L); // [G, realMath, mathProxy, mt]
        lua_pushvalue(L, -3);
        lua_setfield(L, -2, "__index");
        lua_pushcfunction(L, lRejectReadonly);
        lua_setfield(L, -2, "__newindex");
        lua_setmetatable(L, -2);
        lua_setfield(L, -3, "math");
        lua_pop(L, 1); // pop realMath -> [G]

        // 3. Build read-only proxy for `out` and pin in Registry
        lua_newtable(L); // realOut
        lua_pushcfunction(L, lOutAdd);        lua_setfield(L, -2, "add");
        lua_pushcfunction(L, lOutRoom);       lua_setfield(L, -2, "room");
        lua_pushcfunction(L, lOutBassBypass); lua_setfield(L, -2, "bassBypass");
        lua_newtable(L); // outProxy
        lua_newtable(L); // mt
        lua_pushvalue(L, -3);
        lua_setfield(L, -2, "__index");
        lua_pushcfunction(L, lRejectReadonly);
        lua_setfield(L, -2, "__newindex");
        lua_setmetatable(L, -2);
        lua_pushvalue(L, -1);
        lua_rawseti(L, LUA_REGISTRYINDEX, kRegOutProxy);
        lua_setfield(L, -3, "out"); // also expose top-level `out` for out.room/out.bassBypass defaults!
        lua_pop(L, 1); // pop realOut -> [G]

        // 4. Build parameter backing table + read-only proxy `p` (alias `params`)
        lua_newtable(L); // paramBacking
        lua_pushvalue(L, -1);
        lua_rawseti(L, LUA_REGISTRYINDEX, kRegParamBacking);
        lua_newtable(L); // paramProxy
        lua_newtable(L); // mt
        lua_pushvalue(L, -3); // upvalue 1 = paramBacking
        lua_pushcclosure(L, lParamProxyIndex, 1);
        lua_setfield(L, -2, "__index");
        lua_pushcfunction(L, lRejectParamWrite);
        lua_setfield(L, -2, "__newindex");
        lua_setmetatable(L, -2);
        lua_pushvalue(L, -1);
        lua_rawseti(L, LUA_REGISTRYINDEX, kRegParamProxy);
        lua_pushvalue(L, -1);
        lua_setfield(L, -4, "p");
        lua_setfield(L, -3, "params");
        lua_pop(L, 1); // pop paramBacking -> [G]

        // 5. Build immutable meter full userdata & pin in Registry
        slot.meterUd = static_cast<WorkshopMeterSnapshot*>(lua_newuserdatauv(L, sizeof(WorkshopMeterSnapshot), 0));
        *slot.meterUd = WorkshopMeterSnapshot{};
        lua_newtable(L); // meter mt
        lua_pushcfunction(L, lMeterIndex);
        lua_setfield(L, -2, "__index");
        lua_pushcfunction(L, lRejectReadonly);
        lua_setfield(L, -2, "__newindex");
        lua_setmetatable(L, -2);
        lua_rawseti(L, LUA_REGISTRYINDEX, kRegMeterUd);

        lua_pop(L, 1); // pop G

        // 6. Load chunk in TEXT-ONLY ("t") mode (blocks binary \x1bLua bytecode exploits!)
        const int loadStatus = luaL_loadbufferx(L, cleanCode.data(), cleanCode.size(), "=workshop", "t");
        if (loadStatus != LUA_OK) {
            const char* err = lua_tostring(L, -1);
            outRes.ok = false;
            outRes.errorMsg = err ? err : "Lua 语法错误";
            outRes.errorLine = parseLuaErrorLine(outRes.errorMsg);
            return false;
        }

        // 7. Execute top-level declarations under bounded instruction quota
        slot.aborted = false;
        lua_sethook(L, &quotaHook, LUA_MASKCOUNT, kInitInstructionQuota);
        const int runStatus = lua_pcall(L, 0, 0, 0);
        lua_sethook(L, nullptr, 0, 0);
        if (runStatus != LUA_OK) {
            const char* err = lua_tostring(L, -1);
            outRes.ok = false;
            outRes.errorMsg = err ? err : "脚本初始化错误";
            outRes.errorLine = parseLuaErrorLine(outRes.errorMsg);
            return false;
        }

        // 8. Fetch & validate `update` function, inspect arity (3 vs 4 vs 5 args), pin in Registry
        lua_pushglobaltable(L);
        lua_getfield(L, -1, "update");
        if (!lua_isfunction(L, -1)) {
            outRes.ok = false;
            outRes.errorMsg = "未定义 function update(t, dt, meter, out) 回调函数";
            return false;
        }
        lua_Debug ar{};
        lua_pushvalue(L, -1);
        if (lua_getinfo(L, ">u", &ar) != 0) {
            if (ar.nparams == 3 && !ar.isvararg) {
                slot.callArity = 3; // Legacy 3-arg: update(t, meter, out)
            } else if (ar.nparams >= 5) {
                slot.callArity = 5; // Extended 5-arg: update(t, dt, meter, out, p)
            } else {
                slot.callArity = 4; // Standard 4-arg: update(t, dt, meter, out)
            }
        } else {
            slot.callArity = 4;
        }
        lua_rawseti(L, LUA_REGISTRYINDEX, kRegUpdateFn);

        // 9. Lock top-level phase & prevent update() from creating stray globals
        slot.inTopLevelInit = false;
        lua_newtable(L);
        lua_pushcfunction(L, lRejectRuntimeGlobal);
        lua_setfield(L, -2, "__newindex");
        lua_setmetatable(L, -2);
        lua_pop(L, 1); // pop G

        return true;
    } catch (const WorkshopLuaPanicException&) {
        outRes.ok = false;
        outRes.errorMsg = "脚本沙盒内存耗尽或发生内部异常";
        return false;
    } catch (...) {
        outRes.ok = false;
        outRes.errorMsg = "脚本编译发生未知异常";
        return false;
    }
}

static bool evalSlotInternal(WorkshopVmSlot& slot,
                             double tSec,
                             double dtSec,
                             const WorkshopMeterSnapshot& meter,
                             const std::array<float, kMaxWorkshopParams>& paramVals,
                             WorkshopSceneFrame& outFrame,
                             bool runPostStepGc) noexcept {
    lua_State* L = slot.L;
    if (!L || slot.faulted) return false;

    try {
        // 1. Prepare frame with script's top-level defaults
        outFrame.objectCount = 0;
        outFrame.roomProfile = slot.defaultRoom;
        outFrame.virtualRoom = slot.defaultVirtualRoom;
        outFrame.roomDistanceM = slot.defaultRoomDistanceM;
        outFrame.hasExplicitRoom = slot.hasDefaultRoom;
        outFrame.bassBypass = slot.defaultBassBypass;
        outFrame.hasExplicitBassBypass = slot.hasDefaultBassBypass;
        outFrame.objectsTruncated = false;
        slot.activeTargetFrame = &outFrame;

        // 2. Copy meter snapshot directly into C userdata (0 Lua calls, 0 allocs)
        if (slot.meterUd) {
            *slot.meterUd = meter;
            slot.meterUd->dt = static_cast<float>(dtSec);
            slot.meterUd->t  = static_cast<float>(tSec);
        }

        // 3. Sync <=8 param values into BOTH p_backing and _G in-place (pre-interned TStrings, 0 allocs!)
        if (slot.paramCount > 0) {
            lua_rawgeti(L, LUA_REGISTRYINDEX, kRegParamBacking);
            lua_pushglobaltable(L);
            for (uint32_t i = 0; i < slot.paramCount; ++i) {
                const auto& sp = slot.paramSpecs[i];
                const float clamped = std::clamp(
                    std::isfinite(paramVals[i]) ? paramVals[i] : sp.defaultVal,
                    sp.minVal, sp.maxVal);
                lua_rawgeti(L, LUA_REGISTRYINDEX, kRegParamKeyBase + static_cast<lua_Integer>(i));
                lua_pushnumber(L, static_cast<double>(clamped));
                lua_rawset(L, -4); // p_backing[id] = val

                lua_rawgeti(L, LUA_REGISTRYINDEX, kRegParamKeyBase + static_cast<lua_Integer>(i));
                lua_pushnumber(L, static_cast<double>(clamped));
                lua_rawset(L, -3); // _G[id] = val
            }
            lua_pop(L, 2);
        }

        // 4. Push update(t, ...) via integer registry slots (0 string allocs!)
        lua_rawgeti(L, LUA_REGISTRYINDEX, kRegUpdateFn);
        int nargs = 4;
        if (slot.callArity == 3) {
            lua_pushnumber(L, tSec);
            lua_rawgeti(L, LUA_REGISTRYINDEX, kRegMeterUd);
            lua_rawgeti(L, LUA_REGISTRYINDEX, kRegOutProxy);
            nargs = 3;
        } else if (slot.callArity == 5) {
            lua_pushnumber(L, tSec);
            lua_pushnumber(L, dtSec);
            lua_rawgeti(L, LUA_REGISTRYINDEX, kRegMeterUd);
            lua_rawgeti(L, LUA_REGISTRYINDEX, kRegOutProxy);
            lua_rawgeti(L, LUA_REGISTRYINDEX, kRegParamProxy);
            nargs = 5;
        } else {
            lua_pushnumber(L, tSec);
            lua_pushnumber(L, dtSec);
            lua_rawgeti(L, LUA_REGISTRYINDEX, kRegMeterUd);
            lua_rawgeti(L, LUA_REGISTRYINDEX, kRegOutProxy);
            nargs = 4;
        }

        // 5. Protected call under strict instruction quota
        slot.aborted = false;
        lua_sethook(L, &quotaHook, LUA_MASKCOUNT, kRtInstructionQuota);
        const int st = lua_pcall(L, nargs, 0, 0);
        lua_sethook(L, nullptr, 0, 0);
        slot.activeTargetFrame = nullptr;

        if (st != LUA_OK) {
            const char* err = lua_tostring(L, -1);
            std::strncpy(slot.lastError, err ? err : "脚本运行时错误", sizeof(slot.lastError) - 1);
            slot.lastError[sizeof(slot.lastError) - 1] = '\0';
            lua_pop(L, 1);
            return false;
        }

        // 6. Post-pcall generational young-gen sweep (stack frame popped -> 100% of { opts } tables are dead!)
        if (runPostStepGc) {
            if (slot.pool.liveBytes() > slot.baselineBytes + 4096) {
                lua_gc(L, LUA_GCSTEP, 0);
            }
            if (slot.pool.liveBytes() > 384 * 1024) {
                lua_gc(L, LUA_GCCOLLECT, 0);
                if (slot.pool.liveBytes() > 384 * 1024) {
                    std::strncpy(slot.lastError, "脚本持续累积内存超限，已安全熔断", sizeof(slot.lastError) - 1);
                    slot.lastError[sizeof(slot.lastError) - 1] = '\0';
                    return false;
                }
            }
        }
        return true;
    } catch (const WorkshopLuaPanicException&) {
        slot.activeTargetFrame = nullptr;
        std::strncpy(slot.lastError, "脚本触发内存上限保护", sizeof(slot.lastError) - 1);
        return false;
    } catch (...) {
        slot.activeTargetFrame = nullptr;
        std::strncpy(slot.lastError, "脚本沙盒内部异常", sizeof(slot.lastError) - 1);
        return false;
    }
}

}  // namespace

// =============================================================================
// Public Helpers & Sandbox API
// =============================================================================

bool parseWorkshopSourceName(std::string_view name, WorkshopSource& outSource) noexcept {
    char buf[24];
    size_t len = 0;
    if (!normalizeLowerAlphaNumStack(name, buf, len)) return false;
    const std::string_view k(buf, len);
    // Play-A stereo & STFT sources (canonical backwards-compatible names)
    if (k == "l" || k == "left") { outSource = WorkshopSource::L; return true; }
    if (k == "r" || k == "right") { outSource = WorkshopSource::R; return true; }
    if (k == "mono" || k == "m" || k == "sum" || k == "mix") { outSource = WorkshopSource::Mono; return true; }
    if (k == "side" || k == "sides" || k == "sidemono" || k == "s") { outSource = WorkshopSource::SideMono; return true; }
    if (k == "bass" || k == "sub" || k == "low") { outSource = WorkshopSource::Bass; return true; }
    if (k == "c" || k == "center" || k == "centre" || k == "vocal" || k == "vocals" || k == "voice") {
        outSource = WorkshopSource::C; return true;
    }
    if (k == "sidel" || k == "leftside") { outSource = WorkshopSource::SideL; return true; }
    if (k == "sider" || k == "rightside") { outSource = WorkshopSource::SideR; return true; }
    if (k == "diff" || k == "diffuse" || k == "ambience" || k == "ambient") { outSource = WorkshopSource::Diff; return true; }
    if (k == "diffl" || k == "diffusel") { outSource = WorkshopSource::DiffL; return true; }
    if (k == "diffr" || k == "diffuser") { outSource = WorkshopSource::DiffR; return true; }
    // Play-B discrete native 5.1/7.1 channels (with graceful 2.0 stereo fallback!)
    if (k == "fl" || k == "frontl" || k == "frontleft") { outSource = WorkshopSource::NativeFL; return true; }
    if (k == "fr" || k == "frontr" || k == "frontright") { outSource = WorkshopSource::NativeFR; return true; }
    if (k == "fc" || k == "nativec" || k == "centerch" || k == "frontcenter") { outSource = WorkshopSource::NativeFC; return true; }
    if (k == "lfe" || k == "sub71" || k == "nativelfe") { outSource = WorkshopSource::NativeLFE; return true; }
    if (k == "rl" || k == "bl" || k == "rearl" || k == "rearleft" || k == "backl" || k == "backleft") {
        outSource = WorkshopSource::NativeRL; return true;
    }
    if (k == "rr" || k == "br" || k == "rearr" || k == "rearright" || k == "backr" || k == "backright") {
        outSource = WorkshopSource::NativeRR; return true;
    }
    if (k == "sl" || k == "surrl" || k == "surroundl" || k == "sideleft") {
        outSource = WorkshopSource::NativeSL; return true;
    }
    if (k == "sr" || k == "surrr" || k == "surroundr" || k == "sideright") {
        outSource = WorkshopSource::NativeSR; return true;
    }
    return false;
}

bool parseWorkshopRoomSpec(std::string_view name, RoomProfile& outRoom,
                           VirtualRoom& outVirtualRoom, float& outDefaultDistM) noexcept {
    char buf[24];
    size_t len = 0;
    if (!normalizeLowerAlphaNumStack(name, buf, len)) return false;
    const std::string_view k(buf, len);
    if (k == "direct" || k == "dry" || k == "anechoic" || k == "close") {
        outRoom = RoomProfile::Direct;
        outVirtualRoom = VirtualRoom::ListeningRoom;
        outDefaultDistM = 1.5f;
        return true;
    }
    if (k == "ambient" || k == "studio" || k == "normal" || k == "room" || k == "default") {
        outRoom = RoomProfile::Ambient;
        outVirtualRoom = VirtualRoom::ListeningRoom;
        outDefaultDistM = 1.5f;
        return true;
    }
    if (k == "cinema" || k == "cinemahall" || k == "imax" || k == "theater" || k == "theatre") {
        outRoom = RoomProfile::Reverberant;
        outVirtualRoom = VirtualRoom::CinemaHall;
        outDefaultDistM = virtualRoomMaxDistanceM(VirtualRoom::CinemaHall);
        return true;
    }
    if (k == "concert" || k == "concerthall" || k == "symphony") {
        outRoom = RoomProfile::Reverberant;
        outVirtualRoom = VirtualRoom::ConcertHall;
        outDefaultDistM = virtualRoomMaxDistanceM(VirtualRoom::ConcertHall);
        return true;
    }
    if (k == "reverberant" || k == "reverb" || k == "hall" ||
        k == "church" || k == "cathedral" || k == "large") {
        outRoom = RoomProfile::Reverberant;
        outVirtualRoom = VirtualRoom::ListeningRoom;
        outDefaultDistM = 1.5f;
        return true;
    }
    return false;
}

bool parseWorkshopRoomName(std::string_view name, RoomProfile& outRoom) noexcept {
    VirtualRoom vr = VirtualRoom::ListeningRoom;
    float distM = 1.5f;
    return parseWorkshopRoomSpec(name, outRoom, vr, distM);
}

WorkshopCompileResult extractAndSanitizeWorkshopScript(std::string_view rawInput) {
    WorkshopCompileResult res{};
    if (rawInput.empty()) {
        res.errorMsg = "脚本内容为空";
        return res;
    }
    if (rawInput.size() > kMaxScriptBytes) {
        res.errorMsg = "脚本超过 32 KB 上限";
        return res;
    }
    // Reject binary Lua bytecode chunks immediately at byte 0
    if (rawInput.size() >= 4 && rawInput[0] == '\x1b' && rawInput[1] == 'L' && rawInput[2] == 'u' && rawInput[3] == 'a') {
        res.errorMsg = "安全策略禁止加载二进制 Lua 字节码";
        return res;
    }

    // 1. Clean UTF-8 BOM, zero-width chars, NBSP (\xC2\xA0), and CRLF -> LF
    std::string cleaned;
    cleaned.reserve(rawInput.size());
    for (size_t i = 0; i < rawInput.size(); ) {
        const unsigned char c0 = static_cast<unsigned char>(rawInput[i]);
        // UTF-8 BOM (EF BB BF) or zero-width space/joiners (E2 80 8B..8D)
        if (i + 2 < rawInput.size()) {
            const unsigned char c1 = static_cast<unsigned char>(rawInput[i + 1]);
            const unsigned char c2 = static_cast<unsigned char>(rawInput[i + 2]);
            if ((c0 == 0xEF && c1 == 0xBB && c2 == 0xBF) ||
                (c0 == 0xE2 && c1 == 0x80 && (c2 == 0x8B || c2 == 0x8C || c2 == 0x8D))) {
                i += 3;
                continue;
            }
        }
        // NBSP (C2 A0) -> ASCII space
        if (i + 1 < rawInput.size() && c0 == 0xC2 && static_cast<unsigned char>(rawInput[i + 1]) == 0xA0) {
            cleaned.push_back(' ');
            i += 2;
            continue;
        }
        if (c0 == '\r') {
            ++i;
            continue;
        }
        cleaned.push_back(static_cast<char>(c0));
        ++i;
    }

    auto scanMetadata = [&](const std::string& text) {
        size_t pos = 0;
        while (pos < text.size()) {
            size_t nl = text.find('\n', pos);
            if (nl == std::string::npos) nl = text.size();
            std::string line = text.substr(pos, nl - pos);
            trimInPlace(line);
            auto tryMeta = [&](const char* tag, std::string& dst) {
                const size_t tlen = std::strlen(tag);
                if (line.size() > tlen && line.compare(0, tlen, tag) == 0) {
                    std::string val = line.substr(tlen);
                    trimInPlace(val);
                    if (!val.empty()) dst = val;
                }
            };
            tryMeta("-- @title:",    res.metaTitle);
            tryMeta("-- @author:",   res.metaAuthor);
            tryMeta("-- @category:", res.metaCategory);
            tryMeta("-- @desc:",     res.metaDesc);
            pos = nl + 1;
        }
    };
    scanMetadata(cleaned);

    // 2. Prefer Markdown fenced code block (```lua ... ``` or ``` ... ```)
    std::string extracted = cleaned;
    {
        std::string bestBlock;
        size_t searchPos = 0;
        while (true) {
            const size_t openPos = cleaned.find("```", searchPos);
            if (openPos == std::string::npos) break;
            const size_t lineEnd = cleaned.find('\n', openPos + 3);
            if (lineEnd == std::string::npos) break;
            const size_t closePos = cleaned.find("```", lineEnd + 1);
            if (closePos == std::string::npos) break;

            std::string block = cleaned.substr(lineEnd + 1, closePos - (lineEnd + 1));
            if (bestBlock.empty() ||
                (block.find("function") != std::string::npos && bestBlock.find("function") == std::string::npos) ||
                (block.find("out.add") != std::string::npos && bestBlock.find("out.add") == std::string::npos)) {
                bestBlock = block;
            }
            searchPos = closePos + 3;
        }
        if (!bestBlock.empty()) {
            extracted = bestBlock;
            scanMetadata(extracted); // Prefer metadata inside the code block
        } else {
            // 3. Unfenced social chat text cleanup: if chatter surrounds Lua code, trim leading/trailing chatter
            std::vector<std::string> lines;
            size_t pos = 0;
            while (pos <= cleaned.size()) {
                size_t nl = cleaned.find('\n', pos);
                if (nl == std::string::npos) nl = cleaned.size();
                lines.push_back(cleaned.substr(pos, nl - pos));
                if (nl == cleaned.size()) break;
                pos = nl + 1;
            }
            auto looksLikeLuaStart = [](const std::string& l) {
                std::string t = l;
                trimInPlace(t);
                return t.rfind("--", 0) == 0 ||
                       t.rfind("param(", 0) == 0 ||
                       t.rfind("local ", 0) == 0 ||
                       t.rfind("function ", 0) == 0 ||
                       t.rfind("out.", 0) == 0;
            };
            int firstCode = -1;
            int updateLine = -1;
            for (int i = 0; i < static_cast<int>(lines.size()); ++i) {
                if (firstCode < 0 && looksLikeLuaStart(lines[static_cast<size_t>(i)])) firstCode = i;
                if (lines[static_cast<size_t>(i)].find("function") != std::string::npos &&
                    lines[static_cast<size_t>(i)].find("update") != std::string::npos) {
                    updateLine = i;
                }
            }
            if (firstCode > 0 && updateLine >= firstCode) {
                int lastCode = static_cast<int>(lines.size()) - 1;
                for (int i = lastCode; i >= updateLine; --i) {
                    std::string t = lines[static_cast<size_t>(i)];
                    trimInPlace(t);
                    if (t == "end" || t.rfind("end ", 0) == 0 || t.rfind("end--", 0) == 0) {
                        lastCode = i;
                        break;
                    }
                }
                std::string sliced;
                for (int i = firstCode; i <= lastCode; ++i) {
                    sliced += lines[static_cast<size_t>(i)];
                    sliced.push_back('\n');
                }
                extracted = sliced;
                scanMetadata(extracted);
            }
        }
    }

    trimInPlace(extracted);
    if (extracted.empty()) {
        res.errorMsg = "未检测到有效的 SpatialStage Lua 脚本代码";
        return res;
    }

    // 4. Static guard against `local x = param(...)` or `x = param(...)` (freezes UI sliders!)
    {
        int lineNum = 1;
        size_t pos = 0;
        while (pos < extracted.size()) {
            size_t nl = extracted.find('\n', pos);
            if (nl == std::string::npos) nl = extracted.size();
            std::string line = extracted.substr(pos, nl - pos);
            const size_t cmt = line.find("--");
            if (cmt != std::string::npos) line.resize(cmt);

            const size_t ppos = line.find("param");
            if (ppos != std::string::npos) {
                // Verify `param` is followed by `(` (skipping spaces) and preceded by `=`
                size_t after = ppos + 5;
                while (after < line.size() && (line[after] == ' ' || line[after] == '\t')) ++after;
                const bool isCall = (after < line.size() && line[after] == '(') &&
                                    (ppos == 0 || (!std::isalnum(static_cast<unsigned char>(line[ppos - 1])) && line[ppos - 1] != '_'));
                if (isCall) {
                    size_t before = ppos;
                    while (before > 0 && (line[before - 1] == ' ' || line[before - 1] == '\t')) --before;
                    if (before > 0 && line[before - 1] == '=') {
                        res.ok = false;
                        res.errorLine = lineNum;
                        res.errorMsg = "第 " + std::to_string(lineNum) +
                                       " 行：param() 不返回值，请勿写 local x = param(...)（会导致滑块无法实时调节），请直接写 param(\"x\", ...) 并在 update 中读取 p.x";
                        return res;
                    }
                }
            }
            pos = nl + 1;
            ++lineNum;
        }
    }

    res.ok = true;
    res.cleanCode = std::move(extracted);
    return res;
}

void destroyWorkshopSlotVm(WorkshopVmSlot& slot) noexcept {
    if (slot.L) {
        try {
            lua_sethook(slot.L, nullptr, 0, 0);
            lua_close(slot.L);
        } catch (...) {
            // Swallow any panic during teardown; hardReset reclaims 100% of pool bytes!
        }
        slot.L = nullptr;
    }
    slot.meterUd = nullptr;
    slot.activeTargetFrame = nullptr;
    slot.pool.hardReset();
    slot.baselineBytes = 0;
    slot.scriptTimeSec = 0.0;
    slot.aborted = false;
    slot.faulted = false;
    slot.lastError[0] = '\0';
}

WorkshopCompileResult compileWorkshopScriptIntoSlot(WorkshopVmSlot& slot,
                                                    std::string_view rawInput,
                                                    double sampleRate) {
    WorkshopCompileResult res = extractAndSanitizeWorkshopScript(rawInput);
    if (!res.ok) return res;

    // Pass 1: Build VM and torture dry-run 4 extreme blocks (catches 0/0 NaN, missing p.field, timeouts, bad sources)
    if (!buildFreshSandboxState(slot, res.cleanCode, res)) {
        destroyWorkshopSlotVm(slot);
        return res;
    }

    const double dt = 256.0 / std::max(8000.0, sampleRate);
    std::array<float, kMaxWorkshopParams> defParams{};
    std::array<float, kMaxWorkshopParams> minParams{};
    std::array<float, kMaxWorkshopParams> maxParams{};
    for (uint32_t i = 0; i < slot.paramCount; ++i) {
        defParams[i] = slot.paramSpecs[i].defaultVal;
        minParams[i] = slot.paramSpecs[i].minVal;
        maxParams[i] = slot.paramSpecs[i].maxVal;
    }

    const WorkshopMeterSnapshot dryMeters[5] = {
        { 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, static_cast<float>(dt), 0.0f, 2, 0.0f, 0.0f, 0.0f, 0.0f },       // Silence (catches 0/0)
        { 0.45f, 0.50f, 0.40f, 0.85f, 0.40f, 0.30f, 0.90f, static_cast<float>(dt), 0.1f, 2, 1.0f, 0.0f, 120.0f, 0.85f }, // Beat transient
        { 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, static_cast<float>(dt), 10.0f, 2, 0.0f, 0.5f, 128.0f, 0.90f },       // Full scale
        { 0.35f, 0.30f, 0.40f, 0.25f, 0.50f, 0.60f, 0.15f, static_cast<float>(dt), 1800.0f, 2, 0.0f, 0.25f, 110.0f, 0.70f }, // All-min params
        { 0.35f, 0.30f, 0.40f, 0.25f, 0.50f, 0.60f, 0.15f, static_cast<float>(dt), 3600.0f, 2, 1.0f, 0.75f, 140.0f, 0.80f }  // All-max params
    };
    const double dryTimes[5] = { 0.0, dt, 10.0, 1800.0, 3600.0 };
    WorkshopSceneFrame dryFrame{};
    bool dryUsesStftStereo = slot.usesStftStereo;
    RoomProfile resolvedRoomProfile = slot.defaultRoom;
    VirtualRoom resolvedVirtualRoom = slot.defaultVirtualRoom;
    float resolvedRoomDistanceM = slot.defaultRoomDistanceM;

    for (int b = 0; b < 5; ++b) {
        const auto& pv = (b == 3) ? minParams : ((b == 4) ? maxParams : defParams);
        if (!evalSlotInternal(slot, dryTimes[b], dt, dryMeters[b], pv, dryFrame, false)) {
            res.ok = false;
            res.errorMsg = slot.lastError[0] ? std::string(slot.lastError) : "脚本预检运行失败";
            res.errorLine = parseLuaErrorLine(res.errorMsg);
            destroyWorkshopSlotVm(slot);
            return res;
        }
        if (b == 0) {
            res.initialFrame = dryFrame;
            res.hasInitialFrame = true;
            if (dryFrame.hasExplicitRoom) {
                resolvedRoomProfile = dryFrame.roomProfile;
                resolvedVirtualRoom = dryFrame.virtualRoom;
                resolvedRoomDistanceM = dryFrame.roomDistanceM;
            }
        }
        dryUsesStftStereo = dryUsesStftStereo || slot.usesStftStereo;
    }

    // Pass 1B: Fresh VM dry-run for native 5.1/7.1 (channels = 6/8) so surround branches are validated
    // from cold-start state without pushing frame counters past 5 (preserves RT circuit-breaker tests!).
    if (!buildFreshSandboxState(slot, res.cleanCode, res)) {
        destroyWorkshopSlotVm(slot);
        return res;
    }
    const WorkshopMeterSnapshot drySurrMeters[4] = {
        { 0.40f, 0.45f, 0.35f, 0.60f, 0.45f, 0.35f, 0.50f, static_cast<float>(dt), 0.0f, 6 }, // Native 5.1 default
        { 0.0f,  0.0f,  0.0f,  0.0f,  0.0f,  0.0f,  0.0f,  static_cast<float>(dt), static_cast<float>(dt), 8 }, // Native 7.1 silence
        { 0.35f, 0.30f, 0.40f, 0.25f, 0.50f, 0.60f, 0.15f, static_cast<float>(dt), 10.0f, 8 }, // Native 7.1 min
        { 0.35f, 0.30f, 0.40f, 0.25f, 0.50f, 0.60f, 0.15f, static_cast<float>(dt), 20.0f, 8 }  // Native 7.1 max
    };
    const double drySurrTimes[4] = { 0.0, dt, 10.0, 20.0 };
    bool dryUsesStftSurround = slot.usesStftSurround;
    for (int b = 0; b < 4; ++b) {
        const auto& pv = (b == 2) ? minParams : ((b == 3) ? maxParams : defParams);
        if (!evalSlotInternal(slot, drySurrTimes[b], dt, drySurrMeters[b], pv, dryFrame, false)) {
            res.ok = false;
            res.errorMsg = slot.lastError[0] ? std::string(slot.lastError) : "脚本多声道预检失败";
            res.errorLine = parseLuaErrorLine(res.errorMsg);
            destroyWorkshopSlotVm(slot);
            return res;
        }
        dryUsesStftSurround = dryUsesStftSurround || slot.usesStftSurround;
    }

    // Case-insensitive scan of comment-stripped code for STFT stem hints in conditional branches
    std::string lowCode;
    lowCode.reserve(res.cleanCode.size());
    {
        size_t pos = 0;
        while (pos < res.cleanCode.size()) {
            size_t nl = res.cleanCode.find('\n', pos);
            if (nl == std::string::npos) nl = res.cleanCode.size();
            std::string_view line(res.cleanCode.data() + pos, nl - pos);
            const size_t cmt = line.find("--");
            if (cmt != std::string_view::npos) line = line.substr(0, cmt);
            for (unsigned char c : line) {
                lowCode.push_back(static_cast<char>((c >= 'A' && c <= 'Z') ? (c - 'A' + 'a') : c));
            }
            lowCode.push_back('\n');
            pos = nl + 1;
        }
    }
    auto hasAnyHint = [&](const char* const* hints, size_t n) {
        for (size_t i = 0; i < n; ++i) {
            if (lowCode.find(hints[i]) != std::string::npos) return true;
        }
        return false;
    };
    static constexpr const char* kPlayAStftHints[] = {
        "\"c\"", "'c'", "\"vocal", "'vocal", "\"voice", "'voice", "\"center", "'center", "\"centre", "'centre",
        "\"sidel", "'sidel", "\"sider", "'sider", "\"side_l", "'side_l", "\"side_r", "'side_r",
        "\"diff", "'diff"
    };
    static constexpr const char* kStereoFallbackStftHints[] = {
        "\"fc\"", "'fc'", "\"sl\"", "'sl'", "\"sr\"", "'sr'", "\"rl\"", "'rl'", "\"rr\"", "'rr'",
        "\"bl\"", "'bl'", "\"br\"", "'br'"
    };
    const bool checksChannels = (lowCode.find("channels") != std::string::npos);
    const bool finalUsesStftStereo = dryUsesStftStereo ||
                                     (!checksChannels && hasAnyHint(kPlayAStftHints, std::size(kPlayAStftHints))) ||
                                     (!checksChannels && hasAnyHint(kStereoFallbackStftHints, std::size(kStereoFallbackStftHints)));
    // In native 5.1/7.1 mode, discrete FL..SR never need STFT; if the script branches on meter.channels,
    // trust Pass 1B + runtime latch so 7.1 branches keep 0 ms algorithmic latency!
    const bool finalUsesStftSurround = dryUsesStftSurround ||
                                       (!checksChannels && hasAnyHint(kPlayAStftHints, std::size(kPlayAStftHints)));

    // Pass 2: Rebuild a 100% pristine VM so dry-run (especially t=3600) never pollutes user local state!
    if (!buildFreshSandboxState(slot, res.cleanCode, res)) {
        destroyWorkshopSlotVm(slot);
        return res;
    }
    slot.usesStftStereo   = finalUsesStftStereo;
    slot.usesStftSurround = finalUsesStftSurround;

    // Collect metadata & freeze generational GC before hand-off to RT audio thread
    res.params.clear();
    for (uint32_t i = 0; i < slot.paramCount; ++i) {
        res.params.push_back(slot.paramSpecs[i]);
    }
    res.usesStftStems = slot.usesStftStereo;
    res.roomProfile   = resolvedRoomProfile;
    res.virtualRoom   = resolvedVirtualRoom;
    res.roomDistanceM = resolvedRoomDistanceM;

    lua_gc(slot.L, LUA_GCCOLLECT, 0);
    lua_gc(slot.L, LUA_GCCOLLECT, 0);
    lua_gc(slot.L, LUA_GCGEN, 20, 200);
    lua_gc(slot.L, LUA_GCSTOP, 0);
    slot.baselineBytes = slot.pool.liveBytes();
    slot.scriptTimeSec = 0.0;
    slot.faulted = false;
    slot.lastError[0] = '\0';

    res.ok = true;
    return res;
}

bool evalWorkshopSlotRt(WorkshopVmSlot& slot,
                        double dtSec,
                        const WorkshopMeterSnapshot& meter,
                        const std::array<float, kMaxWorkshopParams>& paramVals,
                        WorkshopSceneFrame& outFrame) noexcept {
    const double tNow = slot.scriptTimeSec;
    slot.scriptTimeSec += dtSec;
    return evalSlotInternal(slot, tNow, dtSec, meter, paramVals, outFrame, /*runPostStepGc=*/true);
}

}  // namespace spatial
