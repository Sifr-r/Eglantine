# `frontends` — GPUI Shell, SDL Host, `frontend_common`, and Sentry

Entry points: `rust/apps/eglantine_gpui/src/main.rs`, `src/yuzu_cmd/yuzu.cpp`, `src/yuzu_cmd/core_dispatch.h`, `src/frontend_common/config.cpp`.

## Targets & Responsibilities

| CMake Target | Output (`build/bin/`) | Role |
|---|---|---|
| `eglantine` (`eglantine-gpui` alias) | `eglantine` | Single desktop GPUI executable (`ENABLE_GPUI=ON`), self-dispatches `--core-worker <nx1\|nx2\|dolphin>` |
| `eglantine-core-nx1` | `cores/eglantine_nx1` | Switch 1 / classic / DS / 3DS / Libretro shared core module (`EGLANTINE_CORE_NX1`, `nx1_*`), GPUI metadata/content/controller backend, CLI Switch 2 auto-dispatcher |
| `eglantine-core-nx2` | `cores/eglantine_nx2` | Switch 2 shared core module (`EGLANTINE_CORE_NX2`, `nx2_*`, omits classic runtime), NX2 lab runner |
| `eglantine-core-dolphin` | `cores/eglantine_dolphin` | Compiled in-app Dolphin C++23 GameCube/Wii shared core module (`src/emulation/dolphin/`, `externals/dolphin/`) |

## GPUI Desktop Frontend (`rust/apps/eglantine_gpui/`)

GPUI owns the single desktop executable (`--safe-theme`, `-f`/`--fullscreen`, `-g`/`--game`, `-u`/`--user`) in an isolated Cargo workspace (`rust/apps/eglantine_gpui/Cargo.toml`). When invoked with `--core-worker <nx1|nx2|dolphin>`, `eglantine` loads the matching `cores/eglantine_{nx1,nx2,dolphin}` shared library (`eglantine_core_main`) and runs that core in an isolated worker process. Switch 1, classic games, and Cemu (Libretro) run on `nx1`, Switch 2 runs on `nx2`, and GameCube/Wii run on `dolphin`.

| Module(s) | Responsibility |
|---|---|
| `main.rs`, `shell.rs`, `shell_effects.rs`, `views.rs`, `navigation.rs` | Startup and CLI, shell state and actions, asynchronous effects, views and overlays, and spatial focus navigation |
| `settings_catalog.rs` | Group names and contextual help for settings categories, options, and actions |
| `console_navigation.rs`, `console_views.rs`, `ds_home.rs`, `ctr_home.rs`, `gamecube_home.rs`, `wii_home.rs` | Catalog and per-console selection, filter and scroll state, console rail, family library layouts, and stylized Nintendo DS System Menu, Nintendo 3DS HOME Menu, GameCube IPL, and Wii System Menu frontends |
| `controller.rs` | Controller shell navigation (`gilrs` + `eglantine --core-worker nx1 --gpui-controller` Switch 2 BLE/USB bridge) + remappable Home fallback + Windows `os_text_scale()` |
| `appearance.rs`, `theme.rs` | GPUI theme editor and the shared theme API re-export ([theme guide](../content/user/GpuiThemes.md)) |
| `rust/crates/eglantine_library/src/lib.rs` | Stable console IDs, catalog order, and default layout families |
| `rust/crates/eglantine_theme/src/lib.rs`, `components.rs` | Theme manifest validation, component style resolution, and console palettes |
| `rust/crates/eglantine_theme/src/theme_package.rs`, `theme_tests.rs` | Atomic theme archive I/O and package compatibility tests |
| `library.rs`, `metadata.rs` | Library roots, recency, local cover matching, and offline metadata cache (`metadata-cache.json`) |
| `nintendo_game.rs` | Identifies GameCube, Wii, and Wii U files with bounded header checks shared by scanning and direct launch |
| `cover_art.rs` | On-demand online cover lookup, image validation, and custom cover caching |
| `emulator_config.rs`, `settings_presets.rs` | Desktop settings (defaults match `settings.h`: `gpu_accuracy = Low`, `async_presentation = true`), one-time `qt-config.ini` import, global/per-game `Low`/`Medium`/`High`/`Debugging` presets, and per-game launch overrides including `CoreBackend` |
| `core_worker.rs`, `session.rs`, `software_keyboard.rs`, `host_tool.rs`, `content.rs` | Resolves `CoreWorker` (`Nx1`, `Nx2`, `Dolphin`), loads `cores/eglantine_{nx1,nx2,dolphin}` in `--core-worker` mode, supervises pipes (`gpui_session.{h,cpp}`, `gpui_controller.{h,cpp}`) including inline software keyboard (`inline_mode`, `swkbd_edit`), and runs one-shot metadata/content ops (`gpui_library.{h,cpp}`, `gpui_content.{h,cpp}`) on `--core-worker nx1` |

