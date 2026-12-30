#include "linux.h"
#include "portal.h"
#include <gst/app/gstappsink.h>
#include <gst/app/gstappsrc.h>
#include <gst/video/video.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static const int FRAMES = 30;

static struct {
    GstElement *line;
    guint timer;
    bool whole, mic, announced;
    char *file;
    int screen_fd;
    uint32_t screen_node;
    atomic_bool open;
    GstClockTime first, last;
} g = {.screen_fd = -1};

bool iz_has_element(const char *name) {
    GstElementFactory *factory = gst_element_factory_find(name);
    if (factory) gst_object_unref(factory);
    return factory != NULL;
}

static const char *video_encoder(void) {
    if (iz_has_element("x264enc")) return "x264enc tune=zerolatency speed-preset=veryfast pass=qual quantizer=20 key-int-max=60 bframes=0 ! video/x-h264,profile=high";
    if (iz_has_element("openh264enc")) return "openh264enc bitrate=12000000 gop-size=60";
    return NULL;
}

static const char *sound_encoder(void) {
    if (iz_has_element("fdkaacenc")) return "fdkaacenc bitrate=192000";
    if (iz_has_element("avenc_aac")) return "avenc_aac bitrate=192000";
    if (iz_has_element("voaacenc")) return "voaacenc bitrate=192000";
    return NULL;
}

static bool can_hear(const char *source) {
    GstElement *one = gst_parse_launch(source, NULL);
    if (!one) return false;
    bool ok = gst_element_set_state(one, GST_STATE_PAUSED) != GST_STATE_CHANGE_FAILURE;
    gst_element_set_state(one, GST_STATE_NULL);
    gst_object_unref(one);
    return ok;
}

static void announce(void *with) {
    (void)with;
    iz_reel_rolled();
}

static GstPadProbeReturn paint_frame(GstPad *pad, GstPadProbeInfo *probe, gpointer data) {
    (void)data;
    GstVideoInfo info;
    GstVideoFrame frame;
    GstCaps *caps = gst_pad_get_current_caps(pad);
    GstBuffer *buffer = gst_buffer_make_writable(GST_PAD_PROBE_INFO_BUFFER(probe));
    GST_PAD_PROBE_INFO_DATA(probe) = buffer;
    if (caps && !g.whole && gst_video_info_from_caps(&info, caps) && gst_video_frame_map(&frame, &info, buffer, GST_MAP_READWRITE)) {
        IZCanvas canvas = {.bytes = GST_VIDEO_FRAME_PLANE_DATA(&frame, 0), .w = info.width, .h = info.height, .stride = GST_VIDEO_FRAME_PLANE_STRIDE(&frame, 0), .scale = iz_scale()};
        iz_overlay_paint(&canvas);
        gst_video_frame_unmap(&frame);
    }
    if (caps) gst_caps_unref(caps);
    GstClockTime at = GST_BUFFER_PTS(buffer);
    if (GST_CLOCK_TIME_IS_VALID(at)) {
        if (!GST_CLOCK_TIME_IS_VALID(g.first)) g.first = at;
        g.last = at;
    }
    if (!g.announced) {
        g.announced = true;
        iz_on_stage(announce, NULL);
    }
    return GST_PAD_PROBE_OK;
}

static void end_line(void) {
    if (!g.line) return;
    gst_element_set_state(g.line, GST_STATE_NULL);
    gst_object_unref(g.line);
    g.line = NULL;
}

static double line_length(void) {
    if (!GST_CLOCK_TIME_IS_VALID(g.first)) return 0;
    return (double)(g.last - g.first) / GST_SECOND + 1.0 / FRAMES;
}

