// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// Phase 1 tools: emulator status and the event timeline.

#include <thread>

#include <fmt/format.h>

#include "common/hex_util.h"
#include "common/logging.h"
#include "common/scm_rev.h"
#include "common/settings.h"
#include "core/core.h"
#include "core/loader/loader.h"
#include "mcp/context.h"
#include "mcp/host.h"
#include "mcp/server.h"
#include "mcp/timeline.h"
#include "mcp/tool_registry.h"
#include "mcp/tools/schema.h"
#include "mcp/tools/tool_helpers.h"

namespace Mcp {

namespace {
constexpr std::array<std::string_view, 6> kLogLevelNames{
    "trace", "debug", "info", "warning", "error", "critical",
};
} // namespace

const char* LogLevelName(u8 level) {
    return level < kLogLevelNames.size() ? kLogLevelNames[level].data() : "?";
}

std::optional<int> ParseLogLevel(std::string_view name) {
    for (int i = 0; i < static_cast<int>(kLogLevelNames.size()); ++i) {
        if (kLogLevelNames[i] == name) {
            return i;
        }
    }
    return std::nullopt;
}

/// An event as JSON; log events also get their level name.
json EventJson(const Event& e, bool include_time) {
    json out{{"seq", e.seq},
             {"frame", e.frame},
             {"kind", EventKindName(e.kind)},
             {"source", e.source},
             {"msg", e.message}};
    if (include_time) {
        out["t_ms"] = static_cast<double>(e.time_us) / 1000.0;
    }
    if (e.kind == EventKind::Log) {
        out["level"] = LogLevelName(e.level);
    }
    return out;
}

Timeline::Query ParseTimelineQuery(u64 since_seq, std::string_view kinds_csv,
                                   std::string_view min_level, std::string_view source_prefix,
                                   std::string_view contains) {
    Timeline::Query q;
    q.since_seq = since_seq;
    for (size_t start = 0; start < kinds_csv.size();) {
        const size_t comma = std::min(kinds_csv.find(',', start), kinds_csv.size());
        if (const auto kind = EventKindFromName(kinds_csv.substr(start, comma - start))) {
            q.kinds.push_back(*kind);
        }
        start = comma + 1;
    }
    q.source_prefix = source_prefix;
    q.contains = contains;
    if (!min_level.empty()) {
        if (const auto level = ParseLogLevel(min_level)) {
            q.min_level = *level;
        }
    }
    return q;
}

/// Shared filter arguments for timeline and wait_for.
json FilterProperties() {
    return json{
        {"since_seq", IntProp("Only events with seq greater than this (use the previous next_seq).", 0)},
        {"kinds", ArrProp(EnumProp({"log", "state", "input", "mark", "ipc", "svc", "unimpl",
                                    "watch", "crash", "frame", "break"}),
                          "Event kinds to include (default: all).")},
        {"min_level", EnumProp({"trace", "debug", "info", "warning", "error", "critical"},
                               "Minimum level for log events.")},
        {"source_prefix", StrProp("Source prefix, e.g. a log class like 'Service.NVDRV' or 'Render'.")},
        {"contains", StrProp("Substring the message must contain.")},
    };
}

/// Builds a timeline query from the shared filter arguments.
Timeline::Query ParseQuery(const json& args) {
    Timeline::Query q;
    q.since_seq = args.value("since_seq", u64{0});
    if (args.contains("kinds")) {
        for (const auto& k : args["kinds"]) {
            if (auto kind = EventKindFromName(k.get<std::string>())) {
                q.kinds.push_back(*kind);
            }
        }
    }
    if (args.contains("min_level")) {
        if (const auto level = ParseLogLevel(args["min_level"].get<std::string>())) {
            q.min_level = *level;
        }
    }
    q.source_prefix = args.value("source_prefix", "");
    q.contains = args.value("contains", "");
    return q;
}

/// FPS, speed, frame time and shader builds from the host, or null if unavailable.
json PerfJson(ToolContext& ctx) {
    if (!ctx.host) {
        return nullptr;
    }
    const PerfSnapshot perf = ctx.host->GetPerfSnapshot();
    if (!perf.valid) {
        return nullptr;
    }
    return json{{"game_fps", perf.game_fps},
                {"speed_pct", perf.emulation_speed * 100.0},
                {"frametime_ms", perf.frametime_ms},
                {"shaders_building", perf.shaders_building}};
}

u64 PresentedFrames() {
#ifdef EGLANTINE_CORE_NX2
    return Core::g_nx2_present_count.load(std::memory_order_relaxed);
#else
    return 0ULL;
#endif
}

/// Waits until `frames` more frames are presented, the timeout or a server stop.
/// Returns the number of frames actually presented.
u64 WaitFrames(u64 frames, std::chrono::milliseconds timeout, std::stop_token stop) {
    const u64 start = PresentedFrames();
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (PresentedFrames() - start < frames && std::chrono::steady_clock::now() < deadline &&
           !ServerStopping() && !stop.stop_requested()) {
        std::this_thread::sleep_for(std::chrono::milliseconds{2});
    }
    return PresentedFrames() - start;
}

namespace {

/// status: frontend and build version, MCP state, and when a game runs its ids, title, frame and
/// docked mode. Perf is added whenever the host has a valid sample.
ToolResult Status(ToolContext& ctx, const json&) {
    json out;
    out["frontend"] = ctx.host ? ctx.host->FrontendName() : "none";
    // The scm_rev globals are arrays of unknown bound, which json can't deduce: make strings.
    out["version"] = {{"build", std::string{Common::g_build_fullname}},
                      {"rev", std::string{Common::g_scm_rev}},
                      {"branch", std::string{Common::g_scm_branch}}};
    out["mcp"] = {{"writes_enabled", ctx.writes_allowed},
                  {"timeline_last_seq", ctx.timeline ? ctx.timeline->LastSeq() : 0}};
    const bool running = ctx.GameRunning();
    out["powered_on"] = running;
    if (running) {
        auto& system = *ctx.system;
        out["paused"] = system.IsPaused();
        out["program_id"] = fmt::format("{:016X}", system.GetApplicationProcessProgramID());
        std::string title;
        if (system.GetGameName(title) == Loader::ResultStatus::Success) {
            out["title"] = title;
        }
        out["build_id"] = Common::HexToString(system.GetApplicationProcessBuildID(), false);
        out["frame"] = PresentedFrames();
        out["docked"] = Settings::IsDockedMode();
    }
    if (json perf = PerfJson(ctx); !perf.is_null()) {
        out["perf"] = std::move(perf);
    }
    return ToolResult::Structured(std::move(out));
}

/// timeline: returns up to "limit" matching events after since_seq, with next_seq to continue
/// from, and "dropped"/"truncated" only when non-zero.
ToolResult ReadTimeline(ToolContext& ctx, const json& args) {
    if (!ctx.timeline) {
        return ToolResult::Error("timeline unavailable");
    }
    Timeline::Query q = ParseQuery(args);
    q.limit = args.value("limit", size_t{200});
    const auto r = ctx.timeline->Read(q);
    json events = json::array();
    for (const auto& e : r.events) {
        events.push_back(EventJson(e));
    }
    json out{{"events", std::move(events)}, {"next_seq", r.next_seq}};
    if (r.dropped) {
        out["dropped"] = r.dropped;
    }
    if (r.truncated) {
        out["truncated"] = true;
    }
    return ToolResult::Structured(std::move(out));
}

/// wait_for: blocks the HTTP worker thread handling the request until a matching event arrives
/// or the timeout passes. Without since_seq only events pushed after the call starts count. On a
/// match next_seq is that event's seq; on timeout it is the last seq and "matched" is false.
ToolResult WaitFor(ToolContext& ctx, const json& args) {
    if (!ctx.timeline) {
        return ToolResult::Error("timeline unavailable");
    }
    Timeline::Query q = ParseQuery(args);
    if (!args.contains("since_seq")) {
        q.since_seq = ctx.timeline->LastSeq(); // only events from now on
    }
    const auto timeout = std::chrono::milliseconds{args.value("timeout_ms", 10000)};
    const auto found = ctx.timeline->WaitFor(q, timeout);
    if (!found) {
        return ToolResult::Structured(
            json{{"matched", false}, {"next_seq", ctx.timeline->LastSeq()}});
    }
    return ToolResult::Structured(
        json{{"matched", true}, {"event", EventJson(*found)}, {"next_seq", found->seq}});
}

/// mark: pushes an agent marker event and returns its seq.
ToolResult Mark(ToolContext& ctx, const json& args) {
    if (!ctx.timeline) {
        return ToolResult::Error("timeline unavailable");
    }
    const u64 seq =
        ctx.timeline->Push(EventKind::Mark, 0, "agent", args.at("label").get<std::string>());
    return ToolResult::Structured(json{{"seq", seq}});
}

/// set_log_filter: applies the filter string to the global logger and stores it in the settings
/// value. Returns the new and previous filter strings; parse errors are not reported.
ToolResult SetLogFilter(ToolContext&, const json& args) {
    const std::string filter_string = args.at("filter").get<std::string>();
    const std::string previous = Settings::values.log_filter.GetValue();
    Common::Log::Filter filter;
    filter.ParseFilterString(filter_string);
    Common::Log::SetGlobalFilter(filter);
    Settings::values.log_filter.SetValue(filter_string);
    return ToolResult::Structured(json{{"filter", filter_string}, {"previous", previous}});
}

} // namespace

/// Registers status, timeline, wait_for, mark and set_log_filter.
void RegisterCoreTools(ToolRegistry& registry) {
    registry.Add(MakeTool(
        "status", "Emulator status",
        "Whether a game is running or paused, its program id, title and build id, "
        "the current guest frame, performance, emulator version, and whether MCP "
        "writes are enabled. Call this first.",
        Flags::kReadOnly, Status));

    json timeline_props = FilterProperties();
    timeline_props["limit"] = LimitProp(1, 2000, "Max events to return (default 200).");
    registry.Add(MakeTool(
        "timeline", "Read the event timeline",
        "Everything the emulator recorded (log lines, state changes, agent marks, and later "
        "IPC/SVC/memory-watch events), oldest first, each with seq, time, guest frame and "
        "source. Pass the returned next_seq back as since_seq to continue without gaps. "
        "'dropped' reports events overwritten before you read them.",
        ObjSchema(std::move(timeline_props)), Flags::kReadOnly, ReadTimeline));

    json wait_props = FilterProperties();
    wait_props["timeout_ms"] = TimeoutProp(0, 120000, "How long to wait (default 10000).");
    registry.Add(MakeTool(
        "wait_for", "Wait for an event",
        "Block until a timeline event matching the filters occurs (by default only "
        "events after this call starts), or until timeout_ms. Use this instead of "
        "polling, e.g. wait for a log line, a crash or a state change.",
        ObjSchema(std::move(wait_props)), Flags::kReadOnlyOnce, WaitFor));

    registry.Add(MakeTool(
        "mark", "Add a timeline marker",
        "Insert a labelled marker into the timeline to bracket an experiment "
        "(e.g. 'before pressing A'). Returns its seq.",
        ObjSchema({{"label", StrProp({}, 1, 500)}}, {"label"}), Flags::kNone, Mark));

    registry.Add(MakeTool(
        "set_log_filter", "Set the log filter",
        "Change which log classes/levels are emitted, using the emulator's filter "
        "syntax: space-separated '<Class[.Sub]>:<Level>' rules applied left to "
        "right, e.g. '*:Info Service.NVDRV:Debug Render.Vulkan:Warning'. Levels: "
        "Trace, Debug, Info, Warning, Error, Critical. Returns the previous filter.",
        ObjSchema({{"filter", StrProp({}, 1)}}, {"filter"}), Flags::kControl.Idempotent(),
        SetLogFilter));
}


void RegisterAllTools(ToolRegistry& registry) {
    RegisterTimelineTools(registry);
    RegisterGameStateTools(registry);
    RegisterSettingsTools(registry);
    RegisterTraceTools(registry);
    RegisterTasTools(registry);
    RegisterPerfTools(registry);
    RegisterProcessTools(registry);
    RegisterMemoryTools(registry);
    RegisterCoreTools(registry);
    RegisterEmulationTools(registry);
    RegisterInputTools(registry);
    RegisterDebugTools(registry);
    RegisterControlTools(registry);
    RegisterActTools(registry);
    RegisterDebuggerTools(registry);
    RegisterArtifactTools(registry);
    RegisterAbTestTools(registry);
}

} // namespace Mcp
