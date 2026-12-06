// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// SPDX-FileCopyrightText: 2014 Citra Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <algorithm>
#include <atomic>
#include <iterator>
#include <fstream>
#include <vector>
#include <cstdlib>
#include <chrono>
#include <cctype>
#include <cstdio>
#include <csignal>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <memory>
#include <mutex>
#include <optional>
#include <regex>
#include <string>
#include "common/fs/fs_util.h"
#include "common/settings_enums.h"
#include "core/launch_params.h"
#ifdef __EMSCRIPTEN__
#include <emscripten.h>
#endif
#ifdef EGLANTINE_CORE_LIBRARY
#define SDL_MAIN_HANDLED
#else
#define SDL_MAIN_USE_CALLBACKS 1
#endif
#include <SDL3/SDL_main.h>

#include <fmt/ostream.h>
#include <nlohmann/json.hpp>

#include "common/driver_shader_cache.h"
#include "common/fs/fs_util.h"
#include "common/fs/path_util.h"
#include "common/logging.h"
#include "common/nx2_sampler.h"
#include "common/scm_rev.h"
#include "common/settings.h"
#include "common/string_util.h"
#include "core/core.h"
#include "core/core_timing.h"
#include "core/cpu_manager.h"
#include "core/crypto/key_manager.h"
#include "core/file_sys/common_funcs.h"
#include "core/file_sys/nup_writer.h"
#include "core/file_sys/registered_cache.h"
#include "core/file_sys/vfs/vfs_real.h"
#include "core/hle/service/am/applet_manager.h"
#include "core/hle/service/am/frontend/applets.h"
#include "core/hle/service/filesystem/filesystem.h"
#include "core/loader/loader.h"
#include "emulation/classic/cartridge.h"
#include "frontend_common/config.h"
#include "frontend_common/sentry_crash_reporter.h"
#include "hid_core/frontend/emulated_controller.h"
#include "hid_core/hid_core.h"
#include "input_common/drivers/keyboard.h"
#include "input_common/drivers/switch2.h"
#include "input_common/drivers/switch2_auto_pair.h"
#include "input_common/main.h"
#include "network/network.h"
#include "sdl_config.h"
#include "video_core/gpu.h"
#include "video_core/rasterizer_interface.h"
#include "video_core/renderer_base.h"
#ifdef EGLANTINE_CORE_NX2
#include "video_core/shader_warm/shader_warm_builder.h"
#endif
#ifdef EGLANTINE_CLASSIC_RUNTIME
#include "yuzu_cmd/classic_session.h"
#endif
#ifdef EGLANTINE_HANDHELD_RUNTIME
#include "yuzu_cmd/handheld_session.h"
#endif
#include "yuzu_cmd/core_dispatch.h"
#include "yuzu_cmd/emu_window/emu_window_sdl3.h"
#ifdef HAS_OPENGL
#include "yuzu_cmd/emu_window/emu_window_sdl3_gl.h"
#endif
#include "yuzu_cmd/emu_window/emu_window_sdl3_null.h"
#include "yuzu_cmd/emu_window/emu_window_sdl3_vk.h"
#include "yuzu_cmd/gpui_content.h"
#include "yuzu_cmd/gpui_controller.h"
#include "yuzu_cmd/gpui_library.h"
#include "yuzu_cmd/gpui_session.h"
#include "yuzu_cmd/hosted_sdl_session.h"
#ifdef EGLANTINE_LIBRETRO_RUNTIME
#include "yuzu_cmd/libretro_session.h"
#endif
#include "yuzu_cmd/software_keyboard_applet.h"
#include "yuzu_cmd/tas_controller.h"
#ifdef YUZU_ENABLE_MCP
#include "mcp/server.h"
#include "yuzu_cmd/mcp_host_cli.h"
#endif

#if defined(__unix__) || defined(__APPLE__)
#include <sys/resource.h>
#endif

#ifdef _WIN32
// windows.h needs to be included before shellapi.h
#include <windows.h>
#include <shellapi.h>
#include "common/windows/timer_resolution.h"
#endif

#ifdef _WIN32
extern "C" {
// tells Nvidia and AMD drivers to use the dedicated GPU by default on laptops with switchable
// graphics
__declspec(dllexport) unsigned long NvOptimusEnablement = 0x00000001;
__declspec(dllexport) int AmdPowerXpressRequestHighPerformance = 1;
}

// EDEN_NX2_CRASH_DUMP=<dir>: on an unhandled exception (a real crash; fastmem faults are handled
// before this), write <dir>/eden-crash-<pid>.dmp. A debugger changes the timing enough to hide
// some crashes, so this catches them at full speed. dbghelp.dll is loaded only then.
// Prints a code address as module+offset (resolve with llvm-symbolizer and the module's PDB).
static void PrintCodeAddress(const char* label, const void* address) {
    HMODULE module{};
    char name[MAX_PATH] = "?";
    if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                               GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           static_cast<LPCSTR>(address), &module)) {
        GetModuleFileNameA(module, name, sizeof(name));
    }
    const char* base_name = std::strrchr(name, '\\');
    std::fprintf(stderr, "  %s %p %s+%#llx\n", label, address, base_name ? base_name + 1 : name,
                 static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(address) -
                                                 reinterpret_cast<uintptr_t>(module)));
}

static LONG WINAPI WriteCrashDump(EXCEPTION_POINTERS* exception) {
    static std::atomic<bool> written{};
    const char* directory = std::getenv("EDEN_NX2_CRASH_DUMP");
    if (directory == nullptr || written.exchange(true)) {
        return EXCEPTION_CONTINUE_SEARCH;
    }
    // The faulting address and stack first: they survive even if the dump fails.
    const EXCEPTION_RECORD& record = *exception->ExceptionRecord;
    std::fprintf(stderr, "Unhandled exception %#lx on thread %lu, info %#llx %#llx\n",
                 record.ExceptionCode, GetCurrentThreadId(),
                 static_cast<unsigned long long>(record.NumberParameters > 0 ? record.ExceptionInformation[0] : 0),
                 static_cast<unsigned long long>(record.NumberParameters > 1 ? record.ExceptionInformation[1] : 0));
    PrintCodeAddress("at", record.ExceptionAddress);
    void* frames[48];
    const USHORT count = RtlCaptureStackBackTrace(0, 48, frames, nullptr);
    for (USHORT i = 0; i < count; ++i) {
        PrintCodeAddress("frame", frames[i]);
    }
    std::fflush(stderr);
    struct ExceptionInformation {
        DWORD thread_id;
        EXCEPTION_POINTERS* exception_pointers;
        BOOL client_pointers;
    };
    using MiniDumpWriteDumpFn = BOOL(WINAPI*)(HANDLE, DWORD, HANDLE, int, const ExceptionInformation*,
                                              const void*, const void*);
    const HMODULE dbghelp = LoadLibraryA("dbghelp.dll");
    const auto write = dbghelp ? reinterpret_cast<MiniDumpWriteDumpFn>(
                                     GetProcAddress(dbghelp, "MiniDumpWriteDump"))
                               : nullptr;
    if (write == nullptr) {
        return EXCEPTION_CONTINUE_SEARCH;
    }
    char path[MAX_PATH];
    std::snprintf(path, sizeof(path), "%s\\eden-crash-%lu.dmp", directory, GetCurrentProcessId());
    const HANDLE file = CreateFileA(path, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                                    FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file != INVALID_HANDLE_VALUE) {
        const ExceptionInformation information{GetCurrentThreadId(), exception, FALSE};
        // MiniDumpWithThreadInfo; the larger MiniDumpWithIndirectlyReferencedMemory failed on
        // Eden's address space and left an empty file.
        const BOOL ok = write(GetCurrentProcess(), GetCurrentProcessId(), file, 0x1000,
                              &information, nullptr, nullptr);
        const DWORD error = ok ? 0 : GetLastError();
        CloseHandle(file);
        std::fprintf(stderr, ok ? "Crash dump written to %s\n" : "Crash dump to %s failed (%#lx)\n",
                     path, error);
    }
    return EXCEPTION_CONTINUE_SEARCH;
}
#endif

static void OnStateChanged(const Network::RoomMember::State& state) {
    switch (state) {
    case Network::RoomMember::State::Idle:
        LOG_DEBUG(Network, "Network is idle");
        break;
    case Network::RoomMember::State::Joining:
        LOG_DEBUG(Network, "Connection sequence to room started");
        break;
    case Network::RoomMember::State::Joined:
        LOG_DEBUG(Network, "Successfully joined to the room");
        break;
    case Network::RoomMember::State::Moderator:
        LOG_DEBUG(Network, "Successfully joined the room as a moderator");
        break;
    default:
        break;
    }
}

static void OnNetworkError(const Network::RoomMember::Error& error) {
    switch (error) {
    case Network::RoomMember::Error::LostConnection:
        LOG_DEBUG(Network, "Lost connection to the room");
        break;
    case Network::RoomMember::Error::CouldNotConnect:
        LOG_ERROR(Network, "Error: Could not connect");
        exit(1);
        break;
    case Network::RoomMember::Error::NameCollision:
        LOG_ERROR(
            Network,
            "You tried to use the same nickname as another user that is connected to the Room");
        exit(1);
        break;
    case Network::RoomMember::Error::IpCollision:
        LOG_ERROR(Network, "You tried to use the same fake IP-Address as another user that is "
                           "connected to the Room");
        exit(1);
        break;
    case Network::RoomMember::Error::WrongPassword:
        LOG_ERROR(Network, "Room replied with: Wrong password");
        exit(1);
        break;
    case Network::RoomMember::Error::WrongVersion:
        LOG_ERROR(Network,
                  "You are using a different version than the room you are trying to connect to");
        exit(1);
        break;
    case Network::RoomMember::Error::RoomIsFull:
        LOG_ERROR(Network, "The room is full");
        exit(1);
        break;
    case Network::RoomMember::Error::HostKicked:
        LOG_ERROR(Network, "You have been kicked by the host");
        break;
    case Network::RoomMember::Error::HostBanned:
        LOG_ERROR(Network, "You have been banned by the host");
        break;
    case Network::RoomMember::Error::UnknownError:
        LOG_ERROR(Network, "UnknownError");
        break;
    case Network::RoomMember::Error::PermissionDenied:
        LOG_ERROR(Network, "PermissionDenied");
        break;
    case Network::RoomMember::Error::NoSuchUser:
        LOG_ERROR(Network, "NoSuchUser");
        break;
    }
}

static void OnMessageReceived(const Network::ChatEntry& msg) {
    std::cout << std::endl << msg.nickname << ": " << msg.message << std::endl << std::endl;
}

static void OnStatusMessageReceived(const Network::StatusMessageEntry& msg) {
    std::string message = [&]() {
        switch (msg.type) {
        case Network::IdMemberJoin:
            return fmt::format("{} has joined", msg.nickname);
        case Network::IdMemberLeave:
            return fmt::format("{} has left", msg.nickname);
        case Network::IdMemberKicked:
            return fmt::format("{} has been kicked", msg.nickname);
        case Network::IdMemberBanned:
            return fmt::format("{} has been banned", msg.nickname);
        case Network::IdAddressUnbanned:
            return fmt::format("{} has been unbanned", msg.nickname);
        default:
            return std::string{};
        }
    }();
    if (!message.empty())
        std::cout << std::endl << "* " << message << std::endl << std::endl;
}

