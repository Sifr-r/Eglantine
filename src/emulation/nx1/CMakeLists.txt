# SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
# SPDX-License-Identifier: GPL-3.0-or-later

add_subdirectory(shader_recompiler)
add_subdirectory(video_core)
add_subdirectory(core)

include("${NX_SHARED_DIR}/NxEmulationSources.cmake")
nx_finalize_core_suite(nx1 "${CMAKE_CURRENT_SOURCE_DIR}" EGLANTINE_CORE_NX1 CREATE_ALIASES)
