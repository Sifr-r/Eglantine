// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "common/thread.h"
#include "core/core.h"
#include "core/core_timing.h"
#include "core/hle/kernel/k_event.h"
#include "core/hle/kernel/k_process.h"
#include "core/hle/kernel/k_readable_event.h"
#include "core/hle/kernel/k_thread.h"
#include "core/hle/kernel/kernel.h"
#include "core/hle/service/nvdrv/devices/nx2_stub_device.h"
#include "core/hle/service/nx2_gsv/video_session.h"
#include "core/memory.h"
#include "core/nx2_session_state.h"
#include "video_core/gpu.h"
#include "video_core/host1x/host1x.h"
#include "video_core/host1x/nx2_video_decoder.h"
#include "video_core/textures/decoders.h"

namespace Service {

INx2VideoSession::INx2VideoSession(Core::System& system_, std::shared_ptr<Nx2NativeObjects> objects_,
                          const char* name)
    : ServiceFramework{system_, name}, m_context{system_, name},
      m_objects{std::move(objects_)} {
    RegisterHandlersTipc({
        {1, &INx2VideoSession::CreateDecoderService, "CreateVideoDecoderSession"},
        {3, &INx2VideoSession::GetEvent, "GetInputEvent"},
        {6, &INx2VideoSession::Succeed, "Start"},
        {8, &INx2VideoSession::Flush, "Flush"},
        {101, &INx2VideoSession::Configure, "Configure"},
        {109, &INx2VideoSession::SubmitInput, "Decode"},
        {115, &INx2VideoSession::Finalize, "FinalizeVideoDecoder"},
        {200, &INx2VideoSession::Succeed, "InitializeVideoDecoderWithTransferMemory"},
        {201, &INx2VideoSession::Succeed, "InitializeWithFlag"},
        {202, &INx2VideoSession::Succeed, "InitializeWithFlagAndValue"},
        {207, &INx2VideoSession::Flush, "Stop"},
        {210, &INx2VideoSession::Succeed, "InitializeVideoDecoderWithRemoteMemory"},
        {212, &INx2VideoSession::UnregisterBuffer, "UnbindFrame"},
        {213, &INx2VideoSession::GetOutputInfo, "GetFrame"},
        {311, &INx2VideoSession::RegisterBuffer, "BindFrame"},
        {314, &INx2VideoSession::ReleaseBuffer, "DestroyFrame"},
        {400, &INx2VideoSession::SubmitInput, "Decode2"},
    });
}

INx2VideoSession::~INx2VideoSession() {
    if (m_worker.joinable()) {
        {
            std::scoped_lock lk{m_mutex};
            m_quit = true;
        }
        m_cv.notify_all();
        m_worker.join();
    }
    if (m_movie_program_id == 0x0400C3F00006E000ULL && m_width >= 1920) {
        m_objects->mkw_movie_activity.Reset();
    }
    // The ready timer runs on the HostTiming thread: clear its event under its lock first.
    {
        std::scoped_lock lk{m_ready->mutex};
        m_ready->event = nullptr;
    }
    if (m_ready_timer) {
        system.CoreTiming().UnscheduleEvent(m_ready_timer);
    }
    if (m_event != nullptr) {
        m_context.CloseEvent(m_event);
    }
    if (m_syncpoint != NoSyncpoint) {
        if (auto* syncpoint_allocator = TryNvdrvSyncpoints(system);
            syncpoint_allocator != nullptr) {
            syncpoint_allocator->FreeSyncpoint(m_syncpoint);
        }
    }
}

void INx2VideoSession::Log(HLERequestContext& ctx, std::string_view what) {
    const auto* w = ctx.CommandBuffer();
    if (Nx2FirstVideoCommand(GetServiceName(), ctx.GetCommand())) {
        LOG_INFO(Service, "{} TIPC {} {} (first use): words {:08x}", GetServiceName(),
                 ctx.GetCommand(), what, fmt::join(std::span<const u32>{w, 12}, " "));
    } else if (static const bool trace = std::getenv("EDEN_NX2_VDEC_TRACE") != nullptr; trace) {
        // EDEN_NX2_VDEC_TRACE=1: every video decoder call at Info level.
        LOG_INFO(Service, "{} TIPC {} {}: [2]={:#x} [3]={:#x} [4]={:#x} [5]={:#x}",
                 GetServiceName(), ctx.GetCommand(), what, w[2], w[3], w[4], w[5]);
    } else {
        LOG_DEBUG(Service, "{} TIPC {} {}: [2]={:#x} [3]={:#x} [4]={:#x} [5]={:#x}",
                  GetServiceName(), ctx.GetCommand(), what, w[2], w[3], w[4], w[5]);
    }
}

void INx2VideoSession::CreateDecoderService(HLERequestContext& ctx) {
    Log(ctx, "create decoder service");
    ReturnRawSession(system, ctx,
                     std::make_shared<INx2VideoSession>(system, m_objects, "nx2:vdecsvc"));
}

void INx2VideoSession::Succeed(HLERequestContext& ctx) {
    Log(ctx, "");
    TipcReplyWords(ctx, {});
}

void INx2VideoSession::Configure(HLERequestContext& ctx) {
    const auto* w = ctx.CommandBuffer();
    std::string codec;
    std::span<const u8> name_buf;
    if (!ctx.BufferDescriptorA().empty()) {
        name_buf = ctx.ReadBufferA(0);
        codec.assign(reinterpret_cast<const char*>(name_buf.data()),
                     strnlen(reinterpret_cast<const char*>(name_buf.data()), name_buf.size()));
    }
    if (name_buf.empty() && !ctx.BufferDescriptorX().empty()) {
        name_buf = ctx.ReadBufferX(0);
        codec.assign(reinterpret_cast<const char*>(name_buf.data()),
                     strnlen(reinterpret_cast<const char*>(name_buf.data()), name_buf.size()));
    }
    if (!name_buf.empty()) {
        if (codec.empty()) {
            const std::string_view sv{reinterpret_cast<const char*>(name_buf.data()), name_buf.size()};
            for (const auto& candidate : {"video/avc", "video/vp9", "video/vp8", "video/hevc"}) {
                if (sv.find(candidate) != std::string_view::npos) {
                    codec = candidate;
                    break;
                }
            }
        }
        if (codec.empty()) {
            LOG_INFO(Service, "{} configure: no codec name in {:02x}", GetServiceName(),
                     fmt::join(name_buf, " "));
        }
    }
    Log(ctx, "configure");
    LOG_INFO(Service, "{} configure codec \"{}\" {}x{} rate {}", GetServiceName(), codec, w[5],
             w[6], w[7]);
    {
        std::scoped_lock lk{m_mutex};
        m_codec = std::move(codec);
        m_width = w[5];
        m_height = w[6];
        m_clock_offset.reset();
        const auto* process = ctx.GetThread().GetOwnerProcess();
        m_movie_program_id = process ? process->GetProgramId() : 0;
    }
    if (!m_worker.joinable()) {
        m_worker = std::thread{[this] { DecodeLoop(); }};
    }
    TipcReplyWords(ctx, {});
}

void INx2VideoSession::GetEvent(HLERequestContext& ctx) {
    Log(ctx, "event");
    if (m_event == nullptr) {
        m_event = m_context.CreateEvent(fmt::format("{}:Ready", GetServiceName()));
        if (m_event == nullptr) {
            IPC::ResponseBuilder rb{ctx, 2};
            rb.Push(Kernel::ResultOutOfResource);
            return;
        }
        // The client attaches it auto-clearing, so one signal is consumed by the first wait:
        // while the input queue has room, re-signal every 4 ms; a spurious wake only makes it
        // check again.
        {
            std::scoped_lock lk{m_ready->mutex};
            m_ready->event = m_event;
        }
        m_ready_timer = Core::Timing::CreateEvent(
            "nx2:vdec ready",
            [ready = m_ready, &kernel = system.Kernel()](
                s64, std::chrono::nanoseconds) -> std::optional<std::chrono::nanoseconds> {
                std::scoped_lock lk{ready->mutex};
                if (ready->event != nullptr && ready->room.load(std::memory_order_relaxed)) {
                    ready->event->Signal(kernel);
                }
                return std::nullopt;
            });
        constexpr std::chrono::nanoseconds ReadyInterval{std::chrono::milliseconds{4}};
        system.CoreTiming().ScheduleLoopingEvent(ReadyInterval, ReadyInterval, m_ready_timer);
    }
    m_event->Signal(system.Kernel());
    IPC::ResponseBuilder rb{ctx, 2, 1, 0};
    rb.Push(ResultSuccess);
    rb.PushCopyObjects(ctx, m_event->GetReadableEvent());
}

// Queues an output image for the next decoded frame; returns the NativeSyncHandle words that
// signal once that frame is in it.
std::array<u32, 4> INx2VideoSession::HandOut(u32 image, std::optional<Fence> release_fence) {
    if (m_syncpoint == NoSyncpoint) {
        auto* const syncpoint_allocator = TryNvdrvSyncpoints(system);
        if (syncpoint_allocator == nullptr) {
            return {};
        }
        m_syncpoint = syncpoint_allocator->AllocateSyncpoint(false);
        m_sync_base = system.Host1x().GetSyncpointManager().GetGuestSyncpointValue(m_syncpoint);
        LOG_INFO(Service, "{} counts decoded frames on syncpoint {} from {}",
                 GetServiceName(), m_syncpoint, m_sync_base);
    }
    u32 value;
    {
        std::scoped_lock lk{m_mutex};
        m_free.push_back(image);
        m_registered.insert(image);
        if (release_fence) {
            m_release_fences[image] = *release_fence;
        }
        // After the end of a stream nothing fills an image again, so a release completes at
        // once: its fence is the syncpoint's current value. Mario Kart World releases its
        // images after a movie ends and waits for the returned fences; a fence for a frame
        // that never comes hung the game on a black screen after its title movie.
        static const bool release_now = [] {
            const char* env_value = std::getenv("EDEN_NX2_VDEC_EOS_RELEASE_NOW");
            return env_value != nullptr && env_value[0] != '0';
        }();
        if (release_now && release_fence && m_stream_ended && m_inputs.empty() &&
            m_decoded.empty()) {
            const u32 reached = static_cast<u32>(
                system.Host1x().GetSyncpointManager().GetGuestSyncpointValue(m_syncpoint));
            m_sync_base = reached;
            m_handed = 0;
            m_completed_ahead = 0;
            value = reached;
        } else {
            value = m_sync_base + ++m_handed;
        }
    }
    m_cv.notify_one();
    return {~m_syncpoint, 0, value, 0};
}

void INx2VideoSession::RegisterBuffer(HLERequestContext& ctx) {
    Log(ctx, "register output");
    const auto handle = HandOut(ctx.CommandBuffer()[2], std::nullopt);
    TipcReplyWords(ctx, {handle[0], handle[1], handle[2], handle[3]});
}

void INx2VideoSession::ReleaseBuffer(HLERequestContext& ctx) {
    const auto* w = ctx.CommandBuffer();
    Log(ctx, "release output");
    const auto handle = HandOut(w[2], Fence{~w[4], w[6]});
    TipcReplyWords(ctx, {handle[0], handle[1], handle[2], handle[3]});
}

void INx2VideoSession::UnregisterBuffer(HLERequestContext& ctx) {
    Log(ctx, "unregister output");
    const u32 image = ctx.CommandBuffer()[2];
    {
        std::scoped_lock lk{m_mutex};
        const size_t erased = std::erase(m_free, image);
        if (erased > 0 && m_completed_ahead > 0) {
            const u32 drop =
                static_cast<u32>((std::min)(erased, static_cast<size_t>(m_completed_ahead)));
            m_completed_ahead -= drop;
        }
        m_registered.erase(image);
        m_release_fences.erase(image);
    }
    TipcReplyWords(ctx, {});
}

void INx2VideoSession::SubmitInput(HLERequestContext& ctx) {
    const auto* w = ctx.CommandBuffer();
    // Words 2-4 are the A descriptor of the compressed frame (400: 5-7 that of its information
    // block), the data words follow.
    const size_t words = 2 + 3 * ctx.BufferDescriptorA().size();
    const u64 pts = u64{w[words]} | (u64{w[words + 1]} << 32);
    const bool end = (w[words + 2] & 0xFF) != 0;
    Log(ctx, "submit");
    Input input{{}, pts, end};
    if (!ctx.BufferDescriptorA().empty()) {
        const auto data = ctx.ReadBufferA(0);
        input.data.assign(data.begin(), data.end());
    }
    {
        std::scoped_lock lk{m_mutex};
        m_inputs.push_back(std::move(input));
        m_stream_ended = false;
        m_ready->room.store(!end && m_inputs.size() < MaxQueuedInputs, std::memory_order_relaxed);
    }
    m_cv.notify_one();
    const u64 id = ++m_submitted;
    TipcReplyWords(ctx, {static_cast<u32>(id), static_cast<u32>(id >> 32)});
}

// Flush (8) and Stop (207): drop queued input and frames not yet in an image. Images already
// handed out keep their place, so the sync values stay in step with the client's ring.
void INx2VideoSession::Flush(HLERequestContext& ctx) {
    Log(ctx, ctx.GetCommand() == 8 ? "flush" : "stop");
    {
        std::scoped_lock lk{m_mutex};
        m_inputs.clear();
        m_flush = true;
        m_stream_ended = false;
        m_clock_offset.reset();
        m_ready->room.store(true, std::memory_order_relaxed);
        // Only Stop: Bananza flushes (8) after its movies end and treats every completed
        // fence as a frame to acquire.
        if (ctx.GetCommand() == 207) {
            CompleteHandedFences();
        }
    }
    m_cv.notify_one();
    TipcReplyWords(ctx, {});
}

void INx2VideoSession::Finalize(HLERequestContext& ctx) {
    Log(ctx, "finalize");
    {
        std::scoped_lock lk{m_mutex};
        CompleteHandedFences();
        m_clock_offset.reset();
    }
    TipcReplyWords(ctx, {});
}

bool INx2VideoSession::PacingEnabled() {
    // EDEN_NX2_VDEC_PACE=0: hand out every decoded frame, however late.
    static const bool enabled = [] {
        const char* value = std::getenv("EDEN_NX2_VDEC_PACE");
        return value == nullptr || value[0] != '0';
    }();
    return enabled;
}

s64 INx2VideoSession::HostTimeUs() {
    return std::chrono::duration_cast<std::chrono::microseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

// Starts or corrects the movie clock from a frame the client just acquired (m_mutex held).
// The clock never runs behind a frame the client already shows, except one handed out right
// after a drop: it is early only because of the drop. Clients that queue frames ahead of
// showing them (Hyrule Warriors holds all its images) would otherwise pull the clock earlier
// with every drop, and the drops feed themselves until about every other frame goes.
void INx2VideoSession::AnchorClock(u64 pts, bool after_drop) {
    const s64 now = HostTimeUs();
    const s64 offset = now - static_cast<s64>(pts);
    if (!m_clock_offset || now - m_last_acquire > PauseGap || pts < m_last_acquired_pts ||
        (offset < *m_clock_offset && !after_drop) ||
        offset - *m_clock_offset > MaxCatchUp) {
        m_clock_offset = offset;
    }
    m_last_acquire = now;
    m_last_acquired_pts = pts;
}

// The pts the movie's audio has reached, if the client shows frames yet (m_mutex held).
std::optional<u64> INx2VideoSession::DuePts() {
    if (!m_clock_offset) {
        return std::nullopt;
    }
    const s64 now = HostTimeUs();
    const s64 due = now - *m_clock_offset;
    // Nothing acquired for a while: paused; the next acquire restarts the clock.
    if (due < 0 || now - m_last_acquire > PauseGap) {
        return std::nullopt;
    }
    return static_cast<u64>(due);
}

// Games such as Ocarina of Time show one decoded frame per frame they draw and never skip
// one, while the movie's audio plays in real time: below the movie's frame rate the picture
// falls further behind the sound. Drop decoded frames a later frame has already overtaken
// (m_mutex held). Returns true when the only frame left is late and more input is queued:
// decode on before filling an image.
bool INx2VideoSession::DropOvertakenFrames() {
    if (!PacingEnabled() || m_decoded.empty()) {
        return false;
    }
    const auto due = DuePts();
    // A frame before the last one the client took: the movie looped or jumped back. The
    // clock restarts when the client takes it; until then every frame would look late.
    if (!due || m_decoded.front().pts < m_last_acquired_pts ||
        ClientHeldImages() > MaxHeldForPacing) {
        m_dropped_in_a_row = 0;
        return false;
    }
    while (m_decoded.size() >= 2 && m_dropped_in_a_row < MaxDroppedInARow) {
        const Decoded& front = m_decoded[0];
        const Decoded& next = m_decoded[1];
        if (front.end || !front.picture || next.pts <= front.pts || next.pts > *due) {
            break;
        }
        m_decoded.pop_front();
        ++m_frames_dropped;
        ++m_dropped_in_a_row;
    }
    const Decoded& front = m_decoded.front();
    return m_decoded.size() == 1 && !m_inputs.empty() && !front.end &&
           m_dropped_in_a_row < MaxDroppedInARow && front.pts + m_frame_interval < *due;
}

// Output images the client has acquired and not given back yet (m_mutex held).
size_t INx2VideoSession::ClientHeldImages() const {
    const size_t ours = m_free.size() + m_outputs.size();
    return m_registered.size() > ours ? m_registered.size() - ours : 0;
}

// Advances the decoder's syncpoint to the last value handed out (m_mutex held).
void INx2VideoSession::CompleteHandedFences() {
    if (m_syncpoint == NoSyncpoint) {
        return;
    }
    auto& syncpoints = system.Host1x().GetSyncpointManager();
    const u32 target = m_sync_base + m_handed;
    u32 current = static_cast<u32>(syncpoints.GetGuestSyncpointValue(m_syncpoint));
    u32 advanced = 0;
    while (static_cast<s32>(target - current) > 0) {
        syncpoints.IncrementGuest(m_syncpoint);
        ++current;
        ++advanced;
    }
    const u32 active_frames = static_cast<u32>(m_free.size() + (m_writing_image ? 1U : 0U));
    m_completed_ahead = (std::min)(m_completed_ahead + advanced, active_frames);
}

void INx2VideoSession::GetOutputInfo(HLERequestContext& ctx) {
    Log(ctx, "output info");
    std::optional<Output> output;
    {
        std::scoped_lock lk{m_mutex};
        if (!m_outputs.empty()) {
            output = m_outputs.front();
            m_outputs.pop_front();
            AnchorClock(output->pts, output->after_drop);
        }
    }
    if (!output) {
        // Nothing finished: the code the client's own Acquire uses for an empty ring.
        IPC::ResponseBuilder rb{ctx, 2};
        rb.PushRaw<u32>(0x1c286f);
        return;
    }
    const u64 pts_ns = output->pts * 1000;
    TipcReplyWords(ctx, {output->image, output->width, output->height, output->width,
                         output->height, 0, static_cast<u32>(pts_ns),
                         static_cast<u32>(pts_ns >> 32), output->end ? 1U : 0U, 0, 0, 0, 0,
                         0, 0, 0});
}

// The decode thread: turns queued input into decoded frames and decoded frames into output
// images, in order.
void INx2VideoSession::DecodeLoop() {
    Common::SetCurrentThreadName("nx2:vdec");
    std::unique_ptr<Tegra::Host1x::Nx2VideoDecoder> decoder;
    std::vector<Tegra::Host1x::Nx2Picture> pictures;
    std::vector<u8> bytes;
    std::unique_lock lk{m_mutex};
    while (true) {
        m_cv.wait(lk, [&] {
            return m_quit || m_flush || (!m_decoded.empty() && !m_free.empty()) ||
                   (!m_inputs.empty() && m_decoded.size() < MaxDecodedAhead);
        });
        if (m_quit) {
            return;
        }
        if (m_flush) {
            m_flush = false;
            m_decoded.clear();
            m_last_decoded_pts = 0;
            m_dropped_in_a_row = 0;
            if (MkwMovieActivity::IsLargeMovie(m_movie_program_id, m_width)) {
                m_objects->mkw_movie_activity.Reset();
            }
            if (decoder) {
                lk.unlock();
                decoder->Reset();
                lk.lock();
            }
            continue;
        }
        if (!m_decoded.empty() && !m_free.empty() && !DropOvertakenFrames()) {
            const bool after_drop = m_dropped_in_a_row > 0;
            m_dropped_in_a_row = 0;
            Decoded frame = std::move(m_decoded.front());
            m_decoded.pop_front();
            const u32 image = m_free.front();
            m_free.pop_front();
            std::optional<Fence> fence;
            if (const auto it = m_release_fences.find(image); it != m_release_fences.end()) {
                fence = it->second;
                m_release_fences.erase(it);
            }
            m_writing_image = true;
            lk.unlock();
            if (fence) {
                WaitForRelease(*fence);
            }
            const auto [width, height] = WriteImage(decoder.get(), image, frame, bytes);
            lk.lock();
            m_writing_image = false;
            // Even an image written during a flush counts: the client waits for its value.
            if (!m_flush && frame.picture && frame.picture->frame &&
                MkwMovieActivity::IsLargeMovie(m_movie_program_id, frame.picture->width)) {
                m_objects->mkw_movie_activity.RecordFrame(std::chrono::steady_clock::now());
            }
            m_outputs.push_back({image, width, height, frame.pts, frame.end, after_drop});
            if (frame.end) {
                m_stream_ended = true;
                m_ready->room.store(false, std::memory_order_relaxed);
            }
            if (m_completed_ahead > 0) {
                --m_completed_ahead;
            } else if (m_syncpoint != NoSyncpoint) {
                auto& syncpoints = system.Host1x().GetSyncpointManager();
                const u32 target = m_sync_base + m_handed;
                const u32 current =
                    static_cast<u32>(syncpoints.GetGuestSyncpointValue(m_syncpoint));
                if (static_cast<s32>(target - current) > 0) {
                    syncpoints.IncrementGuest(m_syncpoint);
                }
            }
            ++m_frames_out;
            if (m_frames_out == 1 || (m_frames_out % 600) == 0 || frame.end) {
                LOG_INFO(Service,
                         "{} frame {} ({}x{}, pts {} us{}) in image {}, {} late dropped, "
                         "client holds {} of {} images",
                         GetServiceName(), m_frames_out, width, height, frame.pts,
                         frame.end ? ", end of stream" : "", image, m_frames_dropped,
                         ClientHeldImages(), m_registered.size());
            }
            continue;
        }
        Input input = std::move(m_inputs.front());
        m_inputs.pop_front();
        if (!m_stream_ended) {
            m_ready->room.store(m_inputs.size() < MaxQueuedInputs, std::memory_order_relaxed);
        }
        std::string codec = m_codec;
        if (codec.empty() && Tegra::Host1x::IsH264Stream(input.data)) {
            codec = "video/avc";
            m_codec = codec;
            LOG_INFO(Service, "{} empty codec, detected H.264 stream: using \"{}\"",
                     GetServiceName(), codec);
        }
        lk.unlock();
        if (!decoder || decoder->Name() != codec) {
            decoder = std::make_unique<Tegra::Host1x::Nx2VideoDecoder>(codec);
        }
        pictures.clear();
        decoder->Decode(input.data, input.pts, pictures);
        if (input.end) {
            decoder->Drain(pictures);
        }
        if (!pictures.empty()) {
            if (const auto nx2_session = system.EnsureNx2Session()) {
                nx2_session->SetVideoLastFrameNs(
                    std::chrono::steady_clock::now().time_since_epoch().count());
            }
        }
        lk.lock();
        if (m_flush) {
            continue;
        }
        for (auto& picture : pictures) {
            const u64 pts = picture.pts;
            if (pts > m_last_decoded_pts && pts - m_last_decoded_pts <= 100'000) {
                m_frame_interval = pts - m_last_decoded_pts;
            }
            m_last_decoded_pts = pts;
            m_decoded.push_back({std::move(picture), pts, false});
        }
        if (input.end) {
            // The client stops at the frame marked end of stream; give it one even when the
            // last input held no picture.
            if (m_decoded.empty()) {
                m_decoded.push_back({std::nullopt, input.pts, true});
            } else {
                m_decoded.back().end = true;
            }
        }
    }
}

// Waits (bounded) until the client's reads of an image it gave back have passed.
void INx2VideoSession::WaitForRelease(const Fence& fence) {
    if (fence.syncpoint >= HostSyncpoints) {
        return;
    }
    auto& syncpoints = system.Host1x().GetSyncpointManager();
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds{100};
    while (!syncpoints.IsReadyGuest(fence.syncpoint, fence.value) &&
           std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds{1});
    }
}

// Writes a decoded frame into an output image; returns the size the frame reports.
std::pair<u32, u32> INx2VideoSession::WriteImage(Tegra::Host1x::Nx2VideoDecoder* decoder, u32 image_id,
                               const Decoded& frame, std::vector<u8>& bytes) {
    u64 address{};
    u64 backing_size{};
    u64 image_offset{};
    Nx2DecoderImageLayout layout{};
    bool block_linear{};
    {
        std::scoped_lock lk{m_objects->mutex};
        const auto image = m_objects->images.find(image_id);
        if (image == m_objects->images.end()) {
            return {m_width, m_height};
        }
        layout = Nx2CalculateDecoderImageLayout(image->second.preference.data());
        block_linear = image->second.gpu_read &&
                       layout.format != Tegra::Host1x::Nx2PictureFormat::Nv12;
        const auto memory = m_objects->memories.find(image->second.memory);
        if (memory != m_objects->memories.end() && memory->second.address != 0) {
            image_offset = image->second.offset;
            backing_size = memory->second.size;
            if (image_offset <= backing_size &&
                memory->second.address <= (std::numeric_limits<u64>::max)() - image_offset) {
                address = memory->second.address + image_offset;
            }
        }
    }
    if (!frame.picture || decoder == nullptr || address == 0 ||
        !Nx2DecoderImageWriteFits(layout, image_offset, backing_size) ||
        system.ApplicationProcess() == nullptr) {
        if (address != 0 && !Nx2DecoderImageWriteFits(layout, image_offset, backing_size)) {
            LOG_ERROR(
                Service,
                "nx2:vdec WriteImage rejected image={} size={:#x} offset={:#x} backing={:#x}",
                image_id, layout.size, image_offset, backing_size);
        }
        return {std::min(m_width, layout.width), std::min(m_height, layout.height)};
    }
    // A frame larger than the image is scaled down to it.
    const u32 width = std::min(frame.picture->width, layout.width);
    const u32 height = std::min(frame.picture->height, layout.height);
    bytes.resize(static_cast<std::size_t>(layout.size));
    auto& memory = system.ApplicationMemory();
    if (block_linear) {
        // Read on the GPU: RGBA (the blit's format 0xd5) in the native block-linear layout,
        // 16-GOB blocks, as our Eden tree writes these images.
        decoder->Render(*frame.picture, Tegra::Host1x::Nx2PictureFormat::Rgba8, width, height,
                        layout.pitch, 0, bytes);
        m_tiled.resize(static_cast<std::size_t>(layout.size));
        Tegra::Texture::SwizzleTexture(m_tiled, bytes, 4, static_cast<u32>(layout.pitch / 4),
                                       layout.height, 1, 4, 0, 1, true);
        memory.WriteBlock(address, m_tiled.data(), m_tiled.size());
        const auto nx2_session = system.Nx2Session();
        if (const auto device =
                nx2_session ? nx2_session->GpuMemoryRegistry().DeviceAddressOf(address)
                            : std::nullopt) {
            system.GPU().InvalidateRegion(*device, m_tiled.size());
        }
        return {width, height};
    }
    decoder->Render(*frame.picture, layout.format, width, height, layout.pitch,
                    layout.chroma_offset, bytes);
    DumpFrame(bytes, layout, width, height);
    memory.WriteBlock(address, bytes.data(), layout.pitch * height);
    if (layout.format == Tegra::Host1x::Nx2PictureFormat::Nv12) {
        memory.WriteBlock(address + layout.chroma_offset, bytes.data() + layout.chroma_offset,
                          layout.pitch * ((height + 1) / 2));
    }
    // The game samples the image on the GPU: drop the texture cache's copy of the old frame.
    const auto nx2_session = system.Nx2Session();
    if (const auto device =
            nx2_session ? nx2_session->GpuMemoryRegistry().DeviceAddressOf(address)
                        : std::nullopt) {
        system.GPU().InvalidateRegion(*device, layout.size);
    }
    return {width, height};
}

// EDEN_NX2_VDEC_DUMP=<dir>: save the luma of every 120th decoded frame, a quarter of its size,
// as nx2-vdec-<frame>.pgm (to check what the decoder wrote, apart from how the game shows it).
void INx2VideoSession::DumpFrame(const std::vector<u8>& bytes, const Nx2DecoderImageLayout& layout, u32 width,
               u32 height) {
    static const char* const directory = std::getenv("EDEN_NX2_VDEC_DUMP");
    if (directory == nullptr || (m_frames_out % 120) != 0) {
        return;
    }
    const u32 bpp = layout.format == Tegra::Host1x::Nx2PictureFormat::Nv12 ? 1 : 4;
    const u32 w = width / 4;
    const u32 h = height / 4;
    const std::string path = fmt::format("{}/nx2-vdec-{:05}.pgm", directory, m_frames_out + 1);
    if (std::FILE* file = std::fopen(path.c_str(), "wb")) {
        std::fprintf(file, "P5 %u %u 255\n", w, h);
        for (u32 y = 0; y < h; ++y) {
            for (u32 x = 0; x < w; ++x) {
                std::fputc(bytes[y * 4 * layout.pitch + x * 4 * bpp], file);
            }
        }
        std::fclose(file);
    }
}

} // namespace Service
