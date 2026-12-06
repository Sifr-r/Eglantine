// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include "yuzu_cmd/classic_session.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include <fmt/format.h>
#include <openssl/evp.h>

#include "common/fs/file.h"
#include "common/fs/fs.h"
#include "common/fs/fs_util.h"
#include "common/hex_util.h"
#include "common/logging.h"
#include "emulation/classic/battery_save.h"
#include "emulation/classic/cartridge.h"
#include "emulation/classic/runtime.h"
#include "yuzu_cmd/gpui_session.h"

namespace DesktopClassic {
namespace {

namespace Classic = Emulation::Classic;
using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;

constexpr int AudioRate = Classic::Runtime::AudioRate;
constexpr int MaxQueuedAudio = AudioRate * 2 * static_cast<int>(sizeof(std::int16_t)) / 10;
constexpr std::size_t MaxCartridgeSize = 64 * 1024 * 1024;
constexpr std::size_t MaxStateFileSize = 4 * 1024 * 1024;
constexpr auto BatterySaveInterval = 3s;
constexpr std::uint8_t MaxSaveSlots = 9;
constexpr int FastForwardMultiplier = 4;

bool WriteAtomicState(const std::filesystem::path& path, std::span<const std::uint8_t> bytes,
                      std::string& error) {
    if (bytes.empty() || bytes.size() > MaxStateFileSize) {
        error = "Save state exceeds size limit";
        return false;
    }
    return Classic::WriteAtomicFile(path, bytes, MaxStateFileSize, error);
}

bool ReadStateFile(const std::filesystem::path& path, std::vector<std::uint8_t>& out,
                   std::string& error) {
    Common::FS::IOFile file{path, Common::FS::FileAccessMode::Read};
    if (!file.IsOpen()) {
        error = "Save state slot is empty";
        return false;
    }
    const auto size = file.GetSize();
    if (size == 0 || size > MaxStateFileSize) {
        error = "Save state file has an invalid size";
        return false;
    }
    out.resize(static_cast<std::size_t>(size));
    if (file.ReadSpan<std::uint8_t>(out) != out.size()) {
        error = "Could not read save state file";
        return false;
    }
    return true;
}

using AudioStream = std::unique_ptr<SDL_AudioStream, decltype(&SDL_DestroyAudioStream)>;

// Runtime bit order is A, B, Select, Start, Right, Left, Up, Down, R, L.
constexpr std::array<GpuiHost::ButtonBinding, 10> ButtonMappings{{
    {SDL_SCANCODE_X, SDL_GAMEPAD_BUTTON_EAST, 1u << 0},
    {SDL_SCANCODE_Z, SDL_GAMEPAD_BUTTON_SOUTH, 1u << 1},
    {SDL_SCANCODE_BACKSPACE, SDL_GAMEPAD_BUTTON_BACK, 1u << 2},
    {SDL_SCANCODE_RETURN, SDL_GAMEPAD_BUTTON_START, 1u << 3},
    {SDL_SCANCODE_RIGHT, SDL_GAMEPAD_BUTTON_DPAD_RIGHT, 1u << 4},
    {SDL_SCANCODE_LEFT, SDL_GAMEPAD_BUTTON_DPAD_LEFT, 1u << 5},
    {SDL_SCANCODE_UP, SDL_GAMEPAD_BUTTON_DPAD_UP, 1u << 6},
    {SDL_SCANCODE_DOWN, SDL_GAMEPAD_BUTTON_DPAD_DOWN, 1u << 7},
    {SDL_SCANCODE_S, SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER, 1u << 8},
    {SDL_SCANCODE_A, SDL_GAMEPAD_BUTTON_LEFT_SHOULDER, 1u << 9},
}};

std::string_view SystemName(Classic::ClassicCartridge cartridge) {
    switch (cartridge) {
    case Classic::ClassicCartridge::GameBoy:
        return "game-boy";
    case Classic::ClassicCartridge::GameBoyColor:
        return "game-boy-color";
    case Classic::ClassicCartridge::GameBoyAdvance:
        return "game-boy-advance";
    }
    return {};
}

std::string Digest(std::span<const std::uint8_t> bytes) {
    std::array<std::uint8_t, 32> digest{};
    unsigned int size{};
    if (EVP_Digest(bytes.data(), bytes.size(), digest.data(), &size, EVP_sha256(), nullptr) != 1 ||
        size != digest.size()) {
        return {};
    }
    return Common::HexToString(digest, false);
}

} // namespace

struct Session::State {
    std::unique_ptr<Classic::Runtime> runtime;
    GpuiHost::HostedSdlSession host;
    GpuiHost::Sdl2dPresenter presenter;
    AudioStream audio{nullptr, SDL_DestroyAudioStream};
    std::filesystem::path save_path;
    std::filesystem::path state_dir;
    std::string rom_hash;
    std::vector<std::uint8_t> persisted_save;
    std::vector<std::uint8_t> final_save;
    Clock::time_point next_save{};
    std::uint8_t active_slot{1};
    bool color_correction{};
    bool interframe_blending{};
    bool fast_forward{};
    bool save_error_reported{};

