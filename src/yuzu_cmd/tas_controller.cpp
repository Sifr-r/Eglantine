// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include "yuzu_cmd/tas_controller.h"

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <string_view>

#include <fmt/format.h>

#include "common/fs/path_util.h"
#include "common/logging.h"
#include "common/settings.h"
#include "core/core.h"
#include "core/launch_params.h"
#include "hid_core/frontend/emulated_controller.h"
#include "hid_core/hid_core.h"
#include "input_common/main.h"

namespace YuzuCmd::Tas {
namespace {

using InputCommon::TasInput::TasAnalog;
using InputCommon::TasInput::TasButton;
using InputCommon::TasInput::TasSaveResult;
using InputCommon::TasInput::TasState;

bool EnvFlagEnabled(const char* name) {
    const char* value = std::getenv(name);
    if (value == nullptr || *value == '\0') {
        return false;
    }
    const std::string_view sv{value};
    return sv == "1" || sv == "true" || sv == "TRUE";
}

Core::HID::EmulatedController* ActiveController(Core::System& system) {
    if (!system.IsPoweredOn()) {
        return nullptr;
    }
    const auto id =
        IsHandheldActive(system) ? Core::HID::NpadIdType::Handheld : Core::HID::NpadIdType::Player1;
    return system.HIDCore().GetEmulatedController(id);
}

void ResetSystemButtonsIfPowered(Core::System& system) {
    if (auto* controller = ActiveController(system)) {
        controller->ResetSystemButtons();
    }
}

} // namespace

bool IsHandheldActive(Core::System& system) {
    if (!system.IsPoweredOn()) {
        return false;
    }
    auto& hid = system.HIDCore();
    const auto* player1 = hid.GetEmulatedController(Core::HID::NpadIdType::Player1);
    const auto* handheld = hid.GetEmulatedController(Core::HID::NpadIdType::Handheld);
    if (!handheld || !handheld->IsConnected()) {
        return false;
    }
    return !Settings::IsDockedMode() || !player1 || !player1->IsConnected();
}

void OnFrameDisplayed(Core::System& system, InputCommon::InputSubsystem& input_subsystem) {
    auto* tas = input_subsystem.GetTas();
    if (!tas) {
        return;
    }
    const bool use_handheld = IsHandheldActive(system);
    if (system.IsPoweredOn() && tas->IsRecording()) {
        if (const auto* controller = ActiveController(system)) {
            const auto button_values = controller->GetButtonsValues();
            const auto sticks = controller->GetSticks();
            u64 buttons = 0;
            for (std::size_t i = 0; i < 20 && i < button_values.size(); ++i) {
                if (button_values[i].value) {
                    buttons |= (u64{1} << i);
                }
            }
            if (button_values[Settings::NativeButton::SLRight].value) {
                buttons |= static_cast<u64>(TasButton::BUTTON_SL);
            }
            if (button_values[Settings::NativeButton::SRRight].value) {
                buttons |= static_cast<u64>(TasButton::BUTTON_SR);
            }
            const TasAnalog left_axis{
                .x = static_cast<float>(sticks.left.x) / Core::HID::HID_JOYSTICK_MAX,
                .y = static_cast<float>(sticks.left.y) / Core::HID::HID_JOYSTICK_MAX,
            };
            const TasAnalog right_axis{
                .x = static_cast<float>(sticks.right.x) / Core::HID::HID_JOYSTICK_MAX,
                .y = static_cast<float>(sticks.right.y) / Core::HID::HID_JOYSTICK_MAX,
            };
            tas->RecordInput(buttons, left_axis, right_axis);
        }
    }
    tas->UpdateThread(use_handheld);
}

void ConfigureFromLaunch(const Core::LaunchParams& lp,
                         InputCommon::InputSubsystem& input_subsystem) {
    auto* tas = input_subsystem.GetTas();
    if (!tas) {
        return;
    }
    if (lp.tas_loop || EnvFlagEnabled("EDEN_TAS_LOOP")) {
        Settings::values.tas_loop.SetValue(true);
    }

    std::optional<std::string> record_path = lp.tas_record_path;
    if (!record_path || record_path->empty()) {
        if (const char* env = std::getenv("EDEN_TAS_RECORD"); env && *env) {
            record_path = env;
        }
    }

    std::optional<std::string> play_path = lp.tas_play_path;
    if (!play_path || play_path->empty()) {
        if (const char* env = std::getenv("EDEN_TAS_PLAY"); env && *env) {
            play_path = env;
        }
    }

    if (record_path && !record_path->empty()) {
        const std::filesystem::path target{Common::FS::ToU8String(*record_path)};
        tas->SetRecordOutputPath(target);
        tas->StartRecording();
        LOG_INFO(Frontend, "TAS recording started on boot -> '{}'",
                 Common::FS::PathToUTF8String(target));
    } else if (play_path && !play_path->empty()) {
        const std::filesystem::path target{Common::FS::ToU8String(*play_path)};
        tas->SetCustomScriptPath(target);
        if (tas->StartPlayback(true)) {
            const auto snap = GetSnapshot(input_subsystem);
            LOG_INFO(Frontend, "TAS playback started on boot <- '{}' ({} frames)",
                     Common::FS::PathToUTF8String(target), snap.total_frames);
        } else {
            LOG_WARNING(Frontend, "TAS playback requested on boot, but '{}' is empty or missing",
                        Common::FS::PathToUTF8String(target));
        }
    }
}

ActionResult ToggleRecord(Core::System& system, InputCommon::InputSubsystem& input_subsystem) {
    auto* tas = input_subsystem.GetTas();
    if (!tas) {
        return {.ok = false, .message = "TAS engine is not available"};
    }
    if (tas->IsRecording()) {
        const auto res = tas->StopAndSaveRecording(true);
        if (!res.ok) {
            LOG_WARNING(Frontend, "TAS recording stopped without saving: {}", res.error);
            return {.ok = false, .message = res.error};
        }
        const std::string saved_utf8 = Common::FS::PathToUTF8String(res.path);
        LOG_INFO(Frontend, "TAS recording saved ({} frames) -> '{}'", res.frames, saved_utf8);
        return {
            .ok = true,
            .message = fmt::format("Saved TAS ({} frames) to {}", res.frames, saved_utf8),
            .saved_path = saved_utf8,
        };
    }
    ResetSystemButtonsIfPowered(system);
    tas->StartRecording();
    LOG_INFO(Frontend, "TAS recording started -> '{}'",
             Common::FS::PathToUTF8String(tas->GetRecordOutputPath()));
    return {.ok = true, .message = "TAS recording started"};
}

ActionResult TogglePlay(Core::System& system, InputCommon::InputSubsystem& input_subsystem) {
    auto* tas = input_subsystem.GetTas();
    if (!tas) {
        return {.ok = false, .message = "TAS engine is not available"};
    }
    if (tas->IsRecording()) {
        return {.ok = false, .message = "Stop TAS recording before starting playback"};
    }
    if (tas->IsRunning()) {
        const auto snap = GetSnapshot(input_subsystem);
        tas->Stop();
        LOG_INFO(Frontend, "TAS playback stopped at frame {}/{}", snap.frame, snap.total_frames);
        return {.ok = true, .message = "TAS playback stopped"};
    }
    ResetSystemButtonsIfPowered(system);
    if (!tas->StartPlayback(true)) {
        return {.ok = false, .message = "No TAS script loaded (record one first)"};
    }
    const auto snap = GetSnapshot(input_subsystem);
    LOG_INFO(Frontend, "TAS playback started <- '{}' ({} frames)",
             Common::FS::PathToUTF8String(tas->GetActiveScriptPath()), snap.total_frames);
    return {
        .ok = true,
        .message = fmt::format("Playing TAS ({} frames)", snap.total_frames),
    };
}

ActionResult ResetScript(InputCommon::InputSubsystem& input_subsystem) {
    auto* tas = input_subsystem.GetTas();
    if (!tas) {
        return {.ok = false, .message = "TAS engine is not available"};
    }
    Settings::values.tas_enable.SetValue(true);
    tas->Stop();
    tas->Reset();
    const auto snap = GetSnapshot(input_subsystem);
    LOG_INFO(Frontend, "TAS script reloaded <- '{}' ({} frames)",
             Common::FS::PathToUTF8String(tas->GetActiveScriptPath()), snap.total_frames);
    return {
        .ok = true,
        .message = fmt::format("Reloaded TAS script ({} frames)", snap.total_frames),
    };
}

std::optional<TasSaveResult> SaveIfRecording(InputCommon::InputSubsystem& input_subsystem) {
    auto* tas = input_subsystem.GetTas();
    if (!tas || !tas->IsRecording()) {
        return std::nullopt;
    }
    const auto res = tas->StopAndSaveRecording(true);
    if (res.ok) {
        LOG_INFO(Frontend, "TAS recording auto-saved on exit ({} frames) -> '{}'", res.frames,
                 Common::FS::PathToUTF8String(res.path));
    } else {
        LOG_WARNING(Frontend, "TAS recording auto-save skipped: {}", res.error);
    }
    return res;
}

Snapshot GetSnapshot(const InputCommon::InputSubsystem& input_subsystem) {
    const auto* tas = input_subsystem.GetTas();
    if (!tas) {
        return {};
    }
    const auto [state, frame, lengths] = tas->GetStatus();
    const std::size_t total = state == TasState::Recording
                                  ? lengths[0]
                                  : *std::max_element(lengths.begin(), lengths.end());
    return Snapshot{
        .state = state,
        .frame = frame,
        .total_frames = total,
    };
}

std::string FormatTitleSuffix(const InputCommon::InputSubsystem& input_subsystem) {
    const auto snap = GetSnapshot(input_subsystem);
    switch (snap.state) {
    case TasState::Recording:
        return fmt::format(" | TAS REC {}f", snap.frame);
    case TasState::Running:
        return fmt::format(" | TAS PLAY {}/{}f", snap.frame, snap.total_frames);
    case TasState::Stopped:
        return {};
    }
    return {};
}

bool HandleSdlHotkey(const SDL_Event& event, Core::System& system,
                     InputCommon::InputSubsystem& input_subsystem, ActionResult* out_result) {
    if (event.type != SDL_EVENT_KEY_DOWN || event.key.repeat) {
        return false;
    }
    if ((event.key.mod & SDL_KMOD_CTRL) == 0 ||
        (event.key.mod & (SDL_KMOD_ALT | SDL_KMOD_GUI)) != 0) {
        return false;
    }
    ActionResult res;
    switch (event.key.scancode) {
    case SDL_SCANCODE_F7:
        res = ToggleRecord(system, input_subsystem);
        break;
    case SDL_SCANCODE_F5:
        res = TogglePlay(system, input_subsystem);
        break;
    case SDL_SCANCODE_F6:
        res = ResetScript(input_subsystem);
        break;
    default:
        return false;
    }
    if (out_result) {
        *out_result = std::move(res);
    }
    return true;
}

} // namespace YuzuCmd::Tas
