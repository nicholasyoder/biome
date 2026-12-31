// SPDX-License-Identifier: LGPL-3.0-or-later

#include "desktop/snap_layout.h"

extern "C" {
#include <wlr/util/edges.h>
}

#include <cstdio>
#include <vector>

namespace {

int failures = 0;

void expect(bool condition, const char *what) {
    if (!condition) {
        std::fprintf(stderr, "FAIL: %s\n", what);
        ++failures;
    }
}

bool box_eq(const wlr_box &a, const wlr_box &b) {
    return a.x == b.x && a.y == b.y && a.width == b.width && a.height == b.height;
}

SnapSceneWindow snapped_win(const wlr_box &area, SnapSlot slot) {
    return {false, slot, snap_frame_box(area, slot)};
}

void test_frame_boxes_and_tiled_edges() {
    const wlr_box area = {10, 32, 1366, 737};

    for (uint8_t cols : {uint8_t{2}, uint8_t{3}, uint8_t{4}}) {
        int prev_right = area.x;
        for (uint8_t c = 0; c < cols; ++c) {
            const wlr_box b = snap_frame_box(area, {c, 1, cols, 0, 1, 1});
            expect(b.x == prev_right, "column starts at previous column's right edge");
            expect(b.y == area.y && b.height == area.height, "full column height");
            prev_right = b.x + b.width;
        }
        expect(prev_right == area.x + area.width, "columns cover full width");
    }

    for (uint8_t rows : {uint8_t{2}, uint8_t{3}, uint8_t{4}}) {
        int prev_bottom = area.y;
        for (uint8_t r = 0; r < rows; ++r) {
            const wlr_box b = snap_frame_box(area, {0, 1, 2, r, 1, rows});
            expect(b.y == prev_bottom, "row starts at previous row's bottom edge");
            prev_bottom = b.y + b.height;
        }
        expect(prev_bottom == area.y + area.height, "rows cover full height");
    }

    const wlr_box l23 = snap_frame_box(area, snap_slot_for_zone(SnapZone::LeftTwoThirds));
    const wlr_box r13 = snap_frame_box(area, snap_slot_for_zone(SnapZone::RightThird));
    expect(l23.x == area.x && l23.x + l23.width == r13.x && r13.x + r13.width == area.x + area.width,
        "left two-thirds + right third tile seamlessly");

    const wlr_box l13 = snap_frame_box(area, snap_slot_for_zone(SnapZone::LeftThird));
    const wlr_box r23 = snap_frame_box(area, snap_slot_for_zone(SnapZone::RightTwoThirds));
    expect(l13.x == area.x && l13.x + l13.width == r23.x && r23.x + r23.width == area.x + area.width,
        "left third + right two-thirds tile seamlessly");

    expect(snap_tiled_edges(snap_slot_for_zone(SnapZone::Left)) ==
        (WLR_EDGE_LEFT | WLR_EDGE_TOP | WLR_EDGE_BOTTOM), "left half edges");
    expect(snap_tiled_edges(snap_slot_for_zone(SnapZone::CenterThird)) ==
        (WLR_EDGE_TOP | WLR_EDGE_BOTTOM), "center third edges");
    expect(snap_tiled_edges(snap_slot_for_zone(SnapZone::RightTwoThirds)) ==
        (WLR_EDGE_RIGHT | WLR_EDGE_TOP | WLR_EDGE_BOTTOM), "right two-thirds edges");
    expect(snap_tiled_edges(snap_slot_for_zone(SnapZone::TopLeft)) ==
        (WLR_EDGE_LEFT | WLR_EDGE_TOP), "top-left edges");
    expect(snap_tiled_edges({0, 1, 2, 1, 1, 3}) == WLR_EDGE_LEFT, "middle row of left half edges");
    expect(snap_tiled_edges({1, 1, 3, 1, 1, 3}) == 0, "interior cell has no outer screen edges");
    expect(snap_tiled_edges({}) == 0, "unsnapped edges");
}

void test_empty_screen_outer_edges() {
    const wlr_box out = {0, 0, 1280, 720};
    const std::vector<SnapSceneWindow> none;

    expect(snap_hit_at_point(out, out, none, 640, 360).target == SnapTarget{}, "center has no zone");
    expect(snap_hit_at_point(out, out, none, 5, 360).target ==
        SnapTarget{snap_slot_for_zone(SnapZone::Left), false}, "left edge");
    expect(snap_hit_at_point(out, out, none, 1275, 360).target ==
        SnapTarget{snap_slot_for_zone(SnapZone::Right), false}, "right edge");
    expect(snap_hit_at_point(out, out, none, 640, 5).target == SnapTarget{{}, true}, "top edge maximizes when empty");
    expect(snap_hit_at_point(out, out, none, 640, 715).target ==
        SnapTarget{snap_slot_for_zone(SnapZone::BottomHalf), false}, "bottom edge");
    expect(snap_hit_at_point(out, out, none, 5, 50).target ==
        SnapTarget{snap_slot_for_zone(SnapZone::TopLeft), false}, "top-left corner");
    expect(snap_hit_at_point(out, out, none, 1275, 700).target ==
        SnapTarget{snap_slot_for_zone(SnapZone::BottomRight), false}, "bottom-right corner");
}

void test_outer_edges_with_snapped_windows() {
    const wlr_box out = {0, 0, 1280, 720};

    // Left half present:
    const std::vector<SnapSceneWindow> left_only = {
        snapped_win(out, snap_slot_for_zone(SnapZone::Left)),
    };
    // Top-left corner & top edge over Left split Left into TopLeft + BottomLeft (does NOT maximize).
    const SnapHit tl = snap_hit_at_point(out, out, left_only, 5, 50);
    expect(!tl.target.maximize && tl.target.slot == snap_slot_for_zone(SnapZone::TopLeft), "top-left corner target");
    expect(tl.reflow.size() == 1 && tl.reflow[0].slot == snap_slot_for_zone(SnapZone::BottomLeft),
        "Left reflows into BottomLeft");
    const SnapHit top_over_left = snap_hit_at_point(out, out, left_only, 320, 5);
    expect(!top_over_left.target.maximize && top_over_left.target.slot == snap_slot_for_zone(SnapZone::TopLeft) &&
        top_over_left.reflow.size() == 1 && top_over_left.reflow[0].slot == snap_slot_for_zone(SnapZone::BottomLeft),
        "top edge over Left splits Left vertically");

    // Top/bottom edges over empty right half clip to TopRight / BottomRight.
    const SnapHit top_right_open = snap_hit_at_point(out, out, left_only, 960, 5);
    expect(!top_right_open.target.maximize && top_right_open.target.slot == snap_slot_for_zone(SnapZone::TopRight) &&
        top_right_open.reflow.empty(), "top edge over empty right clips to TopRight");
    const SnapHit bot_right_open = snap_hit_at_point(out, out, left_only, 960, 715);
    expect(bot_right_open.target.slot == snap_slot_for_zone(SnapZone::BottomRight) && bot_right_open.reflow.empty(),
        "bottom edge over empty right clips to BottomRight");

    // Outer left edge over Left slides Left over to Right.
    const SnapHit outer_left = snap_hit_at_point(out, out, left_only, 5, 360);
    expect(outer_left.target.slot == snap_slot_for_zone(SnapZone::Left) &&
        outer_left.reflow.size() == 1 && outer_left.reflow[0].slot == snap_slot_for_zone(SnapZone::Right),
        "outer left edge over Left shifts Left to Right");

    // 3 columns: top/bottom edges over the MIDDLE column split only the middle column!
    const std::vector<SnapSceneWindow> three_cols = {
        snapped_win(out, {0, 1, 3, 0, 1, 1}),
        snapped_win(out, {1, 1, 3, 0, 1, 1}),
        snapped_win(out, {2, 1, 3, 0, 1, 1}),
    };
    const SnapHit bot_mid = snap_hit_at_point(out, out, three_cols, 640, 715);
    expect(bot_mid.target.slot == (SnapSlot{1, 1, 3, 1, 1, 2}), "bottom edge over center third -> bottom of col 1/3");
    expect(bot_mid.reflow.size() == 1 && bot_mid.reflow[0].window_index == 1 &&
        bot_mid.reflow[0].slot == (SnapSlot{1, 1, 3, 0, 1, 2}), "center third shrinks to top of col 1/3");

    const SnapHit top_mid = snap_hit_at_point(out, out, three_cols, 640, 5);
    expect(!top_mid.target.maximize && top_mid.target.slot == (SnapSlot{1, 1, 3, 0, 1, 2}),
        "top edge over center third -> top of col 1/3");
    expect(top_mid.reflow.size() == 1 && top_mid.reflow[0].window_index == 1 &&
        top_mid.reflow[0].slot == (SnapSlot{1, 1, 3, 1, 1, 2}), "center third shrinks to bottom of col 1/3");

    // Center column already has 2 rows: bottom edge inserts 3rd row at bottom of center column.
    const std::vector<SnapSceneWindow> mid_two_rows = {
        snapped_win(out, {0, 1, 3, 0, 1, 1}),
        snapped_win(out, {1, 1, 3, 0, 1, 2}),
        snapped_win(out, {1, 1, 3, 1, 1, 2}),
        snapped_win(out, {2, 1, 3, 0, 1, 1}),
    };
    const SnapHit bot_mid_3 = snap_hit_at_point(out, out, mid_two_rows, 640, 715);
    expect(bot_mid_3.target.slot == (SnapSlot{1, 1, 3, 2, 1, 3}), "bottom edge inserts 3rd row in center col");
    expect(bot_mid_3.reflow.size() == 2 &&
        bot_mid_3.reflow[0].slot == (SnapSlot{1, 1, 3, 0, 1, 3}) &&
        bot_mid_3.reflow[1].slot == (SnapSlot{1, 1, 3, 1, 1, 3}), "existing 2 center rows reflow to 0/3 & 1/3");

    // LeftThird + RightThird (empty center third): bottom edge in center snaps into bottom of center third.
    const std::vector<SnapSceneWindow> hole_3 = {
        snapped_win(out, {0, 1, 3, 0, 1, 1}),
        snapped_win(out, {2, 1, 3, 0, 1, 1}),
    };
    const SnapHit hole_bot = snap_hit_at_point(out, out, hole_3, 640, 715);
    expect(hole_bot.target.slot == (SnapSlot{1, 1, 3, 1, 1, 2}) && hole_bot.reflow.empty(),
        "bottom edge in empty center third clips to center third bottom half");

    // LeftTwoThirds: outer right edge clips to RightThird instead of overlapping with a 50% Right half.
    const std::vector<SnapSceneWindow> l23 = {
        snapped_win(out, snap_slot_for_zone(SnapZone::LeftTwoThirds)),
    };
    const SnapHit r_clip = snap_hit_at_point(out, out, l23, 1275, 360);
    expect(r_clip.target.slot == snap_slot_for_zone(SnapZone::RightThird) && r_clip.reflow.empty(),
        "right edge beside LeftTwoThirds clips to RightThird");

    // TopHalf only: bottom edge has full room -> full-width BottomHalf; left edge in bottom clips to BottomLeft;
    // top-left corner splits TopHalf into TopLeft + TopRight.
    const std::vector<SnapSceneWindow> top_only = {
        snapped_win(out, snap_slot_for_zone(SnapZone::TopHalf)),
    };
    const SnapHit full_bot = snap_hit_at_point(out, out, top_only, 640, 715);
    expect(full_bot.target.slot == snap_slot_for_zone(SnapZone::BottomHalf) && full_bot.reflow.empty(),
        "bottom edge below TopHalf gets full BottomHalf");
    const SnapHit left_bot = snap_hit_at_point(out, out, top_only, 5, 540);
    expect(left_bot.target.slot == snap_slot_for_zone(SnapZone::BottomLeft) && left_bot.reflow.empty(),
        "left edge in empty bottom below TopHalf clips to BottomLeft");
    const SnapHit top_split = snap_hit_at_point(out, out, top_only, 5, 50);
    expect(top_split.target.slot == snap_slot_for_zone(SnapZone::TopLeft) &&
        top_split.reflow.size() == 1 && top_split.reflow[0].slot == snap_slot_for_zone(SnapZone::TopRight),
        "TopHalf top-left corner splits horizontally");

    // Hotkey / menu companion helper splits Left on TopLeft and leaves already-split corners alone.
    const auto comp = snap_companion_reflow(out, left_only, snap_slot_for_zone(SnapZone::TopLeft));
    expect(comp.size() == 1 && comp[0].slot == snap_slot_for_zone(SnapZone::BottomLeft),
        "companion reflow splits Left on TopLeft");
    const std::vector<SnapSceneWindow> already_split = {
        snapped_win(out, snap_slot_for_zone(SnapZone::TopLeft)),
        snapped_win(out, snap_slot_for_zone(SnapZone::BottomLeft)),
    };
    expect(snap_companion_reflow(out, already_split, snap_slot_for_zone(SnapZone::TopLeft)).empty(),
        "already-split corner does not companion-reflow");

    // Floating window over the corner suppresses companion split.
    const std::vector<SnapSceneWindow> covered = {
        {false, {}, {0, 0, 200, 200}},
        snapped_win(out, snap_slot_for_zone(SnapZone::Left)),
    };
    expect(snap_hit_at_point(out, out, covered, 5, 50).reflow.empty(), "floating window blocks corner split");
}

void test_single_window_gap_fill_and_corners() {
    const wlr_box out = {0, 0, 1280, 720};
    const std::vector<SnapSceneWindow> wins = {
        snapped_win(out, snap_slot_for_zone(SnapZone::Left)),
    };

    const SnapHit mid = snap_hit_at_point(out, out, wins, 640, 360);
    expect(mid.target.slot == snap_slot_for_zone(SnapZone::Right) && mid.reflow.empty(),
        "left edge fills right half without reflow");

    const SnapHit top = snap_hit_at_point(out, out, wins, 640, 50);
    expect(top.target.slot == snap_slot_for_zone(SnapZone::TopRight) && top.reflow.empty(), "seam top -> TopRight");
    const SnapHit bot = snap_hit_at_point(out, out, wins, 640, 660);
    expect(bot.target.slot == snap_slot_for_zone(SnapZone::BottomRight) && bot.reflow.empty(),
        "seam bottom -> BottomRight");

    const std::vector<SnapSceneWindow> two_thirds = {
        snapped_win(out, snap_slot_for_zone(SnapZone::LeftTwoThirds)),
    };
    const int seam_23 = snap_frame_box(out, snap_slot_for_zone(SnapZone::LeftTwoThirds)).width;
    const SnapHit fill_r3 = snap_hit_at_point(out, out, two_thirds, seam_23, 360);
    expect(fill_r3.target.slot == snap_slot_for_zone(SnapZone::RightThird) && fill_r3.reflow.empty(),
        "LeftTwoThirds interior edge fills RightThird");
}

void test_reflow_columns_two_to_three_to_four_and_cap() {
    const wlr_box out = {0, 0, 1280, 720};

    const std::vector<SnapSceneWindow> two = {
        snapped_win(out, snap_slot_for_zone(SnapZone::Left)),
        snapped_win(out, snap_slot_for_zone(SnapZone::Right)),
    };
    const SnapHit ins3 = snap_hit_at_point(out, out, two, 640, 360);
    expect(ins3.target.slot == (SnapSlot{1, 1, 3, 0, 1, 1}), "2->3 target is center third");
    expect(ins3.reflow.size() == 2, "2->3 reflows both halves");
    expect(ins3.reflow[0].window_index == 0 && ins3.reflow[0].slot == (SnapSlot{0, 1, 3, 0, 1, 1}),
        "left half becomes col 0/3");
    expect(ins3.reflow[1].window_index == 1 && ins3.reflow[1].slot == (SnapSlot{2, 1, 3, 0, 1, 1}),
        "right half becomes col 2/3");

    // Outer left/right edges with 2 columns insert a 3rd column at the outer edge.
    const SnapHit outer_r = snap_hit_at_point(out, out, two, 1275, 360);
    expect(outer_r.target.slot == (SnapSlot{2, 1, 3, 0, 1, 1}) && outer_r.reflow.size() == 2,
        "outer right inserts 3rd column on right");
    const SnapHit outer_l = snap_hit_at_point(out, out, two, 5, 360);
    expect(outer_l.target.slot == (SnapSlot{0, 1, 3, 0, 1, 1}) && outer_l.reflow.size() == 2,
        "outer left inserts 3rd column on left");

    const std::vector<SnapSceneWindow> three = {
        snapped_win(out, {0, 1, 3, 0, 1, 1}),
        snapped_win(out, {1, 1, 3, 0, 1, 1}),
        snapped_win(out, {2, 1, 3, 0, 1, 1}),
    };
    const int seam_01 = snap_frame_box(out, {0, 1, 3, 0, 1, 1}).width;
    const SnapHit ins4 = snap_hit_at_point(out, out, three, seam_01, 360);
    expect(ins4.target.slot == (SnapSlot{1, 1, 4, 0, 1, 1}), "3->4 target is col 1/4");
    expect(ins4.reflow.size() == 3, "3->4 reflows all three");
    expect(ins4.reflow[0].slot == (SnapSlot{0, 1, 4, 0, 1, 1}), "col 0 -> 0/4");
    expect(ins4.reflow[1].slot == (SnapSlot{2, 1, 4, 0, 1, 1}), "col 1 -> 2/4");
    expect(ins4.reflow[2].slot == (SnapSlot{3, 1, 4, 0, 1, 1}), "col 2 -> 3/4");

    // Four columns: interior seam capped; outer left edge replaces col 0/4 instead of overlapping col 1/4.
    const std::vector<SnapSceneWindow> four = {
        snapped_win(out, {0, 1, 4, 0, 1, 1}),
        snapped_win(out, {1, 1, 4, 0, 1, 1}),
        snapped_win(out, {2, 1, 4, 0, 1, 1}),
        snapped_win(out, {3, 1, 4, 0, 1, 1}),
    };
    expect(!snap_hit_at_point(out, out, four, 640, 360).target.active(), "4 columns interior seam capped");
    const SnapHit four_outer_l = snap_hit_at_point(out, out, four, 5, 360);
    expect(four_outer_l.target.slot == (SnapSlot{0, 1, 4, 0, 1, 1}) && four_outer_l.reflow.empty(),
        "4 columns outer left replaces col 0/4 without overlapping col 1/4");

    const wlr_box narrow = {0, 0, 800, 600};
    const std::vector<SnapSceneWindow> narrow_two = {
        snapped_win(narrow, snap_slot_for_zone(SnapZone::Left)),
        snapped_win(narrow, snap_slot_for_zone(SnapZone::Right)),
    };
    expect(!snap_hit_at_point(narrow, narrow, narrow_two, 400, 300).target.active(),
        "narrow screen respects minimum column width");
}

void test_reflow_rows_and_mixed_2d() {
    const wlr_box hd = {0, 0, 1280, 720};
    const wlr_box fhd = {0, 0, 1920, 1080};

    const std::vector<SnapSceneWindow> left_two = {
        snapped_win(hd, snap_slot_for_zone(SnapZone::TopLeft)),
        snapped_win(hd, snap_slot_for_zone(SnapZone::BottomLeft)),
        snapped_win(hd, snap_slot_for_zone(SnapZone::Right)),
    };
    const SnapHit r3 = snap_hit_at_point(hd, hd, left_two, 320, 360);
    expect(r3.target.slot == (SnapSlot{0, 1, 2, 1, 1, 3}), "2->3 rows target is middle row of left half");
    expect(r3.reflow.size() == 2, "row reflow only moves windows in left column");
    expect(r3.reflow[0].window_index == 0 && r3.reflow[0].slot == (SnapSlot{0, 1, 2, 0, 1, 3}), "TopLeft -> row 0/3");
    expect(r3.reflow[1].window_index == 1 && r3.reflow[1].slot == (SnapSlot{0, 1, 2, 2, 1, 3}), "BottomLeft -> row 2/3");

    const std::vector<SnapSceneWindow> left_three = {
        snapped_win(hd, {0, 1, 2, 0, 1, 3}),
        snapped_win(hd, {0, 1, 2, 1, 1, 3}),
        snapped_win(hd, {0, 1, 2, 2, 1, 3}),
        snapped_win(hd, snap_slot_for_zone(SnapZone::Right)),
    };
    const SnapHit col_reflow = snap_hit_at_point(hd, hd, left_three, 640, 360);
    expect(col_reflow.target.slot == (SnapSlot{1, 1, 3, 0, 1, 1}), "vertical seam inserts center third");
    expect(col_reflow.reflow.size() == 4, "all 4 windows narrow to thirds");
    expect(col_reflow.reflow[0].slot == (SnapSlot{0, 1, 3, 0, 1, 3}), "row 0/3 kept in col 0/3");
    expect(col_reflow.reflow[1].slot == (SnapSlot{0, 1, 3, 1, 1, 3}), "row 1/3 kept in col 0/3");
    expect(col_reflow.reflow[2].slot == (SnapSlot{0, 1, 3, 2, 1, 3}), "row 2/3 kept in col 0/3");
    expect(col_reflow.reflow[3].slot == (SnapSlot{2, 1, 3, 0, 1, 1}), "Right -> col 2/3");

    expect(!snap_hit_at_point(hd, hd, left_three, 320, 240).target.active(),
        "720p caps rows at 3 due to minimum row height");

    const std::vector<SnapSceneWindow> fhd_three_rows = {
        snapped_win(fhd, {0, 1, 2, 0, 1, 3}),
        snapped_win(fhd, {0, 1, 2, 1, 1, 3}),
        snapped_win(fhd, {0, 1, 2, 2, 1, 3}),
    };
    const SnapHit r4 = snap_hit_at_point(fhd, fhd, fhd_three_rows, 400, 360);
    expect(r4.target.slot == (SnapSlot{0, 1, 2, 1, 1, 4}) && r4.reflow.size() == 3, "1080p 3->4 rows");
    const std::vector<SnapSceneWindow> fhd_four_rows = {
        snapped_win(fhd, {0, 1, 2, 0, 1, 4}),
        snapped_win(fhd, {0, 1, 2, 1, 1, 4}),
        snapped_win(fhd, {0, 1, 2, 2, 1, 4}),
        snapped_win(fhd, {0, 1, 2, 3, 1, 4}),
    };
    expect(!snap_hit_at_point(fhd, fhd, fhd_four_rows, 400, 540).target.active(), "4 rows capped");

    const std::vector<SnapSceneWindow> row_hole = {
        snapped_win(hd, {0, 1, 2, 0, 1, 3}),
        snapped_win(hd, {0, 1, 2, 2, 1, 3}),
    };
    const SnapHit rh1 = snap_hit_at_point(hd, hd, row_hole, 320, 240);
    const SnapHit rh2 = snap_hit_at_point(hd, hd, row_hole, 320, 480);
    expect(rh1.target.slot == (SnapSlot{0, 1, 2, 1, 1, 3}) && rh1.reflow.empty(), "row hole top edge fills middle row");
    expect(rh2.target.slot == (SnapSlot{0, 1, 2, 1, 1, 3}) && rh2.reflow.empty(), "row hole bottom edge fills middle row");

    const std::vector<SnapSceneWindow> full_rows = {
        snapped_win(hd, snap_slot_for_zone(SnapZone::TopHalf)),
        snapped_win(hd, snap_slot_for_zone(SnapZone::BottomHalf)),
    };
    const SnapHit fr3 = snap_hit_at_point(hd, hd, full_rows, 640, 360);
    expect(fr3.target.slot == (SnapSlot{0, 1, 1, 1, 1, 3}) && fr3.reflow.size() == 2,
        "full-width halves reflow to 3 full-width rows");

    const std::vector<SnapSceneWindow> mixed_2d = {
        snapped_win(hd, snap_slot_for_zone(SnapZone::TopHalf)),
        snapped_win(hd, snap_slot_for_zone(SnapZone::BottomLeft)),
        snapped_win(hd, snap_slot_for_zone(SnapZone::BottomRight)),
    };
    const SnapHit mh = snap_hit_at_point(hd, hd, mixed_2d, 320, 360);
    expect(mh.target.slot == (SnapSlot{0, 1, 1, 1, 1, 3}) && mh.reflow.size() == 3, "mixed horizontal seam -> 3 row bands");
    expect(mh.reflow[0].slot == (SnapSlot{0, 1, 1, 0, 1, 3}), "TopHalf -> row 0/3");
    expect(mh.reflow[1].slot == (SnapSlot{0, 1, 2, 2, 1, 3}), "BottomLeft -> row 2/3 col 0/2");
    expect(mh.reflow[2].slot == (SnapSlot{1, 1, 2, 2, 1, 3}), "BottomRight -> row 2/3 col 1/2");

    const SnapHit mv = snap_hit_at_point(hd, hd, mixed_2d, 640, 540);
    expect(mv.target.slot == (SnapSlot{1, 1, 3, 1, 1, 2}) && mv.reflow.size() == 2,
        "mixed vertical seam inserts 3rd column in bottom row only");
    expect(mv.reflow[0].window_index == 1 && mv.reflow[0].slot == (SnapSlot{0, 1, 3, 1, 1, 2}), "BottomLeft -> col 0/3");
    expect(mv.reflow[1].window_index == 2 && mv.reflow[1].slot == (SnapSlot{2, 1, 3, 1, 1, 2}), "BottomRight -> col 2/3");
}

void test_gap_mixed_occlusion_and_panels() {
    const wlr_box out = {0, 0, 1280, 720};

    const std::vector<SnapSceneWindow> hole = {
        snapped_win(out, {0, 1, 3, 0, 1, 1}),
        snapped_win(out, {2, 1, 3, 0, 1, 1}),
    };
    const int x_left_seam = snap_frame_box(out, {0, 1, 3, 0, 1, 1}).width;
    const int x_right_seam = snap_frame_box(out, {2, 1, 3, 0, 1, 1}).x;
    const SnapHit h1 = snap_hit_at_point(out, out, hole, x_left_seam, 360);
    const SnapHit h2 = snap_hit_at_point(out, out, hole, x_right_seam, 360);
    expect(h1.target.slot == (SnapSlot{1, 1, 3, 0, 1, 1}) && h1.reflow.empty(), "left edge of hole fills center");
    expect(h2.target.slot == (SnapSlot{1, 1, 3, 0, 1, 1}) && h2.reflow.empty(), "right edge of hole fills center");

    const std::vector<SnapSceneWindow> mixed = {
        snapped_win(out, snap_slot_for_zone(SnapZone::LeftThird)),
        snapped_win(out, snap_slot_for_zone(SnapZone::Right)),
    };
    const SnapHit m_hit = snap_hit_at_point(out, out, mixed, x_left_seam, 360);
    expect(m_hit.target.slot == (SnapSlot{1, 1, 3, 0, 1, 1}), "mixed gap inserts center third");
    expect(m_hit.reflow.size() == 1 && m_hit.reflow[0].window_index == 1 &&
        m_hit.reflow[0].slot == (SnapSlot{2, 1, 3, 0, 1, 1}), "mixed reflow shifts Right to RightThird");

    const std::vector<SnapSceneWindow> top_left = {
        snapped_win(out, snap_slot_for_zone(SnapZone::TopLeft)),
    };
    const SnapHit hfill = snap_hit_at_point(out, out, top_left, 320, 360);
    expect(hfill.target.slot == snap_slot_for_zone(SnapZone::BottomLeft) && hfill.reflow.empty(),
        "TopLeft bottom fills BottomLeft");

    // Maximized window on top hides snapped windows behind it (so top edge maximizes again).
    const std::vector<SnapSceneWindow> max_on_top = {
        {true, {}, out},
        snapped_win(out, snap_slot_for_zone(SnapZone::Left)),
        snapped_win(out, snap_slot_for_zone(SnapZone::Right)),
    };
    expect(!snap_hit_at_point(out, out, max_on_top, 640, 360).target.active(), "maximized window hides seams");
    expect(snap_hit_at_point(out, out, max_on_top, 640, 5).target.maximize,
        "top edge maximizes when snapped windows are buried behind maximized window");

    const std::vector<SnapSceneWindow> float_cover = {
        {false, {}, {500, 200, 300, 300}},
        snapped_win(out, snap_slot_for_zone(SnapZone::Left)),
        snapped_win(out, snap_slot_for_zone(SnapZone::Right)),
    };
    expect(!snap_hit_at_point(out, out, float_cover, 640, 360).target.active(), "floating window blocks covered seam");
    expect(snap_hit_at_point(out, out, float_cover, 640, 150).target.slot == (SnapSlot{1, 1, 3, 0, 1, 1}),
        "uncovered part of seam still active");

    const std::vector<SnapSceneWindow> buried = {
        snapped_win(out, snap_slot_for_zone(SnapZone::Left)),
        snapped_win(out, snap_slot_for_zone(SnapZone::Right)),
        snapped_win(out, snap_slot_for_zone(SnapZone::Left)),
    };
    const SnapHit b_hit = snap_hit_at_point(out, out, buried, 640, 360);
    expect(b_hit.reflow.size() == 2 && b_hit.reflow[0].window_index == 0 && b_hit.reflow[1].window_index == 1,
        "buried snapped window is not reflowed");

    // Top panel inset (usable_area starts at y=36).
    const wlr_box usable = {0, 36, 1280, 684};
    const std::vector<SnapSceneWindow> panel_two = {
        snapped_win(usable, snap_slot_for_zone(SnapZone::Left)),
        snapped_win(usable, snap_slot_for_zone(SnapZone::Right)),
    };
    expect(snap_hit_at_point(out, usable, {}, 640, 10).target.maximize, "top edge maximizes over panel when empty");
    const SnapHit top_panel_snapped = snap_hit_at_point(out, usable, panel_two, 960, 10);
    expect(!top_panel_snapped.target.maximize &&
        top_panel_snapped.target.slot == snap_slot_for_zone(SnapZone::TopRight) &&
        top_panel_snapped.reflow.size() == 1, "top edge over panel splits column when snapped windows exist");
    expect(!snap_hit_at_point(out, usable, panel_two, 640, 30).target.active(), "panel strip has no interior seam");
    const SnapHit under_panel = snap_hit_at_point(out, usable, panel_two, 640, 60);
    expect(under_panel.target.slot == (SnapSlot{1, 1, 3, 0, 1, 2}), "seam top corner measured from usable area");
    expect(box_eq(snap_frame_box(usable, {1, 1, 3, 0, 1, 1}), {426, 36, 427, 684}),
        "center third respects usable area");
}

// `slot` with `edge` at `px` from the area's origin.
SnapSlot moved(const wlr_box &area, SnapSlot slot, uint32_t edge, int px) {
    const bool x = edge == WLR_EDGE_LEFT || edge == WLR_EDGE_RIGHT;
    return snap_slot_with_edge(slot, edge, snap_units_from_px(px, x ? area.width : area.height));
}

void test_custom_edges_and_glue() {
    for (const wlr_box area : {wlr_box{10, 32, 1366, 737}, wlr_box{0, 0, 7680, 4320}}) {
        bool exact = true;
        for (int px = 1; px < area.width; ++px) {
            const wlr_box l = snap_frame_box(area, moved(area, snap_slot_for_zone(SnapZone::Left), WLR_EDGE_RIGHT, px));
            const wlr_box r = snap_frame_box(area, moved(area, snap_slot_for_zone(SnapZone::Right), WLR_EDGE_LEFT, px));
            exact = exact && l.width == px && r.x == area.x + px && r.x + r.width == area.x + area.width;
        }
        expect(exact, "custom edges are pixel exact");
    }

    const wlr_box out = {0, 0, 1280, 720};
    const SnapSlot left = snap_slot_for_zone(SnapZone::Left), right = snap_slot_for_zone(SnapZone::Right);
    expect(moved(out, moved(out, left, WLR_EDGE_RIGHT, 800), WLR_EDGE_RIGHT, 640) == left, "back on the grid line");
    expect(snap_same_cell(moved(out, left, WLR_EDGE_RIGHT, 800), left), "resized slot is still the same cell");

    for (int width : {500, 800}) {
        const std::vector<SnapSceneWindow> one = {snapped_win(out, moved(out, left, WLR_EDGE_RIGHT, width))};
        const wlr_box rest = {width, 0, 1280 - width, 720};
        expect(box_eq(snap_frame_box(out, snap_glue_slot(out, one, right)), rest), "hotkey fills the remaining width");
        expect(box_eq(snap_frame_box(out, snap_hit_at_point(out, out, one, 1275, 360).target.slot), rest),
            "outer edge fills the remaining width");
        expect(box_eq(snap_frame_box(out, snap_hit_at_point(out, out, one, width, 360).target.slot), rest),
            "seam fills the remaining width");
        expect(box_eq(snap_frame_box(out, snap_hit_at_point(out, out, one, 1000, 715).target.slot),
            {width, 360, 1280 - width, 360}), "bottom edge fills the remaining width");
    }
    const std::vector<SnapSceneWindow> wide = {snapped_win(out, moved(out, left, WLR_EDGE_RIGHT, 1200))};
    expect(snap_glue_slot(out, wide, right) == right, "too little room left: no glue");

    // Splitting a resized column keeps its width; a third column evens them out.
    const SnapSlot l800 = moved(out, left, WLR_EDGE_RIGHT, 800), r800 = moved(out, right, WLR_EDGE_LEFT, 800);
    const std::vector<SnapSceneWindow> two = {snapped_win(out, l800), snapped_win(out, r800)};
    const SnapHit split = snap_hit_at_point(out, out, two, 400, 715);
    expect(box_eq(snap_frame_box(out, split.target.slot), {0, 360, 800, 360}) && split.reflow.size() == 1 &&
        box_eq(snap_frame_box(out, split.reflow[0].slot), {0, 0, 800, 360}), "row split keeps the column width");
    const SnapSlot tl = snap_glue_slot(out, two, snap_slot_for_zone(SnapZone::TopLeft));
    const auto comp = snap_companion_reflow(out, two, tl);
    expect(box_eq(snap_frame_box(out, tl), {0, 0, 800, 360}) && comp.size() == 1 &&
        box_eq(snap_frame_box(out, comp[0].slot), {0, 360, 800, 360}), "companion keeps the column width");
    const SnapHit third = snap_hit_at_point(out, out, two, 800, 360);
    expect(third.target.slot == (SnapSlot{1, 1, 3, 0, 1, 1}) && third.reflow.size() == 2 &&
        third.reflow[0].slot == (SnapSlot{0, 1, 3, 0, 1, 1}), "column insert resets to equal widths");
}

void test_shared_lines() {
    const wlr_box out = {0, 0, 1280, 720};
    auto win = [&](SnapZone zone) { return snapped_win(out, snap_slot_for_zone(zone)); };
    const auto units = [](int px, int extent) { return snap_units_from_px(px, extent); };

    const std::vector<SnapSceneWindow> grid = {
        win(SnapZone::TopLeft), win(SnapZone::TopRight), win(SnapZone::BottomLeft), win(SnapZone::BottomRight)};
    const SnapLine column = snap_shared_line(out, grid, 0, WLR_EDGE_RIGHT);
    expect(column.links.size() == 4 && column.pos == 640, "column divider moves both rows");
    expect(column.lo == units(160, 1280) && column.hi == units(1120, 1280), "divider stops at minimum widths");
    const SnapLine row = snap_shared_line(out, grid, 0, WLR_EDGE_BOTTOM);
    expect(row.links.size() == 2 && row.links[1].window_index == 2 && row.links[1].edge == WLR_EDGE_TOP,
        "row divider stays in its column");
    expect(snap_shared_line(out, grid, 0, WLR_EDGE_LEFT).links.empty(), "screen edge is not a divider");

    const std::vector<SnapSceneWindow> bands = {
        win(SnapZone::TopHalf), win(SnapZone::BottomLeft), win(SnapZone::BottomRight)};
    expect(snap_shared_line(out, bands, 1, WLR_EDGE_TOP).links.size() == 3, "row band divider moves the whole band");
    expect(snap_shared_line(out, bands, 1, WLR_EDGE_RIGHT).links.size() == 2, "column divider inside a row band");

    std::vector<SnapSceneWindow> mins = {win(SnapZone::Left), win(SnapZone::Right)};
    mins[1].min_width = 500;
    expect(snap_shared_line(out, mins, 0, WLR_EDGE_RIGHT).hi == units(780, 1280), "neighbor's minimum width");
    mins[1].min_width = 700;
    expect(snap_shared_line(out, mins, 0, WLR_EDGE_RIGHT).hi == units(640, 1280), "no jump when already too small");

    const std::vector<SnapSceneWindow> hole = {win(SnapZone::LeftThird), win(SnapZone::RightThird)};
    const SnapLine gap = snap_shared_line(out, hole, 0, WLR_EDGE_RIGHT);
    expect(gap.links.size() == 1 && gap.hi == 40000, "growing into a gap stops on the next window's edge");

    const std::vector<SnapSceneWindow> floating = {{false, {}, {0, 0, 400, 300}}, win(SnapZone::Right)};
    expect(snap_shared_line(out, floating, 0, WLR_EDGE_RIGHT).links.empty(), "floating window has no shared line");
}

} // namespace

int main() {
    test_frame_boxes_and_tiled_edges();
    test_empty_screen_outer_edges();
    test_outer_edges_with_snapped_windows();
    test_single_window_gap_fill_and_corners();
    test_reflow_columns_two_to_three_to_four_and_cap();
    test_reflow_rows_and_mixed_2d();
    test_gap_mixed_occlusion_and_panels();
    test_custom_edges_and_glue();
    test_shared_lines();
    return failures == 0 ? 0 : 1;
}
