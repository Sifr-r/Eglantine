# SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
# SPDX-License-Identifier: GPL-3.0-or-later

# SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
# SPDX-License-Identifier: GPL-3.0-or-later

# SPDX-FileCopyrightText: 2018 yuzu Emulator Project
# SPDX-License-Identifier: GPL-2.0-or-later

# Credits to Samantas5855 and others for this function.
function(create_resource file output filename)
    # Read hex data from file
    file(READ ${file} filedata HEX)
    # Convert hex data for C compatibility
    string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," filedata ${filedata})
    # Write data to output file
    set(RESOURCES_DIR "${PROJECT_BINARY_DIR}/dist" PARENT_SCOPE)
    file(WRITE "${PROJECT_BINARY_DIR}/dist/${output}" "const unsigned char ${filename}[] = {${filedata}};\nconst unsigned ${filename}_size = sizeof(${filename});\n")
endfunction()

if (ENABLE_OPENGL)
    list(APPEND OPENGL_SOURCES
        emu_window/emu_window_sdl3_gl.cpp
        emu_window/emu_window_sdl3_gl.h
    )
else()
    set(OPENGL_SOURCES "")
endif()

set(YUZU_CMD_HOST_SOURCES
    core_dispatch.cpp
    core_dispatch.h
    emu_window/embedded_window.cpp
    emu_window/embedded_window.h
    emu_window/emu_window_sdl3.cpp
    emu_window/emu_window_sdl3.h
    emu_window/emu_window_sdl3_null.cpp
    emu_window/emu_window_sdl3_null.h
    emu_window/emu_window_sdl3_vk.cpp
    emu_window/emu_window_sdl3_vk.h
    gpui_content.cpp
    gpui_content.h
    gpui_controller.cpp
    gpui_controller.h
    gpui_library.cpp
    gpui_library.h
    gpui_session.cpp
    gpui_session.h
    hosted_sdl_session.cpp
    hosted_sdl_session.h
    sdl_config.cpp
    sdl_config.h
    sdl_host_window.cpp
    sdl_host_window.h
    software_keyboard_applet.cpp
    software_keyboard_applet.h
    tas_controller.cpp
    tas_controller.h
    yuzu.cpp
    ${OPENGL_SOURCES}
)

create_resource("../../dist/eden.bmp" "yuzu_cmd/yuzu_icon.h" "yuzu_icon")

function(configure_sdl_host_target target_name output_name core_target video_core_target frontend_common_target input_common_target hid_core_target mcp_target)
    target_compile_definitions(${target_name} PRIVATE EGLANTINE_CORE_LIBRARY)
    target_link_libraries(${target_name} PRIVATE
        classic_cartridge
        common
        gpui_ipc
        ${core_target}
        ${hid_core_target}
        ${input_common_target}
        ${frontend_common_target}
        ${video_core_target}
        nlohmann_json::nlohmann_json
    )

    if (ENABLE_MCP_SERVER)
        target_sources(${target_name} PRIVATE mcp_host_cli.cpp mcp_host_cli.h)
        target_link_libraries(${target_name} PRIVATE ${mcp_target})
        target_compile_definitions(${target_name} PRIVATE YUZU_ENABLE_MCP)
    endif()
    if (ENABLE_OPENGL)
        target_link_libraries(${target_name} PRIVATE glad)
    endif()
    target_link_libraries(${target_name} PRIVATE ${PLATFORM_LIBRARIES} Threads::Threads SDL3::SDL3)
    target_include_directories(${target_name} PRIVATE ${RESOURCES_DIR})

    set_target_properties(${target_name} PROPERTIES
        PREFIX ""
        OUTPUT_NAME "${output_name}"
        RUNTIME_OUTPUT_DIRECTORY "${PROJECT_BINARY_DIR}/bin/cores"
        RUNTIME_OUTPUT_DIRECTORY_RELEASE "${PROJECT_BINARY_DIR}/bin/cores"
        RUNTIME_OUTPUT_DIRECTORY_DEBUG "${PROJECT_BINARY_DIR}/bin/cores"
        RUNTIME_OUTPUT_DIRECTORY_RELWITHDEBINFO "${PROJECT_BINARY_DIR}/bin/cores"
        RUNTIME_OUTPUT_DIRECTORY_MINSIZEREL "${PROJECT_BINARY_DIR}/bin/cores"
        LIBRARY_OUTPUT_DIRECTORY "${PROJECT_BINARY_DIR}/bin/cores"
        LIBRARY_OUTPUT_DIRECTORY_RELEASE "${PROJECT_BINARY_DIR}/bin/cores"
        LIBRARY_OUTPUT_DIRECTORY_DEBUG "${PROJECT_BINARY_DIR}/bin/cores"
        LIBRARY_OUTPUT_DIRECTORY_RELWITHDEBINFO "${PROJECT_BINARY_DIR}/bin/cores"
        LIBRARY_OUTPUT_DIRECTORY_MINSIZEREL "${PROJECT_BINARY_DIR}/bin/cores"
        ARCHIVE_OUTPUT_DIRECTORY "${PROJECT_BINARY_DIR}/lib/cores"
        ARCHIVE_OUTPUT_DIRECTORY_RELEASE "${PROJECT_BINARY_DIR}/lib/cores"
        ARCHIVE_OUTPUT_DIRECTORY_DEBUG "${PROJECT_BINARY_DIR}/lib/cores"
        ARCHIVE_OUTPUT_DIRECTORY_RELWITHDEBINFO "${PROJECT_BINARY_DIR}/lib/cores"
        ARCHIVE_OUTPUT_DIRECTORY_MINSIZEREL "${PROJECT_BINARY_DIR}/lib/cores"
    )

    add_custom_command(TARGET ${target_name} POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${PROJECT_SOURCE_DIR}/dist/nx2_switches.txt" "${PROJECT_BINARY_DIR}/bin/nx2_switches.txt"
        VERBATIM)

    if(UNIX AND NOT APPLE)
        install(TARGETS ${target_name}
            LIBRARY DESTINATION bin/cores
            RUNTIME DESTINATION bin/cores)
    endif()

    create_target_directory_groups(${target_name})

    # needed for vma
    if (NOT MSVC)
        target_compile_options(${target_name} PRIVATE
            $<$<COMPILE_LANGUAGE:C,CXX>:-Wno-conversion>
            $<$<COMPILE_LANGUAGE:C,CXX>:-Wno-unused-variable>
            $<$<COMPILE_LANGUAGE:C,CXX>:-Wno-unused-parameter>
            $<$<COMPILE_LANGUAGE:C,CXX>:-Wno-missing-field-initializers>)
    endif()
