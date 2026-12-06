// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include "emulation/ctr/services.h"
#include "emulation/handheld_common/endian.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace Emulation::Ctr {

namespace {

inline constexpr std::uint32_t GspSharedMemSize = 0x4000u;
inline constexpr std::uint32_t HidSharedMemSize = 0x3000u;

inline constexpr std::size_t GspInterruptQueueStride = 0x40u;
inline constexpr std::size_t GspInterruptSlotsOffset = 0x0Cu;
inline constexpr std::uint8_t GspMaxInterruptSlots = 0x34u;

inline constexpr std::size_t GspFbUpdateBaseOffset = 0x200u;
inline constexpr std::size_t GspFbUpdateScreenStride = 0x40u;
inline constexpr std::size_t GspFbUpdateThreadStride = 0x80u;
inline constexpr std::size_t GspFbInfoStride = 0x1Cu;

inline constexpr std::size_t GspCmdBufferBaseOffset = 0x800u;
inline constexpr std::size_t GspCmdBufferThreadStride = 0x200u;
inline constexpr std::size_t GspCmdSlotSize = 0x20u;
inline constexpr std::uint8_t GspMaxCmdSlots = 15u;

inline constexpr std::size_t HidPadHeaderOffset = 0x0000u;
inline constexpr std::size_t HidPadEntriesOffset = 0x0028u;
inline constexpr std::size_t HidPadEntryStride = 0x0010u;
inline constexpr std::size_t HidTouchHeaderOffset = 0x00A8u;
inline constexpr std::size_t HidTouchEntriesOffset = 0x00D0u;
inline constexpr std::size_t HidTouchEntryStride = 0x0008u;

inline constexpr std::uint32_t StaticBufWord0Index = IpcCmdBuffWords;
inline constexpr std::uint32_t StaticBufWord1Index = IpcCmdBuffWords + 1u;

[[nodiscard]] constexpr std::uint32_t MakeHeader(std::uint16_t cmd_id, std::uint32_t normal_params,
                                                 std::uint32_t translate_params) {
    return (static_cast<std::uint32_t>(cmd_id) << 16u) | ((normal_params & 0x3Fu) << 6u) |
           (translate_params & 0x3Fu);
}

[[nodiscard]] constexpr std::uint32_t CopyHandleDesc(std::uint32_t count) {
    return ((count - 1u) << 26u) | 0x00u;
}

[[nodiscard]] constexpr std::uint32_t MoveHandleDesc(std::uint32_t count) {
    return ((count - 1u) << 26u) | 0x10u;
}

using Emulation::Handheld::ReadLe32;
using Emulation::Handheld::ReadLe64;
using Emulation::Handheld::WriteLe16;
using Emulation::Handheld::WriteLe32;
using Emulation::Handheld::WriteLe64;

[[nodiscard]] FramebufferConfig ParseFramebufferConfig(std::uint32_t active_fb,
                                                       std::uint32_t addr_left1,
                                                       std::uint32_t addr_left2,
                                                       std::uint32_t stride,
                                                       std::uint32_t format_raw,
                                                       std::uint32_t shown_raw) {
    FramebufferConfig cfg{};
    cfg.active_fb = active_fb;
    cfg.address_left1 = addr_left1;
    cfg.address_left2 = addr_left2;
    cfg.address_right1 = addr_left1;
    cfg.address_right2 = addr_left2;
    cfg.stride = stride;
    cfg.format = SanitizePixelFormat(format_raw);
    cfg.shown = (shown_raw != 0u);
    return cfg;
}

} // namespace

void ServiceManager::Reset(KernelSystem& kernel, MemorySystem& memory) {
    (void)memory;
    sessions_.clear();
    next_session_id_ = 1u;

    hid_pad_index_ = 0u;
    hid_touch_index_ = 0u;
    prev_buttons_ = 0u;
    gsp_right_acquired_ = false;
    gsp_thread_id_ = 0u;
    gsp_interrupt_event_ = InvalidHandle;

    srv_notification_semaphore_ = kernel.CreateSemaphore(0, 16, "srv:notif");
    gsp_shared_mem_handle_ = kernel.CreateSharedMemory(GspSharedMemSize, "gsp:shmem");
    hid_shared_mem_handle_ = kernel.CreateSharedMemory(HidSharedMemSize, "hid:shmem");
    hid_pad_event_ = kernel.CreateEvent(ResetType::OneShot, "hid:pad");
    hid_accel_event_ = kernel.CreateEvent(ResetType::OneShot, "hid:accel");
    hid_gyro_event_ = kernel.CreateEvent(ResetType::OneShot, "hid:gyro");
    hid_debug_event_ = kernel.CreateEvent(ResetType::OneShot, "hid:debug");
    apt_lock_handle_ = kernel.CreateMutex(false, "apt:lock");
    apt_notification_event_ = kernel.CreateEvent(ResetType::OneShot, "apt:notif");
    apt_resume_event_ = kernel.CreateEvent(ResetType::OneShot, "apt:resume");
    dsp_semaphore_event_ = kernel.CreateEvent(ResetType::OneShot, "dsp:sem");
}

