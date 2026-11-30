// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include "platform_window.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <optional>
#include <utility>

#include "VideoCommon/Present.h"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <dwmapi.h>
#endif

namespace EglantineDolphin {
namespace {

#ifdef _WIN32
struct Viewport {
    int x{0};
    int y{0};
    int width{1280};
    int height{720};
};

struct ParentConfig {
    HWND parent{};
    Viewport viewport{};
};

bool ParseViewport(const char* text, Viewport& out) {
    if (!text || *text == '\0') {
        return false;
    }
    int x = 0;
    int y = 0;
    int w = 0;
    int h = 0;
    char trailing = '\0';
    if (std::sscanf(text, "%d,%d,%d,%d%c", &x, &y, &w, &h, &trailing) != 4) {
        return false;
    }
    if (w <= 0 || h <= 0 || w > 16384 || h > 16384 || x < -16384 || x > 16384 ||
        y < -16384 || y > 16384) {
        return false;
    }
    out = Viewport{.x = x, .y = y, .width = w, .height = h};
    return true;
}

std::optional<ParentConfig> ReadParentFromEnv(bool& env_present, std::string& error) {
    const char* raw_hwnd = std::getenv("EGLANTINE_GPUI_PARENT_HWND");
    if (!raw_hwnd || *raw_hwnd == '\0') {
        env_present = false;
        return std::nullopt;
    }
    env_present = true;
    char* end = nullptr;
    const unsigned long long parsed = std::strtoull(raw_hwnd, &end, 10);
    if (end == raw_hwnd || *end != '\0' || parsed == 0) {
        error = "The GPUI window handle for embedded gameplay is invalid";
        return std::nullopt;
    }
    const HWND parent = reinterpret_cast<HWND>(static_cast<std::uintptr_t>(parsed));
    if (!IsWindow(parent)) {
        error = "The GPUI window for embedded gameplay is unavailable";
        return std::nullopt;
    }
    ParentConfig config{
        .parent = parent,
        .viewport = {},
    };
    if (!ParseViewport(std::getenv("EGLANTINE_GPUI_VIEWPORT"), config.viewport)) {
        RECT rect{};
        if (GetClientRect(parent, &rect)) {
            config.viewport.x = 0;
            config.viewport.y = 0;
            config.viewport.width = std::max<int>(1, rect.right - rect.left);
            config.viewport.height = std::max<int>(1, rect.bottom - rect.top);
        }
    }
    return config;
}

UINT ParseHomeVirtualKey(std::string_view key_name) {
    if (key_name.empty()) {
        return VK_F10;
    }
    std::string upper;
    upper.reserve(key_name.size());
    for (unsigned char ch : key_name) {
        upper.push_back(static_cast<char>(std::toupper(ch)));
    }
    if (upper == "ESCAPE" || upper == "ESC") {
        return VK_ESCAPE;
    }
    if (upper == "HOME") {
        return VK_HOME;
    }
    if (upper == "TAB") {
        return VK_TAB;
    }
    if (upper == "BACKSPACE") {
        return VK_BACK;
    }
    if (upper.size() >= 2 && upper[0] == 'F') {
        const int num = std::atoi(upper.c_str() + 1);
        if (num >= 1 && num <= 12) {
            return static_cast<UINT>(VK_F1 + (num - 1));
        }
    }
    if (upper.size() == 1 && ((upper[0] >= 'A' && upper[0] <= 'Z') ||
                              (upper[0] >= '0' && upper[0] <= '9'))) {
        return static_cast<UINT>(upper[0]);
    }
    return VK_F10;
}

std::wstring Utf8ToWide(std::string_view text) {
    if (text.empty()) {
        return {};
    }
    const int needed = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()),
                                           nullptr, 0);
    if (needed <= 0) {
        return {};
    }
    std::wstring wide(static_cast<std::size_t>(needed), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), wide.data(),
                        needed);
    return wide;
}
#endif

} // namespace

struct PlatformWindow::Impl {
    bool headless{};
    bool embedded{};
    bool fullscreen{};
    WindowCallbacks callbacks;
#ifdef _WIN32
    HWND hwnd{};
    UINT home_vk{VK_F10};
    bool home_held{};
    static constexpr wchar_t ClassName[] = L"EglantineDolphinWindow";

