// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "emulation/ctr/core_timing.h"
#include "emulation/ctr/error.h"
#include "emulation/ctr/memory.h"
#include "emulation/ctr/types.h"

namespace Emulation::Ctr {

using KernelHandle = std::uint32_t;

inline constexpr KernelHandle InvalidHandle = 0u;
inline constexpr KernelHandle CurrentThreadHandle = 0xFFFF'8000u;
inline constexpr KernelHandle CurrentProcessHandle = 0xFFFF'8001u;

enum class KernelObjectType : std::uint8_t {
    None,
    Event,
    Mutex,
    Semaphore,
    SharedMemory,
    ClientSession,
    Thread,
    Timer,
    AddressArbiter,
    ResourceLimit,
};

enum class ResetType : std::uint32_t {
    OneShot = 0,
    Sticky = 1,
    Pulse = 2,
};

struct KernelObject {
    KernelObjectType type = KernelObjectType::None;
    std::string name;
    bool signaled = false;
    ResetType reset_type = ResetType::OneShot;
    std::int32_t count = 0;
    std::int32_t max_count = 0;
    std::uint32_t session_id = 0;
    std::uint32_t shared_mem_vaddr = 0;
    std::uint32_t shared_mem_size = 0;
    struct SharedMemMapping {
        std::uint32_t vaddr = 0;
        std::uint32_t size = 0;
    };
    std::vector<SharedMemMapping> shared_mem_mappings;
    std::vector<std::uint8_t> shared_mem_storage;
};

struct SvcCpuContext {
    std::array<std::uint32_t, 16>& regs;
    std::uint32_t tls_vaddr = TlsAreaVAddr;
};

// Citra-guided Horizon/3DS HLE Kernel (HandleTable, Heap/LinearHeap allocator, SVCs).
class KernelSystem {
public:
    // Callback invoked on SVC 0x2D ConnectToPort(name). Returns session_id or std::nullopt.
    using PortConnectHandler = std::function<std::optional<std::uint32_t>(std::string_view port_name)>;
    // Callback invoked on SVC 0x32 SendSyncRequest(session_id, tls_vaddr).
    using IpcSyncHandler = std::function<ResultCode(std::uint32_t session_id, std::uint32_t tls_vaddr)>;

    KernelSystem() = default;

    void Reset();

    void SetPortConnectHandler(PortConnectHandler handler) {
        port_connect_handler_ = std::move(handler);
    }
    void SetIpcSyncHandler(IpcSyncHandler handler) {
        ipc_sync_handler_ = std::move(handler);
    }

    // Handle table & object creation helpers (used by both SVCs and HLE services).
    [[nodiscard]] KernelHandle CreateEvent(ResetType reset_type, std::string name = {});
    [[nodiscard]] KernelHandle CreateMutex(bool initially_locked, std::string name = {});
    [[nodiscard]] KernelHandle CreateSemaphore(std::int32_t initial_count, std::int32_t max_count,
                                               std::string name = {});
    [[nodiscard]] KernelHandle CreateSharedMemory(std::uint32_t size, std::string name = {});
    [[nodiscard]] KernelHandle CreateClientSession(std::uint32_t session_id, std::string name = {});
    [[nodiscard]] KernelHandle CreateAddressArbiter();
    [[nodiscard]] KernelHandle CreateTimer(ResetType reset_type);

    [[nodiscard]] KernelObject* GetObject(KernelHandle handle);
    [[nodiscard]] const KernelObject* GetObject(KernelHandle handle) const;
    [[nodiscard]] ResultCode CloseHandle(KernelHandle handle, MemorySystem* memory = nullptr);
    [[nodiscard]] ResultCode SignalEvent(KernelHandle handle);
    [[nodiscard]] ResultCode ClearEvent(KernelHandle handle);

    // Dispatches an ARM11 Supervisor Call (SVC #imm).
    void HandleSvc(std::uint32_t swi, SvcCpuContext& ctx, MemorySystem& memory,
                   CoreTiming& timing);

    [[nodiscard]] bool HasProcessExited() const {
        return process_exited_;
    }
    [[nodiscard]] bool HasGuestBreak() const {
        return guest_break_;
    }
    [[nodiscard]] std::uint32_t LastBreakReason() const {
        return last_break_reason_;
    }
    [[nodiscard]] const std::vector<std::string>& DebugOutput() const {
        return debug_output_;
    }
    [[nodiscard]] std::uint32_t CurrentProcessId() const {
        return process_id_;
    }

private:
    static constexpr std::size_t MaxHandles = 4096;

    [[nodiscard]] KernelHandle AllocateHandle(KernelObject obj);
    ResultCode ControlMemory(std::uint32_t& out_addr, std::uint32_t addr0, std::uint32_t addr1,
                             std::uint32_t size, std::uint32_t op, std::uint32_t perm,
                             MemorySystem& memory);

    std::vector<std::optional<KernelObject>> handles_;
    std::uint32_t next_heap_addr_ = HeapVAddr;
    std::uint32_t next_linear_addr_ = LinearHeapVAddr;
    std::uint32_t next_shared_map_addr_ = SharedMemoryAreaVAddr;
    std::uint32_t process_id_ = 10;
    std::uint32_t main_thread_id_ = 1;
    std::int32_t main_thread_priority_ = 0x30;
    bool process_exited_ = false;
    bool guest_break_ = false;
    std::uint32_t last_break_reason_ = 0;
    std::vector<std::string> debug_output_;

    PortConnectHandler port_connect_handler_;
    IpcSyncHandler ipc_sync_handler_;
};

} // namespace Emulation::Ctr
