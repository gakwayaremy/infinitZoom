#include "linux.h"
#include <fontconfig/fontconfig.h>
#include <gst/app/gstappsink.h>
#include <gst/video/video.h>
#include <math.h>
#include <pango/pangocairo.h>
#include <pango/pangofc-fontmap.h>
#include <stdlib.h>
#include <string.h>

static PangoFontDescription *g_head, *g_body;

static PangoFontDescription *face_at(const char *path) {
    FcConfigAppFontAddFile(FcConfigGetCurrent(), (const FcChar8 *)path);
    int count = 0;
    FcPattern *pattern = FcFreeTypeQuery((const FcChar8 *)path, 0, NULL, &count);
    if (!pattern) return pango_font_description_from_string("Sans");
    PangoFontDescription *face = pango_fc_font_description_from_pattern(pattern, FALSE);
    FcPatternDestroy(pattern);
    return face;
}

void iz_fonts(const uint8_t *head, size_t head_len, const uint8_t *body, size_t body_len) {
    if (g_head) return;
    char *one = iz_text(head, head_len), *two = iz_text(body, body_len);
    FcInit();
    g_head = face_at(one);
    g_body = face_at(two);
    char *folder = iz_folder_of(two), *strong = iz_format("%s/Figtree-SemiBold.ttf", folder);
    FcConfigAppFontAddFile(FcConfigGetCurrent(), (const FcChar8 *)strong);
    free(strong);
    free(folder);
    free(one);
    free(two);
}

static PangoLayout *layout_for(PangoContext *context, bool head) {
    PangoLayout *layout = pango_layout_new(context);
    PangoFontDescription *face = pango_font_description_copy(head ? g_head : g_body);
    pango_font_description_set_absolute_size(face, (head ? IZ_HEAD_SIZE : IZ_BODY_SIZE) * PANGO_SCALE);
    pango_layout_set_font_description(layout, face);
    pango_font_description_free(face);
    return layout;
}

uint64_t iz_wrap(const uint8_t *text, size_t len, uint64_t head, double width, uint32_t *ends, size_t cap) {
    if (!len || !cap || !g_head) return 0;
    PangoFontMap *fonts = pango_cairo_font_map_new();
    PangoContext *context = pango_font_map_create_context(fonts);
    pango_context_set_round_glyph_positions(context, FALSE);
    PangoLayout *layout = layout_for(context, head != 0);
    pango_layout_set_width(layout, (int)(width * PANGO_SCALE));
    pango_layout_set_wrap(layout, PANGO_WRAP_WORD_CHAR);
    pango_layout_set_text(layout, (const char *)text, (int)len);
    uint64_t count = 0;
    for (GSList *line = pango_layout_get_lines_readonly(layout); line && count < cap; line = line->next) {
        PangoLayoutLine *next = line->next ? line->next->data : NULL;
        ends[count++] = next ? (uint32_t)pango_layout_line_get_start_index(next) : (uint32_t)len;
    }
    g_object_unref(layout);
    g_object_unref(context);
    g_object_unref(fonts);
    return count;
}

uint8_t *iz_rgba_from_surface(cairo_surface_t *surface, int *w, int *h) {
    cairo_surface_t *plain = cairo_surface_map_to_image(surface, NULL);
    *w = cairo_image_surface_get_width(plain);
    *h = cairo_image_surface_get_height(plain);
    uint8_t *out = *w > 0 && *h > 0 ? malloc((size_t)*w * (size_t)*h * 4) : NULL;
    bool solid = cairo_image_surface_get_format(plain) == CAIRO_FORMAT_RGB24;
    for (int y = 0; out && y < *h; y++) {
        const uint8_t *from = cairo_image_surface_get_data(plain) + (size_t)y * (size_t)cairo_image_surface_get_stride(plain);
        uint8_t *to = out + (size_t)y * (size_t)*w * 4;
        for (int x = 0; x < *w; x++, from += 4, to += 4) {
            int a = solid ? 255 : from[3];
            to[0] = a ? (uint8_t)MIN(255, from[2] * 255 / a) : 0;
            to[1] = a ? (uint8_t)MIN(255, from[1] * 255 / a) : 0;
            to[2] = a ? (uint8_t)MIN(255, from[0] * 255 / a) : 0;
            to[3] = (uint8_t)a;
        }
    }
    cairo_surface_unmap_image(surface, plain);
    return out;
}

