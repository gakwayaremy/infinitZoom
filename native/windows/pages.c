#include "win.h"
#include "../shared/term.h"
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunknown-pragmas"
#include "vendor/WebView2.h"
#pragma clang diagnostic pop
#include <math.h>
#include <shlwapi.h>
#include <shlobj.h>
#include <stdlib.h>
#include <string.h>

enum { LOADED_TIMER = 1, SWAPPED_TIMER = 2, MOST_PAGES = 8 };
#define CARD_HOST "cards.infinitzoom.example"

static const IID WEB_THREE = {0xA0D6DF20, 0x3B92, 0x416D, {0xAA, 0x0C, 0x43, 0x7A, 0x9C, 0x72, 0x78, 0x57}};
static const IID SETTINGS_THREE = {0xFDB5AB74, 0xAF33, 0x4854, {0x84, 0xF0, 0x0A, 0x63, 0x1D, 0xEB, 0x5E, 0xBA}};
static const wchar_t *const RUN_BRIDGE = L"if(window===top)window.webkit={messageHandlers:{run:{postMessage:()=>chrome.webview.postMessage('run')}}}";
static const wchar_t *const REST_SCRIPT = L"document.querySelectorAll('video,audio').forEach(m=>{if(!m.paused){m.izRested=true;m.pause()}})";
static const wchar_t *const WAKE_SCRIPT = L"document.querySelectorAll('video,audio').forEach(m=>{if(m.izRested){m.izRested=false;m.play()}})";

typedef struct Page {
    struct Page *next;
    uint64_t item, used;
    char *source, *address, *media, *photo;
    HWND window;
    ICoreWebView2Controller *controller;
    ICoreWebView2 *web;
    double x, y, w, h, zoom, radius, scrolled;
    uint64_t photo_token;
    uint64_t photo_side;
    bool live, loading, ready, asked;
    bool terminal, shown;
    IZTerm *term;
} Page;

typedef struct Handler {
    const void *calls;
    volatile LONG owners;
    uint64_t item;
    void *with;
} Handler;

typedef struct {
    HRESULT(STDMETHODCALLTYPE *query)(Handler *, REFIID, void **);
    ULONG(STDMETHODCALLTYPE *add)(Handler *);
    ULONG(STDMETHODCALLTYPE *release)(Handler *);
    void *invoke;
} Calls;

typedef HRESULT(STDAPICALLTYPE *Maker)(PCWSTR, PCWSTR, ICoreWebView2EnvironmentOptions *, ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler *);

static Page *g_pages;
static uint64_t g_clock;
static ICoreWebView2Environment *g_environment;
static bool g_asked, g_refused;

static HRESULT STDMETHODCALLTYPE handler_query(Handler *this, REFIID kind, void **out) {
    (void)kind;
    InterlockedIncrement(&this->owners);
    *out = this;
    return S_OK;
}

static ULONG STDMETHODCALLTYPE handler_add(Handler *this) { return (ULONG)InterlockedIncrement(&this->owners); }

static ULONG STDMETHODCALLTYPE handler_release(Handler *this) {
    LONG left = InterlockedDecrement(&this->owners);
    if (!left) free(this);
    return (ULONG)left;
}

#define CALLS(name) static const Calls name##_calls = {handler_query, handler_add, handler_release, (void *)name}

static void *handler(const Calls *calls, uint64_t item, void *with) {
    Handler *made = malloc(sizeof(Handler));
    *made = (Handler){.calls = calls, .owners = 1, .item = item, .with = with};
    return made;
}

#define LEND(made, use)            \
    do {                           \
        Handler *lent = (made);    \
        void *it = lent;           \
        use;                       \
        handler_release(lent);     \
    } while (0)

static Page *page_of(uint64_t item) {
    for (Page *p = g_pages; p; p = p->next) {
        if (p->item == item) return p;
    }
    return NULL;
}

static Page *page_in(HWND window) {
    for (Page *p = g_pages; p; p = p->next) {
        if (p->window == window) return p;
    }
    return NULL;
}

HWND iz_live_page_window(void) {
    for (Page *p = g_pages; p; p = p->next) {
        if (p->live) return p->window;
    }
    return NULL;
}

