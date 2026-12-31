#include "linux.h"
#include <stdlib.h>
#include <string.h>

static const char *const PANEL_LOOK = "window,textview,textview text{background:#1B1B1B;color:#F2F2F2;}"
                                      "label,button,checkbutton{font-family:Figtree;color:#F2F2F2;}"
                                      "window button{background:#363636;border:none;box-shadow:none;text-shadow:none;}"
                                      "switch:checked{background:#1668DC;border-color:#1668DC;}"
                                      "scale highlight{background:#1668DC;border-color:#1668DC;}"
                                      "menu{background:#262626;border:1px solid #3A3A3A;padding:4px 0;}"
                                      "menuitem{background:#262626;color:#F2F2F2;padding:6px 12px;} menuitem:hover{background:#3A3A3A;}"
                                      "menuitem label{font-family:Figtree;font-size:14px;color:#F2F2F2;} menu separator{background:#3A3A3A;}"
                                      "menuitem check{color:#6AB0FF;border:none;background:none;box-shadow:none;}"
                                      ".head{font-family:'Playfair Display';font-size:17px;font-weight:600;}"
                                      ".choice{background:#363636;border:none;border-radius:7px;padding:4px 2px;box-shadow:none;}"
                                      ".choice.on,.choice.on label{background:#1668DC;color:#FFFFFF;}"
                                      ".bar{background:#262626;} .bar .stop,.bar .stop label{background:#FF4B3A;color:#FFFFFF;}"
                                      ".bar button{background:#363636;border:none;box-shadow:none;border-radius:8px;padding:4px 12px;}"
                                      ".bar button:disabled label{color:#8A8A8A;}"
                                      ".dot{color:#FF4B3A;}";

void iz_dress(GtkWidget *widget, const char *css) {
    GtkCssProvider *look = gtk_css_provider_new();
    gtk_css_provider_load_from_data(look, css, -1, NULL);
    gtk_style_context_add_provider(gtk_widget_get_style_context(widget), GTK_STYLE_PROVIDER(look), GTK_STYLE_PROVIDER_PRIORITY_USER);
    g_object_unref(look);
}

