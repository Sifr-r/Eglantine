// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <filesystem>
#include <string>

namespace EglantineDolphin {

struct BootstrapOptions {
    int profile{0};
    std::filesystem::path explicit_user_dir;
    bool headless{false};
    bool fullscreen{false};
};

bool BootstrapPaths(const BootstrapOptions& options, std::string& error);
void ApplySessionConfig(const BootstrapOptions& options);

} // namespace EglantineDolphin
