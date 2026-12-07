# `shader_recompiler` — Native SM86 IR & Direct SPIR-V

Start with the [Vulkan pipeline cache](../../src/emulation/nx2/video_core/renderer_vulkan/vk_pipeline_cache.cpp), [shader environment](../../src/emulation/nx2/video_core/shader_environment.h), and [shader cache](../../src/emulation/nx2/video_core/shader_cache.h).

- **Core split:** `src/emulation/nx1/shader_recompiler/` (`nx1_shader_recompiler` + `ALIAS shader_recompiler`) is Maxwell-only (`frontend/ampere/` and the `eglantine_rs` link removed). `src/emulation/nx2/shader_recompiler/` (`nx2_shader_recompiler`) owns native SM86 IR translation (`IR::NUM_REGS = 319`: `R0..R254`, `RZ`, `UR0..UR62`) and links `eglantine_rs` for direct SM86 compute.

## Two-Tier Native SM86 Compilation (`nx2`)

- **Tier 1 (Direct SM86 compute):** Both live `GenericEnvironment` and cached `FileEnvironment` compute stages first try the Rust SM86-to-SPIR-V 1.6 compiler when the build includes `EGLANTINE_ENABLE_RUST_AMP_SPIRV`. `TryCompileDirectSm86Snapshot` (`vk_pipeline_cache.cpp`) gates direct compilation on `profile.support_vulkan_memory_model` and empty `cbuf_replacements`. Set `EDEN_NX2_DIRECT_SM86=0` to disable that attempt. Compute proceeds to Tier 2 C++ native IR when the direct attempt is unavailable or yields no module. Expanded Rust SM86 compute coverage (`rust/crates/ampere_spirv/`) includes `MOVM`, `LDSM`, textures/surfaces, `ATOMG`, `ATOMS.CAS`, `UIADD3`, `F2I`/`I2F`, `HFMA2`, indexed `ULDC`, and `SHF`/`SHFL`.
- **Tier 2 (Universal native C++ IR):** Vulkan calls `Shader::Ampere::TryTranslateProgram` for captured 128-bit SM86 programs on all graphics stages and on compute fallbacks from Tier 1 (throwing `Shader::RuntimeError` with `(stage, offset, opcode, reason)` on unsupported instructions). It emits `Shader::IR` with first-class `UR0..UR62` (`Bits(16, 6)` / `URZ=63`) and `UP0..UP6` (including `PLOP3`/`UPLOP3` LUT & `p2` decoding, `ATOMG`/`RED` `UR + R[base_reg]` global addressing, and `UBRX` `0x958` jump-table tracking with `R2UR`/`UMOV` forwarding) and reuses `Maxwell::OptimizeAndFinalizeProgram`. Graphics stage-cache misses use this same path, with `StageCache::Recorder` forwarding the native instructions. The legacy `LowerToMaxwell` Maxwell-SASS lowering path has been retired.
- **Warm precache alignment:** `ComputeNativeDiscoveryHash` and `PackNativeSm86Blob` / `TryUnpackNativeSm86Blob` align warm compute entries (`WarmCacheVersion = 37`, `WarmBuilderVersion = 4` in `src/emulation/nx2/video_core/shader_warm/warm_records.{h,cpp}`, `shader_warm_builder.cpp`) with runtime discovery keys.
- **Rejection & eviction:** `ShaderCache` and `Vulkan::PipelineCache::OnDebugRejectionsRefreshed` evict rejected/invalid pipelines; `EvictFailedLazyShader` / `EvictFailedLazyShaders` / `TryGetResolved` (null-guarding `gpu_memory`) evict failed native `ShaderInfo` entries; `ShaderCache::ComputeNativeKey()` reports bound compute keys.

The native C++ files live under `src/emulation/nx2/shader_recompiler/frontend/ampere/`.

| File | Responsibility |
|---|---|
| `native_translate.h` | Declares the shader translation result, runtime switch, and counters. |
| `translate/native_translate.cpp` | Coordinates structured translation and shared IR finalization and records success and fallback counts. |
| `translate/control_flow.h` | Declares the structured IR builder and its fallback result. |
| `translate/control_flow.cpp` | Builds the abstract syntax list from native control flow and translates its basic blocks. |
| `translate/translator.h` | Declares instruction translation and the operand helpers. |
| `translate/translator.cpp` | Decodes supported SM86 instruction forms into IR operations. |

## Cross-Language & IR Invariants

- **Direct SPIR-V FFI error contract.** With a valid output slot, the single-compile C ABI reports hard errors in `out.error` and `out.error_len` and returns `-1`. An unexpectedly empty module sets the fallback flag and supplies an error message. A graceful Rust `FallbackToMaxwell` sets the fallback flag, offset, and opcode and leaves the error pointer null and the length zero. Vulkan can still try native C++ IR after a Rust fallback. See [`ffi.rs`](../../rust/crates/ampere_spirv/src/ffi.rs).
- **Geometry exit envelope:** `ProgramCaptureState` recognizes the geometry preamble and captures through the exit handler, including when the body uses a computed branch, and treats a predicated `CALL.REL.NOINC` as a jump so it does not hold back main `EXIT` capture. Experimental geometry stage is opt-in via `EDEN_NX2_EXPERIMENTAL_GEOMETRY=1`.
- **IR edge invariants:**
  - `ConstantPropagationPass` (`ir_opt/constant_propagation_pass.cpp`) handles zero-width and 32-bit `BitFieldUExtract` without shifting by 32.
  - `TexturePass::TryGetConstBuffer()` (`ir_opt/texture_pass.cpp`) tracks `CompositeExtractU32x2` word byte offsets.
  - `IR::Inst::SetArg()` / `AddPhiOperand()` (`frontend/ir/microinstruction.cpp`) resolve immediate `Phi` operands before DCE.
  - `SsaRewritePass::GetConcreteType()` (`ir_opt/ssa_rewrite_pass.cpp`) tracks visited instructions to avoid revisiting cyclic opaque phis.
  - `R2P` (`frontend/maxwell/translate/impl/move_register_to_predicate.cpp`) uses an immediate-mask fast path without `GetZeroFromOp` pseudo-ops.
  - SPIR-V `PatchPhiNodes()` (`backend/spirv/emit_spirv.cpp`) rejects missing definitions.

## Verification

- `./build/bin/tests-nx2 "[ampere]"` runs the Ampere suite. `[ampere-native-ir]` exercises synthetic VertexB, Fragment, and Compute programs, structured control flow, and unsupported-opcode diagnostics. `[ampere-lazy-lowering]` exercises live and cached compute paths, including the CTest entry `tests_nx2_ampere_direct_sm86` with `EDEN_NX2_DIRECT_SM86=1`.
- Related test sources in `src/tests/video_core/` include `ampere_native_ir.cpp`, `ampere_native_cfg.cpp`, `ampere_native_texture.cpp`, `ampere_native_alu_int.cpp`, `ampere_native_alu_float.cpp`, `ampere_native_mem_tensor.cpp`, `ampere_native_warp_gfx.cpp`, `ampere_native_parity.cpp`, `ampere_lazy_lowering.cpp`, `ampere_direct_spirv.cpp`, `ampere_program.cpp`, `shader_precache.cpp`, `shader_precache_identity.cpp`, and `shader_ir_edges.cpp`.
- Rust suite: `cargo test --manifest-path rust/Cargo.toml --locked --offline`.
