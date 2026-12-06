// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include "emulation/ds/timing.h"

#include <utility>

namespace Emulation::Ds {

void Timing::Reset() {
    arm7_ticks_ = 0ULL;
    scheduler_.Reset();
}

Timing::EventHandle Timing::RegisterEvent(std::string name, EventCallback callback) {
    return scheduler_.RegisterEvent(std::move(name), std::move(callback));
}

void Timing::ScheduleEvent(std::int64_t arm7_cycles_into_future, EventHandle handle,
                           std::uint64_t userdata) {
    scheduler_.ScheduleEvent(arm7_ticks_, arm7_cycles_into_future, handle, userdata, false);
}

void Timing::UnscheduleEvent(EventHandle handle, std::uint64_t userdata) {
    scheduler_.UnscheduleEvent(handle, userdata);
}

void Timing::RemoveAllEvents(EventHandle handle) {
    scheduler_.RemoveAllEvents(handle);
}

void Timing::AdvanceArm7Ticks(std::uint64_t ticks) {
    arm7_ticks_ += ticks;
    scheduler_.AdvanceTo(arm7_ticks_);
}

std::uint64_t Timing::CyclesUntilNextEvent() const {
    return scheduler_.TicksUntilNextEvent(arm7_ticks_);
}

} // namespace Emulation::Ds
