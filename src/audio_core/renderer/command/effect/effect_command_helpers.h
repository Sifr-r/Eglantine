// SPDX-FileCopyrightText: Copyright 2022 yuzu Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <array>
#include <span>
#include <string>
#include <string_view>

#include <fmt/format.h>

#include "audio_core/adsp/apps/audio_renderer/command_list_processor.h"
#include "common/common_types.h"

namespace AudioCore::Renderer {

template <size_t N>
bool ExtractChannelMixBuffers(const ADSP::AudioRenderer::CommandListProcessor& processor,
                              const u32 channel_count, const std::array<s16, N>& inputs,
                              const std::array<s16, N>& outputs,
                              std::array<std::span<const s32>, N>& input_buffers,
                              std::array<std::span<s32>, N>& output_buffers) {
    for (u32 i = 0; i < channel_count; i++) {
        if (inputs[i] < 0 || outputs[i] < 0 ||
            static_cast<size_t>(inputs[i] + 1) * processor.sample_count >
                processor.mix_buffers.size() ||
            static_cast<size_t>(outputs[i] + 1) * processor.sample_count >
                processor.mix_buffers.size()) {
            return false;
        }
        input_buffers[i] =
            processor.mix_buffers.subspan(inputs[i] * processor.sample_count, processor.sample_count);
        output_buffers[i] = processor.mix_buffers.subspan(outputs[i] * processor.sample_count,
                                                          processor.sample_count);
    }
    return true;
}

template <size_t N>
void DumpChannelEffect(const std::string_view header, const std::array<s16, N>& inputs,
                       const std::array<s16, N>& outputs, const u32 count, std::string& string) {
    string += header;
    for (u32 i = 0; i < count; i++) {
        string += fmt::format("{:02X}, ", inputs[i]);
    }
    string += "\n\toutputs: ";
    for (u32 i = 0; i < count; i++) {
        string += fmt::format("{:02X}, ", outputs[i]);
    }
    string += "\n";
}

template <typename ParameterState, typename UpdateFn, typename InitFn>
void DispatchEffectState(const bool effect_enabled, const ParameterState state_enum,
                         UpdateFn&& update_fn, InitFn&& init_fn) {
    if (effect_enabled) {
        if (state_enum == ParameterState::Updating) {
            update_fn();
        } else if (state_enum == ParameterState::Initialized) {
            init_fn();
        }
    }
}

} // namespace AudioCore::Renderer
