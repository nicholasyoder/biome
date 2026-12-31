// SPDX-License-Identifier: LGPL-3.0-or-later
//
// Test client for run.sh. Prints progress lines to stdout for the driver.
//   win <title> [remap|ssd|inhibit|dialog|resizable]  map an xdg toplevel (unmap/remap, SSD,
//                         inhibit compositor shortcuts; SIGUSR1 drops inhibitor; or
//                         add a child window "<title>-dialog")
//   tablet-win <title> [move]  win that binds tablet-v2 and logs its events; "move"
//                         requests an interactive move on tip down
//   text-win <title> [cursor-y]  win with an enabled text-input-v3; logs its events
//   ime [popup-height]    input-method-v2 with a keyboard grab and a popup: A sets a
//                         preedit, Enter commits text, other keys are passed back
//   panel                 exclusive-zone layer surface on every output
//   overlay-dim           full-output overlay layer surface (namespace "overlay-dim")
//   lock [drag-on-click]  lock; a lock surface per output; SIGUSR1 unlocks; logs enter/key
//   layer <top|overlay> <exclusive|none>  layer surface on every output; logs enter/key
//   capture               drive ext-image-copy-capture on first foreign toplevel via stdin
//   power on|off          set every output's DPMS mode, then exit
//   taskbar               log wlr-foreign-toplevel-management windows; stdin takes
//                         "<activate|close|[un]maximize|[un]minimize|[un]fullscreen> <title>"
//   workspaces <id|->     list ext-workspace handles, optionally activate <id>, report result
//   presentation          check wp_presentation clock_id, discarded and presented feedback
//   vkey <code|30> [hold] send a key via virtual-keyboard-unstable-v1
//   vchord <ctrl-alt-2|ctrl-alt-f1|ctrl-alt-k|alt-tab|alt-tab-quick|alt-tab-esc|alt-tab-hold|logo-tap|
//          logo-up|logo-down|logo-left|logo-right|alt-f4|alt-space>  send
//        a chord via virtual-keyboard-unstable-v1
//   super-drag <left|right>  move the pointer 100,50 with Super and that button held
//   snap-drag <x0> <y0> <x1> <y1> [dwell_ms]  Super+left drag from (x0,y0) to (x1,y1) on a 1280x720 output
//   resize-drag <x0> <y0> <x1> <y1> [hold_ms]  same with Super+right (resizes the quadrant's corner)
//   vptr [output] [hold|press-hold]  send pointer events via wlr-virtual-pointer-unstable-v1
//   dc-watch              watch clipboard & primary via ext-data-control-v1
//   dc-set clipboard|primary <text|clear>  set or clear selection via ext-data-control-v1
//   globals [nondumpable-before|nondumpable-after]  list advertised Wayland globals
//   sec-ctx <sock-path>   mint a security-context-v1 listener socket and hold it open
//   bind-guess <name>     attempt to bind ext_session_lock_manager_v1 by guessed global name
//   explicit-sync <drm-node> [hold]  exercise linux-drm-syncobj-v1 acquire/release timelines
//   color-repr [hold]     exercise wp_color_representation_manager_v1 & wl_compositor v6
//   activate-win <title>  map a window and drive xdg-activation-v1 via stdin
#define _GNU_SOURCE
#include <drm/drm.h>
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>
#include <wayland-client.h>

#include "color-representation-v1-client-protocol.h"
#include "ext-data-control-v1-client-protocol.h"
#include "ext-foreign-toplevel-list-v1-client-protocol.h"
#include "ext-image-capture-source-v1-client-protocol.h"
#include "ext-image-copy-capture-v1-client-protocol.h"
#include "ext-session-lock-v1-client-protocol.h"
#include "ext-workspace-v1-client-protocol.h"
#include "input-method-unstable-v2-client-protocol.h"
#include "keyboard-shortcuts-inhibit-unstable-v1-client-protocol.h"
#include "linux-drm-syncobj-v1-client-protocol.h"
#include "presentation-time-client-protocol.h"
#include "security-context-v1-client-protocol.h"
#include "tablet-v2-client-protocol.h"
#include "text-input-unstable-v3-client-protocol.h"
#include "virtual-keyboard-unstable-v1-client-protocol.h"
#include "wlr-foreign-toplevel-management-unstable-v1-client-protocol.h"
#include "wlr-layer-shell-unstable-v1-client-protocol.h"
#include "wlr-output-management-unstable-v1-client-protocol.h"
#include "wlr-output-power-management-unstable-v1-client-protocol.h"
#include "wlr-virtual-pointer-unstable-v1-client-protocol.h"
#include "xdg-activation-v1-client-protocol.h"
#include "xdg-decoration-unstable-v1-client-protocol.h"
#include "xdg-shell-client-protocol.h"

#define MAX_OUTPUTS 8

static struct wl_display *display;
static struct wl_compositor *compositor;
static uint32_t compositor_version;
static struct wl_shm *shm;
static struct xdg_wm_base *wm_base;
static struct zwlr_layer_shell_v1 *layer_shell;
static struct ext_session_lock_manager_v1 *lock_manager;
static struct zwlr_output_manager_v1 *output_manager;
static uint32_t output_manager_serial;
static int output_manager_done;
static struct zwlr_output_power_manager_v1 *power_manager;
static struct wl_seat *seat;
static struct xdg_activation_v1 *activation_mgr;
static uint32_t last_key_serial;
static struct ext_workspace_manager_v1 *workspace_manager;
static struct zxdg_decoration_manager_v1 *decoration_manager;
static struct wp_presentation *presentation;
static struct wp_linux_drm_syncobj_manager_v1 *syncobj_manager;
static uint32_t syncobj_version;
static struct zwp_keyboard_shortcuts_inhibit_manager_v1 *shortcuts_inhibit_mgr;
static struct zwp_keyboard_shortcuts_inhibitor_v1 *shortcuts_inhibitor;
static struct wp_color_representation_manager_v1 *color_repr_mgr;
static uint32_t color_repr_version;
static int color_repr_done;
static int color_repr_saw_premult;
static int color_repr_saw_identity_full;
static struct zwp_virtual_keyboard_manager_v1 *vk_manager;
static struct zwlr_virtual_pointer_manager_v1 *vp_manager;
static struct ext_data_control_manager_v1 *ext_dc_manager;
static struct wp_security_context_manager_v1 *sec_ctx_manager;
static struct wl_data_device_manager *data_device_manager;
static struct ext_foreign_toplevel_list_v1 *ftl_list;
static struct ext_foreign_toplevel_image_capture_source_manager_v1 *ftl_cap_mgr;
static struct ext_image_copy_capture_manager_v1 *cap_mgr;
static struct ext_foreign_toplevel_handle_v1 *cap_toplevel;
static int list_globals_mode;
static int post_dumpable_saw_lock;
static uint32_t ext_dc_version;
static uint32_t wlr_dc_version;
static struct zwlr_virtual_pointer_v1 *active_vptr;
static char active_vptr_output[32];
static uint32_t presentation_version;
static uint32_t presentation_clock_id;
static int have_clock_id;
static struct ext_session_lock_v1 *lock;
static int drag_on_click;
static struct wl_surface *pointer_focus_surface;
static volatile sig_atomic_t unlock_requested;
static volatile sig_atomic_t drop_inhibitor_requested;
static uint32_t layer_arg_layer = ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY;
static uint32_t layer_arg_kb = ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_EXCLUSIVE;
static uint32_t panel_arg_edge = ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP;
static uint32_t panel_arg_size = 30;
static const char *mode;
static int started;
static struct wl_surface *window_surface;
static uint32_t tablet_manager_name;
static uint32_t taskbar_manager_name;
static struct zwp_text_input_manager_v3 *text_input_manager;
static struct zwp_input_method_manager_v2 *input_method_manager;
static struct xdg_toplevel *window_toplevel;

struct output {
    uint32_t global;
    int removed;
    struct wl_output *wl;
    char name[32];
    struct wl_surface *surface;
};
static struct output outputs[MAX_OUTPUTS];

