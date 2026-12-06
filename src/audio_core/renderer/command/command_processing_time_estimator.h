// SPDX-FileCopyrightText: Copyright 2022 yuzu Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "audio_core/renderer/command/commands.h"
#include "common/common_types.h"

namespace AudioCore::Renderer {
/**
 * Estimate the processing time required for all commands.
 */
class ICommandProcessingTimeEstimator {
public:
    virtual ~ICommandProcessingTimeEstimator() = default;

    virtual u32 Estimate(const PcmInt16DataSourceVersion1Command& command) const = 0;
    virtual u32 Estimate(const PcmInt16DataSourceVersion2Command& command) const = 0;
    virtual u32 Estimate(const PcmFloatDataSourceVersion1Command& command) const = 0;
    virtual u32 Estimate(const PcmFloatDataSourceVersion2Command& command) const = 0;
    virtual u32 Estimate(const AdpcmDataSourceVersion1Command& command) const = 0;
    virtual u32 Estimate(const AdpcmDataSourceVersion2Command& command) const = 0;
    virtual u32 Estimate(const VolumeCommand& command) const = 0;
    virtual u32 Estimate(const VolumeRampCommand& command) const = 0;
    virtual u32 Estimate(const BiquadFilterCommand& command) const = 0;
    virtual u32 Estimate(const MixCommand& command) const = 0;
    virtual u32 Estimate(const MixRampCommand& command) const = 0;
    virtual u32 Estimate(const MixRampGroupedCommand& command) const = 0;
    virtual u32 Estimate(const DepopPrepareCommand& command) const = 0;
    virtual u32 Estimate(const DepopForMixBuffersCommand& command) const = 0;
    virtual u32 Estimate(const DelayCommand& command) const = 0;
    virtual u32 Estimate(const UpsampleCommand& command) const = 0;
    virtual u32 Estimate(const DownMix6chTo2chCommand& command) const = 0;
    virtual u32 Estimate(const AuxCommand& command) const = 0;
    virtual u32 Estimate(const DeviceSinkCommand& command) const = 0;
    virtual u32 Estimate(const CircularBufferSinkCommand& command) const = 0;
    virtual u32 Estimate(const ReverbCommand& command) const = 0;
    virtual u32 Estimate(const I3dl2ReverbCommand& command) const = 0;
    virtual u32 Estimate(const PerformanceCommand& command) const = 0;
    virtual u32 Estimate(const ClearMixBufferCommand& command) const = 0;
    virtual u32 Estimate(const CopyMixBufferCommand& command) const = 0;
    virtual u32 Estimate(const LightLimiterVersion1Command& command) const = 0;
    virtual u32 Estimate(const LightLimiterVersion2Command& command) const = 0;
    virtual u32 Estimate(const MultiTapBiquadFilterCommand& command) const = 0;
    virtual u32 Estimate(const CaptureCommand& command) const = 0;
    virtual u32 Estimate(const CompressorCommand& command) const = 0;
};

class CommandProcessingTimeEstimatorVersion1 final : public ICommandProcessingTimeEstimator {
public:
    CommandProcessingTimeEstimatorVersion1(u32 sample_count_, u32 buffer_count_)
        : sample_count{sample_count_}, buffer_count{buffer_count_} {}

