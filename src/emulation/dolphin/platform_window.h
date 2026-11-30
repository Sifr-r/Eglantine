// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>

#include "Common/WindowSystemInfo.h"

namespace EglantineDolphin {

struct WindowConfig {
    bool headless{};
    bool fullscreen{};
    std::string_view home_key{"F10"};
};

struct WindowCallbacks {
    std::function<void()> on_close;
    std::function<void()> on_home_pressed;
    std::function<void()> on_home_released;
};

class PlatformWindow {
public:
    static std::unique_ptr<PlatformWindow> Create(const WindowConfig& config,
                                                  WindowCallbacks callbacks,
                                                  std::string& error);
    ~PlatformWindow();

    PlatformWindow(const PlatformWindow&) = delete;
    PlatformWindow& operator=(const PlatformWindow&) = delete;

    [[nodiscard]] WindowSystemInfo GetWindowSystemInfo() const;
    void SetTitle(const std::string& title);
    void ProcessEvents();
    bool Resize(int x, int y, int width, int height);
    bool SetVisible(bool visible);
    void Detach();

    [[nodiscard]] bool IsEmbedded() const;
    [[nodiscard]] bool IsFocused() const;
    [[nodiscard]] bool IsFullscreen() const;

private:
    struct Impl;
    explicit PlatformWindow(std::unique_ptr<Impl> impl);
    std::unique_ptr<Impl> m_impl;
};

} // namespace EglantineDolphin
