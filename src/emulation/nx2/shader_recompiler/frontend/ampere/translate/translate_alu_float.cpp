// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include "shader_recompiler/frontend/ampere/translate/translator.h"

namespace Shader::Ampere::Translate {
namespace {

struct HalfOperand {
    IR::F32 lo;
    IR::F32 hi;
};

IR::FpRounding DecodeFpRounding(u32 bits) noexcept {
    switch (bits & 3U) {
    case 0:
        return IR::FpRounding::RN;
    case 1:
        return IR::FpRounding::RM;
    case 2:
        return IR::FpRounding::RP;
    default:
        return IR::FpRounding::RZ;
    }
}

IR::FpControl MakeFpControl(u32 round_bits, bool ftz) noexcept {
    return IR::FpControl{
        .no_contraction = false,
        .rounding = DecodeFpRounding(round_bits),
        .fmz_mode = ftz ? IR::FmzMode::FTZ : IR::FmzMode::None,
    };
}

IR::F32 ApplyRoundMode(IR::IREmitter& ir, const IR::F32& value, u32 round_mode,
                       IR::FpControl control = {}) {
    switch (round_mode & 3U) {
    case 0:
        return IR::F32{ir.FPRoundEven(value, control)};
    case 1:
        return IR::F32{ir.FPFloor(value, control)};
    case 2:
        return IR::F32{ir.FPCeil(value, control)};
    default:
        return IR::F32{ir.FPTrunc(value, control)};
    }
}

IR::F32 ClampFloatByte(IR::IREmitter& ir, const IR::F32& value) {
    const IR::F32 non_nan{ir.Select(ir.FPOrdered(value, value), value, ir.Imm32(0.0f))};
    return IR::F32{ir.FPClamp(non_nan, ir.Imm32(0.0f), ir.Imm32(255.0f))};
}

IR::U32 ConvertFloatToByte(IR::IREmitter& ir, const IR::F32& value, u32 round_mode) {
    const IR::F32 clamped = ClampFloatByte(ir, value);
    const IR::F32 rounded = ApplyRoundMode(ir, clamped, round_mode);
    return IR::U32{ir.ConvertFToI(32, false, rounded)};
}

IR::U1 EvaluateFloatCmp(IR::IREmitter& ir, u32 cmp, const IR::F32& a, const IR::F32& b,
                          IR::FpControl control = {}) {
    if (cmp == 0) {
        return ir.Imm1(false);
    }
    if (cmp == 7) {
        return ir.FPOrdered(a, b);
    }
    if (cmp == 8) {
        return ir.FPUnordered(a, b);
    }
    if (cmp == 15) {
        return ir.Imm1(true);
    }
    const bool ordered = cmp < 8;
    switch (cmp > 8 ? cmp - 8 : cmp) {
    case 1:
        return ir.FPLessThan(a, b, control, ordered);
    case 2:
        return ir.FPEqual(a, b, control, ordered);
    case 3:
        return ir.FPLessThanEqual(a, b, control, ordered);
    case 4:
        return ir.FPGreaterThan(a, b, control, ordered);
    case 5:
        return ir.FPNotEqual(a, b, control, ordered);
    case 6:
        return ir.FPGreaterThanEqual(a, b, control, ordered);
    default:
        return ir.Imm1(false);
    }
}

IR::F32 EvaluateMufuOp(IR::IREmitter& ir, u32 op, const IR::F32& src) {
    constexpr f32 kTwoPi = 6.2831853071795864769f;
    switch (op) {
    case 0:
        return ir.FPCos(ir.FPMul(src, ir.Imm32(kTwoPi)));
    case 1:
        return ir.FPSin(ir.FPMul(src, ir.Imm32(kTwoPi)));
    case 2:
        return ir.FPExp2(src);
    case 3:
        return ir.FPLog2(src);
    case 4:
        return IR::F32{ir.FPRecip(src)};
    case 5:
        return IR::F32{ir.FPRecipSqrt(src)};
    case 8:
        return ir.FPSqrt(src);
    case 9:
        return ir.FPTanh(src);
    default:
        return src;
    }
}

bool IsSupportedMufuOp(u32 op, bool half) noexcept {
    if (op > 9 || op == 6 || op == 7) {
        return false;
    }
    return !(half && op == 9);
}

IR::U32 PackF16Pair(IR::IREmitter& ir, const IR::F32& lo, const IR::F32& hi) {
    return ir.PackHalf2x16(ir.CompositeConstruct(lo, hi));
}

} // namespace

TranslateOutcome AmpereTranslator::TranslateFloatAlu(const Instruction& insn, u32 opcode,
                                                     const GuardState& guard) {
    const u32 dst = insn.Bits(16, 8);
    const u32 form = insn.Bits(9, 3);
    const bool sat = insn.Bits(77, 1) != 0;
    const bool ftz = insn.Bits(80, 1) != 0;
    const IR::FpControl fp_ctrl = MakeFpControl(insn.Bits(78, 2), ftz);
    const IR::F32 a = ReadFloatAluOperand(insn, 0);

    IR::F32 res;
    switch (opcode) {
    case 0x221:
    case 0x821:
    case 0xa21:
    case 0x421:
    case 0x621:
    case 0xe21: { // FADD
        const IR::F32 b =
            ReadFloatAluOperand(insn, (form == 2 || form == 3 || form == 7) ? 2U : 1U);
        res = IR::F32{ir.FPAdd(a, b, fp_ctrl)};
        break;
    }
    case 0x220:
    case 0x820:
    case 0xa20:
    case 0xc20: { // FMUL
        static constexpr std::array<f32, 8> kScaleFactors{
            1.0f, 0.125f, 0.25f, 0.5f, 1.0f, 2.0f, 4.0f, 8.0f,
        };
        const u32 scale = insn.Bits(84, 3);
        const IR::F32 b = ReadFloatAluOperand(insn, 1);
        res = IR::F32{ir.FPMul(a, b, fp_ctrl)};
        if (scale != 0 && scale != 4) {
            res = IR::F32{ir.FPMul(res, ir.Imm32(kScaleFactors[scale]), fp_ctrl)};
        }
        break;
    }
    case 0x223:
    case 0x823:
    case 0xa23:
    case 0x423:
    case 0x623:
    case 0xc23:
    case 0xe23: { // FFMA
        const IR::F32 b = ReadFloatAluOperand(insn, 1);
        const IR::F32 c = ReadFloatAluOperand(insn, 2);
        res = IR::F32{ir.FPFma(a, b, c, fp_ctrl)};
        break;
    }
    case 0x209:
    case 0x809:
    case 0xa09:
    case 0xc09: { // FMNMX
        const IR::F32 b = ReadFloatAluOperand(insn, 1);
        const IR::U1 p_min = ReadPred(insn.Bits(87, 4));
        const IR::FpControl mnx_ctrl{.fmz_mode = ftz ? IR::FmzMode::FTZ : IR::FmzMode::None};
        res = IR::F32{ir.Select(p_min, ir.FPMin(a, b, mnx_ctrl), ir.FPMax(a, b, mnx_ctrl))};
        if (insn.Bits(81, 1) != 0) {
            const IR::U1 a_nan = ir.FPUnordered(a, a);
            const IR::U1 b_nan = ir.FPUnordered(b, b);
            res = IR::F32{ir.Select(b_nan, b, res)};
            res = IR::F32{ir.Select(a_nan, a, res)};
        }
        WriteReg(dst, ir.BitCast<IR::U32>(res), guard);
        return {};
    }
    case 0x208:
    case 0x808:
    case 0xa08:
    case 0xc08: { // FSEL
        const IR::F32 b = ReadFloatAluOperand(insn, 1);
        const IR::U1 cond = ReadPred(insn.Bits(87, 4));
        res = IR::F32{ir.Select(cond, a, b)};
        WriteReg(dst, ir.BitCast<IR::U32>(res), guard);
        return {};
    }
    case 0x20a:
    case 0x80a:
    case 0xa0a:
    case 0xc0a: { // FSET (bit 80 is FTZ; SM86 FSET is always .BF -> 1.0f)
        const IR::F32 b = ReadFloatAluOperand(insn, 1);
        const bool fset_ftz = insn.Bits(80, 1) != 0;
        const IR::U1 cmp_res =
            EvaluateFloatCmp(ir, insn.Bits(76, 4), a, b, MakeFpControl(0U, fset_ftz));
        const IR::U1 accum = ReadPred(insn.Bits(87, 4));
        const IR::U1 pred = EvaluateBoolComb(insn.Bits(74, 2), cmp_res, accum);
        const IR::U32 true_val = ir.Imm32(0x3f800000U);
        WriteReg(dst, IR::U32{ir.Select(pred, true_val, ir.Imm32(0U))}, guard);
        return {};
    }
    case 0x822: { // FSWZADD
        const u32 swizzle = insn.words[1];
        if (swizzle > 0xffU) {
            return Fail("FSWZADD swizzle out of range");
        }
        const u32 maxwell = ((swizzle & 0x55U) << 1) | ((swizzle & 0xaaU) >> 1);
        const IR::F32 b = ir.BitCast<IR::F32>(ReadReg(insn.Bits(64, 8)));
        res = ir.FSwizzleAdd(a, b, ir.Imm32(maxwell), fp_ctrl);
        break;
    }
    case 0x307:
    case 0xb07: { // FRND
        if (insn.Bits(75, 2) != 2 || insn.Bits(84, 2) != 2) {
            return Fail("unsupported FRND format");
        }
        const IR::F32 src = ReadFloatAluOperand(insn, 1);
        res = ApplyRoundMode(ir, src, insn.Bits(78, 2));
        if (insn.Bits(80, 1) != 0) {
            res = IR::F32{ir.FPSaturate(res)};
        }
        WriteReg(dst, ir.BitCast<IR::U32>(res), guard);
        return {};
    }
    default:
        return Fail("unsupported float ALU op");
    }

    if (sat) {
        res = IR::F32{ir.FPSaturate(res)};
    }
    WriteReg(dst, ir.BitCast<IR::U32>(res), guard);
    return {};
}

TranslateOutcome AmpereTranslator::TranslateFsetp(const Instruction& insn, u32,
                                                  const GuardState& guard) {
    const u32 cmp = insn.Bits(76, 4);
    const u32 comb = insn.Bits(74, 2);
    const IR::F32 a = ReadFloatAluOperand(insn, 0);
    const IR::F32 b = ReadFloatAluOperand(insn, 1);
    const IR::U1 cmp_res = EvaluateFloatCmp(ir, cmp, a, b);
    const IR::U1 accum = ReadPred(insn.Bits(87, 4));
    WritePred(insn.Bits(81, 3), EvaluateBoolComb(comb, cmp_res, accum), guard);
    WritePred(insn.Bits(84, 3), EvaluateBoolComb(comb, ir.LogicalNot(cmp_res), accum), guard);
    return {};
}

TranslateOutcome AmpereTranslator::TranslateMufu(const Instruction& insn, u32 opcode,
                                                 const GuardState& guard) {
    const bool half = insn.Bits(73, 1) != 0;
    const u32 dst = insn.Bits(16, 8);
    const u32 op = insn.Bits(74, 6);
    if (!IsSupportedMufuOp(op, half)) {
        return Fail("unsupported MUFU op");
    }

    IR::F32 src;
    if (half) {
        if (opcode != 0x308 || insn.Bits(60, 2) > 1) {
            return Fail("unsupported half MUFU mode");
        }
        const IR::Value vec = ir.UnpackHalf2x16(ReadReg(insn.Bits(32, 8)));
        const IR::F32 extracted{ir.CompositeExtract(vec, insn.Bits(60, 1))};
        src = IR::F32{ir.FPAbsNeg(extracted, insn.Bits(62, 1) != 0, insn.Bits(63, 1) != 0)};
    } else if (opcode == 0xd08) {
        src = IR::F32{ir.FPAbsNeg(ir.BitCast<IR::F32>(ReadReg(insn.Bits(32, 6), true)),
                                  insn.Bits(62, 1) != 0, insn.Bits(63, 1) != 0)};
    } else {
        src = ReadFloatAluOperand(insn, 1);
    }

    IR::F32 res = EvaluateMufuOp(ir, op, src);
    if (insn.Bits(78, 1) != 0) {
        res = IR::F32{ir.FPSaturate(res)};
    }
    if (half) {
        WriteReg(dst, PackF16Pair(ir, res, ir.Imm32(0.0f)), guard);
    } else {
        WriteReg(dst, ir.BitCast<IR::U32>(res), guard);
    }
    return {};
}

TranslateOutcome AmpereTranslator::TranslateConvert(const Instruction& insn, u32 opcode,
                                                    const GuardState& guard) {
    const u32 dst = insn.Bits(16, 8);

    switch (opcode) {
    case 0x306:
    case 0x906:
    case 0xb06:
    case 0xd06: { // I2F
        const IR::U32 raw = ReadAluOperand(insn, 1, false);
        const bool is_signed = insn.Bits(74, 1) != 0;
        const u32 dst_fmt = insn.Bits(75, 2);
        const u32 src_bits_enc = insn.Bits(84, 2);
        if ((dst_fmt != 1 && dst_fmt != 2) || src_bits_enc > 2) {
            return Fail("unsupported I2F format");
        }
        const u32 src_bits = src_bits_enc == 0 ? 8U : src_bits_enc == 1 ? 16U : 32U;
        IR::U32 extracted = raw;
        if (src_bits < 32) {
            const u32 lane = opcode == 0x906 ? 0U : insn.Bits(60, 2);
            const u32 bit_offset = src_bits == 16U ? (lane & 1U) * 16U : lane * 8U;
            extracted = ir.BitFieldExtract(raw, ir.Imm32(bit_offset), ir.Imm32(src_bits), is_signed);
        }
        if (is_signed && opcode != 0x906 && insn.Bits(62, 1) != 0) {
            extracted = IR::U32{ir.IAbs(extracted)};
        }
        const IR::FpControl fp_ctrl = MakeFpControl(insn.Bits(78, 2), false);
        const IR::F32 f = IR::F32{ir.ConvertIToF(32, 32, is_signed, extracted, fp_ctrl)};
        WriteReg(dst, dst_fmt == 1 ? PackF16Pair(ir, f, ir.Imm32(0.0f)) : ir.BitCast<IR::U32>(f),
                 guard);
        return {};
    }
    case 0x305:
    case 0x905:
    case 0xb05:
    case 0xd05: { // F2I
        const IR::U32 raw = ReadAluOperand(insn, 1, false);
        const bool is_signed = insn.Bits(72, 1) != 0;
        const u32 dst_bits_enc = insn.Bits(75, 2);
        const u32 src_fmt = insn.Bits(84, 2);
        if (dst_bits_enc > 2 || (src_fmt != 1 && src_fmt != 2)) {
            return Fail("unsupported F2I format");
        }
        const bool has_mods = opcode != 0x905 && opcode != 0xd05;
        const bool abs = has_mods && insn.Bits(62, 1) != 0;
        const bool neg = has_mods && insn.Bits(63, 1) != 0;
        IR::F32 f;
        if (src_fmt == 1) {
            const u32 lane = opcode == 0x905 ? 0U : insn.Bits(60, 1);
            f = IR::F32{ir.CompositeExtract(ir.UnpackHalf2x16(raw), lane)};
        } else {
            f = ir.BitCast<IR::F32>(raw);
        }
        f = IR::F32{ir.FPAbsNeg(f, abs, neg)};
        const u32 round_mode = insn.Bits(78, 2);
        IR::U32 res;
        if (dst_bits_enc == 0 && !is_signed) {
            res = ConvertFloatToByte(ir, f, round_mode);
        } else {
            const IR::F32 zero_f = ir.Imm32(0.0f);
            const IR::F32 non_nan = IR::F32{ir.Select(ir.FPOrdered(f, f), f, zero_f)};
            const IR::F32 rounded = ApplyRoundMode(ir, non_nan, round_mode);
            IR::F32 min_f = zero_f;
            IR::F32 max_f = ir.Imm32(4294967040.0f);
            if (dst_bits_enc == 0) { // S8
                min_f = ir.Imm32(-128.0f);
                max_f = ir.Imm32(127.0f);
            } else if (dst_bits_enc == 1) { // U16 / S16
                min_f = is_signed ? ir.Imm32(-32768.0f) : zero_f;
                max_f = ir.Imm32(is_signed ? 32767.0f : 65535.0f);
            } else if (is_signed) { // S32
                min_f = ir.Imm32(-2147483648.0f);
                max_f = ir.Imm32(2147483520.0f);
            }
            const IR::F32 clamped = IR::F32{ir.FPClamp(rounded, min_f, max_f)};
            res = IR::U32{ir.ConvertFToI(32, is_signed, clamped)};
            if (dst_bits_enc == 2) {
                if (is_signed) {
                    const IR::U1 overflow =
                        ir.FPGreaterThanEqual(rounded, ir.Imm32(2147483648.0f));
                    res = IR::U32{ir.Select(overflow, ir.Imm32(0x7fffffffU), res)};
                } else {
                    const IR::U1 overflow =
                        ir.FPGreaterThanEqual(non_nan, ir.Imm32(4294967296.0f));
                    res = IR::U32{ir.Select(overflow, ir.Imm32(0xffffffffU), res)};
                }
            }
        }
        WriteReg(dst, res, guard);
        return {};
    }
    case 0x304:
    case 0x904:
    case 0xb04: { // F2F
        const IR::U32 raw = ReadAluOperand(insn, 1, false);
        const u32 dst_fmt = insn.Bits(75, 2);
        const u32 src_fmt = insn.Bits(84, 2);
        if ((dst_fmt != 1 && dst_fmt != 2) || (src_fmt != 1 && src_fmt != 2)) {
            return Fail("unsupported F2F format");
        }
        const bool abs = opcode != 0x904 && insn.Bits(62, 1) != 0;
        const bool neg = opcode != 0x904 && insn.Bits(63, 1) != 0;
        const bool sat = insn.Bits(80, 1) != 0;
        const u32 lane = opcode == 0x904 ? 0U : insn.Bits(60, 1);

        IR::F32 f = src_fmt == 1 ? IR::F32{ir.CompositeExtract(ir.UnpackHalf2x16(raw), lane)}
                                 : ir.BitCast<IR::F32>(raw);
        f = IR::F32{ir.FPAbsNeg(f, abs, neg)};
        if (sat) {
            f = IR::F32{ir.FPSaturate(f)};
        }
        WriteReg(dst, dst_fmt == 1 ? PackF16Pair(ir, f, ir.Imm32(0.0f)) : ir.BitCast<IR::U32>(f),
                 guard);
        return {};
    }
    case 0x23e:
    case 0xa3e: { // F2FP
        const bool merge = insn.Bits(78, 1) != 0;
        const IR::F32 b = ReadFloatAluOperand(insn, 1);
        if (merge) {
            const IR::U32 b_packed = PackF16Pair(ir, b, ir.Imm32(0.0f));
            const IR::U32 a_raw = ReadAluOperand(insn, 2, false);
            WriteReg(dst, ir.BitFieldInsert(b_packed, a_raw, ir.Imm32(16U), ir.Imm32(16U)), guard);
        } else {
            const IR::F32 a = ReadFloatAluOperand(insn, 0);
            WriteReg(dst, PackF16Pair(ir, b, a), guard);
        }
        return {};
    }
    case 0x245:
    case 0x845:
    case 0xa45:
    case 0xc45: { // I2F (32-bit scalar form)
        const u32 dst_fmt = insn.Bits(75, 2);
        if (dst_fmt != 1 && dst_fmt != 2) {
            return Fail("unsupported I2F format");
        }
        const IR::U32 raw = ReadAluOperand(insn, 1, false);
        const bool is_signed = insn.Bits(74, 1) != 0;
        const IR::FpControl fp_ctrl = MakeFpControl(insn.Bits(78, 2), false);
        const IR::F32 f{ir.ConvertIToF(32, 32, is_signed, raw, fp_ctrl)};
        WriteReg(dst, dst_fmt == 1 ? PackF16Pair(ir, f, ir.Imm32(0.0f)) : ir.BitCast<IR::U32>(f),
                 guard);
        return {};
    }
    case 0x243: { // F2IP
        const u32 round_mode = insn.Bits(78, 2);
        const IR::F32 src0 = ir.BitCast<IR::F32>(ReadReg(insn.Bits(32, 8)));
        IR::U32 res = ConvertFloatToByte(ir, src0, round_mode);
        const u32 src1_reg = insn.Bits(24, 8);
        if (src1_reg != 255) {
            const IR::U32 b1 = ConvertFloatToByte(ir, ir.BitCast<IR::F32>(ReadReg(src1_reg)), round_mode);
            res = ir.BitFieldInsert(res, b1, ir.Imm32(8U), ir.Imm32(8U));
        }
        const u32 src2_reg = insn.Bits(64, 8);
        if (src2_reg != 255) {
            const IR::U32 hi16 = ir.BitwiseAnd(ReadReg(src2_reg), ir.Imm32(0xffff0000U));
            res = ir.BitwiseOr(res, hi16);
        }
        WriteReg(dst, res, guard);
        return {};
    }
    case 0x311: { // F2I.64
        const bool is_signed = insn.Bits(72, 1) != 0;
        const IR::F32 src = ir.BitCast<IR::F32>(ReadAluOperand(insn, 1, false));
        const IR::F32 rounded = ApplyRoundMode(ir, src, insn.Bits(78, 2));
        const IR::U64 val64{ir.ConvertFToI(64, is_signed, rounded)};
        const IR::Value unpacked = ir.UnpackUint2x32(val64);
        WriteReg(dst, IR::U32{ir.CompositeExtract(unpacked, 0)}, guard);
        if (dst < 254) {
            WriteReg(dst + 1, IR::U32{ir.CompositeExtract(unpacked, 1)}, guard);
        }
        return {};
    }
    case 0x312: { // I2F.64
        const u32 src_reg = insn.Bits(32, 8);
        if ((src_reg & 1U) != 0 || src_reg >= 254) {
            return Fail("invalid 64-bit I2F source register");
        }
        const bool is_signed = insn.Bits(74, 1) != 0;
        const IR::U64 src64 = ir.PackUint2x32(
            ir.CompositeConstruct(ReadReg(src_reg), ReadReg(src_reg + 1)));
        const IR::FpControl fp_ctrl = MakeFpControl(insn.Bits(78, 2), false);
        const IR::F32 f{ir.ConvertIToF(32, 64, is_signed, src64, fp_ctrl)};
        WriteReg(dst, ir.BitCast<IR::U32>(f), guard);
        return {};
    }
    default:
        return Fail("unsupported convert op");
    }
}

TranslateOutcome AmpereTranslator::TranslateHalfAlu(const Instruction& insn, u32 opcode,
                                                    const GuardState& guard) {
    const auto read_half = [&](u32 which) -> HalfOperand {
        IR::U32 raw;
        u32 swizzle = 0;
        bool abs = false;
        bool neg = false;
        if (which == 0) {
            raw = ReadReg(insn.Bits(24, 8));
            swizzle = insn.Bits(74, 2);
            abs = insn.Bits(73, 1) != 0;
            neg = insn.Bits(72, 1) != 0;
        } else {
            const u32 form = insn.Bits(9, 3);
            const bool wide = which == 1 ? (form == 4 || form == 5) : (form == 2 || form == 3);
            if (wide) {
                if (form == 2 || form == 4) {
                    raw = ir.Imm32(insn.words[1]);
                } else {
                    const u32 bank = RemapCbufBank(insn.Bits(54, 5));
                    const u32 offset = insn.Bits(38, 16);
                    raw = ir.GetCbuf(ir.Imm32(bank), ir.Imm32(offset));
                    swizzle = insn.Bits(60, 2);
                    abs = insn.Bits(62, 1) != 0;
                    neg = insn.Bits(63, 1) != 0;
                }
            } else {
                const bool upper = which == 2 || form == 2 || form == 3;
                raw = ReadReg(insn.Bits(upper ? 64 : 32, 8));
                swizzle = insn.Bits(upper ? 81 : 60, 2);
                abs = insn.Bits(upper ? 83 : 62, 1) != 0;
                neg = insn.Bits(upper ? 84 : 63, 1) != 0;
            }
        }
        IR::F32 lo, hi;
        if (swizzle == 1) {
            lo = ir.BitCast<IR::F32>(raw);
            hi = lo;
        } else {
            const IR::Value vec = ir.UnpackHalf2x16(raw);
            const IR::F32 h0{ir.CompositeExtract(vec, 0)};
            const IR::F32 h1{ir.CompositeExtract(vec, 1)};
            lo = swizzle == 3 ? h1 : h0;
            hi = swizzle == 2 ? h0 : h1;
        }
        return {
            .lo = IR::F32{ir.FPAbsNeg(lo, abs, neg)},
            .hi = IR::F32{ir.FPAbsNeg(hi, abs, neg)},
        };
    };

    const u32 dst = insn.Bits(16, 8);
    const bool sat = insn.Bits(77, 1) != 0;
    const HalfOperand a = read_half(0);

    IR::F32 r0, r1;
    switch (opcode) {
    case 0x230:
    case 0x430:
    case 0x630:
    case 0x830:
    case 0xa30: { // HADD2
        const u32 b_which = (opcode == 0x230 || opcode == 0x830 || opcode == 0xa30) ? 1U : 2U;
        const HalfOperand b = read_half(b_which);
        if (insn.Bits(78, 1) != 0) {
            IR::F32 sum = ir.FPAdd(a.lo, b.lo);
            if (sat) {
                sum = IR::F32{ir.FPSaturate(sum)};
            }
            WriteReg(dst, ir.BitCast<IR::U32>(sum), guard);
            return {};
        }
        r0 = ir.FPAdd(a.lo, b.lo);
        r1 = ir.FPAdd(a.hi, b.hi);
        break;
    }
    case 0x232:
    case 0x832:
    case 0xa32: { // HMUL2
        const HalfOperand b = read_half(1);
        r0 = ir.FPMul(a.lo, b.lo);
        r1 = ir.FPMul(a.hi, b.hi);
        break;
    }
    case 0x231:
    case 0x431:
    case 0x631:
    case 0x831:
    case 0xa31: { // HFMA2
        HalfOperand b = read_half(1);
        if (insn.Bits(86, 1) != 0) {
            std::swap(b.lo, b.hi);
            b.lo = IR::F32{ir.FPNeg(b.lo)};
        }
        const HalfOperand c = read_half(2);
        r0 = ir.FPFma(a.lo, b.lo, c.lo);
        r1 = ir.FPFma(a.hi, b.hi, c.hi);
        if (insn.Bits(79, 1) != 0) {
            const u32 relu_bits = insn.Bits(87, 4);
            if (relu_bits == 7U) {
                r0 = IR::F32{ir.FPMax(r0, ir.Imm32(0.0f))};
                r1 = IR::F32{ir.FPMax(r1, ir.Imm32(0.0f))};
            } else if (relu_bits != 15U) {
                const IR::U1 relu_pred = ReadPred(relu_bits);
                r0 = IR::F32{ir.Select(relu_pred, ir.FPMax(r0, ir.Imm32(0.0f)), r0)};
                r1 = IR::F32{ir.Select(relu_pred, ir.FPMax(r1, ir.Imm32(0.0f)), r1)};
            }
        }
        break;
    }
    case 0x233:
    case 0x433:
    case 0x633: { // HSET2
        const HalfOperand b = read_half(opcode == 0x233 ? 1U : 2U);
        const u32 cmp = insn.Bits(76, 4);
        const u32 comb = insn.Bits(69, 2);
        const IR::U1 accum = ReadPred(insn.Bits(87, 4));
        const IR::U1 p0 = EvaluateBoolComb(comb, EvaluateFloatCmp(ir, cmp, a.lo, b.lo), accum);
        const IR::U1 p1 = EvaluateBoolComb(comb, EvaluateFloatCmp(ir, cmp, a.hi, b.hi), accum);
        const IR::U32 true_half = ir.Imm32(insn.Bits(71, 1) != 0 ? 0x3c00U : 0xffffU);
        const IR::U32 lo{ir.Select(p0, true_half, ir.Imm32(0U))};
        const IR::U32 hi{ir.Select(p1, true_half, ir.Imm32(0U))};
        WriteReg(dst, ir.BitwiseOr(lo, ir.ShiftLeftLogical(hi, ir.Imm32(16U))), guard);
        return {};
    }
    case 0x234:
    case 0x434:
    case 0x634: { // HSETP2
        const HalfOperand b = read_half(opcode == 0x234 ? 1U : 2U);
        const u32 cmp = insn.Bits(76, 4);
        const u32 comb = insn.Bits(69, 2);
        const IR::U1 accum = ReadPred(insn.Bits(87, 4));
        const IR::U1 p0 = EvaluateBoolComb(comb, EvaluateFloatCmp(ir, cmp, a.lo, b.lo), accum);
        const IR::U1 p1 = EvaluateBoolComb(comb, EvaluateFloatCmp(ir, cmp, a.hi, b.hi), accum);
        if (insn.Bits(71, 1) != 0) {
            const IR::U1 both = ir.LogicalAnd(p0, p1);
            WritePred(insn.Bits(81, 3), both, guard);
            WritePred(insn.Bits(84, 3), ir.LogicalNot(both), guard);
        } else {
            WritePred(insn.Bits(81, 3), p0, guard);
            WritePred(insn.Bits(84, 3), p1, guard);
        }
        return {};
    }
    case 0x240:
    case 0x840: { // HMNMX2
        const HalfOperand b = read_half(1);
        const IR::U1 p_min = ReadPred(insn.Bits(87, 4));
        r0 = IR::F32{ir.Select(p_min, ir.FPMin(a.lo, b.lo), ir.FPMax(a.lo, b.lo))};
        r1 = IR::F32{ir.Select(p_min, ir.FPMin(a.hi, b.hi), ir.FPMax(a.hi, b.hi))};
        WriteReg(dst, PackF16Pair(ir, r0, r1), guard);
        return {};
    }
    default:
        return Fail("unsupported half ALU op");
    }

    if (sat) {
        r0 = IR::F32{ir.FPSaturate(r0)};
        r1 = IR::F32{ir.FPSaturate(r1)};
    }
    WriteReg(dst, PackF16Pair(ir, r0, r1), guard);
    return {};
}

} // namespace Shader::Ampere::Translate
