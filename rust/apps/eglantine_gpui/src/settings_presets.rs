// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

use crate::emulator_config::EmulatorSetting;
use serde::{Deserialize, Serialize};
use std::error::Error;
use std::fmt;

#[derive(Clone, Copy, Debug, PartialEq, Eq, PartialOrd, Ord, Hash, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
pub enum SettingsPreset {
    Low,
    Medium,
    High,
    Debugging,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum GamePresetState {
    Global(Option<SettingsPreset>),
    Preset(SettingsPreset),
    Custom,
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub enum PresetError {
    UnknownPreset(String),
    InvalidChoiceIndex(usize),
    InvalidSettingValue {
        preset: SettingsPreset,
        setting: EmulatorSetting,
        value: &'static str,
    },
}

impl fmt::Display for PresetError {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            Self::UnknownPreset(name) => write!(f, "Unknown settings preset: {name}"),
            Self::InvalidChoiceIndex(index) => {
                write!(f, "Invalid settings preset choice index: {index}")
            }
            Self::InvalidSettingValue {
                preset,
                setting,
                value,
            } => write!(
                f,
                "Invalid value '{value}' for {setting:?} in {} preset.",
                preset.label()
            ),
        }
    }
}

impl Error for PresetError {}

impl From<PresetError> for String {
    fn from(error: PresetError) -> Self {
        error.to_string()
    }
}

impl SettingsPreset {
    pub const ALL: [Self; 4] = [Self::Low, Self::Medium, Self::High, Self::Debugging];

    pub const MANAGED_SETTINGS: &'static [EmulatorSetting] = MANAGED_SETTINGS;

    pub const fn as_str(self) -> &'static str {
        match self {
            Self::Low => "low",
            Self::Medium => "medium",
            Self::High => "high",
            Self::Debugging => "debugging",
        }
    }

    pub const fn label(self) -> &'static str {
        match self {
            Self::Low => "Low",
            Self::Medium => "Medium",
            Self::High => "High",
            Self::Debugging => "Debugging",
        }
    }

    pub const fn summary(self) -> &'static str {
        match self {
            Self::Low => {
                "Performance focus (0.75× handheld, low GPU accuracy, unsafe CPU/DMA, BC1 ASTC, async shaders & presentation)."
            }
            Self::Medium => {
                "Balanced defaults (1× docked, low GPU accuracy, auto CPU, BC3 ASTC, ScaleForce, FXAA, async presentation)."
            }
            Self::High => {
                "Visual quality and accuracy (2× docked, accurate CPU & fences, uncompressed ASTC, FSR 1.0, SMAA, 16× AF)."
            }
            Self::Debugging => {
                "Diagnostics and strict sync (1× docked, debugging CPU, synchronous GPU, shader/Vulkan debug validation, GPU logging, frame times)."
            }
        }
    }

    pub const fn index(self) -> usize {
        match self {
            Self::Low => 0,
            Self::Medium => 1,
            Self::High => 2,
            Self::Debugging => 3,
        }
    }

    pub fn from_index(index: usize) -> Result<Self, PresetError> {
        Self::ALL
            .get(index)
            .copied()
            .ok_or(PresetError::InvalidChoiceIndex(index))
    }

    pub fn parse(value: &str) -> Result<Self, PresetError> {
        let normalized = value.trim();
        if normalized.eq_ignore_ascii_case("low") {
            Ok(Self::Low)
        } else if normalized.eq_ignore_ascii_case("med")
            || normalized.eq_ignore_ascii_case("medium")
        {
            Ok(Self::Medium)
        } else if normalized.eq_ignore_ascii_case("high") {
            Ok(Self::High)
        } else if normalized.eq_ignore_ascii_case("debug")
            || normalized.eq_ignore_ascii_case("debugging")
        {
            Ok(Self::Debugging)
        } else {
            Err(PresetError::UnknownPreset(normalized.to_owned()))
        }
    }

    pub fn labels() -> impl ExactSizeIterator<Item = &'static str> {
        Self::ALL.iter().map(|preset| preset.label())
    }

    pub const fn entries(self) -> &'static [(EmulatorSetting, &'static str)] {
        match self {
            Self::Low => LOW_ENTRIES,
            Self::Medium => MEDIUM_ENTRIES,
            Self::High => HIGH_ENTRIES,
            Self::Debugging => DEBUGGING_ENTRIES,
        }
    }
}

macro_rules! define_presets {
    ($(($setting:ident, $low:literal, $medium:literal, $high:literal, $debugging:literal)),* $(,)?) => {
        const MANAGED_SETTINGS: &[EmulatorSetting] = &[
            $(EmulatorSetting::$setting),*
        ];
        const LOW_ENTRIES: &[(EmulatorSetting, &str)] = &[
            $((EmulatorSetting::$setting, $low)),*
        ];
        const MEDIUM_ENTRIES: &[(EmulatorSetting, &str)] = &[
            $((EmulatorSetting::$setting, $medium)),*
        ];
        const HIGH_ENTRIES: &[(EmulatorSetting, &str)] = &[
            $((EmulatorSetting::$setting, $high)),*
        ];
        const DEBUGGING_ENTRIES: &[(EmulatorSetting, &str)] = &[
            $((EmulatorSetting::$setting, $debugging)),*
        ];
    };
}

