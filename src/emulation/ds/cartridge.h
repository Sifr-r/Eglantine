// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "emulation/ds/error.h"
#include "emulation/ds/types.h"

namespace Emulation::Ds {

struct PayloadSegment {
    CpuId cpu = CpuId::Arm9;
    std::uint32_t rom_offset = 0;
    std::uint32_t entry_address = 0;
    std::uint32_t ram_address = 0;
    std::uint32_t size = 0;
};

struct RomHeader {
    std::string title;
    std::string game_code;
    std::string maker_code;
    std::uint8_t unit_code = 0;
    std::uint8_t device_capacity = 0;
    PayloadSegment arm9{};
    PayloadSegment arm7{};
    std::uint32_t fnt_offset = 0;
    std::uint32_t fnt_size = 0;
    std::uint32_t fat_offset = 0;
    std::uint32_t fat_size = 0;
    std::uint32_t banner_offset = 0;
    std::uint16_t header_crc16 = 0;
    bool has_full_header = false;
    bool header_crc_valid = false;
};

// Computes standard NDS Modbus/CRC16 (polynomial 0xA001, initial 0xFFFF).
[[nodiscard]] std::uint16_t UpdateNdsCrc16(std::uint16_t crc, std::uint8_t byte) noexcept;
[[nodiscard]] std::uint16_t ComputeNdsCrc16(std::span<const std::uint8_t> data,
                                            std::uint16_t initial_crc = 0xFFFFu);

// Lightweight ROM header probe for library indexing without loading the full image into RAM.
[[nodiscard]] std::optional<RomHeader> ProbeRomHeader(std::span<const std::uint8_t> header_bytes,
                                                      std::uint64_t file_size);

// NDS Cartridge loader, header parser, and Gamecard ROMCTRL/AUXSPICNT register model.
class Cartridge {
public:
    Cartridge() = default;

    [[nodiscard]] bool Load(std::span<const std::uint8_t> rom, std::span<const std::uint8_t> save,
                            LoadError& error);
    void Reset();

    [[nodiscard]] const RomHeader& Header() const {
        return header_;
    }
    [[nodiscard]] std::span<const std::uint8_t> RomBytes() const {
        return rom_;
    }
    [[nodiscard]] std::span<const std::uint8_t> Arm9Payload() const;
    [[nodiscard]] std::span<const std::uint8_t> Arm7Payload() const;
    [[nodiscard]] std::span<const std::uint8_t> SaveData() const {
        return save_;
    }

    // Gamecard I/O registers (0x040001A0..0x040001AF & 0x04100010).
    [[nodiscard]] std::uint16_t ReadAuxSpiCnt() const {
        return aux_spi_cnt_;
    }
    void WriteAuxSpiCnt(std::uint16_t value);
    [[nodiscard]] std::uint8_t ReadAuxSpiData() const {
        return aux_spi_data_;
    }
    void WriteAuxSpiData(std::uint8_t value);

    [[nodiscard]] std::uint32_t ReadRomCtrl() const {
        return rom_ctrl_;
    }
    void WriteRomCtrl(std::uint32_t value, bool& trigger_irq);
    void WriteCommand(std::size_t byte_index, std::uint8_t value);
    [[nodiscard]] std::uint8_t ReadCommand(std::size_t byte_index) const;
    [[nodiscard]] std::uint32_t ReadDataWord(bool& trigger_irq);

private:
    void ExecuteCardCommand(bool& trigger_irq);

    RomHeader header_{};
    std::vector<std::uint8_t> rom_;
    std::vector<std::uint8_t> save_;

    std::uint16_t aux_spi_cnt_ = 0;
    std::uint8_t aux_spi_data_ = 0;
    std::uint32_t rom_ctrl_ = 0;
    std::array<std::uint8_t, 8> cmd_bytes_{};
    std::vector<std::uint8_t> transfer_buffer_;
    std::size_t transfer_pos_ = 0;
};

} // namespace Emulation::Ds