struct SdlState {
    Frontend::SentryCrashReporter crash_reporter;
    Core::System system{};
    // Must outlive emu_window, which keeps a pointer to it.
    InputCommon::InputSubsystem input_subsystem{};
    std::unique_ptr<EmuWindow_SDL3> emu_window;
    std::shared_ptr<YuzuCmd::SoftwareKeyboardController> swkbd_controller;
    bool network_initialized{};
    std::unique_ptr<Gpui::Session> gpui_session;
    std::unique_ptr<GpuiHost::ISession> host_session;
    SDL_Scancode gpui_home_key{SDL_SCANCODE_F10};
    SDL_GamepadButton gpui_home_button{SDL_GAMEPAD_BUTTON_GUIDE};
    bool gpui_key_held{};
    std::optional<SDL_JoystickID> gpui_controller_held;
    bool gpui_mapped_home_held{};
    bool gpui_home_down{};
    bool gpui_home_announced{};
    bool gpui_controller_claimed{};
    bool gpui_start_error{};
    std::atomic_bool gpui_game_exit{};
    // The configuration of this session. It is owned by the state because SDL_AppMain returns
    // before SDL_AppIterate runs, so a local would already be destroyed when the Switch 2
    // auto-pair pass saves the bindings it makes.
    std::unique_ptr<SdlConfig> owned_config;
    // The configuration of this session, null until SDL_AppMain created it.
    SdlConfig* config{nullptr};
    // When the last Switch 2 auto-pair pass ran.
    std::chrono::steady_clock::time_point last_switch2_auto_pair{};
    // The Switch 2 auto-pair pass keeps the state of the controllers it saw: a controller is
    // only reported as gone after it was missing for several passes. The pass has to run on
    // the same object every time, a local would lose that state on every poll.
    InputCommon::Switch2::Switch2AutoPair switch2_auto_pair;
    std::chrono::steady_clock::time_point last_tas_push{};
    YuzuCmd::Tas::Snapshot last_tas_snapshot{};
#ifdef YUZU_ENABLE_MCP
    // Built-in MCP server (only with --mcp): destroyed before the system shuts down.
    std::unique_ptr<CliMcpHost> mcp_host;
    std::unique_ptr<Mcp::Server> mcp_server;
#endif
};

constexpr int kRestartExitCode = 75;
static std::atomic_bool restart_requested{false};

// ExecuteProgram state for the restarted process: what the Qt frontend keeps in-process when it
// reboots a game. Only read when the launcher sets EDEN_CLI_RESTART_HANDOFF, so a leftover file
// never changes a normal launch.
struct RestartHandoff {
    u64 program_id{};
    s32 program_index{};
    s32 previous_program_index{-1};
    std::vector<std::vector<u8>> user_channel;
};

static std::filesystem::path RestartHandoffPath() {
    return Common::FS::GetEdenPath(Common::FS::EdenPath::EdenDir) / "restart-handoff.bin";
}

template <typename T>
static void PutRaw(std::ostream& out, const T& value) {
    out.write(reinterpret_cast<const char*>(&value), sizeof(value));
}

template <typename T>
static void GetRaw(std::istream& in, T& value) {
    in.read(reinterpret_cast<char*>(&value), sizeof(value));
}

// Bounds keep a damaged handoff from requesting huge allocations; the writer refuses anything the
// reader would reject.
constexpr u32 kHandoffMaxEntries = 256;
constexpr u64 kHandoffMaxTotalSize = 64u << 20;

static bool WriteRestartHandoff(const RestartHandoff& handoff) {
    u64 total = 0;
    for (const auto& entry : handoff.user_channel) {
        total += entry.size();
    }
    if (handoff.user_channel.size() > kHandoffMaxEntries || total > kHandoffMaxTotalSize) {
        return false;
    }
    std::ofstream out{RestartHandoffPath(), std::ios::binary | std::ios::trunc};
    PutRaw(out, handoff.program_id);
    PutRaw(out, handoff.program_index);
    PutRaw(out, handoff.previous_program_index);
    PutRaw(out, static_cast<u32>(handoff.user_channel.size()));
    for (const auto& entry : handoff.user_channel) {
        PutRaw(out, static_cast<u32>(entry.size()));
        out.write(reinterpret_cast<const char*>(entry.data()), std::streamsize(entry.size()));
    }
    out.close();
    return !out.fail();
}

// Leaves the file in place; the caller removes it once the game has loaded.
static std::optional<RestartHandoff> ReadRestartHandoff() {
    std::ifstream in{RestartHandoffPath(), std::ios::binary};
    RestartHandoff handoff;
    u32 count{};
    GetRaw(in, handoff.program_id);
    GetRaw(in, handoff.program_index);
    GetRaw(in, handoff.previous_program_index);
    GetRaw(in, count);
    if (in.fail() || count > kHandoffMaxEntries) {
        return std::nullopt;
    }
    u64 total = 0;
    for (u32 i = 0; i < count; ++i) {
        u32 size{};
        GetRaw(in, size);
        total += size;
        if (in.fail() || total > kHandoffMaxTotalSize) {
            return std::nullopt;
        }
        auto& entry = handoff.user_channel.emplace_back(size);
        in.read(reinterpret_cast<char*>(entry.data()), std::streamsize(size));
        if (in.fail()) {
            return std::nullopt;
        }
    }
    return handoff;
}

static std::atomic_bool nup_op_cancel{false};
static std::atomic_bool edit_nup_cancel{false};

template <typename ResultEnum, typename DefaultPathFn, typename RunFn>
static bool RunNupOp(const std::string& source, const std::string& output,
                     DefaultPathFn default_path, RunFn run_op, ResultEnum success_val,
                     ResultEnum cancelled_val, const char* success_verb,
                     const char* failure_noun) {
    const auto to_path = [](const std::string& utf8) {
        return std::filesystem::path{std::u8string{utf8.begin(), utf8.end()}};
    };
    const auto src_path = to_path(source);
    const auto dst_path = output.empty() ? default_path(src_path) : to_path(output);
    nup_op_cancel = false;
    std::signal(SIGINT, [](int) { nup_op_cancel = true; });

    const auto start = std::chrono::steady_clock::now();
    auto last_report = start;
    std::string error;
    const auto result = run_op(
        src_path, dst_path,
        [&](const FileSys::Nup::PackProgress& p) {
            const auto now = std::chrono::steady_clock::now();
            if (now - last_report < std::chrono::seconds(1) && p.files_done != p.files_total) {
                return;
            }
            last_report = now;
            fmt::print(stderr, "\r{} / {} MiB, {} / {} files", p.bytes_done >> 20,
                       p.bytes_total >> 20, p.files_done, p.files_total);
        },
        &nup_op_cancel, &error);
    const auto seconds =
        std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    fmt::print(stderr, "\n");
    if (result == success_val) {
        fmt::print(stderr, "{} {} in {:.1f} s\n", success_verb,
                   Common::FS::PathToUTF8String(dst_path), seconds);
        return true;
    }
    if (result == cancelled_val) {
        fmt::print(stderr, "Cancelled\n");
        return false;
    }
    fmt::print(stderr, "{} failed: {}\n", failure_noun, error);
    return false;
}

// eden-cli --pack-nup <dump> [<out.nup>]; the output defaults to <dump>.nup next to the dump.
static bool PackNup(const std::string& source, const std::string& output) {
    return RunNupOp(
        source, output, FileSys::Nup::DefaultArchivePath,
        [](const std::filesystem::path& dump_root, const std::filesystem::path& archive,
           auto&& on_progress, std::atomic_bool* cancel, std::string* error) {
            return FileSys::Nup::PackDump(dump_root, archive, {},
                                          std::forward<decltype(on_progress)>(on_progress), cancel,
                                          error);
        },
        FileSys::Nup::PackResult::Success, FileSys::Nup::PackResult::Cancelled, "Wrote",
        "Packing");
}

// eden-cli --unpack-nup <file.nup> [<out_dir>]; the output defaults to <name>/ next to the NUP.
static bool UnpackNup(const std::string& source, const std::string& output) {
    return RunNupOp(
        source, output, FileSys::Nup::DefaultExtractPath,
        [](const std::filesystem::path& archive, const std::filesystem::path& out_dir,
           auto&& on_progress, std::atomic_bool* cancel, std::string* error) {
            return FileSys::Nup::ExtractNup(archive, out_dir,
                                            std::forward<decltype(on_progress)>(on_progress),
                                            cancel, error);
        },
        FileSys::Nup::ExtractResult::Success, FileSys::Nup::ExtractResult::Cancelled,
        "Extracted to", "Extraction");
}

static bool EditNup(const Core::LaunchParams& lp) {
    const auto to_path = [](const std::string& utf8) {
        return std::filesystem::path{std::u8string{utf8.begin(), utf8.end()}};
    };
    const auto archive = to_path(*lp.edit_nup_source);
    FileSys::Nup::MetadataEdit edit;
    if (lp.edit_nup_name) {
        edit.title_name = *lp.edit_nup_name;
    }
    if (lp.edit_nup_publisher) {
        edit.publisher = *lp.edit_nup_publisher;
    }
    if (lp.edit_nup_version) {
        edit.display_version = *lp.edit_nup_version;
    }
    if (lp.edit_nup_icon) {
        if (lp.edit_nup_icon->empty()) {
            edit.icon = std::vector<u8>{};
        } else {
            const auto icon_path = to_path(*lp.edit_nup_icon);
            std::ifstream in(icon_path, std::ios::binary);
            if (!in) {
                fmt::print(stderr, "Cannot read icon {}\n",
                           Common::FS::PathToUTF8String(icon_path));
                return false;
            }
            edit.icon = std::vector<u8>((std::istreambuf_iterator<char>(in)), {});
            if (edit.icon->empty()) {
                fmt::print(stderr, "Icon file is empty\n");
                return false;
            }
        }
    }
    if (!edit.title_name && !edit.icon && !edit.display_version && !edit.publisher) {
        fmt::print(stderr, "Nothing to edit: pass --nup-name, --nup-icon, --nup-version or "
                           "--nup-publisher (or a --clear-* flag)\n");
        return false;
    }
    std::signal(SIGINT, [](int) { edit_nup_cancel = true; });
    std::string error;
    switch (FileSys::Nup::EditNupMetadata(archive, edit, &error, &edit_nup_cancel)) {
    case FileSys::Nup::EditResult::Success:
        fmt::print(stderr, "Updated {}\n", Common::FS::PathToUTF8String(archive));
        return true;
    case FileSys::Nup::EditResult::NoChange:
        fmt::print(stderr, "No changes to apply\n");
        return true;
    case FileSys::Nup::EditResult::Cancelled:
        fmt::print(stderr, "Cancelled\n");
        return false;
    default:
        fmt::print(stderr, "Edit failed: {}\n", error);
        return false;
    }
}

