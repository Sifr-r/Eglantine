// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <filesystem>
#include <memory>
#include <string>
#include <string_view>

#include <SDL3/SDL.h>

#include "yuzu_cmd/hosted_sdl_session.h"

namespace Gpui {
class Session;
}

namespace DesktopHandheld {

enum class SystemKind {
    Ds,
    Nintendo3Ds,
};

struct LaunchOptions {
    std::filesystem::path game_path;
    std::filesystem::path save_root;
    std::string_view extension;
    bool fullscreen{};
    Gpui::Session* gpui{};
    SDL_Scancode home_key{SDL_SCANCODE_F10};
    SDL_GamepadButton home_button{SDL_GAMEPAD_BUTTON_GUIDE};
};

// Returns true for lowercase extensions handled by the native C++ DS/3DS session
// ("nds", "3dsx", "3ds", "cci", "cxi", "app").
[[nodiscard]] bool IsHandheldExtension(std::string_view extension);

// Determines whether a lowercase extension targets Nintendo DS or Nintendo 3DS.
[[nodiscard]] bool ClassifyHandheldExtension(std::string_view extension, SystemKind& out);

class Session final : public GpuiHost::ISession {
public:
    [[nodiscard]] static std::unique_ptr<Session> Open(const LaunchOptions& options,
                                                       std::string& error);
    ~Session() override;

    [[nodiscard]] SDL_AppResult Iterate() override;
    [[nodiscard]] SDL_AppResult Event(const SDL_Event& event) override;
    void Finish(SDL_AppResult result) override;

private:
    struct State;

    explicit Session(std::unique_ptr<State> state);
    std::unique_ptr<State> state;
};

} // namespace DesktopHandheld
