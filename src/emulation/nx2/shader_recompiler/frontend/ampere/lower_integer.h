// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "shader_recompiler/frontend/ampere/lower_context.h"

namespace Shader::Ampere::detail {

inline StepOutcome LowerImadUniform(LoweringState& s) {
    const bool negate_c = s.opcode == 0xe24 && s.insn.Bits(63, 1) != 0;
    if ((s.insn.words[2] & ~0x080002ffU) != 0x078e0000 ||
        (s.insn.words[1] & ~(0xffU | (negate_c ? 0x80000000U : 0U)))) {
        return s.Fail("native uniform-addend multiply mode");
    }
    const u32 a = s.Operand(0, false);
    const u32 b = s.Operand(1, false);
    u32 c = s.Operand(2, false);
    if (negate_c) {
        s.Emit(0x5c10000000000000ULL | s.predicate | 252 | (u64{255} << 8) | (u64{c} << 20) |
               (u64{1} << 48));
        c = 252;
    }
    s.MultiplyLow(a, b, c, false);
    return StepOutcome::Continue;
}

inline StepOutcome LowerImadReg(LoweringState& s) {
    if (s.insn.Bits(24, 8) == 255 && s.insn.words[1] == 255 && s.insn.Bits(75, 1) &&
        (s.insn.words[2] & ~0xaffU) == 0x078e0000) {
        s.Emit(s.Base(0x5c10000000000000ULL) | (u64{255} << 8) |
               (u64{s.insn.Bits(64, 8)} << 20) | (u64{1} << 48));
        return StepOutcome::Continue;
    }
    if (s.insn.Bits(24, 8) == 255 && s.insn.words[1] == 255 &&
        (s.insn.words[2] & ~0xffU) == 0x078e0000) {
        s.Emit(s.Base(0x5c98000000000000ULL) | (u64{15} << 39) | (u64{s.insn.Bits(64, 8)} << 20));
        return StepOutcome::Continue;
    }
    if (s.insn.Bits(24, 8) == 255 && s.insn.words[1] == 255 &&
        (s.insn.words[2] & ~0x07800affU) == 0x000e0400 &&
        (!s.rewritten_uniform || s.insn.Bits(87, 3) == 7)) {
        u32 c = s.insn.Bits(64, 8);
        s.EmitPredicateToBool(250, s.insn.Bits(87, 3), s.insn.Bits(90, 1));
        if (s.insn.Bits(75, 1)) {
            s.EmitInvert(c, 251);
        }
        s.Emit(s.Base(0x5c10000000000000ULL) | (u64{c} << 8) | (u64{250} << 20));
        return StepOutcome::Continue;
    }
    if ((s.insn.words[2] & ~0x2ffU) != 0x078e0000 || (s.insn.words[1] & ~0xffU)) {
        return s.Fail("native integer register multiply mode");
    }
    s.MultiplyLow(s.insn.Bits(24, 8), s.insn.Bits(32, 8), s.insn.Bits(64, 8), false);
    return StepOutcome::Continue;
}

inline StepOutcome LowerUimadWide(LoweringState& s) {
    const u32 a = s.UniformRegister(s.insn.Bits(24, 8));
    const u32 b = s.UniformRegister(s.insn.Bits(32, 8));
    const u32 c = s.insn.Bits(64, 8);
    const u32 c_low = s.UniformRegister(c);
    const u32 c_high = c == 63 ? 255U : s.UniformRegister(c + 1);
    const u32 d_low = s.UniformRegister(s.insn.Bits(16, 8));
    const u32 d_high = s.UniformRegister(s.insn.Bits(16, 8) + 1);
    if (s.native_predicate != 7 || (s.insn.words[1] & ~0xffU) ||
        (s.insn.words[2] & ~0xffU) != 0x0f8e0000 || (s.insn.Bits(16, 8) & 1) ||
        (c != 63 && (c & 1)) || a == ~0U || b == ~0U || c_low == ~0U || c_high == ~0U ||
        d_low == ~0U || d_high == ~0U || d_low == 255) {
        return s.Fail("native uniform wide multiply mode");
    }
    s.EmitLongMul64High(a, b, false);
    s.Emit(0x5c10000000070000ULL | 253 | (u64{250} << 8) | (u64{252} << 20));
    s.EmitLongMul64Low(a, b, false);
    s.Emit(0x5c10000000070000ULL | 250 | (u64{250} << 8) | (u64{c_low} << 20) | (u64{1} << 47));
    s.Emit(0x5c10000000070000ULL | d_high | (u64{253} << 8) | (u64{c_high} << 20) | (u64{1} << 43));
    s.Emit(0x5c10000000070000ULL | d_low | (u64{250} << 8) | (u64{255} << 20));
    return StepOutcome::Continue;
}

inline StepOutcome LowerIdp2a(LoweringState& s) {
    if ((s.insn.words[2] & ~0xffU) != 0x1000 || (s.insn.words[1] & ~0xffU)) {
        return s.Fail("native packed dot-product mode");
    }
    const u32 a = s.insn.Bits(24, 8);
    const u32 b = s.insn.Bits(32, 8);
    const u32 c = s.insn.Bits(64, 8);
    for (u32 component = 0; component < 2; ++component) {
        s.Emit(0x3828000000000000ULL | s.predicate | (250 + component) | (u64{b} << 8) |
               (u64{component * 8} << 20));
        s.Emit(0x0400000000000000ULL | s.predicate | (250 + component) |
               (u64{250 + component} << 8) | (u64{0xff} << 20));
    }
    s.Xmad(252, a, 250, c, false, false, 0, false);
    s.Xmad(s.DestReg(), a, 251, 252, true, false, 0, false);
    return StepOutcome::Continue;
}

inline StepOutcome LowerImadHiWide(LoweringState& s) {
    const bool wide = s.opcode == 0x225 || s.opcode == 0x625 || s.opcode == 0x825;
    const bool immediate = s.opcode == 0x825 || s.opcode == 0x827;
    const bool signed_product = s.insn.Bits(73, 1) != 0;
    const u32 c = s.opcode == 0x625 ? 255U : s.insn.Bits(64, 8);
    const u32 carry_output = s.insn.Bits(81, 3);
    if ((s.insn.words[2] & ~0x000e02ffU) != 0x07800000 ||
        ((s.opcode == 0x225 || s.opcode == 0x227) && (s.insn.words[1] & ~0xffU)) ||
        ((s.opcode == 0xa27 || s.opcode == 0x625) && (!s.ValidCbuf() || s.insn.Bits(62, 2))) ||
        (s.opcode == 0x625 && s.insn.Bits(38, 16) > 0xfff8) || (c != 255 && (c & 1)) ||
        (wide && (s.dest == 255 || (s.dest & 1))) || (signed_product && carry_output != 7)) {
        return s.Fail("native high multiply mode");
    }
    const u32 a = s.insn.Bits(24, 8);
    const u32 b = immediate          ? s.insn.words[1]
                : s.opcode == 0xa27 ? 254U
                                    : s.insn.Bits(s.opcode == 0x625 ? 64 : 32, 8);
    if (s.opcode == 0xa27) {
        s.Emit(0x4c98000000000000ULL | s.predicate | 254 | (u64{15} << 39) | s.Cbuf());
    }
    if (signed_product) {
        const u32 b_register = immediate ? 254U : b;
        if (immediate) s.MovImm(254, b);
        s.Emit(0x3828000000000000ULL | s.predicate | 253 | (u64{a} << 8) | (u64{31} << 20) |
               (u64{1} << 48));
        s.Emit(0x5c40000000000000ULL | s.predicate | 253 | (u64{253} << 8) | (u64{b_register} << 20) |
               (u64{7} << 48));
        s.Emit(0x3828000000000000ULL | s.predicate | 252 | (u64{b_register} << 8) | (u64{31} << 20) |
               (u64{1} << 48));
        s.Emit(0x5c40000000000000ULL | s.predicate | 252 | (u64{252} << 8) | (u64{a} << 20) |
               (u64{7} << 48));
        s.Emit(0x5c10000000000000ULL | s.predicate | 253 | (u64{253} << 8) | (u64{252} << 20));
    }
    s.EmitLongMul64High(a, b, immediate);
    if (signed_product) {
        s.Emit(0x5c10000000000000ULL | s.predicate | 250 | (u64{250} << 8) | (u64{253} << 20) |
               (u64{1} << 48));
    }
    if (!wide && c == 255 && carry_output == 7) {
        s.Emit(s.Base(0x5c10000000000000ULL) | (u64{250} << 8) | (u64{252} << 20));
        return StepOutcome::Continue;
    }
    s.Emit(0x5c10000000000000ULL | s.predicate | 253 | (u64{250} << 8) | (u64{252} << 20));
    s.EmitLongMul64Low(a, b, immediate);
    u32 c_low = c;
    u32 c_high = c == 255 ? 255U : c + 1;
    if (s.opcode == 0x625) {
        s.Emit(0x4c98000000000000ULL | s.predicate | 252 | (u64{15} << 39) | s.Cbuf());
        s.Emit(0x4c98000000000000ULL | s.predicate | 254 | (u64{15} << 39) |
               (s.Cbuf() + (u64{1} << 20)));
        c_low = 252;
        c_high = 254;
    }
    const u32 high = wide ? s.DestReg() + 1 : s.DestReg();
    s.Emit(0x5c10000000000000ULL | s.predicate | 250 | (u64{250} << 8) | (u64{c_low} << 20) |
           (u64{1} << 47));
    if (carry_output == 7) {
        s.Emit(0x5c10000000000000ULL | s.predicate | high | (u64{253} << 8) | (u64{c_high} << 20) |
               (u64{1} << 43));
        if (wide) {
            s.Emit(s.Base(0x5c10000000000000ULL) | (u64{250} << 8) | (u64{255} << 20));
        }
        return StepOutcome::Continue;
    }
    s.Emit(0x5c10000000000000ULL | s.predicate | 251 | (u64{255} << 8) | (u64{255} << 20) |
           (u64{1} << 43));
    s.Emit(0x5c10000000000000ULL | s.predicate | 253 | (u64{253} << 8) | (u64{c_high} << 20) |
           (u64{1} << 47));
    s.Emit(0x5c10000000000000ULL | s.predicate | 254 | (u64{255} << 8) | (u64{255} << 20) |
           (u64{1} << 43));
    s.Emit(0x5c10000000000000ULL | s.predicate | 253 | (u64{253} << 8) | (u64{251} << 20) |
           (u64{1} << 47));
    s.Emit(0x5c10000000000000ULL | s.predicate | 254 | (u64{254} << 8) | (u64{255} << 20) |
           (u64{1} << 43));
    s.Emit(0x5c98000000000000ULL | s.predicate | high | (u64{253} << 20) | (u64{15} << 39));
    if (wide) {
        s.Emit(s.Base(0x5c98000000000000ULL) | (u64{250} << 20) | (u64{15} << 39));
    }
    s.Emit(0x5b60000000000000ULL | s.predicate | 7 | (u64{carry_output} << 3) | (u64{254} << 8) |
           (u64{255} << 20) | (u64{7} << 39) | (u64{5} << 49));
    return StepOutcome::Continue;
}

inline StepOutcome LowerImadMov(LoweringState& s) {
    if (s.opcode == 0x624 && s.insn.Bits(24, 8) == 255 &&
        (s.insn.words[2] & ~0x07800000U) == 0x000e06ffU) {
        const u32 source = s.Operand(2, false);
        s.EmitPredicateToBool(250, s.insn.Bits(87, 3), s.insn.Bits(90, 1));
        s.Emit(s.Base(0x5c10000000000000ULL) | (u64{source} << 8) | (u64{250} << 20));
        return StepOutcome::Continue;
    }
    if (s.insn.Bits(24, 8) != 255 || s.insn.Bits(64, 8) != 255 || s.insn.words[2] != 0x078e00ff) {
        if ((s.insn.words[2] & ~0x2ffU) != 0x078e0000 ||
            (s.opcode == 0x624 && s.insn.Bits(62, 2))) {
            return s.Fail("native multiply wide addend mode");
        }
        const u32 a = s.Operand(0, false);
        const u32 b = s.Operand(1, false);
        const u32 c = s.Operand(2, false);
        s.MultiplyLow(a, b, c, false);
        return StepOutcome::Continue;
    }
    if (s.opcode == 0x624) {
        if (!s.ValidCbuf() || s.insn.Bits(62, 2)) {
            return s.Fail("native integer move constant buffer");
        }
        s.Emit(s.Base(0x4c98000000000000ULL) | (u64{15} << 39) | s.Cbuf());
    } else {
        s.Emit(s.Base(0x0100000000000000ULL) | (u64{15} << 12) | (u64{s.insn.words[1]} << 20));
    }
    return StepOutcome::Continue;
}

inline StepOutcome LowerImadImm(LoweringState& s) {
    const bool negate_c = s.insn.Bits(75, 1) != 0;
    if (s.insn.words[1] == 1 && (s.insn.words[2] & ~(0x07800800U | 0xffU)) == 0x000e0600U) {
        u32 c = s.insn.Bits(64, 8);
        s.EmitPredicateToBool(252, s.insn.Bits(87, 3), s.insn.Bits(90, 1));
        if (negate_c) {
            s.EmitInvert(c, 251);
        }
        s.Emit(0x5c10000000000000ULL | s.predicate | 250 | (u64{s.insn.Bits(24, 8)} << 8) |
               (u64{c} << 20));
        s.Emit(s.Base(0x5c10000000000000ULL) | (u64{250} << 8) | (u64{252} << 20));
        return StepOutcome::Continue;
    }
    if (s.insn.words[1] == 1 && (s.insn.words[2] & 0xfffff700U) == 0x078e0200) {
        s.Emit(s.Base(0x5c10000000000000ULL) | (u64{s.insn.Bits(24, 8)} << 8) |
               (u64{s.insn.Bits(64, 8)} << 20) | (u64{negate_c} << 48));
        return StepOutcome::Continue;
    }
    const u32 multiplier = s.insn.words[1];
    if (s.insn.Bits(64, 8) == 255 && !negate_c && multiplier > 1 &&
        !(multiplier & (multiplier - 1)) && (s.insn.words[2] & ~0x2ffU) == 0x078e0000) {
        u32 shift = 0;
        while ((1U << shift) != multiplier) ++shift;
        s.Emit(s.Base(0x3848000000000000ULL) | (u64{s.insn.Bits(24, 8)} << 8) |
               (u64{shift} << 20));
        return StepOutcome::Continue;
    }
    if (s.insn.words[1] == 48 && s.insn.words[2] == 0x078e02ff) {
        const u64 source = s.insn.Bits(24, 8);
        s.Emit(0x5c18000000000000ULL | s.predicate | 250 | (source << 8) | (source << 20) |
               (u64{1} << 39));
        s.Emit(s.Base(0x3848000000000000ULL) | (u64{250} << 8) | (u64{4} << 20));
        return StepOutcome::Continue;
    }
    if ((s.insn.words[2] & ~0xaffU) != 0x078e0000) {
        return s.Fail("native integer multiply mode");
    }
    u32 c = s.insn.Bits(64, 8);
    if (negate_c && c != 255) {
        s.Emit(0x5c10000000000000ULL | s.predicate | 252 | (u64{255} << 8) | (u64{c} << 20) |
               (u64{1} << 48));
        c = 252;
    }
    s.MultiplyLow(s.insn.Bits(24, 8), s.insn.words[1], c, true);
    return StepOutcome::Continue;
}

inline StepOutcome LowerUshfImm(LoweringState& s) {
    const u32 dst = s.insn.Bits(16, 8);
    const u32 low = s.insn.Bits(24, 8);
    const u32 high = s.insn.Bits(64, 8);
    const u32 dst_reg = s.UniformRegister(dst);
    const u32 low_reg = s.UniformRegister(low);
    const u32 high_reg = s.UniformRegister(high);
    const bool dst_ok = dst != 63 && dst_reg != ~0U;
    const bool low_ok = low != 63 && low_reg != ~0U;
    const bool high_ok = high != 63 && high_reg != ~0U;
    if (dst_ok && low_reg != ~0U && high_reg != ~0U && s.insn.words[2] == (0x08001200U | high)) {
        s.MovImm(252, s.insn.words[1]);
        s.RightShiftU64Low(dst_reg, low_reg, high_reg, 252);
        return StepOutcome::Continue;
    }
    if (s.insn.words[2] == (0x08011400U | high) && low == 63 && high_ok && dst_ok &&
        s.insn.words[1] <= 32) {
        s.Emit(0x3828000000000000ULL | s.predicate | dst_reg | (u64{high_reg} << 8) |
               (u64{s.insn.words[1]} << 20) | (u64{1} << 48));
        return StepOutcome::Continue;
    }
    const bool right_low = s.insn.words[2] == 0x0800163f && low_ok;
    const bool right_high = s.insn.words[2] == (0x08011600U | high) && low == 63 && high_ok;
    if ((right_low || right_high) && dst_ok && s.insn.words[1] <= 32) {
        s.Emit(0x3828000000000000ULL | s.predicate | dst_reg |
               (u64{right_high ? high_reg : low_reg} << 8) | (u64{s.insn.words[1]} << 20));
        return StepOutcome::Continue;
    }
    const bool high_result = s.insn.words[2] == (0x08010600U | high) && low == 63 && high_ok;
    const bool low_result = s.insn.words[2] == 0x0800063f && low_ok;
    if (!dst_ok || s.insn.words[1] > 32 || (!high_result && !low_result)) {
        return s.Fail("native uniform shift mode");
    }
    s.Emit(0x3848000000000000ULL | s.predicate | dst_reg |
           (u64{high_result ? high_reg : low_reg} << 8) | (u64{s.insn.words[1]} << 20));
    return StepOutcome::Continue;
}

inline StepOutcome LowerShfReg(LoweringState& s) {
    const u32 low = s.insn.Bits(24, 8);
    const u32 high = s.insn.Bits(64, 8);
    const bool constant = s.opcode == 0xa19;
    const u32 shift = s.opcode == 0xc19 ? s.UniformRegister(s.insn.Bits(32, 8))
                    : constant          ? 251U
                                        : s.insn.Bits(32, 8);
    const bool shift_operand =
        constant ? s.ValidCbuf() && !s.insn.Bits(62, 2) : s.insn.words[1] <= 255;
    const auto load_shift = [&] {
        if (constant) s.Materialize(2, 0, 251, false, false);
    };
    const bool right = s.insn.Bits(76, 1) != 0;
    const bool high_result = s.insn.Bits(80, 1) != 0;
    if (s.opcode == 0x219 && shift_operand && (s.insn.words[2] & ~0xffU) == 0x00001200U) {
        s.RightShiftU64Low(s.DestReg(), low, high, shift);
        return StepOutcome::Continue;
    }
    const u32 u_mask = s.opcode == 0xc19 ? 0x08000000U : 0U;
    if (right && high_result && low == 255 && s.insn.Bits(73, 2) == 2 && shift_operand &&
        shift != ~0U && (s.insn.words[2] & ~(0x000118ffU | u_mask)) == 0x00000400U) {
        load_shift();
        s.Emit(s.Base(0x5c28000000000000ULL) | (u64{high} << 8) | (u64{shift} << 20) |
               (u64{1} << 48) | (u64{s.insn.Bits(75, 1)} << 39));
        return StepOutcome::Continue;
    }
    if (right && !high_result && high == 255 && s.insn.Bits(73, 2) == 3 && shift != ~0U &&
        shift_operand && (s.insn.words[2] & ~(0x000118ffU | u_mask)) == 0x00000600U) {
        load_shift();
        s.Emit(s.Base(0x5c28000000000000ULL) | (u64{low} << 8) | (u64{shift} << 20) |
               (u64{s.insn.Bits(75, 1)} << 39));
        return StepOutcome::Continue;
    }
    if (!shift_operand || s.insn.Bits(73, 2) != 3 || shift == ~0U ||
        (s.insn.words[2] & ~(0x000118ffU | u_mask)) != 0x00000600U ||
        (right ? (!high_result || low != 255) : (high_result || high != 255))) {
        return s.Fail("native register shift mode");
    }
    load_shift();
    s.Emit(s.Base(right ? 0x5cf8000000000000ULL : 0x5bf8000000000000ULL) |
           (u64{right ? high : 255U} << 8) | (u64{shift} << 20) |
           (u64{right ? 255U : low} << 39) | (u64{s.insn.Bits(75, 1)} << 50));
    return StepOutcome::Continue;
}

inline StepOutcome LowerShfImm(LoweringState& s) {
    const bool is_signed = s.insn.Bits(73, 2) == 2;
    if (!s.insn.Bits(80, 1) && s.insn.Bits(76, 1) && s.insn.Bits(73, 2) == 1 &&
        !s.insn.Bits(75, 1) && s.insn.words[1] <= 32) {
        s.Emit(s.Base(0x38f8000000000000ULL) | (u64{s.insn.Bits(24, 8)} << 8) |
               (u64{s.insn.words[1]} << 20) | (u64{s.insn.Bits(64, 8)} << 39));
        return StepOutcome::Continue;
    }
    if (!s.insn.Bits(80, 1) && !s.insn.Bits(76, 1) && s.insn.Bits(64, 8) == 255 &&
        s.insn.Bits(73, 2) == 3 && !s.insn.Bits(75, 1) && s.insn.words[1] <= 32) {
        s.Emit(s.Base(0x3848000000000000ULL) | (u64{s.insn.Bits(24, 8)} << 8) |
               (u64{s.insn.words[1]} << 20));
        return StepOutcome::Continue;
    }
    if (!s.insn.Bits(80, 1) && s.insn.Bits(76, 1) && s.insn.Bits(64, 8) == 255 &&
        (s.insn.Bits(73, 2) == 3 || is_signed) && !s.insn.Bits(75, 1) && s.insn.words[1] <= 32) {
        s.Emit(s.Base(0x3828000000000000ULL) | (u64{s.insn.Bits(24, 8)} << 8) |
               (u64{s.insn.words[1]} << 20));
        return StepOutcome::Continue;
    }
    if ((s.insn.Bits(73, 2) != 3 && !is_signed) || s.insn.Bits(75, 1) || !s.insn.Bits(80, 1) ||
        s.insn.words[1] > 32) {
        return s.Fail("native funnel-shift mode");
    }
    const u32 low = s.insn.Bits(24, 8);
    const u32 high = s.insn.Bits(64, 8);
    const u32 shift = s.insn.words[1];
    if (s.insn.Bits(76, 1)) {
        if (low != 255) {
            return s.Fail("native nonzero low right-shift word");
        }
        s.Emit(s.Base(0x3828000000000000ULL) | (u64{high} << 8) | (u64{shift} << 20) |
               (u64{is_signed} << 48));
    } else {
        if (is_signed) {
            return s.Fail("native signed left funnel shift");
        }
        s.Emit(s.Base(0x36f8000000000000ULL) | (u64{low} << 8) | (u64{high} << 39) |
               (u64{shift} << 20));
    }
    return StepOutcome::Continue;
}

inline StepOutcome LowerPrmt(LoweringState& s) {
    if (s.insn.words[1] > 0xffff || (s.insn.words[2] & ~0xffU)) {
        return s.Fail("native permutation mode");
    }
    const u32 pattern = s.insn.words[1];
    if (pattern != 0x5410 && pattern != 0x5432 && pattern != 0x7610 && pattern != 0x7632) {
        const u32 a = s.insn.Bits(24, 8);
        const u32 c = s.insn.Bits(64, 8);
        if (a >= 250 && a != 255) {
            return s.Fail("native permutation source");
        }
        s.MovImm(250, 0);
        for (u32 i = 0; i < 4; ++i) {
            const u32 select = (pattern >> (i * 4)) & 0xf;
            const u32 source = select & 4 ? c : a;
            const u32 position = (select & 3) * 8;
            s.Emit(0x3800000000000000ULL | s.predicate | 251 | (u64{source} << 8) |
                   (u64{select & 8 ? (position + 7) | (1U << 8) : position | (8U << 8)} << 20) |
                   (u64{(select >> 3) & 1} << 48));
            s.Emit(0x36f0000000000000ULL | s.predicate | 250 | (u64{251} << 8) |
                   (u64{(i * 8) | (8U << 8)} << 20) | (u64{250} << 39));
        }
        s.Emit(s.Base(0x5c10000000000000ULL) | (u64{250} << 8) | (u64{255} << 20));
        return StepOutcome::Continue;
    }
    const u32 a = s.insn.Bits(24, 8);
    const u32 b = s.insn.Bits(64, 8);
    if (pattern != 0x5432 && pattern != 0x7632) {
        s.Emit(0x0400000000000000ULL | s.predicate | 250 | (u64{a} << 8) | (u64{0xffff} << 20));
    } else {
        s.Emit(0x3828000000000000ULL | s.predicate | 250 | (u64{a} << 8) | (u64{16} << 20));
    }
    if (pattern == 0x7610 || pattern == 0x7632) {
        s.Emit(0x0400000000000000ULL | s.predicate | 251 | (u64{b} << 8) |
               (u64{0xffff0000} << 20));
        s.Emit(s.Base(0x5c10000000000000ULL) | (u64{250} << 8) | (u64{251} << 20));
    } else {
        s.Emit(s.Base(0x5c18000000000000ULL) | (u64{b} << 8) | (u64{250} << 20) | (u64{16} << 39));
    }
    return StepOutcome::Continue;
}

inline StepOutcome LowerConstLea(LoweringState& s) {
    if ((s.insn.words[2] & ~(0x0780f800U | 0xffU)) == 0x000f0400U && !s.insn.Bits(62, 2)) {
        const u32 b = s.Operand(1, false);
        s.Emit(0x36f8000000000000ULL | s.predicate | 250 | (u64{s.insn.Bits(24, 8)} << 8) |
               (u64{s.insn.Bits(64, 8)} << 39) | (u64{s.insn.Bits(75, 5)} << 20));
        s.EmitPredicateToBool(252, s.insn.Bits(87, 3), s.insn.Bits(90, 1));
        s.Emit(0x5c10000000000000ULL | s.predicate | 250 | (u64{250} << 8) | (u64{b} << 20));
        s.Emit(s.Base(0x5c10000000000000ULL) | (u64{250} << 8) | (u64{252} << 20));
        return StepOutcome::Continue;
    }
    if ((s.insn.words[2] & ~(0x07800000U | 0x0000f800U)) == 0x000f06ffU && !s.insn.Bits(62, 2) &&
        s.insn.Bits(75, 5) != 0) {
        const u32 b = s.Operand(1, false);
        s.Emit(0x3828000000000000ULL | s.predicate | 250 | (u64{s.insn.Bits(24, 8)} << 8) |
               (u64{32 - s.insn.Bits(75, 5)} << 20) | (u64{1} << 48));
        s.EmitPredicateToBool(252, s.insn.Bits(87, 3), s.insn.Bits(90, 1));
        s.Emit(0x5c10000000000000ULL | s.predicate | 250 | (u64{250} << 8) | (u64{b} << 20));
        s.Emit(s.Base(0x5c10000000000000ULL) | (u64{250} << 8) | (u64{252} << 20));
        return StepOutcome::Continue;
    }
    if (s.insn.Bits(80, 1) && !s.insn.Bits(72, 1) && !s.insn.Bits(74, 1) &&
        s.insn.Bits(81, 3) == 7 && s.insn.Bits(64, 8) == 255 && !s.insn.Bits(62, 2) &&
        s.insn.Bits(75, 5) != 0) {
        const u32 b = s.Operand(1, false);
        s.Emit(0x3828000000000000ULL | s.predicate | 250 | (u64{s.insn.Bits(24, 8)} << 8) |
               (u64{32 - s.insn.Bits(75, 5)} << 20) | (u64{s.insn.Bits(73, 1)} << 48));
        s.Emit(s.Base(0x5c10000000000000ULL) | (u64{250} << 8) | (u64{b} << 20));
        return StepOutcome::Continue;
    }
    if (s.insn.Bits(72, 1) || s.insn.Bits(74, 1) || s.insn.Bits(80, 1) || s.insn.Bits(62, 2)) {
        return s.Fail("native constant LEA carry mode");
    }
    const u32 b = s.Operand(1, false);
    s.Emit(s.Base(0x5c18000000000000ULL) | (u64{s.insn.Bits(24, 8)} << 8) | (u64{b} << 20) |
           (u64{s.insn.Bits(75, 5)} << 39));
    if (s.insn.Bits(81, 3) != 7) {
        s.Emit(0x5b60000000000000ULL | s.predicate | 7 | (u64{s.insn.Bits(81, 3)} << 3) |
               (s.dest << 8) | (u64{b} << 20) | (u64{7} << 39) | (u64{1} << 49));
    }
    return StepOutcome::Continue;
}

inline StepOutcome LowerLea(LoweringState& s) {
    if (s.insn.Bits(80, 1)) {
        const bool extended = s.insn.Bits(74, 1) != 0;
        const u32 high = s.insn.Bits(64, 8);
        if (s.insn.Bits(72, 1) || s.insn.Bits(81, 3) != 7 || (high != 255 && s.insn.Bits(73, 1)) ||
            (s.opcode == 0x211 && (s.insn.Bits(62, 1) || (s.insn.Bits(63, 1) && extended))) ||
            (s.opcode == 0xc11 && (s.insn.words[1] & ~0x3fU))) {
            return s.Fail("native high effective address mode");
        }
        u32 b = s.opcode == 0xc11 ? s.UniformRegister(s.insn.Bits(32, 8)) : s.insn.Bits(32, 8);
        if (b == ~0U) return s.Fail("native uniform LEA register");
        if (s.opcode == 0x811) {
            b = s.insn.words[1] ? 251U : 255U;
            if (b == 251) s.MovImm(251, s.insn.words[1]);
        }
        const u64 shift = (u64{32 - s.insn.Bits(75, 5)} << 20) | (u64{s.insn.Bits(73, 1)} << 48);
        const auto high_word = [&](u64 target) {
            if (high == 255) {
                s.Emit(target | 0x3828000000000000ULL | (u64{s.insn.Bits(24, 8)} << 8) | shift);
            } else {
                s.Emit(target | 0x36f8000000000000ULL | (u64{s.insn.Bits(24, 8)} << 8) |
                       (u64{high} << 39) | (u64{s.insn.Bits(75, 5)} << 20));
            }
        };
        if (b == 255 && !extended) {
            high_word(s.Base(0));
            return StepOutcome::Continue;
        }
        high_word(s.predicate | 250);
        if (extended) {
            s.EmitPredicateToBool(252, s.insn.Bits(87, 3), s.insn.Bits(90, 1));
            s.Emit(0x5c10000000000000ULL | s.predicate | 250 | (u64{250} << 8) | (u64{252} << 20));
        }
        s.Emit(s.Base(0x5c10000000000000ULL) | (u64{250} << 8) | (u64{b} << 20) |
               (u64{s.opcode == 0x211 ? s.insn.Bits(63, 1) : 0U} << 48));
        return StepOutcome::Continue;
    }
    const u32 carry_out = s.insn.Bits(81, 3);
    if (s.insn.Bits(72, 1) || s.insn.Bits(74, 1) || s.insn.Bits(80, 1) ||
        (carry_out != 7 && ((s.opcode != 0x811 && s.insn.Bits(63, 1)) ||
                            (s.rewritten_uniform &&
                             (s.opcode != 0x211 || (!LowerExtended() && carry_out > 1))))) ||
        (s.opcode == 0x211 && s.insn.Bits(62, 1)) ||
        (s.opcode == 0xc11 && (s.insn.words[1] & ~0x8000003fU))) {
        return s.Fail("native LEA carry/high mode");
    }
    u32 b = s.opcode == 0xc11 ? s.UniformRegister(s.insn.Bits(32, 8)) : s.insn.Bits(32, 8);
    if (b == ~0U) return s.Fail("native uniform LEA register");
    if (s.opcode == 0x811) {
        s.MovImm(251, s.insn.words[1]);
        b = 251;
    }
    if (carry_out != 7) {
        const u32 target = s.rewritten_uniform ? 6 - carry_out : carry_out;
        const u32 mask = 1U << target;
        s.Emit(0x5c18000000000000ULL | s.predicate | 250 | (u64{s.insn.Bits(24, 8)} << 8) |
               (u64{b} << 20) | (u64{s.insn.Bits(75, 5)} << 39));
        if (s.rewritten_uniform) s.SavePredicate(mask);
        s.Emit(0x5b60000000000000ULL | s.predicate | 7 | (u64{target} << 3) | (u64{250} << 8) |
               (u64{b} << 20) | (u64{7} << 39) | (u64{1} << 49));
        if (s.rewritten_uniform) {
            s.MergePredicateToUniform(mask);
            s.RestorePredicate(mask);
        }
        s.Emit(s.Base(0x5c98000000000000ULL) | (u64{15} << 39) | (u64{250} << 20));
        return StepOutcome::Continue;
    }
    s.Emit(s.Base(0x5c18000000000000ULL) | (u64{s.insn.Bits(24, 8)} << 8) | (u64{b} << 20) |
           (u64{s.insn.Bits(75, 5)} << 39) |
           (u64{s.opcode != 0x811 ? s.insn.Bits(63, 1) : 0U} << 48));
    return StepOutcome::Continue;
}

inline StepOutcome LowerIadd3SimpleCarry(LoweringState& s) {
    const bool carry_in = s.insn.Bits(74, 1) != 0;
    const u32 carry_out = s.insn.Bits(81, 3);
    const u32 a = s.insn.Bits(24, 8);
    if ((carry_in && carry_out != 7) || (s.opcode == 0x210 && (s.insn.words[1] & ~0xffU))) {
        return s.Fail("native integer carry mode");
    }
    if (s.opcode == 0x810) {
        s.Emit(0x1c00000000000000ULL | s.predicate | 250 | (u64{a} << 8) |
               (u64{s.insn.words[1]} << 20));
    } else {
        s.Emit(0x5c10000000000000ULL | s.predicate | 250 | (u64{a} << 8) |
               (u64{s.insn.Bits(32, 8)} << 20));
    }
    // When guarded_uniform is active, R253 holds the saved guard predicate; use R254 instead.
    const u32 scratch_reg = s.guarded_uniform ? 254U : 253U;
    if (!carry_in) {
        const u32 target = s.rewritten_uniform ? 6 - carry_out : carry_out;
        const u32 mask = 1U << target;
        if (s.rewritten_uniform) s.SavePredicate(mask, scratch_reg);
        s.Emit(0x5b60000000000000ULL | s.predicate | 7 | (u64{target} << 3) | (u64{250} << 8) |
               (u64{a} << 20) | (u64{7} << 39) | (u64{1} << 49));
        if (s.rewritten_uniform) {
            s.MergePredicateToUniform(mask);
            s.RestorePredicate(mask, scratch_reg);
        }
        s.Emit(s.Base(0x5c98000000000000ULL) | (u64{15} << 39) | (u64{250} << 20));
        return StepOutcome::Continue;
    }
    const u32 condition = s.insn.Bits(87, 3);
    const u32 source = s.rewritten_uniform && condition != 7 ? 6 - condition : condition;
    const u32 mask = 1U << source;
    const bool swap_carry =
        s.rewritten_uniform && condition != 7 && !(s.guarded_uniform && source == s.guard_slot);
    s.MovImm(252, 1);
    if (swap_carry) {
        s.SavePredicate(mask, scratch_reg);
        s.LoadPredicateFromUniform(mask);
    }
    s.Emit(0x5ca0000000000000ULL | s.predicate | 251 | (u64{252} << 8) | (u64{255} << 20) |
           (u64{source} << 39) | (u64{s.insn.Bits(90, 1)} << 42));
    if (swap_carry) s.RestorePredicate(mask, scratch_reg);
    s.Emit(s.Base(0x5c10000000000000ULL) | (u64{250} << 8) | (u64{251} << 20));
    return StepOutcome::Continue;
}

inline StepOutcome LowerIadd3ThreeInputCarry(LoweringState& s, bool extended, bool negate_a,
                                            bool negate_b, bool negate_c) {
    const u32 first_output = s.insn.Bits(81, 3);
    const u32 second_output = s.insn.Bits(84, 3);
    if (s.rewritten_uniform || s.guarded_uniform || s.insn.Bits(73, 1) || s.insn.Bits(76, 1) ||
        (first_output != 7 && first_output == second_output) ||
        (!extended && (s.insn.Bits(77, 4) != 15 || s.insn.Bits(87, 4) != 15)) ||
        (s.opcode == 0x210 && (s.insn.words[1] & ~0x800000ffU)) ||
        (s.opcode == 0xa10 && s.insn.Bits(62, 1)) ||
        (s.opcode == 0xc10 && (s.insn.words[1] & ~0x8000003fU))) {
        return s.Fail("native three-input carry mode");
    }
    u32 a = s.insn.Bits(24, 8);
    u32 b = s.Operand(1, false);
    u32 c = s.insn.Bits(64, 8);
    if (negate_a) s.EmitInvert(a, 250);
    if (negate_b) s.EmitInvert(b, 251);
    if (negate_c) s.EmitInvert(c, 252);
    const auto accumulate = [&](u32 source) {
        s.Emit(0x5c10000000000000ULL | s.predicate | 253 | (u64{253} << 8) | (u64{source} << 20) |
               (u64{1} << 47));
        s.Emit(0x5c10000000000000ULL | s.predicate | 254 | (u64{254} << 8) | (u64{255} << 20) |
               (u64{1} << 43));
    };
    s.Emit(0x5c10000000000000ULL | s.predicate | 253 | (u64{a} << 8) | (u64{b} << 20) |
           (u64{1} << 47));
    s.Emit(0x5c10000000000000ULL | s.predicate | 254 | (u64{255} << 8) | (u64{255} << 20) |
           (u64{1} << 43));
    accumulate(c);
    if (extended) {
        for (const u32 carry : {s.insn.Bits(87, 4), s.insn.Bits(77, 4)}) {
            if (carry == 15) continue;
            s.MovImm(250, 1);
            if (carry != 7) {
                s.Emit(0x5ca0000000000000ULL | s.predicate | 250 | (u64{250} << 8) |
                       (u64{255} << 20) | (u64{carry & 7} << 39) | (u64{carry >> 3} << 42));
            }
            accumulate(250);
        }
    } else if (const u32 ones = u32{negate_a} + u32{negate_b} + u32{negate_c}) {
        s.MovImm(250, ones);
        accumulate(250);
    }
    if (s.dest != 255) {
        s.Emit(s.Base(0x5c98000000000000ULL) | (u64{253} << 20) | (u64{15} << 39));
    }
    const bool guard_first =
        (s.native_predicate & 7) != 7 && first_output == (s.native_predicate & 7);
    for (const u32 output : {guard_first ? 1U : 0U, guard_first ? 0U : 1U}) {
        const u32 target = output ? second_output : first_output;
        if (target == 7) continue;
        s.MovImm(250, output + 1);
        s.Emit(0x5b60000000000000ULL | s.predicate | 7 | (u64{target} << 3) | (u64{254} << 8) |
               (u64{250} << 20) | (u64{7} << 39) | (u64{6} << 49));
    }
    return StepOutcome::Continue;
}

inline StepOutcome LowerIadd3(LoweringState& s) {
    if ((s.opcode == 0x210 || s.opcode == 0x810) && s.insn.Bits(64, 8) == 255 &&
        !s.insn.Bits(73, 1) && !s.insn.Bits(75, 2) && s.insn.Bits(84, 3) == 7 &&
        s.insn.Bits(77, 4) == 15 && !s.insn.Bits(72, 1) &&
        (s.insn.Bits(81, 3) != 7 || s.insn.Bits(74, 1)) &&
        (s.opcode == 0x810 || !s.insn.Bits(63, 1))) {
        return LowerIadd3SimpleCarry(s);
    }
    const bool extended = s.insn.Bits(74, 1) != 0;
    const bool negate_a = s.insn.Bits(72, 1) != 0;
    const bool negate_b = s.opcode != 0x810 && s.insn.Bits(63, 1) != 0;
    const bool negate_c = s.insn.Bits(75, 1) != 0;
    if ((extended || s.insn.Bits(81, 6) != 0x3f) &&
        (s.insn.Bits(64, 8) != 255 || s.insn.Bits(84, 3) != 7 || negate_a || negate_b ||
         negate_c || (extended && s.insn.Bits(77, 4) != 15))) {
        return LowerIadd3ThreeInputCarry(s, extended, negate_a, negate_b, negate_c);
    }
    if ((s.opcode == 0xa10 || s.opcode == 0xc10) && s.insn.Bits(81, 3) != 7) {
        if (s.insn.Bits(64, 8) != 255 || s.insn.Bits(73, 4) || s.insn.Bits(84, 7) != 0x7f ||
            s.insn.Bits(77, 4) != 15 || s.insn.Bits(63, 1) || s.insn.Bits(72, 1) ||
            (s.opcode == 0xc10 && (s.insn.words[1] & ~0x3fU))) {
            return s.Fail("native constant add carry mode");
        }
        const u32 b = s.Operand(1, false);
        s.Emit(s.Base(0x5c10000000000000ULL) | (u64{s.insn.Bits(24, 8)} << 8) | (u64{b} << 20));
        s.Emit(0x5b60000000000000ULL | s.predicate | 7 | (u64{s.insn.Bits(81, 3)} << 3) |
               (s.dest << 8) | (u64{b} << 20) | (u64{7} << 39) | (u64{1} << 49));
        return StepOutcome::Continue;
    }
    if ((s.opcode == 0xa10 || s.opcode == 0xc10) && s.insn.Bits(74, 1)) {
        if ((s.insn.words[2] & ~(0x07800000U | (s.opcode == 0xc10 ? 0x08000000U : 0U))) !=
                0x007fe4ffU ||
            (s.opcode == 0xc10 && (s.insn.words[1] & ~0x3fU))) {
            return s.Fail("native extended constant add mode");
        }
        const u32 a = s.insn.Bits(24, 8);
        const u32 b = s.Operand(1, false);
        s.EmitPredicateToBool(250, s.insn.Bits(87, 3), s.insn.Bits(90, 1));
        if (a != 255) {
            s.Emit(0x5c10000000000000ULL | s.predicate | 250 | (u64{a} << 8) | (u64{250} << 20));
        }
        s.Emit(s.Base(0x5c10000000000000ULL) | (u64{b} << 8) | (u64{250} << 20));
        return StepOutcome::Continue;
    }
    if (s.insn.Bits(64, 8) != 255 && (s.insn.Bits(73, 4) & ~4U) == 0 &&
        s.insn.Bits(77, 7) == 0x7f && s.insn.Bits(84, 7) == 0x7f) {
        const u32 b = s.Operand(1, false);
        s.Emit(0x5c10000000000000ULL | s.predicate | 250 | (u64{s.insn.Bits(24, 8)} << 8) |
               (u64{b} << 20) | (u64{negate_b} << 48) | (u64{negate_a} << 49));
        s.Emit(s.Base(0x5c10000000000000ULL) | (u64{250} << 8) | (u64{s.insn.Bits(64, 8)} << 20) |
               (u64{s.insn.Bits(75, 1)} << 48));
        return StepOutcome::Continue;
    }
    if (s.insn.Bits(64, 8) != 255 || s.insn.Bits(73, 4) || s.insn.Bits(77, 7) != 0x7f ||
        s.insn.Bits(84, 7) != 0x7f) {
        return s.Fail("native integer carry/third source");
    }
    if (s.opcode == 0xa10 || s.opcode == 0xc10) {
        if (s.opcode == 0xc10 && (s.insn.words[1] & ~0x8000003fU)) {
            return s.Fail("native uniform add operand");
        }
        const u32 b = s.Operand(1, false);
        s.Emit(s.Base(0x5c10000000000000ULL) | (u64{s.insn.Bits(24, 8)} << 8) | (u64{b} << 20) |
               (u64{s.insn.Bits(63, 1)} << 48) | (u64{s.insn.Bits(72, 1)} << 49));
    } else if (s.opcode == 0x210) {
        if (s.insn.words[1] & ~0x800000ffU) {
            return s.Fail("native integer add register modifiers");
        }
        s.Emit(s.Base(0x5c10000000000000ULL) | (u64{s.insn.Bits(24, 8)} << 8) |
               (u64{s.insn.Bits(32, 8)} << 20) | (u64{s.insn.Bits(63, 1)} << 48) |
               (u64{s.insn.Bits(72, 1)} << 49));
    } else {
        s.Emit(s.Base(0x1c00000000000000ULL) | (u64{s.insn.Bits(24, 8)} << 8) |
               (u64{s.insn.words[1]} << 20) | (u64{s.insn.Bits(72, 1)} << 56));
    }
    return StepOutcome::Continue;
}

inline StepOutcome LowerLop3(LoweringState& s) {
    const u32 lut = s.insn.Bits(72, 8);
    const u32 pred_target = s.insn.Bits(81, 3);
    if (s.insn.Bits(80, 1) || s.insn.Bits(87, 4) != 15 ||
        (s.opcode == 0x212 && s.insn.Bits(40, 24)) ||
        (s.opcode == 0xa12 && s.insn.Bits(62, 2))) {
        return s.Fail("native LUT/predicate mode");
    }
    u32 b = 255;
    if (s.opcode == 0x212) {
        b = s.insn.Bits(32, 8);
    } else if (s.opcode == 0x812) {
        s.MovImm(251, s.insn.words[1]);
        b = 251;
    } else if (s.opcode == 0xc12) {
        b = s.UniformRegister(s.insn.Bits(32, 8));
        if (b == ~0U) return s.Fail("native uniform logic source");
    } else {
        b = s.Operand(1, false);
    }
    const u32 a = s.insn.Bits(24, 8);
    const u32 c = s.insn.Bits(64, 8);
    s.Emit(0x5be0000000000000ULL | s.predicate | s.dest | (u64{a} << 8) | (u64{b} << 20) |
           (u64{lut} << 28) | (u64{pred_target == 7 ? 0U : 3U} << 36) | (u64{c} << 39) |
           (u64{pred_target} << 48));
    return StepOutcome::Continue;
}

inline StepOutcome LowerImnmx(LoweringState& s) {
    if ((s.insn.words[2] & ~(0x04000200U | (s.opcode == 0xc17 ? 0x08000000U : 0U))) !=
            0x03800000 ||
        (s.opcode == 0x817 && s.insn.words[1] > 0x7ffffU && s.insn.words[1] < 0xfff80000U) ||
        (s.opcode != 0xa17 && s.opcode != 0x817 && s.insn.words[1] > 255U) ||
        (s.opcode == 0xa17 && (!s.ValidCbuf() || s.insn.Bits(62, 2)))) {
        return s.Fail("native integer min/max mode");
    }
    const u32 source = s.opcode == 0xc17 ? s.UniformRegister(s.insn.words[1])
                     : s.opcode == 0xa17 ? s.Operand(1, false)
                     : s.opcode == 0x817 ? (s.insn.words[1] & 0x7ffffU)
                                         : s.insn.words[1];
    if (source == ~0U) return s.Fail("native uniform min/max operand");
    s.Emit(s.Base(s.opcode == 0x817 ? 0x3820000000000000ULL : 0x5c20000000000000ULL) |
           (u64{s.insn.Bits(24, 8)} << 8) | (u64{source} << 20) |
           (u64{s.opcode == 0x817 ? s.insn.words[1] >> 31 : 0U} << 56) |
           (u64{s.insn.Bits(87, 4)} << 39) | (u64{s.insn.Bits(73, 1)} << 48));
    return StepOutcome::Continue;
}

inline StepOutcome LowerMov(LoweringState& s) {
    if (s.insn.Bits(72, 4) != 15 ||
        (s.insn.Bits(76, 16) & ~(s.opcode == 0xc02 ? 0x8000U : 0U))) {
        return s.Fail("native MOV modifiers");
    }
    if (s.opcode == 0x802) {
        s.Emit(s.Base(0x0100000000000000ULL) | (u64{15} << 12) | (u64{s.insn.words[1]} << 20));
    } else if (s.opcode == 0xc02) {
        const u32 source = s.insn.words[1] < 64 ? s.UniformRegister(s.insn.words[1]) : ~0U;
        if (source == ~0U || s.insn.words[2] != 0x08000f00) {
            return s.Fail("native uniform move source");
        }
        s.Emit(s.Base(0x5c98000000000000ULL) | (u64{15} << 39) | (u64{source} << 20));
    } else if (s.opcode == 0x202) {
        if (s.insn.Bits(40, 24)) return s.Fail("native MOV register modifiers");
        s.Emit(s.Base(0x5c98000000000000ULL) | (u64{15} << 39) |
               (u64{s.insn.Bits(32, 8)} << 20));
    } else {
        if (!s.ValidCbuf() || s.insn.Bits(62, 2)) return s.Fail("native MOV constant buffer");
        s.Emit(s.Base(0x4c98000000000000ULL) | (u64{15} << 39) | s.Cbuf());
    }
    return StepOutcome::Continue;
}

inline StepOutcome LowerUniformBitOp(LoweringState& s) {
    const u32 target = s.UniformRegister(s.DestReg());
    const u32 source = s.UniformRegister(s.insn.Bits(32, 8));
    if (s.opcode == 0x2bd) {
        if (s.dest == 63 || target == ~0U || source == ~0U || (s.insn.words[1] & ~0xffU) ||
            (s.insn.words[2] & ~0x400U) != 0x080e0000 || s.native_predicate != 7) {
            return s.Fail("native uniform leading bit mode");
        }
        s.Emit(0x5c30000000000000ULL | s.predicate | target | (u64{source} << 20) |
               (u64{s.insn.Bits(74, 1)} << 41));
        return StepOutcome::Continue;
    }
    if (s.opcode == 0x2be) {
        if (s.dest == 63 || target == ~0U || source == ~0U || (s.insn.words[1] & ~0xffU) ||
            s.insn.words[2] != 0x08000000 || s.native_predicate != 7) {
            return s.Fail("native uniform bit reverse mode");
        }
        s.Emit(0x3828000000000000ULL | s.predicate | target | (u64{source} << 8) | (u64{1} << 39) |
               (u64{1} << 40));
        return StepOutcome::Continue;
    }
    if (s.dest == 63 || target == ~0U || source == ~0U || (s.insn.words[1] & ~0x800000ffU) ||
        s.insn.words[2] != 0x08000000 || s.native_predicate != 7) {
        return s.Fail("native uniform population count mode");
    }
    s.Emit(0x5c08000000000000ULL | s.predicate | target | (u64{source} << 20) |
           (u64{s.insn.Bits(63, 1)} << 40));
    return StepOutcome::Continue;
}

inline StepOutcome LowerUshfRegOrImmHi(LoweringState& s) {
    if (s.opcode == 0x299) {
        const u32 dst = s.UniformRegister(s.insn.Bits(16, 8));
        const u32 low = s.UniformRegister(s.insn.Bits(24, 8));
        const u32 shift = s.UniformRegister(s.insn.Bits(32, 8));
        const u32 high = s.UniformRegister(s.insn.Bits(64, 8));
        const bool right = s.insn.Bits(76, 1) != 0;
        const bool high_result = s.insn.Bits(80, 1) != 0;
        if (dst == ~0U || dst == 255 || low == ~0U || shift == ~0U || high == ~0U ||
            s.native_predicate != 7 || s.insn.Bits(73, 2) != 3 ||
            (s.insn.words[2] & ~0x000118ffU) != 0x08000600U) {
            return s.Fail("native uniform register shift mode");
        }
        u32 source{};
        if (high_result && low == 255) {
            source = high;
        } else if (!high_result && high == 255) {
            source = low;
        } else {
            return s.Fail("native uniform funnel shift");
        }
        s.Emit((right ? 0x5c28000000000000ULL : 0x5c48000000000000ULL) | s.predicate | dst |
               (u64{source} << 8) | (u64{shift} << 20) | (u64{s.insn.Bits(75, 1)} << 39));
        return StepOutcome::Continue;
    }
    const u32 target = s.UniformRegister(s.DestReg());
    const u32 shift = s.UniformRegister(s.insn.Bits(64, 8));
    if (s.insn.Bits(24, 8) != 63 || (s.insn.words[2] & ~0x8ffU) != 0x08010600 ||
        (s.insn.words[3] & 0xc00001ffU) || target == ~0U || target == 255 || shift == ~0U) {
        return s.Fail("native uniform immediate high-word shift mode");
    }
    s.MovImm(250, s.insn.words[1]);
    s.Emit(0x5c48000000000000ULL | s.predicate | target | (u64{250} << 8) | (u64{shift} << 20) |
           (u64{s.insn.Bits(75, 1)} << 39));
    return StepOutcome::Continue;
}

inline std::optional<StepOutcome> TryLowerIntegerOp(LoweringState& s) {
    switch (s.opcode) {
    case 0xc24: case 0xe24:
        return LowerImadUniform(s);
    case 0x224:
        return LowerImadReg(s);
    case 0x2a5:
        return LowerUimadWide(s);
    case 0x226:
        return LowerIdp2a(s);
    case 0x225: case 0x227: case 0x625: case 0x825: case 0x827: case 0xa27:
        return LowerImadHiWide(s);
    case 0xa24:
        if ((s.insn.words[2] & ~0x2ffU) != 0x078e0000 || !s.ValidCbuf() || s.insn.Bits(62, 2)) {
            return s.Fail("native integer constant-buffer multiply mode");
        }
        s.Emit(0x4c98000000000000ULL | s.predicate | 252 | (u64{15} << 39) | s.Cbuf());
        s.MultiplyLow(s.insn.Bits(24, 8), 252, s.insn.Bits(64, 8), false);
        return StepOutcome::Continue;
    case 0x424: case 0x624:
        return LowerImadMov(s);
    case 0x824:
        return LowerImadImm(s);
    case 0x2bd: case 0x2be: case 0x2bf:
        return LowerUniformBitOp(s);
    case 0x882: {
        const u32 target = s.UniformRegister(s.DestReg());
        if (target == ~0U || s.insn.words[2]) return s.Fail("native uniform immediate move mode");
        if (target != 255) s.MovImm(target, s.insn.words[1]);
        return StepOutcome::Continue;
    }
    case 0xc82: {
        const u32 source = s.insn.words[1] < 64 ? s.UniformRegister(s.insn.words[1]) : ~0U;
        const u32 target = s.UniformRegister(s.DestReg());
        if (target == ~0U || source == ~0U || s.insn.words[2] != 0x08000000) {
            return s.Fail("native uniform move mode");
        }
        if (target != 255) s.MovPred(target, source);
        return StepOutcome::Continue;
    }
    case 0x899:
        return LowerUshfImm(s);
    case 0x299: case 0x499:
        return LowerUshfRegOrImmHi(s);
    case 0x301:
        if (s.insn.words[2] || s.insn.words[1] > 255) return s.Fail("native bit reverse mode");
        s.Emit(s.Base(0x3828000000000000ULL) | (u64{s.insn.words[1]} << 8) | (u64{1} << 39) |
               (u64{1} << 40));
        return StepOutcome::Continue;
    case 0x219: case 0xa19: case 0xc19:
        return LowerShfReg(s);
    case 0x819:
        return LowerShfImm(s);
    case 0x419:
        if (s.insn.Bits(24, 8) != 255 || (s.insn.words[2] & ~0x8ffU) != 0x00010600) {
            return s.Fail("native funnel shift immediate mode");
        }
        s.MovImm(250, s.insn.words[1]);
        s.Emit(s.Base(0x5c48000000000000ULL) | (u64{250} << 8) | (u64{s.insn.Bits(64, 8)} << 20) |
               (u64{s.insn.Bits(75, 1)} << 39));
        return StepOutcome::Continue;
    case 0x300: case 0xd00: {
        if ((s.insn.words[2] & ~(0x600U | (s.opcode == 0xd00 ? 0x08000000U : 0U))) !=
            0x000e0000U) {
            return s.Fail("native leading bit mode");
        }
        const u32 source = s.Operand(1, false);
        s.Emit(s.Base(0x5c30000000000000ULL) | (u64{source} << 20) |
               (u64{s.insn.Bits(63, 1)} << 40) | (u64{s.insn.Bits(74, 1)} << 41) |
               (u64{s.insn.Bits(73, 1)} << 48));
        return StepOutcome::Continue;
    }
    case 0x309: case 0xd09: {
        if (s.insn.words[2] != (s.opcode == 0xd09 ? 0x08000000U : 0U)) {
            return s.Fail("native population count mode");
        }
        const u32 source = s.Operand(1, false);
        s.Emit(s.Base(0x5c08000000000000ULL) | (u64{source} << 20) |
               (u64{s.insn.Bits(63, 1)} << 40));
        return StepOutcome::Continue;
    }
    case 0x816:
        return LowerPrmt(s);
    case 0x81a:
        if ((s.insn.words[2] & ~0x200U) || s.insn.words[1] > 32 || s.dest >= 255) {
            return s.Fail("native sign extend mode");
        }
        s.Emit(s.Base(0x3800000000000000ULL) | (u64{s.insn.Bits(24, 8)} << 8) |
               (u64{s.insn.words[1] << 8} << 20) | (u64{s.insn.Bits(73, 1)} << 48));
        return StepOutcome::Continue;
    case 0xa11:
        return LowerConstLea(s);
    case 0x211: case 0x811: case 0xc11:
        return LowerLea(s);
    case 0x210: case 0x810: case 0xa10: case 0xc10:
        return LowerIadd3(s);
    case 0x212: case 0x812: case 0xa12: case 0xc12:
        return LowerLop3(s);
    case 0x213: case 0xa13: case 0xc13: {
        if (s.insn.words[2] & ~(s.opcode == 0xc13 ? 0x08000000U : 0U)) {
            return s.Fail("native integer absolute mode");
        }
        const u32 source = s.Operand(1, false);
        s.Emit(0x5c10000000000000ULL | s.predicate | 250 | (u64{255} << 8) |
               (u64{source} << 20) | (u64{1} << 48));
        s.Emit(s.Base(0x5c20000000000000ULL) | (u64{source} << 8) | (u64{250} << 20) |
               (u64{15} << 39) | (u64{1} << 48));
        return StepOutcome::Continue;
    }
    case 0x217: case 0x817: case 0xa17: case 0xc17:
        return LowerImnmx(s);
    case 0x207: case 0x807: case 0xa07: case 0xc07: case 0x208: case 0x808: case 0xa08: {
        const bool floating = (s.opcode & 0x1ff) == 0x008;
        const u32 a = s.Operand(0, floating);
        const u32 b = s.Operand(1, floating);
        s.Emit(s.Base(0x5ca0000000000000ULL) | (u64{a} << 8) | (u64{b} << 20) |
               (u64{s.insn.Bits(87, 3)} << 39) | (u64{s.insn.Bits(90, 1)} << 42));
        return StepOutcome::Continue;
    }
    case 0xc02: case 0x202: case 0x802: case 0xa02:
        return LowerMov(s);
    default:
        return std::nullopt;
    }
}

} // namespace Shader::Ampere::detail
