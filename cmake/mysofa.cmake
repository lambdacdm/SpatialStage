# Clean MSVC-safe static C11 integration for hardened libmysofa HDF5 reader + zlib inflate
# - Zero nuget / zero official HDF5 / zero runtime DLLs (~150 KB static footprint)
# - Compiles ONLY the 8 pure-C HDF5/SOFA reader files (excludes kdtree/lookup/neighbors/interpolate/easy/cache/speex)
# - Splits generated public/mysofa_export.h from private/config.h so generic config.h never leaks into spatial_dsp

include(FetchContent)

set(MYSOFA_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/third_party/libmysofa")
if(NOT EXISTS "${MYSOFA_ROOT}/src/hrtf/mysofa.h")
    message(FATAL_ERROR "third_party/libmysofa not found! Run scripts/setup_deps.ps1 first.")
endif()

# 1. zlib v1.3.1 (1.5 MB SHA256-pinned archive; SOURCE_SUBDIR doc skips upstream CMakeLists.txt)
FetchContent_Declare(
    zlib_src
    URL https://github.com/madler/zlib/archive/refs/tags/v1.3.1.tar.gz
    URL_HASH SHA256=17e88863f3600672ab49182f217281b6fc4d3c762bde361935e436a95214d05c
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
    SOURCE_SUBDIR doc
)
FetchContent_MakeAvailable(zlib_src)

# Minimal pure-C inflate static library (ONLY the 6 files needed by libmysofa hdf/gunzip.c; Z_SOLO intentionally undefined)
add_library(zlib_inflate_static STATIC
    "${zlib_src_SOURCE_DIR}/adler32.c"
    "${zlib_src_SOURCE_DIR}/crc32.c"
    "${zlib_src_SOURCE_DIR}/inffast.c"
    "${zlib_src_SOURCE_DIR}/inflate.c"
    "${zlib_src_SOURCE_DIR}/inftrees.c"
    "${zlib_src_SOURCE_DIR}/zutil.c"
)
target_include_directories(zlib_inflate_static PUBLIC "${zlib_src_SOURCE_DIR}")
set_target_properties(zlib_inflate_static PROPERTIES C_STANDARD 11 C_STANDARD_REQUIRED ON)
if(MSVC)
    target_compile_options(zlib_inflate_static PRIVATE /W0)
    target_compile_definitions(zlib_inflate_static PRIVATE
        _CRT_SECURE_NO_WARNINGS
        _CRT_NONSTDC_NO_DEPRECATE
    )
endif()

# 2. Split generated headers (public export macro vs private version config.h)
set(MYSOFA_GEN_PUB "${CMAKE_CURRENT_BINARY_DIR}/mysofa_gen/public")
set(MYSOFA_GEN_PRIV "${CMAKE_CURRENT_BINARY_DIR}/mysofa_gen/private")
file(MAKE_DIRECTORY "${MYSOFA_GEN_PUB}" "${MYSOFA_GEN_PRIV}")

file(WRITE "${MYSOFA_GEN_PUB}/mysofa_export.h"
"#ifndef MYSOFA_EXPORT_H\n#define MYSOFA_EXPORT_H\n#define MYSOFA_EXPORT\n#endif\n")

file(WRITE "${MYSOFA_GEN_PRIV}/config.h"
"#ifndef _CONFIG_H\n#define _CONFIG_H\n#define CMAKE_INSTALL_PREFIX \"\"\n#define CPACK_PACKAGE_VERSION_MAJOR 1\n#define CPACK_PACKAGE_VERSION_MINOR 3\n#define CPACK_PACKAGE_VERSION_PATCH 5\n#endif\n")

# 3. Hardened 8-file pure-C HDF5 / SOFA reader static library
add_library(mysofa_static STATIC
    "${MYSOFA_ROOT}/src/hdf/superblock.c"
    "${MYSOFA_ROOT}/src/hdf/dataobject.c"
    "${MYSOFA_ROOT}/src/hdf/btree.c"
    "${MYSOFA_ROOT}/src/hdf/fractalhead.c"
    "${MYSOFA_ROOT}/src/hdf/gunzip.c"
    "${MYSOFA_ROOT}/src/hdf/gcol.c"
    "${MYSOFA_ROOT}/src/hrtf/reader.c"
    "${MYSOFA_ROOT}/src/hrtf/tools.c"
)
target_include_directories(mysofa_static
    PUBLIC
        "${MYSOFA_ROOT}/src/hrtf"
        "${MYSOFA_GEN_PUB}"
    PRIVATE
        "${MYSOFA_ROOT}/src/hdf"
        "${MYSOFA_GEN_PRIV}"
)
target_link_libraries(mysofa_static PRIVATE zlib_inflate_static)
set_target_properties(mysofa_static PROPERTIES C_STANDARD 11 C_STANDARD_REQUIRED ON)
if(MSVC)
    # /wd4828 explicitly suppresses non-UTF-8 Latin-1 comment byte in portable_endian.h under global /utf-8
    target_compile_options(mysofa_static PRIVATE /W0 /wd4828)
    target_compile_definitions(mysofa_static PRIVATE
        _USE_MATH_DEFINES
        _CRT_SECURE_NO_WARNINGS
    )
endif()
