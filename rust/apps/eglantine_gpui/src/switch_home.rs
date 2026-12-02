// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

use std::time::Duration;

use eglantine_gpui::{
    emulator_config::EmulatorSetting,
    library::LibraryEntry,
    theme::{ComponentId, ThemeComponent},
};
use eglantine_library::ConsoleId;
use gpui::{
    Animation, AnimationExt, Background, Context, Div, FontWeight, Hsla, MouseButton, ObjectFit,
    SharedString, Stateful, Window, bounce, div, ease_in_out, img, linear_color_stop,
    linear_gradient, prelude::*, px, rgb,
};

use super::rounded_image::{inner_radius, rounded_cover_img};
use super::{Shell, Target, column, row, shortcut_label};
use crate::shell::{Overlay, Screen};

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub(crate) enum SwitchHardware {
    Switch1,
    Switch2,
}

impl SwitchHardware {
    const fn accent_rgb(self) -> u32 {
        match self {
            Self::Switch1 => 0x2db4ea,
            Self::Switch2 => 0x60c5ff,
        }
    }

    const fn inner_bezel_rgb(self) -> u32 {
        match self {
            Self::Switch1 => 0x2d2d2d,
            Self::Switch2 => 0x181a20,
        }
    }

    const fn label(self) -> &'static str {
        match self {
            Self::Switch1 => "Nintendo Switch",
            Self::Switch2 => "Nintendo Switch 2",
        }
    }

    const fn default_tile_radius(self) -> u16 {
        match self {
            Self::Switch1 => 4,
            Self::Switch2 => 18,
        }
    }
}

impl Shell {
    pub(crate) fn switch_hardware(&self) -> Option<SwitchHardware> {
        match self.console {
            Some(ConsoleId::Switch) => Some(SwitchHardware::Switch1),
            Some(ConsoleId::Switch2) | None => Some(SwitchHardware::Switch2),
            _ => None,
        }
    }

    pub(crate) fn switch_dock_targets(&self) -> Vec<Target> {
        let shortcuts = &self.appearance.package().theme.layout.home_shortcuts;
        let mut targets = Vec::with_capacity(shortcuts.len() + 3);
        if shortcuts.contains(&ComponentId::Library) {
            targets.push(Target::Shortcut(ComponentId::Library));
        }
        targets.push(Target::AddFolder);
        targets.push(Target::OpenGame);
        for &component in shortcuts {
            if component != ComponentId::Library {
                targets.push(Target::Shortcut(component));
            }
        }
        if self.hidden_shortcuts().next().is_some() {
            targets.push(Target::More);
        }
        targets
    }