#ifdef EGLANTINE_CORE_NX2
/// Hidden test hook (not in --help): builds a game's shader precache file without booting it.
///   yuzu-cmd --build-warm <game file> <title id hex> <output dir>
static bool BuildWarm(Core::System& system, int argc, char** argv, wchar_t** argv_w) {
    namespace ShaderWarm = VideoCommon::ShaderWarm;
    if (argc < 5) {
        fmt::print(stderr, "usage: --build-warm <game> <title id> <output dir>\n");
        return false;
    }
    system.SetContentProvider(std::make_unique<FileSys::ContentProviderUnion>());
    system.SetFilesystem(std::make_shared<FileSys::RealVfsFilesystem>());
    const u64 title_id = std::strtoull(argv[3], nullptr, 16);
#ifdef _WIN32
    const std::string game_arg =
        argv_w != nullptr && argv_w[2] != nullptr ? Common::UTF16ToUTF8(argv_w[2]) : argv[2];
    const std::string out_arg =
        argv_w != nullptr && argv_w[4] != nullptr ? Common::UTF16ToUTF8(argv_w[4]) : argv[4];
#else
    (void)argv_w;
    const std::string game_arg = argv[2];
    const std::string out_arg = argv[4];
#endif
    ShaderWarm::BuildOptions options;
    options.output_dir = Common::FS::ToU8String(out_arg);
    std::string last_stage;
    auto last_print = std::chrono::steady_clock::now();
    const auto begin = last_print;
    const auto on_progress = [&](const ShaderWarm::Progress& progress) {
        const auto now = std::chrono::steady_clock::now();
        if (progress.stage == last_stage && now - last_print < std::chrono::seconds{5}) {
            return;
        }
        last_stage = progress.stage;
        last_print = now;
        fmt::print("{:7.1f} s  {}: {} / {}\n",
                   std::chrono::duration<double>(now - begin).count(), progress.stage,
                   progress.done, progress.total);
        std::fflush(stdout);
    };
    const auto result = ShaderWarm::BuildWarmFilesWith(
        system, Common::FS::ToU8String(game_arg), title_id, options, on_progress, {});
    // The error can hold a Windows path: escape it so the summary stays valid JSON.
    const std::string escaped_error =
        nlohmann::json(result.error).dump(-1, ' ', false, nlohmann::json::error_handler_t::replace);
    fmt::print("{{\"ok\": {}, \"error\": {}, \"archives\": {}, \"compute\": {}, "
               "\"skipped\": {}, \"seconds\": {:.1f}}}\n",
               result.ok, escaped_error, result.archives, result.compute_programs, result.skipped,
               std::chrono::duration<double>(std::chrono::steady_clock::now() - begin).count());
    std::fflush(stdout);
    return result.ok;
}
#endif

enum class GpuiTool { None, Library, Content, SwkbdTest, Controller };

static bool RunGpuiSwkbdTest(Gpui::Session& session, std::string_view scenario) {
    using namespace Service::AM::Frontend;
    auto controller = std::make_shared<YuzuCmd::SoftwareKeyboardController>();
    YuzuCmd::HostSoftwareKeyboardApplet applet{controller};

    struct ResultRecord {
        int final_completions{};
        int text_check_calls{};
        SwkbdResult last_result{SwkbdResult::Cancel};
        std::u16string last_text;
    } record;

    Core::Frontend::KeyboardInitializeParameters params{};
    params.header_text = u"Enter Name";
    params.sub_text = u"Profile";
    params.guide_text = u"Type here";
    params.ok_text = u"Done";
    params.initial_text = u"Églantine";
    params.min_text_length = 2;
    params.max_text_length = 16;
    params.password_mode = SwkbdPasswordMode::Disabled;
    params.enable_return_button = false;
    params.disable_cancel_button = false;

    const bool use_text_check = scenario == "text_check";
    if (use_text_check) {
        params.min_text_length = 3;
        params.max_text_length = 8;
    } else if (scenario == "disable_cancel") {
        params.disable_cancel_button = true;
    }

    applet.InitializeKeyboard(
        false, std::move(params),
        [&](SwkbdResult result, std::u16string text, bool confirmed) {
            if (use_text_check && result == SwkbdResult::Ok && !confirmed) {
                ++record.text_check_calls;
                if (text == u"bad") {
                    applet.ShowTextCheckDialog(SwkbdTextCheckResult::Failure, u"Name reserved");
                    return;
                }
                if (text == u"warn") {
                    applet.ShowTextCheckDialog(SwkbdTextCheckResult::Confirm, u"Use warn?");
                    return;
                }
            }
            ++record.final_completions;
            record.last_result = result;
            record.last_text = std::move(text);
            applet.ExitKeyboard();
        },
        {});

    session.SetState(Gpui::SessionState::Running);
    applet.ShowNormalKeyboard();
    controller->DrainGpuiEvents(session, nullptr);

    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(15);
    while (record.final_completions == 0 && std::chrono::steady_clock::now() < deadline) {
        std::vector<Gpui::Request> requests;
        if (!session.Poll(requests)) {
            applet.Close();
            break;
        }
        for (const auto& request : requests) {
            if (request.command == Gpui::Command::Stop) {
                session.SetState(Gpui::SessionState::Stopping);
                applet.Close();
                session.Reply(request.id);
                break;
            }
            if (request.command == Gpui::Command::SwkbdSubmit) {
                std::string error;
                if (!controller->Submit(request.swkbd_request_id, request.swkbd_text,
                                        request.swkbd_confirmed, error, request.swkbd_edit)) {
                    session.Reply(request.id, error);
                } else {
                    session.Reply(request.id);
                }
            } else if (request.command == Gpui::Command::SwkbdCancel) {
                std::string error;
                if (!controller->Cancel(request.swkbd_request_id, error)) {
                    session.Reply(request.id, error);
                } else {
                    session.Reply(request.id);
                }
            } else {
                session.Reply(request.id, "Unsupported command in swkbd test");
            }
        }
        controller->DrainGpuiEvents(session, nullptr);
        if (record.final_completions == 0) {
            SDL_Delay(5);
        }
    }

    // Calling Close() again after completion must never trigger a second completion.
    applet.Close();
    controller->DrainGpuiEvents(session, nullptr);

    const std::string result_utf8 = Common::UTF16ToUTF8(record.last_text);
    const std::string summary = fmt::format(
        "swkbd_test_done:{}:{}:{}:{}", record.final_completions, record.text_check_calls,
        record.last_result == SwkbdResult::Ok ? "ok" : "cancel", result_utf8);
    session.SendEvent(summary);
    session.SetState(Gpui::SessionState::Stopped);
    return record.final_completions == 1;
}

static bool RunGpuiTool(GpuiTool tool, Gpui::Session& session, Core::System& system, int argc,
                        char** argv, [[maybe_unused]] wchar_t** wide_argv) {
    if (tool == GpuiTool::SwkbdTest) {
        return RunGpuiSwkbdTest(session, argc >= 3 ? std::string_view{argv[2]} : "submit");
    }
    if (tool == GpuiTool::Controller) {
        return Gpui::RunControllerBridge(session);
    }
    const char* config = SDL_GetEnvironmentVariable(SDL_GetEnvironment(), "EGLANTINE_GPUI_CONFIG");
    if (config && *config && !SdlConfig::ReadToolValues(config)) {
        session.Error("The GPUI emulator configuration could not be read");
        return false;
    }
    const auto path_argument = [&](int index) {
#ifdef _WIN32
        if (wide_argv) {
            return Common::UTF16ToUTF8(wide_argv[index]);
        }
#endif
        return std::string{argv[index]};
    };

    if (tool == GpuiTool::Library) {
        const bool shallow = argc == 4 && std::string_view{argv[3]} == "--shallow";
        if ((argc != 3 && !shallow) || std::string_view{argv[2]}.empty()) {
            session.Error("A library folder is required for discovery");
            return false;
        }
        const auto directory = std::filesystem::path{Common::FS::ToU8String(path_argument(2))};
        return Gpui::ScanLibrary(session, system, directory, !shallow);
    }

    if (argc != 3 && argc != 4) {
        session.Error("A content operation is required");
        return false;
    }
    const auto error = Gpui::RunContentCommand(system, argv[2], argc == 4 ? path_argument(3) : "");
    if (!error.empty()) {
        session.Error(error);
        return false;
    }
    session.SendEvent("content_done");
    return session.IsConnected();
}

static void AttachParentConsoleIfUnredirected() {
#ifdef _WIN32
    if (!AttachConsole(ATTACH_PARENT_PROCESS)) {
        return;
    }
    if (GetFileType(GetStdHandle(STD_OUTPUT_HANDLE)) == FILE_TYPE_UNKNOWN) {
        freopen("CONOUT$", "wb", stdout);
    }
    if (GetFileType(GetStdHandle(STD_ERROR_HANDLE)) == FILE_TYPE_UNKNOWN) {
        freopen("CONOUT$", "wb", stderr);
    }
#endif
}

struct WideArgv {
    WideArgv([[maybe_unused]] int argc, [[maybe_unused]] char** argv) noexcept {
#ifdef _WIN32
#ifdef EGLANTINE_CORE_LIBRARY
        if (argc > 0 && argv != nullptr) {
            storage.reserve(static_cast<std::size_t>(argc));
            ptrs.reserve(static_cast<std::size_t>(argc) + 1);
            for (int i = 0; i < argc; ++i) {
                storage.push_back(argv[i] != nullptr ? Common::UTF8ToUTF16W(argv[i])
                                                    : std::wstring{});
                ptrs.push_back(storage.back().data());
            }
            ptrs.push_back(nullptr);
            ptr = ptrs.data();
            count = argc;
        }
#else
        ptr = CommandLineToArgvW(GetCommandLineW(), &count);
#endif
#endif
    }
    WideArgv(const WideArgv&) = delete;
    WideArgv& operator=(const WideArgv&) = delete;
    ~WideArgv() {
        Reset();
    }

    bool IsValid() const noexcept {
#ifdef _WIN32
        return ptr != nullptr;
#else
        return true;
#endif
    }

    wchar_t** Matched([[maybe_unused]] int argc) const noexcept {
#ifdef _WIN32
        return (ptr != nullptr && count == argc) ? ptr : nullptr;
#else
        return nullptr;
#endif
    }

    void Reset() noexcept {
#ifdef _WIN32
#ifdef EGLANTINE_CORE_LIBRARY
        ptrs.clear();
        storage.clear();
        ptr = nullptr;
        count = 0;
#else
        if (ptr != nullptr) {
            LocalFree(ptr);
            ptr = nullptr;
        }
#endif
#endif
    }

#ifdef _WIN32
#ifdef EGLANTINE_CORE_LIBRARY
    std::vector<std::wstring> storage;
    std::vector<wchar_t*> ptrs;
#endif
    wchar_t** ptr{};
    int count{};
#endif
};

struct GpuiLaunchMode {
    bool session_requested{};
    GpuiTool tool{GpuiTool::None};

    bool IsGpui() const noexcept {
        return session_requested || tool != GpuiTool::None;
    }
};

struct BootTargetInfo {
    bool has_boot_target{};
    std::string extension;
    bool is_classic_cartridge{};
    bool is_handheld_rom{};
};

static SDL_AppResult FailSession(SdlState& state, std::string_view message) {
    if (state.gpui_session) {
        state.gpui_session->Error(message);
        state.gpui_start_error = true;
    }
    return SDL_APP_FAILURE;
}

