// SPDX-License-Identifier: LGPL-3.0-or-later
//
// BiomeServer: shared compositor world state, plus one embedded struct per
// subsystem holding that module's private globals, listeners and flags. Each
// such module has an X_init() and an X_finish() (main.cpp's teardown).

#pragma once

#include "core/output_config.h"
#include "core/fade_config.h"
#include "core/frame_clock.h"
#include "core/lock_state.h"
#include "core/touchpad_config.h"
#include "wlroots.hpp"
#include "desktop/snap_layout.h"

#include <cstddef>
#include <string>
#include <type_traits>
#include <unordered_map>
#include <vector>

struct BiomeServer;
struct BiomeToplevel;

// The BiomeServer owning `listener`, the `member` of sub-struct type `Sub`.
#define biome_server_from(listener, Sub, member) \
    (reinterpret_cast<Sub *>(reinterpret_cast<char *>(listener) - offsetof(Sub, member))->server)

enum class BiomeCursorMode {
    Passthrough,
    Move,
    Resize,
};

// Alt-Tab (desktop/switcher.cpp). order is the MRU snapshot frozen at the
// first Tab of an Alt-hold.
struct BiomeSwitcher {
    bool active = false;
    bool overlay_visible = false;
    std::vector<BiomeToplevel *> order;
    int index = 0;
    wlr_scene_buffer *panel = nullptr;
    wlr_scene_buffer *highlight = nullptr;
    wl_event_source *show_timer = nullptr;
};

// desktop/xdg_shell.cpp: xdg-shell, xdg-decoration and KDE server-decoration.
struct BiomeXdgShell {
    BiomeServer *server = nullptr;
    wlr_xdg_shell *shell = nullptr;
    wl_listener new_toplevel = {};
    wl_listener new_popup = {};
    wlr_xdg_decoration_manager_v1 *decoration_manager = nullptr;
    wl_listener new_toplevel_decoration = {};
    // GTK3 only speaks this older protocol.
    wlr_server_decoration_manager *kde_decoration_manager = nullptr;
    wl_listener new_kde_decoration = {};
    // KDE decorations created before their surface has a toplevel role.
    wl_list pending_kde_decorations = {};
};

// desktop/xwayland_shell.cpp.
struct BiomeXwayland {
    BiomeServer *server = nullptr;
    wlr_xwayland *wlr = nullptr;
    wl_listener new_surface = {};
    wl_listener ready = {};
    wl_listener shell_new_surface = {};
    // For _NET_WM_ICON (desktop/app_icon.h); valid once ewmh_ready.
    xcb_ewmh_connection_t ewmh = {};
    bool ewmh_ready = false;
    xcb_atom_t wake_atom = 0;       // _BIOME_WAKE (xwayland_wake)
    xcb_atom_t wine_style_atom = 0; // _WINE_HWND_STYLE
    // Toplevels with an async property read in flight, polled by reply_timer.
    wl_list pending_reads = {};
    wl_event_source *reply_timer = nullptr;
    // Cursor for RESOURCE_MANAGER; published_* is what this X server last got.
    std::string cursor_theme = "default";
    uint32_t cursor_size = 24;
    std::string published_cursor_theme;
    uint32_t published_cursor_size = 0;
};

// desktop/layer_shell.cpp (+ layer_shell_fade.cpp).
struct BiomeLayerShell {
    BiomeServer *server = nullptr;
    wlr_layer_shell_v1 *shell = nullptr;
    wl_listener new_surface = {};
    wl_list surfaces = {}; // every BiomeLayerSurface, all outputs
    FadeConfig fade_config;
    // Fading-out content that outlived its BiomeLayerSurface, per fade mechanism.
    wl_list fading_out = {};
    wl_list scanout_fading = {};
};

// desktop/foreign_toplevel.cpp: wlr-foreign-toplevel-management, ext-foreign-
// toplevel-list (for its stable identifier) and per-window capture sources.
struct BiomeForeignToplevels {
    BiomeServer *server = nullptr;
    wlr_foreign_toplevel_manager_v1 *manager = nullptr;
    wlr_ext_foreign_toplevel_list_v1 *ext_list = nullptr;
    wlr_screencopy_manager_v1 *screencopy_manager = nullptr;
    wlr_ext_image_copy_capture_manager_v1 *capture_manager = nullptr;
    wlr_ext_output_image_capture_source_manager_v1 *output_capture_source_manager = nullptr;
    wlr_ext_foreign_toplevel_image_capture_source_manager_v1 *toplevel_capture_source_manager = nullptr;
    wl_listener capture_request = {};
};

