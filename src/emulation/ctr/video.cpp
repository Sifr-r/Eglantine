// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include "emulation/ctr/video.h"
#include "emulation/handheld_common/endian.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>
#include <vector>

namespace Emulation::Ctr {

namespace {

inline constexpr std::uint32_t OpaqueBlack = 0xFF00'0000u;
inline constexpr std::uint8_t NoInterrupt = 0xFFu;
inline constexpr std::uint32_t MaxTransferBytes = 16u * 1024u * 1024u;
inline constexpr std::size_t MaxDisplayDimension = 4096u;
inline constexpr std::uint32_t PicaRegSpaceBytes = 0x1000u;
inline constexpr std::uint32_t TopFbRegBase = 0x400400u;
inline constexpr std::uint32_t BottomFbRegBase = 0x400500u;
inline constexpr std::uint32_t FbRegRegionSize = 0x100u;
inline constexpr std::uint32_t BottomVramBootOffset = 0x0010'0000u;

struct Rgba8Pixel {
    std::uint8_t r = 0;
    std::uint8_t g = 0;
    std::uint8_t b = 0;
    std::uint8_t a = 0xFFu;
};

[[nodiscard]] constexpr std::uint32_t ApplyMask(std::uint32_t current, std::uint32_t value,
                                                std::uint32_t mask) {
    return (current & ~mask) | (value & mask);
}

[[nodiscard]] constexpr std::uint32_t ExpandPicaMask(std::uint32_t mask4) {
    std::uint32_t mask32 = 0u;
    if ((mask4 & 0x1u) != 0u) {
        mask32 |= 0x0000'00FFu;
    }
    if ((mask4 & 0x2u) != 0u) {
        mask32 |= 0x0000'FF00u;
    }
    if ((mask4 & 0x4u) != 0u) {
        mask32 |= 0x00FF'0000u;
    }
    if ((mask4 & 0x8u) != 0u) {
        mask32 |= 0xFF00'0000u;
    }
    return mask32;
}

using Emulation::Handheld::ReadLe16;
using Emulation::Handheld::ReadLe32;

[[nodiscard]] constexpr std::size_t BytesPerPixel(PixelFormat format) {
    switch (format) {
    case PixelFormat::RGBA8:
        return 4u;
    case PixelFormat::RGB8:
        return 3u;
    case PixelFormat::RGB565:
    case PixelFormat::RGB5A1:
    case PixelFormat::RGBA4:
        return 2u;
    }
    return 3u;
}

[[nodiscard]] constexpr std::uint8_t Convert4To8(std::uint32_t v) {
    return static_cast<std::uint8_t>((v << 4) | v);
}

[[nodiscard]] constexpr std::uint8_t Convert5To8(std::uint32_t v) {
    return static_cast<std::uint8_t>((v << 3) | (v >> 2));
}

[[nodiscard]] constexpr std::uint8_t Convert6To8(std::uint32_t v) {
    return static_cast<std::uint8_t>((v << 2) | (v >> 4));
}

[[nodiscard]] constexpr Rgba8Pixel DecodePixel(PixelFormat format, const std::uint8_t* src) {
    switch (format) {
    case PixelFormat::RGBA8:
        return Rgba8Pixel{src[3], src[2], src[1], src[0]};
    case PixelFormat::RGB8:
        return Rgba8Pixel{src[2], src[1], src[0], 0xFFu};
    case PixelFormat::RGB565: {
        const std::uint32_t raw = ReadLe16(src);
        return Rgba8Pixel{
            Convert5To8((raw >> 11) & 0x1Fu),
            Convert6To8((raw >> 5) & 0x3Fu),
            Convert5To8(raw & 0x1Fu),
            0xFFu,
        };
    }
    case PixelFormat::RGB5A1: {
        const std::uint32_t raw = ReadLe16(src);
        return Rgba8Pixel{
            Convert5To8((raw >> 11) & 0x1Fu),
            Convert5To8((raw >> 6) & 0x1Fu),
            Convert5To8((raw >> 1) & 0x1Fu),
            (raw & 0x1u) != 0u ? static_cast<std::uint8_t>(0xFFu)
                               : static_cast<std::uint8_t>(0x00u),
        };
    }
    case PixelFormat::RGBA4: {
        const std::uint32_t raw = ReadLe16(src);
        return Rgba8Pixel{
            Convert4To8((raw >> 12) & 0xFu),
            Convert4To8((raw >> 8) & 0xFu),
            Convert4To8((raw >> 4) & 0xFu),
            Convert4To8(raw & 0xFu),
        };
    }
    }
    return Rgba8Pixel{};
}

void EncodePixel(PixelFormat format, Rgba8Pixel pixel, std::uint8_t* dst) {
    switch (format) {
    case PixelFormat::RGBA8:
        dst[0] = pixel.a;
        dst[1] = pixel.b;
        dst[2] = pixel.g;
        dst[3] = pixel.r;
        return;
    case PixelFormat::RGB8:
        dst[0] = pixel.b;
        dst[1] = pixel.g;
        dst[2] = pixel.r;
        return;
    case PixelFormat::RGB565: {
        const std::uint32_t r5 = static_cast<std::uint32_t>(pixel.r >> 3) & 0x1Fu;
        const std::uint32_t g6 = static_cast<std::uint32_t>(pixel.g >> 2) & 0x3Fu;
        const std::uint32_t b5 = static_cast<std::uint32_t>(pixel.b >> 3) & 0x1Fu;
        const std::uint32_t packed = (r5 << 11) | (g6 << 5) | b5;
        dst[0] = static_cast<std::uint8_t>(packed & 0xFFu);
        dst[1] = static_cast<std::uint8_t>((packed >> 8) & 0xFFu);
        return;
    }
    case PixelFormat::RGB5A1: {
        const std::uint32_t r5 = static_cast<std::uint32_t>(pixel.r >> 3) & 0x1Fu;
        const std::uint32_t g5 = static_cast<std::uint32_t>(pixel.g >> 3) & 0x1Fu;
        const std::uint32_t b5 = static_cast<std::uint32_t>(pixel.b >> 3) & 0x1Fu;
        const std::uint32_t a1 = (pixel.a >= 0x80u) ? 1u : 0u;
        const std::uint32_t packed = (r5 << 11) | (g5 << 6) | (b5 << 1) | a1;
        dst[0] = static_cast<std::uint8_t>(packed & 0xFFu);
        dst[1] = static_cast<std::uint8_t>((packed >> 8) & 0xFFu);
        return;
    }
    case PixelFormat::RGBA4: {
        const std::uint32_t r4 = static_cast<std::uint32_t>(pixel.r >> 4) & 0xFu;
        const std::uint32_t g4 = static_cast<std::uint32_t>(pixel.g >> 4) & 0xFu;
        const std::uint32_t b4 = static_cast<std::uint32_t>(pixel.b >> 4) & 0xFu;
        const std::uint32_t a4 = static_cast<std::uint32_t>(pixel.a >> 4) & 0xFu;
        const std::uint32_t packed = (r4 << 12) | (g4 << 8) | (b4 << 4) | a4;
        dst[0] = static_cast<std::uint8_t>(packed & 0xFFu);
        dst[1] = static_cast<std::uint8_t>((packed >> 8) & 0xFFu);
        return;
    }
    }
}

[[nodiscard]] constexpr std::uint32_t PackOpaqueAbgr(Rgba8Pixel pixel) {
    return OpaqueBlack | (static_cast<std::uint32_t>(pixel.b) << 16) |
           (static_cast<std::uint32_t>(pixel.g) << 8) | static_cast<std::uint32_t>(pixel.r);
}

[[nodiscard]] bool IsPhysicalRange(std::uint32_t addr) {
    const bool in_vram = addr >= VramPAddr && addr < VramPAddr + VramSize;
    const bool in_fcram = addr >= FcramPAddr && addr < FcramPAddr + FcramSize;
    return in_vram || in_fcram;
}

[[nodiscard]] const std::uint8_t* ResolveBufferPtr(const MemorySystem& memory, std::uint32_t addr,
                                                   std::size_t size) {
    if (size == 0u) {
        return nullptr;
    }
    if (const auto* ptr = memory.GetPhysicalPointer(addr, size); ptr != nullptr) {
        return ptr;
    }
    if (addr >= VramVAddr && addr < VramVAddr + VramSize) {
        const std::uint32_t offset = addr - VramVAddr;
        if (size <= static_cast<std::size_t>(VramSize - offset)) {
            return memory.GetPhysicalPointer(VramPAddr + offset, size);
        }
        return nullptr;
    }
    if (!IsPhysicalRange(addr)) {
        if (const auto paddr = memory.VirtualToPhysical(addr); paddr.has_value()) {
            return memory.GetPhysicalPointer(*paddr, size);
        }
    }
    return nullptr;
}

[[nodiscard]] std::uint8_t* ResolveBufferPtr(MemorySystem& memory, std::uint32_t addr,
                                             std::size_t size) {
    return const_cast<std::uint8_t*>(
        ResolveBufferPtr(static_cast<const MemorySystem&>(memory), addr, size));
}

[[nodiscard]] bool ReadMemoryBytes(const MemorySystem& memory, std::uint32_t addr,
                                   std::span<std::uint8_t> dst) {
    if (dst.empty()) {
        return true;
    }
    if (const auto* ptr = ResolveBufferPtr(memory, addr, dst.size()); ptr != nullptr) {
        std::memcpy(dst.data(), ptr, dst.size());
        return true;
    }
    return memory.ReadBlock(addr, dst);
}

[[nodiscard]] bool WriteMemoryBytes(MemorySystem& memory, std::uint32_t addr,
                                    std::span<const std::uint8_t> src) {
    if (src.empty()) {
        return true;
    }
    if (auto* ptr = ResolveBufferPtr(memory, addr, src.size()); ptr != nullptr) {
        std::memcpy(ptr, src.data(), src.size());
        return true;
    }
    return memory.WriteBlock(addr, src);
}

void WriteFbReg(FramebufferConfig& cfg, std::uint32_t reg_offset, std::uint32_t value,
                std::uint32_t mask) {
    switch (reg_offset) {
    case 0x68u:
        cfg.address_left1 = ApplyMask(cfg.address_left1, value, mask);
        break;
    case 0x6Cu:
        cfg.address_left2 = ApplyMask(cfg.address_left2, value, mask);
        break;
    case 0x70u: {
        const std::uint32_t merged =
            ApplyMask(static_cast<std::uint32_t>(cfg.format), value, mask);
        cfg.format = SanitizePixelFormat(merged & 0x7u);
        break;
    }
    case 0x78u:
        cfg.active_fb = ApplyMask(cfg.active_fb, value, mask) & 1u;
        break;
    case 0x90u:
        cfg.stride = ApplyMask(cfg.stride, value, mask);
        break;
    case 0x94u:
        cfg.address_right1 = ApplyMask(cfg.address_right1, value, mask);
        break;
    case 0x98u:
        cfg.address_right2 = ApplyMask(cfg.address_right2, value, mask);
        break;
    default:
        break;
    }
}

[[nodiscard]] std::uint32_t ReadFbReg(const FramebufferConfig& cfg, std::uint32_t reg_offset) {
    switch (reg_offset) {
    case 0x68u:
        return cfg.address_left1;
    case 0x6Cu:
        return cfg.address_left2;
    case 0x70u:
        return static_cast<std::uint32_t>(cfg.format);
    case 0x78u:
        return cfg.active_fb;
    case 0x90u:
        return cfg.stride;
    case 0x94u:
        return cfg.address_right1;
    case 0x98u:
        return cfg.address_right2;
    default:
        return 0u;
    }
}

void FillPatternBytes(std::span<std::uint8_t> dst, std::uint32_t value, std::uint32_t width_code) {
    const std::array<std::uint8_t, 4> bytes = {
        static_cast<std::uint8_t>(value & 0xFFu),
        static_cast<std::uint8_t>((value >> 8) & 0xFFu),
        static_cast<std::uint8_t>((value >> 16) & 0xFFu),
        static_cast<std::uint8_t>((value >> 24) & 0xFFu),
    };

    const std::size_t pattern_len = (width_code == 0u) ? 2u : (width_code == 1u ? 3u : 4u);
    std::size_t pos = 0u;
    const std::size_t total = dst.size();

    while (pos + pattern_len <= total) {
        for (std::size_t i = 0u; i < pattern_len; ++i) {
            dst[pos + i] = bytes[i];
        }
        pos += pattern_len;
    }
    for (std::size_t i = 0u; pos + i < total; ++i) {
        dst[pos + i] = bytes[i];
    }
}

void ExecuteTextureCopy(MemorySystem& memory, std::uint32_t in_paddr, std::uint32_t out_paddr,
                        std::uint32_t size, std::uint32_t in_dim, std::uint32_t out_dim) {
    if (size == 0u) {
        return;
    }
    const std::size_t total_bytes = static_cast<std::size_t>(std::min(size, MaxTransferBytes));
    const std::size_t raw_in_width = static_cast<std::size_t>(in_dim & 0xFFFFu) * 16u;
    const std::size_t in_gap = static_cast<std::size_t>((in_dim >> 16) & 0xFFFFu) * 16u;
    const std::size_t raw_out_width = static_cast<std::size_t>(out_dim & 0xFFFFu) * 16u;
    const std::size_t out_gap = static_cast<std::size_t>((out_dim >> 16) & 0xFFFFu) * 16u;

    const std::size_t in_width = (raw_in_width > 0u) ? raw_in_width : total_bytes;
    const std::size_t out_width = (raw_out_width > 0u) ? raw_out_width : total_bytes;

    std::vector<std::uint8_t> staging(total_bytes);

    if (in_gap == 0u) {
        if (!ReadMemoryBytes(memory, in_paddr, staging)) {
            return;
        }
    } else {
        std::size_t gathered = 0u;
        std::uint64_t src_addr = in_paddr;
        while (gathered < total_bytes) {
            const std::size_t chunk = std::min(in_width, total_bytes - gathered);
            if (src_addr + chunk > 0x1'0000'0000ULL) {
                return;
            }
            if (!ReadMemoryBytes(memory, static_cast<std::uint32_t>(src_addr),
                                 std::span<std::uint8_t>(staging.data() + gathered, chunk))) {
                return;
            }
            gathered += chunk;
            src_addr += static_cast<std::uint64_t>(chunk) + static_cast<std::uint64_t>(in_gap);
        }
    }

    if (out_gap == 0u) {
        (void)WriteMemoryBytes(memory, out_paddr, staging);
        return;
    }

    std::size_t scattered = 0u;
    std::uint64_t dst_addr = out_paddr;
    while (scattered < total_bytes) {
        const std::size_t chunk = std::min(out_width, total_bytes - scattered);
        if (dst_addr + chunk > 0x1'0000'0000ULL) {
            return;
        }
        if (!WriteMemoryBytes(memory, static_cast<std::uint32_t>(dst_addr),
                              std::span<const std::uint8_t>(staging.data() + scattered, chunk))) {
            return;
        }
        scattered += chunk;
        dst_addr += static_cast<std::uint64_t>(chunk) + static_cast<std::uint64_t>(out_gap);
    }
}

} // namespace

VideoCore::VideoCore()
    : top_screen_(TopScreenWidth * TopScreenHeight, OpaqueBlack),
      bottom_screen_(BottomScreenWidth * BottomScreenHeight, OpaqueBlack),
      combined_video_(CombinedWidth * CombinedHeight, OpaqueBlack) {
    Reset();
}

void VideoCore::Reset() {
    fb_configs_[0] = FramebufferConfig{};
    fb_configs_[0].active_fb = 0u;
    fb_configs_[0].address_left1 = VramPAddr;
    fb_configs_[0].address_left2 = VramPAddr;
    fb_configs_[0].stride = static_cast<std::uint32_t>(TopScreenHeight * 3u);
    fb_configs_[0].format = PixelFormat::RGB8;
    fb_configs_[0].shown = true;

    fb_configs_[1] = FramebufferConfig{};
    fb_configs_[1].active_fb = 0u;
    fb_configs_[1].address_left1 = VramPAddr + BottomVramBootOffset;
    fb_configs_[1].address_left2 = VramPAddr + BottomVramBootOffset;
    fb_configs_[1].stride = static_cast<std::uint32_t>(BottomScreenHeight * 3u);
    fb_configs_[1].format = PixelFormat::RGB8;
    fb_configs_[1].shown = true;

    pica_regs_.fill(0u);
    force_black_ = false;

    std::fill(top_screen_.begin(), top_screen_.end(), OpaqueBlack);
    std::fill(bottom_screen_.begin(), bottom_screen_.end(), OpaqueBlack);
    std::fill(combined_video_.begin(), combined_video_.end(), OpaqueBlack);
}

void VideoCore::WriteHwReg(std::uint32_t offset, std::uint32_t value, std::uint32_t mask) {
    if (offset < PicaRegSpaceBytes && (offset & 3u) == 0u) {
        const std::size_t reg_index = static_cast<std::size_t>(offset >> 2);
        pica_regs_[reg_index] = ApplyMask(pica_regs_[reg_index], value, mask);
        return;
    }

    if (offset >= TopFbRegBase && offset < TopFbRegBase + FbRegRegionSize) {
        WriteFbReg(fb_configs_[0], offset - TopFbRegBase, value, mask);
        return;
    }

    if (offset >= BottomFbRegBase && offset < BottomFbRegBase + FbRegRegionSize) {
        WriteFbReg(fb_configs_[1], offset - BottomFbRegBase, value, mask);
        return;
    }
}

std::uint32_t VideoCore::ReadHwReg(std::uint32_t offset) const {
    if (offset < PicaRegSpaceBytes && (offset & 3u) == 0u) {
        const std::size_t reg_index = static_cast<std::size_t>(offset >> 2);
        return pica_regs_[reg_index];
    }

    if (offset >= TopFbRegBase && offset < TopFbRegBase + FbRegRegionSize) {
        return ReadFbReg(fb_configs_[0], offset - TopFbRegBase);
    }

    if (offset >= BottomFbRegBase && offset < BottomFbRegBase + FbRegRegionSize) {
        return ReadFbReg(fb_configs_[1], offset - BottomFbRegBase);
    }

    return 0u;
}

void VideoCore::SetBufferSwap(std::uint32_t screen_id, const FramebufferConfig& config) {
    FramebufferConfig sanitized = config;
    sanitized.format = SanitizePixelFormat(static_cast<std::uint32_t>(config.format));
    fb_configs_[screen_id & 1u] = sanitized;
}

std::uint8_t VideoCore::ProcessGspCommand(MemorySystem& memory,
                                          std::span<const std::uint32_t, 8> cmd) {
    const std::uint32_t raw_id = cmd[0] & 0xFFu;
    if (raw_id > static_cast<std::uint32_t>(GspCommandId::CacheFlush)) {
        return NoInterrupt;
    }

    switch (static_cast<GspCommandId>(raw_id)) {
    case GspCommandId::RequestDma: {
        const std::uint32_t src_vaddr = cmd[1];
        const std::uint32_t dst_vaddr = cmd[2];
        const std::uint32_t clamped_size = std::min(cmd[3], MaxTransferBytes);
        if (clamped_size > 0u) {
            std::vector<std::uint8_t> transfer_buf(clamped_size);
            if (memory.ReadBlock(src_vaddr, transfer_buf)) {
                (void)memory.WriteBlock(dst_vaddr, transfer_buf);
            }
        }
        return static_cast<std::uint8_t>(GspInterruptId::DMA);
    }

    case GspCommandId::SubmitCmdList:
        ExecutePicaCommandList(memory, cmd[1], cmd[2]);
        return static_cast<std::uint8_t>(GspInterruptId::P3D);

    case GspCommandId::MemoryFill: {
        const std::uint32_t start1 = cmd[1];
        const std::uint32_t value1 = cmd[2];
        const std::uint32_t end1 = cmd[3];
        const std::uint32_t start2 = cmd[4];
        const std::uint32_t value2 = cmd[5];
        const std::uint32_t end2 = cmd[6];
        const std::uint32_t control1 = cmd[7] & 0xFFFFu;
        const std::uint32_t control2 = (cmd[7] >> 16) & 0xFFFFu;

        if (start1 != 0u && end1 > start1) {
            ExecuteMemoryFill(memory, start1, end1, value1, control1);
        }
        if (start2 != 0u && end2 > start2) {
            ExecuteMemoryFill(memory, start2, end2, value2, control2);
        }
        return static_cast<std::uint8_t>(GspInterruptId::PSC0);
    }

    case GspCommandId::DisplayTransfer:
        ExecuteDisplayTransfer(memory, cmd[1], cmd[2], cmd[3], cmd[4], cmd[5]);
        return static_cast<std::uint8_t>(GspInterruptId::PPF);

    case GspCommandId::TextureCopy:
        ExecuteTextureCopy(memory, cmd[1], cmd[2], cmd[3], cmd[4], cmd[5]);
        return static_cast<std::uint8_t>(GspInterruptId::PPF);

    case GspCommandId::CacheFlush:
        return NoInterrupt;
    }

    return NoInterrupt;
}

void VideoCore::ExecutePicaCommandList(const MemorySystem& memory, std::uint32_t paddr,
                                       std::uint32_t size) {
    const std::uint32_t clamped_size = std::min(size, MaxTransferBytes);
    const std::size_t total_words = static_cast<std::size_t>(clamped_size / 4u);
    if (total_words < 2u) {
        return;
    }

    const std::size_t byte_len = total_words * 4u;
    std::vector<std::uint8_t> fallback_storage;
    const std::uint8_t* cmd_bytes = ResolveBufferPtr(memory, paddr, byte_len);
    if (cmd_bytes == nullptr) {
        fallback_storage.resize(byte_len);
        if (!memory.ReadBlock(paddr, fallback_storage)) {
            return;
        }
        cmd_bytes = fallback_storage.data();
    }

    std::size_t word_pos = 0u;
    while (word_pos + 1u < total_words) {
        const std::uint32_t param0 = ReadLe32(cmd_bytes + word_pos * 4u);
        const std::uint32_t header = ReadLe32(cmd_bytes + (word_pos + 1u) * 4u);
        word_pos += 2u;

        std::uint32_t reg_id = header & 0xFFFFu;
        const std::uint32_t write_mask = ExpandPicaMask((header >> 16) & 0xFu);
        const std::size_t extra_params = static_cast<std::size_t>((header >> 20) & 0x7FFu);
        const bool consecutive = ((header >> 31) & 1u) != 0u;

        if (reg_id < pica_regs_.size()) {
            pica_regs_[reg_id] = ApplyMask(pica_regs_[reg_id], param0, write_mask);
        }

        for (std::size_t i = 0u; i < extra_params; ++i) {
            if (word_pos >= total_words) {
                return;
            }
            if (consecutive) {
                ++reg_id;
            }
            const std::uint32_t param = ReadLe32(cmd_bytes + word_pos * 4u);
            ++word_pos;
            if (reg_id < pica_regs_.size()) {
                pica_regs_[reg_id] = ApplyMask(pica_regs_[reg_id], param, write_mask);
            }
        }

        if ((word_pos & 1u) != 0u) {
            ++word_pos;
        }
    }
}

void VideoCore::ExecuteMemoryFill(MemorySystem& memory, std::uint32_t start_paddr,
                                  std::uint32_t end_paddr, std::uint32_t value,
                                  std::uint32_t control) {
    if (start_paddr == 0u || end_paddr <= start_paddr) {
        return;
    }

    const std::uint32_t raw_length = end_paddr - start_paddr;
    const std::size_t fill_length =
        static_cast<std::size_t>(std::min(raw_length, MaxTransferBytes));
    const std::uint32_t width_code = (control >> 8) & 3u;

    if (auto* direct_dst = ResolveBufferPtr(memory, start_paddr, fill_length);
        direct_dst != nullptr) {
        FillPatternBytes(std::span<std::uint8_t>(direct_dst, fill_length), value, width_code);
        return;
    }

    std::vector<std::uint8_t> fill_buf(fill_length);
    FillPatternBytes(fill_buf, value, width_code);
    (void)memory.WriteBlock(start_paddr, fill_buf);
}

void VideoCore::ExecuteDisplayTransfer(MemorySystem& memory, std::uint32_t in_paddr,
                                       std::uint32_t out_paddr, std::uint32_t in_dim,
                                       std::uint32_t out_dim, std::uint32_t flags) {
    const std::size_t in_width = static_cast<std::size_t>(in_dim & 0xFFFFu);
    const std::size_t in_height = static_cast<std::size_t>((in_dim >> 16) & 0xFFFFu);
    const std::size_t out_width = static_cast<std::size_t>(out_dim & 0xFFFFu);
    const std::size_t out_height = static_cast<std::size_t>((out_dim >> 16) & 0xFFFFu);

    if (in_width == 0u || in_height == 0u || out_width == 0u || out_height == 0u) {
        return;
    }
    if (in_width > MaxDisplayDimension || in_height > MaxDisplayDimension ||
        out_width > MaxDisplayDimension || out_height > MaxDisplayDimension) {
        return;
    }

    const bool flip_vertically = (flags & 0x1u) != 0u;
    const PixelFormat in_format = SanitizePixelFormat((flags >> 8) & 0x7u);
    const PixelFormat out_format = SanitizePixelFormat((flags >> 12) & 0x7u);
    const std::uint32_t scaling = (flags >> 24) & 0x3u;
    const std::size_t scale_x = (scaling >= 1u) ? 2u : 1u;
    const std::size_t scale_y = (scaling >= 2u) ? 2u : 1u;

    const std::size_t in_bpp = BytesPerPixel(in_format);
    const std::size_t out_bpp = BytesPerPixel(out_format);

    const std::size_t in_total_bytes = in_width * in_height * in_bpp;
    const std::size_t out_total_bytes = out_width * out_height * out_bpp;
    if (in_total_bytes > MaxTransferBytes || out_total_bytes > MaxTransferBytes) {
        return;
    }

    std::vector<std::uint8_t> in_copy;
    const std::uint8_t* src_ptr = ResolveBufferPtr(memory, in_paddr, in_total_bytes);
    std::uint8_t* dst_ptr = ResolveBufferPtr(memory, out_paddr, out_total_bytes);

    bool overlap = false;
    if (src_ptr != nullptr && dst_ptr != nullptr) {
        const std::uintptr_t s_begin = reinterpret_cast<std::uintptr_t>(src_ptr);
        const std::uintptr_t s_end = s_begin + in_total_bytes;
        const std::uintptr_t d_begin = reinterpret_cast<std::uintptr_t>(dst_ptr);
        const std::uintptr_t d_end = d_begin + out_total_bytes;
        overlap = (s_begin < d_end) && (d_begin < s_end);
    }

    if (src_ptr == nullptr || overlap) {
        in_copy.resize(in_total_bytes);
        if (!ReadMemoryBytes(memory, in_paddr, in_copy)) {
            return;
        }
        src_ptr = in_copy.data();
    }

    std::vector<std::uint8_t> out_staging;
    if (dst_ptr == nullptr) {
        out_staging.assign(out_total_bytes, 0u);
        dst_ptr = out_staging.data();
    }

    const std::size_t copy_width = std::min(out_width, in_width / scale_x);
    const std::size_t copy_height = std::min(out_height, in_height / scale_y);

    for (std::size_t y = 0u; y < copy_height; ++y) {
        const std::size_t src_y = flip_vertically ? (in_height - 1u - y * scale_y) : (y * scale_y);
        const std::uint8_t* src_row = src_ptr + src_y * in_width * in_bpp;
        std::uint8_t* dst_row = dst_ptr + y * out_width * out_bpp;

        if (in_format == out_format && scale_x == 1u) {
            std::memcpy(dst_row, src_row, copy_width * in_bpp);
            continue;
        }

        for (std::size_t x = 0u; x < copy_width; ++x) {
            const Rgba8Pixel pixel = DecodePixel(in_format, src_row + (x * scale_x) * in_bpp);
            EncodePixel(out_format, pixel, dst_row + x * out_bpp);
        }
    }

    if (!out_staging.empty()) {
        (void)memory.WriteBlock(out_paddr, out_staging);
    }
}

void VideoCore::RenderFrame(const MemorySystem& memory) {
    RenderScreen(memory, fb_configs_[0], TopScreenWidth, TopScreenHeight, top_screen_);
    RenderScreen(memory, fb_configs_[1], BottomScreenWidth, BottomScreenHeight, bottom_screen_);

    std::copy(top_screen_.begin(), top_screen_.end(), combined_video_.begin());

    const std::size_t bottom_x_offset = (CombinedWidth - BottomScreenWidth) / 2u;
    for (std::size_t y = 0u; y < BottomScreenHeight; ++y) {
        auto* dst_row = combined_video_.data() + (TopScreenHeight + y) * CombinedWidth;
        std::fill(dst_row, dst_row + bottom_x_offset, OpaqueBlack);
        std::copy_n(bottom_screen_.data() + y * BottomScreenWidth, BottomScreenWidth,
                    dst_row + bottom_x_offset);
        std::fill(dst_row + bottom_x_offset + BottomScreenWidth, dst_row + CombinedWidth,
                  OpaqueBlack);
    }
}

void VideoCore::RenderScreen(const MemorySystem& memory, const FramebufferConfig& cfg,
                             std::size_t width, std::size_t height,
                             std::vector<std::uint32_t>& out) {
    if (out.size() != width * height) {
        out.resize(width * height, OpaqueBlack);
    }

    if (force_black_ || !cfg.shown || width == 0u || height == 0u) {
        std::fill(out.begin(), out.end(), OpaqueBlack);
        return;
    }

    const std::uint32_t fb_addr =
        ((cfg.active_fb & 1u) != 0u) ? cfg.address_left2 : cfg.address_left1;
    if (fb_addr == 0u) {
        std::fill(out.begin(), out.end(), OpaqueBlack);
        return;
    }

    const PixelFormat format = SanitizePixelFormat(static_cast<std::uint32_t>(cfg.format));
    const std::size_t bpp = BytesPerPixel(format);
    const std::size_t col_stride =
        (cfg.stride != 0u) ? static_cast<std::size_t>(cfg.stride) : (height * bpp);
    const std::size_t required_bytes = (width - 1u) * col_stride + height * bpp;

    if (required_bytes > MaxTransferBytes) {
        std::fill(out.begin(), out.end(), OpaqueBlack);
        return;
    }

    std::vector<std::uint8_t> fallback_fb;
    const std::uint8_t* src = ResolveBufferPtr(memory, fb_addr, required_bytes);
    if (src == nullptr) {
        fallback_fb.resize(required_bytes);
        if (!memory.ReadBlock(fb_addr, fallback_fb)) {
            std::fill(out.begin(), out.end(), OpaqueBlack);
            return;
        }
        src = fallback_fb.data();
    }

    for (std::size_t x = 0u; x < width; ++x) {
        const std::uint8_t* col_base = src + x * col_stride;
        for (std::size_t y = 0u; y < height; ++y) {
            const std::size_t fb_y = height - 1u - y;
            const Rgba8Pixel pixel = DecodePixel(format, col_base + fb_y * bpp);
            out[y * width + x] = PackOpaqueAbgr(pixel);
        }
    }
}

} // namespace Emulation::Ctr
