#include "linux.h"
#include <stdlib.h>
#include <string.h>

static GtkWidget *g_window;
static guint g_timer;
static bool g_whole, g_pen_down, g_grabbed, g_dragged;
static double g_grab_x, g_grab_y;
static uint64_t g_drawn;
static cairo_surface_t *g_sheet;
static int g_pending;

static GdkRectangle wanted_area(void) { return g_whole ? iz_screen_area(false) : iz_board_area(); }

static void cut_card(cairo_region_t *region, double scale) {
    IZRect r = iz_camera_hole();
    if (r.w <= 0) return;
    cairo_rectangle_int_t hole = {(int)(r.x * scale), (int)(r.y * scale), (int)(r.w * scale), (int)(r.h * scale)};
    cairo_region_subtract_rectangle(region, &hole);
    int reach = (int)(22 * scale);
    for (int corner = 0; corner < 4; corner++) {
        cairo_rectangle_int_t grip = {hole.x + (corner & 1 ? hole.width : 0) - reach, hole.y + (corner & 2 ? hole.height : 0) - reach, reach * 2, reach * 2};
        cairo_region_union_rectangle(region, &grip);
    }
}

static void place_input(void) {
    double scale = iz_scale();
    cairo_region_t *region = cairo_region_create();
    if (iz_overlay_tool() == TOOL_PEN) {
        cairo_rectangle_int_t all = {0, 0, gtk_widget_get_allocated_width(g_window), gtk_widget_get_allocated_height(g_window)};
        cairo_region_union_rectangle(region, &all);
    } else if (iz_camera_layout() != CAMERA_OFF) {
        IZRect r = iz_camera_place();
        cairo_rectangle_int_t face = {(int)(r.x * scale), (int)(r.y * scale), (int)(r.w * scale), (int)(r.h * scale)};
        cairo_region_union_rectangle(region, &face);
        if (iz_camera_layout() == CAMERA_CARD) cut_card(region, scale);
    }
    gtk_widget_input_shape_combine_region(g_window, region);
    cairo_region_destroy(region);
}

static void repaint(void) {
    int w = gtk_widget_get_allocated_width(g_window), h = gtk_widget_get_allocated_height(g_window);
    if (w < 2 || h < 2) return;
    if (!g_sheet || cairo_image_surface_get_width(g_sheet) != w || cairo_image_surface_get_height(g_sheet) != h) {
        if (g_sheet) cairo_surface_destroy(g_sheet);
        g_sheet = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, w, h);
    }
    cairo_surface_flush(g_sheet);
    IZCanvas canvas = {.bytes = cairo_image_surface_get_data(g_sheet), .w = w, .h = h, .stride = cairo_image_surface_get_stride(g_sheet), .scale = iz_scale()};
    memset(canvas.bytes, 0, (size_t)canvas.stride * (size_t)h);
    iz_overlay_paint(&canvas);
    cairo_surface_mark_dirty(g_sheet);
    if (!gdk_screen_is_composited(gtk_widget_get_screen(g_window))) {
        cairo_region_t *seen = gdk_cairo_region_create_from_surface(g_sheet);
        gtk_widget_shape_combine_region(g_window, seen);
        cairo_region_destroy(seen);
    }
    gtk_widget_queue_draw(g_window);
}

static gboolean draw(GtkWidget *widget, cairo_t *c, gpointer data) {
    (void)widget;
    (void)data;
    cairo_set_operator(c, CAIRO_OPERATOR_SOURCE);
    if (g_sheet) cairo_set_source_surface(c, g_sheet, 0, 0);
    else cairo_set_source_rgba(c, 0, 0, 0, 0);
    cairo_paint(c);
    return TRUE;
}

static void raise_panels(void) {
    GList *all = gtk_window_list_toplevels();
    for (GList *one = all; one; one = one->next) {
        GtkWidget *panel = one->data;
        if (panel == g_window || !gtk_widget_get_visible(panel)) continue;
        if (gtk_window_get_type_hint(GTK_WINDOW(panel)) == GDK_WINDOW_TYPE_HINT_UTILITY) gdk_window_raise(gtk_widget_get_window(panel));
    }
    g_list_free(all);
}