static char *address_now(Page *page) {
    LPWSTR wide = NULL;
    if (!page->web || FAILED(ICoreWebView2_get_Source(page->web, &wide)) || !wide) return strdup("");
    char *address = iz_narrow(wide);
    CoTaskMemFree(wide);
    return address;
}

/* The terminal's page is handed over as text and is the only one its view may show. */
static void show_terminal(Page *page) {
    char *fonts = iz_font_folder(), *folder = iz_format("%s\\..\\terminal", fonts), *html = iz_term_page(folder);
    wchar_t *wide = iz_wide(html);
    page->shown = false;
    ICoreWebView2_NavigateToString(page->web, wide);
    free(wide);
    free(html);
    free(folder);
    free(fonts);
}

static void navigate(Page *page) {
    if (!page->web) return;
    if (page->terminal) {
        show_terminal(page);
        return;
    }
    wchar_t *wide = iz_wide(page->address);
    page->loading = true;
    if (FAILED(ICoreWebView2_Navigate(page->web, wide))) page->loading = false;
    free(wide);
}

static void execute(Page *page, const wchar_t *script) {
    if (page->web) ICoreWebView2_ExecuteScript(page->web, script, NULL);
}

static void execute_text(Page *page, const char *script) {
    wchar_t *wide = iz_wide(script);
    execute(page, wide);
    free(wide);
}

static IZRect g_room;

static void place(Page *page) {
    double scale = iz_scale();
    int w = (int)fmax(1, lround(page->w * scale)), h = (int)fmax(1, lround(page->h * scale));
    int left, top;
    if (page->live) {
        RECT board = iz_board_area();
        left = board.left + (int)lround(page->x * scale);
        top = board.top + (int)lround(page->y * scale);
    } else {
        left = GetSystemMetrics(SM_XVIRTUALSCREEN) - w - 200;
        top = GetSystemMetrics(SM_YVIRTUALSCREEN);
    }
    int corner = page->live ? (int)lround(page->radius * scale * 2) : 0;
    RECT board = iz_board_area(), visible;
    HRGN shape = corner > 0 ? CreateRoundRectRgn(0, 0, w + 1, h + 1, corner, corner) : NULL;
    if (page->live) {
        RECT mine = {left, top, left + w, top + h}, room = {board.left + lround(g_room.x * scale), board.top + lround(g_room.y * scale), board.left + lround((g_room.x + g_room.w) * scale), board.top + lround((g_room.y + g_room.h) * scale)};
        IntersectRect(&room, &room, &board);
        IntersectRect(&visible, &mine, &room);
        if (!EqualRect(&visible, &mine)) {
            HRGN inside = CreateRectRgn(visible.left - left, visible.top - top, visible.right - left, visible.bottom - top);
            if (shape) {
                CombineRgn(shape, shape, inside, RGN_AND);
                DeleteObject(inside);
            } else {
                shape = inside;
            }
        }
    }
    SetWindowRgn(page->window, shape, FALSE);
    SetWindowPos(page->window, NULL, left, top, w, h, SWP_NOACTIVATE | SWP_NOZORDER | SWP_SHOWWINDOW | SWP_NOOWNERZORDER);
    if (page->controller) {
        RECT room = {0, 0, w, h};
        ICoreWebView2Controller_SetBoundsAndZoomFactor(page->controller, room, page->live ? page->zoom : 1);
        ICoreWebView2Controller_NotifyParentWindowPositionChanged(page->controller);
    }
}

void iz_pages_follow(void) {
    for (Page *p = g_pages; p; p = p->next) {
        if (p->live) place(p);
    }
}

static void send_loaded(Page *page) {
    char *address = address_now(page);
    iz_emit_at(IZ_PAGE_LOADED, page->item, 0, 0, 0, address);
    free(address);
}

static void draw_refusal(HWND window) {
    PAINTSTRUCT paint;
    HDC sheet = BeginPaint(window, &paint);
    RECT room;
    GetClientRect(window, &room);
    FillRect(sheet, &room, GetSysColorBrush(COLOR_WINDOW));
    if (g_refused) {
        HFONT font = iz_font_of(false, 18 * iz_scale());
        HGDIOBJ before = SelectObject(sheet, font);
        InflateRect(&room, -40, -40);
        DrawTextW(sheet, L"Websites and HTML cards need the Microsoft Edge WebView2 Runtime. Install it from Microsoft, then open infinitZoom again.", -1, &room, DT_WORDBREAK | DT_CENTER);
        SelectObject(sheet, before);
        DeleteObject(font);
    }
    EndPaint(window, &paint);
}

