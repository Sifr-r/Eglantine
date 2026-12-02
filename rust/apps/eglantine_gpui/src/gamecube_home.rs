// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

use std::{ops::Range, time::Duration};

use eglantine_gpui::{library::LibraryEntry, theme::ThemeComponent};
use eglantine_library::LibraryLayout;
use gpui::{
    Animation, AnimationExt, Context, Div, FontWeight, Hsla, MouseButton, Stateful, Window,
    bounce, div, ease_in_out, linear_color_stop, linear_gradient, prelude::*, px, relative, rgb,
    uniform_list,
};

use super::rounded_image::{inner_radius, rounded_cover_img};
use super::switch_home::{lerp_rgb, local_time_label};
use super::{Shell, Target, column, row};

impl Shell {
    pub(super) fn gamecube_view(&self, window: &Window, cx: &Context<Self>) -> Div {
        let theme = &self.appearance.package().theme.style;
        let shell_style = self.console_component(ThemeComponent::Shell);
        let toolbar_style = self.console_component(ThemeComponent::Toolbar);
        let fg = shell_style.foreground.unwrap_or(theme.foreground).0;
        let layout = self.console_layout().unwrap_or(LibraryLayout::SplitPreview);
        let count = self.library_indices.len();
        let viewport_width = f32::from(window.viewport_size().width);
        let wide = viewport_width >= 860.0;
        let split_bay = wide && layout != LibraryLayout::Grid;
        let grid = layout == LibraryLayout::Grid;
        let columns = if grid { self.library_columns() } else { 1 };

        let search_label = if self.search.is_empty() && !self.searching {
            "Search GameCube".to_owned()
        } else {
            format!("{}{}", self.search, if self.searching { "▏" } else { "" })
        };

        let mut tools = row()
            .flex_wrap()
            .gap_2()
            .items_center()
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
            .child(
                div()
                    .ml_auto()
                    .px_3()
                    .py_1()
                    .rounded_full()
                    .bg(Hsla::from(rgb(0x6b5ce7)).opacity(0.22))
                    .border_1()
                    .border_color(Hsla::from(rgb(0x9b8cff)).opacity(0.42))
                    .text_xs()
                    .font_weight(FontWeight::SEMIBOLD)
                    .text_color(rgb(fg))
                    .child(format!("{count} {}", if count == 1 { "disc" } else { "discs" })),
            );

        if let Some(bg) = toolbar_style.background {
            tools = tools.bg(rgb(bg.0)).rounded(px(8.0)).p_1();
        }
        if let Some(text) = toolbar_style.foreground {
            tools = tools.text_color(rgb(text.0));
        }

        let part = if grid {
            ThemeComponent::LibraryTile
        } else {
            ThemeComponent::LibraryList
        };
        let collection_style = self.console_component(part);
        let list_panel = column()
            .flex_1()
            .min_w_0()
            .min_h_0()
            .overflow_hidden()
            .rounded(px(f32::from(collection_style.radius.unwrap_or(10))))
            .when(!grid, |list| {
                list.bg(Hsla::from(rgb(collection_style.background.map_or(0x1d183d, |c| c.0))).opacity(0.90))
                    .border_1()
                    .border_color(Hsla::from(rgb(0x9b8cff)).opacity(0.26))
            })
            .when_some(collection_style.foreground, |list, value| {
                list.text_color(rgb(value.0))
            });

        let list_panel = if count == 0 {
            if split_bay {
                list_panel.child(
                    column()
                        .flex_1()
                        .items_center()
                        .justify_center()
                        .p_6()
                        .gap_2()
                        .child(
                            div()
                                .text_base()
                                .font_weight(FontWeight::SEMIBOLD)
                                .text_color(rgb(fg))
                                .child(if !self.search.trim().is_empty() {
                                    "No GameCube discs match your search."
                                } else {
                                    "No discs in library yet."
                                }),
                        )
                        .child(
                            div()
                                .text_xs()
                                .text_color(rgb(theme.muted.0))
                                .child("Use Add games or Open file to load .iso, .gcm, .rvz, .gcz, or .dol titles."),
                        ),
                )
            } else {
                list_panel.child(self.gamecube_empty_bay(cx))
            }
        } else {
            list_panel.child(
                uniform_list(
                    "gamecube-games",
                    count.div_ceil(columns),
                    cx.processor(move |shell, range: Range<usize>, _, cx| {
                        range
                            .map(|row_index| {
                                let first = row_index * columns;
                                let end = (first + columns).min(shell.library_indices.len());
                                let indices = shell.library_indices.get(first..end).unwrap_or_default();
                                row()
                                    .w_full()
                                    .when(grid, |row| row.gap_3().pb_3())
                                    .when(!grid, |row| row.pb_1())
                                    .children(indices.iter().map(|&index| {
                                        if grid {
                                            shell.gamecube_tile(index, columns, cx).into_any_element()
                                        } else {
                                            shell.gamecube_disc_row(index, cx).into_any_element()
                                        }
                                    }))
                            })
                            .collect()
                    }),
                )
                .flex_1()
                .min_h_0()
                .p_2()
                .track_scroll(self.console_scroll.clone()),
            )
        };

        let browse = if split_bay {
            row()
                .flex_1()
                .min_h_0()
                .gap_4()
                .child(
                    self.gamecube_disc_bay(window, cx)
                        .w(relative(0.43))
                        .flex_none(),
                )
                .child(list_panel)
        } else {
            row().flex_1().min_h_0().child(list_panel)
        };

        column()
            .flex_1()
            .min_h_0()
            .px(px(28.0))
            .pt_4()
            .pb_2()
            .gap_3()
            .child(self.console_rail(cx))
            .child(self.gamecube_header(window, cx))
            .child(tools)
            .child(browse)
            .when(!split_bay && count > 0, |view| {
                view.child(
                    row()
                        .items_center()
                        .gap_3()
                        .when(self.can_play_selection(), |actions| {
                            actions.child(self.scoped_console_button(
                                "gc-bar",
                                Target::PlaySelected,
                                "Play",
                                ThemeComponent::Play,
                                false,
                                cx,
                            ))
                        })
                        .child(self.scoped_console_button(
                            "gc-bar",
                            Target::GameDetails,
                            "Details",
                            ThemeComponent::Toolbar,
                            false,
                            cx,
                        ))
                        .child(self.scoped_console_button(
                            "gc-bar",
                            Target::RefreshMetadata,
                            if self.metadata_busy { "Refreshing…" } else { "Refresh metadata" },
                            ThemeComponent::Toolbar,
                            false,
                            cx,
                        )),
                )
            })
    }

