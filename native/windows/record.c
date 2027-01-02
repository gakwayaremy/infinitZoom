#include "win.h"
#include <audioclient.h>
#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <mmdeviceapi.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

extern const GUID IZ_NO_LATER_PICTURES, IZ_KEY_PICTURE_GAP, IZ_SOUND_DEVICES, IZ_SOUND_DEVICES_FACE, IZ_SOUND_CLIENT, IZ_SOUND_CAPTURE;

enum { FRAMES_A_SECOND = 30, SAMPLE_RATE = 48000, CHANNELS = 2, RING_FRAMES = SAMPLE_RATE * 4, HELD_BACK = SAMPLE_RATE / 5, LARGEST_JUMP = SAMPLE_RATE / 10, LONGEST_SIDE = 3840, MAIN_PROFILE = 77 };
static const double BITS_A_PIXEL = 0.16;
static const LONGLONG TICKS = 10000000;

typedef struct {
    char *file;
    bool whole, mic, pointer;
    volatile LONG stop;
} Take;

typedef struct {
    Take *take;
    const char *problem;
    double seconds;
} News;

typedef struct {
    IAudioClient *client;
    IAudioCaptureClient *capture;
    int64_t next;
    bool started;
} Ear;

typedef struct {
    float ring[RING_FRAMES * CHANNELS];
    int64_t written;
    LONGLONG start;
    Ear ears[2];
} Sound;

typedef struct {
    HDC screen, sheet;
    HBITMAP bitmap;
    uint8_t *bytes;
    int w, h;
} Lens;

static Take *g_take;
static bool g_whole, g_mic, g_pointer, g_joining;
static UINT_PTR g_timer;

static LONGLONG now_ticks(void) { return (LONGLONG)(iz_now() * (double)TICKS); }

static IMFSample *sample_with(DWORD len, LONGLONG at, LONGLONG length, BYTE **bytes, IMFMediaBuffer **buffer) {
    IMFSample *sample = NULL;
    if (FAILED(MFCreateMemoryBuffer(len, buffer))) return NULL;
    if (FAILED(MFCreateSample(&sample))) {
        IMFMediaBuffer_Release(*buffer);
        return NULL;
    }
    IMFMediaBuffer_SetCurrentLength(*buffer, len);
    IMFMediaBuffer_Lock(*buffer, bytes, NULL, NULL);
    IMFSample_AddBuffer(sample, *buffer);
    IMFSample_SetSampleTime(sample, at);
    IMFSample_SetSampleDuration(sample, length);
    return sample;
}

static bool send_sample(IMFSinkWriter *writer, DWORD stream, IMFSample *sample, IMFMediaBuffer *buffer) {
    IMFMediaBuffer_Unlock(buffer);
    bool sent = SUCCEEDED(IMFSinkWriter_WriteSample(writer, stream, sample));
    IMFMediaBuffer_Release(buffer);
    IMFSample_Release(sample);
    return sent;
}

static uint8_t luma(int r, int g, int b) { return (uint8_t)((47 * r + 157 * g + 16 * b + 128) / 256 + 16); }

static void to_nv12(const uint8_t *bgrx, int w, int h, uint8_t *out) {
    uint8_t *chroma = out + (size_t)w * (size_t)h;
    for (int y = 0; y < h; y++) {
        const uint8_t *p = bgrx + (size_t)y * (size_t)w * 4;
        uint8_t *to = out + (size_t)y * (size_t)w;
        for (int x = 0; x < w; x++) to[x] = luma(p[x * 4 + 2], p[x * 4 + 1], p[x * 4]);
    }
    for (int y = 0; y < h; y += 2) {
        const uint8_t *p = bgrx + (size_t)y * (size_t)w * 4, *q = p + (size_t)w * 4;
        for (int x = 0; x < w; x += 2) {
            const uint8_t *a = p + x * 4, *b = q + x * 4;
            int blue = a[0] + a[4] + b[0] + b[4], green = a[1] + a[5] + b[1] + b[5], red = a[2] + a[6] + b[2] + b[6];
            chroma[x] = (uint8_t)((-26 * red - 86 * green + 112 * blue + 131584) / 1024);
            chroma[x + 1] = (uint8_t)((112 * red - 102 * green - 10 * blue + 131584) / 1024);
        }
        chroma += w;
    }
}

