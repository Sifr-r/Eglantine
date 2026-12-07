// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

use eglantine_gpui::{
    library::LibraryEntry,
    theme::{ComponentId, ThemeComponent},
};
use eglantine_library::LibraryLayout;
use gpui::{
    Context, Div, FontWeight, Hsla, MouseButton, Window, div, linear_color_stop, linear_gradient,
    prelude::*, px, rgb,
};

use super::console_views::{
    CollectionRenderers, CollectionSpec, ConsoleDeckSpec, ItemClickMode, ListRowSpec, TileHaloSpec,
    ToolbarSpec, responsive_columns, wrap_animated_tile_halo,
};
use super::rounded_image::{inner_radius, rounded_cover_img};
use super::switch_home::lerp_rgb;
use super::{Shell, Target, column, row};

pub(crate) fn wii_columns(width: f32) -> usize {
    responsive_columns(width, &[(960.0, 4), (700.0, 3)], 2)
}

#[cfg(test)]
pub(crate) fn wii_channel_slot_count(game_count: usize, columns: usize) -> usize {
    super::console_views::slot_count(game_count, columns, 3)
}

impl Shell {
    pub(super) fn wii_view(&self, window: &Window, cx: &Context<Self>) -> Div {
        let theme = &self.appearance.package().theme.style;
        let shell_style = self.console_component(ThemeComponent::Shell);
        let fg = shell_style.foreground.unwrap_or(theme.foreground).0;
        let layout = self.console_layout().unwrap_or(LibraryLayout::Grid);
        let viewport_width = f32::from(window.viewport_size().width);
        let columns = if layout == LibraryLayout::Grid {
            wii_columns(viewport_width)
        } else {
            1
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

        let tools = self.console_toolbar(
            ToolbarSpec {
                search_placeholder: "Search Wii",
                singular_noun: "channel",
                plural_noun: "channels",
                count_bg: rgb(0xffffff),
                count_bg_alpha: None,
                count_border: 0xc6d3e1,
                count_border_alpha: None,
                count_fg: fg,
                include_cover_button: true,
                solid_bg: false,
                bg_opacity: 0.65,
                border_color: None,
                radius: 14.0,
                uniform_pad: false,
            },
            Some(wii_mark),
            cx,
        );

        let list_style = self.console_component(ThemeComponent::LibraryList);
        let browse = self.console_collection(
            layout,
            CollectionSpec {
                grid_id: "wii-channels",
                list_id: "wii-channels-list",
                columns,
                min_rows: 3,
                list_bg: list_style.background.map_or(0xffffff, |c| c.0),
                list_bg_alpha: None,
                list_radius: f32::from(list_style.radius.unwrap_or(14)),
                list_border: 0xc8d5e3,
                list_border_alpha: None,
                list_fg: fg,
                empty_filtered: "No Wii channels match your search.",
                empty_unfiltered: "Add games or open a .iso, .rvz, .wbfs, or .gcz file to populate your Wii Menu.",
                preview_scope: "wii-preview",
                preview_height_cap: 0.50,
                touch_well: None,
            },
            window,
            cx,
            CollectionRenderers {
                tile: |shell, index, cols, cx| shell.wii_channel_card(index, cols, cx).into_any_element(),
                empty_slot: |shell, slot, cols, empty, cx| {
                    shell
                        .wii_empty_channel_slot(slot, cols, empty, cx)
                        .into_any_element()
                },
                list_row: |shell, index, cx| shell.wii_list_row(index, cx).into_any_element(),
            },
        );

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
        let motion = self.motion_ms();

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
            .on_hover(self.on_game_hover(index, cx))
            .on_click(cx.listener(move |shell, event: &gpui::ClickEvent, window, cx| {
                shell.select_game(index, event.click_count() >= 2, false, window, cx);
            }))
            .on_mouse_down(
                MouseButton::Right,
                cx.listener(move |shell, _, window, cx| {
                    shell.select_game(index, true, false, window, cx);
                }),
            );

        wrap_animated_tile_halo(
            card_inner,
            TileHaloSpec {
                columns,
                tile_radius,
                focus,
                active,
                motion,
                anim_id: ("wii-channel-halo", index),
                duration_ms: 1400,
            },
            |delta| (lerp_rgb(0x3bc9ff, 0x0077b6, delta), lerp_rgb(0x0077b6, 0x7ae2ff, delta)),
        )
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

        let prompt = (library_empty && slot == 0).then(|| {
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
        });

        let placeholder = column()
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
            .child(div().w_full().h(px(2.0)).bg(Hsla::from(rgb(0xffffff)).opacity(0.35)));

        self.empty_grid_slot(columns, tile_radius, prompt, placeholder, cx)
    }

    fn wii_list_row(&self, index: usize, cx: &Context<Self>) -> gpui::Stateful<Div> {
        let style = self.console_component(ThemeComponent::LibraryList);
        let selected = self.selected == index;
        let game = &self.entries()[index];
        let bg = if selected {
            style.selected_background.or(style.background).map_or(0xe1f4fd, |c| c.0)
        } else {
            style.background.map_or(0xffffff, |c| c.0)
        };
        let fg = style.foreground.map_or(0x1c2b3a, |c| c.0);
        let focus = style.focus.map_or(0x0077b6, |c| c.0);
        let radius = f32::from(style.radius.unwrap_or(14));

        let thumb = game.cover.clone().map(|image| {
            rounded_cover_img(image, px(6.0))
                .w(px(64.0))
                .h(px(40.0))
                .flex_none()
                .into_any_element()
        });

        self.styled_list_row(
            ListRowSpec {
                id_prefix: "wii-row",
                index,
                min_h: 54.0 + f32::from(style.padding.unwrap_or(0)),
                radius,
                bg,
                fg,
                subtitle_color: 0x4b6278,
                focus,
                hover_border: false,
                hover_opacity: 0.90,
                click_mode: ItemClickMode::Open,
            },
            thumb,
            None,
            cx,
        )
    }

    pub(super) fn wii_footer(&self, window: &Window, cx: &Context<Self>) -> Div {
        let shell_fg = self
            .console_component(ThemeComponent::Shell)
            .foreground
            .map_or(0x1c2b3a, |c| c.0);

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

        self.console_deck_footer(
            ConsoleDeckSpec {
                scope: "wii-deck",
                default_title: "Wii System Menu",
                play_label: "Start",
                controller_hint: "A  Open Channel · LB / RB  System · B  Back",
                keyboard_hint: "Enter  Open Channel · PgUp / PgDn  System · Esc  Back",
                prefer_game_summary: true,
                top_line_color: 0x2bb7f6,
                grad_top: 0xe8eef4,
                grad_bottom: 0xd4dde7,
                title_color: 0x1c2b3a,
                sub_color: 0x384c60,
                message_color: shell_fg,
            },
            wii_orb,
            window,
            cx,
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
