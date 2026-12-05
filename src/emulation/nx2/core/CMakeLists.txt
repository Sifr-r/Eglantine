# SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
# SPDX-License-Identifier: GPL-3.0-or-later

# SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
# SPDX-License-Identifier: GPL-3.0-or-later

# SPDX-FileCopyrightText: 2018 yuzu Emulator Project
# SPDX-License-Identifier: GPL-2.0-or-later

include("${NX_SHARED_DIR}/NxEmulationSources.cmake")
include("${NX_SHARED_DIR}/core/sources.cmake")

nx_resolve_sources(_nx2_core_sources "${CMAKE_CURRENT_SOURCE_DIR}" "${NX_SHARED_DIR}/core"
    ${NX_CORE_BASE_SOURCES}
    nx2_session_state.cpp
    nx2_session_state.h
    debugger/nx2_debug_server.cpp
    debugger/nx2_debug_server.h
    debugger/nx2_debug_tools.cpp
    debugger/nx2_debug_tools.h
    hle/service/am/service/graphics_scaling_parameters_functions.h
    hle/service/am/service/performance_functions.h
    hle/service/audio/nx2_audio_device_manager.h
    hle/service/audio/nx2_audio_devmgr_policy.h
    hle/service/audio/nx2_hwacod.h
    hle/service/audio/nx2_audio_user_client.h
    hle/service/nvdrv/devices/nx2_stub_device.h
    hle/service/nx2_streamplay.h
    hle/service/nx2_stub_interface.h
    hle/service/nx2_gsv.h
    hle/service/nx2_gsv/chat_camera_session.cpp
    hle/service/nx2_gsv/chat_camera_session.h
    hle/service/nx2_gsv/common.h
    hle/service/nx2_gsv/gpu_session.cpp
    hle/service/nx2_gsv/gpu_session.h
    hle/service/nx2_gsv/graphics_system_session.cpp
    hle/service/nx2_gsv/graphics_system_session.h
    hle/service/nx2_gsv/syncpt_session.cpp
    hle/service/nx2_gsv/syncpt_session.h
    hle/service/nx2_gsv/vi2_session.cpp
    hle/service/nx2_gsv/vi2_session.h
    hle/service/nx2_gsv/video_session.cpp
    hle/service/nx2_gsv/video_session.h
    hle/service/nx2_frame_interval.h
    hle/service/nx2_oot_time.h
    hle/service/nx2_vi2_display.h
    loader/nx2_starfox_pacing.h
)
add_library(nx2_core STATIC ${_nx2_core_sources})

if (ENABLE_WIFI_SCAN)
    nx_resolve_source(_wifi_scanner "${CMAKE_CURRENT_SOURCE_DIR}" "${NX_SHARED_DIR}/core" internal_network/wifi_scanner.cpp)
    target_sources(nx2_core PRIVATE "${_wifi_scanner}")
    if (LINUX)
        target_link_libraries(nx2_core PRIVATE iw)
    endif()
else()
    nx_resolve_source(_wifi_scanner_dummy "${CMAKE_CURRENT_SOURCE_DIR}" "${NX_SHARED_DIR}/core" internal_network/wifi_scanner_dummy.cpp)
    target_sources(nx2_core PRIVATE "${_wifi_scanner_dummy}")
endif()

if (WIN32)
    target_compile_definitions(nx2_core PRIVATE _WIN32_WINNT=0x0A00 WINVER=0x0A00)

    if(TARGET iw)
        target_link_libraries(nx2_core PRIVATE iw)
        message(STATUS "Linking 'core' with iw on Linux.")
    endif()
endif()

if (MSVC)
    target_compile_options(nx2_core PRIVATE
        /we4242 # 'identifier': conversion from 'type1' to 'type2', possible loss of data
        /we4244 # 'conversion': conversion from 'type1' to 'type2', possible loss of data
        /we4245 # 'conversion': conversion from 'type1' to 'type2', signed/unsigned mismatch
        /we4254 # 'operator': conversion from 'type1:field_bits' to 'type2:field_bits', possible loss of data
        /we4800 # Implicit conversion from 'type' to bool. Possible information loss
    )