static gboolean hear_line(GstBus *bus, GstMessage *message, gpointer data) {
    (void)bus;
    (void)data;
    if (GST_MESSAGE_TYPE(message) == GST_MESSAGE_EOS) {
        end_line();
        iz_reel_piece_closed(line_length());
        return G_SOURCE_REMOVE;
    }
    if (GST_MESSAGE_TYPE(message) != GST_MESSAGE_ERROR) return G_SOURCE_CONTINUE;
    GError *error = NULL;
    gst_message_parse_error(message, &error, NULL);
    char *why = iz_format("Recording stopped: %s", error ? error->message : "unknown problem");
    g_clear_error(&error);
    iz_reel_fail(why);
    free(why);
    return G_SOURCE_REMOVE;
}

static char *picture_source(void) {
    if (g.whole && g.screen_fd >= 0) return iz_format("pipewiresrc fd=%d path=%u do-timestamp=true keepalive-time=100", dup(g.screen_fd), g.screen_node);
    if (!g.whole) return iz_format("ximagesrc xid=%lu use-damage=false show-pointer=true", (unsigned long)iz_board());
    GdkRectangle r = iz_screen_area(false);
    return iz_format("ximagesrc use-damage=false show-pointer=true startx=%d starty=%d endx=%d endy=%d", r.x, r.y, r.x + r.width - 1, r.y + r.height - 1);
}

static char *sound_part(void) {
    static const char *const hear = "pulsesrc device=@DEFAULT_MONITOR@", *const speak = "pulsesrc";
    const char *encoder = sound_encoder();
    bool sounds = encoder && can_hear(hear), voice = g.mic && encoder;
    if (!sounds && !voice) return strdup("");
    char *first = sounds ? iz_format("%s ! queue max-size-time=3000000000 ! audioconvert ! audioresample ! mix. ", hear) : strdup("");
    char *second = voice ? iz_format("%s ! queue max-size-time=3000000000 ! audioconvert ! audioresample ! mix. ", speak) : strdup("");
    char *all = iz_format("audiomixer name=mix ! audio/x-raw,rate=48000,channels=2 ! audioconvert ! %s ! aacparse ! queue max-size-time=3000000000 ! out. %s%s", encoder, first, second);
    free(first);
    free(second);
    return all;
}

static void record_size(int *w, int *h) {
    GdkRectangle r = g.whole ? iz_screen_area(false) : iz_board_area();
    double shrink = MIN(1, 3840.0 / MAX(r.width, r.height));
    *w = MAX(2, (int)(r.width * shrink / 2) * 2);
    *h = MAX(2, (int)(r.height * shrink / 2) * 2);
}

static void start_line(void) {
    int w, h;
    record_size(&w, &h);
    char *source = picture_source(), *sound = sound_part();
    char *words = iz_format("%s ! video/x-raw,framerate=(fraction)[0/1,%d/1] ! videoconvert ! video/x-raw,format=BGRx ! identity name=paint ! "
                            "queue max-size-buffers=8 max-size-bytes=0 leaky=downstream ! videorate ! video/x-raw,framerate=%d/1 ! videoconvertscale n-threads=4 ! "
                            "video/x-raw,format=I420,width=%d,height=%d,pixel-aspect-ratio=1/1 ! %s ! h264parse ! queue max-size-time=3000000000 ! mp4mux name=out faststart=true ! filesink name=file %s",
                            source, FRAMES, FRAMES, w, h, video_encoder(), sound);
    GError *error = NULL;
    g.line = gst_parse_launch(words, &error);
    free(words);
    free(source);
    free(sound);
    if (!g.line || error) {
        char *why = iz_format("The recorder couldn't start: %s", error ? error->message : "GStreamer is missing parts");
        g_clear_error(&error);
        iz_reel_fail(why);
        free(why);
        return;
    }
    GstElement *file = gst_bin_get_by_name(GST_BIN(g.line), "file"), *paint = gst_bin_get_by_name(GST_BIN(g.line), "paint");
    g_object_set(file, "location", g.file, NULL);
    GstPad *pad = gst_element_get_static_pad(paint, "src");
    g.first = g.last = GST_CLOCK_TIME_NONE;
    g.announced = false;
    gst_pad_add_probe(pad, GST_PAD_PROBE_TYPE_BUFFER, paint_frame, NULL, NULL);
    gst_object_unref(pad);
    gst_object_unref(paint);
    gst_object_unref(file);
    GstBus *bus = gst_element_get_bus(g.line);
    gst_bus_add_watch(bus, hear_line, NULL);
    gst_object_unref(bus);
    GstClock *clock = gst_system_clock_obtain();
    gst_pipeline_use_clock(GST_PIPELINE(g.line), clock);
    gst_object_unref(clock);
    gst_element_set_state(g.line, GST_STATE_PLAYING);
}

