// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

use eglantine_gpui::{
    metadata::GameInfo,
    theme::{ComponentId, ThemeComponent},
};
use eglantine_library::LibraryLayout;
use gpui::{
    Context, Div, FontWeight, Hsla, MouseButton, Window, div, linear_color_stop, linear_gradient,
    prelude::*, px, rgb,
};

use super::console_views::{
    CollectionRenderers, CollectionSpec, ConsoleDeckSpec, ItemClickMode, ListRowSpec, TileHaloSpec,
    ToolbarSpec, responsive_columns, top_screen_stage, wrap_animated_tile_halo,
};
use super::rounded_image::{inner_radius, rounded_cover_img};
use super::switch_home::lerp_rgb;
use super::{Shell, Target, column, row};

const DS_SHELL_BG: u32 = 0xe4edf6;
const DS_SHELL_BG_BOTTOM: u32 = 0xd8e4f1;
const DS_SURFACE_BG: u32 = 0xf7fbff;
const DS_SELECTED_BG: u32 = 0xe6f0fc;
const DS_BORDER: u32 = 0xc4d3e5;
const DS_COBALT: u32 = 0x2858bd;
const DS_COBALT_BRIGHT: u32 = 0x3b72e6;
const DS_INK: u32 = 0x172946;
const DS_MUTED: u32 = 0x4b617d;

pub(crate) fn ds_columns(width: f32) -> usize {
    responsive_columns(width, &[(1100.0, 5), (820.0, 4), (580.0, 3)], 2)
}

#[cfg(test)]
pub(crate) fn ds_card_slot_count(game_count: usize, columns: usize) -> usize {
    super::console_views::slot_count(game_count, columns, 2)
}

impl Shell {
    pub(super) fn ds_view(&self, window: &Window, cx: &Context<Self>) -> Div {
        let theme = &self.appearance.package().theme.style;
        let shell_style = self.console_component(ThemeComponent::Shell);
        let toolbar_style = self.console_component(ThemeComponent::Toolbar);
        let shell_bg = shell_style.background.unwrap_or(theme.background).0;
        let shell_bg_bottom = if shell_bg == DS_SHELL_BG {
            DS_SHELL_BG_BOTTOM
        } else {
            lerp_rgb(shell_bg, 0x000000, 0.06)
        };
        let fg = shell_style.foreground.map_or(DS_INK, |c| c.0);
        let accent = toolbar_style.focus.map_or(DS_COBALT, |c| c.0);
        let layout = self.console_layout().unwrap_or(LibraryLayout::Grid);
        let viewport_width = f32::from(window.viewport_size().width);
        let columns = if layout == LibraryLayout::Grid {
            ds_columns(viewport_width)
        } else {
            1
        };

        let ds_mark = row()
            .items_center()
            .gap_2()
            .pr_2()
            .child(ds_dual_screen_emblem(accent))
            .child(
                div()
                    .text_lg()
                    .font_weight(FontWeight::BOLD)
                    .text_color(rgb(fg))
                    .child("Nintendo DS"),
            )
            .child(ds_status_indicators(accent));

        let tools = self.console_toolbar(
            ToolbarSpec {
                search_placeholder: "Search DS",
                singular_noun: "card",
                plural_noun: "cards",
                count_bg: rgb(toolbar_style.background.map_or(DS_SURFACE_BG, |c| c.0)),
                count_bg_alpha: None,
                count_border: DS_BORDER,
                count_border_alpha: None,
                count_fg: fg,
                include_cover_button: true,
                solid_bg: false,
                bg_opacity: 0.68,
                border_color: Some((DS_BORDER, 0.75)),
                radius: f32::from(toolbar_style.radius.unwrap_or(10)),
                uniform_pad: false,
            },
            Some(ds_mark),
            cx,
        );

        let list_style = self.console_component(ThemeComponent::LibraryList);
        let browse = self.console_collection(
            layout,
            CollectionSpec {
                grid_id: "console-games",
                list_id: "ds-cards-list",
                columns,
                min_rows: 2,
                list_bg: list_style.background.map_or(DS_SURFACE_BG, |c| c.0),
                list_bg_alpha: None,
                list_radius: f32::from(list_style.radius.unwrap_or(10)),
                list_border: DS_BORDER,
                list_border_alpha: None,
                list_fg: fg,
                empty_filtered: "No Nintendo DS cards match your search.",
                empty_unfiltered: "Add a folder with .nds titles or use Open file to launch directly.",
                preview_scope: "ds-preview",
                preview_height_cap: 0.45,
                touch_well: None,
            },
            window,
            cx,
            CollectionRenderers {
                tile: |shell, index, cols, cx| shell.ds_card_tile(index, cols, cx).into_any_element(),
                empty_slot: |shell, slot, cols, empty, cx| {
                    shell.ds_empty_card_slot(slot, cols, empty, cx).into_any_element()
                },
                list_row: |shell, index, cx| shell.ds_list_row(index, cx).into_any_element(),
            },
        );

        column()
            .flex_1()
            .min_h_0()
            .px(px(28.0))
            .pt_4()
            .pb_2()
            .gap_3()
            .when(theme.background_asset.is_none(), |view| {
                view.bg(linear_gradient(
                    180.0,
                    linear_color_stop(rgb(shell_bg), 0.0),
                    linear_color_stop(rgb(shell_bg_bottom), 1.0),
                ))
            })
            .child(self.console_rail(cx))
            .child(tools)
            .child(self.ds_top_screen_stage(cx))
            .child(ds_hinge_divider(accent))
            .child(browse)
    }

