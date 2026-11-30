// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include "yuzu_cmd/libretro_output.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <string>
#include <utility>

#include <glad/glad.h>

#include "yuzu_cmd/emu_window/embedded_window.h"

namespace DesktopLibretro {
namespace {

constexpr auto SdlSubsystems = SDL_INIT_VIDEO | SDL_INIT_AUDIO | SDL_INIT_GAMEPAD;
constexpr unsigned InitialWidth = 1920;
constexpr unsigned InitialHeight = 1080;
constexpr unsigned MaxFrameDimension = 8192;
constexpr unsigned MaxFramePixels = 32 * 1024 * 1024;
constexpr unsigned PortCount = 4;
constexpr int S16StereoFrameBytes = 2 * sizeof(std::int16_t);
constexpr int TriggerThreshold = 16384;

using SdlWindow = std::unique_ptr<SDL_Window, decltype(&SDL_DestroyWindow)>;
using SdlAudio = std::unique_ptr<SDL_AudioStream, decltype(&SDL_DestroyAudioStream)>;

struct ButtonMapping {
    SDL_Scancode key;
    SDL_GamepadButton button;
};

// Rows are in Libretro's B, Y, Select, Start, d-pad, A, X, shoulder, and stick order.
constexpr std::array Buttons{
    ButtonMapping{SDL_SCANCODE_Z, SDL_GAMEPAD_BUTTON_SOUTH},
    ButtonMapping{SDL_SCANCODE_A, SDL_GAMEPAD_BUTTON_WEST},
    ButtonMapping{SDL_SCANCODE_BACKSPACE, SDL_GAMEPAD_BUTTON_BACK},
    ButtonMapping{SDL_SCANCODE_RETURN, SDL_GAMEPAD_BUTTON_START},
    ButtonMapping{SDL_SCANCODE_UP, SDL_GAMEPAD_BUTTON_DPAD_UP},
    ButtonMapping{SDL_SCANCODE_DOWN, SDL_GAMEPAD_BUTTON_DPAD_DOWN},
    ButtonMapping{SDL_SCANCODE_LEFT, SDL_GAMEPAD_BUTTON_DPAD_LEFT},
    ButtonMapping{SDL_SCANCODE_RIGHT, SDL_GAMEPAD_BUTTON_DPAD_RIGHT},
    ButtonMapping{SDL_SCANCODE_X, SDL_GAMEPAD_BUTTON_EAST},
    ButtonMapping{SDL_SCANCODE_S, SDL_GAMEPAD_BUTTON_NORTH},
    ButtonMapping{SDL_SCANCODE_Q, SDL_GAMEPAD_BUTTON_LEFT_SHOULDER},
    ButtonMapping{SDL_SCANCODE_W, SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER},
    ButtonMapping{SDL_SCANCODE_E, SDL_GAMEPAD_BUTTON_INVALID},
    ButtonMapping{SDL_SCANCODE_R, SDL_GAMEPAD_BUTTON_INVALID},
    ButtonMapping{SDL_SCANCODE_F, SDL_GAMEPAD_BUTTON_LEFT_STICK},
    ButtonMapping{SDL_SCANCODE_G, SDL_GAMEPAD_BUTTON_RIGHT_STICK},
};
static_assert(Buttons.size() == RETRO_DEVICE_ID_JOYPAD_R3 + 1);

constexpr std::array StickAxes{
    SDL_GAMEPAD_AXIS_LEFTX, SDL_GAMEPAD_AXIS_LEFTY,
    SDL_GAMEPAD_AXIS_RIGHTX, SDL_GAMEPAD_AXIS_RIGHTY,
};

struct PixelLayout {
    GLenum format;
    GLenum type;
    unsigned bytes;
};

PixelLayout Layout(retro_pixel_format format) {
    switch (format) {
    case RETRO_PIXEL_FORMAT_0RGB1555:
        return {GL_BGRA, GL_UNSIGNED_SHORT_1_5_5_5_REV, 2};
    case RETRO_PIXEL_FORMAT_RGB565:
        return {GL_RGB, GL_UNSIGNED_SHORT_5_6_5, 2};
    case RETRO_PIXEL_FORMAT_XRGB8888:
        return {GL_BGRA, GL_UNSIGNED_INT_8_8_8_8_REV, 4};
    default:
        return {};
    }
}

struct Rect {
    int x;
    int y;
    int width;
    int height;
};

Rect Letterbox(int width, int height, double aspect_ratio) {
    if (static_cast<double>(width) / height > aspect_ratio) {
        const auto fitted_width = std::max(1, static_cast<int>(std::lround(height * aspect_ratio)));
        return {(width - fitted_width) / 2, 0, fitted_width, height};
    }
    const auto fitted_height = std::max(1, static_cast<int>(std::lround(width / aspect_ratio)));
    return {0, (height - fitted_height) / 2, width, fitted_height};
}

std::string SdlError(std::string_view context) {
    return std::string{context} + ": " + SDL_GetError();
}

void* LoadGlFunction(const char* name) {
    return reinterpret_cast<void*>(SDL_GL_GetProcAddress(name));
}

bool WithinLimits(unsigned width, unsigned height, unsigned max_texture) {
    return width != 0 && height != 0 && width <= max_texture && height <= max_texture &&
           width <= MaxFramePixels / height;
}

} // namespace

struct Output::Impl {
    struct Pad {
        SDL_JoystickID id{};
        SDL_Gamepad* handle{};
        std::uint16_t buttons{};
        std::array<std::int16_t, StickAxes.size()> axes{};
    };

