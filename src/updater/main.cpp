// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// SPDX-FileCopyrightText: Copyright 2026 Lichii Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// Installs a staged update for Windows. Eglantine copies this program to a temporary folder and starts
// it before closing, because the running eglantine.exe and its DLLs cannot be replaced.
//
// eglantine-updater.exe <process id> <staging folder> <install folder> <program to start>
//                       [--expected-sha256 <64-hex-sha256>] [--archive <path>]

#include <cstdint>
#include <cstdlib>
#include <cwchar>
#include <filesystem>
#include <fstream>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#include <windows.h>

#include <shellapi.h>

#include "frontend_common/update_installer.h"

namespace fs = std::filesystem;

namespace {

void Log(const fs::path& install_dir, const std::string& message) {
    std::ofstream{install_dir / ".update-helper.log", std::ios::app} << message << '\n';
}

std::optional<std::string> WideToAscii(std::wstring_view text) {
    std::string out;
    out.reserve(text.size());
    for (const wchar_t ch : text) {
        if (static_cast<unsigned int>(ch) > 0x7Fu) {
            return std::nullopt;
        }
        out.push_back(static_cast<char>(ch));
    }
    return out;
}

bool ParsePid(std::wstring_view text, DWORD& out_pid) {
    if (text.empty()) {
        return false;
    }
    std::uint64_t value = 0;
    for (const wchar_t ch : text) {
        if (ch < L'0' || ch > L'9') {
            return false;
        }
        value = value * 10 + static_cast<std::uint64_t>(ch - L'0');
        if (value > 0xFFFFFFFFULL) {
            return false;
        }
    }
    out_pid = static_cast<DWORD>(value);
    return true;
}

bool IsStagingDirectory(const fs::path& path) {
    fs::path normalized = path.lexically_normal();
    while (!normalized.empty() &&
           (normalized.filename().empty() || normalized.filename() == ".")) {
        if (!normalized.has_parent_path() || normalized == normalized.parent_path()) {
            break;
        }
        normalized = normalized.parent_path();
    }
    return normalized.filename() == ".update-staging";
}

bool IsPathInsideDirectory(const fs::path& candidate, const fs::path& directory) {
    std::error_code ec;
    const fs::path canon_dir = fs::weakly_canonical(directory, ec);
    if (ec || canon_dir.empty()) {
        return false;
    }
    const fs::path canon_candidate = fs::weakly_canonical(candidate, ec);
    if (ec || canon_candidate.empty()) {
        return false;
    }
    const fs::path rel = canon_candidate.lexically_relative(canon_dir);
    if (rel.empty() || rel == ".") {
        return false;
    }
    const auto first = *rel.begin();
    return first != ".." && !rel.is_absolute();
}

} // namespace

