// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

use std::{
    fs,
    path::PathBuf,
    time::{Duration, Instant},
};

use eglantine_gpui::{
    content::{self, ContentOperation},
    cover_art,
    emulator_config::EmulatorSetting,
    session::{EmbedTarget, SessionEvent, TasStatus},
    software_keyboard::SoftwareKeyboardState,
};
use gpui::{Context, PathPromptOptions, Window};

use crate::controller::Input;

use super::{Category, Overlay, PauseDestination, Screen, Session, Shell, Target};

#[derive(Clone)]
pub(super) enum Picker {
    Game,
    Folder,
    Content,
    Firmware,
    Bios,
    CoverArt(PathBuf),
}

impl Shell {
    pub(super) fn poll(&mut self, window: &mut Window, cx: &mut Context<Self>) {
        let name = self.controller.name();
        if name != self.controller_name {
            self.controller_name = name;
            cx.notify();
        }
        self.sync_embed_viewport(window);
        if self.ble_handoff_deadline.is_some_and(|deadline| Instant::now() >= deadline) {
            self.ble_handoff_deadline = None;
            self.controller.suspend_native();
        }
        for event in self.client.poll() {
            self.handle_session_event(event, window);
            cx.notify();
        }
        let home_button = self.settings.as_ref().map_or("guide", |config| config.home_button());
        for input in self.controller.poll(home_button) {
            if window.is_window_active() || matches!(input, Input::Home) {
                self.handle_input(input, window, cx);
            }
        }
    }

    fn sync_embed_viewport(&mut self, window: &Window) {
        if self.session == Session::Idle {
            return;
        }
        if self.parent_hwnd.is_none() {
            self.parent_hwnd = crate::embed::current_window_hwnd();
        }
        if let Some(hwnd) = self.parent_hwnd
            && let Some(rect) = crate::embed::viewport_rect(
                hwnd,
                crate::embed::GAME_TOP_BAR_HEIGHT,
                window.scale_factor(),
            )
        {
            self.client.sync_viewport(rect);
        }
    }

    fn handle_session_event(&mut self, event: SessionEvent, window: &mut Window) {
        match event {
            SessionEvent::Running => self.on_session_running(),
            SessionEvent::Paused => self.on_session_paused(window),
            SessionEvent::HomeRequested => {
                self.home_released = false;
                self.request_pause();
            }
            SessionEvent::HomeReleased => self.home_released = true,
            SessionEvent::ControllerClaimed => {
                self.ble_handoff_deadline = None;
                self.controller.suspend_native();
            }
            SessionEvent::Stopped => self.on_session_stopped(window),
            SessionEvent::SoftwareKeyboardShow(request) => {
                self.close_settings_menu();
                self.swkbd = Some(SoftwareKeyboardState::from_request(request));
                self.overlay = Overlay::SoftwareKeyboard;
                self.target = Target::SwkbdSubmit;
                window.activate_window();
                window.focus(&self.focus);
            }
            SessionEvent::SoftwareKeyboardTextCheck { request_id, result, message } => {
                if let Some(swkbd) = &mut self.swkbd
                    && swkbd.apply_text_check(request_id, result, message)
                {
                    self.target = Target::SwkbdSubmit;
                    window.activate_window();
                    window.focus(&self.focus);
                }
            }
            SessionEvent::SoftwareKeyboardClose { request_id } => {
                if self.swkbd.as_ref().is_some_and(|swkbd| swkbd.request_id == request_id) {
                    self.swkbd = None;
                    if self.overlay == Overlay::SoftwareKeyboard {
                        self.overlay = Overlay::None;
                    }
                }
            }
            SessionEvent::ActionCompleted => {
                if let Some(action) = self.pending_gba_action.take() {
                    self.commit_gba_action(action);
                }
            }
            SessionEvent::TasStatus(status) => {
                if let Some(path) = &status.last_saved {
                    self.message = Some(format!("Saved TAS ({} frames): {path}", status.total_frames));
                }
                self.tas_status = status;
            }
            SessionEvent::Error(error) => self.on_session_error(error),
        }
    }

