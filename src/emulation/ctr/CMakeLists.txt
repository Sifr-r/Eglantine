# SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
# SPDX-License-Identifier: GPL-3.0-or-later

add_library(ctr_core STATIC
    arm11_cpu.cpp
    arm11_cpu.h
    core_timing.cpp
    core_timing.h
    emulator.cpp
    emulator.h
    error.h
    kernel.cpp
    kernel.h
    loader.cpp
    loader.h
    memory.cpp
    memory.h
    services.cpp
    services.h
    types.h
    video.cpp
    video.h
)

target_include_directories(ctr_core PUBLIC "${CMAKE_SOURCE_DIR}/src")
target_link_libraries(ctr_core PUBLIC dynarmic::dynarmic handheld_common)
create_target_directory_groups(ctr_core)
