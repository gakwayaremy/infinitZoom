#include "win.h"
#include <commctrl.h>
#include <dwmapi.h>
#include <ole2.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <windowsx.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

extern void *blood_win_hwnd_for_host(uint64_t host);
extern uint64_t blood_ui_toggle_fullscreen(uint64_t host);

enum { DO_WORK = WM_APP + 40, PAINT_OVERLAY = WM_APP + 41 };
enum { FRAME_TIMER = 1 };
static const UINT FRAME_MILLISECONDS = 15;

typedef struct {
    void (*work)(void *);
    void *with;
} Job;

static uint64_t g_host;
static HWND g_board, g_helper, g_overlay, g_catcher;
static volatile LONG g_paint_asked;
static bool g_whole, g_dragging, g_moved, g_timer_on;
static POINT g_grab;
static HDC g_sheet;
static HBITMAP g_sheet_bitmap;
static uint8_t *g_sheet_bytes;
static SIZE g_sheet_size;

HINSTANCE iz_module(void) { return GetModuleHandleW(NULL); }
HWND iz_board(void) { return g_board; }

double iz_scale(void) {
    UINT dpi = g_board ? GetDpiForWindow(g_board) : 96;
    return dpi ? dpi / 96.0 : 1;
}

RECT iz_board_area(void) {
    RECT area = {0};
    POINT corner = {0};
    GetClientRect(g_board, &area);
    ClientToScreen(g_board, &corner);
    OffsetRect(&area, corner.x, corner.y);
    return area;
}

RECT iz_screen_area(HWND near_window, bool work) {
    MONITORINFO about = {.cbSize = sizeof(about)};
    GetMonitorInfoW(MonitorFromWindow(near_window, MONITOR_DEFAULTTONEAREST), &about);
    return work ? about.rcWork : about.rcMonitor;
}

bool iz_board_is_full(void) {
    RECT board = iz_board_area(), screen = iz_screen_area(g_board, false);
    return EqualRect(&board, &screen);
}

void iz_focus_board(void) {
    SetForegroundWindow(g_board);
    SetFocus(g_board);
}

void iz_dark_title(HWND window) {
    BOOL dark = TRUE;
    DwmSetWindowAttribute(window, 20, &dark, sizeof(dark));
}

HWND iz_owned_window(const wchar_t *name, WNDPROC respond, DWORD extra, DWORD style, HBRUSH back) {
    WNDCLASSEXW about = {.cbSize = sizeof(about), .lpfnWndProc = respond, .hInstance = iz_module(), .hCursor = LoadCursorW(NULL, (LPCWSTR)IDC_ARROW), .hbrBackground = back, .lpszClassName = name};
    RegisterClassExW(&about);
    return CreateWindowExW(extra, name, L"", style, 0, 0, 10, 10, g_board, NULL, iz_module(), NULL);
}

void iz_on_main(void (*work)(void *), void *with) {
    Job *job = malloc(sizeof(Job));
    *job = (Job){work, with};
    if (!PostMessageW(g_helper, DO_WORK, 0, (LPARAM)job)) free(job);
}

void iz_keep_below_overlay(WINDOWPOS *place) {
    if (g_overlay && IsWindowVisible(g_overlay) && !g_whole && !(place->flags & SWP_NOZORDER)) place->hwndInsertAfter = g_overlay;
}

static RECT overlay_area(void) { return g_whole ? iz_screen_area(g_board, false) : iz_board_area(); }

static POINT pointer_pixels(void) {
    POINT at = {0};
    GetCursorPos(&at);
    return at;
}

static void aim_pointer(void) {
    RECT area = overlay_area();
    POINT at = pointer_pixels();
    double scale = iz_scale();
    iz_overlay_pointer((at.x - area.left) / scale, (at.y - area.top) / scale);
}

void iz_pointer(double *x, double *y) {
    RECT area = iz_board_area();
    POINT at = pointer_pixels();
    double scale = iz_scale();
    *x = (at.x - area.left) / scale;
    *y = (at.y - area.top) / scale;
}