    fn gamecube_header(&self, window: &Window, cx: &Context<Self>) -> Div {
        let theme = &self.appearance.package().theme.style;
        let shell_style = self.console_component(ThemeComponent::Shell);
        let fg = shell_style.foreground.unwrap_or(theme.foreground).0;
        let controller_label = if self.controller_name.is_some() {
            "Controller connected"
        } else {
            "Keyboard & Mouse"
        };

        let cube_emblem = div()
            .size(px(36.0))
            .rounded(px(8.0))
            .bg(linear_gradient(
                135.0,
                linear_color_stop(rgb(0x8875ff), 0.0),
                linear_color_stop(rgb(0x4b38b3), 1.0),
            ))
            .border_1()
            .border_color(Hsla::from(rgb(0xc6bcff)).opacity(0.60))
            .flex()
            .items_center()
            .justify_center()
            .child(
                div()
                    .size(px(18.0))
                    .rounded(px(4.0))
                    .border_2()
                    .border_color(rgb(0xf2f0ff))
                    .flex()
                    .items_center()
                    .justify_center()
                    .child(div().size(px(7.0)).rounded(px(2.0)).bg(rgb(0x9b8cff))),
            );

        row()
            .w_full()
            .justify_between()
            .items_center()
            .gap_4()
            .child(
                row()
                    .items_center()
                    .gap_3()
                    .child(cube_emblem)
                    .child(
                        column()
                            .child(
                                div()
                                    .text_xl()
                                    .font_weight(FontWeight::BOLD)
                                    .text_color(rgb(fg))
                                    .child("Nintendo GameCube"),
                            )
                            .child(
                                div()
                                    .text_xs()
                                    .text_color(rgb(theme.muted.0))
                                    .child("Optical Disc System · IPL"),
                            ),
                    ),
            )
            .child(
                row()
                    .items_center()
                    .gap_3()
                    .child(
                        div()
                            .text_base()
                            .font_weight(FontWeight::SEMIBOLD)
                            .text_color(rgb(fg))
                            .child(local_time_label()),
                    )
                    .child(
                        row()
                            .items_center()
                            .gap(px(6.0))
                            .child(div().size(px(7.0)).rounded_full().bg(rgb(
                                if self.controller_name.is_some() { 0x2fd189 } else { 0x9b8cff },
                            )))
                            .child(
                                div()
                                    .text_xs()
                                    .text_color(rgb(theme.muted.0))
                                    .child(controller_label),
                            ),
                    )
                    .when(self.has_games_without_cover(), |row| {
                        row.child(self.cover_art_header_button(cx))
                    })
                    .child(self.console_button(
                        Target::Fullscreen,
                        if window.is_fullscreen() { "Exit fullscreen" } else { "Fullscreen" },
                        ThemeComponent::Toolbar,
                        false,
                        cx,
                    )),
            )
    }

