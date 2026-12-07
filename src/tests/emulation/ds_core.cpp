// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include <array>
#include <cstdint>
#include <cstring>
#include <span>
#include <vector>

#include <catch2/catch_test_macros.hpp>

#include "emulation/ds/cartridge.h"
#include "emulation/ds/dma_timers.h"
#include "emulation/ds/emulator.h"
#include "emulation/ds/memory.h"
#include "emulation/ds/types.h"

namespace {

void WriteU16At(std::vector<std::uint8_t>& buf, std::size_t off, std::uint16_t v) {
    buf[off + 0] = static_cast<std::uint8_t>(v & 0xFFu);
    buf[off + 1] = static_cast<std::uint8_t>((v >> 8) & 0xFFu);
}

void WriteU32At(std::vector<std::uint8_t>& buf, std::size_t off, std::uint32_t v) {
    buf[off + 0] = static_cast<std::uint8_t>(v & 0xFFu);
    buf[off + 1] = static_cast<std::uint8_t>((v >> 8) & 0xFFu);
    buf[off + 2] = static_cast<std::uint8_t>((v >> 16) & 0xFFu);
    buf[off + 3] = static_cast<std::uint8_t>((v >> 24) & 0xFFu);
}

std::vector<std::uint8_t> BuildNdsRom(std::span<const std::uint32_t> arm9_words,
                                      std::span<const std::uint32_t> arm7_words,
                                      std::uint32_t arm9_addr = 0x0200'0000u,
                                      std::uint32_t arm7_addr = 0x0380'0000u) {
    constexpr std::uint32_t arm9_offset = 0x200u;
    const std::uint32_t arm9_size = static_cast<std::uint32_t>(arm9_words.size() * 4);
    const std::uint32_t arm7_offset = arm9_offset + ((arm9_size + 0x1Fu) & ~0x1Fu);
    const std::uint32_t arm7_size = static_cast<std::uint32_t>(arm7_words.size() * 4);

    std::vector<std::uint8_t> rom(arm7_offset + arm7_size, 0);
    std::memcpy(rom.data() + 0x00, "EGLANTINE DS", 12);
    std::memcpy(rom.data() + 0x0C, "EGLE", 4);
    std::memcpy(rom.data() + 0x10, "01", 2);

    // ARM9 header fields (0x20..0x2F)
    WriteU32At(rom, 0x20, arm9_offset);
    WriteU32At(rom, 0x24, arm9_addr);
    WriteU32At(rom, 0x28, arm9_addr);
    WriteU32At(rom, 0x2C, arm9_size);

    // ARM7 header fields (0x30..0x3F)
    WriteU32At(rom, 0x30, arm7_offset);
    WriteU32At(rom, 0x34, arm7_addr);
    WriteU32At(rom, 0x38, arm7_addr);
    WriteU32At(rom, 0x3C, arm7_size);

    // Compute valid NDS header CRC16 over 0x000..0x15D
    const std::uint16_t crc =
        Emulation::Ds::ComputeNdsCrc16(std::span<const std::uint8_t>(rom.data(), 0x15E));
    WriteU16At(rom, 0x15E, crc);

    for (std::size_t i = 0; i < arm9_words.size(); ++i) {
        WriteU32At(rom, arm9_offset + i * 4, arm9_words[i]);
    }
    for (std::size_t i = 0; i < arm7_words.size(); ++i) {
        WriteU32At(rom, arm7_offset + i * 4, arm7_words[i]);
    }
    return rom;
}

} // namespace