    ~Impl();
    bool MakeCurrent(SDL_GLContext context, std::string_view operation);
    bool AllocateHardware(unsigned width, unsigned height);
    bool Upload(const void* data, unsigned width, unsigned height, std::size_t pitch);
    void PresentTexture(GLuint texture, unsigned width, unsigned height, bool bottom_left);
    void AddPad(SDL_JoystickID id);
    void ReadPointer();
    double AspectRatio() const;
    void FailSdl(std::string_view operation);

    static std::uintptr_t RETRO_CALLCONV Framebuffer();
    static retro_proc_address_t RETRO_CALLCONV ProcAddress(const char* name);
    static thread_local Impl* active;

    SdlWindow window{nullptr, SDL_DestroyWindow};
    SdlAudio audio{nullptr, SDL_DestroyAudioStream};
    SDL_GLContext presentation_context{};
    SDL_GLContext core_context{};
    std::array<Pad, PortCount> pads{};
    std::string error;
    unsigned max_texture{};
    unsigned width{InitialWidth};
    unsigned height{InitialHeight};
    unsigned frame_width{};
    unsigned frame_height{};
    unsigned software_width{};
    unsigned software_height{};
    GLuint render_fbo{};
    GLuint render_color{};
    GLuint render_depth{};
    GLuint present_fbo{};
    GLuint present_texture{};
    GLuint software_texture{};
    retro_pixel_format pixel_format{RETRO_PIXEL_FORMAT_0RGB1555};
    float aspect{};
    float volume{1.0f};
    int audio_rate{};
    std::int16_t pointer_x{};
    std::int16_t pointer_y{};
    bool pointer_pressed{};
    bool pointer_offscreen{true};
    bool initialized{};
    bool paused{};
    bool depth{};
    bool stencil{};
    bool bottom_left{};
};

thread_local Output::Impl* Output::Impl::active{};

Output::Impl::~Impl() {
    if (active == this) {
        active = nullptr;
    }
    for (const auto& pad : pads) {
        if (pad.handle) {
            SDL_CloseGamepad(pad.handle);
        }
    }
    audio.reset();
    if (core_context) {
        SDL_GL_DestroyContext(core_context);
    }
    if (presentation_context) {
        SDL_GL_DestroyContext(presentation_context);
    }
    window.reset();
    if (initialized) {
        SDL_QuitSubSystem(SdlSubsystems);
    }
}

void Output::Impl::FailSdl(std::string_view operation) {
    if (error.empty()) {
        error = SdlError(operation);
    }
}

bool Output::Impl::MakeCurrent(SDL_GLContext context, std::string_view operation) {
    if (SDL_GL_GetCurrentContext() == context || SDL_GL_MakeCurrent(window.get(), context)) {
        return true;
    }
    FailSdl(operation);
    return false;
}

Output::Output(std::unique_ptr<Impl> state) : impl(std::move(state)) {}
Output::~Output() = default;

std::unique_ptr<Output> Output::Open(bool fullscreen, bool embedded, float volume, std::string& error) {
    if (Impl::active != nullptr) {
        error = "Libretro output is already active on this thread";
        return {};
    }
    auto state = std::make_unique<Impl>();
    if (!SDL_InitSubSystem(SdlSubsystems)) {
        error = SdlError("Could not initialize Libretro video, audio and input");
        return {};
    }
    state->initialized = true;
    state->volume = std::isfinite(volume) ? std::clamp(volume, 0.0f, 1.0f) : 1.0f;

    SDL_GL_ResetAttributes();
    if (!SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 4) ||
        !SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 5) ||
        !SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_CORE) ||
        !SDL_GL_SetAttribute(SDL_GL_DOUBLEBUFFER, 1)) {
        error = SdlError("Could not request an OpenGL 4.5 core context");
        return {};
    }
    state->window.reset(SDL_CreateWindow("Eglantine", 1280, 720,
                                         GpuiEmbed::CreateFlags(embedded) | SDL_WINDOW_OPENGL));
    if (!state->window) {
        error = SdlError("Could not create the Libretro window");
        return {};
    }
    if (!embedded && fullscreen && !SDL_SetWindowFullscreen(state->window.get(), true)) {
        error = SdlError("Could not enter fullscreen for Libretro");
        return {};
    }
    state->presentation_context = SDL_GL_CreateContext(state->window.get());
    if (!state->presentation_context) {
        error = SdlError("Could not create the Libretro OpenGL 4.5 presentation context");
        return {};
    }
    // The session scheduler paces the core. Swap interval is optional on some window systems.
    SDL_GL_SetSwapInterval(0);

    if (!SDL_GL_SetAttribute(SDL_GL_SHARE_WITH_CURRENT_CONTEXT, 1)) {
        error = SdlError("Could not request shared Libretro OpenGL contexts");
        return {};
    }
    state->core_context = SDL_GL_CreateContext(state->window.get());
    const auto shared_context_error = state->core_context
                                          ? std::string{}
                                          : SdlError("Could not create a shared Libretro OpenGL context");
    SDL_GL_SetAttribute(SDL_GL_SHARE_WITH_CURRENT_CONTEXT, 0);
    if (!state->core_context) {
        error = shared_context_error;
        return {};
    }
    if (!gladLoadGLLoader(LoadGlFunction) || !GLAD_GL_VERSION_4_5) {
        error = "Libretro gameplay requires an OpenGL 4.5 core context";
        return {};
    }
    GLint limit{};
    glGetIntegerv(GL_MAX_TEXTURE_SIZE, &limit);
    state->max_texture = std::min(MaxFrameDimension, static_cast<unsigned>(std::max(0, limit)));
    if (!WithinLimits(state->width, state->height, state->max_texture)) {
        error = "The OpenGL device cannot allocate the initial Libretro framebuffer";
        return {};
    }

    int count{};
    std::unique_ptr<SDL_JoystickID, decltype(&SDL_free)> ids{SDL_GetGamepads(&count), SDL_free};
    for (int index = 0; ids && index < count; ++index) {
        state->AddPad(ids.get()[index]);
    }
    Impl::active = state.get();
    return std::unique_ptr<Output>(new Output(std::move(state)));
}

