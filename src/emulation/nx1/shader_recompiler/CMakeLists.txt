# SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
# SPDX-License-Identifier: GPL-3.0-or-later

# SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
# SPDX-License-Identifier: GPL-3.0-or-later

# SPDX-FileCopyrightText: 2018 yuzu Emulator Project
# SPDX-License-Identifier: GPL-2.0-or-later

include("${NX_SHARED_DIR}/NxEmulationSources.cmake")
include("${NX_SHARED_DIR}/shader_recompiler/sources.cmake")

nx_resolve_sources(_nx1_sr_sources "${CMAKE_CURRENT_SOURCE_DIR}" "${NX_SHARED_DIR}/shader_recompiler" ${NX_SHADER_RECOMPILER_BASE_SOURCES})
add_library(nx1_shader_recompiler STATIC ${_nx1_sr_sources})

if (ENABLE_OPENGL)
    nx_resolve_sources(_nx1_sr_opengl "${CMAKE_CURRENT_SOURCE_DIR}" "${NX_SHARED_DIR}/shader_recompiler" ${NX_SHADER_RECOMPILER_OPENGL_SOURCES})
    target_sources(nx1_shader_recompiler PRIVATE ${_nx1_sr_opengl})
endif()

target_link_libraries(nx1_shader_recompiler PUBLIC common fmt::fmt sirit::sirit)

if (MSVC)
    target_compile_options(nx1_shader_recompiler PRIVATE
        /we4242 # 'identifier': conversion from 'type1' to 'type2', possible loss of data
        /we4254 # 'operator': conversion from 'type1:field_bits' to 'type2:field_bits', possible loss of data
        /we4800 # Implicit conversion from 'type' to bool. Possible information loss
    )
else()
    target_compile_options(nx1_shader_recompiler PRIVATE
        $<$<COMPILE_LANGUAGE:C,CXX>:-Wconversion>
        # Bracket depth determines maximum size of a fold expression in Clang since 9c9974c3ccb6.
        # And this in turns limits the size of a std::array.
        $<$<CXX_COMPILER_ID:Clang>:-fbracket-depth=1024>
        $<$<CXX_COMPILER_ID:AppleClang>:-fbracket-depth=1024>
    )
endif()

create_target_directory_groups(nx1_shader_recompiler)