define_presets!(
    // Setting, Low, Medium, High, Debugging
    (ConsoleMode, "0", "1", "1", "1"),
    (CpuAccuracy, "2", "0", "1", "4"),
    (Resolution, "2", "3", "6", "3"),
    (Vsync, "3", "2", "2", "2"),
    (ScalingFilter, "1", "5", "6", "1"),
    (AntiAliasing, "0", "1", "2", "0"),
    (AsyncGpuEmulation, "true", "true", "true", "false"),
    (GpuAccuracy, "0", "0", "1", "1"),
    (DmaAccuracy, "1", "0", "0", "2"),
    (GpuFenceBehavior, "1", "2", "3", "3"),
    (VramUsageMode, "0", "0", "1", "0"),
    (MaxAnisotropy, "1", "0", "5", "1"),
    (AstcRecompression, "1", "2", "0", "0"),
    (UseDiskShaderCache, "true", "true", "true", "false"),
    (UseReactiveFlushing, "false", "true", "true", "true"),
    (BarrierFeedbackLoops, "false", "true", "true", "true"),
    (SyncMemoryOperations, "false", "false", "false", "true"),
    (UseAsyncShaders, "true", "true", "false", "false"),
    (AsyncPresentation, "true", "true", "false", "false"),
    (LogFlushLine, "false", "false", "false", "true"),
    (UseDebugAsserts, "false", "false", "false", "true"),
    (DisableMacroJit, "false", "false", "false", "true"),
    (DisableMacroHle, "false", "false", "false", "true"),
    (RendererDebug, "false", "false", "false", "true"),
    (RendererShaderFeedback, "false", "false", "false", "true"),
    (EnableRenderdocHotkey, "false", "false", "false", "true"),
    (DisableBufferReorder, "false", "false", "false", "true"),
    (GpuLogLevel, "0", "0", "0", "2"),
    (RecordFrameTimes, "false", "false", "false", "true"),
);

#[cfg(test)]
mod tests {
    use super::*;
    use std::collections::BTreeSet;

    #[test]
    fn all_presets_cover_managed_settings_in_identical_order() {
        let unique: BTreeSet<EmulatorSetting> =
            SettingsPreset::MANAGED_SETTINGS.iter().copied().collect();
        assert_eq!(unique.len(), SettingsPreset::MANAGED_SETTINGS.len());

        for preset in SettingsPreset::ALL {
            let entries = preset.entries();
            assert_eq!(entries.len(), SettingsPreset::MANAGED_SETTINGS.len());
            for (idx, &(setting, _)) in entries.iter().enumerate() {
                assert_eq!(
                    setting,
                    SettingsPreset::MANAGED_SETTINGS[idx],
                    "Preset {preset:?} diverged at index {idx}"
                );
            }
        }
    }

    #[test]
    fn parse_handles_aliases_and_rejects_unknown() {
        assert_eq!(SettingsPreset::parse(" low ").unwrap(), SettingsPreset::Low);
        assert_eq!(SettingsPreset::parse("MED").unwrap(), SettingsPreset::Medium);
        assert_eq!(
            SettingsPreset::parse("Medium").unwrap(),
            SettingsPreset::Medium
        );
        assert_eq!(SettingsPreset::parse("high").unwrap(), SettingsPreset::High);
        assert_eq!(
            SettingsPreset::parse("debug").unwrap(),
            SettingsPreset::Debugging
        );
        assert_eq!(
            SettingsPreset::parse("Debugging").unwrap(),
            SettingsPreset::Debugging
        );
        assert_eq!(
            SettingsPreset::parse("ultra"),
            Err(PresetError::UnknownPreset("ultra".to_owned()))
        );
    }

    #[test]
    fn from_index_round_trips_and_rejects_out_of_range() {
        for preset in SettingsPreset::ALL {
            assert_eq!(SettingsPreset::from_index(preset.index()), Ok(preset));
        }
        assert_eq!(
            SettingsPreset::from_index(SettingsPreset::ALL.len()),
            Err(PresetError::InvalidChoiceIndex(SettingsPreset::ALL.len()))
        );
    }

    #[test]
    fn all_presets_are_pairwise_distinct() {
        for (i, a) in SettingsPreset::ALL.iter().enumerate() {
            for b in &SettingsPreset::ALL[i + 1..] {
                assert_ne!(a.entries(), b.entries(), "{a:?} and {b:?} must differ");
            }
        }
    }
}