    pub(super) fn switch_header(
        &self,
        hw: SwitchHardware,
        window: &Window,
        cx: &Context<Self>,
    ) -> Div {
        let shell_style = self.console_component(ThemeComponent::Shell);
        let theme_style = &self.appearance.package().theme.style;
        let fg = shell_style.foreground.unwrap_or(theme_style.foreground).0;
        let muted = theme_style.muted.0;
        let console_mode = self
            .settings
            .as_ref()
            .map_or("Handheld", |config| config.value(EmulatorSetting::ConsoleMode));
        let controller_label = if self.controller_name.is_some() {
            "Controller paired"
        } else {
            "Keyboard & Mouse"
        };

        let profile_badge = div()
            .size(px(44.0))
            .rounded_full()
            .flex()
            .items_center()
            .justify_center()
            .bg(rgb(match hw {
                SwitchHardware::Switch1 => 0x3a3a3a,
                SwitchHardware::Switch2 => 0x252a38,
            }))
            .border_2()
            .border_color(match hw {
                SwitchHardware::Switch1 => rgb(0x504f4e).into(),
                SwitchHardware::Switch2 => Hsla::from(rgb(hw.accent_rgb())).opacity(0.65),
            })
            .text_sm()
            .font_weight(FontWeight::BOLD)
            .text_color(rgb(fg))
            .child("P1");

        let hardware_mark = match hw {
            SwitchHardware::Switch1 => row()
                .items_center()
                .gap_1()
                .child(div().w(px(5.0)).h(px(16.0)).rounded_sm().bg(rgb(0x00c3e3)))
                .child(div().w(px(5.0)).h(px(16.0)).rounded_sm().bg(rgb(0xff4b4b))),
            SwitchHardware::Switch2 => row()
                .items_center()
                .gap_1()
                .child(
                    div()
                        .w(px(6.0))
                        .h(px(16.0))
                        .rounded(px(3.0))
                        .bg(rgb(0x282d3a))
                        .border_r_1()
                        .border_color(rgb(0x38c6ff)),
                )
                .child(
                    div()
                        .w(px(6.0))
                        .h(px(16.0))
                        .rounded(px(3.0))
                        .bg(rgb(0x282d3a))
                        .border_l_1()
                        .border_color(rgb(0xff5c5c)),
                ),
        };

        let identity_label = match self.console {
            None => "Switch · Switch 2",
            _ => hw.label(),
        };

        let identity_badge = row()
            .items_center()
            .gap_2()
            .px_2()
            .py_1()
            .child(hardware_mark)
            .child(
                div()
                    .text_sm()
                    .font_weight(FontWeight::SEMIBOLD)
                    .text_color(rgb(fg))
                    .child(identity_label),
            );

        let status_item = |label: SharedString, accent: Option<u32>| {
            row()
                .items_center()
                .gap(px(6.0))
                .px_2()
                .when_some(accent, |item, color| {
                    item.child(div().size(px(7.0)).rounded_full().bg(rgb(color)))
                })
                .child(div().text_xs().text_color(rgb(muted)).child(label))
        };

        row()
            .w_full()
            .justify_between()
            .items_center()
            .gap_4()
            .child(row().items_center().gap_3().child(profile_badge).child(identity_badge))
            .child(
                row()
                    .items_center()
                    .gap_3()
                    .child(
                        div()
                            .text_lg()
                            .font_weight(FontWeight::SEMIBOLD)
                            .text_color(rgb(fg))
                            .child(local_time_label()),
                    )
                    .child(status_item(
                        console_mode.into(),
                        Some(if console_mode == "Docked" {
                            hw.accent_rgb()
                        } else {
                            0x49d49d
                        }),
                    ))
                    .child(status_item(
                        controller_label.into(),
                        self.controller_name.as_ref().map(|_| 0x49d49d),
                    ))
                    .when(self.has_games_without_cover(), |row| {
                        row.child(self.cover_art_header_button(cx))
                    })
                    .child(self.console_button(
                        Target::Fullscreen,
                        if window.is_fullscreen() {
                            "Exit fullscreen"
                        } else {
                            "Fullscreen"
                        },
                        ThemeComponent::Toolbar,
                        false,
                        cx,
                    )),
            )
    }

