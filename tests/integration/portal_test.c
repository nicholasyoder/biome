// SPDX-License-Identifier: LGPL-3.0-or-later
//
// GDBus test client for Biome's org.freedesktop.impl.portal.GlobalShortcuts
// backend (matches xdg-desktop-portal's real GLib/GDBus wire layer).
//   suite  verify signatures, properties, bind policy, collisions, Close, and disconnect cleanup
//   watch  bind CTRL+ALT+k ("chord") and LOGO ("tap"), print Activated/Deactivated events

#include <gio/gio.h>
#include <glib-unix.h>

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char *kBusName = "org.freedesktop.impl.portal.desktop.biome";
static const char *kPortalPath = "/org/freedesktop/portal/desktop";
static const char *kPortalIface = "org.freedesktop.impl.portal.GlobalShortcuts";
static const char *kSessionIface = "org.freedesktop.impl.portal.Session";
static const char *kPropsIface = "org.freedesktop.DBus.Properties";

static void die(const char *msg) {
    fprintf(stderr, "FAIL: %s\n", msg);
    exit(1);
}

static void die_err(const char *what, GError *err) {
    fprintf(stderr, "FAIL: %s: %s\n", what, err ? err->message : "(null)");
    exit(1);
}

static bool wait_for_owner(GDBusConnection *bus, int timeout_ms) {
    for (int elapsed = 0; elapsed < timeout_ms; elapsed += 50) {
        GError *err = NULL;
        GVariant *res = g_dbus_connection_call_sync(
            bus, "org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus",
            "NameHasOwner", g_variant_new("(s)", kBusName), G_VARIANT_TYPE("(b)"),
            G_DBUS_CALL_FLAGS_NONE, 2000, NULL, &err);
        if (res) {
            gboolean owned = FALSE;
            g_variant_get(res, "(b)", &owned);
            g_variant_unref(res);
            if (owned) {
                return true;
            }
        } else {
            g_clear_error(&err);
        }
        g_usleep(50000);
    }
    return false;
}

static GVariant *call_portal(GDBusConnection *bus, const char *method, GVariant *params,
                             const GVariantType *reply_type) {
    GError *err = NULL;
    GVariant *res = g_dbus_connection_call_sync(
        bus, kBusName, kPortalPath, kPortalIface, method, params, reply_type,
        G_DBUS_CALL_FLAGS_NONE, 3000, NULL, &err);
    if (!res) {
        die_err(method, err);
    }
    return res;
}

static void create_session(GDBusConnection *bus, const char *req, const char *sess) {
    GVariantBuilder opts;
    g_variant_builder_init(&opts, G_VARIANT_TYPE("a{sv}"));
    GVariant *res = call_portal(bus, "CreateSession",
        g_variant_new("(oosa{sv})", req, sess, "test-app", &opts),
        G_VARIANT_TYPE("(ua{sv})"));
    guint32 code = 99;
    GVariant *results = NULL;
    g_variant_get(res, "(u@a{sv})", &code, &results);
    if (code != 0 || g_variant_n_children(results) != 0) {
        die("CreateSession did not return (0, {})");
    }
    g_variant_unref(results);
    g_variant_unref(res);
}

static void close_session(GDBusConnection *bus, const char *sess) {
    GError *err = NULL;
    GVariant *res = g_dbus_connection_call_sync(
        bus, kBusName, sess, kSessionIface, "Close", NULL, G_VARIANT_TYPE("()"),
        G_DBUS_CALL_FLAGS_NONE, 3000, NULL, &err);
    if (!res) {
        die_err("Session.Close", err);
    }
    g_variant_unref(res);
}

struct ShortcutReq {
    const char *id;
    const char *description; // NULL to omit key (tests optional description handling)
    const char *trigger;
};

