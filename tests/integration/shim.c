// SPDX-License-Identifier: LGPL-3.0-or-later
//
// LD_PRELOADed into biome by run.sh: adds a fake keyboard and polls
// $XDG_RUNTIME_DIR for control files (key-<code>, down-<code>, up-<code>, kb2-key-<code>,
// unplug-<output>, and pen: tablet commands, one per line - see run_pen_command).
#define _GNU_SOURCE
#define WLR_USE_UNSTABLE
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <wayland-server-core.h>
#include <wlr/backend.h>
#include <wlr/config.h>
#include <wlr/interfaces/wlr_keyboard.h>
#include <wlr/interfaces/wlr_tablet_pad.h>
#include <wlr/interfaces/wlr_tablet_tool.h>
#if WLR_HAS_VULKAN_RENDERER
#include <wlr/render/vulkan.h>
#endif
#include <wlr/render/wlr_renderer.h>
#include <wlr/types/wlr_output.h>
#include <wlr/util/log.h>

#define MAX_OUTPUTS 8

static struct wlr_keyboard kb, kb2;
static const struct wlr_keyboard_impl kb_impl = {.name = "test-kb"};
static struct wl_display *display;
static struct wl_event_source *timer;
static const char *dir;

struct tracked {
    struct wlr_output *output;
    struct wl_listener destroy;
};
static struct tracked outputs[MAX_OUTPUTS];
static struct wl_listener new_output;
static struct wlr_renderer *current_renderer;
static struct wl_listener renderer_destroy;

static void handle_renderer_destroy(struct wl_listener *l, void *data) {
    (void)data;
    wl_list_remove(&l->link);
    current_renderer = NULL;
}

static void output_destroyed(struct wl_listener *l, void *data) {
    (void)data;
    struct tracked *t = wl_container_of(l, t, destroy);
    wl_list_remove(&t->destroy.link);
    t->output = NULL;
}

static void handle_new_output(struct wl_listener *l, void *data) {
    (void)l;
    for (int i = 0; i < MAX_OUTPUTS; i++) {
        if (!outputs[i].output) {
            outputs[i].output = data;
            outputs[i].destroy.notify = output_destroyed;
            wl_signal_add(&outputs[i].output->events.destroy, &outputs[i].destroy);
            return;
        }
    }
}

static void press_on(struct wlr_keyboard *k, uint32_t key, int down) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    struct wlr_keyboard_key_event ev = {
        .time_msec = (uint32_t)(t.tv_sec * 1000 + t.tv_nsec / 1000000),
        .keycode = key,
        .update_state = true,
        .state = down ? WL_KEYBOARD_KEY_STATE_PRESSED : WL_KEYBOARD_KEY_STATE_RELEASED,
    };
    wlr_keyboard_notify_key(k, &ev);
    fprintf(stderr, "SHIM: key %u %s\n", key, down ? "down" : "up");
}

static void tap_on(struct wlr_keyboard *k, uint32_t key) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    struct wlr_keyboard_key_event ev = {
        .time_msec = (uint32_t)(t.tv_sec * 1000 + t.tv_nsec / 1000000),
        .keycode = key,
        .update_state = true,
        .state = WL_KEYBOARD_KEY_STATE_PRESSED,
    };
    wlr_keyboard_notify_key(k, &ev);
    ev.state = WL_KEYBOARD_KEY_STATE_RELEASED;
    wlr_keyboard_notify_key(k, &ev);
    fprintf(stderr, "SHIM: typed key %u on %s\n", key, k->base.name);
}

static struct wlr_backend *main_backend;
static struct wlr_tablet tablet;
static struct wlr_tablet_tool pen;
static struct wlr_tablet_pad pad;
static struct wlr_tablet_pad_group pad_group;
static const struct wlr_tablet_impl tablet_impl = {.name = "test-tablet"};
static const struct wlr_tablet_pad_impl pad_impl = {.name = "test-pad"};
static unsigned int pad_buttons[] = {0, 1}, pad_rings[] = {0};

