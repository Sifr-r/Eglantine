// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <cstddef>
#include <cstdint>

namespace Emulation::Ds {

// Nintendo DS hardware clock and display constants.
inline constexpr std::uint32_t Arm7ClockHz = 33'513'982u;
inline constexpr std::uint32_t Arm9ClockHz = Arm7ClockHz * 2u; // 67,027,964 Hz
inline constexpr std::size_t ScreenWidth = 256;
inline constexpr std::size_t ScreenHeight = 192;
inline constexpr std::size_t CombinedWidth = ScreenWidth;
inline constexpr std::size_t CombinedHeight = ScreenHeight * 2; // 384 (Top + Bottom)

inline constexpr std::uint16_t VisibleScanlines = 192;
inline constexpr std::uint16_t ScanlinesPerFrame = 263;
inline constexpr std::uint32_t HdrawCyclesArm7 = 1606;
inline constexpr std::uint32_t HblankCyclesArm7 = 524;
inline constexpr std::uint32_t CyclesPerScanlineArm7 = HdrawCyclesArm7 + HblankCyclesArm7; // 2130
inline constexpr std::uint32_t CyclesPerFrameArm7 =
    CyclesPerScanlineArm7 * static_cast<std::uint32_t>(ScanlinesPerFrame); // 560,190
inline constexpr double FrameRateHz =
    static_cast<double>(Arm7ClockHz) / static_cast<double>(CyclesPerFrameArm7); // ~59.8261 Hz
inline constexpr std::uint32_t AudioRateHz = 32'768;

// Nintendo DS memory sizes and base addresses.
inline constexpr std::uint32_t MainRamBase = 0x0200'0000u;
inline constexpr std::uint32_t MainRamSize = 4u * 1024u * 1024u; // 4 MiB
inline constexpr std::uint32_t MainRamMask = MainRamSize - 1u;
inline constexpr std::uint32_t HeaderMirrorAddr = 0x023F'FE00u; // Mirrored at 0x027FFE00

inline constexpr std::uint32_t SharedWramBase = 0x0300'0000u;
inline constexpr std::uint32_t SharedWramSize = 32u * 1024u; // 32 KiB (two 16 KiB halves)
inline constexpr std::uint32_t Arm7WramBase = 0x0380'0000u;
inline constexpr std::uint32_t Arm7WramSize = 64u * 1024u; // 64 KiB
inline constexpr std::uint32_t Arm7WramMask = Arm7WramSize - 1u;

inline constexpr std::uint32_t ItcmSize = 32u * 1024u;
inline constexpr std::uint32_t DtcmSize = 16u * 1024u;
inline constexpr std::uint32_t DefaultDtcmBase = 0x0B00'0000u;

inline constexpr std::uint32_t PaletteRamSize = 2u * 1024u; // 1 KiB Engine A + 1 KiB Engine B
inline constexpr std::uint32_t OamSize = 2u * 1024u;        // 1 KiB Engine A + 1 KiB Engine B
inline constexpr std::size_t VramBankASize = 128u * 1024u;
inline constexpr std::size_t VramBankBSize = 128u * 1024u;
inline constexpr std::size_t VramBankCSize = 128u * 1024u;
inline constexpr std::size_t VramBankDSize = 128u * 1024u;
inline constexpr std::size_t VramBankESize = 64u * 1024u;
inline constexpr std::size_t VramBankFSize = 16u * 1024u;
inline constexpr std::size_t VramBankGSize = 16u * 1024u;
inline constexpr std::size_t VramBankHSize = 32u * 1024u;
inline constexpr std::size_t VramBankISize = 16u * 1024u;
inline constexpr std::size_t TotalVramSize = VramBankASize + VramBankBSize + VramBankCSize +
                                             VramBankDSize + VramBankESize + VramBankFSize +
                                             VramBankGSize + VramBankHSize + VramBankISize;

inline constexpr std::size_t MaxRomBytes = 512ULL * 1024ULL * 1024ULL;
inline constexpr std::size_t MaxSaveBytes = 8ULL * 1024ULL * 1024ULL;

enum class CpuId : std::uint8_t {
    Arm9 = 0,
    Arm7 = 1,
};

// DS Keypad bits (active-low in hardware KEYINPUT/EXTKEYIN, active-high in InputState).
inline constexpr std::uint32_t KeyA = 1u << 0;
inline constexpr std::uint32_t KeyB = 1u << 1;
inline constexpr std::uint32_t KeySelect = 1u << 2;
inline constexpr std::uint32_t KeyStart = 1u << 3;
inline constexpr std::uint32_t KeyRight = 1u << 4;
inline constexpr std::uint32_t KeyLeft = 1u << 5;
inline constexpr std::uint32_t KeyUp = 1u << 6;
inline constexpr std::uint32_t KeyDown = 1u << 7;
inline constexpr std::uint32_t KeyR = 1u << 8;
inline constexpr std::uint32_t KeyL = 1u << 9;
inline constexpr std::uint32_t KeyX = 1u << 10;
inline constexpr std::uint32_t KeyY = 1u << 11;
inline constexpr std::uint32_t KeyLidClosed = 1u << 12;

// DS Interrupt flag bitmasks (IE / IF).
inline constexpr std::uint32_t IrqVBlank = 1u << 0;
inline constexpr std::uint32_t IrqHBlank = 1u << 1;
inline constexpr std::uint32_t IrqVCount = 1u << 2;
inline constexpr std::uint32_t IrqTimer0 = 1u << 3;
inline constexpr std::uint32_t IrqTimer1 = 1u << 4;
inline constexpr std::uint32_t IrqTimer2 = 1u << 5;
inline constexpr std::uint32_t IrqTimer3 = 1u << 6;
inline constexpr std::uint32_t IrqRtc = 1u << 7;
inline constexpr std::uint32_t IrqDma0 = 1u << 8;
inline constexpr std::uint32_t IrqDma1 = 1u << 9;
inline constexpr std::uint32_t IrqDma2 = 1u << 10;
inline constexpr std::uint32_t IrqDma3 = 1u << 11;
inline constexpr std::uint32_t IrqKeypad = 1u << 12;
inline constexpr std::uint32_t IrqGbaSlot = 1u << 13;
inline constexpr std::uint32_t IrqIpcSync = 1u << 16;
inline constexpr std::uint32_t IrqIpcSendEmpty = 1u << 17;
inline constexpr std::uint32_t IrqIpcRecvNotEmpty = 1u << 18;
inline constexpr std::uint32_t IrqGameCardData = 1u << 19;
inline constexpr std::uint32_t IrqGameCardIreq = 1u << 20;
inline constexpr std::uint32_t IrqGeometryFifo = 1u << 21;

struct InputState {
    std::uint32_t buttons = 0;
    std::uint16_t touch_x = 0; // 0..255
    std::uint16_t touch_y = 0; // 0..191
    bool touch_pressed = false;
};

enum class StopReason : std::uint8_t {
    ConditionMet,
    BudgetExhausted,
};

struct RunOutcome {
    std::size_t steps = 0;
    StopReason reason = StopReason::BudgetExhausted;
};

} // namespace Emulation::Ds