static void dress_panels(void) {
    static bool done;
    if (done) return;
    done = true;
    GtkCssProvider *look = gtk_css_provider_new();
    gtk_css_provider_load_from_data(look, PANEL_LOOK, -1, NULL);
    gtk_style_context_add_provider_for_screen(gdk_display_get_default_screen(iz_display()), GTK_STYLE_PROVIDER(look), GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
    g_object_unref(look);
}

GtkWidget *iz_panel_new(const char *title, int w, int h, bool closable) {
    dress_panels();
    GtkWidget *panel = gtk_window_new(GTK_WINDOW_TOPLEVEL);
    GtkWindow *window = GTK_WINDOW(panel);
    gtk_window_set_title(window, title);
    gtk_window_set_default_size(window, w, h);
    gtk_window_set_keep_above(window, TRUE);
    gtk_window_set_skip_taskbar_hint(window, TRUE);
    gtk_window_set_skip_pager_hint(window, TRUE);
    gtk_window_set_deletable(window, closable);
    gtk_window_set_type_hint(window, GDK_WINDOW_TYPE_HINT_UTILITY);
    gtk_widget_realize(panel);
    XSetTransientForHint(iz_x(), GDK_WINDOW_XID(gtk_widget_get_window(panel)), iz_board());
    return panel;
}

static char *text_of(GtkTextBuffer *buffer) {
    GtkTextIter from, to;
    gtk_text_buffer_get_bounds(buffer, &from, &to);
    return gtk_text_buffer_get_text(buffer, &from, &to, FALSE);
}

static void emit_buffer(uint64_t kind, uint64_t item, GtkTextBuffer *buffer) {
    char *text = text_of(buffer);
    iz_emit_at(kind, item, 0, 0, 0, text);
    g_free(text);
}

typedef struct {
    GList *before, *after;
    char *now;
    bool replaying;
} History;

static void forget_history(History *h) {
    g_list_free_full(h->before, g_free);
    g_list_free_full(h->after, g_free);
    h->before = h->after = NULL;
}

static void note_change(History *h, GtkTextBuffer *buffer) {
    char *next = text_of(buffer);
    if (!h->replaying && h->now) {
        h->before = g_list_prepend(h->before, h->now);
        g_list_free_full(h->after, g_free);
        h->after = NULL;
        if (g_list_length(h->before) > 400) {
            GList *last = g_list_last(h->before);
            g_free(last->data);
            h->before = g_list_delete_link(h->before, last);
        }
    } else {
        g_free(h->now);
    }
    h->now = next;
}

static void step_history(History *h, GtkTextBuffer *buffer, bool back) {
    GList **from = back ? &h->before : &h->after, **to = back ? &h->after : &h->before;
    if (!*from) return;
    char *text = (*from)->data;
    *from = g_list_delete_link(*from, *from);
    *to = g_list_prepend(*to, g_strdup(h->now));
    h->replaying = true;
    gtk_text_buffer_set_text(buffer, text, -1);
    h->replaying = false;
    g_free(text);
}

static bool handle_undo(GdkEventKey *e, History *h, GtkTextBuffer *buffer) {
    guint key = gdk_keyval_to_lower(e->keyval);
    if (!(e->state & GDK_CONTROL_MASK) || (key != GDK_KEY_z && key != GDK_KEY_y)) return false;
    step_history(h, buffer, key == GDK_KEY_z && !(e->state & GDK_SHIFT_MASK));
    return true;
}

static void start_text(History *h, GtkTextBuffer *buffer, const char *text) {
    forget_history(h);
    h->replaying = true;
    gtk_text_buffer_set_text(buffer, text, -1);
    h->replaying = false;
}

typedef struct {
    GtkWidget *window, *text;
    GtkTextBuffer *buffer;
    uint64_t item;
    bool quiet;
    History history;
} Editor;

static Editor g_script, g_source, g_note;

static void script_typed(GtkTextBuffer *buffer, gpointer data) {
    (void)data;
    note_change(&g_script.history, buffer);
    if (!g_script.quiet) emit_buffer(IZ_SCRIPT, g_script.item, buffer);
}

static gboolean script_key(GtkWidget *widget, GdkEventKey *e, gpointer data) {
    (void)widget;
    (void)data;
    if (e->keyval == GDK_KEY_Escape) {
        XRaiseWindow(iz_x(), iz_board());
        iz_focus_board();
        return TRUE;
    }
    return handle_undo(e, &g_script.history, g_script.buffer);
}

static GtkWidget *text_window(GtkWidget *window, GtkWidget **text) {
    GtkWidget *scroller = gtk_scrolled_window_new(NULL, NULL);
    *text = gtk_text_view_new();
    gtk_container_add(GTK_CONTAINER(scroller), *text);
    gtk_container_add(GTK_CONTAINER(window), scroller);
    return scroller;
}

static void show_script(IZAsk *with) {
    if (!g_script.window) {
        g_script.window = iz_panel_new("Script", 520, 190, false);
        text_window(g_script.window, &g_script.text);
        gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(g_script.text), GTK_WRAP_WORD_CHAR);
        gtk_text_view_set_left_margin(GTK_TEXT_VIEW(g_script.text), 16);
        gtk_text_view_set_right_margin(GTK_TEXT_VIEW(g_script.text), 16);
        gtk_text_view_set_top_margin(GTK_TEXT_VIEW(g_script.text), 12);
        iz_dress(g_script.text, "textview{font-family:Figtree;font-size:22px;caret-color:#F2F2F2;}");
        g_script.buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(g_script.text));
        g_signal_connect(g_script.buffer, "changed", G_CALLBACK(script_typed), NULL);
        g_signal_connect(g_script.text, "key-press-event", G_CALLBACK(script_key), NULL);
        g_signal_connect(g_script.window, "delete-event", G_CALLBACK(gtk_true), NULL);
        GdkRectangle room = iz_screen_area(true);
        gtk_window_move(GTK_WINDOW(g_script.window), room.x + room.width / 2 - 260, room.y + 70);
    }
    char *title = with->item ? iz_format("Script for %s (only you see this)", with->one) : strdup("Fly to a card to see its script");
    gtk_window_set_title(GTK_WINDOW(g_script.window), title);
    free(title);
    g_script.item = with->item;
    g_script.quiet = true;
    start_text(&g_script.history, g_script.buffer, with->two);
    g_script.quiet = false;
    gtk_text_view_set_editable(GTK_TEXT_VIEW(g_script.text), with->item != 0);
    gtk_window_set_focus_on_map(GTK_WINDOW(g_script.window), FALSE);
    gtk_widget_show_all(g_script.window);
}

void iz_script_show(uint64_t item, const uint8_t *title, size_t title_len, const uint8_t *text, size_t len) {
    iz_ask(show_script, (IZAsk){.item = item, .one = iz_text(title, title_len), .two = iz_text(text, len)});
}