static void run_pen_command(const char *line) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    const uint32_t now = (uint32_t)(ts.tv_sec * 1000 + ts.tv_nsec / 1000000);
    double x = 0, y = 0, v = 0;
    unsigned code = 0, down = 0;
    if (!strcmp(line, "plug")) {
        wlr_tablet_init(&tablet, &tablet_impl, "test-tablet");
        tablet.width_mm = 200;
        tablet.height_mm = 120;
        wl_signal_emit_mutable(&main_backend->events.new_input, &tablet.base);
        memset(&pen, 0, sizeof pen);
        pen.type = WLR_TABLET_TOOL_TYPE_PEN;
        pen.pressure = pen.tilt = true;
        wl_signal_init(&pen.events.destroy);
        wlr_tablet_pad_init(&pad, &pad_impl, "test-pad");
        pad.button_count = 2;
        pad.ring_count = 1;
        pad_group = (struct wlr_tablet_pad_group){.button_count = 2, .buttons = pad_buttons,
            .ring_count = 1, .rings = pad_rings, .mode_count = 1};
        wl_list_insert(&pad.groups, &pad_group.link);
        wl_signal_emit_mutable(&main_backend->events.new_input, &pad.base);
    } else if (!strcmp(line, "unplug")) {
        wl_signal_emit_mutable(&pen.events.destroy, &pen);
        wlr_tablet_finish(&tablet);
        wlr_tablet_pad_finish(&pad);
    } else if (sscanf(line, "in %lf %lf", &x, &y) == 2) {
        struct wlr_tablet_tool_proximity_event ev = {.tablet = &tablet, .tool = &pen, .time_msec = now,
            .x = x, .y = y, .state = WLR_TABLET_TOOL_PROXIMITY_IN};
        wl_signal_emit_mutable(&tablet.events.proximity, &ev);
        wl_signal_emit_mutable(&pad.events.attach_tablet, &pen);
    } else if (!strcmp(line, "out")) {
        struct wlr_tablet_tool_proximity_event ev = {.tablet = &tablet, .tool = &pen, .time_msec = now,
            .state = WLR_TABLET_TOOL_PROXIMITY_OUT};
        wl_signal_emit_mutable(&tablet.events.proximity, &ev);
    } else if (sscanf(line, "move %lf %lf", &x, &y) == 2) {
        struct wlr_tablet_tool_axis_event ev = {.tablet = &tablet, .tool = &pen, .time_msec = now, .x = x, .y = y,
            .updated_axes = WLR_TABLET_TOOL_AXIS_X | WLR_TABLET_TOOL_AXIS_Y};
        wl_signal_emit_mutable(&tablet.events.axis, &ev);
    } else if (sscanf(line, "pressure %lf", &v) == 1) {
        struct wlr_tablet_tool_axis_event ev = {.tablet = &tablet, .tool = &pen, .time_msec = now, .pressure = v,
            .updated_axes = WLR_TABLET_TOOL_AXIS_PRESSURE};
        wl_signal_emit_mutable(&tablet.events.axis, &ev);
    } else if (sscanf(line, "tilt %lf %lf", &x, &y) == 2) {
        struct wlr_tablet_tool_axis_event ev = {.tablet = &tablet, .tool = &pen, .time_msec = now, .tilt_x = x,
            .tilt_y = y, .updated_axes = WLR_TABLET_TOOL_AXIS_TILT_X | WLR_TABLET_TOOL_AXIS_TILT_Y};
        wl_signal_emit_mutable(&tablet.events.axis, &ev);
    } else if (sscanf(line, "tip %u", &down) == 1) {
        struct wlr_tablet_tool_tip_event ev = {.tablet = &tablet, .tool = &pen, .time_msec = now,
            .state = down ? WLR_TABLET_TOOL_TIP_DOWN : WLR_TABLET_TOOL_TIP_UP};
        wl_signal_emit_mutable(&tablet.events.tip, &ev);
    } else if (sscanf(line, "button %u %u", &code, &down) == 2) {
        struct wlr_tablet_tool_button_event ev = {.tablet = &tablet, .tool = &pen, .time_msec = now, .button = code,
            .state = down ? WLR_BUTTON_PRESSED : WLR_BUTTON_RELEASED};
        wl_signal_emit_mutable(&tablet.events.button, &ev);
    } else if (sscanf(line, "pad-button %u %u", &code, &down) == 2) {
        struct wlr_tablet_pad_button_event ev = {.time_msec = now, .button = code,
            .state = down ? WLR_BUTTON_PRESSED : WLR_BUTTON_RELEASED};
        wl_signal_emit_mutable(&pad.events.button, &ev);
    } else if (sscanf(line, "pad-ring %lf", &v) == 1) {
        struct wlr_tablet_pad_ring_event ev = {.time_msec = now, .position = v,
            .source = WLR_TABLET_PAD_RING_SOURCE_FINGER};
        wl_signal_emit_mutable(&pad.events.ring, &ev);
    } else {
        fprintf(stderr, "SHIM: bad pen command '%s'\n", line);
        abort();
    }
    fprintf(stderr, "SHIM: pen %s\n", line);
}