static void screen_ready(int fd, uint32_t node) {
    g.screen_fd = fd;
    g.screen_node = node;
    if (iz_reel_open()) start_line();
}

static void roll(const char *file) {
    free(g.file);
    g.file = strdup(file);
    if (!video_encoder() || !iz_has_element("mp4mux")) iz_reel_fail("Recording needs GStreamer's \"good\" and \"ugly\" plugins. Install them, then record again.");
    else if (g.mic && !can_hear("pulsesrc")) iz_reel_fail("The microphone couldn't be opened. Connect one, or record without sound.");
    else if (g.whole && iz_session_is_wayland() && g.screen_fd < 0) iz_portal_open(screen_ready, iz_reel_fail);
    else start_line();
}

static void hold_line(void) {
    if (g.line) gst_element_send_event(g.line, gst_event_new_eos());
}

static gboolean tick(gpointer data) {
    (void)data;
    iz_reel_tick();
    return G_SOURCE_CONTINUE;
}

static void set_timer(int milliseconds) {
    if (g.timer) g_source_remove(g.timer);
    g.timer = milliseconds ? g_timeout_add((guint)milliseconds, tick, NULL) : 0;
}

static void close_reel(void) {
    end_line();
    iz_portal_close();
    if (g.screen_fd >= 0) close(g.screen_fd);
    g.screen_fd = -1;
    if (g.whole) iz_overlay_whole_screen(false);
    atomic_store(&g.open, false);
}

typedef struct {
    size_t count;
    IZPiece *pieces;
    char *file, *problem;
} Join;

typedef struct {
    GstElement *line;
    GstAppSrc *video, *audio;
} Tape;

static void joined(void *with) {
    Join *job = with;
    iz_reel_joined(job->problem);
    for (size_t i = 0; i < job->count; i++) free(job->pieces[i].file);
    free(job->pieces);
    free(job->file);
    free(job->problem);
    free(job);
}

static void progressed(void *with) {
    iz_reel_progress(*(double *)with);
    free(with);
}

static bool pass_on(GstSample *sample, GstAppSrc *to, GstClockTime offset, GstClockTime limit) {
    GstSegment *segment = gst_sample_get_segment(sample);
    GstBuffer *buffer = gst_buffer_copy(gst_sample_get_buffer(sample));
    GstClockTime at = gst_segment_to_running_time(segment, GST_FORMAT_TIME, GST_BUFFER_PTS(buffer));
    bool inside = GST_CLOCK_TIME_IS_VALID(at) && at < limit;
    if (!inside) {
        gst_buffer_unref(buffer);
        return !GST_CLOCK_TIME_IS_VALID(at);
    }
    GST_BUFFER_PTS(buffer) = GST_BUFFER_DTS(buffer) = at + offset;
    if (GST_BUFFER_DURATION_IS_VALID(buffer) && at + GST_BUFFER_DURATION(buffer) > limit) GST_BUFFER_DURATION(buffer) = limit - at;
    gst_app_src_set_caps(to, gst_sample_get_caps(sample));
    return gst_app_src_push_buffer(to, buffer) == GST_FLOW_OK;
}

