// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include "common/fs/atomic_file.h"

#include <atomic>
#include <cerrno>
#include <cstdio>
#include <fstream>
#include <system_error>

#ifdef _WIN32
#include <io.h>
#include <process.h>
#else
#include <fcntl.h>
#include <unistd.h>
#endif

#include "common/logging.h"

namespace Common::FS {
namespace {

std::atomic_uint64_t g_atomic_sequence{};

bool IsTargetWritable(const std::filesystem::path& target) {
#ifdef _WIN32
    return _waccess(target.c_str(), 0) != 0 || _waccess(target.c_str(), 2) == 0;
#else
    return access(target.c_str(), F_OK) != 0 || access(target.c_str(), W_OK) == 0;
#endif
}

std::FILE* OpenExclusive(const std::filesystem::path& path, int posix_mode) {
#ifdef _WIN32
    (void)posix_mode;
    return _wfopen(path.c_str(), L"wbx");
#else
    const int fd = open(path.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, posix_mode);
    if (fd < 0) {
        return nullptr;
    }
    std::FILE* stream = fdopen(fd, "wb");
    if (!stream) {
        const int saved_errno = errno;
        close(fd);
        std::error_code ignored;
        std::filesystem::remove(path, ignored);
        errno = saved_errno;
    }
    return stream;
#endif
}

bool FlushFileStream(std::FILE* stream) {
    if (std::fflush(stream) != 0) {
        return false;
    }
#ifdef _WIN32
    return _commit(_fileno(stream)) == 0;
#else
    return fsync(fileno(stream)) == 0;
#endif
}

} // Anonymous namespace

bool ReadBoundedFile(const std::filesystem::path& path, std::vector<u8>& out,
                     std::size_t max_bytes, std::string& error) {
    out.clear();
    error.clear();
    if (path.empty()) {
        return true;
    }

    std::error_code status;
    const auto size = std::filesystem::file_size(path, status);
    if (status == std::errc::no_such_file_or_directory) {
        return true;
    }
    if (status || size > static_cast<u64>(max_bytes)) {
        error = "The file could not be read or exceeds the size limit";
        return false;
    }
    if (size == 0) {
        return true;
    }

    std::ifstream stream{path, std::ios::binary};
    out.resize(static_cast<std::size_t>(size));
    if (!stream ||
        !stream.read(reinterpret_cast<char*>(out.data()), static_cast<std::streamsize>(out.size())) ||
        stream.peek() != std::char_traits<char>::eof() || stream.bad()) {
        out.clear();
        error = "The file changed or could not be read";
        return false;
    }
    return true;
}

bool WriteAtomicFile(const std::filesystem::path& path, std::span<const u8> bytes,
                     const AtomicWriteOptions& options, std::string& error) {
    error.clear();
    if (bytes.empty()) {
        return true;
    }
    if (bytes.size() > options.max_bytes) {
        error = "The file size exceeds the limit";
        return false;
    }
    return WriteAtomicFile(
        path,
        [bytes](std::FILE* stream) {
            return std::fwrite(bytes.data(), 1, bytes.size(), stream) == bytes.size();
        },
        options, error);
}

bool WriteAtomicFile(const std::filesystem::path& path,
                     const std::function<bool(std::FILE*)>& writer,
                     const AtomicWriteOptions& options, std::string& error) {
    error.clear();
    if (path.empty() || path.parent_path().empty()) {
        error = "The file path is invalid";
        return false;
    }

    std::error_code status;
    if (options.create_parent_dirs) {
        std::filesystem::create_directories(path.parent_path(), status);
        if (status) {
            error = "The destination folder could not be created: " + status.message();
            return false;
        }
    }

    if (options.check_target_writable && !IsTargetWritable(path)) {
        error = "The destination file is not writable";
        return false;
    }

#ifdef _WIN32
    const auto pid = _getpid();
#else
    const auto pid = getpid();
#endif

    std::filesystem::path temporary;
    std::FILE* stream = nullptr;
    for (int attempt = 0; attempt < 16; ++attempt) {
        temporary = path;
        temporary += ".tmp." + std::to_string(pid) + "." +
                     std::to_string(g_atomic_sequence.fetch_add(1u, std::memory_order_relaxed));
        stream = OpenExclusive(temporary, options.posix_mode);
        if (stream || errno != EEXIST) {
            break;
        }
    }
    if (!stream) {
        error = "A temporary file could not be created";
        return false;
    }

    const bool written = writer && writer(stream);
    const bool synced = written && FlushFileStream(stream);
    const bool closed = std::fclose(stream) == 0;
    if (!synced || !closed) {
        error = "The temporary file could not be written";
        std::error_code cleanup_ec;
        std::filesystem::remove(temporary, cleanup_ec);
        return false;
    }

    if (options.preserve_permissions) {
        std::error_code perm_ec;
        const auto target_status = std::filesystem::status(path, perm_ec);
        if (!perm_ec && std::filesystem::exists(target_status)) {
            std::filesystem::permissions(temporary, target_status.permissions(), perm_ec);
        }
    }

    std::filesystem::rename(temporary, path, status);
    if (status) {
        error = "The destination file could not be replaced: " + status.message();
        std::error_code cleanup_ec;
        std::filesystem::remove(temporary, cleanup_ec);
        return false;
    }

#ifndef _WIN32
    if (options.sync_parent_dir) {
        const int folder_fd = open(path.parent_path().c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
        if (folder_fd < 0 || fsync(folder_fd) != 0) {
            LOG_WARNING(Common_Filesystem, "File saved, but its folder could not be synced");
        }
        if (folder_fd >= 0) {
            close(folder_fd);
        }
    }
#endif

    return true;
}

} // namespace Common::FS
