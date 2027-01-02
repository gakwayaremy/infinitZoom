#include "shared.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

static const double TRAIL_SECONDS = 0.35, SPOT_RADIUS = 150, PEN_WIDTH = 5, CAMERA_MARGIN = 28, TOOLBAR_ROOM = 86, GLIDE_SECONDS = 0.45, CORNER_REACH = 22;
static const int LARGEST_CAMERA = 1280;

typedef struct {
    double x, y;
} Point;

typedef struct {
    Point *points;
    size_t count, room;
    double width;
} Stroke;

typedef struct {
    double x, y, at;
} Trace;

static struct {
    IZLock *lock;
    uint64_t tool, turn;
    Point pointer;
    Trace trail[128];
    size_t traces;
    Stroke *strokes;
    size_t count, room;
    bool drawing, presenting, whole;
    double zoom, origin_x, origin_y, room_w, room_h, scale;
    uint64_t layout;
    Point spot;
    IZRect from;
    double glide_at;
    IZRect window, window_from;
    double window_radius, window_at, inset_x, inset_y;
    uint64_t grip;
    IZGrade grade;
    IZImage shown;
} g = {.zoom = 1, .scale = 1, .spot = {1, 1}, .grade = {.v = {[GRADE_ZOOM] = 1, [GRADE_SIZE] = 0.26, [GRADE_CORNERS] = 0.2, [GRADE_OUTLINE] = 3, [GRADE_MIRROR] = 1}}};

static void hold(void) {
    if (!g.lock) g.lock = iz_lock_new();
    iz_lock(g.lock);
}

static void let_go(void) { iz_unlock(g.lock); }

static void changed(void) {
    g.turn++;
    let_go();
    iz_overlay_changed();
}

static double least(double a, double b) { return a < b ? a : b; }
static double most(double a, double b) { return a > b ? a : b; }
static double between(double v, double low, double high) { return least(most(v, low), high); }

uint64_t iz_overlay_turn(void) {
    hold();
    uint64_t turn = g.turn;
    let_go();
    return turn;
}

static bool floats(uint64_t layout) { return layout == CAMERA_CIRCLE || layout == CAMERA_SQUARE; }

static IZRect camera_room(void) {
    double foot = floats(g.layout) && !g.presenting && !g.whole ? TOOLBAR_ROOM : 0;
    return (IZRect){0, 0, g.room_w, g.room_h - foot};
}

static double along(double spot, double from, double room, double side) {
    return round(from + CAMERA_MARGIN + spot * most(room - side - CAMERA_MARGIN * 2, 0));
}

static IZRect camera_target(void) {
    IZRect room = camera_room();
    if (g.layout == CAMERA_FULL || g.layout == CAMERA_CARD) return room;
    if (g.layout == CAMERA_SIDE) {
        double w = round(room.w * 0.28);
        return (IZRect){room.x + room.w - w, room.y, w, room.h};
    }
    double shorter = least(room.w, room.h);
    double side = round(least(shorter * g.grade.v[GRADE_SIZE], shorter - CAMERA_MARGIN * 2));
    return (IZRect){along(g.spot.x, room.x, room.w, side), along(g.spot.y, room.y, room.h, side), side, side};
}

static double glide(void) { return g.glide_at > 0 ? between((iz_now() - g.glide_at) / GLIDE_SECONDS, 0, 1) : 1; }

static IZRect camera_now(void) {
    IZRect to = camera_target();
    double part = 1 - pow(1 - glide(), 4);
    if (part >= 1) return to;
    return (IZRect){g.from.x + (to.x - g.from.x) * part, g.from.y + (to.y - g.from.y) * part, g.from.w + (to.w - g.from.w) * part, g.from.h + (to.h - g.from.h) * part};
}

static double eased(double since) {
    double part = since > 0 ? between((iz_now() - since) / GLIDE_SECONDS, 0, 1) : 1;
    return 1 - pow(1 - part, 4);
}

