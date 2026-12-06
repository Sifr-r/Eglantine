// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include "emulation/ctr/loader.h"
#include "emulation/handheld_common/endian.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace Emulation::Ctr {
namespace {

constexpr std::size_t kThreeDsxStandardHeaderSize = 32;
constexpr std::size_t kThreeDsxExtendedHeaderSize = 44;
constexpr std::size_t kThreeDsxRelocHeaderSize = 8;
constexpr std::size_t kThreeDsxSegmentCount = 3;

constexpr std::size_t kNcsdHeaderSize = 0x200;
constexpr std::size_t kNcsdPartitionTableOffset = 0x120;
constexpr std::uint64_t kDefaultMediaUnitSize = 0x200ULL;

constexpr std::size_t kNcchHeaderSize = 0x200;
constexpr std::size_t kNcchMagicOffset = 0x100;
constexpr std::size_t kNcchProgramIdOffset = 0x118;
constexpr std::size_t kNcchExHeaderSizeOffset = 0x180;
constexpr std::size_t kNcchFlagsUnitSizeOffset = 0x18E;
constexpr std::size_t kNcchFlagsBitmaskOffset = 0x18F;
constexpr std::uint8_t kNcchFlagNoCrypto = 0x04u;
constexpr std::size_t kNcchExeFsOffsetField = 0x1A0;
constexpr std::size_t kNcchExeFsSizeField = 0x1A4;

constexpr std::size_t kExHeaderOffset = 0x200;
constexpr std::size_t kExHeaderMinSize = 0x400;
constexpr std::size_t kExHeaderTitleOffset = 0x200;
constexpr std::size_t kExHeaderTitleLength = 8;
constexpr std::size_t kExHeaderFlagsOffset = 0x20D;
constexpr std::uint8_t kExHeaderFlagCompressCode = 0x01u;
constexpr std::size_t kExHeaderTextAddrOffset = 0x210;
constexpr std::size_t kExHeaderTextPagesOffset = 0x214;
constexpr std::size_t kExHeaderTextSizeOffset = 0x218;
constexpr std::size_t kExHeaderStackSizeOffset = 0x21C;
constexpr std::size_t kExHeaderRoAddrOffset = 0x220;
constexpr std::size_t kExHeaderRoPagesOffset = 0x224;
constexpr std::size_t kExHeaderRoSizeOffset = 0x228;
constexpr std::size_t kExHeaderDataAddrOffset = 0x230;
constexpr std::size_t kExHeaderDataPagesOffset = 0x234;
constexpr std::size_t kExHeaderDataSizeOffset = 0x238;
constexpr std::size_t kExHeaderBssSizeOffset = 0x23C;

constexpr std::size_t kExeFsHeaderSize = 0x200;
constexpr std::size_t kExeFsMaxFiles = 10;
constexpr std::size_t kExeFsEntrySize = 16;

struct ThreeDsxRelocHeader {
    std::uint32_t abs_count = 0;
    std::uint32_t rel_count = 0;
};

[[nodiscard]] bool SetError(LoadError& error, LoadErrorKind kind, std::string detail) {
    error.kind = kind;
    error.detail = std::move(detail);
    return false;
}

[[nodiscard]] bool HasMagicAt(std::span<const std::uint8_t> data, std::size_t offset,
                              const char (&magic)[5]) {
    if (offset > data.size() || (data.size() - offset) < 4u) {
        return false;
    }
    return data[offset + 0u] == static_cast<std::uint8_t>(magic[0]) &&
           data[offset + 1u] == static_cast<std::uint8_t>(magic[1]) &&
           data[offset + 2u] == static_cast<std::uint8_t>(magic[2]) &&
           data[offset + 3u] == static_cast<std::uint8_t>(magic[3]);
}

[[nodiscard]] std::uint16_t ReadU16Le(std::span<const std::uint8_t> data, std::size_t offset) {
    return Emulation::Handheld::ReadLe16(data, offset);
}

[[nodiscard]] std::uint32_t ReadU32Le(std::span<const std::uint8_t> data, std::size_t offset) {
    return Emulation::Handheld::ReadLe32(data, offset);
}

[[nodiscard]] std::uint64_t ReadU64Le(std::span<const std::uint8_t> data, std::size_t offset) {
    return Emulation::Handheld::ReadLe64(data, offset);
}

void WriteU32Le(std::span<std::uint8_t> data, std::size_t offset, std::uint32_t value) {
    Emulation::Handheld::WriteLe32(data, offset, value);
}

[[nodiscard]] std::string ExtractSanitizedAscii(std::span<const std::uint8_t> data,
                                                std::size_t offset, std::size_t max_len) {
    if (offset >= data.size()) {
        return {};
    }
    const std::size_t avail = std::min(max_len, data.size() - offset);
    std::string out;
    out.reserve(avail);
    for (std::size_t i = 0u; i < avail; ++i) {
        const std::uint8_t ch = data[offset + i];
        if (ch == 0u) {
            break;
        }
        if (ch >= 0x20u && ch <= 0x7Eu) {
            out.push_back(static_cast<char>(ch));
        }
    }
    while (!out.empty() && out.back() == ' ') {
        out.pop_back();
    }
    return out;
}

void ExtractNcchMetadata(std::span<const std::uint8_t> ncch,
                         std::optional<std::uint64_t>& program_id, std::string& internal_title) {
    if (ncch.size() < kNcchHeaderSize) {
        return;
    }
    const std::uint64_t pid = ReadU64Le(ncch, kNcchProgramIdOffset);
    if (pid != 0u) {
        program_id = pid;
    }
    const bool no_crypto = (ncch[kNcchFlagsBitmaskOffset] & kNcchFlagNoCrypto) != 0u;
    const std::uint32_t exheader_size = ReadU32Le(ncch, kNcchExHeaderSizeOffset);
    if (no_crypto && exheader_size >= kNcchHeaderSize &&
        ncch.size() >= kExHeaderTitleOffset + kExHeaderTitleLength) {
        internal_title = ExtractSanitizedAscii(ncch, kExHeaderTitleOffset, kExHeaderTitleLength);
    }
}

[[nodiscard]] constexpr std::uint64_t AlignUpU64(std::uint64_t value, std::uint64_t alignment) {
    if (value == 0ULL) {
        return 0ULL;
    }
    const std::uint64_t remainder = value % alignment;
    return remainder == 0ULL ? value : (value + (alignment - remainder));
}

[[nodiscard]] std::uint32_t Translate3dsxAddress(std::uint32_t offset, std::uint32_t code_base,
                                                 std::uint32_t rodata_base,
                                                 std::uint32_t data_base,
                                                 std::uint32_t aligned_code_size,
                                                 std::uint32_t aligned_rodata_size) {
    if (offset < aligned_code_size) {
        return code_base + offset;
    }
    const std::uint64_t rodata_end =
        static_cast<std::uint64_t>(aligned_code_size) + static_cast<std::uint64_t>(aligned_rodata_size);
    if (static_cast<std::uint64_t>(offset) < rodata_end) {
        return rodata_base + (offset - aligned_code_size);
    }
    return data_base + (offset - static_cast<std::uint32_t>(rodata_end));
}

[[nodiscard]] bool Apply3dsxRelocationTable(std::span<const std::uint8_t> image,
                                            std::size_t& cursor, std::uint32_t entry_count,
                                            bool is_relative, LoadedSegment& segment,
                                            std::uint32_t code_base, std::uint32_t rodata_base,
                                            std::uint32_t data_base,
                                            std::uint32_t aligned_code_size,
                                            std::uint32_t aligned_rodata_size, LoadError& error) {
    const std::uint64_t table_bytes = static_cast<std::uint64_t>(entry_count) * 4ULL;
    if (table_bytes > static_cast<std::uint64_t>(image.size() - cursor)) {
        return SetError(error, LoadErrorKind::TruncatedRelocationTable,
                        "3DSX relocation table extends past end of image");
    }

    std::uint64_t byte_offset = 0ULL;
    const std::uint64_t seg_size = static_cast<std::uint64_t>(segment.data.size());

    for (std::uint32_t i = 0; i < entry_count; ++i) {
        const std::uint16_t skip_words = ReadU16Le(image, cursor);
        const std::uint16_t patch_words = ReadU16Le(image, cursor + 2u);
        cursor += 4u;

        byte_offset += static_cast<std::uint64_t>(skip_words) * 4ULL;
        if (byte_offset > seg_size) {
            return SetError(error, LoadErrorKind::InvalidRelocationOffset,
                            "3DSX relocation skip exceeds segment bounds");
        }

        const std::uint64_t patch_bytes = static_cast<std::uint64_t>(patch_words) * 4ULL;
        if (patch_bytes > seg_size - byte_offset) {
            return SetError(error, LoadErrorKind::InvalidRelocationOffset,
                            "3DSX relocation patch range exceeds segment bounds");
        }

        for (std::uint16_t p = 0; p < patch_words; ++p) {
            const std::size_t pos = static_cast<std::size_t>(byte_offset);
            const std::uint32_t raw_word = ReadU32Le(segment.data, pos);
            const std::uint32_t sub_type = raw_word >> 28;
            const std::uint32_t rel_offset = raw_word & 0x0FFF'FFFFu;

            const std::uint32_t target_vaddr =
                Translate3dsxAddress(rel_offset, code_base, rodata_base, data_base,
                                     aligned_code_size, aligned_rodata_size);
            const std::uint32_t current_word_vaddr =
                segment.base_vaddr + static_cast<std::uint32_t>(byte_offset);

            std::uint32_t patched_word = 0;
            if (!is_relative) {
                if (sub_type != 0u) {
                    return SetError(error, LoadErrorKind::InvalidRelocationOffset,
                                    "Unsupported 3DSX absolute relocation subtype");
                }
                patched_word = target_vaddr;
            } else {
                const std::uint32_t delta = target_vaddr - current_word_vaddr;
                if (sub_type == 0u) {
                    patched_word = delta;
                } else if (sub_type == 1u) {
                    patched_word = delta & 0x7FFF'FFFFu;
                } else {
                    return SetError(error, LoadErrorKind::InvalidRelocationOffset,
                                    "Unsupported 3DSX relative relocation subtype");
                }
            }

            WriteU32Le(segment.data, pos, patched_word);
            byte_offset += 4ULL;
        }
    }

    return true;
}

[[nodiscard]] bool LoadThreeDsx(std::span<const std::uint8_t> image, LoadedProgram& out,
                                LoadError& error) {
    if (image.size() < kThreeDsxStandardHeaderSize) {
        return SetError(error, LoadErrorKind::TruncatedHeader,
                        "3DSX image is smaller than the 32-byte header");
    }

    const std::uint16_t header_size = ReadU16Le(image, 4u);
    if (header_size != kThreeDsxStandardHeaderSize && header_size != kThreeDsxExtendedHeaderSize) {
        return SetError(error, LoadErrorKind::UnsupportedHeaderSize,
                        "3DSX header_size must be 32 or 44 bytes");
    }
    if (image.size() < static_cast<std::size_t>(header_size)) {
        return SetError(error, LoadErrorKind::TruncatedHeader,
                        "3DSX image is smaller than declared header_size");
    }

    const std::uint16_t reloc_header_size = ReadU16Le(image, 6u);
    if (reloc_header_size != kThreeDsxRelocHeaderSize) {
        return SetError(error, LoadErrorKind::UnsupportedRelocationHeaderSize,
                        "3DSX reloc_header_size must be 8 bytes");
    }

    const std::uint32_t format_version = ReadU32Le(image, 8u);
    if (format_version != 0u) {
        return SetError(error, LoadErrorKind::UnsupportedVersion,
                        "3DSX format version must be 0");
    }

    const std::uint32_t flags = ReadU32Le(image, 12u);
    if (flags != 0u) {
        return SetError(error, LoadErrorKind::UnsupportedFlags,
                        "3DSX flags must be 0");
    }

    const std::uint32_t code_size = ReadU32Le(image, 16u);
    const std::uint32_t rodata_size = ReadU32Le(image, 20u);
    const std::uint32_t data_size = ReadU32Le(image, 24u);
    const std::uint32_t bss_size = ReadU32Le(image, 28u);

    if (code_size < 4u) {
        return SetError(error, LoadErrorKind::InvalidCodeSize,
                        "3DSX code segment must be at least 4 bytes");
    }
    if (bss_size > data_size) {
        return SetError(error, LoadErrorKind::InvalidBssSize,
                        "3DSX bss_size cannot exceed data_size");
    }

    const std::uint32_t initialized_data_size = data_size - bss_size;

    const std::uint64_t aligned_code_u64 = AlignUpU64(code_size, PageSize);
    const std::uint64_t aligned_rodata_u64 = AlignUpU64(rodata_size, PageSize);
    const std::uint64_t aligned_data_u64 = AlignUpU64(data_size, PageSize);
    const std::uint64_t total_mapped = aligned_code_u64 + aligned_rodata_u64 + aligned_data_u64;

    if (total_mapped > MaxLoadedImageBytes) {
        return SetError(error, LoadErrorKind::ImageTooLarge,
                        "3DSX mapped image exceeds maximum allowed size");
    }

    std::size_t cursor = static_cast<std::size_t>(header_size);
    const std::size_t reloc_headers_bytes = kThreeDsxSegmentCount * kThreeDsxRelocHeaderSize;
    if (reloc_headers_bytes > image.size() - cursor) {
        return SetError(error, LoadErrorKind::TruncatedRelocationHeaders,
                        "3DSX image truncated while reading relocation headers");
    }

    std::array<ThreeDsxRelocHeader, kThreeDsxSegmentCount> reloc_headers{};
    for (std::size_t i = 0; i < kThreeDsxSegmentCount; ++i) {
        reloc_headers[i].abs_count = ReadU32Le(image, cursor);
        reloc_headers[i].rel_count = ReadU32Le(image, cursor + 4u);
        cursor += kThreeDsxRelocHeaderSize;
    }

    if (static_cast<std::size_t>(code_size) > image.size() - cursor) {
        return SetError(error, LoadErrorKind::TruncatedSegment,
                        "3DSX image truncated inside code segment");
    }
    const std::span<const std::uint8_t> code_payload = image.subspan(cursor, code_size);
    cursor += code_size;

    if (static_cast<std::size_t>(rodata_size) > image.size() - cursor) {
        return SetError(error, LoadErrorKind::TruncatedSegment,
                        "3DSX image truncated inside rodata segment");
    }
    const std::span<const std::uint8_t> rodata_payload = image.subspan(cursor, rodata_size);
    cursor += rodata_size;

    if (static_cast<std::size_t>(initialized_data_size) > image.size() - cursor) {
        return SetError(error, LoadErrorKind::TruncatedSegment,
                        "3DSX image truncated inside data segment");
    }
    const std::span<const std::uint8_t> data_payload =
        image.subspan(cursor, initialized_data_size);
    cursor += initialized_data_size;

    const std::uint32_t aligned_code_size = static_cast<std::uint32_t>(aligned_code_u64);
    const std::uint32_t aligned_rodata_size = static_cast<std::uint32_t>(aligned_rodata_u64);
    const std::uint32_t aligned_data_size = static_cast<std::uint32_t>(aligned_data_u64);

    const std::uint32_t code_base = ProcessImageVAddr;
    const std::uint32_t rodata_base = code_base + aligned_code_size;
    const std::uint32_t data_base = rodata_base + aligned_rodata_size;

    LoadedProgram program{};
    program.format = ImageFormat::ThreeDsx;
    program.entry_point = ProcessImageVAddr;
    program.stack_size = StackAreaSize;
    program.segments.resize(kThreeDsxSegmentCount);

    program.segments[0].kind = SegmentKind::Code;
    program.segments[0].base_vaddr = code_base;
    program.segments[0].mapped_size = aligned_code_size;
    program.segments[0].permission = PagePermission::ReadExecute;
    program.segments[0].data.assign(aligned_code_size, 0u);
    std::copy(code_payload.begin(), code_payload.end(), program.segments[0].data.begin());

    program.segments[1].kind = SegmentKind::Rodata;
    program.segments[1].base_vaddr = rodata_base;
    program.segments[1].mapped_size = aligned_rodata_size;
    program.segments[1].permission = PagePermission::Read;
    program.segments[1].data.assign(aligned_rodata_size, 0u);
    std::copy(rodata_payload.begin(), rodata_payload.end(), program.segments[1].data.begin());

    program.segments[2].kind = SegmentKind::Data;
    program.segments[2].base_vaddr = data_base;
    program.segments[2].mapped_size = aligned_data_size;
    program.segments[2].permission = PagePermission::ReadWrite;
    program.segments[2].data.assign(aligned_data_size, 0u);
    std::copy(data_payload.begin(), data_payload.end(), program.segments[2].data.begin());

    for (std::size_t seg_idx = 0; seg_idx < kThreeDsxSegmentCount; ++seg_idx) {
        if (reloc_headers[seg_idx].abs_count > 0u) {
            if (!Apply3dsxRelocationTable(image, cursor, reloc_headers[seg_idx].abs_count, false,
                                          program.segments[seg_idx], code_base, rodata_base,
                                          data_base, aligned_code_size, aligned_rodata_size,
                                          error)) {
                return false;
            }
        }
        if (reloc_headers[seg_idx].rel_count > 0u) {
            if (!Apply3dsxRelocationTable(image, cursor, reloc_headers[seg_idx].rel_count, true,
                                          program.segments[seg_idx], code_base, rodata_base,
                                          data_base, aligned_code_size, aligned_rodata_size,
                                          error)) {
                return false;
            }
        }
    }

    if (header_size == kThreeDsxStandardHeaderSize && cursor != image.size()) {
        return SetError(error, LoadErrorKind::TrailingData,
                        "Standard 3DSX image contains unexpected trailing bytes");
    }

    out = std::move(program);
    return true;
}

[[nodiscard]] bool IsExeFsCodeEntry(std::span<const std::uint8_t> entry_name) {
    static constexpr std::array<std::uint8_t, 8> kCodeName = {
        '.', 'c', 'o', 'd', 'e', '\0', '\0', '\0',
    };
    return entry_name.size() == kCodeName.size() &&
           std::equal(kCodeName.begin(), kCodeName.end(), entry_name.begin());
}

[[nodiscard]] bool LoadNcch(std::span<const std::uint8_t> ncch, ImageFormat format,
                            LoadedProgram& out, LoadError& error) {
    if (ncch.size() < kNcchHeaderSize) {
        return SetError(error, LoadErrorKind::TruncatedHeader,
                        "NCCH image is smaller than the 0x200-byte header");
    }
    if (!HasMagicAt(ncch, kNcchMagicOffset, "NCCH")) {
        return SetError(error, LoadErrorKind::InvalidMagic,
                        "NCCH partition does not have valid NCCH magic");
    }

    const std::uint8_t flag_bitmask = ncch[kNcchFlagsBitmaskOffset];
    if ((flag_bitmask & kNcchFlagNoCrypto) == 0u) {
        return SetError(error, LoadErrorKind::EncryptedImage,
                        "NCCH image is encrypted (NoCrypto flag is not set); decrypt image first");
    }

    const std::uint8_t unit_shift = ncch[kNcchFlagsUnitSizeOffset];
    if (unit_shift > 12u) {
        return SetError(error, LoadErrorKind::UnsupportedFlags,
                        "NCCH media unit shift flag is out of supported range");
    }
    const std::uint64_t media_unit = kDefaultMediaUnitSize << unit_shift;

    const std::uint64_t program_id = ReadU64Le(ncch, kNcchProgramIdOffset);
    const std::uint32_t exheader_size = ReadU32Le(ncch, kNcchExHeaderSizeOffset);
    const std::uint32_t exefs_offset_units = ReadU32Le(ncch, kNcchExeFsOffsetField);
    const std::uint32_t exefs_size_units = ReadU32Le(ncch, kNcchExeFsSizeField);

    if (exheader_size < kExHeaderMinSize || ncch.size() < kExHeaderOffset + kExHeaderMinSize) {
        return SetError(error, LoadErrorKind::MissingExHeader,
                        "NCCH image is missing a valid 0x400-byte ExHeader");
    }

    std::size_t title_len = 0;
    while (title_len < kExHeaderTitleLength && ncch[kExHeaderTitleOffset + title_len] != 0u) {
        ++title_len;
    }
    std::string title(reinterpret_cast<const char*>(ncch.data() + kExHeaderTitleOffset), title_len);

    const bool compress_exefs_code =
        (ncch[kExHeaderFlagsOffset] & kExHeaderFlagCompressCode) != 0u;

    const std::uint32_t text_addr = ReadU32Le(ncch, kExHeaderTextAddrOffset);
    const std::uint32_t text_pages = ReadU32Le(ncch, kExHeaderTextPagesOffset);
    const std::uint32_t text_size = ReadU32Le(ncch, kExHeaderTextSizeOffset);
    const std::uint32_t stack_size = ReadU32Le(ncch, kExHeaderStackSizeOffset);

    const std::uint32_t ro_addr = ReadU32Le(ncch, kExHeaderRoAddrOffset);
    const std::uint32_t ro_pages = ReadU32Le(ncch, kExHeaderRoPagesOffset);
    const std::uint32_t ro_size = ReadU32Le(ncch, kExHeaderRoSizeOffset);

    const std::uint32_t data_addr = ReadU32Le(ncch, kExHeaderDataAddrOffset);
    const std::uint32_t data_pages = ReadU32Le(ncch, kExHeaderDataPagesOffset);
    const std::uint32_t data_size = ReadU32Le(ncch, kExHeaderDataSizeOffset);
    const std::uint32_t bss_size = ReadU32Le(ncch, kExHeaderBssSizeOffset);

    if (text_size == 0u && text_pages == 0u) {
        return SetError(error, LoadErrorKind::InvalidCodeSize,
                        "NCCH ExHeader defines an empty text segment");
    }

    const std::uint64_t exefs_offset =
        static_cast<std::uint64_t>(exefs_offset_units) * media_unit;
    const std::uint64_t exefs_size = static_cast<std::uint64_t>(exefs_size_units) * media_unit;

    if (exefs_offset_units == 0u || exefs_size < kExeFsHeaderSize) {
        return SetError(error, LoadErrorKind::MissingExeFsCode,
                        "NCCH image does not contain a valid ExeFS region");
    }
    if (exefs_offset > ncch.size() || exefs_size > static_cast<std::uint64_t>(ncch.size()) - exefs_offset) {
        return SetError(error, LoadErrorKind::TruncatedSegment,
                        "NCCH ExeFS region extends past end of image");
    }

    const std::span<const std::uint8_t> exefs =
        ncch.subspan(static_cast<std::size_t>(exefs_offset), static_cast<std::size_t>(exefs_size));

    bool found_code = false;
    std::uint32_t code_file_offset = 0;
    std::uint32_t code_file_size = 0;

    for (std::size_t entry_idx = 0; entry_idx < kExeFsMaxFiles; ++entry_idx) {
        const std::size_t entry_base = entry_idx * kExeFsEntrySize;
        if (IsExeFsCodeEntry(exefs.subspan(entry_base, 8u))) {
            code_file_offset = ReadU32Le(exefs, entry_base + 8u);
            code_file_size = ReadU32Le(exefs, entry_base + 12u);
            found_code = true;
            break;
        }
    }

    if (!found_code || code_file_size == 0u) {
        return SetError(error, LoadErrorKind::MissingExeFsCode,
                        "NCCH ExeFS header does not contain a non-empty .code entry");
    }

    const std::uint64_t code_data_start =
        static_cast<std::uint64_t>(kExeFsHeaderSize) + static_cast<std::uint64_t>(code_file_offset);
    if (code_data_start > exefs.size() ||
        static_cast<std::uint64_t>(code_file_size) >
            static_cast<std::uint64_t>(exefs.size()) - code_data_start) {
        return SetError(error, LoadErrorKind::TruncatedSegment,
                        "NCCH ExeFS .code payload extends past end of ExeFS");
    }

    const std::span<const std::uint8_t> raw_code =
        exefs.subspan(static_cast<std::size_t>(code_data_start), code_file_size);

    std::vector<std::uint8_t> decompressed_code;
    std::span<const std::uint8_t> code_bytes = raw_code;

    if (compress_exefs_code) {
        if (!DecompressBlz(raw_code, decompressed_code)) {
            return SetError(error, LoadErrorKind::DecompressionFailed,
                            "Failed to decompress BLZ-compressed ExeFS .code binary");
        }
        code_bytes = decompressed_code;
    } else if (raw_code.size() > MaxLoadedImageBytes) {
        return SetError(error, LoadErrorKind::ImageTooLarge,
                        "NCCH ExeFS .code binary exceeds maximum allowed size");
    }

    const std::uint64_t text_mapped_u64 =
        std::max(static_cast<std::uint64_t>(text_pages) * PageSize, AlignUpU64(text_size, PageSize));
    const std::uint64_t ro_mapped_u64 =
        std::max(static_cast<std::uint64_t>(ro_pages) * PageSize, AlignUpU64(ro_size, PageSize));
    const std::uint64_t data_init_mapped_u64 =
        std::max(static_cast<std::uint64_t>(data_pages) * PageSize, AlignUpU64(data_size, PageSize));
    const std::uint64_t bss_aligned_u64 = AlignUpU64(bss_size, PageSize);
    const std::uint64_t data_mapped_u64 = data_init_mapped_u64 + bss_aligned_u64;

    const std::uint64_t total_mapped = text_mapped_u64 + ro_mapped_u64 + data_mapped_u64;
    if (total_mapped > MaxLoadedImageBytes) {
        return SetError(error, LoadErrorKind::ImageTooLarge,
                        "NCCH mapped segments exceed maximum allowed size");
    }

    const auto validate_segment_range = [&](std::uint32_t addr, std::uint64_t mapped_size,
                                            const char* name) -> bool {
        if (mapped_size == 0ULL) {
            return true;
        }
        if ((addr & PageMask) != 0u) {
            return SetError(error, LoadErrorKind::SegmentOverlap,
                            std::string("NCCH ") + name + " segment address is not page-aligned");
        }
        if (static_cast<std::uint64_t>(addr) + mapped_size > 0x1'0000'0000ULL) {
            return SetError(error, LoadErrorKind::ImageTooLarge,
                            std::string("NCCH ") + name + " segment overflows 32-bit address space");
        }
        return true;
    };

    if (!validate_segment_range(text_addr, text_mapped_u64, "text") ||
        !validate_segment_range(ro_addr, ro_mapped_u64, "rodata") ||
        !validate_segment_range(data_addr, data_mapped_u64, "data")) {
        return false;
    }

    if (static_cast<std::uint64_t>(text_size) > code_bytes.size()) {
        return SetError(error, LoadErrorKind::TruncatedSegment,
                        "NCCH .code binary is smaller than ExHeader text size");
    }

    const std::uint64_t ro_file_offset = text_mapped_u64;
    if (ro_size > 0u &&
        (ro_file_offset > code_bytes.size() ||
         static_cast<std::uint64_t>(ro_size) > code_bytes.size() - ro_file_offset)) {
        return SetError(error, LoadErrorKind::TruncatedSegment,
                        "NCCH .code binary is truncated inside rodata segment");
    }

    const std::uint64_t data_file_offset = text_mapped_u64 + ro_mapped_u64;
    if (data_size > 0u &&
        (data_file_offset > code_bytes.size() ||
         static_cast<std::uint64_t>(data_size) > code_bytes.size() - data_file_offset)) {
        return SetError(error, LoadErrorKind::TruncatedSegment,
                        "NCCH .code binary is truncated inside data segment");
    }

    LoadedProgram program{};
    program.format = format;
    program.entry_point = text_addr;
    program.stack_size = (stack_size != 0u) ? stack_size : StackAreaSize;
    program.program_id = program_id;
    program.title = std::move(title);
    program.segments.resize(3u);

    program.segments[0].kind = SegmentKind::Code;
    program.segments[0].base_vaddr = text_addr;
    program.segments[0].mapped_size = static_cast<std::uint32_t>(text_mapped_u64);
    program.segments[0].permission = PagePermission::ReadExecute;
    program.segments[0].data.assign(static_cast<std::size_t>(text_mapped_u64), 0u);
    {
        const std::size_t copy_len =
            std::min(static_cast<std::size_t>(text_mapped_u64), code_bytes.size());
        std::copy_n(code_bytes.begin(), copy_len, program.segments[0].data.begin());
    }

    program.segments[1].kind = SegmentKind::Rodata;
    program.segments[1].base_vaddr = ro_addr;
    program.segments[1].mapped_size = static_cast<std::uint32_t>(ro_mapped_u64);
    program.segments[1].permission = PagePermission::Read;
    program.segments[1].data.assign(static_cast<std::size_t>(ro_mapped_u64), 0u);
    if (ro_mapped_u64 > 0ULL && ro_file_offset < code_bytes.size()) {
        const std::size_t avail = code_bytes.size() - static_cast<std::size_t>(ro_file_offset);
        const std::size_t copy_len = std::min(static_cast<std::size_t>(ro_mapped_u64), avail);
        std::copy_n(code_bytes.begin() + static_cast<std::ptrdiff_t>(ro_file_offset), copy_len,
                    program.segments[1].data.begin());
    }

    program.segments[2].kind = SegmentKind::Data;
    program.segments[2].base_vaddr = data_addr;
    program.segments[2].mapped_size = static_cast<std::uint32_t>(data_mapped_u64);
    program.segments[2].permission = PagePermission::ReadWrite;
    program.segments[2].data.assign(static_cast<std::size_t>(data_mapped_u64), 0u);
    if (data_init_mapped_u64 > 0ULL && data_file_offset < code_bytes.size()) {
        const std::size_t avail = code_bytes.size() - static_cast<std::size_t>(data_file_offset);
        const std::size_t copy_len =
            std::min(static_cast<std::size_t>(data_init_mapped_u64), avail);
        std::copy_n(code_bytes.begin() + static_cast<std::ptrdiff_t>(data_file_offset), copy_len,
                    program.segments[2].data.begin());
    }

    for (std::size_t i = 0; i < program.segments.size(); ++i) {
        if (program.segments[i].mapped_size == 0u) {
            continue;
        }
        const std::uint64_t start_i = program.segments[i].base_vaddr;
        const std::uint64_t end_i = start_i + program.segments[i].mapped_size;
        for (std::size_t j = i + 1u; j < program.segments.size(); ++j) {
            if (program.segments[j].mapped_size == 0u) {
                continue;
            }
            const std::uint64_t start_j = program.segments[j].base_vaddr;
            const std::uint64_t end_j = start_j + program.segments[j].mapped_size;
            if (start_i < end_j && start_j < end_i) {
                return SetError(error, LoadErrorKind::SegmentOverlap,
                                "NCCH ExHeader defines overlapping virtual address segments");
            }
        }
    }

    out = std::move(program);
    return true;
}

[[nodiscard]] bool LoadNcsd(std::span<const std::uint8_t> image, LoadedProgram& out,
                            LoadError& error) {
    if (image.size() < kNcsdHeaderSize) {
        return SetError(error, LoadErrorKind::TruncatedHeader,
                        "NCSD image is smaller than the 0x200-byte header");
    }

    const std::uint32_t part0_offset_units = ReadU32Le(image, kNcsdPartitionTableOffset);
    const std::uint32_t part0_size_units = ReadU32Le(image, kNcsdPartitionTableOffset + 4u);

    const std::uint64_t part0_offset =
        static_cast<std::uint64_t>(part0_offset_units) * kDefaultMediaUnitSize;
    const std::uint64_t part0_size =
        static_cast<std::uint64_t>(part0_size_units) * kDefaultMediaUnitSize;

    if (part0_size < kNcchHeaderSize) {
        return SetError(error, LoadErrorKind::TruncatedHeader,
                        "NCSD partition 0 is smaller than an NCCH header");
    }
    if (part0_offset > image.size() ||
        part0_size > static_cast<std::uint64_t>(image.size()) - part0_offset) {
        return SetError(error, LoadErrorKind::TruncatedSegment,
                        "NCSD partition 0 extends past end of image");
    }

    const std::span<const std::uint8_t> part0 =
        image.subspan(static_cast<std::size_t>(part0_offset), static_cast<std::size_t>(part0_size));
    return LoadNcch(part0, ImageFormat::Ncsd, out, error);
}

} // namespace

