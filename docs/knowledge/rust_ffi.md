# `rust_ffi` & `simd_kernels` — Ownership, Cargo Workspace, and ISPC

## First-party language and domain ownership

| Area | Entry points | Decision |
|---|---|---|
| Guest runtime & desktop host | `src/emulation/nx{1,2}/{core,video_core}`, `src/input_common`, `src/yuzu_cmd`, `rust/apps/eglantine_gpui` | C++ owns emulator state (`nx1` frozen Switch 1, `nx2` active Switch 2), the core shared libraries (`eglantine_nx1` / `eglantine_nx2` / `eglantine_dolphin`), and game discovery. GPUI (`eglantine`) owns the single desktop executable and dispatches Switch 2 titles via `--core-worker nx2`. ARM assembly supports NCE and Dynarmic, and a C bridge handles macOS Dynarmic exceptions. |
| Guest shaders | `src/emulation/nx2/shader_recompiler`, `rust/crates/ampere_spirv` | C++ owns native SM86 translation to `Shader::IR`, Ampere-to-Maxwell fallback, capture, address maps, and override codecs in `nx2`. Rust owns direct SM86 compute translation to SPIR-V in builds with `ENABLE_RUST_AMP_SPIRV`. See the [shader translation order](shader_recompiler.md#native-sm86-ir-direct-sm86-compute-and-lazy-maxwell-fallback-nx2). |
| NUP archives | `src/emulation/nx{1,2}/core/file_sys/nup_container.cpp`, `nup_writer.cpp` | C++ owns archive parsing, reading, writing, extraction, metadata, and journal recovery. |
| Switch 2 input | `src/input_common/helpers/switch2_protocol` | C++ owns packet codecs, USB/BLE transport, and controller lifecycle. |
| Host shaders & SIMD | `src/emulation/nx_shared/video_core/host_shaders`, `dist/post_shaders`, `src/simd_kernels` | Keep GLSL build + post shaders (Slang & ISPC audio retired). Keep 3 ISPC texture kernels until x86-64 + ARM64 throughput/parity gates pass. |
| Android frontend | `src/android/app`, `rust/apps/eglantine_android`, `src/common/android` | SDL3 + Rust (`eglantine_android`) + C++ host; Groovy Gradle packaging (zero Kotlin). |
| Build, CI, tools | CMake, Gradle, Cargo, `.github/`, `tools/` | Keep declarative build configs, Python release/CI checks, Perl DTrace/filters, and C crash helper. |

Retire a duplicate only after identical outputs, failure behavior, and acceptable performance (prefer C++ on a tie; verify desktop + ARM64 Android link before removing C++).

## Cargo Workspace (`rust/`, `std`-only, zero external `crates.io` deps in `rust/Cargo.lock`)

| Crate | Path | Interface & Responsibility |
|---|---|---|
| `eglantine_ampere_spirv` | `rust/crates/ampere_spirv` | `rust/include/eglantine_ampere_spirv.h` — SM86->SSA IR->SPIR-V 1.6 emitter (`OpTypeCooperativeMatrixKHR`, `std::thread::scope`) |
| `eglantine-library` | `rust/crates/eglantine_library` | Shared console identifiers, families, and library layouts for GPUI and Android |
| `eglantine_ffi` | `rust/crates/eglantine_ffi` | `staticlib` (`eglantine_rs`) exporting the direct SM86 `extern "C"` symbols via `#[used]` anchors |

- **Crate and CMake dependencies.** The `ampere-spirv` feature in `eglantine_ffi` enables its optional `eglantine_ampere_spirv` dependency. In non-room builds with `ENABLE_RUST_AMP_SPIRV`, CMake enables this feature explicitly. `nx2_shader_recompiler` links `eglantine_rs` publicly and exports `EGLANTINE_ENABLE_RUST_AMP_SPIRV` to its consumers, including `tests-nx2`.
- **C ABI & Android NDK.** The shader ABI uses `#[repr(C)]` structs and keeps pointer validation, panic containment, and result deallocation in `ampere_spirv/src/ffi.rs`. `AddRustCrate.cmake` supports cross-compilation for `arm64-v8a`, `x86_64`, and `armeabi-v7a` using NDK Clang and `CMAKE_AR` and links `dl`, `m`, and `log` for Android.

## Nintendo DS and Nintendo 3DS

First-party native C++20 cores live in `src/emulation/ds/` (`ds_core`, namespace `Emulation::Ds`) and `src/emulation/ctr/` (`ctr_core`, namespace `Emulation::Ctr`), both modeled on Citra's core architecture and powered by Eglantine's in-tree `dynarmic::dynarmic` A32 JIT:

- **`ds_core` (`src/emulation/ds/`):** Dual `Dynarmic::A32::Jit` CPUs (`ARM946E-S` v5TE with CP15 TCM/cache control and `ARM7TDMI` v4T), unified ARM7-tick `Timing` scheduler, NDS cartridge header/CRC16/direct-boot & Gamecard `ROMCTRL` model, dual-bus `MemoryBus` (4 MiB Main RAM, `WRAMCNT` Shared WRAM, ARM7 WRAM, ITCM/DTCM, HLE BIOS SWIs), hardware `IPCSYNC`/`IPCFIFO`, 4-channel timers/DMA per CPU, ARM9 `DIV`/`SQRT` accelerators, and dual-engine 2D `Ppu` (VRAM Banks A–I, Mode 0/1/2, Text/Affine/Extended BGs, OAM sprites, `POWCNT1` screen swap).
- **`ctr_core` (`src/emulation/ctr/`):** Citra-guided `CoreTiming` event scheduler, 4 KiB page-table `MemorySystem` (VRAM, ConfigMem, SharedPage, TLS, physical-to-virtual translation), `Dynarmic::A32::Jit` ARM11 MPCore (`ArchVersion::v6K`) with `ARM11_CP15` (`TPIDRURO` TLS, `CPUID`/`MPIDR`, barriers), 3DSX loader with full absolute & relative relocation tables plus unencrypted NCSD/NCCH ExHeader & BLZ `.code` decompression, Horizon HLE `KernelSystem` (HandleTable, `ControlMemory`, `QueryMemory`, sync objects, `ConnectToPort`, `SendSyncRequest`, `GetSystemTick`, `OutputDebugString`, `ExitProcess`), HLE `ServiceManager` (`srv:`, `gsp::Gpu`, `hid:USER`, `apt:U`, `cfg:u`, `dsp::DSP`, `fs:USER`), and `VideoCore` (PICA200 command lists, GSP `MemoryFill`/`DisplayTransfer`/`TextureCopy`, 90°-rotated top/bottom RGBA8888 presentation).
- Verify C++ cores with `./build/bin/tests "[ds-core],[ctr-core]"`.

DS and 3DS cores live in native C++20 (`src/emulation/ds` and `src/emulation/ctr`); frontend worker integration and playable title milestones build on top of them.

## ISPC Kernels & Runtime Switches

- **ISPC (`src/simd_kernels`, `AddIspcKernel.cmake`):** `ENABLE_ISPC_KERNELS` (`ON` non-Android, `OFF` Android); empty `INTERFACE` fallback when `ispc` is missing. Three kernels (`tex_etc2.ispc`, `tex_astc_scan.ispc`, `tex_swizzle.ispc`) compile multi-ISA (`sse4-i32x4,avx2-i32x8,avx512skx-i32x16` / `neon-i32x4`). Retirement requires 5 interleaved fresh-process runs (`EDEN_NX2_ISPC=0|1`) on x86-64 and ARM64 with bit-exact output and median C++ throughput within 5% (`[.astc_bench]`, `[.etc2_bench]`, `[.native_swizzle_bench]`).
- **Switches.** Set `EDEN_NX2_DIRECT_SM86=0` to disable the Rust shader path and `EDEN_NX2_NATIVE_IR=0` to disable native C++ IR. Other switches include `EDEN_NX2_ISPC`, `EDEN_NX2_VK_VIDEO=1`, and `EDEN_NX2_DRAW_CACHE`.
- **Verification.** Run `cargo test --manifest-path rust/Cargo.toml --locked --offline` and `cargo check --manifest-path rust/Cargo.toml --locked --offline -p eglantine_ffi --no-default-features --features ampere-spirv`. For C++ consumers, run `./build/bin/tests-nx2 "[ampere]"` and `./build/bin/tests "[nup],[switch2],[textures]"`.
