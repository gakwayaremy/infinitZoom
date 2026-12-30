#include "win.h"
#include <wincodec.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

const wchar_t *const IZ_HEAD_FACE = L"Playfair Display SemiBold", *const IZ_BODY_FACE = L"Figtree";
enum { FINE = 16 };

static void add_font(const uint8_t *path, size_t len) {
    char *place = iz_text(path, len);
    wchar_t *wide = iz_wide_path(place);
    AddFontResourceExW(wide, FR_PRIVATE, NULL);
    free(wide);
    free(place);
}

void iz_fonts(const uint8_t *head, size_t head_len, const uint8_t *body, size_t body_len) {
    add_font(head, head_len);
    add_font(body, body_len);
}

HFONT iz_font_of(bool head, double pixels) {
    LOGFONTW look = {.lfHeight = -(LONG)lround(pixels), .lfWeight = FW_NORMAL, .lfCharSet = DEFAULT_CHARSET, .lfQuality = ANTIALIASED_QUALITY, .lfOutPrecision = OUT_TT_ONLY_PRECIS};
    wcscpy(look.lfFaceName, head ? IZ_HEAD_FACE : IZ_BODY_FACE);
    return CreateFontIndirectW(&look);
}

static bool splits_pair(const wchar_t *text, int at, int len) { return at > 0 && at < len && IS_LOW_SURROGATE(text[at]) && IS_HIGH_SURROGATE(text[at - 1]); }

static int line_end(HDC sheet, const wchar_t *text, int len, int room) {
    int fits = 0;
    SIZE size;
    GetTextExtentExPointW(sheet, text, len, room, &fits, NULL, &size);
    if (fits >= len) return len;
    int end = fits;
    while (end < len && text[end] == L' ') end++;
    if (end > fits) return end;
    while (end > 0 && text[end - 1] != L' ' && text[end - 1] != L'-') end--;
    if (end > 0) return end;
    end = fits > 0 ? fits : 1;
    if (splits_pair(text, end, len)) end += end > 1 ? -1 : 1;
    return end;
}

uint64_t iz_wrap(const uint8_t *text, size_t len, uint64_t head, double width, uint32_t *ends, size_t cap) {
    if (!len || !cap) return 0;
    char *narrow = iz_text(text, len);
    wchar_t *wide = iz_wide(narrow);
    int total = (int)wcslen(wide), at = 0;
    HDC sheet = CreateCompatibleDC(NULL);
    HFONT font = iz_font_of(head != 0, (head ? IZ_HEAD_SIZE : IZ_BODY_SIZE) * FINE);
    HGDIOBJ before = SelectObject(sheet, font);
    uint64_t count = 0;
    uint32_t bytes = 0;
    while (at < total && count < cap) {
        int step = line_end(sheet, wide + at, total - at, (int)(width * FINE));
        bytes += (uint32_t)WideCharToMultiByte(CP_UTF8, 0, wide + at, step, NULL, 0, NULL, NULL);
        ends[count++] = bytes;
        at += step;
    }
    SelectObject(sheet, before);
    DeleteObject(font);
    DeleteDC(sheet);
    free(wide);
    free(narrow);
    return count;
}

typedef struct {
    char *rows;
    uint32_t ink;
    double width, scale;
    uint64_t token;
} Words;

static void draw_run(HDC sheet, HFONT shown, HFONT fine, const wchar_t *text, double left, double top, double line, double size, double scale) {
    int len = (int)wcslen(text);
    if (!len) return;
    int *ends = calloc((size_t)len, sizeof(int)), *steps = calloc((size_t)len, sizeof(int)), fits = 0;
    SIZE whole;
    TEXTMETRICW shape;
    SelectObject(sheet, fine);
    GetTextExtentExPointW(sheet, text, len, 0x3FFFFFFF, &fits, ends, &whole);
    GetTextMetricsW(sheet, &shape);
    double grow = scale * size / (size * FINE);
    int start = (int)lround(left * scale), last = start;
    for (int i = 0; i < len; i++) {
        int here = (int)lround(left * scale + ends[i] * grow);
        steps[i] = here - last;
        last = here;
    }
    double tall = (shape.tmAscent + shape.tmDescent) * grow, base = top * scale + (line * scale - tall) / 2 + shape.tmAscent * grow;
    SelectObject(sheet, shown);
    SetTextAlign(sheet, TA_BASELINE | TA_LEFT);
    ExtTextOutW(sheet, start, (int)lround(base), 0, NULL, text, (UINT)len, steps);
    free(ends);
    free(steps);
}