void ServiceManager::BindKernel(KernelSystem& kernel, MemorySystem& memory, VideoCore& video,
                                CoreTiming& timing) {
    kernel.SetPortConnectHandler(
        [this](std::string_view port_name) -> std::optional<std::uint32_t> {
            return ConnectToPort(port_name);
        });
    kernel.SetIpcSyncHandler(
        [this, &kernel, &memory, &video, &timing](std::uint32_t session_id,
                                                  std::uint32_t tls_vaddr) -> ResultCode {
            return DispatchIpc(session_id, tls_vaddr, kernel, memory, video, timing);
        });
}

std::optional<std::uint32_t> ServiceManager::ConnectToPort(std::string_view port_name) {
    if (port_name != "srv:") {
        return std::nullopt;
    }
    const std::uint32_t id = next_session_id_++;
    sessions_.push_back(SessionEntry{id, ServiceKind::Srv, std::string(port_name)});
    return id;
}

std::uint32_t ServiceManager::OpenServiceSession(std::string_view service_name) {
    ServiceKind kind = ServiceKind::Unknown;
    if (service_name == "gsp::Gpu") {
        kind = ServiceKind::GspGpu;
    } else if (service_name == "hid:USER" || service_name == "hid:SPVR") {
        kind = ServiceKind::HidUser;
    } else if (service_name == "apt:U" || service_name == "apt:A" || service_name == "apt:S") {
        kind = ServiceKind::AptU;
    } else if (service_name == "cfg:u" || service_name == "cfg:s" || service_name == "cfg:i") {
        kind = ServiceKind::CfgU;
    } else if (service_name == "dsp::DSP") {
        kind = ServiceKind::DspDsp;
    } else if (service_name == "fs:USER") {
        kind = ServiceKind::FsUser;
    }

    const std::uint32_t id = next_session_id_++;
    sessions_.push_back(SessionEntry{id, kind, std::string(service_name)});
    return id;
}

ResultCode ServiceManager::DispatchIpc(std::uint32_t session_id, std::uint32_t tls_vaddr,
                                       KernelSystem& kernel, MemorySystem& memory, VideoCore& video,
                                       CoreTiming& timing) {
    (void)timing;

    const SessionEntry* session = nullptr;
    for (const auto& entry : sessions_) {
        if (entry.id == session_id) {
            session = &entry;
            break;
        }
    }
    if (session == nullptr) {
        return ErrInvalidHandle;
    }

    const std::uint32_t cmd_buff_addr = tls_vaddr + IpcCmdBuffOffset;
    // Include 2 trailing words for static buffer receive descriptor at tls + 0x180 (cmd_buf[64..65]).
    std::array<std::uint32_t, IpcCmdBuffWords + 2u> cmd_buf{};
    for (std::uint32_t i = 0u; i < IpcCmdBuffWords; ++i) {
        const auto word = memory.Read32(cmd_buff_addr + i * 4u);
        if (!word.has_value()) {
            return ErrInvalidAddress;
        }
        cmd_buf[i] = *word;
    }
    if (const auto sb0 = memory.Read32(cmd_buff_addr + StaticBufWord0Index * 4u); sb0.has_value()) {
        cmd_buf[StaticBufWord0Index] = *sb0;
    }
    if (const auto sb1 = memory.Read32(cmd_buff_addr + StaticBufWord1Index * 4u); sb1.has_value()) {
        cmd_buf[StaticBufWord1Index] = *sb1;
    }

    const std::uint32_t cmd_id = (cmd_buf[0] >> 16u) & 0xFFFFu;
    ResultCode result = ResultSuccess;

    switch (session->kind) {
    case ServiceKind::Srv:
        result = HandleSrv(cmd_id, cmd_buf.data(), kernel);
        break;
    case ServiceKind::GspGpu:
        result = HandleGspGpu(cmd_id, cmd_buf.data(), kernel, memory, video);
        break;
    case ServiceKind::HidUser:
        result = HandleHidUser(cmd_id, cmd_buf.data(), kernel);
        break;
    case ServiceKind::AptU:
        result = HandleAptU(cmd_id, cmd_buf.data(), kernel);
        break;
    case ServiceKind::CfgU:
        result = HandleCfgU(cmd_id, cmd_buf.data(), memory);
        break;
    case ServiceKind::DspDsp:
        result = HandleDspDsp(cmd_id, cmd_buf.data(), kernel);
        break;
    case ServiceKind::FsUser:
        result = HandleFsUser(cmd_id, cmd_buf.data());
        break;
    case ServiceKind::Unknown:
        cmd_buf[0] = MakeHeader(static_cast<std::uint16_t>(cmd_id), 1u, 0u);
        cmd_buf[1] = ResultSuccess.raw;
        result = ResultSuccess;
        break;
    }

    for (std::uint32_t i = 0u; i < IpcCmdBuffWords; ++i) {
        if (!memory.Write32(cmd_buff_addr + i * 4u, cmd_buf[i])) {
            return ErrInvalidAddress;
        }
    }
    return result;
}

