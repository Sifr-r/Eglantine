// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

use crate::library::replace;
use crate::settings_presets::{GamePresetState, PresetError, SettingsPreset};
use serde::{Deserialize, Serialize};
use std::collections::BTreeMap;
use std::fs;
use std::io::{self, Write};
use std::path::{Path, PathBuf};

#[derive(Clone, Copy, Debug, Default, Deserialize, Ord, PartialEq, PartialOrd, Eq, Serialize)]
#[serde(rename_all = "snake_case")]
pub enum CoreBackend {
    #[default]
    Auto,
    Nx1,
    Nx2,
}

impl CoreBackend {
    pub const fn as_str(self) -> &'static str {
        match self {
            Self::Auto => "auto",
            Self::Nx1 => "nx1",
            Self::Nx2 => "nx2",
        }
    }

    pub const fn label(self) -> &'static str {
        match self {
            Self::Auto => "Auto",
            Self::Nx1 => "Switch 1 (NX1)",
            Self::Nx2 => "Switch 2 (NX2)",
        }
    }

    pub fn parse(value: &str) -> Option<Self> {
        let normalized = value.trim();
        if normalized.eq_ignore_ascii_case("auto") {
            Some(Self::Auto)
        } else if normalized.eq_ignore_ascii_case("nx1") {
            Some(Self::Nx1)
        } else if normalized.eq_ignore_ascii_case("nx2") {
            Some(Self::Nx2)
        } else {
            None
        }
    }
}

const INDEX_STRS: [&str; 48] = [
    "0", "1", "2", "3", "4", "5", "6", "7", "8", "9", "10", "11", "12", "13", "14", "15", "16",
    "17", "18", "19", "20", "21", "22", "23", "24", "25", "26", "27", "28", "29", "30", "31",
    "32", "33", "34", "35", "36", "37", "38", "39", "40", "41", "42", "43", "44", "45", "46",
    "47",
];

type Choice = (&'static str, &'static str);

#[derive(Clone, Copy)]
enum Choices {
    Indexed(&'static [&'static str]),
    Keyed(&'static [Choice]),
}

impl Choices {
    const fn len(self) -> usize {
        match self {
            Self::Indexed(labels) => labels.len(),
            Self::Keyed(pairs) => pairs.len(),
        }
    }

    fn code(self, index: usize) -> Option<&'static str> {
        match self {
            Self::Indexed(labels) => (index < labels.len())
                .then(|| INDEX_STRS.get(index).copied())
                .flatten(),
            Self::Keyed(pairs) => pairs.get(index).map(|(code, _)| *code),
        }
    }

    fn label(self, index: usize) -> Option<&'static str> {
        match self {
            Self::Indexed(labels) => labels.get(index).copied(),
            Self::Keyed(pairs) => pairs.get(index).map(|(_, label)| *label),
        }
    }

    fn index_of_code(self, code: &str) -> Option<usize> {
        match self {
            Self::Indexed(labels) => INDEX_STRS[..labels.len()].iter().position(|c| *c == code),
            Self::Keyed(pairs) => pairs.iter().position(|(c, _)| *c == code),
        }
    }

    fn contains_code(self, code: &str) -> bool {
        self.index_of_code(code).is_some()
    }

    fn labels(self) -> ChoiceLabels {
        match self {
            Self::Indexed(labels) => ChoiceLabels::Indexed(labels.iter()),
            Self::Keyed(pairs) => ChoiceLabels::Keyed(pairs.iter()),
        }
    }
}

enum ChoiceLabels {
    Indexed(std::slice::Iter<'static, &'static str>),
    Keyed(std::slice::Iter<'static, Choice>),
}

impl Iterator for ChoiceLabels {
    type Item = &'static str;

    fn next(&mut self) -> Option<Self::Item> {
        match self {
            Self::Indexed(iter) => iter.next().copied(),
            Self::Keyed(iter) => iter.next().map(|(_, label)| *label),
        }
    }

    fn size_hint(&self) -> (usize, Option<usize>) {
        match self {
            Self::Indexed(iter) => iter.size_hint(),
            Self::Keyed(iter) => iter.size_hint(),
        }
    }
}

impl ExactSizeIterator for ChoiceLabels {}

struct SettingInfo {
    section: &'static str,
    key: &'static str,
    label: &'static str,
    choices: Choices,
    default: usize,
}

impl SettingInfo {
    fn choice_code(&self, index: usize) -> Result<&'static str, String> {
        self.choices
            .code(index)
            .ok_or_else(|| format!("Invalid choice {index} for {}.", self.label))
    }
}

const BOOL_CHOICES: &[Choice] = &[("false", "Off"), ("true", "On")];
const CORE_BACKEND_CHOICES: &[Choice] = &[
    (CoreBackend::Auto.as_str(), CoreBackend::Auto.label()),
    (CoreBackend::Nx1.as_str(), CoreBackend::Nx1.label()),
    (CoreBackend::Nx2.as_str(), CoreBackend::Nx2.label()),
];
const APPLET_MODES: &[&str] = &["HLE", "LLE", "Disabled"];
const CLOCK_MODES: &[&str] = &["Normal", "Boost", "Overclock"];
const UNSWIZZLE_LEVELS: &[&str] = &["Very Low", "Low", "Normal", "Medium", "High"];

const fn bool_info(
    section: &'static str,
    key: &'static str,
    label: &'static str,
    default_on: bool,
) -> SettingInfo {
    SettingInfo {
        section,
        key,
        label,
        choices: Choices::Keyed(BOOL_CHOICES),
        default: if default_on { 1 } else { 0 },
    }
}

const fn applet_info(key: &'static str, label: &'static str, default_lle: bool) -> SettingInfo {
    SettingInfo {
        section: "LibraryApplet",
        key,
        label,
        choices: Choices::Indexed(APPLET_MODES),
        default: if default_lle { 1 } else { 0 },
    }
}

macro_rules! define_settings {
    (
        $(
            group $group:ident {
                $( $(#[$attr:ident])? $variant:ident => $kind:ident ( $($args:tt)* ) ),* $(,)?
            }
        )*
    ) => {
        #[derive(Clone, Copy, Debug, Deserialize, Ord, PartialEq, PartialOrd, Eq, Serialize)]
        #[serde(rename_all = "snake_case")]
        pub enum EmulatorSetting {
            $( $($variant),* ),*
        }

        impl EmulatorSetting {
            pub const ALL: &'static [Self] = &[
                $( $(Self::$variant),* ),*
            ];

            $(
                pub const $group: &'static [Self] = define_settings!(@cat_slice [] $( $(#[$attr])? $variant )*);
            )*

            pub fn label(self) -> &'static str {
                self.info().label
            }

            pub fn choice_labels(self) -> impl ExactSizeIterator<Item = &'static str> {
                self.info().choices.labels()
            }

            pub fn is_valid_code(self, code: &str) -> bool {
                self.info().choices.contains_code(code)
            }

            fn info(self) -> SettingInfo {
                match self {
                    $(
                        $(
                            Self::$variant => define_settings!(@info $kind ( $($args)* )),
                        )*
                    )*
                }
            }
        }
    };
    (@cat_slice [$($acc:expr),*]) => {
        &[ $($acc),* ]
    };
    (@cat_slice [$($acc:expr),*] #[no_category] $variant:ident $($rest:tt)*) => {
        define_settings!(@cat_slice [$($acc),*] $($rest)*)
    };
    (@cat_slice [$($acc:expr),*] $variant:ident $($rest:tt)*) => {
        define_settings!(@cat_slice [$($acc,)* Self::$variant] $($rest)*)
    };
    (@info bool ($section:expr, $key:expr, $label:expr, $default_on:expr)) => {
        bool_info($section, $key, $label, $default_on)
    };
    (@info applet ($key:expr, $label:expr, $default_lle:expr)) => {
        applet_info($key, $label, $default_lle)
    };
    (@info indexed ($section:expr, $key:expr, $label:expr, $default:expr, $choices:expr)) => {
        SettingInfo {
            section: $section,
            key: $key,
            label: $label,
            choices: Choices::Indexed($choices),
            default: $default,
        }
    };
    (@info keyed ($section:expr, $key:expr, $label:expr, $default:expr, $choices:expr)) => {
        SettingInfo {
            section: $section,
            key: $key,
            label: $label,
            choices: Choices::Keyed($choices),
            default: $default,
        }
    };
}

