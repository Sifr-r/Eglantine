// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <atomic>
#include <map>
#include <memory>
#include <mutex>

#include "core/hle/service/kernel_helpers.h"
#include "core/hle/service/nx2_gsv/common.h"

namespace Kernel {
class KEvent;
}

namespace Service {

[[nodiscard]] inline constexpr u8 DecodeNx2SyncptMode(u32 raw_word) noexcept {
    return static_cast<u8>(raw_word & 0xFFU);
}

[[nodiscard]] inline constexpr bool IsValidNx2SyncptMode(u8 mode) noexcept {
    return mode <= 1U;
}

// Placeholder for the Switch 2 NVIDIA driver server (nn::nvsrv). It has no handlers, so every
// command (CMIF or TIPC) gets an empty success and is logged through the nx2: prefix.
class INx2NvsrvSession final : public ServiceFramework<INx2NvsrvSession> {
public:
    explicit INx2NvsrvSession(Core::System& system_);
};

// Placeholder for the Switch 2 syncpoint server (nn::syncpt), handed out by gsv 202. TIPC 1
// returns a u32 the SDK requires to be < 0x400 and then passes min(value, 63) to TIPC 21.
// Everything else is auto-stubbed through the nx2: prefix.
// - TIPC 0(u64): handshake, echo the token (newer SDKs).
// - TIPC 22(u32 slot): an event handle for that slot (copy handle at word 3, result at word 4).
//   NVN's NvOsEventPool asks for slots and multi-waits on them.
// - TIPC 201(slot, counter, u64 value, mode): signal the slot's event once the counter reaches
//   value. The counter is a SyncCounterId, the bitwise NOT of the host1x syncpoint id; mode 0
//   compares 32-bit wrapping, mode 1 64-bit. Eden's guest syncpoints back it.
// - TIPC 202(slot): cancel the slot's request.
class INx2SyncptSession final : public ServiceFramework<INx2SyncptSession> {
public:
    explicit INx2SyncptSession(Core::System& system_);
    ~INx2SyncptSession() override;

private:
    static constexpr u32 MaxSlots = 0x400;

    // Map nodes are stable, so a registered action can hold a reference to its request.
    struct SlotRequest {
        u32 syncpoint{};
        u64 generation{};
        std::atomic<bool> pending{};
        Tegra::Host1x::SyncpointManager::ActionHandle handle{};
    };

    // Outlives the session (actions hold a reference): signalling happens under `mutex` and only
    // while `alive`.
    struct SharedState {
        std::mutex mutex;
        bool alive{true};
    };

    void Handshake(HLERequestContext& ctx);
    void GetCount(HLERequestContext& ctx);
    void QueryCounter(HLERequestContext& ctx);
    Kernel::KEvent* GetOrCreateSlotEvent(u32 slot, Result& out_result);
    void GetSlotEvent(HLERequestContext& ctx);
    void RequestSlotEvent(HLERequestContext& ctx);
    void CancelSlotEvent(HLERequestContext& ctx);
    /// Returns true if the request was still pending.
    bool Cancel(SlotRequest& request);

    KernelHelpers::ServiceContext m_context;
    std::map<u32, Kernel::KEvent*> m_events;
    std::map<u32, SlotRequest> m_requests;
    std::shared_ptr<SharedState> m_shared = std::make_shared<SharedState>();
};

} // namespace Service