static void paint_in_background(void *with) {
    Words *words = with;
    double tall = 0;
    for (const char *row = words->rows; row; row = strchr(row, '\n') ? strchr(row, '\n') + 1 : NULL) tall += *row == 'h' ? IZ_HEAD_LINE : IZ_BODY_LINE;
    int w = (int)ceil(words->width * words->scale), h = (int)ceil(tall * words->scale);
    HDC sheet = CreateCompatibleDC(NULL);
    BITMAPINFO shape = {.bmiHeader = {.biSize = sizeof(BITMAPINFOHEADER), .biWidth = w, .biHeight = -h, .biPlanes = 1, .biBitCount = 32, .biCompression = BI_RGB}};
    void *bytes = NULL;
    HBITMAP picture = w > 0 && h > 0 ? CreateDIBSection(sheet, &shape, DIB_RGB_COLORS, &bytes, NULL, 0) : NULL;
    if (picture) {
        HGDIOBJ before = SelectObject(sheet, picture), plain = GetCurrentObject(sheet, OBJ_FONT);
        HFONT fonts[4] = {iz_font_of(false, IZ_BODY_SIZE * words->scale), iz_font_of(false, IZ_BODY_SIZE * FINE), iz_font_of(true, IZ_HEAD_SIZE * words->scale), iz_font_of(true, IZ_HEAD_SIZE * FINE)};
        SetBkMode(sheet, TRANSPARENT);
        SetTextColor(sheet, RGB(255, 255, 255));
        double top = 0;
        for (char *row = words->rows; row;) {
            char *next = strchr(row, '\n');
            if (next) *next++ = 0;
            char style = *row ? *row : 'b';
            bool head = style == 'h';
            double line = head ? IZ_HEAD_LINE : IZ_BODY_LINE, size = head ? IZ_HEAD_SIZE : IZ_BODY_SIZE;
            HFONT shown = fonts[head ? 2 : 0], fine = fonts[head ? 3 : 1];
            if (style == 'd') draw_run(sheet, shown, fine, L"\x2022", 0, top, line, size, words->scale);
            wchar_t *text = iz_wide(*row ? row + 1 : row);
            draw_run(sheet, shown, fine, text, style == 'd' || style == 'i' ? IZ_BULLET_WIDTH : 0, top, line, size, words->scale);
            free(text);
            top += line;
            row = next;
        }
        GdiFlush();
        size_t count = (size_t)w * (size_t)h;
        uint8_t *rgba = malloc(count * 4);
        const uint8_t *cover = bytes;
        for (size_t i = 0; i < count; i++) {
            rgba[i * 4] = (uint8_t)(words->ink >> 16);
            rgba[i * 4 + 1] = (uint8_t)(words->ink >> 8);
            rgba[i * 4 + 2] = (uint8_t)words->ink;
            rgba[i * 4 + 3] = cover[i * 4 + 1];
        }
        iz_publish_pixels(words->token, rgba, (size_t)w, (size_t)h);
        SelectObject(sheet, plain);
        SelectObject(sheet, before);
        for (int i = 0; i < 4; i++) DeleteObject(fonts[i]);
        DeleteObject(picture);
    } else {
        iz_fail_pixels(words->token);
    }
    DeleteDC(sheet);
    free(words->rows);
    free(words);
}

void iz_paint_words(const uint8_t *text, size_t len, uint64_t ink, double width, double scale, uint64_t token) {
    Words *words = malloc(sizeof(Words));
    *words = (Words){.rows = iz_text(text, len), .ink = (uint32_t)ink, .width = width, .scale = scale, .token = token};
    iz_in_background(paint_in_background, words);
}

