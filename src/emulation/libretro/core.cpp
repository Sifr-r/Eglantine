// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include "emulation/libretro/core.h"

#include <atomic>
#include <cmath>
#include <cstdarg>
#include <map>
#include <mutex>
#include <string_view>
#include <utility>

#include <SDL3/SDL_error.h>
#include <SDL3/SDL_loadso.h>
#include <SDL3/SDL_log.h>

namespace DesktopLibretro {
namespace {

std::string Utf8Path(const std::filesystem::path& path) {
    const auto text = path.u8string();
    return {text.begin(), text.end()};
}

std::string CorePath(const std::filesystem::path& path) {
#ifdef _WIN32
    // Some cores replace backslashes with slashes before opening content. Windows only
    // interprets a verbatim path with its original backslashes.
    const auto& native = path.native();
    constexpr std::size_t max_dos_path = 259;
    constexpr std::wstring_view unc_prefix = LR"(\\?\UNC\)";
    constexpr std::wstring_view verbatim_prefix = LR"(\\?\)";
    if (native.starts_with(unc_prefix) && native.size() - unc_prefix.size() + 2 <= max_dos_path) {
        return Utf8Path(std::filesystem::path(L"\\\\" + native.substr(unc_prefix.size())));
    }
    if (native.starts_with(verbatim_prefix) && native.size() >= 7 && native[5] == L':' &&
        native[6] == L'\\' && native.size() - verbatim_prefix.size() <= max_dos_path) {
        return Utf8Path(std::filesystem::path(native.substr(verbatim_prefix.size())));
    }
#endif
    return Utf8Path(path);
}

bool ValidGeometry(const retro_game_geometry& value) {
    return value.base_width > 0 && value.base_height > 0 && value.max_width >= value.base_width &&
           value.max_height >= value.base_height && std::isfinite(value.aspect_ratio);
}

bool ValidAvInfo(const retro_system_av_info& value) {
    return ValidGeometry(value.geometry) && std::isfinite(value.timing.fps) &&
           value.timing.fps > 0.0 && std::isfinite(value.timing.sample_rate) &&
           value.timing.sample_rate > 0.0;
}

template <typename T>
bool WriteEnvironment(void* data, T value) {
    if (!data) {
        return false;
    }
    *static_cast<T*>(data) = value;
    return true;
}

struct CoreApi {
    decltype(&retro_api_version) api_version{};
    decltype(&retro_set_environment) set_environment{};
    decltype(&retro_set_video_refresh) set_video_refresh{};
    decltype(&retro_set_audio_sample) set_audio_sample{};
    decltype(&retro_set_audio_sample_batch) set_audio_sample_batch{};
    decltype(&retro_set_input_poll) set_input_poll{};
    decltype(&retro_set_input_state) set_input_state{};
    decltype(&retro_init) init{};
    decltype(&retro_deinit) deinit{};
    decltype(&retro_get_system_info) get_system_info{};
    decltype(&retro_get_system_av_info) get_system_av_info{};
    decltype(&retro_set_controller_port_device) set_controller_port_device{};
    decltype(&retro_load_game) load_game{};
    decltype(&retro_unload_game) unload_game{};
    decltype(&retro_run) run{};
    decltype(&retro_reset) reset{};

    const char* Bind(SDL_SharedObject* library) {
        const auto bind = [library]<typename Function>(Function& function, const char* name) {
            function = reinterpret_cast<Function>(SDL_LoadFunction(library, name));
            return function != nullptr;
        };
#define BIND_RETRO(name)                                                                              \
    if (!bind(name, "retro_" #name)) {                                                                \
        return "retro_" #name;                                                                       \
    }
        BIND_RETRO(api_version)
        BIND_RETRO(set_environment)
        BIND_RETRO(set_video_refresh)
        BIND_RETRO(set_audio_sample)
        BIND_RETRO(set_audio_sample_batch)
        BIND_RETRO(set_input_poll)
        BIND_RETRO(set_input_state)
        BIND_RETRO(init)
        BIND_RETRO(deinit)
        BIND_RETRO(get_system_info)
        BIND_RETRO(get_system_av_info)
        BIND_RETRO(set_controller_port_device)
        BIND_RETRO(load_game)
        BIND_RETRO(unload_game)
        BIND_RETRO(run)
        BIND_RETRO(reset)
#undef BIND_RETRO
        return nullptr;
    }
};

} // namespace

struct Core::Impl {
    explicit Impl(CoreHost& host_) : host{host_} {}

    ~Impl() {
        if (context_started && hardware.context_destroy) {
            hardware.context_destroy();
        }
        if (loaded) {
            api.unload_game();
        }
        if (initialized) {
            api.deinit();
        }
        if (library) {
            SDL_UnloadObject(library);
        }
        if (owns_callbacks) {
            active.store(nullptr);
        }
    }

