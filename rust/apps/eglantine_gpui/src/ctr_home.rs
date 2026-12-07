// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

use eglantine_gpui::{
    library::LibraryEntry,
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

const CTR_BG_TOP: u32 = 0xf2eee8;
const CTR_BG_BOTTOM: u32 = 0xe8e1d7;
const CTR_TILE_BG: u32 = 0xfffdf7;
const CTR_TILE_SELECTED_BG: u32 = 0xf8e9ec;
const CTR_STAGE_BG: u32 = 0xfaf6f0;
const CTR_STAGE_WELL_BG: u32 = 0xefe8df;
const CTR_TOUCH_WELL_BG: u32 = 0xe9e2d8;
const CTR_EMPTY_SLOT_BG: u32 = 0xe1d9ce;
const CTR_BORDER: u32 = 0xdbd2c6;
const CTR_CRIMSON: u32 = 0x94263b;
const CTR_FLAME: u32 = 0xbf314d;
const CTR_3D_TEAL: u32 = 0x1e9aa8;
const CTR_INK: u32 = 0x43292f;
const CTR_MUTED_INK: u32 = 0x6f545b;

pub(crate) fn ctr_columns(width: f32) -> usize {
    responsive_columns(width, &[(1160.0, 6), (920.0, 5), (680.0, 4)], 3)
}

#[cfg(test)]
pub(crate) fn ctr_slot_count(game_count: usize, columns: usize) -> usize {
    super::console_views::slot_count(game_count, columns, 2)
}

fn ctr_format_label(game: &LibraryEntry) -> String {
    game.info
        .format
        .as_deref()
        .map(str::trim)
        .filter(|fmt| !fmt.is_empty())
        .map(str::to_ascii_uppercase)
        .or_else(|| {
            game.path
                .extension()
                .and_then(|ext| ext.to_str())
                .map(str::trim)
                .filter(|ext| !ext.is_empty())
                .map(str::to_ascii_uppercase)
        })
        .unwrap_or_else(|| "3DS".to_owned())
}

fn ctr_focus_pulse_end(focus: u32) -> u32 {
    if focus == CTR_CRIMSON {
        CTR_FLAME
    } else {
        lerp_rgb(focus, 0xffffff, 0.22)
    }
}

impl Shell {
    pub(super) fn ctr_view(&self, window: &Window, cx: &Context<Self>) -> Div {
        let theme = &self.appearance.package().theme.style;
        let shell_style = self.console_component(ThemeComponent::Shell);
        let toolbar_style = self.console_component(ThemeComponent::Toolbar);
        let tile_style = self.console_component(ThemeComponent::LibraryTile);
        let shell_bg = shell_style.background.map_or(CTR_BG_TOP, |c| c.0);
        let bg_bottom = if shell_bg == CTR_BG_TOP {
            CTR_BG_BOTTOM
        } else {
            lerp_rgb(shell_bg, 0x000000, 0.04)
        };
        let fg = shell_style.foreground.map_or(CTR_INK, |c| c.0);
        let accent = tile_style
            .focus
            .or(toolbar_style.focus)
            .map_or(CTR_CRIMSON, |c| c.0);
        let layout = self.console_layout().unwrap_or(LibraryLayout::Grid);
        let viewport_width = f32::from(window.viewport_size().width);
        let columns = if layout == LibraryLayout::Grid {
            ctr_columns(viewport_width)
        } else {
            1
        };

        let stacked_emblem = column()
            .items_center()
            .justify_center()
            .gap(px(2.0))
            .child(
                div()
                    .w(px(22.0))
                    .h(px(12.0))
                    .rounded(px(3.0))
                    .bg(rgb(accent))
                    .p(px(2.0))
                    .child(div().size_full().rounded(px(1.5)).bg(rgb(CTR_TILE_BG))),
            )
            .child(
                div()
                    .w(px(16.0))
                    .h(px(10.0))
                    .rounded(px(2.5))
                    .bg(rgb(accent))
                    .p(px(2.0))
                    .child(div().size_full().rounded(px(1.0)).bg(rgb(0xf6e4e7))),
            );

        let depth_3d_pip = row()
            .items_center()
            .gap(px(4.0))
            .px_2()
            .py(px(2.0))
            .rounded_full()
            .bg(Hsla::from(rgb(CTR_3D_TEAL)).opacity(0.14))
            .border_1()
            .border_color(Hsla::from(rgb(CTR_3D_TEAL)).opacity(0.45))
            .child(div().size(px(6.0)).rounded_full().bg(rgb(CTR_3D_TEAL)))
            .child(
                div()
                    .text_xs()
                    .font_weight(FontWeight::BOLD)
                    .text_color(rgb(CTR_3D_TEAL))
                    .child("3D"),
            );

        let ctr_mark = row()
            .items_center()
            .gap_2()
            .pr_2()
            .child(stacked_emblem)
            .child(
                div()
                    .text_base()
                    .font_weight(FontWeight::BOLD)
                    .text_color(rgb(fg))
                    .child("Nintendo 3DS"),
            )
            .child(depth_3d_pip);

        let tools = self.console_toolbar(
            ToolbarSpec {
                search_placeholder: "Search 3DS",
                singular_noun: "title",
                plural_noun: "titles",
                count_bg: rgb(CTR_TILE_BG),
                count_bg_alpha: None,
                count_border: CTR_BORDER,
                count_border_alpha: None,
                count_fg: fg,
                include_cover_button: true,
                solid_bg: false,
                bg_opacity: 0.68,
                border_color: Some((CTR_BORDER, 1.0)),
                radius: 14.0,
                uniform_pad: false,
            },
            Some(ctr_mark),
            cx,
        );

        let touch_well_bg = if shell_bg == CTR_BG_TOP {
            CTR_TOUCH_WELL_BG
        } else {
            lerp_rgb(shell_bg, 0x000000, 0.05)
        };
        let list_style = self.console_component(ThemeComponent::LibraryList);
        let browse = self.console_collection(
            layout,
            CollectionSpec {
                grid_id: "console-games",
                list_id: "ctr-games-list",
                columns,
                min_rows: 2,
                list_bg: list_style.background.map_or(CTR_TILE_BG, |c| c.0),
                list_bg_alpha: None,
                list_radius: f32::from(list_style.radius.unwrap_or(16)),
                list_border: CTR_BORDER,
                list_border_alpha: None,
                list_fg: list_style.foreground.unwrap_or(theme.foreground).0,
                empty_filtered: "No Nintendo 3DS titles match your search.",
                empty_unfiltered: "Add a folder with .3dsx, .3ds, .cci, or .cxi titles, or choose Open file.",
                preview_scope: "ctr-preview",
                preview_height_cap: 0.45,
                touch_well: Some((touch_well_bg, CTR_BORDER, CTR_INK)),
            },
            window,
            cx,
            CollectionRenderers {
                tile: |shell, index, cols, cx| shell.ctr_tile_card(index, cols, cx).into_any_element(),
                empty_slot: |shell, slot, cols, empty, cx| {
                    shell.ctr_empty_slot(slot, cols, empty, cx).into_any_element()
                },
                list_row: |shell, index, cx| shell.ctr_list_row(index, cx).into_any_element(),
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
                    linear_color_stop(rgb(bg_bottom), 1.0),
                ))
            })
            .child(self.console_rail(cx))
            .child(tools)
            .child(self.ctr_top_screen_banner())
            .child(browse)
    }

    fn ctr_top_screen_banner(&self) -> Div {
        let preview_style = self.console_component(ThemeComponent::Preview);
        let stage_bg = preview_style.background.map_or(CTR_STAGE_BG, |c| c.0);
        let stage_well = preview_style
            .selected_background
            .map_or(CTR_STAGE_WELL_BG, |c| c.0);
        let stage_fg = preview_style.foreground.map_or(CTR_INK, |c| c.0);
        let accent = preview_style.focus.map_or(CTR_CRIMSON, |c| c.0);
        let accent_hi = ctr_focus_pulse_end(accent);
        let radius = f32::from(preview_style.radius.unwrap_or(16)).max(12.0);

        let stage_body = if let Some(game) = self.active_game() {
            let format_label = ctr_format_label(game);
            let summary = game.info.summary_line(game.console);
            let program_id = game
                .program_id
                .as_deref()
                .map(str::trim)
                .filter(|id| !id.is_empty())
                .map(str::to_ascii_uppercase);
            let file_size = game
                .info
                .file_size
                .filter(|&bytes| bytes > 0)
                .map(GameInfo::format_file_size);

            let artwork = if let Some(cover) = game.cover.clone() {
                div()
                    .relative()
                    .w(px(118.0))
                    .h(px(76.0))
                    .flex_none()
                    .rounded(px(12.0))
                    .overflow_hidden()
                    .bg(rgb(stage_well))
                    .border_1()
                    .border_color(rgb(CTR_BORDER))
                    .child(
                        rounded_cover_img(cover, px(11.0))
                            .absolute()
                            .size_full()
                            .left_0()
                            .top_0(),
                    )
                    .child(
                        div()
                            .absolute()
                            .top_0()
                            .left_0()
                            .w_full()
                            .h(px(22.0))
                            .bg(linear_gradient(
                                180.0,
                                linear_color_stop(Hsla::from(rgb(0xffffff)).opacity(0.32), 0.0),
                                linear_color_stop(Hsla::from(rgb(0xffffff)).opacity(0.0), 1.0),
                            )),
                    )
            } else {
                div()
                    .flex_none()
                    .flex()
                    .items_center()
                    .justify_center()
                    .px_2()
                    .child(self.ctr_game_card_graphic(&format_label, accent, true))
            };

            let tag_pill = |label: String, highlighted: bool| {
                div()
                    .flex_none()
                    .px_2()
                    .py(px(2.0))
                    .rounded_full()
                    .bg(rgb(if highlighted { 0xf6e4e7 } else { stage_well }))
                    .border_1()
                    .border_color(if highlighted {
                        Hsla::from(rgb(accent)).opacity(0.35)
                    } else {
                        rgb(CTR_BORDER).into()
                    })
                    .text_xs()
                    .font_weight(if highlighted {
                        FontWeight::BOLD
                    } else {
                        FontWeight::SEMIBOLD
                    })
                    .text_color(rgb(if highlighted { accent } else { CTR_MUTED_INK }))
                    .child(label)
            };

            row()
                .relative()
                .w_full()
                .px_4()
                .py_3()
                .items_center()
                .gap_4()
                .child(artwork)
                .child(
                    column()
                        .flex_1()
                        .min_w_0()
                        .gap_1()
                        .child(
                            div()
                                .text_lg()
                                .font_weight(FontWeight::BOLD)
                                .text_color(rgb(stage_fg))
                                .truncate()
                                .child(game.title.clone()),
                        )
                        .when_some(summary, |col, line| {
                            col.child(
                                div()
                                    .text_xs()
                                    .text_color(rgb(CTR_MUTED_INK))
                                    .truncate()
                                    .child(line),
                            )
                        })
                        .child(
                            row()
                                .flex_wrap()
                                .items_center()
                                .gap_2()
                                .pt_1()
                                .child(tag_pill(format_label, true))
                                .when_some(program_id, |r, id| {
                                    r.child(tag_pill(format!("ID {id}"), false))
                                })
                                .when_some(file_size, |r, size| r.child(tag_pill(size, false))),
                        ),
                )
        } else {
            let heading = if !self.search.trim().is_empty() {
                "No Nintendo 3DS titles match your search"
            } else {
                "Insert a Nintendo 3DS Game Card"
            };
            row()
                .relative()
                .w_full()
                .px_4()
                .py_3()
                .items_center()
                .gap_4()
                .child(
                    div()
                        .flex_none()
                        .flex()
                        .items_center()
                        .justify_center()
                        .px_2()
                        .child(self.ctr_game_card_graphic("3DS", CTR_MUTED_INK, true)),
                )
                .child(
                    column()
                        .flex_1()
                        .min_w_0()
                        .gap_1()
                        .child(
                            div()
                                .text_lg()
                                .font_weight(FontWeight::BOLD)
                                .text_color(rgb(stage_fg))
                                .truncate()
                                .child(heading),
                        )
                        .child(
                            div()
                                .text_xs()
                                .text_color(rgb(CTR_MUTED_INK))
                                .child("Add a folder with .3dsx, .3ds, .cci, or .cxi titles, or choose Open file."),
                        ),
                )
        };

        top_screen_stage(stage_bg, CTR_BORDER, radius, accent, accent_hi, true, stage_body)
    }

    fn ctr_game_card_graphic(&self, format_label: &str, accent: u32, large: bool) -> Div {
        let (body_w, body_h, pad, strip_h, tab_w, tab_h, tab_pad_top) = if large {
            (66.0, 68.0, 5.0, 7.0, 7.0, 14.0, 7.0)
        } else {
            (54.0, 56.0, 4.0, 6.0, 6.0, 12.0, 6.0)
        };

        let label = format_label.to_owned();

        row()
            .items_start()
            .child(
                column()
                    .w(px(body_w))
                    .h(px(body_h))
                    .rounded(px(8.0))
                    .bg(linear_gradient(
                        160.0,
                        linear_color_stop(rgb(CTR_TILE_BG), 0.0),
                        linear_color_stop(rgb(0xeae2d7), 1.0),
                    ))
                    .border_1()
                    .border_color(rgb(0xcbc0b2))
                    .p(px(pad))
                    .justify_between()
                    .child(
                        column()
                            .flex_1()
                            .w_full()
                            .rounded(px(5.0))
                            .bg(rgb(0xffffff))
                            .border_1()
                            .border_color(rgb(CTR_BORDER))
                            .overflow_hidden()
                            .child(div().w_full().h(px(strip_h)).bg(rgb(accent)))
                            .child(
                                div()
                                    .flex_1()
                                    .flex()
                                    .items_center()
                                    .justify_center()
                                    .px(px(2.0))
                                    .text_xs()
                                    .font_weight(FontWeight::BOLD)
                                    .text_color(rgb(accent))
                                    .truncate()
                                    .child(label),
                            ),
                    )
                    .child(
                        row()
                            .w_full()
                            .justify_center()
                            .pt(px(3.0))
                            .child(div().w(px(12.0)).h(px(2.0)).rounded_full().bg(rgb(0xcbc0b2))),
                    ),
            )
            .child(
                column().pt(px(tab_pad_top)).child(
                    div()
                        .w(px(tab_w))
                        .h(px(tab_h))
                        .rounded(px(2.5))
                        .bg(rgb(0xeae2d7))
                        .border_t_1()
                        .border_r_1()
                        .border_b_1()
                        .border_color(rgb(0xcbc0b2)),
                ),
            )
    }

    fn ctr_tile_card(&self, index: usize, columns: usize, cx: &Context<Self>) -> Div {
        let style = self.console_component(ThemeComponent::LibraryTile);
        let game = &self.entries()[index];
        let selected = self.selected == index;
        let hovered = self.hovered_game == Some(index);
        let active = selected || hovered;
        let bg = if selected {
            style
                .selected_background
                .or(style.background)
                .map_or(CTR_TILE_SELECTED_BG, |c| c.0)
        } else {
            style.background.map_or(CTR_TILE_BG, |c| c.0)
        };
        let fg = style.foreground.map_or(CTR_INK, |c| c.0);
        let focus = style.focus.map_or(CTR_CRIMSON, |c| c.0);
        let pulse_end = ctr_focus_pulse_end(focus);
        let tile_radius = f32::from(style.radius.unwrap_or(14));
        let inner_r = inner_radius(tile_radius, 3.0).max(8.0);
        let motion = self.motion_ms();
        let format_label = ctr_format_label(game);

        let mut icon_stage = div()
            .relative()
            .h(px(88.0))
            .w_full()
            .overflow_hidden()
            .bg(rgb(0xf4efe7))
            .flex()
            .items_center()
            .justify_center();

        if let Some(cover) = game.cover.clone() {
            icon_stage = icon_stage.child(
                rounded_cover_img(cover, px(inner_r))
                    .absolute()
                    .size_full()
                    .left_0()
                    .top_0(),
            );
        } else {
            icon_stage = icon_stage.child(self.ctr_game_card_graphic(&format_label, focus, false));
        }

        icon_stage = icon_stage.child(
            div()
                .absolute()
                .top_0()
                .left_0()
                .w_full()
                .h(px(26.0))
                .bg(linear_gradient(
                    180.0,
                    linear_color_stop(Hsla::from(rgb(0xffffff)).opacity(0.42), 0.0),
                    linear_color_stop(Hsla::from(rgb(0xffffff)).opacity(0.0), 1.0),
                )),
        );

        let card_inner = column()
            .id(("ctr-tile", index))
            .w_full()
            .overflow_hidden()
            .rounded(px(inner_r))
            .bg(rgb(bg))
            .border_1()
            .border_color(rgb(if active { focus } else { CTR_BORDER }))
            .cursor_pointer()
            .child(icon_stage)
            .child(
                div()
                    .w_full()
                    .px_2()
                    .py(px(6.0))
                    .bg(rgb(bg))
                    .border_t_1()
                    .border_color(rgb(0xe8dfd4))
                    .child(
                        div()
                            .min_w_0()
                            .w_full()
                            .truncate()
                            .text_xs()
                            .font_weight(FontWeight::SEMIBOLD)
                            .text_color(rgb(fg))
                            .child(game.title.clone()),
                    ),
            )
            .on_hover(self.on_game_hover(index, cx))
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
            );

        wrap_animated_tile_halo(
            card_inner,
            TileHaloSpec {
                columns,
                tile_radius,
                focus,
                active,
                motion,
                anim_id: ("ctr-tile-halo", index),
                duration_ms: 1400,
            },
            move |delta| (lerp_rgb(focus, pulse_end, delta), lerp_rgb(pulse_end, focus, delta)),
        )
    }

    fn ctr_empty_slot(
        &self,
        slot: usize,
        columns: usize,
        library_empty: bool,
        cx: &Context<Self>,
    ) -> Div {
        let style = self.console_component(ThemeComponent::LibraryTile);
        let focus = style.focus.map_or(CTR_CRIMSON, |c| c.0);
        let fg = style.foreground.map_or(CTR_INK, |c| c.0);
        let tile_radius = f32::from(style.radius.unwrap_or(14));
        let inner_r = inner_radius(tile_radius, 3.0).max(8.0);

        let prompt = (library_empty && slot == 0).then(|| {
            column()
                .id("ctr-add-titles-prompt")
                .w_full()
                .h(px(118.0))
                .rounded(px(inner_r))
                .bg(rgb(CTR_TILE_BG))
                .border_2()
                .border_color(rgb(focus))
                .items_center()
                .justify_center()
                .gap_1()
                .p_3()
                .cursor_pointer()
                .hover(|view| view.opacity(0.88))
                .child(
                    div()
                        .size(px(34.0))
                        .rounded(px(10.0))
                        .bg(rgb(0xf6e4e7))
                        .border_1()
                        .border_color(Hsla::from(rgb(focus)).opacity(0.45))
                        .flex()
                        .items_center()
                        .justify_center()
                        .text_lg()
                        .font_weight(FontWeight::BOLD)
                        .text_color(rgb(focus))
                        .child("+"),
                )
                .child(
                    div()
                        .text_xs()
                        .font_weight(FontWeight::BOLD)
                        .text_color(rgb(fg))
                        .truncate()
                        .child("Add 3DS Titles"),
                )
                .child(
                    div()
                        .text_xs()
                        .text_color(rgb(CTR_MUTED_INK))
                        .truncate()
                        .child("Click to add a folder"),
                )
        });

        let placeholder = column()
            .w_full()
            .h(px(118.0))
            .rounded(px(inner_r))
            .bg(rgb(CTR_EMPTY_SLOT_BG))
            .border_1()
            .border_color(rgb(CTR_BORDER))
            .items_center()
            .justify_center()
            .overflow_hidden()
            .child(
                div()
                    .size(px(48.0))
                    .rounded(px(10.0))
                    .border_1()
                    .border_color(Hsla::from(rgb(CTR_INK)).opacity(0.10))
                    .bg(Hsla::from(rgb(0xffffff)).opacity(0.24))
                    .flex()
                    .items_center()
                    .justify_center()
                    .child(
                        div()
                            .text_sm()
                            .font_weight(FontWeight::BOLD)
                            .text_color(rgb(0xb5a99c))
                            .child("3DS"),
                    ),
            );

        self.empty_grid_slot(columns, tile_radius, prompt, placeholder, cx)
    }

    fn ctr_list_row(&self, index: usize, cx: &Context<Self>) -> gpui::Stateful<Div> {
        let style = self.console_component(ThemeComponent::LibraryList);
        let selected = self.selected == index;
        let game = &self.entries()[index];
        let format_label = ctr_format_label(game);
        let bg = if selected {
            style
                .selected_background
                .or(style.background)
                .map_or(CTR_TILE_SELECTED_BG, |c| c.0)
        } else {
            style.background.map_or(CTR_TILE_BG, |c| c.0)
        };
        let fg = style.foreground.map_or(CTR_INK, |c| c.0);
        let focus = style.focus.map_or(CTR_CRIMSON, |c| c.0);
        let radius = f32::from(style.radius.unwrap_or(12));

        let thumb = game.cover.clone().map(|image| {
            rounded_cover_img(image, px(6.0))
                .w(px(56.0))
                .h(px(40.0))
                .flex_none()
                .into_any_element()
        });
        let trailing = div()
            .flex_none()
            .px_2()
            .py(px(1.0))
            .rounded_full()
            .bg(rgb(0xf6e4e7))
            .text_xs()
            .font_weight(FontWeight::BOLD)
            .text_color(rgb(focus))
            .child(format_label)
            .into_any_element();

        self.styled_list_row(
            ListRowSpec {
                id_prefix: "ctr-row",
                index,
                min_h: 54.0 + f32::from(style.padding.unwrap_or(0)),
                radius,
                bg,
                fg,
                subtitle_color: CTR_MUTED_INK,
                focus,
                hover_border: false,
                hover_opacity: 0.90,
                click_mode: ItemClickMode::PlayOnDouble,
            },
            thumb,
            Some(trailing),
            cx,
        )
    }

    pub(super) fn ctr_footer(&self, window: &Window, cx: &Context<Self>) -> Div {
        let shell_style = self.console_component(ThemeComponent::Shell);
        let tile_style = self.console_component(ThemeComponent::LibraryTile);
        let shell_fg = shell_style.foreground.map_or(CTR_INK, |c| c.0);
        let focus = tile_style.focus.map_or(CTR_CRIMSON, |c| c.0);

        let home_button = self
            .scoped_console_button(
                "ctr-deck",
                Target::Shortcut(ComponentId::Settings),
                "HOME",
                ThemeComponent::Toolbar,
                false,
                cx,
            )
            .size(px(52.0))
            .px(px(4.0))
            .rounded_full()
            .justify_center()
            .text_xs()
            .font_weight(FontWeight::BOLD)
            .border_2()
            .border_color(if self.target == Target::Shortcut(ComponentId::Settings) {
                rgb(focus)
            } else {
                rgb(0xcbc0b2)
            });

        let left_deck = row()
            .items_center()
            .gap_3()
            .child(home_button)
            .child(
                div()
                    .px_2()
                    .py(px(2.0))
                    .rounded_full()
                    .bg(Hsla::from(rgb(CTR_INK)).opacity(0.07))
                    .border_1()
                    .border_color(rgb(CTR_BORDER))
                    .text_xs()
                    .font_weight(FontWeight::SEMIBOLD)
                    .text_color(rgb(CTR_MUTED_INK))
                    .child("CTR-001"),
            );

        self.console_deck_footer(
            ConsoleDeckSpec {
                scope: "ctr-deck",
                default_title: "Nintendo 3DS HOME Menu",
                play_label: "Open",
                controller_hint: "A  Open · LB / RB  System · B  Back",
                keyboard_hint: "Enter  Open · PgUp / PgDn  System · Esc  Back",
                prefer_game_summary: false,
                top_line_color: focus,
                grad_top: 0xf6f2ec,
                grad_bottom: 0xe6dfd4,
                title_color: shell_fg,
                sub_color: CTR_MUTED_INK,
                message_color: shell_fg,
            },
            left_deck,
            window,
            cx,
        )
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn ctr_grid_columns_and_slot_padding() {
        assert_eq!(ctr_columns(1280.0), 6);
        assert_eq!(ctr_columns(1160.0), 6);
        assert_eq!(ctr_columns(1159.0), 5);
        assert_eq!(ctr_columns(920.0), 5);
        assert_eq!(ctr_columns(919.0), 4);
        assert_eq!(ctr_columns(680.0), 4);
        assert_eq!(ctr_columns(679.0), 3);

        assert_eq!(ctr_slot_count(0, 6), 12);
        assert_eq!(ctr_slot_count(1, 6), 12);
        assert_eq!(ctr_slot_count(12, 6), 12);
        assert_eq!(ctr_slot_count(13, 6), 18);
        assert_eq!(ctr_slot_count(5, 4), 8);
        assert_eq!(ctr_slot_count(9, 4), 12);
        assert_eq!(ctr_slot_count(0, 0), 2);
    }
}
