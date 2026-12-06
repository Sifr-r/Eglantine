// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <vector>

#include "emulation/ctr/error.h"
#include "emulation/ctr/types.h"

namespace Emulation::Ctr {

enum class PagePermission : std::uint8_t {
    None = 0,
    Read = 1u << 0,
    Write = 1u << 1,
    Execute = 1u << 2,
    ReadWrite = Read | Write,
    ReadExecute = Read | Execute,
    ReadWriteExecute = Read | Write | Execute,
};

[[nodiscard]] constexpr PagePermission operator|(PagePermission a, PagePermission b) {
    return static_cast<PagePermission>(static_cast<std::uint8_t>(a) |
                                       static_cast<std::uint8_t>(b));
}

[[nodiscard]] constexpr bool HasPermission(PagePermission perms, PagePermission required) {
    return (static_cast<std::uint8_t>(perms) & static_cast<std::uint8_t>(required)) ==
           static_cast<std::uint8_t>(required);
}

enum class MemoryState : std::uint32_t {
    Free = 0,
    Reserved = 1,
    IO = 2,
    Static = 3,
    Code = 4,
    Private = 5,
    Shared = 6,
    Continuous = 7,
    Aliased = 8,
    Alias = 9,
    AliasCode = 10,
    Locked = 11,
};

struct MemoryRegionInfo {
    std::uint32_t base_address = 0;
    std::uint32_t size = 0;
    PagePermission permission = PagePermission::None;
    MemoryState state = MemoryState::Free;
};

// Citra-guided 3DS virtual memory system with 4 KiB page table, VRAM, ConfigMem, SharedPage, and TLS.
class MemorySystem {
public:
    MemorySystem();
    ~MemorySystem() = default;

    MemorySystem(const MemorySystem&) = delete;
    MemorySystem& operator=(const MemorySystem&) = delete;

    void Reset();

    // Maps an owned backing buffer into virtual address space (page-aligned vaddr and size).
    [[nodiscard]] bool MapOwnedMemory(std::uint32_t vaddr, std::uint32_t size,
                                      PagePermission perm, MemoryState state);

    // Maps a borrowed non-owning backing buffer (e.g. VRAM, SharedPage, ConfigMem, TLS).
    [[nodiscard]] bool MapExternalMemory(std::uint32_t vaddr, std::uint8_t* backing,
                                         std::uint32_t size, PagePermission perm,
                                         MemoryState state);

    // Unmaps a page-aligned range.
    void UnmapRange(std::uint32_t vaddr, std::uint32_t size);

    // Updates permissions on already-mapped pages.
    [[nodiscard]] bool ProtectRange(std::uint32_t vaddr, std::uint32_t size, PagePermission perm);

    [[nodiscard]] MemoryRegionInfo QueryMemory(std::uint32_t vaddr) const;
    [[nodiscard]] bool IsValidVirtualAddress(std::uint32_t vaddr) const;

    // Guest memory operations with strict permission and bounds checking.
    [[nodiscard]] std::optional<std::uint8_t> Read8(std::uint32_t vaddr, MemoryError* err = nullptr) const;
    [[nodiscard]] std::optional<std::uint16_t> Read16(std::uint32_t vaddr, MemoryError* err = nullptr) const;
    [[nodiscard]] std::optional<std::uint32_t> Read32(std::uint32_t vaddr, MemoryError* err = nullptr) const;
    [[nodiscard]] std::optional<std::uint64_t> Read64(std::uint32_t vaddr, MemoryError* err = nullptr) const;
    [[nodiscard]] std::optional<std::uint32_t> ReadCode(std::uint32_t vaddr, MemoryError* err = nullptr) const;

    [[nodiscard]] bool Write8(std::uint32_t vaddr, std::uint8_t value, MemoryError* err = nullptr);
    [[nodiscard]] bool Write16(std::uint32_t vaddr, std::uint16_t value, MemoryError* err = nullptr);
    [[nodiscard]] bool Write32(std::uint32_t vaddr, std::uint32_t value, MemoryError* err = nullptr);
    [[nodiscard]] bool Write64(std::uint32_t vaddr, std::uint64_t value, MemoryError* err = nullptr);

    // Bulk host-side read/write helpers (for DMA, IPC, loader, framebuffer copies).
    [[nodiscard]] bool ReadBlock(std::uint32_t vaddr, std::span<std::uint8_t> dst) const;
    [[nodiscard]] bool WriteBlock(std::uint32_t vaddr, std::span<const std::uint8_t> src);
    // Loader helper bypassing guest Write permission to populate RX/R segments.
    [[nodiscard]] bool WriteLoaderBytes(std::uint32_t vaddr, std::span<const std::uint8_t> src);

    // Physical address translation (Citra VRAM 0x18000000 -> 0x1F000000, FCRAM 0x20000000 -> LinearHeap).
    [[nodiscard]] std::uint8_t* GetPhysicalPointer(std::uint32_t paddr, std::size_t size = 1);
    [[nodiscard]] const std::uint8_t* GetPhysicalPointer(std::uint32_t paddr,
                                                         std::size_t size = 1) const;
    [[nodiscard]] std::optional<std::uint32_t> VirtualToPhysical(std::uint32_t vaddr) const;

    // Direct access to fixed hardware backing regions.
    [[nodiscard]] std::span<std::uint8_t> Vram() {
        return vram_;
    }
    [[nodiscard]] std::span<const std::uint8_t> Vram() const {
        return vram_;
    }
    [[nodiscard]] std::span<std::uint8_t> ConfigMem() {
        return config_mem_;
    }
    [[nodiscard]] std::span<std::uint8_t> SharedPage() {
        return shared_page_;
    }
    [[nodiscard]] std::span<std::uint8_t> TlsArea() {
        return tls_area_;
    }

    // Updates SharedPage monotonic tick counter & 3D slider state (Citra SharedPage::Handler).
    void UpdateSharedPage(std::uint64_t arm11_ticks, float slider_3d);

private:
    struct PageEntry {
        std::uint8_t* ptr = nullptr;
        PagePermission perm = PagePermission::None;
        MemoryState state = MemoryState::Free;
    };

    struct OwnedRegion {
        std::uint32_t base = 0;
        std::uint32_t size = 0;
        std::vector<std::uint8_t> storage;
    };

    void MapSystemPages();
    [[nodiscard]] const PageEntry* LookupPage(std::uint32_t vaddr) const;
    [[nodiscard]] PageEntry* LookupPage(std::uint32_t vaddr);

    template <typename T>
    [[nodiscard]] std::optional<T> ReadScalar(std::uint32_t vaddr, MemoryError* err) const;
    template <typename T>
    [[nodiscard]] bool WriteScalar(std::uint32_t vaddr, T value, MemoryError* err);

    std::vector<PageEntry> page_table_;
    std::vector<std::unique_ptr<OwnedRegion>> owned_regions_;

    std::vector<std::uint8_t> vram_;
    std::array<std::uint8_t, ConfigMemSize> config_mem_{};
    std::array<std::uint8_t, SharedPageSize> shared_page_{};
    std::array<std::uint8_t, PageSize> tls_area_{};
};

} // namespace Emulation::Ctr
