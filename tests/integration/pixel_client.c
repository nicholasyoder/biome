// SPDX-License-Identifier: LGPL-3.0-or-later
//
// pixel_client <width> <height> [ssd]
// Maps a window drawn at the output's exact fractional scale with noise, which
// any resampling changes. For each line "check <label>" on stdin it captures
// the first output and prints "<label> exact WxH end X,Y" (buffer size, and where
// its visible pixels end) if they arrived unscaled, else "<label> inexact WxH"
// after a few tries. The last row and column may be cut off. With ssd it adds
// "<label> frame exact" or "<label> frame <problem>" (see frame_problem). Also logs
// "toplevel-size WxH" (logical) per configure.
#define _GNU_SOURCE
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>
#include <wayland-client.h>

#include "ext-image-capture-source-v1-client-protocol.h"
#include "ext-image-copy-capture-v1-client-protocol.h"
#include "fractional-scale-v1-client-protocol.h"
#include "viewporter-client-protocol.h"
#include "xdg-decoration-unstable-v1-client-protocol.h"
#include "xdg-shell-client-protocol.h"

static struct wl_display *display;
static struct wl_compositor *compositor;
static struct wl_shm *shm;
static struct wl_output *output;
static struct xdg_wm_base *wm_base;
static struct zxdg_decoration_manager_v1 *decoration_manager;
static struct wp_viewporter *viewporter;
static struct wp_fractional_scale_manager_v1 *scale_manager;
static struct ext_output_image_capture_source_manager_v1 *source_manager;
static struct ext_image_copy_capture_manager_v1 *capture_manager;

static struct wl_surface *surface;
static struct wp_viewport *viewport;
static int floating_width, floating_height; // logical
static int width, height;
static uint32_t scale120 = 120;
static int buffer_width, buffer_height;

static void fail(const char *what) {
    fprintf(stderr, "pixel_client: %s\n", what);
    exit(1);
}

// ---- pattern ----
// Seeded with the size, so a frame from before a resize never matches.
static uint32_t noise(uint32_t x, uint32_t y, uint32_t w, uint32_t h) {
    uint32_t v = x * 0x9e3779b1u ^ y * 0x85ebca77u ^ (w << 16 | h);
    v = (v ^ v >> 15) * 0x2c1b3c6du;
    v = (v ^ v >> 12) * 0x297a2d39u;
    return (v ^ v >> 15) & 0xffffff;
}

static struct wl_buffer *create_buffer(int w, int h, uint32_t **pixels) {
    const size_t size = (size_t)w * h * 4;
    int fd = memfd_create("pixels", MFD_CLOEXEC);
    if (fd < 0 || ftruncate(fd, (off_t)size) < 0) fail("memfd");
    *pixels = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (*pixels == MAP_FAILED) fail("mmap");
    struct wl_shm_pool *pool = wl_shm_create_pool(shm, fd, (int32_t)size);
    struct wl_buffer *buffer = wl_shm_pool_create_buffer(pool, 0, w, h, w * 4, WL_SHM_FORMAT_XRGB8888);
    wl_shm_pool_destroy(pool);
    close(fd);
    return buffer;
}

static void buffer_release(void *data, struct wl_buffer *buffer) {
    (void)data;
    wl_buffer_destroy(buffer);
}
static const struct wl_buffer_listener buffer_listener = {buffer_release};

static void draw(void) {
    // wp-fractional-scale-v1: round half away from zero.
    buffer_width = (int)((width * scale120 + 60) / 120);
    buffer_height = (int)((height * scale120 + 60) / 120);
    uint32_t *pixels;
    struct wl_buffer *buffer = create_buffer(buffer_width, buffer_height, &pixels);
    for (int y = 0; y < buffer_height; y++) {
        for (int x = 0; x < buffer_width; x++) {
            pixels[(size_t)y * buffer_width + x] = noise(x, y, buffer_width, buffer_height);
        }
    }
    munmap(pixels, (size_t)buffer_width * buffer_height * 4);
    wl_buffer_add_listener(buffer, &buffer_listener, NULL);
    wp_viewport_set_destination(viewport, width, height);
    wl_surface_attach(surface, buffer, 0, 0);
    wl_surface_damage_buffer(surface, 0, 0, INT32_MAX, INT32_MAX);
    wl_surface_commit(surface);
}