static LRESULT CALLBACK hold_page(HWND window, UINT message, WPARAM w, LPARAM l) {
    Page *page = page_in(window);
    if (message == WM_WINDOWPOSCHANGING) iz_keep_below_overlay((WINDOWPOS *)l);
    if (message == WM_PAINT) {
        draw_refusal(window);
        return 0;
    }
    if (message == WM_SETFOCUS && page && page->controller) {
        ICoreWebView2Controller_MoveFocus(page->controller, COREWEBVIEW2_MOVE_FOCUS_REASON_PROGRAMMATIC);
        return 0;
    }
    if (message == WM_TIMER && page) {
        KillTimer(window, w);
        send_loaded(page);
        return 0;
    }
    if (message == WM_CLOSE) return 0;
    return DefWindowProcW(window, message, w, l);
}

static HRESULT STDMETHODCALLTYPE on_navigated(Handler *this, ICoreWebView2 *web, ICoreWebView2NavigationCompletedEventArgs *about) {
    Page *page = page_of(this->item);
    BOOL fine = FALSE;
    COREWEBVIEW2_WEB_ERROR_STATUS status = COREWEBVIEW2_WEB_ERROR_STATUS_UNKNOWN;
    if (!page) return S_OK;
    ICoreWebView2NavigationCompletedEventArgs_get_IsSuccess(about, &fine);
    ICoreWebView2NavigationCompletedEventArgs_get_WebErrorStatus(about, &status);
    if (status == COREWEBVIEW2_WEB_ERROR_STATUS_OPERATION_CANCELED) return S_OK;
    page->loading = false;
    if (!fine && status != COREWEBVIEW2_WEB_ERROR_STATUS_UNKNOWN) {
        char *text = iz_trouble_page("The address couldn't be reached.");
        wchar_t *wide = iz_wide(text);
        ICoreWebView2_NavigateToString(web, wide);
        free(wide);
        free(text);
        return S_OK;
    }
    if (page->scrolled > 0) {
        char *script = iz_format("window.scrollTo(0,%f)", page->scrolled);
        execute_text(page, script);
        free(script);
    }
    page->scrolled = 0;
    SetTimer(page->window, LOADED_TIMER, 1200, NULL);
    return S_OK;
}
CALLS(on_navigated);

static HRESULT STDMETHODCALLTYPE on_title(Handler *this, ICoreWebView2 *web, IUnknown *about) {
    (void)about;
    LPWSTR wide = NULL;
    if (SUCCEEDED(ICoreWebView2_get_DocumentTitle(web, &wide)) && wide && *wide) {
        char *title = iz_narrow(wide);
        iz_emit_at(IZ_PAGE_TITLE, this->item, 0, 0, 0, title);
        free(title);
    }
    CoTaskMemFree(wide);
    return S_OK;
}
CALLS(on_title);

static HRESULT STDMETHODCALLTYPE on_new_window(Handler *this, ICoreWebView2 *web, ICoreWebView2NewWindowRequestedEventArgs *about) {
    LPWSTR wide = NULL;
    ICoreWebView2NewWindowRequestedEventArgs_put_Handled(about, TRUE);
    Page *page = page_of(this->item);
    if (page && page->terminal) return S_OK;
    if (SUCCEEDED(ICoreWebView2NewWindowRequestedEventArgs_get_Uri(about, &wide)) && wide) ICoreWebView2_Navigate(web, wide);
    CoTaskMemFree(wide);
    return S_OK;
}
CALLS(on_new_window);

