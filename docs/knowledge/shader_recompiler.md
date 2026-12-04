# `shader_recompiler` — Maxwell/Ampere Lowering & Direct SPIR-V

Start with the [Vulkan pipeline cache](../../src/emulation/nx2/video_core/renderer_vulkan/vk_pipeline_cache.cpp), [shader environment](../../src/emulation/nx2/video_core/shader_environment.h), and [shader cache](../../src/emulation/nx2/video_core/shader_cache.h).

- **Core split:** `src/emulation/nx1/shader_recompiler/` (`nx1_shader_recompiler` + `ALIAS shader_recompiler`) is Maxwell-only (`frontend/ampere/` and the `eglantine_rs` link removed). `src/emulation/nx2/shader_recompiler/` (`nx2_shader_recompiler`) owns Ampere lowering and links `eglantine_rs` for direct SM86 compute.

## Native SM86 IR, Direct SM86 Compute, and Lazy Maxwell Fallback (`nx2`)

- **Vulkan compute.** Both live `GenericEnvironment` and cached `FileEnvironment` stages first try the Rust SM86-to-SPIR-V 1.6 compiler when the build includes `EGLANTINE_ENABLE_RUST_AMP_SPIRV`. `TryCompileDirectSm86Snapshot` (`vk_pipeline_cache.cpp`) gates direct compilation on `profile.support_vulkan_memory_model` and empty `cbuf_replacements`. Set `EDEN_NX2_DIRECT_SM86=0` to disable that attempt. Compute proceeds to native C++ IR when the direct attempt is unavailable or yields no module. Expanded Rust SM86 compute coverage (`rust/crates/ampere_spirv/`) includes `MOVM`, `LDSM`, textures/surfaces, `ATOMG`, `ATOMS.CAS`, `UIADD3`, `F2I`/`I2F`, `HFMA2`, indexed `ULDC`, and `SHF`/`SHFL`.
- **Native C++ IR.** Vulkan tries `Shader::Ampere::TryTranslateProgram` for captured 128-bit SM86 programs on the compute and graphics translation paths. It emits `Shader::IR` with first-class `UR0..UR62` and `UP0..UP6` and reuses `Maxwell::OptimizeAndFinalizeProgram`. Graphics stage-cache misses use this same path, with `StageCache::Recorder` forwarding the native instructions. Set `EDEN_NX2_NATIVE_IR=0` to disable native IR attempts.
- **Lazy Maxwell fallback.** Unsupported SM86 instructions and control flow return a reason, byte offset, and opcode to the Vulkan caller. Vulkan resolves the affected native program via `EnsureLoweredNative` before building the Maxwell CFG. A successful direct Rust or native C++ translation avoids `LowerToMaxwell`. The invocation count is exposed by `ResetLowerToMaxwellInvocationCount` and `LowerToMaxwellInvocationCount` in `VideoCommon`.
- **Warm precache alignment:** `ComputeNativeDiscoveryHash` and `PackNativeSm86Blob` / `TryUnpackNativeSm86Blob` align warm compute entries (`WarmCacheVersion = 37`, `WarmBuilderVersion = 4` in `src/emulation/nx2/video_core/shader_warm/warm_records.{h,cpp}`, `shader_warm_builder.cpp`) with runtime discovery keys.
- **Rejection & eviction:** `ShaderCache` and `Vulkan::PipelineCache::OnDebugRejectionsRefreshed` evict rejected/invalid pipelines; `EvictFailedLazyShader` / `EvictFailedLazyShaders` / `TryGetResolved` (null-guarding `gpu_memory`) evict failed lazy `ShaderInfo` entries; `ShaderCache::ComputeNativeKey()` reports bound compute keys.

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
- **Ampere lowering additions (`nx2`):** `lower_memory_tensor.h` lowers 32-bit `0x38d` (`ATOMS.CAS` / `ATOMS.CAST.SPIN`) via Maxwell `ATOMS.CAS` + `SharedAtomicCompareExchange32` IR/SPIR-V/GLSL; `lower_texture.h` lowers `0xf66` `TLD.SCR.LZ.MS` (bit 78) with a uniform-register handle; `lower_float.h` lowers `0xb06` cbuf `I2F`; `lower_predicate_warp.h` lowers `0x389` `SHFL`.
- **IR edge invariants:**
  - `ConstantPropagationPass` (`ir_opt/constant_propagation_pass.cpp`) handles zero-width and 32-bit `BitFieldUExtract` without shifting by 32.
  - `TexturePass::TryGetConstBuffer()` (`ir_opt/texture_pass.cpp`) tracks `CompositeExtractU32x2` word byte offsets.
  - `IR::Inst::SetArg()` / `AddPhiOperand()` (`frontend/ir/microinstruction.cpp`) resolve immediate `Phi` operands before DCE.
  - `SsaRewritePass::GetConcreteType()` (`ir_opt/ssa_rewrite_pass.cpp`) tracks visited instructions to avoid revisiting cyclic opaque phis.
  - `R2P` (`frontend/maxwell/translate/impl/move_register_to_predicate.cpp`) uses an immediate-mask fast path without `GetZeroFromOp` pseudo-ops.
  - SPIR-V `PatchPhiNodes()` (`backend/spirv/emit_spirv.cpp`) rejects missing definitions.

## Verification

- `./build/bin/tests-nx2 "[ampere]"` runs the Ampere suite. `[ampere-native-ir]` exercises synthetic VertexB, Fragment, and Compute programs, structured control flow, and unsupported-opcode diagnostics. `[ampere-lazy-lowering]` exercises live and cached compute paths, including the CTest entry `tests_nx2_ampere_direct_sm86` with `EDEN_NX2_DIRECT_SM86=1`.
- Related test sources in `src/tests/video_core/` include `ampere_native_ir.cpp`, `ampere_lazy_lowering.cpp`, `ampere_direct_spirv.cpp`, `ampere_geometry.cpp`, `ampere_program.cpp`, `shader_precache.cpp`, `shader_precache_identity.cpp`, and `shader_ir_edges.cpp`.
- Rust suite: `cargo test --manifest-path rust/Cargo.toml --locked --offline`.