define_settings! {
    group EMULATION_SETTINGS {
        #[no_category]
        CoreBackend => keyed("GPUI", "core_backend", "Core backend", 0, CORE_BACKEND_CHOICES),
        UseMultiCore => bool("Core", "use_multi_core", "Multicore emulation", true),
        MemoryLayout => indexed("Core", "memory_layout_mode", "Memory layout", 0, &["4 GB (Default)", "6 GB", "8 GB", "10 GB", "12 GB"]),
        UseSpeedLimit => bool("Core", "use_speed_limit", "Limit speed", true),
        SpeedLimit => keyed("Core", "speed_limit", "Speed limit", 3, &[
            ("25", "25%"), ("50", "50%"), ("75", "75%"), ("100", "100%"),
            ("125", "125%"), ("150", "150%"), ("200", "200%"), ("300", "300%"), ("400", "400%"),
        ]),
        SlowSpeedLimit => keyed("Core", "slow_speed_limit", "Slow speed limit", 2, &[
            ("10", "10%"), ("25", "25%"), ("50", "50%"), ("75", "75%"), ("100", "100%"),
        ]),
        TurboSpeedLimit => keyed("Core", "turbo_speed_limit", "Turbo speed limit", 2, &[
            ("125", "125%"), ("150", "150%"), ("200", "200%"), ("250", "250%"),
            ("300", "300%"), ("400", "400%"), ("500", "500%"),
        ]),
        SyncCoreSpeed => bool("Core", "sync_core_speed", "Sync core speed", false),
        UserProfile => indexed("GPUI", "user_profile", "User profile", 0, &[
            "Profile 1", "Profile 2", "Profile 3", "Profile 4",
            "Profile 5", "Profile 6", "Profile 7", "Profile 8",
        ]),
    }

    group SYSTEM_SETTINGS {
        ConsoleMode => indexed("System", "use_docked_mode", "Console mode", 0, &["Handheld", "Docked"]),
        Language => indexed("System", "language_index", "System language", 1, &[
            "Japanese", "English (US)", "French", "German", "Italian", "Spanish", "Chinese",
            "Korean", "Dutch", "Portuguese", "Russian", "Taiwanese", "English (UK)",
            "French (Canada)", "Spanish (Latin America)", "Chinese (Simplified)",
            "Chinese (Traditional)", "Portuguese (Brazil)", "Polish", "Thai",
        ]),
        Region => indexed("System", "region_index", "Region", 1, &[
            "Japan", "USA", "Europe", "Australia", "China", "Korea", "Taiwan",
        ]),
        TimeZone => indexed("System", "time_zone_index", "Time zone", 0, &[
            "Auto", "Default (GMT)", "CET", "CST6CDT", "Cuba", "EET", "Egypt", "Eire", "EST",
            "EST5EDT", "GB", "GB-Eire", "GMT", "GMT+0", "GMT-0", "GMT0", "Greenwich", "Hongkong",
            "HST", "Iceland", "Iran", "Israel", "Jamaica", "Japan", "Kwajalein", "Libya", "MET",
            "MST", "MST7MDT", "Navajo", "NZ", "NZ-CHAT", "Poland", "Portugal", "PRC", "PST8PDT",
            "ROC", "ROK", "Singapore", "Turkey", "UCT", "Universal", "UTC", "W-SU", "WET", "Zulu",
        ]),
        CpuClock => indexed("System", "fast_cpu_time", "CPU clock", 0, CLOCK_MODES),
        GpuClock => indexed("System", "fast_gpu_time", "GPU clock", 1, CLOCK_MODES),
        CustomRtcEnabled => bool("System", "custom_rtc_enabled", "Custom RTC", false),
        RngSeedEnabled => bool("System", "rng_seed_enabled", "Custom RNG seed", false),
        AirplaneMode => bool("Services", "airplane_mode", "Airplane mode", true),
        UseVirtualSd => bool("Data%20Storage", "use_virtual_sd", "Virtual SD card", true),
        ExtContentFromGameDirs => bool("Data%20Storage", "ext_content_from_game_dirs", "Load updates/DLC from game folders", true),
    }

    group CPU_SETTINGS {
        CpuBackend => indexed("Cpu", "cpu_backend", "CPU backend", 0, &["Dynarmic", "NCE"]),
        CpuAccuracy => indexed("Cpu", "cpu_accuracy", "CPU accuracy", 0, &[
            "Auto", "Accurate", "Unsafe", "Paranoid", "Debugging",
        ]),
        UseCustomCpuTicks => bool("Cpu", "use_custom_cpu_ticks", "Custom CPU ticks", false),
        CpuTicks => keyed("Cpu", "cpu_ticks", "CPU ticks", 3, &[
            ("77", "77"), ("5000", "5000"), ("10000", "10000"), ("16000", "16000"),
            ("24000", "24000"), ("32000", "32000"), ("48000", "48000"), ("65535", "65535"),
        ]),
        Prefer3dVcache => bool("Cpu", "prefer_3d_vcache", "Prefer 3D V-Cache cores", true),
        CpuoptFastmem => bool("Cpu", "cpuopt_fastmem", "Enable fastmem", true),
        CpuoptFastmemExclusives => bool("Cpu", "cpuopt_fastmem_exclusives", "Fastmem exclusives", true),
        CpuoptUnsafeHostMmu => bool("Cpu", "cpuopt_unsafe_host_mmu", "Unsafe host MMU", true),
        CpuoptUnsafeUnfuseFma => bool("Cpu", "cpuopt_unsafe_unfuse_fma", "Unsafe unfuse FMA", true),
        CpuoptUnsafeReduceFpError => bool("Cpu", "cpuopt_unsafe_reduce_fp_error", "Unsafe reduce FP error", true),
        CpuoptUnsafeIgnoreStandardFpcr => bool("Cpu", "cpuopt_unsafe_ignore_standard_fpcr", "Unsafe ignore FPCR", true),
        CpuoptUnsafeInaccurateNan => bool("Cpu", "cpuopt_unsafe_inaccurate_nan", "Unsafe inaccurate NaN", true),
        CpuoptUnsafeFastmemCheck => bool("Cpu", "cpuopt_unsafe_fastmem_check", "Unsafe skip fastmem check", true),
        CpuoptUnsafeIgnoreGlobalMonitor => bool("Cpu", "cpuopt_unsafe_ignore_global_monitor", "Unsafe ignore global monitor", true),
        CpuoptPageTables => bool("Cpu", "cpuopt_page_tables", "CPU opt: page tables", true),
        CpuoptBlockLinking => bool("Cpu", "cpuopt_block_linking", "CPU opt: block linking", true),
        CpuoptReturnStackBuffer => bool("Cpu", "cpuopt_return_stack_buffer", "CPU opt: return stack buffer", true),
        CpuoptFastDispatcher => bool("Cpu", "cpuopt_fast_dispatcher", "CPU opt: fast dispatcher", true),
        CpuoptContextElimination => bool("Cpu", "cpuopt_context_elimination", "CPU opt: context elimination", true),
        CpuoptConstProp => bool("Cpu", "cpuopt_const_prop", "CPU opt: constant propagation", true),
        CpuoptMiscIr => bool("Cpu", "cpuopt_misc_ir", "CPU opt: misc IR", true),
        CpuoptReduceMisalignChecks => bool("Cpu", "cpuopt_reduce_misalign_checks", "CPU opt: reduce misalign checks", true),
        CpuoptRecompileExclusives => bool("Cpu", "cpuopt_recompile_exclusives", "CPU opt: recompile exclusives", true),
        CpuoptIgnoreMemoryAborts => bool("Cpu", "cpuopt_ignore_memory_aborts", "CPU opt: ignore memory aborts", true),
    }

    group GRAPHICS_SETTINGS {
        Renderer => keyed("Renderer", "backend", "Renderer", 0, &[
            ("1", "Vulkan"), ("0", "OpenGL"), ("3", "OpenGL (GLASM)"),
            ("4", "OpenGL (SPIR-V)"), ("2", "Null"),
        ]),
        VulkanDevice => indexed("Renderer", "vulkan_device", "Vulkan device", 0, &[
            "Device 0", "Device 1", "Device 2", "Device 3",
        ]),
        Resolution => indexed("Renderer", "resolution_setup", "Resolution scale", 3, &[
            "0.25×", "0.5×", "0.75×", "1×", "1.25×", "1.5×", "2×", "3×", "4×", "5×", "6×", "7×", "8×",
        ]),
        Vsync => indexed("Renderer", "use_vsync", "VSync", 2, &["Off", "Mailbox", "On", "Adaptive"]),
        ScalingFilter => indexed("Renderer", "scaling_filter", "Window adapting filter", 5, &[
            "Nearest Neighbor", "Bilinear", "Bicubic", "Gaussian", "Lanczos", "ScaleForce",
            "FSR 1.0", "Area", "Zero-Tangent", "B-Spline", "Mitchell", "Spline-1", "MMPX",
            "SGSR", "SGSR Edge", "FSR 3",
        ]),
        FsrSharpening => keyed("Renderer", "fsr_sharpening_slider", "FSR sharpness", 2, &[
            ("0", "0%"), ("10", "10%"), ("25", "25%"), ("50", "50%"), ("75", "75%"),
            ("100", "100%"), ("125", "125%"), ("150", "150%"), ("175", "175%"), ("200", "200%"),
        ]),
        AntiAliasing => indexed("Renderer", "anti_aliasing", "Anti-aliasing", 1, &["None", "FXAA", "SMAA"]),
        AspectRatio => indexed("Renderer", "aspect_ratio", "Aspect ratio", 0, &[
            "16:9", "4:3", "21:9", "16:10", "Stretch",
        ]),
        FullscreenMode => indexed("Renderer", "fullscreen_mode", "Fullscreen mode", if cfg!(windows) { 0 } else { 1 }, &[
            "Borderless", "Exclusive",
        ]),
        GameDisplay => keyed("GPUI", "game_fullscreen", "Game display", 0, &[
            ("false", "Windowed"), ("true", "Fullscreen"),
        ]),
        AsyncGpuEmulation => bool("Renderer", "use_asynchronous_gpu_emulation", "Asynchronous GPU", true),
        NvidiaDlss => bool("Renderer", "nvidia_dlss", "NVIDIA DLSS", false),
        NvidiaDlssQuality => indexed("Renderer", "nvidia_dlss_quality", "DLSS quality", 2, &[
            "Performance", "Balanced", "Quality", "DLAA",
        ]),
        PostShaderEnabled => bool("Renderer", "post_shader_enabled", "Post-processing shader", true),
        FrameGen => bool("Renderer", "frame_gen", "Frame generation", false),
        FrameGenType => indexed("Renderer", "frame_gen_type", "Frame gen backend", 1, &["LSFG", "FSR 3"]),
        FrameGenMultiplier => keyed("Renderer", "frame_gen_multiplier", "Frame gen multiplier", 0, &[
            ("2", "2×"), ("3", "3×"), ("4", "4×"),
        ]),
        FrameGenTargetRate => keyed("Renderer", "frame_gen_target_rate", "Frame gen target FPS", 0, &[
            ("0", "Auto"), ("60", "60 FPS"), ("90", "90 FPS"), ("120", "120 FPS"),
            ("144", "144 FPS"), ("165", "165 FPS"), ("240", "240 FPS"),
        ]),
        FrameGenFlowScaleAuto => bool("Renderer", "frame_gen_flow_scale_auto", "Frame gen auto flow scale", true),
        FrameGenFlowScale => keyed("Renderer", "frame_gen_flow_scale", "Frame gen flow scale", 2, &[
            ("25", "25%"), ("50", "50%"), ("75", "75%"), ("100", "100%"),
        ]),
        FrameGenQueueTarget => indexed("Renderer", "frame_gen_queue_target", "Frame gen queue target", 0, &["0", "1", "2"]),
    }

    group GRAPHICS_ADVANCED_SETTINGS {
        GpuAccuracy => indexed("Renderer", "gpu_accuracy", "GPU accuracy", 0, &["Low", "High"]),
        DmaAccuracy => indexed("Renderer", "dma_accuracy", "DMA accuracy", 0, &["Default", "Unsafe", "Safe"]),
        GpuFenceBehavior => indexed("Renderer", "gpu_fence_behavior", "GPU fence behavior", 0, &[
            "Default", "Immediate", "Balanced", "Accurate",
        ]),
        VramUsageMode => indexed("Renderer", "vram_usage_mode", "VRAM usage mode", 0, &["Conservative", "Aggressive"]),
        NvdecEmulation => indexed("Renderer", "nvdec_emulation", "NVDEC video decoding", 1, &["Off", "CPU", "GPU"]),
        MaxAnisotropy => indexed("Renderer", "max_anisotropy", "Anisotropic filtering", 0, &[
            "Automatic", "Default", "2×", "4×", "8×", "16×",
        ]),
        AccelerateAstc => indexed("Renderer", "accelerate_astc", "ASTC decoding", 1, &["CPU", "GPU", "CPU Async"]),
        AstcRecompression => indexed("Renderer", "astc_recompression", "ASTC recompression", 2, &[
            "Uncompressed", "BC1", "BC3",
        ]),
        FramePacingMode => indexed("Renderer", "frame_pacing_mode", "Frame pacing", 0, &[
            "Auto", "30 FPS", "60 FPS", "90 FPS", "120 FPS",
        ]),
        UseDiskShaderCache => bool("Renderer", "use_disk_shader_cache", "Disk pipeline cache", true),
        UseVulkanDriverPipelineCache => bool("Renderer", "use_vulkan_driver_pipeline_cache", "Vulkan driver pipeline cache", true),
        UseMeshShaders => bool("Renderer", "use_mesh_shaders", "Mesh shaders (VK_EXT_mesh_shader)", true),
        PrivateDriverShaderCache => bool("Renderer", "private_driver_shader_cache", "Private driver shader cache", true),
        DriverShaderCacheSize => keyed("Renderer", "driver_shader_cache_size", "Driver shader cache limit", 3, &[
            ("1", "1 GiB"), ("2", "2 GiB"), ("5", "5 GiB"), ("10", "10 GiB"),
            ("20", "20 GiB"), ("50", "50 GiB"), ("100", "100 GiB"),
        ]),
        ColdHintMode => indexed("Renderer", "cold_hint_mode", "Cold memory paging", 0, &[
            "Off", "When RAM is low", "Always",
        ]),
        UseReactiveFlushing => bool("Renderer", "use_reactive_flushing", "Reactive flushing", true),
        BarrierFeedbackLoops => bool("Renderer", "barrier_feedback_loops", "Barrier feedback loops", true),
        SyncMemoryOperations => bool("Renderer", "sync_memory_operations", "Sync memory operations", false),
        ForceMaxClock => bool("Renderer", "force_max_clock", "Force maximum clocks", false),
        EnableComputePipelines => bool("Renderer", "enable_compute_pipelines", "Asynchronous compute", false),
        UseVideoFramerate => bool("Renderer", "use_video_framerate", "Use video framerate", false),
        EnableBufferHistory => bool("Renderer", "enable_buffer_history", "Enable buffer history", false),
        UseAsyncShaders => bool("Renderer", "use_asynchronous_shaders", "Asynchronous shader building", true),
        AsyncPresentation => bool("Renderer", "async_presentation", "Asynchronous presentation", true),
        SkipCpuInnerInvalidation => bool("Renderer", "skip_cpu_inner_invalidation", "Skip CPU inner invalidation", false),
        FixBloomEffects => bool("Renderer", "fix_bloom_effects", "Fix bloom effects", false),
        EmulateBgr565 => bool("Renderer", "emulate_bgr565", "Emulate BGR565", false),
        GpuUnswizzleEnabled => bool("Renderer", "gpu_unswizzle_enabled", "GPU texture unswizzling", false),
        GpuUnswizzleTextureSize => indexed("Renderer", "gpu_unswizzle_texture_size", "Unswizzle texture size", 3, &[
            "Very Small", "Small", "Normal", "Large", "Very Large",
        ]),
        GpuUnswizzleStreamSize => indexed("Renderer", "gpu_unswizzle_stream_size", "Unswizzle stream size", 3, UNSWIZZLE_LEVELS),
        GpuUnswizzleChunkSize => indexed("Renderer", "gpu_unswizzle_chunk_size", "Unswizzle chunk size", 3, UNSWIZZLE_LEVELS),
        DynaState => indexed("Renderer", "dyna_state", "Extended dynamic state", 2, &[
            "Disabled", "EDS1", "EDS2", "EDS3",
        ]),
        SampleShading => keyed("Renderer", "sample_shading_fraction", "Sample shading", 0, &[
            ("0", "0%"), ("25", "25%"), ("50", "50%"), ("75", "75%"), ("100", "100%"),
        ]),
        VertexInputDynamicState => bool("Renderer", "vertex_input_dynamic_state", "Vertex input dynamic state", true),
        Mkw30fps => bool("Renderer", "mkw_30fps", "Mario Kart World 30 FPS", false),
        MkwDynamicFps => bool("Renderer", "mkw_dynamic_fps", "Mario Kart World dynamic FPS", false),
        Hyrule30fps => bool("Renderer", "hyrule_30fps", "Hyrule Warriors 30 FPS", false),
        HyruleDynamicFps => bool("Renderer", "hyrule_dynamic_fps", "Hyrule Warriors dynamic FPS", false),
    }

    group AUDIO_SETTINGS {
        AudioEngine => indexed("Audio", "output_engine", "Audio output engine", 0, &["Auto", "Cubeb", "SDL3", "Null"]),
        SoundMode => indexed("System", "sound_index", "Sound mode", 1, &["Mono", "Stereo", "Surround"]),
        Volume => keyed("Audio", "volume", "Volume", 4, &[
            ("0", "0%"), ("25", "25%"), ("50", "50%"), ("75", "75%"),
            ("100", "100%"), ("125", "125%"), ("150", "150%"), ("175", "175%"), ("200", "200%"),
        ]),
        AudioMuted => bool("Audio", "audio_muted", "Mute audio", false),
    }

    group APPLETS_SETTINGS {
        CabinetAppletMode => applet("cabinet_applet_mode", "Amiibo / Cabinet applet", true),
        ControllerAppletMode => applet("controller_applet_mode", "Controller applet", false),
        DataEraseAppletMode => applet("data_erase_applet_mode", "Data erase applet", false),
        ErrorAppletMode => applet("error_applet_mode", "Error applet", true),
        NetConnectAppletMode => applet("net_connect_applet_mode", "Network connect applet", true),
        PlayerSelectAppletMode => applet("player_select_applet_mode", "Player select applet", true),
        SwkbdAppletMode => applet("swkbd_applet_mode", "Software keyboard applet", false),
        MiiEditAppletMode => applet("mii_edit_applet_mode", "Mii editor applet", true),
        WebAppletMode => applet("web_applet_mode", "Web applet", false),
        ShopAppletMode => applet("shop_applet_mode", "Shop applet", false),
        PhotoViewerAppletMode => applet("photo_viewer_applet_mode", "Photo viewer applet", true),
        OfflineWebAppletMode => applet("offline_web_applet_mode", "Offline web applet", true),
        LoginShareAppletMode => applet("login_share_applet_mode", "Login share applet", false),
        WifiWebAuthAppletMode => applet("wifi_web_auth_applet_mode", "Wi-Fi web auth applet", false),
        MyPageAppletMode => applet("my_page_applet_mode", "My Page applet", true),
        EnableOverlay => bool("LibraryApplet", "enable_overlay", "Enable applet overlay", false),
    }

    group CONTROLLERS_SETTINGS {
        HomeKey => keyed("GPUI", "home_key", "Home key (keyboard)", 0, &[
            ("F10", "F10"), ("F9", "F9"), ("F8", "F8"), ("Home", "Home"), ("Pause", "Pause"),
        ]),
        HomeButton => keyed("GPUI", "home_button", "Home button (controller)", 0, &[
            ("guide", "Home / Guide"), ("back", "Back / Select"), ("start", "Start / Plus"),
            ("leftstick", "Left Stick Click"), ("rightstick", "Right Stick Click"), ("misc1", "Capture / Misc"),
        ]),
        VibrationEnabled => bool("Controls", "vibration_enabled", "Vibration", true),
        AccurateVibrations => bool("Controls", "enable_accurate_vibrations", "Accurate HD rumble", false),
        MotionEnabled => bool("Controls", "motion_enabled", "Motion controls", true),
        ControllerNavigation => bool("Controls", "controller_navigation", "Controller UI navigation", true),
        EnableJoyconDriver => bool("Controls", "enable_joycon_driver", "Direct Joy-Con driver", true),
        EnableProconDriver => bool("Controls", "enable_procon_driver", "Direct Pro Controller driver", false),
        EnableSwitch2Driver => bool("Controls", "enable_switch2_driver", "Switch 2 controller driver", true),
        Switch2AutoPair => bool("Controls", "switch2_auto_pair", "Switch 2 auto-pair", true),
        Switch2CombineJoycons => bool("Controls", "switch2_combine_joycons", "Switch 2 combine Joy-Cons", true),
        Switch2OpticalMouse => bool("Controls", "switch2_optical_mouse", "Switch 2 optical mouse", true),
        Switch2GyroMouseMode => indexed("Controls", "switch2_gyro_mouse_mode", "Switch 2 gyro mouse", 0, &["Off", "Yaw", "Roll"]),
        Switch2GyroActivationMode => indexed("Controls", "switch2_gyro_activation_mode", "Switch 2 gyro activation", 0, &["Hold", "Toggle"]),
        Switch2GyroSensitivity => keyed("Controls", "switch2_gyro_sensitivity", "Switch 2 gyro sensitivity", 3, &[
            ("10", "10"), ("20", "20"), ("30", "30"), ("40", "40"), ("50", "50"),
            ("75", "75"), ("100", "100"), ("150", "150"), ("200", "200"),
        ]),
        Switch2MouseSensitivity => keyed("Controls", "switch2_mouse_sensitivity", "Switch 2 mouse sensitivity", 2, &[
            ("10", "10"), ("25", "25"), ("50", "50"), ("75", "75"), ("100", "100"), ("150", "150"), ("200", "200"),
        ]),
        DisableWgiXinput => bool("Controls", "disable_wgi_xinput", "Disable WGI XInput", false),
        EnableRawInput => bool("Controls", "enable_raw_input", "Enable raw input", false),
        EnableUdpController => bool("Controls", "enable_udp_controller", "Enable UDP motion server", false),
        MouseEnabled => bool("Controls", "mouse_enabled", "Emulate mouse", false),
        KeyboardEnabled => bool("Controls", "keyboard_enabled", "Emulate keyboard", false),
        EmulateAnalogKeyboard => bool("Controls", "emulate_analog_keyboard", "Analog keyboard", false),
        EnableRingController => bool("Controls", "enable_ring_controller", "Ring-Con controller", true),
        EnableIrSensor => bool("Controls", "enable_ir_sensor", "Joy-Con IR sensor", false),
        RandomAmiiboId => bool("Controls", "random_amiibo_id", "Randomize Amiibo ID", false),
        TasEnable => bool("Controls", "tas_enable", "Enable TAS", false),
        TasLoop => bool("Controls", "tas_loop", "Loop TAS script", false),
        PauseTasOnLoad => bool("Controls", "pause_tas_on_load", "Pause TAS on load", true),
        TouchscreenEnabled => bool("Controls", "touchscreen_enabled", "Touchscreen input", true),
    }

    group DEBUG_SETTINGS {
        LogFlushLine => bool("Miscellaneous", "flush_line", "Flush log on every line", false),
        CensorUsername => bool("Miscellaneous", "censor_username", "Censor username in logs", true),
        UseGdbstub => bool("Debugging", "use_gdbstub", "Enable GDB stub", false),
        EnableMcpServer => bool("Debugging", "enable_mcp_server", "Enable MCP server", false),
        McpAllowWrites => bool("Debugging", "mcp_allow_writes", "MCP allow writes", false),
        DumpExefs => bool("Debugging", "dump_exefs", "Dump ExeFS", false),
        DumpNso => bool("Debugging", "dump_nso", "Dump NSO modules", false),
        EnableFsAccessLog => bool("Debugging", "enable_fs_access_log", "Log filesystem access", false),
        QuestFlag => bool("Debugging", "quest_flag", "Kiosk / Quest flag", false),
        UseDevKeys => bool("Debugging", "use_dev_keys", "Use dev keys", false),
        UseDebugAsserts => bool("Debugging", "use_debug_asserts", "Enable debug assertions", false),
        UseAutoStub => bool("Debugging", "use_auto_stub", "Auto-stub unimplemented services", false),
        EnableAllControllers => bool("Debugging", "enable_all_controllers", "Enable all controller types", false),
        PerformVulkanCheck => bool("Debugging", "perform_vulkan_check", "Vulkan startup check", true),
        DisableWebApplet => bool("Debugging", "disable_web_applet", "Disable web applet", true),
        DisableMacroJit => bool("Debugging", "disable_macro_jit", "Disable GPU macro JIT", false),
        DisableMacroHle => bool("Debugging", "disable_macro_hle", "Disable GPU macro HLE", false),
        RendererDebug => bool("Renderer", "debug", "GPU debug validation", false),
        RendererShaderFeedback => bool("Renderer", "shader_feedback", "Shader feedback", false),
        EnableNsightAftermath => bool("Renderer", "nsight_aftermath", "NVIDIA Nsight Aftermath", false),
        DisableShaderLoopSafetyChecks => bool("Renderer", "disable_shader_loop_safety_checks", "Disable shader loop safety checks", false),
        EnableRenderdocHotkey => bool("Renderer", "renderdoc_hotkey", "RenderDoc capture hotkey", false),
        DisableBufferReorder => bool("Renderer", "disable_buffer_reorder", "Disable buffer reorder", false),
        GpuLogLevel => indexed("Debugging", "gpu_log_level", "GPU log level", 0, &[
            "Off", "Errors", "Standard", "Verbose", "All",
        ]),
        GpuLogVulkanCalls => bool("Debugging", "gpu_log_vulkan_calls", "GPU log: Vulkan calls", true),
        GpuLogShaderDumps => bool("Debugging", "gpu_log_shader_dumps", "GPU log: shader dumps", false),
        GpuLogMemoryTracking => bool("Debugging", "gpu_log_memory_tracking", "GPU log: memory tracking", true),
        GpuLogDriverDebug => bool("Debugging", "gpu_log_driver_debug", "GPU log: driver debug", true),
        RecordFrameTimes => bool("Debugging", "record_frame_times", "Record frame times", false),
    }
}

