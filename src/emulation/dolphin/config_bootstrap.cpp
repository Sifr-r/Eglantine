// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include "config_bootstrap.h"

#include <cstdlib>
#include <system_error>

#include "Common/Config/Config.h"
#include "Common/FileUtil.h"
#include "Common/MsgHandler.h"
#include "Core/Config/MainSettings.h"
#include "UICommon/UICommon.h"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <shlobj.h>
#include <windows.h>
#elif defined(__APPLE__)
#include <mach-o/dyld.h>
#else
#include <unistd.h>
#endif

namespace EglantineDolphin {
namespace {

std::filesystem::path ExecutableDir() {
#ifdef _WIN32
    std::wstring buf(MAX_PATH, L'\0');
    for (;;) {
        const DWORD len = GetModuleFileNameW(nullptr, buf.data(), static_cast<DWORD>(buf.size()));
        if (len == 0) {
            return {};
        }
        if (len < buf.size()) {
            buf.resize(len);
            return std::filesystem::path(buf).parent_path();
        }
        buf.resize(buf.size() * 2);
    }
#elif defined(__APPLE__)
    uint32_t size = 0;
    _NSGetExecutablePath(nullptr, &size);
    std::string buf(size, '\0');
    if (_NSGetExecutablePath(buf.data(), &size) == 0) {
        return std::filesystem::path(buf.c_str()).parent_path();
    }
    return {};
#else
    std::error_code ec;
    const auto exe = std::filesystem::read_symlink("/proc/self/exe", ec);
    return ec ? std::filesystem::path{} : exe.parent_path();
#endif
}

std::filesystem::path DefaultEdenDataDir() {
#ifdef _WIN32
    PWSTR appdata = nullptr;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_RoamingAppData, 0, nullptr, &appdata)) && appdata) {
        std::filesystem::path dir{appdata};
        CoTaskMemFree(appdata);
        return dir / "eden";
    }
    if (const char* env = std::getenv("APPDATA"); env && *env) {
        return std::filesystem::path(env) / "eden";
    }
    return std::filesystem::current_path() / "user";
#elif defined(__APPLE__)
    if (const char* home = std::getenv("HOME"); home && *home) {
        return std::filesystem::path(home) / "Library" / "Application Support" / "eden";
    }
    return std::filesystem::current_path() / "user";
#else
    if (const char* xdg = std::getenv("XDG_DATA_HOME"); xdg && *xdg) {
        return std::filesystem::path(xdg) / "eden";
    }
    if (const char* home = std::getenv("HOME"); home && *home) {
        return std::filesystem::path(home) / ".local" / "share" / "eden";
    }
    return std::filesystem::current_path() / "user";
#endif
}

std::string PathToUtf8(const std::filesystem::path& path) {
    const auto u8 = path.u8string();
    return std::string(reinterpret_cast<const char*>(u8.data()), u8.size());
}

} // namespace

bool BootstrapPaths(const BootstrapOptions& options, std::string& error) {
    const auto exe_dir = ExecutableDir();
    std::error_code ec;

#ifdef ANDROID
    if (!exe_dir.empty()) {
        const auto sys_dir = exe_dir / "Sys";
        if (std::filesystem::is_directory(sys_dir, ec)) {
            File::SetSysDirectory(PathToUtf8(sys_dir));
        }
    }
#endif

    std::filesystem::path user_dir = options.explicit_user_dir;
    if (user_dir.empty()) {
        const auto cwd_user = std::filesystem::current_path(ec) / "user";
        const auto exe_user = exe_dir.empty() ? std::filesystem::path{} : (exe_dir / "user");
        std::filesystem::path data_root;
        if (!cwd_user.empty() && std::filesystem::is_directory(cwd_user, ec)) {
            data_root = cwd_user;
        } else if (!exe_user.empty() && std::filesystem::is_directory(exe_user, ec)) {
            data_root = exe_user;
        } else {
            data_root = DefaultEdenDataDir();
        }
        user_dir = data_root / "dolphin" / "profiles" / std::to_string(options.profile);
    }

    std::filesystem::create_directories(user_dir, ec);
    if (ec) {
        error = "Could not create Dolphin user directory " + PathToUtf8(user_dir) + ": " +
                ec.message();
        return false;
    }

    UICommon::SetUserDirectory(PathToUtf8(user_dir));
    return true;
}

void ApplySessionConfig(const BootstrapOptions& options) {
    Common::SetEnableAlert(false);
    Config::SetCurrent(Config::MAIN_USE_PANIC_HANDLERS, false);
    Config::SetCurrent(Config::MAIN_EMULATION_SPEED, 1.0f);

    if (options.headless) {
        Config::SetCurrent(Config::MAIN_GFX_BACKEND, std::string{"Null"});
        Config::SetCurrent(Config::MAIN_AUDIO_BACKEND, std::string{"No audio output"});
    } else if (options.fullscreen) {
        Config::SetCurrent(Config::MAIN_FULLSCREEN, true);
    }
}

} // namespace EglantineDolphin
