// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace EglantineDolphin {

enum class SessionState { Starting, Running, Paused, Stopping, Stopped };

enum class Command {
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

struct Request {
    std::uint64_t id{};
    Command command{Command::Unknown};
    std::uint32_t slot{1};
    bool enabled{};
    int viewport_x{};
    int viewport_y{};
    int viewport_width{};
    int viewport_height{};
};

class GpuiSession {
public:
    static std::unique_ptr<GpuiSession> Open();
    ~GpuiSession();

    GpuiSession(const GpuiSession&) = delete;
    GpuiSession& operator=(const GpuiSession&) = delete;

    bool Poll(std::vector<Request>& requests);
    void SetState(SessionState state);
    [[nodiscard]] SessionState GetState() const { return m_state; }
    void Reply(std::uint64_t id, std::string_view error = {});
    void Error(std::string_view message);
    void SendEvent(std::string_view event);

private:
    struct Pipes;
    explicit GpuiSession(std::unique_ptr<Pipes> pipes);
    void Write(std::string_view message);
    void ParseLine(std::string_view line, std::vector<Request>& requests);

    std::unique_ptr<Pipes> m_pipes;
    std::string m_pending;
    SessionState m_state{SessionState::Starting};
    bool m_connected{true};
};

} // namespace EglantineDolphin
