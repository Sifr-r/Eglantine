// SPDX-FileCopyrightText: Copyright 2022 yuzu Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <algorithm>
#include <cstring>

#include "audio_core/renderer/behavior/behavior_info.h"
#include "audio_core/renderer/memory/memory_pool_info.h"
#include "audio_core/renderer/performance/performance_manager.h"
#include "common/common_funcs.h"

namespace AudioCore::Renderer {
namespace {

template <typename FrameHeaderVersion, typename ItemType>
void ComputeEntryAddresses(PerformanceEntryAddresses& addresses, CpuAddr translated_buffer,
                           const u8* workbuffer_data, const FrameHeaderVersion* frame_header,
                           const size_t header_count_offset, const ItemType* item) {
    addresses.translated_address = translated_buffer;
    addresses.header_entry_count_offset =
        CpuAddr(frame_header) - CpuAddr(workbuffer_data) + header_count_offset;
    addresses.entry_start_time_offset =
        CpuAddr(item) - CpuAddr(workbuffer_data) + offsetof(ItemType, start_time);
    addresses.entry_processed_time_offset =
        CpuAddr(item) - CpuAddr(workbuffer_data) + offsetof(ItemType, processed_time);
}

} // namespace

void PerformanceManager::CreateImpl(const size_t version) {
    switch (version) {
    case 1:
        impl = std::make_unique<
            PerformanceManagerImpl<PerformanceVersion::Version1, PerformanceFrameHeaderVersion1,
                                   PerformanceEntryVersion1, PerformanceDetailVersion1>>();
        break;
    case 2:
        impl = std::make_unique<
            PerformanceManagerImpl<PerformanceVersion::Version2, PerformanceFrameHeaderVersion2,
                                   PerformanceEntryVersion2, PerformanceDetailVersion2>>();
        break;
    default:
        LOG_WARNING(Service_Audio, "Invalid PerformanceMetricsDataFormat {}, creating version 1",
                    static_cast<u32>(version));
        impl = std::make_unique<
            PerformanceManagerImpl<PerformanceVersion::Version1, PerformanceFrameHeaderVersion1,
                                   PerformanceEntryVersion1, PerformanceDetailVersion1>>();
        break;
    }
}

void PerformanceManager::Initialize(std::span<u8> workbuffer, const u64 workbuffer_size,
                                    const AudioRendererParameterInternal& params,
                                    const BehaviorInfo& behavior,
                                    const MemoryPoolInfo& memory_pool) {
    CreateImpl(behavior.GetPerformanceMetricsDataFormat());
    impl->Initialize(workbuffer, workbuffer_size, params, behavior, memory_pool);
}

bool PerformanceManager::IsInitialized() const {
    if (impl) {
        return impl->IsInitialized();
    }
    return false;
}

u32 PerformanceManager::CopyHistories(u8* out_buffer, u64 out_size) {
    if (impl) {
        return impl->CopyHistories(out_buffer, out_size);
    }
    return 0;
}

bool PerformanceManager::GetNextEntry(PerformanceEntryAddresses& addresses, u32** unk,
                                      const PerformanceSysDetailType sys_detail_type,
                                      const s32 node_id) {
    if (impl) {
        return impl->GetNextEntry(addresses, unk, sys_detail_type, node_id);
    }
    return false;
}

bool PerformanceManager::GetNextEntry(PerformanceEntryAddresses& addresses,
                                      const PerformanceEntryType entry_type, const s32 node_id) {
    if (impl) {
        return impl->GetNextEntry(addresses, entry_type, node_id);
    }
    return false;
}

bool PerformanceManager::GetNextEntry(PerformanceEntryAddresses& addresses,
                                      const PerformanceDetailType detail_type,
                                      const PerformanceEntryType entry_type, const s32 node_id) {
    if (impl) {
        return impl->GetNextEntry(addresses, detail_type, entry_type, node_id);
    }
    return false;
}

void PerformanceManager::TapFrame(const bool dsp_behind, const u32 voices_dropped,
                                  const u64 rendering_start_tick) {
    if (impl) {
        impl->TapFrame(dsp_behind, voices_dropped, rendering_start_tick);
    }
}

bool PerformanceManager::IsDetailTarget(const u32 target_node_id) const {
    if (impl) {
        return impl->IsDetailTarget(target_node_id);
    }
    return false;
}

void PerformanceManager::SetDetailTarget(const u32 target_node_id) {
    if (impl) {
        impl->SetDetailTarget(target_node_id);
    }
}

template <PerformanceVersion Version, typename FrameHeaderVersion, typename EntryVersion,
          typename DetailVersion>
void PerformanceManagerImpl<Version, FrameHeaderVersion, EntryVersion, DetailVersion>::Initialize(
    std::span<u8> workbuffer_, const u64 workbuffer_size,
    const AudioRendererParameterInternal& params, const BehaviorInfo& behavior,
    const MemoryPoolInfo& memory_pool) {
    workbuffer = workbuffer_;
    entries_per_frame = params.voices + params.effects + params.sinks + params.sub_mixes + 1;
    max_detail_count = MaxDetailEntries;
    frame_size = GetRequiredBufferSizeForPerformanceMetricsPerFrame(behavior, params);
    const auto frame_count{static_cast<u32>(workbuffer_size / frame_size)};
    max_frames = frame_count > 0 ? frame_count - 1 : 0;
    translated_buffer = memory_pool.Translate(CpuAddr(workbuffer.data()), workbuffer_size);

    // The first frame is the "current" frame we're writing to.
    auto buffer_offset{workbuffer.data()};
    frame_header = reinterpret_cast<FrameHeaderVersion*>(buffer_offset);
    buffer_offset += sizeof(FrameHeaderVersion);
    entry_buffer = {reinterpret_cast<EntryVersion*>(buffer_offset), entries_per_frame};
    buffer_offset += entries_per_frame * sizeof(EntryVersion);
    detail_buffer = {reinterpret_cast<DetailVersion*>(buffer_offset), max_detail_count};

    // After the current, is a ringbuffer of history frames, the current frame will be copied here
    // before a new frame is written.
    frame_history = std::span<u8>(workbuffer.data() + frame_size, workbuffer_size - frame_size);

    // If there's room for any history frames.
    if (frame_count >= 2) {
        buffer_offset = frame_history.data();
        frame_history_header = reinterpret_cast<FrameHeaderVersion*>(buffer_offset);
        buffer_offset += sizeof(FrameHeaderVersion);
        frame_history_entries = {reinterpret_cast<EntryVersion*>(buffer_offset), entries_per_frame};
        buffer_offset += entries_per_frame * sizeof(EntryVersion);
        frame_history_details = {reinterpret_cast<DetailVersion*>(buffer_offset), max_detail_count};
    } else {
        frame_history_header = {};
        frame_history_entries = {};
        frame_history_details = {};
    }

    target_node_id = 0;
    version = PerformanceVersion(behavior.GetPerformanceMetricsDataFormat());
    entry_count = 0;
    detail_count = 0;
    frame_header->entry_count = 0;
    frame_header->detail_count = 0;
    output_frame_index = 0;
    last_output_frame_index = 0;
    is_initialized = true;
}

template <PerformanceVersion Version, typename FrameHeaderVersion, typename EntryVersion,
          typename DetailVersion>
bool PerformanceManagerImpl<Version, FrameHeaderVersion, EntryVersion,
                            DetailVersion>::IsInitialized() const {
    return is_initialized;
}

template <PerformanceVersion Version, typename FrameHeaderVersion, typename EntryVersion,
          typename DetailVersion>
u32 PerformanceManagerImpl<Version, FrameHeaderVersion, EntryVersion, DetailVersion>::CopyHistories(
    u8* out_buffer, u64 out_size) {
    if (out_buffer == nullptr || out_size == 0 || !is_initialized) {
        return 0;
    }

    // Are there any new frames waiting to be output?
    if (last_output_frame_index == output_frame_index) {
        return 0;
    }

    FrameHeaderVersion* out_header{nullptr};
    u32 out_history_size{0};

    while (last_output_frame_index != output_frame_index) {
        FrameHeaderVersion* history_header{nullptr};
        std::span<EntryVersion> history_entries{};
        std::span<DetailVersion> history_details{};

        u32 history_entry_count{0};
        u32 history_detail_count{0};
        if (max_frames > 0) {
            auto frame_offset{&frame_history[last_output_frame_index * frame_size]};
            history_header = reinterpret_cast<FrameHeaderVersion*>(frame_offset);
            frame_offset += sizeof(FrameHeaderVersion);
            history_entry_count = (std::min)(history_header->entry_count, entries_per_frame);
            history_entries = {reinterpret_cast<EntryVersion*>(frame_offset), history_entry_count};
            frame_offset += entries_per_frame * sizeof(EntryVersion);
            history_detail_count = (std::min)(history_header->detail_count, max_detail_count);
            history_details = {reinterpret_cast<DetailVersion*>(frame_offset),
                               history_detail_count};
        } else {
            // Original code does not break here, but will crash when trying to dereference the
            // header in the next if, so let's just skip this frame and continue...
            // Hopefully this will not happen.
            LOG_WARNING(Service_Audio,
                        "max_frames should not be 0! Skipping frame to avoid a crash");
            last_output_frame_index++;
            continue;
        }

        if (out_size <
            static_cast<u64>(history_entry_count) * sizeof(EntryVersion) +
                static_cast<u64>(history_detail_count) * sizeof(DetailVersion) +
                2 * sizeof(FrameHeaderVersion)) {
            break;
        }

        u32 out_offset{sizeof(FrameHeaderVersion)};
        auto out_entries{std::span<EntryVersion>(
            reinterpret_cast<EntryVersion*>(out_buffer + out_offset), history_entry_count)};
        u32 out_entry_count{0};
        u32 total_processing_time{0};
        for (auto& history_entry : history_entries) {
            if (history_entry.processed_time > 0 || history_entry.start_time > 0) {
                out_entries[out_entry_count++] = history_entry;
                total_processing_time += history_entry.processed_time;
            }
        }

        out_offset += static_cast<u32>(out_entry_count * sizeof(EntryVersion));
        auto out_details{std::span<DetailVersion>(
            reinterpret_cast<DetailVersion*>(out_buffer + out_offset), history_detail_count)};
        u32 out_detail_count{0};
        for (auto& history_detail : history_details) {
            if (history_detail.processed_time > 0 || history_detail.start_time > 0) {
                out_details[out_detail_count++] = history_detail;
            }
        }

        out_offset += static_cast<u32>(out_detail_count * sizeof(DetailVersion));
        out_header = reinterpret_cast<FrameHeaderVersion*>(out_buffer);
        out_header->magic = Common::MakeMagic('P', 'E', 'R', 'F');
        out_header->entry_count = out_entry_count;
        out_header->detail_count = out_detail_count;
        out_header->next_offset = out_offset;
        out_header->total_processing_time = total_processing_time;
        if constexpr (Version == PerformanceVersion::Version2) {
            out_header->voices_dropped = history_header->voices_dropped;
            out_header->start_time = history_header->start_time;
            out_header->render_time_exceeded = history_header->render_time_exceeded;
        }
        out_header->frame_index = history_header->frame_index;

        out_history_size += out_offset;

        out_buffer += out_offset;
        out_size -= out_offset;
        last_output_frame_index = (last_output_frame_index + 1) % max_frames;
    }

    // We're out of frames to output, so if there's enough left in the output buffer for another
    // header, and we output at least 1 frame, set the next header to null.
    if (out_size > sizeof(FrameHeaderVersion) && out_header != nullptr) {
        std::memset(out_buffer, 0, sizeof(FrameHeaderVersion));
    }

    return out_history_size;
}

template <PerformanceVersion Version, typename FrameHeaderVersion, typename EntryVersion,
          typename DetailVersion>
bool PerformanceManagerImpl<Version, FrameHeaderVersion, EntryVersion, DetailVersion>::GetNextEntry(
    [[maybe_unused]] PerformanceEntryAddresses& addresses, [[maybe_unused]] u32** unk,
    [[maybe_unused]] const PerformanceSysDetailType sys_detail_type,
    [[maybe_unused]] const s32 node_id) {
    if constexpr (Version == PerformanceVersion::Version1) {
        return false;
    } else {
        if (!is_initialized || detail_count >= MaxDetailEntries ||
            detail_count >= detail_buffer.size()) {
            return false;
        }

        auto detail{&detail_buffer[detail_count++]};

        ComputeEntryAddresses(addresses, translated_buffer, workbuffer.data(), frame_header,
                              offsetof(FrameHeaderVersion, detail_count), detail);

        std::memset(detail, 0, sizeof(DetailVersion));
        detail->node_id = node_id;
        detail->detail_type = static_cast<PerformanceDetailType>(sys_detail_type);

        if (unk) {
            *unk = &detail->unk_10;
        }
        return true;
    }
}

template <PerformanceVersion Version, typename FrameHeaderVersion, typename EntryVersion,
          typename DetailVersion>
bool PerformanceManagerImpl<Version, FrameHeaderVersion, EntryVersion, DetailVersion>::GetNextEntry(
    PerformanceEntryAddresses& addresses, const PerformanceEntryType entry_type,
    const s32 node_id) {
    if (!is_initialized || entry_count >= entries_per_frame || entry_count >= entry_buffer.size()) {
        return false;
    }

    auto entry{&entry_buffer[entry_count++]};

    ComputeEntryAddresses(addresses, translated_buffer, workbuffer.data(), frame_header,
                          offsetof(FrameHeaderVersion, entry_count), entry);

    std::memset(entry, 0, sizeof(EntryVersion));
    entry->node_id = node_id;
    entry->entry_type = entry_type;
    return true;
}

template <PerformanceVersion Version, typename FrameHeaderVersion, typename EntryVersion,
          typename DetailVersion>
bool PerformanceManagerImpl<Version, FrameHeaderVersion, EntryVersion, DetailVersion>::GetNextEntry(
    PerformanceEntryAddresses& addresses, const PerformanceDetailType detail_type,
    const PerformanceEntryType entry_type, const s32 node_id) {
    if (!is_initialized || detail_count >= MaxDetailEntries ||
        detail_count >= detail_buffer.size()) {
        return false;
    }

    auto detail{&detail_buffer[detail_count++]};

    ComputeEntryAddresses(addresses, translated_buffer, workbuffer.data(), frame_header,
                          offsetof(FrameHeaderVersion, detail_count), detail);

    std::memset(detail, 0, sizeof(DetailVersion));
    detail->node_id = node_id;
    detail->entry_type = entry_type;
    detail->detail_type = detail_type;
    return true;
}

template <PerformanceVersion Version, typename FrameHeaderVersion, typename EntryVersion,
          typename DetailVersion>
void PerformanceManagerImpl<Version, FrameHeaderVersion, EntryVersion, DetailVersion>::TapFrame(
    [[maybe_unused]] const bool dsp_behind, [[maybe_unused]] const u32 voices_dropped,
    [[maybe_unused]] const u64 rendering_start_tick) {
    if (!is_initialized) {
        return;
    }

    if (max_frames > 0) {
        if (!frame_history.empty() && !workbuffer.empty()) {
            auto history_frame{
                reinterpret_cast<FrameHeaderVersion*>(&frame_history[output_frame_index * frame_size])};
            std::memcpy(history_frame, workbuffer.data(), frame_size);
            if constexpr (Version == PerformanceVersion::Version2) {
                history_frame->render_time_exceeded = dsp_behind;
                history_frame->voices_dropped = voices_dropped;
                history_frame->start_time = rendering_start_tick;
            }
            history_frame->frame_index = history_frame_index++;
        }
        output_frame_index = (output_frame_index + 1) % max_frames;
    }

    entry_count = 0;
    detail_count = 0;
    frame_header->entry_count = 0;
    frame_header->detail_count = 0;
}

template <PerformanceVersion Version, typename FrameHeaderVersion, typename EntryVersion,
          typename DetailVersion>
bool PerformanceManagerImpl<Version, FrameHeaderVersion, EntryVersion,
                            DetailVersion>::IsDetailTarget(const u32 target_node_id_) const {
    return target_node_id == target_node_id_;
}

template <PerformanceVersion Version, typename FrameHeaderVersion, typename EntryVersion,
          typename DetailVersion>
void PerformanceManagerImpl<Version, FrameHeaderVersion, EntryVersion,
                            DetailVersion>::SetDetailTarget(const u32 target_node_id_) {
    target_node_id = target_node_id_;
}

} // namespace AudioCore::Renderer