    fn ds_top_screen_stage(&self, cx: &Context<Self>) -> Div {
        let preview_style = self.console_component(ThemeComponent::Preview);
        let stage_bg = preview_style.background.map_or(DS_SURFACE_BG, |c| c.0);
        let stage_fg = preview_style.foreground.map_or(DS_INK, |c| c.0);
        let accent = preview_style.focus.map_or(DS_COBALT, |c| c.0);
        let accent_hi = if accent == DS_COBALT {
            DS_COBALT_BRIGHT
        } else {
            lerp_rgb(accent, 0xffffff, 0.24)
        };
        let radius = f32::from(preview_style.radius.unwrap_or(12));
        let active_game = self.active_game();

        let body = if let Some(game) = active_game {
            let subtitle = game.info.summary_line(game.console);
            let format_chip = game
                .info
                .format
                .as_deref()
                .map(str::trim)
                .filter(|s| !s.is_empty())
                .unwrap_or("NDS")
                .to_owned();
            let product_code = game
                .info
                .product_code
                .as_deref()
                .map(str::trim)
                .filter(|s| !s.is_empty())
                .map(str::to_owned);
            let file_size = game
                .info
                .file_size
                .filter(|&size| size > 0)
                .map(GameInfo::format_file_size);

            let mut art_frame = div()
                .relative()
                .size(px(82.0))
                .flex_none()
                .rounded(px(9.0))
                .overflow_hidden()
                .bg(rgb(0xebf2fa))
                .border_1()
                .border_color(rgb(DS_BORDER))
                .flex()
                .items_center()
                .justify_center();

            if let Some(cover) = game.cover.clone() {
                art_frame = art_frame.child(
                    rounded_cover_img(cover, px(8.0))
                        .absolute()
                        .size_full()
                        .left_0()
                        .top_0(),
                );
            } else {
                art_frame = art_frame.child(ds_cartridge_silhouette(
                    &format_chip,
                    product_code.as_deref(),
                    accent,
                    true,
                ));
            }

            let chips = row()
                .flex_wrap()
                .items_center()
                .gap_2()
                .child(
                    div()
                        .px_2()
                        .py(px(1.0))
                        .rounded(px(6.0))
                        .bg(Hsla::from(rgb(accent)).opacity(0.12))
                        .border_1()
                        .border_color(Hsla::from(rgb(accent)).opacity(0.32))
                        .text_xs()
                        .font_weight(FontWeight::BOLD)
                        .text_color(rgb(accent))
                        .child(format_chip),
                )
                .when_some(product_code, |chips, code| {
                    chips.child(
                        div()
                            .px_2()
                            .py(px(1.0))
                            .rounded(px(6.0))
                            .bg(rgb(0xeaf1f9))
                            .border_1()
                            .border_color(rgb(DS_BORDER))
                            .text_xs()
                            .font_weight(FontWeight::SEMIBOLD)
                            .text_color(rgb(DS_MUTED))
                            .child(code),
                    )
                })
                .when_some(file_size, |chips, size| {
                    chips.child(
                        div()
                            .px_2()
                            .py(px(1.0))
                            .rounded(px(6.0))
                            .bg(rgb(0xeaf1f9))
                            .border_1()
                            .border_color(rgb(DS_BORDER))
                            .text_xs()
                            .text_color(rgb(DS_MUTED))
                            .child(size),
                    )
                });

            row()
                .w_full()
                .px_4()
                .py_3()
                .items_center()
                .gap_4()
                .child(art_frame)
                .child(
                    column()
                        .min_w_0()
                        .flex_1()
                        .gap_1()
                        .child(
                            div()
                                .text_lg()
                                .font_weight(FontWeight::BOLD)
                                .text_color(rgb(stage_fg))
                                .truncate()
                                .child(game.title.clone()),
                        )
                        .when_some(subtitle, |col, summary| {
                            col.child(
                                div()
                                    .text_xs()
                                    .text_color(rgb(DS_MUTED))
                                    .truncate()
                                    .child(summary),
                            )
                        })
                        .child(div().pt(px(2.0)).child(chips)),
                )
                .child(
                    column()
                        .flex_none()
                        .items_end()
                        .gap_1()
                        .child(
                            div()
                                .px_2()
                                .py(px(2.0))
                                .rounded_full()
                                .bg(Hsla::from(rgb(accent)).opacity(0.10))
                                .text_xs()
                                .font_weight(FontWeight::SEMIBOLD)
                                .text_color(rgb(accent))
                                .child("SLOT-1"),
                        )
                        .child(
                            div()
                                .text_xs()
                                .text_color(rgb(DS_MUTED))
                                .child("Top Screen"),
                        ),
                )
        } else {
            let filtered = !self.search.trim().is_empty();
            let empty_title = if filtered {
                "No Nintendo DS Game Cards match your search"
            } else {
                "No Nintendo DS Game Card inserted"
            };
            let empty_sub = if filtered {
                "Clear or edit the search filter to browse your Nintendo DS cards."
            } else {
                "Add a folder with .nds titles or use Open file to launch directly."
            };

            let mut banner = row()
                .id("ds-empty-banner")
                .w_full()
                .px_4()
                .py_3()
                .items_center()
                .gap_4()
                .child(
                    div()
                        .size(px(82.0))
                        .flex_none()
                        .rounded(px(9.0))
                        .bg(rgb(0xe8f0f9))
                        .border_1()
                        .border_color(rgb(DS_BORDER))
                        .flex()
                        .items_center()
                        .justify_center()
                        .child(ds_cartridge_silhouette("NDS", None, accent, false)),
                )
                .child(
                    column()
                        .min_w_0()
                        .flex_1()
                        .gap_1()
                        .child(
                            div()
                                .text_base()
                                .font_weight(FontWeight::BOLD)
                                .text_color(rgb(stage_fg))
                                .truncate()
                                .child(empty_title),
                        )
                        .child(
                            div()
                                .text_xs()
                                .text_color(rgb(DS_MUTED))
                                .truncate()
                                .child(empty_sub),
                        ),
                );

            if !filtered {
                banner = banner
                    .cursor_pointer()
                    .hover(|view| view.opacity(0.90))
                    .on_click(cx.listener(|shell, _, window, cx| {
                        shell.activate(Target::AddFolder, window, cx);
                    }));
            }

            div().w_full().child(banner)
        };

        top_screen_stage(stage_bg, DS_BORDER, radius, accent, accent_hi, false, body)
    }