static GpuiLaunchMode DetectGpuiLaunchMode(int argc, char** argv) noexcept {
    const std::string_view first_option = argc > 1 ? argv[1] : "";
    GpuiLaunchMode mode;
    mode.session_requested = first_option == "--gpui-session";
    if (first_option == "--gpui-library") {
        mode.tool = GpuiTool::Library;
    } else if (first_option == "--gpui-content") {
        mode.tool = GpuiTool::Content;
    } else if (first_option == "--gpui-swkbd-test") {
        mode.tool = GpuiTool::SwkbdTest;
    } else if (first_option == "--gpui-controller") {
        mode.tool = GpuiTool::Controller;
    }
    return mode;
}

#if defined(EGLANTINE_CORE_NX1) && !defined(EGLANTINE_CORE_NX2)
static SDL_AppResult RunSiblingNx2Dispatch(int argc, char** argv, WideArgv& wide_argv,
                                           bool is_gpui_mode) {
    if (!is_gpui_mode) {
        AttachParentConsoleIfUnredirected();
    }
    const auto dispatch = YuzuCmd::SpawnSiblingNx2(argc, argv, wide_argv.Matched(argc));
    wide_argv.Reset();
    if (dispatch.launched) {
        if (dispatch.exit_code == 0) {
            return SDL_APP_SUCCESS;
        }
        SDL_Quit();
        std::exit(dispatch.exit_code);
    }
    if (is_gpui_mode) {
        if (auto session = Gpui::Session::Open()) {
            session->Error(dispatch.error);
            session->SetState(Gpui::SessionState::Stopping);
            session->SetState(Gpui::SessionState::Stopped);
        }
    }
    std::fprintf(stderr, "%s\n", dispatch.error.c_str());
    return SDL_APP_FAILURE;
}
#endif

static std::optional<SDL_AppResult> TryDispatchExplicitNx2([[maybe_unused]] int argc,
                                                           [[maybe_unused]] char** argv,
                                                           [[maybe_unused]] WideArgv& wide_argv,
                                                           [[maybe_unused]] bool is_gpui_mode) {
#if defined(EGLANTINE_CORE_NX1) && !defined(EGLANTINE_CORE_NX2)
    if (YuzuCmd::ScanExplicitCoreArg(argc, argv, wide_argv.Matched(argc)) ==
        Core::CoreSelection::Nx2) {
        return RunSiblingNx2Dispatch(argc, argv, wide_argv, is_gpui_mode);
    }
#endif
    return std::nullopt;
}

static bool InitGpuiSession(const GpuiLaunchMode& mode, SdlState& state,
                            std::unique_ptr<Gpui::Session>& tool_session) {
    if (!mode.IsGpui()) {
        return true;
    }
    auto session = Gpui::Session::Open();
    if (!session) {
        std::fputs("GPUI session mode requires inherited stdin, stdout and stderr.\n", stderr);
        return false;
    }
    if (!mode.session_requested) {
        tool_session = std::move(session);
        return true;
    }
    state.gpui_session = std::move(session);
    if (const char* name = std::getenv("EGLANTINE_GPUI_HOME_KEY")) {
        const auto key = SDL_GetScancodeFromName(name);
        if (key != SDL_SCANCODE_UNKNOWN) {
            state.gpui_home_key = key;
        }
    }
    if (const char* name = std::getenv("EGLANTINE_GPUI_HOME_BUTTON")) {
        const auto button = SDL_GetGamepadButtonFromString(name);
        if (button != SDL_GAMEPAD_BUTTON_INVALID) {
            state.gpui_home_button = button;
        }
    }
    return true;
}

static std::optional<SDL_AppResult> ValidateWideArgv(SdlState& state, const WideArgv& wide_argv,
                                                     bool is_gpui_mode) {
    if (wide_argv.IsValid()) {
        return std::nullopt;
    }
    if (!is_gpui_mode) {
        AttachParentConsoleIfUnredirected();
    }
    std::fputs("Failed to read command line arguments.\n", stderr);
    return FailSession(state, "Failed to read game launch arguments");
}

static void RaiseOpenFileLimit() {
#ifdef _WIN32
    // Raise the CRT's open-file limit like the Qt frontend: loose RomFS folders keep thousands of
    // files open through the VFS cache.
    _setmaxstdio(8192);
#elif defined(__unix__) || defined(__APPLE__)
    // Same for the open file limit (macOS shells default to 256).
    if (struct rlimit rl; getrlimit(RLIMIT_NOFILE, &rl) == 0) {
        rl.rlim_cur = std::min<rlim_t>(8192, rl.rlim_max);
        setrlimit(RLIMIT_NOFILE, &rl);
    }
#endif
}

static void StartHostDiagnostics(SdlState& state, bool gpui_requested, bool local_crash_dump) {
    Nx2Sampler::StartFromEnvironment();
    if (!gpui_requested) {
        AttachParentConsoleIfUnredirected();
    }
    if (!local_crash_dump) {
        state.crash_reporter.Start(Frontend::SentryFrontend::Sdl);
    }
    Common::Log::Initialize();
    Common::Log::SetColorConsoleBackendEnabled(true);
    Common::Log::Start();
}

static void ShiftSessionArgv(int& argc, char**& argv, wchar_t**& matched_argv_w) noexcept {
    // The private switch belongs to SDL only. Preserve both UTF-8 and wide arguments for Core.
    argv[1] = argv[0];
    ++argv;
    --argc;
    if (matched_argv_w) {
        matched_argv_w[1] = matched_argv_w[0];
        ++matched_argv_w;
    }
}

static std::optional<SDL_AppResult> TryRunBuildWarm([[maybe_unused]] SdlState& state,
                                                    [[maybe_unused]] int argc,
                                                    [[maybe_unused]] char** argv,
                                                    [[maybe_unused]] wchar_t** matched_argv_w,
                                                    [[maybe_unused]] bool gpui_requested,
                                                    [[maybe_unused]] bool local_crash_dump) {
#ifdef EGLANTINE_CORE_NX2
    if (!gpui_requested && argc > 1 && std::string_view{argv[1]} == "--build-warm") {
        StartHostDiagnostics(state, gpui_requested, local_crash_dump);
        const bool ok = BuildWarm(state.system, argc, argv, matched_argv_w);
        return ok ? SDL_APP_SUCCESS : SDL_APP_FAILURE;
    }
#endif
    return std::nullopt;
}

static std::optional<SDL_AppResult> ValidateLaunchParams(SdlState& state,
                                                         const Core::LaunchParams& lp,
                                                         bool gpui_requested) {
    if (lp.invalid_core && !lp.print_help && !lp.print_version) {
        if (!gpui_requested) {
            AttachParentConsoleIfUnredirected();
        }
        const std::string error = lp.invalid_core->empty()
                                      ? "Invalid --core: expected a value of nx1, nx2 or auto"
                                      : fmt::format("Invalid --core '{}': expected nx1, nx2 or auto",
                                                    *lp.invalid_core);
        std::fprintf(stderr, "%s\n", error.c_str());
        return FailSession(state, error);
    }
#ifdef EGLANTINE_CORE_NX2
    if (lp.core_selection == Core::CoreSelection::Nx1) {
        if (!gpui_requested) {
            AttachParentConsoleIfUnredirected();
        }
        const std::string error =
            "The nx2 core worker only supports the nx2 core (--core nx1 is not supported; launch --core-worker nx1 instead)";
        std::fprintf(stderr, "%s\n", error.c_str());
        return FailSession(state, error);
    }
#endif
    if (gpui_requested && (lp.filepath.empty() || lp.print_help || lp.print_version ||
                           lp.pack_nup_source || lp.unpack_nup_source || lp.edit_nup_source)) {
        return FailSession(state, "A game path is required for a GPUI gameplay session");
    }
    if (lp.tas_record_path && lp.tas_play_path) {
        if (!gpui_requested) {
            AttachParentConsoleIfUnredirected();
        }
        const std::string error = "Cannot combine --tas-record and --tas-play";
        std::fprintf(stderr, "%s\n", error.c_str());
        return FailSession(state, error);
    }
    return std::nullopt;
}

static bool HasBootTarget(const Core::LaunchParams& lp) noexcept {
    return !lp.filepath.empty() && !lp.print_help && !lp.print_version && !lp.pack_nup_source &&
           !lp.unpack_nup_source && !lp.edit_nup_source;
}

static std::string ExtractLowercaseExtension(const std::string& filepath) {
    const std::filesystem::path path{Common::FS::ToU8String(filepath)};
    std::string extension = Common::FS::PathToUTF8String(path.extension());
    if (!extension.empty()) {
        extension.erase(0, 1);
        std::ranges::transform(extension, extension.begin(), [](unsigned char value) {
            return static_cast<char>(std::tolower(value));
        });
    }
    return extension;
}

static BootTargetInfo InspectBootTarget(const Core::LaunchParams& lp) {
    BootTargetInfo info;
    info.has_boot_target = HasBootTarget(lp);
    if (!info.has_boot_target) {
        return info;
    }
    info.extension = ExtractLowercaseExtension(lp.filepath);
    info.is_classic_cartridge =
        !info.extension.empty() && Emulation::Classic::IsClassicCartridgeExtension(info.extension);
#ifdef EGLANTINE_HANDHELD_RUNTIME
    info.is_handheld_rom =
        !info.extension.empty() && DesktopHandheld::IsHandheldExtension(info.extension);
#endif
    return info;
}

static std::optional<SDL_AppResult> TryDispatchSwitch2Title(
    [[maybe_unused]] void** appstate, [[maybe_unused]] SdlState* state, [[maybe_unused]] int argc,
    [[maybe_unused]] char** argv, [[maybe_unused]] WideArgv& wide_argv,
    [[maybe_unused]] const Core::LaunchParams& lp, [[maybe_unused]] bool gpui_requested,
    [[maybe_unused]] const BootTargetInfo& target) {
#if defined(EGLANTINE_CORE_NX1) && !defined(EGLANTINE_CORE_NX2)
    if (gpui_requested || !target.has_boot_target || target.is_classic_cartridge ||
        target.is_handheld_rom || lp.core_selection == Core::CoreSelection::Nx1) {
        return std::nullopt;
    }
    const auto env_platform = YuzuCmd::ParseCliPlatformOverride(std::getenv("EDEN_NX2_PLATFORM"));
    const bool dispatch_to_nx2 =
        env_platform.has_value() ? (*env_platform == Core::PlatformResolution::OverrideSwitch2)
                                 : YuzuCmd::ProbeSwitch2Platform(state->system, lp.filepath);
    if (!dispatch_to_nx2) {
        return std::nullopt;
    }
    delete state;
    *appstate = nullptr;
    return RunSiblingNx2Dispatch(argc, argv, wide_argv, /*is_gpui_mode=*/false);
#else
    return std::nullopt;
#endif
}

