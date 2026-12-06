# SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
# SPDX-License-Identifier: GPL-3.0-or-later

# SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
# SPDX-License-Identifier: GPL-3.0-or-later

# SPDX-FileCopyrightText: 2018 yuzu Emulator Project
# SPDX-License-Identifier: GPL-2.0-or-later

include("${NX_SHARED_DIR}/NxEmulationSources.cmake")

nx_add_shader_recompiler_library(nx2_shader_recompiler "${CMAKE_CURRENT_SOURCE_DIR}"
    RUST_AMP_SPIRV
    EXTRA_SOURCES
        frontend/ampere/instruction.h
        frontend/ampere/lower_to_maxwell.h
        frontend/ampere/native_translate.h
        frontend/ampere/program_address_map.h
        frontend/ampere/program_capture.h
        frontend/ampere/program_override.h
        frontend/ampere/translate/control_flow.cpp
        frontend/ampere/translate/control_flow.h
        frontend/ampere/translate/native_translate.cpp
        frontend/ampere/translate/translate_alu_float.cpp
        frontend/ampere/translate/translate_alu_int.cpp
        frontend/ampere/translate/translate_graphics.cpp
        frontend/ampere/translate/translate_mem_tensor.cpp
        frontend/ampere/translate/translate_texture.cpp
        frontend/ampere/translate/translate_warp_pred.cpp
        frontend/ampere/translate/translator.cpp
        frontend/ampere/translate/translator.h
)