static HRESULT STDMETHODCALLTYPE on_message(Handler *this, ICoreWebView2 *web, ICoreWebView2WebMessageReceivedEventArgs *about) {
    (void)web;
    Page *page = page_of(this->item);
    if (page && page->terminal) {
        LPWSTR wide = NULL;
        if (SUCCEEDED(ICoreWebView2WebMessageReceivedEventArgs_TryGetWebMessageAsString(about, &wide)) && wide) {
            char *text = iz_narrow(wide);
            iz_term_message(&page->term, page->item, text);
            free(text);
        }
        CoTaskMemFree(wide);
        return S_OK;
    }
    if (!page || !page->source) return S_OK;
    iz_emit_at(IZ_RUN, this->item, 0, 0, 0, "");
    iz_focus_board();
    return S_OK;
}
CALLS(on_message);

static HRESULT STDMETHODCALLTYPE on_leaving(Handler *this, ICoreWebView2 *web, ICoreWebView2NavigationStartingEventArgs *about) {
    (void)web;
    Page *page = page_of(this->item);
    if (!page || !page->terminal) return S_OK;
    if (page->shown) ICoreWebView2NavigationStartingEventArgs_put_Cancel(about, TRUE);
    page->shown = true;
    return S_OK;
}
CALLS(on_leaving);

typedef struct {
    uint64_t item, serial;
    char *script;
} TermOutput;

static void term_output(void *with) {
    TermOutput *out = with;
    Page *page = page_of(out->item);
    if (page && page->terminal && iz_term_serial(page->term) == out->serial) execute_text(page, out->script);
    free(out->script);
    free(out);
}

void iz_term_post(uint64_t item, uint64_t serial, char *script) {
    TermOutput *out = malloc(sizeof(TermOutput));
    *out = (TermOutput){item, serial, script};
    iz_on_main(term_output, out);
}

static HRESULT STDMETHODCALLTYPE on_crash(Handler *this, ICoreWebView2 *web, ICoreWebView2ProcessFailedEventArgs *about) {
    Page *page = page_of(this->item);
    COREWEBVIEW2_PROCESS_FAILED_KIND kind;
    if (SUCCEEDED(ICoreWebView2ProcessFailedEventArgs_get_ProcessFailedKind(about, &kind)) && kind == COREWEBVIEW2_PROCESS_FAILED_KIND_RENDER_PROCESS_EXITED) {
        if (page && page->terminal) {
            iz_term_close(&page->term);
            show_terminal(page);
        } else {
            ICoreWebView2_Reload(web);
        }
    }
    return S_OK;
}
CALLS(on_crash);

static HRESULT STDMETHODCALLTYPE on_key(Handler *this, ICoreWebView2Controller *controller, ICoreWebView2AcceleratorKeyPressedEventArgs *about) {
    (void)controller;
    Page *page = page_of(this->item);
    COREWEBVIEW2_KEY_EVENT_KIND kind;
    UINT key = 0;
    ICoreWebView2AcceleratorKeyPressedEventArgs_get_KeyEventKind(about, &kind);
    ICoreWebView2AcceleratorKeyPressedEventArgs_get_VirtualKey(about, &key);
    if (!page || (kind != COREWEBVIEW2_KEY_EVENT_KIND_KEY_DOWN && kind != COREWEBVIEW2_KEY_EVENT_KIND_SYSTEM_KEY_DOWN)) return S_OK;
    bool forced = GetKeyState(VK_CONTROL) < 0, arrow = key == VK_LEFT || key == VK_RIGHT, leaf = key == VK_PRIOR || key == VK_NEXT;
    bool steps = (forced && arrow) || (iz_is_presenting() && (leaf || (page->source && arrow)));
    bool leaves = key == VK_ESCAPE;
    /* A shell needs Escape and Ctrl+arrows, so a terminal is left with Shift+Escape. */
    if (page->terminal) {
        bool shifted = GetKeyState(VK_SHIFT) < 0;
        leaves = leaves && shifted;
        steps = iz_is_presenting() && leaf && !shifted;
    }
    if (leaves) {
        iz_focus_board();
        iz_emit_at(IZ_LEAVE, 0, 0, 0, 0, "");
    } else if (steps) {
        iz_emit_at(IZ_STEP, 0, 0, 0, key == VK_RIGHT || key == VK_NEXT ? 1 : -1, "");
    } else {
        return S_OK;
    }
    return ICoreWebView2AcceleratorKeyPressedEventArgs_put_Handled(about, TRUE);
}
CALLS(on_key);