// ---- capture ----
static struct {
    int width, height, constraints_done, finished, failed;
} capture;

static void session_buffer_size(void *d, struct ext_image_copy_capture_session_v1 *s, uint32_t w, uint32_t h) {
    (void)d; (void)s;
    capture.width = (int)w;
    capture.height = (int)h;
}
static void session_shm_format(void *d, struct ext_image_copy_capture_session_v1 *s, uint32_t f) {
    (void)d; (void)s; (void)f;
}
static void session_dmabuf_device(void *d, struct ext_image_copy_capture_session_v1 *s, struct wl_array *a) {
    (void)d; (void)s; (void)a;
}
static void session_dmabuf_format(void *d, struct ext_image_copy_capture_session_v1 *s, uint32_t f,
                                  struct wl_array *a) {
    (void)d; (void)s; (void)f; (void)a;
}
static void session_done(void *d, struct ext_image_copy_capture_session_v1 *s) {
    (void)d; (void)s;
    capture.constraints_done = 1;
}
static void session_stopped(void *d, struct ext_image_copy_capture_session_v1 *s) {
    (void)d; (void)s;
    fail("capture stopped");
}
static const struct ext_image_copy_capture_session_v1_listener session_listener = {
    session_buffer_size, session_shm_format, session_dmabuf_device,
    session_dmabuf_format, session_done, session_stopped,
};

static void frame_transform(void *d, struct ext_image_copy_capture_frame_v1 *f, uint32_t t) {
    (void)d; (void)f; (void)t;
}
static void frame_damage(void *d, struct ext_image_copy_capture_frame_v1 *f, int32_t x, int32_t y, int32_t w,
                         int32_t h) {
    (void)d; (void)f; (void)x; (void)y; (void)w; (void)h;
}
static void frame_time(void *d, struct ext_image_copy_capture_frame_v1 *f, uint32_t hi, uint32_t lo, uint32_t ns) {
    (void)d; (void)f; (void)hi; (void)lo; (void)ns;
}
static void frame_ready(void *d, struct ext_image_copy_capture_frame_v1 *f) {
    (void)d; (void)f;
    capture.finished = 1;
}
static void frame_failed(void *d, struct ext_image_copy_capture_frame_v1 *f, uint32_t reason) {
    (void)d; (void)f; (void)reason;
    capture.finished = capture.failed = 1;
}
static const struct ext_image_copy_capture_frame_v1_listener frame_listener = {
    frame_transform, frame_damage, frame_time, frame_ready, frame_failed,
};

static int start_x, start_y, end_x, end_y;

static int window_at(const uint32_t *screen, int left, int top) {
    int last_row = 1, last_column = 1;
    for (int y = 0; y < buffer_height; y++) {
        for (int x = 0; x < buffer_width; x++) {
            const int inside = left + x < capture.width && top + y < capture.height;
            if (inside && (screen[(size_t)(top + y) * capture.width + left + x] & 0xffffff) ==
                    noise(x, y, buffer_width, buffer_height)) {
                continue;
            }
            if (x < buffer_width - 1 && y < buffer_height - 1) return 0;
            if (x < buffer_width - 1) last_row = 0;
            if (y < buffer_height - 1) last_column = 0;
        }
    }
    start_x = left;
    start_y = top;
    end_x = left + buffer_width - !last_column;
    end_y = top + buffer_height - !last_row;
    return 1;
}