pub struct EmulatorConfig {
    path: PathBuf,
    ini: Ini,
}

type Overrides = BTreeMap<PathBuf, BTreeMap<EmulatorSetting, String>>;

fn lookup_override<'a>(
    overrides: &'a Overrides,
    game: &Path,
) -> Option<&'a BTreeMap<EmulatorSetting, String>> {
    overrides
        .get(game)
        .or_else(|| game.canonicalize().ok().and_then(|canon| overrides.get(&canon)))
}

impl EmulatorConfig {
    pub fn load(dir: &Path) -> Result<Self, String> {
        let path = dir.join("emulator.ini");
        let ini = match read_optional(&path)? {
            Some(ini) => ini,
            None => {
                let mut imported = Ini::default();
                if let Some(qt) = read_optional(&dir.with_file_name("qt-config.ini"))? {
                    for &setting in EmulatorSetting::ALL {
                        let info = setting.info();
                        if info.section == "GPUI" {
                            continue;
                        }
                        if let Some(value) = qt
                            .setting(&info)
                            .filter(|value| info.choices.contains_code(value))
                        {
                            imported.set_setting(&info, value);
                        }
                    }
                }
                replace(&path, imported.as_string().as_bytes())?;
                imported
            }
        };
        Ok(Self { path, ini })
    }