    fn on_session_running(&mut self) {
        self.session = Session::Running;
        self.overlay = Overlay::None;
        self.gba_fast_forward = false;
        self.pending_gba_action = None;
        if self.active_ble_handoff.is_some() && self.controller.is_native_active() {
            self.ble_handoff_deadline = Some(Instant::now() + Duration::from_secs(4));
        }
        let selected = self.library_selection_path();
        let Some(path) = self.session_path.clone() else { return };
        let Some(library) = &mut self.library else { return };
        if let Err(error) = library.note_played(&path) {
            self.message = Some(error);
            return;
        }
        let path_console = self.entries().iter().find(|entry| entry.path == path).map(|entry| entry.console);
        let preferred = if self.console.is_none() || path_console == Some(self.console) {
            Some(path.as_path())
        } else {
            selected.as_deref()
        };
        self.rebuild_library(preferred);
        if self.library_indices.contains(&self.selected) {
            self.return_target = Target::Game(self.selected);
        }
    }

    fn on_session_paused(&mut self, window: &mut Window) {
        self.session = Session::Paused;
        match std::mem::replace(&mut self.pause_destination, PauseDestination::PauseMenu) {
            PauseDestination::PauseMenu => {
                self.overlay = Overlay::Pause;
                self.target = Target::Resume;
            }
            PauseDestination::EmulationSettings => {
                self.open_settings(Category::Emulation);
            }
            PauseDestination::ConfirmStop => {
                self.overlay = Overlay::Confirm(Target::Stop);
                self.target = Target::Back;
            }
        }
        window.activate_window();
        window.focus(&self.focus);
    }

    fn on_session_stopped(&mut self, window: &mut Window) {
        self.close_settings_menu();
        self.session = Session::Idle;
        self.home_released = true;
        self.gba_fast_forward = false;
        self.pending_gba_action = None;
        self.pause_destination = PauseDestination::PauseMenu;
        self.swkbd = None;
        self.tas_status = TasStatus::default();
        self.overlay = Overlay::None;
        self.target = self.return_target;
        self.session_path = None;
        let handoff = self.active_ble_handoff.take();
        self.ble_handoff_deadline = None;
        self.controller.set_native_muted(false);
        self.controller.resume_native_with_handoff(handoff.as_deref());
        self.scroll_to_game(self.selected);
        window.activate_window();
        window.focus(&self.focus);
    }

    fn on_session_error(&mut self, error: String) {
        self.pending_gba_action = None;
        self.pause_destination = PauseDestination::PauseMenu;
        if self.overlay == Overlay::SoftwareKeyboard
            && let Some(swkbd) = &mut self.swkbd
        {
            swkbd.clear_submitting_on_error(error.clone());
        }
        self.message = Some(error);
        if self.session == Session::Starting {
            self.session = Session::Idle;
            let handoff = self.active_ble_handoff.take();
            self.ble_handoff_deadline = None;
            self.controller.set_native_muted(false);
            self.controller.resume_native_with_handoff(handoff.as_deref());
        } else if self.session == Session::Pausing {
            self.session = Session::Running;
        } else if matches!(self.session, Session::Closing | Session::Resuming) {
            self.session = Session::Paused;
            self.overlay = Overlay::Pause;
            self.target = Target::Resume;
        }
    }

    pub(super) fn request_pause(&mut self) {
        if self.session == Session::Running {
            match self.client.pause() {
                Ok(()) => self.session = Session::Pausing,
                Err(error) => {
                    self.home_released = true;
                    self.message = Some(error);
                }
            }
        }
    }