    u32 Estimate(const PcmInt16DataSourceVersion1Command& command) const override;
    u32 Estimate(const PcmInt16DataSourceVersion2Command& command) const override;
    u32 Estimate(const PcmFloatDataSourceVersion1Command& command) const override;
    u32 Estimate(const PcmFloatDataSourceVersion2Command& command) const override;
    u32 Estimate(const AdpcmDataSourceVersion1Command& command) const override;
    u32 Estimate(const AdpcmDataSourceVersion2Command& command) const override;
    u32 Estimate(const VolumeCommand& command) const override;
    u32 Estimate(const VolumeRampCommand& command) const override;
    u32 Estimate(const BiquadFilterCommand& command) const override;
    u32 Estimate(const MixCommand& command) const override;
    u32 Estimate(const MixRampCommand& command) const override;
    u32 Estimate(const MixRampGroupedCommand& command) const override;
    u32 Estimate(const DepopPrepareCommand& command) const override;
    u32 Estimate(const DepopForMixBuffersCommand& command) const override;
    u32 Estimate(const DelayCommand& command) const override;
    u32 Estimate(const UpsampleCommand& command) const override;
    u32 Estimate(const DownMix6chTo2chCommand& command) const override;
    u32 Estimate(const AuxCommand& command) const override;
    u32 Estimate(const DeviceSinkCommand& command) const override;
    u32 Estimate(const CircularBufferSinkCommand& command) const override;
    u32 Estimate(const ReverbCommand& command) const override;
    u32 Estimate(const I3dl2ReverbCommand& command) const override;
    u32 Estimate(const PerformanceCommand& command) const override;
    u32 Estimate(const ClearMixBufferCommand& command) const override;
    u32 Estimate(const CopyMixBufferCommand& command) const override;
    u32 Estimate(const LightLimiterVersion1Command& command) const override;
    u32 Estimate(const LightLimiterVersion2Command& command) const override;
    u32 Estimate(const MultiTapBiquadFilterCommand& command) const override;
    u32 Estimate(const CaptureCommand& command) const override;
    u32 Estimate(const CompressorCommand& command) const override;

private:
    u32 sample_count{};
    u32 buffer_count{};
};

struct SampleCountPair {
    f32 v160{};
    f32 v240{};
};

struct LinearParams {
    f32 slope{};
    f32 offset{};
};

struct LinearSampleCountPair {
    LinearParams v160{};
    LinearParams v240{};
};

struct SrcQualityLinearTable {
    LinearSampleCountPair medium{};
    LinearSampleCountPair high{};
    LinearSampleCountPair low{};
};

struct ChannelValues {
    f32 ch1{};
    f32 ch2{};
    f32 ch4{};
    f32 ch6{};
};

struct EnabledChannelTable {
    ChannelValues enabled_160{};
    ChannelValues disabled_160{};
    ChannelValues enabled_240{};
    ChannelValues disabled_240{};
};

struct EnabledSampleCountPair {
    SampleCountPair enabled{};
    SampleCountPair disabled{};
};

enum class LightLimiterV2Mode {
    None,
    V3_V4,
    V5,
};

struct LightLimiterV2Table {
    LightLimiterV2Mode mode{LightLimiterV2Mode::None};
    ChannelValues mode0_stats_160{};
    ChannelValues mode0_no_stats_160{};
    ChannelValues mode1_stats_160{};
    ChannelValues mode1_no_stats_160{};
    ChannelValues disabled_160{};
    ChannelValues mode0_stats_240{};
    ChannelValues mode0_no_stats_240{};
    ChannelValues mode1_stats_240{};
    ChannelValues mode1_no_stats_240{};
    ChannelValues disabled_240{};
};

struct EstimatorTable {
    bool data_source_v2_uses_src_quality{true};
    f32 pitch_multiplier{0.000030518f};
    f32 data_source_v2_offset{1.0f};
    LinearSampleCountPair pcm_int16_v1{};
    SrcQualityLinearTable pcm_int16_v2{};
    LinearSampleCountPair pcm_float_v1{};
    SrcQualityLinearTable pcm_float_v2{};
    LinearSampleCountPair adpcm_v1{};
    SrcQualityLinearTable adpcm_v2{};
    SampleCountPair volume{};
    SampleCountPair volume_ramp{};
    SampleCountPair biquad_filter{};
    SampleCountPair mix{};
    SampleCountPair mix_ramp{};
    SampleCountPair mix_ramp_grouped{};
    bool has_depop_prepare{false};
    SampleCountPair depop_prepare{};
    SampleCountPair depop_for_mix_buffers{};
    EnabledChannelTable delay{};
    SampleCountPair upsample{};
    SampleCountPair downmix_6ch_to_2ch{};
    EnabledSampleCountPair aux{};
    SampleCountPair device_sink_2ch{};
    SampleCountPair device_sink_6ch{};
    LinearSampleCountPair circular_buffer_sink{};
    EnabledChannelTable reverb{};
    EnabledChannelTable i3dl2_reverb{};
    SampleCountPair performance{};
    bool clear_mix_uses_buffer_count_minus_one{true};
    LinearSampleCountPair clear_mix_buffer{};
    SampleCountPair copy_mix_buffer{};
    bool has_light_limiter_v1{true};
    EnabledChannelTable light_limiter_v1{};
    LightLimiterV2Table light_limiter_v2{};
    bool has_multi_tap_biquad_filter{true};
    SampleCountPair multi_tap_biquad_filter{};
    bool has_capture{true};
    EnabledSampleCountPair capture{};
    bool has_compressor{true};
    EnabledChannelTable compressor{};
};

extern const EstimatorTable kVersion2Table;
extern const EstimatorTable kVersion3Table;
extern const EstimatorTable kVersion4Table;
extern const EstimatorTable kVersion5Table;

class TableCommandProcessingTimeEstimator final : public ICommandProcessingTimeEstimator {
public:
    TableCommandProcessingTimeEstimator(u32 sample_count_, u32 buffer_count_,
                                        const EstimatorTable& table_)
        : sample_count{sample_count_}, buffer_count{buffer_count_}, table{table_} {}