    fn ds_card_tile(&self, index: usize, columns: usize, cx: &Context<Self>) -> Div {
        let style = self.console_component(ThemeComponent::LibraryTile);
        let game = &self.entries()[index];
        let selected = self.selected == index;
        let hovered = self.hovered_game == Some(index);
        let active = selected || hovered;
        let bg = if selected {
            style
                .selected_background
                .or(style.background)
                .map_or(DS_SELECTED_BG, |c| c.0)
        } else {
            style.background.map_or(DS_SURFACE_BG, |c| c.0)
        };
        let fg = style.foreground.map_or(DS_INK, |c| c.0);
        let focus = style.focus.map_or(DS_COBALT, |c| c.0);
        let focus_bright = if focus == DS_COBALT {
            DS_COBALT_BRIGHT
        } else {
            lerp_rgb(focus, 0xffffff, 0.25)
        };
        let focus_glow = lerp_rgb(focus_bright, 0x9ec0ff, 0.35);
        let tile_radius = f32::from(style.radius.unwrap_or(10));
        let inner_r = inner_radius(tile_radius, 3.0).max(6.0);
        let motion = self.motion_ms();
        let format_tag = game
            .info
            .format
            .as_deref()
            .map(str::trim)
            .filter(|s| !s.is_empty())
            .unwrap_or("NDS")
            .to_owned();

        let mut artwork = div()
            .relative()
            .h(px(108.0))
            .w_full()
            .overflow_hidden()
            .bg(rgb(0xebf2fa))
            .flex()
            .items_center()
            .justify_center();

        if let Some(cover) = game.cover.clone() {
            artwork = artwork.child(
                rounded_cover_img(cover, px(inner_r))
                    .absolute()
                    .size_full()
                    .left_0()
                    .top_0(),
            );
        } else {
            artwork = artwork.child(ds_cartridge_silhouette(
                &format_tag,
                game.info.product_code.as_deref(),
                focus,
                true,
            ));
        }

        // Subtle ceramic top sheen + signature DS cartridge corner notch accent.
        artwork = artwork
            .child(
                div()
                    .absolute()
                    .top_0()
                    .left_0()
                    .w_full()
                    .h(px(24.0))
                    .bg(linear_gradient(
                        180.0,
                        linear_color_stop(Hsla::from(rgb(0xffffff)).opacity(0.42), 0.0),
                        linear_color_stop(Hsla::from(rgb(0xffffff)).opacity(0.0), 1.0),
                    )),
            )
            .child(
                div()
                    .absolute()
                    .top(px(6.0))
                    .right(px(6.0))
                    .w(px(10.0))
                    .h(px(10.0))
                    .rounded(px(3.0))
                    .bg(if active {
                        rgb(focus).into()
                    } else {
                        Hsla::from(rgb(DS_BORDER)).opacity(0.92)
                    })
                    .border_1()
                    .border_color(Hsla::from(rgb(0xffffff)).opacity(0.75)),
            );

        let card_inner = column()
            .id(("ds-card", index))
            .w_full()
            .h(px(154.0))
            .overflow_hidden()
            .rounded(px(inner_r))
            .bg(rgb(bg))
            .border_1()
            .border_color(rgb(if active { focus } else { DS_BORDER }))
            .cursor_pointer()
            .child(artwork)
            .child(
                row()
                    .w_full()
                    .flex_1()
                    .px_3()
                    .py_2()
                    .items_center()
                    .justify_between()
                    .gap_2()
                    .bg(rgb(bg))
                    .border_t_1()
                    .border_color(rgb(0xd8e4f1))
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
                    .child(
                        div()
                            .flex_none()
                            .px(px(6.0))
                            .py(px(1.0))
                            .rounded(px(5.0))
                            .bg(Hsla::from(rgb(focus)).opacity(0.12))
                            .text_xs()
                            .font_weight(FontWeight::BOLD)
                            .text_color(rgb(focus))
                            .child(format_tag),
                    ),
            )
            .on_hover(self.on_game_hover(index, cx))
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
            );

