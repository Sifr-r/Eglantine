// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <memory>
#include <mutex>
#include <optional>
#include <stop_token>
#include <utility>
#include <vector>

#include "core/core_timing.h"
#include "core/hle/service/kernel_helpers.h"
#include "core/hle/service/nx2_frame_interval.h"
#include "core/hle/service/nx2_gsv/common.h"
#include "core/hle/service/nx2_oot_time.h"
#include "video_core/nx2_timeline.h"

namespace Kernel {
class KEvent;
class KProcess;
}

namespace Service {

// Placeholder for the Switch 2 display session (nn::vi2::sdk), handed out by gsv 305. Reply
// shapes read from the SDK: TIPC 1 -> u32 < 0x400, TIPC 3 -> u32 < 8, TIPC 11/31(u32) and
// 32(handle, u32) -> one handle at word 3 then the result. Handles returned here are events (a
// guess); everything else is auto-stubbed through the nx2: prefix.
class INx2Vi2Session final : public ServiceFramework<INx2Vi2Session> {
public:
    explicit INx2Vi2Session(Core::System& system_, std::shared_ptr<Nx2NativeObjects> objects_);
    ~INx2Vi2Session() override;

private:
    static constexpr u32 ReleaseBackstopDepth = 4;
    static constexpr std::size_t MaxVi2Events = 256;

    struct PresentStats {
        long long frame_us{}, fence_us{}, composite_us{}, pace_us{}, max_fence_us{};
        long long max_frame_us{}, hitches{};
        u32 presents{}, ran_ahead{};
        u32 release_backstops{}; ///< Presents ReleaseBackstop held for an old release fence
        std::chrono::steady_clock::time_point last_present{};
    };

    /// Outlives the session: the fence action may fire on the GPU thread after it is gone, and
    /// signals only while `alive` (cleared under `mutex` before the event closes).
    struct FrameFenceWaiter {
        std::mutex mutex;
        bool alive{true};
        Kernel::KEvent* event{};
        /// The (syncpoint, value) an action is registered for: one per fence, not one per wait
        /// slice, so nothing piles up while presents give up early.
        u32 armed_id{~0U};
        u32 armed_value{};
    };

    // Shared with the vsync timer callback, which can outlive the session by one call.
    struct VsyncState {
        std::mutex mutex;
        std::vector<Kernel::KEvent*> events;
    };

    // Near-white pixel counts of the last presents, for the flash watcher's spike test.
    struct WhiteHistory {
        std::array<u32, 16> counts{};
        size_t next{};
        u32 last{};
        void Push(u32 white) {
            counts[next] = std::exchange(last, white);
            next = (next + 1) % counts.size();
        }
        u32 Median() const {
            std::array<u32, 16> sorted = counts;
            std::sort(sorted.begin(), sorted.end());
            return sorted[sorted.size() / 2];
        }
    };

