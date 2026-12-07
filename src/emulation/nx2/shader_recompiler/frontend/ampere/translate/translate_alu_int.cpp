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

void AccumAddCarry(IR::IREmitter& ir, IR::U32& sum, IR::U32& total_carries, const IR::U32& addend) {
    const IR::U32 next_sum = ir.IAdd(sum, addend);
    const IR::U1 carry = ir.ILessThan(next_sum, sum, false);
    total_carries = ir.IAdd(total_carries, IR::U32{ir.Select(carry, ir.Imm32(1U), ir.Imm32(0U))});
    sum = next_sum;
}

std::pair<IR::U32, IR::U32> Mul64(IR::IREmitter& ir, const IR::U32& a, const IR::U32& b,
                                  bool is_signed) {
    const IR::U32 mask16 = ir.Imm32(0xffffU);
    const IR::U32 shift16 = ir.Imm32(16U);
    const IR::U32 a_lo = ir.BitwiseAnd(a, mask16);
    const IR::U32 a_hi = IR::U32{ir.ShiftRightLogical(a, shift16)};
    const IR::U32 b_lo = ir.BitwiseAnd(b, mask16);
    const IR::U32 b_hi = IR::U32{ir.ShiftRightLogical(b, shift16)};

    const IR::U32 p00 = ir.IMul(a_lo, b_lo);
    const IR::U32 p01 = ir.IMul(a_lo, b_hi);
    const IR::U32 p10 = ir.IMul(a_hi, b_lo);
    const IR::U32 p11 = ir.IMul(a_hi, b_hi);

    const IR::U32 mid = ir.IAdd(ir.IAdd(IR::U32{ir.ShiftRightLogical(p00, shift16)},
                                        ir.BitwiseAnd(p01, mask16)),
                                ir.BitwiseAnd(p10, mask16));
    const IR::U32 lo = ir.BitwiseOr(IR::U32{ir.ShiftLeftLogical(mid, shift16)},
                                    ir.BitwiseAnd(p00, mask16));
    IR::U32 hi = ir.IAdd(ir.IAdd(p11, IR::U32{ir.ShiftRightLogical(p01, shift16)}),
                         ir.IAdd(IR::U32{ir.ShiftRightLogical(p10, shift16)},
                                 IR::U32{ir.ShiftRightLogical(mid, shift16)}));
    if (is_signed) {
        const IR::U32 c31 = ir.Imm32(31U);
        const IR::U32 a_neg_mask = IR::U32{ir.ShiftRightArithmetic(a, c31)};
        const IR::U32 b_neg_mask = IR::U32{ir.ShiftRightArithmetic(b, c31)};
        const IR::U32 corr_a = ir.BitwiseAnd(a_neg_mask, b);
        const IR::U32 corr_b = ir.BitwiseAnd(b_neg_mask, a);
        hi = IR::U32{ir.ISub(IR::U32{ir.ISub(hi, corr_a)}, corr_b)};
    }
    return {lo, hi};
}

IR::U32 ComputeFloVal(IR::IREmitter& ir, const IR::U32& value, bool is_signed, bool shamt) {
    const IR::U32 msb = is_signed ? ir.FindSMsb(value) : ir.FindUMsb(value);
    if (!shamt) {
        return msb;
    }
    const IR::U32 neg1 = ir.Imm32(0xffffffffU);
    const IR::U1 is_neg1 = ir.IEqual(msb, neg1);
    const IR::U32 diff = IR::U32{ir.ISub(ir.Imm32(31U), msb)};
    return IR::U32{ir.Select(is_neg1, neg1, diff)};
}

IR::U32 CombineShfPair(IR::IREmitter& ir, bool right, const IR::U32& a, const IR::U32& c,
                       const IR::U32& sh_mod, const IR::U32& inv_sh, const IR::U1& is_zero) {
    const IR::U32 comb = right
                             ? ir.BitwiseOr(IR::U32{ir.ShiftLeftLogical(c, inv_sh)},
                                            IR::U32{ir.ShiftRightLogical(a, sh_mod)})
                             : ir.BitwiseOr(IR::U32{ir.ShiftLeftLogical(c, sh_mod)},
                                            IR::U32{ir.ShiftRightLogical(a, inv_sh)});
    return IR::U32{ir.Select(is_zero, right ? a : c, comb)};
}

