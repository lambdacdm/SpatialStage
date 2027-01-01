cmake_minimum_required(VERSION 3.24)
cmake_policy(SET CMP0091 NEW)

project(SpatialStage VERSION 1.9.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

option(SPATIALSTAGE_BUILD_OBR_TESTS "Build upstream OBR verification unit tests" OFF)
option(OBR_EMBED_3OA_ONLY "Embed only 3OA filters in OBR (saves 2.47 MB)" ON)
option(SPATIALSTAGE_INTERNAL_AB_BENCH "Include optional local reference A/B benchmark engine" OFF)

if(MSVC)
    add_compile_options(/utf-8 /MP)
    add_compile_definitions(_USE_MATH_DEFINES NOMINMAX WIN32_LEAN_AND_MEAN)
    # Match MSVC /utf-8 Chinese /showIncludes output on zh-CN hosts without overriding English CI hosts
    # Set BOTH normal and cache variables (CMP0126: normal vars from CMakeCXXCompiler.cmake shadow CACHE)
    if(NOT CMAKE_CL_SHOWINCLUDES_PREFIX MATCHES "^Note:")
        set(CMAKE_CL_SHOWINCLUDES_PREFIX "注意: 包含文件:  ")
        set(CMAKE_C_CL_SHOWINCLUDES_PREFIX "注意: 包含文件:  ")
        set(CMAKE_CXX_CL_SHOWINCLUDES_PREFIX "注意: 包含文件:  ")
        set(CMAKE_CL_SHOWINCLUDES_PREFIX "注意: 包含文件:  " CACHE STRING "" FORCE)
        set(CMAKE_C_CL_SHOWINCLUDES_PREFIX "注意: 包含文件:  " CACHE STRING "" FORCE)
        set(CMAKE_CXX_CL_SHOWINCLUDES_PREFIX "注意: 包含文件:  " CACHE STRING "" FORCE)
    endif()
endif()

include(cmake/obr.cmake)
include(cmake/lua.cmake)
include(cmake/mysofa.cmake)

# Core DSP static library (pure C++20, zero UI / OS audio dependency)
set(SPATIAL_DSP_SOURCES
    src/dsp/fft_wrapper.cpp
    src/dsp/upmixer_widestage_3oa.cpp
    src/dsp/upmixer_widestage_3oa_avx2.cpp
    src/dsp/obr_calibration_tables.cpp
    src/dsp/obr_pool.cpp
    src/dsp/room_asset_registry.cpp
    src/dsp/cinema_room_asset.cpp
    src/dsp/concert_room_asset.cpp
    src/dsp/adjustable_room_3oa.cpp
    src/dsp/eq_bank.cpp
    src/dsp/autoeq_calibrator.cpp
    src/dsp/personal_hearing.cpp
    src/dsp/sofa_loader.cpp
    src/dsp/builtin_pinna_assets.cpp
    src/dsp/ku100_d1_direct_asset.cpp
    src/dsp/discrete_pinna.cpp
    src/dsp/dev_direct14_renderer.cpp
    src/dsp/custom_sofa_3oa.cpp
    src/dsp/workshop_sandbox.cpp
    src/dsp/workshop_engine.cpp
    src/dsp/spatial_engine.cpp
)
if(SPATIALSTAGE_INTERNAL_AB_BENCH)
    list(APPEND SPATIAL_DSP_SOURCES src/dsp/upmixer_eary_ref.cpp)
endif()

# Compile ONLY the pure-POD leaf AVX2 kernel TU with /arch:AVX2 (x86_64/AMD64 only);
# prevents MSVC COMDAT VEX leakage into non-AVX2 TUs while preserving runtime CPUID dispatch.
if(CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|AMD64|amd64|x64)$")
    if(MSVC)
        set_source_files_properties(src/dsp/upmixer_widestage_3oa_avx2.cpp
            PROPERTIES COMPILE_OPTIONS "/arch:AVX2")
    else()
        set_source_files_properties(src/dsp/upmixer_widestage_3oa_avx2.cpp
            PROPERTIES COMPILE_OPTIONS "-mavx2;-mfma")
    endif()
endif()

add_library(spatial_dsp STATIC ${SPATIAL_DSP_SOURCES})
target_include_directories(spatial_dsp PUBLIC src)
target_link_libraries(spatial_dsp PUBLIC obr pffft lua54_sandbox PRIVATE mysofa_static zlib_inflate_static)
if(SPATIALSTAGE_INTERNAL_AB_BENCH)
    target_compile_definitions(spatial_dsp PUBLIC SPATIALSTAGE_INTERNAL_AB_BENCH)
endif()

# Phase 2/3 Windows Audio Bridge + Router + Session Sentinel + Game Preset Engine + MTA Control Worker library
add_library(spatial_audio STATIC
    src/audio/audio_device.cpp
    src/audio/app_router.cpp
    src/audio/game_preset_engine.cpp
    src/audio/process_sentinel.cpp
    src/audio/wasapi_bridge.cpp
    src/audio/audio_control_worker.cpp
)
target_include_directories(spatial_audio PUBLIC src)
target_link_libraries(spatial_audio PUBLIC spatial_dsp ole32 advapi32 runtimeobject avrt shell32 uuid)

# Offline App Core (config persistence + workshop preset library — ZERO WinHTTP/BCrypt/comdlg32/RCDATA!)
add_library(spatial_app_core STATIC
    src/app/config_store.cpp
    src/app/workshop_presets.cpp
)
target_include_directories(spatial_app_core PUBLIC src)
target_link_libraries(spatial_app_core PUBLIC spatial_audio)

# Online App Services (AutoEq store + UpdateChecker — isolated WinHTTP/BCrypt!)
add_library(spatial_app_net STATIC
    src/app/autoeq_store.cpp
    src/app/update_checker.cpp
)
target_include_directories(spatial_app_net PUBLIC src)
target_link_libraries(spatial_app_net PUBLIC spatial_app_core PRIVATE winhttp bcrypt)

# Phase 0 diagnostic probe
add_executable(wasapi_probe tools/wasapi_probe.cpp)
target_link_libraries(wasapi_probe PRIVATE ole32 advapi32 runtimeobject avrt)

# Phase 1 verification, calibration, and offline WAV ear-gate bench (sharded into 5 focused TUs + --filter)
add_executable(dsp_tests
    tests/dsp_tests_main.cpp
    tests/dsp_tests_workshop.cpp
    tests/dsp_tests_eq_hearing.cpp
    tests/dsp_tests_pinna_rooms.cpp
    tests/dsp_tests_bypass.cpp
    src/platform/win32_dsp_assets.cpp
    assets/dsp_rooms_only.rc
)
target_link_libraries(dsp_tests PRIVATE spatial_app_core)
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/third_party/libmysofa/share/MIT_KEMAR_normal_pinna.sofa")
    target_compile_definitions(dsp_tests PRIVATE
        SPATIAL_MYSOFA_TEST_DIR="${CMAKE_CURRENT_SOURCE_DIR}/third_party/libmysofa"
    )
endif()

add_executable(calibrate_modes
    tools/calibrate_modes.cpp
    src/platform/win32_dsp_assets.cpp
    assets/dsp_rooms_only.rc
)
target_link_libraries(calibrate_modes PRIVATE spatial_dsp)

add_executable(render_wav_bench
    tools/render_wav_bench.cpp
    src/platform/win32_dsp_assets.cpp
    assets/dsp_rooms_only.rc
)
target_link_libraries(render_wav_bench PRIVATE spatial_dsp)

add_executable(bake_builtin_hrirs
    tools/bake_builtin_hrirs.cpp
    src/platform/win32_dsp_assets.cpp
    assets/dsp_rooms_only.rc
)
target_link_libraries(bake_builtin_hrirs PRIVATE spatial_dsp)

add_executable(bake_obr_calibration_tables
    tools/bake_obr_calibration_tables.cpp
    src/platform/win32_dsp_assets.cpp
    assets/dsp_rooms_only.rc
)
target_link_libraries(bake_obr_calibration_tables PRIVATE spatial_dsp)

# Phase 2 Out-of-process crash & shutdown watchdog (<150 KB, 0% CPU while idle)
add_executable(spatial_watchdog WIN32 tools/spatial_watchdog.cpp)
target_include_directories(spatial_watchdog PRIVATE src)
target_link_libraries(spatial_watchdog PRIVATE ole32 runtimeobject shell32 user32)

# Phase 2/4 Automated drift resampler, Home Theater 7.1, SessionSentinel, AppRouter SEH, UpdateChecker & AutoEqStore test suite
# NOTE: Single combined .rc attached directly to executables (NEVER a STATIC lib, and strictly ONE .rc per EXE -> zero LNK1241!)
add_executable(audio_bridge_tests
    tests/audio_bridge_tests.cpp
    src/platform/win32_dsp_assets.cpp
    assets/spatialstage_full.rc
)
target_link_libraries(audio_bridge_tests PRIVATE spatial_app_net)

# Dear ImGui v1.93.2 (Win32 + DX11 backends, dynamic CJK font atlas)
add_library(imgui_dx11 STATIC
    third_party/imgui/imgui.cpp
    third_party/imgui/imgui_draw.cpp
    third_party/imgui/imgui_tables.cpp
    third_party/imgui/imgui_widgets.cpp
    third_party/imgui/backends/imgui_impl_win32.cpp
    third_party/imgui/backends/imgui_impl_dx11.cpp
)
target_include_directories(imgui_dx11 PUBLIC third_party/imgui third_party/imgui/backends)
target_link_libraries(imgui_dx11 PUBLIC d3d11 dxgi dwmapi)

# Phase 2/3/4 Main GUI Application: SpatialStage.exe
add_executable(SpatialStage WIN32
    src/app/win32_shell_utils.cpp
    src/app/osd_window.cpp
    src/app/tray_and_hotkey.cpp
    src/app/ui_widgets.cpp
    src/app/gui_shell_chrome.cpp
    src/app/gui_radar.cpp
    src/app/gui_soundstage_pages.cpp
    src/app/gui_eq_state.cpp
    src/app/gui_eq_proq.cpp
    src/app/gui_eq_headphone.cpp
    src/app/gui_ear_page.cpp
    src/app/gui_hearing_wizard.cpp
    src/app/gui_workshop_page.cpp
    src/app/gui_workshop_dome.cpp
    src/app/gui_apps_page.cpp
    src/app/gui_settings_page.cpp
    src/app/gui_app.cpp
    src/app/main.cpp
    src/platform/win32_dsp_assets.cpp
    assets/spatialstage_full.rc
)
target_compile_definitions(SpatialStage PRIVATE
    SPATIALSTAGE_VERSION_STR="${PROJECT_VERSION}"
)
target_link_libraries(SpatialStage PRIVATE spatial_app_net imgui_dx11 gdiplus comdlg32)
add_dependencies(SpatialStage spatial_watchdog)
