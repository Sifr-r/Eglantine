// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <cstddef>
#include <functional>
#include <memory>
#include <string>
#include <string_view>

namespace GpuiIpc {

inline constexpr unsigned ProtocolVersion = 1;
inline constexpr std::size_t MaxLine = 4096;

enum class SessionState { Starting, Running, Paused, Stopping, Stopped };

[[nodiscard]] constexpr std::string_view StateName(SessionState state) noexcept {
    switch (state) {
    case SessionState::Starting:
        return "starting";
    case SessionState::Running:
        return "running";
    case SessionState::Paused:
        return "paused";
    case SessionState::Stopping:
        return "stopping";
    case SessionState::Stopped:
        return "stopped";
    }
    return "stopped";
}

enum class PollStatus {
    Ok,
    Closed,
    FrameTooLarge,
};

// Owns the private inherited stdin/stdout protocol pipes and frames newline-delimited messages.
class PipeTransport {
public:
    PipeTransport();
    ~PipeTransport();

    PipeTransport(const PipeTransport&) = delete;
    PipeTransport& operator=(const PipeTransport&) = delete;

    [[nodiscard]] bool Open();
    [[nodiscard]] PollStatus PollLines(const std::function<void(std::string_view)>& on_line);
    [[nodiscard]] bool Write(std::string_view message) const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
    std::string pending_;
};

} // namespace GpuiIpc
