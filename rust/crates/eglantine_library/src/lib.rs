// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#![forbid(unsafe_code)]

#[derive(Clone, Copy, Debug, Eq, Hash, PartialEq)]
pub enum LibraryLayout {
    Existing,
    List,
    Grid,
    Shelf,
    SplitPreview,
}

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum ConsoleFamily {
    Home,
    Handheld,
}

use ConsoleFamily::{Handheld, Home};
use LibraryLayout::{Existing, Grid, List, Shelf, SplitPreview};

macro_rules! console_catalog {
    ($($variant:ident => ($id:literal, $name:literal, $family:ident, $layout:ident, $initial:literal)),+ $(,)?) => {
        #[derive(Clone, Copy, Debug, Eq, Hash, Ord, PartialEq, PartialOrd)]
        pub enum ConsoleId { $($variant),+ }

        pub const CONSOLES: &[ConsoleId] = &[$(ConsoleId::$variant),+];

        impl ConsoleId {
            pub const fn as_str(self) -> &'static str {
                match self { $(Self::$variant => $id),+ }
            }

            pub fn parse(id: &str) -> Option<Self> {
                match id { $($id => Some(Self::$variant),)+ _ => None }
            }

            pub fn parse_loose(raw: &str) -> Option<Self> {
                let system = raw.trim();
                if let Some(console) = Self::parse(system) {
                    return Some(console);
                }
                if system.eq_ignore_ascii_case("Switch 2")
                    || system.eq_ignore_ascii_case("Nintendo Switch 2")
                    || system.eq_ignore_ascii_case("switch2")
                {
                    return Some(Self::Switch2);
                }
                if system.eq_ignore_ascii_case("Switch")
                    || system.eq_ignore_ascii_case("Nintendo Switch")
                {
                    return Some(Self::Switch);
                }
                if system.eq_ignore_ascii_case("nds")
                    || system.eq_ignore_ascii_case("Nintendo DS")
                {
                    return Some(Self::Ds);
                }
                if system.eq_ignore_ascii_case("3ds")
                    || system.eq_ignore_ascii_case("Nintendo 3DS")
                    || system.eq_ignore_ascii_case("ctr")
                {
                    return Some(Self::Nintendo3Ds);
                }
                None
            }

            pub const fn name(self) -> &'static str {
                match self { $(Self::$variant => $name),+ }
            }

            pub const fn family(self) -> ConsoleFamily {
                match self { $(Self::$variant => $family),+ }
            }

            pub const fn layout(self) -> LibraryLayout {
                match self { $(Self::$variant => $layout),+ }
            }

            /// Identifies platforms with a gameplay route. Hosts separately check runtime availability.
            pub const fn supported(self) -> bool {
                match self { $(Self::$variant => $initial),+ }
            }
        }
    };
}

console_catalog! {
    Switch => ("switch", "Nintendo Switch", Home, Existing, true),
    Switch2 => ("switch-2", "Nintendo Switch 2", Home, Existing, true),
    GameBoy => ("game-boy", "Game Boy", Handheld, List, true),
    GameBoyColor => ("game-boy-color", "Game Boy Color", Handheld, Grid, true),
    GameBoyAdvance => ("game-boy-advance", "Game Boy Advance", Handheld, SplitPreview, true),
    Nes => ("nes", "NES / Famicom", Home, List, false),
    FamicomDiskSystem => ("famicom-disk-system", "Famicom Disk System", Home, List, false),
    Snes => ("snes", "SNES / Super Famicom", Home, Grid, false),
    Satellaview => ("satellaview", "Satellaview", Home, Grid, false),
    Nintendo64 => ("nintendo-64", "Nintendo 64", Home, Shelf, false),
    Nintendo64Dd => ("nintendo-64dd", "Nintendo 64DD", Home, Shelf, false),
    IQuePlayer => ("ique-player", "iQue Player", Home, Shelf, false),
    Ds => ("ds", "Nintendo DS", Handheld, Grid, true),
    Dsi => ("dsi", "Nintendo DSi", Handheld, Grid, false),
    Nintendo3Ds => ("nintendo-3ds", "Nintendo 3DS", Handheld, Grid, true),
    GameCube => ("gamecube", "GameCube", Home, SplitPreview, true),
    Wii => ("wii", "Wii", Home, Grid, true),
    WiiU => ("wii-u", "Wii U", Home, SplitPreview, true),
    VirtualBoy => ("virtual-boy", "Virtual Boy", Home, SplitPreview, false),
    PokemonMini => ("pokemon-mini", "Pokémon mini", Handheld, List, false),
    GameAndWatch => ("game-and-watch", "Game & Watch", Handheld, List, false),
    ColorTvGame => ("color-tv-game", "Color TV-Game", Home, List, false),
}