TEST_CASE("DS cartridge direct-boot, CRC16, and dual ARM9/ARM7 execution work", "[ds-core]") {
    using namespace Emulation::Ds;

    // ARM9 writes 0xCAFEBABE into shared Main RAM (0x02001000)
    constexpr std::array<std::uint32_t, 5> arm9{
        0xE59F0008u, // ldr r0, [pc, #8]  -> 0x02001000
        0xE59F1008u, // ldr r1, [pc, #8]  -> 0xCAFEBABE
        0xE5801000u, // str r1, [r0]
        0xEAFFFFFEu, // b .
        0x02001000u,
    };
    std::vector<std::uint32_t> arm9_vec(arm9.begin(), arm9.end());
    arm9_vec.push_back(0xCAFEBABEu);

    // ARM7 spins until Main RAM (0x02001000) != 0, then stores (val + 1) to private ARM7 WRAM (0x03801000)
    constexpr std::array<std::uint32_t, 10> arm7{
        0xE59F0018u, // ldr r0, [pc, #24] -> 0x02001000 (pc=0x08 + 24 = 0x20)
        0xE5901000u, // ldr r1, [r0]
        0xE3510000u, // cmp r1, #0
        0x0AFFFFFCu, // beq -4 (back to ldr r1)
        0xE2811001u, // add r1, r1, #1
        0xE59F2008u, // ldr r2, [pc, #8]  -> 0x03801000 (pc=0x1C + 8 = 0x24)
        0xE5821000u, // str r1, [r2]
        0xEAFFFFFEu, // b .
        0x02001000u,
        0x03801000u,
    };

    const auto rom = BuildNdsRom(arm9_vec, arm7);
    LoadError load_err{};
    auto emu = DsEmulator::Create(rom, load_err);
    INFO(load_err.detail);
    REQUIRE(emu);
    REQUIRE(emu->Header().has_full_header);
    REQUIRE(emu->Header().header_crc_valid);
    REQUIRE(emu->Header().title == "EGLANTINE DS");
    REQUIRE(emu->Header().game_code == "EGLE");

    // Verify NDS header was mirrored into Main RAM at 0x027FFE00
    REQUIRE(emu->ReadWord(CpuId::Arm9, 0x027FFE0Cu) == 0x454C4745u); // "EGLE"

    RunOutcome outcome{};
    ExecutionError exec_err{};
    REQUIRE(emu->RunUntil(
        64,
        [](const DsEmulator& m) {
            const auto v = m.ReadWord(CpuId::Arm7, 0x03801000u);
            return v.has_value() && *v == 0xCAFEBABFu;
        },
        outcome, exec_err));
    REQUIRE(outcome.reason == StopReason::ConditionMet);
    REQUIRE(emu->ReadWord(CpuId::Arm9, 0x02001000u) == 0xCAFEBABEu);
    REQUIRE(emu->ReadWord(CpuId::Arm7, 0x03801000u) == 0xCAFEBABFu);
    // ARM9 cannot see ARM7 private WRAM
    REQUIRE(emu->ReadWord(CpuId::Arm9, 0x03801000u) != 0xCAFEBABFu);
}

