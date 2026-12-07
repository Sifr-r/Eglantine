// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// SPDX-FileCopyrightText: Copyright 2022 yuzu Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <algorithm>
#include <atomic>
#include <cctype>
#include <charconv>
#include <limits>
#include <numeric>
#include <optional>
#include <thread>

#include "common/hex_util.h"
#include "common/logging.h"
#include "common/scope_exit.h"
#include "common/settings.h"
#include "common/string_util.h"
#include "core/arm/arm_interface.h"
#include "core/arm/debug.h"
#include "core/core.h"
#include "core/debugger/gdbstub.h"
#include "core/debugger/gdbstub_arch.h"
#include "core/hle/kernel/k_page_table.h"
#include "core/hle/kernel/k_process.h"
#include "core/hle/kernel/k_event.h"
#include "core/hle/kernel/k_readable_event.h"
#include "core/hle/kernel/k_thread.h"
#include "core/hle/service/kernel_helpers.h"
#include "core/loader/loader.h"
#include "core/memory.h"

namespace Core {

constexpr char GDB_STUB_START = '$';
constexpr char GDB_STUB_END = '#';
constexpr char GDB_STUB_ACK = '+';
constexpr char GDB_STUB_NACK = '-';
constexpr char GDB_STUB_INT3 = 0x03;
constexpr int GDB_STUB_SIGTRAP = 5;

constexpr char GDB_STUB_REPLY_ERR[] = "E01";
constexpr char GDB_STUB_REPLY_OK[] = "OK";
constexpr char GDB_STUB_REPLY_EMPTY[] = "";

static u8 CalculateChecksum(std::string_view data) {
    return std::accumulate(data.begin(), data.end(), u8{0},
                           [](u8 lhs, u8 rhs) { return static_cast<u8>(lhs + rhs); });
}

static bool ParseHexU64(std::string_view sv, u64& out) {
    if (sv.empty()) {
        return false;
    }
    u64 value{};
    const auto [ptr, ec] = std::from_chars(sv.data(), sv.data() + sv.size(), value, 16);
    if (ec != std::errc{} || ptr != sv.data() + sv.size()) {
        return false;
    }
    out = value;
    return true;
}

static bool ParseHexSizeT(std::string_view sv, size_t& out) {
    u64 value{};
    if (!ParseHexU64(sv, value) || value > (std::numeric_limits<size_t>::max)()) {
        return false;
    }
    out = static_cast<size_t>(value);
    return true;
}

static std::string EscapeGDB(std::string_view data) {
    std::string escaped;
    for (char const c : data)
        switch (c) {
        case '#': escaped += "}\x03"; break;
        case '$': escaped += "}\x04"; break;
        case '*': escaped += "}\x0a"; break;
        case '}': escaped += "}\x5d"; break;
        default: escaped += c; break;
        }
    return escaped;
}

static std::string EscapeXML(std::string_view data) {
    std::u32string converted = U"[Encoding error]";
    try {
        converted = Common::UTF8ToUTF32(data);
    } catch (std::range_error&) {
    }

    std::string escaped;
    for (char32_t const c : converted)
        switch (c) {
        case '&': escaped += "&amp;"; break;
        case '"': escaped += "&quot;"; break;
        case '<': escaped += "&lt;"; break;
        case '>': escaped += "&gt;"; break;
        default:
            if (c > 0x7f) {
                escaped += fmt::format("&#{};", u32(c));
            } else {
                escaped += char(c);
            }
            break;
        }
    return escaped;
}

GDBStub::GDBStub(DebuggerBackend& backend_, Core::System& system_, Kernel::KProcess* debug_process_)
    : DebuggerFrontend(backend_), system{system_}, debug_process{debug_process_} {
    if (debug_process->Is64Bit()) {
        arch = std::make_unique<GDBStubA64>();
    } else {
        arch = std::make_unique<GDBStubA32>();
    }
}

GDBStub::~GDBStub() = default;

void GDBStub::Connected() {}

void GDBStub::ShuttingDown() {}

void GDBStub::Stopped(Kernel::KThread* thread) {
    SendReply(arch->ThreadStatus(thread, GDB_STUB_SIGTRAP));
}

void GDBStub::Watchpoint(Kernel::KThread* thread, const Kernel::DebugWatchpoint& watch) {
    const auto status{arch->ThreadStatus(thread, GDB_STUB_SIGTRAP)};

    switch (watch.type) {
    case Kernel::DebugWatchpointType::Read:
        SendReply(fmt::format("{}rwatch:{:x};", status, GetInteger(watch.start_address)));
        break;
    case Kernel::DebugWatchpointType::Write:
        SendReply(fmt::format("{}watch:{:x};", status, GetInteger(watch.start_address)));
        break;
    case Kernel::DebugWatchpointType::ReadOrWrite:
    default:
        SendReply(fmt::format("{}awatch:{:x};", status, GetInteger(watch.start_address)));
        break;
    }
}

std::vector<DebuggerAction> GDBStub::ClientData(std::span<const u8> data) {
    current_command.insert(current_command.end(), data.begin(), data.end());
    std::vector<DebuggerAction> actions;
    while (!current_command.empty())
        ProcessData(actions);
    return actions;
}

void GDBStub::ProcessData(std::vector<DebuggerAction>& actions) {
    const char c = current_command[0];
    // Acknowledgement
    if (c == GDB_STUB_ACK || c == GDB_STUB_NACK) {
        current_command.erase(current_command.begin());
    // Interrupt
    } else if (c == GDB_STUB_INT3) {
        LOG_INFO(Debug_GDBStub, "Received interrupt");
        current_command.erase(current_command.begin());
        actions.push_back(DebuggerAction::Interrupt);
        SendStatus(GDB_STUB_ACK);
    // Otherwise, require the data to be the start of a command
    } else if (c != GDB_STUB_START) {
        LOG_ERROR(Debug_GDBStub, "Invalid command buffer contents: {}",
                  std::string_view(current_command.data(), current_command.size()));
        current_command.clear();
        SendStatus(GDB_STUB_NACK);
    } else {
        // Continue reading until command is complete
        while (CommandEnd() == current_command.end()) {
            const auto new_data{backend.ReadFromClient()};
            if (new_data.empty()) {
                current_command.clear();
                SendStatus(GDB_STUB_NACK);
                return;
            }
            current_command.insert(current_command.end(), new_data.begin(), new_data.end());
        }
        // Execute and respond to GDB
        if (auto const cmd = DetachCommand(); cmd) {
            SendStatus(GDB_STUB_ACK);
            ExecuteCommand(*cmd, actions);
        } else {
            SendStatus(GDB_STUB_NACK);
        }
    }
}

void GDBStub::ExecuteCommand(std::string_view packet, std::vector<DebuggerAction>& actions) {
    LOG_TRACE(Debug_GDBStub, "Executing command: {}", packet);

    if (packet.length() == 0) {
        SendReply(GDB_STUB_REPLY_ERR);
        return;
    } else if (packet.starts_with("vCont")) {
        HandleVCont(packet.substr(5), actions);
        return;
    }

    std::string_view command{packet.substr(1, packet.size())};

    switch (packet[0]) {
    case 'H': {
        if (command.empty()) {
            SendReply(GDB_STUB_REPLY_ERR);
            break;
        }
        s64 thread_id = strtoll(command.data() + 1, nullptr, 16);
        Kernel::KThread* thread = thread_id >= 1 ? GetThreadByID(thread_id) : backend.GetActiveThread();
        if (thread) {
            SendReply(GDB_STUB_REPLY_OK);
            backend.SetActiveThread(thread);
        } else {
            SendReply(GDB_STUB_REPLY_ERR);
        }
        break;
    }
    case 'T': {
        s64 thread_id = strtoll(command.data(), nullptr, 16);
        if (GetThreadByID(thread_id)) {
            SendReply(GDB_STUB_REPLY_OK);
        } else {
            SendReply(GDB_STUB_REPLY_ERR);
        }
        break;
    }
    case 'Q':
    case 'q':
        HandleQuery(command);
        break;
    case '?':
        SendReply(arch->ThreadStatus(backend.GetActiveThread(), GDB_STUB_SIGTRAP));
        break;
    case 'k':
        LOG_INFO(Debug_GDBStub, "Shutting down emulation");
        actions.push_back(DebuggerAction::ShutdownEmulation);
        break;
    case 'g':
        SendReply(arch->ReadRegisters(backend.GetActiveThread()));
        break;
    case 'G':
        arch->WriteRegisters(backend.GetActiveThread(), command);
        SendReply(GDB_STUB_REPLY_OK);
        break;
    case 'p': {
        const size_t reg = size_t(strtoll(command.data(), nullptr, 16));
        SendReply(arch->RegRead(backend.GetActiveThread(), reg));
        break;
    }
    case 'P': {
        const auto sep = command.find('=');
        size_t reg{};
        if (sep == std::string_view::npos || !ParseHexSizeT(command.substr(0, sep), reg)) {
            SendReply(GDB_STUB_REPLY_ERR);
            break;
        }
        arch->RegWrite(backend.GetActiveThread(), reg, command.substr(sep + 1));
        SendReply(GDB_STUB_REPLY_OK);
        break;
    }
    case 'm': {
        const auto sep = command.find(',');
        size_t addr{};
        size_t size{};
        if (sep == std::string_view::npos || !ParseHexSizeT(command.substr(0, sep), addr) ||
            !ParseHexSizeT(command.substr(sep + 1), size) ||
            !debug_process->GetMemory().IsValidVirtualAddressRange(addr, size)) {
            SendReply(GDB_STUB_REPLY_ERR);
            break;
        }

        std::vector<u8> mem(size);
        if (debug_process->GetMemory().ReadBlock(addr, mem.data(), size)) {
            // Restore any bytes belonging to replaced instructions.
            auto it = replaced_instructions.lower_bound(addr);
            if (it != replaced_instructions.begin()) {
                --it;
            }
            for (; it != replaced_instructions.end() && it->first < addr + size; ++it) {
                const size_t bp_addr = it->first;
                if (bp_addr + sizeof(u32) <= addr) {
                    continue;
                }
                // Get the bytes of the instruction we previously replaced.
                const u32 original_bytes = it->second;

                // Calculate where inside the instruction and output buffer to copy.
                const size_t bp_offset = bp_addr < addr ? addr - bp_addr : 0;
                const size_t output_offset = bp_addr > addr ? bp_addr - addr : 0;

                // Calculate how many bytes to write.
                const size_t n = (std::min)(size - output_offset, sizeof(u32) - bp_offset);

                // Write the bytes to the output buffer.
                std::memcpy(mem.data() + output_offset,
                            reinterpret_cast<const u8*>(&original_bytes) + bp_offset, n);
            }

            SendReply(Common::HexToString(mem));
        } else {
            SendReply(GDB_STUB_REPLY_ERR);
        }
        break;
    }
    case 'M': {
        const auto size_sep = command.find(',');
        if (size_sep == std::string_view::npos) {
            SendReply(GDB_STUB_REPLY_ERR);
            break;
        }
        const auto mem_sep = command.find(':', size_sep + 1);
        if (mem_sep == std::string_view::npos) {
            SendReply(GDB_STUB_REPLY_ERR);
            break;
        }

        size_t addr{};
        size_t size{};
        if (!ParseHexSizeT(command.substr(0, size_sep), addr) ||
            !ParseHexSizeT(command.substr(size_sep + 1, mem_sep - (size_sep + 1)), size)) {
            SendReply(GDB_STUB_REPLY_ERR);
            break;
        }

        const auto mem_substr = command.substr(mem_sep + 1);
        const bool valid_hex =
            size <= (std::numeric_limits<size_t>::max)() / 2 &&
            mem_substr.size() == size * 2 &&
            std::all_of(mem_substr.begin(), mem_substr.end(),
                        [](char ch) { return std::isxdigit(static_cast<unsigned char>(ch)) != 0; });
        if (!valid_hex) {
            SendReply(GDB_STUB_REPLY_ERR);
            break;
        }

        const auto mem{Common::HexStringToVector(mem_substr, false)};
        if (mem.size() != size) {
            SendReply(GDB_STUB_REPLY_ERR);
            break;
        }

        if (debug_process->GetMemory().WriteBlock(addr, mem.data(), size)) {
            Core::InvalidateInstructionCacheRange(debug_process, addr, size);
            SendReply(GDB_STUB_REPLY_OK);
        } else {
            SendReply(GDB_STUB_REPLY_ERR);
        }
        break;
    }
    case 's':
        resume_threads.clear();
        actions.push_back(DebuggerAction::StepThread);
        break;
    case 'C':
    case 'c':
        resume_threads.clear();
        actions.push_back(DebuggerAction::Continue);
        break;
    case 'Z':
        HandleBreakpointInsert(command);
        break;
    case 'z':
        HandleBreakpointRemove(command);
        break;
    default:
        SendReply(GDB_STUB_REPLY_EMPTY);
        break;
    }
}

enum class BreakpointType {
    Software = 0,
    Hardware = 1,
    WriteWatch = 2,
    ReadWatch = 3,
    AccessWatch = 4,
};

static bool ParseBreakpointArgs(std::string_view sv, BreakpointType& out_type, size_t& out_addr,
                                size_t& out_size) {
    const auto addr_sep = sv.find(',');
    if (addr_sep == std::string_view::npos) {
        return false;
    }
    const auto size_sep = sv.find(',', addr_sep + 1);
    if (size_sep == std::string_view::npos) {
        return false;
    }
    size_t raw_type{};
    if (!ParseHexSizeT(sv.substr(0, addr_sep), raw_type) ||
        !ParseHexSizeT(sv.substr(addr_sep + 1, size_sep - (addr_sep + 1)), out_addr) ||
        !ParseHexSizeT(sv.substr(size_sep + 1), out_size)) {
        return false;
    }
    out_type = static_cast<BreakpointType>(raw_type);
    return true;
}

void GDBStub::HandleBreakpointInsert(std::string_view command) {
    BreakpointType type{};
    size_t addr{};
    size_t size{};
    if (!ParseBreakpointArgs(command, type, addr, size) || size == 0 || addr + size < addr ||
        !debug_process->GetMemory().IsValidVirtualAddressRange(addr, size)) {
        SendReply(GDB_STUB_REPLY_ERR);
        return;
    }

    bool success{};

    switch (type) {
    case BreakpointType::Software:
        if (size != sizeof(u32)) {
            SendReply(GDB_STUB_REPLY_ERR);
            return;
        }
        if (!replaced_instructions.contains(addr)) {
            replaced_instructions[addr] = debug_process->GetMemory().Read32(addr);
            debug_process->GetMemory().Write32(addr, arch->BreakpointInstruction());
            Core::InvalidateInstructionCacheRange(debug_process, addr, sizeof(u32));
        }
        success = true;
        break;
    case BreakpointType::WriteWatch:
        success = debug_process->InsertWatchpoint(system.Kernel(), addr, size, Kernel::DebugWatchpointType::Write);
        break;
    case BreakpointType::ReadWatch:
        success = debug_process->InsertWatchpoint(system.Kernel(), addr, size, Kernel::DebugWatchpointType::Read);
        break;
    case BreakpointType::AccessWatch:
        success = debug_process->InsertWatchpoint(system.Kernel(), addr, size, Kernel::DebugWatchpointType::ReadOrWrite);
        break;
    case BreakpointType::Hardware:
    default:
        SendReply(GDB_STUB_REPLY_EMPTY);
        return;
    }

    if (success) {
        SendReply(GDB_STUB_REPLY_OK);
    } else {
        SendReply(GDB_STUB_REPLY_ERR);
    }
}

void GDBStub::HandleBreakpointRemove(std::string_view sv) {
    BreakpointType type{};
    size_t addr{};
    size_t size{};
    if (!ParseBreakpointArgs(sv, type, addr, size) || size == 0 || addr + size < addr ||
        !debug_process->GetMemory().IsValidVirtualAddressRange(addr, size)) {
        SendReply(GDB_STUB_REPLY_ERR);
        return;
    }

    bool success = false;
    switch (type) {
    case BreakpointType::Software: {
        if (size != sizeof(u32)) {
            SendReply(GDB_STUB_REPLY_ERR);
            return;
        }
        if (auto const orig_insn = replaced_instructions.find(addr); orig_insn != replaced_instructions.end()) {
            debug_process->GetMemory().Write32(addr, orig_insn->second);
            Core::InvalidateInstructionCacheRange(debug_process, addr, sizeof(u32));
            replaced_instructions.erase(orig_insn);
            success = true;
        }
        break;
    }
    case BreakpointType::WriteWatch:
        success = debug_process->RemoveWatchpoint(system.Kernel(), addr, size, Kernel::DebugWatchpointType::Write);
        break;
    case BreakpointType::ReadWatch:
        success = debug_process->RemoveWatchpoint(system.Kernel(), addr, size, Kernel::DebugWatchpointType::Read);
        break;
    case BreakpointType::AccessWatch:
        success = debug_process->RemoveWatchpoint(system.Kernel(), addr, size, Kernel::DebugWatchpointType::ReadOrWrite);
        break;
    case BreakpointType::Hardware:
    default:
        SendReply(GDB_STUB_REPLY_EMPTY);
        return;
    }

    if (success) {
        SendReply(GDB_STUB_REPLY_OK);
    } else {
        SendReply(GDB_STUB_REPLY_ERR);
    }
}

static std::string PaginateBuffer(std::string_view buffer, std::string_view request) {
    const auto sep = request.find(',');
    u64 offset_val{};
    u64 amount_val{};
    if (sep == std::string_view::npos || !ParseHexU64(request.substr(0, sep), offset_val) ||
        !ParseHexU64(request.substr(sep + 1), amount_val)) {
        return GDB_STUB_REPLY_ERR;
    }

    if (offset_val >= buffer.size()) {
        return "l";
    }

    const auto offset = static_cast<size_t>(offset_val);
    const size_t remaining = buffer.size() - offset;
    if (amount_val > remaining) {
        return fmt::format("l{}", buffer.substr(offset));
    }
    return fmt::format("m{}", buffer.substr(offset, static_cast<size_t>(amount_val)));
}

void GDBStub::HandleQuery(std::string_view sv) {
    if (sv.starts_with("TStatus")) {
        // no tracepoint support
        SendReply("T0");
    } else if (sv.starts_with("Supported")) {
        SendReply("PacketSize=4000;qXfer:features:read+;qXfer:threads:read+;qXfer:libraries:read+;"
                  "vContSupported+;QStartNoAckMode+");
    } else if (sv.starts_with("Xfer:features:read:target.xml:")) {
        const auto target_xml{arch->GetTargetXML()};
        SendReply(PaginateBuffer(target_xml, sv.substr(30)));
    } else if (sv.starts_with("Offsets")) {
        const auto main_offset = Core::FindMainModuleEntrypoint(debug_process);
        SendReply(fmt::format("TextSeg={:x}", GetInteger(main_offset)));
    } else if (sv.starts_with("Xfer:libraries:read::")) {
        auto modules = Core::FindModules(debug_process);
        std::string buffer;
        buffer += R"(<?xml version="1.0"?>)";
        buffer += "<library-list>";
        for (const auto& [base, name] : modules) {
            buffer += fmt::format(R"(<library name="{}"><segment address="{:#x}"/></library>)",
                                  EscapeXML(name), base);
        }
        buffer += "</library-list>";

        SendReply(PaginateBuffer(buffer, sv.substr(21)));
    } else if (sv.starts_with("fThreadInfo")) {
        // beginning of list
        const auto& threads = debug_process->GetThreadList();
        std::vector<std::string> thread_ids;
        for (const auto& thread : threads)
            thread_ids.push_back(fmt::format("{:x}", thread.GetThreadId()));
        SendReply(fmt::format("m{}", fmt::join(thread_ids, ",")));
    } else if (sv.starts_with("sThreadInfo")) {
        // end of list
        SendReply("l");
    } else if (sv.starts_with("Xfer:threads:read::")) {
        std::string buffer;
        buffer += R"(<?xml version="1.0"?>)";
        buffer += "<threads>";

        const auto& threads = debug_process->GetThreadList();
        for (const auto& thread : threads) {
            auto thread_name{Core::GetThreadName(&thread)};
            if (!thread_name) {
                thread_name = fmt::format("Thread {:d}", thread.GetThreadId());
            }

            buffer += fmt::format(R"(<thread id="{:x}" core="{:d}" name="{}">{}</thread>)",
                                  thread.GetThreadId(), thread.GetActiveCore(),
                                  EscapeXML(*thread_name), GetThreadState(&thread));
        }

        buffer += "</threads>";

        SendReply(PaginateBuffer(buffer, sv.substr(19)));
    } else if (sv.starts_with("Attached")) {
        SendReply("0");
    } else if (sv.starts_with("StartNoAckMode")) {
        no_ack = true;
        SendReply(GDB_STUB_REPLY_OK);
    } else if (sv.starts_with("Rcmd,")) {
        HandleRcmd(Common::HexStringToVector(sv.substr(5), false));
    } else {
        SendReply(GDB_STUB_REPLY_EMPTY);
    }
}

void GDBStub::HandleVCont(std::string_view sv, std::vector<DebuggerAction>& actions) {
    // Continuing and stepping are supported (signal is ignored, but required for GDB to use vCont).
    // Reference: https://sourceware.org/gdb/current/onlinedocs/gdb.html/Packets.html#vCont-packet
    if (sv == "?") {
        SendReply("vCont;c;C;s;S");
        return;
    }
    if (sv.empty() || sv.front() != ';') {
        SendReply(GDB_STUB_REPLY_ERR);
        return;
    }

    enum class VContAction {
        Continue,
        Step,
    };
    struct VContDirective {
        VContAction action;
        Kernel::KThread* thread{};
        bool all_threads{};

        bool Matches(Kernel::KThread* candidate) const {
            return all_threads || thread == candidate;
        }
    };

    const auto is_hex_byte = [](std::string_view value) {
        return value.size() == 2 && std::isxdigit(static_cast<unsigned char>(value[0])) &&
               std::isxdigit(static_cast<unsigned char>(value[1]));
    };
    const auto is_hex_string = [](std::string_view value) {
        return !value.empty() && std::ranges::all_of(value, [](const char c) {
            return std::isxdigit(static_cast<unsigned char>(c));
        });
    };

    resume_threads.clear();

    std::vector<VContDirective> directives;
    std::string_view remaining = sv.substr(1);
    while (!remaining.empty()) {
        const auto entry_end = remaining.find(';');
        const auto entry = remaining.substr(0, entry_end);
        remaining = entry_end == std::string_view::npos ? std::string_view{} : remaining.substr(entry_end + 1);

        if (entry.empty()) {
            SendReply(GDB_STUB_REPLY_ERR);
            return;
        }

        const auto thread_sep = entry.find(':');
        const auto action_token = entry.substr(0, thread_sep);
        const auto thread_token = thread_sep == std::string_view::npos ? std::string_view{} : entry.substr(thread_sep + 1);

        if (action_token.empty()) {
            SendReply(GDB_STUB_REPLY_ERR);
            return;
        }

        VContDirective directive;
        if (action_token == "c") {
            directive.action = VContAction::Continue;
        } else if (action_token.front() == 'C' && is_hex_byte(action_token.substr(1))) {
            directive.action = VContAction::Continue;
        } else if (action_token == "s") {
            directive.action = VContAction::Step;
        } else if (action_token.front() == 'S' && is_hex_byte(action_token.substr(1))) {
            directive.action = VContAction::Step;
        } else {
            SendReply(GDB_STUB_REPLY_ERR);
            return;
        }

        if (thread_sep == std::string_view::npos || thread_token == "-1") {
            directive.all_threads = true;
        } else if (thread_token == "0") {
            // A thread-id of 0 selects an arbitrary thread. While stopped, use the
            // current active thread as that arbitrary choice.
            directive.thread = backend.GetActiveThread();
        } else if (thread_token.starts_with('p')) {
            // We do not currently support multiprocess thread selectors.
            SendReply(GDB_STUB_REPLY_ERR);
            return;
        } else if (is_hex_string(thread_token)) {
            directive.thread = GetThreadByID(strtoull(std::string(thread_token).c_str(), nullptr, 16));
        } else {
            SendReply(GDB_STUB_REPLY_ERR);
            return;
        }

        directives.push_back(directive);
    }

    if (directives.empty()) {
        SendReply(GDB_STUB_REPLY_ERR);
        return;
    }

    // Resolve the packet exactly as specified by the protocol: for each thread,
    // the leftmost action with a matching thread-id wins.
    Kernel::KThread* stepped_thread = nullptr;
    std::vector<Kernel::KThread*> continue_threads;
    auto& thread_list = debug_process->GetThreadList();
    for (auto& thread : thread_list) {
        const auto directive = std::find_if(directives.begin(), directives.end(),
                                            [&](const VContDirective& candidate) {
                                                return candidate.Matches(std::addressof(thread));
                                            });
        if (directive == directives.end()) {
            continue;
        }

        switch (directive->action) {
        case VContAction::Continue:
            continue_threads.push_back(std::addressof(thread));
            break;
        case VContAction::Step:
            if (stepped_thread) {
                // The core can step at most one thread at a time.
                SendReply(GDB_STUB_REPLY_ERR);
                return;
            }
            stepped_thread = std::addressof(thread);
            break;
        }
    }

    if (stepped_thread) {
        backend.SetActiveThread(stepped_thread);
        resume_threads = std::move(continue_threads);
        actions.push_back(DebuggerAction::StepThread);
    } else if (continue_threads.size() == thread_list.size()) {
        actions.push_back(DebuggerAction::Continue);
    } else if (!continue_threads.empty()) {
        resume_threads = std::move(continue_threads);
        actions.push_back(DebuggerAction::ContinueThreads);
    } else {
        // A resume packet that leaves all threads stopped is not useful to execute.
        SendReply(GDB_STUB_REPLY_ERR);
    }
}

static constexpr const char* GetMemoryStateName(Kernel::Svc::MemoryState state) {
#define MEMORY_STATE_LIST \
    MEMORY_STATE_ELEM(Free) \
    MEMORY_STATE_ELEM(Io) \
    MEMORY_STATE_ELEM(Static) \
    MEMORY_STATE_ELEM(Code) \
    MEMORY_STATE_ELEM(CodeData) \
    MEMORY_STATE_ELEM(Normal) \
    MEMORY_STATE_ELEM(Shared) \
    MEMORY_STATE_ELEM(AliasCode) \
    MEMORY_STATE_ELEM(AliasCodeData) \
    MEMORY_STATE_ELEM(Ipc) \
    MEMORY_STATE_ELEM(Stack) \
    MEMORY_STATE_ELEM(ThreadLocal) \
    MEMORY_STATE_ELEM(Transferred) \
    MEMORY_STATE_ELEM(SharedTransferred) \
    MEMORY_STATE_ELEM(SharedCode) \
    MEMORY_STATE_ELEM(Inaccessible) \
    MEMORY_STATE_ELEM(NonSecureIpc) \
    MEMORY_STATE_ELEM(NonDeviceIpc) \
    MEMORY_STATE_ELEM(Kernel) \
    MEMORY_STATE_ELEM(GeneratedCode) \
    MEMORY_STATE_ELEM(CodeOut) \
    MEMORY_STATE_ELEM(Coverage)
    switch (state) {
#define MEMORY_STATE_ELEM(elem) case Kernel::Svc::MemoryState::elem: return #elem;
    MEMORY_STATE_LIST
#undef MEMORY_STATE_LIST
    default: return "Unknown";
    }
}

static constexpr const char* GetMemoryPermissionString(const Kernel::Svc::MemoryInfo& info) {
    if (info.state == Kernel::Svc::MemoryState::Free) {
        return "   ";
    } else {
        switch (info.permission) {
        case Kernel::Svc::MemoryPermission::ReadExecute: return "r-x";
        case Kernel::Svc::MemoryPermission::Read: return "r--";
        case Kernel::Svc::MemoryPermission::ReadWrite: return "rw-";
        default: return "---";
        }
    }
}

void GDBStub::HandleRcmd(const std::vector<u8>& command) {
    std::string_view command_str{reinterpret_cast<const char*>(command.data()), command.size()};
    std::string reply;
    auto& page_table = debug_process->GetPageTable();
    if (command_str == "fastmem" || command_str == "get fastmem") {
        if (Settings::IsFastmemEnabled()) {
            const auto& impl = page_table.GetImpl();
            const auto region = reinterpret_cast<uintptr_t>(impl.fastmem_arena);
            const auto region_bits = impl.current_address_space_width_in_bits;
            const auto region_size = 1ULL << region_bits;

            reply = fmt::format("Region bits:  {}\n"
                                "Host address: {:#x} - {:#x}\n",
                                region_bits, region, region + region_size - 1);
        } else {
            reply = "Fastmem is not enabled.\n";
        }
    } else if (command_str == "info" || command_str == "get info") {
        auto modules = Core::FindModules(debug_process);

        reply = fmt::format("Process:     {:#x} ({})\n"
                            "Program Id:  {:#018x}\n",
                            debug_process->GetProcessId(),
                            debug_process->GetName(),
                            debug_process->GetProgramId());
        reply += fmt::format(
            "Layout:\n"
            "  Alias: {:#012x} - {:#012x}\n"
            "  Heap:  {:#012x} - {:#012x}\n"
            "  Aslr:  {:#012x} - {:#012x}\n"
            "  Stack: {:#012x} - {:#012x}\n"
            "Modules:\n",
            GetInteger(page_table.GetAliasRegionStart()),
            GetInteger(page_table.GetAliasRegionStart()) + page_table.GetAliasRegionSize() - 1,
            GetInteger(page_table.GetHeapRegionStart()),
            GetInteger(page_table.GetHeapRegionStart()) + page_table.GetHeapRegionSize() - 1,
            GetInteger(page_table.GetAliasCodeRegionStart()),
            GetInteger(page_table.GetAliasCodeRegionStart()) + page_table.GetAliasCodeRegionSize() - 1,
            GetInteger(page_table.GetStackRegionStart()),
            GetInteger(page_table.GetStackRegionStart()) + page_table.GetStackRegionSize() - 1);

        for (const auto& [vaddr, name] : modules)
            reply += fmt::format("  {:#012x} - {:#012x} {}\n", vaddr, GetInteger(Core::GetModuleEnd(debug_process, vaddr)), name);
    } else if (command_str == "mappings" || command_str == "get mappings") {
        reply = "Mappings:\n";
        VAddr cur_addr = 0;

        while (true) {
            using MemoryAttribute = Kernel::Svc::MemoryAttribute;

            Kernel::KMemoryInfo mem_info{};
            Kernel::Svc::PageInfo page_info{};
            R_ASSERT(page_table.QueryInfo(std::addressof(mem_info), std::addressof(page_info),
                                          cur_addr));
            auto svc_mem_info = mem_info.GetSvcMemoryInfo();

            if (svc_mem_info.state != Kernel::Svc::MemoryState::Inaccessible ||
                svc_mem_info.base_address + svc_mem_info.size - 1 !=
                    (std::numeric_limits<u64>::max)()) {
                const char* state = GetMemoryStateName(svc_mem_info.state);
                const char* perm = GetMemoryPermissionString(svc_mem_info);
                const char l = True(svc_mem_info.attribute & MemoryAttribute::Locked) ? 'L' : '-';
                const char i = True(svc_mem_info.attribute & MemoryAttribute::IpcLocked) ? 'I' : '-';
                const char d = True(svc_mem_info.attribute & MemoryAttribute::DeviceShared) ? 'D' : '-';
                const char u = True(svc_mem_info.attribute & MemoryAttribute::Uncached) ? 'U' : '-';
                const char p =True(svc_mem_info.attribute & MemoryAttribute::PermissionLocked) ? 'P' : '-';

                reply += fmt::format(
                    "  {:#012x} - {:#012x} {} {} {}{}{}{}{} [{}, {}]\n", svc_mem_info.base_address,
                    svc_mem_info.base_address + svc_mem_info.size - 1, perm, state, l, i, d, u, p,
                    svc_mem_info.ipc_count, svc_mem_info.device_count);
            }

            const uintptr_t next_address = svc_mem_info.base_address + svc_mem_info.size;
            if (next_address <= cur_addr)
                break;
            cur_addr = next_address;
        }
    } else if (command_str == "handles" || command_str == "get handles") {
        // Every handle of the process: its object type and, for service events, their name.
        reply = "Handles:\n";
        auto& handle_table = debug_process->GetHandleTable();
        for (size_t i = 0; i < handle_table.GetTableSize(); ++i) {
            Kernel::Handle handle{};
            auto object = handle_table.GetObjectByIndex(system.Kernel(), std::addressof(handle), i);
            if (object.IsNull()) {
                continue;
            }
            std::string name;
            if (auto* readable = object->DynamicCast<Kernel::KReadableEvent*>(); readable != nullptr) {
                name = Service::KernelHelpers::ServiceContext::GetEventName(readable->GetParent());
            } else if (auto* event = object->DynamicCast<Kernel::KEvent*>(); event != nullptr) {
                name = Service::KernelHelpers::ServiceContext::GetEventName(event);
            }
            reply += fmt::format("  {:#010x} {} {}\n", handle, object->GetTypeObj().GetName(), name);
        }
    } else {
        reply += "Commands: fastmem, info, mappings, handles\n";
    }

    std::span<const u8> reply_span{reinterpret_cast<const u8*>(reply.data()), reply.size()};
    SendReply(Common::HexToString(reply_span, false));
}

Kernel::KThread* GDBStub::GetThreadByID(u64 thread_id) {
    auto& threads = debug_process->GetThreadList();
    for (auto& thread : threads)
        if (thread.GetThreadId() == thread_id)
            return std::addressof(thread);
    return nullptr;
}

std::vector<char>::const_iterator GDBStub::CommandEnd() const {
    // Find the end marker
    const auto end = std::find(current_command.begin(), current_command.end(), GDB_STUB_END);
    // Require '#' and the two checksum bytes to be present
    if (current_command.end() - end > 2) {
        return end + 2;
    }
    return current_command.end();
}

std::optional<std::string> GDBStub::DetachCommand() {
    // Slice the string part from the beginning to the end marker
    const auto end{CommandEnd()};
    if (end == current_command.end()) {
        return std::nullopt;
    }

    // Extract possible command data
    std::string data(current_command.data(),
                     static_cast<size_t>(end - current_command.begin() + 1));

    // Shift over the remaining contents
    current_command.erase(current_command.begin(), end + 1);

    // Validate received command
    if (data.size() < 4 || data[0] != GDB_STUB_START) {
        LOG_ERROR(Debug_GDBStub, "Invalid start data: {}", data.empty() ? '?' : data[0]);
        return std::nullopt;
    }

    u8 calculated = CalculateChecksum(std::string_view(data).substr(1, data.size() - 4));
    u8 received = static_cast<u8>(strtoll(data.data() + data.size() - 2, nullptr, 16));

    // Verify checksum
    if (calculated != received) {
        LOG_ERROR(Debug_GDBStub, "Checksum mismatch: calculated {:02x}, received {:02x}", calculated, received);
        return std::nullopt;
    }

    return data.substr(1, data.size() - 4);
}

void GDBStub::SendReply(std::string_view data) {
    const auto escaped = EscapeGDB(data);
    const auto output = fmt::format("{}{}{}{:02x}", GDB_STUB_START, escaped, GDB_STUB_END, CalculateChecksum(escaped));
    LOG_TRACE(Debug_GDBStub, "Writing reply: {}", output);

    // C++ string support is complete rubbish
    const u8* output_begin = reinterpret_cast<const u8*>(output.data());
    const u8* output_end = output_begin + output.size();
    backend.WriteToClient(std::span<const u8>(output_begin, output_end));
}

void GDBStub::SendStatus(char status) {
    if (!no_ack) {
        std::array<u8, 1> buf = {u8(status)};
        LOG_TRACE(Debug_GDBStub, "Writing status: {}", status);
        backend.WriteToClient(buf);
    }
}

} // namespace Core
