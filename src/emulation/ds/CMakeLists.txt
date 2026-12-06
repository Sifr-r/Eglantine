# SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
# SPDX-License-Identifier: GPL-3.0-or-later

add_library(ds_core STATIC
    arm_cpu.cpp
    arm_cpu.h
    cartridge.cpp
    cartridge.h
    dma_timers.cpp
    dma_timers.h
    emulator.cpp
    emulator.h
    error.h
    ipc.cpp
    ipc.h
    memory.cpp
    memory.h
    ppu.cpp
    ppu.h
    timing.cpp
    timing.h
    types.h
)

target_include_directories(ds_core PUBLIC "${CMAKE_SOURCE_DIR}/src")
target_link_libraries(ds_core PUBLIC dynarmic::dynarmic handheld_common)
create_target_directory_groups(ds_core)
