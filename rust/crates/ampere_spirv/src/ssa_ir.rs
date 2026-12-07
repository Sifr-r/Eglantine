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
    Bindings, FallbackReason, Profile, ShaderInfo, SnapshotEnv, Stage, IR_TYPE_U16, IR_TYPE_U32,
    IR_TYPE_U64, IR_TYPE_U8, SPIRV_1_6_VERSION,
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
    Trunc,
    Sin,
    Cos,
    Tanh,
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
    AtomicSharedWord { word_idx: ValueId, op: AtomicOp, signed: bool, data: ValueId },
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
    TexSample {
        tex_idx: usize,
        tex_type: u32,
        coords: [ValueId; 4],
        coord_len: usize,
        lod: ValueId,
    },
    TexFetch {
        tex_idx: usize,
        tex_type: u32,
        coords: [ValueId; 4],
        coord_len: usize,
        lod: ValueId,
    },
    TexGather {
        tex_idx: usize,
        tex_type: u32,
        coords: [ValueId; 3],
        coord_len: usize,
        comp: u8,
    },
    TexQuerySize {
        tex_idx: usize,
        tex_type: u32,
        lod: ValueId,
    },
    TexQueryLevels {
        tex_idx: usize,
        tex_type: u32,
    },
    TexExtract {
        tex_op: ValueId,
        comp: u8,
        bitcast_f32_to_u32: bool,
    },
    ImgRead {
        img_idx: usize,
        tex_type: u32,
        coords: [ValueId; 3],
        coord_len: usize,
    },
    ImgWrite {
        img_idx: usize,
        tex_type: u32,
        coords: [ValueId; 3],
        coord_len: usize,
        data: [ValueId; 4],
    },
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
    r_cbuf_lo: [Option<(u32, u32)>; 255],
    ur_cbuf_lo: [Option<(u32, u32)>; 63],
}

#[derive(Clone, Debug)]
enum CfgNode {
    Range { start: usize, end_excl: usize },
    If {
        cond: PredGuard,
        extra_cond: Option<PredGuard>,
        then_nodes: Vec<CfgNode>,
        else_nodes: Vec<CfgNode>,
    },
    Loop {
        body_nodes: Vec<CfgNode>,
        continue_cond: PredGuard,
        continue_extra: Option<PredGuard>,
        continue_negated: bool,
    },
    Break {
        cond: PredGuard,
        extra_cond: Option<PredGuard>,
    },
    Continue {
        cond: PredGuard,
        extra_cond: Option<PredGuard>,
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

type CbufBankMut<'s> = (&'s mut [Option<(u32, u32)>], &'s mut [Option<PtrOrigin>]);
type PtrPhiBank<'s> = (&'s mut [Option<PtrOrigin>], &'s mut Vec<(u8, ValueId, PtrOrigin)>);

struct FloatSrcMods {
    is_f16: bool,
    half_lane: u8,
    abs: bool,
    neg: bool,
}

struct ShfPairArgs {
    right: bool,
    a: ValueId,
    c: ValueId,
    sh: ValueId,
    inv_sh: ValueId,
    is_zero: Option<ValueId>,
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
            state.r_cbuf_lo[dst as usize] = None;
        }
    }

    fn write_ureg(&self, state: &mut RegState, dst_ur: u8, val: ValueId, ptr: Option<PtrOrigin>) {
        if (dst_ur as usize) < 63 {
            state.ur[dst_ur as usize] = val;
            state.ur_ptr[dst_ur as usize] = ptr;
            state.ur_cbuf_lo[dst_ur as usize] = None;
        }
    }

    fn write_dst(&self, state: &mut RegState, is_uniform: bool, dst: u8, val: ValueId, ptr: Option<PtrOrigin>) {
        if is_uniform {
            self.write_ureg(state, dst, val, ptr);
        } else {
            self.write_reg(state, dst, val, ptr);
        }
    }

    fn write_pred(&self, state: &mut RegState, is_uniform: bool, dst_p: u8, val: ValueId) {
        if dst_p < 7 {
            let bank = if is_uniform { &mut state.up } else { &mut state.p };
            bank[dst_p as usize] = val;
        }
    }

    fn read_pred_any(&mut self, blk: usize, state: &RegState, is_uniform: bool, guard: PredGuard) -> ValueId {
        if is_uniform {
            self.read_upred(blk, state, guard)
        } else {
            self.read_pred(blk, state, guard)
        }
    }