    fn gamecube_disc_bay(&self, window: &Window, cx: &Context<Self>) -> Div {
        let preview_style = self.console_component(ThemeComponent::Preview);
        let theme = &self.appearance.package().theme.style;
        let bg = preview_style.background.map_or(0x1c173a, |c| c.0);
        let fg = preview_style.foreground.unwrap_or(theme.foreground).0;
        let focus = preview_style.focus.map_or(0x9b8cff, |c| c.0);
        let radius = f32::from(preview_style.radius.unwrap_or(12));
        let motion = if crate::controller::reduced_motion() {
            0
        } else {
            theme.motion_ms
        };

        let active_game = self
            .hovered_game
            .filter(|idx| self.library_indices.contains(idx))
            .or_else(|| {
                self.library_indices
                    .contains(&self.selected)
                    .then_some(self.selected)
            })
            .and_then(|idx| self.entries().get(idx));

        let mut bay = column()
            .min_h_0()
            .p(px(f32::from(preview_style.padding.unwrap_or(16))))
            .gap_3()
            .rounded(px(radius))
            .bg(rgb(bg))
            .border_1()
            .border_color(Hsla::from(rgb(focus)).opacity(0.45))
            .text_color(rgb(fg));

        let Some(game) = active_game else {
            return bay.child(self.gamecube_empty_bay(cx));
        };

        let art_height = (f32::from(window.viewport_size().height) * 0.30).clamp(150.0, 220.0);
        let inner_r = inner_radius(radius, 4.0).max(6.0);

        let showcase_content = if let Some(cover) = game.cover.clone() {
            div()
                .relative()
                .w_full()
                .h(px(art_height))
                .rounded(px(inner_r))
                .overflow_hidden()
                .bg(rgb(preview_style.selected_background.map_or(0x14112b, |c| c.0)))
                .child(
                    rounded_cover_img(cover, px(inner_r))
                        .absolute()
                        .size_full()
                        .left_0()
                        .top_0(),
                )
        } else {
            self.gamecube_mini_dvd(game, art_height, inner_r)
        };

        let bezel = div()
            .w_full()
            .p(px(3.0))
            .rounded(px(inner_r + 3.0))
            .child(showcase_content);

        let showcase = if motion > 0 {
            div().child(bezel.with_animation(
                ("gc-disc-bay", self.selected),
                Animation::new(Duration::from_millis(1800))
                    .repeat()
                    .with_easing(bounce(ease_in_out)),
                move |view, delta| {
                    let c0 = lerp_rgb(0x6b5ce7, 0x9b8cff, delta);
                    let c1 = lerp_rgb(0x3dc6ff, 0x6b5ce7, delta);
                    view.bg(linear_gradient(
                        135.0,
                        linear_color_stop(Hsla::from(rgb(c0)).opacity(0.85), 0.0),
                        linear_color_stop(Hsla::from(rgb(c1)).opacity(0.85), 1.0),
                    ))
                },
            ))
        } else {
            bezel.bg(Hsla::from(rgb(focus)).opacity(0.55))
        };

        let subtitle = game.info.summary_line(game.console);
        let details = game
            .info
            .detail_rows(game.console, game.program_id.as_deref(), &game.title);
        let refresh_label = if self.metadata_busy {
            "Refreshing…"
        } else {
            "Refresh metadata"
        };

        bay = bay
            .child(
                row()
                    .justify_between()
                    .items_center()
                    .child(
                        div()
                            .text_xs()
                            .font_weight(FontWeight::SEMIBOLD)
                            .text_color(rgb(focus))
                            .child("Optical Disc Bay"),
                    )
                    .when_some(game.info.format.clone(), |r, fmt| {
                        r.child(
                            div()
                                .px_2()
                                .py(px(2.0))
                                .rounded(px(6.0))
                                .bg(Hsla::from(rgb(focus)).opacity(0.18))
                                .text_xs()
                                .font_weight(FontWeight::SEMIBOLD)
                                .text_color(rgb(fg))
                                .child(fmt),
                        )
                    }),
            )
            .child(showcase)
            .child(
                column()
                    .gap_1()
                    .min_w_0()
                    .child(
                        div()
                            .text_xl()
                            .font_weight(FontWeight::BOLD)
                            .truncate()
                            .child(game.title.clone()),
                    )
                    .when_some(subtitle, |col, summary| {
                        col.child(
                            div()
                                .text_xs()
                                .text_color(rgb(theme.muted.0))
                                .truncate()
                                .child(summary),
                        )
                    }),
            )
            .when(!details.is_empty(), |bay| {
                bay.child(
                    column()
                        .id("gc-bay-details")
                        .gap_1()
                        .max_h(px(140.0))
                        .overflow_y_scroll()
                        .children(details.into_iter().map(|(label, value)| {
                            row()
                                .justify_between()
                                .gap_3()
                                .text_xs()
                                .child(div().flex_none().text_color(rgb(theme.muted.0)).child(label))
                                .child(div().min_w_0().truncate().child(value))
                        })),
                )
            })
            .child(
                row()
                    .mt_auto()
                    .pt_1()
                    .flex_wrap()
                    .gap_2()
                    .items_center()
                    .child(if self.can_play_selection() {
                        self.scoped_console_button(
                            "gc-stage",
                            Target::PlaySelected,
                            "A  Play",
                            ThemeComponent::Play,
                            false,
                            cx,
                        )
                        .into_any_element()
                    } else {
                        div()
                            .text_xs()
                            .text_color(rgb(theme.muted.0))
                            .child("Playback unavailable")
                            .into_any_element()
                    })
                    .child(self.scoped_console_button(
                        "gc-stage",
                        Target::GameDetails,
                        "Details",
                        ThemeComponent::Toolbar,
                        false,
                        cx,
                    ))
                    .child(self.scoped_console_button(
                        "gc-stage",
                        Target::RefreshMetadata,
                        refresh_label,
                        ThemeComponent::Toolbar,
                        false,
                        cx,
                    )),
            );
        bay
    }

