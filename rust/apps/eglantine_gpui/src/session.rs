// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

use crate::core_worker::CoreWorker;
use crate::emulator_config::{CoreBackend, EmulatorConfig};
use crate::host_tool;
use crate::library::parse_system_console;
use crate::nintendo_game;
use crate::software_keyboard::{SwkbdShowRequest, SwkbdTextCheckKind};
use eglantine_library::ConsoleId;
use serde::Deserialize;
use std::io::{BufRead, BufReader, Read, Write};
use std::path::{Path, PathBuf};
use std::process::{Child, Command, Stdio};
use std::sync::mpsc::{self, Receiver};
use std::thread;
use std::time::{Duration, Instant};

const PROTOCOL: u32 = 1;
const MAX_FRAME: u64 = 64 * 1024;
const BOOT_TIMEOUT: Duration = Duration::from_secs(180);
const CONTROL_TIMEOUT: Duration = Duration::from_secs(30);
const LIBRETRO_ENV: &str = "EGLANTINE_GPUI_LIBRETRO";

#[derive(Clone, Copy, Debug, Default, Deserialize, PartialEq, Eq)]
#[serde(rename_all = "snake_case")]
pub enum TasState {
    #[default]
    Stopped,
    Recording,
    Running,
}

#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct TasStatus {
    pub state: TasState,
    pub frame: u64,
    pub total_frames: u64,
    pub last_saved: Option<String>,
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub enum SessionEvent {
    Running,
    Paused,
    Stopped,
    HomeRequested,
    HomeReleased,
    ControllerClaimed,
    ActionCompleted,
    TasStatus(TasStatus),
    SoftwareKeyboardShow(SwkbdShowRequest),
    SoftwareKeyboardTextCheck {
        request_id: u64,
        result: SwkbdTextCheckKind,
        message: String,
    },
    SoftwareKeyboardClose {
        request_id: u64,
    },
    Error(String),
}

#[derive(Clone, Copy, Debug, Deserialize, PartialEq, Eq)]
#[serde(rename_all = "snake_case")]
enum State {
    Starting,
    Running,
    Paused,
    Stopping,
    Stopped,
}

#[derive(Debug, Deserialize)]
struct Envelope {
    version: u32,
    #[serde(flatten)]
    event: WireEvent,
}

#[derive(Debug, Deserialize)]
#[serde(tag = "event", rename_all = "snake_case")]
enum WireEvent {
    Ready,
    State { state: State },
    HomeRequested,
    HomeReleased,
    ControllerClaimed,
    TasStatus {
        state: TasState,
        frame: u64,
        total_frames: u64,
        #[serde(default)]
        last_saved: Option<String>,
    },
    SwkbdShow {
        #[serde(default)]
        inline_mode: bool,
        request_id: u64,
        #[serde(default)]
        header_text: String,
        #[serde(default)]
        sub_text: String,
        #[serde(default)]
        guide_text: String,
        #[serde(default)]
        ok_text: String,
        #[serde(default)]
        initial_text: String,
        #[serde(default)]
        min_length: u32,
        #[serde(default)]
        max_length: u32,
        #[serde(default)]
        password: bool,
        #[serde(default)]
        multiline: bool,
        #[serde(default)]
        disable_cancel: bool,
    },
    SwkbdTextCheck {
        request_id: u64,
        result: SwkbdTextCheckKind,
        #[serde(default)]
        message: String,
    },
    SwkbdClose {
        request_id: u64,
    },
    Error { message: String },
    Reply { id: u64, ok: bool, state: Option<State>, message: Option<String> },
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct ViewportRect {
    pub x: i32,
    pub y: i32,
    pub width: i32,
    pub height: i32,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct EmbedTarget {
    pub parent_window: u64,
    pub viewport: ViewportRect,
}

#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct GbaLaunchConfig {
    pub bios_path: Option<String>,
    pub color_correction: bool,
    pub interframe_blending: bool,
    pub cheats: Vec<String>,
}

struct Launch {
    game: PathBuf,
    core: GameplayCore,
    fullscreen: bool,
    config: Option<PathBuf>,
    home_key: String,
    home_button: String,
    user_profile: Option<u8>,
    handoff: bool,
    gba: GbaLaunchConfig,
    embed: Option<EmbedTarget>,
    ble_handoff: Option<String>,
    _override_file: Option<tempfile::TempPath>,
}

#[derive(Clone, Copy)]
enum GameplayCore {
    BuiltIn(CoreBackend),
    Dolphin,
    Cemu,
}

impl GameplayCore {
    fn for_console(console: ConsoleId) -> Option<Self> {
        match console {
            ConsoleId::GameCube | ConsoleId::Wii => Some(Self::Dolphin),
            ConsoleId::WiiU => Some(Self::Cemu),
            _ => None,
        }
    }

    fn probe(game: &Path, console: Option<ConsoleId>) -> Result<Option<Self>, String> {
        let canonical = game.canonicalize().ok();
        if let Some(detected) = nintendo_game::probe(canonical.as_deref().unwrap_or(game))? {
            return Ok(Self::for_console(detected.console));
        }
        if console.and_then(Self::for_console).is_some() {
            return Err(format!("Could not recognize the Nintendo game image at {}", game.display()));
        }
        Ok(None)
    }

