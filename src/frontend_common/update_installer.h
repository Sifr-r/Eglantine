// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// SPDX-FileCopyrightText: Copyright 2026 Lichii Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <system_error>

namespace UpdateInstaller {

// Exclusive lock on a file, held until destruction and released by the system if the process dies.
// It keeps two running copies from staging, swapping or rolling back the same install at once.
class Lock {
public:
    explicit Lock(const std::filesystem::path& path);
    ~Lock();
    Lock(const Lock&) = delete;
    Lock& operator=(const Lock&) = delete;

    // Whether this object holds the lock, which is false while another holds it.
    bool Held() const;

private:
    std::intptr_t handle;
};

// Where the lock for `target` lives: a hidden file beside it.
std::filesystem::path LockPath(const std::filesystem::path& target);

// Where a download is staged before it replaces `target`; always beside it, so the final step is
// a rename on one filesystem.
std::filesystem::path StagedPath(const std::filesystem::path& target);

// Where the replaced file is kept for one rollback.
std::filesystem::path PreviousPath(const std::filesystem::path& target);

// Whether a file can be replaced in place: it exists and its folder accepts new files.
bool CanReplace(const std::filesystem::path& target);

// True when `hex` is strictly 64 ASCII hexadecimal characters (case-insensitive).
bool IsValidSha256Hex(std::string_view hex);

// Constant-time, case-insensitive comparison of two 64-character hexadecimal SHA-256 digests.
// Returns false if either input is not a valid 64-character hex digest.
bool Sha256HexEquals(std::string_view a, std::string_view b);

// Computes the lowercase hex SHA-256 digest of a regular file. Returns nullopt and sets `ec` on
// error.
std::optional<std::string> ComputeFileSha256(const std::filesystem::path& file,
                                             std::error_code& ec);

// Verifies `file` against `expected_sha256` (strictly 64 hex chars, case-insensitive,
// constant-time). Sets `ec` to `invalid_argument` on malformed/empty hash or `bad_message` on hash
// mismatch. When `remove_on_mismatch` is true, removes `file` on hash mismatch.
bool VerifyFileSha256(const std::filesystem::path& file, std::string_view expected_sha256,
                      std::error_code& ec, bool remove_on_mismatch = false);

// Replace `target` with `staged`, keeping the old file at PreviousPath(target). The new file takes
// the old file's permissions and is executable. On failure `target` is left as it was.
bool Swap(const std::filesystem::path& staged, const std::filesystem::path& target,
          std::error_code& ec);

// Verifies `staged` matches `expected_sha256` before replacing `target`. On hash mismatch, removes
// `staged` and leaves `target` untouched.
bool SwapVerified(const std::filesystem::path& staged, const std::filesystem::path& target,
                  std::string_view expected_sha256, std::error_code& ec);

// Exchange `target` and PreviousPath(target), so rolling back can itself be undone.
bool Rollback(const std::filesystem::path& target, std::error_code& ec);

// File in an install folder that lists every file the last update put there, relative to it.
inline constexpr std::string_view ManifestName = "install-manifest.txt";

// Folder in an install folder that keeps what the last update replaced.
inline constexpr std::string_view BackupName = ".update-backup";

// Where an install in progress collects that backup. It only outlives a failed install when a file
// could not be put back, and then holds the only copy of it.
inline constexpr std::string_view PendingBackupName = ".update-backup.tmp";

// Whether `install_dir`/PendingBackupName holds files a failed install could not put back. Install
// refuses to run until the user has copied them back or removed the folder.
bool HasPendingBackup(const std::filesystem::path& install_dir);

// Install the files under `staging` over `install_dir`. Files the previous update installed that
// `staging` no longer has are removed. Everything replaced or removed is kept in
// `install_dir`/BackupName, replacing the older backup, and `staging` is deleted. `staging` may
// itself be that backup, which restores the previous version. The top-level folder `user`, which
// holds portable settings and data, is never read, written or removed. When a step fails every
// file is put back as it was; one that cannot be put back stays in `install_dir`/PendingBackupName.
// Fails with file_exists, changing nothing, while HasPendingBackup(install_dir).
bool Install(const std::filesystem::path& staging, const std::filesystem::path& install_dir,
             std::error_code& ec);

// Verifies `verified_file` matches `expected_sha256` before installing `staging` over
// `install_dir`. On hash mismatch, deletes `verified_file` and any `.update-staging` directory,
// refuses to install, and leaves `install_dir` untouched.
bool InstallVerified(const std::filesystem::path& staging,
                     const std::filesystem::path& install_dir,
                     const std::filesystem::path& verified_file, std::string_view expected_sha256,
                     std::error_code& ec);

struct UpdaterArguments {
    std::uint64_t pid{};
    std::filesystem::path staging;
    std::filesystem::path install_dir;
    std::filesystem::path program;
    std::filesystem::path archive;
    std::string expected_sha256;
    bool verify_hash{};
};

// Parses eglantine-updater arguments (`argv[1..]`):
//   <pid> <staging> <install_dir> <program> [--expected-sha256 <hex>] [--archive <path>]
// Rejects malformed PIDs, unknown flags, `--archive` without `--expected-sha256`, or invalid
// SHA-256 hex strings.
std::optional<UpdaterArguments> ParseUpdaterArguments(std::span<const std::string_view> args);

// Remove the entries of a ':' separated list that are `dir` or lie below it.
std::string StripPathListEntries(std::string_view list, std::string_view dir);

} // namespace UpdateInstaller
