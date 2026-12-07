// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <array>
#include <cstddef>
#include <cstring>
#include <limits>
#include <span>

#include "common/common_types.h"

namespace Service::Nx2Vi2Display {

inline constexpr u64 DefaultDisplayName = 0x00746c7561666564ULL; // "default"
inline constexpr std::size_t AvailableRefreshRateSize = 0x38;
inline constexpr u64 ModeCapabilityVrrBit = u64{1} << 63;
inline constexpr u64 ModeCapabilitySdrBit = u64{1} << 1;
inline constexpr u32 HdrOutputFormatSdr = 0;
inline constexpr u32 HdrOutputFormatHdr = 1;
inline constexpr u16 DefaultHdrPaperWhiteNits = 203;
inline constexpr u16 DefaultHdrPeakLuminanceNits = 400;
inline constexpr u32 MaxTimestampRecorderCount = 7;
inline constexpr u32 MaxNativeEventSlots = 8;
inline constexpr u64 MaxTimestampHistoryEntries =
    (std::numeric_limits<u64>::max)() / sizeof(u64);

[[nodiscard]] constexpr bool IsValidRefreshRate(u32 refresh_rate_hz) noexcept {
    return refresh_rate_hz == 60 || refresh_rate_hz == 120 || refresh_rate_hz == ~0U;
}

[[nodiscard]] constexpr bool IsValidBufferMaxResolution(u64 mode) noexcept {
    return mode == 1 || mode == 2 || mode == 4 || mode == 8;
}

[[nodiscard]] constexpr std::array<u32, 3> PackHdrStatusReply(
    u32 format = HdrOutputFormatSdr, u16 peak_luminance_nits = DefaultHdrPeakLuminanceNits) noexcept {
    return {format, 0U, peak_luminance_nits};
}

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

/// Packs TIPC 53 (`QueryTimestampHistory`) reply words: u64 byte_count, u8 more.
[[nodiscard]] constexpr std::array<u32, 3> PackTimestampHistoryReply(
    u64 entry_count, bool more_available = false) noexcept {
    const u64 clamped =
        entry_count > MaxTimestampHistoryEntries ? MaxTimestampHistoryEntries : entry_count;
    const u64 byte_count = clamped * sizeof(u64);
    return {
        static_cast<u32>(byte_count),
        static_cast<u32>(byte_count >> 32),
        more_available ? 1U : 0U,
    };
}

} // namespace Service::Nx2Vi2Display
