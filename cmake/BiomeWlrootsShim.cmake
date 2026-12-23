# SPDX-License-Identifier: LGPL-3.0-or-later
#
# A few wlroots headers aren't valid C++ as-is, for two different reasons:
#
# - wlr_scene.h / render/color.h declare parameters like
#   `const float color[static 4]`. That syntax is C99-only - a hard parse
#   error in C++, not just a linkage issue `extern "C"` can paper over. The
#   `static N` there is only a hint that the caller passes at least N
#   elements; the parameter still decays to a plain pointer either way, so
#   dropping the hint changes neither the signature nor the ABI.
# - wlr/xwayland/xwayland.h declares `struct wlr_xwayland_surface` with a
#   member named `class` (the X11 WM_CLASS hint) - a reserved C++ keyword,
#   so it can't be used as an identifier even inside `extern "C"` (that only
#   affects linkage, not the parser). Renamed to `class_`; same offset,
#   same ABI, just a different source-level name to access it by.
# - wlr/types/wlr_layer_shell_v1.h has the identical problem: a
#   `char *namespace;` struct field (the layer-shell "namespace" string) -
#   `namespace` is likewise a reserved C++ keyword. Renamed to `namespace_`,
#   same fix as above. (The generated protocol header this file itself
#   #includes has the same collision from the wire protocol's own arg name -
#   fixed at the source instead, by renaming that arg in Biome's vendored
#   protocol/wlr-layer-shell-unstable-v1.xml.)
# - wlr/types/wlr_input_method_v2.h: a `delete` field, renamed to `delete_`.
#
# This copies just the affected headers into the build dir with the fix
# applied, and puts that directory ahead of the system one on the include
# path so `#include <wlr/...>` resolves to the patched copy.

find_package(PkgConfig REQUIRED)
pkg_get_variable(WLROOTS_INCLUDEDIR wlroots-0.20 includedir)
set(BIOME_WLROOTS_SYSTEM_INCLUDE_DIR "${WLROOTS_INCLUDEDIR}/wlroots-0.20")

set(BIOME_WLROOTS_SHIM_DIR "${CMAKE_BINARY_DIR}/wlroots-cxx-shim")
set(BIOME_WLROOTS_SHIM_HEADERS "")

function(biome_patch_cxx_header relpath)
    cmake_parse_arguments(ARG "" "SED_EXPR" "" ${ARGN})
    if(NOT ARG_SED_EXPR)
        set(ARG_SED_EXPR "s/\\[static ([0-9]+)\\]/[\\1]/g")
    endif()
    set(src "${BIOME_WLROOTS_SYSTEM_INCLUDE_DIR}/${relpath}")
    set(dst "${BIOME_WLROOTS_SHIM_DIR}/${relpath}")
    get_filename_component(dst_dir ${dst} DIRECTORY)
    file(MAKE_DIRECTORY ${dst_dir})
    add_custom_command(
        OUTPUT ${dst}
        COMMAND sed -E "${ARG_SED_EXPR}" ${src} > ${dst}
        DEPENDS ${src}
        COMMENT "Patching ${relpath} for C++ compatibility"
        VERBATIM
    )
    set(BIOME_WLROOTS_SHIM_HEADERS ${BIOME_WLROOTS_SHIM_HEADERS} ${dst} PARENT_SCOPE)
endfunction()

biome_patch_cxx_header("wlr/types/wlr_scene.h")
biome_patch_cxx_header("wlr/render/color.h")
biome_patch_cxx_header("wlr/xwayland/xwayland.h"
    SED_EXPR "s/\\bclass\\b/class_/")
biome_patch_cxx_header("wlr/types/wlr_layer_shell_v1.h"
    SED_EXPR "s/\\bnamespace\\b/namespace_/g")
biome_patch_cxx_header("wlr/types/wlr_input_method_v2.h"
    SED_EXPR "s/\\bdelete\\b/delete_/")

add_custom_target(biome_wlroots_cxx_shim DEPENDS ${BIOME_WLROOTS_SHIM_HEADERS})