static GVariant *build_shortcuts(const struct ShortcutReq *items, size_t count) {
    GVariantBuilder arr;
    g_variant_builder_init(&arr, G_VARIANT_TYPE("a(sa{sv})"));
    for (size_t i = 0; i < count; i++) {
        GVariantBuilder opts;
        g_variant_builder_init(&opts, G_VARIANT_TYPE("a{sv}"));
        if (items[i].description) {
            g_variant_builder_add(&opts, "{sv}", "description",
                g_variant_new_string(items[i].description));
        }
        if (items[i].trigger) {
            g_variant_builder_add(&opts, "{sv}", "preferred_trigger",
                g_variant_new_string(items[i].trigger));
        }
        g_variant_builder_add(&arr, "(sa{sv})", items[i].id, &opts);
    }
    return g_variant_builder_end(&arr);
}

static GVariant *bind_shortcuts(GDBusConnection *bus, const char *req, const char *sess,
                                const struct ShortcutReq *items, size_t count,
                                guint32 expected_code) {
    GVariantBuilder opts;
    g_variant_builder_init(&opts, G_VARIANT_TYPE("a{sv}"));
    GVariant *res = call_portal(bus, "BindShortcuts",
        g_variant_new("(oo@a(sa{sv})sa{sv})", req, sess, build_shortcuts(items, count), "", &opts),
        G_VARIANT_TYPE("(ua{sv})"));
    guint32 code = 99;
    GVariant *results = NULL;
    g_variant_get(res, "(u@a{sv})", &code, &results);
    g_variant_unref(res);
    if (code != expected_code) {
        fprintf(stderr, "FAIL: BindShortcuts returned %u, expected %u\n", code, expected_code);
        exit(1);
    }
    return results;
}

static bool find_shortcut(GVariant *results, const char *id,
                          const char *want_desc, const char *want_trig) {
    GVariant *arr = g_variant_lookup_value(results, "shortcuts", G_VARIANT_TYPE("a(sa{sv})"));
    if (!arr) {
        return false;
    }
    bool found = false;
    GVariantIter iter;
    g_variant_iter_init(&iter, arr);
    const char *sid = NULL;
    GVariant *sopts = NULL;
    while (g_variant_iter_next(&iter, "(&s@a{sv})", &sid, &sopts)) {
        if (strcmp(sid, id) == 0) {
            const char *desc = NULL;
            const char *trig = NULL;
            bool ok = true;
            if (want_desc) {
                ok = ok && g_variant_lookup(sopts, "description", "&s", &desc)
                     && strcmp(desc, want_desc) == 0;
            }
            if (want_trig) {
                ok = ok && g_variant_lookup(sopts, "trigger_description", "&s", &trig)
                     && strcmp(trig, want_trig) == 0;
            }
            found = ok;
            g_variant_unref(sopts);
            break;
        }
        g_variant_unref(sopts);
    }
    g_variant_unref(arr);
    return found;
}

static size_t shortcut_count(GVariant *results) {
    GVariant *arr = g_variant_lookup_value(results, "shortcuts", G_VARIANT_TYPE("a(sa{sv})"));
    if (!arr) {
        die("results missing shortcuts array");
    }
    size_t n = g_variant_n_children(arr);
    g_variant_unref(arr);
    return n;
}

