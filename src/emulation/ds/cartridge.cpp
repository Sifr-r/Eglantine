// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include "emulation/ds/cartridge.h"
#include "emulation/handheld_common/endian.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>

namespace Emulation::Ds {

namespace {

constexpr std::size_t MinHeaderBytes = 0x40u;
constexpr std::size_t FullHeaderBytes = 0x200u;
constexpr std::size_t HeaderCrcCoverageBytes = 0x15Eu;
constexpr std::uint32_t DefaultChipId = 0x0000'1FC2u;

constexpr std::uint32_t RomCtrlDataReadyBit = 1u << 23u;
constexpr std::uint32_t RomCtrlStartBit = 1u << 31u;
constexpr std::uint16_t AuxSpiCntIrqEnableBit = 1u << 14u;

[[nodiscard]] std::string ExtractTrimmedAscii(std::span<const std::uint8_t> data,
                                              std::size_t offset, std::size_t max_len) {
    std::size_t len = max_len;
    while (len > 0u && data[offset + len - 1u] == 0u) {
        --len;
    }
    std::string result;
    result.reserve(len);
    for (std::size_t i = 0u; i < len; ++i) {
        result.push_back(static_cast<char>(data[offset + i]));
    }
    return result;
}

[[nodiscard]] bool FitsInRange(std::uint64_t start, std::uint64_t end, std::uint64_t range_start,
                               std::uint64_t range_end) {
    return start < end && start >= range_start && end <= range_end;
}

[[nodiscard]] bool IsValidPayloadAddress(const PayloadSegment& seg) {
    const std::uint64_t start = seg.ram_address;
    const std::uint64_t end = start + static_cast<std::uint64_t>(seg.size);
    if (end <= start || end > 0x1'0000'0000ULL) {
        return false;
    }

    const bool in_main_ram = FitsInRange(start, end, MainRamBase,
                                         static_cast<std::uint64_t>(MainRamBase) + MainRamSize);
    const bool in_shared_wram =
        FitsInRange(start, end, SharedWramBase,
                    static_cast<std::uint64_t>(SharedWramBase) + SharedWramSize);

    switch (seg.cpu) {
    case CpuId::Arm9: {
        const bool in_itcm = FitsInRange(start, end, 0ULL, ItcmSize);
        return in_main_ram || in_itcm || in_shared_wram;
    }
    case CpuId::Arm7: {
        const bool in_arm7_wram =
            FitsInRange(start, end, Arm7WramBase,
                        static_cast<std::uint64_t>(Arm7WramBase) + Arm7WramSize);
        return in_main_ram || in_shared_wram || in_arm7_wram;
    }
    }
    return false;
}

[[nodiscard]] bool IsValidEntryPoint(const PayloadSegment& seg) {
    const std::uint64_t start = seg.ram_address;
    const std::uint64_t end = start + static_cast<std::uint64_t>(seg.size);
    if ((seg.entry_address & 1u) != 0u) {
        const std::uint64_t thumb_addr = static_cast<std::uint64_t>(seg.entry_address & ~1u);
        return thumb_addr >= start && thumb_addr + 2ULL <= end;
    }
    if ((seg.entry_address & 3u) != 0u) {
        return false;
    }
    const std::uint64_t arm_addr = seg.entry_address;
    return arm_addr >= start && arm_addr + 4ULL <= end;
}

[[nodiscard]] bool ValidatePayload(const PayloadSegment& seg, std::size_t rom_size,
                                   LoadError& error) {
    const std::uint64_t file_end =
        static_cast<std::uint64_t>(seg.rom_offset) + static_cast<std::uint64_t>(seg.size);
    if (seg.rom_offset < MinHeaderBytes || seg.size == 0u || file_end < seg.rom_offset ||
        file_end > static_cast<std::uint64_t>(rom_size)) {
        error = LoadError{LoadErrorKind::InvalidPayloadFileRange, seg.cpu,
                          "Payload ROM offset/size is out of bounds"};
        return false;
    }

    if (!IsValidPayloadAddress(seg)) {
        error = LoadError{LoadErrorKind::InvalidPayloadAddress, seg.cpu,
                          "Payload RAM load address/size is outside valid memory regions"};
        return false;
    }

    if (!IsValidEntryPoint(seg)) {
        error = LoadError{LoadErrorKind::InvalidEntryPoint, seg.cpu,
                          "Payload entry point is misaligned or outside loaded segment"};
        return false;
    }

    return true;
}

[[nodiscard]] bool PayloadsOverlapInSharedRegion(const PayloadSegment& arm9,
                                                 const PayloadSegment& arm7) {
    const std::uint64_t a9_start = arm9.ram_address;
    const std::uint64_t a9_end = a9_start + static_cast<std::uint64_t>(arm9.size);
    const std::uint64_t a7_start = arm7.ram_address;
    const std::uint64_t a7_end = a7_start + static_cast<std::uint64_t>(arm7.size);

    const std::uint64_t main_end = static_cast<std::uint64_t>(MainRamBase) + MainRamSize;
    const std::uint64_t shared_end = static_cast<std::uint64_t>(SharedWramBase) + SharedWramSize;

    const bool both_main =
        FitsInRange(a9_start, a9_end, MainRamBase, main_end) &&
        FitsInRange(a7_start, a7_end, MainRamBase, main_end);
    const bool both_shared =
        FitsInRange(a9_start, a9_end, SharedWramBase, shared_end) &&
        FitsInRange(a7_start, a7_end, SharedWramBase, shared_end);

    if (!both_main && !both_shared) {
        return false;
    }
    return a9_start < a7_end && a7_start < a9_end;
}

[[nodiscard]] std::size_t DecodeRomCtrlBlockSize(std::uint32_t rom_ctrl) {
    const std::uint32_t code = (rom_ctrl >> 24u) & 0x7u;
    if (code == 0u) {
        return 0u;
    }
    if (code == 7u) {
        return 4u;
    }
    return static_cast<std::size_t>(0x100u) << code;
}

[[nodiscard]] bool IsValidPayloadBounds(const PayloadSegment& seg, std::uint64_t file_size) {
    const std::uint64_t file_end =
        static_cast<std::uint64_t>(seg.rom_offset) + static_cast<std::uint64_t>(seg.size);
    if (seg.rom_offset < MinHeaderBytes || seg.size == 0u || file_end < seg.rom_offset ||
        file_end > file_size) {
        return false;
    }
    const std::uint64_t ram_start = seg.ram_address;
    const std::uint64_t ram_end = ram_start + static_cast<std::uint64_t>(seg.size);
    if (ram_end <= ram_start || ram_end > 0x1'0000'0000ULL) {
        return false;
    }
    return IsValidEntryPoint(seg);
}

[[nodiscard]] RomHeader ParseRomHeaderFields(std::span<const std::uint8_t> rom) {
    RomHeader parsed{};
    parsed.arm9 = PayloadSegment{
        .cpu = CpuId::Arm9,
        .rom_offset = Emulation::Handheld::ReadLe32(rom, 0x20u),
        .entry_address = Emulation::Handheld::ReadLe32(rom, 0x24u),
        .ram_address = Emulation::Handheld::ReadLe32(rom, 0x28u),
        .size = Emulation::Handheld::ReadLe32(rom, 0x2Cu),
    };
    parsed.arm7 = PayloadSegment{
        .cpu = CpuId::Arm7,
        .rom_offset = Emulation::Handheld::ReadLe32(rom, 0x30u),
        .entry_address = Emulation::Handheld::ReadLe32(rom, 0x34u),
        .ram_address = Emulation::Handheld::ReadLe32(rom, 0x38u),
        .size = Emulation::Handheld::ReadLe32(rom, 0x3Cu),
    };
    if (rom.size() >= FullHeaderBytes) {
        parsed.has_full_header = true;
        parsed.title = ExtractTrimmedAscii(rom, 0x00u, 12u);
        parsed.game_code = ExtractTrimmedAscii(rom, 0x0Cu, 4u);
        parsed.maker_code = ExtractTrimmedAscii(rom, 0x10u, 2u);
        parsed.unit_code = rom[0x12u];
        parsed.device_capacity = rom[0x14u];
        parsed.fnt_offset = Emulation::Handheld::ReadLe32(rom, 0x40u);
        parsed.fnt_size = Emulation::Handheld::ReadLe32(rom, 0x44u);
        parsed.fat_offset = Emulation::Handheld::ReadLe32(rom, 0x48u);
        parsed.fat_size = Emulation::Handheld::ReadLe32(rom, 0x4Cu);
        parsed.banner_offset = Emulation::Handheld::ReadLe32(rom, 0x68u);
        parsed.header_crc16 = Emulation::Handheld::ReadLe16(rom, 0x15Eu);
        parsed.header_crc_valid =
            ComputeNdsCrc16(rom.subspan(0u, HeaderCrcCoverageBytes)) == parsed.header_crc16;
    }
    return parsed;
}

} // namespace

std::uint16_t UpdateNdsCrc16(std::uint16_t crc, std::uint8_t byte) noexcept {
    crc ^= static_cast<std::uint16_t>(byte);
    for (int bit = 0; bit < 8; ++bit) {
        if ((crc & 1u) != 0u) {
            crc = static_cast<std::uint16_t>((crc >> 1u) ^ 0xA001u);
        } else {
            crc = static_cast<std::uint16_t>(crc >> 1u);
        }
    }
    return crc;
}

std::uint16_t ComputeNdsCrc16(std::span<const std::uint8_t> data, std::uint16_t initial_crc) {
    std::uint16_t crc = initial_crc;
    for (const std::uint8_t byte : data) {
        crc = UpdateNdsCrc16(crc, byte);
    }
    return crc;
}

std::optional<RomHeader> ProbeRomHeader(std::span<const std::uint8_t> header_bytes,
                                        std::uint64_t file_size) {
    if (file_size < MinHeaderBytes || file_size > MaxRomBytes ||
        header_bytes.size() < MinHeaderBytes) {
        return std::nullopt;
    }
    RomHeader parsed = ParseRomHeaderFields(header_bytes);
    if (!IsValidPayloadBounds(parsed.arm9, file_size) ||
        !IsValidPayloadBounds(parsed.arm7, file_size)) {
        return std::nullopt;
    }
    return parsed;
}

bool Cartridge::Load(std::span<const std::uint8_t> rom, std::span<const std::uint8_t> save,
                     LoadError& error) {
    error = {};

    if (rom.empty()) {
        error = LoadError{LoadErrorKind::EmptyImage, CpuId::Arm9, "ROM image is empty"};
        return false;
    }
    if (rom.size() < MinHeaderBytes) {
        error = LoadError{LoadErrorKind::TruncatedHeader, CpuId::Arm9,
                          "ROM image is smaller than the minimum 0x40-byte NDS header"};
        return false;
    }
    if (rom.size() > MaxRomBytes) {
        error = LoadError{LoadErrorKind::ImageTooLarge, CpuId::Arm9,
                          "ROM image exceeds maximum supported size (512 MiB)"};
        return false;
    }

    RomHeader parsed = ParseRomHeaderFields(rom);

    if (!ValidatePayload(parsed.arm9, rom.size(), error)) {
        return false;
    }
    if (!ValidatePayload(parsed.arm7, rom.size(), error)) {
        return false;
    }
    if (PayloadsOverlapInSharedRegion(parsed.arm9, parsed.arm7)) {
        error = LoadError{LoadErrorKind::OverlappingPayloads, CpuId::Arm9,
                          "ARM9 and ARM7 payloads overlap in shared RAM"};
        return false;
    }

    header_ = std::move(parsed);
    rom_.assign(rom.begin(), rom.end());

    const std::size_t clamped_save_size = std::min(save.size(), MaxSaveBytes);
    save_.assign(save.begin(), save.begin() + static_cast<std::ptrdiff_t>(clamped_save_size));

    Reset();
    return true;
}

void Cartridge::Reset() {
    aux_spi_cnt_ = 0u;
    aux_spi_data_ = 0u;
    rom_ctrl_ = 0u;
    cmd_bytes_.fill(0u);
    transfer_buffer_.clear();
    transfer_pos_ = 0u;
}

std::span<const std::uint8_t> Cartridge::Arm9Payload() const {
    const auto& seg = header_.arm9;
    const std::uint64_t end =
        static_cast<std::uint64_t>(seg.rom_offset) + static_cast<std::uint64_t>(seg.size);
    if (seg.size == 0u || end > static_cast<std::uint64_t>(rom_.size())) {
        return {};
    }
    return std::span<const std::uint8_t>(rom_).subspan(seg.rom_offset, seg.size);
}

std::span<const std::uint8_t> Cartridge::Arm7Payload() const {
    const auto& seg = header_.arm7;
    const std::uint64_t end =
        static_cast<std::uint64_t>(seg.rom_offset) + static_cast<std::uint64_t>(seg.size);
    if (seg.size == 0u || end > static_cast<std::uint64_t>(rom_.size())) {
        return {};
    }
    return std::span<const std::uint8_t>(rom_).subspan(seg.rom_offset, seg.size);
}

void Cartridge::WriteAuxSpiCnt(std::uint16_t value) {
    aux_spi_cnt_ = static_cast<std::uint16_t>(value & 0xE043u);
}

void Cartridge::WriteAuxSpiData(std::uint8_t value) {
    aux_spi_data_ = value;
}

void Cartridge::WriteRomCtrl(std::uint32_t value, bool& trigger_irq) {
    trigger_irq = false;
    const bool was_started = (rom_ctrl_ & RomCtrlStartBit) != 0u;
    const bool now_started = (value & RomCtrlStartBit) != 0u;

    rom_ctrl_ = (value & ~RomCtrlDataReadyBit) | (rom_ctrl_ & RomCtrlDataReadyBit);

    if (!was_started && now_started) {
        ExecuteCardCommand(trigger_irq);
    } else if (!now_started) {
        rom_ctrl_ &= ~RomCtrlDataReadyBit;
        transfer_buffer_.clear();
        transfer_pos_ = 0u;
    }
}

void Cartridge::WriteCommand(std::size_t byte_index, std::uint8_t value) {
    if (byte_index < cmd_bytes_.size()) {
        cmd_bytes_[byte_index] = value;
    }
}

std::uint8_t Cartridge::ReadCommand(std::size_t byte_index) const {
    return byte_index < cmd_bytes_.size() ? cmd_bytes_[byte_index] : 0u;
}

std::uint32_t Cartridge::ReadDataWord(bool& trigger_irq) {
    trigger_irq = false;
    if (transfer_pos_ + 4u > transfer_buffer_.size()) {
        rom_ctrl_ &= ~(RomCtrlDataReadyBit | RomCtrlStartBit);
        return 0xFFFF'FFFFu;
    }

    const std::uint32_t word =
        static_cast<std::uint32_t>(transfer_buffer_[transfer_pos_]) |
        (static_cast<std::uint32_t>(transfer_buffer_[transfer_pos_ + 1u]) << 8u) |
        (static_cast<std::uint32_t>(transfer_buffer_[transfer_pos_ + 2u]) << 16u) |
        (static_cast<std::uint32_t>(transfer_buffer_[transfer_pos_ + 3u]) << 24u);
    transfer_pos_ += 4u;

    if (transfer_pos_ >= transfer_buffer_.size()) {
        rom_ctrl_ &= ~(RomCtrlDataReadyBit | RomCtrlStartBit);
        if ((aux_spi_cnt_ & AuxSpiCntIrqEnableBit) != 0u) {
            trigger_irq = true;
        }
    } else {
        rom_ctrl_ |= RomCtrlDataReadyBit;
    }

    return word;
}

void Cartridge::ExecuteCardCommand(bool& trigger_irq) {
    trigger_irq = false;
    transfer_buffer_.clear();
    transfer_pos_ = 0u;

    const std::size_t block_size = DecodeRomCtrlBlockSize(rom_ctrl_);
    const std::uint8_t cmd = cmd_bytes_[0u];

    if (cmd == 0x00u) {
        // Read NDS Header (0x200 bytes default, or requested block size).
        const std::size_t read_len = (block_size == 0u) ? FullHeaderBytes : block_size;
        transfer_buffer_.assign(read_len, 0u);
        const std::size_t copy_len = std::min(read_len, rom_.size());
        std::copy_n(rom_.begin(), copy_len, transfer_buffer_.begin());
    } else if (cmd == 0x90u) {
        // Read Chip ID (0x00001FC2, little-endian).
        const std::size_t read_len = (block_size == 0u) ? 4u : block_size;
        transfer_buffer_.resize(read_len, 0u);
        for (std::size_t i = 0u; i < read_len; ++i) {
            const std::uint32_t shift = static_cast<std::uint32_t>((i & 3u) * 8u);
            transfer_buffer_[i] = static_cast<std::uint8_t>((DefaultChipId >> shift) & 0xFFu);
        }
    } else if (cmd == 0xB7u) {
        // Read ROM data at big-endian 32-bit address in cmd_bytes_[1..4].
        const std::uint32_t rom_addr =
            (static_cast<std::uint32_t>(cmd_bytes_[1u]) << 24u) |
            (static_cast<std::uint32_t>(cmd_bytes_[2u]) << 16u) |
            (static_cast<std::uint32_t>(cmd_bytes_[3u]) << 8u) |
            static_cast<std::uint32_t>(cmd_bytes_[4u]);
        transfer_buffer_.assign(block_size, 0xFFu);
        for (std::size_t i = 0u; i < block_size; ++i) {
            const std::uint64_t src = static_cast<std::uint64_t>(rom_addr) + i;
            if (src < static_cast<std::uint64_t>(rom_.size())) {
                transfer_buffer_[i] = rom_[static_cast<std::size_t>(src)];
            }
        }
    } else if (block_size > 0u) {
        transfer_buffer_.assign(block_size, 0xFFu);
    }

    if (!transfer_buffer_.empty()) {
        rom_ctrl_ |= RomCtrlDataReadyBit | RomCtrlStartBit;
    } else {
        rom_ctrl_ &= ~(RomCtrlDataReadyBit | RomCtrlStartBit);
        if ((aux_spi_cnt_ & AuxSpiCntIrqEnableBit) != 0u) {
            trigger_irq = true;
        }
    }
}

} // namespace Emulation::Ds
