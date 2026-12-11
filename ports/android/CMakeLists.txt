cmake_minimum_required(VERSION 3.22)

# COD4 Android: the single-player and multiplayer engines as native libraries
# for the Android app (ports/android/app), plus a Linux host runner that drives
# the same engine and GLES backend headlessly for testing with real game data.
# The Nintendo Switch build (ports/switch) adds this project as a subdirectory
# and links the same engine and GLES libraries into homebrew NROs.
#
# Engine source lists come from the Windows build (scripts/*_files.cmake), and
# the portable parts of the iOS port (ports/ios) are reused unchanged: the D3D9
# object model, the 64-bit fastfile loader, POSIX platform services, the touch
# layout and controller logic, and the CoD4x networking. Only what iOS does with
# Apple frameworks is replaced here: GLES instead of Metal, MediaPlayer instead
# of AVFoundation, JNI/HttpURLConnection instead of NSURLSession, and a Java
# activity instead of UIKit.
project(KisakCOD_Android C CXX)

get_filename_component(KISAK_ROOT "${CMAKE_CURRENT_LIST_DIR}/../.." ABSOLUTE)
set(SRC_DIR "${KISAK_ROOT}/src")
set(DEPS_DIR "${KISAK_ROOT}/deps")
set(SCRIPTS_DIR "${KISAK_ROOT}/scripts")
set(IOS_DIR "${KISAK_ROOT}/ports/ios")
set(ANDROID_PORT_DIR "${CMAKE_CURRENT_LIST_DIR}")

if(ANDROID)
    set(KISAK_TARGET_ANDROID ON)
else()
    set(KISAK_TARGET_ANDROID OFF)
endif()
set(SWITCH_PORT_DIR "${KISAK_ROOT}/ports/switch")
if(NINTENDO_SWITCH)
    # Mesa, OpenAL Soft, curl, FFmpeg and zlib from devkitPro's portlibs.
    include_directories(SYSTEM "${DEVKITPRO}/portlibs/switch/include")
endif()

option(KISAK_BUILD_SP "Build the single-player engine" ON)
option(KISAK_BUILD_MP "Build the multiplayer engine" ON)
option(KISAK_HOST_RUNNER "Build Linux host runner executables (non-Android only)" ON)

if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release)
endif()

# ---------------------------------------------------------------------------
# Engine source lists (identical selection to ports/ios/engine/CMakeLists.txt)

include("${SCRIPTS_DIR}/common_files.cmake")
include("${SCRIPTS_DIR}/sp/sp_files.cmake")

set(KISAK_ENGINE_GROUPS
    SRCROOT DYNENTITY EFFECTSCORE AIM_ASSIST BGAME CGAME CLIENT COMMON DATABASE
    DEVGUI GAME GFX_D3D PHYSICS PHYSICS_ODE QCOMMON RAGDOLL SCRIPT SERVER SOUND
    STRINGED UI UNIVERSAL XANIM ODE ZLIB
)
set(KISAK_SP_SOURCES "")
foreach(group IN LISTS KISAK_ENGINE_GROUPS)
    list(APPEND KISAK_SP_SOURCES ${${group}})
endforeach()
list(FILTER KISAK_SP_SOURCES INCLUDE REGEX "\\.(c|cpp)$")

set(KISAK_ENGINE_WINDOWS_ONLY
    "${SRC_DIR}/sound/snd_mss.cpp"
    "${SRC_DIR}/gfx_d3d/r_model_skin_sse.cpp"
    "${SRC_DIR}/universal/timing.cpp"
    "${SRC_DIR}/gfx_d3d/r_cinematic.cpp"
)
list(REMOVE_ITEM KISAK_SP_SOURCES ${KISAK_ENGINE_WINDOWS_ONLY})

foreach(group IN LISTS KISAK_ENGINE_GROUPS)
    unset(${group})
endforeach()
unset(CGAME_MP)
unset(CLIENT_MP)
unset(GAME_MP)
unset(SERVER_MP)
unset(UI_MP)
include("${SCRIPTS_DIR}/common_files.cmake")
include("${SCRIPTS_DIR}/mp/mp_files.cmake")
set(KISAK_MP_GROUPS
    SRCROOT DYNENTITY EFFECTSCORE AIM_ASSIST BGAME CGAME CGAME_MP CLIENT CLIENT_MP COMMON
    DATABASE DEVGUI GAME GAME_MP GFX_D3D PHYSICS PHYSICS_ODE QCOMMON RAGDOLL SCRIPT SERVER
    SERVER_MP SOUND STRINGED UI UI_MP UNIVERSAL XANIM ODE ZLIB
)
set(KISAK_MP_SOURCES "")
foreach(group IN LISTS KISAK_MP_GROUPS)
    list(APPEND KISAK_MP_SOURCES ${${group}})
