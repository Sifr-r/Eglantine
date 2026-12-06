// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include "shader_recompiler/frontend/ampere/translate/translator.h"

namespace Shader::Ampere::Translate {

TranslateOutcome AmpereTranslator::TranslatePlop3(const Instruction& insn, u32 opcode,
                                                  const GuardState& guard) {
    const bool is_uniform = opcode == 0x89c;
    const u32 p0 = insn.Bits(81, 3);
    const u32 p1 = insn.Bits(84, 3);
    const u32 lut0 = insn.Bits(16, 8);
    const auto read_p = [&](u32 bits) -> IR::U1 { return ReadPred(bits, is_uniform); };
    const IR::U1 a = read_p(insn.Bits(87, 4));
    const IR::U1 b = read_p(insn.Bits(77, 4));
    const IR::U1 c = read_p(insn.Bits(64, 4));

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
    if (p1 < 7) {
        const u32 lut1 = insn.Bits(72, 5) | (insn.Bits(68, 3) << 5);
        WritePred(p1, eval_lut(lut1), guard, is_uniform);
    }
    return {};
}

TranslateOutcome AmpereTranslator::TranslateVote(const Instruction& insn, const GuardState& guard) {
    const u32 mode = insn.Bits(72, 2);
    const IR::U1 pred = ReadPred(insn.Bits(87, 4));
    WriteReg(insn.Bits(16, 8), ir.SubgroupBallot(pred), guard);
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
        WritePred(pout, res, guard);
    }
    return {};
}

TranslateOutcome AmpereTranslator::TranslateShfl(const Instruction& insn, const GuardState& guard) {
    const u32 mode = insn.Bits(76, 2);
    const IR::U32 val = ReadReg(insn.Bits(24, 8));
    const IR::U32 lane =
        insn.Bits(80, 1) != 0 ? ir.Imm32(insn.Bits(32, 5)) : ReadReg(insn.Bits(32, 8));
    const IR::U32 clamp =
        insn.Bits(79, 1) != 0 ? ir.Imm32(insn.Bits(40, 13)) : ReadReg(insn.Bits(64, 8));
    const IR::U32 seg = ir.Imm32(0U);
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
    WriteReg(insn.Bits(16, 8), res, guard);
    return {};
}

TranslateOutcome AmpereTranslator::TranslateP2r(const Instruction&, u32, const GuardState&) {
    return Fail("P2R not yet implemented in native IR");
}

TranslateOutcome AmpereTranslator::TranslateR2p(const Instruction&, u32, const GuardState&) {
    return Fail("R2P not yet implemented in native IR");
}

TranslateOutcome AmpereTranslator::TranslateUp2ur(const Instruction&, u32, const GuardState&) {
    return Fail("UP2UR not yet implemented in native IR");
}

TranslateOutcome AmpereTranslator::TranslateR2ur(const Instruction&, u32, const GuardState&) {
    return Fail("R2UR not yet implemented in native IR");
}

TranslateOutcome AmpereTranslator::TranslateMatchAll(const Instruction&, u32, const GuardState&) {
    return Fail("MATCH.ALL not yet implemented in native IR");
}

TranslateOutcome AmpereTranslator::TranslateRedux(const Instruction&, u32, const GuardState&) {
    return Fail("REDUX not yet implemented in native IR");
}

TranslateOutcome AmpereTranslator::TranslateCsmtest(const Instruction&, u32, const GuardState&) {
    return Fail("CSMTEST not yet implemented in native IR");
}

} // namespace Shader::Ampere::Translate