static void say(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void say(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vprintf(fmt, ap);
    va_end(ap);
    putchar('\n');
    fflush(stdout);
}

static struct wl_buffer *make_buffer(int w, int h, uint32_t color) {
    if (w <= 0) w = 64;
    if (h <= 0) h = 64;
    int fd = memfd_create("buf", MFD_CLOEXEC);
    if (fd < 0 || ftruncate(fd, (off_t)w * h * 4) < 0) {
        exit(2);
    }
    uint32_t *px = mmap(NULL, (size_t)w * h * 4, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    for (int i = 0; i < w * h; i++) px[i] = color;
    munmap(px, (size_t)w * h * 4);
    struct wl_shm_pool *pool = wl_shm_create_pool(shm, fd, w * h * 4);
    struct wl_buffer *b = wl_shm_pool_create_buffer(pool, 0, w, h, w * 4, WL_SHM_FORMAT_XRGB8888);
    wl_shm_pool_destroy(pool);
    close(fd);
    return b;
}

static const char *surface_name(struct wl_surface *s) {
    for (int i = 0; i < MAX_OUTPUTS; i++) {
        if (outputs[i].surface && outputs[i].surface == s) return outputs[i].name;
    }
    if (s && s == window_surface) return "window";
    return s ? "other" : "null";
}

// ---- keyboard ----
static void kb_keymap(void *d, struct wl_keyboard *k, uint32_t f, int32_t fd, uint32_t sz) {
    (void)d; (void)k; (void)f; (void)sz;
    close(fd);
}
static void kb_enter(void *d, struct wl_keyboard *k, uint32_t serial, struct wl_surface *s, struct wl_array *keys) {
    (void)d; (void)k; (void)serial;
    say("enter %s", surface_name(s));
    uint32_t *key;
    wl_array_for_each(key, keys) {
        say("enter-key %u", *key);
    }
}
static void kb_leave(void *d, struct wl_keyboard *k, uint32_t serial, struct wl_surface *s) {
    (void)d; (void)k; (void)serial;
    say("leave %s", surface_name(s));
}
static void kb_key(void *d, struct wl_keyboard *k, uint32_t serial, uint32_t t, uint32_t key, uint32_t state) {
    (void)d; (void)k; (void)t;
    if (state == WL_KEYBOARD_KEY_STATE_PRESSED) {
        last_key_serial = serial;
        say("key %u", key);
    } else {
        say("key-up %u", key);
    }
}
static void kb_mods(void *d, struct wl_keyboard *k, uint32_t s, uint32_t a, uint32_t b, uint32_t c, uint32_t g) {
    (void)d; (void)k; (void)s; (void)a; (void)b; (void)g;
    say("mods locked %u", c);
}
static void kb_repeat(void *d, struct wl_keyboard *k, int32_t r, int32_t delay) {
    (void)d; (void)k; (void)r; (void)delay;
}
static const struct wl_keyboard_listener kb_listener = {kb_keymap, kb_enter, kb_leave, kb_key, kb_mods, kb_repeat};

// ---- wl_data_source (drag-on-click test) ----
static void ds_target(void *d, struct wl_data_source *s, const char *m) { (void)d; (void)s; (void)m; }
static void ds_send(void *d, struct wl_data_source *s, const char *m, int32_t fd) {
    (void)d; (void)s; (void)m;
    close(fd);
}
static void ds_cancelled(void *d, struct wl_data_source *s) {
    (void)d;
    wl_data_source_destroy(s);
    say("drag-cancelled");
}
static void ds_dnd_drop(void *d, struct wl_data_source *s) { (void)d; (void)s; }
static void ds_dnd_finish(void *d, struct wl_data_source *s) { (void)d; (void)s; }
static void ds_action(void *d, struct wl_data_source *s, uint32_t a) { (void)d; (void)s; (void)a; }
static const struct wl_data_source_listener drag_source_listener = {
    ds_target, ds_send, ds_cancelled, ds_dnd_drop, ds_dnd_finish, ds_action,
};

// ---- pointer ----
static void ptr_enter(void *d, struct wl_pointer *p, uint32_t s, struct wl_surface *surf, wl_fixed_t x, wl_fixed_t y) {
    (void)d; (void)p; (void)s; (void)x; (void)y;
    pointer_focus_surface = surf;
    say("pointer-enter %s", surface_name(surf));
}
static void ptr_leave(void *d, struct wl_pointer *p, uint32_t s, struct wl_surface *surf) {
    (void)d; (void)p; (void)s;
    if (pointer_focus_surface == surf) pointer_focus_surface = NULL;
    say("pointer-leave %s", surface_name(surf));
}
static void ptr_motion(void *d, struct wl_pointer *p, uint32_t t, wl_fixed_t x, wl_fixed_t y) {
    (void)d; (void)p; (void)t;
    say("pointer-motion %.0f %.0f", wl_fixed_to_double(x), wl_fixed_to_double(y));
}
static void ptr_button(void *d, struct wl_pointer *p, uint32_t s, uint32_t t, uint32_t b, uint32_t st) {
    (void)d; (void)p; (void)t;
    say("pointer-button %u %s", b, st == WL_POINTER_BUTTON_STATE_PRESSED ? "pressed" : "released");
    if (drag_on_click && st == WL_POINTER_BUTTON_STATE_PRESSED && pointer_focus_surface && data_device_manager && seat) {
        struct wl_data_device *dev = wl_data_device_manager_get_data_device(data_device_manager, seat);
        struct wl_data_source *src = wl_data_device_manager_create_data_source(data_device_manager);
        wl_data_source_add_listener(src, &drag_source_listener, NULL);
        wl_data_source_offer(src, "text/plain");
        wl_data_device_start_drag(dev, src, pointer_focus_surface, NULL, s);
        wl_display_flush(display);
        say("drag-requested");
    }
}
static void ptr_axis(void *d, struct wl_pointer *p, uint32_t t, uint32_t axis, wl_fixed_t val) {
    (void)d; (void)p; (void)t; (void)val;
    say("pointer-axis %u", axis);
}
static void ptr_frame(void *d, struct wl_pointer *p) { (void)d; (void)p; }
static void ptr_axis_source(void *d, struct wl_pointer *p, uint32_t src) { (void)d; (void)p; (void)src; }
static void ptr_axis_stop(void *d, struct wl_pointer *p, uint32_t t, uint32_t a) { (void)d; (void)p; (void)t; (void)a; }
static void ptr_axis_discrete(void *d, struct wl_pointer *p, uint32_t a, int32_t dsc) { (void)d; (void)p; (void)a; (void)dsc; }
static const struct wl_pointer_listener ptr_listener = {
    ptr_enter, ptr_leave, ptr_motion, ptr_button, ptr_axis, ptr_frame, ptr_axis_source, ptr_axis_stop, ptr_axis_discrete,
};

static void seat_caps(void *d, struct wl_seat *s, uint32_t caps) {
    (void)d;
    static int have_kb, have_ptr;
    if ((caps & WL_SEAT_CAPABILITY_KEYBOARD) && !have_kb) {
        have_kb = 1;
        wl_keyboard_add_listener(wl_seat_get_keyboard(s), &kb_listener, NULL);
    }
    if ((caps & WL_SEAT_CAPABILITY_POINTER) && !have_ptr) {
        have_ptr = 1;
        wl_pointer_add_listener(wl_seat_get_pointer(s), &ptr_listener, NULL);
    }
}
static void seat_name(void *d, struct wl_seat *s, const char *n) { (void)d; (void)s; (void)n; }
static const struct wl_seat_listener seat_listener = {seat_caps, seat_name};

// ---- outputs ----
static void out_geometry(void *d, struct wl_output *o, int32_t x, int32_t y, int32_t pw, int32_t ph, int32_t sp,
                         const char *make, const char *model, int32_t t) {
    (void)d; (void)o; (void)x; (void)y; (void)pw; (void)ph; (void)sp; (void)make; (void)model; (void)t;
}
static void out_mode(void *d, struct wl_output *o, uint32_t f, int32_t w, int32_t h, int32_t r) {
    (void)d; (void)o; (void)f; (void)w; (void)h; (void)r;
}
static void out_done(void *d, struct wl_output *o) { (void)d; (void)o; }
static void out_scale(void *d, struct wl_output *o, int32_t f) { (void)d; (void)o; (void)f; }
static void out_name(void *d, struct wl_output *o, const char *name) {
    (void)o;
    struct output *out = d;
    snprintf(out->name, sizeof out->name, "%s", name);
}
static void out_desc(void *d, struct wl_output *o, const char *desc) { (void)d; (void)o; (void)desc; }
static const struct wl_output_listener output_listener = {out_geometry, out_mode, out_done, out_scale, out_name,
                                                          out_desc};

// ---- lock ----
static void lock_surface_configure(void *d, struct ext_session_lock_surface_v1 *ls, uint32_t serial, uint32_t w,
                                   uint32_t h) {
    struct wl_surface *s = d;
    ext_session_lock_surface_v1_ack_configure(ls, serial);
    wl_surface_attach(s, make_buffer((int)w, (int)h, 0xff2040a0), 0, 0);
    wl_surface_damage(s, 0, 0, (int)w, (int)h);
    wl_surface_commit(s);
}
static const struct ext_session_lock_surface_v1_listener lock_surface_listener = {lock_surface_configure};

static void lock_locked(void *d, struct ext_session_lock_v1 *l) {
    (void)d; (void)l;
    say("locked");
}
static void lock_finished(void *d, struct ext_session_lock_v1 *l) {
    (void)d; (void)l;
    say("finished");
}
static const struct ext_session_lock_v1_listener lock_listener = {lock_locked, lock_finished};

// ---- layer surface ----
static void layer_configure(void *d, struct zwlr_layer_surface_v1 *l, uint32_t serial, uint32_t w, uint32_t h) {
    struct wl_surface *s = d;
    zwlr_layer_surface_v1_ack_configure(l, serial);
    wl_surface_attach(s, make_buffer((int)w, (int)h, 0xff808080), 0, 0);
    wl_surface_commit(s);
    say("configure %ux%u", w, h);
    say("ready");
}
static void layer_closed(void *d, struct zwlr_layer_surface_v1 *l) {
    (void)d;
    zwlr_layer_surface_v1_destroy(l);
}
static const struct zwlr_layer_surface_v1_listener layer_listener = {layer_configure, layer_closed};

static void setup_output(struct output *o) {
    if (!strcmp(mode, "lock")) {
        o->surface = wl_compositor_create_surface(compositor);
        struct ext_session_lock_surface_v1 *ls = ext_session_lock_v1_get_lock_surface(lock, o->surface, o->wl);
        ext_session_lock_surface_v1_add_listener(ls, &lock_surface_listener, o->surface);
    } else if (!strcmp(mode, "panel")) {
        o->surface = wl_compositor_create_surface(compositor);
        struct zwlr_layer_surface_v1 *l =
            zwlr_layer_shell_v1_get_layer_surface(layer_shell, o->surface, o->wl, ZWLR_LAYER_SHELL_V1_LAYER_TOP, "panel");
        const int vertical =
            panel_arg_edge == ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT || panel_arg_edge == ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT;
        const uint32_t span = vertical ? (ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP | ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM)
                                       : (ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT | ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT);
        zwlr_layer_surface_v1_set_anchor(l, panel_arg_edge | span);
        zwlr_layer_surface_v1_set_size(l, vertical ? panel_arg_size : 0, vertical ? 0 : panel_arg_size);
        zwlr_layer_surface_v1_set_exclusive_zone(l, (int32_t)panel_arg_size);
        zwlr_layer_surface_v1_add_listener(l, &layer_listener, o->surface);
        wl_surface_commit(o->surface);
    } else if (!strcmp(mode, "overlay-dim")) {
        o->surface = wl_compositor_create_surface(compositor);
        struct zwlr_layer_surface_v1 *l = zwlr_layer_shell_v1_get_layer_surface(
            layer_shell, o->surface, o->wl, ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY, "overlay-dim");
        zwlr_layer_surface_v1_set_anchor(l, ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP | ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM |
                                                ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT | ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT);
        zwlr_layer_surface_v1_set_size(l, 0, 0);
        zwlr_layer_surface_v1_set_exclusive_zone(l, -1);
        zwlr_layer_surface_v1_add_listener(l, &layer_listener, o->surface);
        wl_surface_commit(o->surface);
    } else if (!strcmp(mode, "layer")) {
        o->surface = wl_compositor_create_surface(compositor);
        struct zwlr_layer_surface_v1 *l =
            zwlr_layer_shell_v1_get_layer_surface(layer_shell, o->surface, o->wl, layer_arg_layer, "test-layer");
        zwlr_layer_surface_v1_set_size(l, 200, 100);
        zwlr_layer_surface_v1_set_keyboard_interactivity(l, layer_arg_kb);
        zwlr_layer_surface_v1_add_listener(l, &layer_listener, o->surface);
        wl_surface_commit(o->surface);
    }
}

// ---- ext-workspace ----
struct workspace {
    struct ext_workspace_handle_v1 *handle;
    char id[16], name[16];
    uint32_t state;
};
static struct workspace workspaces[16];
static int nworkspaces, workspaces_done;

static void ws_id(void *d, struct ext_workspace_handle_v1 *h, const char *id) {
    (void)h;
    snprintf(((struct workspace *)d)->id, 16, "%s", id);
}
static void ws_name(void *d, struct ext_workspace_handle_v1 *h, const char *name) {
    (void)h;
    snprintf(((struct workspace *)d)->name, 16, "%s", name);
}
static void ws_coordinates(void *d, struct ext_workspace_handle_v1 *h, struct wl_array *c) { (void)d; (void)h; (void)c; }
static void ws_state(void *d, struct ext_workspace_handle_v1 *h, uint32_t state) {
    (void)h;
    ((struct workspace *)d)->state = state;
}
static void ws_caps(void *d, struct ext_workspace_handle_v1 *h, uint32_t caps) { (void)d; (void)h; (void)caps; }
static void ws_removed(void *d, struct ext_workspace_handle_v1 *h) { (void)d; (void)h; }
static const struct ext_workspace_handle_v1_listener ws_listener = {ws_id, ws_name, ws_coordinates, ws_state, ws_caps,
                                                                    ws_removed};

static void wm_group(void *d, struct ext_workspace_manager_v1 *m, struct ext_workspace_group_handle_v1 *g) {
    (void)d; (void)m; (void)g;
}
static void wm_workspace(void *d, struct ext_workspace_manager_v1 *m, struct ext_workspace_handle_v1 *h) {
    (void)d; (void)m;
    if (nworkspaces < 16) {
        workspaces[nworkspaces].handle = h;
        ext_workspace_handle_v1_add_listener(h, &ws_listener, &workspaces[nworkspaces++]);
    }
}
static void wm_done(void *d, struct ext_workspace_manager_v1 *m) {
    (void)d; (void)m;
    workspaces_done++;
}
static void wm_finished(void *d, struct ext_workspace_manager_v1 *m) { (void)d; (void)m; }
static const struct ext_workspace_manager_v1_listener workspace_manager_listener = {wm_group, wm_workspace, wm_done,
                                                                                    wm_finished};

// ---- wp_presentation ----
static void pres_clock_id(void *d, struct wp_presentation *p, uint32_t clk_id) {
    (void)d; (void)p;
    presentation_clock_id = clk_id;
    have_clock_id = 1;
}
static const struct wp_presentation_listener presentation_listener = {pres_clock_id};

static int pres_done;
static void fb_sync_output(void *d, struct wp_presentation_feedback *fb, struct wl_output *o) {
    (void)fb;
    const char *name = "unknown";
    for (int i = 0; i < MAX_OUTPUTS; i++) {
        if (outputs[i].wl == o) {
            name = outputs[i].name;
            break;
        }
    }
    say("%s sync_output %s", (const char *)d, name);
}
static void fb_presented(void *d, struct wp_presentation_feedback *fb, uint32_t tv_sec_hi, uint32_t tv_sec_lo,
                         uint32_t tv_nsec, uint32_t refresh, uint32_t seq_hi, uint32_t seq_lo, uint32_t flags) {
    (void)seq_hi; (void)seq_lo; (void)flags;
    uint64_t sec = ((uint64_t)tv_sec_hi << 32) | tv_sec_lo;
    say("%s presented sec=%llu nsec=%u refresh=%u", (const char *)d, (unsigned long long)sec, tv_nsec, refresh);
    wp_presentation_feedback_destroy(fb);
    pres_done++;
}
static void fb_discarded(void *d, struct wp_presentation_feedback *fb) {
    say("%s discarded", (const char *)d);
    wp_presentation_feedback_destroy(fb);
    pres_done++;
}
static const struct wp_presentation_feedback_listener fb_listener = {fb_sync_output, fb_presented, fb_discarded};

static const struct ext_foreign_toplevel_handle_v1_listener ftl_handle_listener;
static const struct ext_foreign_toplevel_list_v1_listener ftl_list_listener;

static void color_repr_alpha_mode(void *d, struct wp_color_representation_manager_v1 *m, uint32_t alpha_mode) {
    (void)d; (void)m;
    if (alpha_mode == WP_COLOR_REPRESENTATION_SURFACE_V1_ALPHA_MODE_PREMULTIPLIED_ELECTRICAL) {
        color_repr_saw_premult = 1;
    }
    if (!strcmp(mode, "color-repr")) {
        say("color-repr supported alpha=%u", alpha_mode);
    }
}
static void color_repr_coeffs_range(void *d, struct wp_color_representation_manager_v1 *m,
                                    uint32_t coeffs, uint32_t range) {
    (void)d; (void)m;
    if (coeffs == WP_COLOR_REPRESENTATION_SURFACE_V1_COEFFICIENTS_IDENTITY &&
        range == WP_COLOR_REPRESENTATION_SURFACE_V1_RANGE_FULL) {
        color_repr_saw_identity_full = 1;
    }
    if (!strcmp(mode, "color-repr")) {
        say("color-repr supported coeffs=%u range=%u", coeffs, range);
    }
}
static void color_repr_handle_done(void *d, struct wp_color_representation_manager_v1 *m) {
    (void)d; (void)m;
    color_repr_done = 1;
}
static const struct wp_color_representation_manager_v1_listener color_repr_mgr_listener = {
    color_repr_alpha_mode, color_repr_coeffs_range, color_repr_handle_done
};

static void inhibitor_active(void *d, struct zwp_keyboard_shortcuts_inhibitor_v1 *inh) {
    (void)d; (void)inh;
    say("inhibitor active");
}
static void inhibitor_inactive(void *d, struct zwp_keyboard_shortcuts_inhibitor_v1 *inh) {
    (void)d; (void)inh;
    say("inhibitor inactive");
}
static const struct zwp_keyboard_shortcuts_inhibitor_v1_listener inhibitor_listener = {
    inhibitor_active, inhibitor_inactive
};

static const struct zwlr_output_manager_v1_listener output_manager_listener;

// ---- registry ----
static void reg_global(void *d, struct wl_registry *r, uint32_t name, const char *iface, uint32_t v) {
    (void)d;
    if (list_globals_mode) {
        say("global %u %s %u", name, iface, v);
    }
    if (!strcmp(iface, wl_compositor_interface.name)) {
        compositor_version = v;
        compositor = wl_registry_bind(r, name, &wl_compositor_interface, v < 6 ? v : 6);
    } else if (!strcmp(iface, zwp_tablet_manager_v2_interface.name)) {
        tablet_manager_name = name;
    } else if (!strcmp(iface, zwlr_foreign_toplevel_manager_v1_interface.name)) {
        taskbar_manager_name = name;
    } else if (!strcmp(iface, zwp_text_input_manager_v3_interface.name)) {
        text_input_manager = wl_registry_bind(r, name, &zwp_text_input_manager_v3_interface, 1);
    } else if (!strcmp(iface, zwp_input_method_manager_v2_interface.name)) {
        input_method_manager = wl_registry_bind(r, name, &zwp_input_method_manager_v2_interface, 1);
    } else if (!strcmp(iface, wl_shm_interface.name)) {
        shm = wl_registry_bind(r, name, &wl_shm_interface, 1);
    } else if (!strcmp(iface, xdg_wm_base_interface.name)) {
        wm_base = wl_registry_bind(r, name, &xdg_wm_base_interface, 2);
    } else if (!strcmp(iface, zwlr_layer_shell_v1_interface.name)) {
        layer_shell = wl_registry_bind(r, name, &zwlr_layer_shell_v1_interface, 1);
    } else if (!strcmp(iface, ext_session_lock_manager_v1_interface.name)) {
        lock_manager = wl_registry_bind(r, name, &ext_session_lock_manager_v1_interface, 1);
    } else if (!strcmp(iface, zwlr_output_manager_v1_interface.name)) {
        output_manager = wl_registry_bind(r, name, &zwlr_output_manager_v1_interface, v < 4 ? v : 4);
        zwlr_output_manager_v1_add_listener(output_manager, &output_manager_listener, NULL);
    } else if (!strcmp(iface, zwlr_output_power_manager_v1_interface.name)) {
        power_manager = wl_registry_bind(r, name, &zwlr_output_power_manager_v1_interface, 1);
    } else if (!strcmp(iface, ext_workspace_manager_v1_interface.name)) {
        workspace_manager = wl_registry_bind(r, name, &ext_workspace_manager_v1_interface, 1);
        ext_workspace_manager_v1_add_listener(workspace_manager, &workspace_manager_listener, NULL);
    } else if (!strcmp(iface, zxdg_decoration_manager_v1_interface.name)) {
        decoration_manager = wl_registry_bind(r, name, &zxdg_decoration_manager_v1_interface, 1);
    } else if (!strcmp(iface, xdg_activation_v1_interface.name)) {
        activation_mgr = wl_registry_bind(r, name, &xdg_activation_v1_interface, 1);
    } else if (!strcmp(iface, wp_presentation_interface.name)) {
        presentation_version = v;
        presentation = wl_registry_bind(r, name, &wp_presentation_interface, v < 2 ? v : 2);
        wp_presentation_add_listener(presentation, &presentation_listener, NULL);
    } else if (!strcmp(iface, wp_linux_drm_syncobj_manager_v1_interface.name)) {
        syncobj_version = v;
        syncobj_manager = wl_registry_bind(r, name, &wp_linux_drm_syncobj_manager_v1_interface, 1);
    } else if (!strcmp(iface, zwp_keyboard_shortcuts_inhibit_manager_v1_interface.name)) {
        shortcuts_inhibit_mgr = wl_registry_bind(r, name, &zwp_keyboard_shortcuts_inhibit_manager_v1_interface, 1);
    } else if (!strcmp(iface, wp_color_representation_manager_v1_interface.name)) {
        color_repr_version = v;
        color_repr_mgr = wl_registry_bind(r, name, &wp_color_representation_manager_v1_interface, 1);
        wp_color_representation_manager_v1_add_listener(color_repr_mgr, &color_repr_mgr_listener, NULL);
    } else if (!strcmp(iface, zwp_virtual_keyboard_manager_v1_interface.name)) {
        vk_manager = wl_registry_bind(r, name, &zwp_virtual_keyboard_manager_v1_interface, 1);
    } else if (!strcmp(iface, zwlr_virtual_pointer_manager_v1_interface.name)) {
        vp_manager = wl_registry_bind(r, name, &zwlr_virtual_pointer_manager_v1_interface, v < 2 ? v : 2);
    } else if (!strcmp(iface, ext_data_control_manager_v1_interface.name)) {
        ext_dc_version = v;
        ext_dc_manager = wl_registry_bind(r, name, &ext_data_control_manager_v1_interface, 1);
    } else if (!strcmp(iface, "zwlr_data_control_manager_v1")) {
        wlr_dc_version = v;
    } else if (!strcmp(iface, wp_security_context_manager_v1_interface.name)) {
        sec_ctx_manager = wl_registry_bind(r, name, &wp_security_context_manager_v1_interface, 1);
    } else if (!strcmp(iface, wl_data_device_manager_interface.name)) {
        data_device_manager = wl_registry_bind(r, name, &wl_data_device_manager_interface, v < 3 ? v : 3);
    } else if (!strcmp(iface, ext_foreign_toplevel_list_v1_interface.name)) {
        ftl_list = wl_registry_bind(r, name, &ext_foreign_toplevel_list_v1_interface, 1);
        ext_foreign_toplevel_list_v1_add_listener(ftl_list, &ftl_list_listener, NULL);
    } else if (!strcmp(iface, ext_foreign_toplevel_image_capture_source_manager_v1_interface.name)) {
        ftl_cap_mgr = wl_registry_bind(r, name, &ext_foreign_toplevel_image_capture_source_manager_v1_interface, 1);
    } else if (!strcmp(iface, ext_image_copy_capture_manager_v1_interface.name)) {
        cap_mgr = wl_registry_bind(r, name, &ext_image_copy_capture_manager_v1_interface, 1);
    } else if (!strcmp(iface, wl_seat_interface.name)) {
        seat = wl_registry_bind(r, name, &wl_seat_interface, 5);
        wl_seat_add_listener(seat, &seat_listener, NULL);
    } else if (!strcmp(iface, wl_output_interface.name)) {
        for (int i = 0; i < MAX_OUTPUTS; i++) {
            struct output *o = &outputs[i];
            if (o->wl) continue;
            o->global = name;
            o->wl = wl_registry_bind(r, name, &wl_output_interface, v < 4 ? v : 4);
            wl_output_add_listener(o->wl, &output_listener, o);
            if (started) {
                wl_display_roundtrip(display);
                setup_output(o);
            }
            break;
        }
    }
}
static void reg_remove(void *d, struct wl_registry *r, uint32_t name) {
    (void)d; (void)r;
    for (int i = 0; i < MAX_OUTPUTS; i++) {
        if (outputs[i].wl && outputs[i].global == name) {
            outputs[i].removed = 1;
            say("output-removed %s", outputs[i].name);
            if (active_vptr && active_vptr_output[0] && !strcmp(outputs[i].name, active_vptr_output)) {
                zwlr_virtual_pointer_v1_motion_absolute(active_vptr, 10, 500, 500, 1000, 1000);
                zwlr_virtual_pointer_v1_frame(active_vptr);
                wl_display_flush(display);
                say("vptr-after-unplug");
            }
        }
    }
}
static const struct wl_registry_listener registry_listener = {reg_global, reg_remove};

// ---- xdg toplevel ----
static void wm_ping(void *d, struct xdg_wm_base *w, uint32_t serial) {
    (void)d;
    xdg_wm_base_pong(w, serial);
}
static const struct xdg_wm_base_listener wm_listener = {wm_ping};

static int configured;
static int win_resizable; // redraw at each configured size
static int configured_w, configured_h;
static void xdg_configure(void *d, struct xdg_surface *s, uint32_t serial) {
    (void)d;
    xdg_surface_ack_configure(s, serial);
    if (win_resizable && configured) {
        static struct wl_buffer *buffer;
        struct wl_buffer *old = buffer;
        if (configured_w > 0 && configured_h > 0) {
            buffer = make_buffer(configured_w, configured_h, 0xff40a040);
            wl_surface_attach(window_surface, buffer, 0, 0);
            if (old) wl_buffer_destroy(old);
        }
        wl_surface_commit(window_surface);
    }
    configured = 1;
}
static const struct xdg_surface_listener xdg_surface_listener = {xdg_configure};
static void tl_configure(void *d, struct xdg_toplevel *t, int32_t w, int32_t h, struct wl_array *st) {
    (void)d; (void)t; (void)st;
    configured_w = w;
    configured_h = h;
    say("toplevel-size %dx%d", w, h);
}
static void tl_close(void *d, struct xdg_toplevel *t) {
    (void)d; (void)t;
    say("toplevel-close");
}
static const struct xdg_toplevel_listener toplevel_listener = {tl_configure, tl_close};

static void wait_configure(struct wl_surface *s) {
    configured = 0;
    wl_surface_commit(s);
    while (!configured) {
        if (wl_display_dispatch(display) < 0) exit(1);
    }
}

static void deco_configure(void *d, struct zxdg_toplevel_decoration_v1 *deco, uint32_t mode) {
    (void)d; (void)deco;
    say("decoration %s", mode == ZXDG_TOPLEVEL_DECORATION_V1_MODE_SERVER_SIDE ? "server-side" : "client-side");
}
static const struct zxdg_toplevel_decoration_v1_listener deco_listener = {deco_configure};

static void surf_enter(void *d, struct wl_surface *s, struct wl_output *o) {
    (void)d; (void)s;
    for (int i = 0; i < MAX_OUTPUTS; i++) {
        if (outputs[i].wl == o) {
            say("surface-enter %s", outputs[i].name);
            return;
        }
    }
}
static void surf_leave(void *d, struct wl_surface *s, struct wl_output *o) { (void)d; (void)s; (void)o; }
static void surf_preferred_scale(void *d, struct wl_surface *s, int32_t factor) {
    (void)d; (void)s;
    say("preferred-buffer-scale %d", factor);
}
static void surf_preferred_transform(void *d, struct wl_surface *s, uint32_t transform) {
    (void)d; (void)s;
    say("preferred-buffer-transform %u", transform);
}
static const struct wl_surface_listener surface_listener = {
    surf_enter, surf_leave, surf_preferred_scale, surf_preferred_transform
};

static void on_drop_inhibitor(int sig) {
    (void)sig;
    drop_inhibitor_requested = 1;
}

static void run_window(const char *title, int remap, int ssd, int inhibit) {
    xdg_wm_base_add_listener(wm_base, &wm_listener, NULL);
    struct wl_surface *s = wl_compositor_create_surface(compositor);
    wl_surface_add_listener(s, &surface_listener, NULL);
    window_surface = s;
    struct xdg_surface *xs = xdg_wm_base_get_xdg_surface(wm_base, s);
    xdg_surface_add_listener(xs, &xdg_surface_listener, NULL);
    struct xdg_toplevel *t = xdg_surface_get_toplevel(xs);
    window_toplevel = t;
    xdg_toplevel_add_listener(t, &toplevel_listener, NULL);
    xdg_toplevel_set_title(t, title);
    xdg_toplevel_set_app_id(t, "biome-test");
    if (ssd) {
        struct zxdg_toplevel_decoration_v1 *deco = zxdg_decoration_manager_v1_get_toplevel_decoration(decoration_manager, t);
        zxdg_toplevel_decoration_v1_add_listener(deco, &deco_listener, NULL);
        zxdg_toplevel_decoration_v1_set_mode(deco, ZXDG_TOPLEVEL_DECORATION_V1_MODE_SERVER_SIDE);
    }
    wait_configure(s);
    wl_surface_attach(s, make_buffer(400, 300, 0xff40a040), 0, 0);
    wl_surface_commit(s);
    wl_display_roundtrip(display);
    if (inhibit) {
        if (!shortcuts_inhibit_mgr || !seat) {
            fprintf(stderr, "keyboard-shortcuts-inhibit or seat missing\n");
            exit(1);
        }
        struct sigaction sa = {0};
        sa.sa_handler = on_drop_inhibitor;
        sigaction(SIGUSR1, &sa, NULL);
        shortcuts_inhibitor = zwp_keyboard_shortcuts_inhibit_manager_v1_inhibit_shortcuts(
            shortcuts_inhibit_mgr, s, seat);
        zwp_keyboard_shortcuts_inhibitor_v1_add_listener(shortcuts_inhibitor, &inhibitor_listener, NULL);
        wl_display_roundtrip(display);
    }
    if (remap) {
        // Unmap via a null buffer; the next commit is an initial commit again.
        wl_surface_attach(s, NULL, 0, 0);
        wl_surface_commit(s);
        wl_display_roundtrip(display);
        xdg_toplevel_set_maximized(t);
        wait_configure(s);
        wl_surface_attach(s, make_buffer(400, 300, 0xff40a040), 0, 0);
        wl_surface_commit(s);
        wl_display_roundtrip(display);
    }
    say("ready");
}

static struct zwp_tablet_manager_v2 *tablet_manager;
static int move_on_tip;

static void tb_name(void *d, struct zwp_tablet_v2 *t, const char *n) { (void)d; (void)t; say("tablet %s", n); }
static void tb_id(void *d, struct zwp_tablet_v2 *t, uint32_t v, uint32_t p) { (void)d; (void)t; (void)v; (void)p; }
static void tb_path(void *d, struct zwp_tablet_v2 *t, const char *p) { (void)d; (void)t; (void)p; }
static void tb_done(void *d, struct zwp_tablet_v2 *t) { (void)d; (void)t; }
static void tb_removed(void *d, struct zwp_tablet_v2 *t) { (void)d; (void)t; say("tablet-removed"); }
static const struct zwp_tablet_v2_listener tablet_listener = {tb_name, tb_id, tb_path, tb_done, tb_removed};

static void tt_type(void *d, struct zwp_tablet_tool_v2 *t, uint32_t type) { (void)d; (void)t; say("tool type %#x", type); }
static void tt_u64(void *d, struct zwp_tablet_tool_v2 *t, uint32_t hi, uint32_t lo) { (void)d; (void)t; (void)hi; (void)lo; }
static void tt_cap(void *d, struct zwp_tablet_tool_v2 *t, uint32_t c) { (void)d; (void)t; (void)c; }
static void tt_done(void *d, struct zwp_tablet_tool_v2 *t) { (void)d; (void)t; }
static void tt_removed(void *d, struct zwp_tablet_tool_v2 *t) { (void)d; (void)t; say("tool-removed"); }
static void tt_in(void *d, struct zwp_tablet_tool_v2 *t, uint32_t serial, struct zwp_tablet_v2 *tb, struct wl_surface *s) {
    (void)d; (void)tb;
    say("tool-in %s", surface_name(s));
    zwp_tablet_tool_v2_set_cursor(t, serial, NULL, 0, 0);
}
static void tt_out(void *d, struct zwp_tablet_tool_v2 *t) { (void)d; (void)t; say("tool-out"); }
static void tt_down(void *d, struct zwp_tablet_tool_v2 *t, uint32_t serial) {
    (void)d; (void)t;
    say("tool-down");
    if (move_on_tip) {
        xdg_toplevel_move(window_toplevel, seat, serial);
        wl_display_roundtrip(display);
        say("moving");
    }
}
static void tt_up(void *d, struct zwp_tablet_tool_v2 *t) { (void)d; (void)t; say("tool-up"); }
static void tt_motion(void *d, struct zwp_tablet_tool_v2 *t, wl_fixed_t x, wl_fixed_t y) {
    (void)d; (void)t;
    say("tool-motion %.0f,%.0f", wl_fixed_to_double(x), wl_fixed_to_double(y));
}
static void tt_pressure(void *d, struct zwp_tablet_tool_v2 *t, uint32_t p) { (void)d; (void)t; say("tool-pressure %u", p); }
static void tt_distance(void *d, struct zwp_tablet_tool_v2 *t, uint32_t p) { (void)d; (void)t; (void)p; }
static void tt_tilt(void *d, struct zwp_tablet_tool_v2 *t, wl_fixed_t x, wl_fixed_t y) {
    (void)d; (void)t;
    say("tool-tilt %.0f,%.0f", wl_fixed_to_double(x), wl_fixed_to_double(y));
}
static void tt_rotation(void *d, struct zwp_tablet_tool_v2 *t, wl_fixed_t v) { (void)d; (void)t; (void)v; }
static void tt_slider(void *d, struct zwp_tablet_tool_v2 *t, int32_t v) { (void)d; (void)t; (void)v; }
static void tt_wheel(void *d, struct zwp_tablet_tool_v2 *t, wl_fixed_t v, int32_t c) { (void)d; (void)t; (void)v; (void)c; }
static void tt_button(void *d, struct zwp_tablet_tool_v2 *t, uint32_t serial, uint32_t b, uint32_t st) {
    (void)d; (void)t; (void)serial;
    say("tool-button %u %s", b, st ? "pressed" : "released");
}
static void tt_frame(void *d, struct zwp_tablet_tool_v2 *t, uint32_t time) { (void)d; (void)t; (void)time; }
static const struct zwp_tablet_tool_v2_listener tool_listener = {
    tt_type, tt_u64, tt_u64, tt_cap, tt_done, tt_removed, tt_in, tt_out, tt_down, tt_up, tt_motion, tt_pressure,
    tt_distance, tt_tilt, tt_rotation, tt_slider, tt_wheel, tt_button, tt_frame};

static void pr_source(void *d, struct zwp_tablet_pad_ring_v2 *r, uint32_t s) { (void)d; (void)r; (void)s; }
static void pr_angle(void *d, struct zwp_tablet_pad_ring_v2 *r, wl_fixed_t a) {
    (void)d; (void)r;
    say("pad-ring %.0f", wl_fixed_to_double(a));
}
static void pr_stop(void *d, struct zwp_tablet_pad_ring_v2 *r) { (void)d; (void)r; }
static void pr_frame(void *d, struct zwp_tablet_pad_ring_v2 *r, uint32_t t) { (void)d; (void)r; (void)t; }
static const struct zwp_tablet_pad_ring_v2_listener ring_listener = {pr_source, pr_angle, pr_stop, pr_frame};

static void pg_buttons(void *d, struct zwp_tablet_pad_group_v2 *g, struct wl_array *a) { (void)d; (void)g; (void)a; }
static void pg_ring(void *d, struct zwp_tablet_pad_group_v2 *g, struct zwp_tablet_pad_ring_v2 *r) {
    (void)d; (void)g;
    zwp_tablet_pad_ring_v2_add_listener(r, &ring_listener, NULL);
}
static void pg_strip(void *d, struct zwp_tablet_pad_group_v2 *g, struct zwp_tablet_pad_strip_v2 *s) { (void)d; (void)g; (void)s; }
static void pg_modes(void *d, struct zwp_tablet_pad_group_v2 *g, uint32_t m) { (void)d; (void)g; (void)m; }
static void pg_done(void *d, struct zwp_tablet_pad_group_v2 *g) { (void)d; (void)g; }
static void pg_switch(void *d, struct zwp_tablet_pad_group_v2 *g, uint32_t t, uint32_t s, uint32_t m) {
    (void)d; (void)g; (void)t; (void)s; (void)m;
}
static const struct zwp_tablet_pad_group_v2_listener pad_group_listener = {pg_buttons, pg_ring, pg_strip, pg_modes,
                                                                           pg_done, pg_switch};

static void pd_group(void *d, struct zwp_tablet_pad_v2 *p, struct zwp_tablet_pad_group_v2 *g) {
    (void)d; (void)p;
    zwp_tablet_pad_group_v2_add_listener(g, &pad_group_listener, NULL);
}
static void pd_path(void *d, struct zwp_tablet_pad_v2 *p, const char *s) { (void)d; (void)p; (void)s; }
static void pd_buttons(void *d, struct zwp_tablet_pad_v2 *p, uint32_t n) { (void)d; (void)p; say("pad buttons=%u", n); }
static void pd_done(void *d, struct zwp_tablet_pad_v2 *p) { (void)d; (void)p; }
static void pd_button(void *d, struct zwp_tablet_pad_v2 *p, uint32_t t, uint32_t b, uint32_t st) {
    (void)d; (void)p; (void)t;
    say("pad-button %u %s", b, st ? "pressed" : "released");
}
static void pd_enter(void *d, struct zwp_tablet_pad_v2 *p, uint32_t ser, struct zwp_tablet_v2 *t, struct wl_surface *s) {
    (void)d; (void)p; (void)ser; (void)t;
    say("pad-enter %s", surface_name(s));
}
static void pd_leave(void *d, struct zwp_tablet_pad_v2 *p, uint32_t ser, struct wl_surface *s) {
    (void)d; (void)p; (void)ser; (void)s;
    say("pad-leave");
}
static void pd_removed(void *d, struct zwp_tablet_pad_v2 *p) { (void)d; (void)p; say("pad-removed"); }
static const struct zwp_tablet_pad_v2_listener pad_listener = {pd_group, pd_path, pd_buttons, pd_done, pd_button,
                                                               pd_enter, pd_leave, pd_removed};

static void ts_tablet(void *d, struct zwp_tablet_seat_v2 *s, struct zwp_tablet_v2 *t) {
    (void)d; (void)s;
    zwp_tablet_v2_add_listener(t, &tablet_listener, NULL);
}
static void ts_tool(void *d, struct zwp_tablet_seat_v2 *s, struct zwp_tablet_tool_v2 *t) {
    (void)d; (void)s;
    zwp_tablet_tool_v2_add_listener(t, &tool_listener, NULL);
}
static void ts_pad(void *d, struct zwp_tablet_seat_v2 *s, struct zwp_tablet_pad_v2 *p) {
    (void)d; (void)s;
    zwp_tablet_pad_v2_add_listener(p, &pad_listener, NULL);
}
static const struct zwp_tablet_seat_v2_listener tablet_seat_listener = {ts_tablet, ts_tool, ts_pad};

// ---- text input / input method ----
static int cursor_rect_y = 50;

static void ti_enter(void *d, struct zwp_text_input_v3 *ti, struct wl_surface *s) {
    (void)d;
    say("ti-enter %s", surface_name(s));
    zwp_text_input_v3_enable(ti);
    zwp_text_input_v3_set_surrounding_text(ti, "hello", 5, 5);
    zwp_text_input_v3_set_cursor_rectangle(ti, 100, cursor_rect_y, 2, 20);
    zwp_text_input_v3_commit(ti);
}
// No disable: Biome must cope with the next enable looking like a plain commit.
static void ti_leave(void *d, struct zwp_text_input_v3 *ti, struct wl_surface *s) {
    (void)d; (void)ti;
    say("ti-leave %s", surface_name(s));
}
static void ti_preedit(void *d, struct zwp_text_input_v3 *ti, const char *text, int32_t b, int32_t e) {
    (void)d; (void)ti;
    say("ti-preedit %s %d %d", text ? text : "", b, e);
}
static void ti_commit(void *d, struct zwp_text_input_v3 *ti, const char *text) {
    (void)d; (void)ti;
    say("ti-commit %s", text ? text : "");
}
static void ti_delete(void *d, struct zwp_text_input_v3 *ti, uint32_t before, uint32_t after) {
    (void)d; (void)ti;
    say("ti-delete %u %u", before, after);
}
static void ti_done(void *d, struct zwp_text_input_v3 *ti, uint32_t serial) {
    (void)d; (void)ti; (void)serial;
    say("ti-done");
}
static const struct zwp_text_input_v3_listener text_input_listener = {
    ti_enter, ti_leave, ti_preedit, ti_commit, ti_delete, ti_done};

static struct zwp_input_method_v2 *im;
static struct zwp_virtual_keyboard_v1 *im_vk;
static struct zwp_input_method_keyboard_grab_v2 *im_grab;
static uint32_t im_serial;
static int im_pending_active;

static void ig_keymap(void *d, struct zwp_input_method_keyboard_grab_v2 *g, uint32_t f, int32_t fd, uint32_t size) {
    (void)d; (void)g;
    zwp_virtual_keyboard_v1_keymap(im_vk, f, fd, size);
    close(fd);
}
static void ig_key(void *d, struct zwp_input_method_keyboard_grab_v2 *g, uint32_t serial, uint32_t time, uint32_t key,
                   uint32_t state) {
    (void)d; (void)g; (void)serial;
    int pressed = state == WL_KEYBOARD_KEY_STATE_PRESSED;
    say("im-key%s %u", pressed ? "" : "-up", key);
    if (key == 30 || key == 28) {
        if (pressed && key == 30) {
            zwp_input_method_v2_set_preedit_string(im, "x", 0, 1);
            zwp_input_method_v2_commit(im, im_serial);
        } else if (pressed) {
            zwp_input_method_v2_delete_surrounding_text(im, 1, 0);
            zwp_input_method_v2_commit_string(im, "\u6f22");
            zwp_input_method_v2_commit(im, im_serial);
        }
        return;
    }
    zwp_virtual_keyboard_v1_key(im_vk, time, key, state);
}
static void ig_mods(void *d, struct zwp_input_method_keyboard_grab_v2 *g, uint32_t serial, uint32_t dep, uint32_t lat,
                    uint32_t locked, uint32_t group) {
    (void)d; (void)g; (void)serial;
    zwp_virtual_keyboard_v1_modifiers(im_vk, dep, lat, locked, group);
}
static void ig_repeat(void *d, struct zwp_input_method_keyboard_grab_v2 *g, int32_t rate, int32_t delay) {
    (void)d; (void)g; (void)rate; (void)delay;
}
static const struct zwp_input_method_keyboard_grab_v2_listener im_grab_listener = {
    ig_keymap, ig_key, ig_mods, ig_repeat};

static void ip_rect(void *d, struct zwp_input_popup_surface_v2 *p, int32_t x, int32_t y, int32_t w, int32_t h) {
    (void)d; (void)p;
    say("im-popup-rect %d,%d %dx%d", x, y, w, h);
}
static const struct zwp_input_popup_surface_v2_listener im_popup_listener = {ip_rect};

static void im_activate(void *d, struct zwp_input_method_v2 *m) { (void)d; (void)m; im_pending_active = 1; }
static void im_deactivate(void *d, struct zwp_input_method_v2 *m) { (void)d; (void)m; im_pending_active = 0; }
static void im_surrounding(void *d, struct zwp_input_method_v2 *m, const char *text, uint32_t cursor, uint32_t anchor) {
    (void)d; (void)m;
    say("im-surrounding %s %u %u", text, cursor, anchor);
}
static void im_cause(void *d, struct zwp_input_method_v2 *m, uint32_t cause) { (void)d; (void)m; (void)cause; }
static void im_content(void *d, struct zwp_input_method_v2 *m, uint32_t hint, uint32_t purpose) {
    (void)d; (void)m; (void)hint; (void)purpose;
}
static void im_done(void *d, struct zwp_input_method_v2 *m) {
    (void)d;
    im_serial++;
    if (im_pending_active && !im_grab) {
        im_grab = zwp_input_method_v2_grab_keyboard(m);
        zwp_input_method_keyboard_grab_v2_add_listener(im_grab, &im_grab_listener, NULL);
        say("im-active");
    } else if (!im_pending_active && im_grab) {
        zwp_input_method_keyboard_grab_v2_release(im_grab);
        im_grab = NULL;
        say("im-inactive");
    }
}
static void im_unavailable(void *d, struct zwp_input_method_v2 *m) { (void)d; (void)m; say("im-unavailable"); }
static const struct zwp_input_method_v2_listener im_listener = {
    im_activate, im_deactivate, im_surrounding, im_cause, im_content, im_done, im_unavailable};

static void setup_ime(int popup_height) {
    im_vk = zwp_virtual_keyboard_manager_v1_create_virtual_keyboard(vk_manager, seat);
    im = zwp_input_method_manager_v2_get_input_method(input_method_manager, seat);
    zwp_input_method_v2_add_listener(im, &im_listener, NULL);
    struct wl_surface *s = wl_compositor_create_surface(compositor);
    zwp_input_popup_surface_v2_add_listener(zwp_input_method_v2_get_input_popup_surface(im, s), &im_popup_listener,
                                            NULL);
    wl_surface_attach(s, make_buffer(120, popup_height, 0xffffffff), 0, 0);
    wl_surface_commit(s);
    say("ime-ready");
}

static void print_workspaces(void) {
    for (int i = 0; i < nworkspaces; i++) {
        say("workspace id=%s name=%s%s%s", workspaces[i].id, workspaces[i].name,
            (workspaces[i].state & EXT_WORKSPACE_HANDLE_V1_STATE_ACTIVE) ? " active" : "",
            (workspaces[i].state & EXT_WORKSPACE_HANDLE_V1_STATE_URGENT) ? " urgent" : "");
    }
}

static int run_workspaces(const char *activate_id) {
    while (!workspaces_done) {
        if (wl_display_dispatch(display) < 0) return 1;
    }
    print_workspaces();
    if (!strcmp(activate_id, "-")) {
        return 0;
    }
    for (int i = 0; i < nworkspaces; i++) {
        if (!strcmp(workspaces[i].id, activate_id)) ext_workspace_handle_v1_activate(workspaces[i].handle);
    }
    ext_workspace_manager_v1_commit(workspace_manager);
    int seen = workspaces_done;
    while (workspaces_done == seen) {
        if (wl_display_dispatch(display) < 0) return 1;
    }
    say("after-activate");
    print_workspaces();
    return 0;
}

static int run_presentation(void) {
    if (!presentation || !have_clock_id) {
        fprintf(stderr, "wp_presentation missing\n");
        return 1;
    }
    say("presentation version=%u clock=%s", presentation_version,
        presentation_clock_id == CLOCK_MONOTONIC ? "monotonic" : "other");

    xdg_wm_base_add_listener(wm_base, &wm_listener, NULL);
    struct wl_surface *s = wl_compositor_create_surface(compositor);
    struct xdg_surface *xs = xdg_wm_base_get_xdg_surface(wm_base, s);
    xdg_surface_add_listener(xs, &xdg_surface_listener, NULL);
    struct xdg_toplevel *t = xdg_surface_get_toplevel(xs);
    xdg_toplevel_add_listener(t, &toplevel_listener, NULL);
    wait_configure(s);
    wl_surface_attach(s, make_buffer(400, 300, 0xff40a040), 0, 0);
    wl_surface_commit(s);
    wl_display_roundtrip(display);

    // Two back-to-back commits in one flush: the first is superseded (discarded),
    // the second is sampled on the next frame (sync_output + presented).
    struct wl_buffer *buf1 = make_buffer(400, 300, 0xff804040);
    struct wl_buffer *buf2 = make_buffer(400, 300, 0xff404080);

    struct wp_presentation_feedback *fb1 = wp_presentation_feedback(presentation, s);
    wp_presentation_feedback_add_listener(fb1, &fb_listener, "superseded");
    wl_surface_attach(s, buf1, 0, 0);
    wl_surface_damage(s, 0, 0, 400, 300);
    wl_surface_commit(s);

    struct wp_presentation_feedback *fb2 = wp_presentation_feedback(presentation, s);
    wp_presentation_feedback_add_listener(fb2, &fb_listener, "shown");
    wl_surface_attach(s, buf2, 0, 0);
    wl_surface_damage(s, 0, 0, 400, 300);
    wl_surface_commit(s);

    while (pres_done < 2) {
        if (wl_display_dispatch(display) < 0) return 1;
    }
    return 0;
}

static int sync_frame_done;
static void sync_cb_done(void *d, struct wl_callback *cb, uint32_t t) {
    (void)d; (void)t;
    wl_callback_destroy(cb);
    sync_frame_done = 1;
}
static const struct wl_callback_listener sync_cb_listener = {sync_cb_done};

static int pump_pres_done;
static void pump_fb_sync_output(void *d, struct wp_presentation_feedback *fb, struct wl_output *out) {
    (void)d; (void)fb; (void)out;
}
static void pump_fb_presented(void *d, struct wp_presentation_feedback *fb,
                              uint32_t tv_sec_hi, uint32_t tv_sec_lo, uint32_t tv_nsec,
                              uint32_t refresh, uint32_t seq_hi, uint32_t seq_lo, uint32_t flags) {
    (void)d; (void)tv_sec_hi; (void)tv_sec_lo; (void)tv_nsec;
    (void)refresh; (void)seq_hi; (void)seq_lo; (void)flags;
    wp_presentation_feedback_destroy(fb);
    pump_pres_done = 1;
}
static void pump_fb_discarded(void *d, struct wp_presentation_feedback *fb) {
    (void)d;
    wp_presentation_feedback_destroy(fb);
    pump_pres_done = -1;
}
static const struct wp_presentation_feedback_listener pump_fb_listener = {
    pump_fb_sync_output, pump_fb_presented, pump_fb_discarded,
};

static int run_frame_pump(int count) {
    if (!presentation || count <= 0) {
        fprintf(stderr, "frame-pump requires wp_presentation and count > 0\n");
        return 1;
    }
    xdg_wm_base_add_listener(wm_base, &wm_listener, NULL);
    struct wl_surface *s = wl_compositor_create_surface(compositor);
    struct xdg_surface *xs = xdg_wm_base_get_xdg_surface(wm_base, s);
    xdg_surface_add_listener(xs, &xdg_surface_listener, NULL);
    struct xdg_toplevel *t = xdg_surface_get_toplevel(xs);
    xdg_toplevel_add_listener(t, &toplevel_listener, NULL);
    wait_configure(s);

    struct wl_buffer *bufs[2] = {
        make_buffer(300, 200, 0xff4080c0),
        make_buffer(300, 200, 0xffc08040),
    };
    for (int i = 0; i < count; i++) {
        sync_frame_done = 0;
        pump_pres_done = 0;
        struct wl_callback *cb = wl_surface_frame(s);
        wl_callback_add_listener(cb, &sync_cb_listener, NULL);
        struct wp_presentation_feedback *fb = wp_presentation_feedback(presentation, s);
        wp_presentation_feedback_add_listener(fb, &pump_fb_listener, NULL);
        wl_surface_attach(s, bufs[i & 1], 0, 0);
        wl_surface_damage(s, 0, 0, 300, 200);
        wl_surface_commit(s);
        while (!sync_frame_done || !pump_pres_done) {
            if (wl_display_dispatch(display) < 0) return 1;
        }
        if (pump_pres_done < 0) {
            fprintf(stderr, "frame %d discarded unexpectedly\n", i + 1);
            return 1;
        }
        say("frame-pump %d/%d presented", i + 1, count);
    }
    say("frame-pump done %d", count);
    return 0;
}

static int syncobj_create_and_export(int drm_fd, uint32_t *handle_out) {
    struct drm_syncobj_create cr = {0};
    if (ioctl(drm_fd, DRM_IOCTL_SYNCOBJ_CREATE, &cr) != 0) {
        perror("DRM_IOCTL_SYNCOBJ_CREATE");
        return -1;
    }
    struct drm_syncobj_handle ex = {.handle = cr.handle, .fd = -1};
    if (ioctl(drm_fd, DRM_IOCTL_SYNCOBJ_HANDLE_TO_FD, &ex) != 0 || ex.fd < 0) {
        perror("DRM_IOCTL_SYNCOBJ_HANDLE_TO_FD");
        return -1;
    }
    *handle_out = cr.handle;
    return ex.fd;
}

static int syncobj_timeline_signal(int drm_fd, uint32_t handle, uint64_t point) {
    struct drm_syncobj_timeline_array sig = {
        .handles = (uint64_t)(uintptr_t)&handle,
        .points = (uint64_t)(uintptr_t)&point,
        .count_handles = 1,
    };
    return ioctl(drm_fd, DRM_IOCTL_SYNCOBJ_TIMELINE_SIGNAL, &sig);
}

static int syncobj_timeline_wait(int drm_fd, uint32_t handle, uint64_t point, int64_t timeout_ms) {
    int64_t abs_ns = 0;
    if (timeout_ms > 0) {
        struct timespec ts;
        clock_gettime(CLOCK_MONOTONIC, &ts);
        abs_ns = (int64_t)ts.tv_sec * 1000000000LL + ts.tv_nsec + timeout_ms * 1000000LL;
    }
    struct drm_syncobj_timeline_wait w = {
        .handles = (uint64_t)(uintptr_t)&handle,
        .points = (uint64_t)(uintptr_t)&point,
        .timeout_nsec = abs_ns,
        .count_handles = 1,
        .flags = DRM_SYNCOBJ_WAIT_FLAGS_WAIT_FOR_SUBMIT,
    };
    return ioctl(drm_fd, DRM_IOCTL_SYNCOBJ_TIMELINE_WAIT, &w);
}

static int run_explicit_sync(const char *drm_node, int hold) {
    if (!syncobj_manager) {
        fprintf(stderr, "wp_linux_drm_syncobj_manager_v1 global missing\n");
        return 1;
    }
    say("syncobj version=%u", syncobj_version);

    int drm_fd = open(drm_node, O_RDWR | O_CLOEXEC);
    if (drm_fd < 0) {
        perror("open drm_node");
        return 1;
    }
    uint32_t acq_handle = 0, rel_handle = 0;
    int acq_fd = syncobj_create_and_export(drm_fd, &acq_handle);
    int rel_fd = syncobj_create_and_export(drm_fd, &rel_handle);
    if (acq_fd < 0 || rel_fd < 0) {
        if (acq_fd >= 0) close(acq_fd);
        if (rel_fd >= 0) close(rel_fd);
        close(drm_fd);
        return 1;
    }
    struct wp_linux_drm_syncobj_timeline_v1 *acq_tl =
        wp_linux_drm_syncobj_manager_v1_import_timeline(syncobj_manager, acq_fd);
    struct wp_linux_drm_syncobj_timeline_v1 *rel_tl =
        wp_linux_drm_syncobj_manager_v1_import_timeline(syncobj_manager, rel_fd);
    close(acq_fd);
    close(rel_fd);

    xdg_wm_base_add_listener(wm_base, &wm_listener, NULL);
    struct wl_surface *s = wl_compositor_create_surface(compositor);
    struct wp_linux_drm_syncobj_surface_v1 *sync_surf =
        wp_linux_drm_syncobj_manager_v1_get_surface(syncobj_manager, s);
    struct xdg_surface *xs = xdg_wm_base_get_xdg_surface(wm_base, s);
    xdg_surface_add_listener(xs, &xdg_surface_listener, NULL);
    struct xdg_toplevel *t = xdg_surface_get_toplevel(xs);
    xdg_toplevel_add_listener(t, &toplevel_listener, NULL);
    wait_configure(s);

    // Commit 1: unsignaled acquire point 1 (wait-before-signal).
    struct wl_buffer *buf1 = make_buffer(200, 150, 0xff40a040);
    sync_frame_done = 0;
    struct wl_callback *cb1 = wl_surface_frame(s);
    wl_callback_add_listener(cb1, &sync_cb_listener, NULL);
    wl_surface_attach(s, buf1, 0, 0);
    wp_linux_drm_syncobj_surface_v1_set_acquire_point(sync_surf, acq_tl, 0, 1);
    wp_linux_drm_syncobj_surface_v1_set_release_point(sync_surf, rel_tl, 0, 1);
    wl_surface_commit(s);
    if (wl_display_roundtrip(display) < 0) {
        fprintf(stderr, "commit 1 roundtrip failed\n");
        return 1;
    }
    if (syncobj_timeline_wait(drm_fd, rel_handle, 1, 0) == 0) {
        fprintf(stderr, "release point 1 signaled prematurely\n");
        return 1;
    }

    // Materialize/signal acquire point 1 so Biome unlocks and presents commit 1.
    if (syncobj_timeline_signal(drm_fd, acq_handle, 1) != 0) {
        perror("signal acq 1");
        return 1;
    }
    while (!sync_frame_done) {
        if (wl_display_dispatch(display) < 0) return 1;
    }
    say("commit1 presented");

    // Commit 2: pre-signaled acquire point 2 replaces buf1 and must signal release point 1.
    if (syncobj_timeline_signal(drm_fd, acq_handle, 2) != 0) {
        perror("signal acq 2");
        return 1;
    }
    struct wl_buffer *buf2 = make_buffer(200, 150, 0xff4040a0);
    sync_frame_done = 0;
    struct wl_callback *cb2 = wl_surface_frame(s);
    wl_callback_add_listener(cb2, &sync_cb_listener, NULL);
    wl_surface_attach(s, buf2, 0, 0);
    wl_surface_damage(s, 0, 0, 200, 150);
    wp_linux_drm_syncobj_surface_v1_set_acquire_point(sync_surf, acq_tl, 0, 2);
    wp_linux_drm_syncobj_surface_v1_set_release_point(sync_surf, rel_tl, 0, 2);
    wl_surface_commit(s);
    while (!sync_frame_done) {
        if (wl_display_dispatch(display) < 0) return 1;
    }
    if (syncobj_timeline_wait(drm_fd, rel_handle, 1, 2000) != 0) {
        perror("wait rel 1");
        return 1;
    }
    say("release1 signaled");

    if (hold) {
        say("holding");
        while (wl_display_dispatch(display) != -1) {
        }
    }
    close(drm_fd);
    return 0;
}

static int run_fence_gate(const char *drm_node) {
    if (!syncobj_manager) {
        fprintf(stderr, "wp_linux_drm_syncobj_manager_v1 global missing\n");
        return 1;
    }
    int drm_fd = open(drm_node, O_RDWR | O_CLOEXEC);
    if (drm_fd < 0) {
        perror("open drm_node");
        return 1;
    }
    uint32_t acq_handle = 0, acq2_handle = 0, rel_handle = 0;
    int acq_fd = syncobj_create_and_export(drm_fd, &acq_handle);
    int acq2_fd = syncobj_create_and_export(drm_fd, &acq2_handle);
    int rel_fd = syncobj_create_and_export(drm_fd, &rel_handle);
    if (acq_fd < 0 || acq2_fd < 0 || rel_fd < 0) {
        if (acq_fd >= 0) close(acq_fd);
        if (acq2_fd >= 0) close(acq2_fd);
        if (rel_fd >= 0) close(rel_fd);
        close(drm_fd);
        return 1;
    }
    struct wp_linux_drm_syncobj_timeline_v1 *acq_tl =
        wp_linux_drm_syncobj_manager_v1_import_timeline(syncobj_manager, acq_fd);
    struct wp_linux_drm_syncobj_timeline_v1 *acq2_tl =
        wp_linux_drm_syncobj_manager_v1_import_timeline(syncobj_manager, acq2_fd);
    struct wp_linux_drm_syncobj_timeline_v1 *rel_tl =
        wp_linux_drm_syncobj_manager_v1_import_timeline(syncobj_manager, rel_fd);
    close(acq_fd);
    close(acq2_fd);
    close(rel_fd);

    xdg_wm_base_add_listener(wm_base, &wm_listener, NULL);
    struct wl_surface *s = wl_compositor_create_surface(compositor);
    struct wp_linux_drm_syncobj_surface_v1 *sync_surf =
        wp_linux_drm_syncobj_manager_v1_get_surface(syncobj_manager, s);
    struct xdg_surface *xs = xdg_wm_base_get_xdg_surface(wm_base, s);
    xdg_surface_add_listener(xs, &xdg_surface_listener, NULL);
    struct xdg_toplevel *t = xdg_surface_get_toplevel(xs);
    xdg_toplevel_add_listener(t, &toplevel_listener, NULL);
    wait_configure(s);
    say("fence-ready");

    char line[256];
    int color_idx = 0;
    while (fgets(line, sizeof line, stdin)) {
        uint64_t acq_pt = 0, rel_pt = 0;
        char extra[32] = "";
        if (sscanf(line, "commit2 %" SCNu64 " %" SCNu64, &acq_pt, &rel_pt) == 2) {
            struct wl_buffer *buf = make_buffer(200, 150, 0xff204060u + (uint32_t)(color_idx++ * 0x101010));
            sync_frame_done = 0;
            struct wl_callback *cb = wl_surface_frame(s);
            wl_callback_add_listener(cb, &sync_cb_listener, NULL);
            wl_surface_attach(s, buf, 0, 0);
            wl_surface_damage(s, 0, 0, 200, 150);
            wp_linux_drm_syncobj_surface_v1_set_acquire_point(
                sync_surf, acq2_tl, (uint32_t)(acq_pt >> 32), (uint32_t)acq_pt);
            wp_linux_drm_syncobj_surface_v1_set_release_point(
                sync_surf, rel_tl, (uint32_t)(rel_pt >> 32), (uint32_t)rel_pt);
            wl_surface_commit(s);
            if (wl_display_roundtrip(display) < 0) return 1;
            say("committed2 %" PRIu64, acq_pt);
        } else if (sscanf(line, "commit %" SCNu64 " %" SCNu64 " %31s", &acq_pt, &rel_pt, extra) >= 2) {
            if (!strcmp(extra, "signal")) {
                if (syncobj_timeline_signal(drm_fd, acq_handle, acq_pt) != 0) {
                    perror("signal acq");
                    return 1;
                }
            }
            struct wl_buffer *buf = make_buffer(200, 150, 0xff204060u + (uint32_t)(color_idx++ * 0x101010));
            sync_frame_done = 0;
            struct wl_callback *cb = wl_surface_frame(s);
            wl_callback_add_listener(cb, &sync_cb_listener, NULL);
            wl_surface_attach(s, buf, 0, 0);
            wl_surface_damage(s, 0, 0, 200, 150);
            wp_linux_drm_syncobj_surface_v1_set_acquire_point(
                sync_surf, acq_tl, (uint32_t)(acq_pt >> 32), (uint32_t)acq_pt);
            wp_linux_drm_syncobj_surface_v1_set_release_point(
                sync_surf, rel_tl, (uint32_t)(rel_pt >> 32), (uint32_t)rel_pt);
            wl_surface_commit(s);
            if (wl_display_roundtrip(display) < 0) return 1;
            say("committed %" PRIu64, acq_pt);
        } else if (sscanf(line, "signal2 %" SCNu64, &acq_pt) == 1) {
            if (syncobj_timeline_signal(drm_fd, acq2_handle, acq_pt) != 0) {
                perror("signal acq2");
                return 1;
            }
            say("signaled2 %" PRIu64, acq_pt);
        } else if (sscanf(line, "signal %" SCNu64, &acq_pt) == 1) {
            if (syncobj_timeline_signal(drm_fd, acq_handle, acq_pt) != 0) {
                perror("signal acq");
                return 1;
            }
            say("signaled %" PRIu64, acq_pt);
        } else if (!strncmp(line, "wait-frame", 10)) {
            while (!sync_frame_done) {
                if (wl_display_dispatch(display) < 0) return 1;
            }
            say("frame-done");
        } else if (!strncmp(line, "check-not-done", 14)) {
            if (wl_display_roundtrip(display) < 0) return 1;
            say("%s", sync_frame_done ? "unexpected-frame-done" : "still-pending");
        } else if (sscanf(line, "check-rel-unsignaled %" SCNu64, &rel_pt) == 1) {
            int signaled = syncobj_timeline_wait(drm_fd, rel_handle, rel_pt, 0) == 0;
            say("%s %" PRIu64, signaled ? "rel-premature" : "rel-unsignaled", rel_pt);
        } else if (sscanf(line, "wait-rel %" SCNu64, &rel_pt) == 1) {
            if (syncobj_timeline_wait(drm_fd, rel_handle, rel_pt, 2000) != 0) {
                perror("wait-rel");
                return 1;
            }
            say("rel-signaled %" PRIu64, rel_pt);
        } else if (!strncmp(line, "quit", 4)) {
            break;
        }
    }

    wp_linux_drm_syncobj_surface_v1_destroy(sync_surf);
    xdg_toplevel_destroy(t);
    xdg_surface_destroy(xs);
    wl_surface_destroy(s);
    wp_linux_drm_syncobj_timeline_v1_destroy(acq_tl);
    wp_linux_drm_syncobj_timeline_v1_destroy(acq2_tl);
    wp_linux_drm_syncobj_timeline_v1_destroy(rel_tl);
    wl_display_roundtrip(display);
    close(drm_fd);
    say("fence-quit");
    return 0;
}

static int run_vkey(uint32_t keycode, int hold) {
    if (!vk_manager || !seat) {
        fprintf(stderr, "virtual-keyboard global missing\n");
        return 1;
    }
    static const char keymap[] =
        "xkb_keymap {\n"
        "xkb_keycodes { <AC01> = 38; };\n"
        "xkb_types { type \"ONE_LEVEL\" { modifiers = none; }; };\n"
        "xkb_compatibility { interpret Any { action = NoAction(); }; };\n"
        "xkb_symbols { key <AC01> { [ a ] }; };\n"
        "};\n";
    int fd = memfd_create("vkeymap", MFD_CLOEXEC);
    if (fd < 0 || write(fd, keymap, sizeof(keymap)) != (ssize_t)sizeof(keymap)) {
        return 2;
    }
    struct zwp_virtual_keyboard_v1 *vk = zwp_virtual_keyboard_manager_v1_create_virtual_keyboard(vk_manager, seat);
    zwp_virtual_keyboard_v1_keymap(vk, WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1, fd, sizeof(keymap));
    close(fd);
    // Let other clients bind wl_keyboard after WL_SEAT_CAPABILITY_KEYBOARD is advertised.
    wl_display_roundtrip(display);
    usleep(50000);
    zwp_virtual_keyboard_v1_modifiers(vk, 0, 0, 0, 0);
    zwp_virtual_keyboard_v1_key(vk, 1, keycode, WL_KEYBOARD_KEY_STATE_PRESSED);
    zwp_virtual_keyboard_v1_key(vk, 2, keycode, WL_KEYBOARD_KEY_STATE_RELEASED);
    wl_display_roundtrip(display);
    say("vkey-done");
    if (hold) {
        while (wl_display_dispatch(display) != -1) {
        }
    }
    zwp_virtual_keyboard_v1_destroy(vk);
    wl_display_roundtrip(display);
    return 0;
}

static const char chord_keymap[] =
    "xkb_keymap {\n"
    "xkb_keycodes { <ESC> = 9; <AE01> = 10; <AE02> = 11; <AE03> = 12; <AE04> = 13; <AE05> = 14; <TAB> = 23; <LCTL> = 37; <AC08> = 45; <LALT> = 64; <SPCE> = 65; <FK01> = 67; <FK04> = 70; <UP> = 111; <LEFT> = 113; <RGHT> = 114; <DOWN> = 116; <LWIN> = 133; };\n"
    "xkb_types {\n"
    "  type \"ONE_LEVEL\" { modifiers = none; };\n"
    "  type \"CTRL+ALT\" { modifiers = Control+Mod1; map[Control+Mod1] = Level2; };\n"
    "};\n"
    "xkb_compatibility { interpret Any { action = NoAction(); }; };\n"
    "xkb_symbols {\n"
    "  key <ESC> { [ Escape ] };\n"
    "  key <AE01> { [ 1 ] };\n"
    "  key <AE02> { [ 2 ] };\n"
    "  key <AE03> { [ 3 ] };\n"
    "  key <AE04> { [ 4 ] };\n"
    "  key <AE05> { [ 5 ] };\n"
    "  key <TAB> { [ Tab ] };\n"
    "  key <LCTL> { [ Control_L ] };\n"
    "  key <AC08> { [ k ] };\n"
    "  key <LALT> { [ Alt_L ] };\n"
    "  key <FK01> { type = \"CTRL+ALT\", [ F1, XF86Switch_VT_1 ] };\n"
    "  key <LWIN> { [ Super_L ] };\n"
    "  key <SPCE> { [ space ] };\n"
    "  key <FK04> { [ F4 ] };\n"
    "  key <UP> { [ Up ] };\n"
    "  key <LEFT> { [ Left ] };\n"
    "  key <RGHT> { [ Right ] };\n"
    "  key <DOWN> { [ Down ] };\n"
    "  modifier_map Control { <LCTL> };\n"
    "  modifier_map Mod1 { <LALT> };\n"
    "  modifier_map Mod4 { <LWIN> };\n"
    "};\n"
    "};\n";

static struct zwp_virtual_keyboard_v1 *create_chord_keyboard(void) {
    int fd = memfd_create("vkeymap", MFD_CLOEXEC);
    if (fd < 0 || write(fd, chord_keymap, sizeof(chord_keymap)) != (ssize_t)sizeof(chord_keymap)) {
        exit(2);
    }
    struct zwp_virtual_keyboard_v1 *vk = zwp_virtual_keyboard_manager_v1_create_virtual_keyboard(vk_manager, seat);
    zwp_virtual_keyboard_v1_keymap(vk, WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1, fd, sizeof(chord_keymap));
    close(fd);
    wl_display_roundtrip(display);
    usleep(50000);
    return vk;
}

static int run_super_drag(const char *which) {
    if (!vk_manager || !vp_manager || !seat) {
        fprintf(stderr, "virtual input globals missing\n");
        return 1;
    }
    const uint32_t button = !strcmp(which, "right") ? 273 : 272;
    struct zwp_virtual_keyboard_v1 *vk = create_chord_keyboard();
    struct zwlr_virtual_pointer_v1 *vp = zwlr_virtual_pointer_manager_v1_create_virtual_pointer(vp_manager, seat);
    zwlr_virtual_pointer_v1_motion_absolute(vp, 1, 510, 510, 1000, 1000);
    zwlr_virtual_pointer_v1_frame(vp);
    zwp_virtual_keyboard_v1_key(vk, 1, 125, WL_KEYBOARD_KEY_STATE_PRESSED);
    zwp_virtual_keyboard_v1_modifiers(vk, 64, 0, 0, 0);
    zwlr_virtual_pointer_v1_button(vp, 2, button, WL_POINTER_BUTTON_STATE_PRESSED);
    zwlr_virtual_pointer_v1_frame(vp);
    zwlr_virtual_pointer_v1_motion(vp, 3, wl_fixed_from_int(100), wl_fixed_from_int(50));
    zwlr_virtual_pointer_v1_frame(vp);
    zwlr_virtual_pointer_v1_button(vp, 4, button, WL_POINTER_BUTTON_STATE_RELEASED);
    zwlr_virtual_pointer_v1_frame(vp);
    zwp_virtual_keyboard_v1_key(vk, 5, 125, WL_KEYBOARD_KEY_STATE_RELEASED);
    zwp_virtual_keyboard_v1_modifiers(vk, 0, 0, 0, 0);
    wl_display_roundtrip(display);
    zwlr_virtual_pointer_v1_destroy(vp);
    zwp_virtual_keyboard_v1_destroy(vk);
    wl_display_roundtrip(display);
    return 0;
}

static int run_snap_drag(uint32_t button, uint32_t x0, uint32_t y0, uint32_t x1, uint32_t y1, int dwell_ms) {
    if (!vk_manager || !vp_manager || !seat) {
        fprintf(stderr, "virtual input globals missing\n");
        return 1;
    }
    struct zwp_virtual_keyboard_v1 *vk = create_chord_keyboard();
    struct zwlr_virtual_pointer_v1 *vp = zwlr_virtual_pointer_manager_v1_create_virtual_pointer(vp_manager, seat);
    zwlr_virtual_pointer_v1_motion_absolute(vp, 1, x0, y0, 1280, 720);
    zwlr_virtual_pointer_v1_frame(vp);
    zwp_virtual_keyboard_v1_key(vk, 1, 125, WL_KEYBOARD_KEY_STATE_PRESSED);
    zwp_virtual_keyboard_v1_modifiers(vk, 64, 0, 0, 0);
    zwlr_virtual_pointer_v1_button(vp, 2, button, WL_POINTER_BUTTON_STATE_PRESSED);
    zwlr_virtual_pointer_v1_frame(vp);
    zwlr_virtual_pointer_v1_motion_absolute(vp, 3, x1, y1, 1280, 720);
    zwlr_virtual_pointer_v1_frame(vp);
    wl_display_roundtrip(display);
    if (dwell_ms > 0) {
        usleep((useconds_t)dwell_ms * 1000);
    }
    zwlr_virtual_pointer_v1_button(vp, 4, button, WL_POINTER_BUTTON_STATE_RELEASED);
    zwlr_virtual_pointer_v1_frame(vp);
    zwp_virtual_keyboard_v1_key(vk, 5, 125, WL_KEYBOARD_KEY_STATE_RELEASED);
    zwp_virtual_keyboard_v1_modifiers(vk, 0, 0, 0, 0);
    wl_display_roundtrip(display);
    zwlr_virtual_pointer_v1_destroy(vp);
    zwp_virtual_keyboard_v1_destroy(vk);
    wl_display_roundtrip(display);
    return 0;
}

static int run_vchord(const char *chord) {
    if (!vk_manager || !seat) {
        fprintf(stderr, "virtual-keyboard global missing\n");
        return 1;
    }
    uint32_t keycode = 0;
    uint32_t mods = 12; // WLR_MODIFIER_CTRL (4) | WLR_MODIFIER_ALT (8)
    uint32_t then = 0;  // second key pressed while still holding mods
    int hold = 0;       // keep mods down until stdin closes
    int release_mods_first = 0; // Alt up while the key is still down (quick Alt+Tab)
    int bare_mod_tap = 0;       // lone modifier press + release (e.g. Super_L)
    if (!strcmp(chord, "alt-tab-hold")) {
        keycode = 15; // KEY_TAB
        mods = 8;
        hold = 1;
    } else if (!strcmp(chord, "alt-tab-esc")) {
        keycode = 15; // KEY_TAB
        then = 1;     // KEY_ESC
        mods = 8;
    } else if (!strcmp(chord, "alt-tab-quick")) {
        keycode = 15; // KEY_TAB
        mods = 8;
        release_mods_first = 1;
    } else if (!strcmp(chord, "ctrl-alt-2")) {
        keycode = 3; // KEY_2
    } else if (!strcmp(chord, "ctrl-alt-f1")) {
        keycode = 59; // KEY_F1
    } else if (!strcmp(chord, "ctrl-alt-k")) {
        keycode = 37; // KEY_K
    } else if (!strcmp(chord, "alt-tab")) {
        keycode = 15; // KEY_TAB
        mods = 8; // WLR_MODIFIER_ALT
    } else if (!strcmp(chord, "logo-up")) {
        keycode = 103;
        mods = 64;
    } else if (!strcmp(chord, "logo-down")) {
        keycode = 108;
        mods = 64;
    } else if (!strcmp(chord, "logo-left")) {
        keycode = 105;
        mods = 64;
    } else if (!strcmp(chord, "logo-right")) {
        keycode = 106;
        mods = 64;
    } else if (!strcmp(chord, "logo-1")) {
        keycode = 2; // KEY_1
        mods = 64;
    } else if (!strcmp(chord, "logo-2")) {
        keycode = 3; // KEY_2
        mods = 64;
    } else if (!strcmp(chord, "logo-3")) {
        keycode = 4; // KEY_3
        mods = 64;
    } else if (!strcmp(chord, "logo-4")) {
        keycode = 5; // KEY_4
        mods = 64;
    } else if (!strcmp(chord, "logo-5")) {
        keycode = 6; // KEY_5
        mods = 64;
    } else if (!strcmp(chord, "alt-f4")) {
        keycode = 62;
        mods = 8;
    } else if (!strcmp(chord, "alt-space")) {
        keycode = 57;
        mods = 8;
    } else if (!strcmp(chord, "logo-tap")) {
        keycode = 125; // KEY_LEFTMETA
        mods = 64; // WLR_MODIFIER_LOGO
        bare_mod_tap = 1;
    } else {
        fprintf(stderr, "unknown chord %s\n", chord);
        return 2;
    }
    struct zwp_virtual_keyboard_v1 *vk = create_chord_keyboard();
    if (bare_mod_tap) {
        zwp_virtual_keyboard_v1_modifiers(vk, 0, 0, 0, 0);
        zwp_virtual_keyboard_v1_key(vk, 1, keycode, WL_KEYBOARD_KEY_STATE_PRESSED);
        zwp_virtual_keyboard_v1_modifiers(vk, mods, 0, 0, 0);
        zwp_virtual_keyboard_v1_key(vk, 2, keycode, WL_KEYBOARD_KEY_STATE_RELEASED);
        zwp_virtual_keyboard_v1_modifiers(vk, 0, 0, 0, 0);
    } else {
        zwp_virtual_keyboard_v1_modifiers(vk, mods, 0, 0, 0);
        zwp_virtual_keyboard_v1_key(vk, 1, keycode, WL_KEYBOARD_KEY_STATE_PRESSED);
        if (release_mods_first) {
            zwp_virtual_keyboard_v1_modifiers(vk, 0, 0, 0, 0);
            // Repeat press while the key is still down after modifiers came up.
            zwp_virtual_keyboard_v1_key(vk, 2, keycode, WL_KEYBOARD_KEY_STATE_PRESSED);
        }
        zwp_virtual_keyboard_v1_key(vk, 3, keycode, WL_KEYBOARD_KEY_STATE_RELEASED);
        if (then) {
            zwp_virtual_keyboard_v1_key(vk, 4, then, WL_KEYBOARD_KEY_STATE_PRESSED);
            zwp_virtual_keyboard_v1_key(vk, 5, then, WL_KEYBOARD_KEY_STATE_RELEASED);
        }
        if (hold) {
            char c;
            wl_display_roundtrip(display);
            while (read(STDIN_FILENO, &c, 1) > 0) {
            }
        }
        if (!release_mods_first) {
            zwp_virtual_keyboard_v1_modifiers(vk, 0, 0, 0, 0);
        }
    }
    wl_display_roundtrip(display);
    zwp_virtual_keyboard_v1_destroy(vk);
    wl_display_roundtrip(display);
    say("vchord-done %s", chord);
    return 0;
}

static int run_vptr(const char *output_name, int hold, int press_hold) {
    if (!vp_manager) {
        fprintf(stderr, "virtual-pointer global missing\n");
        return 1;
    }
    struct wl_output *target = NULL;
    if (output_name && strcmp(output_name, "-") != 0) {
        for (int i = 0; i < MAX_OUTPUTS; i++) {
            if (outputs[i].wl && !strcmp(outputs[i].name, output_name)) {
                target = outputs[i].wl;
                break;
            }
        }
        if (!target) {
            fprintf(stderr, "output %s not found\n", output_name);
            return 1;
        }
        snprintf(active_vptr_output, sizeof active_vptr_output, "%s", output_name);
    }
    struct zwlr_virtual_pointer_v1 *vp = target
        ? zwlr_virtual_pointer_manager_v1_create_virtual_pointer_with_output(vp_manager, seat, target)
        : zwlr_virtual_pointer_manager_v1_create_virtual_pointer(vp_manager, seat);
    active_vptr = vp;
    zwlr_virtual_pointer_v1_motion_absolute(vp, 1, 500, 500, 1000, 1000);
    zwlr_virtual_pointer_v1_frame(vp);
    if (press_hold) {
        zwlr_virtual_pointer_v1_button(vp, 2, 272 /* BTN_LEFT */, WL_POINTER_BUTTON_STATE_PRESSED);
        zwlr_virtual_pointer_v1_frame(vp);
        wl_display_roundtrip(display);
        say("vptr-pressed");
        while (wl_display_dispatch(display) != -1) {
        }
        zwlr_virtual_pointer_v1_destroy(vp);
        return 0;
    }
    zwlr_virtual_pointer_v1_motion(vp, 2, wl_fixed_from_int(5), wl_fixed_from_int(5));
    zwlr_virtual_pointer_v1_frame(vp);
    zwlr_virtual_pointer_v1_button(vp, 3, 272 /* BTN_LEFT */, WL_POINTER_BUTTON_STATE_PRESSED);
    zwlr_virtual_pointer_v1_frame(vp);
    zwlr_virtual_pointer_v1_button(vp, 4, 272 /* BTN_LEFT */, WL_POINTER_BUTTON_STATE_RELEASED);
    zwlr_virtual_pointer_v1_frame(vp);
    zwlr_virtual_pointer_v1_axis_source(vp, WL_POINTER_AXIS_SOURCE_WHEEL);
    zwlr_virtual_pointer_v1_axis_discrete(vp, 5, WL_POINTER_AXIS_VERTICAL_SCROLL, wl_fixed_from_int(15), 1);
    zwlr_virtual_pointer_v1_frame(vp);
    wl_display_roundtrip(display);
    say("vptr-done");
    if (hold) {
        while (wl_display_dispatch(display) != -1) {
        }
    }
    zwlr_virtual_pointer_v1_destroy(vp);
    wl_display_roundtrip(display);
    return 0;
}

// ---- ext-data-control-v1 ----
struct dc_offer {
    struct ext_data_control_offer_v1 *offer;
    int has_text;
};

static const char dc_mime[] = "text/plain;charset=utf-8";
static struct dc_offer *dc_cur_sel;
static struct dc_offer *dc_cur_prim;

static void dc_offer_mime(void *d, struct ext_data_control_offer_v1 *offer, const char *mime) {
    (void)offer;
    struct dc_offer *o = d;
    if (!strcmp(mime, dc_mime)) o->has_text = 1;
}
static const struct ext_data_control_offer_v1_listener dc_offer_listener = {dc_offer_mime};

static void dc_read_offer(const char *kind, struct ext_data_control_offer_v1 *offer, struct dc_offer **slot) {
    if (*slot) {
        ext_data_control_offer_v1_destroy((*slot)->offer);
        free(*slot);
        *slot = NULL;
    }
    if (!offer) {
        say("%s null", kind);
        return;
    }
    struct dc_offer *o = ext_data_control_offer_v1_get_user_data(offer);
    *slot = o;
    if (!o || !o->has_text) {
        say("%s no-text", kind);
        return;
    }
    int p[2];
    if (pipe2(p, O_CLOEXEC) < 0) exit(2);
    ext_data_control_offer_v1_receive(offer, dc_mime, p[1]);
    close(p[1]);
    wl_display_flush(display);
    char buf[256];
    size_t len = 0;
    while (len + 1 < sizeof buf) {
        ssize_t n = read(p[0], buf + len, sizeof buf - 1 - len);
        if (n < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (n == 0) break;
        len += (size_t)n;
    }
    close(p[0]);
    buf[len] = '\0';
    say("%s %s", kind, buf);
}

static void dc_dev_data_offer(void *d, struct ext_data_control_device_v1 *dev,
                              struct ext_data_control_offer_v1 *offer) {
    (void)d; (void)dev;
    struct dc_offer *o = calloc(1, sizeof *o);
    o->offer = offer;
    ext_data_control_offer_v1_add_listener(offer, &dc_offer_listener, o);
}
static void dc_dev_selection(void *d, struct ext_data_control_device_v1 *dev,
                             struct ext_data_control_offer_v1 *offer) {
    (void)d; (void)dev;
    dc_read_offer("selection", offer, &dc_cur_sel);
}
static void dc_dev_finished(void *d, struct ext_data_control_device_v1 *dev) {
    (void)d; (void)dev;
    say("finished");
}
static void dc_dev_primary(void *d, struct ext_data_control_device_v1 *dev,
                           struct ext_data_control_offer_v1 *offer) {
    (void)d; (void)dev;
    dc_read_offer("primary", offer, &dc_cur_prim);
}
static const struct ext_data_control_device_v1_listener dc_dev_listener = {
    dc_dev_data_offer, dc_dev_selection, dc_dev_finished, dc_dev_primary,
};

static int run_dc_watch(void) {
    if (!ext_dc_manager || !seat) {
        fprintf(stderr, "ext-data-control global missing\n");
        return 1;
    }
    say("globals ext=%u wlr=%u", ext_dc_version, wlr_dc_version);
    struct ext_data_control_device_v1 *dev = ext_data_control_manager_v1_get_data_device(ext_dc_manager, seat);
    ext_data_control_device_v1_add_listener(dev, &dc_dev_listener, NULL);
    wl_display_roundtrip(display);
    say("watching");
    while (wl_display_dispatch(display) != -1) {
    }
    return 0;
}

static int dc_cancelled;
static void dc_src_send(void *d, struct ext_data_control_source_v1 *src, const char *mime, int32_t fd) {
    (void)src;
    const char *text = d;
    size_t len = strlen(text), off = 0;
    while (off < len) {
        ssize_t n = write(fd, text + off, len - off);
        if (n < 0) {
            if (errno == EINTR) continue;
            break;
        }
        off += (size_t)n;
    }
    close(fd);
    say("sent %s", mime);
}
static void dc_src_cancelled(void *d, struct ext_data_control_source_v1 *src) {
    (void)d;
    ext_data_control_source_v1_destroy(src);
    dc_cancelled = 1;
    say("cancelled");
}
static const struct ext_data_control_source_v1_listener dc_src_listener = {dc_src_send, dc_src_cancelled};

static int run_dc_set(const char *kind, const char *text) {
    if (!ext_dc_manager || !seat) {
        fprintf(stderr, "ext-data-control global missing\n");
        return 1;
    }
    int primary = !strcmp(kind, "primary");
    struct ext_data_control_device_v1 *dev = ext_data_control_manager_v1_get_data_device(ext_dc_manager, seat);
    if (!strcmp(text, "clear")) {
        if (primary) {
            ext_data_control_device_v1_set_primary_selection(dev, NULL);
        } else {
            ext_data_control_device_v1_set_selection(dev, NULL);
        }
        wl_display_roundtrip(display);
        say("cleared");
        return 0;
    }
    struct ext_data_control_source_v1 *src = ext_data_control_manager_v1_create_data_source(ext_dc_manager);
    ext_data_control_source_v1_add_listener(src, &dc_src_listener, (void *)text);
    ext_data_control_source_v1_offer(src, dc_mime);
    if (primary) {
        ext_data_control_device_v1_set_primary_selection(dev, src);
    } else {
        ext_data_control_device_v1_set_selection(dev, src);
    }
    wl_display_roundtrip(display);
    say("serving");
    while (!dc_cancelled && wl_display_dispatch(display) != -1) {
    }
    return 0;
}

// ---- security-context-v1 ----
static void post_dumpable_global(void *d, struct wl_registry *r, uint32_t name, const char *iface, uint32_t v) {
    (void)d; (void)v;
    if (!strcmp(iface, ext_session_lock_manager_v1_interface.name)) {
        struct ext_session_lock_manager_v1 *m =
            wl_registry_bind(r, name, &ext_session_lock_manager_v1_interface, 1);
        ext_session_lock_manager_v1_destroy(m);
        post_dumpable_saw_lock = 1;
    }
}
static void post_dumpable_remove(void *d, struct wl_registry *r, uint32_t name) {
    (void)d; (void)r; (void)name;
}
static const struct wl_registry_listener post_dumpable_listener = {post_dumpable_global, post_dumpable_remove};

static int run_sec_ctx(const char *sock_path) {
    if (!sec_ctx_manager) {
        fprintf(stderr, "wp_security_context_manager_v1 global missing\n");
        return 1;
    }
    int lfd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (lfd < 0) return 2;
    struct sockaddr_un addr;
    memset(&addr, 0, sizeof addr);
    addr.sun_family = AF_UNIX;
    if (strlen(sock_path) >= sizeof addr.sun_path) return 2;
    strcpy(addr.sun_path, sock_path);
    unlink(sock_path);
    if (bind(lfd, (struct sockaddr *)&addr, sizeof addr) != 0 || listen(lfd, 8) != 0) {
        perror("bind/listen");
        close(lfd);
        return 2;
    }
    int close_pipe[2];
    if (pipe2(close_pipe, O_CLOEXEC) != 0) {
        close(lfd);
        return 2;
    }
    struct wp_security_context_v1 *ctx =
        wp_security_context_manager_v1_create_listener(sec_ctx_manager, lfd, close_pipe[0]);
    wp_security_context_v1_set_sandbox_engine(ctx, "org.flatpak");
    wp_security_context_v1_set_app_id(ctx, "org.example.SandboxedTest");
    wp_security_context_v1_set_instance_id(ctx, "test-1");
    wp_security_context_v1_commit(ctx);
    wp_security_context_v1_destroy(ctx);
    close(lfd);
    close(close_pipe[0]);
    if (wl_display_roundtrip(display) < 0) {
        close(close_pipe[1]);
        return 1;
    }
    say("listening");
    while (wl_display_dispatch(display) != -1) {
    }
    close(close_pipe[1]);
    return 0;
}

// ---- ext-image-copy-capture (foreign-toplevel) ----
static void ftl_handle_closed(void *d, struct ext_foreign_toplevel_handle_v1 *h) { (void)d; (void)h; }
static void ftl_handle_done(void *d, struct ext_foreign_toplevel_handle_v1 *h) { (void)d; (void)h; }
static void ftl_handle_title(void *d, struct ext_foreign_toplevel_handle_v1 *h, const char *t) { (void)d; (void)h; (void)t; }
static void ftl_handle_app_id(void *d, struct ext_foreign_toplevel_handle_v1 *h, const char *a) { (void)d; (void)h; (void)a; }
static void ftl_handle_id(void *d, struct ext_foreign_toplevel_handle_v1 *h, const char *id) { (void)d; (void)h; (void)id; }
static const struct ext_foreign_toplevel_handle_v1_listener ftl_handle_listener = {
    ftl_handle_closed, ftl_handle_done, ftl_handle_title, ftl_handle_app_id, ftl_handle_id,
};

static void ftl_list_toplevel(void *d, struct ext_foreign_toplevel_list_v1 *l,
                              struct ext_foreign_toplevel_handle_v1 *h) {
    (void)d; (void)l;
    ext_foreign_toplevel_handle_v1_add_listener(h, &ftl_handle_listener, NULL);
    if (!cap_toplevel) {
        cap_toplevel = h;
    }
}
static void ftl_list_finished(void *d, struct ext_foreign_toplevel_list_v1 *l) { (void)d; (void)l; }
static const struct ext_foreign_toplevel_list_v1_listener ftl_list_listener = {ftl_list_toplevel, ftl_list_finished};

struct cap_slot {
    char tag[32];
    struct ext_image_capture_source_v1 *source;
    struct ext_image_copy_capture_session_v1 *session;
};
static struct cap_slot cap_slots[8];
static int ncap_slots;

static void cap_buf_size(void *d, struct ext_image_copy_capture_session_v1 *s, uint32_t w, uint32_t h) {
    (void)d; (void)s; (void)w; (void)h;
}
static void cap_shm_fmt(void *d, struct ext_image_copy_capture_session_v1 *s, uint32_t f) { (void)d; (void)s; (void)f; }
static void cap_dmabuf_dev(void *d, struct ext_image_copy_capture_session_v1 *s, struct wl_array *dev) {
    (void)d; (void)s; (void)dev;
}
static void cap_dmabuf_fmt(void *d, struct ext_image_copy_capture_session_v1 *s, uint32_t f, struct wl_array *m) {
    (void)d; (void)s; (void)f; (void)m;
}
static void cap_done(void *d, struct ext_image_copy_capture_session_v1 *s) {
    (void)s;
    struct cap_slot *slot = d;
    say("capture %s done", slot->tag);
}
static void cap_stopped(void *d, struct ext_image_copy_capture_session_v1 *s) {
    (void)s;
    struct cap_slot *slot = d;
    say("capture %s stopped", slot->tag);
}
static const struct ext_image_copy_capture_session_v1_listener cap_session_listener = {
    cap_buf_size, cap_shm_fmt, cap_dmabuf_dev, cap_dmabuf_fmt, cap_done, cap_stopped,
};

static int run_capture(void) {
    if (!ftl_list || !ftl_cap_mgr || !cap_mgr) {
        fprintf(stderr, "capture globals missing\n");
        return 1;
    }
    while (!cap_toplevel) {
        if (wl_display_dispatch(display) < 0) return 1;
    }
    say("toplevel-ready");
    int wl_fd = wl_display_get_fd(display);
    char line[128];
    size_t used = 0;
    for (;;) {
        while (wl_display_prepare_read(display) != 0) {
            if (wl_display_dispatch_pending(display) < 0) return 1;
        }
        wl_display_flush(display);
        struct pollfd fds[2] = {
            {.fd = wl_fd, .events = POLLIN},
            {.fd = STDIN_FILENO, .events = POLLIN},
        };
        int ret = poll(fds, 2, -1);
        if (ret < 0) {
            wl_display_cancel_read(display);
            if (errno == EINTR) continue;
            return 1;
        }
        if (fds[0].revents & POLLIN) {
            if (wl_display_read_events(display) < 0 || wl_display_dispatch_pending(display) < 0) return 1;
        } else {
            wl_display_cancel_read(display);
        }
        if (fds[1].revents & (POLLIN | POLLHUP)) {
            char ch;
            ssize_t n = read(STDIN_FILENO, &ch, 1);
            if (n <= 0) break;
            if (ch == '\n' || used + 1 >= sizeof line) {
                line[used] = '\0';
                used = 0;
                char cmd[16], a[32], b[32];
                if (sscanf(line, "%15s %31s %31s", cmd, a, b) >= 2 && ncap_slots < 8) {
                    if (!strcmp(cmd, "start")) {
                        struct cap_slot *slot = &cap_slots[ncap_slots++];
                        snprintf(slot->tag, sizeof slot->tag, "%s", a);
                        slot->source = ext_foreign_toplevel_image_capture_source_manager_v1_create_source(
                            ftl_cap_mgr, cap_toplevel);
                        slot->session = ext_image_copy_capture_manager_v1_create_session(cap_mgr, slot->source, 0);
                        ext_image_copy_capture_session_v1_add_listener(slot->session, &cap_session_listener, slot);
                    } else if (!strcmp(cmd, "reuse")) {
                        struct ext_image_capture_source_v1 *old = NULL;
                        for (int i = 0; i < ncap_slots; i++) {
                            if (!strcmp(cap_slots[i].tag, a)) {
                                old = cap_slots[i].source;
                                break;
                            }
                        }
                        if (old) {
                            struct cap_slot *slot = &cap_slots[ncap_slots++];
                            snprintf(slot->tag, sizeof slot->tag, "%s", b);
                            slot->source = old;
                            slot->session = ext_image_copy_capture_manager_v1_create_session(cap_mgr, old, 0);
                            ext_image_copy_capture_session_v1_add_listener(slot->session, &cap_session_listener, slot);
                        }
                    }
                } else if (!strcmp(line, "quit")) {
                    break;
                }
            } else {
                line[used++] = ch;
            }
        }
    }
    return 0;
}

static int run_color_repr(int hold) {
    if (!color_repr_mgr || !color_repr_done) {
        fprintf(stderr, "wp_color_representation_manager_v1 missing or incomplete\n");
        return 1;
    }
    say("compositor version=%u", compositor_version);
    say("color-repr version=%u", color_repr_version);
    if (!color_repr_saw_premult || !color_repr_saw_identity_full) {
        fprintf(stderr, "color-repr missing baseline alpha/coeffs support\n");
        return 1;
    }

    xdg_wm_base_add_listener(wm_base, &wm_listener, NULL);
    struct wl_surface *s = wl_compositor_create_surface(compositor);
    wl_surface_add_listener(s, &surface_listener, NULL);
    window_surface = s;
    struct xdg_surface *xs = xdg_wm_base_get_xdg_surface(wm_base, s);
    xdg_surface_add_listener(xs, &xdg_surface_listener, NULL);
    struct xdg_toplevel *t = xdg_surface_get_toplevel(xs);
    xdg_toplevel_add_listener(t, &toplevel_listener, NULL);
    xdg_toplevel_set_title(t, "color-repr");
    wait_configure(s);

    struct wp_color_representation_surface_v1 *cr =
        wp_color_representation_manager_v1_get_surface(color_repr_mgr, s);
    wp_color_representation_surface_v1_set_alpha_mode(
        cr, WP_COLOR_REPRESENTATION_SURFACE_V1_ALPHA_MODE_PREMULTIPLIED_ELECTRICAL);
    wp_color_representation_surface_v1_set_coefficients_and_range(
        cr, WP_COLOR_REPRESENTATION_SURFACE_V1_COEFFICIENTS_IDENTITY,
        WP_COLOR_REPRESENTATION_SURFACE_V1_RANGE_FULL);
    wl_surface_attach(s, make_buffer(400, 300, 0xff4080c0), 0, 0);
    wl_surface_commit(s);
    if (wl_display_roundtrip(display) < 0) {
        fprintf(stderr, "color-repr commit failed\n");
        return 1;
    }
    say("color-repr committed");
    if (hold) {
        for (;;) {
            if (wl_display_dispatch(display) < 0) break;
        }
    }
    wp_color_representation_surface_v1_destroy(cr);
    return 0;
}

// ---- xdg-activation-v1 ----
struct activation_token_wait {
    char value[128];
    int done;
};

static void activation_token_done(void *d, struct xdg_activation_token_v1 *tok, const char *token) {
    (void)tok;
    struct activation_token_wait *w = d;
    snprintf(w->value, sizeof w->value, "%s", token ? token : "");
    w->done = 1;
}
static const struct xdg_activation_token_v1_listener activation_token_listener = {activation_token_done};

static int mint_activation_token(uint32_t serial, char out[128]) {
    struct xdg_activation_token_v1 *tok = xdg_activation_v1_get_activation_token(activation_mgr);
    struct activation_token_wait w = {.done = 0};
    xdg_activation_token_v1_add_listener(tok, &activation_token_listener, &w);
    if (seat) {
        xdg_activation_token_v1_set_serial(tok, serial, seat);
    }
    if (window_surface) {
        xdg_activation_token_v1_set_surface(tok, window_surface);
    }
    xdg_activation_token_v1_commit(tok);
    while (!w.done) {
        if (wl_display_dispatch(display) < 0) {
            xdg_activation_token_v1_destroy(tok);
            return -1;
        }
    }
    xdg_activation_token_v1_destroy(tok);
    snprintf(out, 128, "%s", w.value);
    return 0;
}

static int run_activate_win(const char *title) {
    if (!activation_mgr || !wm_base || !compositor || !shm) {
        fprintf(stderr, "xdg-activation-v1 globals missing\n");
        return 1;
    }
    run_window(title, 0, 0, 0);
    int wl_fd = wl_display_get_fd(display);
    char line[256];
    size_t used = 0;
    for (;;) {
        while (wl_display_prepare_read(display) != 0) {
            if (wl_display_dispatch_pending(display) < 0) return 1;
        }
        wl_display_flush(display);
        struct pollfd fds[2] = {
            {.fd = wl_fd, .events = POLLIN},
            {.fd = STDIN_FILENO, .events = POLLIN},
        };
        int ret = poll(fds, 2, -1);
        if (ret < 0) {
            wl_display_cancel_read(display);
            if (errno == EINTR) continue;
            return 1;
        }
        if (fds[0].revents & POLLIN) {
            if (wl_display_read_events(display) < 0 || wl_display_dispatch_pending(display) < 0) return 1;
        } else {
            wl_display_cancel_read(display);
        }
        if (fds[1].revents & (POLLIN | POLLHUP)) {
            char ch;
            ssize_t n = read(STDIN_FILENO, &ch, 1);
            if (n <= 0) break;
            if (ch == '\n' || used + 1 >= sizeof line) {
                line[used] = '\0';
                used = 0;
                char cmd[32], arg[128];
                if (sscanf(line, "%31s %127s", cmd, arg) == 2 && !strcmp(cmd, "activate")) {
                    xdg_activation_v1_activate(activation_mgr, arg, window_surface);
                    if (wl_display_roundtrip(display) < 0) return 1;
                    say("activated %s", arg);
                } else if (!strcmp(line, "activate-empty")) {
                    xdg_activation_v1_activate(activation_mgr, "", window_surface);
                    if (wl_display_roundtrip(display) < 0) return 1;
                    say("activated-empty");
                } else if (!strcmp(line, "token-bad")) {
                    char tok[128];
                    if (mint_activation_token(999999u, tok) < 0) return 1;
                    say("token-bad %s", tok);
                } else if (!strcmp(line, "token-fresh")) {
                    char tok[128];
                    if (mint_activation_token(last_key_serial, tok) < 0) return 1;
                    say("token-fresh %s", tok);
                } else if (!strcmp(line, "quit")) {
                    break;
                }
            } else {
                line[used++] = ch;
            }
        }
    }
    return 0;
}

// ---- wlr-output-management-v1 ----
struct om_head {
    struct zwlr_output_head_v1 *head;
    char name[32];
    int enabled;
    int32_t x, y;
    double scale;
    uint32_t adaptive_sync;
};
static struct om_head om_heads[MAX_OUTPUTS];
static int om_nheads;

static void om_head_name(void *d, struct zwlr_output_head_v1 *h, const char *name) {
    (void)h;
    snprintf(((struct om_head *)d)->name, 32, "%s", name);
}
static void om_head_desc(void *d, struct zwlr_output_head_v1 *h, const char *desc) { (void)d; (void)h; (void)desc; }
static void om_head_phys(void *d, struct zwlr_output_head_v1 *h, int32_t w, int32_t ht) { (void)d; (void)h; (void)w; (void)ht; }
static void om_head_mode(void *d, struct zwlr_output_head_v1 *h, struct zwlr_output_mode_v1 *m) { (void)d; (void)h; (void)m; }
static void om_head_enabled(void *d, struct zwlr_output_head_v1 *h, int32_t en) {
    (void)h;
    ((struct om_head *)d)->enabled = en != 0;
}
static void om_head_current_mode(void *d, struct zwlr_output_head_v1 *h, struct zwlr_output_mode_v1 *m) { (void)d; (void)h; (void)m; }
static void om_head_pos(void *d, struct zwlr_output_head_v1 *h, int32_t x, int32_t y) {
    (void)h;
    ((struct om_head *)d)->x = x;
    ((struct om_head *)d)->y = y;
}
static void om_head_transform(void *d, struct zwlr_output_head_v1 *h, int32_t t) { (void)d; (void)h; (void)t; }
static void om_head_scale(void *d, struct zwlr_output_head_v1 *h, wl_fixed_t s) {
    (void)h;
    ((struct om_head *)d)->scale = wl_fixed_to_double(s);
}
static void om_head_finished(void *d, struct zwlr_output_head_v1 *h) { (void)d; (void)h; }
static void om_head_make(void *d, struct zwlr_output_head_v1 *h, const char *m) { (void)d; (void)h; (void)m; }
static void om_head_model(void *d, struct zwlr_output_head_v1 *h, const char *m) { (void)d; (void)h; (void)m; }
static void om_head_serial(void *d, struct zwlr_output_head_v1 *h, const char *s) { (void)d; (void)h; (void)s; }
static void om_head_adaptive_sync(void *d, struct zwlr_output_head_v1 *h, uint32_t state) {
    (void)h;
    ((struct om_head *)d)->adaptive_sync = state;
}
static const struct zwlr_output_head_v1_listener om_head_listener = {
    om_head_name, om_head_desc, om_head_phys, om_head_mode, om_head_enabled,
    om_head_current_mode, om_head_pos, om_head_transform, om_head_scale,
    om_head_finished, om_head_make, om_head_model, om_head_serial, om_head_adaptive_sync,
};

static void om_mgr_head(void *d, struct zwlr_output_manager_v1 *m, struct zwlr_output_head_v1 *h) {
    (void)d; (void)m;
    if (om_nheads < MAX_OUTPUTS) {
        struct om_head *oh = &om_heads[om_nheads++];
        memset(oh, 0, sizeof(*oh));
        oh->head = h;
        zwlr_output_head_v1_add_listener(h, &om_head_listener, oh);
    }
}
static void om_mgr_done(void *d, struct zwlr_output_manager_v1 *m, uint32_t serial) {
    (void)d; (void)m;
    output_manager_serial = serial;
    output_manager_done++;
}
static void om_mgr_finished(void *d, struct zwlr_output_manager_v1 *m) { (void)d; (void)m; }
static const struct zwlr_output_manager_v1_listener output_manager_listener = {
    om_mgr_head, om_mgr_done, om_mgr_finished,
};

static int om_cfg_result;
static void om_cfg_succeeded(void *d, struct zwlr_output_configuration_v1 *c) {
    (void)d; (void)c;
    om_cfg_result = 1;
}
static void om_cfg_failed(void *d, struct zwlr_output_configuration_v1 *c) {
    (void)d; (void)c;
    om_cfg_result = 2;
}
static void om_cfg_cancelled(void *d, struct zwlr_output_configuration_v1 *c) {
    (void)d; (void)c;
    om_cfg_result = 3;
}
static const struct zwlr_output_configuration_v1_listener om_cfg_listener = {
    om_cfg_succeeded, om_cfg_failed, om_cfg_cancelled,
};

static int run_output_mgmt(int argc, char **argv) {
    if (!output_manager) {
        fprintf(stderr, "zwlr_output_manager_v1 missing\n");
        return 1;
    }
    while (!output_manager_done) {
        if (wl_display_dispatch(display) < 0) return 1;
    }
    const char *sub = argc > 2 ? argv[2] : "list";
    if (!strcmp(sub, "list")) {
        for (int i = 0; i < om_nheads; i++) {
            say("head %s enabled=%d adaptive_sync=%s", om_heads[i].name, om_heads[i].enabled,
                om_heads[i].adaptive_sync == ZWLR_OUTPUT_HEAD_V1_ADAPTIVE_SYNC_STATE_ENABLED ? "enabled" : "disabled");
        }
        return 0;
    }
    if (!strcmp(sub, "scales")) {
        for (int i = 0; i < om_nheads; i++) {
            say("head %s enabled=%d scale=%.2f", om_heads[i].name, om_heads[i].enabled, om_heads[i].scale);
        }
        return 0;
    }
    if (!strcmp(sub, "set-scale") && argc > 4) {
        const char *target = argv[3];
        double scale = atof(argv[4]);
        struct zwlr_output_configuration_v1 *cfg =
            zwlr_output_manager_v1_create_configuration(output_manager, output_manager_serial);
        zwlr_output_configuration_v1_add_listener(cfg, &om_cfg_listener, NULL);
        for (int i = 0; i < om_nheads; i++) {
            if (!om_heads[i].enabled) {
                zwlr_output_configuration_v1_disable_head(cfg, om_heads[i].head);
                continue;
            }
            struct zwlr_output_configuration_head_v1 *ch =
                zwlr_output_configuration_v1_enable_head(cfg, om_heads[i].head);
            zwlr_output_configuration_head_v1_set_position(ch, om_heads[i].x, om_heads[i].y);
            if (!strcmp(om_heads[i].name, target)) {
                zwlr_output_configuration_head_v1_set_scale(ch, wl_fixed_from_double(scale));
            }
        }
        om_cfg_result = 0;
        zwlr_output_configuration_v1_apply(cfg);
        while (!om_cfg_result) {
            if (wl_display_dispatch(display) < 0) return 1;
        }
        say("apply %s", om_cfg_result == 1 ? "succeeded" : (om_cfg_result == 2 ? "failed" : "cancelled"));
        zwlr_output_configuration_v1_destroy(cfg);
        wl_display_roundtrip(display);
        return 0;
    }
    if (!strcmp(sub, "set-vrr") && argc > 4) {
        const char *target = argv[3];
        uint32_t vrr = !strcmp(argv[4], "on")
            ? ZWLR_OUTPUT_HEAD_V1_ADAPTIVE_SYNC_STATE_ENABLED
            : ZWLR_OUTPUT_HEAD_V1_ADAPTIVE_SYNC_STATE_DISABLED;
        struct zwlr_output_configuration_v1 *cfg =
            zwlr_output_manager_v1_create_configuration(output_manager, output_manager_serial);
        zwlr_output_configuration_v1_add_listener(cfg, &om_cfg_listener, NULL);
        for (int i = 0; i < om_nheads; i++) {
            if (!om_heads[i].enabled) {
                zwlr_output_configuration_v1_disable_head(cfg, om_heads[i].head);
                continue;
            }
            struct zwlr_output_configuration_head_v1 *ch =
                zwlr_output_configuration_v1_enable_head(cfg, om_heads[i].head);
            zwlr_output_configuration_head_v1_set_position(ch, om_heads[i].x, om_heads[i].y);
            if (!strcmp(om_heads[i].name, target)) {
                zwlr_output_configuration_head_v1_set_adaptive_sync(ch, vrr);
            }
        }
        om_cfg_result = 0;
        zwlr_output_configuration_v1_apply(cfg);
        while (!om_cfg_result) {
            if (wl_display_dispatch(display) < 0) return 1;
        }
        say("apply %s", om_cfg_result == 1 ? "succeeded" : (om_cfg_result == 2 ? "failed" : "cancelled"));
        zwlr_output_configuration_v1_destroy(cfg);
        wl_display_roundtrip(display);
        return 0;
    }
    fprintf(stderr, "usage: output-mgmt list | set-vrr <name> <on|off>\n");
    return 2;
}

static int run_fs_win(const char *title) {
    xdg_wm_base_add_listener(wm_base, &wm_listener, NULL);
    struct wl_surface *s = wl_compositor_create_surface(compositor);
    wl_surface_add_listener(s, &surface_listener, NULL);
    window_surface = s;
    struct xdg_surface *xs = xdg_wm_base_get_xdg_surface(wm_base, s);
    xdg_surface_add_listener(xs, &xdg_surface_listener, NULL);
    struct xdg_toplevel *t = xdg_surface_get_toplevel(xs);
    xdg_toplevel_add_listener(t, &toplevel_listener, NULL);
    xdg_toplevel_set_title(t, title);
    wait_configure(s);
    struct wl_buffer *bufs[2] = {
        make_buffer(400, 300, 0xff40a040),
        make_buffer(400, 300, 0xff4040a0),
    };
    int cur = 0;
    wl_surface_attach(s, bufs[cur], 0, 0);
    wl_surface_damage(s, 0, 0, 400, 300);
    wl_surface_commit(s);
    wl_display_roundtrip(display);
    say("ready");

    char line[256];
    size_t used = 0;
    for (;;) {
        while (wl_display_prepare_read(display) != 0) {
            if (wl_display_dispatch_pending(display) < 0) return 1;
        }
        wl_display_flush(display);
        struct pollfd pfds[2] = {
            {.fd = wl_display_get_fd(display), .events = POLLIN},
            {.fd = STDIN_FILENO, .events = POLLIN},
        };
        if (poll(pfds, 2, -1) < 0) {
            wl_display_cancel_read(display);
            if (errno == EINTR) continue;
            break;
        }
        if (pfds[0].revents & POLLIN) {
            if (wl_display_read_events(display) < 0 || wl_display_dispatch_pending(display) < 0) {
                break;
            }
        } else {
            wl_display_cancel_read(display);
        }
        if (pfds[1].revents & (POLLIN | POLLHUP)) {
            char ch;
            ssize_t n = read(STDIN_FILENO, &ch, 1);
            if (n <= 0) break;
            if (ch == '\n' || used + 1 >= sizeof line) {
                line[used] = '\0';
                used = 0;
                char cmd[32], arg[64];
                if (sscanf(line, "%31s %63s", cmd, arg) == 2 && !strcmp(cmd, "fs")) {
                    struct wl_output *target = NULL;
                    for (int i = 0; i < MAX_OUTPUTS; i++) {
                        if (outputs[i].wl && !strcmp(outputs[i].name, arg)) {
                            target = outputs[i].wl;
                            break;
                        }
                    }
                    configured = 0;
                    xdg_toplevel_set_fullscreen(t, target);
                    while (!configured) {
                        if (wl_display_dispatch(display) < 0) return 1;
                    }
                    cur ^= 1;
                    wl_surface_attach(s, bufs[cur], 0, 0);
                    wl_surface_damage(s, 0, 0, 400, 300);
                    sync_frame_done = 0;
                    struct wl_callback *cb = wl_surface_frame(s);
                    wl_callback_add_listener(cb, &sync_cb_listener, NULL);
                    wl_surface_commit(s);
                    while (!sync_frame_done) {
                        if (wl_display_dispatch(display) < 0) return 1;
                    }
                    say("fs-done %s", arg);
                } else if (!strcmp(line, "unfs")) {
                    configured = 0;
                    xdg_toplevel_unset_fullscreen(t);
                    while (!configured) {
                        if (wl_display_dispatch(display) < 0) return 1;
                    }
                    cur ^= 1;
                    wl_surface_attach(s, bufs[cur], 0, 0);
                    wl_surface_damage(s, 0, 0, 400, 300);
                    sync_frame_done = 0;
                    struct wl_callback *cb = wl_surface_frame(s);
                    wl_callback_add_listener(cb, &sync_cb_listener, NULL);
                    wl_surface_commit(s);
                    while (!sync_frame_done) {
                        if (wl_display_dispatch(display) < 0) return 1;
                    }
                    say("unfs-done");
                } else if (sscanf(line, "%31s %63s", cmd, arg) == 2 && !strcmp(cmd, "pump")) {
                    int count = atoi(arg);
                    for (int i = 0; i < count; i++) {
                        cur ^= 1;
                        wl_surface_attach(s, bufs[cur], 0, 0);
                        wl_surface_damage(s, 0, 0, 400, 300);
                        sync_frame_done = 0;
                        struct wl_callback *cb = wl_surface_frame(s);
                        wl_callback_add_listener(cb, &sync_cb_listener, NULL);
                        wl_surface_commit(s);
                        while (!sync_frame_done) {
                            if (wl_display_dispatch(display) < 0) return 1;
                        }
                    }
                    say("pumped %d", count);
                } else if (!strcmp(line, "quit")) {
                    break;
                }
            } else {
                line[used++] = ch;
            }
        }
    }
    say("fs-quit");
    return 0;
}

// Taskbar: one line per handle `done`, with everything the handle has sent.
struct task {
    struct zwlr_foreign_toplevel_handle_v1 *handle;
    char title[64], app_id[64];
    int maximized, minimized, activated, fullscreen;
    int on_output[MAX_OUTPUTS];
    struct zwlr_foreign_toplevel_handle_v1 *parent;
};
static struct task tasks[16];

static struct task *task_for(struct zwlr_foreign_toplevel_handle_v1 *h) {
    for (int i = 0; i < 16; i++) {
        if (tasks[i].handle == h) return &tasks[i];
    }
    fprintf(stderr, "unknown or too many toplevel handles\n");
    exit(1);
}
static void task_title(void *d, struct zwlr_foreign_toplevel_handle_v1 *h, const char *title) {
    (void)d;
    snprintf(task_for(h)->title, sizeof tasks->title, "%s", title);
}
static void task_app_id(void *d, struct zwlr_foreign_toplevel_handle_v1 *h, const char *app_id) {
    (void)d;
    snprintf(task_for(h)->app_id, sizeof tasks->app_id, "%s", app_id);
}
static void task_set_output(struct zwlr_foreign_toplevel_handle_v1 *h, struct wl_output *o, int on) {
    for (int i = 0; i < MAX_OUTPUTS; i++) {
        if (outputs[i].wl == o) task_for(h)->on_output[i] = on;
    }
}
static void task_enter(void *d, struct zwlr_foreign_toplevel_handle_v1 *h, struct wl_output *o) {
    (void)d;
    task_set_output(h, o, 1);
}
static void task_leave(void *d, struct zwlr_foreign_toplevel_handle_v1 *h, struct wl_output *o) {
    (void)d;
    task_set_output(h, o, 0);
}
static void task_state(void *d, struct zwlr_foreign_toplevel_handle_v1 *h, struct wl_array *states) {
    (void)d;
    struct task *t = task_for(h);
    t->maximized = t->minimized = t->activated = t->fullscreen = 0;
    uint32_t *s;
    wl_array_for_each(s, states) {
        if (*s == ZWLR_FOREIGN_TOPLEVEL_HANDLE_V1_STATE_MAXIMIZED) t->maximized = 1;
        if (*s == ZWLR_FOREIGN_TOPLEVEL_HANDLE_V1_STATE_MINIMIZED) t->minimized = 1;
        if (*s == ZWLR_FOREIGN_TOPLEVEL_HANDLE_V1_STATE_ACTIVATED) t->activated = 1;
        if (*s == ZWLR_FOREIGN_TOPLEVEL_HANDLE_V1_STATE_FULLSCREEN) t->fullscreen = 1;
    }
}
static void task_parent(void *d, struct zwlr_foreign_toplevel_handle_v1 *h,
                        struct zwlr_foreign_toplevel_handle_v1 *parent) {
    (void)d;
    task_for(h)->parent = parent;
}
static void task_done(void *d, struct zwlr_foreign_toplevel_handle_v1 *h) {
    (void)d;
    struct task *t = task_for(h);
    char outs[256] = "";
    for (int i = 0; i < MAX_OUTPUTS; i++) {
        if (!t->on_output[i] || outputs[i].removed) continue; // no leave for a removed output
        size_t len = strlen(outs);
        snprintf(outs + len, sizeof outs - len, "%s%s", len ? "," : "", outputs[i].name);
    }
    say("task %s app=%s state=%s%s%s%s outputs=%s parent=%s", t->title, t->app_id, t->activated ? "A" : "",
        t->maximized ? "M" : "", t->minimized ? "m" : "", t->fullscreen ? "F" : "", outs,
        t->parent ? task_for(t->parent)->title : "-");
}
static void task_closed(void *d, struct zwlr_foreign_toplevel_handle_v1 *h) {
    (void)d;
    struct task *t = task_for(h);
    say("task-closed %s", t->title);
    zwlr_foreign_toplevel_handle_v1_destroy(h);
    memset(t, 0, sizeof *t);
}
static const struct zwlr_foreign_toplevel_handle_v1_listener task_listener = {
    task_title, task_app_id, task_enter, task_leave, task_state, task_done, task_closed, task_parent,
};
static void taskbar_toplevel(void *d, struct zwlr_foreign_toplevel_manager_v1 *m,
                             struct zwlr_foreign_toplevel_handle_v1 *h) {
    (void)d; (void)m;
    task_for(NULL)->handle = h;
    zwlr_foreign_toplevel_handle_v1_add_listener(h, &task_listener, NULL);
}
static void taskbar_finished(void *d, struct zwlr_foreign_toplevel_manager_v1 *m) { (void)d; (void)m; }
static const struct zwlr_foreign_toplevel_manager_v1_listener taskbar_listener = {taskbar_toplevel, taskbar_finished};

static int taskbar_command(const char *cmd, const char *title) {
    struct zwlr_foreign_toplevel_handle_v1 *h = NULL;
    for (int i = 0; i < 16; i++) {
        if (tasks[i].handle && !strcmp(tasks[i].title, title)) h = tasks[i].handle;
    }
    if (!h) return 0;
    if (!strcmp(cmd, "activate")) zwlr_foreign_toplevel_handle_v1_activate(h, seat);
    else if (!strcmp(cmd, "close")) zwlr_foreign_toplevel_handle_v1_close(h);
    else if (!strcmp(cmd, "maximize")) zwlr_foreign_toplevel_handle_v1_set_maximized(h);
    else if (!strcmp(cmd, "unmaximize")) zwlr_foreign_toplevel_handle_v1_unset_maximized(h);
    else if (!strcmp(cmd, "minimize")) zwlr_foreign_toplevel_handle_v1_set_minimized(h);
    else if (!strcmp(cmd, "unminimize")) zwlr_foreign_toplevel_handle_v1_unset_minimized(h);
    else if (!strcmp(cmd, "fullscreen")) zwlr_foreign_toplevel_handle_v1_set_fullscreen(h, NULL);
    else if (!strcmp(cmd, "unfullscreen")) zwlr_foreign_toplevel_handle_v1_unset_fullscreen(h);
    else return 0;
    return 1;
}

static int run_taskbar(struct wl_registry *registry) {
    struct zwlr_foreign_toplevel_manager_v1 *manager =
        wl_registry_bind(registry, taskbar_manager_name, &zwlr_foreign_toplevel_manager_v1_interface, 3);
    zwlr_foreign_toplevel_manager_v1_add_listener(manager, &taskbar_listener, NULL);
    wl_display_roundtrip(display);
    say("ready");

    char line[256];
    size_t used = 0;
    for (;;) {
        if (wl_display_dispatch_pending(display) < 0) return 1;
        wl_display_flush(display);
        struct pollfd pfds[2] = {
            {.fd = wl_display_get_fd(display), .events = POLLIN},
            {.fd = STDIN_FILENO, .events = POLLIN},
        };
        if (poll(pfds, 2, -1) < 0) return 1;
        if (pfds[0].revents && wl_display_dispatch(display) < 0) return 1;
        if (!pfds[1].revents) continue;
        char ch;
        if (read(STDIN_FILENO, &ch, 1) <= 0) return 0;
        if (ch != '\n' && used + 1 < sizeof line) {
            line[used++] = ch;
            continue;
        }
        line[used] = '\0';
        used = 0;
        char cmd[32], title[64];
        if (sscanf(line, "%31s %63s", cmd, title) != 2 || !taskbar_command(cmd, title)) {
            say("bad-command %s", line);
        }
    }
}

static void on_sigusr1(int sig) {
    (void)sig;
    unlock_requested = 1;
}

int main(int argc, char **argv) {
    if (argc < 2) {
        fprintf(stderr, "usage: %s win|panel|lock|power ...\n", argv[0]);
        return 2;
    }
    mode = argv[1];
    if (!strcmp(mode, "globals")) {
        list_globals_mode = 1;
        if (argc > 2 && !strcmp(argv[2], "nondumpable-before")) {
            if (prctl(PR_SET_DUMPABLE, 0) != 0) {
                perror("prctl(PR_SET_DUMPABLE, 0)");
                return 2;
            }
        }
    }
    display = wl_display_connect(NULL);
    if (!display) {
        fprintf(stderr, "biome-test-client: no display\n");
        return 1;
    }
    struct wl_registry *registry = wl_display_get_registry(display);
    wl_registry_add_listener(registry, &registry_listener, NULL);
    wl_display_roundtrip(display);
    wl_display_roundtrip(display);

    if (!strcmp(mode, "globals")) {
        if (argc > 2 && !strcmp(argv[2], "nondumpable-after")) {
            if (prctl(PR_SET_DUMPABLE, 0) != 0) {
                perror("prctl(PR_SET_DUMPABLE, 0)");
                return 2;
            }
            struct wl_registry *r2 = wl_display_get_registry(display);
            wl_registry_add_listener(r2, &post_dumpable_listener, NULL);
            if (wl_display_roundtrip(display) >= 0 && post_dumpable_saw_lock) {
                say("post-dumpable-trusted");
            }
        }
        return 0;
    }
    if (!strcmp(mode, "sec-ctx")) {
        return run_sec_ctx(argc > 2 ? argv[2] : "");
    }
    if (!strcmp(mode, "bind-guess")) {
        uint32_t name = argc > 2 ? (uint32_t)strtoul(argv[2], NULL, 10) : 0;
        (void)wl_registry_bind(registry, name, &ext_session_lock_manager_v1_interface, 1);
        if (wl_display_roundtrip(display) < 0) {
            say("bind-rejected");
            return 0;
        }
        say("bind-accepted");
        return 1;
    }

    if (!strcmp(mode, "workspaces")) {
        return run_workspaces(argc > 2 ? argv[2] : "0");
    }
    if (!strcmp(mode, "taskbar")) {
        return run_taskbar(registry);
    }
    if (!strcmp(mode, "presentation")) {
        return run_presentation();
    }
    if (!strcmp(mode, "frame-pump")) {
        return run_frame_pump(argc > 2 ? atoi(argv[2]) : 5);
    }
    if (!strcmp(mode, "explicit-sync")) {
        const char *drm_node = argc > 2 ? argv[2] : "/dev/dri/renderD128";
        int hold = argc > 3 && !strcmp(argv[3], "hold");
        return run_explicit_sync(drm_node, hold);
    }
    if (!strcmp(mode, "fence-gate")) {
        const char *drm_node = argc > 2 ? argv[2] : "/dev/dri/renderD128";
        return run_fence_gate(drm_node);
    }
    if (!strcmp(mode, "color-repr")) {
        int hold = argc > 2 && !strcmp(argv[2], "hold");
        return run_color_repr(hold);
    }
    if (!strcmp(mode, "activate-win")) {
        return run_activate_win(argc > 2 ? argv[2] : "act-win");
    }
    if (!strcmp(mode, "output-mgmt")) {
        return run_output_mgmt(argc, argv);
    }
    if (!strcmp(mode, "fs-win")) {
        return run_fs_win(argc > 2 ? argv[2] : "fs-win");
    }
    if (!strcmp(mode, "vkey")) {
        uint32_t code = argc > 2 ? (uint32_t)strtoul(argv[2], NULL, 10) : 30;
        int hold = argc > 3 && !strcmp(argv[3], "hold");
        return run_vkey(code, hold);
    }
    if (!strcmp(mode, "vchord")) {
        return run_vchord(argc > 2 ? argv[2] : "");
    }
    if (!strcmp(mode, "super-drag")) {
        return run_super_drag(argc > 2 ? argv[2] : "left");
    }
    if (!strcmp(mode, "snap-drag") || !strcmp(mode, "resize-drag")) {
        if (argc < 6) {
            fprintf(stderr, "snap-drag/resize-drag need x0 y0 x1 y1 [dwell_ms]\n");
            return 2;
        }
        const uint32_t button = strcmp(mode, "resize-drag") ? 272 /* BTN_LEFT */ : 273 /* BTN_RIGHT */;
        return run_snap_drag(button, (uint32_t)atoi(argv[2]), (uint32_t)atoi(argv[3]),
            (uint32_t)atoi(argv[4]), (uint32_t)atoi(argv[5]),
            argc > 6 ? atoi(argv[6]) : 450);
    }
    if (!strcmp(mode, "vptr")) {
        const char *out = argc > 2 ? argv[2] : NULL;
        int hold = argc > 3 && !strcmp(argv[3], "hold");
        int press_hold = argc > 3 && !strcmp(argv[3], "press-hold");
        return run_vptr(out, hold, press_hold);
    }
    if (!strcmp(mode, "capture")) {
        return run_capture();
    }
    if (!strcmp(mode, "dc-watch")) {
        return run_dc_watch();
    }
    if (!strcmp(mode, "dc-set")) {
        return run_dc_set(argc > 2 ? argv[2] : "clipboard", argc > 3 ? argv[3] : "");
    }
    if (!strcmp(mode, "power")) {
        int on = argc > 2 && !strcmp(argv[2], "on");
        for (int i = 0; i < MAX_OUTPUTS; i++) {
            if (!outputs[i].wl) continue;
            struct zwlr_output_power_v1 *p = zwlr_output_power_manager_v1_get_output_power(power_manager, outputs[i].wl);
            zwlr_output_power_v1_set_mode(p, on ? ZWLR_OUTPUT_POWER_V1_MODE_ON : ZWLR_OUTPUT_POWER_V1_MODE_OFF);
        }
        wl_display_roundtrip(display);
        return 0;
    }
    if (!strcmp(mode, "tablet-win")) {
        move_on_tip = argc > 3 && !strcmp(argv[3], "move");
        tablet_manager = wl_registry_bind(registry, tablet_manager_name, &zwp_tablet_manager_v2_interface, 1);
        zwp_tablet_seat_v2_add_listener(zwp_tablet_manager_v2_get_tablet_seat(tablet_manager, seat),
                                        &tablet_seat_listener, NULL);
        run_window(argc > 2 ? argv[2] : "tablet-win", 0, 0, 0);
    } else if (!strcmp(mode, "text-win")) {
        cursor_rect_y = argc > 3 ? atoi(argv[3]) : cursor_rect_y;
        run_window(argc > 2 ? argv[2] : "text-win", 0, 0, 0);
        zwp_text_input_v3_add_listener(zwp_text_input_manager_v3_get_text_input(text_input_manager, seat),
                                       &text_input_listener, NULL);
    } else if (!strcmp(mode, "ime")) {
        setup_ime(argc > 2 ? atoi(argv[2]) : 60);
    } else if (!strcmp(mode, "win")) {
        win_resizable = argc > 3 && !strcmp(argv[3], "resizable");
        run_window(argc > 2 ? argv[2] : "test-win", argc > 3 && !strcmp(argv[3], "remap"),
                   argc > 3 && !strcmp(argv[3], "ssd"), argc > 3 && !strcmp(argv[3], "inhibit"));
        if (argc > 3 && !strcmp(argv[3], "dialog")) {
            struct xdg_toplevel *parent = window_toplevel;
            char title[64];
            snprintf(title, sizeof title, "%s-dialog", argv[2]);
            run_window(title, 0, 0, 0);
            xdg_toplevel_set_parent(window_toplevel, parent);
        }
    } else if (!strcmp(mode, "lock")) {
        drag_on_click = argc > 2 && !strcmp(argv[2], "drag-on-click");
        struct sigaction sa = {0};
        sa.sa_handler = on_sigusr1;
        sigaction(SIGUSR1, &sa, NULL);
        lock = ext_session_lock_manager_v1_lock(lock_manager);
        ext_session_lock_v1_add_listener(lock, &lock_listener, NULL);
    } else if (!strcmp(mode, "panel")) {
        if (argc > 2) {
            if (!strcmp(argv[2], "bottom")) {
                panel_arg_edge = ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM;
            } else if (!strcmp(argv[2], "left")) {
                panel_arg_edge = ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT;
            } else if (!strcmp(argv[2], "right")) {
                panel_arg_edge = ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT;
            } else {
                panel_arg_edge = ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP;
            }
        }
        if (argc > 3) {
            int parsed = atoi(argv[3]);
            if (parsed > 0) panel_arg_size = (uint32_t)parsed;
        }
    } else if (!strcmp(mode, "layer")) {
        if (argc > 2 && !strcmp(argv[2], "top")) {
            layer_arg_layer = ZWLR_LAYER_SHELL_V1_LAYER_TOP;
        } else {
            layer_arg_layer = ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY;
        }
        if (argc > 3 && !strcmp(argv[3], "none")) {
            layer_arg_kb = ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_NONE;
        } else {
            layer_arg_kb = ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_EXCLUSIVE;
        }
    }
    started = 1;
    for (int i = 0; i < MAX_OUTPUTS; i++) {
        if (outputs[i].wl) setup_output(&outputs[i]);
    }
    for (;;) {
        if (unlock_requested && lock) {
            unlock_requested = 0;
            ext_session_lock_v1_unlock_and_destroy(lock);
            lock = NULL;
            wl_display_roundtrip(display);
            say("unlocked");
            break;
        }
        if (drop_inhibitor_requested && shortcuts_inhibitor) {
            drop_inhibitor_requested = 0;
            zwp_keyboard_shortcuts_inhibitor_v1_destroy(shortcuts_inhibitor);
            shortcuts_inhibitor = NULL;
            wl_display_roundtrip(display);
            say("inhibitor destroyed");
        }
        while (wl_display_prepare_read(display) != 0) {
            if (wl_display_dispatch_pending(display) < 0) {
                goto done;
            }
        }
        wl_display_flush(display);
        struct pollfd pfd = {.fd = wl_display_get_fd(display), .events = POLLIN};
        if (poll(&pfd, 1, -1) < 0) {
            wl_display_cancel_read(display);
            if (errno == EINTR) continue;
            break;
        }
        if (wl_display_read_events(display) < 0 || wl_display_dispatch_pending(display) < 0) {
            break;
        }
    }
done:
    say("disconnected");
    return 0;
}