        wrap_animated_tile_halo(
            card_inner,
            TileHaloSpec {
                columns,
                tile_radius,
                focus,
                active,
                motion,
                anim_id: ("ds-card-halo", index),
                duration_ms: 1350,
            },
            move |delta| (lerp_rgb(focus_bright, focus, delta), lerp_rgb(focus, focus_glow, delta)),
        )
    }

    fn ds_empty_card_slot(
        &self,
        slot: usize,
        columns: usize,
        library_empty: bool,
        cx: &Context<Self>,
    ) -> Div {
        let style = self.console_component(ThemeComponent::LibraryTile);
        let focus = style.focus.map_or(DS_COBALT, |c| c.0);
        let tile_radius = f32::from(style.radius.unwrap_or(10));
        let inner_r = inner_radius(tile_radius, 3.0).max(6.0);

        let prompt = (library_empty && slot == 0 && self.search.trim().is_empty()).then(|| {
            column()
                .id("ds-insert-card-prompt")
                .w_full()
                .h(px(154.0))
                .rounded(px(inner_r))
                .bg(rgb(DS_SURFACE_BG))
                .border_2()
                .border_color(rgb(focus))
                .items_center()
                .justify_center()
                .gap_2()
                .p_3()
                .cursor_pointer()
                .hover(|view| view.opacity(0.88))
                .child(ds_cartridge_silhouette("NDS", None, focus, true))
                .child(
                    div()
                        .text_sm()
                        .font_weight(FontWeight::SEMIBOLD)
                        .text_color(rgb(DS_INK))
                        .child("Insert DS Card"),
                )
                .child(
                    div()
                        .text_xs()
                        .text_color(rgb(DS_MUTED))
                        .child("Click to add a game folder"),
                )
        });

        let placeholder = column()
            .w_full()
            .h(px(154.0))
            .rounded(px(inner_r))
            .bg(linear_gradient(
                180.0,
                linear_color_stop(rgb(0xdbe6f3), 0.0),
                linear_color_stop(rgb(0xd1deec), 1.0),
            ))
            .border_1()
            .border_color(rgb(DS_BORDER))
            .items_center()
            .justify_center()
            .gap_2()
            .overflow_hidden()
            .child(
                div()
                    .w(px(42.0))
                    .h(px(3.0))
                    .rounded_full()
                    .bg(Hsla::from(rgb(0xffffff)).opacity(0.55)),
            )
            .child(
                div()
                    .text_lg()
                    .font_weight(FontWeight::BOLD)
                    .text_color(rgb(0xa3b7ce))
                    .child("DS"),
            )
            .child(
                div()
                    .w(px(28.0))
                    .h(px(2.0))
                    .rounded_full()
                    .bg(Hsla::from(rgb(0x8fa6c2)).opacity(0.45)),
            );

        self.empty_grid_slot(columns, tile_radius, prompt, placeholder, cx)
    }

    fn ds_list_row(&self, index: usize, cx: &Context<Self>) -> gpui::Stateful<Div> {
        let style = self.console_component(ThemeComponent::LibraryList);
        let selected = self.selected == index;
        let game = &self.entries()[index];
        let bg = if selected {
            style
                .selected_background
                .or(style.background)
                .map_or(DS_SELECTED_BG, |c| c.0)
        } else {
            style.background.map_or(DS_SURFACE_BG, |c| c.0)
        };
        let fg = style.foreground.map_or(DS_INK, |c| c.0);
        let focus = style.focus.map_or(DS_COBALT, |c| c.0);
        let radius = f32::from(style.radius.unwrap_or(10));
        let format_tag = game
            .info
            .format
            .as_deref()
            .map(str::trim)
            .filter(|s| !s.is_empty())
            .unwrap_or("NDS")
            .to_owned();

        let thumb = if let Some(image) = game.cover.clone() {
            rounded_cover_img(image, px(6.0))
                .w(px(44.0))
                .h(px(44.0))
                .flex_none()
                .into_any_element()
        } else {
            div()
                .w(px(44.0))
                .h(px(44.0))
                .flex_none()
                .rounded(px(6.0))
                .bg(rgb(0xe8f0fa))
                .border_1()
                .border_color(rgb(DS_BORDER))
                .flex()
                .items_center()
                .justify_center()
                .text_xs()
                .font_weight(FontWeight::BOLD)
                .text_color(rgb(focus))
                .child(format_tag.clone())
                .into_any_element()
        };

        let trailing = div()
            .flex_none()
            .px_2()
            .py(px(2.0))
            .rounded(px(6.0))
            .bg(Hsla::from(rgb(focus)).opacity(0.12))
            .text_xs()
            .font_weight(FontWeight::BOLD)
            .text_color(rgb(focus))
            .child(format_tag)
            .into_any_element();

        self.styled_list_row(
            ListRowSpec {
                id_prefix: "ds-row",
                index,
                min_h: 56.0 + f32::from(style.padding.unwrap_or(0)),
                radius,
                bg,
                fg,
                subtitle_color: DS_MUTED,
                focus,
                hover_border: false,
                hover_opacity: 0.90,
                click_mode: ItemClickMode::Details,
            },
            Some(thumb),
            Some(trailing),
            cx,
        )
    }

    pub(super) fn ds_footer(&self, window: &Window, cx: &Context<Self>) -> Div {
        let shell_style = self.console_component(ThemeComponent::Shell);
        let toolbar_style = self.console_component(ThemeComponent::Toolbar);
        let shell_bg = shell_style.background.map_or(DS_SHELL_BG, |c| c.0);
        let shell_fg = shell_style.foreground.map_or(DS_INK, |c| c.0);
        let accent = toolbar_style.focus.map_or(DS_COBALT, |c| c.0);
        let dock_top = if shell_bg == DS_SHELL_BG {
            0xedf4fc
        } else {
            lerp_rgb(shell_bg, 0xffffff, 0.08)
        };
        let dock_bottom = if shell_bg == DS_SHELL_BG {
            DS_SHELL_BG_BOTTOM
        } else {
            lerp_rgb(shell_bg, 0x000000, 0.06)
        };
        let sub_color = if shell_fg == DS_INK {
            DS_MUTED
        } else {
            lerp_rgb(shell_fg, shell_bg, 0.30)
        };

        let ds_settings_btn = self
            .scoped_console_button(
                "ds-deck",
                Target::Shortcut(ComponentId::Settings),
                "DS",
                ThemeComponent::Toolbar,
                false,
                cx,
            )
            .px_4()
            .py_2()
            .rounded_full()
            .justify_center()
            .font_weight(FontWeight::BOLD)
            .border_2()
            .border_color(if self.target == Target::Shortcut(ComponentId::Settings) {
                rgb(accent)
            } else {
                rgb(DS_BORDER)
            });

        let left_cluster = row()
            .items_center()
            .gap_3()
            .child(ds_settings_btn)
            .child(
                div()
                    .px_2()
                    .py(px(2.0))
                    .rounded(px(6.0))
                    .bg(Hsla::from(rgb(accent)).opacity(0.10))
                    .border_1()
                    .border_color(rgb(DS_BORDER))
                    .text_xs()
                    .font_weight(FontWeight::SEMIBOLD)
                    .text_color(rgb(sub_color))
                    .child("NTR-001"),
            );

        self.console_deck_footer(
            ConsoleDeckSpec {
                scope: "ds-deck",
                default_title: "Nintendo DS System Menu",
                play_label: "Play",
                controller_hint: "A  Launch · LB / RB  System · B  Back",
                keyboard_hint: "Enter  Launch · PgUp / PgDn  System · Esc  Back",
                prefer_game_summary: false,
                top_line_color: accent,
                grad_top: dock_top,
                grad_bottom: dock_bottom,
                title_color: shell_fg,
                sub_color,
                message_color: shell_fg,
            },
            left_cluster,
            window,
            cx,
        )
    }
}

