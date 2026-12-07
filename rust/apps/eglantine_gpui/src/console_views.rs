// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

use std::{ops::Range, time::Duration};

use eglantine_gpui::{
    library::LibraryEntry,
    theme::{ComponentId, ComponentStyle, ThemeComponent},
};
use eglantine_library::{ConsoleFamily, ConsoleId, LibraryLayout};
use gpui::{
    Animation, AnimationExt, AnyElement, Context, Div, FontWeight, Hsla, MouseButton,
    SharedString, Stateful, Window, bounce, div, ease_in_out, linear_color_stop,
    linear_gradient, prelude::*, px, relative, rgb, uniform_list,
};

use super::rounded_image::{inner_radius, rounded_cover_img};
use super::{Shell, Target, column, row};
use crate::shell::Overlay;

pub(crate) fn responsive_columns(
    width: f32,
    breakpoints: &[(f32, usize)],
    fallback: usize,
) -> usize {
    breakpoints
        .iter()
        .find_map(|&(min_width, cols)| (width >= min_width).then_some(cols))
        .unwrap_or(fallback)
}

pub(crate) fn slot_count(game_count: usize, columns: usize, min_rows: usize) -> usize {
    let cols = columns.max(1);
    let min_slots = cols * min_rows;
    game_count.max(min_slots).div_ceil(cols) * cols
}

#[cfg(windows)]
pub(super) const fn shortcut_glyph(component: ComponentId) -> &'static str {
    // Use the platform-supplied Segoe MDL2 icon font for the Windows default theme.
    match component {
        ComponentId::Library => "\u{e8f1}",
        ComponentId::Controllers => "\u{e7fc}",
        ComponentId::SavesMods => "\u{e74e}",
        ComponentId::Content => "\u{e81e}",
        ComponentId::Settings => "\u{e713}",
        ComponentId::Exit => "\u{e8bb}",
    }
}

#[cfg(not(windows))]
pub(super) const fn shortcut_glyph(component: ComponentId) -> &'static str {
    match component {
        ComponentId::Library => "▤",
        ComponentId::Controllers => "◈",
        ComponentId::SavesMods => "▣",
        ComponentId::Content => "◉",
        ComponentId::Settings => "⚙",
        ComponentId::Exit => "⏻",
    }
}

#[cfg(windows)]
#[repr(C)]
struct WindowsSystemTime {
    _year: u16,
    month: u16,
    day_of_week: u16,
    day: u16,
    hour: u16,
    minute: u16,
    _second: u16,
    _milliseconds: u16,
}

#[cfg(windows)]
fn windows_local_time() -> WindowsSystemTime {
    #[link(name = "kernel32")]
    unsafe extern "system" {
        fn GetLocalTime(lp_system_time: *mut WindowsSystemTime);
    }
    let mut st = WindowsSystemTime {
        _year: 0,
        month: 0,
        day_of_week: 0,
        day: 0,
        hour: 0,
        minute: 0,
        _second: 0,
        _milliseconds: 0,
    };
    // SAFETY: `st` is a stack-allocated `WindowsSystemTime` matching Win32 `SYSTEMTIME`.
    unsafe {
        GetLocalTime(&mut st);
    }
    st
}

#[cfg(all(unix, target_pointer_width = "64"))]
#[repr(C)]
struct UnixTm {
    tm_sec: std::ffi::c_int,
    tm_min: std::ffi::c_int,
    tm_hour: std::ffi::c_int,
    tm_mday: std::ffi::c_int,
    tm_mon: std::ffi::c_int,
    tm_year: std::ffi::c_int,
    tm_wday: std::ffi::c_int,
    tm_yday: std::ffi::c_int,
    tm_isdst: std::ffi::c_int,
    tm_gmtoff: std::ffi::c_long,
    tm_zone: *const std::ffi::c_char,
}

#[cfg(all(unix, target_pointer_width = "64"))]
fn unix_local_time() -> Option<UnixTm> {
    use std::time::{SystemTime, UNIX_EPOCH};

    unsafe extern "C" {
        fn localtime_r(timep: *const i64, result: *mut UnixTm) -> *mut UnixTm;
    }

    let secs = SystemTime::now().duration_since(UNIX_EPOCH).ok()?.as_secs();
    let time = i64::try_from(secs).ok()?;
    let mut tm = std::mem::MaybeUninit::<UnixTm>::zeroed();
    // SAFETY: `time` is a valid `time_t` value and `tm` points to an aligned, writable `struct tm`
    // matching the 64-bit Unix ABI (glibc/musl/macOS). `localtime_r` returns null on failure.
    let ptr = unsafe { localtime_r(&time, tm.as_mut_ptr()) };
    if ptr.is_null() {
        return None;
    }
    // SAFETY: `localtime_r` returned non-null, having initialized all fields of `tm`.
    Some(unsafe { tm.assume_init() })
}

pub(super) fn local_time_label() -> String {
    #[cfg(windows)]
    {
        let st = windows_local_time();
        let period = if st.hour >= 12 { "PM" } else { "AM" };
        let hour12 = match st.hour % 12 {
            0 => 12,
            h => h,
        };
        format!("{hour12}:{:02} {period}", st.minute)
    }
    #[cfg(not(windows))]
    {
        #[cfg(all(unix, target_pointer_width = "64"))]
        if let Some(tm) = unix_local_time() {
            let hour = tm.tm_hour.clamp(0, 23);
            let minute = tm.tm_min.clamp(0, 59);
            let period = if hour >= 12 { "PM" } else { "AM" };
            let hour12 = match hour % 12 {
                0 => 12,
                h => h,
            };
            return format!("{hour12}:{minute:02} {period}");
        }
        use std::time::{SystemTime, UNIX_EPOCH};
        let secs = SystemTime::now()
            .duration_since(UNIX_EPOCH)
            .map_or(0, |d| d.as_secs());
        let mins = (secs / 60) % (24 * 60);
        let hour = mins / 60;
        let minute = mins % 60;
        let period = if hour >= 12 { "PM" } else { "AM" };
        let hour12 = match hour % 12 {
            0 => 12,
            h => h,
        };
        format!("{hour12}:{minute:02} {period}")
    }
}