IR::U32 EvalPrmtImm(IR::IREmitter& ir, const IR::U32& a, const IR::U32& c, u32 sel) {
    IR::U32 acc = ir.Imm32(0U);
    for (u32 lane = 0; lane < 4U; ++lane) {
        const u32 nibble = (sel >> (lane * 4U)) & 0xfU;
        const IR::U32& src_word = (nibble & 4U) != 0 ? c : a;
        const u32 byte_idx = nibble & 3U;
        IR::U32 extracted;
        if ((nibble & 8U) != 0) {
            const IR::U32 sbyte = ir.BitFieldExtract(src_word, ir.Imm32(byte_idx * 8U + 7U),
                                                     ir.Imm32(1U), true);
            extracted = ir.BitwiseAnd(sbyte, ir.Imm32(0xffU));
        } else {
            extracted =
                ir.BitFieldExtract(src_word, ir.Imm32(byte_idx * 8U), ir.Imm32(8U), false);
        }
        const IR::U32 shifted =
            lane == 0U ? extracted : IR::U32{ir.ShiftLeftLogical(extracted, ir.Imm32(lane * 8U))};
        acc = ir.BitwiseOr(acc, shifted);
    }
    return acc;
}

IR::U32 EvalPrmtDyn(IR::IREmitter& ir, const IR::U32& a, const IR::U32& c, const IR::U32& sel) {
    IR::U32 acc = ir.Imm32(0U);
    const IR::U32 mask_ff = ir.Imm32(0xffU);
    const IR::U32 zero = ir.Imm32(0U);
    for (u32 lane = 0; lane < 4U; ++lane) {
        const IR::U32 nibble =
            ir.BitFieldExtract(sel, ir.Imm32(lane * 4U), ir.Imm32(4U), false);
        const IR::U1 use_c = ir.INotEqual(ir.BitwiseAnd(nibble, ir.Imm32(4U)), zero);
        const IR::U32 src_word = IR::U32{ir.Select(use_c, c, a)};
        const IR::U32 byte_idx = ir.BitwiseAnd(nibble, ir.Imm32(3U));
        const IR::U32 bit_off = IR::U32{ir.ShiftLeftLogical(byte_idx, ir.Imm32(3U))};
        const IR::U32 byte_val = ir.BitFieldExtract(src_word, bit_off, ir.Imm32(8U), false);
        const IR::U1 sign_ext = ir.INotEqual(ir.BitwiseAnd(nibble, ir.Imm32(8U)), zero);
        const IR::U32 sbyte = ir.BitFieldExtract(src_word, ir.IAdd(bit_off, ir.Imm32(7U)),
                                                 ir.Imm32(1U), true);
        const IR::U32 sign_byte = ir.BitwiseAnd(sbyte, mask_ff);
        const IR::U32 extracted = IR::U32{ir.Select(sign_ext, sign_byte, byte_val)};
        const IR::U32 shifted =
            lane == 0U ? extracted : IR::U32{ir.ShiftLeftLogical(extracted, ir.Imm32(lane * 8U))};
        acc = ir.BitwiseOr(acc, shifted);
    }
    return acc;
}

} // namespace

TranslateOutcome AmpereTranslator::TranslateMov(const Instruction& insn, u32 opcode,
                                                const GuardState& guard) {
    if (opcode == 0x2c2) {
        WriteReg(insn.Bits(16, 6), ReadReg(insn.Bits(24, 8)), guard, true);
        return {};
    }
    if (opcode == 0x2bd || opcode == 0x2be || opcode == 0x2bf) {
        const u32 dst = insn.Bits(16, 6);
        const IR::U32 src = ReadReg(insn.Bits(32, 6), true);
        IR::U32 res;
        if (opcode == 0x2bd) { // UFLO
            res = ComputeFloVal(ir, src, false, insn.Bits(74, 1) != 0);
        } else if (opcode == 0x2be) { // UBREV
            res = ir.BitReverse(src);
        } else { // UPOPC
            const IR::U32 val = insn.Bits(63, 1) != 0 ? ir.BitwiseNot(src) : src;
            res = ir.BitCount(val);
        }
        WriteReg(dst, res, guard, true);
        return {};
    }
    const bool is_uniform =
        opcode == 0x282 || opcode == 0x882 || opcode == 0xa82 || opcode == 0xc82;
    const u32 dst = is_uniform ? insn.Bits(16, 6) : insn.Bits(16, 8);
    WriteReg(dst, ReadAluOperand(insn, 1, false, is_uniform), guard, is_uniform);
    return {};
}

