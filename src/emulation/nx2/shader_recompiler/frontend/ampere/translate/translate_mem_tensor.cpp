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

enum class AtomicOp { IAdd, UMin, UMax, Inc, Dec, And, Or, Xor, Exchange };

constexpr std::optional<AtomicOp> DecodeAtomicOp(u32 op) noexcept {
    switch (op) {
    case 0:
        return AtomicOp::IAdd;
    case 1:
        return AtomicOp::UMin;
    case 2:
        return AtomicOp::UMax;
    case 3:
        return AtomicOp::Inc;
    case 4:
        return AtomicOp::Dec;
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
    case 29:
        val = ir.Imm32(env.WorkgroupSize()[0]);
        break;
    case 30:
        val = ir.Imm32(env.WorkgroupSize()[1]);
        break;
    case 31:
        val = ir.Imm32(env.WorkgroupSize()[2]);
        break;
    case 32: {
        const IR::Value tid = ir.LocalInvocationId();
        val = ir.BitFieldInsert(
            ir.BitFieldInsert(IR::U32{ir.CompositeExtract(tid, 0)},
                              IR::U32{ir.CompositeExtract(tid, 1)}, ir.Imm32(16U), ir.Imm32(10U)),
            IR::U32{ir.CompositeExtract(tid, 2)}, ir.Imm32(26U), ir.Imm32(6U));
        break;
    }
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
    case 132:
        val = ir.Imm32(0x00010100U);
        break;
    default:
        return Fail("unsupported SM86 special register");
    }
    const bool is_uniform = opcode == 0x9c3;
    WriteReg(is_uniform ? (dst & 63U) : dst, val, guard, is_uniform);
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
        addr = ir.IAdd(addr, ReadReg(insn.Bits(64, 6), true));
    } else if (opcode == 0x984 && insn.Bits(91, 1) != 0) {
        addr = ir.IAdd(addr, ReadReg(insn.Bits(32, 6), true));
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
    if (width >= kMemWidthTable.size()) {
        return Fail("unsupported LDL/STL width");
    }
    const auto& spec = kMemWidthTable[width];
    const s32 imm_offset = SignExtend24(insn.Bits(40, 24));
    const IR::U32 byte_addr = ir.IAdd(ReadReg(insn.Bits(24, 8)), ir.Imm32(imm_offset));
    const IR::U32 word_idx = ir.ShiftRightLogical(byte_addr, ir.Imm32(2U));
    const bool is_load = opcode == 0x983;

    if (spec.bits < 32U) {
        const IR::U32 bit_off =
            ir.ShiftLeftLogical(ir.BitwiseAnd(byte_addr, ir.Imm32(3U)), ir.Imm32(3U));
        if (is_load) {
            const IR::U32 word = ir.LoadLocal(word_idx);
            WriteReg(insn.Bits(16, 8),
                     ir.BitFieldExtract(word, bit_off, ir.Imm32(spec.bits), spec.is_signed), guard);
        } else {
            const IR::U32 old_word = ir.LoadLocal(word_idx);
            const IR::U32 new_word =
                ir.BitFieldInsert(old_word, ReadReg(insn.Bits(32, 8)), bit_off, ir.Imm32(spec.bits));
            ir.WriteLocal(word_idx, new_word);
        }
        return {};
    }

    const u32 reg = is_load ? insn.Bits(16, 8) : insn.Bits(32, 8);
    if (reg != 255U && ((reg & (spec.reg_count - 1U)) != 0U || reg + spec.reg_count > 255U)) {
        return Fail("unaligned or out-of-range LDL/STL register");
    }
    for (u32 w = 0; w < spec.reg_count; ++w) {
        const IR::U32 idx = w == 0U ? word_idx : IR::U32{ir.IAdd(word_idx, ir.Imm32(w))};
        if (is_load) {
            WriteReg(reg + w, ir.LoadLocal(idx), guard);
        } else {
            ir.WriteLocal(idx, reg == 255U ? ir.Imm32(0U) : ReadReg(reg + w));
        }
    }
    return {};
}

