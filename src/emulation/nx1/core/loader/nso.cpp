// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// SPDX-FileCopyrightText: Copyright 2018 yuzu Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <algorithm>
#include <cinttypes>
#include <cstring>
#include <limits>
#include <new>
#include <span>
#include <vector>

#include "common/common_funcs.h"
#include "common/game_presets.h"
#include "common/hex_util.h"
#include "common/logging.h"
#include "common/lz4_compression.h"
#include "common/zbic_compression.h"
#include "common/settings.h"
#include "common/swap.h"
#include "core/core.h"
#include "core/file_sys/patch_manager.h"
#include "core/hle/kernel/code_set.h"
#include "core/hle/kernel/k_page_table.h"
#include "core/hle/kernel/k_process.h"
#include "core/hle/kernel/k_thread.h"
#include "core/loader/nso.h"
#include "core/memory.h"

#ifdef HAS_NCE
#include "core/arm/nce/patcher.h"
#endif

namespace Loader {
namespace {
struct MODHeader {
    u32_le magic;
    u32_le dynamic_offset;
    u32_le bss_start_offset;
    u32_le bss_end_offset;
    u32_le eh_frame_hdr_start_offset;
    u32_le eh_frame_hdr_end_offset;
    u32_le module_offset; // Offset to runtime-generated module object. typically equal to .bss base
};
static_assert(sizeof(MODHeader) == 0x1c, "MODHeader has incorrect size.");

constexpr u32 PageAlignSize(u32 size) {
    return static_cast<u32>((size + Core::Memory::YUZU_PAGEMASK) & ~Core::Memory::YUZU_PAGEMASK);
}
} // Anonymous namespace

bool NSOHeader::IsSegmentCompressed(size_t segment_num) const {
    ASSERT_MSG(segment_num < 3, "Invalid segment {}", segment_num);
    return ((flags >> segment_num) & 1) != 0;
}

AppLoader_NSO::AppLoader_NSO(FileSys::VirtualFile file_) : AppLoader(std::move(file_)) {}

FileType AppLoader_NSO::IdentifyType(const FileSys::VirtualFile& in_file) {
    u32 magic = 0;
    if (in_file->ReadObject(&magic) != sizeof(magic)) {
        return FileType::Error;
    }

    if (Common::MakeMagic('N', 'S', 'O', '0') != magic) {
        return FileType::Error;
    }

    return FileType::NSO;
}

std::optional<VAddr> AppLoader_NSO::LoadModule(Kernel::KProcess& process, Core::System& system, const FileSys::VfsFile& nso_file, VAddr load_base, bool should_pass_arguments, bool load_into_process, std::optional<FileSys::PatchManager> pm, std::vector<Core::NCE::Patcher>* patches, s32 patch_index) {
    const size_t file_size = nso_file.GetSize();
    if (file_size < sizeof(NSOHeader))
        return std::nullopt;
    NSOHeader nso_header{};
    if (sizeof(NSOHeader) != nso_file.ReadObject(&nso_header))
        return std::nullopt;
    if (nso_header.magic != Common::MakeMagic('N', 'S', 'O', '0'))
        return std::nullopt;
#ifdef HAS_NCE
    if (patches && (patch_index < 0 || static_cast<size_t>(patch_index) >= patches->size())) {
        return std::nullopt;
    }
#endif

    // Allocate some space at the beginning if we are patching in PreText mode.
    const size_t module_start = [&]() -> size_t {
#ifdef HAS_NCE
        if (patches && load_into_process) {
            auto* patch = &patches->operator[](patch_index);
            if (patch->GetPatchMode() == Core::NCE::PatchMode::PreText) {
                return patch->GetSectionSize();
            } else if (patch->GetPatchMode() == Core::NCE::PatchMode::Split) {
                return patch->GetPreSectionSize();
            }
        }
#endif
        return 0;
    }();

    const auto args = should_pass_arguments ? Settings::values.program_args.GetValue() : std::string{};
    if (args.size() > NSO_ARGUMENT_DATA_ALLOCATION_SIZE - sizeof(NSOArgumentHeader)) {
        return std::nullopt;
    }

    const auto& data_segment = nso_header.segments.back();
    constexpr u64 max_image_size = (std::numeric_limits<u32>::max)() & ~Core::Memory::YUZU_PAGEMASK;
#ifdef HAS_NCE
    if (module_start > max_image_size) {
        return std::nullopt;
    }
#endif
    const u64 data_end = module_start + u64{data_segment.location} + data_segment.size;
    const u64 argument_size = args.empty() ? 0 : NSO_ARGUMENT_DATA_ALLOCATION_SIZE;
    const u64 unaligned_image_size = data_end + argument_size + data_segment.bss_size;
    if (unaligned_image_size == 0 || unaligned_image_size > max_image_size) {
        return std::nullopt;
    }

    u32 image_size = PageAlignSize(static_cast<u32>(unaligned_image_size));
    Kernel::CodeSet codeset;
    if (static_cast<size_t>(image_size) > codeset.memory.max_size()) {
        return std::nullopt;
    }

    std::array<size_t, 3> segment_file_sizes{};
    size_t max_compressed_size = 0;
    for (size_t i = 0; i < nso_header.segments.size(); ++i) {
        const auto& segment = nso_header.segments[i];
        const bool compressed = nso_header.IsSegmentCompressed(i);
        const u32 stored_size = compressed ? nso_header.segments_compressed_size[i] : segment.size;
        const u64 offset = module_start + u64{segment.location};
        const u64 segment_size = u64{segment.size} +
                                 (i == nso_header.segments.size() - 1
                                      ? argument_size + data_segment.bss_size
                                      : 0);
        if (segment.offset > file_size || stored_size > file_size - segment.offset ||
            offset + segment.size > data_end || segment_size > max_image_size ||
            offset + PageAlignSize(static_cast<u32>(segment_size)) > image_size) {
            return std::nullopt;
        }
        if (compressed) {
            constexpr auto max_codec_size = static_cast<u32>((std::numeric_limits<int>::max)());
            if (stored_size == 0 || stored_size > max_codec_size || segment.size > max_codec_size) {
                return std::nullopt;
            }
            max_compressed_size = (std::max)(max_compressed_size, static_cast<size_t>(stored_size));
        }
        segment_file_sizes[i] = stored_size;
        auto& mapped_segment = codeset.segments[i];
        mapped_segment.addr = offset;
        mapped_segment.offset = static_cast<size_t>(offset);
        mapped_segment.size = PageAlignSize(static_cast<u32>(segment_size));
    }

    {
        std::vector<u8> compressed_data;
        try {
            codeset.memory.resize(image_size);
            compressed_data.resize(max_compressed_size);
        } catch (const std::bad_alloc&) {
            return std::nullopt;
        }
        for (size_t i = 0; i < nso_header.segments.size(); ++i) {
            const size_t stored_size = segment_file_sizes[i];
            if (stored_size == 0) {
                continue;
            }
            const auto& segment = nso_header.segments[i];
            auto destination =
                std::span{codeset.memory}.subspan(codeset.segments[i].offset, segment.size);
            const bool compressed = nso_header.IsSegmentCompressed(i);
            auto* source = compressed ? compressed_data.data() : destination.data();
            if (nso_file.Read(source, stored_size, segment.offset) != stored_size) {
                return std::nullopt;
            }
            if (compressed) {
                const int decompressed_size = nso_header.IsZBICCompressed()
                    ? Common::Compression::DecompressDataZBIC(destination, {source, stored_size})
                    : Common::Compression::DecompressDataLZ4(destination.data(), destination.size(),
                                                             source, stored_size);
                if (decompressed_size < 0 ||
                    static_cast<size_t>(decompressed_size) != destination.size()) {
                    return std::nullopt;
                }
            }
        }
    }

    if (!args.empty()) {
        const NSOArgumentHeader args_header{NSO_ARGUMENT_DATA_ALLOCATION_SIZE,
                                            static_cast<u32>(args.size()), {}};
        auto* const args_destination = codeset.memory.data() + data_end;
        std::memcpy(args_destination, &args_header, sizeof(args_header));
        std::memcpy(args_destination + sizeof(args_header), args.data(), args.size());
    }

    // Apply patches if necessary
    const auto name = nso_file.GetName();
    if (pm && (pm->HasNSOPatch(nso_header.build_id, name) || Settings::values.dump_nso)) {
        std::span<u8> patchable_section(codeset.memory.data() + module_start, codeset.memory.size() - module_start);
        std::vector<u8> pi_header(sizeof(NSOHeader) + patchable_section.size());
        std::memcpy(pi_header.data(), &nso_header, sizeof(NSOHeader));
        std::memcpy(pi_header.data() + sizeof(NSOHeader), patchable_section.data(),
                    patchable_section.size());

        pi_header = pm->PatchNSO(pi_header, name);
        if (pi_header.size() < sizeof(NSOHeader) ||
            pi_header.size() - sizeof(NSOHeader) > patchable_section.size()) {
            return std::nullopt;
        }

        std::copy(pi_header.begin() + sizeof(NSOHeader), pi_header.end(), patchable_section.data());
    }

#ifdef HAS_NCE
    // If we are computing the process code layout and using nce backend, patch.
    const auto& code = codeset.CodeSegment();
    auto* patch = patches ? &patches->operator[](patch_index) : nullptr;
    if (patch && !load_into_process) {
        //Set module ID using build_id from the NSO header
        patch->SetModuleID(nso_header.build_id);
        // Patch SVCs and MRS calls in the guest code
        while (!patch->PatchText(codeset.memory, code)) {
            patch = &patches->emplace_back();
            patch->SetModuleID(nso_header.build_id);  // In case the patcher is changed for big modules, the new patcher should also have the build_id
        }
    } else if (patch) {
        // Relocate code patch and copy to the program image.
        // Save size before RelocateAndCopy (which may resize)
        const size_t size_before_relocate = codeset.memory.size();
        if (patch->RelocateAndCopy(load_base, code, codeset.memory, &process.GetPostHandlers())) {
            // Update patch section.
            auto& patch_segment = codeset.PatchSegment();
            auto& post_patch_segment = codeset.PostPatchSegment();
            const auto patch_mode = patch->GetPatchMode();
            if (patch_mode == Core::NCE::PatchMode::PreText) {
                patch_segment.addr = 0;
                patch_segment.size = static_cast<u32>(patch->GetSectionSize());
            } else if (patch_mode == Core::NCE::PatchMode::Split) {
                // For Split-mode, we are using pre-patch buffer at start, post-patch buffer at end
                patch_segment.addr = 0;
                patch_segment.size = static_cast<u32>(patch->GetPreSectionSize());
                post_patch_segment.addr = size_before_relocate;
                post_patch_segment.size = static_cast<u32>(patch->GetSectionSize());
            } else {
                patch_segment.addr = image_size;
                patch_segment.size = static_cast<u32>(patch->GetSectionSize());
            }
        }

        // Refresh image_size to take account the patch section if it was added by RelocateAndCopy
        image_size = static_cast<u32>(codeset.memory.size());
    }
#endif

    // If we aren't actually loading (i.e. just computing the process code layout), we are done
    if (!load_into_process) {
#ifdef HAS_NCE
        // Ok, so for Split mode, we need to account for pre-patch and post-patch space
        // which will be added during RelocateAndCopy in the second pass. Where it crashed
        // in Android Studio at PreText. May be a better way. Works for now.
        if (patch && patch->GetPatchMode() == Core::NCE::PatchMode::Split) {
            return load_base + patch->GetPreSectionSize() + image_size + patch->GetSectionSize();
        } else if (patch && patch->GetPatchMode() == Core::NCE::PatchMode::PreText) {
            return load_base + patch->GetSectionSize() + image_size;
        } else if (patch && patch->GetPatchMode() == Core::NCE::PatchMode::PostData) {
            return load_base + image_size + patch->GetSectionSize();
        }
#endif
        return load_base + image_size;
    }

    // Apply cheats if they exist and the program has a valid title ID
    if (pm) {
        // TODO(Maufeat): Check if there is a better way to check
        if (name == "main")
            system.SetApplicationProcessBuildID(nso_header.build_id);

        const auto cheats = pm->CreateCheatList(nso_header.build_id);
        if (!cheats.empty()) {
            system.RegisterCheatList(cheats, nso_header.build_id, load_base, image_size);
        }
    }

    // Load codeset for current process
    LOG_INFO(Loader, "Module {} loaded at {:#x} (size {:#x})", nso_file.GetName(), load_base, image_size);
    process.LoadModule(system.Kernel(), std::move(codeset), load_base);
    return load_base + image_size;
}

AppLoader_NSO::LoadResult AppLoader_NSO::Load(Kernel::KProcess& process, Core::System& system) {
    if (is_loaded) {
        return {ResultStatus::ErrorAlreadyLoaded, {}};
    }

    modules.clear();

    // Load module
    const VAddr base_address = GetInteger(process.GetEntryPoint());
    if (!LoadModule(process, system, *file, base_address, true, true)) {
        return {ResultStatus::ErrorLoadingNSO, {}};
    }

    modules.insert_or_assign(base_address, file->GetName());
    LOG_DEBUG(Loader, "loaded module {} @ {:#x}", file->GetName(), base_address);

    is_loaded = true;
    return {ResultStatus::Success, LoadParameters{Kernel::KThread::DefaultThreadPriority,
                                                  Core::Memory::DEFAULT_STACK_SIZE}};
}

ResultStatus AppLoader_NSO::ReadNSOModules(Modules& out_modules) {
    out_modules = this->modules;
    return ResultStatus::Success;
}

} // namespace Loader