pub(super) fn local_date_label() -> String {
    #[cfg(windows)]
    {
        let st = windows_local_time();
        let weekday = match st.day_of_week {
            0 => "Sun",
            1 => "Mon",
            2 => "Tue",
            3 => "Wed",
            4 => "Thu",
            5 => "Fri",
            6 => "Sat",
            _ => "",
        };
        format!("{weekday} {}/{}", st.month, st.day)
    }
    #[cfg(not(windows))]
    {
        #[cfg(all(unix, target_pointer_width = "64"))]
        if let Some(tm) = unix_local_time() {
            let weekday = match tm.tm_wday {
                0 => "Sun",
                1 => "Mon",
                2 => "Tue",
                3 => "Wed",
                4 => "Thu",
                5 => "Fri",
                6 => "Sat",
                _ => "",
            };
            return format!("{weekday} {}/{}", tm.tm_mon + 1, tm.tm_mday);
        }
        use std::time::{SystemTime, UNIX_EPOCH};
        let days = SystemTime::now()
            .duration_since(UNIX_EPOCH)
            .map_or(0, |d| d.as_secs() / 86_400);
        let weekday = match (days + 4) % 7 {
            0 => "Sun",
            1 => "Mon",
            2 => "Tue",
            3 => "Wed",
            4 => "Thu",
            5 => "Fri",
            _ => "Sat",
        };
        let z = days as i64 + 719_468;
        let _era = z.div_euclid(146_097);
        let doe = z.rem_euclid(146_097);
        let yoe = (doe - doe / 1460 + doe / 36_524 - doe / 146_096) / 365;
        let doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
        let mp = (5 * doy + 2) / 153;
        let day = doy - (153 * mp + 2) / 5 + 1;
        let month = mp + if mp < 10 { 3 } else { -9 };
        format!("{weekday} {month}/{day}")
    }
}

#[derive(Clone, Copy)]
pub(super) enum ItemClickMode {
    Open,
    Details,
    PlayOnDouble,
}

pub(super) struct CollectionRenderers {
    pub tile: fn(&Shell, usize, usize, &Context<Shell>) -> AnyElement,
    pub empty_slot: fn(&Shell, usize, usize, bool, &Context<Shell>) -> AnyElement,
    pub list_row: fn(&Shell, usize, &Context<Shell>) -> AnyElement,
}

pub(super) struct TileHaloSpec {
    pub columns: usize,
    pub tile_radius: f32,
    pub focus: u32,
    pub active: bool,
    pub motion: u16,
    pub anim_id: (&'static str, usize),
    pub duration_ms: u64,
}

pub(super) struct ToolbarSpec {
    pub search_placeholder: &'static str,
    pub singular_noun: &'static str,
    pub plural_noun: &'static str,
    pub count_bg: gpui::Rgba,
    pub count_bg_alpha: Option<f32>,
    pub count_border: u32,
    pub count_border_alpha: Option<f32>,
    pub count_fg: u32,
    pub include_cover_button: bool,
    pub solid_bg: bool,
    pub bg_opacity: f32,
    pub border_color: Option<(u32, f32)>,
    pub radius: f32,
    pub uniform_pad: bool,
}

pub(super) struct ConsoleDeckSpec {
    pub scope: &'static str,
    pub default_title: &'static str,
    pub play_label: &'static str,
    pub controller_hint: &'static str,
    pub keyboard_hint: &'static str,
    pub prefer_game_summary: bool,
    pub top_line_color: u32,
    pub grad_top: u32,
    pub grad_bottom: u32,
    pub title_color: u32,
    pub sub_color: u32,
    pub message_color: u32,
}

pub(super) struct CollectionSpec {
    pub grid_id: &'static str,
    pub list_id: &'static str,
    pub columns: usize,
    pub min_rows: usize,
    pub list_bg: u32,
    pub list_bg_alpha: Option<f32>,
    pub list_radius: f32,
    pub list_border: u32,
    pub list_border_alpha: Option<f32>,
    pub list_fg: u32,
    pub empty_filtered: &'static str,
    pub empty_unfiltered: &'static str,
    pub preview_scope: &'static str,
    pub preview_height_cap: f32,
    pub touch_well: Option<(u32, u32, u32)>,
}

pub(super) struct ListRowSpec {
    pub id_prefix: &'static str,
    pub index: usize,
    pub min_h: f32,
    pub radius: f32,
    pub bg: u32,
    pub fg: u32,
    pub subtitle_color: u32,
    pub focus: u32,
    pub hover_border: bool,
    pub hover_opacity: f32,
    pub click_mode: ItemClickMode,
}

impl Shell {
    pub(super) fn console_component(&self, part: ThemeComponent) -> ComponentStyle {
        self.appearance.package().theme.component(self.console, part)
    }

    pub(super) fn console_button(&self, target: Target, label: impl Into<SharedString>, part: ThemeComponent,
        active: bool, cx: &Context<Self>) -> Stateful<Div> {
        self.scoped_console_button("main", target, label, part, active, cx)
    }

