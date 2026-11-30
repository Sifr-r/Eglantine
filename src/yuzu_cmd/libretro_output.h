// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <memory>
#include <string_view>

#include <SDL3/SDL.h>

#include "emulation/libretro/core.h"

namespace DesktopLibretro {

class Output final : public CoreHost {
public:
    static std::unique_ptr<Output> Open(bool fullscreen, bool embedded, float volume,
                                        std::string& error);
    ~Output() override;

    SDL_Window* Window() const;
    bool SetGeometry(unsigned max_width, unsigned max_height, float aspect_ratio,
                     std::string& error);
    bool StartAudio(double sample_rate, std::string& error);
    void Event(const SDL_Event& event);
    void SetPaused(bool paused);
    std::string_view Error() const;

    bool SupportsSharedHardwareContext() const override;
    bool ConfigureHardware(retro_hw_render_callback& callback) override;
    void Present(const void* data, unsigned width, unsigned height, std::size_t pitch) override;
    void PollInput() override;
    std::int16_t InputState(unsigned port, unsigned device, unsigned index, unsigned id) override;
    std::size_t Audio(const std::int16_t* samples, std::size_t frames) override;
    bool SetPixelFormat(retro_pixel_format format) override;

private:
    struct Impl;
    explicit Output(std::unique_ptr<Impl> impl);
    std::unique_ptr<Impl> impl;
};

} // namespace DesktopLibretro
