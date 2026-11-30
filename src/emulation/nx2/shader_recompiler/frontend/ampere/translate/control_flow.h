// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <span>
#include <string>

#include "common/common_types.h"
#include "shader_recompiler/environment.h"
#include "shader_recompiler/frontend/ampere/lower_to_maxwell.h"
#include "shader_recompiler/frontend/ir/abstract_syntax_list.h"
#include "shader_recompiler/frontend/ir/basic_block.h"
#include "shader_recompiler/object_pool.h"
#include "shader_recompiler/stage.h"

namespace Shader::Ampere::Translate {

struct ControlFlowResult {
    bool ok{false};
    IR::AbstractSyntaxList syntax_list;
    std::string fallback_reason;
    u32 fallback_offset{};
    u32 fallback_opcode{};
};

/// Builds a structured Shader::IR::AbstractSyntaxList directly from native 128-bit SM86
/// instructions, translating basic blocks via AmpereTranslator.
[[nodiscard]] ControlFlowResult BuildNativeSyntaxList(ObjectPool<IR::Inst>& inst_pool,
                                                        ObjectPool<IR::Block>& block_pool,
                                                        Environment& env, Stage stage,
                                                        std::span<const Instruction> code);

} // namespace Shader::Ampere::Translate
