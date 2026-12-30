#include "linux.h"
#include <gst/app/gstappsink.h>
#include <gst/video/video.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    uint64_t item;
    GstElement *play;
    GstSample *fresh;
    double from, to;
    bool ended, wanted, told;
} Film;

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static GHashTable *g_films;

static Film *film_of(uint64_t item) { return g_films ? g_hash_table_lookup(g_films, &item) : NULL; }

static void keep_sample(uint64_t item, GstSample *sample) {
    pthread_mutex_lock(&g_lock);
    Film *film = film_of(item);
    bool tell = film && !film->told;
    if (film) {
        if (film->fresh) gst_sample_unref(film->fresh);
        film->fresh = sample;
        film->told = true;
    }
    pthread_mutex_unlock(&g_lock);
    if (!film) gst_sample_unref(sample);
    if (tell) iz_emit_at(IZ_FRAME, item, 0, 0, 0, "");
}

static GstFlowReturn new_frame(GstAppSink *sink, gpointer data) {
    GstSample *sample = gst_app_sink_pull_sample(sink);
    if (sample) keep_sample(*(uint64_t *)data, sample);
    return GST_FLOW_OK;
}

static GstFlowReturn new_preroll(GstAppSink *sink, gpointer data) {
    GstSample *sample = gst_app_sink_pull_preroll(sink);
    if (sample) keep_sample(*(uint64_t *)data, sample);
    return GST_FLOW_OK;
}

static GstBusSyncReply hear_film(GstBus *bus, GstMessage *message, gpointer data) {
    (void)bus;
    if (GST_MESSAGE_TYPE(message) == GST_MESSAGE_EOS || GST_MESSAGE_TYPE(message) == GST_MESSAGE_ERROR) {
        uint64_t item = *(uint64_t *)data;
        pthread_mutex_lock(&g_lock);
        Film *film = film_of(item);
        if (film) film->ended = true;
        pthread_mutex_unlock(&g_lock);
        iz_emit_at(IZ_FRAME, item, 0, 0, 0, "");
    }
    gst_message_unref(message);
    return GST_BUS_DROP;
}

static uint64_t *name_of(uint64_t item) {
    uint64_t *name = malloc(sizeof(uint64_t));
    *name = item;
    return name;
}

void iz_video_open(uint64_t item, const uint8_t *path, size_t len) {
    if (film_of(item)) return;
    GstElement *sink = NULL, *play = iz_player_new(",width=[2,1920],height=[2,1920]", &sink);
    if (!play) return;
    char *place = iz_text(path, len), *uri = g_filename_to_uri(place, NULL, NULL);
    g_object_set(play, "uri", uri, NULL);
    g_free(uri);
    free(place);
    Film *film = calloc(1, sizeof(Film));
    *film = (Film){.item = item, .play = play};
    pthread_mutex_lock(&g_lock);
    if (!g_films) g_films = g_hash_table_new(g_int64_hash, g_int64_equal);
    g_hash_table_insert(g_films, &film->item, film);
    pthread_mutex_unlock(&g_lock);
    GstAppSinkCallbacks calls = {.new_sample = new_frame, .new_preroll = new_preroll};
    g_object_set(sink, "max-buffers", 2, "drop", TRUE, NULL);
    gst_app_sink_set_callbacks(GST_APP_SINK(sink), &calls, name_of(item), free);
    gst_object_unref(sink);
    GstBus *bus = gst_element_get_bus(play);
    gst_bus_set_sync_handler(bus, hear_film, name_of(item), free);
    gst_object_unref(bus);
    gst_element_set_state(play, GST_STATE_PAUSED);
}