static void draw_words(cairo_t *c, PangoContext *context, const char *words, bool head, double left, double top) {
    PangoLayout *layout = layout_for(context, head);
    pango_layout_set_text(layout, words, -1);
    PangoRectangle box;
    pango_layout_get_extents(layout, NULL, &box);
    cairo_move_to(c, left, top + ((head ? IZ_HEAD_LINE : IZ_BODY_LINE) - (double)box.height / PANGO_SCALE) / 2);
    pango_cairo_show_layout(c, layout);
    g_object_unref(layout);
}

typedef struct {
    char *text;
    uint64_t ink, token;
    double width, scale;
} Words;

static void paint_now(void *with) {
    Words *job = with;
    char **rows = g_strsplit(job->text, "\n", -1);
    double tall = 0, top = 0;
    for (char **row = rows; *row; row++) tall += **row == 'h' ? IZ_HEAD_LINE : IZ_BODY_LINE;
    cairo_surface_t *surface = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, (int)ceil(job->width * job->scale), (int)ceil(tall * job->scale));
    cairo_t *c = cairo_create(surface);
    cairo_scale(c, job->scale, job->scale);
    cairo_set_source_rgb(c, (double)(job->ink >> 16 & 255) / 255, (double)(job->ink >> 8 & 255) / 255, (double)(job->ink & 255) / 255);
    PangoFontMap *fonts = pango_cairo_font_map_new();
    PangoContext *context = pango_font_map_create_context(fonts);
    pango_context_set_round_glyph_positions(context, FALSE);
    pango_cairo_update_context(c, context);
    for (char **row = rows; *row; row++) {
        char style = **row ? **row : 'b';
        bool head = style == 'h';
        if (style == 'd') draw_words(c, context, "\u2022", false, 0, top);
        if (**row) draw_words(c, context, *row + 1, head, style == 'd' || style == 'i' ? IZ_BULLET_WIDTH : 0, top);
        top += head ? IZ_HEAD_LINE : IZ_BODY_LINE;
    }
    int w = 0, h = 0;
    uint8_t *pixels = cairo_status(c) == CAIRO_STATUS_SUCCESS ? iz_rgba_from_surface(surface, &w, &h) : NULL;
    if (pixels) iz_publish_pixels(job->token, pixels, (size_t)w, (size_t)h);
    else iz_fail_pixels(job->token);
    g_object_unref(context);
    g_object_unref(fonts);
    cairo_destroy(c);
    cairo_surface_destroy(surface);
    g_strfreev(rows);
    free(job->text);
    free(job);
}

void iz_paint_words(const uint8_t *text, size_t len, uint64_t ink, double width, double scale, uint64_t token) {
    Words *job = malloc(sizeof(Words));
    *job = (Words){iz_text(text, len), ink, token, width, scale};
    iz_in_background(paint_now, job);
}

static uint8_t *rgba_from_pixbuf(GdkPixbuf *picture, size_t *w, size_t *h) {
    *w = (size_t)gdk_pixbuf_get_width(picture);
    *h = (size_t)gdk_pixbuf_get_height(picture);
    int parts = gdk_pixbuf_get_n_channels(picture), row = gdk_pixbuf_get_rowstride(picture);
    const uint8_t *from = gdk_pixbuf_read_pixels(picture);
    uint8_t *out = malloc(*w * *h * 4), *to = out;
    for (size_t y = 0; y < *h; y++) {
        const uint8_t *p = from + y * (size_t)row;
        for (size_t x = 0; x < *w; x++, p += parts, to += 4) {
            memcpy(to, p, 3);
            to[3] = parts == 4 ? p[3] : 255;
        }
    }
    return out;
}

GstElement *iz_player_new(const char *limits, GstElement **sink) {
    char *shape = iz_format("videoflip video-direction=auto ! videoconvertscale add-borders=false ! appsink name=out caps=video/x-raw,format=RGBA,pixel-aspect-ratio=1/1%s", limits);
    GstElement *play = gst_element_factory_make("playbin", NULL), *bin = gst_parse_bin_from_description(shape, TRUE, NULL);
    free(shape);
    if (!play || !bin) {
        if (play) gst_object_unref(play);
        if (bin) gst_object_unref(bin);
        return NULL;
    }
    *sink = gst_bin_get_by_name(GST_BIN(bin), "out");
    g_object_set(play, "video-sink", bin, NULL);
    return play;
}