    ~State();
    bool InitSdl(const LaunchOptions& options, std::string& error);
    [[nodiscard]] std::uint32_t Keys() const;
    [[nodiscard]] std::filesystem::path SlotPath(std::uint8_t slot) const;
    bool SaveSlot(std::uint8_t slot, std::string& error) const;
    bool LoadSlot(std::uint8_t slot, std::string& error);
    bool ApplyCheats(const std::vector<std::string>& codes, std::string& error);
    void ReportError(std::string_view error);
    bool PersistSave(const std::vector<std::uint8_t>& current_save);
    bool FinishRuntime();
    bool Render();
    bool QueueAudio();
    void HandleRequests();
};

Session::State::~State() = default;

bool Session::State::InitSdl(const LaunchOptions& options, std::string& error) {
    if (!SDL_InitSubSystem(SDL_INIT_VIDEO | SDL_INIT_AUDIO | SDL_INIT_GAMEPAD)) {
        error = GpuiHost::FormatSdlError("Could not initialize classic gameplay");
        return false;
    }
    const auto title = Common::FS::PathToUTF8String(options.cartridge.stem());
    const std::string window_title = title.empty() ? "Eglantine" : "Eglantine — " + title;
    if (!host.Window().Create(window_title, static_cast<int>(runtime->Width() * 3),
                               static_cast<int>(runtime->Height() * 3), options.fullscreen,
                               host.Bridge().Gpui() != nullptr, "classic", error)) {
        return false;
    }
    if (!presenter.Init(host.Window().Get(), SDL_PIXELFORMAT_RGBA32, runtime->Width(),
                        runtime->Height(), true, error)) {
        error = GpuiHost::FormatSdlError("Could not create the classic game renderer");
        return false;
    }

    const SDL_AudioSpec spec{.format = SDL_AUDIO_S16, .channels = 2, .freq = AudioRate};
    audio.reset(SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, nullptr, nullptr));
    if (!audio || !SDL_SetAudioStreamGain(audio.get(), options.volume) ||
        !SDL_ResumeAudioStreamDevice(audio.get())) {
        error = GpuiHost::FormatSdlError("Could not open classic gameplay audio");
        return false;
    }

    host.OpenConnectedGamepads("classic");
    return true;
}

std::uint32_t Session::State::Keys() const {
    if (!host.Window().HasFocus()) {
        return 0;
    }
    return GpuiHost::PollButtonMask(ButtonMappings, SDL_GetKeyboardState(nullptr), host.Gamepads(),
                                    host.Bridge().Gpui() != nullptr, host.Bridge().HomeKey(),
                                    host.Bridge().HomeButton());
}

void Session::State::ReportError(std::string_view error) {
    host.Bridge().ReportError(error);
}

bool Session::State::PersistSave(const std::vector<std::uint8_t>& current_save) {
    if (current_save.empty() || current_save == persisted_save) {
        return true;
    }
    std::string error;
    if (!Classic::WriteBatterySave(save_path, current_save, error)) {
        if (!std::exchange(save_error_reported, true)) {
            ReportError(error);
        }
        return false;
    }
    save_error_reported = false;
    persisted_save = current_save;
    return true;
}

bool Session::State::FinishRuntime() {
    if (runtime) {
        final_save = runtime->Finish();
        runtime.reset();
    }
    return PersistSave(final_save);
}

bool Session::State::Render() {
    return presenter.Present(runtime->Video(), runtime->Width(), runtime->Height(),
                             host.Window().IsHiddenOrMinimized());
}

bool Session::State::QueueAudio() {
    const auto samples = runtime->Audio();
    if (samples.empty()) {
        return true;
    }
    const int queued = SDL_GetAudioStreamQueued(audio.get());
    if (queued < 0 || (queued > MaxQueuedAudio && !SDL_ClearAudioStream(audio.get()))) {
        return false;
    }
    return SDL_PutAudioStreamData(audio.get(), samples.data(), static_cast<int>(samples.size_bytes()));
}

std::filesystem::path Session::State::SlotPath(std::uint8_t slot) const {
    return state_dir / fmt::format("{}.slot{}.state", rom_hash, slot);
}

