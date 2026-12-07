// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include <algorithm>
#include <bit>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <span>
#include <stop_token>
#include <thread>
#include <utility>
#include <vector>

#include "common/alignment.h"
#include "common/div_ceil.h"
#include "common/settings.h"
#include "common/thread.h"
#include "core/core.h"
#include "core/device_memory.h"
#include "core/hle/kernel/k_event.h"
#include "core/hle/kernel/k_memory_manager.h"
#include "core/hle/kernel/k_page_group.h"
#include "core/hle/kernel/k_process.h"
#include "core/hle/kernel/k_readable_event.h"
#include "core/hle/kernel/k_system_resource.h"
#include "core/hle/kernel/k_thread.h"
#include "core/hle/kernel/kernel.h"
#include "core/hle/kernel/svc_results.h"
#include "core/hle/service/nvdrv/devices/nx2_stub_device.h"
#include "core/hle/service/nx2_gsv/gpu_session.h"
#include "core/memory.h"
#include "core/nx2_session_state.h"
#include "video_core/gpu.h"
#include "video_core/nx2.h"
#include "video_core/nx2_job_stats.h"
#include "video_core/nx2_knobs.h"
#include "video_core/renderer_base.h"

namespace Service {

INx2GpuSession::INx2GpuSession(Core::System& system_)
    : ServiceFramework{system_, "nx2:gpu"}, m_context{system_, "nx2:gpu"} {
    RegisterHandlersTipc({
        {0, &INx2GpuSession::Handshake, "Handshake"},
        {11, &INx2GpuSession::GetIdRange, "GetEventIdRange"},
        {12, &INx2GpuSession::GetIdEvent, "CreateEvent"},
        {21, &INx2GpuSession::Start, "RequestKUserWorkerSession"},
        {22, &INx2GpuSession::OpenSubSession, "GetKUserWorkerSession"},
        {33, &INx2GpuSession::GetCount33, "CreateGpuAddressSpace"},
        {41, &INx2GpuSession::CreateGraphicsDevice, "CreateGraphicsDevice"},
        {42, &INx2GpuSession::DestroyGraphicsDevice, "DestroyGraphicsDevice"},
        {201, &INx2GpuSession::GetUserPartition, "GetUserPartitionGpuAddress"},
        {202, &INx2GpuSession::GetGsvPartition, "GetGsvPartitionGpuAddress"},
        {203, &INx2GpuSession::GetVaRange, "GetVaRange"},
        {200, &INx2GpuSession::SynchronizeGpuAddressSpace, "SynchronizeGpuAddressSpace"},
        // KUserWorkerSession commands (22 hands out that session; this same object answers).
        {101, &INx2GpuSession::SubRegisterMemory, "CreateGpuMemory"},
        {102, &INx2GpuSession::SubDestroyMemory, "DestroyGpuMemory"},
        {171, &INx2GpuSession::StubReplyZeroed, "EnsureGpuMemoryComptags"},
        {172, &INx2GpuSession::StubReplyZeroed, "SetGpuMemoryDebugLabel"},
        {173, &INx2GpuSession::StubReplyZeroed, "ClearGpuMemoryDebugLabel"},
        {209, &INx2GpuSession::StubReplyZeroed, "SetGpuAddressSpaceDebugLabel"},
        {210, &INx2GpuSession::StubReplyZeroed, "ClearGpuAddressSpaceDebugLabel"},
        {211, &INx2GpuSession::SubSubmitJob, "NormalMapGpuMemory4K"},
        {212, &INx2GpuSession::SubModifyKind, "NormalModifyMemoryKind4K"},
        {213, &INx2GpuSession::SubUnmapJob, "NormalUnmapGpuMemory4K"},
        {214, &INx2GpuSession::SubCreateGpuOnlyRegion, "CreateSparseRegion"},
        {215, &INx2GpuSession::SubDestroySparseRegion, "DestroySparseRegion"},
        {216, &INx2GpuSession::SubSparseMap, "ExecuteSparseMapRequests"},
        // Firmware commands without a known meaning: zeroed replies.
        {23, &INx2GpuSession::StubReplyZeroed, "Unknown23"},
        {24, &INx2GpuSession::StubReplyZeroed, "Unknown24"},
        {25, &INx2GpuSession::StubReplyZeroed, "Unknown25"},
        {34, &INx2GpuSession::StubReplyZeroed, "Unknown34"},
        {51, &INx2GpuSession::StubReplyZeroed, "Unknown51"},
        {8001, &INx2GpuSession::StubReplyZeroed, "Unknown8001"},
        {8002, &INx2GpuSession::StubReplyZeroed, "Unknown8002"},
        {8003, &INx2GpuSession::StubReplyZeroed, "Unknown8003"},
        {8004, &INx2GpuSession::StubReplyZeroed, "Unknown8004"},
    });
    m_nx2_session = system.EnsureNx2Session();
    if (LazySparseRegions()) {
        if (const auto nx2_session = m_nx2_session.lock()) {
            nx2_session->SparseState().SetBacking(
                [this](u64 gpu_address, u64 size, const u8* data) {
                    BackSparseWrite(gpu_address, size, data);
                });
        }
    }
    m_cold_hint_thread = std::jthread{[this](std::stop_token stop) {
        Common::SetCurrentThreadName("nx2:ColdHint");
        Common::SetCurrentThreadPriority(Common::ThreadPriority::Low);
        std::unique_lock lk{m_cold_hint_mutex};
        while (!stop.stop_requested()) {
            if (m_cold_hint_cv.wait_for(lk, stop, std::chrono::seconds{30},
                                        [&stop] { return stop.stop_requested(); })) {
                break;
            }
            lk.unlock();
            HintColdBacking(stop);
            lk.lock();
        }
    }};
}

INx2GpuSession::~INx2GpuSession() {
    // Waits for a backing the GPU thread may be doing.
    if (const auto nx2_session = m_nx2_session.lock()) {
        nx2_session->SparseState().SetBacking({});
    }
    // The callbacks queued for the GPU thread must not run after this returns: let them run
    // now, while the session and its events are still there. The drain is only skipped once
    // the core shutdown began: the GPU thread is stopped then, before the services are
    // closed, so the queued callbacks never run at all. The frontend asks for a shutdown
    // much earlier, with the GPU thread still running: there the drain has to happen.
    if (!system.IsShuttingDown() || system.IsPoweredOn()) {
        DrainGpuCallbacks();
    }
    {
        // The callbacks queued for the GPU thread hold this state, not the session: mark it
        // dead under the lock they take, so none of them signals an event closed below.
        std::scoped_lock lk{m_callback_state->mutex};
        m_callback_state->alive = false;
        m_callback_state->events.fill(nullptr);
    }
    for (auto* event : m_events) {
        if (event != nullptr) {
            m_context.CloseEvent(event);
        }
    }
    // Stop the cold-hint worker before unmapping/closing the page groups it reads.
    m_cold_hint_thread.request_stop();
    if (m_cold_hint_thread.joinable()) {
        m_cold_hint_thread.join();
    }
    // The page groups the session owns: unmap and close them, so none of them leaks.
    FreeOwnedPageGroups();
}

// Lets the callbacks queued for the GPU thread run before the session is gone.
// Tegra::GPU::RunInOrder always executes on the GPU thread (even in non-async GPU mode), and
// Tegra::GPU does not expose whether that thread is stopped or unstarted. Check the stop token
// and shutdown state before queueing, then bound the wait to 5 s with stop-token early wake.
void INx2GpuSession::DrainGpuCallbacks() {
    const bool finished_or_aborted = Detail::WaitForGpuCallbackDrain(
        system.GetEmulationStopToken(), std::chrono::seconds{5},
        [&](std::function<void()> cb) { system.GPU().RunInOrder(std::move(cb)); },
        [&] { return system.IsShuttingDown() && !system.IsPoweredOn(); });
    if (!finished_or_aborted) {
        LOG_ERROR(Service, "nx2:gpu callbacks did not finish in time");
    }
}

void INx2GpuSession::Handshake(HLERequestContext& ctx) {
    TipcHandshake(ctx, "nx2:gpu");
}

Kernel::KEvent* INx2GpuSession::EventFor(u32 id) {
    id %= NumIds;
    if (m_events[id] == nullptr) {
        auto* const event = m_context.CreateEvent(fmt::format("nx2:gpu:Event{}", id));
        if (event == nullptr) {
            return nullptr;
        }
        m_events[id] = event;
        // The callbacks queued for the GPU thread signal the event through the shared state:
        // publish it there, so they never hold the session's event array.
        std::scoped_lock lk{m_callback_state->mutex};
        m_callback_state->events[id] = event;
    }
    return m_events[id];
}

void INx2GpuSession::GetIdRange(HLERequestContext& ctx) {
    LOG_WARNING(Service, "(STUBBED) nx2:gpu TIPC 11, returning [0, {}]", NumIds - 1);
    TipcReplyWords(ctx, {0, NumIds - 1});
}

void INx2GpuSession::GetIdEvent(HLERequestContext& ctx) {
    const u32 id = ctx.CommandBuffer()[2];
    LOG_WARNING(Service, "(STUBBED) nx2:gpu TIPC 12 id={}", id);
    auto* const event = EventFor(id);
    if (event == nullptr) {
        IPC::ResponseBuilder rb{ctx, 2};
        rb.Push(Kernel::ResultOutOfResource);
        return;
    }
    IPC::ResponseBuilder rb{ctx, 2, 1, 0};
    rb.Push(ResultSuccess);
    rb.PushCopyObjects(ctx, event->GetReadableEvent());
}

void INx2GpuSession::Start(HLERequestContext& ctx) {
    const u32 id = ctx.CommandBuffer()[2];
    LOG_WARNING(Service, "(STUBBED) nx2:gpu TIPC 21 id={}, signalling completion", id);
    auto* const event = EventFor(id);
    if (event == nullptr) {
        IPC::ResponseBuilder rb{ctx, 2};
        rb.Push(Kernel::ResultOutOfResource);
        return;
    }
    event->Signal(system.Kernel());
    IPC::ResponseBuilder rb{ctx, 2};
    rb.Push(ResultSuccess);
}

void INx2GpuSession::GetCount33(HLERequestContext& ctx) {
    LOG_WARNING(Service, "(STUBBED) nx2:gpu TIPC 33 [2]={:#x}, returning 1", ctx.CommandBuffer()[2]);
    TipcReplyWords(ctx, {1});
}

// Used by nn::gpu::sdk::CreateGpuAddressSpace: count = 1 followed by four (min, max) pairs
// (19-word / 0x13 TIPC reply). NVN reserves fixed VA from 0x8000000 up to 512 GiB, so report
// the inclusive range [0x8000000, 0xC000000000 - 1].
void INx2GpuSession::GetVaRange(HLERequestContext& ctx) {
    LOG_WARNING(Service, "(STUBBED) nx2:gpu TIPC 203 [2]={:#x}", ctx.CommandBuffer()[2]);
    constexpr u64 count = 1;
    constexpr u64 min_addr = Nx2GpuVaStart;
    constexpr u64 max_addr = Nx2GpuVaEnd - 1;
    TipcReplyWords(ctx, {static_cast<u32>(count), static_cast<u32>(count >> 32),
                         static_cast<u32>(min_addr), static_cast<u32>(min_addr >> 32),
                         static_cast<u32>(max_addr), static_cast<u32>(max_addr >> 32),
                         0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0});
}

void INx2GpuSession::SynchronizeGpuAddressSpace(HLERequestContext& ctx) {
    LOG_DEBUG(Service, "nx2:gpu TIPC 200 SynchronizeGpuAddressSpace");
    DrainGpuCallbacks();
    TipcReplyWords(ctx, {});
}

// Newer SDKs (title 1) query the address space's user and gsv partitions with 201/202(id):
// two u64s each, stored as the partition's inclusive min/max. Title 4 never needed the gsv
// partition, so it stays empty.
void INx2GpuSession::GetUserPartition(HLERequestContext& ctx) {
    LOG_WARNING(Service, "(STUBBED) nx2:gpu TIPC 201 [2]={:#x}", ctx.CommandBuffer()[2]);
    constexpr u64 min_addr = Nx2GpuVaStart;
    constexpr u64 max_addr = Nx2GpuVaEnd - 1;
    TipcReplyWords(ctx, {static_cast<u32>(min_addr), static_cast<u32>(min_addr >> 32),
                         static_cast<u32>(max_addr), static_cast<u32>(max_addr >> 32)});
}

// An empty partition is min = ~0, max = 0 (min > max). Fire Emblem: Fortune's Weave's SDK
// reads (0, 0) as a one-byte partition at address 0 and aborts in nn::gpu::sdk.
void INx2GpuSession::GetGsvPartition(HLERequestContext& ctx) {
    LOG_WARNING(Service, "(STUBBED) nx2:gpu TIPC 202 [2]={:#x}, empty", ctx.CommandBuffer()[2]);
    TipcReplyWords(ctx, {~0U, ~0U, 0, 0});
}

// Fire Emblem: Fortune's Weave: 41(name u64, flags u64, debug label u64) returns a device id
// that later NvRm calls name; 0 is not a valid id. Only flags 0 has been seen.
void INx2GpuSession::CreateGraphicsDevice(HLERequestContext& ctx) {
    const auto* b = ctx.CommandBuffer();
    const u64 name = u64{b[2]} | (u64{b[3]} << 32);
    const u64 flags = u64{b[4]} | (u64{b[5]} << 32);
    u32 id = 0;
    for (u32 candidate = 1; candidate < m_devices.size(); ++candidate) {
        if (!m_devices[candidate]) {
            m_devices[candidate] = true;
            id = candidate;
            break;
        }
    }
    LOG_INFO(Service, "nx2:gpu 41 create graphics device name={:#x} flags={:#x} -> id {}", name,
             flags, id);
    if (id != 0) {
        TipcReplyWords(ctx, {id});
    } else {
        IPC::ResponseBuilder rb{ctx, 2};
        rb.PushRaw<u32>(Kernel::ResultOutOfResource.raw);
    }
}

void INx2GpuSession::DestroyGraphicsDevice(HLERequestContext& ctx) {
    const u32 id = ctx.CommandBuffer()[2] & 0xff;
    const bool existed = id < m_devices.size() && std::exchange(m_devices[id], false);
    IPC::ResponseBuilder rb{ctx, 2};
    rb.Push(existed ? ResultSuccess : Kernel::ResultNotFound);
}

void INx2GpuSession::OpenSubSession(HLERequestContext& ctx) {
    // Served by this object so sub-session jobs can signal the per-id events.
    LOG_WARNING(Service, "(STUBBED) nx2:gpu TIPC 22, returning a sub-session on nx2:gpu");
    ReturnRawSession(system, ctx, std::static_pointer_cast<INx2GpuSession>(shared_from_this()));
}

// Sub 101: (start u64, last u64, flags...) after CreateGpuAccessibleMemory's svc 0x80.
void INx2GpuSession::SubRegisterMemory(HLERequestContext& ctx) {
    const VideoCommon::Nx2JobStats::Timer timer{VideoCommon::Nx2JobStats::Kind::Register};
    const auto* b = ctx.CommandBuffer();
    const u64 start = u64{b[2]} | (u64{b[3]} << 32);
    const u64 last = u64{b[4]} | (u64{b[5]} << 32);
    LOG_DEBUG(Service, "nx2:gpu sub 101 start={:#x} last={:#x} [6]={:#x} [7]={:#x}", start,
                last, b[6], b[7]);
    // The range must not run backwards and must lie inside the address space: the size is
    // last - start + 1, which underflows for a range that runs backwards.
    const auto* const process = ctx.GetThread().GetOwnerProcess();
    const auto& page_table = process->GetPageTable();
    const u64 space_start = GetInteger(page_table.GetAddressSpaceStart());
    const u64 space_end = space_start + page_table.GetAddressSpaceSize();
    if (!Nx2GpuMemoryRangeValid(start, last, space_start, space_end)) {
        LOG_ERROR(Service, "nx2:gpu 101 invalid range [{:#x}, {:#x}]", start, last);
        IPC::ResponseBuilder rb{ctx, 2};
        rb.PushRaw<u32>(Kernel::ResultInvalidAddress.raw);
        return;
    }
    const u64 size = last - start + 1;
    if (const auto nx2_session = Nx2Session()) {
        nx2_session->GpuMemoryRegistry().Register(start, size);
        // Two-page regions hold queue semaphores: GPU releases go to the second page, waits
        // read the first (see video_core/nx2.h).
        if (size == 0x2000) {
            nx2_session->SemaphoreRegions().Add(start);
            LOG_DEBUG(Service, "nx2:gpu semaphore page {:#x} mirrored to {:#x}",
                      start + 0x1000, start);
        }
    }
    // nn::gpu::sdk::CreateGpuAccessibleMemory stores word 3 of the reply as the
    // GpuMemoryHandle that later map jobs (211) name.
    const u32 handle = m_next_memory_handle++;
    m_memory[handle] = {start, size};
    TipcReplyWords(ctx, {handle});
}

// Jobs that complete through a job-slot event (word Slot of the request), like 211.
template <size_t Slot>
void INx2GpuSession::SubSlotJob(HLERequestContext& ctx) {
    const auto* w = ctx.CommandBuffer();
    LOG_DEBUG(Service, "(STUBBED) nx2:gpu {} words {:08x} slot={}", ctx.GetCommand(),
             fmt::join(std::span<const u32>{w + 2, 18}, " "), w[Slot]);
    if (auto* const event = EventFor(w[Slot]); event != nullptr) {
        event->Signal(system.Kernel());
    }
    IPC::ResponseBuilder rb{ctx, 2};
    rb.Push(ResultSuccess);
}

// Sub 211: job submission (nn::gpu::sdk job tracking). Word 2 is a constant id; word 17 is
// the job slot whose event (gpu TIPC 12) the SDK then waits on. Nothing runs here, so
// complete it at once.
void INx2GpuSession::SubSubmitJob(HLERequestContext& ctx) {
    const VideoCommon::Nx2JobStats::Timer timer{VideoCommon::Nx2JobStats::Kind::Map};
    const auto* cmd_buf = ctx.CommandBuffer();
    const u32 slot = cmd_buf[17];
    const u64 a = u64{cmd_buf[3]} | (u64{cmd_buf[4]} << 32);
    const u64 b = u64{cmd_buf[5]} | (u64{cmd_buf[6]} << 32);
    const u64 c = u64{cmd_buf[8]} | (u64{cmd_buf[9]} << 32);
    // Words 3-4: first GPU address, 5-6: last, 7: memory handle, 8-9: offset into it.
    const u32 handle = cmd_buf[7];
    LOG_DEBUG(Service, "nx2:gpu 211 map [{:#x}, {:#x}] handle={} offset={:#x} slot={}", a, b,
             handle, c, slot);
    Result result = ResultSuccess;
    if (const auto it = m_memory.find(handle); it != m_memory.end()) {
        // The range and the offset into the memory are the guest's: they must lie inside the
        // GPU address window and inside the memory, so that no size or offset wraps.
        result = ValidateNx2GpuMapRange(a, b);
        if (R_SUCCEEDED(result)) {
            const u64 size = b - a + 1;
            if (c > it->second.size || size > it->second.size - c) {
                LOG_ERROR(Service,
                         "nx2:gpu 211 range [{:#x}, {:#x}] does not fit memory {} (offset {:#x}, size {:#x})",
                         a, b, handle, c, size);
                result = Kernel::ResultInvalidSize;
            } else {
                // Also at the memory's own address: an earlier 213 may have unmapped the mapping
                // 101 made there.
                const u64 cpu = it->second.address + c;
                if (const auto nx2_session = Nx2Session()) {
                    nx2_session->GpuMemoryRegistry().MapAt(a, cpu, size);
                }
            }
        }
    } else {
        LOG_WARNING(Service, "nx2:gpu 211 map of unknown handle {}", handle);
        result = Kernel::ResultInvalidHandle;
    }
    if (R_FAILED(result)) {
        LOG_ERROR(Service, "nx2:gpu 211 invalid range [{:#x}, {:#x}] (result {:#x})", a, b,
                  result.raw);
    }
    // The job slot is signalled either way: the guest waits for it.
    if (auto* const event = EventFor(slot); event != nullptr) {
        event->Signal(system.Kernel());
    }
    IPC::ResponseBuilder rb{ctx, 2};
    rb.PushRaw<u32>(result.raw);
}

// Sub 212 (nn::gpu::sdk::NormalModifyMemoryKind4K, behind NvRmGpuMappingModify): word 2 the
// address space, 3-4 first GPU address, 5-6 last, 7 the wanted (compressible) kind, 8 the
// fallback kind, 9 a sync flag, 10 the job slot. The reply's word 3 is the kind applied. Kinds
// do not matter to the emulated GPU, so keep the mapping and report the wanted kind.
void INx2GpuSession::SubModifyKind(HLERequestContext& ctx) {
    const auto* w = ctx.CommandBuffer();
    const u64 first = u64{w[3]} | (u64{w[4]} << 32);
    const u64 last = u64{w[5]} | (u64{w[6]} << 32);
    const u32 kind = w[7] & 0xff;
    LOG_DEBUG(Service, "nx2:gpu 212 modify [{:#x}, {:#x}] kind={:#x} fallback={:#x} slot={}",
              first, last, kind, w[8] & 0xff, w[10]);
    if (auto* const event = EventFor(w[10]); event != nullptr) {
        event->Signal(system.Kernel());
    }
    TipcReplyWords(ctx, {kind});
}

// Sub 213: words 3-4 first GPU address, 5-6 last, job slot in word 8.
void INx2GpuSession::SubUnmapJob(HLERequestContext& ctx) {
    const VideoCommon::Nx2JobStats::Timer timer{VideoCommon::Nx2JobStats::Kind::Unmap};
    const auto* w = ctx.CommandBuffer();
    const u64 first = u64{w[3]} | (u64{w[4]} << 32);
    const u64 last = u64{w[5]} | (u64{w[6]} << 32);
    LOG_DEBUG(Service, "nx2:gpu 213 unmap [{:#x}, {:#x}] slot={}", first, last, w[8]);
    // The range is the guest's: an unmapped range must not carry a size that wraps.
    const Result validation = ValidateNx2GpuMapRange(first, last);
    if (R_FAILED(validation)) {
        LOG_ERROR(Service, "nx2:gpu 213 invalid range [{:#x}, {:#x}] (result {:#x})", first,
                  last, validation.raw);
        // The job slot is signalled either way: the guest waits for it.
        SignalAfterGpu(w[8]);
        IPC::ResponseBuilder rb{ctx, 2};
        rb.PushRaw<u32>(validation.raw);
        return;
    }
    if (const auto nx2_session = Nx2Session()) {
        nx2_session->GpuMemoryRegistry().Unmap(first, last - first + 1);
    }
    SignalAfterGpu(w[8]);
    IPC::ResponseBuilder rb{ctx, 2};
    rb.Push(ResultSuccess);
}

// Signals a job slot's event once the GPU thread has run everything queued so far, as the
// console's graphics server completes unmap jobs behind the submitted work.
void INx2GpuSession::SignalAfterGpu(u32 slot, bool release_memory) {
    const u32 id = slot % NumIds;
    EventFor(id); // creates the event and publishes it to the callback state
    // The callback may run after this session is gone: it holds the shared state, the
    // renderer and the kernel (all of which outlive the session), not the session itself.
    // The pointers are copied into the callback: nothing it holds refers to a local.
    auto* const renderer = &system.GPU().Renderer();
    auto* const kernel_ptr = &system.Kernel();
    const auto signal = [state = m_callback_state, kernel_ptr, id] {
        std::scoped_lock lk{state->mutex};
        if (!state->alive) {
            return;
        }
        if (auto* const event = state->events[id]; event != nullptr) {
            event->Signal(*kernel_ptr);
        }
    };
    system.GPU().RunInOrder([renderer, signal, release_memory] {
        if (release_memory) {
            renderer->ReadRasterizer()->SignalFence([signal] { signal(); }, true);
        } else {
            signal();
        }
    });
}

void INx2GpuSession::QueueBackingRelease(std::shared_ptr<std::atomic<bool>> done) {
    // The callback may run after this session is gone: it holds the renderer (which outlives
    // the session), not the session itself.
    auto* const renderer = &system.GPU().Renderer();
    system.GPU().RunInOrder([renderer, done = std::move(done)] {
        renderer->ReadRasterizer()->SignalFence(
            [done] { done->store(true, std::memory_order_release); }, true);
    });
}

// Sub 102: word 2 is the memory handle 101 returned, word 3 the job slot. The game frees the
// memory (svc 0x80 clears GPU access) and reuses it as ordinary heap right after, so nothing
// on the GPU side may keep it: drop the mapping 101 made at its own address.
void INx2GpuSession::SubDestroyMemory(HLERequestContext& ctx) {
    const VideoCommon::Nx2JobStats::Timer timer{VideoCommon::Nx2JobStats::Kind::Unmap};
    const auto* w = ctx.CommandBuffer();
    const u32 handle = w[2];
    if (const auto it = m_memory.find(handle); it != m_memory.end()) {
        const auto [address, size] = it->second;
        LOG_DEBUG(Service, "nx2:gpu 102 destroy handle={} [{:#x}, +{:#x}] slot={}", handle,
                  address, size, w[3]);
        if (const auto nx2_session = Nx2Session()) {
            if (size != 0) {
                nx2_session->GpuMemoryRegistry().Unmap(address, size);
            }
            if (size == 0x2000) {
                nx2_session->SemaphoreRegions().Remove(address);
            }
        }
        m_memory.erase(it);
    } else {
        LOG_WARNING(Service, "nx2:gpu 102 destroy of unknown handle {}", handle);
    }
    SignalAfterGpu(w[3], true);
    IPC::ResponseBuilder rb{ctx, 2};
    rb.Push(ResultSuccess);
}

// Sub 214: GPU-only memory [start, last] (words 3-6, job slot in word 11). The graphics
// server backs it itself: the client never maps anything there but renders into it (title 4
// keeps its render targets in six 300 MB regions at 0x81_0000_0000). Back each region with
// kernel memory placed in the process's alias code region and map that for the GPU.
void INx2GpuSession::SubCreateGpuOnlyRegion(HLERequestContext& ctx) {
    const auto* w = ctx.CommandBuffer();
    const u64 start = u64{w[3]} | (u64{w[4]} << 32);
    const u64 last = u64{w[5]} | (u64{w[6]} << 32);
    const u32 slot = w[11];
    LOG_DEBUG(Service, "nx2:gpu 214 words {:#x} {:#x} {:#x} {:#x} {:#x} {:#x} {:#x} {:#x} {:#x} {:#x} {:#x} {:#x}",
             w[1], w[2], w[3], w[4], w[5], w[6], w[7], w[8], w[9], w[10], w[11], w[12]);
    const Result validation = ValidateNx2GpuOnlyRegionRange(start, last);
    if (R_FAILED(validation)) {
        LOG_ERROR(Service, "nx2:gpu 214 invalid region [{:#x}, {:#x}] (result {:#x})", start,
                  last, validation.raw);
        IPC::ResponseBuilder rb{ctx, 2};
        rb.PushRaw<u32>(validation.raw);
        return;
    }
    const u64 size = last - start + 1;
    FreeReleasedRegions();
    const bool is_sparse = (w[7] & SparseRegionFlag) != 0;
    const bool use_lazy_sparse = is_sparse && LazySparseRegions();
    const bool use_lazy_gpu_only = !use_lazy_sparse && LazyGpuOnlyRegions();
    std::optional<MappedBacking> eager_backing;
    if (!use_lazy_sparse && !use_lazy_gpu_only) {
        eager_backing = AllocateGpuOnlyBacking(size, true, false);
    }
    {
        std::scoped_lock lk{m_region_mutex};
        if (!is_sparse) {
            m_gpu_only_ranges[start] = size; // kept out of 216, however it is backed
        }
        if (const auto existing = m_sparse_regions.find(start); existing != m_sparse_regions.end()) {
            const u64 old_size = existing->second.size;
            m_tile_bytes -= Core::Memory::YUZU_PAGESIZE *
                            static_cast<u64>(std::count(existing->second.tile_pages.begin(),
                                                        existing->second.tile_pages.end(), true));
            m_sparse_regions.erase(existing);
            if (const auto nx2_session = Nx2Session()) {
                nx2_session->SparseState().RegionDestroyed(start);
                nx2_session->GpuMemoryRegistry().DestroySparse(start, old_size);
            }
            if (old_size > 0) {
                ReleaseGpuOnlyRegionsInRange(start, start + old_size - 1);
            }
        }
        if (use_lazy_sparse) {
            // Title 1's terrain texture arrays and layer pools (170 MB-5.8 GB, mostly empty):
            // backed whole, they ran the pool dry and the later ones got no memory at all.
            // The region gets a device range of its own, unbacked pages read zero, and
            // BackSparseWrite gives a block memory before the GPU writes into it.
            m_sparse_regions[start] = {
                .size = size,
                .blocks = std::vector<u8>(Common::DivCeil(size, SparseBlockSize)),
            };
            if (const auto nx2_session = Nx2Session()) {
                nx2_session->GpuMemoryRegistry().CreateSparse(start, size);
                nx2_session->SparseState().RegionCreated(start, size, SparseBlockSize);
                nx2_session->SparseState().AddSpan(start, size);
            }
            LOG_INFO(Service, "nx2:gpu 214 sparse region [{:#x}, {:#x}] backed as the GPU writes it",
                     start, last);
        } else if (use_lazy_gpu_only) {
            // The rest is written by the host GPU, not through guest memory (title 1's and
            // title 4's render targets, 285-300 MB regions): like a sparse region it gets a
            // device range of its own and memory per block only when something writes guest
            // memory there (downloads, copies). The texture cache sees ordinary memory.
            m_sparse_regions[start] = {
                .gpu_only = true,
                .size = size,
                .blocks = std::vector<u8>(Common::DivCeil(size, SparseBlockSize)),
            };
            if (const auto nx2_session = Nx2Session()) {
                nx2_session->GpuMemoryRegistry().CreateSparse(start, size);
                nx2_session->SparseState().AddSpan(start, size);
            }
            LOG_INFO(Service, "nx2:gpu 214 GPU-only region [{:#x}, {:#x}] backed as it is written",
                     start, last);
        } else if (eager_backing) {
            const u64 address = eager_backing->address;
            RegisterGpuOnlyBacking(start, std::move(*eager_backing));
            if (const auto nx2_session = Nx2Session()) {
                nx2_session->GpuMemoryRegistry().MapAt(start, address, size);
            }
            LOG_INFO(Service, "nx2:gpu 214 GPU-only region [{:#x}, {:#x}] backed at {:#x} "
                              "({} MiB of GPU-only memory in use, peak {} MiB)",
                     start, last, address, m_gpu_only_bytes >> 20, m_gpu_only_peak >> 20);
        }
    }
    if (auto* const event = EventFor(slot); event != nullptr) {
        event->Signal(system.Kernel());
    }
    IPC::ResponseBuilder rb{ctx, 2};
    rb.Push(ResultSuccess);
}

// Sub 215 (nn::gpu::sdk::DestroySparseRegion): words 3-6 the range, word 8 the job slot, like
// 213. Drop the GPU mapping, then the backing 214 added: its SMMU mapping (in GPU-thread
// order) and, once the GPU thread is past that, its pages. Kept allocated, title 1 ran the
// pool dry within minutes and later regions had no memory at all (GPU writes to them lost).
void INx2GpuSession::SubDestroySparseRegion(HLERequestContext& ctx) {
    const auto* w = ctx.CommandBuffer();
    const u64 first = u64{w[3]} | (u64{w[4]} << 32);
    const u64 last = u64{w[5]} | (u64{w[6]} << 32);
    LOG_DEBUG(Service, "nx2:gpu 215 destroy sparse region [{:#x}, {:#x}] words {:#x} {:#x} {:#x} {:#x}",
             first, last, w[1], w[2], w[7], w[8]);
    const Result validation = ValidateNx2GpuMapRange(first, last);
    if (R_FAILED(validation)) {
        LOG_ERROR(Service, "nx2:gpu 215 invalid range [{:#x}, {:#x}] (result {:#x})", first,
                  last, validation.raw);
        SignalAfterGpu(w[8]);
        IPC::ResponseBuilder rb{ctx, 2};
        rb.PushRaw<u32>(validation.raw);
        return;
    }
    FreeReleasedRegions();
    std::scoped_lock lk{m_region_mutex};
    if (m_gpu_only_ranges.erase(first) != 0) {
        DropGpuOnlyTiles(first, last - first + 1, false);
        m_shared_regions.erase(first);
        std::erase_if(m_shared_memory, [first](const auto& entry) { return entry.second == first; });
    }
    if (const auto region = m_sparse_regions.find(first); region != m_sparse_regions.end()) {
        m_tile_bytes -= Core::Memory::YUZU_PAGESIZE *
                        static_cast<u64>(std::count(region->second.tile_pages.begin(),
                                                    region->second.tile_pages.end(), true));
        m_sparse_regions.erase(region);
        if (const auto nx2_session = Nx2Session()) {
            nx2_session->SparseState().RegionDestroyed(first);
            nx2_session->GpuMemoryRegistry().DestroySparse(first, last - first + 1);
        }
    } else {
        if (const auto nx2_session = Nx2Session()) {
            nx2_session->GpuMemoryRegistry().Unmap(first, last - first + 1);
        }
    }
    // The region's backing: all of it, or the blocks a sparse region got as it was written.
    ReleaseGpuOnlyRegionsInRange(first, last);
    SignalAfterGpu(w[8]);
    IPC::ResponseBuilder rb{ctx, 2};
    rb.Push(ResultSuccess);
}

void INx2GpuSession::ReleaseGpuOnlyRegionsInRange(u64 first, u64 last) {
    std::shared_ptr<std::atomic<bool>> done;
    for (auto region = m_gpu_only_regions.lower_bound(first);
         region != m_gpu_only_regions.end() && region->first <= last;) {
        if (region->first + region->second.size - 1 > last) {
            ++region;
            continue;
        }
        if (const auto nx2_session = Nx2Session()) {
            nx2_session->GpuMemoryRegistry().ReleaseBacking(
                region->second.cpu_address, region->second.size);
        }
        if (!done) {
            done = std::make_shared<std::atomic<bool>>(false);
        }
        m_released_regions.push_back({std::move(region->second), done});
        region = m_gpu_only_regions.erase(region);
    }
    if (done) {
        QueueBackingRelease(done);
    }
}

// Sub 216 (nn::gpu::sdk::ExecuteSparseMapRequests, behind nvnMemoryPoolMapVirtual and NvRm's
// remap): an A buffer of SparseMapRequests and a B buffer that gets the kind applied to each;
// word 8-9 is 1, 10 the address space, 11-12 the request size (40), 13 a sync flag, 14 the job
// slot. The reply is the number of requests done. This is how the game commits and releases
// its sparse texture tiles: a map points a tile at its own memory (sub 101), an unmap makes it
// read zero again. A region the game maps tiles into needs no memory of its own.
void INx2GpuSession::SubSparseMap(HLERequestContext& ctx) {
    const auto* w = ctx.CommandBuffer();
    const u32 slot = w[14];
    const auto data = ctx.BufferDescriptorA().empty() ? std::span<const u8>{} : ctx.ReadBufferA(0);
    const size_t count = data.size() / sizeof(SparseMapRequest);
    std::vector<u8> kinds(count);
    FreeReleasedRegions();
    {
        std::scoped_lock lk{m_region_mutex};
        ++m_tile_calls;
        for (size_t i = 0; i < count; ++i) {
            SparseMapRequest request;
            std::memcpy(&request, data.data() + i * sizeof(SparseMapRequest), sizeof(request));
            kinds[i] = request.kind;
            ApplySparseMapRequest(request);
        }
        // The first request, then at most every 30 s.
        const auto now = std::chrono::steady_clock::now();
        if (count != 0 && (m_tile_requests == count ||
                           now - m_tile_log_time >= std::chrono::seconds{30})) {
            m_tile_log_time = now;
            LOG_INFO(Service, "nx2:gpu 216: {} calls, {} maps, {} unmaps; {} MiB of sparse tiles "
                              "and {} MiB in GPU-only regions mapped, {} maps into regions that "
                              "keep their own memory left out; {} MiB of sparse blocks backed, {} "
                              "MiB released",
                     m_tile_calls, m_tile_maps, m_tile_unmaps, m_tile_bytes >> 20,
                     m_gpu_only_tile_bytes >> 20, m_tile_kept, m_sparse_backed_bytes >> 20,
                     m_sparse_released_bytes >> 20);
        }
    }
    if (!ctx.BufferDescriptorB().empty() && count != 0) {
        ctx.WriteBufferB(kinds.data(), kinds.size(), 0);
    }
    SignalAfterGpu(slot);
    TipcReplyWords(ctx, {static_cast<u32>(count), static_cast<u32>(u64{count} >> 32)});
}

bool INx2GpuSession::IsAllZero(const u8* data, size_t size) {
    size_t i = 0;
    for (; i + sizeof(u64) <= size; i += sizeof(u64)) {
        u64 word;
        std::memcpy(&word, data + i, sizeof(word));
        if (word != 0) {
            return false;
        }
    }
    for (; i < size; ++i) {
        if (data[i] != 0) {
            return false;
        }
    }
    return true;
}

// Returns the pages of destroyed regions the GPU thread is done with to the kernel. The
// region's bytes are counted until here: this is the one place where a released region
// stops being counted.
void INx2GpuSession::FreeReleasedRegions() {
    std::vector<ReleasedRegion> ready;
    {
        std::scoped_lock lk{m_region_mutex};
        for (auto it = m_released_regions.begin(); it != m_released_regions.end();) {
            if (it->done && it->done->load(std::memory_order_acquire)) {
                ready.push_back(std::move(*it));
                it = m_released_regions.erase(it);
            } else {
                ++it;
            }
        }
    }
    if (ready.empty()) {
        return;
    }
    auto* const process = system.ApplicationProcess();
    for (auto& released : ready) {
        auto& region = released.region;
        if (process != nullptr &&
            R_FAILED(process->GetPageTable().UnmapPageGroup(
                region.cpu_address, *region.pages, Kernel::KMemoryState::IoMemory))) {
            // Still mapped: keep the region, its page group and its bytes, and try again
            // later. Erasing it here dropped the page group (and its pages) without
            // unmapping them, and left the byte count naming memory that was gone.
            LOG_ERROR(Service, "nx2:gpu could not unmap GPU-only backing {:#x}+{:#x}",
                      region.cpu_address, region.size);
            std::scoped_lock lk{m_region_mutex};
            m_released_regions.push_back(std::move(released));
            continue;
        }
        region.pages->Close(system.Kernel());
        std::scoped_lock lk{m_region_mutex};
        m_gpu_only_bytes -= (std::min)(m_gpu_only_bytes, region.size);
    }
}

// Unmaps and closes every page group the session still owns, so none of them leaks and the
// byte count names memory that is really gone. Needs the region lock: the cold hint thread
// reads the regions too. Every region is counted (see m_gpu_only_bytes), so the count is
// brought back to zero here; the clamp only keeps a wrong count from wrapping around.
void INx2GpuSession::FreeOwnedPageGroups() {
    std::scoped_lock lk{m_region_mutex};
    auto* const process = system.ApplicationProcess();
    auto close_region = [process, this](GpuOnlyRegion& backing) {
        if (backing.pages == nullptr) {
            return;
        }
        if (process != nullptr &&
            R_FAILED(process->GetPageTable().UnmapPageGroup(
                backing.cpu_address, *backing.pages, Kernel::KMemoryState::IoMemory))) {
            // The pages still go back to the pool: the session is going away and the
            // process may be on its way out with it.
            LOG_ERROR(Service, "nx2:gpu could not unmap GPU-only backing {:#x}+{:#x}",
                      backing.cpu_address, backing.size);
        }
        backing.pages->Close(system.Kernel());
        m_gpu_only_bytes -= (std::min)(m_gpu_only_bytes, backing.size);
    };
    for (auto& entry : m_gpu_only_regions) {
        close_region(entry.second);
    }
    m_gpu_only_regions.clear();
    for (auto& released : m_released_regions) {
        close_region(released.region);
    }
    m_released_regions.clear();
}

// Allocates kernel memory and maps it in the alias code region. Touches no region state, so
// it needs no lock: the GPU back thread calls it without m_region_mutex, because mapping can
// wait on the guest page table lock and a guest thread holding that lock must not be stalled
// behind a host mutex the service thread is waiting for.
std::optional<INx2GpuSession::MappedBacking> INx2GpuSession::AllocateGpuOnlyBacking(u64 size, bool log_failure, bool clear) {
    using Core::Memory::YUZU_PAGESIZE;
    auto& kernel_core = system.Kernel();
    auto* const process = system.ApplicationProcess();
    if (process == nullptr) {
        return std::nullopt;
    }
    auto pg = std::make_unique<Kernel::KPageGroup>(
        kernel_core, std::addressof(kernel_core.GetSystemSystemResource().GetBlockInfoManager()));
    // The graphics server's own memory, not the application's: taken from the application
    // pool, title 4's six regions left it 1.8 GB less than the kernel reports to it. Not
    // cleared: the GPU writes these before reading them, and touching 300 MB would commit it
    // on the host.
    if (R_FAILED(kernel_core.MemoryManager().AllocateAndOpen(
            pg.get(), size / YUZU_PAGESIZE,
            Kernel::KMemoryManager::EncodeOption(Kernel::KMemoryManager::Pool::SystemNonSecure,
                                                 Kernel::KMemoryManager::Direction::FromBack)))) {
        if (log_failure) {
            LOG_ERROR(Service, "nx2:gpu 214 could not allocate {:#x} bytes", size);
        }
        return std::nullopt;
    }
    if (clear) {
        // Cheap for memory that's still zero (most of it): only reused pages get cleared.
        for (const auto& block : *pg) {
            system.DeviceMemory().buffer.ClearBackingRegion(
                GetInteger(block.GetAddress()) - Core::DramMemoryMap::Base, block.GetSize(), 0);
        }
    }
    auto& page_table = process->GetPageTable();
    const u64 region_start = GetInteger(page_table.GetAliasCodeRegionStart());
    const u64 region_size = page_table.GetAliasCodeRegionSize();
    constexpr u64 Alignment = 0x200000; // 2 MiB
    // From where the last backing went (sparse regions back hundreds of blocks), then wrapping.
    const u64 slots = region_size / Alignment;
    for (u64 i = 0; i < slots; ++i) {
        const u64 offset = ((m_alias_hint.load(std::memory_order_relaxed) + i) % slots) * Alignment;
        if (offset + size > region_size) {
            continue;
        }
        const Common::ProcessAddress address{region_start + offset};
        if (R_SUCCEEDED(page_table.MapPageGroup(address, *pg, Kernel::KMemoryState::IoMemory,
                                                Kernel::KMemoryPermission::UserReadWrite))) {
            m_alias_hint.store((offset + Common::AlignUp(size, Alignment)) / Alignment,
                               std::memory_order_relaxed);
            return MappedBacking{GetInteger(address), size, std::move(pg)};
        }
    }
    LOG_ERROR(Service, "nx2:gpu 214 no room for {:#x} bytes in the alias code region "
                       "[{:#x}, +{:#x})", size, region_start, region_size);
    pg->Close(kernel_core);
    return std::nullopt;
}

// Records a mapped backing for the region at gpu_address. Needs m_region_mutex.
void INx2GpuSession::RegisterGpuOnlyBacking(u64 gpu_address, MappedBacking&& backing) {
    // A title may create the same region again from the same start with a different size
    // (Mario Kart World walks 300 MB -> 600 MB -> 1 GB on the same address). Overwriting the
    // entry used to drop the previous mapping without undoing it: the backing stayed mapped
    // in the alias code region and its pages never went back to the pool, so the GPU-only
    // total grew without bound (250 MiB -> 6.5 GiB in one session) until the process died.
    // Release the old backing the same way 215 does, i.e. only once the GPU thread is past it.
    // Its bytes stay counted until the region is unmapped (FreeReleasedRegions), like every
    // other region that waits for the GPU thread.
    if (const auto it = m_gpu_only_regions.find(gpu_address); it != m_gpu_only_regions.end()) {
        if (const auto nx2_session = Nx2Session()) {
            nx2_session->GpuMemoryRegistry().Unmap(gpu_address, it->second.size);
            nx2_session->GpuMemoryRegistry().ReleaseBacking(it->second.cpu_address,
                                                            it->second.size);
        }
        auto done = std::make_shared<std::atomic<bool>>(false);
        QueueBackingRelease(done);
        m_released_regions.push_back({std::move(it->second), done});
        m_gpu_only_regions.erase(it);
    }
    m_gpu_only_regions[gpu_address] = {backing.address, backing.size, std::move(backing.pages)};
    m_gpu_only_bytes += backing.size;
    m_gpu_only_peak = (std::max)(m_gpu_only_peak, m_gpu_only_bytes);
}

// Runs before a GPU-side write that may land in a sparse region (Tegra::Nx2BackSparseWrite,
// usually on the GPU thread): the blocks the write touches get memory, cleared, behind the
// region's device pages. The GPU mapping stays as it is, so the images over the region keep
// their storage and only see the write.
void INx2GpuSession::BackSparseWrite(u64 gpu_address, u64 size, const u8* data) {
    const auto nx2_session = m_nx2_session.lock();
    if (!nx2_session) {
        return;
    }
    struct Pending {
        u64 region;
        u64 block;
    };
    std::vector<Pending> todo;
    const u64 end = gpu_address + size;
    // Calls fn(region_start, region, first_block, last_block) for each region the write touches.
    auto for_regions = [&](auto&& fn) {
        auto it = m_sparse_regions.upper_bound(gpu_address);
        if (it != m_sparse_regions.begin()) {
            --it;
        }
        for (; it != m_sparse_regions.end() && it->first < end; ++it) {
            auto& [start, region] = *it;
            if (start + region.size <= gpu_address) {
                continue;
            }
            fn(start, region, ((std::max)(gpu_address, start) - start) / SparseBlockSize,
               ((std::min)(end, start + region.size) - 1 - start) / SparseBlockSize);
        }
    };
    bool waits_for_other = false;
    u64 zero_bytes = 0;
    {
        std::unique_lock lk{m_region_mutex};
        for_regions([&](u64 start, SparseRegion& region, u64 first, u64 last) {
            for (u64 block = first; block <= last; ++block) {
                if (region.blocks[block] == BlockEmpty && region.tiles) {
                    // The write lands in the game's own memory (a tile it mapped) or nowhere;
                    // the texture cache only learns that the block has contents now.
                    region.blocks[block] = BlockWritten;
                    nx2_session->SparseState().BlockWritten(start, block);
                } else if (region.blocks[block] == BlockEmpty) {
                    // Zeros over a block nobody wrote change nothing: it reads zero without
                    // memory. Title 1 clears ~1 GB of them at boot.
                    const u64 block_begin = start + block * SparseBlockSize;
                    const u64 write_begin = (std::max)(gpu_address, block_begin);
                    const u64 write_end = (std::min)(
                        {end, block_begin + SparseBlockSize, start + region.size});
                    if (data != nullptr &&
                        IsAllZero(data + (write_begin - gpu_address), write_end - write_begin) &&
                        !nx2_session->SparseState().BlockIsWritten(start, block)) {
                        zero_bytes += write_end - write_begin;
                        continue;
                    }
                    region.blocks[block] = BlockPending;
                    todo.push_back({start, block});
                } else if (region.blocks[block] == BlockPending) {
                    waits_for_other = true;
                }
            }
        });
    }
    if (zero_bytes != 0) {
        std::scoped_lock lk{m_region_mutex};
        const u64 before = m_sparse_zero_bytes;
        m_sparse_zero_bytes += zero_bytes;
        if (before == 0 || (before >> 28) != (m_sparse_zero_bytes >> 28)) {
            LOG_INFO(Service, "nx2:gpu {} MiB of zeros over unwritten sparse blocks left out "
                              "(they read zero without memory)",
                     m_sparse_zero_bytes >> 20);
        }
    }
    // Allocating and mapping happens outside the lock (see AllocateGpuOnlyBacking).
    for (const auto& [start, block] : todo) {
        u64 block_size = SparseBlockSize;
        {
            std::scoped_lock lk{m_region_mutex};
            const auto it = m_sparse_regions.find(start);
            if (it != m_sparse_regions.end()) {
                block_size = (std::min)(SparseBlockSize, it->second.size - block * SparseBlockSize);
            }
        }
        auto backing = AllocateGpuOnlyBacking(block_size, false, true);
        bool stale = false;
        {
            std::scoped_lock lk{m_region_mutex};
            const auto it = m_sparse_regions.find(start);
            if (it == m_sparse_regions.end() || block >= it->second.blocks.size()) {
                stale = true; // the region was destroyed while its block was being backed
            } else if (it->second.tiles) {
                // The game started mapping its tiles there meanwhile (216): no block.
                stale = true;
                it->second.blocks[block] = BlockWritten;
                nx2_session->SparseState().BlockWritten(start, block);
            } else if (!backing) {
                auto& region = it->second;
                region.blocks[block] = BlockFailed; // out of memory: not again for every write
                if (!region.warned) {
                    region.warned = true;
                    LOG_WARNING(Service, "nx2:gpu sparse region at {:#x}: pool exhausted, GPU writes "
                                         "to its unbacked blocks are dropped",
                                start);
                }
            } else {
                const u64 block_address = start + block * SparseBlockSize;
                const u64 address = backing->address;
                it->second.blocks[block] = BlockBacked;
                RegisterGpuOnlyBacking(block_address, std::move(*backing));
                nx2_session->GpuMemoryRegistry().BackSparse(block_address, address,
                                                            block_size);
                nx2_session->SparseState().BlockWritten(start, block);
                m_sparse_backed_bytes += block_size;
                if (++m_sparse_blocks == 1 || (m_sparse_blocks % 64) == 0) {
                    LOG_INFO(Service, "nx2:gpu {} sparse blocks backed ({} MiB); {} MiB of GPU-only "
                                      "memory in use, peak {} MiB",
                             m_sparse_blocks, m_sparse_backed_bytes >> 20, m_gpu_only_bytes >> 20,
                             m_gpu_only_peak >> 20);
                }
            }
        }
        m_region_cv.notify_all();
        if (stale && backing) {
            // Never handed to the GPU: unmap and free right away.
            if (auto* const process = system.ApplicationProcess(); process != nullptr) {
                process->GetPageTable().UnmapPageGroup(Common::ProcessAddress{backing->address},
                                                       *backing->pages,
                                                       Kernel::KMemoryState::IoMemory);
            }
            backing->pages->Close(system.Kernel());
        }
    }
    if (waits_for_other) {
        // Another thread is backing a block this write needs: wait until it is done.
        std::unique_lock lk{m_region_mutex};
        m_region_cv.wait(lk, [&] {
            bool pending = false;
            for_regions([&](u64, SparseRegion& region, u64 first, u64 last) {
                for (u64 block = first; block <= last; ++block) {
                    pending |= region.blocks[block] == BlockPending;
                }
            });
            return !pending;
        });
    }
}

// EDEN_NX2_SPARSE_LAZY=0 backs sparse regions whole, as before.
bool INx2GpuSession::LazySparseRegions() {
    static const bool lazy = [] {
        const char* value = std::getenv("EDEN_NX2_SPARSE_LAZY");
        return value == nullptr || value[0] != '0';
    }();
    return lazy;
}

// EDEN_NX2_GPU_ONLY_LAZY=0 backs GPU-only regions whole, as before.
bool INx2GpuSession::LazyGpuOnlyRegions() {
    static const bool lazy = [] {
        const char* value = std::getenv("EDEN_NX2_GPU_ONLY_LAZY");
        return value == nullptr || value[0] != '0';
    }();
    return lazy;
}

void INx2GpuSession::ApplySparseMapRequest(const SparseMapRequest& request) {
    ++m_tile_requests;
    if (request.size == 0) {
        return;
    }
    const u64 gpu_address = request.gpu_address;
    const u64 size = request.size;
    if (size - 1 > std::numeric_limits<u64>::max() - gpu_address ||
        R_FAILED(ValidateNx2GpuMapRange(gpu_address, gpu_address + size - 1))) {
        LOG_WARNING(Service, "nx2:gpu 216 [{:#x}, +{:#x}] is outside the valid GPU map range",
                    gpu_address, size);
        return;
    }
    const auto nx2_session = Nx2Session();
    if (!nx2_session) {
        return;
    }
    auto& registry = nx2_session->GpuMemoryRegistry();
    auto it = m_sparse_regions.upper_bound(gpu_address);
    SparseRegion* region = nullptr;
    u64 start = 0;
    if (it != m_sparse_regions.begin()) {
        --it;
        if (size <= it->second.size && gpu_address - it->first <= it->second.size - size) {
            start = it->first;
            region = &it->second;
        }
    }
    if (const auto gpu_only = GpuOnlyRegionOf(gpu_address, size);
        gpu_only && region == nullptr) {
        ApplyGpuOnlyRequest(*gpu_only, request);
        return;
    }
    if (request.memory_handle == 0) {
        ++m_tile_unmaps;
        LOG_DEBUG(Service, "nx2:gpu 216 unmap [{:#x}, +{:#x}]", gpu_address, size);
        if (region != nullptr) {
            nx2_session->SparseState().TilesMapped(start, gpu_address - start, size, false);
            registry.MapSparseTile(gpu_address, 0, size);
            MarkTiles(*region, gpu_address - start, size, false);
        } else {
            registry.Unmap(gpu_address, size);
        }
        return;
    }
    ++m_tile_maps;
    const auto memory = m_memory.find(request.memory_handle);
    if (memory == m_memory.end() || request.offset > memory->second.size || size > memory->second.size - request.offset) {
        LOG_WARNING(Service, "nx2:gpu 216 map [{:#x}, +{:#x}] of unknown memory {} offset {:#x}",
                    gpu_address, size, request.memory_handle, request.offset);
        return;
    }
    const u64 cpu_address = memory->second.address + request.offset;
    LOG_DEBUG(Service, "nx2:gpu 216 map [{:#x}, +{:#x}] -> memory {} offset {:#x} kind {:#x}",
              gpu_address, size, request.memory_handle, request.offset, request.kind);
    if (region == nullptr) {
        registry.MapAt(gpu_address, cpu_address, size);
        return;
    }
    if (!region->tiles) {
        StartTiles(start, *region);
    }
    // The game's memory already holds what the tile shows (title 1 fills nine world-sized
    // masks, R8/RG16/R16 at 8192-16384 texels, in its own memory before mapping them): the
    // blocks count as written, so the texture cache gives the images over them memory and
    // loads them. Left unwritten, those images read zero and the static world was unlit.
    const u64 first_block = (gpu_address - start) / SparseBlockSize;
    const u64 last_block = (gpu_address + size - 1 - start) / SparseBlockSize;
    for (u64 block = first_block; block <= last_block; ++block) {
        if (region->blocks[block] == BlockEmpty) {
            region->blocks[block] = BlockWritten;
        }
        nx2_session->SparseState().BlockWritten(start, block);
    }
    nx2_session->SparseState().TilesMapped(start, gpu_address - start, size, true);
    registry.MapSparseTile(gpu_address, cpu_address, size);
    MarkTiles(*region, gpu_address - start, size, true);
}

// Start of the region 214 made without the sparse flag that holds the range (by its flags,
// not by how it is backed).
std::optional<u64> INx2GpuSession::GpuOnlyRegionOf(u64 gpu_address, u64 size) const {
    auto it = m_gpu_only_ranges.upper_bound(gpu_address);
    if (it == m_gpu_only_ranges.begin()) {
        return std::nullopt;
    }
    --it;
    if (size > it->second || gpu_address - it->first > it->second - size) {
        return std::nullopt;
    }
    return it->first;
}

// 216 into a GPU-only region: render targets, and with remap support also some texture arrays
// (title 1: 5.8 GB and 1.4 GB). The game backs those with its own memory too, which it fills
// through its own address, so a map points the range at that memory the way 211 does: both
// addresses reach the same device pages and the texture cache sees the writes. (Re-pointing the
// region's own device pages instead, as for sparse tiles, left the arrays stale: black terrain.)
// Left alone:
// - Regions whose memory the game shares with another GPU-only region (render targets): the
//   texture cache would flush and re-upload such overlapping render targets every frame. All of
//   a group keep the memory 214 gave them.
// Lazily backed regions take the sparse-tile path above once explicit backing is supplied.
void INx2GpuSession::ApplyGpuOnlyRequest(u64 region, const SparseMapRequest& request) {
    const auto nx2_session = Nx2Session();
    if (!nx2_session) {
        return;
    }
    auto& registry = nx2_session->GpuMemoryRegistry();
    const u64 gpu_address = request.gpu_address;
    const u64 size = request.size;
    if (request.memory_handle == 0) {
        ++m_tile_unmaps;
        DropGpuOnlyTiles(gpu_address, size, true);
        return;
    }
    ++m_tile_maps;
    if (m_sparse_regions.contains(region)) {
        ++m_tile_kept;
        return;
    }
    if (m_shared_regions.contains(region)) {
        m_shared_memory[{request.memory_handle, request.offset}] = region;
        ++m_tile_kept;
        return;
    }
    const auto memory = m_memory.find(request.memory_handle);
    if (memory == m_memory.end() || request.offset > memory->second.size || size > memory->second.size - request.offset) {
        LOG_WARNING(Service, "nx2:gpu 216 map [{:#x}, +{:#x}] of unknown memory {} offset {:#x}",
                    gpu_address, size, request.memory_handle, request.offset);
        return;
    }
    if (const auto other = RegionSharing(request.memory_handle, request.offset, size, region)) {
        ++m_tile_kept;
        for (const u64 shared : {region, *other}) {
            if (m_shared_regions.insert(shared).second) {
                const auto range = m_gpu_only_ranges.find(shared);
                if (range != m_gpu_only_ranges.end()) {
                    DropGpuOnlyTiles(shared, range->second, true);
                }
                LOG_INFO(Service, "nx2:gpu GPU-only region at {:#x} shares memory with another: "
                                  "it keeps its own",
                         shared);
            }
        }
        return;
    }
    DropGpuOnlyTiles(gpu_address, size, false);
    registry.MapAt(gpu_address, memory->second.address + request.offset, size);
    m_gpu_only_tiles[gpu_address] = {size, region, request.memory_handle, request.offset};
    m_gpu_only_memory[{request.memory_handle, request.offset}] = {request.offset + size, region};
    m_gpu_only_tile_max = (std::max)(m_gpu_only_tile_max, size);
    m_gpu_only_tile_bytes += size;
}

// Another GPU-only region whose tiles hold any of [offset, +size) of the memory, if one does.
std::optional<u64> INx2GpuSession::RegionSharing(u32 handle, u64 offset, u64 size, u64 region) const {
    auto it = m_gpu_only_memory.lower_bound({handle, offset + size});
    while (it != m_gpu_only_memory.begin()) {
        --it;
        const auto& [key, value] = *it;
        const auto& [end, owner] = value;
        if (key.first != handle || key.second + m_gpu_only_tile_max <= offset) {
            break;
        }
        if (end > offset && owner != region) {
            return owner;
        }
    }
    // Regions that already keep their own memory record no tiles: compare with their requests.
    if (const auto kept = m_shared_memory.find({handle, offset}); kept != m_shared_memory.end() &&
                                                                 kept->second != region) {
        return kept->second;
    }
    return std::nullopt;
}

// The memory 214 gave a GPU-only region at [gpu_address, +size), when it was backed whole.
std::optional<u64> INx2GpuSession::OwnBackingOf(u64 gpu_address, u64 size) const {
    auto it = m_gpu_only_regions.upper_bound(gpu_address);
    if (it == m_gpu_only_regions.begin()) {
        return std::nullopt;
    }
    --it;
    if (size > it->second.size || gpu_address - it->first > it->second.size - size) {
        return std::nullopt;
    }
    return it->second.cpu_address + (gpu_address - it->first);
}

// Forgets the game's tiles in [gpu_address, +size) of GPU-only regions; with `restore` (an
// unmap) those ranges show the region's own memory again, or nothing where it has none.
void INx2GpuSession::DropGpuOnlyTiles(u64 gpu_address, u64 size, bool restore) {
    const auto nx2_session = Nx2Session();
    if (!nx2_session) {
        return;
    }
    auto& registry = nx2_session->GpuMemoryRegistry();
    auto it = m_gpu_only_tiles.upper_bound(gpu_address);
    if (it != m_gpu_only_tiles.begin()) {
        const auto previous = std::prev(it);
        if (previous->first + previous->second.size > gpu_address) {
            it = previous;
        }
    }
    while (it != m_gpu_only_tiles.end() && it->first < gpu_address + size) {
        const auto& [tile_address, tile] = *it;
        if (restore) {
            if (const auto backing = OwnBackingOf(tile_address, tile.size)) {
                registry.MapAt(tile_address, *backing, tile.size);
            } else {
                registry.Unmap(tile_address, tile.size);
            }
        }
        if (const auto owner = m_gpu_only_memory.find({tile.memory_handle, tile.offset});
            owner != m_gpu_only_memory.end() && owner->second.second == tile.region) {
            if (m_shared_regions.contains(tile.region)) {
                m_shared_memory[owner->first] = tile.region;
            }
            m_gpu_only_memory.erase(owner);
        }
        m_gpu_only_tile_bytes -= tile.size;
        it = m_gpu_only_tiles.erase(it);
    }
}

// The game maps tiles into this region itself (216): writes outside its tiles are dropped, as
// on the console, so it gets no more blocks, and the blocks it got before (written while no
// tile was mapped, which the console would have dropped) go back.
void INx2GpuSession::StartTiles(u64 start, SparseRegion& region) {
    using Core::Memory::YUZU_PAGESIZE;
    const auto nx2_session = Nx2Session();
    if (nx2_session) {
        nx2_session->SparseState().RegionTiled(start, region.size, SparseBlockSize);
    }
    region.tiles = true;
    region.tile_pages.assign(Common::DivCeil(region.size, YUZU_PAGESIZE), false);
    std::shared_ptr<std::atomic<bool>> done;
    u64 released = 0;
    for (u64 block = 0; block < region.blocks.size(); ++block) {
        if (region.blocks[block] != BlockBacked) {
            continue;
        }
        region.blocks[block] = BlockWritten;
        const u64 block_address = start + block * SparseBlockSize;
        const auto backing = m_gpu_only_regions.find(block_address);
        if (backing == m_gpu_only_regions.end()) {
            continue;
        }
        if (nx2_session) {
            nx2_session->GpuMemoryRegistry().MapSparseTile(block_address, 0,
                                                           backing->second.size);
        }
        if (!done) {
            done = std::make_shared<std::atomic<bool>>(false);
        }
        released += backing->second.size;
        m_released_regions.push_back({std::move(backing->second), done});
        m_gpu_only_regions.erase(backing);
    }
    if (done) {
        QueueBackingRelease(done);
    }
    m_sparse_released_bytes += released;
    LOG_INFO(Service, "nx2:gpu sparse region at {:#x}: the game maps its tiles, {} MiB of blocks "
                      "released",
             start, released >> 20);
}

// Counts the bytes of tiles mapped, page by page.
void INx2GpuSession::MarkTiles(SparseRegion& region, u64 offset, u64 size, bool mapped) {
    using Core::Memory::YUZU_PAGESIZE;
    if (!region.tiles) {
        return;
    }
    const u64 last = (std::min)(Common::DivCeil(offset + size, YUZU_PAGESIZE),
                                static_cast<u64>(region.tile_pages.size()));
    for (u64 page = offset / YUZU_PAGESIZE; page < last; ++page) {
        if (region.tile_pages[page] != mapped) {
            region.tile_pages[page] = mapped;
            if (mapped) {
                m_tile_bytes += YUZU_PAGESIZE;
            } else {
                m_tile_bytes -= YUZU_PAGESIZE;
            }
        }
    }
}

std::shared_ptr<Core::Nx2SessionState> INx2GpuSession::Nx2Session() {
    if (auto session = m_nx2_session.lock()) {
        return session;
    }
    auto ensured = system.EnsureNx2Session();
    m_nx2_session = ensured;
    return ensured;
}

// Every 30 s: the backing of sparse blocks and GPU-only regions is marked cold. The game
// writes it once (texture uploads by 2D blits: title 1 fills 2-4 GB of texture pools) and it
// is read again only when the texture cache builds an image over it, so the OS may compress or
// page it out before anything else. Marking it cold (when RAM is low mode, RAM not low) is done
// once per region; paging out repeats every pass, since using the pages brings them back.
// Last member: stops before the regions are destroyed.
void INx2GpuSession::HintColdBacking(const std::stop_token& stop) {
    const auto mode = Common::ColdHintModeInEffect();
    if (mode == Settings::ColdHintMode::Off) {
        m_cold_hinted.clear();
        return;
    }
    const bool marking_only =
        mode == Settings::ColdHintMode::WhenRamIsLow && !Common::MemoryIsLow();
    struct Range {
        u64 physical_offset;
        u64 virtual_address;
        u64 size;
    };
    std::vector<Range> ranges;
    {
        std::scoped_lock lk{m_region_mutex};
        std::set<std::pair<u64, const void*>> present;
        for (const auto& [gpu_address, region] : m_gpu_only_regions) {
            const std::pair<u64, const void*> id{gpu_address, region.pages.get()};
            present.insert(id);
            if (marking_only && m_cold_hinted.contains(id)) {
                continue;
            }
            m_cold_hinted.insert(id);
            u64 virtual_address = region.cpu_address;
            for (const auto& block : *region.pages) {
                ranges.push_back({GetInteger(block.GetAddress()) - Core::DramMemoryMap::Base,
                                  virtual_address, block.GetSize()});
                virtual_address += block.GetSize();
            }
        }
        std::erase_if(m_cold_hinted, [&](const auto& id) { return !present.contains(id); });
    }
    const auto begin = std::chrono::steady_clock::now();
    u64 marked{};
    u64 paged{};
    auto& buffer = system.DeviceMemory().buffer;
    for (const Range& range : ranges) {
        if (stop.stop_requested()) {
            break;
        }
        const auto action =
            buffer.HintCold(range.physical_offset, range.size, range.virtual_address);
        (action == Common::ColdHintAction::PagedOut ? paged : marked) +=
            action == Common::ColdHintAction::None ? 0 : range.size;
    }
    if (marked != 0 || paged != 0) {
        LOG_INFO(Service, "Cold hints for GPU-only regions: {} MiB marked cold, {} MiB paged "
                          "out, {:.1f} ms",
                 marked >> 20, paged >> 20,
                 std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() -
                                                           begin)
                     .count());
    }
}

} // namespace Service
