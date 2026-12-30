#include "linux.h"
#include <X11/Xatom.h>
#include <X11/extensions/Xcomposite.h>
#include <X11/extensions/shape.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

typedef struct {
    _Alignas(16) float frame[4];
    float visible[4], safe_insets[4], aux_left, aux_right, scale;
    uint32_t flags;
} DisplayMetrics;

extern uint64_t blood_ui_window_display(uint64_t host, DisplayMetrics *out, uint64_t cap);
extern uint64_t blood_ui_toggle_fullscreen(uint64_t host);
extern uint64_t blood_ui_clipboard_read(uint64_t host, uint8_t *out, uint64_t cap);

enum { OFF_VIEW = -20000 };

static GMainLoop *g_loop;
static GdkDisplay *g_display;
static Window g_board;
static uint64_t g_host;
static char *g_wayland;
static GtkWidget *g_drop;
static bool g_full;

__attribute__((constructor)) static void prefer_x11(void) {
    const char *wayland = getenv("WAYLAND_DISPLAY"), *x = getenv("DISPLAY");
    if (wayland && *wayland) g_wayland = strdup(wayland);
    if (x && *x) unsetenv("WAYLAND_DISPLAY");
    setenv("GDK_BACKEND", "x11", 1);
    setenv("GDK_SCALE", "1", 1);
}

bool iz_session_is_wayland(void) { return g_wayland != NULL; }
const char *iz_session_wayland_name(void) { return g_wayland; }

typedef struct {
    void (*work)(IZAsk *);
    uint64_t (*answer)(IZAsk *);
    IZAsk with;
    pthread_mutex_t mutex;
    pthread_cond_t done;
    bool finished;
    uint64_t result;
} Task;

static void free_ask(IZAsk *with) {
    free(with->one);
    free(with->two);
    free(with->three);
}

static gboolean carry_out(gpointer data) {
    Task *task = data;
    task->work(&task->with);
    free_ask(&task->with);
    free(task);
    return G_SOURCE_REMOVE;
}

void iz_ask(void (*work)(IZAsk *), IZAsk with) {
    Task *task = calloc(1, sizeof(Task));
    task->work = work;
    task->with = with;
    g_main_context_invoke(NULL, carry_out, task);
}

static gboolean carry_out_and_tell(gpointer data) {
    Task *task = data;
    uint64_t result = task->answer(&task->with);
    pthread_mutex_lock(&task->mutex);
    task->result = result;
    task->finished = true;
    pthread_cond_signal(&task->done);
    pthread_mutex_unlock(&task->mutex);
    return G_SOURCE_REMOVE;
}

uint64_t iz_ask_and_wait(uint64_t (*answer)(IZAsk *), IZAsk with) {
    Task task = {.answer = answer, .with = with};
    pthread_mutex_init(&task.mutex, NULL);
    pthread_cond_init(&task.done, NULL);
    g_idle_add_full(G_PRIORITY_HIGH, carry_out_and_tell, &task, NULL);
    pthread_mutex_lock(&task.mutex);
    while (!task.finished) pthread_cond_wait(&task.done, &task.mutex);
    pthread_mutex_unlock(&task.mutex);
    pthread_mutex_destroy(&task.mutex);
    pthread_cond_destroy(&task.done);
    free_ask(&task.with);
    return task.result;
}

typedef struct {
    void (*work)(void *);
    void *with;
} Plain;

static gboolean carry_plain(gpointer data) {
    Plain plain = *(Plain *)data;
    free(data);
    plain.work(plain.with);
    return G_SOURCE_REMOVE;
}

void iz_on_stage(void (*work)(void *), void *with) {
    Plain *plain = malloc(sizeof(Plain));
    *plain = (Plain){work, with};
    g_idle_add_full(G_PRIORITY_DEFAULT, carry_plain, plain, NULL);
}

GdkDisplay *iz_display(void) { return g_display; }
Display *iz_x(void) { return GDK_DISPLAY_XDISPLAY(g_display); }
Window iz_board(void) { return g_board; }

