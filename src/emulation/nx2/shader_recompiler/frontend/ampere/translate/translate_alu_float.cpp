// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include "shader_recompiler/frontend/ampere/translate/translator.h"

namespace Shader::Ampere::Translate {
namespace {

IR::U1 EvaluateFloatCmp(IR::IREmitter& ir, u32 cmp, const IR::F32& a, const IR::F32& b) {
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
        return ir.FPLessThan(a, b, {}, ordered);
    case 2:
        return ir.FPEqual(a, b, {}, ordered);
    case 3:
        return ir.FPLessThanEqual(a, b, {}, ordered);
    case 4:
        return ir.FPGreaterThan(a, b, {}, ordered);
    case 5:
        return ir.FPNotEqual(a, b, {}, ordered);
    case 6:
        return ir.FPGreaterThanEqual(a, b, {}, ordered);
    default:
        return ir.Imm1(false);
    }
}

} // namespace

TranslateOutcome AmpereTranslator::TranslateFloatAlu(const Instruction& insn, u32 opcode,
                                                     const GuardState& guard) {
    const u32 dst = insn.Bits(16, 8);
    const u32 form = insn.Bits(9, 3);
    const bool sat = insn.Bits(77, 1) != 0;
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
        res = ir.FPAdd(a, b);
        break;
    }
    case 0x220:
    case 0x820:
    case 0xa20:
    case 0xc20: { // FMUL
        const u32 scale = insn.Bits(84, 3);
        if (scale != 0 && scale != 4) {
            return Fail("FMUL scale mode fallback");
        }
        const IR::F32 b = ReadFloatAluOperand(insn, 1);
        res = ir.FPMul(a, b);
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
        res = ir.FPFma(a, b, c);
        break;
    }
    case 0x209:
    case 0x809:
    case 0xa09:
    case 0xc09: { // FMNMX
        const IR::F32 b = ReadFloatAluOperand(insn, 1);
        const IR::U1 p_min = ReadPred(insn.Bits(87, 4));
        res = IR::F32{ir.Select(p_min, ir.FPMin(a, b), ir.FPMax(a, b))};
        break;
    }
    case 0x208:
    case 0x808:
    case 0xa08: { // FSEL
        const IR::F32 b = ReadFloatAluOperand(insn, 1);
        const IR::U1 cond = ReadPred(insn.Bits(87, 4));
        res = IR::F32{ir.Select(cond, a, b)};
        break;
    }
    default:
        return Fail("unsupported float ALU op");
    }

    if (sat) {
        res = ir.FPSaturate(res);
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
    if (insn.Bits(73, 1) != 0) {
        return Fail("MUFU half-float fallback");
    }
    const u32 dst = insn.Bits(16, 8);
    const u32 op = insn.Bits(74, 6);
    const IR::F32 src =
        opcode == 0xd08
            ? IR::F32{ir.FPAbsNeg(ir.BitCast<IR::F32>(ReadReg(insn.Bits(32, 8), true)),
                                  insn.Bits(62, 1) != 0, insn.Bits(63, 1) != 0)}
            : ReadFloatAluOperand(insn, 1);
    IR::F32 res;
    switch (op) {
    case 0:
        res = ir.FPCos(ir.FPMul(src, ir.Imm32(6.2831853071795864769f)));
        break;
    case 1:
        res = ir.FPSin(ir.FPMul(src, ir.Imm32(6.2831853071795864769f)));
        break;
    case 2:
        res = ir.FPExp2(src);
        break;
    case 3:
        res = ir.FPLog2(src);
        break;
    case 4:
        res = ir.FPRecip(src);
        break;
    case 5:
        res = ir.FPRecipSqrt(src);
        break;
    case 8:
        res = ir.FPSqrt(src);
        break;
    default:
        return Fail("unsupported MUFU op");
    }
    if (insn.Bits(78, 1) != 0) {
        res = ir.FPSaturate(res);
    }
    WriteReg(dst, ir.BitCast<IR::U32>(res), guard);
    return {};
}

