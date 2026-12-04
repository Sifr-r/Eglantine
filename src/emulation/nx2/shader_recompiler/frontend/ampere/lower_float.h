// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "shader_recompiler/frontend/ampere/lower_context.h"

namespace Shader::Ampere::detail {

inline StepOutcome LowerF2F(LoweringState& s) {
    if (s.insn.words[2] != 0x00200800 || s.insn.Bits(24, 8) || (s.insn.words[1] & ~0xc00000ffU)) {
        return s.Fail("native scalar float conversion mode");
    }
    s.Emit(s.Base(0x5ca8000000000000ULL) | (u64{1} << 8) | (u64{2} << 10) |
           (u64{s.insn.Bits(32, 8)} << 20) | (u64{s.insn.Bits(62, 1)} << 49) |
           (u64{s.insn.Bits(63, 1)} << 45));
    return StepOutcome::Continue;
}

inline StepOutcome LowerF2FP(LoweringState& s) {
    if (s.insn.Bits(62, 2) || s.insn.Bits(73, 5) || s.insn.Bits(79, 2) ||
        s.insn.Bits(81, 10) || s.insn.Bits(91, 1)) {
        return s.Fail("native float packing modifiers");
    }
    const bool merge = s.insn.Bits(78, 1) != 0;
    if (s.insn.Bits(72, 1)) {
        return s.Fail("native float packing selector");
    }
    const u32 a = merge ? s.Operand(2, false) : s.Operand(0, false);
    const u32 b = s.Operand(1, false);
    if (merge) {
        s.MovPred(250, a);
    } else {
        s.Emit(0x5ca8000000000000ULL | s.predicate | 250 | (u64{1} << 8) | (u64{2} << 10) |
               (u64{a} << 20));
    }
    s.Emit(0x5ca8000000000000ULL | s.predicate | 251 | (u64{1} << 8) | (u64{2} << 10) |
           (u64{b} << 20));
    s.Emit(s.Base(0x5c18000000000000ULL) | (u64{250} << 8) | (u64{251} << 20) | (u64{16} << 39));
    return StepOutcome::Continue;
}

inline StepOutcome LowerHmul2(LoweringState& s) {
    if (s.insn.Bits(78, 2) || s.insn.Bits(81, 10) || s.insn.Bits(91, 1)) {
        return s.Fail("native half multiply mode");
    }
    const auto a = s.GetHalfSource(0);
    const auto b = s.GetHalfSource(1);
    const u32 precision = s.insn.Bits(76, 1) ? 2 : s.insn.Bits(80, 1);
    s.Emit(s.Base(0x5d08000000000000ULL) | (u64{a.reg} << 8) | (u64{b.reg} << 20) |
           (u64{b.swizzle} << 28) | (u64{b.absolute} << 30) | (u64{a.negate != b.negate} << 31) |
           (u64{s.insn.Bits(77, 1)} << 32) | (u64{precision} << 39) | (u64{a.absolute} << 44) |
           (u64{a.swizzle} << 47));
    return StepOutcome::Continue;
}

inline StepOutcome LowerHadd2(LoweringState& s) {
    if (s.insn.Bits(76, 1) || s.insn.Bits(79, 1) || s.insn.Bits(81, 10) || s.insn.Bits(91, 1)) {
        return s.Fail("native half add mode");
    }
    const auto a = s.GetHalfSource(0);
    const auto b = s.GetHalfSource(s.opcode == 0x230 ? 1 : 2);
    if (s.insn.Bits(78, 1)) {
        if (a.reg != 255 || !a.negate || a.absolute || a.swizzle != 0 || b.swizzle < 2 ||
            s.insn.Bits(77, 1) || s.insn.Bits(80, 1)) {
            return s.Fail("native float-output half add mode");
        }
        s.ExtractHalf(b, 0, s.DestReg());
        return StepOutcome::Continue;
    }
    s.Emit(s.Base(0x5d10000000000000ULL) | (u64{a.reg} << 8) | (u64{b.reg} << 20) |
           (u64{b.swizzle} << 28) | (u64{b.absolute} << 30) | (u64{b.negate} << 31) |
           (u64{s.insn.Bits(77, 1)} << 32) | (u64{s.insn.Bits(80, 1)} << 39) |
           (u64{a.negate} << 43) | (u64{a.absolute} << 44) | (u64{a.swizzle} << 47));
    return StepOutcome::Continue;
}

inline void EmitHfma2ReluClamp(LoweringState& s) {
    // Clamp the rounded binary16 lanes, preserving +inf and canonicalizing NaN without saturating to 1.
    s.SavePredicate();
    for (u32 lane = 0; lane < 2; ++lane) {
        s.Emit(0x3828000000070000ULL | 251 | (u64{254} << 8) | (u64{lane * 16} << 20));
        s.Emit(0x0400000000070000ULL | 251 | (u64{251} << 8) | (u64{0xffff} << 20));
        s.Emit(0x0400000000070000ULL | 252 | (u64{251} << 8) | (u64{0x7fff} << 20));
        s.MovImm(250, 0x7c00);
        s.Emit(0x5b60000000070000ULL | 7 | (u64{6} << 3) | (u64{250} << 8) | (u64{252} << 20) |
               (u64{7} << 39) | (u64{1} << 49));
        s.Emit(0x3828000000070000ULL | 252 | (u64{251} << 8) | (u64{15} << 20));
        s.MovImm(250, 1);
        s.Emit(0x5c10000000070000ULL | 252 | (u64{252} << 8) | (u64{250} << 20) | (u64{1} << 48));
        s.Emit(0x5c40000000070000ULL | 251 | (u64{251} << 8) | (u64{252} << 20) | (u64{7} << 48));
        s.MovImm(250, 0x7fff);
        s.Emit(0x5ca0000000070000ULL | 251 | (u64{250} << 8) | (u64{251} << 20) | (u64{6} << 39));
        if (lane == 0) {
            s.Emit(s.Base(0x5c98000000000000ULL) | (u64{251} << 20) | (u64{15} << 39));
        } else {
            s.Emit(0x3848000000070000ULL | 251 | (u64{251} << 8) | (u64{16} << 20));
            s.Emit(s.Base(0x5c40000000000000ULL) | (s.dest << 8) | (u64{251} << 20) |
                   (u64{1} << 41) | (u64{7} << 48));
        }
    }
    s.RestorePredicate();
    if (s.insn.Bits(87, 4) != 7) {
        s.Emit(s.Base(0x5ca0000000000000ULL) | (s.dest << 8) | (u64{254} << 20) |
               (u64{s.insn.Bits(87, 4)} << 39));
    }
}

inline StepOutcome LowerHfma2(LoweringState& s) {
    const bool relu = s.insn.Bits(79, 1) != 0;
    if (s.insn.Bits(78, 1) || s.insn.Bits(85, 1) || s.insn.Bits(91, 1) ||
        (relu ? s.insn.Bits(77, 1) != 0 : s.insn.Bits(87, 4) != 0)) {
        return s.Fail("native half fused multiply-add mode");
    }
    if (relu && s.native_predicate != 7) {
        s.relocations.push_back({static_cast<u32>(s.result.instructions.size()), s.index + 1});
        s.Emit(0xe24000000000000fULL | (u64{s.native_predicate ^ 8U} << 16));
        s.predicate = u64{7} << 16;
    }
    auto a = s.GetHalfSource(0);
    auto b = s.GetHalfSource(1);
    const auto c = s.GetHalfSource(2);
    if (s.insn.Bits(86, 1)) {
        if (b.swizzle != 0 || b.absolute || b.reg >= 250) {
            return s.Fail("native half mixed-sign source mode");
        }
        // H0_NH1 swaps the FP16 halves and negates the new low half.
        s.Emit(0x36f8000000000000ULL | s.predicate | 251 | (u64{b.reg} << 8) | (u64{16} << 20) |
               (u64{b.reg} << 39));
        s.Emit(0x0400000000000000ULL | s.predicate | 251 | (u64{251} << 8) | (u64{0x8000} << 20) |
               (u64{2} << 53));
        b.reg = 251;
    }
    if (b.absolute || c.absolute || (a.absolute && a.reg >= 248)) {
        return s.Fail("native half fused multiply-add absolute source");
    }
    if (a.absolute) {
        s.Emit(0x0400000000000000ULL | s.predicate | 250 | (u64{a.reg} << 8) |
               (u64{a.swizzle == 1 ? 0x7fffffffU : 0x7fff7fffU} << 20));
        a.reg = 250;
        a.absolute = false;
    }
    const u32 precision = s.insn.Bits(76, 1) ? 2 : s.insn.Bits(80, 1);
    s.Emit(0x5d00000000000000ULL | s.predicate | (relu ? 254U : s.dest) | (u64{a.reg} << 8) |
           (u64{b.reg} << 20) | (u64{b.swizzle} << 28) | (u64{c.negate} << 30) |
           (u64{a.negate != b.negate} << 31) | (u64{s.insn.Bits(77, 1)} << 32) |
           (u64{c.swizzle} << 35) | (u64{precision} << 37) | (u64{c.reg} << 39) |
           (u64{a.swizzle} << 47));
    if (relu) {
        EmitHfma2ReluClamp(s);
    }
    return StepOutcome::Continue;
}

inline StepOutcome LowerHset2(LoweringState& s) {
    const u32 combine = s.insn.Bits(69, 2);
    if (s.insn.Bits(64, 5) || combine > 2 || s.insn.Bits(81, 6) || s.insn.Bits(91, 1) ||
        (s.opcode == 0x233 && (s.insn.words[1] & 0x0fffff00U))) {
        return s.Fail("native packed half comparison mode");
    }
    const auto a = s.GetHalfSource(0);
    const auto b = s.GetHalfSource(s.opcode == 0x233 ? 1 : 2);
    s.Emit(s.Base(0x5d18000000000000ULL) | (u64{a.reg} << 8) | (u64{b.reg} << 20) |
           (u64{b.swizzle} << 28) | (u64{b.absolute} << 30) | (u64{b.negate} << 31) |
           (u64{s.insn.Bits(76, 4)} << 35) | (u64{s.insn.Bits(87, 4)} << 39) |
           (u64{a.negate} << 43) | (u64{a.absolute} << 44) | (u64{combine} << 45) |
           (u64{a.swizzle} << 47) | (u64{s.insn.Bits(71, 1)} << 49) |
           (u64{s.insn.Bits(80, 1)} << 50));
    return StepOutcome::Continue;
}

inline StepOutcome LowerHmnmx2(LoweringState& s) {
    if (s.insn.Bits(76, 11) || s.insn.Bits(91, 1)) {
        return s.Fail("native half min/max mode");
    }
    const auto a = s.GetHalfSource(0);
    const auto b = s.opcode == 0x840 ? HalfSource{255, 0, false, false} : s.GetHalfSource(1);
    if (a.swizzle == 1 || b.swizzle == 1 || (b.reg >= 250 && b.reg != 255)) {
        return s.Fail("native half min/max source mode");
    }
    for (u32 lane = 0; lane < 2; ++lane) {
        s.ExtractHalf(a, lane, 250);
        if (s.opcode == 0x840) {
            const u32 half = (s.insn.words[1] >> (lane * 16)) & 0xffff;
            s.MovImm(251, half);
            s.ExtractHalf(HalfSource{251, 2, false, false}, 0, 251);
        } else {
            s.ExtractHalf(b, lane, 251);
        }
        const u32 target = lane == 0 ? 252 : 250;
        s.Emit(0x5c60000000000000ULL | s.predicate | target | (u64{250} << 8) | (u64{251} << 20) |
               (u64{s.insn.Bits(87, 3)} << 39) | (u64{s.insn.Bits(90, 1)} << 42));
        s.Emit(0x5ca8000000000000ULL | s.predicate | target | (u64{1} << 8) | (u64{2} << 10) |
               (u64{target} << 20));
    }
    s.Emit(s.Base(0x5c18000000000000ULL) | (u64{250} << 8) | (u64{252} << 20) | (u64{16} << 39));
    return StepOutcome::Continue;
}

inline StepOutcome LowerHsetp2(LoweringState& s) {
    u64 source = u64{250} << 20;
    if (s.opcode == 0x234) {
        if ((s.insn.words[1] & 0x0fffff00U) || s.insn.Bits(64, 5)) {
            return s.Fail("native half comparison mode");
        }
        source = (u64{s.insn.Bits(32, 8)} << 20) | (u64{s.insn.Bits(60, 2)} << 28) |
                 (u64{s.insn.Bits(62, 1)} << 30) | (u64{s.insn.Bits(63, 1)} << 31);
    } else if (s.opcode == 0x634) {
        if (s.insn.Bits(64, 5)) {
            return s.Fail("native half comparison mode");
        }
        if (s.Materialize(2, 255, 250, false, false) == 255) {
            return StepOutcome::Continue;
        }
        source |= (u64{s.insn.Bits(60, 2)} << 28) | (u64{s.insn.Bits(62, 1)} << 30) |
                  (u64{s.insn.Bits(63, 1)} << 31);
    } else {
        s.MovImm(250, s.insn.words[1]);
    }
    s.Emit(0x5d20000000000000ULL | s.predicate | s.insn.Bits(84, 3) |
           (u64{s.insn.Bits(81, 3)} << 3) | (u64{s.insn.Bits(80, 1)} << 6) |
           (u64{s.insn.Bits(24, 8)} << 8) | source | (u64{s.insn.Bits(76, 4)} << 35) |
           (u64{s.insn.Bits(87, 3)} << 39) | (u64{s.insn.Bits(90, 1)} << 42) |
           (u64{s.insn.Bits(72, 1)} << 43) | (u64{s.insn.Bits(73, 1)} << 44) |
           (u64{s.insn.Bits(69, 2)} << 45) | (u64{s.insn.Bits(74, 2)} << 47) |
           (u64{s.insn.Bits(71, 1)} << 49));
    return StepOutcome::Continue;
}

inline StepOutcome LowerFswzadd(LoweringState& s) {
    const u32 swizzle = s.insn.words[1];
    if (swizzle > 0xff || s.insn.words[2] > 255) {
        return s.Fail("native swizzled add mode");
    }
    // Maxwell swaps lane codes 1 and 2 relative to Ampere (1 = b-a, 2 = a-b).
    const u32 maxwell = ((swizzle & 0x55) << 1) | ((swizzle & 0xaa) >> 1);
    s.Emit(s.Base(0x50f8000000000000ULL) | (u64{s.insn.Bits(24, 8)} << 8) |
           (u64{s.insn.Bits(64, 8)} << 20) | (u64{maxwell} << 28));
    return StepOutcome::Continue;
}

inline StepOutcome LowerFfma(LoweringState& s) {
    if (s.insn.Bits(76, 1) ||
        (s.insn.Bits(81, 11) & ~(s.opcode == 0xe23 || s.opcode == 0xc23 ? 0x400U : 0U))) {
        return s.Fail("native FFMA denormal/source mode");
    }
    const u32 a = s.Operand(0);
    const u32 b = s.Operand(1);
    const u32 c = s.Operand(2);
    s.Emit(s.Base(0x5980000000000000ULL) | (u64{a} << 8) | (u64{b} << 20) | (u64{c} << 39) |
           (u64{s.insn.Bits(77, 1)} << 50) | (u64{s.insn.Bits(78, 2)} << 51) |
           (u64{s.insn.Bits(80, 1)} << 53));
    return StepOutcome::Continue;
}

inline StepOutcome LowerFmul(LoweringState& s) {
    const u32 scale = s.insn.Bits(84, 3);
    if (s.insn.Bits(76, 1) || scale == 0 || s.insn.Bits(81, 3) || s.insn.Bits(87, 4) ||
        s.insn.Bits(91, 1) != static_cast<u32>(s.opcode == 0xc20) ||
        (scale != 4 && (!s.insn.Bits(80, 1) || s.insn.Bits(78, 2)))) {
        return s.Fail("native FMUL scale/mode");
    }
    const u32 a = s.Operand(0);
    const u32 b = s.Operand(1);
    constexpr std::array<u32, 8> kScaleMap{0, 3, 2, 1, 0, 6, 5, 4};
    s.Emit(s.Base(0x5c68000000000000ULL) | (u64{a} << 8) | (u64{b} << 20) |
           (u64{s.insn.Bits(78, 2)} << 39) | (u64{kScaleMap[scale]} << 41) |
           (u64{s.insn.Bits(80, 1)} << 44) | (u64{s.insn.Bits(77, 1)} << 50));
    return StepOutcome::Continue;
}

inline StepOutcome LowerFadd(LoweringState& s) {
    if (s.insn.Bits(81, 10) || s.insn.Bits(91, 1) != static_cast<u32>(s.opcode == 0xe21)) {
        return s.Fail("native FADD mode");
    }
    const u32 form = s.insn.Bits(9, 3);
    const u32 a = s.Operand(0);
    const u32 b = s.Operand(form == 2 || form == 3 || form == 7 ? 2U : 1U);
    s.Emit(s.Base(0x5c58000000000000ULL) | (u64{a} << 8) | (u64{b} << 20) |
           (u64{s.insn.Bits(78, 2)} << 39) | (u64{s.insn.Bits(80, 1)} << 44) |
           (u64{s.insn.Bits(77, 1)} << 50));
    return StepOutcome::Continue;
}

inline StepOutcome LowerFmnmx(LoweringState& s) {
    if (s.insn.Bits(74, 6) || s.insn.Bits(82, 5) ||
        (s.opcode != 0xc09 && s.insn.Bits(91, 1))) {
        return s.Fail("native floating min/max mode");
    }
    const u32 a = s.Operand(0);
    const u32 b = s.Operand(1);
    const bool propagate_nan = s.insn.Bits(81, 1) != 0;
    if (propagate_nan) {
        s.Emit(0x5800000000000000ULL | s.predicate | 252 | (u64{a} << 8) | (u64{b} << 20) |
               (u64{7} << 39) | (u64{7} << 48));
    }
    s.Emit(s.Base(0x5c60000000000000ULL) | (u64{a} << 8) | (u64{b} << 20) |
           (u64{s.insn.Bits(87, 3)} << 39) | (u64{s.insn.Bits(90, 1)} << 42) |
           (u64{s.insn.Bits(80, 1)} << 44));
    if (propagate_nan) {
        s.Emit(s.Base(0x5c40000000000000ULL) | (s.dest << 8) | (u64{252} << 20) | (u64{7} << 48));
        s.Emit(0x0400000000000000ULL | s.predicate | 252 | (u64{252} << 8) |
               (u64{0xffffffffU} << 20) | (u64{2} << 53));
        s.Emit(0x0400000000000000ULL | s.predicate | 252 | (u64{252} << 8) |
               (u64{0x7fffffffU} << 20));
        s.Emit(s.Base(0x5c40000000000000ULL) | (s.dest << 8) | (u64{252} << 20) | (u64{1} << 41) |
               (u64{7} << 48));
    }
    return StepOutcome::Continue;
}

inline StepOutcome LowerMufu(LoweringState& s) {
    const u32 operation = s.insn.Bits(74, 6);
    if (operation > 9 || operation == 6 || operation == 7 ||
        (operation == 9 && s.insn.Bits(73, 1)) ||
        s.insn.Bits(80, 12) != (s.opcode == 0xd08 ? 0x800U : 0U)) {
        return s.Fail("native MUFU mode");
    }
    // SM70+ MUFU.COS/SIN take turns; Maxwell MUFU takes radians, so scale by 2pi.
    const bool turns = operation == 0 || operation == 1;
    const auto to_radians = [&](u32 source) {
        s.Emit(0x1e00000000000000ULL | s.predicate | 250 | (u64{source} << 8) |
               (u64{0x40c90fdbU} << 20));
        return 250U;
    };
    if (s.insn.Bits(73, 1)) {
        if (s.opcode != 0x308 || s.insn.Bits(60, 2) > 1) {
            return s.Fail("native half special-function source");
        }
        s.Emit(0x5ca8000000000000ULL | s.predicate | 250 | (u64{2} << 8) | (u64{1} << 10) |
               (u64{s.insn.Bits(32, 8)} << 20) | (u64{s.insn.Bits(60, 1)} << 41) |
               (u64{s.insn.Bits(63, 1)} << 45) | (u64{s.insn.Bits(62, 1)} << 49));
        if (turns) to_radians(250);
        s.Emit(0x5080000000000000ULL | s.predicate | 250 | (u64{250} << 8) | (u64{operation} << 20));
        s.Emit(s.Base(0x5ca8000000000000ULL) | (u64{1} << 8) | (u64{2} << 10) | (u64{250} << 20));
    } else {
        u32 src = s.opcode == 0xd08 ? s.UniformRegister(s.insn.Bits(32, 8)) : s.Operand(1);
        if (src == ~0U) {
            return s.Fail("native MUFU uniform source");
        }
        if (turns) src = to_radians(src);
        s.Emit(s.Base(0x5080000000000000ULL) | (u64{src} << 8) | (u64{operation} << 20));
    }
    return StepOutcome::Continue;
}

inline StepOutcome LowerFrnd(LoweringState& s) {
    if (s.insn.Bits(75, 2) != 2 || s.insn.Bits(84, 2) != 2 || s.insn.Bits(81, 3) ||
        s.insn.Bits(86, 6)) {
        return s.Fail("native floating round format");
    }
    if (s.opcode == 0xb07 && !s.ValidCbuf()) {
        return s.Fail("native constant buffer address");
    }
    s.Emit(s.Base(s.opcode == 0xb07 ? 0x4ca8000000000000ULL : 0x5ca8000000000000ULL) |
           (u64{2} << 8) | (u64{2} << 10) |
           (s.opcode == 0xb07 ? s.Cbuf() : u64{s.insn.Bits(32, 8)} << 20) |
           (u64{8 + s.insn.Bits(78, 2)} << 39) | (u64{s.insn.Bits(80, 1)} << 44) |
           (u64{s.insn.Bits(63, 1)} << 45) | (u64{s.insn.Bits(62, 1)} << 49));
    return StepOutcome::Continue;
}

inline StepOutcome LowerFset(LoweringState& s) {
    if (s.insn.Bits(64, 8) || s.insn.Bits(74, 2) == 3 || s.insn.Bits(81, 6) ||
        (s.opcode != 0xc0a && s.insn.Bits(91, 1))) {
        return s.Fail("native floating comparison output mode");
    }
    const u32 a = s.Operand(0);
    const u32 b = s.Operand(1);
    s.Emit(s.Base(0x5800000000000000ULL) | (u64{a} << 8) | (u64{b} << 20) |
           (u64{s.insn.Bits(87, 4)} << 39) | (u64{s.insn.Bits(74, 2)} << 45) |
           (u64{s.insn.Bits(76, 4)} << 48) | (u64{1} << 52) | (u64{s.insn.Bits(80, 1)} << 55));
    return StepOutcome::Continue;
}

inline StepOutcome LowerF2I(LoweringState& s) {
    const u32 mode = s.insn.words[2] & ~(s.opcode == 0xd05 ? 0x08000000U : 0U);
    const bool half = s.opcode == 0x305 && (mode & ~0x100U) == 0x0010f000;
    const bool small = mode == 0x00212800;
    const bool floor = (mode & ~0x10100U) == 0x00207000;
    const bool nearest = (mode & ~0x10100U) == 0x00203000;
    const bool round_up = (mode & ~0x10100U) == 0x0020b000;
    const bool signed_byte = s.opcode == 0x305 && mode == 0x0021e100;
    const bool short_trunc = s.opcode == 0x305 && (mode & ~0x100U) == 0x0021e800;
    const bool absolute = s.opcode != 0xd05 && !half && s.insn.Bits(62, 1) != 0;
    const bool negate = s.opcode != 0xd05 && !half && s.insn.Bits(63, 1) != 0;
    const bool unsigned_byte = s.opcode == 0x305 && (mode & ~0x10000U) == 0x0020e000;
    const u32 allowed_word1 =
        half ? 0x100000ffU : (0xffU | (absolute ? 0x40000000U : 0U) | (negate ? 0x80000000U : 0U));
    if ((!half && !small && !floor && !nearest && !round_up && !signed_byte && !short_trunc &&
         !unsigned_byte && (mode & ~0x10100U) != 0x0020f000) ||
        s.insn.Bits(24, 8) || (s.insn.words[3] & 0xc00001ffU) ||
        (s.opcode == 0xb05 && (s.insn.words[1] & 0x3800003fU)) ||
        (s.opcode != 0xb05 && (s.insn.words[1] & ~allowed_word1)) ||
        (s.opcode == 0xd05 && s.UniformRegister(s.insn.Bits(32, 8)) == ~0U)) {
        return s.Fail("native float-to-integer conversion mode");
    }
    const bool is_signed = s.insn.Bits(72, 1) != 0;
    u32 source = s.opcode == 0xb05 ? s.Materialize(2, 0, 252, absolute, negate)
               : s.opcode == 0xd05 ? s.UniformRegister(s.insn.Bits(32, 8))
                                   : s.insn.Bits(32, 8);
    if (half) {
        s.ExtractHalf({source, s.insn.Bits(60, 1) ? 3U : 2U, false, false}, 0, 252);
        source = 252;
    }
    if (s.opcode == 0x305 && (absolute || negate)) {
        source = s.Materialize(0, source, 249, absolute, negate);
    }
    if (unsigned_byte) {
        s.EmitClampFloatByte(source);
        source = 250;
    } else if (!is_signed) {
        s.EmitZeroNan(source);
        if (!small && !short_trunc) {
            s.MovImm(252, 0x4f800000);
            s.Emit(0x5800000000000000ULL | s.predicate | 251 | (u64{250} << 8) | (u64{252} << 20) |
                   (u64{7} << 39) | (u64{6} << 48));
            s.MovImm(252, 0x4f7fffff);
            s.Emit(0x5c60000000000000ULL | s.predicate | 250 | (u64{250} << 8) | (u64{252} << 20) |
                   (u64{7} << 39));
        }
        source = 250;
    }
    s.Emit(s.Base(0x5cb0000000000000ULL) |
           (u64{small || signed_byte || short_trunc ? 1U : 2U} << 8) | (u64{2} << 10) |
           (u64{is_signed} << 12) | (u64{source} << 20) |
           (u64{small || nearest ? 0U : floor ? 1U : round_up ? 2U : 3U} << 39) |
           (u64{s.insn.Bits(80, 1)} << 44));
    if (signed_byte) {
        s.Emit(s.Base(0x5ce0000000000000ULL) | (u64{1} << 10) | (u64{1} << 12) | (u64{1} << 13) |
               (s.dest << 20) | (u64{1} << 50));
    }
    if (!is_signed && !small && !short_trunc && !unsigned_byte) {
        s.Emit(s.Base(0x5c40000000000000ULL) | (s.dest << 8) | (u64{251} << 20) | (u64{1} << 41) |
               (u64{7} << 48));
    }
    return StepOutcome::Continue;
}

inline StepOutcome LowerF2IP(LoweringState& s) {
    if ((s.insn.words[1] & ~0xffU) || (s.insn.words[2] & ~0xc0ffU) != 0x400U ||
        (!LowerExtended() && s.insn.Bits(24, 8) != 255)) {
        return s.Fail("native packed float-to-byte mode");
    }
    if (s.insn.Bits(24, 8) == 255 && s.insn.Bits(64, 8) == 255 && s.insn.Bits(78, 2) == 3) {
        s.insn.words[0] &= 0x00ffffffU;
        s.insn.words[2] = 0x0021e000U;
        s.opcode = 0x305;
        return LowerF2I(s);
    }
    const u32 rounding = s.insn.Bits(78, 2);
    const auto convert_byte = [&](u32 source) {
        s.EmitClampFloatByte(source);
        s.Emit(0x5cb0000000000000ULL | s.predicate | 250 | (u64{2} << 8) | (u64{2} << 10) |
               (u64{250} << 20) | (u64{rounding} << 39));
    };
    convert_byte(s.insn.Bits(32, 8));
    s.MovPred(251, 250);
    if (s.insn.Bits(24, 8) != 255) {
        convert_byte(s.insn.Bits(24, 8));
        s.Emit(0x3848000000000000ULL | s.predicate | 250 | (u64{250} << 8) | (u64{8} << 20));
        s.Emit(0x5c40000000000000ULL | s.predicate | 251 | (u64{251} << 8) | (u64{250} << 20) |
               (u64{1} << 41) | (u64{7} << 48));
    }
    if (s.insn.Bits(64, 8) != 255) {
        s.MovImm(252, 0xffff0000U);
        s.Emit(0x5c40000000000000ULL | s.predicate | 250 | (u64{s.insn.Bits(64, 8)} << 8) |
               (u64{252} << 20) | (u64{7} << 48));
        s.Emit(0x5c40000000000000ULL | s.predicate | 251 | (u64{251} << 8) | (u64{250} << 20) |
               (u64{1} << 41) | (u64{7} << 48));
    }
    s.Emit(s.Base(0x5c98000000000000ULL) | (u64{15} << 39) | (u64{251} << 20));
    return StepOutcome::Continue;
}

inline StepOutcome LowerI2FSmall(LoweringState& s) {
    const u32 source = s.opcode == 0xd06 ? s.UniformRegister(s.insn.Bits(32, 8)) : s.insn.Bits(32, 8);
    const u64 is_signed = s.insn.Bits(74, 1);
    const bool uniform = s.opcode == 0xd06;
    if ((s.insn.words[2] & ~0x400U) == (uniform ? 0x08101000U : 0x00101000U) &&
        !(s.insn.words[1] & 0xefffff00U) && source != ~0U) {
        s.Emit(s.Base(0x5cb8000000000000ULL) | (u64{2} << 8) | (u64{1} << 10) | (is_signed << 13) |
               (u64{source} << 20) | (u64{s.insn.Bits(60, 2) * 2} << 41));
        return StepOutcome::Continue;
    }
    if ((s.insn.words[2] & ~0x400U) != (uniform ? 0x08001000U : 0x1000U) ||
        (s.insn.words[1] & (!uniform || LowerExtended() ? 0xcfffff00U : 0xffffff00U)) ||
        source == ~0U) {
        return s.Fail("native byte-to-float conversion mode");
    }
    s.Emit(s.Base(0x5cb8000000000000ULL) | (u64{2} << 8) | (is_signed << 13) |
           (u64{source} << 20) | (u64{s.insn.Bits(60, 2)} << 41));
    return StepOutcome::Continue;
}

inline std::optional<StepOutcome> TryLowerFloatOrConversionOp(LoweringState& s) {
    switch (s.opcode) {
    case 0x304:
        return LowerF2F(s);
    case 0x23e: case 0xa3e:
        return LowerF2FP(s);
    case 0x232: case 0x832: case 0xa32:
        return LowerHmul2(s);
    case 0x230: case 0x430: case 0x630:
        return LowerHadd2(s);
    case 0x231: case 0x431: case 0x631: case 0x831: case 0xa31:
        return LowerHfma2(s);
    case 0x233: case 0x433: case 0x633:
        return LowerHset2(s);
    case 0x240: case 0x840:
        return LowerHmnmx2(s);
    case 0x234: case 0x434: case 0x634:
        return LowerHsetp2(s);
    case 0x822:
        return LowerFswzadd(s);
    case 0x223: case 0x423: case 0x623: case 0x823: case 0xa23: case 0xc23: case 0xe23:
        return LowerFfma(s);
    case 0x220: case 0x820: case 0xa20: case 0xc20:
        return LowerFmul(s);
    case 0x221: case 0x421: case 0x621: case 0x821: case 0xa21: case 0xe21:
        return LowerFadd(s);
    case 0x209: case 0x809: case 0xa09: case 0xc09:
        return LowerFmnmx(s);
    case 0x308: case 0xb08: case 0xd08:
        return LowerMufu(s);
    case 0x307: case 0xb07:
        return LowerFrnd(s);
    case 0x20a: case 0x80a: case 0xa0a: case 0xc0a:
        return LowerFset(s);
    case 0x311:
        if (s.insn.words[2] != 0x0021d800 || (s.insn.words[1] & ~0xffU) || s.insn.Bits(24, 8) ||
            (s.dest & 1) || s.dest >= 246) {
            return s.Fail("native unsigned 64-bit float conversion mode");
        }
        s.Emit(s.Base(0x5cb0000000000000ULL) | (u64{3} << 8) | (u64{2} << 10) |
               (u64{s.insn.Bits(32, 8)} << 20) | (u64{3} << 39) | (u64{1} << 44));
        return StepOutcome::Continue;
    case 0x312:
        if ((s.insn.words[2] & ~0xc400U) != 0x00301000 || (s.insn.words[1] & ~0xffU) ||
            s.insn.Bits(24, 8) || (s.insn.Bits(32, 8) & 1) || s.insn.Bits(32, 8) >= 254) {
            return s.Fail("native 64-bit integer-to-float mode");
        }
        s.Emit(s.Base(0x5cb8000000000000ULL) | (u64{2} << 8) | (u64{3} << 10) |
               (u64{s.insn.Bits(74, 1)} << 13) | (u64{s.insn.Bits(32, 8)} << 20) |
               (u64{s.insn.Bits(78, 2)} << 39));
        return StepOutcome::Continue;
    case 0x243:
        return LowerF2IP(s);
    case 0x305: case 0xb05: case 0xd05:
        return LowerF2I(s);
    case 0x306: case 0xd06:
        return LowerI2FSmall(s);
    case 0x906:
        if ((s.insn.words[2] & ~0xc400U) != 0x00201000) {
            return s.Fail("native immediate integer-to-float mode");
        }
        s.MovImm(250, s.insn.words[1]);
        s.Emit(s.Base(0x5cb8000000000000ULL) | (u64{2} << 8) | (u64{2} << 10) |
               (u64{s.insn.Bits(74, 1)} << 13) | (u64{250} << 20) |
               (u64{s.insn.Bits(78, 2)} << 39));
        return StepOutcome::Continue;
    case 0xb06: {
        if ((s.insn.words[2] & ~0xc400U) != 0x00201000 || (s.insn.words[1] & 0x3800003fU)) {
            return s.Fail("native cbuf integer-to-float mode");
        }
        const u32 src = s.Materialize(2, 0, 250, false, false);
        if (!s.operand_error.empty()) {
            return s.Fail(s.operand_error);
        }
        s.Emit(s.Base(0x5cb8000000000000ULL) | (u64{2} << 8) | (u64{2} << 10) |
               (u64{s.insn.Bits(74, 1)} << 13) | (u64{src} << 20) |
               (u64{s.insn.Bits(78, 2)} << 39));
        return StepOutcome::Continue;
    }
    case 0x245: case 0x845: case 0xa45: case 0xc45: {
        if ((s.insn.words[2] & ~(0x400U | 0xc000U | (s.opcode == 0xc45 ? 0x08000000U : 0U))) !=
            0x00201000) {
            return s.Fail("native packed integer-to-float format");
        }
        const u32 src = s.Operand(1, false);
        s.Emit(s.Base(0x5cb8000000000000ULL) | (u64{2} << 8) | (u64{2} << 10) |
               (u64{s.insn.Bits(74, 1)} << 13) | (u64{src} << 20) |
               (u64{s.insn.Bits(78, 2)} << 39));
        return StepOutcome::Continue;
    }
    default:
        return std::nullopt;
    }
}

} // namespace Shader::Ampere::detail