    pub fn value(&self, setting: EmulatorSetting) -> &'static str {
        self.value_index(setting)
            .and_then(|index| setting.info().choices.label(index))
            .unwrap_or("Custom")
    }

    pub fn cycle(&mut self, setting: EmulatorSetting, direction: i32) -> Result<(), String> {
        if direction == 0 {
            return Ok(());
        }
        // SDL may have written settings since construction. Preserve every unedited value.
        let ini = read_optional(&self.path)?.unwrap_or_default();
        let info = setting.info();
        let index = value_index(&ini, &info).unwrap_or(info.default) as i32;
        let next = (index + direction.signum()).rem_euclid(info.choices.len() as i32) as usize;
        let code = info.choice_code(next)?;
        self.write_setting(ini, &info, code)
    }

    pub fn set_choice(&mut self, setting: EmulatorSetting, index: usize) -> Result<(), String> {
        let info = setting.info();
        let code = info.choice_code(index)?;
        let ini = read_optional(&self.path)?.unwrap_or_default();
        self.write_setting(ini, &info, code)
    }

    fn write_setting(&mut self, mut ini: Ini, info: &SettingInfo, code: &str) -> Result<(), String> {
        if ini.setting(info) != Some(code) {
            ini.set_setting(info, code);
            replace(&self.path, ini.as_string().as_bytes())?;
        }
        self.ini = ini;
        Ok(())
    }

    pub fn path(&self) -> &Path {
        &self.path
    }

    pub fn game_fullscreen(&self) -> bool {
        self.value_index(EmulatorSetting::GameDisplay) == Some(1)
    }

    pub fn home_key(&self) -> &'static str {
        self.code_value(EmulatorSetting::HomeKey)
    }

    pub fn home_button(&self) -> &'static str {
        self.code_value(EmulatorSetting::HomeButton)
    }

    pub fn user_profile(&self) -> u8 {
        self.code_value(EmulatorSetting::UserProfile)
            .parse()
            .unwrap_or(0)
    }

    pub fn core_backend(&self) -> CoreBackend {
        CoreBackend::parse(self.code_value(EmulatorSetting::CoreBackend)).unwrap_or_default()
    }

    pub fn game_core_backend(&self, game: &Path) -> Result<CoreBackend, String> {
        let overrides = self.read_overrides()?;
        let override_value = lookup_override(&overrides, game)
            .and_then(|settings| settings.get(&EmulatorSetting::CoreBackend))
            .and_then(|value| CoreBackend::parse(value));
        Ok(override_value.unwrap_or_else(|| self.core_backend()))
    }

    pub fn set_game_core_backend(&self, game: &Path, backend: CoreBackend) -> Result<(), String> {
        if backend == CoreBackend::Auto {
            return self.clear_game(game, EmulatorSetting::CoreBackend);
        }
        let mut overrides = self.read_overrides()?;
        overrides
            .entry(game.to_owned())
            .or_default()
            .insert(EmulatorSetting::CoreBackend, backend.as_str().into());
        self.save_overrides(&overrides)
    }

    fn code_value(&self, setting: EmulatorSetting) -> &'static str {
        let info = setting.info();
        self.value_index(setting)
            .and_then(|index| info.choices.code(index))
            .or_else(|| info.choices.code(info.default))
            .unwrap_or_default()
    }

    pub fn game_value(
        &self,
        game: &Path,
        setting: EmulatorSetting,
    ) -> Result<Option<&'static str>, String> {
        let overrides = self.read_overrides()?;
        Ok(lookup_override(&overrides, game)
            .and_then(|settings| settings.get(&setting))
            .map(|value| {
                let choices = setting.info().choices;
                choices
                    .index_of_code(value)
                    .and_then(|index| choices.label(index))
                    .unwrap_or("Custom")
            }))
    }

    pub fn cycle_game(
        &self,
        game: &Path,
        setting: EmulatorSetting,
        direction: i32,
    ) -> Result<(), String> {
        if direction == 0 {
            return Ok(());
        }
        let overrides = self.read_overrides()?;
        let info = setting.info();
        let current = overrides
            .get(game)
            .and_then(|settings| settings.get(&setting))
            .and_then(|value| info.choices.index_of_code(value))
            .or_else(|| self.value_index(setting))
            .unwrap_or(info.default);
        let selected =
            (current as i32 + direction.signum()).rem_euclid(info.choices.len() as i32) as usize;
        let code = info.choice_code(selected)?;
        self.write_override(overrides, game, setting, code)
    }

    pub fn set_game_choice(
        &self,
        game: &Path,
        setting: EmulatorSetting,
        index: usize,
    ) -> Result<(), String> {
        let code = setting.info().choice_code(index)?;
        self.write_override(self.read_overrides()?, game, setting, code)
    }

    fn write_override(
        &self,
        mut overrides: Overrides,
        game: &Path,
        setting: EmulatorSetting,
        code: &str,
    ) -> Result<(), String> {
        let settings = overrides.entry(game.to_owned()).or_default();
        if settings.get(&setting).is_some_and(|current| current == code) {
            return Ok(());
        }
        settings.insert(setting, code.into());
        self.save_overrides(&overrides)
    }

    pub fn clear_game(&self, game: &Path, setting: EmulatorSetting) -> Result<(), String> {
        let mut overrides = self.read_overrides()?;
        if let Some(settings) = overrides.get_mut(game) {
            settings.remove(&setting);
            if settings.is_empty() {
                overrides.remove(game);
            }
            self.save_overrides(&overrides)?;
        }
        Ok(())
    }

    pub fn session_file(&self, game: &Path) -> Result<(bool, Option<tempfile::TempPath>), String> {
        let overrides = self.read_overrides()?;
        let Some(settings) = lookup_override(&overrides, game) else {
            return Ok((self.game_fullscreen(), None));
        };
        let mut ini = read_optional(&self.path)?.unwrap_or_default();
        for (setting, value) in settings {
            ini.set_setting(&setting.info(), value);
        }
        let fullscreen = value_index(&ini, &EmulatorSetting::GameDisplay.info()) == Some(1);
        let dir = self
            .path
            .parent()
            .ok_or("Config path has no parent directory")?;
        let write_session = || -> io::Result<tempfile::TempPath> {
            let mut file = tempfile::Builder::new()
                .prefix("game-")
                .suffix(".ini")
                .tempfile_in(dir)?;
            file.write_all(ini.as_string().as_bytes())?;
            file.as_file().sync_all()?;
            Ok(file.into_temp_path())
        };
        let file = write_session().map_err(|error| {
            format!("Could not prepare settings for {}: {error}", game.display())
        })?;
        Ok((fullscreen, Some(file)))
    }

    fn override_path(&self) -> PathBuf {
        self.path.with_file_name("game-overrides.json")
    }

    fn read_overrides(&self) -> Result<Overrides, String> {
        let file = self.override_path();
        let overrides: Overrides = match fs::read(&file) {
            Ok(bytes) => serde_json::from_slice(&bytes)
                .map_err(|error| format!("Invalid {}: {error}", file.display()))?,
            Err(error) if error.kind() == io::ErrorKind::NotFound => return Ok(BTreeMap::new()),
            Err(error) => return Err(format!("Could not read {}: {error}", file.display())),
        };
        for settings in overrides.values() {
            for (setting, value) in settings {
                if !setting.info().choices.contains_code(value) {
                    return Err(format!("Invalid per-game setting value for {setting:?}"));
                }
            }
        }
        Ok(overrides)
    }

    fn save_overrides(&self, overrides: &Overrides) -> Result<(), String> {
        let content = serde_json::to_vec_pretty(overrides)
            .map_err(|error| format!("Could not encode game settings: {error}"))?;
        replace(&self.override_path(), &content)
    }

    fn value_index(&self, setting: EmulatorSetting) -> Option<usize> {
        value_index(&self.ini, &setting.info())
    }

    fn effective_code(&self, setting: EmulatorSetting) -> Option<&'static str> {
        self.value_index(setting)
            .and_then(|index| setting.info().choices.code(index))
    }

    pub fn active_preset(&self) -> Option<SettingsPreset> {
        SettingsPreset::ALL.into_iter().find(|preset| {
            preset
                .entries()
                .iter()
                .all(|&(setting, code)| self.effective_code(setting) == Some(code))
        })
    }

    pub fn apply_preset(&mut self, preset: SettingsPreset) -> Result<(), String> {
        validate_preset(preset)?;
        let mut ini = read_optional(&self.path)?.unwrap_or_default();
        let mut changed = false;
        for &(setting, code) in preset.entries() {
            let info = setting.info();
            if ini.setting(&info) != Some(code) {
                ini.set_setting(&info, code);
                changed = true;
            }
        }
        if changed {
            replace(&self.path, ini.as_string().as_bytes())?;
        }
        self.ini = ini;
        Ok(())
    }

    pub fn active_game_preset(&self, game: &Path) -> Result<GamePresetState, String> {
        let overrides = self.read_overrides()?;
        let Some(game_map) = lookup_override(&overrides, game).filter(|map| {
            SettingsPreset::MANAGED_SETTINGS
                .iter()
                .any(|setting| map.contains_key(setting))
        }) else {
            return Ok(GamePresetState::Global(self.active_preset()));
        };
        let matched = SettingsPreset::ALL.into_iter().find(|preset| {
            preset.entries().iter().all(|&(setting, code)| {
                game_map
                    .get(&setting)
                    .map(String::as_str)
                    .or_else(|| self.effective_code(setting))
                    == Some(code)
            })
        });
        Ok(matched.map_or(GamePresetState::Custom, GamePresetState::Preset))
    }

    pub fn apply_game_preset(&self, game: &Path, preset: SettingsPreset) -> Result<(), String> {
        validate_preset(preset)?;
        let mut overrides = self.read_overrides()?;
        let mut changed = false;
        let settings = overrides.entry(game.to_owned()).or_default();
        for &(setting, code) in preset.entries() {
            if settings.get(&setting).map(String::as_str) != Some(code) {
                settings.insert(setting, code.to_owned());
                changed = true;
            }
        }
        if changed {
            self.save_overrides(&overrides)?;
        }
        Ok(())
    }

    pub fn clear_game_preset(&self, game: &Path) -> Result<(), String> {
        let mut overrides = self.read_overrides()?;
        let mut changed = false;
        if let Some(settings) = overrides.get_mut(game) {
            for setting in SettingsPreset::MANAGED_SETTINGS {
                if settings.remove(setting).is_some() {
                    changed = true;
                }
            }
            if settings.is_empty() {
                overrides.remove(game);
            }
        }
        if changed {
            self.save_overrides(&overrides)?;
        }
        Ok(())
    }
}

