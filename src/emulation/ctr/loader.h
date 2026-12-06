// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "emulation/ctr/error.h"
#include "emulation/ctr/memory.h"
#include "emulation/ctr/types.h"

namespace Emulation::Ctr {

struct LoadedSegment {
    SegmentKind kind = SegmentKind::Code;
    std::uint32_t base_vaddr = 0;
    std::uint32_t mapped_size = 0; // Page-aligned mapped size
    PagePermission permission = PagePermission::Read;
    std::vector<std::uint8_t> data; // Zero-padded to mapped_size (includes BSS)
};

struct LoadedProgram {
    ImageFormat format = ImageFormat::Unknown;
    std::uint32_t entry_point = ProcessImageVAddr;
    std::uint32_t stack_size = StackAreaSize;
    std::uint64_t program_id = 0;
    std::string title;
    std::vector<LoadedSegment> segments;
};

struct ImageMetadata {
    ImageFormat format = ImageFormat::Unknown;
    std::optional<std::uint64_t> program_id;
    std::string internal_title;
};

// Detects container format from raw bytes without loading.
[[nodiscard]] ImageFormat DetectImageFormat(std::span<const std::uint8_t> image);

// Lightweight metadata probe for library indexing without loading the full image into RAM.
// For NCSD images, `read_at(offset, dst)` is invoked to read the first NCCH partition header.
[[nodiscard]] ImageMetadata ProbeImageMetadata(
    std::span<const std::uint8_t> header_bytes, std::uint64_t file_size,
    const std::function<std::size_t(std::uint64_t offset, std::span<std::uint8_t> dst)>&
        read_at = {});

// Loads a 3DSX homebrew executable (including full absolute & relative relocations)
// or an unencrypted NCSD/NCCH image (including ExHeader & reverse-LZSS `.code` decompression).
[[nodiscard]] bool LoadProgram(std::span<const std::uint8_t> image, LoadedProgram& out,
                               LoadError& error);

// Reverse-LZSS (BLZ) decompressor used by 3DS NCCH `.code` binaries.
[[nodiscard]] bool DecompressBlz(std::span<const std::uint8_t> compressed,
                                 std::vector<std::uint8_t>& out);

} // namespace Emulation::Ctr