SDL_Window* Output::Window() const {
    return impl->window.get();
}

std::string_view Output::Error() const {
    return impl->error;
}

bool Output::SupportsSharedHardwareContext() const {
    return impl->core_context != nullptr && impl->presentation_context != nullptr;
}

bool Output::Impl::AllocateHardware(unsigned new_width, unsigned new_height) {
    if (!MakeCurrent(core_context, "Could not activate the Libretro core context")) {
        return false;
    }
    if (!render_fbo) {
        glCreateFramebuffers(1, &render_fbo);
    }
    GLuint color{};
    GLuint depth_buffer{};
    glCreateTextures(GL_TEXTURE_2D, 1, &color);
    glTextureStorage2D(color, 1, GL_RGBA8, static_cast<GLsizei>(new_width),
                       static_cast<GLsizei>(new_height));
    const GLenum attachment = stencil ? GL_DEPTH_STENCIL_ATTACHMENT : GL_DEPTH_ATTACHMENT;
    if (depth) {
        glCreateRenderbuffers(1, &depth_buffer);
        glNamedRenderbufferStorage(depth_buffer, stencil ? GL_DEPTH24_STENCIL8 : GL_DEPTH_COMPONENT24,
                                   static_cast<GLsizei>(new_width), static_cast<GLsizei>(new_height));
    }
    glNamedFramebufferTexture(render_fbo, GL_COLOR_ATTACHMENT0, color, 0);
    glNamedFramebufferRenderbuffer(render_fbo, attachment, GL_RENDERBUFFER, depth_buffer);
    if (!render_fbo || !color || (depth && !depth_buffer) ||
        glCheckNamedFramebufferStatus(render_fbo, GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
        glNamedFramebufferTexture(render_fbo, GL_COLOR_ATTACHMENT0, render_color, 0);
        glNamedFramebufferRenderbuffer(render_fbo, attachment, GL_RENDERBUFFER, render_depth);
        glDeleteTextures(1, &color);
        glDeleteRenderbuffers(1, &depth_buffer);
        error = "Could not allocate the Libretro hardware framebuffer";
        return false;
    }
    glDeleteTextures(1, &render_color);
    glDeleteRenderbuffers(1, &render_depth);
    render_color = color;
    render_depth = depth_buffer;
    return true;
}

std::uintptr_t RETRO_CALLCONV Output::Impl::Framebuffer() {
    return active ? active->render_fbo : 0;
}

retro_proc_address_t RETRO_CALLCONV Output::Impl::ProcAddress(const char* name) {
    return reinterpret_cast<retro_proc_address_t>(SDL_GL_GetProcAddress(name));
}

bool Output::ConfigureHardware(retro_hw_render_callback& callback) {
    if ((callback.context_type != RETRO_HW_CONTEXT_OPENGL_CORE &&
         callback.context_type != RETRO_HW_CONTEXT_OPENGL) ||
        callback.version_major > 4 || (callback.version_major == 4 && callback.version_minor > 5)) {
        return false;
    }
    impl->depth = callback.depth;
    impl->stencil = callback.depth && callback.stencil;
    impl->bottom_left = callback.bottom_left_origin;
    if (!impl->AllocateHardware(impl->width, impl->height)) {
        return false;
    }
    callback.get_current_framebuffer = Impl::Framebuffer;
    callback.get_proc_address = Impl::ProcAddress;
    return true;
}

bool Output::SetGeometry(unsigned max_width, unsigned max_height, float aspect_ratio,
                         std::string& error) {
    if (!WithinLimits(max_width, max_height, impl->max_texture)) {
        error = "The Libretro core requested framebuffer dimensions outside the supported range";
        return false;
    }
    if (impl->render_fbo &&
        (max_width > impl->width || max_height > impl->height)) {
        const auto new_width = std::max(impl->width, max_width);
        const auto new_height = std::max(impl->height, max_height);
        if (!WithinLimits(new_width, new_height, impl->max_texture)) {
            error = "The Libretro core requested framebuffer dimensions outside the supported range";
            return false;
        }
        if (!impl->AllocateHardware(new_width, new_height)) {
            error = impl->error;
            return false;
        }
        impl->width = new_width;
        impl->height = new_height;
    } else if (!impl->render_fbo) {
        impl->width = max_width;
        impl->height = max_height;
    }
    impl->aspect = std::isfinite(aspect_ratio) && aspect_ratio > 0.0f ? aspect_ratio : 0.0f;
    return true;
}

double Output::Impl::AspectRatio() const {
    return aspect > 0.0f ? static_cast<double>(aspect)
                         : static_cast<double>(std::max(1u, frame_width)) / std::max(1u, frame_height);
}

bool Output::Impl::Upload(const void* data, unsigned new_width, unsigned new_height, std::size_t pitch) {
    const auto layout = Layout(pixel_format);
    if (pitch < static_cast<std::size_t>(new_width) * layout.bytes || pitch % layout.bytes != 0 ||
        pitch / layout.bytes > MaxFrameDimension) {
        error = "The Libretro core submitted a frame with an invalid row pitch";
        return false;
    }
    if (!software_texture || new_width != software_width || new_height != software_height) {
        glDeleteTextures(1, &software_texture);
        glCreateTextures(GL_TEXTURE_2D, 1, &software_texture);
        glTextureStorage2D(software_texture, 1, GL_RGBA8, static_cast<GLsizei>(new_width),
                           static_cast<GLsizei>(new_height));
        software_width = new_width;
        software_height = new_height;
        present_texture = 0;
    }
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glPixelStorei(GL_UNPACK_ROW_LENGTH, static_cast<GLint>(pitch / layout.bytes));
    glTextureSubImage2D(software_texture, 0, 0, 0, static_cast<GLsizei>(new_width),
                        static_cast<GLsizei>(new_height), layout.format, layout.type, data);
    return true;
}

void Output::Impl::PresentTexture(GLuint texture, unsigned new_width, unsigned new_height,
                                  bool source_bottom_left) {
    int window_width{};
    int window_height{};
    if (!SDL_GetWindowSizeInPixels(window.get(), &window_width, &window_height)) {
        FailSdl("Could not read the Libretro viewport size");
        return;
    }
    if (window_width <= 0 || window_height <= 0) {
        return;
    }
    if (!present_fbo) {
        glCreateFramebuffers(1, &present_fbo);
    }
    if (!present_fbo) {
        error = "Could not create the Libretro presentation framebuffer";
        return;
    }
    if (texture != present_texture) {
        glNamedFramebufferTexture(present_fbo, GL_COLOR_ATTACHMENT0, texture, 0);
        if (glCheckNamedFramebufferStatus(present_fbo, GL_READ_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
            error = "The Libretro presentation framebuffer is incomplete";
            return;
        }
        present_texture = texture;
    }
    const auto visible = Letterbox(window_width, window_height, AspectRatio());
    constexpr GLfloat Black[]{0.0f, 0.0f, 0.0f, 1.0f};
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
    glClearBufferfv(GL_COLOR, 0, Black);
    const auto source_width = static_cast<GLint>(new_width);
    const auto source_height = static_cast<GLint>(new_height);
    glBlitNamedFramebuffer(present_fbo, 0, 0, source_bottom_left ? 0 : source_height, source_width,
                           source_bottom_left ? source_height : 0, visible.x, visible.y,
                           visible.x + visible.width, visible.y + visible.height, GL_COLOR_BUFFER_BIT,
                           GL_LINEAR);
    if (!SDL_GL_SwapWindow(window.get())) {
        FailSdl("Could not present the Libretro frame");
    }
}

void Output::Present(const void* data, unsigned frame_width, unsigned frame_height, std::size_t pitch) {
    auto& state = *impl;
    if (data == nullptr || !state.error.empty()) {
        return;
    }
    const bool hardware = data == RETRO_HW_FRAME_BUFFER_VALID;
    if (!WithinLimits(frame_width, frame_height, state.max_texture) ||
        (hardware && (!state.render_color || frame_width > state.width || frame_height > state.height))) {
        state.error = "The Libretro core submitted a frame outside its supported framebuffer dimensions";
        return;
    }
    if (!state.MakeCurrent(state.core_context, "Could not activate the Libretro core context")) {
        return;
    }
    state.frame_width = frame_width;
    state.frame_height = frame_height;

    const GLsync rendered = hardware ? glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0) : nullptr;
    if (hardware) {
        if (!rendered) {
            state.error = "Could not synchronize the Libretro hardware frame";
            return;
        }
        glFlush();
    }
    if (!state.MakeCurrent(state.presentation_context, "Could not activate the Libretro viewport context")) {
        if (rendered) {
            glDeleteSync(rendered);
        }
        state.MakeCurrent(state.core_context, "Could not restore the Libretro core context");
        return;
    }

    GLsync presented{};
    if (hardware) {
        glWaitSync(rendered, 0, GL_TIMEOUT_IGNORED);
        glDeleteSync(rendered);
        state.PresentTexture(state.render_color, frame_width, frame_height, state.bottom_left);
        presented = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
        if (presented) {
            glFlush();
        } else {
            glFinish();
        }
    } else if (state.Upload(data, frame_width, frame_height, pitch)) {
        state.PresentTexture(state.software_texture, frame_width, frame_height, false);
    }
    if (state.MakeCurrent(state.core_context, "Could not restore the Libretro core context") &&
        presented) {
        glWaitSync(presented, 0, GL_TIMEOUT_IGNORED);
        glDeleteSync(presented);
    }
}

bool Output::SetPixelFormat(retro_pixel_format format) {
    if (Layout(format).bytes == 0) {
        return false;
    }
    impl->pixel_format = format;
    return true;
}

bool Output::StartAudio(double sample_rate, std::string& error) {
    if (!std::isfinite(sample_rate) || sample_rate < 8000.0 || sample_rate > 192000.0) {
        error = "The Libretro core requested an unsupported audio sample rate";
        return false;
    }
    const auto rate = static_cast<int>(std::lround(sample_rate));
    if (impl->audio && impl->audio_rate == rate) {
        return true;
    }
    const SDL_AudioSpec spec{.format = SDL_AUDIO_S16, .channels = 2, .freq = rate};
    SdlAudio stream{SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, nullptr, nullptr),
                    SDL_DestroyAudioStream};
    if (!stream || !SDL_SetAudioStreamGain(stream.get(), impl->volume) ||
        (!impl->paused && !SDL_ResumeAudioStreamDevice(stream.get()))) {
        error = SdlError("Could not open Libretro audio");
        return false;
    }
    impl->audio = std::move(stream);
    impl->audio_rate = rate;
    return true;
}

