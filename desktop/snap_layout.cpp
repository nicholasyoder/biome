// SPDX-License-Identifier: LGPL-3.0-or-later

#include "desktop/snap_layout.h"

extern "C" {
#include <wlr/util/edges.h>
}

#include <algorithm>
#include <cmath>
#include <limits>
#include <numeric>

namespace {

constexpr int kEdge = 24;
constexpr int kCorner = 96;
constexpr int kSeam = 16; // half-width of interior window edge snap strips
constexpr int kGridLcm = 12; // LCM of supported column/row counts (1..4)

bool box_contains(const wlr_box &b, double x, double y) {
    return x >= b.x && x < b.x + b.width && y >= b.y && y < b.y + b.height;
}

bool boxes_overlap(const wlr_box &a, const wlr_box &b) {
    wlr_box inter = {};
    return wlr_box_intersection(&inter, &a, &b) && inter.width > 0 && inter.height > 0;
}

enum class OuterEdge {
    None,
    Left,
    Right,
    Top,
    Bottom,
    TopLeft,
    TopRight,
    BottomLeft,
    BottomRight,
};

OuterEdge outer_edge_at(const wlr_box &b, double lx, double ly) {
    if (!box_contains(b, lx, ly)) {
        return OuterEdge::None;
    }
    const bool left = lx < b.x + kEdge;
    const bool right = lx >= b.x + b.width - kEdge;
    const bool top = ly < b.y + kEdge;
    const bool bottom = ly >= b.y + b.height - kEdge;
    const bool near_top = ly < b.y + kCorner;
    const bool near_bottom = ly >= b.y + b.height - kCorner;
    const bool near_left = lx < b.x + kCorner;
    const bool near_right = lx >= b.x + b.width - kCorner;

    if ((left && near_top) || (top && near_left)) return OuterEdge::TopLeft;
    if ((right && near_top) || (top && near_right)) return OuterEdge::TopRight;
    if ((left && near_bottom) || (bottom && near_left)) return OuterEdge::BottomLeft;
    if ((right && near_bottom) || (bottom && near_right)) return OuterEdge::BottomRight;
    if (top) return OuterEdge::Top;
    if (bottom) return OuterEdge::Bottom;
    if (left) return OuterEdge::Left;
    if (right) return OuterEdge::Right;
    return OuterEdge::None;
}

SnapTarget default_outer_target(OuterEdge edge, bool has_snapped) {
    switch (edge) {
    case OuterEdge::Left: return {snap_slot_for_zone(SnapZone::Left), false};
    case OuterEdge::Right: return {snap_slot_for_zone(SnapZone::Right), false};
    case OuterEdge::Top:
        return has_snapped ? SnapTarget{snap_slot_for_zone(SnapZone::TopHalf), false} : SnapTarget{{}, true};
    case OuterEdge::Bottom: return {snap_slot_for_zone(SnapZone::BottomHalf), false};
    case OuterEdge::TopLeft: return {snap_slot_for_zone(SnapZone::TopLeft), false};
    case OuterEdge::TopRight: return {snap_slot_for_zone(SnapZone::TopRight), false};
    case OuterEdge::BottomLeft: return {snap_slot_for_zone(SnapZone::BottomLeft), false};
    case OuterEdge::BottomRight: return {snap_slot_for_zone(SnapZone::BottomRight), false};
    case OuterEdge::None:
    default: return {};
    }
}

// Vertical slice for a newly inserted/filled full-screen column from pointer Y.
void row_slice_for_y(const wlr_box &area, double ly, uint8_t &row, uint8_t &row_span, uint8_t &rows) {
    if (ly < area.y + kCorner) {
        row = 0;
        row_span = 1;
        rows = 2;
    } else if (ly >= area.y + area.height - kCorner) {
        row = 1;
        row_span = 1;
        rows = 2;
    } else {
        row = 0;
        row_span = 1;
        rows = 1;
    }
}

// Slot edges in kSnapUnits.
struct SlotEdges {
    int x0 = 0, x1 = 0, y0 = 0, y1 = 0;
};

SlotEdges grid_edges(SnapSlot s) {
    return {kSnapUnits * s.col / s.cols, kSnapUnits * (s.col + s.col_span) / s.cols,
        kSnapUnits * s.row / s.rows, kSnapUnits * (s.row + s.row_span) / s.rows};
}

SlotEdges slot_edges(SnapSlot s) {
    const SlotEdges grid = grid_edges(s);
    return {s.left != 0 ? s.left : grid.x0, s.right != 0 ? s.right : grid.x1,
        s.top != 0 ? s.top : grid.y0, s.bottom != 0 ? s.bottom : grid.y1};
}

// `s` moved to another row/column; the other axis keeps its custom edges.
SnapSlot with_row(SnapSlot s, int row, int row_span, int rows) {
    s.row = static_cast<uint8_t>(row);
    s.row_span = static_cast<uint8_t>(row_span);
    s.rows = static_cast<uint8_t>(rows);
    s.top = s.bottom = 0;
    return s;
}

SnapSlot with_col(SnapSlot s, int col, int col_span, int cols) {
    s.col = static_cast<uint8_t>(col);
    s.col_span = static_cast<uint8_t>(col_span);
    s.cols = static_cast<uint8_t>(cols);
    s.left = s.right = 0;
    return s;
}

struct ActiveSnapped {
    size_t window_index = 0;
    SnapSlot slot = {};
    wlr_box box = {};
};

std::vector<ActiveSnapped> collect_active_snapped(
        const wlr_box &usable_area, const std::vector<SnapSceneWindow> &windows) {
    std::vector<ActiveSnapped> active;
    for (size_t i = 0; i < windows.size(); ++i) {
        const SnapSceneWindow &w = windows[i];
        if (w.maximized) {
            break; // covers everything behind it
        }
        if (!w.slot.active()) {
            continue;
        }
        const wlr_box box = snap_frame_box(usable_area, w.slot);
        bool overlaps = false;
        for (const ActiveSnapped &other : active) {
            if (boxes_overlap(box, other.box)) {
                overlaps = true;
                break;
            }
        }
        if (!overlaps) {
            active.push_back({i, w.slot, box});
        }
    }
    return active;
}

bool overlaps_any(const std::vector<ActiveSnapped> &active, const wlr_box &box) {
    for (const ActiveSnapped &a : active) {
        if (boxes_overlap(box, a.box)) {
            return true;
        }
    }
    return false;
}

// True if a higher-z non-snapped window hides (lx, ly) in front of `max_index`.
bool occluded_at(const std::vector<SnapSceneWindow> &windows, size_t max_index, double lx, double ly) {
    for (size_t i = 0; i < max_index && i < windows.size(); ++i) {
        if (!windows[i].slot.active() && box_contains(windows[i].frame, lx, ly)) {
            return true;
        }
    }
    return false;
}

struct BandGroup {
    int p0 = 0; // start along primary axis (x for columns, y for rows)
    int p1 = 0; // end along primary axis
    uint8_t idx = 0;
    uint8_t span = 0;
    uint8_t count = 0;
    std::vector<ActiveSnapped> members;

