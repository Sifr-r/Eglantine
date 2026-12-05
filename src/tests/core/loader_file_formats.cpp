// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include <algorithm>
#include <array>
#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>
#include <catch2/catch_test_macros.hpp>

#include "core/crypto/ncz_decompressor.h"
#include "core/file_sys/vfs/vfs_vector.h"
#include "core/loader/loader.h"

TEST_CASE("Loader file extensions preserve frontend scan policies", "[loader-formats]") {
    using Loader::FileExtensionUse;
    using Loader::FileType;

    const std::vector<std::string> desktop{
        "nro", "nso", "nca", "xci", "xcz", "nsp", "nsz", "nup", "kip",
    };
    const std::vector<std::string> android_games{"nro", "nca", "xci", "xcz", "nsp", "nsz", "nup"};
    const std::vector<std::string> android_content{"xci", "xcz", "nsp", "nsz"};

    CHECK(Loader::GetFileExtensions(FileExtensionUse::DesktopGame) == desktop);
    CHECK(Loader::GetFileExtensions(FileExtensionUse::AndroidGame) == android_games);
    CHECK(Loader::GetFileExtensions(FileExtensionUse::AndroidExternalContent) == android_content);

    const std::pair<const char*, FileType> recognized[]{
        {"title.nro", FileType::NRO}, {"title.nso", FileType::NSO}, {"title.nca", FileType::NCA},
        {"title.xci", FileType::XCI}, {"title.xcz", FileType::XCZ}, {"title.nsp", FileType::NSP},
        {"title.nsz", FileType::NSZ}, {"title.nup", FileType::NUP}, {"title.kip", FileType::KIP},
    };
    for (const auto& [filename, type] : recognized) {
        CHECK(Loader::GuessFromFilename(filename) == type);
    }
}

TEST_CASE("Loader filename guesses retain special names and ignore extension case",
          "[loader-formats]") {
    using Loader::FileType;

    CHECK(Loader::GuessFromFilename("title.NuP") == FileType::NUP);
    CHECK(Loader::GuessFromFilename("main") == FileType::DeconstructedRomDirectory);
    CHECK(Loader::GuessFromFilename("00") == FileType::NCA);
    CHECK(Loader::GuessFromFilename("title.nax") == FileType::Unknown);
    CHECK(Loader::GuessFromFilename("title.unknown") == FileType::Unknown);
}

namespace {

void WriteLe64(std::vector<u8>& buf, std::size_t off, u64 value) {
    for (std::size_t i = 0; i < 8; ++i) {
        buf[off + i] = static_cast<u8>((value >> (i * 8)) & 0xFF);
    }
}

void WriteLe32(std::vector<u8>& buf, std::size_t off, u32 value) {
    for (std::size_t i = 0; i < 4; ++i) {
        buf[off + i] = static_cast<u8>((value >> (i * 8)) & 0xFF);
    }
}

FileSys::VirtualFile MakeSyntheticBlockNcz(u64 section_offset, u64 section_size, u8 exponent,
                                           std::vector<u8> payload) {
    constexpr std::size_t kHeaderSize = 0x4000;
    constexpr std::size_t kSectionSize = 0x40;
    constexpr std::size_t kBlockFixed = 0x18;
    std::vector<u8> raw(kHeaderSize + 16 + kSectionSize + kBlockFixed + 4 + payload.size(), 0);
    // NCA header fill.
    for (std::size_t i = 0; i < kHeaderSize; ++i) {
        raw[i] = static_cast<u8>(i & 0xFF);
    }
    // NCZSECTN header.
    static constexpr std::array<u8, 8> kSectn{'N', 'C', 'Z', 'S', 'E', 'C', 'T', 'N'};
    std::copy(kSectn.begin(), kSectn.end(), raw.begin() + kHeaderSize);
    WriteLe64(raw, kHeaderSize + 8, 1);
    // Single unencrypted section.
    const std::size_t sec_off = kHeaderSize + 16;
    WriteLe64(raw, sec_off, section_offset);
    WriteLe64(raw, sec_off + 8, section_size);
    WriteLe64(raw, sec_off + 16, 1); // crypto_type = 1 (plaintext)
    // NCZBLOCK header.
    const std::size_t blk_off = sec_off + kSectionSize;
    static constexpr std::array<u8, 8> kBlock{'N', 'C', 'Z', 'B', 'L', 'O', 'C', 'K'};
    std::copy(kBlock.begin(), kBlock.end(), raw.begin() + blk_off);
    raw[blk_off + 8] = 2;
    raw[blk_off + 9] = 1;
    raw[blk_off + 10] = 0;
    raw[blk_off + 11] = exponent;
    WriteLe32(raw, blk_off + 12, 1); // 1 block
    WriteLe64(raw, blk_off + 16, payload.size());
    WriteLe32(raw, blk_off + kBlockFixed, static_cast<u32>(payload.size()));
    std::copy(payload.begin(), payload.end(), raw.begin() + blk_off + kBlockFixed + 4);
    return std::make_shared<FileSys::VectorVfsFile>(std::move(raw), "test.ncz");
}

} // Anonymous namespace

TEST_CASE("NCZ decompressor validates block exponents and section offset overflow",
          "[loader-formats][ncz]") {
    std::vector<u8> payload(64);
    for (std::size_t i = 0; i < payload.size(); ++i) {
        payload[i] = static_cast<u8>(0x30 + i);
    }

    // Valid minimal NCZBLOCK with exponent 14 succeeds and reads expected payload bytes.
    const auto valid = MakeSyntheticBlockNcz(0x4000, payload.size(), 14, payload);
    REQUIRE(Core::Crypto::IsBlockCompressedNCZ(valid));
    const auto opened = Core::Crypto::DecompressNCZ(valid, "test.nca");
    REQUIRE(opened != nullptr);
    REQUIRE(opened->GetSize() == 0x4000 + payload.size());
    std::vector<u8> read_back(payload.size());
    REQUIRE(opened->Read(read_back.data(), read_back.size(), 0x4000) == payload.size());
    CHECK(read_back == payload);

    // Out-of-range block exponents (including >= 64 which previously triggered shift UB).
    for (const u8 bad_exp : {u8{0}, u8{13}, u8{33}, u8{64}, u8{255}}) {
        CAPTURE(bad_exp);
        const auto bad = MakeSyntheticBlockNcz(0x4000, payload.size(), bad_exp, payload);
        CHECK_FALSE(Core::Crypto::IsBlockCompressedNCZ(bad));
        CHECK(Core::Crypto::DecompressNCZ(bad, "bad.nca") == nullptr);
    }

    // Section offset + size overflowing signed 64-bit max (previously passed UINT64_MAX check).
    const auto s64_overflow =
        MakeSyntheticBlockNcz(0x7000000000000000ULL, 0x7000000000000000ULL, 14, payload);
    CHECK_FALSE(Core::Crypto::IsBlockCompressedNCZ(s64_overflow));
    CHECK(Core::Crypto::DecompressNCZ(s64_overflow, "overflow.nca") == nullptr);
    CHECK(Core::Crypto::DecompressNCZForInstall(s64_overflow, "overflow.nca") == nullptr);

    // Negative-signed section offset (high bit set).
    const auto high_bit = MakeSyntheticBlockNcz(0x8000000000000000ULL, payload.size(), 14, payload);
    CHECK_FALSE(Core::Crypto::IsBlockCompressedNCZ(high_bit));
    CHECK(Core::Crypto::DecompressNCZ(high_bit, "highbit.nca") == nullptr);
}
