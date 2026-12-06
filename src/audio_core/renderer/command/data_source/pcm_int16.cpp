// SPDX-FileCopyrightText: Copyright 2022 yuzu Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "audio_core/renderer/command/data_source/data_source_helpers.h"
#include "audio_core/renderer/command/data_source/pcm_int16.h"

namespace AudioCore::Renderer {

void PcmInt16DataSourceVersion1Command::Dump(const AudioRenderer::CommandListProcessor& processor,
                                             std::string& string) {
    DumpDataSourceCommand<SampleFormat::PcmInt16>("PcmInt16DataSourceVersion1Command", processor,
                                                  *this, string);
}

void PcmInt16DataSourceVersion1Command::Process(
    const AudioRenderer::CommandListProcessor& processor) {
    ProcessDataSourceCommand<SampleFormat::PcmInt16, true>(processor, *this);
}

bool PcmInt16DataSourceVersion1Command::Verify(
    [[maybe_unused]] const AudioRenderer::CommandListProcessor& processor) {
    return true;
}

void PcmInt16DataSourceVersion2Command::Dump(const AudioRenderer::CommandListProcessor& processor,
                                             std::string& string) {
    DumpDataSourceCommand<SampleFormat::PcmInt16>("PcmInt16DataSourceVersion2Command", processor,
                                                  *this, string);
}

void PcmInt16DataSourceVersion2Command::Process(
    const AudioRenderer::CommandListProcessor& processor) {
    ProcessDataSourceCommand<SampleFormat::PcmInt16, false>(processor, *this);
}

bool PcmInt16DataSourceVersion2Command::Verify(
    [[maybe_unused]] const AudioRenderer::CommandListProcessor& processor) {
    return true;
}

} // namespace AudioCore::Renderer
