# SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
# SPDX-License-Identifier: GPL-3.0-or-later

# SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
# SPDX-License-Identifier: GPL-3.0-or-later

# SPDX-FileCopyrightText: 2018 yuzu Emulator Project
# SPDX-License-Identifier: GPL-2.0-or-later

include("${NX_SHARED_DIR}/NxEmulationSources.cmake")
include("${NX_SHARED_DIR}/video_core/sources.cmake")

nx_resolve_sources(_nx2_vc_sources "${CMAKE_CURRENT_SOURCE_DIR}" "${NX_SHARED_DIR}/video_core"
    ${NX_VIDEO_CORE_BASE_SOURCES}
    host1x/nx2_video_decoder.cpp
    host1x/nx2_video_decoder.h
    renderer_vulkan/graphics_pipeline_retention.h
    macro_turing.h
    gpu_split.cpp
    gpu_split.h
    native_qmd.h
    native_query_trace.h
    nx2.h
    nx2_debug_control.cpp
    nx2_debug_control.h
    nx2_diag.h
    nx2_gpu_latency.h
    nx2_profile.h
    nx2_spikes.cpp
    nx2_spikes.h
    nx2_timeline.cpp
    nx2_timeline.h
    nx2_perf.cpp
    nx2_perf.h
    ocarina_upscale.h
    shader_warm/shader_archives.cpp
    shader_warm/shader_archives.h
    shader_warm/shader_warm_builder.cpp
    shader_warm/shader_warm_builder.h
    shader_warm/warm_records.cpp
    shader_warm/warm_records.h
)
add_library(nx2_video_core STATIC ${_nx2_vc_sources})

if(LIBVA_FOUND)
    nx_resolve_source(_ffmpeg_cpp "${CMAKE_CURRENT_SOURCE_DIR}" "${NX_SHARED_DIR}/video_core" host1x/ffmpeg.cpp)
    set_source_files_properties("${_ffmpeg_cpp}" PROPERTIES COMPILE_DEFINITIONS LIBVA_FOUND=1)
    list(APPEND FFmpeg_LIBRARIES ${LIBVA_LIBRARIES})
endif()

if (ENABLE_LSFG)
    nx_resolve_sources(_nx2_vc_lsfg "${CMAKE_CURRENT_SOURCE_DIR}" "${NX_SHARED_DIR}/video_core" ${NX_VIDEO_CORE_LSFG_SOURCES})
    target_sources(nx2_video_core PRIVATE ${_nx2_vc_lsfg})
    target_compile_definitions(nx2_video_core PUBLIC HAS_LSFG)
endif()

