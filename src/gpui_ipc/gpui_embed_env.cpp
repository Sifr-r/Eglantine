// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include "gpui_ipc/gpui_embed_env.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace GpuiIpc {

bool ParseViewport(const char* text, Viewport& out) {
    if (!text || *text == '\0') {
        return false;
    }
    int x = 0;
    int y = 0;
    int w = 0;
    int h = 0;
    char trailing = '\0';
    if (std::sscanf(text, "%d,%d,%d,%d%c", &x, &y, &w, &h, &trailing) != 4) {
        return false;
    }
    if (w <= 0 || h <= 0 || w > 16384 || h > 16384 || x < -16384 || x > 16384 || y < -16384 ||
        y > 16384) {
        return false;
    }
    out = Viewport{.x = x, .y = y, .width = w, .height = h};
    return true;
}

std::optional<ParentConfig> ReadParentFromEnv(bool* env_present, std::string* error) {
    if (env_present) {
        *env_present = false;
    }
#ifdef _WIN32
    const char* raw_hwnd = std::getenv("EGLANTINE_GPUI_PARENT_HWND");
    if (!raw_hwnd || *raw_hwnd == '\0') {
        return std::nullopt;
    }
    if (env_present) {
        *env_present = true;
    }
    char* end = nullptr;
    const unsigned long long parsed = std::strtoull(raw_hwnd, &end, 10);
    if (end == raw_hwnd || *end != '\0' || parsed == 0) {
        if (error) {
            *error = "The GPUI window handle for embedded gameplay is invalid";
        }
        return std::nullopt;
    }
    const HWND parent = reinterpret_cast<HWND>(static_cast<std::uintptr_t>(parsed));
    if (!IsWindow(parent)) {
        if (error) {
            *error = "The GPUI window for embedded gameplay is unavailable";
        }
        return std::nullopt;
    }
    ParentConfig config{
        .parent_hwnd = static_cast<std::uintptr_t>(parsed),
        .viewport = {},
    };
    if (!ParseViewport(std::getenv("EGLANTINE_GPUI_VIEWPORT"), config.viewport)) {
        RECT rect{};
        if (GetClientRect(parent, &rect)) {
            config.viewport.x = 0;
            config.viewport.y = 0;
            config.viewport.width = std::max<int>(1, rect.right - rect.left);
            config.viewport.height = std::max<int>(1, rect.bottom - rect.top);
        }
    }
    return config;
#else
    (void)error;
    return std::nullopt;
#endif
}

} // namespace GpuiIpc