double iz_scale(void) {
    DisplayMetrics metrics = {0};
    return blood_ui_window_display(g_host, &metrics, 1) && metrics.scale > 0 ? metrics.scale : 1;
}

static unsigned long *read_property(Window window, const char *name, Atom type, unsigned long *count) {
    Atom found = 0;
    int format = 0;
    unsigned long left = 0;
    unsigned char *bytes = NULL;
    *count = 0;
    gdk_x11_display_error_trap_push(g_display);
    int bad = XGetWindowProperty(iz_x(), window, XInternAtom(iz_x(), name, False), 0, 1024, False, type, &found, &format, count, &left, &bytes);
    if (gdk_x11_display_error_trap_pop(g_display) || bad || format != 32) {
        if (bytes) XFree(bytes);
        *count = 0;
        return NULL;
    }
    return (unsigned long *)bytes;
}

static bool is_drawn(Window window) {
    XWindowAttributes a = {0};
    gdk_x11_display_error_trap_push(g_display);
    int known = XGetWindowAttributes(iz_x(), window, &a);
    return !gdk_x11_display_error_trap_pop(g_display) && known && a.class == InputOutput && a.width > 64 && a.height > 64;
}

static Window find_board(Window from) {
    unsigned long count = 0;
    unsigned long *pid = read_property(from, "_NET_WM_PID", XA_CARDINAL, &count);
    bool ours = count == 1 && *pid == (unsigned long)getpid();
    if (pid) XFree(pid);
    if (ours && is_drawn(from)) return from;
    Window root, parent, *children = NULL, found = 0;
    unsigned int size = 0;
    gdk_x11_display_error_trap_push(g_display);
    int known = XQueryTree(iz_x(), from, &root, &parent, &children, &size);
    if (gdk_x11_display_error_trap_pop(g_display) || !known) return 0;
    for (unsigned int i = size; i-- > 0 && !found;) found = find_board(children[i]);
    if (children) XFree(children);
    return found;
}

GdkRectangle iz_board_area(void) {
    XWindowAttributes a = {0};
    int x = 0, y = 0;
    Window child;
    gdk_x11_display_error_trap_push(g_display);
    XGetWindowAttributes(iz_x(), g_board, &a);
    XTranslateCoordinates(iz_x(), g_board, DefaultRootWindow(iz_x()), 0, 0, &x, &y, &child);
    gdk_x11_display_error_trap_pop_ignored(g_display);
    return (GdkRectangle){x, y, a.width, a.height};
}

GdkRectangle iz_screen_area(bool work) {
    GdkRectangle board = iz_board_area(), area;
    GdkMonitor *monitor = gdk_display_get_monitor_at_point(g_display, board.x + board.width / 2, board.y + board.height / 2);
    if (work) gdk_monitor_get_workarea(monitor, &area);
    else gdk_monitor_get_geometry(monitor, &area);
    return area;
}

static void drop_plug_focus(void);

void iz_focus_board(void) {
    drop_plug_focus();
    gdk_x11_display_error_trap_push(g_display);
    XSetInputFocus(iz_x(), g_board, RevertToParent, CurrentTime);
    XFlush(iz_x());
    gdk_x11_display_error_trap_pop_ignored(g_display);
}

bool iz_board_is_active(void) {
    unsigned long count = 0;
    unsigned long *active = read_property(DefaultRootWindow(iz_x()), "_NET_ACTIVE_WINDOW", XA_WINDOW, &count);
    bool ours = count == 0 || *active == g_board;
    if (active) XFree(active);
    return ours;
}

void iz_pointer_in_board(double *x, double *y, bool *pressed) {
    Window root, child;
    int rx = 0, ry = 0, wx = 0, wy = 0;
    unsigned int state = 0;
    gdk_x11_display_error_trap_push(g_display);
    XQueryPointer(iz_x(), g_board, &root, &child, &rx, &ry, &wx, &wy, &state);
    gdk_x11_display_error_trap_pop_ignored(g_display);
    double scale = iz_scale();
    *x = wx / scale;
    *y = wy / scale;
    if (pressed) *pressed = (state & (Button1Mask | Button2Mask | Button3Mask)) != 0;
}

