# SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
# SPDX-License-Identifier: GPL-3.0-or-later

if(NOT DEFINED DOLPHIN_SOURCE_DIR OR "${DOLPHIN_SOURCE_DIR}" STREQUAL "")
    message(FATAL_ERROR "DOLPHIN_SOURCE_DIR must be set")
endif()
if(NOT DEFINED DOLPHIN_TAG OR "${DOLPHIN_TAG}" STREQUAL "")
    set(DOLPHIN_TAG "2606a")
endif()
if(NOT DEFINED DOLPHIN_REPO OR "${DOLPHIN_REPO}" STREQUAL "")
    set(DOLPHIN_REPO "https://github.com/dolphin-emu/dolphin.git")
endif()

set(_stamp_file "${DOLPHIN_SOURCE_DIR}/.eglantine-ready-${DOLPHIN_TAG}-v2")
if(EXISTS "${_stamp_file}")
    return()
endif()

find_package(Git REQUIRED)

if(NOT EXISTS "${DOLPHIN_SOURCE_DIR}/.git")
    get_filename_component(_parent_dir "${DOLPHIN_SOURCE_DIR}" DIRECTORY)
    file(MAKE_DIRECTORY "${_parent_dir}")
    message(STATUS "Cloning Dolphin ${DOLPHIN_TAG} into ${DOLPHIN_SOURCE_DIR}...")
    execute_process(
        COMMAND "${GIT_EXECUTABLE}" clone --depth 1 --branch "${DOLPHIN_TAG}" --single-branch "${DOLPHIN_REPO}" "${DOLPHIN_SOURCE_DIR}"
        RESULT_VARIABLE _clone_res
    )
    if(NOT _clone_res EQUAL 0)
        message(FATAL_ERROR "Failed to clone Dolphin ${DOLPHIN_TAG} from ${DOLPHIN_REPO} (exit ${_clone_res})")
    endif()
endif()

set(_required_submodules
    Externals/libusb/libusb
    Externals/spirv_cross/SPIRV-Cross
    Externals/SDL/SDL
    Externals/zlib-ng/zlib-ng
    Externals/libspng/libspng
    Externals/VulkanMemoryAllocator
    Externals/cubeb/cubeb
    Externals/implot/implot
    Externals/curl/curl
    Externals/fmt/fmt
    Externals/lz4/lz4
    Externals/xxhash/xxHash
    Externals/enet/enet
    Externals/hidapi/hidapi-src
    Externals/tinygltf/tinygltf
    Externals/minizip-ng/minizip-ng
    Externals/Vulkan-Headers
    Externals/watcher/watcher
    Externals/SFML/SFML
    Externals/zstd/zstd
    Externals/glslang/glslang
    Externals/pugixml/pugixml
    Externals/cpp-ipc/cpp-ipc
    Externals/cpp-optparse/cpp-optparse
    Externals/bzip2/bzip2
    Externals/imgui/imgui
    Externals/wil
)

message(STATUS "Updating required Dolphin ${DOLPHIN_TAG} submodules...")
execute_process(
    COMMAND "${GIT_EXECUTABLE}" -C "${DOLPHIN_SOURCE_DIR}" submodule update --init --depth 1 --recursive -- ${_required_submodules}
    RESULT_VARIABLE _sub_res
)
if(NOT _sub_res EQUAL 0)
    message(FATAL_ERROR "Failed to initialize required Dolphin submodules (exit ${_sub_res})")
endif()

file(WRITE "${_stamp_file}" "${DOLPHIN_TAG}\n")
