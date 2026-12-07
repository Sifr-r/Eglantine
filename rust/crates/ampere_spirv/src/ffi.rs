// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

//! C99 / C++20 ABI layer matching `rust/include/eglantine_ampere_spirv.h`.
//!
//! Panic policy: `[profile.release]` in `rust/Cargo.toml` explicitly keeps `panic = "unwind"`
//! so every `extern "C"` entrypoint below can intercept internal panics with `catch_unwind`
//! and return `-1` (allowing the C++ Vulkan pipeline cache to fall back cleanly to Maxwell
//! instead of terminating the emulator). Rust's `extern "C"` ABI additionally guarantees an
//! abort on any uncaught unwind.

use std::ffi::c_char;
use std::panic::{catch_unwind, AssertUnwindSafe};
use std::ptr;

use crate::coop_matrix::CoopConfig;
use crate::reflect::{
    Bindings, Profile, ShaderInfo, SnapshotEnv, Stage, MAX_CBUFS, MAX_SSBOS,
};
use crate::{compile_batch, compile_shader, CompileOutcome, Instruction, OwnedCompileInput};

pub type EglAmpereInstruction = Instruction;

#[repr(C)]
#[derive(Clone, Copy, Debug, Default)]
pub struct EglSpirvCoopLayout {
    pub supported: u8,
    pub use_fp16_accum: u8,
    pub _pad: [u8; 2],
    pub tile_m: u32,
    pub tile_n: u32,
    pub tile_k: u32,
    pub subgroup_size: u32,
    pub a_word_map: [u32; 4],
    pub b_word_map: [u32; 2],
    pub c_word_map: [u32; 2],
    pub d_word_map: [u32; 2],
}

#[repr(C)]
#[derive(Clone, Copy, Debug, Default)]
pub struct EglSpirvProfile {
    pub supported_spirv: u32,
    pub max_subgroup_size: u32,
    pub supported_subgroup_stages: u32,
    pub max_user_clip_distances: u32,
    pub min_ssbo_alignment: u64,
    pub unified_descriptor_binding: u8,
    pub support_descriptor_aliasing: u8,
    pub support_int8: u8,
    pub support_uniform_and_storage_buffer_8bit: u8,
    pub support_storage_buffer_8bit: u8,
    pub support_int16: u8,
    pub support_uniform_and_storage_buffer_16bit: u8,
    pub support_storage_buffer_16bit: u8,
    pub support_int64: u8,
    pub support_float16: u8,
    pub support_float64: u8,
    pub support_float_controls: u8,
    pub support_explicit_workgroup_layout: u8,
    pub support_workgroup_layout_8bit_access: u8,
    pub support_workgroup_layout_16bit_access: u8,
    pub support_vote: u8,
    pub support_shuffle_relative: u8,
    pub support_quad_shuffles: u8,
    pub support_demote_to_helper_invocation: u8,
    pub support_int64_atomics: u8,
    pub support_shared_int64_atomics: u8,
    pub support_typeless_image_loads: u8,
    pub warp_size_potentially_larger_than_guest: u8,
    pub lower_left_origin_mode: u8,
    pub has_broken_spirv_clamp: u8,
    pub has_broken_fp16_float_controls: u8,
    pub has_broken_fp32_denorm_flush: u8,
    pub _pad: [u8; 5],
    pub coop_layout: EglSpirvCoopLayout,
    pub _pad_end: u32,
}

#[repr(C)]
#[derive(Clone, Copy, Debug, Default)]
pub struct EglSpirvBindings {
    pub unified: u32,
    pub uniform_buffer: u32,
    pub storage_buffer: u32,
    pub texture: u32,
    pub image: u32,
    pub texture_scaling_index: u32,
    pub image_scaling_index: u32,
}

#[repr(C)]
#[derive(Clone, Copy, Debug, Default)]
pub struct EglSpirvCbufEntry {
    pub index: u32,
    pub offset: u32,
    pub value: u32,
}

#[repr(C)]
#[derive(Clone, Copy, Debug, Default)]
pub struct EglSpirvTextureTypeEntry {
    pub handle: u32,
    pub texture_type: u32,
}

#[repr(C)]
#[derive(Clone, Copy, Debug, Default)]
pub struct EglSpirvTextureFormatEntry {
    pub handle: u32,
    pub pixel_format: u32,
}

#[repr(C)]
#[derive(Clone, Copy, Debug, Default)]
pub struct EglSpirvStoragePtrEntry {
    pub key: u64,
    pub is_mapped: u8,
    pub _pad: [u8; 7],
}

#[repr(C)]
#[derive(Clone, Copy, Debug, Default)]
pub struct EglSpirvCbufReplaceEntry {
    pub bank: u32,
    pub offset: u32,
    pub replace_constant: u32,
}

