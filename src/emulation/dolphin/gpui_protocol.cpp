// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include "gpui_protocol.h"

#include <algorithm>
#include <utility>

#include "gpui_ipc/gpui_wire.h"

namespace EglantineDolphin {

std::unique_ptr<GpuiSession> GpuiSession::Open() {
    auto pipes = std::make_unique<GpuiIpc::PipeTransport>();
    if (!pipes->Open()) {
        return nullptr;
    }
    auto session = std::unique_ptr<GpuiSession>{new GpuiSession(std::move(pipes))};
    session->SendEvent("ready");
    return session;
}

GpuiSession::GpuiSession(std::unique_ptr<GpuiIpc::PipeTransport> pipes)
    : m_pipes{std::move(pipes)} {}
GpuiSession::~GpuiSession() = default;

bool GpuiSession::Poll(std::vector<Request>& requests) {
    requests.clear();
    if (!m_connected) {
        return false;
    }
    switch (m_pipes->PollLines(
        [this, &requests](std::string_view line) { ParseLine(line, requests); })) {
    case GpuiIpc::PollStatus::Ok:
        return true;
    case GpuiIpc::PollStatus::FrameTooLarge:
        Error("GPUI request frame exceeded size limit");
        m_connected = false;
        return false;
    case GpuiIpc::PollStatus::Closed:
        m_connected = false;
        return false;
    }
    return false;
}

void GpuiSession::ParseLine(std::string_view line, std::vector<Request>& requests) {
    GpuiIpc::WireRequest wire{};
    switch (GpuiIpc::ParseCommonRequest(line, wire)) {
    case GpuiIpc::WireParseStatus::InvalidFrame:
        Error("Invalid GPUI request frame");
        return;
    case GpuiIpc::WireParseStatus::UnsupportedVersion:
        Reply(wire.id, "Unsupported GPUI protocol version");
        return;
    case GpuiIpc::WireParseStatus::Ok:
        break;
    }

    Request req{};
    req.id = wire.id;
    switch (wire.command) {
    case GpuiIpc::CommonCommand::Pause:
        req.command = Command::Pause;
        break;
    case GpuiIpc::CommonCommand::Resume:
        req.command = Command::Resume;
        break;
    case GpuiIpc::CommonCommand::Stop:
        req.command = Command::Stop;
        break;
    case GpuiIpc::CommonCommand::Reset:
        req.command = Command::Reset;
        break;
    case GpuiIpc::CommonCommand::SaveState:
        req.command = Command::SaveState;
        req.slot = static_cast<std::uint32_t>(
            std::clamp<std::uint64_t>(wire.slot.value_or(1), 1, 10));
        break;
    case GpuiIpc::CommonCommand::LoadState:
        req.command = Command::LoadState;
        req.slot = static_cast<std::uint32_t>(
            std::clamp<std::uint64_t>(wire.slot.value_or(1), 1, 10));
        break;
    case GpuiIpc::CommonCommand::SetFastForward:
        req.command = Command::SetFastForward;
        req.enabled = wire.enabled.value_or(false);
        break;
    case GpuiIpc::CommonCommand::SetViewport:
        if (!wire.viewport_x || !wire.viewport_y || !wire.viewport_width || !wire.viewport_height) {
            Reply(wire.id, "Invalid viewport rectangle");
            return;
        }
        if (*wire.viewport_x < -16384 || *wire.viewport_x > 16384 || *wire.viewport_y < -16384 ||
            *wire.viewport_y > 16384 || *wire.viewport_width <= 0 || *wire.viewport_height <= 0 ||
            *wire.viewport_width > 16384 || *wire.viewport_height > 16384) {
            Reply(wire.id, "Invalid viewport rectangle");
            return;
        }
        req.command = Command::SetViewport;
        req.viewport_x = static_cast<int>(*wire.viewport_x);
        req.viewport_y = static_cast<int>(*wire.viewport_y);
        req.viewport_width = static_cast<int>(*wire.viewport_width);
        req.viewport_height = static_cast<int>(*wire.viewport_height);
        break;
    case GpuiIpc::CommonCommand::Unknown:
        req.command = Command::Unknown;
        break;
    }
    requests.push_back(req);
}

void GpuiSession::SetState(SessionState state) {
    if (m_state == state) {
        return;
    }
    m_state = state;
    Write(GpuiIpc::FormatStateEvent(state));
}

void GpuiSession::Reply(std::uint64_t id, std::string_view error) {
    Write(GpuiIpc::FormatReply(id, m_state, error));
}

void GpuiSession::Error(std::string_view message) {
    Write(GpuiIpc::FormatError(message));
}

void GpuiSession::SendEvent(std::string_view event) {
    Write(GpuiIpc::FormatEvent(event));
}

void GpuiSession::Write(std::string_view message) {
    if (m_connected && !m_pipes->Write(message)) {
        m_connected = false;
    }
}

} // namespace EglantineDolphin