static void poll_pen(void) {
    char path[512], line[128];
    snprintf(path, sizeof path, "%s/pen", dir ? dir : "");
    FILE *f = fopen(path, "r");
    if (!f) {
        return;
    }
    while (fgets(line, sizeof line, f)) {
        line[strcspn(line, "\n")] = '\0';
        run_pen_command(line);
    }
    fclose(f);
    unlink(path);
}

static int consume(const char *name) {
    if (!dir) {
        dir = getenv("XDG_RUNTIME_DIR");
    }
    if (!dir) {
        return 0;
    }
    char path[512];
    snprintf(path, sizeof path, "%s/%s", dir, name);
    return unlink(path) == 0;
}

static int on_timer(void *data) {
    (void)data;
    char name[128];
    static const uint32_t keys[] = {1 /* Esc */, 28 /* Enter */, 30 /* A */, 48 /* B */, 58 /* Caps Lock */};
    for (size_t i = 0; i < sizeof keys / sizeof keys[0]; i++) {
        snprintf(name, sizeof name, "key-%u", keys[i]);
        if (consume(name)) {
            tap_on(&kb, keys[i]);
        }
        snprintf(name, sizeof name, "down-%u", keys[i]);
        if (consume(name)) {
            press_on(&kb, keys[i], 1);
        }
        snprintf(name, sizeof name, "up-%u", keys[i]);
        if (consume(name)) {
            press_on(&kb, keys[i], 0);
        }
        snprintf(name, sizeof name, "kb2-key-%u", keys[i]);
        if (consume(name)) {
            tap_on(&kb2, keys[i]);
        }
    }
    for (int i = 0; i < MAX_OUTPUTS; i++) {
        if (!outputs[i].output) {
            continue;
        }
        snprintf(name, sizeof name, "unplug-%s", outputs[i].output->name);
        if (consume(name)) {
            fprintf(stderr, "SHIM: unplugging %s\n", outputs[i].output->name);
            wlr_output_destroy(outputs[i].output);
        }
    }
    poll_pen();
    if (consume("spam-gl-lost")) {
        for (int i = 0; i < 50; i++) {
            _wlr_log(WLR_ERROR, "[GLES2] GL_CONTEXT_LOST in glDrawArrays()");
        }
        fprintf(stderr, "SHIM: spammed gl lost\n");
    }
    if (current_renderer && consume("renderer-lost")) {
        fprintf(stderr, "SHIM: emitted renderer lost\n");
        wl_signal_emit_mutable(&current_renderer->events.lost, NULL);
    }
    wl_event_source_timer_update(timer, 50);
    return 0;
}

static void track_renderer(struct wlr_renderer *r) {
    if (!r) {
        return;
    }
    if (current_renderer) {
        wl_list_remove(&renderer_destroy.link);
    }
    current_renderer = r;
    renderer_destroy.notify = handle_renderer_destroy;
    wl_signal_add(&r->events.destroy, &renderer_destroy);
}

#if WLR_HAS_VULKAN_RENDERER
struct wlr_renderer *wlr_vk_renderer_create_with_drm_fd(int drm_fd) {
    struct wlr_renderer *(*real)(int) = dlsym(RTLD_NEXT, "wlr_vk_renderer_create_with_drm_fd");
    if (consume("fail-next-vk-renderer")) {
        fprintf(stderr, "SHIM: failing wlr_vk_renderer_create_with_drm_fd\n");
        return NULL;
    }
    struct wlr_renderer *r = real(drm_fd);
    track_renderer(r);
    return r;
}
#endif

struct wlr_renderer *wlr_renderer_autocreate(struct wlr_backend *backend) {
    struct wlr_renderer *(*real)(struct wlr_backend *) = dlsym(RTLD_NEXT, "wlr_renderer_autocreate");
    if (consume("fail-next-renderer")) {
        fprintf(stderr, "SHIM: failing wlr_renderer_autocreate\n");
        return NULL;
    }
    struct wlr_renderer *r = real(backend);
    track_renderer(r);
    return r;
}

