// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

#include "Common/CommonFuncs.h"
#include "Common/ScopeGuard.h"
#include "Common/StringUtil.h"
#include "Core/Boot/Boot.h"
#include "Core/BootManager.h"
#include "Core/Config/MainSettings.h"
#include "Core/Core.h"
#include "Core/HW/ProcessorInterface.h"
#include "Core/Host.h"
#include "Core/State.h"
#include "Core/System.h"
#include "UICommon/UICommon.h"

#include "config_bootstrap.h"
#include "gpui_protocol.h"
#include "platform_window.h"

namespace {

std::atomic<bool> g_running{false};
std::unique_ptr<EglantineDolphin::PlatformWindow> g_window;

void SignalHandler(int) {
    g_running.store(false);
}

struct CliArgs {
    bool gpui_session{};
    bool fullscreen{};
    bool headless{};
    bool show_help{};
    int profile{0};
    std::string game_path;
    std::string user_dir;
    std::string parse_error;
};

CliArgs ParseArgs(int argc, char* argv[]) {
    CliArgs out;
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg{argv[i]};
        auto need_value = [&](const char* flag) -> const char* {
            if (i + 1 >= argc) {
                out.parse_error = std::string{"Missing value for "} + flag;
                return nullptr;
            }
            return argv[++i];
        };

        if (arg == "--gpui-session") {
            out.gpui_session = true;
        } else if (arg == "-f" || arg == "--fullscreen") {
            out.fullscreen = true;
        } else if (arg == "--null-render" || arg == "--headless") {
            out.headless = true;
        } else if (arg == "-h" || arg == "--help") {
            out.show_help = true;
        } else if (arg == "-g" || arg == "--game") {
            if (const char* v = need_value("-g")) {
                out.game_path = v;
            } else {
                return out;
            }
        } else if (arg == "-u" || arg == "--user") {
            if (const char* v = need_value("-u")) {
                out.profile = std::atoi(v);
            } else {
                return out;
            }
        } else if (arg == "-c" || arg == "--config") {
            if (!need_value("-c")) {
                return out;
            }
        } else if (arg == "--user-dir") {
            if (const char* v = need_value("--user-dir")) {
                out.user_dir = v;
            } else {
                return out;
            }
        } else if (!arg.empty() && arg[0] != '-' && out.game_path.empty()) {
            out.game_path = std::string{arg};
        }
    }
    return out;
}

int FailStartup(EglantineDolphin::GpuiSession* gpui, std::string_view message) {
    if (gpui) {
        gpui->Error(message);
        gpui->SetState(EglantineDolphin::SessionState::Stopping);
        gpui->SetState(EglantineDolphin::SessionState::Stopped);
    } else {
        std::fprintf(stderr, "eden-dolphin: %.*s\n", static_cast<int>(message.size()),
                     message.data());
    }
    return 1;
}

} // namespace

// Dolphin Host_* callbacks required by Core and UICommon.
std::vector<std::string> Host_GetPreferredLocales() {
    return {};
}

void Host_PPCSymbolsChanged() {}
void Host_PPCBreakpointsChanged() {}
bool Host_UIBlocksControllerState() {
    return false;
}

void Host_Message(const HostMessageID id) {
    if (id == HostMessageID::WMUserStop) {
        g_running.store(false);
    }
}

void Host_UpdateTitle(const std::string& title) {
    if (g_window) {
        g_window->SetTitle(title);
    }
}

void Host_UpdateDisasmDialog() {}
void Host_JitCacheInvalidation() {}
void Host_JitProfileDataWiped() {}
void Host_RequestRenderWindowSize(int, int) {}

bool Host_RendererHasFocus() {
    return g_window ? g_window->IsFocused() : false;
}

bool Host_RendererHasFullFocus() {
    return Host_RendererHasFocus();
}

bool Host_RendererIsFullscreen() {
    return g_window ? g_window->IsFullscreen() : false;
}

bool Host_TASInputHasFocus() {
    return false;
}

