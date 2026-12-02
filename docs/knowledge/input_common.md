# `input_common` — Controllers & Switch 2 Protocol

Entry points: `src/input_common/main.{h,cpp}`, `src/input_common/drivers/switch2.{h,cpp}`, `src/input_common/helpers/switch2_protocol/`.

## Core & SDL Input

- `InputCommon::InputSubsystem` owns devices; `GetKeyboard()` serves NX2 key scripts and `GetSwitch2()` exposes `InputCommon::Switch2Controllers`.
- `src/input_common/main.{h,cpp}` compares Player 1's keyboard bindings against factory defaults using order-independent comparison in `src/common/param_package.h`.
- `src/input_common/drivers/sdl_driver.cpp` checks native driver preference before opening handles, skips Switch 2 PIDs when enabled, and ignores removal events for unowned joysticks.

## Native Switch 2 Controllers

- **Protocol & framing (`src/input_common/helpers/switch2_protocol/`):**
  - `switch2_types.{h,cpp}` owns the C++ protocol codecs and product lookups. It decodes BLE `0x0553` advertisements, 12-bit stick calibration, and 60+ byte input reports, handles command and memory framing, encodes 40-bit LRA vibration, and converts IMU and mouse input.
  - `switch2_transport.h`: `ISwitch2Transport` and `ISwitch2Scanner` + `CreateBleScanner()`/`CreateUsbScanner()`, implemented in `switch2_ble_win.cpp` (WinRT BLE GATT + non-Windows stub) and `switch2_usb.cpp` (`libusb`). Dependency direction: `Switch2Controllers` -> `Switch2Driver` -> `ISwitch2Transport` <- backends.
  - `switch2_driver.{h,cpp}`: protocol state machine, calibration/LED/rumble, mouse routing.
  - **Wire invariants:** Feature flags, common report, battery/IMU layouts, and rumble frames match `linux-switch2/PROTOCOL.md`. USB strips the report id before the parser; BLE announces the startup feature mask before the normal one (`Buttons | AnalogSticks | Motion | Rumble`, plus `Mouse` for Joy-Con).
- **Driver & slots (`drivers/switch2.{h,cpp}`):** `Switch2Controllers` (`InputEngine` `"switch2"`) manages 8 player slots, Joy-Con 2 auto-combine, runtime `SplitSlot` / `MergeSlots` / `CalibrateGyro`, and mouse interpolation. `GetDeviceBindings()` returns connected controllers + parameter packages carrying stable `device_id` (serial or transport address) so assignments survive slot re-sorts. Disconnect callbacks fire once, call `UnregisterDriver`, and prevent disconnected partners from Joy-Con combining.
- **Auto-pair (`drivers/switch2_auto_pair.{h,cpp}`):**
  - `ApplyToPlayers()` pure policy: first new controller can claim Player 1 if on factory keyboard bindings; otherwise claims lowest unconnected slot not owned by another Switch 2 controller (reusing disconnected Switch 2 slots before active non-Switch 2 slots), preserving user remaps and cleared bindings.
  - `ApplyDevices()` adds multi-pass tracking (`MissingPassesBeforeDisconnect`). **Critical:** `eglantine_nx1` / `eglantine_nx2` (`CheckSwitch2AutoPair()` in `src/yuzu_cmd/yuzu.cpp`) must retain **one** `Switch2AutoPair` instance for the whole session — per-poll instances never detect disconnects. Controlled by `switch2_auto_pair` (`src/common/settings.{h,cpp}`, `settings_enums.h`).

## Verification

- `./build/bin/tests "[switch2]"` (`src/tests/input_common/switch2_protocol.cpp`, `src/tests/input_common/switch2_auto_pair.cpp`).
- `./build/bin/tests "[tas]"` and `./build/bin/tests-nx2 "[tas]"` (`src/tests/input_common/tas_input.cpp`).
- Check USB/BLE hardware reconnect and rumble when modifying transport/protocol layers.

## TAS Recording & Playback

- **`InputCommon::TasInput::Tas` (`src/input_common/drivers/tas_input.{h,cpp}`):** Supports default `<TASDir>/script0-<n>.txt` and `<TASDir>/record.txt` plus custom script/output paths (`SetCustomScriptPath`, `SetRecordOutputPath`), compacts neutral frames on save, strips CRLF and `#` comments on load, and supports `UpdateThread(mirror_p1_to_handheld)` for handheld-mode sessions.
- **SDL3 host (`src/yuzu_cmd/tas_controller.{h,cpp}`):** Advances/records once per presented frame in `EmuWindow_SDL3::OnFrameDisplayed()`, provides `Ctrl+F7` (record/save), `Ctrl+F5` (play/stop), and `Ctrl+F6` (reload) hotkeys, auto-saves an active recording on exit, and honors `--tas-record <file>`, `--tas-play <file>`, `--tas-loop` (or `EDEN_TAS_RECORD`, `EDEN_TAS_PLAY`, `EDEN_TAS_LOOP`).
- **GPUI shell (`src/yuzu_cmd/gpui_session.{h,cpp}`, `rust/apps/eglantine_gpui/`):** Exposes `tas_record_toggle`, `tas_play_toggle`, `tas_reset` commands and `tas_status` events for Switch sessions in the gameplay top bar and pause overlay.
