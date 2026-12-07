// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma GCC diagnostic ignored "-Wmissing-declarations"
// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// SPDX-FileCopyrightText: 2016 Citra Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <cstdlib>
#include <cstdio>
#include <chrono>
#include <array>
#include <SDL3/SDL.h>
#include <SDL3/SDL_timer.h>
#ifdef __EMSCRIPTEN__
#include <emscripten.h>
#endif

#include "common/logging.h"
#include "common/scm_rev.h"
#include "common/settings.h"
#include "core/core.h"
#include "core/perf_stats.h"
#include "hid_core/hid_core.h"
#include "input_common/drivers/keyboard.h"
#include "input_common/drivers/mouse.h"
#include "input_common/drivers/tas_input.h"
#include "input_common/drivers/touch_screen.h"
#include "input_common/main.h"
#include "yuzu_cmd/emu_window/emu_window_sdl3.h"
#include "yuzu_cmd/tas_controller.h"
#include "yuzu_cmd/yuzu_icon.h"

EmuWindow_SDL3::EmuWindow_SDL3(InputCommon::InputSubsystem* input_subsystem_, Core::System& system_)
    : input_subsystem{input_subsystem_}, system{system_} {
    input_subsystem->Initialize();
    if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_JOYSTICK | SDL_INIT_GAMEPAD)) {
        LOG_CRITICAL(Frontend, "Failed to initialize SDL3: {}, Exiting...", SDL_GetError());
        exit(1);
    }
    titlebar_timer = SDL_AddTimer(2000, [](void *userdata, SDL_TimerID, Uint32) -> Uint32 {
        auto* this_ = (EmuWindow_SDL3*)userdata;
        std::scoped_lock lock{this_->timer_mutex};
        if (this_->timers_stopped) {
            return 0;
        }
        auto const results = this_->system.GetAndResetPerfStats();
        this_->last_fps.store(results.average_game_fps, std::memory_order_relaxed);
        this_->last_emulation_speed.store(results.emulation_speed, std::memory_order_relaxed);
        // Timers run on their own thread and AppKit throws when a title is set off the main
        // thread: ApplyPendingTitle sets it from the main loop.
        this_->pending_title = fmt::format(
            "{} | {}-{} | FPS: {:.0f} ({:.0f}%){}", Common::g_build_fullname, Common::g_scm_branch,
            Common::g_scm_desc, results.average_game_fps, results.emulation_speed * 100.0f,
            YuzuCmd::Tas::FormatTitleSuffix(*this_->input_subsystem));
        return 2000;
    }, this);
    mouse_timer = SDL_AddTimer(100, [](void *userdata, SDL_TimerID, Uint32) -> Uint32 {
        auto* this_ = (EmuWindow_SDL3*)userdata;
        std::scoped_lock lock{this_->timer_mutex};
        if (this_->timers_stopped) {
            return 0;
        }
        // The timer can fire before the input subsystem has created its mouse driver.
        if (auto* const mouse = this_->input_subsystem->GetMouse()) {
            mouse->NotifyChanged();
        }
        return 100;
    }, this);
}

EmuWindow_SDL3::~EmuWindow_SDL3() {
    {
        std::scoped_lock lock{timer_mutex};
        timers_stopped = true;
        pending_title.reset();
    }
    SDL_RemoveTimer(titlebar_timer);
    SDL_RemoveTimer(mouse_timer);
    if (embedded_parent && render_window) {
        GpuiEmbed::Detach(render_window);
    }
    system.HIDCore().UnloadInputDevices();
    input_subsystem->Shutdown();
    SDL_Quit();
}

void EmuWindow_SDL3::CreateRenderWindow(const char* title, SDL_WindowFlags extra_flags,
                                          bool fullscreen) {
    const SDL_WindowFlags hidden_flags = Nx2HiddenWindowFlags();
    if (hidden_flags == 0) {
        embedded_parent = GpuiEmbed::ReadParentFromEnv();
    }
    const int width = embedded_parent ? std::max(1, embedded_parent->viewport.width)
                                      : Layout::ScreenUndocked::Width;
    const int height = embedded_parent ? std::max(1, embedded_parent->viewport.height)
                                       : Layout::ScreenUndocked::Height;
    const SDL_WindowFlags flags =
        GpuiEmbed::CreateFlags(embedded_parent.has_value()) | extra_flags | hidden_flags;
    render_window = SDL_CreateWindow(title, width, height, flags);
    if (render_window == nullptr) {
        LOG_CRITICAL(Frontend, "Failed to create SDL3 window! {}", SDL_GetError());
        std::exit(EXIT_FAILURE);
    }
    if (embedded_parent) {
        if (!GpuiEmbed::Attach(render_window, *embedded_parent)) {
            LOG_WARNING(Frontend,
                        "Failed to attach embedded game window; falling back to standalone window");
            embedded_parent.reset();
            if (hidden_flags == 0) {
                SDL_ShowWindow(render_window);
            }
        }
    }
    if (!embedded_parent) {
        SetWindowIcon();
        if (fullscreen) {
            Fullscreen();
            ShowCursor(false);
        }
    }
}

