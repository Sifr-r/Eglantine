// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <cstddef>
#include <cstdio>
#include <filesystem>
#include <functional>
#include <limits>
#include <span>
#include <string>
#include <vector>

#include "common/common_types.h"

namespace Common::FS {

struct AtomicWriteOptions {
    std::size_t max_bytes = (std::numeric_limits<std::size_t>::max)();
    bool create_parent_dirs = true;
    bool check_target_writable = false;
    bool preserve_permissions = false;
    bool sync_parent_dir = false;
    int posix_mode = 0600;
};

/**
 * Reads a file into `out` if it exists and its size does not exceed `max_bytes`.
 * Missing files succeed with `out` cleared.
 */
[[nodiscard]] bool ReadBoundedFile(const std::filesystem::path& path, std::vector<u8>& out,
                                   std::size_t max_bytes, std::string& error);

/**
 * Atomically writes `bytes` to `path` via an exclusive temporary file, flush/sync, and rename.
 */
[[nodiscard]] bool WriteAtomicFile(const std::filesystem::path& path,
                                   std::span<const u8> bytes,
                                   const AtomicWriteOptions& options, std::string& error);

/**
 * Atomically writes to `path` by invoking `writer(stream)` on an exclusive temporary file,
 * flushing/syncing, and renaming into place.
 */
[[nodiscard]] bool WriteAtomicFile(const std::filesystem::path& path,
                                   const std::function<bool(std::FILE*)>& writer,
                                   const AtomicWriteOptions& options, std::string& error);

} // namespace Common::FS
