#include "rtmp.h"
#include <pthread.h>
#include <stdlib.h>
#include <string.h>

enum { CHUNK = 4096, STREAMS = 64, LARGEST = 1 << 20 };
enum { SET_CHUNK = 1, ACK = 3, USER = 4, WINDOW = 5, AUDIO = 8, VIDEO = 9, DATA = 18, COMMAND = 20 };

typedef struct {
    uint32_t length, stream, got, stamp;
    uint8_t type;
    bool extended;
    uint8_t *body;
} Incoming;

struct IZRtmp {
    IZWire wire;
    pthread_mutex_t writing;
    uint32_t take, window, received, acked, stream;
    Incoming in[STREAMS];
};

typedef struct {
    uint8_t bytes[2048];
    size_t n;
} Amf;

static void put(Amf *a, const void *p, size_t n) {
    if (a->n + n > sizeof a->bytes) return;
    memcpy(a->bytes + a->n, p, n);
    a->n += n;
}

static void put_byte(Amf *a, uint8_t b) { put(a, &b, 1); }

static void put_name(Amf *a, const char *s) {
    size_t n = strlen(s);
    put_byte(a, (uint8_t)(n >> 8));
    put_byte(a, (uint8_t)n);
    put(a, s, n);
}

static void put_string(Amf *a, const char *s) {
    put_byte(a, 2);
    put_name(a, s);
}

static void put_number(Amf *a, double d) {
    uint64_t bits;
    memcpy(&bits, &d, 8);
    put_byte(a, 0);
    for (int i = 7; i >= 0; i--) put_byte(a, (uint8_t)(bits >> (i * 8)));
}

static void put_null(Amf *a) { put_byte(a, 5); }

static void put_end(Amf *a) {
    put_name(a, "");
    put_byte(a, 9);
}

static void big(uint8_t *to, uint32_t v, int bytes) {
    for (int i = 0; i < bytes; i++) to[i] = (uint8_t)(v >> ((bytes - 1 - i) * 8));
}

static uint32_t number(const uint8_t *from, int bytes) {
    uint32_t v = 0;
    for (int i = 0; i < bytes; i++) v = v << 8 | from[i];
    return v;
}

static bool message(IZRtmp *r, uint8_t channel, uint8_t type, uint32_t stream, uint32_t stamp, const uint8_t *head, size_t head_n, const uint8_t *body, size_t body_n) {
    size_t total = head_n + body_n, packed = total + 18 + (total / CHUNK) * 5;
    uint8_t *out = malloc(packed);
    if (!out) return false;
    bool extended = stamp >= 0xFFFFFF;
    size_t n = 0;
    out[n++] = channel;
    big(out + n, extended ? 0xFFFFFF : stamp, 3), n += 3;
    big(out + n, (uint32_t)total, 3), n += 3;
    out[n++] = type;
    for (int i = 0; i < 4; i++) out[n++] = (uint8_t)(stream >> (i * 8));
    if (extended) big(out + n, stamp, 4), n += 4;
    for (size_t at = 0; at < total;) {
        if (at) {
            out[n++] = 0xC0 | channel;
            if (extended) big(out + n, stamp, 4), n += 4;
        }
        size_t part = total - at < CHUNK ? total - at : CHUNK;
        for (size_t done = 0; done < part;) {
            const uint8_t *from = at < head_n ? head + at : body + (at - head_n);
            size_t left = at < head_n ? head_n - at : total - at, take = part - done < left ? part - done : left;
            memcpy(out + n, from, take);
            n += take, at += take, done += take;
        }
    }
    pthread_mutex_lock(&r->writing);
    bool ok = r->wire.send(r->wire.with, out, n);
    pthread_mutex_unlock(&r->writing);
    free(out);
    return ok;
}

static bool command(IZRtmp *r, uint32_t stream, const Amf *a) { return message(r, 3, COMMAND, stream, 0, NULL, 0, a->bytes, a->n); }

static bool take(IZRtmp *r, uint8_t *to, size_t n) {
    if (!r->wire.receive(r->wire.with, to, n)) return false;
    r->received += (uint32_t)n;
    return true;
}