    fn gamecube_mini_dvd(&self, game: &LibraryEntry, height: f32, radius: f32) -> Div {
        let format_tag = game
            .info
            .format
            .clone()
            .unwrap_or_else(|| "DOL".to_owned());
        let disc_size = (height - 24.0).clamp(112.0, 168.0);
        let disc = div()
            .size(px(disc_size))
            .rounded_full()
            .bg(linear_gradient(
                135.0,
                linear_color_stop(rgb(0x7c6fe6), 0.0),
                linear_color_stop(rgb(0x3a2e85), 1.0),
            ))
            .border_2()
            .border_color(Hsla::from(rgb(0xd4ceff)).opacity(0.65))
            .flex()
            .items_center()
            .justify_center()
            .child(
                div()
                    .size(px(disc_size * 0.72))
                    .rounded_full()
                    .border_1()
                    .border_color(Hsla::from(rgb(0xffffff)).opacity(0.22))
                    .flex()
                    .items_center()
                    .justify_center()
                    .child(
                        div()
                            .size(px(disc_size * 0.36))
                            .rounded_full()
                            .bg(rgb(0x1c173a))
                            .border_2()
                            .border_color(Hsla::from(rgb(0x9b8cff)).opacity(0.60))
                            .flex()
                            .items_center()
                            .justify_center()
                            .child(
                                div()
                                    .text_xs()
                                    .font_weight(FontWeight::BOLD)
                                    .text_color(rgb(0xe8e4ff))
                                    .child(format_tag),
                            ),
                    ),
            );

        div()
            .w_full()
            .h(px(height))
            .rounded(px(radius))
            .bg(rgb(0x14112b))
            .border_1()
            .border_color(Hsla::from(rgb(0x9b8cff)).opacity(0.24))
            .flex()
            .items_center()
            .justify_center()
            .child(disc)
    }

