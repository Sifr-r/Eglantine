// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include "yuzu_cmd/handheld_session.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <fmt/format.h>

#include "common/fs/atomic_file.h"
#include "common/fs/file.h"
#include "common/fs/fs_util.h"
#include "common/logging.h"
#include "emulation/ctr/emulator.h"
#include "emulation/ds/emulator.h"
#include "yuzu_cmd/gpui_session.h"

namespace DesktopHandheld {
namespace {

using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;

constexpr std::uint64_t MaxDsRomSize = Emulation::Ds::MaxRomBytes;
constexpr std::uint64_t Max3dsImageSize = 128ULL * 1024ULL * 1024ULL;
constexpr auto SaveFlushInterval = 3s;
constexpr int FastForwardMultiplier = 2;
constexpr int StickDeadzone = 4096;
constexpr std::int16_t MaxCirclePadAxis = 156;

std::string ComputeFnv1a64Hex(std::span<const std::uint8_t> bytes) {
    constexpr std::uint64_t FnvOffsetBasis = 14695981039346656037ULL;
    constexpr std::uint64_t FnvPrime = 1099511628211ULL;
    std::uint64_t hash = FnvOffsetBasis;
    for (const std::uint8_t byte : bytes) {
        hash ^= static_cast<std::uint64_t>(byte);
        hash *= FnvPrime;
    }
    return fmt::format("{:016x}", hash);
}

constexpr std::array<GpuiHost::ButtonBinding, 12> kDsBindings{{
    {SDL_SCANCODE_X, SDL_GAMEPAD_BUTTON_EAST, Emulation::Ds::KeyA},
    {SDL_SCANCODE_Z, SDL_GAMEPAD_BUTTON_SOUTH, Emulation::Ds::KeyB},
    {SDL_SCANCODE_A, SDL_GAMEPAD_BUTTON_WEST, Emulation::Ds::KeyY},
    {SDL_SCANCODE_S, SDL_GAMEPAD_BUTTON_NORTH, Emulation::Ds::KeyX},
    {SDL_SCANCODE_Q, SDL_GAMEPAD_BUTTON_LEFT_SHOULDER, Emulation::Ds::KeyL},
    {SDL_SCANCODE_W, SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER, Emulation::Ds::KeyR},
    {SDL_SCANCODE_RETURN, SDL_GAMEPAD_BUTTON_START, Emulation::Ds::KeyStart},
    {SDL_SCANCODE_BACKSPACE, SDL_GAMEPAD_BUTTON_BACK, Emulation::Ds::KeySelect},
    {SDL_SCANCODE_RIGHT, SDL_GAMEPAD_BUTTON_DPAD_RIGHT, Emulation::Ds::KeyRight},
    {SDL_SCANCODE_LEFT, SDL_GAMEPAD_BUTTON_DPAD_LEFT, Emulation::Ds::KeyLeft},
    {SDL_SCANCODE_UP, SDL_GAMEPAD_BUTTON_DPAD_UP, Emulation::Ds::KeyUp},
    {SDL_SCANCODE_DOWN, SDL_GAMEPAD_BUTTON_DPAD_DOWN, Emulation::Ds::KeyDown},
}};

constexpr std::array<GpuiHost::ButtonBinding, 12> kCtrBindings{{
    {SDL_SCANCODE_X, SDL_GAMEPAD_BUTTON_EAST, Emulation::Ctr::KeyA},
    {SDL_SCANCODE_Z, SDL_GAMEPAD_BUTTON_SOUTH, Emulation::Ctr::KeyB},
    {SDL_SCANCODE_A, SDL_GAMEPAD_BUTTON_WEST, Emulation::Ctr::KeyY},
    {SDL_SCANCODE_S, SDL_GAMEPAD_BUTTON_NORTH, Emulation::Ctr::KeyX},
    {SDL_SCANCODE_Q, SDL_GAMEPAD_BUTTON_LEFT_SHOULDER, Emulation::Ctr::KeyL},
    {SDL_SCANCODE_W, SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER, Emulation::Ctr::KeyR},
    {SDL_SCANCODE_RETURN, SDL_GAMEPAD_BUTTON_START, Emulation::Ctr::KeyStart},
    {SDL_SCANCODE_BACKSPACE, SDL_GAMEPAD_BUTTON_BACK, Emulation::Ctr::KeySelect},
    {SDL_SCANCODE_RIGHT, SDL_GAMEPAD_BUTTON_DPAD_RIGHT, Emulation::Ctr::KeyDRight},
    {SDL_SCANCODE_LEFT, SDL_GAMEPAD_BUTTON_DPAD_LEFT, Emulation::Ctr::KeyDLeft},
    {SDL_SCANCODE_UP, SDL_GAMEPAD_BUTTON_DPAD_UP, Emulation::Ctr::KeyDUp},
    {SDL_SCANCODE_DOWN, SDL_GAMEPAD_BUTTON_DPAD_DOWN, Emulation::Ctr::KeyDDown},
}};

std::string FormatDsExecutionError(const Emulation::Ds::ExecutionError& err) {
    const std::string_view cpu_name = err.cpu == Emulation::Ds::CpuId::Arm9 ? "ARM9" : "ARM7";
    std::string_view kind_name = "unknown fault";
    switch (err.kind) {
    case Emulation::Ds::ExecutionErrorKind::None:
        kind_name = "none";
        break;
    case Emulation::Ds::ExecutionErrorKind::MemoryFault:
        kind_name = "memory fault";
        break;
    case Emulation::Ds::ExecutionErrorKind::UndefinedInstruction:
        kind_name = "undefined instruction";
        break;
    case Emulation::Ds::ExecutionErrorKind::UnpredictableInstruction:
        kind_name = "unpredictable instruction";
        break;
    case Emulation::Ds::ExecutionErrorKind::DecodeError:
        kind_name = "decode error";
        break;
    case Emulation::Ds::ExecutionErrorKind::NoExecuteFault:
        kind_name = "no-execute fault";
        break;
    case Emulation::Ds::ExecutionErrorKind::Breakpoint:
        kind_name = "breakpoint";
        break;
    }
    return fmt::format("Nintendo DS {} execution stopped ({}) at PC=0x{:08X}", cpu_name, kind_name,
                       err.pc);
}

std::string FormatCtrExecutionError(const Emulation::Ctr::ExecutionError& err) {
    std::string_view kind_name = "unknown fault";
    switch (err.kind) {
    case Emulation::Ctr::ExecutionErrorKind::None:
        kind_name = "none";
        break;
    case Emulation::Ctr::ExecutionErrorKind::MemoryFault:
        kind_name = "memory fault";
        break;
    case Emulation::Ctr::ExecutionErrorKind::UndefinedInstruction:
        kind_name = "undefined instruction";
        break;
    case Emulation::Ctr::ExecutionErrorKind::UnpredictableInstruction:
        kind_name = "unpredictable instruction";
        break;
    case Emulation::Ctr::ExecutionErrorKind::DecodeError:
        kind_name = "decode error";
        break;
    case Emulation::Ctr::ExecutionErrorKind::NoExecuteFault:
        kind_name = "no-execute fault";
        break;
    case Emulation::Ctr::ExecutionErrorKind::InvalidSvc:
        kind_name = "unsupported SVC";
        break;
    case Emulation::Ctr::ExecutionErrorKind::Breakpoint:
        kind_name = "breakpoint";
        break;
    }
    return fmt::format("Nintendo 3DS ARM11 execution stopped ({}) at PC=0x{:08X}", kind_name,
                       err.pc);
}

std::int16_t ScaleGamepadAxis(Sint16 raw_value, bool invert) {
    const int value = invert ? -static_cast<int>(raw_value) : static_cast<int>(raw_value);
    if (std::abs(value) < StickDeadzone) {
        return 0;
    }
    const double normalized = std::clamp(static_cast<double>(value) / 32767.0, -1.0, 1.0);
    return static_cast<std::int16_t>(
        std::lround(normalized * static_cast<double>(MaxCirclePadAxis)));
}

} // namespace

bool IsHandheldExtension(std::string_view extension) {
    SystemKind ignored{};
    return ClassifyHandheldExtension(extension, ignored);
}

bool ClassifyHandheldExtension(std::string_view extension, SystemKind& out) {
    if (extension == "nds") {
        out = SystemKind::Ds;
        return true;
    }
    if (extension == "3dsx" || extension == "3ds" || extension == "cci" || extension == "cxi" ||
        extension == "app") {
        out = SystemKind::Nintendo3Ds;
        return true;
    }
    return false;
}

struct Session::State {
    SystemKind system_kind{SystemKind::Ds};
    std::unique_ptr<Emulation::Ds::DsEmulator> ds_emu;
    std::unique_ptr<Emulation::Ctr::CtrEmulator> ctr_emu;
    GpuiHost::HostedSdlSession host;
    GpuiHost::Sdl2dPresenter presenter;
    std::filesystem::path save_path;
    std::vector<std::uint8_t> persisted_save;
    Clock::time_point next_save{};
    bool touch_down{};
    bool fast_forward{};
    bool save_error_reported{};

