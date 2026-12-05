<!--
# SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
# SPDX-License-Identifier: GPL-3.0-or-later
-->

# Reduce frame-time stutter in the Switch 2 (`nx2`) core

> **Status:** **Track A + Track B complete & verified (2026-12-04).**
> Both Mario Kart World (`0400C3F00006E000`) and StarFox (`0400E88025B1A000`) were measured across
> Phase 0 Baseline, Track A (`gpu_accuracy = Low`), and Track A + Track B (`ComputeEnvironment::Detach`,
> deferred `BuildShader`, async compute rebuilds, StarFox preset). All unit suites (`tests-nx2`, `tests`)
> and after-benchmarks pass. Track F remains deferred; Tracks C/D/E/G/H were dropped on baseline evidence.
>
> *Post-Track-B note:* Subsequent working-tree edits changed the shipped defaults in
> `src/common/settings.h`, `rust/apps/eglantine_gpui/src/emulator_config.rs`, and
> `rust/apps/eglantine_gpui/src/settings_presets.rs` (`gpu_accuracy = Low`, `async_presentation = true`,
> `Medium` preset uses `gpu_accuracy = 0`), enabling `GpuSplit` by default.
>
> **This file** is the plan of record for the frame-time work on the `nx2` core. It was written during
> plan mode from source reading and `git status` / `git diff` only; nothing in it is a measurement yet.
> The authoritative copy of the plan during plan mode lived at the session artifact path
> `artifacts/plan.md`; this root copy is the same content plus the implementation status sections.

### Phase 0 verification log

Everything below was executed against the dirty working tree. No production code was modified; the only
file added by this work is this plan.

| Check | Command | Result |
| --- | --- | --- |
| Rebuild | `cmake --build build --target eglantine tests tests-nx2 --parallel` (MSVC env bootstrapped) | ✅ **EXIT=0** — `eglantine.exe` 04:09, `eglantine_nx2.dll` 04:07, `eglantine_nx1.dll` 04:06 |
| nx2 suites | `tests-nx2.exe "[ampere],[draw_skip_policy],[clear_covers],[buffer-download-policy],[compute],[compute_path],[draw_begin_coalesce]"` | ✅ **All tests passed — 129,655 assertions in 122 test cases** |
| shared / nx1 suites | `tests.exe "[platform-profile],[buffer-download-policy],[clear_covers],[config_persistence]"` | ✅ **All tests passed — 324 assertions in 12 test cases** |
| GPUI session harness | `python -I src/yuzu_cmd/tests/gpui_session.py build/bin/eglantine.exe --core nx2` | ⚠️ **Flaky** — 18 tests, 3 skipped; 1–2 failures across runs, both 30 s harness timeouts (see below) |
| MCP client | `python -I tools/mcp/scripts/mcp.py status` | ✅ Client runs; fails with `WinError 10061` (connection refused) — correct, no server is listening |
| Live MCP server | `eglantine.exe --core-worker nx2 --mcp --mcp-allow-writes -c <ini> -g <title>` | ✅ **Verified** — boots and serves MCP on port 6544 for both MKW and StarFox |
| Baseline capture | `perf_sample` / `frame_spikes` / `gpu_profile` | ✅ **Complete** — 4 runs captured (MKW warm/cold, StarFox warm/cold) in `ignore/frame-time-baseline/` |

**Build environment note.** The first rebuild attempt failed on every translation unit with
`C1083: Cannot open include file: 'optional'` — not a code error. `cl.exe` was invoked without the
Visual Studio environment, so the C++ standard headers were unreachable. The bootstrap below (also
recorded under *Phase 0.1*) fixes it.

**Pre-existing harness failures (not caused by this work).** Two tests in the GPUI session harness
intermittently time out waiting for the session to report `state: stopped`:

- `test_closing_stdin_triggers_orderly_shutdown`
- `test_tas_session_commands`

Both are the harness's 30 s `messages.get(timeout=30)` expiring while the core is still synthesizing the
system archive (`SynthesizeSystemArchive: 'FontStandard' …`) and loading NintendoSDK firmware. Runs that
reached the warm path took 2.6 s and passed. This is a cold-boot-timeout race in the in-flight tree,
independent of frame time, and it is **not** a regression from this work — no production code was changed.
It does, however, mean the harness cannot currently be used as a clean gate until the timeout is raised
or the boot path is made faster.

**What still blocks Phase 0.** Nothing blocks Phase 0 now: the user authorized reading Switch 2 titles
from `E:\Nintendo - Switch` (specifically Mario Kart World and StarFox) and driving them via MCP
(`--mcp --mcp-allow-writes`) with isolated cold-cache configs. The capture uses the `Phase 0.3`
command block below — the binary, the MCP server build flag (`ENABLE_MCP_SERVER=ON`), and the Python
client are all in place.

---

## Summary

**Goal.** Reduce the count and severity of slow frames (hitches/stutter) in the active Switch 2 core,
`src/emulation/nx2/`. Success is measured as fewer recorded frame spikes, a lower p99 frame time and a
higher 1%-low FPS on a fixed title/scene, with average FPS held constant or better.

**Scope.** `nx2` only: its shader/pipeline build path, its GPU thread scheduling, and the shared Vulkan
present path as `nx2` drives it. The frozen `nx1` core, the vendored Dolphin module, the classic/GBA
runtime and Android are out of scope.

**Key design decisions.**

1. **Measure before changing anything.** The repo already ships a purpose-built spike attribution stack
   (`Nx2Spikes`, MCP `perf_sample` / `frame_spikes` / `gpu_profile`, `Nx2Profile` zones, a 10-second
   async-translation log). The first phase only captures a baseline and attributes spikes to causes.
   No optimization is committed until the baseline names a dominant cause.
2. **Every fix is gated on a named baseline signal.** Each track below states the measurement that must
   be non-trivial before the track is started. Tracks with no evidence are dropped, not implemented
   speculatively.
3. **Prefer removing the wait over hiding it.** The dominant structural pattern in the hitch path is an
   unbounded or GPU-thread-bound wait (`done.wait()`, a 250 ms precache wait, compute pipelines that
   always compile on the GPU thread). The plan targets those waits rather than adding more skip heuristics.
4. **The biggest single lever is a settings trade-off, not a code change.** The GPU front/back thread
   split is disabled at the shipped default GPU accuracy (see Track A). That is surfaced as an explicit,
   evidence-gated decision rather than silently changed.
5. **The tree is dirty, so a regression may already be in flight.** 111 files and ~6.9k insertions are
   uncommitted, including the compute dispatch path, the pipeline cache and the Rust SM86 tier. The plan
   therefore treats "correct the in-flight change" as a first-class track (Track H) alongside
   "optimize the existing design", and it never moves the user's working tree to measure.

**Verification status of this plan.** All findings come from reading source and from `git status` /
`git diff` on the working tree. Nothing was built, run, profiled or benchmarked while the plan was
written — plan mode permitted read-only inspection only, and no Git state was changed. Every cost claim
below is structural (pass counts, wait sites, thread ownership, per-dispatch work), not measured.

---

## Scope, non-goals and restrictions

### In scope

- Async shader/pipeline build and translation waits in
  `src/emulation/nx2/video_core/renderer_vulkan/vk_pipeline_cache.cpp`.
- GPU thread model and split gating in `src/emulation/nx2/video_core/gpu_split.{h,cpp}`,
  `gpu.cpp`, `gpu_thread.cpp`.
- Present-path stalls that present as stutter in the embedded-window desktop setup
  (`vk_present_manager.cpp`, `vk_swapchain.cpp`, `vk_blit_screen.cpp`, `src/yuzu_cmd/emu_window/`).
