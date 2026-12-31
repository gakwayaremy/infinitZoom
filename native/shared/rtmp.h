// Publishing to an RTMP server: the part of the protocol a broadcaster needs.
// The caller brings the connection, plain or TLS.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct {
    // Both move exactly n bytes, or return false once the connection is gone.
    bool (*send)(void *with, const uint8_t *bytes, size_t n);
    bool (*receive)(void *with, uint8_t *bytes, size_t n);
    void *with;
} IZWire;

typedef struct {
    bool tls;
    char host[256], app[512], key[512], url[900];
    int port;
} IZAddress;

typedef struct IZRtmp IZRtmp;

// rtmp://host[:port]/app[/more]/key
bool iz_rtmp_address(const char *url, IZAddress *out);

IZRtmp *iz_rtmp_new(IZWire wire);
void iz_rtmp_free(IZRtmp *r);
// Handshake through to the server accepting the stream. NULL when it did, else what went wrong.
const char *iz_rtmp_publish(IZRtmp *r, const IZAddress *to);
// Answers the server's pings until the connection goes. Runs on its own thread.
void iz_rtmp_listen(IZRtmp *r);
bool iz_rtmp_about(IZRtmp *r, int width, int height, int fps, int video_kbps, int audio_kbps);
// H.264 parameter sets, then frames with each unit prefixed by its four byte length.
bool iz_rtmp_video_setup(IZRtmp *r, const uint8_t *sps, size_t sps_len, const uint8_t *pps, size_t pps_len);
bool iz_rtmp_video(IZRtmp *r, const uint8_t *units, size_t n, bool key, uint32_t ms);
// Raw AAC at 48 kHz stereo.
bool iz_rtmp_audio_setup(IZRtmp *r);
bool iz_rtmp_audio(IZRtmp *r, const uint8_t *packet, size_t n, uint32_t ms);
void iz_rtmp_goodbye(IZRtmp *r);
