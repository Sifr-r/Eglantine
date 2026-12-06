// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

#include "gpui_ipc/gpui_pipe.h"

namespace GpuiIpc {

enum class CommonCommand {
    Pause,
    Resume,
    Stop,
    Reset,
    SaveState,
    LoadState,
    SetFastForward,
    SetViewport,
    Unknown,
};

enum class WireParseStatus {
    Ok,
    InvalidFrame,
    UnsupportedVersion,
};

struct WireRequest {
    std::uint64_t id{};
    CommonCommand command{CommonCommand::Unknown};
    std::string command_name;
    bool has_slot{};
    std::optional<std::uint64_t> slot;
    std::optional<bool> enabled;
    std::optional<std::int64_t> viewport_x;
    std::optional<std::int64_t> viewport_y;
    std::optional<std::int64_t> viewport_width;
    std::optional<std::int64_t> viewport_height;
};

[[nodiscard]] std::string EscapeJson(std::string_view input);

[[nodiscard]] std::string FormatStateEvent(SessionState state);
[[nodiscard]] std::string FormatReply(std::uint64_t id, SessionState state,
                                      std::string_view error = {});
[[nodiscard]] std::string FormatError(std::string_view message);
[[nodiscard]] std::string FormatEvent(std::string_view event);

[[nodiscard]] WireParseStatus ParseCommonRequest(std::string_view line, WireRequest& out);

} // namespace GpuiIpc
