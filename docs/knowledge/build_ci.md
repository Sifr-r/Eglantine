# `build_ci` — Debugging Toolchain, MCP, Local Storage, and CI/Release

Entry points: `CMakeLists.txt`, `tools/README.md`, `.github/workflows/source-checks.yml`, `.github/workflows/release.yml`.

## Switch 2 Debugging Toolchain (`tools/nx2/` & `mcp`)

| Tool / Interface | Purpose | Guide |
|---|---|---|
| `tools/nx2/lab_ctl.py` | Unattended `eglantine --core-worker nx2` runs (`default_binary()` resolves `build/bin/eglantine(.exe)`, `--binary` overrides; `--max-seconds` on `launch`, `stop` when done) | — |
| `tools/nx2/shader_lab.py` & `catalog.py` | Shader diagnostics UI + per-game shader catalogue (`status` / `merge` pre-commit) | [catalog README](../../tools/nx2/catalog/README.md) |
| `tools/nx2/debug_mcp.py` | Live debug server adapter (`EDEN_NX2_DEBUG_SERVER=127.0.0.1:6545`, `eglantine --core-worker nx2`) | [debug-mcp doc](../content/nx2/debug-mcp.md) |
| `tools/nx2/nvd_cubin.py` | Disassembles dumped Ampere shader programs | — |
| `src/mcp/tools/` & `mcp_host_cli.cpp` | Built-in emulator MCP server (`nx1_mcp` with `ALIAS mcp`, and `nx2_mcp` under `ENABLE_MCP_SERVER`; NX2 perf/present hooks guarded by `#ifdef EGLANTINE_CORE_NX2`) | [MCP README](../../tools/mcp/README.md) |

## Local-Only Storage (`ignore/` & `.lab/`)

- `ignore/` holds local-only bisect harnesses (`ignore/.lab/build.cmd`, `nx2_gameplay_baseline.py`), quarantined fixtures (`ignore/fixtures/`, excluded from normal `src/tests/`), quarantined legacy assets (`ignore/provenance/`), and point-in-time review snapshots.
- Git, Nix source filters, and `CPackSourceConfig.cmake.in` exclude `ignore/` and `.lab/` from tracked sources and source packages.

## Source, License, and Release Checks

| Path | Responsibility |
|---|---|
| `ASSET_PROVENANCE.md` | Source evidence, attribution, and open redistribution questions for audited assets. |
| `CPackSourceConfig.cmake.in` | Excludes root `ignore/` and `.lab/` from CPack source archives. |
| `tools/ci/check_release_paths.py` | Rejects private artifact paths in `--stdin0` Git lists or `--archives` ZIP/TAR.GZ members (`test_check_release_paths.py`). |
| `tools/ci/check_docs_layout.py` | Rejects a documentation tree that is a submodule pointer, a nested submodule, or missing its entry point and knowledge cards, so the docs stay in this repository (`test_check_docs_layout.py`). |
| `tools/ci/license-header.sh` | Checks/repairs SPDX headers on diffs against `nx2` (excludes third-party trees like `externals/FidelityFX-SDK`; `test_license_header.py`). |
| `tools/ci/test_workflows.py` | Validates `.github/workflows` & `.github/actions` triggers, timeouts, cache wiring, and hygiene. |
| `.github/workflows/test-linux.yml` | Reusable headless Linux Catch2 (`tests`, `tests-nx2`, `dynarmic_tests`), Rust workspace/`eglantine_theme`/GPUI/Android tests, and Python/script (`test_lab_ctl.py`, CI tests) workflow (`ccache` + `.cache/cpm`). |
| `.github/workflows/source-checks.yml` | Runs tree scan, documentation-layout check, `license-header.sh` on PRs, and `test-linux.yml` on `push` (`nx2`, `nx2-experimental`) / `pull_request`. |
| `.github/workflows/build-android.yml` | Android Gradle build for `arm64-v8a`. The native host links `adrenotools`, NX1 through CMake aliases, and the Rust `eglantine_android` frontend. |
| `.github/workflows/release.yml` | Trusted-checkout scan of build commit + ZIP/TAR.GZ/AppImage/macOS bundle (`build-{linux,windows,macos}.yml` ship `eglantine` + `cores/eglantine_{nx1,nx2,dolphin}`, plus `dist/eglantine.icns` + licenses/asset record), `SHA256SUMS`, and `actions/attest-build-provenance`. |
| `.github/workflows/obsolete-on-release.yml` | Marks unpinned/unassigned/unmilestoned open issues obsolete post-release. |

## PGO Profile Asset (`eglantine.profdata`)

`eglantine.profdata` (~15 MB merged LLVM PGO profile) is currently tracked directly at the repository root (with REUSE copyright/license coverage in `.reuse/dep5`) because `nix/package.nix:36` reads `srcPath + "/eglantine.profdata"` via `builtins.path`. Nix `builtins.path` hashes the file in the source tree directly and cannot dereference a Git LFS pointer file without migrating the fetch path.

When migrating `eglantine.profdata` out of Git history (without breaking CI or Nix PGO builds):

1. Publish the merged `eglantine.profdata` as a versioned GitHub release asset (e.g., under a dedicated `pgo-profile-<date>` tag) and record its SHA-256 digest.
2. Update `nix/package.nix` to replace `builtins.path { path = srcPath + "/eglantine.profdata"; ... }` with a pinned `pkgs.fetchurl { url = ...; hash = "sha256-..."; }` (keeping the stable store path property for `ccache`).
3. Update `.github/workflows/build-linux.yml` and `.github/workflows/build-windows.yml` (`mingw-pgo`) to download the release asset and verify its SHA-256 digest before CMake configure instead of checking `test -s eglantine.profdata` in the checkout.
4. Remove `eglantine.profdata` from Git tracking and remove its `.reuse/dep5` stanza once all active CI and Nix consumers use the pinned release asset.

## Verification

- `python -I tools/ci/test_check_release_paths.py`, `python -I tools/ci/test_workflows.py`, and `python -I tools/nx2/test_lab_ctl.py`
- `python -I tools/ci/test_check_docs_layout.py` and `python3 -I tools/ci/check_docs_layout.py --ref HEAD`
- `git diff --cached --name-only --diff-filter=ACMR -z | python3 -I tools/ci/check_release_paths.py --stdin0`
