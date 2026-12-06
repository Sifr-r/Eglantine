// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include "emulation/handheld_common/event_scheduler.h"

#include <algorithm>
#include <cstddef>
#include <limits>
#include <utility>

namespace Emulation::Handheld {

namespace {

template <typename EventT>
[[nodiscard]] constexpr bool HasLowerPriority(const EventT& lhs, const EventT& rhs) noexcept {
    if (lhs.time != rhs.time) {
        return lhs.time > rhs.time;
    }
    return lhs.fifo_order > rhs.fifo_order;
}

[[nodiscard]] std::int64_t ClampTicksToInt64(std::uint64_t ticks) noexcept {
    constexpr std::uint64_t MaxSignedTicks =
        static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max());
    return (ticks > MaxSignedTicks) ? std::numeric_limits<std::int64_t>::max()
                                    : static_cast<std::int64_t>(ticks);
}

} // namespace

void EventScheduler::Reset() {
    next_fifo_order_ = 0ULL;
    event_queue_.clear();
}

EventScheduler::EventHandle EventScheduler::RegisterEvent(std::string name,
                                                          EventCallback callback) {
    event_types_.push_back(EventType{std::move(name), std::move(callback)});
    return static_cast<EventHandle>(event_types_.size());
}

void EventScheduler::ScheduleEvent(std::uint64_t now_ticks, std::int64_t cycles_into_future,
                                   EventHandle handle, std::uint64_t userdata,
                                   bool clamp_negative_to_zero) {
    if (handle == InvalidEventHandle || static_cast<std::size_t>(handle) > event_types_.size()) {
        return;
    }

    const std::int64_t delta =
        clamp_negative_to_zero ? std::max<std::int64_t>(0, cycles_into_future) : cycles_into_future;
    const std::int64_t now = ClampTicksToInt64(now_ticks);
    std::int64_t scheduled_time = now;
    if (delta > 0 && scheduled_time > std::numeric_limits<std::int64_t>::max() - delta) {
        scheduled_time = std::numeric_limits<std::int64_t>::max();
    } else if (delta < 0 && scheduled_time < std::numeric_limits<std::int64_t>::min() - delta) {
        scheduled_time = std::numeric_limits<std::int64_t>::min();
    } else {
        scheduled_time += delta;
    }

    event_queue_.push_back(ScheduledEvent{
        scheduled_time,
        next_fifo_order_++,
        handle,
        userdata,
    });
    std::push_heap(event_queue_.begin(), event_queue_.end(), HasLowerPriority<ScheduledEvent>);
}

void EventScheduler::UnscheduleEvent(EventHandle handle, std::uint64_t userdata) {
    if (handle == InvalidEventHandle || event_queue_.empty()) {
        return;
    }

    const std::size_t removed = std::erase_if(
        event_queue_, [handle, userdata](const ScheduledEvent& ev) {
            return ev.handle == handle && ev.userdata == userdata;
        });
    if (removed > 0U && !event_queue_.empty()) {
        std::make_heap(event_queue_.begin(), event_queue_.end(), HasLowerPriority<ScheduledEvent>);
    }
}

void EventScheduler::RemoveAllEvents(EventHandle handle) {
    if (handle == InvalidEventHandle || event_queue_.empty()) {
        return;
    }

    const std::size_t removed = std::erase_if(
        event_queue_, [handle](const ScheduledEvent& ev) { return ev.handle == handle; });
    if (removed > 0U && !event_queue_.empty()) {
        std::make_heap(event_queue_.begin(), event_queue_.end(), HasLowerPriority<ScheduledEvent>);
    }
}

void EventScheduler::AdvanceTo(std::uint64_t current_ticks) {
    while (!event_queue_.empty()) {
        const std::int64_t now = ClampTicksToInt64(current_ticks);
        if (event_queue_.front().time > now) {
            break;
        }

        std::pop_heap(event_queue_.begin(), event_queue_.end(), HasLowerPriority<ScheduledEvent>);
        const ScheduledEvent ev = event_queue_.back();
        event_queue_.pop_back();

        if (ev.handle != InvalidEventHandle &&
            static_cast<std::size_t>(ev.handle) <= event_types_.size()) {
            const EventCallback callback =
                event_types_[static_cast<std::size_t>(ev.handle) - 1U].callback;
            if (callback) {
                const std::int64_t cycles_late = now - ev.time;
                callback(ev.userdata, cycles_late);
            }
        }
    }
}

std::uint64_t EventScheduler::TicksUntilNextEvent(std::uint64_t current_ticks) const {
    if (event_queue_.empty()) {
        return std::numeric_limits<std::uint64_t>::max();
    }

    const std::int64_t now = ClampTicksToInt64(current_ticks);
    const std::int64_t next_time = event_queue_.front().time;
    if (next_time <= now) {
        return 0ULL;
    }
    return static_cast<std::uint64_t>(next_time - now);
}

} // namespace Emulation::Handheld