static void hide_script(IZAsk *with) {
    (void)with;
    if (g_script.window) gtk_widget_hide(g_script.window);
}

void iz_script_hide(void) { iz_ask(hide_script, (IZAsk){0}); }

static void source_typed(GtkTextBuffer *buffer, gpointer data) {
    (void)data;
    note_change(&g_source.history, buffer);
    if (!g_source.quiet) emit_buffer(IZ_SOURCE, g_source.item, buffer);
}

static gboolean source_closed(GtkWidget *widget, GdkEvent *e, gpointer data) {
    (void)widget;
    (void)e;
    (void)data;
    iz_emit_at(IZ_SOURCE_DONE, g_source.item, 0, 0, 0, "");
    return TRUE;
}

static gboolean source_key(GtkWidget *widget, GdkEventKey *e, gpointer data) {
    (void)widget;
    (void)data;
    bool forced = (e->state & GDK_CONTROL_MASK) != 0;
    if (e->keyval == GDK_KEY_Escape || (forced && e->keyval == GDK_KEY_w)) {
        iz_emit_at(IZ_SOURCE_DONE, g_source.item, 0, 0, 0, "");
        return TRUE;
    }
    if (forced && (e->keyval == GDK_KEY_Return || e->keyval == GDK_KEY_KP_Enter)) {
        iz_emit_at(IZ_RUN, 0, 0, 0, 0, "");
        return TRUE;
    }
    return handle_undo(e, &g_source.history, g_source.buffer);
}

static void make_source(void) {
    g_source.window = iz_panel_new("Source", 520, 560, true);
    text_window(g_source.window, &g_source.text);
    GtkTextView *view = GTK_TEXT_VIEW(g_source.text);
    gtk_text_view_set_monospace(view, TRUE);
    gtk_text_view_set_wrap_mode(view, GTK_WRAP_WORD_CHAR);
    gtk_text_view_set_left_margin(view, 12);
    gtk_text_view_set_right_margin(view, 12);
    gtk_text_view_set_top_margin(view, 12);
    iz_dress(g_source.text, "textview{font-size:13px;caret-color:#6AB0FF;}");
    g_source.buffer = gtk_text_view_get_buffer(view);
    g_signal_connect(g_source.buffer, "changed", G_CALLBACK(source_typed), NULL);
    g_signal_connect(g_source.text, "key-press-event", G_CALLBACK(source_key), NULL);
    g_signal_connect(g_source.window, "delete-event", G_CALLBACK(source_closed), NULL);
    GdkRectangle room = iz_screen_area(true), board = iz_board_area();
    int right = room.x + room.width - board.x - board.width, left = board.x - room.x;
    int x = right >= 540 && left < 540 ? board.x + board.width + 12 : MAX(room.x + 12, MIN(board.x - 532, room.x + room.width - 532));
    gtk_window_move(GTK_WINDOW(g_source.window), x, room.y + room.height / 2 - 280);
}

static uint64_t source_edge(void) {
    GdkRectangle board = iz_board_area();
    int x, y, w, h;
    gtk_window_get_position(GTK_WINDOW(g_source.window), &x, &y);
    gtk_window_get_size(GTK_WINDOW(g_source.window), &w, &h);
    bool apart = x + w <= board.x || x >= board.x + board.width || y + h <= board.y || y >= board.y + board.height;
    if (apart || x + w / 2 > board.x + board.width / 2) return 0;
    return (uint64_t)(MAX(0, x + w - board.x) / iz_scale());
}

static uint64_t show_source(IZAsk *with) {
    if (!g_source.window) make_source();
    bool fresh = g_source.item != with->item || !gtk_widget_get_visible(g_source.window);
    g_source.item = with->item;
    char *title = iz_format("%s (only you see this)", with->one), *now = text_of(g_source.buffer);
    gtk_window_set_title(GTK_WINDOW(g_source.window), title);
    if (fresh || strcmp(now, with->two) != 0) {
        g_source.quiet = true;
        start_text(&g_source.history, g_source.buffer, with->two);
        g_source.quiet = false;
    }
    free(title);
    g_free(now);
    if (fresh) {
        GtkTextIter start;
        gtk_text_buffer_get_start_iter(g_source.buffer, &start);
        gtk_text_buffer_place_cursor(g_source.buffer, &start);
        gtk_widget_show_all(g_source.window);
        gtk_window_present_with_time(GTK_WINDOW(g_source.window), gdk_x11_get_server_time(gtk_widget_get_window(g_source.window)));
        gtk_widget_grab_focus(g_source.text);
    }
    return source_edge();
}