    static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
        Impl* self = reinterpret_cast<Impl*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        switch (msg) {
        case WM_NCCREATE: {
            auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
            self = static_cast<Impl*>(cs->lpCreateParams);
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
            return DefWindowProcW(hwnd, msg, wParam, lParam);
        }
        case WM_CREATE: {
            constexpr DWM_WINDOW_CORNER_PREFERENCE pref = DWMWCP_DONOTROUND;
            DwmSetWindowAttribute(hwnd, DWMWA_WINDOW_CORNER_PREFERENCE, &pref, sizeof(pref));
            return 0;
        }
        case WM_SIZE:
            if (g_presenter) {
                g_presenter->ResizeSurface();
            }
            return 0;
        case WM_LBUTTONDOWN:
            if (self && self->embedded) {
                SetFocus(hwnd);
            }
            return 0;
        case WM_KILLFOCUS:
            if (self && self->home_held) {
                self->home_held = false;
                if (self->callbacks.on_home_released) {
                    self->callbacks.on_home_released();
                }
            }
            return 0;
        case WM_KEYDOWN:
        case WM_SYSKEYDOWN:
            if (self) {
                const bool was_down = (lParam & (1LL << 30)) != 0;
                if (!was_down && static_cast<UINT>(wParam) == self->home_vk) {
                    if (!self->home_held) {
                        self->home_held = true;
                        if (self->callbacks.on_home_pressed) {
                            self->callbacks.on_home_pressed();
                        }
                    }
                    return 0;
                }
                if (!self->embedded && wParam == VK_ESCAPE) {
                    if (self->callbacks.on_close) {
                        self->callbacks.on_close();
                    }
                    return 0;
                }
            }
            break;
        case WM_KEYUP:
        case WM_SYSKEYUP:
            if (self && static_cast<UINT>(wParam) == self->home_vk) {
                if (self->home_held) {
                    self->home_held = false;
                    if (self->callbacks.on_home_released) {
                        self->callbacks.on_home_released();
                    }
                }
                return 0;
            }
            break;
        case WM_CLOSE:
            if (self && self->callbacks.on_close) {
                self->callbacks.on_close();
            }
            return 0;
        default:
            break;
        }
        return DefWindowProcW(hwnd, msg, wParam, lParam);
    }
#endif
};

std::unique_ptr<PlatformWindow> PlatformWindow::Create(const WindowConfig& config,
                                                       WindowCallbacks callbacks,
                                                       std::string& error) {
    auto impl = std::make_unique<Impl>();
    impl->headless = config.headless;
    impl->fullscreen = config.fullscreen;
    impl->callbacks = std::move(callbacks);

    if (config.headless) {
        return std::unique_ptr<PlatformWindow>{new PlatformWindow(std::move(impl))};
    }

#ifdef _WIN32
    impl->home_vk = ParseHomeVirtualKey(config.home_key);

    bool env_present = false;
    const auto parent = ReadParentFromEnv(env_present, error);
    if (env_present && !parent) {
        return nullptr;
    }

    const HINSTANCE instance = GetModuleHandleW(nullptr);
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = Impl::WndProc;
    wc.hInstance = instance;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_WINDOW + 1);
    wc.lpszClassName = Impl::ClassName;
    if (!RegisterClassExW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
        error = "Failed to register the Dolphin render window class";
        return nullptr;
    }

    if (parent) {
        impl->embedded = true;
        impl->hwnd = CreateWindowExW(
            0, Impl::ClassName, L"Eglantine Dolphin",
            WS_CHILD | WS_CLIPSIBLINGS | WS_VISIBLE,
            parent->viewport.x, parent->viewport.y,
            std::max(1, parent->viewport.width), std::max(1, parent->viewport.height),
            parent->parent, nullptr, instance, impl.get());
        if (!impl->hwnd) {
            error = "Failed to create the embedded Dolphin render window";
            return nullptr;
        }
        SetWindowPos(impl->hwnd, HWND_TOP, parent->viewport.x, parent->viewport.y,
                     std::max(1, parent->viewport.width), std::max(1, parent->viewport.height),
                     SWP_FRAMECHANGED | SWP_SHOWWINDOW);
        SetFocus(impl->hwnd);
    } else {
        impl->hwnd = CreateWindowExW(
            WS_EX_CLIENTEDGE, Impl::ClassName, L"Eglantine Dolphin",
            WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT, 1280, 720,
            nullptr, nullptr, instance, impl.get());
        if (!impl->hwnd) {
            error = "Failed to create the Dolphin render window";
            return nullptr;
        }
        ShowWindow(impl->hwnd, SW_SHOW);
        UpdateWindow(impl->hwnd);
    }
    return std::unique_ptr<PlatformWindow>{new PlatformWindow(std::move(impl))};