static void go_to(Film *film, double at, bool exact) {
    pthread_mutex_lock(&g_lock);
    film->ended = false;
    pthread_mutex_unlock(&g_lock);
    gst_element_get_state(film->play, NULL, NULL, 3 * GST_SECOND);
    bool bounded = film->to > film->from && at < film->to;
    gst_element_seek(film->play, 1, GST_FORMAT_TIME, GST_SEEK_FLAG_FLUSH | (exact ? GST_SEEK_FLAG_ACCURATE : GST_SEEK_FLAG_KEY_UNIT | GST_SEEK_FLAG_SNAP_NEAREST), GST_SEEK_TYPE_SET,
                     (gint64)(MAX(at, 0) * GST_SECOND), GST_SEEK_TYPE_SET, bounded ? (gint64)(film->to * GST_SECOND) : (gint64)GST_CLOCK_TIME_NONE);
}

void iz_video_play(uint64_t item, uint64_t on) {
    Film *film = film_of(item);
    if (!film) return;
    if (on && film->ended) go_to(film, film->from, true);
    film->wanted = on != 0;
    gst_element_set_state(film->play, on ? GST_STATE_PLAYING : GST_STATE_PAUSED);
}

static double position_of(Film *film) {
    gint64 at = 0;
    return gst_element_query_position(film->play, GST_FORMAT_TIME, &at) ? (double)at / GST_SECOND : 0;
}

void iz_video_range(uint64_t item, double from, double to, uint64_t rewind) {
    Film *film = film_of(item);
    if (!film) return;
    bool same = film->from == from && film->to == to;
    film->from = from;
    film->to = to;
    if (rewind ? from > 0 || to > from || position_of(film) > 0 : !same) go_to(film, rewind ? from : position_of(film), true);
}

void iz_video_seek(uint64_t item, double seconds) {
    Film *film = film_of(item);
    if (film) go_to(film, seconds, true);
}

void iz_video_mute(uint64_t item, uint64_t on) {
    Film *film = film_of(item);
    if (film) g_object_set(film->play, "mute", on != 0, NULL);
}

uint64_t iz_video_clock(uint64_t item, double *at, double *length) {
    Film *film = film_of(item);
    if (!film) return 0;
    gint64 all = 0;
    *length = gst_element_query_duration(film->play, GST_FORMAT_TIME, &all) ? (double)all / GST_SECOND : 0;
    *at = position_of(film);
    pthread_mutex_lock(&g_lock);
    bool running = film->wanted && !film->ended;
    pthread_mutex_unlock(&g_lock);
    return running ? 2 : 1;
}

uint64_t iz_video_frame(uint64_t item) {
    pthread_mutex_lock(&g_lock);
    Film *film = film_of(item);
    uint64_t ready = film && film->fresh ? 1 : 0;
    pthread_mutex_unlock(&g_lock);
    return ready;
}

uint64_t iz_frame_size(uint64_t item, double *w, double *h) {
    GstVideoInfo info;
    pthread_mutex_lock(&g_lock);
    Film *film = film_of(item);
    bool known = film && film->fresh && gst_video_info_from_caps(&info, gst_sample_get_caps(film->fresh));
    pthread_mutex_unlock(&g_lock);
    if (!known) return 0;
    *w = info.width;
    *h = info.height;
    return 1;
}

uint64_t iz_frame_take(uint64_t item, uint8_t *rgba, size_t cap) {
    pthread_mutex_lock(&g_lock);
    Film *film = film_of(item);
    GstSample *sample = film ? film->fresh : NULL;
    if (film) {
        film->fresh = NULL;
        film->told = false;
    }
    pthread_mutex_unlock(&g_lock);
    if (!sample) return 0;
    GstVideoInfo info;
    GstVideoFrame frame;
    uint64_t size = 0;
    if (gst_video_info_from_caps(&info, gst_sample_get_caps(sample)) && (size_t)info.width * (size_t)info.height * 4 <= cap && gst_video_frame_map(&frame, &info, gst_sample_get_buffer(sample), GST_MAP_READ)) {
        size_t row = (size_t)info.width * 4;
        for (int y = 0; y < info.height; y++) memcpy(rgba + (size_t)y * row, (uint8_t *)GST_VIDEO_FRAME_PLANE_DATA(&frame, 0) + (size_t)y * (size_t)GST_VIDEO_FRAME_PLANE_STRIDE(&frame, 0), row);
        size = row * (size_t)info.height;
        gst_video_frame_unmap(&frame);
    }
    gst_sample_unref(sample);
    return size;
}

