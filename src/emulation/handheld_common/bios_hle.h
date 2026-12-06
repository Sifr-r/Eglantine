// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <vector>

namespace Emulation::Handheld {

inline void SignedDiv(std::int32_t numer, std::int32_t denom, std::uint32_t& out_quot,
                      std::uint32_t& out_rem, std::uint32_t& out_abs_quot,
                      bool handle_div_zero = true) noexcept {
    if (denom == 0) {
        if (handle_div_zero) {
            out_quot = (numer < 0) ? 1u : 0xFFFF'FFFFu;
            out_rem = static_cast<std::uint32_t>(numer);
            out_abs_quot = 1u;
        }
        return;
    }
    const std::int64_t q64 = static_cast<std::int64_t>(numer) / static_cast<std::int64_t>(denom);
    const std::int64_t r64 = static_cast<std::int64_t>(numer) % static_cast<std::int64_t>(denom);
    out_quot = static_cast<std::uint32_t>(static_cast<std::int32_t>(q64));
    out_rem = static_cast<std::uint32_t>(static_cast<std::int32_t>(r64));
    out_abs_quot = static_cast<std::uint32_t>(q64 < 0 ? -q64 : q64);
}

template <typename Read16Fn, typename Read32Fn, typename Write16Fn, typename Write32Fn>
void CpuSet(std::uint32_t src, std::uint32_t dst, std::uint32_t cnt, Read16Fn&& read16,
            Read32Fn&& read32, Write16Fn&& write16, Write32Fn&& write32) {
    const std::uint32_t count = cnt & 0x001F'FFFFu;
    const bool fixed_src = (cnt & (1u << 24u)) != 0u;
    const bool is_32bit = (cnt & (1u << 26u)) != 0u;
    if (is_32bit) {
        src &= ~3u;
        dst &= ~3u;
        const std::uint32_t fixed_val = (fixed_src && count > 0u) ? read32(src) : 0u;
        for (std::uint32_t i = 0u; i < count; ++i) {
            const std::uint32_t val = fixed_src ? fixed_val : read32(src);
            write32(dst, val);
            dst += 4u;
            if (!fixed_src) {
                src += 4u;
            }
        }
    } else {
        src &= ~1u;
        dst &= ~1u;
        const std::uint16_t fixed_val = (fixed_src && count > 0u) ? read16(src) : 0u;
        for (std::uint32_t i = 0u; i < count; ++i) {
            const std::uint16_t val = fixed_src ? fixed_val : read16(src);
            write16(dst, val);
            dst += 2u;
            if (!fixed_src) {
                src += 2u;
            }
        }
    }
}

template <typename Read32Fn, typename Write32Fn>
void CpuFastSet(std::uint32_t src, std::uint32_t dst, std::uint32_t cnt, Read32Fn&& read32,
                Write32Fn&& write32) {
    const std::uint32_t raw_count = cnt & 0x001F'FFFFu;
    const std::uint32_t count = (raw_count + 7u) & ~7u;
    const bool fixed_src = (cnt & (1u << 24u)) != 0u;
    src &= ~3u;
    dst &= ~3u;
    const std::uint32_t fixed_val = (fixed_src && count > 0u) ? read32(src) : 0u;
    for (std::uint32_t i = 0u; i < count; ++i) {
        const std::uint32_t val = fixed_src ? fixed_val : read32(src);
        write32(dst, val);
        dst += 4u;
        if (!fixed_src) {
            src += 4u;
        }
    }
}

template <typename Read8Fn, typename Read32Fn, typename Write8Fn, typename Write16Fn>
void Lz77Decompress(std::uint32_t src, std::uint32_t dst, bool vram_16bit,
                    std::uint32_t max_decomp_size, bool check_header_magic, Read8Fn&& read8,
                    Read32Fn&& read32, Write8Fn&& write8, Write16Fn&& write16) {
    const std::uint32_t header = read32(src);
    if (check_header_magic && (header & 0xF0u) != 0x10u) {
        return;
    }
    const std::uint32_t decomp_size = std::min(header >> 8u, max_decomp_size);
    src += 4u;

    std::vector<std::uint8_t> out;
    out.reserve(decomp_size);
    std::uint64_t max_iterations = static_cast<std::uint64_t>(decomp_size) * 2ULL + 16ULL;

    while (out.size() < decomp_size && max_iterations > 0ULL) {
        --max_iterations;
        const std::uint8_t flags = read8(src++);
        for (int bit = 7; bit >= 0 && out.size() < decomp_size; --bit) {
            if (((flags >> static_cast<unsigned>(bit)) & 1u) == 0u) {
                out.push_back(read8(src++));
            } else {
                const std::uint8_t b1 = read8(src++);
                const std::uint8_t b2 = read8(src++);
                const std::uint32_t length =
                    static_cast<std::uint32_t>((b1 >> 4u) & 0x0Fu) + 3u;
                const std::uint32_t disp =
                    ((static_cast<std::uint32_t>(b1 & 0x0Fu) << 8u) | b2) + 1u;
                for (std::uint32_t j = 0u; j < length && out.size() < decomp_size; ++j) {
                    const std::uint8_t byte =
                        (disp <= out.size()) ? out[out.size() - disp] : 0u;
                    out.push_back(byte);
                }
            }
        }
    }

    if (vram_16bit) {
        std::size_t pos = 0u;
        for (; pos + 1u < out.size(); pos += 2u) {
            const auto half = static_cast<std::uint16_t>(
                static_cast<std::uint16_t>(out[pos]) |
                (static_cast<std::uint16_t>(out[pos + 1u]) << 8u));
            write16(dst + static_cast<std::uint32_t>(pos), half);
        }
        if (pos < out.size()) {
            write16(dst + static_cast<std::uint32_t>(pos), static_cast<std::uint16_t>(out[pos]));
        }
    } else {
        for (std::size_t pos = 0u; pos < out.size(); ++pos) {
            write8(dst + static_cast<std::uint32_t>(pos), out[pos]);
        }
    }
}

} // namespace Emulation::Handheld
