include(FetchContent)

if (CMAKE_SYSTEM_NAME STREQUAL "Linux")
    find_package(PkgConfig REQUIRED)
    pkg_check_modules(SLIDAL_GLIB REQUIRED IMPORTED_TARGET glib-2.0)
    pkg_check_modules(SLIDAL_GIO REQUIRED IMPORTED_TARGET gio-2.0)
    pkg_check_modules(SLIDAL_WEBVIEW REQUIRED IMPORTED_TARGET webkitgtk-6.0)
    pkg_check_modules(SLIDAL_PULSE QUIET IMPORTED_TARGET libpulse)
    pkg_check_modules(SLIDAL_GSTREAMER QUIET IMPORTED_TARGET gstreamer-1.0 gstreamer-app-1.0 gstreamer-video-1.0)
endif()

set(SLINT_FEATURE_RENDERER_SKIA ON)
set(SLINT_FEATURE_RENDERER_FEMTOVG OFF)
set(SLINT_FEATURE_INTERPRETER OFF)

FetchContent_Declare(
  Slint
  GIT_REPOSITORY https://github.com/slint-ui/slint.git
  GIT_TAG e436f546f71481d786cbc2a74316b1be1ef678c1 # v1.19.0
  SOURCE_SUBDIR api/cpp
)
if(NOT (WIN32 AND SLIDAL_STATIC_SLINT))
    set(BUILD_SHARED_LIBS ON CACHE BOOL "" FORCE)
endif()
FetchContent_MakeAvailable(Slint)
set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)

if(WIN32 AND SLIDAL_STATIC_SLINT)
    if(NOT TARGET slint_cpp-static)
        message(FATAL_ERROR "SLIDAL_STATIC_SLINT requires a static Slint runtime")
    endif()

    # Bundle Skia from Cargo's native search path instead of guessing its hashed output directory.
    corrosion_add_target_local_rustflags(slint_cpp "-lstatic=skia-bindings" "-lstatic=skia")
    # Corrosion detects Rust's system libraries, but not those used by Skia and winit.
    target_link_libraries(slint_cpp-static INTERFACE
        imm32 usp10 ole32 user32 gdi32 fontsub advapi32 opengl32 d3d12 dxgi d3dcompiler)

    # Cargo's encoded form preserves spaces in user profiles and checkout paths.
    set(slidal_rustflags "-Ctarget-feature=+crt-static")
    set(slidal_skia_flags)
    foreach(root IN ITEMS "$ENV{USERPROFILE}" "$ENV{CARGO_HOME}" "$ENV{RUSTUP_HOME}"
                          "${CMAKE_SOURCE_DIR}" "${CMAKE_BINARY_DIR}")
        if(root)
            cmake_path(NATIVE_PATH root NORMALIZE native_root)
            list(APPEND slidal_rustflags "--remap-path-prefix=${native_root}=.")
            # Skia compiles its own __FILE__ strings with clang-cl outside rustc.
            file(TO_CMAKE_PATH "${root}" skia_root)
            list(APPEND slidal_skia_flags "\"/clang:-fmacro-prefix-map=${skia_root}=.\"")
        endif()
    endforeach()
    string(ASCII 31 rustflag_separator)
    list(JOIN slidal_rustflags "${rustflag_separator}" encoded_rustflags)
    list(JOIN slidal_skia_flags ", " skia_flags)
    corrosion_set_env_vars(slint_cpp
        "CARGO_ENCODED_RUSTFLAGS=${encoded_rustflags}"
        "SKIA_GN_ARGS=$ENV{SKIA_GN_ARGS} extra_cflags_cc=[${skia_flags}]")
elseif(WIN32 AND SLIDAL_STATIC_CRT AND TARGET slint_cpp)
    corrosion_add_target_rustflags(slint_cpp "-Ctarget-feature=+crt-static")
endif()

if (CMAKE_BUILD_TYPE STREQUAL "Debug")
  foreach(slidal_slint_crate slint_cpp slint-cpp slint-compiler slint_compiler)
    if (TARGET ${slidal_slint_crate})
      set_property(TARGET ${slidal_slint_crate} PROPERTY INTERFACE_CORROSION_CARGO_PROFILE release)
    endif()
  endforeach()
endif()