    pub(super) fn scoped_console_button(
        &self, scope: &'static str, target: Target, label: impl Into<SharedString>, part: ThemeComponent,
        active: bool, cx: &Context<Self>,
    ) -> Stateful<Div> {
        let style = self.console_component(part);
        let button = self.scoped_button(scope, target, label, cx);
        if style == ComponentStyle::default() {
            return button.when(active && self.target != target, |button| {
                button.border_1().border_color(rgb(self.appearance.package().theme.style.focus_end.0))
            });
        }
        button.when_some(style.radius, |button, value| button.rounded(px(f32::from(value))))
            .when_some(style.padding, |button, value| button.p(px(f32::from(value))))
            .when_some(if active { style.selected_background.or(style.background) } else { style.background },
                |button, value| button.bg(rgb(value.0)))
            .when_some(style.foreground, |button, value| button.text_color(rgb(value.0)))
            .when(active || self.target == target, |button| {
                button.border_1().border_color(rgb(style.focus.or(style.foreground)
                    .unwrap_or(self.appearance.package().theme.style.focus_end).0))
            })
    }

    pub(super) fn console_rail(&self, cx: &Context<Self>) -> Div {
        row().items_center().flex_wrap().gap_2()
            .children(self.rail_consoles().into_iter().map(|console| {
                let title = match console {
                    ConsoleId::GameBoy => "GB",
                    ConsoleId::GameBoyColor => "GBC",
                    ConsoleId::GameBoyAdvance => "GBA",
                    ConsoleId::Ds => "DS",
                    ConsoleId::Nintendo3Ds => "3DS",
                    ConsoleId::Switch => "Switch",
                    ConsoleId::Switch2 => "Switch 2",
                    other => other.name(),
                };
                self.console_button(Target::Console(console), title, ThemeComponent::ConsoleTab,
                    self.console == Some(console), cx)
            }))
            .child(self.console_button(Target::Catalog, "All systems", ThemeComponent::ConsoleTab, false, cx))
            .child(self.console_button(Target::EmulationSettings, "Emulation settings", ThemeComponent::Toolbar, false, cx).ml_auto())
            .child(self.console_button(Target::Appearance, "Appearance", ThemeComponent::Toolbar, false, cx))
    }

    pub(super) fn console_library(&self, window: &Window, cx: &Context<Self>) -> Div {
        let console = self.console.expect("console view requires a console");
        let theme = self.appearance.package().theme.style.clone();
        let toolbar = self.console_component(ThemeComponent::Toolbar);
        let layout = self.console_layout().expect("console view requires a layout");
        let grid = layout == LibraryLayout::Grid;
        let columns = self.library_columns();
        let count = self.library_indices.len();
        let viewport_width = f32::from(window.viewport_size().width);
        let wide = viewport_width >= 900.0;
        let preview_ratio = if console == ConsoleId::GameBoy { 0.57 } else { 0.37 };
        let preview_height = (((viewport_width - 48.) * preview_ratio - 28.) / 1.5)
            .min(f32::from(window.viewport_size().height) * 0.55);
        let has_preview = wide && count > 0 && (layout == LibraryLayout::SplitPreview
            || (console == ConsoleId::GameBoy && layout == LibraryLayout::List));
        let label = match self.search.is_empty() {
            true if !self.searching => format!("Search {}", console.name()),
            _ => format!("{}{}", self.search, if self.searching { "▏" } else { "" }),
        };
        let tools = row().flex_wrap().gap_2().items_center()
            .children([(Target::Back, "Home"), (Target::AddFolder, "Add games"),
                (Target::OpenGame, "Open file"), (Target::Refresh, "Rescan")].into_iter().map(|(target, label)|
                self.console_button(target, label, ThemeComponent::Toolbar, false, cx)))
            .child(self.console_button(Target::Search, label, ThemeComponent::Toolbar, self.searching, cx))
            .when(self.has_alphabetical_tools(), |tools| tools.child(self.console_button(Target::SortGames,
                if self.alphabetical { "Title A–Z" } else { "Recently played" }, ThemeComponent::Toolbar, false, cx)))
            .when(self.has_alphabetical_tools() && self.alphabetical && count > 0, |tools| tools.child(
                self.console_button(Target::Alphabet, "A–Z index", ThemeComponent::Toolbar, false, cx)))
            .child(div().child(format!("{count} games")));
        let part = if grid { ThemeComponent::LibraryTile } else { ThemeComponent::LibraryList };
        let collection = self.console_component(part);
        let list = column().flex_1().min_w_0().min_h_0().overflow_hidden()
            .rounded(px(f32::from(collection.radius.unwrap_or(10))))
            .when(!grid, |list| list.bg(rgb(collection.background.unwrap_or(theme.panel).0)))
            .when_some(collection.foreground, |list, value| list.text_color(rgb(value.0)));
        let list = if count == 0 {
            list.child(div().p_4().child(if !self.search.trim().is_empty() {
                "No games match your search."
            } else if console.supported() {
                "Add games or rescan a folder to browse your collection here."
            } else {
                "This console is planned."
            }))
        } else {
            list.child(uniform_list("console-games", count.div_ceil(columns),
                cx.processor(move |shell, range: Range<usize>, _, cx| {
                    range.map(|row_index| {
                        let first = row_index * columns;
                        let end = (first + columns).min(shell.library_indices.len());
                        let indices = shell.library_indices.get(first..end).unwrap_or_default();
                        row().w_full().when(grid, |row| row.gap_3().pb_3()).children(indices.iter().map(|&index| {
                            if grid { shell.console_tile(index, columns, cx).into_any_element() }
                            else { shell.console_game_row(index, cx).into_any_element() }
                        }))
                    }).collect()
                })).flex_1().min_h_0().track_scroll(self.console_scroll.clone()))
        };
        let browse = row().flex_1().min_h_0().gap_4().child(list)
            .when(has_preview, |browse| browse.child(self.console_game_preview("preview", preview_height, cx)
                .w(relative(preview_ratio)).flex_none()));
        column().flex_1().min_h_0().p_6().gap_4()
            .child(self.console_rail(cx))
            .child(div().text_2xl().font_weight(FontWeight::SEMIBOLD).child(console.name()))
            .child(tools.when_some(toolbar.background, |tools, value| tools.bg(rgb(value.0)))
                .when_some(toolbar.foreground, |tools, value| tools.text_color(rgb(value.0))))
            .child(browse)
            .when(count > 0, |view| view.child(row().items_center().gap_3()
                .when(!has_preview && self.can_play_selection(), |actions| actions.child(
                    self.console_button(Target::PlaySelected, "Play", ThemeComponent::Play, false, cx)))
                .child(self.console_button(Target::GameDetails, "Game details", ThemeComponent::Toolbar, false, cx))))
    }

