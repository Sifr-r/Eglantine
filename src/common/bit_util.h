// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// SPDX-FileCopyrightText: Copyright 2018 yuzu Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <bit>
#include <climits>
#include <cstddef>
#include <type_traits>

#include "common/common_types.h"

namespace Common {

/// Gets the size of a specified type T in bits.
template <typename T>
    requires std::is_integral_v<T>
[[nodiscard]] constexpr std::size_t BitSize() noexcept {
    return sizeof(T) * CHAR_BIT;
}

template <typename T>
    requires std::is_integral_v<T>
[[nodiscard]] constexpr u32 MostSignificantBit(const T value) noexcept {
    using U = std::make_unsigned_t<T>;
    const U uval = static_cast<U>(value);
    return uval == 0 ? 0U : static_cast<u32>(std::bit_width(uval) - 1);
}

template <typename T>
    requires std::is_integral_v<T>
[[nodiscard]] constexpr T Log2Floor(const T value) noexcept {
    return static_cast<T>(MostSignificantBit<T>(value));
}

template <typename T>
    requires std::is_integral_v<T>
[[nodiscard]] constexpr T Log2Ceil(const T value) noexcept {
    if (value <= T{1}) {
        return T{0};
    }
    using U = std::make_unsigned_t<T>;
    return static_cast<T>(std::bit_width(static_cast<U>(value) - U{1}));
}

template <typename T>
    requires std::is_integral_v<T>
[[nodiscard]] constexpr T NextPow2(const T value) noexcept {
    if (value <= T{1}) {
        return T{1};
    }
    using U = std::make_unsigned_t<T>;
    const U uval = static_cast<U>(value);
    constexpr U max_pow2 = U{1} << (BitSize<U>() - (std::is_signed_v<T> ? 2 : 1));
    if (uval > max_pow2) {
        return T{0};
    }
    return static_cast<T>(std::bit_ceil(uval));
}

template <std::size_t bit_index, typename T>
    requires std::is_integral_v<T>
[[nodiscard]] constexpr bool Bit(const T value) noexcept {
    static_assert(bit_index < BitSize<T>(), "bit_index must be smaller than size of T");
    using U = std::make_unsigned_t<T>;
    return ((static_cast<U>(value) >> bit_index) & U{1}) != U{0};
}

} // namespace Common
