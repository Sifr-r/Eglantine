// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include "yuzu_cmd/core_dispatch.h"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string_view>
#include <vector>

#include <fmt/format.h>

#include "common/fs/fs_util.h"
#include "common/string_util.h"
#include "core/core.h"
#include "core/file_sys/registered_cache.h"
#include "core/file_sys/vfs/vfs_real.h"
#include "core/hle/service/filesystem/filesystem.h"
#include "core/loader/loader.h"

#ifdef _WIN32
#include <windows.h>
#else
#include <unistd.h>
#if defined(__APPLE__)
#include <mach-o/dyld.h>
#endif
#endif

namespace YuzuCmd {
namespace {

[[nodiscard]] std::string ToLowerAscii(std::string_view input) {
    std::string out{input};
    for (char& ch : out) {
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    }
    return out;
}

[[nodiscard]] std::optional<Core::CoreSelection> ParseCoreValue(std::string_view raw) noexcept {
    const std::string lower = ToLowerAscii(raw);
    if (lower == "nx1") {
        return Core::CoreSelection::Nx1;
    }
    if (lower == "nx2") {
        return Core::CoreSelection::Nx2;
    }
    if (lower == "auto") {
        return Core::CoreSelection::Auto;
    }
    return std::nullopt;
}

[[nodiscard]] bool LongOptionTakesSeparateArg(std::string_view option) noexcept {
    constexpr std::string_view kValueOptions[] = {
        "--config",      "--game",        "--multiplayer",  "--user",
        "--input-profile", "--mcp-port",  "--pack-nup",     "--unpack-nup",
        "--edit-nup",    "--nup-name",    "--nup-icon",     "--nup-version",
        "--nup-publisher", "--core",
    };
    for (const auto candidate : kValueOptions) {
        if (option == candidate) {
            return true;
        }
    }
    return false;
}

[[nodiscard]] int CountShortOptionArgs(std::string_view arg, int remaining) noexcept {
    if (!arg.starts_with('-')) {
        return 0;
    }

    constexpr std::string_view required_argument_options = "cgmpui";
    int consumed = 0;
    for (std::size_t i = 1; i < arg.size(); ++i) {
        const char option = arg[i];
        if (option == 'd') {
            // Its optional port can only be attached to -d.
            break;
        }
        if (required_argument_options.find(option) != std::string_view::npos) {
            // A following character is the start of this option's operand.
            return consumed + (i + 1 == arg.size() && consumed < remaining);
        }
        if (option == 'x' && consumed < remaining) {
            ++consumed;
        }
    }
    return consumed;
}

#if defined(EGLANTINE_CORE_NX1) && !defined(EGLANTINE_CORE_NX2)
[[nodiscard]] std::filesystem::path GetCurrentExecutablePath(const char* argv0) {
#ifdef _WIN32
    std::wstring buffer(MAX_PATH, L'\0');
    for (;;) {
        const DWORD len =
            GetModuleFileNameW(nullptr, buffer.data(), static_cast<DWORD>(buffer.size()));
        if (len == 0) {
            break;
        }
        if (len < buffer.size()) {
            buffer.resize(len);
            return std::filesystem::path{buffer};
        }
        if (buffer.size() >= 32768) {
            break;
        }
        buffer.resize(buffer.size() * 2);
    }
#elif defined(__linux__)
    std::error_code ec;
    const auto proc_exe = std::filesystem::read_symlink("/proc/self/exe", ec);
    if (!ec && !proc_exe.empty()) {
        return proc_exe;
    }
#elif defined(__APPLE__)
    uint32_t size = 0;
    _NSGetExecutablePath(nullptr, &size);
    if (size > 0) {
        std::string path(size, '\0');
        if (_NSGetExecutablePath(path.data(), &size) == 0) {
            path.resize(std::strlen(path.c_str()));
            return std::filesystem::path{path};
        }
    }
#endif
    if (argv0 != nullptr && argv0[0] != '\0') {
        return std::filesystem::path{Common::FS::ToU8String(argv0)};
    }
    return {};
}

#ifdef _WIN32
void AppendQuotedWindowsArg(std::wstring& cmdline, std::wstring_view arg) {
    if (!cmdline.empty()) {
        cmdline.push_back(L' ');
    }
    if (!arg.empty() && arg.find_first_of(L" \t\n\v\"") == std::wstring_view::npos) {
        cmdline.append(arg);
        return;
    }
    cmdline.push_back(L'"');
    for (auto it = arg.begin();; ++it) {
        std::size_t backslashes = 0;
        while (it != arg.end() && *it == L'\\') {
            ++it;
            ++backslashes;
        }
        if (it == arg.end()) {
            cmdline.append(backslashes * 2, L'\\');
            break;
        }
        if (*it == L'"') {
            cmdline.append(backslashes * 2 + 1, L'\\');
            cmdline.push_back(L'"');
        } else {
            cmdline.append(backslashes, L'\\');
            cmdline.push_back(*it);
        }
    }
    cmdline.push_back(L'"');
}
#endif
#endif

} // namespace

Core::CoreSelection ScanExplicitCoreArg(int argc, char* const argv[],
                                        const wchar_t* const argv_w[]) noexcept {
    Core::CoreSelection result = Core::CoreSelection::Auto;
    if (argc <= 1 || argv == nullptr) {
        return result;
    }

    auto arg_at = [&](int index) -> std::string {
#ifdef _WIN32
        if (argv_w != nullptr && argv_w[index] != nullptr) {
            return Common::UTF16ToUTF8(argv_w[index]);
        }
#else
        (void)argv_w;
#endif
        return argv[index] != nullptr ? std::string{argv[index]} : std::string{};
    };

    for (int i = 1; i < argc; ++i) {
        const std::string arg = arg_at(i);
        if (arg == "--") {
            break;
        }
        if (arg.starts_with("--core=")) {
            result =
                ParseCoreValue(std::string_view{arg}.substr(7)).value_or(Core::CoreSelection::Auto);
            continue;
        }
        if (arg == "--core") {
            // Leave an invalid final selection for the full parser to diagnose.
            if (i + 1 == argc) {
                return Core::CoreSelection::Auto;
            }
            result = ParseCoreValue(arg_at(++i)).value_or(Core::CoreSelection::Auto);
            continue;
        }
        if (i + 1 == argc) {
            break;
        }
        if (arg.starts_with("--")) {
            i += LongOptionTakesSeparateArg(arg);
            continue;
        }
        i += CountShortOptionArgs(arg, argc - i - 1);
    }
    return result;
}

std::optional<Core::PlatformResolution> ParseCliPlatformOverride(const char* value) noexcept {
    if (value == nullptr || value[0] == '\0') {
        return std::nullopt;
    }
    const std::string lower = ToLowerAscii(value);
    if (lower == "1" || lower == "switch1") {
        return Core::PlatformResolution::OverrideSwitch1;
    }
    if (lower == "2" || lower == "switch2") {
        return Core::PlatformResolution::OverrideSwitch2;
    }
    return std::nullopt;
}

void NormalizePlatformEnv() noexcept {
    const char* value = std::getenv("EDEN_NX2_PLATFORM");
    if (value == nullptr || value[0] == '\0') {
        return;
    }
    const std::string lower = ToLowerAscii(value);
    const char* normalized = nullptr;
    if (lower == "switch1") {
        normalized = "1";
    } else if (lower == "switch2") {
        normalized = "2";
    } else {
        return;
    }
#ifdef _WIN32
    _putenv_s("EDEN_NX2_PLATFORM", normalized);
#else
    setenv("EDEN_NX2_PLATFORM", normalized, 1);
#endif
}

bool ProbeSwitch2Platform(Core::System& system, const std::string& filepath) {
    auto filesystem = std::make_shared<FileSys::RealVfsFilesystem>();
    system.SetFilesystem(filesystem);
    system.SetContentProvider(std::make_unique<FileSys::ContentProviderUnion>());
    system.GetFileSystemController().CreateFactories(*filesystem);

    const auto file = Core::GetGameFileFromPath(filesystem, filepath);
    if (file == nullptr) {
        return false;
    }
    const auto loader = Loader::GetLoader(system, file);
    if (loader == nullptr) {
        return false;
    }
    const auto profile = Core::ResolvePlatformProfile(system, loader.get(), std::nullopt);
    return profile.IsSwitch2();
}

DispatchResult SpawnSiblingNx2(int argc, char* const argv[], const wchar_t* const argv_w[]) {
#if defined(EGLANTINE_CORE_NX1) && !defined(EGLANTINE_CORE_NX2)
    const char* argv0 = (argc > 0 && argv != nullptr) ? argv[0] : nullptr;
    const auto self_path = GetCurrentExecutablePath(argv0);

    std::error_code ec;
    if (self_path.empty() || !std::filesystem::exists(self_path, ec)) {
        return {false, 1,
                fmt::format("Eglantine host executable not found: {}",
                            Common::FS::PathToUTF8String(self_path))};
    }

#ifdef _WIN32
    std::wstring cmdline;
    AppendQuotedWindowsArg(cmdline, self_path.wstring());
    AppendQuotedWindowsArg(cmdline, L"--core-worker");
    AppendQuotedWindowsArg(cmdline, L"nx2");
    for (int i = 1; i < argc; ++i) {
        if (argv_w != nullptr && argv_w[i] != nullptr) {
            AppendQuotedWindowsArg(cmdline, argv_w[i]);
        } else if (argv != nullptr && argv[i] != nullptr) {
            AppendQuotedWindowsArg(cmdline, Common::UTF8ToUTF16W(argv[i]));
        } else {
            AppendQuotedWindowsArg(cmdline, L"");
        }
    }

    HANDLE job = CreateJobObjectW(nullptr, nullptr);
    if (job != nullptr) {
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION info{};
        info.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        if (!SetInformationJobObject(job, JobObjectExtendedLimitInformation, &info, sizeof(info))) {
            CloseHandle(job);
            job = nullptr;
        }
    }

    constexpr DWORD kStdHandleIds[] = {STD_INPUT_HANDLE, STD_OUTPUT_HANDLE, STD_ERROR_HANDLE};
    std::vector<HANDLE> inherited_handles;
    inherited_handles.reserve(3);
    for (const DWORD std_id : kStdHandleIds) {
        HANDLE handle = GetStdHandle(std_id);
        if (handle == nullptr || handle == INVALID_HANDLE_VALUE) {
            continue;
        }
        DWORD handle_flags = 0;
        if (!GetHandleInformation(handle, &handle_flags) ||
            (handle_flags & HANDLE_FLAG_INHERIT) == 0) {
            continue;
        }
        if (std::find(inherited_handles.begin(), inherited_handles.end(), handle) ==
            inherited_handles.end()) {
            inherited_handles.push_back(handle);
        }
    }

    STARTUPINFOEXW si_ex{};
    si_ex.StartupInfo.cb = sizeof(STARTUPINFOW);
    DWORD flags = job != nullptr ? CREATE_SUSPENDED : 0;
    BOOL inherit_handles = FALSE;

    std::vector<std::uintptr_t> attr_storage;
    LPPROC_THREAD_ATTRIBUTE_LIST attr_list = nullptr;
    struct AttrListGuard {
        LPPROC_THREAD_ATTRIBUTE_LIST* list;
        ~AttrListGuard() {
            if (list != nullptr && *list != nullptr) {
                DeleteProcThreadAttributeList(*list);
            }
        }
    } attr_guard{&attr_list};

    if (!inherited_handles.empty()) {
        SIZE_T attr_size = 0;
        InitializeProcThreadAttributeList(nullptr, 1, 0, &attr_size);
        if (attr_size == 0) {
            const DWORD err = GetLastError();
            if (job != nullptr) {
                CloseHandle(job);
            }
            return {false, 1,
                    fmt::format("Failed to size process attribute list for {} (Win32 error {})",
                                Common::FS::PathToUTF8String(self_path), err)};
        }
        attr_storage.resize((attr_size + sizeof(std::uintptr_t) - 1) / sizeof(std::uintptr_t));
        auto* list = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attr_storage.data());
        if (!InitializeProcThreadAttributeList(list, 1, 0, &attr_size)) {
            const DWORD err = GetLastError();
            if (job != nullptr) {
                CloseHandle(job);
            }
            return {
                false, 1,
                fmt::format("Failed to initialize process attribute list for {} (Win32 error {})",
                            Common::FS::PathToUTF8String(self_path), err)};
        }
        attr_list = list;
        if (!UpdateProcThreadAttribute(attr_list, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
                                       inherited_handles.data(),
                                       inherited_handles.size() * sizeof(HANDLE), nullptr,
                                       nullptr)) {
            const DWORD err = GetLastError();
            if (job != nullptr) {
                CloseHandle(job);
            }
            return {false, 1,
                    fmt::format("Failed to restrict inherited handles for {} (Win32 error {})",
                                Common::FS::PathToUTF8String(self_path), err)};
        }
        si_ex.StartupInfo.cb = sizeof(STARTUPINFOEXW);
        si_ex.lpAttributeList = attr_list;
        flags |= EXTENDED_STARTUPINFO_PRESENT;
        inherit_handles = TRUE;
    }

