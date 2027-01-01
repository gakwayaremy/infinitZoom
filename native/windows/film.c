#include "win.h"
#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
#include <mfmediaengine.h>
#include <mfreadwrite.h>
#include <mmdeviceapi.h>
#include <propsys.h>
#include <wincodec.h>
#include <stdio.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

enum { BGRA_FORMAT = 87, LARGEST_FRAME = 1920 };

static BOOL CALLBACK open_media(PINIT_ONCE once, void *with, void **out) {
    (void)once;
    (void)out;
    bool here = LoadLibraryW(L"mfplat.dll") && LoadLibraryW(L"mfreadwrite.dll") && LoadLibraryW(L"mf.dll");
    *(bool *)with = here && SUCCEEDED(MFStartup(MF_VERSION, MFSTARTUP_FULL));
    return TRUE;
}

bool iz_media_ready(void) {
    static INIT_ONCE once = INIT_ONCE_STATIC_INIT;
    static bool ready;
    InitOnceExecuteOnce(&once, open_media, &ready, NULL);
    return ready;
}

typedef struct {
    int w, h, turn;
    RECT inside;
} Shape;

static Shape shape_of(IMFMediaType *type) {
    Shape shape = {0};
    UINT64 size = 0;
    UINT32 turn = 0;
    MFVideoArea area;
    IMFMediaType_GetUINT64(type, &MF_MT_FRAME_SIZE, &size);
    IMFMediaType_GetUINT32(type, &MF_MT_VIDEO_ROTATION, &turn);
    shape.w = (int)(size >> 32);
    shape.h = (int)(size & 0xFFFFFFFF);
    shape.turn = (int)turn;
    shape.inside = (RECT){0, 0, shape.w, shape.h};
    if (SUCCEEDED(IMFMediaType_GetBlob(type, &MF_MT_MINIMUM_DISPLAY_APERTURE, (UINT8 *)&area, sizeof(area), NULL)) && area.Area.cx > 0 && area.Area.cy > 0 &&
        area.OffsetX.value + area.Area.cx <= shape.w && area.OffsetY.value + area.Area.cy <= shape.h) {
        shape.inside = (RECT){area.OffsetX.value, area.OffsetY.value, area.OffsetX.value + area.Area.cx, area.OffsetY.value + area.Area.cy};
    }
    return shape;
}