bool Session::State::SaveSlot(std::uint8_t slot, std::string& error) const {
    if (!runtime || !runtime->SupportsGbaFeatures()) {
        error = "Save states are only supported for GBA sessions";
        return false;
    }
    if (slot < 1 || slot > MaxSaveSlots) {
        error = "Save state slot must be between 1 and 9";
        return false;
    }
    std::vector<std::uint8_t> bytes;
    return runtime->SaveState(bytes, error) && WriteAtomicState(SlotPath(slot), bytes, error);
}

bool Session::State::LoadSlot(std::uint8_t slot, std::string& error) {
    if (!runtime || !runtime->SupportsGbaFeatures()) {
        error = "Save states are only supported for GBA sessions";
        return false;
    }
    if (slot < 1 || slot > MaxSaveSlots) {
        error = "Save state slot must be between 1 and 9";
        return false;
    }
    std::vector<std::uint8_t> bytes;
    return ReadStateFile(SlotPath(slot), bytes, error) && runtime->LoadState(bytes, error);
}

bool Session::State::ApplyCheats(const std::vector<std::string>& codes, std::string& error) {
    if (!runtime || !runtime->SupportsGbaFeatures()) {
        error = "Cheats are only supported for GBA sessions";
        return false;
    }
    std::vector<std::string> non_empty;
    non_empty.reserve(codes.size());
    for (const auto& code : codes) {
        if (!code.empty()) {
            non_empty.push_back(code);
        }
    }
    return runtime->SetCheats(non_empty, error);
}

void Session::State::HandleRequests() {
    host.Bridge().PollCommands({
        .on_pause =
            [this](std::string& error) {
                if (!host.Window().SetVisible(false)) {
                    error = GpuiHost::FormatSdlError("Could not hide the paused game window");
                    return false;
                }
                if (!SDL_ClearAudioStream(audio.get())) {
                    ReportError(GpuiHost::FormatSdlError("Could not clear paused classic audio"));
                }
                PersistSave(runtime->Save());
                return true;
            },
        .on_resume =
            [this](std::string& error) {
                if (!host.Window().SetVisible(true)) {
                    error = GpuiHost::FormatSdlError("Could not restore the game window");
                    return false;
                }
                host.Pacer().Reset();
                return true;
            },
        .on_set_viewport =
            [this](const GpuiIpc::Viewport& viewport, std::string& error) {
                if (host.Window().IsEmbedded()) {
                    if (!host.Window().Resize(viewport)) {
                        error = "Could not resize the classic game viewport";
                        return false;
                    }
                    (void)Render();
                }
                return true;
            },
        .on_extra =
            [this](const Gpui::Request& request, std::string& error) {
                switch (request.command) {
                case Gpui::Command::SaveState:
                    active_slot = request.slot;
                    SaveSlot(request.slot, error);
                    break;
                case Gpui::Command::LoadState:
                    active_slot = request.slot;
                    if (LoadSlot(request.slot, error)) {
                        (void)Render();
                    }
                    break;
                case Gpui::Command::SetFastForward:
                    fast_forward = request.enabled;
                    break;
                case Gpui::Command::RewindStep:
                    if (runtime->RewindFrame(error)) {
                        (void)Render();
                    }
                    break;
                case Gpui::Command::SetVideoOptions:
                    if (!runtime->SupportsGbaFeatures()) {
                        error = "Video options are only supported for GBA sessions";
                        break;
                    }
                    color_correction = request.color_correction;
                    interframe_blending = request.interframe_blending;
                    runtime->SetVideoOptions(color_correction, interframe_blending);
                    (void)Render();
                    break;
                case Gpui::Command::SetCheats:
                    ApplyCheats(request.codes, error);
                    break;
                case Gpui::Command::Reset:
                    runtime->Reset();
                    (void)Render();
                    break;
                case Gpui::Command::SwkbdSubmit:
                case Gpui::Command::SwkbdCancel:
                    error = "Software keyboard is not supported in classic sessions";
                    break;
                case Gpui::Command::TasRecordToggle:
                case Gpui::Command::TasPlayToggle:
                case Gpui::Command::TasReset:
                    error = "TAS is not supported in classic sessions";
                    break;
                default:
                    break;
                }
            },
    });
}

Session::Session(std::unique_ptr<State> state_) : state{std::move(state_)} {}
Session::~Session() = default;