InputCommon::MouseButton EmuWindow_SDL3::SDLButtonToMouseButton(u32 button) const {
    switch (button) {
    case SDL_BUTTON_LEFT:
        return InputCommon::MouseButton::Left;
    case SDL_BUTTON_RIGHT:
        return InputCommon::MouseButton::Right;
    case SDL_BUTTON_MIDDLE:
        return InputCommon::MouseButton::Wheel;
    case SDL_BUTTON_X1:
        return InputCommon::MouseButton::Backward;
    case SDL_BUTTON_X2:
        return InputCommon::MouseButton::Forward;
    default:
        return InputCommon::MouseButton::Undefined;
    }
}

/// @brief Translates pixel position to float position
EmuWindow_SDL3::FloatPairNonHFA EmuWindow_SDL3::MouseToTouchPos(s32 touch_x, s32 touch_y) const {
    int w = 0, h = 0;
    SDL_GetWindowSize(render_window, &w, &h);
    if (w <= 0 || h <= 0) {
        return {0.0f, 0.0f, 0};
    }
    const float fx = float(touch_x) / w;
    const float fy = float(touch_y) / h;
    return {
        std::clamp<float>(fx, 0.0f, 1.0f),
        std::clamp<float>(fy, 0.0f, 1.0f),
        0
    };
}

void EmuWindow_SDL3::OnMouseButton(u32 button, u8 state, s32 x, s32 y) {
    const auto mouse_button = SDLButtonToMouseButton(button);
    if (state != 0) {
        auto const [touch_x, touch_y, _] = MouseToTouchPos(x, y);
        input_subsystem->GetMouse()->PressButton(x, y, mouse_button);
        input_subsystem->GetMouse()->PressMouseButton(mouse_button);
        input_subsystem->GetMouse()->PressTouchButton(touch_x, touch_y, mouse_button);
    } else {
        input_subsystem->GetMouse()->ReleaseButton(mouse_button);
    }
    input_subsystem->GetMouse()->NotifyChanged();
}

void EmuWindow_SDL3::OnMouseMotion(s32 x, s32 y) {
    auto const [touch_x, touch_y, _] = MouseToTouchPos(x, y);
    input_subsystem->GetMouse()->Move(x, y, 0, 0);
    input_subsystem->GetMouse()->MouseMove(touch_x, touch_y);
    input_subsystem->GetMouse()->TouchMove(touch_x, touch_y);
    input_subsystem->GetMouse()->NotifyChanged();
}

void EmuWindow_SDL3::OnFingerDown(float x, float y, std::size_t id) {
    input_subsystem->GetTouchScreen()->TouchPressed(x, y, id);
}

void EmuWindow_SDL3::OnFingerMotion(float x, float y, std::size_t id) {
    input_subsystem->GetTouchScreen()->TouchMoved(x, y, id);
}

void EmuWindow_SDL3::OnFingerUp() {
    input_subsystem->GetTouchScreen()->ReleaseAllTouch();
}

// Seconds since the first frame; shared by the key script (yuzu.cpp) and key recording.
double Nx2KeyClockSeconds() {
    static const auto begin = std::chrono::steady_clock::now();
    return std::chrono::duration<double>(std::chrono::steady_clock::now() - begin).count();
}

