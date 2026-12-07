// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include <algorithm>
#include <array>
#include <cstdint>
#include <limits>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include <boost/container/small_vector.hpp>
#include <boost/intrusive/list.hpp>
#include <boost/intrusive/set.hpp>

#include "common/container/unordered_map.h"
#include "shader_recompiler/frontend/ampere/translate/control_flow.h"
#include "shader_recompiler/frontend/ampere/translate/translator.h"
#include "shader_recompiler/frontend/ir/condition.h"
#include "shader_recompiler/frontend/ir/ir_emitter.h"
#include "shader_recompiler/frontend/ir/reg.h"
#include "shader_recompiler/program_header.h"
#include "video_core/mkw_wave_workaround.h"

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
    const s64 relative = detail::DecodeBranchRelative(insn, mask_low_two_bits);
    const s64 target = s64{index} * 16 + 16 + relative;
    if (target < 0 || (target % 16) != 0) {
        return {.valid = false, .target_insn = 0};
    }
    return {.valid = true, .target_insn = target / 16};
}

bool IsControlFlowNoOp(u32 opcode) noexcept {
    switch (opcode) {
    case 0x918: // NOP
    case 0x91a: // DEPBAR
    case 0x941: // BSYNC
    case 0x945: // BSSY
    case 0x942: // BREAK / reconvergence token
    case 0x948: // WARPSYNC
    case 0x348: // WARPSYNC
    case 0x946: // Reconvergence no-op
        return true;
    default:
        return false;
    }
}

u32 RemapCbufBank(u32 bank) noexcept {
    return bank == 24U ? 17U : bank;
}

IR::Condition MakeGuardCondition(u32 guard_bits) noexcept {
    const u32 id = guard_bits & 7U;
    const bool neg = (guard_bits & 8U) != 0U;
    if (id == 7U) {
        return IR::Condition{!neg};
    }
    return IR::Condition{static_cast<IR::Pred>(id), neg};
}

void EmitMkwZeroDepthFallback(IR::IREmitter& ir) {
    // At this point R8=(water-ground)*20, R9=water and R4=saturate(R8).
    // Both R8 and R9 zero identifies the entirely empty pair, including neither
    // real shallows (equal nonzero heights) nor dry ground (negative depth).
    const IR::U32 both{ir.BitwiseOr(ir.GetReg(IR::Reg::R8), ir.GetReg(IR::Reg::R9))};
    const IR::U1 empty{ir.IEqual(both, ir.Imm32(0U))};
    const IR::U32 patched{ir.Select(empty, ir.Imm32(0x3f800000U), ir.GetReg(IR::Reg::R4))};
    ir.SetReg(IR::Reg::R4, patched);
}

// ============================================================================
// Fast Linear Structured Pass (acyclic + natural loops)
// ============================================================================

struct CFContext {
    static constexpr u32 kMaxNestingDepth = 128U;

    ObjectPool<IR::Inst>& inst_pool;
    ObjectPool<IR::Block>& block_pool;
    Environment& env;
    Stage stage;
    std::span<const Instruction> code;
    std::vector<u32> loop_tail_by_header;
    bool apply_mkw_zero_depth_fallback{VideoCommon::ShouldApplyMkwZeroDepthFallback(code)};
    IR::AbstractSyntaxList syntax_list;
    std::string fallback_reason;
    u32 fallback_offset{};
    u32 fallback_opcode{};
    bool needs_cfg_fallback{false};

