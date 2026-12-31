// SPDX-License-Identifier: LGPL-3.0-or-later
//
// Pure geometry for window snapping: 2D rational grid slots (columns and rows),
// outer screen edges with corner companion splits, visible interior window
// edges/seams, and multi-column / multi-row reflow.

#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

// Only box.h, not core/wlroots.hpp, so the unit test builds without generated protocol headers.
extern "C" {
#include <wlr/util/box.h>
}

// Named snap presets used by hotkeys, the maximize-button snap menu, and
// outer screen edges. Top is "maximize" (drag to the top edge).
enum class SnapZone {
    None,
    Left,
    Right,
    TopHalf,
    BottomHalf,
    TopLeft,
    TopRight,
    BottomLeft,
    BottomRight,
    LeftThird,
    CenterThird,
    RightThird,
    LeftTwoThirds,
    RightTwoThirds,
    Top,
};

// A snapped window's 2D grid position on its output's usable area: horizontal
// columns [col, col + col_span) of `cols`, vertical rows [row, row + row_span)
// of `rows`. An interior edge moved off its grid line by a linked resize has a
// custom position in kSnapUnits of the area; 0 = on the grid line.
struct SnapSlot {
    uint8_t col = 0;
    uint8_t col_span = 0; // 0 = unsnapped
    uint8_t cols = 0;
    uint8_t row = 0;
    uint8_t row_span = 0; // 0 = unsnapped
    uint8_t rows = 0;
    uint16_t left = 0;
    uint16_t right = 0;
    uint16_t top = 0;
    uint16_t bottom = 0;

    constexpr bool active() const { return col_span > 0 && cols > 0 && row_span > 0 && rows > 0; }
    constexpr bool operator==(const SnapSlot &o) const {
        return col == o.col && col_span == o.col_span && cols == o.cols &&
            row == o.row && row_span == o.row_span && rows == o.rows &&
            left == o.left && right == o.right && top == o.top && bottom == o.bottom;
    }
    constexpr bool operator!=(const SnapSlot &o) const { return !(*this == o); }
};

// Drag target: either a concrete slot, maximize (top edge), or inactive.
struct SnapTarget {
    SnapSlot slot = {};
    bool maximize = false;

    constexpr bool active() const { return maximize || slot.active(); }
    constexpr bool operator==(const SnapTarget &o) const {
        return slot == o.slot && maximize == o.maximize;
    }
    constexpr bool operator!=(const SnapTarget &o) const { return !(*this == o); }
};

// A visible non-dragged window on the target output, in front-to-back order.
struct SnapSceneWindow {
    bool maximized = false;
    SnapSlot slot = {};
    wlr_box frame = {};
    int min_width = 0; // smallest frame the client accepts
    int min_height = 0;
};

struct SnapReflow {
    size_t window_index = 0; // index into the SnapSceneWindow vector
    SnapSlot slot = {};
};

struct SnapHit {
    SnapTarget target = {};
    std::vector<SnapReflow> reflow;
};

constexpr int kMaxSnapColumns = 4;
constexpr int kMinSnapColumnWidth = 320;
constexpr int kMaxSnapRows = 4;
constexpr int kMinSnapRowHeight = 200;
// Smallest frame a linked resize shrinks a window to.
constexpr int kMinSnapResizeWidth = 160;
constexpr int kMinSnapResizeHeight = 120;
// Divisible by every supported column/row count, so grid lines are exact.
constexpr int kSnapUnits = 60000;

// A window edge (WLR_EDGE_*) on a line being dragged.
struct SnapLink {
    size_t window_index = 0; // index into the SnapSceneWindow vector
    uint32_t edge = 0;
};

// A draggable line between snapped windows; no links = not draggable.
struct SnapLine {
    std::vector<SnapLink> links;
    int pos = 0;        // layout coordinates
    int lo = 0, hi = 0; // allowed positions, kSnapUnits
};

SnapSlot snap_slot_for_zone(SnapZone zone);

// Outer frame box for `slot` within `area` (the output's usable area).
wlr_box snap_frame_box(const wlr_box &area, SnapSlot slot);

// Same grid cell, ignoring custom edge positions.
bool snap_same_cell(SnapSlot a, SnapSlot b);

// `slot` with one WLR_EDGE_* edge moved to `units`.
SnapSlot snap_slot_with_edge(SnapSlot slot, uint32_t edge, int units);

// The kSnapUnits position that snap_frame_box() maps back to `offset` of `extent` px.
int snap_units_from_px(int offset, int extent);

// Moves slot's grid-line edges to where visible snapped windows have the same
// line, so it fills up to resized neighbors. Unchanged if that leaves no room.
SnapSlot snap_glue_slot(const wlr_box &usable_area, const std::vector<SnapSceneWindow> &windows, SnapSlot slot);

// The line under `edge` of windows[index] and every window edge that has to move
// with it: the whole column divider (row divider when a full-width row exists),
// or just the windows touching along the line on the other axis.
SnapLine snap_shared_line(const wlr_box &usable_area, const std::vector<SnapSceneWindow> &windows,
    size_t index, uint32_t edge);

// WLR_EDGE_* bitmask for xdg_toplevel.set_tiled().
uint32_t snap_tiled_edges(SnapSlot slot);

// If snapping to `slot` (e.g. a quarter via hotkey or snap menu) splits a
// single visible full-height column or full-width row in half, returns the
// reflow moving that window into the free half.
std::vector<SnapReflow> snap_companion_reflow(const wlr_box &usable_area,
    const std::vector<SnapSceneWindow> &windows, SnapSlot slot);

// Resolves a drag pointer position on an output (`output_box` = full output
// layout box, `usable_area` = minus panels) against visible windows (front to
// back, excluding the dragged window). Outer screen edges take priority.
SnapHit snap_hit_at_point(const wlr_box &output_box, const wlr_box &usable_area,
    const std::vector<SnapSceneWindow> &windows, double lx, double ly);
