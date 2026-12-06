// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

#include "emulation/ds/types.h"
#include "emulation/handheld_common/types.h"

namespace Emulation::Ds {

using AccessKind = Emulation::Handheld::AccessKind;

enum class LoadErrorKind : std::uint8_t {
    None,
    EmptyImage,
    TruncatedHeader,
    ImageTooLarge,
    InvalidPayloadFileRange,
    InvalidPayloadAddress,
    InvalidEntryPoint,
    OverlappingPayloads,
};

struct LoadError {
    LoadErrorKind kind = LoadErrorKind::None;
    CpuId cpu = CpuId::Arm9;
    std::string detail;

    [[nodiscard]] bool Ok() const {
        return kind == LoadErrorKind::None;
    }
};

enum class MemoryErrorKind : std::uint8_t {
    None,
    Unmapped,
    Misaligned,
    AddressOverflow,
};

struct MemoryError {
    MemoryErrorKind kind = MemoryErrorKind::None;
    CpuId cpu = CpuId::Arm9;
    AccessKind access = AccessKind::Read;
    std::uint32_t address = 0;
    std::uint32_t size = 0;

    [[nodiscard]] bool Ok() const {
        return kind == MemoryErrorKind::None;
    }
};

enum class ExecutionErrorKind : std::uint8_t {
    None,
    MemoryFault,
    UndefinedInstruction,
    UnpredictableInstruction,
    DecodeError,
    NoExecuteFault,
    Breakpoint,
};

struct ExecutionError {
    ExecutionErrorKind kind = ExecutionErrorKind::None;
    CpuId cpu = CpuId::Arm9;
    std::uint32_t pc = 0;
    std::uint32_t info = 0;
    MemoryError memory{};

    [[nodiscard]] bool Ok() const {
        return kind == ExecutionErrorKind::None;
    }
};

} // namespace Emulation::Ds
