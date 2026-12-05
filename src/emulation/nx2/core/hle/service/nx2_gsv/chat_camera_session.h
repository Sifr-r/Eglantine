// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <map>
#include <set>

#include "core/hle/service/kernel_helpers.h"
#include "core/hle/service/nx2_gsv/common.h"

namespace Kernel {
class KEvent;
}

namespace Service {

// GameChat's graphics side (nn::chat::gsv), handed out by gsv 1202. Read from the SDK's
// nn::chat::gsv::Initialize: TIPC 1() returns a u32 id at word 3 (it aborts with 2162-0001 if
// the id is over 0x3ff), then TIPC 11(u32 id) returns an event (copy handle at word 3, result at
// word 4) that it attaches as a system event. Everything else falls through to the nx2 auto stub.
class INx2ChatGsvSession final : public ServiceFramework<INx2ChatGsvSession> {
public:
    explicit INx2ChatGsvSession(Core::System& system_);
    ~INx2ChatGsvSession() override;

private:
    static constexpr u32 MaxEventIds = 0x400;

    void Stub(HLERequestContext& ctx);
    void GetEventId(HLERequestContext& ctx);
    void GetEvent(HLERequestContext& ctx);

    KernelHelpers::ServiceContext m_context;
    std::map<u32, Kernel::KEvent*> m_events;
    std::set<u32> m_logged;
};

// nn::camera::sdk camera context (gsv 602). GameChat builds its local camera video storage from it
// and polls it every frame. Nothing about the commands is known beyond the arguments seen (3 and
// 21 take the camera name "Default", 29 a u32 0x180 = 384, the width of the 384x216 camera images),
// and the game runs on an empty success, so they answer that without a log line per call.
class INx2CameraSession final : public ServiceFramework<INx2CameraSession> {
public:
    explicit INx2CameraSession(Core::System& system_);
};

} // namespace Service
