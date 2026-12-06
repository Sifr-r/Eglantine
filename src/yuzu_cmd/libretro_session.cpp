// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include "yuzu_cmd/libretro_session.h"

#include <chrono>
#include <utility>
#include <vector>

#include "common/fs/fs_util.h"
#include "common/logging.h"
#include "emulation/libretro/core.h"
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
    explicit State(Gpui::Session& gpui_, const LaunchOptions& options) {
        host.ConfigureGpui(&gpui_, options.home_key, options.home_button, false);
    }
    ~State();

    bool UpdateAvInfo(std::string& error);
    void HandleRequests();
    void ReportFailure(std::string_view error);
    void Release();

    GpuiHost::HostedSdlSession host;
    std::unique_ptr<Output> output;
    std::unique_ptr<Core> core;
    retro_system_av_info av{};
};

Session::State::~State() {
    Release();
}

void Session::State::Release() {
    core.reset();
    host.Reset();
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
        host.Pacer().Configure(current.timing.fps);
    }
    av = current;
    return true;
}

void Session::State::HandleRequests() {
    host.Bridge().PollCommands({
        .on_pause =
            [this](std::string& error) {
                if (!host.Window().SetVisible(false)) {
                    error = "Could not hide the paused game window";
                    return false;
                }
                output->SetPaused(true);
                host.UpdateHome();
                return true;
            },
        .on_resume =
            [this](std::string& error) {
                if (!host.Window().SetVisible(true)) {
                    error = "Could not restore the game window";
                    return false;
                }
                output->SetPaused(false);
                host.Pacer().Reset();
                return true;
            },
        .on_set_viewport =
            [this](const GpuiIpc::Viewport& viewport, std::string& error) {
                if (host.Window().IsEmbedded() && !host.Window().Resize(viewport)) {
                    error = "Could not resize the Libretro game viewport";
                    return false;
                }
                return true;
            },
        .on_extra =
            [this](const Gpui::Request& request, std::string& error) {
                if (request.command == Gpui::Command::Reset) {
                    core->Reset();
                } else {
                    error = "This command is not supported in a Libretro session";
                }
            },
    });
}

void Session::State::ReportFailure(std::string_view error) {
    if (!host.Bridge().FatalErrorReported()) {
        host.Bridge().SetFatalErrorReported(true);
        host.Bridge().ReportError(error);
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
    bool embedded = false;
    if (!GpuiHost::SdlHostWindow::HasEmbeddedParentEnv(embedded, error)) {
        return nullptr;
    }
    state->output = Output::Open(options.fullscreen, embedded, options.volume, error);
    if (!state->output) {
        return nullptr;
    }
    if (!state->host.Window().AdoptAndAttach(state->output->Window(), embedded, error)) {
        return nullptr;
    }
    state->core = Core::Open(library, options.game, system, saves, *state->output, error);
    if (!state->core || !state->UpdateAvInfo(error)) {
        return nullptr;
    }
    if (const auto output_error = state->output->Error(); !output_error.empty()) {
        error = output_error;
        return nullptr;
    }
    state->host.Bridge().MarkRunning();
    return std::unique_ptr<Session>{new Session(std::move(state))};
}

SDL_AppResult Session::Iterate() {
    state->HandleRequests();
    if (state->host.Bridge().IsStopping()) {
        return SDL_APP_SUCCESS;
    }
    if (const auto error = state->output->Error(); !error.empty()) {
        state->ReportFailure(error);
        return SDL_APP_FAILURE;
    }
    const auto now = Clock::now();
    if (state->host.Bridge().IsPaused() || !state->host.Pacer().ShouldRunFrame(now)) {
        return SDL_APP_CONTINUE;
    }
    const bool running = state->core->RunFrame();
    if (const auto error = state->output->Error(); !error.empty()) {
        state->ReportFailure(error);
        return SDL_APP_FAILURE;
    }
    if (!running) {
        state->host.Bridge().RequestStop();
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
    state->host.HandleCommonEvent(event, "libretro");
    if (state->host.Bridge().IsStopping()) {
        return SDL_APP_SUCCESS;
    }
    state->host.UpdateHome();
    state->output->Event(event);
    return SDL_APP_CONTINUE;
}

void Session::Finish(SDL_AppResult result) {
    state->host.Bridge().RequestStop();
    if (result == SDL_APP_FAILURE) {
        state->ReportFailure("The Libretro gameplay host failed");
    }
    state->Release();
    state->host.Bridge().MarkStopped();
}

} // namespace DesktopLibretro
