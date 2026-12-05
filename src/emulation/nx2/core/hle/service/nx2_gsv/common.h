// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <algorithm>
#include <array>
#include <chrono>
#include <condition_variable>
#include <initializer_list>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <span>
#include <stop_token>
#include <string>
#include <string_view>
#include <utility>

#include "common/alignment.h"
#include "common/common_types.h"
#include "common/logging.h"
#include "core/core.h"
#include "core/hle/kernel/k_client_session.h"
#include "core/hle/kernel/k_process.h"
#include "core/hle/kernel/k_resource_limit.h"
#include "core/hle/kernel/k_server_session.h"
#include "core/hle/kernel/k_session.h"
#include "core/hle/kernel/kernel.h"
#include "core/hle/kernel/svc_results.h"
#include "core/hle/service/hle_ipc.h"
#include "core/hle/service/ipc_helpers.h"
#include "core/hle/service/nvdrv/core/container.h"
#include "core/hle/service/nvdrv/core/syncpoint_manager.h"
#include "core/hle/service/nvdrv/nvdrv.h"
#include "core/hle/service/nvdrv/nvdrv_interface.h"
#include "core/hle/service/nx2_movie_pacing.h"
#include "core/hle/service/server_manager.h"
#include "core/hle/service/service.h"
#include "core/hle/service/sm/sm.h"
#include "core/memory.h"
#include "video_core/host1x/nx2_video_decoder.h"
#include "video_core/host1x/syncpoint_manager.h"

