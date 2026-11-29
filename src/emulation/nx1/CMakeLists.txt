# SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
# SPDX-License-Identifier: GPL-3.0-or-later

add_subdirectory(shader_recompiler)
add_subdirectory(video_core)
add_subdirectory(core)

target_include_directories(nx1_core PUBLIC "${PROJECT_SOURCE_DIR}/src/emulation/nx1")
target_include_directories(nx1_video_core PUBLIC "${PROJECT_SOURCE_DIR}/src/emulation/nx1")
target_include_directories(nx1_shader_recompiler PUBLIC "${PROJECT_SOURCE_DIR}/src/emulation/nx1")
target_include_directories(gpu_logging PUBLIC "${PROJECT_SOURCE_DIR}/src/emulation/nx1")

target_compile_definitions(nx1_core PUBLIC EGLANTINE_CORE_NX1)
target_compile_definitions(nx1_video_core PUBLIC EGLANTINE_CORE_NX1)
target_compile_definitions(nx1_shader_recompiler PUBLIC EGLANTINE_CORE_NX1)
target_compile_definitions(gpu_logging PUBLIC EGLANTINE_CORE_NX1)

add_library(core ALIAS nx1_core)
add_library(video_core ALIAS nx1_video_core)
add_library(shader_recompiler ALIAS nx1_shader_recompiler)