#[repr(C)]
#[derive(Clone, Copy, Debug)]
pub struct EglSpirvCompileInput {
    pub stage: u32,
    pub texture_bound: u32,
    pub program_key: u64,
    pub program_header: [u64; 10],
    pub code: *const EglAmpereInstruction,
    pub code_count: usize,
    pub workgroup_size: [u32; 3],
    pub local_memory_size: u32,
    pub shared_memory_size: u32,
    pub is_task_shader: u8,
    pub is_mesh_shader: u8,
    pub native_tensor: u8,
    pub native_compact_tensor: u8,
    pub has_hle_engine_state: u8,
    pub mesh_as_compute: u8,
    pub _pad0: [u8; 2],
    pub viewport_transform_state: u32,
    pub mesh_max_vertices: u32,
    pub mesh_max_primitives: u32,
    pub mesh_topology: u32,
    pub mesh_payload_words: u32,
    pub _pad1: u32,
    pub cbufs: *const EglSpirvCbufEntry,
    pub cbuf_count: usize,
    pub texture_types: *const EglSpirvTextureTypeEntry,
    pub texture_type_count: usize,
    pub texture_formats: *const EglSpirvTextureFormatEntry,
    pub texture_format_count: usize,
    pub storage_ptrs: *const EglSpirvStoragePtrEntry,
    pub storage_ptr_count: usize,
    pub replacements: *const EglSpirvCbufReplaceEntry,
    pub replacement_count: usize,
    pub profile: EglSpirvProfile,
    pub bindings: EglSpirvBindings,
    pub _pad2: u32,
}

#[repr(C)]
#[derive(Clone, Copy, Debug, Default)]
pub struct EglSpirvCbufDescriptor {
    pub index: u32,
    pub count: u32,
}

#[repr(C)]
#[derive(Clone, Copy, Debug, Default)]
pub struct EglSpirvSsboDescriptor {
    pub cbuf_index: u32,
    pub cbuf_offset: u32,
    pub count: u32,
    pub indirect_offset: u32,
    pub is_written: u8,
    pub _pad: [u8; 3],
}

#[repr(C)]
#[derive(Clone, Copy, Debug, Default)]
pub struct EglSpirvTextureBufferDescriptor {
    pub cbuf_index: u32,
    pub cbuf_offset: u32,
    pub shift_left: u32,
    pub secondary_cbuf_index: u32,
    pub secondary_cbuf_offset: u32,
    pub secondary_shift_left: u32,
    pub count: u32,
    pub size_shift: u32,
    pub handle_program: u32,
    pub has_secondary: u8,
    pub _pad: [u8; 3],
}

#[repr(C)]
#[derive(Clone, Copy, Debug, Default)]
pub struct EglSpirvImageBufferDescriptor {
    pub format: u32,
    pub cbuf_index: u32,
    pub cbuf_offset: u32,
    pub count: u32,
    pub size_shift: u32,
    pub handle_program: u32,
    pub is_written: u8,
    pub is_read: u8,
    pub is_integer: u8,
    pub _pad: u8,
}

#[repr(C)]
#[derive(Clone, Copy, Debug, Default)]
pub struct EglSpirvTextureDescriptor {
    pub type_: u32,
    pub cbuf_index: u32,
    pub cbuf_offset: u32,
    pub shift_left: u32,
    pub secondary_cbuf_index: u32,
    pub secondary_cbuf_offset: u32,
    pub secondary_shift_left: u32,
    pub count: u32,
    pub size_shift: u32,
    pub handle_program: u32,
    pub is_depth: u8,
    pub is_multisample: u8,
    pub is_integer: u8,
    pub has_secondary: u8,
}

#[repr(C)]
#[derive(Clone, Copy, Debug, Default)]
pub struct EglSpirvImageDescriptor {
    pub type_: u32,
    pub format: u32,
    pub cbuf_index: u32,
    pub cbuf_offset: u32,
    pub count: u32,
    pub size_shift: u32,
    pub handle_program: u32,
    pub is_written: u8,
    pub is_read: u8,
    pub is_integer: u8,
    pub _pad: u8,
}

