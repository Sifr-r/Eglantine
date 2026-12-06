// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// SPDX-FileCopyrightText: 2012 PPSSPP Project
// SPDX-FileCopyrightText: 2012 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

// Official git repository and contact information can be found at
// https://github.com/hrydgard/ppsspp and http://www.ppsspp.org/.

#pragma once

#include <bit>
#include <compare>
#include <concepts>
#include <cstdlib>
#include <cstring>
#include <type_traits>
#include "common/common_types.h"

namespace Common {

#if defined(__Bitrig__) || defined(__OpenBSD__)
// We'll redefine swap16, swap32, swap64 as inline functions
// but OpenBSD is like "wow I bring my own stuff"
// It would be nice if we could use them without C++ namespace shenanigans
// But alas :)
#undef swap16
#undef swap32
#undef swap64
#endif

#if defined(_MSC_VER)
[[nodiscard]] inline u16 swap16(u16 data) noexcept {
    return _byteswap_ushort(data);
}
[[nodiscard]] inline u32 swap32(u32 data) noexcept {
    return _byteswap_ulong(data);
}
[[nodiscard]] inline u64 swap64(u64 data) noexcept {
    return _byteswap_uint64(data);
}
#elif defined(__clang__) || defined(__GNUC__)
[[nodiscard]] inline u16 swap16(u16 data) noexcept {
    return __builtin_bswap16(data);
}
[[nodiscard]] inline u32 swap32(u32 data) noexcept {
    return __builtin_bswap32(data);
}
[[nodiscard]] inline u64 swap64(u64 data) noexcept {
    return __builtin_bswap64(data);
}
#else
// Generic implementation - compiler will optimise these into their respective
// __builtin_byteswapXX() and such; if not, the compiler is stupid and we probably
// have bigger problems to worry about :)
[[nodiscard]] inline u16 swap16(u16 data) noexcept {
    return (data >> 8) | (data << 8);
}
[[nodiscard]] inline u32 swap32(u32 data) noexcept {
    return ((data & 0xFF000000U) >> 24) | ((data & 0x00FF0000U) >> 8) |
           ((data & 0x0000FF00U) << 8) | ((data & 0x000000FFU) << 24);
}
[[nodiscard]] inline u64 swap64(u64 data) noexcept {
    return ((data & 0xFF00000000000000ULL) >> 56) | ((data & 0x00FF000000000000ULL) >> 40) |
           ((data & 0x0000FF0000000000ULL) >> 24) | ((data & 0x000000FF00000000ULL) >> 8) |
           ((data & 0x00000000FF000000ULL) << 8) | ((data & 0x0000000000FF0000ULL) << 24) |
           ((data & 0x000000000000FF00ULL) << 40) | ((data & 0x00000000000000FFULL) << 56);
}
#endif

template <typename T>
    requires (std::is_trivially_copyable_v<T> &&
              (sizeof(T) == 1 || sizeof(T) == 2 || sizeof(T) == 4 || sizeof(T) == 8))
[[nodiscard]] inline T ByteSwap(T value) noexcept {
    if constexpr (sizeof(T) == 1) {
        return value;
    } else if constexpr (sizeof(T) == 2) {
        return std::bit_cast<T>(swap16(std::bit_cast<u16>(value)));
    } else if constexpr (sizeof(T) == 4) {
        return std::bit_cast<T>(swap32(std::bit_cast<u32>(value)));
    } else if constexpr (sizeof(T) == 8) {
        return std::bit_cast<T>(swap64(std::bit_cast<u64>(value)));
    }
}

[[nodiscard]] inline float swapf(float f) noexcept {
    return ByteSwap(f);
}

[[nodiscard]] inline double swapd(double f) noexcept {
    return ByteSwap(f);
}

} // Namespace Common

template <typename T, typename F>
struct SwapStructT {
    using SwappedT = SwapStructT;

protected:
    T value;

    static T swap(T v) {
        return F::swap(v);
    }

public:
    T swap() const {
        return swap(value);
    }
    SwapStructT() = default;
    SwapStructT(const T& v) : value(swap(v)) {}

    template <typename S>
    SwappedT& operator=(const S& source) {
        value = swap(static_cast<T>(source));
        return *this;
    }