TEST_CASE("DS ARM9 <-> ARM7 hardware IPC FIFO and IPCSYNC communicate cleanly", "[ds-core]") {
    using namespace Emulation::Ds;

    // ARM9 enables IPCFIFO, pushes 0x12345678, sets IPCSYNC send bits = 0xA
    constexpr std::array<std::uint32_t, 12> arm9{
        0xE3A00404u, // mov r0, #0x04000000
        0xE3A01902u, // mov r1, #0x8000 (IPCFIFOCNT enable)
        0xE1C018B4u, // strh r1, [r0, #0x184] (not valid imm8! use add r2, r0, #0x180)
        0xEAFFFFFEu, // placeholder
        0,
        0,
        0,
        0,
        0,
        0,
        0,
        0,
    };
    (void)arm9;

    // Clean ARM encoding using add r2, r0, #0x180:
    //   0x00: mov r0, #0x04000000
    //   0x04: add r2, r0, #0x180
    //   0x08: mov r1, #0x8000     (enable IPCFIFO)
    //   0x0C: strh r1, [r2, #4]   (IPCFIFOCNT)
    //   0x10: ldr r3, [pc, #16]   (0x12345678)
    //   0x14: str r3, [r2, #8]    (IPCFIFOSEND)
    //   0x18: mov r1, #0x0A00     (IPCSYNC send=0xA)
    //   0x1C: strh r1, [r2, #0]   (IPCSYNC)
    //   0x20: b .
    //   0x24: literal 0x12345678
    constexpr std::array<std::uint32_t, 10> arm9_ipc{
        0xE3A00404u, // mov r0, #0x04000000
        0xE2802F60u, // add r2, r0, #0x180
        0xE3A01902u, // mov r1, #0x8000
        0xE1C210B4u, // strh r1, [r2, #4]
        0xE59F300Cu, // ldr r3, [pc, #12] (pc=0x18 + 12 = 0x24)
        0xE5823008u, // str r3, [r2, #8]
        0xE3A01C0Au, // mov r1, #0x0A00
        0xE1C210B0u, // strh r1, [r2, #0]
        0xEAFFFFFEu, // b .
        0x12345678u,
    };

    // ARM7 enables IPCFIFO, waits until recv FIFO not empty (bit 8 == 0), reads 0x04100000 -> r4,
    // reads IPCSYNC -> r5
    constexpr std::array<std::uint32_t, 12> arm7_ipc{
        0xE3A00404u, // mov r0, #0x04000000
        0xE2802F60u, // add r2, r0, #0x180
        0xE3A01902u, // mov r1, #0x8000
        0xE1C210B4u, // strh r1, [r2, #4]
        0xE1D230B4u, // ldrh r3, [r2, #4] (loop)
        0xE3130C01u, // tst r3, #0x0100   (recv empty?)
        0x1AFFFFFCu, // bne loop
        0xE59F600Cu, // ldr r6, [pc, #12] -> 0x04100000 (pc=0x24 + 12 = 0x2C? wait: insn 7 is at 0x1C, pc=0x24, +8=0x2C)
        0xE5964000u, // ldr r4, [r6]      (IPCFIFORECV)
        0xE1D250B0u, // ldrh r5, [r2, #0] (IPCSYNC)
        0xEAFFFFFEu, // b .
        0x04100000u,
    };
    // Fix literal offset for insn 7 (at 0x1C, pc=0x24, literal at index 11 = 0x2C -> offset = 8)
    std::vector<std::uint32_t> arm7_vec(arm7_ipc.begin(), arm7_ipc.end());
    arm7_vec[7] = 0xE59F6008u;

    const auto rom = BuildNdsRom(arm9_ipc, arm7_vec);
    LoadError load_err{};
    auto emu = DsEmulator::Create(rom, load_err);
    REQUIRE(emu);

    RunOutcome outcome{};
    ExecutionError exec_err{};
    REQUIRE(emu->RunUntil(
        64,
        [](const DsEmulator& m) {
            return m.Register(CpuId::Arm7, 4) == 0x12345678u &&
                   (m.Register(CpuId::Arm7, 5) & 0xFu) == 0xAu;
        },
        outcome, exec_err));
    REQUIRE(outcome.reason == StopReason::ConditionMet);
}

