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
// of `rows`.
struct SnapSlot {
    uint8_t col = 0;
    uint8_t col_span = 0; // 0 = unsnapped
    uint8_t cols = 0;
    uint8_t row = 0;
    uint8_t row_span = 0; // 0 = unsnapped
    uint8_t rows = 0;

    constexpr bool active() const { return col_span > 0 && cols > 0 && row_span > 0 && rows > 0; }
    constexpr bool operator==(const SnapSlot &o) const {
        return col == o.col && col_span == o.col_span && cols == o.cols &&
            row == o.row && row_span == o.row_span && rows == o.rows;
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

SnapSlot snap_slot_for_zone(SnapZone zone);

// Outer frame box for `slot` within `area` (the output's usable area).
wlr_box snap_frame_box(const wlr_box &area, SnapSlot slot);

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