ResultCode ServiceManager::HandleSrv(std::uint32_t cmd_id, std::uint32_t* cmd_buf,
                                     KernelSystem& kernel) {
    switch (cmd_id) {
    case 0x0001u: { // RegisterClient
        cmd_buf[0] = MakeHeader(0x0001u, 1u, 0u);
        cmd_buf[1] = ResultSuccess.raw;
        break;
    }

    case 0x0002u: { // EnableNotification
        cmd_buf[0] = MakeHeader(0x0002u, 1u, 2u);
        cmd_buf[1] = ResultSuccess.raw;
        cmd_buf[2] = CopyHandleDesc(1u);
        cmd_buf[3] = srv_notification_semaphore_;
        break;
    }

    case 0x0005u: { // GetServiceHandle
        const std::uint32_t name_len = std::min(cmd_buf[3], 8u);
        std::array<std::uint8_t, 8> name_bytes{};
        WriteLe32(name_bytes.data(), cmd_buf[1]);
        WriteLe32(name_bytes.data() + 4u, cmd_buf[2]);

        std::string service_name;
        service_name.reserve(name_len);
        for (std::uint32_t i = 0u; i < name_len; ++i) {
            if (name_bytes[i] == 0u) {
                break;
            }
            service_name.push_back(static_cast<char>(name_bytes[i]));
        }

        const std::uint32_t session_id = OpenServiceSession(service_name);
        const KernelHandle session_handle = kernel.CreateClientSession(session_id, service_name);
        if (session_handle == InvalidHandle) {
            cmd_buf[0] = MakeHeader(0x0005u, 1u, 0u);
            cmd_buf[1] = ErrMaxHandles.raw;
        } else {
            cmd_buf[0] = MakeHeader(0x0005u, 1u, 2u);
            cmd_buf[1] = ResultSuccess.raw;
            cmd_buf[2] = MoveHandleDesc(1u);
            cmd_buf[3] = session_handle;
        }
        break;
    }

    case 0x0009u: // Subscribe
    case 0x000Au: // Unsubscribe
        cmd_buf[0] = MakeHeader(static_cast<std::uint16_t>(cmd_id), 1u, 0u);
        cmd_buf[1] = ResultSuccess.raw;
        break;

    case 0x000Bu: { // ReceiveNotification
        cmd_buf[0] = MakeHeader(0x000Bu, 2u, 0u);
        cmd_buf[1] = ResultSuccess.raw;
        cmd_buf[2] = 0u;
        break;
    }

    default:
        cmd_buf[0] = MakeHeader(static_cast<std::uint16_t>(cmd_id), 1u, 0u);
        cmd_buf[1] = ResultSuccess.raw;
        break;
    }
    return ResultSuccess;
}