// core/cursor.cpp: pointer event listeners and per-pointer bookkeeping.
struct BiomePointer {
    BiomeServer *server = nullptr;
    wl_listener motion = {};
    wl_listener motion_absolute = {};
    wl_listener button = {};
    wl_listener axis = {};
    wl_listener frame = {};
    wlr_pointer_gestures_v1 *gestures = nullptr;
    wl_listener swipe_begin = {};
    wl_listener swipe_update = {};
    wl_listener swipe_end = {};
    wl_listener pinch_begin = {};
    wl_listener pinch_update = {};
    wl_listener pinch_end = {};
    wl_listener hold_begin = {};
    wl_listener hold_end = {};
    wlr_cursor_shape_manager_v1 *shape_manager = nullptr;
    wl_listener request_set_shape = {};
    // Last named cursor set on wlr_cursor; empty while a client surface is shown.
    char xcursor_name[64] = {};
    // Non-null only during a client drag that has an icon.
    wlr_scene_tree *drag_icon = nullptr;
    wl_listener drag_icon_destroy = {};
    // Layout origin of the pointer-focused surface, so a button-held drag keeps
    // targeting it past its edge.
    double focus_origin_x = 0, focus_origin_y = 0;
    // Titlebar double-click detection; the toplevel is compare-only.
    uint32_t last_click_time = 0;
    BiomeToplevel *last_click_toplevel = nullptr;
};

// Interactive move/resize (core/cursor.cpp, desktop/toplevel.cpp).
struct BiomeGrab {
    BiomeCursorMode mode = BiomeCursorMode::Passthrough;
    BiomeToplevel *toplevel = nullptr;
    double x = 0, y = 0;
    wlr_box geobox = {};
    uint32_t resize_edges = 0;
    // Linked resize of snapped windows (snap_resize_begin): the lines' limits in
    // kSnapUnits; x/y are then the cursor's offset from the lines.
    bool snap_linked = false;
    bool snap_moved = false;
    int snap_x_lo = 0, snap_x_hi = 0;
    int snap_y_lo = 0, snap_y_hi = 0;
    // Started from the window menu: no button is held, so the next press ends it.
    bool from_menu = false;
    bool swallow_release = false;
    // Button of a Super+drag still held; its press never reached a client. 0 = none.
    uint32_t super_button = 0;
};

// Drag-to-edge/seam snapping (desktop/toplevel.cpp). A zone activates after the
// pointer dwells in it; !preview_target.active() = hidden.
struct BiomeSnap {
    wlr_scene_buffer *preview = nullptr;
    SnapTarget preview_target = {};
    bool preview_has_reflow = false;
    double preview_x = 0, preview_y = 0;
    wlr_output *output = nullptr; // output of the active/pending zone
    wl_event_source *dwell_timer = nullptr;
    SnapTarget pending = {};
    bool pending_has_reflow = false;
    double anchor_x = 0, anchor_y = 0;
    double pending_x = 0, pending_y = 0;
};

// desktop/decoration_bridge.cpp: toplevels whose decoration button is
// hovered/pressed (dereferenced; cleared by clear_decoration_tracking).
struct BiomeDecorationState {
    BiomeToplevel *hovered = nullptr;
    BiomeToplevel *pressed = nullptr;
    wl_event_source *hold_timer = nullptr; // maximize press-and-hold
};

// core/pointer_constraints.cpp: relative-pointer + pointer-constraints.
struct BiomeConstraints {
    BiomeServer *server = nullptr;
    wlr_relative_pointer_manager_v1 *relative_manager = nullptr;
    wlr_pointer_constraints_v1 *manager = nullptr;
    wl_listener new_constraint = {};
    wl_listener focus_change = {};
    wlr_pointer_constraint_v1 *active = nullptr;
};

