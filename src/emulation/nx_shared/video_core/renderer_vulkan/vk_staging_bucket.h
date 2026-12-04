// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <bit>
#include <cstddef>
#include <optional>

#include "common/common_types.h"

namespace Vulkan {

/// Minimum staging buffer bucket shift (1024 bytes, a multiple of 256-byte buffer alignment).
inline constexpr size_t STAGING_MIN_BUCKET_SHIFT = 10;
inline constexpr size_t STAGING_MIN_BUCKET_SIZE = size_t{1} << STAGING_MIN_BUCKET_SHIFT;

/// Maximum octave covered by segregated staging buckets (up to 1 TiB).
inline constexpr size_t STAGING_MAX_OCTAVE = 40;

/// Total number of segregated buckets (1 base bucket + 2 sub-buckets per octave). Fits in u64.
inline constexpr size_t STAGING_NUM_BUCKETS =
    1 + (STAGING_MAX_OCTAVE - STAGING_MIN_BUCKET_SHIFT) * 2;

/// Bucket index threshold separating small (< 1 MiB) and large (>= 1 MiB) buckets.
inline constexpr size_t STAGING_LARGE_BUCKET_THRESHOLD = 20;

inline constexpr u64 STAGING_SMALL_BUCKET_MASK = (u64{1} << STAGING_LARGE_BUCKET_THRESHOLD) - 1;
inline constexpr u64 STAGING_LARGE_BUCKET_MASK =
    (~u64{0} << STAGING_LARGE_BUCKET_THRESHOLD) & ((u64{1} << STAGING_NUM_BUCKETS) - 1);

/// Maps a requested byte size to its segregated bucket index.
[[nodiscard]] constexpr size_t StagingBucketIndex(size_t size) noexcept {
    if (size <= STAGING_MIN_BUCKET_SIZE) {
        return 0;
    }
    const size_t octave = static_cast<size_t>(std::bit_width(size - 1)) - 1;
    if (octave >= STAGING_MAX_OCTAVE) {
        return STAGING_NUM_BUCKETS - 1;
    }
    const size_t sub = ((size - 1) - (size_t{1} << octave)) >> (octave - 1);
    return 1 + (octave - STAGING_MIN_BUCKET_SHIFT) * 2 + sub;
}

/// Returns the allocation size in bytes for a given segregated bucket index.
[[nodiscard]] constexpr size_t StagingBucketSize(size_t bucket) noexcept {
    if (bucket == 0) {
        return STAGING_MIN_BUCKET_SIZE;
    }
    if (bucket >= STAGING_NUM_BUCKETS) {
        bucket = STAGING_NUM_BUCKETS - 1;
    }
    const size_t idx = bucket - 1;
    const size_t octave = STAGING_MIN_BUCKET_SHIFT + (idx >> 1);
    const size_t sub = idx & 1;
    return (size_t{1} << octave) + ((sub + 1) << (octave - 1));
}

/// Returns the next occupied small bucket (< STAGING_LARGE_BUCKET_THRESHOLD) at or after cursor,
/// wrapping around to 0 if needed, or std::nullopt if no small buckets are occupied.
[[nodiscard]] constexpr std::optional<size_t> NextOccupiedSmallBucket(u64 non_empty_mask,
                                                                      size_t cursor) noexcept {
    const u64 small = non_empty_mask & STAGING_SMALL_BUCKET_MASK;
    if (small == 0) {
        return std::nullopt;
    }
    const size_t start = cursor % STAGING_LARGE_BUCKET_THRESHOLD;
    const u64 upper = small >> start;
    if (upper != 0) {
        return start + static_cast<size_t>(std::countr_zero(upper));
    }
    return static_cast<size_t>(std::countr_zero(small));
}

} // namespace Vulkan
