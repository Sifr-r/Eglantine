# SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
# SPDX-License-Identifier: GPL-3.0-or-later

set(DOLPHIN_SOURCE_DIR "${CMAKE_SOURCE_DIR}/.cache/dolphin/2606a" CACHE PATH
    "Path to upstream Dolphin 2606a source checkout")

execute_process(
    COMMAND "${CMAKE_COMMAND}"
        "-DDOLPHIN_SOURCE_DIR=${DOLPHIN_SOURCE_DIR}"
        "-DDOLPHIN_TAG=2606a"
        "-DDOLPHIN_REPO=https://github.com/dolphin-emu/dolphin.git"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/fetch_dolphin.cmake"
    RESULT_VARIABLE _fetch_res
)
if(NOT _fetch_res EQUAL 0)
    message(FATAL_ERROR "Dolphin source preparation failed (exit ${_fetch_res})")
endif()

include(ExternalProject)

set(_dolphin_cmake_args
    "-DCMAKE_C_COMPILER=${CMAKE_C_COMPILER}"
    "-DCMAKE_CXX_COMPILER=${CMAKE_CXX_COMPILER}"
    "-DCMAKE_PROJECT_dolphin-emu_INCLUDE=${CMAKE_CURRENT_SOURCE_DIR}/inject_host.cmake"
    "-DEGLANTINE_DOLPHIN_HOST_DIR=${CMAKE_SOURCE_DIR}/src/emulation/dolphin"
    "-DEGLANTINE_BIN_DIR=${CMAKE_BINARY_DIR}/bin"
    "-DEGLANTINE_DOLPHIN_SOURCE_DIR=${DOLPHIN_SOURCE_DIR}"
    -DENABLE_QT=OFF
    -DENABLE_NOGUI=OFF
    -DENABLE_CLI_TOOL=OFF
    -DENABLE_TESTS=OFF
    -DENABLE_AUTOUPDATE=OFF
    -DENABLE_ANALYTICS=OFF
    -DENABLE_LLVM=OFF
    -DENABLE_LTO=OFF
    -DUSE_MGBA=OFF
    -DUSE_DISCORD_PRESENCE=OFF
    -DUSE_RETRO_ACHIEVEMENTS=OFF
    -DUSE_UPNP=OFF
    -DENCODE_FRAMEDUMPS=OFF
    -DUSE_SYSTEM_LIBS=OFF
    -DENABLE_VULKAN=ON
    -DENABLE_CUBEB=ON
    -DENABLE_SDL=ON
    -DCMAKE_POSITION_INDEPENDENT_CODE=ON
)

if(DEFINED CMAKE_BUILD_TYPE AND NOT "${CMAKE_BUILD_TYPE}" STREQUAL "")
    list(APPEND _dolphin_cmake_args "-DCMAKE_BUILD_TYPE=${CMAKE_BUILD_TYPE}")
endif()

if(DEFINED CMAKE_MAKE_PROGRAM AND NOT "${CMAKE_MAKE_PROGRAM}" STREQUAL "")
    list(APPEND _dolphin_cmake_args "-DCMAKE_MAKE_PROGRAM=${CMAKE_MAKE_PROGRAM}")
endif()

ExternalProject_Add(eden-dolphin-ep
    SOURCE_DIR "${DOLPHIN_SOURCE_DIR}"
    BINARY_DIR "${CMAKE_BINARY_DIR}/externals/dolphin-build"
    DOWNLOAD_COMMAND ""
    UPDATE_COMMAND ""
    INSTALL_COMMAND ""
    BUILD_ALWAYS ON
    CMAKE_GENERATOR "${CMAKE_GENERATOR}"
    CMAKE_ARGS ${_dolphin_cmake_args}
    BUILD_COMMAND "${CMAKE_COMMAND}" --build "${CMAKE_BINARY_DIR}/externals/dolphin-build" --target eglantine-core-dolphin --parallel
    USES_TERMINAL_CONFIGURE ON
    USES_TERMINAL_BUILD ON
)

add_custom_target(eglantine-core-dolphin ALL DEPENDS eden-dolphin-ep)
