// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <array>
#include <chrono>
#include <cstddef>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <utility>

#include "core/core_timing.h"
#include "core/hle/kernel/k_auto_object.h"
#include "core/hle/kernel/k_process.h"
#include "core/hle/service/kernel_helpers.h"
#include "core/hle/service/nx2_gsv/common.h"

namespace Kernel {
class KEvent;
class KernelCore;
}

namespace Service {

// Placeholder for the Switch 2 graphics-system server that nn::gsv::BootWithRemoteMemory talks
// to over TIPC. Nothing behind it is emulated: commands succeed and are logged, so boot can show
// what comes next. Commands 202 and 1402 hand out the syncpt and nvsrv sessions the SDK uses.
class INx2GraphicsSystemSession final : public ServiceFramework<INx2GraphicsSystemSession> {
    struct SyncptPollState {
        explicit SyncptPollState(Kernel::KernelCore& kernel) : owner{kernel} {}

        std::mutex mutex;
        bool alive{true};
        Kernel::KEvent* notify_event{};
        /// The process the syncpt pages belong to. Holding it keeps their memory alive, so the
        /// poll can read them without keeping a raw memory pointer across calls.
        Kernel::KScopedAutoObject<Kernel::KProcess> owner;
        u64 rw{};
        u64 ro{};
        u32 count{};
        u64 last_rw_summary{};
        bool has_last_rw_summary{};
        Tegra::Host1x::SyncpointManager::GuestMirrorHandle mirror_handle{
            Tegra::Host1x::SyncpointManager::InvalidGuestMirrorHandle};
    };

public:
    explicit INx2GraphicsSystemSession(Core::System& system_);
    ~INx2GraphicsSystemSession() override;

private:
    static constexpr u32 SyncptValuesOffset = Nx2SyncptMemoryLayout::ValuesOffset;
    static constexpr u32 SyncptRoSummaryOffset = Nx2SyncptMemoryLayout::RoSummaryOffset;
    static constexpr u32 SyncptRoBitsOffset = Nx2SyncptMemoryLayout::RoBitsOffset;
    static constexpr u32 SyncptRwSummaryOffset = Nx2SyncptMemoryLayout::RwSummaryOffset;
    static constexpr u32 SyncptRwBitsOffset = Nx2SyncptMemoryLayout::RwBitsOffset;
    static constexpr std::chrono::nanoseconds SyncptPollInterval{std::chrono::microseconds{500}};

    void CheckPermission(HLERequestContext& ctx);
    void QueryGrantedFeatures(HLERequestContext& ctx);
    void GetSessionFlag(HLERequestContext& ctx);
    void AttachGpuAddressSpace(HLERequestContext& ctx);
    void RegisterClientHandle(HLERequestContext& ctx);
    void SetFeatureVersion(HLERequestContext& ctx);
    static size_t TipcDataOffset(const u32* cmd_buf);
    void Stub(HLERequestContext& ctx);
    void OpenVideoSession(HLERequestContext& ctx);
    void OpenCameraSession(HLERequestContext& ctx);
    void OpenChatSession(HLERequestContext& ctx);
    void OpenSyncptSession(HLERequestContext& ctx);
    void AttachSyncptMemory(HLERequestContext& ctx);
    static void PollSyncpts(const std::shared_ptr<SyncptPollState>& state,
                            Core::System& system_ref);
    void CalculateRequirements(HLERequestContext& ctx);
    void CalculateDecoderImagePoolBuffer(HLERequestContext& ctx);
    void CalculateNativeImageSize(HLERequestContext& ctx);
    static u64 Pair(const u32* w, size_t i);
    void CreateNativeMemory(HLERequestContext& ctx);
    void DestroyNativeMemory(HLERequestContext& ctx);
    void BindNativeMemory(HLERequestContext& ctx);
    void BindNativeGpuMemory(HLERequestContext& ctx);
    void BindMemory(u32 id, u64 address, u64 size, const char* command);
    void CreateNativeImage(HLERequestContext& ctx);
    void CalculateChatImagePoolSize(HLERequestContext& ctx);
    void QueryNativeImage(HLERequestContext& ctx);
    bool QueryDecoderImage(HLERequestContext& ctx, u32 handle);
    void UnmapNativeImage(HLERequestContext& ctx);
    std::optional<std::pair<u64, u64>> TakeDecoderMapping(Nx2NativeObjects::Image& image);
    void DropDecoderMapping(const std::optional<std::pair<u64, u64>>& range) const;
    void CreateDecoderImage(HLERequestContext& ctx);
    void GetCpuImageDescriptor(HLERequestContext& ctx);
    void DestroyNativeImage(HLERequestContext& ctx);
    void ConfigureWindowImagePool(HLERequestContext& ctx);
    void OpenViSession(HLERequestContext& ctx);
    void OpenGpuSession(HLERequestContext& ctx);
    void OpenNvsrvSession(HLERequestContext& ctx);

    std::set<u32> m_address_spaces;          ///< Ids attached with 434
    bool m_client_handle_registered = false; ///< Set by 11
    std::shared_ptr<Nx2NativeObjects> m_objects{std::make_shared<Nx2NativeObjects>()};
    KernelHelpers::ServiceContext m_context;
    std::array<Kernel::KEvent*, 2> m_syncpt_events{};
    std::shared_ptr<SyncptPollState> m_syncpt_state;
    std::shared_ptr<Core::Timing::EventType> m_syncpt_poll;
};

} // namespace Service
