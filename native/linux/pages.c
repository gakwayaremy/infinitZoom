#include "linux.h"
#include "../shared/term.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <webkit2/webkit2.h>

typedef struct {
    uint64_t item, used, drawn;
    GtkWidget *plug;
    WebKitWebView *view;
    char *source, *file;
    double scrolled, x, y, w, h, zoom, radius;
    bool live, terminal;
    IZTerm *term;
} Page;

static GHashTable *g_pages;
static uint64_t g_uses;

static const char *const HOLD_MEDIA = "document.querySelectorAll('video,audio').forEach(m=>{if(!m.paused){m.dataset.izHeld='1';m.pause()}});0";
static const char *const FREE_MEDIA = "document.querySelectorAll('[data-iz-held]').forEach(m=>{delete m.dataset.izHeld;m.play()});0";

static Page *page_of(uint64_t item) { return g_pages ? g_hash_table_lookup(g_pages, &item) : NULL; }

static void tell_script(Page *page, const char *script) { webkit_web_view_evaluate_javascript(page->view, script, -1, NULL, NULL, NULL, NULL, NULL); }

static void free_page(gpointer data) {
    Page *page = data;
    iz_term_close(&page->term);
    webkit_web_view_stop_loading(page->view);
    g_signal_handlers_disconnect_by_data(page->view, page);
    g_signal_handlers_disconnect_by_data(webkit_web_view_get_user_content_manager(page->view), page);
    gtk_widget_destroy(page->plug);
    free(page->source);
    free(page->file);
    free(page);
}

static gboolean say_loaded(gpointer data) {
    IZAsk *with = data;
    Page *page = page_of(with->item);
    if (page && page->drawn == with->token) {
        const char *uri = webkit_web_view_get_uri(page->view);
        iz_emit_at(IZ_PAGE_LOADED, page->item, 0, 0, 0, uri ? uri : "");
    }
    free(with);
    return G_SOURCE_REMOVE;
}

static void loaded_after(Page *page, guint wait) {
    IZAsk *with = calloc(1, sizeof(IZAsk));
    with->item = page->item;
    with->token = ++page->drawn;
    g_timeout_add(wait, say_loaded, with);
}

static void load_changed(WebKitWebView *view, WebKitLoadEvent event, Page *page) {
    (void)view;
    if (event != WEBKIT_LOAD_FINISHED) return;
    if (page->scrolled > 0) {
        char *script = iz_format("window.scrollTo(0,%d);0", (int)page->scrolled);
        tell_script(page, script);
        free(script);
    }
    page->scrolled = 0;
    loaded_after(page, 1200);
}

static gboolean load_failed(WebKitWebView *view, WebKitLoadEvent event, const char *uri, GError *error, Page *page) {
    (void)event;
    (void)page;
    if (g_error_matches(error, WEBKIT_NETWORK_ERROR, WEBKIT_NETWORK_ERROR_CANCELLED) || g_error_matches(error, WEBKIT_POLICY_ERROR, WEBKIT_POLICY_ERROR_FRAME_LOAD_INTERRUPTED_BY_POLICY_CHANGE)) return FALSE;
    char *html = iz_trouble_page(error->message);
    webkit_web_view_load_alternate_html(view, html, uri, NULL);
    free(html);
    return TRUE;
}

static void title_changed(WebKitWebView *view, GParamSpec *what, Page *page) {
    (void)what;
    const char *title = webkit_web_view_get_title(view);
    if (title && *title) iz_emit_at(IZ_PAGE_TITLE, page->item, 0, 0, 0, title);
}

static void page_died(WebKitWebView *view, WebKitWebProcessTerminationReason why, Page *page) {
    (void)why;
    (void)page;
    webkit_web_view_reload(view);
}

static void term_said(WebKitUserContentManager *manager, WebKitJavascriptResult *result, Page *page) {
    (void)manager;
    char *text = jsc_value_to_string(webkit_javascript_result_get_js_value(result));
    iz_term_message(&page->term, page->item, text);
    g_free(text);
}

typedef struct {
    uint64_t item, serial;
    char *script;
} TermOutput;

static gboolean term_output(gpointer data) {
    TermOutput *out = data;
    Page *page = page_of(out->item);
    if (page && page->terminal && iz_term_serial(page->term) == out->serial) tell_script(page, out->script);
    free(out->script);
    free(out);
    return G_SOURCE_REMOVE;
}