static bool pour(const IZPiece *piece, Tape *tape, GstClockTime offset, bool sound) {
    char *words = iz_format("filesrc name=file ! qtdemux name=in in.video_0 ! queue max-size-buffers=0 max-size-time=0 max-size-bytes=0 ! h264parse ! video/x-h264,stream-format=avc,alignment=au ! appsink name=v sync=false %s",
                            sound ? "in.audio_0 ! queue max-size-buffers=0 max-size-time=0 max-size-bytes=0 ! aacparse ! appsink name=a sync=false" : "");
    GstElement *line = gst_parse_launch(words, NULL);
    free(words);
    if (!line) return false;
    GstElement *file = gst_bin_get_by_name(GST_BIN(line), "file"), *v = gst_bin_get_by_name(GST_BIN(line), "v"), *a = sound ? gst_bin_get_by_name(GST_BIN(line), "a") : NULL;
    g_object_set(file, "location", piece->file, NULL);
    GstClockTime limit = (GstClockTime)(piece->keep * GST_SECOND);
    gst_element_set_state(line, GST_STATE_PLAYING);
    bool video_on = true, audio_on = sound, any = false;
    while (video_on || audio_on) {
        GstSample *one = video_on ? gst_app_sink_try_pull_sample(GST_APP_SINK(v), 5 * GST_SECOND) : NULL;
        if (one) any = true;
        video_on = one && pass_on(one, tape->video, offset, limit);
        if (one) gst_sample_unref(one);
        for (int i = 0; i < 2 && audio_on; i++) {
            GstSample *two = gst_app_sink_try_pull_sample(GST_APP_SINK(a), 5 * GST_SECOND);
            audio_on = two && pass_on(two, tape->audio, offset, limit);
            if (two) gst_sample_unref(two);
        }
    }
    gst_element_set_state(line, GST_STATE_NULL);
    gst_object_unref(file);
    gst_object_unref(v);
    if (a) gst_object_unref(a);
    gst_object_unref(line);
    return any;
}

static bool has_sound(const char *path) {
    char *words = iz_format("filesrc name=file ! qtdemux name=in in.audio_0 ! appsink name=a sync=false");
    GstElement *line = gst_parse_launch(words, NULL);
    free(words);
    GstElement *file = gst_bin_get_by_name(GST_BIN(line), "file"), *a = gst_bin_get_by_name(GST_BIN(line), "a");
    g_object_set(file, "location", path, NULL);
    gst_element_set_state(line, GST_STATE_PLAYING);
    GstSample *one = gst_app_sink_try_pull_sample(GST_APP_SINK(a), 2 * GST_SECOND);
    if (one) gst_sample_unref(one);
    gst_element_set_state(line, GST_STATE_NULL);
    gst_object_unref(file);
    gst_object_unref(a);
    gst_object_unref(line);
    return one != NULL;
}

