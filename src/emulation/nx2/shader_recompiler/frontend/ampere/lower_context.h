// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later
// Encoding reference: Mesa NAK sm70_encode.rs (MIT), Copyright 2022 Collabora, Ltd.
#pragma once

#include <fmt/format.h>
#include <algorithm>
#include <array>
#include <bit>
#include <cstdlib>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>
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

struct LoweredProgram {
    std::vector<u64> instructions;
    std::vector<u32> source_instruction_offsets;
    u32 source_size{};
    u32 required_texture_buffer = ~0U;
    // UR28 and up seen without a mirror: lowering again with this many registers below R216
    // reserved for them (even, so pairs stay adjacent) maps them.
    u32 high_uniform_registers{};
    u32 error_offset{};
    std::string error;

    explicit operator bool() const { return error.empty(); }
};

struct LoweringOptions {
    bool geometry{};
    /// Lower matrix multiplies (HMMA) too; see LowerToMaxwellWith.
    bool tensor{};
    /// With `tensor`: lower each HMMA to one call of a shared software helper instead of the
    /// inline expansion (much smaller programs; see the HMMA case).
    bool compact_tensor{};
    u64 native_code_address{};
};

// A MOV form the Maxwell frontend reads, for lowered native programs only, as a copy between
// register banks of 256 (bank 0 = R0-R254; banks 1 and 2 exist only in the IR).
inline u64 NativeRegisterCopy(u32 destination_bank, u32 destination, u32 source_bank, u32 source) {
    return 0x5c98000000070000ULL | (u64{10} << 44) | destination |
           (u64{destination_bank} << 8) | (u64{source_bank} << 10) | (u64{source} << 20);
}

// Byte uniform loads, ULEA carries to UP3, two-source F2IP and I2F.U8 of a UR byte. Without them
// five of Ocarina of Time's compute programs are rejected on every dispatch (LOD vegetation). The
// work those programs do costs front-thread time (50.4 ms frame: fence wait 22 ms without them,
// 31 ms with), so EDEN_NX2_LOWER_EXTENDED=0 rejects them again for comparison.
inline bool LowerExtended() {
    // Read per call: only these four forms ask, so a program's compilation pays a few getenvs.
    const char* value = std::getenv("EDEN_NX2_LOWER_EXTENDED");
    return value == nullptr || value[0] != '0';
}

struct RegisterPressure {
    Instruction instruction;
    std::vector<u64> prefix, suffix;
    bool valid = true;
};