    operator s8() const {
        return static_cast<s8>(swap());
    }
    operator u8() const {
        return static_cast<u8>(swap());
    }
    operator s16() const {
        return static_cast<s16>(swap());
    }
    operator u16() const {
        return static_cast<u16>(swap());
    }
    operator s32() const {
        return static_cast<s32>(swap());
    }
    operator u32() const {
        return static_cast<u32>(swap());
    }
    operator s64() const {
        return static_cast<s64>(swap());
    }
    operator u64() const {
        return static_cast<u64>(swap());
    }
    operator float() const {
        return static_cast<float>(swap());
    }
    operator double() const {
        return static_cast<double>(swap());
    }

    // Unary
    SwappedT operator+() const {
        return +swap();
    }
    SwappedT operator-() const {
        return -swap();
    }
    SwappedT operator!() const {
        return !swap();
    }
    SwappedT operator~() const {
        return ~swap();
    }

    // Increment / decrement
    SwappedT& operator++() {
        value = swap(swap() + 1);
        return *this;
    }
    SwappedT& operator--() {
        value = swap(swap() - 1);
        return *this;
    }
    SwappedT operator++(int) {
        SwappedT old = *this;
        value = swap(swap() + 1);
        return old;
    }
    SwappedT operator--(int) {
        SwappedT old = *this;
        value = swap(swap() - 1);
        return old;
    }

    // Compound assignment
    SwappedT& operator+=(const SwappedT& i) {
        value = swap(swap() + i.swap());
        return *this;
    }
    template <typename S>
    SwappedT& operator+=(const S& i) {
        value = swap(swap() + static_cast<T>(i));
        return *this;
    }
    SwappedT& operator-=(const SwappedT& i) {
        value = swap(swap() - i.swap());
        return *this;
    }
    template <typename S>
    SwappedT& operator-=(const S& i) {
        value = swap(swap() - static_cast<T>(i));
        return *this;
    }
    SwappedT& operator&=(const SwappedT& b) {
        value = swap(swap() & b.swap());
        return *this;
    }
    template <typename S>
    SwappedT& operator&=(const S& b) {
        value = swap(swap() & b);
        return *this;
    }
    SwappedT& operator|=(const SwappedT& b) {
        value = swap(swap() | b.swap());
        return *this;
    }
    template <typename S>
    SwappedT& operator|=(const S& b) {
        value = swap(swap() | b);
        return *this;
    }
    SwappedT& operator^=(const SwappedT& b) {
        value = swap(swap() ^ b.swap());
        return *this;
    }
    template <typename S>
    SwappedT& operator^=(const S& b) {
        value = swap(swap() ^ b);
        return *this;
    }
    template <typename S>
    SwappedT& operator<<=(const S& b) {
        value = swap(swap() << b);
        return *this;
    }
    template <typename S>
    SwappedT& operator>>=(const S& b) {
        value = swap(swap() >> b);
        return *this;
    }

    // Binary arithmetic (hidden friends)
    friend SwappedT operator+(const SwappedT& lhs, const SwappedT& rhs) {
        return lhs.swap() + rhs.swap();
    }
    template <typename S>
        requires (!std::same_as<std::remove_cvref_t<S>, SwappedT>)
    friend SwappedT operator+(const SwappedT& lhs, const S& rhs) {
        return lhs.swap() + static_cast<T>(rhs);
    }
    template <typename S>
        requires (!std::same_as<std::remove_cvref_t<S>, SwappedT>)
    friend S operator+(const S& lhs, const SwappedT& rhs) {
        return lhs + rhs.swap();
    }

    friend SwappedT operator-(const SwappedT& lhs, const SwappedT& rhs) {
        return lhs.swap() - rhs.swap();
    }
    template <typename S>
        requires (!std::same_as<std::remove_cvref_t<S>, SwappedT>)
    friend SwappedT operator-(const SwappedT& lhs, const S& rhs) {
        return lhs.swap() - static_cast<T>(rhs);
    }
    template <typename S>
        requires (!std::same_as<std::remove_cvref_t<S>, SwappedT>)
    friend S operator-(const S& lhs, const SwappedT& rhs) {
        return lhs - rhs.swap();
    }