ResultCode ServiceManager::HandleGspGpu(std::uint32_t cmd_id, std::uint32_t* cmd_buf,
                                        KernelSystem& kernel, MemorySystem& memory,
                                        VideoCore& video) {
    switch (cmd_id) {
    case 0x0001u: { // WriteHWRegs
        const std::uint32_t reg_addr = cmd_buf[1];
        const std::uint32_t size = std::min(cmd_buf[2], 0x400u);
        const std::uint32_t src_addr = cmd_buf[4];
        for (std::uint32_t offset = 0u; offset + 4u <= size; offset += 4u) {
            const auto word = memory.Read32(src_addr + offset);
            if (!word.has_value()) {
                break;
            }
            video.WriteHwReg(reg_addr + offset, *word);
        }
        cmd_buf[0] = MakeHeader(0x0001u, 1u, 0u);
        cmd_buf[1] = ResultSuccess.raw;
        break;
    }

    case 0x0002u: { // WriteHWRegsWithMask
        const std::uint32_t reg_addr = cmd_buf[1];
        const std::uint32_t size = std::min(cmd_buf[2], 0x400u);
        const std::uint32_t data_addr = cmd_buf[4];
        const std::uint32_t mask_addr = cmd_buf[6];
        for (std::uint32_t offset = 0u; offset + 4u <= size; offset += 4u) {
            const auto val = memory.Read32(data_addr + offset);
            const auto mask = memory.Read32(mask_addr + offset);
            if (!val.has_value() || !mask.has_value()) {
                break;
            }
            video.WriteHwReg(reg_addr + offset, *val, *mask);
        }
        cmd_buf[0] = MakeHeader(0x0002u, 1u, 0u);
        cmd_buf[1] = ResultSuccess.raw;
        break;
    }

    case 0x0004u: { // ReadHWRegs
        const std::uint32_t reg_addr = cmd_buf[1];
        const std::uint32_t size = std::min(cmd_buf[2], 0x400u);
        std::uint32_t dst_addr = 0u;
        if (cmd_buf[StaticBufWord1Index] != 0u &&
            memory.IsValidVirtualAddress(cmd_buf[StaticBufWord1Index])) {
            dst_addr = cmd_buf[StaticBufWord1Index];
        } else if (cmd_buf[StaticBufWord0Index] != 0u &&
                   memory.IsValidVirtualAddress(cmd_buf[StaticBufWord0Index])) {
            dst_addr = cmd_buf[StaticBufWord0Index];
        } else if (cmd_buf[4] != 0u && memory.IsValidVirtualAddress(cmd_buf[4])) {
            dst_addr = cmd_buf[4];
        }
        if (dst_addr != 0u) {
            for (std::uint32_t offset = 0u; offset + 4u <= size; offset += 4u) {
                const std::uint32_t reg_val = video.ReadHwReg(reg_addr + offset);
                if (!memory.Write32(dst_addr + offset, reg_val)) {
                    break;
                }
            }
        }
        cmd_buf[0] = MakeHeader(0x0004u, 1u, 0u);
        cmd_buf[1] = ResultSuccess.raw;
        break;
    }

    case 0x0005u: { // SetBufferSwap
        const std::uint32_t screen_id = cmd_buf[1];
        const FramebufferConfig cfg = ParseFramebufferConfig(cmd_buf[2], cmd_buf[3], cmd_buf[4],
                                                             cmd_buf[5], cmd_buf[6], cmd_buf[7]);
        video.SetBufferSwap(screen_id, cfg);
        cmd_buf[0] = MakeHeader(0x0005u, 1u, 0u);
        cmd_buf[1] = ResultSuccess.raw;
        break;
    }

    case 0x0008u: // FlushDataCache
    case 0x0009u: // InvalidateDataCache
    case 0x0010u: // SaveVramSysArea
    case 0x0011u: // RestoreVramSysArea
    case 0x001Eu: // SetInternalPriorities
        cmd_buf[0] = MakeHeader(static_cast<std::uint16_t>(cmd_id), 1u, 0u);
        cmd_buf[1] = ResultSuccess.raw;
        break;

    case 0x000Bu: { // SetLcdForceBlack
        video.SetLcdForceBlack((cmd_buf[1] & 0xFFu) != 0u);
        cmd_buf[0] = MakeHeader(0x000Bu, 1u, 0u);
        cmd_buf[1] = ResultSuccess.raw;
        break;
    }

    case 0x000Cu: { // TriggerCmdReqQueue
        ProcessGspCommandQueue(kernel, memory, video);
        cmd_buf[0] = MakeHeader(0x000Cu, 1u, 0u);
        cmd_buf[1] = ResultSuccess.raw;
        break;
    }

    case 0x0013u: { // RegisterInterruptRelayQueue
        gsp_interrupt_event_ = cmd_buf[3];
        cmd_buf[0] = MakeHeader(0x0013u, 2u, 2u);
        cmd_buf[1] = ResultSuccess.raw;
        cmd_buf[2] = gsp_thread_id_;
        cmd_buf[3] = CopyHandleDesc(1u);
        cmd_buf[4] = gsp_shared_mem_handle_;
        break;
    }

    case 0x0014u: { // UnregisterInterruptRelayQueue
        gsp_interrupt_event_ = InvalidHandle;
        cmd_buf[0] = MakeHeader(0x0014u, 1u, 0u);
        cmd_buf[1] = ResultSuccess.raw;
        break;
    }

    case 0x0016u: { // AcquireRight
        gsp_right_acquired_ = true;
        cmd_buf[0] = MakeHeader(0x0016u, 1u, 0u);
        cmd_buf[1] = ResultSuccess.raw;
        break;
    }

    case 0x0017u: { // ReleaseRight
        gsp_right_acquired_ = false;
        cmd_buf[0] = MakeHeader(0x0017u, 1u, 0u);
        cmd_buf[1] = ResultSuccess.raw;
        break;
    }

    default:
        cmd_buf[0] = MakeHeader(static_cast<std::uint16_t>(cmd_id), 1u, 0u);
        cmd_buf[1] = ResultSuccess.raw;
        break;
    }
    return ResultSuccess;
}