fn validate_preset(preset: SettingsPreset) -> Result<(), String> {
    for &(setting, code) in preset.entries() {
        if !setting.is_valid_code(code) {
            return Err(PresetError::InvalidSettingValue {
                preset,
                setting,
                value: code,
            }
            .into());
        }
    }
    Ok(())
}

fn value_index(ini: &Ini, info: &SettingInfo) -> Option<usize> {
    match ini.setting(info) {
        Some(value) => info.choices.index_of_code(value),
        None => Some(info.default),
    }
}

fn read_optional(path: &Path) -> Result<Option<Ini>, String> {
    match fs::read_to_string(path) {
        Ok(content) => Ok(Some(Ini(content
            .trim_start_matches('\u{feff}')
            .lines()
            .map(str::to_owned)
            .collect()))),
        Err(error) if error.kind() == io::ErrorKind::NotFound => Ok(None),
        Err(error) => Err(format!("Could not read {}: {error}", path.display())),
    }
}

#[derive(Default)]
struct Ini(Vec<String>);

impl Ini {
    fn setting(&self, info: &SettingInfo) -> Option<&str> {
        let default = self.get(info.section, &format!("{}\\default", info.key));
        if info.section != "GPUI" && !default.is_some_and(|value| matches!(value, "false" | "0")) {
            return None;
        }
        self.get(info.section, info.key)
    }

