// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// SPDX-FileCopyrightText: Copyright 2022 yuzu Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <array>
#include <memory>
#include <mutex>
#include <numeric>
#include <span>
#include <string_view>

#include "common/common_types.h"
#include "common/logging.h"
#include "core/hle/result.h"
#include "core/hle/service/audio/errors.h"

namespace Core {
class System;
}

namespace Kernel {
class KEvent;
}

namespace AudioCore {

template <typename ManagerType, typename SystemType, typename StateType, bool FinalizeOnFree>
class AudioSessionBase {
public:
    explicit AudioSessionBase(Core::System& core_system, ManagerType& manager_,
                              Kernel::KEvent* event_, size_t session_id_)
        : manager_keep_alive{manager_.shared_from_this()}, manager{manager_},
          parent_mutex{manager.mutex}, event{event_}, system{core_system, event, session_id_} {}

protected:
    void FreeImpl() {
        std::scoped_lock l{parent_mutex};
        if constexpr (FinalizeOnFree) {
            system.Finalize();
        }
        manager.ReleaseSessionIdLocked(system.GetSessionId());
    }

public:
    SystemType& GetSystem() {
        return system;
    }

    StateType GetState() {
        std::scoped_lock l{parent_mutex};
        return system.GetState();
    }

    Result StartSystem() {
        std::scoped_lock l{parent_mutex};
        return system.Start();
    }

    void StartSession() {
        std::scoped_lock l{parent_mutex};
        StartSessionLocked();
    }

    Result StopSystem() {
        std::scoped_lock l{parent_mutex};
        return system.Stop();
    }

    void ReleaseAndRegisterBuffers() {
        std::scoped_lock l{parent_mutex};
        ReleaseAndRegisterBuffersLocked();
    }

    u32 GetReleasedBuffers(std::span<u64> tags) {
        std::scoped_lock l{parent_mutex};
        return system.GetReleasedBuffers(tags);
    }

    f32 GetVolume() const {
        std::scoped_lock l{parent_mutex};
        return system.GetVolume();
    }

    void SetVolume(const f32 volume) {
        std::scoped_lock l{parent_mutex};
        system.SetVolume(volume);
    }

    bool ContainsAudioBuffer(const u64 tag) const {
        std::scoped_lock l{parent_mutex};
        return system.ContainsAudioBuffer(tag);
    }

    u32 GetBufferCount() const {
        std::scoped_lock l{parent_mutex};
        return system.GetBufferCount();
    }

    u64 GetPlayedSampleCount() const {
        std::scoped_lock l{parent_mutex};
        return system.GetPlayedSampleCount();
    }

protected:
    void StartSessionLocked() {
        system.StartSession();
    }

    void ReleaseAndRegisterBuffersLocked() {
        if (system.GetState() == StateType::Started) {
            system.ReleaseBuffers();
            system.RegisterBuffers();
        }
    }

    /// Keeps the manager alive until this session is gone (declared first, destroyed last).
    std::shared_ptr<ManagerType> manager_keep_alive;
    /// The manager this session is registered with
    ManagerType& manager;
    /// Manager's mutex
    std::mutex& parent_mutex;
    /// Buffer event, signalled when buffers are ready to be released
    Kernel::KEvent* event;
    /// Main audio system
    SystemType system;
};

template <typename SessionType, size_t MaxSessions>
class AudioSessionManagerBase {
public:
    explicit AudioSessionManagerBase(Core::System& system_) : system{system_} {
        std::iota(session_ids.begin(), session_ids.end(), 0);
        num_free_sessions = MaxSessions;
    }

    void Start() {
        std::scoped_lock l{mutex};
        if (sessions_started) {
            return;
        }

        for (auto& session : sessions) {
            if (session) {
                session->StartSessionLocked();
            }
        }

        sessions_started = true;
    }

    void BufferReleaseAndRegister() {
        std::scoped_lock l{mutex};
        for (auto& session : sessions) {
            if (session != nullptr) {
                session->ReleaseAndRegisterBuffersLocked();
            }
        }
    }

    /// Core system
    Core::System& system;
    /// Array of session ids
    std::array<size_t, MaxSessions> session_ids{};
    /// Array of resource user ids
    std::array<size_t, MaxSessions> applet_resource_user_ids{};
    /// Pointer to each open session
    std::array<std::shared_ptr<SessionType>, MaxSessions> sessions{};
    /// The number of free sessions
    size_t num_free_sessions{};
    /// The next session id to be taken
    size_t next_session_id{};
    /// The next session id to be freed
    size_t free_session_id{};
    /// Whether this is linked to the audio manager
    bool linked_to_manager{};
    /// Whether the sessions have been started
    bool sessions_started{};
    /// Protect state due to audio manager callback
    std::mutex mutex{};

protected:
    Result AcquireSessionIdImpl(size_t& session_id, const std::string_view out_of_sessions_msg) {
        if (num_free_sessions == 0) {
            LOG_ERROR(Service_Audio, "{}", out_of_sessions_msg);
            return Service::Audio::ResultOutOfSessions;
        }
        session_id = session_ids[next_session_id];
        next_session_id = (next_session_id + 1) % MaxSessions;
        num_free_sessions--;
        return ResultSuccess;
    }

    void ReleaseSessionIdImpl(const size_t session_id, const std::string_view label) {
        std::scoped_lock l{mutex};
        ReleaseSessionIdLockedImpl(session_id, label);
    }

    void ReleaseSessionIdLockedImpl(const size_t session_id, const std::string_view label) {
        LOG_DEBUG(Service_Audio, "Freeing {} session {}", label, session_id);
        session_ids[free_session_id] = session_id;
        num_free_sessions++;
        free_session_id = (free_session_id + 1) % MaxSessions;
        sessions[session_id].reset();
        applet_resource_user_ids[session_id] = 0;
    }
};

} // namespace AudioCore
