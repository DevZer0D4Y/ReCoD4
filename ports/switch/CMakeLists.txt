cmake_minimum_required(VERSION 3.22)

# COD4 for Nintendo Switch (libnx homebrew).
#
# The engines, the D3D9 object model, the GLES 3 backend and the shared port
# code are built by ports/android/CMakeLists.txt, exactly as for the Android
# app; this project only adds the Switch entry point and packages one NRO per
# engine (single player and multiplayer cannot share a binary, as on iOS).
#
#   cmake -S ports/switch -B build/switch -G Ninja \
#       -DCMAKE_TOOLCHAIN_FILE=$DEVKITPRO/cmake/Switch.cmake
#   cmake --build build/switch
project(COD4Switch VERSION 1.0.0 LANGUAGES C CXX)

if(NOT NINTENDO_SWITCH)
    message(FATAL_ERROR "Configure with devkitPro's Switch.cmake toolchain file (libnx homebrew).")
endif()

if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release)
endif()

set(KISAK_HOST_RUNNER OFF CACHE BOOL "" FORCE)
add_subdirectory(../android android)

get_filename_component(KISAK_ROOT "${CMAKE_CURRENT_LIST_DIR}/../.." ABSOLUTE)
set(IOS_DIR "${KISAK_ROOT}/ports/ios")
set(SWITCH_DIR "${CMAKE_CURRENT_LIST_DIR}")

set(COD4SWITCH_VERSION "1.0.0")

foreach(mode sp mp)
    string(TOUPPER ${mode} MODE)
    if(NOT TARGET kisakcod_engine_${mode})
        continue()
    endif()
    add_executable(cod4${mode} "${SWITCH_DIR}/app/switch_main.cpp")
    target_compile_features(cod4${mode} PRIVATE cxx_std_20)
    target_compile_definitions(cod4${mode} PRIVATE KISAK_${MODE})
    target_include_directories(cod4${mode} PRIVATE
        "${IOS_DIR}/engine" "${IOS_DIR}/input" "${IOS_DIR}/platform"
        "${KISAK_ROOT}/ports/android/gles" "${SWITCH_DIR}/platform")
    # The whole engine archive, as in the Android shared libraries: some
    # objects are only reached through static registration.
    target_link_libraries(cod4${mode} PRIVATE
        -Wl,--whole-archive kisakcod_engine_${mode} -Wl,--no-whole-archive
        kisakcod_android_platform kisakcod_gles EGL GLESv2 glapi drm_nouveau mbedcrypto nx)
    # Every thread is spread over the application cores, exit() from any thread
    # is handed to the main thread (see switch_main.cpp), and rename() replaces
    # an existing file as POSIX requires (see switch_posix.cpp).
    target_link_options(cod4${mode} PRIVATE -Wl,--wrap=pthread_create -Wl,--wrap=exit -Wl,--wrap=rename)
    if(mode STREQUAL "sp")
        set(title "COD4 Single Player")
    else()
        set(title "COD4 Multiplayer")
    endif()
    nx_generate_nacp(OUTPUT cod4${mode}.nacp NAME "${title}" AUTHOR "COD4Switch community port" VERSION "${COD4SWITCH_VERSION}")
    nx_create_nro(cod4${mode} NACP cod4${mode}.nacp ICON "${SWITCH_DIR}/app/icon_${mode}.jpg")
endforeach()
