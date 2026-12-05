// SPDX-License-Identifier: LGPL-3.0-or-later

#include "desktop/switcher.h"

#include "decoration/switcher.h"
#include "decoration/switcher_highlight.h"
#include "desktop/decoration_bridge.h"
#include "desktop/qt_buffer.h"

#include <algorithm>
#include <string>
#include <utility>
#include <vector>

namespace {

biome_decoration::SwitcherEntry switcher_entry_for(BiomeToplevel *pos) {
    const char *title = toplevel_title(pos);
    const char *app_id = toplevel_app_id(pos);
    std::string label;
    if (title != nullptr && title[0] != '\0') {
        label = title;
    } else if (app_id != nullptr && app_id[0] != '\0') {
        label = app_id;
    } else {
        label = "(untitled)";
    }
    return {label, pos->icon.get(), pos->urgent};
}

void hide_overlay(BiomeServer *server) {
    wlr_scene_node_set_enabled(&server->switcher.panel->node, false);
    wlr_scene_node_set_enabled(&server->switcher.highlight->node, false);
}

// Outlines the selected window's frame without raising or focusing it. Hidden
// if the selection is minimized.
void update_highlight(BiomeServer *server, BiomeToplevel *selected) {
    wlr_scene_buffer *highlight = server->switcher.highlight;
    bool visible = selected->placed && selected->scene_tree->node.enabled;
    if (!visible) {
        wlr_scene_node_set_enabled(&highlight->node, false);
        return;
    }

    wlr_box box;
    toplevel_get_frame_box(selected, &box);
    wlr_output *output = output_with_largest_overlap(server, box);
    float scale = output != nullptr ? output->scale : 1.0f;
    osd_node_show(highlight, biome_decoration::render_switcher_highlight(box.width, box.height, scale), box.x, box.y);
}

void update_overlay(BiomeServer *server) {
    BiomeSwitcher &switcher = server->switcher;
    if (!switcher.active || !switcher.overlay_visible) {
        hide_overlay(server);
        return;
    }

    std::vector<biome_decoration::SwitcherEntry> entries;
    for (BiomeToplevel *pos : switcher.order) {
        entries.push_back(switcher_entry_for(pos));
    }

    // Center on the output under the cursor; the layout box's center often
    // lands on a seam between outputs.
    wlr_output *wlr_output = wlr_output_layout_output_at(
        server->output_layout, server->cursor->x, server->cursor->y);
    wlr_box target = output_target_box(server, wlr_output);
    if (wlr_box_empty(&target)) {
        hide_overlay(server);
        return;
    }

    biome_decoration::RenderedFrame frame = biome_decoration::render_switcher(
        entries, switcher.index, wlr_output != nullptr ? wlr_output->scale : 1.0f);
    int x = target.x + (target.width - frame.logical_width) / 2;
    int y = target.y + (target.height - frame.logical_height) / 2;
    if (!osd_node_show(switcher.panel, std::move(frame), x, y)) {
        hide_overlay(server);
        return;
    }

    // Panel raised last so a highlight box never occludes it.
    update_highlight(server, switcher.order[static_cast<size_t>(switcher.index)]);
    wlr_scene_node_raise_to_top(&switcher.panel->node);
}

int show_timer_fired(void *data) {
    auto *server = static_cast<BiomeServer *>(data);
    if (server->switcher.active) {
        server->switcher.overlay_visible = true;
        update_overlay(server);
    }
    return 0;
}

void close_switcher(BiomeServer *server) {
    if (server->switcher.show_timer != nullptr) {
        wl_event_source_timer_update(server->switcher.show_timer, 0);
    }
    server->switcher.active = false;
    server->switcher.overlay_visible = false;
    server->switcher.order.clear();
    server->switcher.index = 0;
    hide_overlay(server);
}

} // namespace

void switcher_init(BiomeServer *server) {
    // Children of the scene root: not owned by any one window.
    server->switcher.panel = wlr_scene_buffer_create(server->layers.osd, nullptr);
    server->switcher.highlight = wlr_scene_buffer_create(server->layers.osd, nullptr);
    server->switcher.show_timer = wl_event_loop_add_timer(
        wl_display_get_event_loop(server->display), show_timer_fired, server);
    hide_overlay(server);
}

void switcher_finish(BiomeServer *server) {
    if (server->switcher.show_timer != nullptr) {
        wl_event_source_remove(server->switcher.show_timer);
        server->switcher.show_timer = nullptr;
    }
}

void switcher_cycle(BiomeServer *server, bool reverse) {
    constexpr int kShowDelayMs = 100;
    BiomeSwitcher &switcher = server->switcher;
    // Snapshot once per hold so the list doesn't reshuffle while cycling.
    if (!switcher.active) {
        switcher.order.clear();
        BiomeToplevel *pos;
        wl_list_for_each(pos, &server->toplevels, link) {
            if (pos->workspace == server->active_workspace) {
                switcher.order.push_back(pos);
            }
        }
        if (switcher.order.empty()) {
            return;
        }
        int count = static_cast<int>(switcher.order.size());
        auto focused_it = server->activated_toplevel != nullptr
            ? std::find(switcher.order.begin(), switcher.order.end(), server->activated_toplevel)
            : switcher.order.end();
        if (focused_it != switcher.order.end()) {
            int focused_index = static_cast<int>(focused_it - switcher.order.begin());
            switcher.index = (focused_index + (reverse ? -1 : 1) + count) % count;
        } else {
            // Nothing focused: land on the MRU window (or LRU on reverse) rather than skipping it.
            switcher.index = reverse ? (count - 1) : 0;
        }
        switcher.active = true;
        switcher.overlay_visible = false;
        if (switcher.show_timer != nullptr) {
            wl_event_source_timer_update(switcher.show_timer, kShowDelayMs);
        } else {
            switcher.overlay_visible = true;
            update_overlay(server);
        }
        return;
    }
    int count = static_cast<int>(switcher.order.size());
    switcher.index = (switcher.index + (reverse ? -1 : 1) + count) % count;
    update_overlay(server);
}

void switcher_commit(BiomeServer *server) {
    BiomeSwitcher &switcher = server->switcher;
    if (!switcher.active) {
        return;
    }
    BiomeToplevel *target = switcher.order[static_cast<size_t>(switcher.index)];
    if (target->minimized) {
        set_toplevel_minimized(target, false);
    }
    focus_toplevel(target);
    close_switcher(server);
}

void switcher_cancel(BiomeServer *server) {
    if (server->switcher.active) {
        close_switcher(server);
    }
}

void switcher_remove_toplevel(BiomeServer *server, BiomeToplevel *toplevel) {
    BiomeSwitcher &switcher = server->switcher;
    auto it = std::find(switcher.order.begin(), switcher.order.end(), toplevel);
    if (it == switcher.order.end()) {
        return;
    }
    auto erased_index = it - switcher.order.begin();
    switcher.order.erase(it);

    if (switcher.order.empty()) {
        close_switcher(server);
        return;
    }
    if (erased_index < switcher.index) {
        switcher.index--;
    }
    int count = static_cast<int>(switcher.order.size());
    switcher.index = ((switcher.index % count) + count) % count;
    update_overlay(server);
}

void switcher_refresh(BiomeServer *server) {
    if (server->switcher.active) {
        update_overlay(server);
    }
}