typedef struct {
    double x, y;
} Spot;

static uint64_t find_pointer(IZAsk *with) {
    Spot *spot = (Spot *)(uintptr_t)with->token;
    iz_pointer_in_board(&spot->x, &spot->y, NULL);
    return 1;
}

void iz_pointer(double *x, double *y) {
    Spot spot = {0};
    iz_ask_and_wait(find_pointer, (IZAsk){.token = (uint64_t)(uintptr_t)&spot});
    *x = spot.x;
    *y = spot.y;
}

void iz_fullscreen(uint64_t on) {
    if (g_full == (on != 0)) return;
    g_full = on != 0;
    blood_ui_toggle_fullscreen(g_host);
}

static void catch_the_eye(IZAsk *with) {
    (void)with;
    XEvent e = {.xclient = {.type = ClientMessage, .window = g_board, .message_type = XInternAtom(iz_x(), "_NET_WM_STATE", False), .format = 32}};
    e.xclient.data.l[0] = 1;
    e.xclient.data.l[1] = (long)XInternAtom(iz_x(), "_NET_WM_STATE_DEMANDS_ATTENTION", False);
    XSendEvent(iz_x(), DefaultRootWindow(iz_x()), False, SubstructureRedirectMask | SubstructureNotifyMask, &e);
    XFlush(iz_x());
}

void iz_attention(void) { iz_ask(catch_the_eye, (IZAsk){0}); }

void iz_send_paths(char **uris, double x, double y) {
    IZString paths = {0};
    for (char **uri = uris; uri && *uri; uri++) {
        char *path = g_filename_from_uri(*uri, NULL, NULL);
        if (!path) continue;
        if (paths.len) iz_add_text(&paths, "\n");
        iz_add_text(&paths, path);
        g_free(path);
    }
    if (paths.len) iz_emit_at(IZ_FILES, 0, x, y, 0, paths.bytes);
    free(paths.bytes);
}

static bool any_file(char **uris) {
    for (char **uri = uris; uri && *uri; uri++) {
        if (iz_starts(*uri, "file://")) return true;
    }
    return false;
}

static bool send_picture(GdkPixbuf *picture) {
    char *id = g_uuid_string_random(), *path = iz_format("%s/Pasted image %s.png", g_get_tmp_dir(), id);
    bool ok = gdk_pixbuf_save(picture, path, "png", NULL, NULL);
    if (ok) iz_emit_at(IZ_FILES, 0, -1, -1, 0, path);
    free(path);
    g_free(id);
    return ok;
}

static uint64_t paste_now(IZAsk *with) {
    (void)with;
    GtkClipboard *board = gtk_clipboard_get(GDK_SELECTION_CLIPBOARD);
    char **uris = gtk_clipboard_wait_for_uris(board);
    bool sent = any_file(uris);
    if (sent) iz_send_paths(uris, -1, -1);
    g_strfreev(uris);
    if (sent) return 1;
    GdkPixbuf *picture = gtk_clipboard_wait_for_image(board);
    if (picture) {
        sent = send_picture(picture);
        g_object_unref(picture);
    }
    if (sent) return 1;
    char *text = gtk_clipboard_wait_for_text(board);
    sent = text && *text;
    if (sent) iz_emit_at(IZ_TEXT, 0, -1, -1, 0, text);
    g_free(text);
    return sent;
}

static uint64_t board_owns_clipboard(IZAsk *with) {
    (void)with;
    return XGetSelectionOwner(iz_x(), XInternAtom(iz_x(), "CLIPBOARD", False)) == g_board;
}

static uint64_t paste_own_words(void) {
    size_t cap = 1 << 20;
    uint8_t *bytes = malloc(cap);
    uint64_t len = blood_ui_clipboard_read(g_host, bytes, cap);
    char *text = iz_text(bytes, len < cap ? len : 0);
    bool any = *text != 0;
    if (any) iz_emit_at(IZ_TEXT, 0, -1, -1, 0, text);
    free(text);
    free(bytes);
    return any;
}

