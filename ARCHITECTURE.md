# ARCHITECTURE.md — Eglantine

Eglantine is a Switch / Switch 2 emulator forked from Eden (Yuzu lineage). Emulation is split into
two compiled cores: `src/emulation/nx1/` (frozen Switch 1 core: `nx1_*` targets + CMake aliases
keeping Android untouched, `eglantine-core-nx1`, `tests`, `shader/nx1/`, preserving loader metadata detection
for GPUI/CLI routing) and `src/emulation/nx2/` (active Switch 2 core: `nx2_*` targets, `eglantine-core-nx2`,
`tests-nx2`, `shader/nx2/`, `eglantine_rs` SM86 compute, `tools/nx2/`). Within `nx2`, a title runs
native Switch 2 (Ampere / NVN2) when `Maxwell3D::GetNativeMacroEngine().native_turing` is active.

> **Token-lean docs:** Read only the single [Knowledge Card](#knowledge-cards) for your task,
> then verify behavior at the named entry point. Do not append dated verification logs here;
> record verification in PR/commit descriptions.

## Task map

| Task | Knowledge Card | Start in source | Verification |
| --- | --- | --- | --- |
| Boot, platform, HLE, saves, NUP, audio, network | [core](docs/knowledge/core.md) | [`Core::System`](src/emulation/nx2/core/core.cpp), [`PlatformProfile`](src/emulation/nx_shared/core/platform_profile.h), [`Nx2SessionState`](src/emulation/nx2/core/nx2_session_state.h) | `[platform-profile]` (`tests`), `[platform-sizing]` (`tests-nx2`), `[shutdown-ordering]`, `[nx2-session]` (`tests-nx2`) |
| Device behaviour the guest can observe (operation mode, applets, catalogue, saves, profiles) | [device_behaviour](docs/knowledge/device_behaviour.md) | [`AppletManager`](src/emulation/nx_shared/core/hle/service/am/applet_manager.cpp), [`ISystemSettingsServer`](src/emulation/nx_shared/core/hle/service/set/system_settings_server.cpp), [`Settings::values.use_docked_mode`](src/common/settings.h) | `[save-data]`, `[set]`, `[ldn]`, `[sockets]`, `[key_code_map]` |
| File recognition, library scans, core routing, frontends | [frontends](docs/knowledge/frontends.md) | [Loader](src/emulation/nx_shared/core/loader/loader.cpp), [Shared discovery](src/frontend_common/game_list_discovery.h), [CLI dispatch](src/yuzu_cmd/core_dispatch.h), [Android host](src/android/app/native/main.cpp), [GPUI shell](rust/apps/eglantine_gpui/src/main.rs) | `[loader-formats]`, `[config_persistence]`, `gpui_session.py`, `cargo test` |
| Game Boy cartridge validation, runtime, battery saves | [frontends](docs/knowledge/frontends.md#game-boy-runtime) | [Classic runtime](src/emulation/classic), [SDL session](src/yuzu_cmd/classic_session.cpp), [mGBA dependency](externals/mgba/CMakeLists.txt) | `[classic-runtime]`, `[classic-battery]`, `gpui_session.py` |
| Host memory, GPU readbacks, textures, Vulkan | [video_core](docs/knowledge/video_core.md) | [Host memory](src/common/host_memory.cpp), [Buffer cache](src/emulation/nx2/video_core/buffer_cache/buffer_cache.h), [Texture code](src/emulation/nx_shared/video_core/textures) | `[host_memory]`, `[buffer-download-policy]`, `[textures]`, `[draw_skip_policy]` (`tests-nx2`) |
| Native shaders (SM86 translation, lowering, and direct SPIR-V) | [shader_recompiler](docs/knowledge/shader_recompiler.md) | [Native IR entry point](src/emulation/nx2/shader_recompiler/frontend/ampere/native_translate.h), [Ampere lowering](src/emulation/nx2/shader_recompiler/frontend/ampere/lower_to_maxwell.h), [Pipeline cache](src/emulation/nx2/video_core/renderer_vulkan/vk_pipeline_cache.cpp) | `./build/bin/tests-nx2 "[ampere]"`, `[ampere-native-ir]`, `[ampere-lazy-lowering]`, `[compute_detach]` |
| Rust FFI crates, language ownership, ISPC | [rust_ffi](docs/knowledge/rust_ffi.md) | [Workspace](rust/Cargo.toml), [FFI crate](rust/crates/eglantine_ffi/src/lib.rs), [AddRustCrate](CMakeModules/AddRustCrate.cmake) | `cargo test --manifest-path rust/Cargo.toml --locked --offline` |
| Nintendo DS and Nintendo 3DS cores | [rust_ffi](docs/knowledge/rust_ffi.md#nintendo-ds-and-nintendo-3ds) | [DS core](src/emulation/ds/emulator.h), [3DS core](src/emulation/ctr/emulator.h) | `./build/bin/tests "[ds-core],[ctr-core]"` |
| Controllers and Switch 2 protocol | [input_common](docs/knowledge/input_common.md) | [Switch 2 protocol](src/input_common/helpers/switch2_protocol), [Shared config](src/frontend_common/config.cpp) | `[switch2]`, hardware transport checks |
| Build, CI, release checks, live debug | [build_ci](docs/knowledge/build_ci.md) | [CMakeLists](CMakeLists.txt), [Source checks](.github/workflows/source-checks.yml), [Debug server](src/emulation/nx2/core/debugger/nx2_debug_server.cpp), [Tool index](tools/README.md) | `test_check_release_paths.py`, `test_workflows.py` |
| Tree conventions & active known gaps | [known_gaps](docs/knowledge/known_gaps.md) | [Nx2Perf](src/emulation/nx2/video_core/nx2_perf.h), [DrawSkip](src/emulation/nx_shared/video_core/renderer_vulkan/draw_skip_policy.h), [Provenance](ASSET_PROVENANCE.md) | Verify against open items before changing shared contracts |

## Build & test commands

```sh
cmake --build build --target eglantine tests tests-nx2 --parallel
./build/bin/tests "[tag]"                                                 # Switch 1 / shared Catch2 (tests.exe on Windows)
./build/bin/tests-nx2 "[ampere]"                                          # Switch 2 Catch2 (tests-nx2.exe on Windows)
cargo test --manifest-path rust/Cargo.toml --locked --offline             # Core Rust crates (std-only)
cargo test --locked --manifest-path rust/apps/eglantine_gpui/Cargo.toml   # GPUI desktop shell
```

## Domains & ownership

| Domain | Path | Responsibility |
| --- | --- | --- |
| `dynarmic` | `src/dynarmic` | ARM guest CPU JIT recompiler |
| `common` | `src/common` | Types, settings, VFS, atomic file writes (`fs/atomic_file`), logging, per-core `shader/{nx1,nx2}` paths, Windows `HostMemory` |
| `gpui_ipc` | `src/gpui_ipc` | Zero-dependency GPUI stdin/stdout pipe transport, env viewport/parent parsing (`gpui_embed_env`), JSON-line wire protocol (`gpui_wire`), and `SessionState` shared by `yuzu_cmd` and `eglantine-core-dolphin` |
| `network` | `src/network` | ENet multiplayer rooms and packet serialization |
| `dedicated_room` / `yuzu-room` | `src/dedicated_room`, `src/yuzu_room_standalone` | Dedicated multiplayer room library and standalone room server executable (`eden-room`) |
| `nx1_core` / `nx2_core` | `src/emulation/nx{1,2,_shared}/core` | Emulated machine (`nx1_core` frozen Switch 1 + `core` alias; `nx2_core` active Switch 2; identical files live in `nx_shared/` and compile independently into each target) |
| `nx1_video_core` / `nx2_video_core` | `src/emulation/nx{1,2,_shared}/video_core` | GPU state, memory manager, texture/buffer/pipeline caches, renderers (`video_core` alias -> `nx1`; `nx_shared` provides identical files) |
| `nx1_shader_recompiler` / `nx2_shader_recompiler` | `src/emulation/nx{1,2,_shared}/shader_recompiler` | Maxwell shader translation for both cores. NX2 also translates Ampere shaders to IR, lowers them to Maxwell, and can link `eglantine_rs` for direct SM86 compute SPIR-V. |
| `audio_core` / `hid_core` / `input_common` / `frontend_common` / `mcp` | `src/{audio_core,hid_core,input_common,frontend_common,mcp}` | Split `nx1_*` (with `ALIAS`) and `nx2_*` targets preventing cross-core header/symbol leakage (`frontend_common_base` compiles core-independent config/discovery/Sentry/updater units once; `mcp/tools/schema.h` provides declarative tool schemas) |
| `yuzu_cmd` | `src/yuzu_cmd` | Core shared libraries (`eglantine_nx1` for NX1/classic/DS/3DS/GPUI backend/auto-dispatch; `eglantine_nx2` for NX2) loaded via `eglantine --core-worker <nx1|nx2>`, plus shared SDL3+GPUI session shell (`hosted_sdl_session`) |
| `eglantine_gpui` | `rust/apps/eglantine_gpui` | Single GPUI desktop executable (`eglantine`, separate Cargo workspace) that self-spawns `--core-worker <nx1|nx2|dolphin>` and loads `cores/eglantine_{nx1,nx2,dolphin}` |
| `gba_core` / `classic_runtime` | `src/emulation/gba`, `src/emulation/classic` | First-party C++20 Game Boy Advance core (`gba_core`) and GB/GBC/GBA cartridge validation, runtime, and battery saves (`classic_cartridge`, `classic_runtime` + pinned mGBA) |
| `handheld_common` | `src/emulation/handheld_common` | Shared `EventScheduler`, `AccessKind`, LE `endian.h`, and HLE `bios_hle.h` primitives linked by `ds_core`, `ctr_core`, and `gba_core` |
| `ds_core` | `src/emulation/ds` | First-party C++20 Nintendo DS core (Citra-guided timing/bus architecture, dual `Dynarmic::A32` ARM946E-S+CP15 & ARM7TDMI CPUs, NDS cartridge/CRC16/ROMCTRL, hardware IPC/DMA/timers/DIV/SQRT, dual-engine 2D PPU, HLE BIOS SWIs; links `dynarmic::dynarmic`) |
| `ctr_core` | `src/emulation/ctr` | First-party C++20 Nintendo 3DS core (Citra-guided `CoreTiming`, 4 KiB page-table `MemorySystem`, `Dynarmic::A32` ARM11 v6K+CP15, 3DSX relocations & unencrypted NCSD/NCCH+BLZ loader, HLE kernel/SVCs, IPC services `srv:`/`gsp::Gpu`/`hid:USER`/`apt:U`/`cfg:u`/`dsp::DSP`/`fs:USER`, PICA200/GSP video; links `dynarmic::dynarmic`) |
| `eden-dolphin` | `src/emulation/dolphin`, `externals/dolphin` | Compiled in-app Dolphin C++23 GameCube/Wii core module (`cores/eglantine_dolphin`) with GPUI viewport embedding |
| Desktop Libretro host | `src/emulation/libretro`, [Embedded Nintendo cores](docs/knowledge/frontends.md#embedded-nintendo-cores) | Loads Cemu (Wii U) into Eglantine's SDL gameplay host and presents frames in the GPUI viewport |
| `updater` / `web_service` | `src/updater`, `src/web_service` | Self-update helper and web/telemetry services |
| `android` | `src/android` | Android SDL3 + Rust/C++ frontend (Groovy Gradle, links `nx1` via CMake aliases) |
| `simd_kernels` | `src/simd_kernels` | Multi-ISA ISPC texture kernels (`AddIspcKernel.cmake`) |
| `eglantine_rs` | `rust/` | `std`-only Cargo FFI bundle (`eglantine_ffi` -> `eglantine_rs`, linked into `nx2_shader_recompiler`) |
| `eglantine_ampere_spirv` | `rust/crates/ampere_spirv` | Direct SM86-to-SPIR-V 1.6 compute shader compiler (`std`-only workspace crate exposed via `eglantine_ffi`) |
| `eglantine-library` | `rust/crates/eglantine_library` | Shared console identifiers, families, and library layouts used by GPUI and Android |
| `eglantine-theme` | `rust/crates/eglantine_theme` | Standalone GPUI theme manifest, contrast validation, and archive crate (separate Cargo workspace) |
| `tests` / `tests-nx2` | `src/tests` | Catch2 unit tests (`tests` for `nx1` + shared; `tests-nx2` for `nx2` + Ampere/NX2 suites) |

C++ owns emulator state, the `eglantine_{nx1,nx2,dolphin}` core modules, native C++20 handheld cores (`gba_core`, `ds_core`, `ctr_core`), desktop game discovery, Ampere IR translation and Ampere-to-Maxwell lowering (`nx2`), NUP
archives, and the Switch 2 controller protocol. GPUI owns the `eglantine` desktop shell and `--core-worker` process dispatch, SDL3 + Rust (`eglantine_android`) + C++
owns Android (`nx1`), and Rust owns direct SM86 compute SPIR-V (`nx2`). See the
[language ownership table](docs/knowledge/rust_ffi.md#first-party-language-and-domain-ownership)
for the crate dependencies and runtime switches.

## Knowledge cards

- [emulator_comparison.md](docs/knowledge/emulator_comparison.md) — guest-visible implementation gaps against peer emulators and reproducible checks for the highest-priority findings

- [core.md](docs/knowledge/core.md) — `nx1` vs `nx2` core split, `Core::System`, `PlatformProfile`, `Nx2SessionState`, kernel teardown, `FspSrv`/saves, `HostMemory`, `audio_core`, `network`
- [device_behaviour.md](docs/knowledge/device_behaviour.md) — what the console tells a running game: operation mode, applet/HOME lifecycle, catalogue and updates, save mounting, profiles, language and clock, amiibo, network; parity against the recomp.gg recompilation runtimes
- [video_core.md](docs/knowledge/video_core.md) — `nx1`/`nx2` video split, `shader/{nx1,nx2}` isolation, `Maxwell3D`, `GpuSplit`, `MemoryManager` lock order, `BufferCache`, `TextureCache`, `PipelineCache`, `Nx2Perf`, upscalers
- [shader_recompiler.md](docs/knowledge/shader_recompiler.md) — Maxwell, native SM86 IR translation, lazy SM86 lowering, direct SM86 compute, warm precache, geometry parity, IR edges
- [rust_ffi.md](docs/knowledge/rust_ffi.md) — Language ownership, direct SM86 Rust crates, CMake/Cargo dependencies, Android NDK, ISPC kernels, `EDEN_NX2_*` switches
- [input_common.md](docs/knowledge/input_common.md) — `InputSubsystem`, SDL driver, Switch 2 BLE/USB protocol, `Switch2AutoPair`
- [frontends.md](docs/knowledge/frontends.md) — GPUI shell, `eglantine --core-worker` routing, `frontend_common` persistence, Android, Sentry crash reporting
- [build_ci.md](docs/knowledge/build_ci.md) — `tools/nx2/` toolchain (`eglantine --core-worker nx2`), MCP, `ignore/` boundary, CI/release checks
- [known_gaps.md](docs/knowledge/known_gaps.md) — Tree conventions and open P0/provenance/benchmark gaps