void iz_term_post(uint64_t item, uint64_t serial, char *script) {
    TermOutput *out = malloc(sizeof(TermOutput));
    *out = (TermOutput){item, serial, script};
    g_idle_add(term_output, out);
}

/* The terminal page is the only thing its view may show. */
static gboolean stay_put(WebKitWebView *view, WebKitPolicyDecision *decision, WebKitPolicyDecisionType type, Page *page) {
    (void)view;
    (void)page;
    if (type == WEBKIT_POLICY_DECISION_TYPE_RESPONSE) return FALSE;
    WebKitNavigationAction *action = webkit_navigation_policy_decision_get_navigation_action(WEBKIT_NAVIGATION_POLICY_DECISION(decision));
    const char *uri = webkit_uri_request_get_uri(webkit_navigation_action_get_request(action));
    if (type == WEBKIT_POLICY_DECISION_TYPE_NAVIGATION_ACTION && g_strcmp0(uri, "about:blank") == 0) return FALSE;
    webkit_policy_decision_ignore(decision);
    return TRUE;
}

static GtkWidget *open_here(WebKitWebView *view, WebKitNavigationAction *action, Page *page) {
    (void)page;
    webkit_web_view_load_request(view, webkit_navigation_action_get_request(action));
    return NULL;
}

static void run_clicked(WebKitUserContentManager *manager, WebKitJavascriptResult *result, Page *page) {
    (void)manager;
    (void)result;
    if (!page->source) return;
    iz_emit_at(IZ_RUN, page->item, 0, 0, 0, "");
    iz_focus_board();
}

static gboolean released(GtkWidget *widget, GdkEventButton *e, Page *page) {
    (void)widget;
    (void)e;
    iz_plug_focus(page->plug);
    return FALSE;
}

static gboolean typed(GtkWidget *widget, GdkEventKey *e, Page *page) {
    (void)widget;
    bool forced = (e->state & GDK_CONTROL_MASK) != 0, right = e->keyval == GDK_KEY_Right, left = e->keyval == GDK_KEY_Left;
    bool next = e->keyval == GDK_KEY_Page_Down, prev = e->keyval == GDK_KEY_Page_Up;
    /* A shell needs Escape and Ctrl+arrows, so a terminal is left with Shift+Escape. */
    if (page->terminal && !(e->keyval == GDK_KEY_Escape && (e->state & GDK_SHIFT_MASK))) {
        if (iz_is_presenting() && (next || prev) && !(e->state & GDK_SHIFT_MASK)) {
            iz_emit_at(IZ_STEP, 0, 0, 0, next ? 1 : -1, "");
            return TRUE;
        }
        return FALSE;
    }
    if (e->keyval == GDK_KEY_Escape) {
        iz_focus_board();
        iz_emit_at(IZ_LEAVE, 0, 0, 0, 0, "");
        return TRUE;
    }
    if ((forced && (left || right)) || (iz_is_presenting() && (next || prev || (page->source && (left || right))))) {
        iz_emit_at(IZ_STEP, 0, 0, 0, right || next ? 1 : -1, "");
        return TRUE;
    }
    return FALSE;
}

static gboolean pinched(GtkWidget *widget, GdkEventScroll *e, Page *page) {
    (void)widget;
    if (!(e->state & GDK_CONTROL_MASK)) return FALSE;
    double x = 0, y = 0, dx = 0, dy = 0;
    if (!gdk_event_get_scroll_deltas((GdkEvent *)e, &dx, &dy)) dy = e->direction == GDK_SCROLL_UP ? -1 : 1;
    iz_pointer_in_board(&x, &y, NULL);
    iz_emit_at(IZ_PINCH, 0, x, y, exp(-dy * 0.12), "");
    (void)page;
    return TRUE;
}

static void retire_oldest(void) {
    if (g_hash_table_size(g_pages) < 8) return;
    GHashTableIter all;
    gpointer value;
    Page *oldest = NULL;
    g_hash_table_iter_init(&all, g_pages);
    while (g_hash_table_iter_next(&all, NULL, &value)) {
        Page *page = value;
        if (!page->live && !page->terminal && (!oldest || page->used < oldest->used)) oldest = page;
    }
    if (oldest) g_hash_table_remove(g_pages, &oldest->item);
}

