// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include <array>
#include <cstddef>
#include <vector>
#include <catch2/catch_test_macros.hpp>

#include "video_core/renderer_vulkan/vk_staging_bucket.h"

namespace {

constexpr size_t KiB = 1024;
constexpr size_t MiB = 1024 * KiB;

} // namespace

TEST_CASE("StagingBucketIndex and StagingBucketSize boundaries",
          "[video_core][staging_buffer_bucket]") {
    using Vulkan::STAGING_LARGE_BUCKET_THRESHOLD;
    using Vulkan::STAGING_MIN_BUCKET_SIZE;
    using Vulkan::STAGING_NUM_BUCKETS;
    using Vulkan::StagingBucketIndex;
    using Vulkan::StagingBucketSize;

    REQUIRE(STAGING_NUM_BUCKETS == 61);
    REQUIRE(STAGING_MIN_BUCKET_SIZE == 1024);

    // Minimum bucket covers 0..1024
    REQUIRE(StagingBucketIndex(0) == 0);
    REQUIRE(StagingBucketIndex(1) == 0);
    REQUIRE(StagingBucketIndex(1024) == 0);
    REQUIRE(StagingBucketSize(0) == 1024);

    // First octave sub-buckets (1536 and 2048)
    REQUIRE(StagingBucketIndex(1025) == 1);
    REQUIRE(StagingBucketIndex(1536) == 1);
    REQUIRE(StagingBucketSize(1) == 1536);

    REQUIRE(StagingBucketIndex(1537) == 2);
    REQUIRE(StagingBucketIndex(2048) == 2);
    REQUIRE(StagingBucketSize(2) == 2048);

    // 1 MiB threshold
    REQUIRE(StagingBucketIndex(1 * MiB) == STAGING_LARGE_BUCKET_THRESHOLD);
    REQUIRE(StagingBucketSize(STAGING_LARGE_BUCKET_THRESHOLD) == 1 * MiB);

    REQUIRE(StagingBucketIndex(1 * MiB + 1) == STAGING_LARGE_BUCKET_THRESHOLD + 1);
    REQUIRE(StagingBucketSize(STAGING_LARGE_BUCKET_THRESHOLD + 1) == 1536 * KiB);

    // 16 MiB / 24 MiB / 32 MiB boundaries
    const size_t b16 = StagingBucketIndex(16 * MiB);
    REQUIRE(StagingBucketSize(b16) == 16 * MiB);
    REQUIRE(StagingBucketIndex(16 * MiB + 1) == b16 + 1);
    REQUIRE(StagingBucketSize(b16 + 1) == 24 * MiB);
    REQUIRE(StagingBucketIndex(24 * MiB) == b16 + 1);
    REQUIRE(StagingBucketIndex(24 * MiB + 1) == b16 + 2);
    REQUIRE(StagingBucketSize(b16 + 2) == 32 * MiB);
    REQUIRE(StagingBucketIndex(32 * MiB) == b16 + 2);

    // > 4 GiB size: verify no 32-bit truncation
    constexpr size_t five_gib = size_t{5} << 30;
    const size_t b5g = StagingBucketIndex(five_gib);
    REQUIRE(b5g < STAGING_NUM_BUCKETS);
    REQUIRE(StagingBucketSize(b5g) == (size_t{6} << 30));
    REQUIRE(StagingBucketSize(b5g) >= five_gib);

    // Clamping at STAGING_NUM_BUCKETS
    REQUIRE(StagingBucketSize(STAGING_NUM_BUCKETS) ==
            StagingBucketSize(STAGING_NUM_BUCKETS - 1));
}

TEST_CASE("StagingBucketSize bounds and alignment for sampled sizes",
          "[video_core][staging_buffer_bucket]") {
    using Vulkan::StagingBucketIndex;
    using Vulkan::StagingBucketSize;

    std::vector<size_t> samples;
    for (size_t s = 1025; s <= 64 * KiB; s += 127) {
        samples.push_back(s);
    }
    for (size_t s = 64 * KiB + 1; s <= 64 * MiB; s += s / 7 + 13) {
        samples.push_back(s);
    }
    for (size_t shift = 10; shift <= 26; ++shift) {
        const size_t pow2 = size_t{1} << shift;
        const size_t mid = pow2 + (pow2 >> 1);
        samples.push_back(pow2);
        samples.push_back(pow2 + 1);
        samples.push_back(mid);
        samples.push_back(mid + 1);
    }

    for (const size_t s : samples) {
        const size_t bucket = StagingBucketIndex(s);
        const size_t bucket_size = StagingBucketSize(bucket);
        INFO("size=" << s << " bucket=" << bucket << " bucket_size=" << bucket_size);
        REQUIRE(bucket_size >= s);
        REQUIRE(bucket_size % 256 == 0);
        REQUIRE(bucket_size < s + (s / 2) + 512);
    }
}

TEST_CASE("NextOccupiedSmallBucket traversal and wrapping",
          "[video_core][staging_buffer_bucket]") {
    using Vulkan::NextOccupiedSmallBucket;
    using Vulkan::STAGING_LARGE_BUCKET_MASK;
    using Vulkan::STAGING_LARGE_BUCKET_THRESHOLD;

    // Empty mask returns nullopt
    REQUIRE(!NextOccupiedSmallBucket(0, 0).has_value());
    REQUIRE(!NextOccupiedSmallBucket(0, 7).has_value());

    // Large-bucket-only bits are ignored
    REQUIRE(!NextOccupiedSmallBucket(STAGING_LARGE_BUCKET_MASK, 0).has_value());
    REQUIRE(!NextOccupiedSmallBucket(u64{1} << STAGING_LARGE_BUCKET_THRESHOLD, 5).has_value());
    REQUIRE(!NextOccupiedSmallBucket(u64{1} << 60, 19).has_value());

    // Occupied small buckets: 2, 7, 15, plus large bucket 25 (must be ignored)
    const u64 mask = (u64{1} << 2) | (u64{1} << 7) | (u64{1} << 15) | (u64{1} << 25);

    REQUIRE(NextOccupiedSmallBucket(mask, 0) == size_t{2});
    REQUIRE(NextOccupiedSmallBucket(mask, 2) == size_t{2});
    REQUIRE(NextOccupiedSmallBucket(mask, 3) == size_t{7});
    REQUIRE(NextOccupiedSmallBucket(mask, 7) == size_t{7});
    REQUIRE(NextOccupiedSmallBucket(mask, 8) == size_t{15});
    REQUIRE(NextOccupiedSmallBucket(mask, 15) == size_t{15});

    // Wraps around past bucket 15 back to 2
    REQUIRE(NextOccupiedSmallBucket(mask, 16) == size_t{2});
    REQUIRE(NextOccupiedSmallBucket(mask, 19) == size_t{2});
    REQUIRE(NextOccupiedSmallBucket(mask, 20) == size_t{2});
    REQUIRE(NextOccupiedSmallBucket(mask, 23) == size_t{7});
}