namespace Service {

inline constexpr u32 HostSyncpoints =
    static_cast<u32>(Tegra::Host1x::SyncpointManager::NUM_MAX_SYNCPOINTS);

// Creates a session served by `iface` and returns its client end. Unlike PushIpcInterface this
// works from a domain too, for callers that want a raw session handle.
template <class T>
inline Kernel::KClientSession* CreateRawSession(Core::System& system, HLERequestContext& ctx,
                                                std::shared_ptr<T> iface) {
    auto& kernel = system.Kernel();
    ASSERT(Kernel::GetCurrentProcess(kernel).GetResourceLimit()->Reserve(
        kernel, Kernel::LimitableResource::SessionCountMax, 1));

    auto* session = Kernel::KSession::Create(kernel);
    session->Initialize(kernel, nullptr, 0);
    Kernel::KSession::Register(kernel, session);

    auto manager =
        std::make_shared<SessionRequestManager>(kernel, ctx.GetManager()->GetServerManager());
    manager->SetSessionHandler(std::move(iface));
    ctx.GetManager()->GetServerManager().RegisterSession(&session->GetServerSession(), manager);
    return &session->GetClientSession();
}

// Replies to a TIPC request with success and raw u32 data words. ResponseBuilder::Push(Result)
// writes the CMIF two-word result, which shifts TIPC data one word past where the client reads
// it (and past the copied size); TIPC has a one-word result followed directly by the data.
inline void TipcReplyWords(HLERequestContext& ctx, std::span<const u32> words) {
    IPC::ResponseBuilder rb{ctx, static_cast<u32>(2 + words.size())};
    rb.PushRaw<u32>(ResultSuccess.raw);
    for (const u32 w : words) {
        rb.Push<u32>(w);
    }
}

inline void TipcReplyWords(HLERequestContext& ctx, std::initializer_list<u32> words) {
    TipcReplyWords(ctx, std::span<const u32>{words.begin(), words.size()});
}

// TIPC 0(u64 token) on the Switch 2 sessions: a handshake newer SDKs send first; the reply echoes
// the token. (The auto stub's reply only echoed it by leaving the request's words in place.)
inline void TipcHandshake(HLERequestContext& ctx, std::string_view session) {
    const auto* w = ctx.CommandBuffer();
    LOG_INFO(Service, "{} TIPC 0 handshake {:#x}", session, u64{w[2]} | (u64{w[3]} << 32));
    TipcReplyWords(ctx, {w[2], w[3]});
}

// Replies with success and a copied handle to a new session served by `iface`.
template <class T>
inline void ReturnRawSession(Core::System& system, HLERequestContext& ctx,
                             std::shared_ptr<T> iface) {
    auto* client = CreateRawSession(system, ctx, std::move(iface));
    IPC::ResponseBuilder rb{ctx, 2, 1, 0};
    rb.Push(ResultSuccess);
    rb.PushCopyObjects(ctx, *client);
}

// The number of images a pool may hold. The guest names the count (word 18 of 429/911) and the
// pool's bytes (count * image size) stay inside Nx2MaxImagePoolBytes, so a guest that asks for
// 0xffffffff images cannot drive a multi-GiB allocation.
inline constexpr u64 Nx2MaxImagePoolBytes = 4ULL << 30; ///< 4 GiB
inline constexpr u32 Nx2MaxImageCount = 0x10000;       ///< 65536 images

/// The number of images a pool of `image_size` bytes may hold.
inline u32 Nx2ImagePoolCountLimit(u64 image_size) {
    if (image_size == 0) {
        return Nx2MaxImageCount;
    }
    const u64 by_bytes = Nx2MaxImagePoolBytes / image_size;
    return static_cast<u32>((std::min)(by_bytes, static_cast<u64>(Nx2MaxImageCount)));
}

/// Whether a guest's image count fits a pool of `image_size` bytes.
inline bool Nx2ImagePoolCountValid(u32 count, u64 image_size) {
    return std::max<u32>(count, 1) <= Nx2ImagePoolCountLimit(image_size);
}

/// The size of a pool of `count` images of `image_size` bytes, or nothing when the count does not
/// fit the pool's byte budget (the product would overflow the size the guest is told). A count of
/// zero means one image, like the pool creation does.
[[nodiscard]] inline std::optional<u64> Nx2ImagePoolBufferSize(u64 image_size, u32 count) {
    if (!Nx2ImagePoolCountValid(count, image_size)) {
        return std::nullopt;
    }
    return image_size * std::max<u32>(count, 1);
}

inline constexpr u64 Nx2GpuVaStart = 0x8000000ULL;
inline constexpr u64 Nx2GpuVaEnd = 0xC000000000ULL;
// Leave room for title 1's 5.7 GiB sparse regions while bounding per-region page metadata.
inline constexpr u64 Nx2MaxGpuOnlyRegionBytes = 8ULL << 30;

/// Whether a guest's GPU memory range [first, last] is usable: it must not run backwards (the
/// size is last - first + 1) and it must lie inside the address space [space_start, space_end).
inline bool Nx2GpuMemoryRangeValid(u64 first, u64 last, u64 space_start, u64 space_end) {
    if (last < first) {
        return false;
    }
    if (first < space_start || last >= space_end) {
        return false;
    }
    return true;
}

[[nodiscard]] inline Result ValidateNx2GpuOnlyRegionRange(u64 first, u64 last) {
    using Core::Memory::YUZU_PAGESIZE;
    if (!Nx2GpuMemoryRangeValid(first, last, Nx2GpuVaStart, Nx2GpuVaEnd) ||
        first % YUZU_PAGESIZE != 0) {
        return Kernel::ResultInvalidAddress;
    }
    const u64 size = last - first + 1;
    if (size > Nx2MaxGpuOnlyRegionBytes || size % YUZU_PAGESIZE != 0) {
        return Kernel::ResultInvalidSize;
    }
    return ResultSuccess;
}

/// Whether a guest's GPU range [first, last] may be mapped or unmapped: it must lie inside the
/// GPU address window, its size must stay inside the per-region cap, and its size must not make
/// the big-page rounding the GPU maps it with wrap.
[[nodiscard]] inline Result ValidateNx2GpuMapRange(u64 first, u64 last) {
    if (!Nx2GpuMemoryRangeValid(first, last, Nx2GpuVaStart, Nx2GpuVaEnd)) {
        return Kernel::ResultInvalidAddress;
    }
    const u64 size = last - first + 1;
    if (size > Nx2MaxGpuOnlyRegionBytes || size > (std::numeric_limits<u64>::max)() - 0x1FFFF) {
        return Kernel::ResultInvalidSize;
    }
    return ResultSuccess;
}

namespace Detail {

template <typename EnqueueFn, typename ShutdownFn>
[[nodiscard]] inline bool WaitForGpuCallbackDrain(std::stop_token stop_token,
                                                  std::chrono::milliseconds timeout,
                                                  EnqueueFn&& enqueue,
                                                  ShutdownFn&& is_shutting_down) {
    if (stop_token.stop_requested() || is_shutting_down()) {
        return true;
    }
    struct DrainState {
        std::mutex mutex;
        std::condition_variable cv;
        bool done{};
        bool stopped{};
    };
    auto state = std::make_shared<DrainState>();
    enqueue([state] {
        {
            std::scoped_lock lk{state->mutex};
            state->done = true;
        }
        state->cv.notify_all();
    });
    std::stop_callback wake{std::move(stop_token), [state] {
                                {
                                    std::scoped_lock lk{state->mutex};
                                    state->stopped = true;
                                }
                                state->cv.notify_all();
                            }};
    std::unique_lock lk{state->mutex};
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    const auto aborted = [&] { return state->stopped || is_shutting_down(); };
    return state->cv.wait_until(lk, deadline, [&] { return state->done || aborted(); }) ||
           aborted();
}

} // namespace Detail

// Native memory and images handed out by the Switch 2 graphics server (gsv 111/114/423/429/315),
// shared with the vi2 session so presents can find an image's memory. Command meanings follow
// the shared changes.patch (IGraphicsSupervisor), re-checked against title 4's SDK.
struct Nx2NativeObjects {
    MkwMovieActivity mkw_movie_activity;
    struct Memory {
        u64 size{};
        u64 address{}; // CPU (== GPU) address once bound by 114/423
    };
    struct Image {
        u32 memory{};
        std::array<u32, 16> preference{};
        u64 size{};
        u32 count{1}; // images in the pool; handle id + i is image i
        u64 offset{}; // into its memory (images of a decoder pool share one)
        bool window_pool{};
        bool decoder{}; // a video decoder output image (gsv 911)
        // A decoder image the client reads on the GPU (gsv 428/426): written block-linear.
        bool gpu_read{};
        u32 gpu_maps{};     // outstanding 426 maps
        bool mapped_here{}; // 426 added its GPU mapping (no other mapping covered it)
    };
    std::mutex mutex;
    std::map<u32, Memory> memories;
    std::map<u32, Image> images;
    u32 next_memory{1};
    u32 next_image{1};
};

// Block-linear layout of an InterModuleUserImagePreference (16 words): word 2 holds
// (width - 1) | (height - 1) << 16, word 4 the block height (log2 of GOB rows), word 5 the row
// pitch in 64-byte GOBs. Formula from changes.patch (native_image_layout.h); preferences outside
// it fall back to 4 bytes per pixel and 128-row blocks.
struct Nx2ImageLayout {
    u32 width;
    u32 height;
    u64 pitch;
    u32 block_height_log2;
    u64 size;
    u64 alignment;
};

inline Nx2ImageLayout Nx2CalculateImageLayout(const u32* preference) {
    Nx2ImageLayout layout{};
    layout.width = (preference[2] & 0xFFFF) + 1;
    layout.height = (preference[2] >> 16) + 1;
    const u64 pitch_gobs = preference[5];
    const u32 block_height_log2 = preference[4];
    if (block_height_log2 <= 8 && pitch_gobs >= (u64{layout.width} * 4 + 63) / 64 &&
        pitch_gobs <= 4096) {
        layout.pitch = pitch_gobs * 64;
        layout.block_height_log2 = block_height_log2;
    } else {
        layout.pitch = Common::AlignUp(u64{layout.width} * 4, 64);
        layout.block_height_log2 = 7;
    }
    const u64 block_rows = u64{1} << layout.block_height_log2;
    layout.size = layout.pitch * Common::AlignUp(u64{layout.height}, block_rows);
    layout.alignment = std::max<u64>(64 * block_rows, 0x1000);
    return layout;
}

// Video decoder output images (nn::codec image pools, gsv 991/911/961). The preference
// (MakeDecodeImagePreference) holds an output layout code at word 1 and (width - 1) |
// (height - 1) << 16 at word 2. Codes come in pairs, one per CodecMode: 1/4 NV12 (format 3, what
// the movie players use), 2/5 BGRA, 3/6 RGBA; the HDR codes (10-13) are written as RGBA. The
// server picks the layout and describes it to the client with gsv 961: here pitch-linear rows,
// NV12's half-height chroma plane below the luma plane, each plane padded to 128 rows.
struct Nx2DecoderImageLayout {
    u32 code;
    u32 width;
    u32 height;
    Tegra::Host1x::Nx2PictureFormat format;
    u64 pitch;
    u64 chroma_offset;
    u64 size;
};

inline constexpr u32 Nx2MaxDecoderImageDimension = 8192;
inline constexpr u64 Nx2MaxDecoderImageBytes = 256ULL << 20; ///< 256 MiB (8192x8192 RGBA8)

inline Nx2DecoderImageLayout Nx2CalculateDecoderImageLayout(const u32* preference) {
    using Tegra::Host1x::Nx2PictureFormat;
    Nx2DecoderImageLayout layout{};
    layout.code = preference[1];
    layout.width = std::clamp<u32>((preference[2] & 0xFFFFU) + 1U, 1U, Nx2MaxDecoderImageDimension);
    layout.height = std::clamp<u32>((preference[2] >> 16) + 1U, 1U, Nx2MaxDecoderImageDimension);
    switch (layout.code) {
    case 1:
    case 4:
        layout.format = Nx2PictureFormat::Nv12;
        break;
    case 2:
    case 5:
        layout.format = Nx2PictureFormat::Bgra8;
        break;
    default:
        layout.format = Nx2PictureFormat::Rgba8;
        break;
    }
    const bool nv12 = layout.format == Nx2PictureFormat::Nv12;
    constexpr u64 BlockRows = 128;
    layout.pitch = Common::AlignUp(u64{layout.width} * (nv12 ? 1ULL : 4ULL), 64ULL);
    layout.chroma_offset = layout.pitch * Common::AlignUp(u64{layout.height}, BlockRows);
    layout.size =
        layout.chroma_offset +
        (nv12 ? layout.pitch * Common::AlignUp((u64{layout.height} + 1ULL) / 2ULL, BlockRows)
              : 0ULL);
    return layout;
}

/// Whether a decoder output image's layout fits inside its backing guest memory object and the
/// host allocation ceiling before WriteImage resizes host buffers.
[[nodiscard]] inline bool Nx2DecoderImageWriteFits(const Nx2DecoderImageLayout& layout,
                                                   u64 image_offset, u64 backing_size) noexcept {
    if (layout.size == 0 || layout.size > Nx2MaxDecoderImageBytes) {
        return false;
    }
    if (layout.width == 0 || layout.width > Nx2MaxDecoderImageDimension || layout.height == 0 ||
        layout.height > Nx2MaxDecoderImageDimension) {
        return false;
    }
    if (image_offset > backing_size || layout.size > backing_size - image_offset) {
        return false;
    }
    return true;
}

inline Nvidia::NvCore::SyncpointManager* TryNvdrvSyncpoints(Core::System& system) {
    auto nvdrv = system.ServiceManager().GetService<Nvidia::NVDRV>("nvdrv", true);
    if (nvdrv == nullptr) {
        return nullptr;
    }
    auto module = nvdrv->GetModule();
    if (module == nullptr) {
        return nullptr;
    }
    return &module->GetContainer().GetSyncpointManager();
}

// True the first time a Switch 2 video command is seen, so each one is logged once in full and new
// or unexpected commands stand out.
inline bool Nx2FirstVideoCommand(std::string_view service, u32 command) {
    static std::mutex mutex;
    static std::set<std::pair<std::string, u32>> seen;
    std::scoped_lock lk{mutex};
    return seen.emplace(std::string{service}, command).second;
}

struct Nx2SyncptMemoryLayout {
    static constexpr u32 ValuesOffset = 0x40;   // RO, u64 per syncpoint
    static constexpr u32 RoSummaryOffset = 0x1040;
    static constexpr u32 RoBitsOffset = 0x1100; // RO, up to 0x40 u64 words
    static constexpr u32 RwSummaryOffset = 0x0;
    static constexpr u32 RwBitsOffset = 0x100;  // RW, up to 0x40 u64 words
    static constexpr u32 MaxSyncpoints = (0x1000U - ValuesOffset) / 8U;
};

template <typename ReadRwFn, typename ReadRoFn, typename WriteRoFn>
inline bool Nx2PollSyncptPages(Tegra::Host1x::SyncpointManager& manager,
                               Tegra::Host1x::SyncpointManager::GuestMirrorHandle mirror_handle,
                               u32 count, u64& last_rw_summary, bool& has_last_rw_summary,
                               ReadRwFn&& read_rw64, ReadRoFn&& read_ro64,
                               WriteRoFn&& write_ro64) {
    const u32 clamped_count = (std::min)(count, Nx2SyncptMemoryLayout::MaxSyncpoints);
    const u32 words = (clamped_count + 63U) / 64U;
    std::array<u64, Tegra::Host1x::SyncpointManager::NUM_MOVED_WORDS> armed_words{};
    bool acked = false;
    for (u32 w = 0; w < words; ++w) {
        const u64 rw_bits = read_rw64(Nx2SyncptMemoryLayout::RwBitsOffset + u64{w} * 8);
        if (w < armed_words.size()) {
            armed_words[w] = rw_bits;
        }
        const u64 ro_offset = Nx2SyncptMemoryLayout::RoBitsOffset + u64{w} * 8;
        if (read_ro64(ro_offset) != rw_bits) {
            write_ro64(ro_offset, rw_bits);
            acked = true;
        }
    }
    // Wake already-armed waits when their syncpoint moved: re-arming leaves rw_bits == ro_bits,
    // and the mirror already updated the value page.
    const auto moved = manager.TakeMovedGuestForMirror(mirror_handle);
    for (u32 w = 0; w < (std::min)(words, static_cast<u32>(moved.size())); ++w) {
        if ((armed_words[w] & moved[w]) != 0) {
            acked = true;
            break;
        }
    }
    const u64 rw_summary = read_rw64(Nx2SyncptMemoryLayout::RwSummaryOffset);
    if (!has_last_rw_summary || rw_summary != last_rw_summary) {
        write_ro64(Nx2SyncptMemoryLayout::RoSummaryOffset, rw_summary);
        last_rw_summary = rw_summary;
        has_last_rw_summary = true;
    }
    return acked;
}

} // namespace Service
