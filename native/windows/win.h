#pragma once
#undef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#undef WINVER
#define WINVER 0x0A00
#undef NOMINMAX
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef COBJMACROS
#define COBJMACROS
#endif
#include <winsock2.h>
#include <windows.h>
#include <objidl.h>
#include "../shared/shared.h"

#ifndef max
#define max(a, b) ((a) > (b) ? (a) : (b))
#define min(a, b) ((a) < (b) ? (a) : (b))
#endif

#ifndef WDA_EXCLUDEFROMCAPTURE
#define WDA_EXCLUDEFROMCAPTURE 0x11
#endif

wchar_t *iz_wide(const char *text);
wchar_t *iz_wide_path(const char *path);
char *iz_narrow(const wchar_t *text);
char *iz_program_folder(void);
bool iz_is_folder(const char *path);

void iz_on_main(void (*work)(void *), void *with);
HINSTANCE iz_module(void);
HWND iz_board(void);
double iz_scale(void);
RECT iz_board_area(void);
RECT iz_screen_area(HWND near_window, bool work);
bool iz_board_is_full(void);
void iz_focus_board(void);
void iz_dark_title(HWND window);
HWND iz_owned_window(const wchar_t *name, WNDPROC respond, DWORD extra, DWORD style, HBRUSH back);
void iz_keep_below_overlay(WINDOWPOS *place);
void iz_overlay_refresh(void);
void iz_overlay_whole_screen(bool whole);
void iz_natives_follow(void);
void iz_pages_follow(void);
void iz_note_follow(void);
void iz_panels_open(void);
void iz_bar_show(void);
void iz_bar_dress(const char *clock, bool paused, bool pausable);
void iz_bar_hide(void);
HWND iz_live_page_window(void);
HWND iz_note_window(void);

HFONT iz_font_of(bool head, double pixels);
extern const wchar_t *const IZ_HEAD_FACE, *const IZ_BODY_FACE;
uint8_t *iz_decode_stream(IStream *from, size_t side, size_t *w, size_t *h);
bool iz_encode(const uint8_t *bgrx, int w, int h, int stride, const GUID *kind, double shrink, uint8_t **out, size_t *len);
bool iz_png_from_stream(IStream *from, const char *path);
bool iz_media_ready(void);
uint8_t *iz_video_still(const char *path, size_t side, size_t *w, size_t *h);
bool iz_video_size(const char *path, double *w, double *h);

void iz_runs_close(void);
