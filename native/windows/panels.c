#include "win.h"
#include <commctrl.h>
#include <dwmapi.h>
#include <imm.h>
#include <ole2.h>
#include <richedit.h>
#include <richole.h>
#include <tom.h>
#include <uxtheme.h>
#include <windowsx.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

enum { PANEL_COLOR = 0x262626, TEXT_COLOR = 0xF2F2F2, ACCENT = 0x1668DC, ACCENT_INK = 0xFFFFFF, OFF_CHOICE = 0x363636, EDITOR_COLOR = 0x1B1B1B, RECORD_RED = 0xFF4B3A };
enum { PANEL_WIDTH = 300, PAD = 16, ROW = 28, HEAD = 34, MOST_CONTROLS = 64, SLIDER_STEPS = 1000 };
enum { BAR_PAUSE = 1, BAR_RETAKE = 2, BAR_STOP = 3, BAR_CLOCK = 4 };
enum { SUSPEND_UNDO = -9999995, RESUME_UNDO = -9999994 };

extern const GUID IZ_TEXT_DOCUMENT;

typedef enum { EDITS_NOTE, EDITS_SCRIPT, EDITS_SOURCE } EditorKind;

typedef struct {
    HWND window, text;
    uint64_t item;
    bool changing;
} Editor;

typedef struct {
    HWND window;
    uint64_t code;
    double low, high;
    bool on, accent;
} Control;

static Editor g_note, g_script, g_source;
static double g_note_box[4], g_note_zoom = 1;
static uint32_t g_note_ink;
static HWND g_controls, g_bar, g_tips;
static HFONT g_small, g_title, g_bar_font;
static char *g_plan;
static Control g_rows[MOST_CONTROLS];
static size_t g_row_count;
static HBRUSH g_panel_brush, g_editor_brush;

static COLORREF tint(uint32_t rgb) { return RGB((rgb >> 16) & 255, (rgb >> 8) & 255, rgb & 255); }
static int px(double points) { return (int)lround(points * iz_scale()); }
HWND iz_note_window(void) { return g_note.window; }

static void replace_font(HFONT *font, bool head, double points) {
    if (*font) DeleteObject(*font);
    *font = iz_font_of(head, points * iz_scale());
}

