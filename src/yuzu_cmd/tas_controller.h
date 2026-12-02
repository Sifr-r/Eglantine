// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <cstddef>
#include <optional>
#include <string>

#include <SDL3/SDL_events.h>

#include "input_common/drivers/tas_input.h"

namespace Core {
struct LaunchParams;
class System;
} // namespace Core

namespace InputCommon {
class InputSubsystem;
}

namespace YuzuCmd::Tas {

struct ActionResult {
    bool ok{};
    std::string message{};
    std::optional<std::string> saved_path{};
};

struct Snapshot {
    InputCommon::TasInput::TasState state{InputCommon::TasInput::TasState::Stopped};
    std::size_t frame{};
    std::size_t total_frames{};
};

[[nodiscard]] bool IsHandheldActive(Core::System& system);

void OnFrameDisplayed(Core::System& system, InputCommon::InputSubsystem& input_subsystem);

void ConfigureFromLaunch(const Core::LaunchParams& lp,
                         InputCommon::InputSubsystem& input_subsystem);

ActionResult ToggleRecord(Core::System& system, InputCommon::InputSubsystem& input_subsystem);
ActionResult TogglePlay(Core::System& system, InputCommon::InputSubsystem& input_subsystem);
ActionResult ResetScript(InputCommon::InputSubsystem& input_subsystem);

std::optional<InputCommon::TasInput::TasSaveResult> SaveIfRecording(
    InputCommon::InputSubsystem& input_subsystem);

[[nodiscard]] Snapshot GetSnapshot(const InputCommon::InputSubsystem& input_subsystem);
[[nodiscard]] std::string FormatTitleSuffix(const InputCommon::InputSubsystem& input_subsystem);

bool HandleSdlHotkey(const SDL_Event& event, Core::System& system,
                     InputCommon::InputSubsystem& input_subsystem,
                     ActionResult* out_result = nullptr);

} // namespace YuzuCmd::Tas