static IZRect hole_now(void) {
    IZRect to = g.window, from = g.window_from;
    double part = eased(g.window_at);
    IZRect r = part >= 1 ? to : (IZRect){from.x + (to.x - from.x) * part, from.y + (to.y - from.y) * part, from.w + (to.w - from.w) * part, from.h + (to.h - from.h) * part};
    r.x += g.inset_x;
    r.y += g.inset_y;
    return r;
}

IZRect iz_camera_hole(void) {
    hold();
    IZRect r = g.layout == CAMERA_CARD ? hole_now() : (IZRect){0};
    let_go();
    return r;
}

void iz_camera_window(double x, double y, double w, double h, double radius, uint64_t glide) {
    hold();
    IZRect from = hole_now();
    from.x -= g.inset_x;
    from.y -= g.inset_y;
    if (g.window.w <= 0) from = (IZRect){x + w / 2, y + h / 2, 0, 0};
    g.window = (IZRect){x, y, w, h};
    g.window_from = from;
    g.window_radius = radius;
    g.window_at = glide ? iz_now() : 0;
    changed();
}

void iz_overlay_inset(double x, double y) {
    hold();
    bool same = g.inset_x == x && g.inset_y == y;
    g.inset_x = x;
    g.inset_y = y;
    if (same) let_go();
    else changed();
}

IZRect iz_camera_place(void) {
    hold();
    IZRect r = camera_now();
    let_go();
    return r;
}

uint64_t iz_camera_layout(void) {
    hold();
    uint64_t layout = g.layout;
    let_go();
    return layout;
}

void iz_camera(uint64_t layout) {
    hold();
    if (g.layout != CAMERA_OFF && layout != CAMERA_OFF && g.layout != layout) {
        g.from = camera_now();
        g.glide_at = iz_now();
    }
    g.layout = layout;
    if (layout != CAMERA_CARD) g.window = g.window_from = (IZRect){0};
    changed();
    iz_camera_wanted(layout);
}

void iz_camera_look(const double *numbers, size_t count) {
    if (count != GRADE_COUNT) return;
    hold();
    memcpy(g.grade.v, numbers, sizeof(g.grade.v));
    changed();
}

void iz_camera_forget_frame(void) {
    hold();
    free(g.shown.bytes);
    g.shown = (IZImage){0};
    changed();
}

void iz_camera_frame(const uint8_t *bgrx, int w, int h, int stride) {
    hold();
    IZRect place = camera_target();
    IZGrade grade = g.grade;
    double scale = g.scale;
    bool wanted = g.layout != CAMERA_OFF;
    let_go();
    if (!wanted || place.w < 2 || place.h < 2) return;
    double long_side = most(place.w, place.h) * scale;
    if (long_side > LARGEST_CAMERA) scale *= LARGEST_CAMERA / long_side;
    IZImage made = {0};
    iz_grade(bgrx, w, h, stride, &grade, (int)(place.w * scale), (int)(place.h * scale), &made);
    if (!made.bytes) return;
    hold();
    free(g.shown.bytes);
    g.shown = made;
    changed();
}

static double corner_radius(IZRect r) {
    double half = least(r.w, r.h) / 2;
    return g.layout == CAMERA_CIRCLE ? half : g.layout == CAMERA_SQUARE ? half * g.grade.v[GRADE_CORNERS] : 0;
}

static double outside_rounded(double x, double y, IZRect r, double radius) {
    double dx = fabs(x - (r.x + r.w / 2)) - r.w / 2 + radius, dy = fabs(y - (r.y + r.h / 2)) - r.h / 2 + radius;
    return hypot(most(dx, 0), most(dy, 0)) + least(most(dx, dy), 0) - radius;
}

static uint64_t corner_at(double x, double y) {
    IZRect hole = hole_now();
    if (hole.w <= 0) return 0;
    bool left = fabs(x - hole.x) <= CORNER_REACH, right = fabs(x - hole.x - hole.w) <= CORNER_REACH;
    bool top = fabs(y - hole.y) <= CORNER_REACH, bottom = fabs(y - hole.y - hole.h) <= CORNER_REACH;
    if (!(left || right) || !(top || bottom)) return 0;
    return top ? (left ? 1 : 2) : (left ? 3 : 4);
}