// ---- frame ----
// The scenario's theme draws the frame in these flat colours only, so a blend
// means resampling.
enum { FRAME_FILL = 0x00ff00, FRAME_OUTLINE = 0x0000ff, FRAME_BUTTON = 0xff0000 };
#define OUTLINE_WIDTH 4 // logical

static int check_frame;
static char frame_result[128];

// Qt's rasterizer can be a level off; a resampled edge is off by far more.
static int is(uint32_t colour, uint32_t expected) {
    for (int shift = 0; shift < 24; shift += 8) {
        if (abs((int)(colour >> shift & 0xff) - (int)(expected >> shift & 0xff)) > 2) return 0;
    }
    return 1;
}

static int in_frame(uint32_t colour) {
    return is(colour, FRAME_FILL) || is(colour, FRAME_OUTLINE) || is(colour, FRAME_BUTTON);
}

// Everything around the window must be a frame colour, with an unbroken outline
// of full width and nothing blended just outside it (where the screen edge doesn't cut it off).
static void frame_problem(const uint32_t *screen) {
#define AT(x, y) (screen[(size_t)(y) * capture.width + (x)] & 0xffffff)
    const int mid_x = (start_x + end_x) / 2, mid_y = (start_y + end_y) / 2;
    int left = start_x, right = end_x, top = start_y, bottom = end_y;
    while (left > 0 && in_frame(AT(left - 1, mid_y))) left--;
    while (right < capture.width && in_frame(AT(right, mid_y))) right++;
    while (top > 0 && in_frame(AT(mid_x, top - 1))) top--;
    while (bottom < capture.height && in_frame(AT(mid_x, bottom))) bottom++;
    const int whole = left > 0 && top > 0 && right < capture.width && bottom < capture.height;
    if (whole) {
        const int width = (int)(OUTLINE_WIDTH * scale120 / 120);
        int l = 0, r = 0, t = 0, b = 0;
        while (left + l < start_x && is(AT(left + l, mid_y), FRAME_OUTLINE)) l++;
        while (right - r > end_x && is(AT(right - 1 - r, mid_y), FRAME_OUTLINE)) r++;
        while (top + t < start_y && is(AT(mid_x, top + t), FRAME_OUTLINE)) t++;
        while (bottom - b > end_y && is(AT(mid_x, bottom - 1 - b), FRAME_OUTLINE)) b++;
        if (l != width || r != width || t != width || b != width) {
            snprintf(frame_result, sizeof frame_result, "outline %d,%d,%d,%d wide, not %d", l, t, r, b, width);
            return;
        }
    }
    int buttons = 0;
    for (int y = top - whole; y < bottom + whole; y++) {
        for (int x = left - whole; x < right + whole; x++) {
            if (x >= start_x && x < end_x && y >= start_y && y < end_y) continue;
            const uint32_t colour = AT(x, y);
            const int outside = x < left || y < top || x >= right || y >= bottom;
            const int edge = x == left || y == top || x == right - 1 || y == bottom - 1;
            const char *problem = NULL;
            if (outside) {
                if (colour != 0) problem = "spills";
            } else if (!in_frame(colour)) {
                problem = "blended";
            } else if (whole && edge && !is(colour, FRAME_OUTLINE)) {
                problem = "outline broken";
            }
            if (problem != NULL) {
                snprintf(frame_result, sizeof frame_result, "%s at %d,%d (%06x) in %d,%d-%d,%d", problem, x, y,
                         colour, left, top, right, bottom);
                return;
            }
            buttons += is(colour, FRAME_BUTTON);
        }
    }
#undef AT
    snprintf(frame_result, sizeof frame_result, "%s", buttons > 0 ? "exact" : "missing");
}

