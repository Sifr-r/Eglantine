// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <array>
#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "core/core_timing.h"
#include "core/hle/service/kernel_helpers.h"
#include "core/hle/service/nx2_gsv/common.h"
#include "video_core/host1x/nx2_video_decoder.h"

namespace Kernel {
class KEvent;
}

namespace Service {

// The Switch 2 video decoder (nn::codec::video::detail::ipc). gsv 902/906/1002 hand out a session
// whose TIPC 1 (CreateVideoDecoderService: handle at word 3, result at word 4) creates a decoder
// service, another session of this class. Layouts read from the SDK's nn::codec VP9 decoder:
// - 200(copy handle: work buffer transfer memory, u64 size, u32, u32, u32): initialize. 201 adds a
//   fourth u32 (a flag that 200 leaves at 1) and 202 that and a u64: the same initialization.
//   210(copy handle, u32 x4) replies only a result.
// - 101(A: codec name, "video/vp9\0"; u32 width, u32 height, u32 rate, u32): configure.
// - 3(): the submission-ready event (copy handle at word 3, result at word 4).
// - 6 / 207 / 8: start / stop / flush; 115: finalize.
// - 311(u32 image id): register an output image (gsv 911 creates it); reply its NativeSyncHandle,
//   signalled once a frame has been decoded into the image. The client acquires output images in
//   registration/release order from a ring of its own (no IPC), so frames fill them in that order.
// - 314(u32 image id, u32, NativeSyncHandle): give an output image back; the image may be
//   rewritten once that handle (the client's reads) has passed. Reply the image's next handle.
// - 212(u32 image id): unregister it.
// - 109(A: one compressed frame, u64 pts in us, u8 end of stream): submit input; reply a u64.
//   400 is the same with a second A buffer after the frame, a 0x838-byte block of frame
//   information; the decoder here only needs the frame.
// - 213(): the next finished frame (16 words): u32 image id, u32 width, u32 height, u32 width,
//   u32 height, u32 colour space, TimeSpan pts (ns), u8 end of stream.
// A NativeSyncHandle is {u32 SyncCounterId (~syncpoint), u32 mode, u64 value}; clients wait on it
// with nx2:syncpt 103/201. Each decoder service owns a syncpoint that counts its finished frames.
// FFmpeg decodes on a thread of the session's own (a 1440p VP9 frame takes milliseconds, and the
// service thread also serves presents and syncpoint waits) into the layout gsv 961 describes.
class INx2VideoSession final : public ServiceFramework<INx2VideoSession> {
public:
    explicit INx2VideoSession(Core::System& system_, std::shared_ptr<Nx2NativeObjects> objects_,
                              const char* name);
    ~INx2VideoSession() override;

private:
    struct Input {
        std::vector<u8> data;
        u64 pts; // us
        bool end;
    };
    struct Decoded {
        std::optional<Tegra::Host1x::Nx2Picture> picture; // none: an empty end-of-stream frame
        u64 pts;
        bool end;
    };
    struct Output {
        u32 image;
        u32 width;
        u32 height;
        u64 pts;
        bool end;
        bool after_drop; // decoded frames were dropped just before this one
    };
    struct Fence {
        u32 syncpoint;
        u32 value;
    };
    struct ReadyState {
        std::mutex mutex;
        Kernel::KEvent* event{};
        std::atomic<bool> room{true}; ///< The input queue takes more frames
    };

    static constexpr u32 NoSyncpoint = ~0U;
    static constexpr size_t MaxQueuedInputs = 8;
    static constexpr size_t MaxDecodedAhead = 2; // decoded frames held while no image is free
    // Movie pacing (see DropOvertakenFrames): a longer gap between acquires is a pause, a longer
    // lag a jump in the stream; both restart the clock instead of dropping frames.
    static constexpr s64 PauseGap = 1'000'000;   // us
    static constexpr s64 MaxCatchUp = 3'000'000; // us
    static constexpr u32 MaxDroppedInARow = 30;
    // A client holding more output images than this queues frames and shows each at its own
    // time (Hyrule Warriors holds all of them): it keeps pace itself, so nothing is dropped.
    static constexpr size_t MaxHeldForPacing = 2;

