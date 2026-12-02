// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma GCC diagnostic ignored "-Wshadow"
// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later
// Encoding reference: Mesa NAK sm70_encode.rs (MIT), Copyright 2022 Collabora, Ltd.
#pragma once

#include "shader_recompiler/frontend/ampere/lower_context.h"
#include "shader_recompiler/frontend/ampere/lower_control_flow.h"
#include "shader_recompiler/frontend/ampere/lower_float.h"
#include "shader_recompiler/frontend/ampere/lower_integer.h"
#include "shader_recompiler/frontend/ampere/lower_memory_tensor.h"
#include "shader_recompiler/frontend/ampere/lower_predicate_warp.h"
#include "shader_recompiler/frontend/ampere/lower_texture.h"

namespace Shader::Ampere {

namespace detail {

constexpr std::array<u8, 4096> BuildSimpleOperandMaskTable() {
    struct Entry {
        u16 op;
        u8 mask;
    };
    std::array<u8, 4096> table{};
    constexpr Entry entries[]{
        // Bit 16 only
        {0x802, 1}, {0xa02, 1}, {0xb05, 1}, {0xb08, 1}, {0xd05, 1}, {0xd08, 1}, {0x919, 1},
        {0x326, 1}, {0x526, 1},
        // Bit 24 only
        {0x804, 2}, {0x80b, 2}, {0x80c, 2}, {0xa0b, 2}, {0xa0c, 2}, {0xc0b, 2}, {0xc0c, 2},
        {0x434, 2}, {0x634, 2},
        // Bits 16, 24
        {0x433, 3}, {0x633, 3}, {0x80a, 3}, {0xa0a, 3}, {0xc0a, 3}, {0x421, 3}, {0x817, 3},
        {0x820, 3}, {0x81a, 3}, {0xa20, 3}, {0x621, 3}, {0x808, 3}, {0x923, 3},
        // Bits 16, 32
        {0x305, 5}, {0x306, 5}, {0x308, 5}, {0x245, 5}, {0x9a8, 5}, {0x202, 5},
        // Bits 24, 32
        {0x20b, 6}, {0x20c, 6}, {0x927, 6}, {0x234, 6},
        // Bits 16, 24, 32
        {0x20a, 7}, {0x220, 7}, {0x221, 7}, {0x208, 7}, {0x233, 7}, {0x209, 7},
        // Bits 16, 64
        {0x419, 9},
        // Bits 16, 24, 64
        {0x823, 11}, {0x810, 11}, {0xc24, 11}, {0xa23, 11}, {0x623, 11}, {0x423, 11}, {0xa12, 11},
        {0xc12, 11}, {0x812, 11}, {0x824, 11}, {0x831, 11}, {0x424, 11}, {0x624, 11}, {0x819, 11},
        {0xa11, 11}, {0xa19, 11}, {0xc10, 11},
        // Bits 16, 24, 32, 64
        {0x219, 15}, {0x210, 15}, {0x223, 15}, {0x243, 15}, {0x230, 15}, {0x231, 15}, {0x211, 15},
        {0x212, 15}, {0x224, 15}, {0x38d, 15},
    };
    for (const auto [op, mask] : entries) {
        table[op] = mask;
    }
    return table;
}

template <typename Callback>
inline void EmitTextureDestOperands(const Instruction& input, u32 components, bool f16,
                                      Callback&& operand) {
    const bool split = input.Bits(64, 8) != 255;
    operand(16, f16 ? (split ? 1U : (components + 1) / 2)
                    : (split ? (std::min)(components, 2U) : components));
    if (split && components > 2) {
        operand(64, f16 ? 1U : (components - 2U));
    }
}

template <typename Callback>
inline bool CollectMemoryOperands(const Instruction& input, u32 opcode, Callback&& operand) {
    const u32 count = WidthToRegCount(input.Bits(73, 3));
    switch (opcode) {
    case 0x388: case 0x984: case 0x988: case 0x387: case 0x983:
        operand((opcode == 0x984 || opcode == 0x983) ? 16U : 32U, count);
        operand(24);
        return true;
    case 0x386: case 0x981: case 0x986:
        operand(opcode == 0x981 ? 16U : 32U, count);
        operand(24, (opcode == 0x386 ? input.Bits(72, 1) : input.Bits(90, 1)) ? 2U : 1U);
        return true;
    case 0x381:
        operand(16, count);
        operand(24, 2);
        return true;
    default:
        return false;
    }
}

template <typename Callback>
inline std::optional<bool> CollectSurfaceOperands(const Instruction& input, u32 opcode,
                                                  Callback&& operand) {
    switch (opcode) {
    case 0x59f: {
        const u32 dimension = input.Bits(61, 3);
        operand(24, dimension <= 1 ? 1U : dimension <= 3 ? 2U : 3U);
        operand(32);
        return true;
    }
    case 0x98e:
        operand(24, 2);
        operand(32);
        return true;
    case 0xb97: {
        const u32 channels = static_cast<u32>(std::popcount(input.Bits(72, 4)));
        const u32 dimension = input.Bits(61, 3);
        if (channels == 0 || dimension > 5) return false;
        operand(16, channels);
        operand(24, dimension <= 1 ? 1U : dimension <= 3 ? 2U : 3U);
        return true;
    }
    case 0xb9b: {
        const u32 channels = static_cast<u32>(std::popcount(input.Bits(72, 4)));
        const u32 dimension = input.Bits(61, 3);
        if (channels == 0 || dimension > 5) return false;
        operand(24, dimension <= 1 ? 1U : dimension <= 3 ? 2U : 3U);
        operand(32, channels);
        return true;
    }
    case 0x593: {
        const u32 dimension = input.Bits(61, 3);
        if (dimension > 5) return false;
        operand(16);
        operand(24, dimension <= 1 ? 1U : dimension <= 3 ? 2U : 3U);
        operand(32);
        return true;
    }
    default:
        return std::nullopt;
    }
}

template <typename Callback>
inline std::optional<bool> CollectTextureOperands(const Instruction& input, u32 opcode,
                                                  Callback&& operand) {
    switch (opcode) {
    case 0xb6c: case 0xf6c: {
        const u32 channels = static_cast<u32>(std::popcount(input.Bits(72, 4)));
        operand(16, (std::min)((std::max)(channels, 1U), 2U));
        operand(24, input.Bits(61, 3) == 5 ? 3 : 2);
        operand(32, 4);
        if (channels > 2) operand(64, channels - 2);
        return true;
    }
    case 0xb82:
        operand(16, input.Bits(73, 3) == 5 ? 2U : 1U);
        operand(24);
        return true;
    case 0xb69: case 0xf69: case 0x36a: {
        const u32 dimension = input.Bits(61, 3);
        const u32 mask = input.Bits(72, 4);
        if (dimension >= 4 || mask == 0) return false;
        EmitTextureDestOperands(input, static_cast<u32>(std::popcount(mask)), false, operand);
        constexpr std::array<u32, 4> coordinate_count{1, 2, 3, 3};
        const u32 coordinates = coordinate_count[dimension];
        const u32 source_b = input.Bits(32, 8);
        const u32 in_a =
            source_b == 255 || opcode == 0x36a ? coordinates : (coordinates + 1) / 2;
        operand(24, in_a);
        if (opcode == 0x36a) {
            operand(32);
        } else if (in_a < coordinates && source_b != 255) {
            operand(32, coordinates - in_a);
        }
        return true;
    }
    case 0xb60: case 0xf60: case 0x361: {
        const u32 dimension = input.Bits(61, 3);
        const u32 mask = input.Bits(72, 4);
        if (dimension == 6 || mask == 0) return false;
        EmitTextureDestOperands(input, static_cast<u32>(std::popcount(mask)),
                                input.Bits(79, 1) != 0, operand);
        constexpr std::array<u32, 8> coordinate_count{1, 2, 3, 3, 2, 3, 0, 4};
        const u32 coordinates = coordinate_count[dimension];
        const u32 lod = input.Bits(87, 3);
        const bool has_lod = lod == 2 || lod == 3 || lod == 6 || lod == 7;
        const u32 handle_slot = opcode == 0x361 ? 1U : 0U;
        const u32 count = coordinates + handle_slot + (has_lod ? 1U : 0U) +
                          (input.Bits(76, 1) != 0 ? 1U : 0U) +
                          (input.Bits(78, 1) != 0 ? 1U : 0U);
        const u32 in_a = opcode == 0x361 && !input.Bits(60, 1) ? coordinates
                       : count <= 4                             ? (count + 1) / 2
                       : opcode == 0x361                        ? coordinates
                                                                : 4U;
        operand(24, in_a);
        if (count > in_a && input.Bits(32, 8) != 255) operand(32, count - in_a);
        return true;
    }
    case 0xb63: case 0xf63: {
        const u32 dimension = input.Bits(61, 3);
        const u32 mask = input.Bits(72, 4);
        const u32 offset_mode = input.Bits(76, 2);
        if ((dimension != 1 && dimension != 5) || offset_mode == 3 || mask == 0) return false;
        const bool depth = input.Bits(78, 1) != 0;
        const u32 coordinates = dimension == 5 ? 3U : 2U;
        const u32 meta = (offset_mode == 1 ? 1U : offset_mode == 2 ? 2U : 0U) + (depth ? 1U : 0U);
        const u32 in_a = meta ? coordinates : (coordinates + 1) / 2;
        const u32 in_b = meta ? meta : coordinates - in_a;
        EmitTextureDestOperands(input, static_cast<u32>(std::popcount(mask)),
                                input.Bits(79, 2) == 1, operand);
        operand(24, in_a);
        if (in_b > 0 && input.Bits(32, 8) != 255) operand(32, in_b);
        return true;
    }
    default:
        return std::nullopt;
    }
}

template <typename Callback>
inline bool CollectMiscOperands(const Instruction& input, u32 opcode, Callback&& operand) {
    switch (opcode) {
    case 0x805:
        operand(16, 2);
        return true;
    case 0x321:
        operand(16, input.Bits(74, 2) + 1);
        operand(24);
        operand(32);
        return true;
    case 0x322:
        operand(24);
        operand(32, input.Bits(74, 2) + 1);
        return true;
    case 0x225: case 0x625: case 0x825:
        operand(16, 2);
        operand(24);
        if (opcode == 0x225) {
            operand(32);
            operand(64, 2);
        }
        if (opcode == 0x625) operand(64);
        if (opcode == 0x825) operand(64, 2);
        return true;
    case 0x83b:
        operand(16, 1U << input.Bits(72, 2));
        operand(24);
        return true;
    case 0x23c: {
        const bool deep = input.Bits(75, 1) != 0;
        operand(16, 2);
        operand(24, deep ? 4 : 2);
        operand(32, deep ? 2 : 1);
        operand(64, 2);
        return true;
    }
    default:
        return false;
    }
}

} // namespace detail

template <typename Callback>
inline bool CollectRegisterOperands(const Instruction& input, Callback&& operand) {
    static constexpr auto kSimpleMask = detail::BuildSimpleOperandMaskTable();
    const u32 opcode = input.Bits(0, 12);
    if (const u8 mask = kSimpleMask[opcode]; mask != 0) {
        constexpr std::array<u32, 4> kBits{16, 24, 32, 64};
        for (u32 i = 0; i < 4; ++i) {
            if ((mask & (1U << i)) != 0) operand(kBits[i]);
        }
        return true;
    }
    if (detail::CollectMemoryOperands(input, opcode, operand)) return true;
    if (const auto res = detail::CollectSurfaceOperands(input, opcode, operand)) return *res;
    if (const auto res = detail::CollectTextureOperands(input, opcode, operand)) return *res;
    return detail::CollectMiscOperands(input, opcode, operand);
}

// Native registers at or above `reserved` (the lowering's uniform mirrors and scratch) live in
// bank 1. For one instruction, each aligned quartet of them it uses is copied into a low quartet
// the instruction doesn't use (whose own values wait in bank 2), and copied back afterwards.
// The copies are SSA renames: they cost nothing in the host shader.
inline RegisterPressure PrepareRegisterPressure(const Instruction& input, u32 reserved) {
    RegisterPressure result{input};
    struct Operand {
        u32 bit, count;
    };
    std::vector<Operand> operands;
    if (!CollectRegisterOperands(input, [&](u32 bit, u32 count = 1) {
            operands.push_back({bit, count});
        })) {
        result.valid = false;
        return result;
    }
    std::array<bool, 256> used{};
    std::array<bool, 64> groups{};
    std::array<bool, 64> paired{};
    for (const auto [bit, count] : operands) {
        const u32 reg = input.Bits(bit, 8);
        if (reg == 255) continue;
        if (reg + count > 255) {
            result.valid = false;
            return result;
        }
        const bool overlaps_reserved = reg + count > reserved;
        for (u32 component = 0; component < count; ++component) {
            used[reg + component] = true;
            if (overlaps_reserved) groups[(reg + component) / 4] = true;
        }
        if (overlaps_reserved) {
            const u32 first_group = reg / 4;
            const u32 last_group = (reg + count - 1) / 4;
            for (u32 g = first_group; g < last_group; ++g) {
                paired[g] = true;
            }
        }
    }
    for (u32 group = 0; group < groups.size(); ++group) {
        if (!groups[group]) continue;
        for (u32 component = 0; component < 4; ++component) {
            used[group * 4 + component] = true;
        }
    }
    const u32 aligned_reserved = reserved & ~3U;
    std::array<u32, 64> mapped{};
    for (u32 group = 0; group < groups.size(); ++group) {
        if (!groups[group]) continue;
        if (group > 0 && paired[group - 1]) {
            mapped[group] = mapped[group - 1] + 4;
        } else {
            u32 run_length = 1;
            while (group + run_length < groups.size() && paired[group + run_length - 1]) {
                ++run_length;
            }
            const u32 needed = run_length * 4;
            if (needed > aligned_reserved) {
                result.valid = false;
                return result;
            }
            std::optional<u32> borrow;
            for (u32 candidate = aligned_reserved - needed;; candidate -= 4) {
                bool free = true;
                for (u32 offset = 0; offset < needed; ++offset) {
                    if (used[candidate + offset]) {
                        free = false;
                        break;
                    }
                }
                if (free) {
                    borrow = candidate;
                    break;
                }
                if (candidate < 4) break;
            }
            if (!borrow) {
                result.valid = false;
                return result;
            }
            mapped[group] = *borrow;
            for (u32 offset = 0; offset < needed; ++offset) {
                used[*borrow + offset] = true;
            }
        }
        for (u32 component = 0; component < 4; ++component) {
            const u32 low = mapped[group] + component;
            const u32 high = group * 4 + component;
            const u32 high_bank = high >= reserved ? 1U : 0U;
            result.prefix.push_back(NativeRegisterCopy(2, low, 0, low));
            result.prefix.push_back(NativeRegisterCopy(0, low, high_bank, high));
            result.suffix.push_back(NativeRegisterCopy(high_bank, high, 0, low));
            result.suffix.push_back(NativeRegisterCopy(0, low, 2, low));
        }
    }
    for (const auto [bit, count] : operands) {
        const u32 reg = input.Bits(bit, 8);
        if (reg == 255 || !groups[reg / 4]) continue;
        const u32 replacement = mapped[reg / 4] + reg % 4;
        const u32 word = bit / 32;
        const u32 shift = bit % 32;
        result.instruction.words[word] =
            (result.instruction.words[word] & ~(255U << shift)) | (replacement << shift);
    }
    return result;
}

namespace detail {

inline bool CheckCalleeLinkOverwrite(LoweringState& s) {
    s.active_link.reset();
    s.active_entry = 0;
    if (!s.main_exited) return true;
    for (size_t call = 0; call < s.call_targets.size(); ++call) {
        if (s.call_targets[call] <= s.index && s.call_targets[call] >= s.active_entry) {
            s.active_entry = s.call_targets[call];
            s.active_link = s.call_links[call];
        }
    }
    const bool no_destination = s.opcode == 0x950 || s.opcode == 0x947 || s.opcode == 0x918 ||
                                (s.opcode & 0x1ff) == 0x00c || (s.opcode & 0x1ff) == 0x00b;
    const bool pair = s.opcode == 0x225 || s.opcode == 0x625 || s.opcode == 0x825;
    if (s.active_link && !no_destination &&
        (s.insn.Bits(16, 8) == *s.active_link ||
         (pair && s.insn.Bits(16, 8) + 1 == *s.active_link))) {
        s.Fail("native callee overwrites link register");
        return false;
    }
    return true;
}

inline bool HasRegisterAtBit32(const Instruction& insn, u32 opcode) {
    if (insn.Bits(9, 3) == 1) return true;
    switch (opcode) {
    case 0xb60: case 0xb66: case 0xb6c: case 0xf6c: case 0x986: case 0x987:
    case 0xf66: case 0x988: case 0x927: case 0x9a8: case 0x98e: case 0x59f:
    case 0x38d:
        return true;
    default:
        return false;
    }
}

inline bool PrepareInstructionPressure(LoweringState& s, RegisterPressure& pressure) {
    bool requires_shadow = false;
    if (!CollectRegisterOperands(s.insn, [&](u32 bit, u32 count = 1) {
            const u32 reg = s.insn.Bits(bit, 8);
            if (reg < 255 && reg + count > s.shadow_boundary) requires_shadow = true;
        })) {
        for (const u32 bit : {16U, 24U, 32U, 64U}) {
            if (s.opcode == 0x81c) break;
            if (bit == 32 && !HasRegisterAtBit32(s.insn, s.opcode)) continue;
            const u32 reg = s.insn.Bits(bit, 8);
            if (reg < 255 && reg + 1 > s.shadow_boundary) requires_shadow = true;
        }
    }
    if (s.opcode == 0xb63 || s.opcode == 0xf63) {
        const u32 gather_dim = s.insn.Bits(61, 3);
        const u32 gather_offset_mode = s.insn.Bits(76, 2);
        const bool gather_array = gather_dim == 5;
        const bool gather_meta =
            gather_offset_mode == 1 || gather_offset_mode == 2 || s.insn.Bits(78, 1) != 0;
        const u32 gather_in_a =
            gather_meta ? (gather_array ? 3U : 2U) : gather_array ? 2U : 1U;
        const u32 gather_source_a = s.insn.Bits(24, 8);
        if ((gather_dim == 1 || gather_array) && gather_offset_mode != 3 &&
            s.insn.Bits(72, 4) != 0 && (gather_array || gather_meta) &&
            gather_source_a < s.shadow_boundary &&
            gather_source_a + gather_in_a > s.shadow_boundary) {
            s.Fail("native texture gather mode");
            return false;
        }
    }
    if (requires_shadow) {
        pressure = PrepareRegisterPressure(s.insn, s.shadow_boundary);
        if (!pressure.valid) {
            s.Fail("native program uses lowering scratch registers");
            return false;
        }
        s.insn = pressure.instruction;
        s.result.instructions.insert(s.result.instructions.end(), pressure.prefix.begin(),
                                     pressure.prefix.end());
    }
    return true;
}

inline bool SetupF16TextureScratch(LoweringState& s) {
    s.f16_dest = 255;
    s.f16_second = 255;
    s.f16_components = 0;
    if ((s.opcode == 0xb66 || s.opcode == 0xb63) && s.insn.Bits(79, 2) == 1) {
        s.f16_dest = s.insn.Bits(16, 8);
        s.f16_second = s.insn.Bits(64, 8);
        s.f16_components = static_cast<u32>(std::popcount(s.insn.Bits(72, 4)));
        if (s.f16_dest >= 246 || (s.f16_second != 255 && s.f16_second >= 246) ||
            s.insn.Bits(61, 3) == 5 || (s.f16_second == 255 && s.f16_components > 2)) {
            s.Fail("native half-precision texture result registers");
            return false;
        }
        s.insn.words[2] &= ~(1U << 15);
        s.insn.words[0] = (s.insn.words[0] & ~0x00ff0000U) |
                            (s.f16_dest == 255 ? 0x00ff0000U : (248U << 16));
        if (s.f16_second != 255) {
            s.insn.words[2] = (s.insn.words[2] & ~0xffU) | 246U;
        }
    }
    return true;
}

inline u32 UniformArithmeticTargetOpcode(u32 opcode) {
    switch (opcode) {
    case 0x2a4: return 0x224;
    case 0x4a4: return 0x424;
    case 0x8a4: return 0x824;
    case 0x891: return 0x811;
    case 0x890: return 0x810;
    case 0x290: return 0x210;
    case 0x292: return 0x212;
    case 0x892: return 0x812;
    case 0x291: return 0x211;
    case 0x896: return 0x816;
    case 0x8a5: return 0x825;
    default: return 0;
    }
}

inline bool IsGuardedUniformArithmeticAllowed(const Instruction& insn, u32 opcode) {
    if (insn.Bits(12, 4) == 7 || opcode == 0x292 || opcode == 0x892) return true;
    const bool guarded_lea =
        (opcode == 0x291 || opcode == 0x891) && !insn.Bits(80, 1) && insn.Bits(81, 3) == 7;
    const bool guarded_add =
        (opcode == 0x890 || (opcode == 0x290 && !(insn.words[1] & ~0xffU))) &&
        !insn.Bits(72, 5) && insn.Bits(77, 7) == 0x7f && insn.Bits(84, 7) == 0x7f;
    const bool guarded_add_no_carry =
        (opcode == 0x290 || opcode == 0x890) && insn.Bits(81, 6) == 0x3f;
    return guarded_lea || guarded_add || guarded_add_no_carry;
}

inline bool RewriteUniformArithmetic(LoweringState& s) {
    s.rewritten_uniform = false;
    s.uniform_guard = false;
    s.uniform_output = 7;
    const u32 target_opcode = UniformArithmeticTargetOpcode(s.opcode);
    if (target_opcode == 0) return true;
    if (!IsGuardedUniformArithmeticAllowed(s.insn, s.opcode)) {
        s.Fail("native uniform arithmetic predication");
        return false;
    }
    s.uniform_guard = s.insn.Bits(12, 4) != 7;
    s.rewritten_uniform = true;
    const u32 dst = s.UniformRegister(s.insn.Bits(16, 8));
    const u32 a = s.UniformRegister(s.insn.Bits(24, 8));
    const u32 c = s.UniformRegister(s.insn.Bits(64, 8));
    if (dst == ~0U || a == ~0U || c == ~0U) {
        s.Fail("native uniform arithmetic register");
        return false;
    }
    s.insn.words[0] = (s.insn.words[0] & 0xffff) | (dst << 16) | (a << 24);
    s.insn.words[2] = (s.insn.words[2] & ~0x080000ffU) | c;
    if (s.opcode == 0x2a4 || s.opcode == 0x290 || s.opcode == 0x292 || s.opcode == 0x291) {
        const u32 b = s.UniformRegister(s.insn.Bits(32, 8));
        if (b == ~0U) {
            s.Fail("native uniform arithmetic second register");
            return false;
        }
        s.insn.words[1] = (s.insn.words[1] & ~0xffU) | b;
    }
    if ((s.opcode == 0x292 || s.opcode == 0x892) && s.insn.Bits(80, 4) != 0xe) {
        if (s.insn.Bits(80, 1)) {
            s.Fail("native uniform logic predicate output");
            return false;
        }
        s.uniform_output = s.insn.Bits(81, 3);
        s.insn.words[2] = (s.insn.words[2] & ~(7U << 17)) | ((6 - s.uniform_output) << 17);
    }
    s.opcode = target_opcode;
    return true;
}

inline void SetupUniformGuardAndOutput(LoweringState& s) {
    const bool uniform_predication = s.opcode == 0xabb || s.opcode == 0xab9 || s.opcode == 0xc82 ||
                                     s.opcode == 0x882 || s.opcode == 0x899 || s.opcode == 0x499;
    s.native_predicate = s.insn.Bits(12, 4);
    s.guarded_uniform = (uniform_predication || s.uniform_guard) && s.native_predicate != 7;
    s.guard_slot = 6 - (s.native_predicate & 7);
    s.predicate = u64{s.guarded_uniform ? ((s.native_predicate & 8) | s.guard_slot)
                                        : s.native_predicate}
                  << 16;
    s.dest = s.insn.Bits(16, 8);
    s.operand_error = {};
    s.guard_mask = s.guard_slot < 7 ? 1U << s.guard_slot : 0U;
    if (s.guarded_uniform) {
        s.SavePredicate(s.guard_mask);
        s.LoadPredicateFromUniform(s.guard_mask);
    }
    s.output_mask = s.uniform_output == 7 ? 0U : 1U << (6 - s.uniform_output);
    if (s.output_mask) {
        s.SavePredicate(s.output_mask, 254);
        s.LoadPredicateFromUniform(s.output_mask);
    }
}

inline StepOutcome DispatchInstruction(LoweringState& s) {
    if (const auto res = TryLowerFloatOrConversionOp(s)) return *res;
    if (const auto res = TryLowerIntegerOp(s)) return *res;
    if (const auto res = TryLowerPredicateOrWarpOp(s)) return *res;
    if (const auto res = TryLowerMemoryOrTensorOp(s)) return *res;
    if (const auto res = TryLowerTextureOrSurfaceOp(s)) return *res;
    if (const auto res = TryLowerControlFlowOrGeometryOp(s)) return *res;
    return s.Fail("unsupported native opcode");
}

inline bool FinishInstruction(LoweringState& s, const RegisterPressure& pressure) {
    if (!s.operand_error.empty()) {
        s.Fail(s.operand_error);
        return false;
    }
    if (s.f16_components != 0) {
        const u64 pred = u64{s.insn.Bits(12, 4)} << 16;
        if (s.f16_dest != 255) {
            s.EmitPackF16Pair(pred, s.f16_dest, 250, s.f16_components > 1 ? 249U : 255U, 251,
                              248, true);
        }
        if (s.f16_second != 255 && s.f16_components > 2) {
            s.EmitPackF16Pair(pred, s.f16_second, 250, s.f16_components > 3 ? 247U : 255U, 251,
                              246, true);
        }
    }
    if (s.output_mask) {
        s.MergePredicateToUniform(s.output_mask);
        s.RestorePredicate(s.output_mask, 254);
    }
    if (s.guarded_uniform) {
        s.RestorePredicate(s.guard_mask);
    }
    if (!pressure.suffix.empty()) {
        for (size_t relocation = s.relocation_start; relocation < s.relocations.size();
             ++relocation) {
            auto& pending = s.relocations[relocation];
            if (!pending.call && pending.output_index >= s.instruction_start &&
                pending.target == s.index + 1) {
                pending.output_target = static_cast<u32>(s.result.instructions.size());
            }
        }
        s.result.instructions.insert(s.result.instructions.end(), pressure.suffix.begin(),
                                     pressure.suffix.end());
    }
    return true;
}

} // namespace detail

// Lower only operations whose semantics are representable by the existing
// Maxwell frontend. These are new instructions, not reinterpretations of the
// native bytes. Scheduling/control words are added by the environment adapter.
inline LoweredProgram LowerToMaxwellWith(std::span<const Instruction> code, u32 high_uniforms,
                                         LoweringOptions options = {}) {
    detail::LoweringState s;
    s.code = code;
    s.high_uniforms = high_uniforms;
    s.high_uniform_base = 216 - high_uniforms;
    s.options = options;
    s.uses_async_copy = std::any_of(code.begin(), code.end(), [](const auto& instruction) {
        return instruction.Bits(0, 12) == 0xfae;
    });
    for (const auto& instruction : code) {
        s.uses_uniform_bank |= detail::UsesUniformRegisterBank(instruction);
    }
    if (code.empty() || code.size() > 65536) {
        s.FailAt(0, "invalid native program size");
        return s.result;
    }
    s.shadow_boundary = (s.uses_uniform_bank ? s.high_uniform_base : 246U) & ~3U;

    for (s.index = 0; s.index < code.size(); ++s.index) {
        s.insn = code[s.index];
        s.result.source_instruction_offsets.push_back(
            static_cast<u32>(s.result.instructions.size()));
        s.opcode = s.insn.Bits(0, 12);
        if (s.insn.Bits(12, 4) == 15) continue;
        if (!detail::CheckCalleeLinkOverwrite(s)) return s.result;
        RegisterPressure pressure{s.insn};
        if (!detail::PrepareInstructionPressure(s, pressure)) return s.result;
        s.instruction_start = s.result.instructions.size();
        s.relocation_start = s.relocations.size();
        if (!detail::SetupF16TextureScratch(s)) return s.result;
        if (!detail::RewriteUniformArithmetic(s)) return s.result;
        detail::SetupUniformGuardAndOutput(s);
        const auto outcome = detail::DispatchInstruction(s);
        if (outcome != detail::StepOutcome::Continue) return s.result;
        if (!detail::FinishInstruction(s, pressure)) return s.result;
    }
    s.FailAt(static_cast<u32>(code.size()),
             s.main_exited ? "native program lacks captured library return"
                           : "native program has no unconditional EXIT");
    return s.result;
}

inline LoweredProgram LowerToMaxwell(std::span<const Instruction> code,
                                     LoweringOptions options = {}) {
    // Programs using uniform registers above UR27 are lowered again with mirrors for them.
    u32 high_uniforms = 0;
    for (;;) {
        LoweredProgram lowered = LowerToMaxwellWith(code, high_uniforms, options);
        if (lowered || lowered.high_uniform_registers <= high_uniforms) return lowered;
        high_uniforms = lowered.high_uniform_registers;
    }
}

} // namespace Shader::Ampere