static IWICImagingFactory *factory(void) {
    IWICImagingFactory *made = NULL;
    CoCreateInstance(&CLSID_WICImagingFactory, NULL, CLSCTX_INPROC_SERVER, &IID_IWICImagingFactory, (void **)&made);
    return made;
}

static WICBitmapTransformOptions turn_of(IWICBitmapFrameDecode *frame) {
    static const WICBitmapTransformOptions turns[9] = {
        WICBitmapTransformRotate0, WICBitmapTransformRotate0, WICBitmapTransformFlipHorizontal, WICBitmapTransformRotate180, WICBitmapTransformFlipVertical,
        (WICBitmapTransformOptions)(WICBitmapTransformRotate90 | WICBitmapTransformFlipHorizontal), WICBitmapTransformRotate90,
        (WICBitmapTransformOptions)(WICBitmapTransformRotate270 | WICBitmapTransformFlipHorizontal), WICBitmapTransformRotate270};
    static const wchar_t *const places[] = {L"/app1/ifd/{ushort=274}", L"/ifd/{ushort=274}"};
    IWICMetadataQueryReader *reader = NULL;
    WICBitmapTransformOptions turn = WICBitmapTransformRotate0;
    if (FAILED(IWICBitmapFrameDecode_GetMetadataQueryReader(frame, &reader)) || !reader) return turn;
    for (int i = 0; i < 2; i++) {
        PROPVARIANT value;
        PropVariantInit(&value);
        if (SUCCEEDED(IWICMetadataQueryReader_GetMetadataByName(reader, places[i], &value)) && value.vt == VT_UI2 && value.uiVal <= 8) turn = turns[value.uiVal];
        PropVariantClear(&value);
    }
    IWICMetadataQueryReader_Release(reader);
    return turn;
}

static bool lies_down(WICBitmapTransformOptions turn) { return turn & WICBitmapTransformRotate90; }

static IWICBitmapFrameDecode *frame_of(IWICImagingFactory *with, IStream *from) {
    IWICBitmapDecoder *decoder = NULL;
    IWICBitmapFrameDecode *frame = NULL;
    if (with && SUCCEEDED(IWICImagingFactory_CreateDecoderFromStream(with, from, NULL, WICDecodeMetadataCacheOnDemand, &decoder))) {
        IWICBitmapDecoder_GetFrame(decoder, 0, &frame);
        IWICBitmapDecoder_Release(decoder);
    }
    return frame;
}

uint8_t *iz_decode_stream(IStream *from, size_t side, size_t *w, size_t *h) {
    IWICImagingFactory *with = factory();
    IWICBitmapFrameDecode *frame = frame_of(with, from);
    IWICBitmapScaler *scaler = NULL;
    IWICFormatConverter *plain = NULL;
    IWICBitmapFlipRotator *turner = NULL;
    IWICBitmap *held = NULL;
    uint8_t *rgba = NULL;
    UINT iw = 0, ih = 0;
    if (frame && SUCCEEDED(IWICBitmapFrameDecode_GetSize(frame, &iw, &ih)) && iw && ih) {
        double shrink = fmin(1, (double)side / (iw > ih ? iw : ih));
        UINT sw = (UINT)fmax(1, round(iw * shrink)), sh = (UINT)fmax(1, round(ih * shrink));
        WICBitmapTransformOptions turn = turn_of(frame);
        IWICImagingFactory_CreateBitmapScaler(with, &scaler);
        IWICImagingFactory_CreateFormatConverter(with, &plain);
        IWICImagingFactory_CreateBitmapFlipRotator(with, &turner);
        bool ready = SUCCEEDED(IWICBitmapScaler_Initialize(scaler, (IWICBitmapSource *)frame, sw, sh, WICBitmapInterpolationModeFant)) &&
                     SUCCEEDED(IWICFormatConverter_Initialize(plain, (IWICBitmapSource *)scaler, &GUID_WICPixelFormat32bppRGBA, WICBitmapDitherTypeNone, NULL, 0, WICBitmapPaletteTypeCustom)) &&
                     SUCCEEDED(IWICImagingFactory_CreateBitmapFromSource(with, (IWICBitmapSource *)plain, WICBitmapCacheOnLoad, &held)) &&
                     SUCCEEDED(IWICBitmapFlipRotator_Initialize(turner, (IWICBitmapSource *)held, turn));
        UINT ow = lies_down(turn) ? sh : sw, oh = lies_down(turn) ? sw : sh;
        if (ready) {
            rgba = malloc((size_t)ow * oh * 4);
            if (FAILED(IWICBitmapFlipRotator_CopyPixels(turner, NULL, ow * 4, ow * oh * 4, rgba))) {
                free(rgba);
                rgba = NULL;
            }
            *w = ow;
            *h = oh;
        }
    }
    if (held) IWICBitmap_Release(held);
    if (turner) IWICBitmapFlipRotator_Release(turner);
    if (plain) IWICFormatConverter_Release(plain);
    if (scaler) IWICBitmapScaler_Release(scaler);
    if (frame) IWICBitmapFrameDecode_Release(frame);
    if (with) IWICImagingFactory_Release(with);
    return rgba;
}

