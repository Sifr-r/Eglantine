# SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
# SPDX-License-Identifier: GPL-3.0-or-later

# SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
# SPDX-License-Identifier: GPL-3.0-or-later

# SPDX-FileCopyrightText: 2018 yuzu Emulator Project
# SPDX-License-Identifier: GPL-2.0-or-later

include("${NX_SHARED_DIR}/NxEmulationSources.cmake")

nx_add_video_core_library(nx2_video_core "${CMAKE_CURRENT_SOURCE_DIR}"
    CORE_TARGET nx2_core
    SHADER_RECOMPILER_TARGET nx2_shader_recompiler
    GPU_LOGGING_TARGET nx2_gpu_logging
    EXTRA_SOURCES
        host1x/nx2_video_decoder.cpp
        host1x/nx2_video_decoder.h
        renderer_vulkan/graphics_pipeline_retention.h
        macro_turing.h
        gpu_split.cpp
        gpu_split.h
        native_qmd.h
        native_query_trace.h
        nx2.h
        nx2_debug_control.cpp
        nx2_debug_control.h
        nx2_diag.h
        nx2_gpu_latency.h
        nx2_profile.h
        nx2_spikes.cpp
        nx2_spikes.h
        nx2_timeline.cpp
        nx2_timeline.h
        nx2_perf.cpp
        nx2_perf.h
        ocarina_upscale.h
        shader_warm/shader_archives.cpp
        shader_warm/shader_archives.h
        shader_warm/shader_warm_builder.cpp
        shader_warm/shader_warm_builder.h
        shader_warm/warm_records.cpp
        shader_warm/warm_records.h
)