static HRESULT STDMETHODCALLTYPE on_bridge(Handler *this, HRESULT problem, LPCWSTR id) {
    (void)problem;
    (void)id;
    Page *page = page_of(this->item);
    if (page) navigate(page);
    return S_OK;
}
CALLS(on_bridge);

static void share_media(Page *page) {
    ICoreWebView2_3 *web = NULL;
    if (!page->media || FAILED(ICoreWebView2_QueryInterface(page->web, &WEB_THREE, (void **)&web))) return;
    wchar_t *folder = iz_wide(page->media);
    for (wchar_t *c = folder; *c; c++) {
        if (*c == L'/') *c = L'\\';
    }
    ICoreWebView2_3_SetVirtualHostNameToFolderMapping(web, L"" CARD_HOST, folder, COREWEBVIEW2_HOST_RESOURCE_ACCESS_KIND_ALLOW);
    ICoreWebView2_3_Release(web);
    free(folder);
}

static void refuse(void) {
    g_refused = true;
    for (Page *p = g_pages; p; p = p->next) {
        if (p->photo) iz_fail_pixels(p->photo_token);
        free(p->photo);
        p->photo = NULL;
        InvalidateRect(p->window, NULL, TRUE);
    }
}

static void take_photo(Page *page);

static HRESULT STDMETHODCALLTYPE on_controller(Handler *this, HRESULT problem, ICoreWebView2Controller *controller) {
    Page *page = page_of(this->item);
    EventRegistrationToken token;
    if (!page || page->window != (HWND)this->with) {
        if (controller) ICoreWebView2Controller_Close(controller);
        return S_OK;
    }
    if (FAILED(problem) || !controller || FAILED(ICoreWebView2Controller_get_CoreWebView2(controller, &page->web))) {
        refuse();
        return S_OK;
    }
    ICoreWebView2Controller_AddRef(controller);
    page->controller = controller;
    LEND(handler(&on_key_calls, page->item, NULL), ICoreWebView2Controller_add_AcceleratorKeyPressed(controller, it, &token));
    LEND(handler(&on_navigated_calls, page->item, NULL), ICoreWebView2_add_NavigationCompleted(page->web, it, &token));
    LEND(handler(&on_title_calls, page->item, NULL), ICoreWebView2_add_DocumentTitleChanged(page->web, it, &token));
    LEND(handler(&on_new_window_calls, page->item, NULL), ICoreWebView2_add_NewWindowRequested(page->web, it, &token));
    LEND(handler(&on_crash_calls, page->item, NULL), ICoreWebView2_add_ProcessFailed(page->web, it, &token));
    if (page->terminal) {
        ICoreWebView2Settings *settings = NULL;
        ICoreWebView2Settings3 *keys = NULL;
        LEND(handler(&on_leaving_calls, page->item, NULL), ICoreWebView2_add_NavigationStarting(page->web, it, &token));
        /* Without this, Ctrl+R, Ctrl+P and F5 act on the browser instead of reaching the shell. */
        if (SUCCEEDED(ICoreWebView2_get_Settings(page->web, &settings)) && settings) {
            if (SUCCEEDED(ICoreWebView2Settings_QueryInterface(settings, &SETTINGS_THREE, (void **)&keys))) {
                ICoreWebView2Settings3_put_AreBrowserAcceleratorKeysEnabled(keys, FALSE);
                ICoreWebView2Settings3_Release(keys);
            }
            ICoreWebView2Settings_Release(settings);
        }
    }
    LEND(handler(&on_message_calls, page->item, NULL), ICoreWebView2_add_WebMessageReceived(page->web, it, &token));
    ICoreWebView2Controller_put_IsVisible(controller, TRUE);
    place(page);
    if (page->media) {
        share_media(page);
        LEND(handler(&on_bridge_calls, page->item, NULL), ICoreWebView2_AddScriptToExecuteOnDocumentCreated(page->web, RUN_BRIDGE, it));
    } else {
        navigate(page);
    }
    if (page->photo) take_photo(page);
    return S_OK;
}
CALLS(on_controller);