void EmuWindow_SDL3::OnKeyEvent(int key, u8 state) {
    // EDEN_NX2_KEY_RECORD=<file>: append each press/release ("seconds:code", "seconds:-code").
    static std::FILE* const record = [] {
        const char* path = std::getenv("EDEN_NX2_KEY_RECORD");
        return path ? std::fopen(path, "w") : nullptr;
    }();
    static std::array<bool, 512> held{};
    if (record && key >= 0 && key < static_cast<int>(held.size()) && held[key] != (state != 0)) {
        held[key] = state != 0;
#ifdef EGLANTINE_CORE_NX2
        const u64 present_count = Core::g_nx2_present_count.load();
#else
        const u64 present_count = 0;
#endif
        std::fprintf(record, "f%llu:%s%d,",
                     static_cast<unsigned long long>(present_count),
                     state != 0 ? "" : "-", key);
        std::fflush(record);
    }
    if (state != 0) {
        input_subsystem->GetKeyboard()->PressKey(static_cast<std::size_t>(key));
    } else {
        input_subsystem->GetKeyboard()->ReleaseKey(static_cast<std::size_t>(key));
    }
}

bool EmuWindow_SDL3::IsOpen() const {
    return is_open;
}

void EmuWindow_SDL3::ApplyPendingTitle() {
    std::optional<std::string> title;
    {
        std::scoped_lock lock{timer_mutex};
        title = std::move(pending_title);
        pending_title.reset();
    }
    if (title && !IsEmbedded()) {
        SDL_SetWindowTitle(render_window, title->c_str());
    }
}

void EmuWindow_SDL3::RequestTitleRefresh() {
    const double fps = last_fps.load(std::memory_order_relaxed);
    const float speed = last_emulation_speed.load(std::memory_order_relaxed);
    auto title = fmt::format(
        "{} | {}-{} | FPS: {:.0f} ({:.0f}%){}", Common::g_build_fullname, Common::g_scm_branch,
        Common::g_scm_desc, fps, speed * 100.0f,
        YuzuCmd::Tas::FormatTitleSuffix(*input_subsystem));
    std::scoped_lock lock{timer_mutex};
    if (!timers_stopped) {
        pending_title = std::move(title);
    }
}

bool EmuWindow_SDL3::IsShown() const {
    return is_shown;
}

/// Called by the renderer on its thread after each presented frame: steps the TAS engine.
void EmuWindow_SDL3::OnFrameDisplayed() {
    YuzuCmd::Tas::OnFrameDisplayed(system, *input_subsystem);
}

void EmuWindow_SDL3::OnResize() {
    int width, height;
    SDL_GetWindowSizeInPixels(render_window, &width, &height);
    UpdateCurrentFramebufferLayout(width, height);
}

void EmuWindow_SDL3::ShowCursor(bool show_cursor) {
    if (show_cursor) {
        SDL_ShowCursor();
    } else {
        SDL_HideCursor();
    }
}

void EmuWindow_SDL3::Fullscreen() {
    SDL_DisplayMode display_mode;
    switch (Settings::values.fullscreen_mode.GetValue()) {
    case Settings::FullscreenMode::Exclusive:
        // Set window size to render size before entering fullscreen in exclusive mode.
        if (const SDL_DisplayMode* display_mode_ptr = SDL_GetDesktopDisplayMode(SDL_GetDisplayForWindow(render_window))) {
            display_mode = *display_mode_ptr;
            SDL_SetWindowSize(render_window, display_mode.w, display_mode.h);
            SDL_SetWindowFullscreenMode(render_window, &display_mode);
        } else {
            LOG_ERROR(Frontend, "SDL_GetDesktopDisplayMode failed: {}", SDL_GetError());
        }

        if (SDL_SetWindowFullscreen(render_window, true)) {
            return;
        }

        LOG_ERROR(Frontend, "Fullscreening failed: {}", SDL_GetError());
        LOG_INFO(Frontend, "Attempting to use borderless fullscreen...");
        [[fallthrough]];
    case Settings::FullscreenMode::Borderless:
        SDL_SetWindowFullscreenMode(render_window, nullptr);
        if (SDL_SetWindowFullscreen(render_window, true)) {
            return;
        }

        LOG_ERROR(Frontend, "Borderless fullscreening failed: {}", SDL_GetError());
        [[fallthrough]];
    default:
        // Fallback algorithm: Maximise window.
        // Works on all systems (unless something is seriously wrong), so no fallback for this one.
        LOG_INFO(Frontend, "Falling back on a maximised window...");
        SDL_MaximizeWindow(render_window);
        break;
    }
}