    void RememberOption(std::string_view key, std::string_view value) {
        if (key == "cemu_gpu_api") {
            value = "OpenGL";
        }
        options.try_emplace(std::string{key}, value);
    }

    bool SetLegacyOptions(const retro_variable* variable) {
        if (!variable) {
            return false;
        }
        const std::lock_guard lock{option_mutex};
        for (; variable->key && variable->value; ++variable) {
            std::string_view values{variable->value};
            const auto separator = values.find("; ");
            if (separator == std::string_view::npos) {
                continue;
            }
            values.remove_prefix(separator + 2);
            RememberOption(variable->key, values.substr(0, values.find('|')));
        }
        return true;
    }

    template <typename Definition>
    bool SetOptions(const Definition* definition) {
        if (!definition) {
            return false;
        }
        const std::lock_guard lock{option_mutex};
        for (; definition->key; ++definition) {
            const char* value = definition->default_value ? definition->default_value
                                                          : definition->values[0].value;
            if (value) {
                RememberOption(definition->key, value);
            }
        }
        return true;
    }

    bool GetOption(retro_variable* variable) {
        if (!variable || !variable->key) {
            return false;
        }
        const std::lock_guard lock{option_mutex};
        const auto option = options.find(variable->key);
        variable->value = option == options.end() ? nullptr : option->second.c_str();
        return option != options.end();
    }

    bool SetHardware(retro_hw_render_callback* requested) {
        if (!requested || context_started || !requested->context_reset ||
            (requested->context_type != RETRO_HW_CONTEXT_OPENGL &&
             requested->context_type != RETRO_HW_CONTEXT_OPENGL_CORE) ||
            !host.ConfigureHardware(*requested) || !requested->get_current_framebuffer ||
            !requested->get_proc_address) {
            hardware_rejected = true;
            return false;
        }
        hardware_rejected = false;
        hardware = *requested;
        return true;
    }

    bool SetAvInfo(const retro_system_av_info* value) {
        if (!value || !ValidAvInfo(*value)) {
            return false;
        }
        const std::lock_guard lock{av_mutex};
        av = *value;
        return true;
    }

    bool SetGeometry(const retro_game_geometry* geometry) {
        if (!geometry || geometry->base_width == 0 || geometry->base_height == 0 ||
            !std::isfinite(geometry->aspect_ratio)) {
            return false;
        }
        const std::lock_guard lock{av_mutex};
        // The geometry update ABI only changes base dimensions and aspect ratio.
        if (geometry->base_width > av.geometry.max_width ||
            geometry->base_height > av.geometry.max_height) {
            return false;
        }
        av.geometry.base_width = geometry->base_width;
        av.geometry.base_height = geometry->base_height;
        av.geometry.aspect_ratio = geometry->aspect_ratio;
        return true;
    }