void Output::SetPaused(bool paused) {
    if (impl->paused == paused) {
        return;
    }
    impl->paused = paused;
    if (impl->audio) {
        const auto stream = impl->audio.get();
        const bool success = paused ? SDL_PauseAudioStreamDevice(stream) && SDL_ClearAudioStream(stream)
                                    : SDL_ResumeAudioStreamDevice(stream);
        if (!success) {
            impl->FailSdl("Could not change Libretro audio playback state");
        }
    }
}

std::size_t Output::Audio(const std::int16_t* samples, std::size_t frames) {
    if (!impl->audio || impl->paused || !samples || frames == 0) {
        return frames;
    }
    auto* stream = impl->audio.get();
    const auto queued = SDL_GetAudioStreamQueued(stream);
    if (queued < 0) {
        impl->FailSdl("Could not check the Libretro audio queue");
        return frames;
    }
    const auto available = std::max(0, impl->audio_rate * S16StereoFrameBytes / 10 - queued);
    const auto accepted = std::min(frames, static_cast<std::size_t>(available / S16StereoFrameBytes));
    if (accepted > 0 &&
        !SDL_PutAudioStreamData(stream, samples, static_cast<int>(accepted) * S16StereoFrameBytes)) {
        impl->FailSdl("Could not queue Libretro audio");
    }
    return frames;
}