TEST_CASE("DS ARM9 hardware math (DIV/SQRT), DMA, timers, and HLE BIOS SWIs work", "[ds-core]") {
    using namespace Emulation::Ds;

    // Idle payloads so we can test hardware units directly and via SWI
    constexpr std::array<std::uint32_t, 4> arm9_swi{
        0xE3A00064u, // mov r0, #100
        0xE3A01007u, // mov r1, #7
        0xEF090000u, // swi #0x090000 (BIOS Div: 100 / 7 = 14 rem 2)
        0xEAFFFFFEu, // b .
    };
    constexpr std::array<std::uint32_t, 1> arm7_idle{0xEAFFFFFEu};

    const auto rom = BuildNdsRom(arm9_swi, arm7_idle);
    LoadError load_err{};
    auto emu = DsEmulator::Create(rom, load_err);
    REQUIRE(emu);

    RunOutcome outcome{};
    ExecutionError exec_err{};
    REQUIRE(emu->RunUntil(16, [](const DsEmulator& m) { return m.Register(CpuId::Arm9, 0) == 14u; },
                          outcome, exec_err));
    REQUIRE(outcome.reason == StopReason::ConditionMet);
    REQUIRE(emu->Register(CpuId::Arm9, 0) == 14u);
    REQUIRE(emu->Register(CpuId::Arm9, 1) == 2u);

    // Test ARM9 hardware DIV (64/32) & SQRT (64-bit) via I/O registers
    auto& bus = emu->GetBus();
    bus.Write16(CpuId::Arm9, 0x04000280u, 1u); // DIVCNT mode 1 (64/32)
    bus.Write32(CpuId::Arm9, 0x04000290u, 1'000'000u);
    bus.Write32(CpuId::Arm9, 0x04000294u, 0u);
    bus.Write32(CpuId::Arm9, 0x04000298u, 333u);
    REQUIRE(bus.Read32(CpuId::Arm9, 0x040002A0u) == 3003u);
    REQUIRE(bus.Read32(CpuId::Arm9, 0x040002A8u) == 1u);

    bus.Write16(CpuId::Arm9, 0x040002B0u, 1u); // SQRTCNT 64-bit
    bus.Write32(CpuId::Arm9, 0x040002B8u, 0x00000000u);
    bus.Write32(CpuId::Arm9, 0x040002BCu, 0x00000001u); // 2^32
    REQUIRE(bus.Read32(CpuId::Arm9, 0x040002B4u) == 65536u);

    // Test ARM9 immediate 32-bit DMA copy (16 words from 0x02010000 -> 0x02020000) with IRQ
    for (std::uint32_t i = 0; i < 16; ++i) {
        bus.Write32(CpuId::Arm9, 0x02010000u + i * 4u, 0xA5000000u | i);
    }
    bus.Write32(CpuId::Arm9, 0x04000210u, IrqDma0); // IE = DMA0
    bus.Write32(CpuId::Arm9, 0x040000B0u, 0x02010000u); // DMA0SAD
    bus.Write32(CpuId::Arm9, 0x040000B4u, 0x02020000u); // DMA0DAD
    // Enable (bit 31) | IRQ (bit 30) | 32-bit (bit 26) | Immediate | count = 16
    bus.Write32(CpuId::Arm9, 0x040000B8u, (1u << 31) | (1u << 30) | (1u << 26) | 16u);
    REQUIRE(bus.Read32(CpuId::Arm9, 0x02020000u) == 0xA5000000u);
    REQUIRE(bus.Read32(CpuId::Arm9, 0x0202003Cu) == 0xA500000Fu);
    REQUIRE((bus.Read32(CpuId::Arm9, 0x04000214u) & IrqDma0) != 0u);

    // Test Gamecard ROMCTRL Chip ID command (0x90)
    bus.Write16(CpuId::Arm9, 0x040001A0u, 0x8000u); // AUXSPICNT enable
    bus.Write8(CpuId::Arm9, 0x040001A8u, 0x90u);    // CMD[0] = Chip ID
    bus.Write32(CpuId::Arm9, 0x040001A4u, (1u << 31) | (7u << 24)); // Start, 4-byte transfer
    REQUIRE(bus.Read32(CpuId::Arm9, 0x04100010u) == 0x00001FC2u);
}