    bool covers_y(double ly) const {
        for (const ActiveSnapped &m : members) {
            if (ly >= m.box.y && ly < m.box.y + m.box.height) {
                return true;
            }
        }
        return false;
    }

    bool covers_x(double lx) const {
        for (const ActiveSnapped &m : members) {
            if (lx >= m.box.x && lx < m.box.x + m.box.width) {
                return true;
            }
        }
        return false;
    }

    size_t max_window_index() const {
        size_t out = 0;
        for (const ActiveSnapped &m : members) {
            out = std::max(out, m.window_index);
        }
        return out;
    }
};

// Groups `subset` by exact x-span into sorted, non-overlapping vertical column groups.
bool build_column_groups(const std::vector<ActiveSnapped> &subset, std::vector<BandGroup> &groups) {
    groups.clear();
    for (const ActiveSnapped &a : subset) {
        const int x0 = a.box.x;
        const int x1 = a.box.x + a.box.width;
        BandGroup *found = nullptr;
        for (BandGroup &g : groups) {
            if (g.p0 == x0 && g.p1 == x1) {
                found = &g;
                break;
            }
        }
        if (found != nullptr) {
            found->members.push_back(a);
        } else {
            groups.push_back({x0, x1, a.slot.col, a.slot.col_span, a.slot.cols, {a}});
        }
    }
    std::sort(groups.begin(), groups.end(), [](const BandGroup &a, const BandGroup &b) {
        return a.p0 < b.p0;
    });
    for (size_t i = 1; i < groups.size(); ++i) {
        if (groups[i - 1].p1 > groups[i].p0) {
            return false;
        }
    }
    return !groups.empty();
}

// Groups `subset` by exact y-span into sorted, non-overlapping horizontal row groups.
bool build_row_groups(const std::vector<ActiveSnapped> &subset, std::vector<BandGroup> &groups) {
    groups.clear();
    for (const ActiveSnapped &a : subset) {
        const int y0 = a.box.y;
        const int y1 = a.box.y + a.box.height;
        BandGroup *found = nullptr;
        for (BandGroup &g : groups) {
            if (g.p0 == y0 && g.p1 == y1) {
                found = &g;
                break;
            }
        }
        if (found != nullptr) {
            found->members.push_back(a);
        } else {
            groups.push_back({y0, y1, a.slot.row, a.slot.row_span, a.slot.rows, {a}});
        }
    }
    std::sort(groups.begin(), groups.end(), [](const BandGroup &a, const BandGroup &b) {
        return a.p0 < b.p0;
    });
    for (size_t i = 1; i < groups.size(); ++i) {
        if (groups[i - 1].p1 > groups[i].p0) {
            return false;
        }
    }
    return !groups.empty();
}

// Nearest 12th-grid lines for [u0, u1) in kSnapUnits; only screen edges map to 0 and 12.
void nearest_grid_span(int u0, int u1, int &g0, int &g1) {
    constexpr int kStep = kSnapUnits / kGridLcm;
    g0 = u0 == 0 ? 0 : std::clamp((u0 + kStep / 2) / kStep, 1, kGridLcm - 1);
    g1 = u1 == kSnapUnits ? kGridLcm : std::clamp((u1 + kStep / 2) / kStep, 1, kGridLcm - 1);
    if (g1 <= g0) {
        if (g0 + 1 < kGridLcm) {
            g1 = g0 + 1;
        } else {
            g0 = g1 - 1;
        }
    }
}

SnapSlot make_grid_slot(int u0, int u1, int v0, int v1) {
    if (u0 >= u1 || v0 >= v1 || u0 < 0 || u1 > kSnapUnits || v0 < 0 || v1 > kSnapUnits) {
        return {};
    }
    int c0 = 0, c1 = 0, r0 = 0, r1 = 0;
    nearest_grid_span(u0, u1, c0, c1);
    nearest_grid_span(v0, v1, r0, r1);
    const int gx = std::gcd(c0, std::gcd(c1 - c0, kGridLcm));
    const int gy = std::gcd(r0, std::gcd(r1 - r0, kGridLcm));
    SnapSlot slot = with_row(with_col({}, c0 / gx, (c1 - c0) / gx, kGridLcm / gx),
        r0 / gy, (r1 - r0) / gy, kGridLcm / gy);
    slot = snap_slot_with_edge(slot, WLR_EDGE_LEFT, u0);
    slot = snap_slot_with_edge(slot, WLR_EDGE_RIGHT, u1);
    slot = snap_slot_with_edge(slot, WLR_EDGE_TOP, v0);
    return snap_slot_with_edge(slot, WLR_EDGE_BOTTOM, v1);
}

bool has_full_width(const std::vector<ActiveSnapped> &active) {
    return std::any_of(active.begin(), active.end(),
        [](const ActiveSnapped &a) { return a.slot.col_span >= a.slot.cols; });
}

SnapSlot glue_slot(const wlr_box &area, const std::vector<ActiveSnapped> &active, SnapSlot slot) {
    if (!slot.active()) {
        return slot;
    }
    const bool rows_primary = has_full_width(active);
    SnapSlot out = slot;
    // `line`: the slot's grid line for this edge; `custom`: already positioned.
    auto glue = [&](uint32_t edge, int line, bool custom) {
        if (custom || line == 0 || line == kSnapUnits) {
            return;
        }
        const bool x_axis = edge == WLR_EDGE_LEFT || edge == WLR_EDGE_RIGHT;
        const bool low_edge = edge == WLR_EDGE_LEFT || edge == WLR_EDGE_TOP;
        const SlotEdges self = slot_edges(out);
        int aligned = -1;
        for (const ActiveSnapped &a : active) {
            const SlotEdges grid = grid_edges(a.slot), cur = slot_edges(a.slot);
            const int grid_lo = x_axis ? grid.x0 : grid.y0, grid_hi = x_axis ? grid.x1 : grid.y1;
            const int cur_lo = x_axis ? cur.x0 : cur.y0, cur_hi = x_axis ? cur.x1 : cur.y1;
            const bool beside = x_axis ? cur.y0 < self.y1 && cur.y1 > self.y0 : cur.x0 < self.x1 && cur.x1 > self.x0;
            if (beside && (low_edge ? grid_hi : grid_lo) == line) {
                out = snap_slot_with_edge(out, edge, low_edge ? cur_hi : cur_lo);
                return;
            }
            if (x_axis != rows_primary) { // the whole column/row band shares this line
                aligned = grid_lo == line ? cur_lo : grid_hi == line ? cur_hi : aligned;
            }
        }
        if (aligned >= 0) {
            out = snap_slot_with_edge(out, edge, aligned);
        }
    };
    const SlotEdges grid = grid_edges(slot);
    glue(WLR_EDGE_LEFT, grid.x0, slot.left != 0);
    glue(WLR_EDGE_RIGHT, grid.x1, slot.right != 0);
    glue(WLR_EDGE_TOP, grid.y0, slot.top != 0);
    glue(WLR_EDGE_BOTTOM, grid.y1, slot.bottom != 0);
    if (out == slot) {
        return slot;
    }
    const wlr_box box = snap_frame_box(area, out);
    return box.width >= kMinSnapResizeWidth && box.height >= kMinSnapResizeHeight ? out : slot;
}

// Clips `def` around empty `(probe_x, probe_y)` against `active` so a drag to an
// outer edge fills the available empty grid region instead of overlapping snapped windows.
SnapSlot clip_empty_outer_slot(const wlr_box &usable_area, const std::vector<ActiveSnapped> &active,
        OuterEdge edge, SnapSlot def, double probe_x, double probe_y) {
    auto [u0, u1, v0, v1] = slot_edges(def);
    const bool horiz_edge = edge == OuterEdge::Top || edge == OuterEdge::Bottom ||
        edge == OuterEdge::TopLeft || edge == OuterEdge::TopRight ||
        edge == OuterEdge::BottomLeft || edge == OuterEdge::BottomRight;
    const bool is_top = edge == OuterEdge::Top || edge == OuterEdge::TopLeft || edge == OuterEdge::TopRight;
    const bool is_left = edge == OuterEdge::Left;

    if (horiz_edge) {
        // Shrink vertically at probe_x first, then horizontally within that row band.
        for (const ActiveSnapped &a : active) {
            const auto [au0, au1, av0, av1] = slot_edges(a.slot);
            if (probe_x >= a.box.x && probe_x < a.box.x + a.box.width) {
                if (is_top && a.box.y > probe_y) {
                    v1 = std::min(v1, av0);
                } else if (!is_top && a.box.y + a.box.height <= probe_y) {
                    v0 = std::max(v0, av1);
                }
            }
        }
        for (const ActiveSnapped &a : active) {
            const auto [au0, au1, av0, av1] = slot_edges(a.slot);
            if (av1 <= v0 || av0 >= v1) {
                continue;
            }
            if (a.box.x + a.box.width <= probe_x) {
                u0 = std::max(u0, au1);
            } else if (a.box.x > probe_x) {
                u1 = std::min(u1, au0);
            }
        }
    } else {
        // Left/Right edge: shrink horizontally at probe_y first, then vertically.
        for (const ActiveSnapped &a : active) {
            const auto [au0, au1, av0, av1] = slot_edges(a.slot);
            if (probe_y >= a.box.y && probe_y < a.box.y + a.box.height) {
                if (is_left && a.box.x > probe_x) {
                    u1 = std::min(u1, au0);
                } else if (!is_left && a.box.x + a.box.width <= probe_x) {
                    u0 = std::max(u0, au1);
                }
            }
        }
        for (const ActiveSnapped &a : active) {
            const auto [au0, au1, av0, av1] = slot_edges(a.slot);
            if (au1 <= u0 || au0 >= u1) {
                continue;
            }
            if (a.box.y + a.box.height <= probe_y) {
                v0 = std::max(v0, av1);
            } else if (a.box.y > probe_y) {
                v1 = std::min(v1, av0);
            }
        }
    }

    const SnapSlot clipped = make_grid_slot(u0, u1, v0, v1);
    if (clipped.active() && !overlaps_any(active, snap_frame_box(usable_area, clipped))) {
        return clipped;
    }
    return def;
}

// Builds a reflow inserting a new row at position `insert_pos` (0..groups.size())
// within `row_groups`, returning an inactive hit if capped.
SnapHit make_row_insert_hit(const wlr_box &usable_area, const std::vector<BandGroup> &row_groups,
        SnapSlot col_template, size_t insert_pos) {
    const int new_rows = static_cast<int>(row_groups.size()) + 1;
    if (new_rows > kMaxSnapRows || usable_area.height / new_rows < kMinSnapRowHeight) {
        return {};
    }
    SnapHit hit = {};
    hit.target = {with_row(col_template, static_cast<int>(insert_pos), 1, new_rows), false};
    for (size_t g = 0; g < row_groups.size(); ++g) {
        const int dst_row = static_cast<int>(g < insert_pos ? g : g + 1);
        for (const ActiveSnapped &m : row_groups[g].members) {
            const SnapSlot next = with_row(m.slot, dst_row, 1, new_rows);
            if (next != m.slot) {
                hit.reflow.push_back({m.window_index, next});
            }
        }
    }
    return hit;
}

// Builds a reflow inserting a new column at position `insert_pos` (0..groups.size())
// within `col_groups`, returning an inactive hit if capped.
SnapHit make_col_insert_hit(const wlr_box &usable_area, const std::vector<BandGroup> &col_groups,
        SnapSlot row_template, size_t insert_pos) {
    const int new_cols = static_cast<int>(col_groups.size()) + 1;
    if (new_cols > kMaxSnapColumns || usable_area.width / new_cols < kMinSnapColumnWidth) {
        return {};
    }
    SnapHit hit = {};
    hit.target = {with_col(row_template, static_cast<int>(insert_pos), 1, new_cols), false};
    for (size_t g = 0; g < col_groups.size(); ++g) {
        const int dst_col = static_cast<int>(g < insert_pos ? g : g + 1);
        for (const ActiveSnapped &m : col_groups[g].members) {
            const SnapSlot next = with_col(m.slot, dst_col, 1, new_cols);
            if (next != m.slot) {
                hit.reflow.push_back({m.window_index, next});
            }
        }
    }
    return hit;
}

bool collect_same_x_bucket(const std::vector<ActiveSnapped> &active, double lx,
        std::vector<ActiveSnapped> &bucket) {
    bucket.clear();
    for (const ActiveSnapped &a : active) {
        if (lx >= a.box.x && lx < a.box.x + a.box.width) {
            bucket.push_back(a);
        }
    }
    if (bucket.empty()) {
        return false;
    }
    const int bx0 = bucket.front().box.x;
    const int bw = bucket.front().box.width;
    for (const ActiveSnapped &a : bucket) {
        if (a.box.x != bx0 || a.box.width != bw) {
            return false;
        }
    }
    return true;
}

bool collect_same_y_bucket(const std::vector<ActiveSnapped> &active, double ly,
        std::vector<ActiveSnapped> &bucket) {
    bucket.clear();
    for (const ActiveSnapped &a : active) {
        if (ly >= a.box.y && ly < a.box.y + a.box.height) {
            bucket.push_back(a);
        }
    }
    if (bucket.empty()) {
        return false;
    }
    const int by0 = bucket.front().box.y;
    const int bh = bucket.front().box.height;
    for (const ActiveSnapped &a : bucket) {
        if (a.box.y != by0 || a.box.height != bh) {
            return false;
        }
    }
    return true;
}

} // namespace

