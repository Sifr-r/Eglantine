// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <array>
#include <span>

#include "common/common_types.h"

namespace Shader::Ampere {

struct Instruction {
    std::array<u32, 4> words;

    constexpr u32 Bits(u32 offset, u32 count) const noexcept {
        u64 bits = words[offset / 32];
        if (offset / 32 + 1 < words.size()) {
            bits |= u64{words[offset / 32 + 1]} << 32;
        }
        return static_cast<u32>((bits >> (offset % 32)) & ((u64{1} << count) - 1));
    }
};
static_assert(sizeof(Instruction) == 16);

namespace detail {

inline constexpr s64 DecodeBranchRelative(const Instruction& insn,
                                        bool mask_low_two_bits = false) noexcept {
    const u32 low = mask_low_two_bits ? (insn.words[1] & ~3U) : insn.words[1];
    const u64 raw = low | (u64{insn.words[2] & 0x3ffff} << 32);
    return static_cast<s64>(raw << 14) >> 14;
}

} // namespace detail

inline constexpr u64 NativeProgramKey(std::span<const Instruction> source) noexcept {
    u64 hash = 14695981039346656037ULL;
    for (const auto& instruction : source) {
        for (u32 word : instruction.words) {
            for (u32 byte = 0; byte < 4; ++byte) {
                hash = (hash ^ ((word >> (byte * 8)) & 255)) * 1099511628211ULL;
            }
        }
    }
    return hash;
}

} // namespace Shader::Ampere