#[repr(C)]
#[derive(Clone, Copy, Debug)]
pub struct EglShaderInfoSummary {
    pub constant_buffer_mask: u32,
    pub constant_buffer_used_sizes: [u32; MAX_CBUFS],
    pub used_constant_buffer_types: u32,
    pub used_storage_buffer_types: u32,
    pub used_indirect_cbuf_types: u32,
    pub nvn_buffer_base: u32,
    pub nvn_buffer_used_mask: u32,
    pub used_clip_distances: u32,
    pub stores_frag_color_mask: u32,
    pub frag_color_components: [u8; 8],
    pub uses_workgroup_id: u8,
    pub uses_local_invocation_id: u8,
    pub uses_invocation_id: u8,
    pub uses_invocation_info: u8,
    pub uses_sample_id: u8,
    pub uses_is_helper_invocation: u8,
    pub uses_subgroup_invocation_id: u8,
    pub uses_subgroup_shuffles: u8,
    pub uses_quad_shuffles: u8,
    pub uses_subgroup_vote: u8,
    pub uses_subgroup_mask: u8,
    pub uses_fswzadd: u8,
    pub uses_fp16: u8,
    pub uses_fp64: u8,
    pub uses_fp16_denorms_flush: u8,
    pub uses_fp16_denorms_preserve: u8,
    pub uses_fp32_denorms_flush: u8,
    pub uses_fp32_denorms_preserve: u8,
    pub uses_int8: u8,
    pub uses_int16: u8,
    pub uses_int64: u8,
    pub uses_local_memory: u8,
    pub uses_global_memory: u8,
    pub stores_global_memory: u8,
    pub requires_coherent_global_memory: u8,
    pub requires_coherent_image_memory: u8,
    pub uses_cooperative_matrix: u8,
    pub requires_full_subgroups: u8,
    pub native_global_bounds: u8,
    pub uses_cbuf_indirect: u8,
    pub uses_rescaling_uniform: u8,
    pub uses_render_area: u8,
    pub stores_frag_depth: u8,
    pub stores_sample_mask: u8,
    pub uses_demote_to_helper_invocation: u8,
    pub uses_derivatives: u8,
    pub uses_typeless_image_reads: u8,
    pub uses_typeless_image_writes: u8,
    pub uses_shared_increment: u8,
    pub uses_shared_decrement: u8,
    pub uses_global_increment: u8,
    pub uses_global_decrement: u8,
    pub uses_atomic_f32_add: u8,
    pub uses_atomic_s32_min: u8,
    pub uses_atomic_s32_max: u8,
    pub uses_int64_bit_atomics: u8,
    pub is_task: u8,
    pub is_mesh: u8,
    pub uses_push_constants: u8,
    pub uses_image_1d: u8,
    pub uses_sampled_1d: u8,
    pub uses_image_buffers: u8,
    pub uses_atomic_image_u32: u8,
    pub removed_conditional_barrier: u8,
    pub uses_shadow_lod: u8,
    pub _pad_flags: [u8; 1],
    pub constant_buffer_descriptors: [EglSpirvCbufDescriptor; MAX_CBUFS],
    pub constant_buffer_descriptor_count: usize,
    pub storage_buffer_descriptors: [EglSpirvSsboDescriptor; MAX_SSBOS],
    pub storage_buffer_descriptor_count: usize,
    pub texture_buffer_descriptors: *mut EglSpirvTextureBufferDescriptor,
    pub texture_buffer_descriptor_count: usize,
    pub image_buffer_descriptors: *mut EglSpirvImageBufferDescriptor,
    pub image_buffer_descriptor_count: usize,
    pub texture_descriptors: *mut EglSpirvTextureDescriptor,
    pub texture_descriptor_count: usize,
    pub image_descriptors: *mut EglSpirvImageDescriptor,
    pub image_descriptor_count: usize,
}

impl Default for EglShaderInfoSummary {
    fn default() -> Self {
        // SAFETY: all fields are integers, fixed arrays of zeroable types, or null pointers.
        unsafe { std::mem::zeroed() }
    }
}

#[repr(C)]
#[derive(Clone, Copy, Debug)]
pub struct EglSpirvCompileOutput {
    pub spirv_words: *mut u32,
    pub word_count: usize,
    pub fallback_to_maxwell: u8,
    pub _pad: [u8; 3],
    pub fallback_offset: u32,
    pub fallback_opcode: u32,
    pub error_offset: u32,
    pub error: *mut c_char,
    pub error_len: usize,
    pub updated_bindings: EglSpirvBindings,
    pub _pad_bindings: u32,
    pub info: EglShaderInfoSummary,
}

impl Default for EglSpirvCompileOutput {
    fn default() -> Self {
        // SAFETY: all fields are integers, null pointers, or zeroable C structs.
        unsafe { std::mem::zeroed() }
    }
}