SnapSlot snap_slot_for_zone(SnapZone zone) {
    switch (zone) {
    case SnapZone::Left: return {0, 1, 2, 0, 1, 1};
    case SnapZone::Right: return {1, 1, 2, 0, 1, 1};
    case SnapZone::TopHalf: return {0, 1, 1, 0, 1, 2};
    case SnapZone::BottomHalf: return {0, 1, 1, 1, 1, 2};
    case SnapZone::TopLeft: return {0, 1, 2, 0, 1, 2};
    case SnapZone::TopRight: return {1, 1, 2, 0, 1, 2};
    case SnapZone::BottomLeft: return {0, 1, 2, 1, 1, 2};
    case SnapZone::BottomRight: return {1, 1, 2, 1, 1, 2};
    case SnapZone::LeftThird: return {0, 1, 3, 0, 1, 1};
    case SnapZone::CenterThird: return {1, 1, 3, 0, 1, 1};
    case SnapZone::RightThird: return {2, 1, 3, 0, 1, 1};
    case SnapZone::LeftTwoThirds: return {0, 2, 3, 0, 1, 1};
    case SnapZone::RightTwoThirds: return {1, 2, 3, 0, 1, 1};
    case SnapZone::None:
    case SnapZone::Top:
    default: return {};
    }
}

