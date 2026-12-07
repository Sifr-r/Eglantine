// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#![forbid(unsafe_code)]

/// A 128-bit Ampere (SM86) SASS instruction.
#[repr(C)]
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct Instruction {
    pub words: [u32; 4],
}

impl Instruction {
    #[inline]
    pub const fn new(words: [u32; 4]) -> Self {
        Self { words }
    }

    #[inline]
    pub const fn bits(&self, offset: u32, count: u32) -> u32 {
        if count == 0 {
            return 0;
        }
        let idx = (offset / 32) as usize;
        let mut bits = self.words[idx] as u64;
        if idx + 1 < self.words.len() {
            bits |= (self.words[idx + 1] as u64) << 32;
        }
        let mask = if count >= 64 {
            u64::MAX
        } else {
            (1u64 << count) - 1
        };
        ((bits >> (offset % 32)) & mask) as u32
    }

    #[inline]
    pub const fn sbits(&self, offset: u32, count: u32) -> i32 {
        let raw = self.bits(offset, count) as i32;
        if count == 0 || count >= 32 {
            return raw;
        }
        let shift = 32 - count;
        (raw << shift) >> shift
    }
}

/// Predicate register guard on every SM86 instruction (`bits(12, 4)`).
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct PredGuard {
    pub neg: bool,
    pub id: u8,
}

impl PredGuard {
    #[inline]
    pub const fn always_true() -> Self {
        Self { neg: false, id: 7 }
    }

    #[inline]
    pub const fn is_always_true(self) -> bool {
        !self.neg && self.id == 7
    }

    #[inline]
    pub const fn is_always_false(self) -> bool {
        self.neg && self.id == 7
    }
}

/// Remapped SM86 constant buffer bank (`bank == 24` aliases to `17`) and 16-bit byte offset.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash, PartialOrd, Ord)]
pub struct CbufRef {
    pub bank: u8,
    pub offset: u16,
}

/// Source operand decoded from SM86 orthogonal ALU encodings.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum SrcOperand {
    Zero,
    Reg(u8),
    UReg(u8),
    Imm32(u32),
    Cbuf(CbufRef),
}

impl SrcOperand {
    #[inline]
    pub const fn reg(id: u32) -> Self {
        if id == 255 {
            Self::Zero
        } else {
            Self::Reg(id as u8)
        }
    }

    #[inline]
    pub const fn ureg(id: u32) -> Self {
        if id >= 63 {
            Self::Zero
        } else {
            Self::UReg(id as u8)
        }
    }

    #[inline]
    const fn decode_ureg(id: u32) -> Option<Self> {
        if id == 63 || id == 255 {
            Some(Self::Zero)
        } else if id < 63 {
            Some(Self::UReg(id as u8))
        } else {
            None
        }
    }
}

/// Float operand with optional `abs` and `negate` modifiers.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct FloatSrc {
    pub op: SrcOperand,
    pub abs: bool,
    pub neg: bool,
}