else()
    target_compile_options(nx2_core PRIVATE
        $<$<COMPILE_LANGUAGE:C,CXX>:-Wconversion>
        $<$<COMPILE_LANGUAGE:C,CXX>:-Wno-sign-conversion>
        $<$<COMPILE_LANGUAGE:C,CXX>:-Wno-cast-function-type>
        $<$<CXX_COMPILER_ID:Clang>:-fsized-deallocation>)
    # pre-clang19 will spam with "OH DID YOU MEAN THIS?" otherwise...
    if (CXX_CLANG AND CMAKE_CXX_COMPILER_VERSION VERSION_GREATER_EQUAL 20)
        target_compile_options(nx2_core PRIVATE $<$<COMPILE_LANGUAGE:C,CXX>:-Wno-cast-function-type-mismatch>)
    endif()
endif()

target_include_directories(nx2_core PRIVATE ${OPUS_INCLUDE_DIRS})
target_link_libraries(nx2_core PUBLIC common PRIVATE nx2_audio_core nx2_hid_core network nx2_video_core nx_tzdb tz)
if (MSVC)
    target_link_libraries(nx2_core PRIVATE getopt)
endif()

if (BOOST_NO_HEADERS)
    target_link_libraries(nx2_core PUBLIC Boost::container Boost::heap Boost::asio Boost::process Boost::crc)
else()
    target_link_libraries(nx2_core PUBLIC Boost::headers)
endif()

target_link_libraries(nx2_core PRIVATE
    OpenSSL::SSL
    fmt::fmt
    nlohmann_json::nlohmann_json
    RenderDoc::API
    ZLIB::ZLIB)

target_link_libraries(nx2_core PUBLIC httplib::httplib zstd::zstd)

if (ENABLE_WEB_SERVICE)
    target_compile_definitions(nx2_core PUBLIC ENABLE_WEB_SERVICE)
    target_link_libraries(nx2_core PUBLIC web_service)
endif()

if (HAS_NCE)
    enable_language(C ASM)
    set(CMAKE_ASM_FLAGS "${CFLAGS} -x assembler-with-cpp")

    nx_resolve_sources(_nx2_core_nce "${CMAKE_CURRENT_SOURCE_DIR}" "${NX_SHARED_DIR}/core" ${NX_CORE_NCE_SOURCES})
    target_sources(nx2_core PRIVATE ${_nx2_core_nce})
    target_link_libraries(nx2_core PRIVATE merry::oaknut)
endif()

if (ARCHITECTURE_x86_64 OR ARCHITECTURE_arm64 OR ARCHITECTURE_riscv64 OR ARCHITECTURE_loongarch64)
    nx_resolve_sources(_nx2_core_dynarmic "${CMAKE_CURRENT_SOURCE_DIR}" "${NX_SHARED_DIR}/core" ${NX_CORE_DYNARMIC_SOURCES})
    target_sources(nx2_core PRIVATE ${_nx2_core_dynarmic})
    target_link_libraries(nx2_core PRIVATE dynarmic::dynarmic)
endif()

if (TARGET OpenSSL::SSL)
    nx_resolve_source(_ssl_backend "${CMAKE_CURRENT_SOURCE_DIR}" "${NX_SHARED_DIR}/core" hle/service/ssl/ssl_backend_openssl.cpp)
    target_sources(nx2_core PRIVATE "${_ssl_backend}")
    target_link_libraries(nx2_core PRIVATE OpenSSL::SSL OpenSSL::Crypto)
else()
    nx_resolve_source(_ssl_backend "${CMAKE_CURRENT_SOURCE_DIR}" "${NX_SHARED_DIR}/core" hle/service/ssl/ssl_backend_none.cpp)
    target_sources(nx2_core PRIVATE "${_ssl_backend}")
endif()

if (ENABLE_LTO AND CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang" AND NOT MSVC)
    # Fibers can migrate between host threads; keep kernel TLS lookups outside LTO callers.
    nx_resolve_source(_kernel_cpp "${CMAKE_CURRENT_SOURCE_DIR}" "${NX_SHARED_DIR}/core" hle/kernel/kernel.cpp)
    set_source_files_properties("${_kernel_cpp}" PROPERTIES COMPILE_OPTIONS -fno-lto)
endif()

create_target_directory_groups(nx2_core)