static IStream *stream_from_file(const char *path) {
    size_t len = 0;
    char *bytes = iz_read_file(path, &len);
    if (!bytes) return NULL;
    HGLOBAL memory = GlobalAlloc(GMEM_MOVEABLE, len ? len : 1);
    IStream *stream = NULL;
    if (memory) {
        memcpy(GlobalLock(memory), bytes, len);
        GlobalUnlock(memory);
        if (FAILED(CreateStreamOnHGlobal(memory, TRUE, &stream))) GlobalFree(memory);
    }
    free(bytes);
    return stream;
}

uint64_t iz_media_size(const uint8_t *path, size_t len, uint64_t video, double *w, double *h) {
    char *place = iz_text(path, len);
    *w = *h = 0;
    if (video) {
        iz_video_size(place, w, h);
    } else {
        IStream *stream = stream_from_file(place);
        IWICImagingFactory *with = factory();
        IWICBitmapFrameDecode *frame = stream ? frame_of(with, stream) : NULL;
        UINT iw = 0, ih = 0;
        if (frame) {
            IWICBitmapFrameDecode_GetSize(frame, &iw, &ih);
            bool down = lies_down(turn_of(frame));
            *w = down ? ih : iw;
            *h = down ? iw : ih;
            IWICBitmapFrameDecode_Release(frame);
        }
        if (with) IWICImagingFactory_Release(with);
        if (stream) IStream_Release(stream);
    }
    free(place);
    return *w > 0 && *h > 0;
}

typedef struct {
    char *path;
    bool video;
    size_t side;
    uint64_t token;
} Wanted;

static void decode_in_background(void *with) {
    Wanted *wanted = with;
    size_t w = 0, h = 0;
    uint8_t *rgba = NULL;
    if (wanted->video) {
        rgba = iz_video_still(wanted->path, wanted->side, &w, &h);
    } else {
        IStream *stream = stream_from_file(wanted->path);
        if (stream) {
            rgba = iz_decode_stream(stream, wanted->side, &w, &h);
            IStream_Release(stream);
        }
    }
    if (rgba) iz_publish_pixels(wanted->token, rgba, w, h);
    else iz_fail_pixels(wanted->token);
    free(wanted->path);
    free(wanted);
}

void iz_decode(const uint8_t *path, size_t len, uint64_t video, uint64_t side, uint64_t token) {
    Wanted *wanted = malloc(sizeof(Wanted));
    *wanted = (Wanted){.path = iz_text(path, len), .video = video != 0, .side = (size_t)side, .token = token};
    iz_in_background(decode_in_background, wanted);
}

