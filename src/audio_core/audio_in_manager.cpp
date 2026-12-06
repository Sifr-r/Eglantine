// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// SPDX-FileCopyrightText: Copyright 2022 yuzu Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "audio_core/audio_core.h"
#include "audio_core/audio_in_manager.h"
#include "audio_core/audio_manager.h"
#include "audio_core/in/audio_in.h"
#include "audio_core/sink/sink_details.h"
#include "common/settings.h"
#include "core/core.h"

namespace AudioCore::AudioIn {

Manager::Manager(Core::System& system_) : AudioSessionManagerBase{system_} {}

Result Manager::AcquireSessionId(size_t& session_id) {
    return AcquireSessionIdImpl(session_id,
                                "All 4 AudioIn sessions are in use, cannot create any more");
}

void Manager::ReleaseSessionId(const size_t session_id) {
    ReleaseSessionIdImpl(session_id, "AudioIn");
}

void Manager::ReleaseSessionIdLocked(const size_t session_id) {
    ReleaseSessionIdLockedImpl(session_id, "AudioIn");
}

Manager::~Manager() {
    if (linked_to_manager) {
        system.AudioCore().GetAudioManager().ClearManager(Event::Type::AudioInManager);
    }
}

Result Manager::LinkToManager() {
    if (!linked_to_manager) {
        system.AudioCore().GetAudioManager().SetInManager(
            std::bind(&Manager::BufferReleaseAndRegister, this));
        linked_to_manager = true;
    }

    return ResultSuccess;
}

u32 Manager::GetDeviceNames(std::span<Renderer::AudioDevice::AudioDeviceName> names,
                            [[maybe_unused]] const bool filter) {
    std::scoped_lock l{mutex};

    LinkToManager();

    auto input_devices{Sink::GetDeviceListForSink(Settings::values.sink_id.GetValue(), true)};
    if (!input_devices.empty() && !names.empty()) {
        names[0] = Renderer::AudioDevice::AudioDeviceName("Uac");
        return 1;
    }
    return 0;
}

} // namespace AudioCore::AudioIn
