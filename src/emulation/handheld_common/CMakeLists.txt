# SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
# SPDX-License-Identifier: GPL-3.0-or-later

add_library(handheld_common STATIC
    event_scheduler.cpp
    event_scheduler.h
    types.h
)

target_include_directories(handheld_common PUBLIC "${CMAKE_SOURCE_DIR}/src")
create_target_directory_groups(handheld_common)
