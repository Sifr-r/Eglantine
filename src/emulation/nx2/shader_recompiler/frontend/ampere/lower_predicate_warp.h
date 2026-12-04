// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "shader_recompiler/frontend/ampere/lower_context.h"

namespace Shader::Ampere::detail {

inline StepOutcome LowerVote(LoweringState& s) {
    if (s.insn.words[1] || s.insn.Bits(72, 2) > 2 || (s.insn.words[2] & ~0x078e0300U)) {
        return s.Fail("native vote mode");
    }
    s.Emit(s.Base(0x50d8000000000000ULL) | (u64{s.insn.Bits(87, 4)} << 39) |
           (u64{s.insn.Bits(81, 3)} << 45) | (u64{s.insn.Bits(72, 2)} << 48));
    return StepOutcome::Continue;
}

inline StepOutcome LowerVoteU(LoweringState& s) {
    const u32 output = s.insn.Bits(81, 3);
    const u32 target = s.insn.Bits(16, 8);
    if ((target >= 28 && target != 63) || s.insn.words[1] || s.insn.Bits(72, 2) > 2 ||
        s.native_predicate != 7) {
        return s.Fail("native uniform vote mode");
    }
    const u32 temporary = output == 7 ? 7U : 6U - output;
    const u32 mask = 1U << temporary;
    if (output != 7) s.SavePredicate(mask);
    s.Emit(0x50d8000000070000ULL | s.UniformRegister(target) | (u64{s.insn.Bits(87, 4)} << 39) |
           (u64{temporary} << 45) | (u64{s.insn.Bits(72, 2)} << 48));
    if (output != 7) {
        s.MergePredicateToUniform(mask);
        s.RestorePredicate(mask);
    }
    return StepOutcome::Continue;
}

inline StepOutcome LowerR2UR(LoweringState& s) {
    const u32 target = s.UniformRegister(s.DestReg());
    if (target == ~0U || target == 255 || s.insn.words[1] || s.insn.words[2] != 0x000e0000) {
        return s.Fail("native register-to-uniform mode");
    }
    s.SavePredicate();
    s.EmitFirstActiveLane(s.native_predicate, 6);
    s.Emit(0xef10000000070000ULL | 251 | (u64{s.insn.Bits(24, 8)} << 8) | (u64{250} << 20) |
           (u64{1} << 29) | (u64{31} << 34) | (u64{7} << 48));
    if (s.native_predicate == 7) {
        // Unconditional ballot includes every active lane; avoid reading the old value.
        s.Emit(0x5c98000000070000ULL | target | (u64{15} << 39) | (u64{251} << 20));
    } else {
        s.Emit(0x5ca0000000070000ULL | target | (u64{251} << 8) | (u64{target} << 20) |
               (u64{6} << 39));
    }
    s.RestorePredicate();
    return StepOutcome::Continue;
}

inline StepOutcome LowerPlop3(LoweringState& s) {
    const u32 target = s.insn.Bits(81, 3);
    const u32 second_target = s.insn.Bits(84, 3);
    const u32 lut = s.insn.Bits(64, 3) | (s.insn.Bits(72, 5) << 3);
    if (s.insn.words[1] || (target != 7 && target == second_target)) {
        return s.Fail("native predicate LUT mode");
    }
    if (target == 7 && second_target == 7) return StepOutcome::Continue;
    if (second_target != 7) {
        s.PredicateLut(lut, s.insn.Bits(87, 4), s.insn.Bits(77, 4), s.insn.Bits(68, 4), target,
                       s.insn.Bits(67, 1) != 0, second_target, s.insn.Bits(16, 8));
        return StepOutcome::Continue;
    }
    if (!s.insn.Bits(67, 1) && (lut == 0xfe || lut == 0xa8)) {
        s.Emit(0x5090000000000000ULL | s.predicate | (u64{target} << 3) | 7 |
               (u64{s.insn.Bits(87, 4)} << 12) | (u64{1} << 24) | (u64{s.insn.Bits(77, 4)} << 29) |
               (u64{s.insn.Bits(68, 4)} << 39) | (u64{lut == 0xfe} << 45));
        return StepOutcome::Continue;
    }
    if (!s.insn.Bits(67, 1) &&
        (lut == 0x80 || (lut == 8 && s.insn.Bits(68, 4) == 7 && s.insn.Bits(77, 4) == 7))) {
        s.Emit(0x5090000000000000ULL | s.predicate | (u64{target} << 3) | 7 |
               (u64{s.insn.Bits(87, 4) ^ (lut == 8 ? 8U : 0U)} << 12) |
               (u64{s.insn.Bits(77, 4)} << 29) | (u64{s.insn.Bits(68, 4)} << 39));
        return StepOutcome::Continue;
    }
    s.PredicateLut(lut, s.insn.Bits(87, 4), s.insn.Bits(77, 4), s.insn.Bits(68, 4), target,
                   s.insn.Bits(67, 1) != 0);
    return StepOutcome::Continue;
}

inline StepOutcome LowerUplop3(LoweringState& s) {
    const u32 target = s.insn.Bits(81, 3);
    const u32 lut = s.insn.Bits(64, 3) | (s.insn.Bits(72, 5) << 3);
    if (s.insn.Bits(84, 3) != 7 || s.insn.Bits(67, 1) || s.insn.Bits(16, 8) || s.insn.words[1]) {
        return s.Fail("native uniform predicate LUT mode");
    }
    if (target == 7) return StepOutcome::Continue;
    const auto slot = [](u32 op) {
        return (op & 7) == 7 ? op : (op & 8) | (6 - (op & 7));
    };
    s.predicate = u64{slot(s.native_predicate)} << 16;
    s.SavePredicate(0x7f, 254);
    s.LoadPredicateFromUniform(0x7f);
    s.PredicateLut(lut, slot(s.insn.Bits(87, 4)), slot(s.insn.Bits(77, 4)),
                   slot(s.insn.Bits(68, 4)), 6 - target);
    s.MergePredicateToUniform(1U << (6 - target));
    s.RestorePredicate(0x7f, 254);
    return StepOutcome::Continue;
}

inline StepOutcome LowerUp2ur(LoweringState& s) {
    const u32 target = s.UniformRegister(s.insn.Bits(16, 8));
    const u32 mask = s.insn.words[1];
    if (target == ~0U || s.insn.Bits(24, 8) != 63 || s.native_predicate != 7 ||
        s.insn.words[2] != 0x08000000 || mask > 0x7f) {
        return s.Fail("native uniform predicate move mode");
    }
    if (target == 255) return StepOutcome::Continue;
    s.MovImm(target, 0);
    for (u32 k = 0; k < 7; ++k) {
        if (!((mask >> k) & 1)) continue;
        s.Emit(0x3800000000070000ULL | 250 | (u64{239} << 8) | (u64{(6 - k) | (1U << 8)} << 20));
        s.Emit(0x36f0000000070000ULL | target | (u64{250} << 8) | (u64{k | (1U << 8)} << 20) |
               (u64{target} << 39));
    }
    return StepOutcome::Continue;
}

inline StepOutcome LowerMatchAll(LoweringState& s) {
    const u32 source = s.insn.Bits(24, 8);
    const u32 target = s.insn.Bits(81, 3);
    const u32 words = s.insn.Bits(73, 1) ? 2 : 1;
    const u32 scratch = target == 6 ? 5U : 6U;
    if (s.dest != 255 || source >= 254 || (words == 2 && (source & 1)) || target == 7 ||
        s.native_predicate != 7 || s.insn.words[1] || (s.insn.words[2] & ~0xe0200U) != 0) {
        return s.Fail("native warp match mode");
    }
    s.SavePredicate(1U << scratch);
    s.EmitFirstActiveLane(7, 7);
    for (u32 word = 0; word < words; ++word) {
        s.Emit(0xef10000000070000ULL | (251 + word) | (u64{source + word} << 8) |
               (u64{250} << 20) | (u64{1} << 29) | (u64{31} << 34) | (u64{7} << 48));
    }
    s.Emit(0x5b60000000070000ULL | 7 | (u64{scratch} << 3) | (u64{source} << 8) |
           (u64{251} << 20) | (u64{7} << 39) | (u64{2} << 49));
    if (words == 2) {
        s.Emit(0x5b60000000070000ULL | 7 | (u64{scratch} << 3) | (u64{source + 1} << 8) |
               (u64{252} << 20) | (u64{scratch} << 39) | (u64{2} << 49));
    }
    s.Emit(0x50d8000000070000ULL | 255 | (u64{scratch} << 39) | (u64{target} << 45));
    s.RestorePredicate(1U << scratch);
    return StepOutcome::Continue;
}

inline StepOutcome LowerRedux(LoweringState& s) {
    const u32 source = s.insn.Bits(24, 8);
    const u32 target = s.UniformRegister(s.DestReg());
    const u32 mode = s.insn.words[2] & ~0x200U;
    const bool maximum = mode == 0x14000;
    const bool minimum = mode == 0x10000;
    const bool signed_order = s.insn.Bits(73, 1) != 0;
    const u32 logical = s.insn.words[2] == 0x4000 ? 1U : s.insn.words[2] == 0x8000 ? 2U : 0U;
    if (target == ~0U || target == 255 || s.insn.words[1] ||
        (s.insn.words[2] != 0xc000 && !maximum && !minimum && !logical) ||
        (signed_order && !maximum && !minimum) || s.native_predicate != 7) {
        return s.Fail("native warp sum mode");
    }
    s.Emit(0x50d8000000070000ULL | 250 | (u64{7} << 39) | (u64{7} << 45) | (u64{1} << 48));
    s.MovImm(target, minimum ? ~0U : 0U);
    for (u32 lane = 0; lane < 32; ++lane) {
        s.Emit(0xef10000000070000ULL | 251 | (u64{source} << 8) | (u64{lane} << 20) |
               (u64{1} << 28) | (u64{1} << 29) | (u64{31} << 34) | (u64{7} << 48));
        if (signed_order) {
            s.Emit(0x0400000000070000ULL | 251 | (u64{251} << 8) | (u64{0x80000000U} << 20) |
                   (u64{2} << 53));
        }
        s.Emit(0x3828000000070000ULL | 252 | (u64{250} << 8) | (u64{lane} << 20));
        s.Emit(0x0400000000070000ULL | 252 | (u64{252} << 8) | (u64{1} << 20));
        s.Emit(0x5c10000000070000ULL | 252 | (u64{255} << 8) | (u64{252} << 20) | (u64{1} << 48));
        s.Emit(0x5c40000000070000ULL | 251 | (u64{251} << 8) | (u64{252} << 20) | (u64{7} << 48) |
               (u64{minimum} << 40) | (u64{minimum} << 41));
        if (minimum) {
            s.Emit(0x5c20000000070000ULL | target | (u64{target} << 8) | (u64{251} << 20) |
                   (u64{7} << 39));
        } else if (maximum) {
            s.Emit(0x5c20000000070000ULL | target | (u64{target} << 8) | (u64{251} << 20) |
                   (u64{15} << 39));
        } else if (logical) {
            s.Emit(0x5c40000000070000ULL | target | (u64{target} << 8) | (u64{251} << 20) |
                   (u64{logical} << 41) | (u64{7} << 48));
        } else {
            s.Emit(0x5c10000000070000ULL | target | (u64{target} << 8) | (u64{251} << 20));
        }
    }
    if (signed_order) {
        s.Emit(0x0400000000070000ULL | target | (u64{target} << 8) | (u64{0x80000000U} << 20) |
               (u64{2} << 53));
    }
    return StepOutcome::Continue;
}

inline StepOutcome LowerUisetp(LoweringState& s) {
    const u32 output = s.insn.Bits(81, 3);
    const u32 accum = s.insn.Bits(87, 3);
    const u32 accum_neg = s.insn.Bits(90, 1);
    const u32 set_op = s.insn.Bits(74, 2);
    const u32 a = s.UniformRegister(s.insn.Bits(24, 8));
    const u32 b = s.opcode == 0x88c ? 252U : s.UniformRegister(s.insn.Bits(32, 8));
    if (output > 6 || s.insn.Bits(84, 3) != 7 || s.insn.Bits(72, 1) || set_op == 3 || a == ~0U ||
        b == ~0U) {
        return s.Fail("native uniform comparison mode");
    }
    const u32 temporary = 6 - output;
    const u32 accum_pred = accum == 7 ? 7U : 6 - accum;
    const bool guarded = s.native_predicate != 7;
    const u32 load_mask = (accum == 7 ? 0U : (1U << accum_pred)) |
                          (guarded ? (1U << temporary) | (1U << s.guard_slot) : 0U);
    const u32 mask = (1U << temporary) | load_mask;
    if (s.opcode == 0x88c) {
        s.Emit(0x0100000000000000ULL | (u64{7} << 16) | 252 | (u64{15} << 12) |
               (u64{s.insn.words[1]} << 20));
    }
    s.SavePredicate(mask);
    if (load_mask) s.LoadPredicateFromUniform(load_mask);
    s.Emit(0x5b60000000000000ULL |
           (u64{guarded ? (s.native_predicate & 8) | s.guard_slot : 7U} << 16) | 7 |
           (u64{temporary} << 3) | (u64{a} << 8) | (u64{b} << 20) | (u64{accum_pred} << 39) |
           (u64{accum_neg} << 42) | (u64{set_op} << 45) | (u64{s.insn.Bits(73, 1)} << 48) |
           (u64{s.insn.Bits(76, 3)} << 49));
    s.MergePredicateToUniform(1U << temporary);
    s.RestorePredicate(mask);
    return StepOutcome::Continue;
}

inline StepOutcome LowerUsel(LoweringState& s) {
    const u32 condition = s.insn.Bits(87, 3);
    const u32 target = s.UniformRegister(s.DestReg());
    const u32 a = s.UniformRegister(s.insn.Bits(24, 8));
    const u32 b = s.opcode == 0x887 ? 252U : s.UniformRegister(s.insn.Bits(32, 8));
    if (condition > 6 || target == ~0U || a == ~0U || b == ~0U ||
        (s.insn.words[2] & ~0x07800000U) != 0x08000000U) {
        return s.Fail("native uniform select mode");
    }
    // Check for the unsigned clamp idiom (UISETP followed closely by USEL) used for jump tables.
    u32 compare = s.index;
    for (u32 back = 1; back <= 8 && back <= s.index; ++back) {
        const u32 earlier = s.code[s.index - back].Bits(0, 12);
        const u32 datapath = earlier & 0x1ff;
        if (earlier == 0x88c) {
            compare = s.index - back;
            break;
        }
        if ((datapath >= 0x080 && datapath <= 0x0bf) ||
            (datapath >= 0x1c2 && datapath <= 0x1c4) || (earlier >= 0x940 && earlier <= 0x95f)) {
            break;
        }
    }
    const bool target_between = std::any_of(s.relocations.begin(), s.relocations.end(),
                                            [&](const Relocation& r) {
                                                return r.target > compare && r.target <= s.index;
                                            });
    if (s.opcode == 0x887 && s.native_predicate == 7 && compare < s.index && !target_between &&
        s.insn.words[1] <= 0x7ffff && s.code[compare].Bits(12, 4) == 7 &&
        s.code[compare].Bits(24, 8) == s.insn.Bits(24, 8) &&
        s.code[compare].words[1] == s.insn.words[1] &&
        s.code[compare].words[2] == (0x0bf01070U | (condition << 17)) &&
        s.insn.words[2] == (0x08000000U | (condition << 23))) {
        s.Emit(0x3820000000070000ULL | target | (u64{a} << 8) | (u64{s.insn.words[1]} << 20) |
               (u64{7} << 39));
        return StepOutcome::Continue;
    }
    if (s.opcode == 0x887) {
        s.Emit(0x0100000000000000ULL | (u64{7} << 16) | 252 | (u64{15} << 12) |
               (u64{s.insn.words[1]} << 20));
    }
    const u32 temporary = 6 - condition;
    const u32 mask = (1U << temporary) | (s.native_predicate != 7 ? 1U << s.guard_slot : 0U);
    s.SavePredicate(mask);
    s.LoadPredicateFromUniform(mask);
    s.Emit(0x5ca0000000000000ULL |
           (u64{(s.native_predicate & 8) | (s.native_predicate != 7 ? s.guard_slot : 7U)} << 16) |
           target | (u64{a} << 8) | (u64{b} << 20) | (u64{temporary} << 39) |
           (u64{s.insn.Bits(90, 1)} << 42));
    s.RestorePredicate(mask);
    return StepOutcome::Continue;
}

inline StepOutcome LowerSetp(LoweringState& s) {
    const bool floating = (s.opcode & 0x1ff) == 0xb;
    if (!floating && s.insn.Bits(72, 1)) {
        const u32 compare = s.insn.Bits(76, 3);
        const u32 destination = s.insn.Bits(81, 3);
        const u32 destination_b = s.insn.Bits(84, 3);
        const u32 low = s.insn.Bits(68, 4);
        const u32 accumulate = s.insn.Bits(87, 4);
        const u32 combine = s.insn.Bits(74, 2);
        if (compare == 0 || compare == 7 || combine == 3) {
            return s.Fail("native extended integer comparison mode");
        }
        const u32 a = s.Operand(0, false);
        const u32 b = s.Operand(1, false);
        u32 temporary = 0;
        while (temporary == destination || temporary == destination_b || temporary == (low & 7) ||
               temporary == (accumulate & 7) || temporary == s.insn.Bits(12, 3)) {
            ++temporary;
        }
        const u32 mask = 1U << temporary;
        s.SavePredicate(mask);
        const auto isetp = [&](u32 op, u32 input, u32 comb) {
            return 0x5b60000000000000ULL | s.predicate | 7 | (u64{temporary} << 3) |
                   (u64{a} << 8) | (u64{b} << 20) | (u64{input & 7} << 39) |
                   (u64{input >> 3} << 42) | (u64{comb} << 45) |
                   (u64{s.insn.Bits(73, 1)} << 48) | (u64{op} << 49);
        };
        constexpr u32 And = 0, Or = 1, Lt = 1, Eq = 2, Gt = 4, Ne = 5;
        if (compare == Eq) {
            s.Emit(isetp(Eq, low, And));
        } else if (compare == Ne) {
            s.Emit(isetp(Ne, low, Or));
        } else {
            s.Emit(isetp(Eq, low, And));
            s.Emit(isetp(compare <= 3 ? Lt : Gt, temporary, Or));
        }
        s.Emit(0x5090000000000000ULL | s.predicate | destination_b | (u64{destination} << 3) |
               (u64{temporary} << 12) | (u64{7} << 29) | (u64{accumulate & 7} << 39) |
               (u64{accumulate >> 3} << 42) | (u64{combine} << 45));
        s.RestorePredicate(mask);
        return StepOutcome::Continue;
    }
    const u32 a = s.Operand(0, floating);
    const u32 b = s.Operand(1, floating);
    const u32 combine = s.insn.Bits(74, 2);
    if (combine > 2) return s.Fail("native predicate combination");
    u64 out = (floating ? 0x5bb0000000000000ULL : 0x5b60000000000000ULL) | s.predicate |
              s.insn.Bits(84, 3) | (u64{s.insn.Bits(81, 3)} << 3) | (u64{a} << 8) |
              (u64{b} << 20) | (u64{s.insn.Bits(87, 3)} << 39) | (u64{s.insn.Bits(90, 1)} << 42) |
              (u64{combine} << 45);
    if (floating) {
        out |= (u64{s.insn.Bits(80, 1)} << 47) | (u64{s.insn.Bits(76, 4)} << 48);
    } else {
        out |= (u64{s.insn.Bits(73, 1)} << 48) | (u64{s.insn.Bits(76, 3)} << 49);
    }
    s.Emit(out);
    return StepOutcome::Continue;
}

inline StepOutcome LowerShfl(LoweringState& s) {
    if (s.opcode == 0x389) {
        const bool lane_imm = s.insn.Bits(80, 1) != 0;
        const bool clamp_imm = s.insn.Bits(79, 1) != 0;
        const u32 mode = s.insn.Bits(76, 2);
        const u32 lane = lane_imm ? s.insn.Bits(32, 5) : s.insn.Bits(32, 8);
        const u32 clamp_field = clamp_imm ? s.insn.Bits(40, 13) : s.insn.Bits(64, 8);
        if (s.insn.Bits(78, 1) ||
            (s.insn.words[2] & ~(0x000fb000U | (clamp_imm ? 0U : 0xffU))) != 0) {
            return s.Fail("native shuffle mode");
        }
        s.Emit(0xef10000000000000ULL | s.predicate | s.dest | (u64{s.insn.Bits(24, 8)} << 8) |
               (u64{lane} << 20) | (u64{lane_imm} << 28) | (u64{clamp_imm} << 29) |
               (u64{mode} << 30) | (u64{clamp_field} << (clamp_imm ? 34 : 39)) |
               (u64{s.insn.Bits(81, 3)} << 48));
        return StepOutcome::Continue;
    }
    if (s.opcode == 0xf89) {
        const u32 lane = s.insn.Bits(53, 5);
        const u32 mask = s.insn.Bits(40, 13);
        const u32 mode = s.insn.Bits(58, 2);
        if (s.insn.words[2] != 0x000e0000 || s.insn.Bits(32, 8) || s.insn.Bits(60, 4)) {
            return s.Fail("native immediate shuffle mode");
        }
        s.Emit(s.Base(0xef10000000000000ULL) | (u64{s.insn.Bits(24, 8)} << 8) | (u64{lane} << 20) |
               (u64{1} << 28) | (u64{1} << 29) | (u64{mode} << 30) | (u64{mask} << 34) |
               (u64{7} << 48));
        return StepOutcome::Continue;
    }
    if (s.opcode == 0x989) {
        if ((s.insn.words[1] & 0xf01fffffU) || (s.insn.words[2] & ~0x000e00ffU)) {
            return s.Fail("native register-mask shuffle mode");
        }
        s.Emit(s.Base(0xef10000000000000ULL) | (u64{s.insn.Bits(24, 8)} << 8) |
               (u64{s.insn.Bits(53, 5)} << 20) | (u64{1} << 28) |
               (u64{s.insn.Bits(58, 2)} << 30) | (u64{s.insn.Bits(64, 8)} << 39) |
               (u64{s.insn.Bits(81, 3)} << 48));
        return StepOutcome::Continue;
    }
    if ((s.insn.words[2] & ~0x000e0000U) || s.insn.Bits(53, 5) || s.insn.Bits(60, 4)) {
        return s.Fail("native shuffle mode");
    }
    s.Emit(0xef10000000000000ULL | s.predicate | s.dest | (u64{s.insn.Bits(24, 8)} << 8) |
           (u64{s.insn.Bits(32, 8)} << 20) | (u64{1} << 29) | (u64{s.insn.Bits(58, 2)} << 30) |
           (u64{s.insn.Bits(40, 13)} << 34) | (u64{s.insn.Bits(81, 3)} << 48));
    return StepOutcome::Continue;
}

inline std::optional<StepOutcome> TryLowerPredicateOrWarpOp(LoweringState& s) {
    switch (s.opcode) {
    case 0x806:
        return LowerVote(s);
    case 0x886:
        return LowerVoteU(s);
    case 0x3c2:
        return LowerR2UR(s);
    case 0x81c:
        return LowerPlop3(s);
    case 0x89c:
        return LowerUplop3(s);
    case 0x883:
        return LowerUp2ur(s);
    case 0x389: case 0xf89: case 0x989: case 0x589:
        return LowerShfl(s);
    case 0x3a1:
        return LowerMatchAll(s);
    case 0x80d: {
        const u32 first = s.insn.Bits(81, 3);
        const u32 second = s.insn.Bits(84, 3);
        if (s.insn.Bits(87, 4) != 7 || s.insn.Bits(16, 16)) {
            return s.Fail("native CSM test mode");
        }
        for (const u32 target : {first, second}) {
            if (target != 7) {
                s.Emit(0x5090000000000000ULL | s.predicate | (u64{target} << 3) | 7 |
                       (u64{7} << 12) | (u64{1} << 15) | (u64{7} << 29) | (u64{7} << 39));
            }
        }
        return StepOutcome::Continue;
    }
    case 0x3c4:
        return LowerRedux(s);
    case 0x28c: case 0x88c:
        return LowerUisetp(s);
    case 0x287: case 0x887:
        return LowerUsel(s);
    case 0x803:
        if (s.insn.words[1] > 0x7f || (s.insn.words[2] & ~0x3000U)) {
            return s.Fail("native predicate-to-register mode");
        }
        s.Emit(s.Base(0x38e8000000000000ULL) | (u64{s.insn.Bits(24, 8)} << 8) |
               (u64{s.insn.words[1]} << 20) | (u64{s.insn.Bits(76, 2)} << 41));
        return StepOutcome::Continue;
    case 0x804:
        if (s.insn.Bits(16, 8) || s.insn.words[1] > 0x7f || (s.insn.words[2] & ~0x3000U)) {
            return s.Fail("native register-to-predicate mode");
        }
        s.Emit(0x38f0000000000000ULL | s.predicate | (u64{s.insn.Bits(24, 8)} << 8) |
               (u64{s.insn.words[1]} << 20) | (u64{s.insn.Bits(76, 2)} << 41));
        return StepOutcome::Continue;
    case 0x20b: case 0x80b: case 0xa0b: case 0xc0b:
    case 0x20c: case 0x80c: case 0xa0c: case 0xc0c:
        return LowerSetp(s);
    default:
        return std::nullopt;
    }
}

} // namespace Shader::Ampere::detail
