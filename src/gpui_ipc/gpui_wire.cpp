// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include "gpui_ipc/gpui_wire.h"

#include <cerrno>
#include <cstdio>
#include <cstdlib>

namespace GpuiIpc {
namespace {

const char* SkipWs(const char* p, const char* end) {
    while (p < end && (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n')) {
        ++p;
    }
    return p;
}

bool IsJsonValueTerminator(const char* p, const char* end) {
    p = SkipWs(p, end);
    return p == end || *p == ',' || *p == '}';
}

bool FindJsonField(std::string_view json, std::string_view key, const char*& val_start) {
    std::string needle = "\"";
    needle += key;
    needle += "\"";
    std::size_t pos = 0;
    const char* end = json.data() + json.size();
    while ((pos = json.find(needle, pos)) != std::string_view::npos) {
        const char* after = SkipWs(json.data() + pos + needle.size(), end);
        if (after < end && *after == ':') {
            val_start = SkipWs(after + 1, end);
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
            switch (*p) {
            case '"':
            case '\\':
            case '/':
                out.push_back(*p);
                break;
            case 'b':
                out.push_back('\b');
                break;
            case 'f':
                out.push_back('\f');
                break;
            case 'n':
                out.push_back('\n');
                break;
            case 'r':
                out.push_back('\r');
                break;
            case 't':
                out.push_back('\t');
                break;
            default:
                out.push_back(*p);
                break;
            }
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
    if (p >= end || (*p != '-' && (*p < '0' || *p > '9'))) {
        return std::nullopt;
    }
    errno = 0;
    char* parse_end = nullptr;
    const long long val = std::strtoll(p, &parse_end, 10);
    if (parse_end == p || parse_end > end || errno == ERANGE || !IsJsonValueTerminator(parse_end, end)) {
        return std::nullopt;
    }
    return static_cast<std::int64_t>(val);
}

std::optional<std::uint64_t> ParseUintField(std::string_view json, std::string_view key) {
    const char* p = nullptr;
    if (!FindJsonField(json, key, p)) {
        return std::nullopt;
    }
    const char* end = json.data() + json.size();
    if (p >= end || *p < '0' || *p > '9') {
        return std::nullopt;
    }
    errno = 0;
    char* parse_end = nullptr;
    const unsigned long long val = std::strtoull(p, &parse_end, 10);
    if (parse_end == p || parse_end > end || errno == ERANGE || !IsJsonValueTerminator(parse_end, end)) {
        return std::nullopt;
    }
    return static_cast<std::uint64_t>(val);
}

std::optional<bool> ParseBoolField(std::string_view json, std::string_view key) {
    const char* p = nullptr;
    if (!FindJsonField(json, key, p)) {
        return std::nullopt;
    }
    const char* end = json.data() + json.size();
    const std::size_t rem = static_cast<std::size_t>(end - p);
    if (rem >= 4 && std::string_view(p, 4) == "true" && IsJsonValueTerminator(p + 4, end)) {
        return true;
    }
    if (rem >= 5 && std::string_view(p, 5) == "false" && IsJsonValueTerminator(p + 5, end)) {
        return false;
    }
    return std::nullopt;
}

} // namespace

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

std::string FormatStateEvent(SessionState state) {
    std::string msg = "{\"version\":1,\"event\":\"state\",\"state\":\"";
    msg += StateName(state);
    msg += "\"}\n";
    return msg;
}

std::string FormatReply(std::uint64_t id, SessionState state, std::string_view error) {
    std::string msg = "{\"version\":1,\"event\":\"reply\",\"id\":";
    msg += std::to_string(id);
    if (error.empty()) {
        msg += ",\"ok\":true,\"state\":\"";
        msg += StateName(state);
        msg += "\"}\n";
    } else {
        msg += ",\"ok\":false,\"state\":\"";
        msg += StateName(state);
        msg += "\",\"message\":\"";
        msg += EscapeJson(error);
        msg += "\"}\n";
    }
    return msg;
}

std::string FormatError(std::string_view message) {
    std::string msg = "{\"version\":1,\"event\":\"error\",\"message\":\"";
    msg += EscapeJson(message);
    msg += "\"}\n";
    return msg;
}

std::string FormatEvent(std::string_view event) {
    std::string msg = "{\"version\":1,\"event\":\"";
    msg += EscapeJson(event);
    msg += "\"}\n";
    return msg;
}

WireParseStatus ParseCommonRequest(std::string_view line, WireRequest& out) {
    out = WireRequest{};
    const char* begin = SkipWs(line.data(), line.data() + line.size());
    if (begin >= line.data() + line.size() || *begin != '{') {
        return WireParseStatus::InvalidFrame;
    }

    const auto id = ParseUintField(line, "id");
    if (!id) {
        return WireParseStatus::InvalidFrame;
    }
    out.id = *id;

    const auto version = ParseUintField(line, "version");
    auto cmd_str = ParseStringField(line, "command");
    if (!version || *version != ProtocolVersion || !cmd_str) {
        return WireParseStatus::UnsupportedVersion;
    }

    out.command_name = std::move(*cmd_str);
    if (out.command_name == "pause") {
        out.command = CommonCommand::Pause;
    } else if (out.command_name == "resume") {
        out.command = CommonCommand::Resume;
    } else if (out.command_name == "stop") {
        out.command = CommonCommand::Stop;
    } else if (out.command_name == "reset") {
        out.command = CommonCommand::Reset;
    } else if (out.command_name == "save_state" || out.command_name == "load_state") {
        out.command = out.command_name == "save_state" ? CommonCommand::SaveState
                                                       : CommonCommand::LoadState;
        const char* unused = nullptr;
        out.has_slot = FindJsonField(line, "slot", unused);
        if (out.has_slot) {
            out.slot = ParseUintField(line, "slot");
        }
    } else if (out.command_name == "set_fast_forward") {
        out.command = CommonCommand::SetFastForward;
        out.enabled = ParseBoolField(line, "enabled");
    } else if (out.command_name == "set_viewport") {
        out.command = CommonCommand::SetViewport;
        out.viewport_x = ParseIntField(line, "x");
        out.viewport_y = ParseIntField(line, "y");
        out.viewport_width = ParseIntField(line, "width");
        out.viewport_height = ParseIntField(line, "height");
    } else {
        out.command = CommonCommand::Unknown;
    }
    return WireParseStatus::Ok;
}

} // namespace GpuiIpc