    bool OnEnvironment(unsigned command, void* data) {
        switch (command) {
        case RETRO_ENVIRONMENT_GET_CAN_DUPE:
            return WriteEnvironment(data, true);
        case RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY:
        case RETRO_ENVIRONMENT_GET_CORE_ASSETS_DIRECTORY:
            return WriteEnvironment(data, system_dir.c_str());
        case RETRO_ENVIRONMENT_GET_SAVE_DIRECTORY:
            return WriteEnvironment(data, save_dir.c_str());
        case RETRO_ENVIRONMENT_GET_LIBRETRO_PATH:
            return WriteEnvironment(data, library_path.c_str());
        case RETRO_ENVIRONMENT_GET_LOG_INTERFACE:
            return WriteEnvironment(data, retro_log_callback{Log});
        case RETRO_ENVIRONMENT_GET_PREFERRED_HW_RENDER:
            return WriteEnvironment(data, static_cast<unsigned>(RETRO_HW_CONTEXT_OPENGL_CORE));
        case RETRO_ENVIRONMENT_SET_HW_SHARED_CONTEXT:
            return host.SupportsSharedHardwareContext();
        case RETRO_ENVIRONMENT_SET_HW_RENDER:
            return SetHardware(static_cast<retro_hw_render_callback*>(data));
        case RETRO_ENVIRONMENT_SET_PIXEL_FORMAT:
            return data && host.SetPixelFormat(*static_cast<const retro_pixel_format*>(data));
        case RETRO_ENVIRONMENT_GET_VARIABLE:
            return GetOption(static_cast<retro_variable*>(data));
        case RETRO_ENVIRONMENT_GET_VARIABLE_UPDATE:
            return WriteEnvironment(data, false);
        case RETRO_ENVIRONMENT_GET_CORE_OPTIONS_VERSION:
            return WriteEnvironment(data, 2u);
        case RETRO_ENVIRONMENT_SET_VARIABLES:
            return SetLegacyOptions(static_cast<const retro_variable*>(data));
        case RETRO_ENVIRONMENT_SET_CORE_OPTIONS:
            return SetOptions(static_cast<const retro_core_option_definition*>(data));
        case RETRO_ENVIRONMENT_SET_CORE_OPTIONS_INTL:
            return data && SetOptions(static_cast<const retro_core_options_intl*>(data)->us);
        case RETRO_ENVIRONMENT_SET_CORE_OPTIONS_V2:
        case RETRO_ENVIRONMENT_SET_CORE_OPTIONS_V2_INTL: {
            const auto* definitions =
                command == RETRO_ENVIRONMENT_SET_CORE_OPTIONS_V2
                    ? static_cast<const retro_core_options_v2*>(data)
                    : (data ? static_cast<const retro_core_options_v2_intl*>(data)->us : nullptr);
            if (definitions) {
                SetOptions(definitions->definitions);
            }
            return false;
        }
        case RETRO_ENVIRONMENT_GET_LANGUAGE:
            return WriteEnvironment(data, static_cast<unsigned>(RETRO_LANGUAGE_ENGLISH));
        case RETRO_ENVIRONMENT_GET_AUDIO_VIDEO_ENABLE:
            return WriteEnvironment(data, static_cast<int>(RETRO_AV_ENABLE_AUDIO | RETRO_AV_ENABLE_VIDEO));
        case RETRO_ENVIRONMENT_GET_INPUT_MAX_USERS:
            return WriteEnvironment(data, 4u);
        case RETRO_ENVIRONMENT_SET_SYSTEM_AV_INFO:
            return SetAvInfo(static_cast<const retro_system_av_info*>(data));
        case RETRO_ENVIRONMENT_SET_GEOMETRY:
            return SetGeometry(static_cast<const retro_game_geometry*>(data));
        case RETRO_ENVIRONMENT_SET_MESSAGE: {
            const auto* message = static_cast<const retro_message*>(data);
            if (!message || !message->msg) {
                return false;
            }
            SDL_Log("%s", message->msg);
            return true;
        }
        case RETRO_ENVIRONMENT_SET_INPUT_DESCRIPTORS:
        case RETRO_ENVIRONMENT_SET_CONTROLLER_INFO:
        case RETRO_ENVIRONMENT_SET_CORE_OPTIONS_DISPLAY:
            return data != nullptr;
        case RETRO_ENVIRONMENT_SHUTDOWN:
            shutdown.store(true);
            return true;
        default:
            return false;
        }
    }

    static bool RETRO_CALLCONV Environment(unsigned command, void* data) {
        auto* core = active.load();
        return core && core->OnEnvironment(command, data);
    }

    static void RETRO_CALLCONV Log(retro_log_level level, const char* format, ...) {
        if (!format) {
            return;
        }
        SDL_LogPriority priority = SDL_LOG_PRIORITY_INFO;
        switch (level) {
        case RETRO_LOG_DEBUG:
            priority = SDL_LOG_PRIORITY_DEBUG;
            break;
        case RETRO_LOG_WARN:
            priority = SDL_LOG_PRIORITY_WARN;
            break;
        case RETRO_LOG_ERROR:
            priority = SDL_LOG_PRIORITY_ERROR;
            break;
        default:
            break;
        }
        va_list args;
        va_start(args, format);
        SDL_LogMessageV(SDL_LOG_CATEGORY_APPLICATION, priority, format, args);
        va_end(args);
    }

    static void RETRO_CALLCONV Video(const void* data, unsigned width, unsigned height,
                                    std::size_t pitch) {
        if (auto* core = active.load()) {
            core->host.Present(data, width, height, pitch);
        }
    }

    static std::size_t RETRO_CALLCONV AudioBatch(const std::int16_t* samples, std::size_t frames) {
        auto* core = active.load();
        return core && samples && frames > 0 ? core->host.Audio(samples, frames) : 0;
    }

    static void RETRO_CALLCONV AudioSample(std::int16_t left, std::int16_t right) {
        const std::int16_t stereo[]{left, right};
        AudioBatch(stereo, 1);
    }

    static void RETRO_CALLCONV PollInput() {
        if (auto* core = active.load()) {
            core->host.PollInput();
        }
    }

    static std::int16_t RETRO_CALLCONV InputState(unsigned port, unsigned device, unsigned index,
                                               unsigned id) {
        auto* core = active.load();
        return core ? core->host.InputState(port, device, index, id) : 0;
    }

