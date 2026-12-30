find_package(Qt6 REQUIRED COMPONENTS Core Gui)

add_executable(output_arrange_test
    output_arrange_test.cpp
    ${CMAKE_SOURCE_DIR}/core/output_arrange.cpp
)
target_include_directories(output_arrange_test PRIVATE ${CMAKE_SOURCE_DIR})
target_link_libraries(output_arrange_test PRIVATE PkgConfig::WLROOTS)
add_test(NAME output_arrange COMMAND output_arrange_test)

add_executable(output_config_test
    output_config_test.cpp
    ${CMAKE_SOURCE_DIR}/core/config.cpp
    ${CMAKE_SOURCE_DIR}/core/output_config.cpp
)
target_include_directories(output_config_test PRIVATE ${CMAKE_SOURCE_DIR})
target_link_libraries(output_config_test PRIVATE PkgConfig::WAYLAND_SERVER Qt6::Core)
add_test(NAME output_config COMMAND output_config_test)

add_executable(output_scale_test
    output_scale_test.cpp
    ${CMAKE_SOURCE_DIR}/core/output_scale.cpp
)
target_include_directories(output_scale_test PRIVATE ${CMAKE_SOURCE_DIR})
add_test(NAME output_scale COMMAND output_scale_test)

add_executable(pixel_align_test
    pixel_align_test.cpp
    ${CMAKE_SOURCE_DIR}/core/pixel_align.cpp
)
target_include_directories(pixel_align_test PRIVATE ${CMAKE_SOURCE_DIR})
add_test(NAME pixel_align COMMAND pixel_align_test)

add_executable(snap_layout_test
    snap_layout_test.cpp
    ${CMAKE_SOURCE_DIR}/desktop/snap_layout.cpp
)
target_include_directories(snap_layout_test PRIVATE ${CMAKE_SOURCE_DIR})
target_link_libraries(snap_layout_test PRIVATE PkgConfig::WLROOTS)
add_test(NAME snap_layout COMMAND snap_layout_test)

add_executable(touchpad_config_test
    touchpad_config_test.cpp
    ${CMAKE_SOURCE_DIR}/core/config.cpp
    ${CMAKE_SOURCE_DIR}/core/touchpad_config.cpp
)
target_include_directories(touchpad_config_test PRIVATE ${CMAKE_SOURCE_DIR})
target_link_libraries(touchpad_config_test PRIVATE Qt6::Core)
add_test(NAME touchpad_config COMMAND touchpad_config_test)

add_executable(trigger_test
    trigger_test.cpp
    ${CMAKE_SOURCE_DIR}/core/trigger.cpp
)
target_include_directories(trigger_test PRIVATE ${CMAKE_SOURCE_DIR})
target_link_libraries(trigger_test PRIVATE PkgConfig::WLROOTS PkgConfig::XKBCOMMON Qt6::Core)
add_test(NAME trigger COMMAND trigger_test)

add_executable(keybinding_table_test
    keybinding_table_test.cpp
    ${CMAKE_SOURCE_DIR}/core/config.cpp
    ${CMAKE_SOURCE_DIR}/core/keybinding_table.cpp
    ${CMAKE_SOURCE_DIR}/core/trigger.cpp
)
target_include_directories(keybinding_table_test PRIVATE ${CMAKE_SOURCE_DIR})
target_link_libraries(keybinding_table_test PRIVATE PkgConfig::WLROOTS PkgConfig::XKBCOMMON Qt6::Core)
add_test(NAME keybinding_table COMMAND keybinding_table_test)

add_executable(touch_map_test
    touch_map_test.cpp
    ${CMAKE_SOURCE_DIR}/core/touch_map.cpp
)
target_include_directories(touch_map_test PRIVATE ${CMAKE_SOURCE_DIR})
add_test(NAME touch_map COMMAND touch_map_test)

add_executable(cursor_config_test
    cursor_config_test.cpp
    ${CMAKE_SOURCE_DIR}/core/cursor_config.cpp
)
target_include_directories(cursor_config_test PRIVATE ${CMAKE_SOURCE_DIR})
target_link_libraries(cursor_config_test PRIVATE Qt6::Core)
add_test(NAME cursor_config COMMAND cursor_config_test)

add_executable(path_watcher_test
    path_watcher_test.cpp
    ${CMAKE_SOURCE_DIR}/ipc/path_watcher.cpp
)
target_include_directories(path_watcher_test PRIVATE ${CMAKE_SOURCE_DIR})
target_link_libraries(path_watcher_test PRIVATE Qt6::Core)
add_test(NAME path_watcher COMMAND path_watcher_test)