    fn set_setting(&mut self, info: &SettingInfo, value: &str) {
        self.set(info.section, info.key, value);
        if info.section != "GPUI" {
            self.set(info.section, &format!("{}\\default", info.key), "false");
        }
    }

    fn get(&self, section: &str, key: &str) -> Option<&str> {
        let range = self.range(section)?;
        self.0[range]
            .iter()
            .filter_map(|line| line.split_once('='))
            .find_map(|(name, value)| {
                name.trim()
                    .eq_ignore_ascii_case(key)
                    .then(|| value.trim().trim_matches('"'))
            })
    }

    fn set(&mut self, section: &str, key: &str, value: &str) {
        let line = format!("{key}={value}");
        if let Some(range) = self.range(section) {
            let offset = self.0[range.clone()].iter().position(|line| {
                line.split_once('=')
                    .is_some_and(|(name, _)| name.trim().eq_ignore_ascii_case(key))
            });
            if let Some(offset) = offset {
                self.0[range.start + offset] = line;
            } else {
                self.0.insert(range.end, line);
            }
        } else {
            if !self.0.is_empty() {
                self.0.push(String::new());
            }
            self.0.extend([format!("[{section}]"), line]);
        }
    }

    fn range(&self, section: &str) -> Option<std::ops::Range<usize>> {
        let start = self.0.iter().position(|line| {
            line.trim()
                .strip_prefix('[')
                .and_then(|line| line.strip_suffix(']'))
                .is_some_and(|name| name.eq_ignore_ascii_case(section))
        })? + 1;
        let end = self.0[start..]
            .iter()
            .position(|line| line.trim().starts_with('['))
            .map_or(self.0.len(), |end| start + end);
        Some(start..end)
    }