static bool in_hole(double x, double y) {
    IZRect hole = hole_now();
    return hole.w > 0 && outside_rounded(x, y, hole, least(g.window_radius, least(hole.w, hole.h) / 2)) <= 0;
}

bool iz_camera_hit(double x, double y) {
    hold();
    IZRect r = camera_now();
    bool hit = g.layout != CAMERA_OFF && outside_rounded(x, y, r, corner_radius(r)) <= 0;
    if (hit && g.layout == CAMERA_CARD) hit = corner_at(x, y) != 0 || !in_hole(x, y);
    let_go();
    return hit;
}

uint64_t iz_camera_grip(double x, double y) {
    hold();
    uint64_t grip = g.layout == CAMERA_CARD ? corner_at(x, y) : 0;
    let_go();
    return grip;
}

void iz_camera_press(double x, double y) {
    hold();
    g.grip = g.layout == CAMERA_CARD ? corner_at(x, y) : 0;
    let_go();
}

void iz_camera_drag(double dx, double dy) {
    hold();
    if (g.layout == CAMERA_CARD) {
        uint64_t grip = g.grip;
        let_go();
        iz_emit_at(IZ_CARD_DRAGGED, grip, dx, dy, 0, "");
        return;
    }
    if (!floats(g.layout)) {
        let_go();
        return;
    }
    IZRect r = camera_now(), room = camera_room();
    double free_w = room.w - r.w - CAMERA_MARGIN * 2, free_h = room.h - r.h - CAMERA_MARGIN * 2;
    g.glide_at = 0;
    g.spot.x = free_w > 0 ? between(g.spot.x + dx / free_w, 0, 1) : 0.5;
    g.spot.y = free_h > 0 ? between(g.spot.y + dy / free_h, 0, 1) : 0.5;
    changed();
}

void iz_overlay_room(double w, double h, double scale, bool whole) {
    hold();
    bool same = g.room_w == w && g.room_h == h && g.scale == scale && g.whole == whole;
    g.room_w = w;
    g.room_h = h;
    g.scale = scale;
    g.whole = whole;
    if (same) let_go();
    else changed();
}

void iz_presenting(uint64_t on) {
    hold();
    g.presenting = on != 0;
    changed();
}

bool iz_is_presenting(void) {
    hold();
    bool on = g.presenting;
    let_go();
    return on;
}

uint64_t iz_overlay_tool(void) {
    hold();
    uint64_t tool = g.tool;
    let_go();
    return tool;
}

void iz_tool(uint64_t tool) {
    hold();
    g.tool = tool;
    g.traces = 0;
    g.drawing = false;
    changed();
}

void iz_overlay_pointer(double x, double y) {
    hold();
    bool moved = g.pointer.x != x || g.pointer.y != y;
    g.pointer = (Point){x, y};
    if (g.tool == TOOL_LASER) {
        double now = iz_now();
        size_t old = 0;
        while (old < g.traces && now - g.trail[old].at > TRAIL_SECONDS) old++;
        if (old == 0 && g.traces == sizeof(g.trail) / sizeof(*g.trail)) old = 1;
        memmove(g.trail, g.trail + old, (g.traces - old) * sizeof(Trace));
        g.traces -= old;
        if (moved || !g.traces) g.trail[g.traces++] = (Trace){x, y, now};
        moved = moved || old > 0 || g.traces > 1;
    }
    if (moved && (g.tool == TOOL_LASER || g.tool == TOOL_SPOTLIGHT)) changed();
    else let_go();
}

static Point world(double x, double y) { return (Point){(x - g.origin_x) / g.zoom, (y - g.origin_y) / g.zoom}; }

static void add_point(Stroke *s, Point p) {
    if (s->count == s->room) {
        s->room = s->room ? s->room * 2 : 64;
        s->points = realloc(s->points, s->room * sizeof(Point));
    }
    s->points[s->count++] = p;
}

void iz_overlay_pen_down(double x, double y) {
    hold();
    if (g.count == g.room) {
        g.room = g.room ? g.room * 2 : 16;
        g.strokes = realloc(g.strokes, g.room * sizeof(Stroke));
    }
    g.strokes[g.count] = (Stroke){.width = PEN_WIDTH / g.zoom};
    add_point(&g.strokes[g.count++], world(x, y));
    g.drawing = true;
    changed();
}