static void want_controller(Page *page) {
    if (!g_environment || page->asked) return;
    page->asked = true;
    LEND(handler(&on_controller_calls, page->item, page->window), ICoreWebView2Environment_CreateCoreWebView2Controller(g_environment, page->window, it));
}

static HRESULT STDMETHODCALLTYPE on_environment(Handler *this, HRESULT problem, ICoreWebView2Environment *environment) {
    (void)this;
    if (FAILED(problem) || !environment) {
        refuse();
        return S_OK;
    }
    g_environment = environment;
    ICoreWebView2Environment_AddRef(environment);
    for (Page *p = g_pages; p; p = p->next) want_controller(p);
    return S_OK;
}
CALLS(on_environment);

static wchar_t *browser_folder(void) {
    wchar_t *local = NULL;
    if (FAILED(SHGetKnownFolderPath(&FOLDERID_LocalAppData, 0, NULL, &local))) return NULL;
    char *root = iz_narrow(local), *folder = iz_format("%s\\infinitZoom\\browser", root);
    iz_make_folders(folder);
    wchar_t *wide = iz_wide(folder);
    CoTaskMemFree(local);
    free(root);
    free(folder);
    return wide;
}

static void want_environment(void) {
    if (g_asked) return;
    g_asked = true;
    char *folder = iz_program_folder(), *path = iz_format("%s\\WebView2Loader.dll", folder);
    wchar_t *wide = iz_wide_path(path);
    HMODULE loader = LoadLibraryExW(wide, NULL, LOAD_WITH_ALTERED_SEARCH_PATH);
    free(wide);
    free(path);
    free(folder);
    Maker make = loader ? (Maker)(void *)GetProcAddress(loader, "CreateCoreWebView2EnvironmentWithOptions") : NULL;
    if (!make) {
        refuse();
        return;
    }
    SetEnvironmentVariableW(L"WEBVIEW2_ADDITIONAL_BROWSER_ARGUMENTS", L"--disable-features=CalculateNativeWinOcclusion --autoplay-policy=no-user-gesture-required");
    wchar_t *data = browser_folder();
    HRESULT asked = E_FAIL;
    LEND(handler(&on_environment_calls, 0, NULL), asked = make(NULL, data, NULL, it));
    if (FAILED(asked)) refuse();
    free(data);
}

static void drop_page(Page *page) {
    Page **at = &g_pages;
    while (*at && *at != page) at = &(*at)->next;
    if (*at) *at = page->next;
    if (page->photo) iz_fail_pixels(page->photo_token);
    iz_term_close(&page->term);
    if (page->controller) {
        ICoreWebView2Controller_Close(page->controller);
        ICoreWebView2Controller_Release(page->controller);
    }
    if (page->web) ICoreWebView2_Release(page->web);
    DestroyWindow(page->window);
    free(page->source);
    free(page->address);
    free(page->media);
    free(page->photo);
    free(page);
}

static void retire_oldest(void) {
    int count = 0;
    Page *oldest = NULL;
    for (Page *p = g_pages; p; p = p->next) {
        count++;
        if (!p->live && !p->terminal && (!oldest || p->used < oldest->used)) oldest = p;
    }
    if (count >= MOST_PAGES && oldest) drop_page(oldest);
}

static char *file_address(const char *path) {
    wchar_t *place = iz_wide(path), address[4096];
    DWORD len = 4096;
    for (wchar_t *c = place; *c; c++) {
        if (*c == L'/') *c = L'\\';
    }
    bool made = SUCCEEDED(UrlCreateFromPathW(place, address, &len, 0));
    free(place);
    return made ? iz_narrow(address) : strdup("about:blank");
}

static char *card_address(const char *file, const char *media) {
    IZString all = {0};
    iz_add_text(&all, "https://" CARD_HOST);
    for (const char *c = file + strlen(media); *c; c++) {
        char code[4];
        bool plain = (*c >= 'a' && *c <= 'z') || (*c >= 'A' && *c <= 'Z') || (*c >= '0' && *c <= '9') || strchr("-_.~/", *c);
        if (*c == '\\') {
            iz_add_text(&all, "/");
        } else if (plain) {
            iz_add(&all, c, 1);
        } else {
            snprintf(code, sizeof(code), "%%%02X", (unsigned char)*c);
            iz_add_text(&all, code);
        }
    }
    return all.bytes;
}

