// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include "yuzu_cmd/sdl_host_window.h"

#include <algorithm>
#include <fmt/format.h>

#include "common/logging.h"

namespace GpuiHost {

SdlHostWindow::~SdlHostWindow() {
    Reset();
}

bool SdlHostWindow::HasEmbeddedParentEnv(bool& embedded, std::string& error) {
    bool env_present = false;
    const auto parent = GpuiIpc::ReadParentFromEnv(&env_present, &error);
    if (env_present && !parent) {
        if (error.empty()) {
            error = "The GPUI window for embedded gameplay is unavailable";
        }
        embedded = false;
        return false;
    }
    embedded = parent.has_value();
    return true;
}

void SdlHostWindow::Reset() {
    if (embedded_parent_ && window_) {
        GpuiEmbed::Detach(window_);
    }
    embedded_parent_.reset();
    if (owns_window_ && window_) {
        SDL_DestroyWindow(window_);
    }
    window_ = nullptr;
    owns_window_ = false;
}

bool SdlHostWindow::Create(std::string_view title, int default_width, int default_height,
                           bool fullscreen, bool try_embed, std::string_view log_label,
                           std::string& error) {
    Reset();
    if (try_embed) {
        embedded_parent_ = GpuiEmbed::ReadParentFromEnv();
    }

    const int width =
        embedded_parent_ ? std::max(1, embedded_parent_->viewport.width) : default_width;
    const int height =
        embedded_parent_ ? std::max(1, embedded_parent_->viewport.height) : default_height;
    const std::string title_str{title};
    window_ = SDL_CreateWindow(title_str.c_str(), width, height,
                               GpuiEmbed::CreateFlags(embedded_parent_.has_value()));
    if (!window_) {
        error = fmt::format("Could not create the {} game window: {}", log_label, SDL_GetError());
        return false;
    }
    owns_window_ = true;
    if (embedded_parent_) {
        if (!GpuiEmbed::Attach(window_, *embedded_parent_)) {
            LOG_WARNING(Frontend,
                        "Failed to attach {} embedded window; falling back to standalone window",
                        log_label);
            embedded_parent_.reset();
            SDL_ShowWindow(window_);
        }
    }
    if (!embedded_parent_ && fullscreen && !SDL_SetWindowFullscreen(window_, true)) {
        error = fmt::format("Could not enter fullscreen for {} gameplay: {}", log_label,
                            SDL_GetError());
        return false;
    }
    return true;
}

bool SdlHostWindow::AdoptAndAttach(SDL_Window* existing, bool try_embed, std::string& error) {
    Reset();
    if (!existing) {
        error = "Missing SDL window";
        return false;
    }
    window_ = existing;
    owns_window_ = false;
    if (try_embed) {
        bool env_present = false;
        embedded_parent_ = GpuiIpc::ReadParentFromEnv(&env_present, &error);
        if (env_present && !embedded_parent_) {
            if (error.empty()) {
                error = "The GPUI window for embedded gameplay is unavailable";
            }
            window_ = nullptr;
            return false;
        }
        if (embedded_parent_ && !GpuiEmbed::Attach(window_, *embedded_parent_)) {
            error = "Could not attach the Libretro viewport to the GPUI window";
            embedded_parent_.reset();
            window_ = nullptr;
            return false;
        }
    }
    return true;
}

bool SdlHostWindow::HasFocus() const {
    if (!window_) {
        return false;
    }
    if (embedded_parent_) {
        return GpuiEmbed::HasFocus(window_);
    }
    return (SDL_GetWindowFlags(window_) & SDL_WINDOW_INPUT_FOCUS) != 0;
}

bool SdlHostWindow::IsHiddenOrMinimized() const {
    return window_ != nullptr &&
           (SDL_GetWindowFlags(window_) & (SDL_WINDOW_MINIMIZED | SDL_WINDOW_HIDDEN)) != 0;
}

void SdlHostWindow::Focus() const {
    if (window_ && embedded_parent_) {
        GpuiEmbed::Focus(window_);
    }
}

bool SdlHostWindow::SetVisible(bool visible) const {
    if (!window_) {
        return false;
    }
    if (embedded_parent_) {
        return GpuiEmbed::SetVisible(window_, visible);
    }
    if (visible) {
        return SDL_ShowWindow(window_) && SDL_RaiseWindow(window_);
    }
    return SDL_HideWindow(window_);
}

bool SdlHostWindow::Resize(const GpuiEmbed::Viewport& viewport) {
    if (!window_ || !embedded_parent_) {
        return false;
    }
    if (!GpuiEmbed::Resize(window_, viewport)) {
        return false;
    }
    embedded_parent_->viewport = viewport;
    return true;
}

void SdlHostWindow::ToggleFullscreen() const {
    if (window_ && !embedded_parent_) {
        const bool is_fullscreen =
            (SDL_GetWindowFlags(window_) & SDL_WINDOW_FULLSCREEN) != 0;
        (void)SDL_SetWindowFullscreen(window_, !is_fullscreen);
    }
}

} // namespace GpuiHost