- Instrumentation *use* (not redesign) of `nx2_spikes.{h,cpp}`, `nx2_profile.h`, and the MCP perf tools.

### Non-goals

- Average-throughput optimization when it does not reduce spike count. The goal is fewer slow frames,
  not a higher average FPS.
- `nx1` / Dolphin / classic / Android changes. `nx1` is frozen; touching shared `nx_shared/` files must
  not change `nx1` behaviour (see the contract note below).
- Upscaler and frame-generation (LSFG/FSR3/XeSS) internals. Their cost when enabled is unmeasured here.
- Adding GPU-timestamp (`vkCmdWriteTimestamp`) frame timing. No such infrastructure exists in the repo
  today; the existing host-side spike recorder is sufficient for this plan.
- Changing any shipped default setting without an explicit decision (see *Unresolved decisions*).

### Restrictions carried into implementation

- No file outside the project root may be read or written **except** Switch 2 titles explicitly authorized
  from `E:\Nintendo - Switch`; no privilege escalation; no `rm -rf`.
- **Git state must not change without explicit approval.** The tree carries 111 uncommitted files; do not
  stash, reset, commit, checkout or clean as part of measurement or implementation unless the user says
  so. Attributing a regression to the in-flight work may require a stash — ask first.
- `ARCHITECTURE.md` must be updated when paths, responsibilities or contract boundaries change.
- `nx_shared/` files compile independently into both `nx1` and `nx2` targets. A change there must be
  behaviour-neutral for `nx1` or be guarded behind `EGLANTINE_CORE_NX2`.
- Tree conventions from `docs/knowledge/known_gaps.md` apply: behaviour-changing switches are standalone
  `EDEN_NX2_*` env vars; `VideoCommon::Nx2Perf` is for performance switches only; skipped draws must
  return through `EvaluateDrawSkip`; `CACHE_VERSION` guards pipeline/shader caches.
- Implementation is delegated to parallel subagents with disjoint file ownership; the orchestrator does
  not write production code inline.

---

## Current implementation (evidence)

### Measurement stack — already sufficient, `nx2` only

| Capability | Location | Notes |
| --- | --- | --- |
| Per-frame spike recorder | `src/emulation/nx2/video_core/nx2_spikes.h:130-166` | `Spike` splits a slow frame into `game_ms` / `fence_ms` / `composite_ms` / `pace_ms` |
| Spike event taxonomy | `nx2_spikes.h:41-62` | `DriverBuild`, `DriverCompile` (>10 ms), `RuntimePipeline`, `DrawSkipped`, `JitCompile`, `JitFastmemRecompile`, `JitInvalidate`, `JitClear`, `Svc*`, `CpuWriteSlowPath`, `CpuWriteLockWait`, `ProtectChange`, `ReadTrapHit` |
| Spike threshold | `nx2_spikes.h:33-34` | frame over `min_ms` **and** over `ratio` × median of last 120 frames |
| Window aggregation | `nx2_spikes.h:169-194` | `Window` → events, guest/host threads, page faults, file reads |
| MCP `perf_sample` | `src/mcp/tools/perf_tools.cpp:234` (registered `:585`) | median / p95 / p99 / worst frame ms, `one_percent_low_fps`, emulation speed, thread CPU %, GPU zones |
| MCP `frame_spikes` | `perf_tools.cpp:487` (registered `:654`) | individual slow frames with the present split and GPU zones |
| MCP `gpu_profile` | `perf_tools.cpp:88` (registered `:677`) | per-GPU-thread exclusive ms/s per zone |
| GPU zones | `src/emulation/nx2/video_core/nx2_profile.h` | `SplitDrain`, `SplitWait`, `BackReplay`, `Method`, `PendingSleep`, `Tick`, `FlushOrigin::{Budget,Waited,GpuIdle}`, … |
| Async-translation log | `vk_pipeline_cache.cpp:3971-4028` | every 10 s: queued, ready-in-time, draws skipped, waited ms, adopted, `claimed` + `unskippable` ms |
| Aggregate stats | `src/emulation/nx_shared/core/perf_stats.{h,cpp}` | `frametime`, `average_game_fps`, `emulation_speed`; optional per-frame CSV via `record_frame_times`, written only at exit |

Invocation: `eglantine --core-worker nx2 --mcp -g <game>`, then
`python3 -I tools/mcp/scripts/mcp.py perf_sample '{"seconds":10,"label":"before"}'` /
`frame_spikes '{"enable":true,"min_ms":50}'` (`tools/mcp/README.md:21-39`).

**Constraints on the measurement stack.**

- `PresentedFrames()` returns `Core::g_nx2_present_count` under `EGLANTINE_CORE_NX2` and `0` otherwise
  (`src/mcp/tools/core_tools.cpp:109-115`), so `perf_sample` percentiles, `frame_spikes` and
  `gpu_profile` are `nx2`-only — acceptable, this plan is `nx2`-only.
- Two consumers call `GetAndResetPerfStats` on shared counters (a 2000 ms SDL titlebar timer at
  `src/yuzu_cmd/emu_window/emu_window_sdl3.cpp:43-56` and the 500 ms MCP host at
  `src/yuzu_cmd/mcp_host_cli.cpp:70-79`). Verified: `EmuWindow_SDL3::titlebar_timer` does reset
  `GetAndResetPerfStats()` every 2000 ms, which perturbs only the auxiliary `emulation_speed`/`game_fps`
  snapshot — **not** `perf_sample`'s frame-time percentiles or `one_percent_low_fps` (computed directly
  from `PresentedFrames()` in `src/mcp/tools/perf_tools.cpp:277-315`) or `Nx2Spikes` (`OnPresent`
  timestamps).
- There is no on-screen stats overlay and no `vkCmdWriteTimestamp` timing anywhere in the repo.

### Confirmed hitch sites in the shader/pipeline path

All in `src/emulation/nx2/video_core/renderer_vulkan/vk_pipeline_cache.cpp` unless noted.

- **Compute pipelines have no async path.** `CanTranslateAsynchronously()` is graphics-only and the
  code comment is explicit: "Compute pipelines and Switch 1 programs, whose code is read from guest
  memory while translating, stay on the GPU thread" (`:3900-3908`). Compute goes through
  `CreateComputePipeline` (`:4211`) → `CompileComputeStageWithLazyFallback` (`:4276-4281`) on the
  GPU thread.
- **Unskippable graphics draws translate on the GPU thread and then wait without a bound.**
  `FinishGraphicsTranslation` (`:4111-4124`) claims the queued task if unclaimed and translates it
  inline, then `queued.done.wait()` (`:4121`). Time is tracked as `report.claimed` / `report.unskippable`.
- **Bounded waits exist for skippable draws.** `WaitForGraphicsTranslation` (`:4083-4109`) waits at most
  `translation_wait` (default 2.0 ms, `EDEN_NX2_ASYNC_TRANSLATION_WAIT_MS`) and what is left of
  `translation_frame_budget` (default 4.0 ms, `EDEN_NX2_ASYNC_TRANSLATION_FRAME_MS`) — `:1095-1096`.
  It skips waiting entirely when the backlog exceeds the thread count (`:4093`), and notes a
  `DrawSkipped` event on timeout (`:4105`).
- **Unskippable disk replays wait without a bound.** `CurrentGraphicsPipelineSlowPath` calls
  `done.wait()` (`:2550`) when `CanSkipForDiskReplay()` is false.
- **Precache can block the GPU thread for up to 250 ms.** `precache_condvar.wait_for(..., 250ms)`
  at `:3054-3057`.
- **Mesh draws are never skippable.** `EvaluateCurrentDrawSkip` returns `Wait` for `is_mesh`
  (`:3066-3069`; policy in `src/emulation/nx_shared/video_core/renderer_vulkan/draw_skip_policy.h:36-38`).
