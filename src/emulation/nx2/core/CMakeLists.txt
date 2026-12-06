# SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
# SPDX-License-Identifier: GPL-3.0-or-later

# SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
# SPDX-License-Identifier: GPL-3.0-or-later

# SPDX-FileCopyrightText: 2018 yuzu Emulator Project
# SPDX-License-Identifier: GPL-2.0-or-later

include("${NX_SHARED_DIR}/NxEmulationSources.cmake")

nx_add_core_library(nx2_core "${CMAKE_CURRENT_SOURCE_DIR}"
    AUDIO_CORE_TARGET nx2_audio_core
    HID_CORE_TARGET nx2_hid_core
    VIDEO_CORE_TARGET nx2_video_core
    EXTRA_SOURCES
        nx2_session_state.cpp
        nx2_session_state.h
        debugger/nx2_debug_server.cpp
        debugger/nx2_debug_server.h
        debugger/nx2_debug_tools.cpp
        debugger/nx2_debug_tools.h
        hle/service/am/service/graphics_scaling_parameters_functions.h
        hle/service/am/service/performance_functions.h
        hle/service/audio/nx2_audio_device_manager.h
        hle/service/audio/nx2_audio_devmgr_policy.h
        hle/service/audio/nx2_hwacod.h
        hle/service/audio/nx2_audio_user_client.h
        hle/service/nvdrv/devices/nx2_stub_device.h
        hle/service/nx2_streamplay.h
        hle/service/nx2_stub_interface.h
        hle/service/nx2_gsv.h
        hle/service/nx2_gsv/chat_camera_session.cpp
        hle/service/nx2_gsv/chat_camera_session.h
        hle/service/nx2_gsv/common.h
        hle/service/nx2_gsv/gpu_session.cpp
        hle/service/nx2_gsv/gpu_session.h
        hle/service/nx2_gsv/graphics_system_session.cpp
        hle/service/nx2_gsv/graphics_system_session.h
        hle/service/nx2_gsv/syncpt_session.cpp
        hle/service/nx2_gsv/syncpt_session.h
        hle/service/nx2_gsv/vi2_session.cpp
        hle/service/nx2_gsv/vi2_session.h
        hle/service/nx2_gsv/video_session.cpp
        hle/service/nx2_gsv/video_session.h
        hle/service/nx2_frame_interval.h
        hle/service/nx2_oot_time.h
        hle/service/nx2_vi2_display.h
        loader/nx2_starfox_pacing.h
)
