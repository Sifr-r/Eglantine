// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include <array>

#include "shader_recompiler/frontend/ampere/translate/translator.h"
#include "shader_recompiler/frontend/ir/attribute.h"
#include "shader_recompiler/frontend/ir/patch.h"
#include "shader_recompiler/program_header.h"

namespace Shader::Ampere::Translate {

TranslateOutcome AmpereTranslator::TranslateAttribute(const Instruction& insn, u32 opcode,
                                                      const GuardState& guard) {
    if (insn.Bits(79, 1) != 0) {
        return Fail("physical attribute access");
    }
    const bool is_patch = insn.Bits(76, 1) != 0;
    const u32 index_reg = insn.Bits(24, 8);
    const u32 components = insn.Bits(74, 2) + 1;
    if (index_reg == 255) {
        const u32 address = insn.Bits(40, 10);
        if ((address % 4) != 0 || address + components * 4 > 0x400) {
            return Fail("attribute address range");
        }
        if (opcode == 0x322 && !is_patch && address == 0x5c && components == 1) {
            return {};
        }
        const u32 base = address / 4;
        if (is_patch) {
            if (opcode == 0x321) {
                const u32 dst = insn.Bits(16, 8);
                for (u32 i = 0; i < components; ++i) {
                    const IR::F32 val = ir.GetPatch(static_cast<IR::Patch>(base + i));
                    WriteReg(dst + i, ir.BitCast<IR::U32>(val), guard);
                }
            } else {
                const u32 src = insn.Bits(32, 8);
                for (u32 i = 0; i < components; ++i) {
                    const IR::F32 val = ir.BitCast<IR::F32>(ReadReg(src + i));
                    ir.SetPatch(static_cast<IR::Patch>(base + i), val);
                }
            }
            return {};
        }
        const IR::Attribute base_attr = static_cast<IR::Attribute>(base);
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

    if (is_patch) {
        return Fail("indexed patch attribute access");
    }
    const s32 rel_offset = static_cast<s32>(insn.Bits(40, 11) << 21) >> 21;
    if ((rel_offset % 4) != 0) {
        return Fail("unaligned indexed attribute offset");
    }
    const IR::U32 base_idx = ReadReg(index_reg);
    if (opcode == 0x321) {
        const u32 dst = insn.Bits(16, 8);
        const IR::U32 vertex = ReadReg(insn.Bits(32, 8));
        for (u32 i = 0; i < components; ++i) {
            const s32 elem_offset = rel_offset + static_cast<s32>(i * 4U);
            const IR::U32 phys_addr =
                elem_offset == 0 ? base_idx : IR::U32{ir.IAdd(base_idx, ir.Imm32(elem_offset))};
            const IR::F32 val = ir.GetAttributeIndexed(phys_addr, vertex);
            WriteReg(dst + i, ir.BitCast<IR::U32>(val), guard);
        }
    } else {
        const u32 src = insn.Bits(32, 8);
        const IR::U32 vertex = ReadReg(insn.Bits(64, 8));
        for (u32 i = 0; i < components; ++i) {
            const s32 elem_offset = rel_offset + static_cast<s32>(i * 4U);
            const IR::U32 phys_addr =
                elem_offset == 0 ? base_idx : IR::U32{ir.IAdd(base_idx, ir.Imm32(elem_offset))};
            const IR::F32 val = ir.BitCast<IR::F32>(ReadReg(src + i));
            ir.SetAttributeIndexed(phys_addr, val, vertex);
        }
    }
    return {};
}

TranslateOutcome AmpereTranslator::TranslateIpa(const Instruction& insn, u32 opcode,
                                                const GuardState& guard) {
    if (insn.Bits(81, 3) != 7 || insn.Bits(32, 8) != 255) {
        if (opcode == 0x526 || insn.Bits(78, 1) == 0 || insn.Bits(81, 3) != 7) {
            return Fail("IPA mode fallback");
        }
    }
    const u32 attr_idx = insn.Bits(64, 8);
    const IR::Attribute attr = static_cast<IR::Attribute>(attr_idx);
    IR::F32 val;
    bool is_sc = false;
    if (opcode == 0x526) {
        const u32 ur_idx = insn.Bits(24, 6);
        if (insn.Bits(76, 4) != 0 && insn.Bits(76, 4) != 4) {
            return Fail("indexed IPA mode");
        }
        is_sc = insn.Bits(78, 1) != 0;
        if (ur_idx == 63) {
            val = ir.GetAttribute(attr);
        } else {
            const IR::U32 phys_addr = ir.IAdd(ReadReg(ur_idx, true), ir.Imm32(attr_idx * 4U));
            val = ir.GetAttributeIndexed(phys_addr);
        }
    } else {
        if (insn.Bits(76, 2) > 2 || insn.Bits(79, 1) != 0) {
            return Fail("IPA interpolation mode");
        }
        is_sc = insn.Bits(78, 1) != 0 && insn.Bits(32, 8) == 255;
        // When bit 79 is 0, 0x326 is non-indexed and Bits(24, 8) is unused (0 in hardware).
        val = ir.GetAttribute(attr);
    }
    const bool is_legacy = IR::IsLegacyAttribute(attr);
    if (IR::IsGeneric(attr) || is_legacy) {
        bool is_perspective = is_legacy && !is_sc;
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
    if (opcode != 0x526 && insn.Bits(78, 1) != 0 && insn.Bits(32, 8) != 255) {
        val = ir.FPMul(val, ir.BitCast<IR::F32>(ReadReg(insn.Bits(32, 8))));
    }
    WriteReg(insn.Bits(16, 8), ir.BitCast<IR::U32>(val), guard);
    return {};
}

TranslateOutcome AmpereTranslator::TranslateOut(const Instruction& insn, u32 opcode,
                                                const GuardState& guard) {
    const u32 dst = insn.Bits(16, 8);
    const u32 type = insn.Bits(78, 2);
    if (type == 0) {
        WriteReg(dst, ReadReg(insn.Bits(24, 8)), guard);
        return {};
    }
    const IR::U32 stream =
        opcode == 0x324 ? IR::U32{ir.BitwiseAnd(ReadReg(insn.Bits(32, 8)), ir.Imm32(3U))}
                        : ir.Imm32(insn.words[1] & 3U);
    if ((type & 1U) != 0) {
        ir.EmitVertex(stream);
    }
    if ((type & 2U) != 0) {
        ir.EndPrimitive(stream);
    }
    WriteReg(dst, ir.Imm32(0U), guard);
    return {};
}

TranslateOutcome AmpereTranslator::TranslateIsbe(const Instruction& insn, u32 opcode,
                                                 const GuardState& guard) {
    if (stage == Stage::Geometry) {
        if (opcode != 0x923 || insn.Bits(75, 5) != 0 || insn.Bits(40, 24) != 0) {
            return Fail("unsupported geometry ISBERD mode");
        }
        WriteReg(insn.Bits(16, 8), ReadReg(insn.Bits(24, 8)), guard);
        return {};
    }
    if (stage != Stage::Task && stage != Stage::Mesh) {
        return Fail("stage buffer access outside task, mesh, and geometry programs");
    }
    const bool write = opcode == 0x927;
    const u32 region = insn.Bits(76, 2);
    const bool output = insn.Bits(79, 1) != 0;
    const bool is_32 = insn.Bits(75, 1) != 0;
    if ((insn.words[2] & ~0xf800U) != 0 || (region != 0 && region != 3) || write != output ||
        (!write && region != 3)) {
        return Fail("unsupported stage buffer access mode");
    }
    const u32 offset = insn.Bits(40, 24);
    const IR::U32 base_addr = ReadReg(insn.Bits(24, 8));
    const IR::U32 addr = offset == 0 ? base_addr : IR::U32{ir.IAdd(base_addr, ir.Imm32(offset))};
    if (!write) {
        WriteReg(insn.Bits(16, 8), ir.IsbeRead(addr), guard);
        return {};
    }
    const IR::U32 data = ReadReg(insn.Bits(32, 8));
    if (region == 3) {
        if (!is_32) {
            return Fail("U8 stage buffer attribute write");
        }
        ir.IsbeWriteAttribute(addr, data);
    } else if (is_32) {
        ir.IsbeWriteMapU32(addr, data);
    } else {
        ir.IsbeWriteMapU8(addr, data);
    }
    return {};
}

TranslateOutcome AmpereTranslator::TranslateGeometry(const Instruction& insn, u32 opcode, u32 index,
                                                     const GuardState& guard) {
    if (stage != Stage::Geometry) {
        return Fail("unsupported native opcode");
    }
    switch (opcode) {
    case 0x34e: {
        const u32 dst = insn.Bits(16, 8);
        if (insn.Bits(24, 8) != 0 || insn.words[1] != 0 || insn.words[2] != 0 || dst == 254U ||
            !guard.always_true) {
            return Fail("unsupported program counter load mode");
        }
        if (dst == 255U) {
            return {};
        }
        const u64 base = env.NativeCodeAddress() != 0 ? env.NativeCodeAddress()
                                                      : static_cast<u64>(env.StartAddress());
        const u64 address = base + static_cast<u64>(index) * sizeof(Instruction);
        WriteReg(dst, ir.Imm32(static_cast<u32>(address)), guard);
        WriteReg(dst + 1U, ir.Imm32(static_cast<u32>(address >> 32)), guard);
        return {};
    }
    case 0x357:
        if (insn.Bits(16, 8) != 0 || insn.words[1] != 0 || insn.words[2] != 0 ||
            !guard.always_true) {
            return Fail("unsupported geometry exit setup mode");
        }
        return {};
    case 0x957:
        return {};
    default:
        return Fail("unsupported geometry opcode");
    }
}

} // namespace Shader::Ampere::Translate