    fn as_string(&self) -> String {
        let mut text = self.0.join("\n");
        text.push('\n');
        text
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::collections::BTreeSet;

    #[test]
    fn imports_shared_values_once_and_preserves_both_config_files() {
        let scratch = tempfile::tempdir().unwrap();
        let qt = scratch.path().join("qt-config.ini");
        let source = "[Renderer]\nbackend=0\nbackend\\default=false\nuse_vsync=0\nuse_vsync\\default=true\n[Core]\nuse_multi_core=false\nuse_multi_core\\default=false\n[Cpu]\ncpu_ticks=24000\ncpu_ticks\\default=false\n[Controls]\nplayer_0_a=qt-only\n";
        fs::write(&qt, source).unwrap();
        let dir = scratch.path().join("gpui");
        let mut config = EmulatorConfig::load(&dir).unwrap();
        assert_eq!(config.value(EmulatorSetting::Renderer), "OpenGL");
        assert_eq!(config.value(EmulatorSetting::Vsync), "On");
        assert_eq!(config.value(EmulatorSetting::UseMultiCore), "Off");
        assert_eq!(config.value(EmulatorSetting::CpuTicks), "24000");
        let mut updated = fs::read_to_string(config.path()).unwrap();
        assert!(!updated.contains("qt-only"));
        updated.push_str("\n[Unknown]\nvalue=preserved\n");
        fs::write(config.path(), updated).unwrap();
        config.cycle(EmulatorSetting::Renderer, -1).unwrap();
        assert_eq!(
            EmulatorConfig::load(&dir)
                .unwrap()
                .value(EmulatorSetting::Renderer),
            "Vulkan"
        );
        assert!(fs::read_to_string(config.path())
            .unwrap()
            .contains("value=preserved"));
        assert_eq!(fs::read_to_string(&qt).unwrap(), source);
    }

    #[test]
    fn title_override_only_changes_the_owned_session_configuration() {
        let scratch = tempfile::tempdir().unwrap();
        let config = EmulatorConfig::load(scratch.path()).unwrap();
        let game = Path::new("synthetic.nro");
        assert!(config.session_file(game).unwrap().1.is_none());
        config
            .cycle_game(game, EmulatorSetting::GameDisplay, 1)
            .unwrap();
        config.cycle_game(game, EmulatorSetting::Vsync, -1).unwrap();
        let (fullscreen, file) = config.session_file(game).unwrap();
        let file = file.unwrap();
        assert!(fullscreen);
        assert_eq!(
            config.game_value(game, EmulatorSetting::Vsync).unwrap(),
            Some("Mailbox")
        );
        assert_eq!(config.value(EmulatorSetting::Vsync), "On");
        let session = read_optional(&file).unwrap().unwrap();
        assert_eq!(session.setting(&EmulatorSetting::Vsync.info()), Some("1"));
        config.clear_game(game, EmulatorSetting::Vsync).unwrap();
        assert_eq!(
            config.game_value(game, EmulatorSetting::Vsync).unwrap(),
            None
        );
    }

    #[test]
    fn direct_choice_preserves_other_values_and_rejects_invalid_indices() {
        let scratch = tempfile::tempdir().unwrap();
        let mut config = EmulatorConfig::load(scratch.path()).unwrap();
        let setting = EmulatorSetting::Vsync;
        let choices: Vec<_> = setting.choice_labels().collect();
        let selected = choices.iter().position(|label| *label == "Mailbox").unwrap();
        let mut ini = fs::read_to_string(config.path()).unwrap();
        ini.push_str("\n[Unknown]\nvalue=preserved\n");
        fs::write(config.path(), &ini).unwrap();

        assert!(config.set_choice(setting, choices.len()).is_err());
        assert_eq!(fs::read_to_string(config.path()).unwrap(), ini);
        config.set_choice(setting, selected).unwrap();
        assert_eq!(config.value(setting), "Mailbox");
        assert_eq!(EmulatorConfig::load(scratch.path()).unwrap().value(setting), "Mailbox");
        assert!(fs::read_to_string(config.path()).unwrap().contains("value=preserved"));
    }

    #[test]
    fn direct_game_choice_can_use_automatic_routing_instead_of_the_global_core() {
        let scratch = tempfile::tempdir().unwrap();
        let mut config = EmulatorConfig::load(scratch.path()).unwrap();
        let game = Path::new("synthetic.nro");
        let setting = EmulatorSetting::CoreBackend;
        config.set_choice(setting, 1).unwrap();
        assert!(config.set_game_choice(game, setting, 3).is_err());
        assert!(!config.override_path().exists());

        config.set_game_choice(game, EmulatorSetting::Vsync, 0).unwrap();
        config.set_game_choice(game, setting, 0).unwrap();
        assert_eq!(config.game_core_backend(game).unwrap(), CoreBackend::Auto);
        assert_eq!(config.core_backend(), CoreBackend::Nx1);
        assert!(config.game_value(game, EmulatorSetting::Vsync).unwrap().is_some());
        config.clear_game(game, setting).unwrap();
        assert_eq!(config.game_core_backend(game).unwrap(), CoreBackend::Nx1);
    }

    #[test]
    fn home_fallback_settings_persist_and_keep_defaults() {
        let scratch = tempfile::tempdir().unwrap();
        let mut config = EmulatorConfig::load(scratch.path()).unwrap();
        assert_eq!(config.home_key(), "F10");
        assert_eq!(config.home_button(), "guide");
        config.cycle(EmulatorSetting::HomeKey, 1).unwrap();
        config.cycle(EmulatorSetting::HomeButton, 1).unwrap();
        let reloaded = EmulatorConfig::load(scratch.path()).unwrap();
        assert_eq!(reloaded.home_key(), "F9");
        assert_eq!(reloaded.home_button(), "back");
        assert_eq!(
            reloaded.value(EmulatorSetting::HomeButton),
            "Back / Select"
        );
    }

    #[test]
    fn user_profile_defaults_to_zero_and_persists() {
        let scratch = tempfile::tempdir().unwrap();
        let mut config = EmulatorConfig::load(scratch.path()).unwrap();
        assert_eq!(config.user_profile(), 0);
        config.cycle(EmulatorSetting::UserProfile, 2).unwrap();
        let reloaded = EmulatorConfig::load(scratch.path()).unwrap();
        assert_eq!(reloaded.user_profile(), 1);
        assert_eq!(reloaded.value(EmulatorSetting::UserProfile), "Profile 2");
    }

    #[test]
    fn all_settings_have_valid_metadata_and_round_trip() {
        let scratch = tempfile::tempdir().unwrap();
        let mut config = EmulatorConfig::load(scratch.path()).unwrap();
        let mut keys = BTreeSet::new();
        for &setting in EmulatorSetting::ALL {
            let info = setting.info();
            assert!(!info.section.is_empty());
            assert!(!info.key.is_empty());
            assert!(!info.label.is_empty());
            assert!(info.choices.len() >= 2);
            assert!(info.default < info.choices.len());
            assert!(
                keys.insert((info.section, info.key)),
                "Duplicate setting key {}.{}",
                info.section,
                info.key
            );
            let initial = config.value(setting);
            config.cycle(setting, 1).unwrap();
            let cycled = config.value(setting);
            assert_ne!(cycled, initial, "Setting {setting:?} did not advance");
            assert_eq!(EmulatorConfig::load(scratch.path()).unwrap().value(setting), cycled);
        }
    }

    #[test]
    fn special_sections_serialize_with_default_false() {
        let scratch = tempfile::tempdir().unwrap();
        let mut config = EmulatorConfig::load(scratch.path()).unwrap();
        for setting in [
            EmulatorSetting::AirplaneMode,
            EmulatorSetting::UseVirtualSd,
            EmulatorSetting::ConsoleMode,
            EmulatorSetting::SoundMode,
            EmulatorSetting::CabinetAppletMode,
            EmulatorSetting::UseGdbstub,
            EmulatorSetting::LogFlushLine,
        ] {
            config.cycle(setting, 1).unwrap();
        }
        let ini_text = fs::read_to_string(config.path()).unwrap();
        assert!(ini_text.contains("[Services]"));
        assert!(ini_text.contains("airplane_mode=false"));
        assert!(ini_text.contains("airplane_mode\\default=false"));
        assert!(ini_text.contains("[Data%20Storage]"));
        assert!(ini_text.contains("use_virtual_sd=false"));
        assert!(ini_text.contains("[System]"));
        assert!(ini_text.contains("use_docked_mode=1"));
        assert!(ini_text.contains("sound_index=2"));
        assert!(ini_text.contains("[LibraryApplet]"));
        assert!(ini_text.contains("cabinet_applet_mode=2"));
        assert!(ini_text.contains("[Debugging]"));
        assert!(ini_text.contains("use_gdbstub=true"));
        assert!(ini_text.contains("[Miscellaneous]"));
        assert!(ini_text.contains("flush_line=true"));
    }

    #[test]
    fn core_backend_defaults_to_auto_and_persists_per_game_override() {
        let scratch = tempfile::tempdir().unwrap();
        let mut config = EmulatorConfig::load(scratch.path()).unwrap();
        let game = Path::new("switch2-title.nsp");
        assert_eq!(config.core_backend(), CoreBackend::Auto);
        assert_eq!(config.game_core_backend(game).unwrap(), CoreBackend::Auto);

        config.set_game_core_backend(game, CoreBackend::Nx2).unwrap();
        let reloaded = EmulatorConfig::load(scratch.path()).unwrap();
        assert_eq!(reloaded.game_core_backend(game).unwrap(), CoreBackend::Nx2);
        assert_eq!(
            reloaded.game_value(game, EmulatorSetting::CoreBackend).unwrap(),
            Some("Switch 2 (NX2)")
        );
        assert_eq!(reloaded.core_backend(), CoreBackend::Auto);

        reloaded.set_game_core_backend(game, CoreBackend::Nx1).unwrap();
        assert_eq!(reloaded.game_core_backend(game).unwrap(), CoreBackend::Nx1);

        reloaded.set_game_core_backend(game, CoreBackend::Auto).unwrap();
        assert_eq!(reloaded.game_core_backend(game).unwrap(), CoreBackend::Auto);
        assert_eq!(
            reloaded.game_value(game, EmulatorSetting::CoreBackend).unwrap(),
            None
        );

        config.cycle(EmulatorSetting::CoreBackend, 1).unwrap();
        assert_eq!(
            EmulatorConfig::load(scratch.path()).unwrap().core_backend(),
            CoreBackend::Nx1
        );
    }

    #[test]
    fn existing_configs_without_core_backend_remain_backward_compatible() {
        let scratch = tempfile::tempdir().unwrap();
        fs::write(
            scratch.path().join("emulator.ini"),
            "[Renderer]\nbackend=1\nbackend\\default=false\n[GPUI]\nhome_key=F9\n",
        )
        .unwrap();
        fs::write(
            scratch.path().join("game-overrides.json"),
            r#"{"legacy.nsp":{"vsync":"1"}}"#,
        )
        .unwrap();

        let config = EmulatorConfig::load(scratch.path()).unwrap();
        assert_eq!(config.home_key(), "F9");
        assert_eq!(config.core_backend(), CoreBackend::Auto);
        assert_eq!(
            config.game_core_backend(Path::new("legacy.nsp")).unwrap(),
            CoreBackend::Auto
        );
        assert_eq!(
            config.game_value(Path::new("legacy.nsp"), EmulatorSetting::Vsync).unwrap(),
            Some("Mailbox")
        );
    }

    #[test]
    fn all_preset_entries_have_valid_setting_codes() {
        for preset in SettingsPreset::ALL {
            for &(setting, code) in preset.entries() {
                assert!(
                    setting.is_valid_code(code),
                    "Preset {preset:?} has invalid code '{code}' for {setting:?}"
                );
            }
        }
        assert!(!EmulatorSetting::ConsoleMode.is_valid_code("99"));
    }

    #[test]
    fn applying_each_preset_persists_reloads_and_matches_active_preset() {
        let scratch = tempfile::tempdir().unwrap();
        let mut config = EmulatorConfig::load(scratch.path()).unwrap();

        for preset in SettingsPreset::ALL {
            config.apply_preset(preset).unwrap();
            assert_eq!(config.active_preset(), Some(preset));

            let reloaded = EmulatorConfig::load(scratch.path()).unwrap();
            assert_eq!(reloaded.active_preset(), Some(preset));
            for &(setting, code) in preset.entries() {
                assert_eq!(
                    reloaded.effective_code(setting),
                    Some(code),
                    "Reloaded mismatch for {setting:?} in {preset:?}"
                );
            }
        }
    }

    #[test]
    fn transitioning_from_debugging_to_other_presets_resets_debug_flags() {
        let scratch = tempfile::tempdir().unwrap();
        let mut config = EmulatorConfig::load(scratch.path()).unwrap();

        for target in [SettingsPreset::Low, SettingsPreset::Medium, SettingsPreset::High] {
            config.apply_preset(SettingsPreset::Debugging).unwrap();
            assert_eq!(config.value(EmulatorSetting::RendererDebug), "On");
            assert_eq!(config.value(EmulatorSetting::RecordFrameTimes), "On");
            assert_eq!(config.value(EmulatorSetting::LogFlushLine), "On");

            config.apply_preset(target).unwrap();
            assert_eq!(config.active_preset(), Some(target));
            for debug_flag in [
                EmulatorSetting::LogFlushLine,
                EmulatorSetting::UseDebugAsserts,
                EmulatorSetting::DisableMacroJit,
                EmulatorSetting::DisableMacroHle,
                EmulatorSetting::RendererDebug,
                EmulatorSetting::RendererShaderFeedback,
                EmulatorSetting::EnableRenderdocHotkey,
                EmulatorSetting::DisableBufferReorder,
                EmulatorSetting::SyncMemoryOperations,
                EmulatorSetting::RecordFrameTimes,
            ] {
                assert_eq!(
                    config.value(debug_flag),
                    "Off",
                    "{debug_flag:?} should reset to Off when switching from Debugging to {target:?}"
                );
            }
            assert_eq!(config.value(EmulatorSetting::GpuLogLevel), "Off");
        }
    }

    #[test]
    fn tweaking_a_managed_setting_switches_active_preset_to_none() {
        let scratch = tempfile::tempdir().unwrap();
        let mut config = EmulatorConfig::load(scratch.path()).unwrap();
        config.apply_preset(SettingsPreset::Medium).unwrap();
        assert_eq!(config.active_preset(), Some(SettingsPreset::Medium));

        config.cycle(EmulatorSetting::Resolution, 1).unwrap();
        assert_eq!(config.active_preset(), None);
        assert_eq!(EmulatorConfig::load(scratch.path()).unwrap().active_preset(), None);
    }

    #[test]
    fn applying_same_preset_is_idempotent_and_preserves_unmanaged_data() {
        let scratch = tempfile::tempdir().unwrap();
        let mut config = EmulatorConfig::load(scratch.path()).unwrap();

        config.cycle(EmulatorSetting::HomeKey, 1).unwrap();
        config.cycle(EmulatorSetting::Volume, 1).unwrap();
        config.cycle(EmulatorSetting::CoreBackend, 1).unwrap();
        let expected_home_key = config.home_key();
        let expected_volume = config.value(EmulatorSetting::Volume);
        let expected_backend = config.core_backend();

        let mut ini_text = fs::read_to_string(config.path()).unwrap();
        ini_text.push_str("\n[Unknown]\nkeep=yes\n");
        fs::write(config.path(), &ini_text).unwrap();

        config.apply_preset(SettingsPreset::High).unwrap();
        let after_first = fs::read_to_string(config.path()).unwrap();
        assert!(after_first.contains("[Unknown]\nkeep=yes"));

        config.apply_preset(SettingsPreset::High).unwrap();
        let after_second = fs::read_to_string(config.path()).unwrap();
        assert_eq!(after_first, after_second);

        let reloaded = EmulatorConfig::load(scratch.path()).unwrap();
        assert_eq!(reloaded.home_key(), expected_home_key);
        assert_eq!(reloaded.value(EmulatorSetting::Volume), expected_volume);
        assert_eq!(reloaded.core_backend(), expected_backend);
        assert_eq!(reloaded.active_preset(), Some(SettingsPreset::High));
    }

    #[test]
    fn per_game_presets_isolate_overrides_keep_unrelated_settings_and_clear_cleanly() {
        let scratch = tempfile::tempdir().unwrap();
        let mut config = EmulatorConfig::load(scratch.path()).unwrap();
        config.apply_preset(SettingsPreset::Medium).unwrap();

        let game_a = Path::new("game-a.nsp");
        let game_b = Path::new("game-b.nsp");

        assert_eq!(
            config.active_game_preset(game_a).unwrap(),
            GamePresetState::Global(Some(SettingsPreset::Medium))
        );

        config
            .set_game_core_backend(game_a, CoreBackend::Nx2)
            .unwrap();
        config.cycle_game(game_a, EmulatorSetting::Volume, 1).unwrap();
        let volume_a = config.game_value(game_a, EmulatorSetting::Volume).unwrap();

        // Unrelated per-game overrides still report Global preset state.
        assert_eq!(
            config.active_game_preset(game_a).unwrap(),
            GamePresetState::Global(Some(SettingsPreset::Medium))
        );

        config.apply_game_preset(game_a, SettingsPreset::Low).unwrap();
        assert_eq!(
            config.active_game_preset(game_a).unwrap(),
            GamePresetState::Preset(SettingsPreset::Low)
        );
        assert_eq!(
            config.active_game_preset(game_b).unwrap(),
            GamePresetState::Global(Some(SettingsPreset::Medium))
        );
        assert_eq!(config.active_preset(), Some(SettingsPreset::Medium));

        // Unrelated overrides on game_a remain intact.
        assert_eq!(config.game_core_backend(game_a).unwrap(), CoreBackend::Nx2);
        assert_eq!(
            config.game_value(game_a, EmulatorSetting::Volume).unwrap(),
            volume_a
        );

        // Session file for game_a reflects Low preset entries while game_b has no managed overrides.
        let (_, session_a_path) = config.session_file(game_a).unwrap();
        let session_a = read_optional(&session_a_path.unwrap()).unwrap().unwrap();
        assert_eq!(
            session_a.setting(&EmulatorSetting::CpuAccuracy.info()),
            Some("2")
        );
        assert_eq!(
            session_a.setting(&EmulatorSetting::ConsoleMode.info()),
            Some("0")
        );
        assert!(config.session_file(game_b).unwrap().1.is_none());

        // Tweaking a single managed setting on game_a makes it Custom.
        config
            .cycle_game(game_a, EmulatorSetting::Resolution, 1)
            .unwrap();
        assert_eq!(
            config.active_game_preset(game_a).unwrap(),
            GamePresetState::Custom
        );

        // Clearing game_a preset reverts to Global and preserves CoreBackend and Volume.
        config.clear_game_preset(game_a).unwrap();
        assert_eq!(
            config.active_game_preset(game_a).unwrap(),
            GamePresetState::Global(Some(SettingsPreset::Medium))
        );
        assert_eq!(config.game_core_backend(game_a).unwrap(), CoreBackend::Nx2);
        assert_eq!(
            config.game_value(game_a, EmulatorSetting::Volume).unwrap(),
            volume_a
        );

        // Applying and clearing a preset on game_b with no other overrides removes game_b entirely.
        config.apply_game_preset(game_b, SettingsPreset::High).unwrap();
        assert_eq!(
            config.active_game_preset(game_b).unwrap(),
            GamePresetState::Preset(SettingsPreset::High)
        );
        config.clear_game_preset(game_b).unwrap();
        assert_eq!(
            config.active_game_preset(game_b).unwrap(),
            GamePresetState::Global(Some(SettingsPreset::Medium))
        );
        assert!(config.session_file(game_b).unwrap().1.is_none());
    }

    #[test]
    fn multithreaded_performance_defaults_are_enabled() {
        let scratch = tempfile::tempdir().unwrap();
        let config = EmulatorConfig::load(scratch.path()).unwrap();

        assert_eq!(config.value(EmulatorSetting::UseMultiCore), "On");
        assert_eq!(config.value(EmulatorSetting::Prefer3dVcache), "On");
        assert_eq!(config.value(EmulatorSetting::AsyncGpuEmulation), "On");
        assert_eq!(config.value(EmulatorSetting::GpuAccuracy), "Low");
        assert_eq!(config.value(EmulatorSetting::UseAsyncShaders), "On");
        assert_eq!(config.value(EmulatorSetting::AsyncPresentation), "On");
    }

    #[test]
    fn canonicalized_game_path_resolves_overrides_across_all_accessors() {
        let scratch = tempfile::tempdir().unwrap();
        let config = EmulatorConfig::load(scratch.path()).unwrap();
        let subdir = scratch.path().join("games");
        fs::create_dir_all(&subdir).unwrap();
        let canonical_game = subdir.join("demo.nsp");
        fs::write(&canonical_game, b"rom").unwrap();
        let canonical_key = canonical_game.canonicalize().unwrap();
        let alias_game = subdir.join("..").join("games").join("demo.nsp");

        config
            .set_game_core_backend(&canonical_key, CoreBackend::Nx2)
            .unwrap();
        config.apply_game_preset(&canonical_key, SettingsPreset::Low).unwrap();

        assert_eq!(config.game_core_backend(&alias_game).unwrap(), CoreBackend::Nx2);
        assert_eq!(
            config.game_value(&alias_game, EmulatorSetting::CpuAccuracy).unwrap(),
            Some("Unsafe")
        );
        assert_eq!(
            config.active_game_preset(&alias_game).unwrap(),
            GamePresetState::Preset(SettingsPreset::Low)
        );
        let (_, session_path) = config.session_file(&alias_game).unwrap();
        assert!(session_path.is_some());
    }
}