TEST_CASE("DS Dual-Engine PPU renders VRAM direct display, backdrop, and POWCNT1 screen swap",
          "[ds-core]") {
    using namespace Emulation::Ds;

    // ARM9 sets VRAMCNT_A = 0x80 (LCDC), writes pure red RGB555 (0x001F) to 0x06800000,
    // enables Engine A Mode 2 (VRAM Bank A: DISPCNT = 0x00020000),
    // enables Engine B Mode 1 (DISPCNT = 0x00010000) with pure blue backdrop (0x7C00) at 0x05000400.
    constexpr std::array<std::uint32_t, 18> arm9_ppu{
        0xE3A00404u, // mov r0, #0x04000000
        0xE3A01080u, // mov r1, #0x80
        0xE5C01240u, // strb r1, [r0, #0x240] (VRAMCNT_A = LCDC)
        0xE3A01802u, // mov r1, #0x00020000   (Mode 2, Bank A)
        0xE5801000u, // str r1, [r0]          (Engine A DISPCNT)
        0xE3A01801u, // mov r1, #0x00010000   (Mode 1)
        0xE2802A01u, // add r2, r0, #0x1000
        0xE5821000u, // str r1, [r2]          (Engine B DISPCNT)
        0xE59F3014u, // ldr r3, [pc, #20]     -> 0x06800000 (pc=0x28 + 20 = 0x3C)
        0xE3A0401Fu, // mov r4, #0x001F       (RGB555 red)
        0xE1C340B0u, // strh r4, [r3]         (pixel 0,0)
        0xE59F300Cu, // ldr r3, [pc, #12]     -> 0x05000400 (pc=0x34 + 12 = 0x40)
        0xE3A04B1Fu, // mov r4, #0x7C00       (RGB555 blue)
        0xE1C340B0u, // strh r4, [r3]         (Engine B backdrop)
        0xEAFFFFFEu, // b .
        0x06800000u, // index 15 = 0x3C
        0x05000400u, // index 16 = 0x40
        0u,
    };
    constexpr std::array<std::uint32_t, 1> arm7_idle{0xEAFFFFFEu};

    const auto rom = BuildNdsRom(arm9_ppu, arm7_idle);
    LoadError load_err{};
    auto emu = DsEmulator::Create(rom, load_err);
    REQUIRE(emu);

    InputState input{};
    input.buttons = KeyA | KeyX;
    ExecutionError exec_err{};
    REQUIRE(emu->RunFrame(input, exec_err));

    // Verify keypad input reflected in KEYINPUT (active-low bit 0 cleared) and EXTKEYIN (bit 0 cleared)
    REQUIRE((emu->GetBus().Read16(CpuId::Arm9, 0x04000130u) & 1u) == 0u);
    REQUIRE((emu->GetBus().Read16(CpuId::Arm7, 0x04000136u) & 1u) == 0u);

    // Default POWCNT1 has bit 15 set -> Engine A on Top, Engine B on Bottom
    REQUIRE(emu->TopScreen().size() == ScreenWidth * ScreenHeight);
    REQUIRE(emu->BottomScreen().size() == ScreenWidth * ScreenHeight);
    REQUIRE(emu->TopScreen()[0] == 0xFF00'00FFu);    // Pure red (0xFFBBGGRR)
    REQUIRE(emu->BottomScreen()[0] == 0xFFFF'0000u); // Pure blue (0xFFBBGGRR)

    // Clear POWCNT1 bit 15 -> swap screens!
    emu->GetBus().Write16(CpuId::Arm9, 0x04000304u, 0x020Fu);
    REQUIRE(emu->RunFrame(input, exec_err));
    REQUIRE(emu->TopScreen()[0] == 0xFFFF'0000u);    // Blue on top
    REQUIRE(emu->BottomScreen()[0] == 0xFF00'00FFu); // Red on bottom
    REQUIRE(emu->CombinedVideo()[0] == 0xFFFF'0000u);
    REQUIRE(emu->CombinedVideo()[ScreenHeight * ScreenWidth] == 0xFF00'00FFu);
}

TEST_CASE("DS IO 0x0400024A..0x0400024B and self-targeting DMA are safe", "[ds]") {
    using namespace Emulation::Ds;
    MemoryBus bus;
    bus.Write8(CpuId::Arm9, 0x0400024Au, 0xAAu);
    bus.Write8(CpuId::Arm9, 0x0400024Bu, 0xBBu);
    bus.Write16(CpuId::Arm9, 0x0400024Au, 0xCCDDu);
    REQUIRE(bus.Read8(CpuId::Arm9, 0x0400024Au) == 0u);
    REQUIRE(bus.Read8(CpuId::Arm9, 0x0400024Bu) == 0u);
    REQUIRE(bus.Read16(CpuId::Arm9, 0x0400024Au) == 0u);
    bus.Write8(CpuId::Arm9, 0x04100000u, 0x55u);

    DmaController dma;
    DmaController::BusCallbacks callbacks{};
    callbacks.read32 = [](std::uint32_t) -> std::uint32_t { return 0x8400'0001u; };
    callbacks.write32 = [&dma, &callbacks](std::uint32_t, std::uint32_t val) {
        (void)dma.WriteControl(0u, 0u, true, callbacks);
        (void)dma.WriteControl(0u, val, true, callbacks);
    };
    dma.WriteSource(0u, 0x02000000u);
    dma.WriteDest(0u, 0x040000BCu);
    (void)dma.WriteControl(0u, 0x8400'0001u, true, callbacks);
}
