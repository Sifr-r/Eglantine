// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include "emulation/ctr/core_timing.h"

#include <algorithm>
#include <utility>

namespace Emulation::Ctr {

void CoreTiming::Reset() {
    global_timer_ = 0;
    slice_remaining_ = 0;
    scheduler_.Reset();
}

CoreTiming::EventHandle CoreTiming::RegisterEvent(std::string name, EventCallback callback) {
    return scheduler_.RegisterEvent(std::move(name), std::move(callback));
}

void CoreTiming::ScheduleEvent(std::int64_t cycles_into_future, EventHandle handle,
                               std::uint64_t userdata) {
    scheduler_.ScheduleEvent(global_timer_, cycles_into_future, handle, userdata, true);
}

void CoreTiming::UnscheduleEvent(EventHandle handle, std::uint64_t userdata) {
    scheduler_.UnscheduleEvent(handle, userdata);
}

void CoreTiming::RemoveAllEvents(EventHandle handle) {
    scheduler_.RemoveAllEvents(handle);
}

void CoreTiming::AddTicks(std::uint64_t ticks) {
    global_timer_ += ticks;
    slice_remaining_ = (ticks >= slice_remaining_) ? 0ULL : (slice_remaining_ - ticks);
}

void CoreTiming::Advance() {
    scheduler_.AdvanceTo(global_timer_);
}

std::uint64_t CoreTiming::GetDowncount() const {
    const std::uint64_t downcount = (slice_remaining_ > 0ULL) ? slice_remaining_ : TicksPerFrame;
    return std::min(downcount, scheduler_.TicksUntilNextEvent(global_timer_));
}

std::uint64_t CoreTiming::GetGlobalTimeUs() const {
    const std::uint64_t seconds = global_timer_ / Arm11ClockHz;
    const std::uint64_t rem_ticks = global_timer_ % Arm11ClockHz;
    return (seconds * 1'000'000ULL) + ((rem_ticks * 1'000'000ULL) / Arm11ClockHz);
}

void CoreTiming::SetSliceBudget(std::uint64_t budget) {
    slice_remaining_ = budget;
}

} // namespace Emulation::Ctr
