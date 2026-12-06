// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include <array>
#include <optional>

#include "shader_recompiler/frontend/ampere/translate/translator.h"

namespace Shader::Ampere::Translate {
namespace {

s32 SignExtend24(u32 raw) noexcept {
    return static_cast<s32>(raw << 8) >> 8;
}

struct MemWidthSpec {
    u32 bits;
    bool is_signed;
    u32 reg_count;
};

constexpr std::array<MemWidthSpec, 7> kMemWidthTable{{
    {8, false, 1},
    {8, true, 1},
    {16, false, 1},
    {16, true, 1},
    {32, false, 1},
    {64, false, 2},
    {128, false, 4},
}};

enum class AtomicOp { IAdd, UMin, UMax, And, Or, Xor, Exchange };

constexpr std::optional<AtomicOp> DecodeAtomicOp(u32 op) noexcept {
    switch (op) {
    case 0:
        return AtomicOp::IAdd;
    case 1:
        return AtomicOp::UMin;
    case 2:
        return AtomicOp::UMax;
    case 5:
        return AtomicOp::And;
    case 6:
        return AtomicOp::Or;
    case 7:
        return AtomicOp::Xor;
    case 8:
        return AtomicOp::Exchange;
    default:
        return std::nullopt;
    }
}

} // namespace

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
    WriteReg(dst, val, guard, opcode == 0x9c3);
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
            lo = ReadReg(ureg, true);
            hi = ReadReg(ureg + 1U, true);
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
    const IR::U64 addr = PackGlobalAddr(lo, hi, imm_offset);

    if (width >= kMemWidthTable.size()) {
        return Fail(is_load ? "unsupported LDG width" : "unsupported STG width");
    }
    const auto& spec = kMemWidthTable[width];
    if (is_load) {
        IR::Value v;
        switch (width) {
        case 0:
            v = ir.LoadGlobalU8(addr);
            break;
        case 1:
            v = ir.LoadGlobalS8(addr);
            break;
        case 2:
            v = ir.LoadGlobalU16(addr);
            break;
        case 3:
            v = ir.LoadGlobalS16(addr);
            break;
        case 4:
            v = ir.LoadGlobal32(addr);
            break;
        case 5:
            v = ir.LoadGlobal64(addr);
            break;
        case 6:
            v = ir.LoadGlobal128(addr);
            break;
        }
        WriteVectorReg(insn.Bits(16, 8), v, spec.reg_count, guard);
        return {};
    }

    const IR::Value val = ReadVectorReg(insn.Bits(32, 8), spec.reg_count);
    switch (width) {
    case 0:
        ir.WriteGlobalU8(addr, IR::U32{val});
        break;
    case 1:
        ir.WriteGlobalS8(addr, IR::U32{val});
        break;
    case 2:
        ir.WriteGlobalU16(addr, IR::U32{val});
        break;
    case 3:
        ir.WriteGlobalS16(addr, IR::U32{val});
        break;
    case 4:
        ir.WriteGlobal32(addr, IR::U32{val});
        break;
    case 5:
        ir.WriteGlobal64(addr, val);
        break;
    case 6:
        ir.WriteGlobal128(addr, val);
        break;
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
        addr = ir.IAdd(addr, ReadReg(insn.Bits(64, 8), true));
    } else if (opcode == 0x984 && insn.Bits(91, 1) != 0) {
        addr = ir.IAdd(addr, ReadReg(insn.Bits(32, 8), true));
    }
    if (imm_offset != 0) {
        addr = ir.IAdd(addr, ir.Imm32(imm_offset));
    }

