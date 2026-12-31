#include "linux.h"
#include <stdlib.h>
#include <string.h>

enum { GUIDE_WIDTH = 300, GUIDE_HEIGHT = 460 };

static const char *const GUIDE_LOOK = "window.guide{background:#262626;}"
                                      ".guide .title{font-family:'Playfair Display';font-size:18px;font-weight:600;}"
                                      ".guide .place{font-size:13px;color:#A3A3A3;}"
                                      ".guide .stop{background:none;border-radius:7px;padding:5px 10px;min-height:20px;}"
                                      ".guide .stop:hover{background:#3A3A3A;}"
                                      ".guide .stop label{font-size:14px;}"
                                      ".guide .stop.section label{font-family:'Playfair Display';font-weight:600;}"
                                      ".guide .stop.nested{padding-left:24px;}"
                                      ".guide .stop.passed label{color:#8C8C8C;}"
                                      ".guide .stop.here,.guide .choice.on{background:#1668DC;}"
                                      ".guide .stop.here label{color:#FFFFFF;}";

static struct {
    GtkWidget *window, *title, *place, *scroller, *list, *foot, *here;
    GHashTable *stops, *buttons;
    char *plan;
    int x, y;
    bool placed;
} g_guide;

static void stop_pressed(GtkWidget *button, gpointer data) {
    (void)data;
    iz_emit_at(IZ_JUMP, *(uint64_t *)g_object_get_data(G_OBJECT(button), "item"), 0, 0, 0, "");
}

static void button_pressed(GtkWidget *button, gpointer data) {
    (void)data;
    iz_emit_at(IZ_CHOSEN, *(uint64_t *)g_object_get_data(G_OBJECT(button), "item"), 0, 0, 0, "");
}

static gboolean guide_closed(GtkWidget *widget, GdkEvent *e, gpointer data) {
    (void)widget;
    (void)e;
    (void)data;
    iz_emit_at(IZ_CHOSEN, GUIDE_CLOSED, 0, 0, 0, "");
    return TRUE;
}

static gboolean guide_dragged(GtkWidget *widget, GdkEventButton *e, gpointer data) {
    (void)widget;
    (void)data;
    if (e->button != 1) return FALSE;
    gtk_window_begin_move_drag(GTK_WINDOW(g_guide.window), (int)e->button, (int)e->x_root, (int)e->y_root, e->time);
    return TRUE;
}

static void set_class(GtkWidget *widget, const char *name, bool on) {
    GtkStyleContext *style = gtk_widget_get_style_context(widget);
    if (on) gtk_style_context_add_class(style, name);
    else gtk_style_context_remove_class(style, name);
}

static GtkWidget *guide_label(const char *text, const char *class) {
    GtkWidget *label = gtk_label_new(text);
    gtk_label_set_xalign(GTK_LABEL(label), 0);
    gtk_label_set_ellipsize(GTK_LABEL(label), PANGO_ELLIPSIZE_END);
    if (class) set_class(label, class, true);
    return label;
}

static void make_guide(void) {
    g_guide.window = iz_panel_new("Outline (only you see this)", GUIDE_WIDTH, GUIDE_HEIGHT, true);
    GtkCssProvider *look = gtk_css_provider_new();
    gtk_css_provider_load_from_data(look, GUIDE_LOOK, -1, NULL);
    gtk_style_context_add_provider_for_screen(gdk_display_get_default_screen(iz_display()), GTK_STYLE_PROVIDER(look), GTK_STYLE_PROVIDER_PRIORITY_APPLICATION + 1);
    g_object_unref(look);
    set_class(g_guide.window, "guide", true);
    gtk_window_set_accept_focus(GTK_WINDOW(g_guide.window), FALSE);
    gtk_window_set_focus_on_map(GTK_WINDOW(g_guide.window), FALSE);
    g_signal_connect(g_guide.window, "delete-event", G_CALLBACK(guide_closed), NULL);
    GtkWidget *body = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8), *handle = gtk_event_box_new(), *head = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
    gtk_container_set_border_width(GTK_CONTAINER(body), 10);
    g_guide.title = guide_label("", "title");
    g_guide.place = guide_label("", "place");
    gtk_box_pack_start(GTK_BOX(head), g_guide.title, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(head), g_guide.place, FALSE, FALSE, 0);
    gtk_container_add(GTK_CONTAINER(handle), head);
    g_signal_connect(handle, "button-press-event", G_CALLBACK(guide_dragged), NULL);
    g_guide.scroller = gtk_scrolled_window_new(NULL, NULL);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(g_guide.scroller), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    g_guide.foot = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    gtk_box_set_homogeneous(GTK_BOX(g_guide.foot), TRUE);
    gtk_box_pack_start(GTK_BOX(body), handle, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(body), g_guide.scroller, TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(body), g_guide.foot, FALSE, FALSE, 0);
    gtk_container_add(GTK_CONTAINER(g_guide.window), body);
}

static GtkWidget *guide_button(char **row, GCallback press, GHashTable *into, const char *class) {
    GtkWidget *button = gtk_button_new();
    uint64_t *item = g_new(uint64_t, 1);
    *item = g_ascii_strtoull(row[1], NULL, 10);
    g_object_set_data_full(G_OBJECT(button), "item", item, g_free);
    gtk_container_add(GTK_CONTAINER(button), guide_label(row[2], NULL));
    gtk_widget_set_can_focus(button, FALSE);
    set_class(button, class, true);
    g_signal_connect(button, "clicked", press, NULL);
    g_hash_table_insert(into, g_strdup(row[1]), button);
    return button;
}

