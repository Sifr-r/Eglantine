// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

use eglantine_library::{ConsoleId, LibraryLayout};
use serde::{Deserialize, Serialize};

use crate::{Color, Theme, ThemeError, ThemeStyle, invalid};

#[derive(Clone, Copy, Debug, Eq, Ord, PartialEq, PartialOrd, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
pub enum ThemeComponent {
    Shell,
    ConsoleTab,
    Toolbar,
    LibraryList,
    LibraryTile,
    Preview,
    Play,
}

#[derive(Clone, Copy, Debug, Eq, PartialEq, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
pub enum ConsoleLayout {
    List,
    Grid,
    SplitPreview,
}

impl ConsoleLayout {
    pub const fn label(self) -> &'static str {
        match self {
            Self::List => "List",
            Self::Grid => "Grid",
            Self::SplitPreview => "Split preview",
        }
    }
}

impl ThemeComponent {
    pub const ALL: [Self; 7] = [
        Self::Shell, Self::ConsoleTab, Self::Toolbar, Self::LibraryList,
        Self::LibraryTile, Self::Preview, Self::Play,
    ];

    pub const fn label(self) -> &'static str {
        match self {
            Self::Shell => "Console interface",
            Self::ConsoleTab => "Console tab",
            Self::Toolbar => "Library toolbar",
            Self::LibraryList => "Game list",
            Self::LibraryTile => "Game tiles",
            Self::Preview => "Game preview",
            Self::Play => "Play button",
        }
    }
}

#[derive(Clone, Copy, Debug, Default, Eq, PartialEq, Serialize, Deserialize)]
#[serde(default, deny_unknown_fields)]
pub struct ComponentStyle {
    #[serde(skip_serializing_if = "Option::is_none")]
    pub background: Option<Color>,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub foreground: Option<Color>,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub focus: Option<Color>,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub selected_background: Option<Color>,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub padding: Option<u16>,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub radius: Option<u16>,
}

impl ComponentStyle {
    fn with(self, overrides: Option<&Self>) -> Self {
        let Some(overrides) = overrides else { return self };
        Self {
            background: overrides.background.or(self.background),
            foreground: overrides.foreground.or(self.foreground),
            focus: overrides.focus.or(self.focus),
            selected_background: overrides.selected_background.or(self.selected_background),
            padding: overrides.padding.or(self.padding),
            radius: overrides.radius.or(self.radius),
        }
    }

    pub(crate) fn validate(&self) -> Result<(), ThemeError> {
        if [self.background, self.foreground, self.focus, self.selected_background]
            .into_iter().flatten().any(|color| color.0 > 0xffffff)
            || self.padding.is_some_and(|value| value > 48)
            || self.radius.is_some_and(|value| value > 48)
        {
            return Err(invalid("A component color, padding, or corner radius is out of range"));
        }
        Ok(())
    }

    pub(crate) fn validate_contrast(&self, style: &ThemeStyle, component: ThemeComponent) -> Result<(), ThemeError> {
        let background = self.background.unwrap_or(match component {
            ThemeComponent::Shell => style.background,
            ThemeComponent::Play => style.focus_start,
            _ => style.panel,
        });
        let foreground = self.foreground.unwrap_or(match component {
            ThemeComponent::Play => style.focus_text,
            _ => style.foreground,
        });
        let selected = self.selected_background.unwrap_or(background);
        if [background, selected].into_iter().any(|surface| surface.contrast(foreground) < 4.5)
            || self.focus.is_some_and(|focus| [background, selected].into_iter().any(|surface| surface.contrast(focus) < 3.0))
        {
            return Err(invalid(format!("{} needs readable text and focus contrast", component.label())));
        }
        Ok(())
    }
}

impl Theme {
    pub fn component(&self, console: Option<ConsoleId>, part: ThemeComponent) -> ComponentStyle {
        let specific = console.and_then(|id| self.consoles.get(id.as_str())).and_then(|parts| parts.get(&part));
        console.map_or_else(ComponentStyle::default, |id| built_in(id, part))
            .with(self.components.get(&part))
            .with(specific)
    }

