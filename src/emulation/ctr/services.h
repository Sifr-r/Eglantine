// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "emulation/ctr/core_timing.h"
#include "emulation/ctr/kernel.h"
#include "emulation/ctr/memory.h"
#include "emulation/ctr/types.h"
#include "emulation/ctr/video.h"

namespace Emulation::Ctr {

// Citra-guided 3DS HLE Service Manager (srv:, gsp::Gpu, hid:USER, apt:U, cfg:u, dsp::DSP, fs:USER).
class ServiceManager {
public:
    ServiceManager() = default;

    void Reset(KernelSystem& kernel, MemorySystem& memory);

    // Installs port-connect and IPC-dispatch callbacks onto the kernel.
    void BindKernel(KernelSystem& kernel, MemorySystem& memory, VideoCore& video,
                    CoreTiming& timing);

    // Called once per frame to update HID shared memory ring buffers and signal GSP VBlank.
    void OnFrameUpdate(const InputState& input, KernelSystem& kernel, MemorySystem& memory,
                       VideoCore& video, CoreTiming& timing);

    // Signals a GSP interrupt into the guest's shared interrupt relay queue.
    void SignalGspInterrupt(GspInterruptId interrupt_id, KernelSystem& kernel, MemorySystem& memory);

    [[nodiscard]] KernelHandle HidSharedMemHandle() const {
        return hid_shared_mem_handle_;
    }
    [[nodiscard]] KernelHandle GspSharedMemHandle() const {
        return gsp_shared_mem_handle_;
    }

private:
    enum class ServiceKind : std::uint8_t {
        Srv,
        GspGpu,
        HidUser,
        AptU,
        CfgU,
        DspDsp,
        FsUser,
        Unknown,
    };

    struct SessionEntry {
        std::uint32_t id = 0;
        ServiceKind kind = ServiceKind::Unknown;
        std::string name;
    };

    std::optional<std::uint32_t> ConnectToPort(std::string_view port_name);
    ResultCode DispatchIpc(std::uint32_t session_id, std::uint32_t tls_vaddr, KernelSystem& kernel,
                           MemorySystem& memory, VideoCore& video, CoreTiming& timing);

    ResultCode HandleSrv(std::uint32_t cmd_id, std::uint32_t* cmd_buf, KernelSystem& kernel);
    ResultCode HandleGspGpu(std::uint32_t cmd_id, std::uint32_t* cmd_buf, KernelSystem& kernel,
                            MemorySystem& memory, VideoCore& video);
    ResultCode HandleHidUser(std::uint32_t cmd_id, std::uint32_t* cmd_buf, KernelSystem& kernel);
    ResultCode HandleAptU(std::uint32_t cmd_id, std::uint32_t* cmd_buf, KernelSystem& kernel);
    ResultCode HandleCfgU(std::uint32_t cmd_id, std::uint32_t* cmd_buf, MemorySystem& memory);
    ResultCode HandleDspDsp(std::uint32_t cmd_id, std::uint32_t* cmd_buf, KernelSystem& kernel);
    ResultCode HandleFsUser(std::uint32_t cmd_id, std::uint32_t* cmd_buf);

    std::uint32_t OpenServiceSession(std::string_view service_name);
    void ProcessGspCommandQueue(KernelSystem& kernel, MemorySystem& memory, VideoCore& video);

    std::vector<SessionEntry> sessions_;
    std::uint32_t next_session_id_ = 1;

    // Shared memory & sync handles created for HLE services.
    KernelHandle srv_notification_semaphore_ = InvalidHandle;
    KernelHandle gsp_shared_mem_handle_ = InvalidHandle;
    KernelHandle gsp_interrupt_event_ = InvalidHandle;
    KernelHandle hid_shared_mem_handle_ = InvalidHandle;
    KernelHandle hid_pad_event_ = InvalidHandle;
    KernelHandle hid_accel_event_ = InvalidHandle;
    KernelHandle hid_gyro_event_ = InvalidHandle;
    KernelHandle hid_debug_event_ = InvalidHandle;
    KernelHandle apt_lock_handle_ = InvalidHandle;
    KernelHandle apt_notification_event_ = InvalidHandle;
    KernelHandle apt_resume_event_ = InvalidHandle;
    KernelHandle dsp_semaphore_event_ = InvalidHandle;

    std::uint32_t hid_pad_index_ = 0;
    std::uint32_t hid_touch_index_ = 0;
    std::uint32_t prev_buttons_ = 0;
    bool gsp_right_acquired_ = false;
    std::uint32_t gsp_thread_id_ = 0;
};

} // namespace Emulation::Ctr
