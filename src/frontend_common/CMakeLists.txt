# SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
# SPDX-License-Identifier: GPL-3.0-or-later

# SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
# SPDX-License-Identifier: GPL-3.0-or-later

# SPDX-FileCopyrightText: 2023 yuzu Emulator Project
# SPDX-License-Identifier: GPL-2.0-or-later

add_library(frontend_common_base STATIC
    config.cpp
    config.h
    game_list_discovery.h
    sentry_crash_reporter.cpp
    sentry_crash_reporter.h)

if (ENABLE_UPDATE_CHECKER)
    target_link_libraries(frontend_common_base PRIVATE httplib::httplib nlohmann_json::nlohmann_json)
    target_sources(frontend_common_base PRIVATE
        update_checker.cpp
        update_checker.h
        update_installer.cpp
        update_installer.h)
    target_link_libraries(frontend_common_base PRIVATE OpenSSL::SSL OpenSSL::Crypto)
endif()

if (ENABLE_SENTRY)
    target_compile_definitions(frontend_common_base PRIVATE EGLANTINE_ENABLE_SENTRY=1)
    target_link_libraries(frontend_common_base PRIVATE sentry::sentry)
endif()

create_target_directory_groups(frontend_common_base)
target_link_libraries(frontend_common_base
    PUBLIC SimpleIni::SimpleIni frozen::frozen-headers
    PRIVATE common Boost::headers)

function(add_frontend_common_variant target_name core_target)
    add_library(${target_name} STATIC
        content_manager.h
        firmware_manager.h
        firmware_manager.cpp
        game_list_metadata.cpp
        game_list_metadata.h
        play_time_manager.cpp
        play_time_manager.h)

    create_target_directory_groups(${target_name})
    target_link_libraries(${target_name}
        PUBLIC frontend_common_base ${core_target}
        PRIVATE common Boost::headers)
endfunction()

add_frontend_common_variant(nx1_frontend_common nx1_core)
add_library(frontend_common ALIAS nx1_frontend_common)
add_frontend_common_variant(nx2_frontend_common nx2_core)
