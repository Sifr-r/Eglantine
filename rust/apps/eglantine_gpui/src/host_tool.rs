// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

use crate::emulator_config::CoreBackend;
use serde::Deserialize;
use std::ffi::OsStr;
use std::io::{BufRead, BufReader, Read};
use std::path::{Path, PathBuf};
use std::process::{Command, Stdio};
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
struct Envelope {
    version: u32,
    #[serde(flatten)]
    event: Event,
}

pub fn executable_name_for_core(core: CoreBackend) -> String {
    let stem = match core {
        CoreBackend::Nx2 => "eden-nx2",
        CoreBackend::Auto | CoreBackend::Nx1 => "eden-cli",
    };
    format!("{stem}{}", std::env::consts::EXE_SUFFIX)
}

pub fn executable_for_core_from(current_exe: &Path, core: CoreBackend) -> PathBuf {
    current_exe.with_file_name(executable_name_for_core(core))
}

pub fn executable_for_core(core: CoreBackend) -> Result<PathBuf, String> {
    std::env::current_exe()
        .map_err(|error| error.to_string())
        .map(|current| executable_for_core_from(&current, core))
}

pub fn executable_name_for_dolphin() -> String {
    format!("eden-dolphin{}", std::env::consts::EXE_SUFFIX)
}

pub fn executable_for_dolphin_from(current_exe: &Path) -> PathBuf {
    current_exe.with_file_name(executable_name_for_dolphin())
}

pub fn executable_for_dolphin() -> Result<PathBuf, String> {
    std::env::current_exe()
        .map_err(|error| error.to_string())
        .map(|current| executable_for_dolphin_from(&current))
}

pub(crate) fn executable() -> Result<PathBuf, String> {
    executable_for_core(CoreBackend::Nx1)
}

pub(crate) fn run(args: &[&OsStr], timeout: Duration, mut event: impl FnMut(Event) -> Result<(), String>) -> Result<(), String> {
    let executable = executable()?;
    let mut child = Command::new(&executable).args(args).stdin(Stdio::piped())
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
    let mut frame = Vec::new();
    let size = reader.take(MAX_FRAME + 1).read_until(b'\n', &mut frame)
        .map_err(|error| format!("Could not read emulator tool event: {error}"))?;
    if size == 0 {
        return Ok(None);
    }
    if size as u64 > MAX_FRAME || frame.last() != Some(&b'\n') {
        return Err("The emulator tool sent an incomplete or oversized event".into());
    }
    let parsed: Envelope = serde_json::from_slice(&frame)
        .map_err(|error| format!("Invalid emulator tool event: {error}"))?;
    if parsed.version != 1 {
        return Err(format!("The emulator tool protocol version {} is unsupported", parsed.version));
    }
    Ok(Some(parsed.event))
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn executable_for_core_resolves_sibling_binaries_with_exe_suffix() {
        let current = Path::new("/opt/eglantine/bin")
            .join(format!("eglantine{}", std::env::consts::EXE_SUFFIX));
        let nx1 = executable_for_core_from(&current, CoreBackend::Nx1);
        let auto = executable_for_core_from(&current, CoreBackend::Auto);
        let nx2 = executable_for_core_from(&current, CoreBackend::Nx2);

        assert_eq!(nx1.parent(), current.parent());
        assert_eq!(nx2.parent(), current.parent());
        assert_eq!(
            nx1.file_name().unwrap().to_string_lossy(),
            format!("eden-cli{}", std::env::consts::EXE_SUFFIX)
        );
        assert_eq!(auto, nx1);
        assert_eq!(
            nx2.file_name().unwrap().to_string_lossy(),
            format!("eden-nx2{}", std::env::consts::EXE_SUFFIX)
        );

        let live_nx1 = executable_for_core(CoreBackend::Nx1).unwrap();
        let live_nx2 = executable_for_core(CoreBackend::Nx2).unwrap();
        assert_eq!(live_nx1.parent(), live_nx2.parent());
        assert_eq!(
            live_nx1.file_name().unwrap().to_string_lossy(),
            format!("eden-cli{}", std::env::consts::EXE_SUFFIX)
        );
        assert_eq!(
            live_nx2.file_name().unwrap().to_string_lossy(),
            format!("eden-nx2{}", std::env::consts::EXE_SUFFIX)
        );

        let dolphin = executable_for_dolphin_from(&current);
        assert_eq!(dolphin.parent(), current.parent());
        assert_eq!(
            dolphin.file_name().unwrap().to_string_lossy(),
            format!("eden-dolphin{}", std::env::consts::EXE_SUFFIX)
        );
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
