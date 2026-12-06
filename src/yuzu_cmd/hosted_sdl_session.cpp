// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include "yuzu_cmd/hosted_sdl_session.h"

#include <algorithm>
#include <utility>

#include "common/logging.h"

namespace GpuiHost {

std::string FormatSdlError(std::string_view context) {
    return std::string{context} + ": " + SDL_GetError();
}

std::uint32_t PollButtonMask(std::span<const ButtonBinding> bindings, const bool* keys,
                             std::span<const GamepadEntry> gamepads, bool filter_home,
                             SDL_Scancode home_key, SDL_GamepadButton home_button) {
    std::uint32_t result = 0;
    for (const auto& binding : bindings) {
        if (keys != nullptr && binding.key != SDL_SCANCODE_UNKNOWN &&
            (!filter_home || binding.key != home_key) && keys[binding.key]) {
            result |= binding.mask;
        }
        if (binding.button != SDL_GAMEPAD_BUTTON_INVALID &&
            (!filter_home || binding.button != home_button) &&
            std::ranges::any_of(gamepads, [&binding](const auto& pad) {
                return SDL_GetGamepadButton(pad.second.get(), binding.button);
            })) {
            result |= binding.mask;
        }
    }
    return result;
}

void FramePacer::Configure(double fps) {
    period_ = std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>{1.0 / fps});
    next_frame_ = Clock::now();
}

void FramePacer::Reset() {
    next_frame_ = Clock::now();
}

bool FramePacer::ShouldRunFrame(Clock::time_point now) {
    if (now < next_frame_) {
        return false;
    }
    next_frame_ += period_;
    if (now > next_frame_ + period_ * 2) {
        next_frame_ = now + period_;
    }
    return true;
}

bool Sdl2dPresenter::Init(SDL_Window* window, SDL_PixelFormat format, std::size_t width,
                          std::size_t height, bool use_logical_presentation, std::string& error) {
    Reset();
    format_ = format;
    use_logical_presentation_ = use_logical_presentation;
    renderer_.reset(SDL_CreateRenderer(window, nullptr));
    if (!renderer_ || !RecreateTexture(width, height)) {
        error = FormatSdlError("Could not create the game renderer");
        return false;
    }
    return true;
}

bool Sdl2dPresenter::RecreateTexture(std::size_t width, std::size_t height) {
    if (width == 0 || height == 0 || width > MaxFrameDimension || height > MaxFrameDimension) {
        return SDL_SetError("The runtime returned an invalid frame size");
    }
    if (use_logical_presentation_ &&
        !SDL_SetRenderLogicalPresentation(renderer_.get(), static_cast<int>(width),
                                          static_cast<int>(height),
                                          SDL_LOGICAL_PRESENTATION_LETTERBOX)) {
        return false;
    }
    texture_.reset(SDL_CreateTexture(renderer_.get(), format_, SDL_TEXTUREACCESS_STREAMING,
                                     static_cast<int>(width), static_cast<int>(height)));
    if (!texture_ || !SDL_SetTextureScaleMode(texture_.get(), SDL_SCALEMODE_NEAREST)) {
        return false;
    }
    texture_width_ = width;
    texture_height_ = height;
    return true;
}

bool Sdl2dPresenter::Present(std::span<const std::uint32_t> pixels, std::size_t width,
                             std::size_t height, bool hidden_or_minimized) {
    if (!renderer_ || hidden_or_minimized) {
        return true;
    }
    if ((width != texture_width_ || height != texture_height_) && !RecreateTexture(width, height)) {
        return false;
    }
    if (pixels.size() < texture_width_ * texture_height_) {
        return SDL_SetError("The runtime returned an incomplete video frame");
    }
    if (!SDL_UpdateTexture(texture_.get(), nullptr, pixels.data(),
                           static_cast<int>(texture_width_ * sizeof(std::uint32_t))) ||
        !SDL_SetRenderDrawColor(renderer_.get(), 0, 0, 0, 255) ||
        !SDL_RenderClear(renderer_.get())) {
        return false;
    }
    if (use_logical_presentation_) {
        if (!SDL_RenderTexture(renderer_.get(), texture_.get(), nullptr, nullptr)) {
            return false;
        }
    } else {
        const SDL_FRect dst = ComputeDstRect();
        if (!SDL_RenderTexture(renderer_.get(), texture_.get(), nullptr, &dst)) {
            return false;
        }
    }
    return SDL_RenderPresent(renderer_.get());
}