namespace detail {

struct Relocation {
    u32 output_index;
    s64 target;
    bool call = false;
    u32 output_target = ~0U;
};

enum class StepOutcome { Continue, Finish, Fail };

struct HalfSource {
    u32 reg, swizzle;
    bool absolute, negate;
};

constexpr std::array<u8, 4096> BuildUniformBankTable() {
    std::array<u8, 4096> table{};
    constexpr u16 opcodes[]{
        0x4a4, 0x2bf, 0x499, 0x3c4, 0x2bd, 0x896, 0xf60, 0xc11, 0xd08, 0xc0c, 0x986, 0x9a8, 0xc12,
        0xc17, 0xe24, 0xc24, 0xd00, 0xd09, 0x9c3, 0xc45, 0x2a4, 0x891, 0x890, 0x290, 0x28c, 0x88c,
        0x287, 0x887, 0x958, 0xab9, 0xabb, 0x899, 0xc20, 0xe21, 0xe23, 0xc02, 0x886, 0x3c2, 0xc82,
        0x882, 0x292, 0x892, 0x291, 0x981, 0xc13, 0xc10, 0xc23, 0x526, 0x2be, 0x8a4, 0xd05, 0x89c,
        0x883, 0x2a5, 0xd06, 0xf63, 0xf66, 0xf69, 0xc0b, 0x8a5, 0x299, 0xc09, 0xc07, 0xf6c, 0xc0a,
    };
    for (const u16 op : opcodes) {
        table[op] = 1;
    }
    return table;
}

inline bool UsesUniformRegisterBank(const Instruction& instruction) {
    static constexpr auto kTable = BuildUniformBankTable();
    const u32 op = instruction.Bits(0, 12);
    if (kTable[op] != 0) {
        return true;
    }
    return ((op == 0x984 || op == 0x988 || op == 0x83b || op == 0x98e) &&
            instruction.Bits(91, 1) != 0) ||
           (op == 0x81c && instruction.Bits(67, 1) != 0);
}

inline u32 WidthToRegCount(u32 width) {
    return width == 6 ? 4U : width == 5 ? 2U : 1U;
}

inline s64 DecodeBranchRelative(const Instruction& insn, bool mask_low_two_bits = false) {
    const u32 low = mask_low_two_bits ? (insn.words[1] & ~3U) : insn.words[1];
    const u64 raw = low | (u64{insn.words[2] & 0x3ffff} << 32);
    return static_cast<s64>(raw << 14) >> 14;
}

struct TexLayout {
    u32 coordinates;
    u32 count;
    u32 in_a;
    bool has_lod;
    bool offsets;
    bool depth_compare;
    u32 handle_slot;
};

inline TexLayout DecodeTexLayout(const Instruction& insn, u32 opcode) {
    constexpr std::array<u32, 8> coordinate_count{1, 2, 3, 3, 2, 3, 0, 4};
    const u32 dimension = insn.Bits(61, 3);
    const u32 coordinates = coordinate_count[dimension];
    const u32 lod = insn.Bits(87, 3);
    const bool has_lod = lod == 2 || lod == 3 || lod == 6 || lod == 7;
    const bool offsets = insn.Bits(76, 1) != 0;
    const bool depth_compare = insn.Bits(78, 1) != 0;
    const u32 handle_slot = opcode == 0x361 ? 1U : 0U;
    const u32 count =
        coordinates + handle_slot + (has_lod ? 1U : 0U) + (offsets ? 1U : 0U) +
        (depth_compare ? 1U : 0U);
    const u32 in_a = opcode == 0x361 && !insn.Bits(60, 1) ? coordinates
                   : count <= 4                             ? (count + 1) / 2
                   : opcode == 0x361                        ? coordinates
                                                            : 4U;
    return {coordinates, count, in_a, has_lod, offsets, depth_compare, handle_slot};
}

struct Tld4Layout {
    u32 dimension;
    u32 offset_mode;
    bool array;
    bool depth;
    u32 coordinates;
    u32 meta;
    u32 in_a;
    u32 in_b;
};

inline Tld4Layout DecodeTld4Layout(const Instruction& insn) {
    const u32 dimension = insn.Bits(61, 3);
    const u32 offset_mode = insn.Bits(76, 2);
    const bool array = dimension == 5;
    const bool depth = insn.Bits(78, 1) != 0;
    const u32 coordinates = array ? 3U : 2U;
    const u32 meta = (offset_mode == 1 ? 1U : offset_mode == 2 ? 2U : 0U) + (depth ? 1U : 0U);
    const u32 in_a = meta ? coordinates : (coordinates + 1) / 2;
    const u32 in_b = meta ? meta : coordinates - in_a;
    return {dimension, offset_mode, array, depth, coordinates, meta, in_a, in_b};
}

struct AluSourceDescriptor {
    u32 kind{};
    u32 reg{};
    u32 abs{};
    u32 neg{};
    bool valid{true};
};

inline AluSourceDescriptor DecodeAluSourceDescriptor(const Instruction& insn, u32 which) {
    if (which == 0) {
        return {0U, insn.Bits(24, 8), insn.Bits(73, 1), insn.Bits(72, 1), true};
    }
    const u32 form = insn.Bits(9, 3);
    if (form < 1 || form > 7) {
        return {.valid = false};
    }
    const bool wide = which == 1 ? (form == 4 || form == 5 || form == 6)
                                 : (form == 2 || form == 3 || form == 7);
    if (wide) {
        const u32 kind = (form == 6 || form == 7) ? 3U : (form == 4 || form == 2) ? 1U : 2U;
        const u32 reg = kind == 3 ? insn.Bits(32, 8) : 0U;
        const u32 abs = (kind == 2 || kind == 3) ? insn.Bits(62, 1) : 0U;
        const u32 neg = (kind == 2 || kind == 3) ? insn.Bits(63, 1) : 0U;
        return {kind, reg, abs, neg, true};
    }
    const bool upper = which == 1 ? (form == 2 || form == 3 || form == 7) : true;
    return {0U, insn.Bits(upper ? 64 : 32, 8), insn.Bits(upper ? 74 : 62, 1),
            insn.Bits(upper ? 75 : 63, 1), true};
}

struct LoweringState {
    std::span<const Instruction> code;
    u32 high_uniforms{};
    u32 high_uniform_base{};
    LoweringOptions options{};
    LoweredProgram result{};
    std::vector<Relocation> relocations;
    std::vector<u32> barrier_tokens;
    std::vector<u32> call_targets;
    std::vector<u32> call_links;
    bool main_exited = false;
    bool computed_branch = false;
    bool uses_uniform_bank = false;
    bool uses_async_copy = false;
    u32 shadow_boundary = 244;