    pub(super) fn switch_title_strip(
        &self,
        hw: SwitchHardware,
        game: Option<&LibraryEntry>,
    ) -> Div {
        let tile_style = self.console_component(ThemeComponent::LibraryTile);
        let theme_style = &self.appearance.package().theme.style;
        let accent = tile_style.focus.map_or(hw.accent_rgb(), |color| color.0);
        let title_color = match hw {
            SwitchHardware::Switch1 => hw.accent_rgb(),
            SwitchHardware::Switch2 => tile_style
                .foreground
                .unwrap_or(theme_style.foreground)
                .0,
        };
        let title = game.map_or("", |entry| entry.title.as_str()).to_owned();
        let subtitle = game.and_then(|entry| entry.info.summary_line(entry.console));
        let format_tag = game.and_then(|entry| entry.info.format.clone());

        let title_row = row()
            .items_center()
            .gap_3()
            .min_h(px(38.0))
            .min_w_0()
            .child(
                div()
                    .text_size(px(28.0))
                    .font_weight(FontWeight::SEMIBOLD)
                    .text_color(rgb(title_color))
                    .truncate()
                    .child(title),
            )
            .when(hw == SwitchHardware::Switch2 && !self.library_indices.is_empty(), |row| {
                row.when_some(format_tag, |row, tag| {
                    row.child(
                        div()
                            .flex_none()
                            .px_2()
                            .py(px(2.0))
                            .rounded_full()
                            .bg(Hsla::from(rgb(accent)).opacity(0.18))
                            .border_1()
                            .border_color(Hsla::from(rgb(accent)).opacity(0.45))
                            .text_xs()
                            .font_weight(FontWeight::MEDIUM)
                            .text_color(rgb(accent))
                            .child(tag),
                    )
                })
            });

        column()
            .pl(px(8.0))
            .gap_1()
            .min_w_0()
            .child(title_row)
            .child(
                div()
                    .text_sm()
                    .text_color(rgb(theme_style.muted.0))
                    .min_h(px(20.0))
                    .truncate()
                    .child(subtitle.unwrap_or_default()),
            )
    }

