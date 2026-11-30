# SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
# SPDX-License-Identifier: GPL-3.0-or-later

# SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
# SPDX-License-Identifier: GPL-3.0-or-later

# SPDX-FileCopyrightText: 2018 yuzu Emulator Project
# SPDX-License-Identifier: GPL-2.0-or-later

include("${NX_SHARED_DIR}/NxEmulationSources.cmake")
include("${NX_SHARED_DIR}/core/sources.cmake")

nx_resolve_sources(_nx1_core_sources "${CMAKE_CURRENT_SOURCE_DIR}" "${NX_SHARED_DIR}/core" ${NX_CORE_BASE_SOURCES})
add_library(nx1_core STATIC ${_nx1_core_sources})

if (ENABLE_WIFI_SCAN)
    nx_resolve_source(_wifi_scanner "${CMAKE_CURRENT_SOURCE_DIR}" "${NX_SHARED_DIR}/core" internal_network/wifi_scanner.cpp)
    target_sources(nx1_core PRIVATE "${_wifi_scanner}")
    if (LINUX)
        target_link_libraries(nx1_core PRIVATE iw)
    endif()
else()
    nx_resolve_source(_wifi_scanner_dummy "${CMAKE_CURRENT_SOURCE_DIR}" "${NX_SHARED_DIR}/core" internal_network/wifi_scanner_dummy.cpp)
    target_sources(nx1_core PRIVATE "${_wifi_scanner_dummy}")
endif()

if (WIN32)
    target_compile_definitions(nx1_core PRIVATE _WIN32_WINNT=0x0A00 WINVER=0x0A00)

    if(TARGET iw)
        target_link_libraries(nx1_core PRIVATE iw)
        message(STATUS "Linking 'core' with iw on Linux.")
    endif()
endif()

if (MSVC)
    target_compile_options(nx1_core PRIVATE
        /we4242 # 'identifier': conversion from 'type1' to 'type2', possible loss of data
        /we4244 # 'conversion': conversion from 'type1' to 'type2', possible loss of data
        /we4245 # 'conversion': conversion from 'type1' to 'type2', signed/unsigned mismatch
        /we4254 # 'operator': conversion from 'type1:field_bits' to 'type2:field_bits', possible loss of data
        /we4800 # Implicit conversion from 'type' to bool. Possible information loss
    )
else()
    target_compile_options(nx1_core PRIVATE
        $<$<COMPILE_LANGUAGE:C,CXX>:-Wconversion>
        $<$<COMPILE_LANGUAGE:C,CXX>:-Wno-sign-conversion>
        $<$<COMPILE_LANGUAGE:C,CXX>:-Wno-cast-function-type>
        $<$<CXX_COMPILER_ID:Clang>:-fsized-deallocation>)
    # pre-clang19 will spam with "OH DID YOU MEAN THIS?" otherwise...
    if (CXX_CLANG AND CMAKE_CXX_COMPILER_VERSION VERSION_GREATER_EQUAL 20)
        target_compile_options(nx1_core PRIVATE $<$<COMPILE_LANGUAGE:C,CXX>:-Wno-cast-function-type-mismatch>)
    endif()
endif()

target_include_directories(nx1_core PRIVATE ${OPUS_INCLUDE_DIRS})
target_link_libraries(nx1_core PUBLIC common PRIVATE audio_core hid_core network nx1_video_core nx_tzdb tz)
if (MSVC)
    target_link_libraries(nx1_core PRIVATE getopt)
endif()

if (BOOST_NO_HEADERS)
    target_link_libraries(nx1_core PUBLIC Boost::container Boost::heap Boost::asio Boost::process Boost::crc)
else()
    target_link_libraries(nx1_core PUBLIC Boost::headers)
endif()

target_link_libraries(nx1_core PRIVATE
    OpenSSL::SSL
    fmt::fmt
    nlohmann_json::nlohmann_json
    RenderDoc::API
    ZLIB::ZLIB)

target_link_libraries(nx1_core PUBLIC httplib::httplib zstd::zstd)

if (ENABLE_WEB_SERVICE)
    target_compile_definitions(nx1_core PUBLIC ENABLE_WEB_SERVICE)
    target_link_libraries(nx1_core PUBLIC web_service)
endif()

if (HAS_NCE)
    enable_language(C ASM)
    set(CMAKE_ASM_FLAGS "${CFLAGS} -x assembler-with-cpp")

    nx_resolve_sources(_nx1_core_nce "${CMAKE_CURRENT_SOURCE_DIR}" "${NX_SHARED_DIR}/core" ${NX_CORE_NCE_SOURCES})
    target_sources(nx1_core PRIVATE ${_nx1_core_nce})
    target_link_libraries(nx1_core PRIVATE merry::oaknut)
endif()

if (ARCHITECTURE_x86_64 OR ARCHITECTURE_arm64 OR ARCHITECTURE_riscv64 OR ARCHITECTURE_loongarch64)
    nx_resolve_sources(_nx1_core_dynarmic "${CMAKE_CURRENT_SOURCE_DIR}" "${NX_SHARED_DIR}/core" ${NX_CORE_DYNARMIC_SOURCES})
    target_sources(nx1_core PRIVATE ${_nx1_core_dynarmic})
    target_link_libraries(nx1_core PRIVATE dynarmic::dynarmic)
endif()

if (TARGET OpenSSL::SSL)
    nx_resolve_source(_ssl_backend "${CMAKE_CURRENT_SOURCE_DIR}" "${NX_SHARED_DIR}/core" hle/service/ssl/ssl_backend_openssl.cpp)
    target_sources(nx1_core PRIVATE "${_ssl_backend}")
    target_link_libraries(nx1_core PRIVATE OpenSSL::SSL OpenSSL::Crypto)
else()
    nx_resolve_source(_ssl_backend "${CMAKE_CURRENT_SOURCE_DIR}" "${NX_SHARED_DIR}/core" hle/service/ssl/ssl_backend_none.cpp)
    target_sources(nx1_core PRIVATE "${_ssl_backend}")
endif()

if (ENABLE_LTO AND CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang" AND NOT MSVC)
    # Fibers can migrate between host threads; keep kernel TLS lookups outside LTO callers.
    nx_resolve_source(_kernel_cpp "${CMAKE_CURRENT_SOURCE_DIR}" "${NX_SHARED_DIR}/core" hle/kernel/kernel.cpp)
    set_source_files_properties("${_kernel_cpp}" PROPERTIES COMPILE_OPTIONS -fno-lto)
endif()

create_target_directory_groups(nx1_core)
