// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

namespace Emulation::Ctr {

// Citra-aligned 3DS hardware & timing constants (Old 3DS base profile).
inline constexpr std::uint64_t Arm11ClockHz = 268'111'856ULL;
inline constexpr std::size_t TopScreenWidth = 400;
inline constexpr std::size_t TopScreenHeight = 240;
inline constexpr std::size_t BottomScreenWidth = 320;
inline constexpr std::size_t BottomScreenHeight = 240;
inline constexpr std::size_t CombinedWidth = 400;
inline constexpr std::size_t CombinedHeight = TopScreenHeight + BottomScreenHeight; // 480
inline constexpr double FrameRateHz = 268'111'856.0 / 4'481'134.0;                  // ~59.8312 Hz
inline constexpr std::uint64_t TicksPerFrame = 4'481'134ULL;
inline constexpr std::uint32_t AudioRateHz = 32'728;

// Citra-aligned 3DS virtual memory map constants.
inline constexpr std::uint32_t PageBits = 12;
inline constexpr std::uint32_t PageSize = 1u << PageBits;
inline constexpr std::uint32_t PageMask = PageSize - 1u;
inline constexpr std::size_t PageTableNumEntries = std::size_t{1} << (32u - PageBits);

inline constexpr std::uint32_t ProcessImageVAddr = 0x0010'0000u;
inline constexpr std::uint32_t ProcessImageMaxSize = 0x03F0'0000u;
inline constexpr std::uint32_t HeapVAddr = 0x0800'0000u;
inline constexpr std::uint32_t HeapMaxSize = 0x0800'0000u;
inline constexpr std::uint32_t StackAreaVAddr = 0x0FFE'0000u;
inline constexpr std::uint32_t StackAreaSize = 0x0002'0000u; // 128 KiB default main thread stack
inline constexpr std::uint32_t StackTopVAddr = StackAreaVAddr + StackAreaSize;
inline constexpr std::uint32_t LinearHeapVAddr = 0x1400'0000u;
inline constexpr std::uint32_t LinearHeapMaxSize = 0x0800'0000u;
inline constexpr std::uint32_t SharedMemoryAreaVAddr = 0x1000'0000u;
inline constexpr std::uint32_t VramVAddr = 0x1F00'0000u;
inline constexpr std::uint32_t VramSize = 0x0060'0000u; // 6 MiB
inline constexpr std::uint32_t VramPAddr = 0x1800'0000u;
inline constexpr std::uint32_t FcramPAddr = 0x2000'0000u;
inline constexpr std::uint32_t FcramSize = 0x0800'0000u; // 128 MiB O3DS
inline constexpr std::uint32_t DspRamVAddr = 0x1FF0'0000u;
inline constexpr std::uint32_t ConfigMemVAddr = 0x1FF8'0000u;
inline constexpr std::uint32_t ConfigMemSize = PageSize;
inline constexpr std::uint32_t SharedPageVAddr = 0x1FF8'1000u;
inline constexpr std::uint32_t SharedPageSize = PageSize;
inline constexpr std::uint32_t TlsAreaVAddr = 0x1FF8'2000u;
inline constexpr std::uint32_t TlsEntrySize = 0x200u;
inline constexpr std::uint32_t IpcCmdBuffOffset = 0x80u;
inline constexpr std::uint32_t IpcCmdBuffWords = 64u;

// Maximum mapped size for 3DSX/NCCH initial image segments (64 MiB safety cap).
inline constexpr std::uint64_t MaxLoadedImageBytes = 64ULL * 1024ULL * 1024ULL;

// Citra-style 32-bit Horizon/3DS kernel ResultCode.
struct ResultCode {
    std::uint32_t raw = 0;

