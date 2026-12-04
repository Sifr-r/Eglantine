// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include "core/loader/nup.h"

#include <algorithm>
#include <cstring>

#include "common/logging.h"
#include "common/string_util.h"
#include "core/core.h"
#include "core/file_sys/common_funcs.h"
#include "core/file_sys/nup_container.h"
#include "core/file_sys/control_metadata.h"
#include "core/file_sys/patch_manager.h"
#include "core/file_sys/program_metadata.h"
#include "core/file_sys/romfs.h"
#include "core/file_sys/romfs_factory.h"
#include "core/file_sys/vfs/vfs_vector.h"
#include "core/hle/kernel/k_process.h"
#include "core/hle/service/filesystem/filesystem.h"
#include "core/loader/deconstructed_rom_directory.h"

namespace Loader {

namespace {

using FileSys::NupContainer;

// NACP stores 16 uncompressed language entries; map BCP-47 tags onto them.
struct LanguageSlot {
    std::string_view tag;
    std::size_t index;
};

constexpr std::array<LanguageSlot, 18> LanguageSlots{{
    {"en-us", 0},   {"en-gb", 1},  {"ja", 2},     {"fr", 3},     {"de", 4},
    {"es-419", 5},  {"es", 6},     {"it", 7},     {"nl", 8},     {"fr-ca", 9},
    {"pt", 10},     {"ru", 11},    {"ko", 12},    {"zh-hant", 13}, {"zh-hans", 14},
    {"pt-br", 15},  {"pl", 16},    {"th", 17},
}};

void CopyNameToEntry(FileSys::LanguageEntry& entry, std::string_view name) {
    const std::size_t length = std::min(name.size(), entry.application_name.size() - 1);
    std::memcpy(entry.application_name.data(), name.data(), length);
    entry.application_name[length] = '\0';
}

void CopyDeveloperToEntry(FileSys::LanguageEntry& entry, std::string_view developer) {
    const std::size_t length = std::min(developer.size(), entry.developer_name.size() - 1);
    std::memcpy(entry.developer_name.data(), developer.data(), length);
    entry.developer_name[length] = '\0';
}

std::unique_ptr<FileSys::NACP> BuildNacp(const NupContainer::PackageInfo& base,
                                         const std::string& version) {
    if (base.nacp_bytes.size() == sizeof(FileSys::RawNACP)) {
        return std::make_unique<FileSys::NACP>(
            std::make_shared<FileSys::VectorVfsFile>(base.nacp_bytes, "control.nacp"));
    }
    const std::string& effective_title =
        !base.title_name.empty() ? base.title_name : base.source_dump;
    if (effective_title.empty() && base.localized_titles.empty() && base.publisher.empty() &&
        version.empty()) {
        return nullptr;
    }
    auto nacp = std::make_unique<FileSys::NACP>();
    nacp->raw.supported_languages = static_cast<FileSys::SupportedLanguage>(0x3FFFF);

    for (const auto& [lang, name] : base.localized_titles) {
        for (const auto& slot : LanguageSlots) {
            // The uncompressed RawNACP only stores 16 entries; Polish/Thai exist
            // only in the compressed format, so they fall back to the default.
            if (slot.index < 16 && slot.tag == lang) {
                CopyNameToEntry(nacp->raw.language_entries.language_entries[slot.index], name);
            }
        }
    }
    if (!effective_title.empty()) {
        CopyNameToEntry(nacp->raw.language_entries.language_entries[0], effective_title);
    }
    if (!base.publisher.empty()) {
        CopyDeveloperToEntry(nacp->raw.language_entries.language_entries[0], base.publisher);
    }
    if (!version.empty()) {
        const std::size_t length = std::min(version.size(), nacp->raw.version_string.size() - 1);
        std::memcpy(nacp->raw.version_string.data(), version.data(), length);
        nacp->raw.version_string[length] = '\0';
    }
    nacp->raw.save_data_owner_id = base.title_id;

    nacp->language_entries.resize(16);
    std::memcpy(nacp->language_entries.data(), nacp->raw.language_entries.language_entries.data(),
                sizeof(nacp->raw.language_entries.language_entries));
    return nacp;
}

struct ExeFSPrograms {
    FileSys::ProgramMetadata base;
    FileSys::ProgramMetadata update;
};

bool LoadPrograms(const FileSys::VirtualDir& base_exefs, const FileSys::VirtualDir& update_exefs,
                  ExeFSPrograms& out) {
    const auto base_npdm = base_exefs->GetFile("main.npdm");
    const auto update_npdm = update_exefs->GetFile("main.npdm");
    return base_npdm != nullptr && update_npdm != nullptr &&
           out.base.Load(base_npdm) == ResultStatus::Success &&
           out.update.Load(update_npdm) == ResultStatus::Success;
}

bool IsLegacyUpdateOfNativeBase(const FileSys::VirtualDir& base_exefs,
                                const FileSys::VirtualDir& update_exefs) {
    ExeFSPrograms programs;
    if (!LoadPrograms(base_exefs, update_exefs, programs)) {
        return false;
    }
    const u64 base_id = programs.base.GetTitleID();
    const u64 update_id = programs.update.GetTitleID();
    if (!programs.base.IsSwitch2() || programs.update.IsSwitch2()) {
        return false;
    }
    return FileSys::WithPlatformOf(FileSys::GetBaseTitleID(base_id), update_id) ==
           FileSys::GetBaseTitleID(update_id);
}

std::optional<u64> NativeEditionOfLegacyBase(const FileSys::VirtualDir& base_exefs,
                                             const FileSys::VirtualDir& update_exefs) {
    ExeFSPrograms programs;
    if (!LoadPrograms(base_exefs, update_exefs, programs)) {
        return std::nullopt;
    }
    const u64 base_id = programs.base.GetTitleID();
    const u64 update_id = programs.update.GetTitleID();
    if (programs.base.IsSwitch2() || !programs.update.IsSwitch2() ||
        FileSys::WithPlatformOf(update_id, base_id) !=
            FileSys::GetBaseTitleIDWithProgramIndex(base_id, 1)) {
        return std::nullopt;
    }
    return update_id;
}

std::string DecodeVersion(u32 version) {
    if (version == 0) {
        return {};
    }
    return fmt::format("{}.{}.{}", version >> 16, (version >> 8) & 0xFF, version & 0xFF);
}

} // namespace

AppLoader_NUP::AppLoader_NUP(FileSys::VirtualFile file_)
    : AppLoader(std::move(file_)), nup(std::make_unique<NupContainer>(file)) {
    if (nup->GetStatus() != ResultStatus::Success) {
        return;
    }

    const auto base_index = nup->FindBasePackage();
    const auto update_index = nup->FindBestUpdatePackage();

    // The program comes from the base package; a standalone update container
    // (SPEC §4.1.2) carries a complete patched tree and boots on its own.
    const bool has_base_exefs = base_index && nup->GetExeFSDir(*base_index) != nullptr;
    std::optional<std::size_t> program_index;
    std::optional<std::size_t> exefs_index;
    std::optional<u64> native_program_id;
    if (has_base_exefs) {
        program_index = base_index;
        const auto base_exefs = nup->GetExeFSDir(*base_index);
        const auto update_exefs = update_index ? nup->GetExeFSDir(*update_index) : nullptr;
        exefs_index = update_exefs != nullptr &&
                              !IsLegacyUpdateOfNativeBase(base_exefs, update_exefs)
                          ? update_index
                          : base_index;
        if (update_exefs != nullptr) {
            native_program_id = NativeEditionOfLegacyBase(base_exefs, update_exefs);
        }
    } else if (update_index && nup->GetExeFSDir(*update_index) != nullptr) {
        LOG_INFO(Loader,
                 "NUP container is a standalone update; booting the update program directly");
        program_index = update_index;
        exefs_index = update_index;
    }
    if (!program_index || !exefs_index) {
        LOG_ERROR(Loader, "NUP container has no package with a usable ExeFS");
        return;
    }

    const auto& program = nup->GetPackages()[*program_index];
    base_title_id = native_program_id.value_or(program.title_id);

    const auto exefs = nup->GetExeFSDir(*exefs_index);
    if (exefs == nullptr || exefs->GetFile("main") == nullptr ||
        exefs->GetFile("main.npdm") == nullptr) {
        LOG_ERROR(Loader, "NUP package has no usable ExeFS");
        return;
    }
    has_program = true;
    secondary_loader = std::make_unique<AppLoader_DeconstructedRomDirectory>(exefs, true);

    if (update_index) {
        const auto& update = nup->GetPackages()[*update_index];
        display_version = update.display_version.empty() ? DecodeVersion(update.version)
                                                         : update.display_version;
    } else {
        display_version = program.display_version.empty() ? DecodeVersion(program.version)
                                                          : program.display_version;
    }
    nacp_file = BuildNacp(program, display_version);
    if (!program.icon.empty()) {
        icon_file = std::make_shared<FileSys::VectorVfsFile>(program.icon, "icon.dat");
    } else {
        for (const auto& [lang, icon] : program.localized_icons) {
            if (lang == "en-us") {
                icon_file = std::make_shared<FileSys::VectorVfsFile>(icon, "icon_" + lang + ".dat");
            }
        }
        if (icon_file == nullptr && !program.localized_icons.empty()) {
            icon_file = std::make_shared<FileSys::VectorVfsFile>(
                program.localized_icons.front().second, "icon.dat");
        }
    }

    const auto addon_count = std::count_if(nup->GetPackages().begin(), nup->GetPackages().end(),
                                           [](const auto& package) {
                                               return package.kind ==
                                                          NupContainer::PackageKind::Addon ||
                                                      package.kind ==
                                                          NupContainer::PackageKind::AddonUpdate;
                                           });
    if (addon_count > 0) {
        LOG_WARNING(Loader,
                    "NUP container has {} add-on content package(s); AoC mounting into "
                    "ManualContentProvider is not supported yet (requires NCA objects rather than "
                    "loose RomFS)",
                    addon_count);
    }
}

AppLoader_NUP::~AppLoader_NUP() = default;

FileType AppLoader_NUP::IdentifyType(const FileSys::VirtualFile& nup_file) {
    return FileSys::NupContainer::IsNupFile(nup_file) ? FileType::NUP : FileType::Error;
}

AppLoader::LoadResult AppLoader_NUP::Load(Kernel::KProcess& process, Core::System& system) {
    if (is_loaded) {
        return {ResultStatus::ErrorAlreadyLoaded, {}};
    }
    if (nup->GetStatus() != ResultStatus::Success) {
        return {nup->GetStatus(), {}};
    }
    if (!has_program || secondary_loader == nullptr) {
        return {ResultStatus::ErrorNUPNoBasePackage, {}};
    }

    const auto result = secondary_loader->Load(process, system);
    if (result.first != ResultStatus::Success) {
        return result;
    }

    system.GetFileSystemController().RegisterProcess(
        process.GetProcessId(), base_title_id,
        std::make_shared<FileSys::RomFSFactory>(*this, system.GetContentProvider(),
                                                system.GetFileSystemController()));

    is_loaded = true;
    return result;
}

ResultStatus AppLoader_NUP::VerifyIntegrity(
    std::function<bool(size_t, size_t)> progress_callback) {
    if (nup->GetStatus() != ResultStatus::Success) {
        return nup->GetStatus();
    }
    return nup->VerifyIntegrity(std::move(progress_callback));
}

ResultStatus AppLoader_NUP::ReadRomFS(FileSys::VirtualFile& out_file) {
    const auto base_index = nup->FindBasePackage();
    const auto base_romfs = base_index ? nup->GetRomFSDir(*base_index) : FileSys::VirtualDir{};
    const auto update_index = nup->FindBestUpdatePackage();
    const auto update_romfs =
        update_index ? nup->GetRomFSDir(*update_index) : FileSys::VirtualDir{};
    // A standalone update carries the complete merged tree; a base+update pair
    // overlays the update onto the base (SPEC §4.1.4).
    const auto merged = FileSys::NupContainer::MergeShadowDirs(base_romfs, update_romfs);
    if (merged == nullptr) {
        return ResultStatus::ErrorNoRomFS;
    }
    out_file = FileSys::CreateRomFS(merged);
    if (out_file == nullptr) {
        return ResultStatus::ErrorNoRomFS;
    }
    return ResultStatus::Success;
}

bool AppLoader_NUP::IsRomFSUpdatable() const {
    // The update is already merged into the exposed RomFS.
    return false;
}

ResultStatus AppLoader_NUP::ReadProgramId(u64& out_program_id) {
    if (!has_program) {
        return ResultStatus::ErrorNotInitialized;
    }
    out_program_id = base_title_id;
    return ResultStatus::Success;
}

ResultStatus AppLoader_NUP::ReadProgramIds(std::vector<u64>& out_program_ids) {
    if (!has_program) {
        return ResultStatus::ErrorNotInitialized;
    }
    out_program_ids.push_back(base_title_id);
    return ResultStatus::Success;
}

ResultStatus AppLoader_NUP::ReadIcon(std::vector<u8>& buffer) {
    if (icon_file == nullptr) {
        return ResultStatus::ErrorNoIcon;
    }
    buffer = icon_file->ReadAllBytes();
    return ResultStatus::Success;
}

ResultStatus AppLoader_NUP::ReadTitle(std::string& title) {
    if (nacp_file == nullptr) {
        return ResultStatus::ErrorNoControl;
    }
    title = nacp_file->GetApplicationName();
    if (title.empty()) {
        return ResultStatus::ErrorNoControl;
    }
    return ResultStatus::Success;
}

ResultStatus AppLoader_NUP::ReadControlData(FileSys::NACP& control) {
    if (nacp_file == nullptr) {
        return ResultStatus::ErrorNoControl;
    }
    control = *nacp_file;
    return ResultStatus::Success;
}

ResultStatus AppLoader_NUP::ReadNSOModules(Modules& modules) {
    if (secondary_loader == nullptr) {
        return ResultStatus::ErrorNotInitialized;
    }
    return secondary_loader->ReadNSOModules(modules);
}

ResultStatus AppLoader_NUP::ReadProgramMetadata(Core::System& system,
                                                FileSys::ProgramMetadata& out_metadata) {
    if (nup->GetStatus() != ResultStatus::Success) {
        return nup->GetStatus();
    }
    if (!has_program || secondary_loader == nullptr) {
        return ResultStatus::ErrorNUPNoBasePackage;
    }
    return secondary_loader->ReadProgramMetadata(system, out_metadata);
}

std::vector<u64> AppLoader_NUP::GetAddonTitleIds() const {
    std::vector<u64> ids;
    if (nup == nullptr || nup->GetStatus() != ResultStatus::Success) {
        return ids;
    }
    for (const auto& package : nup->GetPackages()) {
        if ((package.kind == NupContainer::PackageKind::Addon ||
             package.kind == NupContainer::PackageKind::AddonUpdate) &&
            std::find(ids.begin(), ids.end(), package.title_id) == ids.end()) {
            ids.push_back(package.title_id);
        }
    }
    return ids;
}

FileSys::VirtualFile AppLoader_NUP::ReadAddonRomFS(u64 addon_title_id) const {
    if (nup == nullptr || nup->GetStatus() != ResultStatus::Success) {
        return nullptr;
    }
    const auto addon_index = nup->FindPackage(NupContainer::PackageKind::Addon, addon_title_id);
    std::optional<std::size_t> update_index;
    u32 best_version = 0;
    const auto& packages = nup->GetPackages();
    for (std::size_t i = 0; i < packages.size(); ++i) {
        if (packages[i].kind == NupContainer::PackageKind::AddonUpdate &&
            packages[i].title_id == addon_title_id &&
            (!update_index || packages[i].version >= best_version)) {
            best_version = packages[i].version;
            update_index = i;
        }
    }
    const auto addon_romfs = addon_index ? nup->GetRomFSDir(*addon_index) : FileSys::VirtualDir{};
    const auto update_romfs =
        update_index ? nup->GetRomFSDir(*update_index) : FileSys::VirtualDir{};
    const auto merged = FileSys::NupContainer::MergeShadowDirs(addon_romfs, update_romfs);
    if (merged == nullptr) {
        return nullptr;
    }
    return FileSys::CreateRomFS(merged);
}

} // namespace Loader