uint64_t iz_paste(void) {
    if (iz_ask_and_wait(board_owns_clipboard, (IZAsk){0})) return paste_own_words();
    return iz_ask_and_wait(paste_now, (IZAsk){0});
}

static void copy_now(IZAsk *with) { gtk_clipboard_set_text(gtk_clipboard_get(GDK_SELECTION_CLIPBOARD), with->one, -1); }

void iz_copy(const uint8_t *text, size_t len) { iz_ask(copy_now, (IZAsk){.one = iz_text(text, len)}); }

static void files_picked(GtkNativeDialog *dialog, int answer, gpointer data) {
    (void)data;
    if (answer == GTK_RESPONSE_ACCEPT) {
        GSList *uris = gtk_file_chooser_get_uris(GTK_FILE_CHOOSER(dialog));
        char **all = g_new0(char *, g_slist_length(uris) + 1);
        int at = 0;
        for (GSList *one = uris; one; one = one->next) all[at++] = one->data;
        iz_send_paths(all, -1, -1);
        g_strfreev(all);
        g_slist_free(uris);
    }
    g_object_unref(dialog);
}

static void pick_now(IZAsk *with) {
    (void)with;
    GtkFileChooserNative *dialog = gtk_file_chooser_native_new("Choose files for your board", NULL, GTK_FILE_CHOOSER_ACTION_OPEN, "Add to board", "Cancel");
    GtkFileFilter *filter = gtk_file_filter_new();
    static const char *const kinds[] = {"image/*", "video/mp4", "video/quicktime", "application/pdf", "text/*", "application/json", "application/javascript", "application/sql", "application/xml"};
    for (size_t i = 0; i < sizeof(kinds) / sizeof(*kinds); i++) gtk_file_filter_add_mime_type(filter, kinds[i]);
    gtk_file_filter_set_name(filter, "Images, videos, PDFs, web pages, code and Markdown");
    gtk_file_chooser_add_filter(GTK_FILE_CHOOSER(dialog), filter);
    GtkFileFilter *all = gtk_file_filter_new();
    gtk_file_filter_add_pattern(all, "*");
    gtk_file_filter_set_name(all, "All files");
    gtk_file_chooser_add_filter(GTK_FILE_CHOOSER(dialog), all);
    gtk_file_chooser_set_select_multiple(GTK_FILE_CHOOSER(dialog), TRUE);
    g_signal_connect(dialog, "response", G_CALLBACK(files_picked), NULL);
    gtk_native_dialog_show(GTK_NATIVE_DIALOG(dialog));
}

void iz_pick_files(void) { iz_ask(pick_now, (IZAsk){0}); }

static void reveal_now(IZAsk *with) {
    GDBusConnection *bus = g_bus_get_sync(G_BUS_TYPE_SESSION, NULL, NULL);
    char *uri = g_filename_to_uri(with->one, NULL, NULL);
    GVariant *shown = NULL;
    if (bus && uri) {
        const char *uris[] = {uri, NULL};
        shown = g_dbus_connection_call_sync(bus, "org.freedesktop.FileManager1", "/org/freedesktop/FileManager1", "org.freedesktop.FileManager1", "ShowItems",
                                            g_variant_new("(^ass)", uris, ""), NULL, G_DBUS_CALL_FLAGS_NONE, 3000, NULL, NULL);
    }
    if (shown) {
        g_variant_unref(shown);
    } else {
        char *folder = iz_folder_of(with->one), *place = g_filename_to_uri(folder, NULL, NULL);
        if (place) g_app_info_launch_default_for_uri(place, NULL, NULL);
        g_free(place);
        free(folder);
    }
    g_free(uri);
    if (bus) g_object_unref(bus);
}

void iz_reveal(const uint8_t *path, size_t len) { iz_ask(reveal_now, (IZAsk){.one = iz_text(path, len)}); }

static Atom atom(const char *name) { return XInternAtom(iz_x(), name, False); }

static struct {
    Window source;
    Atom kind;
    double x, y;
} g_drag;