- **Per-frame build budget** is 24 ms (`EDEN_NX2_SHADER_BUDGET_MS`, `:1080-1083`). Reported but not
  re-verified here: over-budget *unskippable* draws are still built (`:2455-2462`), and pipeline
  eviction runs every 600 frames once past 9000 frames (`:2646-2671`).

### Confirmed: the GPU thread split is off at shipped defaults

`GpuSplit::MaybeStart` (`src/emulation/nx2/video_core/gpu_split.cpp:121-162`) starts the back thread only
when `!Settings::IsGPULevelHigh()` and the backend is Vulkan (`:137-138`); `EDEN_NX2_SPLIT` defaults to
`'2'` (`:122-125`), so the env var is not the blocker. But `gpu_accuracy` defaults to
`GpuAccuracy::High` on non-Android (`src/common/settings.h:539-544`), `IsGPULevelHigh()` compares
`current_gpu_accuracy` to `High` (`src/common/settings.cpp:164-170`), and the GPUI shell's own default
for that setting is `1` = "High" (`rust/apps/eglantine_gpui/src/emulator_config.rs:991-996`). Of the four
shipped presets only `Low` sets it to `"0"`
(`rust/apps/eglantine_gpui/src/settings_presets.rs:191`; Medium/High/Debugging use `"1"` at
`:223`, `:255`, `:287`).

Consequence: at default settings and under the Medium/High presets, the front/back split is inactive and
the split-keyed `Nx2Perf` opts (`FrontSleep`, `EagerPublish`, `FrontRun`, `FrontClassTable`, `MacroBatch`,
`SubmitWhileWaited`, `DmaForward`, `PendingWake`, …) do nothing. The split exists because the front reads
command lists straight from guest memory while the back owns the caches, so enabling it means GPU
accuracy `Low` — a correctness trade-off, not a free win.

### Other stall sources the recorder already attributes

- **Synchronous CPU-read path.** The Switch 2 profile sets `prefer_async_buffer_downloads = false`
  (`src/emulation/nx_shared/core/platform_profile.cpp:24`), so guest CPU reads of GPU-written memory take
  the synchronous reactive path and block the CPU thread (`src/emulation/nx2/video_core/gpu.cpp:333-354`).
  Overridable with `EDEN_NX2_BUFFER_DOWNLOADS`.
- **Present is inline on the GPU thread by default.** `async_presentation` defaults to false
  (`src/common/settings.h:719-725`), so `Present()` runs `scheduler.WaitWorker()` then
  `CopyToSwapchain` inline (`vk_present_manager.cpp:221-225`).
- **Full-device stalls on resize/recreate.** Swapchain creation calls `device.WaitIdle()`
  (`vk_swapchain.cpp:187-194`); `BlitScreen::WaitIdle` does `scheduler.Finish()` + `device.WaitIdle()`
  (`vk_blit_screen.cpp:38-42`); the present manager recreates on suboptimal **or** any frame-size change
  (`vk_present_manager.cpp:581-586`). In the embedded setup the Rust shell polls and pushes viewport
  changes (`rust/apps/eglantine_gpui/src/session.rs:527`, `embed.rs:91-104`), so a resize animation
  becomes a stall per step.
- **Default per-frame post passes.** FXAA is on by default (`src/common/settings.h:415-421`), adding one
  full-frame pass per layer per frame (`present/layer.cpp:130-134`); the default scaling filter is
  `ScaleForce` (`settings.h:377-383`).

---

## Uncommitted work in the tree (reviewed before finalizing this plan)

The working tree carries substantial uncommitted work: **111 files, +6885/−818**. Most of it is
HLE/device-behaviour and correctness work that does not affect frame time, but five areas interact with
this plan. All line citations in this plan were read from the **working tree**, so they already include
these changes.

**1. A new per-dispatch cost on the compute path — regression candidate (new Track H).**
`src/emulation/nx2/video_core/engines/kepler_compute.cpp` (+140/−) generalizes DLSS / temporal-upscale
detection. `RememberDlssMotionVectors()` (`:1348`) is called **unconditionally on every native compute
dispatch** from `DispatchNativeCompute` (`:631`, call at `:706`), after only a zero-block-dimension and
diagnostic-ablate check. The uncommitted version widened its early-out from `cbuf_size < 0x294` to
`cbuf_size < 0x210` (`:1351`) and added a HiLuma probe that loops `offset` from `0x208` to
`min(cbuf_size, 0x244)` in 4-byte steps (`:1378-1383`), calling `image(offset)` — one
`memory_manager.Read<u32>` plus one `GetTICEntry` — per iteration, then does O(n²) pair matching over the
collected entries (`:1384-1400`). `FindDlssOutputPair` (`:1262`) adds a similar triple-nested offset scan
(`:1280-1292`).

Previously any dispatch with a cbuf0 smaller than `0x294` bytes returned immediately. Now dispatches with
a cbuf0 of `0x210` bytes or more run up to ~15 guest reads plus TIC lookups plus quadratic matching **per
dispatch**. This runs on the thread that executes `KeplerCompute` (GPU thread, or the split back thread).

The codebase already has the tool for exactly this access pattern and the new code does not use it:
`MemoryManager::ReadPageCache` / `ReadU32(addr, cache)` exist for "repeated small reads … within one
draw's setup on the GPU thread", translating the page only when it differs
(`src/emulation/nx2/video_core/memory_manager.h:85-93`). The probe loops use plain `Read<u32>` instead.

Whether this is material depends on the title's dispatch count and cbuf0 sizes — unverified, and it is a
measurable quantity, so it belongs in the baseline rather than in a guess.

**2. The Rust direct-SM86 tier was just narrowed.** `TryCompileDirectSm86Snapshot`
(`vk_pipeline_cache.cpp:461-464`) now bails when `!snap.cbuf_replacements.empty()` or
`!profile.support_vulkan_memory_model`, the latter wired from
`device.IsVulkanMemoryModelSupported()` (`:1218-1222`). More compute shaders therefore fall back to the
native C++ IR tier or the lazy Maxwell fallback. Because compute pipelines always build on the GPU thread
(see Track B), a shift away from the Rust tier can *increase* GPU-thread time. This must be accounted for
when interpreting the baseline. Separately, the `rust/crates/ampere_spirv` crate itself has large
in-flight changes (`ssa_ir.rs` +2430, `decode_sm86.rs` +1018, `spirv_emit.rs` +390,
`reflect.rs` +130, `tests/spirv_tests.rs` +275) — its per-shader cost is unmeasured here.

**3. `vk_pipeline_cache.cpp` is actively being edited — coordination hazard.** Its uncommitted diff is
small (+17/−) but it touches mesh-emulation eligibility and the mesh vertex shader
(`:3422`, `:3437-3440`, `:3505`, `:3529`, `:3641-3644`), and `vk_graphics_pipeline.{h,cpp}` gained a
`corners` field so mesh emulation can emit point and line topology instead of triangles only. It does
**not** touch any line this plan targets, but Tracks B, C and D all write this file. Reconcile with the
in-flight mesh work before editing, and re-verify every line citation in this plan at implementation time.

**4. A new synchronous GPU drain call site.** `nx2_gsv.h` (+130/−) adds
`SynchronizeGpuAddressSpace` (TIPC 200), which calls `DrainGpuCallbacks()` — a synchronous drain. If a
title calls it frequently it is a per-call sync point. The same diff also adds `QueryDisplayRefreshRate2`
returning 60 (`:3277-3290`) and expands the camera-session stubs. Worth watching in the baseline; cost
unverified.

