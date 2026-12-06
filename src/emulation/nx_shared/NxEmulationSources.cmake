# SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
# SPDX-License-Identifier: GPL-3.0-or-later

function(nx_resolve_source out_var override_dir shared_dir rel_path)
    if(EXISTS "${override_dir}/${rel_path}")
        set(${out_var} "${override_dir}/${rel_path}" PARENT_SCOPE)
    elseif(EXISTS "${shared_dir}/${rel_path}")
        set(${out_var} "${shared_dir}/${rel_path}" PARENT_SCOPE)
    else()
        message(FATAL_ERROR "Missing NX emulation source: ${rel_path} (checked ${override_dir} and ${shared_dir})")
    endif()
endfunction()

function(nx_resolve_sources out_var override_dir shared_dir)
    set(_resolved)
    foreach(_rel IN LISTS ARGN)
        if(EXISTS "${override_dir}/${_rel}")
            list(APPEND _resolved "${override_dir}/${_rel}")
        elseif(EXISTS "${shared_dir}/${_rel}")
            list(APPEND _resolved "${shared_dir}/${_rel}")
        else()
            message(FATAL_ERROR "Missing NX emulation source: ${_rel} (checked ${override_dir} and ${shared_dir})")
        endif()
    endforeach()
    set(${out_var} "${_resolved}" PARENT_SCOPE)
endfunction()

function(nx_add_shader_recompiler_library target_name override_dir)
    cmake_parse_arguments(ARG "RUST_AMP_SPIRV" "" "EXTRA_SOURCES" ${ARGN})
    include("${NX_SHARED_DIR}/shader_recompiler/sources.cmake")

    nx_resolve_sources(_sr_sources "${override_dir}" "${NX_SHARED_DIR}/shader_recompiler"
        ${NX_SHADER_RECOMPILER_BASE_SOURCES}
        ${ARG_EXTRA_SOURCES}
    )
    add_library(${target_name} STATIC ${_sr_sources})

    if(ENABLE_OPENGL)
        nx_resolve_sources(_sr_opengl "${override_dir}" "${NX_SHARED_DIR}/shader_recompiler" ${NX_SHADER_RECOMPILER_OPENGL_SOURCES})
        target_sources(${target_name} PRIVATE ${_sr_opengl})
    endif()

    target_link_libraries(${target_name} PUBLIC common fmt::fmt sirit::sirit)

    if(ARG_RUST_AMP_SPIRV AND ENABLE_RUST_AMP_SPIRV)
        if(TARGET eglantine_rs)
            target_link_libraries(${target_name} PUBLIC eglantine_rs)
            target_compile_definitions(${target_name} PUBLIC EGLANTINE_ENABLE_RUST_AMP_SPIRV=1)
        else()
            message(WARNING "ENABLE_RUST_AMP_SPIRV is ON, but target eglantine_rs is not defined")
        endif()
    endif()

    eglantine_enable_conversion_warnings(${target_name} NO_4244)
    if(NOT MSVC)
        target_compile_options(${target_name} PRIVATE
            # Bracket depth determines maximum size of a fold expression in Clang since 9c9974c3ccb6.
            # And this in turns limits the size of a std::array.
            $<$<CXX_COMPILER_ID:Clang>:-fbracket-depth=1024>
            $<$<CXX_COMPILER_ID:AppleClang>:-fbracket-depth=1024>
        )
    endif()

    create_target_directory_groups(${target_name})
endfunction()