static Page *open_page(uint64_t item, const char *address, bool written, bool terminal, double w, double h) {
    if (!g_pages) g_pages = g_hash_table_new_full(g_int64_hash, g_int64_equal, NULL, free_page);
    retire_oldest();
    Page *page = calloc(1, sizeof(Page));
    page->item = item;
    page->w = w;
    page->h = h;
    page->zoom = 1;
    page->terminal = terminal;
    WebKitUserContentManager *manager = webkit_user_content_manager_new();
    WebKitWebsitePolicies *policies = webkit_website_policies_new_with_policies("autoplay", WEBKIT_AUTOPLAY_ALLOW, NULL);
    page->view = g_object_new(WEBKIT_TYPE_WEB_VIEW, "user-content-manager", manager, "website-policies", policies, NULL);
    WebKitSettings *settings = webkit_web_view_get_settings(page->view);
    webkit_settings_set_enable_fullscreen(settings, TRUE);
    webkit_settings_set_enable_back_forward_navigation_gestures(settings, TRUE);
    webkit_settings_set_media_playback_requires_user_gesture(settings, FALSE);
    if (written) {
        g_signal_connect(manager, "script-message-received::run", G_CALLBACK(run_clicked), page);
        webkit_user_content_manager_register_script_message_handler(manager, "run");
    }
    if (terminal) {
        g_signal_connect(manager, "script-message-received::term", G_CALLBACK(term_said), page);
        webkit_user_content_manager_register_script_message_handler(manager, "term");
        webkit_settings_set_javascript_can_access_clipboard(settings, TRUE);
        g_signal_connect(page->view, "decide-policy", G_CALLBACK(stay_put), page);
    }
    page->plug = iz_plug_new();
    gtk_container_add(GTK_CONTAINER(page->plug), GTK_WIDGET(page->view));
    g_signal_connect(page->view, "load-changed", G_CALLBACK(load_changed), page);
    g_signal_connect(page->view, "load-failed", G_CALLBACK(load_failed), page);
    g_signal_connect(page->view, "notify::title", G_CALLBACK(title_changed), page);
    g_signal_connect(page->view, "web-process-terminated", G_CALLBACK(page_died), page);
    g_signal_connect(page->view, "create", G_CALLBACK(open_here), page);
    g_signal_connect(page->view, "button-release-event", G_CALLBACK(released), page);
    g_signal_connect(page->view, "key-press-event", G_CALLBACK(typed), page);
    g_signal_connect(page->view, "scroll-event", G_CALLBACK(pinched), page);
    webkit_web_view_set_zoom_level(page->view, iz_scale());
    iz_plug_park(page->plug, w, h);
    iz_plug_show(page->plug);
    iz_plug_park(page->plug, w, h);
    g_hash_table_insert(g_pages, &page->item, page);
    if (terminal) {
        webkit_web_view_load_html(page->view, address, NULL);
    } else {
        char *uri = *address == '/' ? g_filename_to_uri(address, NULL, NULL) : g_strdup(address);
        if (uri) webkit_web_view_load_uri(page->view, uri);
        g_free(uri);
    }
    g_object_unref(manager);
    g_object_unref(policies);
    return page;
}

static void open_now(IZAsk *with) {
    Page *page = page_of(with->item);
    if (!page) page = open_page(with->item, with->one, false, false, with->w, with->h);
    page->used = ++g_uses;
}

void iz_page_open(uint64_t item, const uint8_t *address, size_t len, double w, double h) { iz_ask(open_now, (IZAsk){.item = item, .one = iz_text(address, len), .w = w, .h = h}); }

static void open_terminal(IZAsk *with) {
    Page *page = page_of(with->item);
    if (!page) {
        char *fonts = iz_font_folder(), *folder = iz_format("%s/../terminal", fonts), *html = iz_term_page(folder);
        page = open_page(with->item, html, false, true, with->w, with->h);
        free(html);
        free(folder);
        free(fonts);
    }
    page->used = ++g_uses;
}

void iz_term_open(uint64_t item, double w, double h) { iz_ask(open_terminal, (IZAsk){.item = item, .w = w, .h = h}); }