static HWND side_panel(const wchar_t *name, WNDPROC respond, DWORD style, int w, int h) {
    HWND window = iz_owned_window(name, respond, WS_EX_TOOLWINDOW | WS_EX_TOPMOST, WS_POPUP | style, name[0] == L'e' ? g_editor_brush : g_panel_brush);
    RECT room = {0, 0, px(w), px(h)};
    AdjustWindowRectExForDpi(&room, WS_POPUP | style, FALSE, WS_EX_TOOLWINDOW, GetDpiForWindow(iz_board()));
    SetWindowPos(window, NULL, 0, 0, room.right - room.left, room.bottom - room.top, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    SetWindowDisplayAffinity(window, WDA_EXCLUDEFROMCAPTURE);
    iz_dark_title(window);
    return window;
}

static void title_window(HWND window, const char *title) {
    wchar_t *wide = iz_wide(title);
    SetWindowTextW(window, wide);
    free(wide);
}

static wchar_t *wide_of(HWND edit) {
    GETTEXTLENGTHEX ask = {GTL_NUMCHARS | GTL_PRECISE, 1200};
    LRESULT len = SendMessageW(edit, EM_GETTEXTLENGTHEX, (WPARAM)&ask, 0);
    if (len < 0) len = 0;
    wchar_t *wide = calloc((size_t)len + 1, sizeof(wchar_t));
    GETTEXTEX how = {.cb = (DWORD)(((size_t)len + 1) * sizeof(wchar_t)), .flags = GT_DEFAULT, .codepage = 1200};
    SendMessageW(edit, EM_GETTEXTEX, (WPARAM)&how, (LPARAM)wide);
    for (wchar_t *c = wide; *c; c++) {
        if (*c == L'\r' || *c == L'\v') *c = L'\n';
    }
    return wide;
}

static char *text_of(HWND edit) {
    wchar_t *wide = wide_of(edit);
    char *text = iz_narrow(wide);
    free(wide);
    return text;
}

static void fill(Editor *editor, const char *text) {
    char *now = text_of(editor->text);
    if (strcmp(now, text) != 0) {
        wchar_t *wide = iz_wide(text);
        SETTEXTEX how = {ST_DEFAULT, 1200};
        editor->changing = true;
        SendMessageW(editor->text, EM_SETTEXTEX, (WPARAM)&how, (LPARAM)wide);
        SendMessageW(editor->text, EM_EMPTYUNDOBUFFER, 0, 0);
        editor->changing = false;
        free(wide);
    }
    free(now);
}

static void freeze_undo(HWND edit, bool frozen) {
    IRichEditOle *ole = NULL;
    ITextDocument *document = NULL;
    SendMessageW(edit, EM_GETOLEINTERFACE, 0, (LPARAM)&ole);
    if (!ole) return;
    if (SUCCEEDED(ole->lpVtbl->QueryInterface(ole, &IZ_TEXT_DOCUMENT, (void **)&document)) && document) {
        ITextDocument_Undo(document, frozen ? SUSPEND_UNDO : RESUME_UNDO, NULL);
        ITextDocument_Release(document);
    }
    ole->lpVtbl->Release(ole);
}

static void style_range(HWND edit, LONG from, LONG to, const wchar_t *face, double size, double line, uint32_t ink) {
    CHARRANGE range = {from, to};
    CHARFORMAT2W letters = {.cbSize = sizeof(letters), .dwMask = CFM_FACE | CFM_SIZE | CFM_COLOR | CFM_BOLD | CFM_ITALIC | CFM_UNDERLINE | CFM_CHARSET, .yHeight = (LONG)lround(size * 15), .crTextColor = tint(ink), .bCharSet = DEFAULT_CHARSET};
    wcscpy(letters.szFaceName, face);
    SendMessageW(edit, EM_EXSETSEL, 0, (LPARAM)&range);
    SendMessageW(edit, EM_SETCHARFORMAT, SCF_SELECTION, (LPARAM)&letters);
    if (line <= 0) return;
    PARAFORMAT2 lines = {.cbSize = sizeof(lines), .dwMask = PFM_LINESPACING, .dyLineSpacing = (LONG)lround(line * 15), .bLineSpacingRule = 4};
    SendMessageW(edit, EM_SETPARAFORMAT, 0, (LPARAM)&lines);
}

static bool is_composing(HWND edit) {
    HIMC input = ImmGetContext(edit);
    if (!input) return false;
    bool open = ImmGetCompositionStringW(input, GCS_COMPSTR, NULL, 0) > 0;
    ImmReleaseContext(edit, input);
    return open;
}

static void restyle_note(void) {
    HWND edit = g_note.text;
    if (!edit || is_composing(edit)) return;
    CHARRANGE chosen;
    wchar_t *wide = wide_of(edit), *end = wcschr(wide, L'\n');
    LONG first = end ? (LONG)(end - wide) + 1 : (LONG)wcslen(wide);
    free(wide);
    g_note.changing = true;
    freeze_undo(edit, true);
    SendMessageW(edit, WM_SETREDRAW, FALSE, 0);
    SendMessageW(edit, EM_EXGETSEL, 0, (LPARAM)&chosen);
    style_range(edit, first, -1, IZ_BODY_FACE, IZ_BODY_SIZE * g_note_zoom, IZ_BODY_LINE * g_note_zoom, g_note_ink);
    style_range(edit, 0, first, IZ_HEAD_FACE, IZ_HEAD_SIZE * g_note_zoom, IZ_HEAD_LINE * g_note_zoom, g_note_ink);
    if (end) style_range(edit, first, -1, IZ_BODY_FACE, IZ_BODY_SIZE * g_note_zoom, IZ_BODY_LINE * g_note_zoom, g_note_ink);
    SendMessageW(edit, EM_EXSETSEL, 0, (LPARAM)&chosen);
    SendMessageW(edit, WM_SETREDRAW, TRUE, 0);
    freeze_undo(edit, false);
    g_note.changing = false;
    InvalidateRect(edit, NULL, TRUE);
}

static void paste_plain(HWND edit) { SendMessageW(edit, EM_PASTESPECIAL, CF_UNICODETEXT, 0); }

static bool take_key(HWND edit, EditorKind kind, WPARAM key) {
    bool control = GetKeyState(VK_CONTROL) < 0, shift = GetKeyState(VK_SHIFT) < 0;
    if (key == VK_ESCAPE || (kind == EDITS_NOTE && control && key == VK_RETURN)) {
        iz_focus_board();
        if (kind == EDITS_SOURCE) SendMessageW(GetParent(edit), WM_CLOSE, 0, 0);
        return true;
    }
    if (kind == EDITS_SOURCE && control && key == VK_RETURN) {
        iz_emit_at(IZ_RUN, 0, 0, 0, 0, "");
        return true;
    }
    if (kind == EDITS_SOURCE && control && key == 'W') {
        SendMessageW(GetParent(edit), WM_CLOSE, 0, 0);
        return true;
    }
    if ((control && key == 'V') || (shift && key == VK_INSERT)) {
        paste_plain(edit);
        return true;
    }
    return kind == EDITS_NOTE && control && strchr("BIUELRJ125", (int)key) && key;
}

static LRESULT CALLBACK watch_edit(HWND edit, UINT message, WPARAM w, LPARAM l, UINT_PTR id, DWORD_PTR kind) {
    if (message == WM_KEYDOWN && take_key(edit, (EditorKind)kind, w)) return 0;
    if (message == WM_CHAR && (w == 27 || w == 10 || w == 22 || w == 23)) return 0;
    if (message == WM_PASTE) {
        paste_plain(edit);
        return 0;
    }
    if (message == WM_NCDESTROY) RemoveWindowSubclass(edit, watch_edit, id);
    return DefSubclassProc(edit, message, w, l);
}

static HWND new_edit(HWND parent, EditorKind kind, DWORD style, uint32_t back) {
    HWND edit = CreateWindowExW(0, MSFTEDIT_CLASS, L"", WS_CHILD | WS_VISIBLE | ES_MULTILINE | ES_WANTRETURN | ES_NOOLEDRAGDROP | style, 0, 0, 10, 10, parent, (HMENU)1, iz_module(), NULL);
    SendMessageW(edit, EM_SETTEXTMODE, TM_MULTILEVELUNDO | (kind == EDITS_NOTE ? TM_RICHTEXT : TM_PLAINTEXT), 0);
    SendMessageW(edit, EM_SETBKGNDCOLOR, 0, (LPARAM)tint(back));
    SendMessageW(edit, EM_EXLIMITTEXT, 0, 16 * 1024 * 1024);
    SendMessageW(edit, EM_SETEVENTMASK, 0, ENM_CHANGE);
    SetWindowSubclass(edit, watch_edit, 1, (DWORD_PTR)kind);
    return edit;
}

static void face_edit(HWND edit, const wchar_t *face, double size) {
    CHARFORMAT2W letters = {.cbSize = sizeof(letters), .dwMask = CFM_FACE | CFM_SIZE | CFM_COLOR | CFM_CHARSET, .yHeight = (LONG)lround(size * 15), .crTextColor = tint(TEXT_COLOR), .bCharSet = DEFAULT_CHARSET};
    wcscpy(letters.szFaceName, face);
    SendMessageW(edit, EM_SETCHARFORMAT, SCF_ALL, (LPARAM)&letters);
}

static void send_changed(Editor *editor, uint64_t kind) {
    if (editor->changing) return;
    char *text = text_of(editor->text);
    iz_emit_at(kind, editor->item, 0, 0, 0, text);
    free(text);
}

static LRESULT CALLBACK hold_note(HWND window, UINT message, WPARAM w, LPARAM l) {
    if (message == WM_WINDOWPOSCHANGING) iz_keep_below_overlay((WINDOWPOS *)l);
    if (message == WM_SETFOCUS && g_note.text) SetFocus(g_note.text);
    if (message == WM_SIZE && g_note.text) MoveWindow(g_note.text, 0, 0, LOWORD(l), HIWORD(l), TRUE);
    if (message == WM_CLOSE) return 0;
    if (message == WM_COMMAND && window == g_note.window) {
        if (HIWORD(w) == EN_CHANGE && !g_note.changing) {
            send_changed(&g_note, IZ_NOTE_TEXT);
            restyle_note();
        }
        if (HIWORD(w) == EN_KILLFOCUS) iz_emit_at(IZ_NOTE_DONE, g_note.item, 0, 0, 0, "");
    }
    return DefWindowProcW(window, message, w, l);
}

void iz_note_follow(void) {
    if (!g_note.window) return;
    RECT board = iz_board_area(), visible;
    int left = board.left + px(g_note_box[0]), top = board.top + px(g_note_box[1]), w = px(g_note_box[2]), h = px(g_note_box[3]);
    RECT mine = {left, top, left + w, top + h};
    HRGN shape = NULL;
    if (IntersectRect(&visible, &mine, &board) && !EqualRect(&visible, &mine)) shape = CreateRectRgn(visible.left - left, visible.top - top, visible.right - left, visible.bottom - top);
    SetWindowRgn(g_note.window, shape, TRUE);
    SetWindowPos(g_note.window, NULL, left, top, w, h, SWP_NOACTIVATE | SWP_NOZORDER | SWP_NOOWNERZORDER | SWP_SHOWWINDOW);
}

void iz_note_place(double x, double y, double w, double h, double zoom) {
    if (!g_note.window) return;
    bool fresh = !IsWindowVisible(g_note.window), same = g_note_box[0] == x && g_note_box[1] == y && g_note_box[2] == w && g_note_box[3] == h;
    memcpy(g_note_box, (double[4]){x, y, w, h}, sizeof(g_note_box));
    if (fresh || !same) iz_note_follow();
    if (fabs(g_note_zoom - zoom) > 0.0001) {
        g_note_zoom = zoom;
        restyle_note();
    }
    if (!fresh) return;
    SetForegroundWindow(g_note.window);
    SetFocus(g_note.text);
}

void iz_note_close(void) {
    if (!g_note.window) return;
    HWND window = g_note.window;
    bool held = GetFocus() == g_note.text;
    g_note = (Editor){0};
    if (held) iz_focus_board();
    DestroyWindow(window);
}

void iz_note_open(uint64_t item, const uint8_t *text, size_t len, uint64_t ink, uint64_t paper) {
    iz_note_close();
    HWND window = iz_owned_window(L"infinitZoomNote", hold_note, WS_EX_TOOLWINDOW, WS_POPUP | WS_CLIPCHILDREN, NULL);
    char *words = iz_text(text, len);
    g_note_zoom = 1;
    g_note_ink = (uint32_t)ink;
    g_note.item = item;
    g_note.text = new_edit(window, EDITS_NOTE, ES_AUTOVSCROLL, (uint32_t)paper);
    g_note.window = window;
    SendMessageW(g_note.text, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, 0);
    fill(&g_note, words);
    restyle_note();
    SendMessageW(g_note.text, EM_EMPTYUNDOBUFFER, 0, 0);
    SendMessageW(g_note.text, EM_SETSEL, (WPARAM)-1, -1);
    free(words);
}

static void fit_edit(HWND edit, LPARAM size, int across, int down) {
    int w = LOWORD(size), h = HIWORD(size);
    RECT inner = {px(across), px(down), w - px(across) / 2, h};
    MoveWindow(edit, 0, 0, w, h, TRUE);
    SendMessageW(edit, EM_SETRECT, 0, (LPARAM)&inner);
}

static LRESULT CALLBACK hold_script(HWND window, UINT message, WPARAM w, LPARAM l) {
    if (message == WM_SIZE && g_script.text) fit_edit(g_script.text, l, 16, 12);
    if (message == WM_SETFOCUS && g_script.text) SetFocus(g_script.text);
    if (message == WM_COMMAND && HIWORD(w) == EN_CHANGE && g_script.item) send_changed(&g_script, IZ_SCRIPT);
    if (message == WM_CLOSE) return 0;
    return DefWindowProcW(window, message, w, l);
}

void iz_script_show(uint64_t item, const uint8_t *title, size_t title_len, const uint8_t *text, size_t len) {
    if (!g_script.window) {
        g_script.window = side_panel(L"editorScript", hold_script, WS_CAPTION | WS_THICKFRAME, 520, 190);
        g_script.text = new_edit(g_script.window, EDITS_SCRIPT, WS_VSCROLL, EDITOR_COLOR);
        face_edit(g_script.text, IZ_BODY_FACE, 22);
        RECT room = iz_screen_area(iz_board(), true), mine, inner;
        GetWindowRect(g_script.window, &mine);
        SetWindowPos(g_script.window, NULL, (room.left + room.right - (mine.right - mine.left)) / 2, room.top + px(70), 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
        GetClientRect(g_script.window, &inner);
        fit_edit(g_script.text, MAKELPARAM(inner.right, inner.bottom), 16, 12);
    }
    char *name = iz_text(title, title_len), *words = iz_text(text, len);
    char *full = item ? iz_format("Script for %s (only you see this)", name) : strdup("Fly to a card to see its script");
    g_script.item = item;
    title_window(g_script.window, full);
    SendMessageW(g_script.text, EM_SETREADONLY, item == 0, 0);
    fill(&g_script, words);
    face_edit(g_script.text, IZ_BODY_FACE, 22);
    SendMessageW(g_script.text, EM_SETSEL, 0, 0);
    SendMessageW(g_script.text, EM_SCROLLCARET, 0, 0);
    ShowWindow(g_script.window, SW_SHOWNA);
    free(name);
    free(words);
    free(full);
}

void iz_script_hide(void) {
    if (g_script.window) ShowWindow(g_script.window, SW_HIDE);
}

static LRESULT CALLBACK hold_source(HWND window, UINT message, WPARAM w, LPARAM l) {
    if (message == WM_SIZE && g_source.text) fit_edit(g_source.text, l, 12, 12);
    if (message == WM_SETFOCUS && g_source.text) SetFocus(g_source.text);
    if (message == WM_COMMAND && HIWORD(w) == EN_CHANGE) send_changed(&g_source, IZ_SOURCE);
    if (message == WM_CLOSE) {
        iz_emit_at(IZ_SOURCE_DONE, g_source.item, 0, 0, 0, "");
        return 0;
    }
    return DefWindowProcW(window, message, w, l);
}

static void make_source(void) {
    g_source.window = side_panel(L"editorSource", hold_source, WS_CAPTION | WS_SYSMENU | WS_THICKFRAME, 520, 560);
    g_source.text = new_edit(g_source.window, EDITS_SOURCE, WS_VSCROLL, EDITOR_COLOR);
    face_edit(g_source.text, L"Consolas", 14);
    RECT room = iz_screen_area(iz_board(), true), board, mine, inner;
    GetWindowRect(iz_board(), &board);
    GetWindowRect(g_source.window, &mine);
    int w = mine.right - mine.left, h = mine.bottom - mine.top, gap = px(12);
    bool beside = room.right - board.right >= w + gap && board.left - room.left < w + gap;
    int left = beside ? board.right + gap : max(room.left + gap, min(board.left - w - gap, room.right - w - gap));
    SetWindowPos(g_source.window, NULL, left, max(room.top, (room.top + room.bottom - h) / 2), 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
    GetClientRect(g_source.window, &inner);
    fit_edit(g_source.text, MAKELPARAM(inner.right, inner.bottom), 12, 12);
}

static uint64_t source_edge(void) {
    RECT board = iz_board_area(), panel, both;
    GetWindowRect(g_source.window, &panel);
    if (!IntersectRect(&both, &board, &panel) || panel.left + panel.right > board.left + board.right) return 0;
    return (uint64_t)fmax(0, (panel.right - board.left) / iz_scale());
}

uint64_t iz_source_show(uint64_t item, const uint8_t *title, size_t title_len, const uint8_t *text, size_t len) {
    if (!g_source.window) make_source();
    char *name = iz_text(title, title_len), *words = iz_text(text, len), *full = iz_format("%s (only you see this)", name);
    bool fresh = g_source.item != item || !IsWindowVisible(g_source.window);
    g_source.item = item;
    title_window(g_source.window, full);
    fill(&g_source, words);
    free(name);
    free(words);
    free(full);
    if (!fresh) return source_edge();
    SendMessageW(g_source.text, EM_EMPTYUNDOBUFFER, 0, 0);
    SendMessageW(g_source.text, EM_SETSEL, 0, 0);
    SendMessageW(g_source.text, EM_SCROLLCARET, 0, 0);
    ShowWindow(g_source.window, SW_SHOW);
    SetForegroundWindow(g_source.window);
    SetFocus(g_source.text);
    return source_edge();
}

static void hide_panel(HWND window) {
    if (!window || !IsWindowVisible(window)) return;
    bool held = window == GetFocus() || IsChild(window, GetFocus());
    if (held) iz_focus_board();
    ShowWindow(window, SW_HIDE);
}

void iz_source_hide(void) { hide_panel(g_source.window); }

static char *next_part(char **rest, char mark) {
    char *part = *rest;
    if (!part) return NULL;
    char *end = strchr(part, mark);
    if (end) *end++ = 0;
    *rest = end;
    return part;
}

static size_t split_row(char *row, char *parts[7]) {
    size_t count = 0;
    static char nothing[1];
    for (size_t i = 0; i < 7; i++) parts[i] = nothing;
    while (row && count < 7) parts[count++] = next_part(&row, '\t');
    return count;
}

static void show_menu(void *with) {
    char *text = with, *rest = text, *row, *part[7];
    HMENU top = CreatePopupMenu(), into = top;
    while ((row = next_part(&rest, '\n'))) {
        size_t count = split_row(row, part);
        if (strcmp(part[0], "line") == 0) {
            AppendMenuW(into, MF_SEPARATOR, 0, NULL);
        } else if (strcmp(part[0], "open") == 0) {
            HMENU inner = CreatePopupMenu();
            wchar_t *label = iz_wide(part[1]);
            AppendMenuW(top, MF_POPUP, (UINT_PTR)inner, label);
            free(label);
            into = inner;
        } else if (strcmp(part[0], "close") == 0) {
            into = top;
        } else if (count >= 3) {
            char *upper = _strupr(strdup(part[4]));
            bool shifted = part[4][0] && !part[4][1] && part[4][0] >= 'A' && part[4][0] <= 'Z';
            char *line = part[4][0] ? iz_format("%s\t%s%s", part[2], shifted ? "Shift+" : "", upper) : strdup(part[2]);
            wchar_t *label = iz_wide(line);
            AppendMenuW(into, MF_STRING | (atoi(part[3]) ? MF_CHECKED : 0u), (UINT_PTR)atoi(part[1]), label);
            free(label);
            free(line);
            free(upper);
        }
    }
    POINT at;
    GetCursorPos(&at);
    SetForegroundWindow(iz_board());
    UINT chosen = (UINT)TrackPopupMenuEx(top, TPM_RETURNCMD | TPM_NONOTIFY | TPM_RIGHTBUTTON, at.x, at.y, iz_board(), NULL);
    PostMessageW(iz_board(), WM_NULL, 0, 0);
    if (chosen) iz_emit_at(IZ_CHOSEN, chosen, 0, 0, 0, "");
    DestroyMenu(top);
    free(text);
}

void iz_menu(const uint8_t *text, size_t len) { iz_on_main(show_menu, iz_text(text, len)); }

static Control *control_of(HWND window) {
    for (size_t i = 0; i < g_row_count; i++) {
        if (g_rows[i].window == window) return &g_rows[i];
    }
    return NULL;
}

static LRESULT CALLBACK watch_control(HWND window, UINT message, WPARAM w, LPARAM l, UINT_PTR id, DWORD_PTR with) {
    (void)with;
    HWND panel = GetParent(window);
    if (message == WM_GETDLGCODE) return DefSubclassProc(window, message, w, l) | DLGC_WANTTAB;
    if (message == WM_KEYDOWN && w == VK_TAB) {
        SetFocus(GetNextDlgTabItem(panel, window, GetKeyState(VK_SHIFT) < 0));
        return 0;
    }
    if (message == WM_KEYDOWN && w == VK_ESCAPE) {
        iz_focus_board();
        if (panel == g_controls) SendMessageW(panel, WM_CLOSE, 0, 0);
        return 0;
    }
    if (message == WM_CHAR && (w == VK_TAB || w == VK_ESCAPE)) return 0;
    if (message == WM_NCDESTROY) RemoveWindowSubclass(window, watch_control, id);
    return DefSubclassProc(window, message, w, l);
}

static HWND add_child(HWND panel, const wchar_t *kind, const char *text, DWORD style, HFONT font, RECT at, uint64_t code) {
    wchar_t *label = iz_wide(text);
    HWND child = CreateWindowExW(0, kind, label, WS_CHILD | WS_VISIBLE | style, px(at.left), px(at.top), px(at.right), px(at.bottom), panel, (HMENU)(UINT_PTR)code, iz_module(), NULL);
    free(label);
    SendMessageW(child, WM_SETFONT, (WPARAM)font, TRUE);
    if (style & WS_TABSTOP) SetWindowSubclass(child, watch_control, 1, 0);
    return child;
}

static void keep_control(HWND window, uint64_t code, double low, double high) {
    if (g_row_count < MOST_CONTROLS) g_rows[g_row_count++] = (Control){.window = window, .code = code, .low = low, .high = high};
}

static void draw_button(const DRAWITEMSTRUCT *draw, bool accent, bool red) {
    wchar_t label[128];
    RECT room = draw->rcItem;
    bool pressed = draw->itemState & ODS_SELECTED, off = draw->itemState & ODS_DISABLED;
    uint32_t back = accent ? ACCENT : red ? RECORD_RED : OFF_CHOICE, ink = accent ? ACCENT_INK : TEXT_COLOR;
    if (red) ink = 0x1B0906;
    HBRUSH fill_brush = CreateSolidBrush(tint(back));
    HPEN edge = CreatePen(PS_SOLID, 1, tint(pressed ? TEXT_COLOR : back));
    FillRect(draw->hDC, &room, g_panel_brush);
    HGDIOBJ brush = SelectObject(draw->hDC, fill_brush), pen = SelectObject(draw->hDC, edge);
    RoundRect(draw->hDC, room.left, room.top, room.right, room.bottom, px(14), px(14));
    GetWindowTextW(draw->hwndItem, label, 128);
    HGDIOBJ font = SelectObject(draw->hDC, (HFONT)SendMessageW(draw->hwndItem, WM_GETFONT, 0, 0));
    SetBkMode(draw->hDC, TRANSPARENT);
    SetTextColor(draw->hDC, tint(off ? 0x8A8A8A : ink));
    DrawTextW(draw->hDC, label, -1, &room, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    if (draw->itemState & ODS_FOCUS) {
        InflateRect(&room, -px(3), -px(3));
        DrawFocusRect(draw->hDC, &room);
    }
    SelectObject(draw->hDC, font);
    SelectObject(draw->hDC, pen);
    SelectObject(draw->hDC, brush);
    DeleteObject(edge);
    DeleteObject(fill_brush);
}

static LRESULT paint_label(HDC sheet) {
    SetTextColor(sheet, tint(TEXT_COLOR));
    SetBkColor(sheet, tint(PANEL_COLOR));
    return (LRESULT)g_panel_brush;
}

static LRESULT CALLBACK hold_controls(HWND window, UINT message, WPARAM w, LPARAM l) {
    if (message == WM_CLOSE) {
        iz_emit_at(IZ_CHOSEN, PANEL_CLOSED, 0, 0, 0, "");
        return 0;
    }
    if (message == WM_CTLCOLORSTATIC || message == WM_CTLCOLORBTN) return paint_label((HDC)w);
    if (message == WM_DRAWITEM) {
        const DRAWITEMSTRUCT *draw = (const DRAWITEMSTRUCT *)l;
        Control *control = control_of(draw->hwndItem);
        draw_button(draw, control && control->accent, false);
        return TRUE;
    }
    if (message == WM_HSCROLL && l) {
        Control *control = control_of((HWND)l);
        double part = (double)SendMessageW((HWND)l, TBM_GETPOS, 0, 0) / SLIDER_STEPS;
        if (control) iz_emit_at(IZ_CHOSEN, control->code, 0, 0, control->low + part * (control->high - control->low), "");
        return 0;
    }
    if (message == WM_COMMAND && HIWORD(w) == BN_CLICKED && l) {
        Control *control = control_of((HWND)l);
        if (control) iz_emit_at(IZ_CHOSEN, control->code, 0, 0, !control->on, "");
        return 0;
    }
    if (message == WM_DPICHANGED) {
        free(g_plan);
        g_plan = NULL;
    }
    return DefWindowProcW(window, message, w, l);
}

typedef struct {
    double depth;
    int column;
} Flow;

static void finish_choices(Flow *flow) {
    if (flow->column) flow->depth += ROW + 4;
    flow->column = 0;
}

static void add_row(Flow *flow, char *part[7]) {
    LONG inner = PANEL_WIDTH - PAD * 2, top;
    uint64_t code = strtoull(part[1], NULL, 10);
    if (strcmp(part[0], "choice") == 0) {
        LONG wide = (inner - 18) / 4;
        RECT at = {PAD + flow->column * (wide + 6), (LONG)flow->depth, wide, ROW};
        keep_control(add_child(g_controls, L"BUTTON", part[2], BS_OWNERDRAW | WS_TABSTOP, g_small, at, code), code, 0, 0);
        if (++flow->column == 4) finish_choices(flow);
        return;
    }
    finish_choices(flow);
    top = (LONG)flow->depth;
    if (strcmp(part[0], "head") == 0) {
        add_child(g_controls, L"STATIC", part[1], SS_NOPREFIX, g_title, (RECT){PAD, top + 8, inner, 24}, 0);
        flow->depth += 8 + HEAD - 4;
    } else if (strcmp(part[0], "slider") == 0) {
        add_child(g_controls, L"STATIC", part[2], SS_NOPREFIX, g_small, (RECT){PAD, top + 5, 116, 18}, 0);
        HWND slider = add_child(g_controls, TRACKBAR_CLASSW, part[2], TBS_HORZ | TBS_NOTICKS | WS_TABSTOP, g_small, (RECT){PAD + 116, top + 2, inner - 116, 24}, code);
        SendMessageW(slider, TBM_SETRANGE, FALSE, MAKELPARAM(0, SLIDER_STEPS));
        SendMessageW(slider, TBM_SETPAGESIZE, 0, SLIDER_STEPS / 10);
        SendMessageW(slider, TBM_SETLINESIZE, 0, SLIDER_STEPS / 100);
        keep_control(slider, code, atof(part[3]), atof(part[4]));
        flow->depth += ROW;
    } else if (strcmp(part[0], "switch") == 0) {
        HWND toggle = add_child(g_controls, L"BUTTON", part[2], BS_CHECKBOX | BS_RIGHTBUTTON | WS_TABSTOP, g_small, (RECT){PAD, top + 2, inner, 24}, code);
        SetWindowTheme(toggle, L"", L"");
        keep_control(toggle, code, 0, 1);
        flow->depth += ROW;
    } else if (strcmp(part[0], "button") == 0) {
        keep_control(add_child(g_controls, L"BUTTON", part[2], BS_OWNERDRAW | WS_TABSTOP, g_small, (RECT){PAD, top + 10, inner, 30}, code), code, 0, 0);
        flow->depth += 40;
    }
}

static void set_row(char *part[7]) {
    uint64_t code = strtoull(part[1], NULL, 10);
    for (size_t i = 0; i < g_row_count; i++) {
        Control *control = &g_rows[i];
        if (control->code != code) continue;
        if (strcmp(part[0], "slider") == 0) {
            LRESULT at = lround((atof(part[5]) - control->low) / (control->high - control->low) * SLIDER_STEPS);
            if (SendMessageW(control->window, TBM_GETPOS, 0, 0) != at) SendMessageW(control->window, TBM_SETPOS, TRUE, at);
            EnableWindow(control->window, atoi(part[6]) != 0);
        } else if (strcmp(part[0], "switch") == 0) {
            control->on = atoi(part[3]) != 0;
            SendMessageW(control->window, BM_SETCHECK, control->on ? BST_CHECKED : BST_UNCHECKED, 0);
        } else if (strcmp(part[0], "choice") == 0 && control->accent != (atoi(part[3]) != 0)) {
            control->accent = !control->accent;
            InvalidateRect(control->window, NULL, TRUE);
        }
        return;
    }
}

static void each_row(const char *text, void (*act)(void *, char **), void *with) {
    char *copy = strdup(text), *rest = copy, *row, *part[7];
    while ((row = next_part(&rest, '\n'))) {
        if (*row) {
            split_row(row, part);
            act(with, part);
        }
    }
    free(copy);
}

static void note_plan(void *with, char **part) {
    iz_add_text(with, part[0]);
    iz_add_text(with, " ");
    iz_add_text(with, part[1]);
    iz_add_text(with, ",");
}

static void lay_row(void *with, char **part) { add_row(with, part); }

static void dress_row(void *with, char **part) {
    (void)with;
    if (strcmp(part[0], "head") != 0) set_row(part);
}

static BOOL CALLBACK drop_child(HWND child, LPARAM with) {
    (void)with;
    DestroyWindow(child);
    return TRUE;
}

static void size_controls(double depth, bool opening) {
    RECT frame = {0, 0, px(PANEL_WIDTH), px(depth + PAD)}, now, room = iz_screen_area(iz_board(), true);
    AdjustWindowRectExForDpi(&frame, (DWORD)GetWindowLongW(g_controls, GWL_STYLE), FALSE, WS_EX_TOOLWINDOW, GetDpiForWindow(iz_board()));
    GetWindowRect(g_controls, &now);
    int w = frame.right - frame.left, h = frame.bottom - frame.top, left = now.left, top = now.top;
    if (opening) {
        RECT board = iz_board_area();
        IZRect camera = iz_camera_place();
        double middle = board.left + (camera.x + camera.w / 2) * iz_scale();
        left = middle > (room.left + room.right) / 2.0 ? room.left + px(24) : room.right - w - px(24);
        top = max(room.top, (room.top + room.bottom - h) / 2);
    }
    SetWindowPos(g_controls, NULL, left, top, w, h, SWP_NOZORDER | SWP_NOACTIVATE);
}

void iz_controls_show(const uint8_t *text, size_t len) {
    static double depth;
    if (!g_controls) {
        g_controls = side_panel(L"panelControls", hold_controls, WS_CAPTION | WS_SYSMENU, PANEL_WIDTH, 100);
        SetWindowTextW(g_controls, L"Camera");
    }
    char *rows = iz_text(text, len);
    bool opening = !IsWindowVisible(g_controls);
    IZString plan = {0};
    iz_add_text(&plan, "");
    each_row(rows, note_plan, &plan);
    if (!g_plan || strcmp(g_plan, plan.bytes) != 0) {
        EnumChildWindows(g_controls, drop_child, 0);
        g_row_count = 0;
        replace_font(&g_small, false, 13);
        replace_font(&g_title, true, 17);
        Flow flow = {0};
        each_row(rows, lay_row, &flow);
        finish_choices(&flow);
        depth = flow.depth;
        size_controls(depth, opening);
        free(g_plan);
        g_plan = plan.bytes;
    } else {
        free(plan.bytes);
        if (opening) size_controls(depth, true);
    }
    each_row(rows, dress_row, NULL);
    if (opening) ShowWindow(g_controls, SW_SHOWNA);
    free(rows);
}

void iz_controls_hide(void) { hide_panel(g_controls); }

static LRESULT CALLBACK hold_bar(HWND window, UINT message, WPARAM w, LPARAM l) {
    if (message == WM_CLOSE) return 0;
    if (message == WM_MOUSEACTIVATE) return MA_NOACTIVATE;
    if (message == WM_NCHITTEST) {
        LRESULT at = DefWindowProcW(window, message, w, l);
        return at == HTCLIENT ? HTCAPTION : at;
    }
    if (message == WM_CTLCOLORSTATIC) return paint_label((HDC)w);
    if (message == WM_DRAWITEM) {
        const DRAWITEMSTRUCT *draw = (const DRAWITEMSTRUCT *)l;
        draw_button(draw, false, draw->CtlID == BAR_STOP);
        return TRUE;
    }
    if (message == WM_COMMAND && HIWORD(w) == BN_CLICKED) {
        if (LOWORD(w) == BAR_PAUSE) iz_reel_toggle();
        if (LOWORD(w) == BAR_RETAKE) iz_emit_at(IZ_RETAKE, 0, 0, 0, 0, "");
        if (LOWORD(w) == BAR_STOP) iz_emit_at(IZ_STOP_ASKED, 0, 0, 0, 0, "");
        return 0;
    }
    if (message == WM_PAINT) {
        PAINTSTRUCT paint;
        HDC sheet = BeginPaint(window, &paint);
        HBRUSH red = CreateSolidBrush(tint(RECORD_RED));
        HGDIOBJ brush = SelectObject(sheet, red), pen = SelectObject(sheet, GetStockObject(NULL_PEN));
        Ellipse(sheet, px(16), px(18), px(26), px(28));
        SelectObject(sheet, pen);
        SelectObject(sheet, brush);
        DeleteObject(red);
        EndPaint(window, &paint);
        return 0;
    }
    return DefWindowProcW(window, message, w, l);
}

static void add_tip(HWND over, const wchar_t *text) {
    TTTOOLINFOW tip = {.cbSize = sizeof(tip), .uFlags = TTF_IDISHWND | TTF_SUBCLASS, .hwnd = g_bar, .uId = (UINT_PTR)over, .lpszText = (wchar_t *)text};
    SendMessageW(g_tips, TTM_ADDTOOLW, 0, (LPARAM)&tip);
}

void iz_bar_show(void) {
    RECT room = iz_screen_area(iz_board(), true);
    int w = px(370), h = px(46);
    g_bar = side_panel(L"panelRecorder", hold_bar, 0, 370, 46);
    replace_font(&g_bar_font, false, 14);
    add_child(g_bar, L"STATIC", "", SS_NOPREFIX, g_bar_font, (RECT){34, 13, 98, 20}, BAR_CLOCK);
    HWND pause = add_child(g_bar, L"BUTTON", "Pause", BS_OWNERDRAW, g_bar_font, (RECT){134, 8, 80, 30}, BAR_PAUSE);
    HWND retake = add_child(g_bar, L"BUTTON", "Retake", BS_OWNERDRAW, g_bar_font, (RECT){217, 8, 80, 30}, BAR_RETAKE);
    add_child(g_bar, L"BUTTON", "Stop", BS_OWNERDRAW, g_bar_font, (RECT){300, 8, 62, 30}, BAR_STOP);
    g_tips = CreateWindowExW(WS_EX_TOPMOST, TOOLTIPS_CLASSW, NULL, WS_POPUP | TTS_NOPREFIX, 0, 0, 0, 0, g_bar, NULL, iz_module(), NULL);
    SetWindowDisplayAffinity(g_tips, WDA_EXCLUDEFROMCAPTURE);
    add_tip(pause, L"Pause or resume (K)");
    add_tip(retake, L"Record this card again (J)");
    SetWindowRgn(g_bar, CreateRoundRectRgn(0, 0, w + 1, h + 1, px(24), px(24)), FALSE);
    SetWindowPos(g_bar, HWND_TOPMOST, (room.left + room.right - w) / 2, room.top + px(12), w, h, SWP_NOACTIVATE | SWP_SHOWWINDOW);
}

void iz_bar_dress(const char *clock, bool paused, bool pausable) {
    if (!g_bar) return;
    title_window(GetDlgItem(g_bar, BAR_CLOCK), clock);
    HWND pause = GetDlgItem(g_bar, BAR_PAUSE);
    SetWindowTextW(pause, paused ? L"Resume" : L"Pause");
    EnableWindow(pause, pausable);
    EnableWindow(GetDlgItem(g_bar, BAR_RETAKE), pausable);
    InvalidateRect(pause, NULL, FALSE);
}

void iz_bar_hide(void) {
    if (g_bar) DestroyWindow(g_bar);
    g_bar = NULL;
    g_tips = NULL;
}

void iz_panels_open(void) {
    LoadLibraryW(L"Msftedit.dll");
    g_panel_brush = CreateSolidBrush(tint(PANEL_COLOR));
    g_editor_brush = CreateSolidBrush(tint(EDITOR_COLOR));
}

enum { GUIDE_WIDTH = 300, GUIDE_HEIGHT = 460, GUIDE_HEAD = 62, GUIDE_FOOT = 48, GUIDE_ROW = 32, GUIDE_BUTTONS = 4 };

typedef struct {
    uint64_t item;
    wchar_t *name;
    int state, level;
} Stop;

static struct {
    HWND window, title, place, list, buttons[GUIDE_BUTTONS];
    HFONT head, section, body, fine;
    Stop *stops;
    int count, filled, here;
    bool on[GUIDE_BUTTONS];
    char *plan;
} g_guide = {.here = -1};

static void lay_guide(void) {
    RECT room;
    GetClientRect(g_guide.window, &room);
    int pad = px(12), gap = px(6), third = (room.right - pad * 2 - gap * 2) / GUIDE_BUTTONS;
    MoveWindow(g_guide.title, pad, px(8), room.right - pad * 2, px(28), TRUE);
    MoveWindow(g_guide.place, pad, px(36), room.right - pad * 2, px(20), TRUE);
    MoveWindow(g_guide.list, px(8), px(GUIDE_HEAD), room.right - px(16), max(0, room.bottom - px(GUIDE_HEAD + GUIDE_FOOT)), TRUE);
    for (int i = 0; i < GUIDE_BUTTONS; i++) MoveWindow(g_guide.buttons[i], pad + i * (third + gap), room.bottom - px(38), third, px(28), TRUE);
}

static void draw_stop(const DRAWITEMSTRUCT *draw) {
    if (draw->itemID >= (UINT)g_guide.count) return;
    const Stop *stop = &g_guide.stops[draw->itemID];
    RECT room = draw->rcItem;
    FillRect(draw->hDC, &room, g_panel_brush);
    if (stop->state == 1) {
        HBRUSH fill_brush = CreateSolidBrush(tint(ACCENT));
        HGDIOBJ brush = SelectObject(draw->hDC, fill_brush), pen = SelectObject(draw->hDC, GetStockObject(NULL_PEN));
        RoundRect(draw->hDC, room.left, room.top, room.right, room.bottom - px(1), px(14), px(14));
        SelectObject(draw->hDC, pen);
        SelectObject(draw->hDC, brush);
        DeleteObject(fill_brush);
    }
    room.left += px(stop->level == 2 ? 24 : 10);
    room.right -= px(8);
    HGDIOBJ font = SelectObject(draw->hDC, stop->level == 0 ? g_guide.section : g_guide.body);
    SetBkMode(draw->hDC, TRANSPARENT);
    SetTextColor(draw->hDC, tint(stop->state == 1 ? ACCENT_INK : stop->state == 2 ? 0x8C8C8C : TEXT_COLOR));
    DrawTextW(draw->hDC, stop->name, -1, &room, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
    SelectObject(draw->hDC, font);
}

static LRESULT CALLBACK watch_stops(HWND window, UINT message, WPARAM w, LPARAM l, UINT_PTR id, DWORD_PTR with) {
    (void)with;
    if (message == WM_LBUTTONDOWN || message == WM_LBUTTONDBLCLK) {
        LRESULT at = SendMessageW(window, LB_ITEMFROMPOINT, 0, l);
        RECT row = {0};
        POINT p = {GET_X_LPARAM(l), GET_Y_LPARAM(l)};
        SendMessageW(window, LB_GETITEMRECT, LOWORD(at), (LPARAM)&row);
        if (!HIWORD(at) && LOWORD(at) < g_guide.count && PtInRect(&row, p)) iz_emit_at(IZ_JUMP, g_guide.stops[LOWORD(at)].item, 0, 0, 0, "");
        return 0;
    }
    if (message == WM_NCDESTROY) RemoveWindowSubclass(window, watch_stops, id);
    return DefSubclassProc(window, message, w, l);
}

static LRESULT CALLBACK hold_guide(HWND window, UINT message, WPARAM w, LPARAM l) {
    if (message == WM_CLOSE) {
        iz_emit_at(IZ_CHOSEN, GUIDE_CLOSED, 0, 0, 0, "");
        return 0;
    }
    if (message == WM_MOUSEACTIVATE) return MA_NOACTIVATE;
    if (message == WM_NCHITTEST) {
        LRESULT at = DefWindowProcW(window, message, w, l);
        return at == HTCLIENT ? HTCAPTION : at;
    }
    if (message == WM_GETMINMAXINFO) {
        ((MINMAXINFO *)l)->ptMinTrackSize = (POINT){px(260), px(260)};
        return 0;
    }
    if (message == WM_SIZE && g_guide.list) lay_guide();
    if (message == WM_CTLCOLORSTATIC || message == WM_CTLCOLORLISTBOX) {
        LRESULT brush = paint_label((HDC)w);
        if ((HWND)l == g_guide.place) SetTextColor((HDC)w, tint(0xA3A3A3));
        return brush;
    }
    if (message == WM_DRAWITEM) {
        const DRAWITEMSTRUCT *draw = (const DRAWITEMSTRUCT *)l;
        if (draw->hwndItem == g_guide.list) draw_stop(draw);
        for (int i = 0; i < GUIDE_BUTTONS; i++) {
            if (draw->hwndItem == g_guide.buttons[i]) draw_button(draw, g_guide.on[i], false);
        }
        return TRUE;
    }
    if (message == WM_COMMAND && HIWORD(w) == BN_CLICKED && l && (HWND)l != g_guide.list) {
        iz_focus_board();
        iz_emit_at(IZ_CHOSEN, LOWORD(w), 0, 0, 0, "");
        return 0;
    }
    return DefWindowProcW(window, message, w, l);
}

static HWND guide_child(const wchar_t *kind, DWORD style, HFONT font) {
    HWND child = CreateWindowExW(0, kind, L"", WS_CHILD | WS_VISIBLE | style, 0, 0, 10, 10, g_guide.window, NULL, iz_module(), NULL);
    SendMessageW(child, WM_SETFONT, (WPARAM)font, TRUE);
    return child;
}

static void make_guide(void) {
    g_guide.window = side_panel(L"panelGuide", hold_guide, WS_CAPTION | WS_SYSMENU | WS_THICKFRAME, GUIDE_WIDTH, GUIDE_HEIGHT);
    title_window(g_guide.window, "Outline (only you see this)");
    replace_font(&g_guide.head, true, 18);
    replace_font(&g_guide.section, true, 14.5);
    replace_font(&g_guide.body, false, 14);
    replace_font(&g_guide.fine, false, 13);
    g_guide.title = guide_child(L"STATIC", SS_NOPREFIX | SS_ENDELLIPSIS, g_guide.head);
    g_guide.place = guide_child(L"STATIC", SS_NOPREFIX | SS_ENDELLIPSIS, g_guide.fine);
    g_guide.list = guide_child(L"LISTBOX", LBS_OWNERDRAWFIXED | LBS_NOINTEGRALHEIGHT | WS_VSCROLL, g_guide.body);
    SendMessageW(g_guide.list, LB_SETITEMHEIGHT, 0, px(GUIDE_ROW));
    SetWindowTheme(g_guide.list, L"DarkMode_Explorer", NULL);
    SetWindowSubclass(g_guide.list, watch_stops, 1, 0);
    for (int i = 0; i < GUIDE_BUTTONS; i++) g_guide.buttons[i] = guide_child(L"BUTTON", BS_OWNERDRAW, g_guide.fine);
    lay_guide();
    RECT room = iz_screen_area(iz_board(), true), mine;
    GetWindowRect(g_guide.window, &mine);
    SetWindowPos(g_guide.window, NULL, room.left + px(24), max(room.top, (room.top + room.bottom - (mine.bottom - mine.top)) / 2), 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
}

static void plan_stop(void *with, char **part) {
    if (strcmp(part[0], "stop") != 0) return;
    iz_add_text(with, part[1]);
    iz_add_text(with, " ");
    iz_add_text(with, part[2]);
    iz_add_text(with, "\n");
    g_guide.filled++;
}

static void keep_stop(void *with, char **part) {
    int *button = with;
    if (strcmp(part[0], "head") == 0) {
        title_window(g_guide.title, part[1]);
        title_window(g_guide.place, part[2]);
    } else if (strcmp(part[0], "stop") == 0 && g_guide.filled < g_guide.count) {
        Stop *stop = &g_guide.stops[g_guide.filled];
        if (!stop->name) stop->name = iz_wide(part[2]);
        stop->item = strtoull(part[1], NULL, 10);
        stop->state = atoi(part[3]);
        stop->level = atoi(part[4]);
        if (stop->state == 1) *(button + 1) = g_guide.filled;
        g_guide.filled++;
    } else if (strcmp(part[0], "button") == 0 && *button < GUIDE_BUTTONS) {
        HWND window = g_guide.buttons[*button];
        SetWindowLongPtrW(window, GWLP_ID, atoi(part[1]));
        title_window(window, part[2]);
        g_guide.on[*button] = atoi(part[3]) != 0;
        InvalidateRect(window, NULL, TRUE);
        ++*button;
    }
}

static void refill_stops(void) {
    for (int i = 0; i < g_guide.count; i++) free(g_guide.stops[i].name);
    free(g_guide.stops);
    g_guide.count = g_guide.filled;
    g_guide.stops = calloc((size_t)g_guide.count + 1, sizeof(Stop));
    g_guide.here = -1;
    SendMessageW(g_guide.list, LB_RESETCONTENT, 0, 0);
    for (int i = 0; i < g_guide.count; i++) SendMessageW(g_guide.list, LB_ADDSTRING, 0, 0);
}

static void bring_here(int here) {
    if (here == g_guide.here) return;
    g_guide.here = here;
    if (here < 0) return;
    RECT room;
    GetClientRect(g_guide.list, &room);
    int top = (int)SendMessageW(g_guide.list, LB_GETTOPINDEX, 0, 0), seen = max(1, room.bottom / px(GUIDE_ROW));
    if (here < top + 1 || here > top + seen - 3) SendMessageW(g_guide.list, LB_SETTOPINDEX, (WPARAM)max(0, here - seen / 2), 0);
}

void iz_guide_show(const uint8_t *text, size_t len) {
    if (!g_guide.window) make_guide();
    char *rows = iz_text(text, len);
    IZString plan = {0};
    int found[2] = {0, -1};
    iz_add_text(&plan, "");
    g_guide.filled = 0;
    each_row(rows, plan_stop, &plan);
    if (!g_guide.plan || strcmp(g_guide.plan, plan.bytes) != 0) {
        refill_stops();
        free(g_guide.plan);
        g_guide.plan = plan.bytes;
    } else {
        free(plan.bytes);
    }
    g_guide.filled = 0;
    each_row(rows, keep_stop, found);
    bring_here(found[1]);
    InvalidateRect(g_guide.list, NULL, TRUE);
    if (!IsWindowVisible(g_guide.window)) ShowWindow(g_guide.window, SW_SHOWNA);
    free(rows);
}

void iz_guide_hide(void) { hide_panel(g_guide.window); }