void EmuWindow_SDL3::OnEvent(SDL_Event& event) {
    // Notice how we skip the "update title" aspect on most events
    // this is because some WMs do NOT like changing titles while resizing
    // so let's just... not do that, thanks :)
    // Afterall we don't really expect the user to pay attention to the titlebar
    // while they're moving a lot of shit around...
    switch (event.type) {
    case SDL_EVENT_WINDOW_RESIZED:
    case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED:
    case SDL_EVENT_WINDOW_MAXIMIZED:
    case SDL_EVENT_WINDOW_RESTORED:
        return OnResize();
    case SDL_EVENT_WINDOW_MINIMIZED:
        is_shown = false;
        return OnResize();
    case SDL_EVENT_WINDOW_EXPOSED:
        is_shown = true;
        return OnResize();
    case SDL_EVENT_WINDOW_CLOSE_REQUESTED:
        LOG_INFO(Frontend, "Window close requested");
        is_open = false;
        return;
    case SDL_EVENT_KEY_DOWN:
    case SDL_EVENT_KEY_UP:
        return OnKeyEvent(int(event.key.scancode), event.key.down ? 1 : 0);
    case SDL_EVENT_MOUSE_MOTION:
        // ignore if it came from touch
        if (event.motion.which != SDL_TOUCH_MOUSEID)
            OnMouseMotion(event.motion.x, event.motion.y);
        return;
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
        if (IsEmbedded()) {
            GpuiEmbed::Focus(render_window);
        }
        [[fallthrough]];
    case SDL_EVENT_MOUSE_BUTTON_UP:
        // ignore if it came from touch
        if (event.button.which != SDL_TOUCH_MOUSEID)
            OnMouseButton(event.button.button, event.button.down ? 1 : 0, s32(event.button.x), s32(event.button.y));
        return;
    case SDL_EVENT_FINGER_DOWN:
        return OnFingerDown(event.tfinger.x, event.tfinger.y, std::size_t(event.tfinger.touchID));
    case SDL_EVENT_FINGER_MOTION:
        return OnFingerMotion(event.tfinger.x, event.tfinger.y, std::size_t(event.tfinger.touchID));
    case SDL_EVENT_FINGER_UP:
        return OnFingerUp();
    case SDL_EVENT_QUIT:
        LOG_INFO(Frontend, "Quit requested");
        is_open = false;
        return;
    default:
        break;
    }
}

bool EmuWindow_SDL3::HasInputFocus() const {
    if (IsEmbedded()) {
        return GpuiEmbed::HasFocus(render_window);
    }
    return (SDL_GetWindowFlags(render_window) & SDL_WINDOW_INPUT_FOCUS) != 0;
}

bool EmuWindow_SDL3::IsEmbedded() const {
    return embedded_parent.has_value();
}

bool EmuWindow_SDL3::SetViewport(int x, int y, int width, int height) {
    if (!IsEmbedded()) {
        return true;
    }
    const GpuiEmbed::Viewport viewport{.x = x, .y = y, .width = width, .height = height};
    if (!GpuiEmbed::Resize(render_window, viewport)) {
        return false;
    }
    embedded_parent->viewport = viewport;
    OnResize();
    return true;
}

bool EmuWindow_SDL3::SetSessionVisible(bool visible) {
    if (Nx2HiddenWindowFlags() != 0) {
        return true;
    }
    if (IsEmbedded()) {
        return GpuiEmbed::SetVisible(render_window, visible);
    }
    if (visible) {
        return SDL_ShowWindow(render_window) && SDL_RaiseWindow(render_window);
    }
    return SDL_HideWindow(render_window);
}

// Credits to Samantas5855 and others for this function.
void EmuWindow_SDL3::SetWindowIcon() {
#if defined(__EMSCRIPTEN__) || defined(__wasi__)
    // Icons do not work yet
#else
    SDL_IOStream* const yuzu_icon_stream = SDL_IOFromConstMem((void*)yuzu_icon, yuzu_icon_size);
    if (yuzu_icon_stream == nullptr) {
        LOG_WARNING(Frontend, "Failed to create Eden icon stream.");
        return;
    }
    SDL_Surface* const window_icon = SDL_LoadBMP_IO(yuzu_icon_stream, true);
    if (window_icon == nullptr) {
        LOG_WARNING(Frontend, "Failed to read BMP from stream.");
        return;
    }
    // The icon is attached to the window pointer
    SDL_SetWindowIcon(render_window, window_icon);
    SDL_DestroySurface(window_icon);
#endif
}

void EmuWindow_SDL3::OnMinimalClientAreaChangeRequest(std::pair<u32, u32> minimal_size) {
    if (!IsEmbedded()) {
        SDL_SetWindowMinimumSize(render_window, minimal_size.first, minimal_size.second);
    }
}
