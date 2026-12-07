// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include "emulation/ctr/kernel.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace Emulation::Ctr {

namespace {

inline constexpr std::uint32_t MemOpFree = 1u;
inline constexpr std::uint32_t MemOpCommit = 3u;
inline constexpr std::uint32_t MemOpMap = 4u;
inline constexpr std::uint32_t MemOpUnmap = 5u;
inline constexpr std::uint32_t MemOpProtect = 6u;
inline constexpr std::uint32_t MemOpLinearFlag = 0x10000u;
inline constexpr std::uint32_t MemPermDontCare = 0x1000'0000u;

inline constexpr ResultCode ErrUnsupportedSvc{0xD8E0'07F9u};

[[nodiscard]] std::uint32_t AlignUpPage(std::uint32_t value) {
    const std::uint64_t aligned =
        (static_cast<std::uint64_t>(value) + PageMask) & ~std::uint64_t{PageMask};
    if (aligned > std::numeric_limits<std::uint32_t>::max()) {
        return 0u;
    }
    return static_cast<std::uint32_t>(aligned);
}

[[nodiscard]] PagePermission ToPagePermission(std::uint32_t perm_bits) {
    PagePermission result = PagePermission::None;
    if ((perm_bits & 1u) != 0u) {
        result = result | PagePermission::Read;
    }
    if ((perm_bits & 2u) != 0u) {
        result = result | PagePermission::Write;
    }
    if ((perm_bits & 4u) != 0u) {
        result = result | PagePermission::Execute;
    }
    return result;
}

[[nodiscard]] bool HasRangeOverflow(std::uint32_t base, std::uint32_t size) {
    return static_cast<std::uint64_t>(base) + static_cast<std::uint64_t>(size) > 0x1'0000'0000ULL;
}

} // namespace

void KernelSystem::Reset() {
    handles_.clear();
    next_heap_addr_ = HeapVAddr;
    next_linear_addr_ = LinearHeapVAddr;
    next_shared_map_addr_ = SharedMemoryAreaVAddr;
    main_thread_priority_ = 0x30;
    process_exited_ = false;
    guest_break_ = false;
    last_break_reason_ = 0u;
    debug_output_.clear();
}

KernelHandle KernelSystem::AllocateHandle(KernelObject obj) {
    for (std::size_t i = 0; i < handles_.size(); ++i) {
        if (!handles_[i].has_value()) {
            handles_[i] = std::move(obj);
            return static_cast<KernelHandle>(i + 1u);
        }
    }
    if (handles_.size() >= MaxHandles) {
        return InvalidHandle;
    }
    handles_.emplace_back(std::move(obj));
    return static_cast<KernelHandle>(handles_.size());
}

KernelHandle KernelSystem::CreateEvent(ResetType reset_type, std::string name) {
    KernelObject obj{};
    obj.type = KernelObjectType::Event;
    obj.name = std::move(name);
    obj.signaled = false;
    obj.reset_type = reset_type;
    return AllocateHandle(std::move(obj));
}

KernelHandle KernelSystem::CreateMutex(bool initially_locked, std::string name) {
    KernelObject obj{};
    obj.type = KernelObjectType::Mutex;
    obj.name = std::move(name);
    obj.signaled = initially_locked;
    obj.count = initially_locked ? 1 : 0;
    return AllocateHandle(std::move(obj));
}

KernelHandle KernelSystem::CreateSemaphore(std::int32_t initial_count, std::int32_t max_count,
                                           std::string name) {
    KernelObject obj{};
    obj.type = KernelObjectType::Semaphore;
    obj.name = std::move(name);
    obj.count = initial_count;
    obj.max_count = max_count;
    return AllocateHandle(std::move(obj));
}

KernelHandle KernelSystem::CreateSharedMemory(std::uint32_t size, std::string name) {
    if (size == 0u) {
        return InvalidHandle;
    }
    const std::uint32_t aligned_size = AlignUpPage(size);
    if (aligned_size == 0u || static_cast<std::uint64_t>(aligned_size) > MaxLoadedImageBytes) {
        return InvalidHandle;
    }

    KernelObject obj{};
    obj.type = KernelObjectType::SharedMemory;
    obj.name = std::move(name);
    obj.shared_mem_vaddr = 0u;
    obj.shared_mem_size = aligned_size;
    obj.shared_mem_storage.assign(aligned_size, std::uint8_t{0});
    return AllocateHandle(std::move(obj));
}

KernelHandle KernelSystem::CreateClientSession(std::uint32_t session_id, std::string name) {
    KernelObject obj{};
    obj.type = KernelObjectType::ClientSession;
    obj.name = std::move(name);
    obj.session_id = session_id;
    return AllocateHandle(std::move(obj));
}

KernelHandle KernelSystem::CreateAddressArbiter() {
    KernelObject obj{};
    obj.type = KernelObjectType::AddressArbiter;
    return AllocateHandle(std::move(obj));
}

KernelHandle KernelSystem::CreateTimer(ResetType reset_type) {
    KernelObject obj{};
    obj.type = KernelObjectType::Timer;
    obj.reset_type = reset_type;
    return AllocateHandle(std::move(obj));
}

KernelObject* KernelSystem::GetObject(KernelHandle handle) {
    if (handle == InvalidHandle) {
        return nullptr;
    }
    const std::size_t index = static_cast<std::size_t>(handle - 1u);
    if (index >= handles_.size() || !handles_[index].has_value()) {
        return nullptr;
    }
    return &(*handles_[index]);
}

const KernelObject* KernelSystem::GetObject(KernelHandle handle) const {
    if (handle == InvalidHandle) {
        return nullptr;
    }
    const std::size_t index = static_cast<std::size_t>(handle - 1u);
    if (index >= handles_.size() || !handles_[index].has_value()) {
        return nullptr;
    }
    return &(*handles_[index]);
}

ResultCode KernelSystem::CloseHandle(KernelHandle handle, MemorySystem* memory) {
    if (handle == InvalidHandle) {
        return ErrInvalidHandle;
    }
    const std::size_t index = static_cast<std::size_t>(handle - 1u);
    if (index >= handles_.size() || !handles_[index].has_value()) {
        return ErrInvalidHandle;
    }
    if (memory != nullptr && handles_[index]->type == KernelObjectType::SharedMemory) {
        for (const auto& mapping : handles_[index]->shared_mem_mappings) {
            memory->UnmapRange(mapping.vaddr, mapping.size);
        }
        handles_[index]->shared_mem_mappings.clear();
        handles_[index]->shared_mem_vaddr = 0u;
    }
    handles_[index].reset();
    return ResultSuccess;
}

ResultCode KernelSystem::SignalEvent(KernelHandle handle) {
    KernelObject* obj = GetObject(handle);
    if (obj == nullptr || obj->type != KernelObjectType::Event) {
        return ErrInvalidHandle;
    }
    obj->signaled = true;
    return ResultSuccess;
}

ResultCode KernelSystem::ClearEvent(KernelHandle handle) {
    KernelObject* obj = GetObject(handle);
    if (obj == nullptr || obj->type != KernelObjectType::Event) {
        return ErrInvalidHandle;
    }
    obj->signaled = false;
    return ResultSuccess;
}

ResultCode KernelSystem::ControlMemory(std::uint32_t& out_addr, std::uint32_t addr0,
                                       std::uint32_t addr1, std::uint32_t size, std::uint32_t op,
                                       std::uint32_t perm, MemorySystem& memory) {
    out_addr = 0u;

    if (size == 0u || (size & PageMask) != 0u) {
        return ErrInvalidSize;
    }

    const std::uint32_t op_code = op & 0xFFu;
    const bool linear = (op & MemOpLinearFlag) != 0u;
    const PagePermission page_perm = ToPagePermission(perm);

    switch (op_code) {
    case MemOpCommit: {
        const MemoryState state = linear ? MemoryState::Continuous : MemoryState::Private;
        std::uint32_t target_addr = addr0;

        if (target_addr == 0u) {
            if (linear) {
                const std::uint64_t end =
                    static_cast<std::uint64_t>(next_linear_addr_) + size;
                const std::uint64_t limit =
                    static_cast<std::uint64_t>(LinearHeapVAddr) + LinearHeapMaxSize;
                if (end > limit) {
                    return ErrOutOfMemory;
                }
                target_addr = next_linear_addr_;
                if (!memory.MapOwnedMemory(target_addr, size, page_perm, state)) {
                    return ErrOutOfMemory;
                }
                next_linear_addr_ = static_cast<std::uint32_t>(end);
            } else {
                const std::uint64_t end =
                    static_cast<std::uint64_t>(next_heap_addr_) + size;
                const std::uint64_t limit =
                    static_cast<std::uint64_t>(HeapVAddr) + HeapMaxSize;
                if (end > limit) {
                    return ErrOutOfMemory;
                }
                target_addr = next_heap_addr_;
                if (!memory.MapOwnedMemory(target_addr, size, page_perm, state)) {
                    return ErrOutOfMemory;
                }
                next_heap_addr_ = static_cast<std::uint32_t>(end);
            }
        } else {
            if ((target_addr & PageMask) != 0u || HasRangeOverflow(target_addr, size)) {
                return ErrInvalidAddress;
            }
            if (size > FcramSize) {
                return ErrOutOfMemory;
            }
            if (!memory.MapOwnedMemory(target_addr, size, page_perm, state)) {
                return ErrInvalidAddress;
            }
            const std::uint64_t end = static_cast<std::uint64_t>(target_addr) + size;
            if (linear) {
                const std::uint64_t limit =
                    static_cast<std::uint64_t>(LinearHeapVAddr) + LinearHeapMaxSize;
                if (target_addr >= LinearHeapVAddr && end <= limit && end > next_linear_addr_) {
                    next_linear_addr_ = static_cast<std::uint32_t>(end);
                }
            } else {
                const std::uint64_t limit =
                    static_cast<std::uint64_t>(HeapVAddr) + HeapMaxSize;
                if (target_addr >= HeapVAddr && end <= limit && end > next_heap_addr_) {
                    next_heap_addr_ = static_cast<std::uint32_t>(end);
                }
            }
        }

        out_addr = target_addr;
        return ResultSuccess;
    }

    case MemOpFree: {
        if (addr0 == 0u || (addr0 & PageMask) != 0u || HasRangeOverflow(addr0, size)) {
            return ErrInvalidAddress;
        }
        memory.UnmapRange(addr0, size);
        out_addr = addr0;
        return ResultSuccess;
    }

    case MemOpMap: {
        if (addr0 == 0u || (addr0 & PageMask) != 0u || HasRangeOverflow(addr0, size)) {
            return ErrInvalidAddress;
        }
        if (addr1 == 0u || (addr1 & PageMask) != 0u || HasRangeOverflow(addr1, size)) {
            return ErrInvalidAddress;
        }
        if (size > FcramSize) {
            return ErrOutOfMemory;
        }
        if (!memory.MapOwnedMemory(addr0, size, page_perm, MemoryState::Alias)) {
            return ErrInvalidAddress;
        }
        std::vector<std::uint8_t> copy_buf(size, std::uint8_t{0});
        if (memory.ReadBlock(addr1, copy_buf)) {
            (void)memory.WriteLoaderBytes(addr0, copy_buf);
        }
        out_addr = addr0;
        return ResultSuccess;
    }

    case MemOpUnmap: {
        if (addr0 == 0u || (addr0 & PageMask) != 0u || HasRangeOverflow(addr0, size)) {
            return ErrInvalidAddress;
        }
        memory.UnmapRange(addr0, size);
        out_addr = addr0;
        return ResultSuccess;
    }

    case MemOpProtect: {
        if (addr0 == 0u || (addr0 & PageMask) != 0u || HasRangeOverflow(addr0, size)) {
            return ErrInvalidAddress;
        }
        if (!memory.ProtectRange(addr0, size, page_perm)) {
            return ErrInvalidAddress;
        }
        out_addr = addr0;
        return ResultSuccess;
    }

    default:
        return ErrInvalidEnumValue;
    }
}

void KernelSystem::HandleSvc(std::uint32_t swi, SvcCpuContext& ctx, MemorySystem& memory,
                             CoreTiming& timing) {
    auto& r = ctx.regs;

    switch (swi) {
    case 0x01u: { // ControlMemory
        std::uint32_t out_addr = 0u;
        const ResultCode res = ControlMemory(out_addr, r[1], r[2], r[3], r[0], r[4], memory);
        r[0] = res.raw;
        r[1] = out_addr;
        break;
    }

    case 0x02u: { // QueryMemory
        const MemoryRegionInfo info = memory.QueryMemory(r[2]);
        r[0] = ResultSuccess.raw;
        r[1] = info.base_address;
        r[2] = info.size;
        r[3] = static_cast<std::uint32_t>(info.permission);
        r[4] = static_cast<std::uint32_t>(info.state);
        r[5] = 0u;
        break;
    }

    case 0x03u: { // ExitProcess
        process_exited_ = true;
        break;
    }

    case 0x08u: { // CreateThread
        KernelObject thread_obj{};
        thread_obj.type = KernelObjectType::Thread;
        const KernelHandle handle = AllocateHandle(std::move(thread_obj));
        if (handle == InvalidHandle) {
            r[0] = ErrMaxHandles.raw;
        } else {
            r[0] = ResultSuccess.raw;
            r[1] = handle;
        }
        break;
    }

    case 0x09u: { // ExitThread
        process_exited_ = true;
        break;
    }

    case 0x0Au: { // SleepThread
        timing.AddTicks(1000ULL);
        r[0] = ResultSuccess.raw;
        break;
    }

    case 0x0Bu: { // GetThreadPriority
        r[0] = ResultSuccess.raw;
        r[1] = static_cast<std::uint32_t>(main_thread_priority_);
        break;
    }

    case 0x0Cu: { // SetThreadPriority
        main_thread_priority_ = static_cast<std::int32_t>(r[1]);
        r[0] = ResultSuccess.raw;
        break;
    }

    case 0x13u: { // CreateMutex
        const KernelHandle handle = CreateMutex(r[1] != 0u);
        if (handle == InvalidHandle) {
            r[0] = ErrMaxHandles.raw;
        } else {
            r[0] = ResultSuccess.raw;
            r[1] = handle;
        }
        break;
    }

    case 0x14u: { // ReleaseMutex
        KernelObject* obj = GetObject(r[0]);
        if (obj == nullptr || obj->type != KernelObjectType::Mutex) {
            r[0] = ErrInvalidHandle.raw;
        } else {
            obj->signaled = false;
            obj->count = 0;
            r[0] = ResultSuccess.raw;
        }
        break;
    }

    case 0x15u: { // CreateSemaphore
        const std::int32_t initial_count = static_cast<std::int32_t>(r[1]);
        const std::int32_t max_count = static_cast<std::int32_t>(r[2]);
        if (initial_count < 0 || max_count <= 0 || initial_count > max_count) {
            r[0] = ErrInvalidCombination.raw;
            break;
        }
        const KernelHandle handle = CreateSemaphore(initial_count, max_count);
        if (handle == InvalidHandle) {
            r[0] = ErrMaxHandles.raw;
        } else {
            r[0] = ResultSuccess.raw;
            r[1] = handle;
        }
        break;
    }

    case 0x16u: { // ReleaseSemaphore
        KernelObject* obj = GetObject(r[1]);
        if (obj == nullptr || obj->type != KernelObjectType::Semaphore) {
            r[0] = ErrInvalidHandle.raw;
            break;
        }
        const std::int32_t release_count = static_cast<std::int32_t>(r[2]);
        if (release_count < 0) {
            r[0] = ErrInvalidCombination.raw;
            break;
        }
        const std::int32_t prev_count = obj->count;
        const std::int64_t next_count =
            static_cast<std::int64_t>(obj->count) + static_cast<std::int64_t>(release_count);
        obj->count = static_cast<std::int32_t>(
            std::min<std::int64_t>(next_count, static_cast<std::int64_t>(obj->max_count)));
        r[0] = ResultSuccess.raw;
        r[1] = static_cast<std::uint32_t>(prev_count);
        break;
    }

    case 0x17u: { // CreateEvent
        const KernelHandle handle = CreateEvent(static_cast<ResetType>(r[1]));
        if (handle == InvalidHandle) {
            r[0] = ErrMaxHandles.raw;
        } else {
            r[0] = ResultSuccess.raw;
            r[1] = handle;
        }
        break;
    }

    case 0x18u: { // SignalEvent
        r[0] = SignalEvent(r[0]).raw;
        break;
    }

    case 0x19u: { // ClearEvent
        r[0] = ClearEvent(r[0]).raw;
        break;
    }

    case 0x1Au: { // CreateTimer
        const KernelHandle handle = CreateTimer(static_cast<ResetType>(r[1]));
        if (handle == InvalidHandle) {
            r[0] = ErrMaxHandles.raw;
        } else {
            r[0] = ResultSuccess.raw;
            r[1] = handle;
        }
        break;
    }

    case 0x1Bu: { // SetTimer
        KernelObject* obj = GetObject(r[0]);
        if (obj == nullptr || obj->type != KernelObjectType::Timer) {
            r[0] = ErrInvalidHandle.raw;
        } else {
            obj->signaled = true;
            r[0] = ResultSuccess.raw;
        }
        break;
    }

    case 0x1Cu: { // CancelTimer
        KernelObject* obj = GetObject(r[0]);
        if (obj == nullptr || obj->type != KernelObjectType::Timer) {
            r[0] = ErrInvalidHandle.raw;
        } else {
            obj->signaled = false;
            r[0] = ResultSuccess.raw;
        }
        break;
    }

    case 0x1Eu: { // CreateMemoryBlock
        const KernelHandle handle = CreateSharedMemory(r[2]);
        if (handle == InvalidHandle) {
            r[0] = ErrInvalidSize.raw;
        } else {
            r[0] = ResultSuccess.raw;
            r[1] = handle;
        }
        break;
    }

    case 0x1Fu: { // MapMemoryBlock
        KernelObject* obj = GetObject(r[0]);
        if (obj == nullptr || obj->type != KernelObjectType::SharedMemory ||
            obj->shared_mem_storage.empty()) {
            r[0] = ErrInvalidHandle.raw;
            break;
        }

        std::uint32_t target_addr = r[1];
        if (target_addr == 0u) {
            const std::uint64_t end =
                static_cast<std::uint64_t>(next_shared_map_addr_) + obj->shared_mem_size;
            if (end > static_cast<std::uint64_t>(VramVAddr)) {
                r[0] = ErrOutOfMemory.raw;
                break;
            }
            target_addr = next_shared_map_addr_;
            next_shared_map_addr_ = static_cast<std::uint32_t>(end);
        } else {
            if ((target_addr & PageMask) != 0u ||
                HasRangeOverflow(target_addr, obj->shared_mem_size)) {
                r[0] = ErrInvalidAddress.raw;
                break;
            }
        }

        const PagePermission map_perm = (r[2] == MemPermDontCare || r[2] == 0u)
                                            ? PagePermission::ReadWrite
                                            : ToPagePermission(r[2]);
        if (!memory.MapExternalMemory(target_addr, obj->shared_mem_storage.data(),
                                      obj->shared_mem_size, map_perm, MemoryState::Shared)) {
            r[0] = ErrInvalidAddress.raw;
            break;
        }
        obj->shared_mem_vaddr = target_addr;
        obj->shared_mem_mappings.push_back({target_addr, obj->shared_mem_size});
        r[0] = ResultSuccess.raw;
        break;
    }

    case 0x20u: { // UnmapMemoryBlock
        KernelObject* obj = GetObject(r[0]);
        if (obj == nullptr || obj->type != KernelObjectType::SharedMemory) {
            r[0] = ErrInvalidHandle.raw;
            break;
        }
        const std::uint32_t unmap_addr = (r[1] != 0u) ? r[1] : obj->shared_mem_vaddr;
        if (unmap_addr != 0u && obj->shared_mem_size != 0u) {
            memory.UnmapRange(unmap_addr, obj->shared_mem_size);
            std::erase_if(obj->shared_mem_mappings, [unmap_addr](const auto& m) {
                return m.vaddr == unmap_addr;
            });
        }
        obj->shared_mem_vaddr =
            obj->shared_mem_mappings.empty() ? 0u : obj->shared_mem_mappings.back().vaddr;
        r[0] = ResultSuccess.raw;
        break;
    }

    case 0x21u: { // CreateAddressArbiter
        const KernelHandle handle = CreateAddressArbiter();
        if (handle == InvalidHandle) {
            r[0] = ErrMaxHandles.raw;
        } else {
            r[0] = ResultSuccess.raw;
            r[1] = handle;
        }
        break;
    }

    case 0x22u: { // ArbitrateAddress
        KernelObject* obj = GetObject(r[0]);
        if (obj == nullptr || obj->type != KernelObjectType::AddressArbiter) {
            r[0] = ErrInvalidHandle.raw;
        } else {
            r[0] = ResultSuccess.raw;
        }
        break;
    }

    case 0x23u: { // CloseHandle
        r[0] = CloseHandle(r[0], &memory).raw;
        break;
    }

    case 0x24u: { // WaitSynchronization1
        KernelObject* obj = GetObject(r[0]);
        if (obj == nullptr) {
            r[0] = ErrInvalidHandle.raw;
            break;
        }
        const std::uint64_t timeout_raw =
            (static_cast<std::uint64_t>(r[3]) << 32u) | static_cast<std::uint64_t>(r[2]);
        const std::int64_t timeout = static_cast<std::int64_t>(timeout_raw);

        switch (obj->type) {
        case KernelObjectType::Event:
            if (obj->signaled) {
                if (obj->reset_type == ResetType::OneShot ||
                    obj->reset_type == ResetType::Pulse) {
                    obj->signaled = false;
                }
                r[0] = ResultSuccess.raw;
            } else if (timeout == 0) {
                r[0] = ErrTimeout.raw;
            } else {
                timing.AddTicks(1000ULL);
                r[0] = ResultSuccess.raw;
            }
            break;

        case KernelObjectType::Mutex:
            obj->signaled = true;
            obj->count = 1;
            r[0] = ResultSuccess.raw;
            break;

        case KernelObjectType::Semaphore:
            if (obj->count > 0) {
                --obj->count;
                r[0] = ResultSuccess.raw;
            } else if (timeout == 0) {
                r[0] = ErrTimeout.raw;
            } else {
                timing.AddTicks(1000ULL);
                r[0] = ResultSuccess.raw;
            }
            break;

        case KernelObjectType::Timer:
            if (obj->signaled) {
                if (obj->reset_type == ResetType::OneShot ||
                    obj->reset_type == ResetType::Pulse) {
                    obj->signaled = false;
                }
                r[0] = ResultSuccess.raw;
            } else if (timeout == 0) {
                r[0] = ErrTimeout.raw;
            } else {
                timing.AddTicks(1000ULL);
                r[0] = ResultSuccess.raw;
            }
            break;

        case KernelObjectType::Thread:
            r[0] = ResultSuccess.raw;
            break;

        case KernelObjectType::None:
        case KernelObjectType::SharedMemory:
        case KernelObjectType::ClientSession:
        case KernelObjectType::AddressArbiter:
        case KernelObjectType::ResourceLimit:
            r[0] = ErrInvalidHandle.raw;
            break;
        }
        break;
    }

    case 0x25u: { // WaitSynchronizationN
        const std::uint32_t handles_ptr = r[1];
        const std::int32_t signed_count = static_cast<std::int32_t>(r[2]);
        const bool wait_all = (r[3] != 0u);

        if (signed_count < 0 || signed_count > 64) {
            r[0] = ErrInvalidSize.raw;
            break;
        }
        const std::uint32_t count = static_cast<std::uint32_t>(signed_count);
        if (count == 0u) {
            r[0] = ResultSuccess.raw;
            r[1] = 0u;
            break;
        }

        std::array<KernelObject*, 64> objects{};
        bool ok = true;
        ResultCode err = ResultSuccess;
        for (std::uint32_t i = 0u; i < count; ++i) {
            const auto raw_handle = memory.Read32(handles_ptr + i * 4u);
            if (!raw_handle.has_value()) {
                err = ErrInvalidAddress;
                ok = false;
                break;
            }
            KernelObject* obj = GetObject(*raw_handle);
            if (obj == nullptr) {
                err = ErrInvalidHandle;
                ok = false;
                break;
            }
            objects[i] = obj;
        }
        if (!ok) {
            r[0] = err.raw;
            break;
        }

        std::uint32_t ready_index = 0u;
        bool found_ready = false;
        for (std::uint32_t i = 0u; i < count; ++i) {
            KernelObject* obj = objects[i];
            bool is_ready = false;
            switch (obj->type) {
            case KernelObjectType::Event:
            case KernelObjectType::Timer:
                if (obj->signaled) {
                    if (obj->reset_type == ResetType::OneShot ||
                        obj->reset_type == ResetType::Pulse) {
                        obj->signaled = false;
                    }
                    is_ready = true;
                }
                break;
            case KernelObjectType::Mutex:
                obj->signaled = true;
                obj->count = 1;
                is_ready = true;
                break;
            case KernelObjectType::Semaphore:
                if (obj->count > 0) {
                    --obj->count;
                    is_ready = true;
                }
                break;
            case KernelObjectType::Thread:
                is_ready = true;
                break;
            case KernelObjectType::None:
            case KernelObjectType::SharedMemory:
            case KernelObjectType::ClientSession:
            case KernelObjectType::AddressArbiter:
            case KernelObjectType::ResourceLimit:
                break;
            }

            if (is_ready) {
                if (!found_ready) {
                    ready_index = i;
                    found_ready = true;
                }
                if (!wait_all) {
                    break;
                }
            }
        }

        if (!found_ready) {
            timing.AddTicks(1000ULL);
        }
        r[0] = ResultSuccess.raw;
        r[1] = ready_index;
        break;
    }

    case 0x27u: { // DuplicateHandle
        const KernelHandle orig_handle = r[1];
        if (orig_handle == CurrentThreadHandle) {
            KernelObject thread_obj{};
            thread_obj.type = KernelObjectType::Thread;
            const KernelHandle dup = AllocateHandle(std::move(thread_obj));
            if (dup == InvalidHandle) {
                r[0] = ErrMaxHandles.raw;
            } else {
                r[0] = ResultSuccess.raw;
                r[1] = dup;
            }
            break;
        }
        const KernelObject* orig = GetObject(orig_handle);
        if (orig == nullptr) {
            r[0] = ErrInvalidHandle.raw;
            break;
        }
        KernelObject copy = *orig;
        const KernelHandle dup = AllocateHandle(std::move(copy));
        if (dup == InvalidHandle) {
            r[0] = ErrMaxHandles.raw;
        } else {
            r[0] = ResultSuccess.raw;
            r[1] = dup;
        }
        break;
    }

    case 0x28u: { // GetSystemTick
        const std::uint64_t ticks = timing.GetTicks();
        r[0] = static_cast<std::uint32_t>(ticks & 0xFFFF'FFFFu);
        r[1] = static_cast<std::uint32_t>(ticks >> 32u);
        break;
    }

    case 0x2Du: { // ConnectToPort
        std::string port_name;
        port_name.reserve(16u);
        bool mem_ok = true;
        for (std::uint32_t i = 0u; i < 16u; ++i) {
            const auto byte = memory.Read8(r[1] + i);
            if (!byte.has_value()) {
                mem_ok = false;
                break;
            }
            if (*byte == 0u) {
                break;
            }
            port_name.push_back(static_cast<char>(*byte));
        }
        if (!mem_ok) {
            r[0] = ErrInvalidAddress.raw;
            break;
        }
        if (!port_connect_handler_) {
            r[0] = ErrNotFound.raw;
            break;
        }
        const auto session_id = port_connect_handler_(port_name);
        if (!session_id.has_value()) {
            r[0] = ErrNotFound.raw;
            break;
        }
        const KernelHandle session_handle = CreateClientSession(*session_id, port_name);
        if (session_handle == InvalidHandle) {
            r[0] = ErrMaxHandles.raw;
            break;
        }
        r[0] = ResultSuccess.raw;
        r[1] = session_handle;
        break;
    }

    case 0x32u: { // SendSyncRequest
        KernelObject* obj = GetObject(r[0]);
        if (obj == nullptr || obj->type != KernelObjectType::ClientSession) {
            r[0] = ErrInvalidHandle.raw;
            break;
        }
        if (!ipc_sync_handler_) {
            r[0] = ErrNotFound.raw;
            break;
        }
        r[0] = ipc_sync_handler_(obj->session_id, ctx.tls_vaddr).raw;
        break;
    }

    case 0x35u: { // GetProcessId
        r[0] = ResultSuccess.raw;
        r[1] = process_id_;
        break;
    }

    case 0x37u: { // GetThreadId
        r[0] = ResultSuccess.raw;
        r[1] = main_thread_id_;
        break;
    }

    case 0x38u: { // GetResourceLimit
        KernelObject limit_obj{};
        limit_obj.type = KernelObjectType::ResourceLimit;
        const KernelHandle handle = AllocateHandle(std::move(limit_obj));
        if (handle == InvalidHandle) {
            r[0] = ErrMaxHandles.raw;
        } else {
            r[0] = ResultSuccess.raw;
            r[1] = handle;
        }
        break;
    }

    case 0x3Au: { // GetResourceLimitCurrentValues
        const std::uint32_t values_ptr = r[0];
        const std::uint32_t count = std::min(r[3], 16u);
        if (values_ptr != 0u) {
            for (std::uint32_t i = 0u; i < count; ++i) {
                (void)memory.Write64(values_ptr + i * 8u, 0ULL);
            }
        }
        r[0] = ResultSuccess.raw;
        break;
    }

    case 0x3Cu: { // Break
        guest_break_ = true;
        last_break_reason_ = r[0];
        r[0] = ResultSuccess.raw;
        break;
    }

    case 0x3Du: { // OutputDebugString
        const std::uint32_t str_ptr = r[0];
        const std::uint32_t length = std::min(r[1], 512u);
        std::string msg;
        msg.reserve(length);
        for (std::uint32_t i = 0u; i < length; ++i) {
            const auto byte = memory.Read8(str_ptr + i);
            if (!byte.has_value()) {
                break;
            }
            msg.push_back(static_cast<char>(*byte));
        }
        debug_output_.push_back(std::move(msg));
        r[0] = ResultSuccess.raw;
        break;
    }

    default: {
        r[0] = ErrUnsupportedSvc.raw;
        break;
    }
    }
}

} // namespace Emulation::Ctr
