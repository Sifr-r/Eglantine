// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include <stdexcept>
#include <string>
#include <string_view>

#include <catch2/catch_test_macros.hpp>

#include "common/string_util.h"

namespace Common {

TEST_CASE("UTF conversions handle valid ASCII and multibyte sequences", "[common][string_util]") {
    SECTION("Empty strings") {
        CHECK(UTF8ToUTF16("").empty());
        CHECK(UTF8ToUTF32("").empty());
        CHECK(UTF16ToUTF8(std::u16string_view{}).empty());
    }

    SECTION("ASCII and embedded NULs") {
        const std::string ascii{"hello\0world", 11};
        const std::u16string expected16{u"hello\0world", 11};
        const std::u32string expected32{U"hello\0world", 11};

        CHECK(UTF8ToUTF16(ascii) == expected16);
        CHECK(UTF8ToUTF32(ascii) == expected32);
        CHECK(UTF16ToUTF8(expected16) == ascii);
    }

    SECTION("2-byte, 3-byte, and 4-byte code points") {
        // U+00E9 (2-byte), U+3042 (3-byte), U+1F600 (4-byte), U+10FFFF (max code point)
        const std::string utf8 = "\xC3\xA9\xE3\x81\x82\xF0\x9F\x98\x80\xF4\x8F\xBF\xBF";
        const std::u16string utf16 = {u'\u00E9', u'\u3042', u'\xD83D', u'\xDE00', u'\xDBFF', u'\xDFFF'};
        const std::u32string utf32 = {U'\u00E9', U'\u3042', U'\U0001F600', U'\U0010FFFF'};

        CHECK(UTF8ToUTF16(utf8) == utf16);
        CHECK(UTF8ToUTF32(utf8) == utf32);
        CHECK(UTF16ToUTF8(utf16) == utf8);
    }
}

TEST_CASE("UTF conversions throw std::range_error on malformed input", "[common][string_util]") {
    SECTION("Invalid UTF-8 sequences") {
        const std::string_view invalid_inputs[] = {
            "\x80",                 // Stray continuation byte
            "\xC0\xAF",             // Overlong 2-byte '/'
            "\xE0\x80\xAF",         // Overlong 3-byte
            "\xF0\x80\x80\xAF",     // Overlong 4-byte
            "\xC2",                 // Truncated 2-byte
            "\xE3\x81",             // Truncated 3-byte
            "\xF0\x9F\x98",         // Truncated 4-byte
            "\xED\xA0\x80",         // UTF-16 high surrogate U+D800
            "\xF4\x90\x80\x80",     // Out of range U+110000
            "\xF5\x80\x80\x80",     // Invalid leading byte > 0xF4
        };

        for (const auto input : invalid_inputs) {
            CHECK_THROWS_AS(UTF8ToUTF16(input), std::range_error);
            CHECK_THROWS_AS(UTF8ToUTF32(input), std::range_error);
        }
    }

    SECTION("Invalid UTF-16 sequences") {
        const std::u16string lone_high_end{u'\xD800'};
        const std::u16string lone_high_followed{u'\xD800', u'A'};
        const std::u16string lone_low{u'\xDC00'};

        CHECK_THROWS_AS(UTF16ToUTF8(lone_high_end), std::range_error);
        CHECK_THROWS_AS(UTF16ToUTF8(lone_high_followed), std::range_error);
        CHECK_THROWS_AS(UTF16ToUTF8(lone_low), std::range_error);
    }
}

TEST_CASE("StripQuotes and case conversion handle edge cases", "[common][string_util]") {
    CHECK(StripQuotes("") == "");
    CHECK(StripQuotes("\"") == "\"");
    CHECK(StripQuotes("\"\"") == "");
    CHECK(StripQuotes("\"hello\"") == "hello");
    CHECK(ToLower("AbC\xFF") == "abc\xFF");
    CHECK(ToUpper("aBc\xFF") == "ABC\xFF");
}

} // namespace Common