    // Per-instruction state
    u32 index = 0;
    Instruction insn{};
    u32 opcode = 0;
    u32 f16_dest = 255;
    u32 f16_second = 255;
    u32 f16_components = 0;
    std::optional<u32> active_link;
    u32 active_entry = 0;
    size_t instruction_start = 0;
    size_t relocation_start = 0;
    bool rewritten_uniform = false;
    bool uniform_guard = false;
    u32 uniform_output = 7;
    u32 native_predicate = 7;
    bool guarded_uniform = false;
    u32 guard_slot = 0;
    u64 predicate = u64{7} << 16;
    u64 dest = 255;
    u32 guard_mask = 0;
    u32 output_mask = 0;
    std::string_view operand_error;

    static constexpr u32 AddressOf(u32 idx) {
        return 0x50U + idx * 8 + ((idx + 1) / 3) * 8;
    }

    StepOutcome FailAt(u32 err_index, std::string_view reason) {
        result.instructions.clear();
        result.source_instruction_offsets.clear();
        result.error_offset = err_index * static_cast<u32>(sizeof(Instruction));
        result.error = reason;
        return StepOutcome::Fail;
    }

    StepOutcome Fail(std::string_view reason) { return FailAt(index, reason); }

    StepOutcome Finish() {
        for (const auto& relocation : relocations) {
            if (relocation.target > index) {
                return Fail("native branch or call leaves captured program");
            }
            const u32 target =
                relocation.output_target != ~0U
                    ? relocation.output_target
                    : result.source_instruction_offsets[static_cast<size_t>(relocation.target)];
            const s64 relative = s64{AddressOf(target)} - AddressOf(relocation.output_index) - 8;
            if (relative < -0x800000 || relative > 0x7fffff) {
                return Fail("lowered branch distance");
            }
            result.instructions[relocation.output_index] |=
                (static_cast<u64>(relative) & 0xffffff) << 20;
        }
        result.source_size = (index + 1) * static_cast<u32>(sizeof(Instruction));
        return StepOutcome::Finish;
    }

    void Emit(u64 word) { result.instructions.push_back(word); }

    u64 Base(u64 opcode_bits) const { return opcode_bits | predicate | dest; }

    u32 DestReg() const { return static_cast<u32>(dest); }

    // NVN2 fullscreen vertex shaders read bank 24 (zeros from unbound bank); Maxwell has 18,
    // so map bank 24 to unbound bank 17.
    u32 Bank() const {
        const u32 value = insn.Bits(54, 5);
        return value == 24 ? 17U : value;
    }

    u64 Cbuf() const {
        return (u64{insn.Bits(38, 16) / 4} << 20) | (u64{Bank()} << 34);
    }

    bool ValidCbuf() const {
        return !insn.Bits(91, 1) && Bank() < 18 && (insn.Bits(38, 16) % 4) == 0;
    }