    void Log(HLERequestContext& ctx, std::string_view what);
    void CreateDecoderService(HLERequestContext& ctx);
    void Succeed(HLERequestContext& ctx);
    void Configure(HLERequestContext& ctx);
    void GetEvent(HLERequestContext& ctx);
    std::array<u32, 4> HandOut(u32 image, std::optional<Fence> release_fence);
    void RegisterBuffer(HLERequestContext& ctx);
    void ReleaseBuffer(HLERequestContext& ctx);
    void UnregisterBuffer(HLERequestContext& ctx);
    void SubmitInput(HLERequestContext& ctx);
    void Flush(HLERequestContext& ctx);
    void Finalize(HLERequestContext& ctx);
    static bool PacingEnabled();
    static s64 HostTimeUs();
    void AnchorClock(u64 pts, bool after_drop);
    std::optional<u64> DuePts();
    bool DropOvertakenFrames();
    size_t ClientHeldImages() const;
    void CompleteHandedFences();
    void GetOutputInfo(HLERequestContext& ctx);
    void DecodeLoop();
    void WaitForRelease(const Fence& fence);
    std::pair<u32, u32> WriteImage(Tegra::Host1x::Nx2VideoDecoder* decoder, u32 image_id,
                                   const Decoded& frame, std::vector<u8>& bytes);
    void DumpFrame(const std::vector<u8>& bytes, const Nx2DecoderImageLayout& layout, u32 width,
                   u32 height);

    KernelHelpers::ServiceContext m_context;
    std::shared_ptr<Nx2NativeObjects> m_objects;
    Kernel::KEvent* m_event{};
    std::shared_ptr<ReadyState> m_ready = std::make_shared<ReadyState>();
    std::shared_ptr<Core::Timing::EventType> m_ready_timer;
    u64 m_submitted{};
    u32 m_syncpoint{NoSyncpoint}; ///< Counts finished frames (allocated at the first register)
    u32 m_sync_base{};            ///< Its value before the first frame
    std::vector<u8> m_tiled;      ///< Decode thread: block-linear copy of a frame (WriteImage)

    // Shared with the decode thread.
    std::mutex m_mutex;
    std::condition_variable m_cv;
    std::string m_codec;
    u32 m_width{};
    u32 m_height{};
    u64 m_movie_program_id{};
    u32 m_handed{}; ///< Output images handed out (registered or released) so far
    u64 m_frames_out{};
    u64 m_frames_dropped{};
    std::optional<s64> m_clock_offset; ///< Host time minus pts (us) of the frames the client shows
    s64 m_last_acquire{};              ///< Host time (us) of the client's last acquire
    u64 m_last_acquired_pts{};
    u64 m_frame_interval{16667}; ///< us, from consecutive decoded frames
    u64 m_last_decoded_pts{};
    u32 m_dropped_in_a_row{};
    std::deque<Input> m_inputs;
    std::deque<Decoded> m_decoded;     ///< Waiting for a free output image
    std::deque<u32> m_free;            ///< Output images, in the order the client acquires them
    std::map<u32, Fence> m_release_fences;
    std::deque<Output> m_outputs;      ///< Finished, for 213
    std::set<u32> m_registered;        ///< Output images the client has registered
    u32 m_completed_ahead{};           ///< Handed fences already completed by Stop/Finalize
    bool m_writing_image{};            ///< Decode thread unlocked m_mutex to write an image
    bool m_stream_ended{};             ///< End-of-stream frame handed out, nothing submitted since
    bool m_flush{};
    bool m_quit{};
    std::thread m_worker;
};

} // namespace Service