const _: () = {
    assert!(std::mem::size_of::<EglAmpereInstruction>() == 16);
    assert!(std::mem::size_of::<EglSpirvCoopLayout>() == 60);
    assert!(std::mem::size_of::<EglSpirvProfile>() == 120);
    assert!(std::mem::size_of::<EglSpirvBindings>() == 28);
    assert!(std::mem::size_of::<EglSpirvCbufEntry>() == 12);
    assert!(std::mem::size_of::<EglSpirvTextureTypeEntry>() == 8);
    assert!(std::mem::size_of::<EglSpirvTextureFormatEntry>() == 8);
    assert!(std::mem::size_of::<EglSpirvStoragePtrEntry>() == 16);
    assert!(std::mem::size_of::<EglSpirvCbufReplaceEntry>() == 12);
    assert!(std::mem::size_of::<EglSpirvCbufDescriptor>() == 8);
    assert!(std::mem::size_of::<EglSpirvSsboDescriptor>() == 20);
    assert!(std::mem::size_of::<EglSpirvTextureBufferDescriptor>() == 40);
    assert!(std::mem::size_of::<EglSpirvImageBufferDescriptor>() == 28);
    assert!(std::mem::size_of::<EglSpirvTextureDescriptor>() == 44);
    assert!(std::mem::size_of::<EglSpirvImageDescriptor>() == 32);

    #[cfg(target_pointer_width = "64")]
    {
        assert!(std::mem::size_of::<EglSpirvCompileInput>() == 400);
        assert!(std::mem::offset_of!(EglSpirvCompileInput, code) == 96);
        assert!(std::mem::offset_of!(EglSpirvCompileInput, cbufs) == 168);
        assert!(std::mem::offset_of!(EglSpirvCompileInput, profile) == 248);
        assert!(std::mem::offset_of!(EglSpirvCompileInput, bindings) == 368);

        assert!(std::mem::size_of::<EglShaderInfoSummary>() == 1672);
        assert!(std::mem::offset_of!(EglShaderInfoSummary, constant_buffer_descriptors) == 168);
        assert!(std::mem::offset_of!(EglShaderInfoSummary, storage_buffer_descriptors) == 320);
        assert!(std::mem::offset_of!(EglShaderInfoSummary, texture_buffer_descriptors) == 1608);
        assert!(std::mem::offset_of!(EglShaderInfoSummary, image_descriptor_count) == 1664);

        assert!(std::mem::size_of::<EglSpirvCompileOutput>() == 1752);
        assert!(std::mem::offset_of!(EglSpirvCompileOutput, error) == 32);
        assert!(std::mem::offset_of!(EglSpirvCompileOutput, updated_bindings) == 48);
        assert!(std::mem::offset_of!(EglSpirvCompileOutput, info) == 80);
    }
};

// SAFETY: When `count > 0`, `ptr_val` must point to `count` initialized, properly aligned `T`
// elements valid for reads for lifetime `'a` with no concurrent mutation.
#[inline]
unsafe fn checked_slice<'a, T>(ptr_val: *const T, count: usize) -> Option<&'a [T]> {
    if count == 0 {
        return Some(&[]);
    }
    if ptr_val.is_null() || !(ptr_val as usize).is_multiple_of(std::mem::align_of::<T>()) {
        return None;
    }
    let bytes = std::mem::size_of::<T>().checked_mul(count)?;
    if bytes > isize::MAX as usize {
        return None;
    }
    // SAFETY: `ptr_val` is non-null, aligned, `count * size_of::<T>() <= isize::MAX`, and caller
    // guarantees `count` initialized `T` elements are readable for `'a`.
    Some(unsafe { std::slice::from_raw_parts(ptr_val, count) })
}

#[inline]
fn is_valid_mut_ptr<T>(ptr_val: *mut T, count: usize) -> bool {
    if count == 0 {
        return true;
    }
    if ptr_val.is_null() || !(ptr_val as usize).is_multiple_of(std::mem::align_of::<T>()) {
        return false;
    }
    std::mem::size_of::<T>()
        .checked_mul(count)
        .is_some_and(|b| b <= isize::MAX as usize)
}

// SAFETY: When `ptr_val` is non-null and aligned, it must point to a valid, initialized `T`.
#[inline]
unsafe fn read_aligned<T: Copy>(ptr_val: *const T) -> Option<T> {
    if ptr_val.is_null() || !(ptr_val as usize).is_multiple_of(std::mem::align_of::<T>()) {
        return None;
    }
    // SAFETY: `ptr_val` is non-null and aligned; caller guarantees it points to a valid `T`.
    Some(unsafe { ptr::read(ptr_val) })
}

macro_rules! map_c_struct {
    (
        $dst:ident, $src:expr,
        $(copy: [$($copy:ident),* $(,)?],)?
        $(from_u8: [$($fb:ident),* $(,)?],)?
        $(to_u8: [$($tb:ident),* $(,)?],)?
        $(extra: { $($extra:tt)* })?
    ) => {
        $dst {
            $($($copy: $src.$copy,)*)?
            $($($fb: $src.$fb != 0,)*)?
            $($($tb: u8::from($src.$tb),)*)?
            $($($extra)*)?
        }
    };
}

fn convert_profile(p: &EglSpirvProfile) -> Profile {
    map_c_struct!(
        Profile, p,
        copy: [
            supported_spirv, max_subgroup_size, supported_subgroup_stages,
            max_user_clip_distances, min_ssbo_alignment,
        ],
        from_u8: [
            unified_descriptor_binding, support_descriptor_aliasing, support_int8,
            support_uniform_and_storage_buffer_8bit, support_storage_buffer_8bit,
            support_int16, support_uniform_and_storage_buffer_16bit, support_storage_buffer_16bit,
            support_int64, support_float16, support_float64, support_float_controls,
            support_explicit_workgroup_layout, support_workgroup_layout_8bit_access,
            support_workgroup_layout_16bit_access, support_vote, support_shuffle_relative,
            support_quad_shuffles, support_demote_to_helper_invocation, support_int64_atomics,
            support_shared_int64_atomics, support_typeless_image_loads,
            warp_size_potentially_larger_than_guest, lower_left_origin_mode,
            has_broken_spirv_clamp, has_broken_fp16_float_controls, has_broken_fp32_denorm_flush,
        ],
        extra: {
            coop_layout: map_c_struct!(
                CoopConfig, p.coop_layout,
                copy: [tile_m, tile_n, tile_k, subgroup_size, a_word_map, b_word_map, c_word_map, d_word_map],
                from_u8: [supported, use_fp16_accum],
            ),
        }
    )
}