static void scrolled_to(GObject *view, GAsyncResult *result, gpointer data) {
    uint64_t item = (uint64_t)(uintptr_t)data;
    JSCValue *value = webkit_web_view_evaluate_javascript_finish(WEBKIT_WEB_VIEW(view), result, NULL);
    Page *page = page_of(item);
    if (page) {
        page->scrolled = value && jsc_value_is_number(value) ? jsc_value_to_double(value) : 0;
        char *uri = g_filename_to_uri(page->file, NULL, NULL);
        webkit_web_view_load_uri(page->view, uri);
        g_free(uri);
    }
    if (value) g_object_unref(value);
}

static bool strayed(Page *page) {
    const char *uri = webkit_web_view_get_uri(page->view);
    char *path = uri ? g_filename_from_uri(uri, NULL, NULL) : NULL;
    bool away = !page->live && !webkit_web_view_is_loading(page->view) && g_strcmp0(path, page->file) != 0;
    g_free(path);
    return away;
}

static void open_card(IZAsk *with) {
    Page *page = page_of(with->item);
    bool same = page && page->source && strcmp(page->source, with->two) == 0, away = page && page->file && strayed(page);
    char *media = iz_media_of(with->one);
    if (!same) iz_write_card(with->one, media, with->two);
    free(media);
    if (!page) {
        page = open_page(with->item, with->one, true, false, with->w, with->h);
    } else if (with->flag && !same && !away && !webkit_web_view_is_loading(page->view)) {
        char *script = iz_swap_script(with->two);
        tell_script(page, script);
        free(script);
        loaded_after(page, 500);
    } else if (!same || away) {
        free(page->file);
        page->file = strdup(with->one);
        webkit_web_view_evaluate_javascript(page->view, "window.scrollY", -1, NULL, NULL, NULL, scrolled_to, (gpointer)(uintptr_t)page->item);
    }
    free(page->file);
    free(page->source);
    page->file = strdup(with->one);
    page->source = strdup(with->two);
    page->used = ++g_uses;
}

void iz_card_open(uint64_t item, const uint8_t *path, size_t len, const uint8_t *text, size_t text_len, double w, double h, uint64_t swap) {
    iz_ask(open_card, (IZAsk){.item = item, .one = iz_text(path, len), .two = iz_text(text, text_len), .w = w, .h = h, .flag = swap});
}

static IZRect g_room;

static void shape_page(Page *page) {
    double scale = iz_scale();
    int w = (int)round(page->w * scale), h = (int)round(page->h * scale), r = (int)round(page->radius * scale);
    cairo_region_t *shape = cairo_region_create();
    for (int y = 0; y < h; y++) {
        int edge = y < r ? r - y : y >= h - r ? y - (h - r) + 1 : 0;
        int in = edge ? (int)round(r - sqrt(MAX(0, (double)r * r - (edge - 0.5) * (edge - 0.5)))) : 0;
        cairo_rectangle_int_t line = {in, y, w - in * 2, edge ? 1 : h - 2 * r};
        cairo_region_union_rectangle(shape, &line);
        y += line.height - 1;
    }
    cairo_rectangle_int_t room = {(int)round((g_room.x - page->x) * scale), (int)round((g_room.y - page->y) * scale), (int)round(g_room.w * scale), (int)round(g_room.h * scale)};
    cairo_region_intersect_rectangle(shape, &room);
    iz_plug_shape(page->plug, shape);
    cairo_region_destroy(shape);
}

static void clip_now(IZAsk *with) {
    g_room = (IZRect){with->x, with->y, with->w, with->h};
    GHashTableIter all;
    gpointer value;
    if (!g_pages) return;
    g_hash_table_iter_init(&all, g_pages);
    while (g_hash_table_iter_next(&all, NULL, &value)) {
        if (((Page *)value)->live) shape_page(value);
    }
}

void iz_page_clip(double x, double y, double w, double h) { iz_ask(clip_now, (IZAsk){.x = x, .y = y, .w = w, .h = h}); }

static void show_now(IZAsk *with) {
    Page *page = page_of(with->item);
    if (!page) return;
    page->x = with->x;
    page->y = with->y;
    page->w = with->w;
    page->h = with->h;
    page->radius = with->extra;
    if (page->zoom != with->zoom) webkit_web_view_set_zoom_level(page->view, with->zoom * iz_scale());
    page->zoom = with->zoom;
    iz_plug_place(page->plug, (IZRect){with->x, with->y, with->w, with->h});
    shape_page(page);
    if (page->live) return;
    page->live = true;
    page->used = ++g_uses;
    tell_script(page, FREE_MEDIA);
    if (page->source) tell_script(page, IZ_ARRIVE_SCRIPT);
    iz_plug_raise(page->plug);
}

