# Tree Conventions & Open Known Gaps

## Tree Conventions

- **Env switches vs `Nx2Perf`:** Behaviour-changing switches use standalone `EDEN_NX2_*` env vars. `VideoCore::Nx2Perf` (`src/emulation/nx2/video_core/nx2_perf.h`, `nx2` only) is strictly for performance switches (all on by default; `EDEN_NX2_PERF_SAFE=1` turns off only non-visual-changing experimental items).
- **Skipped draws must return:** `EvaluateDrawSkip` (`src/emulation/nx_shared/video_core/renderer_vulkan/draw_skip_policy.h`) enforces one contract across `BuiltPipeline`, `CanSkipDraw`, `DeferRuntimeBuild`, and `CanSkipForDiskReplay`. Native skips require depth testing, an active color target, and `RedrawnEveryFrame` (`EDEN_NX2_NATIVE_REDRAW=0` restores legacy check; `EDEN_NX2_PERF_SAFE=1` disables all 5 draw-skip/replay flags).
- **Versioned caches:** `CACHE_VERSION` guards pipeline/shader caches (isolated into `shader/nx1/` vs `shader/nx2/`); `IsOwnPipelineCache` / `LoadVulkanPipelineCache` delete mismatched cache files rather than reading them.
- **Test layout:** `src/tests/` mirrors `src/` (`src/tests/video_core/...`), splitting `tests` (`nx1_*` + shared/loader/dispatch suites) and `tests-nx2` (`nx2_*` + Ampere/NX2 suites).
- **Opt-in experimental geometry:** `EDEN_NX2_EXPERIMENTAL_GEOMETRY=1` enables it in `nx2`; off by default (`src/emulation/nx2/video_core/shader_environment.cpp`).

## Active Known Gaps

- **Asset provenance:** [ASSET_PROVENANCE.md](../../ASSET_PROVENANCE.md) tracks one remaining redistribution confirmation for Eglantine artwork (`dist/Eglantine.png`, `dist/eglantine.icns`). Keyboard firmware tables (`src/emulation/nx{1,2}/core/hle/service/set/key_code_map.h`, `[key_code_map]`) are resolved.
- **Public vs quarantined tests:** 31 title-derived cases are omitted from the public suite (stored locally in `ignore/fixtures/`); 8 independently encoded cases cover priority DMA and Ampere regressions.
- **`core` HLE (`DrainGpuCallbacks`):**
  - `CoreTiming::UnscheduleEvent` defaults to `Wait` (`advance_lock`). `DrainGpuCallbacks` checks stop-token/shutdown state early and wakes via CV + `GetEmulationStopToken()` on stop, while a wedged GPU thread mid-session remains bounded at up to 5 seconds.
- **`video_core` (`IsFullyMappedRange`):** Counts a reserved small page as covered by long-standing contract (native-macro paths depend on it; documented by unit test).
- **Pending cross-platform measurements:** ARM64 ISPC vs C++ texture benchmarks (after x86-64 C++ beat ISPC by 1.4x–5.7x) and an on-device Snapdragon Android APK smoke run remain open.