void Output::Impl::AddPad(SDL_JoystickID id) {
    if (std::ranges::find(pads, id, &Pad::id) != pads.end()) {
        return;
    }
    const auto slot = std::ranges::find(pads, nullptr, &Pad::handle);
    if (slot != pads.end()) {
        if (auto* pad = SDL_OpenGamepad(id)) {
            *slot = Pad{.id = id, .handle = pad};
        }
    }
}

void Output::Event(const SDL_Event& event) {
    if (event.type == SDL_EVENT_GAMEPAD_ADDED) {
        impl->AddPad(event.gdevice.which);
    } else if (event.type == SDL_EVENT_GAMEPAD_REMOVED) {
        const auto slot = std::ranges::find(impl->pads, event.gdevice.which, &Impl::Pad::id);
        if (slot != impl->pads.end() && slot->handle) {
            SDL_CloseGamepad(slot->handle);
            *slot = {};
        }
    }
}

void Output::Impl::ReadPointer() {
    pointer_pressed = false;
    pointer_offscreen = true;
    if (SDL_GetMouseFocus() != window.get()) {
        return;
    }
    int window_width{};
    int window_height{};
    if (!SDL_GetWindowSize(window.get(), &window_width, &window_height) ||
        window_width <= 0 || window_height <= 0) {
        return;
    }
    const auto visible = Letterbox(window_width, window_height, AspectRatio());
    float x{};
    float y{};
    const auto buttons = SDL_GetMouseState(&x, &y);
    const double normalized_x = (x - visible.x) / visible.width;
    const double normalized_y = (y - visible.y) / visible.height;
    pointer_offscreen = normalized_x < 0.0 || normalized_x >= 1.0 ||
                        normalized_y < 0.0 || normalized_y >= 1.0;
    const auto position = [](double value) {
        return static_cast<std::int16_t>(std::lround(std::clamp(value * 2.0 - 1.0, -1.0, 1.0) * 32767.0));
    };
    pointer_x = position(normalized_x);
    pointer_y = position(normalized_y);
    pointer_pressed = !pointer_offscreen && (buttons & SDL_BUTTON_LMASK) != 0;
}

