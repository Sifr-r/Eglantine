// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <stop_token>
#include <thread>
#include <utility>
#include <vector>

#include "core/hle/kernel/k_page_group.h"
#include "core/hle/service/kernel_helpers.h"
#include "core/hle/service/nx2_gsv/common.h"

namespace Core {
class Nx2SessionState;
}

namespace Kernel {
class KEvent;
}

namespace Service {

// Placeholder for the Switch 2 GPU session (nn::gpu::sdk), handed out by gsv 497.
// - TIPC 11: [first, last] id range (first <= min(last, 64)); ids outside it are masked out.
// - TIPC 12(id): event handle for that id (handle at word 3, result at word 4); the SDK attaches
//   it as a SystemEvent.
// - TIPC 21(id): starts an operation; the SDK then waits on the id's event. Nothing runs here, so
//   the event is signalled at once.
// - TIPC 22: another handle the SDK keeps like a session; a placeholder session is returned.
class INx2GpuSession final : public ServiceFramework<INx2GpuSession> {
public:
    explicit INx2GpuSession(Core::System& system_);
    ~INx2GpuSession() override;

private:
    static constexpr u32 NumIds = 32;
    static constexpr u32 SparseRegionFlag = 0x200; ///< Word 7 of 214 (0x60c arrays, 0xa0c pools)
    static constexpr u64 SparseBlockSize = 4ULL << 20;
    static constexpr u8 BlockEmpty = 0;
    static constexpr u8 BlockBacked = 1;
    static constexpr u8 BlockFailed = 2;
    static constexpr u8 BlockPending = 3; ///< Being allocated and mapped by BackSparseWrite
    static constexpr u8 BlockWritten = 4; ///< Written in a region the game maps tiles into

    struct MappedBacking {
        u64 address;
        u64 size;
        std::unique_ptr<Kernel::KPageGroup> pages;
    };

    struct SparseRegion {
        bool gpu_only{};        ///< A GPU-only region (no sparse flag), backed lazily as well
        u64 size;
        std::vector<u8> blocks; ///< BlockEmpty / Backed / Failed / Pending / Written per block
        bool warned{};          ///< Logged that the pool ran out for its blocks
        bool tiles{};           ///< The game maps its own memory into it (216): no blocks
        std::vector<bool> tile_pages; ///< Pages a tile maps, once `tiles`
    };

    // nn::gpu::sdk::SparseMapRequest (216), filled from NvRm's nvgpu_as_remap_op.
    struct SparseMapRequest {
        u64 gpu_address;
        u64 size;
        u8 no_write;
        u8 cacheable;
        u8 unknown_12;
        u8 kind;          ///< Wanted: the compressible kind if there is one
        u8 fallback_kind; ///< The incompressible kind
        u8 unknown_15;    ///< Remap op flag bit 15
        u16 padding_16;
        u32 memory_handle; ///< Sub 101's handle; 0 unmaps the range
        u32 padding_1c;
        u64 offset; ///< Into that memory
    };
    static_assert(sizeof(SparseMapRequest) == 40);

    struct GpuOnlyRegion {
        u64 cpu_address;
        u64 size;
        std::unique_ptr<Kernel::KPageGroup> pages;
    };

    struct ReleasedRegion {
        GpuOnlyRegion region;
        std::shared_ptr<std::atomic<bool>> done; ///< Set by the GPU thread past the region's last use
    };

    struct GpuOnlyTile {
        u64 size;
        u64 region; ///< Start of its GPU-only region
        u32 memory_handle;
        u64 offset;
    };

    struct GpuMemory {
        u64 address;
        u64 size;
    };

    /// Outlives the session: the callbacks queued for the GPU thread may run after it is gone,
    /// and they signal an event only while `alive` (cleared under `mutex` before the events
    /// close). The state holds the events, not the session.
    struct GpuCallbackState {
        std::mutex mutex;
        bool alive{true};
        std::array<Kernel::KEvent*, NumIds> events{};
    };