- **Library discovery & core routing:** The shell requests asynchronous `eglantine --core-worker nx1 --gpui-library` scans (`--gpui-content` and `--gpui-controller` also run on `--core-worker nx1`). C++ owns traversal, file validation, and metadata discovery (`nx1`'s preserved loader/NUP/metadata layer). The bounded `emulation/classic/cartridge` probe identifies GB, GBC, and GBA library entries and extracts ROM header metadata; `gpui_library.cpp` also probes `.nds` (`ds_core`) and `.3dsx`/`.3ds`/`.cci`/`.cxi`/`.app` (`ctr_core`) images and routes launches to `DesktopHandheld::Session` (`src/yuzu_cmd/handheld_session.{h,cpp}`) with dual-screen SDL3/GPUI viewport embedding and mouse-to-touchscreen mapping. The native loader extracts Switch/Switch 2 NACP metadata and tags Switch generations when program metadata confirms them. `parse_system_console()` + `resolve_core()` route confirmed Switch 2 titles to `--core-worker nx2` and Switch 1 / unclassified / classic / DS / 3DS entries to `--core-worker nx1`, honoring per-game `CoreBackend` (`Auto`, `Nx1`, `Nx2`) overrides.
- **Settings drawer:** Value menus support keyboard and controller selection. Emulation, Graphics, and Debug categories include a **Settings preset** (`Low`, `Medium`, `High`, `Debugging`) that applies across CPU, graphics, and diagnostic settings globally or per-game. Per-game menus offer **Use global setting** to remove an override. Hover and focused-row descriptions use the same catalog text. Appearance edits preview in a draft until applied.
- **Cover art:** On Home or in the library, open **Pull cover art** for titles without covers. Search by title, supply an HTTPS image URL, choose a local image, or pull all missing covers. Online lookup runs through `curl`. Validated PNG, JPEG, or WebP images are cached locally.
- **In-window gameplay (Windows):** When `EGLANTINE_GPUI_PARENT_HWND` and `EGLANTINE_GPUI_VIEWPORT` are set, the `--core-worker` process attaches its Switch, classic, or Dolphin window as a `WS_CHILD` viewport inside the Eglantine GPUI window (`src/yuzu_cmd/emu_window/embedded_window.{h,cpp}`, `src/emulation/dolphin/platform_window.cpp`) and resizes via the `set_viewport` session command, keeping an in-window top bar with Emulation settings, Pause/Resume, Fullscreen, and Close Game. Desktop startup disables GPUI's DirectComposition path because its topmost surface covers the SDL child window.
- **Nintendo disc and executable discovery**. Add a library folder or use **Open File**. The library scan considers ISO, GCM, RVZ, WIA, WBFS, GCZ, CISO, and DOL for GameCube and Wii, and WUD, WUX, RPX, WUA, and WUHB for Wii U. The GPUI probe checks file signatures before listing or launching a title. Select the console in **All systems** to browse its games.
- **Tests:** `cargo test --locked --manifest-path rust/apps/eglantine_gpui/Cargo.toml` (add `--no-default-features --lib` for GPUI-free unit tests); `python -I src/yuzu_cmd/tests/gpui_session.py build/bin/eglantine.exe --core nx1`, `python -I src/yuzu_cmd/tests/gpui_session.py build/bin/eglantine.exe --core nx2`, and `python -I src/emulation/dolphin/tests/dolphin_session.py build/bin/eglantine.exe`.

### Embedded Nintendo cores

GameCube and Wii titles run natively in-app via `eglantine --core-worker dolphin` (`cores/eglantine_dolphin`, compiled from upstream Dolphin `2606a` via `externals/dolphin/` when `ENABLE_DOLPHIN_RUNTIME=ON`). Upstream `Data/Sys` is staged as `Sys` beside `eglantine`, and per-profile saves, NAND, and config live under `<EdenDir>/dolphin/profiles/<profile>`.

The desktop Libretro host (`eglantine --core-worker nx1` with `EGLANTINE_GPUI_LIBRETRO=cemu`) is reserved for Cemu (Wii U). Place `cemu_libretro.dll` (or the platform library suffix on Linux and macOS) in the `cores` folder beside `eglantine` (alongside `eglantine_nx1`, `eglantine_nx2`, and `eglantine_dolphin`). The host requires an OpenGL 4.5 core context. [Cemu core](https://docs.libretro.com/library/cemu/)

The Cemu system root is `<EdenDir>/libretro/cemu/system` (containing a `Cemu` directory), and the per-profile save root is `<EdenDir>/libretro/cemu/saves/<profile>`.

| File | Responsibility |
|---|---|
| `externals/libretro/include/libretro.h` | Upstream Libretro C API declarations and license. [Upstream header](https://github.com/libretro/libretro-common/blob/master/include/libretro.h) |
| `src/emulation/libretro/core.h`, `core.cpp` | Core host interface, dynamic library lifetime, and Libretro callbacks |
| `src/yuzu_cmd/libretro_output.h`, `libretro_output.cpp` | SDL output interface, OpenGL frame presentation, audio, and controller input |
| `src/yuzu_cmd/libretro_session.h`, `libretro_session.cpp` | SDL session interface, frame pacing, and GPUI pause, resume, viewport and stop commands |

## Android Frontend (SDL + Rust)

`src/android/app/` builds the shipping ARM64 APK with package ID `dev.eden.eden_emulator`. It launches the upstream SDL activity directly. SDL supplies the managed platform code, and the module contains zero first-party Kotlin or Java app classes (Gradle scripts also use Groovy).

| Path | Responsibility |
|---|---|
| `src/android/app/build.gradle` | Package the upstream SDL activity and the two native libraries. |
| `src/android/app/src/main/AndroidManifest.xml` | Declare the upstream SDL activity as the launcher. |
| `src/android/app/.gitignore` | Exclude local Android CMake outputs. |
| `src/android/app/native/CMakeLists.txt` | Build `libmain.so` and repackage the pinned SDL archive as `libSDL3.so`. |
| `src/android/app/native/sdl_shared.c` | Anchor the shared SDL target while the linker retains the upstream JNI symbols. |
| `src/android/app/native/main.cpp` | Adapt SDL input, gamepads/sensors, lifecycle, and file/folder picker events to Rust, and replay Rust draw commands through SDL. Recreate the SDL window when switching between the menu renderer and the core’s Vulkan surface. |
| `src/android/app/native/core_session.{h,cpp}` | Own the C++ core session, in-place Vulkan surface recreation, `adrenotools` custom Vulkan driver loading, `VirtualGamepad` routing, unified Android storage (`SDL_GetAndroidExternalStoragePath` with internal fallback), `.keys`/`.so` installation, and emulation lifecycle. |
| `src/android/app/native/native_config.{h,cpp}` | Implement `Config` (`frontend_common`) INI persistence for Android, overlay, and GPU driver settings without JNI. |
| `src/android/app/native/document_vfs.{h,cpp}` | Expose seekable Android documents to the core as read-only VFS files and scan SAF folder trees (`DocumentsContract`) with `Loader` metadata inspection. |
| `src/common/android/android_settings.{h,cpp}` | Shared Android settings schema compiled into `common`. |
| `src/common/android/ffmpeg.cpp` | Supply Android’s process Java VM to FFmpeg. |
| `rust/apps/eglantine_android/Cargo.toml` and `Cargo.lock` | Define and lock the standalone Rust library build. |
| `rust/apps/eglantine_android/include/eglantine_android.h` | Declare the C ABI (`EglAndroidDrawCmd`, `EglAndroidGameEntry`, `EglAndroidOverlayEvent`, `EglAndroidSettings`, actions, keys, viewport, lifecycle) shared with `main.cpp`. |
| `rust/apps/eglantine_android/src/lib.rs` | Expose the frontend C ABI. |
| `rust/apps/eglantine_android/src/library.rs` | Persist scanned SAF folders and discovered games (`android_library.tsv`). |
| `rust/apps/eglantine_android/src/overlay.rs` | Own multi-touch virtual gamepad controls, controller auto-hide, and `android_overlay.tsv` persistence. |
| `rust/apps/eglantine_android/src/settings.rs` | Own settings snapshot normalization, toggle/cycle transitions, and display labels. |
| `rust/apps/eglantine_android/src/state.rs` | Own document/folder/keys/driver selection, view switching, launch transitions, key readiness, overlay state, and frontend status messages. |
| `rust/apps/eglantine_android/src/ui.rs` | Own logical viewport layout, library/settings views, pointer/key hit-testing, text wrapping, and draw-list generation. |

- **Build:** From `src/android/`, run `./gradlew :app:assembleMainlineRelWithDebInfo` (`gradlew.bat` on Windows). `src/android/app/native/CMakeLists.txt` stays untouched and links `nx1` (`src/emulation/nx1/`) via the `core`, `video_core`, and `shader_recompiler` CMake aliases.
- **Tests:** `cargo test --manifest-path rust/apps/eglantine_android/Cargo.toml --locked --offline`.
- Pick a single game file or add a game folder (and optionally install `prod.keys` or a custom Turnip `.so` driver under **Settings**) and choose **Start**. Physical gamepads and sensors route via SDL3 (`VirtualGamepad`), touch controls auto-hide when a controller is active, and backgrounding recreates the Vulkan surface in-place on resume. Tap the top-center pause zone, tap with three fingers, or press Escape/Back to stop.
- Uses Dynarmic with fastmem disabled when Android runs the ARM64 app through x86 translation. ARM64 devices use the normal core backend defaults.
- Shares the app-external storage layout (`keys/`, `nand/`, `sdmc/`, `config/`); Android uses `Core::System`'s built-in default C++ applets (`SetDefaultAppletsIfMissing()`, with controller configuration handled in-app and no custom software keyboard, web browser, or NFC/amiibo cabinet applets).

## `frontend_common` & Core Modules (`eglantine-core-nx1`, `eglantine-core-nx2`)

- **Discovery & formats:** `src/emulation/nx_shared/core/loader/loader.cpp` (preserved alongside `AppLoader_NUP` and `PlatformProfile`) owns extension recognition + separate desktop/Android game/external-content lists (`document_vfs.cpp` filters SAF scans with `Loader::GetFileExtensions(AndroidGame)`; `[loader-formats]`). Native NUP publishes a program ID once ExeFS has both `main` and `main.npdm`. `src/frontend_common/game_list_{discovery.h,metadata.{h,cpp}}` provide shared metadata (`frontend_common` splits into `nx1_frontend_common` with `ALIAS frontend_common` and `nx2_frontend_common`).
- **CLI auto-dispatch (`src/yuzu_cmd/core_dispatch.{h,cpp}`, `launch_params.{h,cpp}`):** `eglantine_nx1` supports `--core <nx1|nx2|auto>` and `EDEN_NX2_PLATFORM=switch1|switch2|1|2`. The last `--core` option controls selection. An invalid value or missing operand on that option fails before dispatch. Direct game launches on `--core-worker nx1` probe title/update metadata via `YuzuCmd::ProbeSwitch2Platform()` and forward to `eglantine --core-worker nx2` via `SpawnSiblingNx2()` when Switch 2 is confirmed (or `--core nx2`); `eglantine_nx2` rejects `--core nx1` and guards against re-exec loops.
- **INI & play time:** `Config::WriteToIni()` (`config.cpp`) writes via unique temp file + flush/sync (`_commit`/`fsync`) + atomic rename (`[config_persistence]`). `PlayTimeManager` (`play_time_manager.{h,cpp}`) joins its worker before checking `modified` on destruction (`src/tests/frontend_common/play_time.cpp`).
- **Auto-pair:** `eglantine_nx1` / `eglantine_nx2` poll a single `Switch2AutoPair` instance ~1/s (`switch2_auto_pair=false` disables).

## Game Boy runtime

| Path | Responsibility |
|---|---|
| `src/emulation/gba/` | First-party C++20 GBA emulator core (ARM7TDMI, PPU, APU, DMA, timers, SRAM/EEPROM/Flash/RTC, save states, rewind, cheats, LCD color correction, interframe blending, HLE/external BIOS) |
| `src/emulation/classic/cartridge.{h,cpp}` | Bounded header and checksum validation shared by discovery and launch |
| `src/emulation/classic/runtime.{h,cpp}` | Routes GBA cartridges to `gba_core` (`src/emulation/gba/`) and GB/GBC to mGBA, providing frames, 48 kHz audio, battery saves, save states, rewind, cheats, and video enhancements |
| `src/emulation/classic/battery_save.{h,cpp}` | Size-checked battery reads and atomic replacement of save files |
| `src/emulation/classic/CMakeLists.txt` | Independent cartridge and runtime targets |
| `src/yuzu_cmd/classic_session.{h,cpp}` | Desktop SDL window, audio, input, hotkeys (`F1`–`F3`, `F5`–`F9`, `Tab`), frame pacing, GPUI pipe events, BIOS/state/save paths |
| `externals/mgba/CMakeLists.txt`, `cpmfile.json` | Pinned mGBA build configuration, archive digest, and notice staging |
| `dist/classic_runtime_sources.txt` | Sources and rebuild instructions shipped beside the upstream license notices |

- Desktop builds enable `ENABLE_CLASSIC_RUNTIME` on `eglantine-core-nx1` (`eglantine-core-nx2` omits `classic_session`/`classic_runtime`). Use `-DENABLE_CLASSIC_RUNTIME=OFF` for a desktop build without embedded Game Boy gameplay. `eglantine_nx1` sends raw GB, GBC, and GBA files to the classic session before Switch initialization.
- Saves use `<EdenDir>/classic/saves/<profile>/<system>/<rom-sha256>.sav`. The host snapshots battery state during play and on pause, then flushes final battery state after stopping. ROM files are opened read-only.
- Windows archives include `licenses/classic` from the staged binary folder. Linux tarballs include the same directory, and AppImages and installs use `share/licenses/eglantine/classic`. The sources file records how to rebuild with a replacement mGBA checkout.
- Tests use generated cartridge fixtures in `src/tests/emulation` and the GPUI host protocol harness. Android remains on its native Switch session path.

## Sentry Crash Reporting (`ENABLE_SENTRY=ON`, default `OFF`)

- Static Sentry Native 0.17.5 SDK (`SENTRY_BACKEND=inproc`) wired through `CMakeLists.txt`, `src/frontend_common/sentry_crash_reporter.{h,cpp}`, and `src/yuzu_cmd/yuzu.cpp` (`EDEN_NX2_CRASH_DUMP` takes precedence on Windows).
- Starts only if `SENTRY_DSN` is set (`SENTRY_ENVIRONMENT` defaults to `production`; release `eglantine@<commit>`, tag `frontend=sdl`, queue at `sentry/<frontend>`). Sends crash stacks + loaded modules only (no logs, accounts, game metadata, or attachments); upload matching PDB/ELF/dSYM via `sentry-cli debug-files upload`.
