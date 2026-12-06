// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <span>

#include "shader_recompiler/frontend/ampere/instruction.h"

namespace VideoCommon {

inline constexpr u64 MKW_ZERO_DEPTH_FALLBACK_KEY = 0x5a4f3726590efb17ULL;
inline constexpr size_t MKW_ZERO_DEPTH_FALLBACK_SIZE = 0x3b0;
inline constexpr size_t MKW_ZERO_DEPTH_FALLBACK_INSN_INDEX =
    0x2d0 / sizeof(Shader::Ampere::Instruction);

// Workaround for a missing ground-height map in this exact shader. The original wave
// amplitudes and water exclusion mask still control the resulting displacement.
inline bool ShouldApplyMkwZeroDepthFallback(std::span<const Shader::Ampere::Instruction> source) {
    return source.size_bytes() == MKW_ZERO_DEPTH_FALLBACK_SIZE &&
           Shader::Ampere::NativeProgramKey(source) == MKW_ZERO_DEPTH_FALLBACK_KEY;
}

} // namespace VideoCommon