static int screen_has_window(void) {
    memset(&capture, 0, sizeof capture);
    struct ext_image_capture_source_v1 *source =
        ext_output_image_capture_source_manager_v1_create_source(source_manager, output);
    struct ext_image_copy_capture_session_v1 *session =
        ext_image_copy_capture_manager_v1_create_session(capture_manager, source, 0);
    ext_image_copy_capture_session_v1_add_listener(session, &session_listener, NULL);
    while (!capture.constraints_done) {
        if (wl_display_dispatch(display) < 0) fail("disconnected");
    }
    uint32_t *screen;
    struct wl_buffer *buffer = create_buffer(capture.width, capture.height, &screen);
    struct ext_image_copy_capture_frame_v1 *frame = ext_image_copy_capture_session_v1_create_frame(session);
    ext_image_copy_capture_frame_v1_add_listener(frame, &frame_listener, NULL);
    ext_image_copy_capture_frame_v1_attach_buffer(frame, buffer);
    ext_image_copy_capture_frame_v1_damage_buffer(frame, 0, 0, capture.width, capture.height);
    ext_image_copy_capture_frame_v1_capture(frame);
    while (!capture.finished) {
        if (wl_display_dispatch(display) < 0) fail("disconnected");
    }
    int found = 0;
    for (int y = 0; !capture.failed && !found && y + buffer_height - 1 <= capture.height; y++) {
        for (int x = 0; !found && x + buffer_width - 1 <= capture.width; x++) {
            found = window_at(screen, x, y);
        }
    }
    if (found && check_frame) frame_problem(screen);
    munmap(screen, (size_t)capture.width * capture.height * 4);
    ext_image_copy_capture_frame_v1_destroy(frame);
    ext_image_copy_capture_session_v1_destroy(session);
    ext_image_capture_source_v1_destroy(source);
    wl_buffer_destroy(buffer);
    return found;
}

static void check(const char *label) {
    int exact = 0;
    // The last commit may not have been composited yet.
    for (int i = 0; i < 10; i++) {
        exact = screen_has_window();
        if (exact && (!check_frame || !strcmp(frame_result, "exact"))) break;
        usleep(50000);
        wl_display_roundtrip(display);
    }
    if (exact) {
        printf("%s exact %dx%d end %d,%d\n", label, buffer_width, buffer_height, end_x, end_y);
    } else {
        printf("%s inexact %dx%d\n", label, buffer_width, buffer_height);
    }
    if (check_frame) printf("%s frame %s\n", label, frame_result[0] ? frame_result : "not found");
    frame_result[0] = '\0';
}

// ---- window ----
static void wm_ping(void *d, struct xdg_wm_base *wm, uint32_t serial) {
    (void)d;
    xdg_wm_base_pong(wm, serial);
}
static const struct xdg_wm_base_listener wm_listener = {wm_ping};

static void preferred_scale(void *d, struct wp_fractional_scale_v1 *f, uint32_t scale) {
    (void)d; (void)f;
    if (scale != scale120) {
        scale120 = scale;
        if (buffer_width > 0) draw();
    }
}
static const struct wp_fractional_scale_v1_listener scale_listener = {preferred_scale};

static void toplevel_configure(void *d, struct xdg_toplevel *t, int32_t w, int32_t h, struct wl_array *states) {
    (void)d; (void)t; (void)states;
    width = w > 0 ? w : floating_width;
    height = h > 0 ? h : floating_height;
    printf("toplevel-size %dx%d\n", width, height);
}
static void toplevel_close(void *d, struct xdg_toplevel *t) {
    (void)d; (void)t;
    exit(0);
}
static const struct xdg_toplevel_listener toplevel_listener = {
    .configure = toplevel_configure,
    .close = toplevel_close,
};

static void surface_configure(void *d, struct xdg_surface *s, uint32_t serial) {
    (void)d;
    xdg_surface_ack_configure(s, serial);
    draw();
}
static const struct xdg_surface_listener xdg_surface_listener = {surface_configure};

