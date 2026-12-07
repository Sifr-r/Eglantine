// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <array>

#include "core/hle/kernel/k_event.h"
#include "core/hle/service/ipc_helpers.h"
#include "core/hle/service/kernel_helpers.h"
#include "core/hle/service/service.h"

namespace Service {

// User service returned by stpl:u 0 (nn::streamplay::detail::CreateUserServiceByHipc).
// Command layouts verified against DKBananza update.sdk (nn::streamplay::IUserService):
// - 1: GetRequiredMemorySize -> u32 size
// - 2: Initialize(tmem, type, mode, size) -> Result
// - 6: Finalize -> Result
// - 200: GetConnectionState -> 0x21 bytes (9 u32 words, zeroed = disconnected)
// - 300: GetConnectionStateChangedEvent -> u64, u64, copy handle (SystemEvent)
class INx2StreamPlayUserService final : public ServiceFramework<INx2StreamPlayUserService> {
public:
    explicit INx2StreamPlayUserService(Core::System& system_)
        : ServiceFramework{system_, "nx2:stpl:u::0"}, service_context{system_, "stpl:u"} {
        static const FunctionInfo functions[] = {
            {1, &INx2StreamPlayUserService::GetRequiredMemorySize, "GetRequiredMemorySize"},
            {2, &INx2StreamPlayUserService::Succeed, "Initialize"},
            {6, &INx2StreamPlayUserService::Succeed, "Finalize"},
            {200, &INx2StreamPlayUserService::GetConnectionState, "GetConnectionState"},
            {300, &INx2StreamPlayUserService::GetConnectionStateChangedEvent,
             "GetConnectionStateChangedEvent"},
        };
        RegisterHandlers(functions);
        event = service_context.CreateEvent("INx2StreamPlayUserService:Event");
    }

    ~INx2StreamPlayUserService() override {
        service_context.CloseEvent(event);
    }

private:
    void Succeed(HLERequestContext& ctx) {
        IPC::ResponseBuilder rb{ctx, 2};
        rb.Push(ResultSuccess);
    }

    void GetRequiredMemorySize(HLERequestContext& ctx) {
        IPC::ResponseBuilder rb{ctx, 3};
        rb.Push(ResultSuccess);
        rb.Push<u32>(0);
    }

    void GetConnectionState(HLERequestContext& ctx) {
        static constexpr std::array<u32, 9> DisconnectedState{};
        IPC::ResponseBuilder rb{ctx, 11};
        rb.Push(ResultSuccess);
        for (const u32 word : DisconnectedState) {
            rb.Push(word);
        }
    }

    void GetConnectionStateChangedEvent(HLERequestContext& ctx) {
        LOG_WARNING(Service, "(STUBBED) stpl:u::0 {}, returning an event", ctx.GetCommand());
        if (!event) {
            IPC::ResponseBuilder rb{ctx, 2};
            rb.Push(Kernel::ResultOutOfResource);
            return;
        }
        IPC::ResponseBuilder rb{ctx, 6, 1};
        rb.Push(ResultSuccess);
        rb.Push<u64>(0);
        rb.Push<u64>(0);
        rb.PushCopyObjects(ctx, event->GetReadableEvent());
    }

    KernelHelpers::ServiceContext service_context;
    Kernel::KEvent* event;
};

// Switch 2 stream play (GameShare), stpl:u. Command 0 opens the user service the SDK keeps for
// the process; without an object the first nn::streamplay call jumps through null.
class INx2StreamPlayService final : public ServiceFramework<INx2StreamPlayService> {
public:
    explicit INx2StreamPlayService(Core::System& system_)
        : ServiceFramework{system_, "nx2:stpl:u"} {
        static const FunctionInfo functions[] = {
            {0, &INx2StreamPlayService::GetUserService, "GetUserService"},
        };
        RegisterHandlers(functions);
    }

private:
    void GetUserService(HLERequestContext& ctx) {
        LOG_WARNING(Service, "(STUBBED) stpl:u 0 [8]={:#x}, returning a user service",
                    ctx.CommandBuffer()[8]);
        IPC::ResponseBuilder rb{ctx, 2, 0, 1};
        rb.Push(ResultSuccess);
        rb.PushIpcInterface<INx2StreamPlayUserService>(ctx, system);
    }
};

} // namespace Service