    static std::atomic<Impl*> active;
    CoreHost& host;
    CoreApi api;
    SDL_SharedObject* library{};
    std::string library_path;
    std::string game_path;
    std::string system_dir;
    std::string save_dir;
    std::mutex option_mutex;
    std::map<std::string, std::string, std::less<>> options;
    mutable std::mutex av_mutex;
    retro_system_av_info av{};
    retro_hw_render_callback hardware{};
    std::atomic_bool shutdown{};
    bool owns_callbacks{};
    bool initialized{};
    bool loaded{};
    bool hardware_rejected{};
    bool context_started{};
};

std::atomic<Core::Impl*> Core::Impl::active{};

Core::Core(std::unique_ptr<Impl> impl_) : impl{std::move(impl_)} {}

Core::~Core() = default;

std::unique_ptr<Core> Core::Open(const std::filesystem::path& library,
                                 const std::filesystem::path& game,
                                 const std::filesystem::path& system,
                                 const std::filesystem::path& saves, CoreHost& host,
                                 std::string& error) {
    auto state = std::make_unique<Impl>(host);
    std::error_code fs_error;
    if (!library.is_absolute() || !std::filesystem::is_regular_file(library, fs_error)) {
        error = "Libretro core library is missing or inaccessible: " + Utf8Path(library);
        return nullptr;
    }
    const auto absolute_game = std::filesystem::absolute(game, fs_error);
    if (fs_error || !std::filesystem::is_regular_file(absolute_game, fs_error)) {
        error = "Libretro game file is missing or inaccessible: " + Utf8Path(game);
        return nullptr;
    }
    if (!system.is_absolute() || !std::filesystem::is_directory(system, fs_error)) {
        error = "Libretro system directory is unavailable: " + Utf8Path(system);
        return nullptr;
    }
    if (!saves.is_absolute() || !std::filesystem::is_directory(saves, fs_error)) {
        error = "Libretro save directory is unavailable: " + Utf8Path(saves);
        return nullptr;
    }

    auto* available = static_cast<Impl*>(nullptr);
    if (!Impl::active.compare_exchange_strong(available, state.get())) {
        error = "A Libretro core is already running in this process";
        return nullptr;
    }
    state->owns_callbacks = true;
    state->library_path = CorePath(library);
    state->game_path = CorePath(absolute_game);
    state->system_dir = CorePath(system);
    state->save_dir = CorePath(saves);
    state->library = SDL_LoadObject(Utf8Path(library).c_str());
    if (!state->library) {
        error = "Could not load Libretro core " + state->library_path + ": " + SDL_GetError();
        return nullptr;
    }
    auto& api = state->api;
    if (const char* missing = api.Bind(state->library)) {
        error = "Libretro core " + state->library_path + " is missing required entry point " + missing;
        return nullptr;
    }
    const unsigned version = api.api_version();
    if (version != RETRO_API_VERSION) {
        error = "Unsupported Libretro ABI version " + std::to_string(version) + ": " +
                state->library_path;
        return nullptr;
    }

    api.set_environment(Impl::Environment);
    api.set_video_refresh(Impl::Video);
    api.set_audio_sample(Impl::AudioSample);
    api.set_audio_sample_batch(Impl::AudioBatch);
    api.set_input_poll(Impl::PollInput);
    api.set_input_state(Impl::InputState);
    api.init();
    state->initialized = true;
    retro_system_info info{};
    api.get_system_info(&info);
    const std::string_view core_name = info.library_name ? info.library_name : "Libretro core";
    if (!info.need_fullpath) {
        error = std::string{core_name} + " requires loading the entire game into memory";
        return nullptr;
    }

    api.set_controller_port_device(0, RETRO_DEVICE_JOYPAD);
    const retro_game_info content{.path = state->game_path.c_str(), .data = nullptr, .size = 0, .meta = nullptr};
    if (!api.load_game(&content)) {
        error = std::string{core_name} +
                (state->hardware_rejected ? " could not negotiate its OpenGL context for "
                                          : " could not load ") +
                state->game_path;
        return nullptr;
    }
    state->loaded = true;
    retro_system_av_info av{};
    api.get_system_av_info(&av);
    if (!state->SetAvInfo(&av)) {
        error = std::string{core_name} + " returned invalid audio/video geometry or timing";
        return nullptr;
    }
    if (state->hardware.context_reset) {
        state->context_started = true;
        state->hardware.context_reset();
    }
    if (state->shutdown.load()) {
        error = std::string{core_name} + " stopped while initializing " + state->game_path;
        return nullptr;
    }
    return std::unique_ptr<Core>{new Core(std::move(state))};
}

retro_system_av_info Core::AvInfo() const {
    const std::lock_guard lock{impl->av_mutex};
    return impl->av;
}

bool Core::RunFrame() {
    if (!impl->shutdown.load()) {
        impl->api.run();
    }
    return !impl->shutdown.load();
}

void Core::Reset() {
    if (!impl->shutdown.load()) {
        impl->api.reset();
    }
}

} // namespace DesktopLibretro