    fn gamecube_empty_bay(&self, cx: &Context<Self>) -> Div {
        let theme = &self.appearance.package().theme.style;
        column()
            .flex_1()
            .items_center()
            .justify_center()
            .p_6()
            .gap_3()
            .child(
                div()
                    .size(px(88.0))
                    .rounded_full()
                    .bg(rgb(0x231e47))
                    .border_2()
                    .border_color(Hsla::from(rgb(0x9b8cff)).opacity(0.55))
                    .flex()
                    .items_center()
                    .justify_center()
                    .child(
                        div()
                            .size(px(28.0))
                            .rounded_full()
                            .bg(rgb(0x14112b))
                            .border_1()
                            .border_color(Hsla::from(rgb(0x9b8cff)).opacity(0.45)),
                    ),
            )
            .child(
                div()
                    .text_lg()
                    .font_weight(FontWeight::SEMIBOLD)
                    .child("Insert a GameCube disc"),
            )
            .child(
                div()
                    .text_xs()
                    .text_color(rgb(theme.muted.0))
                    .child("Add a game folder or open a .iso, .gcm, .rvz, .gcz, or .dol file."),
            )
            .child(
                row()
                    .gap_2()
                    .child(self.scoped_console_button(
                        "gc-empty",
                        Target::AddFolder,
                        "Add games",
                        ThemeComponent::Play,
                        false,
                        cx,
                    )),
            )
    }