    pub(super) fn pick(&mut self, picker: Picker, window: &Window, cx: &Context<Self>) {
        let folder = matches!(picker, Picker::Folder | Picker::Firmware);
        if self.content_busy && matches!(picker, Picker::Content | Picker::Firmware) {
            return;
        }
        if self.cover_art_busy && matches!(picker, Picker::CoverArt(_)) {
            return;
        }
        let prompt = match picker {
            Picker::Game => "Open game",
            Picker::Folder => "Add game folder",
            Picker::Content => "Choose content to install",
            Picker::Firmware => "Choose a firmware folder",
            Picker::Bios => "Choose GBA BIOS (16 KiB)",
            Picker::CoverArt(_) => "Choose cover art image",
        };
        let reply = cx.prompt_for_paths(PathPromptOptions {
            files: !folder,
            directories: folder,
            multiple: false,
            prompt: Some(prompt.into()),
        });
        cx.spawn_in(window, async move |entity, cx| {
            let result = reply.await;
            let _ = cx.update(|window, cx| entity.update(cx, |shell, cx| {
                window.focus(&shell.focus);
                match result {
                    Ok(Ok(Some(paths))) => {
                        if let Some(path) = paths.into_iter().next() {
                            match picker {
                                Picker::Folder => {
                                    if let Some(library) = &mut shell.library {
                                        match library.add_folder(path) {
                                            Ok(()) => shell.refresh_metadata(false, window, cx),
                                            Err(error) => shell.message = Some(error),
                                        }
                                    }
                                }
                                Picker::Game => {
                                    shell.overlay = Overlay::None;
                                    shell.launch(path, window);
                                }
                                Picker::Content => shell.run_content(ContentOperation::InstallContent, Some(path), window, cx),
                                Picker::Firmware => shell.run_content(ContentOperation::InstallFirmware, Some(path), window, cx),
                                Picker::Bios => {
                                    shell.gba_bios_path = Some(path.to_string_lossy().into_owned());
                                    shell.message = Some("Selected custom GBA BIOS.".into());
                                }
                                Picker::CoverArt(game_path) => {
                                    shell.apply_local_cover_file(game_path, path, window, cx);
                                }
                            }
                        }
                    }
                    Ok(Err(error)) => shell.message = Some(error.to_string()),
                    _ => {},
                }
                cx.notify();
            }));
        }).detach();
    }

    fn apply_local_cover_file(
        &mut self,
        game_path: PathBuf,
        image_path: PathBuf,
        window: &Window,
        cx: &mut Context<Self>,
    ) {
        if self.cover_art_busy {
            return;
        }
        let Some(library) = &self.library else { return };
        let cache_dir = library.cache_dir();
        self.cover_art_busy = true;
        self.message = Some("Updating cover art…".into());
        cx.notify();
        let game_for_task = game_path.clone();
        let task = cx.background_executor().spawn(async move {
            let bytes = fs::read(&image_path)
                .map_err(|error| format!("Could not read {}: {error}", image_path.display()))?;
            cover_art::validate_and_cache_cover(&cache_dir, &game_for_task, &bytes)
        });
        cx.spawn_in(window, async move |entity, cx| {
            let result = task.await;
            let _ = cx.update(|_, cx| entity.update(cx, |shell, cx| {
                shell.cover_art_busy = false;
                match result {
                    Ok(cover_path) => {
                        if let Some(library) = &mut shell.library {
                            match library.set_custom_cover(&game_path, cover_path) {
                                Ok(()) => {
                                    shell.finish_cover_art_update();
                                    shell.message = Some("Cover art updated.".into());
                                }
                                Err(error) => shell.message = Some(error),
                            }
                        }
                    }
                    Err(error) => shell.message = Some(error),
                }
                cx.notify();
            }));
        }).detach();
    }

    pub(super) fn pull_selected_cover(&mut self, window: &Window, cx: &mut Context<Self>) {
        if self.cover_art_busy {
            return;
        }
        let Some(index) = self.selected_cover_art_index() else {
            self.message = Some("All games already have cover art.".into());
            return;
        };
        let Some(library) = &self.library else { return };
        let Some(entry) = self.entries().get(index) else { return };
        let cache_dir = library.cache_dir();
        let game_path = entry.path.clone();
        let console = entry.console;
        let program_id = entry.program_id.clone();
        let query = if self.cover_art_query.trim().is_empty() {
            entry.title.clone()
        } else {
            self.cover_art_query.trim().to_owned()
        };
        self.cover_art_busy = true;
        self.message = Some("Pulling cover art…".into());
        cx.notify();
        let game_for_task = game_path.clone();
        let task = cx.background_executor().spawn(async move {
            cover_art::pull_online_cover(
                &cache_dir,
                &game_for_task,
                &query,
                console,
                program_id.as_deref(),
            )
        });
        cx.spawn_in(window, async move |entity, cx| {
            let result = task.await;
            let _ = cx.update(|_, cx| entity.update(cx, |shell, cx| {
                shell.cover_art_busy = false;
                match result {
                    Ok(cover_path) => {
                        if let Some(library) = &mut shell.library {
                            match library.set_custom_cover(&game_path, cover_path) {
                                Ok(()) => {
                                    shell.finish_cover_art_update();
                                    shell.message = Some("Cover art pulled.".into());
                                }
                                Err(error) => shell.message = Some(error),
                            }
                        }
                    }
                    Err(error) => shell.message = Some(error),
                }
                cx.notify();
            }));
        }).detach();
    }