    pub fn console_layout(&self, console: ConsoleId) -> LibraryLayout {
        match self.console_layouts.get(console.as_str()) {
            Some(ConsoleLayout::List) => LibraryLayout::List,
            Some(ConsoleLayout::Grid) => LibraryLayout::Grid,
            Some(ConsoleLayout::SplitPreview) => LibraryLayout::SplitPreview,
            None => console.layout(),
        }
    }
}

fn surface(background: u32, foreground: u32, focus: Option<u32>, selected: Option<u32>) -> ComponentStyle {
    ComponentStyle {
        background: Some(Color(background)), foreground: Some(Color(foreground)),
        focus: focus.map(Color), selected_background: selected.map(Color), ..Default::default()
    }
}

fn surface_with_radius(
    background: u32,
    foreground: u32,
    focus: Option<u32>,
    selected: Option<u32>,
    radius: u16,
) -> ComponentStyle {
    ComponentStyle {
        radius: Some(radius),
        ..surface(background, foreground, focus, selected)
    }
}

fn built_in(console: ConsoleId, part: ThemeComponent) -> ComponentStyle {
    use ConsoleId::*;
    use ThemeComponent::*;
    match (console, part) {
        (Switch, Shell) => surface(0x2d2d2d, 0xf5f5f5, None, None),
        (Switch, ConsoleTab) => surface(0x3a3a3a, 0xf5f5f5, Some(0x2db4ea), Some(0x4a4a4a)),
        (Switch, Toolbar) => surface(0x3a3a3a, 0xf5f5f5, Some(0x2db4ea), Some(0x4a4a4a)),
        (Switch, LibraryTile) => surface_with_radius(0x151515, 0xffffff, Some(0x62efdf), Some(0x242424), 4),
        (Switch, LibraryList) => surface_with_radius(0x343434, 0xf5f5f5, Some(0x2db4ea), Some(0x424242), 4),
        (Switch, Preview) => surface(0x343434, 0xf5f5f5, Some(0x2db4ea), Some(0x222222)),
        (Switch, Play) => surface(0x00708c, 0xffffff, None, None),
        (Switch2, Shell) => surface(0x181a20, 0xf3f6fc, None, None),
        (Switch2, ConsoleTab | Toolbar) => surface(0x232732, 0xf3f6fc, Some(0x60c5ff), Some(0x2e3445)),
        (Switch2, LibraryTile) => surface_with_radius(0x232732, 0xf3f6fc, Some(0x60c5ff), Some(0x2b3140), 18),
        (Switch2, LibraryList) => surface_with_radius(0x20242e, 0xf3f6fc, Some(0x60c5ff), Some(0x2b3140), 14),
        (Switch2, Preview) => surface(0x20242e, 0xf3f6fc, Some(0x60c5ff), Some(0x15171d)),
        (Switch2, Play) => surface(0xc2292e, 0xffffff, None, None),
        (GameBoy, Shell | Toolbar | ConsoleTab) => surface(0xdfded2, 0x21330e, None, None),
        (GameBoy, LibraryList | Preview) => surface(0xbbcc86, 0x21330e, Some(0x426227), Some(0xa6ba6f)),
        (GameBoy, Play) => surface(0x426227, 0xffffff, None, None),
        (GameBoyAdvance, Shell | Toolbar | Preview) => surface(0x232636, 0xf5f3ff, Some(0xbe9cff), None),
        (GameBoyAdvance, ConsoleTab) => surface(0x232636, 0xf5f3ff, Some(0xe9d9ff), Some(0x6640bf)),
        (GameBoyAdvance, LibraryList) => surface(0xbed28e, 0x1e2e15, Some(0x5920a8), Some(0xa5bd75)),
        (GameBoyAdvance, Play) => surface(0x6640bf, 0xffffff, None, None),
        (GameBoyColor, Shell | Toolbar | ConsoleTab | Preview) => surface(0x2c2344, 0xf7eeff, Some(0xe3a8ff), None),
        (GameBoyColor, LibraryTile) => surface(0xf0e6fd, 0x2c1943, Some(0x7543bd), Some(0xdacded)),
        (GameBoyColor, Play) => surface(0x7543bd, 0xffffff, None, None),
        (Ds | Dsi, Shell) => surface(0xe4edf6, 0x172946, None, None),
        (Ds | Dsi, ConsoleTab | Toolbar) => surface_with_radius(0xf7fbff, 0x172946, Some(0x2858bd), Some(0xdce9f8), 10),
        (Ds | Dsi, LibraryTile) => surface_with_radius(0xf7fbff, 0x172946, Some(0x2858bd), Some(0xe6f0fc), 10),
        (Ds | Dsi, LibraryList) => surface_with_radius(0xf7fbff, 0x172946, Some(0x2858bd), Some(0xdce9f8), 10),
        (Ds | Dsi, Preview) => surface_with_radius(0xf2f7fc, 0x172946, Some(0x2858bd), Some(0xe4edf6), 12),
        (Ds | Dsi, Play) => surface_with_radius(0x2858bd, 0xffffff, None, None, 10),
        (Nintendo3Ds, Shell) => surface(0xf2eee8, 0x43292f, None, None),
        (Nintendo3Ds, ConsoleTab | Toolbar) => surface_with_radius(0xfffdf7, 0x43292f, Some(0x94263b), Some(0xf6e4e7), 12),
        (Nintendo3Ds, LibraryTile) => surface_with_radius(0xfffdf7, 0x43292f, Some(0x94263b), Some(0xf8e9ec), 14),
        (Nintendo3Ds, LibraryList) => surface_with_radius(0xfffdf7, 0x43292f, Some(0x94263b), Some(0xf6e4e7), 12),
        (Nintendo3Ds, Preview) => surface_with_radius(0xfaf6f0, 0x43292f, Some(0x94263b), Some(0xefe8df), 14),
        (Nintendo3Ds, Play) => surface_with_radius(0x94263b, 0xffffff, None, None, 12),
        (GameCube, Shell) => surface(0x14112b, 0xf2f0ff, None, None),
        (GameCube, ConsoleTab | Toolbar) => surface_with_radius(0x231e47, 0xf2f0ff, Some(0x9b8cff), Some(0x322c63), 8),
        (GameCube, LibraryList) => surface_with_radius(0x1d183d, 0xf2f0ff, Some(0x9b8cff), Some(0x2f285e), 10),
        (GameCube, LibraryTile) => surface_with_radius(0x231e47, 0xf2f0ff, Some(0x9b8cff), Some(0x322c63), 10),
        (GameCube, Preview) => surface_with_radius(0x1c173a, 0xf2f0ff, Some(0x9b8cff), Some(0x2a2454), 12),
        (GameCube, Play) => surface_with_radius(0x16794b, 0xffffff, None, None, 10),
        (Wii, Shell) => surface(0xe8eef4, 0x1c2b3a, None, None),
        (Wii, ConsoleTab | Toolbar) => surface_with_radius(0xffffff, 0x1c2b3a, Some(0x0077b6), Some(0xdcf1fc), 14),
        (Wii, LibraryTile) => surface_with_radius(0xffffff, 0x1c2b3a, Some(0x0077b6), Some(0xe1f4fd), 18),
        (Wii, LibraryList) => surface_with_radius(0xffffff, 0x1c2b3a, Some(0x0077b6), Some(0xe1f4fd), 14),
        (Wii, Preview) => surface_with_radius(0xf7fafd, 0x1c2b3a, Some(0x0077b6), Some(0xdcf1fc), 18),
        (Wii, Play) => surface_with_radius(0x0077b6, 0xffffff, None, None, 18),
        _ => ComponentStyle::default(),
    }
}