    fn console_game_row(&self, index: usize, cx: &Context<Self>) -> Stateful<Div> {
        let style = self.console_component(ThemeComponent::LibraryList);
        let theme = &self.appearance.package().theme.style;
        let selected = self.selected == index;
        let game = &self.entries()[index];
        let subtitle = game.info.summary_line(game.console);
        let background = if selected { style.selected_background.or(style.background) } else { style.background };
        let thumb_radius = f32::from(style.radius.unwrap_or(4)).min(6.0);
        row().id(("console-row", index)).w_full().gap_3().items_center().px_3()
            .min_h(px(56. + f32::from(style.padding.unwrap_or(0))))
            .border_2().border_color(if selected { rgb(style.focus.unwrap_or(theme.focus_end).0).into() }
                else { gpui::transparent_black() })
            .rounded(px(f32::from(style.radius.unwrap_or(4))))
            .bg(rgb(background.unwrap_or(theme.panel).0))
            .text_color(rgb(style.foreground.unwrap_or(theme.foreground).0))
            .cursor_pointer().hover(|view| view.opacity(0.84))
            .when_some(game.cover.clone(), |row, image| {
                row.child(rounded_cover_img(image, px(thumb_radius)).w(px(76.)).h(px(41.)).flex_none())
            })
            .child(
                column().min_w_0().flex_1()
                    .child(div().truncate().font_weight(FontWeight::SEMIBOLD).child(game.title.clone()))
                    .when_some(subtitle, |col, summary| {
                        col.child(div().text_xs().text_color(rgb(theme.muted.0)).truncate().child(summary))
                    }),
            )
            .on_click(cx.listener(move |shell, event: &gpui::ClickEvent, window, cx| {
                shell.select_game(index, event.click_count() >= 2, false, window, cx);
            }))
            .on_mouse_down(MouseButton::Right, cx.listener(move |shell, _, window, cx| {
                shell.select_game(index, true, false, window, cx);
            }))
    }

    fn console_tile(&self, index: usize, columns: usize, cx: &Context<Self>) -> Stateful<Div> {
        let style = self.console_component(ThemeComponent::LibraryTile);
        let theme = &self.appearance.package().theme.style;
        let game = &self.entries()[index];
        let selected = self.selected == index;
        let background = if selected { style.selected_background.or(style.background) } else { style.background };
        let tile_radius = f32::from(style.radius.unwrap_or(9));
        let tile_padding = f32::from(style.padding.unwrap_or(5));
        let art_radius = console_art_radius(tile_radius, tile_padding);
        let art = div().h(px(104.)).w_full().overflow_hidden().rounded(px(art_radius))
            .bg(rgb(background.unwrap_or(theme.panel).0))
            .when_some(game.cover.clone(), |art, image| art.child(rounded_cover_img(image, px(art_radius)).size_full()));
        column().id(("console-tile", index)).w(relative(1.0 / columns as f32)).min_w_0().gap_2().p(px(tile_padding))
            .rounded(px(tile_radius))
            .border_2().border_color(if selected { rgb(style.focus.unwrap_or(theme.focus_end).0).into() }
                else { gpui::transparent_black() })
            .bg(rgb(background.unwrap_or(theme.panel).0))
            .text_color(rgb(style.foreground.unwrap_or(theme.foreground).0))
            .cursor_pointer().hover(|view| view.opacity(0.84))
            .child(art).child(div().min_w_0().truncate().font_weight(FontWeight::SEMIBOLD).child(game.title.clone()))
            .on_click(cx.listener(move |shell, event: &gpui::ClickEvent, window, cx| {
                shell.select_game(index, event.click_count() >= 2, false, window, cx);
            }))
    }

    pub(super) fn console_game_preview(&self, scope: &'static str, cover_height: f32, cx: &Context<Self>) -> Div {
        let style = self.console_component(ThemeComponent::Preview);
        let theme = &self.appearance.package().theme.style;
        let mut view = column().gap_3().min_h_0().p(px(f32::from(style.padding.unwrap_or(14))))
            .rounded(px(f32::from(style.radius.unwrap_or(10))))
            .bg(rgb(style.background.unwrap_or(theme.panel).0))
            .text_color(rgb(style.foreground.unwrap_or(theme.foreground).0));
        if self.library_indices.contains(&self.selected) && let Some(game) = self.entries().get(self.selected) {
            let subtitle = game.info.summary_line(game.console);
            let details = game.info.detail_rows(game.console, game.program_id.as_deref(), &game.title);
            let placeholder = game.console.map(ConsoleId::name).unwrap_or("No cover art");
            let cover_radius = f32::from(style.radius.unwrap_or(10)).min(8.0);
            let mut cover_box = div().relative().w_full().h(px(cover_height)).flex_none().rounded(px(cover_radius)).overflow_hidden()
                .bg(rgb(style.selected_background.unwrap_or(theme.background).0))
                .flex().items_center().justify_center();
            if let Some(image) = game.cover.clone() {
                cover_box = cover_box.child(rounded_cover_img(image, px(cover_radius)).absolute().size_full().left_0().top_0());
            } else {
                cover_box = cover_box.child(
                    column().items_center().gap_1().px_4()
                        .child(div().text_sm().font_weight(FontWeight::SEMIBOLD).text_color(rgb(theme.muted.0)).child(placeholder))
                        .when_some(game.info.format.clone(), |col, fmt| {
                            col.child(div().text_xs().text_color(rgb(theme.muted.0)).child(fmt))
                        }),
                );
            }
            let refresh_label = if self.metadata_busy { "Refreshing…" } else { "Refresh metadata" };
            let actions = row().flex_wrap().gap_2().items_center()
                .child(if self.can_play_selection() {
                    self.scoped_console_button(scope, Target::PlaySelected, "Play", ThemeComponent::Play, false, cx).into_any_element()
                } else {
                    div().text_sm().text_color(rgb(theme.muted.0)).child("Playback unavailable in this build").into_any_element()
                })
                .child(self.scoped_console_button(scope, Target::RefreshMetadata, refresh_label, ThemeComponent::Toolbar, false, cx));
            view = view.child(cover_box)
                .child(
                    column().gap_1().min_w_0()
                        .child(div().text_xl().font_weight(FontWeight::SEMIBOLD).truncate().child(game.title.clone()))
                        .when_some(subtitle, |col, summary| {
                            col.child(div().text_xs().text_color(rgb(theme.muted.0)).truncate().child(summary))
                        }),
                )
                .when(!details.is_empty(), |view| {
                    view.child(
                        column().id(SharedString::from(format!("preview-details-{scope}"))).gap_1().max_h(px(210.0)).overflow_y_scroll()
                            .children(details.into_iter().map(|(label, value)| {
                                row().justify_between().gap_3().text_xs()
                                    .child(div().flex_none().text_color(rgb(theme.muted.0)).child(label))
                                    .child(div().min_w_0().truncate().child(value))
                            })),
                    )
                })
                .child(actions);
        }
        view
    }

