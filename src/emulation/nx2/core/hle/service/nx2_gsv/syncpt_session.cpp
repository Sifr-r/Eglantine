// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include "core/hle/kernel/k_event.h"
#include "core/hle/kernel/k_readable_event.h"
#include "core/hle/service/nx2_gsv/syncpt_session.h"
#include "video_core/host1x/host1x.h"

namespace Service {

INx2NvsrvSession::INx2NvsrvSession(Core::System& system_)
    : ServiceFramework{system_, "nx2:nvsrv"} {}

INx2SyncptSession::INx2SyncptSession(Core::System& system_)
    : ServiceFramework{system_, "nx2:syncpt"}, m_context{system_, "nx2:syncpt"} {
    RegisterHandlersTipc({
        {0, &INx2SyncptSession::Handshake, "Ping"},
        {1, &INx2SyncptSession::GetCount, "GetEventSlotCount"},
        {22, &INx2SyncptSession::GetSlotEvent, "GetSlotEvent"},
        {103, &INx2SyncptSession::QueryCounter, "QuerySyncCounterValue"},
        {201, &INx2SyncptSession::RequestSlotEvent, "RequestSlotEvent"},
        {202, &INx2SyncptSession::CancelSlotEvent, "CancelSlotEvent"},
        // Decomp-verified firmware command (DKBananza update.sdk): zeroed reply.
        {21, &INx2SyncptSession::StubReplyZeroed, "ConfigureEventSlotCount"},
    });
}

INx2SyncptSession::~INx2SyncptSession() {
    // A registered action may be running on the GPU thread right now: mark the session dead
    // under the lock it signals under, so it can't touch a request or event closed below.
    {
        std::scoped_lock lk{m_shared->mutex};
        m_shared->alive = false;
    }
    for (auto& [slot, request] : m_requests) {
        Cancel(request);
    }
    for (auto& [slot, event] : m_events) {
        m_context.CloseEvent(event);
    }
}

// Newer SDKs (title 1) open with TIPC 0(u64 token) and abort unless the reply echoes it.
void INx2SyncptSession::Handshake(HLERequestContext& ctx) {
    TipcHandshake(ctx, "nx2:syncpt");
}

void INx2SyncptSession::GetCount(HLERequestContext& ctx) {
    LOG_WARNING(Service, "(STUBBED) nx2:syncpt TIPC 1, returning 32");
    TipcReplyWords(ctx, {32});
}

// From changes.patch: the counter is the bitwise NOT of the host1x syncpoint id.
void INx2SyncptSession::QueryCounter(HLERequestContext& ctx) {
    const u32 syncpoint = ~ctx.CommandBuffer()[2];
    const u64 value = syncpoint < HostSyncpoints
                          ? system.Host1x().GetSyncpointManager().GetGuestSyncpointValue(syncpoint)
                          : 0;
    LOG_DEBUG(Service, "nx2:syncpt 103 syncpoint={} value={:#x}", syncpoint, value);
    TipcReplyWords(ctx, {static_cast<u32>(value), static_cast<u32>(value >> 32), 0});
}

Kernel::KEvent* INx2SyncptSession::GetOrCreateSlotEvent(u32 slot, Result& out_result) {
    if (slot >= MaxSlots) {
        out_result = Kernel::ResultOutOfRange;
        return nullptr;
    }
    if (const auto it = m_events.find(slot); it != m_events.end()) {
        out_result = ResultSuccess;
        return it->second;
    }
    auto* const event = m_context.CreateEvent(fmt::format("nx2:syncpt:Slot{:x}", slot));
    if (event == nullptr) {
        out_result = Kernel::ResultOutOfResource;
        return nullptr;
    }
    m_events.emplace(slot, event);
    out_result = ResultSuccess;
    return event;
}

void INx2SyncptSession::GetSlotEvent(HLERequestContext& ctx) {
    const u32 slot = ctx.CommandBuffer()[2];
    LOG_WARNING(Service, "(STUBBED) nx2:syncpt TIPC 22 slot={:#x}, returning an event", slot);
    Result result = ResultSuccess;
    auto* const event = GetOrCreateSlotEvent(slot, result);
    if (event == nullptr) {
        IPC::ResponseBuilder rb{ctx, 2};
        rb.Push(result);
        return;
    }
    IPC::ResponseBuilder rb{ctx, 2, 1, 0};
    rb.Push(ResultSuccess);
    rb.PushCopyObjects(ctx, event->GetReadableEvent());
}

void INx2SyncptSession::RequestSlotEvent(HLERequestContext& ctx) {
    const auto* cmd_buf = ctx.CommandBuffer();
    const u32 slot = cmd_buf[2];
    const u32 syncpoint = ~cmd_buf[3];
    const u64 value = u64{cmd_buf[4]} | (u64{cmd_buf[5]} << 32);
    // nn::syncpt::sdk marshals SyncValueMode as a 1-byte u8 (strb into [TPIDRRO_EL0 + 0x18]),
    // leaving bytes 1..3 of cmd_buf[6] with stale TLS IPC buffer data.
    const u8 mode = DecodeNx2SyncptMode(cmd_buf[6]);
    if (!IsValidNx2SyncptMode(mode)) {
        LOG_ERROR(Service, "nx2:syncpt TIPC 201 invalid mode {} (raw {:#x})", mode, cmd_buf[6]);
        IPC::ResponseBuilder rb{ctx, 2};
        rb.PushRaw<u32>(Kernel::ResultInvalidEnumValue.raw);
        return;
    }
    LOG_DEBUG(Service, "nx2:syncpt TIPC 201 slot={:#x} syncpoint={} value={:#x} mode={}", slot,
              syncpoint, value, mode);
    Result result = ResultSuccess;
    auto* const event = GetOrCreateSlotEvent(slot, result);
    if (event == nullptr) {
        IPC::ResponseBuilder rb{ctx, 2};
        rb.PushRaw<u32>(result.raw);
        return;
    }
    if (syncpoint >= HostSyncpoints) {
        LOG_WARNING(Service, "nx2:syncpt TIPC 201 syncpoint {} out of range, signalling", syncpoint);
        event->Signal(system.Kernel());
        TipcReplyWords(ctx, {});
        return;
    }
    auto& request = m_requests[slot];
    Cancel(request);
    // A new request starts unsignalled. Slots are reused by different client objects: title 1's
    // movie player got slot 0 after NVN's fence waits had left it signalled, took that as a
    // decoded frame and aborted when the decoder had none.
    u64 gen{};
    {
        std::scoped_lock lk{m_shared->mutex};
        gen = ++request.generation;
        event->Clear(system.Kernel());
        request.syncpoint = syncpoint;
        request.pending = true;
    }
    auto& manager = system.Host1x().GetSyncpointManager();
    // The action runs on the GPU thread under the manager's lock, or inline if the value is
    // already reached.
    request.handle = manager.RegisterGuestAction(
        syncpoint, static_cast<u32>(value),
        [shared = m_shared, &kernel = system.Kernel(), &request, event, gen] {
            std::scoped_lock lk{shared->mutex};
            if (!shared->alive || request.generation != gen) {
                return;
            }
            request.pending = false;
            event->Signal(kernel);
        });
    TipcReplyWords(ctx, {});
}

void INx2SyncptSession::CancelSlotEvent(HLERequestContext& ctx) {
    const u32 slot = ctx.CommandBuffer()[2];
    LOG_DEBUG(Service, "nx2:syncpt TIPC 202 slot={:#x}", slot);
    Result result = ResultSuccess;
    auto* const event = GetOrCreateSlotEvent(slot, result);
    if (event == nullptr) {
        IPC::ResponseBuilder rb{ctx, 2};
        rb.PushRaw<u32>(result.raw);
        return;
    }
    if (auto it = m_requests.find(slot); it != m_requests.end()) {
        Cancel(it->second);
    }
    // nn::syncpt::sdk's cancel always waits on the slot's event after this reply, so a cancel
    // signals it like a completion, also when nothing was pending; the client rechecks the
    // counter (TIPC 103) itself. Title 1 hung forever there when the GPU thread ran a frame
    // behind (EDEN_NX2_FRAMES_AHEAD) and a mid-frame wait outlasted NvOsEventPool's 100 ms,
    // and its movie player cancels each slot before its first request: signalled only for
    // pending requests, the player never got to start a movie.
    event->Signal(system.Kernel());
    TipcReplyWords(ctx, {});
}

bool INx2SyncptSession::Cancel(SlotRequest& request) {
    if (request.pending.exchange(false)) {
        {
            std::scoped_lock lk{m_shared->mutex};
            ++request.generation;
        }
        system.Host1x().GetSyncpointManager().DeregisterGuestAction(request.syncpoint,
                                                                    request.handle);
        return true;
    }
    return false;
}

} // namespace Service