fn convert_bindings(b: &EglSpirvBindings) -> Bindings {
    map_c_struct!(
        Bindings, b,
        copy: [
            unified, uniform_buffer, storage_buffer, texture, image,
            texture_scaling_index, image_scaling_index,
        ],
    )
}

// SAFETY: When `count > 0`, `ptr_val` must point to `count` valid, aligned `T` elements.
unsafe fn ingest_slice<T: Copy>(
    ptr_val: *const T,
    count: usize,
    err: &'static str,
    mut insert: impl FnMut(&T),
) -> Result<(), &'static str> {
    // SAFETY: Caller guarantees `ptr_val` covers `count` valid `T` elements when `count > 0`.
    for entry in unsafe { checked_slice(ptr_val, count) }.ok_or(err)? {
        insert(entry);
    }
    Ok(())
}

// SAFETY: Every non-empty pointer/count pair inside `input` must reference valid, initialized
// elements for the duration of this call.
unsafe fn parse_owned_input(input: &EglSpirvCompileInput) -> Result<OwnedCompileInput, &'static str> {
    let stage = Stage::from_u32(input.stage).ok_or("invalid shader stage")?;
    if input.local_memory_size > crate::spirv_emit::MAX_LOCAL_MEMORY_BYTES {
        return Err("local_memory_size exceeds maximum supported limit (4 MiB)");
    }
    // SAFETY: Caller guarantees `input.code` covers `input.code_count` valid instructions.
    let code_raw =
        unsafe { checked_slice(input.code, input.code_count) }.ok_or("invalid shader code slice")?;
    let code = code_raw
        .iter()
        .map(|insn| Instruction { words: insn.words })
        .collect();

    let mut snapshot = SnapshotEnv::default();
    // SAFETY: Caller guarantees each non-empty snapshot slice in `input` covers its declared count.
    unsafe {
        ingest_slice(input.cbufs, input.cbuf_count, "invalid cbuf slice", |e| {
            snapshot.cbufs.insert((e.index, e.offset), e.value);
        })?;
        ingest_slice(
            input.texture_types,
            input.texture_type_count,
            "invalid texture_types slice",
            |e| {
                snapshot.texture_types.insert(e.handle, e.texture_type);
            },
        )?;
        ingest_slice(
            input.texture_formats,
            input.texture_format_count,
            "invalid texture_formats slice",
            |e| {
                snapshot.texture_formats.insert(e.handle, e.pixel_format);
            },
        )?;
        ingest_slice(
            input.storage_ptrs,
            input.storage_ptr_count,
            "invalid storage_ptrs slice",
            |e| {
                snapshot.storage_ptrs.insert(e.key, e.is_mapped != 0);
            },
        )?;
        ingest_slice(
            input.replacements,
            input.replacement_count,
            "invalid replacements slice",
            |e| {
                snapshot
                    .replacements
                    .insert((e.bank, e.offset), e.replace_constant);
            },
        )?;
    }

    Ok(OwnedCompileInput {
        stage,
        program_key: input.program_key,
        code,
        workgroup_size: input.workgroup_size,
        local_memory_size: input.local_memory_size,
        shared_memory_size: input.shared_memory_size,
        profile: convert_profile(&input.profile),
        bindings: convert_bindings(&input.bindings),
        snapshot,
    })
}

fn box_slice_into_raw<T>(vec: Vec<T>) -> (*mut T, usize) {
    if vec.is_empty() {
        return (ptr::null_mut(), 0);
    }
    let len = vec.len();
    let boxed: Box<[T]> = vec.into_boxed_slice();
    (Box::into_raw(boxed) as *mut T, len)
}

fn box_mapped<T, U>(items: &[T], f: impl FnMut(&T) -> U) -> (*mut U, usize) {
    box_slice_into_raw(items.iter().map(f).collect())
}

fn box_error_into_raw(msg: &str) -> (*mut c_char, usize) {
    let bytes = if msg.is_empty() {
        b"ampere_spirv FFI error".to_vec()
    } else {
        msg.as_bytes().to_vec()
    };
    let (ptr, len) = box_slice_into_raw(bytes);
    (ptr as *mut c_char, len)
}

fn make_error_output(msg: &str) -> EglSpirvCompileOutput {
    let mut out = EglSpirvCompileOutput::default();
    let (err_ptr, err_len) = box_error_into_raw(msg);
    out.error = err_ptr;
    out.error_len = err_len;
    out
}

// SAFETY: If `ptr_val` is non-null and `len > 0`, `(ptr_val, len)` must have been produced by
// `Box::into_raw` on a `Box<[T]>` and not yet freed.
unsafe fn free_raw_slice<T>(ptr_val: *mut T, len: usize) {
    if !ptr_val.is_null()
        && len > 0
        && (ptr_val as usize).is_multiple_of(std::mem::align_of::<T>())
    {
        let slice_ptr = ptr::slice_from_raw_parts_mut(ptr_val, len);
        // SAFETY: Caller guarantees `slice_ptr` owns a live `Box<[T]>` allocation of length `len`.
        drop(unsafe { Box::from_raw(slice_ptr) });
    }
}