// core/input.cpp: device hotplug, virtual input and seat requests.
struct BiomeInput {
    BiomeServer *server = nullptr;
    wl_listener new_input = {};
    wl_listener request_cursor = {};
    wl_listener request_set_selection = {};
    wl_listener request_set_primary_selection = {};
    wl_listener request_start_drag = {};
    wl_listener start_drag = {};
    wlr_virtual_keyboard_manager_v1 *virtual_keyboard_manager = nullptr;
    wl_listener new_virtual_keyboard = {};
    wlr_virtual_pointer_manager_v1 *virtual_pointer_manager = nullptr;
    wl_listener new_virtual_pointer = {};
    wlr_keyboard_shortcuts_inhibit_manager_v1 *shortcuts_inhibit = nullptr;
    wl_listener new_shortcuts_inhibitor = {};
    wl_list keyboards = {};
    wl_list pointers = {}; // BiomePointerDevice (physical pointers, for live touchpad reload)
    TouchpadConfig touchpad_config;
    // WLR_MODIFIER_CAPS | WLR_MODIFIER_MOD2 synced across physical keyboards.
    uint32_t shared_locks = 0;
    bool syncing_locks = false;
};

// core/touch.cpp. A point lands natively on a surface that binds wl_touch;
// otherwise (decorations, compositor UI, touch-less clients) one point at a
// time drives the pointer instead.
struct BiomeTouchPoint {
    int32_t id = 0;
    double lx = 0, ly = 0; // last layout position
    double origin_x = 0, origin_y = 0; // layout origin of its down surface
};

struct BiomeTouch {
    BiomeServer *server = nullptr;
    wl_listener down = {};
    wl_listener up = {};
    wl_listener motion = {};
    wl_listener cancel = {};
    wl_listener frame = {};
    wl_listener layout_change = {};
    wl_list devices = {}; // BiomeTouchDevice
    std::vector<BiomeTouchPoint> points; // native points only
    int32_t pointer_id = -1; // point emulating the pointer
    int32_t grab_id = -1; // native point driving a client-requested move/resize
    bool pointer_frame = false; // emulated pointer events await a frame
    // Tap-to-identify (desktop/touch_identify.h): the device being asked about,
    // the outputs offered (slot order) and the overlay's per-output trees.
    struct BiomeTouchDevice *identifying = nullptr;
    std::vector<wlr_output *> identify_outputs;
    std::vector<wlr_scene_tree *> identify_trees;
    wl_event_source *identify_timer = nullptr; // lets the layout settle first
    std::vector<int32_t> swallowed; // points consumed by the prompt
};

// core/tablet.cpp. As with touch, a tool goes natively to a surface that binds
// tablet-v2 and drives the pointer everywhere else.
struct BiomeTabletState {
    BiomeServer *server = nullptr;
    wlr_tablet_manager_v2 *manager = nullptr;
    wl_listener axis = {};
    wl_listener proximity = {};
    wl_listener tip = {};
    wl_listener button = {};
    wl_listener layout_change = {};
    wl_listener focus_change = {}; // keyboard focus, which pads follow
    wl_list devices = {}; // BiomeTablet
    wl_list tools = {}; // BiomeTabletTool
    wl_list pads = {}; // BiomeTabletPad
    struct BiomeTabletTool *grab_tool = nullptr; // driving a client-requested move/resize
};

// core/text_input.cpp: text-input-v3 <-> input-method-v2 relay.
struct BiomeGrabbedKey {
    wlr_keyboard *keyboard = nullptr;
    uint32_t keycode = 0;
};

struct BiomeTextInputRelay {
    BiomeServer *server = nullptr;
    wlr_text_input_manager_v3 *text_input_manager = nullptr;
    wlr_input_method_manager_v2 *input_method_manager = nullptr;
    wl_listener new_text_input = {};
    wl_listener new_input_method = {};
    wl_listener focus_change = {};
    wl_list text_inputs = {}; // BiomeTextInput
    struct BiomeTextInput *active = nullptr; // focused and enabled; implies input_method
    // The seat's one input method (null if none is running) and its listeners.
    wlr_input_method_v2 *input_method = nullptr;
    wl_listener input_method_commit = {};
    wl_listener input_method_destroy = {};
    wl_listener grab_keyboard = {};
    wl_listener grab_destroy = {};
    wl_listener new_popup = {};
    wl_list popups = {}; // BiomeInputPopup
    std::vector<BiomeGrabbedKey> grabbed_keys; // held keys whose press went to the grab
};

