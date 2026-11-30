// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include "gpui_protocol.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <optional>
#include <utility>

#ifdef _WIN32
#include <io.h>
#include <windows.h>
#else
#include <signal.h>
#include <sys/poll.h>
#include <unistd.h>
#endif

namespace EglantineDolphin {
namespace {

constexpr unsigned ProtocolVersion = 1;
constexpr std::size_t MaxLine = 4096;

std::string_view StateName(SessionState state) {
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

std::string EscapeJson(std::string_view input) {
    std::string out;
    out.reserve(input.size() + 8);
    for (unsigned char ch : input) {
        switch (ch) {
        case '"':
            out += "\\\"";
            break;
        case '\\':
            out += "\\\\";
            break;
        case '\b':
            out += "\\b";
            break;
        case '\f':
            out += "\\f";
            break;
        case '\n':
            out += "\\n";
            break;
        case '\r':
            out += "\\r";
            break;
        case '\t':
            out += "\\t";
            break;
        default:
            if (ch < 0x20) {
                char buf[7];
                std::snprintf(buf, sizeof(buf), "\\u%04x", ch);
                out += buf;
            } else {
                out.push_back(static_cast<char>(ch));
            }
            break;
        }
    }
    return out;
}

const char* SkipWs(const char* p, const char* end) {
    while (p < end && (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n')) {
        ++p;
    }
    return p;
}

bool FindJsonField(std::string_view json, std::string_view key, const char*& val_start) {
    std::string needle = "\"";
    needle += key;
    needle += "\"";
    std::size_t pos = 0;
    while ((pos = json.find(needle, pos)) != std::string_view::npos) {
        const char* after = SkipWs(json.data() + pos + needle.size(), json.data() + json.size());
        if (after < json.data() + json.size() && *after == ':') {
            val_start = SkipWs(after + 1, json.data() + json.size());
            return true;
        }
        pos += needle.size();
    }
    return false;
}

std::optional<std::string> ParseStringField(std::string_view json, std::string_view key) {
    const char* p = nullptr;
    if (!FindJsonField(json, key, p)) {
        return std::nullopt;
    }
    const char* end = json.data() + json.size();
    if (p >= end || *p != '"') {
        return std::nullopt;
    }
    ++p;
    std::string out;
    while (p < end && *p != '"') {
        if (*p == '\\' && p + 1 < end) {
            ++p;
            out.push_back(*p);
        } else {
            out.push_back(*p);
        }
        ++p;
    }
    if (p >= end || *p != '"') {
        return std::nullopt;
    }
    return out;
}

std::optional<std::int64_t> ParseIntField(std::string_view json, std::string_view key) {
    const char* p = nullptr;
    if (!FindJsonField(json, key, p)) {
        return std::nullopt;
    }
    const char* end = json.data() + json.size();
    if (p >= end) {
        return std::nullopt;
    }
    char* parse_end = nullptr;
    const long long val = std::strtoll(p, &parse_end, 10);
    if (parse_end == p || parse_end > end) {
        return std::nullopt;
    }
    return static_cast<std::int64_t>(val);
}

std::optional<bool> ParseBoolField(std::string_view json, std::string_view key) {
    const char* p = nullptr;
    if (!FindJsonField(json, key, p)) {
        return std::nullopt;
    }
    const std::size_t rem = static_cast<std::size_t>((json.data() + json.size()) - p);
    if (rem >= 4 && std::string_view(p, 4) == "true") {
        return true;
    }
    if (rem >= 5 && std::string_view(p, 5) == "false") {
        return false;
    }
    return std::nullopt;
}

} // namespace

struct GpuiSession::Pipes {
#ifdef _WIN32
    HANDLE input{};
    HANDLE output{};

    ~Pipes() {
        if (output) {
            CloseHandle(output);
        }
    }

    bool Open() {
        input = GetStdHandle(STD_INPUT_HANDLE);
        const HANDLE stdout_handle = GetStdHandle(STD_OUTPUT_HANDLE);
        const HANDLE stderr_handle = GetStdHandle(STD_ERROR_HANDLE);
        const HANDLE process = GetCurrentProcess();
        if (GetFileType(input) != FILE_TYPE_PIPE || GetFileType(stdout_handle) != FILE_TYPE_PIPE ||
            !DuplicateHandle(process, stdout_handle, process, &output, 0, FALSE,
                             DUPLICATE_SAME_ACCESS)) {
            return false;
        }
        return SetStdHandle(STD_OUTPUT_HANDLE, stderr_handle) &&
               _dup2(_fileno(stderr), _fileno(stdout)) == 0;
    }

    bool Read(std::array<char, MaxLine>& buffer, std::size_t& size) const {
        DWORD available{};
        if (!PeekNamedPipe(input, nullptr, 0, nullptr, &available, nullptr)) {
            return false;
        }
        if (available == 0) {
            return true;
        }
        DWORD received{};
        if (!ReadFile(input, buffer.data(), std::min(available, static_cast<DWORD>(buffer.size())),
                      &received, nullptr)) {
            return false;
        }
        size = received;
        return received != 0;
    }

    bool Write(std::string_view message) const {
        DWORD written{};
        return WriteFile(output, message.data(), static_cast<DWORD>(message.size()), &written,
                         nullptr) &&
               written == message.size();
    }
#else
    int output{-1};

    ~Pipes() {
        if (output >= 0) {
            close(output);
        }
    }

    bool Open() {
        if (isatty(STDIN_FILENO) || isatty(STDOUT_FILENO)) {
            return false;
        }
        output = dup(STDOUT_FILENO);
        if (output < 0 || dup2(STDERR_FILENO, STDOUT_FILENO) < 0) {
            return false;
        }
        return signal(SIGPIPE, SIG_IGN) != SIG_ERR;
    }

    bool Read(std::array<char, MaxLine>& buffer, std::size_t& size) const {
        pollfd input{STDIN_FILENO, POLLIN, 0};
        const int ready = poll(&input, 1, 0);
        if (ready == 0 || (ready < 0 && errno == EINTR)) {
            return true;
        }
        if (ready < 0 || !(input.revents & (POLLIN | POLLHUP))) {
            return false;
        }
        const auto received = read(STDIN_FILENO, buffer.data(), buffer.size());
        if (received < 0 && errno == EINTR) {
            return true;
        }
        if (received <= 0) {
            return false;
        }
        size = static_cast<std::size_t>(received);
        return true;
    }

    bool Write(std::string_view message) const {
        while (!message.empty()) {
            const auto written = write(output, message.data(), message.size());
            if (written < 0 && errno == EINTR) {
                continue;
            }
            if (written <= 0) {
                return false;
            }
            message.remove_prefix(static_cast<std::size_t>(written));
        }
        return true;
    }
#endif
};

std::unique_ptr<GpuiSession> GpuiSession::Open() {
    auto pipes = std::make_unique<Pipes>();
    if (!pipes->Open()) {
        return nullptr;
    }
    auto session = std::unique_ptr<GpuiSession>{new GpuiSession(std::move(pipes))};
    session->SendEvent("ready");
    return session;
}

GpuiSession::GpuiSession(std::unique_ptr<Pipes> pipes) : m_pipes{std::move(pipes)} {}
GpuiSession::~GpuiSession() = default;

bool GpuiSession::Poll(std::vector<Request>& requests) {
    requests.clear();
    if (!m_connected) {
        return false;
    }
    for (;;) {
        std::array<char, MaxLine> chunk{};
        std::size_t received = 0;
        if (!m_pipes->Read(chunk, received)) {
            m_connected = false;
            return false;
        }
        if (received == 0) {
            break;
        }
        if (m_pending.size() + received > MaxLine) {
            Error("GPUI request frame exceeded size limit");
            m_connected = false;
            return false;
        }
        m_pending.append(chunk.data(), received);
        std::size_t newline = std::string::npos;
        while ((newline = m_pending.find('\n')) != std::string::npos) {
            const std::string line = m_pending.substr(0, newline);
            m_pending.erase(0, newline + 1);
            if (!line.empty()) {
                ParseLine(line, requests);
            }
        }
    }
    return true;
}

void GpuiSession::ParseLine(std::string_view line, std::vector<Request>& requests) {
    const auto version = ParseIntField(line, "version");
    const auto id = ParseIntField(line, "id");
    const auto cmd_str = ParseStringField(line, "command");
    if (!version || *version != ProtocolVersion || !id || *id < 0 || !cmd_str) {
        Error("Invalid GPUI request frame");
        return;
    }

    Request req{};
    req.id = static_cast<std::uint64_t>(*id);
    if (*cmd_str == "pause") {
        req.command = Command::Pause;
    } else if (*cmd_str == "resume") {
        req.command = Command::Resume;
    } else if (*cmd_str == "stop") {
        req.command = Command::Stop;
    } else if (*cmd_str == "reset") {
        req.command = Command::Reset;
    } else if (*cmd_str == "save_state") {
        req.command = Command::SaveState;
        req.slot = static_cast<std::uint32_t>(
            std::clamp<std::int64_t>(ParseIntField(line, "slot").value_or(1), 1, 10));
    } else if (*cmd_str == "load_state") {
        req.command = Command::LoadState;
        req.slot = static_cast<std::uint32_t>(
            std::clamp<std::int64_t>(ParseIntField(line, "slot").value_or(1), 1, 10));
    } else if (*cmd_str == "set_fast_forward") {
        req.command = Command::SetFastForward;
        req.enabled = ParseBoolField(line, "enabled").value_or(false);
    } else if (*cmd_str == "set_viewport") {
        req.command = Command::SetViewport;
        req.viewport_x = static_cast<int>(ParseIntField(line, "x").value_or(0));
        req.viewport_y = static_cast<int>(ParseIntField(line, "y").value_or(0));
        req.viewport_width = static_cast<int>(ParseIntField(line, "width").value_or(1280));
        req.viewport_height = static_cast<int>(ParseIntField(line, "height").value_or(720));
    } else {
        req.command = Command::Unknown;
    }
    requests.push_back(req);
}

void GpuiSession::SetState(SessionState state) {
    if (m_state == state) {
        return;
    }
    m_state = state;
    std::string msg = "{\"version\":1,\"event\":\"state\",\"state\":\"";
    msg += StateName(state);
    msg += "\"}\n";
    Write(msg);
}

void GpuiSession::Reply(std::uint64_t id, std::string_view error) {
    std::string msg = "{\"version\":1,\"event\":\"reply\",\"id\":";
    msg += std::to_string(id);
    if (error.empty()) {
        msg += ",\"ok\":true,\"state\":\"";
        msg += StateName(m_state);
        msg += "\"}\n";
    } else {
        msg += ",\"ok\":false,\"message\":\"";
        msg += EscapeJson(error);
        msg += "\"}\n";
    }
    Write(msg);
}

void GpuiSession::Error(std::string_view message) {
    std::string msg = "{\"version\":1,\"event\":\"error\",\"message\":\"";
    msg += EscapeJson(message);
    msg += "\"}\n";
    Write(msg);
}

void GpuiSession::SendEvent(std::string_view event) {
    std::string msg = "{\"version\":1,\"event\":\"";
    msg += EscapeJson(event);
    msg += "\"}\n";
    Write(msg);
}

void GpuiSession::Write(std::string_view message) {
    if (m_connected && !m_pipes->Write(message)) {
        m_connected = false;
    }
}

} // namespace EglantineDolphin