static int shim_vrr_mode(const char *name) {
    if (!name || !name[0]) {
        return 0;
    }
    const char *spec = getenv("BIOME_SHIM_VRR_MODE");
    if (!spec || !spec[0]) {
        return 0;
    }
    const size_t name_len = strlen(name);
    const char *p = spec;
    while (*p) {
        const char *comma = strchr(p, ',');
        const size_t entry_len = comma ? (size_t)(comma - p) : strlen(p);
        if (entry_len > name_len + 1 && strncmp(p, name, name_len) == 0 && p[name_len] == '=') {
            const char *val = p + name_len + 1;
            const size_t val_len = entry_len - (name_len + 1);
            if (val_len == 2 && strncmp(val, "ok", 2) == 0) {
                return 1;
            }
            if (val_len == 6 && strncmp(val, "reject", 6) == 0) {
                return 2;
            }
            return 0;
        }
        if (!comma) {
            break;
        }
        p = comma + 1;
    }
    return 0;
}

static void shim_apply_output_edid(struct wlr_output *output) {
    if (!output->name || output->global != NULL) {
        return;
    }
    const char *spec = getenv("BIOME_SHIM_OUTPUT_EDID");
    if (!spec || !spec[0]) {
        return;
    }
    const size_t name_len = strlen(output->name);
    const char *p = spec;
    while (*p) {
        const char *comma = strchr(p, ',');
        const size_t entry_len = comma ? (size_t)(comma - p) : strlen(p);
        if (entry_len > name_len + 1 && strncmp(p, output->name, name_len) == 0 && p[name_len] == '=') {
            char buf[128];
            const size_t val_len = entry_len - (name_len + 1);
            if (val_len < sizeof(buf)) {
                memcpy(buf, p + name_len + 1, val_len);
                buf[val_len] = '\0';
                int pw = 0, ph = 0, mw = 0, mh = 0;
                char rename[32] = "";
                if (sscanf(buf, "%dx%d@%dx%d:%31s", &pw, &ph, &mw, &mh, rename) >= 4) {
                    output->width = pw;
                    output->height = ph;
                    output->phys_width = mw;
                    output->phys_height = mh;
                    if (rename[0]) {
                        wlr_output_set_name(output, rename);
                    }
                    fprintf(stderr, "SHIM: edid %s %dx%d %dx%dmm\n", output->name, pw, ph, mw, mh);
                }
            }
            return;
        }
        if (!comma) {
            break;
        }
        p = comma + 1;
    }
}

bool wlr_output_init_render(struct wlr_output *output, struct wlr_allocator *allocator,
                            struct wlr_renderer *renderer) {
    bool (*real)(struct wlr_output *, struct wlr_allocator *, struct wlr_renderer *) =
        dlsym(RTLD_NEXT, "wlr_output_init_render");
    bool ok = real(output, allocator, renderer);
    if (ok) {
        shim_apply_output_edid(output);
        if (shim_vrr_mode(output->name) != 0) {
            output->adaptive_sync_supported = true;
        }
    }
    return ok;
}

bool wlr_output_test_state(struct wlr_output *output, const struct wlr_output_state *state) {
    bool (*real)(struct wlr_output *, const struct wlr_output_state *) =
        dlsym(RTLD_NEXT, "wlr_output_test_state");
    const int mode = shim_vrr_mode(output->name);
    if (mode != 0 && (state->committed & WLR_OUTPUT_STATE_ADAPTIVE_SYNC_ENABLED)) {
        if (mode == 2 && state->adaptive_sync_enabled) {
            fprintf(stderr, "SHIM: vrr-reject %s test\n", output->name);
            return false;
        }
        struct wlr_output_state copy = *state;
        copy.committed &= ~WLR_OUTPUT_STATE_ADAPTIVE_SYNC_ENABLED;
        return real(output, &copy);
    }
    return real(output, state);
}

bool wlr_output_commit_state(struct wlr_output *output, const struct wlr_output_state *state) {
    bool (*real)(struct wlr_output *, const struct wlr_output_state *) =
        dlsym(RTLD_NEXT, "wlr_output_commit_state");
    const int mode = shim_vrr_mode(output->name);
    if (mode != 0 && (state->committed & WLR_OUTPUT_STATE_ADAPTIVE_SYNC_ENABLED)) {
        if (mode == 2 && state->adaptive_sync_enabled) {
            fprintf(stderr, "SHIM: vrr-reject %s commit\n", output->name);
            return false;
        }
        struct wlr_output_state copy = *state;
        copy.committed &= ~WLR_OUTPUT_STATE_ADAPTIVE_SYNC_ENABLED;
        bool ok = real(output, &copy);
        if (ok) {
            enum wlr_output_adaptive_sync_status next = state->adaptive_sync_enabled
                ? WLR_OUTPUT_ADAPTIVE_SYNC_ENABLED : WLR_OUTPUT_ADAPTIVE_SYNC_DISABLED;
            if (output->adaptive_sync_status != next) {
                output->adaptive_sync_status = next;
                fprintf(stderr, "SHIM: vrr-commit %s %s\n", output->name,
                        state->adaptive_sync_enabled ? "enabled" : "disabled");
            }
        }
        return ok;
    }
    return real(output, state);
}