function(nx_add_video_core_library target_name override_dir)
    cmake_parse_arguments(ARG "" "CORE_TARGET;SHADER_RECOMPILER_TARGET;GPU_LOGGING_TARGET" "EXTRA_SOURCES" ${ARGN})
    include("${NX_SHARED_DIR}/video_core/sources.cmake")

    nx_resolve_sources(_vc_sources "${override_dir}" "${NX_SHARED_DIR}/video_core"
        ${NX_VIDEO_CORE_BASE_SOURCES}
        ${ARG_EXTRA_SOURCES}
    )
    add_library(${target_name} STATIC ${_vc_sources})

    if(LIBVA_FOUND)
        nx_resolve_source(_ffmpeg_cpp "${override_dir}" "${NX_SHARED_DIR}/video_core" host1x/ffmpeg.cpp)
        set_source_files_properties("${_ffmpeg_cpp}" PROPERTIES COMPILE_DEFINITIONS LIBVA_FOUND=1)
        list(APPEND FFmpeg_LIBRARIES ${LIBVA_LIBRARIES})
    endif()

    if(ENABLE_LSFG)
        nx_resolve_sources(_vc_lsfg "${override_dir}" "${NX_SHARED_DIR}/video_core" ${NX_VIDEO_CORE_LSFG_SOURCES})
        target_sources(${target_name} PRIVATE ${_vc_lsfg})
        target_compile_definitions(${target_name} PUBLIC HAS_LSFG)
    endif()

    if(ENABLE_RESHADE)
        if(NOT TARGET nx_shared_reshade_headers)
            set(_reshade_headers_dir "${CMAKE_BINARY_DIR}/src/emulation/nx_shared/video_core/reshade_headers")
            file(MAKE_DIRECTORY "${_reshade_headers_dir}")

            set(BUNDLED_FX_DIR "${CMAKE_SOURCE_DIR}/dist/post_shaders")
            set(BUNDLED_FX_HEADER "${_reshade_headers_dir}/bundled_fx_effects.h")
            file(GLOB BUNDLED_FX_FILES "${BUNDLED_FX_DIR}/*.fx")

            add_custom_command(
                OUTPUT "${BUNDLED_FX_HEADER}"
                COMMAND ${CMAKE_COMMAND} -P
                    "${NX_SHARED_DIR}/video_core/post_processing/GenerateBundledEffects.cmake"
                    "${BUNDLED_FX_DIR}" "${BUNDLED_FX_HEADER}"
                DEPENDS ${BUNDLED_FX_FILES}
            )

            set(BUNDLED_PRESET_DIR "${CMAKE_SOURCE_DIR}/dist/post_presets")
            set(BUNDLED_PRESET_HEADER "${_reshade_headers_dir}/bundled_fx_presets.h")
            file(GLOB BUNDLED_PRESET_FILES "${BUNDLED_PRESET_DIR}/*.fxp")

            add_custom_command(
                OUTPUT "${BUNDLED_PRESET_HEADER}"
                COMMAND ${CMAKE_COMMAND} -P
                    "${NX_SHARED_DIR}/video_core/post_processing/GenerateBundledPresets.cmake"
                    "${BUNDLED_PRESET_DIR}" "${BUNDLED_PRESET_HEADER}"
                DEPENDS ${BUNDLED_PRESET_FILES}
            )

            add_custom_target(nx_shared_reshade_headers
                DEPENDS
                    "${BUNDLED_FX_HEADER}"
                    "${BUNDLED_PRESET_HEADER}"
            )
            set(NX_RESHADE_HEADERS_DIR "${_reshade_headers_dir}" CACHE INTERNAL "Generated ReShade bundled headers directory")
        endif()

        nx_resolve_sources(_vc_reshade "${override_dir}" "${NX_SHARED_DIR}/video_core" ${NX_VIDEO_CORE_RESHADE_SOURCES})
        target_sources(${target_name} PRIVATE ${_vc_reshade})
        add_dependencies(${target_name} nx_shared_reshade_headers)
        target_include_directories(${target_name} PRIVATE "${NX_RESHADE_HEADERS_DIR}")
        target_link_libraries(${target_name} PRIVATE reshadefx::reshadefx)
        target_compile_definitions(${target_name} PUBLIC HAS_RESHADE)
    endif()

    if(ENABLE_OPENGL)
        nx_resolve_sources(_vc_opengl "${override_dir}" "${NX_SHARED_DIR}/video_core" ${NX_VIDEO_CORE_OPENGL_SOURCES})
        target_sources(${target_name} PRIVATE ${_vc_opengl})
    endif()

    target_link_libraries(${target_name} PUBLIC common ${ARG_CORE_TARGET})
    # Shader precache builder: game archives use zstd (also with dictionaries) and zlib.
    target_link_libraries(${target_name} PRIVATE zstd::zstd ZLIB::ZLIB)
    target_link_libraries(${target_name} PUBLIC ${ARG_SHADER_RECOMPILER_TARGET} stb bc_decoder ${ARG_GPU_LOGGING_TARGET})
    if(TARGET simd_kernels)
        target_link_libraries(${target_name} PRIVATE simd_kernels)
    endif()
    if(ENABLE_INTEL_XESS)
        target_compile_definitions(${target_name} PRIVATE EGLANTINE_ENABLE_INTEL_XESS=1)
    endif()
    if(ENABLE_OPENGL)
        target_link_libraries(${target_name} PUBLIC glad)
    endif()

    if(YUZU_USE_EXTERNAL_FFMPEG)
        add_dependencies(${target_name} ffmpeg-build)
    endif()

    target_include_directories(${target_name} PUBLIC ${FFmpeg_INCLUDE_DIR})

    target_link_libraries(${target_name} PRIVATE ${FFmpeg_LIBRARIES})
    target_link_options(${target_name} PRIVATE ${FFmpeg_LDFLAGS})

    add_dependencies(${target_name} host_shaders)
    target_include_directories(${target_name} PRIVATE ${NX_HOST_SHADERS_INCLUDE})

    target_link_libraries(${target_name} PRIVATE sirit::sirit)

    # Header-only stuff needed by all dependent targets
    target_link_libraries(${target_name} PUBLIC Vulkan::Headers Vulkan::UtilityHeaders GPUOpen::VulkanMemoryAllocator)

    if(ENABLE_NSIGHT_AFTERMATH)
        if(NOT DEFINED ENV{NSIGHT_AFTERMATH_SDK})
            message(FATAL_ERROR "Environment variable NSIGHT_AFTERMATH_SDK has to be provided")
        endif()
        if(NOT WIN32)
            message(FATAL_ERROR "Nsight Aftermath doesn't support non-Windows platforms")
        endif()
        target_compile_definitions(${target_name} PRIVATE HAS_NSIGHT_AFTERMATH)
        target_include_directories(${target_name} PRIVATE "$ENV{NSIGHT_AFTERMATH_SDK}/include")
    endif()

    if(MSVC)
        target_compile_options(${target_name} PRIVATE
            /we4242 # 'identifier': conversion from 'type1' to 'type2', possible loss of data
            /we4244 # 'conversion': conversion from 'type1' to 'type2', possible loss of data
        )
    else()
        if(APPLE)
            # error: declaration shadows a typedef in 'interval_base_set<SubType, DomainT, Compare, Interval, Alloc>'
            # error: implicit conversion loses integer precision: 'int' to 'boost::icl::bound_type' (aka 'unsigned char')
            target_compile_options(${target_name} PRIVATE
                $<$<COMPILE_LANGUAGE:C,CXX>:-Wno-shadow>
                $<$<COMPILE_LANGUAGE:C,CXX>:-Wno-unused-local-typedef>)
        else()
            target_compile_options(${target_name} PRIVATE $<$<COMPILE_LANGUAGE:C,CXX>:-Wconversion>)
        endif()

        target_compile_options(${target_name} PRIVATE $<$<COMPILE_LANGUAGE:C,CXX>:-Wno-sign-conversion>)

        # Get around GCC failing with intrinsics in Debug
        if(CXX_GCC AND CMAKE_BUILD_TYPE MATCHES "Debug")
            nx_resolve_source(_vic_cpp "${override_dir}" "${NX_SHARED_DIR}/video_core" host1x/vic.cpp)
            set_source_files_properties("${_vic_cpp}" PROPERTIES COMPILE_OPTIONS "-O2")
        endif()
    endif()

    if(ENABLE_OPENGL)
        target_compile_definitions(${target_name} PUBLIC HAS_OPENGL)
    endif()

    if(ARCHITECTURE_x86_64)
        target_link_libraries(${target_name} PUBLIC xbyak::xbyak)
    elseif(ARCHITECTURE_arm64)
        target_link_libraries(${target_name} PUBLIC merry::oaknut)
    endif()

    if(ARCHITECTURE_x86_64 OR ARCHITECTURE_arm64)
        target_link_libraries(${target_name} PRIVATE dynarmic::dynarmic)
    endif()

    if(ANDROID AND ARCHITECTURE_arm64)
        target_link_libraries(${target_name} PRIVATE adrenotools)
    endif()

    # NVIDIA DLSS through NVIDIA Streamline, in place of a game's DLSS (before FSR 3.1) when the
    # setting is on. Only Streamline's MIT-licensed headers are compiled in and nothing of NVIDIA's is
    # linked or copied: sl.interposer.dll and the DLSS plugins are loaded at run time from the user's PC.
    cmake_dependent_option(ENABLE_NVIDIA_DLSS "Enable NVIDIA DLSS through NVIDIA Streamline" ON
                           "MSVC AND ARCHITECTURE_x86_64" OFF)
    set(EGLANTINE_STREAMLINE_SDK "" CACHE PATH
        "NVIDIA Streamline SDK directory for its headers (empty: download them)")
    if(ENABLE_NVIDIA_DLSS)
        if(EGLANTINE_STREAMLINE_SDK)
            set(STREAMLINE_INCLUDE_DIR "${EGLANTINE_STREAMLINE_SDK}/include")
        else()
            if(NOT DEFINED streamline_SOURCE_DIR)
                AddJsonPackage(NAME streamline DOWNLOAD_ONLY)
            endif()
            set(STREAMLINE_INCLUDE_DIR "${streamline_SOURCE_DIR}/include")
        endif()
        nx_resolve_sources(_vc_sl "${override_dir}" "${NX_SHARED_DIR}/video_core" ${NX_VIDEO_CORE_STREAMLINE_SOURCES})
        target_sources(${target_name} PRIVATE ${_vc_sl})
        target_include_directories(${target_name} PRIVATE "${STREAMLINE_INCLUDE_DIR}")
        target_link_libraries(${target_name} PRIVATE version wintrust crypt32)
        target_compile_definitions(${target_name} PUBLIC EGLANTINE_STREAMLINE)
        message(STATUS "NVIDIA DLSS through Streamline: ${STREAMLINE_INCLUDE_DIR}")
    endif()

    create_target_directory_groups(${target_name})
