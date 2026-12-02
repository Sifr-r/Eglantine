# Built-in MCP server

Eglantine can expose a [Model Context Protocol](https://modelcontextprotocol.io) server so AI
agents can inspect and drive the running emulator.

## Inspect a running instance

1. Check which emulator instance owns the endpoint. The running server records its URL,
   port and PID in `<user dir>/mcp-server.json`.
2. Connect a client with writes disabled for an inspection. Start with `status` to confirm
   the game and build, then read `eglantine://tools/guide` or discover the live tool schemas
   through the MCP client.
3. Use screenshots, timeline cursors or a short `perf_sample` to gather evidence. Keep
   named session files per agent when sharing the server.

This endpoint belongs to the SDL hosts' built-in server. For a session configured
with the separate NX2 debug server, use the [NX2 adapter](../nx2/debug_mcp.py).

## Enable

Start `eglantine --core-worker nx1` (Switch 1) or `eglantine --core-worker nx2` (Switch 2) with `--mcp` to enable the server
for that run. `--mcp-port <port>` also enables it.

It listens on `http://127.0.0.1:6544/mcp` (Streamable HTTP, loopback only, so only programs on
this PC can reach it).

Settings: `mcp_port` (6544), `mcp_allow_writes` (off),
`mcp_token` (optional bearer token). Command line: `--mcp`, `--mcp-port <port>`,
`--mcp-allow-writes`.

Builds include the server unless configured with `-DENABLE_MCP_SERVER=OFF`.

## Connect

From the repository root, the Python 3 client can inspect the default port:

```sh
python3 -I tools/mcp/scripts/mcp.py status
```

The client prints structured results when present. It exits 1 on a JSON-RPC error
and 2 when a tool reports an error. Set `EGLANTINE_MCP_TOKEN` when the instance requires a
token, and `EGLANTINE_MCP_SID_FILE` to a distinct session file for each agent. For a custom
server port, configure the URL in your MCP client.

Claude Code:

```sh
claude mcp add --transport http eglantine http://127.0.0.1:6544/mcp
```

Or a project `.mcp.json`:

```json
{ "mcpServers": { "eglantine": { "type": "http", "url": "http://127.0.0.1:6544/mcp" } } }
```

Stdio-only clients can use a bridge such as `npx mcp-remote http://127.0.0.1:6544/mcp`.
Test with `npx @modelcontextprotocol/inspector` (transport: Streamable HTTP).

## Tools

W means the tool needs *Allow Writes*. L means it needs the control lease, which is
granted automatically when no other agent holds it. See `acquire_control` and
`release_control` when coordinating sessions.

| Tool | What it does |
|---|---|
| `status` | Running/paused, program id, title, build id, guest frame, perf, version |
| `timeline` | Cursor-based read of everything recorded (log lines, state, marks...) |
| `wait_for` | Block until a matching timeline event happens |
| `mark` | Insert a labelled marker into the timeline |
| `set_log_filter` (L) | Change log classes/levels at runtime |
| `act` | Input (W, L) + wait (event / guest frames / ms) + capture (screenshot, timeline, controller, perf) in one call |
| `list_games` | Games in the game list |
| `boot_game`, `pause`, `resume`, `stop`, `quit_emulator` (L) | Lifecycle |
| `screenshot` | PNG of the presented frame |
| `press_buttons`, `set_stick`, `input_sequence`, `release_all` (W, L) | Virtual gamepad input (wall-clock) |
| `get_controller_state` | Buttons/sticks as the game sees them |
| `tas_status`, `tas_read_script` | TAS engine state; read a script or the last recording |
| `tas_write_script`, `tas_play`, `tas_stop`, `tas_record_start`, `tas_record_stop`, `tas_set_options` (W, L) | Frame-locked TAS scripts (write as steps or raw TAS-nx, play with screenshots at frames, record a human) |
| `screen_label`, `screen_state`, `screen_labels` | Name screens by fingerprint per game ("title", "loading", "gameplay"), then ask which screen is showing without an image |
| `probe_save`, `probe_read` | Named game variables (`Module+0xOFF`, pointer chains `->0x10`, value meanings) |
| `route_save`, `route_list` | Save, list, or remove per-game routes |
| `route_run` (W, L) | Run a per-game route with input and waits for screens or probe values |
| `route_status` | Check progress of the running or last route |
| `route_stop` (L) | Stop a background route |
| `route_record_start`, `route_record_stop` | Record what is played into a route (checkpoints at settled screens, timed input otherwise) |
| `screenshot_raw` | Capture-layer frame: 1280x720, no post-processing, works hidden/paused |
| `game_info`, `firmware_status` | Running game metadata and icon; installed firmware |
| `process_info`, `memory_map`, `list_threads` | Process layout and modules, mapped regions, guest threads with CPU time |
| `backtrace` (L) | Symbolized guest thread backtraces |
| `read_memory`, `search_memory` | Read or search guest memory |
| `write_memory` (W, L) | Write typed values or hex bytes to guest memory |
| `watch_add`, `watch_list`, `watch_remove` | Values sampled every frame; changes become `watch` timeline events |
| `scan_start`, `scan_next`, `scan_results` | Cheat-Engine-style search for an unknown address |
| `ipc_trace`, `ipc_summary`, `svc_trace`, `list_services` | Runtime IPC/SVC tracing into the timeline, call summary, registered services |
| `debugger_status` | Check the state of the emulator's GDB stub and debugger session |
| `debugger_attach`, `debugger_detach` (L) | Attach to or detach from the emulator's GDB stub. Enable the stub before booting a game. |
| `breakpoint_add` (W, L), `breakpoint_list`, `breakpoint_remove` (L) | Exec breakpoints and read/write/access watchpoints by address or `Module+0xoffset`; hits are `break` timeline events with registers and a backtrace (mode `log`), or leave the game paused (mode `stop`) |
| `debugger_pause`, `debugger_step`, `debugger_continue` (L) | Pause through the debugger, single-step, resume |
| `dump_set` (W, L), `dump_list`, `dump_read` | Shader (.ash), SPIR-V and macro dumps: turn on, list what was written, read part of a file |
| `report_list`, `report_read` | Crash, svcBreak, unimplemented-function and other reports (with `reporting_services` on) |
| `fs_access_log` | The FS access log a game writes (with `enable_fs_access_log` on before boot) |
| `ab_test` (W, L), `ab_test_status`, `ab_test_stop` (L) | Measure 2-6 values of a setting with a route or perf sample each (reboots when the setting needs it) and restore it |
| `unimplemented_commands` | Unimplemented service commands with counts, request words and the first caller's backtrace (also posted live as `unimpl` events) |
| `gpu_profile` | NX2 GPU-thread profiler toggled live, per-thread zones and counters as JSON |
| `perf_sample` | Frame pacing (fps, p95/p99 frame times, 1% low), a GPU profile of the same window and host CPU per thread, plus a baseline check or screenshot |
| `baseline_save`, `baseline_check` | Save a known-good frame per game; score the current frame against it |
| `summarize_since`, `timeline_export`, `compare_runs` | Clustered digest; JSONL export under `<log dir>/mcp`; diff two runs |
| `settings_list`, `settings_get`, `settings_set` (W, L) | Settings by name (credentials, serials and MCP security settings are hidden) |
| `debug_knobs` (W, L when changing values), `set_determinism` (W, L), `env_switches` | A/B knobs, fixed RNG/RTC/language/region, active `EDEN_*` variables |
| `tap`, `swipe` (W, L) | Touch screen input (0..1 coordinates) |
| `set_docked` (W, L) | Docked/handheld live, with the frontend's controller swap |
| `frame_advance` (L), `capture_frames` | Run N frames then pause (+ screenshot); a screenshot burst every N frames |
| `control_status`, `acquire_control`, `release_control` | Share one emulator between several agents |

MCP resources: `eglantine://tools/guide`, `eglantine://status`, `eglantine://game/current`
(metadata + saved labels/routes/probes), `eglantine://timeline/summary`. Prompts: `boot_test`,
`investigate_unimplemented`, `perf_check`, `compare_change`. While running, the server writes
`<user dir>/mcp-server.json` (url, port, pid; never the token). Log events redact key-like hex.

Crashes (`svcBreak`, fatal) are posted as `crash` timeline events with the thread's backtrace.

## Other HTTP endpoints (same port, same Host/Origin/token checks)

| Endpoint | Use |
|---|---|
| `GET /` | Read-only dashboard: live screen, status, screen label, control holder, live event log |
| `GET /events/wait?kinds=crash,unimpl&timeout_s=600` | Blocks until a matching event, then returns it: run it as a background `curl` to be woken by a crash |
| `GET /stream/timeline?min_level=info` | The timeline as server-sent events |
| `GET /mcp` + `Accept: text/event-stream` + session | MCP server-to-client stream: `notifications/message` for crashes, new unimplemented commands, warning+ logs |
| `GET /status.json`, `GET /screen.png?w=640` | Data behind the dashboard |

With `mcp_token` set, pass `Authorization: Bearer <token>` (or `?token=` in a browser).

## Core worker hosts

For an unattended Switch 2 run, use
`eglantine --core-worker nx2 --mcp [--mcp-port N] [--mcp-allow-writes] -g <game>`. The same flags apply to
`eglantine --core-worker nx1` for Switch 1. The host opens the game from the command line and exits on
`stop` or `quit_emulator`.

## Code

[`src/mcp/`](../../src/mcp/) owns the transport-independent protocol (`protocol.*`), tool registry and argument
validation (`tool_registry.*`), event timeline (`timeline.*`), server/HTTP binding and extra
endpoints (`server.*`, `dashboard.h`), tools (`tools/`, shared pieces in `tool_helpers.h`).
Both SDL hosts use [`CliMcpHost`](../../src/yuzu_cmd/mcp_host_cli.h). The server uses each
core's `core/debugger/trace_hooks.h` for IPC, SVC and crash events,
`Service::g_unimplemented_hook` for unimplemented calls, and `VideoCommon::Nx2Profile` for
NX2 performance snapshots.
Per-game data: `<config>/mcp/{screens,probes,routes}/<program id>.json`.
See the [MCP unit tests](../../src/tests/mcp/) and
[`mcp.py`](./scripts/mcp.py) command-line client.
