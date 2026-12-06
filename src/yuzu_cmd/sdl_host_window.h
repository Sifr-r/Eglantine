// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <memory>
#include <optional>
#include <string>
#include <string_view>

#include <SDL3/SDL.h>

#include "yuzu_cmd/emu_window/embedded_window.h"

namespace GpuiHost {

// Owns an SDL_Window and optional GPUI parent attachment with unified visibility, focus, and resize.
class SdlHostWindow {
public:
    SdlHostWindow() = default;
    ~SdlHostWindow();

    SdlHostWindow(const SdlHostWindow&) = delete;
    SdlHostWindow& operator=(const SdlHostWindow&) = delete;

    [[nodiscard]] static bool HasEmbeddedParentEnv(bool& embedded, std::string& error);
    [[nodiscard]] bool Create(std::string_view title, int default_width, int default_height,
                              bool fullscreen, bool try_embed, std::string_view log_label,
                              std::string& error);
    // Wraps an externally owned SDL_Window* (e.g. OpenGL window from DesktopLibretro::Output)
    // and attaches it to the GPUI parent window if requested. Does not destroy `existing`.
    [[nodiscard]] bool AdoptAndAttach(SDL_Window* existing, bool try_embed,
                                      std::string& error);
    void Reset();

    [[nodiscard]] SDL_Window* Get() const noexcept {
        return window_;
    }
    [[nodiscard]] SDL_WindowID Id() const noexcept {
        return window_ ? SDL_GetWindowID(window_) : 0;
    }
    [[nodiscard]] bool IsEmbedded() const noexcept {
        return embedded_parent_.has_value();
    }
    [[nodiscard]] bool HasFocus() const;
    [[nodiscard]] bool IsHiddenOrMinimized() const;

    void Focus() const;
    [[nodiscard]] bool SetVisible(bool visible) const;
    [[nodiscard]] bool Resize(const GpuiEmbed::Viewport& viewport);
    void ToggleFullscreen() const;

private:
    SDL_Window* window_{nullptr};
    bool owns_window_{false};
    std::optional<GpuiEmbed::ParentConfig> embedded_parent_;
};

} // namespace GpuiHost