pkg_check_modules(XCB_EWMH REQUIRED IMPORTED_TARGET xcb-ewmh)
add_executable(app_icon_test
    app_icon_test.cpp
    ${CMAKE_SOURCE_DIR}/desktop/app_icon.cpp
)
target_include_directories(app_icon_test PRIVATE ${CMAKE_SOURCE_DIR})
target_link_libraries(app_icon_test PRIVATE Qt6::Core Qt6::Gui PkgConfig::XCB_EWMH)
add_test(NAME app_icon COMMAND app_icon_test)

add_executable(theme_test
    theme_test.cpp
)
target_include_directories(theme_test PRIVATE ${CMAKE_SOURCE_DIR})
target_link_libraries(theme_test PRIVATE biome_decoration)
add_test(NAME theme COMMAND theme_test)

add_executable(peer_sandbox_test
    peer_sandbox_test.cpp
    ${CMAKE_SOURCE_DIR}/core/peer_sandbox.cpp
)
target_include_directories(peer_sandbox_test PRIVATE ${CMAKE_SOURCE_DIR})
add_test(NAME peer_sandbox COMMAND peer_sandbox_test)

add_executable(log_test
    log_test.cpp
    ${CMAKE_SOURCE_DIR}/core/log.cpp
)
target_include_directories(log_test PRIVATE ${CMAKE_SOURCE_DIR})
target_link_libraries(log_test PRIVATE PkgConfig::WLROOTS)
add_test(NAME log COMMAND log_test)

add_executable(supervisor_test
    supervisor_test.cpp
    ${CMAKE_SOURCE_DIR}/core/lock_state.cpp
    ${CMAKE_SOURCE_DIR}/core/supervisor.cpp
)
target_include_directories(supervisor_test PRIVATE ${CMAKE_SOURCE_DIR})
add_test(NAME supervisor COMMAND supervisor_test)

add_executable(frame_clock_test
    frame_clock_test.cpp
    ${CMAKE_SOURCE_DIR}/core/frame_clock.cpp
)
target_include_directories(frame_clock_test PRIVATE ${CMAKE_SOURCE_DIR})
add_test(NAME frame_clock COMMAND frame_clock_test)

add_test(NAME versions COMMAND ${CMAKE_COMMAND} -DREPO=${CMAKE_SOURCE_DIR}
    -P ${CMAKE_CURRENT_SOURCE_DIR}/check_versions.cmake)

add_subdirectory(fuzz)