#ifdef EGLANTINE_CLASSIC_RUNTIME
static std::vector<std::string> ParseClassicCheats(SDL_Environment* sdl_env) {
    std::vector<std::string> cheats;
    const char* env_cheats =
        sdl_env ? SDL_GetEnvironmentVariable(sdl_env, "EGLANTINE_GPUI_GBA_CHEATS") : nullptr;
    if (!env_cheats || env_cheats[0] == '\0') {
        return cheats;
    }
    std::string_view sv{env_cheats};
    while (!sv.empty()) {
        const auto sep = sv.find_first_of(";\n");
        const auto item = sv.substr(0, sep);
        if (!item.empty()) {
            cheats.emplace_back(item);
        }
        if (sep == std::string_view::npos) {
            break;
        }
        sv.remove_prefix(sep + 1);
    }
    return cheats;
}

static std::filesystem::path ResolveClassicBiosPath(SDL_Environment* sdl_env,
                                                    const std::filesystem::path& classic_dir,
                                                    bool& bios_explicit) {
    const char* env_bios =
        sdl_env ? SDL_GetEnvironmentVariable(sdl_env, "EGLANTINE_GPUI_GBA_BIOS") : nullptr;
    if (env_bios && env_bios[0] != '\0') {
        bios_explicit = true;
        return std::filesystem::path{Common::FS::ToU8String(env_bios)};
    }
    bios_explicit = false;
    return classic_dir / "bios" / "gba_bios.bin";
}
#endif

static SDL_AppResult BootClassicCartridge(SdlState& state, const Core::LaunchParams& lp,
                                          [[maybe_unused]] const std::string& extension) {
#ifdef EGLANTINE_CLASSIC_RUNTIME
    const std::filesystem::path path{Common::FS::ToU8String(lp.filepath)};
    Core::ApplyLaunchParams(lp);
    const auto classic_dir = Common::FS::GetEdenPath(Common::FS::EdenPath::EdenDir) / "classic";
    const auto profile_str = std::to_string(Settings::values.current_user.GetValue());
    const auto save_root = classic_dir / "saves" / profile_str;
    const auto state_root = classic_dir / "states" / profile_str;
    SDL_Environment* const sdl_env = SDL_GetEnvironment();
    bool bios_explicit = false;
    const std::filesystem::path bios_path =
        ResolveClassicBiosPath(sdl_env, classic_dir, bios_explicit);
    const auto env_flag = [sdl_env](const char* name) {
        const char* v = sdl_env ? SDL_GetEnvironmentVariable(sdl_env, name) : nullptr;
        return v && (std::string_view{v} == "1" || std::string_view{v} == "true");
    };
    std::string error;
    state.host_session = DesktopClassic::Session::Open(
        {.cartridge = path,
         .save_root = save_root,
         .state_root = state_root,
         .bios_path = bios_path,
         .bios_explicit = bios_explicit,
         .extension = extension,
         .fullscreen = lp.fullscreen,
         .volume = Settings::values.audio_muted.GetValue()
                       ? 0.0f
                       : static_cast<float>(Settings::values.volume.GetValue()) / 100.0f,
         .color_correction = env_flag("EGLANTINE_GPUI_GBA_COLOR_CORRECTION"),
         .interframe_blending = env_flag("EGLANTINE_GPUI_GBA_INTERFRAME_BLENDING"),
         .cheats = ParseClassicCheats(sdl_env),
         .gpui = state.gpui_session.get(),
         .home_key = state.gpui_home_key,
         .home_button = state.gpui_home_button},
        error);
    if (state.host_session) {
        return SDL_APP_CONTINUE;
    }
#else
    const std::string_view error = "Classic cartridge playback is disabled in this build";
#endif
    LOG_ERROR(Frontend, "{}", error);
    return FailSession(state, error);
}

#ifdef EGLANTINE_HANDHELD_RUNTIME
static SDL_AppResult BootHandheldGame(SdlState& state, const Core::LaunchParams& lp,
                                      const std::string& extension) {
    const std::filesystem::path path{Common::FS::ToU8String(lp.filepath)};
    Core::ApplyLaunchParams(lp);
    const auto handheld_dir = Common::FS::GetEdenPath(Common::FS::EdenPath::EdenDir) / "handheld";
    const auto profile_str = std::to_string(Settings::values.current_user.GetValue());
    const auto save_root = handheld_dir / "saves" / profile_str;
    std::string error;
    state.host_session = DesktopHandheld::Session::Open(
        {.game_path = path,
         .save_root = save_root,
         .extension = extension,
         .fullscreen = lp.fullscreen,
         .gpui = state.gpui_session.get(),
         .home_key = state.gpui_home_key,
         .home_button = state.gpui_home_button},
        error);
    if (state.host_session) {
        return SDL_APP_CONTINUE;
    }
    LOG_ERROR(Frontend, "{}", error);
    return FailSession(state, error);
}
#endif

static SDL_AppResult BootLibretroGame(SdlState& state, [[maybe_unused]] const Core::LaunchParams& lp,
                                     std::string_view core) {
    if (core != "cemu") {
        return FailSession(state, "Unknown Libretro core. Expected cemu.");
    }
#ifdef EGLANTINE_LIBRETRO_RUNTIME
    Core::ApplyLaunchParams(lp);
    std::string error;
    state.host_session = DesktopLibretro::Session::Open(
        {.core = core,
         .game = std::filesystem::path{Common::FS::ToU8String(lp.filepath)},
         .data_root = Common::FS::GetEdenPath(Common::FS::EdenPath::EdenDir),
         .profile = Settings::values.current_user.GetValue(),
         .fullscreen = lp.fullscreen,
         .volume = Settings::values.audio_muted.GetValue()
                       ? 0.0f
                       : static_cast<float>(Settings::values.volume.GetValue()) / 100.0f,
         .home_key = state.gpui_home_key,
         .home_button = state.gpui_home_button},
        *state.gpui_session, error);
    if (state.host_session) {
        return SDL_APP_CONTINUE;
    }
#else
    const std::string_view error = "Embedded Libretro gameplay is disabled in this build";
#endif
    LOG_ERROR(Frontend, "{}", error);
    return FailSession(state, error);
}

static std::optional<SDL_AppResult> ConfigureAndRunCliCommands(const Core::LaunchParams& lp) {
    // Before anything loads a GPU driver.
    Common::ConfigureDriverShaderCache(Settings::values.private_driver_shader_cache.GetValue(),
                                       Settings::values.driver_shader_cache_size.GetValue(),
                                       Common::FS::GetActiveCoreShaderDir());
    Common::CreateDriverShaderCacheFolder();

    Core::ApplyLaunchParams(lp);

    // Informational options already printed by ApplyLaunchParams; handle them before any
    // archive operation so --help/--version never packs, unpacks or edits.
    if (lp.print_help || lp.print_version) {
        return SDL_APP_SUCCESS;
    }
    if (lp.pack_nup_source) {
        return PackNup(*lp.pack_nup_source, lp.filepath) ? SDL_APP_SUCCESS : SDL_APP_FAILURE;
    }
    if (lp.unpack_nup_source) {
        return UnpackNup(*lp.unpack_nup_source, lp.filepath) ? SDL_APP_SUCCESS : SDL_APP_FAILURE;
    }
    if (lp.edit_nup_source) {
        return EditNup(lp) ? SDL_APP_SUCCESS : SDL_APP_FAILURE;
    }
    if (lp.filepath.empty()) {
        LOG_CRITICAL(Frontend, "Failed to load ROM: No ROM specified");
        return SDL_APP_FAILURE;
    }
    return std::nullopt;
}

static bool CreateEmuWindow(SdlState& state, bool fullscreen) {
    switch (Settings::values.renderer_backend.GetValue()) {
#ifdef HAS_OPENGL
    case Settings::RendererBackend::OpenGL_GLSL:
    case Settings::RendererBackend::OpenGL_GLASM:
    case Settings::RendererBackend::OpenGL_SPIRV:
        state.emu_window =
            std::make_unique<EmuWindow_SDL3_GL>(&state.input_subsystem, state.system, fullscreen);
        return true;
#endif
    case Settings::RendererBackend::Vulkan:
        state.emu_window =
            std::make_unique<EmuWindow_SDL3_VK>(&state.input_subsystem, state.system, fullscreen);
        return true;
    case Settings::RendererBackend::Null:
        state.emu_window =
            std::make_unique<EmuWindow_SDL3_Null>(&state.input_subsystem, state.system, fullscreen);
        return true;
    default:
        LOG_CRITICAL(Frontend, "Invalid renderer backend");
        return false;
    }
}

static std::optional<SDL_AppResult> InitializeSystemAndWindow(SdlState& state, bool fullscreen) {
    state.network_initialized = Network::Init();
    if (!state.network_initialized) {
        LOG_CRITICAL(Network, "Failed to initialize room networking");
        return FailSession(state, "Failed to initialize room networking");
    }

    state.system.Initialize();
    state.swkbd_controller = std::make_shared<YuzuCmd::SoftwareKeyboardController>();
    {
        Service::AM::Frontend::FrontendAppletSet applets{};
        applets.software_keyboard =
            std::make_unique<YuzuCmd::HostSoftwareKeyboardApplet>(state.swkbd_controller);
        state.system.SetFrontendAppletSet(std::move(applets));
    }

    // Apply the command line arguments
    state.system.ApplySettings();

    if (!CreateEmuWindow(state, fullscreen)) {
        return FailSession(state, "Invalid renderer backend");
    }

#ifdef _WIN32
    Common::Windows::SetCurrentTimerResolutionToMaximum();
    state.system.CoreTiming().SetTimerResolutionNs(Common::Windows::GetCurrentTimerResolution());
#endif

    state.system.SetContentProvider(std::make_unique<FileSys::ContentProviderUnion>());
    state.system.SetFilesystem(std::make_shared<FileSys::RealVfsFilesystem>());
    state.system.GetFileSystemController().CreateFactories(*state.system.GetFilesystem());
    state.system.GetUserChannel().clear();
    return std::nullopt;
}

static std::optional<SDL_AppResult> PrepareLoadParameters(
    SdlState& state, Service::AM::FrontendAppletParameters& load_parameters, bool& restarted) {
    const char* const handoff_env = std::getenv("EDEN_CLI_RESTART_HANDOFF");
    restarted = handoff_env != nullptr && handoff_env[0] != '\0';
    if (!restarted) {
        return std::nullopt;
    }
    auto handoff = ReadRestartHandoff();
    if (!handoff) {
        // Booting as a frontend launch would clear the game's temp storage.
        LOG_CRITICAL(Frontend, "Restart handoff {} is missing or damaged, not booting",
                     Common::FS::PathToUTF8String(RestartHandoffPath()));
        return FailSession(state, "The game restart handoff is missing or damaged");
    }
    state.system.GetUserChannel() = std::move(handoff->user_channel);
    load_parameters.program_id = handoff->program_id;
    load_parameters.launch_type = Service::AM::LaunchType::ApplicationInitiated;
    load_parameters.program_index = handoff->program_index;
    load_parameters.previous_program_index = handoff->previous_program_index;
    LOG_INFO(Frontend, "Restarted by the game: program index {}, {} user channel entries",
             handoff->program_index, state.system.GetUserChannel().size());
    return std::nullopt;
}

