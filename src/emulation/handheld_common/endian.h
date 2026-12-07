// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>
#include <type_traits>

namespace Emulation::Handheld {

template <typename T>
[[nodiscard]] constexpr T ReadLe(const std::uint8_t* data) noexcept {
    static_assert(std::is_unsigned_v<T> && (sizeof(T) == 1 || sizeof(T) == 2 || sizeof(T) == 4 || sizeof(T) == 8));
    if consteval {
        if constexpr (sizeof(T) == 1) {
            return static_cast<T>(data[0]);
        } else if constexpr (sizeof(T) == 2) {
            return static_cast<T>(static_cast<std::uint16_t>(data[0]) |
                                  (static_cast<std::uint16_t>(data[1]) << 8u));
        } else if constexpr (sizeof(T) == 4) {
            return static_cast<T>(static_cast<std::uint32_t>(data[0]) |
                                  (static_cast<std::uint32_t>(data[1]) << 8u) |
                                  (static_cast<std::uint32_t>(data[2]) << 16u) |
                                  (static_cast<std::uint32_t>(data[3]) << 24u));
        } else {
            return static_cast<T>(static_cast<std::uint64_t>(ReadLe<std::uint32_t>(data)) |
                                  (static_cast<std::uint64_t>(ReadLe<std::uint32_t>(data + 4)) << 32u));
        }
    } else {
        T value{};
        std::memcpy(&value, data, sizeof(T));
        if constexpr (sizeof(T) > 1 && std::endian::native == std::endian::big) {
            value = std::byteswap(value);
        }
        return value;
    }
}

template <typename T>
[[nodiscard]] constexpr T ReadLe(std::span<const std::uint8_t> data, std::size_t offset = 0u) noexcept {
    if (offset > data.size() || (data.size() - offset) < sizeof(T)) {
        return T{0};
    }
    return ReadLe<T>(data.data() + offset);
}

template <typename T>
constexpr void WriteLe(std::uint8_t* data, T value) noexcept {
    static_assert(std::is_unsigned_v<T> && (sizeof(T) == 1 || sizeof(T) == 2 || sizeof(T) == 4 || sizeof(T) == 8));
    if consteval {
        if constexpr (sizeof(T) == 1) {
            data[0] = static_cast<std::uint8_t>(value);
        } else if constexpr (sizeof(T) == 2) {
            data[0] = static_cast<std::uint8_t>(value & 0xFFu);
            data[1] = static_cast<std::uint8_t>((value >> 8u) & 0xFFu);
        } else if constexpr (sizeof(T) == 4) {
            data[0] = static_cast<std::uint8_t>(value & 0xFFu);
            data[1] = static_cast<std::uint8_t>((value >> 8u) & 0xFFu);
            data[2] = static_cast<std::uint8_t>((value >> 16u) & 0xFFu);
            data[3] = static_cast<std::uint8_t>((value >> 24u) & 0xFFu);
        } else {
            WriteLe<std::uint32_t>(data, static_cast<std::uint32_t>(value & 0xFFFF'FFFFu));
            WriteLe<std::uint32_t>(data + 4, static_cast<std::uint32_t>(value >> 32u));
        }
    } else {
        if constexpr (sizeof(T) > 1 && std::endian::native == std::endian::big) {
            value = std::byteswap(value);
        }
        std::memcpy(data, &value, sizeof(T));
    }
}

template <typename T>
constexpr void WriteLe(std::span<std::uint8_t> data, std::size_t offset, T value) noexcept {
    if (offset > data.size() || (data.size() - offset) < sizeof(T)) {
        return;
    }
    WriteLe<T>(data.data() + offset, value);
}

[[nodiscard]] constexpr std::uint16_t ReadLe16(const std::uint8_t* data) noexcept {
    return ReadLe<std::uint16_t>(data);
}

[[nodiscard]] constexpr std::uint16_t ReadLe16(std::span<const std::uint8_t> data,
                                               std::size_t offset = 0u) noexcept {
    return ReadLe<std::uint16_t>(data, offset);
}

[[nodiscard]] constexpr std::uint32_t ReadLe32(const std::uint8_t* data) noexcept {
    return ReadLe<std::uint32_t>(data);
}

[[nodiscard]] constexpr std::uint32_t ReadLe32(std::span<const std::uint8_t> data,
                                               std::size_t offset = 0u) noexcept {
    return ReadLe<std::uint32_t>(data, offset);
}

[[nodiscard]] constexpr std::uint64_t ReadLe64(const std::uint8_t* data) noexcept {
    return ReadLe<std::uint64_t>(data);
}

[[nodiscard]] constexpr std::uint64_t ReadLe64(std::span<const std::uint8_t> data,
                                               std::size_t offset = 0u) noexcept {
    return ReadLe<std::uint64_t>(data, offset);
}

constexpr void WriteLe16(std::uint8_t* data, std::uint16_t value) noexcept {
    WriteLe<std::uint16_t>(data, value);
}

constexpr void WriteLe16(std::span<std::uint8_t> data, std::size_t offset,
                         std::uint16_t value) noexcept {
    WriteLe<std::uint16_t>(data, offset, value);
}

constexpr void WriteLe32(std::uint8_t* data, std::uint32_t value) noexcept {
    WriteLe<std::uint32_t>(data, value);
}

constexpr void WriteLe32(std::span<std::uint8_t> data, std::size_t offset,
                         std::uint32_t value) noexcept {
    WriteLe<std::uint32_t>(data, offset, value);
}

constexpr void WriteLe64(std::uint8_t* data, std::uint64_t value) noexcept {
    WriteLe<std::uint64_t>(data, value);
}

constexpr void WriteLe64(std::span<std::uint8_t> data, std::size_t offset,
                         std::uint64_t value) noexcept {
    WriteLe<std::uint64_t>(data, offset, value);
}

} // namespace Emulation::Handheld