wlr_box snap_frame_box(const wlr_box &area, SnapSlot slot) {
    if (!slot.active() || wlr_box_empty(&area)) {
        return area;
    }
    const SlotEdges e = slot_edges(slot);
    auto px = [](int extent, int units) {
        return static_cast<int>(static_cast<int64_t>(extent) * units / kSnapUnits);
    };
    const int x0 = area.x + px(area.width, e.x0);
    const int x1 = area.x + px(area.width, e.x1);
    const int y0 = area.y + px(area.height, e.y0);
    const int y1 = area.y + px(area.height, e.y1);
    return {x0, y0, x1 - x0, y1 - y0};
}

bool snap_same_cell(SnapSlot a, SnapSlot b) {
    a.left = a.right = a.top = a.bottom = 0;
    b.left = b.right = b.top = b.bottom = 0;
    return a == b;
}

SnapSlot snap_slot_with_edge(SnapSlot slot, uint32_t edge, int units) {
    const SlotEdges grid = grid_edges(slot);
    auto custom = [units](int line) { return static_cast<uint16_t>(units == line ? 0 : units); };
    switch (edge) {
    case WLR_EDGE_LEFT: slot.left = custom(grid.x0); break;
    case WLR_EDGE_RIGHT: slot.right = custom(grid.x1); break;
    case WLR_EDGE_TOP: slot.top = custom(grid.y0); break;
    case WLR_EDGE_BOTTOM: slot.bottom = custom(grid.y1); break;
    default: break;
    }
    return slot;
}