TranslateOutcome AmpereTranslator::TranslateSel(const Instruction& insn, u32 opcode,
                                                const GuardState& guard) {
    const bool is_uniform = opcode == 0x287 || opcode == 0x887 || opcode == 0xa87;
    const u32 dst = is_uniform ? insn.Bits(16, 6) : insn.Bits(16, 8);
    const IR::U32 a = ReadReg(insn.Bits(24, is_uniform ? 6U : 8U), is_uniform);
    const IR::U32 b = ReadAluOperand(insn, 1, false, is_uniform);
    const IR::U1 cond = ReadPred(insn.Bits(87, 4), is_uniform);
    WriteReg(dst, IR::U32{ir.Select(cond, a, b)}, guard, is_uniform);
    return {};
}

TranslateOutcome AmpereTranslator::TranslateLdc(const Instruction& insn, u32 opcode,
                                                const GuardState& guard) {
    const bool is_uldc = opcode == 0xab9 || opcode == 0xabb;
    const u32 dst = is_uldc ? insn.Bits(16, 6) : insn.Bits(16, 8);
    const u32 bank = RemapCbufBank(insn.Bits(54, 5));
    if (bank >= 18) {
        return Fail("invalid LDC/ULDC bank");
    }
    const u32 mode = opcode == 0xb82 ? insn.Bits(78, 2) : 0U;
    if (opcode == 0xb82 && mode != 0U && mode != 2U) {
        return Fail("unsupported LDC mode");
    }
    const u32 base_off = insn.Bits(38, 16);
    const u32 width = insn.Bits(73, 3);
    const u32 idx_reg = insn.Bits(24, 8);
    IR::U32 offset = ir.Imm32(base_off);
    if (opcode == 0xabb) {
        const u32 u_idx = idx_reg & 63U;
        if (u_idx < 63U) {
            offset = ir.IAdd(offset, ReadReg(u_idx, true));
        }
    } else if (opcode == 0xb82 && idx_reg < 255) {
        offset = ir.IAdd(offset, ReadReg(idx_reg));
    }
    IR::U32 eff_bank = ir.Imm32(bank);
    if (opcode == 0xb82 && mode == 2U) {
        eff_bank = ir.IAdd(eff_bank, IR::U32{ir.ShiftRightLogical(offset, ir.Imm32(16U))});
        offset = ir.BitwiseAnd(offset, ir.Imm32(0xffffU));
    }

    auto read_word = [&](u32 extra) -> IR::U32 {
        return ir.GetCbuf(eff_bank,
                          extra == 0 ? offset : IR::U32{ir.IAdd(offset, ir.Imm32(extra))});
    };

    IR::U32 val;
    switch (width) {
    case 0: // U8
        val = IR::U32{ir.GetCbuf(eff_bank, offset, 8, false)};
        break;
    case 1: // S8
        val = IR::U32{ir.GetCbuf(eff_bank, offset, 8, true)};
        break;
    case 2: // U16
        val = IR::U32{ir.GetCbuf(eff_bank, offset, 16, false)};
        break;
    case 3: // S16
        val = IR::U32{ir.GetCbuf(eff_bank, offset, 16, true)};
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
    const u32 dst = is_uniform ? insn.Bits(16, 6) : insn.Bits(16, 8);
    const u32 form = insn.Bits(9, 3);
    const bool neg_a = insn.Bits(72, 1) != 0;
    const bool neg_b = (form != 4) && (insn.Bits(63, 1) != 0);
    const bool neg_c = insn.Bits(75, 1) != 0;
    const bool x_mode = insn.Bits(74, 1) != 0;
    const u32 cout0 = insn.Bits(81, 3);
    const u32 cout1 = insn.Bits(84, 3);

    IR::U32 a = ReadReg(insn.Bits(24, is_uniform ? 6U : 8U), is_uniform);
    IR::U32 b = ReadAluOperand(insn, 1, false, is_uniform);
    IR::U32 c = is_uniform ? ReadReg(insn.Bits(64, 6), true) : ReadPackedSrc(insn, 64);

    if (neg_a) {
        a = ir.BitwiseNot(a);
    }
    if (neg_b) {
        b = ir.BitwiseNot(b);
    }
    if (neg_c) {
        c = ir.BitwiseNot(c);
    }

    IR::U32 sum = ir.IAdd(a, b);
    IR::U32 total_carries =
        IR::U32{ir.Select(ir.ILessThan(sum, a, false), ir.Imm32(1U), ir.Imm32(0U))};
    AccumAddCarry(ir, sum, total_carries, c);

    if (!x_mode) {
        const u32 neg_count = (neg_a ? 1U : 0U) + (neg_b ? 1U : 0U) + (neg_c ? 1U : 0U);
        if (neg_count > 0U) {
            AccumAddCarry(ir, sum, total_carries, ir.Imm32(neg_count));
        }
    } else {
        const u32 cin0 = insn.Bits(87, 4);
        const u32 cin1 = is_uniform ? 15U : insn.Bits(77, 4);
        for (const u32 cin : {cin0, cin1}) {
            if (cin == 15U) {
                continue;
            }
            const IR::U1 p = ReadPred(cin, is_uniform);
            AccumAddCarry(ir, sum, total_carries,
                          IR::U32{ir.Select(p, ir.Imm32(1U), ir.Imm32(0U))});
        }
    }

    WriteReg(dst, sum, guard, is_uniform);
    if (cout0 < 7U) {
        WritePred(cout0, ir.IGreaterThanEqual(total_carries, ir.Imm32(1U), false), guard,
                  is_uniform);
    }
    if (!is_uniform && cout1 < 7U) {
        WritePred(cout1, ir.IGreaterThanEqual(total_carries, ir.Imm32(2U), false), guard, false);
    }
    return {};
}

TranslateOutcome AmpereTranslator::TranslateImad(const Instruction& insn, u32 opcode,
                                                 const GuardState& guard) {
    const u32 dst = insn.Bits(16, 8);
    if (opcode == 0x226) { // IDP2A
        const bool is_signed = insn.Bits(73, 1) != 0;
        const IR::U32 a = ReadReg(insn.Bits(24, 8));
        const IR::U32 b = ReadReg(insn.Bits(32, 8));
        IR::U32 acc = ReadReg(insn.Bits(64, 8));
        for (u32 lane = 0; lane < 2U; ++lane) {
            const IR::U32 ea =
                ir.BitFieldExtract(a, ir.Imm32(lane * 16U), ir.Imm32(16U), is_signed);
            const IR::U32 eb =
                ir.BitFieldExtract(b, ir.Imm32(lane * 8U), ir.Imm32(8U), is_signed);
            acc = ir.IAdd(acc, ir.IMul(ea, eb));
        }
        WriteReg(dst, acc, guard);
        return {};
    }

    const bool is_uniform = opcode == 0x2a4 || opcode == 0x4a4 || opcode == 0x8a4 ||
                            opcode == 0xaa4 || opcode == 0x2a5 || opcode == 0x8a5;
    const u32 eff_dst = is_uniform ? (dst & 63U) : dst;
    const u32 low = opcode & 0xffU;
    const bool is_wide = low == 0x25U || low == 0xa5U;
    const bool is_hi = low == 0x27U;
    const u32 form = insn.Bits(9, 3);
    const bool is_signed = insn.Bits(73, 1) != 0;
    const bool x_mode = insn.Bits(74, 1) != 0;
    const u32 cout = insn.Bits(81, 3);
    const bool neg_c = is_uniform ? (insn.Bits(75, 1) != 0)
                                  : ((form == 3 || form == 7) ? (insn.Bits(63, 1) != 0)
                                                              : (form != 2 && insn.Bits(75, 1) != 0));

    const IR::U32 a = ReadAluOperand(insn, 0, false, is_uniform);
    const IR::U32 b = ReadAluOperand(insn, 1, false, is_uniform);

    if (is_wide || is_hi) {
        IR::U32 c_lo;
        IR::U32 c_hi;
        if (form == 3 || form == 7) {
            const u32 bank = RemapCbufBank(insn.Bits(54, 5));
            const u32 offset = insn.Bits(38, 16);
            if (bank >= 18U || offset > 0xfff8U) {
                return Fail("IMAD.WIDE/HI cbuf out of range");
            }
            c_lo = ir.GetCbuf(ir.Imm32(bank), ir.Imm32(offset));
            c_hi = ir.GetCbuf(ir.Imm32(bank), ir.Imm32(offset + 4U));
        } else if (form == 2) {
            c_lo = ir.Imm32(insn.words[1]);
            c_hi = ir.Imm32(0U);
        } else {
            const u32 c_reg = insn.Bits(64, is_uniform ? 6U : 8U);
            const u32 zero_reg = is_uniform ? 63U : 255U;
            if (c_reg >= zero_reg) {
                c_lo = ir.Imm32(0U);
                c_hi = ir.Imm32(0U);
            } else if ((c_reg & 1U) != 0) {
                return Fail("IMAD.WIDE/HI requires even register pair for c");
            } else {
                c_lo = ReadReg(c_reg, is_uniform);
                c_hi = ReadReg(c_reg + 1U, is_uniform);
            }
        }

        if (neg_c) {
            if (x_mode) {
                c_lo = ir.BitwiseNot(c_lo);
                c_hi = ir.BitwiseNot(c_hi);
            } else {
                const IR::U1 lo_is_zero = ir.IEqual(c_lo, ir.Imm32(0U));
                c_lo = ir.INeg(c_lo);
                c_hi = ir.IAdd(ir.BitwiseNot(c_hi),
                               IR::U32{ir.Select(lo_is_zero, ir.Imm32(1U), ir.Imm32(0U))});
            }
        }

        const auto [mul_lo, mul_hi] = Mul64(ir, a, b, is_signed);
        IR::U32 lo_sum = ir.IAdd(mul_lo, c_lo);
        IR::U1 lo_carry = ir.ILessThan(lo_sum, mul_lo, false);
        IR::U32 hi_partial = ir.IAdd(mul_hi, c_hi);
        IR::U1 hi_carry0 = ir.ILessThan(hi_partial, mul_hi, false);
        IR::U32 hi_sum = ir.IAdd(hi_partial,
                                 IR::U32{ir.Select(lo_carry, ir.Imm32(1U), ir.Imm32(0U))});
        IR::U1 hi_carry1 = ir.ILessThan(hi_sum, hi_partial, false);
        IR::U1 cout_val = ir.LogicalOr(hi_carry0, hi_carry1);

        if (x_mode) {
            const IR::U1 cin = ReadPred(insn.Bits(87, 4), is_uniform);
            const IR::U32 next_lo = ir.IAdd(lo_sum,
                                            IR::U32{ir.Select(cin, ir.Imm32(1U), ir.Imm32(0U))});
            const IR::U1 lo_carry2 = ir.ILessThan(next_lo, lo_sum, false);
            lo_sum = next_lo;
            const IR::U32 next_hi =
                ir.IAdd(hi_sum, IR::U32{ir.Select(lo_carry2, ir.Imm32(1U), ir.Imm32(0U))});
            const IR::U1 hi_carry2 = ir.ILessThan(next_hi, hi_sum, false);
            hi_sum = next_hi;
            cout_val = ir.LogicalOr(cout_val, hi_carry2);
        }

        if (is_wide) {
            WriteReg(eff_dst, lo_sum, guard, is_uniform);
            WriteReg(eff_dst + 1U, hi_sum, guard, is_uniform);
        } else {
            WriteReg(eff_dst, hi_sum, guard, is_uniform);
        }
        if (cout < 7U) {
            WritePred(cout, cout_val, guard, is_uniform);
        }
        return {};
    }

    IR::U32 c = ReadAluOperand(insn, 2, false, is_uniform);
    const IR::U32 prod = ir.IMul(a, b);
    IR::U32 sum;
    IR::U1 cout_val;
    if (neg_c) {
        const IR::U32 inv_c = ir.BitwiseNot(c);
        const IR::U32 partial = ir.IAdd(prod, inv_c);
        const IR::U1 carry0 = ir.ILessThan(partial, prod, false);
        const IR::U32 cin_u = x_mode
                                  ? IR::U32{ir.Select(ReadPred(insn.Bits(87, 4), is_uniform),
                                                      ir.Imm32(1U), ir.Imm32(0U))}
                                  : ir.Imm32(1U);
        sum = ir.IAdd(partial, cin_u);
        const IR::U1 carry1 = ir.ILessThan(sum, partial, false);
        cout_val = ir.LogicalOr(carry0, carry1);
    } else {
        sum = ir.IAdd(prod, c);
        const IR::U1 carry0 = ir.ILessThan(sum, prod, false);
        if (x_mode) {
            const IR::U1 cin = ReadPred(insn.Bits(87, 4), is_uniform);
            const IR::U32 next_sum =
                ir.IAdd(sum, IR::U32{ir.Select(cin, ir.Imm32(1U), ir.Imm32(0U))});
            const IR::U1 carry1 = ir.ILessThan(next_sum, sum, false);
            sum = next_sum;
            cout_val = ir.LogicalOr(carry0, carry1);
        } else {
            cout_val = carry0;
        }
    }
    WriteReg(eff_dst, sum, guard, is_uniform);
    if (cout < 7U) {
        WritePred(cout, cout_val, guard, is_uniform);
    }
    return {};
}

TranslateOutcome AmpereTranslator::TranslateLea(const Instruction& insn, u32 opcode,
                                                const GuardState& guard) {
    const bool is_uniform = opcode == 0x291 || opcode == 0x891 || opcode == 0xa91;
    const u32 dst = is_uniform ? insn.Bits(16, 6) : insn.Bits(16, 8);
    const u32 form = insn.Bits(9, 3);
    const u32 scale = insn.Bits(75, 5);
    const bool hi = insn.Bits(80, 1) != 0;
    const bool x_mode = insn.Bits(74, 1) != 0;
    const bool sx32 = insn.Bits(73, 1) != 0;
    const bool neg_b = (form != 4) && (insn.Bits(63, 1) != 0);
    const u32 carry_out = insn.Bits(81, 3);

    const IR::U32 a = ReadReg(insn.Bits(24, is_uniform ? 6U : 8U), is_uniform);
    IR::U32 b = ReadAluOperand(insn, 1, false, is_uniform);
    if (neg_b) {
        b = x_mode ? ir.BitwiseNot(b) : IR::U32{ir.INeg(b)};
    }

    if (hi) {
        const u32 c_reg = insn.Bits(64, is_uniform ? 6U : 8U);
        const bool c_is_zero = (is_uniform || (form != 2U && form != 3U && form != 7U)) &&
                               c_reg >= (is_uniform ? 63U : 255U);
        IR::U32 shifted;
        if (scale == 0U) {
            if (c_is_zero && sx32) {
                shifted = IR::U32{ir.ShiftRightArithmetic(a, ir.Imm32(31U))};
            } else {
                shifted =
                    is_uniform ? ReadReg(c_reg, true) : ReadAluOperand(insn, 2, false, false);
            }
        } else if (scale >= 32U) {
            shifted = ir.Imm32(0U);
        } else if (c_is_zero && sx32) {
            shifted = IR::U32{ir.ShiftRightArithmetic(a, ir.Imm32(32U - scale))};
        } else {
            const IR::U32 hi_a = IR::U32{ir.ShiftRightLogical(a, ir.Imm32(32U - scale))};
            const IR::U32 c_hi =
                is_uniform ? ReadReg(c_reg, true) : ReadAluOperand(insn, 2, false, false);
            const IR::U32 top_c = IR::U32{ir.ShiftLeftLogical(c_hi, ir.Imm32(scale))};
            shifted = ir.BitwiseOr(top_c, hi_a);
        }
        IR::U32 res = ir.IAdd(shifted, b);
        if (x_mode) {
            const IR::U1 cin = ReadPred(insn.Bits(87, 4), is_uniform);
            res = ir.IAdd(res, IR::U32{ir.Select(cin, ir.Imm32(1U), ir.Imm32(0U))});
        }
        WriteReg(dst, res, guard, is_uniform);
        return {};
    }

    const IR::U32 scaled =
        scale == 0U ? a : IR::U32{ir.ShiftLeftLogical(a, ir.Imm32(scale))};
    const IR::U32 res = ir.IAdd(scaled, b);
    if (carry_out < 7U) {
        WritePred(carry_out, ir.ILessThan(res, scaled, false), guard, is_uniform);
    }
    WriteReg(dst, res, guard, is_uniform);
    return {};
}

TranslateOutcome AmpereTranslator::TranslateLop3(const Instruction& insn, u32 opcode,
                                                 const GuardState& guard) {
    const bool is_uniform = opcode == 0x292 || opcode == 0x892 || opcode == 0xa92;
    const u32 dst = is_uniform ? insn.Bits(16, 6) : insn.Bits(16, 8);
    const u32 lut = insn.Bits(72, 8);
    const IR::U32 a = ReadReg(insn.Bits(24, is_uniform ? 6U : 8U), is_uniform);
    const IR::U32 b = ReadAluOperand(insn, 1, false, is_uniform);
    const IR::U32 c = is_uniform ? ReadReg(insn.Bits(64, 6), true) : ReadPackedSrc(insn, 64);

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
    const bool is_uniform =
        opcode == 0x299 || opcode == 0x499 || opcode == 0x899 || opcode == 0xa99;
    const u32 dst = is_uniform ? insn.Bits(16, 6) : insn.Bits(16, 8);
    const bool right = insn.Bits(76, 1) != 0;
    const bool hi = insn.Bits(80, 1) != 0;
    const u32 dtype = insn.Bits(73, 2);
    const bool is_signed = dtype == 0 || dtype == 2;
    const bool wrap = insn.Bits(75, 1) != 0;

    const IR::U32 a = ReadAluOperand(insn, 0, false, is_uniform);
    const IR::U32 shift_raw = ReadAluOperand(insn, 1, false, is_uniform);
    const IR::U32 c = ReadAluOperand(insn, 2, false, is_uniform);

    const IR::U32 zero = ir.Imm32(0U);
    const IR::U32 c31 = ir.Imm32(31U);
    const IR::U32 c32 = ir.Imm32(32U);
    const IR::U32 sh_mod = ir.BitwiseAnd(shift_raw, c31);
    const IR::U1 is_zero = ir.IEqual(sh_mod, zero);
    const IR::U32 inv_sh = ir.BitwiseAnd(IR::U32{ir.ISub(c32, sh_mod)}, c31);

    IR::U32 res;
    if (wrap) {
        if (right && hi) {
            res = is_signed ? IR::U32{ir.ShiftRightArithmetic(c, sh_mod)}
                            : IR::U32{ir.ShiftRightLogical(c, sh_mod)};
        } else if (!right && !hi) {
            res = IR::U32{ir.ShiftLeftLogical(a, sh_mod)};
        } else {
            res = CombineShfPair(ir, right, a, c, sh_mod, inv_sh, is_zero);
        }
        WriteReg(dst, res, guard, is_uniform);
        return {};
    }

    const IR::U1 ge_32 = ir.IGreaterThanEqual(shift_raw, c32, false);
    const IR::U1 ge_64 = ir.IGreaterThanEqual(shift_raw, ir.Imm32(64U), false);
    if (right && hi) {
        if (is_signed) {
            const IR::U32 sh = ir.IMin(shift_raw, c31, false);
            res = IR::U32{ir.ShiftRightArithmetic(c, sh)};
        } else {
            const IR::U32 base = IR::U32{ir.ShiftRightLogical(c, sh_mod)};
            res = IR::U32{ir.Select(ge_32, zero, base)};
        }
    } else if (!right && !hi) {
        const IR::U32 base = IR::U32{ir.ShiftLeftLogical(a, sh_mod)};
        res = IR::U32{ir.Select(ge_32, zero, base)};
    } else if (!right && hi) {
        const IR::U32 lt_32 = CombineShfPair(ir, false, a, c, sh_mod, inv_sh, is_zero);
        const IR::U32 mid = IR::U32{ir.ShiftLeftLogical(a, sh_mod)};
        const IR::U32 mid_or_zero = IR::U32{ir.Select(ge_64, zero, mid)};
        res = IR::U32{ir.Select(ge_32, mid_or_zero, lt_32)};
    } else {
        const IR::U32 lt_32 = CombineShfPair(ir, true, a, c, sh_mod, inv_sh, is_zero);
        const IR::U32 mid = is_signed ? IR::U32{ir.ShiftRightArithmetic(c, sh_mod)}
                                      : IR::U32{ir.ShiftRightLogical(c, sh_mod)};
        const IR::U32 hi_overflow =
            is_signed ? IR::U32{ir.ShiftRightArithmetic(c, c31)} : zero;
        const IR::U32 ge_32_res = IR::U32{ir.Select(ge_64, hi_overflow, mid)};
        res = IR::U32{ir.Select(ge_32, ge_32_res, lt_32)};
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
    const bool extended = insn.Bits(72, 1) != 0;
    const IR::U32 a = ReadReg(insn.Bits(24, is_uniform ? 6U : 8U), is_uniform);
    const IR::U32 b = ReadAluOperand(insn, 1, false, is_uniform);
    IR::U1 cmp_res = EvaluateIntCmp(ir, cmp, is_signed, a, b);
    if (extended) {
        const IR::U1 eq = ir.IEqual(a, b);
        const IR::U1 lo = ReadPred(insn.Bits(68, 4), is_uniform);
        const IR::U1 eq_and_lo = ir.LogicalAnd(eq, lo);
        switch (cmp) {
        case 2: // Eq
            cmp_res = eq_and_lo;
            break;
        case 1: // Lt
        case 4: // Gt
            cmp_res = ir.LogicalOr(cmp_res, eq_and_lo);
            break;
        case 3: // Le
            cmp_res = ir.LogicalOr(ir.ILessThan(a, b, is_signed), eq_and_lo);
            break;
        case 6: // Ge
            cmp_res = ir.LogicalOr(ir.IGreaterThan(a, b, is_signed), eq_and_lo);
            break;
        case 5: // Ne
            cmp_res = ir.LogicalOr(cmp_res, lo);
            break;
        default:
            break;
        }
    }
    const IR::U1 accum = ReadPred(insn.Bits(87, 4), is_uniform);
    const IR::U1 p_val = EvaluateBoolComb(comb, cmp_res, accum);
    const IR::U1 q_val = EvaluateBoolComb(comb, ir.LogicalNot(cmp_res), accum);

    WritePred(insn.Bits(81, 3), p_val, guard, is_uniform);
    if (!is_uniform) {
        WritePred(insn.Bits(84, 3), q_val, guard, false);
    }
    return {};
}

TranslateOutcome AmpereTranslator::TranslateIntMisc(const Instruction& insn, u32 opcode,
                                                    const GuardState& guard) {
    const bool is_uniform = opcode == 0x896;
    const u32 dst = is_uniform ? insn.Bits(16, 6) : insn.Bits(16, 8);
    const IR::U32 a = ReadReg(insn.Bits(24, is_uniform ? 6U : 8U), is_uniform);
    const IR::U32 b = ReadAluOperand(insn, 1, false, is_uniform);

    switch (opcode) {
    case 0x217:
    case 0x817:
    case 0xa17:
    case 0xc17: { // IMNMX
        const bool is_signed = insn.Bits(73, 1) != 0;
        const IR::U1 p_min = ReadPred(insn.Bits(87, 4));
        const IR::U32 mn = ir.IMin(a, b, is_signed);
        const IR::U32 mx = ir.IMax(a, b, is_signed);
        WriteReg(dst, IR::U32{ir.Select(p_min, mn, mx)}, guard);
        return {};
    }
    case 0x213:
    case 0x813:
    case 0xa13:
    case 0xc13: // IABS
        WriteReg(dst, ir.IAbs(b), guard);
        return {};
    case 0x309:
    case 0x909:
    case 0xb09:
    case 0xd09: { // POPC
        const bool inv = opcode != 0x909 && insn.Bits(63, 1) != 0;
        WriteReg(dst, ir.BitCount(inv ? ir.BitwiseNot(b) : b), guard);
        return {};
    }
    case 0x301:
    case 0x901:
    case 0xb01: // BREV
        WriteReg(dst, ir.BitReverse(b), guard);
        return {};
    case 0x300:
    case 0x900:
    case 0xb00:
    case 0xd00: { // FLO
        const bool is_signed = insn.Bits(73, 1) != 0;
        const bool inv = opcode != 0x900 && insn.Bits(63, 1) != 0;
        const bool shamt = insn.Bits(74, 1) != 0;
        const IR::U32 val = inv ? ir.BitwiseNot(b) : b;
        WriteReg(dst, ComputeFloVal(ir, val, is_signed, shamt), guard);
        return {};
    }
    case 0x21a:
    case 0x81a:
    case 0xa1a: { // SGXT
        const bool is_signed = insn.Bits(73, 1) != 0;
        if (opcode == 0x81a) {
            const u32 width = insn.words[1] & 0x3fU;
            IR::U32 res;
            if (width == 0U) {
                res = ir.Imm32(0U);
            } else if (width >= 32U) {
                res = a;
            } else {
                res = ir.BitFieldExtract(a, ir.Imm32(0U), ir.Imm32(width), is_signed);
            }
            WriteReg(dst, res, guard);
            return {};
        }
        const IR::U32 width = ir.BitwiseAnd(b, ir.Imm32(0x3fU));
        const IR::U32 clamped_w = ir.IMin(width, ir.Imm32(31U), false);
        const IR::U32 extracted = ir.BitFieldExtract(a, ir.Imm32(0U), clamped_w, is_signed);
        const IR::U1 is_zero = ir.IEqual(width, ir.Imm32(0U));
        const IR::U1 ge_32 = ir.IGreaterThanEqual(width, ir.Imm32(32U), false);
        IR::U32 res = IR::U32{ir.Select(ge_32, a, extracted)};
        res = IR::U32{ir.Select(is_zero, ir.Imm32(0U), res)};
        WriteReg(dst, res, guard);
        return {};
    }
    case 0x216:
    case 0x816:
    case 0xa16:
    case 0x896: { // PRMT / UPRMT
        const IR::U32 c = is_uniform ? ReadReg(insn.Bits(64, 6), true) : ReadPackedSrc(insn, 64);
        const IR::U32 res = (opcode == 0x816 || opcode == 0x896)
                                ? EvalPrmtImm(ir, a, c, insn.words[1] & 0xffffU)
                                : EvalPrmtDyn(ir, a, c, b);
        WriteReg(dst, res, guard, is_uniform);
        return {};
    }
    default:
        return Fail("unsupported integer misc op");
    }
}

} // namespace Shader::Ampere::Translate