    std::fflush(nullptr);
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(self_path.c_str(), cmdline.data(), nullptr, nullptr, inherit_handles, flags,
                        nullptr, nullptr, &si_ex.StartupInfo, &pi)) {
        const DWORD err = GetLastError();
        if (job != nullptr) {
            CloseHandle(job);
        }
        return {false, 1,
                fmt::format("Failed to launch {} (Win32 error {})",
                            Common::FS::PathToUTF8String(self_path), err)};
    }
    if (job != nullptr) {
        if (!AssignProcessToJobObject(job, pi.hProcess)) {
            CloseHandle(job);
            job = nullptr;
        }
        ResumeThread(pi.hThread);
    }
    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD exit_code = 1;
    GetExitCodeProcess(pi.hProcess, &exit_code);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    if (job != nullptr) {
        CloseHandle(job);
    }
    return {true, static_cast<int>(exit_code), {}};
#else
    (void)argv_w;
    std::string self_str = self_path.string();
    std::string flag = "--core-worker";
    std::string core_name = "nx2";
    std::vector<char*> exec_argv;
    exec_argv.reserve(static_cast<std::size_t>(argc) + 3);
    exec_argv.push_back(self_str.data());
    exec_argv.push_back(flag.data());
    exec_argv.push_back(core_name.data());
    for (int i = 1; i < argc; ++i) {
        exec_argv.push_back(argv[i]);
    }
    exec_argv.push_back(nullptr);

    std::fflush(nullptr);
    if (self_path.has_parent_path()) {
        execv(self_str.c_str(), exec_argv.data());
    } else {
        execvp(self_str.c_str(), exec_argv.data());
    }
    return {false, 1, fmt::format("Failed to execute {}: {}", self_str, std::strerror(errno))};
#endif
#else
    (void)argc;
    (void)argv;
    (void)argv_w;
    return {false, 1, "nx2 core worker cannot re-exec nx2"};
#endif
}

} // namespace YuzuCmd
