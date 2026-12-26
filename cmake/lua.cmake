# Hardened, Linker-Stripped Lua 5.4.7 Pure-Math Sandbox for SpatialStage Workshop
# Compiles ONLY the 21 core VM files + lmathlib.c as C++20 (exception-safe, zero longjmp/abort).
# Physically excludes loslib, liolib, loadlib, ldblib, lcorolib, lstrlib, ltablib, lutf8lib, lbaselib.

set(LUA_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/third_party/lua")
if(EXISTS "${LUA_ROOT}/lapi.c")
    set(LUA_SRC_DIR "${LUA_ROOT}")
elseif(EXISTS "${LUA_ROOT}/src/lapi.c")
    set(LUA_SRC_DIR "${LUA_ROOT}/src")
else()
    message(FATAL_ERROR "third_party/lua not found! Run scripts/setup_deps.ps1 first.")
endif()

set(LUA_SANDBOX_SOURCES
    "${LUA_SRC_DIR}/lapi.c"
    "${LUA_SRC_DIR}/lcode.c"
    "${LUA_SRC_DIR}/lctype.c"
    "${LUA_SRC_DIR}/ldebug.c"
    "${LUA_SRC_DIR}/ldo.c"
    "${LUA_SRC_DIR}/ldump.c"
    "${LUA_SRC_DIR}/lfunc.c"
    "${LUA_SRC_DIR}/lgc.c"
    "${LUA_SRC_DIR}/llex.c"
    "${LUA_SRC_DIR}/lmem.c"
    "${LUA_SRC_DIR}/lobject.c"
    "${LUA_SRC_DIR}/lopcodes.c"
    "${LUA_SRC_DIR}/lparser.c"
    "${LUA_SRC_DIR}/lstate.c"
    "${LUA_SRC_DIR}/lstring.c"
    "${LUA_SRC_DIR}/ltable.c"
    "${LUA_SRC_DIR}/ltm.c"
    "${LUA_SRC_DIR}/lundump.c"
    "${LUA_SRC_DIR}/lvm.c"
    "${LUA_SRC_DIR}/lzio.c"
    "${LUA_SRC_DIR}/lauxlib.c"
    "${LUA_SRC_DIR}/lmathlib.c"
)

# Compile Lua core as C++20 so LUAI_THROW uses C++ exceptions instead of longjmp,
# making lua_atpanic safe to throw across luaD_throw (abort() unreachable!).
# NOTE: Callers must #include "lua.h" / "lauxlib.h" / "lualib.h" directly (NOT lua.hpp).
set_source_files_properties(${LUA_SANDBOX_SOURCES} PROPERTIES LANGUAGE CXX)

add_library(lua54_sandbox STATIC ${LUA_SANDBOX_SOURCES})
target_include_directories(lua54_sandbox PUBLIC "${LUA_SRC_DIR}")
target_compile_definitions(lua54_sandbox PUBLIC
    LUA_COMPAT_MATHLIB
    LUAI_MAXCCALLS=32
)
if(MSVC)
    target_compile_options(lua54_sandbox PRIVATE /W0 /EHsc)
endif()