    pub(super) fn switch_cover(
        &self,
        hw: SwitchHardware,
        index: usize,
        tile: f32,
        cx: &Context<Self>,
    ) -> Div {
        let entry = &self.entries()[index];
        let theme_style = &self.appearance.package().theme.style;
        let component = self.console_component(ThemeComponent::LibraryTile);
        let target = Target::Game(index);
        let home = self.screen == Screen::Home;
        let selected =
            self.target == target || (self.overlay != Overlay::None && self.selected == index);
        let hovered = self.hovered_game == Some(index);
        let active = selected || hovered;
        let tile_radius = f32::from(component.radius.unwrap_or(hw.default_tile_radius()));
        let content_radius = inner_radius(tile_radius, 1.0);
        let card_bg = component.background.unwrap_or(theme_style.panel).0;
        let fg = component.foreground.unwrap_or(theme_style.foreground).0;

        let mut inner = div()
            .relative()
            .size(px(tile))
            .rounded(px(tile_radius))
            .overflow_hidden()
            .bg(rgb(card_bg))
            .border_1()
            .border_color(if active {
                rgb(hw.inner_bezel_rgb()).into()
            } else {
                Hsla::from(rgb(0xffffff)).opacity(0.08)
            });

        if let Some(path) = &entry.cover {
            inner = inner.child(
                rounded_cover_img(path.clone(), px(content_radius))
                    .absolute()
                    .size_full()
                    .left_0()
                    .top_0(),
            );
        } else {
            let bar_gradient: Background = match hw {
                SwitchHardware::Switch1 => linear_gradient(
                    90.0,
                    linear_color_stop(rgb(0x00c3e3), 0.0),
                    linear_color_stop(rgb(0xff4b4b), 1.0),
                ),
                SwitchHardware::Switch2 => linear_gradient(
                    90.0,
                    linear_color_stop(rgb(0x4cc9ff), 0.0),
                    linear_color_stop(rgb(0xc2292e), 1.0),
                ),
            };
            inner = inner
                .child(
                    div()
                        .mx(px(content_radius.min(tile * 0.25)))
                        .h(px(4.0))
                        .rounded_b(px(3.0))
                        .bg(bar_gradient),
                )
                .child(
                    column()
                        .relative()
                        .flex_1()
                        .size_full()
                        .justify_between()
                        .p(px(f32::from(component.padding.unwrap_or(14))))
                        .overflow_hidden()
                        .child(
                            div()
                                .text_xs()
                                .font_weight(FontWeight::MEDIUM)
                                .text_color(rgb(theme_style.muted.0))
                                .child(
                                    entry
                                        .info
                                        .format
                                        .clone()
                                        .unwrap_or_else(|| hw.label().to_owned()),
                                ),
                        )
                        .child(
                            div()
                                .text_size(px(20.0))
                                .font_weight(FontWeight::SEMIBOLD)
                                .text_color(rgb(fg))
                                .child(entry.title.clone()),
                        ),
                );
        }

        if active && hw == SwitchHardware::Switch2 {
            inner = inner.child(
                div()
                    .absolute()
                    .top_0()
                    .left_0()
                    .w_full()
                    .h(px((tile * 0.24).max(content_radius)))
                    .rounded_t(px(content_radius))
                    .bg(linear_gradient(
                        180.0,
                        linear_color_stop(Hsla::from(rgb(0xffffff)).opacity(0.14), 0.0),
                        linear_color_stop(Hsla::from(rgb(0xffffff)).opacity(0.0), 1.0),
                    )),
            );
        }

        let custom_focus = component.focus.map(|color| color.0);
        let custom_selected = component.selected_background.map(|color| color.0);
        let ring_opacity = if selected { 1.0 } else { 0.86 };
        let static_ring = switch_focus_ring(hw, custom_focus, custom_selected, 135.0, ring_opacity);

        let motion = if crate::controller::reduced_motion() {
            0
        } else {
            theme_style.motion_ms
        };

        let moat = div()
            .p(px(3.0))
            .rounded(px(tile_radius + 2.0))
            .when(active, |moat| moat.bg(rgb(hw.inner_bezel_rgb())))
            .child(inner);

        let frame = div()
            .id(("cover", index))
            .flex_none()
            .p(px(4.0))
            .rounded(px(tile_radius + 6.0))
            .cursor_pointer()
            .when(active && motion == 0, |frame| frame.bg(static_ring))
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
                shell.select_game(index, home || event.click_count() >= 2, false, window, cx);
            }))
            .on_mouse_down(
                MouseButton::Right,
                cx.listener(move |shell, _, window, cx| {
                    shell.select_game(index, false, true, window, cx);
                }),
            )
            .child(moat);

        let ring_duration_ms = match hw {
            SwitchHardware::Switch1 => 900,
            SwitchHardware::Switch2 => 1600,
        };

        let ring_view = if active && motion > 0 {
            div().child(frame.with_animation(
                ("switch-tile-ring", index),
                Animation::new(Duration::from_millis(ring_duration_ms))
                    .repeat()
                    .with_easing(bounce(ease_in_out)),
                move |view, delta| {
                    let angle = 110.0 + 140.0 * delta;
                    view.bg(switch_focus_ring_at(
                        hw,
                        custom_focus,
                        custom_selected,
                        angle,
                        delta,
                        ring_opacity,
                    ))
                },
            ))
        } else {
            div().child(frame)
        };

        let lift_wrapper = div()
            .relative()
            .flex_none()
            .when(active, |wrapper| {
                wrapper.child(
                    div()
                        .absolute()
                        .bottom(px(1.0))
                        .left(px(16.0))
                        .right(px(16.0))
                        .h(px(6.0))
                        .rounded_full()
                        .bg(gpui::black().opacity(if selected { 0.44 } else { 0.34 })),
                )
            })
            .child(ring_view);

        match hw {
            SwitchHardware::Switch1 => lift_wrapper.py(px(4.0)),
            SwitchHardware::Switch2 => {
                if active && motion > 0 {
                    div().child(lift_wrapper.with_animation(
                        ("switch-tile-lift", index),
                        Animation::new(Duration::from_millis(motion.into()))
                            .with_easing(ease_in_out),
                        |view, delta| {
                            let lift = 6.0 * delta;
                            view.pt(px(6.0 - lift)).pb(px(lift))
                        },
                    ))
                } else if active {
                    lift_wrapper.pt(px(0.0)).pb(px(6.0))
                } else {
                    lift_wrapper.pt(px(6.0)).pb(px(0.0))
                }
            }
        }
    }

    pub(super) fn switch_applet_dock(&self, hw: SwitchHardware, cx: &Context<Self>) -> Div {
        let theme = &self.appearance.package().theme;
        let items = self.switch_dock_targets().into_iter().map(|target| {
            let (id, label, icon, glyph, tint, is_primary) = match target {
                Target::Shortcut(component) => {
                    let icon = theme
                        .style
                        .icons
                        .get(&component)
                        .and_then(|id| self.appearance.image(id));
                    let primary = component == ComponentId::Library;
                    let tint = if primary {
                        0xffffff
                    } else {
                        applet_tint(hw, component)
                    };
                    (
                        ("home-shortcut", component as usize),
                        shortcut_label(component),
                        icon,
                        shortcut_icon_glyph(component),
                        tint,
                        primary,
                    )
                }
                Target::AddFolder => (
                    ("home-shortcut", 101),
                    "Add Folder",
                    None,
                    add_folder_icon_glyph(),
                    0x5ec9ff,
                    false,
                ),
                Target::OpenGame => (
                    ("home-shortcut", 102),
                    "Open File",
                    None,
                    open_file_icon_glyph(),
                    0x6ae3a1,
                    false,
                ),
                Target::More => (
                    ("home-shortcut", 99),
                    "More",
                    None,
                    more_icon_glyph(),
                    0xbec5d0,
                    false,
                ),
                _ => unreachable!("unexpected switch dock target: {target:?}"),
            };

            self.switch_applet_button(hw, target, id, label, icon, glyph, tint, is_primary, cx)
        });

        let dock_row = row().items_start().justify_center().gap_5().children(items);

        let container = match hw {
            SwitchHardware::Switch1 => dock_row,
            SwitchHardware::Switch2 => row()
                .items_center()
                .justify_center()
                .px_6()
                .py_3()
                .rounded_full()
                .bg(rgb(0x212530))
                .border_1()
                .border_color(Hsla::from(rgb(0xffffff)).opacity(0.10))
                .child(dock_row),
        };

        row().w_full().justify_center().child(container)
    }

    #[allow(clippy::too_many_arguments)]
    fn switch_applet_button(
        &self,
        hw: SwitchHardware,
        target: Target,
        id: (&'static str, usize),
        label: &'static str,
        icon: Option<std::sync::Arc<gpui::Image>>,
        glyph: &'static str,
        tint: u32,
        is_primary: bool,
        cx: &Context<Self>,
    ) -> Stateful<Div> {
        let theme_style = &self.appearance.package().theme.style;
        let component_style = self.console_component(ThemeComponent::Toolbar);
        let selected = self.target == target;
        let circle_bg = match (hw, is_primary) {
            (SwitchHardware::Switch1, true) => 0xe70013,
            (SwitchHardware::Switch1, false) => 0x505050,
            (SwitchHardware::Switch2, true) => 0xc2292e,
            (SwitchHardware::Switch2, false) => 0x2b3140,
        };
        let label_color = if selected {
            hw.accent_rgb()
        } else {
            theme_style.muted.0
        };

        let has_custom_icon = icon.is_some();
        let circle = div()
            .size(px(60.0))
            .rounded_full()
            .flex()
            .items_center()
            .justify_center()
            .bg(rgb(circle_bg))
            .border_2()
            .border_color(rgb(hw.inner_bezel_rgb()))
            .when_some(icon, |circle, image| {
                circle.child(img(image).size(px(28.0)).object_fit(ObjectFit::Contain))
            })
            .when(!has_custom_icon, |circle| {
                #[cfg(windows)]
                {
                    circle.child(
                        div()
                            .font_family("Segoe MDL2 Assets")
                            .text_size(px(22.0))
                            .text_color(rgb(tint))
                            .child(glyph),
                    )
                }
                #[cfg(not(windows))]
                {
                    circle.child(
                        div()
                            .text_size(px(20.0))
                            .font_weight(FontWeight::SEMIBOLD)
                            .text_color(rgb(tint))
                            .child(glyph),
                    )
                }
            });

        let motion = if crate::controller::reduced_motion() {
            0
        } else {
            theme_style.motion_ms
        };
        let custom_focus = component_style.focus.map(|color| color.0);
        let static_ring = switch_focus_ring(hw, custom_focus, None, 135.0, 1.0);
        let ring_duration_ms = match hw {
            SwitchHardware::Switch1 => 900,
            SwitchHardware::Switch2 => 1600,
        };

        let ring_base = div()
            .p(px(3.0))
            .rounded_full()
            .when(selected && motion == 0, |ring| ring.bg(static_ring))
            .child(circle);

        let ring = if selected && motion > 0 {
            div().child(ring_base.with_animation(
                ("switch-dock-ring", id.1),
                Animation::new(Duration::from_millis(ring_duration_ms))
                    .repeat()
                    .with_easing(bounce(ease_in_out)),
                move |view, delta| {
                    let angle = 110.0 + 140.0 * delta;
                    view.bg(switch_focus_ring_at(
                        hw,
                        custom_focus,
                        None,
                        angle,
                        delta,
                        1.0,
                    ))
                },
            ))
        } else {
            div().child(ring_base)
        };

        column()
            .id(id)
            .items_center()
            .gap(px(6.0))
            .w(px(84.0))
            .cursor_pointer()
            .hover(|button| button.opacity(0.9))
            .child(ring)
            .child(
                div()
                    .text_xs()
                    .font_weight(if selected {
                        FontWeight::SEMIBOLD
                    } else {
                        FontWeight::NORMAL
                    })
                    .text_color(rgb(label_color))
                    .truncate()
                    .child(label),
            )
            .on_click(cx.listener(move |shell, _, window, cx| {
                shell.activate(target, window, cx);
            }))
    }

    pub(super) fn switch_footer(&self, hw: SwitchHardware) -> Div {
        let style = &self.appearance.package().theme.style;
        let foreground = self
            .console_component(ThemeComponent::Shell)
            .foreground
            .unwrap_or(style.foreground)
            .0;
        let controller = self.controller_name.is_some();

        let prompt = |badge: &'static str, action: &'static str| {
            let badge_view = if badge.len() == 1 {
                div()
                    .size(px(22.0))
                    .rounded_full()
                    .flex()
                    .items_center()
                    .justify_center()
                    .bg(rgb(0xf2f2f2))
                    .text_xs()
                    .font_weight(FontWeight::BOLD)
                    .text_color(rgb(0x1e1e1e))
                    .child(badge)
            } else {
                div()
                    .px_2()
                    .py(px(2.0))
                    .rounded_full()
                    .bg(rgb(0xf2f2f2))
                    .text_xs()
                    .font_weight(FontWeight::BOLD)
                    .text_color(rgb(0x1e1e1e))
                    .child(badge)
            };

            row()
                .items_center()
                .gap_2()
                .child(badge_view)
                .child(div().text_sm().text_color(rgb(foreground)).child(action))
        };

        let prompts = if self.searching {
            row()
                .items_center()
                .gap_5()
                .child(prompt("Type", "Search"))
                .child(prompt("Enter", "Done"))
        } else if controller {
            row()
                .items_center()
                .gap_5()
                .child(prompt("+", "Options"))
                .child(prompt("LB / RB", "System"))
                .child(prompt("B", "Back"))
                .child(prompt("A", "Start"))
        } else {
            row()
                .items_center()
                .gap_5()
                .child(prompt("+", "Options"))
                .child(prompt("PgUp / PgDn", "System"))
                .child(prompt("Esc", "Back"))
                .child(prompt("Enter", "Start"))
        };

        let divider_color = match hw {
            SwitchHardware::Switch1 => Hsla::from(rgb(0xbcbcbc)).opacity(0.30),
            SwitchHardware::Switch2 => Hsla::from(rgb(0xffffff)).opacity(0.14),
        };

        let console_silhouette = match hw {
            SwitchHardware::Switch1 => row()
                .items_center()
                .gap(px(2.0))
                .child(div().w(px(6.0)).h(px(18.0)).rounded_l(px(3.0)).bg(rgb(0x00c3e3)))
                .child(
                    div()
                        .w(px(22.0))
                        .h(px(18.0))
                        .bg(rgb(0x161616))
                        .border_1()
                        .border_color(Hsla::from(rgb(0xffffff)).opacity(0.24)),
                )
                .child(div().w(px(6.0)).h(px(18.0)).rounded_r(px(3.0)).bg(rgb(0xff4b4b))),
            SwitchHardware::Switch2 => row()
                .items_center()
                .gap(px(2.0))
                .child(
                    div()
                        .w(px(7.0))
                        .h(px(20.0))
                        .rounded_l(px(4.0))
                        .bg(rgb(0x282d3a))
                        .border_r_1()
                        .border_color(rgb(0x38c6ff)),
                )
                .child(
                    div()
                        .w(px(26.0))
                        .h(px(20.0))
                        .bg(rgb(0x101218))
                        .border_1()
                        .border_color(Hsla::from(rgb(0xffffff)).opacity(0.26)),
                )
                .child(
                    div()
                        .w(px(7.0))
                        .h(px(20.0))
                        .rounded_r(px(4.0))
                        .bg(rgb(0x282d3a))
                        .border_l_1()
                        .border_color(rgb(0xff5c5c)),
                ),
        };

        column()
            .px(px(32.0))
            .pb_4()
            .pt_2()
            .gap_2()
            .when_some(self.message.clone(), |footer, message| {
                footer.child(div().text_sm().text_color(rgb(foreground)).child(message))
            })
            .child(
                row()
                    .w_full()
                    .pt_3()
                    .border_t_1()
                    .border_color(divider_color)
                    .items_center()
                    .justify_between()
                    .child(console_silhouette)
                    .child(prompts),
            )
    }
}