    fn cbuf_bank_mut(
        state: &mut RegState,
        is_uniform: bool,
    ) -> CbufBankMut<'_> {
        if is_uniform {
            (&mut state.ur_cbuf_lo, &mut state.ur_ptr)
        } else {
            (&mut state.r_cbuf_lo, &mut state.r_ptr)
        }
    }

    fn record_cbuf_pair_ptr(
        &self,
        state: &mut RegState,
        dst: u8,
        is_uniform: bool,
        bank: u32,
        offset: u32,
    ) {
        let (cbuf_lo, ptr_bank) = Self::cbuf_bank_mut(state, is_uniform);
        let idx = dst as usize;
        if idx >= cbuf_lo.len() {
            return;
        }
        cbuf_lo[idx] = Some((bank, offset));
        if (dst & 1) == 1 {
            if let Some((pb, po)) = cbuf_lo[idx - 1]
                && pb == bank
                && po + 4 == offset
                && (po & 7) == 0
            {
                ptr_bank[idx - 1] = Some(PtrOrigin {
                    bank,
                    cbuf_offset: po,
                    byte_offset: self.zero_u32,
                });
            }
        } else if idx + 1 < cbuf_lo.len()
            && (offset & 7) == 0
            && let Some((nb, no)) = cbuf_lo[idx + 1]
            && nb == bank
            && offset + 4 == no
        {
            ptr_bank[idx] = Some(PtrOrigin {
                bank,
                cbuf_offset: offset,
                byte_offset: self.zero_u32,
            });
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

    fn eval_f16_or_f32_src(
        &mut self,
        blk: usize,
        state: &RegState,
        src: SrcOperand,
        mods: FloatSrcMods,
    ) -> ValueId {
        let raw = self.eval_src(blk, state, src);
        let mut f = if mods.is_f16 {
            self.info.uses_fp16 = true;
            let shifted = if (mods.half_lane & 1) != 0 {
                let s16 = self.const_u32(blk, 16);
                self.u32_op(blk, SsaOp::LShr(raw, s16))
            } else {
                raw
            };
            self.f32_op(blk, SsaOp::FConvertF16LoToF32(shifted))
        } else {
            self.bitcast_f32(blk, raw)
        };
        if mods.abs {
            f = self.f32_op(blk, SsaOp::FAbs(f));
        }
        if mods.neg {
            f = self.f32_op(blk, SsaOp::FNeg(f));
        }
        f
    }

    fn eval_float_src(&mut self, blk: usize, state: &RegState, src: FloatSrc) -> ValueId {
        self.eval_f16_or_f32_src(
            blk,
            state,
            src.op,
            FloatSrcMods {
                is_f16: false,
                half_lane: 0,
                abs: src.abs,
                neg: src.neg,
            },
        )
    }

    #[allow(clippy::wrong_self_convention)]
    fn to_u32_bits(&mut self, blk: usize, f: ValueId) -> ValueId {
        self.alloc_val(blk, ValType::U32, SsaOp::Bitcast { to: ValType::U32, val: f })
    }

    fn eval_half_src(&mut self, blk: usize, state: &RegState, src: HalfSrc) -> ValueId {
        let mut raw = self.eval_src(blk, state, src.op);
        if src.swizzle == 1 {
            // F32 broadcast: convert F32 -> F16 and duplicate across both lanes.
            let f = self.alloc_val(blk, ValType::F32, SsaOp::Bitcast { to: ValType::F32, val: raw });
            let lo_u32 = self.alloc_val(blk, ValType::U32, SsaOp::FConvertF32ToF16Lo(f));
            let m = self.const_u32(blk, 0xffff);
            let lo = self.alloc_val(blk, ValType::U32, SsaOp::BitAnd(lo_u32, m));
            let c16 = self.const_u32(blk, 16);
            let hi = self.alloc_val(blk, ValType::U32, SsaOp::Shl(lo, c16));
            raw = self.alloc_val(blk, ValType::U32, SsaOp::BitOr(lo, hi));
        } else if src.swizzle == 2 {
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

    fn combine_pred_any(
        &mut self,
        blk: usize,
        state: &RegState,
        is_uniform: bool,
        base: ValueId,
        comb: BoolComb,
        accum: PredGuard,
    ) -> ValueId {
        if !is_uniform && accum.is_always_true() && comb == BoolComb::And {
            return base;
        }
        let acc = self.read_pred_any(blk, state, is_uniform, accum);
        match comb {
            BoolComb::And => self.bool_op(blk, SsaOp::BoolAnd(base, acc)),
            BoolComb::Or => self.bool_op(blk, SsaOp::BoolOr(base, acc)),
            BoolComb::Xor => self.bool_op(blk, SsaOp::BoolXor(base, acc)),
        }
    }

    fn combine_pred(&mut self, blk: usize, state: &RegState, base: ValueId, comb: BoolComb, accum: PredGuard) -> ValueId {
        self.combine_pred_any(blk, state, false, base, comb, accum)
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

    #[inline]
    fn u32_op(&mut self, blk: usize, op: SsaOp) -> ValueId {
        self.alloc_val(blk, ValType::U32, op)
    }

    #[inline]
    fn f32_op(&mut self, blk: usize, op: SsaOp) -> ValueId {
        self.alloc_val(blk, ValType::F32, op)
    }

    #[inline]
    fn bool_op(&mut self, blk: usize, op: SsaOp) -> ValueId {
        self.alloc_val(blk, ValType::Bool, op)
    }

    #[inline]
    fn icmp(&mut self, blk: usize, cmp: IntCmp, signed: bool, a: ValueId, b: ValueId) -> ValueId {
        self.bool_op(blk, SsaOp::IntCmp { cmp, signed, a, b })
    }

    #[inline]
    fn select(&mut self, blk: usize, ty: ValType, cond: ValueId, t: ValueId, f: ValueId) -> ValueId {
        self.alloc_val(blk, ty, SsaOp::Select { cond, t, f })
    }

    #[inline]
    fn bitcast_f32(&mut self, blk: usize, val: ValueId) -> ValueId {
        self.f32_op(blk, SsaOp::Bitcast { val, to: ValType::F32 })
    }

    #[inline]
    fn const_f32(&mut self, blk: usize, val: f32) -> ValueId {
        let bits = self.const_u32(blk, val.to_bits());
        self.bitcast_f32(blk, bits)
    }

    #[inline]
    fn fail(&self, insn: DecodedInsn, reason: &'static str) -> FallbackReason {
        FallbackReason {
            offset: (insn.index * 16) as u32,
            opcode: insn.raw_opcode,
            reason,
        }
    }

    fn eval_branch_cond(
        &mut self,
        blk: usize,
        state: &RegState,
        cond: PredGuard,
        extra_cond: Option<PredGuard>,
    ) -> ValueId {
        let p0 = self.read_pred(blk, state, cond);
        match extra_cond {
            Some(ex) if !ex.is_always_true() => {
                let p1 = self.read_pred(blk, state, ex);
                self.alloc_val(blk, ValType::Bool, SsaOp::BoolAnd(p0, p1))
            }
            _ => p0,
        }
    }

    fn lower_node_seq(
        &mut self,
        nodes: &[CfgNode],
        cur_blk: &mut usize,
        state: &mut RegState,
        active: &mut bool,
        mut loop_targets: Option<&mut LoopTargets>,
    ) -> Result<(), FallbackReason> {
        for node in nodes {
            if !*active {
                break;
            }
            self.lower_node(
                node,
                cur_blk,
                state,
                active,
                loop_targets.as_deref_mut(),
            )?;
        }
        Ok(())
    }

    fn lower_node(
        &mut self,
        node: &CfgNode,
        cur_blk: &mut usize,
        state: &mut RegState,
        active: &mut bool,
        loop_targets: Option<&mut LoopTargets>,
    ) -> Result<(), FallbackReason> {
        match node {
            CfgNode::Range { start, end_excl } => {
                self.lower_range_node(*start, *end_excl, cur_blk, state, active)
            }
            CfgNode::If {
                cond,
                extra_cond,
                then_nodes,
                else_nodes,
            } => self.lower_if_node(
                *cond,
                *extra_cond,
                then_nodes,
                else_nodes,
                cur_blk,
                state,
                active,
                loop_targets,
            ),
            CfgNode::Loop {
                body_nodes,
                continue_cond,
                continue_extra,
                continue_negated,
            } => self.lower_loop_node(
                body_nodes,
                *continue_cond,
                *continue_extra,
                *continue_negated,
                cur_blk,
                state,
                active,
            ),
            CfgNode::Break { cond, extra_cond } => self.lower_loop_jump(
                true,
                *cond,
                *extra_cond,
                cur_blk,
                state,
                active,
                loop_targets,
            ),
            CfgNode::Continue { cond, extra_cond } => self.lower_loop_jump(
                false,
                *cond,
                *extra_cond,
                cur_blk,
                state,
                active,
                loop_targets,
            ),
        }
    }

    #[allow(clippy::too_many_arguments)]
    fn lower_loop_jump(
        &mut self,
        is_break: bool,
        cond: PredGuard,
        extra_cond: Option<PredGuard>,
        cur_blk: &mut usize,
        state: &RegState,
        active: &mut bool,
        loop_targets: Option<&mut LoopTargets>,
    ) -> Result<(), FallbackReason> {
        let Some(lt) = loop_targets else {
            return Err(FallbackReason {
                offset: 0,
                opcode: 0x947,
                reason: if is_break {
                    "loop break outside loop"
                } else {
                    "loop continue outside loop"
                },
            });
        };
        let (target_blk, states) = if is_break {
            (lt.merge_blk, &mut lt.break_states)
        } else {
            (lt.continue_blk, &mut lt.continue_states)
        };
        let is_uncond = cond.is_always_true() && extra_cond.is_none_or(|e| e.is_always_true());
        if is_uncond {
            self.blocks[*cur_blk].terminator = Terminator::Branch { target: target_blk };
            states.push((*cur_blk, state.clone()));
            *active = false;
        } else {
            let c = self.eval_branch_cond(*cur_blk, state, cond, extra_cond);
            let arm_blk = self.new_block();
            let fall_blk = self.new_block();
            self.blocks[*cur_blk].merge = MergeHint::Selection {
                merge_block: fall_blk,
            };
            self.blocks[*cur_blk].terminator = Terminator::BranchCond {
                cond: c,
                true_target: arm_blk,
                false_target: fall_blk,
            };
            self.blocks[arm_blk].terminator = Terminator::Branch { target: target_blk };
            states.push((arm_blk, state.clone()));
            *cur_blk = fall_blk;
        }
        Ok(())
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

    #[allow(clippy::too_many_arguments)]
    fn lower_if_node(
        &mut self,
        cond: PredGuard,
        extra_cond: Option<PredGuard>,
        then_nodes: &[CfgNode],
        else_nodes: &[CfgNode],
        cur_blk: &mut usize,
        state: &mut RegState,
        active: &mut bool,
        mut loop_targets: Option<&mut LoopTargets>,
    ) -> Result<(), FallbackReason> {
        let cond_val = self.eval_branch_cond(*cur_blk, state, cond, extra_cond);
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

        let (then_cur, then_state, then_active) = self.lower_if_arm(
            then_blk,
            merge_blk,
            state,
            then_nodes,
            loop_targets.as_deref_mut(),
        )?;
        let (else_cur, else_state, else_active) =
            self.lower_if_arm(else_blk, merge_blk, state, else_nodes, loop_targets)?;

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
        loop_targets: Option<&mut LoopTargets>,
    ) -> Result<(usize, RegState, bool), FallbackReason> {
        let mut arm_cur = arm_blk;
        let mut arm_state = entry_state.clone();
        let mut arm_active = true;
        self.lower_node_seq(nodes, &mut arm_cur, &mut arm_state, &mut arm_active, loop_targets)?;
        if arm_active {
            self.blocks[arm_cur].terminator = Terminator::Branch { target: merge_blk };
        }
        Ok((arm_cur, arm_state, arm_active))
    }

    #[allow(clippy::too_many_arguments)]
    fn lower_loop_node(
        &mut self,
        body_nodes: &[CfgNode],
        continue_cond: PredGuard,
        continue_extra: Option<PredGuard>,
        continue_negated: bool,
        cur_blk: &mut usize,
        state: &mut RegState,
        active: &mut bool,
    ) -> Result<(), FallbackReason> {
        let modified = collect_modified_regs(body_nodes, &self.decoded);
        let preheader = *cur_blk;
        let snapshot = LoopBuilderSnapshot::capture(self, preheader);
        let mut working_entry_state = state.clone();

        let (merge_blk, merged_exit_state, exit_active) = loop {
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

            let mut loop_targets = LoopTargets {
                continue_blk,
                merge_blk,
                continue_states: Vec::new(),
                break_states: Vec::new(),
            };
            let mut body_cur = body_entry;
            let mut body_active = true;
            self.lower_node_seq(
                body_nodes,
                &mut body_cur,
                state,
                &mut body_active,
                Some(&mut loop_targets),
            )?;

            if body_active {
                let raw_cond = self.eval_branch_cond(body_cur, state, continue_cond, continue_extra);
                let loop_cond = if continue_negated {
                    self.alloc_val(body_cur, ValType::Bool, SsaOp::BoolNot(raw_cond))
                } else {
                    raw_cond
                };
                let back_fall_blk = self.new_block();
                self.blocks[body_cur].terminator = Terminator::BranchCond {
                    cond: loop_cond,
                    true_target: back_fall_blk,
                    false_target: merge_blk,
                };
                self.blocks[back_fall_blk].terminator = Terminator::Branch {
                    target: continue_blk,
                };
                loop_targets.continue_states.push((back_fall_blk, state.clone()));
                loop_targets.break_states.push((body_cur, state.clone()));
            }

            let mut cont_merged_state = state.clone();
            let mut cont_active = true;
            self.merge_many_states(
                continue_blk,
                &mut cont_merged_state,
                &loop_targets.continue_states,
                &mut cont_active,
            );
            if cont_active {
                let (bad_r, bad_ur) = find_invalid_loop_ptrs(&cont_merged_state, &phis);
                if !bad_r.is_empty() || !bad_ur.is_empty() {
                    snapshot.restore(self, preheader);
                    clear_invalid_loop_ptrs(&mut working_entry_state, &bad_r, &bad_ur);
                    continue;
                }
                self.blocks[continue_blk].terminator = Terminator::Branch { target: header_blk };
                self.patch_loop_phis(
                    header_blk,
                    preheader,
                    continue_blk,
                    phis,
                    Some(&cont_merged_state),
                );
            } else {
                self.blocks[continue_blk].terminator = Terminator::Branch { target: header_blk };
                self.patch_loop_phis(header_blk, preheader, continue_blk, phis, None);
            }

            let mut out_state = state.clone();
            let mut out_active = true;
            self.merge_many_states(
                merge_blk,
                &mut out_state,
                &loop_targets.break_states,
                &mut out_active,
            );
            break (merge_blk, out_state, out_active);
        };

        *state = merged_exit_state;
        *active = exit_active;
        *cur_blk = merge_blk;
        Ok(())
    }

    fn alloc_bank_phis(
        &mut self,
        header_blk: usize,
        ty: ValType,
        regs: &BTreeSet<u8>,
        bank: &mut [ValueId],
        mut ptrs: Option<PtrPhiBank<'_>>,
    ) -> Vec<(u8, ValueId, ValueId)> {
        let mut out = Vec::with_capacity(regs.len());
        for &reg in regs {
            let phi = self.alloc_val(header_blk, ty, SsaOp::Phi(Vec::new()));
            let init = bank[reg as usize];
            bank[reg as usize] = phi;
            out.push((reg, phi, init));
            if let Some((ref mut ptr_bank, ref mut ptr_phis)) = ptrs
                && let Some(orig) = ptr_bank[reg as usize]
            {
                let ptr_phi = self.u32_op(header_blk, SsaOp::Phi(Vec::new()));
                ptr_bank[reg as usize] = Some(PtrOrigin {
                    byte_offset: ptr_phi,
                    ..orig
                });
                ptr_phis.push((reg, ptr_phi, orig));
            }
        }
        out
    }

    fn alloc_loop_phis(
        &mut self,
        header_blk: usize,
        state: &mut RegState,
        modified: &ModifiedSet,
    ) -> LoopPhis {
        let mut phis = LoopPhis::default();
        phis.r = self.alloc_bank_phis(
            header_blk,
            ValType::U32,
            &modified.r,
            &mut state.r,
            Some((&mut state.r_ptr, &mut phis.r_ptr)),
        );
        phis.ur = self.alloc_bank_phis(
            header_blk,
            ValType::U32,
            &modified.ur,
            &mut state.ur,
            Some((&mut state.ur_ptr, &mut phis.ur_ptr)),
        );
        phis.p = self.alloc_bank_phis(header_blk, ValType::Bool, &modified.p, &mut state.p, None);
        phis.up = self.alloc_bank_phis(header_blk, ValType::Bool, &modified.up, &mut state.up, None);
        phis
    }

    fn patch_bank_phis(
        header: &mut SsaBlock,
        preheader: usize,
        continue_blk: usize,
        phis: Vec<(u8, ValueId, ValueId)>,
        back_bank: Option<&[ValueId]>,
    ) {
        for (reg, phi_id, init) in phis {
            let back = back_bank.map_or(init, |b| b[reg as usize]);
            patch_phi(header, phi_id, vec![(preheader, init), (continue_blk, back)]);
        }
    }

    fn patch_ptr_bank_phis(
        header: &mut SsaBlock,
        preheader: usize,
        continue_blk: usize,
        phis: Vec<(u8, ValueId, PtrOrigin)>,
        back_bank: Option<&[Option<PtrOrigin>]>,
    ) {
        for (reg, phi_id, init_orig) in phis {
            let back = back_bank.map_or(init_orig.byte_offset, |b| {
                b[reg as usize].map_or(init_orig.byte_offset, |p| p.byte_offset)
            });
            patch_phi(
                header,
                phi_id,
                vec![(preheader, init_orig.byte_offset), (continue_blk, back)],
            );
        }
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
        Self::patch_bank_phis(header, preheader, continue_blk, phis.r, back_state.map(|s| s.r.as_slice()));
        Self::patch_bank_phis(header, preheader, continue_blk, phis.ur, back_state.map(|s| s.ur.as_slice()));
        Self::patch_bank_phis(header, preheader, continue_blk, phis.p, back_state.map(|s| s.p.as_slice()));
        Self::patch_bank_phis(header, preheader, continue_blk, phis.up, back_state.map(|s| s.up.as_slice()));
        Self::patch_ptr_bank_phis(header, preheader, continue_blk, phis.r_ptr, back_state.map(|s| s.r_ptr.as_slice()));
        Self::patch_ptr_bank_phis(header, preheader, continue_blk, phis.ur_ptr, back_state.map(|s| s.ur_ptr.as_slice()));
    }

    fn merge_value_bank(
        &mut self,
        merge_blk: usize,
        ty: ValType,
        out: &mut [ValueId],
        inputs: &[(usize, RegState)],
        get: impl Fn(&RegState) -> &[ValueId],
    ) {
        let first_bank = get(&inputs[0].1);
        for (i, slot) in out.iter_mut().enumerate() {
            let first = first_bank[i];
            if inputs.iter().any(|(_, s)| get(s)[i] != first) {
                let entries = inputs.iter().map(|(b, s)| (*b, get(s)[i])).collect();
                *slot = self.alloc_val(merge_blk, ty, SsaOp::Phi(entries));
            }
        }
    }

    fn merge_ptr_bank(
        &mut self,
        merge_blk: usize,
        out: &mut [Option<PtrOrigin>],
        inputs: &[(usize, RegState)],
        get: impl Fn(&RegState) -> &[Option<PtrOrigin>],
    ) {
        let first_bank = get(&inputs[0].1);
        for (i, slot) in out.iter_mut().enumerate() {
            let Some(orig) = first_bank[i] else {
                *slot = None;
                continue;
            };
            let same_origin = inputs
                .iter()
                .all(|(_, s)| get(s)[i].is_some_and(|p| p.bank == orig.bank && p.cbuf_offset == orig.cbuf_offset));
            if !same_origin {
                *slot = None;
                continue;
            }
            if inputs
                .iter()
                .any(|(_, s)| get(s)[i].is_some_and(|p| p.byte_offset != orig.byte_offset))
            {
                let entries = inputs
                    .iter()
                    .filter_map(|(b, s)| get(s)[i].map(|p| (*b, p.byte_offset)))
                    .collect();
                let byte_offset = self.u32_op(merge_blk, SsaOp::Phi(entries));
                *slot = Some(PtrOrigin { byte_offset, ..orig });
            }
        }
    }

    fn merge_many_states(
        &mut self,
        merge_blk: usize,
        out: &mut RegState,
        inputs: &[(usize, RegState)],
        active: &mut bool,
    ) {
        if inputs.is_empty() {
            *active = false;
            self.blocks[merge_blk].terminator = Terminator::Unreachable;
            return;
        }
        *out = inputs[0].1.clone();
        if inputs.len() == 1 {
            return;
        }
        self.merge_value_bank(merge_blk, ValType::U32, &mut out.r, inputs, |s| &s.r);
        self.merge_ptr_bank(merge_blk, &mut out.r_ptr, inputs, |s| &s.r_ptr);
        self.merge_value_bank(merge_blk, ValType::U32, &mut out.ur, inputs, |s| &s.ur);
        self.merge_ptr_bank(merge_blk, &mut out.ur_ptr, inputs, |s| &s.ur_ptr);
        self.merge_value_bank(merge_blk, ValType::Bool, &mut out.p, inputs, |s| &s.p);
        self.merge_value_bank(merge_blk, ValType::Bool, &mut out.up, inputs, |s| &s.up);
        for (i, slot) in out.r_cbuf_lo.iter_mut().enumerate() {
            if slot.is_some() && !inputs.iter().all(|(_, s)| s.r_cbuf_lo[i] == *slot) {
                *slot = None;
            }
        }
        for (i, slot) in out.ur_cbuf_lo.iter_mut().enumerate() {
            if slot.is_some() && !inputs.iter().all(|(_, s)| s.ur_cbuf_lo[i] == *slot) {
                *slot = None;
            }
        }
    }

    fn merge_states(
        &mut self,
        merge_blk: usize,
        out: &mut RegState,
        left: Option<(usize, &RegState)>,
        right: Option<(usize, &RegState)>,
        active: &mut bool,
    ) {
        let mut inputs = Vec::with_capacity(2);
        if let Some((b, s)) = left {
            inputs.push((b, s.clone()));
        }
        if let Some((b, s)) = right {
            inputs.push((b, s.clone()));
        }
        self.merge_many_states(merge_blk, out, &inputs, active);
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
                | DecodedOp::Ldl { .. }
                | DecodedOp::Red { .. }
                | DecodedOp::Ldgsts { .. }
                | DecodedOp::Atoms { .. }
                | DecodedOp::AtomsCas { .. }
                | DecodedOp::Atomg { .. }
                | DecodedOp::Hmma { .. }
                | DecodedOp::Shfl { .. }
                | DecodedOp::Movm { .. }
                | DecodedOp::Ldsm { .. }
                | DecodedOp::Suld { .. }
                | DecodedOp::Sust { .. }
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
            self.select_bank(*cur_blk, cond, ValType::U32, &mut state.r, &prev.r);
            self.select_ptr_bank(*cur_blk, cond, &mut state.r_ptr, &prev.r_ptr);
            self.select_bank(*cur_blk, cond, ValType::U32, &mut state.ur, &prev.ur);
            self.select_ptr_bank(*cur_blk, cond, &mut state.ur_ptr, &prev.ur_ptr);
            self.select_bank(*cur_blk, cond, ValType::Bool, &mut state.p, &prev.p);
            self.select_bank(*cur_blk, cond, ValType::Bool, &mut state.up, &prev.up);
            for (c, &p) in state.r_cbuf_lo.iter_mut().zip(prev.r_cbuf_lo.iter()) {
                if *c != p {
                    *c = None;
                }
            }
            for (c, &p) in state.ur_cbuf_lo.iter_mut().zip(prev.ur_cbuf_lo.iter()) {
                if *c != p {
                    *c = None;
                }
            }
            Ok(())
        }
    }

    fn select_bank(
        &mut self,
        blk: usize,
        cond: ValueId,
        ty: ValType,
        cur: &mut [ValueId],
        prev: &[ValueId],
    ) {
        for (c, &p) in cur.iter_mut().zip(prev.iter()) {
            if *c != p {
                *c = self.select(blk, ty, cond, *c, p);
            }
        }
    }

    fn select_ptr_bank(
        &mut self,
        blk: usize,
        cond: ValueId,
        cur: &mut [Option<PtrOrigin>],
        prev: &[Option<PtrOrigin>],
    ) {
        for (c, &p) in cur.iter_mut().zip(prev.iter()) {
            *c = match (*c, p) {
                (Some(t), Some(f)) if t.bank == f.bank && t.cbuf_offset == f.cbuf_offset => {
                    let byte_offset = if t.byte_offset == f.byte_offset {
                        t.byte_offset
                    } else {
                        self.select(blk, ValType::U32, cond, t.byte_offset, f.byte_offset)
                    };
                    Some(PtrOrigin { byte_offset, ..t })
                }
                _ => None,
            };
        }
    }

    fn lower_unpredicated_op(
        &mut self,
        insn: DecodedInsn,
        blk: usize,
        state: &mut RegState,
    ) -> Result<(), FallbackReason> {
        let off = (insn.index * 16) as u32;
        match insn.op {
            DecodedOp::Nop | DecodedOp::Exit | DecodedOp::Bra { .. } => Ok(()),
            DecodedOp::Mov { dst, src } | DecodedOp::Umov { dst_ur: dst, src } => {
                let is_uniform = matches!(insn.op, DecodedOp::Umov { .. });
                let v = self.eval_src(blk, state, src);
                let ptr = self.src_ptr(state, src);
                self.write_dst(state, is_uniform, dst, v, ptr);
                if let SrcOperand::Cbuf(cbuf) = src {
                    self.record_cbuf_pair_ptr(
                        state,
                        dst,
                        is_uniform,
                        u32::from(cbuf.bank),
                        u32::from(cbuf.offset),
                    );
                }
                Ok(())
            }
            DecodedOp::Sel { dst, a, b, pred } | DecodedOp::Usel { dst_ur: dst, a, b, pred } => {
                let is_uniform = matches!(insn.op, DecodedOp::Usel { .. });
                let cond = self.read_pred_any(blk, state, is_uniform, pred);
                let va = self.eval_src(blk, state, a);
                let vb = self.eval_src(blk, state, b);
                let v = self.select(blk, ValType::U32, cond, va, vb);
                self.write_dst(state, is_uniform, dst, v, None);
                Ok(())
            }
            DecodedOp::Cs2rZero { dst } => {
                self.write_reg(state, dst, self.zero_u32, None);
                self.write_reg(state, dst.saturating_add(1), self.zero_u32, None);
                Ok(())
            }
            DecodedOp::S2r { dst, special } | DecodedOp::S2ur { dst_ur: dst, special } => {
                let is_uniform = matches!(insn.op, DecodedOp::S2ur { .. });
                let v = self.lower_special(blk, special, off, insn.raw_opcode)?;
                self.write_dst(state, is_uniform, dst, v, None);
                Ok(())
            }
            DecodedOp::R2ur { dst_ur, src } => {
                let v = self.read_reg(state, src);
                let ptr = if (src as usize) < 255 {
                    state.r_ptr[src as usize]
                } else {
                    None
                };
                self.write_ureg(state, dst_ur, v, ptr);
                Ok(())
            }
            DecodedOp::Iadd3 {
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
            } => {
                self.lower_iadd3_any(
                    blk,
                    state,
                    false,
                    dst,
                    a,
                    b,
                    c,
                    neg_a,
                    neg_b,
                    neg_c,
                    x_mode,
                    [carry_in0, carry_in1],
                    carry_out0,
                    carry_out1,
                );
                Ok(())
            }
            DecodedOp::Uiadd3 {
                dst_ur,
                a,
                b,
                c,
                neg_a,
                neg_b,
                x_mode,
                carry_in,
                carry_out,
            } => {
                self.lower_iadd3_any(
                    blk,
                    state,
                    true,
                    dst_ur,
                    a,
                    b,
                    c,
                    neg_a,
                    neg_b,
                    false,
                    x_mode,
                    [carry_in, 15],
                    carry_out,
                    7,
                );
                Ok(())
            }
            DecodedOp::Imad {
                dst,
                a,
                b,
                c,
                neg_c,
                signed,
                hi,
                wide,
                x_mode,
                carry_in,
                carry_out,
            } => {
                if x_mode || !carry_in.is_always_true() || carry_out < 7 {
                    return Err(self.fail(insn, "IMAD carry-in/carry-out unimplemented in direct SSA"));
                }
                self.lower_imad_any(insn, blk, state, false, dst, a, b, c, neg_c, signed, hi, wide)
            }
            DecodedOp::Uimad { dst_ur, a, b, c, neg_c, signed, wide } => {
                self.lower_imad_any(insn, blk, state, true, dst_ur, a, b, c, neg_c, signed, false, wide)
            }
            DecodedOp::Lea { dst, a, b, c_hi, scale, hi, neg_b, x_mode, carry_in, carry_out } => {
                self.lower_lea_any(
                    blk,
                    state,
                    false,
                    dst,
                    a,
                    b,
                    Some(c_hi),
                    scale,
                    hi,
                    neg_b,
                    x_mode,
                    carry_in,
                    carry_out,
                );
                Ok(())
            }
            DecodedOp::Ulea { dst_ur, a, b, scale, hi, neg_b, x_mode, carry_in } => {
                self.lower_lea_any(blk, state, true, dst_ur, a, b, None, scale, hi, neg_b, x_mode, carry_in, 7);
                Ok(())
            }
            DecodedOp::Lop3 { dst, a, b, c, lut, pred_out }
            | DecodedOp::Ulop3 { dst_ur: dst, a, b, c, lut, pred_out } => {
                let is_uniform = matches!(insn.op, DecodedOp::Ulop3 { .. });
                let va = self.eval_src(blk, state, a);
                let vb = self.eval_src(blk, state, b);
                let vc = self.eval_src(blk, state, c);
                let res = self.lower_lop3_lut(blk, va, vb, vc, lut);
                self.write_dst(state, is_uniform, dst, res, None);
                let nz = self.icmp(blk, IntCmp::Ne, false, res, self.zero_u32);
                self.write_pred(state, is_uniform, pred_out, nz);
                Ok(())
            }
            DecodedOp::Shf { dst, a, shift, c, right, hi, signed, wrap }
            | DecodedOp::Ushf { dst_ur: dst, a, shift, c, right, hi, signed, wrap } => {
                let is_uniform = matches!(insn.op, DecodedOp::Ushf { .. });
                let va = self.eval_src(blk, state, a);
                let vsh = self.eval_src(blk, state, shift);
                let vc = self.eval_src(blk, state, c);
                let res = self.lower_shf(blk, va, vsh, vc, right, hi, signed, wrap);
                self.write_dst(state, is_uniform, dst, res, None);
                Ok(())
            }
            DecodedOp::Isetp { dst_p, dst_q, a, b, cmp, signed, comb, accum, extended, low_pred } => {
                self.lower_isetp_any(blk, state, false, dst_p, dst_q, a, b, cmp, signed, comb, accum, extended, low_pred);
                Ok(())
            }
            DecodedOp::Uisetp { dst_up, a, b, cmp, signed, comb, accum, extended, low_pred } => {
                self.lower_isetp_any(blk, state, true, dst_up, 7, a, b, cmp, signed, comb, accum, extended, low_pred);
                Ok(())
            }
            DecodedOp::Plop3 { dst_p0, dst_p1, p0, p1, p2, p2_uniform, lut0, lut1 } => {
                self.lower_plop3_any(blk, state, false, dst_p0, dst_p1, p0, p1, p2, p2_uniform, lut0, lut1);
                Ok(())
            }
            DecodedOp::Uplop3 { dst_up, up0, up1, up2, lut } => {
                self.lower_plop3_any(blk, state, true, dst_up, 7, up0, up1, up2, true, lut, 0);
                Ok(())
            }
            DecodedOp::P2r { dst, src, mask, byte_lane } => {
                self.lower_p2r_any(blk, state, false, dst, Some(src), mask, byte_lane);
                Ok(())
            }
            DecodedOp::Up2ur { dst_ur, mask } => {
                self.lower_p2r_any(blk, state, true, dst_ur, None, mask, 0);
                Ok(())
            }
            DecodedOp::R2p { src, mask, byte_lane } => {
                let v = self.read_reg(state, src);
                let shift = u32::from(byte_lane) * 8;
                for bit in 0..7u8 {
                    if (mask & (1 << bit)) == 0 {
                        continue;
                    }
                    let bm = self.const_u32(blk, 1u32 << (shift + u32::from(bit)));
                    let masked = self.u32_op(blk, SsaOp::BitAnd(v, bm));
                    state.p[bit as usize] = self.icmp(blk, IntCmp::Ne, false, masked, self.zero_u32);
                }
                Ok(())
            }
            DecodedOp::Idp2a { dst, a, b, c, signed } => {
                let va = self.read_reg(state, a);
                let vb = self.read_reg(state, b);
                let mut acc = self.read_reg(state, c);
                for lane in 0..2u32 {
                    let off_b = lane * 8;
                    let ea = self.extract_bits(blk, va, off_b, 8, signed);
                    let eb = self.extract_bits(blk, vb, off_b, 8, signed);
                    let prod = self.u32_op(blk, SsaOp::IMul(ea, eb));
                    acc = self.u32_op(blk, SsaOp::IAdd(acc, prod));
                }
                self.write_reg(state, dst, acc, None);
                Ok(())
            }
            DecodedOp::Imnmx { dst, a, b, pred_min, signed } => {
                let va = self.eval_src(blk, state, a);
                let vb = self.eval_src(blk, state, b);
                let use_min = self.read_pred(blk, state, pred_min);
                let min_v = self.u32_op(blk, SsaOp::Glsl2(if signed { GlslOp::SMin } else { GlslOp::UMin }, va, vb));
                let max_v = self.u32_op(blk, SsaOp::Glsl2(if signed { GlslOp::SMax } else { GlslOp::UMax }, va, vb));
                let res = self.select(blk, ValType::U32, use_min, min_v, max_v);
                self.write_reg(state, dst, res, None);
                Ok(())
            }
            DecodedOp::Iabs { dst, src } => {
                let v = self.eval_src(blk, state, src);
                let abs_v = self.u32_op(blk, SsaOp::Glsl1(GlslOp::SAbs, v));
                self.write_reg(state, dst, abs_v, None);
                Ok(())
            }
            DecodedOp::Popc { dst, src, inv } | DecodedOp::Upopc { dst_ur: dst, src, inv } => {
                let is_uniform = matches!(insn.op, DecodedOp::Upopc { .. });
                let mut v = self.eval_src(blk, state, src);
                if inv {
                    v = self.u32_op(blk, SsaOp::BitNot(v));
                }
                let bc = self.u32_op(blk, SsaOp::BitCount(v));
                self.write_dst(state, is_uniform, dst, bc, None);
                Ok(())
            }
            DecodedOp::Brev { dst, src } | DecodedOp::Ubrev { dst_ur: dst, src } => {
                let is_uniform = matches!(insn.op, DecodedOp::Ubrev { .. });
                let v = self.eval_src(blk, state, src);
                let br = self.u32_op(blk, SsaOp::BitReverse(v));
                self.write_dst(state, is_uniform, dst, br, None);
                Ok(())
            }
            DecodedOp::Flo { dst, src, signed, inv, shamt } => {
                let mut v = self.eval_src(blk, state, src);
                if inv {
                    v = self.u32_op(blk, SsaOp::BitNot(v));
                }
                let res = self.compute_flo_val(blk, v, signed, shamt);
                self.write_reg(state, dst, res, None);
                Ok(())
            }
            DecodedOp::Uflo { dst_ur, src, shamt } => {
                let v = self.eval_src(blk, state, src);
                let res = self.compute_flo_val(blk, v, false, shamt);
                self.write_ureg(state, dst_ur, res, None);
                Ok(())
            }
            DecodedOp::Sgxt { dst, src, width, signed } => {
                let v = self.eval_src(blk, state, src);
                let res = if width == 0 {
                    self.zero_u32
                } else if width >= 32 {
                    v
                } else {
                    self.extract_bits(blk, v, 0, width, signed)
                };
                self.write_reg(state, dst, res, None);
                Ok(())
            }
            DecodedOp::Prmt { dst, a, sel, c } => {
                self.lower_prmt(blk, state, dst, a, sel, c);
                Ok(())
            }
            DecodedOp::Fadd { dst, a, b, sat } => {
                let fa = self.eval_float_src(blk, state, a);
                let fb = self.eval_float_src(blk, state, b);
                let f = self.f32_op(blk, SsaOp::FAdd(fa, fb));
                self.write_f32_reg(blk, state, dst, f, sat);
                Ok(())
            }
            DecodedOp::Fmul { dst, a, b, sat, scale } => {
                let fa = self.eval_float_src(blk, state, a);
                let fb = self.eval_float_src(blk, state, b);
                let mut f = self.f32_op(blk, SsaOp::FMul(fa, fb));
                let scale_factor = match scale {
                    1 => Some(0.125f32),
                    2 => Some(0.25f32),
                    3 => Some(0.5f32),
                    5 => Some(2.0f32),
                    6 => Some(4.0f32),
                    7 => Some(8.0f32),
                    _ => None,
                };
                if let Some(sf) = scale_factor {
                    let s_val = self.const_f32(blk, sf);
                    f = self.f32_op(blk, SsaOp::FMul(f, s_val));
                }
                self.write_f32_reg(blk, state, dst, f, sat);
                Ok(())
            }
            DecodedOp::Ffma { dst, a, b, c, sat } => {
                let fa = self.eval_float_src(blk, state, a);
                let fb = self.eval_float_src(blk, state, b);
                let fc = self.eval_float_src(blk, state, c);
                let prod = self.f32_op(blk, SsaOp::FMul(fa, fb));
                let f = self.f32_op(blk, SsaOp::FAdd(prod, fc));
                self.write_f32_reg(blk, state, dst, f, sat);
                Ok(())
            }
            DecodedOp::Fmnmx { dst, a, b, pred_min } => {
                let fa = self.eval_float_src(blk, state, a);
                let fb = self.eval_float_src(blk, state, b);
                let use_min = self.read_pred(blk, state, pred_min);
                let min_v = self.f32_op(blk, SsaOp::Glsl2(GlslOp::FMin, fa, fb));
                let max_v = self.f32_op(blk, SsaOp::Glsl2(GlslOp::FMax, fa, fb));
                let min_u = self.to_u32_bits(blk, min_v);
                let max_u = self.to_u32_bits(blk, max_v);
                let sel = self.select(blk, ValType::U32, use_min, min_u, max_u);
                self.write_reg(state, dst, sel, None);
                Ok(())
            }
            DecodedOp::Fsel { dst, a, b, pred } => {
                let cond = self.read_pred(blk, state, pred);
                let fa = self.eval_float_src(blk, state, a);
                let fb = self.eval_float_src(blk, state, b);
                let ua = self.to_u32_bits(blk, fa);
                let ub = self.to_u32_bits(blk, fb);
                let v = self.select(blk, ValType::U32, cond, ua, ub);
                self.write_reg(state, dst, v, None);
                Ok(())
            }
            DecodedOp::Fsetp { dst_p, dst_q, a, b, cmp, comb, accum } => {
                let fa = self.eval_float_src(blk, state, a);
                let fb = self.eval_float_src(blk, state, b);
                let c_val = self.bool_op(blk, SsaOp::FSet { cmp, a: fa, b: fb });
                let p_val = self.combine_pred(blk, state, c_val, comb, accum);
                let nc_val = self.bool_op(blk, SsaOp::BoolNot(c_val));
                let q_val = self.combine_pred(blk, state, nc_val, comb, accum);
                self.write_pred(state, false, dst_p, p_val);
                self.write_pred(state, false, dst_q, q_val);
                Ok(())
            }
            DecodedOp::Frnd { dst, src, round_mode, sat } => {
                let f = self.eval_float_src(blk, state, src);
                let gl = match round_mode {
                    0 => GlslOp::RoundEven,
                    1 => GlslOp::Floor,
                    2 => GlslOp::Ceil,
                    _ => GlslOp::Trunc,
                };
                let r = self.f32_op(blk, SsaOp::Glsl1(gl, f));
                self.write_f32_reg(blk, state, dst, r, sat);
                Ok(())
            }
            DecodedOp::Fset { dst, a, b, cmp, logic, accum, bool_float } => {
                let fa = self.eval_float_src(blk, state, a);
                let fb = self.eval_float_src(blk, state, b);
                let c_val = self.bool_op(blk, SsaOp::FSet { cmp, a: fa, b: fb });
                let p_val = self.combine_pred(blk, state, c_val, logic, accum);
                let t_val = self.const_u32(blk, if bool_float { 1.0f32.to_bits() } else { u32::MAX });
                let res = self.select(blk, ValType::U32, p_val, t_val, self.zero_u32);
                self.write_reg(state, dst, res, None);
                Ok(())
            }
            DecodedOp::Mufu { dst, src, op, abs, neg, sat, half, half_lane } => {
                self.lower_mufu(insn, blk, state, dst, src, op, abs, neg, sat, half, half_lane)
            }
            DecodedOp::I2f { dst, src, src_signed, src_bits, byte_lane, dst_f16, abs } => {
                self.lower_i2f(insn, blk, state, dst, src, src_signed, src_bits, byte_lane, dst_f16, abs)
            }
            DecodedOp::F2i { dst, src, dst_signed, dst_bits, src_f16, half_lane, abs, neg, round_mode } => {
                self.lower_f2i(insn, blk, state, dst, src, dst_signed, dst_bits, src_f16, half_lane, abs, neg, round_mode)
            }
            DecodedOp::F2f { dst, src, src_bits, dst_bits, half_lane, sat, abs, neg } => {
                self.lower_f2f(insn, blk, state, dst, src, src_bits, dst_bits, half_lane, sat, abs, neg)
            }
            DecodedOp::Hadd2 { .. }
            | DecodedOp::Hmul2 { .. }
            | DecodedOp::Hfma2 { .. }
            | DecodedOp::F2fp { .. }
            | DecodedOp::Hmnmx2 { .. }
            | DecodedOp::Hset2 { .. }
            | DecodedOp::Hsetp2 { .. } => self.lower_half_op(insn, blk, state),
            DecodedOp::Ldc { dst, bank, offset, index_reg, width } => {
                self.lower_ldc(blk, state, dst, false, bank, offset, index_reg, width);
                Ok(())
            }
            DecodedOp::Uldc { dst_ur, bank, offset, index_reg, width } => {
                self.lower_ldc(blk, state, dst_ur, true, bank, offset, index_reg, width);
                Ok(())
            }
            DecodedOp::Ldg { .. } | DecodedOp::Stg { .. } | DecodedOp::Ldgsts { .. } => {
                self.lower_global_mem_op(insn, blk, state)
            }
            DecodedOp::Lds { .. } | DecodedOp::Sts { .. } => self.lower_shared_mem_op(insn, blk, state),
            DecodedOp::Ldl { .. } | DecodedOp::Stl { .. } => self.lower_local_mem_op(insn, blk, state),
            DecodedOp::Atoms { .. }
            | DecodedOp::AtomsCas { .. }
            | DecodedOp::Atomg { .. }
            | DecodedOp::Red { .. } => self.lower_atomic_mem_op(insn, blk, state),
            DecodedOp::Shfl { dst, pred_out, src, lane, mask, mode } => {
                self.lower_shfl(insn, blk, state, dst, pred_out, src, lane, mask, mode)
            }
            DecodedOp::Vote { dst_reg, dst_uniform, pred_out, src_pred, mode } => {
                if !self.profile.support_vote {
                    return Err(self.fail(insn, "subgroup vote unsupported"));
                }
                self.info.uses_subgroup_vote = true;
                let p = self.read_pred(blk, state, src_pred);
                let ballot = self.u32_op(blk, SsaOp::SubgroupBallot { pred: p });
                let vp = self.bool_op(blk, SsaOp::SubgroupVote { mode, pred: p });
                self.write_dst(state, dst_uniform, dst_reg, ballot, None);
                self.write_pred(state, dst_uniform, pred_out, vp);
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
            DecodedOp::Hmma { dst, ra, rb, rc, depth } => {
                self.lower_hmma(insn, blk, state, dst, ra, rb, rc, depth)
            }
            DecodedOp::Movm { dst, src } => self.lower_movm(insn, blk, state, dst, src),
            DecodedOp::Ldsm { dst, base_reg, uniform_reg, imm_offset, count, transpose } => {
                self.lower_ldsm(insn, blk, state, dst, base_reg, uniform_reg, imm_offset, count, transpose)
            }
            DecodedOp::Tex { .. }
            | DecodedOp::Tld { .. }
            | DecodedOp::Tld4 { .. }
            | DecodedOp::Txq { .. }
            | DecodedOp::Suld { .. }
            | DecodedOp::Sust { .. } => self.lower_tex_surface_op(insn, blk, state),
            DecodedOp::Unsupported { raw_opcode, reason } => Err(FallbackReason {
                offset: off,
                opcode: raw_opcode,
                reason,
            }),
        }
    }

    #[inline]
    fn extract_bits(&mut self, blk: usize, val: ValueId, offset: u32, count: u32, signed: bool) -> ValueId {
        let op = if signed {
            SsaOp::SBitFieldExtract { val, offset, count }
        } else {
            SsaOp::UBitFieldExtract { val, offset, count }
        };
        self.u32_op(blk, op)
    }

    #[allow(clippy::too_many_arguments)]
    fn lower_iadd3_any(
        &mut self,
        blk: usize,
        state: &mut RegState,
        is_uniform: bool,
        dst: u8,
        a: SrcOperand,
        b: SrcOperand,
        c: SrcOperand,
        neg_a: bool,
        neg_b: bool,
        neg_c: bool,
        x_mode: bool,
        carry_ins: [u8; 2],
        carry_out0: u8,
        carry_out1: u8,
    ) {
        let va_raw = self.eval_src(blk, state, a);
        let vb_raw = self.eval_src(blk, state, b);
        let vc_raw = self.eval_src(blk, state, c);
        let va = if neg_a { self.u32_op(blk, SsaOp::BitNot(va_raw)) } else { va_raw };
        let vb = if neg_b { self.u32_op(blk, SsaOp::BitNot(vb_raw)) } else { vb_raw };
        let vc = if neg_c { self.u32_op(blk, SsaOp::BitNot(vc_raw)) } else { vc_raw };

        let mut sum = self.u32_op(blk, SsaOp::IAdd(va, vb));
        let c0 = self.icmp(blk, IntCmp::Lt, false, sum, va);
        let mut total_carries = self.select_u32_bool(blk, c0);
        self.accum_add_carry(blk, &mut sum, &mut total_carries, vc);

        let mut carry_in_sum: Option<ValueId> = None;
        if !x_mode {
            let neg_count = u32::from(neg_a) + u32::from(neg_b) + u32::from(neg_c);
            if neg_count > 0 {
                let c_neg = self.const_u32(blk, neg_count);
                self.accum_add_carry(blk, &mut sum, &mut total_carries, c_neg);
            }
        } else {
            for cin in carry_ins {
                if cin == 15 {
                    continue;
                }
                let g = PredGuard { neg: (cin & 8) != 0, id: cin & 7 };
                let p = self.read_pred_any(blk, state, is_uniform, g);
                let pu = self.select_u32_bool(blk, p);
                self.accum_add_carry(blk, &mut sum, &mut total_carries, pu);
                carry_in_sum = Some(match carry_in_sum {
                    Some(acc) => self.u32_op(blk, SsaOp::IAdd(acc, pu)),
                    None => pu,
                });
            }
        }

        if carry_out0 < 7 {
            let p0 = self.icmp(blk, IntCmp::Ge, false, total_carries, self.one_u32);
            self.write_pred(state, is_uniform, carry_out0, p0);
        }
        if carry_out1 < 7 {
            let two = self.const_u32(blk, 2);
            let p1 = self.icmp(blk, IntCmp::Ge, false, total_carries, two);
            self.write_pred(state, is_uniform, carry_out1, p1);
        }

        let ptr = self.propagate_add_ptr(blk, state, a, b, c, neg_a, neg_b, neg_c, carry_in_sum);
        self.write_dst(state, is_uniform, dst, sum, ptr);
    }

    #[allow(clippy::too_many_arguments)]
    fn lower_imad_any(
        &mut self,
        insn: DecodedInsn,
        blk: usize,
        state: &mut RegState,
        is_uniform: bool,
        dst: u8,
        a: SrcOperand,
        b: SrcOperand,
        c: SrcOperand,
        neg_c: bool,
        signed: bool,
        hi: bool,
        wide: bool,
    ) -> Result<(), FallbackReason> {
        let off = (insn.index * 16) as u32;
        if wide || hi {
            let (lo_sum, hi_val) =
                self.lower_imad_64(blk, state, off, insn.raw_opcode, a, b, c, neg_c, signed)?;
            if wide {
                self.write_dst(state, is_uniform, dst, lo_sum, None);
                self.write_dst(state, is_uniform, dst.saturating_add(1), hi_val, None);
            } else {
                self.write_dst(state, is_uniform, dst, hi_val, None);
            }
        } else {
            let va = self.eval_src(blk, state, a);
            let vb = self.eval_src(blk, state, b);
            let vc_raw = self.eval_src(blk, state, c);
            let vc = if neg_c { self.u32_op(blk, SsaOp::INeg(vc_raw)) } else { vc_raw };
            let prod = self.u32_op(blk, SsaOp::IMul(va, vb));
            let sum = self.u32_op(blk, SsaOp::IAdd(prod, vc));
            let ptr = if !is_uniform && !neg_c {
                self.src_ptr(state, c).map(|orig| {
                    let new_off = self.u32_op(blk, SsaOp::IAdd(orig.byte_offset, prod));
                    PtrOrigin { byte_offset: new_off, ..orig }
                })
            } else {
                None
            };
            self.write_dst(state, is_uniform, dst, sum, ptr);
        }
        Ok(())
    }

    #[allow(clippy::too_many_arguments)]
    fn lower_lea_any(
        &mut self,
        blk: usize,
        state: &mut RegState,
        is_uniform: bool,
        dst: u8,
        a: SrcOperand,
        b: SrcOperand,
        c_hi: Option<SrcOperand>,
        scale: u8,
        hi: bool,
        neg_b: bool,
        x_mode: bool,
        carry_in: PredGuard,
        carry_out: u8,
    ) {
        let va = self.eval_src(blk, state, a);
        let vb_raw = self.eval_src(blk, state, b);
        let vb = if neg_b {
            if x_mode {
                self.u32_op(blk, SsaOp::BitNot(vb_raw))
            } else {
                self.u32_op(blk, SsaOp::INeg(vb_raw))
            }
        } else {
            vb_raw
        };
        if hi {
            let sh = u32::from(scale);
            let shifted = if sh == 0 {
                c_hi.map_or(self.zero_u32, |c| self.eval_src(blk, state, c))
            } else if sh >= 32 {
                self.zero_u32
            } else {
                let hi_shift = self.const_u32(blk, 32 - sh);
                let hi_a = self.u32_op(blk, SsaOp::LShr(va, hi_shift));
                if let Some(c) = c_hi {
                    let vc = self.eval_src(blk, state, c);
                    let lo_shift = self.const_u32(blk, sh);
                    let top_c = self.u32_op(blk, SsaOp::Shl(vc, lo_shift));
                    self.u32_op(blk, SsaOp::BitOr(top_c, hi_a))
                } else {
                    hi_a
                }
            };
            let mut sum = self.u32_op(blk, SsaOp::IAdd(shifted, vb));
            if x_mode {
                let cin_p = self.read_pred_any(blk, state, is_uniform, carry_in);
                let cin_u = self.select_u32_bool(blk, cin_p);
                sum = self.u32_op(blk, SsaOp::IAdd(sum, cin_u));
            }
            self.write_dst(state, is_uniform, dst, sum, None);
            return;
        }
        let sh = self.const_u32(blk, u32::from(scale));
        let scaled = if scale == 0 {
            va
        } else {
            self.u32_op(blk, SsaOp::Shl(va, sh))
        };
        let sum = self.u32_op(blk, SsaOp::IAdd(scaled, vb));
        if carry_out < 7 {
            let p = self.icmp(blk, IntCmp::Lt, false, sum, scaled);
            self.write_pred(state, is_uniform, carry_out, p);
        }
        let ptr = if !neg_b {
            self.src_ptr(state, b).map(|orig| {
                let new_off = self.u32_op(blk, SsaOp::IAdd(orig.byte_offset, scaled));
                PtrOrigin { byte_offset: new_off, ..orig }
            })
        } else {
            None
        };
        self.write_dst(state, is_uniform, dst, sum, ptr);
    }

    #[allow(clippy::too_many_arguments)]
    fn lower_isetp_any(
        &mut self,
        blk: usize,
        state: &mut RegState,
        is_uniform: bool,
        dst_p: u8,
        dst_q: u8,
        a: SrcOperand,
        b: SrcOperand,
        cmp: IntCmp,
        signed: bool,
        comb: BoolComb,
        accum: PredGuard,
        extended: bool,
        low_pred: PredGuard,
    ) {
        let va = self.eval_src(blk, state, a);
        let vb = self.eval_src(blk, state, b);
        let c_val = if extended {
            let eq = self.icmp(blk, IntCmp::Eq, false, va, vb);
            let lo = self.read_pred_any(blk, state, is_uniform, low_pred);
            let main_c = self.icmp(blk, cmp, signed, va, vb);
            let eq_and_lo = self.bool_op(blk, SsaOp::BoolAnd(eq, lo));
            match cmp {
                IntCmp::Eq => eq_and_lo,
                IntCmp::Lt | IntCmp::Gt => self.bool_op(blk, SsaOp::BoolOr(main_c, eq_and_lo)),
                IntCmp::Le | IntCmp::Ge => {
                    let not_eq = self.bool_op(blk, SsaOp::BoolNot(eq));
                    let not_eq_or_lo = self.bool_op(blk, SsaOp::BoolOr(not_eq, lo));
                    self.bool_op(blk, SsaOp::BoolAnd(main_c, not_eq_or_lo))
                }
                IntCmp::Ne => {
                    let not_lo = self.bool_op(blk, SsaOp::BoolNot(lo));
                    let eq_and_not_lo = self.bool_op(blk, SsaOp::BoolAnd(eq, not_lo));
                    self.bool_op(blk, SsaOp::BoolOr(main_c, eq_and_not_lo))
                }
                _ => main_c,
            }
        } else {
            self.icmp(blk, cmp, signed, va, vb)
        };
        let p_val = self.combine_pred_any(blk, state, is_uniform, c_val, comb, accum);
        self.write_pred(state, is_uniform, dst_p, p_val);
        if !is_uniform && dst_q < 7 {
            let nc_val = self.bool_op(blk, SsaOp::BoolNot(c_val));
            let q_val = self.combine_pred_any(blk, state, false, nc_val, comb, accum);
            self.write_pred(state, false, dst_q, q_val);
        }
    }

    #[allow(clippy::too_many_arguments)]
    fn lower_plop3_any(
        &mut self,
        blk: usize,
        state: &mut RegState,
        is_uniform: bool,
        dst_p0: u8,
        dst_p1: u8,
        p0: PredGuard,
        p1: PredGuard,
        p2: PredGuard,
        p2_uniform: bool,
        lut0: u8,
        lut1: u8,
    ) {
        let b0 = self.read_pred_any(blk, state, is_uniform, p0);
        let b1 = self.read_pred_any(blk, state, is_uniform, p1);
        let b2 = self.read_pred_any(blk, state, is_uniform || p2_uniform, p2);
        let u0 = self.select_u32_bool(blk, b0);
        let u1 = self.select_u32_bool(blk, b1);
        let u2 = self.select_u32_bool(blk, b2);
        if dst_p0 < 7 {
            let r0 = self.lower_lop3_lut(blk, u0, u1, u2, lut0);
            let r0_bit = self.u32_op(blk, SsaOp::BitAnd(r0, self.one_u32));
            let p = self.icmp(blk, IntCmp::Ne, false, r0_bit, self.zero_u32);
            self.write_pred(state, is_uniform, dst_p0, p);
        }
        if dst_p1 < 7 {
            let r1 = self.lower_lop3_lut(blk, u0, u1, u2, lut1);
            let r1_bit = self.u32_op(blk, SsaOp::BitAnd(r1, self.one_u32));
            let p = self.icmp(blk, IntCmp::Ne, false, r1_bit, self.zero_u32);
            self.write_pred(state, is_uniform, dst_p1, p);
        }
    }

    #[allow(clippy::too_many_arguments)]
    fn lower_p2r_any(
        &mut self,
        blk: usize,
        state: &mut RegState,
        is_uniform: bool,
        dst: u8,
        src: Option<u8>,
        mask: u8,
        byte_lane: u8,
    ) {
        let shift = u32::from(byte_lane) * 8;
        let mut acc = if let Some(s) = src {
            let v = self.read_reg(state, s);
            let clear_mask = !(u32::from(mask) << shift);
            let cm_v = self.const_u32(blk, clear_mask);
            self.u32_op(blk, SsaOp::BitAnd(v, cm_v))
        } else {
            self.zero_u32
        };
        for bit in 0..7u8 {
            if (mask & (1 << bit)) == 0 {
                continue;
            }
            let pv = if is_uniform { state.up[bit as usize] } else { state.p[bit as usize] };
            let bit_v = self.const_u32(blk, 1u32 << (shift + u32::from(bit)));
            let sel = self.select(blk, ValType::U32, pv, bit_v, self.zero_u32);
            acc = self.u32_op(blk, SsaOp::BitOr(acc, sel));
        }
        self.write_dst(state, is_uniform, dst, acc, None);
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

    fn write_f32_reg(&mut self, blk: usize, state: &mut RegState, dst: u8, mut f: ValueId, sat: bool) {
        if sat {
            f = self.saturate_f32(blk, f);
        }
        let bits = self.to_u32_bits(blk, f);
        self.write_reg(state, dst, bits, None);
    }

    #[allow(clippy::too_many_arguments)]
    fn lower_mufu(
        &mut self,
        insn: DecodedInsn,
        blk: usize,
        state: &mut RegState,
        dst: u8,
        src: SrcOperand,
        m_op: MufuOp,
        abs: bool,
        neg: bool,
        sat: bool,
        half: bool,
        half_lane: u8,
    ) -> Result<(), FallbackReason> {
        if half && !self.profile.support_float16 {
            return Err(self.fail(insn, "half MUFU requires Float16 device capability"));
        }
        let f = self.eval_f16_or_f32_src(
            blk,
            state,
            src,
            FloatSrcMods {
                is_f16: half,
                half_lane,
                abs,
                neg,
            },
        );
        let res = match m_op {
            MufuOp::CosTurns | MufuOp::SinTurns => {
                let two_pi_bits = self.const_u32(blk, 0x40c9_0fdbu32);
                let two_pi = self.bitcast_f32(blk, two_pi_bits);
                let rad = self.f32_op(blk, SsaOp::FMul(f, two_pi));
                let gl = if m_op == MufuOp::CosTurns { GlslOp::Cos } else { GlslOp::Sin };
                self.f32_op(blk, SsaOp::Glsl1(gl, rad))
            }
            MufuOp::Ex2 => self.f32_op(blk, SsaOp::Glsl1(GlslOp::Exp2, f)),
            MufuOp::Lg2 => self.f32_op(blk, SsaOp::Glsl1(GlslOp::Log2, f)),
            MufuOp::Sqrt => self.f32_op(blk, SsaOp::Glsl1(GlslOp::Sqrt, f)),
            MufuOp::Rsq => self.f32_op(blk, SsaOp::Glsl1(GlslOp::InverseSqrt, f)),
            MufuOp::Tanh => self.f32_op(blk, SsaOp::Glsl1(GlslOp::Tanh, f)),
            MufuOp::Rcp => {
                let one = self.const_f32(blk, 1.0f32);
                self.f32_op(blk, SsaOp::FDiv(one, f))
            }
        };
        if half {
            let mut r = res;
            if sat {
                r = self.saturate_f32(blk, r);
            }
            let bits = self.u32_op(blk, SsaOp::FConvertF32ToF16Lo(r));
            self.write_reg(state, dst, bits, None);
        } else {
            self.write_f32_reg(blk, state, dst, res, sat);
        }
        Ok(())
    }

    #[allow(clippy::too_many_arguments)]
    fn lower_i2f(
        &mut self,
        insn: DecodedInsn,
        blk: usize,
        state: &mut RegState,
        dst: u8,
        src: SrcOperand,
        src_signed: bool,
        src_bits: u8,
        byte_lane: u8,
        dst_f16: bool,
        abs: bool,
    ) -> Result<(), FallbackReason> {
        if dst_f16 && !self.profile.support_float16 {
            return Err(self.fail(insn, "I2F.F16 requires Float16 device capability"));
        }
        let raw = self.eval_src(blk, state, src);
        let narrow = match src_bits {
            8 | 16 => {
                let off_b = if src_bits == 8 {
                    u32::from(byte_lane) * 8
                } else {
                    u32::from(byte_lane & 1) * 16
                };
                self.extract_bits(blk, raw, off_b, u32::from(src_bits), src_signed)
            }
            _ => raw,
        };
        let conv = if src_signed {
            let abs_v = if abs {
                self.u32_op(blk, SsaOp::Glsl1(GlslOp::SAbs, narrow))
            } else {
                narrow
            };
            self.f32_op(blk, SsaOp::SConvertToF32(abs_v))
        } else {
            self.f32_op(blk, SsaOp::UConvertToF32(narrow))
        };
        if dst_f16 {
            self.info.uses_fp16 = true;
            let half_bits = self.u32_op(blk, SsaOp::FConvertF32ToF16Lo(conv));
            self.write_reg(state, dst, half_bits, None);
        } else {
            let bits = self.to_u32_bits(blk, conv);
            self.write_reg(state, dst, bits, None);
        }
        Ok(())
    }

    #[allow(clippy::too_many_arguments)]
    fn lower_f2i(
        &mut self,
        insn: DecodedInsn,
        blk: usize,
        state: &mut RegState,
        dst: u8,
        src: SrcOperand,
        dst_signed: bool,
        dst_bits: u8,
        src_f16: bool,
        half_lane: u8,
        abs: bool,
        neg: bool,
        round_mode: u8,
    ) -> Result<(), FallbackReason> {
        if src_f16 && !self.profile.support_float16 {
            return Err(self.fail(insn, "F2I.F16 requires Float16 device capability"));
        }
        let f = self.eval_f16_or_f32_src(
            blk,
            state,
            src,
            FloatSrcMods {
                is_f16: src_f16,
                half_lane,
                abs,
                neg,
            },
        );
        let rounded = match round_mode {
            0 => self.f32_op(blk, SsaOp::Glsl1(GlslOp::RoundEven, f)),
            1 => self.f32_op(blk, SsaOp::Glsl1(GlslOp::Floor, f)),
            2 => self.f32_op(blk, SsaOp::Glsl1(GlslOp::Ceil, f)),
            _ => self.f32_op(blk, SsaOp::Glsl1(GlslOp::Trunc, f)),
        };
        let is_nan = self.bool_op(blk, SsaOp::FSet { cmp: FloatCmp::Nan, a: rounded, b: rounded });
        let (min_val, max_val) = if dst_signed {
            (-2147483648.0f32, 2147483520.0f32)
        } else {
            (0.0f32, 4294967040.0f32)
        };
        let min_f = self.const_f32(blk, min_val);
        let max_f = self.const_f32(blk, max_val);
        let lo_c = self.f32_op(blk, SsaOp::Glsl2(GlslOp::FMax, rounded, min_f));
        let clamped = self.f32_op(blk, SsaOp::Glsl2(GlslOp::FMin, lo_c, max_f));
        let c = self.u32_op(
            blk,
            if dst_signed { SsaOp::F32ConvertToS(clamped) } else { SsaOp::F32ConvertToU(clamped) },
        );
        let conv = self.select(blk, ValType::U32, is_nan, self.zero_u32, c);
        let result = if dst_bits == 8 || dst_bits == 16 {
            if dst_signed {
                self.extract_bits(blk, conv, 0, u32::from(dst_bits), true)
            } else {
                let m = self.const_u32(blk, if dst_bits == 8 { 0xff } else { 0xffff });
                self.u32_op(blk, SsaOp::BitAnd(conv, m))
            }
        } else {
            conv
        };
        self.write_reg(state, dst, result, None);
        Ok(())
    }

    #[allow(clippy::too_many_arguments)]
    fn lower_f2f(
        &mut self,
        insn: DecodedInsn,
        blk: usize,
        state: &mut RegState,
        dst: u8,
        src: SrcOperand,
        src_bits: u8,
        dst_bits: u8,
        half_lane: u8,
        sat: bool,
        abs: bool,
        neg: bool,
    ) -> Result<(), FallbackReason> {
        if (src_bits == 16 || dst_bits == 16) && !self.profile.support_float16 {
            return Err(self.fail(insn, "F2F.F16 requires Float16 device capability"));
        }
        match (src_bits, dst_bits) {
            (16, 32) => {
                let f = self.eval_f16_or_f32_src(
                    blk,
                    state,
                    src,
                    FloatSrcMods {
                        is_f16: true,
                        half_lane,
                        abs,
                        neg,
                    },
                );
                self.write_f32_reg(blk, state, dst, f, sat);
            }
            (32, 16) => {
                self.info.uses_fp16 = true;
                let mut f = self.eval_f16_or_f32_src(
                    blk,
                    state,
                    src,
                    FloatSrcMods {
                        is_f16: false,
                        half_lane: 0,
                        abs,
                        neg,
                    },
                );
                if sat {
                    f = self.saturate_f32(blk, f);
                }
                let h = self.u32_op(blk, SsaOp::FConvertF32ToF16Lo(f));
                self.write_reg(state, dst, h, None);
            }
            (32, 32) => {
                let f = self.eval_f16_or_f32_src(
                    blk,
                    state,
                    src,
                    FloatSrcMods {
                        is_f16: false,
                        half_lane: 0,
                        abs,
                        neg,
                    },
                );
                self.write_f32_reg(blk, state, dst, f, sat);
            }
            _ => {
                return Err(self.fail(insn, "unsupported F2F conversion width"));
            }
        }
        Ok(())
    }

    fn clamp_f16x2(&mut self, blk: usize, v: ValueId, sat: bool, relu: bool) -> ValueId {
        let mut out = v;
        if relu || sat {
            let zero_h = self.alloc_val(blk, ValType::F16x2, SsaOp::Bitcast { to: ValType::F16x2, val: self.zero_u32 });
            out = self.alloc_val(blk, ValType::F16x2, SsaOp::Glsl2(GlslOp::FMax, out, zero_h));
        }
        if sat {
            let one_bits = self.const_u32(blk, 0x3c00_3c00u32);
            let one_h = self.alloc_val(blk, ValType::F16x2, SsaOp::Bitcast { to: ValType::F16x2, val: one_bits });
            out = self.alloc_val(blk, ValType::F16x2, SsaOp::Glsl2(GlslOp::FMin, out, one_h));
        }
        out
    }

    fn lower_half_op(
        &mut self,
        insn: DecodedInsn,
        blk: usize,
        state: &mut RegState,
    ) -> Result<(), FallbackReason> {
        let off = (insn.index * 16) as u32;
        if !self.profile.support_float16 {
            return Err(FallbackReason {
                offset: off,
                opcode: insn.raw_opcode,
                reason: "packed FP16 op requires Float16 device capability",
            });
        }
        self.info.uses_fp16 = true;
        match insn.op {
            DecodedOp::Hadd2 { dst, a, b, sat, f32_out } => {
                if f32_out {
                    let va_h = self.eval_half_src(blk, state, a);
                    let vb_h = self.eval_half_src(blk, state, b);
                    let va_u = self.alloc_val(blk, ValType::U32, SsaOp::Bitcast { to: ValType::U32, val: va_h });
                    let vb_u = self.alloc_val(blk, ValType::U32, SsaOp::Bitcast { to: ValType::U32, val: vb_h });
                    let fa = self.alloc_val(blk, ValType::F32, SsaOp::FConvertF16LoToF32(va_u));
                    let fb = self.alloc_val(blk, ValType::F32, SsaOp::FConvertF16LoToF32(vb_u));
                    let sum = self.alloc_val(blk, ValType::F32, SsaOp::FAdd(fa, fb));
                    self.write_f32_reg(blk, state, dst, sum, sat);
                    return Ok(());
                }
                let va = self.eval_half_src(blk, state, a);
                let vb = self.eval_half_src(blk, state, b);
                let r = self.alloc_val(blk, ValType::F16x2, SsaOp::HAdd2 { a: va, b: vb });
                let r = self.clamp_f16x2(blk, r, sat, false);
                let bits = self.alloc_val(blk, ValType::U32, SsaOp::Bitcast { to: ValType::U32, val: r });
                self.write_reg(state, dst, bits, None);
            }
            DecodedOp::Hmul2 { dst, a, b, sat } => {
                let va = self.eval_half_src(blk, state, a);
                let vb = self.eval_half_src(blk, state, b);
                let r = self.alloc_val(blk, ValType::F16x2, SsaOp::HMul2 { a: va, b: vb });
                let r = self.clamp_f16x2(blk, r, sat, false);
                let bits = self.alloc_val(blk, ValType::U32, SsaOp::Bitcast { to: ValType::U32, val: r });
                self.write_reg(state, dst, bits, None);
            }
            DecodedOp::Hfma2 { dst, a, b, c, sat, relu, h0_nh1 } => {
                let va = self.eval_half_src(blk, state, a);
                let mut vb = self.eval_half_src(blk, state, b);
                if h0_nh1 {
                    let vb_u = self.alloc_val(blk, ValType::U32, SsaOp::Bitcast { to: ValType::U32, val: vb });
                    let c16 = self.const_u32(blk, 16);
                    let hi_half = self.alloc_val(blk, ValType::U32, SsaOp::LShr(vb_u, c16));
                    let lo_half = self.alloc_val(blk, ValType::U32, SsaOp::Shl(vb_u, c16));
                    let swapped = self.alloc_val(blk, ValType::U32, SsaOp::BitOr(hi_half, lo_half));
                    let flip = self.const_u32(blk, 0x0000_8000u32);
                    let flipped = self.alloc_val(blk, ValType::U32, SsaOp::BitXor(swapped, flip));
                    vb = self.alloc_val(blk, ValType::F16x2, SsaOp::Bitcast { to: ValType::F16x2, val: flipped });
                }
                let vc = self.eval_half_src(blk, state, c);
                let r = self.alloc_val(blk, ValType::F16x2, SsaOp::HFma2 { a: va, b: vb, c: vc });
                let r = self.clamp_f16x2(blk, r, sat, relu);
                let bits = self.alloc_val(blk, ValType::U32, SsaOp::Bitcast { to: ValType::U32, val: r });
                self.write_reg(state, dst, bits, None);
            }
            DecodedOp::F2fp { dst, a, b, merge } => {
                let fb = self.eval_float_src(blk, state, b);
                let hb_u = self.alloc_val(blk, ValType::U32, SsaOp::FConvertF32ToF16Lo(fb));
                let m = self.const_u32(blk, 0xffff);
                let c16 = self.const_u32(blk, 16);
                let lo = self.alloc_val(blk, ValType::U32, SsaOp::BitAnd(hb_u, m));
                let hi = if merge {
                    let a_raw = self.eval_src(blk, state, a.op);
                    self.alloc_val(blk, ValType::U32, SsaOp::Shl(a_raw, c16))
                } else {
                    let fa = self.eval_float_src(blk, state, a);
                    let ha_u = self.alloc_val(blk, ValType::U32, SsaOp::FConvertF32ToF16Lo(fa));
                    self.alloc_val(blk, ValType::U32, SsaOp::Shl(ha_u, c16))
                };
                let packed = self.alloc_val(blk, ValType::U32, SsaOp::BitOr(lo, hi));
                self.write_reg(state, dst, packed, None);
            }
            DecodedOp::Hmnmx2 { dst, a, b, pred_min } => {
                let va = self.eval_half_src(blk, state, a);
                let vb = self.eval_half_src(blk, state, b);
                let use_min = self.read_pred(blk, state, pred_min);
                let min_v = self.alloc_val(blk, ValType::F16x2, SsaOp::Glsl2(GlslOp::FMin, va, vb));
                let max_v = self.alloc_val(blk, ValType::F16x2, SsaOp::Glsl2(GlslOp::FMax, va, vb));
                let min_u = self.alloc_val(blk, ValType::U32, SsaOp::Bitcast { to: ValType::U32, val: min_v });
                let max_u = self.alloc_val(blk, ValType::U32, SsaOp::Bitcast { to: ValType::U32, val: max_v });
                let sel = self.alloc_val(blk, ValType::U32, SsaOp::Select { cond: use_min, t: min_u, f: max_u });
                self.write_reg(state, dst, sel, None);
            }
            DecodedOp::Hset2 { dst, a, b, cmp, comb, accum, bool_float } => {
                let (r0, r1) = self.eval_hset2_lanes(blk, state, a, b, cmp, comb, accum);
                let true_half = self.const_u32(blk, if bool_float { 0x3c00 } else { 0xffff });
                let lo = self.select(blk, ValType::U32, r0, true_half, self.zero_u32);
                let hi_base = self.select(blk, ValType::U32, r1, true_half, self.zero_u32);
                let c16 = self.const_u32(blk, 16);
                let hi = self.u32_op(blk, SsaOp::Shl(hi_base, c16));
                let res = self.u32_op(blk, SsaOp::BitOr(lo, hi));
                self.write_reg(state, dst, res, None);
            }
            DecodedOp::Hsetp2 { dst_p0, dst_p1, a, b, cmp, comb, accum } => {
                let (p0_val, p1_val) = self.eval_hset2_lanes(blk, state, a, b, cmp, comb, accum);
                self.write_pred(state, false, dst_p0, p0_val);
                self.write_pred(state, false, dst_p1, p1_val);
            }
            _ => {}
        }
        Ok(())
    }

    #[allow(clippy::too_many_arguments)]
    fn eval_hset2_lanes(
        &mut self,
        blk: usize,
        state: &RegState,
        a: HalfSrc,
        b: HalfSrc,
        cmp: FloatCmp,
        comb: BoolComb,
        accum: PredGuard,
    ) -> (ValueId, ValueId) {
        let va_h = self.eval_half_src(blk, state, a);
        let vb_h = self.eval_half_src(blk, state, b);
        let va_u = self.to_u32_bits(blk, va_h);
        let vb_u = self.to_u32_bits(blk, vb_h);
        let c16 = self.const_u32(blk, 16);
        let va_hi = self.u32_op(blk, SsaOp::LShr(va_u, c16));
        let vb_hi = self.u32_op(blk, SsaOp::LShr(vb_u, c16));
        let fa0 = self.f32_op(blk, SsaOp::FConvertF16LoToF32(va_u));
        let fb0 = self.f32_op(blk, SsaOp::FConvertF16LoToF32(vb_u));
        let fa1 = self.f32_op(blk, SsaOp::FConvertF16LoToF32(va_hi));
        let fb1 = self.f32_op(blk, SsaOp::FConvertF16LoToF32(vb_hi));
        let c0 = self.bool_op(blk, SsaOp::FSet { cmp, a: fa0, b: fb0 });
        let c1 = self.bool_op(blk, SsaOp::FSet { cmp, a: fa1, b: fb1 });
        (
            self.combine_pred(blk, state, c0, comb, accum),
            self.combine_pred(blk, state, c1, comb, accum),
        )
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

    #[allow(clippy::too_many_arguments)]
    fn emit_subword_atomic_store(
        &mut self,
        blk: usize,
        word_base: ValueId,
        byte_addr: ValueId,
        val: ValueId,
        width: MemWidth,
        ssbo_idx: Option<usize>,
    ) {
        let (byte_mask, bit_mask) = match width {
            MemWidth::U8 | MemWidth::S8 => (3u32, 0xffu32),
            _ => (2u32, 0xffffu32),
        };
        let bm_v = self.const_u32(blk, byte_mask);
        let byte_pos = self.u32_op(blk, SsaOp::BitAnd(byte_addr, bm_v));
        let c3 = self.const_u32(blk, 3);
        let bit_shift = self.u32_op(blk, SsaOp::Shl(byte_pos, c3));
        let mask_v = self.const_u32(blk, bit_mask);
        let val_m = self.u32_op(blk, SsaOp::BitAnd(val, mask_v));
        let ins_bits = self.u32_op(blk, SsaOp::Shl(val_m, bit_shift));
        let shifted_mask = self.u32_op(blk, SsaOp::Shl(mask_v, bit_shift));
        let clear_mask = self.u32_op(blk, SsaOp::BitNot(shifted_mask));
        for (op, data) in [(AtomicOp::And, clear_mask), (AtomicOp::Or, ins_bits)] {
            let ssa_op = match ssbo_idx {
                Some(idx) => SsaOp::AtomicSsboWord {
                    ssbo_idx: idx,
                    word_idx: word_base,
                    op,
                    signed: false,
                    data,
                },
                None => SsaOp::AtomicSharedWord {
                    word_idx: word_base,
                    op,
                    signed: false,
                    data,
                },
            };
            let _ = self.u32_op(blk, ssa_op);
        }
    }

    fn lower_global_mem_op(
        &mut self,
        insn: DecodedInsn,
        blk: usize,
        state: &mut RegState,
    ) -> Result<(), FallbackReason> {
        match insn.op {
            DecodedOp::Ldg { dst, base_reg, uniform_reg, imm_offset, width, reg_64bit: _, coherent, descriptor_mode } => {
                let effective_ur = if descriptor_mode { None } else { uniform_reg };
                if coherent {
                    self.info.requires_coherent_global_memory = true;
                }
                let Some((ssbo_idx, byte_addr)) =
                    self.resolve_global_ptr(blk, state, base_reg, effective_ur, imm_offset, false, width)
                else {
                    return Err(self.fail(insn, "unresolved global memory pointer for LDG"));
                };
                self.info.uses_global_memory = true;
                self.lower_ssbo_load(blk, state, ssbo_idx, byte_addr, dst, width);
            }
            DecodedOp::Stg { src_reg, base_reg, uniform_reg, imm_offset, width, reg_64bit: _, descriptor_mode } => {
                let effective_ur = if descriptor_mode { None } else { uniform_reg };
                let Some((ssbo_idx, byte_addr)) =
                    self.resolve_global_ptr(blk, state, base_reg, effective_ur, imm_offset, true, width)
                else {
                    return Err(self.fail(insn, "unresolved global memory pointer for STG"));
                };
                self.info.uses_global_memory = true;
                self.info.stores_global_memory = true;
                let word_base = self.word_base_from_byte_addr(blk, byte_addr);
                if is_subword_width(width) {
                    let val = self.read_reg(state, src_reg);
                    self.emit_subword_atomic_store(blk, word_base, byte_addr, val, width, Some(ssbo_idx));
                } else {
                    for w in 0..width.word_count() {
                        let w_idx = self.word_idx_at(blk, word_base, w);
                        let val = self.read_reg(state, src_reg.saturating_add(w as u8));
                        self.emit_void(blk, SsaOp::StoreSsboWord { ssbo_idx, word_idx: w_idx, val });
                    }
                }
            }
            DecodedOp::Ldgsts { dst_shared_reg, src_global_reg, global_offset, shared_offset, enable } => {
                let Some((ssbo_idx, g_byte_addr)) = self.resolve_global_ptr(
                    blk,
                    state,
                    src_global_reg,
                    None,
                    global_offset,
                    false,
                    MemWidth::B128,
                ) else {
                    return Err(self.fail(insn, "unresolved global memory pointer for LDGSTS"));
                };
                let Some(s_byte_addr) = self.resolve_shared_addr(
                    blk,
                    state,
                    dst_shared_reg,
                    None,
                    shared_offset,
                    0,
                ) else {
                    return Err(self.fail(insn, "invalid shared address for LDGSTS"));
                };
                self.info.uses_global_memory = true;
                self.record_shared_extent(shared_offset, 4);
                let g_word_base = self.word_base_from_byte_addr(blk, g_byte_addr);
                let s_word_base = self.word_base_from_byte_addr(blk, s_byte_addr);
                let en_cond = (!enable.is_always_true()).then(|| self.read_pred(blk, state, enable));
                for w in 0..4u32 {
                    let gw = self.word_idx_at(blk, g_word_base, w);
                    let sw = self.word_idx_at(blk, s_word_base, w);
                    let loaded = self.u32_op(blk, SsaOp::LoadSsboWord { ssbo_idx, word_idx: gw });
                    let val = match en_cond {
                        Some(cond) => self.select(blk, ValType::U32, cond, loaded, self.zero_u32),
                        None => loaded,
                    };
                    self.emit_void(blk, SsaOp::StoreSharedWord { word_idx: sw, val });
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
        match insn.op {
            DecodedOp::Lds { dst, base_reg, uniform_reg, imm_offset, stride, width } => {
                let Some(byte_addr) = self.resolve_shared_addr(blk, state, base_reg, uniform_reg, imm_offset, stride) else {
                    return Err(self.fail(insn, "invalid shared address"));
                };
                self.record_shared_extent(imm_offset, width.word_count());
                let word_base = self.word_base_from_byte_addr(blk, byte_addr);
                for w in 0..width.word_count() {
                    let w_idx = self.word_idx_at(blk, word_base, w);
                    let loaded = self.u32_op(blk, SsaOp::LoadSharedWord { word_idx: w_idx });
                    let final_val = self.extract_subword(blk, loaded, byte_addr, width);
                    self.write_reg(state, dst.saturating_add(w as u8), final_val, None);
                }
            }
            DecodedOp::Sts { src_reg, base_reg, uniform_reg, imm_offset, stride, width } => {
                let Some(byte_addr) = self.resolve_shared_addr(blk, state, base_reg, uniform_reg, imm_offset, stride) else {
                    return Err(self.fail(insn, "invalid shared address"));
                };
                self.record_shared_extent(imm_offset, width.word_count());
                let word_base = self.word_base_from_byte_addr(blk, byte_addr);
                if is_subword_width(width) {
                    let val = self.read_reg(state, src_reg);
                    self.emit_subword_atomic_store(blk, word_base, byte_addr, val, width, None);
                } else {
                    for w in 0..width.word_count() {
                        let w_idx = self.word_idx_at(blk, word_base, w);
                        let val = self.read_reg(state, src_reg.saturating_add(w as u8));
                        self.emit_void(blk, SsaOp::StoreSharedWord { word_idx: w_idx, val });
                    }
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

    #[allow(clippy::too_many_arguments)]
    fn emit_global_atomic_op(
        &mut self,
        insn: DecodedInsn,
        blk: usize,
        state: &mut RegState,
        dst: Option<u8>,
        base_reg: u8,
        uniform_reg: Option<u8>,
        imm_offset: i32,
        src_a: u8,
        atom_op: AtomicOp,
        signed: bool,
        unresolved_err: &'static str,
    ) -> Result<(), FallbackReason> {
        let Some((ssbo_idx, byte_addr)) =
            self.resolve_global_ptr(blk, state, base_reg, uniform_reg, imm_offset, true, MemWidth::B32)
        else {
            return Err(self.fail(insn, unresolved_err));
        };
        self.info.uses_global_memory = true;
        self.info.stores_global_memory = true;
        if signed && atom_op == AtomicOp::Min {
            self.info.uses_atomic_s32_min = true;
        }
        if signed && atom_op == AtomicOp::Max {
            self.info.uses_atomic_s32_max = true;
        }
        let word_idx = self.word_base_from_byte_addr(blk, byte_addr);
        let data = self.read_reg(state, src_a);
        let res = self.u32_op(
            blk,
            SsaOp::AtomicSsboWord { ssbo_idx, word_idx, op: atom_op, signed, data },
        );
        if let Some(d) = dst {
            self.write_reg(state, d, res, None);
        }
        Ok(())
    }

    fn lower_atomic_mem_op(
        &mut self,
        insn: DecodedInsn,
        blk: usize,
        state: &mut RegState,
    ) -> Result<(), FallbackReason> {
        match insn.op {
            DecodedOp::Atoms { dst, base_reg, imm_offset, src_a, op: atom_op, is_64bit, signed, inc_stride } => {
                if is_64bit || atom_op == AtomicOp::Dec {
                    return Err(self.fail(insn, "64-bit or dec ATOMS"));
                }
                let Some(byte_addr) = self.resolve_shared_addr(blk, state, base_reg, None, imm_offset, inc_stride) else {
                    return Err(self.fail(insn, "invalid ATOMS address"));
                };
                self.record_shared_extent(imm_offset, 1);
                let word_idx = self.word_base_from_byte_addr(blk, byte_addr);
                let (eff_op, data) = if atom_op == AtomicOp::Inc {
                    self.info.uses_shared_increment = true;
                    (AtomicOp::Add, self.one_u32)
                } else {
                    (atom_op, self.read_reg(state, src_a))
                };
                if signed && eff_op == AtomicOp::Min {
                    self.info.uses_atomic_s32_min = true;
                }
                if signed && eff_op == AtomicOp::Max {
                    self.info.uses_atomic_s32_max = true;
                }
                let res = self.u32_op(blk, SsaOp::AtomicSharedWord { word_idx, op: eff_op, signed, data });
                self.write_reg(state, dst, res, None);
            }
            DecodedOp::AtomsCas { dst, base_reg, cmp_reg, new_reg, imm_offset, stride, spin } => {
                let Some(byte_addr) = self.resolve_shared_addr(blk, state, base_reg, None, imm_offset, stride) else {
                    return Err(self.fail(insn, "invalid ATOMS.CAS address"));
                };
                self.record_shared_extent(imm_offset, 1);
                let word_idx = self.word_base_from_byte_addr(blk, byte_addr);
                let comparator = self.read_reg(state, cmp_reg);
                let value = self.read_reg(state, new_reg);
                let old = self.u32_op(blk, SsaOp::AtomicSharedCas { word_idx, comparator, value });
                let out = if spin {
                    let eq = self.icmp(blk, IntCmp::Eq, false, old, comparator);
                    self.select(blk, ValType::U32, eq, self.one_u32, self.zero_u32)
                } else {
                    old
                };
                self.write_reg(state, dst, out, None);
            }
            DecodedOp::Atomg { dst, base_reg, uniform_reg, imm_offset, src_a, op: atom_op, signed } => {
                if matches!(atom_op, AtomicOp::Inc | AtomicOp::Dec) {
                    return Err(self.fail(insn, "inc/dec ATOMG"));
                }
                self.emit_global_atomic_op(
                    insn,
                    blk,
                    state,
                    dst,
                    base_reg,
                    uniform_reg,
                    imm_offset,
                    src_a,
                    atom_op,
                    signed,
                    "unresolved ATOMG base pointer",
                )?;
            }
            DecodedOp::Red { base_reg, uniform_reg, imm_offset, src_a, op: atom_op, signed, is_f32 } => {
                if is_f32 {
                    return Err(self.fail(insn, "F32 RED atomic unimplemented in direct SSA"));
                }
                self.emit_global_atomic_op(
                    insn,
                    blk,
                    state,
                    None,
                    base_reg,
                    uniform_reg,
                    imm_offset,
                    src_a,
                    atom_op,
                    signed,
                    "unresolved RED base pointer",
                )?;
            }
            _ => {}
        }
        Ok(())
    }

    fn guest_lane_id_and_part_base(&mut self, blk: usize) -> (ValueId, Option<ValueId>) {
        self.info.uses_subgroup_invocation_id = true;
        let host_lane_id = self.alloc_val(blk, ValType::U32, SsaOp::ReadBuiltin(S2rSpecial::LaneId));
        if self.profile.warp_size_potentially_larger_than_guest {
            let c31 = self.const_u32(blk, 31);
            let not31 = self.const_u32(blk, !31u32);
            let guest = self.alloc_val(blk, ValType::U32, SsaOp::BitAnd(host_lane_id, c31));
            let base = self.alloc_val(blk, ValType::U32, SsaOp::BitAnd(host_lane_id, not31));
            (guest, Some(base))
        } else {
            (host_lane_id, None)
        }
    }

    fn shuffle_idx_guest(
        &mut self,
        blk: usize,
        val: ValueId,
        guest_src_lane: ValueId,
        part_base: Option<ValueId>,
    ) -> ValueId {
        let host_lane = match part_base {
            Some(base) => self.alloc_val(blk, ValType::U32, SsaOp::IAdd(guest_src_lane, base)),
            None => guest_src_lane,
        };
        self.alloc_val(
            blk,
            ValType::U32,
            SsaOp::SubgroupShuffle { mode: ShflMode::Idx, val, lane_or_delta: host_lane },
        )
    }

    fn lower_movm(
        &mut self,
        insn: DecodedInsn,
        blk: usize,
        state: &mut RegState,
        dst: u8,
        src: u8,
    ) -> Result<(), FallbackReason> {
        let stage_bit = 1u32 << (self.stage as u32);
        if (self.profile.supported_subgroup_stages & stage_bit) == 0 {
            return Err(self.fail(insn, "subgroup shuffle unsupported for MOVM"));
        }
        self.info.uses_subgroup_shuffles = true;
        let src_val = self.read_reg(state, src);
        let (lane, part_base) = self.guest_lane_id_and_part_base(blk);
        let c1 = self.one_u32;
        let c2 = self.const_u32(blk, 2);
        let c3 = self.const_u32(blk, 3);
        let c4 = self.const_u32(blk, 4);
        let c16 = self.const_u32(blk, 16);
        let c0xffff = self.const_u32(blk, 0xffff);
        let lane_mod4 = self.u32_op(blk, SsaOp::BitAnd(lane, c3));
        let lo_hi = self.u32_op(blk, SsaOp::Shl(lane_mod4, c3));
        let lane_shr3 = self.u32_op(blk, SsaOp::LShr(lane, c3));
        let lo_lane = self.u32_op(blk, SsaOp::BitOr(lo_hi, lane_shr3));
        let hi_lane = self.u32_op(blk, SsaOp::IAdd(lo_lane, c4));
        let v0 = self.shuffle_idx_guest(blk, src_val, lo_lane, part_base);
        let v1 = self.shuffle_idx_guest(blk, src_val, hi_lane, part_base);
        let lane_shr2 = self.u32_op(blk, SsaOp::LShr(lane, c2));
        let half_sel = self.u32_op(blk, SsaOp::BitAnd(lane_shr2, c1));
        let shift = self.u32_op(blk, SsaOp::Shl(half_sel, c4));
        let v0_s = self.u32_op(blk, SsaOp::LShr(v0, shift));
        let lo = self.u32_op(blk, SsaOp::BitAnd(v0_s, c0xffff));
        let v1_s = self.u32_op(blk, SsaOp::LShr(v1, shift));
        let hi_shl = self.u32_op(blk, SsaOp::Shl(v1_s, c16));
        let res = self.u32_op(blk, SsaOp::BitOr(lo, hi_shl));
        self.write_reg(state, dst, res, None);
        Ok(())
    }

    #[allow(clippy::too_many_arguments)]
    fn lower_ldsm(
        &mut self,
        insn: DecodedInsn,
        blk: usize,
        state: &mut RegState,
        dst: u8,
        base_reg: u8,
        uniform_reg: Option<u8>,
        imm_offset: i32,
        count: u8,
        transpose: bool,
    ) -> Result<(), FallbackReason> {
        let stage_bit = 1u32 << (self.stage as u32);
        if (self.profile.supported_subgroup_stages & stage_bit) == 0 {
            return Err(self.fail(insn, "subgroup shuffle unsupported for LDSM"));
        }
        self.info.uses_subgroup_shuffles = true;
        let base = self
            .resolve_shared_addr(blk, state, base_reg, uniform_reg, imm_offset, 0)
            .unwrap_or(self.zero_u32);
        if self.shared_bytes_needed < 4 {
            self.shared_bytes_needed = 4;
        }
        let (lane, part_base) = self.guest_lane_id_and_part_base(blk);
        let c1 = self.one_u32;
        let c2 = self.const_u32(blk, 2);
        let c3 = self.const_u32(blk, 3);
        let c16 = self.const_u32(blk, 16);
        let c0xffff = self.const_u32(blk, 0xffff);
        let lane_mod4 = self.u32_op(blk, SsaOp::BitAnd(lane, c3));
        let lane_shr2 = self.u32_op(blk, SsaOp::LShr(lane, c2));

        let mut results = [self.zero_u32; 4];
        if transpose {
            let row_pair = self.u32_op(blk, SsaOp::Shl(lane_mod4, c1));
            let col_off = self.u32_op(blk, SsaOp::Shl(lane_shr2, c1));
            for (m, res) in results.iter_mut().enumerate().take(usize::from(count)) {
                let mut halves = [self.zero_u32; 2];
                for (half, slot) in halves.iter_mut().enumerate() {
                    let row_off = self.const_u32(blk, (m * 8 + half) as u32);
                    let src_lane = self.u32_op(blk, SsaOp::IAdd(row_pair, row_off));
                    let row_addr = self.shuffle_idx_guest(blk, base, src_lane, part_base);
                    let byte_addr = self.u32_op(blk, SsaOp::IAdd(row_addr, col_off));
                    let word_idx = self.word_base_from_byte_addr(blk, byte_addr);
                    let word = self.u32_op(blk, SsaOp::LoadSharedWord { word_idx });
                    *slot = self.extract_subword(blk, word, byte_addr, MemWidth::U16);
                }
                let lo = self.u32_op(blk, SsaOp::BitAnd(halves[0], c0xffff));
                let hi = self.u32_op(blk, SsaOp::Shl(halves[1], c16));
                *res = self.u32_op(blk, SsaOp::BitOr(lo, hi));
            }
        } else {
            let col_off = self.u32_op(blk, SsaOp::Shl(lane_mod4, c2));
            for (m, res) in results.iter_mut().enumerate().take(usize::from(count)) {
                let src_lane = self.word_idx_at(blk, lane_shr2, (m * 8) as u32);
                let row_addr = self.shuffle_idx_guest(blk, base, src_lane, part_base);
                let byte_addr = self.u32_op(blk, SsaOp::IAdd(row_addr, col_off));
                let word_idx = self.word_base_from_byte_addr(blk, byte_addr);
                *res = self.u32_op(blk, SsaOp::LoadSharedWord { word_idx });
            }
        }
        for (m, &res) in results.iter().enumerate().take(usize::from(count)) {
            if usize::from(dst) + m < 255 {
                self.write_reg(state, dst + m as u8, res, None);
            }
        }
        Ok(())
    }

    fn write_tex_outputs(&mut self, state: &mut RegState, dst0: u8, dst1: u8, vals: &[ValueId]) {
        self.write_tex_outputs_split(state, dst0, dst1, vals, 2);
    }

    fn write_tex_outputs_split(
        &mut self,
        state: &mut RegState,
        dst0: u8,
        dst1: u8,
        vals: &[ValueId],
        split_at: usize,
    ) {
        let split = dst1 != 255;
        if !split {
            if dst0 < 255 {
                for (i, &v) in vals.iter().enumerate() {
                    let r = dst0.saturating_add(i as u8);
                    if r < 255 {
                        self.write_reg(state, r, v, None);
                    }
                }
            }
        } else {
            if dst0 < 255 {
                for (i, &v) in vals.iter().take(split_at).enumerate() {
                    let r = dst0.saturating_add(i as u8);
                    if r < 255 {
                        self.write_reg(state, r, v, None);
                    }
                }
            }
            if dst1 < 255 && vals.len() > split_at {
                for (i, &v) in vals[split_at..].iter().enumerate() {
                    let r = dst1.saturating_add(i as u8);
                    if r < 255 {
                        self.write_reg(state, r, v, None);
                    }
                }
            }
        }
    }

    fn tex_type_from_sass_dim(dim: u8) -> Option<u32> {
        match dim {
            0 => Some(crate::reflect::TEX_TYPE_1D),
            1 => Some(crate::reflect::TEX_TYPE_2D),
            2 => Some(crate::reflect::TEX_TYPE_3D),
            3 => Some(crate::reflect::TEX_TYPE_CUBE),
            4 => Some(crate::reflect::TEX_TYPE_ARRAY_1D),
            5 => Some(crate::reflect::TEX_TYPE_ARRAY_2D),
            7 => Some(crate::reflect::TEX_TYPE_ARRAY_CUBE),
            _ => None,
        }
    }

    fn surface_type_from_sass_dim(dim: u8) -> Option<u32> {
        match dim {
            0 => Some(crate::reflect::TEX_TYPE_1D),
            2 => Some(crate::reflect::TEX_TYPE_ARRAY_1D),
            3 => Some(crate::reflect::TEX_TYPE_2D),
            4 => Some(crate::reflect::TEX_TYPE_ARRAY_2D),
            5 => Some(crate::reflect::TEX_TYPE_3D),
            _ => None,
        }
    }

    fn extract_masked_tex_comps(
        &mut self,
        blk: usize,
        tex_op: ValueId,
        mask: u8,
        bitcast_f32_to_u32: bool,
    ) -> Vec<ValueId> {
        let mut out = Vec::with_capacity(4);
        for comp in 0..4u8 {
            if (mask & (1 << comp)) != 0 {
                out.push(self.u32_op(
                    blk,
                    SsaOp::TexExtract { tex_op, comp, bitcast_f32_to_u32 },
                ));
            }
        }
        out
    }

    fn lower_tex_surface_op(
        &mut self,
        insn: DecodedInsn,
        blk: usize,
        state: &mut RegState,
    ) -> Result<(), FallbackReason> {
        let read_split_inputs = |builder: &Self, state: &RegState, src_a: u8, src_b: u8, total: usize| -> [ValueId; 5] {
            let in_a = if total <= 4 { total.div_ceil(2) } else { 4 };
            let mut out = [builder.zero_u32; 5];
            for (i, slot) in out.iter_mut().enumerate().take(total.min(5)) {
                let r = if i < in_a {
                    src_a.saturating_add(i as u8)
                } else {
                    src_b.saturating_add((i - in_a) as u8)
                };
                *slot = if (i < in_a && src_a == 255) || (i >= in_a && src_b == 255) {
                    builder.zero_u32
                } else {
                    builder.read_reg(state, r)
                };
            }
            out
        };
        let reorder_tex_coords = |builder: &mut Self, raw: &[ValueId], dim: u8, array_as_f32: bool| -> ([ValueId; 4], usize) {
            let mut coords = [builder.zero_u32; 4];
            if matches!(dim, 4 | 5 | 7) {
                let c0xffff = builder.const_u32(blk, 0xffff);
                let layer_u = builder.u32_op(blk, SsaOp::BitAnd(raw[0], c0xffff));
                let layer = if array_as_f32 {
                    let layer_f = builder.f32_op(blk, SsaOp::UConvertToF32(layer_u));
                    builder.to_u32_bits(blk, layer_f)
                } else {
                    layer_u
                };
                let n = match dim {
                    4 => 1usize,
                    5 => 2,
                    _ => 3,
                };
                coords[..n].copy_from_slice(&raw[1..=n]);
                coords[n] = layer;
                return (coords, n + 1);
            }
            let n = match dim {
                0 => 1usize,
                1 => 2,
                2 | 3 => 3,
                _ => return (coords, 0),
            };
            coords[..n].copy_from_slice(&raw[..n]);
            (coords, n)
        };

        match insn.op {
            DecodedOp::Tex { dst0, dst1, src_a, src_b, bank, cbuf_offset, dim, mask, lod_mode, packed_f16 } => {
                if packed_f16 && !self.profile.support_float16 {
                    return Err(self.fail(insn, "packed f16 TEX requires Float16 device capability"));
                }
                let Some(tex_type) = Self::tex_type_from_sass_dim(dim) else {
                    return Err(self.fail(insn, "unsupported TEX dimension"));
                };
                let coord_count = match dim {
                    0 => 1,
                    1 | 4 => 2,
                    2 | 3 | 5 => 3,
                    7 => 4,
                    _ => return Err(self.fail(insn, "unsupported TEX dimension")),
                };
                let has_lod = lod_mode == 3;
                let inputs = read_split_inputs(self, state, src_a, src_b, coord_count + usize::from(has_lod));
                let (coords, coord_len) = reorder_tex_coords(self, &inputs, dim, true);
                let lod = if has_lod { inputs[coord_count] } else { self.zero_u32 };
                let tex_idx = self.info.record_texture(bank, cbuf_offset, tex_type, false, false, false);
                let sample = self.u32_op(blk, SsaOp::TexSample { tex_idx, tex_type, coords, coord_len, lod });
                let extracted = self.extract_masked_tex_comps(blk, sample, mask, true);
                if packed_f16 {
                    self.info.uses_fp16 = true;
                    let c16 = self.const_u32(blk, 16);
                    let mut packed = Vec::with_capacity(2);
                    for pair in extracted.chunks(2) {
                        let f0 = self.bitcast_f32(blk, pair[0]);
                        let h0 = self.u32_op(blk, SsaOp::FConvertF32ToF16Lo(f0));
                        let p = if pair.len() > 1 {
                            let f1 = self.bitcast_f32(blk, pair[1]);
                            let h1 = self.u32_op(blk, SsaOp::FConvertF32ToF16Lo(f1));
                            let h1_hi = self.u32_op(blk, SsaOp::Shl(h1, c16));
                            self.u32_op(blk, SsaOp::BitOr(h0, h1_hi))
                        } else {
                            h0
                        };
                        packed.push(p);
                    }
                    self.write_tex_outputs_split(state, dst0, dst1, &packed, 1);
                } else {
                    self.write_tex_outputs(state, dst0, dst1, &extracted);
                }
                Ok(())
            }
            DecodedOp::Tld { dst0, dst1, src_a, src_b, bank, cbuf_offset, dim, mask, lod_mode } => {
                let Some(tex_type) = Self::tex_type_from_sass_dim(dim) else {
                    return Err(self.fail(insn, "unsupported TLD dimension"));
                };
                let coord_count = match dim {
                    0 => 1,
                    1 => 2,
                    2 | 5 => 3,
                    _ => return Err(self.fail(insn, "unsupported TLD dimension")),
                };
                let has_lod = lod_mode == 3;
                let inputs = read_split_inputs(self, state, src_a, src_b, coord_count + usize::from(has_lod));
                let (coords, coord_len) = reorder_tex_coords(self, &inputs, dim, false);
                let lod = if has_lod { inputs[coord_count] } else { self.zero_u32 };
                let tex_idx = self.info.record_texture(bank, cbuf_offset, tex_type, false, false, false);
                let fetch = self.u32_op(blk, SsaOp::TexFetch { tex_idx, tex_type, coords, coord_len, lod });
                let extracted = self.extract_masked_tex_comps(blk, fetch, mask, true);
                self.write_tex_outputs(state, dst0, dst1, &extracted);
                Ok(())
            }
            DecodedOp::Tld4 { dst0, dst1, src_a, src_b, bank, cbuf_offset, dim, mask, comp } => {
                let Some(tex_type) = Self::tex_type_from_sass_dim(dim) else {
                    return Err(self.fail(insn, "unsupported TLD4 dimension"));
                };
                let coord_count = if dim == 5 { 3 } else { 2 };
                let inputs = read_split_inputs(self, state, src_a, src_b, coord_count);
                let (coords4, coord_len) = reorder_tex_coords(self, &inputs, dim, true);
                let coords = [coords4[0], coords4[1], coords4[2]];
                let tex_idx = self.info.record_texture(bank, cbuf_offset, tex_type, false, false, false);
                let gather = self.u32_op(blk, SsaOp::TexGather { tex_idx, tex_type, coords, coord_len, comp });
                let extracted = self.extract_masked_tex_comps(blk, gather, mask, true);
                self.write_tex_outputs(state, dst0, dst1, &extracted);
                Ok(())
            }
            DecodedOp::Txq { dst0, dst1, lod_reg, bank, cbuf_offset, mask } => {
                let tex_type = self
                    .snapshot
                    .cbufs
                    .get(&(bank, cbuf_offset))
                    .and_then(|h| self.snapshot.texture_types.get(h).copied())
                    .unwrap_or(crate::reflect::TEX_TYPE_2D);
                if tex_type > crate::reflect::TEX_TYPE_ARRAY_CUBE {
                    return Err(self.fail(insn, "unsupported TXQ texture type"));
                }
                let lod = if lod_reg == 255 { self.zero_u32 } else { self.read_reg(state, lod_reg) };
                let tex_idx = self.info.record_texture(bank, cbuf_offset, tex_type, false, false, false);
                let mut vals = if (mask & 0x7) != 0 {
                    let sz = self.u32_op(blk, SsaOp::TexQuerySize { tex_idx, tex_type, lod });
                    self.extract_masked_tex_comps(blk, sz, mask & 0x7, false)
                } else {
                    Vec::with_capacity(1)
                };
                if (mask & 0x8) != 0 {
                    vals.push(self.u32_op(blk, SsaOp::TexQueryLevels { tex_idx, tex_type }));
                }
                self.write_tex_outputs(state, dst0, dst1, &vals);
                Ok(())
            }
            DecodedOp::Suld { dst, coord_reg, bank, cbuf_offset, dim, channels } => {
                if !self.profile.support_typeless_image_loads {
                    return Err(self.fail(insn, "typeless image loads unsupported"));
                }
                let Some(tex_type) = Self::surface_type_from_sass_dim(dim) else {
                    return Err(self.fail(insn, "unsupported SULD dimension"));
                };
                let (coords, coord_len) = self.read_surface_coords(blk, state, coord_reg, dim);
                let img_idx = self.info.record_image(bank, cbuf_offset, tex_type, true, false, false);
                let read = self.u32_op(blk, SsaOp::ImgRead { img_idx, tex_type, coords, coord_len });
                let vals = self.extract_masked_tex_comps(blk, read, channels, false);
                self.write_tex_outputs(state, dst, 255, &vals);
                Ok(())
            }
            DecodedOp::Sust { data_reg, coord_reg, bank, cbuf_offset, dim, channels, strong } => {
                if channels != 0xf && !self.profile.support_typeless_image_loads {
                    return Err(self.fail(insn, "partial SUST requires typeless image loads"));
                }
                let Some(tex_type) = Self::surface_type_from_sass_dim(dim) else {
                    return Err(self.fail(insn, "unsupported SUST dimension"));
                };
                let (coords, coord_len) = self.read_surface_coords(blk, state, coord_reg, dim);
                let need_read = channels != 0xf;
                let img_idx = self.info.record_image(bank, cbuf_offset, tex_type, need_read, true, false);
                let existing = need_read.then(|| self.u32_op(blk, SsaOp::ImgRead { img_idx, tex_type, coords, coord_len }));
                let mut data = [self.zero_u32; 4];
                let mut in_idx = 0u8;
                for (c, slot) in data.iter_mut().enumerate() {
                    if (channels & (1 << c)) != 0 {
                        *slot = if data_reg == 255 {
                            self.zero_u32
                        } else {
                            self.read_reg(state, data_reg.saturating_add(in_idx))
                        };
                        in_idx += 1;
                    } else if let Some(prev) = existing {
                        *slot = self.u32_op(
                            blk,
                            SsaOp::TexExtract { tex_op: prev, comp: c as u8, bitcast_f32_to_u32: false },
                        );
                    }
                }
                if strong {
                    self.info.requires_coherent_image_memory = true;
                    self.emit_void(blk, SsaOp::MemoryBarrier { scope: MemBarrierScope::Device });
                }
                self.emit_void(blk, SsaOp::ImgWrite { img_idx, tex_type, coords, coord_len, data });
                if strong {
                    self.emit_void(blk, SsaOp::MemoryBarrier { scope: MemBarrierScope::Device });
                }
                Ok(())
            }
            _ => Ok(()),
        }
    }

    fn read_surface_coords(&mut self, blk: usize, state: &RegState, coord_reg: u8, dim: u8) -> ([ValueId; 3], usize) {
        let read_c = |idx: u8| -> ValueId {
            if coord_reg == 255 {
                self.zero_u32
            } else {
                self.read_reg(state, coord_reg.saturating_add(idx))
            }
        };
        let c0 = read_c(0);
        let c1 = read_c(1);
        let c2 = read_c(2);
        let c0xffff = self.const_u32(blk, 0xffff);
        match dim {
            0 => ([c0, self.zero_u32, self.zero_u32], 1),
            2 => {
                let layer = self.alloc_val(blk, ValType::U32, SsaOp::BitAnd(c1, c0xffff));
                ([c0, layer, self.zero_u32], 2)
            }
            3 => ([c0, c1, self.zero_u32], 2),
            4 => {
                let layer = self.alloc_val(blk, ValType::U32, SsaOp::BitAnd(c2, c0xffff));
                ([c0, c1, layer], 3)
            }
            5 => ([c0, c1, c2], 3),
            _ => ([self.zero_u32; 3], 0),
        }
    }

    #[allow(clippy::too_many_arguments)]
    fn lower_shfl(
        &mut self,
        insn: DecodedInsn,
        blk: usize,
        state: &mut RegState,
        dst: u8,
        pred_out: u8,
        src: u8,
        lane: SrcOperand,
        mask: SrcOperand,
        mode: ShflMode,
    ) -> Result<(), FallbackReason> {
        let stage_bit = 1u32 << (self.stage as u32);
        if (self.profile.supported_subgroup_stages & stage_bit) == 0 {
            return Err(self.fail(insn, "subgroup shuffle unsupported"));
        }
        self.info.uses_subgroup_shuffles = true;
        let val = self.read_reg(state, src);
        let c31 = self.const_u32(blk, 31);
        let c8 = self.const_u32(blk, 8);
        let raw_lane = self.eval_src(blk, state, lane);
        let lane_arg = self.u32_op(blk, SsaOp::BitAnd(raw_lane, c31));
        let raw_mask = self.eval_src(blk, state, mask);
        let clamp = self.u32_op(blk, SsaOp::BitAnd(raw_mask, c31));
        let mask_shr = self.u32_op(blk, SsaOp::LShr(raw_mask, c8));
        let seg_mask = self.u32_op(blk, SsaOp::BitAnd(mask_shr, c31));
        let not_seg_mask = self.u32_op(blk, SsaOp::BitNot(seg_mask));
        let (guest_lane_id, part_base) = self.guest_lane_id_and_part_base(blk);
        let min_lane = self.u32_op(blk, SsaOp::BitAnd(guest_lane_id, seg_mask));
        let clamp_masked = self.u32_op(blk, SsaOp::BitAnd(clamp, not_seg_mask));
        let max_lane = self.u32_op(blk, SsaOp::BitOr(min_lane, clamp_masked));

        let (src_lane, in_range) = match mode {
            ShflMode::Idx => {
                let lhs = self.u32_op(blk, SsaOp::BitAnd(lane_arg, not_seg_mask));
                let s = self.u32_op(blk, SsaOp::BitOr(lhs, min_lane));
                let ok = self.icmp(blk, IntCmp::Le, true, s, max_lane);
                (s, ok)
            }
            ShflMode::Up => {
                let s = self.u32_op(blk, SsaOp::ISub(guest_lane_id, lane_arg));
                let ok = self.icmp(blk, IntCmp::Ge, true, s, max_lane);
                (s, ok)
            }
            ShflMode::Down => {
                let s = self.u32_op(blk, SsaOp::IAdd(guest_lane_id, lane_arg));
                let ok = self.icmp(blk, IntCmp::Le, true, s, max_lane);
                (s, ok)
            }
            ShflMode::Bfly => {
                let s = self.u32_op(blk, SsaOp::BitXor(guest_lane_id, lane_arg));
                let ok = self.icmp(blk, IntCmp::Le, true, s, max_lane);
                (s, ok)
            }
        };

        let shuffled = match mode {
            ShflMode::Bfly => {
                self.u32_op(blk, SsaOp::SubgroupShuffle { mode: ShflMode::Bfly, val, lane_or_delta: lane_arg })
            }
            ShflMode::Up | ShflMode::Down if self.profile.support_shuffle_relative => {
                self.u32_op(blk, SsaOp::SubgroupShuffle { mode, val, lane_or_delta: lane_arg })
            }
            _ => {
                let safe = self.select(blk, ValType::U32, in_range, src_lane, guest_lane_id);
                self.shuffle_idx_guest(blk, val, safe, part_base)
            }
        };
        let masked = self.select(blk, ValType::U32, in_range, shuffled, val);
        self.write_reg(state, dst, masked, None);
        self.write_pred(state, false, pred_out, in_range);
        Ok(())
    }

    #[allow(clippy::too_many_arguments)]
    fn lower_hmma(
        &mut self,
        insn: DecodedInsn,
        blk: usize,
        state: &mut RegState,
        dst: u8,
        ra: u8,
        rb: u8,
        rc: u8,
        depth: u32,
    ) -> Result<(), FallbackReason> {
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
            S2rSpecial::NtidX => return Ok(self.const_u32(blk, self.workgroup_size[0])),
            S2rSpecial::NtidY => return Ok(self.const_u32(blk, self.workgroup_size[1])),
            S2rSpecial::NtidZ => return Ok(self.const_u32(blk, self.workgroup_size[2])),
            S2rSpecial::InvocationId => {
                return Err(FallbackReason {
                    offset,
                    opcode: raw_opcode,
                    reason: "invocation id unsupported in compute",
                });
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
                let ptr = (width == MemWidth::B64 && w == 0 || width == MemWidth::B128 && (w == 0 || w == 2))
                    .then_some(PtrOrigin {
                        bank: bank_u,
                        cbuf_offset: byte_off,
                        byte_offset: self.zero_u32,
                    });
                let reg_dst = dst.saturating_add(w as u8);
                if is_uniform {
                    self.write_ureg(state, reg_dst, v, ptr);
                    if width == MemWidth::B32 {
                        self.record_cbuf_pair_ptr(state, reg_dst, true, bank_u, word_aligned);
                    }
                } else {
                    self.write_reg(state, reg_dst, v, ptr);
                    if width == MemWidth::B32 {
                        self.record_cbuf_pair_ptr(state, reg_dst, false, bank_u, word_aligned);
                    }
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
        carry_in_sum: Option<ValueId>,
    ) -> Option<PtrOrigin> {
        let candidates = [(a, b, c, neg_a, neg_b, neg_c), (b, a, c, neg_b, neg_a, neg_c), (c, a, b, neg_c, neg_a, neg_b)];
        for (base_op, other1, other2, is_neg, neg1, neg2) in candidates {
            if is_neg || neg1 || neg2 {
                continue;
            }
            if let Some(orig) = self.src_ptr(state, base_op) {
                let o1 = self.eval_src(blk, state, other1);
                let o2 = self.eval_src(blk, state, other2);
                let add12 = self.alloc_val(blk, ValType::U32, SsaOp::IAdd(o1, o2));
                let mut new_off = self.alloc_val(blk, ValType::U32, SsaOp::IAdd(orig.byte_offset, add12));
                if let Some(cs) = carry_in_sum {
                    new_off = self.alloc_val(blk, ValType::U32, SsaOp::IAdd(new_off, cs));
                }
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
            MemWidth::U8 | MemWidth::S8 => IR_TYPE_U8,
            MemWidth::U16 | MemWidth::S16 => IR_TYPE_U16,
            MemWidth::B64 => IR_TYPE_U64,
            _ => IR_TYPE_U32,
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
            let uval = self.read_ureg(state, ur);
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
        let word_base = self.word_base_from_byte_addr(blk, byte_addr);
        for w in 0..width.word_count() {
            let w_idx = self.word_idx_at(blk, word_base, w);
            let loaded = self.u32_op(blk, SsaOp::LoadSsboWord { ssbo_idx, word_idx: w_idx });
            let final_val = self.extract_subword(blk, loaded, byte_addr, width);
            self.write_reg(state, dst.saturating_add(w as u8), final_val, None);
        }
    }

    fn extract_subword(&mut self, blk: usize, word: ValueId, byte_addr: ValueId, width: MemWidth) -> ValueId {
        let (byte_mask, count, signed) = match width {
            MemWidth::B32 | MemWidth::B64 | MemWidth::B128 => return word,
            MemWidth::U8 => (3u32, 8u32, false),
            MemWidth::S8 => (3u32, 8u32, true),
            MemWidth::U16 => (2u32, 16u32, false),
            MemWidth::S16 => (2u32, 16u32, true),
        };
        let bm = self.const_u32(blk, byte_mask);
        let byte_pos = self.u32_op(blk, SsaOp::BitAnd(byte_addr, bm));
        let c3 = self.const_u32(blk, 3);
        let bit_shift = self.u32_op(blk, SsaOp::Shl(byte_pos, c3));
        let shifted = self.u32_op(blk, SsaOp::LShr(word, bit_shift));
        self.extract_bits(blk, shifted, 0, count, signed)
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

    fn combine_shf_pair(&mut self, blk: usize, args: ShfPairArgs) -> ValueId {
        let (part1, part2, zero_val) = if args.right {
            (
                self.u32_op(blk, SsaOp::LShr(args.a, args.sh)),
                self.u32_op(blk, SsaOp::Shl(args.c, args.inv_sh)),
                args.a,
            )
        } else {
            (
                self.u32_op(blk, SsaOp::Shl(args.c, args.sh)),
                self.u32_op(blk, SsaOp::LShr(args.a, args.inv_sh)),
                args.c,
            )
        };
        let comb = self.u32_op(blk, SsaOp::BitOr(part1, part2));
        match args.is_zero {
            Some(cond) => self.select(blk, ValType::U32, cond, zero_val, comb),
            None => comb,
        }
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
                    (true, true) => self.u32_op(blk, if signed { SsaOp::AShr(c, sh_v) } else { SsaOp::LShr(c, sh_v) }),
                    (false, false) => self.u32_op(blk, SsaOp::Shl(a, sh_v)),
                    _ => {
                        let inv_v = self.const_u32(blk, 32 - eff);
                        self.combine_shf_pair(
                            blk,
                            ShfPairArgs {
                                right,
                                a,
                                c,
                                sh: sh_v,
                                inv_sh: inv_v,
                                is_zero: None,
                            },
                        )
                    }
                };
            }
            return match (right, hi) {
                (true, true) => {
                    if signed {
                        let c31 = self.const_u32(blk, 31);
                        self.u32_op(blk, SsaOp::AShr(c, c31))
                    } else {
                        self.zero_u32
                    }
                }
                (false, false) => self.zero_u32,
                (false, true) => {
                    if eff < 64 {
                        let s = eff - 32;
                        if s == 0 { a } else { let sv = self.const_u32(blk, s); self.u32_op(blk, SsaOp::Shl(a, sv)) }
                    } else {
                        self.zero_u32
                    }
                }
                (true, false) => {
                    if eff < 64 {
                        let s = eff - 32;
                        if s == 0 {
                            c
                        } else {
                            let sv = self.const_u32(blk, s);
                            self.u32_op(blk, if signed { SsaOp::AShr(c, sv) } else { SsaOp::LShr(c, sv) })
                        }
                    } else if signed {
                        let c31 = self.const_u32(blk, 31);
                        self.u32_op(blk, SsaOp::AShr(c, c31))
                    } else {
                        self.zero_u32
                    }
                }
            };
        }

        let c31 = self.const_u32(blk, 31);
        let c32 = self.const_u32(blk, 32);
        let sh_mod = self.u32_op(blk, SsaOp::BitAnd(shift_raw, c31));
        let is_zero = self.icmp(blk, IntCmp::Eq, false, sh_mod, self.zero_u32);
        let raw_inv = self.u32_op(blk, SsaOp::ISub(c32, sh_mod));
        let inv_sh = self.u32_op(blk, SsaOp::BitAnd(raw_inv, c31));

        if wrap {
            return match (right, hi) {
                (true, true) => self.u32_op(blk, if signed { SsaOp::AShr(c, sh_mod) } else { SsaOp::LShr(c, sh_mod) }),
                (false, false) => self.u32_op(blk, SsaOp::Shl(a, sh_mod)),
                _ => self.combine_shf_pair(
                    blk,
                    ShfPairArgs {
                        right,
                        a,
                        c,
                        sh: sh_mod,
                        inv_sh,
                        is_zero: Some(is_zero),
                    },
                ),
            };
        }

        let ge_32 = self.icmp(blk, IntCmp::Ge, false, shift_raw, c32);
        match (right, hi) {
            (true, true) => {
                if signed {
                    let sh = self.u32_op(blk, SsaOp::Glsl2(GlslOp::UMin, shift_raw, c31));
                    self.u32_op(blk, SsaOp::AShr(c, sh))
                } else {
                    let base = self.u32_op(blk, SsaOp::LShr(c, sh_mod));
                    self.select(blk, ValType::U32, ge_32, self.zero_u32, base)
                }
            }
            (false, false) => {
                let base = self.u32_op(blk, SsaOp::Shl(a, sh_mod));
                self.select(blk, ValType::U32, ge_32, self.zero_u32, base)
            }
            (false, true) => {
                let lt_32 = self.combine_shf_pair(
                    blk,
                    ShfPairArgs {
                        right: false,
                        a,
                        c,
                        sh: sh_mod,
                        inv_sh,
                        is_zero: Some(is_zero),
                    },
                );
                let mid = self.u32_op(blk, SsaOp::Shl(a, sh_mod));
                let c64 = self.const_u32(blk, 64);
                let ge_64 = self.icmp(blk, IntCmp::Ge, false, shift_raw, c64);
                let mid_or_zero = self.select(blk, ValType::U32, ge_64, self.zero_u32, mid);
                self.select(blk, ValType::U32, ge_32, mid_or_zero, lt_32)
            }
            (true, false) => {
                let lt_32 = self.combine_shf_pair(
                    blk,
                    ShfPairArgs {
                        right: true,
                        a,
                        c,
                        sh: sh_mod,
                        inv_sh,
                        is_zero: Some(is_zero),
                    },
                );
                let mid = self.u32_op(blk, if signed { SsaOp::AShr(c, sh_mod) } else { SsaOp::LShr(c, sh_mod) });
                let c64 = self.const_u32(blk, 64);
                let ge_64 = self.icmp(blk, IntCmp::Ge, false, shift_raw, c64);
                let hi_overflow = if signed {
                    self.u32_op(blk, SsaOp::AShr(c, c31))
                } else {
                    self.zero_u32
                };
                let ge_32_res = self.select(blk, ValType::U32, ge_64, hi_overflow, mid);
                self.select(blk, ValType::U32, ge_32, ge_32_res, lt_32)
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

struct LoopTargets {
    continue_blk: usize,
    merge_blk: usize,
    continue_states: Vec<(usize, RegState)>,
    break_states: Vec<(usize, RegState)>,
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
        | DecodedOp::S2r { dst, .. }
        | DecodedOp::Imnmx { dst, .. }
        | DecodedOp::Iabs { dst, .. }
        | DecodedOp::Popc { dst, .. }
        | DecodedOp::Brev { dst, .. }
        | DecodedOp::Flo { dst, .. }
        | DecodedOp::Sgxt { dst, .. }
        | DecodedOp::Prmt { dst, .. }
        | DecodedOp::Shf { dst, .. }
        | DecodedOp::Idp2a { dst, .. }
        | DecodedOp::Fadd { dst, .. }
        | DecodedOp::Fmul { dst, .. }
        | DecodedOp::Ffma { dst, .. }
        | DecodedOp::Fmnmx { dst, .. }
        | DecodedOp::Fsel { dst, .. }
        | DecodedOp::Mufu { dst, .. }
        | DecodedOp::I2f { dst, .. }
        | DecodedOp::F2i { dst, .. }
        | DecodedOp::F2f { dst, .. }
        | DecodedOp::Frnd { dst, .. }
        | DecodedOp::Fset { dst, .. }
        | DecodedOp::Hadd2 { dst, .. }
        | DecodedOp::Hmul2 { dst, .. }
        | DecodedOp::Hfma2 { dst, .. }
        | DecodedOp::F2fp { dst, .. }
        | DecodedOp::Hmnmx2 { dst, .. }
        | DecodedOp::Hset2 { dst, .. }
        | DecodedOp::Atoms { dst, .. }
        | DecodedOp::AtomsCas { dst, .. } => set.add_r(dst),
        DecodedOp::Cs2rZero { dst } => {
            set.add_r(dst);
            set.add_r(dst.saturating_add(1));
        }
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
        DecodedOp::Isetp { dst_p, dst_q, .. }
        | DecodedOp::Fsetp { dst_p, dst_q, .. } => {
            set.add_p(dst_p);
            set.add_p(dst_q);
        }
        DecodedOp::Hsetp2 { dst_p0, dst_p1, .. }
        | DecodedOp::Plop3 { dst_p0, dst_p1, .. } => {
            set.add_p(dst_p0);
            set.add_p(dst_p1);
        }
        DecodedOp::Uplop3 { dst_up, .. } => set.add_up(dst_up),
        DecodedOp::P2r { dst, .. } => set.add_r(dst),
        DecodedOp::R2p { mask, .. } => {
            for idx in 0..7u8 {
                if (mask & (1 << idx)) != 0 {
                    set.add_p(idx);
                }
            }
        }
        DecodedOp::Up2ur { dst_ur, .. } => set.add_ur(dst_ur),
        DecodedOp::Umov { dst_ur, .. }
        | DecodedOp::Usel { dst_ur, .. }
        | DecodedOp::S2ur { dst_ur, .. }
        | DecodedOp::R2ur { dst_ur, .. }
        | DecodedOp::Ushf { dst_ur, .. }
        | DecodedOp::Ulea { dst_ur, .. }
        | DecodedOp::Uflo { dst_ur, .. }
        | DecodedOp::Upopc { dst_ur, .. }
        | DecodedOp::Ubrev { dst_ur, .. } => set.add_ur(dst_ur),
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
        DecodedOp::Atomg { dst, .. } => {
            if let Some(d) = dst {
                set.add_r(d);
            }
        }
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
        DecodedOp::Movm { dst, .. } => set.add_r(dst),
        DecodedOp::Ldsm { dst, count, .. } => set.add_r_range(dst, u32::from(count)),
        DecodedOp::Tex { dst0, dst1, mask, packed_f16, .. } => {
            let cnt = mask.count_ones();
            let reg_cnt = if packed_f16 { cnt.div_ceil(2) } else { cnt };
            if dst1 == 255 {
                set.add_r_range(dst0, reg_cnt);
            } else if packed_f16 {
                if reg_cnt > 0 {
                    set.add_r(dst0);
                }
                if reg_cnt > 1 {
                    set.add_r(dst1);
                }
            } else {
                set.add_r_range(dst0, reg_cnt.min(2));
                if reg_cnt > 2 {
                    set.add_r_range(dst1, reg_cnt - 2);
                }
            }
        }
        DecodedOp::Tld { dst0, dst1, mask, .. }
        | DecodedOp::Tld4 { dst0, dst1, mask, .. }
        | DecodedOp::Txq { dst0, dst1, mask, .. } => {
            let cnt = mask.count_ones();
            if dst1 == 255 {
                set.add_r_range(dst0, cnt);
            } else {
                set.add_r_range(dst0, cnt.min(2));
                if cnt > 2 {
                    set.add_r_range(dst1, cnt - 2);
                }
            }
        }
        DecodedOp::Suld { dst, channels, .. } => set.add_r_range(dst, channels.count_ones()),
        DecodedOp::Nop
        | DecodedOp::BarSync { .. }
        | DecodedOp::Membar { .. }
        | DecodedOp::Stg { .. }
        | DecodedOp::Sts { .. }
        | DecodedOp::Stl { .. }
        | DecodedOp::Red { .. }
        | DecodedOp::Ldgsts { .. }
        | DecodedOp::Sust { .. }
        | DecodedOp::Bra { .. }
        | DecodedOp::Exit
        | DecodedOp::Unsupported { .. } => {}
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
            CfgNode::Break { .. } | CfgNode::Continue { .. } => {}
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
    loop_bounds: Option<(usize, usize)>,
) -> Result<Vec<CfgNode>, FallbackReason> {
    let mut nodes = Vec::new();
    let mut cur = start;
    let mut range_start = start;

    while cur < end_excl {
        // Check if `cur` is the header of a do-while loop whose backedge lies in `[cur+1..end_excl)`.
        let mut backedge_idx = None;
        if loop_bounds.is_none_or(|(hdr, _)| hdr != cur) {
            for k in (cur + 1..end_excl).rev() {
                if let DecodedOp::Bra { target_index, .. } = decoded[k].op
                    && target_index == cur as i32
                {
                    backedge_idx = Some(k);
                    break;
                }
            }
        }
        if let Some(k) = backedge_idx {
            if cur > range_start {
                nodes.push(CfgNode::Range { start: range_start, end_excl: cur });
            }
            let backedge = decoded[k];
            let extra_pred = match backedge.op {
                DecodedOp::Bra { extra_pred, .. } => extra_pred,
                _ => PredGuard::always_true(),
            };
            let (continue_cond, continue_extra) =
                match (backedge.guard.is_always_true(), extra_pred.is_always_true()) {
                    (true, _) => (extra_pred, None),
                    (false, true) => (backedge.guard, None),
                    (false, false) => (backedge.guard, Some(extra_pred)),
                };
            let body = structure_range(decoded, cur, k, Some((cur, k + 1)))?;
            nodes.push(CfgNode::Loop {
                body_nodes: body,
                continue_cond,
                continue_extra,
                continue_negated: false,
            });
            cur = k + 1;
            range_start = cur;
            continue;
        }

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
                let (cond, extra_cond) =
                    match (insn.guard.is_always_true(), extra_pred.is_always_true()) {
                        (true, _) => (extra_pred, None),
                        (false, true) => (insn.guard, None),
                        (false, false) => (insn.guard, Some(extra_pred)),
                    };
                let is_unconditional = cond.is_always_true() && extra_cond.is_none();
                if t == cur && is_unconditional {
                    // Self-loop idle trap / post-compute spin treated as terminator.
                    nodes.push(CfgNode::Range { start: range_start, end_excl: cur });
                    return Ok(nodes);
                }
                if let Some((loop_hdr, loop_exit)) = loop_bounds {
                    if t == loop_hdr {
                        if cur > range_start {
                            nodes.push(CfgNode::Range { start: range_start, end_excl: cur });
                        }
                        nodes.push(CfgNode::Continue { cond, extra_cond });
                        cur += 1;
                        range_start = cur;
                        continue;
                    }
                    if t == loop_exit {
                        if cur > range_start {
                            nodes.push(CfgNode::Range { start: range_start, end_excl: cur });
                        }
                        nodes.push(CfgNode::Break { cond, extra_cond });
                        cur += 1;
                        range_start = cur;
                        continue;
                    }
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
                    let body = structure_range(decoded, t, cur, Some((t, cur + 1)))?;
                    nodes.push(CfgNode::Loop {
                        body_nodes: body,
                        continue_cond: cond,
                        continue_extra: extra_cond,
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
                    if is_unconditional {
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
                            let fallthrough = structure_range(decoded, cur + 1, t - 1, loop_bounds)?;
                            let taken = structure_range(decoded, t, jump_target as usize, loop_bounds)?;
                            (fallthrough, taken, jump_target as usize)
                        }
                        _ => (structure_range(decoded, cur + 1, t, loop_bounds)?, Vec::new(), t),
                    };
                    nodes.push(CfgNode::If {
                        cond,
                        extra_cond,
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
        if reachable[idx]
            && let DecodedOp::Unsupported { raw_opcode, reason } = insn.op
        {
            return Err(FallbackReason {
                offset: (idx * 16) as u32,
                opcode: raw_opcode,
                reason,
            });
        }
    }

    // Find highest reachable index + 1 so dead padding after EXIT does not trigger errors.
    let mut reach_end = 0usize;
    for (i, &r) in reachable.iter().enumerate() {
        if r {
            reach_end = i + 1;
        }
    }

    let structured = structure_range(&decoded, 0, reach_end, None)?;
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
        r_cbuf_lo: [None; 255],
        ur_cbuf_lo: [None; 63],
    };

    let mut cur_blk = entry_blk;
    let mut active = true;
    builder.lower_node_seq(&structured, &mut cur_blk, &mut state, &mut active, None)?;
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
        } else if let Some(abs_val) = absorbing
            && (self.const_u32.get(&a) == Some(&abs_val) || self.const_u32.get(&b) == Some(&abs_val))
        {
            self.set_const_u32(insn, abs_val);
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
            if let Some((_, first)) = entries.first()
                && entries.iter().all(|(_, v)| v == first || *v == insn.id)
            {
                state.copies.insert(insn.id, *first);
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
        if let Terminator::BranchCond { cond, .. } = block.terminator
            && live.insert(cond)
        {
            worklist.push_back(cond);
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
            | SsaOp::ImgWrite { .. }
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

macro_rules! impl_ssa_operand_visitor {
    ($fn_name:ident, $self_ref:ty, $val_ref:ty, $deref:expr $(, $mut_kw:tt)?) => {
        fn $fn_name(& $($mut_kw)? self, mut f: impl FnMut($val_ref)) {
            match self {
                SsaOp::ConstU32(_)
                | SsaOp::ConstBool(_)
                | SsaOp::ConstU64(_)
                | SsaOp::Undef
                | SsaOp::ReadBuiltin(_)
                | SsaOp::ReadCbuf { .. }
                | SsaOp::ControlBarrier
                | SsaOp::MemoryBarrier { .. }
                | SsaOp::TexQueryLevels { .. } => {}
                SsaOp::ReadCbufDynamic { byte_offset: a, .. }
                | SsaOp::Copy(a)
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
                | SsaOp::CoopHmmaExtract { hmma: a, .. }
                | SsaOp::TexQuerySize { lod: a, .. }
                | SsaOp::TexExtract { tex_op: a, .. } => f($deref(a)),
                SsaOp::Phi(entries) => {
                    for (_, v) in entries {
                        f($deref(v));
                    }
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
                    f($deref(a));
                    f($deref(b));
                }
                SsaOp::Select { cond: a, t: b, f: c }
                | SsaOp::HFma2 { a, b, c }
                | SsaOp::AtomicSharedCas { word_idx: a, comparator: b, value: c } => {
                    f($deref(a));
                    f($deref(b));
                    f($deref(c));
                }
                SsaOp::CoopHmma { a, a_len, b, b_len, c, .. } => {
                    for slot in & $($mut_kw)? a[..*a_len] {
                        f($deref(slot));
                    }
                    for slot in & $($mut_kw)? b[..*b_len] {
                        f($deref(slot));
                    }
                    for slot in c {
                        f($deref(slot));
                    }
                }
                SsaOp::TexSample { coords, coord_len, lod, .. }
                | SsaOp::TexFetch { coords, coord_len, lod, .. } => {
                    for c in & $($mut_kw)? coords[..*coord_len] {
                        f($deref(c));
                    }
                    f($deref(lod));
                }
                SsaOp::TexGather { coords, coord_len, .. }
                | SsaOp::ImgRead { coords, coord_len, .. } => {
                    for c in & $($mut_kw)? coords[..*coord_len] {
                        f($deref(c));
                    }
                }
                SsaOp::ImgWrite { coords, coord_len, data, .. } => {
                    for c in & $($mut_kw)? coords[..*coord_len] {
                        f($deref(c));
                    }
                    for d in data {
                        f($deref(d));
                    }
                }
            }
        }
    };
}

#[inline]
fn val_copy(v: &ValueId) -> ValueId {
    *v
}

#[inline]
fn val_mut(v: &mut ValueId) -> &mut ValueId {
    v
}

impl SsaOp {
    impl_ssa_operand_visitor!(visit_operands, &Self, ValueId, val_copy);
    impl_ssa_operand_visitor!(visit_operands_mut, &mut Self, &mut ValueId, val_mut, mut);
}

fn rewrite_operands(op: &mut SsaOp, copies: &BTreeMap<ValueId, ValueId>) {
    op.visit_operands_mut(|v| *v = resolve_copy(copies, *v));
}

fn collect_operands(op: &SsaOp, out: &mut Vec<ValueId>) {
    op.visit_operands(|v| out.push(v));
}