uint64_t iz_source_show(uint64_t item, const uint8_t *title, size_t title_len, const uint8_t *text, size_t len) {
    return iz_ask_and_wait(show_source, (IZAsk){.item = item, .one = iz_text(title, title_len), .two = iz_text(text, len)});
}

static void hide_source(IZAsk *with) {
    (void)with;
    if (!g_source.window || !gtk_widget_get_visible(g_source.window)) return;
    bool held = gtk_window_is_active(GTK_WINDOW(g_source.window));
    gtk_widget_hide(g_source.window);
    if (held) iz_focus_board();
}

void iz_source_hide(void) { iz_ask(hide_source, (IZAsk){0}); }

static double g_note_zoom;
static uint64_t g_note_ink, g_note_paper;

static void dress_note(void) {
    GtkTextIter start, line, end;
    double zoom = g_note_zoom * iz_scale();
    gtk_text_buffer_get_bounds(g_note.buffer, &start, &end);
    line = start;
    gtk_text_iter_forward_line(&line);
    gtk_text_buffer_remove_all_tags(g_note.buffer, &start, &end);
    GtkTextTagTable *tags = gtk_text_buffer_get_tag_table(g_note.buffer);
    GtkTextTag *head = gtk_text_tag_table_lookup(tags, "head");
    if (!head) head = gtk_text_buffer_create_tag(g_note.buffer, "head", "family", "Playfair Display", "weight", 600, NULL);
    PangoFontDescription *face = pango_font_description_from_string("Playfair Display SemiBold");
    pango_font_description_set_absolute_size(face, IZ_HEAD_SIZE * zoom * PANGO_SCALE);
    g_object_set(head, "font-desc", face, NULL);
    pango_font_description_free(face);
    gtk_text_buffer_apply_tag(g_note.buffer, head, &start, &line);
}

static void style_note(void) {
    char *css = iz_format("textview,textview text{background:#%06x;color:#%06x;caret-color:#%06x;font-family:Figtree;font-size:%.2fpx;}", (unsigned)g_note_paper, (unsigned)g_note_ink,
                          (unsigned)g_note_ink, IZ_BODY_SIZE * g_note_zoom * iz_scale());
    iz_dress(g_note.text, css);
    free(css);
    gtk_text_view_set_pixels_below_lines(GTK_TEXT_VIEW(g_note.text), (int)(5 * g_note_zoom * iz_scale()));
    gtk_text_view_set_pixels_inside_wrap(GTK_TEXT_VIEW(g_note.text), (int)(5 * g_note_zoom * iz_scale()));
    dress_note();
}

static void note_typed(GtkTextBuffer *buffer, gpointer data) {
    (void)data;
    note_change(&g_note.history, buffer);
    dress_note();
    if (!g_note.quiet) emit_buffer(IZ_NOTE_TEXT, g_note.item, buffer);
}

static gboolean note_left(GtkWidget *widget, GdkEvent *e, gpointer data) {
    (void)widget;
    (void)e;
    (void)data;
    iz_emit_at(IZ_NOTE_DONE, g_note.item, 0, 0, 0, "");
    return FALSE;
}

static gboolean note_key(GtkWidget *widget, GdkEventKey *e, gpointer data) {
    (void)widget;
    (void)data;
    bool enter = e->keyval == GDK_KEY_Return || e->keyval == GDK_KEY_KP_Enter;
    if (e->keyval == GDK_KEY_Escape || (enter && (e->state & GDK_CONTROL_MASK))) {
        iz_focus_board();
        iz_emit_at(IZ_NOTE_DONE, g_note.item, 0, 0, 0, "");
        return TRUE;
    }
    return handle_undo(e, &g_note.history, g_note.buffer);
}

static gboolean note_pressed(GtkWidget *widget, GdkEventButton *e, gpointer data) {
    (void)widget;
    (void)e;
    (void)data;
    iz_plug_focus(g_note.window);
    return FALSE;
}

static void close_note(IZAsk *with) {
    (void)with;
    if (!g_note.window) return;
    GtkWidget *window = g_note.window;
    g_signal_handlers_disconnect_by_func(g_note.text, note_left, NULL);
    g_note.window = NULL;
    gtk_widget_destroy(window);
    forget_history(&g_note.history);
    if (iz_board_is_active()) iz_focus_board();
}

void iz_note_close(void) { iz_ask(close_note, (IZAsk){0}); }

