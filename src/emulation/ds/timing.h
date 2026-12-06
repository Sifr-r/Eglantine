// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "emulation/ds/types.h"
#include "emulation/handheld_common/event_scheduler.h"

namespace Emulation::Ds {

// Citra-guided CoreTiming scheduler unified on ARM7 ticks (33.513982 MHz; ARM9 = 2x).
class Timing {
public:
    using EventCallback = Emulation::Handheld::EventScheduler::EventCallback;
    using EventHandle = Emulation::Handheld::EventScheduler::EventHandle;

    static constexpr EventHandle InvalidEventHandle =
        Emulation::Handheld::EventScheduler::InvalidEventHandle;

    Timing() = default;

    void Reset();

    [[nodiscard]] EventHandle RegisterEvent(std::string name, EventCallback callback);
    void ScheduleEvent(std::int64_t arm7_cycles_into_future, EventHandle handle,
                       std::uint64_t userdata = 0);
    void UnscheduleEvent(EventHandle handle, std::uint64_t userdata = 0);
    void RemoveAllEvents(EventHandle handle);

    void AdvanceArm7Ticks(std::uint64_t ticks);
    [[nodiscard]] std::uint64_t GetArm7Ticks() const {
        return arm7_ticks_;
    }
    [[nodiscard]] std::uint64_t GetArm9Ticks() const {
        return arm7_ticks_ * 2ULL;
    }
    [[nodiscard]] std::uint64_t CyclesUntilNextEvent() const;

private:
    std::uint64_t arm7_ticks_ = 0;
    Emulation::Handheld::EventScheduler scheduler_;
};

} // namespace Emulation::Ds