    if (width >= kMemWidthTable.size()) {
        return Fail(opcode == 0x984 ? "unsupported LDS width" : "unsupported STS width");
    }
    const auto& spec = kMemWidthTable[width];
    if (opcode == 0x984) {
        WriteVectorReg(insn.Bits(16, 8), ir.LoadShared(spec.bits, spec.is_signed, addr),
                       spec.reg_count, guard);
    } else {
        ir.WriteShared(spec.bits, addr, ReadVectorReg(insn.Bits(32, 8), spec.reg_count));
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
    const auto op = DecodeAtomicOp(insn.Bits(87, 4));
    if (!op) {
        return Fail("unsupported ATOMS op");
    }
    const IR::U32 data = ReadReg(insn.Bits(32, 8));
    IR::U32 res;
    switch (*op) {
    case AtomicOp::IAdd:
        res = ir.SharedAtomicIAdd(addr, data);
        break;
    case AtomicOp::UMin:
        res = ir.SharedAtomicUMin(addr, data);
        break;
    case AtomicOp::UMax:
        res = ir.SharedAtomicUMax(addr, data);
        break;
    case AtomicOp::And:
        res = ir.SharedAtomicAnd(addr, data);
        break;
    case AtomicOp::Or:
        res = ir.SharedAtomicOr(addr, data);
        break;
    case AtomicOp::Xor:
        res = ir.SharedAtomicXor(addr, data);
        break;
    case AtomicOp::Exchange:
        res = IR::U32{ir.SharedAtomicExchange(addr, data)};
        break;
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
    const auto op = DecodeAtomicOp(insn.Bits(87, 4));
    if (!op) {
        return Fail("unsupported ATOMG op");
    }
    const bool uniform = opcode != 0x3a8;
    const u32 reg = uniform ? insn.Bits(64, 6) : insn.Bits(24, 8);
    const IR::U64 addr = PackGlobalAddr(ReadReg(reg, uniform), ReadReg(reg + 1, uniform),
                                        SignExtend24(insn.Bits(40, 24)));
    const IR::U32 data = ReadReg(insn.Bits(32, 8));
    IR::U32 res;
    switch (*op) {
    case AtomicOp::IAdd:
        res = IR::U32{ir.GlobalAtomicIAdd(addr, data)};
        break;
    case AtomicOp::UMin:
        res = IR::U32{ir.GlobalAtomicUMin(addr, data)};
        break;
    case AtomicOp::UMax:
        res = IR::U32{ir.GlobalAtomicUMax(addr, data)};
        break;
    case AtomicOp::And:
        res = IR::U32{ir.GlobalAtomicAnd(addr, data)};
        break;
    case AtomicOp::Or:
        res = IR::U32{ir.GlobalAtomicOr(addr, data)};
        break;
    case AtomicOp::Xor:
        res = IR::U32{ir.GlobalAtomicXor(addr, data)};
        break;
    case AtomicOp::Exchange:
        res = IR::U32{ir.GlobalAtomicExchange(addr, data)};
        break;
    }
    WriteReg(insn.Bits(16, 8), res, guard);
    return {};
}

TranslateOutcome AmpereTranslator::TranslateGlobalRed(const Instruction& insn, const GuardState&) {
    const u32 type = insn.Bits(73, 3);
    const auto op = DecodeAtomicOp(insn.Bits(87, 3));
    const bool uniform_addr = insn.Bits(24, 8) == 255;
    const u32 reg = uniform_addr ? insn.Bits(64, 6) : insn.Bits(24, 8);
    const IR::U64 addr = PackGlobalAddr(ReadReg(reg, uniform_addr), ReadReg(reg + 1, uniform_addr),
                                        SignExtend24(insn.Bits(40, 24)));
    const IR::U32 data = ReadReg(insn.Bits(32, 8));
    if (type == 3 && op == AtomicOp::IAdd) {
        (void)ir.GlobalAtomicF32Add(addr, ir.BitCast<IR::F32>(data));
        return {};
    }
    if (op == AtomicOp::IAdd && (type == 0 || type == 1)) {
        (void)ir.GlobalAtomicIAdd(addr, data);
        return {};
    }
    return Fail("unsupported RED mode");
}

TranslateOutcome AmpereTranslator::TranslateHmma(const Instruction&, u32, const GuardState&) {
    return Fail("HMMA not yet implemented in native IR");
}

TranslateOutcome AmpereTranslator::TranslateLdsm(const Instruction&, u32, const GuardState&) {
    return Fail("LDSM not yet implemented in native IR");
}

TranslateOutcome AmpereTranslator::TranslateMovm(const Instruction&, u32, const GuardState&) {
    return Fail("MOVM not yet implemented in native IR");
}

TranslateOutcome AmpereTranslator::TranslateLdgsts(const Instruction&, u32, const GuardState&) {
    return Fail("LDGSTS not yet implemented in native IR");
}

TranslateOutcome AmpereTranslator::TranslateLdgdepbar(const Instruction&, u32, const GuardState&) {
    return Fail("LDGDEPBAR not yet implemented in native IR");
}

} // namespace Shader::Ampere::Translate
