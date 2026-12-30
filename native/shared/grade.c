#include "shared.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

static uint8_t clamped(double v) { return v <= 0 ? 0 : v >= 255 ? 255 : (uint8_t)(v + 0.5); }
static double least(double a, double b) { return a < b ? a : b; }
static double most(double a, double b) { return a > b ? a : b; }

static void shrink(const uint8_t *from, int w, int h, int stride, int by, IZImage *out) {
    out->w = w / by;
    out->h = h / by;
    out->bytes = malloc((size_t)out->w * (size_t)out->h * 4);
    for (int y = 0; y < out->h; y++) {
        uint8_t *to = out->bytes + (size_t)y * (size_t)out->w * 4;
        for (int x = 0; x < out->w; x++, to += 4) {
            unsigned sum[3] = {0};
            for (int j = 0; j < by; j++) {
                const uint8_t *p = from + (size_t)(y * by + j) * (size_t)stride + (size_t)(x * by) * 4;
                for (int i = 0; i < by; i++, p += 4) {
                    for (int c = 0; c < 3; c++) sum[c] += p[c];
                }
            }
            for (int c = 0; c < 3; c++) to[c] = (uint8_t)(sum[c] / (unsigned)(by * by));
            to[3] = 255;
        }
    }
}

static void frame_into(const uint8_t *from, int w, int h, int stride, const IZGrade *g, double aspect, IZImage *out) {
    double seen_w = least(w, h * aspect) / most(g->v[GRADE_ZOOM], 1), seen_h = seen_w / aspect;
    double left = (w - seen_w) / 2 * (1 + g->v[GRADE_ACROSS]), top = (h - seen_h) / 2 * (1 - g->v[GRADE_UP]);
    double step_x = seen_w / out->w, step_y = seen_h / out->h;
    bool mirrored = g->v[GRADE_MIRROR] > 0.5;
    int *columns = malloc((size_t)out->w * sizeof(int));
    unsigned *across = malloc((size_t)out->w * sizeof(unsigned));
    for (int x = 0; x < out->w; x++) {
        double at = left + (x + 0.5) * step_x - 0.5;
        if (mirrored) at = w - 1 - at;
        at = least(most(at, 0), w - 1.001);
        columns[x] = (int)at;
        across[x] = (unsigned)((at - (int)at) * 256);
    }
    for (int y = 0; y < out->h; y++) {
        double at = least(most(top + (y + 0.5) * step_y - 0.5, 0), h - 1.001);
        unsigned down = (unsigned)((at - (int)at) * 256);
        const uint8_t *one = from + (size_t)(int)at * (size_t)stride, *two = one + stride;
        uint8_t *to = out->bytes + (size_t)y * (size_t)out->w * 4;
        for (int x = 0; x < out->w; x++, to += 4) {
            const uint8_t *a = one + (size_t)columns[x] * 4, *b = two + (size_t)columns[x] * 4;
            unsigned f = across[x];
            for (int c = 0; c < 3; c++) {
                unsigned upper = a[c] * (256 - f) + a[c + 4] * f, lower = b[c] * (256 - f) + b[c + 4] * f;
                to[c] = (uint8_t)((upper * (256 - down) + lower * down) >> 16);
            }
            to[3] = 255;
        }
    }
    free(columns);
    free(across);
}

static void blur_line(const uint8_t *from, uint8_t *to, int count, int step, int reach) {
    unsigned wide = (unsigned)(reach * 2 + 1);
    for (int c = 0; c < 3; c++) {
        unsigned sum = 0;
        for (int i = -reach; i <= reach; i++) sum += from[(i < 0 ? 0 : i >= count ? count - 1 : i) * step + c];
        for (int i = 0; i < count; i++) {
            to[i * step + c] = (uint8_t)(sum / wide);
            int gone = i - reach < 0 ? 0 : i - reach, come = i + reach + 1 >= count ? count - 1 : i + reach + 1;
            sum += from[come * step + c];
            sum -= from[gone * step + c];
        }
    }
}

