# SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
# SPDX-License-Identifier: GPL-3.0-or-later

set(NX_SHARED_DIR "${CMAKE_CURRENT_SOURCE_DIR}" CACHE INTERNAL "Shared NX emulation source root")

add_subdirectory(video_core/host_shaders)
add_subdirectory(video_core/gpu_logging)
