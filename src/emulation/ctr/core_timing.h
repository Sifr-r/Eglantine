// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "emulation/ctr/types.h"
#include "emulation/handheld_common/event_scheduler.h"

namespace Emulation::Ctr {

// Citra-guided Core::Timing event scheduler driven by ARM11 ticks.
class CoreTiming {
public:
    using EventCallback = Emulation::Handheld::EventScheduler::EventCallback;
    using EventHandle = Emulation::Handheld::EventScheduler::EventHandle;

    static constexpr EventHandle InvalidEventHandle =
        Emulation::Handheld::EventScheduler::InvalidEventHandle;

    CoreTiming() = default;

    void Reset();

    [[nodiscard]] EventHandle RegisterEvent(std::string name, EventCallback callback);
    void ScheduleEvent(std::int64_t cycles_into_future, EventHandle handle,
                       std::uint64_t userdata = 0);
    void UnscheduleEvent(EventHandle handle, std::uint64_t userdata = 0);
    void RemoveAllEvents(EventHandle handle);

    void AddTicks(std::uint64_t ticks);
    void Advance();

    [[nodiscard]] std::uint64_t GetTicks() const {
        return global_timer_;
    }

    [[nodiscard]] std::uint64_t GetDowncount() const;
    [[nodiscard]] std::uint64_t GetGlobalTimeUs() const;

    void SetSliceBudget(std::uint64_t budget);
    [[nodiscard]] std::uint64_t GetSliceRemaining() const {
        return slice_remaining_;
    }

private:
    std::uint64_t global_timer_ = 0;
    std::uint64_t slice_remaining_ = 0;
    Emulation::Handheld::EventScheduler scheduler_;
};

} // namespace Emulation::Ctr