    pub(super) fn console_overlay(&self, window: &Window, cx: &Context<Self>) -> Div {
        match self.overlay {
            Overlay::Consoles => {
                let query = if self.catalog_query.is_empty() && !self.searching { "Search systems…".into() } else {
                    format!("{}{}", self.catalog_query, if self.searching { "▏" } else { "" })
                };
                let systems = self.catalog_results().collect::<Vec<_>>();
                let mut entries = column().id("console-catalog").flex_1().min_h_0().overflow_y_scroll()
                    .track_scroll(&self.view_scroll).gap_2();
                for (family, name) in [(ConsoleFamily::Home, "Home consoles"), (ConsoleFamily::Handheld, "Handheld consoles")] {
                    let group = systems.iter().copied().filter(|console| console.family() == family).collect::<Vec<_>>();
                    if !group.is_empty() {
                        entries = entries.child(div().text_sm().font_weight(FontWeight::SEMIBOLD).child(name));
                        entries = entries.children(group.into_iter().map(|console| {
                            let label = if console.supported() {
                                console.name().to_owned()
                            } else {
                                format!("{} · Planned", console.name())
                            };
                            self.overlay_button(Target::Console(console), label, cx)
                        }));
                    }
                }
                column().flex_1().min_h_0().gap_3().child(div().text_2xl().child("All systems"))
                    .child(self.overlay_button(Target::CatalogSearch, query, cx))
                    .child(self.overlay_button(Target::NativeLibrary, "Combined Switch library", cx))
                    .child(entries).child(self.overlay_button(Target::Back, "Back", cx))
            }
            Overlay::Alphabet => column().gap_3().child(div().text_xl().child("A–Z index"))
                .child(row().flex_wrap().gap_2().children(self.letter_index().into_iter().map(|(letter, _)|
                    self.overlay_button(Target::Letter(letter), letter.to_string(), cx))))
                .child(self.overlay_button(Target::Back, "Back", cx)),
            Overlay::GameDetails => column().gap_3().child(self.console_game_preview(
                "overlay",
                ((f32::from(window.viewport_size().width).min(500.) - 76.) / 1.5)
                    .min(f32::from(window.viewport_size().height) * 0.60), cx))
                .child(self.overlay_button(Target::Back, "Back", cx)),
            _ => unreachable!("console overlays are selected by their own targets"),
        }
    }

    pub(super) fn active_game(&self) -> Option<&LibraryEntry> {
        self.hovered_game
            .filter(|idx| self.library_indices.contains(idx))
            .or_else(|| {
                self.library_indices
                    .contains(&self.selected)
                    .then_some(self.selected)
            })
            .and_then(|idx| self.entries().get(idx))
    }

    pub(super) fn motion_ms(&self) -> u16 {
        if crate::controller::reduced_motion() {
            0
        } else {
            self.appearance.package().theme.style.motion_ms
        }
    }

    pub(super) fn on_game_hover(
        &self,
        index: usize,
        cx: &Context<Self>,
    ) -> impl Fn(&bool, &mut Window, &mut gpui::App) + 'static {
        cx.listener(move |shell, is_hovered: &bool, _, cx| {
            let next = if *is_hovered { Some(index) } else { None };
            if *is_hovered && shell.hovered_game != next {
                shell.hovered_game = next;
                cx.notify();
            } else if !*is_hovered && shell.hovered_game == Some(index) {
                shell.hovered_game = None;
                cx.notify();
            }
        })
    }