void iz_overlay_pen_move(double x, double y) {
    hold();
    if (g.drawing && g.count) {
        Stroke *s = &g.strokes[g.count - 1];
        Point last = s->points[s->count - 1], p = world(x, y);
        if (hypot(p.x - last.x, p.y - last.y) * g.zoom >= 1.5) add_point(s, p);
    }
    changed();
}

void iz_overlay_pen_up(void) {
    hold();
    g.drawing = false;
    let_go();
}

void iz_ink_view(double x, double y, double zoom) {
    hold();
    bool same = g.origin_x == x && g.origin_y == y && g.zoom == zoom;
    g.origin_x = x;
    g.origin_y = y;
    g.zoom = zoom;
    if (same || !g.count) let_go();
    else changed();
}

uint64_t iz_ink_clear(void) {
    hold();
    uint64_t gone = g.count;
    for (size_t i = 0; i < g.count; i++) free(g.strokes[i].points);
    g.count = 0;
    g.drawing = false;
    changed();
    return gone;
}

bool iz_overlay_moves(void) {
    hold();
    bool moves = g.tool == TOOL_LASER || g.tool == TOOL_SPOTLIGHT || (g.layout != CAMERA_OFF && glide() < 1) || (g.layout == CAMERA_CARD && eased(g.window_at) < 1);
    let_go();
    return moves;
}

bool iz_overlay_needed(void) {
    hold();
    bool needed = g.tool != TOOL_NONE || g.count || g.layout != CAMERA_OFF;
    let_go();
    return needed;
}

static void blend(uint8_t *p, uint32_t rgb, double alpha) {
    if (alpha <= 0) return;
    int a = (int)(least(alpha, 1) * 256), rest = 256 - a;
    p[0] = (uint8_t)(((int)(rgb & 255) * a + p[0] * rest) >> 8);
    p[1] = (uint8_t)(((int)(rgb >> 8 & 255) * a + p[1] * rest) >> 8);
    p[2] = (uint8_t)(((int)(rgb >> 16 & 255) * a + p[2] * rest) >> 8);
    p[3] = (uint8_t)((255 * a + p[3] * rest) >> 8);
}

typedef struct {
    int left, top, right, bottom;
} Box;

static Box box_of(const IZCanvas *c, double left, double top, double right, double bottom) {
    Box b = {(int)floor((left - c->x) * c->scale), (int)floor((top - c->y) * c->scale), (int)ceil((right - c->x) * c->scale), (int)ceil((bottom - c->y) * c->scale)};
    if (b.left < 0) b.left = 0;
    if (b.top < 0) b.top = 0;
    if (b.right > c->w) b.right = c->w;
    if (b.bottom > c->h) b.bottom = c->h;
    return b;
}

static uint8_t *pixel(const IZCanvas *c, int x, int y) { return c->bytes + (size_t)y * (size_t)c->stride + (size_t)x * 4; }
static double point_x(const IZCanvas *c, int x) { return (x + 0.5) / c->scale + c->x; }
static double point_y(const IZCanvas *c, int y) { return (y + 0.5) / c->scale + c->y; }

static double from_segment(double x, double y, Point a, Point b, double *part) {
    double dx = b.x - a.x, dy = b.y - a.y, long_side = dx * dx + dy * dy;
    double t = long_side > 0 ? between(((x - a.x) * dx + (y - a.y) * dy) / long_side, 0, 1) : 0;
    if (part) *part = t;
    return hypot(x - a.x - dx * t, y - a.y - dy * t);
}