fn write_outcome_to_c(outcome: CompileOutcome, out: &mut EglSpirvCompileOutput) {
    *out = EglSpirvCompileOutput::default();
    out.updated_bindings = EglSpirvBindings {
        unified: outcome.updated_bindings.unified,
        uniform_buffer: outcome.updated_bindings.uniform_buffer,
        storage_buffer: outcome.updated_bindings.storage_buffer,
        texture: outcome.updated_bindings.texture,
        image: outcome.updated_bindings.image,
        texture_scaling_index: outcome.updated_bindings.texture_scaling_index,
        image_scaling_index: outcome.updated_bindings.image_scaling_index,
    };

    if let Some(fb) = outcome.fallback {
        out.fallback_to_maxwell = 1;
        out.fallback_offset = fb.offset;
        out.fallback_opcode = fb.opcode;
        return;
    }

    if outcome.spirv_words.is_empty() {
        out.fallback_to_maxwell = 1;
        let (err_ptr, err_len) = box_error_into_raw("ampere_spirv produced empty SPIR-V output");
        out.error = err_ptr;
        out.error_len = err_len;
        return;
    }

    let (words_ptr, words_len) = box_slice_into_raw(outcome.spirv_words);
    out.spirv_words = words_ptr;
    out.word_count = words_len;
    out.info = info_to_c(&outcome.info);
}

fn info_to_c(info: &ShaderInfo) -> EglShaderInfoSummary {
    let mut out = map_c_struct!(
        EglShaderInfoSummary, info,
        copy: [
            constant_buffer_mask, constant_buffer_used_sizes, used_constant_buffer_types,
            used_storage_buffer_types, used_indirect_cbuf_types, nvn_buffer_base,
            nvn_buffer_used_mask, used_clip_distances, stores_frag_color_mask,
            frag_color_components,
        ],
        to_u8: [
            uses_workgroup_id, uses_local_invocation_id, uses_invocation_id,
            uses_invocation_info, uses_sample_id, uses_is_helper_invocation,
            uses_subgroup_invocation_id, uses_subgroup_shuffles, uses_quad_shuffles,
            uses_subgroup_vote, uses_subgroup_mask, uses_fswzadd, uses_fp16, uses_fp64,
            uses_fp16_denorms_flush, uses_fp16_denorms_preserve, uses_fp32_denorms_flush,
            uses_fp32_denorms_preserve, uses_int8, uses_int16, uses_int64, uses_local_memory,
            uses_global_memory, stores_global_memory, requires_coherent_global_memory,
            requires_coherent_image_memory, uses_cooperative_matrix, requires_full_subgroups,
            native_global_bounds, uses_cbuf_indirect, uses_rescaling_uniform, uses_render_area,
            stores_frag_depth, stores_sample_mask, uses_demote_to_helper_invocation,
            uses_derivatives, uses_typeless_image_reads, uses_typeless_image_writes,
            uses_shared_increment, uses_shared_decrement, uses_global_increment,
            uses_global_decrement, uses_atomic_f32_add, uses_atomic_s32_min,
            uses_atomic_s32_max, uses_int64_bit_atomics, is_task, is_mesh,
            uses_push_constants, uses_image_1d, uses_sampled_1d, uses_image_buffers,
            uses_atomic_image_u32, removed_conditional_barrier, uses_shadow_lod,
        ],
        extra: { ..Default::default() }
    );

    let cbuf_n = info.constant_buffer_descriptors.len().min(MAX_CBUFS);
    for (i, d) in info.constant_buffer_descriptors.iter().take(cbuf_n).enumerate() {
        out.constant_buffer_descriptors[i] = map_c_struct!(
            EglSpirvCbufDescriptor, d,
            copy: [index, count],
        );
    }
    out.constant_buffer_descriptor_count = cbuf_n;

    let ssbo_n = info.storage_buffer_descriptors.len().min(MAX_SSBOS);
    for (i, d) in info.storage_buffer_descriptors.iter().take(ssbo_n).enumerate() {
        out.storage_buffer_descriptors[i] = map_c_struct!(
            EglSpirvSsboDescriptor, d,
            copy: [cbuf_index, cbuf_offset, count, indirect_offset],
            to_u8: [is_written],
            extra: { _pad: [0; 3] }
        );
    }
    out.storage_buffer_descriptor_count = ssbo_n;

    (out.texture_buffer_descriptors, out.texture_buffer_descriptor_count) =
        box_mapped(&info.texture_buffer_descriptors, |d| {
            map_c_struct!(
                EglSpirvTextureBufferDescriptor, d,
                copy: [
                    cbuf_index, cbuf_offset, shift_left, secondary_cbuf_index,
                    secondary_cbuf_offset, secondary_shift_left, count, size_shift, handle_program,
                ],
                to_u8: [has_secondary],
                extra: { _pad: [0; 3] }
            )
        });
    (out.image_buffer_descriptors, out.image_buffer_descriptor_count) =
        box_mapped(&info.image_buffer_descriptors, |d| {
            map_c_struct!(
                EglSpirvImageBufferDescriptor, d,
                copy: [format, cbuf_index, cbuf_offset, count, size_shift, handle_program],
                to_u8: [is_written, is_read, is_integer],
                extra: { _pad: 0 }
            )
        });
    (out.texture_descriptors, out.texture_descriptor_count) =
        box_mapped(&info.texture_descriptors, |d| {
            map_c_struct!(
                EglSpirvTextureDescriptor, d,
                copy: [
                    type_, cbuf_index, cbuf_offset, shift_left, secondary_cbuf_index,
                    secondary_cbuf_offset, secondary_shift_left, count, size_shift, handle_program,
                ],
                to_u8: [is_depth, is_multisample, is_integer, has_secondary],
            )
        });
    (out.image_descriptors, out.image_descriptor_count) =
        box_mapped(&info.image_descriptors, |d| {
            map_c_struct!(
                EglSpirvImageDescriptor, d,
                copy: [type_, format, cbuf_index, cbuf_offset, count, size_shift, handle_program],
                to_u8: [is_written, is_read, is_integer],
                extra: { _pad: 0 }
            )
        });
    out
}

