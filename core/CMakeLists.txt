find_package(Qt6 REQUIRED COMPONENTS Core DBus)

find_package(PkgConfig REQUIRED)
# qt_glib_bridge.cpp drives g_main_context_default() directly.
pkg_check_modules(GLIB REQUIRED IMPORTED_TARGET glib-2.0)
# pointer_constraints.cpp calls pixman directly; wlroots only links it privately.
pkg_check_modules(PIXMAN REQUIRED IMPORTED_TARGET pixman-1)
# output_color.cpp sets a DRM connector property directly.
pkg_check_modules(LIBDRM REQUIRED IMPORTED_TARGET libdrm)
# input.cpp configures touchpad libinput device settings directly.
pkg_check_modules(LIBINPUT REQUIRED IMPORTED_TARGET libinput)

add_executable(biome
    main.cpp
    lock_state.h
    lock_state.cpp
    supervisor.h
    supervisor.cpp
    log.h
    log.cpp
    renderer.h
    renderer.cpp
    server.h
    layers.h
    layers.cpp
    output.h
    output.cpp
    frame_clock.h
    frame_clock.cpp
    commit_fence.h
    commit_fence.cpp
    output_arrange.h
    output_arrange.cpp
    output_management.h
    output_management.cpp
    gamma.h
    gamma.cpp
    output_color.h
    output_color.cpp
    output_power.h
    output_power.cpp
    config.h
    config.cpp
    cursor_config.h
    cursor_config.cpp
    output_config.h
    output_config.cpp
    output_scale.h
    output_scale.cpp
    # Pixel-exact window geometry at fractional scales.
    pixel_align.cpp
    pixel_crop.cpp
    fade_config.h
    fade_config.cpp
    touchpad_config.h
    touchpad_config.cpp
    input.h
    input.cpp
    keybindings.h
    keybindings.cpp
    keybinding_table.h
    keybinding_table.cpp
    trigger.h
    trigger.cpp
    cursor.h
    cursor.cpp
    tablet.h
    tablet.cpp
    text_input.h
    text_input.cpp
    touch.h
    touch.cpp
    touch_map.h
    touch_map.cpp
    touch_store.h
    touch_store.cpp
    pointer_constraints.h
    pointer_constraints.cpp
    peer_sandbox.h
    peer_sandbox.cpp
    security.h
    security.cpp
    qt_glib_bridge.h
    qt_glib_bridge.cpp
    wlroots.hpp
)

add_dependencies(biome biome_wlroots_cxx_shim
    ${XDG_SHELL_PROTOCOL_HEADER_TARGET} ${LAYER_SHELL_PROTOCOL_HEADER_TARGET}
    ${CURSOR_SHAPE_PROTOCOL_HEADER_TARGET} ${OUTPUT_POWER_PROTOCOL_HEADER_TARGET}
    ${POINTER_CONSTRAINTS_PROTOCOL_HEADER_TARGET})

# BIOME_WLROOTS_SHIM_DIR must come before PkgConfig::WLROOTS's own include
# dir so the patched copies of wlr_scene.h/render/color.h are the ones found.
target_include_directories(biome PRIVATE
    ${BIOME_WLROOTS_SHIM_DIR}
    ${BIOME_PROTOCOL_DIR}
    ${CMAKE_SOURCE_DIR}
)
target_link_libraries(biome PRIVATE
    biome_desktop
    biome_decoration
    biome_ipc
    PkgConfig::WLROOTS
    PkgConfig::WAYLAND_SERVER
    PkgConfig::XKBCOMMON
    PkgConfig::GLIB
    PkgConfig::PIXMAN
    PkgConfig::LIBDRM
    PkgConfig::LIBINPUT
    Qt6::Core
    Qt6::DBus
)

install(TARGETS biome RUNTIME DESTINATION bin)

# Describes the built-in key actions for a shell's settings UI.
add_executable(biome_keybinding_table_gen keybinding_table_gen.cpp keybinding_table.cpp trigger.cpp config.cpp)
target_include_directories(biome_keybinding_table_gen PRIVATE ${CMAKE_SOURCE_DIR})
target_link_libraries(biome_keybinding_table_gen PRIVATE PkgConfig::WLROOTS PkgConfig::XKBCOMMON Qt6::Core)
set(BIOME_KEYBINDINGS_JSON ${CMAKE_BINARY_DIR}/compositor-keybindings/biome.json)
file(MAKE_DIRECTORY ${CMAKE_BINARY_DIR}/compositor-keybindings)
add_custom_command(OUTPUT ${BIOME_KEYBINDINGS_JSON}
    COMMAND biome_keybinding_table_gen ${BIOME_KEYBINDINGS_JSON}
    DEPENDS biome_keybinding_table_gen
    VERBATIM)
add_custom_target(biome_keybindings_json ALL DEPENDS ${BIOME_KEYBINDINGS_JSON})
install(FILES ${BIOME_KEYBINDINGS_JSON} DESTINATION /usr/share/compositor-keybindings)