std::unique_ptr<Session> Session::Open(const LaunchOptions& options, std::string& error) {
    using Common::FS::FileAccessMode;
    Common::FS::IOFile file{options.cartridge, FileAccessMode::Read};
    if (!file.IsOpen()) {
        error = "Could not open classic cartridge: " + Common::FS::PathToUTF8String(options.cartridge);
        return nullptr;
    }
    const auto size = file.GetSize();
    if (size > MaxCartridgeSize) {
        error = "The classic cartridge is too large";
        return nullptr;
    }
    const auto kind = Classic::IdentifyClassicCartridge(
        options.extension, static_cast<std::size_t>(size),
        [&file](std::span<std::uint8_t> header) { return file.ReadSpan(header); });
    if (!kind) {
        error = "The classic cartridge header or size is invalid";
        return nullptr;
    }
    std::vector<std::uint8_t> cartridge(static_cast<std::size_t>(size));
    if (!file.Seek(0) || file.ReadSpan<std::uint8_t>(cartridge) != cartridge.size()) {
        error = "Could not read the complete classic cartridge";
        return nullptr;
    }
    const auto hash = Digest(cartridge);
    if (hash.empty()) {
        error = "Could not calculate the classic cartridge save identity";
        return nullptr;
    }
    auto state = std::make_unique<State>();
    state->rom_hash = hash;
    state->save_path = options.save_root / SystemName(*kind) / (hash + ".sav");
    state->state_dir =
        (options.state_root.empty() ? options.save_root : options.state_root) / SystemName(*kind);
    if (!Classic::ReadBatterySave(state->save_path, state->persisted_save, error)) {
        return nullptr;
    }

    std::vector<std::uint8_t> bios_bytes;
    if (*kind == Classic::ClassicCartridge::GameBoyAdvance && !options.bios_path.empty()) {
        Common::FS::IOFile bios_file{options.bios_path, Common::FS::FileAccessMode::Read};
        if (bios_file.IsOpen()) {
            const auto bios_size = bios_file.GetSize();
            if (bios_size > 64 * 1024) {
                error = "The GBA BIOS file exceeds the size limit";
                return nullptr;
            }
            bios_bytes.resize(static_cast<std::size_t>(bios_size));
            if (bios_file.ReadSpan<std::uint8_t>(bios_bytes) != bios_bytes.size()) {
                error = "Could not read the GBA BIOS file";
                return nullptr;
            }
        } else if (options.bios_explicit) {
            error = "Could not open the configured GBA BIOS: " +
                    Common::FS::PathToUTF8String(options.bios_path);
            return nullptr;
        }
    }

    state->runtime =
        Classic::Runtime::Open(std::move(cartridge), state->persisted_save, error, bios_bytes);
    if (!state->runtime) {
        return nullptr;
    }
    state->color_correction = options.color_correction;
    state->interframe_blending = options.interframe_blending;
    if (state->runtime->SupportsGbaFeatures()) {
        state->runtime->SetVideoOptions(state->color_correction, state->interframe_blending);
        for (const auto& code : options.cheats) {
            std::string cheat_err;
            if (!code.empty() && !state->runtime->AddCheat(code, cheat_err)) {
                LOG_WARNING(Frontend, "Ignoring invalid GBA cheat '{}': {}", code, cheat_err);
            }
        }
    }
    const double frame_rate = state->runtime->FrameRate();
    if (!std::isfinite(frame_rate) || frame_rate < 1.0 || frame_rate > 240.0 ||
        state->runtime->Width() == 0 || state->runtime->Height() == 0 ||
        state->runtime->Width() > GpuiHost::Sdl2dPresenter::MaxFrameDimension ||
        state->runtime->Height() > GpuiHost::Sdl2dPresenter::MaxFrameDimension) {
        error = "The classic runtime returned an unsupported frame size or rate";
        return nullptr;
    }
    state->host.ConfigureGpui(options.gpui, options.home_key, options.home_button, true);
    if (!state->InitSdl(options, error)) {
        return nullptr;
    }
    state->host.Pacer().Configure(frame_rate);
    state->next_save = Clock::now() + BatterySaveInterval;
    state->host.Bridge().MarkRunning();
    return std::unique_ptr<Session>{new Session(std::move(state))};
}

