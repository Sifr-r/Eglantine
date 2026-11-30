// SPDX-FileCopyrightText: Copyright 2021 yuzu Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <fmt/ranges.h>

namespace Shader::IR {

enum class Pred : u64 {
    P0,
    P1,
    P2,
    P3,
    P4,
    P5,
    P6,
    PT,
    UP0 = 8,
    UP1 = 9,
    UP2 = 10,
    UP3 = 11,
    UP4 = 12,
    UP5 = 13,
    UP6 = 14,
    UPT = 15,
};

constexpr size_t NUM_USER_PREDS = 7;
constexpr size_t NUM_PREDS = 8;
constexpr size_t NUM_UNIFORM_PREDS = 7;
constexpr size_t NUM_TOTAL_USER_PREDS = NUM_USER_PREDS + NUM_UNIFORM_PREDS;

[[nodiscard]] constexpr Pred UniformPred(u32 index) noexcept {
    return index >= NUM_UNIFORM_PREDS ? Pred::UPT : static_cast<Pred>(8 + index);
}

[[nodiscard]] constexpr bool IsAlwaysTruePred(Pred pred) noexcept {
    return pred == Pred::PT || pred == Pred::UPT;
}

[[nodiscard]] constexpr size_t PredIndex(Pred pred) noexcept {
    const auto raw = static_cast<size_t>(pred);
    return raw >= 8 ? (NUM_USER_PREDS + (raw - 8)) : raw;
}

} // namespace Shader::IR

template <>
struct fmt::formatter<Shader::IR::Pred> {
    constexpr auto parse(format_parse_context& ctx) {
        return ctx.begin();
    }
    template <typename FormatContext>
    auto format(const Shader::IR::Pred& pred, FormatContext& ctx) const {
        if (pred == Shader::IR::Pred::PT) {
            return fmt::format_to(ctx.out(), "PT");
        } else if (pred == Shader::IR::Pred::UPT) {
            return fmt::format_to(ctx.out(), "UPT");
        } else if (static_cast<u64>(pred) >= 8) {
            return fmt::format_to(ctx.out(), "UP{}", static_cast<int>(pred) - 8);
        } else {
            return fmt::format_to(ctx.out(), "P{}", static_cast<int>(pred));
        }
    }
};
