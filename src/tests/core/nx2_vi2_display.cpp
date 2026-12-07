// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include <array>
#include <cstring>
#include <limits>

#include <catch2/catch_test_macros.hpp>

#include "core/hle/service/nx2_vi2_display.h"

namespace {
namespace Vi2Display = Service::Nx2Vi2Display;
} // namespace

TEST_CASE("NX2 VI2 display constants and name validation", "[core][nx2_vi2_display]") {
    static_assert(Vi2Display::AvailableRefreshRateSize == 0x38);
    static_assert(sizeof(Vi2Display::AvailableRefreshRateEntry) == 0x38);

    REQUIRE(Vi2Display::IsDefaultDisplayName(Vi2Display::DefaultDisplayName));
    REQUIRE(Vi2Display::IsDefaultDisplayName(0x00746c7561666564ULL));
    REQUIRE_FALSE(Vi2Display::IsDefaultDisplayName(0));
    REQUIRE_FALSE(Vi2Display::IsDefaultDisplayName(0x0064656661756c74ULL));
}

TEST_CASE("NX2 VI2 display mode capability packs VRR and SDR bits", "[core][nx2_vi2_display]") {
    const auto sdr_only = Vi2Display::BuildDisplayModeCapability(false);
    REQUIRE((sdr_only.supported_refresh_rates & Vi2Display::ModeCapabilityVrrBit) == 0);
    REQUIRE(sdr_only.supported_hdr_formats == Vi2Display::ModeCapabilitySdrBit);
    REQUIRE(sdr_only.extra == 0);

    const auto sdr_words = Vi2Display::PackDisplayModeCapabilityWords(sdr_only);
    REQUIRE(sdr_words[0] == 0);
    REQUIRE(sdr_words[1] == 0);
    REQUIRE(sdr_words[2] == 2);
    REQUIRE(sdr_words[3] == 0);
    REQUIRE(sdr_words[4] == 0);
    REQUIRE(sdr_words[5] == 0);

    const auto with_vrr = Vi2Display::BuildDisplayModeCapability(true);
    const auto vrr_words = Vi2Display::PackDisplayModeCapabilityWords(with_vrr);
    REQUIRE(vrr_words[0] == 0);
    REQUIRE(vrr_words[1] == 0x80000000U);
}

TEST_CASE("NX2 VI2 available refresh rates validates buffer bounds and rates",
          "[core][nx2_vi2_display]") {
    REQUIRE(Vi2Display::WriteAvailableRefreshRates({}) == 0);

    std::array<u8, Vi2Display::AvailableRefreshRateSize - 1> too_small{};
    too_small.fill(0xAA);
    REQUIRE(Vi2Display::WriteAvailableRefreshRates(too_small, 60) == 0);
    REQUIRE(too_small[0] == 0xAA);

    std::array<u8, Vi2Display::AvailableRefreshRateSize> exact{};
    exact.fill(0xFF);
    REQUIRE(Vi2Display::WriteAvailableRefreshRates(exact, 60) == 1);
    Vi2Display::AvailableRefreshRateEntry parsed{};
    std::memcpy(&parsed, exact.data(), sizeof(parsed));
    REQUIRE(parsed.refresh_rate_hz == 60);
    for (const u32 word : parsed.reserved) {
        REQUIRE(word == 0);
    }

    std::array<u8, Vi2Display::AvailableRefreshRateSize * 2> two_slots{};
    two_slots.fill(0x55);
    REQUIRE(Vi2Display::WriteAvailableRefreshRates(two_slots, 120) == 1);
    std::memcpy(&parsed, two_slots.data(), sizeof(parsed));
    REQUIRE(parsed.refresh_rate_hz == 120);

    REQUIRE(Vi2Display::WriteAvailableRefreshRates(exact, 90) == 1);
    std::memcpy(&parsed, exact.data(), sizeof(parsed));
    REQUIRE(parsed.refresh_rate_hz == 60);
}

TEST_CASE("NX2 VI2 timestamp history reply packs byte count and more flag",
          "[core][nx2_vi2_display]") {
    REQUIRE(Vi2Display::PackTimestampHistoryReply(0, false) == std::array<u32, 3>{0U, 0U, 0U});
    REQUIRE(Vi2Display::PackTimestampHistoryReply(3, true) == std::array<u32, 3>{24U, 0U, 1U});

    const auto clamped =
        Vi2Display::PackTimestampHistoryReply((std::numeric_limits<u64>::max)(), false);
    const u64 expected_bytes = Vi2Display::MaxTimestampHistoryEntries * sizeof(u64);
    REQUIRE(clamped[0] == static_cast<u32>(expected_bytes));
    REQUIRE(clamped[1] == static_cast<u32>(expected_bytes >> 32));
    REQUIRE(clamped[2] == 0U);
}

TEST_CASE("NX2 VI2 HDR output format wire constants distinguish SDR and HDR",
          "[core][nx2_vi2_display]") {
    static_assert(Vi2Display::HdrOutputFormatSdr == 0);
    static_assert(Vi2Display::HdrOutputFormatHdr == 1);
    static_assert(Vi2Display::DefaultHdrPaperWhiteNits == 203);
    static_assert(Vi2Display::DefaultHdrPeakLuminanceNits == 400);
    static_assert(Vi2Display::MaxTimestampRecorderCount == 7);
    static_assert(Vi2Display::MaxNativeEventSlots == 8);
    REQUIRE(Vi2Display::HdrOutputFormatSdr != Vi2Display::HdrOutputFormatHdr);

    constexpr auto sdr_reply = Vi2Display::PackHdrStatusReply();
    REQUIRE(sdr_reply == std::array<u32, 3>{0U, 0U, 400U});
    constexpr auto hdr_reply = Vi2Display::PackHdrStatusReply(Vi2Display::HdrOutputFormatHdr, 1000);
    REQUIRE(hdr_reply == std::array<u32, 3>{1U, 0U, 1000U});
}

TEST_CASE("NX2 VI2 validates refresh rates and buffer max resolution modes",
          "[core][nx2_vi2_display]") {
    REQUIRE(Vi2Display::IsValidRefreshRate(60));
    REQUIRE(Vi2Display::IsValidRefreshRate(120));
    REQUIRE(Vi2Display::IsValidRefreshRate(~0U));
    REQUIRE_FALSE(Vi2Display::IsValidRefreshRate(0));
    REQUIRE_FALSE(Vi2Display::IsValidRefreshRate(30));
    REQUIRE_FALSE(Vi2Display::IsValidRefreshRate(90));

    REQUIRE(Vi2Display::IsValidBufferMaxResolution(1));
    REQUIRE(Vi2Display::IsValidBufferMaxResolution(2));
    REQUIRE(Vi2Display::IsValidBufferMaxResolution(4));
    REQUIRE(Vi2Display::IsValidBufferMaxResolution(8));
    REQUIRE_FALSE(Vi2Display::IsValidBufferMaxResolution(0));
    REQUIRE_FALSE(Vi2Display::IsValidBufferMaxResolution(3));
    REQUIRE_FALSE(Vi2Display::IsValidBufferMaxResolution(5));
    REQUIRE_FALSE(Vi2Display::IsValidBufferMaxResolution(16));
}