// core/output.cpp: output hotplug and layout changes.
struct BiomeOutputEvents {
    BiomeServer *server = nullptr;
    wl_listener new_output = {};
    wl_listener layout_change = {};
    wlr_tearing_control_manager_v1 *tearing = nullptr;
};

// core/output_management.cpp: wlr-output-management.
struct BiomeOutputManagement {
    BiomeServer *server = nullptr;
    wlr_output_manager_v1 *manager = nullptr;
    wl_listener apply = {};
    wl_listener test = {};
    wl_event_source *publish_idle = nullptr;
    // Bumped per successful apply; an older OutputConfig::position_generation is stale.
    unsigned layout_generation = 0;
};

// core/output_power.cpp: wlr-output-power-management.
struct BiomeOutputPower {
    BiomeServer *server = nullptr;
    wlr_output_power_manager_v1 *manager = nullptr;
    wl_listener set_mode = {};
    // Connectors destroyed while powered off; an HPD bounce comes back off.
    std::vector<std::string> unplugged_while_off;
};

// desktop/session_lock.cpp: ext-session-lock-v1.
struct BiomeSessionLock {
    BiomeServer *server = nullptr;
    wlr_session_lock_manager_v1 *manager = nullptr;
    wl_listener new_lock = {};
    // The current lock object; null after the client unlocks or dies (the
    // session stays locked then, see BiomeServer::session_locked).
    wlr_session_lock_v1 *active = nullptr;
    bool locked_sent = false; // wlr_session_lock_v1::locked_sent is private in 0.20
    bool abandoned = false;   // lock client died without unlock; tints rects red
    LockStatePage state;
    wl_listener new_surface = {};
    wl_listener unlock = {};
    wl_listener destroy = {};
};

// desktop/xdg_activation.cpp. A token goes stale once a press reaches another
// client (press_recipient_changes); last_press_recipient is compare-only.
struct BiomeActivation {
    BiomeServer *server = nullptr;
    wlr_xdg_activation_v1 *manager = nullptr;
    wl_listener new_token = {};
    wl_listener request_activate = {};
    wl_protocol_logger *protocol_logger = nullptr;
    uint64_t press_recipient_changes = 0;
    wl_client *last_press_recipient = nullptr;
    // Honored activation for a popup not mapped yet; xdg_popup_map focuses it.
    wlr_surface *unmapped_popup = nullptr;
};

// desktop/idle.cpp: ext-idle-notify + idle-inhibit.
struct BiomeIdle {
    BiomeServer *server = nullptr;
    wlr_idle_notifier_v1 *notifier = nullptr;
    wlr_idle_inhibit_manager_v1 *inhibit_manager = nullptr;
    wl_listener new_inhibitor = {};
    bool inhibited = false; // last value sent to the notifier
};

// desktop/ext_workspace.cpp: handles[i] is workspace i.
struct BiomeExtWorkspace {
    BiomeServer *server = nullptr;
    wlr_ext_workspace_manager_v1 *manager = nullptr;
    wlr_ext_workspace_group_handle_v1 *group = nullptr;
    wl_listener commit = {};
    std::vector<wlr_ext_workspace_handle_v1 *> handles;
};

// core/security.cpp: security-context-v1 and privileged global filtering.
struct BiomeSecurity {
    wlr_security_context_manager_v1 *manager = nullptr;
};

// core/renderer.cpp: GPU reset recovery (renderer->events.lost).
struct BiomeRenderer {
    BiomeServer *server = nullptr;
    wl_listener lost = {};
    wl_event_source *recreate_idle = nullptr;
    wl_event_source *retry_timer = nullptr;
    int retry_count = 0;
};

// core/commit_fence.cpp: holds unsignaled explicit-sync commits until signaled.
struct BiomeCommitFence {
    BiomeServer *server = nullptr;
    wl_listener new_surface = {};
    wl_list tracked_surfaces = {};
    bool active = false;
};