static gboolean press(GtkWidget *widget, GdkEventButton *e, gpointer data) {
    (void)widget;
    (void)data;
    double scale = iz_scale(), x = e->x / scale, y = e->y / scale;
    if (e->type != GDK_BUTTON_PRESS) return TRUE;
    if (iz_overlay_tool() == TOOL_PEN && e->button == 1) {
        g_pen_down = true;
        iz_overlay_pen_down(x, y);
    } else if (iz_camera_hit(x, y)) {
        if (e->button == 3) {
            iz_emit_at(IZ_CAMERA_MENU, 0, 0, 0, 0, "");
        } else if (e->button == 1) {
            iz_camera_press(x, y);
            g_grabbed = true;
            g_dragged = false;
            g_grab_x = x;
            g_grab_y = y;
        }
    }
    return TRUE;
}

static void point_at(GtkWidget *widget, double x, double y) {
    static const char *const names[] = {"move", "nw-resize", "ne-resize", "sw-resize", "se-resize"};
    const char *name = iz_camera_layout() == CAMERA_CARD ? names[iz_camera_grip(x, y)] : "default";
    if (iz_overlay_tool() == TOOL_PEN) name = "crosshair";
    GdkCursor *cursor = gdk_cursor_new_from_name(gtk_widget_get_display(widget), name);
    gdk_window_set_cursor(gtk_widget_get_window(widget), cursor);
    if (cursor) g_object_unref(cursor);
}

static gboolean move(GtkWidget *widget, GdkEventMotion *e, gpointer data) {
    (void)data;
    double scale = iz_scale(), x = e->x / scale, y = e->y / scale;
    if (g_pen_down) iz_overlay_pen_move(x, y);
    if (!g_grabbed) point_at(widget, x, y);
    if (g_grabbed && (g_dragged || hypot(x - g_grab_x, y - g_grab_y) > 3)) {
        g_dragged = true;
        iz_camera_drag(x - g_grab_x, y - g_grab_y);
        g_grab_x = x;
        g_grab_y = y;
    }
    return TRUE;
}

static gboolean lift(GtkWidget *widget, GdkEventButton *e, gpointer data) {
    (void)widget;
    (void)data;
    raise_panels();
    if (e->button != 1) return TRUE;
    if (g_pen_down) iz_overlay_pen_up();
    if (g_grabbed && !g_dragged && iz_camera_layout() != CAMERA_CARD) iz_emit_at(IZ_CAMERA_NEXT, 0, 0, 0, 0, "");
    g_pen_down = g_grabbed = false;
    return TRUE;
}

static gboolean roll(GtkWidget *widget, GdkEventScroll *e, gpointer data) {
    (void)widget;
    (void)data;
    double dx = 0, dy = 0;
    bool smooth = gdk_event_get_scroll_deltas((GdkEvent *)e, &dx, &dy);
    if (!smooth) {
        dy = e->direction == GDK_SCROLL_UP ? -1 : e->direction == GDK_SCROLL_DOWN ? 1 : 0;
        dx = e->direction == GDK_SCROLL_LEFT ? -1 : e->direction == GDK_SCROLL_RIGHT ? 1 : 0;
    }
    bool zooming = (e->state & GDK_CONTROL_MASK) || !smooth;
    iz_emit_at(IZ_PAN, zooming ? 1 : 0, dx * 40, dy * 40, 0, "");
    return TRUE;
}