static bool is_path(const char *address) { return address[0] == '/' || address[0] == '\\' || (address[0] && address[1] == ':' && (address[2] == '\\' || address[2] == '/')); }

static Page *open_page(uint64_t item, char *address, char *media, bool terminal, double w, double h) {
    retire_oldest();
    Page *page = calloc(1, sizeof(Page));
    *page = (Page){.next = g_pages, .item = item, .address = address, .media = media, .terminal = terminal, .w = w, .h = h, .zoom = 1};
    page->window = iz_owned_window(L"infinitZoomPage", hold_page, WS_EX_TOOLWINDOW, WS_POPUP | WS_CLIPCHILDREN, NULL);
    g_pages = page;
    place(page);
    want_environment();
    want_controller(page);
    return page;
}

void iz_page_open(uint64_t item, const uint8_t *address, size_t len, double w, double h) {
    Page *page = page_of(item);
    if (!page) {
        char *asked = iz_text(address, len);
        page = open_page(item, is_path(asked) ? file_address(asked) : strdup(asked), NULL, false, w, h);
        free(asked);
    }
    page->used = ++g_clock;
}

static HRESULT STDMETHODCALLTYPE on_scroll_known(Handler *this, HRESULT problem, LPCWSTR result) {
    Page *page = page_of(this->item);
    if (!page || !page->web) return S_OK;
    page->scrolled = SUCCEEDED(problem) && result ? _wtof(result) : 0;
    char *now = address_now(page);
    page->loading = true;
    if (strcmp(now, page->address) == 0) ICoreWebView2_Reload(page->web);
    else navigate(page);
    free(now);
    return S_OK;
}
CALLS(on_scroll_known);

static void reload_card(Page *page) {
    if (page->web) LEND(handler(&on_scroll_known_calls, page->item, NULL), ICoreWebView2_ExecuteScript(page->web, L"window.scrollY", it));
}

void iz_term_open(uint64_t item, double w, double h) {
    Page *page = page_of(item);
    if (!page) page = open_page(item, strdup("about:blank"), NULL, true, w, h);
    page->used = ++g_clock;
}

void iz_card_open(uint64_t item, const uint8_t *path, size_t len, const uint8_t *text, size_t text_len, double w, double h, uint64_t swap) {
    char *file = iz_text(path, len), *source = iz_text(text, text_len), *media = iz_media_of(file);
    Page *page = page_of(item);
    bool same = page && page->source && strcmp(page->source, source) == 0;
    char *now = page ? address_now(page) : NULL;
    bool strayed = page && page->web && !page->live && !page->loading && strcmp(now, page->address) != 0;
    if (!same) iz_write_card(file, media, source);
    if (!page) {
        page = open_page(item, card_address(file, media), strdup(media), false, w, h);
    } else if (swap && !same && !strayed && !page->loading && page->web) {
        char *script = iz_swap_script(source);
        execute_text(page, script);
        free(script);
        SetTimer(page->window, SWAPPED_TIMER, 500, NULL);
    } else if (!same || strayed) {
        reload_card(page);
    }
    free(page->source);
    page->source = source;
    page->used = ++g_clock;
    free(now);
    free(media);
    free(file);
}

void iz_page_show(uint64_t item, double x, double y, double w, double h, double zoom, double radius) {
    Page *page = page_of(item);
    if (!page) return;
    bool same = page->live && page->x == x && page->y == y && page->w == w && page->h == h && page->zoom == zoom && page->radius == radius;
    bool arrives = !page->live;
    page->x = x;
    page->y = y;
    page->w = w;
    page->h = h;
    page->zoom = zoom;
    page->radius = radius;
    page->live = true;
    if (!same) place(page);
    if (!arrives) return;
    page->used = ++g_clock;
    SetWindowPos(page->window, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER);
    execute(page, WAKE_SCRIPT);
    if (page->source) execute_text(page, IZ_ARRIVE_SCRIPT);
}

void iz_page_clip(double x, double y, double w, double h) {
    g_room = (IZRect){x, y, w, h};
    for (Page *page = g_pages; page; page = page->next) {
        if (page->live) place(page);
    }
}

