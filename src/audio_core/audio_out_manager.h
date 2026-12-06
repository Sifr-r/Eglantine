// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// SPDX-FileCopyrightText: Copyright 2022 yuzu Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <memory>
#include <vector>

#include "audio_core/audio_session_base.h"
#include "audio_core/renderer/audio_device.h"

namespace Core {
class System;
}

namespace AudioCore::AudioOut {
class Out;

constexpr size_t MaxOutSessions = 12;
/**
 * Manages all audio out sessions.
 */
/// Shared with every open session, so a session closed after the service still finds it.
class Manager : public std::enable_shared_from_this<Manager>,
                public AudioSessionManagerBase<Out, MaxOutSessions> {
public:
    explicit Manager(Core::System& system);
    ~Manager();

    /**
     * Acquire a free session id for opening a new audio out.
     *
     * @param session_id - Output session_id.
     * @return Result code.
     * @note mutex must be held by the caller.
     */
    Result AcquireSessionId(size_t& session_id);

    /**
     * Release a session id on close.
     *
     * @param session_id - Session id to free.
     */
    void ReleaseSessionId(size_t session_id);

    /**
     * Link this manager to the main audio manager.
     *
     * @return Result code.
     * @note mutex must be held by the caller.
     */
    Result LinkToManager();

    /**
     * Get a list of audio out device names.
     *
     * @param names     - Output container to write names to.
     * @return Number of names written.
     */
    u32 GetAudioOutDeviceNames(std::vector<Renderer::AudioDevice::AudioDeviceName>& names) const;

private:
    friend class Out;
    template <typename, typename, typename, bool>
    friend class ::AudioCore::AudioSessionBase;

    void ReleaseSessionIdLocked(size_t session_id);
};

} // namespace AudioCore::AudioOut