SDL_FRect Sdl2dPresenter::ComputeDstRect() const {
    int out_w = 0;
    int out_h = 0;
    if (!renderer_ || !SDL_GetCurrentRenderOutputSize(renderer_.get(), &out_w, &out_h) ||
        out_w <= 0 || out_h <= 0 || texture_width_ == 0 || texture_height_ == 0) {
        return SDL_FRect{0.0f, 0.0f, 0.0f, 0.0f};
    }
    const float fw = static_cast<float>(out_w);
    const float fh = static_cast<float>(out_h);
    const float tw = static_cast<float>(texture_width_);
    const float th = static_cast<float>(texture_height_);
    const float scale = std::min(fw / tw, fh / th);
    const float dst_w = tw * scale;
    const float dst_h = th * scale;
    return SDL_FRect{
        .x = (fw - dst_w) * 0.5f,
        .y = (fh - dst_h) * 0.5f,
        .w = dst_w,
        .h = dst_h,
    };
}

void Sdl2dPresenter::UpdateMousePosition(float window_x, float window_y) {
    float rx = window_x;
    float ry = window_y;
    if (renderer_) {
        (void)SDL_RenderCoordinatesFromWindow(renderer_.get(), window_x, window_y, &rx, &ry);
    }
    mouse_render_x_ = rx;
    mouse_render_y_ = ry;
}

void Sdl2dPresenter::Reset() {
    texture_.reset();
    renderer_.reset();
    texture_width_ = 0;
    texture_height_ = 0;
}

void GpuiSessionBridge::Configure(Gpui::Session* gpui, SDL_Scancode home_key,
                                  SDL_GamepadButton home_button) {
    gpui_ = gpui;
    home_key_ = home_key;
    home_button_ = home_button;
}

void GpuiSessionBridge::MarkRunning() {
    if (gpui_) {
        gpui_->SetState(Gpui::SessionState::Running);
    }
}

void GpuiSessionBridge::MarkStopped() {
    if (gpui_) {
        gpui_->SetState(Gpui::SessionState::Stopped);
    }
}

void GpuiSessionBridge::RequestStop() {
    if (!std::exchange(stopping_, true) && gpui_) {
        gpui_->SetState(Gpui::SessionState::Stopping);
    }
}

void GpuiSessionBridge::UpdateHome(bool has_focus, bool gamepad_home_held) {
    if (!gpui_) {
        return;
    }
    const bool held = key_home_ || gamepad_home_held;
    if (held && !home_announced_ && !paused_ && !stopping_ && has_focus) {
        home_announced_ = true;
        gpui_->SendEvent("home_requested");
    } else if (!held && std::exchange(home_announced_, false)) {
        gpui_->SendEvent("home_released");
    }
}

void GpuiSessionBridge::ReportError(std::string_view message) {
    LOG_ERROR(Frontend, "{}", message);
    if (gpui_) {
        gpui_->Error(message);
    }
}

void GpuiSessionBridge::PollCommands(const CommandHooks& hooks) {
    if (!gpui_) {
        return;
    }
    std::vector<Gpui::Request> requests;
    if (!gpui_->Poll(requests)) {
        RequestStop();
        return;
    }
    for (const auto& request : requests) {
        std::string error;
        if (stopping_ && request.command != Gpui::Command::Stop) {
            error = "The game is stopping";
        } else {
            switch (request.command) {
            case Gpui::Command::Pause:
                if (!paused_) {
                    if (hooks.on_pause && !hooks.on_pause(error)) {
                        break;
                    }
                    paused_ = true;
                    key_home_ = false;
                    gpui_->SetState(Gpui::SessionState::Paused);
                }
                break;
            case Gpui::Command::Resume:
                if (paused_) {
                    if (hooks.on_resume && !hooks.on_resume(error)) {
                        break;
                    }
                    paused_ = false;
                    gpui_->SetState(Gpui::SessionState::Running);
                }
                break;
            case Gpui::Command::Stop:
                RequestStop();
                break;
            case Gpui::Command::SetViewport:
                if (hooks.on_set_viewport) {
                    const GpuiIpc::Viewport viewport{
                        .x = request.viewport_x,
                        .y = request.viewport_y,
                        .width = request.viewport_width,
                        .height = request.viewport_height,
                    };
                    (void)hooks.on_set_viewport(viewport, error);
                }
                break;
            default:
                if (hooks.on_extra) {
                    hooks.on_extra(request, error);
                }
                break;
            }
        }
        gpui_->Reply(request.id, error);
    }
}