    bool Fail(u32 index, u32 opcode, std::string msg, bool cfg_fallback = false) {
        fallback_offset = index * 16U;
        fallback_opcode = opcode;
        fallback_reason = std::move(msg);
        needs_cfg_fallback = cfg_fallback;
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

    IR::U1 EvalCombinedGuard(IR::Block* blk, u32 guard_bits, u32 extra_bits,
                             bool negate = false) const {
        IR::IREmitter ir{*blk};
        AmpereTranslator tr{ir, env, stage};
        IR::U1 cond = tr.ReadGuard(guard_bits);
        if (extra_bits != 7U) {
            const IR::U1 extra = tr.ReadGuard(extra_bits);
            cond = (guard_bits == 7U) ? extra : ir.LogicalAnd(cond, extra);
        }
        return ir.ConditionRef(negate ? ir.LogicalNot(cond) : cond);
    }

    void EmitExitBlock(IR::Block*& blk) {
        IR::IREmitter ir{*blk};
        if (stage == Stage::Fragment) {
            EmitExitFragment(ir, env);
        }
        ir.Epilogue();
        EmitBlockNode(blk);
        EmitReturn();
        blk = nullptr;
    }

    void EmitLoopBreak(IR::Block*& cur_block, const IR::U1& break_cond, IR::Block* loop_merge) {
        IR::Block* skip_blk = NewBlock();
        cur_block->AddBranch(loop_merge);
        cur_block->AddBranch(skip_blk);
        EmitBlockNode(cur_block);
        EmitBreak(break_cond, loop_merge, skip_blk);
        cur_block = skip_blk;
    }

    template <typename EmitBody>
    bool EmitStructuredIf(IR::Block*& cur_block, const IR::U1& cond, EmitBody&& emit_body) {
        IR::Block* then_blk = NewBlock();
        IR::Block* merge_blk = NewBlock();
        cur_block->AddBranch(then_blk);
        cur_block->AddBranch(merge_blk);
        EmitBlockNode(cur_block);
        EmitIf(cond, then_blk, merge_blk);
        IR::Block* then_tail = then_blk;
        if (!emit_body(then_tail)) {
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

    bool EmitRange(u32 begin, u32 end, IR::Block*& cur_block, u32 loop_header, u32 loop_end,
                   IR::Block* loop_merge, bool reaches_loop_continue, u32 depth) {
        if (depth > kMaxNestingDepth) {
            const u32 opcode = (begin < code.size()) ? code[begin].Bits(0, 12) : 0U;
            return Fail(begin, opcode, "SM86 control-flow nesting depth exceeded", true);
        }
        u32 idx = begin;
        while (idx < end) {
            const u32 loop_tail =
                idx < loop_tail_by_header.size() ? loop_tail_by_header[idx] : 0U;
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

            if (IsControlFlowNoOp(opcode)) {
                ++idx;
                continue;
            }
            if (opcode == 0x949 || opcode == 0x958 || opcode == 0x950) {
                return Fail(idx, opcode, "indirect/return CF requires CFG structurizer", true);
            }
            if (opcode == 0x944) {
                const bool noinc = (insn.words[2] & 0x400000U) != 0 && insn.Bits(12, 4) != 7;
                if (!noinc) {
                    return Fail(idx, opcode, "CALL requires CFG structurizer", true);
                }
                const auto bt = DecodeBranchTarget(insn, idx, false);
                if (!bt.valid || bt.target_insn <= static_cast<s64>(idx) ||
                    bt.target_insn > static_cast<s64>(end)) {
                    return Fail(idx, opcode, "unstructured predicated CALL.REL.NOINC", true);
                }
                const IR::U1 cond = EvalCombinedGuard(cur_block, insn.Bits(12, 4), 7U, true);
                const u32 target = static_cast<u32>(bt.target_insn);
                if (!EmitStructuredIf(cur_block, cond, [&](IR::Block*& then_tail) {
                        return EmitRange(idx + 1U, target, then_tail, loop_header, loop_end,
                                         loop_merge, false, depth + 1U);
                    })) {
                    return false;
                }
                idx = target;
                continue;
            }

            // EXIT (0x94d) or TRAP (0x95c)
            if (opcode == 0x94d || opcode == 0x95c) {
                if (opcode == 0x94d && insn.Bits(84, 2) != 0) {
                    return Fail(idx, opcode, "unsupported special EXIT");
                }
                const u32 guard_bits = insn.Bits(12, 4);
                const u32 extra_bits = opcode == 0x94d ? insn.Bits(87, 4) : 7U;
                const bool uncond = (guard_bits == 7) && (extra_bits == 7);
                if (uncond) {
                    EmitExitBlock(cur_block);
                    return true;
                }
                if (guard_bits == 15 || extra_bits == 15) {
                    ++idx;
                    continue;
                }
                const IR::U1 cond_ref = EvalCombinedGuard(cur_block, guard_bits, extra_bits);
                EmitStructuredIf(cur_block, cond_ref, [&](IR::Block*& exit_blk) {
                    EmitExitBlock(exit_blk);
                    return true;
                });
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

                if (guard_bits == 15U || extra_bits == 15U) {
                    ++idx;
                    continue;
                }

                if (loop_merge != nullptr && target == loop_header) {
                    const bool is_uncond = (guard_bits == 7U) && (extra_bits == 7U);
                    if (reaches_loop_continue && idx + 1U == loop_end) {
                        if (is_uncond) {
                            ++idx;
                            continue;
                        }
                        const IR::U1 break_cond =
                            EvalCombinedGuard(cur_block, guard_bits, extra_bits, true);
                        EmitLoopBreak(cur_block, break_cond, loop_merge);
                        ++idx;
                        continue;
                    }
                    if (reaches_loop_continue && !is_uncond && idx + 1U < loop_end) {
                        const IR::U1 skip_continue =
                            EvalCombinedGuard(cur_block, guard_bits, extra_bits, true);
                        return EmitStructuredIf(cur_block, skip_continue, [&](IR::Block*& then_tail) {
                            return EmitRange(idx + 1U, end, then_tail, loop_header, loop_end,
                                             loop_merge, true, depth + 1U);
                        });
                    }
                    return Fail(idx, opcode,
                                is_uncond
                                    ? "mid-body unconditional continue requires structured CFG fallback"
                                    : "nested conditional continue requires structured CFG fallback",
                                true);
                }

                if (loop_merge != nullptr && target == loop_end) {
                    const IR::U1 break_cond = EvalCombinedGuard(cur_block, guard_bits, extra_bits);
                    EmitLoopBreak(cur_block, break_cond, loop_merge);
                    ++idx;
                    continue;
                }

                if (target <= idx && target >= begin) {
                    return Fail(idx, opcode, "nested/inner back-edge requires loop structuring",
                                true);
                }

                if (target > idx && target <= end) {
                    if (guard_bits == 7U && extra_bits == 7U) {
                        idx = target;
                        continue;
                    }
                    const IR::U1 enter_cond =
                        EvalCombinedGuard(cur_block, guard_bits, extra_bits, true);
                    if (!EmitStructuredIf(cur_block, enter_cond, [&](IR::Block*& then_tail) {
                            return EmitRange(idx + 1U, target, then_tail, loop_header, loop_end,
                                             loop_merge, false, depth + 1U);
                        })) {
                        return false;
                    }
                    idx = target;
                    continue;
                }

                return Fail(idx, opcode, "unstructured BRA target outside scope", true);
            }

            if (apply_mkw_zero_depth_fallback &&
                idx == VideoCommon::MKW_ZERO_DEPTH_FALLBACK_INSN_INDEX) {
                IR::IREmitter mkw_ir{*cur_block};
                EmitMkwZeroDepthFallback(mkw_ir);
            }

            const u32 guard_bits = insn.Bits(12, 4);
            if (guard_bits != 7 && AmpereTranslator::HasSideEffects(opcode)) {
                if (guard_bits == 15) {
                    ++idx;
                    continue;
                }
                const IR::U1 cond = EvalCombinedGuard(cur_block, guard_bits, 7U);
                if (!EmitStructuredIf(cur_block, cond, [&](IR::Block*& then_blk) {
                        Instruction unpred = insn;
                        unpred.words[0] = (unpred.words[0] & ~(0xfU << 12)) | (7U << 12);
                        IR::IREmitter then_ir{*then_blk};
                        AmpereTranslator then_tr{then_ir, env, stage};
                        const auto res = then_tr.Translate(unpred, idx);
                        if (!res.ok) {
                            return Fail(idx, opcode, res.reason);
                        }
                        return true;
                    })) {
                    return false;
                }
                ++idx;
                continue;
            }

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

// ============================================================================
// Full SM86 CFG + GotoPass + BuildASL Structurizer
// ============================================================================

namespace Flow {

using FunctionId = size_t;

struct Location {
    u32 index{};
    bool is_virtual{false};

    auto operator<=>(const Location& rhs) const noexcept {
        if (index != rhs.index) {
            return index <=> rhs.index;
        }
        // Virtual location precedes the real location at the same index.
        return (!is_virtual) <=> (!rhs.is_virtual);
    }

    bool operator==(const Location& rhs) const noexcept = default;

    [[nodiscard]] Location Virtual() const noexcept {
        return {index, true};
    }

    [[nodiscard]] Location operator+(u32 delta) const noexcept {
        return {index + delta, false};
    }

    Location& operator++() noexcept {
        ++index;
        return *this;
    }
};

enum class EndClass {
    Branch,
    IndirectBranch,
    Call,
    Exit,
    Return,
    Kill,
};

struct Block;

struct IndirectBranch {
    Block* block{};
    u32 byte_offset{};
};

struct Block : boost::intrusive::set_base_hook<
                   boost::intrusive::link_mode<boost::intrusive::normal_link>> {
    [[nodiscard]] bool Contains(Location pc) const noexcept {
        return pc >= begin && pc < end;
    }

    bool operator<(const Block& rhs) const noexcept {
        return begin < rhs.begin;
    }

    Location begin;
    Location end;
    EndClass end_class{EndClass::Branch};
    IR::Condition cond{true};
    std::optional<IR::Condition> extra_cond;
    Block* branch_true{};
    Block* branch_false{};
    FunctionId function_call{};
    Block* return_block{};
    IR::Reg branch_reg{};
    bool branch_reg_is_zero{false};
    s32 branch_offset{};
    std::vector<IndirectBranch> indirect_branches;
};

struct Label {
    Location address;
    Block* block{};
};

struct Function {
    explicit Function(ObjectPool<Block>& block_pool, Location start_address)
        : entrypoint{start_address} {
        Label& label = labels.emplace_back();
        label.address = start_address;
        label.block = block_pool.Create(Block{});
        label.block->begin = start_address;
        label.block->end = start_address;
        label.block->end_class = EndClass::Branch;
        label.block->cond = IR::Condition{true};
    }

    Location entrypoint;
    boost::container::small_vector<Label, 16> labels;
    boost::intrusive::set<Block> blocks;
};

struct Compare {
    bool operator()(const Block& lhs, Location rhs) const noexcept {
        return lhs.begin < rhs;
    }
    bool operator()(Location lhs, const Block& rhs) const noexcept {
        return lhs < rhs.begin;
    }
    bool operator()(const Block& lhs, const Block& rhs) const noexcept {
        return lhs.begin < rhs.begin;
    }
};

struct IndirectBranchTableInfo {
    u32 cbuf_index{};
    u32 cbuf_offset{};
    u32 num_entries{};
    s32 branch_offset{};
    IR::Reg branch_reg{};
    bool branch_reg_is_zero{false};
};

std::optional<IndirectBranchTableInfo> TrackIndirectBranchTable(std::span<const Instruction> code,
                                                                u32 brx_idx, u32 block_begin,
                                                                std::string* out_diag = nullptr) {
    const Instruction& brx_insn = code[brx_idx];
    const u32 brx_opcode = brx_insn.Bits(0, 12);
    if (brx_opcode != 0x949U && brx_opcode != 0x958U) {
        return std::nullopt;
    }
    const bool is_uniform = brx_opcode == 0x958U;
    const u32 brx_src_reg = is_uniform ? brx_insn.Bits(24, 6) : brx_insn.Bits(24, 8);
    const s64 relative = detail::DecodeBranchRelative(brx_insn, false);
    const s64 branch_base = s64{brx_idx} * 16 + 16 + relative;
    if (branch_base < std::numeric_limits<s32>::min() ||
        branch_base > std::numeric_limits<s32>::max()) {
        if (out_diag) {
            *out_diag = "BRX branch_base out of s32 range";
        }
        return std::nullopt;
    }

    const u32 search_floor = (brx_idx > 64U) ? (std::min)(block_begin, brx_idx - 64U) : 0U;

    const auto match_mov = [&](const Instruction& insn, u32 target_reg, bool uniform_reg,
                               u32& out_src_reg) -> bool {
        const u32 op = insn.Bits(0, 12);
        const u32 dst = uniform_reg ? insn.Bits(16, 6) : insn.Bits(16, 8);
        if (dst != target_reg) {
            return false;
        }
        if (uniform_reg) {
            if (op == 0xc82U) {
                out_src_reg = insn.Bits(32, 6);
                return true;
            }
            if (op == 0x282U && insn.Bits(9, 3) == 1U) {
                out_src_reg = insn.Bits(32, 6);
                return true;
            }
            return false;
        }
        if (op == 0x202U && (insn.Bits(9, 3) == 1U || insn.Bits(9, 3) == 7U)) {
            out_src_reg = insn.Bits(32, 8);
            return true;
        }
        return false;
    };

    const auto is_ldc = [&](const Instruction& insn, u32 target_reg) -> bool {
        const u32 op = insn.Bits(0, 12);
        if (is_uniform) {
            if (op != 0xab9U && op != 0xabbU) {
                return false;
            }
            return insn.Bits(16, 6) == target_reg && insn.Bits(73, 3) == 4U;
        }
        return op == 0xb82U && insn.Bits(16, 8) == target_reg && insn.Bits(73, 3) == 4U;
    };

    const auto match_scale2 = [&](const Instruction& insn, u32 target_reg, bool uniform_reg,
                                  u32& out_src_reg, s32& out_extra_offset) -> bool {
        const u32 op = insn.Bits(0, 12);
        const u32 dst = uniform_reg ? insn.Bits(16, 6) : insn.Bits(16, 8);
        if (dst != target_reg) {
            return false;
        }
        out_extra_offset = 0;
        if (uniform_reg) {
            if (op == 0x299U || op == 0x899U || op == 0xa99U) {
                const u32 form = insn.Bits(9, 3);
                if (form == 4U && insn.Bits(76, 1) == 0U && insn.Bits(80, 1) == 0U &&
                    (insn.words[1] & 31U) == 2U) {
                    out_src_reg = insn.Bits(24, 6);
                    return true;
                }
            }
            if (op == 0x291U || op == 0x891U || op == 0xa91U) {
                if (insn.Bits(80, 1) == 0U && insn.Bits(75, 5) == 2U) {
                    out_src_reg = insn.Bits(24, 6);
                    if (op == 0x891U) {
                        out_extra_offset = static_cast<s32>(insn.words[1]);
                    }
                    return true;
                }
            }
            return false;
        }
        if (op == 0x219U || op == 0x419U || op == 0x819U || op == 0xa19U) {
            const u32 form = insn.Bits(9, 3);
            if (form == 4U && insn.Bits(76, 1) == 0U && insn.Bits(80, 1) == 0U &&
                (insn.words[1] & 31U) == 2U) {
                out_src_reg = insn.Bits(24, 8);
                return true;
            }
        }
        if (op == 0x211U || op == 0x411U || op == 0x811U || op == 0xa11U) {
            if (insn.Bits(80, 1) == 0U && insn.Bits(75, 5) == 2U) {
                out_src_reg = insn.Bits(24, 8);
                if (op == 0x811U) {
                    out_extra_offset = static_cast<s32>(insn.words[1]);
                }
                return true;
            }
        }
        if (op == 0x824U && insn.words[1] == 4U && insn.Bits(64, 8) == 255U) {
            out_src_reg = insn.Bits(24, 8);
            return true;
        }
        return false;
    };

    const auto match_imnmx_imm = [&](const Instruction& insn, u32 target_reg,
                                     u32& out_max_val) -> bool {
        const u32 op = insn.Bits(0, 12);
        if (op != 0x817U) {
            return false;
        }
        if (insn.Bits(16, 8) != target_reg || insn.Bits(9, 3) != 4U ||
            insn.Bits(87, 4) != 7U) {
            return false;
        }
        const s32 max_signed = static_cast<s32>(insn.words[1]);
        if (max_signed < 0) {
            return false;
        }
        out_max_val = static_cast<u32>(max_signed);
        return true;
    };

    auto diag_tail = [&]() -> std::string {
        std::string s;
        const u32 start = brx_idx > 6U ? brx_idx - 6U : 0U;
        for (u32 i = start; i <= brx_idx; ++i) {
            if (!s.empty()) {
                s += ',';
            }
            s += fmt::format("{:#x}", code[i].Bits(0, 12));
        }
        return s;
    };

    u32 pos = brx_idx;
    u32 tracked_ldc_reg = brx_src_reg;
    std::optional<Instruction> ldc_insn;
    while (pos > search_floor) {
        --pos;
        if (is_ldc(code[pos], tracked_ldc_reg)) {
            ldc_insn = code[pos];
            break;
        }
        u32 next_reg = 0;
        if (match_mov(code[pos], tracked_ldc_reg, is_uniform, next_reg)) {
            tracked_ldc_reg = next_reg;
        }
    }
    if (!ldc_insn) {
        if (out_diag) {
            *out_diag = fmt::format("failed to resolve BRX jump table (no LDC for R{}; ops=[{}])",
                                    brx_src_reg, diag_tail());
        }
        return std::nullopt;
    }

    const u32 bank = RemapCbufBank(ldc_insn->Bits(54, 5));
    if (bank >= 18U) {
        return std::nullopt;
    }
    u32 cbuf_offset = ldc_insn->Bits(38, 16);
    const u32 ldc_idx_reg = is_uniform ? ldc_insn->Bits(24, 6) : ldc_insn->Bits(24, 8);

    u32 tracked_scale_reg = ldc_idx_reg;
    u32 table_idx_reg = 0U;
    s32 scale_extra_offset = 0;
    bool found_scale = false;
    while (pos > search_floor) {
        --pos;
        if (match_scale2(code[pos], tracked_scale_reg, is_uniform, table_idx_reg,
                         scale_extra_offset)) {
            found_scale = true;
            break;
        }
        u32 next_reg = 0;
        if (match_mov(code[pos], tracked_scale_reg, is_uniform, next_reg)) {
            tracked_scale_reg = next_reg;
        }
    }
    if (!found_scale) {
        if (out_diag) {
            *out_diag = fmt::format(
                "failed to resolve BRX jump table (no scale2 for {}; ops=[{}])",
                ldc_idx_reg, diag_tail());
        }
        return std::nullopt;
    }
    const s64 total_off = s64{cbuf_offset} + scale_extra_offset;
    if (total_off < 0 || total_off > 0xffff) {
        return std::nullopt;
    }
    cbuf_offset = static_cast<u32>(total_off);

    u32 tracked_clamp_reg = table_idx_reg;
    bool clamp_is_uniform = is_uniform;
    u32 max_val = 0U;
    bool found_imnmx = false;
    while (pos > search_floor) {
        --pos;
        if (!clamp_is_uniform && match_imnmx_imm(code[pos], tracked_clamp_reg, max_val)) {
            found_imnmx = true;
            break;
        }
        if (clamp_is_uniform && code[pos].Bits(0, 12) == 0x3c2U &&
            code[pos].Bits(16, 6) == tracked_clamp_reg) {
            tracked_clamp_reg = code[pos].Bits(24, 8);
            clamp_is_uniform = false;
            continue;
        }
        u32 next_reg = 0;
        if (match_mov(code[pos], tracked_clamp_reg, clamp_is_uniform, next_reg)) {
            tracked_clamp_reg = next_reg;
        }
    }
    if (!found_imnmx || max_val >= 4096U) {
        if (out_diag) {
            *out_diag = fmt::format(
                "failed to resolve BRX jump table (no IMNMX for R{}; ops=[{}])",
                table_idx_reg, diag_tail());
        }
        return std::nullopt;
    }

    const bool is_zero = is_uniform ? (brx_src_reg >= 63U) : (brx_src_reg >= 255U);
    const IR::Reg br_reg =
        is_uniform ? IR::UniformReg(brx_src_reg & 63U) : static_cast<IR::Reg>(brx_src_reg);

    return IndirectBranchTableInfo{
        .cbuf_index = bank,
        .cbuf_offset = cbuf_offset,
        .num_entries = max_val + 1U,
        .branch_offset = static_cast<s32>(branch_base),
        .branch_reg = br_reg,
        .branch_reg_is_zero = is_zero,
    };
}

class CFG {
    enum class AnalysisState {
        Branch,
        Continue,
    };

public:
    CFG(Environment& env_, ObjectPool<Block>& block_pool_, std::span<const Instruction> code_)
        : env{env_}, block_pool{block_pool_}, code{code_} {
        functions.emplace_back(block_pool, Location{0U, false});
        for (FunctionId function_id = 0; function_id < functions.size(); ++function_id) {
            while (!functions[function_id].labels.empty()) {
                Label label = functions[function_id].labels.back();
                functions[function_id].labels.pop_back();
                if (!AnalyzeLabel(function_id, label)) {
                    return;
                }
            }
        }
        ok = true;
    }

    [[nodiscard]] bool Ok() const noexcept {
        return ok;
    }
    [[nodiscard]] const std::string& ErrorReason() const noexcept {
        return error_reason;
    }
    [[nodiscard]] u32 ErrorOffset() const noexcept {
        return error_offset;
    }
    [[nodiscard]] u32 ErrorOpcode() const noexcept {
        return error_opcode;
    }
    [[nodiscard]] std::span<Function> Functions() noexcept {
        return {functions.data(), functions.size()};
    }

private:
    bool Fail(u32 index, u32 opcode, std::string reason) {
        ok = false;
        error_offset = index * 16U;
        error_opcode = opcode;
        error_reason = std::move(reason);
        return false;
    }

    static void Split(Block* old_block, Block* new_block, Location pc) {
        *new_block = Block{};
        new_block->begin = pc;
        new_block->end = old_block->end;
        new_block->end_class = old_block->end_class;
        new_block->cond = old_block->cond;
        new_block->extra_cond = old_block->extra_cond;
        new_block->branch_true = old_block->branch_true;
        new_block->branch_false = old_block->branch_false;
        new_block->function_call = old_block->function_call;
        new_block->return_block = old_block->return_block;
        new_block->branch_reg = old_block->branch_reg;
        new_block->branch_reg_is_zero = old_block->branch_reg_is_zero;
        new_block->branch_offset = old_block->branch_offset;
        new_block->indirect_branches = std::move(old_block->indirect_branches);

        const Location old_begin = old_block->begin;
        *old_block = Block{};
        old_block->begin = old_begin;
        old_block->end = pc;
        old_block->end_class = EndClass::Branch;
        old_block->cond = IR::Condition{true};
        old_block->branch_true = new_block;
        old_block->branch_false = nullptr;
    }

    bool InspectVisitedBlocks(FunctionId function_id, const Label& label, bool& was_visited) {
        const Location pc = label.address;
        Function& function = functions[function_id];
        auto it = function.blocks.upper_bound(pc, Compare{});
        if (it == function.blocks.begin() || !std::prev(it)->Contains(pc)) {
            was_visited = false;
            return true;
        }
        --it;
        Block* const visited_block = &*it;
        if (visited_block->begin == pc) {
            return Fail(pc.index, code[pc.index].Bits(0, 12), "dangling block in SM86 CFG");
        }
        Block* const new_block = label.block;
        Split(visited_block, new_block, pc);
        function.blocks.insert(it, *new_block);
        was_visited = true;
        return true;
    }

    bool AnalyzeLabel(FunctionId function_id, Label& label) {
        bool was_visited = false;
        if (!InspectVisitedBlocks(function_id, label, was_visited)) {
            return false;
        }
        if (was_visited) {
            return true;
        }
        Function* const function = &functions[function_id];
        Location pc = label.address;
        const auto next_it = function->blocks.upper_bound(pc, Compare{});
        Block* const next = (next_it == function->blocks.end()) ? nullptr : &*next_it;
        Block* const block = label.block;

        bool is_branch = false;
        const u32 code_size = static_cast<u32>(code.size());
        while ((!next || pc < next->begin) && pc.index < code_size) {
            AnalysisState state = AnalysisState::Continue;
            if (!AnalyzeInst(block, function_id, pc, state)) {
                return false;
            }
            if (state == AnalysisState::Branch) {
                is_branch = true;
                break;
            }
            ++pc;
        }
        if (!is_branch) {
            if (next) {
                block->end = pc;
                block->end_class = EndClass::Branch;
                block->cond = IR::Condition{true};
                block->branch_true = next;
                block->branch_false = nullptr;
            } else if (function_id == 0U) {
                block->end = pc;
                block->end_class = EndClass::Exit;
            } else {
                return Fail(pc.index > 0 ? pc.index - 1 : 0, 0U,
                            "subroutine fell off end of shader without RET");
            }
        }
        functions[function_id].blocks.insert(*block);
        return true;
    }

    void AnalyzeCondInst(Block* block, FunctionId function_id, Location pc, EndClass insn_end_class,
                         IR::Condition cond, std::optional<IR::Condition> extra_cond) {
        if (block->begin != pc) {
            block->end = pc;
            block->end_class = EndClass::Branch;
            block->cond = IR::Condition{true};
            block->extra_cond = std::nullopt;
            block->branch_true = AddLabel(block, pc, function_id);
            block->branch_false = nullptr;
            return;
        }
        Block* const conditional_block = block_pool.Create();
        Block virtual_block{};
        virtual_block.begin = block->begin.Virtual();
        virtual_block.end = block->begin.Virtual();
        virtual_block.end_class = EndClass::Branch;
        virtual_block.cond = cond;
        virtual_block.extra_cond = extra_cond;
        virtual_block.branch_true = conditional_block;
        virtual_block.branch_false = nullptr;

        *conditional_block = std::move(*block);
        *block = std::move(virtual_block);

        conditional_block->end = pc + 1U;
        conditional_block->end_class = insn_end_class;

        Block* const endif_block = AddLabel(conditional_block, pc + 1U, function_id);
        block->branch_false = endif_block;

        if (insn_end_class == EndClass::Branch || insn_end_class == EndClass::Kill) {
            conditional_block->cond = IR::Condition{true};
            conditional_block->extra_cond = std::nullopt;
            conditional_block->branch_true = endif_block;
            conditional_block->branch_false = nullptr;
        }
        functions[function_id].blocks.insert(*conditional_block);
    }

    bool AnalyzeInst(Block* block, FunctionId function_id, Location pc, AnalysisState& out_state) {
        const Instruction& insn = code[pc.index];
        const u32 opcode = insn.Bits(0, 12);

        if (IsControlFlowNoOp(opcode)) {
            out_state = AnalysisState::Continue;
            return true;
        }

        // BRA (0x947)
        if (opcode == 0x947U) {
            const u32 mode = insn.Bits(32, 2);
            if (mode == 2U) {
                out_state = AnalysisState::Continue;
                return true;
            }
            if (mode == 0U && insn.Bits(91, 1) != 0U) {
                return Fail(pc.index, opcode, "unsupported BRA convergence mode");
            }
            const u32 guard_bits = insn.Bits(12, 4);
            const u32 extra_bits = insn.Bits(87, 4);
            if (guard_bits == 15U || extra_bits == 15U) {
                out_state = AnalysisState::Continue;
                return true;
            }
            const auto bt = DecodeBranchTarget(insn, pc.index, true);
            if (!bt.valid || bt.target_insn >= static_cast<s64>(code.size())) {
                return Fail(pc.index, opcode, "invalid BRA target");
            }
            const Location target_pc{static_cast<u32>(bt.target_insn), false};
            block->end = pc;
            block->end_class = EndClass::Branch;
            if (guard_bits == 7U && extra_bits == 7U) {
                block->cond = IR::Condition{true};
                block->extra_cond = std::nullopt;
                block->branch_true = AddLabel(block, target_pc, function_id);
                block->branch_false = nullptr;
            } else if (guard_bits == 7U) {
                block->cond = MakeGuardCondition(extra_bits);
                block->extra_cond = std::nullopt;
                block->branch_true = AddLabel(block, target_pc, function_id);
                block->branch_false = AddLabel(block, pc + 1U, function_id);
            } else if (extra_bits == 7U) {
                block->cond = MakeGuardCondition(guard_bits);
                block->extra_cond = std::nullopt;
                block->branch_true = AddLabel(block, target_pc, function_id);
                block->branch_false = AddLabel(block, pc + 1U, function_id);
            } else {
                block->cond = MakeGuardCondition(guard_bits);
                block->extra_cond = MakeGuardCondition(extra_bits);
                block->branch_true = AddLabel(block, target_pc, function_id);
                block->branch_false = AddLabel(block, pc + 1U, function_id);
            }
            out_state = AnalysisState::Branch;
            return true;
        }

        // CALL (0x944): real subroutine call or predicated CALL.REL.NOINC jump
        if (opcode == 0x944U) {
            const u32 guard_bits = insn.Bits(12, 4);
            if (guard_bits == 15U) {
                out_state = AnalysisState::Continue;
                return true;
            }
            const auto bt = DecodeBranchTarget(insn, pc.index, false);
            if (!bt.valid || bt.target_insn >= static_cast<s64>(code.size())) {
                return Fail(pc.index, opcode, "invalid CALL target");
            }
            const Location target_pc{static_cast<u32>(bt.target_insn), false};
            if (guard_bits != 7U) {
                // Predicated CALL.REL.NOINC acts as a conditional jump.
                block->end = pc;
                block->end_class = EndClass::Branch;
                block->cond = MakeGuardCondition(guard_bits);
                block->extra_cond = std::nullopt;
                block->branch_true = AddLabel(block, target_pc, function_id);
                block->branch_false = AddLabel(block, pc + 1U, function_id);
                out_state = AnalysisState::Branch;
                return true;
            }
            const auto it = std::ranges::find(functions, target_pc, &Function::entrypoint);
            const bool exists = it != functions.end();
            const FunctionId call_id =
                exists ? static_cast<FunctionId>(std::distance(functions.begin(), it))
                       : functions.size();
            if (!exists) {
                functions.emplace_back(block_pool, target_pc);
            }
            block->end = pc;
            block->end_class = EndClass::Call;
            block->function_call = call_id;
            block->return_block = AddLabel(block, pc + 1U, function_id);
            out_state = AnalysisState::Branch;
            return true;
        }

        // RET (0x950)
        if (opcode == 0x950U) {
            if (function_id == 0U) {
                return Fail(pc.index, opcode, "RET outside subroutine");
            }
            const u32 guard_bits = insn.Bits(12, 4);
            if (guard_bits == 15U) {
                out_state = AnalysisState::Continue;
                return true;
            }
            block->end = pc;
            block->end_class = EndClass::Return;
            block->extra_cond = std::nullopt;
            if (guard_bits == 7U) {
                block->cond = IR::Condition{true};
                block->branch_false = nullptr;
            } else {
                block->cond = MakeGuardCondition(guard_bits);
                block->branch_false = AddLabel(block, pc + 1U, function_id);
            }
            out_state = AnalysisState::Branch;
            return true;
        }

        // BRX (0x949) / UBRX (0x958)
        if (opcode == 0x949U || opcode == 0x958U) {
            if (insn.Bits(12, 4) != 7U ||
                (insn.words[2] & ~0x3ffffU) != (opcode == 0x958U ? 0x0b800000U : 0x03800000U)) {
                return Fail(pc.index, opcode, "unsupported BRX mode");
            }
            std::string brx_diag;
            const auto brx_table =
                TrackIndirectBranchTable(code, pc.index, block->begin.index, &brx_diag);
            if (!brx_table) {
                return Fail(pc.index, opcode,
                            brx_diag.empty() ? "failed to resolve BRX jump table" : brx_diag);
            }
            std::vector<u32> target_indices;
            target_indices.reserve(brx_table->num_entries);
            for (u32 i = 0; i < brx_table->num_entries; ++i) {
                const u32 entry =
                    env.ReadCbufValue(brx_table->cbuf_index, brx_table->cbuf_offset + i * 4U);
                const s64 target_bytes =
                    s64{brx_table->branch_offset} + static_cast<s64>(static_cast<s32>(entry));
                if (target_bytes < 0 || (target_bytes % 16) != 0 ||
                    target_bytes / 16 >= static_cast<s64>(code.size())) {
                    return Fail(pc.index, opcode, "BRX jump table target out of bounds");
                }
                target_indices.push_back(static_cast<u32>(target_bytes / 16));
            }
            std::ranges::sort(target_indices);
            target_indices.erase(std::unique(target_indices.begin(), target_indices.end()),
                                 target_indices.end());

            block->indirect_branches.reserve(target_indices.size());
            for (const u32 target_idx : target_indices) {
                Block* const target_blk = AddLabel(block, Location{target_idx, false}, function_id);
                block->indirect_branches.push_back({
                    .block = target_blk,
                    .byte_offset = target_idx * 16U,
                });
            }
            block->end = pc;
            block->end_class = EndClass::IndirectBranch;
            block->cond = IR::Condition{true};
            block->extra_cond = std::nullopt;
            block->branch_reg = brx_table->branch_reg;
            block->branch_reg_is_zero = brx_table->branch_reg_is_zero;
            block->branch_offset = brx_table->branch_offset;
            out_state = AnalysisState::Branch;
            return true;
        }

        // EXIT (0x94d) / TRAP (0x95c)
        if (opcode == 0x94dU || opcode == 0x95cU) {
            if (opcode == 0x94dU && insn.Bits(84, 2) != 0U) {
                return Fail(pc.index, opcode, "unsupported special EXIT");
            }
            const u32 guard_bits = insn.Bits(12, 4);
            const u32 extra_bits = (opcode == 0x94dU) ? insn.Bits(87, 4) : 7U;
            if (guard_bits == 15U || extra_bits == 15U) {
                out_state = AnalysisState::Continue;
                return true;
            }
            if (guard_bits == 7U && extra_bits == 7U) {
                block->end = pc;
                block->end_class = EndClass::Exit;
                out_state = AnalysisState::Branch;
                return true;
            }
            const IR::Condition cond =
                (guard_bits != 7U) ? MakeGuardCondition(guard_bits) : MakeGuardCondition(extra_bits);
            const std::optional<IR::Condition> extra =
                (guard_bits != 7U && extra_bits != 7U)
                    ? std::optional<IR::Condition>{MakeGuardCondition(extra_bits)}
                    : std::nullopt;
            AnalyzeCondInst(block, function_id, pc, EndClass::Exit, cond, extra);
            out_state = AnalysisState::Branch;
            return true;
        }

        // KILL (0x95b)
        if (opcode == 0x95bU) {
            const u32 guard_bits = insn.Bits(12, 4);
            if (guard_bits == 15U) {
                out_state = AnalysisState::Continue;
                return true;
            }
            AnalyzeCondInst(block, function_id, pc, EndClass::Kill, MakeGuardCondition(guard_bits),
                            std::nullopt);
            out_state = AnalysisState::Branch;
            return true;
        }

        // Predicated side-effecting instruction
        const u32 guard_bits = insn.Bits(12, 4);
        if (guard_bits != 7U && AmpereTranslator::HasSideEffects(opcode)) {
            if (guard_bits == 15U) {
                out_state = AnalysisState::Continue;
                return true;
            }
            AnalyzeCondInst(block, function_id, pc, EndClass::Branch,
                            MakeGuardCondition(guard_bits), std::nullopt);
            out_state = AnalysisState::Branch;
            return true;
        }

        out_state = AnalysisState::Continue;
        return true;
    }

    Block* AddLabel(Block* block, Location pc, FunctionId function_id) {
        Function& function = functions[function_id];
        if (block->begin == pc) {
            return block;
        }
        if (const auto it = function.blocks.find(pc, Compare{}); it != function.blocks.end()) {
            if (function.blocks.begin() != it) {
                const auto prev = std::prev(it);
                if (it->begin.Virtual() == prev->begin) {
                    return &*prev;
                }
            }
            return &*it;
        }
        const auto label_it = std::ranges::find(function.labels, pc, &Label::address);
        if (label_it != function.labels.end()) {
            return label_it->block;
        }
        Block* const new_block = block_pool.Create();
        new_block->begin = pc;
        new_block->end = pc;
        new_block->end_class = EndClass::Branch;
        new_block->cond = IR::Condition{true};
        function.labels.push_back(Label{
            .address = pc,
            .block = new_block,
        });
        return new_block;
    }

    Environment& env;
    ObjectPool<Block>& block_pool;
    std::span<const Instruction> code;
    boost::container::small_vector<Function, 1> functions;
    bool ok{false};
    std::string error_reason;
    u32 error_offset{};
    u32 error_opcode{};
};

} // namespace Flow

// ============================================================================
// GotoPass & TranslatePass (mirrored from Maxwell structured_control_flow.cpp)
// ============================================================================

struct Statement;

using ListBaseHook =
    boost::intrusive::list_base_hook<boost::intrusive::link_mode<boost::intrusive::normal_link>>;

using Tree = boost::intrusive::list<Statement, boost::intrusive::base_hook<ListBaseHook>,
                                    boost::intrusive::constant_time_size<false>>;
using StmtNode = Tree::iterator;

enum class StatementType {
    Code,
    Goto,
    Label,
    If,
    Loop,
    Break,
    Return,
    Kill,
    Unreachable,
    Function,
    Identity,
    Not,
    And,
    Or,
    SetVariable,
    SetIndirectBranchVariable,
    Variable,
    IndirectBranchCond,
};

bool HasChildren(StatementType type) noexcept {
    switch (type) {
    case StatementType::If:
    case StatementType::Loop:
    case StatementType::Function:
        return true;
    default:
        return false;
    }
}

struct GotoTag {};
struct LabelTag {};
struct IfTag {};
struct LoopTag {};
struct BreakTag {};
struct ReturnTag {};
struct KillTag {};
struct UnreachableTag {};
struct FunctionTag {};
struct IdentityTag {};
struct NotTag {};
struct AndTag {};
struct OrTag {};
struct SetVariableTag {};
struct SetIndirectBranchVariableTag {};
struct VariableTag {};
struct IndirectBranchCondTag {};

#ifdef _MSC_VER
#pragma warning(push)
#pragma warning(disable : 26495)
#endif
struct Statement : ListBaseHook {
    Statement(const Flow::Block* block_, Statement* up_)
        : block{block_}, up{up_}, type{StatementType::Code} {}
    Statement(GotoTag, Statement* cond_, StmtNode label_, Statement* up_)
        : label{label_}, cond{cond_}, up{up_}, type{StatementType::Goto} {}
    Statement(LabelTag, u32 id_, Statement* up_) : id{id_}, up{up_}, type{StatementType::Label} {}
    Statement(IfTag, Statement* cond_, Tree&& children_, Statement* up_)
        : children{std::move(children_)}, cond{cond_}, up{up_}, type{StatementType::If} {}
    Statement(LoopTag, Statement* cond_, Tree&& children_, Statement* up_)
        : children{std::move(children_)}, cond{cond_}, up{up_}, type{StatementType::Loop} {}
    Statement(BreakTag, Statement* cond_, Statement* up_)
        : cond{cond_}, up{up_}, type{StatementType::Break} {}
    Statement(ReturnTag, Statement* up_) : up{up_}, type{StatementType::Return} {}
    Statement(KillTag, Statement* up_) : up{up_}, type{StatementType::Kill} {}
    Statement(UnreachableTag, Statement* up_) : up{up_}, type{StatementType::Unreachable} {}
    Statement(FunctionTag) : children{}, type{StatementType::Function} {}
    Statement(IdentityTag, IR::Condition cond_, Statement* up_)
        : guest_cond{cond_}, up{up_}, type{StatementType::Identity} {}
    Statement(NotTag, Statement* op_, Statement* up_) : op{op_}, up{up_}, type{StatementType::Not} {}
    Statement(AndTag, Statement* op_a_, Statement* op_b_, Statement* up_)
        : op_a{op_a_}, op_b{op_b_}, up{up_}, type{StatementType::And} {}
    Statement(OrTag, Statement* op_a_, Statement* op_b_, Statement* up_)
        : op_a{op_a_}, op_b{op_b_}, up{up_}, type{StatementType::Or} {}
    Statement(SetVariableTag, u32 id_, Statement* op_, Statement* up_)
        : op{op_}, id{id_}, up{up_}, type{StatementType::SetVariable} {}
    Statement(SetIndirectBranchVariableTag, IR::Reg branch_reg_, bool is_zero_, s32 branch_offset_,
              Statement* up_)
        : branch_offset{branch_offset_}, branch_reg{branch_reg_}, branch_reg_is_zero{is_zero_},
          up{up_}, type{StatementType::SetIndirectBranchVariable} {}
    Statement(VariableTag, u32 id_, Statement* up_)
        : id{id_}, up{up_}, type{StatementType::Variable} {}
    Statement(IndirectBranchCondTag, u32 location_, Statement* up_)
        : location{location_}, up{up_}, type{StatementType::IndirectBranchCond} {}

    ~Statement() {
        if (HasChildren(type)) {
            std::destroy_at(&children);
        }
    }

    union {
        const Flow::Block* block;
        StmtNode label;
        Tree children;
        IR::Condition guest_cond;
        Statement* op;
        Statement* op_a;
        u32 location;
        s32 branch_offset;
    };
    union {
        Statement* cond;
        Statement* op_b;
        u32 id;
        IR::Reg branch_reg;
    };
    bool branch_reg_is_zero{};
    Statement* up{};
    StatementType type;
};
#ifdef _MSC_VER
#pragma warning(pop)
#endif

size_t Level(StmtNode stmt) noexcept {
    size_t level{0};
    Statement* node{stmt->up};
    while (node) {
        ++level;
        node = node->up;
    }
    return level;
}

bool IsDirectlyRelated(StmtNode goto_stmt, StmtNode label_stmt) noexcept {
    const size_t goto_level = Level(goto_stmt);
    const size_t label_level = Level(label_stmt);
    size_t min_level{};
    size_t max_level{};
    StmtNode min{};
    StmtNode max{};
    if (label_level < goto_level) {
        min_level = label_level;
        max_level = goto_level;
        min = label_stmt;
        max = goto_stmt;
    } else {
        min_level = goto_level;
        max_level = label_level;
        min = goto_stmt;
        max = label_stmt;
    }
    while (max_level > min_level) {
        --max_level;
        max = Tree::s_iterator_to(*max->up);
    }
    return min->up == max->up;
}

bool IsIndirectlyRelated(StmtNode goto_stmt, StmtNode label_stmt) noexcept {
    return goto_stmt->up != label_stmt->up && !IsDirectlyRelated(goto_stmt, label_stmt);
}

StmtNode SiblingFromNephew(StmtNode uncle, StmtNode nephew) noexcept {
    Statement* const parent = uncle->up;
    Statement* it = &*nephew;
    while (it->up != parent) {
        it = it->up;
    }
    return Tree::s_iterator_to(*it);
}

bool AreOrdered(StmtNode left_sibling, StmtNode right_sibling) noexcept {
    if (left_sibling == right_sibling) {
        return false;
    }
    const StmtNode end = right_sibling->up->children.end();
    for (StmtNode left = left_sibling, right = right_sibling;;) {
        if (++right == left_sibling) {
            return false;
        }
        if (right == end) {
            return true;
        }
        if (++left == right_sibling) {
            return true;
        }
        if (left == end) {
            return false;
        }
    }
}

bool NeedsLift(StmtNode goto_stmt, StmtNode label_stmt) noexcept {
    const StmtNode sibling = SiblingFromNephew(goto_stmt, label_stmt);
    return AreOrdered(sibling, goto_stmt);
}

bool HasBreaks(const Tree& tree) noexcept {
    return std::ranges::find(tree, StatementType::Break, &Statement::type) != tree.end();
}

class GotoPass {
public:
    GotoPass(Flow::CFG& cfg, ObjectPool<Statement>& stmt_pool, bool converge_exits_)
        : pool{stmt_pool}, converge_exits{converge_exits_} {
        std::vector<StmtNode> gotos = BuildTree(cfg);
        for (auto it = gotos.rbegin(); it != gotos.rend(); ++it) {
            if (!RemoveGoto(*it)) {
                return;
            }
        }
        ok = true;
    }

    [[nodiscard]] bool Ok() const noexcept {
        return ok;
    }
    [[nodiscard]] const std::string& ErrorReason() const noexcept {
        return error_reason;
    }
    [[nodiscard]] Statement& RootStatement() noexcept {
        return root_stmt;
    }

private:
    bool Fail(std::string msg) {
        ok = false;
        error_reason = std::move(msg);
        return false;
    }

    bool RemoveGoto(StmtNode goto_stmt) {
        const StmtNode label_stmt = goto_stmt->label;
        if (IsIndirectlyRelated(goto_stmt, label_stmt)) {
            while (!IsDirectlyRelated(goto_stmt, label_stmt)) {
                if (!MoveOutward(goto_stmt)) {
                    return false;
                }
            }
        }
        if (IsDirectlyRelated(goto_stmt, label_stmt)) {
            const size_t label_level = Level(label_stmt);
            size_t goto_level = Level(goto_stmt);
            if (goto_level > label_level) {
                while (goto_level > label_level) {
                    if (!MoveOutward(goto_stmt)) {
                        return false;
                    }
                    --goto_level;
                }
            } else {
                if (NeedsLift(goto_stmt, label_stmt)) {
                    if (!Lift(goto_stmt)) {
                        return false;
                    }
                }
                while (goto_level < label_level) {
                    if (!MoveInward(goto_stmt)) {
                        return false;
                    }
                    ++goto_level;
                }
            }
        }
        if (std::next(goto_stmt) == label_stmt) {
            goto_stmt->up->children.erase(goto_stmt);
        } else if (AreOrdered(goto_stmt, label_stmt)) {
            EliminateAsConditional(goto_stmt, label_stmt);
        } else {
            EliminateAsLoop(goto_stmt, label_stmt);
        }
        return true;
    }

    std::vector<StmtNode> BuildTree(Flow::CFG& cfg) {
        u32 label_id{0};
        std::vector<StmtNode> gotos;
        Flow::Function& first_function = cfg.Functions().front();
        StmtNode insert_point = root_stmt.children.end();
        if (converge_exits) {
            Tree& root = root_stmt.children;
            exit_label = root.insert(root.end(), *pool.Create(LabelTag{}, label_id, &root_stmt));
            ++label_id;
            root.insert(root.end(), *pool.Create(ReturnTag{}, &root_stmt));
            insert_point = *exit_label;
        }
        BuildFunctionTree(cfg, first_function, label_id, gotos, insert_point, std::nullopt);
        return gotos;
    }

    Statement* MakeBlockCond(const Flow::Block& block) {
        Statement* cond = pool.Create(IdentityTag{}, block.cond, &root_stmt);
        if (block.extra_cond) {
            Statement* extra = pool.Create(IdentityTag{}, *block.extra_cond, &root_stmt);
            cond = pool.Create(AndTag{}, cond, extra, &root_stmt);
        }
        return cond;
    }

    void BuildFunctionTree(Flow::CFG& cfg, Flow::Function& function, u32& label_id,
                           std::vector<StmtNode>& gotos, StmtNode function_insert_point,
                           std::optional<StmtNode> return_label) {
        Statement* const false_stmt = pool.Create(IdentityTag{}, IR::Condition{false}, &root_stmt);
        Tree& root = root_stmt.children;
        ::Common::unordered_map<Flow::Block*, StmtNode> local_labels;
        local_labels.reserve(function.blocks.size());

        for (Flow::Block& block : function.blocks) {
            Statement* const label = pool.Create(LabelTag{}, label_id, &root_stmt);
            const StmtNode label_it = root.insert(function_insert_point, *label);
            local_labels.emplace(&block, label_it);
            ++label_id;
        }
        for (Flow::Block& block : function.blocks) {
            const StmtNode label = local_labels.at(&block);
            const StmtNode ip = std::next(label);

            const auto make_reset_variable = [&]() -> Statement& {
                return *pool.Create(SetVariableTag{}, label->id, false_stmt, &root_stmt);
            };
            root.push_front(make_reset_variable());
            root.insert(ip, make_reset_variable());
            root.insert(ip, *pool.Create(&block, &root_stmt));

            switch (block.end_class) {
            case Flow::EndClass::Branch: {
                Statement* const always_cond =
                    pool.Create(IdentityTag{}, IR::Condition{true}, &root_stmt);
                if (block.cond == IR::Condition{true} && !block.extra_cond) {
                    const StmtNode true_label = local_labels.at(block.branch_true);
                    gotos.push_back(root.insert(
                        ip, *pool.Create(GotoTag{}, always_cond, true_label, &root_stmt)));
                } else if (block.cond == IR::Condition{false} ||
                           (block.extra_cond && *block.extra_cond == IR::Condition{false})) {
                    const StmtNode false_label = local_labels.at(block.branch_false);
                    gotos.push_back(root.insert(
                        ip, *pool.Create(GotoTag{}, always_cond, false_label, &root_stmt)));
                } else {
                    const StmtNode true_label = local_labels.at(block.branch_true);
                    const StmtNode false_label = local_labels.at(block.branch_false);
                    Statement* const true_cond = MakeBlockCond(block);
                    gotos.push_back(root.insert(
                        ip, *pool.Create(GotoTag{}, true_cond, true_label, &root_stmt)));
                    gotos.push_back(root.insert(
                        ip, *pool.Create(GotoTag{}, always_cond, false_label, &root_stmt)));
                }
                break;
            }
            case Flow::EndClass::IndirectBranch:
                root.insert(ip, *pool.Create(SetIndirectBranchVariableTag{}, block.branch_reg,
                                             block.branch_reg_is_zero, block.branch_offset,
                                             &root_stmt));
                for (const Flow::IndirectBranch& indirect : block.indirect_branches) {
                    const StmtNode indirect_label = local_labels.at(indirect.block);
                    Statement* const cond =
                        pool.Create(IndirectBranchCondTag{}, indirect.byte_offset, &root_stmt);
                    gotos.push_back(
                        root.insert(ip, *pool.Create(GotoTag{}, cond, indirect_label, &root_stmt)));
                }
                root.insert(ip, *pool.Create(UnreachableTag{}, &root_stmt));
                break;
            case Flow::EndClass::Call: {
                Flow::Function& call = cfg.Functions()[block.function_call];
                const StmtNode call_return_label = local_labels.at(block.return_block);
                BuildFunctionTree(cfg, call, label_id, gotos, ip, call_return_label);
                break;
            }
            case Flow::EndClass::Exit:
                if (exit_label) {
                    Statement* const always_cond =
                        pool.Create(IdentityTag{}, IR::Condition{true}, &root_stmt);
                    gotos.push_back(root.insert(
                        ip, *pool.Create(GotoTag{}, always_cond, *exit_label, &root_stmt)));
                } else {
                    root.insert(ip, *pool.Create(ReturnTag{}, &root_stmt));
                }
                break;
            case Flow::EndClass::Return: {
                Statement* const ret_cond = MakeBlockCond(block);
                gotos.push_back(root.insert(
                    ip, *pool.Create(GotoTag{}, ret_cond, return_label.value(), &root_stmt)));
                if (block.branch_false != nullptr) {
                    Statement* const always_cond =
                        pool.Create(IdentityTag{}, IR::Condition{true}, &root_stmt);
                    const StmtNode false_label = local_labels.at(block.branch_false);
                    gotos.push_back(root.insert(
                        ip, *pool.Create(GotoTag{}, always_cond, false_label, &root_stmt)));
                }
                break;
            }
            case Flow::EndClass::Kill:
                root.insert(ip, *pool.Create(KillTag{}, &root_stmt));
                break;
            }
        }
    }

    static void UpdateTreeUp(Statement* tree) noexcept {
        for (Statement& stmt : tree->children) {
            stmt.up = tree;
        }
    }

    void EliminateAsConditional(StmtNode goto_stmt, StmtNode label_stmt) {
        Tree& body = goto_stmt->up->children;
        Tree if_body;
        if_body.splice(if_body.begin(), body, std::next(goto_stmt), label_stmt);
        Statement* const cond = pool.Create(NotTag{}, goto_stmt->cond, &root_stmt);
        Statement* const if_stmt = pool.Create(IfTag{}, cond, std::move(if_body), goto_stmt->up);
        UpdateTreeUp(if_stmt);
        body.insert(goto_stmt, *if_stmt);
        body.erase(goto_stmt);
    }

    void EliminateAsLoop(StmtNode goto_stmt, StmtNode label_stmt) {
        Tree& body = goto_stmt->up->children;
        Tree loop_body;
        loop_body.splice(loop_body.begin(), body, label_stmt, goto_stmt);
        Statement* const cond = goto_stmt->cond;
        Statement* const loop = pool.Create(LoopTag{}, cond, std::move(loop_body), goto_stmt->up);
        UpdateTreeUp(loop);
        body.insert(goto_stmt, *loop);
        body.erase(goto_stmt);
    }

    bool MoveOutward(StmtNode& goto_stmt) {
        switch (goto_stmt->up->type) {
        case StatementType::If:
            goto_stmt = MoveOutwardIf(goto_stmt);
            return true;
        case StatementType::Loop:
            goto_stmt = MoveOutwardLoop(goto_stmt);
            return true;
        default:
            return Fail("invalid outward goto movement in SM86 structurizer");
        }
    }

    bool MoveInward(StmtNode& goto_stmt) {
        Statement* const parent = goto_stmt->up;
        Tree& body = parent->children;
        const StmtNode label = goto_stmt->label;
        const StmtNode label_nested_stmt = SiblingFromNephew(goto_stmt, label);
        const u32 label_id = label->id;

        Statement* const goto_cond = goto_stmt->cond;
        Statement* const set_var = pool.Create(SetVariableTag{}, label_id, goto_cond, parent);
        body.insert(goto_stmt, *set_var);

        Tree if_body;
        if_body.splice(if_body.begin(), body, std::next(goto_stmt), label_nested_stmt);
        Statement* const variable = pool.Create(VariableTag{}, label_id, &root_stmt);
        Statement* const neg_var = pool.Create(NotTag{}, variable, &root_stmt);
        if (!if_body.empty()) {
            Statement* const if_stmt = pool.Create(IfTag{}, neg_var, std::move(if_body), parent);
            UpdateTreeUp(if_stmt);
            body.insert(goto_stmt, *if_stmt);
        }
        body.erase(goto_stmt);

        switch (label_nested_stmt->type) {
        case StatementType::If:
            label_nested_stmt->cond =
                pool.Create(OrTag{}, variable, label_nested_stmt->cond, &root_stmt);
            break;
        case StatementType::Loop:
            break;
        default:
            return Fail("invalid inward goto movement in SM86 structurizer");
        }
        Tree& nested_tree = label_nested_stmt->children;
        Statement* const new_goto =
            pool.Create(GotoTag{}, variable, label, &*label_nested_stmt);
        goto_stmt = nested_tree.insert(nested_tree.begin(), *new_goto);
        return true;
    }

    bool Lift(StmtNode& goto_stmt) {
        Statement* const parent = goto_stmt->up;
        Tree& body = parent->children;
        const StmtNode label = goto_stmt->label;
        const u32 label_id = label->id;
        const StmtNode label_nested_stmt = SiblingFromNephew(goto_stmt, label);

        Tree loop_body;
        loop_body.splice(loop_body.begin(), body, label_nested_stmt, goto_stmt);
        if (HasBreaks(loop_body)) {
            return Fail("cannot lift goto across existing break in SM86 structurizer");
        }
        Statement* const variable = pool.Create(VariableTag{}, label_id, &root_stmt);
        Statement* const loop_stmt =
            pool.Create(LoopTag{}, variable, std::move(loop_body), parent);
        UpdateTreeUp(loop_stmt);
        body.insert(goto_stmt, *loop_stmt);

        Statement* const new_goto = pool.Create(GotoTag{}, variable, label, loop_stmt);
        loop_stmt->children.push_front(*new_goto);
        const StmtNode new_goto_node = loop_stmt->children.begin();

        Statement* const set_var =
            pool.Create(SetVariableTag{}, label_id, goto_stmt->cond, loop_stmt);
        loop_stmt->children.push_back(*set_var);

        body.erase(goto_stmt);
        goto_stmt = new_goto_node;
        return true;
    }

    StmtNode MoveOutwardIf(StmtNode goto_stmt) {
        const StmtNode parent = Tree::s_iterator_to(*goto_stmt->up);
        Tree& body = parent->children;
        const u32 label_id = goto_stmt->label->id;
        Statement* const goto_cond = goto_stmt->cond;
        Statement* const set_goto_var = pool.Create(SetVariableTag{}, label_id, goto_cond, &*parent);
        body.insert(goto_stmt, *set_goto_var);

        Tree if_body;
        if_body.splice(if_body.begin(), body, std::next(goto_stmt), body.end());
        if (!if_body.empty()) {
            Statement* const cond = pool.Create(VariableTag{}, label_id, &root_stmt);
            Statement* const neg_cond = pool.Create(NotTag{}, cond, &root_stmt);
            Statement* const if_stmt =
                pool.Create(IfTag{}, neg_cond, std::move(if_body), &*parent);
            UpdateTreeUp(if_stmt);
            body.insert(goto_stmt, *if_stmt);
        }
        body.erase(goto_stmt);

        Statement* const new_cond = pool.Create(VariableTag{}, label_id, &root_stmt);
        Statement* const new_goto =
            pool.Create(GotoTag{}, new_cond, goto_stmt->label, parent->up);
        Tree& parent_tree = parent->up->children;
        return parent_tree.insert(std::next(parent), *new_goto);
    }

    StmtNode MoveOutwardLoop(StmtNode goto_stmt) {
        Statement* const parent = goto_stmt->up;
        Tree& body = parent->children;
        const u32 label_id = goto_stmt->label->id;
        Statement* const goto_cond = goto_stmt->cond;
        Statement* const set_goto_var = pool.Create(SetVariableTag{}, label_id, goto_cond, parent);
        Statement* const cond = pool.Create(VariableTag{}, label_id, &root_stmt);
        Statement* const break_stmt = pool.Create(BreakTag{}, cond, parent);
        body.insert(goto_stmt, *set_goto_var);
        body.insert(goto_stmt, *break_stmt);
        body.erase(goto_stmt);

        const StmtNode loop = Tree::s_iterator_to(*goto_stmt->up);
        Statement* const new_goto_cond = pool.Create(VariableTag{}, label_id, &root_stmt);
        Statement* const new_goto =
            pool.Create(GotoTag{}, new_goto_cond, goto_stmt->label, loop->up);
        Tree& parent_tree = loop->up->children;
        return parent_tree.insert(std::next(loop), *new_goto);
    }

    ObjectPool<Statement>& pool;
    Statement root_stmt{FunctionTag{}};
    bool converge_exits{};
    std::optional<StmtNode> exit_label;
    bool ok{false};
    std::string error_reason;
};

Statement* TryFindForwardBlock(Statement& stmt) noexcept {
    Tree& tree = stmt.up->children;
    const StmtNode end = tree.end();
    StmtNode forward_node = std::next(Tree::s_iterator_to(stmt));
    while (forward_node != end && !HasChildren(forward_node->type)) {
        if (forward_node->type == StatementType::Code) {
            return &*forward_node;
        }
        ++forward_node;
    }
    return nullptr;
}

class TranslatePass {
public:
    TranslatePass(ObjectPool<IR::Inst>& inst_pool_, ObjectPool<IR::Block>& block_pool_,
                  ObjectPool<Statement>& stmt_pool_, Environment& env_, Stage stage_,
                  std::span<const Instruction> code_, Statement& root_stmt,
                  IR::AbstractSyntaxList& syntax_list_)
        : stmt_pool{stmt_pool_}, inst_pool{inst_pool_}, block_pool{block_pool_}, env{env_},
          stage{stage_}, code{code_}, syntax_list{syntax_list_} {
        if (!Visit(root_stmt, nullptr, nullptr)) {
            return;
        }
        if (!syntax_list.empty() && syntax_list.front().type == Node::Type::Block) {
            IR::Block& first_block = *syntax_list.front().data.block;
            IR::IREmitter ir(first_block, first_block.begin());
            ir.Prologue();
        }
        if (uses_demote_to_helper) {
            DemoteCombinationPass();
        }
        ok = true;
    }

    [[nodiscard]] bool Ok() const noexcept {
        return ok;
    }
    [[nodiscard]] const std::string& ErrorReason() const noexcept {
        return error_reason;
    }
    [[nodiscard]] u32 ErrorOffset() const noexcept {
        return error_offset;
    }
    [[nodiscard]] u32 ErrorOpcode() const noexcept {
        return error_opcode;
    }

private:
    bool Fail(u32 index, u32 opcode, std::string msg) {
        ok = false;
        error_offset = index * 16U;
        error_opcode = opcode;
        error_reason = std::move(msg);
        return false;
    }

    IR::U1 VisitExpr(IR::IREmitter& ir, const Statement& stmt) {
        switch (stmt.type) {
        case StatementType::Identity:
            return ir.Condition(stmt.guest_cond);
        case StatementType::Not:
            return ir.LogicalNot(IR::U1{VisitExpr(ir, *stmt.op)});
        case StatementType::And:
            return ir.LogicalAnd(VisitExpr(ir, *stmt.op_a), VisitExpr(ir, *stmt.op_b));
        case StatementType::Or:
            return ir.LogicalOr(VisitExpr(ir, *stmt.op_a), VisitExpr(ir, *stmt.op_b));
        case StatementType::Variable:
            return ir.GetGotoVariable(stmt.id);
        case StatementType::IndirectBranchCond:
            return ir.IEqual(ir.GetIndirectBranchVariable(), ir.Imm32(stmt.location));
        default:
            return ir.Imm1(false);
        }
    }

    bool TranslateBlockRange(IR::Block* dst_block, u32 begin, u32 end) {
        IR::IREmitter ir{*dst_block};
        AmpereTranslator tr{ir, env, stage};
        for (u32 idx = begin; idx < end; ++idx) {
            const Instruction& insn = code[idx];
            const u32 opcode = insn.Bits(0, 12);
            if (IsControlFlowNoOp(opcode) || opcode == 0x947U || opcode == 0x944U ||
                opcode == 0x950U || opcode == 0x949U || opcode == 0x958U || opcode == 0x94dU ||
                opcode == 0x95cU || opcode == 0x95bU) {
                continue;
            }
            if (apply_mkw_zero_depth_fallback &&
                idx == VideoCommon::MKW_ZERO_DEPTH_FALLBACK_INSN_INDEX) {
                EmitMkwZeroDepthFallback(ir);
            }
            const u32 guard_bits = insn.Bits(12, 4);
            if (guard_bits == 15U) {
                continue;
            }
            if (guard_bits != 7U && AmpereTranslator::HasSideEffects(opcode)) {
                Instruction unpred = insn;
                unpred.words[0] = (unpred.words[0] & ~(0xfU << 12)) | (7U << 12);
                const auto res = tr.Translate(unpred, idx);
                if (!res.ok) {
                    return Fail(idx, opcode, res.reason);
                }
                continue;
            }
            const auto res = tr.Translate(insn, idx);
            if (!res.ok) {
                return Fail(idx, opcode, res.reason);
            }
        }
        return true;
    }

    bool Visit(Statement& parent, IR::Block* break_block, IR::Block* fallthrough_block) {
        IR::Block* current_block{};
        const size_t start_index = syntax_list.size();
        const auto ensure_block = [&] {
            if (current_block) {
                return;
            }
            current_block = block_pool.Create(inst_pool);
            auto& node = syntax_list.emplace_back();
            node.type = Node::Type::Block;
            node.data.block = current_block;
        };
        Tree& tree = parent.children;
        for (auto it = tree.begin(); it != tree.end(); ++it) {
            Statement& stmt = *it;
            switch (stmt.type) {
            case StatementType::Label:
                break;
            case StatementType::Code: {
                ensure_block();
                if (!stmt.block->begin.is_virtual && stmt.block->begin.index < stmt.block->end.index) {
                    if (!TranslateBlockRange(current_block, stmt.block->begin.index,
                                             stmt.block->end.index)) {
                        return false;
                    }
                }
                break;
            }
            case StatementType::SetVariable: {
                ensure_block();
                IR::IREmitter ir{*current_block};
                ir.SetGotoVariable(stmt.id, VisitExpr(ir, *stmt.op));
                break;
            }
            case StatementType::SetIndirectBranchVariable: {
                ensure_block();
                IR::IREmitter ir{*current_block};
                const IR::U32 reg_val =
                    stmt.branch_reg_is_zero ? ir.Imm32(0U) : ir.GetReg(stmt.branch_reg);
                const IR::U32 address =
                    stmt.branch_offset == 0
                        ? reg_val
                        : IR::U32{ir.IAdd(reg_val, ir.Imm32(static_cast<u32>(stmt.branch_offset)))};
                ir.SetIndirectBranchVariable(address);
                break;
            }
            case StatementType::If: {
                ensure_block();
                IR::Block* const merge_block = MergeBlock(parent, stmt);

                IR::IREmitter ir{*current_block};
                const IR::U1 cond = ir.ConditionRef(VisitExpr(ir, *stmt.cond));

                const size_t if_node_index = syntax_list.size();
                syntax_list.emplace_back();

                const size_t then_block_index = syntax_list.size();
                if (!Visit(stmt, break_block, merge_block)) {
                    return false;
                }

                IR::Block* const then_block = syntax_list.at(then_block_index).data.block;
                current_block->AddBranch(then_block);
                current_block->AddBranch(merge_block);
                current_block = merge_block;

                auto& if_node = syntax_list[if_node_index];
                if_node.type = Node::Type::If;
                if_node.data.if_node.cond = cond;
                if_node.data.if_node.body = then_block;
                if_node.data.if_node.merge = merge_block;

                auto& endif_node = syntax_list.emplace_back();
                endif_node.type = Node::Type::EndIf;
                endif_node.data.end_if.merge = merge_block;

                auto& merge = syntax_list.emplace_back();
                merge.type = Node::Type::Block;
                merge.data.block = merge_block;
                break;
            }
            case StatementType::Loop: {
                IR::Block* const loop_header_block = block_pool.Create(inst_pool);
                if (current_block) {
                    current_block->AddBranch(loop_header_block);
                }
                auto& header_node = syntax_list.emplace_back();
                header_node.type = Node::Type::Block;
                header_node.data.block = loop_header_block;

                IR::Block* const continue_block = block_pool.Create(inst_pool);
                IR::Block* const merge_block = MergeBlock(parent, stmt);

                const size_t loop_node_index = syntax_list.size();
                syntax_list.emplace_back();

                const size_t body_block_index = syntax_list.size();
                if (!Visit(stmt, merge_block, continue_block)) {
                    return false;
                }

                IR::IREmitter ir{*continue_block};
                const IR::U1 cond = ir.ConditionRef(VisitExpr(ir, *stmt.cond));

                IR::Block* const body_block = syntax_list.at(body_block_index).data.block;
                loop_header_block->AddBranch(body_block);

                continue_block->AddBranch(loop_header_block);
                continue_block->AddBranch(merge_block);

                current_block = merge_block;

                auto& loop = syntax_list[loop_node_index];
                loop.type = Node::Type::Loop;
                loop.data.loop.body = body_block;
                loop.data.loop.continue_block = continue_block;
                loop.data.loop.merge = merge_block;

                auto& continue_block_node = syntax_list.emplace_back();
                continue_block_node.type = Node::Type::Block;
                continue_block_node.data.block = continue_block;

                auto& repeat = syntax_list.emplace_back();
                repeat.type = Node::Type::Repeat;
                repeat.data.repeat.cond = cond;
                repeat.data.repeat.loop_header = loop_header_block;
                repeat.data.repeat.merge = merge_block;

                auto& merge = syntax_list.emplace_back();
                merge.type = Node::Type::Block;
                merge.data.block = merge_block;
                break;
            }
            case StatementType::Break: {
                ensure_block();
                IR::Block* const skip_block = MergeBlock(parent, stmt);

                IR::IREmitter ir{*current_block};
                const IR::U1 cond = ir.ConditionRef(VisitExpr(ir, *stmt.cond));
                current_block->AddBranch(break_block);
                current_block->AddBranch(skip_block);
                current_block = skip_block;

                auto& break_node = syntax_list.emplace_back();
                break_node.type = Node::Type::Break;
                break_node.data.break_node.cond = cond;
                break_node.data.break_node.merge = break_block;
                break_node.data.break_node.skip = skip_block;

                auto& merge = syntax_list.emplace_back();
                merge.type = Node::Type::Block;
                merge.data.block = skip_block;
                break;
            }
            case StatementType::Return: {
                ensure_block();
                IR::Block* const return_block = block_pool.Create(inst_pool);
                {
                    IR::IREmitter ret_ir{*return_block};
                    if (stage == Stage::Fragment) {
                        EmitExitFragment(ret_ir, env);
                    }
                    ret_ir.Epilogue();
                }
                current_block->AddBranch(return_block);

                auto& merge = syntax_list.emplace_back();
                merge.type = Node::Type::Block;
                merge.data.block = return_block;

                current_block = nullptr;
                syntax_list.emplace_back().type = Node::Type::Return;
                break;
            }
            case StatementType::Kill: {
                ensure_block();
                IR::Block* const demote_block = MergeBlock(parent, stmt);
                IR::IREmitter{*current_block}.DemoteToHelperInvocation();
                current_block->AddBranch(demote_block);
                current_block = demote_block;

                auto& merge = syntax_list.emplace_back();
                merge.type = Node::Type::Block;
                merge.data.block = demote_block;
                uses_demote_to_helper = true;
                break;
            }
            case StatementType::Unreachable: {
                ensure_block();
                current_block = nullptr;
                syntax_list.emplace_back().type = Node::Type::Unreachable;
                break;
            }
            default:
                return Fail(0U, 0U, "unexpected statement type in SM86 TranslatePass");
            }
        }
        if (syntax_list.size() == start_index && parent.type != StatementType::Function) {
            ensure_block();
        }
        if (current_block) {
            if (fallthrough_block) {
                current_block->AddBranch(fallthrough_block);
            } else {
                syntax_list.emplace_back().type = Node::Type::Unreachable;
            }
        }
        return true;
    }

    IR::Block* MergeBlock(Statement& parent, Statement& stmt) {
        Statement* merge_stmt = TryFindForwardBlock(stmt);
        if (!merge_stmt) {
            merge_stmt = stmt_pool.Create(&dummy_flow_block, &parent);
            parent.children.insert(std::next(Tree::s_iterator_to(stmt)), *merge_stmt);
        }
        return block_pool.Create(inst_pool);
    }

    void DemoteCombinationPass() {
        using Type = IR::AbstractSyntaxNode::Type;
        std::vector<IR::Block*> demote_blocks;
        std::vector<IR::U1> demote_conds;
        u32 num_epilogues{};
        u32 branch_depth{};
        u32 loop_depth{};
        for (const IR::AbstractSyntaxNode& node : syntax_list) {
            if (node.type == Type::If) {
                ++branch_depth;
            }
            if (node.type == Type::EndIf) {
                --branch_depth;
            }
            if (node.type == Type::Loop) {
                ++loop_depth;
            }
            if (node.type == Type::Repeat) {
                --loop_depth;
            }
            if (node.type != Type::Block) {
                continue;
            }
            for (const IR::Inst& inst : node.data.block->Instructions()) {
                const IR::Opcode op{inst.GetOpcode()};
                if (op == IR::Opcode::DemoteToHelperInvocation) {
                    if (loop_depth == 0 && branch_depth <= 1) {
                        demote_blocks.push_back(node.data.block);
                    }
                    break;
                }
                if (op == IR::Opcode::Epilogue) {
                    ++num_epilogues;
                }
            }
        }
        if (demote_blocks.empty() || num_epilogues != 1) {
            return;
        }
        auto& asl = syntax_list;
        s64 check_offset{};
        for (const IR::Block* demote_block : demote_blocks) {
            const auto start_it = asl.begin() + check_offset;
            auto check_it = std::find_if(start_it, asl.end(), [&](const IR::AbstractSyntaxNode& asn) {
                return asn.type == Type::If && asn.data.if_node.body == demote_block;
            });
            if (check_it == asl.end()) {
                return;
            }
            const IR::Block* const end_if = check_it->data.if_node.merge;
            check_offset = std::distance(asl.begin(), check_it) + 1;
            check_it = std::find_if(check_it + 1, asl.end(),
                                    [&](const IR::AbstractSyntaxNode& asn) {
                                        return asn.type == Type::Block &&
                                               asn.data.block == demote_block;
                                    });
            if (check_it == asl.end()) {
                return;
            }
            check_it = std::find_if(check_it + 1, asl.end(),
                                    [&](const IR::AbstractSyntaxNode& asn) {
                                        return asn.type == Type::EndIf &&
                                               asn.data.end_if.merge == end_if;
                                    });
            if (check_it == asl.end()) {
                return;
            }
        }
        s64 last_iterator_offset{};
        for (const IR::Block* demote_block : demote_blocks) {
            const auto start_it = asl.begin() + last_iterator_offset;
            auto asl_it = std::find_if(start_it, asl.end(), [&](const IR::AbstractSyntaxNode& asn) {
                return asn.type == Type::If && asn.data.if_node.body == demote_block;
            });
            if (asl_it == asl.end()) {
                return;
            }
            const IR::Block* const end_if = asl_it->data.if_node.merge;
            demote_conds.push_back(asl_it->data.if_node.cond);
            last_iterator_offset = std::distance(asl.begin(), asl_it);

            asl_it = asl.erase(asl_it);
            asl_it = std::find_if(asl_it, asl.end(), [&](const IR::AbstractSyntaxNode& asn) {
                return asn.type == Type::Block && asn.data.block == demote_block;
            });
            if (asl_it == asl.end()) {
                return;
            }

            asl_it = asl.erase(asl_it);
            asl_it = std::find_if(asl_it, asl.end(), [&](const IR::AbstractSyntaxNode& asn) {
                return asn.type == Type::EndIf && asn.data.end_if.merge == end_if;
            });
            if (asl_it == asl.end()) {
                return;
            }
            asl.erase(asl_it);
        }
        const auto epilogue_func = [](const IR::AbstractSyntaxNode& asn) {
            if (asn.type != Type::Block) {
                return false;
            }
            for (const auto& inst : asn.data.block->Instructions()) {
                if (inst.GetOpcode() == IR::Opcode::Epilogue) {
                    return true;
                }
            }
            return false;
        };
        const auto reverse_it = std::find_if(asl.rbegin(), asl.rend(), epilogue_func);
        if (reverse_it == asl.rend()) {
            return;
        }
        auto return_block_it = (reverse_it + 1).base();
        if (return_block_it == asl.begin() || std::prev(return_block_it)->type != Type::Block) {
            IR::Block* const combine_block = return_block_it->data.block;
            for (IR::Inst& inst : combine_block->Instructions()) {
                if (inst.GetOpcode() == IR::Opcode::Epilogue) {
                    inst.Invalidate();
                }
            }
            IR::Block* const new_return_block = block_pool.Create(inst_pool);
            IR::IREmitter{*new_return_block}.Epilogue();
            combine_block->AddBranch(new_return_block);

            IR::AbstractSyntaxNode new_return_node{};
            new_return_node.type = Type::Block;
            new_return_node.data.block = new_return_block;
            return_block_it = asl.insert(std::next(return_block_it), new_return_node);
        }

        IR::IREmitter ir{*std::prev(return_block_it)->data.block};
        IR::U1 cond(IR::Value(false));
        for (const auto& demote_cond : demote_conds) {
            cond = ir.LogicalOr(cond, demote_cond);
        }
        cond.Inst()->DestructiveAddUsage(1);

        IR::AbstractSyntaxNode demote_if_node{};
        demote_if_node.type = Type::If;
        demote_if_node.data.if_node.cond = cond;
        demote_if_node.data.if_node.body = demote_blocks[0];
        demote_if_node.data.if_node.merge = return_block_it->data.block;

        IR::AbstractSyntaxNode demote_node{};
        demote_node.type = Type::Block;
        demote_node.data.block = demote_blocks[0];

        IR::AbstractSyntaxNode demote_endif_node{};
        demote_endif_node.type = Type::EndIf;
        demote_endif_node.data.end_if.merge = return_block_it->data.block;

        const auto next_it_1 = asl.insert(return_block_it, demote_endif_node);
        const auto next_it_2 = asl.insert(next_it_1, demote_node);
        asl.insert(next_it_2, demote_if_node);
    }

    ObjectPool<Statement>& stmt_pool;
    ObjectPool<IR::Inst>& inst_pool;
    ObjectPool<IR::Block>& block_pool;
    Environment& env;
    Stage stage;
    std::span<const Instruction> code;
    IR::AbstractSyntaxList& syntax_list;
    bool apply_mkw_zero_depth_fallback{VideoCommon::ShouldApplyMkwZeroDepthFallback(code)};
    bool uses_demote_to_helper{};
    const Flow::Block dummy_flow_block{};
    bool ok{false};
    std::string error_reason;
    u32 error_offset{};
    u32 error_opcode{};
};

ControlFlowResult BuildStructuredSyntaxList(ObjectPool<IR::Inst>& inst_pool,
                                            ObjectPool<IR::Block>& block_pool, Environment& env,
                                            Stage stage, std::span<const Instruction> code) {
    ControlFlowResult out;
    ObjectPool<Flow::Block> flow_block_pool{32};
    Flow::CFG cfg{env, flow_block_pool, code};
    if (!cfg.Ok()) {
        out.fallback_reason = cfg.ErrorReason();
        out.fallback_offset = cfg.ErrorOffset();
        out.fallback_opcode = cfg.ErrorOpcode();
        return out;
    }

    ObjectPool<Statement> stmt_pool{64};
    const bool converge_exits = (stage == Stage::Task || stage == Stage::Mesh);
    GotoPass goto_pass{cfg, stmt_pool, converge_exits};
    if (!goto_pass.Ok()) {
        out.fallback_reason = goto_pass.ErrorReason();
        stmt_pool.ReleaseContents();
        return out;
    }

    IR::AbstractSyntaxList syntax_list;
    TranslatePass translate_pass{inst_pool, block_pool, stmt_pool,   env,
                                 stage,     code,       goto_pass.RootStatement(),
                                 syntax_list};
    stmt_pool.ReleaseContents();
    if (!translate_pass.Ok()) {
        out.fallback_reason = translate_pass.ErrorReason();
        out.fallback_offset = translate_pass.ErrorOffset();
        out.fallback_opcode = translate_pass.ErrorOpcode();
        return out;
    }

    out.ok = true;
    out.syntax_list = std::move(syntax_list);
    return out;
}

} // namespace

ControlFlowResult BuildNativeSyntaxList(ObjectPool<IR::Inst>& inst_pool,
                                        ObjectPool<IR::Block>& block_pool, Environment& env,
                                        Stage stage, std::span<const Instruction> code) {
    ControlFlowResult out;
    if (code.empty()) {
        out.fallback_reason = "empty SM86 program";
        return out;
    }

    // Task and Mesh shaders converge all EXITs to a single epilogue via GotoPass.
    if (stage != Stage::Task && stage != Stage::Mesh) {
        std::vector<u32> loop_tail_by_header;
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
                if (loop_tail_by_header.empty()) {
                    loop_tail_by_header.resize(code.size(), 0U);
                }
                const u32 target = static_cast<u32>(bt.target_insn);
                loop_tail_by_header[target] = (std::max)(loop_tail_by_header[target], i);
            }
        }

        CFContext ctx{inst_pool, block_pool, env, stage, code, std::move(loop_tail_by_header)};
        IR::Block* entry = ctx.NewBlock();
        IR::IREmitter{*entry}.Prologue();
        IR::Block* tail = entry;
        if (ctx.EmitRange(0U, static_cast<u32>(code.size()), tail, UINT32_MAX, UINT32_MAX,
                          nullptr, false, 0U)) {
            if (tail != nullptr) {
                ctx.EmitExitBlock(tail);
            }
            out.ok = true;
            out.syntax_list = std::move(ctx.syntax_list);
            return out;
        }
        if (!ctx.needs_cfg_fallback) {
            out.fallback_reason = std::move(ctx.fallback_reason);
            out.fallback_offset = ctx.fallback_offset;
            out.fallback_opcode = ctx.fallback_opcode;
            return out;
        }
    }

    return BuildStructuredSyntaxList(inst_pool, block_pool, env, stage, code);
}

} // namespace Shader::Ampere::Translate
