// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include "emulation/ctr/memory.h"
#include "emulation/handheld_common/endian.h"

#include <algorithm>
#include <bit>
#include <cstring>
#include <utility>

namespace Emulation::Ctr {

namespace {

constexpr std::uint64_t AddressSpaceLimit = 0x1'0000'0000ULL;
constexpr std::uint64_t MaxOwnedMemoryBytes = FcramSize;

// ConfigMem offsets (Citra ConfigMem::ConfigMemDef).
constexpr std::size_t ConfigKernelVersionOffset = 0x00U;
constexpr std::size_t ConfigUnitInfoOffset = 0x14U;
constexpr std::size_t ConfigAppMemTypeOffset = 0x30U;
constexpr std::size_t ConfigAppMemAllocOffset = 0x40U;
constexpr std::size_t ConfigSysMemAllocOffset = 0x48U;
constexpr std::size_t ConfigBaseMemAllocOffset = 0x50U;
constexpr std::size_t ConfigFirmVersionOffset = 0x60U;

constexpr std::uint32_t DefaultKernelVersion = 0x0232'0000U;
constexpr std::uint32_t DefaultFirmVersion = 0x0232'0000U;
constexpr std::uint32_t DefaultAppMemAlloc = 0x0400'0000U;  // 64 MiB
constexpr std::uint32_t DefaultSysMemAlloc = 0x02C0'0000U;  // 44 MiB
constexpr std::uint32_t DefaultBaseMemAlloc = 0x0140'0000U; // 20 MiB

// SharedPage offsets (Citra SharedPage::SharedPageDef).
constexpr std::size_t SharedDateTimeCounterOffset = 0x00U;
constexpr std::size_t SharedRunningHwOffset = 0x04U;
constexpr std::size_t SharedMcuHwInfoOffset = 0x05U;
constexpr std::size_t SharedSlider3dOffset = 0x08U;
constexpr std::size_t SharedDateTime0Offset = 0x20U;
constexpr std::size_t SharedDateTime1Offset = 0x40U;
constexpr std::size_t SharedWifiLinkLevelOffset = 0x66U;
constexpr std::size_t SharedNetworkStateOffset = 0x67U;
constexpr std::size_t SharedBatteryStateOffset = 0x68U;
constexpr std::size_t SharedLegacySlider3dOffset = 0x80U;
constexpr std::size_t SharedLegacyBatteryStateOffset = 0x86U;

// 2000-01-01 00:00:00 UTC in milliseconds since 1900-01-01 00:00:00 UTC (3DS RTC epoch).
constexpr std::uint64_t BaseDateTimeMs = 3'155'673'600'000ULL;

void WriteDateTimeEntry(std::uint8_t* dst, std::uint64_t date_time_ms, std::uint64_t arm11_ticks) {
    Emulation::Handheld::WriteLe64(dst + 0x00U, date_time_ms);
    Emulation::Handheld::WriteLe64(dst + 0x08U, arm11_ticks);
    Emulation::Handheld::WriteLe64(dst + 0x10U, Arm11ClockHz);
    Emulation::Handheld::WriteLe64(dst + 0x18U, 0ULL);
}

void SetMemoryError(MemoryError* err, MemoryErrorKind kind, AccessKind access,
                    std::uint32_t address, std::uint32_t size) {
    if (err != nullptr) {
        err->kind = kind;
        err->access = access;
        err->address = address;
        err->size = size;
    }
}

void ClearMemoryError(MemoryError* err) {
    if (err != nullptr) {
        *err = MemoryError{};
    }
}

[[nodiscard]] bool IsValidPageAlignedRange(std::uint32_t vaddr, std::uint32_t size) {
    if (size == 0U) {
        return false;
    }
    if ((vaddr & PageMask) != 0U || (size & PageMask) != 0U) {
        return false;
    }
    return (static_cast<std::uint64_t>(vaddr) + static_cast<std::uint64_t>(size)) <=
           AddressSpaceLimit;
}

} // namespace

MemorySystem::MemorySystem() : page_table_(PageTableNumEntries), vram_(VramSize, 0U) {
    MapSystemPages();
}

void MemorySystem::Reset() {
    std::fill(page_table_.begin(), page_table_.end(), PageEntry{});
    owned_regions_.clear();
    std::fill(vram_.begin(), vram_.end(), std::uint8_t{0});
    config_mem_.fill(0U);
    shared_page_.fill(0U);
    tls_area_.fill(0U);
    MapSystemPages();
}

void MemorySystem::MapSystemPages() {
    static_cast<void>(MapExternalMemory(VramVAddr, vram_.data(), VramSize,
                                        PagePermission::ReadWrite, MemoryState::IO));

    Emulation::Handheld::WriteLe32(config_mem_.data() + ConfigKernelVersionOffset,
                                   DefaultKernelVersion);
    config_mem_[ConfigUnitInfoOffset] = 0x01U;
    config_mem_[ConfigAppMemTypeOffset] = 0x00U;
    Emulation::Handheld::WriteLe32(config_mem_.data() + ConfigAppMemAllocOffset,
                                   DefaultAppMemAlloc);
    Emulation::Handheld::WriteLe32(config_mem_.data() + ConfigSysMemAllocOffset,
                                   DefaultSysMemAlloc);
    Emulation::Handheld::WriteLe32(config_mem_.data() + ConfigBaseMemAllocOffset,
                                   DefaultBaseMemAlloc);
    Emulation::Handheld::WriteLe32(config_mem_.data() + ConfigFirmVersionOffset,
                                   DefaultFirmVersion);
    static_cast<void>(MapExternalMemory(ConfigMemVAddr, config_mem_.data(), ConfigMemSize,
                                        PagePermission::Read, MemoryState::Static));

    Emulation::Handheld::WriteLe32(shared_page_.data() + SharedDateTimeCounterOffset, 0U);
    shared_page_[SharedRunningHwOffset] = 0x01U;
    shared_page_[SharedMcuHwInfoOffset] = 0x00U;
    const std::uint32_t zero_slider_bits = std::bit_cast<std::uint32_t>(0.0f);
    Emulation::Handheld::WriteLe32(shared_page_.data() + SharedSlider3dOffset, zero_slider_bits);
    Emulation::Handheld::WriteLe32(shared_page_.data() + SharedLegacySlider3dOffset,
                                   zero_slider_bits);
    WriteDateTimeEntry(shared_page_.data() + SharedDateTime0Offset, BaseDateTimeMs, 0ULL);
    WriteDateTimeEntry(shared_page_.data() + SharedDateTime1Offset, BaseDateTimeMs, 0ULL);
    shared_page_[SharedWifiLinkLevelOffset] = 3U;
    shared_page_[SharedNetworkStateOffset] = 2U;
    shared_page_[SharedBatteryStateOffset] = 5U;
    shared_page_[SharedLegacyBatteryStateOffset] = 5U;
    static_cast<void>(MapExternalMemory(SharedPageVAddr, shared_page_.data(), SharedPageSize,
                                        PagePermission::Read, MemoryState::Shared));

    static_cast<void>(MapExternalMemory(TlsAreaVAddr, tls_area_.data(), PageSize,
                                        PagePermission::ReadWrite, MemoryState::Private));
}

bool MemorySystem::MapOwnedMemory(std::uint32_t vaddr, std::uint32_t size, PagePermission perm,
                                  MemoryState state) {
    if (!IsValidPageAlignedRange(vaddr, size)) {
        return false;
    }
    std::uint64_t total_owned_bytes = 0u;
    for (const auto& existing : owned_regions_) {
        total_owned_bytes += existing->storage.size();
    }
    if (static_cast<std::uint64_t>(size) > MaxOwnedMemoryBytes ||
        total_owned_bytes + static_cast<std::uint64_t>(size) > MaxOwnedMemoryBytes) {
        return false;
    }

    auto region = std::make_unique<OwnedRegion>();
    region->base = vaddr;
    region->size = size;
    region->storage.assign(static_cast<std::size_t>(size), std::uint8_t{0});

    const std::size_t first_page = static_cast<std::size_t>(vaddr >> PageBits);
    const std::size_t num_pages = static_cast<std::size_t>(size >> PageBits);
    std::uint8_t* const base_ptr = region->storage.data();
    for (std::size_t i = 0; i < num_pages; ++i) {
        page_table_[first_page + i] = PageEntry{
            base_ptr + (i * PageSize),
            perm,
            state,
        };
    }

    owned_regions_.push_back(std::move(region));
    return true;
}

bool MemorySystem::MapExternalMemory(std::uint32_t vaddr, std::uint8_t* backing,
                                     std::uint32_t size, PagePermission perm, MemoryState state) {
    if (backing == nullptr || !IsValidPageAlignedRange(vaddr, size)) {
        return false;
    }

    const std::size_t first_page = static_cast<std::size_t>(vaddr >> PageBits);
    const std::size_t num_pages = static_cast<std::size_t>(size >> PageBits);
    for (std::size_t i = 0; i < num_pages; ++i) {
        page_table_[first_page + i] = PageEntry{
            backing + (i * PageSize),
            perm,
            state,
        };
    }
    return true;
}

void MemorySystem::UnmapRange(std::uint32_t vaddr, std::uint32_t size) {
    if (!IsValidPageAlignedRange(vaddr, size)) {
        return;
    }

    const std::size_t first_page = static_cast<std::size_t>(vaddr >> PageBits);
    const std::size_t num_pages = static_cast<std::size_t>(size >> PageBits);
    for (std::size_t i = 0; i < num_pages; ++i) {
        page_table_[first_page + i] = PageEntry{};
    }

    const std::uint64_t unmap_begin = static_cast<std::uint64_t>(vaddr);
    const std::uint64_t unmap_end = unmap_begin + static_cast<std::uint64_t>(size);
    std::erase_if(owned_regions_, [this, unmap_begin, unmap_end](const auto& region) {
        const std::uint64_t reg_begin = static_cast<std::uint64_t>(region->base);
        const std::uint64_t reg_end = reg_begin + static_cast<std::uint64_t>(region->size);
        if (reg_end <= unmap_begin || reg_begin >= unmap_end) {
            return false;
        }
        const std::uint8_t* const data_begin = region->storage.data();
        const std::uint8_t* const data_end = data_begin + region->storage.size();
        const std::size_t reg_first_page = static_cast<std::size_t>(region->base >> PageBits);
        const std::size_t reg_num_pages = static_cast<std::size_t>(region->size >> PageBits);
        for (std::size_t p = 0; p < reg_num_pages; ++p) {
            const std::uint8_t* const ptr = page_table_[reg_first_page + p].ptr;
            if (ptr >= data_begin && ptr < data_end) {
                return false;
            }
        }
        return true;
    });
}

bool MemorySystem::ProtectRange(std::uint32_t vaddr, std::uint32_t size, PagePermission perm) {
    if (!IsValidPageAlignedRange(vaddr, size)) {
        return false;
    }

    const std::size_t first_page = static_cast<std::size_t>(vaddr >> PageBits);
    const std::size_t num_pages = static_cast<std::size_t>(size >> PageBits);
    for (std::size_t i = 0; i < num_pages; ++i) {
        if (page_table_[first_page + i].ptr == nullptr) {
            return false;
        }
    }
    for (std::size_t i = 0; i < num_pages; ++i) {
        page_table_[first_page + i].perm = perm;
    }
    return true;
}

MemoryRegionInfo MemorySystem::QueryMemory(std::uint32_t vaddr) const {
    const std::size_t target_page = static_cast<std::size_t>(vaddr >> PageBits);
    const PageEntry& target = page_table_[target_page];
    const bool target_mapped = target.ptr != nullptr;

    std::size_t start_page = target_page;
    while (start_page > 0U) {
        const PageEntry& prev = page_table_[start_page - 1U];
        if ((prev.ptr != nullptr) != target_mapped || prev.state != target.state ||
            prev.perm != target.perm) {
            break;
        }
        --start_page;
    }

    std::size_t end_page = target_page + 1U;
    while (end_page < PageTableNumEntries) {
        const PageEntry& next = page_table_[end_page];
        if ((next.ptr != nullptr) != target_mapped || next.state != target.state ||
            next.perm != target.perm) {
            break;
        }
        ++end_page;
    }

    const std::uint32_t base_address = static_cast<std::uint32_t>(start_page << PageBits);
    const std::uint64_t byte_size = static_cast<std::uint64_t>(end_page - start_page) << PageBits;
    const std::uint32_t region_size = (byte_size > 0xFFFF'FFFFULL)
                                          ? static_cast<std::uint32_t>(0xFFFF'F000U)
                                          : static_cast<std::uint32_t>(byte_size);
    return MemoryRegionInfo{base_address, region_size, target.perm, target.state};
}

bool MemorySystem::IsValidVirtualAddress(std::uint32_t vaddr) const {
    const PageEntry* entry = LookupPage(vaddr);
    return entry != nullptr && entry->ptr != nullptr;
}

template <typename T>
std::optional<T> MemorySystem::ReadScalar(std::uint32_t vaddr, MemoryError* err) const {
    constexpr std::uint32_t Width = static_cast<std::uint32_t>(sizeof(T));
    if (static_cast<std::uint64_t>(vaddr) + Width > AddressSpaceLimit) {
        SetMemoryError(err, MemoryErrorKind::AddressOverflow, AccessKind::Read, vaddr, Width);
        return std::nullopt;
    }

    T value = 0;
    for (std::uint32_t i = 0U; i < Width; ++i) {
        const std::uint32_t addr = vaddr + i;
        const PageEntry* entry = LookupPage(addr);
        if (entry == nullptr || entry->ptr == nullptr) {
            SetMemoryError(err, MemoryErrorKind::Unmapped, AccessKind::Read, addr, Width);
            return std::nullopt;
        }
        if (!HasPermission(entry->perm, PagePermission::Read)) {
            SetMemoryError(err, MemoryErrorKind::PermissionDenied, AccessKind::Read, addr, Width);
            return std::nullopt;
        }
        value = static_cast<T>(
            value | (static_cast<T>(entry->ptr[static_cast<std::size_t>(addr & PageMask)])
                     << (i * 8U)));
    }

    ClearMemoryError(err);
    return value;
}

template <typename T>
bool MemorySystem::WriteScalar(std::uint32_t vaddr, T value, MemoryError* err) {
    constexpr std::uint32_t Width = static_cast<std::uint32_t>(sizeof(T));
    if (static_cast<std::uint64_t>(vaddr) + Width > AddressSpaceLimit) {
        SetMemoryError(err, MemoryErrorKind::AddressOverflow, AccessKind::Write, vaddr, Width);
        return false;
    }

    for (std::uint32_t i = 0U; i < Width; ++i) {
        const std::uint32_t addr = vaddr + i;
        const PageEntry* entry = LookupPage(addr);
        if (entry == nullptr || entry->ptr == nullptr) {
            SetMemoryError(err, MemoryErrorKind::Unmapped, AccessKind::Write, addr, Width);
            return false;
        }
        if (!HasPermission(entry->perm, PagePermission::Write)) {
            SetMemoryError(err, MemoryErrorKind::PermissionDenied, AccessKind::Write, addr, Width);
            return false;
        }
    }

    for (std::uint32_t i = 0U; i < Width; ++i) {
        const std::uint32_t addr = vaddr + i;
        PageEntry* entry = LookupPage(addr);
        entry->ptr[static_cast<std::size_t>(addr & PageMask)] =
            static_cast<std::uint8_t>((value >> (i * 8U)) & 0xFFU);
    }

    ClearMemoryError(err);
    return true;
}

std::optional<std::uint8_t> MemorySystem::Read8(std::uint32_t vaddr, MemoryError* err) const {
    return ReadScalar<std::uint8_t>(vaddr, err);
}

std::optional<std::uint16_t> MemorySystem::Read16(std::uint32_t vaddr, MemoryError* err) const {
    return ReadScalar<std::uint16_t>(vaddr, err);
}

std::optional<std::uint32_t> MemorySystem::Read32(std::uint32_t vaddr, MemoryError* err) const {
    return ReadScalar<std::uint32_t>(vaddr, err);
}

std::optional<std::uint64_t> MemorySystem::Read64(std::uint32_t vaddr, MemoryError* err) const {
    return ReadScalar<std::uint64_t>(vaddr, err);
}

std::optional<std::uint32_t> MemorySystem::ReadCode(std::uint32_t vaddr, MemoryError* err) const {
    constexpr std::uint32_t Width = 4U;
    if (static_cast<std::uint64_t>(vaddr) + Width > AddressSpaceLimit) {
        SetMemoryError(err, MemoryErrorKind::AddressOverflow, AccessKind::Fetch, vaddr, Width);
        return std::nullopt;
    }
    if ((vaddr & 3U) != 0U) {
        SetMemoryError(err, MemoryErrorKind::Misaligned, AccessKind::Fetch, vaddr, Width);
        return std::nullopt;
    }

    const PageEntry* entry = LookupPage(vaddr);
    if (entry == nullptr || entry->ptr == nullptr) {
        SetMemoryError(err, MemoryErrorKind::Unmapped, AccessKind::Fetch, vaddr, Width);
        return std::nullopt;
    }
    if (!HasPermission(entry->perm, PagePermission::Execute)) {
        SetMemoryError(err, MemoryErrorKind::PermissionDenied, AccessKind::Fetch, vaddr, Width);
        return std::nullopt;
    }

    ClearMemoryError(err);
    return Emulation::Handheld::ReadLe32(entry->ptr + static_cast<std::size_t>(vaddr & PageMask));
}

bool MemorySystem::Write8(std::uint32_t vaddr, std::uint8_t value, MemoryError* err) {
    return WriteScalar<std::uint8_t>(vaddr, value, err);
}

bool MemorySystem::Write16(std::uint32_t vaddr, std::uint16_t value, MemoryError* err) {
    return WriteScalar<std::uint16_t>(vaddr, value, err);
}

bool MemorySystem::Write32(std::uint32_t vaddr, std::uint32_t value, MemoryError* err) {
    return WriteScalar<std::uint32_t>(vaddr, value, err);
}

bool MemorySystem::Write64(std::uint32_t vaddr, std::uint64_t value, MemoryError* err) {
    return WriteScalar<std::uint64_t>(vaddr, value, err);
}

namespace {

template <typename PageSpan>
bool TransferBlock(PageSpan page_table, std::uint32_t vaddr, std::uint8_t* read_dst,
                   const std::uint8_t* write_src, std::size_t size, PagePermission required_perm) {
    if (size == 0U) {
        return true;
    }
    if (static_cast<std::uint64_t>(vaddr) + static_cast<std::uint64_t>(size) > AddressSpaceLimit) {
        return false;
    }

    const std::size_t first_page = static_cast<std::size_t>(vaddr >> PageBits);
    const std::uint64_t last_byte =
        static_cast<std::uint64_t>(vaddr) + static_cast<std::uint64_t>(size) - 1ULL;
    const std::size_t last_page = static_cast<std::size_t>(last_byte >> PageBits);
    for (std::size_t page = first_page; page <= last_page; ++page) {
        const auto& entry = page_table[page];
        if (entry.ptr == nullptr || !HasPermission(entry.perm, required_perm)) {
            return false;
        }
    }

    std::size_t copied = 0U;
    while (copied < size) {
        const std::uint32_t curr_vaddr = vaddr + static_cast<std::uint32_t>(copied);
        const std::size_t page_offset = static_cast<std::size_t>(curr_vaddr & PageMask);
        const std::size_t chunk =
            std::min(size - copied, static_cast<std::size_t>(PageSize) - page_offset);
        const auto& entry = page_table[static_cast<std::size_t>(curr_vaddr >> PageBits)];
        if (read_dst != nullptr) {
            std::memcpy(read_dst + copied, entry.ptr + page_offset, chunk);
        } else {
            std::memcpy(entry.ptr + page_offset, write_src + copied, chunk);
        }
        copied += chunk;
    }
    return true;
}

} // namespace

bool MemorySystem::ReadBlock(std::uint32_t vaddr, std::span<std::uint8_t> dst) const {
    return TransferBlock(std::span<const PageEntry>{page_table_}, vaddr, dst.data(), nullptr,
                         dst.size(), PagePermission::Read);
}

bool MemorySystem::WriteBlock(std::uint32_t vaddr, std::span<const std::uint8_t> src) {
    return TransferBlock(std::span<PageEntry>{page_table_}, vaddr, nullptr, src.data(), src.size(),
                         PagePermission::Write);
}

bool MemorySystem::WriteLoaderBytes(std::uint32_t vaddr, std::span<const std::uint8_t> src) {
    return TransferBlock(std::span<PageEntry>{page_table_}, vaddr, nullptr, src.data(), src.size(),
                         PagePermission::None);
}

std::uint8_t* MemorySystem::GetPhysicalPointer(std::uint32_t paddr, std::size_t size) {
    return const_cast<std::uint8_t*>(std::as_const(*this).GetPhysicalPointer(paddr, size));
}

const std::uint8_t* MemorySystem::GetPhysicalPointer(std::uint32_t paddr, std::size_t size) const {
    const std::size_t effective_size = (size == 0U) ? 1U : size;

    if (paddr >= VramPAddr && paddr < (VramPAddr + VramSize)) {
        const std::size_t offset = static_cast<std::size_t>(paddr - VramPAddr);
        if (effective_size > static_cast<std::size_t>(VramSize) - offset) {
            return nullptr;
        }
        return vram_.data() + offset;
    }

    if (paddr >= FcramPAddr && paddr < (FcramPAddr + FcramSize)) {
        const std::size_t offset = static_cast<std::size_t>(paddr - FcramPAddr);
        if (effective_size > static_cast<std::size_t>(FcramSize) - offset) {
            return nullptr;
        }

        const std::uint32_t linear_vaddr = LinearHeapVAddr + static_cast<std::uint32_t>(offset);
        const std::size_t first_page = static_cast<std::size_t>(linear_vaddr >> PageBits);
        const std::uint64_t last_byte = static_cast<std::uint64_t>(linear_vaddr) +
                                        static_cast<std::uint64_t>(effective_size) - 1ULL;
        const std::size_t last_page = static_cast<std::size_t>(last_byte >> PageBits);
        if (last_page >= page_table_.size()) {
            return nullptr;
        }

        const std::uint8_t* const base_page_ptr = page_table_[first_page].ptr;
        if (base_page_ptr == nullptr) {
            return nullptr;
        }
        for (std::size_t page = first_page + 1U; page <= last_page; ++page) {
            const std::uint8_t* const expected_ptr =
                base_page_ptr + ((page - first_page) * static_cast<std::size_t>(PageSize));
            if (page_table_[page].ptr != expected_ptr) {
                return nullptr;
            }
        }
        return base_page_ptr + static_cast<std::size_t>(linear_vaddr & PageMask);
    }

    return nullptr;
}

std::optional<std::uint32_t> MemorySystem::VirtualToPhysical(std::uint32_t vaddr) const {
    if (vaddr >= VramVAddr && vaddr < (VramVAddr + VramSize)) {
        return VramPAddr + (vaddr - VramVAddr);
    }
    if (vaddr >= LinearHeapVAddr && vaddr < (LinearHeapVAddr + FcramSize)) {
        return FcramPAddr + (vaddr - LinearHeapVAddr);
    }
    return std::nullopt;
}

void MemorySystem::UpdateSharedPage(std::uint64_t arm11_ticks, float slider_3d) {
    const std::uint32_t next_counter =
        Emulation::Handheld::ReadLe32(shared_page_.data() + SharedDateTimeCounterOffset) + 1U;
    Emulation::Handheld::WriteLe32(shared_page_.data() + SharedDateTimeCounterOffset, next_counter);

    const std::uint32_t slider_bits = std::bit_cast<std::uint32_t>(slider_3d);
    Emulation::Handheld::WriteLe32(shared_page_.data() + SharedSlider3dOffset, slider_bits);
    Emulation::Handheld::WriteLe32(shared_page_.data() + SharedLegacySlider3dOffset, slider_bits);

    const std::uint64_t elapsed_ms =
        ((arm11_ticks / Arm11ClockHz) * 1000ULL) +
        (((arm11_ticks % Arm11ClockHz) * 1000ULL) / Arm11ClockHz);
    const std::uint64_t date_time_ms = BaseDateTimeMs + elapsed_ms;
    WriteDateTimeEntry(shared_page_.data() + SharedDateTime0Offset, date_time_ms, arm11_ticks);
    WriteDateTimeEntry(shared_page_.data() + SharedDateTime1Offset, date_time_ms, arm11_ticks);
}

const MemorySystem::PageEntry* MemorySystem::LookupPage(std::uint32_t vaddr) const {
    const std::size_t page_index = static_cast<std::size_t>(vaddr >> PageBits);
    if (page_index >= page_table_.size()) {
        return nullptr;
    }
    return &page_table_[page_index];
}

MemorySystem::PageEntry* MemorySystem::LookupPage(std::uint32_t vaddr) {
    return const_cast<PageEntry*>(std::as_const(*this).LookupPage(vaddr));
}

} // namespace Emulation::Ctr