endfunction()

function(nx_add_core_library target_name override_dir)
    cmake_parse_arguments(ARG "" "AUDIO_CORE_TARGET;HID_CORE_TARGET;VIDEO_CORE_TARGET" "EXTRA_SOURCES" ${ARGN})
    include("${NX_SHARED_DIR}/core/sources.cmake")

    nx_resolve_sources(_core_sources "${override_dir}" "${NX_SHARED_DIR}/core"
        ${NX_CORE_BASE_SOURCES}
        ${ARG_EXTRA_SOURCES}
    )
    add_library(${target_name} STATIC ${_core_sources})

    if(ENABLE_WIFI_SCAN)
        nx_resolve_source(_wifi_scanner "${override_dir}" "${NX_SHARED_DIR}/core" internal_network/wifi_scanner.cpp)
        target_sources(${target_name} PRIVATE "${_wifi_scanner}")
        if(LINUX)
            target_link_libraries(${target_name} PRIVATE iw)
        endif()
    else()
        nx_resolve_source(_wifi_scanner_dummy "${override_dir}" "${NX_SHARED_DIR}/core" internal_network/wifi_scanner_dummy.cpp)
        target_sources(${target_name} PRIVATE "${_wifi_scanner_dummy}")
    endif()

    if(WIN32)
        target_compile_definitions(${target_name} PRIVATE _WIN32_WINNT=0x0A00 WINVER=0x0A00)
    endif()

    eglantine_enable_conversion_warnings(${target_name} NO_CAST_FN_TYPE)
    if(NOT MSVC)
        target_compile_options(${target_name} PRIVATE $<$<CXX_COMPILER_ID:Clang>:-fsized-deallocation>)
    endif()

    target_include_directories(${target_name} PRIVATE ${OPUS_INCLUDE_DIRS})
    target_link_libraries(${target_name} PUBLIC common PRIVATE ${ARG_AUDIO_CORE_TARGET} ${ARG_HID_CORE_TARGET} network ${ARG_VIDEO_CORE_TARGET} nx_tzdb tz)
    if(MSVC)
        target_link_libraries(${target_name} PRIVATE getopt)
    endif()

    if(BOOST_NO_HEADERS)
        target_link_libraries(${target_name} PUBLIC Boost::container Boost::heap Boost::asio Boost::process Boost::crc)
    else()
        target_link_libraries(${target_name} PUBLIC Boost::headers)
    endif()

    target_link_libraries(${target_name} PRIVATE
        OpenSSL::SSL
        fmt::fmt
        nlohmann_json::nlohmann_json
        RenderDoc::API
        ZLIB::ZLIB)

    target_link_libraries(${target_name} PUBLIC httplib::httplib zstd::zstd)

    if(ENABLE_WEB_SERVICE)
        target_compile_definitions(${target_name} PUBLIC ENABLE_WEB_SERVICE)
        target_link_libraries(${target_name} PUBLIC web_service)
    endif()

    if(HAS_NCE)
        enable_language(C ASM)
        set(CMAKE_ASM_FLAGS "${CFLAGS} -x assembler-with-cpp")

        nx_resolve_sources(_core_nce "${override_dir}" "${NX_SHARED_DIR}/core" ${NX_CORE_NCE_SOURCES})
        target_sources(${target_name} PRIVATE ${_core_nce})
        target_link_libraries(${target_name} PRIVATE merry::oaknut)
    endif()

    if(ARCHITECTURE_x86_64 OR ARCHITECTURE_arm64 OR ARCHITECTURE_riscv64 OR ARCHITECTURE_loongarch64)
        nx_resolve_sources(_core_dynarmic "${override_dir}" "${NX_SHARED_DIR}/core" ${NX_CORE_DYNARMIC_SOURCES})
        target_sources(${target_name} PRIVATE ${_core_dynarmic})
        target_link_libraries(${target_name} PRIVATE dynarmic::dynarmic)
    endif()

    if(TARGET OpenSSL::SSL)
        nx_resolve_source(_ssl_backend "${override_dir}" "${NX_SHARED_DIR}/core" hle/service/ssl/ssl_backend_openssl.cpp)
        target_sources(${target_name} PRIVATE "${_ssl_backend}")
        target_link_libraries(${target_name} PRIVATE OpenSSL::SSL OpenSSL::Crypto)
    else()
        nx_resolve_source(_ssl_backend "${override_dir}" "${NX_SHARED_DIR}/core" hle/service/ssl/ssl_backend_none.cpp)
        target_sources(${target_name} PRIVATE "${_ssl_backend}")
    endif()

    if(ENABLE_LTO AND CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang" AND NOT MSVC)
        # Fibers can migrate between host threads; keep kernel TLS lookups outside LTO callers.
        nx_resolve_source(_kernel_cpp "${override_dir}" "${NX_SHARED_DIR}/core" hle/kernel/kernel.cpp)
        set_source_files_properties("${_kernel_cpp}" PROPERTIES COMPILE_OPTIONS -fno-lto)
    endif()

    create_target_directory_groups(${target_name})
endfunction()

function(nx_finalize_core_suite prefix core_dir core_define)
    cmake_parse_arguments(ARG "CREATE_ALIASES" "" "" ${ARGN})

    foreach(_suffix IN ITEMS core video_core shader_recompiler)
        set(_target "${prefix}_${_suffix}")
        target_include_directories(${_target} PUBLIC
            "${core_dir}"
            "${NX_SHARED_DIR}")
        target_compile_definitions(${_target} PUBLIC ${core_define})
    endforeach()

    if(ARG_CREATE_ALIASES)
        add_library(core ALIAS ${prefix}_core)
        add_library(video_core ALIAS ${prefix}_video_core)
        add_library(shader_recompiler ALIAS ${prefix}_shader_recompiler)
    endif()
endfunction()