static void end_film(void *with) {
    gst_element_set_state(with, GST_STATE_NULL);
    gst_object_unref(with);
}

void iz_video_close(uint64_t item) {
    pthread_mutex_lock(&g_lock);
    Film *film = film_of(item);
    if (film) g_hash_table_remove(g_films, &item);
    pthread_mutex_unlock(&g_lock);
    if (!film) return;
    if (film->fresh) gst_sample_unref(film->fresh);
    iz_in_background(end_film, film->play);
    free(film);
}

static GstElement *g_camera;

static GstFlowReturn camera_frame(GstAppSink *sink, gpointer data) {
    (void)data;
    GstSample *sample = gst_app_sink_pull_sample(sink);
    GstVideoInfo info;
    GstVideoFrame frame;
    if (!sample) return GST_FLOW_OK;
    if (gst_video_info_from_caps(&info, gst_sample_get_caps(sample)) && gst_video_frame_map(&frame, &info, gst_sample_get_buffer(sample), GST_MAP_READ)) {
        iz_camera_frame(GST_VIDEO_FRAME_PLANE_DATA(&frame, 0), info.width, info.height, GST_VIDEO_FRAME_PLANE_STRIDE(&frame, 0));
        gst_video_frame_unmap(&frame);
    }
    gst_sample_unref(sample);
    return GST_FLOW_OK;
}

static void close_camera(void) {
    if (!g_camera) return;
    GstElement *old = g_camera;
    g_camera = NULL;
    iz_in_background(end_film, old);
    iz_camera_forget_frame();
}

static gboolean hear_camera(GstBus *bus, GstMessage *message, gpointer data) {
    (void)bus;
    (void)data;
    if (GST_MESSAGE_TYPE(message) != GST_MESSAGE_ERROR || !g_camera) return G_SOURCE_CONTINUE;
    close_camera();
    iz_emit_at(IZ_CAMERA_REFUSED, 0, 0, 0, 0, "The camera couldn't be opened. Check that it's connected and that no other app is using it, then turn it on again.");
    return G_SOURCE_REMOVE;
}

static void open_camera(IZAsk *with) {
    if (with->flag == CAMERA_OFF) {
        close_camera();
        return;
    }
    if (g_camera) return;
    const char *chosen = g_getenv("INFINITZOOM_CAMERA");
    char *line = iz_format("%s ! decodebin ! videoconvertscale ! videorate drop-only=true ! video/x-raw,format=BGRx,framerate=(fraction)[1/1,30/1] ! appsink name=out max-buffers=1 drop=true sync=false", chosen ? chosen : "autovideosrc");
    g_camera = gst_parse_launch(line, NULL);
    free(line);
    if (!g_camera) {
        iz_emit_at(IZ_CAMERA_REFUSED, 0, 0, 0, 0, "The camera needs GStreamer's \"good\" plugins. Install them, then turn the camera on again.");
        return;
    }
    GstElement *out = gst_bin_get_by_name(GST_BIN(g_camera), "out");
    GstAppSinkCallbacks calls = {.new_sample = camera_frame};
    gst_app_sink_set_callbacks(GST_APP_SINK(out), &calls, NULL, NULL);
    gst_object_unref(out);
    GstBus *bus = gst_element_get_bus(g_camera);
    gst_bus_add_watch(bus, hear_camera, NULL);
    gst_object_unref(bus);
    gst_element_set_state(g_camera, GST_STATE_PLAYING);
}

void iz_camera_wanted(uint64_t layout) { iz_ask(open_camera, (IZAsk){.flag = layout}); }