static bool shim_backend_op(struct wlr_backend *backend,
                            const struct wlr_backend_output_state *states, size_t states_len,
                            bool commit) {
    bool (*real)(struct wlr_backend *, const struct wlr_backend_output_state *, size_t) =
        dlsym(RTLD_NEXT, commit ? "wlr_backend_commit" : "wlr_backend_test");
    if (states_len == 0) {
        return real(backend, states, states_len);
    }
    struct wlr_backend_output_state *copy = calloc(states_len, sizeof(*copy));
    if (!copy) {
        return false;
    }
    for (size_t i = 0; i < states_len; i++) {
        copy[i] = states[i];
        const int mode = shim_vrr_mode(states[i].output->name);
        if (mode != 0 && (states[i].base.committed & WLR_OUTPUT_STATE_ADAPTIVE_SYNC_ENABLED)) {
            if (mode == 2 && states[i].base.adaptive_sync_enabled) {
                fprintf(stderr, "SHIM: vrr-reject %s %s\n", states[i].output->name,
                        commit ? "backend-commit" : "backend-test");
                free(copy);
                return false;
            }
            copy[i].base.committed &= ~WLR_OUTPUT_STATE_ADAPTIVE_SYNC_ENABLED;
        }
    }
    bool ok = real(backend, copy, states_len);
    if (ok && commit) {
        for (size_t i = 0; i < states_len; i++) {
            const int mode = shim_vrr_mode(states[i].output->name);
            if (mode != 0 && (states[i].base.committed & WLR_OUTPUT_STATE_ADAPTIVE_SYNC_ENABLED)) {
                enum wlr_output_adaptive_sync_status next = states[i].base.adaptive_sync_enabled
                    ? WLR_OUTPUT_ADAPTIVE_SYNC_ENABLED : WLR_OUTPUT_ADAPTIVE_SYNC_DISABLED;
                if (states[i].output->adaptive_sync_status != next) {
                    states[i].output->adaptive_sync_status = next;
                    fprintf(stderr, "SHIM: vrr-commit %s %s\n", states[i].output->name,
                            states[i].base.adaptive_sync_enabled ? "enabled" : "disabled");
                }
            }
        }
    }
    free(copy);
    return ok;
}

bool wlr_backend_test(struct wlr_backend *backend,
                      const struct wlr_backend_output_state *states, size_t states_len) {
    return shim_backend_op(backend, states, states_len, false);
}

bool wlr_backend_commit(struct wlr_backend *backend,
                        const struct wlr_backend_output_state *states, size_t states_len) {
    return shim_backend_op(backend, states, states_len, true);
}

struct wl_display *wl_display_create(void) {
    struct wl_display *(*real)(void) = dlsym(RTLD_NEXT, "wl_display_create");
    display = real();
    return display;
}

bool wlr_backend_start(struct wlr_backend *backend) {
    bool (*real)(struct wlr_backend *) = dlsym(RTLD_NEXT, "wlr_backend_start");
    // The multi backend starts its children through this wrapper too.
    static int depth, done;
    if (depth > 0 || done) {
        return real(backend);
    }
    new_output.notify = handle_new_output;
    wl_signal_add(&backend->events.new_output, &new_output);
    depth++;
    bool ok = real(backend);
    depth--;
    done = 1;
    wl_list_remove(&new_output.link);
    dir = getenv("XDG_RUNTIME_DIR");
    main_backend = backend;
    wlr_keyboard_init(&kb, &kb_impl, "test-kb");
    wl_signal_emit(&backend->events.new_input, &kb.base);
    wlr_keyboard_init(&kb2, &kb_impl, "test-kb-2");
    wl_signal_emit(&backend->events.new_input, &kb2.base);
    timer = wl_event_loop_add_timer(wl_display_get_event_loop(display), on_timer, NULL);
    wl_event_source_timer_update(timer, 50);
    fprintf(stderr, "SHIM: ready\n");
    return ok;
}
