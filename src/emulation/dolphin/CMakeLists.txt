# SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
# SPDX-License-Identifier: GPL-3.0-or-later

add_library(eglantine-core-dolphin SHARED
    "${CMAKE_CURRENT_LIST_DIR}/config_bootstrap.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/config_bootstrap.h"
    "${CMAKE_CURRENT_LIST_DIR}/gpui_protocol.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/gpui_protocol.h"
    "${CMAKE_CURRENT_LIST_DIR}/../../gpui_ipc/gpui_embed_env.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/../../gpui_ipc/gpui_embed_env.h"
    "${CMAKE_CURRENT_LIST_DIR}/../../gpui_ipc/gpui_pipe.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/../../gpui_ipc/gpui_pipe.h"
    "${CMAKE_CURRENT_LIST_DIR}/../../gpui_ipc/gpui_wire.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/../../gpui_ipc/gpui_wire.h"
    "${CMAKE_CURRENT_LIST_DIR}/main.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/platform_window.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/platform_window.h"
)

target_include_directories(eglantine-core-dolphin PRIVATE
    "${CMAKE_CURRENT_LIST_DIR}"
    "${CMAKE_CURRENT_LIST_DIR}/../.."
)

target_compile_features(eglantine-core-dolphin PRIVATE cxx_std_23)

target_link_libraries(eglantine-core-dolphin PRIVATE
    core
    uicommon
)

if(WIN32)
    target_link_libraries(eglantine-core-dolphin PRIVATE dwmapi.lib)
    target_compile_definitions(eglantine-core-dolphin PRIVATE
        WIN32_LEAN_AND_MEAN
        NOMINMAX
        UNICODE
        _UNICODE
        _CRT_SECURE_NO_WARNINGS
    )
endif()

if(X11_FOUND)
    target_link_libraries(eglantine-core-dolphin PRIVATE PkgConfig::X11)
endif()

if(APPLE)
    target_link_libraries(eglantine-core-dolphin PRIVATE
        ${APPKIT_LIBRARY}
        ${COREFOUNDATION_LIBRARY}
        ${IOK_LIBRARY}
    )
endif()

set_target_properties(eglantine-core-dolphin PROPERTIES
    PREFIX ""
    OUTPUT_NAME "eglantine_dolphin"
    RUNTIME_OUTPUT_DIRECTORY "${EGLANTINE_BIN_DIR}/cores"
    RUNTIME_OUTPUT_DIRECTORY_RELEASE "${EGLANTINE_BIN_DIR}/cores"
    RUNTIME_OUTPUT_DIRECTORY_DEBUG "${EGLANTINE_BIN_DIR}/cores"
    RUNTIME_OUTPUT_DIRECTORY_RELWITHDEBINFO "${EGLANTINE_BIN_DIR}/cores"
    RUNTIME_OUTPUT_DIRECTORY_MINSIZEREL "${EGLANTINE_BIN_DIR}/cores"
    LIBRARY_OUTPUT_DIRECTORY "${EGLANTINE_BIN_DIR}/cores"
    LIBRARY_OUTPUT_DIRECTORY_RELEASE "${EGLANTINE_BIN_DIR}/cores"
    LIBRARY_OUTPUT_DIRECTORY_DEBUG "${EGLANTINE_BIN_DIR}/cores"
    LIBRARY_OUTPUT_DIRECTORY_RELWITHDEBINFO "${EGLANTINE_BIN_DIR}/cores"
    LIBRARY_OUTPUT_DIRECTORY_MINSIZEREL "${EGLANTINE_BIN_DIR}/cores"
    ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib/cores"
    ARCHIVE_OUTPUT_DIRECTORY_RELEASE "${CMAKE_BINARY_DIR}/lib/cores"
    ARCHIVE_OUTPUT_DIRECTORY_DEBUG "${CMAKE_BINARY_DIR}/lib/cores"
    ARCHIVE_OUTPUT_DIRECTORY_RELWITHDEBINFO "${CMAKE_BINARY_DIR}/lib/cores"
    ARCHIVE_OUTPUT_DIRECTORY_MINSIZEREL "${CMAKE_BINARY_DIR}/lib/cores"
)

add_custom_command(TARGET eglantine-core-dolphin POST_BUILD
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