fn ds_dual_screen_emblem(accent: u32) -> Div {
    let highlight = if accent == DS_COBALT {
        DS_COBALT_BRIGHT
    } else {
        lerp_rgb(accent, 0xffffff, 0.25)
    };
    column()
        .items_center()
        .gap(px(2.0))
        .child(
            div()
                .w(px(20.0))
                .h(px(11.0))
                .rounded(px(3.0))
                .bg(linear_gradient(
                    135.0,
                    linear_color_stop(rgb(highlight), 0.0),
                    linear_color_stop(rgb(accent), 1.0),
                ))
                .border_1()
                .border_color(rgb(accent)),
        )
        .child(
            div()
                .w(px(20.0))
                .h(px(11.0))
                .rounded(px(3.0))
                .bg(rgb(DS_SURFACE_BG))
                .border_1()
                .border_color(rgb(0x9cb3cd)),
        )
}

fn ds_status_indicators(accent: u32) -> Div {
    let wifi_bars = row()
        .items_end()
        .gap(px(2.0))
        .h(px(12.0))
        .child(
            div()
                .w(px(3.0))
                .h(px(5.0))
                .rounded(px(1.0))
                .bg(rgb(accent)),
        )
        .child(
            div()
                .w(px(3.0))
                .h(px(8.0))
                .rounded(px(1.0))
                .bg(rgb(if accent == DS_COBALT {
                    DS_COBALT_BRIGHT
                } else {
                    lerp_rgb(accent, 0xffffff, 0.20)
                })),
        )
        .child(
            div()
                .w(px(3.0))
                .h(px(11.0))
                .rounded(px(1.0))
                .bg(rgb(0xa3b9d2)),
        );

    let battery = row()
        .items_center()
        .gap(px(1.0))
        .child(
            row()
                .w(px(20.0))
                .h(px(11.0))
                .p(px(2.0))
                .gap(px(1.0))
                .rounded(px(3.0))
                .bg(rgb(DS_SURFACE_BG))
                .border_1()
                .border_color(rgb(0x8fa6c2))
                .child(div().flex_1().h_full().rounded(px(1.0)).bg(rgb(0x2fa866)))
                .child(div().flex_1().h_full().rounded(px(1.0)).bg(rgb(0x2fa866)))
                .child(div().flex_1().h_full().rounded(px(1.0)).bg(rgb(0x2fa866))),
        )
        .child(
            div()
                .w(px(2.0))
                .h(px(5.0))
                .rounded(px(1.0))
                .bg(rgb(0x8fa6c2)),
        );

    row()
        .items_center()
        .gap(px(8.0))
        .pl(px(4.0))
        .child(wifi_bars)
        .child(battery)
}