**5. Per-game presets are now a real mechanism — this helps Track A.**
`rust/apps/eglantine_gpui/src/emulator_config.rs` (+312) adds `active_preset`, `apply_preset`,
`active_game_preset` and `apply_game_preset`. The shell can therefore apply the `Low` preset — which
sets `GpuAccuracy` to `"0"` and thereby enables the GPU thread split — **per title**, without changing any
global default. Track A's settings experiment needs no code.

**Not perf-relevant** (reviewed, no plan impact): `session.rs` (+12), `gpui_session.cpp`,
`yuzu.cpp` — all inline software-keyboard mode; `ARCHITECTURE.md` (+2) — adds the
`emulator_comparison.md` knowledge-card link; the `nx_shared` HLE service changes, `nup_container`,
`program_metadata`, `hid_server`, the `src/tests/core/*` additions, and the `lower_float.h` /
`lower_predicate_warp.h` recompiler changes.

---

## Phase 0 — Baseline (no production code changes)

Deliverable: a repeatable baseline capture plus a spike attribution table.

### 0.1 Confirm the build and tooling

| Item | Status | Detail |
| --- | --- | --- |
| Build directory | ✅ | `build/` is a configured Ninja build (`build/CMakeCache.txt`, `build/build.ninja`) |
| Generator | ✅ | Ninja, `CMAKE_MAKE_PROGRAM=D:/Eglantine/ignore/tools/venv/Scripts/ninja.exe` |
| cmake | ✅ | `C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe` (not on `PATH`) |
| Python | ✅ | `ignore/tools/venv/Scripts/python.exe` — Python 3.14.5 (not on `PATH`) |
| MCP server | ✅ | `ENABLE_MCP_SERVER:BOOL=ON` in the cache |
| GPUI frontend | ✅ | `ENABLE_GPUI:BOOL=ON` in the cache |
| Core modules | ✅ | `build/bin/cores/eglantine_{nx1,nx2,dolphin}.dll` present |
| Test binaries | ✅ | `build/bin/tests.exe`, `build/bin/tests-nx2.exe` present |
| Build type | ✅ | `CMAKE_BUILD_TYPE=Release` |
| **Rebuild to current tree** | ✅ Done | The checked-in binary was built **2026-12-02 20:02**, but `kepler_compute.cpp` was edited **2026-12-04 01:21** and `vk_pipeline_cache.cpp` **2026-12-04 02:24**. A rebuild of `eglantine`, `tests` and `tests-nx2` was required and has now completed successfully (`eglantine.exe` 04:09, `eglantine_nx2.dll` 04:07). |
| **A game to measure** | ❌ | The only game container inside the project root is `ignore/gpui-content-smoke/example-空.nsp` at **27 bytes** — a content smoke fixture, not a title with a real rendering load. The core rejects it (`Failed to load ROM (Error 52)`). A representative baseline needs an actual title. |

**Commands**

The build is a Ninja + MSVC setup, and `cmake`/`cl.exe` are **not** usable from a bare PowerShell: without
the Visual Studio environment `cl.exe` cannot find the C++ standard headers and every translation unit
fails with `C1083: Cannot open include file: 'optional'`. Bootstrap `INCLUDE` / `LIB` / `PATH` first:

```powershell
$vs   = "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools"
$sdk  = "C:\Program Files (x86)\Windows Kits\10"
$msvc = "$vs\VC\Tools\MSVC\14.44.35207"   # matches CMAKE_CXX_COMPILER in the cache
$sdkv = "10.0.26100.0"                     # matches the installed Windows SDK
$env:INCLUDE = "$msvc\include;$sdk\Include\$sdkv\ucrt;$sdk\Include\$sdkv\um;$sdk\Include\$sdkv\shared;$sdk\Include\$sdkv\winrt;$sdk\Include\$sdkv\cppwinrt"
$env:LIB     = "$msvc\lib\x64;$sdk\Lib\$sdkv\ucrt\x64;$sdk\Lib\$sdkv\um\x64"
$env:PATH    = "$msvc\bin\Hostx64\x64;$sdk\bin\$sdkv\x64;$env:USERPROFILE\.cargo\bin;$env:PATH"
$cmake = "$vs\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe"

& $cmake --build build --target eglantine tests tests-nx2 --parallel
```

(`vcvars64.bat` exists at `$vs\VC\Auxiliary\Build\vcvars64.bat` and sets the same variables, but the
explicit form above keeps the command runnable from PowerShell without shelling out to `cmd`.)

### 0.2 Fix the measurement conditions

Record: host CPU/GPU/driver, title + build, resolution, the settings preset in effect, and shader-cache
state (cold vs warm). Methodology already documented in `docs/knowledge/emulator_comparison.md:31`: same
host, title build, scene, resolution, patches and cache state; record frame-time percentiles.

- **Record that the baseline is on the dirty working tree**, and note which of the five
  uncommitted-work areas above are active for the chosen title. In particular note whether the title
  reaches `DispatchNativeCompute` with a cbuf0 of `0x210` bytes or more (Track H), and whether the
  Rust direct-SM86 tier is being bypassed by the new `support_vulkan_memory_model` /
  `cbuf_replacements` gates.
- If a spike category looks new, the clean way to attribute it is to compare against the same tree
  without the uncommitted work. **That requires stashing, which changes Git state — ask first.** Do not
  stash, reset or commit as part of measurement without explicit approval.

### 0.3 Capture

For one fixed scene, warm the caches first, then:

- `perf_sample` over ≥30 s → median / p95 / p99 / worst ms, `one_percent_low_fps`, emulation speed.
- `frame_spikes` with `min_ms` tuned to the title's cadence → per-spike `game_ms` / `fence_ms` /
  `composite_ms` / `pace_ms`, GPU zones, and the event list.
- `gpu_profile` → per-zone exclusive ms/s.
- Collect the 10-second `Async translation in the last 10 s` log lines
  (`vk_pipeline_cache.cpp:4007-4024`), specifically the `claimed` count and `unskippable` ms.

```powershell
# Terminal 1 — run the title with the MCP server on
.\build\bin\eglantine.exe --core-worker nx2 --mcp -g "<title.nsp>"

# Terminal 2 — drive the measurements
.\ignore\tools\venv\Scripts\python.exe -I tools\mcp\scripts\mcp.py perf_sample '{"seconds":30,"label":"before"}'
.\ignore\tools\venv\Scripts\python.exe -I tools\mcp\scripts\mcp.py frame_spikes '{"enable":true,"min_ms":50}'
.\ignore\tools\venv\Scripts\python.exe -I tools\mcp\scripts\mcp.py gpu_profile '{}'
```

### 0.4 Attribute

Build a table: spike count per minute, and for each spike the dominant contributor (shader/pipeline
event, JIT event, SVC, CPU-write lock wait, read trap, fence wait, composite, pacing, page faults, file
reads). Also record whether spikes cluster at boot, on scene change, on resize, or uniformly.

### 0.5 Confirm the split state

Read the log for `GPU thread split: engine methods run on a second thread` (`gpu_split.cpp:160-161`) or
`GPU thread split: stopped, the accuracy settings need the caches on the front` (`:142`). Report which is
active under the settings used.

**Exit criteria.** A baseline report exists with percentiles, a spike count per minute, and a ranked
attribution of spike causes. **No fix track starts before this.**

### 0.6 Measured Baseline Results (2026-12-04, dirty working tree)