int snap_units_from_px(int offset, int extent) {
    if (extent <= 0) {
        return 0;
    }
    // Rounds up: snap_frame_box() rounds down.
    return static_cast<int>((static_cast<int64_t>(std::clamp(offset, 0, extent)) * kSnapUnits + extent - 1) / extent);
}

SnapSlot snap_glue_slot(const wlr_box &usable_area, const std::vector<SnapSceneWindow> &windows, SnapSlot slot) {
    return wlr_box_empty(&usable_area) ? slot
        : glue_slot(usable_area, collect_active_snapped(usable_area, windows), slot);
}

SnapLine snap_shared_line(const wlr_box &usable_area, const std::vector<SnapSceneWindow> &windows,
        size_t index, uint32_t edge) {
    if (index >= windows.size() || !windows[index].slot.active() || wlr_box_empty(&usable_area) ||
            (snap_tiled_edges(windows[index].slot) & edge) != 0) { // on the screen edge
        return {};
    }
    const std::vector<ActiveSnapped> active = collect_active_snapped(usable_area, windows);
    const bool x_axis = edge == WLR_EDGE_LEFT || edge == WLR_EDGE_RIGHT;
    const uint32_t low_edge = x_axis ? WLR_EDGE_LEFT : WLR_EDGE_TOP;
    const uint32_t high_edge = x_axis ? WLR_EDGE_RIGHT : WLR_EDGE_BOTTOM;
    auto low = [x_axis](const ActiveSnapped &a) { return x_axis ? a.box.x : a.box.y; };
    auto high = [x_axis](const ActiveSnapped &a) {
        return x_axis ? a.box.x + a.box.width : a.box.y + a.box.height;
    };
    auto beside = [x_axis](const ActiveSnapped &a, const ActiveSnapped &b) {
        return x_axis ? a.box.y < b.box.y + b.box.height && b.box.y < a.box.y + a.box.height
                      : a.box.x < b.box.x + b.box.width && b.box.x < a.box.x + a.box.width;
    };

    std::vector<uint32_t> linked(active.size(), 0);
    SnapLine line = {};
    bool found = false;
    for (size_t i = 0; i < active.size(); ++i) {
        if (active[i].window_index == index) {
            linked[i] = edge;
            line.pos = edge == low_edge ? low(active[i]) : high(active[i]);
            found = true;
        }
    }
    if (!found) {
        return {};
    }
    const bool whole_line = x_axis != has_full_width(active);
    for (bool grew = true; grew;) {
        grew = false;
        for (size_t i = 0; i < active.size(); ++i) {
            const uint32_t on_line = low(active[i]) == line.pos ? low_edge
                : high(active[i]) == line.pos ? high_edge : 0u;
            if (linked[i] != 0 || on_line == 0) {
                continue;
            }
            bool link = whole_line;
            for (size_t j = 0; j < active.size() && !link; ++j) {
                link = linked[j] != 0 && linked[j] != on_line && beside(active[i], active[j]);
            }
            if (link) {
                linked[i] = on_line;
                grew = true;
            }
        }
    }

    const int start = x_axis ? usable_area.x : usable_area.y;
    const int extent = x_axis ? usable_area.width : usable_area.height;
    const int min_size = x_axis ? kMinSnapResizeWidth : kMinSnapResizeHeight;
    auto units = [&](int pos) { return snap_units_from_px(pos - start, extent); };
    line.lo = units(start + min_size);
    line.hi = units(start + extent - min_size);
    int cur = 0;
    for (size_t i = 0; i < active.size(); ++i) {
        if (linked[i] == 0) {
            continue;
        }
        const ActiveSnapped &a = active[i];
        const SnapSceneWindow &w = windows[a.window_index];
        const SlotEdges own = slot_edges(a.slot);
        const int own_min = std::max(min_size, x_axis ? w.min_width : w.min_height);
        const bool grows_up = linked[i] == high_edge;
        if (grows_up) {
            line.lo = std::max(line.lo, units(low(a) + own_min));
        } else {
            line.hi = std::min(line.hi, units(high(a) - own_min));
        }
        if (a.window_index == index) {
            cur = x_axis ? (grows_up ? own.x1 : own.x0) : (grows_up ? own.y1 : own.y0);
        }
        // Growing into a gap stops at the next window, on exactly its edge.
        for (size_t j = 0; j < active.size(); ++j) {
            if (linked[j] != 0 || !beside(a, active[j])) {
                continue;
            }
            const SlotEdges other = slot_edges(active[j].slot);
            if (grows_up && low(active[j]) >= line.pos) {
                line.hi = std::min(line.hi, x_axis ? other.x0 : other.y0);
            } else if (!grows_up && high(active[j]) <= line.pos) {
                line.lo = std::max(line.lo, x_axis ? other.x1 : other.y1);
            }
        }
        line.links.push_back({a.window_index, linked[i]});
    }
    // Windows already below their minimum must not jump.
    line.lo = std::min(line.lo, cur);
    line.hi = std::max(line.hi, cur);
    return line;
}