    // UR0-UR21 live in R216-R237 and UR22-UR27 in R240-R245 (R239 holds uniform predicates),
    // keeping even/odd pairs adjacent; UR28 and up map below R216.
    u32 UniformRegister(u32 reg) {
        if (reg < 22) return 216 + reg;
        if (reg < 28) return 218 + reg;
        if (reg == 63) return 255;
        if (reg < 63 && reg - 28 < high_uniforms) return high_uniform_base + (reg - 28);
        if (reg < 63) {
            result.high_uniform_registers =
                (std::max)(result.high_uniform_registers, (reg - 26) & ~1U);
        }
        return ~0U;
    }

    bool BindTextureBuffer(u32 binding) {
        if (result.required_texture_buffer != ~0U && result.required_texture_buffer != binding) {
            return false;
        }
        result.required_texture_buffer = binding;
        return true;
    }

    void MovImm(u32 reg, u32 value) {
        Emit(0x0100000000000000ULL | predicate | reg | (u64{15} << 12) | (u64{value} << 20));
    }

    void MovPred(u32 target, u32 source) {
        Emit(0x5c98000000000000ULL | predicate | target | (u64{15} << 39) | (u64{source} << 20));
    }

    void EmitMovC(u32 dst, u64 cbuf, bool unpred = false) {
        Emit(0x4c98000000000000ULL | (unpred ? u64{7} << 16 : predicate) | dst | (u64{15} << 39) |
             cbuf);
    }

    void EmitIAdd(u32 dst, u32 a, u32 b, u64 extra = 0) {
        Emit(0x5c10000000000000ULL | predicate | dst | (u64{a} << 8) | (u64{b} << 20) | extra);
    }

    void EmitIAdd32I(u32 dst, u32 a, u32 imm, u64 extra = 0) {
        Emit(0x1c00000000000000ULL | predicate | dst | (u64{a} << 8) | (u64{imm} << 20) | extra);
    }

    void EmitLop32I(u32 dst, u32 a, u32 imm, u32 op = 0) {
        Emit(0x0400000000000000ULL | predicate | dst | (u64{a} << 8) | (u64{imm} << 20) |
             (u64{op} << 53));
    }

    void EmitShrImm(u32 dst, u32 a, u32 shift, u64 extra = 0) {
        Emit(0x3828000000000000ULL | predicate | dst | (u64{a} << 8) | (u64{shift} << 20) | extra);
    }

    void EmitShlImm(u32 dst, u32 a, u32 shift, u64 extra = 0) {
        Emit(0x3848000000000000ULL | predicate | dst | (u64{a} << 8) | (u64{shift} << 20) | extra);
    }

    void EmitLop(u32 dst, u32 a, u32 b, u64 extra = 0) {
        Emit(0x5c40000000000000ULL | predicate | dst | (u64{a} << 8) | (u64{b} << 20) | extra);
    }

    void EmitIscadd(u32 dst, u32 a, u32 b, u32 scale, u64 extra = 0) {
        Emit(0x5c18000000000000ULL | predicate | dst | (u64{a} << 8) | (u64{b} << 20) |
             (u64{scale} << 39) | extra);
    }

    void EmitIsetp(u32 pt, u32 a, u32 b, u32 cmp, u32 acc = 7, u64 extra = 0) {
        Emit(0x5b60000000000000ULL | predicate | 7 | (u64{pt} << 3) | (u64{a} << 8) |
             (u64{b} << 20) | (u64{acc} << 39) | (u64{cmp} << 49) | extra);
    }

    void EmitShfl(u32 dst, u32 src, u32 lane, u32 clamp, u64 extra = 0) {
        Emit(0xef10000000000000ULL | predicate | dst | (u64{src} << 8) | (u64{lane} << 20) |
             (u64{clamp} << 34) | (u64{7} << 48) | extra);
    }

    void EmitF2F(u32 dst, u32 src, u32 dst_fmt, u32 src_fmt, u64 extra = 0) {
        Emit(0x5ca8000000000000ULL | predicate | dst | (u64{dst_fmt} << 8) | (u64{src_fmt} << 10) |
             (u64{src} << 20) | extra);
    }

