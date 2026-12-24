find_package(Qt6 REQUIRED COMPONENTS Core Gui Widgets)
find_package(ForestTheme 0.12.0 REQUIRED)

set(CMAKE_AUTOMOC ON)

qt_add_resources(BIOME_DECORATION_QRC_SOURCES theme/theme.qrc)

add_library(biome_decoration STATIC
    layout.h
    theme.h
    theme.cpp
    frame_widget.h
    frame_widget.cpp
    renderer.h
    renderer.cpp
    shadow.h
    shadow.cpp
    switcher.h
    switcher.cpp
    switcher_highlight.h
    switcher_highlight.cpp
    menu.h
    menu.cpp
    touch_identify.h
    touch_identify.cpp
    ${BIOME_DECORATION_QRC_SOURCES}
)

target_include_directories(biome_decoration PUBLIC ${CMAKE_SOURCE_DIR})

target_link_libraries(biome_decoration PUBLIC
    Qt6::Gui
    Qt6::Widgets
    ForestTheme::ForestTheme
)