endforeach()
list(FILTER KISAK_MP_SOURCES INCLUDE REGEX "\\.(c|cpp)$")
list(REMOVE_ITEM KISAK_MP_SOURCES ${KISAK_ENGINE_WINDOWS_ONLY})
list(REMOVE_DUPLICATES KISAK_MP_SOURCES)

# The engine carries zlib 1.1.4 (deps/zlib) and depends on it: with zlib 1.3
# the large streamed sounds in the .iwd archives fail to open. On the Switch
# every library is static and curl and FFmpeg link devkitPro's zlib, so there
# the engine's copy is compiled under private names (kisak_zlib_*); callers in
# the engine pick them up through the same definitions. maketree.c is a
# stand-alone tool with its own main().
if(NINTENDO_SWITCH)
    set(KISAK_PRIVATE_ZLIB_DEFAULT ON)
else()
    set(KISAK_PRIVATE_ZLIB_DEFAULT OFF)
endif()
option(KISAK_PRIVATE_ZLIB "Give the engine's zlib 1.1.4 private symbol names" ${KISAK_PRIVATE_ZLIB_DEFAULT})
set(KISAK_PRIVATE_ZLIB_DEFINITIONS "")
if(KISAK_PRIVATE_ZLIB)
    set(KISAK_ZLIB_SYMBOLS
        _dist_code _length_code _tr_align _tr_flush_block _tr_init _tr_stored_block _tr_tally
        adler32 compress compress2 crc32 deflate deflateCopy deflateEnd deflateInit2_ deflateInit_
        deflateParams deflateReset deflateSetDictionary deflate_copyright get_crc_table
        gzclose gzdopen gzeof gzerror gzflush gzgetc gzgets gzopen gzprintf gzputc gzputs gzread
        gzrewind gzseek gzsetparams gztell gzwrite
        inflate inflateEnd inflateInit2_ inflateInit_ inflateReset inflateSetDictionary inflateSync
        inflateSyncPoint inflate_blocks inflate_blocks_free inflate_blocks_new inflate_blocks_reset
        inflate_blocks_sync_point inflate_codes inflate_codes_free inflate_codes_new inflate_copyright
        inflate_fast inflate_flush inflate_mask inflate_set_dictionary inflate_trees_bits
        inflate_trees_dynamic inflate_trees_fixed uncompress zError z_errmsg zcalloc zcfree zlibVersion)
    foreach(symbol IN LISTS KISAK_ZLIB_SYMBOLS)
        list(APPEND KISAK_PRIVATE_ZLIB_DEFINITIONS "${symbol}=kisak_zlib_${symbol}")
    endforeach()
    list(FILTER KISAK_SP_SOURCES EXCLUDE REGEX "/deps/zlib/maketree\\.c$")
    list(FILTER KISAK_MP_SOURCES EXCLUDE REGEX "/deps/zlib/maketree\\.c$")
endif()

# Port sources shared with iOS. Everything here is plain C++ over POSIX.
set(KISAK_PORT_COMMON_SOURCES
    "${SRC_DIR}/win32/win_localize.cpp"
    "${SRC_DIR}/win32/win_storage.cpp"
    "${IOS_DIR}/engine/apple_sys.cpp"
    "${IOS_DIR}/engine/controller_input.cpp"
    "${IOS_DIR}/engine/controller_icons.cpp"
    "${IOS_DIR}/engine/cinematic_apple.cpp"
    "${IOS_DIR}/engine/db_zoneload_apple.cpp"
    "${IOS_DIR}/compat/d3dx9shader_apple.cpp"
    "${IOS_DIR}/d3d9/d3d9_apple.cpp"
    "${IOS_DIR}/platform/apple_events.cpp"
    "${IOS_DIR}/platform/apple_timing.cpp"
    "${IOS_DIR}/platform/apple_critical_sections.cpp"
    "${IOS_DIR}/platform/apple_virtual_memory.cpp"
)
set(KISAK_PORT_MP_SOURCES
    "${SRC_DIR}/client_mp/cl_cod4x.cpp"
    "${IOS_DIR}/network/cod4x_transport.cpp"
    "${IOS_DIR}/compat/steam_apple.cpp"
    "${IOS_DIR}/platform/apple_net.cpp"
)