static void lay_guide(char **lines) {
    GtkWidget *old = gtk_bin_get_child(GTK_BIN(g_guide.scroller));
    if (old) gtk_widget_destroy(old);
    gtk_container_foreach(GTK_CONTAINER(g_guide.foot), (GtkCallback)gtk_widget_destroy, NULL);
    if (g_guide.stops) g_hash_table_destroy(g_guide.stops);
    if (g_guide.buttons) g_hash_table_destroy(g_guide.buttons);
    g_guide.stops = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
    g_guide.buttons = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
    g_guide.here = NULL;
    g_guide.list = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
    for (char **line = lines; *line; line++) {
        char **row = g_strsplit(*line, "\t", -1);
        guint parts = g_strv_length(row);
        if (parts > 4 && strcmp(row[0], "stop") == 0) {
            GtkWidget *stop = guide_button(row, G_CALLBACK(stop_pressed), g_guide.stops, "stop");
            set_class(stop, "section", *row[4] == '0');
            set_class(stop, "nested", *row[4] == '2');
            gtk_widget_set_tooltip_text(stop, row[2]);
            gtk_box_pack_start(GTK_BOX(g_guide.list), stop, FALSE, FALSE, 0);
        } else if (parts > 3 && strcmp(row[0], "button") == 0) {
            GtkWidget *button = guide_button(row, G_CALLBACK(button_pressed), g_guide.buttons, "choice");
            gtk_label_set_xalign(GTK_LABEL(gtk_bin_get_child(GTK_BIN(button))), 0.5);
            gtk_box_pack_start(GTK_BOX(g_guide.foot), button, TRUE, TRUE, 0);
        }
        g_strfreev(row);
    }
    gtk_container_add(GTK_CONTAINER(g_guide.scroller), g_guide.list);
}

static gboolean bring_here(gpointer data) {
    (void)data;
    int x = 0, y = 0;
    if (!g_guide.here || !gtk_widget_translate_coordinates(g_guide.here, g_guide.list, 0, 0, &x, &y)) return G_SOURCE_REMOVE;
    int tall = gtk_widget_get_allocated_height(g_guide.here);
    gtk_adjustment_clamp_page(gtk_scrolled_window_get_vadjustment(GTK_SCROLLED_WINDOW(g_guide.scroller)), y - tall * 2, y + tall * 3);
    return G_SOURCE_REMOVE;
}

static void dress_guide(char **lines) {
    GtkWidget *here = NULL;
    for (char **line = lines; *line; line++) {
        char **row = g_strsplit(*line, "\t", -1);
        guint parts = g_strv_length(row);
        if (parts > 2 && strcmp(row[0], "head") == 0) {
            gtk_label_set_text(GTK_LABEL(g_guide.title), row[1]);
            gtk_label_set_text(GTK_LABEL(g_guide.place), row[2]);
        } else if (parts > 4 && strcmp(row[0], "stop") == 0) {
            GtkWidget *stop = g_hash_table_lookup(g_guide.stops, row[1]);
            set_class(stop, "here", *row[3] == '1');
            set_class(stop, "passed", *row[3] == '2');
            if (*row[3] == '1') here = stop;
        } else if (parts > 3 && strcmp(row[0], "button") == 0) {
            GtkWidget *button = g_hash_table_lookup(g_guide.buttons, row[1]);
            gtk_label_set_text(GTK_LABEL(gtk_bin_get_child(GTK_BIN(button))), row[2]);
            set_class(button, "on", *row[3] == '1');
        }
        g_strfreev(row);
    }
    if (here != g_guide.here) g_timeout_add(60, bring_here, NULL);
    g_guide.here = here;
}

static char *guide_plan(char **lines) {
    GString *plan = g_string_new(NULL);
    for (char **line = lines; *line; line++) {
        char **row = g_strsplit(*line, "\t", -1);
        if (g_strv_length(row) > 4) g_string_append_printf(plan, "%s %s %s\n", row[1], row[2], row[4]);
        g_strfreev(row);
    }
    return g_string_free(plan, FALSE);
}

static void show_guide(IZAsk *with) {
    char **lines = g_strsplit(with->one, "\n", -1), *plan = guide_plan(lines);
    if (!g_guide.window) make_guide();
    if (g_strcmp0(plan, g_guide.plan) != 0) {
        lay_guide(lines);
        g_free(g_guide.plan);
        g_guide.plan = plan;
    } else {
        g_free(plan);
    }
    dress_guide(lines);
    g_strfreev(lines);
    if (gtk_widget_get_visible(g_guide.window)) {
        gtk_widget_show_all(g_guide.window);
        return;
    }
    GdkRectangle room = iz_screen_area(true);
    if (!g_guide.placed) {
        g_guide.x = room.x + 24;
        g_guide.y = room.y + MAX(0, (room.height - GUIDE_HEIGHT) / 2);
        g_guide.placed = true;
    }
    gtk_window_move(GTK_WINDOW(g_guide.window), g_guide.x, g_guide.y);
    gtk_widget_show_all(g_guide.window);
    g_timeout_add(60, bring_here, NULL);
}

void iz_guide_show(const uint8_t *text, size_t len) { iz_ask(show_guide, (IZAsk){.one = iz_text(text, len)}); }

static void hide_guide(IZAsk *with) {
    (void)with;
    if (!g_guide.window || !gtk_widget_get_visible(g_guide.window)) return;
    gtk_window_get_position(GTK_WINDOW(g_guide.window), &g_guide.x, &g_guide.y);
    gtk_widget_hide(g_guide.window);
}

void iz_guide_hide(void) { iz_ask(hide_guide, (IZAsk){0}); }