TranslateOutcome AmpereTranslator::TranslateConvert(const Instruction& insn, u32 opcode,
                                                    const GuardState& guard) {
    const u32 dst = insn.Bits(16, 8);
    const IR::U32 raw = ReadAluOperand(insn, 1);

    switch (opcode) {
    case 0x306:
    case 0x906:
    case 0xb06: { // I2F
        const bool is_signed = insn.Bits(73, 1) != 0;
        const u32 src_bits_enc = insn.Bits(75, 2);
        const size_t src_bits = src_bits_enc == 0 ? 8U : src_bits_enc == 1 ? 16U : 32U;
        IR::U32 extracted = raw;
        if (src_bits < 32) {
            const u32 lane = insn.Bits(61, 2);
            extracted = ir.BitFieldExtract(raw, ir.Imm32(lane * 8U),
                                           ir.Imm32(static_cast<u32>(src_bits)), is_signed);
        }
        const IR::F32 f = IR::F32{ir.ConvertIToF(32, 32, is_signed, extracted)};
        WriteReg(dst, ir.BitCast<IR::U32>(f), guard);
        return {};
    }
    case 0x305:
    case 0x905:
    case 0xb05: { // F2I
        const bool is_signed = insn.Bits(72, 1) != 0;
        const IR::F32 f = ir.BitCast<IR::F32>(raw);
        const IR::U32 i = IR::U32{ir.ConvertFToI(32, is_signed, f)};
        WriteReg(dst, i, guard);
        return {};
    }
    case 0x304:
    case 0x904:
    case 0xb04: { // F2F
        const u32 src_fmt = insn.Bits(75, 2);
        const u32 dst_fmt = insn.Bits(77, 2);
        if (src_fmt == 1 && dst_fmt == 2) { // F16 -> F32
            const IR::Value vec = ir.UnpackHalf2x16(raw);
            const IR::F32 f = IR::F32{ir.CompositeExtract(vec, insn.Bits(61, 1))};
            WriteReg(dst, ir.BitCast<IR::U32>(f), guard);
            return {};
        }
        if (src_fmt == 2 && dst_fmt == 1) { // F32 -> F16
            const IR::F32 f = ir.BitCast<IR::F32>(raw);
            WriteReg(dst, ir.PackHalf2x16(ir.CompositeConstruct(f, ir.Imm32(0.0f))), guard);
            return {};
        }
        WriteReg(dst, raw, guard);
        return {};
    }
    default:
        return Fail("unsupported convert op");
    }
}

TranslateOutcome AmpereTranslator::TranslateHalfAlu(const Instruction& insn, u32 opcode,
                                                    const GuardState& guard) {
    const u32 dst = insn.Bits(16, 8);
    const u32 form = insn.Bits(9, 3);
    if (form == 2 || form == 3 || insn.Bits(60, 4) != 0 || insn.Bits(72, 19) != 0 ||
        insn.Bits(91, 1) != 0) {
        return Fail("half ALU modifier fallback");
    }
    const IR::Value a_vec = ir.UnpackHalf2x16(ReadReg(insn.Bits(24, 8)));
    const IR::Value b_vec = ir.UnpackHalf2x16(ReadAluOperand(insn, 1));
    const IR::F32 a0{ir.CompositeExtract(a_vec, 0)};
    const IR::F32 a1{ir.CompositeExtract(a_vec, 1)};
    const IR::F32 b0{ir.CompositeExtract(b_vec, 0)};
    const IR::F32 b1{ir.CompositeExtract(b_vec, 1)};

    IR::F32 r0, r1;
    switch (opcode) {
    case 0x230:
    case 0x830:
    case 0xa30:
        r0 = ir.FPAdd(a0, b0);
        r1 = ir.FPAdd(a1, b1);
        break;
    case 0x232:
    case 0x832:
    case 0xa32:
        r0 = ir.FPMul(a0, b0);
        r1 = ir.FPMul(a1, b1);
        break;
    case 0x231:
    case 0x831:
    case 0xa31:
    case 0x431:
    case 0x631: {
        const IR::Value c_vec = ir.UnpackHalf2x16(ReadPackedSrc(insn, 64));
        const IR::F32 c0{ir.CompositeExtract(c_vec, 0)};
        const IR::F32 c1{ir.CompositeExtract(c_vec, 1)};
        r0 = ir.FPFma(a0, b0, c0);
        r1 = ir.FPFma(a1, b1, c1);
        break;
    }
    default:
        return Fail("unsupported half ALU op");
    }
    WriteReg(dst, ir.PackHalf2x16(ir.CompositeConstruct(r0, r1)), guard);
    return {};
}

} // namespace Shader::Ampere::Translate