TranslateOutcome AmpereTranslator::TranslateAtoms(const Instruction& insn, u32 opcode,
                                                  const GuardState& guard) {
    const s32 offset = SignExtend24(insn.Bits(40, 24));
    const u32 base_reg = insn.Bits(24, 8);
    IR::U32 addr = ReadReg(base_reg);
    if (opcode == 0xf8c) {
        const u32 stride = insn.Bits(78, 2);
        if (stride != 0U && base_reg != 255U) {
            addr = ir.ShiftLeftLogical(addr, ir.Imm32(stride + 1U));
        }
        const u32 ureg = insn.Bits(64, 6);
        if (ureg < 63U) {
            addr = ir.IAdd(addr, ReadReg(ureg, true));
        }
        if (offset != 0) {
            addr = ir.IAdd(addr, ir.Imm32(offset));
        }
        const IR::U32 res = ir.SharedAtomicIAdd(addr, ir.Imm32(1U));
        WriteReg(insn.Bits(16, 8), res, guard);
        return {};
    }

    if (insn.Bits(91, 1) != 0U) {
        const u32 ureg = insn.Bits(64, 6);
        if (ureg < 63U) {
            addr = ir.IAdd(addr, ReadReg(ureg, true));
        }
    }
    if (offset != 0) {
        addr = ir.IAdd(addr, ir.Imm32(offset));
    }

    const u32 size = insn.Bits(73, 2);
    if (size == 3U) {
        return Fail("unsupported ATOMS size");
    }
    const auto op = DecodeAtomicOp(insn.Bits(87, 4));
    if (!op) {
        return Fail("unsupported ATOMS op");
    }

    if (size == 2U) {
        if (*op != AtomicOp::Exchange) {
            return Fail("unsupported 64-bit ATOMS op");
        }
        const u32 dst_reg = insn.Bits(16, 8);
        const u32 src_reg = insn.Bits(32, 8);
        if ((dst_reg != 255U && ((dst_reg & 1U) != 0U || dst_reg >= 254U)) ||
            (src_reg != 255U && ((src_reg & 1U) != 0U || src_reg >= 254U))) {
            return Fail("64-bit ATOMS register pair out of range");
        }
        const IR::U64 data64 =
            src_reg == 255U ? ir.Imm64(0ULL) : ir.PackUint2x32(ReadVectorReg(src_reg, 2));
        const IR::U64 res64 = IR::U64{ir.SharedAtomicExchange(addr, data64)};
        WriteVectorReg(dst_reg, ir.UnpackUint2x32(res64), 2, guard);
        return {};
    }

    const bool is_signed = size == 1U;
    const IR::U32 data = ReadReg(insn.Bits(32, 8));
    IR::U32 res;
    switch (*op) {
    case AtomicOp::IAdd:
        res = ir.SharedAtomicIAdd(addr, data);
        break;
    case AtomicOp::UMin:
        res = ir.SharedAtomicIMin(addr, data, is_signed);
        break;
    case AtomicOp::UMax:
        res = ir.SharedAtomicIMax(addr, data, is_signed);
        break;
    case AtomicOp::Inc:
        res = ir.SharedAtomicInc(addr, data);
        break;
    case AtomicOp::Dec:
        res = ir.SharedAtomicDec(addr, data);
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
    const u32 type = insn.Bits(73, 3);
    if (type > 1U) {
        return Fail("unsupported ATOMG type");
    }
    const bool is_signed = type == 1U;
    const bool uniform = opcode != 0x3a8;
    const u32 reg = uniform ? insn.Bits(64, 6) : insn.Bits(24, 8);
    IR::U32 lo = ReadReg(reg, uniform);
    IR::U32 hi = ReadReg(reg + 1, uniform);
    if (uniform) {
        const u32 base_reg = insn.Bits(24, 8);
        if (base_reg < 255U) {
            const IR::U32 off_lo = ReadReg(base_reg);
            lo = IR::U32{ir.IAdd(lo, off_lo)};
            const IR::U32 carry = IR::U32{
                ir.Select(ir.ILessThan(lo, off_lo, false), ir.Imm32(1U), ir.Imm32(0U))};
            hi = IR::U32{ir.IAdd(hi, carry)};
        }
    }
    const IR::U64 addr = PackGlobalAddr(lo, hi, SignExtend24(insn.Bits(40, 24)));
    const IR::U32 data = ReadReg(insn.Bits(32, 8));
    IR::U32 res;
    switch (*op) {
    case AtomicOp::IAdd:
        res = IR::U32{ir.GlobalAtomicIAdd(addr, data)};
        break;
    case AtomicOp::UMin:
        res = IR::U32{is_signed ? ir.GlobalAtomicSMin(addr, data) : ir.GlobalAtomicUMin(addr, data)};
        break;
    case AtomicOp::UMax:
        res = IR::U32{is_signed ? ir.GlobalAtomicSMax(addr, data) : ir.GlobalAtomicUMax(addr, data)};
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
    default:
        return Fail("unsupported ATOMG op");
    }
    WriteReg(insn.Bits(16, 8), res, guard);
    return {};
}

TranslateOutcome AmpereTranslator::TranslateGlobalRed(const Instruction& insn, const GuardState&) {
    const u32 type = insn.Bits(73, 3);
    const u32 operation = insn.Bits(87, 3);
    const u32 base_reg = insn.Bits(24, 8);
    const bool uniform_addr = insn.Bits(91, 1) != 0 || base_reg == 255U;
    const u32 reg = uniform_addr ? insn.Bits(64, 6) : base_reg;
    IR::U32 lo = ReadReg(reg, uniform_addr);
    IR::U32 hi = ReadReg(reg + 1, uniform_addr);
    if (uniform_addr && base_reg < 255U) {
        const IR::U32 off_lo = ReadReg(base_reg);
        lo = IR::U32{ir.IAdd(lo, off_lo)};
        const IR::U32 carry = IR::U32{
            ir.Select(ir.ILessThan(lo, off_lo, false), ir.Imm32(1U), ir.Imm32(0U))};
        hi = IR::U32{ir.IAdd(hi, carry)};
    }
    const IR::U64 addr = PackGlobalAddr(lo, hi, SignExtend24(insn.Bits(40, 24)));
    const IR::U32 data = ReadReg(insn.Bits(32, 8));
    if (type == 3 && operation == 0) {
        (void)ir.GlobalAtomicF32Add(addr, ir.BitCast<IR::F32>(data));
        return {};
    }
    if (type == 4) {
        static constexpr IR::FpControl f16_control{
            .no_contraction = false,
            .rounding = IR::FpRounding::RN,
            .fmz_mode = IR::FmzMode::DontCare,
        };
        const IR::Value unpacked = ir.UnpackFloat2x16(data);
        switch (operation) {
        case 0:
            (void)ir.GlobalAtomicF16x2Add(addr, unpacked, f16_control);
            return {};
        case 1:
            (void)ir.GlobalAtomicF16x2Min(addr, unpacked, f16_control);
            return {};
        case 2:
            (void)ir.GlobalAtomicF16x2Max(addr, unpacked, f16_control);
            return {};
        default:
            break;
        }
    }
    if (type == 0 || type == 1) {
        const bool is_signed = type == 1;
        switch (operation) {
        case 0:
            (void)ir.GlobalAtomicIAdd(addr, data);
            return {};
        case 1:
            (void)(is_signed ? ir.GlobalAtomicSMin(addr, data) : ir.GlobalAtomicUMin(addr, data));
            return {};
        case 2:
            (void)(is_signed ? ir.GlobalAtomicSMax(addr, data) : ir.GlobalAtomicUMax(addr, data));
            return {};
        case 3:
            (void)ir.GlobalAtomicInc(addr, data);
            return {};
        case 4:
            (void)ir.GlobalAtomicDec(addr, data);
            return {};
        case 5:
            (void)ir.GlobalAtomicAnd(addr, data);
            return {};
        case 6:
            (void)ir.GlobalAtomicOr(addr, data);
            return {};
        case 7:
            (void)ir.GlobalAtomicXor(addr, data);
            return {};
        default:
            break;
        }
    }
    return Fail("unsupported RED mode");
}

TranslateOutcome AmpereTranslator::TranslateHmma(const Instruction& insn, u32,
                                                 const GuardState& guard) {
    const u32 dst = insn.Bits(16, 8);
    const u32 a = insn.Bits(24, 8);
    const u32 b = insn.Bits(32, 8);
    const u32 c = insn.Bits(64, 8);
    const u32 shape = insn.words[2] & ~0xffU;
    if ((shape != 0U && shape != 0x800U) || (insn.words[1] & ~0xffU) != 0U) {
        return Fail("unsupported HMMA shape");
    }
    const u32 depth = shape == 0U ? 8U : 16U;
    const u32 a_count = depth / 4U;
    const u32 b_count = depth / 8U;
    if ((dst & 1U) != 0U || dst >= 254U || (a & (a_count - 1U)) != 0U || a + a_count > 255U ||
        (b & (b_count - 1U)) != 0U || b + b_count > 255U ||
        (c != 255U && ((c & 1U) != 0U || c >= 254U))) {
        return Fail("unsupported HMMA register alignment");
    }
    const IR::Value va =
        ir.CompositeConstruct(ReadReg(a), ReadReg(a + 1U),
                              depth == 8U ? ir.Imm32(0U) : ReadReg(a + 2U),
                              depth == 8U ? ir.Imm32(0U) : ReadReg(a + 3U));
    const IR::Value vb =
        ir.CompositeConstruct(ReadReg(b), depth == 8U ? ir.Imm32(0U) : ReadReg(b + 1U));
    const IR::Value vc =
        ir.CompositeConstruct(ReadReg(c), c == 255U ? ir.Imm32(0U) : ReadReg(c + 1U));
    const IR::Value res = ir.TensorMulAdd(va, vb, vc, depth);
    WriteVectorReg(dst, res, 2, guard);
    return {};
}

TranslateOutcome AmpereTranslator::TranslateLdsm(const Instruction& insn, u32,
                                                 const GuardState& guard) {
    const u32 count_bits = insn.Bits(72, 2);
    if (count_bits == 3U) {
        return Fail("unsupported LDSM count");
    }
    const u32 count = 1U << count_bits;
    const bool transpose = insn.Bits(78, 1) != 0U;
    const bool uniform_offset = insn.Bits(91, 1) != 0U;
    const u32 ur_off = insn.Bits(32, uniform_offset ? 6U : 8U);
    const u32 dst = insn.Bits(16, 8);
    if ((insn.words[2] & ~0x08004300U) != 0U || (!uniform_offset && ur_off != 0U) ||
        dst + count > 255U) {
        return Fail("unsupported LDSM mode");
    }

    IR::U32 base = ReadReg(insn.Bits(24, 8));
    if (uniform_offset) {
        base = ir.IAdd(base, ReadReg(ur_off, true));
    }
    const s32 imm_offset = SignExtend24(insn.Bits(40, 24));
    if (imm_offset != 0) {
        base = ir.IAdd(base, ir.Imm32(imm_offset));
    }

    const IR::U32 lane = ir.LaneId();
    const IR::U32 lane_mod4 = ir.BitwiseAnd(lane, ir.Imm32(3U));
    const IR::U32 lane_shr2 = ir.ShiftRightLogical(lane, ir.Imm32(2U));
    std::array<IR::U32, 4> results{};
    if (transpose) {
        const IR::U32 row_pair = ir.ShiftLeftLogical(lane_mod4, ir.Imm32(1U));
        const IR::U32 col_off = ir.ShiftLeftLogical(lane_shr2, ir.Imm32(1U));
        for (u32 m = 0; m < count; ++m) {
            std::array<IR::U32, 2> halves{};
            for (u32 h = 0; h < 2U; ++h) {
                const IR::U32 src_lane = ir.IAdd(row_pair, ir.Imm32(m * 8U + h));
                const IR::U32 row_addr =
                    ir.ShuffleIndex(base, src_lane, ir.Imm32(31U), ir.Imm32(0U));
                const IR::U32 byte_addr = ir.IAdd(row_addr, col_off);
                halves[h] = IR::U32{ir.LoadShared(16, false, byte_addr)};
            }
            results[m] = ir.BitFieldInsert(halves[0], halves[1], ir.Imm32(16U), ir.Imm32(16U));
        }
    } else {
        const IR::U32 col_off = ir.ShiftLeftLogical(lane_mod4, ir.Imm32(2U));
        for (u32 m = 0; m < count; ++m) {
            const IR::U32 src_lane =
                m == 0U ? lane_shr2 : IR::U32{ir.IAdd(lane_shr2, ir.Imm32(m * 8U))};
            const IR::U32 row_addr = ir.ShuffleIndex(base, src_lane, ir.Imm32(31U), ir.Imm32(0U));
            const IR::U32 byte_addr = ir.IAdd(row_addr, col_off);
            results[m] = IR::U32{ir.LoadShared(32, false, byte_addr)};
        }
    }

    for (u32 m = 0; m < count; ++m) {
        WriteReg(dst + m, results[m], guard);
    }
    return {};
}

TranslateOutcome AmpereTranslator::TranslateMovm(const Instruction& insn, u32,
                                                 const GuardState& guard) {
    const u32 dst = insn.Bits(16, 8);
    const u32 src = insn.Bits(24, 8);
    if (insn.words[1] != 0U || insn.words[2] != 0U || src >= 255U || dst >= 255U) {
        return Fail("unsupported MOVM mode");
    }
    const IR::U32 src_val = ReadReg(src);
    const IR::U32 lane = ir.LaneId();
    const IR::U32 lane_mod4 = ir.BitwiseAnd(lane, ir.Imm32(3U));
    const IR::U32 lo_hi = ir.ShiftLeftLogical(lane_mod4, ir.Imm32(3U));
    const IR::U32 lane_shr3 = ir.ShiftRightLogical(lane, ir.Imm32(3U));
    const IR::U32 lo_lane = ir.BitwiseOr(lo_hi, lane_shr3);
    const IR::U32 hi_lane = ir.IAdd(lo_lane, ir.Imm32(4U));
    const IR::U32 v0 = ir.ShuffleIndex(src_val, lo_lane, ir.Imm32(31U), ir.Imm32(0U));
    const IR::U32 v1 = ir.ShuffleIndex(src_val, hi_lane, ir.Imm32(31U), ir.Imm32(0U));
    const IR::U32 half_sel = ir.BitwiseAnd(ir.ShiftRightLogical(lane, ir.Imm32(2U)), ir.Imm32(1U));
    const IR::U32 shift = ir.ShiftLeftLogical(half_sel, ir.Imm32(4U));
    const IR::U32 v0_s = ir.BitwiseAnd(ir.ShiftRightLogical(v0, shift), ir.Imm32(0xffffU));
    const IR::U32 v1_s = ir.ShiftLeftLogical(ir.ShiftRightLogical(v1, shift), ir.Imm32(16U));
    WriteReg(dst, ir.BitwiseOr(v0_s, v1_s), guard);
    return {};
}

TranslateOutcome AmpereTranslator::TranslateLdgsts(const Instruction& insn, u32,
                                                   const GuardState&) {
    const u32 global_address = insn.Bits(24, 8);
    const u32 shared_address = insn.Bits(16, 8);
    const u32 descriptor = insn.Bits(64, 6);
    if ((global_address & 1U) != 0U || global_address >= 254U || descriptor >= 63U ||
        (descriptor & 1U) != 0U || (insn.words[1] & 0xf000U) != 0U ||
        (insn.words[2] & ~(0x03800000U | 0x7fU)) != 0x0c101c00U) {
        return Fail("unsupported LDGSTS mode");
    }
    const u32 enable = insn.Bits(87, 3) | (insn.Bits(70, 1) << 3);
    const u32 global_immediate = insn.words[1] & 0xfffU;
    const s32 global_offset =
        static_cast<s32>(global_immediate) - ((global_immediate & 0x800U) != 0U ? 0x1000 : 0);
    const s32 shared_offset = static_cast<s32>(static_cast<s16>(insn.words[1] >> 16)) * 16;

    const IR::U64 gaddr =
        PackGlobalAddr(ReadReg(global_address), ReadReg(global_address + 1U), global_offset);
    IR::U32 saddr = ReadReg(shared_address);
    if (shared_offset != 0) {
        saddr = ir.IAdd(saddr, ir.Imm32(shared_offset));
    }

    if (enable == 15U) {
        const IR::Value zeros =
            ir.CompositeConstruct(ir.Imm32(0U), ir.Imm32(0U), ir.Imm32(0U), ir.Imm32(0U));
        ir.WriteShared(128, saddr, zeros);
        return {};
    }

    const IR::Value loaded = ir.LoadGlobal128(gaddr);
    if (enable == 7U) {
        ir.WriteShared(128, saddr, loaded);
        return {};
    }

    const IR::U1 en = ReadPred(enable);
    const IR::U32 zero = ir.Imm32(0U);
    const IR::Value data =
        ir.CompositeConstruct(ir.Select(en, IR::U32{ir.CompositeExtract(loaded, 0)}, zero),
                              ir.Select(en, IR::U32{ir.CompositeExtract(loaded, 1)}, zero),
                              ir.Select(en, IR::U32{ir.CompositeExtract(loaded, 2)}, zero),
                              ir.Select(en, IR::U32{ir.CompositeExtract(loaded, 3)}, zero));
    ir.WriteShared(128, saddr, data);
    return {};
}

TranslateOutcome AmpereTranslator::TranslateLdgdepbar(const Instruction& insn, u32,
                                                      const GuardState&) {
    if (insn.words[0] != (0x9afU | (insn.Bits(12, 4) << 12)) || insn.words[1] != 0U ||
        insn.words[2] != 0U) {
        return Fail("unsupported LDGDEPBAR mode");
    }
    ir.WorkgroupMemoryBarrier();
    return {};
}

} // namespace Shader::Ampere::Translate