    pub(super) fn console_toolbar(
        &self,
        spec: ToolbarSpec,
        mark: Option<Div>,
        cx: &Context<Self>,
    ) -> Div {
        let toolbar_style = self.console_component(ThemeComponent::Toolbar);
        let count = self.library_indices.len();
        let search_label = if self.search.is_empty() && !self.searching {
            spec.search_placeholder.to_owned()
        } else {
            format!("{}{}", self.search, if self.searching { "▏" } else { "" })
        };

        let mut pill = div()
            .ml_auto()
            .px_3()
            .py_1()
            .rounded_full()
            .border_1()
            .text_xs()
            .font_weight(FontWeight::SEMIBOLD)
            .text_color(rgb(spec.count_fg))
            .child(format!(
                "{count} {}",
                if count == 1 { spec.singular_noun } else { spec.plural_noun }
            ));
        pill = match spec.count_bg_alpha {
            Some(alpha) => pill.bg(Hsla::from(spec.count_bg).opacity(alpha)),
            None => pill.bg(spec.count_bg),
        };
        pill = match spec.count_border_alpha {
            Some(alpha) => pill.border_color(Hsla::from(rgb(spec.count_border)).opacity(alpha)),
            None => pill.border_color(rgb(spec.count_border)),
        };

        let mut tools = row()
            .flex_wrap()
            .gap_2()
            .items_center()
            .when_some(mark, |tools, m| tools.child(m))
            .children(
                [
                    (Target::Back, "Home"),
                    (Target::AddFolder, "Add games"),
                    (Target::OpenGame, "Open file"),
                    (Target::Refresh, "Rescan"),
                ]
                .into_iter()
                .map(|(target, label)| {
                    self.console_button(target, label, ThemeComponent::Toolbar, false, cx)
                }),
            )
            .child(self.console_button(
                Target::Search,
                search_label,
                ThemeComponent::Toolbar,
                self.searching,
                cx,
            ))
            .child(self.console_button(
                Target::SortGames,
                if self.alphabetical { "Title A–Z" } else { "Recently played" },
                ThemeComponent::Toolbar,
                false,
                cx,
            ))
            .when(self.alphabetical && count > 0, |tools| {
                tools.child(self.console_button(
                    Target::Alphabet,
                    "A–Z index",
                    ThemeComponent::Toolbar,
                    false,
                    cx,
                ))
            })
            .when(spec.include_cover_button && self.has_games_without_cover(), |tools| {
                tools.child(self.cover_art_header_button(cx))
            })
            .child(pill);

        if let Some(bg) = toolbar_style.background {
            tools = if spec.solid_bg {
                tools.bg(rgb(bg.0))
            } else {
                tools.bg(Hsla::from(rgb(bg.0)).opacity(spec.bg_opacity))
            };
            if let Some((border, alpha)) = spec.border_color {
                tools = tools
                    .border_1()
                    .border_color(Hsla::from(rgb(border)).opacity(alpha));
            }
            tools = tools.rounded(px(spec.radius));
            tools = if spec.uniform_pad {
                tools.p_1()
            } else {
                tools.px_2().py_1()
            };
        }
        if let Some(text) = toolbar_style.foreground {
            tools = tools.text_color(rgb(text.0));
        }
        tools
    }

    pub(super) fn console_deck_footer(
        &self,
        spec: ConsoleDeckSpec,
        left: impl IntoElement,
        window: &Window,
        cx: &Context<Self>,
    ) -> Div {
        let has_games = !self.library_indices.is_empty();
        let active_game = self.active_game();
        let center_title = active_game
            .map(|entry| entry.title.clone())
            .unwrap_or_else(|| spec.default_title.to_owned());
        let hint = if self.searching {
            "Type to search · Enter to finish"
        } else if self.controller_name.is_some() {
            spec.controller_hint
        } else {
            spec.keyboard_hint
        };
        let center_sub = if spec.prefer_game_summary {
            active_game
                .and_then(|entry| entry.info.summary_line(entry.console))
                .unwrap_or_else(|| hint.to_owned())
        } else {
            hint.to_owned()
        };

        let right_controls = row()
            .items_center()
            .gap_2()
            .when(has_games && self.can_play_selection(), |r| {
                r.child(
                    self.scoped_console_button(
                        spec.scope,
                        Target::PlaySelected,
                        spec.play_label,
                        ThemeComponent::Play,
                        false,
                        cx,
                    )
                    .rounded_full()
                    .px_5(),
                )
            })
            .when(has_games, |r| {
                r.child(
                    self.scoped_console_button(
                        spec.scope,
                        Target::GameDetails,
                        "Details",
                        ThemeComponent::Toolbar,
                        false,
                        cx,
                    )
                    .rounded_full(),
                )
            })
            .child(
                self.scoped_console_button(
                    spec.scope,
                    Target::Fullscreen,
                    if window.is_fullscreen() { "Windowed" } else { "Fullscreen" },
                    ThemeComponent::Toolbar,
                    false,
                    cx,
                )
                .rounded_full(),
            );

        column()
            .when_some(self.message.clone(), |footer, message| {
                footer.child(
                    div()
                        .px(px(28.0))
                        .pb_1()
                        .text_sm()
                        .text_color(rgb(spec.message_color))
                        .child(message),
                )
            })
            .child(div().w_full().h(px(2.0)).bg(rgb(spec.top_line_color)))
            .child(
                row()
                    .w_full()
                    .px(px(28.0))
                    .py_3()
                    .items_center()
                    .justify_between()
                    .gap_4()
                    .bg(linear_gradient(
                        180.0,
                        linear_color_stop(rgb(spec.grad_top), 0.0),
                        linear_color_stop(rgb(spec.grad_bottom), 1.0),
                    ))
                    .child(left)
                    .child(
                        row()
                            .flex_1()
                            .min_w_0()
                            .items_center()
                            .justify_center()
                            .gap_6()
                            .child(
                                column()
                                    .min_w_0()
                                    .items_center()
                                    .child(
                                        div()
                                            .text_base()
                                            .font_weight(FontWeight::BOLD)
                                            .text_color(rgb(spec.title_color))
                                            .truncate()
                                            .child(center_title),
                                    )
                                    .child(
                                        div()
                                            .text_xs()
                                            .text_color(rgb(spec.sub_color))
                                            .truncate()
                                            .child(center_sub),
                                    ),
                            )
                            .child(
                                column()
                                    .flex_none()
                                    .items_end()
                                    .child(
                                        div()
                                            .text_base()
                                            .font_weight(FontWeight::BOLD)
                                            .text_color(rgb(spec.title_color))
                                            .child(local_time_label()),
                                    )
                                    .child(
                                        div()
                                            .text_xs()
                                            .text_color(rgb(spec.sub_color))
                                            .child(local_date_label()),
                                    ),
                            ),
                    )
                    .child(right_controls),
            )
    }