static void open_note(IZAsk *with) {
    close_note(NULL);
    dress_panels();
    g_note.item = with->item;
    g_note_ink = with->token;
    g_note_paper = with->flag;
    g_note_zoom = 1;
    g_note.window = iz_plug_new();
    g_note.text = gtk_text_view_new();
    g_note.buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(g_note.text));
    gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(g_note.text), GTK_WRAP_WORD_CHAR);
    gtk_container_add(GTK_CONTAINER(g_note.window), g_note.text);
    g_note.quiet = true;
    g_signal_connect(g_note.buffer, "changed", G_CALLBACK(note_typed), NULL);
    start_text(&g_note.history, g_note.buffer, with->one);
    g_note.quiet = false;
    style_note();
    g_signal_connect(g_note.text, "key-press-event", G_CALLBACK(note_key), NULL);
    g_signal_connect(g_note.text, "button-press-event", G_CALLBACK(note_pressed), NULL);
    iz_plug_show(g_note.window);
    iz_plug_raise(g_note.window);
    gtk_widget_grab_focus(g_note.text);
    iz_plug_focus(g_note.window);
    g_signal_connect(g_note.text, "focus-out-event", G_CALLBACK(note_left), NULL);
}

void iz_note_open(uint64_t item, const uint8_t *text, size_t len, uint64_t ink, uint64_t paper) { iz_ask(open_note, (IZAsk){.item = item, .one = iz_text(text, len), .token = ink, .flag = paper}); }

static void place_note(IZAsk *with) {
    if (!g_note.window) return;
    iz_plug_place(g_note.window, (IZRect){with->x, with->y, with->w, with->h});
    if (fabs(g_note_zoom - with->zoom) < 0.0001) return;
    g_note_zoom = with->zoom;
    style_note();
}

void iz_note_place(double x, double y, double w, double h, double zoom) { iz_ask(place_note, (IZAsk){.x = x, .y = y, .w = w, .h = h, .zoom = zoom}); }

static void item_picked(GtkMenuItem *item, gpointer code) {
    (void)item;
    iz_emit_at(IZ_CHOSEN, (uint64_t)GPOINTER_TO_UINT(code), 0, 0, 0, "");
}

static GtkWidget *menu_item(char **row) {
    GtkWidget *item = gtk_check_menu_item_new();
    GtkWidget *line = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 24), *label = gtk_label_new(row[2]), *key = gtk_label_new(NULL);
    char *shown = *row[4] ? iz_format("%s%c", g_ascii_isupper(*row[4]) ? "Shift " : "", g_ascii_toupper(*row[4])) : strdup("");
    gtk_label_set_text(GTK_LABEL(key), shown);
    gtk_widget_set_opacity(key, 0.6);
    free(shown);
    gtk_box_pack_start(GTK_BOX(line), label, FALSE, FALSE, 0);
    gtk_box_pack_end(GTK_BOX(line), key, FALSE, FALSE, 0);
    gtk_container_add(GTK_CONTAINER(item), line);
    gtk_check_menu_item_set_active(GTK_CHECK_MENU_ITEM(item), *row[3] == '1');
    g_signal_connect(item, "activate", G_CALLBACK(item_picked), GUINT_TO_POINTER((guint)strtoul(row[1], NULL, 10)));
    return item;
}

static GtkWidget *menu_from(const char *text) {
    GtkWidget *top = gtk_menu_new(), *into = top;
    char **lines = g_strsplit(text, "\n", -1);
    for (char **line = lines; *line; line++) {
        char **row = g_strsplit(*line, "\t", -1);
        guint parts = g_strv_length(row);
        if (strcmp(row[0], "line") == 0) {
            gtk_menu_shell_append(GTK_MENU_SHELL(into), gtk_separator_menu_item_new());
        } else if (strcmp(row[0], "open") == 0 && parts > 1) {
            GtkWidget *holder = gtk_menu_item_new_with_label(row[1]);
            gtk_menu_shell_append(GTK_MENU_SHELL(top), holder);
            into = gtk_menu_new();
            gtk_menu_item_set_submenu(GTK_MENU_ITEM(holder), into);
        } else if (strcmp(row[0], "close") == 0) {
            into = top;
        } else if (parts >= 5) {
            gtk_menu_shell_append(GTK_MENU_SHELL(into), menu_item(row));
        }
        g_strfreev(row);
    }
    g_strfreev(lines);
    return top;
}

static GtkWidget *g_menu;

