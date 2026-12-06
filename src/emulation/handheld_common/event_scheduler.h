// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace Emulation::Handheld {

// Shared min-heap event scheduler ordered by (fire_time, fifo_order).
class EventScheduler {
public:
    using EventCallback = std::function<void(std::uint64_t userdata, std::int64_t cycles_late)>;
    using EventHandle = std::uint32_t;

    static constexpr EventHandle InvalidEventHandle = 0;

    void Reset();

    [[nodiscard]] EventHandle RegisterEvent(std::string name, EventCallback callback);
    void ScheduleEvent(std::uint64_t now_ticks, std::int64_t cycles_into_future,
                       EventHandle handle, std::uint64_t userdata = 0,
                       bool clamp_negative_to_zero = false);
    void UnscheduleEvent(EventHandle handle, std::uint64_t userdata = 0);
    void RemoveAllEvents(EventHandle handle);

    void AdvanceTo(std::uint64_t current_ticks);
    [[nodiscard]] std::uint64_t TicksUntilNextEvent(std::uint64_t current_ticks) const;

private:
    struct EventType {
        std::string name;
        EventCallback callback;
    };

    struct ScheduledEvent {
        std::int64_t time = 0;
        std::uint64_t fifo_order = 0;
        EventHandle handle = InvalidEventHandle;
        std::uint64_t userdata = 0;
    };

    std::uint64_t next_fifo_order_ = 0;
    std::vector<EventType> event_types_;
    std::vector<ScheduledEvent> event_queue_;
};

} // namespace Emulation::Handheld