pub(super) fn local_time_label() -> String {
    #[cfg(windows)]
    {
        #[repr(C)]
        struct SystemTime {
            year: u16,
            month: u16,
            day_of_week: u16,
            day: u16,
            hour: u16,
            minute: u16,
            second: u16,
            milliseconds: u16,
        }
        #[link(name = "kernel32")]
        unsafe extern "system" {
            fn GetLocalTime(lp_system_time: *mut SystemTime);
        }
        let mut st = SystemTime {
            year: 0,
            month: 0,
            day_of_week: 0,
            day: 0,
            hour: 0,
            minute: 0,
            second: 0,
            milliseconds: 0,
        };
        unsafe {
            GetLocalTime(&mut st);
        }
        let period = if st.hour >= 12 { "PM" } else { "AM" };
        let hour12 = match st.hour % 12 {
            0 => 12,
            h => h,
        };
        format!("{hour12}:{:02} {period}", st.minute)
    }
    #[cfg(not(windows))]
    {
        use std::time::{SystemTime, UNIX_EPOCH};
        let secs = SystemTime::now()
            .duration_since(UNIX_EPOCH)
            .map_or(0, |d| d.as_secs());
        let mins = (secs / 60) % (24 * 60);
        let hour = mins / 60;
        let minute = mins % 60;
        format!("{hour:02}:{minute:02}")
    }
}