static std::optional<SDL_AppResult> LoadBootTitle(SdlState& state, const Core::LaunchParams& lp) {
    Service::AM::FrontendAppletParameters load_parameters{
        .applet_id = Service::AM::AppletId::Application,
    };
    bool restarted = false;
    if (const auto result = PrepareLoadParameters(state, load_parameters, restarted)) {
        return *result;
    }

    const Core::SystemResultStatus load_result =
        state.system.Load(*state.emu_window, lp.filepath, load_parameters);
    switch (load_result) {
    case Core::SystemResultStatus::Success:
        if (restarted) {
            std::error_code ec;
            std::filesystem::remove(RestartHandoffPath(), ec);
        }
        return std::nullopt;
    case Core::SystemResultStatus::ErrorGetLoader:
        LOG_CRITICAL(Frontend, "Failed to obtain loader for {}!", lp.filepath);
        return FailSession(state,
                           "The game format was not recognized or the file could not be read");
    case Core::SystemResultStatus::ErrorLoader:
        LOG_CRITICAL(Frontend, "Failed to load ROM!");
        return FailSession(state, "Failed to load the game");
    case Core::SystemResultStatus::ErrorNotInitialized:
        LOG_CRITICAL(Frontend, "CPUCore not initialized");
        return FailSession(state, "The emulator CPU was not initialized");
    case Core::SystemResultStatus::ErrorVideoCore:
        LOG_CRITICAL(Frontend, "Failed to initialize VideoCore!");
        return FailSession(state, "Failed to initialize the game renderer");
    default: {
        const u16 loader_id = u16(Core::SystemResultStatus::ErrorLoader);
        const u16 error_id = u16(load_result) - loader_id;
        LOG_CRITICAL(Frontend,
                     "While attempting to load the ROM requested, an error occurred. Please "
                     "refer to the Eden wiki for more information or the Eden discord for "
                     "additional help.\n\nError Code: {:04X}-{:04X}\nError Description: {}",
                     loader_id, error_id, Loader::ResultStatus(error_id));
        return FailSession(state, fmt::format("Game load failed ({:04X}-{:04X}): {}", loader_id,
                                              error_id, Loader::ResultStatus(error_id)));
    }
    }
}

static bool ConnectMultiplayerIfRequested(const Core::LaunchParams& lp) {
    if (!lp.use_multiplayer) {
        return true;
    }
    auto member = Network::GetRoomMember().lock();
    if (!member) {
        LOG_ERROR(Network, "Could not access RoomMember");
        return false;
    }
    member->BindOnChatMessageReceived(OnMessageReceived);
    member->BindOnStatusMessageReceived(OnStatusMessageReceived);
    member->BindOnStateChanged(OnStateChanged);
    member->BindOnError(OnNetworkError);
    LOG_DEBUG(Network, "Start connection to {}:{} with nickname {}", lp.address, lp.port,
              lp.nickname);
    member->Join(lp.nickname, lp.address.c_str(), lp.port, 0, Network::NoPreferredIP, lp.password);
    return true;
}

static void RegisterSystemCallbacks(SdlState& state, bool gpui_requested) {
    state.system.RegisterExitCallback([&state, gpui_requested] {
        if (gpui_requested) {
            state.gpui_game_exit = true;
        }
    });

    // A game executing a program (e.g. restarting after a settings change) writes its launch state
    // to the restart handoff and quits with kRestartExitCode; the launcher boots the same file again
    // with EDEN_CLI_RESTART_HANDOFF set. Mirrors MainWindow::OnExecuteProgram.
    state.system.RegisterExecuteProgramCallback([system = &state.system](std::size_t program_index) {
        RestartHandoff handoff{
            .program_index = static_cast<s32>(program_index),
            .user_channel = system->GetUserChannel(),
        };
        const u64 previous_program_id = system->GetApplicationProcessProgramID();
        if (previous_program_id > static_cast<u64>(Service::AM::AppletProgramId::MaxProgramId)) {
            handoff.previous_program_index =
                static_cast<s32>(previous_program_id - FileSys::GetBaseTitleID(previous_program_id));
            handoff.program_id = previous_program_id;
        }
        // Without the handoff, a relaunch would boot as a frontend launch and clear temp storage.
        if (!WriteRestartHandoff(handoff)) {
            LOG_CRITICAL(Frontend, "ExecuteProgram: could not write {}, not restarting",
                         Common::FS::PathToUTF8String(RestartHandoffPath()));
            return;
        }
        LOG_INFO(Frontend, "ExecuteProgram: program index {}, exiting with code {} to restart",
                 program_index, kRestartExitCode);
        restart_requested = true;
    });

    // QLaunch launched applications (should) now reload shader cache.
    static std::mutex shader_cache_reload_mutex;
    state.system.RegisterApplicationChangedCallback([&state](u64 changed_program_id) {
        if (!Settings::values.use_disk_shader_cache.GetValue()) {
            return;
        }

        std::scoped_lock lk{shader_cache_reload_mutex};

        LOG_INFO(Frontend, "Reloading disk shader cache for {:016X}", changed_program_id);

        state.system.Pause();
        state.system.GPU().WaitForIdle();
        state.system.GPU().ObtainContext();

        state.system.Renderer().ReadRasterizer()->LoadDiskResources(
            changed_program_id, std::stop_token{},
            [](VideoCore::LoadCallbackStage, size_t, size_t) {});

        state.system.GPU().ReleaseContext();
        state.system.Run();
    });
}

static void StartMcpServerIfRequested([[maybe_unused]] SdlState& state,
                                      [[maybe_unused]] const Core::LaunchParams& lp) {
#ifdef YUZU_ENABLE_MCP
    // eden-cli starts the MCP server only when asked (--mcp), so unattended runs never collide
    // with a desktop emulator holding the port.
    if (!lp.mcp_enable) {
        return;
    }
    Mcp::ServerConfig mcp_config;
    mcp_config.port = lp.mcp_port.value_or(Settings::values.mcp_port.GetValue());
    mcp_config.allow_writes = lp.mcp_allow_writes || Settings::values.mcp_allow_writes.GetValue();
    mcp_config.bearer_token = Settings::values.mcp_token.GetValue();
    state.mcp_host = std::make_unique<CliMcpHost>(state.system, state.input_subsystem);
    state.mcp_server =
        std::make_unique<Mcp::Server>(state.system, *state.mcp_host, std::move(mcp_config));
    if (const std::string error = state.mcp_server->Start(); !error.empty()) {
        LOG_ERROR(Frontend, "MCP server: {}", error);
        state.mcp_server.reset();
    }
#endif
}

static void StartBootedSession(SdlState& state, const Core::LaunchParams& lp, bool gpui_requested) {
    // Core is loaded, start the GPU (makes the GPU contexts current to this thread)
    state.system.GPU().Start();
    state.system.GetCpuManager().OnGpuReady();

    if (Settings::values.use_disk_shader_cache.GetValue()) {
#ifdef EGLANTINE_CORE_NX2
        VideoCommon::ShaderWarm::RefreshWarmFiles(
            state.system, state.system.GetApplicationProcessProgramID(), {});
#endif
        state.system.Renderer().ReadRasterizer()->LoadDiskResources(
            state.system.GetApplicationProcessProgramID(), std::stop_token{},
            [](VideoCore::LoadCallbackStage, size_t value, size_t total) {});
    }

    RegisterSystemCallbacks(state, gpui_requested);

    if (state.gpui_session) {
        for (std::size_t index = 0; index < Settings::values.players.GetValue().size(); ++index) {
            state.system.HIDCore().GetEmulatedControllerByIndex(index)->SetHomeButtonEnabled(false);
        }
    }
    YuzuCmd::Tas::ConfigureFromLaunch(lp, state.input_subsystem);
    void(state.system.Run());
    if (state.system.DebuggerEnabled()) {
        state.system.InitializeDebugger();
    }

    StartMcpServerIfRequested(state, lp);

    if (state.gpui_session) {
        state.gpui_session->SetState(Gpui::SessionState::Running);
    }
}

extern "C" SDL_AppResult SDLCALL SDL_AppInit(void **appstate, int argc, char **argv) {
#ifdef _WIN32
    SetUnhandledExceptionFilter(WriteCrashDump);
    const char* crash_dump_directory = std::getenv("EDEN_NX2_CRASH_DUMP");
    const bool local_crash_dump = crash_dump_directory != nullptr && *crash_dump_directory != '\0';
#else
    constexpr bool local_crash_dump = false;
#endif
    YuzuCmd::NormalizePlatformEnv();

    WideArgv wide_argv{argc, argv};
    wchar_t** matched_argv_w = wide_argv.Matched(argc);
    const GpuiLaunchMode gpui_mode = DetectGpuiLaunchMode(argc, argv);
    const char* libretro_core =
        gpui_mode.session_requested ? std::getenv("EGLANTINE_GPUI_LIBRETRO") : nullptr;

    if (!libretro_core) {
        if (const auto result = TryDispatchExplicitNx2(argc, argv, wide_argv, gpui_mode.IsGpui())) {
            return *result;
        }
    }

    // SDL calls SDL_AppIterate back to back by default, which kept a host core at 100% polling
    // input; 240 Hz is plenty for input and the key script.
    SDL_SetHint(SDL_HINT_MAIN_CALLBACK_RATE, "240");
    SdlState* state = new SdlState();
    *appstate = state;

    std::unique_ptr<Gpui::Session> gpui_tool_session;
    if (!InitGpuiSession(gpui_mode, *state, gpui_tool_session)) {
        return SDL_APP_FAILURE;
    }
    if (const auto result = ValidateWideArgv(*state, wide_argv, gpui_mode.IsGpui())) {
        return *result;
    }
    RaiseOpenFileLimit();

    if (gpui_tool_session) {
        const bool success = RunGpuiTool(gpui_mode.tool, *gpui_tool_session, state->system, argc,
                                         argv, matched_argv_w);
        return success ? SDL_APP_SUCCESS : SDL_APP_FAILURE;
    }

    if (gpui_mode.session_requested) {
        ShiftSessionArgv(argc, argv, matched_argv_w);
    }

    if (const auto result = TryRunBuildWarm(*state, argc, argv, matched_argv_w,
                                            gpui_mode.session_requested, local_crash_dump)) {
        return *result;
    }

    const Core::LaunchParams lp = Core::ParseLaunchParams(state->system, argc, argv, matched_argv_w);
    if (const auto result = ValidateLaunchParams(*state, lp, gpui_mode.session_requested)) {
        return *result;
    }
    state->owned_config = std::make_unique<SdlConfig>(lp.config_path);
    state->config = state->owned_config.get();

    if (libretro_core) {
        wide_argv.Reset();
        StartHostDiagnostics(*state, gpui_mode.session_requested, local_crash_dump);
        return BootLibretroGame(*state, lp, libretro_core);
    }

    const BootTargetInfo target = InspectBootTarget(lp);
    if (const auto result = TryDispatchSwitch2Title(
            appstate, state, argc, argv, wide_argv, lp, gpui_mode.session_requested, target)) {
        return *result;
    }

    wide_argv.Reset();
    StartHostDiagnostics(*state, gpui_mode.session_requested, local_crash_dump);

    if (target.has_boot_target && target.is_classic_cartridge) {
        return BootClassicCartridge(*state, lp, target.extension);
    }
#ifdef EGLANTINE_HANDHELD_RUNTIME
    if (target.has_boot_target && target.is_handheld_rom) {
        return BootHandheldGame(*state, lp, target.extension);
    }
#endif

    if (const auto result = ConfigureAndRunCliCommands(lp)) {
        return *result;
    }
    if (const auto result = InitializeSystemAndWindow(*state, lp.fullscreen)) {
        return *result;
    }
    if (const auto result = LoadBootTitle(*state, lp)) {
        return *result;
    }
    if (!ConnectMultiplayerIfRequested(lp)) {
        return SDL_APP_FAILURE;
    }

    StartBootedSession(*state, lp, gpui_mode.session_requested);
    return SDL_APP_CONTINUE;
}