    void DrainGpuCallbacks();
    void Handshake(HLERequestContext& ctx);
    Kernel::KEvent* EventFor(u32 id);
    void GetIdRange(HLERequestContext& ctx);
    void GetIdEvent(HLERequestContext& ctx);
    void Start(HLERequestContext& ctx);
    void GetCount33(HLERequestContext& ctx);
    void GetVaRange(HLERequestContext& ctx);
    void SynchronizeGpuAddressSpace(HLERequestContext& ctx);
    void GetUserPartition(HLERequestContext& ctx);
    void GetGsvPartition(HLERequestContext& ctx);
    void CreateGraphicsDevice(HLERequestContext& ctx);
    void DestroyGraphicsDevice(HLERequestContext& ctx);
    void OpenSubSession(HLERequestContext& ctx);
    void SubRegisterMemory(HLERequestContext& ctx);
    template <size_t Slot>
    void SubSlotJob(HLERequestContext& ctx);
    void SubSubmitJob(HLERequestContext& ctx);
    void SubModifyKind(HLERequestContext& ctx);
    void SubUnmapJob(HLERequestContext& ctx);
    void SignalAfterGpu(u32 slot, bool release_memory = false);
    void QueueBackingRelease(std::shared_ptr<std::atomic<bool>> done);
    void ReleaseGpuOnlyRegionsInRange(u64 first, u64 last);
    void SubDestroyMemory(HLERequestContext& ctx);
    void SubCreateGpuOnlyRegion(HLERequestContext& ctx);
    void SubDestroySparseRegion(HLERequestContext& ctx);
    void SubSparseMap(HLERequestContext& ctx);
    static bool IsAllZero(const u8* data, size_t size);
    void FreeReleasedRegions();
    void FreeOwnedPageGroups();
    std::optional<MappedBacking> AllocateGpuOnlyBacking(u64 size, bool log_failure, bool clear);
    void RegisterGpuOnlyBacking(u64 gpu_address, MappedBacking&& backing);
    void BackSparseWrite(u64 gpu_address, u64 size, const u8* data);
    static bool LazySparseRegions();
    static bool LazyGpuOnlyRegions();
    void ApplySparseMapRequest(const SparseMapRequest& request);
    std::optional<u64> GpuOnlyRegionOf(u64 gpu_address, u64 size) const;
    void ApplyGpuOnlyRequest(u64 region, const SparseMapRequest& request);
    std::optional<u64> RegionSharing(u32 handle, u64 offset, u64 size, u64 region) const;
    std::optional<u64> OwnBackingOf(u64 gpu_address, u64 size) const;
    void DropGpuOnlyTiles(u64 gpu_address, u64 size, bool restore);
    void StartTiles(u64 start, SparseRegion& region);
    void MarkTiles(SparseRegion& region, u64 offset, u64 size, bool mapped);
    [[nodiscard]] std::shared_ptr<Core::Nx2SessionState> Nx2Session();
    void HintColdBacking(const std::stop_token& stop);

    std::map<u64, SparseRegion> m_sparse_regions; ///< By GPU address
    u64 m_sparse_blocks{};       ///< Sparse blocks backed so far
    u64 m_sparse_backed_bytes{}; ///< Sparse region memory given out so far
    u64 m_sparse_zero_bytes{};   ///< Zeros written over unwritten sparse blocks, left out
    u64 m_sparse_released_bytes{}; ///< Blocks given back once the game mapped tiles there
    u64 m_tile_calls{};
    u64 m_tile_requests{};
    std::chrono::steady_clock::time_point m_tile_log_time{};
    u64 m_tile_maps{};
    u64 m_tile_unmaps{};
    u64 m_tile_kept{}; ///< Maps into GPU-only regions that keep their own memory, left out
    u64 m_tile_bytes{}; ///< Sparse region pages a tile maps right now
    u64 m_gpu_only_bytes{};
    u64 m_gpu_only_peak{};
    std::atomic<u64> m_alias_hint{}; ///< 2 MiB slot after the last backing in the alias code region
    /// Regions are created and destroyed on the service thread and backed on the GPU thread.
    std::mutex m_region_mutex;
    std::condition_variable m_region_cv; ///< Signalled when a pending sparse block resolves
    std::map<u64, GpuOnlyRegion> m_gpu_only_regions; ///< By GPU address
    std::map<u64, u64> m_gpu_only_ranges; ///< 214 regions without the sparse flag: GPU address -> size
    std::map<u64, GpuOnlyTile> m_gpu_only_tiles; ///< The game's memory 216 put in GPU-only regions
    /// (memory handle, offset) -> (end offset, region) of those tiles, to find shared memory
    std::map<std::pair<u32, u64>, std::pair<u64, u64>> m_gpu_only_memory;
    /// Memory mapped into regions that keep their own (handle, offset) -> region
    std::map<std::pair<u32, u64>, u64> m_shared_memory;
    std::set<u64> m_shared_regions; ///< GPU-only regions sharing memory: they keep their own
    u64 m_gpu_only_tile_max{};   ///< Largest such tile, bounds the search
    u64 m_gpu_only_tile_bytes{}; ///< GPU-only region memory the game maps right now
    std::vector<ReleasedRegion> m_released_regions;
    KernelHelpers::ServiceContext m_context;
    std::array<Kernel::KEvent*, NumIds> m_events{};
    std::weak_ptr<Core::Nx2SessionState> m_nx2_session;
    std::shared_ptr<GpuCallbackState> m_callback_state = std::make_shared<GpuCallbackState>();
    std::map<u32, GpuMemory> m_memory;
    u32 m_next_memory_handle{1};
    std::array<bool, 64> m_devices{}; // gpu 41 graphics device ids (0 unused)
    /// GPU-only regions already marked cold, by GPU address and page group (cold hint thread).
    std::set<std::pair<u64, const void*>> m_cold_hinted;
    std::mutex m_cold_hint_mutex;
    std::condition_variable_any m_cold_hint_cv;
    // Last member: stops before the regions are destroyed.
    std::jthread m_cold_hint_thread;
};

} // namespace Service
