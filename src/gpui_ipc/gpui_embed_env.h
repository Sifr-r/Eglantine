// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <cstdint>
#include <optional>
#include <string>

namespace GpuiIpc {

struct Viewport {
    int x{0};
    int y{0};
    int width{1280};
    int height{720};
};

struct ParentConfig {
    std::uintptr_t parent_hwnd{0};
    Viewport viewport{};
};

[[nodiscard]] bool ParseViewport(const char* text, Viewport& out);

// Reads EGLANTINE_GPUI_PARENT_HWND and EGLANTINE_GPUI_VIEWPORT (falling back to the parent
// client rect on Windows). When non-null, `env_present` records whether the parent env var was
// set and `error` receives a diagnostic message if the handle is invalid or unavailable.
[[nodiscard]] std::optional<ParentConfig> ReadParentFromEnv(bool* env_present = nullptr,
                                                            std::string* error = nullptr);

} // namespace GpuiIpc