void HostedSdlSession::ConfigureGpui(Gpui::Session* gpui, SDL_Scancode home_key,
                                     SDL_GamepadButton home_button, bool manage_gamepads) {
    manage_gamepads_ = manage_gamepads;
    bridge_.Configure(gpui, home_key, home_button);
}

void HostedSdlSession::OpenConnectedGamepads(std::string_view log_label) {
    if (!manage_gamepads_) {
        return;
    }
    int count{};
    using GamepadIds = std::unique_ptr<SDL_JoystickID, decltype(&SDL_free)>;
    const GamepadIds ids{SDL_GetGamepads(&count), SDL_free};
    if (ids) {
        for (int index = 0; index < count; ++index) {
            AddGamepad(ids.get()[index], log_label);
        }
    }
}

void HostedSdlSession::AddGamepad(SDL_JoystickID id, std::string_view log_label) {
    if (std::ranges::any_of(gamepads_, [id](const auto& pad) { return pad.first == id; })) {
        return;
    }
    if (GamepadPtr pad{SDL_OpenGamepad(id), SDL_CloseGamepad}; pad) {
        gamepads_.emplace_back(id, std::move(pad));
    } else {
        LOG_WARNING(Frontend, "Could not open {} gamepad {}: {}", log_label, id, SDL_GetError());
    }
}

void HostedSdlSession::HandleCommonEvent(const SDL_Event& event, std::string_view log_label) {
    const SDL_WindowID window_id = window_.Id();
    switch (event.type) {
    case SDL_EVENT_QUIT:
        bridge_.RequestStop();
        break;
    case SDL_EVENT_WINDOW_CLOSE_REQUESTED:
        if (event.window.windowID == window_id) {
            bridge_.RequestStop();
        }
        break;
    case SDL_EVENT_WINDOW_FOCUS_LOST:
        if (event.window.windowID == window_id) {
            bridge_.SetKeyHome(false);
        }
        break;
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
        if (event.button.windowID == window_id) {
            window_.Focus();
        }
        break;
    case SDL_EVENT_KEY_DOWN:
    case SDL_EVENT_KEY_UP:
        if (event.key.windowID == window_id && !event.key.repeat) {
            if (bridge_.Gpui() && event.key.scancode == bridge_.HomeKey()) {
                bridge_.SetKeyHome(event.key.down);
            } else if (!bridge_.Gpui() && event.key.scancode == SDL_SCANCODE_ESCAPE &&
                       event.key.down) {
                bridge_.RequestStop();
            }
        }
        break;
    case SDL_EVENT_GAMEPAD_ADDED:
        if (manage_gamepads_) {
            AddGamepad(event.gdevice.which, log_label);
        }
        break;
    case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
        if (!manage_gamepads_ && event.gbutton.button == bridge_.HomeButton() && !home_pad_) {
            home_pad_ = event.gbutton.which;
        }
        break;
    case SDL_EVENT_GAMEPAD_BUTTON_UP:
        if (!manage_gamepads_ && event.gbutton.button == bridge_.HomeButton() &&
            home_pad_ == event.gbutton.which) {
            home_pad_.reset();
        }
        break;
    case SDL_EVENT_GAMEPAD_REMOVED:
        if (manage_gamepads_) {
            std::erase_if(gamepads_,
                          [&event](const auto& pad) { return pad.first == event.gdevice.which; });
        } else if (home_pad_ == event.gdevice.which) {
            home_pad_.reset();
        }
        break;
    default:
        break;
    }
}

bool HostedSdlSession::IsGamepadHomeHeld() const {
    if (!manage_gamepads_) {
        return home_pad_.has_value();
    }
    const auto home_btn = bridge_.HomeButton();
    return std::ranges::any_of(gamepads_, [home_btn](const auto& pad) {
        return SDL_GetGamepadButton(pad.second.get(), home_btn);
    });
}

void HostedSdlSession::UpdateHome() {
    bridge_.UpdateHome(window_.HasFocus(), IsGamepadHomeHeld());
}

void HostedSdlSession::Reset() {
    gamepads_.clear();
    home_pad_.reset();
    window_.Reset();
}

} // namespace GpuiHost
