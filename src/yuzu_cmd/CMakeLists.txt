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
    sdl_config.cpp
    sdl_config.h
    software_keyboard_applet.cpp
    software_keyboard_applet.h
    yuzu.cpp
    yuzu.rc
    ${OPENGL_SOURCES}
)

create_resource("../../dist/eden.bmp" "yuzu_cmd/yuzu_icon.h" "yuzu_icon")

function(configure_sdl_host_target target_name core_target video_core_target frontend_common_target input_common_target hid_core_target mcp_target)
    target_link_libraries(${target_name} PRIVATE
        classic_cartridge
        common
        ${core_target}
        ${input_common_target}
        ${frontend_common_target}
        ${video_core_target}
        nlohmann_json::nlohmann_json
    )

    if (ENABLE_MCP_SERVER)
        target_sources(${target_name} PRIVATE mcp_host_cli.cpp mcp_host_cli.h)
        target_link_libraries(${target_name} PRIVATE ${mcp_target} ${hid_core_target})
        target_compile_definitions(${target_name} PRIVATE YUZU_ENABLE_MCP)
    endif()
    if (ENABLE_OPENGL)
        target_link_libraries(${target_name} PRIVATE glad)
    endif()
    target_link_libraries(${target_name} PRIVATE ${PLATFORM_LIBRARIES} Threads::Threads SDL3::SDL3)
    target_include_directories(${target_name} PRIVATE ${RESOURCES_DIR})

    add_custom_command(TARGET ${target_name} POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${PROJECT_SOURCE_DIR}/dist/nx2_switches.txt" "$<TARGET_FILE_DIR:${target_name}>/nx2_switches.txt"
        VERBATIM)

    if(UNIX AND NOT APPLE)
        install(TARGETS ${target_name})
    endif()

    if(WIN32)
        # compile as a win32 gui application instead of a console application
        if(MSVC)
            # SDL's main implementation provides wmain when UNICODE is defined, which src/CMakeLists.txt
            # does for cl.exe but not for clang-cl; forcing mainCRTStartup failed to link with cl.exe.
            if(CXX_CLANG)
                set(YUZU_CMD_ENTRY mainCRTStartup)
            else()
                set(YUZU_CMD_ENTRY wmainCRTStartup)
            endif()
            set_target_properties(${target_name} PROPERTIES LINK_FLAGS_RELEASE "/SUBSYSTEM:WINDOWS /ENTRY:${YUZU_CMD_ENTRY}")
        elseif(MINGW)
            set_target_properties(${target_name} PROPERTIES LINK_FLAGS_RELEASE "-Wl,--subsystem,windows")
        endif()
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

add_executable(yuzu-cmd ${YUZU_CMD_HOST_SOURCES})
configure_sdl_host_target(yuzu-cmd nx1_core nx1_video_core nx1_frontend_common nx1_input_common nx1_hid_core nx1_mcp)

if(ENABLE_GPUI AND ENABLE_OPENGL)
    target_sources(yuzu-cmd PRIVATE
        ../emulation/libretro/core.cpp
        ../emulation/libretro/core.h
        libretro_output.cpp
        libretro_output.h
        libretro_session.cpp
        libretro_session.h
    )
    target_include_directories(yuzu-cmd SYSTEM PRIVATE "${PROJECT_SOURCE_DIR}/externals/libretro/include")
    target_compile_definitions(yuzu-cmd PRIVATE EGLANTINE_LIBRETRO_RUNTIME)
endif()

if(TARGET classic_runtime)
    target_sources(yuzu-cmd PRIVATE classic_session.cpp classic_session.h)
    target_link_libraries(yuzu-cmd PRIVATE classic_runtime OpenSSL::Crypto)
    target_compile_definitions(yuzu-cmd PRIVATE EGLANTINE_CLASSIC_RUNTIME)
    add_custom_command(TARGET yuzu-cmd POST_BUILD
        COMMAND "${CMAKE_COMMAND}" -E copy_directory
            "${PROJECT_BINARY_DIR}/classic-notices" "$<TARGET_FILE_DIR:yuzu-cmd>/licenses/classic"
        VERBATIM
    )
    install(DIRECTORY "${PROJECT_BINARY_DIR}/classic-notices/" DESTINATION "share/licenses/eglantine/classic")
endif()

if(TARGET nx2_core)
    add_executable(eden-nx2 ${YUZU_CMD_HOST_SOURCES})
    configure_sdl_host_target(eden-nx2 nx2_core nx2_video_core nx2_frontend_common nx2_input_common nx2_hid_core nx2_mcp)
endif()