// EDEN_NX2_KEY_SCRIPT="seconds:code,seconds:-code,..." (or "@<file>"): press (code) or release (-code) keyboard
// keys, by SDL scancode, that many seconds after start. Lets hidden test runs drive menus.
double Nx2KeyClockSeconds(); // emu_window_sdl3.cpp

// EDEN_NX2_DIAG_DIR=<dir>: keys.txt there is read and removed while the game runs, for scripted
// control (tools/nx2/lab_ctl.py press). One entry per line: "<code>" press, "-<code>" release, or
// "<code> <milliseconds>" press and release after that long. Codes are SDL scancodes.
static void RunLiveKeys(InputCommon::InputSubsystem& input_subsystem, Core::System& system) {
    static const std::filesystem::path file = [] {
        const char* dir = std::getenv("EDEN_NX2_DIAG_DIR");
        return dir && *dir ? std::filesystem::path{dir} / "keys.txt" : std::filesystem::path{};
    }();
    if (file.empty()) {
        return;
    }
    static std::vector<std::pair<double, int>> releases;
    static double last_check = 0.0;
    const double now = Nx2KeyClockSeconds();
    std::erase_if(releases, [&](const std::pair<double, int>& release) {
        if (release.first > now) {
            return false;
        }
        input_subsystem.GetKeyboard()->ReleaseKey(static_cast<std::size_t>(release.second));
        return true;
    });
    if (now - last_check < 0.05) {
        return;
    }
    last_check = now;
    // Renamed first, so a writer replacing the file is never read halfway.
    const auto taken = std::filesystem::path{file}.replace_extension(".taken");
    std::error_code error;
    std::filesystem::rename(file, taken, error);
    if (error) {
        return;
    }
    std::ifstream in{taken};
    std::string line;
    while (std::getline(in, line)) {
        // "gpu low|high": sets the GPU accuracy, as the Qt app's Change GPU Mode hotkey.
        if (line.starts_with("gpu ")) {
            const bool high = line.substr(4) == "high";
            Settings::values.gpu_accuracy.SetValue(high ? Settings::GpuAccuracy::High
                                                        : Settings::GpuAccuracy::Low);
            system.ApplySettings();
            LOG_INFO(Frontend, "Live keys: GPU accuracy {}", high ? "high" : "low");
            continue;
        }
        int code = 0, milliseconds = -1;
        if (std::sscanf(line.c_str(), "%d %d", &code, &milliseconds) < 1 || code == 0) {
            continue;
        }
        LOG_INFO(Frontend, "Live keys: {} {}{}", code < 0 ? "release" : "press", code < 0 ? -code : code,
                 milliseconds >= 0 ? fmt::format(" for {} ms", milliseconds) : "");
        if (code < 0) {
            input_subsystem.GetKeyboard()->ReleaseKey(static_cast<std::size_t>(-code));
            continue;
        }
        input_subsystem.GetKeyboard()->PressKey(static_cast<std::size_t>(code));
        if (milliseconds >= 0) {
            releases.emplace_back(now + milliseconds / 1000.0, code);
        }
    }
    in.close();
    std::filesystem::remove(taken, error);
}

static void RunKeyScript(InputCommon::InputSubsystem& input_subsystem, Core::System& system) {
    struct KeyEvent {
        double seconds; // when frame is 0
        u64 frame;      // "f<frame>:code": after that many presents
        int code;
    };
    static const std::vector<KeyEvent> script = [] {
        std::vector<KeyEvent> events;
        if (const char* text = std::getenv("EDEN_NX2_KEY_SCRIPT")) {
            // "@<file>" reads the list from a file: long scripts in the environment slow down
            // every getenv in the process.
            std::string list{text};
            if (!list.empty() && list[0] == '@') {
                std::ifstream file{list.substr(1)};
                list.assign(std::istreambuf_iterator<char>{file}, {});
            }
            size_t start = 0;
            while (start < list.size()) {
                const size_t end = (std::min)(list.find(',', start), list.size());
                const std::string item = list.substr(start, end - start);
                if (const size_t colon = item.find(':'); colon != std::string::npos) {
                    const std::string when = item.substr(0, colon);
                    const int code = std::stoi(item.substr(colon + 1));
                    if (!when.empty() && when[0] == 'f') {
                        events.push_back({0.0, std::stoull(when.substr(1)), code});
                    } else {
                        events.push_back({std::stod(when), 0, code});
                    }
                }
                start = end + 1;
            }
        }
        return events;
    }();
    static size_t next = 0;
    const double elapsed = Nx2KeyClockSeconds();
#ifdef EGLANTINE_CORE_NX2
    const u64 frame = Core::g_nx2_present_count.load();
#else
    const u64 frame = 0;
#endif
    while (next < script.size() && (script[next].frame != 0 ? script[next].frame <= frame
                                                            : script[next].seconds <= elapsed)) {
        const int code = script[next].code;
        LOG_INFO(Frontend, "Key script: {} key {} at {:.1f} s (frame {})",
                 code < 0 ? "release" : "press", code < 0 ? -code : code, elapsed, frame);
        if (code < 0) {
            input_subsystem.GetKeyboard()->ReleaseKey(static_cast<std::size_t>(-code));
        } else {
            input_subsystem.GetKeyboard()->PressKey(static_cast<std::size_t>(code));
        }
        ++next;
    }
    RunLiveKeys(input_subsystem, system);
}

// Binds the Switch 2 controllers that the driver found to player slots, so a controller that is
// plugged in while the game is running is picked up as well. Runs about once per second:
// SDL_AppIterate runs up to 240 times per second and this pass touches the settings.
static void CheckSwitch2AutoPair(SdlState* state) {
    constexpr auto kInterval = std::chrono::seconds(1);
    const auto now = std::chrono::steady_clock::now();
    if (now - state->last_switch2_auto_pair < kInterval) {
        return;
    }
    state->last_switch2_auto_pair = now;

    auto* switch2 = state->input_subsystem.GetSwitch2();
    if (switch2 == nullptr) {
        // The driver is disabled (Settings::values.enable_switch2_driver).
        return;
    }

    static const auto keyboard_defaults = InputCommon::MakeDefaultKeyboardPlayer(
        SdlConfig::default_buttons, SdlConfig::default_analogs, SdlConfig::default_stick_mod,
        SdlConfig::default_motions);
    const auto changed = state->switch2_auto_pair.Apply(
        *switch2, InputCommon::PlayerOneUsesDefaultKeyboard(keyboard_defaults));
    if (changed.empty()) {
        return;
    }

    for (const auto& player : changed) {
        const std::string name = player.device_name.empty() ? player.device_id : player.device_name;
        if (player.disconnected) {
            LOG_INFO(Frontend, "Switch 2 auto-pair: {} disconnected from Player {}", name,
                     player.player_index + 1);
        } else if (player.reconnected) {
            LOG_INFO(Frontend, "Switch 2 auto-pair: {} reconnected to Player {}", name,
                     player.player_index + 1);
        } else {
            LOG_INFO(Frontend, "Switch 2 auto-pair: {} bound to Player {}", name,
                     player.player_index + 1);
        }
    }

    // Let the running game see the new binding.
    if (state->system.IsPoweredOn()) {
        state->system.HIDCore().ReloadInputDevices();
    }

    // Keep the binding for the next start.
    if (state->config != nullptr) {
        state->config->SaveAllValues();
    }
}

static void UpdateGpuiHome(SdlState& state) {
    auto& session = *state.gpui_session;
    const bool pressed = state.gpui_key_held || state.gpui_controller_held.has_value() ||
                         state.gpui_mapped_home_held;
    if (std::exchange(state.gpui_home_down, pressed) == pressed) {
        return;
    }
    if (pressed && session.GetState() == Gpui::SessionState::Running &&
        state.emu_window->HasInputFocus()) {
        state.gpui_home_announced = true;
        session.SendEvent("home_requested");
    } else if (!pressed && std::exchange(state.gpui_home_announced, false)) {
        session.SendEvent("home_released");
    }
}

static std::string_view TasStateName(InputCommon::TasInput::TasState state) noexcept {
    switch (state) {
    case InputCommon::TasInput::TasState::Running:
        return "running";
    case InputCommon::TasInput::TasState::Recording:
        return "recording";
    case InputCommon::TasInput::TasState::Stopped:
        return "stopped";
    }
    return "stopped";
}

static void EmitGpuiTasStatus(SdlState& state, bool force,
                              std::optional<std::string_view> saved_path = std::nullopt) {
    if (!state.gpui_session) {
        return;
    }
    const auto snap = YuzuCmd::Tas::GetSnapshot(state.input_subsystem);
    const auto now = std::chrono::steady_clock::now();
    const bool state_changed = snap.state != state.last_tas_snapshot.state ||
                               snap.total_frames != state.last_tas_snapshot.total_frames;
    const bool active_tick = snap.state != InputCommon::TasInput::TasState::Stopped &&
                             snap.frame != state.last_tas_snapshot.frame &&
                             (now - state.last_tas_push >= std::chrono::milliseconds{250});
    if (!force && !saved_path && !state_changed && !active_tick) {
        return;
    }
    state.last_tas_push = now;
    state.last_tas_snapshot = snap;
    state.gpui_session->TasStatus(TasStateName(snap.state), snap.frame, snap.total_frames,
                                  saved_path);
}

