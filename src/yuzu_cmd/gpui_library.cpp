// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include "yuzu_cmd/gpui_library.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>

#include "common/fs/fs_util.h"
#include "common/hex_util.h"
#include "core/core.h"
#include "core/file_sys/program_metadata.h"
#include "core/file_sys/registered_cache.h"
#include "core/file_sys/vfs/vfs_real.h"
#include "core/hle/service/filesystem/filesystem.h"
#include "core/loader/loader.h"
#include "emulation/classic/cartridge.h"
#include "frontend_common/game_list_discovery.h"
#include "frontend_common/game_list_metadata.h"
#include "yuzu_cmd/gpui_session.h"
#ifdef EGLANTINE_HANDHELD_RUNTIME
#include "emulation/ctr/loader.h"
#include "emulation/ds/cartridge.h"
#include "yuzu_cmd/handheld_session.h"
#endif

namespace Gpui {
namespace {

constexpr std::size_t MaxIconBytes = 256 * 1024;

bool NeedsBootableContainer(Loader::FileType type) {
    using enum Loader::FileType;
    return type == XCI || type == XCZ || type == NSP || type == NSZ || type == NUP;
}

std::string LowercaseExtension(const std::filesystem::path& path) {
    auto extension = Common::FS::PathToUTF8String(path.extension());
    if (!extension.empty()) {
        extension.erase(0, 1);
        std::ranges::transform(extension, extension.begin(), [](unsigned char c) {
            return static_cast<char>(std::tolower(c));
        });
    }
    return extension;
}

bool IsExternalNintendoGameCandidate(std::string_view extension) {
    constexpr std::array<std::string_view, 13> extensions{
        "iso", "gcm", "rvz", "wia", "wbfs", "gcz", "ciso", "dol", "wud", "wux", "rpx", "wua",
        "wuhb",
    };
    return std::ranges::find(extensions, extension) != extensions.end();
}

void ReportClassicGame(Session& session, const FileSys::VfsFile& file,
                       const std::filesystem::path& path, std::string_view name,
                       std::string_view extension) {
    using enum Emulation::Classic::ClassicCartridge;
    const auto metadata = Emulation::Classic::ReadClassicCartridgeMetadata(
        extension, file.GetSize(), [&file](std::span<std::uint8_t> header) {
            return file.Read(header.data(), header.size());
        });
    if (!metadata) {
        return;
    }
    const auto title = Common::FS::PathToUTF8String(path.stem());
    const GameInfo info{
        .publisher = metadata->publisher,
        .version = metadata->version,
        .region = metadata->region,
        .product_code = metadata->game_code,
        .internal_title = metadata->internal_title,
        .hardware = metadata->hardware,
        .file_size = metadata->file_size,
    };
    switch (metadata->system) {
    case GameBoy:
        session.Game(name, title, "GB", std::nullopt, {}, "game-boy", info);
        break;
    case GameBoyColor:
        session.Game(name, title, "GBC", std::nullopt, {}, "game-boy-color", info);
        break;
    case GameBoyAdvance:
        session.Game(name, title, "GBA", std::nullopt, {}, "game-boy-advance", info);
        break;
    }
}

#ifdef EGLANTINE_HANDHELD_RUNTIME
void ReportHandheldGame(Session& session, const FileSys::VfsFile& file,
                        const std::filesystem::path& path, std::string_view name,
                        std::string_view extension) {
    DesktopHandheld::SystemKind kind{};
    if (!DesktopHandheld::ClassifyHandheldExtension(extension, kind)) {
        return;
    }

    const std::uint64_t file_size = static_cast<std::uint64_t>(file.GetSize());
    const std::string stem = Common::FS::PathToUTF8String(path.stem());

    if (kind == DesktopHandheld::SystemKind::Ds) {
        constexpr std::size_t MinDsHeaderBytes = 0x40u;
        constexpr std::size_t FullDsHeaderBytes = 0x200u;
        if (file_size < MinDsHeaderBytes || file_size > Emulation::Ds::MaxRomBytes) {
            return;
        }
        std::array<std::uint8_t, FullDsHeaderBytes> header{};
        const std::size_t bytes_read = file.Read(header.data(), header.size());
        if (bytes_read < MinDsHeaderBytes) {
            return;
        }
        const auto parsed = Emulation::Ds::ProbeRomHeader(
            std::span<const std::uint8_t>{header.data(), bytes_read}, file_size);
        if (!parsed) {
            return;
        }
        const std::string& display_title = !stem.empty() ? stem : parsed->title;
        const GameInfo info{
            .product_code = parsed->game_code,
            .internal_title = parsed->title,
            .hardware = "Nintendo DS",
            .file_size = file_size,
        };
        session.Game(name, display_title, "NDS", std::nullopt, {}, "ds", info);
        return;
    }

    constexpr std::size_t CtrProbeBytes = 0x400u;
    if (file_size < 32ULL) {
        return;
    }
    std::array<std::uint8_t, CtrProbeBytes> header{};
    const std::size_t bytes_read = file.Read(header.data(), header.size());
    if (bytes_read < 32u) {
        return;
    }
    const auto meta = Emulation::Ctr::ProbeImageMetadata(
        std::span<const std::uint8_t>{header.data(), bytes_read}, file_size,
        [&file](std::uint64_t offset, std::span<std::uint8_t> dst) {
            return file.Read(dst.data(), dst.size(), static_cast<std::size_t>(offset));
        });

    std::string_view format_label;
    if (extension == "3dsx") {
        if (meta.format != Emulation::Ctr::ImageFormat::ThreeDsx) {
            return;
        }
        format_label = "3DSX";
    } else if (extension == "3ds" || extension == "cci") {
        if (meta.format != Emulation::Ctr::ImageFormat::Ncsd) {
            return;
        }
        format_label = "3DS";
    } else if (extension == "cxi" || extension == "app") {
        if (meta.format != Emulation::Ctr::ImageFormat::Ncch) {
            return;
        }
        format_label = "CXI";
    } else {
        return;
    }

    const std::string& display_title = !stem.empty() ? stem : meta.internal_title;
    const GameInfo info{
        .internal_title = meta.internal_title,
        .hardware = "Nintendo 3DS",
        .file_size = file_size,
    };
    session.Game(name, display_title, format_label, meta.program_id, {}, "nintendo-3ds", info);
}
#endif

} // namespace

bool ScanLibrary(Session& session, Core::System& system, const std::filesystem::path& directory,
                 bool deep) {
    std::error_code ec;
    const auto root = std::filesystem::canonical(directory, ec);
    if (ec || !std::filesystem::is_directory(root, ec) || ec) {
        session.Error("The library folder is unavailable");
        return false;
    }

    const auto extensions = Loader::GetFileExtensions(Loader::FileExtensionUse::DesktopGame);
    auto discovery = GameListDiscovery::Discover(
        root, deep,
        [&](const auto& path) {
            const auto extension = LowercaseExtension(path);
#ifdef EGLANTINE_HANDHELD_RUNTIME
            if (DesktopHandheld::IsHandheldExtension(extension)) {
                return true;
            }
#endif
            return Emulation::Classic::IsClassicCartridgeExtension(extension) ||
                   IsExternalNintendoGameCandidate(extension) ||
                   std::ranges::find(extensions, extension) != extensions.end();
        },
        [] { return false; });

    auto filesystem = std::make_shared<FileSys::RealVfsFilesystem>();
    system.SetFilesystem(filesystem);
    system.SetContentProvider(std::make_unique<FileSys::ContentProviderUnion>());
    system.GetFileSystemController().CreateFactories(*filesystem);

    std::ranges::sort(discovery.files);
    for (const auto& path : discovery.files) {
        if (!session.IsConnected()) {
            return false;
        }
        const auto canonical = std::filesystem::canonical(path, ec);
        if (ec) {
            ++discovery.errors;
            continue;
        }
        const auto name = Common::FS::PathToUTF8String(canonical);
        const auto extension = LowercaseExtension(path);
        if (IsExternalNintendoGameCandidate(extension)) {
            const auto title = Common::FS::PathToUTF8String(path.stem());
            session.Game(name, title, extension, std::nullopt, {}, "nintendo-external-candidate");
            continue;
        }
        const auto file = filesystem->OpenFile(name, FileSys::OpenMode::Read);
        if (!file) {
            continue;
        }
        if (Emulation::Classic::IsClassicCartridgeExtension(extension)) {
            ReportClassicGame(session, *file, path, name, extension);
            continue;
        }
#ifdef EGLANTINE_HANDHELD_RUNTIME
        if (DesktopHandheld::IsHandheldExtension(extension)) {
            ReportHandheldGame(session, *file, path, name, extension);
            continue;
        }
#endif
        const auto loader = Loader::GetLoader(system, file);
        if (!loader) {
            continue;
        }
        const auto type = loader->GetFileType();
        if (type == Loader::FileType::Unknown || type == Loader::FileType::Error ||
            (NeedsBootableContainer(type) && !Loader::IsBootableGameContainer(file, type))) {
            continue;
        }
        auto metadata = GameListDiscovery::ReadTitleMetadata(*loader);
        if (!metadata.title_valid || metadata.title.empty() || metadata.title == " ") {
            const auto display_path = path.filename() == "main" ? path.parent_path().parent_path() : path;
            metadata.title = Common::FS::PathToUTF8String(display_path.stem());
        }
        u64 id{};
        const auto program_id = loader->ReadProgramId(id) == Loader::ResultStatus::Success && id != 0
                                    ? std::optional{id}
                                    : std::nullopt;
        const auto icon_hex = metadata.icon.size() <= MaxIconBytes
                                  ? Common::HexToString(metadata.icon, false)
                                  : std::string{};
        FileSys::ProgramMetadata program_metadata;
        std::string_view console;
        if (loader->ReadProgramMetadata(system, program_metadata) == Loader::ResultStatus::Success) {
            console = program_metadata.IsSwitch2() ? "switch-2" : "switch";
        }
        const GameInfo info{
            .publisher = metadata.publisher,
            .version = metadata.version,
            .file_size = file->GetSize(),
            .languages = metadata.languages,
        };
        session.Game(name, metadata.title, Loader::GetFileTypeString(type), program_id, icon_hex,
                     console, info);
    }
    session.LibraryDone(discovery.errors);
    return session.IsConnected();
}

} // namespace Gpui
