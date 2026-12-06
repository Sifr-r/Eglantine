# SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
# SPDX-License-Identifier: GPL-3.0-or-later

add_library(gpui_ipc STATIC
    gpui_embed_env.cpp
    gpui_embed_env.h
    gpui_pipe.cpp
    gpui_pipe.h
    gpui_wire.cpp
    gpui_wire.h
)

target_include_directories(gpui_ipc PUBLIC "${CMAKE_SOURCE_DIR}/src")
create_target_directory_groups(gpui_ipc)
