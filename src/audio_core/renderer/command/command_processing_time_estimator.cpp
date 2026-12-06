// SPDX-FileCopyrightText: Copyright 2022 yuzu Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "audio_core/renderer/command/command_processing_time_estimator.h"
#include "common/logging.h"

namespace AudioCore::Renderer {
namespace {

template <typename T>
const T* LookupBySampleCount(const u32 sample_count, const T& v160, const T& v240) {
    switch (sample_count) {
    case 160:
        return &v160;
    case 240:
        return &v240;
    default:
        LOG_ERROR(Service_Audio, "Invalid sample count {}", sample_count);
        return nullptr;
    }
}

u32 LookupBySampleCount(const u32 sample_count, const SampleCountPair& pair) {
    if (const auto* val = LookupBySampleCount(sample_count, pair.v160, pair.v240)) {
        return static_cast<u32>(*val);
    }
    return 0;
}

u32 LookupByChannel(const u32 channel_count, const ChannelValues& values) {
    switch (channel_count) {
    case 1:
        return static_cast<u32>(values.ch1);
    case 2:
        return static_cast<u32>(values.ch2);
    case 4:
        return static_cast<u32>(values.ch4);
    case 6:
        return static_cast<u32>(values.ch6);
    default:
        LOG_ERROR(Service_Audio, "Invalid channel count {}", channel_count);
        return 0;
    }
}

u32 LookupEnabledByChannel(const u32 sample_count, const bool enabled, const u32 channel_count,
                           const EnabledChannelTable& table) {
    const auto* channels =
        LookupBySampleCount(sample_count, enabled ? table.enabled_160 : table.disabled_160,
                            enabled ? table.enabled_240 : table.disabled_240);
    if (!channels) {
        return 0;
    }
    return LookupByChannel(channel_count, *channels);
}

const LinearSampleCountPair* LookupBySrcQuality(const SrcQuality quality,
                                                const SrcQualityLinearTable& table) {
    switch (quality) {
    case SrcQuality::Medium:
        return &table.medium;
    case SrcQuality::High:
        return &table.high;
    case SrcQuality::Low:
        return &table.low;
    default:
        LOG_ERROR(Service_Audio, "Invalid SRC quality {}", static_cast<u32>(quality));
        return nullptr;
    }
}

u32 LookupLightLimiterV2(const u32 sample_count, const LightLimiterVersion2Command& command,
                         const LightLimiterV2Table& table) {
    if (table.mode == LightLimiterV2Mode::None) {
        return 0;
    }

    const ChannelValues* disabled_channels{nullptr};
    switch (sample_count) {
    case 160:
        disabled_channels = &table.disabled_160;
        break;
    case 240:
        disabled_channels = &table.disabled_240;
        break;
    default:
        LOG_ERROR(Service_Audio, "Invalid sample count {}", sample_count);
        return 0;
    }

    if (!command.enabled) {
        return LookupByChannel(command.parameter.channel_count, *disabled_channels);
    }

    if (table.mode == LightLimiterV2Mode::V3_V4) {
        if (sample_count == 160) {
            return LookupByChannel(command.parameter.channel_count,
                                   command.parameter.statistics_enabled ? table.mode0_stats_160
                                                                        : table.mode0_no_stats_160);
        }
        return LookupByChannel(command.parameter.channel_count,
                               command.parameter.statistics_enabled ? table.mode0_stats_240
                                                                    : table.mode0_no_stats_240);
    }

    // LightLimiterV2Mode::V5
    const auto processing_mode = command.parameter.processing_mode;
    if (processing_mode != LightLimiterInfo::ProcessingMode::Mode0 &&
        processing_mode != LightLimiterInfo::ProcessingMode::Mode1) {
        LOG_ERROR(Service_Audio, "Invalid processing mode {}", processing_mode);
        return 0;
    }

    if (sample_count == 160) {
        // Preserves original V5 behavior where !statistics_enabled at 160 samples falls through to
        // the disabled table.
        if (!command.parameter.statistics_enabled) {
            return LookupByChannel(command.parameter.channel_count, *disabled_channels);
        }
        return LookupByChannel(command.parameter.channel_count,
                               processing_mode == LightLimiterInfo::ProcessingMode::Mode0
                                   ? table.mode0_stats_160
                                   : table.mode1_stats_160);
    }

    if (processing_mode == LightLimiterInfo::ProcessingMode::Mode0) {
        return LookupByChannel(command.parameter.channel_count,
                               command.parameter.statistics_enabled ? table.mode0_stats_240
                                                                    : table.mode0_no_stats_240);
    }
    return LookupByChannel(command.parameter.channel_count,
                           command.parameter.statistics_enabled ? table.mode1_stats_240
                                                                : table.mode1_no_stats_240);
}

u32 EstimateDataSourceV1(const u32 sample_count, const f32 pitch_multiplier,
                         const u32 sample_rate, const f32 pitch,
                         const LinearSampleCountPair& pair) {
    const auto* params = LookupBySampleCount(sample_count, pair.v160, pair.v240);
    if (!params) {
        return 0;
    }
    const f32 rate_factor =
        (static_cast<f32>(sample_rate) / 200.0f / static_cast<f32>(sample_count)) *
        (pitch * pitch_multiplier);
    return static_cast<u32>(rate_factor * params->slope + params->offset);
}

u32 EstimateDataSourceV2(const u32 sample_count, const EstimatorTable& table,
                         const u32 sample_rate, const f32 pitch, const SrcQuality src_quality,
                         const SrcQualityLinearTable& src_table) {
    if (sample_count != 160 && sample_count != 240) {
        LOG_ERROR(Service_Audio, "Invalid sample count {}", sample_count);
        return 0;
    }
    const auto* pair = table.data_source_v2_uses_src_quality
                           ? LookupBySrcQuality(src_quality, src_table)
                           : &src_table.medium;
    if (!pair) {
        return 0;
    }
    const auto* params = LookupBySampleCount(sample_count, pair->v160, pair->v240);
    const f32 rate_factor =
        (static_cast<f32>(sample_rate) / 200.0f / static_cast<f32>(sample_count)) *
        (pitch * table.pitch_multiplier);
    return static_cast<u32>((rate_factor - table.data_source_v2_offset) * params->slope +
                            params->offset);
}

constexpr SrcQualityLinearTable kV3PlusPcmInt16V2{
    .medium = {{427.52f, 6329.442f}, {710.143f, 7853.286f}},
    .high = {{371.876f, 8049.415f}, {610.487f, 10138.842f}},
    .low = {{423.43f, 5062.659f}, {676.722f, 5810.962f}},
};

constexpr SrcQualityLinearTable kV3PlusPcmFloatV2{
    .medium = {{1672.026f, 7681.211f}, {2550.414f, 9663.969f}},
    .high = {{1672.982f, 9038.011f}, {2522.303f, 11758.571f}},
    .low = {{1673.216f, 6027.577f}, {2537.061f, 7369.309f}},
};

constexpr SrcQualityLinearTable kV3PlusAdpcmV2{
    .medium = {{1827.665f, 7913.808f}, {2756.372f, 9736.702f}},
    .high = {{1829.285f, 9607.814f}, {2731.308f, 12154.379f}},
    .low = {{1824.609f, 6517.476f}, {2732.152f, 7929.442f}},
};

constexpr EnabledChannelTable kV3PlusDelay{
    .enabled_160 = {8929.042f, 25500.75f, 47759.617f, 82203.07f},
    .disabled_160 = {1295.206f, 1213.6f, 942.028f, 1001.553f},
    .enabled_240 = {11941.051f, 37197.371f, 69749.836f, 120042.398f},
    .disabled_240 = {997.668f, 977.634f, 792.309f, 875.427f},
};

constexpr EnabledChannelTable kV3PlusReverb{
    .enabled_160 = {81475.055f, 84975.0f, 91625.148f, 95332.266f},
    .disabled_160 = {536.298f, 588.798f, 643.702f, 705.999f},
    .enabled_240 = {120174.469f, 125262.219f, 135751.234f, 141129.234f},
    .disabled_240 = {617.641f, 659.536f, 711.438f, 778.071f},
};

constexpr EnabledChannelTable kV3PlusI3dl2Reverb{
    .enabled_160 = {116754.984f, 125912.055f, 146336.031f, 165812.656f},
    .disabled_160 = {735.0f, 766.615f, 834.067f, 875.437f},
    .enabled_240 = {170292.344f, 183875.625f, 214696.188f, 243846.766f},
    .disabled_240 = {508.473f, 582.445f, 626.419f, 682.468f},
};

constexpr EnabledChannelTable kV3V4LightLimiterV1{
    .enabled_160 = {21392.383f, 26829.389f, 32405.152f, 52218.586f},
    .disabled_160 = {897.004f, 931.549f, 975.387f, 1016.778f},
    .enabled_240 = {30555.504f, 39010.785f, 48270.18f, 76711.875f},
    .disabled_240 = {874.429f, 921.553f, 945.262f, 992.26f},
};

constexpr LightLimiterV2Table kV3V4LightLimiterV2{
    .mode = LightLimiterV2Mode::V3_V4,
    .mode0_stats_160 = {23308.928f, 29954.062f, 35807.477f, 58339.773f},
    .mode0_no_stats_160 = {21392.383f, 26829.389f, 32405.152f, 52218.586f},
    .disabled_160 = {897.004f, 931.549f, 975.387f, 1016.778f},
    .mode0_stats_240 = {33526.121f, 43549.355f, 52190.281f, 85526.516f},
    .mode0_no_stats_240 = {30555.504f, 39010.785f, 48270.18f, 76711.875f},
    .disabled_240 = {874.429f, 921.553f, 945.262f, 992.26f},
};

} // namespace

constexpr EstimatorTable kVersion2Table{
    .data_source_v2_uses_src_quality = false,
    .pitch_multiplier = 2.0f,
    .data_source_v2_offset = 0.0f,
    .pcm_int16_v1 = {{749.269f, 6138.94f}, {1195.456f, 7797.047f}},
    .pcm_int16_v2 = {.medium = {{749.269f, 6138.94f}, {1195.456f, 7797.047f}}},
    .pcm_float_v1 = {{749.269f, 6138.94f}, {1195.456f, 7797.047f}},
    .pcm_float_v2 = {.medium = {{749.269f, 6138.94f}, {1195.456f, 7797.047f}}},
    .adpcm_v1 = {{2125.588f, 9039.47f}, {3564.088f, 6225.471f}},
    .adpcm_v2 = {.medium = {{2125.588f, 9039.47f}, {3564.088f, 6225.471f}}},
    .volume = {1280.3f, 1737.8f},
    .volume_ramp = {1403.9f, 1884.3f},
    .biquad_filter = {4813.2f, 6915.4f},
    .mix = {1342.2f, 1833.2f},
    .mix_ramp = {1859.0f, 2286.1f},
    .mix_ramp_grouped = {7.245f, 7.245f},
    .has_depop_prepare = true,
    .depop_prepare = {306.62f, 293.22f},
    .depop_for_mix_buffers = {762.96f, 726.96f},
    .delay =
        {
            .enabled_160 = {41635.555f, 97861.211f, 192515.516f, 301755.969f},
            .disabled_160 = {578.529f, 663.064f, 703.983f, 760.032f},
            .enabled_240 = {8770.345f, 25741.18f, 47551.168f, 81629.219f},
            .disabled_240 = {521.283f, 585.396f, 629.884f, 713.57f},
        },
    .upsample = {292000.0f, 0.0f},
    .downmix_6ch_to_2ch = {10009.0f, 14577.0f},
    .aux =
        {
            .enabled = {489.163f, 485.562f},
            .disabled = {7177.936f, 9499.822f},
        },
    .device_sink_2ch = {9261.545f, 9336.054f},
    .device_sink_6ch = {9336.054f, 9566.728f},
    .circular_buffer_sink = {{853.629f, 1284.517f}, {1726.021f, 1369.683f}},
    .reverb =
        {
            .enabled_160 = {97192.227f, 103278.555f, 109579.039f, 115065.438f},
            .disabled_160 = {492.009f, 554.463f, 595.864f, 656.617f},
            .enabled_240 = {136463.641f, 145749.047f, 154796.938f, 161968.406f},
            .disabled_240 = {495.789f, 527.163f, 598.752f, 666.025f},
        },
    .i3dl2_reverb =
        {
            .enabled_160 = {138836.484f, 135428.172f, 199181.844f, 247345.906f},
            .disabled_160 = {718.704f, 751.296f, 797.464f, 867.426f},
            .enabled_240 = {199952.734f, 195199.5f, 290575.875f, 363494.531f},
            .disabled_240 = {534.24f, 570.874f, 660.933f, 694.596f},
        },
    .performance = {489.35f, 491.18f},
    .clear_mix_uses_buffer_count_minus_one = false,
    .clear_mix_buffer = {{260.4f, 139.65f}, {668.85f, 193.2f}},
    .copy_mix_buffer = {836.32f, 1000.9f},
    .has_light_limiter_v1 = false,
    .light_limiter_v2 = {.mode = LightLimiterV2Mode::None},
    .has_multi_tap_biquad_filter = false,
    .has_capture = false,
    .has_compressor = false,
};

constexpr EstimatorTable kVersion3Table{
    .data_source_v2_uses_src_quality = true,
    .pitch_multiplier = 0.000030518f,
    .data_source_v2_offset = 1.0f,
    .pcm_int16_v1 = {{427.52f, 6329.442f}, {710.143f, 7853.286f}},
    .pcm_int16_v2 = kV3PlusPcmInt16V2,
    .pcm_float_v1 = {{1672.026f, 7681.211f}, {2550.414f, 9663.969f}},
    .pcm_float_v2 = kV3PlusPcmFloatV2,
    .adpcm_v1 = {{1827.665f, 7913.808f}, {2756.372f, 9736.702f}},
    .adpcm_v2 = kV3PlusAdpcmV2,
    .volume = {1311.1f, 1713.6f},
    .volume_ramp = {1425.3f, 1700.0f},
    .biquad_filter = {4173.2f, 5585.1f},
    .mix = {1402.8f, 1853.2f},
    .mix_ramp = {1968.7f, 2459.4f},
    .mix_ramp_grouped = {6.708f, 6.443f},
    .has_depop_prepare = false,
    .depop_for_mix_buffers = {739.64f, 910.97f},
    .delay = kV3PlusDelay,
    .upsample = {312990.0f, 0.0f},
    .downmix_6ch_to_2ch = {9949.7f, 14679.0f},
    .aux =
        {
            .enabled = {7182.136f, 9435.961f},
            .disabled = {472.111f, 462.619f},
        },
    .device_sink_2ch = {8979.956f, 9221.907f},
    .device_sink_6ch = {9177.903f, 9725.897f},
    .circular_buffer_sink = {{531.069f, 0.0f}, {770.257f, 0.0f}},
    .reverb = kV3PlusReverb,
    .i3dl2_reverb = kV3PlusI3dl2Reverb,
    .performance = {498.17f, 489.42f},
    .clear_mix_uses_buffer_count_minus_one = true,
    .clear_mix_buffer = {{266.645f, 0.0f}, {440.681f, 0.0f}},
    .copy_mix_buffer = {842.59f, 986.72f},
    .has_light_limiter_v1 = true,
    .light_limiter_v1 = kV3V4LightLimiterV1,
    .light_limiter_v2 = kV3V4LightLimiterV2,
    .has_multi_tap_biquad_filter = false,
    .has_capture = false,
    .has_compressor = false,
};

constexpr EstimatorTable kVersion4Table{
    .data_source_v2_uses_src_quality = true,
    .pitch_multiplier = 0.000030518f,
    .data_source_v2_offset = 1.0f,
    .pcm_int16_v1 = {{427.52f, 6329.442f}, {710.143f, 7853.286f}},
    .pcm_int16_v2 = kV3PlusPcmInt16V2,
    .pcm_float_v1 = {{1672.026f, 7681.211f}, {2550.414f, 9663.969f}},
    .pcm_float_v2 = kV3PlusPcmFloatV2,
    .adpcm_v1 = {{1827.665f, 7913.808f}, {2756.372f, 9736.702f}},
    .adpcm_v2 = kV3PlusAdpcmV2,
    .volume = {1311.1f, 1713.6f},
    .volume_ramp = {1425.3f, 1700.0f},
    .biquad_filter = {4173.2f, 5585.1f},
    .mix = {1402.8f, 1853.2f},
    .mix_ramp = {1968.7f, 2459.4f},
    .mix_ramp_grouped = {6.708f, 6.443f},
    .has_depop_prepare = false,
    .depop_for_mix_buffers = {739.64f, 910.97f},
    .delay = kV3PlusDelay,
    .upsample = {312990.0f, 0.0f},
    .downmix_6ch_to_2ch = {9949.7f, 14679.0f},
    .aux =
        {
            .enabled = {7182.136f, 9435.961f},
            .disabled = {472.111f, 462.619f},
        },
    .device_sink_2ch = {8979.956f, 9221.907f},
    .device_sink_6ch = {9177.903f, 9725.897f},
    .circular_buffer_sink = {{531.069f, 0.0f}, {770.257f, 0.0f}},
    .reverb = kV3PlusReverb,
    .i3dl2_reverb = kV3PlusI3dl2Reverb,
    .performance = {498.17f, 489.42f},
    .clear_mix_uses_buffer_count_minus_one = true,
    .clear_mix_buffer = {{266.645f, 0.0f}, {440.681f, 0.0f}},
    .copy_mix_buffer = {842.59f, 986.72f},
    .has_light_limiter_v1 = true,
    .light_limiter_v1 = kV3V4LightLimiterV1,
    .light_limiter_v2 = kV3V4LightLimiterV2,
    .has_multi_tap_biquad_filter = true,
    .multi_tap_biquad_filter = {7424.5f, 9730.4f},
    .has_capture = true,
    .capture =
        {
            .enabled = {426.982f, 435.204f},
            .disabled = {4261.005f, 5858.265f},
        },
    .has_compressor = false,
};

constexpr EstimatorTable kVersion5Table{
    .data_source_v2_uses_src_quality = true,
    .pitch_multiplier = 0.000030518f,
    .data_source_v2_offset = 1.0f,
    .pcm_int16_v1 = {{427.52f, 6329.442f}, {710.143f, 7853.286f}},
    .pcm_int16_v2 = kV3PlusPcmInt16V2,
    .pcm_float_v1 = {{1672.026f, 7681.211f}, {2550.414f, 9663.969f}},
    .pcm_float_v2 = kV3PlusPcmFloatV2,
    .adpcm_v1 = {{1827.665f, 7913.808f}, {2756.372f, 9736.702f}},
    .adpcm_v2 = kV3PlusAdpcmV2,
    .volume = {1311.1f, 1713.6f},
    .volume_ramp = {1425.3f, 1700.0f},
    .biquad_filter = {4173.2f, 5585.1f},
    .mix = {1402.8f, 1853.2f},
    .mix_ramp = {1968.7f, 2459.4f},
    .mix_ramp_grouped = {6.708f, 6.443f},
    .has_depop_prepare = false,
    .depop_for_mix_buffers = {739.64f, 910.97f},
    .delay = kV3PlusDelay,
    .upsample = {312990.0f, 0.0f},
    .downmix_6ch_to_2ch = {9949.7f, 14679.0f},
    .aux =
        {
            .enabled = {7182.136f, 9435.961f},
            .disabled = {472.111f, 462.619f},
        },
    .device_sink_2ch = {8979.956f, 9221.907f},
    .device_sink_6ch = {9177.903f, 9725.897f},
    .circular_buffer_sink = {{531.069f, 0.0f}, {770.257f, 0.0f}},
    .reverb = kV3PlusReverb,
    .i3dl2_reverb = kV3PlusI3dl2Reverb,
    .performance = {498.17f, 489.42f},
    .clear_mix_uses_buffer_count_minus_one = true,
    .clear_mix_buffer = {{266.645f, 0.0f}, {440.681f, 0.0f}},
    .copy_mix_buffer = {842.59f, 986.72f},
    .has_light_limiter_v1 = true,
    .light_limiter_v1 =
        {
            .enabled_160 = {21508.01f, 23120.453f, 26270.053f, 40471.902f},
            .disabled_160 = {897.004f, 931.549f, 975.387f, 1016.778f},
            .enabled_240 = {30565.961f, 32812.91f, 37354.852f, 58486.699f},
            .disabled_240 = {874.429f, 921.553f, 945.262f, 992.26f},
        },
    .light_limiter_v2 =
        {
            .mode = LightLimiterV2Mode::V5,
            .mode0_stats_160 = {23639.584f, 24666.725f, 28876.459f, 47096.078f},
            .mode0_no_stats_160 = {21508.01f, 23120.453f, 26270.053f, 40471.902f},
            .mode1_stats_160 = {23639.584f, 29954.062f, 35807.477f, 58339.773f},
            .mode1_no_stats_160 = {23639.584f, 29954.062f, 35807.477f, 58339.773f},
            .disabled_160 = {897.004f, 931.549f, 975.387f, 1016.778f},
            .mode0_stats_240 = {33875.023f, 35199.938f, 41371.230f, 68370.914f},
            .mode0_no_stats_240 = {30565.961f, 32812.91f, 37354.852f, 58486.699f},
            .mode1_stats_240 = {33942.980f, 28698.893f, 34774.277f, 61897.773f},
            .mode1_no_stats_240 = {30610.248f, 26322.408f, 30369.000f, 51892.090f},
            .disabled_240 = {874.429f, 921.553f, 945.262f, 992.26f},
        },
    .has_multi_tap_biquad_filter = true,
    .multi_tap_biquad_filter = {7424.5f, 9730.4f},
    .has_capture = true,
    .capture =
        {
            .enabled = {426.982f, 435.204f},
            .disabled = {4261.005f, 5858.265f},
        },
    .has_compressor = true,
    .compressor =
        {
            .enabled_160 = {34430.570f, 44253.320f, 63827.457f, 83361.484f},
            .disabled_160 = {630.115f, 638.274f, 705.862f, 782.019f},
            .enabled_240 = {51095.348f, 65693.094f, 95382.852f, 124509.906f},
            .disabled_240 = {840.136f, 826.098f, 901.876f, 965.286f},
        },
};

u32 CommandProcessingTimeEstimatorVersion1::Estimate(
    const PcmInt16DataSourceVersion1Command& command) const {
    return static_cast<u32>(command.pitch * 0.25f * 1.2f);
}

u32 CommandProcessingTimeEstimatorVersion1::Estimate(
    const PcmInt16DataSourceVersion2Command& command) const {
    return static_cast<u32>(command.pitch * 0.25f * 1.2f);
}

u32 CommandProcessingTimeEstimatorVersion1::Estimate(
    [[maybe_unused]] const PcmFloatDataSourceVersion1Command& command) const {
    return 0;
}

u32 CommandProcessingTimeEstimatorVersion1::Estimate(
    [[maybe_unused]] const PcmFloatDataSourceVersion2Command& command) const {
    return 0;
}

u32 CommandProcessingTimeEstimatorVersion1::Estimate(
    const AdpcmDataSourceVersion1Command& command) const {
    return static_cast<u32>(command.pitch * 0.46f * 1.2f);
}

u32 CommandProcessingTimeEstimatorVersion1::Estimate(
    const AdpcmDataSourceVersion2Command& command) const {
    return static_cast<u32>(command.pitch * 0.46f * 1.2f);
}

u32 CommandProcessingTimeEstimatorVersion1::Estimate(
    [[maybe_unused]] const VolumeCommand& command) const {
    return static_cast<u32>((static_cast<f32>(sample_count) * 8.8f) * 1.2f);
}

u32 CommandProcessingTimeEstimatorVersion1::Estimate(
    [[maybe_unused]] const VolumeRampCommand& command) const {
    return static_cast<u32>((static_cast<f32>(sample_count) * 9.8f) * 1.2f);
}

u32 CommandProcessingTimeEstimatorVersion1::Estimate(
    [[maybe_unused]] const BiquadFilterCommand& command) const {
    return static_cast<u32>((static_cast<f32>(sample_count) * 58.0f) * 1.2f);
}

u32 CommandProcessingTimeEstimatorVersion1::Estimate(
    [[maybe_unused]] const MixCommand& command) const {
    return static_cast<u32>((static_cast<f32>(sample_count) * 10.0f) * 1.2f);
}

u32 CommandProcessingTimeEstimatorVersion1::Estimate(
    [[maybe_unused]] const MixRampCommand& command) const {
    return static_cast<u32>((static_cast<f32>(sample_count) * 14.4f) * 1.2f);
}

u32 CommandProcessingTimeEstimatorVersion1::Estimate(const MixRampGroupedCommand& command) const {
    u32 count{0};
    for (u32 i = 0; i < command.buffer_count; i++) {
        if (command.volumes[i] != 0.0f || command.prev_volumes[i] != 0.0f) {
            count++;
        }
    }

    return static_cast<u32>(((static_cast<f32>(sample_count) * 14.4f) * 1.2f) *
                            static_cast<f32>(count));
}

u32 CommandProcessingTimeEstimatorVersion1::Estimate(
    [[maybe_unused]] const DepopPrepareCommand& command) const {
    return 1080;
}

u32 CommandProcessingTimeEstimatorVersion1::Estimate(
    const DepopForMixBuffersCommand& command) const {
    return static_cast<u32>((static_cast<f32>(sample_count) * 8.9f) *
                            static_cast<f32>(command.count));
}

u32 CommandProcessingTimeEstimatorVersion1::Estimate(const DelayCommand& command) const {
    return static_cast<u32>((static_cast<f32>(sample_count) * command.parameter.channel_count) *
                            202.5f);
}

u32 CommandProcessingTimeEstimatorVersion1::Estimate(
    [[maybe_unused]] const UpsampleCommand& command) const {
    return 357915;
}

u32 CommandProcessingTimeEstimatorVersion1::Estimate(
    [[maybe_unused]] const DownMix6chTo2chCommand& command) const {
    return 16108;
}

u32 CommandProcessingTimeEstimatorVersion1::Estimate(const AuxCommand& command) const {
    if (command.enabled) {
        return 15956;
    }
    return 3765;
}

u32 CommandProcessingTimeEstimatorVersion1::Estimate(
    [[maybe_unused]] const DeviceSinkCommand& command) const {
    return 10042;
}

u32 CommandProcessingTimeEstimatorVersion1::Estimate(
    [[maybe_unused]] const CircularBufferSinkCommand& command) const {
    return 55;
}

u32 CommandProcessingTimeEstimatorVersion1::Estimate(const ReverbCommand& command) const {
    if (command.enabled) {
        return static_cast<u32>(
            (command.parameter.channel_count * static_cast<f32>(sample_count) * 750) * 1.2f);
    }
    return 0;
}

u32 CommandProcessingTimeEstimatorVersion1::Estimate(const I3dl2ReverbCommand& command) const {
    if (command.enabled) {
        return static_cast<u32>(
            (command.parameter.channel_count * static_cast<f32>(sample_count) * 530) * 1.2f);
    }
    return 0;
}

u32 CommandProcessingTimeEstimatorVersion1::Estimate(
    [[maybe_unused]] const PerformanceCommand& command) const {
    return 1454;
}

u32 CommandProcessingTimeEstimatorVersion1::Estimate(
    [[maybe_unused]] const ClearMixBufferCommand& command) const {
    return static_cast<u32>(
        ((static_cast<f32>(sample_count) * 0.83f) * static_cast<f32>(buffer_count)) * 1.2f);
}

u32 CommandProcessingTimeEstimatorVersion1::Estimate(
    [[maybe_unused]] const CopyMixBufferCommand& command) const {
    return 0;
}

u32 CommandProcessingTimeEstimatorVersion1::Estimate(
    [[maybe_unused]] const LightLimiterVersion1Command& command) const {
    return 0;
}

u32 CommandProcessingTimeEstimatorVersion1::Estimate(
    [[maybe_unused]] const LightLimiterVersion2Command& command) const {
    return 0;
}

u32 CommandProcessingTimeEstimatorVersion1::Estimate(
    [[maybe_unused]] const MultiTapBiquadFilterCommand& command) const {
    return 0;
}

u32 CommandProcessingTimeEstimatorVersion1::Estimate(
    [[maybe_unused]] const CaptureCommand& command) const {
    return 0;
}

u32 CommandProcessingTimeEstimatorVersion1::Estimate(
    [[maybe_unused]] const CompressorCommand& command) const {
    return 0;
}

u32 TableCommandProcessingTimeEstimator::Estimate(
    const PcmInt16DataSourceVersion1Command& command) const {
    return EstimateDataSourceV1(sample_count, table.pitch_multiplier, command.sample_rate,
                                command.pitch, table.pcm_int16_v1);
}

u32 TableCommandProcessingTimeEstimator::Estimate(
    const PcmInt16DataSourceVersion2Command& command) const {
    return EstimateDataSourceV2(sample_count, table, command.sample_rate, command.pitch,
                                command.src_quality, table.pcm_int16_v2);
}

u32 TableCommandProcessingTimeEstimator::Estimate(
    const PcmFloatDataSourceVersion1Command& command) const {
    return EstimateDataSourceV1(sample_count, table.pitch_multiplier, command.sample_rate,
                                command.pitch, table.pcm_float_v1);
}

u32 TableCommandProcessingTimeEstimator::Estimate(
    const PcmFloatDataSourceVersion2Command& command) const {
    return EstimateDataSourceV2(sample_count, table, command.sample_rate, command.pitch,
                                command.src_quality, table.pcm_float_v2);
}

u32 TableCommandProcessingTimeEstimator::Estimate(
    const AdpcmDataSourceVersion1Command& command) const {
    return EstimateDataSourceV1(sample_count, table.pitch_multiplier, command.sample_rate,
                                command.pitch, table.adpcm_v1);
}

u32 TableCommandProcessingTimeEstimator::Estimate(
    const AdpcmDataSourceVersion2Command& command) const {
    return EstimateDataSourceV2(sample_count, table, command.sample_rate, command.pitch,
                                command.src_quality, table.adpcm_v2);
}

u32 TableCommandProcessingTimeEstimator::Estimate(
    [[maybe_unused]] const VolumeCommand& command) const {
    return LookupBySampleCount(sample_count, table.volume);
}

u32 TableCommandProcessingTimeEstimator::Estimate(
    [[maybe_unused]] const VolumeRampCommand& command) const {
    return LookupBySampleCount(sample_count, table.volume_ramp);
}

u32 TableCommandProcessingTimeEstimator::Estimate(
    [[maybe_unused]] const BiquadFilterCommand& command) const {
    return LookupBySampleCount(sample_count, table.biquad_filter);
}

u32 TableCommandProcessingTimeEstimator::Estimate(
    [[maybe_unused]] const MixCommand& command) const {
    return LookupBySampleCount(sample_count, table.mix);
}

u32 TableCommandProcessingTimeEstimator::Estimate(
    [[maybe_unused]] const MixRampCommand& command) const {
    return LookupBySampleCount(sample_count, table.mix_ramp);
}

u32 TableCommandProcessingTimeEstimator::Estimate(const MixRampGroupedCommand& command) const {
    u32 count{0};
    for (u32 i = 0; i < command.buffer_count; i++) {
        if (command.volumes[i] != 0.0f || command.prev_volumes[i] != 0.0f) {
            count++;
        }
    }

    const auto* coeff =
        LookupBySampleCount(sample_count, table.mix_ramp_grouped.v160, table.mix_ramp_grouped.v240);
    if (!coeff) {
        return 0;
    }
    return static_cast<u32>((static_cast<f32>(sample_count) * *coeff) * static_cast<f32>(count));
}

u32 TableCommandProcessingTimeEstimator::Estimate(
    [[maybe_unused]] const DepopPrepareCommand& command) const {
    if (!table.has_depop_prepare) {
        return 0;
    }
    return LookupBySampleCount(sample_count, table.depop_prepare);
}

u32 TableCommandProcessingTimeEstimator::Estimate(
    [[maybe_unused]] const DepopForMixBuffersCommand& command) const {
    return LookupBySampleCount(sample_count, table.depop_for_mix_buffers);
}

u32 TableCommandProcessingTimeEstimator::Estimate(const DelayCommand& command) const {
    return LookupEnabledByChannel(sample_count, command.enabled, command.parameter.channel_count,
                                  table.delay);
}

u32 TableCommandProcessingTimeEstimator::Estimate(
    [[maybe_unused]] const UpsampleCommand& command) const {
    return LookupBySampleCount(sample_count, table.upsample);
}

u32 TableCommandProcessingTimeEstimator::Estimate(
    [[maybe_unused]] const DownMix6chTo2chCommand& command) const {
    return LookupBySampleCount(sample_count, table.downmix_6ch_to_2ch);
}

u32 TableCommandProcessingTimeEstimator::Estimate(const AuxCommand& command) const {
    return LookupBySampleCount(sample_count,
                               command.enabled ? table.aux.enabled : table.aux.disabled);
}

u32 TableCommandProcessingTimeEstimator::Estimate(const DeviceSinkCommand& command) const {
    switch (command.input_count) {
    case 2:
        return LookupBySampleCount(sample_count, table.device_sink_2ch);
    case 6:
        return LookupBySampleCount(sample_count, table.device_sink_6ch);
    default:
        LOG_ERROR(Service_Audio, "Invalid input count {}", command.input_count);
        return 0;
    }
}

u32 TableCommandProcessingTimeEstimator::Estimate(const CircularBufferSinkCommand& command) const {
    const auto* params = LookupBySampleCount(sample_count, table.circular_buffer_sink.v160,
                                             table.circular_buffer_sink.v240);
    if (!params) {
        return 0;
    }
    return static_cast<u32>(static_cast<f32>(command.input_count) * params->slope + params->offset);
}

u32 TableCommandProcessingTimeEstimator::Estimate(const ReverbCommand& command) const {
    return LookupEnabledByChannel(sample_count, command.enabled, command.parameter.channel_count,
                                  table.reverb);
}

u32 TableCommandProcessingTimeEstimator::Estimate(const I3dl2ReverbCommand& command) const {
    return LookupEnabledByChannel(sample_count, command.enabled, command.parameter.channel_count,
                                  table.i3dl2_reverb);
}

u32 TableCommandProcessingTimeEstimator::Estimate(
    [[maybe_unused]] const PerformanceCommand& command) const {
    return LookupBySampleCount(sample_count, table.performance);
}

u32 TableCommandProcessingTimeEstimator::Estimate(
    [[maybe_unused]] const ClearMixBufferCommand& command) const {
    const auto* params =
        LookupBySampleCount(sample_count, table.clear_mix_buffer.v160, table.clear_mix_buffer.v240);
    if (!params) {
        return 0;
    }
    const u32 effective_count =
        table.clear_mix_uses_buffer_count_minus_one ? (buffer_count - 1) : buffer_count;
    return static_cast<u32>(static_cast<f32>(effective_count) * params->slope + params->offset);
}

u32 TableCommandProcessingTimeEstimator::Estimate(
    [[maybe_unused]] const CopyMixBufferCommand& command) const {
    return LookupBySampleCount(sample_count, table.copy_mix_buffer);
}

u32 TableCommandProcessingTimeEstimator::Estimate(
    const LightLimiterVersion1Command& command) const {
    if (!table.has_light_limiter_v1) {
        return 0;
    }
    return LookupEnabledByChannel(sample_count, command.enabled, command.parameter.channel_count,
                                  table.light_limiter_v1);
}

u32 TableCommandProcessingTimeEstimator::Estimate(
    const LightLimiterVersion2Command& command) const {
    return LookupLightLimiterV2(sample_count, command, table.light_limiter_v2);
}

u32 TableCommandProcessingTimeEstimator::Estimate(
    [[maybe_unused]] const MultiTapBiquadFilterCommand& command) const {
    if (!table.has_multi_tap_biquad_filter) {
        return 0;
    }
    return LookupBySampleCount(sample_count, table.multi_tap_biquad_filter);
}

u32 TableCommandProcessingTimeEstimator::Estimate(const CaptureCommand& command) const {
    if (!table.has_capture) {
        return 0;
    }
    return LookupBySampleCount(sample_count,
                               command.enabled ? table.capture.enabled : table.capture.disabled);
}

u32 TableCommandProcessingTimeEstimator::Estimate(const CompressorCommand& command) const {
    if (!table.has_compressor) {
        return 0;
    }
    const auto channel_count = command.parameter.channel_count;
    if (channel_count != 1 && channel_count != 2 && channel_count != 4 && channel_count != 6) {
        LOG_ERROR(Service_Audio, "Invalid channel count {}", channel_count);
        return 0;
    }
    const auto* channels = LookupBySampleCount(
        sample_count,
        command.enabled ? table.compressor.enabled_160 : table.compressor.disabled_160,
        command.enabled ? table.compressor.enabled_240 : table.compressor.disabled_240);
    if (!channels) {
        return 0;
    }
    return LookupByChannel(channel_count, *channels);
}

} // namespace AudioCore::Renderer