static gboolean open_menu(gpointer data) {
    double x, y;
    bool pressed = false;
    int rx = 0, ry = 0, *tries = data;
    iz_pointer_in_board(&x, &y, &pressed);
    if (pressed && ++*tries < 100) return G_SOURCE_CONTINUE;
    GdkSeat *seat = gdk_display_get_default_seat(iz_display());
    gdk_device_get_position(gdk_seat_get_pointer(seat), NULL, &rx, &ry);
    GdkRectangle at = {rx, ry, 1, 1};
    gtk_menu_popup_at_rect(GTK_MENU(g_menu), gdk_screen_get_root_window(gdk_display_get_default_screen(iz_display())), &at, GDK_GRAVITY_SOUTH_EAST, GDK_GRAVITY_NORTH_WEST, NULL);
    return G_SOURCE_REMOVE;
}

static void show_menu(IZAsk *with) {
    dress_panels();
    if (g_menu) gtk_widget_destroy(g_menu);
    g_menu = g_object_ref_sink(menu_from(with->one));
    gtk_widget_show_all(g_menu);
    g_timeout_add_full(G_PRIORITY_DEFAULT, 15, open_menu, calloc(1, sizeof(int)), free);
}

void iz_menu(const uint8_t *text, size_t len) { iz_ask(show_menu, (IZAsk){.one = iz_text(text, len)}); }

static struct {
    GtkWidget *window, *body;
    GHashTable *widgets;
    char *plan;
    bool quiet;
} g_controls;

static void choice_pressed(GtkButton *button, gpointer code) {
    (void)button;
    iz_emit_at(IZ_CHOSEN, (uint64_t)GPOINTER_TO_UINT(code), 0, 0, 0, "");
}

static void slider_moved(GtkRange *range, gpointer code) {
    if (!g_controls.quiet) iz_emit_at(IZ_CHOSEN, (uint64_t)GPOINTER_TO_UINT(code), 0, 0, gtk_range_get_value(range), "");
}

static gboolean switch_turned(GtkSwitch *toggle, gboolean on, gpointer code) {
    (void)toggle;
    if (!g_controls.quiet) iz_emit_at(IZ_CHOSEN, (uint64_t)GPOINTER_TO_UINT(code), 0, 0, on, "");
    return FALSE;
}

static gboolean controls_closed(GtkWidget *widget, GdkEvent *e, gpointer data) {
    (void)widget;
    (void)e;
    (void)data;
    iz_emit_at(IZ_CHOSEN, PANEL_CLOSED, 0, 0, 0, "");
    return TRUE;
}

static char *plan_of(char **lines) {
    IZString plan = {0};
    iz_add_text(&plan, "");
    for (char **line = lines; *line; line++) {
        char **row = g_strsplit(*line, "\t", 3);
        iz_add_text(&plan, row[0]);
        iz_add_text(&plan, row[0] && row[1] ? row[1] : "");
        iz_add_text(&plan, ",");
        g_strfreev(row);
    }
    return plan.bytes;
}

static GtkWidget *labelled(const char *words, GtkWidget *control, bool wide) {
    GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8), *label = gtk_label_new(words);
    gtk_widget_set_size_request(label, 116, -1);
    gtk_label_set_xalign(GTK_LABEL(label), 0);
    gtk_box_pack_start(GTK_BOX(row), label, FALSE, FALSE, 0);
    if (wide) gtk_box_pack_start(GTK_BOX(row), control, TRUE, TRUE, 0);
    else gtk_box_pack_end(GTK_BOX(row), control, FALSE, FALSE, 0);
    atk_object_set_name(gtk_widget_get_accessible(control), words);
    return row;
}

