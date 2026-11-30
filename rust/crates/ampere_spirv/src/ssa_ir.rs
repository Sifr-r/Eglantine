// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#![forbid(unsafe_code)]

use std::collections::{BTreeMap, BTreeSet, VecDeque};

use crate::coop_matrix::CoopConfig;
use crate::decode_sm86::{
    decode_program, AtomicOp, BoolComb, CbufRef, DecodedInsn, DecodedOp, FloatCmp, FloatSrc,
    HalfSrc, Instruction, IntCmp, MemBarrierScope, MemWidth, MufuOp, PredGuard, S2rSpecial, ShflMode,
    SrcOperand, VoteMode,
};
use crate::reflect::{
    Bindings, FallbackReason, Profile, ShaderInfo, SnapshotEnv, Stage, SPIRV_1_6_VERSION,
};

#[derive(Clone, Copy, Debug, PartialEq, Eq, PartialOrd, Ord, Hash)]
pub struct ValueId(pub u32);

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum ValType {
    Void,
    Bool,
    U32,
    F32,
    U64,
    F16x2,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum GlslOp {
    RoundEven,
    Floor,
    Ceil,
    Sin,
    Cos,
    Exp2,
    Log2,
    Sqrt,
    InverseSqrt,
    FMin,
    FMax,
    SMin,
    SMax,
    UMin,
    UMax,
    SAbs,
    FindILsb,
    FindSMsb,
    FindUMsb,
    UnpackHalf2x16,
    PackHalf2x16,
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub enum SsaOp {
    ConstU32(u32),
    ConstBool(bool),
    ConstU64(u64),
    Undef,
    ReadBuiltin(S2rSpecial),
    ReadCbuf { bank: u32, word_offset: u32 },
    ReadCbufDynamic { bank: u32, byte_offset: ValueId },
    Copy(ValueId),
    Phi(Vec<(usize, ValueId)>),
    Select { cond: ValueId, t: ValueId, f: ValueId },
    Bitcast { to: ValType, val: ValueId },
    IAdd(ValueId, ValueId),
    ISub(ValueId, ValueId),
    IMul(ValueId, ValueId),
    UMulHi(ValueId, ValueId),
    SMulHi(ValueId, ValueId),
    BitAnd(ValueId, ValueId),
    BitOr(ValueId, ValueId),
    BitXor(ValueId, ValueId),
    BitNot(ValueId),
    Shl(ValueId, ValueId),
    LShr(ValueId, ValueId),
    AShr(ValueId, ValueId),
    INeg(ValueId),
    BitCount(ValueId),
    BitReverse(ValueId),
    SBitFieldExtract { val: ValueId, offset: u32, count: u32 },
    UBitFieldExtract { val: ValueId, offset: u32, count: u32 },
    IntCmp { cmp: IntCmp, signed: bool, a: ValueId, b: ValueId },
    BoolAnd(ValueId, ValueId),
    BoolOr(ValueId, ValueId),
    BoolXor(ValueId, ValueId),
    BoolNot(ValueId),
    FAdd(ValueId, ValueId),
    FSub(ValueId, ValueId),
    FMul(ValueId, ValueId),
    FDiv(ValueId, ValueId),
    FNeg(ValueId),
    FAbs(ValueId),
    FSet { cmp: FloatCmp, a: ValueId, b: ValueId },
    Glsl1(GlslOp, ValueId),
    Glsl2(GlslOp, ValueId, ValueId),
    SConvertToF32(ValueId),
    UConvertToF32(ValueId),
    F32ConvertToS(ValueId),
    F32ConvertToU(ValueId),
    FConvertF32ToF16Lo(ValueId),
    FConvertF16LoToF32(ValueId),
    HAdd2 { a: ValueId, b: ValueId },
    HMul2 { a: ValueId, b: ValueId },
    HFma2 { a: ValueId, b: ValueId, c: ValueId },
    LoadSsboWord { ssbo_idx: usize, word_idx: ValueId },
    StoreSsboWord { ssbo_idx: usize, word_idx: ValueId, val: ValueId },
    AtomicSsboWord { ssbo_idx: usize, word_idx: ValueId, op: AtomicOp, signed: bool, data: ValueId },
    LoadSharedWord { word_idx: ValueId },
    StoreSharedWord { word_idx: ValueId, val: ValueId },
    AtomicSharedWord { word_idx: ValueId, op: AtomicOp, data: ValueId },
    AtomicSharedCas { word_idx: ValueId, comparator: ValueId, value: ValueId },
    LoadLocalWord { word_idx: ValueId },
    StoreLocalWord { word_idx: ValueId, val: ValueId },
    SubgroupShuffle { mode: ShflMode, val: ValueId, lane_or_delta: ValueId },
    SubgroupVote { mode: VoteMode, pred: ValueId },
    SubgroupBallot { pred: ValueId },
    ControlBarrier,
    MemoryBarrier { scope: MemBarrierScope },
    CoopHmma {
        depth: u32,
        a: [ValueId; 4],
        a_len: usize,
        b: [ValueId; 2],
        b_len: usize,
        c: [ValueId; 2],
    },
    CoopHmmaExtract { hmma: ValueId, word_idx: usize },
}

#[derive(Clone, Debug)]
pub struct SsaInsn {
    pub id: ValueId,
    pub ty: ValType,
    pub op: SsaOp,
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub enum MergeHint {
    None,
    Selection { merge_block: usize },
    Loop { merge_block: usize, continue_block: usize },
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub enum Terminator {
    Branch { target: usize },
    BranchCond { cond: ValueId, true_target: usize, false_target: usize },
    Return,
    Unreachable,
}

#[derive(Clone, Debug)]
pub struct SsaBlock {
    pub id: usize,
    pub insns: Vec<SsaInsn>,
    pub merge: MergeHint,
    pub terminator: Terminator,
}

/// Complete lowered and optimized SSA program ready for direct SPIR-V 1.6 emission.
#[derive(Clone, Debug)]
pub struct SsaProgram {
    pub stage: Stage,
    pub workgroup_size: [u32; 3],
    pub shared_memory_bytes: u32,
    pub local_memory_bytes: u32,
    pub coop_config: CoopConfig,
    pub profile: Profile,
    pub initial_bindings: Bindings,
    pub bindings: Bindings,
    pub info: ShaderInfo,
    pub blocks: Vec<SsaBlock>,
    pub next_value_id: u32,
    pub uses_dynamic_cbuf: bool,
}

/// Compile-time metadata passed in alongside SM86 instructions.
#[derive(Clone, Debug)]
pub struct LowerInput<'a> {
    pub stage: Stage,
    pub program_key: u64,
    pub code: &'a [Instruction],
    pub workgroup_size: [u32; 3],
    pub local_memory_size: u32,
    pub shared_memory_size: u32,
    pub profile: Profile,
    pub bindings: Bindings,
    pub snapshot: SnapshotEnv,
}

#[derive(Clone, Copy, Debug)]
struct PtrOrigin {
    bank: u32,
    cbuf_offset: u32,
    byte_offset: ValueId,
}

#[derive(Clone, Debug)]
struct RegState {
    r: [ValueId; 255],
    ur: [ValueId; 63],
    p: [ValueId; 7],
    up: [ValueId; 7],
    r_ptr: [Option<PtrOrigin>; 255],
    ur_ptr: [Option<PtrOrigin>; 63],
    r_cbuf_hi: [Option<(u32, u32)>; 255],
    ur_cbuf_hi: [Option<(u32, u32)>; 63],
}

#[derive(Clone, Debug)]
enum CfgNode {
    Range { start: usize, end_excl: usize },
    If {
        cond: PredGuard,
        then_nodes: Vec<CfgNode>,
        else_nodes: Vec<CfgNode>,
    },
    Loop {
        body_nodes: Vec<CfgNode>,
        continue_cond: PredGuard,
        continue_negated: bool,
    },
}

struct SsaBuilder<'a> {
    stage: Stage,
    program_key: u64,
    total_sm86_insns: usize,
    decoded: Vec<DecodedInsn>,
    profile: Profile,
    coop_config: CoopConfig,
    snapshot: &'a SnapshotEnv,
    info: ShaderInfo,
    blocks: Vec<SsaBlock>,
    next_id: u32,
    workgroup_size: [u32; 3],
    shared_bytes_needed: u32,
    local_bytes_needed: u32,
    uses_dynamic_cbuf: bool,
    zero_u32: ValueId,
    one_u32: ValueId,
    true_bool: ValueId,
    false_bool: ValueId,
}

impl<'a> SsaBuilder<'a> {
    fn alloc_val(&mut self, block_idx: usize, ty: ValType, op: SsaOp) -> ValueId {
        let id = ValueId(self.next_id);
        self.next_id += 1;
        self.blocks[block_idx].insns.push(SsaInsn { id, ty, op });
        id
    }

    fn emit_void(&mut self, block_idx: usize, op: SsaOp) {
        let id = ValueId(self.next_id);
        self.next_id += 1;
        self.blocks[block_idx].insns.push(SsaInsn {
            id,
            ty: ValType::Void,
            op,
        });
    }

    fn new_block(&mut self) -> usize {
        let id = self.blocks.len();
        self.blocks.push(SsaBlock {
            id,
            insns: Vec::new(),
            merge: MergeHint::None,
            terminator: Terminator::Return,
        });
        id
    }

    fn const_u32(&mut self, blk: usize, v: u32) -> ValueId {
        if v == 0 {
            return self.zero_u32;
        }
        if v == 1 {
            return self.one_u32;
        }
        self.alloc_val(blk, ValType::U32, SsaOp::ConstU32(v))
    }

    fn read_pred_impl(
        &mut self,
        blk: usize,
        state: &RegState,
        is_uniform: bool,
        pred: PredGuard,
    ) -> ValueId {
        let base = if pred.id == 7 {
            self.true_bool
        } else if is_uniform {
            state.up[pred.id as usize]
        } else {
            state.p[pred.id as usize]
        };
        if pred.neg {
            if base == self.true_bool {
                self.false_bool
            } else if base == self.false_bool {
                self.true_bool
            } else {
                self.alloc_val(blk, ValType::Bool, SsaOp::BoolNot(base))
            }
        } else {
            base
        }
    }

    fn read_pred(&mut self, blk: usize, state: &RegState, pred: PredGuard) -> ValueId {
        self.read_pred_impl(blk, state, false, pred)
    }

    fn read_upred(&mut self, blk: usize, state: &RegState, pred: PredGuard) -> ValueId {
        self.read_pred_impl(blk, state, true, pred)
    }

    fn accum_add_carry(
        &mut self,
        blk: usize,
        sum: &mut ValueId,
        total_carries: &mut ValueId,
        addend: ValueId,
    ) {
        let next_sum = self.alloc_val(blk, ValType::U32, SsaOp::IAdd(*sum, addend));
        let carry = self.alloc_val(
            blk,
            ValType::Bool,
            SsaOp::IntCmp { cmp: IntCmp::Lt, signed: false, a: next_sum, b: *sum },
        );
        let carry_u = self.select_u32_bool(blk, carry);
        *total_carries = self.alloc_val(blk, ValType::U32, SsaOp::IAdd(*total_carries, carry_u));
        *sum = next_sum;
    }

    #[inline]
    fn read_reg(&self, state: &RegState, r: u8) -> ValueId {
        if (r as usize) < 255 {
            state.r[r as usize]
        } else {
            self.zero_u32
        }
    }

    #[inline]
    fn read_ureg(&self, state: &RegState, ur: u8) -> ValueId {
        if (ur as usize) < 63 {
            state.ur[ur as usize]
        } else {
            self.zero_u32
        }
    }

    fn write_reg(&self, state: &mut RegState, dst: u8, val: ValueId, ptr: Option<PtrOrigin>) {
        if (dst as usize) < 255 {
            state.r[dst as usize] = val;
            state.r_ptr[dst as usize] = ptr;
            state.r_cbuf_hi[dst as usize] = None;
        }
    }

    fn write_ureg(&self, state: &mut RegState, dst_ur: u8, val: ValueId, ptr: Option<PtrOrigin>) {
        if (dst_ur as usize) < 63 {
            state.ur[dst_ur as usize] = val;
            state.ur_ptr[dst_ur as usize] = ptr;
            state.ur_cbuf_hi[dst_ur as usize] = None;
        }
    }

    fn eval_src(&mut self, blk: usize, state: &RegState, src: SrcOperand) -> ValueId {
        match src {
            SrcOperand::Zero => self.zero_u32,
            SrcOperand::Reg(r) => self.read_reg(state, r),
            SrcOperand::UReg(ur) => self.read_ureg(state, ur),
            SrcOperand::Imm32(v) => self.const_u32(blk, v),
            SrcOperand::Cbuf(cbuf) => {
                let bank = u32::from(cbuf.bank);
                let offset = u32::from(cbuf.offset);
                if let Some(imm) = self.snapshot.lookup_replacement(bank, offset) {
                    self.info.record_cbuf_read(bank, offset, 4);
                    return self.const_u32(blk, imm);
                }
                self.info.record_cbuf_read(bank, offset, 4);
                self.alloc_val(
                    blk,
                    ValType::U32,
                    SsaOp::ReadCbuf {
                        bank,
                        word_offset: offset / 4,
                    },
                )
            }
        }
    }

    fn src_ptr(&self, state: &RegState, src: SrcOperand) -> Option<PtrOrigin> {
        match src {
            SrcOperand::Reg(r) if (r as usize) < 255 => state.r_ptr[r as usize],
            SrcOperand::UReg(ur) if (ur as usize) < 63 => state.ur_ptr[ur as usize],
            _ => None,
        }
    }

    fn eval_float_src(&mut self, blk: usize, state: &RegState, src: FloatSrc) -> ValueId {
        let bits = self.eval_src(blk, state, src.op);
        let mut f = self.alloc_val(blk, ValType::F32, SsaOp::Bitcast { to: ValType::F32, val: bits });
        if src.abs {
            f = self.alloc_val(blk, ValType::F32, SsaOp::FAbs(f));
        }
        if src.neg {
            f = self.alloc_val(blk, ValType::F32, SsaOp::FNeg(f));
        }
        f
    }

    #[allow(clippy::wrong_self_convention)]
    fn to_u32_bits(&mut self, blk: usize, f: ValueId) -> ValueId {
        self.alloc_val(blk, ValType::U32, SsaOp::Bitcast { to: ValType::U32, val: f })
    }

    fn eval_half_src(&mut self, blk: usize, state: &RegState, src: HalfSrc) -> ValueId {
        let mut raw = self.eval_src(blk, state, src.op);
        if src.swizzle == 2 {
            let m = self.const_u32(blk, 0xffff);
            let lo = self.alloc_val(blk, ValType::U32, SsaOp::BitAnd(raw, m));
            let c16 = self.const_u32(blk, 16);
            let hi = self.alloc_val(blk, ValType::U32, SsaOp::Shl(lo, c16));
            raw = self.alloc_val(blk, ValType::U32, SsaOp::BitOr(lo, hi));
        } else if src.swizzle == 3 {
            let c16 = self.const_u32(blk, 16);
            let lo = self.alloc_val(blk, ValType::U32, SsaOp::LShr(raw, c16));
            let m = self.const_u32(blk, 0xffff_0000);
            let hi = self.alloc_val(blk, ValType::U32, SsaOp::BitAnd(raw, m));
            raw = self.alloc_val(blk, ValType::U32, SsaOp::BitOr(lo, hi));
        }
        let mut unpacked = self.alloc_val(
            blk,
            ValType::F16x2,
            SsaOp::Bitcast {
                to: ValType::F16x2,
                val: raw,
            },
        );
        if src.abs {
            unpacked = self.alloc_val(blk, ValType::F16x2, SsaOp::FAbs(unpacked));
        }
        if src.neg {
            unpacked = self.alloc_val(blk, ValType::F16x2, SsaOp::FNeg(unpacked));
        }
        unpacked
    }

    fn saturate_f32(&mut self, blk: usize, f: ValueId) -> ValueId {
        let z = self.alloc_val(blk, ValType::F32, SsaOp::Bitcast { to: ValType::F32, val: self.zero_u32 });
        let one_bits = self.const_u32(blk, 1.0f32.to_bits());
        let one = self.alloc_val(blk, ValType::F32, SsaOp::Bitcast { to: ValType::F32, val: one_bits });
        let lo = self.alloc_val(blk, ValType::F32, SsaOp::Glsl2(GlslOp::FMax, f, z));
        self.alloc_val(blk, ValType::F32, SsaOp::Glsl2(GlslOp::FMin, lo, one))
    }

    fn combine_pred(&mut self, blk: usize, state: &RegState, base: ValueId, comb: BoolComb, accum: PredGuard) -> ValueId {
        if accum.is_always_true() && comb == BoolComb::And {
            return base;
        }
        let acc = self.read_pred(blk, state, accum);
        match comb {
            BoolComb::And => self.alloc_val(blk, ValType::Bool, SsaOp::BoolAnd(base, acc)),
            BoolComb::Or => self.alloc_val(blk, ValType::Bool, SsaOp::BoolOr(base, acc)),
            BoolComb::Xor => self.alloc_val(blk, ValType::Bool, SsaOp::BoolXor(base, acc)),
        }
    }

    fn maybe_mkw_workaround(&mut self, sm86_index: usize, blk: usize, state: &mut RegState) {
        if self.program_key == 0x5a4f_3726_590e_fb17u64
            && self.total_sm86_insns * 16 == 0x3b0
            && sm86_index == (0x2d0 / 16)
        {
            let r8 = state.r[8];
            let r9 = state.r[9];
            let r4 = state.r[4];
            let any = self.alloc_val(blk, ValType::U32, SsaOp::BitOr(r8, r9));
            let empty = self.alloc_val(
                blk,
                ValType::Bool,
                SsaOp::IntCmp {
                    cmp: IntCmp::Eq,
                    signed: false,
                    a: any,
                    b: self.zero_u32,
                },
            );
            let one_f32_bits = self.const_u32(blk, 0x3f80_0000u32);
            let mask = self.alloc_val(
                blk,
                ValType::U32,
                SsaOp::Select {
                    cond: empty,
                    t: one_f32_bits,
                    f: self.zero_u32,
                },
            );
            let fixed = self.alloc_val(blk, ValType::U32, SsaOp::BitOr(r4, mask));
            self.write_reg(state, 4, fixed, state.r_ptr[4]);
        }
    }

    fn lower_node_seq(
        &mut self,
        nodes: &[CfgNode],
        cur_blk: &mut usize,
        state: &mut RegState,
        active: &mut bool,
    ) -> Result<(), FallbackReason> {
        for node in nodes {
            if !*active {
                break;
            }
            self.lower_node(node, cur_blk, state, active)?;
        }
        Ok(())
    }

    fn lower_node(
        &mut self,
        node: &CfgNode,
        cur_blk: &mut usize,
        state: &mut RegState,
        active: &mut bool,
    ) -> Result<(), FallbackReason> {
        match node {
            CfgNode::Range { start, end_excl } => {
                self.lower_range_node(*start, *end_excl, cur_blk, state, active)
            }
            CfgNode::If {
                cond,
                then_nodes,
                else_nodes,
            } => self.lower_if_node(*cond, then_nodes, else_nodes, cur_blk, state, active),
            CfgNode::Loop {
                body_nodes,
                continue_cond,
                continue_negated,
            } => self.lower_loop_node(
                body_nodes,
                *continue_cond,
                *continue_negated,
                cur_blk,
                state,
                active,
            ),
        }
    }

    fn lower_range_node(
        &mut self,
        start: usize,
        end_excl: usize,
        cur_blk: &mut usize,
        state: &mut RegState,
        active: &mut bool,
    ) -> Result<(), FallbackReason> {
        for idx in start..end_excl {
            if !*active {
                break;
            }
            self.maybe_mkw_workaround(idx, *cur_blk, state);
            let decoded = self.decoded[idx];
            self.lower_single_insn(decoded, cur_blk, state, active)?;
        }
        Ok(())
    }

    fn lower_if_node(
        &mut self,
        cond: PredGuard,
        then_nodes: &[CfgNode],
        else_nodes: &[CfgNode],
        cur_blk: &mut usize,
        state: &mut RegState,
        active: &mut bool,
    ) -> Result<(), FallbackReason> {
        let cond_val = self.read_pred(*cur_blk, state, cond);
        let then_blk = self.new_block();
        let else_blk = self.new_block();
        let merge_blk = self.new_block();

        self.blocks[*cur_blk].merge = MergeHint::Selection {
            merge_block: merge_blk,
        };
        self.blocks[*cur_blk].terminator = Terminator::BranchCond {
            cond: cond_val,
            true_target: then_blk,
            false_target: else_blk,
        };

        let (then_cur, then_state, then_active) =
            self.lower_if_arm(then_blk, merge_blk, state, then_nodes)?;
        let (else_cur, else_state, else_active) =
            self.lower_if_arm(else_blk, merge_blk, state, else_nodes)?;

        self.merge_states(
            merge_blk,
            state,
            then_active.then_some((then_cur, &then_state)),
            else_active.then_some((else_cur, &else_state)),
            active,
        );
        *cur_blk = merge_blk;
        Ok(())
    }

    fn lower_if_arm(
        &mut self,
        arm_blk: usize,
        merge_blk: usize,
        entry_state: &RegState,
        nodes: &[CfgNode],
    ) -> Result<(usize, RegState, bool), FallbackReason> {
        let mut arm_cur = arm_blk;
        let mut arm_state = entry_state.clone();
        let mut arm_active = true;
        self.lower_node_seq(nodes, &mut arm_cur, &mut arm_state, &mut arm_active)?;
        if arm_active {
            self.blocks[arm_cur].terminator = Terminator::Branch { target: merge_blk };
        }
        Ok((arm_cur, arm_state, arm_active))
    }

    fn lower_loop_node(
        &mut self,
        body_nodes: &[CfgNode],
        continue_cond: PredGuard,
        continue_negated: bool,
        cur_blk: &mut usize,
        state: &mut RegState,
        active: &mut bool,
    ) -> Result<(), FallbackReason> {
        let modified = collect_modified_regs(body_nodes, &self.decoded);
        let preheader = *cur_blk;
        let snapshot = LoopBuilderSnapshot::capture(self, preheader);
        let mut working_entry_state = state.clone();

        let merge_blk = loop {
            *state = working_entry_state.clone();
            let header_blk = self.new_block();
            let body_entry = self.new_block();
            let continue_blk = self.new_block();
            let merge_blk = self.new_block();

            self.blocks[preheader].terminator = Terminator::Branch { target: header_blk };
            let phis = self.alloc_loop_phis(header_blk, state, &modified);

            self.blocks[header_blk].merge = MergeHint::Loop {
                merge_block: merge_blk,
                continue_block: continue_blk,
            };
            self.blocks[header_blk].terminator = Terminator::Branch { target: body_entry };

            let mut body_cur = body_entry;
            let mut body_active = true;
            self.lower_node_seq(body_nodes, &mut body_cur, state, &mut body_active)?;

            if body_active {
                let (bad_r, bad_ur) = find_invalid_loop_ptrs(state, &phis);
                if !bad_r.is_empty() || !bad_ur.is_empty() {
                    snapshot.restore(self, preheader);
                    clear_invalid_loop_ptrs(&mut working_entry_state, &bad_r, &bad_ur);
                    continue;
                }

                let raw_cond = self.read_pred(body_cur, state, continue_cond);
                let loop_cond = if continue_negated {
                    self.alloc_val(body_cur, ValType::Bool, SsaOp::BoolNot(raw_cond))
                } else {
                    raw_cond
                };
                self.blocks[body_cur].terminator = Terminator::BranchCond {
                    cond: loop_cond,
                    true_target: continue_blk,
                    false_target: merge_blk,
                };
                self.blocks[continue_blk].terminator = Terminator::Branch { target: header_blk };
                self.patch_loop_phis(header_blk, preheader, continue_blk, phis, Some(state));
            } else {
                self.blocks[continue_blk].terminator = Terminator::Branch { target: header_blk };
                self.patch_loop_phis(header_blk, preheader, continue_blk, phis, None);
                *active = false;
            }
            break merge_blk;
        };

        *cur_blk = merge_blk;
        Ok(())
    }

    fn alloc_loop_phis(
        &mut self,
        header_blk: usize,
        state: &mut RegState,
        modified: &ModifiedSet,
    ) -> LoopPhis {
        let mut phis = LoopPhis::default();
        for &reg in &modified.r {
            let phi = self.alloc_val(header_blk, ValType::U32, SsaOp::Phi(Vec::new()));
            let init = state.r[reg as usize];
            state.r[reg as usize] = phi;
            phis.r.push((reg, phi, init));
            if let Some(orig) = state.r_ptr[reg as usize] {
                let ptr_phi = self.alloc_val(header_blk, ValType::U32, SsaOp::Phi(Vec::new()));
                state.r_ptr[reg as usize] = Some(PtrOrigin {
                    byte_offset: ptr_phi,
                    ..orig
                });
                phis.r_ptr.push((reg, ptr_phi, orig));
            }
        }
        for &ur in &modified.ur {
            let phi = self.alloc_val(header_blk, ValType::U32, SsaOp::Phi(Vec::new()));
            let init = state.ur[ur as usize];
            state.ur[ur as usize] = phi;
            phis.ur.push((ur, phi, init));
            if let Some(orig) = state.ur_ptr[ur as usize] {
                let ptr_phi = self.alloc_val(header_blk, ValType::U32, SsaOp::Phi(Vec::new()));
                state.ur_ptr[ur as usize] = Some(PtrOrigin {
                    byte_offset: ptr_phi,
                    ..orig
                });
                phis.ur_ptr.push((ur, ptr_phi, orig));
            }
        }
        for &pr in &modified.p {
            let phi = self.alloc_val(header_blk, ValType::Bool, SsaOp::Phi(Vec::new()));
            let init = state.p[pr as usize];
            state.p[pr as usize] = phi;
            phis.p.push((pr, phi, init));
        }
        for &upr in &modified.up {
            let phi = self.alloc_val(header_blk, ValType::Bool, SsaOp::Phi(Vec::new()));
            let init = state.up[upr as usize];
            state.up[upr as usize] = phi;
            phis.up.push((upr, phi, init));
        }
        phis
    }

    fn patch_loop_phis(
        &mut self,
        header_blk: usize,
        preheader: usize,
        continue_blk: usize,
        phis: LoopPhis,
        back_state: Option<&RegState>,
    ) {
        let header = &mut self.blocks[header_blk];
        for (reg, phi_id, init) in phis.r {
            let back = back_state.map_or(init, |s| s.r[reg as usize]);
            patch_phi(header, phi_id, vec![(preheader, init), (continue_blk, back)]);
        }
        for (ur, phi_id, init) in phis.ur {
            let back = back_state.map_or(init, |s| s.ur[ur as usize]);
            patch_phi(header, phi_id, vec![(preheader, init), (continue_blk, back)]);
        }
        for (pr, phi_id, init) in phis.p {
            let back = back_state.map_or(init, |s| s.p[pr as usize]);
            patch_phi(header, phi_id, vec![(preheader, init), (continue_blk, back)]);
        }
        for (upr, phi_id, init) in phis.up {
            let back = back_state.map_or(init, |s| s.up[upr as usize]);
            patch_phi(header, phi_id, vec![(preheader, init), (continue_blk, back)]);
        }
        for (reg, phi_id, init_orig) in phis.r_ptr {
            let back = back_state.map_or(init_orig.byte_offset, |s| {
                s.r_ptr[reg as usize]
                    .expect("verified pointer provenance")
                    .byte_offset
            });
            patch_phi(
                header,
                phi_id,
                vec![(preheader, init_orig.byte_offset), (continue_blk, back)],
            );
        }
        for (ur, phi_id, init_orig) in phis.ur_ptr {
            let back = back_state.map_or(init_orig.byte_offset, |s| {
                s.ur_ptr[ur as usize]
                    .expect("verified pointer provenance")
                    .byte_offset
            });
            patch_phi(
                header,
                phi_id,
                vec![(preheader, init_orig.byte_offset), (continue_blk, back)],
            );
        }
    }

    fn merge_ptr_phi(
        &mut self,
        merge_blk: usize,
        lb: usize,
        left: Option<PtrOrigin>,
        rb: usize,
        right: Option<PtrOrigin>,
    ) -> Option<PtrOrigin> {
        let (Some(l), Some(r)) = (left, right) else {
            return None;
        };
        if l.bank != r.bank || l.cbuf_offset != r.cbuf_offset {
            return None;
        }
        let byte_offset = if l.byte_offset == r.byte_offset {
            l.byte_offset
        } else {
            self.alloc_val(
                merge_blk,
                ValType::U32,
                SsaOp::Phi(vec![(lb, l.byte_offset), (rb, r.byte_offset)]),
            )
        };
        Some(PtrOrigin {
            bank: l.bank,
            cbuf_offset: l.cbuf_offset,
            byte_offset,
        })
    }

    fn select_ptr(
        &mut self,
        blk: usize,
        cond: ValueId,
        t_opt: Option<PtrOrigin>,
        f_opt: Option<PtrOrigin>,
    ) -> Option<PtrOrigin> {
        let (Some(t), Some(f)) = (t_opt, f_opt) else {
            return None;
        };
        if t.bank != f.bank || t.cbuf_offset != f.cbuf_offset {
            return None;
        }
        let byte_offset = if t.byte_offset == f.byte_offset {
            t.byte_offset
        } else {
            self.alloc_val(
                blk,
                ValType::U32,
                SsaOp::Select {
                    cond,
                    t: t.byte_offset,
                    f: f.byte_offset,
                },
            )
        };
        Some(PtrOrigin {
            bank: t.bank,
            cbuf_offset: t.cbuf_offset,
            byte_offset,
        })
    }

    fn merge_states(
        &mut self,
        merge_blk: usize,
        out: &mut RegState,
        left: Option<(usize, &RegState)>,
        right: Option<(usize, &RegState)>,
        active: &mut bool,
    ) {
        match (left, right) {
            (None, None) => {
                *active = false;
                self.blocks[merge_blk].terminator = Terminator::Unreachable;
            }
            (Some((_, s)), None) | (None, Some((_, s))) => {
                *out = s.clone();
            }
            (Some((lb, ls)), Some((rb, rs))) => {
                *out = ls.clone();
                for i in 0..255 {
                    if ls.r[i] != rs.r[i] {
                        out.r[i] = self.alloc_val(
                            merge_blk,
                            ValType::U32,
                            SsaOp::Phi(vec![(lb, ls.r[i]), (rb, rs.r[i])]),
                        );
                    }
                    out.r_ptr[i] = self.merge_ptr_phi(merge_blk, lb, ls.r_ptr[i], rb, rs.r_ptr[i]);
                }
                for i in 0..63 {
                    if ls.ur[i] != rs.ur[i] {
                        out.ur[i] = self.alloc_val(
                            merge_blk,
                            ValType::U32,
                            SsaOp::Phi(vec![(lb, ls.ur[i]), (rb, rs.ur[i])]),
                        );
                    }
                    out.ur_ptr[i] =
                        self.merge_ptr_phi(merge_blk, lb, ls.ur_ptr[i], rb, rs.ur_ptr[i]);
                }
                for i in 0..7 {
                    if ls.p[i] != rs.p[i] {
                        out.p[i] = self.alloc_val(
                            merge_blk,
                            ValType::Bool,
                            SsaOp::Phi(vec![(lb, ls.p[i]), (rb, rs.p[i])]),
                        );
                    }
                    if ls.up[i] != rs.up[i] {
                        out.up[i] = self.alloc_val(
                            merge_blk,
                            ValType::Bool,
                            SsaOp::Phi(vec![(lb, ls.up[i]), (rb, rs.up[i])]),
                        );
                    }
                }
            }
        }
    }

    fn lower_single_insn(
        &mut self,
        insn: DecodedInsn,
        cur_blk: &mut usize,
        state: &mut RegState,
        active: &mut bool,
    ) -> Result<(), FallbackReason> {
        if insn.guard.is_always_false() || matches!(insn.op, DecodedOp::Nop) {
            return Ok(());
        }
        if let DecodedOp::Unsupported { raw_opcode, reason } = insn.op {
            return Err(FallbackReason {
                offset: (insn.index * 16) as u32,
                opcode: raw_opcode,
                reason,
            });
        }
        if matches!(insn.op, DecodedOp::Exit) {
            if insn.guard.is_always_true() {
                self.blocks[*cur_blk].terminator = Terminator::Return;
                *active = false;
                return Ok(());
            }
            // Predicated EXIT: continue in !guard branch; guarded branch returns.
            let cond = self.read_pred(*cur_blk, state, insn.guard);
            let exit_blk = self.new_block();
            let cont_blk = self.new_block();
            self.blocks[*cur_blk].merge = MergeHint::Selection {
                merge_block: cont_blk,
            };
            self.blocks[*cur_blk].terminator = Terminator::BranchCond {
                cond,
                true_target: exit_blk,
                false_target: cont_blk,
            };
            self.blocks[exit_blk].terminator = Terminator::Return;
            *cur_blk = cont_blk;
            return Ok(());
        }

        // Barriers cannot safely run inside divergent conditional branches.
        if !insn.guard.is_always_true()
            && matches!(insn.op, DecodedOp::BarSync { .. } | DecodedOp::Membar { .. })
        {
            return Err(FallbackReason {
                offset: (insn.index * 16) as u32,
                opcode: insn.raw_opcode,
                reason: "conditional barrier cannot be safely structured",
            });
        }

        if insn.guard.is_always_true() {
            return self.lower_unpredicated_op(insn, *cur_blk, state);
        }

        // General predicated instruction: clone state before/after or emit structured selection.
        let has_side_effects = matches!(
            insn.op,
            DecodedOp::Stg { .. }
                | DecodedOp::Sts { .. }
                | DecodedOp::Stl { .. }
                | DecodedOp::Ldg { .. }
                | DecodedOp::Lds { .. }
                | DecodedOp::Atoms { .. }
                | DecodedOp::AtomsCas { .. }
                | DecodedOp::Atomg { .. }
                | DecodedOp::Hmma { .. }
                | DecodedOp::Shfl { .. }
        );
        if has_side_effects {
            let cond = self.read_pred(*cur_blk, state, insn.guard);
            let then_blk = self.new_block();
            let merge_blk = self.new_block();
            self.blocks[*cur_blk].merge = MergeHint::Selection {
                merge_block: merge_blk,
            };
            self.blocks[*cur_blk].terminator = Terminator::BranchCond {
                cond,
                true_target: then_blk,
                false_target: merge_blk,
            };
            let pre_state = state.clone();
            let mut then_state = state.clone();
            self.lower_unpredicated_op(insn, then_blk, &mut then_state)?;
            self.blocks[then_blk].terminator = Terminator::Branch { target: merge_blk };
            let mut dummy_active = true;
            self.merge_states(
                merge_blk,
                state,
                Some((then_blk, &then_state)),
                Some((*cur_blk, &pre_state)),
                &mut dummy_active,
            );
            *cur_blk = merge_blk;
            Ok(())
        } else {
            let cond = self.read_pred(*cur_blk, state, insn.guard);
            let prev = state.clone();
            self.lower_unpredicated_op(insn, *cur_blk, state)?;
            for i in 0..255 {
                if state.r[i] != prev.r[i] {
                    state.r[i] = self.alloc_val(
                        *cur_blk,
                        ValType::U32,
                        SsaOp::Select {
                            cond,
                            t: state.r[i],
                            f: prev.r[i],
                        },
                    );
                }
                state.r_ptr[i] = self.select_ptr(*cur_blk, cond, state.r_ptr[i], prev.r_ptr[i]);
            }
            for i in 0..63 {
                if state.ur[i] != prev.ur[i] {
                    state.ur[i] = self.alloc_val(
                        *cur_blk,
                        ValType::U32,
                        SsaOp::Select {
                            cond,
                            t: state.ur[i],
                            f: prev.ur[i],
                        },
                    );
                }
                state.ur_ptr[i] = self.select_ptr(*cur_blk, cond, state.ur_ptr[i], prev.ur_ptr[i]);
            }
            for i in 0..7 {
                if state.p[i] != prev.p[i] {
                    state.p[i] = self.alloc_val(
                        *cur_blk,
                        ValType::Bool,
                        SsaOp::Select {
                            cond,
                            t: state.p[i],
                            f: prev.p[i],
                        },
                    );
                }
                if state.up[i] != prev.up[i] {
                    state.up[i] = self.alloc_val(
                        *cur_blk,
                        ValType::Bool,
                        SsaOp::Select {
                            cond,
                            t: state.up[i],
                            f: prev.up[i],
                        },
                    );
                }
            }
            Ok(())
        }
    }

    fn lower_unpredicated_op(
        &mut self,
        insn: DecodedInsn,
        blk: usize,
        state: &mut RegState,
    ) -> Result<(), FallbackReason> {
        match insn.op {
            DecodedOp::Nop | DecodedOp::Exit | DecodedOp::Bra { .. } => Ok(()),
            DecodedOp::Mov { .. }
            | DecodedOp::Umov { .. }
            | DecodedOp::Sel { .. }
            | DecodedOp::Cs2rZero { .. }
            | DecodedOp::S2r { .. }
            | DecodedOp::S2ur { .. }
            | DecodedOp::R2ur { .. } => self.lower_move_or_special_op(insn, blk, state),
            DecodedOp::Iadd3 { .. }
            | DecodedOp::Uiadd3 { .. }
            | DecodedOp::Imad { .. }
            | DecodedOp::Uimad { .. }
            | DecodedOp::Lea { .. }
            | DecodedOp::Ulea { .. }
            | DecodedOp::Lop3 { .. }
            | DecodedOp::Ulop3 { .. }
            | DecodedOp::Shf { .. }
            | DecodedOp::Ushf { .. }
            | DecodedOp::Isetp { .. }
            | DecodedOp::Uisetp { .. }
            | DecodedOp::Imnmx { .. }
            | DecodedOp::Iabs { .. }
            | DecodedOp::Popc { .. }
            | DecodedOp::Brev { .. }
            | DecodedOp::Flo { .. }
            | DecodedOp::Uflo { .. }
            | DecodedOp::Sgxt { .. }
            | DecodedOp::Prmt { .. } => self.lower_int_op(insn, blk, state),
            DecodedOp::Fadd { .. }
            | DecodedOp::Fmul { .. }
            | DecodedOp::Ffma { .. }
            | DecodedOp::Fmnmx { .. }
            | DecodedOp::Fsel { .. }
            | DecodedOp::Fsetp { .. }
            | DecodedOp::Mufu { .. }
            | DecodedOp::I2f { .. }
            | DecodedOp::F2i { .. }
            | DecodedOp::F2f { .. }
            | DecodedOp::Hadd2 { .. }
            | DecodedOp::Hmul2 { .. }
            | DecodedOp::Hfma2 { .. } => self.lower_float_op(insn, blk, state),
            DecodedOp::Ldc { .. }
            | DecodedOp::Uldc { .. }
            | DecodedOp::Ldg { .. }
            | DecodedOp::Stg { .. }
            | DecodedOp::Lds { .. }
            | DecodedOp::Sts { .. }
            | DecodedOp::Ldl { .. }
            | DecodedOp::Stl { .. }
            | DecodedOp::Atoms { .. }
            | DecodedOp::AtomsCas { .. }
            | DecodedOp::Atomg { .. } => self.lower_memory_op(insn, blk, state),
            DecodedOp::Shfl { .. }
            | DecodedOp::Vote { .. }
            | DecodedOp::BarSync { .. }
            | DecodedOp::Membar { .. }
            | DecodedOp::Hmma { .. } => self.lower_subgroup_or_sync_op(insn, blk, state),
            DecodedOp::Unsupported { raw_opcode, reason } => Err(FallbackReason {
                offset: (insn.index * 16) as u32,
                opcode: raw_opcode,
                reason,
            }),
        }
    }

    fn lower_move_or_special_op(
        &mut self,
        insn: DecodedInsn,
        blk: usize,
        state: &mut RegState,
    ) -> Result<(), FallbackReason> {
        let off = (insn.index * 16) as u32;
        match insn.op {
            DecodedOp::Mov { dst, src } => {
                let v = self.eval_src(blk, state, src);
                let ptr = self.src_ptr(state, src);
                self.write_reg(state, dst, v, ptr);
                if let SrcOperand::Cbuf(cbuf) = src {
                    if (dst as usize) < 255 {
                        state.r_cbuf_hi[dst as usize] = Some((u32::from(cbuf.bank), u32::from(cbuf.offset)));
                    }
                }
            }
            DecodedOp::Umov { dst_ur, src } => {
                let v = self.eval_src(blk, state, src);
                let ptr = self.src_ptr(state, src);
                self.write_ureg(state, dst_ur, v, ptr);
                if let SrcOperand::Cbuf(cbuf) = src {
                    if (dst_ur as usize) < 63 {
                        state.ur_cbuf_hi[dst_ur as usize] = Some((u32::from(cbuf.bank), u32::from(cbuf.offset)));
                    }
                }
            }
            DecodedOp::Sel { dst, a, b, pred } => {
                let cond = self.read_pred(blk, state, pred);
                let va = self.eval_src(blk, state, a);
                let vb = self.eval_src(blk, state, b);
                let v = self.alloc_val(blk, ValType::U32, SsaOp::Select { cond, t: va, f: vb });
                self.write_reg(state, dst, v, None);
            }
            DecodedOp::Cs2rZero { dst } => {
                self.write_reg(state, dst, self.zero_u32, None);
            }
            DecodedOp::S2r { dst, special } => {
                let v = self.lower_special(blk, special, off, insn.raw_opcode)?;
                self.write_reg(state, dst, v, None);
            }
            DecodedOp::S2ur { dst_ur, special } => {
                let v = self.lower_special(blk, special, off, insn.raw_opcode)?;
                self.write_ureg(state, dst_ur, v, None);
            }
            DecodedOp::R2ur { dst_ur, src } => {
                let v = self.read_reg(state, src);
                let ptr = if (src as usize) < 255 {
                    state.r_ptr[src as usize]
                } else {
                    None
                };
                self.write_ureg(state, dst_ur, v, ptr);
            }
            _ => {}
        }
        Ok(())
    }

    fn lower_int_op(
        &mut self,
        insn: DecodedInsn,
        blk: usize,
        state: &mut RegState,
    ) -> Result<(), FallbackReason> {
        match insn.op {
            DecodedOp::Iadd3 { .. } => self.lower_iadd3(blk, state, insn.op),
            DecodedOp::Uiadd3 { .. } => self.lower_uiadd3(blk, state, insn.op),
            DecodedOp::Imad { .. } | DecodedOp::Uimad { .. } => return self.lower_imad_op(insn, blk, state),
            DecodedOp::Lea { .. } => self.lower_lea(blk, state, insn.op),
            DecodedOp::Ulea { .. } => return self.lower_ulea(insn, blk, state),
            DecodedOp::Lop3 { .. }
            | DecodedOp::Ulop3 { .. }
            | DecodedOp::Shf { .. }
            | DecodedOp::Ushf { .. }
            | DecodedOp::Isetp { .. }
            | DecodedOp::Uisetp { .. } => self.lower_logic_shift_cmp_op(blk, state, insn.op),
            DecodedOp::Imnmx { dst, a, b, pred_min, signed } => {
                let va = self.eval_src(blk, state, a);
                let vb = self.eval_src(blk, state, b);
                let use_min = self.read_pred(blk, state, pred_min);
                let min_v = self.alloc_val(blk, ValType::U32, SsaOp::Glsl2(if signed { GlslOp::SMin } else { GlslOp::UMin }, va, vb));
                let max_v = self.alloc_val(blk, ValType::U32, SsaOp::Glsl2(if signed { GlslOp::SMax } else { GlslOp::UMax }, va, vb));
                let res = self.alloc_val(blk, ValType::U32, SsaOp::Select { cond: use_min, t: min_v, f: max_v });
                self.write_reg(state, dst, res, None);
            }
            DecodedOp::Iabs { dst, src } => {
                let v = self.eval_src(blk, state, src);
                let abs_v = self.alloc_val(blk, ValType::U32, SsaOp::Glsl1(GlslOp::SAbs, v));
                self.write_reg(state, dst, abs_v, None);
            }
            DecodedOp::Popc { dst, src } => {
                let v = self.eval_src(blk, state, src);
                let bc = self.alloc_val(blk, ValType::U32, SsaOp::BitCount(v));
                self.write_reg(state, dst, bc, None);
            }
            DecodedOp::Brev { dst, src } => {
                let v = self.eval_src(blk, state, src);
                let br = self.alloc_val(blk, ValType::U32, SsaOp::BitReverse(v));
                self.write_reg(state, dst, br, None);
            }
            DecodedOp::Flo { .. } | DecodedOp::Uflo { .. } => self.lower_flo_op(blk, state, insn.op),
            DecodedOp::Sgxt { dst, src, width, signed } => {
                let v = self.eval_src(blk, state, src);
                let res = if width == 0 {
                    self.zero_u32
                } else if width >= 32 {
                    v
                } else if signed {
                    self.alloc_val(blk, ValType::U32, SsaOp::SBitFieldExtract { val: v, offset: 0, count: width })
                } else {
                    self.alloc_val(blk, ValType::U32, SsaOp::UBitFieldExtract { val: v, offset: 0, count: width })
                };
                self.write_reg(state, dst, res, None);
            }
            DecodedOp::Prmt { dst, a, sel, c } => self.lower_prmt(blk, state, dst, a, sel, c),
            _ => {}
        }
        Ok(())
    }

    fn lower_iadd3(&mut self, blk: usize, state: &mut RegState, op: DecodedOp) {
        let DecodedOp::Iadd3 {
            dst,
            a,
            b,
            c,
            neg_a,
            neg_b,
            neg_c,
            x_mode,
            carry_in0,
            carry_in1,
            carry_out0,
            carry_out1,
        } = op
        else {
            return;
        };
        let va_raw = self.eval_src(blk, state, a);
        let vb_raw = self.eval_src(blk, state, b);
        let vc_raw = self.eval_src(blk, state, c);
        let va = if neg_a { self.alloc_val(blk, ValType::U32, SsaOp::BitNot(va_raw)) } else { va_raw };
        let vb = if neg_b { self.alloc_val(blk, ValType::U32, SsaOp::BitNot(vb_raw)) } else { vb_raw };
        let vc = if neg_c { self.alloc_val(blk, ValType::U32, SsaOp::BitNot(vc_raw)) } else { vc_raw };

        let mut sum = self.alloc_val(blk, ValType::U32, SsaOp::IAdd(va, vb));
        let c0 = self.alloc_val(
            blk,
            ValType::Bool,
            SsaOp::IntCmp { cmp: IntCmp::Lt, signed: false, a: sum, b: va },
        );
        let mut total_carries = self.select_u32_bool(blk, c0);
        self.accum_add_carry(blk, &mut sum, &mut total_carries, vc);

        if !x_mode && (neg_a || neg_b || neg_c) {
            self.accum_add_carry(blk, &mut sum, &mut total_carries, self.one_u32);
        } else if x_mode {
            for cin in [carry_in0, carry_in1] {
                if cin == 15 {
                    continue;
                }
                let g = PredGuard { neg: (cin & 8) != 0, id: cin & 7 };
                let p = self.read_pred(blk, state, g);
                let pu = self.select_u32_bool(blk, p);
                self.accum_add_carry(blk, &mut sum, &mut total_carries, pu);
            }
        }

        if carry_out0 < 7 {
            state.p[carry_out0 as usize] = self.alloc_val(
                blk,
                ValType::Bool,
                SsaOp::IntCmp { cmp: IntCmp::Ge, signed: false, a: total_carries, b: self.one_u32 },
            );
        }
        if carry_out1 < 7 {
            let two = self.const_u32(blk, 2);
            state.p[carry_out1 as usize] = self.alloc_val(
                blk,
                ValType::Bool,
                SsaOp::IntCmp { cmp: IntCmp::Ge, signed: false, a: total_carries, b: two },
            );
        }

        // Track pointer base provenance when adding an offset to a pointer low word.
        let ptr = self.propagate_add_ptr(blk, state, a, b, c, neg_a, neg_b, neg_c);
        self.write_reg(state, dst, sum, ptr);
    }

    fn lower_uiadd3(&mut self, blk: usize, state: &mut RegState, op: DecodedOp) {
        let DecodedOp::Uiadd3 {
            dst_ur,
            a,
            b,
            c,
            neg_a,
            neg_b,
            x_mode,
            carry_in,
            carry_out,
        } = op
        else {
            return;
        };
        let va_raw = self.eval_src(blk, state, a);
        let vb_raw = self.eval_src(blk, state, b);
        let vc = self.eval_src(blk, state, c);
        let va = if neg_a { self.alloc_val(blk, ValType::U32, SsaOp::BitNot(va_raw)) } else { va_raw };
        let vb = if neg_b { self.alloc_val(blk, ValType::U32, SsaOp::BitNot(vb_raw)) } else { vb_raw };
        let mut sum = self.alloc_val(blk, ValType::U32, SsaOp::IAdd(va, vb));
        let c0 = self.alloc_val(
            blk,
            ValType::Bool,
            SsaOp::IntCmp { cmp: IntCmp::Lt, signed: false, a: sum, b: va },
        );
        let mut total_carries = self.select_u32_bool(blk, c0);
        self.accum_add_carry(blk, &mut sum, &mut total_carries, vc);
        if !x_mode && (neg_a || neg_b) {
            self.accum_add_carry(blk, &mut sum, &mut total_carries, self.one_u32);
        } else if x_mode && carry_in != 15 {
            let g = PredGuard { neg: (carry_in & 8) != 0, id: carry_in & 7 };
            let p = self.read_upred(blk, state, g);
            let pu = self.select_u32_bool(blk, p);
            self.accum_add_carry(blk, &mut sum, &mut total_carries, pu);
        }
        if carry_out < 7 {
            state.up[carry_out as usize] = self.alloc_val(
                blk,
                ValType::Bool,
                SsaOp::IntCmp { cmp: IntCmp::Ge, signed: false, a: total_carries, b: self.one_u32 },
            );
        }
        let ptr = self.propagate_add_ptr(blk, state, a, b, c, neg_a, neg_b, false);
        self.write_ureg(state, dst_ur, sum, ptr);
    }

    fn lower_imad_op(
        &mut self,
        insn: DecodedInsn,
        blk: usize,
        state: &mut RegState,
    ) -> Result<(), FallbackReason> {
        let off = (insn.index * 16) as u32;
        match insn.op {
            DecodedOp::Imad { dst, a, b, c, neg_c, signed, hi, wide } => {
                if wide || hi {
                    let (lo_sum, hi_val) = self.lower_imad_64(blk, state, off, insn.raw_opcode, a, b, c, neg_c, signed)?;
                    if wide {
                        self.write_reg(state, dst, lo_sum, None);
                        self.write_reg(state, dst.saturating_add(1), hi_val, None);
                    } else {
                        self.write_reg(state, dst, hi_val, None);
                    }
                } else {
                    let va = self.eval_src(blk, state, a);
                    let vb = self.eval_src(blk, state, b);
                    let vc_raw = self.eval_src(blk, state, c);
                    let vc = if neg_c { self.alloc_val(blk, ValType::U32, SsaOp::INeg(vc_raw)) } else { vc_raw };
                    let prod = self.alloc_val(blk, ValType::U32, SsaOp::IMul(va, vb));
                    let sum = self.alloc_val(blk, ValType::U32, SsaOp::IAdd(prod, vc));
                    let ptr = if !neg_c {
                        self.src_ptr(state, c).map(|orig| {
                            let new_off = self.alloc_val(blk, ValType::U32, SsaOp::IAdd(orig.byte_offset, prod));
                            PtrOrigin { byte_offset: new_off, ..orig }
                        })
                    } else {
                        None
                    };
                    self.write_reg(state, dst, sum, ptr);
                }
            }
            DecodedOp::Uimad { dst_ur, a, b, c, neg_c, signed, wide } => {
                if wide {
                    let (lo_sum, hi_val) = self.lower_imad_64(blk, state, off, insn.raw_opcode, a, b, c, neg_c, signed)?;
                    self.write_ureg(state, dst_ur, lo_sum, None);
                    self.write_ureg(state, dst_ur.saturating_add(1), hi_val, None);
                } else {
                    let va = self.eval_src(blk, state, a);
                    let vb = self.eval_src(blk, state, b);
                    let vc_raw = self.eval_src(blk, state, c);
                    let vc = if neg_c { self.alloc_val(blk, ValType::U32, SsaOp::INeg(vc_raw)) } else { vc_raw };
                    let prod = self.alloc_val(blk, ValType::U32, SsaOp::IMul(va, vb));
                    let sum = self.alloc_val(blk, ValType::U32, SsaOp::IAdd(prod, vc));
                    self.write_ureg(state, dst_ur, sum, None);
                }
            }
            _ => {}
        }
        Ok(())
    }

    fn lower_lea(&mut self, blk: usize, state: &mut RegState, op: DecodedOp) {
        let DecodedOp::Lea { dst, a, b, c_hi, scale, hi, neg_b, x_mode, carry_out } = op else {
            return;
        };
        let va = self.eval_src(blk, state, a);
        let vb_raw = self.eval_src(blk, state, b);
        let vb = if neg_b { self.alloc_val(blk, ValType::U32, SsaOp::INeg(vb_raw)) } else { vb_raw };
        if hi || x_mode {
            let vc = self.eval_src(blk, state, c_hi);
            let sh = u32::from(scale);
            let shifted = if sh == 0 {
                va
            } else if sh >= 32 {
                self.zero_u32
            } else {
                let lo_shift = self.const_u32(blk, sh);
                let hi_shift = self.const_u32(blk, 32 - sh);
                let top_c = self.alloc_val(blk, ValType::U32, SsaOp::Shl(vc, lo_shift));
                let hi_a = self.alloc_val(blk, ValType::U32, SsaOp::LShr(va, hi_shift));
                self.alloc_val(blk, ValType::U32, SsaOp::BitOr(top_c, hi_a))
            };
            let sum = self.alloc_val(blk, ValType::U32, SsaOp::IAdd(shifted, vb));
            self.write_reg(state, dst, sum, None);
            return;
        }
        let sh = self.const_u32(blk, u32::from(scale));
        let scaled = if scale == 0 {
            va
        } else {
            self.alloc_val(blk, ValType::U32, SsaOp::Shl(va, sh))
        };
        let sum = self.alloc_val(blk, ValType::U32, SsaOp::IAdd(scaled, vb));
        if carry_out < 7 {
            state.p[carry_out as usize] = self.alloc_val(
                blk,
                ValType::Bool,
                SsaOp::IntCmp { cmp: IntCmp::Lt, signed: false, a: sum, b: scaled },
            );
        }
        let ptr = if !neg_b {
            self.src_ptr(state, b).map(|orig| {
                let new_off = self.alloc_val(blk, ValType::U32, SsaOp::IAdd(orig.byte_offset, scaled));
                PtrOrigin { byte_offset: new_off, ..orig }
            })
        } else {
            None
        };
        self.write_reg(state, dst, sum, ptr);
    }

    fn lower_ulea(
        &mut self,
        insn: DecodedInsn,
        blk: usize,
        state: &mut RegState,
    ) -> Result<(), FallbackReason> {
        let DecodedOp::Ulea { dst_ur, a, b, scale, hi, neg_b } = insn.op else {
            return Ok(());
        };
        if hi {
            return Err(FallbackReason {
                offset: (insn.index * 16) as u32,
                opcode: insn.raw_opcode,
                reason: "ULEA.HI unimplemented in direct SSA",
            });
        }
        let va = self.eval_src(blk, state, a);
        let vb_raw = self.eval_src(blk, state, b);
        let vb = if neg_b { self.alloc_val(blk, ValType::U32, SsaOp::INeg(vb_raw)) } else { vb_raw };
        let sh = self.const_u32(blk, u32::from(scale));
        let scaled = if scale == 0 { va } else { self.alloc_val(blk, ValType::U32, SsaOp::Shl(va, sh)) };
        let sum = self.alloc_val(blk, ValType::U32, SsaOp::IAdd(scaled, vb));
        let ptr = if !neg_b {
            self.src_ptr(state, b).map(|orig| {
                let new_off = self.alloc_val(blk, ValType::U32, SsaOp::IAdd(orig.byte_offset, scaled));
                PtrOrigin { byte_offset: new_off, ..orig }
            })
        } else {
            None
        };
        self.write_ureg(state, dst_ur, sum, ptr);
        Ok(())
    }

    fn lower_logic_shift_cmp_op(&mut self, blk: usize, state: &mut RegState, op: DecodedOp) {
        match op {
            DecodedOp::Lop3 { dst, a, b, c, lut, pred_out } => {
                let va = self.eval_src(blk, state, a);
                let vb = self.eval_src(blk, state, b);
                let vc = self.eval_src(blk, state, c);
                let res = self.lower_lop3_lut(blk, va, vb, vc, lut);
                self.write_reg(state, dst, res, None);
                if pred_out < 7 {
                    state.p[pred_out as usize] = self.alloc_val(
                        blk,
                        ValType::Bool,
                        SsaOp::IntCmp { cmp: IntCmp::Ne, signed: false, a: res, b: self.zero_u32 },
                    );
                }
            }
            DecodedOp::Ulop3 { dst_ur, a, b, c, lut, pred_out } => {
                let va = self.eval_src(blk, state, a);
                let vb = self.eval_src(blk, state, b);
                let vc = self.eval_src(blk, state, c);
                let res = self.lower_lop3_lut(blk, va, vb, vc, lut);
                self.write_ureg(state, dst_ur, res, None);
                if pred_out < 7 {
                    state.up[pred_out as usize] = self.alloc_val(
                        blk,
                        ValType::Bool,
                        SsaOp::IntCmp { cmp: IntCmp::Ne, signed: false, a: res, b: self.zero_u32 },
                    );
                }
            }
            DecodedOp::Shf { dst, a, shift, c, right, hi, signed, wrap } => {
                let va = self.eval_src(blk, state, a);
                let vsh = self.eval_src(blk, state, shift);
                let vc = self.eval_src(blk, state, c);
                let res = self.lower_shf(blk, va, vsh, vc, right, hi, signed, wrap);
                self.write_reg(state, dst, res, None);
            }
            DecodedOp::Ushf { dst_ur, a, shift, c, right, hi, signed, wrap } => {
                let va = self.eval_src(blk, state, a);
                let vsh = self.eval_src(blk, state, shift);
                let vc = self.eval_src(blk, state, c);
                let res = self.lower_shf(blk, va, vsh, vc, right, hi, signed, wrap);
                self.write_ureg(state, dst_ur, res, None);
            }
            DecodedOp::Isetp { dst_p, dst_q, a, b, cmp, signed, comb, accum } => {
                let va = self.eval_src(blk, state, a);
                let vb = self.eval_src(blk, state, b);
                let c_val = self.alloc_val(blk, ValType::Bool, SsaOp::IntCmp { cmp, signed, a: va, b: vb });
                let p_val = self.combine_pred(blk, state, c_val, comb, accum);
                let nc_val = self.alloc_val(blk, ValType::Bool, SsaOp::BoolNot(c_val));
                let q_val = self.combine_pred(blk, state, nc_val, comb, accum);
                if dst_p < 7 {
                    state.p[dst_p as usize] = p_val;
                }
                if dst_q < 7 {
                    state.p[dst_q as usize] = q_val;
                }
            }
            DecodedOp::Uisetp { dst_up, a, b, cmp, signed, comb, accum } => {
                let va = self.eval_src(blk, state, a);
                let vb = self.eval_src(blk, state, b);
                let c_val = self.alloc_val(blk, ValType::Bool, SsaOp::IntCmp { cmp, signed, a: va, b: vb });
                let acc = self.read_upred(blk, state, accum);
                let res = match comb {
                    BoolComb::And => self.alloc_val(blk, ValType::Bool, SsaOp::BoolAnd(c_val, acc)),
                    BoolComb::Or => self.alloc_val(blk, ValType::Bool, SsaOp::BoolOr(c_val, acc)),
                    BoolComb::Xor => self.alloc_val(blk, ValType::Bool, SsaOp::BoolXor(c_val, acc)),
                };
                if dst_up < 7 {
                    state.up[dst_up as usize] = res;
                }
            }
            _ => {}
        }
    }

    fn lower_flo_op(&mut self, blk: usize, state: &mut RegState, op: DecodedOp) {
        match op {
            DecodedOp::Flo { dst, src, signed, inv, shamt } => {
                let mut v = self.eval_src(blk, state, src);
                if inv {
                    v = self.alloc_val(blk, ValType::U32, SsaOp::BitNot(v));
                }
                let res = self.compute_flo_val(blk, v, signed, shamt);
                self.write_reg(state, dst, res, None);
            }
            DecodedOp::Uflo { dst_ur, src, shamt } => {
                let v = self.eval_src(blk, state, src);
                let res = self.compute_flo_val(blk, v, false, shamt);
                self.write_ureg(state, dst_ur, res, None);
            }
            _ => {}
        }
    }

    fn compute_flo_val(&mut self, blk: usize, v: ValueId, signed: bool, shamt: bool) -> ValueId {
        let msb = self.alloc_val(
            blk,
            ValType::U32,
            SsaOp::Glsl1(if signed { GlslOp::FindSMsb } else { GlslOp::FindUMsb }, v),
        );
        if !shamt {
            return msb;
        }
        let neg1 = self.const_u32(blk, u32::MAX);
        let is_neg1 = self.alloc_val(
            blk,
            ValType::Bool,
            SsaOp::IntCmp { cmp: IntCmp::Eq, signed: false, a: msb, b: neg1 },
        );
        let c31 = self.const_u32(blk, 31);
        let diff = self.alloc_val(blk, ValType::U32, SsaOp::ISub(c31, msb));
        self.alloc_val(blk, ValType::U32, SsaOp::Select { cond: is_neg1, t: neg1, f: diff })
    }

    fn lower_prmt(
        &mut self,
        blk: usize,
        state: &mut RegState,
        dst: u8,
        a: SrcOperand,
        sel: u16,
        c: SrcOperand,
    ) {
        let va = self.eval_src(blk, state, a);
        let vc = self.eval_src(blk, state, c);
        let mut acc = self.zero_u32;
        for lane in 0..4u32 {
            let nibble = (u32::from(sel) >> (lane * 4)) & 0xf;
            let src_word = if (nibble & 4) != 0 { vc } else { va };
            let byte_idx = nibble & 3;
            let sign_extend = (nibble & 8) != 0;
            let extracted = if sign_extend {
                let sbyte = self.alloc_val(
                    blk,
                    ValType::U32,
                    SsaOp::SBitFieldExtract { val: src_word, offset: byte_idx * 8 + 7, count: 1 },
                );
                let mask_ff = self.const_u32(blk, 0xff);
                self.alloc_val(blk, ValType::U32, SsaOp::BitAnd(sbyte, mask_ff))
            } else {
                self.alloc_val(
                    blk,
                    ValType::U32,
                    SsaOp::UBitFieldExtract { val: src_word, offset: byte_idx * 8, count: 8 },
                )
            };
            let shifted = if lane == 0 {
                extracted
            } else {
                let s = self.const_u32(blk, lane * 8);
                self.alloc_val(blk, ValType::U32, SsaOp::Shl(extracted, s))
            };
            acc = self.alloc_val(blk, ValType::U32, SsaOp::BitOr(acc, shifted));
        }
        self.write_reg(state, dst, acc, None);
    }

    fn lower_float_op(
        &mut self,
        insn: DecodedInsn,
        blk: usize,
        state: &mut RegState,
    ) -> Result<(), FallbackReason> {
        match insn.op {
            DecodedOp::Fadd { dst, a, b, sat } => {
                let fa = self.eval_float_src(blk, state, a);
                let fb = self.eval_float_src(blk, state, b);
                let f = self.alloc_val(blk, ValType::F32, SsaOp::FAdd(fa, fb));
                self.write_f32_reg(blk, state, dst, f, sat);
            }
            DecodedOp::Fmul { dst, a, b, sat } => {
                let fa = self.eval_float_src(blk, state, a);
                let fb = self.eval_float_src(blk, state, b);
                let f = self.alloc_val(blk, ValType::F32, SsaOp::FMul(fa, fb));
                self.write_f32_reg(blk, state, dst, f, sat);
            }
            DecodedOp::Ffma { dst, a, b, c, sat } => {
                let fa = self.eval_float_src(blk, state, a);
                let fb = self.eval_float_src(blk, state, b);
                let fc = self.eval_float_src(blk, state, c);
                let prod = self.alloc_val(blk, ValType::F32, SsaOp::FMul(fa, fb));
                let f = self.alloc_val(blk, ValType::F32, SsaOp::FAdd(prod, fc));
                self.write_f32_reg(blk, state, dst, f, sat);
            }
            DecodedOp::Fmnmx { dst, a, b, pred_min } => {
                let fa = self.eval_float_src(blk, state, a);
                let fb = self.eval_float_src(blk, state, b);
                let use_min = self.read_pred(blk, state, pred_min);
                let min_v = self.alloc_val(blk, ValType::F32, SsaOp::Glsl2(GlslOp::FMin, fa, fb));
                let max_v = self.alloc_val(blk, ValType::F32, SsaOp::Glsl2(GlslOp::FMax, fa, fb));
                let min_u = self.to_u32_bits(blk, min_v);
                let max_u = self.to_u32_bits(blk, max_v);
                let sel = self.alloc_val(blk, ValType::U32, SsaOp::Select { cond: use_min, t: min_u, f: max_u });
                self.write_reg(state, dst, sel, None);
            }
            DecodedOp::Fsel { dst, a, b, pred } => {
                let cond = self.read_pred(blk, state, pred);
                let fa = self.eval_float_src(blk, state, a);
                let fb = self.eval_float_src(blk, state, b);
                let ua = self.to_u32_bits(blk, fa);
                let ub = self.to_u32_bits(blk, fb);
                let v = self.alloc_val(blk, ValType::U32, SsaOp::Select { cond, t: ua, f: ub });
                self.write_reg(state, dst, v, None);
            }
            DecodedOp::Fsetp { dst_p, dst_q, a, b, cmp, comb, accum } => {
                let fa = self.eval_float_src(blk, state, a);
                let fb = self.eval_float_src(blk, state, b);
                let c_val = self.alloc_val(blk, ValType::Bool, SsaOp::FSet { cmp, a: fa, b: fb });
                let p_val = self.combine_pred(blk, state, c_val, comb, accum);
                let nc_val = self.alloc_val(blk, ValType::Bool, SsaOp::BoolNot(c_val));
                let q_val = self.combine_pred(blk, state, nc_val, comb, accum);
                if dst_p < 7 {
                    state.p[dst_p as usize] = p_val;
                }
                if dst_q < 7 {
                    state.p[dst_q as usize] = q_val;
                }
            }
            DecodedOp::Mufu { .. } => self.lower_mufu(blk, state, insn.op),
            DecodedOp::I2f { .. } => self.lower_i2f(blk, state, insn.op),
            DecodedOp::F2i { .. } => self.lower_f2i(blk, state, insn.op),
            DecodedOp::F2f { .. } => return self.lower_f2f(insn, blk, state),
            DecodedOp::Hadd2 { .. } | DecodedOp::Hmul2 { .. } | DecodedOp::Hfma2 { .. } => {
                return self.lower_half_op(insn, blk, state);
            }
            _ => {}
        }
        Ok(())
    }

    fn write_f32_reg(&mut self, blk: usize, state: &mut RegState, dst: u8, mut f: ValueId, sat: bool) {
        if sat {
            f = self.saturate_f32(blk, f);
        }
        let bits = self.to_u32_bits(blk, f);
        self.write_reg(state, dst, bits, None);
    }

    fn lower_mufu(&mut self, blk: usize, state: &mut RegState, op: DecodedOp) {
        let DecodedOp::Mufu { dst, src, op: m_op, abs, neg, sat } = op else {
            return;
        };
        let f = self.eval_float_src(blk, state, FloatSrc { op: src, abs, neg });
        let res = match m_op {
            MufuOp::CosTurns | MufuOp::SinTurns => {
                let two_pi_bits = self.const_u32(blk, 0x40c9_0fdbu32);
                let two_pi = self.alloc_val(blk, ValType::F32, SsaOp::Bitcast { to: ValType::F32, val: two_pi_bits });
                let rad = self.alloc_val(blk, ValType::F32, SsaOp::FMul(f, two_pi));
                let gl = if m_op == MufuOp::CosTurns { GlslOp::Cos } else { GlslOp::Sin };
                self.alloc_val(blk, ValType::F32, SsaOp::Glsl1(gl, rad))
            }
            MufuOp::Ex2 => self.alloc_val(blk, ValType::F32, SsaOp::Glsl1(GlslOp::Exp2, f)),
            MufuOp::Lg2 => self.alloc_val(blk, ValType::F32, SsaOp::Glsl1(GlslOp::Log2, f)),
            MufuOp::Sqrt => self.alloc_val(blk, ValType::F32, SsaOp::Glsl1(GlslOp::Sqrt, f)),
            MufuOp::Rsq => self.alloc_val(blk, ValType::F32, SsaOp::Glsl1(GlslOp::InverseSqrt, f)),
            MufuOp::Rcp => {
                let one_bits = self.const_u32(blk, 1.0f32.to_bits());
                let one = self.alloc_val(blk, ValType::F32, SsaOp::Bitcast { to: ValType::F32, val: one_bits });
                self.alloc_val(blk, ValType::F32, SsaOp::FDiv(one, f))
            }
        };
        self.write_f32_reg(blk, state, dst, res, sat);
    }

    fn lower_i2f(&mut self, blk: usize, state: &mut RegState, op: DecodedOp) {
        let DecodedOp::I2f { dst, src, src_signed, src_bits, byte_lane, dst_f16, abs } = op else {
            return;
        };
        let raw = self.eval_src(blk, state, src);
        let narrow = match src_bits {
            8 | 16 => {
                let off_b = if src_bits == 8 {
                    u32::from(byte_lane) * 8
                } else {
                    u32::from(byte_lane & 1) * 16
                };
                let bfe = if src_signed {
                    SsaOp::SBitFieldExtract { val: raw, offset: off_b, count: u32::from(src_bits) }
                } else {
                    SsaOp::UBitFieldExtract { val: raw, offset: off_b, count: u32::from(src_bits) }
                };
                self.alloc_val(blk, ValType::U32, bfe)
            }
            _ => raw,
        };
        let conv = if src_signed {
            let abs_v = if abs {
                self.alloc_val(blk, ValType::U32, SsaOp::Glsl1(GlslOp::SAbs, narrow))
            } else {
                narrow
            };
            self.alloc_val(blk, ValType::F32, SsaOp::SConvertToF32(abs_v))
        } else {
            self.alloc_val(blk, ValType::F32, SsaOp::UConvertToF32(narrow))
        };
        if dst_f16 {
            self.info.uses_fp16 = true;
            let half_bits = self.alloc_val(blk, ValType::U32, SsaOp::FConvertF32ToF16Lo(conv));
            self.write_reg(state, dst, half_bits, None);
        } else {
            let bits = self.to_u32_bits(blk, conv);
            self.write_reg(state, dst, bits, None);
        }
    }

    fn lower_f2i(&mut self, blk: usize, state: &mut RegState, op: DecodedOp) {
        let DecodedOp::F2i { dst, src, dst_signed, dst_bits, src_f16, half_lane, abs, neg, round_mode } = op else {
            return;
        };
        let raw = self.eval_src(blk, state, src);
        let mut f = if src_f16 {
            let shifted = if (half_lane & 1) != 0 {
                let s16 = self.const_u32(blk, 16);
                self.alloc_val(blk, ValType::U32, SsaOp::LShr(raw, s16))
            } else {
                raw
            };
            self.alloc_val(blk, ValType::F32, SsaOp::FConvertF16LoToF32(shifted))
        } else {
            self.alloc_val(blk, ValType::F32, SsaOp::Bitcast { to: ValType::F32, val: raw })
        };
        if abs {
            f = self.alloc_val(blk, ValType::F32, SsaOp::FAbs(f));
        }
        if neg {
            f = self.alloc_val(blk, ValType::F32, SsaOp::FNeg(f));
        }
        let rounded = match round_mode {
            0 => self.alloc_val(blk, ValType::F32, SsaOp::Glsl1(GlslOp::RoundEven, f)),
            1 => self.alloc_val(blk, ValType::F32, SsaOp::Glsl1(GlslOp::Floor, f)),
            2 => self.alloc_val(blk, ValType::F32, SsaOp::Glsl1(GlslOp::Ceil, f)),
            _ => f,
        };
        let conv = if dst_signed {
            self.alloc_val(blk, ValType::U32, SsaOp::F32ConvertToS(rounded))
        } else {
            self.alloc_val(blk, ValType::U32, SsaOp::F32ConvertToU(rounded))
        };
        let result = if dst_bits == 8 || dst_bits == 16 {
            if dst_signed {
                self.alloc_val(
                    blk,
                    ValType::U32,
                    SsaOp::SBitFieldExtract {
                        val: conv,
                        offset: 0,
                        count: u32::from(dst_bits),
                    },
                )
            } else {
                let m = self.const_u32(blk, if dst_bits == 8 { 0xff } else { 0xffff });
                self.alloc_val(blk, ValType::U32, SsaOp::BitAnd(conv, m))
            }
        } else {
            conv
        };
        self.write_reg(state, dst, result, None);
    }

    fn lower_f2f(
        &mut self,
        insn: DecodedInsn,
        blk: usize,
        state: &mut RegState,
    ) -> Result<(), FallbackReason> {
        let DecodedOp::F2f { dst, src, src_bits, dst_bits, half_lane, sat, abs, neg } = insn.op else {
            return Ok(());
        };
        if src_bits != 16 || dst_bits != 32 {
            return Err(FallbackReason {
                offset: (insn.index * 16) as u32,
                opcode: insn.raw_opcode,
                reason: "unsupported F2F conversion width",
            });
        }
        let raw = self.eval_src(blk, state, src);
        let shifted = if (half_lane & 1) != 0 {
            let s16 = self.const_u32(blk, 16);
            self.alloc_val(blk, ValType::U32, SsaOp::LShr(raw, s16))
        } else {
            raw
        };
        let mut f = self.alloc_val(blk, ValType::F32, SsaOp::FConvertF16LoToF32(shifted));
        if abs {
            f = self.alloc_val(blk, ValType::F32, SsaOp::FAbs(f));
        }
        if neg {
            f = self.alloc_val(blk, ValType::F32, SsaOp::FNeg(f));
        }
        self.write_f32_reg(blk, state, dst, f, sat);
        Ok(())
    }

    fn lower_half_op(
        &mut self,
        insn: DecodedInsn,
        blk: usize,
        state: &mut RegState,
    ) -> Result<(), FallbackReason> {
        let off = (insn.index * 16) as u32;
        let fail = |reason: &'static str| Err(FallbackReason { offset: off, opcode: insn.raw_opcode, reason });
        if !self.profile.support_float16 {
            let reason = match insn.op {
                DecodedOp::Hadd2 { .. } => "HADD2 requires Float16 device capability",
                DecodedOp::Hmul2 { .. } => "HMUL2 requires Float16 device capability",
                _ => "HFMA2 requires Float16 device capability",
            };
            return fail(reason);
        }
        self.info.uses_fp16 = true;
        match insn.op {
            DecodedOp::Hadd2 { dst, a, b, sat, f32_out } => {
                if f32_out || sat {
                    return fail("HADD2 float32/sat variant");
                }
                let va = self.eval_half_src(blk, state, a);
                let vb = self.eval_half_src(blk, state, b);
                let r = self.alloc_val(blk, ValType::F16x2, SsaOp::HAdd2 { a: va, b: vb });
                let bits = self.alloc_val(blk, ValType::U32, SsaOp::Bitcast { to: ValType::U32, val: r });
                self.write_reg(state, dst, bits, None);
            }
            DecodedOp::Hmul2 { dst, a, b, sat } => {
                if sat {
                    return fail("HMUL2 sat variant");
                }
                let va = self.eval_half_src(blk, state, a);
                let vb = self.eval_half_src(blk, state, b);
                let r = self.alloc_val(blk, ValType::F16x2, SsaOp::HMul2 { a: va, b: vb });
                let bits = self.alloc_val(blk, ValType::U32, SsaOp::Bitcast { to: ValType::U32, val: r });
                self.write_reg(state, dst, bits, None);
            }
            DecodedOp::Hfma2 { dst, a, b, c, sat, relu } => {
                if sat || relu {
                    return fail("HFMA2 sat/relu variant");
                }
                let va = self.eval_half_src(blk, state, a);
                let vb = self.eval_half_src(blk, state, b);
                let vc = self.eval_half_src(blk, state, c);
                let r = self.alloc_val(blk, ValType::F16x2, SsaOp::HFma2 { a: va, b: vb, c: vc });
                let bits = self.alloc_val(blk, ValType::U32, SsaOp::Bitcast { to: ValType::U32, val: r });
                self.write_reg(state, dst, bits, None);
            }
            _ => {}
        }
        Ok(())
    }

    fn lower_memory_op(
        &mut self,
        insn: DecodedInsn,
        blk: usize,
        state: &mut RegState,
    ) -> Result<(), FallbackReason> {
        match insn.op {
            DecodedOp::Ldc { dst, bank, offset, index_reg, width } => {
                self.lower_ldc(blk, state, dst, false, bank, offset, index_reg, width);
                Ok(())
            }
            DecodedOp::Uldc { dst_ur, bank, offset, index_reg, width } => {
                self.lower_ldc(blk, state, dst_ur, true, bank, offset, index_reg, width);
                Ok(())
            }
            DecodedOp::Ldg { .. } | DecodedOp::Stg { .. } => self.lower_global_mem_op(insn, blk, state),
            DecodedOp::Lds { .. } | DecodedOp::Sts { .. } => self.lower_shared_mem_op(insn, blk, state),
            DecodedOp::Ldl { .. } | DecodedOp::Stl { .. } => self.lower_local_mem_op(insn, blk, state),
            DecodedOp::Atoms { .. } | DecodedOp::AtomsCas { .. } | DecodedOp::Atomg { .. } => self.lower_atomic_mem_op(insn, blk, state),
            _ => Ok(()),
        }
    }

    fn word_base_from_byte_addr(&mut self, blk: usize, byte_addr: ValueId) -> ValueId {
        let two = self.const_u32(blk, 2);
        self.alloc_val(blk, ValType::U32, SsaOp::LShr(byte_addr, two))
    }

    fn word_idx_at(&mut self, blk: usize, word_base: ValueId, w: u32) -> ValueId {
        if w == 0 {
            word_base
        } else {
            let cw = self.const_u32(blk, w);
            self.alloc_val(blk, ValType::U32, SsaOp::IAdd(word_base, cw))
        }
    }

    fn lower_global_mem_op(
        &mut self,
        insn: DecodedInsn,
        blk: usize,
        state: &mut RegState,
    ) -> Result<(), FallbackReason> {
        let off = (insn.index * 16) as u32;
        let fail = |reason: &'static str| Err(FallbackReason { offset: off, opcode: insn.raw_opcode, reason });
        match insn.op {
            DecodedOp::Ldg { dst, base_reg, uniform_reg, imm_offset, width, reg_64bit: _, coherent, descriptor_mode } => {
                if descriptor_mode {
                    return fail("descriptor-indexed LDG unimplemented");
                }
                if coherent {
                    self.info.requires_coherent_global_memory = true;
                }
                let Some((ssbo_idx, byte_addr)) =
                    self.resolve_global_ptr(blk, state, base_reg, uniform_reg, imm_offset, false, width)
                else {
                    return fail("unresolved global memory pointer for LDG");
                };
                self.info.uses_global_memory = true;
                self.lower_ssbo_load(blk, state, ssbo_idx, byte_addr, dst, width);
            }
            DecodedOp::Stg { src_reg, base_reg, uniform_reg, imm_offset, width, reg_64bit: _, descriptor_mode } => {
                if descriptor_mode {
                    return fail("descriptor-indexed STG unimplemented");
                }
                let Some((ssbo_idx, byte_addr)) =
                    self.resolve_global_ptr(blk, state, base_reg, uniform_reg, imm_offset, true, width)
                else {
                    return fail("unresolved global memory pointer for STG");
                };
                self.info.uses_global_memory = true;
                self.info.stores_global_memory = true;
                if is_subword_width(width) {
                    return fail("sub-word STG atomic/masked store");
                }
                let word_base = self.word_base_from_byte_addr(blk, byte_addr);
                for w in 0..width.word_count() {
                    let w_idx = self.word_idx_at(blk, word_base, w);
                    let val = self.read_reg(state, src_reg.saturating_add(w as u8));
                    self.emit_void(blk, SsaOp::StoreSsboWord { ssbo_idx, word_idx: w_idx, val });
                }
            }
            _ => {}
        }
        Ok(())
    }

    fn lower_shared_mem_op(
        &mut self,
        insn: DecodedInsn,
        blk: usize,
        state: &mut RegState,
    ) -> Result<(), FallbackReason> {
        let off = (insn.index * 16) as u32;
        let fail = |reason: &'static str| Err(FallbackReason { offset: off, opcode: insn.raw_opcode, reason });
        match insn.op {
            DecodedOp::Lds { dst, base_reg, uniform_reg, imm_offset, stride, width } => {
                let Some(byte_addr) = self.resolve_shared_addr(blk, state, base_reg, uniform_reg, imm_offset, stride) else {
                    return fail("invalid shared address");
                };
                self.record_shared_extent(imm_offset, width.word_count());
                let word_base = self.word_base_from_byte_addr(blk, byte_addr);
                for w in 0..width.word_count() {
                    let w_idx = self.word_idx_at(blk, word_base, w);
                    let loaded = self.alloc_val(blk, ValType::U32, SsaOp::LoadSharedWord { word_idx: w_idx });
                    let final_val = self.extract_subword(blk, loaded, byte_addr, width);
                    self.write_reg(state, dst.saturating_add(w as u8), final_val, None);
                }
            }
            DecodedOp::Sts { src_reg, base_reg, uniform_reg, imm_offset, stride, width } => {
                if is_subword_width(width) {
                    return fail("sub-word STS store");
                }
                let Some(byte_addr) = self.resolve_shared_addr(blk, state, base_reg, uniform_reg, imm_offset, stride) else {
                    return fail("invalid shared address");
                };
                self.record_shared_extent(imm_offset, width.word_count());
                let word_base = self.word_base_from_byte_addr(blk, byte_addr);
                for w in 0..width.word_count() {
                    let w_idx = self.word_idx_at(blk, word_base, w);
                    let val = self.read_reg(state, src_reg.saturating_add(w as u8));
                    self.emit_void(blk, SsaOp::StoreSharedWord { word_idx: w_idx, val });
                }
            }
            _ => {}
        }
        Ok(())
    }

    fn record_shared_extent(&mut self, imm_offset: i32, word_count: u32) {
        let max_bytes = imm_offset.max(0) as u32 + word_count * 4;
        if max_bytes > self.shared_bytes_needed {
            self.shared_bytes_needed = (max_bytes + 3) & !3;
        }
    }

    fn lower_local_mem_op(
        &mut self,
        insn: DecodedInsn,
        blk: usize,
        state: &mut RegState,
    ) -> Result<(), FallbackReason> {
        let off = (insn.index * 16) as u32;
        let fail = |reason: &'static str| Err(FallbackReason { offset: off, opcode: insn.raw_opcode, reason });
        match insn.op {
            DecodedOp::Ldl { dst, base_reg, offset, width } => {
                if is_subword_width(width) {
                    return fail("sub-word LDL");
                }
                let word_base = self.prepare_local_word_base(blk, state, base_reg, offset, width);
                for w in 0..width.word_count() {
                    let w_idx = self.word_idx_at(blk, word_base, w);
                    let v = self.alloc_val(blk, ValType::U32, SsaOp::LoadLocalWord { word_idx: w_idx });
                    self.write_reg(state, dst.saturating_add(w as u8), v, None);
                }
            }
            DecodedOp::Stl { src_reg, base_reg, offset, width } => {
                if is_subword_width(width) {
                    return fail("sub-word STL");
                }
                let word_base = self.prepare_local_word_base(blk, state, base_reg, offset, width);
                for w in 0..width.word_count() {
                    let w_idx = self.word_idx_at(blk, word_base, w);
                    let val = self.read_reg(state, src_reg.saturating_add(w as u8));
                    self.emit_void(blk, SsaOp::StoreLocalWord { word_idx: w_idx, val });
                }
            }
            _ => {}
        }
        Ok(())
    }

    fn prepare_local_word_base(
        &mut self,
        blk: usize,
        state: &RegState,
        base_reg: u8,
        offset: u32,
        width: MemWidth,
    ) -> ValueId {
        self.info.uses_local_memory = true;
        let base_v = if base_reg == 255 { self.zero_u32 } else { state.r[base_reg as usize] };
        let off_v = self.const_u32(blk, offset);
        let byte_addr = self.alloc_val(blk, ValType::U32, SsaOp::IAdd(base_v, off_v));
        let end = offset + width.word_count() * 4;
        if end > self.local_bytes_needed {
            self.local_bytes_needed = (end + 3) & !3;
        }
        self.word_base_from_byte_addr(blk, byte_addr)
    }

    fn lower_atomic_mem_op(
        &mut self,
        insn: DecodedInsn,
        blk: usize,
        state: &mut RegState,
    ) -> Result<(), FallbackReason> {
        let off = (insn.index * 16) as u32;
        let fail = |reason: &'static str| Err(FallbackReason { offset: off, opcode: insn.raw_opcode, reason });
        match insn.op {
            DecodedOp::Atoms { dst, base_reg, imm_offset, src_a, op: atom_op, is_64bit } => {
                if is_64bit || matches!(atom_op, AtomicOp::Inc | AtomicOp::Dec) {
                    return fail("64-bit or inc/dec ATOMS");
                }
                let Some(byte_addr) = self.resolve_shared_addr(blk, state, base_reg, None, imm_offset, 0) else {
                    return fail("invalid ATOMS address");
                };
                self.record_shared_extent(imm_offset, 1);
                let word_idx = self.word_base_from_byte_addr(blk, byte_addr);
                let data = self.read_reg(state, src_a);
                let res = self.alloc_val(blk, ValType::U32, SsaOp::AtomicSharedWord { word_idx, op: atom_op, data });
                self.write_reg(state, dst, res, None);
            }
            DecodedOp::AtomsCas { dst, base_reg, cmp_reg, new_reg, imm_offset, stride, spin } => {
                let Some(byte_addr) = self.resolve_shared_addr(blk, state, base_reg, None, imm_offset, stride) else {
                    return fail("invalid ATOMS.CAS address");
                };
                self.record_shared_extent(imm_offset, 1);
                let word_idx = self.word_base_from_byte_addr(blk, byte_addr);
                let comparator = self.read_reg(state, cmp_reg);
                let value = self.read_reg(state, new_reg);
                let old = self.alloc_val(
                    blk,
                    ValType::U32,
                    SsaOp::AtomicSharedCas { word_idx, comparator, value },
                );
                let out = if spin {
                    let eq = self.alloc_val(
                        blk,
                        ValType::Bool,
                        SsaOp::IntCmp { cmp: IntCmp::Eq, signed: false, a: old, b: comparator },
                    );
                    let one = self.const_u32(blk, 1);
                    let zero = self.const_u32(blk, 0);
                    self.alloc_val(blk, ValType::U32, SsaOp::Select { cond: eq, t: one, f: zero })
                } else {
                    old
                };
                self.write_reg(state, dst, out, None);
            }
            DecodedOp::Atomg { dst, base_reg, uniform_reg, imm_offset, src_a, op: atom_op, signed } => {
                if matches!(atom_op, AtomicOp::Inc | AtomicOp::Dec) {
                    return fail("inc/dec ATOMG");
                }
                let Some((ssbo_idx, byte_addr)) =
                    self.resolve_global_ptr(blk, state, base_reg, uniform_reg, imm_offset, true, MemWidth::B32)
                else {
                    return fail("unresolved ATOMG base pointer");
                };
                self.info.uses_global_memory = true;
                self.info.stores_global_memory = true;
                let word_idx = self.word_base_from_byte_addr(blk, byte_addr);
                let data = self.read_reg(state, src_a);
                let res = self.alloc_val(
                    blk,
                    ValType::U32,
                    SsaOp::AtomicSsboWord { ssbo_idx, word_idx, op: atom_op, signed, data },
                );
                if let Some(d) = dst {
                    self.write_reg(state, d, res, None);
                }
            }
            _ => {}
        }
        Ok(())
    }

    fn lower_subgroup_or_sync_op(
        &mut self,
        insn: DecodedInsn,
        blk: usize,
        state: &mut RegState,
    ) -> Result<(), FallbackReason> {
        let off = (insn.index * 16) as u32;
        let fail = |reason: &'static str| Err(FallbackReason { offset: off, opcode: insn.raw_opcode, reason });
        match insn.op {
            DecodedOp::Shfl { .. } => self.lower_shfl(insn, blk, state),
            DecodedOp::Vote { dst_reg, dst_uniform, pred_out, src_pred, mode } => {
                if !self.profile.support_vote {
                    return fail("subgroup vote unsupported");
                }
                self.info.uses_subgroup_vote = true;
                let p = self.read_pred(blk, state, src_pred);
                let ballot = self.alloc_val(blk, ValType::U32, SsaOp::SubgroupBallot { pred: p });
                let vp = self.alloc_val(blk, ValType::Bool, SsaOp::SubgroupVote { mode, pred: p });
                if dst_uniform {
                    self.write_ureg(state, dst_reg, ballot, None);
                    if pred_out < 7 {
                        state.up[pred_out as usize] = vp;
                    }
                } else {
                    self.write_reg(state, dst_reg, ballot, None);
                    if pred_out < 7 {
                        state.p[pred_out as usize] = vp;
                    }
                }
                Ok(())
            }
            DecodedOp::BarSync { defer_blocking: _ } => {
                self.emit_void(blk, SsaOp::ControlBarrier);
                Ok(())
            }
            DecodedOp::Membar { scope } => {
                self.emit_void(blk, SsaOp::MemoryBarrier { scope });
                Ok(())
            }
            DecodedOp::Hmma { .. } => self.lower_hmma(insn, blk, state),
            _ => Ok(()),
        }
    }

    fn lower_shfl(
        &mut self,
        insn: DecodedInsn,
        blk: usize,
        state: &mut RegState,
    ) -> Result<(), FallbackReason> {
        let DecodedOp::Shfl { dst, pred_out, src, lane, mask, mode } = insn.op else {
            return Ok(());
        };
        let stage_bit = 1u32 << (self.stage as u32);
        if (self.profile.supported_subgroup_stages & stage_bit) == 0 {
            return Err(FallbackReason {
                offset: (insn.index * 16) as u32,
                opcode: insn.raw_opcode,
                reason: "subgroup shuffle unsupported",
            });
        }
        self.info.uses_subgroup_shuffles = true;
        self.info.uses_subgroup_invocation_id = true;
        let val = self.read_reg(state, src);
        let c31 = self.const_u32(blk, 31);
        let c8 = self.const_u32(blk, 8);
        let raw_lane = self.eval_src(blk, state, lane);
        let lane_arg = self.alloc_val(blk, ValType::U32, SsaOp::BitAnd(raw_lane, c31));
        let raw_mask = self.eval_src(blk, state, mask);
        let clamp = self.alloc_val(blk, ValType::U32, SsaOp::BitAnd(raw_mask, c31));
        let mask_shr = self.alloc_val(blk, ValType::U32, SsaOp::LShr(raw_mask, c8));
        let seg_mask = self.alloc_val(blk, ValType::U32, SsaOp::BitAnd(mask_shr, c31));
        let not_seg_mask = self.alloc_val(blk, ValType::U32, SsaOp::BitNot(seg_mask));
        let host_lane_id = self.alloc_val(blk, ValType::U32, SsaOp::ReadBuiltin(S2rSpecial::LaneId));
        let guest_lane_id = if self.profile.warp_size_potentially_larger_than_guest {
            self.alloc_val(blk, ValType::U32, SsaOp::BitAnd(host_lane_id, c31))
        } else {
            host_lane_id
        };
        let min_lane = self.alloc_val(blk, ValType::U32, SsaOp::BitAnd(guest_lane_id, seg_mask));
        let clamp_masked = self.alloc_val(blk, ValType::U32, SsaOp::BitAnd(clamp, not_seg_mask));
        let max_lane = self.alloc_val(blk, ValType::U32, SsaOp::BitOr(min_lane, clamp_masked));

        let (src_lane, in_range) = match mode {
            ShflMode::Idx => {
                let lhs = self.alloc_val(blk, ValType::U32, SsaOp::BitAnd(lane_arg, not_seg_mask));
                let s = self.alloc_val(blk, ValType::U32, SsaOp::BitOr(lhs, min_lane));
                let ok = self.alloc_val(blk, ValType::Bool, SsaOp::IntCmp { cmp: IntCmp::Le, signed: true, a: s, b: max_lane });
                (s, ok)
            }
            ShflMode::Up => {
                let s = self.alloc_val(blk, ValType::U32, SsaOp::ISub(guest_lane_id, lane_arg));
                let ok = self.alloc_val(blk, ValType::Bool, SsaOp::IntCmp { cmp: IntCmp::Ge, signed: true, a: s, b: max_lane });
                (s, ok)
            }
            ShflMode::Down => {
                let s = self.alloc_val(blk, ValType::U32, SsaOp::IAdd(guest_lane_id, lane_arg));
                let ok = self.alloc_val(blk, ValType::Bool, SsaOp::IntCmp { cmp: IntCmp::Le, signed: true, a: s, b: max_lane });
                (s, ok)
            }
            ShflMode::Bfly => {
                let s = self.alloc_val(blk, ValType::U32, SsaOp::BitXor(guest_lane_id, lane_arg));
                let ok = self.alloc_val(blk, ValType::Bool, SsaOp::IntCmp { cmp: IntCmp::Le, signed: true, a: s, b: max_lane });
                (s, ok)
            }
        };

        let host_idx = |builder: &mut Self, guest_src: ValueId| -> ValueId {
            let safe = builder.alloc_val(
                blk,
                ValType::U32,
                SsaOp::Select { cond: in_range, t: guest_src, f: guest_lane_id },
            );
            if builder.profile.warp_size_potentially_larger_than_guest {
                let not31 = builder.const_u32(blk, !31u32);
                let part_base = builder.alloc_val(blk, ValType::U32, SsaOp::BitAnd(host_lane_id, not31));
                builder.alloc_val(blk, ValType::U32, SsaOp::IAdd(safe, part_base))
            } else {
                safe
            }
        };

        let (emit_mode, arg) = match mode {
            ShflMode::Idx => (ShflMode::Idx, host_idx(self, src_lane)),
            ShflMode::Bfly => (ShflMode::Bfly, lane_arg),
            ShflMode::Up | ShflMode::Down if self.profile.support_shuffle_relative => (mode, lane_arg),
            ShflMode::Up | ShflMode::Down => (ShflMode::Idx, host_idx(self, src_lane)),
        };
        let shuffled = self.alloc_val(
            blk,
            ValType::U32,
            SsaOp::SubgroupShuffle { mode: emit_mode, val, lane_or_delta: arg },
        );
        let masked = self.alloc_val(
            blk,
            ValType::U32,
            SsaOp::Select { cond: in_range, t: shuffled, f: val },
        );
        self.write_reg(state, dst, masked, None);
        if pred_out < 7 {
            state.p[pred_out as usize] = in_range;
        }
        Ok(())
    }

    fn lower_hmma(
        &mut self,
        insn: DecodedInsn,
        blk: usize,
        state: &mut RegState,
    ) -> Result<(), FallbackReason> {
        let DecodedOp::Hmma { dst, ra, rb, rc, depth } = insn.op else {
            return Ok(());
        };
        let off = (insn.index * 16) as u32;
        let fail = |reason: &'static str| Err(FallbackReason { offset: off, opcode: insn.raw_opcode, reason });
        if self.stage != Stage::Compute
            || self.workgroup_size[0] == 0
            || !self.workgroup_size[0].is_multiple_of(32)
            || self.info.requires_coherent_global_memory
            || self.info.requires_coherent_image_memory
        {
            return fail("cooperative matrix requires compute shader with full 32-lane workgroups");
        }
        if let Err(reason) = self.coop_config.validate(depth) {
            return fail(reason);
        }
        self.info.uses_fp16 = true;
        self.info.uses_cooperative_matrix = true;
        self.info.requires_full_subgroups = true;
        let a_len = (depth / 4) as usize;
        let b_len = (depth / 8) as usize;
        let mut a_vals = [self.zero_u32; 4];
        for (i, slot) in a_vals.iter_mut().take(a_len).enumerate() {
            *slot = self.read_reg(state, ra.saturating_add(i as u8));
        }
        let mut b_vals = [self.zero_u32; 2];
        for (i, slot) in b_vals.iter_mut().take(b_len).enumerate() {
            *slot = self.read_reg(state, rb.saturating_add(i as u8));
        }
        let c_vals = if rc == 255 {
            [self.zero_u32; 2]
        } else {
            [
                self.read_reg(state, rc),
                self.read_reg(state, rc.saturating_add(1)),
            ]
        };
        let hmma = self.alloc_val(
            blk,
            ValType::U64,
            SsaOp::CoopHmma {
                depth,
                a: a_vals,
                a_len,
                b: b_vals,
                b_len,
                c: c_vals,
            },
        );
        let d0 = self.alloc_val(blk, ValType::U32, SsaOp::CoopHmmaExtract { hmma, word_idx: 0 });
        let d1 = self.alloc_val(blk, ValType::U32, SsaOp::CoopHmmaExtract { hmma, word_idx: 1 });
        self.write_reg(state, dst, d0, None);
        self.write_reg(state, dst.saturating_add(1), d1, None);
        Ok(())
    }

    fn lower_special(
        &mut self,
        blk: usize,
        special: S2rSpecial,
        offset: u32,
        raw_opcode: u32,
    ) -> Result<ValueId, FallbackReason> {
        match special {
            S2rSpecial::LaneId => {
                self.info.uses_subgroup_invocation_id = true;
            }
            S2rSpecial::TidX | S2rSpecial::TidY | S2rSpecial::TidZ => {
                self.info.uses_local_invocation_id = true;
            }
            S2rSpecial::CtaIdX | S2rSpecial::CtaIdY | S2rSpecial::CtaIdZ => {
                self.info.uses_workgroup_id = true;
            }
            S2rSpecial::InvocationId => {
                self.info.uses_invocation_id = true;
            }
            S2rSpecial::LaneMaskEq
            | S2rSpecial::LaneMaskLt
            | S2rSpecial::LaneMaskLe
            | S2rSpecial::LaneMaskGt
            | S2rSpecial::LaneMaskGe => {
                self.info.uses_subgroup_mask = true;
            }
            S2rSpecial::VariableRate => return Ok(self.const_u32(blk, 0x0001_0100)),
            S2rSpecial::Unsupported(_) => {
                return Err(FallbackReason {
                    offset,
                    opcode: raw_opcode,
                    reason: "unsupported special register",
                });
            }
        }
        Ok(self.alloc_val(blk, ValType::U32, SsaOp::ReadBuiltin(special)))
    }

    #[allow(clippy::too_many_arguments)]
    fn lower_imad_64(
        &mut self,
        blk: usize,
        state: &RegState,
        offset: u32,
        raw_opcode: u32,
        a: SrcOperand,
        b: SrcOperand,
        c: SrcOperand,
        neg_c: bool,
        signed: bool,
    ) -> Result<(ValueId, ValueId), FallbackReason> {
        let fail = |reason: &'static str| {
            Err(FallbackReason {
                offset,
                opcode: raw_opcode,
                reason,
            })
        };
        let c_hi_op = match c {
            SrcOperand::Zero => SrcOperand::Zero,
            SrcOperand::Reg(r) => {
                if (r & 1) != 0 {
                    return fail("IMAD.WIDE/HI requires even register pair for c");
                }
                SrcOperand::reg(u32::from(r) + 1)
            }
            SrcOperand::UReg(ur) => {
                if (ur & 1) != 0 {
                    return fail("UIMAD.WIDE requires even uniform register pair for c");
                }
                SrcOperand::ureg(u32::from(ur) + 1)
            }
            SrcOperand::Cbuf(cb) => {
                if cb.offset > 0xfff8 {
                    return fail("IMAD.WIDE/HI cbuf offset overflow");
                }
                SrcOperand::Cbuf(CbufRef {
                    bank: cb.bank,
                    offset: cb.offset + 4,
                })
            }
            SrcOperand::Imm32(_) => return fail("IMAD.WIDE/HI immediate c unsupported"),
        };
        let va = self.eval_src(blk, state, a);
        let vb = self.eval_src(blk, state, b);
        let vc_lo_raw = self.eval_src(blk, state, c);
        let vc_hi_raw = self.eval_src(blk, state, c_hi_op);
        let (vc_lo, vc_hi) = if neg_c {
            let lo = self.alloc_val(blk, ValType::U32, SsaOp::INeg(vc_lo_raw));
            let lo_is_zero = self.alloc_val(
                blk,
                ValType::Bool,
                SsaOp::IntCmp {
                    cmp: IntCmp::Eq,
                    signed: false,
                    a: vc_lo_raw,
                    b: self.zero_u32,
                },
            );
            let carry_neg = self.select_u32_bool(blk, lo_is_zero);
            let hi_not = self.alloc_val(blk, ValType::U32, SsaOp::BitNot(vc_hi_raw));
            let hi = self.alloc_val(blk, ValType::U32, SsaOp::IAdd(hi_not, carry_neg));
            (lo, hi)
        } else {
            (vc_lo_raw, vc_hi_raw)
        };
        let mul_lo = self.alloc_val(blk, ValType::U32, SsaOp::IMul(va, vb));
        let mul_hi = if signed {
            self.alloc_val(blk, ValType::U32, SsaOp::SMulHi(va, vb))
        } else {
            self.alloc_val(blk, ValType::U32, SsaOp::UMulHi(va, vb))
        };
        let lo_sum = self.alloc_val(blk, ValType::U32, SsaOp::IAdd(mul_lo, vc_lo));
        let carry = self.alloc_val(
            blk,
            ValType::Bool,
            SsaOp::IntCmp {
                cmp: IntCmp::Lt,
                signed: false,
                a: lo_sum,
                b: mul_lo,
            },
        );
        let carry_u = self.select_u32_bool(blk, carry);
        let hi_partial = self.alloc_val(blk, ValType::U32, SsaOp::IAdd(mul_hi, vc_hi));
        let hi_val = self.alloc_val(blk, ValType::U32, SsaOp::IAdd(hi_partial, carry_u));
        Ok((lo_sum, hi_val))
    }

    #[allow(clippy::too_many_arguments)]
    fn lower_ldc(
        &mut self,
        blk: usize,
        state: &mut RegState,
        dst: u8,
        is_uniform: bool,
        bank: u8,
        offset: u16,
        index_reg: Option<u8>,
        width: MemWidth,
    ) {
        let bank_u = u32::from(bank);
        let base_off = u32::from(offset);
        let count = width.word_count();
        if let Some(idx_reg) = index_reg {
            self.uses_dynamic_cbuf = true;
            self.info.uses_cbuf_indirect = true;
            self.info.record_cbuf_read(bank_u, 0, 0x10_000);
            let idx_val = if is_uniform {
                self.read_ureg(state, idx_reg)
            } else {
                self.read_reg(state, idx_reg)
            };
            let base_v = self.const_u32(blk, base_off);
            let byte_idx = self.alloc_val(blk, ValType::U32, SsaOp::IAdd(idx_val, base_v));
            for w in 0..count {
                let w_off = if w == 0 {
                    byte_idx
                } else {
                    let add_b = self.const_u32(blk, w * 4);
                    self.alloc_val(blk, ValType::U32, SsaOp::IAdd(byte_idx, add_b))
                };
                let raw = self.alloc_val(
                    blk,
                    ValType::U32,
                    SsaOp::ReadCbufDynamic {
                        bank: bank_u,
                        byte_offset: w_off,
                    },
                );
                let v = self.extract_subword(blk, raw, w_off, width);
                let reg_dst = dst.saturating_add(w as u8);
                if is_uniform {
                    self.write_ureg(state, reg_dst, v, None);
                } else {
                    self.write_reg(state, reg_dst, v, None);
                }
            }
        } else {
            self.info.record_cbuf_read(bank_u, base_off & !3, count * 4);
            for w in 0..count {
                let byte_off = base_off + w * 4;
                let word_aligned = byte_off & !3;
                let raw = if let Some(imm) = self.snapshot.lookup_replacement(bank_u, word_aligned) {
                    self.const_u32(blk, imm)
                } else {
                    self.alloc_val(
                        blk,
                        ValType::U32,
                        SsaOp::ReadCbuf {
                            bank: bank_u,
                            word_offset: word_aligned / 4,
                        },
                    )
                };
                let v = if matches!(width, MemWidth::B32 | MemWidth::B64 | MemWidth::B128) {
                    raw
                } else {
                    let byte_addr = self.const_u32(blk, byte_off);
                    self.extract_subword(blk, raw, byte_addr, width)
                };
                let ptr = (w == 0 && width == MemWidth::B64).then_some(PtrOrigin {
                    bank: bank_u,
                    cbuf_offset: base_off,
                    byte_offset: self.zero_u32,
                });
                let reg_dst = dst.saturating_add(w as u8);
                if is_uniform {
                    self.write_ureg(state, reg_dst, v, ptr);
                } else {
                    self.write_reg(state, reg_dst, v, ptr);
                }
            }
        }
    }

    fn select_u32_bool(&mut self, blk: usize, cond: ValueId) -> ValueId {
        self.alloc_val(
            blk,
            ValType::U32,
            SsaOp::Select {
                cond,
                t: self.one_u32,
                f: self.zero_u32,
            },
        )
    }

    #[allow(clippy::too_many_arguments)]
    fn propagate_add_ptr(
        &mut self,
        blk: usize,
        state: &RegState,
        a: SrcOperand,
        b: SrcOperand,
        c: SrcOperand,
        neg_a: bool,
        neg_b: bool,
        neg_c: bool,
    ) -> Option<PtrOrigin> {
        let candidates = [(a, b, c, neg_a), (b, a, c, neg_b), (c, a, b, neg_c)];
        for (base_op, other1, other2, is_neg) in candidates {
            if is_neg {
                continue;
            }
            if let Some(orig) = self.src_ptr(state, base_op) {
                let o1 = self.eval_src(blk, state, other1);
                let o2 = self.eval_src(blk, state, other2);
                let add12 = self.alloc_val(blk, ValType::U32, SsaOp::IAdd(o1, o2));
                let new_off = self.alloc_val(blk, ValType::U32, SsaOp::IAdd(orig.byte_offset, add12));
                return Some(PtrOrigin {
                    byte_offset: new_off,
                    ..orig
                });
            }
        }
        None
    }

    #[allow(clippy::too_many_arguments)]
    fn resolve_global_ptr(
        &mut self,
        blk: usize,
        state: &RegState,
        base_reg: u8,
        uniform_reg: Option<u8>,
        imm_offset: i32,
        is_written: bool,
        width: MemWidth,
    ) -> Option<(usize, ValueId)> {
        let (orig, reg_add) = if let Some(ur) = uniform_reg {
            let orig = state.ur_ptr[ur as usize]?;
            let add = if base_reg == 255 {
                self.zero_u32
            } else {
                state.r[base_reg as usize]
            };
            (orig, add)
        } else {
            if base_reg == 255 {
                return None;
            }
            let orig = state.r_ptr[base_reg as usize]?;
            (orig, self.zero_u32)
        };

        if self.snapshot.is_mapped_storage_ptr(orig.bank, orig.cbuf_offset) == Some(false) {
            return None;
        }
        self.info.record_cbuf_read(orig.bank, orig.cbuf_offset, 8);
        let type_mask = match width {
            MemWidth::U8 | MemWidth::S8 => 1u32 << 1,
            MemWidth::U16 | MemWidth::S16 => 1u32 << 1,
            MemWidth::B64 => 1u32 << 3,
            _ => 1u32 << 2,
        };
        let ssbo_idx = self.info.record_ssbo(orig.bank, orig.cbuf_offset, is_written, type_mask)?;
        let mut total = self.alloc_val(blk, ValType::U32, SsaOp::IAdd(orig.byte_offset, reg_add));
        let align = self.profile.min_ssbo_alignment;
        if align > 1 && align <= (1u64 << 31) && align.is_power_of_two() {
            let align_mask_val = (align as u32) - 1;
            let cbuf_word_off = orig.cbuf_offset & !3;
            if let Some(imm) = self.snapshot.lookup_replacement(orig.bank, cbuf_word_off) {
                let align_rem = imm & align_mask_val;
                if align_rem != 0 {
                    let align_v = self.const_u32(blk, align_rem);
                    total = self.alloc_val(blk, ValType::U32, SsaOp::IAdd(total, align_v));
                }
            } else {
                let ptr_lo = self.alloc_val(
                    blk,
                    ValType::U32,
                    SsaOp::ReadCbuf {
                        bank: orig.bank,
                        word_offset: cbuf_word_off / 4,
                    },
                );
                let align_mask = self.const_u32(blk, align_mask_val);
                let align_off = self.alloc_val(blk, ValType::U32, SsaOp::BitAnd(ptr_lo, align_mask));
                total = self.alloc_val(blk, ValType::U32, SsaOp::IAdd(total, align_off));
            }
        }
        if imm_offset != 0 {
            let imm_v = self.const_u32(blk, imm_offset as u32);
            total = self.alloc_val(blk, ValType::U32, SsaOp::IAdd(total, imm_v));
        }
        Some((ssbo_idx, total))
    }

    fn resolve_shared_addr(
        &mut self,
        blk: usize,
        state: &RegState,
        base_reg: u8,
        uniform_reg: Option<u8>,
        imm_offset: i32,
        stride: u8,
    ) -> Option<ValueId> {
        let mut addr = if base_reg == 255 {
            self.zero_u32
        } else if stride != 0 {
            let sh = self.const_u32(blk, u32::from(stride) + 1);
            self.alloc_val(blk, ValType::U32, SsaOp::Shl(state.r[base_reg as usize], sh))
        } else {
            state.r[base_reg as usize]
        };
        if let Some(ur) = uniform_reg {
            let uval = state.ur[ur as usize];
            addr = self.alloc_val(blk, ValType::U32, SsaOp::IAdd(addr, uval));
        }
        if imm_offset != 0 {
            let iv = self.const_u32(blk, imm_offset as u32);
            addr = self.alloc_val(blk, ValType::U32, SsaOp::IAdd(addr, iv));
        }
        Some(addr)
    }

    fn lower_ssbo_load(
        &mut self,
        blk: usize,
        state: &mut RegState,
        ssbo_idx: usize,
        byte_addr: ValueId,
        dst: u8,
        width: MemWidth,
    ) {
        let two = self.const_u32(blk, 2);
        let word_base = self.alloc_val(blk, ValType::U32, SsaOp::LShr(byte_addr, two));
        let words = width.word_count();
        for w in 0..words {
            let w_idx = if w == 0 {
                word_base
            } else {
                let cw = self.const_u32(blk, w);
                self.alloc_val(blk, ValType::U32, SsaOp::IAdd(word_base, cw))
            };
            let loaded = self.alloc_val(blk, ValType::U32, SsaOp::LoadSsboWord { ssbo_idx, word_idx: w_idx });
            let final_val = self.extract_subword(blk, loaded, byte_addr, width);
            self.write_reg(state, dst.saturating_add(w as u8), final_val, None);
        }
    }

    fn extract_subword(&mut self, blk: usize, word: ValueId, byte_addr: ValueId, width: MemWidth) -> ValueId {
        match width {
            MemWidth::B32 | MemWidth::B64 | MemWidth::B128 => word,
            MemWidth::U8 | MemWidth::S8 => {
                let m3 = self.const_u32(blk, 3);
                let byte_pos = self.alloc_val(blk, ValType::U32, SsaOp::BitAnd(byte_addr, m3));
                let c8 = self.const_u32(blk, 3);
                let bit_shift = self.alloc_val(blk, ValType::U32, SsaOp::Shl(byte_pos, c8));
                let shifted = self.alloc_val(blk, ValType::U32, SsaOp::LShr(word, bit_shift));
                if width == MemWidth::U8 {
                    let m = self.const_u32(blk, 0xff);
                    self.alloc_val(blk, ValType::U32, SsaOp::BitAnd(shifted, m))
                } else {
                    self.alloc_val(blk, ValType::U32, SsaOp::SBitFieldExtract { val: shifted, offset: 0, count: 8 })
                }
            }
            MemWidth::U16 | MemWidth::S16 => {
                let m2 = self.const_u32(blk, 2);
                let byte_pos = self.alloc_val(blk, ValType::U32, SsaOp::BitAnd(byte_addr, m2));
                let c3 = self.const_u32(blk, 3);
                let bit_shift = self.alloc_val(blk, ValType::U32, SsaOp::Shl(byte_pos, c3));
                let shifted = self.alloc_val(blk, ValType::U32, SsaOp::LShr(word, bit_shift));
                if width == MemWidth::U16 {
                    let m = self.const_u32(blk, 0xffff);
                    self.alloc_val(blk, ValType::U32, SsaOp::BitAnd(shifted, m))
                } else {
                    self.alloc_val(blk, ValType::U32, SsaOp::SBitFieldExtract { val: shifted, offset: 0, count: 16 })
                }
            }
        }
    }

    fn lower_lop3_lut(&mut self, blk: usize, a: ValueId, b: ValueId, c: ValueId, lut: u8) -> ValueId {
        match lut {
            0x00 => return self.zero_u32,
            0xff => return self.const_u32(blk, u32::MAX),
            0xf0 => return a,
            0xcc => return b,
            0xaa => return c,
            0x0f => return self.alloc_val(blk, ValType::U32, SsaOp::BitNot(a)),
            0x33 => return self.alloc_val(blk, ValType::U32, SsaOp::BitNot(b)),
            0x55 => return self.alloc_val(blk, ValType::U32, SsaOp::BitNot(c)),
            0xc0 => return self.alloc_val(blk, ValType::U32, SsaOp::BitAnd(a, b)),
            0xfc => return self.alloc_val(blk, ValType::U32, SsaOp::BitOr(a, b)),
            0x3c => return self.alloc_val(blk, ValType::U32, SsaOp::BitXor(a, b)),
            0x66 => return self.alloc_val(blk, ValType::U32, SsaOp::BitXor(b, c)),
            0x5a => return self.alloc_val(blk, ValType::U32, SsaOp::BitXor(a, c)),
            0x96 => {
                let ab = self.alloc_val(blk, ValType::U32, SsaOp::BitXor(a, b));
                return self.alloc_val(blk, ValType::U32, SsaOp::BitXor(ab, c));
            }
            0xf8 => {
                let bc = self.alloc_val(blk, ValType::U32, SsaOp::BitAnd(b, c));
                return self.alloc_val(blk, ValType::U32, SsaOp::BitOr(a, bc));
            }
            0xea => {
                let ab = self.alloc_val(blk, ValType::U32, SsaOp::BitAnd(a, b));
                return self.alloc_val(blk, ValType::U32, SsaOp::BitOr(ab, c));
            }
            0x80 => {
                let ab = self.alloc_val(blk, ValType::U32, SsaOp::BitAnd(a, b));
                return self.alloc_val(blk, ValType::U32, SsaOp::BitAnd(ab, c));
            }
            0xfe => {
                let ab = self.alloc_val(blk, ValType::U32, SsaOp::BitOr(a, b));
                return self.alloc_val(blk, ValType::U32, SsaOp::BitOr(ab, c));
            }
            _ => {}
        }
        let na = self.alloc_val(blk, ValType::U32, SsaOp::BitNot(a));
        let nb = self.alloc_val(blk, ValType::U32, SsaOp::BitNot(b));
        let nc = self.alloc_val(blk, ValType::U32, SsaOp::BitNot(c));
        let mut acc = self.zero_u32;
        let mut first = true;
        for row in 0..8u8 {
            if (lut & (1 << row)) == 0 {
                continue;
            }
            let ta = if (row & 4) != 0 { a } else { na };
            let tb = if (row & 2) != 0 { b } else { nb };
            let tc = if (row & 1) != 0 { c } else { nc };
            let ab = self.alloc_val(blk, ValType::U32, SsaOp::BitAnd(ta, tb));
            let term = self.alloc_val(blk, ValType::U32, SsaOp::BitAnd(ab, tc));
            if first {
                acc = term;
                first = false;
            } else {
                acc = self.alloc_val(blk, ValType::U32, SsaOp::BitOr(acc, term));
            }
        }
        acc
    }

    fn const_u32_value(&self, id: ValueId) -> Option<u32> {
        if id == self.zero_u32 {
            return Some(0);
        }
        if id == self.one_u32 {
            return Some(1);
        }
        for block in self.blocks.iter().rev() {
            for insn in block.insns.iter().rev() {
                if insn.id == id {
                    if let SsaOp::ConstU32(v) = insn.op {
                        return Some(v);
                    }
                    return None;
                }
            }
        }
        None
    }

    #[allow(clippy::too_many_arguments)]
    fn lower_shf(
        &mut self,
        blk: usize,
        a: ValueId,
        shift_raw: ValueId,
        c: ValueId,
        right: bool,
        hi: bool,
        signed: bool,
        wrap: bool,
    ) -> ValueId {
        if let Some(k) = self.const_u32_value(shift_raw) {
            let eff = if wrap { k & 31 } else { k };
            if eff == 0 {
                return if hi { c } else { a };
            }
            if eff < 32 {
                let sh_v = self.const_u32(blk, eff);
                return match (right, hi) {
                    (true, true) => {
                        if signed {
                            self.alloc_val(blk, ValType::U32, SsaOp::AShr(c, sh_v))
                        } else {
                            self.alloc_val(blk, ValType::U32, SsaOp::LShr(c, sh_v))
                        }
                    }
                    (false, false) => self.alloc_val(blk, ValType::U32, SsaOp::Shl(a, sh_v)),
                    (true, false) => {
                        let inv_v = self.const_u32(blk, 32 - eff);
                        let lo_shr = self.alloc_val(blk, ValType::U32, SsaOp::LShr(a, sh_v));
                        let c_shl = self.alloc_val(blk, ValType::U32, SsaOp::Shl(c, inv_v));
                        self.alloc_val(blk, ValType::U32, SsaOp::BitOr(lo_shr, c_shl))
                    }
                    (false, true) => {
                        let inv_v = self.const_u32(blk, 32 - eff);
                        let c_shl = self.alloc_val(blk, ValType::U32, SsaOp::Shl(c, sh_v));
                        let a_shr = self.alloc_val(blk, ValType::U32, SsaOp::LShr(a, inv_v));
                        self.alloc_val(blk, ValType::U32, SsaOp::BitOr(c_shl, a_shr))
                    }
                };
            }
            return match (right, hi) {
                (true, true) => {
                    if signed {
                        let c31 = self.const_u32(blk, 31);
                        self.alloc_val(blk, ValType::U32, SsaOp::AShr(c, c31))
                    } else {
                        self.zero_u32
                    }
                }
                (false, false) => self.zero_u32,
                (false, true) => a,
                (true, false) => {
                    if eff < 64 {
                        let s = eff - 32;
                        if s == 0 {
                            c
                        } else {
                            let sv = self.const_u32(blk, s);
                            if signed {
                                self.alloc_val(blk, ValType::U32, SsaOp::AShr(c, sv))
                            } else {
                                self.alloc_val(blk, ValType::U32, SsaOp::LShr(c, sv))
                            }
                        }
                    } else if signed {
                        let c31 = self.const_u32(blk, 31);
                        self.alloc_val(blk, ValType::U32, SsaOp::AShr(c, c31))
                    } else {
                        self.zero_u32
                    }
                }
            };
        }

        let c31 = self.const_u32(blk, 31);
        let c32 = self.const_u32(blk, 32);
        let sh_mod = self.alloc_val(blk, ValType::U32, SsaOp::BitAnd(shift_raw, c31));
        let is_zero = self.alloc_val(
            blk,
            ValType::Bool,
            SsaOp::IntCmp { cmp: IntCmp::Eq, signed: false, a: sh_mod, b: self.zero_u32 },
        );
        let raw_inv = self.alloc_val(blk, ValType::U32, SsaOp::ISub(c32, sh_mod));
        let inv_sh = self.alloc_val(blk, ValType::U32, SsaOp::BitAnd(raw_inv, c31));

        if wrap {
            return match (right, hi) {
                (true, true) => {
                    if signed {
                        self.alloc_val(blk, ValType::U32, SsaOp::AShr(c, sh_mod))
                    } else {
                        self.alloc_val(blk, ValType::U32, SsaOp::LShr(c, sh_mod))
                    }
                }
                (true, false) => {
                    let lo_shr = self.alloc_val(blk, ValType::U32, SsaOp::LShr(a, sh_mod));
                    let c_shl = self.alloc_val(blk, ValType::U32, SsaOp::Shl(c, inv_sh));
                    let comb = self.alloc_val(blk, ValType::U32, SsaOp::BitOr(lo_shr, c_shl));
                    self.alloc_val(blk, ValType::U32, SsaOp::Select { cond: is_zero, t: a, f: comb })
                }
                (false, false) => self.alloc_val(blk, ValType::U32, SsaOp::Shl(a, sh_mod)),
                (false, true) => {
                    let c_shl = self.alloc_val(blk, ValType::U32, SsaOp::Shl(c, sh_mod));
                    let a_shr = self.alloc_val(blk, ValType::U32, SsaOp::LShr(a, inv_sh));
                    let comb = self.alloc_val(blk, ValType::U32, SsaOp::BitOr(c_shl, a_shr));
                    self.alloc_val(blk, ValType::U32, SsaOp::Select { cond: is_zero, t: c, f: comb })
                }
            };
        }

        let ge_32 = self.alloc_val(
            blk,
            ValType::Bool,
            SsaOp::IntCmp { cmp: IntCmp::Ge, signed: false, a: shift_raw, b: c32 },
        );
        match (right, hi) {
            (true, true) => {
                if signed {
                    let sh = self.alloc_val(blk, ValType::U32, SsaOp::Glsl2(GlslOp::UMin, shift_raw, c31));
                    self.alloc_val(blk, ValType::U32, SsaOp::AShr(c, sh))
                } else {
                    let base = self.alloc_val(blk, ValType::U32, SsaOp::LShr(c, sh_mod));
                    self.alloc_val(blk, ValType::U32, SsaOp::Select { cond: ge_32, t: self.zero_u32, f: base })
                }
            }
            (false, false) => {
                let base = self.alloc_val(blk, ValType::U32, SsaOp::Shl(a, sh_mod));
                self.alloc_val(blk, ValType::U32, SsaOp::Select { cond: ge_32, t: self.zero_u32, f: base })
            }
            (false, true) => {
                let c_shl = self.alloc_val(blk, ValType::U32, SsaOp::Shl(c, sh_mod));
                let a_shr = self.alloc_val(blk, ValType::U32, SsaOp::LShr(a, inv_sh));
                let comb = self.alloc_val(blk, ValType::U32, SsaOp::BitOr(c_shl, a_shr));
                let lt_32 = self.alloc_val(blk, ValType::U32, SsaOp::Select { cond: is_zero, t: c, f: comb });
                self.alloc_val(blk, ValType::U32, SsaOp::Select { cond: ge_32, t: a, f: lt_32 })
            }
            (true, false) => {
                let lo_shr = self.alloc_val(blk, ValType::U32, SsaOp::LShr(a, sh_mod));
                let c_shl = self.alloc_val(blk, ValType::U32, SsaOp::Shl(c, inv_sh));
                let comb = self.alloc_val(blk, ValType::U32, SsaOp::BitOr(lo_shr, c_shl));
                let lt_32 = self.alloc_val(blk, ValType::U32, SsaOp::Select { cond: is_zero, t: a, f: comb });
                let mid = if signed {
                    self.alloc_val(blk, ValType::U32, SsaOp::AShr(c, sh_mod))
                } else {
                    self.alloc_val(blk, ValType::U32, SsaOp::LShr(c, sh_mod))
                };
                let c64 = self.const_u32(blk, 64);
                let ge_64 = self.alloc_val(
                    blk,
                    ValType::Bool,
                    SsaOp::IntCmp { cmp: IntCmp::Ge, signed: false, a: shift_raw, b: c64 },
                );
                let hi_overflow = if signed {
                    self.alloc_val(blk, ValType::U32, SsaOp::AShr(c, c31))
                } else {
                    self.zero_u32
                };
                let ge_32_res = self.alloc_val(
                    blk,
                    ValType::U32,
                    SsaOp::Select { cond: ge_64, t: hi_overflow, f: mid },
                );
                self.alloc_val(blk, ValType::U32, SsaOp::Select { cond: ge_32, t: ge_32_res, f: lt_32 })
            }
        }
    }
}

#[derive(Default)]
struct LoopPhis {
    r: Vec<(u8, ValueId, ValueId)>,
    ur: Vec<(u8, ValueId, ValueId)>,
    p: Vec<(u8, ValueId, ValueId)>,
    up: Vec<(u8, ValueId, ValueId)>,
    r_ptr: Vec<(u8, ValueId, PtrOrigin)>,
    ur_ptr: Vec<(u8, ValueId, PtrOrigin)>,
}

struct LoopBuilderSnapshot {
    blocks_len: usize,
    next_id: u32,
    shared_bytes_needed: u32,
    local_bytes_needed: u32,
    uses_dynamic_cbuf: bool,
    info: ShaderInfo,
    preheader_term: Terminator,
}

impl LoopBuilderSnapshot {
    fn capture(builder: &SsaBuilder<'_>, preheader: usize) -> Self {
        Self {
            blocks_len: builder.blocks.len(),
            next_id: builder.next_id,
            shared_bytes_needed: builder.shared_bytes_needed,
            local_bytes_needed: builder.local_bytes_needed,
            uses_dynamic_cbuf: builder.uses_dynamic_cbuf,
            info: builder.info.clone(),
            preheader_term: builder.blocks[preheader].terminator.clone(),
        }
    }

    fn restore(&self, builder: &mut SsaBuilder<'_>, preheader: usize) {
        builder.blocks.truncate(self.blocks_len);
        builder.blocks[preheader].terminator = self.preheader_term.clone();
        builder.next_id = self.next_id;
        builder.shared_bytes_needed = self.shared_bytes_needed;
        builder.local_bytes_needed = self.local_bytes_needed;
        builder.uses_dynamic_cbuf = self.uses_dynamic_cbuf;
        builder.info = self.info.clone();
    }
}

fn find_invalid_loop_ptrs(state: &RegState, phis: &LoopPhis) -> (Vec<u8>, Vec<u8>) {
    let bad_r = phis
        .r_ptr
        .iter()
        .filter_map(|&(reg, _, pre_orig)| {
            let ok = state.r_ptr[reg as usize]
                .is_some_and(|post| post.bank == pre_orig.bank && post.cbuf_offset == pre_orig.cbuf_offset);
            (!ok).then_some(reg)
        })
        .collect();
    let bad_ur = phis
        .ur_ptr
        .iter()
        .filter_map(|&(ur, _, pre_orig)| {
            let ok = state.ur_ptr[ur as usize]
                .is_some_and(|post| post.bank == pre_orig.bank && post.cbuf_offset == pre_orig.cbuf_offset);
            (!ok).then_some(ur)
        })
        .collect();
    (bad_r, bad_ur)
}

fn clear_invalid_loop_ptrs(state: &mut RegState, bad_r: &[u8], bad_ur: &[u8]) {
    for &r in bad_r {
        state.r_ptr[r as usize] = None;
    }
    for &ur in bad_ur {
        state.ur_ptr[ur as usize] = None;
    }
}

fn is_subword_width(width: MemWidth) -> bool {
    matches!(width, MemWidth::U8 | MemWidth::S8 | MemWidth::U16 | MemWidth::S16)
}

fn patch_phi(block: &mut SsaBlock, phi_id: ValueId, entries: Vec<(usize, ValueId)>) {
    for insn in &mut block.insns {
        if insn.id == phi_id {
            insn.op = SsaOp::Phi(entries);
            break;
        }
    }
}

#[derive(Default)]
struct ModifiedSet {
    r: BTreeSet<u8>,
    ur: BTreeSet<u8>,
    p: BTreeSet<u8>,
    up: BTreeSet<u8>,
}

impl ModifiedSet {
    fn add_r(&mut self, reg: u8) {
        if reg < 255 {
            self.r.insert(reg);
        }
    }

    fn add_r_range(&mut self, base: u8, count: u32) {
        for w in 0..count {
            self.add_r(base.saturating_add(w as u8));
        }
    }

    fn add_ur(&mut self, ur: u8) {
        if ur < 63 {
            self.ur.insert(ur);
        }
    }

    fn add_ur_range(&mut self, base: u8, count: u32) {
        for w in 0..count {
            self.add_ur(base.saturating_add(w as u8));
        }
    }

    fn add_p(&mut self, p: u8) {
        if p < 7 {
            self.p.insert(p);
        }
    }

    fn add_up(&mut self, up: u8) {
        if up < 7 {
            self.up.insert(up);
        }
    }
}

fn record_insn_modified_regs(op: DecodedOp, set: &mut ModifiedSet) {
    match op {
        DecodedOp::Mov { dst, .. }
        | DecodedOp::Sel { dst, .. }
        | DecodedOp::Cs2rZero { dst }
        | DecodedOp::S2r { dst, .. }
        | DecodedOp::Imnmx { dst, .. }
        | DecodedOp::Iabs { dst, .. }
        | DecodedOp::Popc { dst, .. }
        | DecodedOp::Brev { dst, .. }
        | DecodedOp::Flo { dst, .. }
        | DecodedOp::Sgxt { dst, .. }
        | DecodedOp::Prmt { dst, .. }
        | DecodedOp::Shf { dst, .. }
        | DecodedOp::Fadd { dst, .. }
        | DecodedOp::Fmul { dst, .. }
        | DecodedOp::Ffma { dst, .. }
        | DecodedOp::Fmnmx { dst, .. }
        | DecodedOp::Fsel { dst, .. }
        | DecodedOp::Mufu { dst, .. }
        | DecodedOp::I2f { dst, .. }
        | DecodedOp::F2i { dst, .. }
        | DecodedOp::F2f { dst, .. }
        | DecodedOp::Hadd2 { dst, .. }
        | DecodedOp::Hmul2 { dst, .. }
        | DecodedOp::Hfma2 { dst, .. }
        | DecodedOp::Atoms { dst, .. } => set.add_r(dst),
        DecodedOp::Shfl { dst, pred_out, .. } | DecodedOp::Lop3 { dst, pred_out, .. } => {
            set.add_r(dst);
            set.add_p(pred_out);
        }
        DecodedOp::Iadd3 { dst, carry_out0, carry_out1, .. } => {
            set.add_r(dst);
            set.add_p(carry_out0);
            set.add_p(carry_out1);
        }
        DecodedOp::Lea { dst, carry_out, .. } => {
            set.add_r(dst);
            set.add_p(carry_out);
        }
        DecodedOp::Imad { dst, wide, .. } => {
            set.add_r(dst);
            if wide {
                set.add_r(dst.saturating_add(1));
            }
        }
        DecodedOp::Isetp { dst_p, dst_q, .. } | DecodedOp::Fsetp { dst_p, dst_q, .. } => {
            set.add_p(dst_p);
            set.add_p(dst_q);
        }
        DecodedOp::Umov { dst_ur, .. }
        | DecodedOp::S2ur { dst_ur, .. }
        | DecodedOp::R2ur { dst_ur, .. }
        | DecodedOp::Ushf { dst_ur, .. }
        | DecodedOp::Ulea { dst_ur, .. }
        | DecodedOp::Uflo { dst_ur, .. } => set.add_ur(dst_ur),
        DecodedOp::Uiadd3 { dst_ur, carry_out, .. } => {
            set.add_ur(dst_ur);
            set.add_up(carry_out);
        }
        DecodedOp::Ulop3 { dst_ur, pred_out, .. } => {
            set.add_ur(dst_ur);
            set.add_up(pred_out);
        }
        DecodedOp::Uisetp { dst_up, .. } => set.add_up(dst_up),
        DecodedOp::Uimad { dst_ur, wide, .. } => {
            set.add_ur(dst_ur);
            if wide {
                set.add_ur(dst_ur.saturating_add(1));
            }
        }
        DecodedOp::Ldc { dst, width, .. }
        | DecodedOp::Ldg { dst, width, .. }
        | DecodedOp::Lds { dst, width, .. }
        | DecodedOp::Ldl { dst, width, .. } => set.add_r_range(dst, width.word_count()),
        DecodedOp::Uldc { dst_ur, width, .. } => set.add_ur_range(dst_ur, width.word_count()),
        DecodedOp::Atomg { dst: Some(d), .. } => set.add_r(d),
        DecodedOp::Vote { dst_reg, dst_uniform, pred_out, .. } => {
            if dst_uniform {
                set.add_ur(dst_reg);
                set.add_up(pred_out);
            } else {
                set.add_r(dst_reg);
                set.add_p(pred_out);
            }
        }
        DecodedOp::Hmma { dst, .. } => {
            set.add_r(dst);
            set.add_r(dst.saturating_add(1));
        }
        _ => {}
    }
}

fn collect_modified_regs(nodes: &[CfgNode], decoded: &[DecodedInsn]) -> ModifiedSet {
    let mut set = ModifiedSet::default();
    fn visit(node: &CfgNode, decoded: &[DecodedInsn], set: &mut ModifiedSet) {
        match node {
            CfgNode::Range { start, end_excl } => {
                for insn in &decoded[*start..*end_excl] {
                    record_insn_modified_regs(insn.op, set);
                }
            }
            CfgNode::If { then_nodes, else_nodes, .. } => {
                for n in then_nodes {
                    visit(n, decoded, set);
                }
                for n in else_nodes {
                    visit(n, decoded, set);
                }
            }
            CfgNode::Loop { body_nodes, .. } => {
                for n in body_nodes {
                    visit(n, decoded, set);
                }
            }
        }
    }
    for n in nodes {
        visit(n, decoded, &mut set);
    }
    set
}

fn find_reachable(decoded: &[DecodedInsn]) -> Vec<bool> {
    let n = decoded.len();
    let mut reachable = vec![false; n];
    if n == 0 {
        return reachable;
    }
    let mut q = VecDeque::new();
    reachable[0] = true;
    q.push_back(0usize);
    while let Some(idx) = q.pop_front() {
        let insn = decoded[idx];
        match insn.op {
            DecodedOp::Exit => {
                if !insn.guard.is_always_true() && idx + 1 < n && !reachable[idx + 1] {
                    reachable[idx + 1] = true;
                    q.push_back(idx + 1);
                }
            }
            DecodedOp::Bra { target_index, extra_pred } => {
                if target_index >= 0 && (target_index as usize) < n {
                    let t = target_index as usize;
                    if !reachable[t] {
                        reachable[t] = true;
                        q.push_back(t);
                    }
                }
                let unconditional = insn.guard.is_always_true() && extra_pred.is_always_true();
                if !unconditional && idx + 1 < n && !reachable[idx + 1] {
                    reachable[idx + 1] = true;
                    q.push_back(idx + 1);
                }
            }
            _ => {
                if idx + 1 < n && !reachable[idx + 1] {
                    reachable[idx + 1] = true;
                    q.push_back(idx + 1);
                }
            }
        }
    }
    reachable
}

/// Builds a clean structured region tree over linear range `[start, end_excl)`.
fn structure_range(
    decoded: &[DecodedInsn],
    start: usize,
    end_excl: usize,
) -> Result<Vec<CfgNode>, FallbackReason> {
    let mut nodes = Vec::new();
    let mut cur = start;
    let mut range_start = start;

    while cur < end_excl {
        let insn = decoded[cur];
        match insn.op {
            DecodedOp::Unsupported { raw_opcode, reason } => {
                return Err(FallbackReason {
                    offset: (insn.index * 16) as u32,
                    opcode: raw_opcode,
                    reason,
                });
            }
            DecodedOp::Bra { target_index, extra_pred } => {
                if target_index < 0 || (target_index as usize) >= decoded.len() {
                    return Err(FallbackReason {
                        offset: (cur * 16) as u32,
                        opcode: insn.raw_opcode,
                        reason: "branch target out of range",
                    });
                }
                let t = target_index as usize;
                let effective_guard = match (insn.guard.is_always_true(), extra_pred.is_always_true()) {
                    (true, true) => PredGuard::always_true(),
                    (false, true) => insn.guard,
                    (true, false) => extra_pred,
                    (false, false) => {
                        return Err(FallbackReason {
                            offset: (cur * 16) as u32,
                            opcode: insn.raw_opcode,
                            reason: "dual-predicated branch",
                        });
                    }
                };
                if t == cur && effective_guard.is_always_true() {
                    // Self-loop idle trap / post-compute spin treated as terminator.
                    nodes.push(CfgNode::Range { start: range_start, end_excl: cur });
                    return Ok(nodes);
                }
                if t < cur && t >= start {
                    // Structured do-while loop: flush range before `t`, make `[t..cur]` loop body!
                    if t > range_start {
                        nodes.push(CfgNode::Range { start: range_start, end_excl: t });
                    }
                    // Rebuild body excluding already-collected earlier nodes inside `[t..cur]`
                    // only when `t >= range_start`. If `t < range_start` (backedge crosses earlier if/loop), fall back.
                    if t < range_start {
                        return Err(FallbackReason {
                            offset: (cur * 16) as u32,
                            opcode: insn.raw_opcode,
                            reason: "overlapping backward branch",
                        });
                    }
                    let body = structure_range(decoded, t, cur)?;
                    nodes.push(CfgNode::Loop {
                        body_nodes: body,
                        continue_cond: effective_guard,
                        continue_negated: false,
                    });
                    cur += 1;
                    range_start = cur;
                    continue;
                } else if t > cur && t <= end_excl {
                    // Forward branch: if unconditional (`t > cur + 1`), skip or check diamond.
                    if cur > range_start {
                        nodes.push(CfgNode::Range { start: range_start, end_excl: cur });
                    }
                    // Check if end of `then` (`t - 1`) is an unconditional forward BRA to `else_end`.
                    if effective_guard.is_always_true() {
                        // Unconditional skip `[cur+1..t]`
                        cur = t;
                        range_start = cur;
                        continue;
                    }
                    // Conditional `@P BRA t`: body between `cur+1..t` runs when `!P` (or up to unconditional else jump).
                    let (else_nodes, then_nodes, resume_at) = match decoded[t - 1].op {
                        DecodedOp::Bra { target_index: jump_target, extra_pred: jump_pred }
                            if t > cur + 1
                                && decoded[t - 1].guard.is_always_true()
                                && jump_pred.is_always_true()
                                && jump_target >= t as i32
                                && (jump_target as usize) <= end_excl =>
                        {
                            let fallthrough = structure_range(decoded, cur + 1, t - 1)?;
                            let taken = structure_range(decoded, t, jump_target as usize)?;
                            (fallthrough, taken, jump_target as usize)
                        }
                        _ => (structure_range(decoded, cur + 1, t)?, Vec::new(), t),
                    };
                    nodes.push(CfgNode::If {
                        cond: effective_guard,
                        then_nodes,
                        else_nodes,
                    });
                    cur = resume_at;
                    range_start = cur;
                    continue;
                } else {
                    return Err(FallbackReason {
                        offset: (cur * 16) as u32,
                        opcode: insn.raw_opcode,
                        reason: "irreducible cross-region branch",
                    });
                }
            }
            DecodedOp::Exit if insn.guard.is_always_true() => {
                nodes.push(CfgNode::Range {
                    start: range_start,
                    end_excl: cur + 1,
                });
                return Ok(nodes);
            }
            _ => {
                cur += 1;
            }
        }
    }
    if cur > range_start {
        nodes.push(CfgNode::Range {
            start: range_start,
            end_excl: cur,
        });
    }
    Ok(nodes)
}

/// Lowers SM86 native program input to optimized SSA IR, or cleanly returns `FallbackReason`.
pub fn lower_to_ssa(input: &LowerInput<'_>) -> Result<SsaProgram, FallbackReason> {
    if input.profile.supported_spirv < SPIRV_1_6_VERSION {
        return Err(FallbackReason {
            offset: 0,
            opcode: 0,
            reason: "driver SPIR-V version below 1.6",
        });
    }
    if input.stage != Stage::Compute {
        return Err(FallbackReason {
            offset: 0,
            opcode: 0,
            reason: "non-compute stage routed to Maxwell lowering",
        });
    }
    if input.code.is_empty() {
        return Err(FallbackReason {
            offset: 0,
            opcode: 0,
            reason: "empty SM86 shader code",
        });
    }

    let decoded = decode_program(input.code);
    let reachable = find_reachable(&decoded);

    // Ensure every reachable instruction is supported before structuring.
    for (idx, insn) in decoded.iter().enumerate() {
        if reachable[idx] {
            if let DecodedOp::Unsupported { raw_opcode, reason } = insn.op {
                return Err(FallbackReason {
                    offset: (idx * 16) as u32,
                    opcode: raw_opcode,
                    reason,
                });
            }
        }
    }

    // Find highest reachable index + 1 so dead padding after EXIT does not trigger errors.
    let mut reach_end = 0usize;
    for (i, &r) in reachable.iter().enumerate() {
        if r {
            reach_end = i + 1;
        }
    }

    let structured = structure_range(&decoded, 0, reach_end)?;
    let coop_config = input.profile.coop_layout.normalized();

    let mut builder = SsaBuilder {
        stage: input.stage,
        program_key: input.program_key,
        total_sm86_insns: input.code.len(),
        decoded,
        profile: input.profile,
        coop_config,
        snapshot: &input.snapshot,
        info: ShaderInfo::default(),
        blocks: Vec::new(),
        next_id: 1,
        workgroup_size: [
            input.workgroup_size[0].max(1),
            input.workgroup_size[1].max(1),
            input.workgroup_size[2].max(1),
        ],
        shared_bytes_needed: input.shared_memory_size,
        local_bytes_needed: input.local_memory_size,
        uses_dynamic_cbuf: false,
        zero_u32: ValueId(0),
        one_u32: ValueId(0),
        true_bool: ValueId(0),
        false_bool: ValueId(0),
    };

    let entry_blk = builder.new_block();
    builder.zero_u32 = builder.alloc_val(entry_blk, ValType::U32, SsaOp::ConstU32(0));
    builder.one_u32 = builder.alloc_val(entry_blk, ValType::U32, SsaOp::ConstU32(1));
    builder.true_bool = builder.alloc_val(entry_blk, ValType::Bool, SsaOp::ConstBool(true));
    builder.false_bool = builder.alloc_val(entry_blk, ValType::Bool, SsaOp::ConstBool(false));

    let mut state = RegState {
        r: [builder.zero_u32; 255],
        ur: [builder.zero_u32; 63],
        p: [builder.false_bool; 7],
        up: [builder.false_bool; 7],
        r_ptr: [None; 255],
        ur_ptr: [None; 63],
        r_cbuf_hi: [None; 255],
        ur_cbuf_hi: [None; 63],
    };

    let mut cur_blk = entry_blk;
    let mut active = true;
    builder.lower_node_seq(&structured, &mut cur_blk, &mut state, &mut active)?;
    if active {
        builder.blocks[cur_blk].terminator = Terminator::Return;
    }

    let mut bindings = input.bindings;
    builder
        .info
        .finalize_descriptors(&mut bindings, input.profile.unified_descriptor_binding);

    let mut program = SsaProgram {
        stage: input.stage,
        workgroup_size: builder.workgroup_size,
        shared_memory_bytes: builder.shared_bytes_needed.saturating_add(3) & !3,
        local_memory_bytes: builder.local_bytes_needed.saturating_add(3) & !3,
        coop_config: builder.coop_config,
        profile: builder.profile,
        initial_bindings: input.bindings,
        bindings,
        info: builder.info,
        blocks: builder.blocks,
        next_value_id: builder.next_id,
        uses_dynamic_cbuf: builder.uses_dynamic_cbuf,
    };

    optimize_ssa(&mut program);
    Ok(program)
}

#[derive(Default)]
struct OptFoldState {
    copies: BTreeMap<ValueId, ValueId>,
    const_u32: BTreeMap<ValueId, u32>,
    const_bool: BTreeMap<ValueId, bool>,
}

impl OptFoldState {
    fn clear(&mut self) {
        self.copies.clear();
        self.const_u32.clear();
        self.const_bool.clear();
    }

    fn set_const_u32(&mut self, insn: &mut SsaInsn, val: u32) {
        insn.op = SsaOp::ConstU32(val);
        self.const_u32.insert(insn.id, val);
    }

    fn set_copy(&mut self, insn: &mut SsaInsn, target: ValueId) {
        self.copies.insert(insn.id, target);
        insn.op = SsaOp::Copy(target);
    }

    fn simplify_commutative_id(
        &mut self,
        insn: &mut SsaInsn,
        a: ValueId,
        b: ValueId,
        identity: u32,
        absorbing: Option<u32>,
        fold: impl FnOnce(u32, u32) -> u32,
    ) {
        if let (Some(&ca), Some(&cb)) = (self.const_u32.get(&a), self.const_u32.get(&b)) {
            self.set_const_u32(insn, fold(ca, cb));
        } else if self.const_u32.get(&b) == Some(&identity) {
            self.set_copy(insn, a);
        } else if self.const_u32.get(&a) == Some(&identity) && identity != u32::MAX {
            self.set_copy(insn, b);
        } else if let Some(abs_val) = absorbing {
            if self.const_u32.get(&a) == Some(&abs_val) || self.const_u32.get(&b) == Some(&abs_val) {
                self.set_const_u32(insn, abs_val);
            }
        }
    }
}

fn simplify_ssa_insn(insn: &mut SsaInsn, state: &mut OptFoldState) {
    rewrite_operands(&mut insn.op, &state.copies);
    match insn.op {
        SsaOp::ConstU32(v) => {
            state.const_u32.insert(insn.id, v);
        }
        SsaOp::ConstBool(b) => {
            state.const_bool.insert(insn.id, b);
        }
        SsaOp::Copy(src) => {
            state.copies.insert(insn.id, src);
        }
        SsaOp::Phi(ref entries) => {
            if let Some((_, first)) = entries.first() {
                if entries.iter().all(|(_, v)| v == first || *v == insn.id) {
                    state.copies.insert(insn.id, *first);
                }
            }
        }
        SsaOp::IAdd(a, b) => {
            state.simplify_commutative_id(insn, a, b, 0, None, u32::wrapping_add);
        }
        SsaOp::IMul(a, b) => {
            state.simplify_commutative_id(insn, a, b, 1, Some(0), u32::wrapping_mul);
        }
        SsaOp::BitOr(a, b) => {
            state.simplify_commutative_id(insn, a, b, 0, None, |x, y| x | y);
        }
        SsaOp::BitAnd(a, b) => {
            state.simplify_commutative_id(insn, a, b, u32::MAX, Some(0), |x, y| x & y);
        }
        SsaOp::BitXor(a, b) if a == b => {
            state.set_const_u32(insn, 0);
        }
        SsaOp::Shl(a, b) | SsaOp::LShr(a, b) if state.const_u32.get(&b) == Some(&0) => {
            state.set_copy(insn, a);
        }
        SsaOp::Select { cond, t, f } => {
            if let Some(&cb) = state.const_bool.get(&cond) {
                state.set_copy(insn, if cb { t } else { f });
            } else if t == f {
                state.set_copy(insn, t);
            }
        }
        SsaOp::BoolNot(v) => {
            if let Some(&cb) = state.const_bool.get(&v) {
                insn.op = SsaOp::ConstBool(!cb);
                state.const_bool.insert(insn.id, !cb);
            }
        }
        _ => {}
    }
}

fn propagate_and_fold_pass(program: &mut SsaProgram, state: &mut OptFoldState) {
    state.clear();
    for block in &mut program.blocks {
        for insn in &mut block.insns {
            simplify_ssa_insn(insn, state);
        }
        if let Terminator::BranchCond { cond, .. } = &mut block.terminator {
            *cond = resolve_copy(&state.copies, *cond);
        }
    }
}

fn eliminate_dead_code(program: &mut SsaProgram) {
    let mut live: BTreeSet<ValueId> = BTreeSet::new();
    let mut def_map: BTreeMap<ValueId, Vec<ValueId>> = BTreeMap::new();
    let mut worklist: VecDeque<ValueId> = VecDeque::new();

    for block in &program.blocks {
        if let Terminator::BranchCond { cond, .. } = block.terminator {
            if live.insert(cond) {
                worklist.push_back(cond);
            }
        }
        for insn in &block.insns {
            let mut deps = Vec::new();
            collect_operands(&insn.op, &mut deps);
            def_map.insert(insn.id, deps);
            if is_side_effect(&insn.op) && live.insert(insn.id) {
                worklist.push_back(insn.id);
            }
        }
    }

    while let Some(v) = worklist.pop_front() {
        if let Some(deps) = def_map.get(&v) {
            for &dep in deps {
                if live.insert(dep) {
                    worklist.push_back(dep);
                }
            }
        }
    }

    for block in &mut program.blocks {
        block.insns.retain(|i| live.contains(&i.id));
    }
}

fn recompute_post_dce_flags(program: &mut SsaProgram) {
    program.info.uses_int64 = program.blocks.iter().any(|block| {
        block
            .insns
            .iter()
            .any(|insn| insn.ty == ValType::U64 && !matches!(insn.op, SsaOp::CoopHmma { .. }))
    });
}

/// Performs copy propagation, constant folding, algebraic simplification, and dead-code elimination.
fn optimize_ssa(program: &mut SsaProgram) {
    let mut state = OptFoldState::default();
    for _pass in 0..3 {
        propagate_and_fold_pass(program, &mut state);
    }
    eliminate_dead_code(program);
    recompute_post_dce_flags(program);
}

fn is_side_effect(op: &SsaOp) -> bool {
    matches!(
        op,
        SsaOp::StoreSsboWord { .. }
            | SsaOp::AtomicSsboWord { .. }
            | SsaOp::StoreSharedWord { .. }
            | SsaOp::AtomicSharedWord { .. }
            | SsaOp::AtomicSharedCas { .. }
            | SsaOp::StoreLocalWord { .. }
            | SsaOp::ControlBarrier
            | SsaOp::MemoryBarrier { .. }
            | SsaOp::CoopHmma { .. }
    )
}

fn resolve_copy(copies: &BTreeMap<ValueId, ValueId>, mut v: ValueId) -> ValueId {
    for _ in 0..32 {
        match copies.get(&v) {
            Some(&next) if next != v => v = next,
            _ => break,
        }
    }
    v
}

fn rewrite_operands(op: &mut SsaOp, copies: &BTreeMap<ValueId, ValueId>) {
    let r = |v: &mut ValueId| *v = resolve_copy(copies, *v);
    match op {
        SsaOp::ConstU32(_)
        | SsaOp::ConstBool(_)
        | SsaOp::ConstU64(_)
        | SsaOp::Undef
        | SsaOp::ReadBuiltin(_)
        | SsaOp::ReadCbuf { .. }
        | SsaOp::ControlBarrier
        | SsaOp::MemoryBarrier { .. } => {}
        SsaOp::ReadCbufDynamic { byte_offset, .. } => r(byte_offset),
        SsaOp::Copy(a)
        | SsaOp::Bitcast { val: a, .. }
        | SsaOp::BitNot(a)
        | SsaOp::INeg(a)
        | SsaOp::BitCount(a)
        | SsaOp::BitReverse(a)
        | SsaOp::SBitFieldExtract { val: a, .. }
        | SsaOp::UBitFieldExtract { val: a, .. }
        | SsaOp::BoolNot(a)
        | SsaOp::FNeg(a)
        | SsaOp::FAbs(a)
        | SsaOp::Glsl1(_, a)
        | SsaOp::SConvertToF32(a)
        | SsaOp::UConvertToF32(a)
        | SsaOp::F32ConvertToS(a)
        | SsaOp::F32ConvertToU(a)
        | SsaOp::FConvertF32ToF16Lo(a)
        | SsaOp::FConvertF16LoToF32(a)
        | SsaOp::LoadSsboWord { word_idx: a, .. }
        | SsaOp::LoadSharedWord { word_idx: a }
        | SsaOp::LoadLocalWord { word_idx: a }
        | SsaOp::SubgroupVote { pred: a, .. }
        | SsaOp::SubgroupBallot { pred: a }
        | SsaOp::CoopHmmaExtract { hmma: a, .. } => r(a),
        SsaOp::Phi(entries) => {
            for (_, v) in entries {
                r(v);
            }
        }
        SsaOp::Select { cond, t, f } => {
            r(cond);
            r(t);
            r(f);
        }
        SsaOp::IAdd(a, b)
        | SsaOp::ISub(a, b)
        | SsaOp::IMul(a, b)
        | SsaOp::UMulHi(a, b)
        | SsaOp::SMulHi(a, b)
        | SsaOp::BitAnd(a, b)
        | SsaOp::BitOr(a, b)
        | SsaOp::BitXor(a, b)
        | SsaOp::Shl(a, b)
        | SsaOp::LShr(a, b)
        | SsaOp::AShr(a, b)
        | SsaOp::IntCmp { a, b, .. }
        | SsaOp::BoolAnd(a, b)
        | SsaOp::BoolOr(a, b)
        | SsaOp::BoolXor(a, b)
        | SsaOp::FAdd(a, b)
        | SsaOp::FSub(a, b)
        | SsaOp::FMul(a, b)
        | SsaOp::FDiv(a, b)
        | SsaOp::FSet { a, b, .. }
        | SsaOp::Glsl2(_, a, b)
        | SsaOp::HAdd2 { a, b }
        | SsaOp::HMul2 { a, b }
        | SsaOp::StoreSsboWord { word_idx: a, val: b, .. }
        | SsaOp::AtomicSsboWord { word_idx: a, data: b, .. }
        | SsaOp::StoreSharedWord { word_idx: a, val: b }
        | SsaOp::AtomicSharedWord { word_idx: a, data: b, .. }
        | SsaOp::StoreLocalWord { word_idx: a, val: b }
        | SsaOp::SubgroupShuffle { val: a, lane_or_delta: b, .. } => {
            r(a);
            r(b);
        }
        SsaOp::HFma2 { a, b, c } => {
            r(a);
            r(b);
            r(c);
        }
        SsaOp::AtomicSharedCas { word_idx: a, comparator: b, value: c } => {
            r(a);
            r(b);
            r(c);
        }
        SsaOp::CoopHmma { a, a_len, b, b_len, c, .. } => {
            for slot in &mut a[..*a_len] {
                r(slot);
            }
            for slot in &mut b[..*b_len] {
                r(slot);
            }
            for slot in c {
                r(slot);
            }
        }
    }
}

fn collect_operands(op: &SsaOp, out: &mut Vec<ValueId>) {
    match op {
        SsaOp::ConstU32(_)
        | SsaOp::ConstBool(_)
        | SsaOp::ConstU64(_)
        | SsaOp::Undef
        | SsaOp::ReadBuiltin(_)
        | SsaOp::ReadCbuf { .. }
        | SsaOp::ControlBarrier
        | SsaOp::MemoryBarrier { .. } => {}
        SsaOp::ReadCbufDynamic { byte_offset, .. } => out.push(*byte_offset),
        SsaOp::Copy(a)
        | SsaOp::Bitcast { val: a, .. }
        | SsaOp::BitNot(a)
        | SsaOp::INeg(a)
        | SsaOp::BitCount(a)
        | SsaOp::BitReverse(a)
        | SsaOp::SBitFieldExtract { val: a, .. }
        | SsaOp::UBitFieldExtract { val: a, .. }
        | SsaOp::BoolNot(a)
        | SsaOp::FNeg(a)
        | SsaOp::FAbs(a)
        | SsaOp::Glsl1(_, a)
        | SsaOp::SConvertToF32(a)
        | SsaOp::UConvertToF32(a)
        | SsaOp::F32ConvertToS(a)
        | SsaOp::F32ConvertToU(a)
        | SsaOp::FConvertF32ToF16Lo(a)
        | SsaOp::FConvertF16LoToF32(a)
        | SsaOp::LoadSsboWord { word_idx: a, .. }
        | SsaOp::LoadSharedWord { word_idx: a }
        | SsaOp::LoadLocalWord { word_idx: a }
        | SsaOp::SubgroupVote { pred: a, .. }
        | SsaOp::SubgroupBallot { pred: a }
        | SsaOp::CoopHmmaExtract { hmma: a, .. } => out.push(*a),
        SsaOp::Phi(entries) => {
            for (_, v) in entries {
                out.push(*v);
            }
        }
        SsaOp::Select { cond, t, f } => {
            out.push(*cond);
            out.push(*t);
            out.push(*f);
        }
        SsaOp::IAdd(a, b)
        | SsaOp::ISub(a, b)
        | SsaOp::IMul(a, b)
        | SsaOp::UMulHi(a, b)
        | SsaOp::SMulHi(a, b)
        | SsaOp::BitAnd(a, b)
        | SsaOp::BitOr(a, b)
        | SsaOp::BitXor(a, b)
        | SsaOp::Shl(a, b)
        | SsaOp::LShr(a, b)
        | SsaOp::AShr(a, b)
        | SsaOp::IntCmp { a, b, .. }
        | SsaOp::BoolAnd(a, b)
        | SsaOp::BoolOr(a, b)
        | SsaOp::BoolXor(a, b)
        | SsaOp::FAdd(a, b)
        | SsaOp::FSub(a, b)
        | SsaOp::FMul(a, b)
        | SsaOp::FDiv(a, b)
        | SsaOp::FSet { a, b, .. }
        | SsaOp::Glsl2(_, a, b)
        | SsaOp::HAdd2 { a, b }
        | SsaOp::HMul2 { a, b }
        | SsaOp::StoreSsboWord { word_idx: a, val: b, .. }
        | SsaOp::AtomicSsboWord { word_idx: a, data: b, .. }
        | SsaOp::StoreSharedWord { word_idx: a, val: b }
        | SsaOp::AtomicSharedWord { word_idx: a, data: b, .. }
        | SsaOp::StoreLocalWord { word_idx: a, val: b }
        | SsaOp::SubgroupShuffle { val: a, lane_or_delta: b, .. } => {
            out.push(*a);
            out.push(*b);
        }
        SsaOp::HFma2 { a, b, c } => {
            out.push(*a);
            out.push(*b);
            out.push(*c);
        }
        SsaOp::AtomicSharedCas { word_idx: a, comparator: b, value: c } => {
            out.push(*a);
            out.push(*b);
            out.push(*c);
        }
        SsaOp::CoopHmma { a, a_len, b, b_len, c, .. } => {
            out.extend_from_slice(&a[..*a_len]);
            out.extend_from_slice(&b[..*b_len]);
            out.extend_from_slice(c);
        }
    }
}