void Output::PollInput() {
    const auto focus = !impl->paused && GpuiEmbed::HasFocus(impl->window.get());
    const auto keys = focus ? SDL_GetKeyboardState(nullptr) : nullptr;
    for (std::size_t port = 0; port < impl->pads.size(); ++port) {
        auto& pad = impl->pads[port];
        pad.buttons = 0;
        pad.axes.fill(0);
        if (!focus) {
            continue;
        }
        for (std::size_t id = 0; id < Buttons.size(); ++id) {
            const auto mapping = Buttons[id];
            const bool keyboard_pressed = port == 0 && keys && keys[mapping.key];
            const bool gamepad_pressed = pad.handle && mapping.button != SDL_GAMEPAD_BUTTON_INVALID &&
                                         SDL_GetGamepadButton(pad.handle, mapping.button);
            if (keyboard_pressed || gamepad_pressed) {
                pad.buttons |= static_cast<std::uint16_t>(1u << id);
            }
        }
        if (!pad.handle) {
            continue;
        }
        for (std::size_t axis = 0; axis < StickAxes.size(); ++axis) {
            pad.axes[axis] = SDL_GetGamepadAxis(pad.handle, StickAxes[axis]);
        }
        if (SDL_GetGamepadAxis(pad.handle, SDL_GAMEPAD_AXIS_LEFT_TRIGGER) > TriggerThreshold) {
            pad.buttons |= 1u << RETRO_DEVICE_ID_JOYPAD_L2;
        }
        if (SDL_GetGamepadAxis(pad.handle, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER) > TriggerThreshold) {
            pad.buttons |= 1u << RETRO_DEVICE_ID_JOYPAD_R2;
        }
    }
    if (focus) {
        impl->ReadPointer();
    } else {
        impl->pointer_pressed = false;
        impl->pointer_offscreen = true;
    }
}

