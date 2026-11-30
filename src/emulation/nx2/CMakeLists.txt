# SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
# SPDX-License-Identifier: GPL-3.0-or-later

add_subdirectory(shader_recompiler)
add_subdirectory(video_core)
add_subdirectory(core)

target_include_directories(nx2_core PUBLIC
    "${PROJECT_SOURCE_DIR}/src/emulation/nx2"
    "${PROJECT_SOURCE_DIR}/src/emulation/nx_shared")
target_include_directories(nx2_video_core PUBLIC
    "${PROJECT_SOURCE_DIR}/src/emulation/nx2"
    "${PROJECT_SOURCE_DIR}/src/emulation/nx_shared")
target_include_directories(nx2_shader_recompiler PUBLIC
    "${PROJECT_SOURCE_DIR}/src/emulation/nx2"
    "${PROJECT_SOURCE_DIR}/src/emulation/nx_shared")

target_compile_definitions(nx2_core PUBLIC EGLANTINE_CORE_NX2)
target_compile_definitions(nx2_video_core PUBLIC EGLANTINE_CORE_NX2)
target_compile_definitions(nx2_shader_recompiler PUBLIC EGLANTINE_CORE_NX2)
