// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <optional>
#include <string>

#include "core/launch_params.h"
#include "core/platform_profile.h"

namespace Core {
class System;
}

namespace YuzuCmd {

struct DispatchResult {
    bool launched{};
    int exit_code{};
    std::string error;
};

/// Scans raw CLI arguments for an explicit `--core nx1|nx2|auto` override before `--`.
[[nodiscard]] Core::CoreSelection ScanExplicitCoreArg(int argc, char* const argv[],
                                                        const wchar_t* const argv_w[]) noexcept;

/// Parses `EDEN_NX2_PLATFORM` supporting both `1|2` and `switch1|switch2`.
[[nodiscard]] std::optional<Core::PlatformResolution> ParseCliPlatformOverride(
    const char* value) noexcept;

/// Normalizes `EDEN_NX2_PLATFORM=switch1|switch2` to `1|2` so Core::System honors it too.
void NormalizePlatformEnv() noexcept;

/// Lightweight loader/metadata probe returning true when the title or its installed update targets
/// Switch 2. Never initializes guest RAM, GPU, or networking.
[[nodiscard]] bool ProbeSwitch2Platform(Core::System& system, const std::string& filepath);

/// Spawns `eglantine --core-worker nx2` forwarding args, stdio, and exit code. No-op error on `EGLANTINE_CORE_NX2`.
[[nodiscard]] DispatchResult SpawnSiblingNx2(int argc, char* const argv[],
                                             const wchar_t* const argv_w[]);

} // namespace YuzuCmd