    pub(super) fn styled_list_row(
        &self,
        spec: ListRowSpec,
        thumb: Option<AnyElement>,
        trailing: Option<AnyElement>,
        cx: &Context<Self>,
    ) -> Stateful<Div> {
        let selected = self.selected == spec.index;
        let hovered = self.hovered_game == Some(spec.index);
        let game = &self.entries()[spec.index];
        let subtitle = game.info.summary_line(game.console);
        let index = spec.index;

        let mut item = row()
            .id((spec.id_prefix, index))
            .w_full()
            .gap_3()
            .items_center()
            .px_3()
            .min_h(px(spec.min_h))
            .rounded(px(spec.radius))
            .border_2()
            .border_color(if selected {
                rgb(spec.focus).into()
            } else if spec.hover_border && hovered {
                Hsla::from(rgb(spec.focus)).opacity(0.45)
            } else {
                gpui::transparent_black()
            })
            .bg(rgb(spec.bg))
            .text_color(rgb(spec.fg))
            .cursor_pointer()
            .hover(move |view| view.opacity(spec.hover_opacity))
            .when_some(thumb, |row, el| row.child(el))
            .child(
                column()
                    .min_w_0()
                    .flex_1()
                    .child(div().truncate().font_weight(FontWeight::SEMIBOLD).child(game.title.clone()))
                    .when_some(subtitle, |col, summary| {
                        col.child(
                            div()
                                .text_xs()
                                .text_color(rgb(spec.subtitle_color))
                                .truncate()
                                .child(summary),
                        )
                    }),
            )
            .when_some(trailing, |row, el| row.child(el))
            .on_hover(self.on_game_hover(index, cx));

        item = match spec.click_mode {
            ItemClickMode::Open => item
                .on_click(cx.listener(move |shell, event: &gpui::ClickEvent, window, cx| {
                    shell.select_game(index, event.click_count() >= 2, false, window, cx);
                }))
                .on_mouse_down(
                    MouseButton::Right,
                    cx.listener(move |shell, _, window, cx| {
                        shell.select_game(index, true, false, window, cx);
                    }),
                ),
            ItemClickMode::Details => item
                .on_click(cx.listener(move |shell, event: &gpui::ClickEvent, window, cx| {
                    shell.select_game(index, false, false, window, cx);
                    if event.click_count() >= 2 {
                        if shell.can_play_selection() {
                            shell.activate(Target::PlaySelected, window, cx);
                        } else {
                            shell.activate(Target::GameDetails, window, cx);
                        }
                    }
                }))
                .on_mouse_down(
                    MouseButton::Right,
                    cx.listener(move |shell, _, window, cx| {
                        shell.select_game(index, false, false, window, cx);
                        shell.activate(Target::GameDetails, window, cx);
                    }),
                ),
            ItemClickMode::PlayOnDouble => item
                .on_click(cx.listener(move |shell, event: &gpui::ClickEvent, window, cx| {
                    if event.click_count() >= 2 {
                        shell.select_game(index, false, false, window, cx);
                        if shell.can_play_selection() {
                            shell.activate(Target::PlaySelected, window, cx);
                        } else {
                            shell.select_game(index, true, false, window, cx);
                        }
                    } else {
                        shell.select_game(index, false, false, window, cx);
                    }
                }))
                .on_mouse_down(
                    MouseButton::Right,
                    cx.listener(move |shell, _, window, cx| {
                        shell.select_game(index, true, false, window, cx);
                    }),
                ),
        };
        item
    }

    pub(super) fn empty_grid_slot(
        &self,
        columns: usize,
        tile_radius: f32,
        prompt: Option<Stateful<Div>>,
        placeholder: Div,
        cx: &Context<Self>,
    ) -> Div {
        let slot = div()
            .w(relative(1.0 / columns as f32))
            .min_w_0()
            .p(px(3.0))
            .rounded(px(tile_radius));
        match prompt {
            Some(p) => slot.child(p.on_click(cx.listener(|shell, _, window, cx| {
                shell.activate(Target::AddFolder, window, cx);
            }))),
            None => slot.child(placeholder),
        }
    }

