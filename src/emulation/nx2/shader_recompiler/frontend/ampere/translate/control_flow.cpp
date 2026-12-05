// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include <algorithm>
#include <cstdint>
#include <vector>

#include "shader_recompiler/frontend/ampere/translate/control_flow.h"
#include "shader_recompiler/frontend/ampere/translate/translator.h"
#include "shader_recompiler/frontend/ir/ir_emitter.h"
#include "shader_recompiler/program_header.h"

namespace Shader::Ampere::Translate {
namespace {

using Node = IR::AbstractSyntaxNode;

void EmitExitFragment(IR::IREmitter& ir, const Environment& env) {
    const ProgramHeader sph{env.SPH()};
    IR::Reg src_reg{IR::Reg::R0};
    for (u32 render_target = 0; render_target < 8; ++render_target) {
        if (!sph.ps.HasOutputComponents(render_target)) {
            continue;
        }
        const std::array<bool, 4> mask{sph.ps.EnabledOutputComponents(render_target)};
        for (u32 component = 0; component < 4; ++component) {
            if (!mask[component]) {
                ++src_reg;
                continue;
            }
            ir.SetFragColor(render_target, component, ir.BitCast<IR::F32>(ir.GetReg(src_reg)));
            ++src_reg;
        }
    }
    if (sph.ps.omap.sample_mask != 0) {
        ir.SetSampleMask(ir.GetReg(src_reg));
    }
    if (sph.ps.omap.depth != 0) {
        ir.SetFragDepth(ir.BitCast<IR::F32>(ir.GetReg(src_reg + 1)));
    }
}

struct BranchTarget {
    bool valid{true};
    s64 target_insn{};
};

BranchTarget DecodeBranchTarget(const Instruction& insn, u32 index, bool mask_low_two_bits) {
    const u32 low = insn.words[1] & (mask_low_two_bits ? ~3U : ~0U);
    const u64 raw = low | (u64{insn.words[2] & 0x3ffffU} << 32);
    const s64 relative = static_cast<s64>(raw << 14) >> 14;
    const s64 target = s64{index} * 16 + 16 + relative;
    if (target < 0 || (target % 16) != 0) {
        return {.valid = false, .target_insn = 0};
    }
    return {.valid = true, .target_insn = target / 16};
}

struct CFContext {
    static constexpr u32 kMaxNestingDepth = 128U;

    ObjectPool<IR::Inst>& inst_pool;
    ObjectPool<IR::Block>& block_pool;
    Environment& env;
    Stage stage;
    std::span<const Instruction> code;
    std::vector<u32> loop_tail_by_header;
    IR::AbstractSyntaxList syntax_list;
    std::string fallback_reason;
    u32 fallback_offset{};
    u32 fallback_opcode{};

    bool Fail(u32 index, u32 opcode, std::string msg) {
        fallback_offset = index * 16U;
        fallback_opcode = opcode;
        fallback_reason = std::move(msg);
        return false;
    }

    IR::Block* NewBlock() {
        return block_pool.Create(inst_pool);
    }

    void EmitBlockNode(IR::Block* blk) {
        auto& node = syntax_list.emplace_back();
        node.type = Node::Type::Block;
        node.data.block = blk;
    }

    void EmitReturn() {
        syntax_list.emplace_back().type = Node::Type::Return;
    }

    void EmitIf(const IR::U1& cond, IR::Block* body, IR::Block* merge) {
        auto& n = syntax_list.emplace_back();
        n.type = Node::Type::If;
        n.data.if_node = {.cond = cond, .body = body, .merge = merge};
    }

    void EmitEndIf(IR::Block* merge) {
        auto& n = syntax_list.emplace_back();
        n.type = Node::Type::EndIf;
        n.data.end_if = {.merge = merge};
    }

    void EmitLoop(IR::Block* body, IR::Block* continue_blk, IR::Block* merge) {
        auto& n = syntax_list.emplace_back();
        n.type = Node::Type::Loop;
        n.data.loop = {.body = body, .continue_block = continue_blk, .merge = merge};
    }

    void EmitRepeat(const IR::U1& cond, IR::Block* loop_header, IR::Block* merge) {
        auto& n = syntax_list.emplace_back();
        n.type = Node::Type::Repeat;
        n.data.repeat = {.cond = cond, .loop_header = loop_header, .merge = merge};
    }

    void EmitBreak(const IR::U1& cond, IR::Block* merge, IR::Block* skip) {
        auto& n = syntax_list.emplace_back();
        n.type = Node::Type::Break;
        n.data.break_node = {.cond = cond, .merge = merge, .skip = skip};
    }

