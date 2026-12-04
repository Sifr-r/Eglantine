// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include "core/hle/service/nx2_oot_time.h"

namespace {
using namespace std::chrono_literals;
using FrameDelta = Service::Nx2OotTime::FrameDelta;

float Run(FrameDelta& delta, FrameDelta::Clock::time_point& now, std::chrono::nanoseconds frame,
          int frames) {
    float result = 0.0f;
    for (int i = 0; i < frames; ++i) {
        now += frame;
        result = delta.Update(now);
    }
    return result;
}
} // namespace

TEST_CASE("NX2 Ocarina delta follows the measured frame time", "[core][nx2_oot_time]") {
    FrameDelta delta;
    FrameDelta::Clock::time_point now{1s};

    SECTION("The first present has no frame time yet") {
        REQUIRE(delta.Update(now) == 1.0f);
    }

    SECTION("60 fps keeps the game's fixed step") {
        REQUIRE(Run(delta, now, 16'666'666ns, 120) == 1.0f);
    }

    SECTION("Small jitter around 60 fps keeps the game's fixed step") {
        REQUIRE(Run(delta, now, 18ms, 120) == 1.0f);
    }

    SECTION("Slight fast jitter near 60 fps keeps the game's fixed step") {
        REQUIRE(Run(delta, now, 15'500'000ns, 120) == 1.0f);
    }

    SECTION("120 fps is a delta of 0.5") {
        REQUIRE(Run(delta, now, 8'333'333ns, 120) == Catch::Approx(0.5f).margin(0.01f));
    }

    SECTION("Very high frame rates stop at the minimum limit") {
        REQUIRE(Run(delta, now, 2ms, 120) == 0.25f);
    }

    SECTION("30 fps is a delta of 2") {
        REQUIRE(Run(delta, now, 33'333'333ns, 120) == Catch::Approx(2.0f).margin(0.01f));
    }

    SECTION("20 fps is a delta of 3") {
        REQUIRE(Run(delta, now, 50ms, 120) == Catch::Approx(3.0f).margin(0.01f));
    }

    SECTION("Long frames stop at the limit") {
        REQUIRE(Run(delta, now, 500ms, 120) == 4.0f);
    }

    SECTION("One stall doesn't jump the game forward") {
        Run(delta, now, 16'666'666ns, 120);
        now += 10s;
        REQUIRE(delta.Update(now) == Catch::Approx(1.625f).margin(0.01f));
    }

    SECTION("Base rate scaling preserves half-rate 30 Hz mode") {
        REQUIRE(Service::Nx2OotTime::ScaleStepForBaseRate(1.0f, 60.0f) == 1.0f);
        REQUIRE(Service::Nx2OotTime::ScaleStepForBaseRate(1.0f, 30.0f) == 0.5f);
        REQUIRE(Service::Nx2OotTime::ScaleStepForBaseRate(2.0f, 30.0f) == 1.0f);
    }
}

TEST_CASE("NX2 Ocarina trampoline encodings match PC-relative offsets", "[core][nx2_oot_time]") {
    constexpr auto encode_branch = [](u64 pc, u64 target) -> u32 {
        const s64 delta = static_cast<s64>(target) - static_cast<s64>(pc);
        return 0x14000000U | (static_cast<u32>(delta >> 2) & 0x03FFFFFFU);
    };
    constexpr auto encode_ldr_s_lit = [](u64 pc, u64 target, u32 rt) -> u32 {
        const s64 delta = static_cast<s64>(target) - static_cast<s64>(pc);
        return 0x1C000000U | ((static_cast<u32>(delta >> 2) & 0x7FFFFU) << 5) | (rt & 0x1FU);
    };

    REQUIRE(Service::Nx2OotTime::HookInstruction ==
            encode_branch(Service::Nx2OotTime::HookOffset, Service::Nx2OotTime::LoadDeltaOffset));
    REQUIRE(Service::Nx2OotTime::LoadDeltaInstruction ==
            encode_ldr_s_lit(Service::Nx2OotTime::LoadDeltaOffset,
                             Service::Nx2OotTime::DeltaOffset, 8));
    REQUIRE(Service::Nx2OotTime::LoadSixtyInstruction ==
            encode_ldr_s_lit(Service::Nx2OotTime::LoadSixtyOffset,
                             Service::Nx2OotTime::SixtyOffset, 0));
    REQUIRE(Service::Nx2OotTime::ScaleBaseInstruction == 0x1E201821U);
    REQUIRE(Service::Nx2OotTime::ApplyScaleInstruction == 0x1E210908U);
    REQUIRE(Service::Nx2OotTime::ReturnInstruction ==
            encode_branch(Service::Nx2OotTime::ReturnOffset, Service::Nx2OotTime::HookOffset + 4));
}

TEST_CASE("NX2 Ocarina v1.0.0 trampoline encodings match PC-relative offsets", "[core][nx2_oot_time]") {
    constexpr auto encode_branch = [](u64 pc, u64 target) -> u32 {
        const s64 delta = static_cast<s64>(target) - static_cast<s64>(pc);
        return 0x14000000U | (static_cast<u32>(delta >> 2) & 0x03FFFFFFU);
    };
    constexpr auto encode_ldr_s_lit = [](u64 pc, u64 target, u32 rt) -> u32 {
        const s64 delta = static_cast<s64>(target) - static_cast<s64>(pc);
        return 0x1C000000U | ((static_cast<u32>(delta >> 2) & 0x7FFFFU) << 5) | (rt & 0x1FU);
    };

    REQUIRE(Service::Nx2OotTime::HookInstructionV1 ==
            encode_branch(Service::Nx2OotTime::HookOffsetV1,
                          Service::Nx2OotTime::LoadDeltaOffsetV1));
    REQUIRE(Service::Nx2OotTime::LoadDeltaInstructionV1 ==
            encode_ldr_s_lit(Service::Nx2OotTime::LoadDeltaOffsetV1,
                             Service::Nx2OotTime::DeltaOffsetV1, 8));
    REQUIRE(Service::Nx2OotTime::LoadSixtyInstructionV1 ==
            encode_ldr_s_lit(Service::Nx2OotTime::LoadSixtyOffsetV1,
                             Service::Nx2OotTime::SixtyOffsetV1, 0));
    REQUIRE(Service::Nx2OotTime::ScaleBaseInstructionV1 == 0x1E201821U);
    REQUIRE(Service::Nx2OotTime::ApplyScaleInstructionV1 == 0x1E210908U);
    REQUIRE(Service::Nx2OotTime::ReturnInstructionV1 ==
            encode_branch(Service::Nx2OotTime::ReturnOffsetV1,
                          Service::Nx2OotTime::HookOffsetV1 + 4));
    REQUIRE(Service::Nx2OotTime::Variants.size() == 2);
}
