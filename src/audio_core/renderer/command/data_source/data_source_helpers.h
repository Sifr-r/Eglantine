// SPDX-FileCopyrightText: Copyright 2022 yuzu Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <string>
#include <string_view>

#include <fmt/format.h>

#include "audio_core/adsp/apps/audio_renderer/command_list_processor.h"
#include "audio_core/common/common.h"
#include "audio_core/renderer/command/data_source/decode.h"

namespace AudioCore::Renderer {

template <SampleFormat Format, bool IsV1, typename Cmd>
void ProcessDataSourceCommand(const ADSP::AudioRenderer::CommandListProcessor& processor,
                              Cmd& cmd) {
    auto out_buffer{processor.mix_buffers.subspan(cmd.output_index * processor.sample_count,
                                                  processor.sample_count)};

    if constexpr (IsV1) {
        for (auto& wave_buffer : cmd.wave_buffers) {
            wave_buffer.loop_start_offset = wave_buffer.start_offset;
            wave_buffer.loop_end_offset = wave_buffer.end_offset;
            wave_buffer.loop_count = wave_buffer.loop ? -1 : 0;
        }
    }

    s8 channel{0};
    s8 channel_count{1};
    CpuAddr data_address{0};
    u64 data_size{0};

    if constexpr (Format == SampleFormat::Adpcm) {
        data_address = cmd.data_address;
        data_size = cmd.data_size;
    } else {
        channel = cmd.channel_index;
        channel_count = cmd.channel_count;
    }

    DecodeFromWaveBuffersArgs args{
        .sample_format{Format},
        .output{out_buffer},
        .voice_state{reinterpret_cast<VoiceState*>(cmd.voice_state)},
        .wave_buffers{cmd.wave_buffers},
        .channel{channel},
        .channel_count{channel_count},
        .src_quality{cmd.src_quality},
        .pitch{cmd.pitch},
        .source_sample_rate{cmd.sample_rate},
        .target_sample_rate{processor.target_sample_rate},
        .sample_count{processor.sample_count},
        .data_address{data_address},
        .data_size{data_size},
        .IsVoicePlayedSampleCountResetAtLoopPointSupported{(cmd.flags & 1) != 0},
        .IsVoicePitchAndSrcSkippedSupported{(cmd.flags & 2) != 0},
    };

    DecodeFromWaveBuffers(*processor.memory, args);
}

template <SampleFormat Format, typename Cmd>
void DumpDataSourceCommand(const std::string_view name,
                           const ADSP::AudioRenderer::CommandListProcessor& processor,
                           const Cmd& cmd, std::string& string) {
    if constexpr (Format == SampleFormat::Adpcm) {
        string += fmt::format("{}\n\toutput_index {:02X} source sample "
                              "rate {} target sample rate {} src quality {}\n",
                              name, cmd.output_index, cmd.sample_rate, processor.target_sample_rate,
                              cmd.src_quality);
    } else {
        string += fmt::format(
            "{}\n\toutput_index {:02X} channel {} "
            "channel count {} source sample rate {} target sample rate {} src quality {}\n",
            name, cmd.output_index, cmd.channel_index, cmd.channel_count, cmd.sample_rate,
            processor.target_sample_rate, cmd.src_quality);
    }
}

} // namespace AudioCore::Renderer