void Host_YieldToUI() {}
void Host_TitleChanged() {}
void Host_UpdateDiscordClientID(const std::string&) {}

bool Host_UpdateDiscordPresenceRaw(const std::string&, const std::string&, const std::string&,
                                   const std::string&, const std::string&, const std::string&,
                                   const int64_t, const int64_t, const int, const int) {
    return false;
}

std::unique_ptr<GBAHostInterface> Host_CreateGBAHost(std::weak_ptr<HW::GBA::Core>) {
    return nullptr;
}

static int RunDolphinHost(int argc, char* argv[]) {
    const CliArgs args = ParseArgs(argc, argv);

    if (args.show_help && !args.gpui_session) {
        std::printf("Usage: eglantine --core-worker dolphin [--gpui-session] [-g <game>] [-f] [-u <profile>] [--null-render]\n");
        return 0;
    }

    std::unique_ptr<EglantineDolphin::GpuiSession> gpui;
    if (args.gpui_session) {
        gpui = EglantineDolphin::GpuiSession::Open();
        if (!gpui) {
            std::fprintf(stderr, "eglantine (--core-worker dolphin): Could not open GPUI session pipes\n");
            return 1;
        }
    }

    if (!args.parse_error.empty()) {
        return FailStartup(gpui.get(), args.parse_error);
    }
    if (args.game_path.empty()) {
        return FailStartup(gpui.get(), "No GameCube or Wii game path was specified");
    }

    std::error_code ec;
    const auto game_fs_path = StringToPath(args.game_path);
    if (!std::filesystem::is_regular_file(game_fs_path, ec)) {
        return FailStartup(gpui.get(), "Game file does not exist: " + args.game_path);
    }

    const char* home_key_env = std::getenv("EGLANTINE_GPUI_HOME_KEY");
    EglantineDolphin::WindowConfig win_cfg{
        .headless = args.headless,
        .fullscreen = args.fullscreen,
        .home_key = home_key_env ? std::string_view{home_key_env} : std::string_view{"F10"},
    };
    EglantineDolphin::WindowCallbacks win_cb{
        .on_close = [] { g_running.store(false); },
        .on_home_pressed =
            [&gpui] {
                if (gpui && gpui->GetState() == EglantineDolphin::SessionState::Running) {
                    gpui->SendEvent("home_requested");
                }
            },
        .on_home_released =
            [&gpui] {
                if (gpui) {
                    gpui->SendEvent("home_released");
                }
            },
    };

    std::string error;
    g_window = EglantineDolphin::PlatformWindow::Create(win_cfg, std::move(win_cb), error);
    if (!g_window) {
        return FailStartup(gpui.get(), error);
    }
    Common::ScopeGuard window_guard([] { g_window.reset(); });

    const EglantineDolphin::BootstrapOptions boot_opts{
        .profile = args.profile,
        .explicit_user_dir = args.user_dir.empty() ? std::filesystem::path{}
                                                   : StringToPath(args.user_dir),
        .headless = args.headless,
        .fullscreen = args.fullscreen,
    };
    if (!EglantineDolphin::BootstrapPaths(boot_opts, error)) {
        return FailStartup(gpui.get(), error);
    }

    const WindowSystemInfo wsi = g_window->GetWindowSystemInfo();
    UICommon::Init();
    EglantineDolphin::ApplySessionConfig(boot_opts);
    UICommon::InitControllers(wsi);
    Common::ScopeGuard ui_guard([] {
        UICommon::ShutdownControllers();
        UICommon::Shutdown();
    });

    auto boot = BootParameters::GenerateFromFile(args.game_path);
    if (!boot) {
        return FailStartup(gpui.get(), "Could not recognize GameCube/Wii image: " + args.game_path);
    }

    std::signal(SIGINT, SignalHandler);
    std::signal(SIGTERM, SignalHandler);

    g_running.store(true);
    auto state_hook = Core::AddOnStateChangedCallback([](const Core::State state) {
        if (state == Core::State::Uninitialized) {
            g_running.store(false);
        }
    });

    Core::System& system = Core::System::GetInstance();
    if (!BootManager::BootCore(system, std::move(boot), wsi)) {
        g_running.store(false);
        return FailStartup(gpui.get(), "Dolphin failed to boot " + args.game_path);
    }

    Common::ScopeGuard core_guard([&system] {
        Core::Stop(system);
        Core::Shutdown(system);
    });

    while (g_running.load() && Core::GetState(system) == Core::State::Starting) {
        Core::HostDispatchJobs(system);
        g_window->ProcessEvents();
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    if (!g_running.load() || Core::GetState(system) == Core::State::Uninitialized) {
        g_running.store(false);
        return FailStartup(gpui.get(), "Dolphin failed to initialize " + args.game_path);
    }

    if (gpui) {
        gpui->SetState(EglantineDolphin::SessionState::Running);
    }

    std::vector<EglantineDolphin::Request> requests;
    while (g_running.load()) {
        Core::HostDispatchJobs(system);
        g_window->ProcessEvents();

        if (gpui) {
            if (!gpui->Poll(requests)) {
                g_running.store(false);
                break;
            }
            for (const auto& req : requests) {
                using Cmd = EglantineDolphin::Command;
                using SessState = EglantineDolphin::SessionState;
                std::string reply_err;

                if (gpui->GetState() == SessState::Stopping && req.command != Cmd::Stop) {
                    reply_err = "The game is stopping";
                } else {
                    switch (req.command) {
                    case Cmd::Pause:
                        if (gpui->GetState() == SessState::Running) {
                            Core::SetState(system, Core::State::Paused);
                            g_window->SetVisible(false);
                            gpui->SetState(SessState::Paused);
                        }
                        break;
                    case Cmd::Resume:
                        if (gpui->GetState() == SessState::Paused) {
                            g_window->SetVisible(true);
                            Core::SetState(system, Core::State::Running);
                            gpui->SetState(SessState::Running);
                        }
                        break;
                    case Cmd::Stop:
                        gpui->SetState(SessState::Stopping);
                        g_running.store(false);
                        break;
                    case Cmd::Reset:
                        system.GetProcessorInterface().ResetButton_Tap();
                        break;
                    case Cmd::SaveState:
                        ::State::Save(system, req.slot);
                        break;
                    case Cmd::LoadState:
                        ::State::Load(system, req.slot);
                        break;
                    case Cmd::SetFastForward:
                        Config::SetCurrent(Config::MAIN_EMULATION_SPEED, req.enabled ? 0.0f : 1.0f);
                        break;
                    case Cmd::SetViewport:
                        if (g_window->IsEmbedded() &&
                            !g_window->Resize(req.viewport_x, req.viewport_y,
                                              req.viewport_width, req.viewport_height)) {
                            reply_err = "Could not resize the Dolphin viewport";
                        }
                        break;
                    case Cmd::Unknown:
                    default:
                        reply_err = "This command is not supported in a Dolphin session";
                        break;
                    }
                }
                gpui->Reply(req.id, reply_err);
                if (!g_running.load()) {
                    break;
                }
            }
        }

        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }

    if (gpui && gpui->GetState() != EglantineDolphin::SessionState::Stopping &&
        gpui->GetState() != EglantineDolphin::SessionState::Stopped) {
        gpui->SetState(EglantineDolphin::SessionState::Stopping);
    }

    core_guard.Dismiss();
    Core::Stop(system);
    Core::Shutdown(system);
    g_window->Detach();

    if (gpui) {
        gpui->SetState(EglantineDolphin::SessionState::Stopped);
    }
    return 0;
}

#if defined(_WIN32)
#define EGLANTINE_CORE_EXPORT __declspec(dllexport)
#else
#define EGLANTINE_CORE_EXPORT __attribute__((visibility("default")))
#endif

extern "C" EGLANTINE_CORE_EXPORT int eglantine_core_main(int argc, char** argv) {
    return RunDolphinHost(argc, argv);
}