static char *join_pieces(Join *job) {
    if (job->count == 1 && !job->pieces[0].cut && rename(job->pieces[0].file, job->file) == 0) return NULL;
    bool sound = has_sound(job->pieces[0].file);
    char *words = iz_format("mp4mux name=out faststart=true ! filesink name=file appsrc name=v format=time block=true max-bytes=60000000 ! h264parse ! queue ! out. %s",
                            sound ? "appsrc name=a format=time block=true max-bytes=60000000 ! aacparse ! queue ! out." : "");
    Tape tape = {.line = gst_parse_launch(words, NULL)};
    free(words);
    if (!tape.line) return strdup("The takes couldn't be joined.");
    GstElement *file = gst_bin_get_by_name(GST_BIN(tape.line), "file");
    tape.video = GST_APP_SRC(gst_bin_get_by_name(GST_BIN(tape.line), "v"));
    tape.audio = sound ? GST_APP_SRC(gst_bin_get_by_name(GST_BIN(tape.line), "a")) : NULL;
    g_object_set(file, "location", job->file, NULL);
    gst_element_set_state(tape.line, GST_STATE_PLAYING);
    GstClockTime offset = 0;
    bool ok = true;
    for (size_t i = 0; i < job->count && ok; i++) {
        ok = pour(&job->pieces[i], &tape, offset, sound);
        offset += (GstClockTime)(job->pieces[i].keep * GST_SECOND);
        double *part = malloc(sizeof(double));
        *part = (double)(i + 1) / (double)job->count;
        iz_on_stage(progressed, part);
    }
    gst_app_src_end_of_stream(tape.video);
    if (sound) gst_app_src_end_of_stream(tape.audio);
    GstBus *bus = gst_element_get_bus(tape.line);
    GstMessage *last = gst_bus_timed_pop_filtered(bus, 60 * GST_SECOND, GST_MESSAGE_EOS | GST_MESSAGE_ERROR);
    ok = ok && last && GST_MESSAGE_TYPE(last) == GST_MESSAGE_EOS;
    if (last) gst_message_unref(last);
    gst_element_set_state(tape.line, GST_STATE_NULL);
    gst_object_unref(bus);
    gst_object_unref(file);
    gst_object_unref(tape.video);
    if (sound) gst_object_unref(tape.audio);
    gst_object_unref(tape.line);
    return ok ? NULL : strdup("The takes couldn't be joined.");
}

static void join_in_background(void *with) {
    Join *job = with;
    job->problem = join_pieces(job);
    iz_on_stage(joined, job);
}

static void join(const IZPiece *pieces, size_t count, const char *file) {
    Join *job = calloc(1, sizeof(Join));
    job->count = count;
    job->file = strdup(file);
    job->pieces = malloc(count * sizeof(IZPiece));
    for (size_t i = 0; i < count; i++) job->pieces[i] = (IZPiece){strdup(pieces[i].file), pieces[i].keep, pieces[i].cut};
    iz_in_background(join_in_background, job);
}

static const IZReelPort PORT = {.show_bar = iz_bar_show, .dress_bar = iz_bar_dress, .hide_bar = iz_bar_hide, .timer = set_timer, .roll = roll, .hold = hold_line, .join = join, .close = close_reel};

static void start_now(IZAsk *with) {
    if (iz_reel_open()) return;
    g.whole = with->flag & 1;
    g.mic = with->flag & 2;
    if (g.whole) iz_overlay_whole_screen(true);
    iz_reel_begin(&PORT, with->one);
}

void iz_record_start(const uint8_t *path, size_t len, uint64_t whole, uint64_t mic) {
    atomic_store(&g.open, true);
    iz_ask(start_now, (IZAsk){.one = iz_text(path, len), .flag = (whole ? 1u : 0u) | (mic ? 2u : 0u)});
}

static void stop_now(IZAsk *with) {
    (void)with;
    iz_reel_finish();
}

static void pause_now(IZAsk *with) {
    (void)with;
    iz_reel_hold();
}

static void resume_now(IZAsk *with) {
    (void)with;
    iz_reel_resume();
}

static void retake_now(IZAsk *with) { iz_reel_retake(with->x); }

void iz_record_stop(void) { iz_ask(stop_now, (IZAsk){0}); }
void iz_record_pause(void) { iz_ask(pause_now, (IZAsk){0}); }
void iz_record_resume(void) { iz_ask(resume_now, (IZAsk){0}); }
void iz_record_cut(double at) { iz_ask(retake_now, (IZAsk){.x = at}); }
double iz_record_time(void) { return iz_reel_time(); }

void iz_record_settle(void) {
    iz_record_stop();
    for (int i = 0; i < 2400 && atomic_load(&g.open); i++) usleep(50000);
    iz_runs_close();
}

void iz_captions(const uint8_t *path, size_t len, uint64_t token) {
    (void)path;
    (void)len;
    iz_emit_at(IZ_WORDS, token, 0, 0, -1, "Captions from your voice are made on a Mac only.");
}
