# SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
# SPDX-License-Identifier: GPL-3.0-or-later

# SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
# SPDX-License-Identifier: GPL-3.0-or-later

# SPDX-FileCopyrightText: 2018 yuzu Emulator Project
# SPDX-License-Identifier: GPL-2.0-or-later

include("${NX_SHARED_DIR}/NxEmulationSources.cmake")

nx_add_video_core_library(nx1_video_core "${CMAKE_CURRENT_SOURCE_DIR}"
    CORE_TARGET nx1_core
    SHADER_RECOMPILER_TARGET nx1_shader_recompiler
    GPU_LOGGING_TARGET gpu_logging
)
