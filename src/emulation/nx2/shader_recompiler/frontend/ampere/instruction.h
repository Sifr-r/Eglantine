// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <array>

#include "common/common_types.h"

namespace Shader::Ampere {

struct Instruction {
    std::array<u32, 4> words;

    u32 Bits(u32 offset, u32 count) const {
        u64 bits = words[offset / 32];
        if (offset / 32 + 1 < words.size()) {
            bits |= u64{words[offset / 32 + 1]} << 32;
        }
        return static_cast<u32>((bits >> (offset % 32)) & ((u64{1} << count) - 1));
    }
};
static_assert(sizeof(Instruction) == 16);

namespace detail {

inline s64 DecodeBranchRelative(const Instruction& insn, bool mask_low_two_bits = false) {
    const u32 low = mask_low_two_bits ? (insn.words[1] & ~3U) : insn.words[1];
    const u64 raw = low | (u64{insn.words[2] & 0x3ffff} << 32);
    return static_cast<s64>(raw << 14) >> 14;
}

} // namespace detail

} // namespace Shader::Ampere
