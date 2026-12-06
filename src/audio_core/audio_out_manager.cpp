// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// SPDX-FileCopyrightText: Copyright 2022 yuzu Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "audio_core/audio_core.h"
#include "audio_core/audio_manager.h"
#include "audio_core/audio_out_manager.h"
#include "audio_core/out/audio_out.h"
#include "core/core.h"

namespace AudioCore::AudioOut {

Manager::Manager(Core::System& system_) : AudioSessionManagerBase{system_} {}

Result Manager::AcquireSessionId(size_t& session_id) {
    return AcquireSessionIdImpl(session_id,
                                "All 12 Audio Out sessions are in use, cannot create any more");
}

void Manager::ReleaseSessionId(const size_t session_id) {
    ReleaseSessionIdImpl(session_id, "AudioOut");
}

void Manager::ReleaseSessionIdLocked(const size_t session_id) {
    ReleaseSessionIdLockedImpl(session_id, "AudioOut");
}

Manager::~Manager() {
    if (linked_to_manager) {
        system.AudioCore().GetAudioManager().ClearManager(Event::Type::AudioOutManager);
    }
}

Result Manager::LinkToManager() {
    if (!linked_to_manager) {
        system.AudioCore().GetAudioManager().SetOutManager(
            std::bind(&Manager::BufferReleaseAndRegister, this));
        linked_to_manager = true;
    }

    return ResultSuccess;
}

u32 Manager::GetAudioOutDeviceNames(
    std::vector<Renderer::AudioDevice::AudioDeviceName>& names) const {
    names.emplace_back("DeviceOut");
    return 1;
}

} // namespace AudioCore::AudioOut