static void answer_drag(const char *name, long yes, long action) {
    XEvent e = {.xclient = {.type = ClientMessage, .window = g_drag.source, .message_type = atom(name), .format = 32}};
    e.xclient.data.l[0] = (long)g_board;
    e.xclient.data.l[1] = yes;
    if (strcmp(name, "XdndStatus") == 0) e.xclient.data.l[4] = action;
    else e.xclient.data.l[2] = action;
    gdk_x11_display_error_trap_push(g_display);
    XSendEvent(iz_x(), g_drag.source, False, 0, &e);
    XFlush(iz_x());
    gdk_x11_display_error_trap_pop_ignored(g_display);
}

static void begin_drag(const XClientMessageEvent *e) {
    static const char *const liked[] = {"text/uri-list", "UTF8_STRING", "text/plain;charset=utf-8", "text/plain"};
    unsigned long count = 0;
    unsigned long *more = NULL, offered[3] = {(unsigned long)e->data.l[2], (unsigned long)e->data.l[3], (unsigned long)e->data.l[4]}, *all = offered;
    g_drag.source = (Window)e->data.l[0];
    g_drag.kind = None;
    if (e->data.l[1] & 1) more = read_property(g_drag.source, "XdndTypeList", XA_ATOM, &count);
    if (more) all = more;
    else count = 3;
    for (size_t i = 0; i < sizeof(liked) / sizeof(*liked) && !g_drag.kind; i++) {
        for (unsigned long k = 0; k < count; k++) {
            if (all[k] == atom(liked[i])) g_drag.kind = all[k];
        }
    }
    if (more) XFree(more);
}

static void take_drop(void) {
    GdkWindow *window = gtk_widget_get_window(g_drop);
    Atom kind = 0;
    int format = 0;
    unsigned long count = 0, left = 0;
    unsigned char *bytes = NULL;
    XGetWindowProperty(iz_x(), GDK_WINDOW_XID(window), atom("IZ_DROP"), 0, 1 << 20, True, AnyPropertyType, &kind, &format, &count, &left, &bytes);
    if (bytes && format == 8) {
        char *text = iz_text(bytes, count);
        char **uris = kind == atom("text/uri-list") ? g_uri_list_extract_uris(text) : NULL;
        if (any_file(uris)) iz_send_paths(uris, g_drag.x, g_drag.y);
        else if (uris ? *uris != NULL : *text != 0) iz_emit_at(IZ_TEXT, 0, g_drag.x, g_drag.y, 0, uris ? *uris : text);
        g_strfreev(uris);
        free(text);
    }
    if (bytes) XFree(bytes);
    answer_drag("XdndFinished", bytes != NULL, (long)atom("XdndActionCopy"));
}

static GdkFilterReturn hear_drag(GdkXEvent *raw, GdkEvent *event, gpointer data) {
    (void)event;
    (void)data;
    XEvent *e = raw;
    if (e->type == SelectionNotify && e->xselection.property == atom("IZ_DROP")) {
        take_drop();
        return GDK_FILTER_REMOVE;
    }
    if (e->type != ClientMessage) return GDK_FILTER_CONTINUE;
    Atom said = e->xclient.message_type;
    if (said == atom("XdndEnter")) {
        begin_drag(&e->xclient);
    } else if (said == atom("XdndPosition")) {
        GdkRectangle board = iz_board_area();
        double scale = iz_scale();
        g_drag.source = (Window)e->xclient.data.l[0];
        g_drag.x = ((e->xclient.data.l[2] >> 16 & 0xffff) - board.x) / scale;
        g_drag.y = ((e->xclient.data.l[2] & 0xffff) - board.y) / scale;
        answer_drag("XdndStatus", g_drag.kind != None, g_drag.kind ? (long)atom("XdndActionCopy") : 0);
    } else if (said == atom("XdndDrop")) {
        if (g_drag.kind) XConvertSelection(iz_x(), atom("XdndSelection"), g_drag.kind, atom("IZ_DROP"), GDK_WINDOW_XID(gtk_widget_get_window(g_drop)), (Time)e->xclient.data.l[2]);
        else answer_drag("XdndFinished", 0, 0);
    } else if (said != atom("XdndLeave")) {
        return GDK_FILTER_CONTINUE;
    }
    return GDK_FILTER_REMOVE;
}

