// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include <array>

#include "shader_recompiler/frontend/ampere/translate/translator.h"
#include "shader_recompiler/frontend/ir/attribute.h"
#include "shader_recompiler/program_header.h"

namespace Shader::Ampere::Translate {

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

TranslateOutcome AmpereTranslator::TranslateGeometry(const Instruction&, u32, const GuardState&) {
    return Fail("geometry setup opcode not yet implemented in native IR");
}

} // namespace Shader::Ampere::Translate
