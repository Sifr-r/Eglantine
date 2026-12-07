// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include "emulation/ds/memory.h"
#include "emulation/handheld_common/bios_hle.h"
#include "emulation/handheld_common/endian.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <vector>

namespace Emulation::Ds {

namespace {

constexpr std::uint32_t DefaultChipId = 0x0000'1FC2u;
constexpr std::size_t HeaderMirrorCopyBytes = 0x170u;

inline std::size_t CpuIndex(CpuId cpu) {
    return static_cast<std::size_t>(cpu);
}

inline void ClearMemError(MemoryError* err) {
    if (err != nullptr) {
        *err = {};
    }
}

inline void SetMemError(MemoryError* err, MemoryErrorKind kind, CpuId cpu, AccessKind access,
                        std::uint32_t addr, std::uint32_t width) {
    if (err != nullptr) {
        *err = MemoryError{kind, cpu, access, addr, width};
    }
}

template <typename T>
[[nodiscard]] inline T ReadBuf(const std::uint8_t* data, std::uint32_t offset,
                               std::uint32_t mask) {
    return Emulation::Handheld::ReadLe<T>(data + (offset & mask));
}

template <typename T>
inline void WriteBuf(std::uint8_t* data, std::uint32_t offset, std::uint32_t mask, T value) {
    Emulation::Handheld::WriteLe<T>(data + (offset & mask), value);
}

[[nodiscard]] bool IsInDtcmRange(bool enabled, std::uint32_t base, std::uint32_t size,
                                 std::uint32_t addr) {
    if (!enabled || size == 0u || addr < base) {
        return false;
    }
    const std::uint64_t end = static_cast<std::uint64_t>(base) + static_cast<std::uint64_t>(size);
    return static_cast<std::uint64_t>(addr) < end;
}

[[nodiscard]] bool FitsInWindow(std::uint32_t addr, std::uint32_t size, std::uint32_t win_base,
                                std::uint32_t win_size) {
    const std::uint64_t start = addr;
    const std::uint64_t end = start + static_cast<std::uint64_t>(size);
    const std::uint64_t win_end =
        static_cast<std::uint64_t>(win_base) + static_cast<std::uint64_t>(win_size);
    return size > 0u && start >= win_base && end <= win_end;
}

} // namespace

MemoryBus::MemoryBus() : main_ram_(MainRamSize, 0u) {
    Reset();
}

void MemoryBus::Reset() {
    std::fill(main_ram_.begin(), main_ram_.end(), std::uint8_t{0u});
    shared_wram_.fill(0u);
    arm7_wram_.fill(0u);
    itcm_.fill(0u);
    dtcm_.fill(0u);

    itcm_enabled_ = true;
    itcm_size_ = ItcmSize;
    dtcm_enabled_ = true;
    dtcm_base_ = DefaultDtcmBase;
    dtcm_size_ = DtcmSize;

    wram_cnt_ = 0x03u;
    exmem_cnt_ = 0u;
    postflg_arm9_ = 1u;
    postflg_arm7_ = 1u;
    vcount_ = 0u;
    key_input_ = 0x03FFu;
    ext_key_in_ = 0x007Fu;
    touch_x_ = 0u;
    touch_y_ = 0u;
    touch_pressed_ = false;

    irq_ = {};
    cpu_halted_ = {false, false};
    timers_[0].Reset();
    timers_[1].Reset();
    dmas_[0].Reset();
    dmas_[1].Reset();

    ppu_.Reset();
    ipc_.Reset();
    math_.Reset();
    cartridge_.Reset();
}

void MemoryBus::LoadDirectBoot(const Cartridge& cart) {
    const auto& hdr = cart.Header();

    // Load ARM9 payload into Main RAM, ITCM, or Shared WRAM.
    const auto arm9_payload = cart.Arm9Payload();
    const bool arm9_in_shared =
        FitsInWindow(hdr.arm9.ram_address, hdr.arm9.size, SharedWramBase, SharedWramSize);
    if (!arm9_payload.empty()) {
        if (FitsInWindow(hdr.arm9.ram_address, hdr.arm9.size, MainRamBase, MainRamSize)) {
            const std::uint32_t offset = hdr.arm9.ram_address & MainRamMask;
            std::copy(arm9_payload.begin(), arm9_payload.end(),
                      main_ram_.begin() + static_cast<std::ptrdiff_t>(offset));
        } else if (FitsInWindow(hdr.arm9.ram_address, hdr.arm9.size, 0u, ItcmSize)) {
            std::copy(arm9_payload.begin(), arm9_payload.end(),
                      itcm_.begin() + static_cast<std::ptrdiff_t>(hdr.arm9.ram_address));
        } else if (arm9_in_shared) {
            const std::uint32_t offset = hdr.arm9.ram_address - SharedWramBase;
            std::copy(arm9_payload.begin(), arm9_payload.end(),
                      shared_wram_.begin() + static_cast<std::ptrdiff_t>(offset));
        }
    }

    // Load ARM7 payload into Main RAM, Shared WRAM, or private ARM7 WRAM.
    const auto arm7_payload = cart.Arm7Payload();
    const bool arm7_in_shared =
        FitsInWindow(hdr.arm7.ram_address, hdr.arm7.size, SharedWramBase, SharedWramSize);
    if (!arm7_payload.empty()) {
        if (FitsInWindow(hdr.arm7.ram_address, hdr.arm7.size, MainRamBase, MainRamSize)) {
            const std::uint32_t offset = hdr.arm7.ram_address & MainRamMask;
            std::copy(arm7_payload.begin(), arm7_payload.end(),
                      main_ram_.begin() + static_cast<std::ptrdiff_t>(offset));
        } else if (arm7_in_shared) {
            const std::uint32_t offset = hdr.arm7.ram_address - SharedWramBase;
            std::copy(arm7_payload.begin(), arm7_payload.end(),
                      shared_wram_.begin() + static_cast<std::ptrdiff_t>(offset));
        } else if (FitsInWindow(hdr.arm7.ram_address, hdr.arm7.size, Arm7WramBase, Arm7WramSize)) {
            const std::uint32_t offset = hdr.arm7.ram_address - Arm7WramBase;
            std::copy(arm7_payload.begin(), arm7_payload.end(),
                      arm7_wram_.begin() + static_cast<std::ptrdiff_t>(offset));
        }
    }

    // Configure WRAMCNT if ARM9 direct-boot payload resides in Shared WRAM.
    if (arm9_in_shared) {
        if (!arm7_in_shared) {
            wram_cnt_ = 0x00u; // Full 32 KiB to ARM9
        } else if (hdr.arm9.ram_address >= SharedWramBase + 0x4000u) {
            wram_cnt_ = 0x01u; // Upper 16 KiB to ARM9, lower 16 KiB to ARM7
        } else {
            wram_cnt_ = 0x02u; // Lower 16 KiB to ARM9, upper 16 KiB to ARM7
        }
    }

    // Mirror first min(0x170, rom.size()) bytes of ROM header to 0x023FFE00 (mirrored at 0x027FFE00).
    const auto rom = cart.RomBytes();
    const std::size_t header_copy = std::min(HeaderMirrorCopyBytes, rom.size());
    if (header_copy > 0u) {
        const std::uint32_t dst_offset = HeaderMirrorAddr & MainRamMask;
        std::copy_n(rom.begin(), header_copy,
                    main_ram_.begin() + static_cast<std::ptrdiff_t>(dst_offset));
    }

    // Write direct-boot system info into Main RAM (chip ID, header CRC, user settings defaults).
    WriteBuf<std::uint32_t>(main_ram_.data(), 0x023F'F800u & MainRamMask, MainRamMask, DefaultChipId);
    WriteBuf<std::uint32_t>(main_ram_.data(), 0x023F'F804u & MainRamMask, MainRamMask, DefaultChipId);
    WriteBuf<std::uint16_t>(main_ram_.data(), 0x023F'F808u & MainRamMask, MainRamMask, hdr.header_crc16);
    WriteBuf<std::uint16_t>(main_ram_.data(), 0x023F'F80Au & MainRamMask, MainRamMask, 0u);

    WriteBuf<std::uint32_t>(main_ram_.data(), 0x023F'FC00u & MainRamMask, MainRamMask, DefaultChipId);
    WriteBuf<std::uint32_t>(main_ram_.data(), 0x023F'FC04u & MainRamMask, MainRamMask, DefaultChipId);
    WriteBuf<std::uint16_t>(main_ram_.data(), 0x023F'FC08u & MainRamMask, MainRamMask, hdr.header_crc16);
    WriteBuf<std::uint16_t>(main_ram_.data(), 0x023F'FC10u & MainRamMask, MainRamMask, 0x0001u);

    // Default NDS firmware user settings at 0x023FFC80.
    constexpr std::uint32_t UserSettingsOffset = 0x023F'FC80u & MainRamMask;
    WriteBuf<std::uint16_t>(main_ram_.data(), UserSettingsOffset + 0x00u, MainRamMask, 5u); // Version 5
    main_ram_[UserSettingsOffset + 0x02u] = 0u;                                             // Favorite color
    main_ram_[UserSettingsOffset + 0x03u] = 1u;                                             // Birth month
    main_ram_[UserSettingsOffset + 0x04u] = 1u;                                             // Birth day

    static constexpr char DefaultNick[] = "Eglantine";
    constexpr std::uint16_t NickLen = 9u;
    for (std::uint16_t i = 0u; i < NickLen; ++i) {
        WriteBuf<std::uint16_t>(main_ram_.data(),
                                UserSettingsOffset + 0x06u + static_cast<std::uint32_t>(i) * 2u,
                                MainRamMask, static_cast<std::uint16_t>(DefaultNick[i]));
    }
    WriteBuf<std::uint16_t>(main_ram_.data(), UserSettingsOffset + 0x1Au, MainRamMask, NickLen);

    // Touchscreen 1:1 calibration defaults.
    WriteBuf<std::uint16_t>(main_ram_.data(), UserSettingsOffset + 0x58u, MainRamMask, 0x0000u);
    WriteBuf<std::uint16_t>(main_ram_.data(), UserSettingsOffset + 0x5Au, MainRamMask, 0x0000u);
    main_ram_[UserSettingsOffset + 0x5Cu] = 0u;
    main_ram_[UserSettingsOffset + 0x5Du] = 0u;
    WriteBuf<std::uint16_t>(main_ram_.data(), UserSettingsOffset + 0x5Eu, MainRamMask, 0x0FF0u);
    WriteBuf<std::uint16_t>(main_ram_.data(), UserSettingsOffset + 0x60u, MainRamMask, 0x0BF0u);
    main_ram_[UserSettingsOffset + 0x62u] = 255u;
    main_ram_[UserSettingsOffset + 0x63u] = 191u;
    WriteBuf<std::uint16_t>(main_ram_.data(), UserSettingsOffset + 0x64u, MainRamMask, 0x0001u); // English

    const std::uint16_t settings_crc = ComputeNdsCrc16(
        std::span<const std::uint8_t>(main_ram_).subspan(UserSettingsOffset, 0x70u));
    WriteBuf<std::uint16_t>(main_ram_.data(), UserSettingsOffset + 0x72u, MainRamMask, settings_crc);
}

void MemoryBus::SetItcmConfig(bool enabled, std::uint32_t size) {
    itcm_enabled_ = enabled;
    itcm_size_ = size;
}

void MemoryBus::SetDtcmConfig(bool enabled, std::uint32_t base, std::uint32_t size) {
    dtcm_enabled_ = enabled;
    dtcm_base_ = base;
    dtcm_size_ = size;
}

MemoryBus::Region MemoryBus::ClassifyRegion(CpuId cpu, std::uint32_t addr,
                                              bool allow_data_only) const {
    switch (cpu) {
    case CpuId::Arm9:
        if (itcm_enabled_ && addr < itcm_size_) {
            return Region::Itcm;
        }
        if (allow_data_only && IsInDtcmRange(dtcm_enabled_, dtcm_base_, dtcm_size_, addr)) {
            return Region::Dtcm;
        }
        if (addr >= 0x0200'0000u && addr <= 0x02FF'FFFFu) {
            return Region::MainRam;
        }
        if (addr >= 0x0300'0000u && addr <= 0x03FF'FFFFu) {
            return Region::SharedWram;
        }
        if (allow_data_only && addr >= 0x0400'0000u && addr <= 0x04FF'FFFFu) {
            return Region::Io;
        }
        if (allow_data_only && addr >= 0x0500'0000u && addr <= 0x0500'07FFu) {
            return Region::Palette;
        }
        if (addr >= 0x0600'0000u && addr <= 0x06FF'FFFFu) {
            return Region::Vram;
        }
        if (allow_data_only && addr >= 0x0700'0000u && addr <= 0x0700'07FFu) {
            return Region::Oam;
        }
        return Region::Unmapped;

    case CpuId::Arm7:
        if (addr >= 0x0200'0000u && addr <= 0x02FF'FFFFu) {
            return Region::MainRam;
        }
        if (addr >= 0x0300'0000u && addr <= 0x037F'FFFFu) {
            return Region::SharedWram;
        }
        if (addr >= 0x0380'0000u && addr <= 0x03FF'FFFFu) {
            return Region::Arm7Wram;
        }
        if (allow_data_only && addr >= 0x0400'0000u && addr <= 0x04FF'FFFFu) {
            return Region::Io;
        }
        if (addr >= 0x0600'0000u && addr <= 0x06FF'FFFFu) {
            return Region::Vram;
        }
        return Region::Unmapped;
    }
    return Region::Unmapped;
}

template <typename T>
T MemoryBus::ReadImpl(CpuId cpu, std::uint32_t addr, MemoryError* err, AccessKind access) const {
    ClearMemError(err);
    const std::uint32_t aligned = addr & ~static_cast<std::uint32_t>(sizeof(T) - 1u);
    const bool allow_data_only = (access != AccessKind::Fetch);

    switch (ClassifyRegion(cpu, aligned, allow_data_only)) {
    case Region::Itcm:
        return ReadBuf<T>(itcm_.data(), aligned, ItcmSize - 1u);
    case Region::Dtcm:
        return ReadBuf<T>(dtcm_.data(), aligned - dtcm_base_, DtcmSize - 1u);
    case Region::MainRam:
        return ReadBuf<T>(main_ram_.data(), aligned, MainRamMask);
    case Region::SharedWram: {
        T result = 0;
        for (std::uint32_t i = 0u; i < sizeof(T); ++i) {
            result = static_cast<T>(
                result | (static_cast<T>(ReadSharedWram(cpu, aligned + i)) << (i * 8u)));
        }
        return result;
    }
    case Region::Arm7Wram:
        return ReadBuf<T>(arm7_wram_.data(), aligned, Arm7WramMask);
    case Region::Io:
        if constexpr (sizeof(T) == 1) {
            return ReadIo8(cpu, aligned);
        } else if constexpr (sizeof(T) == 2) {
            return ReadIo16(cpu, aligned);
        } else {
            return ReadIo32(cpu, aligned);
        }
    case Region::Palette:
        if constexpr (sizeof(T) == 1) {
            return ppu_.ReadPalette8(aligned & 0x7FFu);
        } else if constexpr (sizeof(T) == 2) {
            return ppu_.ReadPalette16(aligned & 0x7FFu);
        } else {
            const std::uint32_t lo = ppu_.ReadPalette16(aligned & 0x7FFu);
            const std::uint32_t hi = ppu_.ReadPalette16((aligned + 2u) & 0x7FFu);
            return lo | (hi << 16u);
        }
    case Region::Vram:
        if (cpu == CpuId::Arm7) {
            T result = 0;
            for (std::uint32_t i = 0u; i < sizeof(T); ++i) {
                result = static_cast<T>(
                    result | (static_cast<T>(ppu_.ReadArm7Vram8(aligned + i)) << (i * 8u)));
            }
            return result;
        }
        if constexpr (sizeof(T) == 1) {
            return ppu_.ReadVram8(aligned);
        } else if constexpr (sizeof(T) == 2) {
            return ppu_.ReadVram16(aligned);
        } else {
            return ppu_.ReadVram32(aligned);
        }
    case Region::Oam:
        if constexpr (sizeof(T) == 1) {
            return ppu_.ReadOam8(aligned & 0x7FFu);
        } else if constexpr (sizeof(T) == 2) {
            return ppu_.ReadOam16(aligned & 0x7FFu);
        } else {
            const std::uint32_t lo = ppu_.ReadOam16(aligned & 0x7FFu);
            const std::uint32_t hi = ppu_.ReadOam16((aligned + 2u) & 0x7FFu);
            return lo | (hi << 16u);
        }
    case Region::Unmapped:
        SetMemError(err, MemoryErrorKind::Unmapped, cpu, access, addr,
                    static_cast<std::uint32_t>(sizeof(T)));
        return 0;
    }
    SetMemError(err, MemoryErrorKind::Unmapped, cpu, access, addr,
                static_cast<std::uint32_t>(sizeof(T)));
    return 0;
}

template <typename T>
void MemoryBus::WriteImpl(CpuId cpu, std::uint32_t addr, T value, MemoryError* err) {
    ClearMemError(err);
    const std::uint32_t aligned = addr & ~static_cast<std::uint32_t>(sizeof(T) - 1u);

    switch (ClassifyRegion(cpu, aligned, true)) {
    case Region::Itcm:
        WriteBuf<T>(itcm_.data(), aligned, ItcmSize - 1u, value);
        return;
    case Region::Dtcm:
        WriteBuf<T>(dtcm_.data(), aligned - dtcm_base_, DtcmSize - 1u, value);
        return;
    case Region::MainRam:
        WriteBuf<T>(main_ram_.data(), aligned, MainRamMask, value);
        return;
    case Region::SharedWram:
        for (std::uint32_t i = 0u; i < sizeof(T); ++i) {
            WriteSharedWram(cpu, aligned + i,
                            static_cast<std::uint8_t>((value >> (i * 8u)) & 0xFFu));
        }
        return;
    case Region::Arm7Wram:
        WriteBuf<T>(arm7_wram_.data(), aligned, Arm7WramMask, value);
        return;
    case Region::Io:
        if constexpr (sizeof(T) == 1) {
            WriteIo8(cpu, aligned, value);
        } else if constexpr (sizeof(T) == 2) {
            WriteIo16(cpu, aligned, value);
        } else {
            WriteIo32(cpu, aligned, value);
        }
        return;
    case Region::Palette:
        if constexpr (sizeof(T) == 1) {
            ppu_.WritePalette8(aligned & 0x7FFu, value);
        } else if constexpr (sizeof(T) == 2) {
            ppu_.WritePalette16(aligned & 0x7FFu, value);
        } else {
            ppu_.WritePalette16(aligned & 0x7FFu, static_cast<std::uint16_t>(value & 0xFFFFu));
            ppu_.WritePalette16((aligned + 2u) & 0x7FFu,
                                static_cast<std::uint16_t>((value >> 16u) & 0xFFFFu));
        }
        return;
    case Region::Vram:
        if (cpu == CpuId::Arm7) {
            for (std::uint32_t i = 0u; i < sizeof(T); ++i) {
                ppu_.WriteArm7Vram8(aligned + i,
                                    static_cast<std::uint8_t>((value >> (i * 8u)) & 0xFFu));
            }
            return;
        }
        if constexpr (sizeof(T) == 1) {
            ppu_.WriteVram8(aligned, value);
        } else if constexpr (sizeof(T) == 2) {
            ppu_.WriteVram16(aligned, value);
        } else {
            ppu_.WriteVram32(aligned, value);
        }
        return;
    case Region::Oam:
        if constexpr (sizeof(T) == 1) {
            // NDS OAM ignores 8-bit writes.
        } else if constexpr (sizeof(T) == 2) {
            ppu_.WriteOam16(aligned & 0x7FFu, value);
        } else {
            ppu_.WriteOam32(aligned & 0x7FFu, value);
        }
        return;
    case Region::Unmapped:
        SetMemError(err, MemoryErrorKind::Unmapped, cpu, AccessKind::Write, addr,
                    static_cast<std::uint32_t>(sizeof(T)));
        return;
    }
    SetMemError(err, MemoryErrorKind::Unmapped, cpu, AccessKind::Write, addr,
                static_cast<std::uint32_t>(sizeof(T)));
}

bool MemoryBus::IsAddressMapped(CpuId cpu, std::uint32_t addr) const {
    return ClassifyRegion(cpu, addr, true) != Region::Unmapped;
}

std::uint8_t MemoryBus::Read8(CpuId cpu, std::uint32_t addr, MemoryError* err) const {
    return ReadImpl<std::uint8_t>(cpu, addr, err);
}

std::uint16_t MemoryBus::Read16(CpuId cpu, std::uint32_t addr, MemoryError* err) const {
    return ReadImpl<std::uint16_t>(cpu, addr, err);
}

std::uint32_t MemoryBus::Read32(CpuId cpu, std::uint32_t addr, MemoryError* err) const {
    return ReadImpl<std::uint32_t>(cpu, addr, err);
}

std::optional<std::uint32_t> MemoryBus::ReadCode(CpuId cpu, std::uint32_t addr,
                                                 MemoryError* err) const {
    ClearMemError(err);
    if ((addr & 3u) != 0u) {
        SetMemError(err, MemoryErrorKind::Misaligned, cpu, AccessKind::Fetch, addr, 4u);
        return std::nullopt;
    }
    MemoryError local_err{};
    const std::uint32_t value = ReadImpl<std::uint32_t>(cpu, addr, &local_err, AccessKind::Fetch);
    if (local_err.kind != MemoryErrorKind::None) {
        if (err != nullptr) {
            *err = local_err;
        }
        return std::nullopt;
    }
    return value;
}

void MemoryBus::Write8(CpuId cpu, std::uint32_t addr, std::uint8_t value, MemoryError* err) {
    WriteImpl<std::uint8_t>(cpu, addr, value, err);
}

void MemoryBus::Write16(CpuId cpu, std::uint32_t addr, std::uint16_t value, MemoryError* err) {
    WriteImpl<std::uint16_t>(cpu, addr, value, err);
}

void MemoryBus::Write32(CpuId cpu, std::uint32_t addr, std::uint32_t value, MemoryError* err) {
    WriteImpl<std::uint32_t>(cpu, addr, value, err);
}

void MemoryBus::RequestIrq(CpuId cpu, std::uint32_t irq_mask) {
    if (irq_mask == 0u) {
        return;
    }
    const std::size_t idx = CpuIndex(cpu);
    irq_[idx].irq_flags |= irq_mask;
    if ((irq_[idx].ie & irq_[idx].irq_flags) != 0u) {
        cpu_halted_[idx] = false;
    }
}

bool MemoryBus::HasPendingIrq(CpuId cpu) const {
    const std::size_t idx = CpuIndex(cpu);
    return (irq_[idx].ime & 1u) != 0u && (irq_[idx].ie & irq_[idx].irq_flags) != 0u;
}

void MemoryBus::SetInput(const InputState& input) {
    key_input_ = static_cast<std::uint16_t>((~input.buttons) & 0x03FFu);

    std::uint16_t ext = 0x007Fu;
    if ((input.buttons & KeyX) != 0u) {
        ext &= static_cast<std::uint16_t>(~(1u << 0u));
    }
    if ((input.buttons & KeyY) != 0u) {
        ext &= static_cast<std::uint16_t>(~(1u << 1u));
    }
    if (input.touch_pressed) {
        ext &= static_cast<std::uint16_t>(~(1u << 6u));
    }
    if ((input.buttons & KeyLidClosed) != 0u) {
        ext |= static_cast<std::uint16_t>(1u << 7u);
    }
    ext_key_in_ = ext;

    touch_x_ = (input.touch_x < ScreenWidth) ? input.touch_x
                                             : static_cast<std::uint16_t>(ScreenWidth - 1u);
    touch_y_ = (input.touch_y < ScreenHeight) ? input.touch_y
                                              : static_cast<std::uint16_t>(ScreenHeight - 1u);
    touch_pressed_ = input.touch_pressed;
}

void MemoryBus::OnScanlineStart(std::uint16_t vcount) {
    vcount_ = vcount;
    const bool in_vblank =
        vcount >= VisibleScanlines && vcount < static_cast<std::uint16_t>(ScanlinesPerFrame - 1u);
    const bool entering_vblank = (vcount == VisibleScanlines);

    for (const CpuId cpu : {CpuId::Arm9, CpuId::Arm7}) {
        const std::size_t idx = CpuIndex(cpu);
        auto& st = irq_[idx];

        const std::uint16_t lyc = static_cast<std::uint16_t>(
            ((st.dispstat >> 8u) & 0xFFu) | ((st.dispstat & 0x0080u) << 1u));

        // Clear VBlank (bit 0), HBlank (bit 1), VCount match (bit 2).
        st.dispstat = static_cast<std::uint16_t>(st.dispstat & ~0x0007u);
        if (in_vblank) {
            st.dispstat = static_cast<std::uint16_t>(st.dispstat | (1u << 0u));
        }
        if (vcount == lyc) {
            st.dispstat = static_cast<std::uint16_t>(st.dispstat | (1u << 2u));
            if ((st.dispstat & (1u << 5u)) != 0u) {
                RequestIrq(cpu, IrqVCount);
            }
        }
        if (entering_vblank) {
            if ((st.dispstat & (1u << 3u)) != 0u) {
                RequestIrq(cpu, IrqVBlank);
            }
            const std::uint32_t dma_irq = dmas_[idx].Trigger(
                DmaController::TimingMode::VBlank, cpu == CpuId::Arm9, MakeDmaCallbacks(cpu));
            if (dma_irq != 0u) {
                RequestIrq(cpu, dma_irq);
            }
        }
    }
}

void MemoryBus::OnHBlankStart(std::uint16_t vcount) {
    vcount_ = vcount;
    const bool visible_line = vcount < VisibleScanlines;

    for (const CpuId cpu : {CpuId::Arm9, CpuId::Arm7}) {
        const std::size_t idx = CpuIndex(cpu);
        auto& st = irq_[idx];

        st.dispstat = static_cast<std::uint16_t>(st.dispstat | (1u << 1u));
        if ((st.dispstat & (1u << 4u)) != 0u) {
            RequestIrq(cpu, IrqHBlank);
        }
        if (visible_line) {
            const std::uint32_t dma_irq = dmas_[idx].Trigger(
                DmaController::TimingMode::HBlank, cpu == CpuId::Arm9, MakeDmaCallbacks(cpu));
            if (dma_irq != 0u) {
                RequestIrq(cpu, dma_irq);
            }
        }
    }
}

void MemoryBus::TickTimers(std::uint32_t arm7_cycles) {
    const std::uint32_t arm9_irq = timers_[0].Tick(arm7_cycles);
    if (arm9_irq != 0u) {
        RequestIrq(CpuId::Arm9, arm9_irq);
    }
    const std::uint32_t arm7_irq = timers_[1].Tick(arm7_cycles);
    if (arm7_irq != 0u) {
        RequestIrq(CpuId::Arm7, arm7_irq);
    }
}

void MemoryBus::HandleSwi(CpuId cpu, std::uint8_t swi, std::array<std::uint32_t, 16>& regs) {
    const std::size_t idx = CpuIndex(cpu);

    switch (swi) {
    case 0x03u: // WaitByLoop
        break;

    case 0x04u: { // IntrWait(r0 = discard_old, r1 = irq_mask)
        const bool discard_old = (regs[0] != 0u);
        const std::uint32_t wait_mask = regs[1];
        irq_[idx].ime = 1u;
        if (!discard_old && (irq_[idx].irq_flags & wait_mask) != 0u) {
            irq_[idx].irq_flags &= ~wait_mask;
        } else {
            if (discard_old) {
                irq_[idx].irq_flags &= ~wait_mask;
            }
            cpu_halted_[idx] = true;
        }
        break;
    }

    case 0x05u: // VBlankIntrWait
        irq_[idx].ime = 1u;
        if ((irq_[idx].irq_flags & IrqVBlank) != 0u) {
            irq_[idx].irq_flags &= ~IrqVBlank;
        } else {
            cpu_halted_[idx] = true;
        }
        break;

    case 0x06u: // Halt
        if ((irq_[idx].ie & irq_[idx].irq_flags) == 0u) {
            cpu_halted_[idx] = true;
        }
        break;

    case 0x09u: // Div (signed 32-bit r0 / r1 -> r0=quot, r1=rem, r3=abs(quot))
        Emulation::Handheld::SignedDiv(static_cast<std::int32_t>(regs[0]),
                                       static_cast<std::int32_t>(regs[1]), regs[0], regs[1],
                                       regs[3], true);
        break;

    case 0x0Bu: // CpuSet(r0=src, r1=dst, r2=cnt)
        Emulation::Handheld::CpuSet(
            regs[0], regs[1], regs[2],
            [this, cpu](std::uint32_t a) { return Read16(cpu, a); },
            [this, cpu](std::uint32_t a) { return Read32(cpu, a); },
            [this, cpu](std::uint32_t a, std::uint16_t v) { Write16(cpu, a, v); },
            [this, cpu](std::uint32_t a, std::uint32_t v) { Write32(cpu, a, v); });
        break;

    case 0x0Cu: // CpuFastSet(r0=src, r1=dst, r2=cnt)
        Emulation::Handheld::CpuFastSet(
            regs[0], regs[1], regs[2],
            [this, cpu](std::uint32_t a) { return Read32(cpu, a); },
            [this, cpu](std::uint32_t a, std::uint32_t v) { Write32(cpu, a, v); });
        break;

    case 0x0Du: // Sqrt(r0) -> r0
        regs[0] = Isqrt64(regs[0]);
        break;

    case 0x0Eu: { // GetCRC16(r0=init_crc, r1=src, r2=byte_len) -> r0
        std::uint16_t crc = static_cast<std::uint16_t>(regs[0] & 0xFFFFu);
        const std::uint32_t src = regs[1];
        const std::uint32_t len = std::min(regs[2], MainRamSize);
        for (std::uint32_t i = 0u; i < len; ++i) {
            crc = UpdateNdsCrc16(crc, Read8(cpu, src + i));
        }
        regs[0] = crc;
        break;
    }

    case 0x11u: // LZ77UnCompWram
    case 0x12u: // LZ77UnCompVram
        Emulation::Handheld::Lz77Decompress(
            regs[0], regs[1], swi == 0x12u, MainRamSize, true,
            [this, cpu](std::uint32_t a) { return Read8(cpu, a); },
            [this, cpu](std::uint32_t a) { return Read32(cpu, a); },
            [this, cpu](std::uint32_t a, std::uint8_t v) { Write8(cpu, a, v); },
            [this, cpu](std::uint32_t a, std::uint16_t v) { Write16(cpu, a, v); });
        break;

    default:
        break;
    }
}

void MemoryBus::ApplyIpcIrqs(const IpcIrqEvents& events) {
    if (events.arm9_sync_irq) {
        RequestIrq(CpuId::Arm9, IrqIpcSync);
    }
    if (events.arm7_sync_irq) {
        RequestIrq(CpuId::Arm7, IrqIpcSync);
    }
    if (events.arm9_send_empty_irq) {
        RequestIrq(CpuId::Arm9, IrqIpcSendEmpty);
    }
    if (events.arm7_send_empty_irq) {
        RequestIrq(CpuId::Arm7, IrqIpcSendEmpty);
    }
    if (events.arm9_recv_not_empty_irq) {
        RequestIrq(CpuId::Arm9, IrqIpcRecvNotEmpty);
    }
    if (events.arm7_recv_not_empty_irq) {
        RequestIrq(CpuId::Arm7, IrqIpcRecvNotEmpty);
    }
}

DmaController::BusCallbacks MemoryBus::MakeDmaCallbacks(CpuId cpu) {
    return DmaController::BusCallbacks{
        .read16 = [this, cpu](std::uint32_t addr) { return Read16(cpu, addr); },
        .read32 = [this, cpu](std::uint32_t addr) { return Read32(cpu, addr); },
        .write16 = [this, cpu](std::uint32_t addr, std::uint16_t value) {
            Write16(cpu, addr, value);
        },
        .write32 = [this, cpu](std::uint32_t addr, std::uint32_t value) {
            Write32(cpu, addr, value);
        },
    };
}

std::uint32_t MemoryBus::ReadIo32(CpuId cpu, std::uint32_t addr) const {
    const std::uint32_t aligned = addr & ~3u;
    const std::size_t idx = CpuIndex(cpu);

    if (aligned == 0x0400'0004u) {
        return static_cast<std::uint32_t>(irq_[idx].dispstat) |
               (static_cast<std::uint32_t>(vcount_) << 16u);
    }

    if (cpu == CpuId::Arm9) {
        if (aligned <= 0x0400'006Fu) {
            return ppu_.ReadEngineReg32(0u, aligned - 0x0400'0000u);
        }
        if (aligned >= 0x0400'1000u && aligned <= 0x0400'106Fu) {
            return ppu_.ReadEngineReg32(1u, aligned - 0x0400'1000u);
        }
    }

    // DMA 0..3 registers (0x040000B0..0x040000DF).
    if (aligned >= 0x0400'00B0u && aligned <= 0x0400'00DFu) {
        const std::uint32_t offset = aligned - 0x0400'00B0u;
        const std::size_t ch = offset / 12u;
        const std::uint32_t reg = offset % 12u;
        if (reg == 0u) {
            return dmas_[idx].ReadSource(ch);
        }
        if (reg == 4u) {
            return dmas_[idx].ReadDest(ch);
        }
        return dmas_[idx].ReadControl(ch);
    }

    // ARM9 DMAFILL 0..3 (0x040000E0..0x040000EF).
    if (cpu == CpuId::Arm9 && aligned >= 0x0400'00E0u && aligned <= 0x0400'00EFu) {
        const std::size_t ch = (aligned - 0x0400'00E0u) / 4u;
        return dmas_[idx].ReadFill(ch);
    }

    // Timers 0..3 (0x04000100..0x0400010F).
    if (aligned >= 0x0400'0100u && aligned <= 0x0400'010Fu) {
        const std::size_t ch = (aligned - 0x0400'0100u) / 4u;
        return static_cast<std::uint32_t>(timers_[idx].ReadCounter(ch)) |
               (static_cast<std::uint32_t>(timers_[idx].ReadControl(ch)) << 16u);
    }

    // Gamecard command bytes (0x040001A8..0x040001AF) & VRAMCNT/WRAMCNT (0x04000240..0x0400024B).
    if ((aligned >= 0x0400'01A8u && aligned <= 0x0400'01AFu) ||
        (aligned >= 0x0400'0240u && aligned <= 0x0400'024Bu)) {
        return static_cast<std::uint32_t>(ReadIo8(cpu, aligned)) |
               (static_cast<std::uint32_t>(ReadIo8(cpu, aligned + 1u)) << 8u) |
               (static_cast<std::uint32_t>(ReadIo8(cpu, aligned + 2u)) << 16u) |
               (static_cast<std::uint32_t>(ReadIo8(cpu, aligned + 3u)) << 24u);
    }

    switch (aligned) {
    case 0x0400'0130u:
        return key_input_;
    case 0x0400'0134u:
        return (cpu == CpuId::Arm7) ? (static_cast<std::uint32_t>(ext_key_in_) << 16u) : 0u;
    case 0x0400'0180u:
        return ipc_.ReadSync(cpu);
    case 0x0400'0184u:
        return ipc_.ReadFifoCnt(cpu);
    case 0x0400'01A0u:
        return static_cast<std::uint32_t>(cartridge_.ReadAuxSpiCnt()) |
               (static_cast<std::uint32_t>(cartridge_.ReadAuxSpiData()) << 16u);
    case 0x0400'01A4u:
        return cartridge_.ReadRomCtrl();
    case 0x0400'0204u:
        return exmem_cnt_;
    case 0x0400'0208u:
        return irq_[idx].ime & 1u;
    case 0x0400'0210u:
        return irq_[idx].ie;
    case 0x0400'0214u:
        return irq_[idx].irq_flags;
    case 0x0400'0280u:
        return (cpu == CpuId::Arm9) ? math_.ReadDivCnt() : 0u;
    case 0x0400'0290u:
        return (cpu == CpuId::Arm9) ? static_cast<std::uint32_t>(math_.ReadDivNumer() & 0xFFFF'FFFFu)
                                    : 0u;
    case 0x0400'0294u:
        return (cpu == CpuId::Arm9) ? static_cast<std::uint32_t>(math_.ReadDivNumer() >> 32u) : 0u;
    case 0x0400'0298u:
        return (cpu == CpuId::Arm9) ? static_cast<std::uint32_t>(math_.ReadDivDenom() & 0xFFFF'FFFFu)
                                    : 0u;
    case 0x0400'029Cu:
        return (cpu == CpuId::Arm9) ? static_cast<std::uint32_t>(math_.ReadDivDenom() >> 32u) : 0u;
    case 0x0400'02A0u:
        return (cpu == CpuId::Arm9)
                   ? static_cast<std::uint32_t>(math_.ReadDivResult() & 0xFFFF'FFFFu)
                   : 0u;
    case 0x0400'02A4u:
        return (cpu == CpuId::Arm9) ? static_cast<std::uint32_t>(math_.ReadDivResult() >> 32u) : 0u;
    case 0x0400'02A8u:
        return (cpu == CpuId::Arm9) ? static_cast<std::uint32_t>(math_.ReadDivRem() & 0xFFFF'FFFFu)
                                    : 0u;
    case 0x0400'02ACu:
        return (cpu == CpuId::Arm9) ? static_cast<std::uint32_t>(math_.ReadDivRem() >> 32u) : 0u;
    case 0x0400'02B0u:
        return (cpu == CpuId::Arm9) ? math_.ReadSqrtCnt() : 0u;
    case 0x0400'02B4u:
        return (cpu == CpuId::Arm9) ? math_.ReadSqrtResult() : 0u;
    case 0x0400'02B8u:
        return (cpu == CpuId::Arm9) ? static_cast<std::uint32_t>(math_.ReadSqrtParam() & 0xFFFF'FFFFu)
                                    : 0u;
    case 0x0400'02BCu:
        return (cpu == CpuId::Arm9) ? static_cast<std::uint32_t>(math_.ReadSqrtParam() >> 32u) : 0u;
    case 0x0400'0300u:
        return (cpu == CpuId::Arm9) ? postflg_arm9_ : postflg_arm7_;
    case 0x0400'0304u:
        return (cpu == CpuId::Arm9) ? ppu_.GetPowCnt1() : 0u;
    case 0x0410'0000u: {
        auto* self = const_cast<MemoryBus*>(this);
        IpcIrqEvents events{};
        const std::uint32_t word = self->ipc_.ReadFifoRecv(cpu, events);
        self->ApplyIpcIrqs(events);
        return word;
    }
    case 0x0410'0010u: {
        auto* self = const_cast<MemoryBus*>(this);
        bool trigger_irq = false;
        const std::uint32_t word = self->cartridge_.ReadDataWord(trigger_irq);
        if (trigger_irq) {
            self->RequestIrq(cpu, IrqGameCardData);
        }
        return word;
    }
    default:
        return 0u;
    }
}

std::uint16_t MemoryBus::ReadIo16(CpuId cpu, std::uint32_t addr) const {
    const std::uint32_t aligned = addr & ~1u;
    const std::size_t idx = CpuIndex(cpu);

    if (aligned == 0x0400'0004u) {
        return irq_[idx].dispstat;
    }
    if (aligned == 0x0400'0006u) {
        return vcount_;
    }

    if (aligned >= 0x0400'0100u && aligned <= 0x0400'010Fu) {
        const std::size_t ch = (aligned - 0x0400'0100u) / 4u;
        return ((aligned & 2u) == 0u) ? timers_[idx].ReadCounter(ch) : timers_[idx].ReadControl(ch);
    }

    if (aligned == 0x0400'0130u) {
        return key_input_;
    }
    if (aligned == 0x0400'0136u) {
        return (cpu == CpuId::Arm7) ? ext_key_in_ : 0u;
    }
    if (aligned == 0x0400'0180u) {
        return ipc_.ReadSync(cpu);
    }
    if (aligned == 0x0400'0184u) {
        return ipc_.ReadFifoCnt(cpu);
    }
    if (aligned == 0x0400'01A0u) {
        return cartridge_.ReadAuxSpiCnt();
    }
    if (aligned == 0x0400'01A2u) {
        return cartridge_.ReadAuxSpiData();
    }
    if (aligned == 0x0400'0204u) {
        return exmem_cnt_;
    }
    if (aligned == 0x0400'0280u) {
        return (cpu == CpuId::Arm9) ? math_.ReadDivCnt() : 0u;
    }
    if (aligned == 0x0400'02B0u) {
        return (cpu == CpuId::Arm9) ? math_.ReadSqrtCnt() : 0u;
    }
    if (aligned == 0x0400'0304u) {
        return (cpu == CpuId::Arm9) ? ppu_.GetPowCnt1() : 0u;
    }

    if ((aligned >= 0x0400'01A8u && aligned <= 0x0400'01AFu) ||
        (aligned >= 0x0400'0240u && aligned <= 0x0400'024Bu) || aligned == 0x0400'0300u) {
        return static_cast<std::uint16_t>(
            static_cast<std::uint16_t>(ReadIo8(cpu, aligned)) |
            (static_cast<std::uint16_t>(ReadIo8(cpu, aligned + 1u)) << 8u));
    }

    const std::uint32_t word = ReadIo32(cpu, aligned & ~3u);
    const std::uint32_t shift = (aligned & 2u) * 8u;
    return static_cast<std::uint16_t>((word >> shift) & 0xFFFFu);
}

std::uint8_t MemoryBus::ReadIo8(CpuId cpu, std::uint32_t addr) const {
    if (addr >= 0x0400'01A8u && addr <= 0x0400'01AFu) {
        return cartridge_.ReadCommand(addr - 0x0400'01A8u);
    }
    if (addr >= 0x0400'0240u && addr <= 0x0400'024Bu) {
        if (addr == 0x0400'0247u) {
            return static_cast<std::uint8_t>(wram_cnt_ & 0x03u);
        }
        if (addr >= 0x0400'024Au) {
            return 0u;
        }
        if (cpu == CpuId::Arm9) {
            const std::size_t bank =
                (addr < 0x0400'0247u) ? (addr - 0x0400'0240u) : (addr - 0x0400'0241u);
            return ppu_.ReadVramCnt(bank);
        }
        return 0u;
    }
    if (addr == 0x0400'0300u) {
        return (cpu == CpuId::Arm9) ? postflg_arm9_ : postflg_arm7_;
    }
    if (addr == 0x0400'0301u) {
        return 0u;
    }

    const std::uint16_t half = ReadIo16(cpu, addr & ~1u);
    const std::uint32_t shift = (addr & 1u) * 8u;
    return static_cast<std::uint8_t>((half >> shift) & 0xFFu);
}

void MemoryBus::WriteIo32(CpuId cpu, std::uint32_t addr, std::uint32_t value) {
    const std::uint32_t aligned = addr & ~3u;
    const std::size_t idx = CpuIndex(cpu);

    if (aligned == 0x0400'0004u) {
        WriteIo16(cpu, 0x0400'0004u, static_cast<std::uint16_t>(value & 0xFFFFu));
        return;
    }

    if (cpu == CpuId::Arm9) {
        if (aligned <= 0x0400'006Fu) {
            ppu_.WriteEngineReg32(0u, aligned - 0x0400'0000u, value);
            return;
        }
        if (aligned >= 0x0400'1000u && aligned <= 0x0400'106Fu) {
            ppu_.WriteEngineReg32(1u, aligned - 0x0400'1000u, value);
            return;
        }
    }

    // DMA 0..3 registers (0x040000B0..0x040000DF).
    if (aligned >= 0x0400'00B0u && aligned <= 0x0400'00DFu) {
        const std::uint32_t offset = aligned - 0x0400'00B0u;
        const std::size_t ch = offset / 12u;
        const std::uint32_t reg = offset % 12u;
        if (reg == 0u) {
            dmas_[idx].WriteSource(ch, value);
        } else if (reg == 4u) {
            dmas_[idx].WriteDest(ch, value);
        } else {
            const std::uint32_t dma_irq =
                dmas_[idx].WriteControl(ch, value, cpu == CpuId::Arm9, MakeDmaCallbacks(cpu));
            if (dma_irq != 0u) {
                RequestIrq(cpu, dma_irq);
            }
        }
        return;
    }

    // ARM9 DMAFILL 0..3 (0x040000E0..0x040000EF).
    if (cpu == CpuId::Arm9 && aligned >= 0x0400'00E0u && aligned <= 0x0400'00EFu) {
        const std::size_t ch = (aligned - 0x0400'00E0u) / 4u;
        dmas_[idx].WriteFill(ch, value);
        return;
    }

    // Timers 0..3 (0x04000100..0x0400010F).
    if (aligned >= 0x0400'0100u && aligned <= 0x0400'010Fu) {
        const std::size_t ch = (aligned - 0x0400'0100u) / 4u;
        timers_[idx].WriteReload(ch, static_cast<std::uint16_t>(value & 0xFFFFu));
        timers_[idx].WriteControl(ch, static_cast<std::uint16_t>((value >> 16u) & 0xFFFFu));
        return;
    }

    // Gamecard command bytes & VRAMCNT/WRAMCNT.
    if ((aligned >= 0x0400'01A8u && aligned <= 0x0400'01AFu) ||
        (aligned >= 0x0400'0240u && aligned <= 0x0400'024Bu)) {
        WriteIo8(cpu, aligned, static_cast<std::uint8_t>(value & 0xFFu));
        WriteIo8(cpu, aligned + 1u, static_cast<std::uint8_t>((value >> 8u) & 0xFFu));
        WriteIo8(cpu, aligned + 2u, static_cast<std::uint8_t>((value >> 16u) & 0xFFu));
        WriteIo8(cpu, aligned + 3u, static_cast<std::uint8_t>((value >> 24u) & 0xFFu));
        return;
    }

    switch (aligned) {
    case 0x0400'0180u:
        ApplyIpcIrqs(ipc_.WriteSync(cpu, static_cast<std::uint16_t>(value & 0xFFFFu)));
        break;
    case 0x0400'0184u:
        ApplyIpcIrqs(ipc_.WriteFifoCnt(cpu, static_cast<std::uint16_t>(value & 0xFFFFu)));
        break;
    case 0x0400'0188u:
        ApplyIpcIrqs(ipc_.WriteFifoSend(cpu, value));
        break;
    case 0x0400'01A0u:
        cartridge_.WriteAuxSpiCnt(static_cast<std::uint16_t>(value & 0xFFFFu));
        cartridge_.WriteAuxSpiData(static_cast<std::uint8_t>((value >> 16u) & 0xFFu));
        break;
    case 0x0400'01A4u: {
        bool trigger_irq = false;
        cartridge_.WriteRomCtrl(value, trigger_irq);
        if (trigger_irq) {
            RequestIrq(cpu, IrqGameCardData);
        }
        break;
    }
    case 0x0400'0204u:
        WriteIo16(cpu, 0x0400'0204u, static_cast<std::uint16_t>(value & 0xFFFFu));
        break;
    case 0x0400'0208u:
        irq_[idx].ime = value & 1u;
        break;
    case 0x0400'0210u:
        irq_[idx].ie = value;
        if ((irq_[idx].ie & irq_[idx].irq_flags) != 0u) {
            cpu_halted_[idx] = false;
        }
        break;
    case 0x0400'0214u:
        irq_[idx].irq_flags &= ~value;
        break;
    case 0x0400'0280u:
        if (cpu == CpuId::Arm9) {
            math_.WriteDivCnt(static_cast<std::uint16_t>(value & 0xFFFFu));
        }
        break;
    case 0x0400'0290u:
        if (cpu == CpuId::Arm9) {
            math_.WriteDivNumerLow(value);
        }
        break;
    case 0x0400'0294u:
        if (cpu == CpuId::Arm9) {
            math_.WriteDivNumerHigh(value);
        }
        break;
    case 0x0400'0298u:
        if (cpu == CpuId::Arm9) {
            math_.WriteDivDenomLow(value);
        }
        break;
    case 0x0400'029Cu:
        if (cpu == CpuId::Arm9) {
            math_.WriteDivDenomHigh(value);
        }
        break;
    case 0x0400'02B0u:
        if (cpu == CpuId::Arm9) {
            math_.WriteSqrtCnt(static_cast<std::uint16_t>(value & 0xFFFFu));
        }
        break;
    case 0x0400'02B8u:
        if (cpu == CpuId::Arm9) {
            math_.WriteSqrtParamLow(value);
        }
        break;
    case 0x0400'02BCu:
        if (cpu == CpuId::Arm9) {
            math_.WriteSqrtParamHigh(value);
        }
        break;
    case 0x0400'0300u:
        WriteIo8(cpu, 0x0400'0300u, static_cast<std::uint8_t>(value & 0xFFu));
        WriteIo8(cpu, 0x0400'0301u, static_cast<std::uint8_t>((value >> 8u) & 0xFFu));
        break;
    case 0x0400'0304u:
        if (cpu == CpuId::Arm9) {
            ppu_.SetPowCnt1(static_cast<std::uint16_t>(value & 0xFFFFu));
        }
        break;
    default:
        break;
    }
}

void MemoryBus::WriteIo16(CpuId cpu, std::uint32_t addr, std::uint16_t value) {
    const std::uint32_t aligned = addr & ~1u;
    const std::size_t idx = CpuIndex(cpu);

    if (aligned == 0x0400'0004u) {
        irq_[idx].dispstat =
            static_cast<std::uint16_t>((irq_[idx].dispstat & 0x0007u) | (value & 0xFFB8u));
        return;
    }
    if (aligned == 0x0400'0006u) {
        return;
    }

    if (cpu == CpuId::Arm9) {
        if (aligned <= 0x0400'006Fu) {
            ppu_.WriteEngineReg16(0u, aligned - 0x0400'0000u, value);
            return;
        }
        if (aligned >= 0x0400'1000u && aligned <= 0x0400'106Fu) {
            ppu_.WriteEngineReg16(1u, aligned - 0x0400'1000u, value);
            return;
        }
    }

    // DMA 0..3 16-bit writes (e.g. DMACNT_L followed by DMACNT_H).
    if (aligned >= 0x0400'00B0u && aligned <= 0x0400'00DFu) {
        const std::uint32_t offset = aligned - 0x0400'00B0u;
        const std::size_t ch = offset / 12u;
        const std::uint32_t reg = offset % 12u;
        if (reg == 0u || reg == 2u) {
            const std::uint32_t cur = dmas_[idx].ReadSource(ch);
            const std::uint32_t next =
                (reg == 0u) ? ((cur & 0xFFFF'0000u) | value)
                            : ((cur & 0x0000'FFFFu) | (static_cast<std::uint32_t>(value) << 16u));
            dmas_[idx].WriteSource(ch, next);
        } else if (reg == 4u || reg == 6u) {
            const std::uint32_t cur = dmas_[idx].ReadDest(ch);
            const std::uint32_t next =
                (reg == 4u) ? ((cur & 0xFFFF'0000u) | value)
                            : ((cur & 0x0000'FFFFu) | (static_cast<std::uint32_t>(value) << 16u));
            dmas_[idx].WriteDest(ch, next);
        } else {
            const std::uint32_t cur = dmas_[idx].ReadControl(ch);
            const std::uint32_t next =
                (reg == 8u) ? ((cur & 0xFFFF'0000u) | value)
                            : ((cur & 0x0000'FFFFu) | (static_cast<std::uint32_t>(value) << 16u));
            const std::uint32_t dma_irq =
                dmas_[idx].WriteControl(ch, next, cpu == CpuId::Arm9, MakeDmaCallbacks(cpu));
            if (dma_irq != 0u) {
                RequestIrq(cpu, dma_irq);
            }
        }
        return;
    }

    // Timers 0..3.
    if (aligned >= 0x0400'0100u && aligned <= 0x0400'010Fu) {
        const std::size_t ch = (aligned - 0x0400'0100u) / 4u;
        if ((aligned & 2u) == 0u) {
            timers_[idx].WriteReload(ch, value);
        } else {
            timers_[idx].WriteControl(ch, value);
        }
        return;
    }

    // Gamecard command bytes, VRAMCNT/WRAMCNT, POSTFLG/HALTCNT.
    if ((aligned >= 0x0400'01A8u && aligned <= 0x0400'01AFu) ||
        (aligned >= 0x0400'0240u && aligned <= 0x0400'024Bu) || aligned == 0x0400'0300u) {
        WriteIo8(cpu, aligned, static_cast<std::uint8_t>(value & 0xFFu));
        WriteIo8(cpu, aligned + 1u, static_cast<std::uint8_t>((value >> 8u) & 0xFFu));
        return;
    }

    switch (aligned) {
    case 0x0400'0180u:
        ApplyIpcIrqs(ipc_.WriteSync(cpu, value));
        break;
    case 0x0400'0184u:
        ApplyIpcIrqs(ipc_.WriteFifoCnt(cpu, value));
        break;
    case 0x0400'01A0u:
        cartridge_.WriteAuxSpiCnt(value);
        break;
    case 0x0400'01A2u:
        cartridge_.WriteAuxSpiData(static_cast<std::uint8_t>(value & 0xFFu));
        break;
    case 0x0400'0204u:
        if (cpu == CpuId::Arm9) {
            exmem_cnt_ = value;
        } else {
            exmem_cnt_ = static_cast<std::uint16_t>((exmem_cnt_ & 0xFF80u) | (value & 0x007Fu));
        }
        break;
    case 0x0400'0208u:
        irq_[idx].ime = value & 1u;
        break;
    case 0x0400'0210u:
        irq_[idx].ie = (irq_[idx].ie & 0xFFFF'0000u) | value;
        if ((irq_[idx].ie & irq_[idx].irq_flags) != 0u) {
            cpu_halted_[idx] = false;
        }
        break;
    case 0x0400'0212u:
        irq_[idx].ie = (irq_[idx].ie & 0x0000'FFFFu) | (static_cast<std::uint32_t>(value) << 16u);
        if ((irq_[idx].ie & irq_[idx].irq_flags) != 0u) {
            cpu_halted_[idx] = false;
        }
        break;
    case 0x0400'0214u:
        // Write-1-to-clear lower 16 bits only.
        irq_[idx].irq_flags &= ~static_cast<std::uint32_t>(value);
        break;
    case 0x0400'0216u:
        // Write-1-to-clear upper 16 bits only.
        irq_[idx].irq_flags &= ~(static_cast<std::uint32_t>(value) << 16u);
        break;
    case 0x0400'0280u:
        if (cpu == CpuId::Arm9) {
            math_.WriteDivCnt(value);
        }
        break;
    case 0x0400'02B0u:
        if (cpu == CpuId::Arm9) {
            math_.WriteSqrtCnt(value);
        }
        break;
    case 0x0400'0304u:
        if (cpu == CpuId::Arm9) {
            ppu_.SetPowCnt1(value);
        }
        break;
    default: {
        if (aligned >= 0x0410'0000u) {
            // Read-only FIFO / Gamecard data registers must not be popped on stray writes.
            break;
        }
        // Fallback read-modify-write for remaining 32-bit registers (e.g. ROMCTRL, math params).
        const std::uint32_t word_addr = aligned & ~3u;
        const std::uint32_t cur = ReadIo32(cpu, word_addr);
        const std::uint32_t next =
            ((aligned & 2u) == 0u)
                ? ((cur & 0xFFFF'0000u) | value)
                : ((cur & 0x0000'FFFFu) | (static_cast<std::uint32_t>(value) << 16u));
        WriteIo32(cpu, word_addr, next);
        break;
    }
    }
}

void MemoryBus::WriteIo8(CpuId cpu, std::uint32_t addr, std::uint8_t value) {
    const std::size_t idx = CpuIndex(cpu);

    if (addr >= 0x0400'01A8u && addr <= 0x0400'01AFu) {
        cartridge_.WriteCommand(addr - 0x0400'01A8u, value);
        return;
    }

    if (addr == 0x0400'01A2u) {
        cartridge_.WriteAuxSpiData(value);
        return;
    }

    // Write-1-to-clear IF byte-granularity without RMW.
    if (addr >= 0x0400'0214u && addr <= 0x0400'0217u) {
        const std::uint32_t shift = (addr - 0x0400'0214u) * 8u;
        irq_[idx].irq_flags &= ~(static_cast<std::uint32_t>(value) << shift);
        return;
    }

    if (addr >= 0x0400'0240u && addr <= 0x0400'024Bu) {
        if (cpu == CpuId::Arm9 && addr < 0x0400'024Au) {
            if (addr == 0x0400'0247u) {
                wram_cnt_ = static_cast<std::uint8_t>(value & 0x03u);
            } else {
                const std::size_t bank =
                    (addr < 0x0400'0247u) ? (addr - 0x0400'0240u) : (addr - 0x0400'0241u);
                ppu_.WriteVramCnt(bank, value);
            }
        }
        return;
    }

    if (addr == 0x0400'0300u) {
        if (cpu == CpuId::Arm9) {
            postflg_arm9_ = static_cast<std::uint8_t>((postflg_arm9_ & 1u) | (value & 0x03u));
        } else {
            postflg_arm7_ = static_cast<std::uint8_t>((postflg_arm7_ & 1u) | (value & 0x01u));
        }
        return;
    }

    if (addr == 0x0400'0301u) {
        if (cpu == CpuId::Arm7 && (value & 0xC0u) == 0x80u) {
            if ((irq_[idx].ie & irq_[idx].irq_flags) == 0u) {
                cpu_halted_[idx] = true;
            }
        }
        return;
    }

    if (addr >= 0x0410'0000u) {
        return;
    }

    // Fallback 16-bit read-modify-write for byte writes to 16/32-bit I/O registers.
    const std::uint32_t half_addr = addr & ~1u;
    const std::uint16_t cur = ReadIo16(cpu, half_addr);
    const std::uint16_t next =
        ((addr & 1u) == 0u)
            ? static_cast<std::uint16_t>((cur & 0xFF00u) | value)
            : static_cast<std::uint16_t>((cur & 0x00FFu) | (static_cast<std::uint16_t>(value) << 8u));
    WriteIo16(cpu, half_addr, next);
}

const std::uint8_t* MemoryBus::ResolveSharedWram(CpuId cpu, std::uint32_t addr) const {
    const std::uint8_t mode = static_cast<std::uint8_t>(wram_cnt_ & 0x03u);

    switch (cpu) {
    case CpuId::Arm9:
        switch (mode) {
        case 0u:
            return &shared_wram_[addr & 0x7FFFu];
        case 1u:
            return &shared_wram_[0x4000u | (addr & 0x3FFFu)];
        case 2u:
            return &shared_wram_[addr & 0x3FFFu];
        default:
            return nullptr;
        }

    case CpuId::Arm7:
        switch (mode) {
        case 0u:
            return &arm7_wram_[addr & Arm7WramMask];
        case 1u:
            return &shared_wram_[addr & 0x3FFFu];
        case 2u:
            return &shared_wram_[0x4000u | (addr & 0x3FFFu)];
        default:
            return &shared_wram_[addr & 0x7FFFu];
        }
    }
    return nullptr;
}

std::uint8_t* MemoryBus::ResolveSharedWram(CpuId cpu, std::uint32_t addr) {
    return const_cast<std::uint8_t*>(
        static_cast<const MemoryBus*>(this)->ResolveSharedWram(cpu, addr));
}

std::uint8_t MemoryBus::ReadSharedWram(CpuId cpu, std::uint32_t addr) const {
    const std::uint8_t* ptr = ResolveSharedWram(cpu, addr);
    return (ptr != nullptr) ? *ptr : 0u;
}

void MemoryBus::WriteSharedWram(CpuId cpu, std::uint32_t addr, std::uint8_t value) {
    if (std::uint8_t* ptr = ResolveSharedWram(cpu, addr); ptr != nullptr) {
        *ptr = value;
    }
}

} // namespace Emulation::Ds