static void build_controls(char **lines) {
    if (g_controls.body) gtk_widget_destroy(g_controls.body);
    if (g_controls.widgets) g_hash_table_destroy(g_controls.widgets);
    g_controls.widgets = g_hash_table_new(NULL, NULL);
    g_controls.body = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
    gtk_container_set_border_width(GTK_CONTAINER(g_controls.body), 16);
    GtkWidget *grid = NULL;
    int column = 0;
    for (char **line = lines; *line; line++) {
        char **row = g_strsplit(*line, "\t", -1);
        guint parts = g_strv_length(row);
        gpointer code = GUINT_TO_POINTER(parts > 1 ? (guint)strtoul(row[1], NULL, 10) : 0);
        GtkWidget *made = NULL, *control = NULL;
        if (strcmp(row[0], "choice") == 0) {
            if (!grid) {
                grid = gtk_grid_new();
                gtk_grid_set_column_homogeneous(GTK_GRID(grid), TRUE);
                gtk_grid_set_row_spacing(GTK_GRID(grid), 4);
                gtk_grid_set_column_spacing(GTK_GRID(grid), 6);
                gtk_box_pack_start(GTK_BOX(g_controls.body), grid, FALSE, FALSE, 0);
                column = 0;
            }
            control = gtk_button_new_with_label(row[2]);
            gtk_style_context_add_class(gtk_widget_get_style_context(control), "choice");
            g_signal_connect(control, "clicked", G_CALLBACK(choice_pressed), code);
            gtk_grid_attach(GTK_GRID(grid), control, column % 4, column / 4, 1, 1);
            column++;
        } else {
            grid = NULL;
        }
        if (strcmp(row[0], "head") == 0) {
            made = gtk_label_new(row[1]);
            gtk_label_set_xalign(GTK_LABEL(made), 0);
            gtk_style_context_add_class(gtk_widget_get_style_context(made), "head");
        } else if (strcmp(row[0], "slider") == 0) {
            control = gtk_scale_new_with_range(GTK_ORIENTATION_HORIZONTAL, g_ascii_strtod(row[3], NULL), g_ascii_strtod(row[4], NULL), 0.01);
            gtk_scale_set_draw_value(GTK_SCALE(control), FALSE);
            g_signal_connect(control, "value-changed", G_CALLBACK(slider_moved), code);
            made = labelled(row[2], control, true);
        } else if (strcmp(row[0], "switch") == 0) {
            control = gtk_switch_new();
            g_signal_connect(control, "state-set", G_CALLBACK(switch_turned), code);
            made = labelled(row[2], control, false);
        } else if (strcmp(row[0], "button") == 0) {
            made = gtk_button_new_with_label(row[2]);
            gtk_widget_set_margin_top(made, 10);
            g_signal_connect(made, "clicked", G_CALLBACK(choice_pressed), code);
        }
        if (made) gtk_box_pack_start(GTK_BOX(g_controls.body), made, FALSE, FALSE, 0);
        if (control) g_hash_table_insert(g_controls.widgets, code, control);
        g_strfreev(row);
    }
    gtk_container_add(GTK_CONTAINER(g_controls.window), g_controls.body);
    gtk_widget_show_all(g_controls.body);
}

static void set_controls(char **lines) {
    g_controls.quiet = true;
    for (char **line = lines; *line; line++) {
        char **row = g_strsplit(*line, "\t", -1);
        guint parts = g_strv_length(row);
        GtkWidget *control = parts > 3 ? g_hash_table_lookup(g_controls.widgets, GUINT_TO_POINTER((guint)strtoul(row[1], NULL, 10))) : NULL;
        if (control && strcmp(row[0], "slider") == 0) {
            double value = g_ascii_strtod(row[5], NULL);
            if (fabs(gtk_range_get_value(GTK_RANGE(control)) - value) > 0.0001) gtk_range_set_value(GTK_RANGE(control), value);
            gtk_widget_set_sensitive(control, *row[6] == '1');
        } else if (control && strcmp(row[0], "switch") == 0) {
            gtk_switch_set_active(GTK_SWITCH(control), *row[3] == '1');
        } else if (control) {
            GtkStyleContext *style = gtk_widget_get_style_context(control);
            if (*row[3] == '1') gtk_style_context_add_class(style, "on");
            else gtk_style_context_remove_class(style, "on");
        }
        g_strfreev(row);
    }
    g_controls.quiet = false;
}

static void show_controls(IZAsk *with) {
    char **lines = g_strsplit(with->one, "\n", -1), *plan = plan_of(lines);
    bool opening = !g_controls.window || !gtk_widget_get_visible(g_controls.window);
    if (!g_controls.window) {
        g_controls.window = iz_panel_new("Camera", 300, 100, true);
        gtk_window_set_resizable(GTK_WINDOW(g_controls.window), FALSE);
        g_signal_connect(g_controls.window, "delete-event", G_CALLBACK(controls_closed), NULL);
    }
    g_controls.quiet = true;
    if (g_strcmp0(plan, g_controls.plan) != 0) {
        build_controls(lines);
        free(g_controls.plan);
        g_controls.plan = plan;
    } else {
        free(plan);
    }
    set_controls(lines);
    g_strfreev(lines);
    if (!opening) return;
    GdkRectangle room = iz_screen_area(true), board = iz_board_area();
    IZRect face = iz_camera_place();
    bool left = board.x + (face.x + face.w / 2) * iz_scale() > room.x + room.width / 2;
    gtk_window_move(GTK_WINDOW(g_controls.window), left ? room.x + 24 : room.x + room.width - 340, room.y + MAX(0, room.height / 2 - 280));
    gtk_widget_show(g_controls.window);
}

