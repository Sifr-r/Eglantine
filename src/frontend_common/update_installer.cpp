// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// SPDX-FileCopyrightText: Copyright 2026 Lichii Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include "frontend_common/update_installer.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cctype>
#include <charconv>
#include <chrono>
#include <cstring>
#include <fstream>
#include <iterator>
#include <set>
#include <thread>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#else
#include <cerrno>
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>
#endif

namespace fs = std::filesystem;

namespace UpdateInstaller {

namespace {

constexpr std::string_view ProtectedFolder = "user";

bool IsProtected(const fs::path& relative) {
    if (relative.empty()) {
        return false;
    }
    const auto first = relative.begin()->generic_string();
    return std::ranges::equal(first, ProtectedFolder, [](unsigned char a, unsigned char b) {
        return std::tolower(a) == std::tolower(b);
    });
}

// Eglantine only ships plain ASCII names, and only those convert to a narrow string on every
// Windows code page without throwing.
bool IsAscii(const fs::path& path) {
    return std::ranges::all_of(path.native(),
                               [](auto ch) { return static_cast<unsigned>(ch) < 0x80u; });
}

// A rename can fail for a moment on Windows while a virus scanner holds the file.
void Move(const fs::path& from, const fs::path& to, std::error_code& ec) {
    fs::create_directories(to.parent_path(), ec);
    if (ec) {
        return;
    }
    for (int attempt = 0; attempt < 10; ++attempt) {
        fs::rename(from, to, ec);
        if (!ec) {
            return;
        }
        if (ec == std::errc::cross_device_link) {
            fs::copy_file(from, to, fs::copy_options::overwrite_existing, ec);
            if (!ec) {
                fs::remove(from, ec);
                return;
            }
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
    }
}

std::set<fs::path> ReadManifest(const fs::path& install_dir) {
    std::set<fs::path> files;
    std::ifstream stream{install_dir / ManifestName};
    for (std::string line; std::getline(stream, line);) {
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        const fs::path relative{line};
        // has_root_path, not is_relative: on Windows "/x" and "\x" are relative to the drive.
        if (!line.empty() && !relative.has_root_path() &&
            std::ranges::none_of(relative, [](const fs::path& part) {
                return part == ".." || part == ".";
            })) {
            files.insert(relative);
        }
    }
    return files;
}

struct Step {
    fs::path relative;
    bool had_old;
    bool placed_new;
};

// Self-contained FIPS 180-4 SHA-256 streaming hasher so eglantine-updater can verify archives while
// remaining a standalone static executable with zero non-OS DLL dependencies.
class Sha256Hasher {
public:
    void Update(std::span<const std::uint8_t> data) {
        total_bytes += data.size();
        std::size_t offset = 0;
        if (buffer_len > 0) {
            const std::size_t take = (std::min)(data.size(), buffer.size() - buffer_len);
            std::memcpy(buffer.data() + buffer_len, data.data(), take);
            buffer_len += take;
            offset += take;
            if (buffer_len == buffer.size()) {
                Compress(buffer.data());
                buffer_len = 0;
            }
        }
        while (offset + buffer.size() <= data.size()) {
            Compress(data.data() + offset);
            offset += buffer.size();
        }
        if (offset < data.size()) {
            buffer_len = data.size() - offset;
            std::memcpy(buffer.data(), data.data() + offset, buffer_len);
        }
    }

    std::string FinalHex() {
        const std::uint64_t total_bits = total_bytes * 8ULL;
        buffer[buffer_len++] = 0x80u;
        if (buffer_len > 56) {
            std::memset(buffer.data() + buffer_len, 0, buffer.size() - buffer_len);
            Compress(buffer.data());
            buffer_len = 0;
        }
        std::memset(buffer.data() + buffer_len, 0, 56 - buffer_len);
        for (int i = 0; i < 8; ++i) {
            buffer[56 + i] = static_cast<std::uint8_t>(total_bits >> (56 - i * 8));
        }
        Compress(buffer.data());

        static constexpr char HexDigits[] = "0123456789abcdef";
        std::string hex;
        hex.reserve(64);
        for (const std::uint32_t word : state) {
            for (int shift = 28; shift >= 0; shift -= 4) {
                hex.push_back(HexDigits[(word >> shift) & 0xFu]);
            }
        }
        return hex;
    }

private:
    void Compress(const std::uint8_t* block) {
        static constexpr std::array<std::uint32_t, 64> K = {
            0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u,
            0x923f82a4u, 0xab1c5ed5u, 0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u,
            0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u, 0xe49b69c1u, 0xefbe4786u,
            0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
            0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u, 0xc6e00bf3u, 0xd5a79147u,
            0x06ca6351u, 0x14292967u, 0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u,
            0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u, 0xa2bfe8a1u, 0xa81a664bu,
            0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
            0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au,
            0x5b9cca4fu, 0x682e6ff3u, 0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u,
            0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u,
        };

        std::array<std::uint32_t, 64> w{};
        for (std::size_t i = 0; i < 16; ++i) {
            w[i] = (static_cast<std::uint32_t>(block[i * 4 + 0]) << 24) |
                   (static_cast<std::uint32_t>(block[i * 4 + 1]) << 16) |
                   (static_cast<std::uint32_t>(block[i * 4 + 2]) << 8) |
                   static_cast<std::uint32_t>(block[i * 4 + 3]);
        }
        for (std::size_t i = 16; i < 64; ++i) {
            const std::uint32_t s0 = std::rotr(w[i - 15], 7) ^ std::rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
            const std::uint32_t s1 = std::rotr(w[i - 2], 17) ^ std::rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
            w[i] = w[i - 16] + s0 + w[i - 7] + s1;
        }

        std::uint32_t a = state[0];
        std::uint32_t b = state[1];
        std::uint32_t c = state[2];
        std::uint32_t d = state[3];
        std::uint32_t e = state[4];
        std::uint32_t f = state[5];
        std::uint32_t g = state[6];
        std::uint32_t h = state[7];

        for (std::size_t i = 0; i < 64; ++i) {
            const std::uint32_t S1 = std::rotr(e, 6) ^ std::rotr(e, 11) ^ std::rotr(e, 25);
            const std::uint32_t ch = (e & f) ^ ((~e) & g);
            const std::uint32_t temp1 = h + S1 + ch + K[i] + w[i];
            const std::uint32_t S0 = std::rotr(a, 2) ^ std::rotr(a, 13) ^ std::rotr(a, 22);
            const std::uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
            const std::uint32_t temp2 = S0 + maj;

            h = g;
            g = f;
            f = e;
            e = d + temp1;
            d = c;
            c = b;
            b = a;
            a = temp1 + temp2;
        }

        state[0] += a;
        state[1] += b;
        state[2] += c;
        state[3] += d;
        state[4] += e;
        state[5] += f;
        state[6] += g;
        state[7] += h;
    }

    std::array<std::uint32_t, 8> state = {
        0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
        0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u,
    };
    std::array<std::uint8_t, 64> buffer{};
    std::size_t buffer_len{};
    std::uint64_t total_bytes{};
};

int HexNibble(char ch) {
    if (ch >= '0' && ch <= '9') {
        return ch - '0';
    }
    if (ch >= 'a' && ch <= 'f') {
        return 10 + (ch - 'a');
    }
    if (ch >= 'A' && ch <= 'F') {
        return 10 + (ch - 'A');
    }
    return -1;
}

} // namespace

#ifdef _WIN32
Lock::Lock(const fs::path& path)
    : handle(reinterpret_cast<std::intptr_t>(
          CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_ALWAYS,
                      FILE_ATTRIBUTE_NORMAL, nullptr))) {}

Lock::~Lock() {
    if (Held()) {
        CloseHandle(reinterpret_cast<HANDLE>(handle));
    }
}

bool Lock::Held() const {
    return reinterpret_cast<HANDLE>(handle) != INVALID_HANDLE_VALUE;
}
#else
Lock::Lock(const fs::path& path) : handle(open(path.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0666)) {
    // Another user of a shared folder created it, so this one may only read it. flock takes an
    // exclusive lock through a read-only descriptor on local filesystems.
    if (handle < 0 && errno == EACCES) {
        handle = open(path.c_str(), O_RDONLY | O_CLOEXEC);
    }
    if (handle >= 0 && flock(static_cast<int>(handle), LOCK_EX | LOCK_NB) != 0) {
        close(static_cast<int>(handle));
        handle = -1;
    }
}

Lock::~Lock() {
    if (Held()) {
        close(static_cast<int>(handle));
    }
}

bool Lock::Held() const {
    return handle >= 0;
}
#endif

fs::path LockPath(const fs::path& target) {
    // Hidden, so Install never takes it for a file of the version while the helper holds it open.
    return target.parent_path() / fs::path{"."}.concat(target.filename().native()).concat(".lock");
}

fs::path StagedPath(const fs::path& target) {
    return fs::path{target}.concat(".new");
}

fs::path PreviousPath(const fs::path& target) {
    return fs::path{target}.concat(".prev");
}

bool CanReplace(const fs::path& target) {
    std::error_code ec;
    if (!fs::is_regular_file(target, ec)) {
        return false;
    }
    const auto probe =
        target.parent_path() /
        (".eglantine-update-write-test-" +
         std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    if (fs::symlink_status(probe, ec).type() != fs::file_type::not_found) {
        return false;
    }
    const bool writable = std::ofstream{probe}.is_open();
    fs::remove(probe, ec);
    return writable;
}

bool IsValidSha256Hex(std::string_view hex) {
    return hex.size() == 64 &&
           std::ranges::all_of(hex, [](char ch) { return HexNibble(ch) >= 0; });
}

bool Sha256HexEquals(std::string_view a, std::string_view b) {
    if (!IsValidSha256Hex(a) || !IsValidSha256Hex(b)) {
        return false;
    }
    volatile unsigned char diff = 0;
    for (std::size_t i = 0; i < 64; ++i) {
        const unsigned char na = static_cast<unsigned char>(HexNibble(a[i]));
        const unsigned char nb = static_cast<unsigned char>(HexNibble(b[i]));
        diff = static_cast<unsigned char>(diff | static_cast<unsigned char>(na ^ nb));
    }
    return diff == 0;
}

std::optional<std::string> ComputeFileSha256(const fs::path& file, std::error_code& ec) {
    ec.clear();
    if (!fs::is_regular_file(file, ec)) {
        if (!ec) {
            std::error_code exists_ec;
            ec = std::make_error_code(fs::exists(file, exists_ec)
                                          ? std::errc::invalid_argument
                                          : std::errc::no_such_file_or_directory);
        }
        return std::nullopt;
    }
    std::ifstream stream{file, std::ios::binary};
    if (!stream.is_open()) {
        ec = std::make_error_code(std::errc::io_error);
        return std::nullopt;
    }

    Sha256Hasher hasher;
    std::array<char, 65536> chunk{};
    while (stream) {
        stream.read(chunk.data(), static_cast<std::streamsize>(chunk.size()));
        const std::streamsize count = stream.gcount();
        if (count > 0) {
            hasher.Update(
                {reinterpret_cast<const std::uint8_t*>(chunk.data()), static_cast<std::size_t>(count)});
        }
    }
    if (!stream.eof()) {
        ec = std::make_error_code(std::errc::io_error);
        return std::nullopt;
    }
    return hasher.FinalHex();
}

bool VerifyFileSha256(const fs::path& file, std::string_view expected_sha256, std::error_code& ec,
                      bool remove_on_mismatch) {
    if (!IsValidSha256Hex(expected_sha256)) {
        ec = std::make_error_code(std::errc::invalid_argument);
        return false;
    }
    const auto actual = ComputeFileSha256(file, ec);
    if (!actual) {
        return false;
    }
    if (!Sha256HexEquals(*actual, expected_sha256)) {
        if (remove_on_mismatch) {
            std::error_code remove_ec;
            fs::remove(file, remove_ec);
        }
        ec = std::make_error_code(std::errc::bad_message);
        return false;
    }
    ec.clear();
    return true;
}

bool Swap(const fs::path& staged, const fs::path& target, std::error_code& ec) {
    const auto previous = PreviousPath(target);
    const auto permissions = fs::status(target, ec).permissions();
    if (ec) {
        return false;
    }
    fs::permissions(staged,
                    permissions | fs::perms::owner_exec | fs::perms::group_exec |
                        fs::perms::others_exec,
                    ec);
    if (ec) {
        return false;
    }
    fs::remove(previous, ec);
    if (ec) {
        return false;
    }
    fs::rename(target, previous, ec);
    if (ec) {
        return false;
    }
    fs::rename(staged, target, ec);
    if (ec) {
        std::error_code restore_ec;
        fs::rename(previous, target, restore_ec);
        return false;
    }
    return true;
}

bool SwapVerified(const fs::path& staged, const fs::path& target, std::string_view expected_sha256,
                  std::error_code& ec) {
    if (!VerifyFileSha256(staged, expected_sha256, ec, /*remove_on_mismatch=*/true)) {
        return false;
    }
    return Swap(staged, target, ec);
}

bool Rollback(const fs::path& target, std::error_code& ec) {
    const auto previous = PreviousPath(target);
    const auto scratch = StagedPath(target);
    if (!fs::is_regular_file(previous, ec)) {
        if (!ec) {
            ec = std::make_error_code(std::errc::no_such_file_or_directory);
        }
        return false;
    }
    fs::remove(scratch, ec);
    if (ec) {
        return false;
    }
    fs::rename(previous, scratch, ec);
    if (ec) {
        return false;
    }
    fs::rename(target, previous, ec);
    if (ec) {
        std::error_code restore_ec;
        fs::rename(scratch, previous, restore_ec);
        return false;
    }
    fs::rename(scratch, target, ec);
    if (ec) {
        std::error_code restore_ec;
        fs::rename(previous, target, restore_ec);
        return false;
    }
    return true;
}

bool HasPendingBackup(const fs::path& install_dir) {
    std::error_code ec;
    const auto pending_backup = install_dir / PendingBackupName;
    if (!fs::exists(pending_backup, ec)) {
        return static_cast<bool>(ec);
    }
    // Anything that cannot be listed counts as holding files, so it is never removed unseen.
    const fs::directory_iterator it{pending_backup, ec};
    return ec || it != fs::directory_iterator{};
}

bool Install(const fs::path& staging, const fs::path& install_dir, std::error_code& ec) {
    if (HasPendingBackup(install_dir)) {
        ec = std::make_error_code(std::errc::file_exists);
        return false;
    }

    std::set<fs::path> new_files;
    for (fs::recursive_directory_iterator it{staging, ec}, end; !ec && it != end;
         it.increment(ec)) {
        std::error_code entry_ec;
        if (it->is_symlink(entry_ec)) {
            ec = std::make_error_code(std::errc::invalid_argument);
            return false;
        }
        if (entry_ec) {
            ec = entry_ec;
            return false;
        }
        if (!it->is_regular_file(entry_ec) || entry_ec) {
            continue;
        }
        const auto relative = fs::relative(it->path(), staging, entry_ec);
        if (entry_ec) {
            ec = entry_ec;
            return false;
        }
        if (!IsProtected(relative) && relative != fs::path{ManifestName}) {
            new_files.insert(relative);
        }
    }
    if (ec) {
        return false;
    }
    // An empty staging folder would otherwise read as a version with no files.
    if (new_files.empty()) {
        ec = std::make_error_code(std::errc::invalid_argument);
        return false;
    }

    // A fresh update is the whole new version. A backup brings its own manifest, which lists the
    // whole version it holds, while its files are only the ones that changed.
    const fs::path manifest_name{ManifestName};
    auto target_manifest = ReadManifest(staging);
    if (target_manifest.empty()) {
        target_manifest = new_files;
        std::ofstream stream{staging / manifest_name, std::ios::binary};
        for (const auto& relative : new_files) {
            stream << relative.generic_string() << '\n';
        }
        if (!stream.good()) {
            ec = std::make_error_code(std::errc::io_error);
            return false;
        }
    }
    new_files.insert(manifest_name);

    std::vector<fs::path> obsolete;
    const auto installed_manifest = ReadManifest(install_dir);
    for (const auto& relative : installed_manifest) {
        if (!target_manifest.contains(relative) && !IsProtected(relative)) {
            obsolete.push_back(relative);
        }
    }

    const auto backup = install_dir / BackupName;
    const auto pending_backup = install_dir / PendingBackupName;
    // Empty, as HasPendingBackup said, or not there at all.
    fs::remove(pending_backup, ec);
    if (ec) {
        return false;
    }
    fs::create_directories(pending_backup, ec);
    if (ec) {
        return false;
    }

    // Without a manifest from an earlier update, record the files that are there now, so that
    // restoring this backup knows the whole version it brings back. Only folders the new version
    // also ships are read: a restore makes this list the installed manifest, and the next update
    // removes what it lists, so a folder of the user's own must never end up in it.
    if (installed_manifest.empty()) {
        std::set<fs::path> shipped_folders;
        for (const auto& relative : new_files) {
            if (std::next(relative.begin()) != relative.end()) {
                shipped_folders.insert(*relative.begin());
            }
        }
        std::ofstream stream{pending_backup / manifest_name, std::ios::binary};
        for (fs::directory_iterator entry{install_dir, ec}, end; !ec && entry != end;
             entry.increment(ec)) {
            const auto name = entry->path().filename();
            if (!IsAscii(name) || name.native().front() == '.' || IsProtected(name)) {
                continue;
            }
            std::error_code entry_ec;
            if (entry->is_regular_file(entry_ec)) {
                stream << name.generic_string() << '\n';
                continue;
            }
            if (entry_ec || !shipped_folders.contains(name)) {
                continue;
            }
            for (fs::recursive_directory_iterator it{entry->path(), entry_ec}, it_end;
                 !entry_ec && it != it_end; it.increment(entry_ec)) {
                const auto relative = it->path().lexically_relative(install_dir);
                std::error_code file_ec;
                if (it->is_regular_file(file_ec) && !file_ec && IsAscii(relative)) {
                    stream << relative.generic_string() << '\n';
                }
            }
        }
        const bool write_ok = !ec && stream.good();
        stream.close();
        if (!write_ok) {
            std::error_code remove_ec;
            fs::remove_all(pending_backup, remove_ec);
            ec = std::make_error_code(std::errc::io_error);
            return false;
        }
    }

    std::vector<Step> steps;
    const auto roll_back = [&] {
        std::error_code ignored;
        bool restored = true;
        for (auto step = steps.rbegin(); step != steps.rend(); ++step) {
            const auto target = install_dir / step->relative;
            if (step->placed_new) {
                Move(target, staging / step->relative, ignored);
            }
            if (step->had_old) {
                std::error_code undo_ec;
                Move(pending_backup / step->relative, target, undo_ec);
                restored = restored && !undo_ec;
            }
        }
        // A file that could not be put back has its only copy in the pending backup.
        if (restored) {
            fs::remove_all(pending_backup, ignored);
        }
    };

    for (const auto& relative : obsolete) {
        const auto target = install_dir / relative;
        if (!fs::exists(target, ec)) {
            continue;
        }
        Move(target, pending_backup / relative, ec);
        if (ec) {
            roll_back();
            return false;
        }
        steps.push_back({relative, true, false});
    }
    for (const auto& relative : new_files) {
        const auto target = install_dir / relative;
        const bool had_old = fs::exists(target, ec);
        if (had_old) {
            Move(target, pending_backup / relative, ec);
            if (ec) {
                roll_back();
                return false;
            }
        }
        steps.push_back({relative, had_old, false});
        Move(staging / relative, target, ec);
        if (ec) {
            roll_back();
            return false;
        }
        steps.back().placed_new = true;
    }

    // The new version is in place, so a backup that cannot be swapped no longer fails the install.
    std::error_code cleanup_ec;
    fs::remove_all(backup, cleanup_ec);
    fs::rename(pending_backup, backup, cleanup_ec);
    if (!fs::equivalent(staging, backup, cleanup_ec)) {
        fs::remove_all(staging, cleanup_ec);
    }
    ec.clear();
    return true;
}

bool InstallVerified(const fs::path& staging, const fs::path& install_dir,
                     const fs::path& verified_file, std::string_view expected_sha256,
                     std::error_code& ec) {
    if (!VerifyFileSha256(verified_file, expected_sha256, ec, /*remove_on_mismatch=*/true)) {
        if (staging.filename() == ".update-staging") {
            std::error_code ignored;
            fs::remove_all(staging, ignored);
        }
        return false;
    }
    return Install(staging, install_dir, ec);
}

std::optional<UpdaterArguments> ParseUpdaterArguments(std::span<const std::string_view> args) {
    std::vector<std::string_view> positional;
    std::optional<std::string_view> expected_sha256;
    std::optional<std::string_view> archive;

    for (std::size_t i = 0; i < args.size(); ++i) {
        const std::string_view arg = args[i];
        if (arg == "--expected-sha256") {
            if (expected_sha256.has_value() || i + 1 >= args.size()) {
                return std::nullopt;
            }
            expected_sha256 = args[++i];
        } else if (arg.starts_with("--expected-sha256=")) {
            if (expected_sha256.has_value()) {
                return std::nullopt;
            }
            expected_sha256 = arg.substr(std::string_view{"--expected-sha256="}.size());
        } else if (arg == "--archive") {
            if (archive.has_value() || i + 1 >= args.size()) {
                return std::nullopt;
            }
            archive = args[++i];
        } else if (arg.starts_with("--archive=")) {
            if (archive.has_value()) {
                return std::nullopt;
            }
            archive = arg.substr(std::string_view{"--archive="}.size());
        } else if (arg.starts_with("--")) {
            return std::nullopt;
        } else {
            positional.push_back(arg);
        }
    }

    if (positional.size() != 4) {
        return std::nullopt;
    }
    for (const auto value : positional) {
        if (value.empty()) {
            return std::nullopt;
        }
    }

    std::uint64_t pid = 0;
    const auto [ptr, parse_ec] =
        std::from_chars(positional[0].data(), positional[0].data() + positional[0].size(), pid);
    if (parse_ec != std::errc{} || ptr != positional[0].data() + positional[0].size()) {
        return std::nullopt;
    }

    if (archive.has_value() && (archive->empty() || !expected_sha256.has_value())) {
        return std::nullopt;
    }
    if (expected_sha256.has_value() && !IsValidSha256Hex(*expected_sha256)) {
        return std::nullopt;
    }

    UpdaterArguments parsed{};
    parsed.pid = pid;
    parsed.staging = fs::path{positional[1]};
    parsed.install_dir = fs::path{positional[2]};
    parsed.program = fs::path{positional[3]};
    if (expected_sha256.has_value()) {
        parsed.verify_hash = true;
        parsed.expected_sha256 = std::string{*expected_sha256};
        parsed.archive = archive.has_value() ? fs::path{*archive}
                                             : (parsed.staging / parsed.program.filename());
    }
    return parsed;
}

std::string StripPathListEntries(std::string_view list, std::string_view dir) {
    if (dir.empty()) {
        return std::string{list};
    }
    std::string result;
    while (!list.empty()) {
        const auto end = list.find(':');
        const auto entry = list.substr(0, end);
        list = end == std::string_view::npos ? std::string_view{} : list.substr(end + 1);
        const bool inside = entry == dir || (entry.starts_with(dir) && entry[dir.size()] == '/');
        if (entry.empty() || inside) {
            continue;
        }
        if (!result.empty()) {
            result += ':';
        }
        result += entry;
    }
    return result;
}

} // namespace UpdateInstaller