    pub(super) fn console_collection(
        &self,
        layout: LibraryLayout,
        spec: CollectionSpec,
        window: &Window,
        cx: &Context<Self>,
        renderers: CollectionRenderers,
    ) -> Div {
        let render_tile = renderers.tile;
        let render_empty_slot = renderers.empty_slot;
        let render_list_row = renderers.list_row;
        let count = self.library_indices.len();
        let viewport_width = f32::from(window.viewport_size().width);
        let wide = viewport_width >= 900.0;
        let has_preview = wide && count > 0 && layout == LibraryLayout::SplitPreview;
        let preview_height = (((viewport_width - 48.0) * 0.37 - 28.0) / 1.5)
            .min(f32::from(window.viewport_size().height) * spec.preview_height_cap);
        let columns = spec.columns;

        let collection = if layout == LibraryLayout::Grid {
            let total_slots = slot_count(count, columns, spec.min_rows);
            let row_count = total_slots / columns;
            let grid_list = uniform_list(
                spec.grid_id,
                row_count,
                cx.processor(move |shell, range: Range<usize>, _, cx| {
                    range
                        .map(|row_index| {
                            let first = row_index * columns;
                            let end = first + columns;
                            row()
                                .w_full()
                                .gap_3()
                                .pb_3()
                                .children((first..end).map(|slot| {
                                    if slot < shell.library_indices.len() {
                                        let index = shell.library_indices[slot];
                                        render_tile(shell, index, columns, cx)
                                    } else {
                                        render_empty_slot(
                                            shell,
                                            slot,
                                            columns,
                                            shell.library_indices.is_empty(),
                                            cx,
                                        )
                                    }
                                }))
                        })
                        .collect()
                }),
            )
            .size_full()
            .track_scroll(self.console_scroll.clone());

            if let Some((well_bg, well_border, well_ink)) = spec.touch_well {
                column()
                    .flex_1()
                    .min_w_0()
                    .min_h_0()
                    .overflow_hidden()
                    .rounded(px(16.0))
                    .bg(rgb(well_bg))
                    .border_1()
                    .border_color(rgb(well_border))
                    .child(
                        div()
                            .w_full()
                            .h(px(2.0))
                            .bg(Hsla::from(rgb(well_ink)).opacity(0.05)),
                    )
                    .child(
                        div()
                            .flex_1()
                            .min_w_0()
                            .min_h_0()
                            .p_3()
                            .overflow_hidden()
                            .child(grid_list),
                    )
            } else {
                div()
                    .flex_1()
                    .min_w_0()
                    .min_h_0()
                    .overflow_hidden()
                    .child(grid_list)
            }
        } else {
            let mut list = column()
                .flex_1()
                .min_w_0()
                .min_h_0()
                .overflow_hidden()
                .rounded(px(spec.list_radius))
                .border_1()
                .text_color(rgb(spec.list_fg));
            list = match spec.list_bg_alpha {
                Some(alpha) => list.bg(Hsla::from(rgb(spec.list_bg)).opacity(alpha)),
                None => list.bg(rgb(spec.list_bg)),
            };
            list = match spec.list_border_alpha {
                Some(alpha) => list.border_color(Hsla::from(rgb(spec.list_border)).opacity(alpha)),
                None => list.border_color(rgb(spec.list_border)),
            };

            if count == 0 {
                list.child(
                    div()
                        .p_6()
                        .text_color(rgb(spec.list_fg))
                        .child(if !self.search.trim().is_empty() {
                            spec.empty_filtered
                        } else {
                            spec.empty_unfiltered
                        }),
                )
            } else {
                list.child(
                    uniform_list(
                        spec.list_id,
                        count,
                        cx.processor(move |shell, range: Range<usize>, _, cx| {
                            range
                                .map(|row_index| {
                                    let index = shell.library_indices[row_index];
                                    render_list_row(shell, index, cx)
                                })
                                .collect()
                        }),
                    )
                    .flex_1()
                    .min_h_0()
                    .p_2()
                    .track_scroll(self.console_scroll.clone()),
                )
            }
        };

        row()
            .flex_1()
            .min_h_0()
            .gap_4()
            .child(collection)
            .when(has_preview, |browse| {
                browse.child(
                    self.console_game_preview(spec.preview_scope, preview_height, cx)
                        .w(relative(0.37))
                        .flex_none(),
                )
            })
    }
}

pub(super) fn wrap_animated_tile_halo(
    inner: impl IntoElement,
    spec: TileHaloSpec,
    gradient: impl Fn(f32) -> (u32, u32) + 'static,
) -> Div {
    let halo = div()
        .w(relative(1.0 / spec.columns as f32))
        .min_w_0()
        .p(px(3.0))
        .rounded(px(spec.tile_radius))
        .when(spec.active && spec.motion == 0, |view| view.bg(rgb(spec.focus)))
        .child(inner);

    if spec.active && spec.motion > 0 {
        div()
            .w(relative(1.0 / spec.columns as f32))
            .min_w_0()
            .child(halo.w_full().with_animation(
                spec.anim_id,
                Animation::new(Duration::from_millis(spec.duration_ms))
                    .repeat()
                    .with_easing(bounce(ease_in_out)),
                move |view, delta| {
                    let (c0, c1) = gradient(delta);
                    view.bg(linear_gradient(
                        135.0,
                        linear_color_stop(rgb(c0), 0.0),
                        linear_color_stop(rgb(c1), 1.0),
                    ))
                },
            ))
    } else {
        halo
    }
}

pub(super) fn top_screen_stage(
    stage_bg: u32,
    border: u32,
    radius: f32,
    accent: u32,
    accent_hi: u32,
    gloss: bool,
    body: impl IntoElement,
) -> Div {
    let top_hairline = div().w_full().h(px(3.0)).bg(linear_gradient(
        90.0,
        linear_color_stop(rgb(accent), 0.0),
        linear_color_stop(rgb(accent_hi), 1.0),
    ));
    let content = if gloss {
        let gloss_layer = div()
            .absolute()
            .top_0()
            .left_0()
            .w_full()
            .h(px(28.0))
            .bg(linear_gradient(
                180.0,
                linear_color_stop(Hsla::from(rgb(0xffffff)).opacity(0.45), 0.0),
                linear_color_stop(Hsla::from(rgb(0xffffff)).opacity(0.0), 1.0),
            ));
        div().relative().w_full().child(gloss_layer).child(body)
    } else {
        div().w_full().child(body)
    };
    column()
        .flex_none()
        .w_full()
        .overflow_hidden()
        .rounded(px(radius))
        .bg(rgb(stage_bg))
        .border_1()
        .border_color(rgb(border))
        .child(top_hairline)
        .child(content)
}

fn console_art_radius(tile_radius: f32, tile_padding: f32) -> f32 {
    if tile_radius <= 2.0 {
        inner_radius(tile_radius, tile_padding).clamp(0.0, tile_radius.max(0.0))
    } else {
        inner_radius(tile_radius, tile_padding).clamp(2.0, tile_radius)
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn console_art_radius_handles_zero_and_one_without_panicking() {
        assert_eq!(console_art_radius(0.0, 5.0), 0.0);
        assert_eq!(console_art_radius(1.0, 0.0), 1.0);
        assert_eq!(console_art_radius(1.0, 5.0), 0.0);
        assert_eq!(console_art_radius(2.0, 0.0), 2.0);
        assert_eq!(console_art_radius(9.0, 5.0), 4.0);
    }
}