static bool ask_for_rgb(IMFSourceReader *reader) {
    IMFMediaType *type = NULL;
    MFCreateMediaType(&type);
    IMFMediaType_SetGUID(type, &MF_MT_MAJOR_TYPE, &MFMediaType_Video);
    IMFMediaType_SetGUID(type, &MF_MT_SUBTYPE, &MFVideoFormat_RGB32);
    bool done = SUCCEEDED(IMFSourceReader_SetCurrentMediaType(reader, (DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, NULL, type));
    IMFMediaType_Release(type);
    return done;
}

static IMFAttributes *reader_traits(void) {
    IMFAttributes *traits = NULL;
    MFCreateAttributes(&traits, 2);
    IMFAttributes_SetUINT32(traits, &MF_SOURCE_READER_ENABLE_VIDEO_PROCESSING, TRUE);
    return traits;
}

static IMFSourceReader *reader_for(const char *path) {
    if (!iz_media_ready()) return NULL;
    IMFSourceReader *reader = NULL;
    IMFAttributes *traits = reader_traits();
    wchar_t *place = iz_wide_path(path);
    MFCreateSourceReaderFromURL(place, traits, &reader);
    free(place);
    IMFAttributes_Release(traits);
    return reader;
}

bool iz_video_size(const char *path, double *w, double *h) {
    IMFSourceReader *reader = reader_for(path);
    IMFMediaType *type = NULL;
    if (!reader) return false;
    if (SUCCEEDED(IMFSourceReader_GetNativeMediaType(reader, (DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, 0, &type))) {
        Shape shape = shape_of(type);
        bool lies = shape.turn == 90 || shape.turn == 270;
        double across = shape.inside.right - shape.inside.left, down = shape.inside.bottom - shape.inside.top;
        *w = lies ? down : across;
        *h = lies ? across : down;
        IMFMediaType_Release(type);
    }
    IMFSourceReader_Release(reader);
    return *w > 0 && *h > 0;
}

static uint8_t *top_down(IMFSample *sample, IMFSourceReader *reader, Shape *shape) {
    IMFMediaType *type = NULL;
    IMFMediaBuffer *buffer = NULL;
    IMF2DBuffer *flat = NULL;
    UINT32 stated = 0;
    if (FAILED(IMFSourceReader_GetCurrentMediaType(reader, (DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, &type))) return NULL;
    *shape = shape_of(type);
    IMFMediaType_GetUINT32(type, &MF_MT_DEFAULT_STRIDE, &stated);
    IMFMediaType_Release(type);
    if (shape->w <= 0 || shape->h <= 0 || FAILED(IMFSample_ConvertToContiguousBuffer(sample, &buffer))) return NULL;
    size_t row = (size_t)shape->w * 4;
    uint8_t *copy = malloc(row * (size_t)shape->h);
    BYTE *bytes = NULL;
    LONG pitch = 0;
    bool done = false;
    if (SUCCEEDED(IMFMediaBuffer_QueryInterface(buffer, &IID_IMF2DBuffer, (void **)&flat)) && SUCCEEDED(IMF2DBuffer_Lock2D(flat, &bytes, &pitch))) {
        for (int y = 0; y < shape->h; y++) memcpy(copy + row * (size_t)y, bytes + (ptrdiff_t)pitch * y, row);
        IMF2DBuffer_Unlock2D(flat);
        done = true;
    } else {
        DWORD len = 0;
        LONG step = (LONG)stated;
        if ((size_t)labs(step) < row) step = step < 0 ? -(LONG)row : (LONG)row;
        if (SUCCEEDED(IMFMediaBuffer_Lock(buffer, &bytes, NULL, &len))) {
            done = len >= (size_t)labs(step) * (size_t)(shape->h - 1) + row;
            const uint8_t *first = step < 0 ? bytes + (ptrdiff_t)-step * (shape->h - 1) : bytes;
            for (int y = 0; done && y < shape->h; y++) memcpy(copy + row * (size_t)y, first + (ptrdiff_t)step * y, row);
            IMFMediaBuffer_Unlock(buffer);
        }
    }
    if (flat) IMF2DBuffer_Release(flat);
    IMFMediaBuffer_Release(buffer);
    if (done) return copy;
    free(copy);
    return NULL;
}

static uint8_t *shrink_and_turn(const uint8_t *bgrx, const Shape *shape, int turn, size_t side, size_t *w, size_t *h) {
    int across = shape->inside.right - shape->inside.left, down = shape->inside.bottom - shape->inside.top;
    double shrink = fmin(1, (double)side / max(across, down));
    int sw = max(1, (int)lround(across * shrink)), sh = max(1, (int)lround(down * shrink));
    bool lies = turn == 90 || turn == 270;
    int ow = lies ? sh : sw, oh = lies ? sw : sh;
    uint8_t *rgba = malloc((size_t)ow * (size_t)oh * 4);
    for (int y = 0; y < sh; y++) {
        int top = y * down / sh, bottom = max(top + 1, (y + 1) * down / sh);
        for (int x = 0; x < sw; x++) {
            int left = x * across / sw, right = max(left + 1, (x + 1) * across / sw);
            uint32_t sum[3] = {0}, count = (uint32_t)((right - left) * (bottom - top));
            for (int v = top; v < bottom; v++) {
                const uint8_t *p = bgrx + ((size_t)(shape->inside.top + v) * (size_t)shape->w + (size_t)(shape->inside.left + left)) * 4;
                for (int u = left; u < right; u++, p += 4) {
                    sum[0] += p[2];
                    sum[1] += p[1];
                    sum[2] += p[0];
                }
            }
            int tx = turn == 90 ? ow - 1 - y : turn == 180 ? ow - 1 - x : turn == 270 ? y : x;
            int ty = turn == 90 ? x : turn == 180 ? oh - 1 - y : turn == 270 ? oh - 1 - x : y;
            uint8_t *to = rgba + ((size_t)ty * (size_t)ow + (size_t)tx) * 4;
            for (int c = 0; c < 3; c++) to[c] = (uint8_t)(sum[c] / count);
            to[3] = 255;
        }
    }
    *w = (size_t)ow;
    *h = (size_t)oh;
    return rgba;
}

static IMFSample *next_picture(IMFSourceReader *reader) {
    for (int tries = 0; tries < 200; tries++) {
        IMFSample *sample = NULL;
        DWORD flags = 0;
        if (FAILED(IMFSourceReader_ReadSample(reader, (DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, 0, NULL, &flags, NULL, &sample))) return NULL;
        if (sample) return sample;
        if (flags & (MF_SOURCE_READERF_ENDOFSTREAM | MF_SOURCE_READERF_ERROR)) return NULL;
    }
    return NULL;
}

uint8_t *iz_video_still(const char *path, size_t side, size_t *w, size_t *h) {
    IMFSourceReader *reader = reader_for(path);
    if (!reader) return NULL;
    IMFMediaType *type = NULL;
    uint8_t *rgba = NULL, *picture = NULL;
    int turn = 0;
    if (SUCCEEDED(IMFSourceReader_GetNativeMediaType(reader, (DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, 0, &type))) {
        turn = shape_of(type).turn;
        IMFMediaType_Release(type);
    }
    IMFSample *sample = ask_for_rgb(reader) ? next_picture(reader) : NULL;
    if (sample) {
        Shape shape;
        picture = top_down(sample, reader, &shape);
        if (picture) rgba = shrink_and_turn(picture, &shape, turn, side, w, h);
        IMFSample_Release(sample);
    }
    free(picture);
    IMFSourceReader_Release(reader);
    return rgba;
}

typedef struct Video {
    struct Video *next;
    uint64_t item;
    IMFMediaEngine *engine;
    IWICBitmap *frame;
    int w, h;
    double from, to, sought;
    volatile LONG known, ended;
} Video;

typedef struct {
    IMFMediaEngineNotifyVtbl *calls;
    volatile LONG owners;
    uint64_t item;
    IZLock *lock;
    Video *video;
} Listener;

typedef struct Film {
    Video video;
    Listener *listener;
} Film;

static Video *g_videos;
static IWICImagingFactory *g_pictures;

static Video *video_of(uint64_t item) {
    for (Video *v = g_videos; v; v = v->next) {
        if (v->item == item) return v;
    }
    return NULL;
}

static HRESULT STDMETHODCALLTYPE listener_query(IMFMediaEngineNotify *this, REFIID kind, void **out) {
    if (!IsEqualGUID(kind, &IID_IUnknown) && !IsEqualGUID(kind, &IID_IMFMediaEngineNotify)) {
        *out = NULL;
        return E_NOINTERFACE;
    }
    InterlockedIncrement(&((Listener *)this)->owners);
    *out = this;
    return S_OK;
}

static ULONG STDMETHODCALLTYPE listener_add(IMFMediaEngineNotify *this) { return (ULONG)InterlockedIncrement(&((Listener *)this)->owners); }

static ULONG STDMETHODCALLTYPE listener_release(IMFMediaEngineNotify *this) {
    LONG left = InterlockedDecrement(&((Listener *)this)->owners);
    if (!left) {
        free(((Listener *)this)->lock);
        free(this);
    }
    return (ULONG)left;
}

static HRESULT STDMETHODCALLTYPE listener_heard(IMFMediaEngineNotify *this, DWORD event, DWORD_PTR one, DWORD two) {
    Listener *listener = (Listener *)this;
    (void)one;
    (void)two;
    bool finished = false;
    iz_lock(listener->lock);
    if (listener->video && event == MF_MEDIA_ENGINE_EVENT_LOADEDMETADATA) InterlockedExchange(&listener->video->known, 1);
    if (listener->video && event == MF_MEDIA_ENGINE_EVENT_ENDED) finished = !InterlockedExchange(&listener->video->ended, 1);
    iz_unlock(listener->lock);
    if (finished) iz_emit_at(IZ_FRAME, listener->item, 0, 0, 0, "");
    return S_OK;
}

static IMFMediaEngineNotifyVtbl g_listener_calls = {listener_query, listener_add, listener_release, listener_heard};

static IMFMediaEngine *new_engine(Listener *listener) {
    IMFMediaEngineClassFactory *factory = NULL;
    IMFAttributes *traits = NULL;
    IMFMediaEngine *engine = NULL;
    if (!iz_media_ready()) return NULL;
    if (FAILED(CoCreateInstance(&CLSID_MFMediaEngineClassFactory, NULL, CLSCTX_INPROC_SERVER, &IID_IMFMediaEngineClassFactory, (void **)&factory))) return NULL;
    MFCreateAttributes(&traits, 2);
    IMFAttributes_SetUnknown(traits, &MF_MEDIA_ENGINE_CALLBACK, (IUnknown *)listener);
    IMFAttributes_SetUINT32(traits, &MF_MEDIA_ENGINE_VIDEO_OUTPUT_FORMAT, BGRA_FORMAT);
    IMFMediaEngineClassFactory_CreateInstance(factory, 0, traits, &engine);
    IMFAttributes_Release(traits);
    IMFMediaEngineClassFactory_Release(factory);
    return engine;
}

void iz_video_open(uint64_t item, const uint8_t *path, size_t len) {
    if (video_of(item)) return;
    Listener *listener = calloc(1, sizeof(Listener));
    *listener = (Listener){.calls = &g_listener_calls, .owners = 1, .item = item, .lock = iz_lock_new()};
    IMFMediaEngine *engine = new_engine(listener);
    if (!engine) {
        listener_release((IMFMediaEngineNotify *)listener);
        return;
    }
    Film *film = calloc(1, sizeof(Film));
    film->video = (Video){.next = g_videos, .item = item, .engine = engine, .sought = -1};
    film->listener = listener;
    listener->video = &film->video;
    g_videos = &film->video;
    char *place = iz_text(path, len);
    wchar_t *wide = iz_wide_path(place);
    BSTR address = SysAllocString(wide);
    IMFMediaEngine_SetPreload(engine, MF_MEDIA_ENGINE_PRELOAD_AUTOMATIC);
    IMFMediaEngine_SetSource(engine, address);
    SysFreeString(address);
    free(wide);
    free(place);
}

static void seek(Video *v, double seconds) {
    InterlockedExchange(&v->ended, 0);
    v->sought = -1;
    if (v->known) IMFMediaEngine_SetCurrentTime(v->engine, seconds);
    else v->sought = seconds;
}

static void look_after(Video *v) {
    if (v->known && v->sought >= 0) seek(v, v->sought);
    if (v->to <= v->from || v->ended || IMFMediaEngine_IsPaused(v->engine) || IMFMediaEngine_GetCurrentTime(v->engine) < v->to) return;
    IMFMediaEngine_Pause(v->engine);
    if (!InterlockedExchange(&v->ended, 1)) iz_emit_at(IZ_FRAME, v->item, 0, 0, 0, "");
}

void iz_video_play(uint64_t item, uint64_t on) {
    Video *v = video_of(item);
    if (!v) return;
    if (!on) {
        IMFMediaEngine_Pause(v->engine);
        return;
    }
    if (v->ended) seek(v, v->from);
    IMFMediaEngine_Play(v->engine);
}

void iz_video_range(uint64_t item, double from, double to, uint64_t rewind) {
    Video *v = video_of(item);
    if (!v) return;
    v->from = from;
    v->to = to;
    if (rewind) seek(v, from);
}

void iz_video_seek(uint64_t item, double seconds) {
    Video *v = video_of(item);
    if (v) seek(v, fmax(seconds, 0));
}

void iz_video_mute(uint64_t item, uint64_t on) {
    Video *v = video_of(item);
    if (v) IMFMediaEngine_SetMuted(v->engine, on != 0);
}

uint64_t iz_video_clock(uint64_t item, double *at, double *length) {
    Video *v = video_of(item);
    if (!v) return 0;
    look_after(v);
    double now = v->sought >= 0 ? v->sought : IMFMediaEngine_GetCurrentTime(v->engine), all = IMFMediaEngine_GetDuration(v->engine);
    *at = isfinite(now) ? now : 0;
    *length = isfinite(all) ? all : 0;
    return IMFMediaEngine_IsPaused(v->engine) || v->ended ? 1 : 2;
}

static bool frame_ready(Video *v) {
    DWORD w = 0, h = 0;
    if (FAILED(IMFMediaEngine_GetNativeVideoSize(v->engine, &w, &h)) || !w || !h) return false;
    double shrink = fmin(1, (double)LARGEST_FRAME / max(w, h));
    int fw = max(1, (int)(w * shrink)), fh = max(1, (int)(h * shrink));
    if (v->frame && v->w == fw && v->h == fh) return true;
    if (v->frame) IWICBitmap_Release(v->frame);
    v->frame = NULL;
    if (!g_pictures) CoCreateInstance(&CLSID_WICImagingFactory, NULL, CLSCTX_INPROC_SERVER, &IID_IWICImagingFactory, (void **)&g_pictures);
    if (!g_pictures || FAILED(IWICImagingFactory_CreateBitmap(g_pictures, (UINT)fw, (UINT)fh, &GUID_WICPixelFormat32bppBGR, WICBitmapCacheOnDemand, &v->frame))) return false;
    v->w = fw;
    v->h = fh;
    return true;
}

uint64_t iz_video_frame(uint64_t item) {
    Video *v = video_of(item);
    LONGLONG at = 0;
    if (!v) return 0;
    look_after(v);
    if (IMFMediaEngine_OnVideoStreamTick(v->engine, &at) != S_OK || !frame_ready(v)) return 0;
    MFVideoNormalizedRect all = {0, 0, 1, 1};
    RECT room = {0, 0, v->w, v->h};
    MFARGB black = {0, 0, 0, 255};
    return SUCCEEDED(IMFMediaEngine_TransferVideoFrame(v->engine, (IUnknown *)v->frame, &all, &room, &black));
}

uint64_t iz_frame_size(uint64_t item, double *w, double *h) {
    Video *v = video_of(item);
    *w = v && v->frame ? v->w : 0;
    *h = v && v->frame ? v->h : 0;
    return *w > 0;
}

uint64_t iz_frame_take(uint64_t item, uint8_t *rgba, size_t cap) {
    Video *v = video_of(item);
    if (!v || !v->frame || (size_t)v->w * (size_t)v->h * 4 > cap) return 0;
    size_t len = (size_t)v->w * (size_t)v->h * 4;
    if (FAILED(IWICBitmap_CopyPixels(v->frame, NULL, (UINT)v->w * 4, (UINT)len, rgba))) return 0;
    for (size_t i = 0; i < len; i += 4) {
        uint8_t blue = rgba[i];
        rgba[i] = rgba[i + 2];
        rgba[i + 2] = blue;
        rgba[i + 3] = 255;
    }
    return len;
}

void iz_video_close(uint64_t item) {
    Video **at = &g_videos;
    while (*at && (*at)->item != item) at = &(*at)->next;
    Film *film = (Film *)*at;
    if (!film) return;
    *at = film->video.next;
    iz_lock(film->listener->lock);
    film->listener->video = NULL;
    iz_unlock(film->listener->lock);
    IMFMediaEngine_Shutdown(film->video.engine);
    IMFMediaEngine_Release(film->video.engine);
    if (film->video.frame) IWICBitmap_Release(film->video.frame);
    listener_release((IMFMediaEngineNotify *)film->listener);
    free(film);
}

static volatile LONG g_camera_turn;
static bool g_camera_on;

extern const GUID IZ_SOUND_DEVICES, IZ_SOUND_DEVICES_FACE, IZ_PROPERTIES;

static SRWLOCK g_choosing = SRWLOCK_INIT;
static char *g_chosen[2];  // camera, microphone; NULL is the system's own

char *iz_chosen_device(bool mic) {
    AcquireSRWLockShared(&g_choosing);
    char *id = g_chosen[mic] ? strdup(g_chosen[mic]) : NULL;
    ReleaseSRWLockShared(&g_choosing);
    return id;
}

static void add_device(char *list, size_t room, bool mic, bool usual, const wchar_t *id, const wchar_t *name) {
    char *key = iz_narrow(id), *shown = iz_narrow(name);
    for (char *c = shown; *c; c++)
        if (*c == '\t' || *c == '\r' || *c == '\n') *c = ' ';
    size_t used = strlen(list);
    int wrote = snprintf(list + used, room - used, "%s\t%d\t%s\t%s\n", mic ? "m" : "c", usual, key, shown);
    if (wrote < 0 || (size_t)wrote >= room - used) list[used] = 0;
    free(key);
    free(shown);
}

static UINT32 cameras(IMFActivate ***found) {
    IMFAttributes *kind = NULL;
    UINT32 count = 0;
    *found = NULL;
    MFCreateAttributes(&kind, 1);
    IMFAttributes_SetGUID(kind, &MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE, &MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_GUID);
    MFEnumDeviceSources(kind, found, &count);
    IMFAttributes_Release(kind);
    return count;
}

static wchar_t *camera_text(IMFActivate *camera, const GUID *which) {
    wchar_t *text = NULL;
    UINT32 len = 0;
    return SUCCEEDED(IMFActivate_GetAllocatedString(camera, which, &text, &len)) ? text : NULL;
}

static void list_cameras(char *list, size_t room) {
    if (!iz_media_ready()) return;
    IMFActivate **found;
    UINT32 count = cameras(&found);
    for (UINT32 i = 0; i < count; i++) {
        wchar_t *id = camera_text(found[i], &MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_SYMBOLIC_LINK);
        wchar_t *name = camera_text(found[i], &MF_DEVSOURCE_ATTRIBUTE_FRIENDLY_NAME);
        // With nothing picked the first camera is the one that opens.
        if (id && name) add_device(list, room, false, i == 0, id, name);
        CoTaskMemFree(id);
        CoTaskMemFree(name);
        IMFActivate_Release(found[i]);
    }
    CoTaskMemFree(found);
}

static void list_microphones(char *list, size_t room) {
    static const PROPERTYKEY friendly = {{0xA45C254E, 0xDF1C, 0x4EFD, {0x80, 0x20, 0x67, 0xD1, 0x46, 0xA8, 0x50, 0xE0}}, 14};
    IMMDeviceEnumerator *all = NULL;
    IMMDeviceCollection *here = NULL;
    IMMDevice *usual = NULL;
    wchar_t *usual_id = NULL;
    UINT count = 0;
    if (FAILED(CoCreateInstance(&IZ_SOUND_DEVICES, NULL, CLSCTX_INPROC_SERVER, &IZ_SOUND_DEVICES_FACE, (void **)&all))) return;
    if (SUCCEEDED(IMMDeviceEnumerator_GetDefaultAudioEndpoint(all, eCapture, eConsole, &usual))) IMMDevice_GetId(usual, &usual_id);
    if (SUCCEEDED(IMMDeviceEnumerator_EnumAudioEndpoints(all, eCapture, DEVICE_STATE_ACTIVE, &here))) IMMDeviceCollection_GetCount(here, &count);
    for (UINT i = 0; i < count; i++) {
        IMMDevice *device = NULL;
        IPropertyStore *about = NULL;
        wchar_t *id = NULL;
        PROPVARIANT name;
        PropVariantInit(&name);
        if (FAILED(IMMDeviceCollection_Item(here, i, &device))) continue;
        IMMDevice_GetId(device, &id);
        if (SUCCEEDED(IMMDevice_OpenPropertyStore(device, STGM_READ, &about))) IPropertyStore_GetValue(about, &friendly, &name);
        if (id && name.vt == VT_LPWSTR) add_device(list, room, true, usual_id && wcscmp(id, usual_id) == 0, id, name.pwszVal);
        PropVariantClear(&name);
        CoTaskMemFree(id);
        if (about) IPropertyStore_Release(about);
        IMMDevice_Release(device);
    }
    CoTaskMemFree(usual_id);
    if (usual) IMMDevice_Release(usual);
    if (here) IMMDeviceCollection_Release(here);
    IMMDeviceEnumerator_Release(all);
}

uint64_t iz_devices(uint8_t *out, size_t cap) {
    char list[16384] = "";
    HRESULT com = CoInitializeEx(NULL, COINIT_MULTITHREADED);
    list_cameras(list, sizeof list);
    list_microphones(list, sizeof list);
    if (SUCCEEDED(com)) CoUninitialize();
    return iz_hand_over(list, out, cap);
}

static double score_of(IMFMediaType *type) {
    Shape shape = shape_of(type);
    UINT64 rate = 0;
    IMFMediaType_GetUINT64(type, &MF_MT_FRAME_RATE, &rate);
    double fps = (rate & 0xFFFFFFFF) ? (double)(rate >> 32) / (double)(rate & 0xFFFFFFFF) : 0;
    double pixels = (double)shape.w * shape.h;
    double score = pixels <= 1920.0 * 1080 ? pixels : 1920.0 * 1080 * 0.5;
    return score * fmin(fps, 30) / 30 * (fps < 15 ? 0.2 : 1);
}

static bool open_camera(IMFSourceReader **reader, const char **problem) {
    IMFAttributes *kind = NULL, *traits;
    IMFActivate **found = NULL;
    IMFMediaSource *source = NULL;
    UINT32 count = 0;
    HRESULT opened = E_FAIL;
    *problem = "No camera was found. Connect one, then turn the camera on again.";
    if (!iz_media_ready()) {
        *problem = "The camera needs Windows media features. Install the Media Feature Pack from Windows Settings, Optional features.";
        return false;
    }
    MFCreateAttributes(&kind, 1);
    IMFAttributes_SetGUID(kind, &MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE, &MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_GUID);
    MFEnumDeviceSources(kind, &found, &count);
    IMFAttributes_Release(kind);
    // The picked camera first; if it has gone, whichever comes first.
    char *wanted = iz_chosen_device(false);
    UINT32 first = 0;
    for (UINT32 i = 0; wanted && i < count; i++) {
        wchar_t *id = camera_text(found[i], &MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_SYMBOLIC_LINK);
        char *key = id ? iz_narrow(id) : NULL;
        if (key && strcmp(key, wanted) == 0) first = i;
        free(key);
        CoTaskMemFree(id);
    }
    free(wanted);
    if (count) opened = IMFActivate_ActivateObject(found[first], &IID_IMFMediaSource, (void **)&source);
    for (UINT32 i = 0; i < count; i++) IMFActivate_Release(found[i]);
    CoTaskMemFree(found);
    if (!count) return false;
    if (opened == E_ACCESSDENIED) *problem = "Camera access is off. Turn it on in Windows Settings, Privacy & security, Camera.";
    else *problem = "The camera couldn't be opened. Close other apps that use it, then turn the camera on again.";
    if (!source) return false;
    traits = reader_traits();
    IMFAttributes_SetUINT32(traits, &MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS, TRUE);
    opened = MFCreateSourceReaderFromMediaSource(source, traits, reader);
    IMFAttributes_Release(traits);
    IMFMediaSource_Release(source);
    if (SUCCEEDED(opened)) return true;
    if (opened == E_ACCESSDENIED) *problem = "Camera access is off. Turn it on in Windows Settings, Privacy & security, Camera.";
    return false;
}

static void choose_best(IMFSourceReader *reader) {
    IMFMediaType *type = NULL, *best = NULL;
    double top = 0;
    for (DWORD i = 0; SUCCEEDED(IMFSourceReader_GetNativeMediaType(reader, (DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, i, &type)); i++) {
        double score = score_of(type);
        if (score > top) {
            if (best) IMFMediaType_Release(best);
            best = type;
            top = score;
        } else {
            IMFMediaType_Release(type);
        }
    }
    if (!best) return;
    IMFSourceReader_SetCurrentMediaType(reader, (DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, NULL, best);
    IMFMediaType_Release(best);
}

static void watch_camera(void *with) {
    LONG turn = (LONG)(intptr_t)with;
    IMFSourceReader *reader = NULL;
    const char *problem = NULL;
    bool open = open_camera(&reader, &problem);
    if (open) {
        choose_best(reader);
        open = ask_for_rgb(reader);
        problem = "This camera sends a picture infinitZoom can't read.";
    }
    int misses = 0;
    while (open && g_camera_turn == turn) {
        IMFSample *sample = NULL;
        DWORD flags = 0;
        HRESULT got = IMFSourceReader_ReadSample(reader, (DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, 0, NULL, &flags, NULL, &sample);
        if (FAILED(got) || (flags & (MF_SOURCE_READERF_ERROR | MF_SOURCE_READERF_ENDOFSTREAM)) || (!sample && ++misses > 500)) {
            open = false;
            problem = got == E_ACCESSDENIED ? "Camera access is off, or another app is using the camera. Check Windows Settings, Privacy & security, Camera."
                                                                                       : "The camera stopped sending pictures. Connect it again, then turn the camera on.";
        }
        if (!sample) continue;
        misses = 0;
        Shape shape;
        uint8_t *picture = top_down(sample, reader, &shape);
        if (picture && g_camera_turn == turn) iz_camera_frame(picture, shape.w, shape.h, shape.w * 4);
        free(picture);
        IMFSample_Release(sample);
    }
    if (reader) IMFSourceReader_Release(reader);
    if (g_camera_turn == turn) iz_emit_at(IZ_CAMERA_REFUSED, 0, 0, 0, 0, problem);
    else if (!g_camera_on) iz_camera_forget_frame();
}

void iz_camera_wanted(uint64_t layout) {
    bool on = layout != CAMERA_OFF;
    if (on == g_camera_on) return;
    g_camera_on = on;
    LONG turn = InterlockedIncrement(&g_camera_turn);
    if (on) iz_in_background(watch_camera, (void *)(intptr_t)turn);
    else iz_camera_forget_frame();
}

void iz_use_device(uint64_t mic, const uint8_t *id, size_t len) {
    char *picked = len ? iz_text(id, len) : NULL;
    AcquireSRWLockExclusive(&g_choosing);
    char *old = g_chosen[mic != 0];
    bool same = old == picked || (old && picked && strcmp(old, picked) == 0);
    g_chosen[mic != 0] = picked;
    ReleaseSRWLockExclusive(&g_choosing);
    free(old);
    if (!mic && !same && g_camera_on) iz_in_background(watch_camera, (void *)(intptr_t)InterlockedIncrement(&g_camera_turn));
}