    fn worker(self) -> CoreWorker {
        match self {
            Self::BuiltIn(backend) => host_tool::worker_for_core(backend),
            Self::Dolphin => CoreWorker::Dolphin,
            Self::Cemu => CoreWorker::Nx1,
        }
    }
}

struct Host {
    child: Child,
    input: Receiver<Result<WireEvent, String>>,
    launch: Launch,
    state: Option<State>,
    pending: Option<(u64, Instant)>,
    deadline: Instant,
    ready: bool,
    reported_error: bool,
    desired_viewport: Option<ViewportRect>,
    sent_viewport: Option<ViewportRect>,
}

pub fn resolve_core(
    console: Option<ConsoleId>,
    system: Option<&str>,
    override_backend: CoreBackend,
) -> CoreBackend {
    match override_backend {
        CoreBackend::Nx1 => CoreBackend::Nx1,
        CoreBackend::Nx2 => CoreBackend::Nx2,
        CoreBackend::Auto => {
            if console == Some(ConsoleId::Switch2)
                || parse_system_console(system) == Some(ConsoleId::Switch2)
            {
                CoreBackend::Nx2
            } else {
                CoreBackend::Nx1
            }
        }
    }
}

#[derive(Default)]
pub struct SessionClient {
    host: Option<Host>,
    restart: bool,
    next_id: u64,
    pending_ble_handoff: Option<String>,
}

impl SessionClient {
    pub fn set_next_ble_handoff(&mut self, handoff: Option<String>) {
        self.pending_ble_handoff = handoff;
    }
    pub fn launch(&mut self, game: &Path, fullscreen: bool, config: Option<&Path>) -> Result<(), String> {
        self.launch_with_gba(game, fullscreen, config, GbaLaunchConfig::default())
    }

    pub fn launch_with_gba(
        &mut self,
        game: &Path,
        fullscreen: bool,
        config: Option<&Path>,
        gba: GbaLaunchConfig,
    ) -> Result<(), String> {
        self.launch_with_embed(game, fullscreen, config, gba, None)
    }

    pub fn launch_with_embed(
        &mut self,
        game: &Path,
        fullscreen: bool,
        config: Option<&Path>,
        gba: GbaLaunchConfig,
        embed: Option<EmbedTarget>,
    ) -> Result<(), String> {
        self.launch_with_embed_for_console(game, None, fullscreen, config, gba, embed)
    }

    pub fn launch_with_embed_for_console(
        &mut self,
        game: &Path,
        console: Option<ConsoleId>,
        fullscreen: bool,
        config: Option<&Path>,
        gba: GbaLaunchConfig,
        embed: Option<EmbedTarget>,
    ) -> Result<(), String> {
        let core = GameplayCore::probe(game, console)?
            .unwrap_or_else(|| GameplayCore::BuiltIn(resolve_core(console, None, CoreBackend::Auto)));
        self.launch_with_config(Launch {
            game: game.into(),
            core,
            fullscreen,
            config: config.map(Path::to_path_buf),
            home_key: "F10".into(),
            home_button: "guide".into(),
            user_profile: None,
            handoff: false,
            gba,
            embed,
            ble_handoff: None,
            _override_file: None,
        })
    }

    pub fn launch_game(&mut self, game: &Path, config: &EmulatorConfig) -> Result<(), String> {
        self.launch_game_with_profile(game, config, None)
    }

    pub fn launch_game_with_profile(
        &mut self, game: &Path, config: &EmulatorConfig, user_profile_override: Option<u8>,
    ) -> Result<(), String> {
        self.launch_game_with_gba(game, config, user_profile_override, GbaLaunchConfig::default())
    }

    pub fn launch_game_with_gba(
        &mut self,
        game: &Path,
        config: &EmulatorConfig,
        user_profile_override: Option<u8>,
        gba: GbaLaunchConfig,
    ) -> Result<(), String> {
        self.launch_game_with_embed(game, config, user_profile_override, gba, None)
    }

    pub fn launch_game_with_embed(
        &mut self,
        game: &Path,
        config: &EmulatorConfig,
        user_profile_override: Option<u8>,
        gba: GbaLaunchConfig,
        embed: Option<EmbedTarget>,
    ) -> Result<(), String> {
        self.launch_game_for_console(game, config, None, user_profile_override, gba, embed)
    }

    pub fn launch_game_for_console(
        &mut self,
        game: &Path,
        config: &EmulatorConfig,
        console: Option<ConsoleId>,
        user_profile_override: Option<u8>,
        gba: GbaLaunchConfig,
        embed: Option<EmbedTarget>,
    ) -> Result<(), String> {
        let core = match GameplayCore::probe(game, console)? {
            Some(core) => core,
            None => GameplayCore::BuiltIn(resolve_core(console, None, config.game_core_backend(game)?)),
        };
        let (fullscreen, override_file) = config.session_file(game)?;
        let path = override_file.as_deref().unwrap_or(config.path()).to_path_buf();
        let user_profile = user_profile_override.or_else(|| {
            let profile = config.user_profile();
            (profile != 0).then_some(profile)
        });
        self.launch_with_config(Launch {
            game: game.into(),
            core,
            fullscreen,
            config: Some(path),
            home_key: config.home_key().to_owned(),
            home_button: config.home_button().to_owned(),
            user_profile,
            handoff: false,
            gba,
            embed,
            ble_handoff: None,
            _override_file: override_file,
        })
    }

    fn launch_with_config(&mut self, mut launch: Launch) -> Result<(), String> {
        if self.host.is_some() {
            return Err("A game session is already active".into());
        }
        if !launch.game.is_file() && !launch.game.is_dir() {
            return Err(format!("Game was not found at {}", launch.game.display()));
        }
        launch.ble_handoff = self.pending_ble_handoff.take();
        self.start(launch)
    }

    fn start(&mut self, launch: Launch) -> Result<(), String> {
        let (executable, mut command) = build_command(&launch, None)?;
        let mut child = command.stdin(Stdio::piped()).stdout(Stdio::piped()).stderr(Stdio::null()).spawn()
            .map_err(|error| format!("Could not start {}: {error}", executable.display()))?;
        let stdout = child.stdout.take().expect("piped host stdout");
        let (sender, input) = mpsc::sync_channel(64);
        thread::spawn(move || {
            let mut reader = BufReader::new(stdout);
            loop {
                match read_event(&mut reader) {
                    Ok(Some(event)) => {
                        if sender.send(Ok(event)).is_err() {
                            break;
                        }
                    }
                    Ok(None) => break,
                    Err(error) => {
                        let _ = sender.send(Err(error));
                        break;
                    }
                }
            }
        });
        let initial_viewport = launch.embed.map(|embed| embed.viewport);
        self.host = Some(Host {
            child, input, launch, state: None, pending: None,
            deadline: Instant::now() + BOOT_TIMEOUT, ready: false, reported_error: false,
            desired_viewport: initial_viewport,
            sent_viewport: initial_viewport,
        });
        Ok(())
    }

