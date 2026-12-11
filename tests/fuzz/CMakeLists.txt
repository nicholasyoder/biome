# Deterministic replayable fuzz targets for Biome parsers:
#   - fuzz_replay_<name>: built with any compiler and run in CTest over
#     corpus/<name> plus fixed-seed pseudo-random inputs;
#   - fuzz_<name>: built with Clang libFuzzer + ASan/UBSan when
#     -DBIOME_BUILD_FUZZERS=ON.

option(BIOME_BUILD_FUZZERS "Build Clang libFuzzer targets" OFF)

add_library(biome_fuzz_replay STATIC replay.c)
target_include_directories(biome_fuzz_replay PUBLIC ${CMAKE_SOURCE_DIR})
set_target_properties(biome_fuzz_replay PROPERTIES C_STANDARD 11 C_STANDARD_REQUIRED ON)

if(BIOME_BUILD_FUZZERS)
    if(NOT CMAKE_CXX_COMPILER_ID MATCHES "Clang")
        message(FATAL_ERROR "BIOME_BUILD_FUZZERS requires Clang++ (libFuzzer)")
    endif()
    set(BIOME_FUZZ_COMPILE_OPTIONS -fsanitize=fuzzer-no-link,address,undefined -fno-sanitize-recover=undefined)
    set(BIOME_FUZZ_LINK_OPTIONS -fsanitize=fuzzer,address,undefined)
endif()

function(biome_add_fuzz_target name random_count)
    cmake_parse_arguments(ARG "" "" "SOURCES;LIBS" ${ARGN})

    add_executable(fuzz_replay_${name} fuzz_${name}.cpp ${ARG_SOURCES})
    target_include_directories(fuzz_replay_${name} PRIVATE ${CMAKE_SOURCE_DIR})
    target_link_libraries(fuzz_replay_${name} PRIVATE biome_fuzz_replay ${ARG_LIBS})
    add_test(NAME fuzz.${name}
        COMMAND fuzz_replay_${name} ${CMAKE_CURRENT_SOURCE_DIR}/corpus/${name} --random ${random_count})
    set_tests_properties(fuzz.${name} PROPERTIES TIMEOUT 60)

    if(BIOME_BUILD_FUZZERS)
        add_executable(fuzz_${name} fuzz_${name}.cpp ${ARG_SOURCES})
        target_include_directories(fuzz_${name} PRIVATE ${CMAKE_SOURCE_DIR})
        target_link_libraries(fuzz_${name} PRIVATE ${ARG_LIBS})
        target_compile_options(fuzz_${name} PRIVATE ${BIOME_FUZZ_COMPILE_OPTIONS})
        target_link_options(fuzz_${name} PRIVATE ${BIOME_FUZZ_LINK_OPTIONS})
    endif()
endfunction()

biome_add_fuzz_target(trigger 5000
    SOURCES
        ${CMAKE_SOURCE_DIR}/core/trigger.cpp
    LIBS
        PkgConfig::WLROOTS PkgConfig::XKBCOMMON Qt6::Core
)

biome_add_fuzz_target(app_icon 5000
    SOURCES
        ${CMAKE_SOURCE_DIR}/desktop/app_icon.cpp
    LIBS
        Qt6::Core Qt6::Gui PkgConfig::XCB_EWMH
)

biome_add_fuzz_target(output_config 5000
    SOURCES
        ${CMAKE_SOURCE_DIR}/core/config.cpp
        ${CMAKE_SOURCE_DIR}/core/output_config.cpp
        ${CMAKE_SOURCE_DIR}/core/output_scale.cpp
        ${CMAKE_SOURCE_DIR}/core/output_arrange.cpp
    LIBS
        PkgConfig::WLROOTS PkgConfig::WAYLAND_SERVER Qt6::Core
)
