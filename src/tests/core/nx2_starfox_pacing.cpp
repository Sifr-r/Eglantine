// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include <array>
#include <cstring>
#include <vector>

#include <catch2/catch_test_macros.hpp>

#include "core/loader/nx2_starfox_pacing.h"

namespace Pacing = Loader::Nx2StarFoxPacing;

namespace {

void WriteU32(std::vector<u8>& buf, std::size_t offset, u32 value) {
    std::memcpy(buf.data() + offset, &value, sizeof(value));
}

u32 ReadU32(const std::vector<u8>& buf, std::size_t offset) {
    u32 value{};
    std::memcpy(&value, buf.data() + offset, sizeof(value));
    return value;
}

std::vector<u8> MakeSyntheticText(std::size_t site_offset, u32 ldr_s1_insn,
                                  std::size_t total_size = 0x200) {
    std::vector<u8> text(total_size, 0xAA);
    WriteU32(text, site_offset, ldr_s1_insn);
    for (std::size_t i = 0; i < Pacing::TailPattern.size(); ++i) {
        WriteU32(text, site_offset + (i + 1) * sizeof(u32), Pacing::TailPattern[i]);
    }
    for (std::size_t i = 0; i < Pacing::TargetPattern.size(); ++i) {
        WriteU32(text, site_offset + Pacing::TargetOffsetBytes + i * sizeof(u32),
                 Pacing::TargetPattern[i]);
    }
    return text;
}

} // namespace

TEST_CASE("StarFox output pacing patches update and base builds by pattern",
          "[core][nx2_starfox_pacing]") {
    SECTION("update/main (ldr s1, [sp, #0x220])") {
        auto text = MakeSyntheticText(0x20, 0xBD4223E1U);
        const auto patched = Pacing::PatchOutputPacing(text);
        REQUIRE(patched.has_value());
        REQUIRE(*patched == 0x20);
        REQUIRE(ReadU32(text, 0x20) == 0x52800799U);
        REQUIRE(ReadU32(text, 0x24) == 0x1E2E1000U);
        REQUIRE(ReadU32(text, 0x28) == 0x14000035U);
        REQUIRE(ReadU32(text, 0x2C) == Pacing::TailPattern[2]);
        REQUIRE(text[0] == 0xAA);
    }

    SECTION("base/main (ldr s1, [sp, #0x228])") {
        auto text = MakeSyntheticText(0x40, 0xBD422BE1U);
        const auto patched = Pacing::PatchOutputPacing(text);
        REQUIRE(patched.has_value());
        REQUIRE(*patched == 0x40);
        REQUIRE(ReadU32(text, 0x40) == 0x52800799U);
        REQUIRE(ReadU32(text, 0x44) == 0x1E2E1000U);
        REQUIRE(ReadU32(text, 0x48) == 0x14000035U);
    }
}

TEST_CASE("StarFox output pacing rejects mismatches, duplicates, and invalid arguments",
          "[core][nx2_starfox_pacing]") {
    SECTION("mismatched target at +0xDC leaves buffer untouched") {
        auto text = MakeSyntheticText(0x20, 0xBD4223E1U);
        WriteU32(text, 0x20 + Pacing::TargetOffsetBytes, 0xD503201FU);
        const auto snapshot = text;
        REQUIRE_FALSE(Pacing::PatchOutputPacing(text).has_value());
        REQUIRE(text == snapshot);
    }

    SECTION("duplicate match is rejected as ambiguous") {
        auto text = MakeSyntheticText(0x20, 0xBD4223E1U, 0x400);
        WriteU32(text, 0x200, 0xBD422BE1U);
        for (std::size_t i = 0; i < Pacing::TailPattern.size(); ++i) {
            WriteU32(text, 0x200 + (i + 1) * sizeof(u32), Pacing::TailPattern[i]);
        }
        for (std::size_t i = 0; i < Pacing::TargetPattern.size(); ++i) {
            WriteU32(text, 0x200 + Pacing::TargetOffsetBytes + i * sizeof(u32),
                     Pacing::TargetPattern[i]);
        }
        const auto snapshot = text;
        REQUIRE_FALSE(Pacing::PatchOutputPacing(text).has_value());
        REQUIRE(text == snapshot);
    }

    SECTION("invalid fps or short buffer") {
        auto text = MakeSyntheticText(0x20, 0xBD4223E1U);
        const auto snapshot = text;
        REQUIRE_FALSE(Pacing::PatchOutputPacing(text, 0).has_value());
        REQUIRE_FALSE(Pacing::PatchOutputPacing(text, 0x10000U).has_value());
        REQUIRE(text == snapshot);

        std::vector<u8> tiny(Pacing::TargetOffsetBytes, 0);
        REQUIRE_FALSE(Pacing::PatchOutputPacing(tiny).has_value());
    }
}