    pub(super) fn pull_all_missing_covers(&mut self, window: &Window, cx: &mut Context<Self>) {
        if self.cover_art_busy {
            return;
        }
        let missing = self.missing_cover_indices();
        if missing.is_empty() {
            self.message = Some("All games already have cover art.".into());
            return;
        }
        let Some(library) = &self.library else { return };
        let cache_dir = library.cache_dir();
        let items: Vec<_> = missing
            .into_iter()
            .filter_map(|index| self.entries().get(index))
            .map(|entry| {
                (
                    entry.path.clone(),
                    entry.title.clone(),
                    entry.console,
                    entry.program_id.clone(),
                )
            })
            .collect();
        let total = items.len();
        self.cover_art_busy = true;
        self.message = Some(format!("Pulling cover art for {total} titles…"));
        cx.notify();
        let task = cx.background_executor().spawn(async move {
            let mut updated = Vec::new();
            let mut fatal_error = None;
            for (path, title, console, program_id) in items {
                match cover_art::pull_online_cover(
                    &cache_dir,
                    &path,
                    &title,
                    console,
                    program_id.as_deref(),
                ) {
                    Ok(cover) => updated.push((path, cover)),
                    Err(error) if error.starts_with("Could not run curl") => {
                        fatal_error = Some(error);
                        break;
                    }
                    Err(_) => {}
                }
            }
            (updated, fatal_error)
        });
        cx.spawn_in(window, async move |entity, cx| {
            let (updated, fatal_error) = task.await;
            let _ = cx.update(|_, cx| entity.update(cx, |shell, cx| {
                shell.cover_art_busy = false;
                let mut applied = 0usize;
                let mut save_error = None;
                if let Some(library) = &mut shell.library {
                    for (path, cover) in updated {
                        match library.set_custom_cover(&path, cover) {
                            Ok(()) => applied += 1,
                            Err(error) => {
                                save_error = Some(error);
                                break;
                            }
                        }
                    }
                }
                shell.finish_cover_art_update();
                shell.message = Some(if let Some(error) = save_error.or(fatal_error) {
                    error
                } else {
                    format!("Updated {applied} of {total} missing covers.")
                });
                cx.notify();
            }));
        }).detach();
    }

    fn finish_cover_art_update(&mut self) {
        if let Some(next) = self.selected_cover_art_index() {
            if self.cover_art_game.as_ref() != Some(&self.entries()[next].path) {
                self.select_cover_art_game(next);
            }
        } else {
            self.cover_art_game = None;
            self.cover_art_query.clear();
            self.editing_cover_query = false;
            if self.return_target == Target::CoverArt {
                self.return_target = Target::Fullscreen;
            }
            if self.overlay == Overlay::CoverArt {
                self.target = Target::Back;
            }
        }
    }

    pub(super) fn refresh_metadata(&mut self, force_refresh: bool, window: &Window, cx: &mut Context<Self>) {
        let Some(library) = &self.library else { return };
        self.metadata_request += 1;
        let generation = self.metadata_request;
        self.metadata_busy = true;
        cx.notify();
        let scan = library.metadata_request(self.auto_extract_metadata, force_refresh);
        let task = cx.background_executor().spawn(async move { scan.read() });
        cx.spawn_in(window, async move |entity, cx| {
            let mut scan = task.await;
            let complete = scan.is_complete();
            let warning = scan.warning.take();
            let _ = cx.update(|_, cx| entity.update(cx, |shell, cx| {
                if shell.metadata_request != generation {
                    return;
                }
                shell.metadata_busy = false;
                let selected = shell.library_selection_path();
                let focused = matches!(shell.target, Target::Game(_));
                if let Some(library) = &mut shell.library {
                    library.apply_metadata(scan);
                }
                shell.rebuild_library(selected.as_deref());
                let retained = selected.as_ref().is_some_and(|path| shell.entries().get(shell.selected)
                    .is_some_and(|entry| &entry.path == path));
                if retained || complete {
                    shell.pending_library_selection = None;
                }
                if matches!(shell.return_target, Target::Game(_)) {
                    shell.return_target = if shell.library_indices.is_empty() {
                        Target::AddFolder
                    } else {
                        Target::Game(shell.selected)
                    };
                }
                if focused || shell.target == Target::AddFolder && !shell.library_indices.is_empty() && shell.screen == Screen::Home {
                    shell.target = if shell.library_indices.is_empty() { Target::AddFolder } else { Target::Game(shell.selected) };
                    shell.scroll_to_game(shell.selected);
                } else if retained && shell.target == Target::AddFolder && shell.screen == Screen::Library {
                    shell.target = Target::Game(shell.selected);
                    shell.scroll_to_game(shell.selected);
                }
                if let Some(warning) = warning {
                    shell.message = Some(warning);
                } else if force_refresh {
                    shell.message = Some("Metadata updated.".into());
                }
                cx.notify();
            }));
        }).detach();
    }