static bool write_image(IWICImagingFactory *with, IWICBitmapSource *picture, const GUID *kind, double shrink, IStream *into) {
    IWICBitmapEncoder *encoder = NULL;
    IWICBitmapFrameEncode *frame = NULL;
    IWICBitmapScaler *scaler = NULL;
    IWICFormatConverter *plain = NULL;
    UINT w = 0, h = 0;
    WICPixelFormatGUID format = GUID_WICPixelFormat24bppBGR;
    IWICBitmapSource_GetSize(picture, &w, &h);
    IWICImagingFactory_CreateBitmapScaler(with, &scaler);
    IWICImagingFactory_CreateFormatConverter(with, &plain);
    if (!IsEqualGUID(kind, &GUID_ContainerFormatJpeg)) IWICBitmapSource_GetPixelFormat(picture, &format);
    bool done = SUCCEEDED(IWICBitmapScaler_Initialize(scaler, picture, (UINT)fmax(1, w * shrink), (UINT)fmax(1, h * shrink), WICBitmapInterpolationModeFant)) &&
                SUCCEEDED(IWICFormatConverter_Initialize(plain, (IWICBitmapSource *)scaler, &format, WICBitmapDitherTypeNone, NULL, 0, WICBitmapPaletteTypeMedianCut)) &&
                SUCCEEDED(IWICImagingFactory_CreateEncoder(with, kind, NULL, &encoder)) && SUCCEEDED(IWICBitmapEncoder_Initialize(encoder, into, WICBitmapEncoderNoCache)) &&
                SUCCEEDED(IWICBitmapEncoder_CreateNewFrame(encoder, &frame, NULL)) && SUCCEEDED(IWICBitmapFrameEncode_Initialize(frame, NULL)) &&
                SUCCEEDED(IWICBitmapFrameEncode_WriteSource(frame, (IWICBitmapSource *)plain, NULL)) && SUCCEEDED(IWICBitmapFrameEncode_Commit(frame)) &&
                SUCCEEDED(IWICBitmapEncoder_Commit(encoder));
    if (frame) IWICBitmapFrameEncode_Release(frame);
    if (encoder) IWICBitmapEncoder_Release(encoder);
    if (plain) IWICFormatConverter_Release(plain);
    if (scaler) IWICBitmapScaler_Release(scaler);
    return done;
}

static uint8_t *bytes_of(IStream *stream, size_t *len) {
    STATSTG about = {0};
    HGLOBAL memory = NULL;
    IStream_Stat(stream, &about, STATFLAG_NONAME);
    GetHGlobalFromStream(stream, &memory);
    *len = (size_t)about.cbSize.QuadPart;
    uint8_t *copy = malloc(*len ? *len : 1);
    memcpy(copy, GlobalLock(memory), *len);
    GlobalUnlock(memory);
    return copy;
}

bool iz_encode(const uint8_t *bgrx, int w, int h, int stride, const GUID *kind, double shrink, uint8_t **out, size_t *len) {
    IWICImagingFactory *with = factory();
    IWICBitmap *picture = NULL;
    IStream *into = NULL;
    bool done = with && SUCCEEDED(CreateStreamOnHGlobal(NULL, TRUE, &into)) &&
                SUCCEEDED(IWICImagingFactory_CreateBitmapFromMemory(with, (UINT)w, (UINT)h, &GUID_WICPixelFormat32bppBGR, (UINT)stride, (UINT)(stride * h), (BYTE *)bgrx, &picture)) &&
                write_image(with, (IWICBitmapSource *)picture, kind, shrink, into);
    if (done) *out = bytes_of(into, len);
    if (picture) IWICBitmap_Release(picture);
    if (into) IStream_Release(into);
    if (with) IWICImagingFactory_Release(with);
    return done;
}

bool iz_png_from_stream(IStream *from, const char *path) {
    IWICImagingFactory *with = factory();
    IWICBitmapFrameDecode *frame = frame_of(with, from);
    IStream *into = NULL;
    bool done = frame && SUCCEEDED(CreateStreamOnHGlobal(NULL, TRUE, &into)) && write_image(with, (IWICBitmapSource *)frame, &GUID_ContainerFormatPng, 1, into);
    if (done) {
        size_t len = 0;
        uint8_t *bytes = bytes_of(into, &len);
        FILE *file = iz_open_file(path, "wb");
        done = file && fwrite(bytes, 1, len, file) == len;
        if (file) fclose(file);
        free(bytes);
    }
    if (into) IStream_Release(into);
    if (frame) IWICBitmapFrameDecode_Release(frame);
    if (with) IWICImagingFactory_Release(with);
    return done;
}