static int run_suite(GDBusConnection *bus) {
    // 1. Interface version property.
    GError *err = NULL;
    GVariant *ver = g_dbus_connection_call_sync(
        bus, kBusName, kPortalPath, kPropsIface, "Get",
        g_variant_new("(ss)", kPortalIface, "version"), G_VARIANT_TYPE("(v)"),
        G_DBUS_CALL_FLAGS_NONE, 3000, NULL, &err);
    if (!ver) {
        die_err("Properties.Get version", err);
    }
    GVariant *inner = NULL;
    g_variant_get(ver, "(v)", &inner);
    if (!g_variant_is_of_type(inner, G_VARIANT_TYPE_UINT32) || g_variant_get_uint32(inner) != 1) {
        die("GlobalShortcuts.version != uint32(1)");
    }
    g_variant_unref(inner);
    g_variant_unref(ver);

    // 2. CreateSession & Session.version property.
    create_session(bus, "/r/1", "/s/1");
    GVariant *sprops = g_dbus_connection_call_sync(
        bus, kBusName, "/s/1", kPropsIface, "GetAll",
        g_variant_new("(s)", kSessionIface), G_VARIANT_TYPE("(a{sv})"),
        G_DBUS_CALL_FLAGS_NONE, 3000, NULL, &err);
    if (!sprops) {
        die_err("Session GetAll", err);
    }
    GVariant *sdict = g_variant_get_child_value(sprops, 0);
    guint32 sver = 0;
    if (!g_variant_lookup(sdict, "version", "u", &sver) || sver != 1) {
        die("Session.version != uint32(1)");
    }
    g_variant_unref(sdict);
    g_variant_unref(sprops);

    // 3. ListShortcuts wire signature is (oo); (ooa{sv}) must be rejected.
    GVariantBuilder empty_opts;
    g_variant_builder_init(&empty_opts, G_VARIANT_TYPE("a{sv}"));
    GVariant *bad_sig = g_dbus_connection_call_sync(
        bus, kBusName, kPortalPath, kPortalIface, "ListShortcuts",
        g_variant_new("(ooa{sv})", "/r/bad", "/s/1", &empty_opts), NULL,
        G_DBUS_CALL_FLAGS_NONE, 3000, NULL, &err);
    if (bad_sig) {
        g_variant_unref(bad_sig);
        die("ListShortcuts unexpectedly accepted (ooa{sv})");
    }
    g_clear_error(&err);

    GVariant *list0 = call_portal(bus, "ListShortcuts",
        g_variant_new("(oo)", "/r/2", "/s/1"), G_VARIANT_TYPE("(ua{sv})"));
    guint32 code = 99;
    GVariant *res0 = NULL;
    g_variant_get(list0, "(u@a{sv})", &code, &res0);
    if (code != 0 || shortcut_count(res0) != 0) {
        die("initial ListShortcuts not empty");
    }
    g_variant_unref(res0);
    g_variant_unref(list0);

    // 4. BindShortcuts with description, then without description (optional on wire).
    const struct ShortcutReq bind1[] = {{"a", "A", "CTRL+ALT+k"}};
    GVariant *r1 = bind_shortcuts(bus, "/r/3", "/s/1", bind1, 1, 0);
    if (shortcut_count(r1) != 1 || !find_shortcut(r1, "a", "A", "Ctrl+Alt+k")) {
        die("BindShortcuts #1 mismatch");
    }
    g_variant_unref(r1);

    const struct ShortcutReq bind2[] = {{"b", NULL, "CTRL+ALT+j"}};
    GVariant *r2 = bind_shortcuts(bus, "/r/4", "/s/1", bind2, 1, 0);
    if (shortcut_count(r2) != 2 || !find_shortcut(r2, "a", "A", "Ctrl+Alt+k")
            || !find_shortcut(r2, "b", "", "Ctrl+Alt+j")) {
        die("BindShortcuts #2 (missing description) mismatch");
    }
    g_variant_unref(r2);

    // 5. Idempotency: re-binding an existing id keeps its existing trigger.
    const struct ShortcutReq bind_idem[] = {{"a", "Ignored", "CTRL+ALT+x"}};
    GVariant *r_idem = bind_shortcuts(bus, "/r/4b", "/s/1", bind_idem, 1, 0);
    if (shortcut_count(r_idem) != 2 || !find_shortcut(r_idem, "a", "A", "Ctrl+Alt+k")) {
        die("BindShortcuts idempotency failed");
    }
    g_variant_unref(r_idem);

    // 6. Bare-key policy, malformed triggers, collisions, and bare-modifier tap.
    const struct ShortcutReq policy[] = {
        {"bare_space", "sp", "space"},
        {"bare_a", "a", "a"},
        {"bare_ret", "ret", "Return"},
        {"shift_a", "sa", "SHIFT+a"},
        {"empty_part", "ep", "CTRL+"},
        {"dup_k", "dk", "CTRL+ALT+k"},
        {"builtin_ws", "ws", "CTRL+ALT+1"},
        {"fkey", "F12", "F12"},
        {"logo", "Menu", "LOGO"},
    };
    GVariant *r_pol = bind_shortcuts(bus, "/r/5", "/s/1", policy, G_N_ELEMENTS(policy), 0);
    if (shortcut_count(r_pol) != 4
            || !find_shortcut(r_pol, "a", "A", "Ctrl+Alt+k")
            || !find_shortcut(r_pol, "b", "", "Ctrl+Alt+j")
            || !find_shortcut(r_pol, "fkey", "F12", "F12")
            || !find_shortcut(r_pol, "logo", "Menu", "Meta (tap)")) {
        die("BindShortcuts policy/collision filtering mismatch");
    }
    g_variant_unref(r_pol);

    // 7. ListShortcuts reflects the bound set.
    GVariant *list1 = call_portal(bus, "ListShortcuts",
        g_variant_new("(oo)", "/r/6", "/s/1"), G_VARIANT_TYPE("(ua{sv})"));
    GVariant *res1 = NULL;
    g_variant_get(list1, "(u@a{sv})", &code, &res1);
    if (code != 0 || shortcut_count(res1) != 4) {
        die("ListShortcuts after binds mismatch");
    }
    g_variant_unref(res1);
    g_variant_unref(list1);

    // 8. ConfigureShortcuts succeeds (no-op, empty reply).
    g_variant_builder_init(&empty_opts, G_VARIANT_TYPE("a{sv}"));
    GVariant *cfg = call_portal(bus, "ConfigureShortcuts",
        g_variant_new("(osa{sv})", "/s/1", "", &empty_opts), G_VARIANT_TYPE("()"));
    g_variant_unref(cfg);

    // 9. Session.Close removes the session and rejects further calls with code 2.
    close_session(bus, "/s/1");
    GVariant *list_closed = call_portal(bus, "ListShortcuts",
        g_variant_new("(oo)", "/r/7", "/s/1"), G_VARIANT_TYPE("(ua{sv})"));
    GVariant *res_closed = NULL;
    g_variant_get(list_closed, "(u@a{sv})", &code, &res_closed);
    if (code != 2) {
        die("ListShortcuts on closed session did not return 2");
    }
    g_variant_unref(res_closed);
    g_variant_unref(list_closed);

    GVariant *r_closed = bind_shortcuts(bus, "/r/8", "/s/1", bind1, 1, 2);
    g_variant_unref(r_closed);

    // 10. Caller disconnect cleanup: a second connection's bindings must be freed on drop.
    const char *addr = g_getenv("DBUS_SESSION_BUS_ADDRESS");
    if (!addr || !*addr) {
        die("DBUS_SESSION_BUS_ADDRESS unset");
    }
    GDBusConnection *bus2 = g_dbus_connection_new_for_address_sync(
        addr,
        G_DBUS_CONNECTION_FLAGS_AUTHENTICATION_CLIENT
            | G_DBUS_CONNECTION_FLAGS_MESSAGE_BUS_CONNECTION,
        NULL, NULL, &err);
    if (!bus2) {
        die_err("connect second session bus", err);
    }
    create_session(bus2, "/r/20", "/s/2");
    const struct ShortcutReq bind_c2[] = {{"k2", "K2", "CTRL+ALT+k"}};
    GVariant *rc2 = bind_shortcuts(bus2, "/r/21", "/s/2", bind_c2, 1, 0);
    if (shortcut_count(rc2) != 1 || !find_shortcut(rc2, "k2", "K2", "Ctrl+Alt+k")) {
        die("closed trigger was not freed for second caller");
    }
    g_variant_unref(rc2);
    g_dbus_connection_close_sync(bus2, NULL, NULL);
    g_object_unref(bus2);

    create_session(bus, "/r/30", "/s/3");
    bool reclaimed = false;
    for (int i = 0; i < 60; i++) {
        const struct ShortcutReq reclaim[] = {{"k3", "K3", "CTRL+ALT+k"}};
        GVariant *rr = bind_shortcuts(bus, "/r/31", "/s/3", reclaim, 1, 0);
        reclaimed = find_shortcut(rr, "k3", "K3", "Ctrl+Alt+k");
        g_variant_unref(rr);
        if (reclaimed) {
            break;
        }
        g_usleep(50000);
    }
    close_session(bus, "/s/3");
    if (!reclaimed) {
        die("disconnected caller's shortcut binding was not cleaned up");
    }

    puts("portal-suite-ok");
    return 0;
}