#define BIOME_LISTENER_STRUCT(T) \
    static_assert(std::is_standard_layout_v<T>, #T " holds listeners, so must be standard-layout")
BIOME_LISTENER_STRUCT(BiomeXdgShell);
BIOME_LISTENER_STRUCT(BiomeXwayland);
BIOME_LISTENER_STRUCT(BiomeLayerShell);
BIOME_LISTENER_STRUCT(BiomeForeignToplevels);
BIOME_LISTENER_STRUCT(BiomePointer);
BIOME_LISTENER_STRUCT(BiomeConstraints);
BIOME_LISTENER_STRUCT(BiomeInput);
BIOME_LISTENER_STRUCT(BiomeTouch);
BIOME_LISTENER_STRUCT(BiomeTextInputRelay);
BIOME_LISTENER_STRUCT(BiomeOutputEvents);
BIOME_LISTENER_STRUCT(BiomeOutputManagement);
BIOME_LISTENER_STRUCT(BiomeOutputPower);
BIOME_LISTENER_STRUCT(BiomeSessionLock);
BIOME_LISTENER_STRUCT(BiomeActivation);
BIOME_LISTENER_STRUCT(BiomeIdle);
BIOME_LISTENER_STRUCT(BiomeExtWorkspace);
BIOME_LISTENER_STRUCT(BiomeRenderer);
BIOME_LISTENER_STRUCT(BiomeCommitFence);
#undef BIOME_LISTENER_STRUCT

struct BiomeServer {
    wl_display *display = nullptr;
    wlr_backend *backend = nullptr;
    wlr_session *session = nullptr; // null unless on a real DRM session
    wlr_renderer *renderer = nullptr;
    wlr_allocator *allocator = nullptr;
    wlr_compositor *compositor = nullptr;
    wlr_linux_dmabuf_v1 *linux_dmabuf = nullptr; // null if the renderer can't import dmabufs
    wlr_linux_drm_syncobj_manager_v1 *syncobj_manager = nullptr;
    wlr_data_control_manager_v1 *wlr_data_control = nullptr;
    wlr_ext_data_control_manager_v1 *ext_data_control = nullptr;
    wlr_scene *scene = nullptr;
    wlr_scene_output_layout *scene_layout = nullptr;

    // Fixed scene-layer stack (core/layers.cpp), bottom to top; this order is
    // the global stacking policy. osd holds compositor UI (switcher, menu,
    // drag icon); only session_lock is above it.
    struct {
        wlr_scene_tree *background = nullptr;
        wlr_scene_tree *bottom = nullptr;
        wlr_scene_tree *toplevels = nullptr;
        wlr_scene_tree *above = nullptr; // always-on-top windows
        wlr_scene_tree *top = nullptr;
        wlr_scene_tree *overlay = nullptr;
        wlr_scene_tree *fullscreen = nullptr;
        wlr_scene_tree *osd = nullptr;
        wlr_scene_tree *session_lock = nullptr;
    } layers;

    wl_list toplevels = {};
    wl_list unmanaged = {}; // BiomeUnmanaged (override-redirect X11)
    // The one toplevel with xdg "activated"; survives focus moving to a popup.
    BiomeToplevel *activated_toplevel = nullptr;
    int active_workspace = 0;
    int workspace_count = 4;
    // Set by ipc/workspace_bridge.cpp (null without a session bus). Call after
    // server->toplevels reflects the change: it snapshots the list.
    void (*window_workspaces_changed)(BiomeServer *server) = nullptr;

    wlr_cursor *cursor = nullptr;
    wlr_xcursor_manager *cursor_mgr = nullptr;
    wlr_seat *seat = nullptr;

    wlr_output_layout *output_layout = nullptr;
    wl_list outputs = {};
    // Biome.conf at startup, then each live apply, so a reconnecting connector
    // gets its live state back.
    std::unordered_map<std::string, OutputConfig> output_configs;

    // From lock acceptance until a real unlock; survives the lock client dying.
    bool session_locked = false;

    BiomeXdgShell xdg;
    BiomeXwayland xwayland;
    BiomeLayerShell layer;
    BiomeForeignToplevels ftl;
    BiomePointer pointer;
    BiomeGrab grab;
    BiomeSnap snap;
    BiomeDecorationState decor;
    BiomeConstraints constraints;
    BiomeInput input;
    BiomeTouch touch;
    BiomeTabletState tablet;
    BiomeTextInputRelay text_input;
    BiomeOutputEvents output_events;
    BiomeOutputManagement output_mgmt;
    BiomeOutputPower output_power;
    wlr_gamma_control_manager_v1 *gamma_manager = nullptr; // core/gamma.cpp
    BiomeSessionLock lock;
    BiomeActivation activation;
    BiomeIdle idle;
    BiomeExtWorkspace ext_workspace;
    BiomeSecurity security;
    BiomeRenderer renderer_recovery;
    BiomeCommitFence commit_fence;
    BiomeSwitcher switcher;
    struct BiomeKeys *keys = nullptr; // core/keybindings.cpp
    struct BiomeWindowMenu *window_menu = nullptr; // desktop/window_menu.cpp
    struct BiomeThemeWatcher *theme_watcher = nullptr; // ipc/theme_watcher.cpp
    struct BiomeCursorWatcher *cursor_watcher = nullptr; // ipc/cursor_theme_watcher.cpp
};

struct BiomeOutput {
    wl_list link = {};
    BiomeServer *server = nullptr;
    wlr_output *wlr = nullptr;
    wl_listener frame = {};
    wl_listener present = {};
    wl_listener request_state = {};
    wl_listener destroy = {};

    // Per-output late-latching frame clock (core/frame_clock.h, core/output.cpp).
    FrameClock frame_clock = {};
    wlr_scene_timer scene_timer = {};
    bool scene_timer_valid = false;
    int frame_timer_fd = -1;
    wl_event_source *frame_timer_source = nullptr;
    bool frame_timer_armed = false;
    int64_t planned_commit_deadline_ns = 0;
    int64_t planned_present_ns = 0;

    // Logically off (config or runtime change): not in output_layout. DPMS never re-lights it.
    bool disabled = false;
    // DPMS off (core/output_power.cpp): wlr disabled but still in the layout.
    bool powered_off = false;
    // One-shot retry of a failed power commit; target is !powered_off.
    wl_event_source *power_retry_timer = nullptr;
    // Last layout position; kept while disabled so it can be reported/restored.
    int layout_x = 0;
    int layout_y = 0;

    // Explicit wlr-output-management-v1 / config VRR preference (false = auto on fullscreen);
    // adaptive_sync_failed caches a rejected enable for the current mode.
    bool adaptive_sync_requested = false;
    bool adaptive_sync_failed = false;

    // Configured and supported; applied by the next scene commit after hdr_applied clears.
    bool hdr = false;
    bool hdr_applied = false;

    // Session lock (desktop/session_lock.cpp), created for every output so one
    // hotplugged mid-lock is blanked from its first frame. lock_rect is the
    // opaque backstop under the client's lock surface.
    wlr_scene_tree *lock_tree = nullptr;
    wlr_scene_rect *lock_rect = nullptr;
    wlr_session_lock_surface_v1 *lock_surface = nullptr; // reconfigured on resize
    bool pending_lock_frame = false; // no frame committed since the lock began

    // Per-output children of the layer-shell layers, at the output's layout position.
    wlr_scene_tree *layer_background = nullptr;
    wlr_scene_tree *layer_bottom = nullptr;
    wlr_scene_tree *layer_top = nullptr;
    wlr_scene_tree *layer_overlay = nullptr;
    // Output-local box minus exclusive zones (desktop/layer_shell.cpp).
    wlr_box usable_area = {};
    // Invisible frames left before pending layer-surface fade-ins start, all
    // at once. Absorbs the slow first flip after a scanout fade's new buffers.
    int fade_warmup_ticks = 0;
};

struct BiomeKeyboard {
    wl_list link = {};
    BiomeServer *server = nullptr;
    wlr_keyboard *wlr = nullptr;
    bool is_virtual = false;

    wl_listener modifiers = {};
    wl_listener key = {};
    wl_listener destroy = {};
};
