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

namespace DesktopLibretro {

struct LaunchOptions {
    std::string_view core;
    std::filesystem::path game;
    std::filesystem::path data_root;
    int profile{};
    bool fullscreen{};
    float volume{1.0f};
    SDL_Scancode home_key{SDL_SCANCODE_F10};
    SDL_GamepadButton home_button{SDL_GAMEPAD_BUTTON_GUIDE};
};

class Session final : public GpuiHost::ISession {
public:
    [[nodiscard]] static std::unique_ptr<Session> Open(const LaunchOptions& options,
                                                       Gpui::Session& gpui, std::string& error);
    ~Session() override;

    [[nodiscard]] SDL_AppResult Iterate() override;
    [[nodiscard]] SDL_AppResult Event(const SDL_Event& event) override;
    void Finish(SDL_AppResult result) override;

private:
    struct State;

    explicit Session(std::unique_ptr<State> state);
    std::unique_ptr<State> state;
};

} // namespace DesktopLibretro