static GMainLoop *g_loop = NULL;

static void on_portal_signal(GDBusConnection *conn, const char *sender, const char *path,
                             const char *iface, const char *signal_name, GVariant *params,
                             gpointer user_data) {
    (void)conn;
    (void)sender;
    (void)path;
    (void)iface;
    (void)user_data;

    const char *sess = NULL;
    const char *id = NULL;
    guint64 ts = 0;
    GVariant *opts = NULL;
    g_variant_get(params, "(&o&st@a{sv})", &sess, &id, &ts, &opts);
    if (strcmp(signal_name, "Activated") == 0) {
        const char *tok = NULL;
        bool has_tok = g_variant_lookup(opts, "activation_token", "&s", &tok) && tok && *tok;
        printf("activated %s %s token=%s\n", sess, id, has_tok ? "yes" : "no");
    } else if (strcmp(signal_name, "Deactivated") == 0) {
        printf("deactivated %s %s\n", sess, id);
    }
    fflush(stdout);
    g_variant_unref(opts);
}

static gboolean on_term(gpointer user_data) {
    (void)user_data;
    if (g_loop) {
        g_main_loop_quit(g_loop);
    }
    return G_SOURCE_REMOVE;
}

static int run_watch(GDBusConnection *bus) {
    guint sub = g_dbus_connection_signal_subscribe(
        bus, kBusName, kPortalIface, NULL, kPortalPath, NULL,
        G_DBUS_SIGNAL_FLAGS_NONE, on_portal_signal, NULL, NULL);
    create_session(bus, "/r/w1", "/s/watch");
    const struct ShortcutReq items[] = {
        {"chord", "Chord", "CTRL+ALT+k"},
        {"tap", "Tap", "LOGO"},
    };
    GVariant *r = bind_shortcuts(bus, "/r/w2", "/s/watch", items, G_N_ELEMENTS(items), 0);
    if (shortcut_count(r) != 2) {
        die("watch failed to bind chord + tap");
    }
    g_variant_unref(r);

    g_loop = g_main_loop_new(NULL, FALSE);
    g_unix_signal_add(SIGTERM, on_term, NULL);
    g_unix_signal_add(SIGINT, on_term, NULL);
    puts("ready");
    fflush(stdout);
    g_main_loop_run(g_loop);

    g_dbus_connection_signal_unsubscribe(bus, sub);
    g_main_loop_unref(g_loop);
    return 0;
}

int main(int argc, char **argv) {
    if (argc < 2) {
        fprintf(stderr, "Usage: %s <suite|watch>\n", argv[0]);
        return 2;
    }
    GError *err = NULL;
    GDBusConnection *bus = g_bus_get_sync(G_BUS_TYPE_SESSION, NULL, &err);
    if (!bus) {
        die_err("connect session bus", err);
    }
    if (!wait_for_owner(bus, 5000)) {
        die("org.freedesktop.impl.portal.desktop.biome did not appear on bus");
    }

    int rc = 2;
    if (strcmp(argv[1], "suite") == 0) {
        rc = run_suite(bus);
    } else if (strcmp(argv[1], "watch") == 0) {
        rc = run_watch(bus);
    } else {
        fprintf(stderr, "unknown mode: %s\n", argv[1]);
    }
    g_object_unref(bus);
    return rc;
}
