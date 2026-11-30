// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>

#define RETRO_API RETRO_CALLCONV
#include <libretro.h>
#undef RETRO_API

namespace DesktopLibretro {

class CoreHost {
public:
    virtual ~CoreHost() = default;
    virtual bool ConfigureHardware(retro_hw_render_callback& callback) = 0;
    virtual bool SupportsSharedHardwareContext() const { return false; }
    virtual void Present(const void* data, unsigned width, unsigned height, std::size_t pitch) = 0;
    virtual void PollInput() = 0;
    virtual std::int16_t InputState(unsigned port, unsigned device, unsigned index, unsigned id) = 0;
    virtual std::size_t Audio(const std::int16_t* samples, std::size_t frames) = 0;
    virtual bool SetPixelFormat(retro_pixel_format format) = 0;
};

class Core {
public:
    static std::unique_ptr<Core> Open(const std::filesystem::path& library,
                                      const std::filesystem::path& game,
                                      const std::filesystem::path& system,
                                      const std::filesystem::path& saves, CoreHost& host,
                                      std::string& error);
    ~Core();

    retro_system_av_info AvInfo() const;
    bool RunFrame();
    void Reset();

private:
    struct Impl;
    explicit Core(std::unique_ptr<Impl> impl);
    std::unique_ptr<Impl> impl;
};

} // namespace DesktopLibretro