ResultCode ServiceManager::HandleHidUser(std::uint32_t cmd_id, std::uint32_t* cmd_buf,
                                         KernelSystem& kernel) {
    (void)kernel;
    switch (cmd_id) {
    case 0x000Au: { // GetIPCHandles
        cmd_buf[0] = MakeHeader(0x000Au, 1u, 7u);
        cmd_buf[1] = ResultSuccess.raw;
        cmd_buf[2] = CopyHandleDesc(6u);
        cmd_buf[3] = hid_shared_mem_handle_;
        cmd_buf[4] = hid_pad_event_;
        cmd_buf[5] = hid_pad_event_;
        cmd_buf[6] = hid_accel_event_;
        cmd_buf[7] = hid_gyro_event_;
        cmd_buf[8] = hid_debug_event_;
        break;
    }

    case 0x0011u: // EnableAccelerometer
    case 0x0012u: // DisableAccelerometer
    case 0x0013u: // EnableGyroscopeLow
    case 0x0014u: // DisableGyroscopeLow
    case 0x0015u: // GetGyroscopeLowRawToDpsCoefficient
    case 0x0016u: // GetGyroscopeLowCalibrateParam
        cmd_buf[0] = MakeHeader(static_cast<std::uint16_t>(cmd_id), 1u, 0u);
        cmd_buf[1] = ResultSuccess.raw;
        break;

    default:
        cmd_buf[0] = MakeHeader(static_cast<std::uint16_t>(cmd_id), 1u, 0u);
        cmd_buf[1] = ResultSuccess.raw;
        break;
    }
    return ResultSuccess;
}

ResultCode ServiceManager::HandleAptU(std::uint32_t cmd_id, std::uint32_t* cmd_buf,
                                      KernelSystem& kernel) {
    (void)kernel;
    switch (cmd_id) {
    case 0x0001u: { // GetLockHandle
        cmd_buf[0] = MakeHeader(0x0001u, 3u, 2u);
        cmd_buf[1] = ResultSuccess.raw;
        cmd_buf[2] = 0u;
        cmd_buf[3] = 0u;
        cmd_buf[4] = CopyHandleDesc(1u);
        cmd_buf[5] = apt_lock_handle_;
        break;
    }

    case 0x0002u: { // Initialize
        cmd_buf[0] = MakeHeader(0x0002u, 1u, 3u);
        cmd_buf[1] = ResultSuccess.raw;
        cmd_buf[2] = CopyHandleDesc(2u);
        cmd_buf[3] = apt_notification_event_;
        cmd_buf[4] = apt_resume_event_;
        break;
    }

    case 0x000Du: // ReceiveParameter
    case 0x000Eu: // GlanceParameter
        cmd_buf[0] = MakeHeader(static_cast<std::uint16_t>(cmd_id), 4u, 0u);
        cmd_buf[1] = ResultSuccess.raw;
        cmd_buf[2] = 0u;
        cmd_buf[3] = 0u;
        cmd_buf[4] = 0u;
        break;

    case 0x0003u: // Enable
    case 0x001Eu: // ReplySleepQuery
    case 0x0043u: // NotifyToWait
    case 0x004Bu: // AppletUtility
        cmd_buf[0] = MakeHeader(static_cast<std::uint16_t>(cmd_id), 1u, 0u);
        cmd_buf[1] = ResultSuccess.raw;
        break;

    default:
        cmd_buf[0] = MakeHeader(static_cast<std::uint16_t>(cmd_id), 1u, 0u);
        cmd_buf[1] = ResultSuccess.raw;
        break;
    }
    return ResultSuccess;
}