uint32_t snap_tiled_edges(SnapSlot slot) {
    if (!slot.active()) {
        return 0;
    }
    uint32_t edges = 0;
    if (slot.col == 0) edges |= WLR_EDGE_LEFT;
    if (slot.col + slot.col_span == slot.cols) edges |= WLR_EDGE_RIGHT;
    if (slot.row == 0) edges |= WLR_EDGE_TOP;
    if (slot.row + slot.row_span == slot.rows) edges |= WLR_EDGE_BOTTOM;
    return edges;
}

std::vector<SnapReflow> snap_companion_reflow(const wlr_box &usable_area,
        const std::vector<SnapSceneWindow> &windows, SnapSlot slot) {
    if (!slot.active() || wlr_box_empty(&usable_area)) {
        return {};
    }
    const std::vector<ActiveSnapped> active = collect_active_snapped(usable_area, windows);
    for (const ActiveSnapped &a : active) {
        // Quarter splitting a full-height column of the same horizontal span.
        if (slot.rows == 2 && slot.row_span == 1 &&
                a.slot.col == slot.col && a.slot.col_span == slot.col_span && a.slot.cols == slot.cols &&
                a.slot.row == 0 && a.slot.row_span == a.slot.rows) {
            return {{a.window_index, with_row(a.slot, 1 - slot.row, 1, 2)}};
        }
        // Quarter splitting a full-width row of the same vertical span.
        if (slot.cols == 2 && slot.col_span == 1 &&
                a.slot.row == slot.row && a.slot.row_span == slot.row_span && a.slot.rows == slot.rows &&
                a.slot.col == 0 && a.slot.col_span == a.slot.cols) {
            return {{a.window_index, with_col(a.slot, 1 - slot.col, 1, 2)}};
        }
    }
    return {};
}