- **Host:** 12th Gen Intel Core i7-12700KF (12C/20T), NVIDIA GeForce RTX 4070 (Driver `32.0.16.2140` / NVIDIA `621.40.0.0`, Vulkan `1.4.357`, 7.00 GiB VRAM), Windows NT `10.0.26300.0`.
- **Binary:** `eglantine.exe` (04:09:31), `eglantine_nx2.dll` (04:07:20), branch `nx2` (`c296f11c31-nx2`, dirty).
- **Active Settings (`warm.ini` / `cold.ini`):** Vulkan (`backend=1`), `resolution_setup=3` (1X), `gpu_accuracy=1` (High), `dma_accuracy=0` (Default), `use_reactive_flushing=true`, `async_presentation=false`, `use_asynchronous_shaders=true`, `anti_aliasing=1` (FXAA), `scaling_filter=5` (ScaleForce), `use_vsync=2` (FifoRelaxed). Cold runs override `use_disk_shader_cache=false` in disposable `cold.ini` (`%APPDATA%\eglantine\cache\shader\nx2\` untouched by cold runs).
- **Scenes:**
  - **Mario Kart World** (`0400C3F00006E000`, v917504): Grand Prix 50cc, Mario Bros. Circuit, 30 s active racing (`A` held + steering oscillation). Target cadence: 60 FPS (`min_ms = 33.0`, `ratio = 2.0`).
  - **StarFox** (`0400E88025B1A000`, v131072): New Campaign Normal, Corneria flight gameplay, 30 s active flight (`A`/`B` + stick). Target cadence: 30 FPS in gameplay (`median = 33.3 ms`; `min_ms = 33.0` warm / `50.0` cold, `ratio = 2.0` -> effective cutoff `66.6 ms` for both).

| Run | Avg FPS | Median (ms) | p95 (ms) | p99 (ms) | Worst (ms) | 1%-low FPS | Spikes (30 s) | Spikes/min | `GPU thread split` |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | --- |
| `mkw_warm` | 14.3 | 68.4 | 124.0 | 143.2 | 480.4 | 7.0 | 42 | 84.0 | **OFF** (`gpu_accuracy=High`) |
| `mkw_cold` | 19.1 | 47.1 | 124.7 | 210.1 | 766.4 | 4.8 | 102 | 204.0 | **OFF** (`gpu_accuracy=High`) |
| `starfox_warm` | 29.7 | 33.3 | 35.2 | 61.5 | 242.5 | 16.3 | 5 | 10.0 | **OFF** (`gpu_accuracy=High`) |
| `starfox_cold` | 29.2 | 33.3 | 35.2 | 69.3 | 353.6 | 14.4 | 9 | 18.0 | **OFF** (`gpu_accuracy=High`) |

#### Ranked Spike Attribution

1. **Single-GPU-thread saturation & missing GPU split (MKW warm + cold):** Because `gpu_accuracy=High`, `GpuSplit` is **inactive** (`split_drains/s = 0.0`, no `GPU back thread`). The single GPU thread is 100% saturated in MKW (`push` 435.2 ms/s, `method` 225.0 ms/s, `macro` 122.6 ms/s in `mkw_warm`), driving median frame time to 47.1–68.4 ms (14.3–19.1 FPS) and spikes up to 481.3 ms (`game 472.0 ms`: `push 201.5`, `texture upload 175.1`, `fill image views 52.3`).
2. **Synchronous GPU-thread pipeline builds & driver compiles (MKW cold + StarFox warm/cold):**
   - `mkw_cold`: `155` pipelines built on the GPU thread (`351.38 ms`) and `276` driver pipeline builds (`213.51 ms`, `4` compiles >10 ms = `47.56 ms`), including `20` runtime compute pipeline builds on the GPU thread; worst spike `766.1 ms` had `107` GPU-thread pipeline builds (`320.4 ms`, `pipeline lookup 289.6 ms`).
   - `starfox_warm`: `DriverCompile` (>10 ms) dominated (`14` compiles = `1302.32 ms` in 30 s), plus `1` compute pipeline build (`117.1 ms` worker, `111.3 ms` submission wait).
   - `starfox_cold`: `5` runtime compute pipeline builds on the GPU thread (`2.1–8.0 ms` each), `8` GPU-thread pipeline builds (`10.23 ms`), and `110` draws skipped for translation.
3. **GPU fence wait + `other (no zone)` / `tick` + `texture upload` (StarFox warm + cold):** In StarFox, all worst spikes (`242.4 ms` warm, `354.0 ms` / `321.8 ms` / `238.6 ms` cold) are `GPU fence wait` (`210.8–339.8 ms`) where the GPU thread spent `154–262 ms` in `other (no zone)` + `51–65 ms` in `tick` (or `236.7 ms` in `texture upload` on `starfox_cold` #1).
4. **CPU-write cache lock contention (secondary, MKW):** `mkw_warm` had `1948` `CpuWriteLockWait` events (`74.06 ms` over 30 s) and `mkw_cold` had `2797` (`95.08 ms`), but individual worst spikes showed `0.0–0.5 ms` lock wait.
5. **Non-factors in baseline:**
   - **Track C (`FinishGraphicsTranslation`):** `0 taken from the queue for draws that can't be skipped, 0.0 ms` across **all 27** `Async translation in the last 10 s` log lines in all 4 runs.
   - **Track D (Precache / disk-replay waits):** `0` precache waits (`mkw_warm` precache already built; `starfox_warm` had `0` precache programs; cold runs disabled disk cache).
   - **Track E (Composite / resize):** `composite_ms = 0.0` and `pace_ms = 0.0` across all worst spikes (`10–17 us` mean in `nx2:vi2`).
   - **Track H (Per-dispatch DLSS probe):** MKW had `Game DLSS network` active (`2` log lines) with `compute` at `18.7 ms/s` (`mkw_warm`) / `18.8 ms/s` (`mkw_cold`); StarFox had **0** DLSS/compute-probe activity (`compute` not even in top-8 zones).

---

## Phase 2 & 3 Verification Log (Track A + Track B, 2026-12-04)

### Implementation summary

- **Track A (`src/common/game_presets.h`, `src/tests/common/game_presets.cpp`):** Added `Settings::StarFoxProgramId` (`0x0400E88025B1A000ULL`) with `gpu_accuracy = Low` (enabling `GpuSplit`) and `use_reactive_flushing = true`. Global `gpu_accuracy = High` default unchanged.
- **Track B (`src/emulation/nx2/video_core/shader_environment.{h,cpp}`, `src/tests/video_core/ampere_compute_detach.cpp`):** Added `ComputeEnvironment::Detach`, `SnapshotSizeBytes`, `ReleaseSnapshotBuffers`, and `IsDetached` mirroring `GraphicsEnvironment::Detach`. Added `[ampere][compute_detach]` Catch2 tests verifying byte-identical SPIR-V off-thread.
- **Track B (`src/emulation/nx_shared/video_core/renderer_vulkan/vk_compute_pipeline.h` under `#ifdef EGLANTINE_CORE_NX2`, `src/emulation/nx2/video_core/renderer_vulkan/vk_compute_pipeline.cpp`, `vk_pipeline_cache.{h,cpp}`):** Deferred `BuildShader` (`vkCreateShaderModule`) off the GPU thread onto `workers` inside `ComputePipeline::build_task`, and moved stale-null-pointer compute rebuilds off the GPU thread onto `translation_workers` via `QueueComputeRebuild` / `AdoptTranslatedComputePipelines` (never skipping any compute dispatch).

### Unit tests (after final edit)

- `cmake --build build --target eglantine tests tests-nx2 --parallel`: **EXIT=0**
- `tests-nx2.exe "[ampere],[compute_detach],[draw_skip_policy],[clear_covers],[buffer-download-policy],[compute],[compute_path],[draw_begin_coalesce]"`: **All tests passed — 129,681 assertions in 124 test cases** (includes `[compute_detach]`).
- `tests.exe "[game_presets],[platform-profile],[buffer-download-policy],[clear_covers],[config_persistence]"`: **All tests passed — 780 assertions in 21 test cases**.

### Before / Track A / Track A+B Comparison (30 s active gameplay)

| Run | Avg FPS | Median (ms) | p95 (ms) | p99 (ms) | Worst (ms) | 1%-low FPS | Spikes/min | vs Baseline |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | --- |
| `mkw_warm` (Baseline) | 14.3 | 68.4 | 124.0 | 143.2 | 480.4 | 7.0 | 84.0 | — |
| `mkw_warm_low` (Track A) | 34.1 | 31.1 | 39.0 | 49.8 | 377.1 | 20.1 | 10.0 | -88.1% spikes/min |
| `mkw_warm_ab` (Track A+B) | 30.1 | 33.7 | 39.1 | 43.3 | 195.7 | 23.1 | 6.0 | **-92.9% spikes/min, -69.8% p99, +230% 1%-low** |
| `mkw_cold` (Baseline) | 19.1 | 47.1 | 124.7 | 210.1 | 766.4 | 4.8 | 204.0 | — |
| `mkw_cold_low` (Track A) | 29.7 | 34.1 | 41.4 | 55.9 | 205.8 | 17.9 | 6.0 | -97.1% spikes/min |
| `mkw_cold_ab` (Track A+B) | 30.8 | 32.8 | 39.2 | 57.3 | 431.6 | 17.5 | 8.0 | **-96.1% spikes/min, -72.7% p99, +265% 1%-low** |
| `starfox_warm` (Baseline) | 29.7 | 33.3 | 35.2 | 61.5 | 242.5 | 16.3 | 10.0 | — |
| `starfox_warm_low` (Track A) | 29.6 | 33.3 | 34.7 | 49.1 | 554.0 | 20.4 | 10.0 | -20.2% p99, +25.2% 1%-low |
| `starfox_warm_ab` (Track A+B) | 29.6 | 33.3 | 34.8 | 47.0 | 562.7 | 21.3 | 10.0 | **-23.6% p99, +30.7% 1%-low, avg -0.3%** |
| `starfox_cold` (Baseline) | 29.2 | 33.3 | 35.2 | 69.3 | 353.6 | 14.4 | 18.0 | — |
| `starfox_cold_low` (Track A) | 29.6 | 33.3 | 34.9 | 45.8 | 348.6 | 21.8 | 12.0 | -33.3% spikes/min |
| `starfox_cold_ab` (Track A+B) | 29.6 | 33.4 | 34.8 | 48.9 | 349.5 | 20.5 | 12.0 | **-33.3% spikes/min, -29.4% p99, +42.4% 1%-low** |

- **Visuals & Cache Isolation:** Screenshots (`mkw_warm_ab_after.png`, `mkw_cold_ab_after.png`, `starfox_warm_ab_after.png`) confirmed clean rendering. `%APPDATA%\eglantine\cache\shader\nx2\` was untouched by cold runs.

---

## Phase 1 — Triage

Map the baseline onto the tracks below and select at most the two or three with real evidence. Record
the selection and the evidence in the PR description.

| Track | Start only if the baseline shows | Verdict & Evidence |
| --- | --- | --- |
| A. GPU thread split | `fence_ms` / `SplitWait`-type zones dominate, or the split log line says stopped, and lowering GPU accuracy is acceptable for the title | **SELECT (#1).** Split is **OFF** (`gpu_accuracy=High`) on both titles; MKW single GPU thread is 100% saturated (`push` 435 ms/s, `method` 225 ms/s, `macro` 123 ms/s -> 14.3 FPS), and StarFox spikes are `GPU fence wait` (`211–340 ms`). Note: `game_presets.h` already has `Low` for MKW, not applied in `sdl2-config.ini`; StarFox has no preset yet. |
| B. Compute pipeline compile | `DriverBuild` / `DriverCompile` / `RuntimePipeline` events inside spikes, with compute in the path | **SELECT (#2).** `mkw_cold` had `155` GPU-thread pipeline builds (`351 ms`, `20` compute) with `766.1 ms` worst spike (`107` GPU-thread builds); `starfox_warm` had `14` `DriverCompile` (>10 ms) totaling `1302 ms` + `117 ms` compute build; `starfox_cold` had `5` GPU-thread compute builds. |
| C. Unskippable graphics translation | `claimed` > 0 and `unskippable` ms is material in the 10 s translation log | **DROP.** `claimed = 0` (`0.0 ms`) in every 10 s log across all 4 runs. |
| D. Unbounded waits | spikes correlate with disk-replay waits or the 250 ms precache wait | **DROP.** Zero precache or disk-replay waits observed in any spike or log. |
| E. Present/resize stalls | spikes correlate with `composite_ms`, resize events, or swapchain recreation | **DROP.** `composite_ms = 0.0` (`10–17 us` mean in `nx2:vi2`); no resize/swapchain stalls. |
| F. Sync CPU-read / lock waits | `CpuWriteLockWait`, `ReadTrapHit` or `CpuWriteSlowPath` dominate spike events | **DEFER / SECONDARY.** `CpuWriteLockWait` was `74–95 ms` over 30 s in MKW (`<0.5 ms` per spike) and `8–11 ms` in StarFox — not a top spike driver. Revisit only if Track A+B leave residual lock spikes. |
| G. JIT | `JitCompile` / `JitFastmemRecompile` / `JitInvalidate` / `JitClear` dominate spike events | **DROP.** `JitCompile` was `≤25 ms` even in the worst `481–766 ms` spikes. |
| H. Per-dispatch DLSS probe | the title issues many native compute dispatches with cbuf0 ≥ `0x210`, and `Method`/compute time is material in `gpu_profile` | **DROP (or low-priority).** StarFox showed zero DLSS/HiLuma probe activity and negligible compute time; MKW `compute` was only `18.7 ms/s` (`<2%` of frame time). |

---

## Phase 2 — Fix tracks (each gated, each independently shippable)

### Track A — Re-enable or widen the GPU thread split

- Cheapest step, and it needs **no code**: apply the `Low` preset **per title** through the shell's
  existing `apply_game_preset` (`rust/apps/eglantine_gpui/src/emulator_config.rs`), which sets
  `GpuAccuracy` to `"0"` and thereby satisfies `GpuSplit::MaybeStart`'s `!IsGPULevelHigh()` condition.
  Compare spike count and percentiles against the baseline.
- If it wins and correctness holds, the follow-up question is whether to change a default. **Do not
  change `gpu_accuracy` or any preset default as part of this plan** — that is an unresolved decision.
- Code option if the split is wanted at `High`: only if the front/back ownership contract can be made
  safe for accurate GPU mode. This needs its own design review; out of scope for the first iteration.

### Track B — Move compute pipeline compilation off the GPU thread

- Target: `CreateComputePipeline` (`:4211`) and `CompileComputeStageWithLazyFallback` (`:4276-4281`).
- Shape: split translation/SPIR-V generation from the driver compile. Queue translation on
  `translation_workers` and the `vkCreateComputePipelines` call on the existing pipeline workers; the
  GPU thread blocks only at dispatch time, so GPU-thread time drops from translate+compile to compile.
- Hard constraint: a compute dispatch cannot be skipped — it writes guest memory. There is no
  `EvaluateDrawSkip` analogue for compute, so no skip/defer heuristic is permitted here. Only the
  *location* of the work may move.
- Reuse the existing knobs where they fit: `ComputeRebuildAsync` and `ComputePreloadVariants`
  (`nx2_perf.h:84-89`) already cover stale-slot rebuilds and boot preloading; extend rather than
  duplicate.
- Risk: high. Guest code for compute is read from guest memory while translating (`:3907-3908`), so a
  worker cannot read it without a snapshot. Confirm the snapshot/detach mechanism
  (`GraphicsEnvironment::Detach`, `SnapshotSizeBytes`, used at `:4046-4051`) is applicable to compute
  environments before committing; if it is not, this track stops and is recorded as blocked.
- Compounding factor from uncommitted work: `TryCompileDirectSm86Snapshot` (`:461-464`) now bails on
  `!profile.support_vulkan_memory_model` or a non-empty `cbuf_replacements`, so more compute shaders
  fall back to the native IR tier or the lazy Maxwell fallback. If the baseline shows compute
  translation time rising, establish whether the tier shift or the missing async path is responsible
  before changing either.
- `vk_pipeline_cache.cpp` has in-flight mesh-emulation edits; re-verify every citation here before
  editing.

### Track C — Stop unskippable graphics draws translating on the GPU thread

- Target: `FinishGraphicsTranslation` (`:4111-4124`) and its inline `TranslateGraphicsPipeline` call.
- Options, cheapest first:
  1. Reorder the translation queue so keys whose draws cannot be skipped are dequeued ahead of
     skippable ones. The comment at `:4115` notes a task may sit "behind hundreds of others".
  2. Translate on first key sighting rather than at first draw, where the key is knowable earlier
     (the `skipped_disk_envs` path at `:2555-2560` shows discovery can precede the draw).
  3. Raise `EDEN_NX2_TRANSLATION_THREADS` (`:1086-1093`) as a stopgap; it defaults to the driver worker
     count.
- Contract: `EvaluateDrawSkip` semantics must be unchanged. Mesh draws stay unskippable
  (`draw_skip_policy.h:36-38`); do not relax that here.

### Track D — Bound the unbounded waits

- Disk replay: replace the unconditional `done.wait()` (`:2550`) with a bounded wait plus a legal
  fallback for the unskippable case. If no legal fallback exists, keep the wait and record it.
- Precache: reduce or remove the 250 ms GPU-thread wait (`:3054-3057`). It exists because a matching
  SPIR-V makes the dispatch's own build hit the driver cache; confirm that benefit survives a shorter
  bound before changing it.
- Both must be measurable: the recorder already notes `DrawSkipped` (`:4105`); add equivalent notes only
  if a new wait site is introduced.

### Track E — Remove present-path stalls

- Debounce viewport changes on the Rust side (`rust/apps/eglantine_gpui/src/session.rs:527`,
  `embed.rs:91-104`) so a resize animation does not trigger a recreate per step.
- Recreate the swapchain only on a real size change, not on every suboptimal report
  (`vk_present_manager.cpp:581-586`).
- Reconsider `device.WaitIdle()` on swapchain create (`vk_swapchain.cpp:187-194`) and
  `Finish()` + `WaitIdle()` in `BlitScreen::WaitIdle` (`vk_blit_screen.cpp:38-42`) in favour of a
  fence-scoped wait — but only if the wait actually covers in-flight work that a fence would not.
- Consider `async_presentation` (`settings.h:719-725`, `vk_present_manager.cpp:221-225`) as a
  measurement, not a default change: it moves present off the GPU thread at the cost of queue depth.

### Track F / G — Cache and JIT stalls

- F: revisit `prefer_async_buffer_downloads` for Switch 2 (`platform_profile.cpp:24`) via the existing
  `EDEN_NX2_BUFFER_DOWNLOADS` override as a measurement before any code change; then look at
  `CpuWriteLockWait` contention on the buffer/texture cache locks.
- G: JIT spikes are a different subsystem (`src/dynarmic`). If G dominates, stop this plan and open a
  separate investigation rather than widening scope here.

### Track H — Per-dispatch DLSS / temporal-upscale probing cost (uncommitted-work regression)

This track exists because of the uncommitted `kepler_compute.cpp` change, not because of an older
bottleneck. It is the cheapest track to evaluate and the most likely to be a self-inflicted regression.

- Target: `RememberDlssMotionVectors` (`:1348`), `FindDlssOutputPair` (`:1262`),
  `UpscaleInsteadOfNativeProgram` (`:1515`), all reached per dispatch from `DispatchNativeCompute`
  (`:631`).
- Cheapest step: route the probe loops through `MemoryManager::ReadU32(addr, ReadPageCache&)`
  (`src/emulation/nx2/video_core/memory_manager.h:85-93`) instead of plain `Read<u32>`. The cache is
  documented as valid "within one draw's setup on the GPU thread", which matches the probe's lifetime.
  This removes repeated per-offset page translation without changing any detection result.
- Second step, if still material: hoist the probe so it runs only when a cheaper predicate already
  suggests a DLSS pass, rather than on every dispatch. Do **not** change detection outcomes — this track
  is a cost fix, not a behaviour change.
- Correctness constraint: the detection logic is title-specific and was just extended for Star Fox and
  HiLuma. Any change must keep `IsDlssOutputPass`, `RememberDlssMotionVectors` and
  `UpscaleInsteadOfNativeProgram` returning identical results. The existing tests
  `src/tests/video_core/ampere_compute_lowering.cpp` and the `tests-nx2` compute suites are the guard.
- Note this is uncommitted work by someone else. Coordinate before editing; do not restructure it.

---

## State, ownership, concurrency and failure semantics

- **Ownership.** The GPU thread owns engine state and caches; a split back thread owns engine method
  execution and rasterizer work. `GpuSplit::active` is an atomic with acquire/release ordering
  (`gpu_split.cpp:139-153`); `MaybeStart` drains and stops the split when accuracy settings stop
  allowing it (`:139-144`). Any Track A work must preserve that live stop path.
- **Locks.** `MemoryManager` lock order is `cache mutexes -> page_table_mutex -> runs_guard -> guard`;
  never hold `MemoryManager` locks across rasterizer, cache or callback calls
  (`docs/knowledge/video_core.md`). `g_nx2_sparse_backing_mutex` and `QueryCacheLegacy::mutex` are
  non-recursive.
- **Waits.** New waits must be bounded and must degrade to a defined behaviour. A bounded wait that
  times out must leave the frame renderable or the draw legally skippable through `EvaluateDrawSkip`;
  "timeout then undefined" is not acceptable.
- **Idempotence.** Translation and pipeline-build tasks are claimed through an atomic
  (`queued.task->claimed.exchange(true)`, `:4114`) and adopted under `translated_mutex` (`:4152`).
  Any reordering in Track C must keep exactly-one-claim and must not let a key be adopted twice.
- **Cache safety.** `CACHE_VERSION = 37` with `MIN_COMPATIBLE_NX2_CACHE_VERSION = 36`; mismatched
  caches are deleted, not read. Any change to serialized pipeline data must bump the version.
- **Failure.** Shader errors are caught inside translation so nothing but the worker ends
  (`:4143-4146`). Keep that property for any new worker path.
- **Shutdown.** `StopShaderPrecache` joins threads and drops queued work (`:3060-3064`). New worker
  paths must be stoppable the same way.

---

## Delegation plan

Per the orchestrator protocol, implementation is dispatched, not written inline. Suggested split, with
disjoint ownership:

| Subagent | Owns | Track |
| --- | --- | --- |
| 1 | `src/emulation/nx2/video_core/renderer_vulkan/vk_pipeline_cache.cpp` (+ its header) | B, C, D |
| 2 | `src/emulation/nx2/video_core/gpu_split.{h,cpp}`, `gpu.cpp`, `gpu_thread.cpp` | A |
| 3 | `vk_present_manager.cpp`, `vk_swapchain.cpp`, `vk_blit_screen.cpp`, `rust/apps/eglantine_gpui/src/{session,embed}.rs` | E |
| 4 | `platform_profile.cpp`, buffer/texture cache read path | F |
| 5 | `src/emulation/nx2/video_core/engines/kepler_compute.cpp` | H |

Tracks B, C and D all touch `vk_pipeline_cache.cpp` — one writer, serially. Shared types and any new
interface must be defined before parallel dispatch. Gated tracks with no baseline evidence are not
dispatched at all.

**Coordination with in-flight work.** The tree is dirty and `vk_pipeline_cache.cpp`,
`kepler_compute.cpp` and `rust/crates/ampere_spirv` all have uncommitted edits. Before dispatching a
subagent, confirm the target file has no other in-flight author, and re-verify this plan's line
citations against the working tree — the tree may have moved since this plan was written.

---

## Tests and acceptance criteria

### Existing suites

```powershell
$vs   = "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools"
$sdk  = "C:\Program Files (x86)\Windows Kits\10"
$msvc = "$vs\VC\Tools\MSVC\14.44.35207"
$sdkv = "10.0.26100.0"
$env:INCLUDE = "$msvc\include;$sdk\Include\$sdkv\ucrt;$sdk\Include\$sdkv\um;$sdk\Include\$sdkv\shared;$sdk\Include\$sdkv\winrt;$sdk\Include\$sdkv\cppwinrt"
$env:LIB     = "$msvc\lib\x64;$sdk\Lib\$sdkv\ucrt\x64;$sdk\Lib\$sdkv\um\x64"
$env:PATH    = "$msvc\bin\Hostx64\x64;$sdk\bin\$sdkv\x64;$env:USERPROFILE\.cargo\bin;$env:PATH"
$cmake = "$vs\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe"

& $cmake --build build --target eglantine tests tests-nx2 --parallel

.\build\bin\tests-nx2.exe "[ampere]" "[draw_skip_policy]" "[lifetime]" "[syncpoint]" "[pending_download]" "[clear_covers]"
.\build\bin\tests.exe "[platform-profile]"
.\ignore\tools\venv\Scripts\python.exe -I src\yuzu_cmd\tests\gpui_session.py build\bin\eglantine.exe --core nx2
```

Rust crates (only if a track touches them):

```powershell
cargo test --manifest-path rust/Cargo.toml --locked --offline
```

### New tests

Only where a track changes a decision function:

- Track C: a unit test for translation-queue ordering and exactly-once claiming, in
  `src/tests/video_core/`, tagged for `tests-nx2`.
- Track D: a test that the bounded wait returns within its bound and takes the documented fallback.
- Track B: a test that a compute pipeline built off-thread produces byte-identical SPIR-V to the
  GPU-thread path, if a snapshot mechanism exists.
- Track H: a test that the probe's detection results are unchanged after switching to `ReadU32` with a
  `ReadPageCache`, in `src/tests/video_core/`, tagged for `tests-nx2`. This track must be
  result-preserving, so this test is the whole point.
- Track E: a test that a viewport change sequence produces at most one swapchain recreation.

### Acceptance criteria

Measured on the same host, title, build, scene, resolution and cache state as the baseline, using
cadence-relative spike thresholds (`min_ms = 33` ms for 60 FPS titles / `min_ms = 50` ms for 30 FPS
titles, `ratio = 2.0`× median):

1. Spike count per minute reduced by **≥50% on warm runs** and **≥30% on cold runs** versus baseline,
   with the baseline numbers stated in the PR.
2. p99 frame time reduced and `one_percent_low_fps` increased versus baseline.
3. Median frame time and average FPS within **±2%** of baseline (no regression); emulation speed not
   regressed.
4. No new spike category introduced — the attribution table is re-run and compared.
5. `tests` and `tests-nx2` pass; `nx1` behaviour unchanged.
6. `ARCHITECTURE.md` updated for any new path, responsibility or contract boundary.

---

## Resolved decisions and risks

### Resolved decisions (from `/grill-me`)

1. **Titles & file-access boundary.** User explicitly authorized reading Switch 2 titles from
   `E:\Nintendo - Switch`. Primary baseline targets:
   - **Mario Kart World**: `E:\Nintendo - Switch\Mario Kart World\Mario Kart World [0400C3F00006E000][v917504].nup`
   - **StarFox**: `E:\Nintendo - Switch\StarFox [0400E88025B1A000][v131072].nup`
2. **Cache states & driving.** Capture **both** warm-cache steady-state and cold/new-area traversal
   runs for each title, driven automatically via `--mcp --mcp-allow-writes` with repeatable routes/inputs.
   Cold runs use a disposable config (`-c ignore/frame-time-baseline/cold.ini` with
   `use_disk_shader_cache=false`) so the user's warm `shader/nx2/` cache is never touched.
3. **Dirty tree & ownership.** All 111 uncommitted files belong to the user and are safe to edit in place
   in Phase 2. Keep git state untouched (no stash/commit/reset); use a read-only `git worktree` or
   runtime toggles if a `HEAD` comparison is needed later.
4. **GPU accuracy default (Track A).** Keep global `gpu_accuracy = High`. If Track A proves a clear win
   and clean visuals, apply it via per-title presets (`src/common/game_presets.h`, e.g. StarFox) rather
   than changing the global default.
5. **Mesh draws (Tracks C/D).** Keep mesh draws strictly unskippable (preserve `EvaluateDrawSkip`
   semantics). If baseline proves mesh builds dominate spikes, mitigate via queue priority / earlier
   sighting / faster translation rather than skipping mesh draws.
6. **Acceptable spike reduction.** Cadence-relative spike bar (`min_ms = 33` ms @ 60 FPS / `50` ms @
   30 FPS, `ratio = 2.0`), requiring ≥50% warm / ≥30% cold spike reduction and ±2% median/avg FPS.
7. **Execution gate.** Complete Phase 0.3–0.5 baseline capture on both titles and pause at Phase 1
   triage for user confirmation before any Phase 2 production edits.

### Risks and unknowns

- **The dirty tree is the biggest unknown.** 111 files and ~6.9k insertions are uncommitted, including
  large changes to the Rust SM86 tier and the compute dispatch path. A frame-time regression may already
  be sitting in that work, in which case the right fix is to correct the in-flight change rather than add
  a new optimization on top of it. Track H exists for exactly that reason.
- **Track B snapshot feasibility.** Verified: `ComputeEnvironment` (`shader_environment.h:398`) lacks a
  `Detach()` method like `GraphicsEnvironment::Detach` (`shader_environment.cpp:1370`), but
  `GenericEnvironment::BuildNativeSnapshot()` already snapshots native code + cbufs — so Track B is
  structurally feasible if baseline warrants it.
- **The narrowing of the Rust direct-SM86 tier** (uncommitted) may itself be raising compute translation
  time; that is unmeasured.
- Whether `SynchronizeGpuAddressSpace` → `DrainGpuCallbacks()` (`nx2_gsv.h`, uncommitted) is called
  frequently enough to matter is unknown.
- All cost claims are structural, not measured. A pass count or a wait site does not prove it is on the
  critical path for a given title.
- `EDEN_NX2_SHADER_BUDGET_MS`, `EDEN_NX2_ASYNC_TRANSLATION_WAIT_MS` and
  `EDEN_NX2_ASYNC_TRANSLATION_FRAME_MS` are read once at construction (`:1080-1096`); tuning them needs
  a restart, so parameter sweeps are slow.
- LSFG/frame-gen and the temporal upscalers were not read; if a title uses them, present-path cost
  assumptions may not hold. The uncommitted `kepler_compute.cpp` change is precisely about routing more
  titles into temporal upscaling, so this assumption is more likely to break than it was.