pub fn browse_indices<'a, T, S: AsRef<str>, K: Ord>(
    entries: &'a [T],
    query: &str,
    alphabetical: bool,
    mut includes: impl FnMut(&'a T) -> bool,
    mut title: impl FnMut(&'a T) -> S,
    mut tie_breaker: impl FnMut(&'a T) -> K,
) -> Vec<usize> {
    let query = query.trim().to_lowercase();
    let mut indices: Vec<_> = entries
        .iter()
        .enumerate()
        .filter_map(|(index, entry)| {
            (includes(entry)
                && (query.is_empty() || title(entry).as_ref().to_lowercase().contains(&query)))
            .then_some(index)
        })
        .collect();
    if alphabetical {
        indices.sort_by_cached_key(|&index| {
            let entry = &entries[index];
            (title(entry).as_ref().to_lowercase(), tie_breaker(entry))
        });
    }
    indices
}

pub fn resolve_preferred_index<'a, T>(
    entries: &'a [T],
    visible_indices: &[usize],
    mut is_preferred: impl FnMut(&'a T) -> bool,
) -> Option<usize> {
    visible_indices
        .iter()
        .copied()
        .find(|&index| entries.get(index).is_some_and(&mut is_preferred))
        .or_else(|| visible_indices.first().copied())
}

#[cfg(test)]
mod tests {
    use super::{ConsoleId, LibraryLayout, CONSOLES, browse_indices, resolve_preferred_index};

    #[test]
    fn catalog_ids_round_trip_and_are_unique() {
        let mut ids = std::collections::BTreeSet::new();
        for &console in CONSOLES {
            assert!(ids.insert(console.as_str()));
            assert_eq!(ConsoleId::parse(console.as_str()), Some(console));
            assert!(!console.name().is_empty());
        }
        assert_eq!(ConsoleId::parse("other"), None);
    }

    #[test]
    fn initial_catalog_assigns_distinct_portable_layouts() {
        assert_eq!(ConsoleId::GameBoy.layout(), LibraryLayout::List);
        assert_eq!(ConsoleId::GameBoyColor.layout(), LibraryLayout::Grid);
        assert_eq!(ConsoleId::GameBoyAdvance.layout(), LibraryLayout::SplitPreview);
        assert_eq!(ConsoleId::Switch2.layout(), LibraryLayout::Existing);
        assert!(ConsoleId::Ds.supported());
        assert!(ConsoleId::Nintendo3Ds.supported());
        assert!(!ConsoleId::Nes.supported());
    }

    #[test]
    fn external_emulator_platforms_are_available_in_the_catalog() {
        for console in [ConsoleId::GameCube, ConsoleId::Wii, ConsoleId::WiiU] {
            assert!(console.supported(), "{} should be available", console.name());
        }
        assert_eq!(ConsoleId::GameCube.layout(), LibraryLayout::SplitPreview);
        assert_eq!(ConsoleId::Wii.layout(), LibraryLayout::Grid);
    }

    #[test]
    fn parse_loose_accepts_canonical_and_system_aliases() {
        for (input, expected) in [
            ("switch", Some(ConsoleId::Switch)),
            ("  Switch  ", Some(ConsoleId::Switch)),
            ("Nintendo Switch", Some(ConsoleId::Switch)),
            ("Switch 2", Some(ConsoleId::Switch2)),
            ("Nintendo Switch 2", Some(ConsoleId::Switch2)),
            ("switch2", Some(ConsoleId::Switch2)),
            ("nds", Some(ConsoleId::Ds)),
            ("Nintendo DS", Some(ConsoleId::Ds)),
            ("3ds", Some(ConsoleId::Nintendo3Ds)),
            ("Nintendo 3DS", Some(ConsoleId::Nintendo3Ds)),
            ("CTR", Some(ConsoleId::Nintendo3Ds)),
            ("unknown", None),
            ("", None),
        ] {
            assert_eq!(ConsoleId::parse_loose(input), expected, "input={input:?}");
        }
    }

    #[test]
    fn browse_indices_filters_and_sorts_with_tie_breaker() {
        struct Entry {
            id: usize,
            title: &'static str,
            console: Option<ConsoleId>,
        }
        let entries = [
            Entry { id: 2, title: "Zelda", console: Some(ConsoleId::Switch) },
            Entry { id: 1, title: "Moss Valley", console: Some(ConsoleId::GameBoyAdvance) },
            Entry { id: 0, title: "Alpha", console: Some(ConsoleId::Switch) },
            Entry { id: 3, title: "alpha", console: Some(ConsoleId::Switch) },
        ];
        assert_eq!(
            browse_indices(&entries, "", true, |_| true, |e| e.title, |e| e.id),
            [2, 3, 1, 0]
        );
        assert_eq!(
            browse_indices(&entries, "  VALLEY ", false, |_| true, |e| e.title, |e| e.id),
            [1]
        );
        assert_eq!(
            browse_indices(
                &entries,
                "",
                false,
                |e| e.console == Some(ConsoleId::Switch),
                |e| e.title,
                |e| e.id,
            ),
            [0, 2, 3]
        );
    }

    #[test]
    fn resolve_preferred_index_picks_match_or_falls_back_to_first_visible() {
        let entries = ["a", "b", "c"];
        assert_eq!(resolve_preferred_index(&entries, &[1, 2], |&s| s == "c"), Some(2));
        assert_eq!(resolve_preferred_index(&entries, &[1, 2], |&s| s == "a"), Some(1));
        assert_eq!(resolve_preferred_index(&entries, &[], |&s| s == "a"), None);
    }
}
