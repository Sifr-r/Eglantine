# GPUI ↔ Core-Worker JSON Protocol

The Rust GPUI desktop shell (`rust/apps/eglantine_gpui`) communicates with core workers
(`src/yuzu_cmd/gpui_session.{h,cpp}` for `nx1`/`nx2`/classic/libretro and
`src/emulation/dolphin/gpui_protocol.{h,cpp}` for GameCube/Wii) using newline-delimited JSON
(NDJSON) over private inherited `stdin`/`stdout` pipes.

The canonical machine-readable contract lives at
[`gpui-core-worker-protocol.schema.json`](gpui-core-worker-protocol.schema.json).

## Transport & Framing

- **Protocol version:** `1` (`"version": 1` is required on every command and event).
- **Line framing:** UTF-8 JSON objects terminated by `\n`.
- **Pipe isolation:** On startup, core workers duplicate `stdout` for protocol output and redirect
  the process's `stdout` to `stderr` so incidental logs never corrupt JSON frames.
- **Size limits:**
  - Incoming worker commands (`gpui -> worker`): `4096` bytes (`MaxLine`).
  - Session & controller-bridge events (`worker -> gpui`): `65536` bytes (`64 KiB`).
  - Tool events (`--gpui-library` / `--gpui-content`): `614400` bytes (`600 KiB`, accommodating
    `icon_hex` in `game` events).
- **Orderly shutdown:** Closing the worker's `stdin` (EOF) requests teardown even while a command
  reply is outstanding.

## Worker Support Matrix

| Direction | Message | `yuzu_cmd` (`nx1`/`nx2`/classic) | `dolphin` |
| --- | --- | --- | --- |
| `gpui -> worker` | `pause`, `resume`, `stop`, `reset`, `save_state`, `load_state`, `set_fast_forward`, `set_viewport` | Yes | Yes |
| `gpui -> worker` | `rewind_step`, `set_video_options`, `set_cheats`, `swkbd_submit`, `swkbd_edit`, `swkbd_cancel`, `tas_record_toggle`, `tas_play_toggle`, `tas_reset` | Yes | Replies `ok: false` |
| `worker -> gpui` (`--gpui-session`) | `ready`, `state`, `reply`, `error`, `home_requested`, `home_released` | Yes | Yes |
| `worker -> gpui` (`--gpui-session`) | `controller_claimed`, `tas_status`, `swkbd_show`, `swkbd_text_check`, `swkbd_close` | Yes | No |
| `worker -> gpui` (tools/bridge) | `game`, `library_done`, `content_done`, `controller`, `controller_input` | Yes | No |

## Contract Verification

Any change to protocol commands, events, states, or field names must update
`gpui-core-worker-protocol.schema.json` and stay in sync across all three implementations:

```sh
python3 -m unittest discover -s tools/ci -p "test_gpui_protocol_contract.py"
cargo test --locked --manifest-path rust/apps/eglantine_gpui/Cargo.toml
```
