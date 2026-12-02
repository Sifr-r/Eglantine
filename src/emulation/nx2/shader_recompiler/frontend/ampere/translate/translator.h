// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <optional>
#include <string>

#include "common/common_types.h"
#include "shader_recompiler/environment.h"
#include "shader_recompiler/frontend/ampere/lower_to_maxwell.h"
#include "shader_recompiler/frontend/ir/ir_emitter.h"
#include "shader_recompiler/frontend/ir/pred.h"
#include "shader_recompiler/frontend/ir/reg.h"
#include "shader_recompiler/stage.h"

namespace Shader::Ampere::Translate {

struct TranslateOutcome {
    bool ok{true};
    bool is_exit{false};
    bool is_kill{false};
    std::string reason;
};

/// Translates individual 128-bit SM86 instructions directly into Shader::IR using native
/// general-purpose registers (R0..R254, RZ), uniform registers (UR0..UR62 -> UniformReg),
/// predicates (P0..P6, PT), and uniform predicates (UP0..UP6, UPT).
class AmpereTranslator {
public:
    explicit AmpereTranslator(IR::IREmitter& ir_, Environment& env_, Stage stage_)
        : ir{ir_}, env{env_}, stage{stage_} {}

    [[nodiscard]] TranslateOutcome Translate(const Instruction& insn, u32 index);

    [[nodiscard]] static bool IsControlFlowOpcode(u32 opcode) noexcept {
        return opcode == 0x94d || opcode == 0x947 || opcode == 0x945 || opcode == 0x941 ||
               opcode == 0x944 || opcode == 0x950 || opcode == 0x949 || opcode == 0x958 ||
               opcode == 0x942 || opcode == 0x946;
    }

    [[nodiscard]] static bool HasSideEffects(u32 opcode) noexcept {
        switch (opcode) {
        case 0x386:
        case 0x986: // STG
        case 0x388:
        case 0x988: // STS
        case 0x387: // STL
        case 0x38c:
        case 0xf8c: // ATOMS
        case 0x38d: // ATOMS.CAS
        case 0x3a8:
        case 0x9a8: // ATOMG
        case 0x98e: // RED
        case 0x95b: // KILL
        case 0x322: // AST
        case 0x324:
        case 0x924: // OUT
        case 0x927: // ISBEWR
        case 0xb1d: // BAR.SYNC
        case 0x992: // MEMBAR
            return true;
        default:
            return false;
        }
    }

    [[nodiscard]] IR::U1 ReadGuard(u32 pred_bits) const;

private:
    struct GuardState {
        bool always_true{true};
        bool always_false{false};
        IR::U1 cond;
    };

    [[nodiscard]] GuardState DecodeGuard(const Instruction& insn) const;
    [[nodiscard]] IR::U32 ReadReg(u32 reg) const;
    [[nodiscard]] IR::U32 ReadUReg(u32 ureg) const;
    void WriteReg(u32 reg, const IR::U32& value, const GuardState& guard);
    void WriteUReg(u32 ureg, const IR::U32& value, const GuardState& guard);
    void WritePred(u32 pred_id, const IR::U1& value, const GuardState& guard);
    void WriteUPred(u32 upred_id, const IR::U1& value, const GuardState& guard);
    [[nodiscard]] IR::U1 ReadPred(u32 pred_bits) const;
    [[nodiscard]] IR::U1 ReadUPred(u32 upred_bits) const;

    [[nodiscard]] IR::U32 ReadSrcOperand(const Instruction& insn, u32 form, bool uniform_op = false);
    [[nodiscard]] IR::F32 ReadFloatSrc(const Instruction& insn, u32 form, bool abs_bit,
                                         bool neg_bit);
    [[nodiscard]] IR::U32 ReadPackedSrc(const Instruction& insn, u32 bit_offset);
    [[nodiscard]] IR::U32 ReadAluOperand(const Instruction& insn, u32 which, bool is_float = false,
                                         bool uniform_op = false);
    [[nodiscard]] IR::F32 ReadFloatAluOperand(const Instruction& insn, u32 which);

    TranslateOutcome Fail(std::string msg);

    TranslateOutcome TranslateMov(const Instruction& insn, u32 opcode, const GuardState& guard);
    TranslateOutcome TranslateSel(const Instruction& insn, u32 opcode, const GuardState& guard);
    TranslateOutcome TranslateSpecialReg(const Instruction& insn, u32 opcode,
                                         const GuardState& guard);
    TranslateOutcome TranslateLdc(const Instruction& insn, u32 opcode, const GuardState& guard);
    TranslateOutcome TranslateIadd3(const Instruction& insn, u32 opcode, const GuardState& guard);
    TranslateOutcome TranslateImad(const Instruction& insn, u32 opcode, const GuardState& guard);
    TranslateOutcome TranslateLea(const Instruction& insn, u32 opcode, const GuardState& guard);
    TranslateOutcome TranslateLop3(const Instruction& insn, u32 opcode, const GuardState& guard);
    TranslateOutcome TranslateShf(const Instruction& insn, u32 opcode, const GuardState& guard);
    TranslateOutcome TranslateIsetp(const Instruction& insn, u32 opcode, const GuardState& guard);
    TranslateOutcome TranslateIntMisc(const Instruction& insn, u32 opcode,
                                      const GuardState& guard);
    TranslateOutcome TranslatePlop3(const Instruction& insn, u32 opcode, const GuardState& guard);
    TranslateOutcome TranslateFloatAlu(const Instruction& insn, u32 opcode,
                                       const GuardState& guard);
    TranslateOutcome TranslateFsetp(const Instruction& insn, u32 opcode, const GuardState& guard);
    TranslateOutcome TranslateMufu(const Instruction& insn, u32 opcode, const GuardState& guard);
    TranslateOutcome TranslateConvert(const Instruction& insn, u32 opcode,
                                      const GuardState& guard);
    TranslateOutcome TranslateHalfAlu(const Instruction& insn, u32 opcode,
                                      const GuardState& guard);
    TranslateOutcome TranslateGlobalMem(const Instruction& insn, u32 opcode,
                                        const GuardState& guard);
    TranslateOutcome TranslateSharedMem(const Instruction& insn, u32 opcode,
                                        const GuardState& guard);
    TranslateOutcome TranslateLocalMem(const Instruction& insn, u32 opcode,
                                       const GuardState& guard);
    TranslateOutcome TranslateAtoms(const Instruction& insn, u32 opcode, const GuardState& guard);
    TranslateOutcome TranslateAtomsCas(const Instruction& insn, const GuardState& guard);
    TranslateOutcome TranslateAtomg(const Instruction& insn, u32 opcode, const GuardState& guard);
    TranslateOutcome TranslateGlobalRed(const Instruction& insn, const GuardState& guard);
    TranslateOutcome TranslateAttribute(const Instruction& insn, u32 opcode,
                                        const GuardState& guard);
    TranslateOutcome TranslateIpa(const Instruction& insn, u32 opcode, const GuardState& guard);
    TranslateOutcome TranslateOut(const Instruction& insn, u32 opcode, const GuardState& guard);
    TranslateOutcome TranslateIsbe(const Instruction& insn, u32 opcode, const GuardState& guard);
    TranslateOutcome TranslateVote(const Instruction& insn, const GuardState& guard);
    TranslateOutcome TranslateShfl(const Instruction& insn, const GuardState& guard);

    IR::IREmitter& ir;
    Environment& env;
    Stage stage;
};

} // namespace Shader::Ampere::Translate