    fn gamecube_disc_row(&self, index: usize, cx: &Context<Self>) -> Stateful<Div> {
        let style = self.console_component(ThemeComponent::LibraryList);
        let theme = &self.appearance.package().theme.style;
        let selected = self.selected == index;
        let hovered = self.hovered_game == Some(index);
        let game = &self.entries()[index];
        let subtitle = game.info.summary_line(game.console);
        let bg = if selected {
            style.selected_background.or(style.background).map_or(0x2f285e, |c| c.0)
        } else {
            style.background.map_or(0x1d183d, |c| c.0)
        };
        let focus = style.focus.map_or(0x9b8cff, |c| c.0);
        let radius = f32::from(style.radius.unwrap_or(10));
        let thumb_radius = radius.min(6.0);

        let thumb = if let Some(image) = game.cover.clone() {
            rounded_cover_img(image, px(thumb_radius))
                .w(px(64.0))
                .h(px(40.0))
                .flex_none()
                .into_any_element()
        } else {
            div()
                .size(px(36.0))
                .flex_none()
                .rounded_full()
                .bg(rgb(0x2a2356))
                .border_1()
                .border_color(Hsla::from(rgb(focus)).opacity(0.55))
                .flex()
                .items_center()
                .justify_center()
                .child(div().size(px(10.0)).rounded_full().bg(rgb(0x14112b)))
                .into_any_element()
        };

        row()
            .id(("gc-row", index))
            .w_full()
            .gap_3()
            .items_center()
            .px_3()
            .min_h(px(54.0 + f32::from(style.padding.unwrap_or(0))))
            .rounded(px(radius))
            .border_2()
            .border_color(if selected {
                rgb(focus).into()
            } else if hovered {
                Hsla::from(rgb(focus)).opacity(0.45)
            } else {
                gpui::transparent_black()
            })
            .bg(rgb(bg))
            .text_color(rgb(style.foreground.unwrap_or(theme.foreground).0))
            .cursor_pointer()
            .hover(|view| view.opacity(0.92))
            .child(thumb)
            .child(
                column()
                    .min_w_0()
                    .flex_1()
                    .child(div().truncate().font_weight(FontWeight::SEMIBOLD).child(game.title.clone()))
                    .when_some(subtitle, |col, summary| {
                        col.child(
                            div()
                                .text_xs()
                                .text_color(rgb(theme.muted.0))
                                .truncate()
                                .child(summary),
                        )
                    }),
            )
            .when_some(game.info.format.clone(), |row, fmt| {
                row.child(
                    div()
                        .flex_none()
                        .px_2()
                        .py(px(2.0))
                        .rounded(px(5.0))
                        .bg(Hsla::from(rgb(focus)).opacity(0.16))
                        .text_xs()
                        .font_weight(FontWeight::SEMIBOLD)
                        .child(fmt),
                )
            })
            .on_hover(cx.listener(move |shell, is_hovered: &bool, _, cx| {
                let next = if *is_hovered { Some(index) } else { None };
                if *is_hovered && shell.hovered_game != next {
                    shell.hovered_game = next;
                    cx.notify();
                } else if !*is_hovered && shell.hovered_game == Some(index) {
                    shell.hovered_game = None;
                    cx.notify();
                }
            }))
            .on_click(cx.listener(move |shell, event: &gpui::ClickEvent, window, cx| {
                shell.select_game(index, event.click_count() >= 2, false, window, cx);
            }))
            .on_mouse_down(
                MouseButton::Right,
                cx.listener(move |shell, _, window, cx| {
                    shell.select_game(index, true, false, window, cx);
                }),
            )
    }

    fn gamecube_tile(&self, index: usize, columns: usize, cx: &Context<Self>) -> Stateful<Div> {
        let style = self.console_component(ThemeComponent::LibraryTile);
        let theme = &self.appearance.package().theme.style;
        let game = &self.entries()[index];
        let selected = self.selected == index;
        let bg = if selected {
            style.selected_background.or(style.background).map_or(0x322c63, |c| c.0)
        } else {
            style.background.map_or(0x231e47, |c| c.0)
        };
        let focus = style.focus.map_or(0x9b8cff, |c| c.0);
        let tile_radius = f32::from(style.radius.unwrap_or(10));
        let tile_padding = f32::from(style.padding.unwrap_or(6));
        let art_radius = inner_radius(tile_radius, tile_padding).clamp(2.0, tile_radius);
        let art = div()
            .h(px(110.0))
            .w_full()
            .overflow_hidden()
            .rounded(px(art_radius))
            .bg(rgb(0x14112b))
            .flex()
            .items_center()
            .justify_center()
            .when_some(game.cover.clone(), |art, image| {
                art.child(rounded_cover_img(image, px(art_radius)).size_full())
            })
            .when(game.cover.is_none(), |art| {
                art.child(
                    div()
                        .size(px(58.0))
                        .rounded_full()
                        .bg(rgb(0x322c63))
                        .border_2()
                        .border_color(Hsla::from(rgb(focus)).opacity(0.6))
                        .flex()
                        .items_center()
                        .justify_center()
                        .child(div().size(px(16.0)).rounded_full().bg(rgb(0x14112b))),
                )
            });

        column()
            .id(("gc-tile", index))
            .w(relative(1.0 / columns as f32))
            .min_w_0()
            .gap_2()
            .p(px(tile_padding))
            .rounded(px(tile_radius))
            .border_2()
            .border_color(if selected {
                rgb(focus).into()
            } else {
                gpui::transparent_black()
            })
            .bg(rgb(bg))
            .text_color(rgb(style.foreground.unwrap_or(theme.foreground).0))
            .cursor_pointer()
            .hover(|view| view.opacity(0.88))
            .child(art)
            .child(
                div()
                    .min_w_0()
                    .truncate()
                    .font_weight(FontWeight::SEMIBOLD)
                    .child(game.title.clone()),
            )
            .on_click(cx.listener(move |shell, event: &gpui::ClickEvent, window, cx| {
                shell.select_game(index, event.click_count() >= 2, false, window, cx);
            }))
    }

