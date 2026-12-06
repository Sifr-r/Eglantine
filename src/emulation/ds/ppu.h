// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <array>
#include <cstdint>
#include <span>
#include <vector>

#include "emulation/ds/types.h"

namespace Emulation::Ds {

// Dual-engine Nintendo DS 2D PPU (Engine A + Engine B, VRAM banks A..I, Palette RAM, OAM).
class Ppu {
public:
    Ppu();

    void Reset();

    // VRAM bank control registers (0x04000240..0x04000249, excluding WRAMCNT at 0x247).
    void WriteVramCnt(std::size_t bank, std::uint8_t value);
    [[nodiscard]] std::uint8_t ReadVramCnt(std::size_t bank) const;

    // ARM9 VRAM, Palette RAM, and OAM access.
    [[nodiscard]] std::uint8_t ReadPalette8(std::uint32_t offset) const;
    [[nodiscard]] std::uint16_t ReadPalette16(std::uint32_t offset) const;
    void WritePalette8(std::uint32_t offset, std::uint8_t value);
    void WritePalette16(std::uint32_t offset, std::uint16_t value);

    [[nodiscard]] std::uint8_t ReadOam8(std::uint32_t offset) const;
    [[nodiscard]] std::uint16_t ReadOam16(std::uint32_t offset) const;
    void WriteOam16(std::uint32_t offset, std::uint16_t value);
    void WriteOam32(std::uint32_t offset, std::uint32_t value);

    [[nodiscard]] std::uint8_t ReadVram8(std::uint32_t addr) const;
    [[nodiscard]] std::uint16_t ReadVram16(std::uint32_t addr) const;
    [[nodiscard]] std::uint32_t ReadVram32(std::uint32_t addr) const;
    void WriteVram8(std::uint32_t addr, std::uint8_t value);
    void WriteVram16(std::uint32_t addr, std::uint16_t value);
    void WriteVram32(std::uint32_t addr, std::uint32_t value);

    // ARM7 access to VRAM Banks C/D when mapped as ARM7 WRAM (0x06000000..0x0603FFFF).
    [[nodiscard]] std::uint8_t ReadArm7Vram8(std::uint32_t addr) const;
    void WriteArm7Vram8(std::uint32_t addr, std::uint8_t value);

    // Engine A (engine=0, 0x04000000..0x0400006F) & Engine B (engine=1, 0x04001000..0x0400106F) IO.
    [[nodiscard]] std::uint32_t ReadEngineReg32(std::size_t engine, std::uint32_t offset) const;
    void WriteEngineReg16(std::size_t engine, std::uint32_t offset, std::uint16_t value);
    void WriteEngineReg32(std::size_t engine, std::uint32_t offset, std::uint32_t value);

    void SetPowCnt1(std::uint16_t value) {
        powcnt1_ = value;
    }
    [[nodiscard]] std::uint16_t GetPowCnt1() const {
        return powcnt1_;
    }

    // Renders scanline y (0..191) for both Engine A and Engine B.
    void RenderScanline(std::uint16_t y);

    // Finalizes top/bottom/combined buffers (applying POWCNT1 display swap).
    void FinalizeFrame();

    [[nodiscard]] std::span<const std::uint32_t> TopScreen() const {
        return top_screen_;
    }
    [[nodiscard]] std::span<const std::uint32_t> BottomScreen() const {
        return bottom_screen_;
    }
    [[nodiscard]] std::span<const std::uint32_t> CombinedVideo() const {
        return combined_video_;
    }

private:
    struct EngineState {
        std::uint32_t dispcnt = 0;
        std::array<std::uint16_t, 4> bgcnt{};
        std::array<std::uint16_t, 4> bghofs{};
        std::array<std::uint16_t, 4> bgvofs{};
        std::array<std::int16_t, 2> bgpa{0x100, 0x100};
        std::array<std::int16_t, 2> bgpb{0, 0};
        std::array<std::int16_t, 2> bgpc{0, 0};
        std::array<std::int16_t, 2> bgpd{0x100, 0x100};
        std::array<std::int32_t, 2> bgx{0, 0};
        std::array<std::int32_t, 2> bgy{0, 0};
        std::uint16_t master_bright = 0;
    };

    void RenderEngineScanline(std::size_t engine, std::uint16_t y, std::uint32_t* dst_row);
    void RenderTextBg(std::size_t engine, std::size_t bg_index, std::uint16_t y,
                      std::array<std::uint16_t, ScreenWidth>& line_rgb555,
                      std::array<std::uint8_t, ScreenWidth>& line_prio);
    void RenderExtendedBg(std::size_t engine, std::size_t bg_index, std::uint16_t y,
                          std::array<std::uint16_t, ScreenWidth>& line_rgb555,
                          std::array<std::uint8_t, ScreenWidth>& line_prio);
    void RenderSprites(std::size_t engine, std::uint16_t y,
                       std::array<std::uint16_t, ScreenWidth>& line_rgb555,
                       std::array<std::uint8_t, ScreenWidth>& line_prio);

    [[nodiscard]] static std::uint32_t Rgb555ToRgba8888(std::uint16_t rgb555,
                                                        std::uint16_t master_bright);

    [[nodiscard]] std::uint8_t ReadBankRaw(std::size_t bank, std::uint32_t offset) const;
    void WriteBankRaw(std::size_t bank, std::uint32_t offset, std::uint8_t value);

    // 9 VRAM banks: A..I
    std::array<std::uint8_t, 9> vram_cnt_{};
    std::vector<std::uint8_t> vram_; // Contiguous 656 KiB storage
    std::array<std::uint8_t, PaletteRamSize> palette_{};
    std::array<std::uint8_t, OamSize> oam_{};
    std::array<EngineState, 2> engines_{};
    std::uint16_t powcnt1_ = 0x820Fu; // Both engines enabled, Engine A on top screen

    std::vector<std::uint32_t> engine_a_frame_;
    std::vector<std::uint32_t> engine_b_frame_;
    std::vector<std::uint32_t> top_screen_;
    std::vector<std::uint32_t> bottom_screen_;
    std::vector<std::uint32_t> combined_video_;
};

} // namespace Emulation::Ds