set(SAUCER_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(SAUCER_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(NUGET NUGET-NOTFOUND CACHE FILEPATH "" FORCE)

FetchContent_Declare(
    saucer
    GIT_REPOSITORY https://github.com/saucer/saucer.git
    GIT_TAG        68345fa45a7465fe5a62b699b51847b916c8c16a # v8.0.5
)

FetchContent_MakeAvailable(saucer)

set(CPR_CURL_USE_LIBPSL OFF CACHE BOOL "" FORCE)
set(CPR_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(CPR_ENABLE_INSTALL OFF CACHE BOOL "" FORCE)
set(CURL_ZLIB ON CACHE STRING "" FORCE)
set(CURL_ENABLE_EXPORT_TARGET OFF CACHE BOOL "" FORCE)
if(WIN32 AND SLIDAL_STATIC_SLINT)
    # Use the bundled zlib without pulling extra DLLs from the developer's PATH.
    set(CMAKE_DISABLE_FIND_PACKAGE_Brotli ON)
    set(CMAKE_DISABLE_FIND_PACKAGE_Zstd ON)
endif()

if (UNIX)
    find_package(ZLIB REQUIRED)
else()
    set(ZLIB_COMPAT ON CACHE INTERNAL "" FORCE)
    FetchContent_Declare(
        zlib
        URL https://github.com/zlib-ng/zlib-ng/archive/2.3.3.tar.gz
        URL_HASH SHA256=f9c65aa9c852eb8255b636fd9f07ce1c406f061ec19a2e7d508b318ca0c907d1
    )
    FetchContent_MakeAvailable(zlib)
    set(ZLIB_INCLUDE_DIR "${zlib_BINARY_DIR}" CACHE PATH "" FORCE)
    set(ZLIB_LIBRARY zlib-ng CACHE FILEPATH "" FORCE)
    add_library(ZLIB::ZLIB ALIAS zlib-ng)
endif()

FetchContent_Declare(
    cpr
    GIT_REPOSITORY https://github.com/libcpr/cpr.git
    GIT_TAG        3139b2682f0b1d6af8c7ae48cf400f9d9988deec # 1.15.1
    GIT_SUBMODULES ""
)

FetchContent_MakeAvailable(cpr)

target_compile_definitions(cpr PUBLIC CURL_STATICLIB)

FetchContent_Declare(
    ada
    GIT_REPOSITORY https://github.com/ada-url/ada.git
    GIT_TAG b12a893a45809da8103bb4f1e2f6f5ee13f9100b # v4.0.0
)

FetchContent_MakeAvailable(ada)

set(BUILD_TESTS OFF CACHE BOOL "" FORCE)

FetchContent_Declare(
    keychain
    GIT_REPOSITORY https://github.com/hrantzsch/keychain.git
    GIT_TAG        8846e78a1ea72a06a5da17b7f3493dd1c76c0a88 # v1.3.1
)

FetchContent_MakeAvailable(keychain)

FetchContent_Declare(
    simdjson
    GIT_REPOSITORY https://github.com/simdjson/simdjson.git
    GIT_TAG        40a686ab89dc5ee58ec10d0514dd5c99abbc472b # v5.1.1
)

set(SIMDJSON_DEVELOPER_MODE OFF CACHE INTERNAL "" FORCE)
FetchContent_MakeAvailable(simdjson)

set(ENABLE_TESTING OFF CACHE BOOL "" FORCE)
set(ENABLE_PROGRAMS OFF CACHE BOOL "" FORCE)
set(MBEDTLS_FATAL_WARNINGS OFF CACHE BOOL "" FORCE)

FetchContent_Declare(
    mbedtls
    URL https://github.com/Mbed-TLS/mbedtls/releases/download/mbedtls-4.2.0/mbedtls-4.2.0.tar.bz2
    URL_HASH SHA256=2bed9d713b4668f76553b097e72b8aa30bc8f112a940d7ae228d524bbde6ffea
)

FetchContent_MakeAvailable(mbedtls)

FetchContent_Declare(
    pugixml
    GIT_REPOSITORY https://github.com/zeux/pugixml.git
    GIT_TAG        c8033ce9d039e7f9d134877c363397b3cfe20816 # v1.16
)

FetchContent_MakeAvailable(pugixml)

set(_faad_root "${CMAKE_CURRENT_LIST_DIR}/faad")
add_library(faad STATIC
    ${_faad_root}/libfaad/asc.c
    ${_faad_root}/libfaad/bits.c
    ${_faad_root}/libfaad/coupling.c
    ${_faad_root}/libfaad/decoder.c
    ${_faad_root}/libfaad/dequant.c
    ${_faad_root}/libfaad/huffman.c
    ${_faad_root}/libfaad/imdct.c
    ${_faad_root}/libfaad/ps.c
    ${_faad_root}/libfaad/sbr.c
    ${_faad_root}/libfaad/sbr_dec_tables.c
    ${_faad_root}/libfaad/stereo.c
    ${_faad_root}/libfaad/syntax.c
    ${_faad_root}/libfaad/tns.c
    ${_faad_root}/common/fft.c
    ${_faad_root}/common/sbr_tables.c
    ${_faad_root}/common/sfb_tables.c)
target_include_directories(faad PUBLIC ${_faad_root}/include)
target_include_directories(faad PRIVATE ${_faad_root}/libfaad ${_faad_root}/common)
target_compile_definitions(faad PRIVATE COMMON_PREFIX=faad_)
set_property(TARGET faad PROPERTY C_STANDARD 11)

set(BUILD_APPS OFF CACHE BOOL "" FORCE)
FetchContent_Declare(
    Bento4
    GIT_REPOSITORY https://github.com/axiomatic-systems/Bento4.git
    GIT_TAG        dc264854d1f76c370b65b18d9f303a95f7f21ab1 # v1.6.0-641
)
FetchContent_MakeAvailable(Bento4)
if(MSVC)
    set_property(TARGET ap4 PROPERTY MSVC_RUNTIME_LIBRARY "${CMAKE_MSVC_RUNTIME_LIBRARY}")
endif()
