// SPDX-FileCopyrightText: Copyright 2025 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// SPDX-FileCopyrightText: 2019 Citra Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#define VMA_IMPLEMENTATION
#include "video_core/vulkan_common/vma.h"

#include <array>
#include <cstring>
#include <limits>
#include <type_traits>
#include <catch2/catch_test_macros.hpp>
#include "common/alignment.h"
#include "common/bit_field.h"
#include "common/bit_util.h"

TEST_CASE("BitField", "[common]") {
    enum class TestEnum : u32 {
        A = 0b10111101,
        B = 0b10101110,
        C = 0b00001111,
    };

    union LEBitField {
        u32_le raw;
        BitField<0, 6, u32> a;
        BitField<6, 4, s32> b;
        BitField<10, 8, TestEnum> c;
        BitField<18, 14, u32> d;
    } le_bitfield;

    union BEBitField {
        u32_be raw;
        BitFieldBE<0, 6, u32> a;
        BitFieldBE<6, 4, s32> b;
        BitFieldBE<10, 8, TestEnum> c;
        BitFieldBE<18, 14, u32> d;
    } be_bitfield;

    static_assert(sizeof(LEBitField) == sizeof(u32));
    static_assert(sizeof(BEBitField) == sizeof(u32));
    static_assert(std::is_trivially_copyable_v<LEBitField>);
    static_assert(std::is_trivially_copyable_v<BEBitField>);

    std::array<u8, 4> raw{{
        0b01101100,
        0b11110110,
        0b10111010,
        0b11101100,
    }};

    std::memcpy(&le_bitfield, &raw, sizeof(raw));
    std::memcpy(&be_bitfield, &raw, sizeof(raw));

    // bit fields: 11101100101110'10111101'1001'101100
    REQUIRE(le_bitfield.raw == 0b11101100'10111010'11110110'01101100);
    REQUIRE(le_bitfield.a == 0b101100);
    REQUIRE(le_bitfield.b == -7); // 1001 as two's complement
    REQUIRE(le_bitfield.c == TestEnum::A);
    REQUIRE(le_bitfield.d == 0b11101100101110);

    le_bitfield.a.Assign(0b000111);
    le_bitfield.b.Assign(-1);
    le_bitfield.c.Assign(TestEnum::C);
    le_bitfield.d.Assign(0b01010101010101);
    std::memcpy(&raw, &le_bitfield, sizeof(raw));
    // bit fields: 01010101010101'00001111'1111'000111
    REQUIRE(le_bitfield.raw == 0b01010101'01010100'00111111'11000111);
    REQUIRE(raw == std::array<u8, 4>{{
                       0b11000111,
                       0b00111111,
                       0b01010100,
                       0b01010101,
                   }});

    // bit fields: 01101100111101'10101110'1011'101100
    REQUIRE(be_bitfield.raw == 0b01101100'11110110'10111010'11101100U);
    REQUIRE(be_bitfield.a == 0b101100);
    REQUIRE(be_bitfield.b == -5); // 1011 as two's complement
    REQUIRE(be_bitfield.c == TestEnum::B);
    REQUIRE(be_bitfield.d == 0b01101100111101);

    be_bitfield.a.Assign(0b000111);
    be_bitfield.b.Assign(-1);
    be_bitfield.c.Assign(TestEnum::C);
    be_bitfield.d.Assign(0b01010101010101);
    std::memcpy(&raw, &be_bitfield, sizeof(raw));
    // bit fields: 01010101010101'00001111'1111'000111
    REQUIRE(be_bitfield.raw == 0b01010101'01010100'00111111'11000111U);
    REQUIRE(raw == std::array<u8, 4>{{
                       0b01010101,
                       0b01010100,
                       0b00111111,
                       0b11000111,
                   }});
}

TEST_CASE("BitUtil", "[common]") {
    static_assert(Common::BitSize<u8>() == 8);
    static_assert(Common::BitSize<u16>() == 16);
    static_assert(Common::BitSize<u32>() == 32);
    static_assert(Common::BitSize<u64>() == 64);

    static_assert(Common::MostSignificantBit(u32{0}) == 0U);
    static_assert(Common::MostSignificantBit(u32{1}) == 0U);
    static_assert(Common::MostSignificantBit(u32{0x8000'0000U}) == 31U);
    static_assert(Common::MostSignificantBit(u64{1ULL << 63}) == 63U);

    static_assert(Common::Log2Floor(u32{0}) == 0U);
    static_assert(Common::Log2Floor(u32{1}) == 0U);
    static_assert(Common::Log2Floor(u32{8}) == 3U);
    static_assert(Common::Log2Floor(u32{15}) == 3U);
    static_assert(Common::Log2Floor(u64{1ULL << 40}) == 40ULL);

    static_assert(Common::Log2Ceil(u32{0}) == 0U);
    static_assert(Common::Log2Ceil(u32{1}) == 0U);
    static_assert(Common::Log2Ceil(u32{2}) == 1U);
    static_assert(Common::Log2Ceil(u32{3}) == 2U);
    static_assert(Common::Log2Ceil(u32{4}) == 2U);
    static_assert(Common::Log2Ceil(u32{5}) == 3U);
    static_assert(Common::Log2Ceil((std::numeric_limits<u64>::max)()) == 64ULL);

    static_assert(Common::NextPow2(u8{0}) == u8{1});
    static_assert(Common::NextPow2(u8{1}) == u8{1});
    static_assert(Common::NextPow2(u8{2}) == u8{2});
    static_assert(Common::NextPow2(u8{3}) == u8{4});
    static_assert(Common::NextPow2(u8{128}) == u8{128});
    static_assert(Common::NextPow2(u8{129}) == u8{0});
    static_assert(Common::NextPow2(u32{0}) == 1U);
    static_assert(Common::NextPow2(u32{1}) == 1U);
    static_assert(Common::NextPow2(u32{5}) == 8U);
    static_assert(Common::NextPow2(u64{0}) == 1ULL);
    static_assert(Common::NextPow2(u64{1}) == 1ULL);
    static_assert(Common::NextPow2(u64{1ULL << 63}) == (1ULL << 63));
    static_assert(Common::NextPow2(u64{(1ULL << 63) + 1ULL}) == 0ULL);
    static_assert(Common::NextPow2(s8{64}) == s8{64});
    static_assert(Common::NextPow2(s8{65}) == s8{0});
    static_assert(Common::NextPow2(s32{0x4000'0000}) == s32{0x4000'0000});
    static_assert(Common::NextPow2(s32{0x4000'0001}) == s32{0});

    static_assert(Common::Bit<0>(u32{1}));
    static_assert(!Common::Bit<1>(u32{1}));
    static_assert(Common::Bit<63>(u64{1ULL << 63}));

    static_assert(!Common::IsPowerOfTwo(0));
    static_assert(Common::IsPowerOfTwo(1));
    static_assert(Common::IsPowerOfTwo(64));
    static_assert(!Common::IsPowerOfTwo(63));
    static_assert(!Common::IsPowerOfTwo(-4));
    static_assert(Common::FloorPowerOfTwo(u32{0}) == 0U);
    static_assert(Common::FloorPowerOfTwo(u32{1}) == 1U);
    static_assert(Common::FloorPowerOfTwo(u32{15}) == 8U);

    REQUIRE(Common::NextPow2(u64{0}) == 1ULL);
    REQUIRE(Common::NextPow2(u64{1}) == 1ULL);
    REQUIRE(Common::NextPow2(u64{0x100000001ULL}) == 0x200000000ULL);
    REQUIRE(Common::Log2Ceil(u64{0}) == 0ULL);
    REQUIRE(Common::Log2Ceil(u64{1}) == 0ULL);
    REQUIRE(Common::Log2Ceil(u64{0x100000001ULL}) == 33ULL);
    REQUIRE(Common::MostSignificantBit(u64{0}) == 0U);
    REQUIRE(Common::MostSignificantBit(u64{1ULL << 47}) == 47U);
}