// Reads chunks until one whole message is in. The protocol's own messages are handled here.
static Incoming *next_message(IZRtmp *r) {
    for (;;) {
        uint8_t first, more[11];
        if (!take(r, &first, 1)) return NULL;
        int format = first >> 6;
        uint32_t channel = first & 63;
        if (channel < 2) {
            if (!take(r, more, channel + 1)) return NULL;
            channel = 64 + more[0] + (channel ? more[1] * 256u : 0);
        }
        Incoming *in = &r->in[channel % STREAMS];
        static const int sizes[] = {11, 7, 3, 0};
        if (sizes[format] && !take(r, more, sizes[format])) return NULL;
        if (format < 3) in->stamp = number(more, 3), in->extended = in->stamp == 0xFFFFFF;
        if (format < 2) in->length = number(more + 3, 3), in->type = more[6];
        if (format == 0) in->stream = more[7] | more[8] << 8 | more[9] << 16 | (uint32_t)more[10] << 24;
        if (in->extended && !take(r, more, 4)) return NULL;
        if (in->length > LARGEST) return NULL;
        if (!in->got) {
            uint8_t *body = realloc(in->body, in->length + 1);
            if (!body) return NULL;
            in->body = body;
        }
        uint32_t left = in->length - in->got, part = left < r->take ? left : r->take;
        if (part && !take(r, in->body + in->got, part)) return NULL;
        in->got += part;
        if (r->window && r->received - r->acked >= r->window) {
            uint8_t seen[4];
            big(seen, r->received, 4);
            r->acked = r->received;
            if (!message(r, 2, ACK, 0, 0, NULL, 0, seen, 4)) return NULL;
        }
        if (in->got < in->length) continue;
        in->got = 0;
        if (in->type == SET_CHUNK && in->length >= 4) {
            uint32_t size = number(in->body, 4) & 0x7FFFFFFF;
            if (!size) return NULL;
            r->take = size;
        } else if (in->type == WINDOW && in->length >= 4) {
            r->window = number(in->body, 4) / 2;
        } else if (in->type == USER && in->length >= 6 && number(in->body, 2) == 6) {
            uint8_t pong[6] = {0, 7};
            memcpy(pong + 2, in->body + 2, 4);
            if (!message(r, 2, USER, 0, 0, NULL, 0, pong, 6)) return NULL;
        } else {
            return in;
        }
    }
}

static bool holds(const Incoming *in, const char *text) {
    size_t n = strlen(text);
    for (size_t i = 0; i + n <= in->length; i++)
        if (!memcmp(in->body + i, text, n)) return true;
    return false;
}

// The answer to command number `id`: its last number is what createStream hands back.
static Incoming *result(IZRtmp *r, double id) {
    Amf want = {0};
    put_string(&want, "_result");
    put_number(&want, id);
    for (int i = 0; i < 64; i++) {
        Incoming *in = next_message(r);
        if (!in) return NULL;
        if (in->type != COMMAND) continue;
        if (in->length >= want.n && !memcmp(in->body, want.bytes, want.n)) return in;
        if (holds(in, "_error") && id == 1) return NULL;
    }
    return NULL;
}

bool iz_rtmp_address(const char *url, IZAddress *out) {
    memset(out, 0, sizeof *out);
    if (strlen(url) >= sizeof out->url) return false;
    const char *rest;
    if (!strncmp(url, "rtmps://", 8)) rest = url + 8, out->tls = true, out->port = 443;
    else if (!strncmp(url, "rtmp://", 7)) rest = url + 7, out->port = 1935;
    else return false;
    const char *slash = strchr(rest, '/'), *last = strrchr(rest, '/');
    if (!slash || slash == last || !last[1]) return false;
    const char *colon = memchr(rest, ':', (size_t)(slash - rest));
    size_t host = (size_t)((colon ? colon : slash) - rest), app = (size_t)(last - slash - 1);
    if (!host || host >= sizeof out->host || !app || app >= sizeof out->app || strlen(last + 1) >= sizeof out->key) return false;
    if (colon) out->port = atoi(colon + 1);
    if (out->port <= 0 || out->port > 65535) return false;
    memcpy(out->host, rest, host);
    memcpy(out->app, slash + 1, app);
    strcpy(out->key, last + 1);
    memcpy(out->url, url, (size_t)(last - url));
    return true;
}

IZRtmp *iz_rtmp_new(IZWire wire) {
    IZRtmp *r = calloc(1, sizeof *r);
    r->wire = wire;
    r->take = 128;
    pthread_mutex_init(&r->writing, NULL);
    return r;
}

void iz_rtmp_free(IZRtmp *r) {
    if (!r) return;
    for (int i = 0; i < STREAMS; i++) free(r->in[i].body);
    pthread_mutex_destroy(&r->writing);
    free(r);
}