static struct {
    uint64_t item;
    double x, y, w, h, zoom, radius;
} g_shown;

void iz_page_show(uint64_t item, double x, double y, double w, double h, double zoom, double radius) {
    bool same = g_shown.item == item && g_shown.x == x && g_shown.y == y && g_shown.w == w && g_shown.h == h && g_shown.zoom == zoom && g_shown.radius == radius;
    if (same) return;
    g_shown.item = item;
    g_shown.x = x;
    g_shown.y = y;
    g_shown.w = w;
    g_shown.h = h;
    g_shown.zoom = zoom;
    g_shown.radius = radius;
    iz_ask(show_now, (IZAsk){.item = item, .x = x, .y = y, .w = w, .h = h, .zoom = zoom, .extra = radius});
}

static void hide_now(IZAsk *with) {
    Page *page = page_of(with->item);
    if (!page || !page->live) return;
    page->live = false;
    tell_script(page, HOLD_MEDIA);
    iz_plug_shape(page->plug, NULL);
    iz_plug_park(page->plug, page->w, page->h);
    if (iz_board_is_active()) iz_focus_board();
}

void iz_page_hide(uint64_t item) {
    if (g_shown.item == item) g_shown.item = 0;
    iz_ask(hide_now, (IZAsk){.item = item});
}

static void close_now(IZAsk *with) {
    Page *page = page_of(with->item);
    if (!page) return;
    bool live = page->live;
    g_hash_table_remove(g_pages, &with->item);
    if (live) iz_focus_board();
}

void iz_page_close(uint64_t item) {
    if (g_shown.item == item) g_shown.item = 0;
    iz_ask(close_now, (IZAsk){.item = item});
}

static void go_now(IZAsk *with) {
    Page *page = page_of(with->item);
    if (!page) return;
    if (with->flag == 0) webkit_web_view_go_back(page->view);
    if (with->flag == 1) webkit_web_view_go_forward(page->view);
    if (with->flag == 2) webkit_web_view_reload(page->view);
}

void iz_page_go(uint64_t item, uint64_t action) { iz_ask(go_now, (IZAsk){.item = item, .flag = action}); }

static void photo_taken(GObject *view, GAsyncResult *result, gpointer data) {
    IZAsk *with = data;
    cairo_surface_t *shot = webkit_web_view_get_snapshot_finish(WEBKIT_WEB_VIEW(view), result, NULL);
    int w = 0, h = 0;
    uint8_t *pixels = shot ? iz_rgba_from_surface(shot, &w, &h) : NULL;
    if (pixels) {
        for (size_t i = 3; i < (size_t)w * (size_t)h * 4; i += 4) pixels[i] = 255;
        GdkPixbuf *view_of = gdk_pixbuf_new_from_data(pixels, GDK_COLORSPACE_RGB, TRUE, 8, w, h, w * 4, NULL, NULL);
        char *folder = iz_folder_of(with->one);
        iz_make_folders(folder);
        gdk_pixbuf_save(view_of, with->one, "jpeg", NULL, "quality", "88", NULL);
        free(folder);
        g_object_unref(view_of);
        iz_publish_pixels(with->token, pixels, (size_t)w, (size_t)h);
    } else {
        iz_fail_pixels(with->token);
    }
    if (shot) cairo_surface_destroy(shot);
    free(with->one);
    free(with);
}

static void photograph(IZAsk *with) {
    Page *page = page_of(with->item);
    if (!page) {
        iz_fail_pixels(with->token);
        return;
    }
    const char *uri = webkit_web_view_get_uri(page->view);
    iz_emit_at(IZ_PAGE_ADDRESS, page->item, 0, 0, 0, uri ? uri : "");
    IZAsk *kept = malloc(sizeof(IZAsk));
    *kept = *with;
    with->one = NULL;
    webkit_web_view_get_snapshot(page->view, WEBKIT_SNAPSHOT_REGION_VISIBLE, WEBKIT_SNAPSHOT_OPTIONS_NONE, NULL, photo_taken, kept);
}

void iz_page_photo(uint64_t item, const uint8_t *path, size_t len, uint64_t side, uint64_t token) {
    (void)side;
    iz_ask(photograph, (IZAsk){.item = item, .one = iz_text(path, len), .token = token});
}
