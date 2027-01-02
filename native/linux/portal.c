#include "portal.h"
#include <gio/gunixfdlist.h>
#include <stdlib.h>
#include <string.h>
#include "linux.h"

static const char *const PORTAL = "org.freedesktop.portal.Desktop", *const PLACE = "/org/freedesktop/portal/desktop", *const CAST = "org.freedesktop.portal.ScreenCast";

static struct {
    GDBusConnection *bus;
    char *session;
    void (*ready)(int fd, uint32_t node);
    void (*refused)(const char *why);
    guint heard;
    int step, asked;
    bool pointer;
} g;

static void ask_next(void);

static void refuse(const char *why) {
    void (*refused)(const char *) = g.refused;
    iz_portal_close();
    if (refused) refused(why);
}

static void open_stream(uint32_t node) {
    GUnixFDList *fds = NULL;
    GVariant *answer = g_dbus_connection_call_with_unix_fd_list_sync(g.bus, PORTAL, PLACE, CAST, "OpenPipeWireRemote", g_variant_new("(oa{sv})", g.session, NULL), G_VARIANT_TYPE("(h)"), G_DBUS_CALL_FLAGS_NONE, 5000, NULL, &fds, NULL, NULL);
    int fd = answer && fds ? g_unix_fd_list_get(fds, 0, NULL) : -1;
    if (answer) g_variant_unref(answer);
    if (fds) g_object_unref(fds);
    if (fd < 0) refuse("The screen couldn't be opened for recording.");
    else g.ready(fd, node);
}

static void heard(GDBusConnection *bus, const char *from, const char *path, const char *kind, const char *signal, GVariant *with, gpointer data) {
    (void)from;
    (void)path;
    (void)kind;
    (void)signal;
    (void)data;
    guint32 answer = 2;
    GVariant *facts = NULL;
    g_dbus_connection_signal_unsubscribe(bus, g.heard);
    g.heard = 0;
    g_variant_get(with, "(u@a{sv})", &answer, &facts);
    if (answer != 0) {
        g_variant_unref(facts);
        refuse("Recording the whole screen needs your permission. Start again and choose a screen to share, or record only the board.");
        return;
    }
    if (g.step == 1) {
        g_variant_lookup(facts, "session_handle", "s", &g.session);
    } else if (g.step == 3) {
        GVariant *streams = g_variant_lookup_value(facts, "streams", G_VARIANT_TYPE("a(ua{sv})"));
        guint32 node = 0;
        if (streams && g_variant_n_children(streams)) g_variant_get_child(streams, 0, "(u@a{sv})", &node, NULL);
        if (streams) g_variant_unref(streams);
        g_variant_unref(facts);
        open_stream(node);
        return;
    }
    g_variant_unref(facts);
    ask_next();
}

static char *listen_for(char **token) {
    *token = iz_format("infinitzoom%d", ++g.asked);
    char *me = strdup(g_dbus_connection_get_unique_name(g.bus) + 1);
    for (char *c = me; *c; c++) {
        if (*c == '.') *c = '_';
    }
    char *path = iz_format("%s/request/%s/%s", PLACE, me, *token);
    g.heard = g_dbus_connection_signal_subscribe(g.bus, PORTAL, "org.freedesktop.portal.Request", "Response", path, NULL, G_DBUS_SIGNAL_FLAGS_NONE, heard, NULL, NULL);
    free(me);
    return path;
}

static void ask_next(void) {
    char *token, *path = listen_for(&token);
    GVariantBuilder wishes;
    g_variant_builder_init(&wishes, G_VARIANT_TYPE("a{sv}"));
    g_variant_builder_add(&wishes, "{sv}", "handle_token", g_variant_new_string(token));
    GVariant *with;
    const char *what;
    g.step++;
    if (g.step == 1) {
        what = "CreateSession";
        g_variant_builder_add(&wishes, "{sv}", "session_handle_token", g_variant_new_string(token));
        with = g_variant_new("(a{sv})", &wishes);
    } else if (g.step == 2) {
        what = "SelectSources";
        g_variant_builder_add(&wishes, "{sv}", "types", g_variant_new_uint32(1));
        g_variant_builder_add(&wishes, "{sv}", "cursor_mode", g_variant_new_uint32(g.pointer ? 2 : 1));
        with = g_variant_new("(oa{sv})", g.session, &wishes);
    } else {
        what = "Start";
        with = g_variant_new("(osa{sv})", g.session, "", &wishes);
    }
    GError *error = NULL;
    GVariant *answer = g_dbus_connection_call_sync(g.bus, PORTAL, PLACE, CAST, what, with, NULL, G_DBUS_CALL_FLAGS_NONE, 5000, NULL, &error);
    free(token);
    free(path);
    if (answer) g_variant_unref(answer);
    if (error) {
        g_error_free(error);
        refuse("This desktop doesn't let apps record the whole screen. Record only the board instead.");
    }
}

void iz_portal_open(bool pointer, void (*ready)(int fd, uint32_t node), void (*refused)(const char *why)) {
    iz_portal_close();
    g.pointer = pointer;
    g.ready = ready;
    g.refused = refused;
    g.bus = g_bus_get_sync(G_BUS_TYPE_SESSION, NULL, NULL);
    if (g.bus) ask_next();
    else refuse("This desktop doesn't let apps record the whole screen. Record only the board instead.");
}

void iz_portal_close(void) {
    if (g.heard) g_dbus_connection_signal_unsubscribe(g.bus, g.heard);
    if (g.session) g_dbus_connection_call(g.bus, PORTAL, g.session, "org.freedesktop.portal.Session", "Close", NULL, NULL, G_DBUS_CALL_FLAGS_NONE, -1, NULL, NULL, NULL);
    g_free(g.session);
    if (g.bus) g_object_unref(g.bus);
    g.bus = NULL;
    g.session = NULL;
    g.heard = 0;
    g.step = 0;
    g.refused = NULL;
}
