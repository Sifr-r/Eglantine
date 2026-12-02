// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// SPDX-FileCopyrightText: Copyright 2021 yuzu Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <algorithm>
#include <cmath>
#include <cstring>
#include <sstream>
#include <fmt/ranges.h>

#include "common/fs/file.h"
#include "common/fs/fs_types.h"
#include "common/fs/path_util.h"
#include "common/logging.h"
#include "common/settings.h"
#include "input_common/drivers/tas_input.h"

namespace InputCommon::TasInput {

enum class Tas::TasAxis : u8 {
    StickX,
    StickY,
    SubstickX,
    SubstickY,
    Undefined,
};

// Supported keywords and buttons from a TAS file
constexpr std::array<std::pair<std::string_view, TasButton>, 18> text_to_tas_button = {
    std::pair{"KEY_A", TasButton::BUTTON_A},
    {"KEY_B", TasButton::BUTTON_B},
    {"KEY_X", TasButton::BUTTON_X},
    {"KEY_Y", TasButton::BUTTON_Y},
    {"KEY_LSTICK", TasButton::STICK_L},
    {"KEY_RSTICK", TasButton::STICK_R},
    {"KEY_L", TasButton::TRIGGER_L},
    {"KEY_R", TasButton::TRIGGER_R},
    {"KEY_PLUS", TasButton::BUTTON_PLUS},
    {"KEY_MINUS", TasButton::BUTTON_MINUS},
    {"KEY_DLEFT", TasButton::BUTTON_LEFT},
    {"KEY_DUP", TasButton::BUTTON_UP},
    {"KEY_DRIGHT", TasButton::BUTTON_RIGHT},
    {"KEY_DDOWN", TasButton::BUTTON_DOWN},
    {"KEY_SL", TasButton::BUTTON_SL},
    {"KEY_SR", TasButton::BUTTON_SR},
    // These buttons are disabled to avoid TAS input from activating hotkeys
    // {"KEY_CAPTURE", TasButton::BUTTON_CAPTURE},
    // {"KEY_HOME", TasButton::BUTTON_HOME},
    {"KEY_ZL", TasButton::TRIGGER_ZL},
    {"KEY_ZR", TasButton::TRIGGER_ZR},
};

Tas::Tas(std::string input_engine_) : InputEngine(std::move(input_engine_)) {
    for (size_t player_index = 0; player_index < PLAYER_NUMBER; player_index++) {
        PadIdentifier identifier{
            .guid = Common::UUID{},
            .port = player_index,
            .pad = 0,
        };
        PreSetController(identifier);
    }
    ClearInput();
    if (!Settings::values.tas_enable) {
        needs_reset = true;
        return;
    }
    LoadTasFiles();
}

Tas::~Tas() {
    Stop();
}

void Tas::LoadTasFiles() {
    script_length = 0;
    for (size_t i = 0; i < commands.size(); i++) {
        LoadTasFile(i, 0);
        if (commands[i].size() > script_length) {
            script_length = commands[i].size();
        }
    }
}

void Tas::LoadTasFile(size_t player_index, size_t file_index) {
    if (player_index == 0 && !custom_script_path.empty()) {
        LoadTasFileFromPath(player_index, custom_script_path);
        return;
    }
    const auto path = Common::FS::GetEdenPath(Common::FS::EdenPath::TASDir) /
                      fmt::format("script{}-{}.txt", file_index, player_index + 1);
    LoadTasFileFromPath(player_index, path);
}

bool Tas::LoadTasFileFromPath(size_t player_index, const std::filesystem::path& path) {
    commands[player_index].clear();

    const std::string file = Common::FS::ReadStringFromFile(path, Common::FS::FileType::BinaryFile);
    if (file.empty()) {
        return false;
    }
    std::istringstream command_line(file);
    std::string line;
    int frame_no = 0;
    while (std::getline(command_line, line, '\n')) {
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        const auto first_non_ws = line.find_first_not_of(" \t");
        if (first_non_ws == std::string::npos || line[first_non_ws] == '#') {
            continue;
        }

        std::vector<std::string> seg_list;
        {
            std::istringstream line_stream(line);
            std::string segment;
            while (std::getline(line_stream, segment, ' ')) {
                if (!segment.empty()) {
                    seg_list.push_back(std::move(segment));
                }
            }
        }

        if (seg_list.size() < 4) {
            continue;
        }

        try {
            const auto num_frames = std::stoi(seg_list[0]);
            if (num_frames < 0) {
                LOG_ERROR(Input, "Negative frame number '{}' at command {}", seg_list[0], frame_no);
                continue;
            }
            while (frame_no < num_frames) {
                commands[player_index].emplace_back();
                frame_no++;
            }
        } catch (const std::invalid_argument&) {
            LOG_ERROR(Input, "Invalid argument: '{}' at command {}", seg_list[0], frame_no);
            continue;
        } catch (const std::out_of_range&) {
            LOG_ERROR(Input, "Out of range: '{}' at command {}", seg_list[0], frame_no);
            continue;
        }

        TASCommand command = {
            .buttons = ReadCommandButtons(seg_list[1]),
            .l_axis = ReadCommandAxis(seg_list[2]),
            .r_axis = ReadCommandAxis(seg_list[3]),
        };
        commands[player_index].push_back(command);
        frame_no++;
    }
    if (frame_no > 0) {
        LOG_INFO(Input, "TAS file '{}' loaded ({} frames)", Common::FS::PathToUTF8String(path),
                 frame_no);
    }
    return frame_no > 0;
}

bool Tas::WriteTasFileToPath(const std::filesystem::path& path, const std::vector<TASCommand>& cmds,
                              std::string& error) const {
    if (cmds.empty()) {
        error = "No recorded frames to save";
        return false;
    }
    auto to_i16 = [](float v) {
        return static_cast<int>(std::lround(std::clamp(v, -1.0f, 1.0f) * 32767.0f));
    };

    std::string output_text;
    for (size_t frame = 0; frame < cmds.size(); frame++) {
        const TASCommand& cmd = cmds[frame];
        const int lx = to_i16(cmd.l_axis.x);
        const int ly = to_i16(cmd.l_axis.y);
        const int rx = to_i16(cmd.r_axis.x);
        const int ry = to_i16(cmd.r_axis.y);
        const bool neutral = cmd.buttons == 0 && lx == 0 && ly == 0 && rx == 0 && ry == 0;
        if (!neutral || frame + 1 == cmds.size()) {
            output_text += fmt::format("{} {} {};{} {};{}\n", frame,
                                       WriteCommandButtons(cmd.buttons), lx, ly, rx, ry);
        }
    }

    std::error_code ec;
    if (!path.parent_path().empty()) {
        std::filesystem::create_directories(path.parent_path(), ec);
        if (ec) {
            error = fmt::format("Failed to create directory '{}': {}",
                                Common::FS::PathToUTF8String(path.parent_path()), ec.message());
            return false;
        }
    }

    const auto bytes_written =
        Common::FS::WriteStringToFile(path, Common::FS::FileType::TextFile, output_text);
    if (bytes_written == output_text.size()) {
        LOG_INFO(Input, "TAS file written to '{}' ({} frames)", Common::FS::PathToUTF8String(path),
                 cmds.size());
        return true;
    }

    error = fmt::format("Writing TAS file '{}' failed ({} / {} bytes written)",
                        Common::FS::PathToUTF8String(path), bytes_written, output_text.size());
    LOG_ERROR(Input, "{}", error);
    return false;
}

void Tas::WriteTasFile(std::u8string_view file_name) {
    const auto tas_file_name = Common::FS::GetEdenPath(Common::FS::EdenPath::TASDir) / file_name;
    std::string error;
    void(WriteTasFileToPath(tas_file_name, record_commands, error));
}

void Tas::RecordInput(u64 buttons, TasAnalog left_axis, TasAnalog right_axis) {
    std::scoped_lock lock{tas_mutex};
    last_input = {
        .buttons = buttons,
        .l_axis = left_axis,
        .r_axis = right_axis,
    };
}

std::tuple<TasState, size_t, std::array<size_t, PLAYER_NUMBER>> Tas::GetStatus() const {
    std::scoped_lock lock{tas_mutex};
    TasState state;
    std::array<size_t, PLAYER_NUMBER> lengths{0};
    if (is_recording) {
        lengths[0] = record_commands.size();
        return {TasState::Recording, record_commands.size(), lengths};
    }

    if (is_running) {
        state = TasState::Running;
    } else {
        state = TasState::Stopped;
    }

    for (size_t i = 0; i < PLAYER_NUMBER; i++) {
        lengths[i] = commands[i].size();
    }

    return {state, current_command, lengths};
}

void Tas::UpdateThread(bool mirror_p1_to_handheld) {
    std::unique_lock lock{tas_mutex};
    if (!Settings::values.tas_enable) {
        if (is_running || needs_clear) {
            is_running = false;
            running_active.store(false, std::memory_order_release);
            const bool do_clear = needs_clear;
            needs_clear = false;
            lock.unlock();
            if (do_clear) {
                ClearInput();
            }
        }
        return;
    }

    if (is_recording) {
        record_commands.push_back(last_input);
    }
    if (needs_reset) {
        current_command = 0;
        needs_reset = false;
        LoadTasFiles();
        LOG_DEBUG(Input, "tas_reset done");
    }

    if (!is_running) {
        const bool do_clear = needs_clear;
        needs_clear = false;
        lock.unlock();
        if (do_clear) {
            ClearInput();
        }
        return;
    }
    if (current_command < script_length) {
        LOG_DEBUG(Input, "Playing TAS {}/{}", current_command, script_length);
        const size_t frame = current_command++;
        std::array<TASCommand, PLAYER_NUMBER> frame_commands{};
        std::array<bool, PLAYER_NUMBER> active_ports{};
        for (size_t player_index = 0; player_index < commands.size(); player_index++) {
            if (!commands[player_index].empty()) {
                active_ports[player_index] = true;
                if (frame < commands[player_index].size()) {
                    frame_commands[player_index] = commands[player_index][frame];
                }
            }
        }
        if (mirror_p1_to_handheld && commands[8].empty() && !commands[0].empty()) {
            frame_commands[8] = frame_commands[0];
            active_ports[8] = true;
        }
        needs_clear = true;
        lock.unlock();

        for (size_t player_index = 0; player_index < frame_commands.size(); player_index++) {
            if (!active_ports[player_index]) {
                continue;
            }
            const TASCommand& command = frame_commands[player_index];
            PadIdentifier identifier{
                .guid = Common::UUID{},
                .port = player_index,
                .pad = 0,
            };
            for (std::size_t i = 0; i < sizeof(command.buttons) * 8; ++i) {
                const bool button_status = (command.buttons & (1LLU << i)) != 0;
                const int button = static_cast<int>(i);
                SetButton(identifier, button, button_status);
            }
            SetTasAxis(identifier, TasAxis::StickX, command.l_axis.x);
            SetTasAxis(identifier, TasAxis::StickY, command.l_axis.y);
            SetTasAxis(identifier, TasAxis::SubstickX, command.r_axis.x);
            SetTasAxis(identifier, TasAxis::SubstickY, command.r_axis.y);
        }
    } else {
        if (Settings::values.tas_loop.GetValue() && script_length > 0) {
            current_command = 0;
            lock.unlock();
        } else {
            is_running = false;
            running_active.store(false, std::memory_order_release);
            current_command = 0;
            needs_clear = false;
            lock.unlock();
            ClearInput();
        }
    }
}

void Tas::ClearInput() {
    ResetButtonState();
    ResetAnalogState();
}

TasAnalog Tas::ReadCommandAxis(const std::string& line) const {
    std::vector<std::string> seg_list;
    {
        std::istringstream line_stream(line);
        std::string segment;
        while (std::getline(line_stream, segment, ';')) {
            seg_list.push_back(std::move(segment));
        }
    }

    if (seg_list.size() < 2) {
        LOG_ERROR(Input, "Invalid axis data: '{}'", line);
        return {};
    }

    try {
        const float x = std::stof(seg_list.at(0)) / 32767.0f;
        const float y = std::stof(seg_list.at(1)) / 32767.0f;
        return {x, y};
    } catch (const std::invalid_argument&) {
        LOG_ERROR(Input, "Invalid argument: '{}'", line);
    } catch (const std::out_of_range&) {
        LOG_ERROR(Input, "Out of range: '{}'", line);
    }
    return {};
}

u64 Tas::ReadCommandButtons(const std::string& line) const {
    std::istringstream button_text(line);
    std::string button_line;
    u64 buttons = 0;
    while (std::getline(button_text, button_line, ';')) {
        for (const auto& [text, tas_button] : text_to_tas_button) {
            if (text == button_line) {
                buttons |= static_cast<u64>(tas_button);
                break;
            }
        }
    }
    return buttons;
}

std::string Tas::WriteCommandButtons(u64 buttons) const {
    std::string returns;
    for (const auto& [text_button, tas_button] : text_to_tas_button) {
        if ((buttons & static_cast<u64>(tas_button)) != 0) {
            if (!returns.empty()) {
                returns.push_back(';');
            }
            returns += text_button;
        }
    }
    return returns.empty() ? "NONE" : returns;
}

std::string Tas::WriteCommandAxis(TasAnalog analog) const {
    const auto ix = static_cast<int>(std::lround(std::clamp(analog.x, -1.0f, 1.0f) * 32767.0f));
    const auto iy = static_cast<int>(std::lround(std::clamp(analog.y, -1.0f, 1.0f) * 32767.0f));
    return fmt::format("{};{}", ix, iy);
}

void Tas::SetTasAxis(const PadIdentifier& identifier, TasAxis axis, f32 value) {
    SetAxis(identifier, static_cast<int>(axis), value);
}

bool Tas::IsRecording() const noexcept {
    return recording_active.load(std::memory_order_acquire);
}

bool Tas::IsRunning() const noexcept {
    return running_active.load(std::memory_order_acquire);
}

void Tas::SetCustomScriptPath(std::filesystem::path path) {
    std::scoped_lock lock{tas_mutex};
    custom_script_path = std::move(path);
    needs_reset = true;
}

void Tas::ClearCustomScriptPath() {
    std::scoped_lock lock{tas_mutex};
    custom_script_path.clear();
    needs_reset = true;
}

std::filesystem::path Tas::GetActiveScriptPath() const {
    std::scoped_lock lock{tas_mutex};
    if (!custom_script_path.empty()) {
        return custom_script_path;
    }
    return Common::FS::GetEdenPath(Common::FS::EdenPath::TASDir) / "script0-1.txt";
}

void Tas::SetRecordOutputPath(std::filesystem::path path) {
    std::scoped_lock lock{tas_mutex};
    record_output_path = std::move(path);
}

std::filesystem::path Tas::GetRecordOutputPath() const {
    std::scoped_lock lock{tas_mutex};
    if (!record_output_path.empty()) {
        return record_output_path;
    }
    return Common::FS::GetEdenPath(Common::FS::EdenPath::TASDir) / "record.txt";
}

bool Tas::StartRecording() {
    std::scoped_lock lock{tas_mutex};
    Settings::values.tas_enable.SetValue(true);
    if (is_running) {
        is_running = false;
        running_active.store(false, std::memory_order_release);
        needs_clear = true;
    }
    record_commands.clear();
    last_input = {};
    is_recording = true;
    recording_active.store(true, std::memory_order_release);
    return true;
}

TasSaveResult Tas::StopAndSaveRecording(bool also_update_p1_script) {
    std::scoped_lock lock{tas_mutex};
    is_recording = false;
    recording_active.store(false, std::memory_order_release);
    if (record_commands.empty()) {
        return TasSaveResult{
            .ok = false,
            .path = {},
            .frames = 0,
            .error = "No frames were recorded",
        };
    }

    const std::filesystem::path target_path =
        !record_output_path.empty()
            ? record_output_path
            : (Common::FS::GetEdenPath(Common::FS::EdenPath::TASDir) / "record.txt");

    std::string error;
    if (!WriteTasFileToPath(target_path, record_commands, error)) {
        return TasSaveResult{
            .ok = false,
            .path = target_path,
            .frames = 0,
            .error = std::move(error),
        };
    }

    const size_t frames = record_commands.size();
    if (also_update_p1_script) {
        if (custom_script_path.empty() && record_output_path.empty()) {
            const auto p1_path =
                Common::FS::GetEdenPath(Common::FS::EdenPath::TASDir) / "script0-1.txt";
            if (p1_path != target_path) {
                std::string p1_err;
                void(WriteTasFileToPath(p1_path, record_commands, p1_err));
            }
        } else {
            custom_script_path = target_path;
        }
    }

    current_command = 0;
    needs_reset = false;
    LoadTasFiles();
    record_commands.clear();

    return TasSaveResult{
        .ok = true,
        .path = target_path,
        .frames = frames,
        .error = {},
    };
}

bool Tas::StartPlayback(bool from_beginning) {
    std::scoped_lock lock{tas_mutex};
    if (is_recording) {
        return false;
    }
    Settings::values.tas_enable.SetValue(true);
    if (needs_reset || script_length == 0) {
        current_command = 0;
        needs_reset = false;
        LoadTasFiles();
    } else if (from_beginning) {
        current_command = 0;
    }
    is_running = script_length > 0;
    running_active.store(is_running, std::memory_order_release);
    return is_running;
}

void Tas::StartStop() {
    if (!Settings::values.tas_enable) {
        return;
    }
    std::scoped_lock lock{tas_mutex};
    if (!is_running) {
        if (needs_reset || script_length == 0) {
            current_command = 0;
            needs_reset = false;
            LoadTasFiles();
        }
        is_running = script_length > 0;
    } else {
        is_running = false;
        needs_clear = true;
    }
    running_active.store(is_running, std::memory_order_release);
}

void Tas::Stop() {
    std::scoped_lock lock{tas_mutex};
    is_running = false;
    running_active.store(false, std::memory_order_release);
    needs_clear = true;
}

void Tas::Reset() {
    if (!Settings::values.tas_enable) {
        return;
    }
    std::scoped_lock lock{tas_mutex};
    current_command = 0;
    needs_reset = false;
    LoadTasFiles();
}

bool Tas::Record() {
    if (!Settings::values.tas_enable) {
        return false;
    }
    std::scoped_lock lock{tas_mutex};
    is_recording = !is_recording;
    recording_active.store(is_recording, std::memory_order_release);
    if (is_recording) {
        if (is_running) {
            is_running = false;
            running_active.store(false, std::memory_order_release);
            needs_clear = true;
        }
        record_commands.clear();
        last_input = {};
    }
    return is_recording;
}

void Tas::SaveRecording(bool overwrite_file) {
    std::scoped_lock lock{tas_mutex};
    if (is_recording || record_commands.empty()) {
        return;
    }
    WriteTasFile(u8"record.txt");
    if (overwrite_file) {
        WriteTasFile(u8"script0-1.txt");
    }
    needs_reset = true;
    record_commands.clear();
}

} // namespace InputCommon::TasInput