static bool RunGpuiSession(SdlState& state) {
    auto& session = *state.gpui_session;
    using enum Gpui::SessionState;

    if (state.swkbd_controller) {
        state.swkbd_controller->DrainGpuiEvents(session, state.emu_window.get());
    }
    std::vector<Gpui::Request> requests;
    if (state.gpui_game_exit || !session.Poll(requests)) {
        if (state.swkbd_controller) {
            state.swkbd_controller->CloseNormal();
        }
        session.SetState(Stopping);
        return false;
    }
    state.gpui_mapped_home_held = false;
    for (std::size_t index = 0; index < Settings::values.players.GetValue().size(); ++index) {
        if (state.system.HIDCore().GetEmulatedControllerByIndex(index)->GetHomeButtonValue()) {
            state.gpui_mapped_home_held = true;
            break;
        }
    }
    UpdateGpuiHome(state);
    for (const auto& request : requests) {
        if (session.GetState() == Stopping) {
            session.Reply(request.id, request.command == Gpui::Command::Stop
                                          ? std::string_view{}
                                          : "The game is stopping");
            continue;
        }
        switch (request.command) {
        case Gpui::Command::Pause:
            if (session.GetState() == Running) {
                state.system.Pause();
                state.input_subsystem.GetKeyboard()->ReleaseAllKeys();
                if (!state.emu_window->SetSessionVisible(false)) {
                    LOG_WARNING(Frontend, "Could not hide the paused game window: {}", SDL_GetError());
                }
                session.SetState(Paused);
            }
            break;
        case Gpui::Command::Resume:
            if (session.GetState() == Paused) {
                if (!state.emu_window->SetSessionVisible(true)) {
                    session.Reply(request.id, "Could not restore the game window");
                    continue;
                }
                state.system.Run();
                session.SetState(Running);
            }
            break;
        case Gpui::Command::Stop:
            if (state.swkbd_controller) {
                state.swkbd_controller->CloseNormal();
            }
            session.SetState(Stopping);
            break;
        case Gpui::Command::SetViewport:
            if (!state.emu_window->SetViewport(request.viewport_x, request.viewport_y,
                                               request.viewport_width, request.viewport_height)) {
                session.Reply(request.id, "Could not resize the game viewport");
                continue;
            }
            break;
        case Gpui::Command::SwkbdSubmit: {
            if (!state.swkbd_controller) {
                session.Reply(request.id, "Software keyboard is not available");
                continue;
            }
            std::string error;
            if (!state.swkbd_controller->Submit(request.swkbd_request_id, request.swkbd_text,
                                                request.swkbd_confirmed, error, request.swkbd_edit)) {
                session.Reply(request.id, error);
                continue;
            }
            break;
        }
        case Gpui::Command::SwkbdCancel: {
            if (!state.swkbd_controller) {
                session.Reply(request.id, "Software keyboard is not available");
                continue;
            }
            std::string error;
            if (!state.swkbd_controller->Cancel(request.swkbd_request_id, error)) {
                session.Reply(request.id, error);
                continue;
            }
            break;
        }
        case Gpui::Command::TasRecordToggle: {
            const auto res = YuzuCmd::Tas::ToggleRecord(state.system, state.input_subsystem);
            if (!res.ok) {
                session.Reply(request.id, res.message);
                continue;
            }
            if (state.emu_window) {
                state.emu_window->RequestTitleRefresh();
            }
            EmitGpuiTasStatus(state, true, res.saved_path);
            break;
        }
        case Gpui::Command::TasPlayToggle: {
            const auto res = YuzuCmd::Tas::TogglePlay(state.system, state.input_subsystem);
            if (!res.ok) {
                session.Reply(request.id, res.message);
                continue;
            }
            if (state.emu_window) {
                state.emu_window->RequestTitleRefresh();
            }
            EmitGpuiTasStatus(state, true);
            break;
        }
        case Gpui::Command::TasReset: {
            const auto res = YuzuCmd::Tas::ResetScript(state.input_subsystem);
            if (!res.ok) {
                session.Reply(request.id, res.message);
                continue;
            }
            if (state.emu_window) {
                state.emu_window->RequestTitleRefresh();
            }
            EmitGpuiTasStatus(state, true);
            break;
        }
        case Gpui::Command::SaveState:
        case Gpui::Command::LoadState:
        case Gpui::Command::SetFastForward:
        case Gpui::Command::RewindStep:
        case Gpui::Command::SetVideoOptions:
        case Gpui::Command::SetCheats:
        case Gpui::Command::Reset:
            session.Reply(request.id, "This command is only supported in GBA sessions");
            continue;
        }
        session.Reply(request.id);
    }
    if (state.swkbd_controller) {
        state.swkbd_controller->DrainGpuiEvents(session, state.emu_window.get());
    }
    EmitGpuiTasStatus(state, false);
    return session.GetState() != Stopping;
}

static bool HandleGpuiHome(SdlState& state, const SDL_Event& event) {
    switch (event.type) {
    case SDL_EVENT_KEY_DOWN:
        if (event.key.scancode == state.gpui_home_key) {
            if (!event.key.repeat) {
                state.gpui_key_held = true;
                UpdateGpuiHome(state);
            }
            return true;
        }
        break;
    case SDL_EVENT_KEY_UP:
        if (event.key.scancode == state.gpui_home_key) {
            state.gpui_key_held = false;
            UpdateGpuiHome(state);
            return true;
        }
        break;
    case SDL_EVENT_WINDOW_FOCUS_LOST:
        state.gpui_key_held = false;
        UpdateGpuiHome(state);
        break;
    case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
        if (event.gbutton.button == state.gpui_home_button && !state.gpui_controller_held) {
            state.gpui_controller_held = event.gbutton.which;
            UpdateGpuiHome(state);
        }
        break;
    case SDL_EVENT_GAMEPAD_BUTTON_UP:
        if (event.gbutton.button == state.gpui_home_button &&
            state.gpui_controller_held == event.gbutton.which) {
            state.gpui_controller_held.reset();
            UpdateGpuiHome(state);
        }
        break;
    case SDL_EVENT_GAMEPAD_REMOVED:
        if (state.gpui_controller_held == event.gdevice.which) {
            state.gpui_controller_held.reset();
            UpdateGpuiHome(state);
        }
        break;
    default:
        break;
    }
    return false;
}

extern "C" SDL_AppResult SDLCALL SDL_AppIterate(void *appstate) {
    SdlState *state = (SdlState *)appstate;
    if (state->host_session) {
        return state->host_session->Iterate();
    }
    if (state->gpui_session && !RunGpuiSession(*state)) {
        return SDL_APP_SUCCESS;
    }
    if (!state->gpui_session || state->gpui_session->GetState() == Gpui::SessionState::Running) {
        RunKeyScript(state->input_subsystem, state->system);
    }
    if (state->gpui_session && !state->gpui_controller_claimed) {
        if (const auto* switch2 = state->input_subsystem.GetSwitch2()) {
            for (const auto& device : switch2->GetConnectedDevices()) {
                if (device.transport == InputCommon::Switch2::TransportType::Ble) {
                    state->gpui_controller_claimed = true;
                    state->gpui_session->SendEvent("controller_claimed");
                    break;
                }
            }
        }
    }
    CheckSwitch2AutoPair(state);
#ifdef YUZU_ENABLE_MCP
    if (state->mcp_host) {
        state->mcp_host->DrainMainThread();
        if (state->mcp_host->QuitRequested()) {
            return SDL_APP_SUCCESS;
        }
    }
#endif
    if (!state->gpui_session && state->swkbd_controller && state->emu_window) {
        state->swkbd_controller->DrainSdlEvents(state->emu_window->GetRenderWindow());
    }
    if (state->emu_window &&
        !(state->swkbd_controller && state->swkbd_controller->IsSdlActive())) {
        state->emu_window->ApplyPendingTitle();
    }
    if (restart_requested) {
        return SDL_APP_SUCCESS;
    }
    return state->emu_window && state->emu_window->IsOpen() ? SDL_APP_CONTINUE : SDL_APP_SUCCESS;
}
extern "C" SDL_AppResult SDLCALL SDL_AppEvent(void *appstate, SDL_Event *event) {
    SdlState *state = (SdlState *)appstate;
    if (state->host_session) {
        return state->host_session->Event(*event);
    }
    if (state->emu_window) {
        if (!state->gpui_session && state->swkbd_controller &&
            state->swkbd_controller->HandleSdlEvent(*event, state->emu_window->GetRenderWindow())) {
            return SDL_APP_CONTINUE;
        }
        if (state->gpui_session) {
            if (HandleGpuiHome(*state, *event)) {
                return SDL_APP_CONTINUE;
            }
            if (state->gpui_session->GetState() == Gpui::SessionState::Paused &&
                event->type >= SDL_EVENT_KEY_DOWN && event->type <= SDL_EVENT_FINGER_CANCELED) {
                return SDL_APP_CONTINUE;
            }
        }
        if (YuzuCmd::Tas::ActionResult tas_result;
            YuzuCmd::Tas::HandleSdlHotkey(*event, state->system, state->input_subsystem,
                                          &tas_result)) {
            state->emu_window->RequestTitleRefresh();
            if (state->gpui_session) {
                EmitGpuiTasStatus(*state, true, tas_result.saved_path);
            }
            return SDL_APP_CONTINUE;
        }
        state->emu_window->OnEvent(*event);
    }
    return SDL_APP_CONTINUE;
}
extern "C" void SDLCALL SDL_AppQuit(void *appstate, SDL_AppResult result) {
    SdlState *state = (SdlState *)appstate;
    if (!state) {
        return;
    }
    if (state->host_session) {
        state->host_session->Finish(result);
        delete state;
        Common::Log::Stop();
        return;
    }
    auto gpui_session = std::move(state->gpui_session);
    if (gpui_session) {
        if (result == SDL_APP_FAILURE && !state->gpui_start_error) {
            gpui_session->Error("The gameplay host failed. See the emulator log for details.");
        }
        gpui_session->SetState(Gpui::SessionState::Stopping);
        LOG_DEBUG(Frontend, "Stopping GPUI gameplay session");
    }
#ifdef YUZU_ENABLE_MCP
    state->mcp_server.reset(); // stops serving before the system goes away
    state->mcp_host.reset();
#endif
    if (state->swkbd_controller) {
        state->swkbd_controller->CloseNormal();
    }
    YuzuCmd::Tas::SaveIfRecording(state->input_subsystem);
    state->system.DetachDebugger();
    // SDL calls this even when SDL_AppInit never powered the system on (no ROM given, --help or
    // --version): the kernel is uninitialised then, and Pause()/ShutdownMainProcess() would
    // dereference it.
    if (state->system.IsPoweredOn()) {
        if (!gpui_session) {
            state->system.Pause();
        }
        // GPUI can stop immediately after boot. Core shutdown requests cancellation before
        // pausing, so startup work can release its waits before the emulation threads stop.
        state->system.ShutdownMainProcess();
    }
    if (gpui_session) {
        LOG_DEBUG(Frontend, "Releasing GPUI gameplay host resources");
    }
    const bool network_initialized = state->network_initialized;
    delete state;
    if (network_initialized) {
        Network::Shutdown();
    }
    if (gpui_session) {
        gpui_session->SetState(Gpui::SessionState::Stopped);
    }
    Common::Log::Stop();
    if (restart_requested) {
        // SDL3 maps SDL_APP_SUCCESS to exit code 0; quit SDL ourselves to return the restart code.
        SDL_Quit();
        std::exit(kRestartExitCode);
    }
}

#ifdef EGLANTINE_CORE_LIBRARY
static int SDLCALL RunSdlMainCallbacks(int argc, char* argv[]) {
    return SDL_EnterAppMainCallbacks(argc, argv, SDL_AppInit, SDL_AppIterate, SDL_AppEvent,
                                     SDL_AppQuit);
}

#if defined(_WIN32)
#define EGLANTINE_CORE_EXPORT __declspec(dllexport)
#else
#define EGLANTINE_CORE_EXPORT __attribute__((visibility("default")))
#endif

extern "C" EGLANTINE_CORE_EXPORT int eglantine_core_main(int argc, char** argv) {
    return SDL_RunApp(argc, argv, RunSdlMainCallbacks, nullptr);
}
#endif

#define VMA_IMPLEMENTATION
#include "video_core/vulkan_common/vma.h"