    constexpr ResultCode() = default;
    constexpr explicit ResultCode(std::uint32_t v) : raw(v) {}
    constexpr ResultCode(std::uint32_t description, std::uint32_t module, std::uint32_t summary,
                         std::uint32_t level)
        : raw((description & 0x3FFu) | ((module & 0xFFu) << 10) | ((summary & 0x3Fu) << 21) |
              ((level & 0x1Fu) << 27)) {}

    [[nodiscard]] constexpr bool IsSuccess() const {
        return (raw & 0x8000'0000u) == 0;
    }
    [[nodiscard]] constexpr bool IsError() const {
        return !IsSuccess();
    }
    [[nodiscard]] constexpr std::uint32_t Description() const {
        return raw & 0x3FFu;
    }
    [[nodiscard]] constexpr std::uint32_t Module() const {
        return (raw >> 10) & 0xFFu;
    }
    [[nodiscard]] constexpr std::uint32_t Summary() const {
        return (raw >> 21) & 0x3Fu;
    }
    [[nodiscard]] constexpr std::uint32_t Level() const {
        return (raw >> 27) & 0x1Fu;
    }

    constexpr bool operator==(const ResultCode&) const = default;
};

inline constexpr ResultCode ResultSuccess{0u};
// Standard Horizon/3DS kernel error codes (matching Citra's kernel/errors.h).
inline constexpr ResultCode ErrInvalidHandle{0xD8E0'07F7u};
inline constexpr ResultCode ErrInvalidAddress{0xD8E0'07F5u};
inline constexpr ResultCode ErrInvalidCombination{0xD900'07EEu};
inline constexpr ResultCode ErrInvalidSize{0xE0E0'1BF5u};
inline constexpr ResultCode ErrInvalidEnumValue{0xD8E0'07EDu};
inline constexpr ResultCode ErrOutOfMemory{0xD860'07F2u};
inline constexpr ResultCode ErrNotFound{0xD880'07FAu};
inline constexpr ResultCode ErrTimeout{0x0940'1BFEu};
inline constexpr ResultCode ErrInvalidMemoryPermissions{0xD8E0'07F6u};
inline constexpr ResultCode ErrMaxHandles{0xD860'07F3u};

// 3DS HID button bitmask (matches libctru / Citra HID::PadState).
inline constexpr std::uint32_t KeyA = 1u << 0;
inline constexpr std::uint32_t KeyB = 1u << 1;
inline constexpr std::uint32_t KeySelect = 1u << 2;
inline constexpr std::uint32_t KeyStart = 1u << 3;
inline constexpr std::uint32_t KeyDRight = 1u << 4;
inline constexpr std::uint32_t KeyDLeft = 1u << 5;
inline constexpr std::uint32_t KeyDUp = 1u << 6;
inline constexpr std::uint32_t KeyDDown = 1u << 7;
inline constexpr std::uint32_t KeyR = 1u << 8;
inline constexpr std::uint32_t KeyL = 1u << 9;
inline constexpr std::uint32_t KeyX = 1u << 10;
inline constexpr std::uint32_t KeyY = 1u << 11;
inline constexpr std::uint32_t KeyZL = 1u << 14;
inline constexpr std::uint32_t KeyZR = 1u << 15;
inline constexpr std::uint32_t KeyTouch = 1u << 20;

struct InputState {
    std::uint32_t buttons = 0;
    std::int16_t circle_pad_x = 0; // -156..+156
    std::int16_t circle_pad_y = 0; // -156..+156
    std::uint16_t touch_x = 0;     // 0..319
    std::uint16_t touch_y = 0;     // 0..239
    bool touch_pressed = false;
    float slider_3d = 0.0f;
};

enum class StopReason : std::uint8_t {
    ConditionMet,
    BudgetExhausted,
    ProcessExited,
    GuestBreak,
};

struct RunOutcome {
    std::size_t steps = 0;
    StopReason reason = StopReason::BudgetExhausted;
};

enum class ImageFormat : std::uint8_t {
    Unknown,
    ThreeDsx,
    Ncch,
    Ncsd,
};

} // namespace Emulation::Ctr