static bool holds_focus(HWND window) {
    HWND front = GetForegroundWindow();
    return front == window || IsChild(window, GetFocus());
}

void iz_page_hide(uint64_t item) {
    Page *page = page_of(item);
    if (!page || !page->live) return;
    bool held = holds_focus(page->window);
    page->live = false;
    double zoom = page->zoom > 0 ? page->zoom : 1;
    page->w /= zoom;
    page->h /= zoom;
    page->zoom = 1;
    execute(page, REST_SCRIPT);
    place(page);
    if (held) iz_focus_board();
}

void iz_page_close(uint64_t item) {
    Page *page = page_of(item);
    if (!page) return;
    bool held = page->live && holds_focus(page->window);
    drop_page(page);
    if (held) iz_focus_board();
}

void iz_page_go(uint64_t item, uint64_t action) {
    Page *page = page_of(item);
    if (!page || !page->web) return;
    if (action == 0) ICoreWebView2_GoBack(page->web);
    if (action == 1) ICoreWebView2_GoForward(page->web);
    if (action == 2) ICoreWebView2_Reload(page->web);
}

typedef struct {
    IStream *stream;
    char *path;
    size_t side;
    uint64_t token;
} Photo;

static void keep_photo(void *with) {
    Photo *photo = with;
    size_t w = 0, h = 0;
    STATSTG about = {0};
    HGLOBAL memory = NULL;
    IStream_Seek(photo->stream, (LARGE_INTEGER){0}, STREAM_SEEK_SET, NULL);
    uint8_t *rgba = iz_decode_stream(photo->stream, photo->side, &w, &h);
    if (rgba) iz_publish_pixels(photo->token, rgba, w, h);
    else iz_fail_pixels(photo->token);
    IStream_Stat(photo->stream, &about, STATFLAG_NONAME);
    if (rgba && SUCCEEDED(GetHGlobalFromStream(photo->stream, &memory))) {
        char *folder = iz_folder_of(photo->path);
        iz_make_folders(folder);
        FILE *file = iz_open_file(photo->path, "wb");
        if (file) {
            fwrite(GlobalLock(memory), 1, (size_t)about.cbSize.QuadPart, file);
            GlobalUnlock(memory);
            fclose(file);
        }
        free(folder);
    }
    IStream_Release(photo->stream);
    free(photo->path);
    free(photo);
}

static HRESULT STDMETHODCALLTYPE on_photo(Handler *this, HRESULT problem) {
    Photo *photo = this->with;
    if (SUCCEEDED(problem)) {
        iz_in_background(keep_photo, photo);
        return S_OK;
    }
    iz_fail_pixels(photo->token);
    IStream_Release(photo->stream);
    free(photo->path);
    free(photo);
    return S_OK;
}
CALLS(on_photo);

static void take_photo(Page *page) {
    Photo *photo = malloc(sizeof(Photo));
    *photo = (Photo){.path = page->photo, .side = (size_t)page->photo_side, .token = page->photo_token};
    page->photo = NULL;
    CreateStreamOnHGlobal(NULL, TRUE, &photo->stream);
    HRESULT asked = E_FAIL;
    LEND(handler(&on_photo_calls, page->item, photo), asked = ICoreWebView2_CapturePreview(page->web, COREWEBVIEW2_CAPTURE_PREVIEW_IMAGE_FORMAT_JPEG, photo->stream, it));
    if (SUCCEEDED(asked)) return;
    iz_fail_pixels(photo->token);
    IStream_Release(photo->stream);
    free(photo->path);
    free(photo);
}

void iz_page_photo(uint64_t item, const uint8_t *path, size_t len, uint64_t side, uint64_t token) {
    Page *page = page_of(item);
    if (!page || g_refused) {
        iz_fail_pixels(token);
        return;
    }
    char *address = address_now(page);
    if (*address) iz_emit_at(IZ_PAGE_ADDRESS, item, 0, 0, 0, address);
    free(address);
    if (page->photo) iz_fail_pixels(page->photo_token);
    free(page->photo);
    page->photo = iz_text(path, len);
    page->photo_token = token;
    page->photo_side = side;
    if (page->web) take_photo(page);
}
