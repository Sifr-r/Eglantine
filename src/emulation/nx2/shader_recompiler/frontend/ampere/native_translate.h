// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <optional>
#include <span>
#include <string>
#include <vector>

#include "common/common_types.h"
#include "shader_recompiler/environment.h"
#include "shader_recompiler/frontend/ampere/instruction.h"
#include "shader_recompiler/frontend/ir/basic_block.h"
#include "shader_recompiler/frontend/ir/program.h"
#include "shader_recompiler/host_translate_info.h"
#include "shader_recompiler/object_pool.h"
#include "shader_recompiler/stage.h"

namespace Shader::Ampere {

struct NativeTranslateResult {
    std::optional<IR::Program> program;
    std::string fallback_reason;
    u32 fallback_offset{};
    u32 fallback_opcode{};
};

struct NativeIrFallbackEntry {
    Stage stage{};
    u32 opcode{};
    std::string reason;
    u64 count{};
};

void ResetNativeIrStats() noexcept;
[[nodiscard]] u64 NativeIrSuccessCount() noexcept;
[[nodiscard]] u64 NativeIrFallbackCount() noexcept;
[[nodiscard]] std::vector<NativeIrFallbackEntry> NativeIrFallbackHistogram();

/// Translates native 128-bit SM86 instructions directly into an optimized Shader::IR::Program.
/// Returns program = std::nullopt on unsupported opcodes or unstructured control flow.
[[nodiscard]] NativeTranslateResult TryTranslateProgram(ObjectPool<IR::Inst>& inst_pool,
                                                        ObjectPool<IR::Block>& block_pool,
                                                        Environment& env,
                                                        std::span<const Instruction> code,
                                                        const HostTranslateInfo& host_info);

} // namespace Shader::Ampere
