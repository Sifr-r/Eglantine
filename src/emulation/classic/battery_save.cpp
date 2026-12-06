// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include "common/fs/atomic_file.h"
#include "emulation/classic/battery_save.h"

namespace Emulation::Classic {
namespace {

constexpr std::size_t MaxBatteryBytes = 1024 * 1024;

} // namespace

bool ReadBatterySave(const std::filesystem::path& path, std::vector<std::uint8_t>& bytes,
                     std::string& error) {
    return Common::FS::ReadBoundedFile(path, bytes, MaxBatteryBytes, error);
}

bool WriteAtomicFile(const std::filesystem::path& path, std::span<const std::uint8_t> bytes,
                     std::size_t max_bytes, std::string& error) {
    Common::FS::AtomicWriteOptions options;
    options.max_bytes = max_bytes;
    return Common::FS::WriteAtomicFile(path, bytes, options, error);
}

bool WriteBatterySave(const std::filesystem::path& path, std::span<const std::uint8_t> bytes,
                      std::string& error) {
    return WriteAtomicFile(path, bytes, MaxBatteryBytes, error);
}

} // namespace Emulation::Classic
