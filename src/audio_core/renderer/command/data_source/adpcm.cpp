// SPDX-FileCopyrightText: Copyright 2022 yuzu Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "audio_core/renderer/command/data_source/adpcm.h"
#include "audio_core/renderer/command/data_source/data_source_helpers.h"

namespace AudioCore::Renderer {

void AdpcmDataSourceVersion1Command::Dump(const AudioRenderer::CommandListProcessor& processor,
                                          std::string& string) {
    DumpDataSourceCommand<SampleFormat::Adpcm>("AdpcmDataSourceVersion1Command", processor, *this,
                                               string);
}

void AdpcmDataSourceVersion1Command::Process(const AudioRenderer::CommandListProcessor& processor) {
    ProcessDataSourceCommand<SampleFormat::Adpcm, true>(processor, *this);
}

bool AdpcmDataSourceVersion1Command::Verify(
    [[maybe_unused]] const AudioRenderer::CommandListProcessor& processor) {
    return true;
}

void AdpcmDataSourceVersion2Command::Dump(const AudioRenderer::CommandListProcessor& processor,
                                          std::string& string) {
    DumpDataSourceCommand<SampleFormat::Adpcm>("AdpcmDataSourceVersion2Command", processor, *this,
                                               string);
}

void AdpcmDataSourceVersion2Command::Process(const AudioRenderer::CommandListProcessor& processor) {
    ProcessDataSourceCommand<SampleFormat::Adpcm, false>(processor, *this);
}

bool AdpcmDataSourceVersion2Command::Verify(
    [[maybe_unused]] const AudioRenderer::CommandListProcessor& processor) {
    return true;
}

} // namespace AudioCore::Renderer