    pub fn pause(&mut self) -> Result<(), String> { self.send("pause", Some(State::Running)) }
    pub fn resume(&mut self) -> Result<(), String> { self.send("resume", Some(State::Paused)) }
    pub fn stop(&mut self) -> Result<(), String> { self.send("stop", None) }

    pub fn save_state(&mut self, slot: u8) -> Result<(), String> {
        self.send_fields("save_state", None, serde_json::json!({ "slot": slot }))
    }

    pub fn load_state(&mut self, slot: u8) -> Result<(), String> {
        self.send_fields("load_state", None, serde_json::json!({ "slot": slot }))
    }

    pub fn set_fast_forward(&mut self, enabled: bool) -> Result<(), String> {
        self.send_fields("set_fast_forward", None, serde_json::json!({ "enabled": enabled }))
    }

    pub fn rewind_step(&mut self) -> Result<(), String> {
        self.send("rewind_step", None)
    }

    pub fn set_video_options(&mut self, color_correction: bool, interframe_blending: bool) -> Result<(), String> {
        self.send_fields(
            "set_video_options",
            None,
            serde_json::json!({
                "color_correction": color_correction,
                "interframe_blending": interframe_blending,
            }),
        )?;
        if let Some(host) = &mut self.host {
            host.launch.gba.color_correction = color_correction;
            host.launch.gba.interframe_blending = interframe_blending;
        }
        Ok(())
    }

    pub fn set_cheats(&mut self, codes: &[String]) -> Result<(), String> {
        self.send_fields("set_cheats", None, serde_json::json!({ "codes": codes }))
    }

    pub fn reset_game(&mut self) -> Result<(), String> {
        self.send("reset", None)
    }

    pub fn tas_record_toggle(&mut self) -> Result<(), String> {
        self.send("tas_record_toggle", None)
    }

    pub fn tas_play_toggle(&mut self) -> Result<(), String> {
        self.send("tas_play_toggle", None)
    }

    pub fn tas_reset(&mut self) -> Result<(), String> {
        self.send("tas_reset", None)
    }

    pub fn is_switch_session(&self) -> bool {
        self.host.as_ref().is_some_and(|host| {
            matches!(host.launch.core, GameplayCore::BuiltIn(_))
                && !host
                    .launch
                    .game
                    .extension()
                    .and_then(|ext| ext.to_str())
                    .is_some_and(|ext| {
                        ext.eq_ignore_ascii_case("gb")
                            || ext.eq_ignore_ascii_case("gbc")
                            || ext.eq_ignore_ascii_case("gba")
                    })
        })
    }

    pub fn restart(&mut self) -> Result<(), String> {
        self.stop()?;
        self.restart = true;
        Ok(())
    }

    pub fn submit_software_keyboard(
        &mut self,
        request_id: u64,
        text: &str,
        confirmed: bool,
    ) -> Result<(), String> {
        self.send_fields(
            "swkbd_submit",
            None,
            serde_json::json!({
                "request_id": request_id,
                "text": text,
                "confirmed": confirmed,
            }),
        )
    }

    pub fn edit_software_keyboard(&mut self, request_id: u64, text: &str) -> Result<(), String> {
        self.send_fields(
            "swkbd_edit",
            None,
            serde_json::json!({ "request_id": request_id, "text": text }),
        )
    }

    pub fn cancel_software_keyboard(&mut self, request_id: u64) -> Result<(), String> {
        self.send_fields(
            "swkbd_cancel",
            None,
            serde_json::json!({
                "request_id": request_id,
            }),
        )
    }

    pub fn sync_viewport(&mut self, viewport: ViewportRect) {
        if let Some(host) = &mut self.host {
            host.desired_viewport = Some(viewport);
            if let Some(embed) = &mut host.launch.embed {
                embed.viewport = viewport;
            }
        }
    }

    fn send(&mut self, command: &str, state: Option<State>) -> Result<(), String> {
        self.send_fields(command, state, serde_json::json!({}))
    }

    fn send_fields(&mut self, command: &str, state: Option<State>, extra: serde_json::Value) -> Result<(), String> {
        let host = self.host.as_mut().ok_or("No game session is active")?;
        if !host.ready || host.pending.is_some()
            || !matches!(host.state, Some(State::Running | State::Paused))
            || state.is_some_and(|state| Some(state) != host.state)
        {
            return Err("The game session cannot perform that action yet".into());
        }
        self.next_id += 1;
        let id = self.next_id;
        let line = build_command_line(id, command, extra)?;
        let input = host.child.stdin.as_mut().ok_or("The game host input was closed")?;
        writeln!(input, "{line}")
            .map_err(|error| format!("Could not send {command} to the game: {error}"))?;
        host.pending = Some((id, Instant::now() + CONTROL_TIMEOUT));
        Ok(())
    }