ResultCode ServiceManager::HandleCfgU(std::uint32_t cmd_id, std::uint32_t* cmd_buf,
                                      MemorySystem& memory) {
    switch (cmd_id) {
    case 0x0001u: { // GetConfigInfoBlk2
        const std::uint32_t size = std::min(cmd_buf[1], 0x1000u);
        const std::uint32_t dst_addr = cmd_buf[4];
        if (size > 0u && dst_addr != 0u) {
            std::vector<std::uint8_t> zeros(size, std::uint8_t{0});
            (void)memory.WriteBlock(dst_addr, zeros);
        }
        cmd_buf[0] = MakeHeader(0x0001u, 1u, 0u);
        cmd_buf[1] = ResultSuccess.raw;
        break;
    }

    case 0x0002u: { // SecureInfoGetRegion
        cmd_buf[0] = MakeHeader(0x0002u, 2u, 0u);
        cmd_buf[1] = ResultSuccess.raw;
        cmd_buf[2] = 1u; // USA
        break;
    }

    case 0x0003u: { // GenHashConsoleUnique
        const std::uint64_t salt = static_cast<std::uint64_t>(cmd_buf[1] & 0xFFFFFu);
        const std::uint64_t hash =
            0x5EED'C0DE'1234'5678ULL ^ (salt * 0x9E37'79B9'7F4A'7C15ULL);
        cmd_buf[0] = MakeHeader(0x0003u, 3u, 0u);
        cmd_buf[1] = ResultSuccess.raw;
        cmd_buf[2] = static_cast<std::uint32_t>(hash & 0xFFFF'FFFFu);
        cmd_buf[3] = static_cast<std::uint32_t>(hash >> 32u);
        break;
    }

    case 0x000Fu: { // GetSystemModel
        cmd_buf[0] = MakeHeader(0x000Fu, 2u, 0u);
        cmd_buf[1] = ResultSuccess.raw;
        cmd_buf[2] = 0u; // Old 3DS
        break;
    }

    default:
        cmd_buf[0] = MakeHeader(static_cast<std::uint16_t>(cmd_id), 1u, 0u);
        cmd_buf[1] = ResultSuccess.raw;
        break;
    }
    return ResultSuccess;
}

ResultCode ServiceManager::HandleDspDsp(std::uint32_t cmd_id, std::uint32_t* cmd_buf,
                                        KernelSystem& kernel) {
    (void)kernel;
    switch (cmd_id) {
    case 0x0001u: { // RecvData
        cmd_buf[0] = MakeHeader(0x0001u, 2u, 0u);
        cmd_buf[1] = ResultSuccess.raw;
        cmd_buf[2] = 0u;
        break;
    }

    case 0x0002u: { // RecvDataIsReady
        cmd_buf[0] = MakeHeader(0x0002u, 2u, 0u);
        cmd_buf[1] = ResultSuccess.raw;
        cmd_buf[2] = 1u;
        break;
    }

    case 0x000Cu: // SetSemaphore
    case 0x000Du: // WriteProcessPipe
    case 0x0012u: // UnloadComponent
    case 0x0015u: // RegisterInterruptEvents
    case 0x0017u: // SetSemaphoreMask
        cmd_buf[0] = MakeHeader(static_cast<std::uint16_t>(cmd_id), 1u, 0u);
        cmd_buf[1] = ResultSuccess.raw;
        break;

    case 0x0010u: { // ReadPipeIfPossible
        cmd_buf[0] = MakeHeader(0x0010u, 2u, 0u);
        cmd_buf[1] = ResultSuccess.raw;
        cmd_buf[2] = 0u;
        break;
    }

    case 0x0011u: { // LoadComponent
        cmd_buf[0] = MakeHeader(0x0011u, 2u, 0u);
        cmd_buf[1] = ResultSuccess.raw;
        cmd_buf[2] = 1u;
        break;
    }

    case 0x0016u: { // GetSemaphoreEventHandle
        cmd_buf[0] = MakeHeader(0x0016u, 1u, 2u);
        cmd_buf[1] = ResultSuccess.raw;
        cmd_buf[2] = CopyHandleDesc(1u);
        cmd_buf[3] = dsp_semaphore_event_;
        break;
    }

    case 0x001Fu: { // GetHeadphoneStatus
        cmd_buf[0] = MakeHeader(0x001Fu, 2u, 0u);
        cmd_buf[1] = ResultSuccess.raw;
        cmd_buf[2] = 0u;
        break;
    }

    default:
        cmd_buf[0] = MakeHeader(static_cast<std::uint16_t>(cmd_id), 1u, 0u);
        cmd_buf[1] = ResultSuccess.raw;
        break;
    }
    return ResultSuccess;
}