SDL_AppResult Session::Iterate() {
    state->HandleRequests();
    if (state->host.Bridge().IsStopping()) {
        return state->FinishRuntime() ? SDL_APP_SUCCESS : SDL_APP_FAILURE;
    }
    state->host.UpdateHome();
    const auto now = Clock::now();
    if (state->host.Bridge().IsPaused() || !state->host.Pacer().ShouldRunFrame(now)) {
        return SDL_APP_CONTINUE;
    }
    const bool* sdl_keys = state->host.Window().HasFocus() ? SDL_GetKeyboardState(nullptr) : nullptr;
    const bool rewind_held = sdl_keys && sdl_keys[SDL_SCANCODE_F8] &&
                             state->runtime->SupportsGbaFeatures();
    if (rewind_held) {
        std::string rewind_err;
        if (state->runtime->RewindFrame(rewind_err)) {
            if (!state->Render()) {
                state->host.Bridge().SetFatalErrorReported(true);
                state->ReportError(
                    GpuiHost::FormatSdlError("Could not present the rewound classic game frame"));
                return SDL_APP_FAILURE;
            }
        }
        return SDL_APP_CONTINUE;
    }
    const bool tab_ff = sdl_keys && sdl_keys[SDL_SCANCODE_TAB];
    const int steps = (state->fast_forward || tab_ff) ? FastForwardMultiplier : 1;
    const auto input_keys = state->Keys();
    for (int step = 0; step < steps; ++step) {
        state->runtime->RunFrame(input_keys);
        if (step == 0 || SDL_GetAudioStreamQueued(state->audio.get()) <= MaxQueuedAudio) {
            if (!state->QueueAudio()) {
                state->host.Bridge().SetFatalErrorReported(true);
                state->ReportError(GpuiHost::FormatSdlError("Could not queue classic game audio"));
                return SDL_APP_FAILURE;
            }
        }
    }
    if (!state->Render()) {
        state->host.Bridge().SetFatalErrorReported(true);
        state->ReportError(GpuiHost::FormatSdlError("Could not present the classic game frame"));
        return SDL_APP_FAILURE;
    }
    if (now >= state->next_save) {
        state->next_save = now + BatterySaveInterval;
        state->PersistSave(state->runtime->Save());
    }
    return SDL_APP_CONTINUE;
}

SDL_AppResult Session::Event(const SDL_Event& event) {
    state->host.HandleCommonEvent(event, "classic");
    const SDL_WindowID window_id = state->host.Window().Id();
    if (event.type == SDL_EVENT_KEY_DOWN && event.key.windowID == window_id && !event.key.repeat &&
        (!state->host.Bridge().Gpui() || event.key.scancode != state->host.Bridge().HomeKey()) &&
        (state->host.Bridge().Gpui() || event.key.scancode != SDL_SCANCODE_ESCAPE) &&
        state->runtime && state->runtime->SupportsGbaFeatures()) {
        std::string action_err;
        switch (event.key.scancode) {
        case SDL_SCANCODE_F1:
            if (!state->SaveSlot(state->active_slot, action_err)) {
                LOG_WARNING(Frontend, "GBA save state failed: {}", action_err);
            }
            break;
        case SDL_SCANCODE_F2:
            if (!state->LoadSlot(state->active_slot, action_err)) {
                LOG_WARNING(Frontend, "GBA load state failed: {}", action_err);
            }
            break;
        case SDL_SCANCODE_F3:
            state->active_slot = (state->active_slot % MaxSaveSlots) + 1;
            break;
        case SDL_SCANCODE_F5:
            state->color_correction = !state->color_correction;
            state->runtime->SetVideoOptions(state->color_correction, state->interframe_blending);
            break;
        case SDL_SCANCODE_F6:
            state->interframe_blending = !state->interframe_blending;
            state->runtime->SetVideoOptions(state->color_correction, state->interframe_blending);
            break;
        case SDL_SCANCODE_F7:
            state->fast_forward = !state->fast_forward;
            break;
        case SDL_SCANCODE_F9:
            state->runtime->Reset();
            break;
        default:
            break;
        }
    } else if (event.type == SDL_EVENT_RENDER_DEVICE_RESET && event.render.windowID == window_id &&
               !state->presenter.RecreateTexture(state->runtime->Width(),
                                                 state->runtime->Height())) {
        state->host.Bridge().SetFatalErrorReported(true);
        state->ReportError(GpuiHost::FormatSdlError("Could not restore the classic game renderer"));
        return SDL_APP_FAILURE;
    }
    state->host.UpdateHome();
    if (state->host.Bridge().IsStopping()) {
        return state->FinishRuntime() ? SDL_APP_SUCCESS : SDL_APP_FAILURE;
    }
    return SDL_APP_CONTINUE;
}

void Session::Finish(SDL_AppResult result) {
    state->host.Bridge().RequestStop();
    if (result == SDL_APP_FAILURE && !state->host.Bridge().FatalErrorReported() &&
        !state->save_error_reported) {
        state->ReportError("The classic gameplay host failed");
    }
    state->FinishRuntime();
    state->host.Bridge().MarkStopped();
}

} // namespace DesktopClassic