# Headless integration tests: one per file in tests/integration/scenarios.
find_program(DBUS_RUN_SESSION dbus-run-session)
option(BIOME_INTEGRATION_TESTS "Headless biome integration tests (needs dbus-run-session)" ON)
if(BIOME_INTEGRATION_TESTS AND DBUS_RUN_SESSION)
    pkg_check_modules(WAYLAND_CLIENT REQUIRED IMPORTED_TARGET wayland-client)
    set(itest_protocols
        "${WAYLAND_PROTOCOLS_DATADIR}/stable/presentation-time/presentation-time.xml"
        "${WAYLAND_PROTOCOLS_DATADIR}/stable/tablet/tablet-v2.xml"
        "${WAYLAND_PROTOCOLS_DATADIR}/stable/viewporter/viewporter.xml"
        "${WAYLAND_PROTOCOLS_DATADIR}/stable/xdg-shell/xdg-shell.xml"
        "${WAYLAND_PROTOCOLS_DATADIR}/staging/color-representation/color-representation-v1.xml"
        "${WAYLAND_PROTOCOLS_DATADIR}/staging/ext-data-control/ext-data-control-v1.xml"
        "${WAYLAND_PROTOCOLS_DATADIR}/staging/ext-foreign-toplevel-list/ext-foreign-toplevel-list-v1.xml"
        "${WAYLAND_PROTOCOLS_DATADIR}/staging/ext-image-capture-source/ext-image-capture-source-v1.xml"
        "${WAYLAND_PROTOCOLS_DATADIR}/staging/ext-image-copy-capture/ext-image-copy-capture-v1.xml"
        "${WAYLAND_PROTOCOLS_DATADIR}/staging/ext-session-lock/ext-session-lock-v1.xml"
        "${WAYLAND_PROTOCOLS_DATADIR}/staging/ext-workspace/ext-workspace-v1.xml"
        "${WAYLAND_PROTOCOLS_DATADIR}/staging/fractional-scale/fractional-scale-v1.xml"
        "${WAYLAND_PROTOCOLS_DATADIR}/staging/linux-drm-syncobj/linux-drm-syncobj-v1.xml"
        "${WAYLAND_PROTOCOLS_DATADIR}/staging/security-context/security-context-v1.xml"
        "${WAYLAND_PROTOCOLS_DATADIR}/staging/xdg-activation/xdg-activation-v1.xml"
        "${WAYLAND_PROTOCOLS_DATADIR}/unstable/keyboard-shortcuts-inhibit/keyboard-shortcuts-inhibit-unstable-v1.xml"
        "${WAYLAND_PROTOCOLS_DATADIR}/unstable/xdg-decoration/xdg-decoration-unstable-v1.xml"
        "${WAYLAND_PROTOCOLS_DATADIR}/unstable/text-input/text-input-unstable-v3.xml"
        "${CMAKE_SOURCE_DIR}/protocol/input-method-unstable-v2.xml"
        "${CMAKE_SOURCE_DIR}/protocol/virtual-keyboard-unstable-v1.xml"
        "${CMAKE_SOURCE_DIR}/protocol/wlr-foreign-toplevel-management-unstable-v1.xml"
        "${CMAKE_SOURCE_DIR}/protocol/wlr-layer-shell-unstable-v1.xml"
        "${CMAKE_SOURCE_DIR}/protocol/wlr-output-management-unstable-v1.xml"
        "${CMAKE_SOURCE_DIR}/protocol/wlr-output-power-management-unstable-v1.xml"
        "${CMAKE_SOURCE_DIR}/protocol/wlr-virtual-pointer-unstable-v1.xml")
    set(itest_dir "${CMAKE_CURRENT_BINARY_DIR}/integration-protocol")
    file(MAKE_DIRECTORY ${itest_dir})
    set(itest_sources)
    foreach(xml ${itest_protocols})
        get_filename_component(name ${xml} NAME_WE)
        add_custom_command(
            OUTPUT ${itest_dir}/${name}-client-protocol.h ${itest_dir}/${name}-protocol.c
            COMMAND ${WAYLAND_SCANNER_EXECUTABLE} client-header ${xml} ${itest_dir}/${name}-client-protocol.h
            COMMAND ${WAYLAND_SCANNER_EXECUTABLE} private-code ${xml} ${itest_dir}/${name}-protocol.c
            DEPENDS ${xml}
            VERBATIM)
        list(APPEND itest_sources ${itest_dir}/${name}-client-protocol.h ${itest_dir}/${name}-protocol.c)
    endforeach()

    add_executable(biome_test_client integration/client.c ${itest_sources})
    target_include_directories(biome_test_client PRIVATE ${itest_dir})
    target_link_libraries(biome_test_client PRIVATE PkgConfig::WAYLAND_CLIENT)

    add_executable(biome_pixel_client integration/pixel_client.c ${itest_sources})
    target_include_directories(biome_pixel_client PRIVATE ${itest_dir})
    target_link_libraries(biome_pixel_client PRIVATE PkgConfig::WAYLAND_CLIENT)

    pkg_check_modules(GIO REQUIRED IMPORTED_TARGET gio-2.0)
    add_executable(biome_portal_test integration/portal_test.c)
    target_link_libraries(biome_portal_test PRIVATE PkgConfig::GIO)

    add_library(biome_test_shim MODULE integration/shim.c)
    target_link_libraries(biome_test_shim PRIVATE PkgConfig::WLROOTS ${CMAKE_DL_LIBS})

    file(GLOB itest_scenarios CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/integration/scenarios/*.sh")
    foreach(scenario_file ${itest_scenarios})
        get_filename_component(scenario ${scenario_file} NAME_WE)
        add_test(NAME integration.${scenario}
            COMMAND ${DBUS_RUN_SESSION}
                --config-file=${CMAKE_CURRENT_SOURCE_DIR}/integration/session-bus.conf --
                ${CMAKE_CURRENT_SOURCE_DIR}/integration/run.sh
                $<TARGET_FILE:biome> $<TARGET_FILE:biome_test_client> $<TARGET_FILE:biome_test_shim> ${scenario})
        set_tests_properties(integration.${scenario} PROPERTIES TIMEOUT 60)
    endforeach()
elseif(BIOME_INTEGRATION_TESTS)
    message(WARNING "dbus-run-session not found; skipping headless integration tests")
endif()
