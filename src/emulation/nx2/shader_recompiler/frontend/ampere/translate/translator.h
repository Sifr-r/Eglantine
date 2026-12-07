// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <optional>
#include <string>

#include "common/common_types.h"
#include "shader_recompiler/environment.h"
#include "shader_recompiler/frontend/ampere/instruction.h"
#include "shader_recompiler/frontend/ir/ir_emitter.h"
#include "shader_recompiler/frontend/ir/pred.h"
#include "shader_recompiler/frontend/ir/reg.h"
#include "shader_recompiler/stage.h"

namespace Shader::Ampere::Translate {

struct TranslateOutcome {
    bool ok{true};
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
        case 0xb9b: // SUST
        case 0x593: // SUATOM
        case 0x59f: // SURED
        case 0xfae: // LDGSTS
        case 0x9af: // LDGDEPBAR
        case 0x95b: // KILL
        case 0x95c: // TRAP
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

    [[nodiscard]] GuardState DecodeGuard(const Instruction& insn, bool uniform = false) const;
    [[nodiscard]] IR::U32 ReadReg(u32 reg, bool uniform = false) const;
    void WriteReg(u32 reg, const IR::U32& value, const GuardState& guard, bool uniform = false);
    void WritePred(u32 pred_id, const IR::U1& value, const GuardState& guard, bool uniform = false);
    [[nodiscard]] IR::U1 ReadPred(u32 pred_bits, bool uniform = false) const;

    [[nodiscard]] IR::Value ReadVectorReg(u32 base_reg, u32 count) const;
    void WriteVectorReg(u32 base_reg, const IR::Value& value, u32 count, const GuardState& guard);
    [[nodiscard]] IR::U64 PackGlobalAddr(const IR::U32& lo, const IR::U32& hi, s32 offset) const;

    [[nodiscard]] IR::U32 ReadPackedSrc(const Instruction& insn, u32 bit_offset);
    [[nodiscard]] IR::U32 ReadAluOperand(const Instruction& insn, u32 which, bool is_float = false,
                                         bool uniform_op = false);
    [[nodiscard]] IR::F32 ReadFloatAluOperand(const Instruction& insn, u32 which);

    [[nodiscard]] static u32 RemapCbufBank(u32 bank) noexcept;
    [[nodiscard]] IR::U1 EvaluateBoolComb(u32 comb, const IR::U1& a, const IR::U1& b);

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

    // Texture & surface stubs
    TranslateOutcome TranslateTex(const Instruction& insn, u32 opcode, const GuardState& guard);
    TranslateOutcome TranslateTld(const Instruction& insn, u32 opcode, const GuardState& guard);
    TranslateOutcome TranslateTld4(const Instruction& insn, u32 opcode, const GuardState& guard);
    TranslateOutcome TranslateTxq(const Instruction& insn, u32 opcode, const GuardState& guard);
    TranslateOutcome TranslateTxd(const Instruction& insn, u32 opcode, const GuardState& guard);
    TranslateOutcome TranslateTmml(const Instruction& insn, u32 opcode, const GuardState& guard);
    TranslateOutcome TranslateSuld(const Instruction& insn, u32 opcode, const GuardState& guard);
    TranslateOutcome TranslateSust(const Instruction& insn, u32 opcode, const GuardState& guard);
    TranslateOutcome TranslateSuatom(const Instruction& insn, u32 opcode, const GuardState& guard);
    TranslateOutcome TranslateSured(const Instruction& insn, u32 opcode, const GuardState& guard);

    // Tensor & async memory stubs
    TranslateOutcome TranslateHmma(const Instruction& insn, u32 opcode, const GuardState& guard);
    TranslateOutcome TranslateLdsm(const Instruction& insn, u32 opcode, const GuardState& guard);
    TranslateOutcome TranslateMovm(const Instruction& insn, u32 opcode, const GuardState& guard);
    TranslateOutcome TranslateLdgsts(const Instruction& insn, u32 opcode, const GuardState& guard);
    TranslateOutcome TranslateLdgdepbar(const Instruction& insn, u32 opcode,
                                      const GuardState& guard);

    // Warp & predicate stubs
    TranslateOutcome TranslateP2r(const Instruction& insn, u32 opcode, const GuardState& guard);
    TranslateOutcome TranslateR2p(const Instruction& insn, u32 opcode, const GuardState& guard);
    TranslateOutcome TranslateUp2ur(const Instruction& insn, u32 opcode, const GuardState& guard);
    TranslateOutcome TranslateR2ur(const Instruction& insn, u32 opcode, const GuardState& guard);
    TranslateOutcome TranslateMatchAll(const Instruction& insn, u32 opcode,
                                       const GuardState& guard);
    TranslateOutcome TranslateRedux(const Instruction& insn, u32 opcode, const GuardState& guard);
    TranslateOutcome TranslateCsmtest(const Instruction& insn, u32 opcode, const GuardState& guard);

    // Geometry stubs
    TranslateOutcome TranslateGeometry(const Instruction& insn, u32 opcode, u32 index,
                                       const GuardState& guard);

    IR::IREmitter& ir;
    Environment& env;
    Stage stage;
};

} // namespace Shader::Ampere::Translate
