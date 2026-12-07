// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include "core/hle/kernel/k_event.h"
#include "core/hle/kernel/k_readable_event.h"
#include "core/hle/service/nx2_gsv/chat_camera_session.h"

namespace Service {

INx2ChatGsvSession::INx2ChatGsvSession(Core::System& system_)
    : ServiceFramework{system_, "nx2:chat:gsv"}, m_context{system_, "nx2:chat:gsv"} {
    RegisterHandlersTipc({
        {1, &INx2ChatGsvSession::GetEventId, "AcquireEventId"},
        {11, &INx2ChatGsvSession::GetEvent, "GetEvent"},
        {103, &INx2ChatGsvSession::Stub, "Unknown103"},
        {121, &INx2ChatGsvSession::Stub, "Unknown121"},
    });
}

INx2ChatGsvSession::~INx2ChatGsvSession() {
    for (auto& [id, event] : m_events) {
        m_context.CloseEvent(event);
    }
}

void INx2ChatGsvSession::Stub(HLERequestContext& ctx) {
    const u32 command = ctx.GetCommand();
    if (!m_logged.contains(command)) {
        m_logged.insert(command);
        LOG_WARNING(Service, "(STUBBED) nx2:chat:gsv TIPC {} [2]={:#x} [3]={:#x}, returning success",
                    command, ctx.CommandBuffer()[2], ctx.CommandBuffer()[3]);
    }
    TipcReplyWords(ctx, {});
}

void INx2ChatGsvSession::GetEventId(HLERequestContext& ctx) {
    LOG_WARNING(Service, "(STUBBED) nx2:chat:gsv TIPC 1, returning id 0");
    TipcReplyWords(ctx, {0});
}

void INx2ChatGsvSession::GetEvent(HLERequestContext& ctx) {
    const u32 id = ctx.CommandBuffer()[2];
    LOG_WARNING(Service, "(STUBBED) nx2:chat:gsv TIPC 11 id={}, returning an event", id);
    if (id >= MaxEventIds) {
        IPC::ResponseBuilder rb{ctx, 2};
        rb.Push(Kernel::ResultOutOfRange);
        return;
    }
    Kernel::KEvent* event = nullptr;
    if (const auto it = m_events.find(id); it != m_events.end()) {
        event = it->second;
    } else {
        event = m_context.CreateEvent(fmt::format("nx2:chat:gsv:Event{}", id));
        if (event == nullptr) {
            IPC::ResponseBuilder rb{ctx, 2};
            rb.Push(Kernel::ResultOutOfResource);
            return;
        }
        m_events.emplace(id, event);
    }
    IPC::ResponseBuilder rb{ctx, 2, 1, 0};
    rb.Push(ResultSuccess);
    rb.PushCopyObjects(ctx, event->GetReadableEvent());
}

INx2CameraSession::INx2CameraSession(Core::System& system_)
    : ServiceFramework{system_, "nx2:camera"} {
    RegisterHandlers({
        {2, &INx2CameraSession::StubReplyZeroed, "Unknown2"},
        {3, &INx2CameraSession::StubReplyZeroed, "Unknown3 (camera name \"Default\")"},
        {4, &INx2CameraSession::StubReplyZeroed, "Unknown4"},
        {6, &INx2CameraSession::StubReplyZeroed, "Unknown6"},
        {7, &INx2CameraSession::StubReplyZeroed, "Unknown7"},
        {8, &INx2CameraSession::StubReplyZeroed, "Unknown8"},
        {9, &INx2CameraSession::StubReplyZeroed, "Unknown9"},
        {10, &INx2CameraSession::StubReplyZeroed, "Unknown10"},
        {11, &INx2CameraSession::StubReplyZeroed, "Unknown11"},
        {12, &INx2CameraSession::StubReplyEvent, "Unknown12 (GetEvent)"},
        {13, &INx2CameraSession::StubReplyZeroed, "Unknown13"},
        {14, &INx2CameraSession::StubReplyZeroed, "Unknown14"},
        {16, &INx2CameraSession::StubReplyZeroed, "Unknown16"},
        {17, &INx2CameraSession::StubReplyZeroed, "Unknown17"},
        {18, &INx2CameraSession::StubReplyEvent, "Unknown18 (GetEvent)"},
        {19, &INx2CameraSession::StubReplyEvent, "Unknown19 (GetEvent)"},
        {20, &INx2CameraSession::StubReplyZeroed, "Unknown20"},
        {21, &INx2CameraSession::StubReplyEvent, "Unknown21 (GetEvent)"},
        {22, &INx2CameraSession::StubReplyZeroed, "Unknown22"},
        {23, &INx2CameraSession::StubReplyZeroed, "Unknown23"},
        {24, &INx2CameraSession::StubReplyZeroed, "Unknown24"},
        {25, &INx2CameraSession::StubReplyZeroed, "Unknown25"},
        {28, &INx2CameraSession::StubReplyZeroed, "Unknown28"},
        {29, &INx2CameraSession::StubReplyZeroed, "Unknown29 (u32 0x180, polled every frame)"},
        {30, &INx2CameraSession::StubReplyZeroed, "Unknown30"},
        {202, &INx2CameraSession::StubReplyZeroed, "Unknown202"},
        {203, &INx2CameraSession::StubReplyZeroed, "Unknown203"},
        {204, &INx2CameraSession::StubReplyZeroed, "Unknown204"},
        {205, &INx2CameraSession::StubReplyZeroed, "Unknown205"},
        {210, &INx2CameraSession::StubReplyZeroed, "Unknown210"},
    });
}

} // namespace Service
