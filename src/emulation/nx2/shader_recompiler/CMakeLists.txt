# SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
# SPDX-License-Identifier: GPL-3.0-or-later

# SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
# SPDX-License-Identifier: GPL-3.0-or-later

# SPDX-FileCopyrightText: 2018 yuzu Emulator Project
# SPDX-License-Identifier: GPL-2.0-or-later

include("${NX_SHARED_DIR}/NxEmulationSources.cmake")
include("${NX_SHARED_DIR}/shader_recompiler/sources.cmake")

nx_resolve_sources(_nx2_sr_sources "${CMAKE_CURRENT_SOURCE_DIR}" "${NX_SHARED_DIR}/shader_recompiler"
    ${NX_SHADER_RECOMPILER_BASE_SOURCES}
    frontend/ampere/lower_to_maxwell.h
    frontend/ampere/native_translate.h
    frontend/ampere/program_address_map.h
    frontend/ampere/program_capture.h
    frontend/ampere/program_override.h
    frontend/ampere/translate/control_flow.cpp
    frontend/ampere/translate/control_flow.h
    frontend/ampere/translate/native_translate.cpp
    frontend/ampere/translate/translator.cpp
    frontend/ampere/translate/translator.h
)
add_library(nx2_shader_recompiler STATIC ${_nx2_sr_sources})

if (ENABLE_OPENGL)
    nx_resolve_sources(_nx2_sr_opengl "${CMAKE_CURRENT_SOURCE_DIR}" "${NX_SHARED_DIR}/shader_recompiler" ${NX_SHADER_RECOMPILER_OPENGL_SOURCES})
    target_sources(nx2_shader_recompiler PRIVATE ${_nx2_sr_opengl})
endif()

target_link_libraries(nx2_shader_recompiler PUBLIC common fmt::fmt sirit::sirit)

if (ENABLE_RUST_AMP_SPIRV)
    if (TARGET eglantine_rs)
        target_link_libraries(nx2_shader_recompiler PUBLIC eglantine_rs)
        target_compile_definitions(nx2_shader_recompiler PUBLIC EGLANTINE_ENABLE_RUST_AMP_SPIRV=1)
    else()
        message(WARNING "ENABLE_RUST_AMP_SPIRV is ON, but target eglantine_rs is not defined")
    endif()
endif()

if (MSVC)
    target_compile_options(nx2_shader_recompiler PRIVATE
        /we4242 # 'identifier': conversion from 'type1' to 'type2', possible loss of data
        /we4254 # 'operator': conversion from 'type1:field_bits' to 'type2:field_bits', possible loss of data
        /we4800 # Implicit conversion from 'type' to bool. Possible information loss
    )
else()
    target_compile_options(nx2_shader_recompiler PRIVATE
        $<$<COMPILE_LANGUAGE:C,CXX>:-Wconversion>
        # Bracket depth determines maximum size of a fold expression in Clang since 9c9974c3ccb6.
        # And this in turns limits the size of a std::array.
        $<$<CXX_COMPILER_ID:Clang>:-fbracket-depth=1024>
        $<$<CXX_COMPILER_ID:AppleClang>:-fbracket-depth=1024>
    )
endif()

create_target_directory_groups(nx2_shader_recompiler)
