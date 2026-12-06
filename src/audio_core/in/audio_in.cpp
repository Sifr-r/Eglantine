// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// SPDX-FileCopyrightText: Copyright 2022 yuzu Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "audio_core/audio_in_manager.h"
#include "audio_core/in/audio_in.h"
#include "core/hle/kernel/k_event.h"

namespace AudioCore::AudioIn {

In::In(Core::System& system_, Manager& manager_, Kernel::KEvent* event_, size_t session_id_)
    : AudioSessionBase{system_, manager_, event_, session_id_} {}

void In::Free() {
    FreeImpl();
}

Result In::AppendBuffer(const AudioInBuffer& buffer, u64 tag) {
    std::scoped_lock l{parent_mutex};

    if (system.AppendBuffer(buffer, tag)) {
        return ResultSuccess;
    }
    return Service::Audio::ResultBufferCountReached;
}

bool In::FlushAudioInBuffers() {
    std::scoped_lock l{parent_mutex};
    return system.FlushAudioInBuffers();
}

Kernel::KReadableEvent& In::GetBufferEvent() {
    std::scoped_lock l{parent_mutex};
    return event->GetReadableEvent();
}

} // namespace AudioCore::AudioIn
