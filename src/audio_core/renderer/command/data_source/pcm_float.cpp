// SPDX-FileCopyrightText: Copyright 2022 yuzu Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "audio_core/renderer/command/data_source/data_source_helpers.h"
#include "audio_core/renderer/command/data_source/pcm_float.h"

namespace AudioCore::Renderer {

void PcmFloatDataSourceVersion1Command::Dump(const AudioRenderer::CommandListProcessor& processor,
                                             std::string& string) {
    DumpDataSourceCommand<SampleFormat::PcmFloat>("PcmFloatDataSourceVersion1Command", processor,
                                                  *this, string);
}

void PcmFloatDataSourceVersion1Command::Process(
    const AudioRenderer::CommandListProcessor& processor) {
    ProcessDataSourceCommand<SampleFormat::PcmFloat, true>(processor, *this);
}

bool PcmFloatDataSourceVersion1Command::Verify(
    [[maybe_unused]] const AudioRenderer::CommandListProcessor& processor) {
    return true;
}

void PcmFloatDataSourceVersion2Command::Dump(const AudioRenderer::CommandListProcessor& processor,
                                             std::string& string) {
    DumpDataSourceCommand<SampleFormat::PcmFloat>("PcmFloatDataSourceVersion2Command", processor,
                                                  *this, string);
}

void PcmFloatDataSourceVersion2Command::Process(
    const AudioRenderer::CommandListProcessor& processor) {
    ProcessDataSourceCommand<SampleFormat::PcmFloat, false>(processor, *this);
}

bool PcmFloatDataSourceVersion2Command::Verify(
    [[maybe_unused]] const AudioRenderer::CommandListProcessor& processor) {
    return true;
}

} // namespace AudioCore::Renderer