static void welcome_drops(void) {
    g_drop = gtk_invisible_new();
    gtk_widget_realize(g_drop);
    GdkWindow *window = gtk_widget_get_window(g_drop);
    Window proxy = GDK_WINDOW_XID(window);
    unsigned long version = 5;
    gdk_window_add_filter(NULL, hear_drag, NULL);
    XChangeProperty(iz_x(), proxy, atom("XdndAware"), XA_ATOM, 32, PropModeReplace, (unsigned char *)&version, 1);
    XChangeProperty(iz_x(), proxy, atom("XdndProxy"), XA_WINDOW, 32, PropModeReplace, (unsigned char *)&proxy, 1);
    XChangeProperty(iz_x(), g_board, atom("XdndAware"), XA_ATOM, 32, PropModeReplace, (unsigned char *)&version, 1);
    XChangeProperty(iz_x(), g_board, atom("XdndProxy"), XA_WINDOW, 32, PropModeReplace, (unsigned char *)&proxy, 1);
    XFlush(iz_x());
}

typedef struct {
    pthread_mutex_t mutex;
    pthread_cond_t ready;
    int state;
} Opening;

static void *live_on_stage(void *data) {
    Opening *opening = data;
    bool ok = gtk_init_check(NULL, NULL);
    if (ok) {
        g_display = gdk_display_get_default();
        g_board = find_board(DefaultRootWindow(iz_x()));
        ok = g_board != 0;
    }
    if (ok) {
        XCompositeRedirectWindow(iz_x(), g_board, CompositeRedirectAutomatic);
        g_object_set(gtk_settings_get_default(), "gtk-application-prefer-dark-theme", TRUE, NULL);
        welcome_drops();
    }
    g_loop = g_main_loop_new(NULL, FALSE);
    pthread_mutex_lock(&opening->mutex);
    opening->state = ok ? 1 : -1;
    pthread_cond_signal(&opening->ready);
    pthread_mutex_unlock(&opening->mutex);
    if (ok) g_main_loop_run(g_loop);
    return NULL;
}

uint64_t iz_start(uint64_t host) {
    g_host = host;
    iz_events_open(host);
    gst_init(NULL, NULL);
    static Opening opening = {PTHREAD_MUTEX_INITIALIZER, PTHREAD_COND_INITIALIZER, 0};
    pthread_t stage;
    if (pthread_create(&stage, NULL, live_on_stage, &opening) != 0) return 0;
    pthread_detach(stage);
    pthread_mutex_lock(&opening.mutex);
    while (!opening.state) pthread_cond_wait(&opening.ready, &opening.mutex);
    pthread_mutex_unlock(&opening.mutex);
    if (opening.state < 0) fprintf(stderr, "infinitZoom needs an X11 display. On Wayland, turn on XWayland and start it again.\n");
    return opening.state > 0;
}

static struct {
    GtkWidget *plug;
    guint watch;
} g_focus;

static Window holder_of(GtkWidget *plug) { return (Window)(uintptr_t)g_object_get_data(G_OBJECT(plug), "holder"); }

static void drop_holder(gpointer holder) {
    gdk_x11_display_error_trap_push(g_display);
    XDestroyWindow(iz_x(), (Window)(uintptr_t)holder);
    gdk_x11_display_error_trap_pop_ignored(g_display);
}

static void hear_keys(GtkWidget *plug, bool on) {
    GdkWindow *window = gtk_widget_get_window(plug);
    GdkEventMask keys = GDK_KEY_PRESS_MASK | GDK_KEY_RELEASE_MASK, now = gdk_window_get_events(window);
    gdk_window_set_events(window, on ? now | keys : now & ~keys);
}

