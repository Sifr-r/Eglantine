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

    pub const MANAGED_SETTINGS: &'static [EmulatorSetting] = &[
        EmulatorSetting::ConsoleMode,
        EmulatorSetting::CpuAccuracy,
        EmulatorSetting::Resolution,
        EmulatorSetting::Vsync,
        EmulatorSetting::ScalingFilter,
        EmulatorSetting::AntiAliasing,
        EmulatorSetting::AsyncGpuEmulation,
        EmulatorSetting::GpuAccuracy,
        EmulatorSetting::DmaAccuracy,
        EmulatorSetting::GpuFenceBehavior,
        EmulatorSetting::VramUsageMode,
        EmulatorSetting::MaxAnisotropy,
        EmulatorSetting::AstcRecompression,
        EmulatorSetting::UseDiskShaderCache,
        EmulatorSetting::UseReactiveFlushing,
        EmulatorSetting::BarrierFeedbackLoops,
        EmulatorSetting::SyncMemoryOperations,
        EmulatorSetting::UseAsyncShaders,
        EmulatorSetting::AsyncPresentation,
        EmulatorSetting::LogFlushLine,
        EmulatorSetting::UseDebugAsserts,
        EmulatorSetting::DisableMacroJit,
        EmulatorSetting::DisableMacroHle,
        EmulatorSetting::RendererDebug,
        EmulatorSetting::RendererShaderFeedback,
        EmulatorSetting::EnableRenderdocHotkey,
        EmulatorSetting::DisableBufferReorder,
        EmulatorSetting::GpuLogLevel,
        EmulatorSetting::RecordFrameTimes,
    ];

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

const LOW_ENTRIES: &[(EmulatorSetting, &str)] = &[
    (EmulatorSetting::ConsoleMode, "0"),
    (EmulatorSetting::CpuAccuracy, "2"),
    (EmulatorSetting::Resolution, "2"),
    (EmulatorSetting::Vsync, "3"),
    (EmulatorSetting::ScalingFilter, "1"),
    (EmulatorSetting::AntiAliasing, "0"),
    (EmulatorSetting::AsyncGpuEmulation, "true"),
    (EmulatorSetting::GpuAccuracy, "0"),
    (EmulatorSetting::DmaAccuracy, "1"),
    (EmulatorSetting::GpuFenceBehavior, "1"),
    (EmulatorSetting::VramUsageMode, "0"),
    (EmulatorSetting::MaxAnisotropy, "1"),
    (EmulatorSetting::AstcRecompression, "1"),
    (EmulatorSetting::UseDiskShaderCache, "true"),
    (EmulatorSetting::UseReactiveFlushing, "false"),
    (EmulatorSetting::BarrierFeedbackLoops, "false"),
    (EmulatorSetting::SyncMemoryOperations, "false"),
    (EmulatorSetting::UseAsyncShaders, "true"),
    (EmulatorSetting::AsyncPresentation, "true"),
    (EmulatorSetting::LogFlushLine, "false"),
    (EmulatorSetting::UseDebugAsserts, "false"),
    (EmulatorSetting::DisableMacroJit, "false"),
    (EmulatorSetting::DisableMacroHle, "false"),
    (EmulatorSetting::RendererDebug, "false"),
    (EmulatorSetting::RendererShaderFeedback, "false"),
    (EmulatorSetting::EnableRenderdocHotkey, "false"),
    (EmulatorSetting::DisableBufferReorder, "false"),
    (EmulatorSetting::GpuLogLevel, "0"),
    (EmulatorSetting::RecordFrameTimes, "false"),
];

const MEDIUM_ENTRIES: &[(EmulatorSetting, &str)] = &[
    (EmulatorSetting::ConsoleMode, "1"),
    (EmulatorSetting::CpuAccuracy, "0"),
    (EmulatorSetting::Resolution, "3"),
    (EmulatorSetting::Vsync, "2"),
    (EmulatorSetting::ScalingFilter, "5"),
    (EmulatorSetting::AntiAliasing, "1"),
    (EmulatorSetting::AsyncGpuEmulation, "true"),
    (EmulatorSetting::GpuAccuracy, "0"),
    (EmulatorSetting::DmaAccuracy, "0"),
    (EmulatorSetting::GpuFenceBehavior, "2"),
    (EmulatorSetting::VramUsageMode, "0"),
    (EmulatorSetting::MaxAnisotropy, "0"),
    (EmulatorSetting::AstcRecompression, "2"),
    (EmulatorSetting::UseDiskShaderCache, "true"),
    (EmulatorSetting::UseReactiveFlushing, "true"),
    (EmulatorSetting::BarrierFeedbackLoops, "true"),
    (EmulatorSetting::SyncMemoryOperations, "false"),
    (EmulatorSetting::UseAsyncShaders, "true"),
    (EmulatorSetting::AsyncPresentation, "true"),
    (EmulatorSetting::LogFlushLine, "false"),
    (EmulatorSetting::UseDebugAsserts, "false"),
    (EmulatorSetting::DisableMacroJit, "false"),
    (EmulatorSetting::DisableMacroHle, "false"),
    (EmulatorSetting::RendererDebug, "false"),
    (EmulatorSetting::RendererShaderFeedback, "false"),
    (EmulatorSetting::EnableRenderdocHotkey, "false"),
    (EmulatorSetting::DisableBufferReorder, "false"),
    (EmulatorSetting::GpuLogLevel, "0"),
    (EmulatorSetting::RecordFrameTimes, "false"),
];