/// Packed FP16x2 source operand (`swizzle`: 0=H0_H1, 1=F32_broadcast?, 2=H0_H0, 3=H1_H1).
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct HalfSrc {
    pub op: SrcOperand,
    pub swizzle: u8,
    pub abs: bool,
    pub neg: bool,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum S2rSpecial {
    LaneId,
    InvocationId,
    NtidX,
    NtidY,
    NtidZ,
    TidX,
    TidY,
    TidZ,
    CtaIdX,
    CtaIdY,
    CtaIdZ,
    LaneMaskEq,
    LaneMaskLt,
    LaneMaskLe,
    LaneMaskGt,
    LaneMaskGe,
    VariableRate,
    Unsupported(u8),
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum IntCmp {
    False,
    Lt,
    Eq,
    Le,
    Gt,
    Ne,
    Ge,
    True,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum BoolComb {
    And,
    Or,
    Xor,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum FloatCmp {
    False,
    Lt,
    Eq,
    Le,
    Gt,
    Ne,
    Ge,
    Num,
    Nan,
    Ltu,
    Equ,
    Leu,
    Gtu,
    Neu,
    Geu,
    True,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum MufuOp {
    CosTurns,
    SinTurns,
    Ex2,
    Lg2,
    Rcp,
    Rsq,
    Sqrt,
    Tanh,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum MemWidth {
    U8,
    S8,
    U16,
    S16,
    B32,
    B64,
    B128,
}

impl MemWidth {
    #[inline]
    pub const fn from_bits(bits: u32) -> Option<Self> {
        const TABLE: [MemWidth; 7] = [
            MemWidth::U8,
            MemWidth::S8,
            MemWidth::U16,
            MemWidth::S16,
            MemWidth::B32,
            MemWidth::B64,
            MemWidth::B128,
        ];
        if (bits as usize) < TABLE.len() {
            Some(TABLE[bits as usize])
        } else {
            None
        }
    }

    #[inline]
    pub const fn word_count(self) -> u32 {
        match self {
            Self::B64 => 2,
            Self::B128 => 4,
            _ => 1,
        }
    }
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum ShflMode {
    Idx,
    Up,
    Down,
    Bfly,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum VoteMode {
    All,
    Any,
    Eq,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum MemBarrierScope {
    Workgroup,
    Device,
    System,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum AtomicOp {
    Add,
    Min,
    Max,
    Inc,
    Dec,
    And,
    Or,
    Xor,
    Exch,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum DecodedOp {
    Nop,
    Exit,
    Bra {
        target_index: i32,
        extra_pred: PredGuard,
    },
    Mov {
        dst: u8,
        src: SrcOperand,
    },
    Umov {
        dst_ur: u8,
        src: SrcOperand,
    },
    Sel {
        dst: u8,
        a: SrcOperand,
        b: SrcOperand,
        pred: PredGuard,
    },
    Cs2rZero {
        dst: u8,
    },
    S2r {
        dst: u8,
        special: S2rSpecial,
    },
    S2ur {
        dst_ur: u8,
        special: S2rSpecial,
    },
    R2ur {
        dst_ur: u8,
        src: u8,
    },
    Iadd3 {
        dst: u8,
        a: SrcOperand,
        b: SrcOperand,
        c: SrcOperand,
        neg_a: bool,
        neg_b: bool,
        neg_c: bool,
        x_mode: bool,
        carry_in0: u8,
        carry_in1: u8,
        carry_out0: u8,
        carry_out1: u8,
    },
    Uiadd3 {
        dst_ur: u8,
        a: SrcOperand,
        b: SrcOperand,
        c: SrcOperand,
        neg_a: bool,
        neg_b: bool,
        x_mode: bool,
        carry_in: u8,
        carry_out: u8,
    },
    Imad {
        dst: u8,
        a: SrcOperand,
        b: SrcOperand,
        c: SrcOperand,
        neg_c: bool,
        signed: bool,
        hi: bool,
        wide: bool,
        x_mode: bool,
        carry_in: PredGuard,
        carry_out: u8,
    },
    Uimad {
        dst_ur: u8,
        a: SrcOperand,
        b: SrcOperand,
        c: SrcOperand,
        neg_c: bool,
        signed: bool,
        wide: bool,
    },
    Lea {
        dst: u8,
        a: SrcOperand,
        b: SrcOperand,
        c_hi: SrcOperand,
        scale: u8,
        hi: bool,
        neg_b: bool,
        x_mode: bool,
        carry_in: PredGuard,
        carry_out: u8,
    },
    Ulea {
        dst_ur: u8,
        a: SrcOperand,
        b: SrcOperand,
        scale: u8,
        hi: bool,
        neg_b: bool,
        x_mode: bool,
        carry_in: PredGuard,
    },
    Lop3 {
        dst: u8,
        a: SrcOperand,
        b: SrcOperand,
        c: SrcOperand,
        lut: u8,
        pred_out: u8,
    },
    Ulop3 {
        dst_ur: u8,
        a: SrcOperand,
        b: SrcOperand,
        c: SrcOperand,
        lut: u8,
        pred_out: u8,
    },
    Shf {
        dst: u8,
        a: SrcOperand,
        shift: SrcOperand,
        c: SrcOperand,
        right: bool,
        hi: bool,
        signed: bool,
        wrap: bool,
    },
    Ushf {
        dst_ur: u8,
        a: SrcOperand,
        shift: SrcOperand,
        c: SrcOperand,
        right: bool,
        hi: bool,
        signed: bool,
        wrap: bool,
    },
    Isetp {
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
    },
    Uisetp {
        dst_up: u8,
        a: SrcOperand,
        b: SrcOperand,
        cmp: IntCmp,
        signed: bool,
        comb: BoolComb,
        accum: PredGuard,
        extended: bool,
        low_pred: PredGuard,
    },
    Plop3 {
        dst_p0: u8,
        dst_p1: u8,
        p0: PredGuard,
        p1: PredGuard,
        p2: PredGuard,
        p2_uniform: bool,
        lut0: u8,
        lut1: u8,
    },
    Uplop3 {
        dst_up: u8,
        up0: PredGuard,
        up1: PredGuard,
        up2: PredGuard,
        lut: u8,
    },
    P2r {
        dst: u8,
        src: u8,
        mask: u8,
        byte_lane: u8,
    },
    R2p {
        src: u8,
        mask: u8,
        byte_lane: u8,
    },
    Up2ur {
        dst_ur: u8,
        mask: u8,
    },
    Usel {
        dst_ur: u8,
        a: SrcOperand,
        b: SrcOperand,
        pred: PredGuard,
    },
    Idp2a {
        dst: u8,
        a: u8,
        b: u8,
        c: u8,
        signed: bool,
    },
    Imnmx {
        dst: u8,
        a: SrcOperand,
        b: SrcOperand,
        pred_min: PredGuard,
        signed: bool,
    },
    Iabs {
        dst: u8,
        src: SrcOperand,
    },
    Popc {
        dst: u8,
        src: SrcOperand,
        inv: bool,
    },
    Upopc {
        dst_ur: u8,
        src: SrcOperand,
        inv: bool,
    },
    Brev {
        dst: u8,
        src: SrcOperand,
    },
    Ubrev {
        dst_ur: u8,
        src: SrcOperand,
    },
    Flo {
        dst: u8,
        src: SrcOperand,
        signed: bool,
        inv: bool,
        shamt: bool,
    },
    Uflo {
        dst_ur: u8,
        src: SrcOperand,
        shamt: bool,
    },
    Sgxt {
        dst: u8,
        src: SrcOperand,
        width: u32,
        signed: bool,
    },
    Prmt {
        dst: u8,
        a: SrcOperand,
        sel: u16,
        c: SrcOperand,
    },
    Fadd {
        dst: u8,
        a: FloatSrc,
        b: FloatSrc,
        sat: bool,
    },
    Fmul {
        dst: u8,
        a: FloatSrc,
        b: FloatSrc,
        sat: bool,
        scale: u8,
    },
    Ffma {
        dst: u8,
        a: FloatSrc,
        b: FloatSrc,
        c: FloatSrc,
        sat: bool,
    },
    Fmnmx {
        dst: u8,
        a: FloatSrc,
        b: FloatSrc,
        pred_min: PredGuard,
    },
    Fsel {
        dst: u8,
        a: FloatSrc,
        b: FloatSrc,
        pred: PredGuard,
    },
    Fsetp {
        dst_p: u8,
        dst_q: u8,
        a: FloatSrc,
        b: FloatSrc,
        cmp: FloatCmp,
        comb: BoolComb,
        accum: PredGuard,
    },
    Frnd {
        dst: u8,
        src: FloatSrc,
        round_mode: u8,
        sat: bool,
    },
    Fset {
        dst: u8,
        a: FloatSrc,
        b: FloatSrc,
        cmp: FloatCmp,
        logic: BoolComb,
        accum: PredGuard,
        bool_float: bool,
    },
    Mufu {
        dst: u8,
        src: SrcOperand,
        op: MufuOp,
        abs: bool,
        neg: bool,
        sat: bool,
        half: bool,
        half_lane: u8,
    },
    I2f {
        dst: u8,
        src: SrcOperand,
        src_signed: bool,
        src_bits: u8,
        byte_lane: u8,
        dst_f16: bool,
        abs: bool,
    },
    F2i {
        dst: u8,
        src: SrcOperand,
        dst_signed: bool,
        dst_bits: u8,
        src_f16: bool,
        half_lane: u8,
        abs: bool,
        neg: bool,
        round_mode: u8,
    },
    F2f {
        dst: u8,
        src: SrcOperand,
        src_bits: u8,
        dst_bits: u8,
        half_lane: u8,
        sat: bool,
        abs: bool,
        neg: bool,
    },
    Hadd2 {
        dst: u8,
        a: HalfSrc,
        b: HalfSrc,
        sat: bool,
        f32_out: bool,
    },
    Hmul2 {
        dst: u8,
        a: HalfSrc,
        b: HalfSrc,
        sat: bool,
    },
    Hfma2 {
        dst: u8,
        a: HalfSrc,
        b: HalfSrc,
        c: HalfSrc,
        sat: bool,
        relu: bool,
        h0_nh1: bool,
    },
    F2fp {
        dst: u8,
        a: FloatSrc,
        b: FloatSrc,
        merge: bool,
    },
    Hmnmx2 {
        dst: u8,
        a: HalfSrc,
        b: HalfSrc,
        pred_min: PredGuard,
    },
    Hset2 {
        dst: u8,
        a: HalfSrc,
        b: HalfSrc,
        cmp: FloatCmp,
        comb: BoolComb,
        accum: PredGuard,
        bool_float: bool,
    },
    Hsetp2 {
        dst_p0: u8,
        dst_p1: u8,
        a: HalfSrc,
        b: HalfSrc,
        cmp: FloatCmp,
        comb: BoolComb,
        accum: PredGuard,
    },
    Ldc {
        dst: u8,
        bank: u8,
        offset: u16,
        index_reg: Option<u8>,
        width: MemWidth,
    },
    Uldc {
        dst_ur: u8,
        bank: u8,
        offset: u16,
        index_reg: Option<u8>,
        width: MemWidth,
    },
    Ldg {
        dst: u8,
        base_reg: u8,
        uniform_reg: Option<u8>,
        imm_offset: i32,
        width: MemWidth,
        reg_64bit: bool,
        coherent: bool,
        descriptor_mode: bool,
    },
    Stg {
        src_reg: u8,
        base_reg: u8,
        uniform_reg: Option<u8>,
        imm_offset: i32,
        width: MemWidth,
        reg_64bit: bool,
        descriptor_mode: bool,
    },
    Lds {
        dst: u8,
        base_reg: u8,
        uniform_reg: Option<u8>,
        imm_offset: i32,
        stride: u8,
        width: MemWidth,
    },
    Sts {
        src_reg: u8,
        base_reg: u8,
        uniform_reg: Option<u8>,
        imm_offset: i32,
        stride: u8,
        width: MemWidth,
    },
    Ldl {
        dst: u8,
        base_reg: u8,
        offset: u32,
        width: MemWidth,
    },
    Stl {
        src_reg: u8,
        base_reg: u8,
        offset: u32,
        width: MemWidth,
    },
    Atoms {
        dst: u8,
        base_reg: u8,
        imm_offset: i32,
        src_a: u8,
        op: AtomicOp,
        is_64bit: bool,
        signed: bool,
        inc_stride: u8,
    },
    Red {
        base_reg: u8,
        uniform_reg: Option<u8>,
        imm_offset: i32,
        src_a: u8,
        op: AtomicOp,
        signed: bool,
        is_f32: bool,
    },
    Ldgsts {
        dst_shared_reg: u8,
        src_global_reg: u8,
        global_offset: i32,
        shared_offset: i32,
        enable: PredGuard,
    },
    AtomsCas {
        dst: u8,
        base_reg: u8,
        cmp_reg: u8,
        new_reg: u8,
        imm_offset: i32,
        stride: u8,
        spin: bool,
    },
    Atomg {
        dst: Option<u8>,
        base_reg: u8,
        uniform_reg: Option<u8>,
        imm_offset: i32,
        src_a: u8,
        op: AtomicOp,
        signed: bool,
    },
    Shfl {
        dst: u8,
        pred_out: u8,
        src: u8,
        lane: SrcOperand,
        mask: SrcOperand,
        mode: ShflMode,
    },
    Vote {
        dst_reg: u8,
        dst_uniform: bool,
        pred_out: u8,
        src_pred: PredGuard,
        mode: VoteMode,
    },
    BarSync {
        defer_blocking: bool,
    },
    Membar {
        scope: MemBarrierScope,
    },
    Hmma {
        dst: u8,
        ra: u8,
        rb: u8,
        rc: u8,
        depth: u32,
    },
    Movm {
        dst: u8,
        src: u8,
    },
    Ldsm {
        dst: u8,
        base_reg: u8,
        uniform_reg: Option<u8>,
        imm_offset: i32,
        count: u8,
        transpose: bool,
    },
    Tex {
        dst0: u8,
        dst1: u8,
        src_a: u8,
        src_b: u8,
        bank: u32,
        cbuf_offset: u32,
        dim: u8,
        mask: u8,
        lod_mode: u8,
        packed_f16: bool,
    },
    Tld {
        dst0: u8,
        dst1: u8,
        src_a: u8,
        src_b: u8,
        bank: u32,
        cbuf_offset: u32,
        dim: u8,
        mask: u8,
        lod_mode: u8,
    },
    Tld4 {
        dst0: u8,
        dst1: u8,
        src_a: u8,
        src_b: u8,
        bank: u32,
        cbuf_offset: u32,
        dim: u8,
        mask: u8,
        comp: u8,
    },
    Txq {
        dst0: u8,
        dst1: u8,
        lod_reg: u8,
        bank: u32,
        cbuf_offset: u32,
        mask: u8,
    },
    Suld {
        dst: u8,
        coord_reg: u8,
        bank: u32,
        cbuf_offset: u32,
        dim: u8,
        channels: u8,
    },
    Sust {
        data_reg: u8,
        coord_reg: u8,
        bank: u32,
        cbuf_offset: u32,
        dim: u8,
        channels: u8,
        strong: bool,
    },
    Unsupported {
        raw_opcode: u32,
        reason: &'static str,
    },
}

/// Complete decoded SM86 instruction with execution predicate guard.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct DecodedInsn {
    pub index: usize,
    pub raw_opcode: u32,
    pub guard: PredGuard,
    pub op: DecodedOp,
}

#[inline]
fn bank_from_insn(insn: &Instruction) -> Option<u8> {
    let raw = insn.bits(54, 5);
    let mapped = if raw == 24 { 17 } else { raw };
    if mapped < 18 {
        Some(mapped as u8)
    } else {
        None
    }
}

#[inline]
fn cbuf_from_insn(insn: &Instruction) -> Option<CbufRef> {
    if insn.bits(91, 1) != 0 {
        return None;
    }
    let bank = bank_from_insn(insn)?;
    let offset = insn.bits(38, 16) as u16;
    if (offset & 3) != 0 {
        return None;
    }
    Some(CbufRef { bank, offset })
}

#[inline]
fn parse_guard(bits: u32) -> PredGuard {
    PredGuard {
        neg: (bits & 8) != 0,
        id: (bits & 7) as u8,
    }
}

fn decode_alu_operand(insn: &Instruction, which: u32) -> Option<(SrcOperand, bool, bool)> {
    let form = insn.bits(9, 3);
    if which == 0 {
        let reg = insn.bits(24, 8);
        let abs = insn.bits(73, 1) != 0;
        let neg = insn.bits(72, 1) != 0;
        return Some((SrcOperand::reg(reg), abs, neg));
    }
    if !(1..=7).contains(&form) {
        return None;
    }
    let wide = if which == 1 {
        matches!(form, 4..=6)
    } else {
        matches!(form, 2 | 3 | 7)
    };
    if wide {
        let abs = insn.bits(62, 1) != 0;
        let neg = insn.bits(63, 1) != 0;
        match form {
            2 | 4 => Some((SrcOperand::Imm32(insn.words[1]), false, false)),
            3 | 5 => Some((SrcOperand::Cbuf(cbuf_from_insn(insn)?), abs, neg)),
            6 | 7 => Some((SrcOperand::decode_ureg(insn.bits(32, 8))?, abs, neg)),
            _ => None,
        }
    } else {
        let upper = if which == 1 {
            matches!(form, 2 | 3 | 7)
        } else {
            true
        };
        let reg = insn.bits(if upper { 64 } else { 32 }, 8);
        let abs = insn.bits(if upper { 74 } else { 62 }, 1) != 0;
        let neg = insn.bits(if upper { 75 } else { 63 }, 1) != 0;
        Some((SrcOperand::reg(reg), abs, neg))
    }
}

fn decode_src(insn: &Instruction, which: u32, err: &'static str) -> Result<SrcOperand, &'static str> {
    decode_alu_operand(insn, which).map(|(op, _, _)| op).ok_or(err)
}

fn decode_float_src(insn: &Instruction, which: u32, err: &'static str) -> Result<FloatSrc, &'static str> {
    decode_alu_operand(insn, which)
        .map(|(op, abs, neg)| FloatSrc { op, abs, neg })
        .ok_or(err)
}

fn decode_uniform_src_b(
    insn: &Instruction,
    form: u32,
    cbuf_err: &'static str,
    reg_err: &'static str,
) -> Result<SrcOperand, &'static str> {
    match form {
        4 => Ok(SrcOperand::Imm32(insn.words[1])),
        5 => Ok(SrcOperand::Cbuf(cbuf_from_insn(insn).ok_or(cbuf_err)?)),
        _ => SrcOperand::decode_ureg(insn.bits(32, 8)).ok_or(reg_err),
    }
}

fn decode_conv_src(
    insn: &Instruction,
    form: u32,
    cbuf_err: &'static str,
    reg_err: &'static str,
) -> Result<SrcOperand, &'static str> {
    match form {
        4 => Ok(SrcOperand::Imm32(insn.words[1])),
        5 => Ok(SrcOperand::Cbuf(cbuf_from_insn(insn).ok_or(cbuf_err)?)),
        6 => SrcOperand::decode_ureg(insn.bits(32, 8)).ok_or(reg_err),
        _ => Ok(SrcOperand::reg(insn.bits(32, 8))),
    }
}

fn decode_half_operand(insn: &Instruction, which: u32) -> Option<HalfSrc> {
    if which == 0 {
        return Some(HalfSrc {
            op: SrcOperand::reg(insn.bits(24, 8)),
            swizzle: insn.bits(74, 2) as u8,
            abs: insn.bits(73, 1) != 0,
            neg: insn.bits(72, 1) != 0,
        });
    }
    let form = insn.bits(9, 3);
    if !(1..=7).contains(&form) {
        return None;
    }
    if form == 6 || (which == 2 && form == 7) {
        // Uniform register source forms are not valid GPR HalfSrcs.
        return None;
    }
    let wide = if which == 1 {
        form == 4 || form == 5
    } else {
        form == 2 || form == 3
    };
    if wide {
        let immediate = form == 2 || form == 4;
        if immediate {
            return Some(HalfSrc {
                op: SrcOperand::Imm32(insn.words[1]),
                swizzle: 0,
                abs: false,
                neg: false,
            });
        }
        Some(HalfSrc {
            op: SrcOperand::Cbuf(cbuf_from_insn(insn)?),
            swizzle: insn.bits(60, 2) as u8,
            abs: insn.bits(62, 1) != 0,
            neg: insn.bits(63, 1) != 0,
        })
    } else {
        let upper = which == 2 || form == 2 || form == 3;
        let reg = insn.bits(if upper { 64 } else { 32 }, 8);
        Some(HalfSrc {
            op: SrcOperand::reg(reg),
            swizzle: insn.bits(if upper { 81 } else { 60 }, 2) as u8,
            abs: insn.bits(if upper { 83 } else { 62 }, 1) != 0,
            neg: insn.bits(if upper { 84 } else { 63 }, 1) != 0,
        })
    }
}

fn decode_int_cmp(bits: u32) -> Option<IntCmp> {
    const TABLE: [IntCmp; 8] = [
        IntCmp::False,
        IntCmp::Lt,
        IntCmp::Eq,
        IntCmp::Le,
        IntCmp::Gt,
        IntCmp::Ne,
        IntCmp::Ge,
        IntCmp::True,
    ];
    TABLE.get(bits as usize).copied()
}

fn decode_float_cmp(bits: u32) -> Option<FloatCmp> {
    const TABLE: [FloatCmp; 16] = [
        FloatCmp::False,
        FloatCmp::Lt,
        FloatCmp::Eq,
        FloatCmp::Le,
        FloatCmp::Gt,
        FloatCmp::Ne,
        FloatCmp::Ge,
        FloatCmp::Num,
        FloatCmp::Nan,
        FloatCmp::Ltu,
        FloatCmp::Equ,
        FloatCmp::Leu,
        FloatCmp::Gtu,
        FloatCmp::Neu,
        FloatCmp::Geu,
        FloatCmp::True,
    ];
    TABLE.get(bits as usize).copied()
}

fn decode_bool_comb(bits: u32) -> Option<BoolComb> {
    const TABLE: [BoolComb; 3] = [BoolComb::And, BoolComb::Or, BoolComb::Xor];
    TABLE.get(bits as usize).copied()
}

fn decode_special(special: u32) -> S2rSpecial {
    match special {
        0 => S2rSpecial::LaneId,
        17 => S2rSpecial::InvocationId,
        29 => S2rSpecial::NtidX,
        30 => S2rSpecial::NtidY,
        31 => S2rSpecial::NtidZ,
        33 => S2rSpecial::TidX,
        34 => S2rSpecial::TidY,
        35 => S2rSpecial::TidZ,
        37 => S2rSpecial::CtaIdX,
        38 => S2rSpecial::CtaIdY,
        39 => S2rSpecial::CtaIdZ,
        56 => S2rSpecial::LaneMaskEq,
        57 => S2rSpecial::LaneMaskLt,
        58 => S2rSpecial::LaneMaskLe,
        59 => S2rSpecial::LaneMaskGt,
        60 => S2rSpecial::LaneMaskGe,
        132 => S2rSpecial::VariableRate,
        other => S2rSpecial::Unsupported(other as u8),
    }
}

fn decode_atomic_op(bits: u32) -> Option<AtomicOp> {
    const TABLE: [AtomicOp; 9] = [
        AtomicOp::Add,
        AtomicOp::Min,
        AtomicOp::Max,
        AtomicOp::Inc,
        AtomicOp::Dec,
        AtomicOp::And,
        AtomicOp::Or,
        AtomicOp::Xor,
        AtomicOp::Exch,
    ];
    TABLE.get(bits as usize).copied()
}

fn decode_mufu_op(bits: u32) -> Option<MufuOp> {
    const TABLE: [Option<MufuOp>; 10] = [
        Some(MufuOp::CosTurns),
        Some(MufuOp::SinTurns),
        Some(MufuOp::Ex2),
        Some(MufuOp::Lg2),
        Some(MufuOp::Rcp),
        Some(MufuOp::Rsq),
        None,
        None,
        Some(MufuOp::Sqrt),
        Some(MufuOp::Tanh),
    ];
    TABLE.get(bits as usize).copied().flatten()
}

/// Decodes a slice of 128-bit SM86 native instructions into structured `DecodedInsn`s.
pub fn decode_program(code: &[Instruction]) -> Vec<DecodedInsn> {
    code.iter().enumerate().map(|(i, insn)| decode_insn(i, insn)).collect()
}

/// Decodes one 128-bit SM86 instruction at instruction index `index`.
pub fn decode_insn(index: usize, insn: &Instruction) -> DecodedInsn {
    let raw_opcode = insn.bits(0, 12);
    let pred_bits = insn.bits(12, 4);
    if pred_bits == 15 {
        return DecodedInsn {
            index,
            raw_opcode,
            guard: PredGuard::always_true(),
            op: DecodedOp::Nop,
        };
    }
    let guard = parse_guard(pred_bits);
    let op = decode_op(index, insn, raw_opcode)
        .unwrap_or_else(|reason| DecodedOp::Unsupported { raw_opcode, reason });
    DecodedInsn {
        index,
        raw_opcode,
        guard,
        op,
    }
}

fn decode_op(index: usize, insn: &Instruction, raw_opcode: u32) -> Result<DecodedOp, &'static str> {
    let dst = insn.bits(16, 8) as u8;
    let unif_dst = dst & 63;
    let form = insn.bits(9, 3);

    Ok(match raw_opcode {
        // Control flow & no-ops
        0x918 | 0x91a | 0x9ab | 0x941 | 0x945 | 0x348 | 0x948 | 0x946 | 0x9af => DecodedOp::Nop,
        0x94d => DecodedOp::Exit,
        0x947 => {
            let mode = insn.bits(32, 2);
            if mode == 2 {
                return Ok(DecodedOp::Nop);
            }
            let uniform_bra = mode == 3 && insn.bits(91, 1) != 0;
            if (mode != 0 && !uniform_bra) || (mode == 0 && insn.bits(91, 1) != 0) {
                return Err("unsupported BRA mode");
            }
            let extra_pred = parse_guard(insn.bits(87, 4));
            let raw = ((insn.words[1] & !3u32) as u64) | (((insn.words[2] & 0x3_ffffu32) as u64) << 32);
            let rel_bytes = ((raw << 14) as i64) >> 14;
            let target_bytes = (index as i64) * 16 + 16 + rel_bytes;
            if target_bytes < 0 || target_bytes % 16 != 0 {
                return Err("unaligned BRA target");
            }
            let Ok(target_index) = i32::try_from(target_bytes / 16) else {
                return Err("BRA target index overflow");
            };
            DecodedOp::Bra {
                target_index,
                extra_pred,
            }
        }

        // Moves & Special registers
        0x202 | 0x802 | 0xa02 | 0xc02 => DecodedOp::Mov {
            dst,
            src: decode_src(insn, 1, "invalid MOV source")?,
        },
        0x282 | 0x882 | 0xc82 | 0xa82 => {
            if unif_dst == 63 {
                return Ok(DecodedOp::Nop);
            }
            DecodedOp::Umov {
                dst_ur: unif_dst,
                src: decode_uniform_src_b(insn, form, "invalid UMOV cbuf", "invalid UMOV uniform register")?,
            }
        }
        0x287 | 0x887 | 0xa87 => {
            if unif_dst == 63 {
                return Ok(DecodedOp::Nop);
            }
            DecodedOp::Usel {
                dst_ur: unif_dst,
                a: SrcOperand::decode_ureg(insn.bits(24, 8)).ok_or("invalid USEL a")?,
                b: decode_uniform_src_b(insn, form, "invalid USEL cbuf", "invalid USEL b")?,
                pred: parse_guard(insn.bits(87, 4)),
            }
        }
        0x207 | 0x807 | 0xa07 | 0xc07 => DecodedOp::Sel {
            dst,
            a: decode_src(insn, 0, "invalid SEL source a")?,
            b: decode_src(insn, 1, "invalid SEL source b")?,
            pred: parse_guard(insn.bits(87, 4)),
        },
        0x805 => {
            if insn.bits(72, 8) == 255 {
                DecodedOp::Cs2rZero { dst }
            } else {
                return Err("unsupported CS2R register");
            }
        }
        0x919 => DecodedOp::S2r {
            dst,
            special: decode_special(insn.bits(72, 8)),
        },
        0x9c3 => DecodedOp::S2ur {
            dst_ur: unif_dst,
            special: decode_special(insn.bits(72, 8)),
        },
        0x2c2 | 0x3c2 => DecodedOp::R2ur {
            dst_ur: unif_dst,
            src: insn.bits(24, 8) as u8,
        },

        // Integer & Bitwise ALU
        0x210 | 0x810 | 0xa10 | 0xc10 => DecodedOp::Iadd3 {
            dst,
            a: decode_src(insn, 0, "invalid IADD3 a")?,
            b: decode_src(insn, 1, "invalid IADD3 b")?,
            c: decode_src(insn, 2, "invalid IADD3 c")?,
            neg_a: insn.bits(72, 1) != 0,
            neg_b: raw_opcode != 0x810 && insn.bits(63, 1) != 0,
            neg_c: insn.bits(75, 1) != 0,
            x_mode: insn.bits(74, 1) != 0,
            carry_in0: insn.bits(87, 4) as u8,
            carry_in1: insn.bits(77, 4) as u8,
            carry_out0: insn.bits(81, 3) as u8,
            carry_out1: insn.bits(84, 3) as u8,
        },
        0x290 | 0x890 | 0xa90 => DecodedOp::Uiadd3 {
            dst_ur: unif_dst,
            a: SrcOperand::decode_ureg(insn.bits(24, 8)).ok_or("invalid UIADD3 a")?,
            b: decode_uniform_src_b(insn, form, "invalid UIADD3 cbuf", "invalid UIADD3 b")?,
            c: SrcOperand::decode_ureg(insn.bits(64, 8)).ok_or("invalid UIADD3 c")?,
            neg_a: insn.bits(72, 1) != 0,
            neg_b: raw_opcode != 0x890 && insn.bits(63, 1) != 0,
            x_mode: insn.bits(74, 1) != 0,
            carry_in: insn.bits(87, 4) as u8,
            carry_out: insn.bits(81, 3) as u8,
        },
        0x224 | 0x424 | 0x624 | 0x824 | 0xa24 | 0xc24 | 0xe24 | 0x225 | 0x227 | 0x425 | 0x625
        | 0x825 | 0x827 | 0xa25 | 0xa27 => {
            let low = raw_opcode & 0xff;
            let neg_c = if matches!(form, 3 | 7) {
                insn.bits(63, 1) != 0
            } else if form != 2 {
                insn.bits(75, 1) != 0
            } else {
                false
            };
            DecodedOp::Imad {
                dst,
                a: decode_src(insn, 0, "invalid IMAD a")?,
                b: decode_src(insn, 1, "invalid IMAD b")?,
                c: decode_src(insn, 2, "invalid IMAD c")?,
                neg_c,
                signed: insn.bits(73, 1) != 0,
                hi: low == 0x27,
                wide: low == 0x25,
                x_mode: insn.bits(74, 1) != 0,
                carry_in: parse_guard(insn.bits(87, 4)),
                carry_out: insn.bits(81, 3) as u8,
            }
        }
        0x2a4 | 0x4a4 | 0x8a4 | 0xaa4 | 0x2a5 | 0x8a5 => {
            let a = SrcOperand::decode_ureg(insn.bits(24, 8)).ok_or("invalid UIMAD a")?;
            let wide = (raw_opcode & 0xff) == 0xa5;
            let imm_b = raw_opcode == 0x8a4 || raw_opcode == 0x8a5 || form == 4;
            let cbuf_b = raw_opcode == 0xaa4;
            let imm_c = form == 2;
            let b = if imm_b {
                SrcOperand::Imm32(insn.words[1])
            } else if cbuf_b {
                SrcOperand::Cbuf(cbuf_from_insn(insn).ok_or("invalid UIMAD cbuf")?)
            } else {
                SrcOperand::decode_ureg(insn.bits(if imm_c { 64 } else { 32 }, 8))
                    .ok_or("invalid UIMAD b")?
            };
            let c = if imm_c {
                SrcOperand::Imm32(insn.words[1])
            } else {
                SrcOperand::decode_ureg(insn.bits(64, 8)).ok_or("invalid UIMAD c")?
            };
            DecodedOp::Uimad {
                dst_ur: unif_dst,
                a,
                b,
                c,
                neg_c: insn.bits(75, 1) != 0,
                signed: insn.bits(73, 1) != 0,
                wide,
            }
        }
        0x211 | 0x811 | 0xa11 | 0xc11 => DecodedOp::Lea {
            dst,
            a: decode_src(insn, 0, "invalid LEA a")?,
            b: decode_src(insn, 1, "invalid LEA b")?,
            c_hi: decode_src(insn, 2, "invalid LEA c")?,
            scale: insn.bits(75, 5) as u8,
            hi: insn.bits(80, 1) != 0,
            neg_b: raw_opcode != 0x811 && insn.bits(63, 1) != 0,
            x_mode: insn.bits(74, 1) != 0,
            carry_in: parse_guard(insn.bits(87, 4)),
            carry_out: insn.bits(81, 3) as u8,
        },
        0x291 | 0x891 | 0xa91 => DecodedOp::Ulea {
            dst_ur: unif_dst,
            a: SrcOperand::decode_ureg(insn.bits(24, 8)).ok_or("invalid ULEA a")?,
            b: decode_uniform_src_b(insn, form, "invalid ULEA cbuf", "invalid ULEA b")?,
            scale: insn.bits(75, 5) as u8,
            hi: insn.bits(80, 1) != 0,
            neg_b: raw_opcode != 0x891 && insn.bits(63, 1) != 0,
            x_mode: insn.bits(74, 1) != 0,
            carry_in: parse_guard(insn.bits(87, 4)),
        },
        0x226 => {
            if (insn.words[2] & !0xffu32) != 0x1000 {
                return Err("unsupported IDP2A mode");
            }
            DecodedOp::Idp2a {
                dst,
                a: insn.bits(24, 8) as u8,
                b: insn.bits(32, 8) as u8,
                c: insn.bits(64, 8) as u8,
                signed: insn.bits(73, 1) != 0,
            }
        }
        0x212 | 0x812 | 0xa12 | 0xc12 => DecodedOp::Lop3 {
            dst,
            a: decode_src(insn, 0, "invalid LOP3 a")?,
            b: decode_src(insn, 1, "invalid LOP3 b")?,
            c: decode_src(insn, 2, "invalid LOP3 c")?,
            lut: insn.bits(72, 8) as u8,
            pred_out: insn.bits(81, 3) as u8,
        },
        0x292 | 0x892 | 0xa92 => DecodedOp::Ulop3 {
            dst_ur: unif_dst,
            a: SrcOperand::decode_ureg(insn.bits(24, 8)).ok_or("invalid ULOP3 a")?,
            b: decode_uniform_src_b(insn, form, "invalid ULOP3 cbuf", "invalid ULOP3 b")?,
            c: SrcOperand::decode_ureg(insn.bits(64, 8)).ok_or("invalid ULOP3 c")?,
            lut: insn.bits(72, 8) as u8,
            pred_out: insn.bits(81, 3) as u8,
        },
        0x219 | 0x419 | 0x819 | 0xa19 | 0xc19 => {
            let ty = insn.bits(73, 2);
            DecodedOp::Shf {
                dst,
                a: decode_src(insn, 0, "invalid SHF a")?,
                shift: decode_src(insn, 1, "invalid SHF shift")?,
                c: decode_src(insn, 2, "invalid SHF c")?,
                right: insn.bits(76, 1) != 0,
                hi: insn.bits(80, 1) != 0,
                signed: ty == 0 || ty == 2,
                wrap: insn.bits(75, 1) != 0,
            }
        }
        0x299 | 0x499 | 0x899 | 0xa99 => {
            let a = SrcOperand::decode_ureg(insn.bits(24, 8)).ok_or("invalid USHF a")?;
            let c_is_imm = raw_opcode == 0x499 || form == 2;
            let shift = if raw_opcode == 0x899 || form == 4 {
                SrcOperand::Imm32(insn.words[1])
            } else if raw_opcode == 0xa99 {
                SrcOperand::Cbuf(cbuf_from_insn(insn).ok_or("invalid USHF cbuf")?)
            } else {
                SrcOperand::decode_ureg(insn.bits(if c_is_imm { 64 } else { 32 }, 8))
                    .ok_or("invalid USHF shift")?
            };
            let c = if c_is_imm {
                SrcOperand::Imm32(insn.words[1])
            } else {
                SrcOperand::decode_ureg(insn.bits(64, 8)).ok_or("invalid USHF c")?
            };
            let ty = insn.bits(73, 2);
            DecodedOp::Ushf {
                dst_ur: unif_dst,
                a,
                shift,
                c,
                right: insn.bits(76, 1) != 0,
                hi: insn.bits(80, 1) != 0,
                signed: ty == 0 || ty == 2,
                wrap: insn.bits(75, 1) != 0,
            }
        }
        0x20c | 0x80c | 0xa0c | 0xc0c => DecodedOp::Isetp {
            dst_p: insn.bits(81, 3) as u8,
            dst_q: insn.bits(84, 3) as u8,
            a: decode_src(insn, 0, "invalid ISETP a")?,
            b: decode_src(insn, 1, "invalid ISETP b")?,
            cmp: decode_int_cmp(insn.bits(76, 3)).ok_or("invalid ISETP cmp")?,
            signed: insn.bits(73, 1) != 0,
            comb: decode_bool_comb(insn.bits(74, 2)).ok_or("invalid ISETP comb")?,
            accum: parse_guard(insn.bits(87, 4)),
            extended: insn.bits(72, 1) != 0,
            low_pred: parse_guard(insn.bits(68, 4)),
        },
        0x28c | 0x88c | 0xa8c => DecodedOp::Uisetp {
            dst_up: insn.bits(81, 3) as u8,
            a: SrcOperand::decode_ureg(insn.bits(24, 8)).ok_or("invalid UISETP a")?,
            b: decode_uniform_src_b(insn, form, "invalid UISETP cbuf", "invalid UISETP b")?,
            cmp: decode_int_cmp(insn.bits(76, 3)).ok_or("invalid UISETP cmp")?,
            signed: insn.bits(73, 1) != 0,
            comb: decode_bool_comb(insn.bits(74, 2)).ok_or("invalid UISETP comb")?,
            accum: parse_guard(insn.bits(87, 4)),
            extended: insn.bits(72, 1) != 0,
            low_pred: parse_guard(insn.bits(68, 4)),
        },
        0x81c => {
            if insn.words[1] != 0 {
                return Err("unsupported PLOP3 mode");
            }
            DecodedOp::Plop3 {
                dst_p0: insn.bits(81, 3) as u8,
                dst_p1: insn.bits(84, 3) as u8,
                p0: parse_guard(insn.bits(87, 4)),
                p1: parse_guard(insn.bits(77, 4)),
                p2: parse_guard(insn.bits(68, 4)),
                p2_uniform: insn.bits(67, 1) != 0,
                lut0: (insn.bits(64, 3) | (insn.bits(72, 5) << 3)) as u8,
                lut1: insn.bits(16, 8) as u8,
            }
        }
        0x89c => {
            if insn.bits(84, 3) != 7 || insn.bits(67, 1) != 0 || insn.bits(16, 8) != 0 || insn.words[1] != 0 {
                return Err("unsupported UPLOP3 mode");
            }
            DecodedOp::Uplop3 {
                dst_up: insn.bits(81, 3) as u8,
                up0: parse_guard(insn.bits(87, 4)),
                up1: parse_guard(insn.bits(77, 4)),
                up2: parse_guard(insn.bits(68, 4)),
                lut: (insn.bits(64, 3) | (insn.bits(72, 5) << 3)) as u8,
            }
        }
        0x803 => DecodedOp::P2r {
            dst,
            src: insn.bits(24, 8) as u8,
            mask: insn.bits(32, 7) as u8,
            byte_lane: insn.bits(76, 2) as u8,
        },
        0x804 => {
            if insn.bits(16, 8) != 0 {
                return Err("unsupported R2P destination");
            }
            DecodedOp::R2p {
                src: insn.bits(24, 8) as u8,
                mask: insn.bits(32, 7) as u8,
                byte_lane: insn.bits(76, 2) as u8,
            }
        }
        0x883 => {
            if insn.bits(24, 8) != 63 || insn.words[2] != 0x0800_0000 {
                return Err("unsupported UP2UR mode");
            }
            DecodedOp::Up2ur {
                dst_ur: unif_dst,
                mask: insn.bits(32, 7) as u8,
            }
        }
        0x217 | 0x817 | 0xa17 | 0xc17 => DecodedOp::Imnmx {
            dst,
            a: decode_src(insn, 0, "invalid IMNMX a")?,
            b: decode_src(insn, 1, "invalid IMNMX b")?,
            pred_min: parse_guard(insn.bits(87, 4)),
            signed: insn.bits(73, 1) != 0,
        },
        0x213 | 0x813 | 0xa13 | 0xc13 => DecodedOp::Iabs {
            dst,
            src: decode_src(insn, 1, "invalid IABS src")?,
        },
        0x309 | 0x909 | 0xb09 | 0xd09 => {
            let src = if raw_opcode == 0xd09 {
                SrcOperand::decode_ureg(insn.bits(32, 8)).ok_or("invalid POPC uniform register")?
            } else {
                decode_src(insn, 1, "invalid POPC src")?
            };
            DecodedOp::Popc {
                dst,
                src,
                inv: raw_opcode != 0x909 && insn.bits(63, 1) != 0,
            }
        }
        0x2bf => DecodedOp::Upopc {
            dst_ur: unif_dst,
            src: SrcOperand::decode_ureg(insn.bits(32, 8)).ok_or("invalid UPOPC uniform register")?,
            inv: insn.bits(63, 1) != 0,
        },
        0x301 | 0x901 | 0xb01 => DecodedOp::Brev {
            dst,
            src: decode_src(insn, 1, "invalid BREV src")?,
        },
        0x2be => DecodedOp::Ubrev {
            dst_ur: unif_dst,
            src: SrcOperand::decode_ureg(insn.bits(32, 8)).ok_or("invalid UBREV uniform register")?,
        },
        0x300 | 0x900 | 0xb00 | 0xd00 => {
            let src = if raw_opcode == 0xd00 {
                SrcOperand::decode_ureg(insn.bits(32, 8)).ok_or("invalid FLO uniform register")?
            } else {
                decode_src(insn, 1, "invalid FLO src")?
            };
            DecodedOp::Flo {
                dst,
                src,
                signed: insn.bits(73, 1) != 0,
                inv: raw_opcode != 0x900 && insn.bits(63, 1) != 0,
                shamt: insn.bits(74, 1) != 0,
            }
        }
        0x2bd => DecodedOp::Uflo {
            dst_ur: unif_dst,
            src: SrcOperand::decode_ureg(insn.bits(32, 8)).ok_or("invalid UFLO uniform register")?,
            shamt: insn.bits(74, 1) != 0,
        },
        0x21a | 0x81a | 0xa1a => {
            let width = match decode_src(insn, 1, "invalid SGXT width")? {
                SrcOperand::Imm32(imm) => imm & 0x3f,
                _ => return Err("non-immediate SGXT width"),
            };
            DecodedOp::Sgxt {
                dst,
                src: SrcOperand::reg(insn.bits(24, 8)),
                width,
                signed: insn.bits(73, 1) != 0,
            }
        }
        0x216 | 0x816 | 0xc16 => {
            let sel = if raw_opcode == 0x816 {
                insn.words[1] as u16
            } else {
                return Err("non-immediate PRMT selector");
            };
            DecodedOp::Prmt {
                dst,
                a: decode_src(insn, 0, "invalid PRMT a")?,
                sel,
                c: decode_src(insn, 2, "invalid PRMT c")?,
            }
        }

        // Float ALU
        0x221 | 0x421 | 0x621 | 0x821 | 0xa21 | 0xe21 => {
            let b_which = if matches!(form, 2 | 3 | 7) { 2 } else { 1 };
            DecodedOp::Fadd {
                dst,
                a: decode_float_src(insn, 0, "invalid FADD a")?,
                b: decode_float_src(insn, b_which, "invalid FADD b")?,
                sat: insn.bits(77, 1) != 0,
            }
        }
        0x220 | 0x820 | 0xa20 | 0xc20 => DecodedOp::Fmul {
            dst,
            a: decode_float_src(insn, 0, "invalid FMUL a")?,
            b: decode_float_src(insn, 1, "invalid FMUL b")?,
            sat: insn.bits(77, 1) != 0,
            scale: insn.bits(84, 3) as u8,
        },
        0x223 | 0x423 | 0x623 | 0x823 | 0xa23 | 0xc23 | 0xe23 => DecodedOp::Ffma {
            dst,
            a: decode_float_src(insn, 0, "invalid FFMA a")?,
            b: decode_float_src(insn, 1, "invalid FFMA b")?,
            c: decode_float_src(insn, 2, "invalid FFMA c")?,
            sat: insn.bits(77, 1) != 0,
        },
        0x209 | 0x809 | 0xa09 | 0xc09 => DecodedOp::Fmnmx {
            dst,
            a: decode_float_src(insn, 0, "invalid FMNMX a")?,
            b: decode_float_src(insn, 1, "invalid FMNMX b")?,
            pred_min: parse_guard(insn.bits(87, 4)),
        },
        0x208 | 0x808 | 0xa08 | 0xc08 => DecodedOp::Fsel {
            dst,
            a: decode_float_src(insn, 0, "invalid FSEL a")?,
            b: decode_float_src(insn, 1, "invalid FSEL b")?,
            pred: parse_guard(insn.bits(87, 4)),
        },
        0x307 | 0xb07 => {
            if insn.bits(75, 2) != 2 || insn.bits(84, 2) != 2 {
                return Err("unsupported FRND format");
            }
            DecodedOp::Frnd {
                dst,
                src: decode_float_src(insn, 1, "invalid FRND src")?,
                round_mode: insn.bits(78, 2) as u8,
                sat: insn.bits(80, 1) != 0,
            }
        }
        0x20a | 0x80a | 0xa0a | 0xc0a => DecodedOp::Fset {
            dst,
            a: decode_float_src(insn, 0, "invalid FSET a")?,
            b: decode_float_src(insn, 1, "invalid FSET b")?,
            cmp: decode_float_cmp(insn.bits(76, 4)).ok_or("invalid FSET cmp")?,
            logic: decode_bool_comb(insn.bits(74, 2)).ok_or("invalid FSET logic")?,
            accum: parse_guard(insn.bits(87, 4)),
            // Bit 80 is FTZ; SM86 FSET (0x20a..0xc0a) is always FSET.BF (1.0f).
            bool_float: true,
        },
        0x20b | 0x80b | 0xa0b | 0xc0b => DecodedOp::Fsetp {
            dst_p: insn.bits(81, 3) as u8,
            dst_q: insn.bits(84, 3) as u8,
            a: decode_float_src(insn, 0, "invalid FSETP a")?,
            b: decode_float_src(insn, 1, "invalid FSETP b")?,
            cmp: decode_float_cmp(insn.bits(76, 4)).ok_or("invalid FSETP cmp")?,
            comb: decode_bool_comb(insn.bits(74, 2)).ok_or("invalid FSETP comb")?,
            accum: parse_guard(insn.bits(87, 4)),
        },
        0x308 | 0xb08 | 0xd08 => {
            let op = decode_mufu_op(insn.bits(74, 6)).ok_or("unsupported MUFU operation")?;
            let half = insn.bits(73, 1) != 0;
            if half && (raw_opcode != 0x308 || op == MufuOp::Tanh || insn.bits(60, 2) > 1) {
                return Err("unsupported half MUFU mode");
            }
            let (src, abs, neg) = if raw_opcode == 0xd08 {
                let ur = SrcOperand::decode_ureg(insn.bits(32, 8)).ok_or("invalid MUFU uniform register")?;
                (ur, insn.bits(62, 1) != 0, insn.bits(63, 1) != 0)
            } else if half {
                (
                    SrcOperand::reg(insn.bits(32, 8)),
                    insn.bits(62, 1) != 0,
                    insn.bits(63, 1) != 0,
                )
            } else {
                decode_alu_operand(insn, 1).ok_or("invalid MUFU src")?
            };
            DecodedOp::Mufu {
                dst,
                src,
                op,
                abs,
                neg,
                sat: insn.bits(78, 1) != 0,
                half,
                half_lane: insn.bits(60, 1) as u8,
            }
        }
        0x306 | 0x906 | 0xb06 | 0xd06 => {
            let dst_f16 = match insn.bits(75, 2) {
                1 => true,
                2 => false,
                _ => return Err("unsupported I2F dst format"),
            };
            let src_bits = match insn.bits(84, 2) {
                0 => 8,
                1 => 16,
                2 => 32,
                _ => return Err("unsupported I2F src width"),
            };
            let src = decode_conv_src(insn, form, "invalid I2F cbuf", "invalid I2F uniform register")?;
            DecodedOp::I2f {
                dst,
                src,
                src_signed: insn.bits(74, 1) != 0,
                src_bits,
                byte_lane: if raw_opcode == 0x906 { 0 } else { insn.bits(60, 2) as u8 },
                dst_f16,
                abs: raw_opcode != 0x906 && insn.bits(62, 1) != 0,
            }
        }
        0x305 | 0x905 | 0xb05 | 0xd05 => {
            let src = decode_conv_src(insn, form, "invalid F2I cbuf", "invalid F2I uniform register")?;
            let dst_bits = match insn.bits(75, 2) {
                0 => 8,
                1 => 16,
                2 => 32,
                _ => return Err("F2I 64-bit destination"),
            };
            let src_fmt = insn.bits(84, 2);
            if src_fmt != 1 && src_fmt != 2 {
                return Err("unsupported F2I src format");
            }
            DecodedOp::F2i {
                dst,
                src,
                dst_signed: insn.bits(72, 1) != 0,
                dst_bits,
                src_f16: src_fmt == 1,
                half_lane: if raw_opcode == 0x905 { 0 } else { insn.bits(60, 2) as u8 },
                abs: raw_opcode != 0x905 && insn.bits(62, 1) != 0,
                neg: raw_opcode != 0x905 && insn.bits(63, 1) != 0,
                round_mode: insn.bits(78, 2) as u8,
            }
        }
        0x304 | 0x904 | 0xb04 => {
            let dst_bits = match insn.bits(75, 2) {
                1 => 16,
                2 => 32,
                _ => return Err("unsupported F2F dst format"),
            };
            let src_bits = match insn.bits(84, 2) {
                1 => 16,
                2 => 32,
                _ => return Err("unsupported F2F src format"),
            };
            let (src, abs, neg) = decode_alu_operand(insn, 1).ok_or("invalid F2F src")?;
            DecodedOp::F2f {
                dst,
                src,
                src_bits,
                dst_bits,
                half_lane: if raw_opcode == 0x904 { 0 } else { insn.bits(60, 2) as u8 },
                sat: insn.bits(80, 1) != 0,
                abs,
                neg,
            }
        }

        // Packed FP16x2 ALU
        0x230 | 0x430 | 0x630 | 0x830 | 0xa30 => {
            let b_which = if matches!(raw_opcode, 0x230 | 0x830 | 0xa30) { 1 } else { 2 };
            DecodedOp::Hadd2 {
                dst,
                a: decode_half_operand(insn, 0).ok_or("invalid HADD2 a")?,
                b: decode_half_operand(insn, b_which).ok_or("invalid HADD2 b")?,
                sat: insn.bits(77, 1) != 0,
                f32_out: insn.bits(78, 1) != 0,
            }
        }
        0x232 | 0x832 | 0xa32 => DecodedOp::Hmul2 {
            dst,
            a: decode_half_operand(insn, 0).ok_or("invalid HMUL2 a")?,
            b: decode_half_operand(insn, 1).ok_or("invalid HMUL2 b")?,
            sat: insn.bits(77, 1) != 0,
        },
        0x231 | 0x431 | 0x631 | 0x831 | 0xa31 => DecodedOp::Hfma2 {
            dst,
            a: decode_half_operand(insn, 0).ok_or("invalid HFMA2 a")?,
            b: decode_half_operand(insn, 1).ok_or("invalid HFMA2 b")?,
            c: decode_half_operand(insn, 2).ok_or("invalid HFMA2 c")?,
            sat: insn.bits(77, 1) != 0,
            relu: insn.bits(79, 1) != 0,
            h0_nh1: insn.bits(86, 1) != 0,
        },
        0x23e | 0xa3e => {
            let merge = insn.bits(78, 1) != 0;
            DecodedOp::F2fp {
                dst,
                a: decode_float_src(insn, if merge { 2 } else { 0 }, "invalid F2FP a")?,
                b: decode_float_src(insn, 1, "invalid F2FP b")?,
                merge,
            }
        }
        0x245 | 0x845 | 0xa45 | 0xc45 => {
            let dst_f16 = match insn.bits(75, 2) {
                1 => true,
                2 => false,
                _ => return Err("unsupported I2F dst format"),
            };
            DecodedOp::I2f {
                dst,
                src: decode_src(insn, 1, "invalid I2F src")?,
                src_signed: insn.bits(74, 1) != 0,
                src_bits: 32,
                byte_lane: 0,
                dst_f16,
                abs: false,
            }
        }
        0x240 | 0x840 => DecodedOp::Hmnmx2 {
            dst,
            a: decode_half_operand(insn, 0).ok_or("invalid HMNMX2 a")?,
            b: decode_half_operand(insn, 1).ok_or("invalid HMNMX2 b")?,
            pred_min: parse_guard(insn.bits(87, 4)),
        },
        0x233 | 0x433 | 0x633 => DecodedOp::Hset2 {
            dst,
            a: decode_half_operand(insn, 0).ok_or("invalid HSET2 a")?,
            b: decode_half_operand(insn, if raw_opcode == 0x233 { 1 } else { 2 }).ok_or("invalid HSET2 b")?,
            cmp: decode_float_cmp(insn.bits(76, 4)).ok_or("invalid HSET2 cmp")?,
            comb: decode_bool_comb(insn.bits(69, 2)).ok_or("invalid HSET2 comb")?,
            accum: parse_guard(insn.bits(87, 4)),
            bool_float: insn.bits(71, 1) != 0,
        },
        0x234 | 0x434 | 0x634 => DecodedOp::Hsetp2 {
            dst_p0: insn.bits(81, 3) as u8,
            dst_p1: insn.bits(84, 3) as u8,
            a: decode_half_operand(insn, 0).ok_or("invalid HSETP2 a")?,
            b: decode_half_operand(insn, if raw_opcode == 0x234 { 1 } else { 2 }).ok_or("invalid HSETP2 b")?,
            cmp: decode_float_cmp(insn.bits(76, 4)).ok_or("invalid HSETP2 cmp")?,
            comb: decode_bool_comb(insn.bits(69, 2)).ok_or("invalid HSETP2 comb")?,
            accum: parse_guard(insn.bits(87, 4)),
        },

        // Constant loads (LDC / ULDC)
        0xb82 => {
            let width = MemWidth::from_bits(insn.bits(73, 3)).ok_or("invalid LDC width")?;
            let mode = insn.bits(78, 2);
            if mode != 0 && mode != 2 {
                return Err("unsupported LDC addressing mode");
            }
            let bank = bank_from_insn(insn).ok_or("invalid LDC cbuf bank")?;
            let idx = insn.bits(24, 8);
            DecodedOp::Ldc {
                dst,
                bank,
                offset: insn.bits(38, 16) as u16,
                index_reg: (idx != 255).then_some(idx as u8),
                width,
            }
        }
        0xab9 | 0xabb => {
            let width = MemWidth::from_bits(insn.bits(73, 3)).ok_or("invalid ULDC width")?;
            let bank = bank_from_insn(insn).ok_or("invalid ULDC cbuf bank")?;
            let index_reg = if raw_opcode == 0xabb {
                let raw_idx = insn.bits(24, 8);
                if raw_idx == 63 {
                    None
                } else if raw_idx < 63 {
                    Some(raw_idx as u8)
                } else {
                    return Err("invalid ULDC index uniform register");
                }
            } else {
                None
            };
            if unif_dst == 63 {
                return Ok(DecodedOp::Nop);
            }
            DecodedOp::Uldc {
                dst_ur: unif_dst,
                bank,
                offset: insn.bits(38, 16) as u16,
                index_reg,
                width,
            }
        }

        // Global memory
        0x381 | 0x981 | 0x386 | 0x986 => {
            let is_load = matches!(raw_opcode, 0x381 | 0x981);
            let width = MemWidth::from_bits(insn.bits(73, 3))
                .ok_or(if is_load { "invalid LDG width" } else { "invalid STG width" })?;
            let imm_offset = insn.sbits(40, 24);
            let is_64_only = form == 1;
            let ur_bit = if is_load { 32 } else { 64 };
            let desc_magic = if is_load { 0x0c1e_1100 } else { 0x0c10_1100 };
            let uniform_reg = if is_64_only {
                None
            } else {
                let ur = insn.bits(ur_bit, 6);
                (ur != 63).then_some(ur as u8)
            };
            let reg_64bit = is_64_only || insn.bits(90, 1) != 0;
            let descriptor_mode = !is_64_only && (insn.words[2] & !0xe3fu32) == desc_magic;
            let base_reg = insn.bits(24, 8) as u8;
            if is_load {
                DecodedOp::Ldg {
                    dst,
                    base_reg,
                    uniform_reg,
                    imm_offset,
                    width,
                    reg_64bit,
                    coherent: insn.bits(77, 1) != 0,
                    descriptor_mode,
                }
            } else {
                DecodedOp::Stg {
                    src_reg: insn.bits(32, 8) as u8,
                    base_reg,
                    uniform_reg,
                    imm_offset,
                    width,
                    reg_64bit,
                    descriptor_mode,
                }
            }
        }

        // Shared memory
        0x984 => {
            let width = MemWidth::from_bits(insn.bits(73, 3)).ok_or("invalid LDS width")?;
            let uniform_base = insn.bits(91, 1) != 0;
            let ur = uniform_base.then(|| (insn.bits(32, 8) & 63) as u8);
            DecodedOp::Lds {
                dst,
                base_reg: insn.bits(24, 8) as u8,
                uniform_reg: ur.filter(|&u| u != 63),
                imm_offset: insn.sbits(40, 24),
                stride: insn.bits(78, 2) as u8,
                width,
            }
        }
        0x388 | 0x988 => {
            let width = MemWidth::from_bits(insn.bits(73, 3)).ok_or("invalid STS width")?;
            let uniform_base = raw_opcode == 0x988 && insn.bits(91, 1) != 0;
            let ur = uniform_base.then(|| (insn.bits(64, 8) & 63) as u8);
            DecodedOp::Sts {
                src_reg: insn.bits(32, 8) as u8,
                base_reg: insn.bits(24, 8) as u8,
                uniform_reg: ur.filter(|&u| u != 63),
                imm_offset: insn.sbits(40, 24),
                stride: insn.bits(78, 2) as u8,
                width,
            }
        }

        // Local memory spill
        0x983 => DecodedOp::Ldl {
            dst,
            base_reg: insn.bits(24, 8) as u8,
            offset: insn.bits(40, 24),
            width: MemWidth::from_bits(insn.bits(73, 3)).ok_or("invalid LDL width")?,
        },
        0x387 => DecodedOp::Stl {
            src_reg: insn.bits(32, 8) as u8,
            base_reg: insn.bits(24, 8) as u8,
            offset: insn.bits(40, 24),
            width: MemWidth::from_bits(insn.bits(73, 3)).ok_or("invalid STL width")?,
        },

        // Atomics & Async Copy
        0x38c | 0xf8c => {
            let (op, inc_stride) = if raw_opcode == 0xf8c {
                (AtomicOp::Inc, insn.bits(78, 2) as u8)
            } else {
                (decode_atomic_op(insn.bits(87, 4)).ok_or("unsupported ATOMS op")?, 0)
            };
            DecodedOp::Atoms {
                dst,
                base_reg: insn.bits(24, 8) as u8,
                imm_offset: insn.sbits(40, 24),
                src_a: insn.bits(32, 8) as u8,
                op,
                is_64bit: false,
                signed: insn.bits(73, 1) != 0,
                inc_stride,
            }
        }
        0xfae => {
            if (insn.words[2] & 0x001e_1f00) != 0x0010_1c00 {
                return Err("unsupported LDGSTS mode");
            }
            let global_offset = insn.sbits(32, 12);
            let shared_offset = (insn.bits(48, 16) as i16 as i32) * 16;
            let en_bits = insn.bits(87, 3) | (insn.bits(70, 1) << 3);
            DecodedOp::Ldgsts {
                dst_shared_reg: dst,
                src_global_reg: insn.bits(24, 8) as u8,
                global_offset,
                shared_offset,
                enable: parse_guard(en_bits),
            }
        }
        0x38d => {
            let operation = insn.bits(87, 4);
            let imm_offset = insn.sbits(40, 24);
            if (insn.words[2] & !0x0180_c0ff) != 0 || (operation != 0 && operation != 3) || (imm_offset & 3) != 0 {
                return Err("unsupported ATOMS.CAS mode");
            }
            DecodedOp::AtomsCas {
                dst,
                base_reg: insn.bits(24, 8) as u8,
                cmp_reg: insn.bits(32, 8) as u8,
                new_reg: insn.bits(64, 8) as u8,
                imm_offset,
                stride: insn.bits(78, 2) as u8,
                spin: operation == 3,
            }
        }
        0x3a8 | 0x9a8 | 0x98e => {
            if raw_opcode == 0x98e {
                let op = match insn.bits(87, 3) {
                    0 => AtomicOp::Add,
                    1 => AtomicOp::Min,
                    2 => AtomicOp::Max,
                    5 => AtomicOp::And,
                    6 => AtomicOp::Or,
                    7 => AtomicOp::Xor,
                    _ => return Err("unsupported RED op"),
                };
                let (signed, is_f32) = match insn.bits(73, 3) {
                    0 => (false, false),
                    1 => (true, false),
                    3 => (false, true),
                    _ => return Err("unsupported RED type/width"),
                };
                let base_reg = insn.bits(24, 8) as u8;
                let uniform_reg = if insn.bits(91, 1) != 0 || base_reg == 255 {
                    let u = insn.bits(64, 6) as u8;
                    (u != 63).then_some(u)
                } else {
                    None
                };
                return Ok(DecodedOp::Red {
                    base_reg,
                    uniform_reg,
                    imm_offset: insn.sbits(40, 24),
                    src_a: insn.bits(32, 8) as u8,
                    op,
                    signed,
                    is_f32,
                });
            }
            let mode_ok = if raw_opcode == 0x9a8 {
                (insn.words[2] & !0x0780_0e3fu32) == 0x081e_e140u32
            } else {
                (insn.words[2] & !0x0780_0e00u32) == 0x001e_e100u32
            };
            if !mode_ok {
                return Err("unsupported ATOMG mode");
            }
            let op = decode_atomic_op(insn.bits(87, 4)).ok_or("unsupported ATOMG op")?;
            if matches!(op, AtomicOp::Inc | AtomicOp::Dec) {
                return Err("unsupported ATOMG inc/dec op");
            }
            let signed = match insn.bits(73, 3) {
                0 => false,
                1 => true,
                _ => return Err("unsupported ATOMG type/width"),
            };
            let ur = if raw_opcode == 0x9a8 {
                let u = insn.bits(64, 6) as u8;
                (u != 63).then_some(u)
            } else {
                None
            };
            DecodedOp::Atomg {
                dst: (dst != 255).then_some(dst),
                base_reg: insn.bits(24, 8) as u8,
                uniform_reg: ur,
                imm_offset: insn.sbits(40, 24),
                src_a: insn.bits(32, 8) as u8,
                op,
                signed,
            }
        }

        // Warp ops & barriers
        0x389 | 0x589 | 0x989 | 0xf89 => {
            const SHFL_MODES: [ShflMode; 4] = [
                ShflMode::Idx,
                ShflMode::Up,
                ShflMode::Down,
                ShflMode::Bfly,
            ];
            let (mode, lane, mask) = if raw_opcode == 0x389 {
                if insn.bits(78, 1) != 0 {
                    return Err("unsupported SHFL mode");
                }
                let lane = if insn.bits(80, 1) != 0 {
                    SrcOperand::Imm32(insn.bits(32, 5))
                } else {
                    SrcOperand::reg(insn.bits(32, 8))
                };
                let mask = if insn.bits(79, 1) != 0 {
                    SrcOperand::Imm32(insn.bits(40, 13))
                } else {
                    SrcOperand::reg(insn.bits(64, 8))
                };
                (SHFL_MODES[insn.bits(76, 2) as usize], lane, mask)
            } else {
                let lane = if raw_opcode == 0x589 {
                    SrcOperand::reg(insn.bits(32, 8))
                } else {
                    SrcOperand::Imm32(insn.bits(53, 5))
                };
                let mask = if raw_opcode == 0x989 {
                    SrcOperand::reg(insn.bits(64, 8))
                } else {
                    SrcOperand::Imm32(insn.bits(40, 13))
                };
                (SHFL_MODES[insn.bits(58, 2) as usize], lane, mask)
            };
            DecodedOp::Shfl {
                dst,
                pred_out: insn.bits(81, 3) as u8,
                src: insn.bits(24, 8) as u8,
                lane,
                mask,
                mode,
            }
        }
        0x806 | 0x886 => {
            let mode = match insn.bits(72, 2) {
                0 => VoteMode::All,
                1 => VoteMode::Any,
                2 => VoteMode::Eq,
                _ => return Err("unsupported VOTE mode"),
            };
            DecodedOp::Vote {
                dst_reg: if raw_opcode == 0x886 { unif_dst } else { dst },
                dst_uniform: raw_opcode == 0x886,
                pred_out: insn.bits(81, 3) as u8,
                src_pred: parse_guard(insn.bits(87, 4)),
                mode,
            }
        }
        0xb1d => DecodedOp::BarSync {
            defer_blocking: insn.bits(80, 1) != 0,
        },
        0x992 => {
            let scope = match insn.bits(76, 3) {
                0 | 2 => MemBarrierScope::Workgroup,
                3 => MemBarrierScope::Device,
                5 => MemBarrierScope::System,
                _ => return Err("unsupported MEMBAR scope"),
            };
            DecodedOp::Membar { scope }
        }

        // Tensor core (HMMA / MOVM / LDSM)
        0x23a => {
            if insn.words[1] != 0 || insn.words[2] != 0 {
                return Err("unsupported MOVM mode");
            }
            DecodedOp::Movm {
                dst,
                src: insn.bits(24, 8) as u8,
            }
        }
        0x83b => {
            let size_bits = insn.bits(72, 2);
            if size_bits == 3 {
                return Err("unsupported LDSM count");
            }
            let uniform_offset = insn.bits(91, 1) != 0;
            let raw_ur = insn.bits(32, 8) as u8;
            if (insn.words[2] & !0x0800_4300) != 0 || (!uniform_offset && raw_ur != 0) {
                return Err("unsupported LDSM mode");
            }
            let ur_off = raw_ur & 0x3f;
            DecodedOp::Ldsm {
                dst,
                base_reg: insn.bits(24, 8) as u8,
                uniform_reg: (uniform_offset && ur_off != 63).then_some(ur_off),
                imm_offset: insn.sbits(40, 24),
                count: 1u8 << size_bits,
                transpose: insn.bits(78, 1) != 0,
            }
        }
        0x23c => {
            let shape = insn.words[2] & !0xffu32;
            if shape != 0 && shape != 0x800 {
                return Err("unsupported HMMA shape");
            }
            DecodedOp::Hmma {
                dst,
                ra: insn.bits(24, 8) as u8,
                rb: insn.bits(32, 8) as u8,
                rc: insn.bits(64, 8) as u8,
                depth: if shape == 0 { 8 } else { 16 },
            }
        }

        // Bound Compute Textures & Surfaces
        0xb60 | 0xb63 | 0xb66 | 0xb6f => {
            let bank = bank_from_insn(insn).ok_or("invalid texture cbuf bank")?;
            let cbuf_offset = insn.bits(40, 14) * 4;
            let mask = insn.bits(72, 4) as u8;
            if mask == 0 {
                return Err("empty texture mask");
            }
            let dst1 = insn.bits(64, 8) as u8;
            let src_a = insn.bits(24, 8) as u8;
            let src_b = insn.bits(32, 8) as u8;
            let dim = insn.bits(61, 3) as u8;
            match raw_opcode {
                0xb60 => {
                    let lod_mode = insn.bits(87, 3) as u8;
                    let offsets = insn.bits(76, 1) != 0;
                    let depth_compare = insn.bits(78, 1) != 0;
                    let packed_f16 = insn.bits(79, 1) != 0;
                    if dim == 6
                        || insn.bits(59, 1) != 0
                        || insn.bits(77, 1) != 0
                        || insn.bits(81, 3) != 7
                        || offsets
                        || depth_compare
                        || !matches!(lod_mode, 0 | 1 | 3)
                    {
                        return Err("unsupported TEX mode");
                    }
                    DecodedOp::Tex {
                        dst0: dst,
                        dst1,
                        src_a,
                        src_b,
                        bank: u32::from(bank),
                        cbuf_offset,
                        dim,
                        mask,
                        lod_mode,
                        packed_f16,
                    }
                }
                0xb66 => {
                    let lod_mode = insn.bits(87, 3) as u8;
                    let offsets = insn.bits(76, 1) != 0;
                    if !matches!(dim, 0 | 1 | 2 | 5)
                        || insn.bits(59, 1) != 0
                        || insn.bits(60, 1) == 0
                        || offsets
                        || insn.bits(81, 3) != 7
                        || !matches!(lod_mode, 1 | 3)
                    {
                        return Err("unsupported TLD mode");
                    }
                    DecodedOp::Tld {
                        dst0: dst,
                        dst1,
                        src_a,
                        src_b,
                        bank: u32::from(bank),
                        cbuf_offset,
                        dim,
                        mask,
                        lod_mode,
                    }
                }
                0xb63 => {
                    let offset_mode = insn.bits(76, 2);
                    let depth = insn.bits(78, 1) != 0;
                    let comp = insn.bits(87, 2) as u8;
                    if !matches!(dim, 1 | 5)
                        || insn.bits(59, 1) != 0
                        || offset_mode != 0
                        || depth
                        || insn.bits(79, 1) != 0
                        || insn.bits(81, 3) != 7
                        || insn.bits(89, 1) != 0
                    {
                        return Err("unsupported TLD4 mode");
                    }
                    DecodedOp::Tld4 {
                        dst0: dst,
                        dst1,
                        src_a,
                        src_b,
                        bank: u32::from(bank),
                        cbuf_offset,
                        dim,
                        mask,
                        comp,
                    }
                }
                _ => {
                    if insn.bits(59, 5) != 0 || insn.bits(76, 14) != 0 || insn.bits(91, 1) != 0 {
                        return Err("unsupported TXQ mode");
                    }
                    DecodedOp::Txq {
                        dst0: dst,
                        dst1,
                        lod_reg: src_a,
                        bank: u32::from(bank),
                        cbuf_offset,
                        mask,
                    }
                }
            }
        }
        0xb97 | 0xb9b => {
            let bank = bank_from_insn(insn).ok_or("invalid surface cbuf bank")?;
            let cbuf_offset = insn.bits(40, 14) * 4;
            let coord_reg = insn.bits(24, 8) as u8;
            let dim = insn.bits(61, 3) as u8;
            let channels = insn.bits(72, 4) as u8;
            if channels == 0 || dim == 1 || dim > 5 || insn.bits(59, 2) != 0 {
                return Err("unsupported surface mode");
            }
            if raw_opcode == 0xb97 {
                if (insn.words[2] & !0xf00) != 0x001e_0000 {
                    return Err("unsupported SULD mode");
                }
                DecodedOp::Suld {
                    dst,
                    coord_reg,
                    bank: u32::from(bank),
                    cbuf_offset,
                    dim,
                    channels,
                }
            } else {
                let mode = insn.words[2] & !0xf00;
                let strong = mode == 0x0010_a000;
                if mode != 0x0010_0000 && !strong {
                    return Err("unsupported SUST mode");
                }
                DecodedOp::Sust {
                    data_reg: insn.bits(32, 8) as u8,
                    coord_reg,
                    bank: u32::from(bank),
                    cbuf_offset,
                    dim,
                    channels,
                    strong,
                }
            }
        }

        _ => return Err("unimplemented SM86 opcode"),
    })
}
