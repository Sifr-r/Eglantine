# SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
# SPDX-License-Identifier: GPL-3.0-or-later

add_executable(eden-dolphin
    "${CMAKE_CURRENT_LIST_DIR}/config_bootstrap.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/config_bootstrap.h"
    "${CMAKE_CURRENT_LIST_DIR}/gpui_protocol.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/gpui_protocol.h"
    "${CMAKE_CURRENT_LIST_DIR}/main.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/platform_window.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/platform_window.h"
)

target_include_directories(eden-dolphin PRIVATE "${CMAKE_CURRENT_LIST_DIR}")

target_compile_features(eden-dolphin PRIVATE cxx_std_23)

target_link_libraries(eden-dolphin PRIVATE
    core
    uicommon
)

if(WIN32)
    target_link_libraries(eden-dolphin PRIVATE dwmapi.lib)
    target_compile_definitions(eden-dolphin PRIVATE
        WIN32_LEAN_AND_MEAN
        NOMINMAX
        UNICODE
        _UNICODE
        _CRT_SECURE_NO_WARNINGS
    )
endif()

if(X11_FOUND)
    target_link_libraries(eden-dolphin PRIVATE PkgConfig::X11)
endif()

if(APPLE)
    target_link_libraries(eden-dolphin PRIVATE
        ${APPKIT_LIBRARY}
        ${COREFOUNDATION_LIBRARY}
        ${IOK_LIBRARY}
    )
endif()

set_target_properties(eden-dolphin PROPERTIES
    OUTPUT_NAME "eden-dolphin"
    RUNTIME_OUTPUT_DIRECTORY "${EGLANTINE_BIN_DIR}"
    RUNTIME_OUTPUT_DIRECTORY_RELEASE "${EGLANTINE_BIN_DIR}"
    RUNTIME_OUTPUT_DIRECTORY_DEBUG "${EGLANTINE_BIN_DIR}"
    RUNTIME_OUTPUT_DIRECTORY_RELWITHDEBINFO "${EGLANTINE_BIN_DIR}"
    RUNTIME_OUTPUT_DIRECTORY_MINSIZEREL "${EGLANTINE_BIN_DIR}"
)

if(WIN32 AND MSVC)
    set_target_properties(eden-dolphin PROPERTIES
        LINK_FLAGS_RELEASE "/SUBSYSTEM:WINDOWS /ENTRY:wmainCRTStartup"
        LINK_FLAGS_RELWITHDEBINFO "/SUBSYSTEM:WINDOWS /ENTRY:wmainCRTStartup"
    )
endif()

add_custom_command(TARGET eden-dolphin POST_BUILD
    COMMAND "${CMAKE_COMMAND}" -E copy_directory
        "${EGLANTINE_DOLPHIN_SOURCE_DIR}/Data/Sys"
        "${EGLANTINE_BIN_DIR}/Sys"
    COMMAND "${CMAKE_COMMAND}" -E make_directory
        "${EGLANTINE_BIN_DIR}/licenses/dolphin"
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different
        "${EGLANTINE_DOLPHIN_SOURCE_DIR}/COPYING"
        "${EGLANTINE_BIN_DIR}/licenses/dolphin/COPYING"
    VERBATIM
)
