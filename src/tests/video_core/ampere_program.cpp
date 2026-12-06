// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include <array>
#include <vector>

#include <catch2/catch_test_macros.hpp>

#include "shader_recompiler/frontend/ampere/instruction.h"
#include "shader_recompiler/frontend/ampere/program_capture.h"

namespace {

using Shader::Ampere::Instruction;
using Shader::Ampere::NativeProgramKey;
using Shader::Ampere::ProgramCaptureState;

constexpr Instruction kExit{{0x0000794dU, 0U, 0x03800000U, 0U}};
constexpr Instruction kNop{{0x00007918U, 0U, 0U, 0U}};

} // namespace

TEST_CASE("Ampere program capture tracks terminal instructions", "[video_core][ampere]") {
    const std::vector<std::vector<Instruction>> sequences{
        {kExit},
        {kNop, kExit},
        // Forward branch over first EXIT
        {Instruction{{0x00007947U, 16U, 0U, 0U}}, kExit, kExit},
        // CALL + main EXIT + RET
        {Instruction{{0x00007944U, 16U, 0U, 0U}}, kExit,
         Instruction{{0x00007950U, 0xffffffc0U, 0x03c3ffffU, 0U}}},
        // Computed branch (BRX) + self-branch BRA
        {Instruction{{0x00007949U, 0U, 0U, 0U}}, kExit,
         Instruction{{0x00007947U, static_cast<u32>(-16), 0x0003ffffU, 0U}}},
        // Invalid negative branch target
        {Instruction{{0x00007947U, static_cast<u32>(-32), 0x0003ffffU, 0U}}},
        // Invalid unaligned JMP target
        {Instruction{{0x00007945U, 4U, 0U, 0U}}},
        // Static IADD3.X geometry exit-envelope program
        {
            Instruction{{0x0000734eU, 0U, 0U, 0x000fe400U}},
            Instruction{{0x00037802U, 0x70U, 0x00000f00U, 0x000fc800U}},
            Instruction{{0x00007210U, 3U, 0x07f1e0ffU, 0x000fc800U}},
            Instruction{{0x01017210U, 0xffU, 0x007fe4ffU, 0x000fc800U}},
            Instruction{{0x00007357U, 0U, 0U, 0x0001e400U}},
            Instruction{{0x0000894dU, 0U, 0x03800000U, 0x021fea00U}},
            Instruction{{0x0000794dU, 0U, 0x03800000U, 0x003fea00U}},
            Instruction{{0x00ff7324U, 0xffU, 0U, 0x0001e200U}},
            Instruction{{0x00007957U, 0U, 0U, 0x000fe200U}},
            Instruction{{0x0000794dU, 0U, 0x03800000U, 0x001fea00U}},
        },
        // IMAD geometry exit-envelope program
        {
            Instruction{{0x0000734eU, 0U, 0U, 0x000fe400U}},
            Instruction{{0x00037802U, 0x70U, 0x00000f00U, 0x000fc800U}},
            Instruction{{0x00007210U, 3U, 0x07f1e0ffU, 0x000fca00U}},
            Instruction{{0xff017224U, 0xffU, 0x000e0401U, 0x000fc800U}},
            Instruction{{0x00007357U, 0U, 0U, 0x0001e400U}},
            kExit,
            kNop,
            Instruction{{0x00ff7324U, 0xffU, 0U, 0x0001e200U}},
            Instruction{{0x00007957U, 0U, 0U, 0x000fe200U}},
            kExit,
        },
        // Geometry exit-envelope with body CALL + BRX + forward target past handler
        {
            Instruction{{0x0000734eU, 0U, 0U, 0x000fe400U}},
            Instruction{{0x00037802U, 0x90U, 0x00000f00U, 0x000fc800U}},
            Instruction{{0x00007210U, 3U, 0x07f1e0ffU, 0x000fc800U}},
            Instruction{{0x01017210U, 0xffU, 0x007fe4ffU, 0x000fc800U}},
            Instruction{{0x00007357U, 0U, 0U, 0x0001e400U}},
            Instruction{{0x00007944U, 0x10U, 0x03c00000U, 0x000fea00U}},
            Instruction{{0x00007949U, 0U, 0U, 0U}},
            Instruction{{0x08007950U, 0xffffff80U, 0x03c3ffffU, 0x000fea00U}},
            Instruction{{0x00007947U, 0x90U, 0x03800000U, 0U}},
            Instruction{{0x00ff7324U, 0xffU, 0U, 0x0001e200U}},
            Instruction{{0x00007957U, 0U, 0U, 0x000fe200U}},
            kExit,
        },
        // Invalid geometry exit handler destination
        {
            Instruction{{0x0000734eU, 0U, 0U, 0x000fe400U}},
            Instruction{{0x00037802U, 0x40U, 0x00000f00U, 0x000fc800U}},
            Instruction{{0x00007210U, 3U, 0x07f1e0ffU, 0x000fc800U}},
            Instruction{{0x01017210U, 0xffU, 0x007fe4ffU, 0x000fc800U}},
            Instruction{{0x00007357U, 0U, 0U, 0x0001e400U}},
        },
        // Mismatched geometry exit setup form stops at first main EXIT
        {
            Instruction{{0x0000634eU, 0U, 0U, 0x000fe400U}},
            Instruction{{0x00037802U, 0x70U, 0x00000f00U, 0x000fc800U}},
            Instruction{{0x00007210U, 3U, 0x07f1e0ffU, 0x000fc800U}},
            Instruction{{0x01017210U, 0xffU, 0x007fe4ffU, 0x000fc800U}},
            Instruction{{0x00007357U, 0U, 0U, 0x0001e400U}},
            kExit,
        },
    };

    using Result = ProgramCaptureState::Result;
    const std::array expected{
        Result::Complete, Result::Complete, Result::Complete, Result::Complete, Result::Complete,
        Result::InvalidTarget, Result::InvalidTarget, Result::Complete, Result::Complete,
        Result::Complete, Result::InvalidTarget, Result::Complete,
    };
    REQUIRE(sequences.size() == expected.size());
    for (size_t i = 0; i < sequences.size(); ++i) {
        CAPTURE(i);
        const auto& sequence = sequences[i];
        ProgramCaptureState capture;
        const auto last = static_cast<u32>(sequence.size() - 1);
        for (u32 index = 0; index < last; ++index) {
            CAPTURE(index);
            CHECK(capture.Observe(sequence[index], index) == Result::Continue);
        }
        CHECK(capture.Observe(sequence[last], last) == expected[i]);
    }
}

TEST_CASE("Ampere native program key and predicated CALL.REL.NOINC capture",
          "[video_core][ampere]") {
    const std::array<Instruction, 3> source{{
        {{0x00017306U, 0x00000001U, 0x00101400U, 0x020ea200U}},
        {{0x00047ab9U, 0x01800800U, 0x00000400U, 0x000fe200U}},
        kExit,
    }};

    CHECK(NativeProgramKey({}) == 14695981039346656037ULL);
    CHECK(NativeProgramKey(source) == 0x1bcfc3cdef7f2776ULL);

    SECTION("Predicated CALL.REL.NOINC does not hold back main EXIT capture") {
        // Predicated (@P0) CALL.REL.NOINC at index 0 jumping +0x10 bytes (to index 2)
        const Instruction pred_noinc_call{{0x0944U | (0U << 12), 0x10U, 0x00400000U, 0U}};
        ProgramCaptureState capture;
        CHECK(capture.Observe(pred_noinc_call, 0) == ProgramCaptureState::Result::Continue);
        CHECK(capture.Observe(kNop, 1) == ProgramCaptureState::Result::Continue);
        CHECK(capture.Observe(kExit, 2) == ProgramCaptureState::Result::Complete);
    }
}