    pub(super) fn gamecube_footer(&self) -> Div {
        let style = &self.appearance.package().theme.style;
        let foreground = self
            .console_component(ThemeComponent::Shell)
            .foreground
            .unwrap_or(style.foreground)
            .0;
        let controller = self.controller_name.is_some();

        let gc_badge = |label: &'static str, bg_color: u32, text_color: u32, action: &'static str| {
            row()
                .items_center()
                .gap_2()
                .child(
                    div()
                        .px_2()
                        .py(px(2.0))
                        .rounded_full()
                        .bg(rgb(bg_color))
                        .text_xs()
                        .font_weight(FontWeight::BOLD)
                        .text_color(rgb(text_color))
                        .child(label),
                )
                .child(div().text_xs().text_color(rgb(foreground)).child(action))
        };

        let prompts = if self.searching {
            row()
                .items_center()
                .gap_4()
                .child(gc_badge("Type", 0x322c63, 0xf2f0ff, "Search"))
                .child(gc_badge("Enter", 0x16794b, 0xffffff, "Done"))
        } else if controller {
            row()
                .items_center()
                .gap_4()
                .child(gc_badge("A", 0x16794b, 0xffffff, "Details"))
                .child(gc_badge("B", 0xc03248, 0xffffff, "Back"))
                .child(gc_badge("LB / RB", 0x4b38b3, 0xf2f0ff, "System"))
        } else {
            row()
                .items_center()
                .gap_4()
                .child(gc_badge("A / Enter", 0x16794b, 0xffffff, "Details"))
                .child(gc_badge("B / Esc", 0xc03248, 0xffffff, "Back"))
                .child(gc_badge("Z / PgUp-Dn", 0x4b38b3, 0xf2f0ff, "System"))
        };

        let console_silhouette = row()
            .items_center()
            .gap_2()
            .child(
                column()
                    .w(px(26.0))
                    .h(px(22.0))
                    .rounded(px(4.0))
                    .bg(rgb(0x4b38b3))
                    .border_1()
                    .border_color(Hsla::from(rgb(0x9b8cff)).opacity(0.60))
                    .justify_between()
                    .p(px(3.0))
                    .child(div().w_full().h(px(3.0)).rounded(px(2.0)).bg(rgb(0x231e47)))
                    .child(
                        row()
                            .justify_between()
                            .children((0..4).map(|_| div().size(px(3.0)).rounded_full().bg(rgb(0x14112b)))),
                    ),
            )
            .child(
                div()
                    .text_xs()
                    .font_weight(FontWeight::SEMIBOLD)
                    .text_color(rgb(style.muted.0))
                    .child("DOL-001"),
            );

        column()
            .px(px(28.0))
            .pb_3()
            .pt_1()
            .gap_2()
            .when_some(self.message.clone(), |footer, message| {
                footer.child(div().text_sm().text_color(rgb(foreground)).child(message))
            })
            .child(
                row()
                    .w_full()
                    .pt_2()
                    .border_t_1()
                    .border_color(Hsla::from(rgb(0x9b8cff)).opacity(0.28))
                    .items_center()
                    .justify_between()
                    .child(console_silhouette)
                    .child(prompts),
            )
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use eglantine_library::ConsoleId;

    #[test]
    fn gamecube_defaults_to_split_preview_and_palette() {
        assert_eq!(ConsoleId::GameCube.layout(), LibraryLayout::SplitPreview);
        let theme = eglantine_theme::Theme::default();
        let shell = theme.component(Some(ConsoleId::GameCube), ThemeComponent::Shell);
        assert_eq!(shell.background.map(|c| c.0), Some(0x14112b));
    }
}