static bool sheet_ready(int w, int h) {
    if (g_sheet && g_sheet_size.cx == w && g_sheet_size.cy == h) return true;
    if (!g_sheet) g_sheet = CreateCompatibleDC(NULL);
    BITMAPINFO shape = {.bmiHeader = {.biSize = sizeof(BITMAPINFOHEADER), .biWidth = w, .biHeight = -h, .biPlanes = 1, .biBitCount = 32, .biCompression = BI_RGB}};
    void *bytes = NULL;
    HBITMAP made = CreateDIBSection(g_sheet, &shape, DIB_RGB_COLORS, &bytes, NULL, 0);
    if (!made) return false;
    SelectObject(g_sheet, made);
    if (g_sheet_bitmap) DeleteObject(g_sheet_bitmap);
    g_sheet_bitmap = made;
    g_sheet_bytes = bytes;
    g_sheet_size = (SIZE){w, h};
    return true;
}

static HRGN around_card(int w, int h, double scale) {
    IZRect r = iz_camera_hole();
    if (r.w <= 0) return NULL;
    RECT hole = {(LONG)(r.x * scale), (LONG)(r.y * scale), (LONG)((r.x + r.w) * scale), (LONG)((r.y + r.h) * scale)};
    HRGN shape = CreateRectRgn(0, 0, w, h);
    HRGN cut = CreateRectRgnIndirect(&hole);
    CombineRgn(shape, shape, cut, RGN_DIFF);
    DeleteObject(cut);
    int reach = (int)(22 * scale);
    for (int corner = 0; corner < 4; corner++) {
        int x = corner & 1 ? hole.right : hole.left, y = corner & 2 ? hole.bottom : hole.top;
        HRGN grip = CreateRectRgn(x - reach, y - reach, x + reach, y + reach);
        CombineRgn(shape, shape, grip, RGN_OR);
        DeleteObject(grip);
    }
    return shape;
}

static void place_catcher(RECT area, bool shown) {
    bool pen = iz_overlay_tool() == TOOL_PEN;
    bool camera = iz_camera_layout() != CAMERA_OFF;
    if (!shown || (!pen && !camera)) {
        ShowWindow(g_catcher, SW_HIDE);
        return;
    }
    RECT place = area;
    HRGN shape = NULL;
    if (!pen) {
        double scale = iz_scale();
        IZRect r = iz_camera_place();
        place.left = area.left + (LONG)(r.x * scale);
        place.top = area.top + (LONG)(r.y * scale);
        place.right = place.left + (LONG)(r.w * scale);
        place.bottom = place.top + (LONG)(r.h * scale);
        if (iz_camera_layout() == CAMERA_CIRCLE) shape = CreateEllipticRgn(0, 0, place.right - place.left + 1, place.bottom - place.top + 1);
        if (iz_camera_layout() == CAMERA_CARD) shape = around_card(place.right - place.left, place.bottom - place.top, scale);
    }
    SetWindowRgn(g_catcher, shape, FALSE);
    SetWindowPos(g_catcher, g_whole ? HWND_TOPMOST : HWND_TOP, place.left, place.top, place.right - place.left, place.bottom - place.top, SWP_NOACTIVATE | SWP_SHOWWINDOW | SWP_NOOWNERZORDER);
}

void iz_overlay_refresh(void) {
    if (!g_overlay) return;
    RECT area = overlay_area();
    int w = area.right - area.left, h = area.bottom - area.top;
    double scale = iz_scale();
    bool shown = iz_overlay_needed() && w > 0 && h > 0 && (g_whole || (IsWindowVisible(g_board) && !IsIconic(g_board)));
    RECT board = iz_board_area();
    iz_overlay_inset(g_whole ? (board.left - area.left) / scale : 0, g_whole ? (board.top - area.top) / scale : 0);
    iz_overlay_room(w / scale, h / scale, scale, g_whole);
    InterlockedExchange(&g_paint_asked, 0);
    if (shown != (bool)IsWindowVisible(g_overlay) && !shown) ShowWindow(g_overlay, SW_HIDE);
    if (shown && sheet_ready(w, h)) {
        GdiFlush();
        memset(g_sheet_bytes, 0, (size_t)w * (size_t)h * 4);
        iz_overlay_paint(&(IZCanvas){.bytes = g_sheet_bytes, .w = w, .h = h, .stride = w * 4, .scale = scale});
        POINT to = {area.left, area.top}, from = {0};
        SIZE size = {w, h};
        BLENDFUNCTION mix = {.BlendOp = AC_SRC_OVER, .SourceConstantAlpha = 255, .AlphaFormat = AC_SRC_ALPHA};
        UpdateLayeredWindow(g_overlay, NULL, &to, &size, g_sheet, &from, 0, &mix, ULW_ALPHA);
        if (!IsWindowVisible(g_overlay)) SetWindowPos(g_overlay, g_whole ? HWND_TOPMOST : HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW | SWP_NOOWNERZORDER);
    }
    place_catcher(area, shown);
    bool moving = shown && iz_overlay_moves();
    if (moving && !g_timer_on) SetTimer(g_helper, FRAME_TIMER, FRAME_MILLISECONDS, NULL);
    if (!moving && g_timer_on) KillTimer(g_helper, FRAME_TIMER);
    g_timer_on = moving;
}

