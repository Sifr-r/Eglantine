// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include "emulation/ds/ppu.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>

namespace Emulation::Ds {

namespace {

inline constexpr std::uint32_t kOpaqueBlack = 0xFF00'0000u;
inline constexpr std::uint32_t kOpaqueWhite = 0xFFFF'FFFFu;

inline constexpr std::array<std::size_t, 9> kVramBankSizes = {
    VramBankASize, VramBankBSize, VramBankCSize, VramBankDSize, VramBankESize,
    VramBankFSize, VramBankGSize, VramBankHSize, VramBankISize,
};

inline constexpr std::array<std::size_t, 9> kVramBankOffsets = {
    0u,
    VramBankASize,
    VramBankASize + VramBankBSize,
    VramBankASize + VramBankBSize + VramBankCSize,
    VramBankASize + VramBankBSize + VramBankCSize + VramBankDSize,
    VramBankASize + VramBankBSize + VramBankCSize + VramBankDSize + VramBankESize,
    VramBankASize + VramBankBSize + VramBankCSize + VramBankDSize + VramBankESize + VramBankFSize,
    VramBankASize + VramBankBSize + VramBankCSize + VramBankDSize + VramBankESize + VramBankFSize +
        VramBankGSize,
    VramBankASize + VramBankBSize + VramBankCSize + VramBankDSize + VramBankESize + VramBankFSize +
        VramBankGSize + VramBankHSize,
};

static_assert(kVramBankOffsets[8] + kVramBankSizes[8] == TotalVramSize,
              "VRAM bank offsets and sizes must match TotalVramSize");

struct SpriteDims {
    std::uint32_t width;
    std::uint32_t height;
};

inline constexpr std::array<std::array<SpriteDims, 4>, 3> kSpriteDimsTable = {{
    // Shape 0: Square
    {{{8u, 8u}, {16u, 16u}, {32u, 32u}, {64u, 64u}}},
    // Shape 1: Horizontal
    {{{16u, 8u}, {32u, 8u}, {32u, 16u}, {64u, 32u}}},
    // Shape 2: Vertical
    {{{8u, 16u}, {8u, 32u}, {16u, 32u}, {32u, 64u}}},
}};

[[nodiscard]] constexpr std::int32_t SignExtend28(std::uint32_t raw) {
    const std::uint32_t masked = raw & 0x0FFF'FFFFu;
    if ((masked & 0x0800'0000u) != 0u) {
        return static_cast<std::int32_t>(masked | 0xF000'0000u);
    }
    return static_cast<std::int32_t>(masked);
}

[[nodiscard]] bool ResolveArm9BankAddress(std::size_t bank, std::uint8_t cnt, std::uint32_t addr,
                                          std::uint32_t& out_offset) {
    if ((cnt & 0x80u) == 0u || bank >= kVramBankSizes.size()) {
        return false;
    }

    const std::uint32_t mst = static_cast<std::uint32_t>(cnt & 0x07u);
    const std::uint32_t ofs = static_cast<std::uint32_t>((cnt >> 3u) & 0x03u);
    const std::uint32_t bank_size = static_cast<std::uint32_t>(kVramBankSizes[bank]);

    std::uint32_t base = 0u;
    bool mapped = false;

    if (mst == 0u) {
        // LCDC mode: banks A..I map contiguously starting at 0x06800000.
        base = 0x0680'0000u + static_cast<std::uint32_t>(kVramBankOffsets[bank]);
        mapped = true;
    } else {
        switch (bank) {
        case 0: // Bank A (128 KiB)
        case 1: // Bank B (128 KiB)
            if (mst == 1u) {
                base = 0x0600'0000u + ofs * 0x20000u;
                mapped = true;
            } else if (mst == 2u) {
                base = 0x0640'0000u + (ofs & 1u) * 0x20000u;
                mapped = true;
            }
            break;

        case 2: // Bank C (128 KiB)
            if (mst == 1u) {
                base = 0x0600'0000u + ofs * 0x20000u;
                mapped = true;
            } else if (mst == 4u) {
                base = 0x0620'0000u;
                mapped = true;
            }
            break;

        case 3: // Bank D (128 KiB)
            if (mst == 1u) {
                base = 0x0600'0000u + ofs * 0x20000u;
                mapped = true;
            } else if (mst == 4u) {
                base = 0x0660'0000u;
                mapped = true;
            }
            break;

        case 4: // Bank E (64 KiB)
            if (mst == 1u) {
                base = 0x0600'0000u;
                mapped = true;
            } else if (mst == 2u) {
                base = 0x0640'0000u;
                mapped = true;
            }
            break;

        case 5: // Bank F (16 KiB)
        case 6: // Bank G (16 KiB)
            if (mst == 1u) {
                base = 0x0600'0000u + ((ofs & 1u) * 0x4000u) + (((ofs >> 1u) & 1u) * 0x10000u);
                mapped = true;
            } else if (mst == 2u) {
                base = 0x0640'0000u + ((ofs & 1u) * 0x4000u) + (((ofs >> 1u) & 1u) * 0x10000u);
                mapped = true;
            }
            break;

        case 7: // Bank H (32 KiB)
            if (mst == 1u) {
                base = 0x0620'0000u;
                mapped = true;
            }
            break;

        case 8: // Bank I (16 KiB)
            if (mst == 1u) {
                base = 0x0620'8000u;
                mapped = true;
            } else if (mst == 2u) {
                base = 0x0660'0000u;
                mapped = true;
            }
            break;

        default:
            break;
        }
    }

    if (!mapped || addr < base || addr >= base + bank_size) {
        return false;
    }

    out_offset = addr - base;
    return true;
}

[[nodiscard]] bool ResolveArm7BankAddress(std::size_t bank, std::uint8_t cnt, std::uint32_t addr,
                                          std::uint32_t& out_offset) {
    if ((cnt & 0x80u) == 0u || (bank != 2u && bank != 3u)) {
        return false;
    }

    const std::uint32_t mst = static_cast<std::uint32_t>(cnt & 0x07u);
    if (mst != 2u) {
        return false;
    }

    const std::uint32_t ofs = static_cast<std::uint32_t>((cnt >> 3u) & 0x03u);
    const std::uint32_t base = 0x0600'0000u + (ofs & 1u) * 0x20000u;
    const std::uint32_t bank_size = static_cast<std::uint32_t>(kVramBankSizes[bank]);

    if (addr < base || addr >= base + bank_size) {
        return false;
    }

    out_offset = addr - base;
    return true;
}

} // namespace

Ppu::Ppu()
    : vram_(TotalVramSize, 0u),
      engine_a_frame_(ScreenWidth * ScreenHeight, kOpaqueBlack),
      engine_b_frame_(ScreenWidth * ScreenHeight, kOpaqueBlack),
      top_screen_(ScreenWidth * ScreenHeight, kOpaqueBlack),
      bottom_screen_(ScreenWidth * ScreenHeight, kOpaqueBlack),
      combined_video_(CombinedWidth * CombinedHeight, kOpaqueBlack) {
    Reset();
}

void Ppu::Reset() {
    vram_cnt_.fill(0u);
    std::fill(vram_.begin(), vram_.end(), static_cast<std::uint8_t>(0u));
    palette_.fill(0u);
    oam_.fill(0u);
    engines_[0] = EngineState{};
    engines_[1] = EngineState{};
    powcnt1_ = 0x820Fu;

    std::fill(engine_a_frame_.begin(), engine_a_frame_.end(), kOpaqueBlack);
    std::fill(engine_b_frame_.begin(), engine_b_frame_.end(), kOpaqueBlack);
    std::fill(top_screen_.begin(), top_screen_.end(), kOpaqueBlack);
    std::fill(bottom_screen_.begin(), bottom_screen_.end(), kOpaqueBlack);
    std::fill(combined_video_.begin(), combined_video_.end(), kOpaqueBlack);
}

void Ppu::WriteVramCnt(std::size_t bank, std::uint8_t value) {
    if (bank < vram_cnt_.size()) {
        vram_cnt_[bank] = value;
    }
}

std::uint8_t Ppu::ReadVramCnt(std::size_t bank) const {
    if (bank < vram_cnt_.size()) {
        return vram_cnt_[bank];
    }
    return 0u;
}

std::uint8_t Ppu::ReadPalette8(std::uint32_t offset) const {
    return palette_[offset & (PaletteRamSize - 1u)];
}

std::uint16_t Ppu::ReadPalette16(std::uint32_t offset) const {
    const std::uint32_t aligned = offset & (PaletteRamSize - 2u);
    return static_cast<std::uint16_t>(palette_[aligned]) |
           static_cast<std::uint16_t>(static_cast<std::uint16_t>(palette_[aligned + 1u]) << 8u);
}

void Ppu::WritePalette8(std::uint32_t offset, std::uint8_t value) {
    palette_[offset & (PaletteRamSize - 1u)] = value;
}

void Ppu::WritePalette16(std::uint32_t offset, std::uint16_t value) {
    const std::uint32_t aligned = offset & (PaletteRamSize - 2u);
    palette_[aligned] = static_cast<std::uint8_t>(value & 0x00FFu);
    palette_[aligned + 1u] = static_cast<std::uint8_t>(value >> 8u);
}

std::uint8_t Ppu::ReadOam8(std::uint32_t offset) const {
    return oam_[offset & (OamSize - 1u)];
}

std::uint16_t Ppu::ReadOam16(std::uint32_t offset) const {
    const std::uint32_t aligned = offset & (OamSize - 2u);
    return static_cast<std::uint16_t>(oam_[aligned]) |
           static_cast<std::uint16_t>(static_cast<std::uint16_t>(oam_[aligned + 1u]) << 8u);
}

void Ppu::WriteOam16(std::uint32_t offset, std::uint16_t value) {
    const std::uint32_t aligned = offset & (OamSize - 2u);
    oam_[aligned] = static_cast<std::uint8_t>(value & 0x00FFu);
    oam_[aligned + 1u] = static_cast<std::uint8_t>(value >> 8u);
}

void Ppu::WriteOam32(std::uint32_t offset, std::uint32_t value) {
    const std::uint32_t aligned = offset & (OamSize - 4u);
    oam_[aligned] = static_cast<std::uint8_t>(value & 0xFFu);
    oam_[aligned + 1u] = static_cast<std::uint8_t>((value >> 8u) & 0xFFu);
    oam_[aligned + 2u] = static_cast<std::uint8_t>((value >> 16u) & 0xFFu);
    oam_[aligned + 3u] = static_cast<std::uint8_t>((value >> 24u) & 0xFFu);
}

std::uint8_t Ppu::ReadBankRaw(std::size_t bank, std::uint32_t offset) const {
    if (bank >= kVramBankSizes.size()) {
        return 0u;
    }
    const std::size_t off = static_cast<std::size_t>(offset);
    if (off >= kVramBankSizes[bank]) {
        return 0u;
    }
    return vram_[kVramBankOffsets[bank] + off];
}

void Ppu::WriteBankRaw(std::size_t bank, std::uint32_t offset, std::uint8_t value) {
    if (bank >= kVramBankSizes.size()) {
        return;
    }
    const std::size_t off = static_cast<std::size_t>(offset);
    if (off >= kVramBankSizes[bank]) {
        return;
    }
    vram_[kVramBankOffsets[bank] + off] = value;
}

std::uint8_t Ppu::ReadVram8(std::uint32_t addr) const {
    std::uint8_t result = 0u;
    for (std::size_t bank = 0u; bank < vram_cnt_.size(); ++bank) {
        std::uint32_t bank_offset = 0u;
        if (ResolveArm9BankAddress(bank, vram_cnt_[bank], addr, bank_offset)) {
            result = static_cast<std::uint8_t>(result | ReadBankRaw(bank, bank_offset));
        }
    }
    return result;
}

std::uint16_t Ppu::ReadVram16(std::uint32_t addr) const {
    const std::uint32_t aligned = addr & ~1u;
    const std::uint16_t lo = static_cast<std::uint16_t>(ReadVram8(aligned));
    const std::uint16_t hi = static_cast<std::uint16_t>(ReadVram8(aligned + 1u));
    return static_cast<std::uint16_t>(lo | static_cast<std::uint16_t>(hi << 8u));
}

std::uint32_t Ppu::ReadVram32(std::uint32_t addr) const {
    const std::uint32_t aligned = addr & ~3u;
    const std::uint32_t lo = static_cast<std::uint32_t>(ReadVram16(aligned));
    const std::uint32_t hi = static_cast<std::uint32_t>(ReadVram16(aligned + 2u));
    return lo | (hi << 16u);
}

void Ppu::WriteVram8(std::uint32_t addr, std::uint8_t value) {
    for (std::size_t bank = 0u; bank < vram_cnt_.size(); ++bank) {
        std::uint32_t bank_offset = 0u;
        if (ResolveArm9BankAddress(bank, vram_cnt_[bank], addr, bank_offset)) {
            WriteBankRaw(bank, bank_offset, value);
        }
    }
}

void Ppu::WriteVram16(std::uint32_t addr, std::uint16_t value) {
    const std::uint32_t aligned = addr & ~1u;
    WriteVram8(aligned, static_cast<std::uint8_t>(value & 0x00FFu));
    WriteVram8(aligned + 1u, static_cast<std::uint8_t>(value >> 8u));
}

void Ppu::WriteVram32(std::uint32_t addr, std::uint32_t value) {
    const std::uint32_t aligned = addr & ~3u;
    WriteVram16(aligned, static_cast<std::uint16_t>(value & 0xFFFFu));
    WriteVram16(aligned + 2u, static_cast<std::uint16_t>(value >> 16u));
}

std::uint8_t Ppu::ReadArm7Vram8(std::uint32_t addr) const {
    std::uint8_t result = 0u;
    for (std::size_t bank = 2u; bank <= 3u; ++bank) {
        std::uint32_t bank_offset = 0u;
        if (ResolveArm7BankAddress(bank, vram_cnt_[bank], addr, bank_offset)) {
            result = static_cast<std::uint8_t>(result | ReadBankRaw(bank, bank_offset));
        }
    }
    return result;
}

void Ppu::WriteArm7Vram8(std::uint32_t addr, std::uint8_t value) {
    for (std::size_t bank = 2u; bank <= 3u; ++bank) {
        std::uint32_t bank_offset = 0u;
        if (ResolveArm7BankAddress(bank, vram_cnt_[bank], addr, bank_offset)) {
            WriteBankRaw(bank, bank_offset, value);
        }
    }
}

std::uint32_t Ppu::ReadEngineReg32(std::size_t engine, std::uint32_t offset) const {
    if (engine >= engines_.size()) {
        return 0u;
    }

    const EngineState& state = engines_[engine];
    switch (offset) {
    case 0x00u:
        return state.dispcnt;
    case 0x02u:
        return state.dispcnt >> 16u;
    case 0x08u:
        return static_cast<std::uint32_t>(state.bgcnt[0]) |
               (static_cast<std::uint32_t>(state.bgcnt[1]) << 16u);
    case 0x0Au:
        return static_cast<std::uint32_t>(state.bgcnt[1]);
    case 0x0Cu:
        return static_cast<std::uint32_t>(state.bgcnt[2]) |
               (static_cast<std::uint32_t>(state.bgcnt[3]) << 16u);
    case 0x0Eu:
        return static_cast<std::uint32_t>(state.bgcnt[3]);
    case 0x6Cu:
        return static_cast<std::uint32_t>(state.master_bright);
    default:
        return 0u;
    }
}

void Ppu::WriteEngineReg16(std::size_t engine, std::uint32_t offset, std::uint16_t value) {
    if (engine >= engines_.size()) {
        return;
    }

    EngineState& state = engines_[engine];
    switch (offset) {
    case 0x00u:
        state.dispcnt = (state.dispcnt & 0xFFFF'0000u) | static_cast<std::uint32_t>(value);
        break;
    case 0x02u:
        state.dispcnt =
            (state.dispcnt & 0x0000'FFFFu) | (static_cast<std::uint32_t>(value) << 16u);
        break;
    case 0x08u:
        state.bgcnt[0] = value;
        break;
    case 0x0Au:
        state.bgcnt[1] = value;
        break;
    case 0x0Cu:
        state.bgcnt[2] = value;
        break;
    case 0x0Eu:
        state.bgcnt[3] = value;
        break;
    case 0x10u:
        state.bghofs[0] = static_cast<std::uint16_t>(value & 0x01FFu);
        break;
    case 0x12u:
        state.bgvofs[0] = static_cast<std::uint16_t>(value & 0x01FFu);
        break;
    case 0x14u:
        state.bghofs[1] = static_cast<std::uint16_t>(value & 0x01FFu);
        break;
    case 0x16u:
        state.bgvofs[1] = static_cast<std::uint16_t>(value & 0x01FFu);
        break;
    case 0x18u:
        state.bghofs[2] = static_cast<std::uint16_t>(value & 0x01FFu);
        break;
    case 0x1Au:
        state.bgvofs[2] = static_cast<std::uint16_t>(value & 0x01FFu);
        break;
    case 0x1Cu:
        state.bghofs[3] = static_cast<std::uint16_t>(value & 0x01FFu);
        break;
    case 0x1Eu:
        state.bgvofs[3] = static_cast<std::uint16_t>(value & 0x01FFu);
        break;
    case 0x20u:
        state.bgpa[0] = static_cast<std::int16_t>(value);
        break;
    case 0x22u:
        state.bgpb[0] = static_cast<std::int16_t>(value);
        break;
    case 0x24u:
        state.bgpc[0] = static_cast<std::int16_t>(value);
        break;
    case 0x26u:
        state.bgpd[0] = static_cast<std::int16_t>(value);
        break;
    case 0x28u:
        state.bgx[0] = SignExtend28((static_cast<std::uint32_t>(state.bgx[0]) & 0xFFFF'0000u) |
                                    static_cast<std::uint32_t>(value));
        break;
    case 0x2Au:
        state.bgx[0] = SignExtend28((static_cast<std::uint32_t>(state.bgx[0]) & 0x0000'FFFFu) |
                                    (static_cast<std::uint32_t>(value) << 16u));
        break;
    case 0x2Cu:
        state.bgy[0] = SignExtend28((static_cast<std::uint32_t>(state.bgy[0]) & 0xFFFF'0000u) |
                                    static_cast<std::uint32_t>(value));
        break;
    case 0x2Eu:
        state.bgy[0] = SignExtend28((static_cast<std::uint32_t>(state.bgy[0]) & 0x0000'FFFFu) |
                                    (static_cast<std::uint32_t>(value) << 16u));
        break;
    case 0x30u:
        state.bgpa[1] = static_cast<std::int16_t>(value);
        break;
    case 0x32u:
        state.bgpb[1] = static_cast<std::int16_t>(value);
        break;
    case 0x34u:
        state.bgpc[1] = static_cast<std::int16_t>(value);
        break;
    case 0x36u:
        state.bgpd[1] = static_cast<std::int16_t>(value);
        break;
    case 0x38u:
        state.bgx[1] = SignExtend28((static_cast<std::uint32_t>(state.bgx[1]) & 0xFFFF'0000u) |
                                    static_cast<std::uint32_t>(value));
        break;
    case 0x3Au:
        state.bgx[1] = SignExtend28((static_cast<std::uint32_t>(state.bgx[1]) & 0x0000'FFFFu) |
                                    (static_cast<std::uint32_t>(value) << 16u));
        break;
    case 0x3Cu:
        state.bgy[1] = SignExtend28((static_cast<std::uint32_t>(state.bgy[1]) & 0xFFFF'0000u) |
                                    static_cast<std::uint32_t>(value));
        break;
    case 0x3Eu:
        state.bgy[1] = SignExtend28((static_cast<std::uint32_t>(state.bgy[1]) & 0x0000'FFFFu) |
                                    (static_cast<std::uint32_t>(value) << 16u));
        break;
    case 0x6Cu:
        state.master_bright = value;
        break;
    default:
        break;
    }
}

void Ppu::WriteEngineReg32(std::size_t engine, std::uint32_t offset, std::uint32_t value) {
    if (engine >= engines_.size()) {
        return;
    }

    EngineState& state = engines_[engine];
    switch (offset) {
    case 0x00u:
        state.dispcnt = value;
        break;
    case 0x28u:
        state.bgx[0] = SignExtend28(value);
        break;
    case 0x2Cu:
        state.bgy[0] = SignExtend28(value);
        break;
    case 0x38u:
        state.bgx[1] = SignExtend28(value);
        break;
    case 0x3Cu:
        state.bgy[1] = SignExtend28(value);
        break;
    default:
        WriteEngineReg16(engine, offset, static_cast<std::uint16_t>(value & 0xFFFFu));
        WriteEngineReg16(engine, offset + 2u, static_cast<std::uint16_t>(value >> 16u));
        break;
    }
}

void Ppu::RenderScanline(std::uint16_t y) {
    if (static_cast<std::size_t>(y) >= ScreenHeight) {
        return;
    }

    const std::size_t row_offset = static_cast<std::size_t>(y) * ScreenWidth;
    RenderEngineScanline(0u, y, engine_a_frame_.data() + row_offset);
    RenderEngineScanline(1u, y, engine_b_frame_.data() + row_offset);
}

void Ppu::RenderEngineScanline(std::size_t engine, std::uint16_t y, std::uint32_t* dst_row) {
    if (engine >= engines_.size() || dst_row == nullptr ||
        static_cast<std::size_t>(y) >= ScreenHeight) {
        return;
    }

    const EngineState& state = engines_[engine];
    const std::uint32_t dispcnt = state.dispcnt;
    std::uint32_t display_mode = (dispcnt >> 16u) & 0x03u;
    if (engine == 1u) {
        display_mode &= 0x01u;
    }

    // Display Mode 0: Display Off (outputs white).
    if (display_mode == 0u) {
        std::fill_n(dst_row, ScreenWidth, kOpaqueWhite);
        return;
    }

    // Display Mode 2 (Engine A only): Direct VRAM display from LCDC bank A..D.
    if (display_mode == 2u) {
        const std::uint32_t bank_sel = (dispcnt >> 18u) & 0x03u;
        const std::uint32_t row_addr =
            0x0680'0000u + bank_sel * 0x20000u + static_cast<std::uint32_t>(y) * 256u * 2u;
        for (std::size_t x = 0u; x < ScreenWidth; ++x) {
            const std::uint16_t rgb555 =
                ReadVram16(row_addr + static_cast<std::uint32_t>(x) * 2u);
            dst_row[x] = Rgb555ToRgba8888(rgb555, state.master_bright);
        }
        return;
    }

    // Display Mode 3 (Main Memory FIFO display): unsupported, output black.
    if (display_mode == 3u) {
        const std::uint32_t color = Rgb555ToRgba8888(0u, state.master_bright);
        std::fill_n(dst_row, ScreenWidth, color);
        return;
    }

    // Display Mode 1: Normal 2D BG + OBJ graphics.
    const std::uint32_t pal_base = (engine == 0u) ? 0x000u : 0x400u;
    const std::uint16_t backdrop = ReadPalette16(pal_base);

    std::array<std::uint16_t, ScreenWidth> line_rgb555{};
    std::array<std::uint8_t, ScreenWidth> line_prio{};
    line_rgb555.fill(backdrop);
    line_prio.fill(4u);

    const std::uint32_t bg_mode = dispcnt & 0x07u;
    const bool bg0_is_3d = (engine == 0u) && ((dispcnt & (1u << 3u)) != 0u);

    for (std::size_t bg = 0u; bg < 4u; ++bg) {
        if ((dispcnt & (1u << (8u + static_cast<std::uint32_t>(bg)))) == 0u) {
            continue;
        }

        if (bg == 0u) {
            if (!bg0_is_3d && bg_mode <= 5u) {
                RenderTextBg(engine, bg, y, line_rgb555, line_prio);
            }
        } else if (bg == 1u) {
            if (bg_mode <= 5u) {
                RenderTextBg(engine, bg, y, line_rgb555, line_prio);
            }
        } else if (bg == 2u) {
            if (bg_mode == 0u || bg_mode == 1u || bg_mode == 3u) {
                RenderTextBg(engine, bg, y, line_rgb555, line_prio);
            } else if (bg_mode == 2u || bg_mode == 4u || bg_mode == 5u ||
                       (bg_mode == 6u && engine == 0u)) {
                RenderExtendedBg(engine, bg, y, line_rgb555, line_prio);
            }
        } else {
            if (bg_mode == 0u) {
                RenderTextBg(engine, bg, y, line_rgb555, line_prio);
            } else if (bg_mode >= 1u && bg_mode <= 5u) {
                RenderExtendedBg(engine, bg, y, line_rgb555, line_prio);
            }
        }
    }

    if ((dispcnt & (1u << 12u)) != 0u) {
        RenderSprites(engine, y, line_rgb555, line_prio);
    }

    for (std::size_t x = 0u; x < ScreenWidth; ++x) {
        dst_row[x] = Rgb555ToRgba8888(line_rgb555[x], state.master_bright);
    }
}

void Ppu::RenderTextBg(std::size_t engine, std::size_t bg_index, std::uint16_t y,
                       std::array<std::uint16_t, ScreenWidth>& line_rgb555,
                       std::array<std::uint8_t, ScreenWidth>& line_prio) {
    const EngineState& state = engines_[engine];
    const std::uint32_t dispcnt = state.dispcnt;
    const std::uint16_t bgcnt = state.bgcnt[bg_index];

    const std::uint8_t prio = static_cast<std::uint8_t>(bgcnt & 0x03u);
    const std::uint32_t char_block = static_cast<std::uint32_t>((bgcnt >> 2u) & 0x0Fu);
    const bool is_8bpp = (bgcnt & (1u << 7u)) != 0u;
    const std::uint32_t screen_block = static_cast<std::uint32_t>((bgcnt >> 8u) & 0x1Fu);
    const std::uint32_t screen_size = static_cast<std::uint32_t>((bgcnt >> 14u) & 0x03u);

    const std::uint32_t vram_base = (engine == 0u) ? 0x0600'0000u : 0x0620'0000u;
    const std::uint32_t pal_base = (engine == 0u) ? 0x000u : 0x400u;
    const std::uint32_t char_step_offset =
        (engine == 0u) ? (((dispcnt >> 24u) & 0x07u) * 0x10000u) : 0u;
    const std::uint32_t screen_step_offset =
        (engine == 0u) ? (((dispcnt >> 27u) & 0x07u) * 0x10000u) : 0u;

    const std::uint32_t char_base = vram_base + char_step_offset + char_block * 0x4000u;
    const std::uint32_t screen_base = vram_base + screen_step_offset + screen_block * 0x0800u;

    const std::uint32_t hofs = static_cast<std::uint32_t>(state.bghofs[bg_index] & 0x01FFu);
    const std::uint32_t vofs = static_cast<std::uint32_t>(state.bgvofs[bg_index] & 0x01FFu);

    const bool wide = (screen_size & 1u) != 0u;
    const bool tall = (screen_size & 2u) != 0u;
    const std::uint32_t width_mask = wide ? 511u : 255u;
    const std::uint32_t height_mask = tall ? 511u : 255u;

    const std::uint32_t bg_y = (static_cast<std::uint32_t>(y) + vofs) & height_mask;
    const std::uint32_t tile_y = bg_y >> 3u;
    const std::uint32_t fine_y = bg_y & 7u;
    const std::uint32_t y_block_offset = (tile_y >= 32u) ? (wide ? 2u : 1u) : 0u;

    for (std::size_t x = 0u; x < ScreenWidth; ++x) {
        if (prio >= line_prio[x]) {
            continue;
        }

        const std::uint32_t bg_x = (static_cast<std::uint32_t>(x) + hofs) & width_mask;
        const std::uint32_t tile_x = bg_x >> 3u;
        const std::uint32_t fine_x = bg_x & 7u;
        const std::uint32_t sub_block = y_block_offset + ((tile_x >= 32u) ? 1u : 0u);

        const std::uint32_t map_addr =
            screen_base + sub_block * 0x0800u + ((tile_y & 31u) * 32u + (tile_x & 31u)) * 2u;
        const std::uint16_t entry = ReadVram16(map_addr);

        const std::uint32_t tile_num = static_cast<std::uint32_t>(entry & 0x03FFu);
        const bool hflip = (entry & (1u << 10u)) != 0u;
        const bool vflip = (entry & (1u << 11u)) != 0u;
        const std::uint32_t pal_num = static_cast<std::uint32_t>((entry >> 12u) & 0x0Fu);

        const std::uint32_t px = hflip ? (7u - fine_x) : fine_x;
        const std::uint32_t py = vflip ? (7u - fine_y) : fine_y;

        if (is_8bpp) {
            const std::uint8_t color_idx =
                ReadVram8(char_base + tile_num * 64u + py * 8u + px);
            if (color_idx == 0u) {
                continue;
            }
            line_rgb555[x] =
                ReadPalette16(pal_base + static_cast<std::uint32_t>(color_idx) * 2u);
            line_prio[x] = prio;
        } else {
            const std::uint8_t byte_val =
                ReadVram8(char_base + tile_num * 32u + py * 4u + (px >> 1u));
            const std::uint8_t color_idx =
                ((px & 1u) != 0u) ? static_cast<std::uint8_t>(byte_val >> 4u)
                                  : static_cast<std::uint8_t>(byte_val & 0x0Fu);
            if (color_idx == 0u) {
                continue;
            }
            line_rgb555[x] = ReadPalette16(
                pal_base + (pal_num * 16u + static_cast<std::uint32_t>(color_idx)) * 2u);
            line_prio[x] = prio;
        }
    }
}

void Ppu::RenderExtendedBg(std::size_t engine, std::size_t bg_index, std::uint16_t y,
                           std::array<std::uint16_t, ScreenWidth>& line_rgb555,
                           std::array<std::uint8_t, ScreenWidth>& line_prio) {
    if (bg_index < 2u || bg_index > 3u) {
        return;
    }

    const EngineState& state = engines_[engine];
    const std::uint32_t dispcnt = state.dispcnt;
    const std::uint32_t bg_mode = dispcnt & 0x07u;
    const std::uint16_t bgcnt = state.bgcnt[bg_index];
    const std::size_t aff_idx = bg_index - 2u;

    const std::uint8_t prio = static_cast<std::uint8_t>(bgcnt & 0x03u);
    const bool wrap = (bgcnt & (1u << 13u)) != 0u;
    const std::uint32_t size_code = static_cast<std::uint32_t>((bgcnt >> 14u) & 0x03u);
    const std::uint32_t screen_block = static_cast<std::uint32_t>((bgcnt >> 8u) & 0x1Fu);

    const std::uint32_t vram_base = (engine == 0u) ? 0x0600'0000u : 0x0620'0000u;
    const std::uint32_t pal_base = (engine == 0u) ? 0x000u : 0x400u;

    const std::int32_t pa = static_cast<std::int32_t>(state.bgpa[aff_idx]);
    const std::int32_t pb = static_cast<std::int32_t>(state.bgpb[aff_idx]);
    const std::int32_t pc = static_cast<std::int32_t>(state.bgpc[aff_idx]);
    const std::int32_t pd = static_cast<std::int32_t>(state.bgpd[aff_idx]);
    const std::int32_t row_x = state.bgx[aff_idx] + pb * static_cast<std::int32_t>(y);
    const std::int32_t row_y = state.bgy[aff_idx] + pd * static_cast<std::int32_t>(y);

    const bool is_affine_only = (bg_mode == 1u) || (bg_mode == 2u) ||
                                (bg_mode == 4u && bg_index == 2u);
    const bool is_large_bitmap = (bg_mode == 6u && engine == 0u && bg_index == 2u);
    const bool ext_bitmap = !is_affine_only && ((bgcnt & (1u << 7u)) != 0u);
    const bool direct_color = ext_bitmap && ((bgcnt & (1u << 2u)) != 0u);

    std::uint32_t width = 128u;
    std::uint32_t height = 128u;
    if (is_large_bitmap) {
        if ((size_code & 1u) == 0u) {
            width = 512u;
            height = 1024u;
        } else {
            width = 1024u;
            height = 512u;
        }
    } else if (ext_bitmap) {
        switch (size_code) {
        case 0u:
            width = 128u;
            height = 128u;
            break;
        case 1u:
            width = 256u;
            height = 256u;
            break;
        case 2u:
            width = 512u;
            height = 256u;
            break;
        default:
            width = 512u;
            height = 512u;
            break;
        }
    } else {
        const std::uint32_t dim = 128u << size_code;
        width = dim;
        height = dim;
    }

    const std::uint32_t char_step_offset =
        (engine == 0u) ? (((dispcnt >> 24u) & 0x07u) * 0x10000u) : 0u;
    const std::uint32_t screen_step_offset =
        (engine == 0u) ? (((dispcnt >> 27u) & 0x07u) * 0x10000u) : 0u;
    const std::uint32_t char_block = static_cast<std::uint32_t>((bgcnt >> 2u) & 0x0Fu);
    const std::uint32_t char_base = vram_base + char_step_offset + char_block * 0x4000u;
    const std::uint32_t screen_base = vram_base + screen_step_offset + screen_block * 0x0800u;
    const std::uint32_t bitmap_base =
        is_large_bitmap ? vram_base : (vram_base + screen_block * 0x4000u);
    const std::uint32_t tiles_per_row = width >> 3u;

    for (std::size_t x = 0u; x < ScreenWidth; ++x) {
        if (prio >= line_prio[x]) {
            continue;
        }

        const std::int32_t tex_x = (row_x + pa * static_cast<std::int32_t>(x)) >> 8;
        const std::int32_t tex_y = (row_y + pc * static_cast<std::int32_t>(x)) >> 8;

        std::uint32_t tx = 0u;
        std::uint32_t ty = 0u;
        if (wrap) {
            tx = static_cast<std::uint32_t>(tex_x) & (width - 1u);
            ty = static_cast<std::uint32_t>(tex_y) & (height - 1u);
        } else {
            if (tex_x < 0 || tex_y < 0 || static_cast<std::uint32_t>(tex_x) >= width ||
                static_cast<std::uint32_t>(tex_y) >= height) {
                continue;
            }
            tx = static_cast<std::uint32_t>(tex_x);
            ty = static_cast<std::uint32_t>(tex_y);
        }

        if (is_large_bitmap) {
            const std::uint8_t color_idx = ReadVram8(bitmap_base + ty * width + tx);
            if (color_idx == 0u) {
                continue;
            }
            line_rgb555[x] =
                ReadPalette16(pal_base + static_cast<std::uint32_t>(color_idx) * 2u);
            line_prio[x] = prio;
        } else if (ext_bitmap) {
            if (direct_color) {
                const std::uint16_t pixel = ReadVram16(bitmap_base + (ty * width + tx) * 2u);
                if ((pixel & 0x8000u) == 0u) {
                    continue;
                }
                line_rgb555[x] = static_cast<std::uint16_t>(pixel & 0x7FFFu);
                line_prio[x] = prio;
            } else {
                const std::uint8_t color_idx = ReadVram8(bitmap_base + ty * width + tx);
                if (color_idx == 0u) {
                    continue;
                }
                line_rgb555[x] =
                    ReadPalette16(pal_base + static_cast<std::uint32_t>(color_idx) * 2u);
                line_prio[x] = prio;
            }
        } else if (is_affine_only) {
            const std::uint32_t tile_x = tx >> 3u;
            const std::uint32_t tile_y = ty >> 3u;
            const std::uint32_t fine_x = tx & 7u;
            const std::uint32_t fine_y = ty & 7u;
            const std::uint32_t tile_num =
                static_cast<std::uint32_t>(ReadVram8(screen_base + tile_y * tiles_per_row + tile_x));
            const std::uint8_t color_idx =
                ReadVram8(char_base + tile_num * 64u + fine_y * 8u + fine_x);
            if (color_idx == 0u) {
                continue;
            }
            line_rgb555[x] =
                ReadPalette16(pal_base + static_cast<std::uint32_t>(color_idx) * 2u);
            line_prio[x] = prio;
        } else {
            // Extended 16-bit tile map entry (256-color tiles with H/V flip).
            const std::uint32_t tile_x = tx >> 3u;
            const std::uint32_t tile_y = ty >> 3u;
            const std::uint32_t fine_x = tx & 7u;
            const std::uint32_t fine_y = ty & 7u;
            const std::uint16_t entry =
                ReadVram16(screen_base + (tile_y * tiles_per_row + tile_x) * 2u);
            const std::uint32_t tile_num = static_cast<std::uint32_t>(entry & 0x03FFu);
            const bool hflip = (entry & (1u << 10u)) != 0u;
            const bool vflip = (entry & (1u << 11u)) != 0u;
            const std::uint32_t px = hflip ? (7u - fine_x) : fine_x;
            const std::uint32_t py = vflip ? (7u - fine_y) : fine_y;
            const std::uint8_t color_idx =
                ReadVram8(char_base + tile_num * 64u + py * 8u + px);
            if (color_idx == 0u) {
                continue;
            }
            line_rgb555[x] =
                ReadPalette16(pal_base + static_cast<std::uint32_t>(color_idx) * 2u);
            line_prio[x] = prio;
        }
    }
}

void Ppu::RenderSprites(std::size_t engine, std::uint16_t y,
                        std::array<std::uint16_t, ScreenWidth>& line_rgb555,
                        std::array<std::uint8_t, ScreenWidth>& line_prio) {
    const EngineState& state = engines_[engine];
    const std::uint32_t dispcnt = state.dispcnt;

    const std::uint32_t oam_base = (engine == 0u) ? 0x000u : 0x400u;
    const std::uint32_t obj_pal_base = (engine == 0u) ? 0x200u : 0x600u;
    const std::uint32_t obj_vram_base = (engine == 0u) ? 0x0640'0000u : 0x0660'0000u;

    const bool tile_1d = (dispcnt & (1u << 4u)) != 0u;
    const bool bmp_2d_wide = (dispcnt & (1u << 5u)) != 0u;
    const bool bmp_1d = (dispcnt & (1u << 6u)) != 0u;
    const std::uint32_t tile_1d_stride = 32u << ((dispcnt >> 20u) & 0x03u);
    const std::uint32_t bmp_1d_stride =
        (engine == 0u && ((dispcnt & (1u << 22u)) != 0u)) ? 256u : 128u;

    std::array<std::uint16_t, ScreenWidth> obj_rgb555{};
    std::array<std::uint8_t, ScreenWidth> obj_prio{};
    obj_prio.fill(4u);

    const std::int32_t scan_y = static_cast<std::int32_t>(y);

    for (std::uint32_t sprite_idx = 0u; sprite_idx < 128u; ++sprite_idx) {
        const std::uint32_t entry_addr = oam_base + sprite_idx * 8u;
        const std::uint16_t attr0 = ReadOam16(entry_addr);
        const std::uint16_t attr1 = ReadOam16(entry_addr + 2u);
        const std::uint16_t attr2 = ReadOam16(entry_addr + 4u);

        const bool rot_scale = (attr0 & (1u << 8u)) != 0u;
        const bool double_or_disable = (attr0 & (1u << 9u)) != 0u;
        if (!rot_scale && double_or_disable) {
            continue;
        }

        const std::uint32_t obj_mode = static_cast<std::uint32_t>((attr0 >> 10u) & 0x03u);
        if (obj_mode == 2u) {
            // OBJ Window does not emit visible pixels directly.
            continue;
        }

        const std::uint32_t shape = static_cast<std::uint32_t>((attr0 >> 14u) & 0x03u);
        if (shape >= 3u) {
            continue;
        }
        const std::uint32_t size = static_cast<std::uint32_t>((attr1 >> 14u) & 0x03u);
        const SpriteDims dims = kSpriteDimsTable[shape][size];
        const std::uint32_t sprite_w = dims.width;
        const std::uint32_t sprite_h = dims.height;

        const std::uint32_t bound_w = (rot_scale && double_or_disable) ? (sprite_w * 2u) : sprite_w;
        const std::uint32_t bound_h = (rot_scale && double_or_disable) ? (sprite_h * 2u) : sprite_h;

        std::int32_t obj_y = static_cast<std::int32_t>(attr0 & 0x00FFu);
        if (obj_y >= static_cast<std::int32_t>(ScreenHeight)) {
            obj_y -= 256;
        }
        if (scan_y < obj_y || scan_y >= obj_y + static_cast<std::int32_t>(bound_h)) {
            continue;
        }

        std::int32_t obj_x = static_cast<std::int32_t>(attr1 & 0x01FFu);
        if (obj_x >= 256) {
            obj_x -= 512;
        }

        const bool is_bitmap = (obj_mode == 3u);
        const bool is_8bpp = (attr0 & (1u << 13u)) != 0u;
        const std::uint32_t tile_num = static_cast<std::uint32_t>(attr2 & 0x03FFu);
        const std::uint8_t prio = static_cast<std::uint8_t>((attr2 >> 10u) & 0x03u);
        const std::uint32_t pal_or_alpha = static_cast<std::uint32_t>((attr2 >> 12u) & 0x0Fu);

        if (is_bitmap && pal_or_alpha == 0u) {
            continue;
        }

        const bool hflip = !rot_scale && ((attr1 & (1u << 12u)) != 0u);
        const bool vflip = !rot_scale && ((attr1 & (1u << 13u)) != 0u);

        std::int32_t aff_pa = 0x100;
        std::int32_t aff_pb = 0;
        std::int32_t aff_pc = 0;
        std::int32_t aff_pd = 0x100;
        if (rot_scale) {
            const std::uint32_t param_idx = static_cast<std::uint32_t>((attr1 >> 9u) & 0x1Fu);
            const std::uint32_t param_base = oam_base + param_idx * 32u;
            aff_pa = static_cast<std::int32_t>(
                static_cast<std::int16_t>(ReadOam16(param_base + 6u)));
            aff_pb = static_cast<std::int32_t>(
                static_cast<std::int16_t>(ReadOam16(param_base + 14u)));
            aff_pc = static_cast<std::int32_t>(
                static_cast<std::int16_t>(ReadOam16(param_base + 22u)));
            aff_pd = static_cast<std::int32_t>(
                static_cast<std::int16_t>(ReadOam16(param_base + 30u)));
        }

        const std::uint32_t local_y = static_cast<std::uint32_t>(scan_y - obj_y);
        const std::int32_t half_bw = static_cast<std::int32_t>(bound_w / 2u);
        const std::int32_t half_bh = static_cast<std::int32_t>(bound_h / 2u);
        const std::int32_t half_sw = static_cast<std::int32_t>(sprite_w / 2u);
        const std::int32_t half_sh = static_cast<std::int32_t>(sprite_h / 2u);
        const std::int32_t aff_dy = static_cast<std::int32_t>(local_y) - half_bh;
        const std::uint32_t tiles_per_row = sprite_w >> 3u;

        for (std::uint32_t local_x = 0u; local_x < bound_w; ++local_x) {
            const std::int32_t screen_x = obj_x + static_cast<std::int32_t>(local_x);
            if (screen_x < 0 || screen_x >= static_cast<std::int32_t>(ScreenWidth)) {
                continue;
            }

            const std::size_t sx = static_cast<std::size_t>(screen_x);
            if (prio >= obj_prio[sx]) {
                continue;
            }

            std::uint32_t src_x = 0u;
            std::uint32_t src_y = 0u;
            if (rot_scale) {
                const std::int32_t aff_dx = static_cast<std::int32_t>(local_x) - half_bw;
                const std::int32_t tx = ((aff_pa * aff_dx + aff_pb * aff_dy) >> 8) + half_sw;
                const std::int32_t ty = ((aff_pc * aff_dx + aff_pd * aff_dy) >> 8) + half_sh;
                if (tx < 0 || ty < 0 || static_cast<std::uint32_t>(tx) >= sprite_w ||
                    static_cast<std::uint32_t>(ty) >= sprite_h) {
                    continue;
                }
                src_x = static_cast<std::uint32_t>(tx);
                src_y = static_cast<std::uint32_t>(ty);
            } else {
                src_x = hflip ? (sprite_w - 1u - local_x) : local_x;
                src_y = vflip ? (sprite_h - 1u - local_y) : local_y;
            }

            if (is_bitmap) {
                std::uint32_t pixel_addr = 0u;
                if (bmp_1d) {
                    pixel_addr = obj_vram_base + tile_num * bmp_1d_stride +
                                 (src_y * sprite_w + src_x) * 2u;
                } else {
                    const std::uint32_t tex_w = bmp_2d_wide ? 256u : 128u;
                    const std::uint32_t x_tile = bmp_2d_wide ? (tile_num & 0x1Fu) : (tile_num & 0x0Fu);
                    const std::uint32_t y_tile = bmp_2d_wide ? (tile_num >> 5u) : (tile_num >> 4u);
                    pixel_addr = obj_vram_base +
                                 ((y_tile * 8u + src_y) * tex_w + (x_tile * 8u + src_x)) * 2u;
                }
                const std::uint16_t pixel = ReadVram16(pixel_addr);
                if ((pixel & 0x8000u) == 0u) {
                    continue;
                }
                obj_rgb555[sx] = static_cast<std::uint16_t>(pixel & 0x7FFFu);
                obj_prio[sx] = prio;
            } else {
                const std::uint32_t tile_x = src_x >> 3u;
                const std::uint32_t tile_y = src_y >> 3u;
                const std::uint32_t fine_x = src_x & 7u;
                const std::uint32_t fine_y = src_y & 7u;

                if (is_8bpp) {
                    std::uint32_t tile_addr = 0u;
                    if (tile_1d) {
                        tile_addr = obj_vram_base + tile_num * tile_1d_stride +
                                    (tile_y * tiles_per_row + tile_x) * 64u;
                    } else {
                        tile_addr = obj_vram_base +
                                    ((tile_num & 0x03FEu) + tile_y * 32u + tile_x * 2u) * 32u;
                    }
                    const std::uint8_t color_idx = ReadVram8(tile_addr + fine_y * 8u + fine_x);
                    if (color_idx == 0u) {
                        continue;
                    }
                    obj_rgb555[sx] =
                        ReadPalette16(obj_pal_base + static_cast<std::uint32_t>(color_idx) * 2u);
                    obj_prio[sx] = prio;
                } else {
                    std::uint32_t tile_addr = 0u;
                    if (tile_1d) {
                        tile_addr = obj_vram_base + tile_num * tile_1d_stride +
                                    (tile_y * tiles_per_row + tile_x) * 32u;
                    } else {
                        tile_addr = obj_vram_base + (tile_num + tile_y * 32u + tile_x) * 32u;
                    }
                    const std::uint8_t byte_val =
                        ReadVram8(tile_addr + fine_y * 4u + (fine_x >> 1u));
                    const std::uint8_t color_idx =
                        ((fine_x & 1u) != 0u) ? static_cast<std::uint8_t>(byte_val >> 4u)
                                              : static_cast<std::uint8_t>(byte_val & 0x0Fu);
                    if (color_idx == 0u) {
                        continue;
                    }
                    obj_rgb555[sx] = ReadPalette16(
                        obj_pal_base +
                        (pal_or_alpha * 16u + static_cast<std::uint32_t>(color_idx)) * 2u);
                    obj_prio[sx] = prio;
                }
            }
        }
    }

    // Composite winning OBJ pixels over BG pixels (OBJ beats BG on equal priority).
    for (std::size_t x = 0u; x < ScreenWidth; ++x) {
        if (obj_prio[x] < 4u && obj_prio[x] <= line_prio[x]) {
            line_rgb555[x] = obj_rgb555[x];
            line_prio[x] = obj_prio[x];
        }
    }
}

std::uint32_t Ppu::Rgb555ToRgba8888(std::uint16_t rgb555, std::uint16_t master_bright) {
    const std::uint32_t r5 = static_cast<std::uint32_t>(rgb555 & 0x1Fu);
    const std::uint32_t g5 = static_cast<std::uint32_t>((rgb555 >> 5u) & 0x1Fu);
    const std::uint32_t b5 = static_cast<std::uint32_t>((rgb555 >> 10u) & 0x1Fu);

    std::uint32_t r8 = (r5 << 3u) | (r5 >> 2u);
    std::uint32_t g8 = (g5 << 3u) | (g5 >> 2u);
    std::uint32_t b8 = (b5 << 3u) | (b5 >> 2u);

    const std::uint32_t mode = static_cast<std::uint32_t>((master_bright >> 14u) & 0x03u);
    const std::uint32_t factor =
        std::min<std::uint32_t>(static_cast<std::uint32_t>(master_bright & 0x1Fu), 16u);

    if (mode == 1u && factor > 0u) {
        // Brighten toward white.
        r8 += ((255u - r8) * factor) / 16u;
        g8 += ((255u - g8) * factor) / 16u;
        b8 += ((255u - b8) * factor) / 16u;
    } else if (mode == 2u && factor > 0u) {
        // Darken toward black.
        r8 -= (r8 * factor) / 16u;
        g8 -= (g8 * factor) / 16u;
        b8 -= (b8 * factor) / 16u;
    }

    return 0xFF00'0000u | (b8 << 16u) | (g8 << 8u) | r8;
}

void Ppu::FinalizeFrame() {
    const bool engine_a_on_top = (powcnt1_ & (1u << 15u)) != 0u;
    const std::vector<std::uint32_t>& top_src = engine_a_on_top ? engine_a_frame_ : engine_b_frame_;
    const std::vector<std::uint32_t>& bottom_src =
        engine_a_on_top ? engine_b_frame_ : engine_a_frame_;

    std::copy(top_src.begin(), top_src.end(), top_screen_.begin());
    std::copy(bottom_src.begin(), bottom_src.end(), bottom_screen_.begin());

    constexpr std::ptrdiff_t kScreenPixels =
        static_cast<std::ptrdiff_t>(ScreenWidth * ScreenHeight);
    std::copy(top_screen_.begin(), top_screen_.end(), combined_video_.begin());
    std::copy(bottom_screen_.begin(), bottom_screen_.end(),
              combined_video_.begin() + kScreenPixels);
}

} // namespace Emulation::Ds