static void paint_stroke(const IZCanvas *c, const Stroke *s, uint8_t *cover) {
    double half = most(s->width * g.zoom / 2, 0.5), left = INFINITY, top = INFINITY, right = -INFINITY, bottom = -INFINITY;
    for (size_t i = 0; i < s->count; i++) {
        double x = s->points[i].x * g.zoom + g.origin_x, y = s->points[i].y * g.zoom + g.origin_y;
        left = least(left, x);
        right = most(right, x);
        top = least(top, y);
        bottom = most(bottom, y);
    }
    Box all = box_of(c, left - half - 1, top - half - 1, right + half + 1, bottom + half + 1);
    if (all.left >= all.right || all.top >= all.bottom) return;
    size_t wide = (size_t)(all.right - all.left);
    memset(cover, 0, wide * (size_t)(all.bottom - all.top));
    for (size_t i = 0; i < s->count; i++) {
        Point a = s->points[i], b = s->points[i + 1 < s->count ? i + 1 : i];
        a = (Point){a.x * g.zoom + g.origin_x, a.y * g.zoom + g.origin_y};
        b = (Point){b.x * g.zoom + g.origin_x, b.y * g.zoom + g.origin_y};
        Box part = box_of(c, least(a.x, b.x) - half - 1, least(a.y, b.y) - half - 1, most(a.x, b.x) + half + 1, most(a.y, b.y) + half + 1);
        for (int y = part.top; y < part.bottom; y++) {
            for (int x = part.left; x < part.right; x++) {
                double in = between((half - from_segment(point_x(c, x), point_y(c, y), a, b, NULL)) * c->scale + 0.5, 0, 1);
                uint8_t *at = cover + (size_t)(y - all.top) * wide + (size_t)(x - all.left);
                if (in * 255 > *at) *at = (uint8_t)(in * 255);
            }
        }
    }
    for (int y = all.top; y < all.bottom; y++) {
        const uint8_t *row = cover + (size_t)(y - all.top) * wide;
        for (int x = all.left; x < all.right; x++) {
            if (row[x - all.left]) blend(pixel(c, x, y), 0xFF4B3A, row[x - all.left] / 255.0);
        }
    }
}

static void paint_ink(const IZCanvas *c) {
    if (!g.count) return;
    uint8_t *cover = malloc((size_t)c->w * (size_t)c->h);
    for (size_t i = 0; i < g.count; i++) paint_stroke(c, &g.strokes[i], cover);
    free(cover);
}

static void paint_spotlight(const IZCanvas *c) {
    for (int y = 0; y < c->h; y++) {
        double dy = point_y(c, y) - g.pointer.y;
        for (int x = 0; x < c->w; x++) {
            double dx = point_x(c, x) - g.pointer.x;
            bool near = fabs(dy) < SPOT_RADIUS + 1 && fabs(dx) < SPOT_RADIUS + 1;
            double out = near ? between((hypot(dx, dy) - SPOT_RADIUS) * c->scale + 0.5, 0, 1) : 1;
            blend(pixel(c, x, y), 0x000000, 0.72 * out);
        }
    }
}

static void paint_laser(const IZCanvas *c) {
    double now = iz_now();
    for (size_t i = 1; i < g.traces; i++) {
        Trace a = g.trail[i - 1], b = g.trail[i];
        double wide_a = 7 * most(1 - (now - a.at) / TRAIL_SECONDS, 0), wide_b = 7 * most(1 - (now - b.at) / TRAIL_SECONDS, 0);
        Box part = box_of(c, least(a.x, b.x) - 8, least(a.y, b.y) - 8, most(a.x, b.x) + 8, most(a.y, b.y) + 8);
        for (int y = part.top; y < part.bottom; y++) {
            for (int x = part.left; x < part.right; x++) {
                double t = 0, far = from_segment(point_x(c, x), point_y(c, y), (Point){a.x, a.y}, (Point){b.x, b.y}, &t);
                blend(pixel(c, x, y), 0xFF4B3A, 0.6 * between((wide_a + (wide_b - wide_a) * t - far) * c->scale + 0.5, 0, 1));
            }
        }
    }
    Box dot = box_of(c, g.pointer.x - 26, g.pointer.y - 26, g.pointer.x + 26, g.pointer.y + 26);
    for (int y = dot.top; y < dot.bottom; y++) {
        for (int x = dot.left; x < dot.right; x++) {
            double far = hypot(point_x(c, x) - g.pointer.x, point_y(c, y) - g.pointer.y), glow = between(1 - (far - 8) / 18, 0, 1);
            blend(pixel(c, x, y), 0xFF4B3A, most(between((8 - far) * c->scale + 0.5, 0, 1), glow * glow * 0.6));
        }
    }
}