pub(super) fn local_date_label() -> String {
    #[cfg(windows)]
    {
        #[repr(C)]
        struct SystemTime {
            year: u16,
            month: u16,
            day_of_week: u16,
            day: u16,
            hour: u16,
            minute: u16,
            second: u16,
            milliseconds: u16,
        }
        #[link(name = "kernel32")]
        unsafe extern "system" {
            fn GetLocalTime(lp_system_time: *mut SystemTime);
        }
        let mut st = SystemTime {
            year: 0,
            month: 0,
            day_of_week: 0,
            day: 0,
            hour: 0,
            minute: 0,
            second: 0,
            milliseconds: 0,
        };
        unsafe {
            GetLocalTime(&mut st);
        }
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
        let era = z.div_euclid(146_097);
        let doe = z.rem_euclid(146_097);
        let yoe = (doe - doe / 1460 + doe / 36_524 - doe / 146_096) / 365;
        let doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
        let mp = (5 * doy + 2) / 153;
        let day = doy - (153 * mp + 2) / 5 + 1;
        let month = mp + if mp < 10 { 3 } else { -9 };
        format!("{weekday} {month}/{day}")
    }
}

fn switch_focus_ring(
    hw: SwitchHardware,
    custom_focus: Option<u32>,
    custom_selected: Option<u32>,
    angle: f32,
    opacity: f32,
) -> Background {
    switch_focus_ring_at(hw, custom_focus, custom_selected, angle, 0.0, opacity)
}