static void smooth_skin(IZImage *image, double amount) {
    size_t size = (size_t)image->w * (size_t)image->h * 4;
    int row = image->w * 4, reach = (int)(image->h * 0.006 * amount) + 1;
    uint8_t *once = malloc(size), *calm = malloc(size);
    for (int y = 0; y < image->h; y++) blur_line(image->bytes + (size_t)y * (size_t)row, once + (size_t)y * (size_t)row, image->w, 4, reach);
    for (int x = 0; x < image->w; x++) blur_line(once + x * 4, calm + x * 4, image->h, row, reach);
    int keep[256];
    for (int d = 0; d < 256; d++) keep[d] = (int)(256 * 0.85 * amount * exp(-(double)(d * d) / 450.0));
    for (size_t i = 0; i < size; i += 4) {
        uint8_t *p = image->bytes + i;
        const uint8_t *q = calm + i;
        int gap = abs(p[0] - q[0]);
        if (abs(p[1] - q[1]) > gap) gap = abs(p[1] - q[1]);
        if (abs(p[2] - q[2]) > gap) gap = abs(p[2] - q[2]);
        for (int c = 0; c < 3; c++) p[c] = (uint8_t)(p[c] + (q[c] - p[c]) * keep[gap] / 256);
    }
    free(once);
    free(calm);
}

static void tone_tables(const IZGrade *g, uint8_t tables[3][256]) {
    double light = pow(2, g->v[GRADE_BRIGHTNESS] * 1.3 / 2.2), contrast = 1 + g->v[GRADE_CONTRAST] * 0.4, warm = g->v[GRADE_WARMTH] * 0.16;
    double gains[3] = {light * (1 - warm), light * (1 + warm * 0.12), light * (1 + warm)};
    for (int c = 0; c < 3; c++) {
        for (int i = 0; i < 256; i++) tables[c][i] = clamped((least(i * gains[c], 255) - 127.5) * contrast + 127.5);
    }
}

static void tone(IZImage *image, const IZGrade *g) {
    uint8_t tables[3][256];
    tone_tables(g, tables);
    int color = (int)((1 + g->v[GRADE_COLOR]) * 256);
    double dark = g->v[GRADE_VIGNETTE], reach = hypot(image->w, image->h) * 0.5;
    for (int y = 0; y < image->h; y++) {
        uint8_t *p = image->bytes + (size_t)y * (size_t)image->w * 4;
        double dy = (y - image->h / 2.0) / reach;
        for (int x = 0; x < image->w; x++, p += 4) {
            int v[3] = {tables[0][p[0]], tables[1][p[1]], tables[2][p[2]]};
            int gray = (v[0] * 18 + v[1] * 183 + v[2] * 55) >> 8;
            int light = 256;
            if (dark > 0) {
                double dx = (x - image->w / 2.0) / reach, far = dx * dx + dy * dy;
                light = (int)(256 * (1 - dark * least(far * far * 1.4 + far * 0.25, 1)));
            }
            for (int c = 0; c < 3; c++) {
                int shown = (gray + ((v[c] - gray) * color >> 8)) * light >> 8;
                p[c] = (uint8_t)(shown < 0 ? 0 : shown > 255 ? 255 : shown);
            }
        }
    }
}

void iz_grade(const uint8_t *bgrx, int w, int h, int stride, const IZGrade *grade, int out_w, int out_h, IZImage *out) {
    if (w < 2 || h < 2 || out_w < 2 || out_h < 2) return;
    double aspect = (double)out_w / out_h;
    double seen = least(w, h * aspect) / most(grade->v[GRADE_ZOOM], 1);
    int by = (int)(seen / out_w);
    if (by > 8) by = 8;
    IZImage small = {0};
    if (by > 1 && w / by > 2 && h / by > 2) {
        shrink(bgrx, w, h, stride, by, &small);
        bgrx = small.bytes;
        w = small.w;
        h = small.h;
        stride = small.w * 4;
    }
    if (out->w != out_w || out->h != out_h || !out->bytes) {
        free(out->bytes);
        *out = (IZImage){.bytes = malloc((size_t)out_w * (size_t)out_h * 4), .w = out_w, .h = out_h};
    }
    frame_into(bgrx, w, h, stride, grade, aspect, out);
    if (grade->v[GRADE_SMOOTH] > 0) smooth_skin(out, grade->v[GRADE_SMOOTH]);
    tone(out, grade);
    free(small.bytes);
}
