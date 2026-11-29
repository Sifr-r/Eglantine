// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "shader_recompiler/frontend/ampere/lower_context.h"

namespace Shader::Ampere::detail {

inline StepOutcome LowerBrx(LoweringState& s) {
    if (s.insn.Bits(12, 4) != 7 ||
        (s.insn.words[2] & ~0x3ffffU) != (s.opcode == 0x958 ? 0x0b800000U : 0x03800000U)) {
        return s.Fail("native computed branch mode");
    }
    const s64 relative = s.DecodeBranchRelative();
    if (s64{s.index} * 16 + 16 + relative != 0) {
        return s.Fail("native computed branch relative base");
    }
    const s64 offset =
        -s64{LoweringState::AddressOf(static_cast<u32>(s.result.instructions.size()))} - 8;
    if (offset < -0x800000) return s.Fail("native computed branch range");
    const u32 source =
        s.opcode == 0x958 ? s.UniformRegister(s.insn.Bits(24, 8)) : s.insn.Bits(24, 8);
    if (source == ~0U) return s.Fail("native uniform computed branch source");
    s.Emit(0xe25000000000000fULL | s.predicate | (u64{source} << 8) |
           ((static_cast<u64>(offset) & 0xffffff) << 20));
    s.computed_branch = true;
    return StepOutcome::Continue;
}

inline StepOutcome LowerCall(LoweringState& s) {
    if (s.native_predicate != 7 && s.insn.words[1] == 16 && s.insn.words[2] == 0x03c00000 &&
        s.index + 2 < s.code.size() && s.code[s.index + 1].Bits(0, 12) == 0x947) {
        s.relocations.push_back({static_cast<u32>(s.result.instructions.size()), s.index + 2});
        s.Emit(0xe24000000000000fULL | s.predicate);
        return StepOutcome::Continue;
    }
    u32 link = ~0U;
    std::array<bool, 256> written{};
    for (u32 prior = s.index; prior-- > 0 && s.index - prior <= 64;) {
        const Instruction& candidate = s.code[prior];
        const u32 prior_opcode = candidate.Bits(0, 12);
        if ((candidate.words[0] & ~0x00ff0000U) == 0x00007802 &&
            candidate.words[1] == (s.index + 1) * 16 && candidate.words[2] == 0xf00) {
            link = candidate.Bits(16, 8);
            break;
        }
        if (prior_opcode == 0x947 || prior_opcode == 0x949 || prior_opcode == 0x958 ||
            prior_opcode == 0x944 || prior_opcode == 0x950 || prior_opcode == 0x94d ||
            prior_opcode == 0x945 || prior_opcode == 0x941 || prior_opcode == 0x942) {
            break;
        }
        const u32 written_reg = candidate.Bits(16, 8);
        written[written_reg] = true;
        if (prior_opcode == 0x225 || prior_opcode == 0x625 || prior_opcode == 0x825) {
            written[(written_reg + 1) & 0xff] = true;
        }
    }
    if (s.main_exited || s.insn.words[0] != 0x7944 ||
        (s.insn.words[2] & ~0x3ffffU) != 0x03c00000 || link >= 250 || written[link]) {
        return s.Fail("native call linkage mode");
    }
    const s64 relative = s.DecodeBranchRelative();
    const s64 target = s64{s.index} * 16 + 16 + relative;
    if (target < 0 || target % 16) return s.Fail("native call destination alignment");
    for (size_t call = 0; call < s.call_targets.size(); ++call) {
        if (s.call_targets[call] == target / 16 && s.call_links[call] != link) {
            return s.Fail("native inconsistent call linkage");
        }
    }
    s.call_targets.push_back(static_cast<u32>(target / 16));
    s.call_links.push_back(link);
    s.relocations.push_back({static_cast<u32>(s.result.instructions.size()), target / 16, true});
    s.Emit(0xe26000000007000fULL);
    return StepOutcome::Continue;
}

inline StepOutcome LowerRet(LoweringState& s) {
    const u32 return_reg = s.insn.Bits(24, 8);
    const auto copies_link = [&](const Instruction& prior) {
        if (prior.Bits(16, 8) != return_reg || prior.Bits(12, 4) != 7) return false;
        if ((prior.words[0] & 0xff00ffffU) == 0x00007202U) {
            return prior.words[1] == *s.active_link && prior.words[2] == 0xf00;
        }
        if ((prior.words[0] & 0xff00ffffU) == 0xff007224U) {
            return prior.words[1] == 0xff && prior.words[2] == (0x078e0000U | *s.active_link);
        }
        return false;
    };
    bool linked = s.active_link && return_reg == *s.active_link;
    for (u32 prior = s.index; s.active_link && !linked && prior-- > s.active_entry;) {
        if (copies_link(s.code[prior])) {
            linked = true;
        } else if (s.code[prior].Bits(16, 8) == return_reg) {
            break;
        }
    }
    if (!s.main_exited || !linked || (s.insn.words[0] & 0x00ffffffU) != 0x00007950 ||
        return_reg >= 249 || (s.insn.words[2] & ~0x3ffffU) != 0x03c00000 ||
        !s.barrier_tokens.empty()) {
        return s.Fail("native return linkage mode");
    }
    if (s64{s.index} * 16 + 16 + s.DecodeBranchRelative() != 0) {
        return s.Fail("native return relative base");
    }
    s.Emit(0xe32000000007000fULL);
    bool complete = !s.computed_branch &&
                    std::none_of(s.relocations.begin(), s.relocations.end(),
                                 [&](const Relocation& r) { return r.target > s.index; });
    for (const u32 target : s.call_targets) complete &= target <= s.index;
    return complete ? s.Finish() : StepOutcome::Continue;
}

inline StepOutcome LowerBra(LoweringState& s) {
    const u32 mode = s.insn.Bits(32, 2);
    if (mode == 0 && s.insn.Bits(91, 1)) return s.Fail("native branch convergence mode");
    if (mode == 2) return StepOutcome::Continue;
    u64 branch_predicate = s.predicate;
    if (s.opcode == 0x947 && s.insn.Bits(87, 4) != 7) {
        if (s.insn.Bits(12, 4) != 7) {
            s.relocations.push_back(
                {static_cast<u32>(s.result.instructions.size()), s.index + 1});
            s.Emit(0xe24000000000000fULL | (u64{s.insn.Bits(12, 4) ^ 8U} << 16));
        }
        branch_predicate = u64{s.insn.Bits(87, 4)} << 16;
    } else if (s.insn.Bits(87, 4) != 7) {
        return s.Fail("native extra branch condition");
    }
    const s64 target = s64{s.index} * 16 + 16 + s.DecodeBranchRelative(true);
    if (target < 0 || target % 16) return s.Fail("native branch destination alignment");
    s.relocations.push_back({static_cast<u32>(s.result.instructions.size()), target / 16});
    s.Emit(0xe24000000000000fULL | branch_predicate);
    if (s.computed_branch && target == s64{s.index} * 16 && branch_predicate == (u64{7} << 16)) {
        return s.Finish();
    }
    return StepOutcome::Continue;
}

inline StepOutcome LowerExit(LoweringState& s) {
    if (s.insn.Bits(84, 2)) return s.Fail("native conditional/special EXIT");
    if (s.insn.Bits(87, 4) != 7) {
        if (s.native_predicate != 7) {
            s.relocations.push_back(
                {static_cast<u32>(s.result.instructions.size()), s.index + 1});
            s.Emit(0xe24000000000000fULL | (u64{s.native_predicate ^ 8U} << 16));
        }
        s.Emit(0xe30000000000000fULL | (u64{s.insn.Bits(87, 4)} << 16));
        return StepOutcome::Continue;
    }
    s.Emit(0xe30000000000000fULL | s.predicate);
    if (s.insn.Bits(12, 4) != 7) return StepOutcome::Continue;
    if (!s.barrier_tokens.empty()) return s.Fail("native unclosed reconvergence scope");
    if (s.call_targets.empty()) {
        const bool pending_branch = std::any_of(
            s.relocations.begin(), s.relocations.end(),
            [&](const Relocation& r) { return r.target > s.index; });
        return (!pending_branch && !s.computed_branch) ? s.Finish() : StepOutcome::Continue;
    }
    const bool pending_main_branch = std::any_of(
        s.relocations.begin(), s.relocations.end(),
        [&](const Relocation& r) { return !r.call && r.target > s.index; });
    if (!s.main_exited && pending_main_branch) return StepOutcome::Continue;
    if (s.main_exited) {
        bool complete = std::none_of(s.relocations.begin(), s.relocations.end(),
                                     [&](const Relocation& r) { return r.target > s.index; });
        for (const u32 target : s.call_targets) complete &= target <= s.index;
        return (complete && !s.computed_branch) ? s.Finish() : StepOutcome::Continue;
    }
    for (const u32 target : s.call_targets) {
        if (target <= s.index) return s.Fail("native call target overlaps main program");
    }
    const bool pending_branch = std::any_of(
        s.relocations.begin(), s.relocations.end(), [&](const Relocation& r) {
            return r.target > s.index &&
                   std::find(s.call_targets.begin(), s.call_targets.end(),
                             static_cast<u32>(r.target)) == s.call_targets.end();
        });
    if (!pending_branch) s.main_exited = true;
    return StepOutcome::Continue;
}

inline StepOutcome LowerAttribute(LoweringState& s) {
    if (s.insn.Bits(76, 2) || s.insn.Bits(79, 1)) {
        return s.Fail("native indexed/patch attribute access");
    }
    const u32 address = s.insn.Bits(40, 10);
    const u32 components = s.insn.Bits(74, 2) + 1;
    if (address % 4 || address + components * 4 > 0x400 || s.insn.Bits(24, 8) != 255) {
        return s.Fail("native attribute address or indexing");
    }
    if (s.opcode == 0x322 && address == 0x5c && components == 1) return StepOutcome::Continue;
    u32 value_reg = s.opcode == 0x321 ? s.DestReg() : s.insn.Bits(32, 8);
    if (value_reg == 255) {
        if (s.opcode == 0x321) return StepOutcome::Continue;
        for (u32 i = 0; i < components; ++i) s.MovImm(250 + i, 0);
        value_reg = 250;
    }
    if (value_reg + components > 255) return s.Fail("native attribute register range");
    const u32 vertex = s.opcode == 0x321 ? s.insn.Bits(32, 8) : s.insn.Bits(64, 8);
    s.Emit((s.opcode == 0x321 ? 0xefd8000000000000ULL : 0xeff0000000000000ULL) | s.predicate |
           value_reg | (u64{255} << 8) | (u64{address} << 20) | (u64{vertex} << 39) |
           (u64{components - 1} << 47));
    return StepOutcome::Continue;
}

inline StepOutcome LowerIpa(LoweringState& s) {
    if (s.opcode == 0x526) {
        const u32 index_register = s.UniformRegister(s.insn.Bits(24, 8));
        if (index_register == ~0U || s.insn.Bits(32, 8) != 255 ||
            (s.insn.Bits(76, 4) != 0 && s.insn.Bits(76, 4) != 4) || s.insn.Bits(81, 3) != 7) {
            return s.Fail("native indexed IPA mode");
        }
        if (index_register == 255) {
            s.Emit(s.Base(0xe000000000000000ULL) | (u64{255} << 8) | (u64{255} << 20) |
                   (u64{s.insn.Bits(64, 8)} << 30) | (u64{s.insn.Bits(78, 1)} << 55));
            return StepOutcome::Continue;
        }
        s.Emit(0x1c00000000000000ULL | s.predicate | 250 | (u64{index_register} << 8) |
               (u64{s.insn.Bits(64, 8) * 4} << 20));
        s.Emit(s.Base(0xe000000000000000ULL) | (u64{250} << 8) | (u64{255} << 20) |
               (u64{s.insn.Bits(64, 8)} << 30) | (u64{1} << 38) | (u64{s.insn.Bits(78, 1)} << 55));
        return StepOutcome::Continue;
    }
    if (s.insn.Bits(32, 8) != 255 || s.insn.Bits(76, 2) > 1 || s.insn.Bits(79, 1) ||
        s.insn.Bits(81, 3) != 7) {
        return s.Fail("native IPA interpolation mode");
    }
    s.Emit(s.Base(0xe000000000000000ULL) | (u64{255} << 8) | (u64{255} << 20) |
           (u64{s.insn.Bits(64, 8)} << 30) | (u64{s.insn.Bits(76, 2)} << 52) |
           (u64{s.insn.Bits(78, 1)} << 55));
    return StepOutcome::Continue;
}

inline StepOutcome LowerGeometryOut(LoweringState& s) {
    if (!s.options.geometry) return s.Fail("unsupported native opcode");
    const u32 type = s.insn.Bits(78, 2);
    if (s.insn.Bits(80, 12) || s.insn.Bits(64, 14)) return s.Fail("native OUT mode");
    const u32 a = s.insn.Bits(24, 8);
    if (type == 0) {
        if (s.dest != 255) {
            s.Emit(s.Base(0x5c98000000000000ULL) | (u64{15} << 39) | (u64{a} << 20));
        }
        return StepOutcome::Continue;
    }
    if (s.opcode == 0x324) {
        s.Emit(s.Base(0xfbe0000000000000ULL) | (u64{a} << 8) | (u64{s.insn.Bits(32, 8)} << 20) |
               (u64{type} << 39));
    } else {
        if (s.insn.words[1] >= (1U << 19)) return s.Fail("native OUT stream immediate");
        s.Emit(s.Base(0xf6e0000000000000ULL) | (u64{a} << 8) | (u64{s.insn.words[1]} << 20) |
               (u64{type} << 39));
    }
    return StepOutcome::Continue;
}

inline StepOutcome LowerIsbe(LoweringState& s) {
    if (s.options.geometry) {
        if (s.opcode != 0x923 || s.insn.Bits(75, 5) || s.insn.Bits(40, 24)) {
            return s.Fail("native geometry ISBERD mode");
        }
        if (s.dest != 255) {
            s.Emit(s.Base(0x5c98000000000000ULL) | (u64{15} << 39) |
                   (u64{s.insn.Bits(24, 8)} << 20));
        }
        return StepOutcome::Continue;
    }
    const bool write = s.opcode == 0x927;
    const u32 region = s.insn.Bits(76, 2);
    const bool output = s.insn.Bits(79, 1) != 0;
    if ((s.insn.words[2] & ~0xf800U) != 0 || (region != 0 && region != 3) || write != output ||
        (!write && region != 3) || (!write && s.dest == 255)) {
        return s.Fail("native stage buffer access mode");
    }
    s.Emit(0xefc0000000000000ULL | s.predicate | (write ? u64{s.insn.Bits(32, 8)} : s.dest) |
           (u64{s.insn.Bits(24, 8)} << 8) | (u64{s.insn.Bits(40, 24)} << 20) |
           (u64{s.insn.Bits(75, 1)} << 44) | (u64{region == 3} << 45) |
           (u64{s.insn.Bits(78, 1)} << 46) | (u64{output} << 47) | (u64{write} << 48));
    return StepOutcome::Continue;
}

inline std::optional<StepOutcome> TryLowerControlFlowOrGeometryOp(LoweringState& s) {
    switch (s.opcode) {
    case 0x918:
        if (s.insn.words[1] || s.insn.words[2]) return s.Fail("native NOP mode");
        s.Emit(0x50b0000000000f00ULL | s.predicate);
        return StepOutcome::Continue;
    case 0x95c:
        if ((s.insn.words[0] & ~0xf000U) != 0x095c || s.insn.words[1] != 4 ||
            s.insn.words[2] != 0x00300000) {
            return s.Fail("native trap mode");
        }
        s.Emit(0xe30000000000000fULL | s.predicate);
        return StepOutcome::Continue;
    case 0x95b:
        if (s.insn.words[1] || s.insn.words[2] != 0x03800000) {
            return s.Fail("native fragment discard mode");
        }
        s.Emit(0xe33000000000000fULL | s.predicate);
        return StepOutcome::Continue;
    case 0x949: case 0x958:
        return LowerBrx(s);
    case 0x944:
        return LowerCall(s);
    case 0x950:
        return LowerRet(s);
    case 0x945: case 0x941: case 0x942: case 0x948: case 0x348:
        // Reconvergence barriers and WARPSYNC are no-ops because Eden runs threads independently.
        return StepOutcome::Continue;
    case 0x947:
        return LowerBra(s);
    case 0x94d:
        return LowerExit(s);
    case 0x321: case 0x322:
        return LowerAttribute(s);
    case 0x526: case 0x326:
        return LowerIpa(s);
    case 0x324: case 0x924:
        return LowerGeometryOut(s);
    case 0x34e: {
        if (!s.options.geometry) return s.Fail("unsupported native opcode");
        if (s.insn.Bits(24, 8) || s.insn.words[1] || s.insn.words[2] || s.dest == 254 ||
            s.native_predicate != 7) {
            return s.Fail("native program counter load mode");
        }
        if (s.dest == 255) return StepOutcome::Continue;
        const u64 address = s.options.native_code_address + u64{s.index} * sizeof(Instruction);
        s.MovImm(s.DestReg(), static_cast<u32>(address));
        s.MovImm(s.DestReg() + 1, static_cast<u32>(address >> 32));
        return StepOutcome::Continue;
    }
    case 0x357:
        if (!s.options.geometry) return s.Fail("unsupported native opcode");
        if (s.insn.Bits(16, 8) || s.insn.words[1] || s.insn.words[2] || s.native_predicate != 7) {
            return s.Fail("native geometry exit setup mode");
        }
        return StepOutcome::Continue;
    case 0x957:
        if (!s.options.geometry) return s.Fail("unsupported native opcode");
        s.Emit(0x50b0000000000f00ULL | s.predicate);
        return StepOutcome::Continue;
    case 0x923: case 0x927:
        return LowerIsbe(s);
    default:
        return std::nullopt;
    }
}

} // namespace Shader::Ampere::detail