    friend SwappedT operator*(const SwappedT& lhs, const SwappedT& rhs) {
        return lhs.swap() * rhs.swap();
    }
    template <typename S>
        requires (!std::same_as<std::remove_cvref_t<S>, SwappedT>)
    friend SwappedT operator*(const SwappedT& lhs, const S& rhs) {
        return lhs.swap() * rhs;
    }
    template <typename S>
        requires (!std::same_as<std::remove_cvref_t<S>, SwappedT>)
    friend S operator*(const S& lhs, const SwappedT& rhs) {
        return lhs * rhs.swap();
    }

    friend SwappedT operator/(const SwappedT& lhs, const SwappedT& rhs) {
        return lhs.swap() / rhs.swap();
    }
    template <typename S>
        requires (!std::same_as<std::remove_cvref_t<S>, SwappedT>)
    friend SwappedT operator/(const SwappedT& lhs, const S& rhs) {
        return lhs.swap() / rhs;
    }
    template <typename S>
        requires (!std::same_as<std::remove_cvref_t<S>, SwappedT>)
    friend S operator/(const S& lhs, const SwappedT& rhs) {
        return lhs / rhs.swap();
    }

    template <typename S>
        requires (!std::same_as<std::remove_cvref_t<S>, SwappedT>)
    friend S operator%(const S& lhs, const SwappedT& rhs) {
        return lhs % rhs.swap();
    }

    // External compound assignment (hidden friends)
    template <typename S>
        requires (!std::same_as<std::remove_cvref_t<S>, SwappedT>)
    friend S& operator+=(S& lhs, const SwappedT& rhs) {
        lhs += rhs.swap();
        return lhs;
    }
    template <typename S>
        requires (!std::same_as<std::remove_cvref_t<S>, SwappedT>)
    friend S& operator-=(S& lhs, const SwappedT& rhs) {
        lhs -= rhs.swap();
        return lhs;
    }

    // Bitwise (hidden friends)
    friend SwappedT operator&(const SwappedT& lhs, const SwappedT& rhs) {
        return lhs.swap() & rhs.swap();
    }
    template <typename S>
        requires (!std::same_as<std::remove_cvref_t<S>, SwappedT>)
    friend SwappedT operator&(const SwappedT& lhs, const S& rhs) {
        return lhs.swap() & rhs;
    }
    template <typename S>
        requires (!std::same_as<std::remove_cvref_t<S>, SwappedT>)
    friend S operator&(const S& lhs, const SwappedT& rhs) {
        return lhs & rhs.swap();
    }

    friend SwappedT operator|(const SwappedT& lhs, const SwappedT& rhs) {
        return lhs.swap() | rhs.swap();
    }
    template <typename S>
        requires (!std::same_as<std::remove_cvref_t<S>, SwappedT>)
    friend SwappedT operator|(const SwappedT& lhs, const S& rhs) {
        return lhs.swap() | rhs;
    }

    friend SwappedT operator^(const SwappedT& lhs, const SwappedT& rhs) {
        return lhs.swap() ^ rhs.swap();
    }
    template <typename S>
        requires (!std::same_as<std::remove_cvref_t<S>, SwappedT>)
    friend SwappedT operator^(const SwappedT& lhs, const S& rhs) {
        return lhs.swap() ^ rhs;
    }

    template <typename S>
    SwappedT operator<<(const S& b) const {
        return swap() << b;
    }
    template <typename S>
    SwappedT operator>>(const S& b) const {
        return swap() >> b;
    }

    // Comparison (C++20 hidden friends)
    friend bool operator==(const SwappedT& lhs, const SwappedT& rhs) {
        return lhs.swap() == rhs.swap();
    }
    friend auto operator<=>(const SwappedT& lhs, const SwappedT& rhs) {
        return lhs.swap() <=> rhs.swap();
    }
    template <typename S>
        requires (!std::same_as<std::remove_cvref_t<S>, SwappedT>)
    friend bool operator==(const SwappedT& lhs, const S& rhs) {
        return lhs.swap() == rhs;
    }
    template <typename S>
        requires (!std::same_as<std::remove_cvref_t<S>, SwappedT>)
    friend auto operator<=>(const SwappedT& lhs, const S& rhs) {
        return lhs.swap() <=> rhs;
    }
};

template <typename T>
struct Swap64T {
    static T swap(T x) {
        return Common::ByteSwap(x);
    }
};

