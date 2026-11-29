# SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
# SPDX-License-Identifier: GPL-3.0-or-later

# SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
# SPDX-License-Identifier: GPL-3.0-or-later

# Built-in MCP (Model Context Protocol) server. See tools/mcp/README.md.

function(add_mcp_variant target_name core_target hid_target input_target)
    add_library(${target_name} STATIC
        activity.h
        context.cpp
        control.cpp
        control.h
        context.h
        dashboard.h
        host.h
        protocol.cpp
        protocol.h
        server.cpp
        server.h
        timeline.cpp
        timeline.h
        tool.cpp
        tool.h
        tool_registry.cpp
        tool_registry.h
        tools/abtest_tools.cpp
        tools/act_tools.cpp
        tools/artifact_tools.cpp
        tools/core_tools.cpp
        tools/debugger_tools.cpp
        tools/emulation_tools.cpp
        tools/game_state_tools.cpp
        tools/input_tools.cpp
        tools/memory_tools.cpp
        tools/perf_tools.cpp
        tools/process_tools.cpp
        tools/debug_tools.cpp
        tools/control_tools.cpp
        tools/settings_tools.cpp
        tools/tas_tools.cpp
        tools/timeline_tools.cpp
        tools/trace_tools.cpp
        tools/tool_helpers.h
    )

    target_link_libraries(${target_name} PUBLIC common ${core_target} PRIVATE ${hid_target} ${input_target} httplib::httplib nlohmann_json::nlohmann_json)
    create_target_directory_groups(${target_name})
endfunction()

add_mcp_variant(nx1_mcp nx1_core nx1_hid_core nx1_input_common)
add_library(mcp ALIAS nx1_mcp)
add_mcp_variant(nx2_mcp nx2_core nx2_hid_core nx2_input_common)