GtkWidget *iz_plug_new(void) {
    int screen = DefaultScreen(iz_x());
    XSetWindowAttributes look = {.background_pixmap = None, .border_pixel = 0, .colormap = DefaultColormap(iz_x(), screen)};
    Window holder = XCreateWindow(iz_x(), g_board, OFF_VIEW, 0, 1, 1, 0, DefaultDepth(iz_x(), screen), InputOutput, DefaultVisual(iz_x(), screen), CWBackPixmap | CWBorderPixel | CWColormap, &look);
    GtkWidget *plug = gtk_plug_new_for_display(g_display, holder);
    g_object_set_data_full(G_OBJECT(plug), "holder", (gpointer)(uintptr_t)holder, drop_holder);
    gtk_widget_realize(plug);
    return plug;
}

void iz_plug_place(GtkWidget *plug, IZRect r) {
    double scale = iz_scale();
    int w = (int)MAX(1, round(r.w * scale)), h = (int)MAX(1, round(r.h * scale));
    gtk_window_resize(GTK_WINDOW(plug), w, h);
    gdk_window_move_resize(gtk_widget_get_window(plug), 0, 0, w, h);
    XMoveResizeWindow(iz_x(), holder_of(plug), (int)round(r.x * scale), (int)round(r.y * scale), (unsigned)w, (unsigned)h);
}

void iz_plug_show(GtkWidget *plug) {
    gtk_widget_show_all(plug);
    XMapWindow(iz_x(), GDK_WINDOW_XID(gtk_widget_get_window(plug)));
    XMapWindow(iz_x(), holder_of(plug));
    hear_keys(plug, false);
}

void iz_plug_park(GtkWidget *plug, double w, double h) { iz_plug_place(plug, (IZRect){OFF_VIEW, 0, w, h}); }

void iz_plug_raise(GtkWidget *plug) { XRaiseWindow(iz_x(), holder_of(plug)); }

void iz_plug_shape(GtkWidget *plug, const cairo_region_t *shape) {
    if (!shape) {
        XShapeCombineMask(iz_x(), holder_of(plug), ShapeBounding, 0, 0, None, ShapeSet);
        return;
    }
    int count = cairo_region_num_rectangles(shape);
    XRectangle *all = calloc((size_t)count + 1, sizeof(XRectangle));
    for (int i = 0; i < count; i++) {
        cairo_rectangle_int_t r;
        cairo_region_get_rectangle(shape, i, &r);
        all[i] = (XRectangle){(short)r.x, (short)r.y, (unsigned short)r.width, (unsigned short)r.height};
    }
    XShapeCombineRectangles(iz_x(), holder_of(plug), ShapeBounding, 0, 0, all, count, ShapeSet, Unsorted);
    free(all);
}

static void tell_plug(GtkWidget *plug, long what) {
    Window window = GDK_WINDOW_XID(gtk_widget_get_window(plug));
    XEvent e = {.xclient = {.type = ClientMessage, .window = window, .message_type = atom("_XEMBED"), .format = 32}};
    e.xclient.data.l[0] = CurrentTime;
    e.xclient.data.l[1] = what;
    XSendEvent(iz_x(), window, False, NoEventMask, &e);
}

enum { EMBED_ACTIVATE = 1, EMBED_DEACTIVATE = 2, EMBED_FOCUS_IN = 4, EMBED_FOCUS_OUT = 5 };

static void lose_plug(gpointer data, GObject *gone) {
    (void)data;
    if ((GObject *)g_focus.plug == gone) g_focus.plug = NULL;
}

static bool over_plug(double x, double y) {
    XWindowAttributes a = {0};
    double scale = iz_scale();
    gdk_x11_display_error_trap_push(g_display);
    XGetWindowAttributes(iz_x(), holder_of(g_focus.plug), &a);
    gdk_x11_display_error_trap_pop_ignored(g_display);
    return x * scale >= a.x && y * scale >= a.y && x * scale < a.x + a.width && y * scale < a.y + a.height;
}

static void drop_plug_focus(void) {
    if (!g_focus.plug) return;
    GtkWidget *plug = g_focus.plug;
    g_focus.plug = NULL;
    g_object_weak_unref(G_OBJECT(plug), lose_plug, NULL);
    hear_keys(plug, false);
    tell_plug(plug, EMBED_FOCUS_OUT);
    tell_plug(plug, EMBED_DEACTIVATE);
}