    pub(super) fn run_content(&mut self, operation: ContentOperation, path: Option<PathBuf>, window: &Window, cx: &Context<Self>) {
        if self.content_busy || self.session != Session::Idle {
            return;
        }
        self.content_busy = true;
        self.message = Some("Working on installed content…".into());
        let task = cx.background_executor().spawn(async move { content::run(operation, path.as_deref()) });
        cx.spawn_in(window, async move |entity, cx| {
            let result = task.await;
            let _ = cx.update(|_, cx| entity.update(cx, |shell, cx| {
                shell.content_busy = false;
                shell.message = Some(match result {
                    Ok(()) => "Content operation completed.".into(),
                    Err(error) => error,
                });
                cx.notify();
            }));
        }).detach();
    }

    pub(super) fn launch(&mut self, path: PathBuf, window: &mut Window) {
        if self.session != Session::Idle || self.content_busy {
            return;
        }
        if self.parent_hwnd.is_none() {
            self.parent_hwnd = crate::embed::current_window_hwnd();
        }
        let canonical = path.canonicalize().ok();
        let entry = self.entries().iter().find(|entry| {
            entry.path == path || canonical.as_ref().is_some_and(|canon| entry.path == *canon)
        });
        let launch_path = entry.map_or(path, |entry| entry.path.clone());
        let console = entry
            .map(|entry| entry.console)
            .unwrap_or_else(|| self.library.as_ref().and_then(|lib| lib.cached_console(&launch_path)));
        let want_fullscreen = self.settings.as_ref().is_some_and(|config| {
            config
                .game_value(&launch_path, EmulatorSetting::GameDisplay)
                .ok()
                .flatten()
                .map_or_else(|| config.game_fullscreen(), |value| value == "Fullscreen")
        });
        if self.parent_hwnd.is_some() && want_fullscreen && !window.is_fullscreen() {
            window.toggle_fullscreen();
        }
        let embed = self.parent_hwnd.and_then(|hwnd| {
            crate::embed::viewport_rect(
                hwnd,
                crate::embed::GAME_TOP_BAR_HEIGHT,
                window.scale_factor(),
            )
            .map(|viewport| EmbedTarget { parent_window: hwnd, viewport })
        });
        let gba = self.gba_launch_config();
        let ble_handoff = self.controller.ble_handoff();
        if ble_handoff.is_some() {
            self.controller.set_native_muted(true);
            self.client.set_next_ble_handoff(ble_handoff.clone());
        } else {
            self.controller.suspend_native();
            self.client.set_next_ble_handoff(None);
        }
        let result = match &self.settings {
            Some(config) => self.client.launch_game_for_console(
                &launch_path,
                config,
                console,
                self.user_profile_override,
                gba,
                embed,
            ),
            None => self.client.launch_with_embed_for_console(
                &launch_path,
                console,
                false,
                None,
                gba,
                embed,
            ),
        };
        match result {
            Ok(()) => {
                self.return_target = self.target;
                self.session_path = Some(launch_path);
                self.session = Session::Starting;
                self.pause_destination = PauseDestination::PauseMenu;
                self.active_ble_handoff = ble_handoff;
                self.ble_handoff_deadline = None;
            }
            Err(error) => {
                self.active_ble_handoff = None;
                self.ble_handoff_deadline = None;
                self.controller.set_native_muted(false);
                self.controller.resume_native_with_handoff(ble_handoff.as_deref());
                self.message = Some(error);
            }
        }
    }
}
