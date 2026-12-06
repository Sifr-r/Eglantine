<!--
# SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
# SPDX-License-Identifier: GPL-3.0-or-later
-->

# Retire Ampere-to-Maxwell Lowering Fallback in the Switch 2 (`nx2`) Core

> **Status:** Complete (Phases 0–6 implemented and verified, 2026-12-06).
>
> **Scope:** Strictly `nx2` ([`src/emulation/nx2/`](../src/emulation/nx2/), [`rust/crates/ampere_spirv/`](../rust/crates/ampere_spirv/), and `nx2` Catch2 suites in [`src/tests/`](../src/tests/)). The frozen `nx1` core ([`src/emulation/nx1/`](../src/emulation/nx1/)) is untouched. Any edits in [`src/emulation/nx_shared/`](../src/emulation/nx_shared/) must remain behavior-neutral for `nx1` or be guarded behind `EGLANTINE_CORE_NX2`.

---

## 1. Motivation: Speed & Accuracy

Retiring [`Shader::Ampere::LowerToMaxwell`](../src/emulation/nx2/shader_recompiler/frontend/ampere/lower_to_maxwell.h#L653-L662) replaces a two-step translation fallback (SM86 → synthetic Maxwell SASS → Maxwell CFG → `Shader::IR`) with direct native SM86 translation into `Shader::IR`:

- **Compile-time speed:**
  - Eliminates double-frontend translation when `TryTranslateProgram` or `TryCompileDirectSm86` falls back.
  - Eliminates double-pass lowering when `high_uniform_registers > 0` triggers a retry in [`LowerToMaxwell`](../src/emulation/nx2/shader_recompiler/frontend/ampere/lower_to_maxwell.h#L653-L662).
  - Eliminates synthetic instruction expansion: 4 shadow-bank `MOV` instructions per borrowed register quartet in [`PrepareRegisterPressure`](../src/emulation/nx2/shader_recompiler/frontend/ampere/lower_to_maxwell.h#L265-L366), uniform-predicate save/load/merge/restore wrappers, and multi-instruction ALU/HMMA/F16-texture expansions.
  - Shrinks [`Shader::IR::NUM_REGS`](../src/emulation/nx2/shader_recompiler/frontend/ir/reg.h#L276-L286) in `nx2` from **`768` to `319`** (`256` GPRs + `63` uniform registers), more than halving per-block SSA register tables in [`SsaRewritePass`](../src/emulation/nx2/shader_recompiler/ir_opt/ssa_rewrite_pass.cpp#L87-L93).
- **Runtime GPU accuracy & speed:**
  - First-class `UR0..UR62` and `UP0..UP6` in `Shader::IR` instead of register-bank shadowing.
  - Direct `IR::Opcode::TensorMulAdd` emission, which [`emit_spirv_tensor.cpp`](../src/emulation/nx_shared/shader_recompiler/backend/spirv/emit_spirv_tensor.cpp#L103-L245) automatically lowers to hardware `SPV_KHR_cooperative_matrix` or software subgroup-shuffle `HMMA` for both `K=8` and `K=16`.
  - Direct `ImageSample*`, `ImageFetch`, `ImageGather`, `ImageRead`, `ImageWrite`, and `ImageAtomic*` IR emission without `R246..R254` scratch collisions or [`SetupF16TextureScratch`](../src/emulation/nx2/shader_recompiler/frontend/ampere/lower_to_maxwell.h#L441-L462) rejections.
  - Exact SM86 modifier, rounding, saturation, and predicate semantics without Maxwell encoding approximations.
- **Memory & lock overhead:**
  - Removes `LoweredNativeCode::code`, `LazyLoweringState` mutex/retry state, [`program_address_map.h`](../src/emulation/nx2/shader_recompiler/frontend/ampere/program_address_map.h), and `TranslateProgramAddress()` indirection.

---

## 2. Target Two-Tier Architecture

After retirement, native SM86 compilation in `nx2` has two clean tiers:

1. **Tier 1 (Compute fast path, optional):** Rust `ampere_spirv` (SM86 → SPIR-V 1.6) when `EGLANTINE_ENABLE_RUST_AMP_SPIRV` is enabled and host/shader gates pass (`profile.support_vulkan_memory_model`, `profile.supported_spirv >= 0x00010600`, empty `cbuf_replacements`, `EDEN_NX2_DIRECT_SM86 != 0`).
2. **Tier 2 (Universal native path — replaces `LowerToMaxwell`):** C++ `Shader::Ampere` (`SM86 → Ampere::Flow::CFG → Structurizer/ASL → Shader::IR → Maxwell::OptimizeAndFinalizeProgram → SPIR-V`), covering:
   - All graphics stages (`VertexB`, `Fragment`, `Geometry`, `Task`, `Mesh`).
   - All compute fallbacks from Rust `ampere_spirv` (e.g., `cbuf_replacements`, `HMMA` depth=8, unsupported texture/surface modes, conditional barriers, irreducible CFG).
   - Constrained Vulkan hosts (no `vulkan_memory_model`, no `SPV_KHR_cooperative_matrix`, no `Float16`).

---

## 3. OpenGL vs. Vulkan-Only Decision

**Decision: Vulkan-only for native Switch 2 (SM86) shaders in `nx2`.**

- **Verified codebase evidence:**
  - Both GLSL ([`emit_glsl_not_implemented.cpp`](../src/emulation/nx_shared/shader_recompiler/backend/glsl/emit_glsl_not_implemented.cpp#L103-L119)) and GLASM ([`emit_glasm_not_implemented.cpp`](../src/emulation/nx_shared/shader_recompiler/backend/glasm/emit_glasm_not_implemented.cpp#L103-L119)) already leave Switch 2 `TensorMulAdd` and `ISBE` (`IsbeRead`, `IsbeWriteAttribute`, `IsbeWriteMapU8`, `IsbeWriteMapU32`) unimplemented.
  - Core `nx2` GPU features (`GpuSplit`, mesh-as-compute emulation, `SPV_KHR_cooperative_matrix`, `shader_warm/`, `vk_host_import`) are Vulkan-only.
  - Host GPUs capable of Switch 2 emulation universally support Vulkan 1.1+; legacy OpenGL compatibility remains preserved in frozen `nx1`.
- **Implementation action (Phase 4):** Guard/reject native SM86 cleanly in [`gl_shader_cache.cpp`](../src/emulation/nx2/video_core/renderer_opengl/gl_shader_cache.cpp) and prefer/force Vulkan for Switch 2 titles in core/frontend init so OpenGL never depends on `LowerToMaxwell` for native programs.

---

## 4. Current Gap Inventory (Verified)

1. **Graphics textures & surfaces:** [`translator.cpp`](../src/emulation/nx2/shader_recompiler/frontend/ampere/translate/translator.cpp#L288-L536) implements 0 of the 12 texture/surface opcodes handled by [`lower_texture.h`](../src/emulation/nx2/shader_recompiler/frontend/ampere/lower_texture.h#L646-L675) (`TEX`, `TLD`, `TLD4`, `TXQ`, `TXD`, `TMML`, `SULD`, `SUST`, `SUATOM`, `SURED`).
2. **Control flow:** [`control_flow.cpp`](../src/emulation/nx2/shader_recompiler/frontend/ampere/translate/control_flow.cpp#L235-L380) rejects `CALL` (non-`NOINC`), `RET` (`0x950`), `BRX` (`0x949`/`0x958`), mid-body unconditional `continue`, nested `continue`, inner back-edges, and irreducible cross-region `BRA`.
3. **Instruction tail in `translator.cpp`:**
   - *Integer / Bitfield:* `IMAD.WIDE` / `IMAD.X`, `LEA.HI` / `ULEA` carry to `UP3`, `IADD3` complex carry, `PRMT`, `SHF` clamp/64-bit/form-2, `IDP2A`, `USHF` (`0x499`), uniform bit ops (`0x2bd`/`0x2be`/`0x2bf`), `UMOV` (`0xc82`), `MOV` from `UR` (`0xc02`), immediate `SGXT`.
   - *Float / Half-Float / Conversions:* `F2FP`, `I2FP`, `F2IP`, `FRND`, `FSET`, `FSWZADD`, `FMUL` scale modes, `MUFU` FP16 & extended ops, 64-bit conversions (`0x311`/`0x312`), `I2F.U8` of `UR` byte, `HSET2`, `HSETP2`, `HMNMX2`, and `HADD2`/`HMUL2`/`HFMA2` modifiers.
   - *Predicates / Warp:* `P2R`, `R2P`, `UP2UR`, `R2UR`, `VOTE.U`, `MATCH.ALL`, `REDUX`, `CSMTEST`, `TRAP`, and `SHFL` variants (`0x589`/`0x989`/`0xf89`).
   - *Memory / Async Copy / Tensor:* `HMMA` (`0x23c`), `LDSM` (`0x83b`), `MOVM` (`0x23a`), `LDGSTS` (`0xfae`) + `LDGDEPBAR` (`0x9af`), non-32-bit `LDL`/`STL`, 64-bit `ATOMS`, special registers `29..32` & `132`.
   - *Graphics Stages:* `IPA` `0x526` & non-default modes, indexed/patch `ALD`/`AST`, full `ISBE` modes, geometry `0x34e`/`0x357`/`0x957`.
4. **Compute fallback triggers in `ampere_spirv`:** Non-VMM profiles, non-empty `cbuf_replacements`, `HMMA` depth=8 or unsupported cooperative tile sizes, missing `Float16`/`typeless_image_loads`/`shuffle_relative`, unsupported texture/surface modes, conditional barriers, and irreducible CFGs.

---

## 5. Phased Execution Plan

### Phase 0 — Fallback Telemetry & Header Decoupling (Complete)
*Goal: Measure exact real-title fallbacks before writing translators, and break header coupling to `lower_to_maxwell.h`.*

1. **Decouple shared SM86 types:**
   - Extract `Instruction` (16-byte struct) and `DecodeBranchRelative` out of [`lower_context.h`](../src/emulation/nx2/shader_recompiler/frontend/ampere/lower_context.h#L24-L135) into a standalone `src/emulation/nx2/shader_recompiler/frontend/ampere/instruction.h`.
   - Update [`program_capture.h`](../src/emulation/nx2/shader_recompiler/frontend/ampere/program_capture.h), [`native_translate.h`](../src/emulation/nx2/shader_recompiler/frontend/ampere/native_translate.h), and `translate/*` to include `instruction.h` instead of `lower_to_maxwell.h`.
2. **Instrument fallback histograms:**
   - Record `(Shader::Stage, fallback_opcode, fallback_reason)` counts in [`native_translate.cpp`](../src/emulation/nx2/shader_recompiler/frontend/ampere/translate/native_translate.cpp) and [`vk_pipeline_cache.cpp`](../src/emulation/nx2/video_core/renderer_vulkan/vk_pipeline_cache.cpp#L156-L165).
   - Expose the top fallback reasons via `Nx2Diag` / MCP `perf_sample` (or session summary log) alongside `LowerToMaxwellInvocationCount()` and `BuildPhase::Translate` timings.
3. **Capture baseline:** Run Switch 2 regression titles (MKW, StarFox, Ocarina) and `shader_bench` to record baseline fallback counts and compile times.

**Exit gate:** `tests-nx2 "[ampere]"` passes; live runs report a ranked list of every `(stage, opcode, reason)` still hitting `LowerToMaxwell`.

---

### Phase 1 — Native SM86 CFG & Structurizer (Complete)
*Goal: Eliminate all control-flow, subroutine (`CALL`/`RET`), and jump-table (`BRX`) fallbacks.*

1. **Add `Ampere::Flow::CFG`** under `src/emulation/nx2/shader_recompiler/frontend/ampere/translate/`:
   - Build basic blocks directly over `std::span<const Instruction>` using native 16-byte PCs (mirroring [`control_flow.h`](../src/emulation/nx_shared/shader_recompiler/frontend/maxwell/control_flow.h)).
   - Support all SM86 terminators:
     - `BRA` (`0x947`) with dual predicates (`guard && extra`), convergence modes, back-edges, mid-body `continue`, and irreducible cross-region jumps.
     - `CALL` (`0x944` — both real subroutines and predicated `CALL.REL.NOINC` jumps) and `RET` (`0x950`).
     - `BRX` (`0x949`/`0x958`) with constant-buffer jump-table tracking in native byte-offset space (removing `TranslateProgramAddress()` dependency).
     - `EXIT` (`0x94d`), `KILL` (`0x95b`), `TRAP` (`0x95c`), and `BSYNC`/`BSSY`/`WARPSYNC` (`0x941`/`0x945`/`0x942`/`0x948`/`0x348`).
2. **Structurize to `IR::AbstractSyntaxList`:**
   - Reuse the `GotoPass` + `BuildASL` structurization algorithm from [`structured_control_flow.cpp`](../src/emulation/nx_shared/shader_recompiler/frontend/maxwell/structured_control_flow.cpp) via an `nx2`-local Ampere adapter so `nx_shared` stays `nx1`-neutral.
   - Preserve fragment `DemoteToHelperInvocation` coalescing, `EmitExitFragment`, and Task/Mesh/Geometry exit handling.
3. **Optional structured fast path:** Retain the O(n) structured pass in [`control_flow.cpp`](../src/emulation/nx2/shader_recompiler/frontend/ampere/translate/control_flow.cpp) for simple acyclic/natural-loop shaders if profiling shows `GotoPass` overhead on trivial programs.

**Exit gate:** Zero control-flow fallbacks in Phase 0 telemetry; new Catch2 tests in [`ampere_native_ir.cpp`](../src/tests/video_core/ampere_native_ir.cpp) covering `CALL`/`RET`, `BRX` jump tables, nested `continue`, and irreducible loops.

---

### Phase 2 — Native IR Texture & Surface Parity (Complete)
*Goal: Unblock ~90–95% of all graphics shader fallbacks.*

1. **Modularize `translate/`:** Split [`translator.cpp`](../src/emulation/nx2/shader_recompiler/frontend/ampere/translate/translator.cpp) into focused translation units (`translate_texture.cpp`, `translate_alu_int.cpp`, `translate_alu_float.cpp`, `translate_mem_tensor.cpp`, `translate_warp_pred.cpp`, `translate_graphics.cpp`) for parallel development and testing.
2. **Implement all 12 texture/surface opcodes in `translate_texture.cpp`** directly on [`IR::IREmitter`](../src/emulation/nx_shared/shader_recompiler/frontend/ir/ir_emitter.h#L330-L389):
   - *Sampled / fetch / gather / query:* `TEX` (`0xb60`/`0xf60`/`0x361`), `TLD` (`0xb66`/`0xf66`/`0x367`, including `TLD.SCR.LZ.MS` bit 78), `TLD4` (`0xb63`/`0xf63`), `TXQ` (`0xb6f`/`0x370`), `TXD` (`0xb6c`/`0xf6c`), `TMML` (`0xb69`/`0xf69`/`0x36a`).
   - *Surfaces:* `SULD` (`0xb97`), `SUST` (`0xb9b`), `SUATOM` (`0x593`), `SURED` (`0x59f`).
   - *Handle resolution:* Support bound cbuf handles, uniform-register (`UR`) handles, and bindless handles matching `TexturePass` (`ir_opt/texture_pass.cpp`) and `TextureBoundBuffer()` without `LoweredProgram::required_texture_buffer`.
   - *FP16 packed outputs:* Emit `ir.PackHalf2x16` directly from `IR::F32` components, removing `R246` register-range and 2-component limits.

**Exit gate:** Differential test suite comparing `Shader::Info::texture_descriptors`, `image_descriptors`, and `spirv-val` validity between `TryTranslateProgram` and `LowerToMaxwell` across all 12 opcodes.

---

### Phase 3 — Full SM86 Instruction Parity (Complete)
*Goal: Close the remaining opcode tail observed in Phase 0 telemetry and achieve full parity with `lower_*.h`.*

Parallelizable by instruction domain:

1. **Integer & Bitfield (`translate_alu_int.cpp`):** `IMAD.WIDE`/`IMAD.X`, `IADD3` complex carry, `LEA.HI` and `ULEA` carry to `UP3` (required by Ocarina compute), `PRMT`, `SHF` clamp/64-bit/form-2, `USHF` (`0x499`), `IDP2A`, uniform bit ops (`0x2bd`/`0x2be`/`0x2bf`), `UMOV` (`0xc82`), `MOV` from `UR` (`0xc02`), immediate `SGXT`.
2. **Float, Half-Float & Conversions (`translate_alu_float.cpp`):** `F2FP`, `I2FP`, `F2IP`, `FRND`, `FSET`, `FSWZADD`, `FMUL` scale modes, `MUFU` FP16 & extended ops, 64-bit conversions (`0x311`/`0x312`), `I2F.U8` of `UR` byte, `HSET2`, `HSETP2`, `HMNMX2`, `HADD2`/`HMUL2`/`HFMA2` modifiers, and rounding/FTZ/SAT/FMZ parity with [`lower_float.h`](../src/emulation/nx2/shader_recompiler/frontend/ampere/lower_float.h).
3. **Predicates & Warp (`translate_warp_pred.cpp`):** `P2R`, `R2P`, `UP2UR`, `R2UR`, `VOTE.U`, `MATCH.ALL`, `REDUX`, `CSMTEST`, `TRAP`, and all 4 `SHFL` encodings (`0x389`/`0x589`/`0x989`/`0xf89`).
4. **Memory, Async Copy & Tensor (`translate_mem_tensor.cpp`):** `HMMA` (`0x23c`, K=8 and K=16) → direct `ir.TensorMulAdd(a, b, c, depth)`, `LDSM`, `MOVM`, `LDGSTS` (`0xfae`) + `LDGDEPBAR` (`0x9af`), non-32-bit `LDL`/`STL`, 64-bit `ATOMS`, special registers `29..32` & `132`.
5. **Graphics Stage Specifics (`translate_graphics.cpp`):** `IPA` `0x526` & sample/offset modes, indexed/patch `ALD`/`AST`, full `ISBE` modes, and geometry opcodes (`0x34e`/`0x357`/`0x957`) for `EDEN_NX2_EXPERIMENTAL_GEOMETRY=1`.

**Exit gate:** Every domain tested in `tests-nx2 "[ampere-native-ir]"`; differential parity checks pass against `LowerToMaxwell` on public suites and quarantined `ignore/fixtures/` cases.

---

### Phase 4 — Vulkan-Only Native Guard, Differential Testing & Benchmarking (Complete)
*Goal: Enforce Vulkan-only native SM86, eliminate all remaining callers, and prove accuracy + speed gains.*

1. **Enforce Vulkan-only native SM86 in `nx2`:** Guard/reject native SM86 cleanly in [`gl_shader_cache.cpp`](../src/emulation/nx2/video_core/renderer_opengl/gl_shader_cache.cpp) and prefer/force Vulkan for Switch 2 titles in core/frontend init.
2. **Differential equivalence & constrained-profile validation:**
   - Run the full title matrix (MKW, StarFox, Ocarina) under:
     - `EDEN_NX2_DIRECT_SM86=0` (100% C++ native IR for graphics and compute).
     - `EDEN_NX2_DIRECT_SM86=1` (Rust compute + C++ native IR).
     - Simulated constrained Vulkan profile (no `vulkan_memory_model`, no `cooperative_hmma`, no `float16`) to verify Tier 2 handles every Tier 1 fallback.
   - Verify **`LowerToMaxwellInvocationCount() == 0`** across all runs, golden-frame visual parity, and reduced `BuildPhase::Translate` / p99 frame-time spikes vs. Phase 0 baseline.

---

### Phase 5 — Soft Deprecation Gate (Complete)
*Goal: Catch any unseen edge-case shaders before deleting lowering code.*

1. Disable `LowerToMaxwell` fallback by default in [`vk_pipeline_cache.cpp`](../src/emulation/nx2/video_core/renderer_vulkan/vk_pipeline_cache.cpp#L149-L172) and [`CompileComputeStageImpl`](../src/emulation/nx2/video_core/renderer_vulkan/vk_pipeline_cache.cpp#L640-L662), logging `(program_key, offset, opcode, reason)` as an error on failure.
2. Keep `LowerToMaxwell` strictly opt-in behind a temporary escape-hatch env var (e.g., `EDEN_NX2_ALLOW_MAXWELL_FALLBACK=1`) during a soak window.
3. Migrate lowering-only Catch2 suites (`ampere_lowering.cpp`, `ampere_returns.cpp`, `ampere_vote.cpp`, `spirv_software_matrix.cpp`, `ampere_program.cpp`, `ampere_lazy_lowering.cpp`) to assert on `TryTranslateProgram` + `EmitSPIRV`.

---

### Phase 6 — Hard Retirement & Speed/Memory Cleanup (Complete)
*Goal: Delete the legacy lowering pipeline and harvest the structural speedups.*

1. **Remove Maxwell lowering files from `nx2_shader_recompiler`:**
   - Delete `lower_to_maxwell.h`, `lower_context.h`, `lower_control_flow.h`, `lower_float.h`, `lower_integer.h`, `lower_memory_tensor.h`, `lower_predicate_warp.h`, `lower_texture.h`, `program_address_map.h`, and `program_override.h` (retain `instruction.h` and `program_capture.h`).
2. **Simplify [`shader_environment.{h,cpp}`](../src/emulation/nx2/video_core/shader_environment.cpp), [`shader_cache.cpp`](../src/emulation/nx2/video_core/shader_cache.cpp), and [`vk_pipeline_cache.{h,cpp}`](../src/emulation/nx2/video_core/renderer_vulkan/vk_pipeline_cache.cpp):**
   - Remove `LoweredNativeCode::code`, `LazyLoweringState`, `EnsureLoweredNative*`, `LowerNativeCode`, `LowerToMaxwellInvocationCount`, `EDEN_NX2_NATIVE_IR`, and `EDEN_NX2_LOWER_EXTENDED`.
3. **Harvest the SSA speedup in `nx2`:**
   - Shrink `Shader::IR::NUM_REGS` in [`reg.h`](../src/emulation/nx2/shader_recompiler/frontend/ir/reg.h#L279-L282) from **`768` → `319`** (`R0..R254`, `RZ`, `UR0..UR62`) and remove multi-bank `NativeRegisterCopy` special casing.
   - Re-benchmark `BuildPhase::Translate` and `shader_bench` to confirm SSA rewrite and memory-footprint gains.
4. **Docs & cache hygiene:**
   - Bump `CACHE_VERSION` / `WarmCacheVersion` if serialized `FileEnvironment` drops lowered Maxwell fields.
   - Update [`ARCHITECTURE.md`](../ARCHITECTURE.md) and [`docs/knowledge/shader_recompiler.md`](knowledge/shader_recompiler.md).

---

## 6. Verification & Benchmark Commands

```sh
# Build desktop, tests, and Switch 2 tests
cmake --build build --target eglantine tests tests-nx2 --parallel

# Run Ampere / Switch 2 shader tests
./build/bin/tests-nx2 "[ampere]"
./build/bin/tests-nx2 "[ampere-native-ir]"
./build/bin/tests-nx2 "[ampere-lazy-lowering]"

# Run Rust direct SM86 SPIR-V tests
cargo test --manifest-path rust/Cargo.toml --locked --offline

# Live MCP profiling for BuildPhase::Translate and frame-time spikes
./build/bin/eglantine --core-worker nx2 --mcp --mcp-allow-writes -c <ini> -g <title>
```

### Final Verification Results (Phase 6)

- `cmake --build d:\Eglantine\build --target eglantine tests tests-nx2 --parallel`: passed (exit 0).
- `tests-nx2.exe "[ampere]"`: **30 test cases / 67,354 assertions passed**.
- `tests-nx2.exe "[draw_skip_policy],[buffer-download-policy],[compute],[shader-precache]"`: **10 test cases / 217 assertions passed** (`[compute]` and `[shader-precache]` had 0 matching tags in `tests-nx2`).
- `tests.exe "[platform-profile],[buffer-download-policy],[config_persistence]"`: **9 test cases / 304 assertions passed**.
- `cargo test --manifest-path d:\Eglantine\rust\Cargo.toml --locked --offline`: **26 tests passed** (`eglantine_library`: 6, `eglantine_ampere_spirv`: 1, `spirv_tests`: 19).
- `python -I d:\Eglantine\tools\ci\test_check_release_paths.py`: **7 tests passed** (0.848s).
- `git -C d:\Eglantine grep -n "LowerToMaxwell\|lower_to_maxwell\|EnsureLoweredNative" -- src/`: zero code references (1 historical comment in `nx_shared` Maxwell `internal_stage_buffer_entry_read.cpp`).