ResultCode ServiceManager::HandleFsUser(std::uint32_t cmd_id, std::uint32_t* cmd_buf) {
    switch (cmd_id) {
    case 0x0801u: // Initialize
    case 0x0861u: // InitializeWithSdkVersion
    case 0x0862u: // SetPriority
        cmd_buf[0] = MakeHeader(static_cast<std::uint16_t>(cmd_id), 1u, 0u);
        cmd_buf[1] = ResultSuccess.raw;
        break;

    case 0x0863u: { // GetPriority
        cmd_buf[0] = MakeHeader(0x0863u, 2u, 0u);
        cmd_buf[1] = ResultSuccess.raw;
        cmd_buf[2] = 0u;
        break;
    }

    default:
        cmd_buf[0] = MakeHeader(static_cast<std::uint16_t>(cmd_id), 1u, 0u);
        cmd_buf[1] = ResultSuccess.raw;
        break;
    }
    return ResultSuccess;
}

void ServiceManager::ProcessGspCommandQueue(KernelSystem& kernel, MemorySystem& memory,
                                            VideoCore& video) {
    KernelObject* shmem = kernel.GetObject(gsp_shared_mem_handle_);
    if (shmem == nullptr || shmem->type != KernelObjectType::SharedMemory) {
        return;
    }

    const std::size_t base_offset =
        GspCmdBufferBaseOffset +
        static_cast<std::size_t>(gsp_thread_id_ & 3u) * GspCmdBufferThreadStride;
    if (base_offset + GspCmdBufferThreadStride > shmem->shared_mem_storage.size()) {
        return;
    }

    std::uint8_t* const queue = shmem->shared_mem_storage.data() + base_offset;
    std::uint8_t index = queue[0];
    const std::uint8_t count = std::min(queue[1], GspMaxCmdSlots);

    for (std::uint8_t i = 0u; i < count; ++i) {
        const std::size_t slot_index = static_cast<std::size_t>(index % GspMaxCmdSlots);
        const std::uint8_t* const slot_bytes =
            queue + GspCmdSlotSize + slot_index * GspCmdSlotSize;

        std::array<std::uint32_t, 8> cmd{};
        for (std::size_t w = 0u; w < cmd.size(); ++w) {
            cmd[w] = ReadLe32(slot_bytes + w * 4u);
        }

        const std::uint8_t irq = video.ProcessGspCommand(memory, cmd);
        if (irq <= static_cast<std::uint8_t>(GspInterruptId::DMA)) {
            SignalGspInterrupt(static_cast<GspInterruptId>(irq), kernel, memory);
        }
        index = static_cast<std::uint8_t>((index + 1u) % GspMaxCmdSlots);
    }

    queue[0] = index;
    queue[1] = 0u;
}

void ServiceManager::SignalGspInterrupt(GspInterruptId interrupt_id, KernelSystem& kernel,
                                        MemorySystem& memory) {
    (void)memory;

    KernelObject* shmem = kernel.GetObject(gsp_shared_mem_handle_);
    if (shmem != nullptr && shmem->type == KernelObjectType::SharedMemory) {
        const std::size_t queue_offset =
            static_cast<std::size_t>(gsp_thread_id_ & 3u) * GspInterruptQueueStride;
        if (queue_offset + GspInterruptQueueStride <= shmem->shared_mem_storage.size()) {
            std::uint8_t* const queue = shmem->shared_mem_storage.data() + queue_offset;
            const std::uint8_t index = queue[0];
            const std::uint8_t count = queue[1];
            if (count < GspMaxInterruptSlots) {
                const std::size_t write_slot = static_cast<std::size_t>(
                    (static_cast<std::uint32_t>(index) + count) % GspMaxInterruptSlots);
                queue[GspInterruptSlotsOffset + write_slot] =
                    static_cast<std::uint8_t>(interrupt_id);
                queue[1] = static_cast<std::uint8_t>(count + 1u);
            }
        }
    }

    if (gsp_interrupt_event_ != InvalidHandle) {
        (void)kernel.SignalEvent(gsp_interrupt_event_);
    }
}