static void registry_global(void *d, struct wl_registry *r, uint32_t name, const char *iface, uint32_t version) {
    (void)d; (void)version;
#define BIND(var, interface, v) \
    if (!strcmp(iface, interface.name) && var == NULL) var = wl_registry_bind(r, name, &interface, v)
    BIND(compositor, wl_compositor_interface, 4);
    BIND(shm, wl_shm_interface, 1);
    BIND(output, wl_output_interface, 1);
    BIND(wm_base, xdg_wm_base_interface, 1);
    BIND(decoration_manager, zxdg_decoration_manager_v1_interface, 1);
    BIND(viewporter, wp_viewporter_interface, 1);
    BIND(scale_manager, wp_fractional_scale_manager_v1_interface, 1);
    BIND(source_manager, ext_output_image_capture_source_manager_v1_interface, 1);
    BIND(capture_manager, ext_image_copy_capture_manager_v1_interface, 1);
#undef BIND
}
static void registry_remove(void *d, struct wl_registry *r, uint32_t name) {
    (void)d; (void)r; (void)name;
}
static const struct wl_registry_listener registry_listener = {registry_global, registry_remove};

int main(int argc, char **argv) {
    if (argc < 3) fail("usage: pixel_client <width> <height> [ssd]");
    floating_width = atoi(argv[1]);
    floating_height = atoi(argv[2]);
    check_frame = argc > 3 && !strcmp(argv[3], "ssd");
    setvbuf(stdout, NULL, _IOLBF, 0);

    display = wl_display_connect(NULL);
    if (display == NULL) fail("cannot connect");
    wl_registry_add_listener(wl_display_get_registry(display), &registry_listener, NULL);
    wl_display_roundtrip(display);
    if (!compositor || !shm || !output || !wm_base || !decoration_manager || !viewporter || !scale_manager ||
            !source_manager || !capture_manager) {
        fail("missing globals");
    }
    xdg_wm_base_add_listener(wm_base, &wm_listener, NULL);
    surface = wl_compositor_create_surface(compositor);
    viewport = wp_viewporter_get_viewport(viewporter, surface);
    wp_fractional_scale_v1_add_listener(
        wp_fractional_scale_manager_v1_get_fractional_scale(scale_manager, surface), &scale_listener, NULL);
    struct xdg_surface *xdg_surface = xdg_wm_base_get_xdg_surface(wm_base, surface);
    xdg_surface_add_listener(xdg_surface, &xdg_surface_listener, NULL);
    struct xdg_toplevel *toplevel = xdg_surface_get_toplevel(xdg_surface);
    xdg_toplevel_add_listener(toplevel, &toplevel_listener, NULL);
    xdg_toplevel_set_title(toplevel, "pixels");
    zxdg_toplevel_decoration_v1_set_mode(
        zxdg_decoration_manager_v1_get_toplevel_decoration(decoration_manager, toplevel),
        check_frame ? ZXDG_TOPLEVEL_DECORATION_V1_MODE_SERVER_SIDE
                    : ZXDG_TOPLEVEL_DECORATION_V1_MODE_CLIENT_SIDE);
    wl_surface_commit(surface);
    for (int i = 0; i < 3; i++) wl_display_roundtrip(display);
    printf("ready\n");

    char line[64];
    size_t used = 0;
    for (;;) {
        while (wl_display_prepare_read(display) != 0) wl_display_dispatch_pending(display);
        wl_display_flush(display);
        struct pollfd fds[2] = {{wl_display_get_fd(display), POLLIN, 0}, {STDIN_FILENO, POLLIN, 0}};
        poll(fds, 2, -1);
        if (fds[0].revents) {
            if (wl_display_read_events(display) < 0) return 1;
            wl_display_dispatch_pending(display);
        } else {
            wl_display_cancel_read(display);
        }
        if (fds[1].revents) {
            char ch;
            if (read(STDIN_FILENO, &ch, 1) != 1) return 0;
            if (ch != '\n' && used + 1 < sizeof line) {
                line[used++] = ch;
                continue;
            }
            line[used] = '\0';
            used = 0;
            if (!strncmp(line, "check ", 6)) check(line + 6);
        }
    }
}