    void EmitSel(u32 dst, u32 a, u32 b, u32 pred_src, u64 extra = 0) {
        Emit(0x5ca0000000000000ULL | predicate | dst | (u64{a} << 8) | (u64{b} << 20) |
             (u64{pred_src} << 39) | extra);
    }

    void EmitVote(u32 dst, u32 pred_src, u32 pred_dst, u32 mode, u64 extra = 0) {
        Emit(0x50d8000000000000ULL | predicate | dst | (u64{pred_src} << 39) |
             (u64{pred_dst} << 45) | (u64{mode} << 48) | extra);
    }

    void EmitI2F(u32 src, u32 src_fmt, u64 is_signed, u32 rounding, u32 lane = 0) {
        Emit(Base(0x5cb8000000000000ULL) | (u64{2} << 8) | (u64{src_fmt} << 10) |
             (is_signed << 13) | (u64{src} << 20) | (u64{rounding} << 39) | (u64{lane} << 41));
    }

    template <typename Fn>
    void WithUniformPred(u32 mask, Fn&& fn, u32 scratch_reg = 253) {
        if (mask != 0) SavePredicate(mask, scratch_reg);
        fn();
        if (mask != 0) {
            MergePredicateToUniform(mask);
            RestorePredicate(mask, scratch_reg);
        }
    }

    void SavePredicate(u32 mask = 1U << 6, u32 scratch_reg = 253) {
        Emit(0x38e8000000070000ULL | scratch_reg | (u64{255} << 8) | (u64{mask} << 20));
    }

    void RestorePredicate(u32 mask = 1U << 6, u32 scratch_reg = 253) {
        Emit(0x38f0000000070000ULL | (u64{scratch_reg} << 8) | (u64{mask} << 20));
    }

    void MergePredicateToUniform(u32 mask) {
        Emit(0x38e8000000070000ULL | 239 | (u64{239} << 8) | (u64{mask} << 20));
    }

    void LoadPredicateFromUniform(u32 mask) {
        Emit(0x38f0000000070000ULL | (u64{239} << 8) | (u64{mask} << 20));
    }

    void PredicateLut(u32 lut, u32 a, u32 b, u32 c, u32 target, bool uniform_c = false,
                      u32 second_target = 7, u32 second_lut = 0) {
        const u32 inputs[3]{a, b, c};
        for (u32 i = 0; i < 3; ++i) {
            if (i == 2 && uniform_c) {
                if ((c & 7) == 7) {
                    MovImm(252, ~0U);
                } else {
                    Emit(0x3800000000000000ULL | predicate | 252 | (u64{239} << 8) |
                         (u64{(6 - (c & 7)) | (1U << 8)} << 20));
                    EmitIAdd(252, 255, 252, u64{1} << 48);
                }
                if (c & 8) {
                    lut = ((lut & 0x55) << 1) | ((lut & 0xaa) >> 1);
                    second_lut = ((second_lut & 0x55) << 1) | ((second_lut & 0xaa) >> 1);
                }
                continue;
            }
            Emit(0x38a0000000000000ULL | predicate | (250 + i) | (u64{255} << 8) |
                 (u64{0x7ffff} << 20) | (u64{1} << 56) | (u64{inputs[i] ^ 8U} << 39));
        }
        const auto write_lut = [&](u32 table, u32 destination) {
            if (destination == 7) return;
            Emit(0x5be0000000000000ULL | predicate | 255 | (u64{250} << 8) | (u64{251} << 20) |
                 (u64{table} << 28) | (u64{3} << 36) | (u64{252} << 39) | (u64{destination} << 48));
        };
        if (((predicate >> 16) & 7) == target) {
            write_lut(second_lut, second_target);
            write_lut(lut, target);
        } else {
            write_lut(lut, target);
            write_lut(second_lut, second_target);
        }
    }