    pub fn poll(&mut self) -> Vec<SessionEvent> {
        let mut events = Vec::new();
        let Some(host) = self.host.as_mut() else { return events };
        drain_events(host, &mut events, &mut self.restart);
        let now = Instant::now();
        let timed_out = (matches!(host.state, None | Some(State::Starting | State::Stopping | State::Stopped))
            && now >= host.deadline) || host.pending.is_some_and(|(_, deadline)| now >= deadline);
        if timed_out {
            let _ = host.child.kill();
            host.pending = None;
            host.deadline = now + CONTROL_TIMEOUT;
            events.push(SessionEvent::Error("The game host did not respond in time".into()));
            host.reported_error = true;
            self.restart = false;
        }
        let status = match host.child.try_wait() {
            Ok(Some(status)) => status,
            Ok(None) => {
                let pending_viewport = (host.ready
                    && host.pending.is_none()
                    && matches!(host.state, Some(State::Running | State::Paused)))
                .then(|| {
                    host.desired_viewport
                        .filter(|viewport| host.sent_viewport != Some(*viewport))
                })
                .flatten();
                if let Some(viewport) = pending_viewport
                    && self
                        .send_fields(
                            "set_viewport",
                            None,
                            serde_json::json!({
                                "x": viewport.x,
                                "y": viewport.y,
                                "width": viewport.width,
                                "height": viewport.height,
                            }),
                        )
                        .is_ok()
                    && let Some(host) = &mut self.host
                {
                    host.sent_viewport = Some(viewport);
                }
                return events;
            }
            Err(error) => {
                self.restart = false;
                let _ = host.child.kill();
                events.push(SessionEvent::Error(format!("Could not supervise the game host: {error}")));
                events.push(SessionEvent::Stopped);
                self.host = None;
                return events;
            }
        };
        // A short-lived host can exit between the channel drain and the process status check.
        drain_events(host, &mut events, &mut self.restart);
        let mut host = self.host.take().expect("active host was checked above");
        let applet_restarted = status.code() == Some(75);
        if !host.reported_error && !status.success() && !applet_restarted {
            events.push(SessionEvent::Error(format!("The game host exited with {status}")));
            host.reported_error = true;
        }
        if (std::mem::take(&mut self.restart) || applet_restarted) && !host.reported_error {
            host.launch.handoff = applet_restarted;
            match self.start(host.launch) {
                Ok(()) => return events,
                Err(error) => events.push(SessionEvent::Error(error)),
            }
        }
        events.push(SessionEvent::Stopped);
        events
    }
}

fn drain_events(host: &mut Host, events: &mut Vec<SessionEvent>, restart: &mut bool) {
    while let Ok(event) = host.input.try_recv() {
        match event {
            Ok(WireEvent::Ready) => host.ready = true,
            Ok(WireEvent::State { state }) => apply_state(host, state, events),
            Ok(WireEvent::HomeRequested) => events.push(SessionEvent::HomeRequested),
            Ok(WireEvent::HomeReleased) => events.push(SessionEvent::HomeReleased),
            Ok(WireEvent::ControllerClaimed) => events.push(SessionEvent::ControllerClaimed),
            Ok(WireEvent::TasStatus { state, frame, total_frames, last_saved }) => {
                events.push(SessionEvent::TasStatus(TasStatus {
                    state,
                    frame,
                    total_frames,
                    last_saved,
                }));
            }
            Ok(WireEvent::SwkbdShow {
                inline_mode,
                request_id,
                header_text,
                sub_text,
                guide_text,
                ok_text,
                initial_text,
                min_length,
                max_length,
                password,
                multiline,
                disable_cancel,
            }) => events.push(SessionEvent::SoftwareKeyboardShow(SwkbdShowRequest {
                inline_mode,
                request_id,
                header_text,
                sub_text,
                guide_text,
                ok_text,
                initial_text,
                min_length,
                max_length,
                password,
                multiline,
                disable_cancel,
            })),
            Ok(WireEvent::SwkbdTextCheck { request_id, result, message }) => {
                events.push(SessionEvent::SoftwareKeyboardTextCheck { request_id, result, message });
            }
            Ok(WireEvent::SwkbdClose { request_id }) => {
                events.push(SessionEvent::SoftwareKeyboardClose { request_id });
            }
            Ok(WireEvent::Error { message }) => {
                host.reported_error = true;
                events.push(SessionEvent::Error(message));
            }
            Err(message) => {
                host.reported_error = true;
                let _ = host.child.kill();
                events.push(SessionEvent::Error(message));
            }
            Ok(WireEvent::Reply { id, ok, state, message }) => {
                if !host.pending.is_some_and(|(pending, _)| pending == id) {
                    continue;
                }
                host.pending = None;
                if ok {
                    if let Some(state) = state {
                        apply_state(host, state, events);
                    }
                    events.push(SessionEvent::ActionCompleted);
                } else {
                    *restart = false;
                    events.push(SessionEvent::Error(message.unwrap_or_else(|| "Game action was rejected".into())));
                }
            }
        }
    }
}

fn apply_state(host: &mut Host, state: State, events: &mut Vec<SessionEvent>) {
    if host.state.replace(state) == Some(state) {
        return;
    }
    match state {
        State::Starting => {}
        State::Running => events.push(SessionEvent::Running),
        State::Paused => events.push(SessionEvent::Paused),
        State::Stopping | State::Stopped => host.deadline = Instant::now() + CONTROL_TIMEOUT,
    }
}

impl Drop for SessionClient {
    fn drop(&mut self) {
        if let Some(host) = &mut self.host {
            // EOF asks the host to tear down even when a reply is outstanding.
            drop(host.child.stdin.take());
            let deadline = Instant::now() + CONTROL_TIMEOUT;
            while Instant::now() < deadline {
                match host.child.try_wait() {
                    Ok(Some(_)) => return,
                    Ok(None) => thread::sleep(Duration::from_millis(20)),
                    Err(_) => break,
                }
            }
            let _ = host.child.kill();
            let _ = host.child.wait();
        }
    }
}

fn build_command(launch: &Launch, current_exe: Option<&Path>) -> Result<(PathBuf, Command), String> {
    let worker = launch.core.worker();
    let (executable, mut command) = match current_exe {
        Some(path) => host_tool::worker_command_from(path, worker),
        None => host_tool::worker_command(worker)?,
    };
    command.arg("--gpui-session").arg("-g").arg(&launch.game);
    match launch.core {
        GameplayCore::Cemu => command.env(LIBRETRO_ENV, "cemu"),
        GameplayCore::Dolphin | GameplayCore::BuiltIn(_) => command.env_remove(LIBRETRO_ENV),
    };
    command.env_remove("EDEN_CLI_RESTART_HANDOFF");
    command.env("EGLANTINE_GPUI_HOME_KEY", &launch.home_key);
    command.env("EGLANTINE_GPUI_HOME_BUTTON", &launch.home_button);
    if let Some(bios) = &launch.gba.bios_path {
        command.env("EGLANTINE_GPUI_GBA_BIOS", bios);
    } else {
        command.env_remove("EGLANTINE_GPUI_GBA_BIOS");
    }
    command.env(
        "EGLANTINE_GPUI_GBA_COLOR_CORRECTION",
        if launch.gba.color_correction { "1" } else { "0" },
    );
    command.env(
        "EGLANTINE_GPUI_GBA_INTERFRAME_BLENDING",
        if launch.gba.interframe_blending { "1" } else { "0" },
    );
    if !launch.gba.cheats.is_empty() {
        command.env("EGLANTINE_GPUI_GBA_CHEATS", launch.gba.cheats.join(";"));
    } else {
        command.env_remove("EGLANTINE_GPUI_GBA_CHEATS");
    }
    if launch.handoff {
        command.env("EDEN_CLI_RESTART_HANDOFF", "1");
    }
    if let Some(handoff) = &launch.ble_handoff {
        command.env("EGLANTINE_SWITCH2_BLE_HANDOFF", handoff);
    } else {
        command.env_remove("EGLANTINE_SWITCH2_BLE_HANDOFF");
    }
    if let Some(embed) = launch.embed {
        command.env("EGLANTINE_GPUI_PARENT_HWND", embed.parent_window.to_string());
        command.env(
            "EGLANTINE_GPUI_VIEWPORT",
            format!(
                "{},{},{},{}",
                embed.viewport.x, embed.viewport.y, embed.viewport.width, embed.viewport.height
            ),
        );
    } else {
        command.env_remove("EGLANTINE_GPUI_PARENT_HWND");
        command.env_remove("EGLANTINE_GPUI_VIEWPORT");
        if launch.fullscreen {
            command.arg("-f");
        }
    }
    if let Some(profile) = launch.user_profile {
        command.arg("-u").arg(profile.to_string());
    }
    if let Some(config) = &launch.config {
        command.arg("-c").arg(config);
    }
    Ok((executable, command))
}

fn build_command_line(id: u64, command: &str, mut extra: serde_json::Value) -> Result<String, String> {
    let obj = extra.as_object_mut().ok_or("Session command payload must be an object")?;
    obj.insert("version".into(), serde_json::json!(PROTOCOL));
    obj.insert("id".into(), serde_json::json!(id));
    obj.insert("command".into(), serde_json::json!(command));
    serde_json::to_string(&extra).map_err(|error| format!("Could not encode {command}: {error}"))
}

fn read_event(reader: &mut impl BufRead) -> Result<Option<WireEvent>, String> {
    let mut frame = Vec::new();
    let size = reader.take(MAX_FRAME + 1).read_until(b'\n', &mut frame)
        .map_err(|error| format!("Could not read game host event: {error}"))?;
    if size == 0 {
        return Ok(None);
    }
    if size as u64 > MAX_FRAME || frame.last() != Some(&b'\n') {
        return Err("Game host sent an incomplete or oversized event".into());
    }
    let envelope: Envelope = serde_json::from_slice(&frame)
        .map_err(|error| format!("Invalid game host event: {error}"))?;
    if envelope.version != PROTOCOL {
        return Err(format!("Game host protocol {} is unsupported", envelope.version));
    }
    Ok(Some(envelope.event))
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn parses_acknowledged_state_and_rejects_bad_frames() {
        let mut frame = &b"{\"version\":1,\"event\":\"reply\",\"id\":17,\"ok\":true,\"state\":\"paused\"}\n"[..];
        assert!(matches!(read_event(&mut frame), Ok(Some(WireEvent::Reply { id: 17, ok: true, state: Some(State::Paused), .. }))));
        assert!(matches!(read_event(&mut frame), Ok(None)));
        assert!(matches!(
            read_event(&mut &b"{\"version\":1,\"event\":\"controller_claimed\"}\n"[..]),
            Ok(Some(WireEvent::ControllerClaimed))
        ));
        assert!(read_event(&mut &b"{\"version\":2,\"event\":\"ready\"}\n"[..]).is_err());
        assert!(read_event(&mut &b"{\"version\":1,\"event\":\"ready\"}"[..]).is_err());
        assert!(read_event(&mut &vec![b' '; MAX_FRAME as usize + 1][..]).is_err());

        let tas_line = &b"{\"version\":1,\"event\":\"tas_status\",\"state\":\"recording\",\"frame\":42,\"total_frames\":42}\n"[..];
        assert!(matches!(
            read_event(&mut &tas_line[..]),
            Ok(Some(WireEvent::TasStatus { state: TasState::Recording, frame: 42, total_frames: 42, last_saved: None }))
        ));
        let tas_saved = &b"{\"version\":1,\"event\":\"tas_status\",\"state\":\"stopped\",\"frame\":0,\"total_frames\":42,\"last_saved\":\"record.txt\"}\n"[..];
        assert!(matches!(
            read_event(&mut &tas_saved[..]),
            Ok(Some(WireEvent::TasStatus { state: TasState::Stopped, frame: 0, total_frames: 42, last_saved: Some(_) }))
        ));
    }

    #[test]
    fn encodes_extended_gba_session_commands() {
        let line = build_command_line(4, "save_state", serde_json::json!({ "slot": 3 })).unwrap();
        let decoded: serde_json::Value = serde_json::from_str(&line).unwrap();
        assert_eq!(decoded["version"], 1);
        assert_eq!(decoded["id"], 4);
        assert_eq!(decoded["command"], "save_state");
        assert_eq!(decoded["slot"], 3);

        let cheats = build_command_line(
            5,
            "set_cheats",
            serde_json::json!({ "codes": ["02000010:BEEF"] }),
        ).unwrap();
        let decoded_cheats: serde_json::Value = serde_json::from_str(&cheats).unwrap();
        assert_eq!(decoded_cheats["command"], "set_cheats");
        assert_eq!(decoded_cheats["codes"][0], "02000010:BEEF");

        let viewport = build_command_line(
            6,
            "set_viewport",
            serde_json::json!({ "x": 0, "y": 48, "width": 1280, "height": 672 }),
        ).unwrap();
        let decoded_viewport: serde_json::Value = serde_json::from_str(&viewport).unwrap();
        assert_eq!(decoded_viewport["command"], "set_viewport");
        assert_eq!(decoded_viewport["x"], 0);
        assert_eq!(decoded_viewport["y"], 48);
        assert_eq!(decoded_viewport["width"], 1280);
        assert_eq!(decoded_viewport["height"], 672);
    }

    #[test]
    fn parses_and_encodes_software_keyboard_protocol() {
        let mut show = r#"{"version":1,"event":"swkbd_show","request_id":3,"header_text":"Name","initial_text":"Églantine","min_length":2,"max_length":16,"password":false,"multiline":false,"disable_cancel":false}
"#.as_bytes();
        match read_event(&mut show).unwrap().unwrap() {
            WireEvent::SwkbdShow { request_id, header_text, initial_text, min_length, max_length, .. } => {
                assert_eq!(request_id, 3);
                assert_eq!(header_text, "Name");
                assert_eq!(initial_text, "Églantine");
                assert_eq!((min_length, max_length), (2, 16));
            }
            other => panic!("unexpected event: {other:?}"),
        }

        let mut check = r#"{"version":1,"event":"swkbd_text_check","request_id":3,"result":"confirm","message":"Use this?"}
"#.as_bytes();
        assert!(matches!(
            read_event(&mut check).unwrap().unwrap(),
            WireEvent::SwkbdTextCheck { request_id: 3, result: SwkbdTextCheckKind::Confirm, message }
            if message == "Use this?"
        ));

        let mut close = r#"{"version":1,"event":"swkbd_close","request_id":3}
"#.as_bytes();
        assert!(matches!(read_event(&mut close).unwrap().unwrap(), WireEvent::SwkbdClose { request_id: 3 }));

        let submit = build_command_line(
            9,
            "swkbd_submit",
            serde_json::json!({ "request_id": 3, "text": "日本語", "confirmed": true }),
        ).unwrap();
        let decoded_submit: serde_json::Value = serde_json::from_str(&submit).unwrap();
        assert_eq!(decoded_submit["command"], "swkbd_submit");
        assert_eq!(decoded_submit["request_id"], 3);
        assert_eq!(decoded_submit["text"], "日本語");
        assert_eq!(decoded_submit["confirmed"], true);

        let cancel = build_command_line(10, "swkbd_cancel", serde_json::json!({ "request_id": 3 })).unwrap();
        let decoded_cancel: serde_json::Value = serde_json::from_str(&cancel).unwrap();
        assert_eq!(decoded_cancel["command"], "swkbd_cancel");
        assert_eq!(decoded_cancel["request_id"], 3);
    }

    #[test]
    fn round_trips_all_canonical_schema_commands_and_events() {
        let schema_path = Path::new(env!("CARGO_MANIFEST_DIR"))
            .join("../../../docs/content/developer/gpui-core-worker-protocol.schema.json");
        let schema_text = std::fs::read_to_string(&schema_path)
            .unwrap_or_else(|err| panic!("failed to read {}: {err}", schema_path.display()));
        let schema: serde_json::Value = serde_json::from_str(&schema_text).unwrap();
        let defs = schema["$defs"].as_object().unwrap();

        let resolve = |ref_str: &str| -> &serde_json::Value {
            let key = ref_str.strip_prefix("#/$defs/").unwrap();
            defs.get(key).unwrap_or_else(|| panic!("missing $defs/{key}"))
        };

        // 1. Validate every command defined in the canonical schema via build_command_line.
        let command_samples: std::collections::BTreeMap<&str, serde_json::Value> = [
            ("pause", serde_json::json!({})),
            ("resume", serde_json::json!({})),
            ("stop", serde_json::json!({})),
            ("reset", serde_json::json!({})),
            ("save_state", serde_json::json!({ "slot": 2 })),
            ("load_state", serde_json::json!({ "slot": 2 })),
            ("set_fast_forward", serde_json::json!({ "enabled": true })),
            ("set_viewport", serde_json::json!({ "x": 16, "y": 32, "width": 1280, "height": 720 })),
            ("rewind_step", serde_json::json!({})),
            (
                "set_video_options",
                serde_json::json!({ "color_correction": true, "interframe_blending": false }),
            ),
            ("set_cheats", serde_json::json!({ "codes": ["02000010:BEEF"] })),
            (
                "swkbd_submit",
                serde_json::json!({ "request_id": 7, "text": "Link", "confirmed": true }),
            ),
            ("swkbd_edit", serde_json::json!({ "request_id": 7, "text": "Lin" })),
            ("swkbd_cancel", serde_json::json!({ "request_id": 7 })),
            ("tas_record_toggle", serde_json::json!({})),
            ("tas_play_toggle", serde_json::json!({})),
            ("tas_reset", serde_json::json!({})),
        ]
        .into_iter()
        .collect();

        let schema_commands = defs["session_command"]["oneOf"].as_array().unwrap();
        assert_eq!(command_samples.len(), schema_commands.len());
        for (idx, entry) in schema_commands.iter().enumerate() {
            let spec = resolve(entry["$ref"].as_str().unwrap());
            let name = spec["properties"]["command"]["const"].as_str().unwrap();
            let extra = command_samples
                .get(name)
                .unwrap_or_else(|| panic!("missing test sample for schema command '{name}'"))
                .clone();
            let encoded = build_command_line((idx + 1) as u64, name, extra).unwrap();
            let decoded: serde_json::Value = serde_json::from_str(&encoded).unwrap();
            let obj = decoded.as_object().unwrap();

            assert_eq!(obj["version"], PROTOCOL);
            assert_eq!(obj["id"], (idx + 1) as u64);
            assert_eq!(obj["command"], name);

            let props = spec["properties"].as_object().unwrap();
            for req in spec["required"].as_array().unwrap() {
                let req_key = req.as_str().unwrap();
                assert!(obj.contains_key(req_key), "command '{name}' missing required key '{req_key}'");
            }
            for key in obj.keys() {
                assert!(props.contains_key(key), "command '{name}' emitted undeclared key '{key}'");
            }
        }
        assert!(build_command_line(1, "pause", serde_json::json!(["not-an-object"])).is_err());

        // 2. Validate every session event defined in the canonical schema via read_event.
        let event_samples: std::collections::BTreeMap<&str, Vec<serde_json::Value>> = [
            ("ready", vec![serde_json::json!({ "version": 1, "event": "ready" })]),
            (
                "state",
                vec![
                    serde_json::json!({ "version": 1, "event": "state", "state": "starting" }),
                    serde_json::json!({ "version": 1, "event": "state", "state": "running" }),
                    serde_json::json!({ "version": 1, "event": "state", "state": "paused" }),
                    serde_json::json!({ "version": 1, "event": "state", "state": "stopping" }),
                    serde_json::json!({ "version": 1, "event": "state", "state": "stopped" }),
                ],
            ),
            (
                "reply",
                vec![
                    // yuzu_cmd & Dolphin success reply
                    serde_json::json!({ "version": 1, "event": "reply", "id": 1, "ok": true, "state": "running" }),
                    // yuzu_cmd error reply (includes state)
                    serde_json::json!({ "version": 1, "event": "reply", "id": 2, "ok": false, "state": "running", "message": "denied" }),
                    // Dolphin error reply (omits state)
                    serde_json::json!({ "version": 1, "event": "reply", "id": 3, "ok": false, "message": "unsupported" }),
                ],
            ),
            (
                "error",
                vec![serde_json::json!({ "version": 1, "event": "error", "message": "boom" })],
            ),
            ("home_requested", vec![serde_json::json!({ "version": 1, "event": "home_requested" })]),
            ("home_released", vec![serde_json::json!({ "version": 1, "event": "home_released" })]),
            (
                "controller_claimed",
                vec![serde_json::json!({ "version": 1, "event": "controller_claimed" })],
            ),
            (
                "tas_status",
                vec![
                    serde_json::json!({ "version": 1, "event": "tas_status", "state": "stopped", "frame": 0, "total_frames": 0 }),
                    serde_json::json!({ "version": 1, "event": "tas_status", "state": "recording", "frame": 12, "total_frames": 12, "last_saved": null }),
                    serde_json::json!({ "version": 1, "event": "tas_status", "state": "running", "frame": 5, "total_frames": 12, "last_saved": "run.txt" }),
                ],
            ),
            (
                "swkbd_show",
                vec![
                    serde_json::json!({ "version": 1, "event": "swkbd_show", "request_id": 1 }),
                    serde_json::json!({
                        "version": 1,
                        "event": "swkbd_show",
                        "request_id": 2,
                        "inline_mode": true,
                        "header_text": "Title",
                        "sub_text": "Sub",
                        "guide_text": "Guide",
                        "ok_text": "OK",
                        "initial_text": "Hi",
                        "min_length": 1,
                        "max_length": 32,
                        "password": true,
                        "multiline": false,
                        "disable_cancel": true
                    }),
                ],
            ),
            (
                "swkbd_text_check",
                vec![
                    serde_json::json!({ "version": 1, "event": "swkbd_text_check", "request_id": 2, "result": "failure", "message": "Too short" }),
                    serde_json::json!({ "version": 1, "event": "swkbd_text_check", "request_id": 2, "result": "confirm" }),
                ],
            ),
            (
                "swkbd_close",
                vec![serde_json::json!({ "version": 1, "event": "swkbd_close", "request_id": 2 })],
            ),
        ]
        .into_iter()
        .collect();

        let schema_events = defs["session_event"]["oneOf"].as_array().unwrap();
        assert_eq!(event_samples.len(), schema_events.len());
        for entry in schema_events {
            let spec = resolve(entry["$ref"].as_str().unwrap());
            let name = spec["properties"]["event"]["const"].as_str().unwrap();
            let props = spec["properties"].as_object().unwrap();
            let samples = event_samples
                .get(name)
                .unwrap_or_else(|| panic!("missing test sample for schema event '{name}'"));
            for sample in samples {
                let obj = sample.as_object().unwrap();
                for req in spec["required"].as_array().unwrap() {
                    let req_key = req.as_str().unwrap();
                    assert!(obj.contains_key(req_key), "event sample '{name}' missing '{req_key}'");
                }
                for key in obj.keys() {
                    assert!(props.contains_key(key), "event sample '{name}' has undeclared key '{key}'");
                }
                let mut wire = serde_json::to_string(sample).unwrap();
                wire.push('\n');
                let parsed = read_event(&mut wire.as_bytes())
                    .unwrap_or_else(|err| panic!("failed parsing event '{name}': {err}"))
                    .unwrap();
                match (name, parsed) {
                    ("ready", WireEvent::Ready)
                    | ("state", WireEvent::State { .. })
                    | ("reply", WireEvent::Reply { .. })
                    | ("error", WireEvent::Error { .. })
                    | ("home_requested", WireEvent::HomeRequested)
                    | ("home_released", WireEvent::HomeReleased)
                    | ("controller_claimed", WireEvent::ControllerClaimed)
                    | ("tas_status", WireEvent::TasStatus { .. })
                    | ("swkbd_show", WireEvent::SwkbdShow { .. })
                    | ("swkbd_text_check", WireEvent::SwkbdTextCheck { .. })
                    | ("swkbd_close", WireEvent::SwkbdClose { .. }) => {}
                    (_, other) => panic!("event '{name}' decoded to unexpected variant {other:?}"),
                }
            }
        }

        // Reject malformed or unknown events/states.
        assert!(read_event(&mut &b"{\"version\":1,\"event\":\"unknown_event\"}\n"[..]).is_err());
        assert!(read_event(&mut &b"{\"version\":1,\"event\":\"state\",\"state\":\"crashed\"}\n"[..]).is_err());
        assert!(read_event(&mut &b"{\"version\":1,\"event\":\"reply\",\"id\":1}\n"[..]).is_err());
    }

    #[test]
    fn routes_confirmed_switch2_and_respects_core_overrides() {
        assert_eq!(
            resolve_core(Some(ConsoleId::Switch2), None, CoreBackend::Auto),
            CoreBackend::Nx2
        );
        assert_eq!(
            resolve_core(None, Some("Switch 2"), CoreBackend::Auto),
            CoreBackend::Nx2
        );
        assert_eq!(
            resolve_core(None, Some("switch-2"), CoreBackend::Auto),
            CoreBackend::Nx2
        );
        assert_eq!(
            resolve_core(Some(ConsoleId::Switch), None, CoreBackend::Auto),
            CoreBackend::Nx1
        );
        assert_eq!(
            resolve_core(Some(ConsoleId::GameBoyAdvance), None, CoreBackend::Auto),
            CoreBackend::Nx1
        );
        assert_eq!(
            resolve_core(None, None, CoreBackend::Auto),
            CoreBackend::Nx1
        );

        assert_eq!(
            resolve_core(Some(ConsoleId::Switch2), Some("Switch 2"), CoreBackend::Nx1),
            CoreBackend::Nx1
        );
        assert_eq!(
            resolve_core(Some(ConsoleId::Switch), None, CoreBackend::Nx2),
            CoreBackend::Nx2
        );
        assert_eq!(
            resolve_core(None, None, CoreBackend::Nx2),
            CoreBackend::Nx2
        );
    }

    #[test]
    fn builds_session_command_for_resolved_core() {
        let current = Path::new("/opt/eglantine/bin")
            .join(format!("eglantine{}", std::env::consts::EXE_SUFFIX));
        let make_launch = |core| Launch {
            game: PathBuf::from("games/demo.nsp"),
            core,
            fullscreen: false,
            config: None,
            home_key: "F10".into(),
            home_button: "guide".into(),
            user_profile: None,
            handoff: false,
            gba: GbaLaunchConfig::default(),
            embed: None,
            ble_handoff: None,
            _override_file: None,
        };

        let (nx2_exe, nx2_cmd) =
            build_command(&make_launch(GameplayCore::BuiltIn(CoreBackend::Nx2)), Some(&current)).unwrap();
        assert_eq!(nx2_exe, current);
        assert_eq!(nx2_cmd.get_program(), current.as_os_str());
        let args: Vec<_> = nx2_cmd
            .get_args()
            .map(|arg| arg.to_string_lossy().into_owned())
            .collect();
        assert_eq!(args, vec!["--core-worker", "nx2", "--gpui-session", "-g", "games/demo.nsp"]);

        let (nx1_exe, nx1_cmd) =
            build_command(&make_launch(GameplayCore::BuiltIn(CoreBackend::Nx1)), Some(&current)).unwrap();
        assert_eq!(nx1_exe, current);
        assert_eq!(nx1_cmd.get_program(), current.as_os_str());
        let nx1_args: Vec<_> = nx1_cmd
            .get_args()
            .map(|arg| arg.to_string_lossy().into_owned())
            .collect();
        assert_eq!(nx1_args, vec!["--core-worker", "nx1", "--gpui-session", "-g", "games/demo.nsp"]);

        assert!(nx1_cmd.get_envs().any(|(name, value)| name == LIBRETRO_ENV && value.is_none()));
        let (dolphin_exe, dolphin_cmd) =
            build_command(&make_launch(GameplayCore::Dolphin), Some(&current)).unwrap();
        assert_eq!(dolphin_exe, current);
        let dolphin_args: Vec<_> = dolphin_cmd
            .get_args()
            .map(|arg| arg.to_string_lossy().into_owned())
            .collect();
        assert_eq!(dolphin_args, vec!["--core-worker", "dolphin", "--gpui-session", "-g", "games/demo.nsp"]);
        assert!(dolphin_cmd.get_envs().any(|(name, value)| name == LIBRETRO_ENV && value.is_none()));

        let (cemu_exe, cemu_cmd) =
            build_command(&make_launch(GameplayCore::Cemu), Some(&current)).unwrap();
        assert_eq!(cemu_exe, current);
        let cemu_args: Vec<_> = cemu_cmd
            .get_args()
            .map(|arg| arg.to_string_lossy().into_owned())
            .collect();
        assert_eq!(cemu_args, vec!["--core-worker", "nx1", "--gpui-session", "-g", "games/demo.nsp"]);
        assert!(cemu_cmd.get_envs().any(|(name, value)| {
            name == LIBRETRO_ENV && value == Some(std::ffi::OsStr::new("cemu"))
        }));
    }
}
