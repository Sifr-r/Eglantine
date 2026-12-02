// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include <bit>

#include "shader_recompiler/frontend/ampere/translate/translator.h"
#include "shader_recompiler/frontend/ir/attribute.h"
#include "shader_recompiler/frontend/ir/modifiers.h"
#include "shader_recompiler/program_header.h"

namespace Shader::Ampere::Translate {
namespace {

u32 RemapCbufBank(u32 bank) noexcept {
    return bank == 24 ? 17U : bank;
}

s32 SignExtend24(u32 raw) noexcept {
    return static_cast<s32>(raw << 8) >> 8;
}

IR::U1 EvaluateBoolComb(IR::IREmitter& ir, u32 comb, const IR::U1& a, const IR::U1& b) {
    switch (comb) {
    case 0:
        return ir.LogicalAnd(a, b);
    case 1:
        return ir.LogicalOr(a, b);
    case 2:
        return ir.LogicalXor(a, b);
    default:
        return a;
    }
}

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

IR::U1 EvaluateFloatCmp(IR::IREmitter& ir, u32 cmp, const IR::F32& a, const IR::F32& b) {
    switch (cmp) {
    case 0:
        return ir.Imm1(false);
    case 1:
        return ir.FPLessThan(a, b, {}, true);
    case 2:
        return ir.FPEqual(a, b, {}, true);
    case 3:
        return ir.FPLessThanEqual(a, b, {}, true);
    case 4:
        return ir.FPGreaterThan(a, b, {}, true);
    case 5:
        return ir.FPNotEqual(a, b, {}, true);
    case 6:
        return ir.FPGreaterThanEqual(a, b, {}, true);
    case 7:
        return ir.FPOrdered(a, b);
    case 8:
        return ir.FPUnordered(a, b);
    case 9:
        return ir.FPLessThan(a, b, {}, false);
    case 10:
        return ir.FPEqual(a, b, {}, false);
    case 11:
        return ir.FPLessThanEqual(a, b, {}, false);
    case 12:
        return ir.FPGreaterThan(a, b, {}, false);
    case 13:
        return ir.FPNotEqual(a, b, {}, false);
    case 14:
        return ir.FPGreaterThanEqual(a, b, {}, false);
    case 15:
        return ir.Imm1(true);
    default:
        return ir.Imm1(false);
    }
}

} // namespace

TranslateOutcome AmpereTranslator::Fail(std::string msg) {
    return {.ok = false, .reason = std::move(msg)};
}

IR::U1 AmpereTranslator::ReadPred(u32 pred_bits) const {
    const u32 id = pred_bits & 7U;
    const bool neg = (pred_bits & 8U) != 0;
    const IR::Pred pred = id == 7 ? IR::Pred::PT : static_cast<IR::Pred>(id);
    return ir.GetPred(pred, neg);
}

IR::U1 AmpereTranslator::ReadUPred(u32 upred_bits) const {
    const u32 id = upred_bits & 7U;
    const bool neg = (upred_bits & 8U) != 0;
    const IR::Pred pred = id == 7 ? IR::Pred::UPT : IR::UniformPred(id);
    return ir.GetPred(pred, neg);
}

IR::U1 AmpereTranslator::ReadGuard(u32 pred_bits) const {
    return ReadPred(pred_bits);
}

AmpereTranslator::GuardState AmpereTranslator::DecodeGuard(const Instruction& insn) const {
    const u32 bits = insn.Bits(12, 4);
    if (bits == 7) {
        return {.always_true = true};
    }
    if (bits == 15) {
        return {.always_true = false, .always_false = true};
    }
    return {.always_true = false, .always_false = false, .cond = ReadPred(bits)};
}

IR::U32 AmpereTranslator::ReadReg(u32 reg) const {
    if (reg >= 255) {
        return ir.Imm32(0U);
    }
    return ir.GetReg(static_cast<IR::Reg>(reg));
}

IR::U32 AmpereTranslator::ReadUReg(u32 ureg) const {
    if (ureg >= 63) {
        return ir.Imm32(0U);
    }
    return ir.GetReg(IR::UniformReg(ureg));
}

void AmpereTranslator::WriteReg(u32 reg, const IR::U32& value, const GuardState& guard) {
    if (reg >= 255) {
        return;
    }
    const auto dst = static_cast<IR::Reg>(reg);
    if (guard.always_true) {
        ir.SetReg(dst, value);
    } else {
        ir.SetReg(dst, IR::U32{ir.Select(guard.cond, value, ir.GetReg(dst))});
    }
}

void AmpereTranslator::WriteUReg(u32 ureg, const IR::U32& value, const GuardState& guard) {
    if (ureg >= 63) {
        return;
    }
    const IR::Reg dst = IR::UniformReg(ureg);
    if (guard.always_true) {
        ir.SetReg(dst, value);
    } else {
        ir.SetReg(dst, IR::U32{ir.Select(guard.cond, value, ir.GetReg(dst))});
    }
}

void AmpereTranslator::WritePred(u32 pred_id, const IR::U1& value, const GuardState& guard) {
    if (pred_id >= 7) {
        return;
    }
    const auto dst = static_cast<IR::Pred>(pred_id);
    if (guard.always_true) {
        ir.SetPred(dst, value);
    } else {
        ir.SetPred(dst, IR::U1{ir.Select(guard.cond, value, ir.GetPred(dst))});
    }
}

void AmpereTranslator::WriteUPred(u32 upred_id, const IR::U1& value, const GuardState& guard) {
    if (upred_id >= 7) {
        return;
    }
    const IR::Pred dst = IR::UniformPred(upred_id);
    if (guard.always_true) {
        ir.SetPred(dst, value);
    } else {
        ir.SetPred(dst, IR::U1{ir.Select(guard.cond, value, ir.GetPred(dst))});
    }
}

IR::U32 AmpereTranslator::ReadSrcOperand(const Instruction& insn, u32 form, bool uniform_op) {
    switch (form) {
    case 1: // Register
        return uniform_op ? ReadUReg(insn.Bits(32, 8)) : ReadReg(insn.Bits(32, 8));
    case 4: // 32-bit immediate
        return ir.Imm32(insn.words[1]);
    case 5: { // Constant buffer
        const u32 bank = RemapCbufBank(insn.Bits(54, 5));
        const u32 offset = insn.Bits(38, 16);
        return ir.GetCbuf(ir.Imm32(bank), ir.Imm32(offset));
    }
    case 6: // Uniform register in bits(32, 8)
        return ReadUReg(insn.Bits(32, 8));
    default:
        return ir.Imm32(0U);
    }
}

IR::F32 AmpereTranslator::ReadFloatSrc(const Instruction& insn, u32 form, bool abs_bit,
                                       bool neg_bit) {
    const IR::F32 raw = ir.BitCast<IR::F32>(ReadSrcOperand(insn, form, false));
    return IR::F32{ir.FPAbsNeg(raw, abs_bit, neg_bit)};
}

IR::U32 AmpereTranslator::ReadPackedSrc(const Instruction& insn, u32 bit_offset) {
    const u32 sel = insn.Bits(bit_offset, 8);
    if (sel == 255) {
        return ir.Imm32(0U);
    }
    if (insn.Bits(91, 1) != 0 && bit_offset == 64 && sel < 63) {
        return ReadUReg(sel);
    }
    return ReadReg(sel);
}

IR::U32 AmpereTranslator::ReadAluOperand(const Instruction& insn, u32 which, bool is_float,
                                         bool uniform_op) {
    const u32 form = insn.Bits(9, 3);
    IR::U32 raw;
    bool abs_bit = false;
    bool neg_bit = false;
    if (which == 0) {
        const u32 reg = insn.Bits(24, 8);
        raw = uniform_op ? ReadUReg(reg) : ReadReg(reg);
        if (is_float) {
            abs_bit = insn.Bits(73, 1) != 0;
            neg_bit = insn.Bits(72, 1) != 0;
        }
    } else {
        const bool wide = (which == 1) ? (form == 4 || form == 5 || form == 6)
                                       : (form == 2 || form == 3 || form == 7);
        if (wide) {
            if (form == 2 || form == 4) {
                raw = ir.Imm32(insn.words[1]);
            } else if (form == 3 || form == 5) {
                const u32 bank = RemapCbufBank(insn.Bits(54, 5));
                const u32 offset = insn.Bits(38, 16);
                raw = ir.GetCbuf(ir.Imm32(bank), ir.Imm32(offset));
                if (is_float) {
                    abs_bit = insn.Bits(62, 1) != 0;
                    neg_bit = insn.Bits(63, 1) != 0;
                }
            } else {
                raw = ReadUReg(insn.Bits(32, 8));
                if (is_float) {
                    abs_bit = insn.Bits(62, 1) != 0;
                    neg_bit = insn.Bits(63, 1) != 0;
                }
            }
        } else {
            const bool upper = (which == 1) ? (form == 2 || form == 3 || form == 7) : true;
            const u32 reg = insn.Bits(upper ? 64 : 32, 8);
            raw = uniform_op ? ReadUReg(reg) : ReadReg(reg);
            if (is_float) {
                abs_bit = insn.Bits(upper ? 74 : 62, 1) != 0;
                neg_bit = insn.Bits(upper ? 75 : 63, 1) != 0;
            }
        }
    }
    if (!is_float) {
        return raw;
    }
    return ir.BitCast<IR::U32>(
        IR::F32{ir.FPAbsNeg(ir.BitCast<IR::F32>(raw), abs_bit, neg_bit)});
}

IR::F32 AmpereTranslator::ReadFloatAluOperand(const Instruction& insn, u32 which) {
    return ir.BitCast<IR::F32>(ReadAluOperand(insn, which, true, false));
}

TranslateOutcome AmpereTranslator::Translate(const Instruction& insn, u32) {
    const GuardState guard = DecodeGuard(insn);
    if (guard.always_false) {
        return {};
    }

    const u32 opcode = insn.Bits(0, 12);
    switch (opcode) {
    case 0x918: // NOP
    case 0x91a: // DEPBAR
    case 0x9ab: // ERRBAR
        return {};
    case 0xb1d: // BAR.SYNC
        ir.Barrier();
        return {};
    case 0x992: { // MEMBAR
        const u32 scope = insn.Bits(76, 3);
        if (scope == 0 || scope == 2) {
            ir.WorkgroupMemoryBarrier();
        } else {
            ir.DeviceMemoryBarrier();
        }
        return {};
    }
    case 0x95b: // KILL
        ir.DemoteToHelperInvocation();
        return {.ok = true, .is_kill = true};

    case 0x202:
    case 0x802:
    case 0xa02:
    case 0x282:
    case 0x882:
    case 0xa82:
    case 0x2c2:
        return TranslateMov(insn, opcode, guard);

    case 0x207:
    case 0x807:
    case 0xa07:
    case 0x287:
    case 0x887:
    case 0xa87:
        return TranslateSel(insn, opcode, guard);

    case 0x805:
    case 0x919:
    case 0x9c3:
        return TranslateSpecialReg(insn, opcode, guard);

    case 0xb82:
    case 0xab9:
    case 0xabb:
        return TranslateLdc(insn, opcode, guard);

    case 0x210:
    case 0x810:
    case 0xa10:
    case 0xc10:
    case 0x290:
    case 0x890:
    case 0xa90:
        return TranslateIadd3(insn, opcode, guard);

    case 0x224:
    case 0x824:
    case 0xa24:
    case 0x424:
    case 0x624:
    case 0xc24:
    case 0xe24:
    case 0x225:
    case 0x825:
    case 0xa25:
    case 0x425:
    case 0x625:
    case 0x2a4:
    case 0x8a4:
    case 0xaa4:
        return TranslateImad(insn, opcode, guard);

    case 0x211:
    case 0x811:
    case 0xa11:
    case 0x291:
    case 0x891:
    case 0xa91:
        return TranslateLea(insn, opcode, guard);

    case 0x212:
    case 0x812:
    case 0xa12:
    case 0x292:
    case 0x892:
    case 0xa92:
        return TranslateLop3(insn, opcode, guard);

    case 0x219:
    case 0x819:
    case 0xa19:
    case 0x419:
    case 0x299:
    case 0x899:
    case 0xa99:
        return TranslateShf(insn, opcode, guard);

    case 0x20c:
    case 0x80c:
    case 0xa0c:
    case 0x28c:
    case 0x88c:
    case 0xa8c:
        return TranslateIsetp(insn, opcode, guard);

    case 0x217:
    case 0x817:
    case 0xa17:
    case 0x213:
    case 0x813:
    case 0xa13:
    case 0x309:
    case 0x909:
    case 0xb09:
    case 0x301:
    case 0x901:
    case 0xb01:
    case 0x300:
    case 0x900:
    case 0xb00:
    case 0x21a:
    case 0x81a:
    case 0xa1a:
    case 0x216:
    case 0x816:
    case 0xa16:
        return TranslateIntMisc(insn, opcode, guard);

    case 0x81c:
    case 0x89c:
        return TranslatePlop3(insn, opcode, guard);

    case 0x221:
    case 0x821:
    case 0xa21:
    case 0x421:
    case 0x621:
    case 0xe21:
    case 0x220:
    case 0x820:
    case 0xa20:
    case 0xc20:
    case 0x223:
    case 0x823:
    case 0xa23:
    case 0x423:
    case 0x623:
    case 0xc23:
    case 0xe23:
    case 0x209:
    case 0x809:
    case 0xa09:
    case 0xc09:
    case 0x208:
    case 0x808:
    case 0xa08:
        return TranslateFloatAlu(insn, opcode, guard);

    case 0x20b:
    case 0x80b:
    case 0xa0b:
        return TranslateFsetp(insn, opcode, guard);

    case 0x308:
    case 0xb08:
    case 0xd08:
        return TranslateMufu(insn, opcode, guard);

    case 0x306:
    case 0x906:
    case 0xb06:
    case 0x305:
    case 0x905:
    case 0xb05:
    case 0x304:
    case 0x904:
    case 0xb04:
        return TranslateConvert(insn, opcode, guard);

    case 0x230:
    case 0x830:
    case 0xa30:
    case 0x232:
    case 0x832:
    case 0xa32:
    case 0x231:
    case 0x831:
    case 0xa31:
    case 0x431:
    case 0x631:
        return TranslateHalfAlu(insn, opcode, guard);

    case 0x381:
    case 0x981:
    case 0x386:
    case 0x986:
        return TranslateGlobalMem(insn, opcode, guard);

    case 0x984:
    case 0x388:
    case 0x988:
        return TranslateSharedMem(insn, opcode, guard);

    case 0x983:
    case 0x387:
        return TranslateLocalMem(insn, opcode, guard);

    case 0x38c:
    case 0xf8c:
        return TranslateAtoms(insn, opcode, guard);
    case 0x38d:
        return TranslateAtomsCas(insn, guard);
    case 0x3a8:
    case 0x9a8:
        return TranslateAtomg(insn, opcode, guard);
    case 0x98e:
        return TranslateGlobalRed(insn, guard);

    case 0x321:
    case 0x322:
        return TranslateAttribute(insn, opcode, guard);
    case 0x326:
    case 0x526:
        return TranslateIpa(insn, opcode, guard);
    case 0x324:
    case 0x924:
        return TranslateOut(insn, opcode, guard);
    case 0x923:
    case 0x927:
        return TranslateIsbe(insn, opcode, guard);

    case 0x806:
        return TranslateVote(insn, guard);
    case 0x389:
        return TranslateShfl(insn, guard);

    default:
        return Fail("unsupported SM86 opcode in native IR");
    }
}

TranslateOutcome AmpereTranslator::TranslateMov(const Instruction& insn, u32 opcode,
                                                const GuardState& guard) {
    const u32 dst = insn.Bits(16, 8);
    if (opcode == 0x2c2) {
        WriteUReg(dst, ReadReg(insn.Bits(24, 8)), guard);
        return {};
    }
    const bool is_uniform = opcode == 0x282 || opcode == 0x882 || opcode == 0xa82;
    const u32 form = insn.Bits(9, 3);
    const IR::U32 val = ReadSrcOperand(insn, form, is_uniform);
    if (is_uniform) {
        WriteUReg(dst, val, guard);
    } else {
        WriteReg(dst, val, guard);
    }
    return {};
}

TranslateOutcome AmpereTranslator::TranslateSel(const Instruction& insn, u32 opcode,
                                                const GuardState& guard) {
    const bool is_uniform = opcode == 0x287 || opcode == 0x887 || opcode == 0xa87;
    const u32 dst = insn.Bits(16, 8);
    const u32 form = insn.Bits(9, 3);
    const IR::U32 a = is_uniform ? ReadUReg(insn.Bits(24, 8)) : ReadReg(insn.Bits(24, 8));
    const IR::U32 b = ReadSrcOperand(insn, form, is_uniform);
    const u32 sel_pred = insn.Bits(87, 4);
    const IR::U1 cond = is_uniform ? ReadUPred(sel_pred) : ReadPred(sel_pred);
    const IR::U32 res{ir.Select(cond, a, b)};
    if (is_uniform) {
        WriteUReg(dst, res, guard);
    } else {
        WriteReg(dst, res, guard);
    }
    return {};
}

TranslateOutcome AmpereTranslator::TranslateSpecialReg(const Instruction& insn, u32 opcode,
                                                       const GuardState& guard) {
    const u32 dst = insn.Bits(16, 8);
    if (opcode == 0x805) {
        if (dst >= 254) {
            return Fail("CS2R register range");
        }
        WriteReg(dst, ir.Imm32(0U), guard);
        WriteReg(dst + 1, ir.Imm32(0U), guard);
        return {};
    }
    const u32 special = insn.Bits(72, 8);
    IR::U32 val;
    switch (special) {
    case 0:
        val = ir.LaneId();
        break;
    case 17:
    case 18:
    case 19:
        val = ir.BitFieldExtract(ir.InvocationInfo(), ir.Imm32((special - 17) * 8), ir.Imm32(8U),
                                 false);
        break;
    case 33:
        val = ir.LocalInvocationIdX();
        break;
    case 34:
        val = ir.LocalInvocationIdY();
        break;
    case 35:
        val = ir.LocalInvocationIdZ();
        break;
    case 37:
        val = ir.WorkgroupIdX();
        break;
    case 38:
        val = ir.WorkgroupIdY();
        break;
    case 39:
        val = ir.WorkgroupIdZ();
        break;
    case 56:
        val = ir.SubgroupEqMask();
        break;
    case 57:
        val = ir.SubgroupLtMask();
        break;
    case 58:
        val = ir.SubgroupLeMask();
        break;
    case 59:
        val = ir.SubgroupGtMask();
        break;
    case 60:
        val = ir.SubgroupGeMask();
        break;
    default:
        return Fail("unsupported SM86 special register");
    }
    if (opcode == 0x9c3) {
        WriteUReg(dst, val, guard);
    } else {
        WriteReg(dst, val, guard);
    }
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
            offset = ir.IAdd(offset, ReadUReg(idx_reg));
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
        if (is_uldc) {
            WriteUReg(dst, lo, guard);
            WriteUReg(dst + 1, hi, guard);
        } else {
            WriteReg(dst, lo, guard);
            WriteReg(dst + 1, hi, guard);
        }
        return {};
    }
    default:
        return Fail("unsupported LDC/ULDC width");
    }
    if (is_uldc) {
        WriteUReg(dst, val, guard);
    } else {
        WriteReg(dst, val, guard);
    }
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

    IR::U32 a = is_uniform ? ReadUReg(insn.Bits(24, 8)) : ReadReg(insn.Bits(24, 8));
    IR::U32 b = ReadSrcOperand(insn, form, is_uniform);
    IR::U32 c = is_uniform ? ReadUReg(insn.Bits(64, 8)) : ReadPackedSrc(insn, 64);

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
        const u32 cin_bits = insn.Bits(87, 4);
        const IR::U1 cin = is_uniform ? ReadUPred(cin_bits) : ReadPred(cin_bits);
        sum = ir.IAdd(sum, IR::U32{ir.Select(cin, ir.Imm32(1U), ir.Imm32(0U))});
    } else if (neg_a || neg_b || (neg_c && !is_uniform)) {
        const u32 extra = (neg_a ? 1U : 0U) + (neg_b ? 1U : 0U) + ((neg_c && !is_uniform) ? 1U : 0U);
        sum = ir.IAdd(sum, ir.Imm32(extra));
    }

    if (is_uniform) {
        WriteUReg(dst, sum, guard);
        if (cout < 7) {
            WriteUPred(cout, ir.ILessThan(sum, a, false), guard);
        }
    } else {
        WriteReg(dst, sum, guard);
        if (cout < 7) {
            WritePred(cout, ir.ILessThan(sum, a, false), guard);
        }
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
    if (is_uniform) {
        WriteUReg(dst, res, guard);
    } else {
        WriteReg(dst, res, guard);
    }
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
    const IR::U32 a = is_uniform ? ReadUReg(insn.Bits(24, 8)) : ReadReg(insn.Bits(24, 8));
    IR::U32 b = ReadSrcOperand(insn, form, is_uniform);
    if (neg_b) {
        b = ir.INeg(b);
    }
    const IR::U32 scaled =
        scale == 0 ? a : IR::U32{ir.ShiftLeftLogical(a, ir.Imm32(scale))};
    const IR::U32 res = ir.IAdd(scaled, b);
    if (is_uniform) {
        WriteUReg(dst, res, guard);
    } else {
        WriteReg(dst, res, guard);
    }
    return {};
}

