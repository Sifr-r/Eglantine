// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <SDL3/SDL.h>

#include "gpui_ipc/gpui_embed_env.h"
#include "yuzu_cmd/gpui_session.h"
#include "yuzu_cmd/sdl_host_window.h"

namespace GpuiHost {

class ISession {
public:
    virtual ~ISession() = default;
    [[nodiscard]] virtual SDL_AppResult Iterate() = 0;
    [[nodiscard]] virtual SDL_AppResult Event(const SDL_Event& event) = 0;
    virtual void Finish(SDL_AppResult result) = 0;
};

using GamepadPtr = std::unique_ptr<SDL_Gamepad, decltype(&SDL_CloseGamepad)>;
using GamepadEntry = std::pair<SDL_JoystickID, GamepadPtr>;

struct ButtonBinding {
    SDL_Scancode key{SDL_SCANCODE_UNKNOWN};
    SDL_GamepadButton button{SDL_GAMEPAD_BUTTON_INVALID};
    std::uint32_t mask{0};
};

[[nodiscard]] std::uint32_t PollButtonMask(std::span<const ButtonBinding> bindings,
                                           const bool* keys,
                                           std::span<const GamepadEntry> gamepads,
                                           bool filter_home, SDL_Scancode home_key,
                                           SDL_GamepadButton home_button);

class FramePacer {
public:
    using Clock = std::chrono::steady_clock;

    void Configure(double fps);
    void Reset();
    [[nodiscard]] bool ShouldRunFrame(Clock::time_point now);
    [[nodiscard]] Clock::duration Period() const noexcept {
        return period_;
    }

private:
    Clock::duration period_{};
    Clock::time_point next_frame_{};
};

class Sdl2dPresenter {
public:
    static constexpr std::size_t MaxFrameDimension = 1024;

    Sdl2dPresenter() = default;
    ~Sdl2dPresenter() = default;

    Sdl2dPresenter(const Sdl2dPresenter&) = delete;
    Sdl2dPresenter& operator=(const Sdl2dPresenter&) = delete;

    [[nodiscard]] bool Init(SDL_Window* window, SDL_PixelFormat format, std::size_t width,
                            std::size_t height, bool use_logical_presentation, std::string& error);
    [[nodiscard]] bool RecreateTexture(std::size_t width, std::size_t height);
    [[nodiscard]] bool Present(std::span<const std::uint32_t> pixels, std::size_t width,
                               std::size_t height, bool hidden_or_minimized);
    [[nodiscard]] SDL_FRect ComputeDstRect() const;
    void UpdateMousePosition(float window_x, float window_y);
    void Reset();

    [[nodiscard]] SDL_Renderer* Renderer() const noexcept {
        return renderer_.get();
    }
    [[nodiscard]] float MouseRenderX() const noexcept {
        return mouse_render_x_;
    }
    [[nodiscard]] float MouseRenderY() const noexcept {
        return mouse_render_y_;
    }

private:
    using RendererPtr = std::unique_ptr<SDL_Renderer, decltype(&SDL_DestroyRenderer)>;
    using TexturePtr = std::unique_ptr<SDL_Texture, decltype(&SDL_DestroyTexture)>;

    RendererPtr renderer_{nullptr, SDL_DestroyRenderer};
    TexturePtr texture_{nullptr, SDL_DestroyTexture};
    SDL_PixelFormat format_{SDL_PIXELFORMAT_RGBA32};
    bool use_logical_presentation_{false};
    std::size_t texture_width_{0};
    std::size_t texture_height_{0};
    float mouse_render_x_{0.0f};
    float mouse_render_y_{0.0f};
};

class GpuiSessionBridge {
public:
    struct CommandHooks {
        std::function<bool(std::string& error)> on_pause;
        std::function<bool(std::string& error)> on_resume;
        std::function<bool(const GpuiIpc::Viewport& viewport, std::string& error)> on_set_viewport;
        std::function<void(const Gpui::Request& request, std::string& error)> on_extra;
    };

    GpuiSessionBridge() = default;

    void Configure(Gpui::Session* gpui, SDL_Scancode home_key, SDL_GamepadButton home_button);
    [[nodiscard]] Gpui::Session* Gpui() const noexcept {
        return gpui_;
    }
    [[nodiscard]] SDL_Scancode HomeKey() const noexcept {
        return home_key_;
    }
    [[nodiscard]] SDL_GamepadButton HomeButton() const noexcept {
        return home_button_;
    }

    void MarkRunning();
    void MarkStopped();
    void RequestStop();
    [[nodiscard]] bool IsStopping() const noexcept {
        return stopping_;
    }
    [[nodiscard]] bool IsPaused() const noexcept {
        return paused_;
    }

    void SetKeyHome(bool down) noexcept {
        key_home_ = down;
    }
    void UpdateHome(bool has_focus, bool gamepad_home_held);
    void ReportError(std::string_view message);
    [[nodiscard]] bool FatalErrorReported() const noexcept {
        return fatal_error_reported_;
    }
    void SetFatalErrorReported(bool reported = true) noexcept {
        fatal_error_reported_ = reported;
    }

    void PollCommands(const CommandHooks& hooks);

private:
    Gpui::Session* gpui_{nullptr};
    SDL_Scancode home_key_{SDL_SCANCODE_F10};
    SDL_GamepadButton home_button_{SDL_GAMEPAD_BUTTON_GUIDE};
    bool key_home_{false};
    bool home_announced_{false};
    bool paused_{false};
    bool stopping_{false};
    bool fatal_error_reported_{false};
};

class HostedSdlSession {
public:
    HostedSdlSession() = default;
    ~HostedSdlSession() = default;

    HostedSdlSession(const HostedSdlSession&) = delete;
    HostedSdlSession& operator=(const HostedSdlSession&) = delete;

    void ConfigureGpui(Gpui::Session* gpui, SDL_Scancode home_key, SDL_GamepadButton home_button,
                       bool manage_gamepads);
    void OpenConnectedGamepads(std::string_view log_label);
    void AddGamepad(SDL_JoystickID id, std::string_view log_label);
    void HandleCommonEvent(const SDL_Event& event, std::string_view log_label);
    void UpdateHome();
    void Reset();

    [[nodiscard]] bool IsGamepadHomeHeld() const;
    [[nodiscard]] SdlHostWindow& Window() noexcept {
        return window_;
    }
    [[nodiscard]] const SdlHostWindow& Window() const noexcept {
        return window_;
    }
    [[nodiscard]] GpuiSessionBridge& Bridge() noexcept {
        return bridge_;
    }
    [[nodiscard]] const GpuiSessionBridge& Bridge() const noexcept {
        return bridge_;
    }
    [[nodiscard]] FramePacer& Pacer() noexcept {
        return pacer_;
    }
    [[nodiscard]] const FramePacer& Pacer() const noexcept {
        return pacer_;
    }
    [[nodiscard]] std::span<const GamepadEntry> Gamepads() const noexcept {
        return gamepads_;
    }

private:
    SdlHostWindow window_;
    GpuiSessionBridge bridge_;
    FramePacer pacer_;
    std::vector<GamepadEntry> gamepads_;
    std::optional<SDL_JoystickID> home_pad_;
    bool manage_gamepads_{true};
};

[[nodiscard]] std::string FormatSdlError(std::string_view context);

} // namespace GpuiHost
