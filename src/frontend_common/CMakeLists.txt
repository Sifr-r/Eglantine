# SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
# SPDX-License-Identifier: GPL-3.0-or-later

# SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
# SPDX-License-Identifier: GPL-3.0-or-later

# SPDX-FileCopyrightText: 2023 yuzu Emulator Project
# SPDX-License-Identifier: GPL-2.0-or-later

function(add_frontend_common_variant target_name core_target)
    add_library(${target_name} STATIC
        config.cpp
        config.h
        content_manager.h
        firmware_manager.h
        firmware_manager.cpp
        game_list_discovery.h
        game_list_metadata.cpp
        game_list_metadata.h
        data_manager.h data_manager.cpp
        play_time_manager.cpp
        play_time_manager.h
        sentry_crash_reporter.cpp
        sentry_crash_reporter.h
        mod_manager.h mod_manager.cpp)

    if (ENABLE_UPDATE_CHECKER)
        target_link_libraries(${target_name} PRIVATE httplib::httplib)
        target_link_libraries(${target_name} PRIVATE nlohmann_json::nlohmann_json)
        target_sources(${target_name} PRIVATE
            update_checker.cpp
            update_checker.h
            update_installer.cpp
            update_installer.h)
        target_link_libraries(${target_name} PRIVATE OpenSSL::SSL OpenSSL::Crypto)
    endif()

    if (ENABLE_SENTRY)
        target_compile_definitions(${target_name} PRIVATE EGLANTINE_ENABLE_SENTRY=1)
        target_link_libraries(${target_name} PRIVATE sentry::sentry)
    endif()

    create_target_directory_groups(${target_name})
    target_link_libraries(${target_name}
        PUBLIC ${core_target} SimpleIni::SimpleIni frozen::frozen-headers
        PRIVATE common Boost::headers)
endfunction()

add_frontend_common_variant(nx1_frontend_common nx1_core)
add_library(frontend_common ALIAS nx1_frontend_common)
add_frontend_common_variant(nx2_frontend_common nx2_core)