    u32 Materialize(u32 kind, u32 reg, u32 scratch, bool absolute, bool negate) {
        if (kind == 3) {
            const u32 mapped = UniformRegister(reg);
            if (mapped == ~0U) {
                operand_error = "native uniform source register";
                return 255;
            }
            reg = mapped;
        } else if (kind == 1) {
            MovImm(scratch, insn.words[1]);
            reg = scratch;
        } else if (kind == 2) {
            if (!ValidCbuf()) {
                operand_error = "native constant buffer address";
                return 255;
            }
            EmitMovC(scratch, Cbuf());
            reg = scratch;
        }
        if (absolute || negate) {
            if (reg != scratch) {
                MovPred(scratch, reg);
            }
            if (absolute) {
                EmitLop32I(scratch, scratch, 0x7fffffffU);
            }
            if (negate) {
                EmitLop32I(scratch, scratch, 0x80000000U, 2);
            }
            reg = scratch;
        }
        return reg;
    }

    u32 Operand(u32 which, bool floating = true) {
        const auto desc = DecodeAluSourceDescriptor(insn, which);
        if (!desc.valid) {
            operand_error = "native ALU source form";
            return 255;
        }
        return Materialize(desc.kind, desc.reg, 250 + which, floating && desc.abs != 0,
                           floating && desc.neg != 0);
    }

    HalfSource GetHalfSource(u32 which) {
        if (which == 0) {
            return {insn.Bits(24, 8), insn.Bits(74, 2), insn.Bits(73, 1) != 0,
                    insn.Bits(72, 1) != 0};
        }
        const u32 form = insn.Bits(9, 3);
        const bool wide = which == 1 ? (form == 4 || form == 5) : (form == 2 || form == 3);
        if (wide) {
            const bool immediate = form == 2 || form == 4;
            const u32 reg = Materialize(immediate ? 1U : 2U, 255, 250 + which, false, false);
            return {reg, immediate ? 0U : insn.Bits(60, 2),
                    !immediate && insn.Bits(62, 1) != 0, !immediate && insn.Bits(63, 1) != 0};
        }
        const bool upper = which == 2 || form == 2 || form == 3;
        return {insn.Bits(upper ? 64 : 32, 8), insn.Bits(upper ? 81 : 60, 2),
                insn.Bits(upper ? 83 : 62, 1) != 0, insn.Bits(upper ? 84 : 63, 1) != 0};
    }

    void ExtractHalf(HalfSource source, u32 lane, u32 target) {
        const bool high = source.swizzle == 3 || (source.swizzle == 0 && lane == 1);
        EmitF2F(target, source.reg, 2, source.swizzle == 1 ? 2U : 1U,
                (u64{high} << 41) | (u64{source.negate} << 45) | (u64{source.absolute} << 49));
    }

    void Xmad(u32 target, u32 a, u32 b, u32 c, bool a_high, bool b_high, u32 mode,
              bool immediate) {
        Emit((immediate ? 0x3600000000000000ULL : 0x5b00000000000000ULL) | predicate | target |
             (u64{a} << 8) | (u64{immediate ? ((b >> (b_high ? 16 : 0)) & 0xffff) : b} << 20) |
             (u64{!immediate && b_high} << 35) | (u64{c} << 39) | (u64{mode} << 50) |
             (u64{a_high} << 53));
    }

    void MultiplyLow(u32 a, u32 b, u32 c, bool immediate) {
        Xmad(250, a, b, c, false, false, 0, immediate);
        Xmad(251, a, b, 255, true, false, 0, immediate);
        Xmad(251, a, b, 251, false, true, 0, immediate);
        EmitIscadd(DestReg(), 251, 250, 16);
    }

    void EmitLongMul64High(u32 a, u32 b, bool immediate) {
        Xmad(250, a, b, 255, false, false, 0, immediate);
        Xmad(251, a, b, 250, true, false, 2, immediate);
        Xmad(250, a, b, 251, false, true, 1, immediate);
        Xmad(252, a, b, 251, true, true, 2, immediate);
        EmitShrImm(250, 250, 16);
    }

    void EmitLongMul64Low(u32 a, u32 b, bool immediate) {
        Xmad(250, a, b, 255, false, false, 0, immediate);
        Xmad(251, a, b, 255, true, false, 0, immediate);
        Xmad(251, a, b, 251, false, true, 0, immediate);
        EmitIscadd(250, 251, 250, 16);
    }