ImageFormat DetectImageFormat(std::span<const std::uint8_t> image) {
    if (HasMagicAt(image, 0u, "3DSX")) {
        return ImageFormat::ThreeDsx;
    }
    if (HasMagicAt(image, kNcchMagicOffset, "NCSD")) {
        return ImageFormat::Ncsd;
    }
    if (HasMagicAt(image, kNcchMagicOffset, "NCCH")) {
        return ImageFormat::Ncch;
    }
    return ImageFormat::Unknown;
}

ImageMetadata ProbeImageMetadata(
    std::span<const std::uint8_t> header_bytes, std::uint64_t file_size,
    const std::function<std::size_t(std::uint64_t offset, std::span<std::uint8_t> dst)>&
        read_at) {
    ImageMetadata metadata{};
    metadata.format = DetectImageFormat(header_bytes);

    if (metadata.format == ImageFormat::Ncch) {
        ExtractNcchMetadata(header_bytes, metadata.program_id, metadata.internal_title);
    } else if (metadata.format == ImageFormat::Ncsd && header_bytes.size() >= 0x128u &&
               read_at) {
        const std::uint64_t part0_offset =
            static_cast<std::uint64_t>(ReadU32Le(header_bytes, kNcsdPartitionTableOffset)) *
            kDefaultMediaUnitSize;
        const std::uint64_t part0_size =
            static_cast<std::uint64_t>(ReadU32Le(header_bytes, kNcsdPartitionTableOffset + 4u)) *
            kDefaultMediaUnitSize;
        if (part0_size >= kNcchHeaderSize && part0_offset < file_size &&
            part0_size <= file_size - part0_offset) {
            constexpr std::size_t ProbeBytes = 0x400u;
            std::array<std::uint8_t, ProbeBytes> part0_buf{};
            const std::size_t to_read =
                static_cast<std::size_t>(std::min<std::uint64_t>(part0_buf.size(), part0_size));
            const std::size_t part0_read =
                read_at(part0_offset, std::span<std::uint8_t>{part0_buf.data(), to_read});
            const std::span<const std::uint8_t> part0_span{part0_buf.data(), part0_read};
            if (DetectImageFormat(part0_span) == ImageFormat::Ncch) {
                ExtractNcchMetadata(part0_span, metadata.program_id, metadata.internal_title);
            }
        }
    }
    return metadata;
}

