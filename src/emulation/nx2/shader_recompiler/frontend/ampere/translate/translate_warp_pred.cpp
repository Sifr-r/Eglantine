// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include "shader_recompiler/frontend/ampere/translate/translator.h"

namespace Shader::Ampere::Translate {

TranslateOutcome AmpereTranslator::TranslatePlop3(const Instruction& insn, u32 opcode,
                                                  const GuardState& guard) {
    const bool is_uniform = opcode == 0x89c;
    const u32 p0 = insn.Bits(81, 3);
    const u32 p1 = insn.Bits(84, 3);
    const u32 lut0 = insn.Bits(64, 3) | (insn.Bits(72, 5) << 3);
    const u32 lut1 = insn.Bits(16, 8);
    const bool c_uniform = is_uniform || insn.Bits(67, 1) != 0;
    const IR::U1 a = ReadPred(insn.Bits(87, 4), is_uniform);
    const IR::U1 b = ReadPred(insn.Bits(77, 4), is_uniform);
    const IR::U1 c = ReadPred(insn.Bits(68, 4), c_uniform);

    auto eval_lut = [&](u32 lut) -> IR::U1 {
        IR::U1 acc = ir.Imm1(false);
        for (u32 m = 0; m < 8; ++m) {
            if (((lut >> m) & 1U) == 0) {
                continue;
            }
            const IR::U1 ta = (m & 4U) != 0 ? a : ir.LogicalNot(a);
            const IR::U1 tb = (m & 2U) != 0 ? b : ir.LogicalNot(b);
            const IR::U1 tc = (m & 1U) != 0 ? c : ir.LogicalNot(c);
            acc = ir.LogicalOr(acc, ir.LogicalAnd(ir.LogicalAnd(ta, tb), tc));
        }
        return acc;
    };

    if (p0 < 7) {
        WritePred(p0, eval_lut(lut0), guard, is_uniform);
    }
    if (!is_uniform && p1 < 7) {
        WritePred(p1, eval_lut(lut1), guard, false);
    }
    return {};
}

TranslateOutcome AmpereTranslator::TranslateVote(const Instruction& insn, const GuardState& guard) {
    const u32 opcode = insn.Bits(0, 12);
    const bool is_uniform = opcode == 0x886;
    const u32 mode = insn.Bits(72, 2);
    if (mode > 2) {
        return Fail("unsupported VOTE mode");
    }
    const IR::U1 pred = ReadPred(insn.Bits(87, 4));
    WriteReg(is_uniform ? insn.Bits(16, 6) : insn.Bits(16, 8), ir.SubgroupBallot(pred), guard,
             is_uniform);
    const u32 pout = insn.Bits(81, 3);
    if (pout < 7) {
        IR::U1 res;
        switch (mode) {
        case 0:
            res = ir.VoteAll(pred);
            break;
        case 1:
            res = ir.VoteAny(pred);
            break;
        case 2:
            res = ir.VoteEqual(pred);
            break;
        default:
            res = ir.Imm1(false);
            break;
        }
        WritePred(pout, res, guard, is_uniform);
    }
    return {};
}

TranslateOutcome AmpereTranslator::TranslateShfl(const Instruction& insn, const GuardState& guard) {
    const u32 opcode = insn.Bits(0, 12);
    bool lane_imm = false;
    bool clamp_imm = false;
    u32 mode = 0;
    u32 lane_field = 0;
    u32 mask_field = 0;
    u32 pred_out = 7;

    if (opcode == 0x389) {
        if (insn.Bits(78, 1) != 0) {
            return Fail("unsupported SHFL mode");
        }
        lane_imm = insn.Bits(80, 1) != 0;
        clamp_imm = insn.Bits(79, 1) != 0;
        mode = insn.Bits(76, 2);
        lane_field = lane_imm ? insn.Bits(32, 5) : insn.Bits(32, 8);
        mask_field = clamp_imm ? insn.Bits(40, 13) : insn.Bits(64, 8);
        pred_out = insn.Bits(81, 3);
    } else if (opcode == 0xf89) {
        lane_imm = true;
        clamp_imm = true;
        lane_field = insn.Bits(53, 5);
        mask_field = insn.Bits(40, 13);
        mode = insn.Bits(58, 2);
    } else if (opcode == 0x989) {
        lane_imm = true;
        clamp_imm = false;
        lane_field = insn.Bits(53, 5);
        mask_field = insn.Bits(64, 8);
        mode = insn.Bits(58, 2);
        pred_out = insn.Bits(81, 3);
    } else if (opcode == 0x589) {
        lane_imm = false;
        clamp_imm = true;
        lane_field = insn.Bits(32, 8);
        mask_field = insn.Bits(40, 13);
        mode = insn.Bits(58, 2);
        pred_out = insn.Bits(81, 3);
    } else {
        return Fail("unsupported SHFL opcode");
    }

    const IR::U32 val = ReadReg(insn.Bits(24, 8));
    const IR::U32 lane = lane_imm ? ir.Imm32(lane_field) : ReadReg(lane_field);
    IR::U32 clamp;
    IR::U32 seg;
    if (clamp_imm) {
        clamp = ir.Imm32(mask_field & 0x1fU);
        seg = ir.Imm32((mask_field >> 8) & 0x1fU);
    } else {
        const IR::U32 mask_reg = ReadReg(mask_field);
        clamp = ir.BitFieldExtract(mask_reg, ir.Imm32(0U), ir.Imm32(5U), false);
        seg = ir.BitFieldExtract(mask_reg, ir.Imm32(8U), ir.Imm32(5U), false);
    }

    IR::U32 res;
    switch (mode) {
    case 0:
        res = ir.ShuffleIndex(val, lane, clamp, seg);
        break;
    case 1:
        res = ir.ShuffleUp(val, lane, clamp, seg);
        break;
    case 2:
        res = ir.ShuffleDown(val, lane, clamp, seg);
        break;
    case 3:
        res = ir.ShuffleButterfly(val, lane, clamp, seg);
        break;
    default:
        return Fail("unsupported SHFL mode");
    }
    if (pred_out < 7) {
        WritePred(pred_out, ir.GetInBoundsFromOp(res), guard);
    }
    WriteReg(insn.Bits(16, 8), res, guard);
    return {};
}

TranslateOutcome AmpereTranslator::TranslateP2r(const Instruction& insn, u32,
                                                const GuardState& guard) {
    const u32 mask = insn.words[1];
    if (mask > 0x7fU || (insn.words[2] & ~0x3000U) != 0) {
        return Fail("unsupported P2R mode");
    }
    const u32 offset = insn.Bits(76, 2) * 8U;
    IR::U32 insert = ir.Imm32(0U);
    for (u32 index = 0; index < 7; ++index) {
        if (((mask >> index) & 1U) == 0) {
            continue;
        }
        const IR::U32 bit{ir.Select(ReadPred(index), ir.Imm32(1U << (index + offset)), ir.Imm32(0U))};
        insert = ir.BitwiseOr(insert, bit);
    }
    const IR::U32 masked_out = ir.BitwiseAnd(ReadReg(insn.Bits(24, 8)), ir.Imm32(~(mask << offset)));
    WriteReg(insn.Bits(16, 8), ir.BitwiseOr(masked_out, insert), guard);
    return {};
}

TranslateOutcome AmpereTranslator::TranslateR2p(const Instruction& insn, u32,
                                                const GuardState& guard) {
    const u32 mask = insn.words[1];
    if (insn.Bits(16, 8) != 0 || mask > 0x7fU || (insn.words[2] & ~0x3000U) != 0) {
        return Fail("unsupported R2P mode");
    }
    const IR::U32 src = ReadReg(insn.Bits(24, 8));
    const u32 offset_base = insn.Bits(76, 2) * 8U;
    for (u32 index = 0; index < 7; ++index) {
        if (((mask >> index) & 1U) == 0) {
            continue;
        }
        const IR::U32 extracted =
            ir.BitFieldExtract(src, ir.Imm32(offset_base + index), ir.Imm32(1U), false);
        WritePred(index, ir.INotEqual(extracted, ir.Imm32(0U)), guard);
    }
    return {};
}

TranslateOutcome AmpereTranslator::TranslateUp2ur(const Instruction& insn, u32,
                                                  const GuardState& guard) {
    const u32 mask = insn.words[1];
    if (insn.Bits(24, 6) != 63U || insn.words[2] != 0x08000000U || mask > 0x7fU) {
        return Fail("unsupported UP2UR mode");
    }
    const u32 dst_ur = insn.Bits(16, 6);
    if (dst_ur >= 63U) {
        return {};
    }
    IR::U32 acc = ir.Imm32(0U);
    for (u32 k = 0; k < 7; ++k) {
        if (((mask >> k) & 1U) == 0) {
            continue;
        }
        const IR::U32 bit{ir.Select(ReadPred(k, true), ir.Imm32(1U << k), ir.Imm32(0U))};
        acc = ir.BitwiseOr(acc, bit);
    }
    WriteReg(dst_ur, acc, guard, true);
    return {};
}

TranslateOutcome AmpereTranslator::TranslateR2ur(const Instruction& insn, u32 opcode,
                                                  const GuardState& guard) {
    if (opcode == 0x3c2 && (insn.words[1] != 0 || insn.words[2] != 0x000e0000U)) {
        return Fail("unsupported R2UR mode");
    }
    const u32 dst_ur = insn.Bits(16, 6);
    if (dst_ur >= 63U) {
        return {};
    }
    const IR::U1 active = guard.always_true ? ir.Imm1(true) : guard.cond;
    const IR::U32 ballot = ir.SubgroupBallot(active);
    const IR::U32 lsb = ir.BitwiseAnd(ballot, ir.INeg(ballot));
    const IR::U32 first_lane = ir.FindUMsb(lsb);
    const IR::U32 val =
        ir.ShuffleIndex(ReadReg(insn.Bits(24, 8)), first_lane, ir.Imm32(31U), ir.Imm32(0U));
    const GuardState write_guard =
        guard.always_true ? guard
                          : GuardState{.always_true = false, .cond = ir.VoteAny(guard.cond)};
    WriteReg(dst_ur, val, write_guard, true);
    return {};
}

TranslateOutcome AmpereTranslator::TranslateMatchAll(const Instruction& insn, u32,
                                                     const GuardState& guard) {
    const u32 source = insn.Bits(24, 8);
    const u32 target = insn.Bits(81, 3);
    const u32 words = insn.Bits(73, 1) != 0 ? 2U : 1U;
    if (insn.Bits(16, 8) != 255U || source >= 254U || (words == 2U && (source & 1U) != 0) ||
        target == 7U || insn.words[1] != 0 || (insn.words[2] & ~0xe0200U) != 0) {
        return Fail("unsupported MATCH.ALL mode");
    }
    const IR::U32 ballot = ir.SubgroupBallot(ir.Imm1(true));
    const IR::U32 lsb = ir.BitwiseAnd(ballot, ir.INeg(ballot));
    const IR::U32 first_lane = ir.FindUMsb(lsb);
    const IR::U32 src0 = ReadReg(source);
    const IR::U32 ref0 = ir.ShuffleIndex(src0, first_lane, ir.Imm32(31U), ir.Imm32(0U));
    IR::U1 eq = ir.IEqual(src0, ref0);
    if (words == 2U) {
        const IR::U32 src1 = ReadReg(source + 1U);
        const IR::U32 ref1 = ir.ShuffleIndex(src1, first_lane, ir.Imm32(31U), ir.Imm32(0U));
        eq = ir.LogicalAnd(eq, ir.IEqual(src1, ref1));
    }
    WritePred(target, ir.VoteAll(eq), guard);
    return {};
}

TranslateOutcome AmpereTranslator::TranslateRedux(const Instruction& insn, u32,
                                                  const GuardState& guard) {
    const u32 dst_ur = insn.Bits(16, 6);
    const u32 mode = insn.words[2] & ~0x200U;
    const bool maximum = mode == 0x14000U;
    const bool minimum = mode == 0x10000U;
    const bool signed_order = insn.Bits(73, 1) != 0;
    const bool is_or = insn.words[2] == 0x4000U;
    const bool is_xor = insn.words[2] == 0x8000U;
    const bool is_sum = insn.words[2] == 0xc000U;
    if (dst_ur >= 63U || insn.words[1] != 0 ||
        (!is_sum && !maximum && !minimum && !is_or && !is_xor) ||
        (signed_order && !maximum && !minimum)) {
        return Fail("unsupported REDUX mode");
    }
    u32 id_val = 0U;
    if (minimum) {
        id_val = signed_order ? 0x7fffffffU : 0xffffffffU;
    } else if (maximum && signed_order) {
        id_val = 0x80000000U;
    }
    const IR::U32 identity = ir.Imm32(id_val);
    const IR::U32 src = ReadReg(insn.Bits(24, 8));
    const IR::U32 active_mask = ir.SubgroupBallot(ir.Imm1(true));
    IR::U32 acc = identity;
    for (u32 lane = 0; lane < 32; ++lane) {
        const IR::U32 lane_val = ir.ShuffleIndex(src, ir.Imm32(lane), ir.Imm32(31U), ir.Imm32(0U));
        const IR::U1 is_active =
            ir.INotEqual(ir.BitwiseAnd(active_mask, ir.Imm32(1U << lane)), ir.Imm32(0U));
        const IR::U32 masked{ir.Select(is_active, lane_val, identity)};
        if (minimum) {
            acc = ir.IMin(acc, masked, signed_order);
        } else if (maximum) {
            acc = ir.IMax(acc, masked, signed_order);
        } else if (is_or) {
            acc = ir.BitwiseOr(acc, masked);
        } else if (is_xor) {
            acc = ir.BitwiseXor(acc, masked);
        } else {
            acc = ir.IAdd(acc, masked);
        }
    }
    WriteReg(dst_ur, acc, guard, true);
    return {};
}

TranslateOutcome AmpereTranslator::TranslateCsmtest(const Instruction& insn, u32,
                                                    const GuardState& guard) {
    const u32 first = insn.Bits(81, 3);
    const u32 second = insn.Bits(84, 3);
    if (insn.Bits(87, 4) != 7U || insn.Bits(16, 16) != 0) {
        return Fail("unsupported CSMTEST mode");
    }
    const IR::U1 false_val = ir.Imm1(false);
    if (first < 7U) {
        WritePred(first, false_val, guard);
    }
    if (second < 7U) {
        WritePred(second, false_val, guard);
    }
    return {};
}

} // namespace Shader::Ampere::Translate