# buildnumber.h is generated by the Windows pre-build step; mirror its content.
execute_process(
    COMMAND git rev-list --count HEAD
    WORKING_DIRECTORY "${KISAK_ROOT}"
    OUTPUT_VARIABLE KISAK_BUILD_NUMBER
    OUTPUT_STRIP_TRAILING_WHITESPACE
    ERROR_QUIET
)
if(NOT KISAK_BUILD_NUMBER)
    set(KISAK_BUILD_NUMBER 0)
endif()
set(KISAK_GENERATED_DIR "${CMAKE_CURRENT_BINARY_DIR}/generated")
file(CONFIGURE OUTPUT "${KISAK_GENERATED_DIR}/buildnumber.h" CONTENT "#pragma once
#define BUILD_NUMBER ${KISAK_BUILD_NUMBER}

char *__cdecl getBuildNumber();
int getBuildNumberAsInt();
")

# ---------------------------------------------------------------------------
# OpenAL Soft (vendored). On Android it plays through AAudio/OpenSL ES.

if(ANDROID)
    set(LIBTYPE "STATIC")
    set(ALSOFT_UTILS OFF CACHE BOOL "" FORCE)
    set(ALSOFT_EXAMPLES OFF CACHE BOOL "" FORCE)
    set(ALSOFT_TESTS OFF CACHE BOOL "" FORCE)
    set(ALSOFT_INSTALL OFF CACHE BOOL "" FORCE)
    set(ALSOFT_INSTALL_CONFIG OFF CACHE BOOL "" FORCE)
    set(ALSOFT_INSTALL_HRTF_DATA OFF CACHE BOOL "" FORCE)
    set(ALSOFT_INSTALL_AMBDEC_PRESETS OFF CACHE BOOL "" FORCE)
    set(ALSOFT_INSTALL_EXAMPLES OFF CACHE BOOL "" FORCE)
    set(ALSOFT_INSTALL_UTILS OFF CACHE BOOL "" FORCE)
    set(ALSOFT_ENABLE_MODULES OFF CACHE BOOL "" FORCE)
    set(ALSOFT_NO_CONFIG_UTIL ON CACHE BOOL "" FORCE)
    add_subdirectory("${KISAK_ROOT}/third-party/openal-soft" "${CMAKE_CURRENT_BINARY_DIR}/openal" EXCLUDE_FROM_ALL)
elseif(NINTENDO_SWITCH)
    # devkitPro's switch-openal-soft, which plays through SDL2's audio output.
    add_library(OpenAL::OpenAL INTERFACE IMPORTED)
    set_target_properties(OpenAL::OpenAL PROPERTIES
        INTERFACE_INCLUDE_DIRECTORIES "${DEVKITPRO}/portlibs/switch/include"
        INTERFACE_LINK_LIBRARIES "openal;SDL2;pthread;m")
else()
    # The host runner links the system OpenAL Soft (headless runs select its
    # null backend with ALSOFT_DRIVERS=null); the vendored copy does not build
    # against libstdc++ with clang.
    find_package(OpenAL REQUIRED)
    if(NOT TARGET OpenAL::OpenAL)
        add_library(OpenAL::OpenAL INTERFACE IMPORTED)
        set_target_properties(OpenAL::OpenAL PROPERTIES
            INTERFACE_INCLUDE_DIRECTORIES "${OPENAL_INCLUDE_DIR}"
            INTERFACE_LINK_LIBRARIES "${OPENAL_LIBRARY}")
    endif()
endif()

# 64-bit fastfile loading (OpenAssetTools zone runtime), shared with iOS.
add_subdirectory("${IOS_DIR}/zoneload" "${CMAKE_CURRENT_BINARY_DIR}/zoneload" EXCLUDE_FROM_ALL)

find_package(ZLIB REQUIRED)

# ---------------------------------------------------------------------------
# GLES 3 backend for the D3D9 layer (replaces ports/ios/d3d9/metal).

add_library(kisakcod_gles STATIC
    "${IOS_DIR}/d3d9/metal/dx9_msl_translator.cpp"
    "${ANDROID_PORT_DIR}/gles/dx9_glsl_translator.cpp"
    "${ANDROID_PORT_DIR}/gles/gles_backend.cpp"
    "${ANDROID_PORT_DIR}/gles/dxt_decode.cpp"
)
target_compile_features(kisakcod_gles PRIVATE cxx_std_20)
target_include_directories(kisakcod_gles PUBLIC "${IOS_DIR}/d3d9/metal" "${ANDROID_PORT_DIR}/gles")
target_compile_options(kisakcod_gles PRIVATE -fPIC)
if(ANDROID)
    target_link_libraries(kisakcod_gles PUBLIC EGL GLESv3)
elseif(NINTENDO_SWITCH)
    # Mesa (nouveau) for Switch homebrew.
    target_link_libraries(kisakcod_gles PUBLIC EGL GLESv2 glapi drm_nouveau nx)
else()
    # Mesa ships the GLES 3 entry points in libGLESv2.
    target_link_libraries(kisakcod_gles PUBLIC EGL GLESv2)
endif()

# ---------------------------------------------------------------------------
# Platform services that need Android APIs (JNI, NDK media). Kept out of the
# engine libraries: the engine's Windows prelude must not see these headers.

if(NINTENDO_SWITCH)
    set(KISAK_PLATFORM_SOURCES
        "${SWITCH_PORT_DIR}/platform/switch_engine_mode.cpp"
        "${SWITCH_PORT_DIR}/platform/switch_download.cpp"
        "${SWITCH_PORT_DIR}/platform/switch_video.cpp"
        "${SWITCH_PORT_DIR}/platform/switch_posix.cpp"
        "${IOS_DIR}/platform/apple_master.cpp"
    )
else()
    set(KISAK_PLATFORM_SOURCES
        "${ANDROID_PORT_DIR}/platform/android_engine_mode.cpp"
        "${ANDROID_PORT_DIR}/platform/android_download.cpp"
        "${ANDROID_PORT_DIR}/platform/android_video.cpp"
        "${ANDROID_PORT_DIR}/platform/android_backtrace.cpp"
        "${ANDROID_PORT_DIR}/platform/android_jni.cpp"
        "${IOS_DIR}/platform/apple_master.cpp"
    )
endif()
add_library(kisakcod_android_platform STATIC ${KISAK_PLATFORM_SOURCES})
target_compile_features(kisakcod_android_platform PRIVATE cxx_std_20)
target_compile_options(kisakcod_android_platform PRIVATE -fPIC)
target_include_directories(kisakcod_android_platform PUBLIC "${ANDROID_PORT_DIR}/platform" PRIVATE "${IOS_DIR}/platform" "${IOS_DIR}/engine")
if(ANDROID)
    target_link_libraries(kisakcod_android_platform PUBLIC android log)
elseif(NINTENDO_SWITCH)
    target_include_directories(kisakcod_android_platform PUBLIC "${SWITCH_PORT_DIR}/compat/include" "${SWITCH_PORT_DIR}/platform")
    target_link_libraries(kisakcod_android_platform PUBLIC
        avformat avcodec swresample swscale avutil dav1d bz2 curl z OpenAL::OpenAL nx pthread m)
else()
    target_link_libraries(kisakcod_android_platform PUBLIC pthread dl)
endif()

# ---------------------------------------------------------------------------
# Engines

function(kisak_engine_library name mode sources)
    add_library(${name} STATIC ${sources})
    set_source_files_properties("${SRC_DIR}/sound/snd_driver_load_obj.cpp" TARGET_DIRECTORY ${name} PROPERTIES
        COMPILE_DEFINITIONS "DR_WAV_IMPLEMENTATION;DR_MP3_IMPLEMENTATION")
    target_compile_features(${name} PRIVATE cxx_std_20)
    target_compile_definitions(${name} PRIVATE
        ${mode} CINEMA USE_SEPARATE_BLIT_TEXTURE KISAK_OPENAL RELEASE_ASSERTS KISAK_POSIX_PORT
        ${KISAK_PRIVATE_ZLIB_DEFINITIONS})
    if(NINTENDO_SWITCH)
        # newlib gaps (sys/mman.h, ...) filled in ports/switch/compat.
        target_include_directories(${name} BEFORE PRIVATE "${SWITCH_PORT_DIR}/compat/include" "${SWITCH_PORT_DIR}/platform")
    endif()
    if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
        # GCC (devkitA64 for the Switch, or a GCC host build) is stricter than
        # clang about the decompiled code's casts. It also exploits undefined
        # behaviour the decompiled code relies on (see GScr_SetSavedDvar and
        # R_AddWorkerCmd): keep loops that index past an array into the next
        # field, and null checks after a dereference, as written.
        target_compile_options(${name} PRIVATE $<$<COMPILE_LANGUAGE:CXX>:-fpermissive>
            -fno-aggressive-loop-optimizations -fno-delete-null-pointer-checks)
    endif()
    target_include_directories(${name} PRIVATE
        "${SRC_DIR}"
        "${DEPS_DIR}"
        "${IOS_DIR}/compat/native/windows"
        "${IOS_DIR}/compat/native/directx"
        "${KISAK_GENERATED_DIR}"
        "${ANDROID_PORT_DIR}/compat/include"
    )
    target_compile_options(${name} PRIVATE
        "SHELL:-include ${IOS_DIR}/compat/kisak_apple_prelude.h"
        -fms-extensions
        # Apple arm64 and x86 Windows both treat plain char as signed; Linux
        # arm64 does not. The decompiled engine depends on signed char.
        -fsigned-char
        -fno-strict-aliasing
        -fwrapv
        -fPIC
        -w
    )
    target_link_libraries(${name} PUBLIC OpenAL::OpenAL kisakcod_zoneload kisakcod_gles kisakcod_android_platform ZLIB::ZLIB)
endfunction()

if(KISAK_BUILD_SP)
    kisak_engine_library(kisakcod_engine_sp KISAK_SP "${KISAK_SP_SOURCES};${KISAK_PORT_COMMON_SOURCES}")
endif()
if(KISAK_BUILD_MP)
    kisak_engine_library(kisakcod_engine_mp KISAK_MP "${KISAK_MP_SOURCES};${KISAK_PORT_COMMON_SOURCES};${KISAK_PORT_MP_SOURCES}")
endif()

# zoneload must agree with the engine about plain char.
target_compile_options(kisakcod_zoneload PRIVATE -fsigned-char -fPIC)

# ---------------------------------------------------------------------------
# Products

if(NINTENDO_SWITCH)
    # Products (one NRO per engine) are defined in ports/switch/CMakeLists.txt.
elseif(ANDROID)
    # One shared library per engine. KISAK_MP changes struct layouts, so the two
    # can never share a binary; the activity loads exactly one per process.
    foreach(mode sp mp)
        string(TOUPPER ${mode} MODE)
        if(TARGET kisakcod_engine_${mode})
            add_library(kisakcod_${mode} SHARED "${ANDROID_PORT_DIR}/app_native/android_main.cpp")
            target_compile_features(kisakcod_${mode} PRIVATE cxx_std_20)
            target_compile_definitions(kisakcod_${mode} PRIVATE KISAK_${MODE})
            target_include_directories(kisakcod_${mode} PRIVATE "${IOS_DIR}/engine" "${IOS_DIR}/input" "${IOS_DIR}/platform")
            target_link_libraries(kisakcod_${mode} PRIVATE
                -Wl,--whole-archive kisakcod_engine_${mode} -Wl,--no-whole-archive
                kisakcod_android_platform android log EGL GLESv3)
            target_link_options(kisakcod_${mode} PRIVATE -Wl,--no-undefined -Wl,--exclude-libs,ALL -Wl,-z,max-page-size=16384)
        endif()
    endforeach()
elseif(KISAK_HOST_RUNNER)
    foreach(mode sp mp)
        string(TOUPPER ${mode} MODE)
        if(TARGET kisakcod_engine_${mode})
            add_executable(kisakcod_host_${mode} "${ANDROID_PORT_DIR}/host/host_main.cpp")
            target_compile_features(kisakcod_host_${mode} PRIVATE cxx_std_20)
            target_compile_definitions(kisakcod_host_${mode} PRIVATE KISAK_${MODE})
            target_include_directories(kisakcod_host_${mode} PRIVATE "${IOS_DIR}/engine" "${IOS_DIR}/input")
            target_link_libraries(kisakcod_host_${mode} PRIVATE kisakcod_engine_${mode} kisakcod_android_platform EGL GLESv2 pthread dl)
        endif()
    endforeach()
endif()