const HIGH_ENTRIES: &[(EmulatorSetting, &str)] = &[
    (EmulatorSetting::ConsoleMode, "1"),
    (EmulatorSetting::CpuAccuracy, "1"),
    (EmulatorSetting::Resolution, "6"),
    (EmulatorSetting::Vsync, "2"),
    (EmulatorSetting::ScalingFilter, "6"),
    (EmulatorSetting::AntiAliasing, "2"),
    (EmulatorSetting::AsyncGpuEmulation, "true"),
    (EmulatorSetting::GpuAccuracy, "1"),
    (EmulatorSetting::DmaAccuracy, "0"),
    (EmulatorSetting::GpuFenceBehavior, "3"),
    (EmulatorSetting::VramUsageMode, "1"),
    (EmulatorSetting::MaxAnisotropy, "5"),
    (EmulatorSetting::AstcRecompression, "0"),
    (EmulatorSetting::UseDiskShaderCache, "true"),
    (EmulatorSetting::UseReactiveFlushing, "true"),
    (EmulatorSetting::BarrierFeedbackLoops, "true"),
    (EmulatorSetting::SyncMemoryOperations, "false"),
    (EmulatorSetting::UseAsyncShaders, "false"),
    (EmulatorSetting::AsyncPresentation, "false"),
    (EmulatorSetting::LogFlushLine, "false"),
    (EmulatorSetting::UseDebugAsserts, "false"),
    (EmulatorSetting::DisableMacroJit, "false"),
    (EmulatorSetting::DisableMacroHle, "false"),
    (EmulatorSetting::RendererDebug, "false"),
    (EmulatorSetting::RendererShaderFeedback, "false"),
    (EmulatorSetting::EnableRenderdocHotkey, "false"),
    (EmulatorSetting::DisableBufferReorder, "false"),
    (EmulatorSetting::GpuLogLevel, "0"),
    (EmulatorSetting::RecordFrameTimes, "false"),
];

const DEBUGGING_ENTRIES: &[(EmulatorSetting, &str)] = &[
    (EmulatorSetting::ConsoleMode, "1"),
    (EmulatorSetting::CpuAccuracy, "4"),
    (EmulatorSetting::Resolution, "3"),
    (EmulatorSetting::Vsync, "2"),
    (EmulatorSetting::ScalingFilter, "1"),
    (EmulatorSetting::AntiAliasing, "0"),
    (EmulatorSetting::AsyncGpuEmulation, "false"),
    (EmulatorSetting::GpuAccuracy, "1"),
    (EmulatorSetting::DmaAccuracy, "2"),
    (EmulatorSetting::GpuFenceBehavior, "3"),
    (EmulatorSetting::VramUsageMode, "0"),
    (EmulatorSetting::MaxAnisotropy, "1"),
    (EmulatorSetting::AstcRecompression, "0"),
    (EmulatorSetting::UseDiskShaderCache, "false"),
    (EmulatorSetting::UseReactiveFlushing, "true"),
    (EmulatorSetting::BarrierFeedbackLoops, "true"),
    (EmulatorSetting::SyncMemoryOperations, "true"),
    (EmulatorSetting::UseAsyncShaders, "false"),
    (EmulatorSetting::AsyncPresentation, "false"),
    (EmulatorSetting::LogFlushLine, "true"),
    (EmulatorSetting::UseDebugAsserts, "true"),
    (EmulatorSetting::DisableMacroJit, "true"),
    (EmulatorSetting::DisableMacroHle, "true"),
    (EmulatorSetting::RendererDebug, "true"),
    (EmulatorSetting::RendererShaderFeedback, "true"),
    (EmulatorSetting::EnableRenderdocHotkey, "true"),
    (EmulatorSetting::DisableBufferReorder, "true"),
    (EmulatorSetting::GpuLogLevel, "2"),
    (EmulatorSetting::RecordFrameTimes, "true"),
];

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