    void Handshake(HLERequestContext& ctx);
    void PresentClientBuffer(HLERequestContext& ctx);
    static bool PresentQueue();
    void ReleaseBackstop();
    std::array<u32, 4> QueueRelease(u32 timing);
    void UpdateFrameInterval(const Kernel::KProcess& process,
                             std::chrono::steady_clock::time_point now);
    u32 SwapInterval(u32 timing);
    void PaceToVblank(u32 timing);
    void WaitForBackThread(bool flush_commands = false, const std::stop_token& stop_token = {});
    bool WaitForFrame(u32 fence_id, u32 fence_value, const std::stop_token& stop_token,
                      bool unless_gpu_waits = false);
    static bool GuestFenceWait();
    template <typename Abort>
    void WaitForFrameInGuest(u32 fence_id, u32 fence_value,
                             const std::chrono::steady_clock::time_point& deadline, Abort& abort,
                             std::chrono::nanoseconds poll, const std::stop_token& stop_token);
    void Composite(u32 image_id, u32 fence_id, u32 fence_value, u32 shown_size);
    void CaptureFrame();
    void DumpRanges();
    void CancelClientBuffer(HLERequestContext& ctx);
    [[nodiscard]] bool ValidateDefaultDisplayName(HLERequestContext& ctx,
                                                  std::size_t word_offset) const;
    void QueryDisplayRefreshRate(HLERequestContext& ctx);
    void QueryDisplayHdrPaperWhite(HLERequestContext& ctx);
    void QueryDisplayHdrStatus(HLERequestContext& ctx);
    void QueryDisplayModeCapability(HLERequestContext& ctx);
    void QueryDisplayPanelIdentifier(HLERequestContext& ctx);
    void QueryAvailableRefreshRates(HLERequestContext& ctx);
    void QueryTimestampHistory(HLERequestContext& ctx);
    void QueryDisplayRefreshRate2(HLERequestContext& ctx);
    void GetLayerBufferBits(HLERequestContext& ctx);
    void ReturnOne(HLERequestContext& ctx);
    void GetBufferMaxResolution(HLERequestContext& ctx);
    void GetTimestampRecorderCount(HLERequestContext& ctx);
    void ReturnEvent(HLERequestContext& ctx);
    void AcquireNativeEvent(HLERequestContext& ctx);
    void DuplicateNativeEvent(HLERequestContext& ctx);
    void BindVsync(HLERequestContext& ctx);
    void BindChange(HLERequestContext& ctx);
    void UnbindNativeEvent(HLERequestContext& ctx);
    void ReplyNativeEvent(HLERequestContext& ctx, u32 index);
    void SetVsyncSlot(u32 index, bool on);
    void StartVsyncTimer();

    u32 m_release_queued{};
    bool m_release_backstop_logged{};
    u32 m_release_syncpoint{~0U};
    u32 m_release_value{};
    std::chrono::nanoseconds m_release_time{};
    std::shared_ptr<Core::Timing::EventType> m_release_timer;
    u32 m_wait_timeouts{};
    PresentStats m_stats{};
    VideoCommon::Nx2Timeline::FrameStats m_timeline;
    u32 m_previous_fence_id{~0U}; // none yet (WaitForFrame ignores ids >= 192)
    u32 m_previous_fence_value{};
    std::chrono::steady_clock::time_point m_next_vblank{};
    u32 m_swap_word{};
    Nx2OotTime::FrameDelta m_oot_frame_delta;
    Nx2FrameInterval::Controller m_frame_interval;
    std::optional<u32> m_game_frame_interval; ///< The game's value while Eden owns the interval
    u32 m_frame_interval_presents{};
    u32 m_frame_interval_at_two{};
    u32 m_frame_interval_probes{};
    bool m_frame_interval_locked{};
    std::shared_ptr<FrameFenceWaiter> m_frame_waiter = std::make_shared<FrameFenceWaiter>();
    bool m_host_while_suspended{true};
    KernelHelpers::ServiceContext m_context;
    std::shared_ptr<Nx2NativeObjects> m_objects;
    std::vector<Kernel::KEvent*> m_events;
    std::array<Kernel::KEvent*, 8> m_native_events{}; ///< 31's slots, also listed in m_events
    std::shared_ptr<VsyncState> m_vsync = std::make_shared<VsyncState>();
    std::shared_ptr<Core::Timing::EventType> m_vsync_timer;
    u64 m_presents{};
    u64 m_shown_layout{}; // image and crop size last logged
    std::shared_ptr<std::atomic<bool>> m_capture_pending =
        std::make_shared<std::atomic<bool>>(false);
    u32 m_burst_left{}; // presents still to save for a burst capture
    std::shared_ptr<WhiteHistory> m_white_state = std::make_shared<WhiteHistory>();
    std::shared_ptr<std::vector<u8>> m_last_capture; // pixels of the previous present (flash watch)
};

} // namespace Service