if (ENABLE_RESHADE)
    set(BUNDLED_FX_DIR ${CMAKE_SOURCE_DIR}/dist/post_shaders)
    set(BUNDLED_FX_HEADER ${CMAKE_CURRENT_BINARY_DIR}/bundled_fx_effects.h)
    file(GLOB BUNDLED_FX_FILES ${BUNDLED_FX_DIR}/*.fx)

    add_custom_command(
        OUTPUT ${BUNDLED_FX_HEADER}
        COMMAND ${CMAKE_COMMAND} -P
            ${NX_SHARED_DIR}/video_core/post_processing/GenerateBundledEffects.cmake
            ${BUNDLED_FX_DIR} ${BUNDLED_FX_HEADER}
        DEPENDS ${BUNDLED_FX_FILES}
    )

    set(BUNDLED_PRESET_DIR ${CMAKE_SOURCE_DIR}/dist/post_presets)
    set(BUNDLED_PRESET_HEADER ${CMAKE_CURRENT_BINARY_DIR}/bundled_fx_presets.h)
    file(GLOB BUNDLED_PRESET_FILES ${BUNDLED_PRESET_DIR}/*.fxp)

    add_custom_command(
        OUTPUT ${BUNDLED_PRESET_HEADER}
        COMMAND ${CMAKE_COMMAND} -P
            ${NX_SHARED_DIR}/video_core/post_processing/GenerateBundledPresets.cmake
            ${BUNDLED_PRESET_DIR} ${BUNDLED_PRESET_HEADER}
        DEPENDS ${BUNDLED_PRESET_FILES}
    )

    nx_resolve_sources(_nx2_vc_reshade "${CMAKE_CURRENT_SOURCE_DIR}" "${NX_SHARED_DIR}/video_core" ${NX_VIDEO_CORE_RESHADE_SOURCES})
    target_sources(nx2_video_core PRIVATE
        ${_nx2_vc_reshade}
        ${BUNDLED_FX_HEADER}
        ${BUNDLED_PRESET_HEADER}
    )
    target_include_directories(nx2_video_core PRIVATE ${CMAKE_CURRENT_BINARY_DIR})
    target_link_libraries(nx2_video_core PRIVATE reshadefx::reshadefx)
    target_compile_definitions(nx2_video_core PUBLIC HAS_RESHADE)
endif()

if (ENABLE_OPENGL)
    nx_resolve_sources(_nx2_vc_opengl "${CMAKE_CURRENT_SOURCE_DIR}" "${NX_SHARED_DIR}/video_core" ${NX_VIDEO_CORE_OPENGL_SOURCES})
    target_sources(nx2_video_core PRIVATE ${_nx2_vc_opengl})
endif()

target_link_libraries(nx2_video_core PUBLIC common nx2_core)
# Shader precache builder: game archives use zstd (also with dictionaries) and zlib.
target_link_libraries(nx2_video_core PRIVATE zstd::zstd ZLIB::ZLIB)
target_link_libraries(nx2_video_core PUBLIC nx2_shader_recompiler stb bc_decoder nx2_gpu_logging)
if (TARGET simd_kernels)
    target_link_libraries(nx2_video_core PRIVATE simd_kernels)
endif()
if (ENABLE_INTEL_XESS)
    target_compile_definitions(nx2_video_core PRIVATE EGLANTINE_ENABLE_INTEL_XESS=1)
endif()
if (ENABLE_OPENGL)
    target_link_libraries(nx2_video_core PUBLIC glad)
endif()

if (YUZU_USE_EXTERNAL_FFMPEG)
    add_dependencies(nx2_video_core ffmpeg-build)
endif()

target_include_directories(nx2_video_core PUBLIC ${FFmpeg_INCLUDE_DIR})

target_link_libraries(nx2_video_core PRIVATE ${FFmpeg_LIBRARIES})
target_link_options(nx2_video_core PRIVATE ${FFmpeg_LDFLAGS})

add_dependencies(nx2_video_core host_shaders)
target_include_directories(nx2_video_core PRIVATE ${NX_HOST_SHADERS_INCLUDE})

target_link_libraries(nx2_video_core PRIVATE sirit::sirit)

# Header-only stuff needed by all dependent targets
target_link_libraries(nx2_video_core PUBLIC Vulkan::Headers Vulkan::UtilityHeaders GPUOpen::VulkanMemoryAllocator)

if (ENABLE_NSIGHT_AFTERMATH)
    if (NOT DEFINED ENV{NSIGHT_AFTERMATH_SDK})
        message(FATAL_ERROR "Environment variable NSIGHT_AFTERMATH_SDK has to be provided")
    endif()
    if (NOT WIN32)
        message(FATAL_ERROR "Nsight Aftermath doesn't support non-Windows platforms")
    endif()
    target_compile_definitions(nx2_video_core PRIVATE HAS_NSIGHT_AFTERMATH)
    target_include_directories(nx2_video_core PRIVATE "$ENV{NSIGHT_AFTERMATH_SDK}/include")
endif()

if (MSVC)
    target_compile_options(nx2_video_core PRIVATE
        /we4242 # 'identifier': conversion from 'type1' to 'type2', possible loss of data
        /we4244 # 'conversion': conversion from 'type1' to 'type2', possible loss of data
    )
else()
    if (APPLE)
        # error: declaration shadows a typedef in 'interval_base_set<SubType, DomainT, Compare, Interval, Alloc>'
        # error: implicit conversion loses integer precision: 'int' to 'boost::icl::bound_type' (aka 'unsigned char')
        target_compile_options(nx2_video_core PRIVATE
            $<$<COMPILE_LANGUAGE:C,CXX>:-Wno-shadow>
            $<$<COMPILE_LANGUAGE:C,CXX>:-Wno-unused-local-typedef>)
    else()
        target_compile_options(nx2_video_core PRIVATE $<$<COMPILE_LANGUAGE:C,CXX>:-Wconversion>)
    endif()

    target_compile_options(nx2_video_core PRIVATE $<$<COMPILE_LANGUAGE:C,CXX>:-Wno-sign-conversion>)

    # Get around GCC failing with intrinsics in Debug
    if (CXX_GCC AND CMAKE_BUILD_TYPE MATCHES "Debug")
        nx_resolve_source(_vic_cpp "${CMAKE_CURRENT_SOURCE_DIR}" "${NX_SHARED_DIR}/video_core" host1x/vic.cpp)
        set_source_files_properties("${_vic_cpp}" PROPERTIES COMPILE_OPTIONS "-O2")
    endif()
endif()

if (ENABLE_OPENGL)
    target_compile_definitions(nx2_video_core PUBLIC HAS_OPENGL)
endif()

if (ARCHITECTURE_x86_64)
    target_link_libraries(nx2_video_core PUBLIC xbyak::xbyak)
elseif (ARCHITECTURE_arm64)
    target_link_libraries(nx2_video_core PUBLIC merry::oaknut)
endif()

if (ARCHITECTURE_x86_64 OR ARCHITECTURE_arm64)
    target_link_libraries(nx2_video_core PRIVATE dynarmic::dynarmic)
endif()

if (ANDROID AND ARCHITECTURE_arm64)
    target_link_libraries(nx2_video_core PRIVATE adrenotools)
endif()

# NVIDIA DLSS through NVIDIA Streamline, in place of a game's DLSS (before FSR 3.1) when the
# setting is on. Only Streamline's MIT-licensed headers are compiled in and nothing of NVIDIA's is
# linked or copied: sl.interposer.dll and the DLSS plugins are loaded at run time from the user's PC.
cmake_dependent_option(ENABLE_NVIDIA_DLSS "Enable NVIDIA DLSS through NVIDIA Streamline" ON
                       "MSVC AND ARCHITECTURE_x86_64" OFF)
set(EGLANTINE_STREAMLINE_SDK "" CACHE PATH
    "NVIDIA Streamline SDK directory for its headers (empty: download them)")
if (ENABLE_NVIDIA_DLSS)
    if (EGLANTINE_STREAMLINE_SDK)
        set(STREAMLINE_INCLUDE_DIR "${EGLANTINE_STREAMLINE_SDK}/include")
    else()
        if (NOT DEFINED streamline_SOURCE_DIR)
            AddJsonPackage(NAME streamline DOWNLOAD_ONLY)
        endif()
        set(STREAMLINE_INCLUDE_DIR "${streamline_SOURCE_DIR}/include")
    endif()
    nx_resolve_sources(_nx2_vc_sl "${CMAKE_CURRENT_SOURCE_DIR}" "${NX_SHARED_DIR}/video_core" ${NX_VIDEO_CORE_STREAMLINE_SOURCES})
    target_sources(nx2_video_core PRIVATE ${_nx2_vc_sl})
    target_include_directories(nx2_video_core PRIVATE "${STREAMLINE_INCLUDE_DIR}")
    target_link_libraries(nx2_video_core PRIVATE version wintrust crypt32)
    target_compile_definitions(nx2_video_core PUBLIC EGLANTINE_STREAMLINE)
    message(STATUS "NVIDIA DLSS through Streamline: ${STREAMLINE_INCLUDE_DIR}")
endif()

create_target_directory_groups(nx2_video_core)