/// Compiles a single SM86 shader described by `input` into SPIR-V 1.6 words in `out_output`.
///
/// # Safety
///
/// `input` must be null or point to a valid [`EglSpirvCompileInput`] whose inner slices cover
/// their declared counts; `out_output` must be null or point to a valid, aligned, writable
/// [`EglSpirvCompileOutput`].
#[unsafe(no_mangle)]
pub unsafe extern "C" fn egl_ampere_spirv_compile(
    input: *const EglSpirvCompileInput,
    out_output: *mut EglSpirvCompileOutput,
) -> i32 {
    let out_valid = !out_output.is_null() && is_valid_mut_ptr(out_output, 1);
    // SAFETY: Caller guarantees `input` and `out_output` satisfy the C ABI contract above;
    // `out_valid` confirms `out_output` is non-null and aligned before any write.
    let res = catch_unwind(AssertUnwindSafe(|| unsafe {
        if !out_valid {
            return -1;
        }
        let Some(c_in) = read_aligned(input) else {
            ptr::write(
                out_output,
                make_error_output("null or unaligned compile input pointer"),
            );
            return -1;
        };
        let owned = match parse_owned_input(&c_in) {
            Ok(owned) => owned,
            Err(reason) => {
                ptr::write(out_output, make_error_output(reason));
                return -1;
            }
        };
        let outcome = compile_shader(&owned.as_lower_input());
        let mut c_out = EglSpirvCompileOutput::default();
        write_outcome_to_c(outcome, &mut c_out);
        ptr::write(out_output, c_out);
        0
    }));
    match res {
        Ok(code) => code,
        Err(_) => {
            if out_valid {
                // SAFETY: `out_valid` verified `out_output` is non-null, aligned, and writable.
                unsafe {
                    ptr::write(
                        out_output,
                        make_error_output("panic during SM86 SPIR-V compilation"),
                    );
                }
            }
            -1
        }
    }
}

/// Compiles a batch of `count` SM86 shaders from `inputs` into `outputs`.
///
/// # Safety
///
/// When `count > 0`, `inputs` and `outputs` must point to `count` valid, aligned elements
/// (`outputs` writable), and each input's inner pointers must cover its declared counts.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn egl_ampere_spirv_compile_batch(
    inputs: *const EglSpirvCompileInput,
    count: usize,
    outputs: *mut EglSpirvCompileOutput,
) -> i32 {
    let outputs_valid = count > 0 && !outputs.is_null() && is_valid_mut_ptr(outputs, count);
    // SAFETY: Caller guarantees `inputs` and `outputs` satisfy the C ABI contract above;
    // `outputs_valid` confirms `outputs` is non-null, aligned, and covers `count` elements.
    let res = catch_unwind(AssertUnwindSafe(|| unsafe {
        if count == 0 {
            return 0;
        }
        if !outputs_valid {
            return -1;
        }
        for i in 0..count {
            ptr::write(outputs.add(i), EglSpirvCompileOutput::default());
        }
        let Some(c_inputs) = checked_slice(inputs, count) else {
            ptr::write(
                outputs,
                make_error_output("null or unaligned batch inputs pointer"),
            );
            return -1;
        };
        let mut owned_inputs = Vec::with_capacity(count);
        for (idx, c_in) in c_inputs.iter().enumerate() {
            match parse_owned_input(c_in) {
                Ok(owned) => owned_inputs.push(owned),
                Err(reason) => {
                    ptr::write(outputs.add(idx), make_error_output(reason));
                    return -1;
                }
            }
        }
        let outcomes = compile_batch(&owned_inputs);
        let c_outs = std::slice::from_raw_parts_mut(outputs, count);
        for (outcome, slot) in outcomes.into_iter().zip(c_outs.iter_mut()) {
            let mut c_out = EglSpirvCompileOutput::default();
            write_outcome_to_c(outcome, &mut c_out);
            *slot = c_out;
        }
        0
    }));
    match res {
        Ok(code) => code,
        Err(_) => {
            if outputs_valid {
                for i in 0..count {
                    let val = if i == 0 {
                        make_error_output("panic during SM86 SPIR-V batch compilation")
                    } else {
                        EglSpirvCompileOutput::default()
                    };
                    // SAFETY: `outputs_valid` verified `outputs` covers `count` aligned writable slots.
                    unsafe {
                        ptr::write(outputs.add(i), val);
                    }
                }
            }
            -1
        }
    }
}