endfunction()

add_library(eglantine-core-nx1 SHARED ${YUZU_CMD_HOST_SOURCES})
configure_sdl_host_target(eglantine-core-nx1 "eglantine_nx1" nx1_core nx1_video_core nx1_frontend_common nx1_input_common nx1_hid_core nx1_mcp)

if(ENABLE_GPUI AND ENABLE_OPENGL)
    target_sources(eglantine-core-nx1 PRIVATE
        ../emulation/libretro/core.cpp
        ../emulation/libretro/core.h
        libretro_output.cpp
        libretro_output.h
        libretro_session.cpp
        libretro_session.h
    )
    target_include_directories(eglantine-core-nx1 SYSTEM PRIVATE "${PROJECT_SOURCE_DIR}/externals/libretro/include")
    target_compile_definitions(eglantine-core-nx1 PRIVATE EGLANTINE_LIBRETRO_RUNTIME)
endif()

if(TARGET classic_runtime)
    target_sources(eglantine-core-nx1 PRIVATE classic_session.cpp classic_session.h)
    target_link_libraries(eglantine-core-nx1 PRIVATE classic_runtime OpenSSL::Crypto)
    target_compile_definitions(eglantine-core-nx1 PRIVATE EGLANTINE_CLASSIC_RUNTIME)
    add_custom_command(TARGET eglantine-core-nx1 POST_BUILD
        COMMAND "${CMAKE_COMMAND}" -E copy_directory
            "${PROJECT_BINARY_DIR}/classic-notices" "${PROJECT_BINARY_DIR}/bin/licenses/classic"
        VERBATIM
    )
    install(DIRECTORY "${PROJECT_BINARY_DIR}/classic-notices/" DESTINATION "share/licenses/eglantine/classic")
endif()

if(TARGET ds_core AND TARGET ctr_core)
    target_sources(eglantine-core-nx1 PRIVATE handheld_session.cpp handheld_session.h)
    target_link_libraries(eglantine-core-nx1 PRIVATE ds_core ctr_core)
    target_compile_definitions(eglantine-core-nx1 PRIVATE EGLANTINE_HANDHELD_RUNTIME)
endif()

if(TARGET nx2_core)
    add_library(eglantine-core-nx2 SHARED ${YUZU_CMD_HOST_SOURCES})
    configure_sdl_host_target(eglantine-core-nx2 "eglantine_nx2" nx2_core nx2_video_core nx2_frontend_common nx2_input_common nx2_hid_core nx2_mcp)
endif()
