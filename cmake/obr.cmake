# Clean MSVC-safe CMake integration for AOMedia OAR's vendored OBR v2
# - Zero GCC flags leaked into MSVC
# - Enforces -DEIGEN_MPL2_ONLY (MPL 2.0 compliance)
# - Supports OBR_EMBED_3OA_ONLY (cuts 2.47 MB dead 1/2/4OA .rdata + 70% compile time)
# - Optional upstream OBR unit tests behind SPATIALSTAGE_BUILD_OBR_TESTS

include(FetchContent)

set(OBR_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/third_party/oar/src/renderer/obr/obr_capi/obr")

# Abseil (Apache-2.0)
set(ABSL_BUILD_TESTING OFF CACHE BOOL "" FORCE)
set(ABSL_PROPAGATE_CXX_STD ON CACHE BOOL "" FORCE)
FetchContent_Declare(
    absl
    GIT_REPOSITORY https://github.com/abseil/abseil-cpp.git
    GIT_TAG 20250512.1
    GIT_SHALLOW TRUE
)

# Eigen (MPL-2.0 only enforced via EIGEN_MPL2_ONLY)
set(EIGEN_BUILD_TESTING OFF CACHE BOOL "" FORCE)
set(EIGEN_BUILD_DOC OFF CACHE BOOL "" FORCE)
set(EIGEN_BUILD_PKGCONFIG OFF CACHE BOOL "" FORCE)
FetchContent_Declare(
    eigen
    GIT_REPOSITORY https://gitlab.com/libeigen/eigen.git
    GIT_TAG 3147391d946bb4b6c68edd901f2add6ac1f31f8c
    GIT_SHALLOW FALSE
)

# PFFFT (BSD-like FFTPACKv5, SIMD SSE + runtime AVX2 dispatch)
FetchContent_Declare(
    pffft
    GIT_REPOSITORY https://github.com/marton78/pffft.git
    GIT_TAG a95e1a378bc4ff6564f13697f5bd7e83051b1d6d
    SOURCE_SUBDIR include
)

if(SPATIALSTAGE_BUILD_OBR_TESTS)
    set(gtest_force_shared_crt ON CACHE BOOL "" FORCE)
    FetchContent_Declare(
        googletest
        GIT_REPOSITORY https://github.com/google/googletest.git
        GIT_TAG v1.17.0
        GIT_SHALLOW TRUE
    )
    FetchContent_MakeAvailable(googletest absl eigen pffft)
else()
    FetchContent_MakeAvailable(absl eigen pffft)
endif()

# PFFFT static library (single-precision + runtime AVX2 dispatch)
add_library(pffft STATIC
    ${pffft_SOURCE_DIR}/src/pffft.c
    ${pffft_SOURCE_DIR}/src/pffft_common.c
)
target_include_directories(pffft
    PUBLIC ${pffft_SOURCE_DIR}/include/pffft
    PRIVATE ${pffft_SOURCE_DIR}/src
)
target_compile_definitions(pffft
    PUBLIC PFFFT_STATIC_DEFINE
    PRIVATE PFFFT_COMMON_NO_DOUBLE
)

if(CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|AMD64|amd64|x64)$")
    include(CheckCCompilerFlag)
    if(MSVC)
        set(PFFFT_AVX2_FLAG /arch:AVX2)
    else()
        set(PFFFT_AVX2_FLAG -march=x86-64-v3)
    endif()
    check_c_compiler_flag(${PFFFT_AVX2_FLAG} PFFFT_HAS_AVX2)
    if(PFFFT_HAS_AVX2)
        target_sources(pffft PRIVATE
            ${pffft_SOURCE_DIR}/src/pffft_dispatch.c
            ${pffft_SOURCE_DIR}/src/variants/x86_64_v3_f32.c
        )
        target_compile_definitions(pffft PRIVATE
            PFFFT_DISPATCH
            PFFFT_F32_VARIANT_1=x86_64_v3
            PFFFT_REQUIRES_x86_64_v3=PF_X86_V3
        )
        set_source_files_properties(
            ${pffft_SOURCE_DIR}/src/variants/x86_64_v3_f32.c
            PROPERTIES
            COMPILE_OPTIONS ${PFFFT_AVX2_FLAG}
            COMPILE_DEFINITIONS PFFFT_VARIANT_ID=x86_64_v3
        )
    endif()
endif()

set(OBR_CORE_SOURCES
    ${OBR_ROOT}/obr/ambisonic_binaural_decoder/ambisonic_binaural_decoder.cc
    ${OBR_ROOT}/obr/ambisonic_binaural_decoder/dsp_utils.cc
    ${OBR_ROOT}/obr/ambisonic_binaural_decoder/fft_manager.cc
    ${OBR_ROOT}/obr/ambisonic_binaural_decoder/partitioned_fft_filter.cc
    ${OBR_ROOT}/obr/ambisonic_binaural_decoder/planar_interleaved_conversion.cc
    ${OBR_ROOT}/obr/ambisonic_binaural_decoder/resampler.cc
    ${OBR_ROOT}/obr/ambisonic_binaural_decoder/sample_type_conversion.cc
    ${OBR_ROOT}/obr/ambisonic_binaural_decoder/sh_hrir_creator.cc
    ${OBR_ROOT}/obr/ambisonic_binaural_decoder/wav.cc
    ${OBR_ROOT}/obr/ambisonic_binaural_decoder/wav_reader.cc
    ${OBR_ROOT}/obr/ambisonic_binaural_decoder/binaural_filters/binaural_filters_3_oa_direct_l.cc
    ${OBR_ROOT}/obr/ambisonic_binaural_decoder/binaural_filters/binaural_filters_3_oa_direct_r.cc
    ${OBR_ROOT}/obr/ambisonic_binaural_decoder/binaural_filters/binaural_filters_3_oa_ambient_l.cc
    ${OBR_ROOT}/obr/ambisonic_binaural_decoder/binaural_filters/binaural_filters_3_oa_ambient_r.cc
    ${OBR_ROOT}/obr/ambisonic_binaural_decoder/binaural_filters/binaural_filters_3_oa_reverberant_l.cc
    ${OBR_ROOT}/obr/ambisonic_binaural_decoder/binaural_filters/binaural_filters_3_oa_reverberant_r.cc
    ${OBR_ROOT}/obr/ambisonic_binaural_decoder/binaural_filters/binaural_filters_wrapper.cc
    ${OBR_ROOT}/obr/ambisonic_encoder/ambisonic_encoder.cc
    ${OBR_ROOT}/obr/ambisonic_encoder/associated_legendre_polynomials_generator.cc
    ${OBR_ROOT}/obr/ambisonic_rotator/ambisonic_rotator.cc
    ${OBR_ROOT}/obr/audio_buffer/audio_buffer.cc
    ${OBR_ROOT}/obr/audio_buffer/channel_view.cc
    ${OBR_ROOT}/obr/audio_buffer/simd_utils.cc
    ${OBR_ROOT}/obr/peak_limiter/peak_limiter.cc
    ${OBR_ROOT}/obr/renderer/audio_element_config.cc
    ${OBR_ROOT}/obr/renderer/audio_element_table_formatter.cc
    ${OBR_ROOT}/obr/renderer/processing_group.cc
    ${OBR_ROOT}/obr/renderer/obr_impl.cc
)

if(NOT OBR_EMBED_3OA_ONLY OR SPATIALSTAGE_BUILD_OBR_TESTS)
    list(APPEND OBR_CORE_SOURCES
        ${OBR_ROOT}/obr/ambisonic_binaural_decoder/binaural_filters/binaural_filters_1_oa_direct_l.cc
        ${OBR_ROOT}/obr/ambisonic_binaural_decoder/binaural_filters/binaural_filters_1_oa_direct_r.cc
        ${OBR_ROOT}/obr/ambisonic_binaural_decoder/binaural_filters/binaural_filters_1_oa_ambient_l.cc
        ${OBR_ROOT}/obr/ambisonic_binaural_decoder/binaural_filters/binaural_filters_1_oa_ambient_r.cc
        ${OBR_ROOT}/obr/ambisonic_binaural_decoder/binaural_filters/binaural_filters_1_oa_reverberant_l.cc
        ${OBR_ROOT}/obr/ambisonic_binaural_decoder/binaural_filters/binaural_filters_1_oa_reverberant_r.cc
        ${OBR_ROOT}/obr/ambisonic_binaural_decoder/binaural_filters/binaural_filters_2_oa_direct_l.cc
        ${OBR_ROOT}/obr/ambisonic_binaural_decoder/binaural_filters/binaural_filters_2_oa_direct_r.cc
        ${OBR_ROOT}/obr/ambisonic_binaural_decoder/binaural_filters/binaural_filters_2_oa_ambient_l.cc
        ${OBR_ROOT}/obr/ambisonic_binaural_decoder/binaural_filters/binaural_filters_2_oa_ambient_r.cc
        ${OBR_ROOT}/obr/ambisonic_binaural_decoder/binaural_filters/binaural_filters_2_oa_reverberant_l.cc
        ${OBR_ROOT}/obr/ambisonic_binaural_decoder/binaural_filters/binaural_filters_2_oa_reverberant_r.cc
        ${OBR_ROOT}/obr/ambisonic_binaural_decoder/binaural_filters/binaural_filters_4_oa_direct_l.cc
        ${OBR_ROOT}/obr/ambisonic_binaural_decoder/binaural_filters/binaural_filters_4_oa_direct_r.cc
        ${OBR_ROOT}/obr/ambisonic_binaural_decoder/binaural_filters/binaural_filters_4_oa_ambient_l.cc
        ${OBR_ROOT}/obr/ambisonic_binaural_decoder/binaural_filters/binaural_filters_4_oa_ambient_r.cc
        ${OBR_ROOT}/obr/ambisonic_binaural_decoder/binaural_filters/binaural_filters_4_oa_reverberant_l.cc
        ${OBR_ROOT}/obr/ambisonic_binaural_decoder/binaural_filters/binaural_filters_4_oa_reverberant_r.cc
    )
endif()

add_library(obr STATIC ${OBR_CORE_SOURCES})

target_include_directories(obr PUBLIC
    ${OBR_ROOT}
    ${eigen_SOURCE_DIR}
    ${absl_SOURCE_DIR}
    ${pffft_SOURCE_DIR}/include/pffft
)

target_compile_definitions(obr PUBLIC EIGEN_MPL2_ONLY)
if(OBR_EMBED_3OA_ONLY AND NOT SPATIALSTAGE_BUILD_OBR_TESTS)
    target_compile_definitions(obr PRIVATE OBR_EMBED_3OA_ONLY)
endif()

if(MSVC)
    target_compile_options(obr PRIVATE /wd4244 /wd4305 /wd4722 /wd4267)
    target_compile_definitions(obr PRIVATE _USE_MATH_DEFINES NOMINMAX)
endif()

target_link_libraries(obr PUBLIC
    pffft
    absl::base
    absl::die_if_null
    absl::flat_hash_map
    absl::log
    absl::log_internal_message
    absl::log_internal_check_op
    absl::status
    absl::statusor
    absl::strings
)

if(SPATIALSTAGE_BUILD_OBR_TESTS)
    add_library(obr_test_util STATIC ${OBR_ROOT}/obr/common/test_util.cc)
    target_include_directories(obr_test_util PUBLIC ${OBR_ROOT})
    target_link_libraries(obr_test_util PUBLIC obr GTest::gtest)

    add_library(obr_absl_status_matchers STATIC ${absl_SOURCE_DIR}/absl/status/internal/status_matchers.cc)
    target_include_directories(obr_absl_status_matchers PUBLIC ${absl_SOURCE_DIR})
    target_link_libraries(obr_absl_status_matchers PUBLIC absl::status absl::statusor GTest::gmock GTest::gtest)

    add_library(obr_spherical_angle STATIC ${OBR_ROOT}/obr/ambisonic_rotator/tests/spherical_angle.cc)
    target_include_directories(obr_spherical_angle PUBLIC ${OBR_ROOT})
    target_link_libraries(obr_spherical_angle PUBLIC obr)

    add_executable(obr_decoder_test ${OBR_ROOT}/obr/ambisonic_binaural_decoder/tests/ambisonic_binaural_decoder_test.cc)
    target_link_libraries(obr_decoder_test PRIVATE obr_test_util GTest::gtest_main)

    add_executable(obr_pff_test ${OBR_ROOT}/obr/ambisonic_binaural_decoder/tests/partitioned_fft_filter_test.cc)
    target_link_libraries(obr_pff_test PRIVATE obr_test_util GTest::gtest_main)

    add_executable(obr_rotator_test ${OBR_ROOT}/obr/ambisonic_rotator/tests/ambisonic_rotator_test.cc)
    target_link_libraries(obr_rotator_test PRIVATE obr_spherical_angle obr_test_util GTest::gtest_main)

    add_executable(obr_impl_test ${OBR_ROOT}/obr/renderer/tests/obr_impl_test.cc)
    target_link_libraries(obr_impl_test PRIVATE obr_test_util obr_absl_status_matchers GTest::gtest_main)
endif()