fn switch_focus_ring_at(
    hw: SwitchHardware,
    custom_focus: Option<u32>,
    custom_selected: Option<u32>,
    angle: f32,
    pulse: f32,
    opacity: f32,
) -> Background {
    if let Some(color) = custom_selected {
        return Hsla::from(rgb(color)).opacity(opacity).into();
    }
    let (start, end) = match (hw, custom_focus) {
        (SwitchHardware::Switch1, _) => {
            (lerp_rgb(0x62efdf, 0x1b98c6, pulse), lerp_rgb(0x1b98c6, 0x62efdf, pulse))
        }
        (SwitchHardware::Switch2, Some(color)) => (color, color),
        (SwitchHardware::Switch2, None) => (
            lerp_rgb(0x4cc9ff, 0x73e0ff, pulse),
            lerp_rgb(0xa68cff, 0xc77dff, pulse),
        ),
    };
    linear_gradient(
        angle,
        linear_color_stop(Hsla::from(rgb(start)).opacity(opacity), 0.0),
        linear_color_stop(Hsla::from(rgb(end)).opacity(opacity), 1.0),
    )
}

pub(super) fn lerp_rgb(a: u32, b: u32, t: f32) -> u32 {
    let t = t.clamp(0.0, 1.0);
    let mix = |shift: u32| -> u32 {
        let ca = ((a >> shift) & 0xff) as f32;
        let cb = ((b >> shift) & 0xff) as f32;
        ((ca + (cb - ca) * t).round() as u32) << shift
    };
    mix(16) | mix(8) | mix(0)
}