std::int16_t Output::InputState(unsigned port, unsigned device, unsigned index, unsigned id) {
    if (port >= impl->pads.size()) {
        return 0;
    }
    const auto& pad = impl->pads[port];
    switch (device & RETRO_DEVICE_MASK) {
    case RETRO_DEVICE_JOYPAD:
        if (id == RETRO_DEVICE_ID_JOYPAD_MASK) {
            return static_cast<std::int16_t>(pad.buttons);
        }
        return id < Buttons.size() && (pad.buttons & (1u << id)) != 0;
    case RETRO_DEVICE_ANALOG:
        if (index <= RETRO_DEVICE_INDEX_ANALOG_RIGHT && id <= RETRO_DEVICE_ID_ANALOG_Y) {
            return pad.axes[index * 2 + id];
        }
        return 0;
    case RETRO_DEVICE_POINTER:
        if (port == 0 && index == 0) {
            switch (id) {
            case RETRO_DEVICE_ID_POINTER_X:
                return impl->pointer_x;
            case RETRO_DEVICE_ID_POINTER_Y:
                return impl->pointer_y;
            case RETRO_DEVICE_ID_POINTER_IS_OFFSCREEN:
                return impl->pointer_offscreen;
            case RETRO_DEVICE_ID_POINTER_PRESSED:
            case RETRO_DEVICE_ID_POINTER_COUNT:
                return impl->pointer_pressed;
            }
        }
        return 0;
    default:
        return 0;
    }
}

} // namespace DesktopLibretro
