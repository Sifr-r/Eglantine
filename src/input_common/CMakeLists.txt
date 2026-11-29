# SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
# SPDX-License-Identifier: GPL-3.0-or-later

# SPDX-FileCopyrightText: 2018 yuzu Emulator Project
# SPDX-License-Identifier: GPL-2.0-or-later

function(add_input_common_variant target_name hid_target)
add_library(${target_name} STATIC
    drivers/camera.cpp
    drivers/camera.h
    drivers/keyboard.cpp
    drivers/keyboard.h
    drivers/mouse.cpp
    drivers/mouse.h
    drivers/tas_input.cpp
    drivers/tas_input.h
    drivers/touch_screen.cpp
    drivers/touch_screen.h
    drivers/udp_client.cpp
    drivers/udp_client.h
    drivers/virtual_amiibo.cpp
    drivers/virtual_amiibo.h
    drivers/virtual_gamepad.cpp
    drivers/virtual_gamepad.h
    helpers/stick_from_buttons.cpp
    helpers/stick_from_buttons.h
    helpers/touch_from_buttons.cpp
    helpers/touch_from_buttons.h
    helpers/udp_protocol.cpp
    helpers/udp_protocol.h
    input_engine.cpp
    input_engine.h
    input_mapping.cpp
    input_mapping.h
    input_poller.cpp
    input_poller.h
    main.cpp
    main.h
)

if (MSVC)
    target_compile_options(${target_name} PRIVATE
        /we4242 # 'identifier': conversion from 'type1' to 'type2', possible loss of data
        /we4254 # 'operator': conversion from 'type1:field_bits' to 'type2:field_bits', possible loss of data
        /we4800 # Implicit conversion from 'type' to bool. Possible information loss
    )
else()
    target_compile_options(${target_name} PRIVATE $<$<COMPILE_LANGUAGE:C,CXX>:-Wconversion>)
endif()

if (ANDROID)
    target_link_libraries(${target_name} PRIVATE android)
else()
    target_sources(${target_name} PRIVATE
        drivers/joycon.cpp
        drivers/joycon.h
        drivers/sdl_driver.cpp
        drivers/sdl_driver.h
        drivers/switch2.cpp
        drivers/switch2.h
        drivers/switch2_auto_pair.cpp
        drivers/switch2_auto_pair.h
        helpers/joycon_driver.cpp
        helpers/joycon_driver.h
        helpers/joycon_protocol/calibration.cpp
        helpers/joycon_protocol/calibration.h
        helpers/joycon_protocol/common_protocol.cpp
        helpers/joycon_protocol/common_protocol.h
        helpers/joycon_protocol/generic_functions.cpp
        helpers/joycon_protocol/generic_functions.h
        helpers/joycon_protocol/joycon_types.h
        helpers/joycon_protocol/irs.cpp
        helpers/joycon_protocol/irs.h
        helpers/joycon_protocol/nfc.cpp
        helpers/joycon_protocol/nfc.h
        helpers/joycon_protocol/poller.cpp
        helpers/joycon_protocol/poller.h
        helpers/joycon_protocol/ringcon.cpp
        helpers/joycon_protocol/ringcon.h
        helpers/joycon_protocol/rumble.cpp
        helpers/joycon_protocol/rumble.h
        helpers/switch2_protocol/switch2_ble_win.cpp
        helpers/switch2_protocol/switch2_driver.cpp
        helpers/switch2_protocol/switch2_driver.h
        helpers/switch2_protocol/switch2_transport.h
        helpers/switch2_protocol/switch2_types.cpp
        helpers/switch2_protocol/switch2_types.h
        helpers/switch2_protocol/switch2_usb.cpp)

    target_link_libraries(${target_name} PRIVATE SDL3::SDL3)
    target_compile_definitions(${target_name} PRIVATE HAVE_SDL3)

    if (WIN32)
        target_link_libraries(${target_name} PRIVATE windowsapp)
    endif()
endif()

if (ENABLE_LIBUSB)
    target_sources(${target_name} PRIVATE
        drivers/gc_adapter.cpp
        drivers/gc_adapter.h)

    target_link_libraries(${target_name} PRIVATE libusb::usb)
    target_compile_definitions(${target_name} PRIVATE ENABLE_LIBUSB)
endif()

create_target_directory_groups(${target_name})
target_link_libraries(${target_name} PUBLIC ${hid_target} PRIVATE common Boost::headers)
endfunction()

add_input_common_variant(nx1_input_common nx1_hid_core)
add_library(input_common ALIAS nx1_input_common)
if (TARGET nx2_hid_core)
    add_input_common_variant(nx2_input_common nx2_hid_core)
endif()
