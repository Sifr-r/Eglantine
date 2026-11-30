// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include "yuzu_cmd/libretro_session.h"

#include <chrono>
#include <cstdlib>
#include <optional>
#include <utility>
#include <vector>

#include "common/fs/fs_util.h"
#include "common/logging.h"
#include "emulation/libretro/core.h"
#include "yuzu_cmd/emu_window/embedded_window.h"
#include "yuzu_cmd/gpui_session.h"
#include "yuzu_cmd/libretro_output.h"

namespace DesktopLibretro {
namespace {

using Clock = std::chrono::steady_clock;
using enum Gpui::SessionState;

#ifdef _WIN32
constexpr std::string_view CoreSuffix = "_libretro.dll";
#elif defined(__APPLE__)
constexpr std::string_view CoreSuffix = "_libretro.dylib";
#else
constexpr std::string_view CoreSuffix = "_libretro.so";
#endif

std::filesystem::path FindCoreLibrary(std::string_view core, std::string& error) {
    if (core != "cemu") {
        error = "Unknown Libretro core. Expected cemu.";
        return {};
    }
    const char* base = SDL_GetBasePath();
    if (!base) {
        error = "Could not locate the gameplay host: ";
        error += SDL_GetError();
        return {};
    }
    const auto name = std::string{core}.append(CoreSuffix);
    const auto path = std::filesystem::path{Common::FS::ToU8String(base)} / "cores" / name;
    std::error_code ec;
    if (!std::filesystem::is_regular_file(path, ec)) {
        error = "Could not find the Libretro core at " + Common::FS::PathToUTF8String(path);
        if (ec && ec != std::errc::no_such_file_or_directory) {
            error += ": " + ec.message();
        }
        return {};
    }
    return path;
}

bool CreateDirectory(const std::filesystem::path& directory, std::string& error) {
    std::error_code ec;
    std::filesystem::create_directories(directory, ec);
    if (ec) {
        error = "Could not create " + Common::FS::PathToUTF8String(directory) + ": " + ec.message();
        return false;
    }
    return true;
}

} // namespace

struct Session::State {
    explicit State(Gpui::Session& gpui_, const LaunchOptions& options)
        : gpui{gpui_}, home_key{options.home_key}, home_button{options.home_button} {}
    ~State();

    bool UpdateAvInfo(std::string& error);
    void HandleRequests();
    void UpdateHome();
    void ReportFailure(std::string_view error);
    void RequestStop();
    void Release();

