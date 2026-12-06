// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include "shader_recompiler/frontend/ampere/translate/translator.h"

namespace Shader::Ampere::Translate {
namespace {

IR::U1 EvaluateIntCmp(IR::IREmitter& ir, u32 cmp, bool is_signed, const IR::U32& a,
                      const IR::U32& b) {
    switch (cmp) {
    case 0:
        return ir.Imm1(false);
    case 1:
        return ir.ILessThan(a, b, is_signed);
    case 2:
        return ir.IEqual(a, b);
    case 3:
        return ir.ILessThanEqual(a, b, is_signed);
    case 4:
        return ir.IGreaterThan(a, b, is_signed);
    case 5:
        return ir.INotEqual(a, b);
    case 6:
        return ir.IGreaterThanEqual(a, b, is_signed);
    case 7:
        return ir.Imm1(true);
    default:
        return ir.Imm1(false);
    }
}

} // namespace

TranslateOutcome AmpereTranslator::TranslateMov(const Instruction& insn, u32 opcode,
                                                const GuardState& guard) {
    const u32 dst = insn.Bits(16, 8);
    if (opcode == 0x2c2) {
        WriteReg(dst, ReadReg(insn.Bits(24, 8)), guard, true);
        return {};
    }
    const bool is_uniform = opcode == 0x282 || opcode == 0x882 || opcode == 0xa82;
    WriteReg(dst, ReadAluOperand(insn, 1, false, is_uniform), guard, is_uniform);
    return {};
}

TranslateOutcome AmpereTranslator::TranslateSel(const Instruction& insn, u32 opcode,
                                                const GuardState& guard) {
    const bool is_uniform = opcode == 0x287 || opcode == 0x887 || opcode == 0xa87;
    const u32 dst = insn.Bits(16, 8);
    const IR::U32 a = ReadReg(insn.Bits(24, 8), is_uniform);
    const IR::U32 b = ReadAluOperand(insn, 1, false, is_uniform);
    const IR::U1 cond = ReadPred(insn.Bits(87, 4), is_uniform);
    WriteReg(dst, IR::U32{ir.Select(cond, a, b)}, guard, is_uniform);
    return {};
}

TranslateOutcome AmpereTranslator::TranslateLdc(const Instruction& insn, u32 opcode,
                                                const GuardState& guard) {
    const u32 dst = insn.Bits(16, 8);
    const u32 bank = RemapCbufBank(insn.Bits(54, 5));
    if (bank >= 18) {
        return Fail("invalid LDC/ULDC bank");
    }
    const u32 base_off = insn.Bits(38, 16);
    const u32 width = insn.Bits(73, 3);
    const bool is_uldc = opcode == 0xab9 || opcode == 0xabb;
    const u32 idx_reg = insn.Bits(24, 8);
    IR::U32 offset = ir.Imm32(base_off);
    if (opcode == 0xabb) {
        if (idx_reg < 63) {
            offset = ir.IAdd(offset, ReadReg(idx_reg, true));
        }
    } else if (opcode == 0xb82 && idx_reg < 255) {
        offset = ir.IAdd(offset, ReadReg(idx_reg));
    }

    auto read_word = [&](u32 extra) -> IR::U32 {
        return ir.GetCbuf(ir.Imm32(bank),
                          extra == 0 ? offset : IR::U32{ir.IAdd(offset, ir.Imm32(extra))});
    };

    IR::U32 val;
    switch (width) {
    case 0: // U8
        val = IR::U32{ir.UConvert(32, IR::U8{ir.GetCbuf(ir.Imm32(bank), offset, 8, false)})};
        break;
    case 1: // S8
        val = IR::U32{ir.SConvert(32, IR::U8{ir.GetCbuf(ir.Imm32(bank), offset, 8, true)})};
        break;
    case 2: // U16
        val = IR::U32{ir.UConvert(32, IR::U16{ir.GetCbuf(ir.Imm32(bank), offset, 16, false)})};
        break;
    case 3: // S16
        val = IR::U32{ir.SConvert(32, IR::U16{ir.GetCbuf(ir.Imm32(bank), offset, 16, true)})};
        break;
    case 4: // B32
        val = read_word(0);
        break;
    case 5: { // B64
        const IR::U32 lo = read_word(0);
        const IR::U32 hi = read_word(4);
        WriteReg(dst, lo, guard, is_uldc);
        WriteReg(dst + 1, hi, guard, is_uldc);
        return {};
    }
    default:
        return Fail("unsupported LDC/ULDC width");
    }
    WriteReg(dst, val, guard, is_uldc);
    return {};
}

TranslateOutcome AmpereTranslator::TranslateIadd3(const Instruction& insn, u32 opcode,
                                                  const GuardState& guard) {
    const bool is_uniform = opcode == 0x290 || opcode == 0x890 || opcode == 0xa90;
    const u32 dst = insn.Bits(16, 8);
    const u32 form = insn.Bits(9, 3);
    const bool neg_a = insn.Bits(72, 1) != 0;
    const bool neg_b = (form != 4) && (insn.Bits(63, 1) != 0);
    const bool neg_c = insn.Bits(75, 1) != 0;
    const bool x_mode = insn.Bits(74, 1) != 0;
    const u32 cout = insn.Bits(81, 3);
    if (cout < 7 && (neg_a || neg_b || (neg_c && !is_uniform) || x_mode ||
                     insn.Bits(64, 8) != (is_uniform ? 63U : 255U))) {
        return Fail("IADD3 complex carry fallback");
    }

    IR::U32 a = ReadReg(insn.Bits(24, 8), is_uniform);
    IR::U32 b = ReadAluOperand(insn, 1, false, is_uniform);
    IR::U32 c = is_uniform ? ReadReg(insn.Bits(64, 8), true) : ReadPackedSrc(insn, 64);

    if (neg_a) {
        a = ir.BitwiseNot(a);
    }
    if (neg_b) {
        b = ir.BitwiseNot(b);
    }
    if (neg_c && !is_uniform) {
        c = ir.BitwiseNot(c);
    }

    IR::U32 sum = ir.IAdd(ir.IAdd(a, b), c);
    if (x_mode) {
        const IR::U1 cin = ReadPred(insn.Bits(87, 4), is_uniform);
        sum = ir.IAdd(sum, IR::U32{ir.Select(cin, ir.Imm32(1U), ir.Imm32(0U))});
    } else if (neg_a || neg_b || (neg_c && !is_uniform)) {
        const u32 extra = (neg_a ? 1U : 0U) + (neg_b ? 1U : 0U) + ((neg_c && !is_uniform) ? 1U : 0U);
        sum = ir.IAdd(sum, ir.Imm32(extra));
    }

    WriteReg(dst, sum, guard, is_uniform);
    if (cout < 7) {
        WritePred(cout, ir.ILessThan(sum, a, false), guard, is_uniform);
    }
    return {};
}

TranslateOutcome AmpereTranslator::TranslateImad(const Instruction& insn, u32 opcode,
                                                 const GuardState& guard) {
    const bool is_uniform = opcode == 0x2a4 || opcode == 0x8a4 || opcode == 0xaa4;
    const bool is_wide =
        opcode == 0x225 || opcode == 0x825 || opcode == 0xa25 || opcode == 0x425 || opcode == 0x625;
    if (is_wide) {
        return Fail("IMAD.WIDE 64-bit multiply fallback");
    }
    if (insn.Bits(74, 1) != 0 || insn.Bits(76, 1) != 0 || insn.Bits(81, 3) != 7) {
        return Fail("IMAD extended/carry mode fallback");
    }
    const u32 dst = insn.Bits(16, 8);
    const u32 form = insn.Bits(9, 3);
    const IR::U32 a = ReadAluOperand(insn, 0, false, is_uniform);
    const IR::U32 b = ReadAluOperand(insn, 1, false, is_uniform);
    IR::U32 c = ReadAluOperand(insn, 2, false, is_uniform);
    const bool neg_c = (form == 3 || form == 7) ? (insn.Bits(63, 1) != 0)
                                                : (form != 2 && insn.Bits(75, 1) != 0);
    if (neg_c) {
        c = ir.INeg(c);
    }

    const IR::U32 res = ir.IAdd(ir.IMul(a, b), c);
    WriteReg(dst, res, guard, is_uniform);
    return {};
}

TranslateOutcome AmpereTranslator::TranslateLea(const Instruction& insn, u32 opcode,
                                                const GuardState& guard) {
    const bool is_uniform = opcode == 0x291 || opcode == 0x891 || opcode == 0xa91;
    const u32 dst = insn.Bits(16, 8);
    const u32 form = insn.Bits(9, 3);
    const u32 scale = insn.Bits(75, 5);
    const bool hi = insn.Bits(80, 1) != 0;
    const bool neg_b = (form != 4) && (insn.Bits(63, 1) != 0);
    if (hi) {
        return Fail("LEA.HI uses 64-bit shift fallback");
    }
    const IR::U32 a = ReadReg(insn.Bits(24, 8), is_uniform);
    IR::U32 b = ReadAluOperand(insn, 1, false, is_uniform);
    if (neg_b) {
        b = ir.INeg(b);
    }
    const IR::U32 scaled =
        scale == 0 ? a : IR::U32{ir.ShiftLeftLogical(a, ir.Imm32(scale))};
    const IR::U32 res = ir.IAdd(scaled, b);
    WriteReg(dst, res, guard, is_uniform);
    return {};
}

TranslateOutcome AmpereTranslator::TranslateLop3(const Instruction& insn, u32 opcode,
                                                 const GuardState& guard) {
    const bool is_uniform = opcode == 0x292 || opcode == 0x892 || opcode == 0xa92;
    const u32 dst = insn.Bits(16, 8);
    const u32 lut = insn.Bits(72, 8);
    const IR::U32 a = ReadReg(insn.Bits(24, 8), is_uniform);
    const IR::U32 b = ReadAluOperand(insn, 1, false, is_uniform);
    const IR::U32 c = is_uniform ? ReadReg(insn.Bits(64, 8), true) : ReadPackedSrc(insn, 64);

    // Evaluate 3-input boolean LUT over bit-slices
    IR::U32 res = ir.Imm32(0U);
    if (lut == 0xcc) {
        res = b;
    } else if (lut == 0xf0) {
        res = a;
    } else if (lut == 0xaa) {
        res = c;
    } else if (lut == 0xc0) {
        res = ir.BitwiseAnd(a, b);
    } else if (lut == 0xfc) {
        res = ir.BitwiseOr(a, b);
    } else if (lut == 0x3c) {
        res = ir.BitwiseXor(a, b);
    } else {
        const IR::U32 na = ir.BitwiseNot(a);
        const IR::U32 nb = ir.BitwiseNot(b);
        const IR::U32 nc = ir.BitwiseNot(c);
        bool first = true;
        for (u32 minterm = 0; minterm < 8; ++minterm) {
            if (((lut >> minterm) & 1U) == 0) {
                continue;
            }
            const IR::U32 ta = (minterm & 4U) != 0 ? a : na;
            const IR::U32 tb = (minterm & 2U) != 0 ? b : nb;
            const IR::U32 tc = (minterm & 1U) != 0 ? c : nc;
            const IR::U32 term = ir.BitwiseAnd(ir.BitwiseAnd(ta, tb), tc);
            res = first ? term : ir.BitwiseOr(res, term);
            first = false;
        }
    }

    WriteReg(dst, res, guard, is_uniform);
    const u32 pout = insn.Bits(81, 3);
    if (pout < 7) {
        WritePred(pout, ir.INotEqual(res, ir.Imm32(0U)), guard, is_uniform);
    }
    return {};
}

TranslateOutcome AmpereTranslator::TranslateShf(const Instruction& insn, u32 opcode,
                                                const GuardState& guard) {
    const bool is_uniform = opcode == 0x299 || opcode == 0x899 || opcode == 0xa99;
    const u32 dst = insn.Bits(16, 8);
    const u32 form = insn.Bits(9, 3);
    if (form == 2) {
        return Fail("SHF form 2 fallback");
    }
    const bool right = insn.Bits(76, 1) != 0;
    const bool hi = insn.Bits(80, 1) != 0;
    const u32 dtype = insn.Bits(73, 2);
    if (dtype == 1 || (!insn.Bits(75, 1) && (form != 4 || insn.words[1] >= 32))) {
        return Fail("SHF clamp/64-bit fallback");
    }
    const bool is_signed = dtype == 2;
    const IR::U32 a = ReadReg(insn.Bits(24, 8), is_uniform);
    const IR::U32 shift_raw = ReadAluOperand(insn, 1, false, is_uniform);
    const IR::U32 c = is_uniform ? ReadReg(insn.Bits(64, 8), true) : ReadPackedSrc(insn, 64);
    const IR::U32 shift = ir.BitwiseAnd(shift_raw, ir.Imm32(31U));

    IR::U32 res;
    if (!right && !hi) {
        res = IR::U32{ir.ShiftLeftLogical(a, shift)};
    } else if (right && hi) {
        res = is_signed ? IR::U32{ir.ShiftRightArithmetic(c, shift)}
                        : IR::U32{ir.ShiftRightLogical(c, shift)};
    } else {
        // 64-bit funnel shift (c << 32 | a)
        const IR::U64 packed = ir.PackUint2x32(ir.CompositeConstruct(a, c));
        const IR::U64 shifted =
            right ? (is_signed ? IR::U64{ir.ShiftRightArithmetic(packed, shift)}
                               : IR::U64{ir.ShiftRightLogical(packed, shift)})
                  : IR::U64{ir.ShiftLeftLogical(packed, shift)};
        const IR::Value parts = ir.UnpackUint2x32(shifted);
        res = IR::U32{ir.CompositeExtract(parts, hi ? 1U : 0U)};
    }
    WriteReg(dst, res, guard, is_uniform);
    return {};
}

TranslateOutcome AmpereTranslator::TranslateIsetp(const Instruction& insn, u32 opcode,
                                                  const GuardState& guard) {
    const bool is_uniform = opcode == 0x28c || opcode == 0x88c || opcode == 0xa8c;
    const u32 cmp = insn.Bits(76, 3);
    const bool is_signed = insn.Bits(73, 1) != 0;
    const u32 comb = insn.Bits(74, 2);
    const IR::U32 a = ReadReg(insn.Bits(24, 8), is_uniform);
    const IR::U32 b = ReadAluOperand(insn, 1, false, is_uniform);
    const IR::U1 cmp_res = EvaluateIntCmp(ir, cmp, is_signed, a, b);
    const IR::U1 accum = ReadPred(insn.Bits(87, 4), is_uniform);
    const IR::U1 p_val = EvaluateBoolComb(comb, cmp_res, accum);
    const IR::U1 q_val = EvaluateBoolComb(comb, ir.LogicalNot(cmp_res), accum);

    WritePred(insn.Bits(81, 3), p_val, guard, is_uniform);
    WritePred(insn.Bits(84, 3), q_val, guard, is_uniform);
    return {};
}

TranslateOutcome AmpereTranslator::TranslateIntMisc(const Instruction& insn, u32 opcode,
                                                    const GuardState& guard) {
    const u32 dst = insn.Bits(16, 8);
    const IR::U32 a = ReadReg(insn.Bits(24, 8));
    const IR::U32 b = ReadAluOperand(insn, 1);

    switch (opcode) {
    case 0x217:
    case 0x817:
    case 0xa17: { // IMNMX
        const bool is_signed = insn.Bits(73, 1) != 0;
        const IR::U1 p_min = ReadPred(insn.Bits(87, 4));
        const IR::U32 mn = ir.IMin(a, b, is_signed);
        const IR::U32 mx = ir.IMax(a, b, is_signed);
        WriteReg(dst, IR::U32{ir.Select(p_min, mn, mx)}, guard);
        return {};
    }
    case 0x213:
    case 0x813:
    case 0xa13: // IABS
        WriteReg(dst, ir.IAbs(b), guard);
        return {};
    case 0x309:
    case 0x909:
    case 0xb09: // POPC
        WriteReg(dst, ir.BitCount(b), guard);
        return {};
    case 0x301:
    case 0x901:
    case 0xb01: // BREV
        WriteReg(dst, ir.BitReverse(b), guard);
        return {};
    case 0x300:
    case 0x900:
    case 0xb00: { // FLO
        const bool is_signed = insn.Bits(73, 1) != 0;
        const IR::U32 inv_b = insn.Bits(74, 1) != 0 ? ir.BitwiseNot(b) : b;
        WriteReg(dst, is_signed ? ir.FindSMsb(inv_b) : ir.FindUMsb(inv_b), guard);
        return {};
    }
    case 0x21a:
    case 0x81a:
    case 0xa1a: { // SGXT
        const bool is_signed = insn.Bits(73, 1) != 0;
        WriteReg(dst, ir.BitFieldExtract(a, ir.Imm32(0U), b, is_signed), guard);
        return {};
    }
    case 0x216:
    case 0x816:
    case 0xa16: // PRMT
        return Fail("PRMT fallback");
    default:
        return Fail("unsupported integer misc op");
    }
}

} // namespace Shader::Ampere::Translate
