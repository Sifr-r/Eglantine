// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

use std::{ops::Range, time::Duration};

use eglantine_gpui::{
    library::LibraryEntry,
    theme::{ComponentId, ThemeComponent},
};
use eglantine_library::LibraryLayout;
use gpui::{
    Animation, AnimationExt, Context, Div, FontWeight, Hsla, MouseButton, Stateful, Window,
    bounce, div, ease_in_out, linear_color_stop, linear_gradient, prelude::*, px, relative, rgb,
    uniform_list,
};

use super::rounded_image::{inner_radius, rounded_cover_img};
use super::switch_home::{lerp_rgb, local_date_label, local_time_label};
use super::{Shell, Target, column, row};

pub(crate) fn wii_columns(width: f32) -> usize {
    if width >= 960.0 {
        4
    } else if width >= 700.0 {
        3
    } else {
        2
    }
}

pub(crate) fn wii_channel_slot_count(game_count: usize, columns: usize) -> usize {
    let cols = columns.max(1);
    let min_slots = cols * 3;
    game_count.max(min_slots).div_ceil(cols) * cols
}

impl Shell {
    pub(super) fn wii_view(&self, window: &Window, cx: &Context<Self>) -> Div {
        let theme = &self.appearance.package().theme.style;
        let shell_style = self.console_component(ThemeComponent::Shell);
        let toolbar_style = self.console_component(ThemeComponent::Toolbar);
        let fg = shell_style.foreground.unwrap_or(theme.foreground).0;
        let layout = self.console_layout().unwrap_or(LibraryLayout::Grid);
        let count = self.library_indices.len();
        let viewport_width = f32::from(window.viewport_size().width);
        let columns = if layout == LibraryLayout::Grid {
            wii_columns(viewport_width)
        } else {
            1
        };

        let search_label = if self.search.is_empty() && !self.searching {
            "Search Wii".to_owned()
        } else {
            format!("{}{}", self.search, if self.searching { "▏" } else { "" })
        };

        let wii_mark = row()
            .items_center()
            .gap_2()
            .pr_2()
            .child(
                div()
                    .text_lg()
                    .font_weight(FontWeight::BOLD)
                    .text_color(rgb(fg))
                    .child("Wii"),
            )
            .child(
                row()
                    .items_center()
                    .gap(px(3.0))
                    .child(div().size(px(6.0)).rounded_full().bg(rgb(0x2bb7f6)))
                    .child(div().size(px(6.0)).rounded_full().bg(rgb(0x88b4cf))),
            );

        let mut tools = row()
            .flex_wrap()
            .gap_2()
            .items_center()
            .child(wii_mark)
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
            .when(self.has_games_without_cover(), |tools| {
                tools.child(self.cover_art_header_button(cx))
            })
            .child(
                div()
                    .ml_auto()
                    .px_3()
                    .py_1()
                    .rounded_full()
                    .bg(rgb(0xffffff))
                    .border_1()
                    .border_color(rgb(0xc6d3e1))
                    .text_xs()
                    .font_weight(FontWeight::SEMIBOLD)
                    .text_color(rgb(fg))
                    .child(format!(
                        "{count} {}",
                        if count == 1 { "channel" } else { "channels" }
                    )),
            );

        if let Some(bg) = toolbar_style.background {
            tools = tools
                .bg(Hsla::from(rgb(bg.0)).opacity(0.65))
                .rounded(px(14.0))
                .px_2()
                .py_1();
        }
        if let Some(text) = toolbar_style.foreground {
            tools = tools.text_color(rgb(text.0));
        }

        let wide = viewport_width >= 900.0;
        let has_preview = wide && count > 0 && layout == LibraryLayout::SplitPreview;
        let preview_height = (((viewport_width - 48.0) * 0.37 - 28.0) / 1.5)
            .min(f32::from(window.viewport_size().height) * 0.50);

        let collection = if layout == LibraryLayout::Grid {
            let slot_count = wii_channel_slot_count(count, columns);
            let row_count = slot_count / columns;
            div()
                .flex_1()
                .min_w_0()
                .min_h_0()
                .overflow_hidden()
                .child(
                    uniform_list(
                        "wii-channels",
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
                                                shell
                                                    .wii_channel_card(index, columns, cx)
                                                    .into_any_element()
                                            } else {
                                                shell
                                                    .wii_empty_channel_slot(
                                                        slot,
                                                        columns,
                                                        shell.library_indices.is_empty(),
                                                        cx,
                                                    )
                                                    .into_any_element()
                                            }
                                        }))
                                })
                                .collect()
                        }),
                    )
                    .size_full()
                    .track_scroll(self.console_scroll.clone()),
                )
        } else {
            let list_style = self.console_component(ThemeComponent::LibraryList);
            let list_bg = list_style.background.map_or(0xffffff, |c| c.0);
            let list_radius = f32::from(list_style.radius.unwrap_or(14));
            let list = column()
                .flex_1()
                .min_w_0()
                .min_h_0()
                .overflow_hidden()
                .rounded(px(list_radius))
                .bg(rgb(list_bg))
                .border_1()
                .border_color(rgb(0xc8d5e3));

            if count == 0 {
                list.child(
                    div()
                        .p_6()
                        .text_color(rgb(fg))
                        .child(if !self.search.trim().is_empty() {
                            "No Wii channels match your search."
                        } else {
                            "Add games or open a .iso, .rvz, .wbfs, or .gcz file to populate your Wii Menu."
                        }),
                )
            } else {
                list.child(
                    uniform_list(
                        "wii-channels-list",
                        count,
                        cx.processor(move |shell, range: Range<usize>, _, cx| {
                            range
                                .map(|row_index| {
                                    let index = shell.library_indices[row_index];
                                    shell.wii_list_row(index, cx).into_any_element()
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

        let browse = row()
            .flex_1()
            .min_h_0()
            .gap_4()
            .child(collection)
            .when(has_preview, |browse| {
                browse.child(
                    self.console_game_preview("wii-preview", preview_height, cx)
                        .w(relative(0.37))
                        .flex_none(),
                )
            });

        column()
            .flex_1()
            .min_h_0()
            .px(px(28.0))
            .pt_4()
            .pb_2()
            .gap_3()
            .child(self.console_rail(cx))
            .child(tools)
            .child(browse)
    }

    fn wii_channel_card(&self, index: usize, columns: usize, cx: &Context<Self>) -> Div {
        let style = self.console_component(ThemeComponent::LibraryTile);
        let theme = &self.appearance.package().theme.style;
        let game = &self.entries()[index];
        let selected = self.selected == index;
        let hovered = self.hovered_game == Some(index);
        let active = selected || hovered;
        let bg = if selected {
            style.selected_background.or(style.background).map_or(0xe1f4fd, |c| c.0)
        } else {
            style.background.map_or(0xffffff, |c| c.0)
        };
        let fg = style.foreground.map_or(0x1c2b3a, |c| c.0);
        let focus = style.focus.map_or(0x0077b6, |c| c.0);
        let tile_radius = f32::from(style.radius.unwrap_or(18));
        let inner_r = inner_radius(tile_radius, 3.0).max(8.0);
        let motion = if crate::controller::reduced_motion() {
            0
        } else {
            theme.motion_ms
        };

        let mut banner = div()
            .relative()
            .h(px(108.0))
            .w_full()
            .overflow_hidden()
            .bg(rgb(0xf2f6fb))
            .flex()
            .items_center()
            .justify_center();

        if let Some(cover) = game.cover.clone() {
            banner = banner.child(
                rounded_cover_img(cover, px(inner_r))
                    .absolute()
                    .size_full()
                    .left_0()
                    .top_0(),
            );
        } else {
            banner = banner.child(self.wii_disc_graphic(game));
        }

        banner = banner.child(
            div()
                .absolute()
                .top_0()
                .left_0()
                .w_full()
                .h(px(30.0))
                .bg(linear_gradient(
                    180.0,
                    linear_color_stop(Hsla::from(rgb(0xffffff)).opacity(0.45), 0.0),
                    linear_color_stop(Hsla::from(rgb(0xffffff)).opacity(0.0), 1.0),
                )),
        );

        let card_inner = column()
            .id(("wii-channel", index))
            .w_full()
            .overflow_hidden()
            .rounded(px(inner_r))
            .bg(rgb(bg))
            .border_1()
            .border_color(rgb(if active { focus } else { 0xc5d2df }))
            .cursor_pointer()
            .child(banner)
            .child(
                row()
                    .w_full()
                    .px_3()
                    .py_2()
                    .items_center()
                    .justify_between()
                    .gap_2()
                    .bg(rgb(bg))
                    .border_t_1()
                    .border_color(rgb(0xdbe5ef))
                    .child(
                        div()
                            .min_w_0()
                            .flex_1()
                            .truncate()
                            .text_sm()
                            .font_weight(FontWeight::SEMIBOLD)
                            .text_color(rgb(fg))
                            .child(game.title.clone()),
                    )
                    .when_some(game.info.format.clone(), |r, fmt| {
                        r.child(
                            div()
                                .flex_none()
                                .px_2()
                                .py(px(1.0))
                                .rounded_full()
                                .bg(rgb(0xe8f4fb))
                                .text_xs()
                                .font_weight(FontWeight::SEMIBOLD)
                                .text_color(rgb(0x0077b6))
                                .child(fmt),
                        )
                    }),
            )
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
            );

        let halo = div()
            .w(relative(1.0 / columns as f32))
            .min_w_0()
            .p(px(3.0))
            .rounded(px(tile_radius))
            .when(active && motion == 0, |view| view.bg(rgb(focus)))
            .child(card_inner);

        if active && motion > 0 {
            div()
                .w(relative(1.0 / columns as f32))
                .min_w_0()
                .child(halo.w_full().with_animation(
                    ("wii-channel-halo", index),
                    Animation::new(Duration::from_millis(1400))
                        .repeat()
                        .with_easing(bounce(ease_in_out)),
                    move |view, delta| {
                        let c0 = lerp_rgb(0x3bc9ff, 0x0077b6, delta);
                        let c1 = lerp_rgb(0x0077b6, 0x7ae2ff, delta);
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

    fn wii_disc_graphic(&self, game: &LibraryEntry) -> Div {
        let format = game
            .info
            .format
            .clone()
            .unwrap_or_else(|| "WII".to_owned());
        div()
            .size(px(74.0))
            .rounded_full()
            .bg(linear_gradient(
                135.0,
                linear_color_stop(rgb(0xffffff), 0.0),
                linear_color_stop(rgb(0xd4e4f2), 1.0),
            ))
            .border_2()
            .border_color(rgb(0x8ecae6))
            .flex()
            .items_center()
            .justify_center()
            .child(
                div()
                    .size(px(30.0))
                    .rounded_full()
                    .bg(rgb(0xe8f4fb))
                    .border_2()
                    .border_color(rgb(0x2bb7f6))
                    .flex()
                    .items_center()
                    .justify_center()
                    .child(
                        div()
                            .text_xs()
                            .font_weight(FontWeight::BOLD)
                            .text_color(rgb(0x0077b6))
                            .child(format),
                    ),
            )
    }

    fn wii_empty_channel_slot(
        &self,
        slot: usize,
        columns: usize,
        library_empty: bool,
        cx: &Context<Self>,
    ) -> Div {
        let style = self.console_component(ThemeComponent::LibraryTile);
        let tile_radius = f32::from(style.radius.unwrap_or(18));
        let inner_r = inner_radius(tile_radius, 3.0).max(8.0);

        if library_empty && slot == 0 {
            return div()
                .w(relative(1.0 / columns as f32))
                .min_w_0()
                .p(px(3.0))
                .rounded(px(tile_radius))
                .child(
                    column()
                        .id("wii-disc-channel-prompt")
                        .w_full()
                        .h(px(144.0))
                        .rounded(px(inner_r))
                        .bg(rgb(0xffffff))
                        .border_2()
                        .border_color(rgb(0x2bb7f6))
                        .items_center()
                        .justify_center()
                        .gap_2()
                        .p_3()
                        .cursor_pointer()
                        .hover(|view| view.opacity(0.88))
                        .child(
                            div()
                                .size(px(46.0))
                                .rounded_full()
                                .bg(rgb(0xe8f4fb))
                                .border_2()
                                .border_color(rgb(0x2bb7f6))
                                .flex()
                                .items_center()
                                .justify_center()
                                .child(div().size(px(14.0)).rounded_full().bg(rgb(0xffffff))),
                        )
                        .child(
                            div()
                                .text_sm()
                                .font_weight(FontWeight::SEMIBOLD)
                                .text_color(rgb(0x1c2b3a))
                                .child("Insert Wii Disc"),
                        )
                        .child(
                            div()
                                .text_xs()
                                .text_color(rgb(0x4b6278))
                                .child("Click to add a game folder"),
                        )
                        .on_click(cx.listener(|shell, _, window, cx| {
                            shell.activate(Target::AddFolder, window, cx);
                        })),
                );
        }

        div()
            .w(relative(1.0 / columns as f32))
            .min_w_0()
            .p(px(3.0))
            .rounded(px(tile_radius))
            .child(
                column()
                    .w_full()
                    .h(px(144.0))
                    .rounded(px(inner_r))
                    .bg(rgb(0xdde4ec))
                    .border_1()
                    .border_color(rgb(0xc6d2de))
                    .items_center()
                    .justify_center()
                    .gap_2()
                    .overflow_hidden()
                    .child(div().w_full().h(px(2.0)).bg(Hsla::from(rgb(0xffffff)).opacity(0.35)))
                    .child(
                        div()
                            .text_lg()
                            .font_weight(FontWeight::BOLD)
                            .text_color(rgb(0xa4b3c3))
                            .child("Wii"),
                    )
                    .child(div().w_full().h(px(2.0)).bg(Hsla::from(rgb(0xffffff)).opacity(0.35))),
            )
    }

    fn wii_list_row(&self, index: usize, cx: &Context<Self>) -> Stateful<Div> {
        let style = self.console_component(ThemeComponent::LibraryList);
        let selected = self.selected == index;
        let game = &self.entries()[index];
        let subtitle = game.info.summary_line(game.console);
        let bg = if selected {
            style.selected_background.or(style.background).map_or(0xe1f4fd, |c| c.0)
        } else {
            style.background.map_or(0xffffff, |c| c.0)
        };
        let fg = style.foreground.map_or(0x1c2b3a, |c| c.0);
        let focus = style.focus.map_or(0x0077b6, |c| c.0);
        let radius = f32::from(style.radius.unwrap_or(14));

        row()
            .id(("wii-row", index))
            .w_full()
            .gap_3()
            .items_center()
            .px_3()
            .min_h(px(54.0 + f32::from(style.padding.unwrap_or(0))))
            .rounded(px(radius))
            .border_2()
            .border_color(if selected {
                rgb(focus).into()
            } else {
                gpui::transparent_black()
            })
            .bg(rgb(bg))
            .text_color(rgb(fg))
            .cursor_pointer()
            .hover(|view| view.opacity(0.90))
            .when_some(game.cover.clone(), |row, image| {
                row.child(
                    rounded_cover_img(image, px(6.0))
                        .w(px(64.0))
                        .h(px(40.0))
                        .flex_none(),
                )
            })
            .child(
                column()
                    .min_w_0()
                    .flex_1()
                    .child(div().truncate().font_weight(FontWeight::SEMIBOLD).child(game.title.clone()))
                    .when_some(subtitle, |col, summary| {
                        col.child(
                            div()
                                .text_xs()
                                .text_color(rgb(0x4b6278))
                                .truncate()
                                .child(summary),
                        )
                    }),
            )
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

    pub(super) fn wii_footer(&self, window: &Window, cx: &Context<Self>) -> Div {
        let shell_fg = self
            .console_component(ThemeComponent::Shell)
            .foreground
            .map_or(0x1c2b3a, |c| c.0);
        let has_games = !self.library_indices.is_empty();
        let active_game = self
            .hovered_game
            .filter(|idx| self.library_indices.contains(idx))
            .or_else(|| {
                self.library_indices
                    .contains(&self.selected)
                    .then_some(self.selected)
            })
            .and_then(|idx| self.entries().get(idx));

        let center_title = active_game
            .map(|entry| entry.title.clone())
            .unwrap_or_else(|| "Wii System Menu".to_owned());
        let center_sub = active_game
            .and_then(|entry| entry.info.summary_line(entry.console))
            .unwrap_or_else(|| {
                if self.searching {
                    "Type to search · Enter to finish".to_owned()
                } else if self.controller_name.is_some() {
                    "A  Open Channel · LB / RB  System · B  Back".to_owned()
                } else {
                    "Enter  Open Channel · PgUp / PgDn  System · Esc  Back".to_owned()
                }
            });

        let wii_orb = self
            .scoped_console_button(
                "wii-deck",
                Target::Shortcut(ComponentId::Settings),
                "Wii",
                ThemeComponent::Toolbar,
                false,
                cx,
            )
            .size(px(52.0))
            .rounded_full()
            .justify_center()
            .font_weight(FontWeight::BOLD)
            .border_2()
            .border_color(if self.target == Target::Shortcut(ComponentId::Settings) {
                rgb(0x0077b6)
            } else {
                rgb(0x9fb3c8)
            });

        let right_controls = row()
            .items_center()
            .gap_2()
            .when(has_games && self.can_play_selection(), |r| {
                r.child(
                    self.scoped_console_button(
                        "wii-deck",
                        Target::PlaySelected,
                        "Start",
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
                        "wii-deck",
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
                    "wii-deck",
                    Target::Fullscreen,
                    if window.is_fullscreen() {
                        "Windowed"
                    } else {
                        "Fullscreen"
                    },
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
                        .text_color(rgb(shell_fg))
                        .child(message),
                )
            })
            .child(div().w_full().h(px(2.0)).bg(rgb(0x2bb7f6)))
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
                        linear_color_stop(rgb(0xe8eef4), 0.0),
                        linear_color_stop(rgb(0xd4dde7), 1.0),
                    ))
                    .child(wii_orb)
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
                                            .text_color(rgb(0x1c2b3a))
                                            .truncate()
                                            .child(center_title),
                                    )
                                    .child(
                                        div()
                                            .text_xs()
                                            .text_color(rgb(0x384c60))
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
                                            .text_color(rgb(0x1c2b3a))
                                            .child(local_time_label()),
                                    )
                                    .child(
                                        div()
                                            .text_xs()
                                            .text_color(rgb(0x384c60))
                                            .child(local_date_label()),
                                    ),
                            ),
                    )
                    .child(right_controls),
            )
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn wii_channel_grid_columns_and_slot_padding() {
        assert_eq!(wii_columns(1200.0), 4);
        assert_eq!(wii_columns(800.0), 3);
        assert_eq!(wii_columns(640.0), 2);

        assert_eq!(wii_channel_slot_count(0, 4), 12);
        assert_eq!(wii_channel_slot_count(1, 4), 12);
        assert_eq!(wii_channel_slot_count(13, 4), 16);
        assert_eq!(wii_channel_slot_count(7, 3), 9);
    }
}
