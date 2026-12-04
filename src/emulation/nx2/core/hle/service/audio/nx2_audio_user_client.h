// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "core/hle/service/audio/audio_in_manager.h"
#include "core/hle/service/audio/audio_out_manager.h"
#include "core/hle/service/audio/audio_renderer_manager.h"
#include "core/hle/service/ipc_helpers.h"
#include "core/hle/service/nx2_stub_interface.h"
#include "core/hle/service/service.h"

namespace Service::Audio {

// Switch 2 "aud:u", nn::audio::IUserClientSession (nn::audio::CreateUserClientSessionByHipc).
// The SDK reaches the Switch 1 audio interfaces through it: command 2 returns an object used like
// IAudioRendererManager (vtable slot 1 = GetWorkBufferSize with a Switch 1 parameter block), so
// it is backed by Eden's audren:u implementation. Command 1 is nn::audio::OpenAudioOut's
// manager, called like IAudioOutManager (slot 1 = OpenAudioOut), backed by audout:u. The nx2: name
// keeps unknown commands auto-stubbed and logged.
class IUserClientSession final : public ServiceFramework<IUserClientSession> {
public:
    explicit IUserClientSession(Core::System& system_)
        : ServiceFramework{system_, "nx2:aud:u"} {
        // clang-format off
        static const FunctionInfo functions[] = {
            {0, &IUserClientSession::GetAudioInManager, "GetAudioInManager"},
            {1, &IUserClientSession::GetAudioOutManager, "GetAudioOutManager"},
            {2, &IUserClientSession::GetAudioRendererManager, "GetAudioRendererManager"},
            {3, &IUserClientSession::GetSpatialDownmixOutputModeManager, "GetSpatialDownmixOutputModeManager"},
            {4, &IUserClientSession::GetKaraokeService, "GetKaraokeService"},
        };
        // clang-format on
        RegisterHandlers(functions);
    }

private:
    void GetAudioInManager(HLERequestContext& ctx) {
        LOG_WARNING(Service_Audio, "(STUBBED) Switch 2 aud:u 0, returning IAudioInManager");
        IPC::ResponseBuilder rb{ctx, 2, 0, 1};
        rb.Push(ResultSuccess);
        rb.PushIpcInterface<IAudioInManager>(ctx, system);
    }
    void GetAudioOutManager(HLERequestContext& ctx) {
        LOG_WARNING(Service_Audio, "(STUBBED) Switch 2 aud:u 1, returning IAudioOutManager");
        IPC::ResponseBuilder rb{ctx, 2, 0, 1};
        rb.Push(ResultSuccess);
        rb.PushIpcInterface<IAudioOutManager>(ctx, system);
    }

    void GetAudioRendererManager(HLERequestContext& ctx) {
        LOG_WARNING(Service_Audio, "(STUBBED) Switch 2 aud:u 2, returning IAudioRendererManager");
        IPC::ResponseBuilder rb{ctx, 2, 0, 1};
        rb.Push(ResultSuccess);
        rb.PushIpcInterface<IAudioRendererManager>(ctx, system);
    }

    void GetSpatialDownmixOutputModeManager(HLERequestContext& ctx) {
        ReturnNx2StubInterface(system, ctx, "aud:u");
    }

    void GetKaraokeService(HLERequestContext& ctx) {
        ReturnNx2StubInterface(system, ctx, "aud:u");
    }
};

} // namespace Service::Audio