    u32 Estimate(const PcmInt16DataSourceVersion1Command& command) const override;
    u32 Estimate(const PcmInt16DataSourceVersion2Command& command) const override;
    u32 Estimate(const PcmFloatDataSourceVersion1Command& command) const override;
    u32 Estimate(const PcmFloatDataSourceVersion2Command& command) const override;
    u32 Estimate(const AdpcmDataSourceVersion1Command& command) const override;
    u32 Estimate(const AdpcmDataSourceVersion2Command& command) const override;
    u32 Estimate(const VolumeCommand& command) const override;
    u32 Estimate(const VolumeRampCommand& command) const override;
    u32 Estimate(const BiquadFilterCommand& command) const override;
    u32 Estimate(const MixCommand& command) const override;
    u32 Estimate(const MixRampCommand& command) const override;
    u32 Estimate(const MixRampGroupedCommand& command) const override;
    u32 Estimate(const DepopPrepareCommand& command) const override;
    u32 Estimate(const DepopForMixBuffersCommand& command) const override;
    u32 Estimate(const DelayCommand& command) const override;
    u32 Estimate(const UpsampleCommand& command) const override;
    u32 Estimate(const DownMix6chTo2chCommand& command) const override;
    u32 Estimate(const AuxCommand& command) const override;
    u32 Estimate(const DeviceSinkCommand& command) const override;
    u32 Estimate(const CircularBufferSinkCommand& command) const override;
    u32 Estimate(const ReverbCommand& command) const override;
    u32 Estimate(const I3dl2ReverbCommand& command) const override;
    u32 Estimate(const PerformanceCommand& command) const override;
    u32 Estimate(const ClearMixBufferCommand& command) const override;
    u32 Estimate(const CopyMixBufferCommand& command) const override;
    u32 Estimate(const LightLimiterVersion1Command& command) const override;
    u32 Estimate(const LightLimiterVersion2Command& command) const override;
    u32 Estimate(const MultiTapBiquadFilterCommand& command) const override;
    u32 Estimate(const CaptureCommand& command) const override;
    u32 Estimate(const CompressorCommand& command) const override;

private:
    u32 sample_count{};
    u32 buffer_count{};
    const EstimatorTable& table;
};

} // namespace AudioCore::Renderer