/// Frees heap buffers owned by `output` and resets its fields to default.
///
/// # Safety
///
/// `output` must be null or point to a valid, aligned [`EglSpirvCompileOutput`] produced by
/// [`egl_ampere_spirv_compile`] or [`egl_ampere_spirv_compile_batch`] (or already zeroed).
#[unsafe(no_mangle)]
pub unsafe extern "C" fn egl_ampere_spirv_free(output: *mut EglSpirvCompileOutput) {
    // SAFETY: Caller guarantees `output` is null or points to a valid, aligned
    // `EglSpirvCompileOutput` whose owned buffers were allocated by this module.
    let _ = catch_unwind(AssertUnwindSafe(|| unsafe {
        if output.is_null()
            || !(output as usize).is_multiple_of(std::mem::align_of::<EglSpirvCompileOutput>())
        {
            return;
        }
        let out = &mut *output;
        free_raw_slice(out.spirv_words, out.word_count);
        if !out.error.is_null() && out.error_len > 0 {
            free_raw_slice(out.error as *mut u8, out.error_len);
        }
        free_raw_slice(
            out.info.texture_buffer_descriptors,
            out.info.texture_buffer_descriptor_count,
        );
        free_raw_slice(
            out.info.image_buffer_descriptors,
            out.info.image_buffer_descriptor_count,
        );
        free_raw_slice(
            out.info.texture_descriptors,
            out.info.texture_descriptor_count,
        );
        free_raw_slice(
            out.info.image_descriptors,
            out.info.image_descriptor_count,
        );
        *out = EglSpirvCompileOutput::default();
    }));
}

#[cfg(test)]
mod tests {
    use super::*;

    fn empty_compile_input() -> EglSpirvCompileInput {
        // SAFETY: all fields are integers, null pointers, or zeroable C structs; non-zero defaults are set below.
        let mut input: EglSpirvCompileInput = unsafe { std::mem::zeroed() };
        input.texture_bound = u32::MAX;
        input.workgroup_size = [1, 1, 1];
        input
    }

    #[test]
    fn ffi_error_and_fallback_paths_populate_error_message() {
        let mut out = EglSpirvCompileOutput::default();
        // SAFETY: `out` is a valid stack-allocated `EglSpirvCompileOutput` and `invalid_slice_in`
        // has `code = null`, `code_count = 1` which `checked_slice` rejects safely.
        unsafe {
            assert_eq!(egl_ampere_spirv_compile(ptr::null(), &mut out), -1);
            assert!(!out.error.is_null());
            assert!(out.error_len > 0);
            egl_ampere_spirv_free(&mut out);
            assert!(out.error.is_null() && out.error_len == 0);

            let mut invalid_slice_in = empty_compile_input();
            invalid_slice_in.stage = 5;
            invalid_slice_in.code = ptr::null();
            invalid_slice_in.code_count = 1;
            assert_eq!(egl_ampere_spirv_compile(&invalid_slice_in, &mut out), -1);
            assert!(!out.error.is_null());
            assert!(out.error_len > 0);
            egl_ampere_spirv_free(&mut out);

            let exit_insn = [EglAmpereInstruction {
                words: [0x0000_794d, 0, 0x0380_0000, 0],
            }];
            let mut non_compute = empty_compile_input();
            non_compute.stage = Stage::VertexB as u32;
            non_compute.code = exit_insn.as_ptr();
            non_compute.code_count = exit_insn.len();
            non_compute.profile.supported_spirv = 0x0001_0600;
            assert_eq!(egl_ampere_spirv_compile(&non_compute, &mut out), 0);
            assert_eq!(out.fallback_to_maxwell, 1);
            assert!(out.error.is_null());
            assert_eq!(out.error_len, 0);
            egl_ampere_spirv_free(&mut out);

            let mut outs = [EglSpirvCompileOutput::default(); 2];
            assert_eq!(
                egl_ampere_spirv_compile_batch(ptr::null(), outs.len(), outs.as_mut_ptr()),
                -1
            );
            assert!(!outs[0].error.is_null());
            assert!(outs[0].error_len > 0);
            for slot in &mut outs {
                egl_ampere_spirv_free(slot);
            }
        }
    }
}
