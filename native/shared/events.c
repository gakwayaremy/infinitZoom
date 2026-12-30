#include "shared.h"
#include <stdlib.h>
#include <string.h>

extern uint64_t blood_ui_post_event(uint64_t host, uint64_t kind, uint64_t mods, int64_t a, int64_t b);

static const uint64_t WAKE_KIND = 0x4101;

typedef struct Event {
    struct Event *next;
    uint64_t kind, item;
    double x, y, a;
    char *text;
    size_t len;
} Event;

typedef struct Pixels {
    struct Pixels *next;
    uint64_t token;
    uint8_t *bytes;
    size_t size;
} Pixels;

static uint64_t g_host;
static IZLock *g_lock;
static Event *g_first, *g_last;
static Pixels *g_pixels;

void iz_events_open(uint64_t host) {
    g_host = host;
    if (!g_lock) g_lock = iz_lock_new();
}

static bool same_gesture(uint64_t kind, uint64_t item) {
    return g_last && g_last->kind == kind && g_last->item == item && (kind == IZ_PINCH || kind == IZ_PAN);
}

void iz_emit_at(uint64_t kind, uint64_t item, double x, double y, double a, const char *text) {
    if (!g_lock) return;
    iz_lock(g_lock);
    if (same_gesture(kind, item)) {
        if (kind == IZ_PINCH) {
            g_last->a *= a;
        } else {
            g_last->x += x;
            g_last->y += y;
        }
    } else {
        Event *e = calloc(1, sizeof(Event));
        *e = (Event){.kind = kind, .item = item, .x = x, .y = y, .a = a, .text = strdup(text ? text : ""), .len = text ? strlen(text) : 0};
        if (g_last) g_last->next = e;
        else g_first = e;
        g_last = e;
    }
    iz_unlock(g_lock);
    if (g_host) blood_ui_post_event(g_host, WAKE_KIND, 0, 0, 0);
}

uint64_t iz_next(uint64_t *kind, uint64_t *item, double *x, double *y, double *a, uint64_t *text_len) {
    if (!g_lock) return 0;
    iz_lock(g_lock);
    Event *e = g_first;
    if (e) {
        *kind = e->kind;
        *item = e->item;
        *x = e->x;
        *y = e->y;
        *a = e->a;
        *text_len = e->len;
    }
    iz_unlock(g_lock);
    return e ? 1 : 0;
}

uint64_t iz_take_text(uint8_t *out, size_t cap) {
    if (!g_lock) return 0;
    iz_lock(g_lock);
    Event *e = g_first;
    if (e) {
        g_first = e->next;
        if (!g_first) g_last = NULL;
    }
    iz_unlock(g_lock);
    if (!e) return 0;
    size_t len = e->len <= cap ? e->len : 0;
    if (len) memcpy(out, e->text, len);
    free(e->text);
    free(e);
    return len;
}

void iz_fail_pixels(uint64_t token) { iz_emit_at(IZ_PIXELS_FAILED, token, 0, 0, 0, ""); }

void iz_publish_pixels(uint64_t token, uint8_t *rgba, size_t w, size_t h) {
    Pixels *p = calloc(1, sizeof(Pixels));
    iz_lock(g_lock);
    *p = (Pixels){.next = g_pixels, .token = token, .bytes = rgba, .size = w * h * 4};
    g_pixels = p;
    iz_unlock(g_lock);
    iz_emit_at(IZ_PIXELS, token, (double)w, (double)h, 0, "");
}

uint64_t iz_take_pixels(uint64_t token, uint8_t *out, size_t cap) {
    iz_lock(g_lock);
    Pixels **at = &g_pixels;
    while (*at && (*at)->token != token) at = &(*at)->next;
    Pixels *found = *at;
    if (found) *at = found->next;
    iz_unlock(g_lock);
    if (!found) return 0;
    size_t size = found->size <= cap ? found->size : 0;
    if (size) memcpy(out, found->bytes, size);
    free(found->bytes);
    free(found);
    return size;
}