#else
    impl->headless = true;
    return std::unique_ptr<PlatformWindow>{new PlatformWindow(std::move(impl))};
#endif
}

PlatformWindow::PlatformWindow(std::unique_ptr<Impl> impl) : m_impl{std::move(impl)} {}

PlatformWindow::~PlatformWindow() {
    Detach();
#ifdef _WIN32
    if (m_impl && m_impl->hwnd) {
        DestroyWindow(m_impl->hwnd);
        m_impl->hwnd = nullptr;
    }
#endif
}

WindowSystemInfo PlatformWindow::GetWindowSystemInfo() const {
    WindowSystemInfo wsi;
    if (m_impl->headless) {
        wsi.type = WindowSystemType::Headless;
        return wsi;
    }
#ifdef _WIN32
    wsi.type = WindowSystemType::Windows;
    wsi.render_window = reinterpret_cast<void*>(m_impl->hwnd);
    wsi.render_surface = reinterpret_cast<void*>(m_impl->hwnd);
#else
    wsi.type = WindowSystemType::Headless;
#endif
    return wsi;
}

void PlatformWindow::SetTitle(const std::string& title) {
#ifdef _WIN32
    if (m_impl->hwnd && !m_impl->embedded) {
        SetWindowTextW(m_impl->hwnd, Utf8ToWide(title).c_str());
    }
#else
    (void)title;
#endif
}

void PlatformWindow::ProcessEvents() {
#ifdef _WIN32
    if (!m_impl->hwnd) {
        return;
    }
    MSG msg{};
    while (PeekMessageW(&msg, m_impl->hwnd, 0, 0, PM_REMOVE)) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
#endif
}

bool PlatformWindow::Resize(int x, int y, int width, int height) {
#ifdef _WIN32
    if (!m_impl->hwnd || !m_impl->embedded || !IsWindow(m_impl->hwnd)) {
        return false;
    }
    const int w = std::max(1, width);
    const int h = std::max(1, height);
    return SetWindowPos(m_impl->hwnd, HWND_TOP, x, y, w, h,
                        SWP_NOACTIVATE | SWP_NOZORDER) != 0;
#else
    (void)x;
    (void)y;
    (void)width;
    (void)height;
    return false;
#endif
}

bool PlatformWindow::SetVisible(bool visible) {
#ifdef _WIN32
    if (!m_impl->hwnd || !IsWindow(m_impl->hwnd)) {
        return m_impl->headless;
    }
    ShowWindow(m_impl->hwnd, visible ? SW_SHOW : SW_HIDE);
    if (visible) {
        SetFocus(m_impl->hwnd);
    } else if (m_impl->home_held) {
        m_impl->home_held = false;
        if (m_impl->callbacks.on_home_released) {
            m_impl->callbacks.on_home_released();
        }
    }
    return true;
#else
    (void)visible;
    return true;
#endif
}

void PlatformWindow::Detach() {
#ifdef _WIN32
    if (m_impl && m_impl->hwnd && m_impl->embedded && IsWindow(m_impl->hwnd)) {
        ShowWindow(m_impl->hwnd, SW_HIDE);
        SetParent(m_impl->hwnd, nullptr);
        m_impl->embedded = false;
    }
#endif
}

bool PlatformWindow::IsEmbedded() const {
    return m_impl->embedded;
}

bool PlatformWindow::IsFocused() const {
#ifdef _WIN32
    if (!m_impl->hwnd) {
        return false;
    }
    const HWND focused = GetFocus();
    return focused == m_impl->hwnd || GetForegroundWindow() == m_impl->hwnd;
#else
    return false;
#endif
}

bool PlatformWindow::IsFullscreen() const {
    return m_impl->fullscreen;
}

} // namespace EglantineDolphin