void ServiceManager::OnFrameUpdate(const InputState& input, KernelSystem& kernel,
                                   MemorySystem& memory, VideoCore& video, CoreTiming& timing) {
    // Update HID shared memory ring buffers (Pad and Touch).
    if (KernelObject* hid_shmem = kernel.GetObject(hid_shared_mem_handle_);
        hid_shmem != nullptr && hid_shmem->type == KernelObjectType::SharedMemory &&
        hid_shmem->shared_mem_storage.size() >= HidTouchEntriesOffset + 8u * HidTouchEntryStride) {
        std::uint8_t* const hid = hid_shmem->shared_mem_storage.data();
        const std::uint64_t now_ticks = timing.GetTicks();

        const std::uint32_t buttons = input.buttons | (input.touch_pressed ? KeyTouch : 0u);
        const std::uint32_t pressed = buttons & ~prev_buttons_;
        const std::uint32_t released = (~buttons) & prev_buttons_;

        // Pad header (0x0000).
        if (hid_pad_index_ == 0u) {
            const std::uint64_t prev_ticks = ReadLe64(hid + HidPadHeaderOffset);
            WriteLe64(hid + HidPadHeaderOffset + 0x08u, prev_ticks);
            WriteLe64(hid + HidPadHeaderOffset, now_ticks);
        }
        WriteLe32(hid + HidPadHeaderOffset + 0x10u, hid_pad_index_);
        WriteLe32(hid + HidPadHeaderOffset + 0x1Cu, buttons);
        WriteLe16(hid + HidPadHeaderOffset + 0x20u,
                  static_cast<std::uint16_t>(input.circle_pad_x));
        WriteLe16(hid + HidPadHeaderOffset + 0x22u,
                  static_cast<std::uint16_t>(input.circle_pad_y));

        // Pad entry (0x0028 + index * 0x10).
        std::uint8_t* const pad_entry =
            hid + HidPadEntriesOffset + static_cast<std::size_t>(hid_pad_index_) * HidPadEntryStride;
        WriteLe32(pad_entry + 0x00u, buttons);
        WriteLe32(pad_entry + 0x04u, pressed);
        WriteLe32(pad_entry + 0x08u, released);
        WriteLe16(pad_entry + 0x0Cu, static_cast<std::uint16_t>(input.circle_pad_x));
        WriteLe16(pad_entry + 0x0Eu, static_cast<std::uint16_t>(input.circle_pad_y));

        // Touch header (0x00A8).
        if (hid_touch_index_ == 0u) {
            const std::uint64_t prev_touch_ticks = ReadLe64(hid + HidTouchHeaderOffset);
            WriteLe64(hid + HidTouchHeaderOffset + 0x08u, prev_touch_ticks);
            WriteLe64(hid + HidTouchHeaderOffset, now_ticks);
        }
        WriteLe32(hid + HidTouchHeaderOffset + 0x10u, hid_touch_index_);

        // Touch entry (0x00D0 + index * 0x08).
        std::uint8_t* const touch_entry =
            hid + HidTouchEntriesOffset +
            static_cast<std::size_t>(hid_touch_index_) * HidTouchEntryStride;
        WriteLe16(touch_entry + 0x00u, input.touch_x);
        WriteLe16(touch_entry + 0x02u, input.touch_y);
        WriteLe32(touch_entry + 0x04u, input.touch_pressed ? 1u : 0u);

        hid_pad_index_ = (hid_pad_index_ + 1u) & 7u;
        hid_touch_index_ = (hid_touch_index_ + 1u) & 7u;
        prev_buttons_ = buttons;

        (void)kernel.SignalEvent(hid_pad_event_);
    }

    // Apply dirty GSP shared memory FramebufferUpdate entries for top (0x200) and bottom (0x240).
    if (KernelObject* gsp_shmem = kernel.GetObject(gsp_shared_mem_handle_);
        gsp_shmem != nullptr && gsp_shmem->type == KernelObjectType::SharedMemory) {
        const std::size_t thread_fb_base =
            GspFbUpdateBaseOffset +
            static_cast<std::size_t>(gsp_thread_id_ & 3u) * GspFbUpdateThreadStride;
        if (thread_fb_base + GspFbUpdateThreadStride <= gsp_shmem->shared_mem_storage.size()) {
            for (std::uint32_t screen_id = 0u; screen_id < 2u; ++screen_id) {
                std::uint8_t* const fb_update =
                    gsp_shmem->shared_mem_storage.data() + thread_fb_base +
                    static_cast<std::size_t>(screen_id) * GspFbUpdateScreenStride;
                if ((fb_update[1] & 1u) != 0u) {
                    const std::uint8_t active_idx = static_cast<std::uint8_t>(fb_update[0] & 1u);
                    const std::uint8_t* const info =
                        fb_update + 0x04u + static_cast<std::size_t>(active_idx) * GspFbInfoStride;
                    const FramebufferConfig cfg = ParseFramebufferConfig(
                        ReadLe32(info + 0x00u), ReadLe32(info + 0x04u), ReadLe32(info + 0x08u),
                        ReadLe32(info + 0x0Cu), ReadLe32(info + 0x10u), ReadLe32(info + 0x14u));
                    video.SetBufferSwap(screen_id, cfg);
                    fb_update[1] = 0u;
                }
            }
        }
    }

    // Signal top & bottom VBlank interrupts.
    SignalGspInterrupt(GspInterruptId::PDC0, kernel, memory);
    SignalGspInterrupt(GspInterruptId::PDC1, kernel, memory);
}

} // namespace Emulation::Ctr