int WINAPI WinMain(HINSTANCE, HINSTANCE, LPSTR, int) {
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (!argv || argc < 5) {
        if (argv) {
            LocalFree(argv);
        }
        return 2;
    }

    std::vector<std::wstring_view> positional;
    std::optional<std::string> expected_sha256;
    std::optional<fs::path> archive;
    bool parse_ok = true;

    for (int i = 1; i < argc && parse_ok; ++i) {
        const std::wstring_view arg{argv[i]};
        if (arg == L"--expected-sha256") {
            if (expected_sha256.has_value() || i + 1 >= argc) {
                parse_ok = false;
                break;
            }
            expected_sha256 = WideToAscii(argv[++i]);
            if (!expected_sha256.has_value()) {
                parse_ok = false;
            }
        } else if (arg.starts_with(L"--expected-sha256=")) {
            if (expected_sha256.has_value()) {
                parse_ok = false;
                break;
            }
            expected_sha256 =
                WideToAscii(arg.substr(std::wstring_view{L"--expected-sha256="}.size()));
            if (!expected_sha256.has_value()) {
                parse_ok = false;
            }
        } else if (arg == L"--archive") {
            if (archive.has_value() || i + 1 >= argc) {
                parse_ok = false;
                break;
            }
            archive = fs::path{argv[++i]};
        } else if (arg.starts_with(L"--archive=")) {
            if (archive.has_value()) {
                parse_ok = false;
                break;
            }
            archive = fs::path{arg.substr(std::wstring_view{L"--archive="}.size())};
        } else if (arg.starts_with(L"--")) {
            parse_ok = false;
        } else {
            positional.push_back(arg);
        }
    }

    DWORD pid = 0;
    if (!parse_ok || positional.size() != 4 || !ParsePid(positional[0], pid) ||
        positional[1].empty() || positional[2].empty() || positional[3].empty()) {
        LocalFree(argv);
        return 2;
    }
    if (archive.has_value() && (archive->empty() || !expected_sha256.has_value())) {
        LocalFree(argv);
        return 2;
    }
    if (expected_sha256.has_value() && !UpdateInstaller::IsValidSha256Hex(*expected_sha256)) {
        LocalFree(argv);
        return 2;
    }

    const fs::path staging{positional[1]};
    const fs::path install_dir{positional[2]};
    const fs::path program{positional[3]};
    LocalFree(argv);

    if (!IsPathInsideDirectory(program, install_dir)) {
        Log(install_dir, "Refused to start program outside install directory");
        return 2;
    }

    if (HANDLE process = OpenProcess(SYNCHRONIZE, FALSE, pid)) {
        const DWORD wait = WaitForSingleObject(process, 120000);
        CloseHandle(process);
        if (wait != WAIT_OBJECT_0) {
            Log(install_dir, "Eglantine did not close in time, the update was not installed");
            if (IsStagingDirectory(staging)) {
                std::error_code ignored;
                fs::remove_all(staging, ignored);
            }
            MessageBoxW(nullptr,
                        L"Eglantine did not close in time, so the update was not installed. Your "
                        L"installation was not changed. Try the update again.",
                        L"Eglantine update", MB_OK | MB_ICONINFORMATION);
            return 1;
        }
    }

    // Eglantine released the lock when it handed over, so another window may have taken it since.
    const UpdateInstaller::Lock lock{UpdateInstaller::LockPath(program)};
    if (!lock.Held()) {
        Log(install_dir, "Another update holds the lock, the update was not installed");
        MessageBoxW(nullptr,
                    L"Another Eglantine window is updating this installation, so this update was "
                    L"not installed. Start Eglantine again once it has finished.",
                    L"Eglantine update", MB_OK | MB_ICONINFORMATION);
        return 1;
    }

    // Files an earlier failed install could not put back; Install would refuse, so say why.
    if (UpdateInstaller::HasPendingBackup(install_dir)) {
        Log(install_dir, "Files from an earlier failed update are in .update-backup.tmp, the "
                         "update was not installed");
        if (staging.filename() == ".update-staging") {
            std::error_code ignored;
            fs::remove_all(staging, ignored);
        }
        MessageBoxW(nullptr,
                    L"An earlier update could not put back some files of your previous version. "
                    L"They are kept in .update-backup.tmp in the Eglantine folder. Copy them back "
                    L"from there, or delete that folder if you no longer need them, then try the "
                    L"update again. Your installation was not changed.",
                    L"Eglantine update", MB_OK | MB_ICONINFORMATION);
        return 1;
    }

    std::error_code ec;
    bool installed = false;
    if (expected_sha256.has_value()) {
        const fs::path verify_target =
            archive.has_value() ? *archive : (staging / program.filename());
        if (!UpdateInstaller::VerifyFileSha256(verify_target, *expected_sha256, ec,
                                               /*remove_on_mismatch=*/true)) {
            Log(install_dir,
                "SHA-256 verification failed before installing update: " + ec.message());
            if (IsStagingDirectory(staging)) {
                std::error_code ignored;
                fs::remove_all(staging, ignored);
            }
            MessageBoxW(nullptr,
                        L"The downloaded update failed SHA-256 integrity verification and was not "
                        L"installed. Your installation was not changed.",
                        L"Eglantine update", MB_OK | MB_ICONERROR);
            return 1;
        }
    }
    installed = UpdateInstaller::Install(staging, install_dir, ec);
    if (installed) {
        Log(install_dir, "Installed the staged update");
    } else if (std::error_code ignored;
               fs::exists(install_dir / UpdateInstaller::PendingBackupName, ignored)) {
        Log(install_dir,
            "Install failed, some previous files are still in .update-backup.tmp: " + ec.message());
        MessageBoxW(nullptr,
                    L"Eglantine could not install the update, and some files of your previous "
                    L"version could not be put back. They are kept in .update-backup.tmp in the "
                    L"Eglantine folder. Copy them back from there, or download Eglantine again. "
                    L"Your settings and data are not affected.",
                    L"Eglantine update", MB_OK | MB_ICONERROR);
        return 1;
    } else {
        Log(install_dir, "Install failed, the previous files were put back: " + ec.message());
        MessageBoxW(nullptr,
                    L"Eglantine could not install the update. Your previous version was put back and "
                    L"will start now. See .update-helper.log in the Eglantine folder for details.",
                    L"Eglantine update", MB_OK | MB_ICONERROR);
    }

    std::wstring command = L"\"" + program.wstring() + L"\"";
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION info{};
    if (!CreateProcessW(program.c_str(), command.data(), nullptr, nullptr, FALSE, 0, nullptr,
                        install_dir.c_str(), &startup, &info)) {
        Log(install_dir, "Could not start the program after the update");
        return 1;
    }
    CloseHandle(info.hThread);
    CloseHandle(info.hProcess);
    return installed ? 0 : 1;
}