    void RightShiftU64Low(u32 target, u32 low, u32 high, u32 shift) {
        MovImm(250, 32);
        EmitIAdd(251, 250, shift, u64{1} << 48);
        Emit(0x5c28000000000000ULL | predicate | 250 | (u64{low} << 8) | (u64{shift} << 20));
        Emit(0x5c48000000000000ULL | predicate | 251 | (u64{high} << 8) | (u64{251} << 20));
        EmitLop(250, 250, 251, (u64{1} << 41) | (u64{7} << 48));
        EmitIAdd32I(251, shift, 0xffffffe0U);
        Emit(0x5c28000000000000ULL | predicate | 251 | (u64{high} << 8) | (u64{251} << 20));
        EmitLop(target, 250, 251, (u64{1} << 41) | (u64{7} << 48));
    }

    void EmitZeroNan(u32 source) {
        Emit(0x5800000000000000ULL | predicate | 250 | (u64{source} << 8) |
             (u64{source} << 20) | (u64{7} << 39) | (u64{7} << 48));
        EmitLop(250, source, 250, u64{7} << 48);
    }

    void EmitClampFloatByte(u32 source) {
        EmitZeroNan(source);
        MovImm(252, 0);
        Emit(0x5c60000000000000ULL | predicate | 250 | (u64{250} << 8) | (u64{252} << 20) |
             (u64{15} << 39));
        MovImm(252, 0x437f0000U);
        Emit(0x5c60000000000000ULL | predicate | 250 | (u64{250} << 8) | (u64{252} << 20) |
             (u64{7} << 39));
    }

    void EmitPredicateToBool(u32 target, u32 pred_index, u32 pred_negate) {
        MovImm(target, 1);
        EmitSel(target, target, 255, pred_index, u64{pred_negate} << 42);
    }

    void EmitInvert(u32& source, u32 target) {
        EmitLop32I(target, source, 0xffffffffU, 2);
        source = target;
    }

    void EmitPackF16Pair(u64 pred, u32 target, u32 first_scratch, u32 first_src, u32 second_scratch,
                         u32 second_src, bool first_is_high) {
        Emit(0x5ca8000000000000ULL | pred | first_scratch | (u64{1} << 8) | (u64{2} << 10) |
             (u64{first_src} << 20));
        Emit(0x5ca8000000000000ULL | pred | second_scratch | (u64{1} << 8) | (u64{2} << 10) |
             (u64{second_src} << 20));
        const u32 high_reg = first_is_high ? first_scratch : second_scratch;
        const u32 low_reg = first_is_high ? second_scratch : first_scratch;
        Emit(0x5c18000000000000ULL | pred | target | (u64{high_reg} << 8) | (u64{low_reg} << 20) |
             (u64{16} << 39));
    }

    void EmitCopyTextureResults(u32 src_base, u32 components, u32 second_dest,
                                bool skip_unsplit_high = false) {
        const bool split = second_dest != 255;
        for (u32 i = 0; i < components; ++i) {
            if (!split && skip_unsplit_high && i >= 2) break;
            const u32 target = !split || i < 2 ? (dest == 255 ? 255U : DestReg() + i)
                                               : second_dest + (i - 2);
            if (target != 255) {
                MovPred(target, src_base + i);
            }
        }
    }

    void EmitFirstActiveLane(u32 ballot_pred, u32 out_pred) {
        Emit(0x50d8000000070000ULL | 250 | (u64{ballot_pred} << 39) | (u64{out_pred} << 45) |
             (u64{1} << 48));
        Emit(0x5c10000000070000ULL | 251 | (u64{250} << 8) | (u64{255} << 20) | (u64{1} << 49));
        Emit(0x5c40000000070000ULL | 250 | (u64{250} << 8) | (u64{251} << 20) | (u64{7} << 48));
        Emit(0x5c30000000070000ULL | 250 | (u64{250} << 20));
    }

    s64 DecodeBranchRelative(bool mask_low_two_bits = false) const {
        return detail::DecodeBranchRelative(insn, mask_low_two_bits);
    }
};

} // namespace detail
} // namespace Shader::Ampere