void iz_overlay_changed(void) {
    if (g_helper && !InterlockedExchange(&g_paint_asked, 1)) PostMessageW(g_helper, PAINT_OVERLAY, 0, 0);
}

void iz_overlay_whole_screen(bool whole) {
    if (g_whole == whole) return;
    g_whole = whole;
    ShowWindow(g_overlay, SW_HIDE);
    ShowWindow(g_catcher, SW_HIDE);
    HWND owner = whole ? NULL : g_board;
    SetWindowLongPtrW(g_overlay, GWLP_HWNDPARENT, (LONG_PTR)owner);
    SetWindowLongPtrW(g_catcher, GWLP_HWNDPARENT, (LONG_PTR)owner);
    if (!whole) {
        SetWindowPos(g_overlay, HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        SetWindowPos(g_catcher, HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    }
    iz_overlay_refresh();
}

void iz_natives_follow(void) {
    iz_pages_follow();
    iz_note_follow();
    iz_overlay_refresh();
}

static LRESULT CALLBACK help(HWND window, UINT message, WPARAM w, LPARAM l) {
    if (message == DO_WORK) {
        Job job = *(Job *)l;
        free((void *)l);
        job.work(job.with);
        return 0;
    }
    if (message == PAINT_OVERLAY) {
        iz_overlay_refresh();
        return 0;
    }
    if (message == WM_TIMER && w == FRAME_TIMER) {
        aim_pointer();
        iz_overlay_refresh();
        return 0;
    }
    return DefWindowProcW(window, message, w, l);
}

static LRESULT CALLBACK ignore_mouse(HWND window, UINT message, WPARAM w, LPARAM l) {
    if (message == WM_NCHITTEST) return HTTRANSPARENT;
    if (message == WM_MOUSEACTIVATE) return MA_NOACTIVATE;
    return DefWindowProcW(window, message, w, l);
}

static void catch_down(HWND window) {
    double scale = iz_scale();
    RECT area = overlay_area();
    SetCapture(window);
    g_grab = pointer_pixels();
    g_moved = false;
    g_dragging = true;
    iz_camera_press((g_grab.x - area.left) / scale, (g_grab.y - area.top) / scale);
    if (iz_overlay_tool() == TOOL_PEN) iz_overlay_pen_down((g_grab.x - area.left) / scale, (g_grab.y - area.top) / scale);
}

static void catch_move(void) {
    if (!g_dragging) return;
    double scale = iz_scale();
    RECT area = overlay_area();
    POINT at = pointer_pixels();
    if (iz_overlay_tool() == TOOL_PEN) {
        iz_overlay_pen_move((at.x - area.left) / scale, (at.y - area.top) / scale);
        return;
    }
    if (!g_moved && abs(at.x - g_grab.x) < GetSystemMetrics(SM_CXDRAG) && abs(at.y - g_grab.y) < GetSystemMetrics(SM_CYDRAG)) return;
    g_moved = true;
    iz_camera_drag((at.x - g_grab.x) / scale, (at.y - g_grab.y) / scale);
    g_grab = at;
}

static void catch_up(void) {
    if (!g_dragging) return;
    g_dragging = false;
    ReleaseCapture();
    if (iz_overlay_tool() == TOOL_PEN) iz_overlay_pen_up();
    else if (!g_moved && iz_camera_layout() != CAMERA_CARD) iz_emit_at(IZ_CAMERA_NEXT, 0, 0, 0, 0, "");
}

static LPCWSTR pointer_shape(void) {
    if (iz_overlay_tool() == TOOL_PEN) return (LPCWSTR)IDC_CROSS;
    if (iz_camera_layout() != CAMERA_CARD) return (LPCWSTR)IDC_HAND;
    double scale = iz_scale();
    RECT area = overlay_area();
    POINT at = pointer_pixels();
    uint64_t grip = iz_camera_grip((at.x - area.left) / scale, (at.y - area.top) / scale);
    return (LPCWSTR)(grip == 0 ? IDC_SIZEALL : grip == 1 || grip == 4 ? IDC_SIZENWSE : IDC_SIZENESW);
}

static LRESULT CALLBACK catch_mouse(HWND window, UINT message, WPARAM w, LPARAM l) {
    switch (message) {
        case WM_MOUSEACTIVATE: return MA_NOACTIVATE;
        case WM_LBUTTONDOWN: catch_down(window); return 0;
        case WM_MOUSEMOVE: catch_move(); return 0;
        case WM_LBUTTONUP: catch_up(); return 0;
        case WM_CAPTURECHANGED: g_dragging = false; return 0;
        case WM_RBUTTONUP:
            if (iz_overlay_tool() != TOOL_PEN) iz_emit_at(IZ_CAMERA_MENU, 0, 0, 0, 0, "");
            return 0;
        case WM_MOUSEWHEEL:
            iz_emit_at(IZ_PAN, 1, 0, -GET_WHEEL_DELTA_WPARAM(w) / 120.0 * 40, 0, "");
            return 0;
        case WM_SETCURSOR:
            SetCursor(LoadCursorW(NULL, pointer_shape()));
            return TRUE;
        default: return DefWindowProcW(window, message, w, l);
    }
}

static char *joined_files(HDROP drop) {
    IZString all = {0};
    UINT count = DragQueryFileW(drop, 0xFFFFFFFF, NULL, 0);
    for (UINT i = 0; i < count; i++) {
        UINT len = DragQueryFileW(drop, i, NULL, 0);
        wchar_t *wide = calloc((size_t)len + 1, sizeof(wchar_t));
        DragQueryFileW(drop, i, wide, len + 1);
        char *path = iz_narrow(wide);
        if (all.len) iz_add_text(&all, "\n");
        iz_add_text(&all, path);
        free(path);
        free(wide);
    }
    return all.bytes;
}

static char *picture_file(void) {
    wchar_t temp[MAX_PATH + 1];
    GetTempPathW(MAX_PATH, temp);
    char *folder = iz_narrow(temp);
    SYSTEMTIME now;
    GetLocalTime(&now);
    char *path = iz_format("%sPasted image %04d-%02d-%02d %02d.%02d.%02d.%03d.png", folder, now.wYear, now.wMonth, now.wDay, now.wHour, now.wMinute, now.wSecond, now.wMilliseconds);
    free(folder);
    return path;
}

static IStream *stream_of(HGLOBAL memory, bool bare_bitmap) {
    size_t size = GlobalSize(memory);
    const uint8_t *bytes = GlobalLock(memory);
    IStream *stream = NULL;
    if (!bytes || size < sizeof(BITMAPINFOHEADER)) return NULL;
    CreateStreamOnHGlobal(NULL, TRUE, &stream);
    if (bare_bitmap) {
        BITMAPINFOHEADER about;
        memcpy(&about, bytes, sizeof(about));
        DWORD colors = about.biClrUsed ? about.biClrUsed : about.biBitCount <= 8 ? 1u << about.biBitCount : 0;
        DWORD masks = about.biSize == sizeof(BITMAPINFOHEADER) && about.biCompression == BI_BITFIELDS ? 12 : 0;
        BITMAPFILEHEADER head = {.bfType = 0x4D42, .bfSize = (DWORD)(sizeof(head) + size), .bfOffBits = (DWORD)sizeof(head) + about.biSize + masks + colors * 4};
        IStream_Write(stream, &head, sizeof(head), NULL);
    }
    IStream_Write(stream, bytes, (ULONG)size, NULL);
    GlobalUnlock(memory);
    IStream_Seek(stream, (LARGE_INTEGER){0}, STREAM_SEEK_SET, NULL);
    return stream;
}

static bool take(IDataObject *data, UINT format, STGMEDIUM *into) {
    FORMATETC wanted = {(CLIPFORMAT)format, NULL, DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
    memset(into, 0, sizeof(*into));
    return SUCCEEDED(IDataObject_GetData(data, &wanted, into));
}

static bool send_picture(IDataObject *data, UINT format, bool bare_bitmap, double x, double y) {
    STGMEDIUM held;
    if (!take(data, format, &held)) return false;
    IStream *stream = stream_of(held.hGlobal, bare_bitmap);
    char *path = picture_file();
    bool made = stream && iz_png_from_stream(stream, path);
    if (made) iz_emit_at(IZ_FILES, 0, x, y, 0, path);
    if (stream) IStream_Release(stream);
    free(path);
    ReleaseStgMedium(&held);
    return made;
}

static bool send_words(IDataObject *data, UINT format, double x, double y) {
    STGMEDIUM held;
    if (!take(data, format, &held)) return false;
    size_t room = GlobalSize(held.hGlobal) / sizeof(wchar_t);
    const wchar_t *wide = GlobalLock(held.hGlobal);
    wchar_t *copy = calloc(room + 1, sizeof(wchar_t));
    if (wide) memcpy(copy, wide, room * sizeof(wchar_t));
    GlobalUnlock(held.hGlobal);
    ReleaseStgMedium(&held);
    char *text = iz_narrow(copy), *to = text;
    for (const char *from = text; *from; from++) {
        if (*from != '\r') *to++ = *from;
    }
    *to = 0;
    bool any = *text != 0;
    if (any) iz_emit_at(IZ_TEXT, 0, x, y, 0, text);
    free(text);
    free(copy);
    return any;
}

static bool send_data(IDataObject *data, double x, double y) {
    STGMEDIUM held;
    if (take(data, CF_HDROP, &held)) {
        char *paths = joined_files((HDROP)held.hGlobal);
        ReleaseStgMedium(&held);
        if (paths) iz_emit_at(IZ_FILES, 0, x, y, 0, paths);
        free(paths);
        return true;
    }
    return send_words(data, RegisterClipboardFormatW(L"UniformResourceLocatorW"), x, y) || send_picture(data, RegisterClipboardFormatW(L"PNG"), false, x, y) ||
           send_picture(data, CF_DIB, true, x, y) || send_words(data, CF_UNICODETEXT, x, y);
}

uint64_t iz_paste(void) {
    IDataObject *data = NULL;
    if (FAILED(OleGetClipboard(&data)) || !data) return 0;
    bool sent = send_data(data, -1, -1);
    IDataObject_Release(data);
    return sent;
}

static HRESULT STDMETHODCALLTYPE drop_query(IDropTarget *this, REFIID kind, void **out) {
    if (!IsEqualGUID(kind, &IID_IUnknown) && !IsEqualGUID(kind, &IID_IDropTarget)) {
        *out = NULL;
        return E_NOINTERFACE;
    }
    *out = this;
    return S_OK;
}

static ULONG STDMETHODCALLTYPE drop_keep(IDropTarget *this) {
    (void)this;
    return 1;
}

static HRESULT STDMETHODCALLTYPE drop_enter(IDropTarget *this, IDataObject *data, DWORD keys, POINTL at, DWORD *effect) {
    (void)this;
    (void)data;
    (void)keys;
    (void)at;
    *effect = *effect & DROPEFFECT_COPY ? DROPEFFECT_COPY : *effect & DROPEFFECT_LINK;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE drop_over(IDropTarget *this, DWORD keys, POINTL at, DWORD *effect) { return drop_enter(this, NULL, keys, at, effect); }

static HRESULT STDMETHODCALLTYPE drop_leave(IDropTarget *this) {
    (void)this;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE drop_here(IDropTarget *this, IDataObject *data, DWORD keys, POINTL at, DWORD *effect) {
    drop_enter(this, NULL, keys, at, effect);
    RECT area = iz_board_area();
    double scale = iz_scale();
    if (!send_data(data, (at.x - area.left) / scale, (at.y - area.top) / scale)) *effect = DROPEFFECT_NONE;
    return S_OK;
}

static IDropTargetVtbl g_drop_calls = {drop_query, drop_keep, drop_keep, drop_enter, drop_over, drop_leave, drop_here};
static IDropTarget g_drop = {&g_drop_calls};

static LRESULT CALLBACK watch_board(HWND window, UINT message, WPARAM w, LPARAM l, UINT_PTR id, DWORD_PTR with) {
    (void)with;
    if (message == WM_NCDESTROY) {
        RevokeDragDrop(window);
        RemoveWindowSubclass(window, watch_board, id);
        return DefSubclassProc(window, message, w, l);
    }
    LRESULT answer = DefSubclassProc(window, message, w, l);
    if (message == WM_WINDOWPOSCHANGED || message == WM_DPICHANGED || message == WM_SHOWWINDOW) iz_natives_follow();
    return answer;
}

uint64_t iz_start(uint64_t host) {
    g_host = host;
    g_board = blood_win_hwnd_for_host(host);
    if (!g_board) return 0;
    OleInitialize(NULL);
    INITCOMMONCONTROLSEX controls = {sizeof(controls), ICC_BAR_CLASSES | ICC_STANDARD_CLASSES};
    InitCommonControlsEx(&controls);
    iz_events_open(host);
    WNDCLASSEXW about = {.cbSize = sizeof(about), .lpfnWndProc = help, .hInstance = iz_module(), .lpszClassName = L"infinitZoomHelper"};
    RegisterClassExW(&about);
    g_helper = CreateWindowExW(0, L"infinitZoomHelper", L"", 0, 0, 0, 0, 0, HWND_MESSAGE, NULL, iz_module(), NULL);
    g_overlay = iz_owned_window(L"infinitZoomOverlay", ignore_mouse, WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW, WS_POPUP, NULL);
    g_catcher = iz_owned_window(L"infinitZoomCatcher", catch_mouse, WS_EX_LAYERED | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW, WS_POPUP, GetStockObject(BLACK_BRUSH));
    SetLayeredWindowAttributes(g_catcher, 0, 1, LWA_ALPHA);
    HICON icon = LoadIconW(iz_module(), MAKEINTRESOURCEW(1));
    if (icon) {
        SendMessageW(g_board, WM_SETICON, ICON_BIG, (LPARAM)icon);
        SendMessageW(g_board, WM_SETICON, ICON_SMALL, (LPARAM)icon);
    }
    iz_dark_title(g_board);
    iz_panels_open();
    SetWindowSubclass(g_board, watch_board, 1, 0);
    RegisterDragDrop(g_board, &g_drop);
    atexit(iz_runs_close);
    iz_overlay_refresh();
    return g_helper && g_overlay && g_catcher;
}

void iz_fullscreen(uint64_t on) {
    if (iz_board_is_full() != (on != 0)) blood_ui_toggle_fullscreen(g_host);
}

void iz_attention(void) {
    FLASHWINFO ask = {sizeof(ask), g_board, FLASHW_TRAY | FLASHW_TIMERNOFG, 0, 0};
    FlashWindowEx(&ask);
}

static void add_choice(IZString *all, IShellItem *item) {
    wchar_t *place = NULL;
    if (FAILED(IShellItem_GetDisplayName(item, SIGDN_FILESYSPATH, &place))) return;
    char *path = iz_narrow(place);
    if (all->len) iz_add_text(all, "\n");
    iz_add_text(all, path);
    free(path);
    CoTaskMemFree(place);
}

static void ask_for_files(void *with) {
    (void)with;
    static const COMDLG_FILTERSPEC kinds[] = {
        {L"Images, videos, PDFs, pages and code", L"*.png;*.jpg;*.jpeg;*.gif;*.bmp;*.webp;*.heic;*.tif;*.tiff;*.mp4;*.m4v;*.mov;*.pdf;*.html;*.htm;*.md;*.markdown;*.csv;*.txt;*.js;*.ts;*.py;*.blood;*.swift;*.go;*.rs;*.c;*.h;*.cpp;*.java;*.kt;*.cs;*.rb;*.php;*.sql;*.sh;*.css;*.json"},
        {L"All files", L"*.*"},
    };
    IFileOpenDialog *dialog = NULL;
    IShellItemArray *chosen = NULL;
    if (FAILED(CoCreateInstance(&CLSID_FileOpenDialog, NULL, CLSCTX_INPROC_SERVER, &IID_IFileOpenDialog, (void **)&dialog))) return;
    IFileOpenDialog_SetOptions(dialog, FOS_ALLOWMULTISELECT | FOS_FORCEFILESYSTEM | FOS_FILEMUSTEXIST);
    IFileOpenDialog_SetFileTypes(dialog, 2, kinds);
    IFileOpenDialog_SetTitle(dialog, L"Choose files for your board");
    IFileOpenDialog_SetOkButtonLabel(dialog, L"Add to board");
    if (SUCCEEDED(IFileOpenDialog_Show(dialog, g_board)) && SUCCEEDED(IFileOpenDialog_GetResults(dialog, &chosen))) {
        IZString all = {0};
        DWORD count = 0;
        IShellItemArray_GetCount(chosen, &count);
        for (DWORD i = 0; i < count; i++) {
            IShellItem *item = NULL;
            if (FAILED(IShellItemArray_GetItemAt(chosen, i, &item))) continue;
            add_choice(&all, item);
            IShellItem_Release(item);
        }
        if (all.len) iz_emit_at(IZ_FILES, 0, -1, -1, 0, all.bytes);
        free(all.bytes);
        IShellItemArray_Release(chosen);
    }
    IFileOpenDialog_Release(dialog);
}

void iz_pick_files(void) { iz_on_main(ask_for_files, NULL); }

static void print_window(HWND window, HDC into, RECT board) {
    RECT area;
    if (!window || !IsWindowVisible(window)) return;
    GetWindowRect(window, &area);
    int w = area.right - area.left, h = area.bottom - area.top;
    HDC sheet = CreateCompatibleDC(into);
    HBITMAP picture = CreateCompatibleBitmap(into, w, h);
    HGDIOBJ before = SelectObject(sheet, picture);
    HRGN shape = CreateRectRgn(0, 0, 0, 0);
    if (PrintWindow(window, sheet, 2)) {
        if (GetWindowRgn(window, shape) > NULLREGION) {
            OffsetRgn(shape, area.left - board.left, area.top - board.top);
            SelectClipRgn(into, shape);
        }
        BitBlt(into, area.left - board.left, area.top - board.top, w, h, sheet, 0, 0, SRCCOPY);
        SelectClipRgn(into, NULL);
    }
    DeleteObject(shape);
    SelectObject(sheet, before);
    DeleteObject(picture);
    DeleteDC(sheet);
}

typedef struct {
    uint8_t *bytes;
    int w, h;
    uint64_t token;
} Shot;

static void send_shot(void *with) {
    Shot *shot = with;
    uint8_t *jpeg = NULL;
    size_t len = 0;
    extern const GUID GUID_ContainerFormatJpeg;
    double shrink = shot->w > 1440 ? 1440.0 / shot->w : 1;
    bool made = iz_encode(shot->bytes, shot->w, shot->h, shot->w * 4, &GUID_ContainerFormatJpeg, shrink, &jpeg, &len);
    char *text = made ? iz_base64(jpeg, len) : strdup("");
    iz_emit_at(IZ_SNAPSHOT, shot->token, 0, 0, 0, text);
    free(text);
    free(jpeg);
    free(shot->bytes);
    free(shot);
}

void iz_snapshot(uint64_t token) {
    RECT board = iz_board_area();
    int w = board.right - board.left, h = board.bottom - board.top;
    HDC sheet = CreateCompatibleDC(NULL);
    BITMAPINFO shape = {.bmiHeader = {.biSize = sizeof(BITMAPINFOHEADER), .biWidth = w, .biHeight = -h, .biPlanes = 1, .biBitCount = 32, .biCompression = BI_RGB}};
    void *bytes = NULL;
    HBITMAP picture = w > 0 && h > 0 ? CreateDIBSection(sheet, &shape, DIB_RGB_COLORS, &bytes, NULL, 0) : NULL;
    if (!picture) {
        DeleteDC(sheet);
        iz_emit_at(IZ_SNAPSHOT, token, 0, 0, 0, "");
        return;
    }
    HGDIOBJ before = SelectObject(sheet, picture);
    bool drawn = PrintWindow(g_board, sheet, PW_CLIENTONLY | 2);
    print_window(iz_live_page_window(), sheet, board);
    print_window(iz_note_window(), sheet, board);
    GdiFlush();
    if (!g_whole) iz_overlay_paint(&(IZCanvas){.bytes = bytes, .w = w, .h = h, .stride = w * 4, .scale = iz_scale()});
    Shot *shot = malloc(sizeof(Shot));
    *shot = (Shot){.bytes = malloc((size_t)w * (size_t)h * 4), .w = w, .h = h, .token = token};
    memcpy(shot->bytes, bytes, (size_t)w * (size_t)h * 4);
    SelectObject(sheet, before);
    DeleteObject(picture);
    DeleteDC(sheet);
    if (drawn) {
        iz_in_background(send_shot, shot);
    } else {
        free(shot->bytes);
        free(shot);
        iz_emit_at(IZ_SNAPSHOT, token, 0, 0, 0, "");
    }
}