    Gpui::Session& gpui;
    SDL_Scancode home_key;
    SDL_GamepadButton home_button;
    std::optional<GpuiEmbed::ParentConfig> parent;
    std::unique_ptr<Output> output;
    std::unique_ptr<Core> core;
    retro_system_av_info av{};
    Clock::duration period{};
    Clock::time_point next_frame{};
    std::optional<SDL_JoystickID> home_pad;
    bool home_key_held{};
    bool home_announced{};
    bool attached{};
    bool failure_reported{};
};

Session::State::~State() {
    Release();
}

void Session::State::Release() {
    core.reset();
    if (attached) {
        GpuiEmbed::Detach(output->Window());
        attached = false;
    }
    output.reset();
}

bool Session::State::UpdateAvInfo(std::string& error) {
    const auto current = core->AvInfo();
    const auto& geometry = current.geometry;
    if (current.timing.fps < 1.0 || current.timing.fps > 240.0) {
        error = "The Libretro core reported an unsupported frame rate";
        return false;
    }
    if (geometry.max_width != av.geometry.max_width ||
        geometry.max_height != av.geometry.max_height ||
        geometry.aspect_ratio != av.geometry.aspect_ratio ||
        geometry.base_width != av.geometry.base_width || geometry.base_height != av.geometry.base_height) {
        const float aspect = geometry.aspect_ratio == 0.0f
                                 ? static_cast<float>(geometry.base_width) /
                                       static_cast<float>(geometry.base_height)
                                 : geometry.aspect_ratio;
        if (!output->SetGeometry(geometry.max_width, geometry.max_height, aspect, error)) {
            return false;
        }
    }
    if ((av.timing.fps == 0.0 || current.timing.sample_rate != av.timing.sample_rate) &&
        !output->StartAudio(current.timing.sample_rate, error)) {
        return false;
    }
    if (current.timing.fps != av.timing.fps) {
        period = std::chrono::duration_cast<Clock::duration>(
            std::chrono::duration<double>{1.0 / current.timing.fps});
        next_frame = Clock::now();
    }
    av = current;
    return true;
}

void Session::State::HandleRequests() {
    std::vector<Gpui::Request> requests;
    if (!gpui.Poll(requests)) {
        RequestStop();
        return;
    }
    auto* window = output->Window();
    for (const auto& request : requests) {
        using enum Gpui::Command;
        std::string error;
        if (gpui.GetState() == Stopping && request.command != Stop) {
            error = "The game is stopping";
        } else {
            switch (request.command) {
            case Pause:
                if (gpui.GetState() == Running) {
                    const bool hidden = attached ? GpuiEmbed::SetVisible(window, false)
                                                 : SDL_HideWindow(window);
                    if (!hidden) {
                        error = "Could not hide the paused game window";
                        break;
                    }
                    output->SetPaused(true);
                    gpui.SetState(Paused);
                    home_key_held = false;
                    UpdateHome();
                }
                break;
            case Resume:
                if (gpui.GetState() == Paused) {
                    const bool shown = attached ? GpuiEmbed::SetVisible(window, true)
                                                : SDL_ShowWindow(window) && SDL_RaiseWindow(window);
                    if (!shown) {
                        error = "Could not restore the game window";
                        break;
                    }
                    output->SetPaused(false);
                    next_frame = Clock::now();
                    gpui.SetState(Running);
                }
                break;
            case Stop:
                RequestStop();
                break;
            case SetViewport:
                if (attached && !GpuiEmbed::Resize(window, {.x = request.viewport_x,
                                                          .y = request.viewport_y,
                                                          .width = request.viewport_width,
                                                          .height = request.viewport_height})) {
                    error = "Could not resize the Libretro game viewport";
                }
                break;
            case Reset:
                core->Reset();
                break;
            default:
                error = "This command is not supported in a Libretro session";
                break;
            }
        }
        gpui.Reply(request.id, error);
    }
}

void Session::State::UpdateHome() {
    const bool held = home_key_held || home_pad.has_value();
    if (held && !home_announced && gpui.GetState() == Running &&
        GpuiEmbed::HasFocus(output->Window())) {
        home_announced = true;
        gpui.SendEvent("home_requested");
    } else if (!held && std::exchange(home_announced, false)) {
        gpui.SendEvent("home_released");
    }
}

void Session::State::ReportFailure(std::string_view error) {
    if (!std::exchange(failure_reported, true)) {
        LOG_ERROR(Frontend, "{}", error);
        gpui.Error(error);
    }
}

void Session::State::RequestStop() {
    if (gpui.GetState() != Stopped) {
        gpui.SetState(Stopping);
    }
}

Session::Session(std::unique_ptr<State> state_) : state{std::move(state_)} {}
Session::~Session() = default;

std::unique_ptr<Session> Session::Open(const LaunchOptions& options, Gpui::Session& gpui,
                                       std::string& error) {
    const auto library = FindCoreLibrary(options.core, error);
    if (library.empty()) {
        return nullptr;
    }
    const auto root = options.data_root / "libretro" / options.core;
    const auto system = root / "system";
    const auto saves = root / "saves" / std::to_string(options.profile);
    if (!CreateDirectory(system, error) || !CreateDirectory(saves, error)) {
        return nullptr;
    }

    auto state = std::make_unique<State>(gpui, options);
    state->parent = GpuiEmbed::ReadParentFromEnv();
#ifdef _WIN32
    const char* parent_handle = std::getenv("EGLANTINE_GPUI_PARENT_HWND");
    if (parent_handle && *parent_handle && !state->parent) {
        error = "The GPUI window for embedded gameplay is unavailable";
        return nullptr;
    }
#endif
    state->output = Output::Open(options.fullscreen, state->parent.has_value(), options.volume, error);
    if (!state->output) {
        return nullptr;
    }
    if (state->parent) {
        if (!GpuiEmbed::Attach(state->output->Window(), *state->parent)) {
            error = "Could not attach the Libretro viewport to the GPUI window";
            return nullptr;
        }
        state->attached = true;
    }
    state->core = Core::Open(library, options.game, system, saves, *state->output, error);
    if (!state->core || !state->UpdateAvInfo(error)) {
        return nullptr;
    }
    if (const auto output_error = state->output->Error(); !output_error.empty()) {
        error = output_error;
        return nullptr;
    }
    gpui.SetState(Running);
    return std::unique_ptr<Session>{new Session(std::move(state))};
}

SDL_AppResult Session::Iterate() {
    state->HandleRequests();
    if (state->gpui.GetState() == Stopping) {
        return SDL_APP_SUCCESS;
    }
    if (const auto error = state->output->Error(); !error.empty()) {
        state->ReportFailure(error);
        return SDL_APP_FAILURE;
    }
    const auto now = Clock::now();
    if (state->gpui.GetState() == Paused || now < state->next_frame) {
        return SDL_APP_CONTINUE;
    }
    state->next_frame += state->period;
    if (now > state->next_frame + state->period * 2) {
        state->next_frame = now + state->period;
    }
    const bool running = state->core->RunFrame();
    if (const auto error = state->output->Error(); !error.empty()) {
        state->ReportFailure(error);
        return SDL_APP_FAILURE;
    }
    if (!running) {
        state->RequestStop();
        return SDL_APP_SUCCESS;
    }
    std::string error;
    if (!state->UpdateAvInfo(error)) {
        state->ReportFailure(error);
        return SDL_APP_FAILURE;
    }
    return SDL_APP_CONTINUE;
}

SDL_AppResult Session::Event(const SDL_Event& event) {
    const auto window_id = SDL_GetWindowID(state->output->Window());
    switch (event.type) {
    case SDL_EVENT_QUIT:
        state->RequestStop();
        break;
    case SDL_EVENT_WINDOW_CLOSE_REQUESTED:
        if (event.window.windowID == window_id) {
            state->RequestStop();
        }
        break;
    case SDL_EVENT_WINDOW_FOCUS_LOST:
        if (event.window.windowID == window_id) {
            state->home_key_held = false;
        }
        break;
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
        if (event.button.windowID == window_id && state->attached) {
            GpuiEmbed::Focus(state->output->Window());
        }
        break;
    case SDL_EVENT_KEY_DOWN:
    case SDL_EVENT_KEY_UP:
        if (event.key.windowID == window_id && event.key.scancode == state->home_key &&
            !event.key.repeat) {
            state->home_key_held = event.key.down;
        }
        break;
    case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
        if (event.gbutton.button == state->home_button && !state->home_pad) {
            state->home_pad = event.gbutton.which;
        }
        break;
    case SDL_EVENT_GAMEPAD_BUTTON_UP:
        if (event.gbutton.button == state->home_button && state->home_pad == event.gbutton.which) {
            state->home_pad.reset();
        }
        break;
    case SDL_EVENT_GAMEPAD_REMOVED:
        if (state->home_pad == event.gdevice.which) {
            state->home_pad.reset();
        }
        break;
    default:
        break;
    }
    if (state->gpui.GetState() == Stopping) {
        return SDL_APP_SUCCESS;
    }
    state->UpdateHome();
    state->output->Event(event);
    return SDL_APP_CONTINUE;
}

void Session::Finish(SDL_AppResult result) {
    state->RequestStop();
    if (result == SDL_APP_FAILURE) {
        state->ReportFailure("The Libretro gameplay host failed");
    }
    state->Release();
    state->gpui.SetState(Stopped);
}

} // namespace DesktopLibretro