fn ds_hinge_divider(accent: u32) -> Div {
    row()
        .flex_none()
        .w_full()
        .h(px(6.0))
        .px_3()
        .rounded_full()
        .items_center()
        .justify_between()
        .bg(linear_gradient(
            180.0,
            linear_color_stop(rgb(0xedf4fc), 0.0),
            linear_color_stop(rgb(0xb8c9dd), 1.0),
        ))
        .border_1()
        .border_color(rgb(DS_BORDER))
        .child(
            row()
                .items_center()
                .gap(px(3.0))
                .child(div().size(px(3.0)).rounded_full().bg(rgb(0x8ea6c2)))
                .child(div().size(px(3.0)).rounded_full().bg(rgb(0x8ea6c2))),
        )
        .child(
            div()
                .w(px(64.0))
                .h(px(4.0))
                .rounded_full()
                .bg(rgb(0x9fb4cc)),
        )
        .child(
            row()
                .items_center()
                .gap(px(4.0))
                .child(div().size(px(4.0)).rounded_full().bg(rgb(accent)))
                .child(div().size(px(4.0)).rounded_full().bg(rgb(0x34b86a))),
        )
}

fn ds_cartridge_silhouette(
    format_badge: &str,
    product_code: Option<&str>,
    accent: u32,
    populated: bool,
) -> Div {
    let body_bg = if populated { 0x3a4759 } else { 0x9aaec6 };
    let body_border = if populated { 0x263242 } else { 0x859cb7 };
    let label_bg = if populated { DS_SURFACE_BG } else { 0xe5eef8 };
    let badge_text = format_badge.to_owned();
    let code_text = product_code
        .map(str::trim)
        .filter(|s| !s.is_empty())
        .map(str::to_owned);

    column()
        .relative()
        .w(px(58.0))
        .h(px(62.0))
        .rounded(px(7.0))
        .bg(rgb(body_bg))
        .border_1()
        .border_color(rgb(body_border))
        .p(px(5.0))
        .justify_between()
        // Top-right corner notch characteristic of Nintendo DS Game Cards.
        .child(
            div()
                .absolute()
                .top_0()
                .right_0()
                .w(px(9.0))
                .h(px(9.0))
                .rounded_b(px(3.0))
                .bg(rgb(if populated { 0x263242 } else { 0x859cb7 })),
        )
        // Subtle cartridge grip bar at top.
        .child(
            div()
                .w(px(34.0))
                .h(px(3.0))
                .rounded_full()
                .bg(Hsla::from(rgb(0xffffff)).opacity(0.28)),
        )
        // Printed label sticker inside the Game Card.
        .child(
            column()
                .w_full()
                .flex_1()
                .mt(px(4.0))
                .rounded(px(4.0))
                .overflow_hidden()
                .bg(rgb(label_bg))
                .border_1()
                .border_color(rgb(DS_BORDER))
                .child(div().w_full().h(px(5.0)).bg(rgb(accent)))
                .child(
                    column()
                        .flex_1()
                        .items_center()
                        .justify_center()
                        .px(px(2.0))
                        .child(
                            div()
                                .text_xs()
                                .font_weight(FontWeight::BOLD)
                                .text_color(rgb(if populated { DS_INK } else { DS_MUTED }))
                                .truncate()
                                .child(badge_text),
                        )
                        .when_some(code_text, |col, code| {
                            col.child(
                                div()
                                    .text_size(px(8.0))
                                    .text_color(rgb(DS_MUTED))
                                    .truncate()
                                    .child(code),
                            )
                        }),
                ),
        )
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn ds_grid_columns_scale_with_viewport_width() {
        assert_eq!(ds_columns(1280.0), 5);
        assert_eq!(ds_columns(1100.0), 5);
        assert_eq!(ds_columns(1099.0), 4);
        assert_eq!(ds_columns(820.0), 4);
        assert_eq!(ds_columns(819.0), 3);
        assert_eq!(ds_columns(580.0), 3);
        assert_eq!(ds_columns(579.0), 2);
        assert_eq!(ds_columns(320.0), 2);
    }

    #[test]
    fn ds_card_slot_count_pads_to_minimum_two_rows_and_full_row_multiples() {
        assert_eq!(ds_card_slot_count(0, 5), 10);
        assert_eq!(ds_card_slot_count(1, 5), 10);
        assert_eq!(ds_card_slot_count(10, 5), 10);
        assert_eq!(ds_card_slot_count(11, 5), 15);
        assert_eq!(ds_card_slot_count(0, 4), 8);
        assert_eq!(ds_card_slot_count(9, 4), 12);
        assert_eq!(ds_card_slot_count(5, 3), 6);
        assert_eq!(ds_card_slot_count(7, 3), 9);
        assert_eq!(ds_card_slot_count(0, 0), 2);
        assert_eq!(ds_card_slot_count(3, 0), 3);
    }
}
