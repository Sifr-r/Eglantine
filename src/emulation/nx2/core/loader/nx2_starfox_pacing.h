// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <array>
#include <cstddef>
#include <cstring>
#include <optional>
#include <span>

#include "common/common_types.h"

namespace Loader::Nx2StarFoxPacing {

inline constexpr u64 ProgramId = 0x0400E88025B1A000ULL;
inline constexpr u32 DefaultFps = 60;
inline constexpr std::size_t TargetOffsetBytes = 0xDC;

inline constexpr std::array<u32, 8> TailPattern{
    0x1E202028U, // fcmp s1, #0.0
    0x540000EDU, // b.le +0x1c
    0x1E2E1000U, // fmov s0, #1.0
    0x12B00008U, // mov w8, #0x7fffffff
    0x1E211801U, // fdiv s1, s0, s1
    0x1E240039U, // fcvtas w25, s1
    0x6B08033FU, // cmp w25, w8
    0x540005E1U, // b.ne +0xbc (lands at +0xdc)
};

inline constexpr std::array<u32, 2> TargetPattern{
    0x1E220321U, // scvtf s1, w25
    0x528E0BE8U, // mov w8, #0x705f
};

[[nodiscard]] constexpr bool IsLoadStackFloatS1(u32 insn) noexcept {
    return (insn & 0xFFC003FFU) == 0xBD4003E1U;
}

[[nodiscard]] constexpr std::optional<std::array<u32, 3>> BuildReplacement(u32 fps) noexcept {
    if (fps == 0 || fps > 0xFFFFU) {
        return std::nullopt;
    }
    return std::array<u32, 3>{
        0x52800019U | (fps << 5), // mov w25, #fps
        0x1E2E1000U,              // fmov s0, #1.0
        0x14000035U,              // b +0xd4 (lands at site + 0xdc)
    };
}

[[nodiscard]] inline std::optional<std::size_t> FindPacingSite(
    std::span<const u8> text) noexcept {
    constexpr std::size_t MinSpan = TargetOffsetBytes + TargetPattern.size() * sizeof(u32);
    if (text.size() < MinSpan) {
        return std::nullopt;
    }

    const auto read_u32 = [&text](std::size_t offset) noexcept -> u32 {
        u32 value{};
        std::memcpy(&value, text.data() + offset, sizeof(value));
        return value;
    };

    std::optional<std::size_t> match;
    const std::size_t limit = text.size() - MinSpan;
    for (std::size_t off = 0; off <= limit; off += sizeof(u32)) {
        if (!IsLoadStackFloatS1(read_u32(off))) {
            continue;
        }
        bool tail_ok = true;
        for (std::size_t i = 0; i < TailPattern.size(); ++i) {
            if (read_u32(off + (i + 1) * sizeof(u32)) != TailPattern[i]) {
                tail_ok = false;
                break;
            }
        }
        if (!tail_ok) {
            continue;
        }
        bool target_ok = true;
        for (std::size_t i = 0; i < TargetPattern.size(); ++i) {
            if (read_u32(off + TargetOffsetBytes + i * sizeof(u32)) != TargetPattern[i]) {
                target_ok = false;
                break;
            }
        }
        if (!target_ok) {
            continue;
        }
        if (match.has_value()) {
            return std::nullopt;
        }
        match = off;
    }
    return match;
}

[[nodiscard]] inline std::optional<std::size_t> PatchOutputPacing(
    std::span<u8> text, u32 fps = DefaultFps) noexcept {
    const auto replacement = BuildReplacement(fps);
    if (!replacement) {
        return std::nullopt;
    }
    const auto site = FindPacingSite(text);
    if (!site) {
        return std::nullopt;
    }
    std::memcpy(text.data() + *site, replacement->data(), sizeof(*replacement));
    return *site;
}

} // namespace Loader::Nx2StarFoxPacing