void iz_controls_show(const uint8_t *text, size_t len) { iz_ask(show_controls, (IZAsk){.one = iz_text(text, len)}); }

static void hide_controls(IZAsk *with) {
    (void)with;
    if (!g_controls.window || !gtk_widget_get_visible(g_controls.window)) return;
    bool held = gtk_window_is_active(GTK_WINDOW(g_controls.window));
    gtk_widget_hide(g_controls.window);
    if (held) iz_focus_board();
}

void iz_controls_hide(void) { iz_ask(hide_controls, (IZAsk){0}); }

static struct {
    GtkWidget *window, *clock, *pause, *retake;
} g_bar;

static void pause_pressed(void) { iz_reel_toggle(); }
static void retake_pressed(void) { iz_emit_at(IZ_RETAKE, 0, 0, 0, 0, ""); }
static void stop_pressed(void) { iz_emit_at(IZ_STOP_ASKED, 0, 0, 0, 0, ""); }

static GtkWidget *bar_button(GtkWidget *row, const char *words, const char *tip, void (*press)(void)) {
    GtkWidget *button = gtk_button_new_with_label(words);
    gtk_widget_set_can_focus(button, FALSE);
    if (tip) gtk_widget_set_tooltip_text(button, tip);
    g_signal_connect(button, "clicked", G_CALLBACK(press), NULL);
    gtk_box_pack_start(GTK_BOX(row), button, FALSE, FALSE, 0);
    return button;
}

static gboolean bar_dragged(GtkWidget *widget, GdkEventButton *e, gpointer data) {
    (void)widget;
    (void)data;
    gtk_window_begin_move_drag(GTK_WINDOW(g_bar.window), (int)e->button, (int)e->x_root, (int)e->y_root, e->time);
    return TRUE;
}

static void make_bar(void) {
    g_bar.window = iz_panel_new("infinitZoom recorder", 370, 46, false);
    gtk_window_set_decorated(GTK_WINDOW(g_bar.window), FALSE);
    gtk_window_set_accept_focus(GTK_WINDOW(g_bar.window), FALSE);
    gtk_style_context_add_class(gtk_widget_get_style_context(g_bar.window), "bar");
    GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8), *dot = gtk_label_new("\u25CF");
    gtk_container_set_border_width(GTK_CONTAINER(row), 8);
    gtk_style_context_add_class(gtk_widget_get_style_context(dot), "dot");
    g_bar.clock = gtk_label_new("");
    gtk_label_set_xalign(GTK_LABEL(g_bar.clock), 0);
    gtk_widget_set_size_request(g_bar.clock, 92, -1);
    gtk_box_pack_start(GTK_BOX(row), dot, FALSE, FALSE, 4);
    gtk_box_pack_start(GTK_BOX(row), g_bar.clock, TRUE, TRUE, 0);
    g_bar.pause = bar_button(row, "Pause", "Pause or resume (K)", pause_pressed);
    g_bar.retake = bar_button(row, "Retake", "Record this card again (J)", retake_pressed);
    GtkWidget *stop = bar_button(row, "Stop", NULL, stop_pressed);
    gtk_style_context_add_class(gtk_widget_get_style_context(stop), "stop");
    gtk_container_add(GTK_CONTAINER(g_bar.window), row);
    gtk_widget_add_events(g_bar.window, GDK_BUTTON_PRESS_MASK);
    g_signal_connect(g_bar.window, "button-press-event", G_CALLBACK(bar_dragged), NULL);
}

void iz_bar_show(void) {
    if (!g_bar.window) make_bar();
    GdkRectangle room = iz_screen_area(true);
    gtk_window_set_focus_on_map(GTK_WINDOW(g_bar.window), FALSE);
    gtk_window_move(GTK_WINDOW(g_bar.window), room.x + room.width / 2 - 185, room.y + 12);
    gtk_widget_show_all(g_bar.window);
}

void iz_bar_dress(const char *clock, bool paused, bool pausable) {
    if (!g_bar.window) return;
    gtk_label_set_text(GTK_LABEL(g_bar.clock), clock);
    gtk_button_set_label(GTK_BUTTON(g_bar.pause), paused ? "Resume" : "Pause");
    gtk_widget_set_sensitive(g_bar.pause, pausable);
    gtk_widget_set_sensitive(g_bar.retake, pausable);
}

void iz_bar_hide(void) {
    if (g_bar.window) gtk_widget_hide(g_bar.window);
}
