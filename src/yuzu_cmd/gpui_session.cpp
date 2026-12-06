// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include "yuzu_cmd/gpui_session.h"

#include <algorithm>
#include <utility>

#include <fmt/format.h>
#include <nlohmann/json.hpp>

#include "gpui_ipc/gpui_wire.h"

namespace Gpui {
namespace {

using Json = nlohmann::json;
using GpuiIpc::ProtocolVersion;

} // namespace

std::unique_ptr<Session> Session::Open() {
    auto pipes = std::make_unique<GpuiIpc::PipeTransport>();
    if (!pipes->Open()) {
        return {};
    }
    auto session = std::unique_ptr<Session>{new Session(std::move(pipes))};
    session->SendEvent("ready");
    return session;
}

Session::Session(std::unique_ptr<GpuiIpc::PipeTransport> pipes_) : pipes(std::move(pipes_)) {}
Session::~Session() = default;

bool Session::Poll(std::vector<Request>& requests) {
    if (!connected) {
        return false;
    }
    switch (pipes->PollLines([this, &requests](std::string_view line) { Parse(line, requests); })) {
    case GpuiIpc::PollStatus::Ok:
        return connected;
    case GpuiIpc::PollStatus::FrameTooLarge:
        Error("Session request exceeds the size limit");
        connected = false;
        return false;
    case GpuiIpc::PollStatus::Closed:
        connected = false;
        return false;
    }
    return false;
}

void Session::Parse(std::string_view line, std::vector<Request>& requests) {
    GpuiIpc::WireRequest wire{};
    switch (GpuiIpc::ParseCommonRequest(line, wire)) {
    case GpuiIpc::WireParseStatus::InvalidFrame:
        Error("Invalid session request");
        return;
    case GpuiIpc::WireParseStatus::UnsupportedVersion:
        Reply(wire.id, "Invalid or unsupported session request");
        return;
    case GpuiIpc::WireParseStatus::Ok:
        break;
    }

    const auto id = wire.id;
    switch (wire.command) {
    case GpuiIpc::CommonCommand::Pause:
        requests.push_back({.id = id, .command = Command::Pause});
        return;
    case GpuiIpc::CommonCommand::Resume:
        requests.push_back({.id = id, .command = Command::Resume});
        return;
    case GpuiIpc::CommonCommand::Stop:
        requests.push_back({.id = id, .command = Command::Stop});
        return;
    case GpuiIpc::CommonCommand::Reset:
        requests.push_back({.id = id, .command = Command::Reset});
        return;
    case GpuiIpc::CommonCommand::SaveState:
    case GpuiIpc::CommonCommand::LoadState: {
        std::uint8_t slot = 1;
        if (wire.has_slot) {
            if (!wire.slot) {
                Reply(id, "Invalid save state slot");
                return;
            }
            if (*wire.slot < 1 || *wire.slot > 9) {
                Reply(id, "Save state slot must be between 1 and 9");
                return;
            }
            slot = static_cast<std::uint8_t>(*wire.slot);
        }
        requests.push_back({
            .id = id,
            .command = wire.command == GpuiIpc::CommonCommand::SaveState ? Command::SaveState
                                                                       : Command::LoadState,
            .slot = slot,
        });
        return;
    }
    case GpuiIpc::CommonCommand::SetFastForward:
        if (!wire.enabled) {
            Reply(id, "Missing boolean 'enabled' field");
            return;
        }
        requests.push_back({
            .id = id,
            .command = Command::SetFastForward,
            .enabled = *wire.enabled,
        });
        return;
    case GpuiIpc::CommonCommand::SetViewport:
        if (!wire.viewport_x || !wire.viewport_y || !wire.viewport_width || !wire.viewport_height) {
            Reply(id, "Invalid viewport rectangle");
            return;
        }
        if (*wire.viewport_x < -16384 || *wire.viewport_x > 16384 || *wire.viewport_y < -16384 ||
            *wire.viewport_y > 16384 || *wire.viewport_width <= 0 || *wire.viewport_height <= 0 ||
            *wire.viewport_width > 16384 || *wire.viewport_height > 16384) {
            Reply(id, "Invalid viewport rectangle");
            return;
        }
        requests.push_back({
            .id = id,
            .command = Command::SetViewport,
            .viewport_x = static_cast<int>(*wire.viewport_x),
            .viewport_y = static_cast<int>(*wire.viewport_y),
            .viewport_width = static_cast<int>(*wire.viewport_width),
            .viewport_height = static_cast<int>(*wire.viewport_height),
        });
        return;
    case GpuiIpc::CommonCommand::Unknown:
        break;
    }

    const auto message = Json::parse(line, nullptr, false);
    if (!message.is_object() || !message.contains("command") || !message["command"].is_string()) {
        Reply(id, "Invalid or unsupported session request");
        return;
    }
    const auto& command = message["command"].get_ref<const std::string&>();
    if (command == "rewind_step") {
        requests.push_back({.id = id, .command = Command::RewindStep});
    } else if (command == "set_video_options") {
        bool color_correction = false;
        bool interframe_blending = false;
        if (message.contains("color_correction")) {
            if (!message["color_correction"].is_boolean()) {
                Reply(id, "Invalid boolean 'color_correction' field");
                return;
            }
            color_correction = message["color_correction"].get<bool>();
        }
        if (message.contains("interframe_blending")) {
            if (!message["interframe_blending"].is_boolean()) {
                Reply(id, "Invalid boolean 'interframe_blending' field");
                return;
            }
            interframe_blending = message["interframe_blending"].get<bool>();
        }
        requests.push_back({
            .id = id,
            .command = Command::SetVideoOptions,
            .color_correction = color_correction,
            .interframe_blending = interframe_blending,
        });
    } else if (command == "set_cheats") {
        if (!message.contains("codes") || !message["codes"].is_array()) {
            Reply(id, "Missing 'codes' array");
            return;
        }
        std::vector<std::string> codes;
        for (const auto& item : message["codes"]) {
            if (!item.is_string()) {
                Reply(id, "Cheat entries must be strings");
                return;
            }
            codes.push_back(item.get<std::string>());
        }
        requests.push_back({
            .id = id,
            .command = Command::SetCheats,
            .codes = std::move(codes),
        });
    } else if (command == "swkbd_submit" || command == "swkbd_edit") {
        if (!message.contains("request_id") || !message["request_id"].is_number_unsigned() ||
            !message.contains("text") || !message["text"].is_string()) {
            Reply(id, "Invalid software keyboard submit payload");
            return;
        }
        bool confirmed = false;
        if (message.contains("confirmed")) {
            if (!message["confirmed"].is_boolean()) {
                Reply(id, "Invalid boolean 'confirmed' field");
                return;
            }
            confirmed = message["confirmed"].get<bool>();
        }
        requests.push_back({
            .id = id,
            .command = Command::SwkbdSubmit,
            .swkbd_request_id = message["request_id"].get<std::uint64_t>(),
            .swkbd_text = message["text"].get<std::string>(),
            .swkbd_confirmed = confirmed,
            .swkbd_edit = command == "swkbd_edit",
        });
    } else if (command == "swkbd_cancel") {
        if (!message.contains("request_id") || !message["request_id"].is_number_unsigned()) {
            Reply(id, "Invalid software keyboard cancel payload");
            return;
        }
        requests.push_back({
            .id = id,
            .command = Command::SwkbdCancel,
            .swkbd_request_id = message["request_id"].get<std::uint64_t>(),
        });
    } else if (command == "tas_record_toggle") {
        requests.push_back({.id = id, .command = Command::TasRecordToggle});
    } else if (command == "tas_play_toggle") {
        requests.push_back({.id = id, .command = Command::TasPlayToggle});
    } else if (command == "tas_reset") {
        requests.push_back({.id = id, .command = Command::TasReset});
    } else {
        Reply(id, "Unknown session command");
    }
}

void Session::SetState(SessionState next) {
    if (state != next) {
        state = next;
        Write(GpuiIpc::FormatStateEvent(state));
    }
}

SessionState Session::GetState() const {
    return state;
}

void Session::Reply(std::uint64_t id, std::string_view error) {
    Write(GpuiIpc::FormatReply(id, state, error));
}

void Session::Error(std::string_view message) {
    Write(GpuiIpc::FormatError(message));
}

void Session::SendEvent(std::string_view event) {
    Write(GpuiIpc::FormatEvent(event));
}

void Session::Game(std::string_view path, std::string_view title, std::string_view format,
                   std::optional<std::uint64_t> program_id, std::string_view icon_hex,
                   std::string_view system, const GameInfo& info) {
    Json game{{"version", ProtocolVersion}, {"event", "game"}, {"path", path},
              {"title", title},             {"format", format}};
    if (program_id) {
        game["program_id"] = fmt::format("{:016x}", *program_id);
    }
    if (!icon_hex.empty()) {
        game["icon_hex"] = icon_hex;
    }
    if (!system.empty()) {
        game["system"] = system;
    }
    if (!info.publisher.empty()) {
        game["publisher"] = info.publisher;
    }
    if (!info.version.empty()) {
        game["game_version"] = info.version;
    }
    if (!info.region.empty()) {
        game["region"] = info.region;
    }
    if (!info.product_code.empty()) {
        game["product_code"] = info.product_code;
    }
    if (!info.internal_title.empty()) {
        game["internal_title"] = info.internal_title;
    }
    if (!info.hardware.empty()) {
        game["hardware"] = info.hardware;
    }
    if (info.file_size > 0) {
        game["file_size"] = info.file_size;
    }
    if (!info.languages.empty()) {
        game["languages"] = info.languages;
    }
    Write(game.dump(-1, ' ', false, Json::error_handler_t::replace));
}

void Session::LibraryDone(std::size_t scan_errors) {
    Write(Json{{"version", ProtocolVersion}, {"event", "library_done"}, {"scan_errors", scan_errors}}
              .dump());
}

void Session::ShowSoftwareKeyboard(const SwkbdShowParams& params) {
    Json message{
        {"version", ProtocolVersion},
        {"event", "swkbd_show"},
        {"request_id", params.request_id},
        {"header_text", params.header_text},
        {"sub_text", params.sub_text},
        {"guide_text", params.guide_text},
        {"ok_text", params.ok_text},
        {"initial_text", params.initial_text},
        {"min_length", params.min_length},
        {"max_length", params.max_length},
        {"password", params.password},
        {"multiline", params.multiline},
        {"disable_cancel", params.disable_cancel},
        {"inline_mode", params.inline_mode},
    };
    Write(message.dump(-1, ' ', false, Json::error_handler_t::replace));
}

void Session::ShowSoftwareKeyboardTextCheck(std::uint64_t request_id, SwkbdTextCheckKind kind,
                                            std::string_view message) {
    Json payload{
        {"version", ProtocolVersion},
        {"event", "swkbd_text_check"},
        {"request_id", request_id},
        {"result", kind == SwkbdTextCheckKind::Confirm ? "confirm" : "failure"},
        {"message", message},
    };
    Write(payload.dump(-1, ' ', false, Json::error_handler_t::replace));
}

void Session::CloseSoftwareKeyboard(std::uint64_t request_id) {
    Write(Json{{"version", ProtocolVersion}, {"event", "swkbd_close"}, {"request_id", request_id}}
              .dump());
}

void Session::ControllerState(std::optional<std::string_view> name,
                              std::optional<std::string_view> ble_handoff) {
    Json payload{{"version", ProtocolVersion}, {"event", "controller"}};
    if (name) {
        payload["name"] = *name;
    } else {
        payload["name"] = nullptr;
    }
    if (ble_handoff) {
        payload["ble_handoff"] = *ble_handoff;
    } else {
        payload["ble_handoff"] = nullptr;
    }
    Write(payload.dump(-1, ' ', false, Json::error_handler_t::replace));
}

void Session::ControllerInput(std::uint32_t buttons, float left_x, float left_y) {
    Json payload{
        {"version", ProtocolVersion},
        {"event", "controller_input"},
        {"buttons", buttons},
        {"left_x", left_x},
        {"left_y", left_y},
    };
    Write(payload.dump());
}

void Session::TasStatus(std::string_view tas_state, std::uint64_t frame, std::uint64_t total_frames,
                        std::optional<std::string_view> last_saved) {
    Json payload{
        {"version", ProtocolVersion},
        {"event", "tas_status"},
        {"state", tas_state},
        {"frame", frame},
        {"total_frames", total_frames},
    };
    if (last_saved) {
        payload["last_saved"] = *last_saved;
    }
    Write(payload.dump(-1, ' ', false, Json::error_handler_t::replace));
}

bool Session::IsConnected() const {
    return connected;
}

void Session::Write(std::string message) {
    if (connected) {
        if (message.empty() || message.back() != '\n') {
            message.push_back('\n');
        }
        connected = pipes->Write(message);
    }
}

} // namespace Gpui
