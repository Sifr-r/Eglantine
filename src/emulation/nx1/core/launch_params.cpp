// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include <cctype>
#include <cstdio>
#include <cstring>
#include <regex>
#include <vector>

#include <fmt/format.h>

#include "common/assert.h"
#include "common/logging.h"
#include "common/settings.h"
#include "common/string_util.h"
#include "common/scm_rev.h"
#include "core/core.h"
#include "core/hle/service/acc/profile_manager.h"
#include "core/launch_params.h"

#undef _UNICODE
#include <getopt.h>
#ifndef _MSC_VER
#include <unistd.h>
#endif

namespace Core {

/// Parses a whole decimal TCP port (1-65535); nullopt for anything else.
static std::optional<u16> ParsePort(const char* text) {
    char* end = nullptr;
    const unsigned long port = std::strtoul(text, &end, 10);
    if (end == text || *end != '\0' || port == 0 || port > 65535) {
        return std::nullopt;
    }
    return static_cast<u16>(port);
}

/// Parses the command line options into a LaunchParams.
LaunchParams ParseLaunchParams(Core::System& system, int argc, char *argv[], wchar_t *argv_w[]) noexcept {
    LaunchParams p{};
    if (argc <= 0 || argv == nullptr) {
        return p;
    }

#if defined(__APPLE__) || defined(__FreeBSD__) || defined(__OpenBSD__) || defined(__NetBSD__)
    optreset = 1;
    optind = 1;
#else
    optind = 0;
#endif

    char** parse_argv = argv;
#ifdef _WIN32
    std::vector<std::string> utf8_args;
    std::vector<char*> utf8_argv;
    if (argv_w != nullptr) {
        utf8_args.reserve(static_cast<std::size_t>(argc));
        utf8_argv.reserve(static_cast<std::size_t>(argc) + 1);
        for (int i = 0; i < argc; ++i) {
            utf8_args.push_back(argv_w[i] != nullptr ? Common::UTF16ToUTF8(argv_w[i])
                                                     : std::string{});
            utf8_argv.push_back(utf8_args.back().data());
        }
        utf8_argv.push_back(nullptr);
        parse_argv = utf8_argv.data();
    }
#else
    (void)argv_w;
#endif

    constexpr int core_option = 0x108;
    constexpr int tas_record_option = 0x109;
    constexpr int tas_play_option = 0x10a;
    constexpr int tas_loop_option = 0x10b;
    int option_index = 0;
    static struct option long_options[] = {
        // clang-format off
        {"debug", optional_argument, 0, 'd'},
        {"config", required_argument, 0, 'c'},
        {"fullscreen", no_argument, 0, 'f'},
        {"help", no_argument, 0, 'h'},
        {"game", required_argument, 0, 'g'},
        {"multiplayer", required_argument, 0, 'm'},
        {"program", optional_argument, 0, 'p'},
        {"user", required_argument, 0, 'u'},
        {"version", no_argument, 0, 'v'},
        {"input-profile", required_argument, 0, 'i'},
        {"null-render", no_argument, 0, 'n'},
        {"singlecore", no_argument, 0, 's'},
        {"filter", no_argument, 0, 'x'},
        {"mcp", no_argument, 0, 'M'},
        {"mcp-port", required_argument, 0, 'P'},
        {"mcp-allow-writes", no_argument, 0, 'W'},
        {"pack-nup", required_argument, 0, 'N'},
        {"unpack-nup", required_argument, 0, 'U'},
        {"edit-nup", required_argument, 0, 'E'},
        {"nup-name", required_argument, 0, 0x100},
        {"nup-icon", required_argument, 0, 0x101},
        {"nup-version", required_argument, 0, 0x102},
        {"nup-publisher", required_argument, 0, 0x103},
        {"clear-nup-name", no_argument, 0, 0x104},
        {"clear-nup-icon", no_argument, 0, 0x105},
        {"clear-nup-version", no_argument, 0, 0x106},
        {"clear-nup-publisher", no_argument, 0, 0x107},
        {"core", required_argument, 0, core_option},
        {"tas-record", required_argument, 0, tas_record_option},
        {"tas-play", required_argument, 0, tas_play_option},
        {"tas-loop", no_argument, 0, tas_loop_option},
        {0, 0, 0, 0},
        // clang-format on
    };

    while (true) {
        // -d takes an optional port (-d1234); -i takes the input profile. Both read optarg but
        // were declared without arguments, so optarg was null and they crashed.
        const int arg =
            getopt_long(argc, parse_argv, "d::c:fhg:m:p:u:vi:nsx", long_options, &option_index);
        if (arg == -1) {
            break;
        }
        switch (arg) {
        case 'd':
            // Without a port, the configured one is used (the config is not loaded yet).
            p.enable_gdbstub = true;
            if (optarg != nullptr) {
                if (const auto port = ParsePort(optarg)) {
                    p.override_gdb_port = *port;
                } else {
                    LOG_ERROR(Frontend, "Invalid --debug port '{}', using the configured port",
                              optarg);
                }
            }
            break;
        case 'c':
            p.config_path = optarg;
            break;
        case 'f':
            p.fullscreen = true;
            LOG_INFO(Frontend, "Starting in fullscreen mode...");
            break;
        case 'h':
            p.print_help = true;
            break;
        case 'g':
            p.filepath = std::string(optarg);
            break;
        case 'M':
            p.mcp_enable = true;
            break;
        case 'P':
            p.mcp_enable = true;
            if (const auto port = ParsePort(optarg)) {
                p.mcp_port = *port;
            } else {
                LOG_ERROR(Frontend, "Invalid --mcp-port '{}', using the configured port", optarg);
            }
            break;
        case 'W':
            p.mcp_allow_writes = true;
            break;
        case 'N':
            p.pack_nup_source = std::string(optarg);
            break;
        case 'U':
            p.unpack_nup_source = std::string(optarg);
            break;
        case 'E':
            p.edit_nup_source = std::string(optarg);
            break;
        case 0x100:
            p.edit_nup_name = std::string(optarg);
            break;
        case 0x101:
            p.edit_nup_icon = std::string(optarg);
            break;
        case 0x102:
            p.edit_nup_version = std::string(optarg);
            break;
        case 0x103:
            p.edit_nup_publisher = std::string(optarg);
            break;
        case 0x104:
            p.edit_nup_name = std::string{};
            break;
        case 0x105:
            p.edit_nup_icon = std::string{};
            break;
        case 0x106:
            p.edit_nup_version = std::string{};
            break;
        case 0x107:
            p.edit_nup_publisher = std::string{};
            break;
        case tas_record_option:
            p.tas_record_path = std::string(optarg);
            break;
        case tas_play_option:
            p.tas_play_path = std::string(optarg);
            break;
        case tas_loop_option:
            p.tas_loop = true;
            break;
        case '?':
            if (optopt == core_option) {
                p.invalid_core.emplace();
            }
            break;
        case core_option: {
            std::string value = optarg != nullptr ? std::string{optarg} : std::string{};
            for (char& ch : value) {
                ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
            }
            if (value == "nx1") {
                p.core_selection = CoreSelection::Nx1;
                p.invalid_core.reset();
            } else if (value == "nx2") {
                p.core_selection = CoreSelection::Nx2;
                p.invalid_core.reset();
            } else if (value == "auto") {
                p.core_selection = CoreSelection::Auto;
                p.invalid_core.reset();
            } else {
                p.invalid_core = optarg != nullptr ? std::string{optarg} : std::string{};
                LOG_ERROR(Frontend, "Invalid --core '{}', expected nx1, nx2 or auto", *p.invalid_core);
            }
            break;
        }
        case 'i': {
            p.input_profile = std::string(optarg);
            break;
        }
        case 'm': {
            p.use_multiplayer = true;
            const std::string str_arg(optarg);
            // regex to check if the format is nickname:password@ip:port
            // with optional :password
            const std::regex re("^([^:]+)(?::(.+))?@([^:]+)(?::([0-9]+))?$");
            if (std::regex_match(str_arg, re)) {
                std::smatch match;
                std::regex_search(str_arg, match, re);
                ASSERT(match.size() == 5);
                p.nickname = match[1];
                p.password = match[2];
                p.address = match[3];
                if (!match[4].str().empty()) {
                    p.port = u16(std::strtoul(match[4].str().c_str(), nullptr, 0));
                }
                std::regex nickname_re("^[a-zA-Z0-9._\\- ]+$");
                ASSERT(std::regex_match(p.nickname, nickname_re) &&
                       "Nickname is not valid. Must be 4 to 20 alphanumeric characters");
                ASSERT(!p.address.empty() && "Address is empty");
            }
            break;
        }
        case 'p':
            if (optarg && optarg[0] != '\0') {
                p.program_args = std::string(optarg);
            }
            break;
        case 'u': {
            // Launch game with a specific user
            const bool is_number =
                optarg != nullptr && optarg[0] != '\0' &&
                std::isdigit(static_cast<unsigned char>(optarg[0])) != 0;
            if (is_number) {
                p.selected_user = std::atoi(optarg);
            } else if (optarg != nullptr) {
                // try to look it up by username, only finds the first username that matches.
                auto const user_idx = system.GetProfileManager().GetUserIndex(optarg);
                if (user_idx != std::nullopt) {
                    p.selected_user = static_cast<int>(user_idx.value());
                } else {
                    LOG_ERROR(Frontend, "Invalid user argument '{}'", optarg);
                    break;
                }
            } else {
                break;
            }
            if (system.GetProfileManager().UserExistsIndex(*p.selected_user)) {
                Settings::values.current_user = s32(*p.selected_user);
            } else {
                LOG_ERROR(Frontend, "Selected user {} doesn't exist", *p.selected_user);
            }
            break;
        }
        case 'v':
            p.print_version = true;
            break;
        case 'n':
            p.force_null_render = true;
            break;
        case 's':
            p.force_single_core = true;
            break;
        case 'x':
            if (optind < argc) {
                p.log_filter = parse_argv[optind];
                ++optind;
            }
            break;
        }
    }
    while (optind < argc) {
        // only kept due to shortcuts made by Qt frontend which use "-qlaunch"
        if (strcmp(parse_argv[optind], "-hlaunch") == 0) {
            p.launch_hlaunch = true;
        } else if (strcmp(parse_argv[optind], "-qlaunch") == 0) {
            p.launch_qlaunch = true;
        } else if (strcmp(parse_argv[optind], "-setup") == 0) {
            p.launch_setup = true;
        } else {
            p.filepath = parse_argv[optind];
        }
        optind++;
    }
    p.argv0 = parse_argv[0] != nullptr ? parse_argv[0] : "";
    return p;
}

/// Applies the parsed command line options to the log filter and settings.
void ApplyLaunchParams(LaunchParams const& lp) noexcept {
    // apply the log_filter setting
    // the logger was initialized before and doesn't pick up the filter on its own
    Common::Log::Filter filter{};
    filter.ParseFilterString(lp.log_filter.value_or(Settings::values.log_filter.GetValue()));
    Common::Log::SetGlobalFilter(filter);

    if (!lp.program_args.empty()) {
        Settings::values.program_args = lp.program_args;
    }
    if (!lp.input_profile.empty()) {
        auto& players = Settings::values.players.GetValue();
        players[0].profile_name = lp.input_profile;
    }
    if (lp.selected_user.has_value()) {
        Settings::values.current_user = std::clamp(*lp.selected_user, 0, 7);
    }
    if (lp.enable_gdbstub) {
        Settings::values.use_gdbstub = true;
    }
    if (lp.override_gdb_port.has_value()) {
        Settings::values.gdbstub_port = *lp.override_gdb_port;
    }
    if (lp.force_single_core) {
        Settings::values.use_multi_core = false;
    }
    if (lp.force_null_render) {
        Settings::values.renderer_backend = Settings::RendererBackend::Null;
    }

    if (lp.print_version) {
        const std::string version_text =
            fmt::format("Eden {} {}", Common::g_scm_branch, Common::g_scm_desc);
        LOG_INFO(Frontend, "{}", version_text);
        fmt::print("{}\n", version_text);
        std::fflush(stdout);
    }
    if (lp.print_help) {
        const std::string help_text = fmt::format(
            "Usage: {}"
            " [options] <filename>\n"
            "-c, --config          Load the specified configuration file\n"
            "--core <auto|nx1|nx2> Select the emulation core (default: auto)\n"
            "-f, --fullscreen      Start in fullscreen mode\n"
            "-g, --game            File path of the game to load\n"
            "-h, --help            Display this help and exit\n"
            "-m, --multiplayer=nick:password@address:port"
            " Nickname, password, address and port for multiplayer\n"
            "-p, --program         Pass following string as arguments to executable\n"
            "-u, --user            Select a specific user profile from 0 to 7\n"
            "-d, --debug           Run the GDB stub on a port from 1 to 65535\n"
            "-v, --version         Output version information and exit\n"
            "--pack-nup <dump> [<out.nup>]"
            " Pack a loose dump with all its updates and DLC into a NUP file and exit\n"
            "--unpack-nup <file.nup> [<out_dir>]"
            " Extract a NUP back into a loose dump and exit\n"
            "--edit-nup <file.nup> [--nup-name NAME --nup-icon PATH --nup-version VER"
            " --nup-publisher NAME --clear-nup-name --clear-nup-icon --clear-nup-version"
            " --clear-nup-publisher]"
            " Rewrite default-language NUP metadata in place and exit\n"
            "--tas-record <file>   Start recording TAS input to <file> on boot\n"
            "--tas-play <file>     Play back TAS script <file> on boot\n"
            "--tas-loop            Loop TAS script playback\n",
            lp.argv0
        );
        LOG_INFO(Frontend, "{}", help_text);
        fmt::print("{}", help_text);
        std::fflush(stdout);
    }
}

}
