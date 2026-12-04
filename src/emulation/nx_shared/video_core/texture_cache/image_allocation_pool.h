// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <cassert>
#include <cstddef>
#include <deque>
#include <iterator>
#include <list>
#include <optional>
#include <unordered_map>
#include <utility>

#include "common/common_types.h"
#include "video_core/surface.h"
#include "video_core/texture_cache/image_info.h"

namespace VideoCommon {

struct ImageAllocationKey {
    PixelFormat format;
    Extent3D size;
    bool operator==(const ImageAllocationKey&) const noexcept = default;
};

inline std::optional<ImageAllocationKey> ReusableImageAllocationKey(const ImageInfo& info) {
    if (!info.native_tiling || info.type != ImageType::e2D || info.resources.levels != 1 ||
        info.resources.layers != 1 || info.num_samples != 1 || info.is_sparse ||
        info.size.width == 0 || info.size.height == 0 || info.size.depth != 1 ||
        info.format == PixelFormat::Invalid || VideoCore::Surface::DefaultBlockWidth(info.format) != 1 ||
        VideoCore::Surface::DefaultBlockHeight(info.format) != 1) {
        return std::nullopt;
    }
    return ImageAllocationKey{info.format, info.size};
}

// Holds completed allocations only. Rejected resources remain owned by the caller.
template <typename Resource>
class ImageAllocationPool {
public:
    ImageAllocationPool(u64 max_bytes_, size_t max_entries_, u64 max_age_)
        : max_bytes{max_bytes_}, max_entries{max_entries_}, max_age{max_age_} {}

    template <typename IsFree>
    bool Recycle(const ImageAllocationKey& key, Resource& resource, u64 size, u64 tick,
                 IsFree&& is_free, u64 block_id = 0, u64 block_bytes = 0) {
        const u64 budget_bytes = block_bytes != 0 ? block_bytes : size;
        if (under_pressure || size == 0 || budget_bytes > max_bytes || max_entries == 0 ||
            !is_free(tick)) {
            return false;
        }
        const auto extra_bytes = [&] {
            return HasBlock(block_id) ? u64{0} : budget_bytes;
        };
        while (!entries.empty() &&
               (bytes > max_bytes - extra_bytes() || entries.size() >= max_entries)) {
            RemoveOldest();
            ++evicted;
        }
        bytes += extra_bytes();
        allocation_bytes += size;
        entries.push_back({key, std::move(resource), size, frame, block_id, budget_bytes});
        by_key[key].push_back(std::prev(entries.end()));
        if (block_id != 0) {
            ++block_counts[block_id];
        }
        ++recycled;
        return true;
    }

    Resource Acquire(const ImageAllocationKey& key) {
        const auto bucket_it = by_key.find(key);
        if (bucket_it == by_key.end() || bucket_it->second.empty()) {
            ++misses;
            return {};
        }
        const auto entry_it = bucket_it->second.front();
        bucket_it->second.pop_front();
        if (bucket_it->second.empty()) {
            by_key.erase(bucket_it);
        }
        Resource resource = std::move(entry_it->resource);
        RemoveEntry(entry_it);
        ++hits;
        return resource;
    }

    void Tick(bool pressure) {
        ++frame;
        under_pressure = pressure;
        if (pressure) {
            entries.clear();
            by_key.clear();
            block_counts.clear();
            bytes = allocation_bytes = 0;
        } else {
            while (!entries.empty() && frame - entries.front().frame > max_age) {
                RemoveOldest();
            }
        }
    }

    u64 Bytes() const { return bytes; }
    u64 AllocationBytes() const { return allocation_bytes; }
    size_t Size() const { return entries.size(); }
    u64 Hits() const { return hits; }
    u64 Misses() const { return misses; }
    u64 Recycled() const { return recycled; }
    u64 Evicted() const { return evicted; }

private:
    struct KeyHash {
        size_t operator()(const ImageAllocationKey& key) const noexcept {
            const auto combine = [](u64 seed, u64 value) noexcept {
                return seed ^ (value + 0x9e3779b97f4a7c15ULL + (seed << 6) + (seed >> 2));
            };
            u64 hash = static_cast<u64>(key.format);
            hash = combine(hash, key.size.width);
            hash = combine(hash, key.size.height);
            hash = combine(hash, key.size.depth);
            return static_cast<size_t>(hash);
        }
    };
    struct Entry {
        ImageAllocationKey key;
        Resource resource;
        u64 bytes;
        u64 frame;
        u64 block_id;
        u64 budget_bytes;
    };
    bool HasBlock(u64 block_id) const {
        return block_id != 0 && block_counts.contains(block_id);
    }
    void RemoveOldest() {
        assert(!entries.empty());
        const auto entry_it = entries.begin();
        const auto bucket_it = by_key.find(entry_it->key);
        assert(bucket_it != by_key.end() && !bucket_it->second.empty() &&
               bucket_it->second.front() == entry_it);
        bucket_it->second.pop_front();
        if (bucket_it->second.empty()) {
            by_key.erase(bucket_it);
        }
        RemoveEntry(entry_it);
    }
    void RemoveEntry(typename std::list<Entry>::iterator entry_it) {
        const auto& entry = *entry_it;
        if (entry.block_id == 0) {
            bytes -= entry.budget_bytes;
        } else {
            const auto count_it = block_counts.find(entry.block_id);
            assert(count_it != block_counts.end() && count_it->second > 0);
            if (--count_it->second == 0) {
                block_counts.erase(count_it);
                bytes -= entry.budget_bytes;
            }
        }
        allocation_bytes -= entry.bytes;
        entries.erase(entry_it);
    }
    std::list<Entry> entries;
    std::unordered_map<ImageAllocationKey, std::deque<typename std::list<Entry>::iterator>, KeyHash>
        by_key;
    std::unordered_map<u64, u32> block_counts;
    u64 max_bytes;
    size_t max_entries;
    u64 max_age;
    u64 bytes{};
    u64 allocation_bytes{};
    u64 frame{};
    u64 hits{};
    u64 misses{};
    u64 recycled{};
    u64 evicted{};
    bool under_pressure{};
};

} // namespace VideoCommon