template <typename T>
struct Swap32T {
    static T swap(T x) {
        return Common::ByteSwap(x);
    }
};

template <typename T>
struct Swap16T {
    static T swap(T x) {
        return Common::ByteSwap(x);
    }
};

template <typename T>
struct SwapFloatT {
    static T swap(T x) {
        return Common::ByteSwap(x);
    }
};

template <typename T>
struct SwapDoubleT {
    static T swap(T x) {
        return Common::ByteSwap(x);
    }
};

template <typename T>
struct SwapEnumT {
    static_assert(std::is_enum_v<T>);
    using base = std::underlying_type_t<T>;

public:
    SwapEnumT() = default;
    SwapEnumT(const T& v) : value(swap(v)) {}

    SwapEnumT& operator=(const T& v) {
        value = swap(v);
        return *this;
    }

    operator T() const {
        return swap(value);
    }

    explicit operator base() const {
        return base(swap(value));
    }

protected:
    T value{};
    static T swap(T x) {
        return static_cast<T>(Common::ByteSwap(static_cast<base>(x)));
    }
};

struct SwapTag {}; // Use the different endianness from the system
struct KeepTag {}; // Use the same endianness as the system

template <typename T, typename Tag>
struct AddEndian;

// KeepTag specializations

template <typename T>
struct AddEndian<T, KeepTag> {
    using type = T;
};

// SwapTag specializations

template <>
struct AddEndian<u8, SwapTag> {
    using type = u8;
};

template <>
struct AddEndian<u16, SwapTag> {
    using type = SwapStructT<u16, Swap16T<u16>>;
};

template <>
struct AddEndian<u32, SwapTag> {
    using type = SwapStructT<u32, Swap32T<u32>>;
};

template <>
struct AddEndian<u64, SwapTag> {
    using type = SwapStructT<u64, Swap64T<u64>>;
};

template <>
struct AddEndian<s8, SwapTag> {
    using type = s8;
};

template <>
struct AddEndian<s16, SwapTag> {
    using type = SwapStructT<s16, Swap16T<s16>>;
};

template <>
struct AddEndian<s32, SwapTag> {
    using type = SwapStructT<s32, Swap32T<s32>>;
};

template <>
struct AddEndian<s64, SwapTag> {
    using type = SwapStructT<s64, Swap64T<s64>>;
};

template <>
struct AddEndian<float, SwapTag> {
    using type = SwapStructT<float, SwapFloatT<float>>;
};

template <>
struct AddEndian<double, SwapTag> {
    using type = SwapStructT<double, SwapDoubleT<double>>;
};

template <typename T>
struct AddEndian<T, SwapTag> {
    static_assert(std::is_enum_v<T>);
    using type = SwapEnumT<T>;
};

// Alias LETag/BETag as KeepTag/SwapTag depending on the system
using LETag = std::conditional_t<std::endian::native == std::endian::little, KeepTag, SwapTag>;
using BETag = std::conditional_t<std::endian::native == std::endian::big, KeepTag, SwapTag>;

// Aliases for LE types
using u16_le = AddEndian<u16, LETag>::type;
using u32_le = AddEndian<u32, LETag>::type;
using u64_le = AddEndian<u64, LETag>::type;

using s16_le = AddEndian<s16, LETag>::type;
using s32_le = AddEndian<s32, LETag>::type;
using s64_le = AddEndian<s64, LETag>::type;

template <typename T>
using enum_le = std::enable_if_t<std::is_enum_v<T>, typename AddEndian<T, LETag>::type>;

using float_le = AddEndian<float, LETag>::type;
using double_le = AddEndian<double, LETag>::type;

// Aliases for BE types
using u16_be = AddEndian<u16, BETag>::type;
using u32_be = AddEndian<u32, BETag>::type;
using u64_be = AddEndian<u64, BETag>::type;

using s16_be = AddEndian<s16, BETag>::type;
using s32_be = AddEndian<s32, BETag>::type;
using s64_be = AddEndian<s64, BETag>::type;

template <typename T>
using enum_be = std::enable_if_t<std::is_enum_v<T>, typename AddEndian<T, BETag>::type>;

using float_be = AddEndian<float, BETag>::type;
using double_be = AddEndian<double, BETag>::type;
