find_package(Qt6 REQUIRED COMPONENTS Core DBus)

set(CMAKE_AUTOMOC ON)

add_library(biome_ipc STATIC
    path_watcher.h
    path_watcher.cpp
    cursor_theme_watcher.h
    cursor_theme_watcher.cpp
    theme_watcher.h
    theme_watcher.cpp
    global_shortcuts_portal.h
    global_shortcuts_portal.cpp
    workspace_bridge.h
    workspace_bridge.cpp
)

add_dependencies(biome_ipc biome_wlroots_cxx_shim
    ${XDG_SHELL_PROTOCOL_HEADER_TARGET} ${LAYER_SHELL_PROTOCOL_HEADER_TARGET}
    ${CURSOR_SHAPE_PROTOCOL_HEADER_TARGET} ${OUTPUT_POWER_PROTOCOL_HEADER_TARGET}
    ${POINTER_CONSTRAINTS_PROTOCOL_HEADER_TARGET})

# BIOME_WLROOTS_SHIM_DIR must come before PkgConfig::WLROOTS's own include
# dir so the patched copies of wlr_scene.h/render/color.h are the ones found.
target_include_directories(biome_ipc PUBLIC
    ${BIOME_WLROOTS_SHIM_DIR}
    ${BIOME_PROTOCOL_DIR}
    ${CMAKE_SOURCE_DIR}
)

target_link_libraries(biome_ipc PUBLIC
    biome_desktop
    Qt6::Core
    Qt6::DBus
    PkgConfig::WLROOTS
)