bool DecompressBlz(std::span<const std::uint8_t> compressed, std::vector<std::uint8_t>& out) {
    out.clear();

    if (compressed.size() < 8u) {
        return false;
    }

    const std::uint32_t extra_size = ReadU32Le(compressed, compressed.size() - 4u);
    const std::uint32_t top_and_bottom = ReadU32Le(compressed, compressed.size() - 8u);
    const std::uint32_t buffer_top_and_bottom_offset = top_and_bottom & 0x00FF'FFFFu;
    const std::uint32_t header_size = (top_and_bottom >> 24) & 0xFFu;

    if (header_size < 8u || static_cast<std::size_t>(header_size) > compressed.size()) {
        return false;
    }
    if (static_cast<std::size_t>(buffer_top_and_bottom_offset) > compressed.size() ||
        buffer_top_and_bottom_offset < header_size) {
        return false;
    }

    const std::uint64_t decompressed_size_u64 =
        static_cast<std::uint64_t>(compressed.size()) + static_cast<std::uint64_t>(extra_size);
    if (decompressed_size_u64 > MaxLoadedImageBytes) {
        return false;
    }

    const std::size_t decompressed_size = static_cast<std::size_t>(decompressed_size_u64);
    std::vector<std::uint8_t> buffer(decompressed_size, 0u);
    std::copy(compressed.begin(), compressed.end(), buffer.begin());

    std::size_t index = compressed.size() - static_cast<std::size_t>(header_size);
    const std::size_t stop_index =
        compressed.size() - static_cast<std::size_t>(buffer_top_and_bottom_offset);
    std::size_t out_index = decompressed_size;

    while (index > stop_index) {
        --index;
        const std::uint8_t control = compressed[index];

        for (std::uint32_t bit = 0; bit < 8u; ++bit) {
            if (index <= stop_index) {
                break;
            }

            if ((control & (0x80u >> bit)) != 0u) {
                if (index - stop_index < 2u) {
                    return false;
                }
                const std::uint8_t b0 = compressed[--index];
                const std::uint8_t b1 = compressed[--index];
                const std::size_t disp = ((static_cast<std::size_t>(b0 & 0x0Fu) << 8) |
                                          static_cast<std::size_t>(b1)) +
                                         3u;
                const std::size_t len = static_cast<std::size_t>((b0 >> 4) & 0x0Fu) + 3u;

                if (out_index < stop_index + len) {
                    return false;
                }
                for (std::size_t j = 0; j < len; ++j) {
                    --out_index;
                    if (out_index + disp >= decompressed_size) {
                        return false;
                    }
                    buffer[out_index] = buffer[out_index + disp];
                }
            } else {
                if (out_index <= stop_index) {
                    return false;
                }
                --index;
                --out_index;
                buffer[out_index] = compressed[index];
            }
        }
    }

    if (out_index != stop_index) {
        return false;
    }

    out = std::move(buffer);
    return true;
}

bool LoadProgram(std::span<const std::uint8_t> image, LoadedProgram& out, LoadError& error) {
    out = LoadedProgram{};
    error = LoadError{};

    if (image.empty()) {
        return SetError(error, LoadErrorKind::EmptyImage, "Input image is empty");
    }

    switch (DetectImageFormat(image)) {
    case ImageFormat::ThreeDsx:
        return LoadThreeDsx(image, out, error);
    case ImageFormat::Ncsd:
        return LoadNcsd(image, out, error);
    case ImageFormat::Ncch:
        return LoadNcch(image, ImageFormat::Ncch, out, error);
    case ImageFormat::Unknown:
        return SetError(error, LoadErrorKind::InvalidMagic,
                        "Unrecognized 3DS image format (expected 3DSX, NCSD, or NCCH magic)");
    }

    return SetError(error, LoadErrorKind::InvalidMagic, "Unrecognized 3DS image format");
}

} // namespace Emulation::Ctr