static IMFMediaType *picture_type(const GUID *format, int w, int h) {
    IMFMediaType *type = NULL;
    MFCreateMediaType(&type);
    IMFMediaType_SetGUID(type, &MF_MT_MAJOR_TYPE, &MFMediaType_Video);
    IMFMediaType_SetGUID(type, &MF_MT_SUBTYPE, format);
    IMFMediaType_SetUINT32(type, &MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
    IMFMediaType_SetUINT64(type, &MF_MT_FRAME_SIZE, (UINT64)w << 32 | (UINT64)h);
    IMFMediaType_SetUINT64(type, &MF_MT_FRAME_RATE, (UINT64)FRAMES_A_SECOND << 32 | 1);
    IMFMediaType_SetUINT64(type, &MF_MT_PIXEL_ASPECT_RATIO, (UINT64)1 << 32 | 1);
    IMFMediaType_SetUINT32(type, &MF_MT_VIDEO_PRIMARIES, MFVideoPrimaries_BT709);
    IMFMediaType_SetUINT32(type, &MF_MT_TRANSFER_FUNCTION, MFVideoTransFunc_709);
    IMFMediaType_SetUINT32(type, &MF_MT_YUV_MATRIX, MFVideoTransferMatrix_BT709);
    IMFMediaType_SetUINT32(type, &MF_MT_VIDEO_NOMINAL_RANGE, MFNominalRange_16_235);
    return type;
}

static IMFMediaType *sound_type(const GUID *format) {
    IMFMediaType *type = NULL;
    MFCreateMediaType(&type);
    IMFMediaType_SetGUID(type, &MF_MT_MAJOR_TYPE, &MFMediaType_Audio);
    IMFMediaType_SetGUID(type, &MF_MT_SUBTYPE, format);
    IMFMediaType_SetUINT32(type, &MF_MT_AUDIO_SAMPLES_PER_SECOND, SAMPLE_RATE);
    IMFMediaType_SetUINT32(type, &MF_MT_AUDIO_NUM_CHANNELS, CHANNELS);
    IMFMediaType_SetUINT32(type, &MF_MT_AUDIO_BITS_PER_SAMPLE, 16);
    return type;
}

static bool add_picture_stream(IMFSinkWriter *writer, int w, int h, DWORD *stream) {
    IMFMediaType *out = picture_type(&MFVideoFormat_H264, w, h), *in = picture_type(&MFVideoFormat_NV12, w, h);
    IMFAttributes *wishes = NULL;
    IMFMediaType_SetUINT32(out, &MF_MT_AVG_BITRATE, (UINT32)fmin(60000000, fmax(2000000, (double)w * h * FRAMES_A_SECOND * BITS_A_PIXEL)));
    IMFMediaType_SetUINT32(out, &MF_MT_MPEG2_PROFILE, MAIN_PROFILE);
    IMFMediaType_SetUINT32(in, &MF_MT_DEFAULT_STRIDE, (UINT32)w);
    MFCreateAttributes(&wishes, 2);
    IMFAttributes_SetUINT32(wishes, &IZ_NO_LATER_PICTURES, 0);
    IMFAttributes_SetUINT32(wishes, &IZ_KEY_PICTURE_GAP, FRAMES_A_SECOND * 2);
    bool done = SUCCEEDED(IMFSinkWriter_AddStream(writer, out, stream)) &&
                (SUCCEEDED(IMFSinkWriter_SetInputMediaType(writer, *stream, in, wishes)) || SUCCEEDED(IMFSinkWriter_SetInputMediaType(writer, *stream, in, NULL)));
    IMFAttributes_Release(wishes);
    IMFMediaType_Release(in);
    IMFMediaType_Release(out);
    return done;
}

static bool add_sound_stream(IMFSinkWriter *writer, DWORD *stream) {
    IMFMediaType *out = sound_type(&MFAudioFormat_AAC), *in = sound_type(&MFAudioFormat_PCM);
    IMFMediaType_SetUINT32(out, &MF_MT_AUDIO_AVG_BYTES_PER_SECOND, 24000);
    IMFMediaType_SetUINT32(in, &MF_MT_AUDIO_BLOCK_ALIGNMENT, CHANNELS * 2);
    IMFMediaType_SetUINT32(in, &MF_MT_AUDIO_AVG_BYTES_PER_SECOND, SAMPLE_RATE * CHANNELS * 2);
    bool done = SUCCEEDED(IMFSinkWriter_AddStream(writer, out, stream)) && SUCCEEDED(IMFSinkWriter_SetInputMediaType(writer, *stream, in, NULL));
    IMFMediaType_Release(in);
    IMFMediaType_Release(out);
    return done;
}

static IMFSinkWriter *writer_for(const char *file, bool encodes) {
    IMFAttributes *traits = NULL;
    IMFSinkWriter *writer = NULL;
    wchar_t *place = iz_wide_path(file);
    MFCreateAttributes(&traits, 2);
    if (encodes) IMFAttributes_SetUINT32(traits, &MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS, TRUE);
    IMFAttributes_SetUINT32(traits, &MF_SINK_WRITER_DISABLE_THROTTLING, !encodes);
    MFCreateSinkWriterFromURL(place, NULL, traits, &writer);
    IMFAttributes_Release(traits);
    free(place);
    return writer;
}

static HRESULT open_ear(Ear *ear, EDataFlow flow) {
    IMMDeviceEnumerator *all = NULL;
    IMMDevice *device = NULL;
    WAVEFORMATEX shape = {.wFormatTag = WAVE_FORMAT_IEEE_FLOAT, .nChannels = CHANNELS, .nSamplesPerSec = SAMPLE_RATE, .nAvgBytesPerSec = SAMPLE_RATE * CHANNELS * 4, .nBlockAlign = CHANNELS * 4, .wBitsPerSample = 32};
    DWORD flags = AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY | (flow == eRender ? AUDCLNT_STREAMFLAGS_LOOPBACK : 0u);
    HRESULT got = CoCreateInstance(&IZ_SOUND_DEVICES, NULL, CLSCTX_INPROC_SERVER, &IZ_SOUND_DEVICES_FACE, (void **)&all);
    // The picked microphone; anything else, or one that has gone, is the system's own.
    char *wanted = flow == eCapture ? iz_chosen_device(true) : NULL;
    if (SUCCEEDED(got) && wanted) {
        wchar_t *id = iz_wide(wanted);
        DWORD state = 0;
        if (SUCCEEDED(IMMDeviceEnumerator_GetDevice(all, id, &device)) && (FAILED(IMMDevice_GetState(device, &state)) || state != DEVICE_STATE_ACTIVE)) {
            IMMDevice_Release(device);
            device = NULL;
        }
        free(id);
    }
    free(wanted);
    if (SUCCEEDED(got) && !device) got = IMMDeviceEnumerator_GetDefaultAudioEndpoint(all, flow, eConsole, &device);
    if (SUCCEEDED(got)) got = IMMDevice_Activate(device, &IZ_SOUND_CLIENT, CLSCTX_ALL, NULL, (void **)&ear->client);
    if (SUCCEEDED(got)) got = IAudioClient_Initialize(ear->client, AUDCLNT_SHAREMODE_SHARED, flags, 2 * TICKS, 0, &shape, NULL);
    if (SUCCEEDED(got)) got = IAudioClient_GetService(ear->client, &IZ_SOUND_CAPTURE, (void **)&ear->capture);
    if (SUCCEEDED(got)) got = IAudioClient_Start(ear->client);
    ear->started = SUCCEEDED(got);
    if (device) IMMDevice_Release(device);
    if (all) IMMDeviceEnumerator_Release(all);
    return got;
}

static void close_ear(Ear *ear) {
    if (ear->started) IAudioClient_Stop(ear->client);
    if (ear->capture) IAudioCaptureClient_Release(ear->capture);
    if (ear->client) IAudioClient_Release(ear->client);
}

static void mix_in(Sound *sound, int64_t at, const float *from, UINT32 frames) {
    for (UINT32 i = 0; i < frames; i++) {
        int64_t place = at + i;
        if (place < sound->written || place >= sound->written + RING_FRAMES) continue;
        float *to = sound->ring + (place % RING_FRAMES) * CHANNELS;
        for (int c = 0; c < CHANNELS; c++) to[c] += from[i * CHANNELS + c];
    }
}

static void listen_to(Sound *sound, Ear *ear) {
    UINT32 frames = 0;
    BYTE *bytes = NULL;
    DWORD flags = 0;
    UINT64 clock = 0;
    while (ear->started && SUCCEEDED(IAudioCaptureClient_GetNextPacketSize(ear->capture, &frames)) && frames) {
        if (FAILED(IAudioCaptureClient_GetBuffer(ear->capture, &bytes, &frames, &flags, NULL, &clock))) return;
        int64_t at = (int64_t)((double)((LONGLONG)clock - sound->start) * SAMPLE_RATE / (double)TICKS);
        if (flags & AUDCLNT_BUFFERFLAGS_TIMESTAMP_ERROR) at = ear->next;
        if (llabs(at - ear->next) > LARGEST_JUMP) ear->next = at;
        if (!(flags & AUDCLNT_BUFFERFLAGS_SILENT)) mix_in(sound, ear->next, (const float *)bytes, frames);
        ear->next += frames;
        IAudioCaptureClient_ReleaseBuffer(ear->capture, frames);
    }
}

static bool send_sound(Sound *sound, IMFSinkWriter *writer, DWORD stream, int64_t until) {
    while (sound->written < until) {
        int64_t frames = min(until - sound->written, 4800);
        BYTE *bytes = NULL;
        IMFMediaBuffer *buffer = NULL;
        IMFSample *sample = sample_with((DWORD)(frames * CHANNELS * 2), sound->written * TICKS / SAMPLE_RATE, frames * TICKS / SAMPLE_RATE, &bytes, &buffer);
        if (!sample) return false;
        int16_t *to = (int16_t *)bytes;
        for (int64_t i = 0; i < frames; i++) {
            float *from = sound->ring + ((sound->written + i) % RING_FRAMES) * CHANNELS;
            for (int c = 0; c < CHANNELS; c++) {
                float level = from[c] > 1 ? 1 : from[c] < -1 ? -1 : from[c];
                *to++ = (int16_t)lrintf(level * 32767);
                from[c] = 0;
            }
        }
        sound->written += frames;
        if (!send_sample(writer, stream, sample, buffer)) return false;
    }
    return true;
}

static RECT filmed_area(const Take *take) { return take->whole ? iz_screen_area(iz_board(), false) : iz_board_area(); }

static bool open_lens(Lens *lens, const Take *take) {
    RECT area = filmed_area(take);
    double w = area.right - area.left, h = area.bottom - area.top, shrink = fmin(1, LONGEST_SIDE / fmax(w, h));
    lens->w = (int)(w * shrink) & ~1;
    lens->h = (int)(h * shrink) & ~1;
    if (lens->w < 64 || lens->h < 64) return false;
    lens->screen = GetDC(NULL);
    lens->sheet = CreateCompatibleDC(lens->screen);
    BITMAPINFO shape = {.bmiHeader = {.biSize = sizeof(BITMAPINFOHEADER), .biWidth = lens->w, .biHeight = -lens->h, .biPlanes = 1, .biBitCount = 32, .biCompression = BI_RGB}};
    lens->bitmap = CreateDIBSection(lens->sheet, &shape, DIB_RGB_COLORS, (void **)&lens->bytes, NULL, 0);
    if (!lens->bitmap) return false;
    SelectObject(lens->sheet, lens->bitmap);
    SetStretchBltMode(lens->sheet, HALFTONE);
    SetBrushOrgEx(lens->sheet, 0, 0, NULL);
    return true;
}

static void close_lens(Lens *lens) {
    if (lens->sheet) DeleteDC(lens->sheet);
    if (lens->bitmap) DeleteObject(lens->bitmap);
    if (lens->screen) ReleaseDC(NULL, lens->screen);
}

static void draw_pointer(const Lens *lens, RECT area, RECT shown) {
    CURSORINFO pointer = {.cbSize = sizeof(pointer)};
    ICONINFO about;
    if (!GetCursorInfo(&pointer) || !(pointer.flags & CURSOR_SHOWING) || !PtInRect(&area, pointer.ptScreenPos) || !GetIconInfo(pointer.hCursor, &about)) return;
    double grow = (double)(shown.right - shown.left) / (area.right - area.left);
    int x = shown.left + (int)((pointer.ptScreenPos.x - area.left) * grow) - (int)about.xHotspot, y = shown.top + (int)((pointer.ptScreenPos.y - area.top) * grow) - (int)about.yHotspot;
    DrawIconEx(lens->sheet, x, y, pointer.hCursor, 0, 0, 0, NULL, DI_NORMAL);
    DeleteObject(about.hbmMask);
    if (about.hbmColor) DeleteObject(about.hbmColor);
}

static bool look(const Lens *lens, const Take *take) {
    RECT area = filmed_area(take);
    int w = area.right - area.left, h = area.bottom - area.top;
    if (w < 2 || h < 2 || IsIconic(iz_board())) return false;
    double grow = fmin((double)lens->w / w, (double)lens->h / h);
    bool exact = (w & ~1) == lens->w && (h & ~1) == lens->h;
    int sw = exact ? lens->w : (int)(w * grow), sh = exact ? lens->h : (int)(h * grow);
    RECT shown = {(lens->w - sw) / 2, (lens->h - sh) / 2, (lens->w + sw) / 2, (lens->h + sh) / 2};
    if (!exact) PatBlt(lens->sheet, 0, 0, lens->w, lens->h, BLACKNESS);
    bool seen = exact ? BitBlt(lens->sheet, 0, 0, sw, sh, lens->screen, area.left, area.top, SRCCOPY | CAPTUREBLT)
                      : StretchBlt(lens->sheet, shown.left, shown.top, sw, sh, lens->screen, area.left, area.top, w, h, SRCCOPY | CAPTUREBLT);
    if (iz_overlay_hides_card()) {
        GdiFlush();
        iz_overlay_paint(&(IZCanvas){.bytes = lens->bytes, .w = lens->w, .h = lens->h, .stride = lens->w * 4, .scale = 1, .filmed = true});
    }
    if (take->pointer) draw_pointer(lens, area, shown);
    GdiFlush();
    return seen;
}

static void free_take(Take *take) {
    free(take->file);
    free(take);
}

static void tell_rolled(void *with) {
    if (with == g_take) iz_reel_rolled();
}

static void tell_closed(void *with) {
    News news = *(News *)with;
    free(with);
    bool ours = news.take == g_take;
    if (ours) g_take = NULL;
    free_take(news.take);
    if (!ours) return;
    if (news.problem) iz_reel_fail(news.problem);
    else iz_reel_piece_closed(news.seconds);
}

static const char *open_ears(Sound *sound, bool mic) {
    open_ear(&sound->ears[0], eRender);
    if (!mic) return NULL;
    HRESULT got = open_ear(&sound->ears[1], eCapture);
    if (SUCCEEDED(got)) return NULL;
    if (got == E_ACCESSDENIED) return "Microphone access is off. Turn it on in Windows Settings, Privacy & security, Microphone, or record without sound.";
    return "No microphone was found. Connect one, or record without sound.";
}

static bool send_picture(const Lens *lens, IMFSinkWriter *writer, DWORD stream, int64_t index) {
    BYTE *bytes = NULL;
    IMFMediaBuffer *buffer = NULL;
    IMFSample *sample = sample_with((DWORD)(lens->w * lens->h * 3 / 2), index * TICKS / FRAMES_A_SECOND, TICKS / FRAMES_A_SECOND, &bytes, &buffer);
    if (!sample) return false;
    to_nv12(lens->bytes, lens->w, lens->h, bytes);
    return send_sample(writer, stream, sample, buffer);
}

static HANDLE new_metronome(void) {
    HANDLE timer = CreateWaitableTimerExW(NULL, NULL, 2, TIMER_ALL_ACCESS);
    return timer ? timer : CreateWaitableTimerW(NULL, FALSE, NULL);
}

static void wait_until(HANDLE timer, LONGLONG when) {
    LARGE_INTEGER due = {.QuadPart = now_ticks() - when};
    if (due.QuadPart >= 0) return;
    SetWaitableTimer(timer, &due, 0, NULL, NULL, FALSE);
    WaitForSingleObject(timer, 1000);
}

static const char *roll_frames(Take *take, Lens *lens, Sound *sound, IMFSinkWriter *writer, DWORD pictures, DWORD sounds, double *seconds) {
    static const char *const FULL = "The recording couldn't be written. Check that the disk has room.";
    HANDLE timer = new_metronome();
    int64_t index = 0, last = -1;
    const char *problem = NULL;
    look(lens, take);
    sound->start = now_ticks();
    while (!problem && (last < 0 || !take->stop)) {
        if (!send_picture(lens, writer, pictures, index)) problem = FULL;
        if (last < 0) iz_on_main(tell_rolled, take);
        last = index;
        for (int i = 0; i < 2; i++) listen_to(sound, &sound->ears[i]);
        int64_t heard = (now_ticks() - sound->start) * SAMPLE_RATE / TICKS - HELD_BACK;
        if (!send_sound(sound, writer, sounds, heard)) problem = FULL;
        index = max(last + 1, (now_ticks() - sound->start) * FRAMES_A_SECOND / TICKS);
        wait_until(timer, sound->start + index * TICKS / FRAMES_A_SECOND);
        look(lens, take);
    }
    int64_t end = (last + 1) * SAMPLE_RATE / FRAMES_A_SECOND;
    Sleep(60);
    for (int i = 0; i < 2; i++) listen_to(sound, &sound->ears[i]);
    if (!problem && !send_sound(sound, writer, sounds, end)) problem = FULL;
    *seconds = (double)(last + 1) / FRAMES_A_SECOND;
    CloseHandle(timer);
    return problem;
}

static void hide_file(const char *file, bool hidden) {
    wchar_t *place = iz_wide_path(file);
    SetFileAttributesW(place, hidden ? FILE_ATTRIBUTE_HIDDEN : FILE_ATTRIBUTE_NORMAL);
    free(place);
}

static void film(void *with) {
    Take *take = with;
    Lens lens = {0};
    Sound *sound = calloc(1, sizeof(Sound));
    IMFSinkWriter *writer = NULL;
    DWORD pictures = 0, sounds = 0;
    double seconds = 0;
    const char *problem = iz_media_ready() ? NULL : "Recording needs Windows media features. Install the Media Feature Pack from Windows Settings, Optional features.";
    SetThreadExecutionState(ES_CONTINUOUS | ES_DISPLAY_REQUIRED | ES_SYSTEM_REQUIRED);
    if (!problem && !open_lens(&lens, take)) problem = "The board window is too small to record.";
    if (!problem) problem = open_ears(sound, take->mic);
    if (!problem && !(writer = writer_for(take->file, true))) problem = "The recording couldn't be created in the recordings folder.";
    if (!problem && (!add_picture_stream(writer, lens.w, lens.h, &pictures) || !add_sound_stream(writer, &sounds) || FAILED(IMFSinkWriter_BeginWriting(writer)))) {
        problem = "Windows couldn't start its video encoder.";
    }
    if (!problem) {
        problem = roll_frames(take, &lens, sound, writer, pictures, sounds, &seconds);
        if (FAILED(IMFSinkWriter_Finalize(writer)) && !problem) problem = "The recording couldn't be finished.";
        hide_file(take->file, true);
    }
    if (writer) IMFSinkWriter_Release(writer);
    for (int i = 0; i < 2; i++) close_ear(&sound->ears[i]);
    close_lens(&lens);
    free(sound);
    SetThreadExecutionState(ES_CONTINUOUS);
    News *news = malloc(sizeof(News));
    *news = (News){.take = take, .problem = problem, .seconds = seconds};
    iz_on_main(tell_closed, news);
}

static void CALLBACK tick(HWND window, UINT message, UINT_PTR id, DWORD at) {
    (void)window;
    (void)message;
    (void)id;
    (void)at;
    iz_reel_tick();
}

static void set_timer(int milliseconds) {
    if (g_timer) KillTimer(NULL, g_timer);
    g_timer = milliseconds > 0 ? SetTimer(NULL, 0, (UINT)milliseconds, tick) : 0;
}

static void roll(const char *file) {
    g_take = malloc(sizeof(Take));
    *g_take = (Take){.file = strdup(file), .whole = g_whole, .mic = g_mic, .pointer = g_pointer};
    iz_in_background(film, g_take);
}

static void hold(void) {
    if (g_take) InterlockedExchange(&g_take->stop, 1);
}

typedef struct {
    IZPiece *pieces;
    size_t count;
    char *file;
    double all, done;
} Joining;

static void tell_progress(void *with) {
    iz_reel_progress(*(double *)with);
    free(with);
}

static void tell_joined(void *with) {
    g_joining = false;
    iz_reel_joined(with);
}

static double length_of(IMFSourceReader *reader) {
    PROPVARIANT value;
    PropVariantInit(&value);
    if (FAILED(IMFSourceReader_GetPresentationAttribute(reader, (DWORD)MF_SOURCE_READER_MEDIASOURCE, &MF_PD_DURATION, &value))) return 0;
    double length = (double)value.uhVal.QuadPart / (double)TICKS;
    PropVariantClear(&value);
    return length;
}

static IMFSourceReader *open_piece(const char *file) {
    IMFSourceReader *reader = NULL;
    wchar_t *place = iz_wide_path(file);
    MFCreateSourceReaderFromURL(place, NULL, &reader);
    free(place);
    return reader;
}

static bool pass_type(IMFSourceReader *reader, DWORD from, IMFSinkWriter *writer, DWORD *to) {
    IMFMediaType *type = NULL;
    if (FAILED(IMFSourceReader_GetNativeMediaType(reader, from, 0, &type))) return false;
    bool done = SUCCEEDED(IMFSourceReader_SetCurrentMediaType(reader, from, NULL, type)) && (!writer || (SUCCEEDED(IMFSinkWriter_AddStream(writer, type, to)) && SUCCEEDED(IMFSinkWriter_SetInputMediaType(writer, *to, type, NULL))));
    IMFMediaType_Release(type);
    return done;
}

static bool is_picture(IMFSourceReader *reader, DWORD stream) {
    IMFMediaType *type = NULL;
    GUID kind = {0};
    if (FAILED(IMFSourceReader_GetNativeMediaType(reader, stream, 0, &type))) return false;
    IMFMediaType_GetGUID(type, &MF_MT_MAJOR_TYPE, &kind);
    IMFMediaType_Release(type);
    return IsEqualGUID(&kind, &MFMediaType_Video);
}

static bool pass_samples(Joining *j, IMFSourceReader *reader, IMFSinkWriter *writer, const DWORD streams[2], double keep) {
    LONGLONG limit = (LONGLONG)(keep * (double)TICKS), offset = (LONGLONG)(j->done * (double)TICKS);
    double told = iz_now();
    bool open[2] = {true, true};
    bool picture_first = is_picture(reader, 0);
    while (open[0] || open[1]) {
        IMFSample *sample = NULL;
        DWORD from = 0, flags = 0;
        LONGLONG at = 0;
        if (FAILED(IMFSourceReader_ReadSample(reader, (DWORD)MF_SOURCE_READER_ANY_STREAM, 0, &from, &flags, &at, &sample))) return false;
        if (flags & MF_SOURCE_READERF_ERROR) return false;
        if (from > 1) from = 1;
        if (flags & MF_SOURCE_READERF_ENDOFSTREAM) open[from] = false;
        if (!sample) continue;
        bool wanted = at < limit - TICKS / 1000, fine = true;
        if (wanted) {
            bool picture = (from == 0) == picture_first;
            IMFSample_SetSampleTime(sample, at + offset);
            fine = SUCCEEDED(IMFSinkWriter_WriteSample(writer, streams[picture ? 0 : 1], sample));
        } else {
            open[from] = false;
            IMFSourceReader_SetStreamSelection(reader, from, FALSE);
        }
        IMFSample_Release(sample);
        if (!fine) return false;
        if (iz_now() - told > 0.2) {
            double *part = malloc(sizeof(double));
            told = iz_now();
            *part = (j->done + (double)at / (double)TICKS) / j->all;
            iz_on_main(tell_progress, part);
        }
    }
    return true;
}

static bool write_joined(Joining *j) {
    IMFSinkWriter *writer = writer_for(j->file, false);
    DWORD streams[2] = {0};
    bool fine = writer != NULL;
    for (size_t i = 0; fine && i < j->count; i++) {
        IMFSourceReader *reader = open_piece(j->pieces[i].file);
        fine = reader && pass_type(reader, (DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, i ? NULL : writer, &streams[0]) &&
               pass_type(reader, (DWORD)MF_SOURCE_READER_FIRST_AUDIO_STREAM, i ? NULL : writer, &streams[1]) && (i || SUCCEEDED(IMFSinkWriter_BeginWriting(writer))) &&
               pass_samples(j, reader, writer, streams, j->pieces[i].keep);
        j->done += j->pieces[i].keep;
        if (reader) IMFSourceReader_Release(reader);
    }
    if (fine) fine = SUCCEEDED(IMFSinkWriter_Finalize(writer));
    if (writer) IMFSinkWriter_Release(writer);
    return fine;
}

static bool move_whole_piece(const Joining *j) {
    if (j->count != 1) return false;
    IMFSourceReader *reader = open_piece(j->pieces[0].file);
    if (!reader) return false;
    bool uncut = j->pieces[0].keep + 0.04 >= length_of(reader);
    IMFSourceReader_Release(reader);
    if (!uncut) return false;
    wchar_t *from = iz_wide_path(j->pieces[0].file), *to = iz_wide_path(j->file);
    bool moved = MoveFileExW(from, to, MOVEFILE_REPLACE_EXISTING);
    free(from);
    free(to);
    if (moved) hide_file(j->file, false);
    return moved;
}

static void join_in_background(void *with) {
    Joining *j = with;
    bool fine = move_whole_piece(j) || write_joined(j);
    if (!fine) iz_remove_file(j->file);
    for (size_t i = 0; i < j->count; i++) free(j->pieces[i].file);
    free(j->pieces);
    free(j->file);
    free(j);
    iz_on_main(tell_joined, fine ? NULL : "The parts of the recording couldn't be joined.");
}

static void join(const IZPiece *pieces, size_t count, const char *file) {
    Joining *j = calloc(1, sizeof(Joining));
    j->pieces = calloc(count, sizeof(IZPiece));
    j->count = count;
    j->file = strdup(file);
    for (size_t i = 0; i < count; i++) {
        j->pieces[i] = (IZPiece){.file = strdup(pieces[i].file), .keep = pieces[i].keep};
        j->all += pieces[i].keep;
    }
    g_joining = true;
    iz_in_background(join_in_background, j);
}

static void close_reel(void) {
    hold();
    g_take = NULL;
    iz_overlay_whole_screen(false);
}

static const IZReelPort g_port = {iz_bar_show, iz_bar_dress, iz_bar_hide, set_timer, roll, hold, join, close_reel};

void iz_record_start(const uint8_t *path, size_t len, const uint8_t *stream, size_t stream_len, uint64_t whole, uint64_t mic, uint64_t pointer) {
    (void)stream;
    if (iz_reel_open()) return;
    if (stream_len) {
        iz_emit_at(IZ_RECORDING, 0, 0, 0, REEL_FAILED, "Going live isn't available on Windows yet.");
        return;
    }
    char *file = iz_text(path, len);
    g_whole = whole != 0;
    g_mic = mic != 0;
    g_pointer = pointer != 0;
    iz_overlay_whole_screen(g_whole);
    iz_reel_begin(&g_port, file, false);
    free(file);
}

void iz_record_stop(void) { iz_reel_finish(); }
void iz_record_pause(void) { iz_reel_hold(); }
void iz_record_resume(void) { iz_reel_resume(); }
void iz_record_cut(double at) { iz_reel_retake(at); }
double iz_record_time(void) { return iz_reel_time(); }

void iz_record_settle(void) {
    double limit = iz_now() + 30;
    if (!iz_reel_open()) return;
    iz_reel_finish();
    while (iz_reel_open() && (g_joining || iz_now() < limit)) {
        MSG message;
        MsgWaitForMultipleObjects(0, NULL, FALSE, 50, QS_ALLINPUT);
        while (PeekMessageW(&message, NULL, 0, 0, PM_REMOVE)) {
            if (message.message == WM_QUIT) {
                PostQuitMessage((int)message.wParam);
                break;
            }
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
    }
}