const char *iz_rtmp_publish(IZRtmp *r, const IZAddress *to) {
    static const char *const lost = "The connection to the site dropped. Check your network and the server address.";
    static const char *const refused = "The site refused the stream. Check your stream key, and that the site is ready for you to go live.";
    uint8_t hello[1537] = {3}, theirs[3073];
    for (int i = 9; i < 1537; i++) hello[i] = (uint8_t)(i * 31 + 7);
    if (!r->wire.send(r->wire.with, hello, sizeof hello) || !take(r, theirs, 1537) || theirs[0] != 3) return lost;
    if (!r->wire.send(r->wire.with, theirs + 1, 1536) || !take(r, theirs + 1537, 1536)) return lost;
    uint8_t size[4];
    big(size, CHUNK, 4);
    if (!message(r, 2, SET_CHUNK, 0, 0, NULL, 0, size, 4)) return lost;

    Amf a = {0};
    put_string(&a, "connect");
    put_number(&a, 1);
    put_byte(&a, 3);
    put_name(&a, "app"), put_string(&a, to->app);
    put_name(&a, "type"), put_string(&a, "nonprivate");
    put_name(&a, "flashVer"), put_string(&a, "FMLE/3.0 (compatible; infinitZoom)");
    put_name(&a, "tcUrl"), put_string(&a, to->url);
    put_end(&a);
    if (!command(r, 0, &a) || !result(r, 1)) return refused;

    static const char *const early[] = {"releaseStream", "FCPublish", "createStream"};
    for (int i = 0; i < 3; i++) {
        a.n = 0;
        put_string(&a, early[i]);
        put_number(&a, 2 + i);
        put_null(&a);
        if (i < 2) put_string(&a, to->key);
        if (!command(r, 0, &a)) return lost;
    }
    Incoming *made = result(r, 4);
    if (!made || made->length < 9 || made->body[made->length - 9] != 0) return refused;
    uint64_t bits = 0;
    for (int i = 0; i < 8; i++) bits = bits << 8 | made->body[made->length - 8 + i];
    double stream;
    memcpy(&stream, &bits, 8);
    r->stream = (uint32_t)stream;

    a.n = 0;
    put_string(&a, "publish");
    put_number(&a, 5);
    put_null(&a);
    put_string(&a, to->key);
    put_string(&a, "live");
    if (!command(r, r->stream, &a)) return lost;
    for (int i = 0; i < 64; i++) {
        Incoming *in = next_message(r);
        if (!in) return refused;
        if (in->type != COMMAND) continue;
        if (holds(in, "NetStream.Publish.Start")) return NULL;
        if (holds(in, "error")) return refused;
    }
    return refused;
}

void iz_rtmp_listen(IZRtmp *r) {
    while (next_message(r)) {}
}

bool iz_rtmp_about(IZRtmp *r, int width, int height, int fps, int video_kbps, int audio_kbps) {
    Amf a = {0};
    put_string(&a, "@setDataFrame");
    put_string(&a, "onMetaData");
    put_byte(&a, 3);
    const char *names[] = {"width", "height", "framerate", "videodatarate", "audiodatarate", "videocodecid", "audiocodecid", "audiosamplerate"};
    double values[] = {width, height, fps, video_kbps, audio_kbps, 7, 10, 48000};
    for (int i = 0; i < 8; i++) put_name(&a, names[i]), put_number(&a, values[i]);
    put_end(&a);
    return message(r, 3, DATA, r->stream, 0, NULL, 0, a.bytes, a.n);
}

bool iz_rtmp_video_setup(IZRtmp *r, const uint8_t *sps, size_t sps_len, const uint8_t *pps, size_t pps_len) {
    if (sps_len < 4 || sps_len > 512 || pps_len > 512) return false;
    uint8_t head[5] = {0x17}, body[1040];
    size_t n = 0;
    body[n++] = 1, body[n++] = sps[1], body[n++] = sps[2], body[n++] = sps[3], body[n++] = 0xFF, body[n++] = 0xE1;
    big(body + n, (uint32_t)sps_len, 2), n += 2;
    memcpy(body + n, sps, sps_len), n += sps_len;
    body[n++] = 1;
    big(body + n, (uint32_t)pps_len, 2), n += 2;
    memcpy(body + n, pps, pps_len), n += pps_len;
    return message(r, 6, VIDEO, r->stream, 0, head, 5, body, n);
}

bool iz_rtmp_video(IZRtmp *r, const uint8_t *units, size_t n, bool key, uint32_t ms) {
    uint8_t head[5] = {key ? 0x17 : 0x27, 1};
    return message(r, 6, VIDEO, r->stream, ms, head, 5, units, n);
}

bool iz_rtmp_audio_setup(IZRtmp *r) {
    uint8_t head[2] = {0xAF, 0}, config[2] = {0x11, 0x90};
    return message(r, 4, AUDIO, r->stream, 0, head, 2, config, 2);
}

bool iz_rtmp_audio(IZRtmp *r, const uint8_t *packet, size_t n, uint32_t ms) {
    uint8_t head[2] = {0xAF, 1};
    return message(r, 4, AUDIO, r->stream, ms, head, 2, packet, n);
}

void iz_rtmp_goodbye(IZRtmp *r) {
    Amf a = {0};
    put_string(&a, "deleteStream");
    put_number(&a, 6);
    put_null(&a);
    put_number(&a, r->stream);
    command(r, 0, &a);
}