static uint32_t camera_color(double x, double y, IZRect r) {
    const IZImage *m = &g.shown;
    if (!m->bytes) return 0x262626;
    double fill = least(m->w / r.w, m->h / r.h);
    double u = between(m->w / 2.0 + (x - r.x - r.w / 2) * fill - 0.5, 0, m->w - 1.001), v = between(m->h / 2.0 + (y - r.y - r.h / 2) * fill - 0.5, 0, m->h - 1.001);
    int left = (int)u, top = (int)v;
    int fu = (int)((u - left) * 256), fv = (int)((v - top) * 256);
    const uint8_t *a = m->bytes + ((size_t)top * (size_t)m->w + (size_t)left) * 4, *b = a + (size_t)m->w * 4;
    uint32_t rgb = 0;
    for (int c = 2; c >= 0; c--) {
        int value = ((a[c] * (256 - fu) + a[c + 4] * fu) * (256 - fv) + (b[c] * (256 - fu) + b[c + 4] * fu) * fv) >> 16;
        rgb = rgb << 8 | (uint32_t)value;
    }
    return rgb;
}

static bool hides_card(void) { return g.layout == CAMERA_CARD && g.grade.v[GRADE_CARD_PRIVATE] > 0.5; }

bool iz_overlay_hides_card(void) {
    hold();
    bool hides = hides_card();
    let_go();
    return hides;
}

static void paint_camera_alone(const IZCanvas *c) {
    IZRect r = {c->x, c->y, c->w / c->scale, c->h / c->scale};
    for (int y = 0; y < c->h; y++) {
        for (int x = 0; x < c->w; x++) blend(pixel(c, x, y), camera_color(point_x(c, x), point_y(c, y), r), 1);
    }
}

static void paint_camera(const IZCanvas *c) {
    if (g.layout == CAMERA_OFF) return;
    IZRect r = camera_now();
    double radius = corner_radius(r), line = floats(g.layout) ? g.grade.v[GRADE_OUTLINE] : 0;
    Box all = box_of(c, r.x, r.y, r.x + r.w, r.y + r.h);
    IZRect hole = g.layout == CAMERA_CARD ? hole_now() : (IZRect){0};
    bool mine = hides_card();
    double rounded = least(g.window_radius, least(hole.w, hole.h) / 2), rim = hole.w <= 0 ? 0 : mine ? most(g.grade.v[GRADE_OUTLINE], 3) : g.grade.v[GRADE_OUTLINE];
    uint32_t edge = mine ? 0x1668DC : 0xF2F2F2;
    for (int y = all.top; y < all.bottom; y++) {
        for (int x = all.left; x < all.right; x++) {
            double px = point_x(c, x), py = point_y(c, y), out = radius > 0 ? outside_rounded(px, py, r, radius) : -1000;
            double in = between(0.5 - out * c->scale, 0, 1);
            double beyond = 1000;
            if (hole.w > 0) {
                beyond = outside_rounded(px, py, hole, rounded);
                in *= between(0.5 + beyond * c->scale, 0, 1);
            }
            if (in <= 0) continue;
            uint8_t *p = pixel(c, x, y);
            blend(p, camera_color(px, py, r), in);
            if (rim > 0 && beyond <= rim) blend(p, edge, 0.9 * in * between((rim - beyond) * c->scale + 0.5, 0, 1));
            if (line > 0) blend(p, 0xF2F2F2, 0.9 * in * between((out + line) * c->scale + 0.5, 0, 1));
        }
    }
}

void iz_overlay_paint(const IZCanvas *canvas) {
    hold();
    if (canvas->filmed && hides_card()) {
        paint_camera_alone(canvas);
    } else {
        if (g.tool == TOOL_SPOTLIGHT) paint_spotlight(canvas);
        paint_camera(canvas);
        paint_ink(canvas);
        if (g.tool == TOOL_LASER) paint_laser(canvas);
    }
    let_go();
}