SnapHit snap_hit_at_point(const wlr_box &output_box, const wlr_box &usable_area,
        const std::vector<SnapSceneWindow> &windows, double lx, double ly) {
    const std::vector<ActiveSnapped> active =
        wlr_box_empty(&usable_area) ? std::vector<ActiveSnapped>{} : collect_active_snapped(usable_area, windows);

    const bool has_full_width_row = has_full_width(active);

    if (const OuterEdge edge = outer_edge_at(output_box, lx, ly); edge != OuterEdge::None) {
        const SnapTarget def = default_outer_target(edge, !active.empty());
        if (active.empty() || def.maximize) {
            return {def, {}};
        }

        const bool is_corner = edge == OuterEdge::TopLeft || edge == OuterEdge::TopRight ||
            edge == OuterEdge::BottomLeft || edge == OuterEdge::BottomRight;
        const bool is_top = edge == OuterEdge::Top || edge == OuterEdge::TopLeft || edge == OuterEdge::TopRight;
        const bool is_bottom = edge == OuterEdge::Bottom || edge == OuterEdge::BottomLeft || edge == OuterEdge::BottomRight;
        const bool is_left = edge == OuterEdge::Left || edge == OuterEdge::TopLeft || edge == OuterEdge::BottomLeft;
        const bool is_right = edge == OuterEdge::Right || edge == OuterEdge::TopRight || edge == OuterEdge::BottomRight;

        const double probe_x = is_left ? usable_area.x
            : is_right ? usable_area.x + usable_area.width - 1
                       : std::clamp(lx, static_cast<double>(usable_area.x),
                             static_cast<double>(usable_area.x + usable_area.width - 1));
        const double probe_y = is_top ? usable_area.y
            : is_bottom ? usable_area.y + usable_area.height - 1
                        : std::clamp(ly, static_cast<double>(usable_area.y),
                              static_cast<double>(usable_area.y + usable_area.height - 1));

        // Check whether a visible snapped window already occupies this edge spot.
        const ActiveSnapped *hit_win = nullptr;
        for (const ActiveSnapped &a : active) {
            if (box_contains(a.box, probe_x, probe_y)) {
                hit_win = &a;
                break;
            }
        }

        if (hit_win == nullptr) {
            // Empty space at this outer edge: use full default when it fits, else
            // snap to the open grid area around (probe_x, probe_y).
            const SnapSlot glued = glue_slot(usable_area, active, def.slot);
            if (!overlaps_any(active, snap_frame_box(usable_area, glued))) {
                return {{glued, false}, {}};
            }
            const SnapSlot open = clip_empty_outer_slot(usable_area, active, edge, def.slot, probe_x, probe_y);
            return {{open, false}, {}};
        }

        if (occluded_at(windows, hit_win->window_index, lx, ly)) {
            return {def, {}};
        }

        if (is_top || is_bottom) {
            // Corner over a full-width row splits that row horizontally.
            if (is_corner && hit_win->slot.col == 0 && hit_win->slot.col_span == hit_win->slot.cols &&
                    hit_win->slot.row_span < hit_win->slot.rows) {
                const int target_col = is_left ? 0 : 1;
                const SnapSlot target = with_col(hit_win->slot, target_col, 1, 2);
                const SnapSlot companion = with_col(hit_win->slot, 1 - target_col, 1, 2);
                return {{target, false}, {{hit_win->window_index, companion}}};
            }

            // Otherwise split/insert a row at the top or bottom of this column
            // (or across global row bands when hitting a full-width row).
            std::vector<BandGroup> row_groups;
            SnapSlot col_template = hit_win->slot;
            bool ok = false;
            if (hit_win->slot.col_span >= hit_win->slot.cols) {
                ok = build_row_groups(active, row_groups);
                col_template = {0, 1, 1, 0, 0, 0};
            } else {
                std::vector<ActiveSnapped> bucket;
                ok = collect_same_x_bucket(active, probe_x, bucket) && build_row_groups(bucket, row_groups);
            }
            if (ok) {
                const size_t insert_pos = is_top ? 0 : row_groups.size();
                if (SnapHit ins = make_row_insert_hit(usable_area, row_groups, col_template, insert_pos);
                        ins.target.active()) {
                    return ins;
                }
            }
            // Already at max rows: replace the cell at this edge instead of overlapping neighbors.
            return {{hit_win->slot, false}, {}};
        }

        // Left or Right non-corner outer edge over an occupied window: insert a
        // column at the edge (or replace its cell when capped).
        std::vector<BandGroup> col_groups;
        SnapSlot row_template = {0, 1, 1, 0, 1, 1};
        bool ok = false;
        if (has_full_width_row) {
            std::vector<ActiveSnapped> bucket;
            ok = collect_same_y_bucket(active, probe_y, bucket) && build_column_groups(bucket, col_groups);
            if (ok) {
                row_template = bucket.front().slot;
            }
        } else {
            ok = build_column_groups(active, col_groups);
        }
        if (ok) {
            const size_t insert_pos = is_left ? 0 : col_groups.size();
            if (SnapHit ins = make_col_insert_hit(usable_area, col_groups, row_template, insert_pos);
                    ins.target.active()) {
                return ins;
            }
        }
        return {{hit_win->slot, false}, {}};
    }

    if (active.empty() || !box_contains(usable_area, lx, ly)) {
        return {};
    }

    double best_dist = std::numeric_limits<double>::max();
    SnapHit best = {};

    auto consider = [&](double dist, SnapHit candidate) {
        if (dist < best_dist) {
            best_dist = dist;
            best = std::move(candidate);
        }
    };

    const int area_left = usable_area.x;
    const int area_right = usable_area.x + usable_area.width;
    const int area_top = usable_area.y;
    const int area_bottom = usable_area.y + usable_area.height;

    auto check_horizontal_seams = [&](const std::vector<BandGroup> &row_groups, SnapSlot col_template) {
        for (size_t i = 0; i < row_groups.size(); ++i) {
            const BandGroup &g = row_groups[i];
            const int prev_bottom = i == 0 ? area_top : row_groups[i - 1].p1;
            const int next_top = i + 1 == row_groups.size() ? area_bottom : row_groups[i + 1].p0;

            if (g.p0 > prev_bottom && g.covers_x(lx)) {
                const double dy = std::abs(ly - g.p0);
                if (dy <= kSeam && !occluded_at(windows, g.max_window_index(), lx, ly)) {
                    bool filled = false;
                    if (g.idx > 0) {
                        const SnapSlot fill = glue_slot(usable_area, active,
                            with_row(col_template, g.idx - 1, 1, g.count));
                        const wlr_box fb = snap_frame_box(usable_area, fill);
                        if (fb.y >= prev_bottom && fb.y + fb.height <= g.p0 && !overlaps_any(active, fb)) {
                            consider(dy, {{fill, false}, {}});
                            filled = true;
                        }
                    }
                    if (!filled && i > 0) {
                        const size_t occ = std::max(row_groups[i - 1].max_window_index(), g.max_window_index());
                        if (!occluded_at(windows, occ, lx, ly)) {
                            if (SnapHit hit = make_row_insert_hit(usable_area, row_groups, col_template, i);
                                    hit.target.active()) {
                                consider(dy, std::move(hit));
                            }
                        }
                    }
                }
            }

            if (g.p1 < area_bottom) {
                const bool shared = i + 1 < row_groups.size() && g.p1 == next_top;
                const bool x_ok = g.covers_x(lx) || (shared && row_groups[i + 1].covers_x(lx));
                const double dy = std::abs(ly - g.p1);
                if (x_ok && dy <= kSeam) {
                    if (g.p1 < next_top) {
                        bool filled = false;
                        if (!occluded_at(windows, g.max_window_index(), lx, ly) && g.idx + g.span < g.count) {
                            const SnapSlot fill = glue_slot(usable_area, active,
                                with_row(col_template, g.idx + g.span, 1, g.count));
                            const wlr_box fb = snap_frame_box(usable_area, fill);
                            if (fb.y >= g.p1 && fb.y + fb.height <= next_top && !overlaps_any(active, fb)) {
                                consider(dy, {{fill, false}, {}});
                                filled = true;
                            }
                        }
                        if (!filled && i + 1 < row_groups.size()) {
                            const size_t occ = std::max(g.max_window_index(), row_groups[i + 1].max_window_index());
                            if (!occluded_at(windows, occ, lx, ly)) {
                                if (SnapHit hit = make_row_insert_hit(usable_area, row_groups, col_template, i + 1);
                                        hit.target.active()) {
                                    consider(dy, std::move(hit));
                                }
                            }
                        }
                    } else if (shared) {
                        const size_t occ = std::max(g.max_window_index(), row_groups[i + 1].max_window_index());
                        if (!occluded_at(windows, occ, lx, ly)) {
                            if (SnapHit hit = make_row_insert_hit(usable_area, row_groups, col_template, i + 1);
                                    hit.target.active()) {
                                consider(dy, std::move(hit));
                            }
                        }
                    }
                }
            }
        }
    };

    auto check_vertical_seams = [&](const std::vector<BandGroup> &col_groups, const SnapSlot *row_override) {
        SnapSlot row_template = {0, 1, 1, 0, 1, 1};
        if (row_override != nullptr) {
            row_template = *row_override;
        } else {
            row_slice_for_y(usable_area, ly, row_template.row, row_template.row_span, row_template.rows);
        }

        for (size_t i = 0; i < col_groups.size(); ++i) {
            const BandGroup &g = col_groups[i];
            const int prev_right = i == 0 ? area_left : col_groups[i - 1].p1;
            const int next_left = i + 1 == col_groups.size() ? area_right : col_groups[i + 1].p0;

            if (g.p0 > prev_right && g.covers_y(ly)) {
                const double dx = std::abs(lx - g.p0);
                if (dx <= kSeam && !occluded_at(windows, g.max_window_index(), lx, ly)) {
                    bool filled = false;
                    if (g.idx > 0) {
                        const SnapSlot fill = glue_slot(usable_area, active,
                            with_col(row_template, g.idx - 1, 1, g.count));
                        const wlr_box fb = snap_frame_box(usable_area, fill);
                        if (fb.x >= prev_right && fb.x + fb.width <= g.p0 && !overlaps_any(active, fb)) {
                            consider(dx, {{fill, false}, {}});
                            filled = true;
                        }
                    }
                    if (!filled && i > 0) {
                        const size_t occ = std::max(col_groups[i - 1].max_window_index(), g.max_window_index());
                        if (!occluded_at(windows, occ, lx, ly)) {
                            if (SnapHit hit = make_col_insert_hit(
                                    usable_area, col_groups, row_template, i);
                                    hit.target.active()) {
                                consider(dx, std::move(hit));
                            }
                        }
                    }
                }
            }

            if (g.p1 < area_right) {
                const bool shared = i + 1 < col_groups.size() && g.p1 == next_left;
                const bool y_ok = g.covers_y(ly) || (shared && col_groups[i + 1].covers_y(ly));
                const double dx = std::abs(lx - g.p1);
                if (y_ok && dx <= kSeam) {
                    if (g.p1 < next_left) {
                        bool filled = false;
                        if (!occluded_at(windows, g.max_window_index(), lx, ly) && g.idx + g.span < g.count) {
                            const SnapSlot fill = glue_slot(usable_area, active,
                                with_col(row_template, g.idx + g.span, 1, g.count));
                            const wlr_box fb = snap_frame_box(usable_area, fill);
                            if (fb.x >= g.p1 && fb.x + fb.width <= next_left && !overlaps_any(active, fb)) {
                                consider(dx, {{fill, false}, {}});
                                filled = true;
                            }
                        }
                        if (!filled && i + 1 < col_groups.size()) {
                            const size_t occ = std::max(g.max_window_index(), col_groups[i + 1].max_window_index());
                            if (!occluded_at(windows, occ, lx, ly)) {
                                if (SnapHit hit = make_col_insert_hit(
                                        usable_area, col_groups, row_template, i + 1);
                                        hit.target.active()) {
                                    consider(dx, std::move(hit));
                                }
                            }
                        }
                    } else if (shared) {
                        const size_t occ = std::max(g.max_window_index(), col_groups[i + 1].max_window_index());
                        if (!occluded_at(windows, occ, lx, ly)) {
                            if (SnapHit hit = make_col_insert_hit(
                                    usable_area, col_groups, row_template, i + 1);
                                    hit.target.active()) {
                                consider(dx, std::move(hit));
                            }
                        }
                    }
                }
            }
        }
    };

    // 1. Horizontal seams.
    if (has_full_width_row) {
        std::vector<BandGroup> row_bands;
        if (build_row_groups(active, row_bands)) {
            check_horizontal_seams(row_bands, {0, 1, 1, 0, 0, 0});
        }
    } else {
        std::vector<ActiveSnapped> col_bucket;
        std::vector<BandGroup> col_rows;
        if (collect_same_x_bucket(active, lx, col_bucket) && build_row_groups(col_bucket, col_rows)) {
            check_horizontal_seams(col_rows, col_bucket.front().slot);
        }
    }

    // 2. Vertical seams.
    if (!has_full_width_row) {
        std::vector<BandGroup> col_groups;
        if (build_column_groups(active, col_groups)) {
            check_vertical_seams(col_groups, nullptr);
        }
    } else {
        std::vector<ActiveSnapped> row_bucket;
        std::vector<BandGroup> row_cols;
        if (collect_same_y_bucket(active, ly, row_bucket) &&
                row_bucket.front().slot.col_span < row_bucket.front().slot.cols &&
                build_column_groups(row_bucket, row_cols)) {
            check_vertical_seams(row_cols, &row_bucket.front().slot);
        }
    }

    return best;
}