const fn applet_tint(hw: SwitchHardware, component: ComponentId) -> u32 {
    match (hw, component) {
        (_, ComponentId::Library) => 0xffffff,
        (_, ComponentId::Controllers) => 0xc9d1dc,
        (_, ComponentId::SavesMods) => 0x38b6ff,
        (SwitchHardware::Switch1, ComponentId::Content) => 0xff8a1f,
        (SwitchHardware::Switch2, ComponentId::Content) => 0xe63928,
        (_, ComponentId::Settings) => 0xbec5d0,
        (_, ComponentId::Exit) => 0xff5a5f,
    }
}

#[cfg(windows)]
const fn shortcut_icon_glyph(component: ComponentId) -> &'static str {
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
const fn shortcut_icon_glyph(component: ComponentId) -> &'static str {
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
const fn add_folder_icon_glyph() -> &'static str {
    "\u{e8f4}"
}

#[cfg(not(windows))]
const fn add_folder_icon_glyph() -> &'static str {
    "+"
}

#[cfg(windows)]
const fn open_file_icon_glyph() -> &'static str {
    "\u{e8e5}"
}

#[cfg(not(windows))]
const fn open_file_icon_glyph() -> &'static str {
    "▶"
}

#[cfg(windows)]
const fn more_icon_glyph() -> &'static str {
    "\u{e712}"
}

#[cfg(not(windows))]
const fn more_icon_glyph() -> &'static str {
    "⋯"
}
