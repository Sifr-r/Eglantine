// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

use crate::core_worker::{CoreWorker, WORKER_FLAG};
use crate::emulator_config::CoreBackend;
use serde::{Deserialize, de::DeserializeOwned};
use std::ffi::OsStr;
use std::io::{BufRead, BufReader, Read};
use std::path::{Path, PathBuf};
use std::process::{Child, ChildStdin, Command, Stdio};
use std::sync::mpsc;
use std::thread;
use std::time::{Duration, Instant};

const MAX_FRAME: u64 = 600 * 1024;

#[derive(Deserialize)]
pub(crate) struct GameEvent {
    pub path: PathBuf,
    pub title: String,
    #[serde(default)]
    pub format: Option<String>,
    pub program_id: Option<String>,
    pub icon_hex: Option<String>,
    #[serde(alias = "console")]
    pub system: Option<String>,
    #[serde(default)]
    pub publisher: Option<String>,
    #[serde(default, rename = "game_version")]
    pub version: Option<String>,
    #[serde(default)]
    pub region: Option<String>,
    #[serde(default)]
    pub product_code: Option<String>,
    #[serde(default)]
    pub internal_title: Option<String>,
    #[serde(default)]
    pub hardware: Option<String>,
    #[serde(default)]
    pub file_size: Option<u64>,
    #[serde(default)]
    pub languages: Vec<String>,
}

#[derive(Deserialize)]
#[serde(tag = "event", rename_all = "snake_case")]
pub(crate) enum Event {
    Ready,
    Error { message: String },
    Game(Box<GameEvent>),
    LibraryDone { scan_errors: usize },
    ContentDone,
}

#[derive(Deserialize)]
struct Envelope<T> {
    version: u32,
    #[serde(flatten)]
    event: T,
}

pub fn read_protocol_frame<T: DeserializeOwned>(
    reader: &mut impl BufRead,
    max_frame: u64,
    expected_version: u32,
    label: &str,
) -> Result<Option<T>, String> {
    let mut frame = Vec::new();
    let size = reader
        .take(max_frame + 1)
        .read_until(b'\n', &mut frame)
        .map_err(|error| format!("Could not read {label} event: {error}"))?;
    if size == 0 {
        return Ok(None);
    }
    if size as u64 > max_frame || frame.last() != Some(&b'\n') {
        return Err(format!("{label} sent an incomplete or oversized event"));
    }
    let parsed: Envelope<T> = serde_json::from_slice(&frame)
        .map_err(|error| format!("Invalid {label} event: {error}"))?;
    if parsed.version != expected_version {
        return Err(format!("{label} protocol version {} is unsupported", parsed.version));
    }
    Ok(Some(parsed.event))
}

pub fn stop_child(
    child: &mut Child,
    stdin: Option<ChildStdin>,
    timeout: Duration,
    poll_interval: Duration,
) {
    drop(stdin);
    let deadline = Instant::now() + timeout;
    while Instant::now() < deadline {
        match child.try_wait() {
            Ok(Some(_)) => return,
            Ok(None) => thread::sleep(poll_interval),
            Err(_) => break,
        }
    }
    let _ = child.kill();
    let _ = child.wait();
}

pub fn worker_for_core(core: CoreBackend) -> CoreWorker {
    match core {
        CoreBackend::Nx2 => CoreWorker::Nx2,
        CoreBackend::Auto | CoreBackend::Nx1 => CoreWorker::Nx1,
    }
}

pub fn worker_command_from(current_exe: &Path, worker: CoreWorker) -> (PathBuf, Command) {
    let mut command = Command::new(current_exe);
    command.arg(WORKER_FLAG).arg(worker.as_str());
    (current_exe.to_path_buf(), command)
}

pub fn worker_command(worker: CoreWorker) -> Result<(PathBuf, Command), String> {
    std::env::current_exe()
        .map_err(|error| error.to_string())
        .map(|current| worker_command_from(&current, worker))
}

