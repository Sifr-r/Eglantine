// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <initializer_list>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include "mcp/tool.h"

namespace Mcp {

inline json IntProp(std::string_view desc = {}, std::optional<s64> min = std::nullopt,
                    std::optional<s64> max = std::nullopt) {
    json j{{"type", "integer"}};
    if (min) {
        j["minimum"] = *min;
    }
    if (max) {
        j["maximum"] = *max;
    }
    if (!desc.empty()) {
        j["description"] = desc;
    }
    return j;
}

inline json NumProp(std::string_view desc = {}, std::optional<double> min = std::nullopt,
                    std::optional<double> max = std::nullopt) {
    json j{{"type", "number"}};
    if (min) {
        j["minimum"] = *min;
    }
    if (max) {
        j["maximum"] = *max;
    }
    if (!desc.empty()) {
        j["description"] = desc;
    }
    return j;
}

inline json StrProp(std::string_view desc = {}, std::optional<size_t> min_len = std::nullopt,
                    std::optional<size_t> max_len = std::nullopt) {
    json j{{"type", "string"}};
    if (min_len) {
        j["minLength"] = *min_len;
    }
    if (max_len) {
        j["maxLength"] = *max_len;
    }
    if (!desc.empty()) {
        j["description"] = desc;
    }
    return j;
}

inline json BoolProp(std::string_view desc = {}) {
    json j{{"type", "boolean"}};
    if (!desc.empty()) {
        j["description"] = desc;
    }
    return j;
}

inline json EnumProp(std::initializer_list<std::string_view> values, std::string_view desc = {}) {
    json e = json::array();
    for (const auto v : values) {
        e.push_back(v);
    }
    json j{{"type", "string"}, {"enum", std::move(e)}};
    if (!desc.empty()) {
        j["description"] = desc;
    }
    return j;
}

inline json EnumProp(json values, std::string_view desc = {}) {
    json j{{"type", "string"}, {"enum", std::move(values)}};
    if (!desc.empty()) {
        j["description"] = desc;
    }
    return j;
}

inline json ArrProp(json items, std::string_view desc = {},
                    std::optional<size_t> min_items = std::nullopt,
                    std::optional<size_t> max_items = std::nullopt) {
    json j{{"type", "array"}, {"items", std::move(items)}};
    if (min_items) {
        j["minItems"] = *min_items;
    }
    if (max_items) {
        j["maxItems"] = *max_items;
    }
    if (!desc.empty()) {
        j["description"] = desc;
    }
    return j;
}

inline json ObjSchema(std::initializer_list<std::pair<std::string_view, json>> props,
                      std::initializer_list<std::string_view> required = {},
                      std::string_view desc = {}) {
    json p = json::object();
    for (const auto& [k, v] : props) {
        p[std::string{k}] = v;
    }
    json j{{"type", "object"}, {"properties", std::move(p)}, {"additionalProperties", false}};
    if (required.size() > 0) {
        json req = json::array();
        for (const auto r : required) {
            req.push_back(r);
        }
        j["required"] = std::move(req);
    }
    if (!desc.empty()) {
        j["description"] = desc;
    }
    return j;
}

inline json ObjSchema(json props, std::initializer_list<std::string_view> required = {},
                      std::string_view desc = {}) {
    json j{{"type", "object"}, {"properties", std::move(props)}, {"additionalProperties", false}};
    if (required.size() > 0) {
        json req = json::array();
        for (const auto r : required) {
            req.push_back(r);
        }
        j["required"] = std::move(req);
    }
    if (!desc.empty()) {
        j["description"] = desc;
    }
    return j;
}

inline json NameProp(std::string_view desc = {}, std::optional<size_t> max_len = 80) {
    return StrProp(desc, 1, max_len);
}

inline json TimeoutProp(s64 min, s64 max, std::string_view desc = {}) {
    return IntProp(desc, min, max);
}

inline json LimitProp(s64 min, s64 max, std::string_view desc = {}) {
    return IntProp(desc, min, max);
}

inline json MaxWidthProp(s64 min = 64, s64 max = 1920, std::string_view desc = {}) {
    return IntProp(desc, min, max);
}

struct ToolFlags {
    ToolAnnotations annotations{};
    bool requires_game = false;
    bool requires_write = false;
    bool requires_control = false;

    constexpr ToolFlags ReadOnly(bool v = true) const {
        auto copy = *this;
        copy.annotations.read_only = v;
        return copy;
    }
    constexpr ToolFlags Idempotent(bool v = true) const {
        auto copy = *this;
        copy.annotations.idempotent = v;
        return copy;
    }
    constexpr ToolFlags Destructive(bool v = true) const {
        auto copy = *this;
        copy.annotations.destructive = v;
        return copy;
    }
    constexpr ToolFlags Game(bool v = true) const {
        auto copy = *this;
        copy.requires_game = v;
        return copy;
    }
    constexpr ToolFlags Write(bool v = true) const {
        auto copy = *this;
        copy.requires_write = v;
        return copy;
    }
    constexpr ToolFlags Control(bool v = true) const {
        auto copy = *this;
        copy.requires_control = v;
        return copy;
    }
};

namespace Flags {
inline constexpr ToolFlags kNone{};
inline constexpr ToolFlags kReadOnly = ToolFlags{}.ReadOnly().Idempotent();
inline constexpr ToolFlags kReadOnlyOnce = ToolFlags{}.ReadOnly();
inline constexpr ToolFlags kReadOnlyGame = kReadOnly.Game();
inline constexpr ToolFlags kControl = ToolFlags{}.Control();
inline constexpr ToolFlags kControlGame = kControl.Game();
inline constexpr ToolFlags kWrite = kControl.Write();
inline constexpr ToolFlags kWriteGame = kWrite.Game();
} // namespace Flags

inline Tool MakeTool(std::string name, std::string title, std::string description,
                     json input_schema, ToolFlags flags, ToolHandler handler) {
    return Tool{
        .name = std::move(name),
        .title = std::move(title),
        .description = std::move(description),
        .input_schema = std::move(input_schema),
        .annotations = flags.annotations,
        .requires_game = flags.requires_game,
        .requires_write = flags.requires_write,
        .requires_control = flags.requires_control,
        .handler = std::move(handler),
    };
}

inline Tool MakeTool(std::string name, std::string title, std::string description,
                     ToolFlags flags, ToolHandler handler) {
    return Tool{
        .name = std::move(name),
        .title = std::move(title),
        .description = std::move(description),
        .annotations = flags.annotations,
        .requires_game = flags.requires_game,
        .requires_write = flags.requires_write,
        .requires_control = flags.requires_control,
        .handler = std::move(handler),
    };
}

} // namespace Mcp