    ~State();
    [[nodiscard]] std::size_t FrameWidth() const;
    [[nodiscard]] std::size_t FrameHeight() const;
    [[nodiscard]] double FrameRate() const;
    [[nodiscard]] std::span<const std::uint32_t> CombinedVideo() const;
    bool InitSdl(const LaunchOptions& options, std::string& error);
    [[nodiscard]] Emulation::Ds::InputState SampleDsInput() const;
    [[nodiscard]] Emulation::Ctr::InputState SampleCtrInput() const;
    void ReportError(std::string_view message);
    bool PersistDsSave();
    bool Render();
    void HandleRequests();
    void ResetEmulator();
};

Session::State::~State() = default;

std::size_t Session::State::FrameWidth() const {
    if (system_kind == SystemKind::Ds && ds_emu) {
        return ds_emu->Width();
    }
    if (system_kind == SystemKind::Nintendo3Ds && ctr_emu) {
        return ctr_emu->Width();
    }
    return 0u;
}

std::size_t Session::State::FrameHeight() const {
    if (system_kind == SystemKind::Ds && ds_emu) {
        return ds_emu->Height();
    }
    if (system_kind == SystemKind::Nintendo3Ds && ctr_emu) {
        return ctr_emu->Height();
    }
    return 0u;
}

double Session::State::FrameRate() const {
    if (system_kind == SystemKind::Ds && ds_emu) {
        return ds_emu->FrameRate();
    }
    if (system_kind == SystemKind::Nintendo3Ds && ctr_emu) {
        return ctr_emu->FrameRate();
    }
    return 0.0;
}

std::span<const std::uint32_t> Session::State::CombinedVideo() const {
    if (system_kind == SystemKind::Ds && ds_emu) {
        return ds_emu->CombinedVideo();
    }
    if (system_kind == SystemKind::Nintendo3Ds && ctr_emu) {
        return ctr_emu->CombinedVideo();
    }
    return {};
}

bool Session::State::InitSdl(const LaunchOptions& options, std::string& error) {
    if (!SDL_InitSubSystem(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD)) {
        error = GpuiHost::FormatSdlError("Could not initialize handheld gameplay");
        return false;
    }

    const std::string stem = Common::FS::PathToUTF8String(options.game_path.stem());
    const std::string window_title = stem.empty() ? "Eglantine" : "Eglantine — " + stem;
    const int default_width = system_kind == SystemKind::Ds ? 512 : 800;
    const int default_height = system_kind == SystemKind::Ds ? 768 : 960;

    if (!host.Window().Create(window_title, default_width, default_height, options.fullscreen,
                               host.Bridge().Gpui() != nullptr, "handheld", error)) {
        return false;
    }

    if (!presenter.Init(host.Window().Get(), SDL_PIXELFORMAT_ABGR8888, FrameWidth(), FrameHeight(),
                        false, error)) {
        error = GpuiHost::FormatSdlError("Could not create the handheld game renderer");
        return false;
    }

    host.OpenConnectedGamepads("handheld");
    return true;
}

Emulation::Ds::InputState Session::State::SampleDsInput() const {
    Emulation::Ds::InputState input{};
    if (!host.Window().HasFocus()) {
        return input;
    }

    input.buttons = GpuiHost::PollButtonMask(
        kDsBindings, SDL_GetKeyboardState(nullptr), host.Gamepads(),
        host.Bridge().Gpui() != nullptr, host.Bridge().HomeKey(), host.Bridge().HomeButton());

    if (touch_down) {
        const SDL_FRect dst = presenter.ComputeDstRect();
        if (dst.w > 0.0f && dst.h > 0.0f) {
            const float bottom_top = dst.y + dst.h * 0.5f;
            const float bottom_height = dst.h * 0.5f;
            const float mx = presenter.MouseRenderX();
            const float my = presenter.MouseRenderY();
            if (mx >= dst.x && mx < dst.x + dst.w && my >= bottom_top && my < dst.y + dst.h &&
                bottom_height > 0.0f) {
                const float u = (mx - dst.x) / dst.w;
                const float v = (my - bottom_top) / bottom_height;
                const int tx = std::clamp(
                    static_cast<int>(std::floor(u * static_cast<float>(Emulation::Ds::ScreenWidth))),
                    0, static_cast<int>(Emulation::Ds::ScreenWidth - 1u));
                const int ty = std::clamp(
                    static_cast<int>(
                        std::floor(v * static_cast<float>(Emulation::Ds::ScreenHeight))),
                    0, static_cast<int>(Emulation::Ds::ScreenHeight - 1u));
                input.touch_x = static_cast<std::uint16_t>(tx);
                input.touch_y = static_cast<std::uint16_t>(ty);
                input.touch_pressed = true;
            }
        }
    }

    return input;
}

Emulation::Ctr::InputState Session::State::SampleCtrInput() const {
    Emulation::Ctr::InputState input{};
    if (!host.Window().HasFocus()) {
        return input;
    }

    const bool* keys = SDL_GetKeyboardState(nullptr);
    input.buttons = GpuiHost::PollButtonMask(
        kCtrBindings, keys, host.Gamepads(), host.Bridge().Gpui() != nullptr,
        host.Bridge().HomeKey(), host.Bridge().HomeButton());

    // Circle Pad: keyboard IJKL (avoids overlapping A=Y, S=X, W=R) plus gamepad left analog stick.
    std::int16_t cpad_x = 0;
    std::int16_t cpad_y = 0;
    if (keys != nullptr) {
        if (keys[SDL_SCANCODE_L]) {
            cpad_x = static_cast<std::int16_t>(cpad_x + MaxCirclePadAxis);
        }
        if (keys[SDL_SCANCODE_J]) {
            cpad_x = static_cast<std::int16_t>(cpad_x - MaxCirclePadAxis);
        }
        if (keys[SDL_SCANCODE_I]) {
            cpad_y = static_cast<std::int16_t>(cpad_y + MaxCirclePadAxis);
        }
        if (keys[SDL_SCANCODE_K]) {
            cpad_y = static_cast<std::int16_t>(cpad_y - MaxCirclePadAxis);
        }
    }

    for (const auto& pad : host.Gamepads()) {
        const std::int16_t stick_x =
            ScaleGamepadAxis(SDL_GetGamepadAxis(pad.second.get(), SDL_GAMEPAD_AXIS_LEFTX), false);
        const std::int16_t stick_y =
            ScaleGamepadAxis(SDL_GetGamepadAxis(pad.second.get(), SDL_GAMEPAD_AXIS_LEFTY), true);
        if (std::abs(static_cast<int>(stick_x)) > std::abs(static_cast<int>(cpad_x))) {
            cpad_x = stick_x;
        }
        if (std::abs(static_cast<int>(stick_y)) > std::abs(static_cast<int>(cpad_y))) {
            cpad_y = stick_y;
        }
    }
    input.circle_pad_x = std::clamp<std::int16_t>(cpad_x, -MaxCirclePadAxis, MaxCirclePadAxis);
    input.circle_pad_y = std::clamp<std::int16_t>(cpad_y, -MaxCirclePadAxis, MaxCirclePadAxis);

    if (touch_down) {
        const SDL_FRect dst = presenter.ComputeDstRect();
        if (dst.w > 0.0f && dst.h > 0.0f) {
            const float tex_x = ((presenter.MouseRenderX() - dst.x) / dst.w) *
                                static_cast<float>(Emulation::Ctr::CombinedWidth);
            const float tex_y = ((presenter.MouseRenderY() - dst.y) / dst.h) *
                                static_cast<float>(Emulation::Ctr::CombinedHeight);
            constexpr float BottomOffsetX =
                static_cast<float>((Emulation::Ctr::CombinedWidth -
                                    Emulation::Ctr::BottomScreenWidth) /
                                   2u);
            constexpr float BottomStartY = static_cast<float>(Emulation::Ctr::TopScreenHeight);
            constexpr float BottomWidth = static_cast<float>(Emulation::Ctr::BottomScreenWidth);
            constexpr float BottomHeight = static_cast<float>(Emulation::Ctr::BottomScreenHeight);
            if (tex_x >= BottomOffsetX && tex_x < BottomOffsetX + BottomWidth &&
                tex_y >= BottomStartY && tex_y < BottomStartY + BottomHeight) {
                const int tx = std::clamp(static_cast<int>(std::floor(tex_x - BottomOffsetX)), 0,
                                          static_cast<int>(Emulation::Ctr::BottomScreenWidth - 1u));
                const int ty = std::clamp(static_cast<int>(std::floor(tex_y - BottomStartY)), 0,
                                          static_cast<int>(Emulation::Ctr::BottomScreenHeight - 1u));
                input.touch_x = static_cast<std::uint16_t>(tx);
                input.touch_y = static_cast<std::uint16_t>(ty);
                input.touch_pressed = true;
            }
        }
    }

    return input;
}

void Session::State::ReportError(std::string_view message) {
    host.Bridge().ReportError(message);
}

bool Session::State::PersistDsSave() {
    if (system_kind != SystemKind::Ds || !ds_emu || save_path.empty()) {
        return true;
    }
    const std::span<const std::uint8_t> current_save = ds_emu->SaveData();
    if (current_save.empty()) {
        return true;
    }
    if (current_save.size() == persisted_save.size() &&
        std::equal(current_save.begin(), current_save.end(), persisted_save.begin())) {
        return true;
    }
    std::string write_error;
    const Common::FS::AtomicWriteOptions write_options{.max_bytes = Emulation::Ds::MaxSaveBytes};
    if (!Common::FS::WriteAtomicFile(save_path, current_save, write_options, write_error)) {
        if (!std::exchange(save_error_reported, true)) {
            ReportError(write_error);
        }
        return false;
    }
    save_error_reported = false;
    persisted_save.assign(current_save.begin(), current_save.end());
    return true;
}

bool Session::State::Render() {
    if (!host.Window().Get()) {
        return true;
    }
    return presenter.Present(CombinedVideo(), FrameWidth(), FrameHeight(),
                             host.Window().IsHiddenOrMinimized());
}

void Session::State::ResetEmulator() {
    if (system_kind == SystemKind::Ds && ds_emu) {
        ds_emu->Reset();
    } else if (system_kind == SystemKind::Nintendo3Ds && ctr_emu) {
        ctr_emu->Reset();
    }
    host.Pacer().Reset();
}

void Session::State::HandleRequests() {
    host.Bridge().PollCommands({
        .on_pause =
            [this](std::string& error) {
                if (!host.Window().SetVisible(false)) {
                    error = GpuiHost::FormatSdlError("Could not hide the paused game window");
                    return false;
                }
                touch_down = false;
                (void)PersistDsSave();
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
                        error = "Could not resize the handheld game viewport";
                        return false;
                    }
                    (void)Render();
                }
                return true;
            },
        .on_extra =
            [this](const Gpui::Request& request, std::string& reply_error) {
                switch (request.command) {
                case Gpui::Command::Reset:
                    ResetEmulator();
                    (void)Render();
                    break;
                case Gpui::Command::SetFastForward:
                    fast_forward = request.enabled;
                    break;
                case Gpui::Command::SaveState:
                case Gpui::Command::LoadState:
                    reply_error = "Save states are not supported in DS/3DS sessions yet";
                    break;
                case Gpui::Command::RewindStep:
                    reply_error = "Rewind is not supported in DS/3DS sessions";
                    break;
                case Gpui::Command::SetVideoOptions:
                    reply_error = "Video options are not supported in DS/3DS sessions";
                    break;
                case Gpui::Command::SetCheats:
                    reply_error = "Cheats are not supported in DS/3DS sessions";
                    break;
                case Gpui::Command::SwkbdSubmit:
                case Gpui::Command::SwkbdCancel:
                    reply_error = "Software keyboard is not supported in DS/3DS sessions";
                    break;
                case Gpui::Command::TasRecordToggle:
                case Gpui::Command::TasPlayToggle:
                case Gpui::Command::TasReset:
                    reply_error = "TAS is not supported in DS/3DS sessions";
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
    error.clear();

    SystemKind kind{};
    if (!ClassifyHandheldExtension(options.extension, kind)) {
        error = "Unsupported Nintendo DS / 3DS file extension";
        return nullptr;
    }

    Common::FS::IOFile file{options.game_path, Common::FS::FileAccessMode::Read};
    if (!file.IsOpen()) {
        error = "Could not open handheld game: " + Common::FS::PathToUTF8String(options.game_path);
        return nullptr;
    }

    const std::uint64_t file_size = file.GetSize();
    if (file_size == 0u) {
        error = "The handheld game image is empty";
        return nullptr;
    }
    const std::uint64_t max_size = kind == SystemKind::Ds ? MaxDsRomSize : Max3dsImageSize;
    if (file_size > max_size) {
        error = kind == SystemKind::Ds ? "The Nintendo DS ROM exceeds the 512 MiB limit"
                                       : "The Nintendo 3DS image exceeds the 128 MiB limit";
        return nullptr;
    }

    std::vector<std::uint8_t> rom(static_cast<std::size_t>(file_size));
    if (file.ReadSpan<std::uint8_t>(rom) != rom.size()) {
        error = "Could not read the complete handheld game image";
        return nullptr;
    }

    auto session_state = std::make_unique<State>();
    session_state->system_kind = kind;

    if (kind == SystemKind::Ds) {
        if (!options.save_root.empty()) {
            const std::string rom_hash = ComputeFnv1a64Hex(rom);
            session_state->save_path = options.save_root / "ds" / (rom_hash + ".sav");
            if (!Common::FS::ReadBoundedFile(session_state->save_path, session_state->persisted_save,
                                             Emulation::Ds::MaxSaveBytes, error)) {
                return nullptr;
            }
        }
        Emulation::Ds::LoadError load_err{};
        session_state->ds_emu =
            Emulation::Ds::DsEmulator::Create(rom, load_err, session_state->persisted_save);
        if (!session_state->ds_emu) {
            error = load_err.detail.empty()
                        ? "Could not load the Nintendo DS ROM"
                        : fmt::format("Could not load Nintendo DS ROM: {}", load_err.detail);
            return nullptr;
        }
    } else {
        Emulation::Ctr::LoadError load_err{};
        session_state->ctr_emu = Emulation::Ctr::CtrEmulator::Create(rom, load_err);
        if (!session_state->ctr_emu) {
            if (load_err.kind == Emulation::Ctr::LoadErrorKind::EncryptedImage) {
                error =
                    "This Nintendo 3DS image is encrypted and cannot be booted yet. Provide an "
                    "unencrypted 3DSX, CCI/3DS, or CXI image.";
            } else {
                error = load_err.detail.empty()
                            ? "Could not load the Nintendo 3DS image"
                            : fmt::format("Could not load Nintendo 3DS image: {}", load_err.detail);
            }
            return nullptr;
        }
    }

    const double frame_rate = session_state->FrameRate();
    const std::size_t frame_w = session_state->FrameWidth();
    const std::size_t frame_h = session_state->FrameHeight();
    if (!std::isfinite(frame_rate) || frame_rate < 1.0 || frame_rate > 240.0 || frame_w == 0u ||
        frame_h == 0u || frame_w > GpuiHost::Sdl2dPresenter::MaxFrameDimension ||
        frame_h > GpuiHost::Sdl2dPresenter::MaxFrameDimension) {
        error = "The handheld core returned an unsupported frame size or rate";
        return nullptr;
    }

    session_state->host.ConfigureGpui(options.gpui, options.home_key, options.home_button, true);

    if (!session_state->InitSdl(options, error)) {
        return nullptr;
    }

    session_state->host.Pacer().Configure(frame_rate);
    session_state->next_save = Clock::now() + SaveFlushInterval;
    session_state->host.Bridge().MarkRunning();

    return std::unique_ptr<Session>{new Session(std::move(session_state))};
}

SDL_AppResult Session::Iterate() {
    state->HandleRequests();
    if (state->host.Bridge().IsStopping()) {
        return state->PersistDsSave() ? SDL_APP_SUCCESS : SDL_APP_FAILURE;
    }
    state->host.UpdateHome();

    const auto now = Clock::now();
    if (state->host.Bridge().IsPaused() || !state->host.Pacer().ShouldRunFrame(now)) {
        return SDL_APP_CONTINUE;
    }

    const bool* sdl_keys = state->host.Window().HasFocus() ? SDL_GetKeyboardState(nullptr) : nullptr;
    const bool tab_ff = sdl_keys != nullptr && sdl_keys[SDL_SCANCODE_TAB];
    const int steps = (state->fast_forward || tab_ff) ? FastForwardMultiplier : 1;

    if (state->system_kind == SystemKind::Ds) {
        const Emulation::Ds::InputState input = state->SampleDsInput();
        for (int step = 0; step < steps; ++step) {
            Emulation::Ds::ExecutionError exec_err{};
            if (!state->ds_emu->RunFrame(input, exec_err)) {
                state->host.Bridge().SetFatalErrorReported(true);
                state->ReportError(FormatDsExecutionError(exec_err));
                state->host.Bridge().RequestStop();
                return SDL_APP_FAILURE;
            }
        }
    } else {
        const Emulation::Ctr::InputState input = state->SampleCtrInput();
        for (int step = 0; step < steps; ++step) {
            Emulation::Ctr::ExecutionError exec_err{};
            if (!state->ctr_emu->RunFrame(input, exec_err)) {
                state->host.Bridge().SetFatalErrorReported(true);
                state->ReportError(FormatCtrExecutionError(exec_err));
                state->host.Bridge().RequestStop();
                return SDL_APP_FAILURE;
            }
            if (state->ctr_emu->HasProcessExited()) {
                LOG_INFO(Frontend, "Nintendo 3DS guest process exited cleanly");
                state->host.Bridge().RequestStop();
                return SDL_APP_SUCCESS;
            }
        }
    }

    if (!state->Render()) {
        state->host.Bridge().SetFatalErrorReported(true);
        state->ReportError(GpuiHost::FormatSdlError("Could not present the handheld game frame"));
        return SDL_APP_FAILURE;
    }

    if (state->system_kind == SystemKind::Ds && now >= state->next_save) {
        state->next_save = now + SaveFlushInterval;
        (void)state->PersistDsSave();
    }

    return SDL_APP_CONTINUE;
}

SDL_AppResult Session::Event(const SDL_Event& event) {
    state->host.HandleCommonEvent(event, "handheld");
    const SDL_WindowID window_id = state->host.Window().Id();
    switch (event.type) {
    case SDL_EVENT_WINDOW_FOCUS_LOST:
        if (event.window.windowID == window_id) {
            state->touch_down = false;
        }
        break;
    case SDL_EVENT_MOUSE_MOTION:
        if (event.motion.windowID == window_id) {
            state->presenter.UpdateMousePosition(event.motion.x, event.motion.y);
        }
        break;
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
        if (event.button.windowID == window_id) {
            state->presenter.UpdateMousePosition(event.button.x, event.button.y);
            if (event.button.button == SDL_BUTTON_LEFT) {
                state->touch_down = true;
            }
        }
        break;
    case SDL_EVENT_MOUSE_BUTTON_UP:
        if (event.button.windowID == window_id) {
            state->presenter.UpdateMousePosition(event.button.x, event.button.y);
            if (event.button.button == SDL_BUTTON_LEFT) {
                state->touch_down = false;
            }
        }
        break;
    case SDL_EVENT_KEY_DOWN:
        if (event.key.windowID == window_id && !event.key.repeat &&
            event.key.scancode == SDL_SCANCODE_F11) {
            state->host.Window().ToggleFullscreen();
        }
        break;
    case SDL_EVENT_RENDER_DEVICE_RESET:
        if (event.render.windowID == window_id &&
            !state->presenter.RecreateTexture(state->FrameWidth(), state->FrameHeight())) {
            state->host.Bridge().SetFatalErrorReported(true);
            state->ReportError(
                GpuiHost::FormatSdlError("Could not restore the handheld game renderer"));
            return SDL_APP_FAILURE;
        }
        break;
    default:
        break;
    }

    state->host.UpdateHome();
    if (state->host.Bridge().IsStopping()) {
        return state->PersistDsSave() ? SDL_APP_SUCCESS : SDL_APP_FAILURE;
    }
    return SDL_APP_CONTINUE;
}

void Session::Finish(SDL_AppResult result) {
    state->host.Bridge().RequestStop();
    if (result == SDL_APP_FAILURE && !state->host.Bridge().FatalErrorReported() &&
        !state->save_error_reported) {
        state->ReportError("The handheld gameplay host failed");
    }
    (void)state->PersistDsSave();
    state->ds_emu.reset();
    state->ctr_emu.reset();
    state->presenter.Reset();
    state->host.Reset();
    state->host.Bridge().MarkStopped();
}

} // namespace DesktopHandheld
