// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

#include "emulation/handheld_common/types.h"

namespace Emulation::Ctr {

enum class SegmentKind : std::uint8_t {
    Code,
    Rodata,
    Data,
};

using AccessKind = Emulation::Handheld::AccessKind;

enum class LoadErrorKind : std::uint8_t {
    None,
    EmptyImage,
    TruncatedHeader,
    InvalidMagic,
    UnsupportedHeaderSize,
    UnsupportedRelocationHeaderSize,
    UnsupportedVersion,
    UnsupportedFlags,
    InvalidCodeSize,
    InvalidBssSize,
    ImageTooLarge,
    TruncatedRelocationHeaders,
    TruncatedSegment,
    TruncatedRelocationTable,
    InvalidRelocationOffset,
    TrailingData,
    EncryptedImage,
    MissingExHeader,
    MissingExeFsCode,
    DecompressionFailed,
    SegmentOverlap,
};

struct LoadError {
    LoadErrorKind kind = LoadErrorKind::None;
    std::string detail;

    [[nodiscard]] bool Ok() const {
        return kind == LoadErrorKind::None;
    }
};

enum class MemoryErrorKind : std::uint8_t {
    None,
    Unmapped,
    PermissionDenied,
    Misaligned,
    AddressOverflow,
};

struct MemoryError {
    MemoryErrorKind kind = MemoryErrorKind::None;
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
    InvalidSvc,
    Breakpoint,
};

struct ExecutionError {
    ExecutionErrorKind kind = ExecutionErrorKind::None;
    std::uint32_t pc = 0;
    std::uint32_t info = 0;
    MemoryError memory{};

    [[nodiscard]] bool Ok() const {
        return kind == ExecutionErrorKind::None;
    }
};

} // namespace Emulation::Ctr