static GstSample *first_frame(const char *path) {
    GstElement *sink = NULL, *play = iz_player_new("", &sink);
    if (!play) return NULL;
    char *uri = g_filename_to_uri(path, NULL, NULL);
    g_object_set(play, "uri", uri, "audio-sink", gst_element_factory_make("fakesink", NULL), NULL);
    g_free(uri);
    GstSample *sample = NULL;
    if (gst_element_set_state(play, GST_STATE_PAUSED) != GST_STATE_CHANGE_FAILURE) {
        GstBus *bus = gst_element_get_bus(play);
        bool broken = false;
        for (int i = 0; i < 100 && !sample && !broken; i++) {
            sample = gst_app_sink_try_pull_preroll(GST_APP_SINK(sink), GST_SECOND / 10);
            GstMessage *trouble = gst_bus_pop_filtered(bus, GST_MESSAGE_ERROR);
            broken = trouble != NULL;
            if (trouble) gst_message_unref(trouble);
        }
        gst_object_unref(bus);
    }
    gst_element_set_state(play, GST_STATE_NULL);
    gst_object_unref(sink);
    gst_object_unref(play);
    return sample;
}

static GdkPixbuf *still_of(const char *path) {
    GstSample *sample = first_frame(path);
    GstVideoInfo info;
    GstVideoFrame frame;
    if (!sample) return NULL;
    GdkPixbuf *still = NULL;
    if (gst_video_info_from_caps(&info, gst_sample_get_caps(sample)) && gst_video_frame_map(&frame, &info, gst_sample_get_buffer(sample), GST_MAP_READ)) {
        GdkPixbuf *view = gdk_pixbuf_new_from_data(GST_VIDEO_FRAME_PLANE_DATA(&frame, 0), GDK_COLORSPACE_RGB, TRUE, 8, info.width, info.height, GST_VIDEO_FRAME_PLANE_STRIDE(&frame, 0), NULL, NULL);
        still = gdk_pixbuf_copy(view);
        g_object_unref(view);
        gst_video_frame_unmap(&frame);
    }
    gst_sample_unref(sample);
    return still;
}

static GdkPixbuf *upright(GdkPixbuf *picture) {
    GdkPixbuf *turned = gdk_pixbuf_apply_embedded_orientation(picture);
    g_object_unref(picture);
    return turned;
}

uint64_t iz_media_size(const uint8_t *path, size_t len, uint64_t video, double *w, double *h) {
    char *place = iz_text(path, len);
    GdkPixbuf *picture = NULL;
    if (video) {
        picture = still_of(place);
    } else {
        GdkPixbuf *read = gdk_pixbuf_new_from_file(place, NULL);
        picture = read ? upright(read) : NULL;
    }
    free(place);
    if (!picture) return 0;
    *w = gdk_pixbuf_get_width(picture);
    *h = gdk_pixbuf_get_height(picture);
    g_object_unref(picture);
    return *w > 0 && *h > 0;
}

static GdkPixbuf *fitted(GdkPixbuf *picture, size_t side) {
    double w = gdk_pixbuf_get_width(picture), h = gdk_pixbuf_get_height(picture), shrink = (double)side / MAX(w, h);
    if (shrink >= 1) return picture;
    GdkPixbuf *small = gdk_pixbuf_scale_simple(picture, (int)MAX(1, round(w * shrink)), (int)MAX(1, round(h * shrink)), GDK_INTERP_BILINEAR);
    g_object_unref(picture);
    return small;
}

static bool is_drawing(const char *path) {
    const char *dot = strrchr(path, '.');
    return dot && g_ascii_strcasecmp(dot, ".svg") == 0;
}

typedef struct {
    char *path;
    uint64_t video, side, token;
} Decode;

static void decode_now(void *with) {
    Decode *job = with;
    GdkPixbuf *picture;
    if (job->video) picture = still_of(job->path);
    else if (is_drawing(job->path)) picture = gdk_pixbuf_new_from_file_at_scale(job->path, (int)job->side, (int)job->side, TRUE, NULL);
    else picture = gdk_pixbuf_new_from_file(job->path, NULL);
    if (picture) {
        picture = fitted(upright(picture), job->side);
        size_t w, h;
        uint8_t *pixels = rgba_from_pixbuf(picture, &w, &h);
        g_object_unref(picture);
        iz_publish_pixels(job->token, pixels, w, h);
    } else {
        iz_fail_pixels(job->token);
    }
    free(job->path);
    free(job);
}

void iz_decode(const uint8_t *path, size_t len, uint64_t video, uint64_t side, uint64_t token) {
    Decode *job = malloc(sizeof(Decode));
    *job = (Decode){iz_text(path, len), video, side, token};
    iz_in_background(decode_now, job);
}