static gboolean watch_focus(gpointer data) {
    (void)data;
    if (!g_focus.plug) {
        g_focus.watch = 0;
        return G_SOURCE_REMOVE;
    }
    double x, y;
    bool pressed;
    iz_pointer_in_board(&x, &y, &pressed);
    if (pressed && !over_plug(x, y)) {
        bool on_board = iz_board_is_active();
        drop_plug_focus();
        if (on_board) iz_focus_board();
    }
    return G_SOURCE_CONTINUE;
}

void iz_plug_focus(GtkWidget *plug) {
    if (g_focus.plug != plug) {
        drop_plug_focus();
        g_focus.plug = plug;
        g_object_weak_ref(G_OBJECT(plug), lose_plug, NULL);
    }
    hear_keys(plug, true);
    tell_plug(plug, EMBED_ACTIVATE);
    tell_plug(plug, EMBED_FOCUS_IN);
    gdk_x11_display_error_trap_push(g_display);
    XSetInputFocus(iz_x(), GDK_WINDOW_XID(gtk_widget_get_window(plug)), RevertToParent, CurrentTime);
    XFlush(iz_x());
    gdk_x11_display_error_trap_pop_ignored(g_display);
    if (!g_focus.watch) g_focus.watch = g_timeout_add(40, watch_focus, NULL);
}

GdkPixbuf *iz_board_photo(double widest) {
    GdkRectangle area = iz_board_area();
    gdk_x11_display_error_trap_push(g_display);
    Pixmap pixmap = XCompositeNameWindowPixmap(iz_x(), g_board);
    XImage *image = pixmap ? XGetImage(iz_x(), pixmap, 0, 0, (unsigned)area.width, (unsigned)area.height, AllPlanes, ZPixmap) : NULL;
    if (pixmap) XFreePixmap(iz_x(), pixmap);
    if (gdk_x11_display_error_trap_pop(g_display) || !image || image->bits_per_pixel != 32) {
        if (image) XDestroyImage(image);
        return NULL;
    }
    IZCanvas canvas = {.bytes = (uint8_t *)image->data, .w = image->width, .h = image->height, .stride = image->bytes_per_line, .scale = iz_scale()};
    iz_overlay_paint(&canvas);
    GdkPixbuf *photo = gdk_pixbuf_new(GDK_COLORSPACE_RGB, FALSE, 8, image->width, image->height);
    int row = gdk_pixbuf_get_rowstride(photo);
    uint8_t *to = gdk_pixbuf_get_pixels(photo);
    for (int y = 0; y < image->height; y++) {
        const uint8_t *from = (const uint8_t *)image->data + (size_t)y * (size_t)image->bytes_per_line;
        for (int x = 0; x < image->width; x++) {
            to[y * row + x * 3] = from[x * 4 + 2];
            to[y * row + x * 3 + 1] = from[x * 4 + 1];
            to[y * row + x * 3 + 2] = from[x * 4];
        }
    }
    XDestroyImage(image);
    double shrink = MIN(1, widest / gdk_pixbuf_get_width(photo));
    if (shrink >= 1) return photo;
    GdkPixbuf *small = gdk_pixbuf_scale_simple(photo, (int)(gdk_pixbuf_get_width(photo) * shrink), (int)(gdk_pixbuf_get_height(photo) * shrink), GDK_INTERP_BILINEAR);
    g_object_unref(photo);
    return small;
}

static void snap_now(IZAsk *with) {
    GdkPixbuf *photo = iz_board_photo(1440);
    char *bytes = NULL;
    gsize len = 0;
    if (photo && gdk_pixbuf_save_to_buffer(photo, &bytes, &len, "jpeg", NULL, "quality", "80", NULL)) {
        char *text = iz_base64((const uint8_t *)bytes, len);
        iz_emit_at(IZ_SNAPSHOT, with->token, 0, 0, 0, text);
        free(text);
    } else {
        iz_emit_at(IZ_SNAPSHOT, with->token, 0, 0, 0, "");
    }
    g_free(bytes);
    if (photo) g_object_unref(photo);
}

void iz_snapshot(uint64_t token) { iz_ask(snap_now, (IZAsk){.token = token}); }