    /// Translates linear instruction range [begin, end) into `cur_block`, handling predicated
    /// side-effecting instructions, predicated early EXIT, and forward/loop structured branches.
    /// Returns the continuation block (or nullptr if control terminated in EXIT/Return).
    bool EmitRange(u32 begin, u32 end, IR::Block*& cur_block, u32 loop_header, u32 loop_end,
                   IR::Block* loop_merge, bool reaches_loop_continue, u32 depth) {
        if (depth > kMaxNestingDepth) {
            const u32 opcode = (begin < code.size()) ? code[begin].Bits(0, 12) : 0U;
            return Fail(begin, opcode, "SM86 control-flow nesting depth exceeded");
        }
        u32 idx = begin;
        while (idx < end) {
            // Check in O(1) if this instruction is the header of a natural loop whose furthest
            // back-edge falls within [idx + 1, end).
            const u32 loop_tail = loop_tail_by_header[idx];
            if (loop_tail > idx && loop_tail < end && idx != loop_header) {
                IR::Block* loop_header_blk = NewBlock();
                IR::Block* body_blk = NewBlock();
                IR::Block* cont_blk = NewBlock();
                IR::Block* merge_blk = NewBlock();
                cur_block->AddBranch(loop_header_blk);
                EmitBlockNode(cur_block);
                loop_header_blk->AddBranch(body_blk);
                EmitBlockNode(loop_header_blk);
                EmitLoop(body_blk, cont_blk, merge_blk);
                IR::Block* body_tail = body_blk;
                if (!EmitRange(idx, loop_tail + 1U, body_tail, idx, loop_tail + 1U, merge_blk,
                               true, depth + 1U)) {
                    return false;
                }
                if (body_tail != nullptr) {
                    body_tail->AddBranch(cont_blk);
                    EmitBlockNode(body_tail);
                }
                IR::IREmitter cont_ir{*cont_blk};
                const IR::U1 repeat_cond = cont_ir.ConditionRef(cont_ir.Imm1(true));
                cont_blk->AddBranch(loop_header_blk);
                cont_blk->AddBranch(merge_blk);
                EmitBlockNode(cont_blk);
                EmitRepeat(repeat_cond, loop_header_blk, merge_blk);
                cur_block = merge_blk;
                idx = loop_tail + 1U;
                continue;
            }

            const Instruction& insn = code[idx];
            const u32 opcode = insn.Bits(0, 12);

            // NOP / DEPBAR / BSYNC / BSSY (ignored in structured reconvergence-free path if forward)
            if (opcode == 0x918 || opcode == 0x91a) {
                ++idx;
                continue;
            }
            if (opcode == 0x941 || opcode == 0x945) {
                // BSYNC / BSSY: reconvergence barrier tokens; when paired with structured BRA
                // they are no-ops, otherwise fall back cleanly if needed.
                ++idx;
                continue;
            }
            if (opcode == 0x949 || opcode == 0x958 || opcode == 0x950 || opcode == 0x942 ||
                opcode == 0x946) {
                return Fail(idx, opcode, "unsupported SM86 indirect/call/return CF");
            }
            if (opcode == 0x944) {
                const bool noinc = (insn.words[2] & 0x400000U) != 0 && insn.Bits(12, 4) != 7;
                if (!noinc) {
                    return Fail(idx, opcode, "unsupported SM86 CALL");
                }
                // Treat predicated CALL.REL.NOINC as a conditional jump.
                const auto bt = DecodeBranchTarget(insn, idx, false);
                if (!bt.valid || bt.target_insn <= static_cast<s64>(idx) ||
                    bt.target_insn > static_cast<s64>(end)) {
                    return Fail(idx, opcode, "unstructured predicated CALL.REL.NOINC");
                }
                IR::IREmitter guard_ir{*cur_block};
                AmpereTranslator guard_tr{guard_ir, env, stage};
                const IR::U1 cond = guard_ir.ConditionRef(guard_tr.ReadGuard(insn.Bits(12, 4)));
                const u32 target = static_cast<u32>(bt.target_insn);
                IR::Block* then_blk = NewBlock();
                IR::Block* merge_blk = NewBlock();
                cur_block->AddBranch(then_blk);
                cur_block->AddBranch(merge_blk);
                EmitBlockNode(cur_block);
                EmitIf(cond, then_blk, merge_blk);
                IR::Block* then_tail = then_blk;
                if (!EmitRange(idx + 1U, target, then_tail, loop_header, loop_end, loop_merge,
                               false, depth + 1U)) {
                    return false;
                }
                if (then_tail != nullptr) {
                    then_tail->AddBranch(merge_blk);
                    EmitBlockNode(then_tail);
                }
                EmitEndIf(merge_blk);
                cur_block = merge_blk;
                idx = target;
                continue;
            }

            // EXIT (0x94d)
            if (opcode == 0x94d) {
                if (insn.Bits(84, 2) != 0) {
                    return Fail(idx, opcode, "unsupported special EXIT");
                }
                const u32 guard_bits = insn.Bits(12, 4);
                const u32 extra_bits = insn.Bits(87, 4);
                const bool uncond = (guard_bits == 7) && (extra_bits == 7);
                if (uncond) {
                    IR::IREmitter ir{*cur_block};
                    if (stage == Stage::Fragment) {
                        EmitExitFragment(ir, env);
                    }
                    ir.Epilogue();
                    EmitBlockNode(cur_block);
                    EmitReturn();
                    cur_block = nullptr;
                    return true;
                }
                if (guard_bits == 15 || extra_bits == 15) {
                    ++idx;
                    continue;
                }
                IR::IREmitter ir{*cur_block};
                AmpereTranslator tr{ir, env, stage};
                IR::U1 cond = tr.ReadGuard(guard_bits);
                if (extra_bits != 7) {
                    const IR::U1 extra = tr.ReadGuard(extra_bits);
                    cond = (guard_bits == 7) ? extra : ir.LogicalAnd(cond, extra);
                }
                const IR::U1 cond_ref = ir.ConditionRef(cond);
                IR::Block* exit_blk = NewBlock();
                IR::Block* cont_blk = NewBlock();
                cur_block->AddBranch(exit_blk);
                cur_block->AddBranch(cont_blk);
                EmitBlockNode(cur_block);
                EmitIf(cond_ref, exit_blk, cont_blk);
                IR::IREmitter exit_ir{*exit_blk};
                if (stage == Stage::Fragment) {
                    EmitExitFragment(exit_ir, env);
                }
                exit_ir.Epilogue();
                EmitBlockNode(exit_blk);
                EmitReturn();
                EmitEndIf(cont_blk);
                cur_block = cont_blk;
                ++idx;
                continue;
            }

            // BRA (0x947)
            if (opcode == 0x947) {
                const u32 mode = insn.Bits(32, 2);
                if (mode == 2) {
                    ++idx;
                    continue;
                }
                if (mode == 0 && insn.Bits(91, 1) != 0) {
                    return Fail(idx, opcode, "unsupported BRA convergence mode");
                }
                const auto bt = DecodeBranchTarget(insn, idx, true);
                if (!bt.valid || bt.target_insn >= static_cast<s64>(code.size())) {
                    return Fail(idx, opcode, "invalid BRA target");
                }
                const u32 target = static_cast<u32>(bt.target_insn);
                const u32 guard_bits = insn.Bits(12, 4);
                const u32 extra_bits = insn.Bits(87, 4);

                // Never-taken branch is a no-op regardless of target.
                if (guard_bits == 15U || extra_bits == 15U) {
                    ++idx;
                    continue;
                }

                // Back-edge to active loop_header
                if (loop_merge != nullptr && target == loop_header) {
                    const bool is_uncond = (guard_bits == 7U) && (extra_bits == 7U);
                    if (reaches_loop_continue && idx + 1U == loop_end) {
                        // Structured loop tail back-edge:
                        // - Unconditional tail falls through cleanly to the loop's continue block.
                        // - Conditional tail breaks when !take, else falls through to continue.
                        if (is_uncond) {
                            ++idx;
                            continue;
                        }
                        IR::IREmitter ir{*cur_block};
                        AmpereTranslator tr{ir, env, stage};
                        IR::U1 take = tr.ReadGuard(guard_bits);
                        if (extra_bits != 7U) {
                            const IR::U1 extra = tr.ReadGuard(extra_bits);
                            take = (guard_bits == 7U) ? extra : ir.LogicalAnd(take, extra);
                        }
                        const IR::U1 break_cond = ir.ConditionRef(ir.LogicalNot(take));
                        IR::Block* skip_blk = NewBlock();
                        cur_block->AddBranch(loop_merge);
                        cur_block->AddBranch(skip_blk);
                        EmitBlockNode(cur_block);
                        EmitBreak(break_cond, loop_merge, skip_blk);
                        cur_block = skip_blk;
                        ++idx;
                        continue;
                    }
                    if (reaches_loop_continue && !is_uncond && idx + 1U < loop_end) {
                        // Mid-body conditional continue (`if (take) continue;`):
                        // Guard the remainder [idx + 1, end) with `if (!take)` so taking the
                        // branch skips directly to merge_blk, which flows into the continue block.
                        IR::IREmitter ir{*cur_block};
                        AmpereTranslator tr{ir, env, stage};
                        IR::U1 take = tr.ReadGuard(guard_bits);
                        if (extra_bits != 7U) {
                            const IR::U1 extra = tr.ReadGuard(extra_bits);
                            take = (guard_bits == 7U) ? extra : ir.LogicalAnd(take, extra);
                        }
                        const IR::U1 skip_continue = ir.ConditionRef(ir.LogicalNot(take));
                        IR::Block* then_blk = NewBlock();
                        IR::Block* merge_blk = NewBlock();
                        cur_block->AddBranch(then_blk);
                        cur_block->AddBranch(merge_blk);
                        EmitBlockNode(cur_block);
                        EmitIf(skip_continue, then_blk, merge_blk);
                        IR::Block* then_tail = then_blk;
                        if (!EmitRange(idx + 1U, end, then_tail, loop_header, loop_end, loop_merge,
                                       true, depth + 1U)) {
                            return false;
                        }
                        if (then_tail != nullptr) {
                            then_tail->AddBranch(merge_blk);
                            EmitBlockNode(then_tail);
                        }
                        EmitEndIf(merge_blk);
                        cur_block = merge_blk;
                        return true;
                    }
                    return Fail(idx, opcode,
                                is_uncond
                                    ? "mid-body unconditional continue requires structured CFG fallback"
                                    : "nested conditional continue requires structured CFG fallback");
                }

                // Loop exit break: only when targeting the enclosing loop's merge PC (`loop_end`),
                // never an inner `if`'s narrower `end`.
                if (loop_merge != nullptr && target == loop_end) {
                    IR::IREmitter ir{*cur_block};
                    AmpereTranslator tr{ir, env, stage};
                    IR::U1 take = tr.ReadGuard(guard_bits);
                    if (extra_bits != 7U) {
                        const IR::U1 extra = tr.ReadGuard(extra_bits);
                        take = (guard_bits == 7U) ? extra : ir.LogicalAnd(take, extra);
                    }
                    const IR::U1 break_cond = ir.ConditionRef(take);
                    IR::Block* skip_blk = NewBlock();
                    cur_block->AddBranch(loop_merge);
                    cur_block->AddBranch(skip_blk);
                    EmitBlockNode(cur_block);
                    EmitBreak(break_cond, loop_merge, skip_blk);
                    cur_block = skip_blk;
                    ++idx;
                    continue;
                }

                // Natural loop detection: backward branch to `target < idx` inside [begin, end)
                if (target <= idx && target >= begin) {
                    return Fail(idx, opcode, "nested/inner back-edge requires loop structuring");
                }

                // Forward branch within [idx + 1, end]
                if (target > idx && target <= end) {
                    if (guard_bits == 7U && extra_bits == 7U) {
                        // Unconditional forward skip (often dead padding or else-skip)
                        idx = target;
                        continue;
                    }
                    // Conditional forward branch: if (!cond) { [idx+1, target) }
                    IR::IREmitter ir{*cur_block};
                    AmpereTranslator tr{ir, env, stage};
                    IR::U1 skip_cond = tr.ReadGuard(guard_bits);
                    if (extra_bits != 7U) {
                        const IR::U1 extra = tr.ReadGuard(extra_bits);
                        skip_cond = (guard_bits == 7U) ? extra : ir.LogicalAnd(skip_cond, extra);
                    }
                    const IR::U1 enter_cond = ir.ConditionRef(ir.LogicalNot(skip_cond));
                    IR::Block* then_blk = NewBlock();
                    IR::Block* merge_blk = NewBlock();
                    cur_block->AddBranch(then_blk);
                    cur_block->AddBranch(merge_blk);
                    EmitBlockNode(cur_block);
                    EmitIf(enter_cond, then_blk, merge_blk);
                    IR::Block* then_tail = then_blk;
                    if (!EmitRange(idx + 1U, target, then_tail, loop_header, loop_end, loop_merge,
                                   false, depth + 1U)) {
                        return false;
                    }
                    if (then_tail != nullptr) {
                        then_tail->AddBranch(merge_blk);
                        EmitBlockNode(then_tail);
                    }
                    EmitEndIf(merge_blk);
                    cur_block = merge_blk;
                    idx = target;
                    continue;
                }

                return Fail(idx, opcode, "unstructured BRA target outside scope");
            }

            // Predicated side-effecting instruction: wrap in mini If(guard) { insn } EndIf
            const u32 guard_bits = insn.Bits(12, 4);
            if (guard_bits != 7 && AmpereTranslator::HasSideEffects(opcode)) {
                if (guard_bits == 15) {
                    ++idx;
                    continue;
                }
                IR::IREmitter guard_ir{*cur_block};
                AmpereTranslator guard_tr{guard_ir, env, stage};
                const IR::U1 cond = guard_ir.ConditionRef(guard_tr.ReadGuard(guard_bits));
                IR::Block* then_blk = NewBlock();
                IR::Block* merge_blk = NewBlock();
                cur_block->AddBranch(then_blk);
                cur_block->AddBranch(merge_blk);
                EmitBlockNode(cur_block);
                EmitIf(cond, then_blk, merge_blk);

                Instruction unpred = insn;
                unpred.words[0] = (unpred.words[0] & ~(0xfU << 12)) | (7U << 12);
                IR::IREmitter then_ir{*then_blk};
                AmpereTranslator then_tr{then_ir, env, stage};
                const auto res = then_tr.Translate(unpred, idx);
                if (!res.ok) {
                    return Fail(idx, opcode, res.reason);
                }
                if (res.is_kill) {
                    then_blk->AddBranch(merge_blk);
                    EmitBlockNode(then_blk);
                } else {
                    then_blk->AddBranch(merge_blk);
                    EmitBlockNode(then_blk);
                }
                EmitEndIf(merge_blk);
                cur_block = merge_blk;
                ++idx;
                continue;
            }

            // Regular instruction in cur_block
            IR::IREmitter ir{*cur_block};
            AmpereTranslator tr{ir, env, stage};
            const auto res = tr.Translate(insn, idx);
            if (!res.ok) {
                return Fail(idx, opcode, res.reason);
            }
            ++idx;
        }
        return true;
    }
};

} // namespace

ControlFlowResult BuildNativeSyntaxList(ObjectPool<IR::Inst>& inst_pool,
                                        ObjectPool<IR::Block>& block_pool, Environment& env,
                                        Stage stage, std::span<const Instruction> code) {
    ControlFlowResult out;
    if (code.empty()) {
        out.fallback_reason = "empty SM86 program";
        return out;
    }

    // Precompute furthest backward BRA index targeting each header instruction in O(n).
    std::vector<u32> loop_tail_by_header(code.size(), 0U);
    for (u32 i = 0; i < static_cast<u32>(code.size()); ++i) {
        if (code[i].Bits(0, 12) != 0x947U) {
            continue;
        }
        const u32 mode = code[i].Bits(32, 2);
        const u32 guard_bits = code[i].Bits(12, 4);
        const u32 extra_bits = code[i].Bits(87, 4);
        if (mode == 2U || guard_bits == 15U || extra_bits == 15U) {
            continue;
        }
        const auto bt = DecodeBranchTarget(code[i], i, true);
        if (bt.valid && bt.target_insn >= 0 && bt.target_insn < static_cast<s64>(i)) {
            const u32 target = static_cast<u32>(bt.target_insn);
            loop_tail_by_header[target] = (std::max)(loop_tail_by_header[target], i);
        }
    }

    CFContext ctx{inst_pool, block_pool, env, stage, code, std::move(loop_tail_by_header)};
    IR::Block* entry = ctx.NewBlock();
    IR::IREmitter{*entry}.Prologue();
    IR::Block* tail = entry;
    if (!ctx.EmitRange(0U, static_cast<u32>(code.size()), tail, UINT32_MAX, UINT32_MAX, nullptr,
                       false, 0U)) {
        out.fallback_reason = std::move(ctx.fallback_reason);
        out.fallback_offset = ctx.fallback_offset;
        out.fallback_opcode = ctx.fallback_opcode;
        return out;
    }
    if (tail != nullptr) {
        IR::IREmitter tail_ir{*tail};
        if (stage == Stage::Fragment) {
            EmitExitFragment(tail_ir, env);
        }
        tail_ir.Epilogue();
        ctx.EmitBlockNode(tail);
        ctx.EmitReturn();
    }

    out.ok = true;
    out.syntax_list = std::move(ctx.syntax_list);
    return out;
}

} // namespace Shader::Ampere::Translate