pub(crate) fn run(args: &[&OsStr], timeout: Duration, mut event: impl FnMut(Event) -> Result<(), String>) -> Result<(), String> {
    let (executable, mut command) = worker_command(CoreWorker::Nx1)?;
    let mut child = command.args(args).stdin(Stdio::piped())
        .stdout(Stdio::piped()).stderr(Stdio::null()).spawn()
        .map_err(|error| format!("Could not start {}: {error}", executable.display()))?;
    let stdout = child.stdout.take().expect("piped host stdout");
    let (sender, receiver) = mpsc::sync_channel(2);
    thread::spawn(move || {
        let mut reader = BufReader::new(stdout);
        loop {
            match read_event(&mut reader) {
                Ok(Some(envelope)) => {
                    if sender.send(Ok(envelope)).is_err() {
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
    let deadline = Instant::now() + timeout;
    let result = (|| {
        loop {
            match receiver.recv_timeout(deadline.saturating_duration_since(Instant::now())) {
                Ok(Ok(Event::Error { message })) => return Err(message),
                Ok(Ok(update)) => event(update)?,
                Ok(Err(error)) => return Err(error),
                Err(mpsc::RecvTimeoutError::Timeout) => return Err("The emulator tool timed out".into()),
                Err(mpsc::RecvTimeoutError::Disconnected) => break,
            }
        }
        loop {
            if let Some(status) = child.try_wait().map_err(|error| error.to_string())? {
                return if status.success() { Ok(()) } else { Err(format!("The emulator tool exited with {status}")) };
            }
            if Instant::now() >= deadline {
                return Err("The emulator tool timed out during shutdown".into());
            }
            thread::sleep(Duration::from_millis(10));
        }
    })();
    if result.is_err() {
        drop(child.stdin.take());
        let _ = child.kill();
        let _ = child.wait();
    }
    result
}

fn read_event(reader: &mut impl BufRead) -> Result<Option<Event>, String> {
    read_protocol_frame(reader, MAX_FRAME, 1, "emulator tool")
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn worker_command_targets_current_exe_with_core_worker_flag() {
        let current = Path::new("/opt/eglantine/bin")
            .join(format!("eglantine{}", std::env::consts::EXE_SUFFIX));

        for (worker, expected_core) in [
            (worker_for_core(CoreBackend::Nx1), "nx1"),
            (worker_for_core(CoreBackend::Auto), "nx1"),
            (worker_for_core(CoreBackend::Nx2), "nx2"),
            (CoreWorker::Dolphin, "dolphin"),
        ] {
            let (exe, cmd) = worker_command_from(&current, worker);
            assert_eq!(exe, current);
            assert_eq!(cmd.get_program(), current.as_os_str());
            let args: Vec<_> = cmd
                .get_args()
                .map(|arg| arg.to_string_lossy().into_owned())
                .collect();
            assert_eq!(args, vec!["--core-worker", expected_core]);
        }

        let live = worker_command(CoreWorker::Nx1).unwrap();
        assert_eq!(live.0, std::env::current_exe().unwrap());
    }

    #[test]
    fn deserializes_boxed_game_event_from_protocol_frame() {
        let mut cursor = &b"{\"version\":1,\"event\":\"game\",\"path\":\"/games/test.nsp\",\"title\":\"Test Game\",\"program_id\":\"0100000000010000\",\"icon_hex\":null,\"system\":\"switch\",\"languages\":[\"en\"]}\n"[..];
        let event = read_event(&mut cursor).unwrap().unwrap();
        match event {
            Event::Game(game) => {
                assert_eq!(game.path, PathBuf::from("/games/test.nsp"));
                assert_eq!(game.title, "Test Game");
                assert_eq!(game.program_id.as_deref(), Some("0100000000010000"));
                assert_eq!(game.system.as_deref(), Some("switch"));
                assert_eq!(game.languages, vec!["en"]);
            }
            _ => panic!("expected Event::Game"),
        }
    }
}
