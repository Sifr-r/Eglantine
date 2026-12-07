// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include "shader_recompiler/frontend/ampere/translate/translator.h"

namespace Shader::Ampere::Translate {

namespace {


bool IsUniformPredicatedOpcode(u32 opcode) noexcept {
    switch (opcode) {
    case 0x282:
    case 0x882:
    case 0xa82:
    case 0xc82: // UMOV
    case 0x2bd: // UFLO
    case 0x2be: // UBREV
    case 0x2bf: // UPOPC
    case 0x287:
    case 0x887:
    case 0xa87: // USEL
    case 0x9c3: // US2R
    case 0xab9:
    case 0xabb: // ULDC
    case 0x290:
    case 0x890:
    case 0xa90: // UIADD3
    case 0x2a4:
    case 0x4a4:
    case 0x8a4:
    case 0xaa4:
    case 0x2a5:
    case 0x8a5: // UIMAD
    case 0x291:
    case 0x891:
    case 0xa91: // ULEA
    case 0x292:
    case 0x892:
    case 0xa92: // ULOP3
    case 0x299:
    case 0x499:
    case 0x899:
    case 0xa99: // USHF
    case 0x28c:
    case 0x88c:
    case 0xa8c: // UISETP
    case 0x89c: // UPLOP3
    case 0x896: // UPRMT
    case 0x883: // UP2UR
        return true;
    default:
        return false;
    }
}

} // namespace

u32 AmpereTranslator::RemapCbufBank(u32 bank) noexcept {
    return bank == 24 ? 17U : bank;
}

IR::U1 AmpereTranslator::EvaluateBoolComb(u32 comb, const IR::U1& a, const IR::U1& b) {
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

TranslateOutcome AmpereTranslator::Fail(std::string msg) {
    return {.ok = false, .reason = std::move(msg)};
}

IR::U1 AmpereTranslator::ReadPred(u32 pred_bits, bool uniform) const {
    const u32 id = pred_bits & 7U;
    const bool neg = (pred_bits & 8U) != 0;
    const IR::Pred pred = id == 7 ? (uniform ? IR::Pred::UPT : IR::Pred::PT)
                                  : (uniform ? IR::UniformPred(id) : static_cast<IR::Pred>(id));
    return ir.GetPred(pred, neg);
}

IR::U1 AmpereTranslator::ReadGuard(u32 pred_bits) const {
    return ReadPred(pred_bits);
}

AmpereTranslator::GuardState AmpereTranslator::DecodeGuard(const Instruction& insn,
                                                             bool uniform) const {
    const u32 bits = insn.Bits(12, 4);
    if (bits == 7) {
        return {.always_true = true};
    }
    if (bits == 15) {
        return {.always_true = false, .always_false = true};
    }
    return {.always_true = false, .always_false = false, .cond = ReadPred(bits, uniform)};
}

IR::U32 AmpereTranslator::ReadReg(u32 reg, bool uniform) const {
    if (uniform) {
        return reg >= 63 ? ir.Imm32(0U) : ir.GetReg(IR::UniformReg(reg));
    }
    return reg >= 255 ? ir.Imm32(0U) : ir.GetReg(static_cast<IR::Reg>(reg));
}

void AmpereTranslator::WriteReg(u32 reg, const IR::U32& value, const GuardState& guard,
                                bool uniform) {
    if (uniform ? (reg >= 63) : (reg >= 255)) {
        return;
    }
    const IR::Reg dst = uniform ? IR::UniformReg(reg) : static_cast<IR::Reg>(reg);
    if (guard.always_true) {
        ir.SetReg(dst, value);
    } else {
        ir.SetReg(dst, IR::U32{ir.Select(guard.cond, value, ir.GetReg(dst))});
    }
}

void AmpereTranslator::WritePred(u32 pred_id, const IR::U1& value, const GuardState& guard,
                                 bool uniform) {
    if (pred_id >= 7) {
        return;
    }
    const IR::Pred dst = uniform ? IR::UniformPred(pred_id) : static_cast<IR::Pred>(pred_id);
    if (guard.always_true) {
        ir.SetPred(dst, value);
    } else {
        ir.SetPred(dst, IR::U1{ir.Select(guard.cond, value, ir.GetPred(dst))});
    }
}

IR::Value AmpereTranslator::ReadVectorReg(u32 base_reg, u32 count) const {
    switch (count) {
    case 1:
        return ReadReg(base_reg);
    case 2:
        return ir.CompositeConstruct(ReadReg(base_reg), ReadReg(base_reg + 1));
    default:
        return ir.CompositeConstruct(ReadReg(base_reg), ReadReg(base_reg + 1),
                                     ReadReg(base_reg + 2), ReadReg(base_reg + 3));
    }
}

void AmpereTranslator::WriteVectorReg(u32 base_reg, const IR::Value& value, u32 count,
                                      const GuardState& guard) {
    if (count == 1) {
        WriteReg(base_reg, IR::U32{value}, guard);
        return;
    }
    for (u32 i = 0; i < count; ++i) {
        WriteReg(base_reg + i, IR::U32{ir.CompositeExtract(value, i)}, guard);
    }
}

IR::U64 AmpereTranslator::PackGlobalAddr(const IR::U32& lo, const IR::U32& hi, s32 offset) const {
    IR::U64 addr = ir.PackUint2x32(ir.CompositeConstruct(lo, hi));
    if (offset != 0) {
        addr = ir.IAdd(addr, ir.Imm64(static_cast<s64>(offset)));
    }
    return addr;
}

IR::U32 AmpereTranslator::ReadPackedSrc(const Instruction& insn, u32 bit_offset) {
    const u32 sel = insn.Bits(bit_offset, 8);
    if (sel == 255) {
        return ir.Imm32(0U);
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
        raw = ReadReg(insn.Bits(24, uniform_op ? 6U : 8U), uniform_op);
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
                raw = ReadReg(insn.Bits(32, 6), true);
                if (is_float) {
                    abs_bit = insn.Bits(62, 1) != 0;
                    neg_bit = insn.Bits(63, 1) != 0;
                }
            }
        } else {
            const bool upper = (which == 1) ? (form == 2 || form == 3 || form == 7) : true;
            const u32 reg = insn.Bits(upper ? 64 : 32, uniform_op ? 6U : 8U);
            raw = ReadReg(reg, uniform_op);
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

TranslateOutcome AmpereTranslator::Translate(const Instruction& insn, u32 index) {
    const u32 opcode = insn.Bits(0, 12);
    const GuardState guard = DecodeGuard(insn, IsUniformPredicatedOpcode(opcode));
    if (guard.always_false) {
        return {};
    }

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
    case 0xc02:
    case 0x282:
    case 0x882:
    case 0xa82:
    case 0xc82:
    case 0x2bd:
    case 0x2be:
    case 0x2bf:
    case 0x2c2:
        return TranslateMov(insn, opcode, guard);

    case 0x207:
    case 0x807:
    case 0xa07:
    case 0xc07:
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
    case 0x226:
    case 0x227:
    case 0x827:
    case 0xa27:
    case 0x2a4:
    case 0x4a4:
    case 0x8a4:
    case 0xaa4:
    case 0x2a5:
    case 0x8a5:
        return TranslateImad(insn, opcode, guard);

    case 0x211:
    case 0x811:
    case 0xa11:
    case 0xc11:
    case 0x291:
    case 0x891:
    case 0xa91:
        return TranslateLea(insn, opcode, guard);

    case 0x212:
    case 0x812:
    case 0xa12:
    case 0xc12:
    case 0x292:
    case 0x892:
    case 0xa92:
        return TranslateLop3(insn, opcode, guard);

    case 0x219:
    case 0x819:
    case 0xa19:
    case 0xc19:
    case 0x419:
    case 0x299:
    case 0x499:
    case 0x899:
    case 0xa99:
        return TranslateShf(insn, opcode, guard);

    case 0x20c:
    case 0x80c:
    case 0xa0c:
    case 0xc0c:
    case 0x28c:
    case 0x88c:
    case 0xa8c:
        return TranslateIsetp(insn, opcode, guard);

    case 0x217:
    case 0x817:
    case 0xa17:
    case 0xc17:
    case 0x213:
    case 0x813:
    case 0xa13:
    case 0xc13:
    case 0x309:
    case 0x909:
    case 0xb09:
    case 0xd09:
    case 0x301:
    case 0x901:
    case 0xb01:
    case 0x300:
    case 0x900:
    case 0xb00:
    case 0xd00:
    case 0x21a:
    case 0x81a:
    case 0xa1a:
    case 0x216:
    case 0x816:
    case 0xa16:
    case 0x896:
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
    case 0x822:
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
    case 0xc08:
    case 0x20a:
    case 0x80a:
    case 0xa0a:
    case 0xc0a:
    case 0x307:
    case 0xb07:
        return TranslateFloatAlu(insn, opcode, guard);

    case 0x20b:
    case 0x80b:
    case 0xa0b:
    case 0xc0b:
        return TranslateFsetp(insn, opcode, guard);

    case 0x308:
    case 0xb08:
    case 0xd08:
        return TranslateMufu(insn, opcode, guard);

    case 0x306:
    case 0x906:
    case 0xb06:
    case 0xd06:
    case 0x305:
    case 0x905:
    case 0xb05:
    case 0xd05:
    case 0x304:
    case 0x904:
    case 0xb04:
    case 0x23e:
    case 0xa3e:
    case 0x243:
    case 0x245:
    case 0x845:
    case 0xa45:
    case 0xc45:
    case 0x311:
    case 0x312:
        return TranslateConvert(insn, opcode, guard);

    case 0x230:
    case 0x430:
    case 0x630:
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
    case 0x233:
    case 0x433:
    case 0x633:
    case 0x234:
    case 0x434:
    case 0x634:
    case 0x240:
    case 0x840:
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

    case 0xb60:
    case 0xf60:
    case 0x361:
        return TranslateTex(insn, opcode, guard);
    case 0xb66:
    case 0xf66:
    case 0x367:
        return TranslateTld(insn, opcode, guard);
    case 0xb63:
    case 0xf63:
        return TranslateTld4(insn, opcode, guard);
    case 0xb6f:
    case 0x370:
        return TranslateTxq(insn, opcode, guard);
    case 0xb6c:
    case 0xf6c:
        return TranslateTxd(insn, opcode, guard);
    case 0xb69:
    case 0xf69:
    case 0x36a:
        return TranslateTmml(insn, opcode, guard);
    case 0xb97:
        return TranslateSuld(insn, opcode, guard);
    case 0xb9b:
        return TranslateSust(insn, opcode, guard);
    case 0x593:
        return TranslateSuatom(insn, opcode, guard);
    case 0x59f:
        return TranslateSured(insn, opcode, guard);

    case 0x23c:
        return TranslateHmma(insn, opcode, guard);
    case 0x83b:
        return TranslateLdsm(insn, opcode, guard);
    case 0x23a:
        return TranslateMovm(insn, opcode, guard);
    case 0xfae:
        return TranslateLdgsts(insn, opcode, guard);
    case 0x9af:
        return TranslateLdgdepbar(insn, opcode, guard);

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
    case 0x34e:
    case 0x357:
    case 0x957:
        return TranslateGeometry(insn, opcode, index, guard);

    case 0x803:
        return TranslateP2r(insn, opcode, guard);
    case 0x804:
        return TranslateR2p(insn, opcode, guard);
    case 0x883:
        return TranslateUp2ur(insn, opcode, guard);
    case 0x3c2:
        return TranslateR2ur(insn, opcode, guard);
    case 0x806:
    case 0x886:
        return TranslateVote(insn, guard);
    case 0x3a1:
        return TranslateMatchAll(insn, opcode, guard);
    case 0x3c4:
        return TranslateRedux(insn, opcode, guard);
    case 0x80d:
        return TranslateCsmtest(insn, opcode, guard);
    case 0x389:
    case 0x589:
    case 0x989:
    case 0xf89:
        return TranslateShfl(insn, guard);

    default:
        return Fail("unsupported SM86 opcode in native IR");
    }
}

} // namespace Shader::Ampere::Translate