static void open_window(void) {
    g_window = gtk_window_new(GTK_WINDOW_TOPLEVEL);
    GtkWindow *w = GTK_WINDOW(g_window);
    GdkVisual *clear = gdk_screen_get_rgba_visual(gtk_widget_get_screen(g_window));
    if (clear) gtk_widget_set_visual(g_window, clear);
    gtk_window_set_title(w, "infinitZoom overlay");
    gtk_window_set_decorated(w, FALSE);
    gtk_window_set_accept_focus(w, FALSE);
    gtk_window_set_focus_on_map(w, FALSE);
    gtk_window_set_skip_taskbar_hint(w, TRUE);
    gtk_window_set_skip_pager_hint(w, TRUE);
    gtk_window_set_type_hint(w, GDK_WINDOW_TYPE_HINT_UTILITY);
    gtk_window_set_gravity(w, GDK_GRAVITY_STATIC);
    gtk_widget_set_app_paintable(g_window, TRUE);
    gtk_widget_add_events(g_window, GDK_BUTTON_PRESS_MASK | GDK_BUTTON_RELEASE_MASK | GDK_POINTER_MOTION_MASK | GDK_SCROLL_MASK | GDK_SMOOTH_SCROLL_MASK);
    g_signal_connect(g_window, "draw", G_CALLBACK(draw), NULL);
    g_signal_connect(g_window, "button-press-event", G_CALLBACK(press), NULL);
    g_signal_connect(g_window, "button-release-event", G_CALLBACK(lift), NULL);
    g_signal_connect(g_window, "motion-notify-event", G_CALLBACK(move), NULL);
    g_signal_connect(g_window, "scroll-event", G_CALLBACK(roll), NULL);
    gtk_widget_realize(g_window);
    XSetTransientForHint(iz_x(), GDK_WINDOW_XID(gtk_widget_get_window(g_window)), iz_board());
}

static void follow_area(void) {
    GdkRectangle to = wanted_area();
    int x, y, w, h;
    gdk_window_get_origin(gtk_widget_get_window(g_window), &x, &y);
    gtk_window_get_size(GTK_WINDOW(g_window), &w, &h);
    if (w != to.width || h != to.height) gtk_window_resize(GTK_WINDOW(g_window), to.width, to.height);
    if (x != to.x || y != to.y) gtk_window_move(GTK_WINDOW(g_window), to.x, to.y);
    double scale = iz_scale();
    GdkRectangle board = iz_board_area();
    iz_overlay_inset(g_whole ? (board.x - to.x) / scale : 0, g_whole ? (board.y - to.y) / scale : 0);
    iz_overlay_room(to.width / scale, to.height / scale, scale, g_whole);
}

static gboolean refresh(gpointer data) {
    (void)data;
    if (!iz_overlay_needed()) {
        if (g_window) gtk_widget_hide(g_window);
        g_timer = 0;
        return G_SOURCE_REMOVE;
    }
    if (!g_window) open_window();
    follow_area();
    if (!gtk_widget_get_visible(g_window)) gtk_widget_show(g_window);
    uint64_t tool = iz_overlay_tool();
    if (tool == TOOL_LASER || tool == TOOL_SPOTLIGHT) {
        double x, y;
        GdkRectangle from = wanted_area(), board = iz_board_area();
        iz_pointer_in_board(&x, &y, NULL);
        iz_overlay_pointer(x + (board.x - from.x) / iz_scale(), y + (board.y - from.y) / iz_scale());
    }
    uint64_t turn = iz_overlay_turn();
    if (turn != g_drawn || iz_overlay_moves()) {
        g_drawn = turn;
        place_input();
        repaint();
    }
    return G_SOURCE_CONTINUE;
}

static void wake(void *with) {
    (void)with;
    g_atomic_int_set(&g_pending, 0);
    if (!g_timer && iz_overlay_needed()) g_timer = g_timeout_add(16, refresh, NULL);
}

void iz_overlay_changed(void) {
    if (g_atomic_int_compare_and_exchange(&g_pending, 0, 1)) iz_on_stage(wake, NULL);
}

void iz_overlay_whole_screen(bool whole) {
    g_whole = whole;
    if (g_window) gtk_window_set_keep_above(GTK_WINDOW(g_window), whole);
    iz_overlay_changed();
}
