// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <algorithm>
#include <chrono>

#include "common/common_types.h"

namespace Service::Nx2OotTime {

// Ocarina of Time's frame loop (main+0x6e6be0) computes each frame's delta as s1 / target_fps
// (where s1 is 30.0f in half-rate mode when field_0x24f & 1, or 60.0f otherwise) and never looks
// at the clock, so everything runs in slow motion below that rate. The built-in patch in
// patch_manager.cpp makes the loop load the 60 Hz delta from DeltaOffset in the zeros after
// .text, scale it by s1 / 60.0f so half-rate scenes keep half speed, and the present path writes
// the measured frame time there.
inline constexpr u64 ProgramId = 0x0400486024DEC000ULL;
inline constexpr u64 DeltaOffset = 0x3C461E0;
inline constexpr u64 LoadDeltaOffset = 0x3C461E4;
inline constexpr u32 LoadDeltaInstruction = 0x1CFFFFE8; // ldr s8, 0x3c461e0
inline constexpr u64 LoadSixtyOffset = 0x3C461E8;
inline constexpr u32 LoadSixtyInstruction = 0x1C000080; // ldr s0, 0x3c461f8
inline constexpr u64 ScaleBaseOffset = 0x3C461EC;
inline constexpr u32 ScaleBaseInstruction = 0x1E201821; // fdiv s1, s1, s0
inline constexpr u64 ApplyScaleOffset = 0x3C461F0;
inline constexpr u32 ApplyScaleInstruction = 0x1E210908; // fmul s8, s8, s1
inline constexpr u64 ReturnOffset = 0x3C461F4;
inline constexpr u32 ReturnInstruction = 0x172A82B5; // b 0x6e6cc8
inline constexpr u64 SixtyOffset = 0x3C461F8;
inline constexpr u32 SixtyFloatBits = 0x42700000; // 60.0f
inline constexpr u64 HookOffset = 0x6E6CC4;
inline constexpr u32 HookInstruction = 0x14D57D48; // b 0x3c461e4

/// Scales a 60 Hz frame delta by the game's active base rate (`s1`: 60.0f or 30.0f).
[[nodiscard]] constexpr float ScaleStepForBaseRate(float delta, float base_rate) noexcept {
    return delta * (base_rate / 60.0f);
}

/// The game's delta (1.0 = one 60th of a second) for the frame that follows a present.
class FrameDelta {
public:
    using Clock = std::chrono::steady_clock;

    [[nodiscard]] float Update(Clock::time_point now) {
        if (last != Clock::time_point{}) {
            // A pause or a shader stall isn't time the game should catch up on.
            const float seconds = std::chrono::duration<float>(now - last).count();
            average_seconds += ((std::min)(seconds, MaxFrameSeconds) - average_seconds) * Smoothing;
        }
        last = now;
        const float delta = std::clamp(average_seconds * 60.0f, MinDelta, MaxDelta);
        // Near 60 fps, keep the game's own fixed step instead of following timing jitter.
        return (delta > SnapAbove && delta < SnapBelow) ? 1.0f : delta;
    }

private:
    static constexpr float MaxFrameSeconds = 0.1f;
    static constexpr float Smoothing = 0.125f;
    static constexpr float MinDelta = 0.25f;
    static constexpr float MaxDelta = 4.0f;
    static constexpr float SnapAbove = 0.90f;
    static constexpr float SnapBelow = 1.10f;

    Clock::time_point last{};
    float average_seconds = 1.0f / 60.0f;
};

} // namespace Service::Nx2OotTime