TranslateOutcome AmpereTranslator::TranslateLop3(const Instruction& insn, u32 opcode,
                                                 const GuardState& guard) {
    const bool is_uniform = opcode == 0x292 || opcode == 0x892 || opcode == 0xa92;
    const u32 dst = insn.Bits(16, 8);
    const u32 form = insn.Bits(9, 3);
    const u32 lut = insn.Bits(72, 8);
    const IR::U32 a = is_uniform ? ReadUReg(insn.Bits(24, 8)) : ReadReg(insn.Bits(24, 8));
    const IR::U32 b = ReadSrcOperand(insn, form, is_uniform);
    const IR::U32 c = is_uniform ? ReadUReg(insn.Bits(64, 8)) : ReadPackedSrc(insn, 64);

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

    if (is_uniform) {
        WriteUReg(dst, res, guard);
        const u32 pout = insn.Bits(81, 3);
        if (pout < 7) {
            WriteUPred(pout, ir.INotEqual(res, ir.Imm32(0U)), guard);
        }
    } else {
        WriteReg(dst, res, guard);
        const u32 pout = insn.Bits(81, 3);
        if (pout < 7) {
            WritePred(pout, ir.INotEqual(res, ir.Imm32(0U)), guard);
        }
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
    const IR::U32 a = is_uniform ? ReadUReg(insn.Bits(24, 8)) : ReadReg(insn.Bits(24, 8));
    const IR::U32 shift_raw = ReadSrcOperand(insn, form, is_uniform);
    const IR::U32 c = is_uniform ? ReadUReg(insn.Bits(64, 8)) : ReadPackedSrc(insn, 64);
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
    if (is_uniform) {
        WriteUReg(dst, res, guard);
    } else {
        WriteReg(dst, res, guard);
    }
    return {};
}

TranslateOutcome AmpereTranslator::TranslateIsetp(const Instruction& insn, u32 opcode,
                                                  const GuardState& guard) {
    const bool is_uniform = opcode == 0x28c || opcode == 0x88c || opcode == 0xa8c;
    const u32 form = insn.Bits(9, 3);
    const u32 cmp = insn.Bits(76, 3);
    const bool is_signed = insn.Bits(73, 1) != 0;
    const u32 comb = insn.Bits(74, 2);
    const IR::U32 a = is_uniform ? ReadUReg(insn.Bits(24, 8)) : ReadReg(insn.Bits(24, 8));
    const IR::U32 b = ReadSrcOperand(insn, form, is_uniform);
    const IR::U1 cmp_res = EvaluateIntCmp(ir, cmp, is_signed, a, b);
    const u32 accum_bits = insn.Bits(87, 4);
    const IR::U1 accum = is_uniform ? ReadUPred(accum_bits) : ReadPred(accum_bits);
    const IR::U1 p_val = EvaluateBoolComb(ir, comb, cmp_res, accum);
    const IR::U1 q_val = EvaluateBoolComb(ir, comb, ir.LogicalNot(cmp_res), accum);

    const u32 dst_p = insn.Bits(81, 3);
    const u32 dst_q = insn.Bits(84, 3);
    if (is_uniform) {
        WriteUPred(dst_p, p_val, guard);
        WriteUPred(dst_q, q_val, guard);
    } else {
        WritePred(dst_p, p_val, guard);
        WritePred(dst_q, q_val, guard);
    }
    return {};
}

TranslateOutcome AmpereTranslator::TranslateIntMisc(const Instruction& insn, u32 opcode,
                                                    const GuardState& guard) {
    const u32 dst = insn.Bits(16, 8);
    const u32 form = insn.Bits(9, 3);
    const IR::U32 a = ReadReg(insn.Bits(24, 8));
    const IR::U32 b = ReadSrcOperand(insn, form, false);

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

TranslateOutcome AmpereTranslator::TranslatePlop3(const Instruction& insn, u32 opcode,
                                                  const GuardState& guard) {
    const bool is_uniform = opcode == 0x89c;
    const u32 p0 = insn.Bits(81, 3);
    const u32 p1 = insn.Bits(84, 3);
    const u32 lut0 = insn.Bits(16, 8);
    const auto read_p = [&](u32 bits) -> IR::U1 {
        return is_uniform ? ReadUPred(bits) : ReadPred(bits);
    };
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
        const IR::U1 r0 = eval_lut(lut0);
        if (is_uniform) {
            WriteUPred(p0, r0, guard);
        } else {
            WritePred(p0, r0, guard);
        }
    }
    if (p1 < 7) {
        const u32 lut1 = insn.Bits(72, 5) | (insn.Bits(68, 3) << 5);
        const IR::U1 r1 = eval_lut(lut1);
        if (is_uniform) {
            WriteUPred(p1, r1, guard);
        } else {
            WritePred(p1, r1, guard);
        }
    }
    return {};
}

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
    WritePred(insn.Bits(81, 3), EvaluateBoolComb(ir, comb, cmp_res, accum), guard);
    WritePred(insn.Bits(84, 3), EvaluateBoolComb(ir, comb, ir.LogicalNot(cmp_res), accum), guard);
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
            ? IR::F32{ir.FPAbsNeg(ir.BitCast<IR::F32>(ReadUReg(insn.Bits(32, 8))),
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
    const u32 form = insn.Bits(9, 3);
    const IR::U32 raw = ReadSrcOperand(insn, form, false);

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
            extracted = ir.BitFieldExtract(raw, ir.Imm32(lane * 8U), ir.Imm32(static_cast<u32>(src_bits)),
                                           is_signed);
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
    const IR::Value b_vec = ir.UnpackHalf2x16(ReadSrcOperand(insn, form, false));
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

TranslateOutcome AmpereTranslator::TranslateGlobalMem(const Instruction& insn, u32 opcode,
                                                      const GuardState& guard) {
    const u32 width = insn.Bits(73, 3);
    const bool is_load = opcode == 0x381 || opcode == 0x981;
    const bool uniform_base = opcode == 0x981 || opcode == 0x986;
    const s32 imm_offset = SignExtend24(insn.Bits(40, 24));
    const u32 base_reg = insn.Bits(24, 8);

    IR::U32 lo;
    IR::U32 hi;
    if (uniform_base) {
        const bool descriptor_address =
            (insn.words[2] & ~(0x3fU | 0xe00U)) == (is_load ? 0x0c1e1100U : 0x0c101100U);
        if (descriptor_address) {
            if ((base_reg & 1U) != 0U || base_reg >= 254U) {
                return Fail("LDG/STG descriptor address pair out of range");
            }
            lo = ReadReg(base_reg);
            hi = ReadReg(base_reg + 1U);
        } else {
            if (is_load && insn.Bits(38, 2) != 0U) {
                return Fail("LDG uniform register mode unsupported");
            }
            const u32 ureg = is_load ? insn.Bits(32, 6) : insn.Bits(64, 6);
            if ((ureg & 1U) != 0U) {
                return Fail("LDG/STG uniform register pair unaligned");
            }
            lo = ReadUReg(ureg);
            hi = ReadUReg(ureg + 1U);
            if (base_reg < 255U) {
                if (insn.Bits(90, 1) != 0U && base_reg >= 254U) {
                    return Fail("LDG/STG 64-bit offset register out of range");
                }
                const IR::U32 off_lo = ReadReg(base_reg);
                lo = IR::U32{ir.IAdd(lo, off_lo)};
                const IR::U32 carry = IR::U32{
                    ir.Select(ir.ILessThan(lo, off_lo, false), ir.Imm32(1U), ir.Imm32(0U))};
                hi = IR::U32{ir.IAdd(hi, carry)};
                if (insn.Bits(90, 1) != 0U) {
                    hi = IR::U32{ir.IAdd(hi, ReadReg(base_reg + 1U))};
                }
            }
        }
    } else {
        if (base_reg >= 254) {
            return Fail("LDG/STG 64-bit register out of range");
        }
        lo = ReadReg(base_reg);
        hi = ReadReg(base_reg + 1);
    }
    IR::U64 addr = ir.PackUint2x32(ir.CompositeConstruct(lo, hi));
    if (imm_offset != 0) {
        addr = ir.IAdd(addr, ir.Imm64(static_cast<s64>(imm_offset)));
    }

    if (is_load) {
        const u32 dst = insn.Bits(16, 8);
        switch (width) {
        case 0:
            WriteReg(dst, ir.LoadGlobalU8(addr), guard);
            break;
        case 1:
            WriteReg(dst, ir.LoadGlobalS8(addr), guard);
            break;
        case 2:
            WriteReg(dst, ir.LoadGlobalU16(addr), guard);
            break;
        case 3:
            WriteReg(dst, ir.LoadGlobalS16(addr), guard);
            break;
        case 4:
            WriteReg(dst, ir.LoadGlobal32(addr), guard);
            break;
        case 5: {
            const IR::Value v = ir.LoadGlobal64(addr);
            WriteReg(dst, IR::U32{ir.CompositeExtract(v, 0)}, guard);
            WriteReg(dst + 1, IR::U32{ir.CompositeExtract(v, 1)}, guard);
            break;
        }
        case 6: {
            const IR::Value v = ir.LoadGlobal128(addr);
            for (u32 i = 0; i < 4; ++i) {
                WriteReg(dst + i, IR::U32{ir.CompositeExtract(v, i)}, guard);
            }
            break;
        }
        default:
            return Fail("unsupported LDG width");
        }
        return {};
    }

    const u32 src = insn.Bits(32, 8);
    switch (width) {
    case 0:
        ir.WriteGlobalU8(addr, ReadReg(src));
        break;
    case 1:
        ir.WriteGlobalS8(addr, ReadReg(src));
        break;
    case 2:
        ir.WriteGlobalU16(addr, ReadReg(src));
        break;
    case 3:
        ir.WriteGlobalS16(addr, ReadReg(src));
        break;
    case 4:
        ir.WriteGlobal32(addr, ReadReg(src));
        break;
    case 5:
        ir.WriteGlobal64(addr, ir.CompositeConstruct(ReadReg(src), ReadReg(src + 1)));
        break;
    case 6:
        ir.WriteGlobal128(addr, ir.CompositeConstruct(ReadReg(src), ReadReg(src + 1),
                                                      ReadReg(src + 2), ReadReg(src + 3)));
        break;
    default:
        return Fail("unsupported STG width");
    }
    return {};
}

TranslateOutcome AmpereTranslator::TranslateSharedMem(const Instruction& insn, u32 opcode,
                                                      const GuardState& guard) {
    const u32 width = insn.Bits(73, 3);
    const u32 stride = insn.Bits(78, 2);
    const s32 imm_offset = SignExtend24(insn.Bits(40, 24));
    IR::U32 addr = ReadReg(insn.Bits(24, 8));
    if (stride != 0) {
        addr = ir.ShiftLeftLogical(addr, ir.Imm32(stride + 1));
    }
    if (opcode == 0x988 && insn.Bits(91, 1) != 0) {
        addr = ir.IAdd(addr, ReadUReg(insn.Bits(64, 8)));
    } else if (opcode == 0x984 && insn.Bits(91, 1) != 0) {
        addr = ir.IAdd(addr, ReadUReg(insn.Bits(32, 8)));
    }
    if (imm_offset != 0) {
        addr = ir.IAdd(addr, ir.Imm32(imm_offset));
    }

    if (opcode == 0x984) {
        const u32 dst = insn.Bits(16, 8);
        switch (width) {
        case 0:
            WriteReg(dst, IR::U32{ir.LoadShared(8, false, addr)}, guard);
            break;
        case 1:
            WriteReg(dst, IR::U32{ir.LoadShared(8, true, addr)}, guard);
            break;
        case 2:
            WriteReg(dst, IR::U32{ir.LoadShared(16, false, addr)}, guard);
            break;
        case 3:
            WriteReg(dst, IR::U32{ir.LoadShared(16, true, addr)}, guard);
            break;
        case 4:
            WriteReg(dst, IR::U32{ir.LoadShared(32, false, addr)}, guard);
            break;
        case 5: {
            const IR::Value v = ir.LoadShared(64, false, addr);
            WriteReg(dst, IR::U32{ir.CompositeExtract(v, 0)}, guard);
            WriteReg(dst + 1, IR::U32{ir.CompositeExtract(v, 1)}, guard);
            break;
        }
        case 6: {
            const IR::Value v = ir.LoadShared(128, false, addr);
            for (u32 i = 0; i < 4; ++i) {
                WriteReg(dst + i, IR::U32{ir.CompositeExtract(v, i)}, guard);
            }
            break;
        }
        default:
            return Fail("unsupported LDS width");
        }
        return {};
    }

    const u32 src = insn.Bits(32, 8);
    switch (width) {
    case 0:
    case 1:
        ir.WriteShared(8, addr, ReadReg(src));
        break;
    case 2:
    case 3:
        ir.WriteShared(16, addr, ReadReg(src));
        break;
    case 4:
        ir.WriteShared(32, addr, ReadReg(src));
        break;
    case 5:
        ir.WriteShared(64, addr, ir.CompositeConstruct(ReadReg(src), ReadReg(src + 1)));
        break;
    case 6:
        ir.WriteShared(128, addr,
                       ir.CompositeConstruct(ReadReg(src), ReadReg(src + 1), ReadReg(src + 2),
                                             ReadReg(src + 3)));
        break;
    default:
        return Fail("unsupported STS width");
    }
    return {};
}

TranslateOutcome AmpereTranslator::TranslateLocalMem(const Instruction& insn, u32 opcode,
                                                     const GuardState& guard) {
    const u32 width = insn.Bits(73, 3);
    if (width != 4) {
        return Fail("non-32-bit LDL/STL");
    }
    const s32 imm_offset = SignExtend24(insn.Bits(40, 24));
    const IR::U32 byte_addr = ir.IAdd(ReadReg(insn.Bits(24, 8)), ir.Imm32(imm_offset));
    const IR::U32 word_idx = ir.ShiftRightLogical(byte_addr, ir.Imm32(2U));
    if (opcode == 0x983) {
        WriteReg(insn.Bits(16, 8), ir.LoadLocal(word_idx), guard);
    } else {
        ir.WriteLocal(word_idx, ReadReg(insn.Bits(32, 8)));
    }
    return {};
}

TranslateOutcome AmpereTranslator::TranslateAtoms(const Instruction& insn, u32 opcode,
                                                  const GuardState& guard) {
    const u32 offset = insn.Bits(40, 24);
    const IR::U32 base = ReadReg(insn.Bits(24, 8));
    const IR::U32 addr = ir.IAdd(base, ir.Imm32(offset));
    if (opcode == 0xf8c) {
        (void)ir.SharedAtomicIAdd(addr, ir.Imm32(1U));
        return {};
    }
    if (insn.Bits(73, 1) != 0) {
        return Fail("64-bit ATOMS");
    }
    const u32 op = insn.Bits(87, 4);
    const IR::U32 data = ReadReg(insn.Bits(32, 8));
    IR::U32 res;
    switch (op) {
    case 0:
        res = ir.SharedAtomicIAdd(addr, data);
        break;
    case 1:
        res = ir.SharedAtomicUMin(addr, data);
        break;
    case 2:
        res = ir.SharedAtomicUMax(addr, data);
        break;
    case 5:
        res = ir.SharedAtomicAnd(addr, data);
        break;
    case 6:
        res = ir.SharedAtomicOr(addr, data);
        break;
    case 7:
        res = ir.SharedAtomicXor(addr, data);
        break;
    case 8:
        res = IR::U32{ir.SharedAtomicExchange(addr, data)};
        break;
    default:
        return Fail("unsupported ATOMS op");
    }
    WriteReg(insn.Bits(16, 8), res, guard);
    return {};
}

TranslateOutcome AmpereTranslator::TranslateAtomsCas(const Instruction& insn,
                                                     const GuardState& guard) {
    const u32 operation = insn.Bits(87, 4);
    const u32 offset = insn.Bits(40, 24);
    const u32 stride = insn.Bits(78, 2);
    if ((insn.words[2] & ~0x0180c0ffU) != 0 || (operation != 0 && operation != 3) ||
        (offset & 3) != 0) {
        return Fail("unsupported ATOMS.CAS mode");
    }
    IR::U32 addr = ReadReg(insn.Bits(24, 8));
    if (stride != 0) {
        addr = ir.ShiftLeftLogical(addr, ir.Imm32(stride + 1));
    }
    if (offset != 0) {
        addr = ir.IAdd(addr, ir.Imm32(offset));
    }
    const IR::U32 cmp = ReadReg(insn.Bits(32, 8));
    const IR::U32 val = ReadReg(insn.Bits(64, 8));
    const IR::U32 old = ir.SharedAtomicCompareExchange(addr, cmp, val);
    const IR::U32 out =
        operation == 3 ? IR::U32{ir.Select(ir.IEqual(old, cmp), ir.Imm32(1U), ir.Imm32(0U))}
                       : old;
    WriteReg(insn.Bits(16, 8), out, guard);
    return {};
}

TranslateOutcome AmpereTranslator::TranslateAtomg(const Instruction& insn, u32 opcode,
                                                  const GuardState& guard) {
    const s32 offset = SignExtend24(insn.Bits(40, 24));
    const u32 op = insn.Bits(87, 4);
    IR::U64 addr;
    if (opcode == 0x3a8) {
        const u32 reg = insn.Bits(24, 8);
        addr = ir.PackUint2x32(ir.CompositeConstruct(ReadReg(reg), ReadReg(reg + 1)));
    } else {
        const u32 ureg = insn.Bits(64, 6);
        addr = ir.PackUint2x32(ir.CompositeConstruct(ReadUReg(ureg), ReadUReg(ureg + 1)));
    }
    if (offset != 0) {
        addr = ir.IAdd(addr, ir.Imm64(static_cast<s64>(offset)));
    }
    const IR::U32 data = ReadReg(insn.Bits(32, 8));
    IR::U32 res;
    switch (op) {
    case 0:
        res = IR::U32{ir.GlobalAtomicIAdd(addr, data)};
        break;
    case 1:
        res = IR::U32{ir.GlobalAtomicUMin(addr, data)};
        break;
    case 2:
        res = IR::U32{ir.GlobalAtomicUMax(addr, data)};
        break;
    case 5:
        res = IR::U32{ir.GlobalAtomicAnd(addr, data)};
        break;
    case 6:
        res = IR::U32{ir.GlobalAtomicOr(addr, data)};
        break;
    case 7:
        res = IR::U32{ir.GlobalAtomicXor(addr, data)};
        break;
    case 8:
        res = IR::U32{ir.GlobalAtomicExchange(addr, data)};
        break;
    default:
        return Fail("unsupported ATOMG op");
    }
    WriteReg(insn.Bits(16, 8), res, guard);
    return {};
}

TranslateOutcome AmpereTranslator::TranslateGlobalRed(const Instruction& insn, const GuardState&) {
    const u32 type = insn.Bits(73, 3);
    const u32 op = insn.Bits(87, 3);
    const s32 offset = SignExtend24(insn.Bits(40, 24));
    const bool uniform_addr = insn.Bits(24, 8) == 255;
    const u32 reg = uniform_addr ? insn.Bits(64, 6) : insn.Bits(24, 8);
    IR::U64 addr = uniform_addr
                       ? ir.PackUint2x32(ir.CompositeConstruct(ReadUReg(reg), ReadUReg(reg + 1)))
                       : ir.PackUint2x32(ir.CompositeConstruct(ReadReg(reg), ReadReg(reg + 1)));
    if (offset != 0) {
        addr = ir.IAdd(addr, ir.Imm64(static_cast<s64>(offset)));
    }
    const IR::U32 data = ReadReg(insn.Bits(32, 8));
    if (type == 3 && op == 0) {
        (void)ir.GlobalAtomicF32Add(addr, ir.BitCast<IR::F32>(data));
        return {};
    }
    if (op == 0 && (type == 0 || type == 1)) {
        (void)ir.GlobalAtomicIAdd(addr, data);
        return {};
    }
    return Fail("unsupported RED mode");
}

TranslateOutcome AmpereTranslator::TranslateAttribute(const Instruction& insn, u32 opcode,
                                                      const GuardState& guard) {
    if (insn.Bits(76, 2) != 0 || insn.Bits(79, 1) != 0 || insn.Bits(24, 8) != 255) {
        return Fail("indexed/patch attribute access");
    }
    const u32 address = insn.Bits(40, 10);
    const u32 components = insn.Bits(74, 2) + 1;
    if ((address % 4) != 0 || address + components * 4 > 0x400) {
        return Fail("attribute address range");
    }
    if (opcode == 0x322 && address == 0x5c && components == 1) {
        return {};
    }
    const IR::Attribute base_attr = static_cast<IR::Attribute>(address / 4);
    if (opcode == 0x321) {
        const u32 dst = insn.Bits(16, 8);
        const IR::U32 vertex = ReadReg(insn.Bits(32, 8));
        for (u32 i = 0; i < components; ++i) {
            const IR::F32 val = ir.GetAttribute(base_attr + i, vertex);
            WriteReg(dst + i, ir.BitCast<IR::U32>(val), guard);
        }
    } else {
        const u32 src = insn.Bits(32, 8);
        const IR::U32 vertex = ReadReg(insn.Bits(64, 8));
        for (u32 i = 0; i < components; ++i) {
            const IR::F32 val = ir.BitCast<IR::F32>(ReadReg(src + i));
            ir.SetAttribute(base_attr + i, val, vertex);
        }
    }
    return {};
}

TranslateOutcome AmpereTranslator::TranslateIpa(const Instruction& insn, u32 opcode,
                                                const GuardState& guard) {
    if (opcode == 0x526 || insn.Bits(76, 2) > 1 || insn.Bits(79, 1) != 0 ||
        insn.Bits(81, 3) != 7 || (insn.Bits(32, 8) != 255 && insn.Bits(78, 1) == 0)) {
        return Fail("IPA mode fallback");
    }
    const u32 attr_idx = insn.Bits(64, 8);
    const IR::Attribute attr = static_cast<IR::Attribute>(attr_idx);
    IR::F32 val = ir.GetAttribute(attr);
    const bool is_legacy = IR::IsLegacyAttribute(attr);
    if (IR::IsGeneric(attr) || is_legacy) {
        bool is_perspective = is_legacy;
        if (!is_legacy) {
            const ProgramHeader& sph{env.SPH()};
            const u32 generic_idx{IR::GenericAttributeIndex(attr)};
            const std::array input_map{sph.ps.GenericInputMap(generic_idx)};
            Shader::PixelImap effective_imap{Shader::PixelImap::Unused};
            for (const Shader::PixelImap component : input_map) {
                if (component != Shader::PixelImap::Unused) {
                    effective_imap = component;
                    break;
                }
            }
            is_perspective = effective_imap == Shader::PixelImap::Perspective ||
                             effective_imap == Shader::PixelImap::Unused;
        }
        if (is_perspective) {
            val = ir.FPMul(val, ir.GetAttribute(IR::Attribute::PositionW));
        }
    }
    if (insn.Bits(78, 1) != 0 && insn.Bits(32, 8) != 255) {
        val = ir.FPMul(val, ir.BitCast<IR::F32>(ReadReg(insn.Bits(32, 8))));
    }
    WriteReg(insn.Bits(16, 8), ir.BitCast<IR::U32>(val), guard);
    return {};
}

TranslateOutcome AmpereTranslator::TranslateOut(const Instruction& insn, u32 opcode,
                                                const GuardState&) {
    const u32 type = insn.Bits(78, 2);
    if (type == 0) {
        return {};
    }
    const IR::U32 stream =
        opcode == 0x324 ? ReadReg(insn.Bits(32, 8)) : ir.Imm32(insn.words[1] & 0x7ffffU);
    if ((type & 1U) != 0) {
        ir.EmitVertex(stream);
    }
    if ((type & 2U) != 0) {
        ir.EndPrimitive(stream);
    }
    return {};
}

TranslateOutcome AmpereTranslator::TranslateIsbe(const Instruction& insn, u32 opcode,
                                                 const GuardState& guard) {
    if (opcode == 0x923) {
        const IR::U32 addr = ReadReg(insn.Bits(24, 8));
        WriteReg(insn.Bits(16, 8), ir.IsbeRead(addr), guard);
        return {};
    }
    const IR::U32 addr = ReadReg(insn.Bits(24, 8));
    const IR::U32 data = ReadReg(insn.Bits(32, 8));
    if (insn.Bits(73, 3) == 4) {
        ir.IsbeWriteMapU32(addr, data);
    } else {
        ir.IsbeWriteAttribute(addr, data);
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

} // namespace Shader::Ampere::Translate
