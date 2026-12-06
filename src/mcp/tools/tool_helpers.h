// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

// Pieces shared between tool files (composite tools such as `act` reuse the single-purpose ones).

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <chrono>
#include <cstring>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "mcp/timeline.h"
#include "mcp/tool.h"

namespace Settings {
class BasicSetting;
}

namespace Mcp {

struct ToolContext;

// input_tools.cpp / tas_tools.cpp
/// Button names accepted by input tools (first 18 are also the TAS button names; HOME and CAPTURE
/// are last and excluded from TAS).
inline constexpr std::array<std::string_view, 20> kButtonNames{
    "A",    "B",     "X",     "Y",    "LSTICK", "RSTICK", "L",  "R",   "ZL",   "ZR",
    "PLUS", "MINUS", "DLEFT", "DUP",  "DRIGHT", "DDOWN",  "SL", "SR",  "HOME", "CAPTURE",
};
/// Schema of the `player` argument (1-8 = P1-P8, 9 = handheld).
json PlayerSchema();
/// Schema of one input_sequence-style step list.
json InputStepsSchema();
/// npad index from the `player` argument (1-8 = P1-P8, 9 = handheld).
size_t NpadIndex(const json& args);
/// Runs input_sequence steps on the virtual gamepad. Returns an error message, or "" on success.
std::string RunInputSteps(ToolContext& ctx, size_t npad, const json& steps);
/// Buttons and sticks as the game sees them.
json ControllerStateJson(ToolContext& ctx, size_t npad);

// core_tools.cpp
/// Lowercase name of a Common::Log::Level value, or "?" when out of range.
const char* LogLevelName(u8 level);
/// Parses a log level name (trace..critical); returns nullopt for unknown names.
std::optional<int> ParseLogLevel(std::string_view name);
/// One timeline event as JSON (seq, [t_ms], frame, kind, source, msg; level for logs).
json EventJson(const Event& event, bool include_time = true);
/// Builds a timeline query from string parameters (comma-separated kinds, log level name).
Timeline::Query ParseTimelineQuery(u64 since_seq, std::string_view kinds_csv,
                                   std::string_view min_level, std::string_view source_prefix,
                                   std::string_view contains);
/// Filter properties shared by timeline, wait_for and act.
json FilterProperties();
/// Builds a timeline query from FilterProperties-style arguments. Unknown kinds and levels are
/// ignored.
Timeline::Query ParseQuery(const json& args);
/// Frontend fps, emulation speed, frame time and shader builds, or null when there is no host
/// or no valid sample yet.
json PerfJson(ToolContext& ctx);

// game_state_tools.cpp
/// {screen, scores} for the current frame, or null (error set).
json GameScreenState(ToolContext& ctx, std::string& error);
/// Waits until the screen is one of `labels`; returns the label or "" on timeout.
std::string GameWaitScreen(ToolContext& ctx, const json& labels, std::chrono::milliseconds timeout,
                           json& state);
/// All saved probes of the running game with current values.
json GameProbes(ToolContext& ctx);
/// Runs the saved route `name` of the running game on the calling thread (same runner, checks
/// and progress reporting as route_run). Returns {ok, results, elapsed_ms}, or null with `error`
/// set when the route does not exist.
json RunRouteForTool(ToolContext& ctx, const std::string& name, std::stop_token stop,
                     std::string& error);
// perf_tools.cpp
/// perf_sample's measurement as JSON (for route steps that measure at a checkpoint).
json RunPerfSample(ToolContext& ctx, const json& args);

/// Saves the current frame as a named per-game visual baseline (fingerprint + PNG).
json BaselineSave(ToolContext& ctx, const std::string& name, std::string& error);
/// Scores the current frame against a baseline: {score, pass, baseline_png}; optional PNG out.
json BaselineCheck(ToolContext& ctx, const std::string& name, double threshold, std::string& error,
                   std::vector<u8>* current_png);
/// Stops a background route and a recording (server shutdown: they use the host).
void StopGameStateWork();
/// Ends memory watches and their sampling thread (server shutdown).
void StopMemoryWork();
/// PNG of the capture layer (works paused/hidden), scaled to max_width.
std::optional<std::vector<u8>> RawCapturePng(ToolContext& ctx, u32 max_width, std::string& error);

// trace_tools.cpp: core observers feeding the timeline (installed while the server runs).
/// Installs the unimplemented-command and crash hooks that post timeline events.
void InstallTraceHooks();
/// Clears all trace hooks, including the IPC and SVC ones the trace tools may have enabled.
void RemoveTraceHooks();

/// Set while the server shuts down: long waits in tools check it and return early.
inline std::atomic<bool> g_server_stopping{false};
/// Whether the server is shutting down (reads g_server_stopping).
[[nodiscard]] inline bool ServerStopping() {
    return g_server_stopping.load(std::memory_order_relaxed);
}
/// Sleeps up to `duration`, returning early (false) when the server is stopping.
inline bool SleepUnlessStopping(std::chrono::milliseconds duration,
                                std::stop_token stop = {}) {
    const auto until = std::chrono::steady_clock::now() + duration;
    while (std::chrono::steady_clock::now() < until) {
        if (ServerStopping() || stop.stop_requested()) {
            return false;
        }
        std::this_thread::sleep_for(
            std::min<std::chrono::milliseconds>(std::chrono::milliseconds{50},
                                                std::chrono::duration_cast<std::chrono::milliseconds>(
                                                    until - std::chrono::steady_clock::now()) +
                                                    std::chrono::milliseconds{1}));
    }
    return true;
}

/// Guest frames presented so far.
u64 PresentedFrames();
/// Waits until `frames` more frames are presented. Returns the number actually presented
/// (fewer on timeout, e.g. when paused or loading).
u64 WaitFrames(u64 frames, std::chrono::milliseconds timeout, std::stop_token stop = {});

// game_state_tools.cpp
/// Resolves "0x1234", "Module+0x10" or a pointer chain ("Module+0x10->0x8") to a guest address.
/// Returns nullopt with error set.
std::optional<u64> ResolveGuestAddress(ToolContext& ctx, const std::string& expr,
                                       std::string& error);

// settings_tools.cpp (shared so every tool applies the same hidden-settings rule)
/// A setting agents may use, by config key: nullptr if unknown or hidden (credentials, serials,
/// the MCP's own access settings).
Settings::BasicSetting* FindAgentSetting(const std::string& name);
/// Sets a setting from text the way settings_set does (enums also by name). Returns an error
/// message, or "" on success.
std::string SetSettingFromText(Settings::BasicSetting& setting, const std::string& value);

// abtest_tools.cpp
/// Stops a running ab_test and waits for it (server shutdown: it uses the host).
void StopAbTestWork();
/// Asks an ab_test started by `session` to stop (the session ended); does not wait.
void StopSessionAbTest(const std::string& session);
/// Stops and waits for the background route `session` started, if any (the session ended).
void StopSessionRoutes(const std::string& session);

// debugger_tools.cpp
/// Removes breakpoints and detaches from the GDB stub (server shutdown).
void StopDebuggerWork();
/// After a boot with the GDB stub on: waits (up to 30 s) for the stub to listen and attaches,
/// which lets the waiting game run. Returns an error message or "".
std::string AttachDebuggerAfterBoot(ToolContext& ctx);

// memory_tools.cpp / game_state_tools.cpp
/// Value types the typed memory and probe tools accept.
enum class ValueType { U8, U16, U32, U64, S8, S16, S32, S64, F32, F64 };

/// Type names as used in tool arguments, in ValueType order.
inline constexpr std::array<std::pair<std::string_view, ValueType>, 10> kValueTypes{{
    {"u8", ValueType::U8},   {"u16", ValueType::U16}, {"u32", ValueType::U32},
    {"u64", ValueType::U64}, {"s8", ValueType::S8},   {"s16", ValueType::S16},
    {"s32", ValueType::S32}, {"s64", ValueType::S64}, {"f32", ValueType::F32},
    {"f64", ValueType::F64},
}};

/// The type names as a JSON array, for schema "enum" lists.
inline json ValueTypeEnum() {
    json names = json::array();
    for (const auto& [name, type] : kValueTypes) {
        names.push_back(name);
    }
    return names;
}

/// ValueType for a type name; unknown names give U32.
constexpr ValueType ParseValueType(std::string_view name) {
    for (const auto& [n, type] : kValueTypes) {
        if (n == name) {
            return type;
        }
    }
    return ValueType::U32;
}

/// Size of a value of `type` in bytes (1, 2, 4 or 8).
constexpr size_t ValueTypeSize(ValueType type) {
    switch (type) {
    case ValueType::U8:
    case ValueType::S8:
        return 1;
    case ValueType::U16:
    case ValueType::S16:
        return 2;
    case ValueType::U32:
    case ValueType::S32:
    case ValueType::F32:
        return 4;
    default:
        return 8;
    }
}

/// True for the f32 and f64 value types.
constexpr bool IsFloatValueType(ValueType type) {
    return type == ValueType::F32 || type == ValueType::F64;
}

/// Raw little-endian bits of a value of `type` read from bytes.
inline u64 LoadValueBits(const u8* p, ValueType type) {
    u64 bits = 0;
    std::memcpy(&bits, p, ValueTypeSize(type));
    return bits;
}

/// Numeric value for comparisons and display.
inline double ValueAsDouble(u64 bits, ValueType type) {
    switch (type) {
    case ValueType::U8: return static_cast<double>(static_cast<u8>(bits));
    case ValueType::U16: return static_cast<double>(static_cast<u16>(bits));
    case ValueType::U32: return static_cast<double>(static_cast<u32>(bits));
    case ValueType::U64: return static_cast<double>(bits);
    case ValueType::S8: return static_cast<double>(static_cast<s8>(bits));
    case ValueType::S16: return static_cast<double>(static_cast<s16>(bits));
    case ValueType::S32: return static_cast<double>(static_cast<s32>(bits));
    case ValueType::S64: return static_cast<double>(static_cast<s64>(bits));
    case ValueType::F32: return static_cast<double>(std::bit_cast<f32>(static_cast<u32>(bits)));
    case ValueType::F64: return std::bit_cast<f64>(bits);
    }
    return 0.0;
}

/// JSON number for a value: u64 stays unsigned, floats become doubles, other integers are signed
/// (sign-extended for signed types).
inline json ValueJson(u64 bits, ValueType type) {
    switch (type) {
    case ValueType::U64: return bits;
    case ValueType::S64: return static_cast<s64>(bits);
    case ValueType::F32:
    case ValueType::F64: return ValueAsDouble(bits, type);
    default: return static_cast<s64>(ValueAsDouble(bits, type));
    }
}

/// Bits of `value` (a JSON number) stored as `type`.
inline u64 ValueToBits(const json& value, ValueType type) {
    switch (type) {
    case ValueType::F32: return std::bit_cast<u32>(value.get<f32>());
    case ValueType::F64: return std::bit_cast<u64>(value.get<f64>());
    case ValueType::U64: return value.get<u64>();
    default: {
        const s64 v = value.get<s64>();
        const size_t bytes = ValueTypeSize(type);
        return bytes == 8 ? static_cast<u64>(v) : static_cast<u64>(v) & ((u64{1} << (bytes * 8)) - 1);
    }
    }
}

} // namespace Mcp
