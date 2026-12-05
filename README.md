<!--
# SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
# SPDX-FileCopyrightText: Copyright 2025 Eden Emulator Project
# SPDX-License-Identifier: GPL-3.0-or-later

# SPDX-FileCopyrightText: 2018 yuzu Emulator Project
# SPDX-License-Identifier: GPL-2.0-or-later
-->
<!-- lang: en-GB -->

<h1 align="center">
  <br>
  <a href="https://github.com/Sifr-r/Eglantine"><img src="https://github.com/user-attachments/assets/35031845-4bfa-4916-8bf5-bc3bce67d5e2" alt="Eglantine" width="200"></a>
  <br>
  <b>Eglantine</b>
  <br>
</h1>

<h4 align="center"><b>Eglantine</b> is a free and open-source multi-console Nintendo emulator in C++ and Rust (Switch, Switch 2, GameCube, Wii, Game Boy / GBC / GBA, Wii U Libretro host, plus experimental headless DS/3DS Rust libraries), featuring a native GPUI desktop frontend. Forked from <a href="https://github.com/Eglantine-Community/Eglantine">Eglantine-Community/Eglantine</a>.
</h4>

<p align="center">
    <a href="https://discord.gg/XkS5NVPTUY">
        <img src="https://img.shields.io/discord/1367654015269339267?color=5865F2&label=Eglantine&logo=discord&logoColor=white"
            alt="Discord">
    </a>
</p>

<p align="center">
  <a href="#screenshots">Screenshots</a> |
  <a href="#differences-from-upstream">Differences from Upstream</a> |
  <a href="#compatibility">Compatibility</a> |
  <a href="#development">Development</a> |
  <a href="#documentation">Documentation</a> |
  <a href="#building">Building</a> |
  <a href="#license">License</a>
</p>

## Screenshots

<table>
  <tr>
    <td align="center" width="50%">
      <img src="docs/static/img/gpui-switch-home.png" alt="Eglantine GPUI Switch / Switch 2 Home Menu" />
      <br />
      <sub><b>GPUI Desktop Shell</b> — Switch / Switch 2 Home Menu</sub>
    </td>
    <td align="center" width="50%">
      <img src="docs/static/img/gpui-gamecube-ipl.png" alt="Eglantine GPUI GameCube IPL Frontend" />
      <br />
      <sub><b>GameCube IPL Frontend</b> — GPUI + in-app Dolphin core</sub>
    </td>
  </tr>
  <tr>
    <td align="center" width="50%">
      <img src="docs/static/img/gpui-wii-menu.png" alt="Eglantine GPUI Wii System Menu Frontend" />
      <br />
      <sub><b>Wii System Menu Frontend</b> — GPUI + in-app Dolphin core</sub>
    </td>
    <td align="center" width="50%">
      <img src="docs/static/img/gpui-gba-library.png" alt="Eglantine GPUI Game Boy Advance Library" />
      <br />
      <sub><b>Handheld Library</b> — GBA / Classic console views</sub>
    </td>
  </tr>
</table>

## Differences from Upstream

Compared to [upstream `Eglantine-Community/Eglantine` (`nx2`)](https://github.com/Eglantine-Community/Eglantine), this fork replaces the Qt6 desktop frontend with a native Rust GPUI UI, splits Switch 1 / Switch 2 / Dolphin into isolated core worker modules, and adds multi-console emulation and Switch 2 shader/runtime work:

| Area | Upstream (`Eglantine-Community/Eglantine`) | This Fork (`Sifr-r/Eglantine`) |
| --- | --- | --- |
| **Desktop Frontend** | Qt6 widgets (`src/yuzu`) | Native Rust **GPUI** desktop app (`eglantine`, `rust/apps/eglantine_gpui`) with console-specific homes (Switch/Switch 2, GameCube IPL, Wii System Menu, handheld views), live Theme Editor (`eglantine-theme`), cover art lookup, controller navigation, and Windows `WS_CHILD` in-window gameplay |
| **Core Architecture** | Monolithic Switch core linkage | Split shared libraries (`cores/eglantine_nx1` frozen Switch 1, `cores/eglantine_nx2` active Switch 2, `cores/eglantine_dolphin`) launched via `eglantine --core-worker <nx1\|nx2\|dolphin>` with `src/emulation/nx_shared/` |
| **Supported Consoles** | Switch / Switch 2 | **Switch & Switch 2**, **GameCube & Wii** (in-app Dolphin C++23), **GB / GBC / GBA** (first-party C++20 GBA core + pinned mGBA), **Wii U** (OpenGL 4.5 Libretro host for Cemu), plus experimental headless **DS / 3DS** Rust libraries (`eglantine_ds`, `eglantine_ctr` — unit-tested only; not yet wired into a frontend core worker) |
| **Switch 2 (`nx2`) Shaders & Runtime** | Maxwell / Ampere lowering | 3-tier SM86 pipeline (Rust direct SM86-to-SPIR-V 1.6 compute `eglantine_ampere_spirv`, native C++ SM86-to-IR, lazy Maxwell fallback), multi-ISA ISPC texture kernels (`src/simd_kernels`), `Nx2SessionState` & dynamic 4/6-core / 34/36-bit sizing, Windows on-demand DRAM commit, and expanded `INx2Vi2Session` / `auddmg:u` HLE |
| **Controllers & TAS** | Standard SDL / Switch input | First-party C++ **Switch 2 BLE/USB** driver (`switch2_protocol` with Joy-Con 2 combine/split, 40-bit LRA rumble, IMU/mouse, `Switch2AutoPair`) + built-in frame-accurate **TAS** recording/playback (`Ctrl+F7` / `Ctrl+F5` / `Ctrl+F6`, CLI flags, GPUI controls) |
| **Docs, CI & Diagnostics** | External docs submodule | In-repo `docs/` tree, domain knowledge cards (`docs/knowledge/`), `ARCHITECTURE.md` task router, automated release-path/SPDX CI checks, and optional Sentry Native crash reporting (`ENABLE_SENTRY`) |

## Compatibility

Game compatibility and performance depend on the title version, build, driver, and settings. For a reproducible report, include those details and list the steps from launch to the issue. The [contribution guide](CONTRIBUTING.md#what-to-include-in-a-report) describes what to share.

## Development

For development discussions, please join us on [Discord](https://discord.gg/XkS5NVPTUY).

See the [contribution guide](CONTRIBUTING.md) for how to get involved. You can also contact any of the developers on Discord or Stoat to learn more about the current state of the emulator.

## Documentation

See the [User Handbook](docs/content/user/README.md) for setup, settings and troubleshooting.

| If you are working on | Start here |
| --- | --- |
| A code or documentation change | [Contribution guide](CONTRIBUTING.md) |
| A subsystem or test | [Architecture task map](ARCHITECTURE.md#task-map) |
| A Switch 2 runtime or shader investigation | [Debugging and lab tools](tools/README.md#switch-2-and-emulator-debugging) |
| Release history or asset attribution | [Changelog](CHANGELOG.md) and [asset provenance](ASSET_PROVENANCE.md) |

## Building

See the [General Build Guide](docs/content/Build.md).

The main desktop CMake target is `eglantine` (the GPUI desktop executable, which builds and bundles the `eglantine-core-nx1`, `eglantine-core-nx2`, and `eglantine-core-dolphin` shared core modules in `build/bin/cores/`). The Catch2 targets are `tests` and `tests-nx2`. See the [architecture task map](ARCHITECTURE.md#task-map) for targeted checks.

## License

Eglantine is licensed under the GPLv3 (or any later version). Refer to [LICENSE.txt](LICENSE.txt).
