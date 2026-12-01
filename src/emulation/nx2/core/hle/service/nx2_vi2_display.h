// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <array>
#include <cstddef>
#include <cstring>
#include <span>

#include "common/common_types.h"

namespace Service::Nx2Vi2Display {

inline constexpr u64 DefaultDisplayName = 0x00746c7561666564ULL; // "default"
inline constexpr std::size_t AvailableRefreshRateSize = 0x38;
inline constexpr u64 ModeCapabilityVrrBit = u64{1} << 63;
inline constexpr u64 ModeCapabilitySdrBit = u64{1} << 1;

struct AvailableRefreshRateEntry {
    u32 refresh_rate_hz{};
    std::array<u32, 13> reserved{};
};
static_assert(sizeof(AvailableRefreshRateEntry) == AvailableRefreshRateSize);

struct DisplayModeCapability {
    u64 supported_refresh_rates{};
    u64 supported_hdr_formats{};
    u64 extra{};
};

[[nodiscard]] constexpr bool IsDefaultDisplayName(u64 name) noexcept {
    return name == DefaultDisplayName;
}

[[nodiscard]] constexpr DisplayModeCapability BuildDisplayModeCapability(
    bool vrr_supported = false) noexcept {
    return {
        .supported_refresh_rates = vrr_supported ? ModeCapabilityVrrBit : 0ULL,
        .supported_hdr_formats = ModeCapabilitySdrBit,
        .extra = 0ULL,
    };
}

[[nodiscard]] constexpr std::array<u32, 6> PackDisplayModeCapabilityWords(
    DisplayModeCapability cap) noexcept {
    return {
        static_cast<u32>(cap.supported_refresh_rates),
        static_cast<u32>(cap.supported_refresh_rates >> 32),
        static_cast<u32>(cap.supported_hdr_formats),
        static_cast<u32>(cap.supported_hdr_formats >> 32),
        static_cast<u32>(cap.extra),
        static_cast<u32>(cap.extra >> 32),
    };
}

/// Writes one 56-byte `nn::vi2::AvailableRefreshRate` record into `out_buffer`.
/// Returns 1 on success, or 0 if `out_buffer` cannot hold one entry.
[[nodiscard]] inline u8 WriteAvailableRefreshRates(std::span<u8> out_buffer,
                                                   u32 refresh_rate_hz = 60) noexcept {
    if (out_buffer.size() < AvailableRefreshRateSize) {
        return 0;
    }
    const u32 normalized_hz =
        (refresh_rate_hz == 60 || refresh_rate_hz == 120) ? refresh_rate_hz : 60;
    AvailableRefreshRateEntry entry{};
    entry.refresh_rate_hz = normalized_hz;
    std::memcpy(out_buffer.data(), &entry, sizeof(entry));
    return 1;
}

} // namespace Service::Nx2Vi2Display
