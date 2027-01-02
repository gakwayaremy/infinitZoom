#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

enum {
    IZ_PINCH = 1,
    IZ_FILES = 2,
    IZ_TEXT = 3,
    IZ_PIXELS = 4,
    IZ_PIXELS_FAILED = 5,
    IZ_PAGE_TITLE = 6,
    IZ_PAGE_LOADED = 7,
    IZ_NOTE_TEXT = 8,
    IZ_NOTE_DONE = 9,
    IZ_LEAVE = 10,
    IZ_STEP = 11,
    IZ_STORED = 12,
    IZ_FRAME = 13,
    IZ_PAGE_ADDRESS = 14,
    IZ_PAN = 15,
    IZ_SCRIPT = 16,
    IZ_RECORDING = 17,
    IZ_CAMERA_REFUSED = 18,
    IZ_CAMERA_NEXT = 19,
    IZ_ASKED = 20,
    IZ_SNAPSHOT = 21,
    IZ_WORDS = 22,
    IZ_RETAKE = 23,
    IZ_STOP_ASKED = 31,
    IZ_CHOSEN = 24,
    IZ_CAMERA_MENU = 25,
    IZ_SOURCE = 26,
    IZ_SOURCE_DONE = 27,
    IZ_RUN = 28,
    IZ_RAN = 29,
    IZ_JUMP = 30,
    IZ_CARD_DRAGGED = 32,
};

enum { TOOL_NONE = 0, TOOL_LASER = 1, TOOL_PEN = 2, TOOL_SPOTLIGHT = 3 };
enum { CAMERA_OFF = 0, CAMERA_CIRCLE = 1, CAMERA_SQUARE = 2, CAMERA_SIDE = 3, CAMERA_FULL = 4, CAMERA_CARD = 5 };
enum { REEL_CANCELLED = 0, REEL_STARTED = 1, REEL_SAVED = 2, REEL_PAUSED = 3, REEL_FAILED = -1 };
enum { PANEL_CLOSED = 62, GUIDE_CLOSED = 302 };

#define IZ_HEAD_SIZE 30.0
#define IZ_HEAD_LINE 38.0
#define IZ_BODY_SIZE 19.0
#define IZ_BODY_LINE 28.0
#define IZ_BULLET_WIDTH 24.0

typedef struct {
    double x, y, w, h;
} IZRect;

typedef struct {
    char *bytes;
    size_t len, room;
} IZString;

char *iz_text(const uint8_t *bytes, size_t len);
char *iz_format(const char *shape, ...) __attribute__((format(printf, 1, 2)));
void iz_add(IZString *s, const char *bytes, size_t len);
void iz_add_text(IZString *s, const char *text);
char *iz_json(const char *text);
char *iz_base64(const uint8_t *bytes, size_t len);
bool iz_starts(const char *text, const char *head);
uint64_t iz_hand_over(const char *text, uint8_t *out, size_t cap);

void iz_events_open(uint64_t host);
void iz_emit_at(uint64_t kind, uint64_t item, double x, double y, double a, const char *text);
void iz_publish_pixels(uint64_t token, uint8_t *rgba, size_t w, size_t h);
void iz_fail_pixels(uint64_t token);

typedef struct IZLock IZLock;
IZLock *iz_lock_new(void);
void iz_lock(IZLock *lock);
void iz_unlock(IZLock *lock);
double iz_now(void);
void iz_in_background(void (*work)(void *), void *with);
FILE *iz_open_file(const char *path, const char *mode);
bool iz_make_folders(const char *path);
bool iz_copy_file(const char *from, const char *to);
bool iz_is_file(const char *path);
bool iz_remove_file(const char *path);
char *iz_real_path(const char *path);
char *iz_font_folder(void);

char *iz_read_file(const char *path, size_t *len);
bool iz_write_file(const char *path, const char *text);
char *iz_folder_of(const char *path);
const char *iz_name_of(const char *path);
void iz_write_card(const char *file, const char *media, const char *source);
char *iz_media_of(const char *file);
char *iz_swap_script(const char *source);
char *iz_trouble_page(const char *why);
extern const char *const IZ_ARRIVE_SCRIPT;
char *iz_clean_name(const char *name);
char *iz_readable_output(const char *bytes, size_t len, const char *folder);

enum {
    GRADE_BRIGHTNESS,
    GRADE_CONTRAST,
    GRADE_WARMTH,
    GRADE_COLOR,
    GRADE_SMOOTH,
    GRADE_VIGNETTE,
    GRADE_BLUR,
    GRADE_ZOOM,
    GRADE_ACROSS,
    GRADE_UP,
    GRADE_SIZE,
    GRADE_CORNERS,
    GRADE_OUTLINE,
    GRADE_MIRROR,
    GRADE_CARD_PRIVATE,
    GRADE_COUNT
};

typedef struct {
    double v[GRADE_COUNT];
} IZGrade;

typedef struct {
    uint8_t *bytes;
    int w, h;
} IZImage;

void iz_grade(const uint8_t *bgrx, int w, int h, int stride, const IZGrade *grade, int out_w, int out_h, IZImage *out);

typedef struct {
    uint8_t *bytes;
    int w, h, stride;
    double scale, x, y;
    bool filmed;
} IZCanvas;

void iz_overlay_room(double w, double h, double scale, bool whole);
void iz_overlay_pointer(double x, double y);
void iz_overlay_pen_down(double x, double y);
void iz_overlay_pen_move(double x, double y);
void iz_overlay_pen_up(void);
bool iz_overlay_moves(void);
bool iz_overlay_needed(void);
uint64_t iz_overlay_tool(void);
void iz_overlay_paint(const IZCanvas *canvas);
uint64_t iz_overlay_turn(void);
bool iz_is_presenting(void);

uint64_t iz_camera_layout(void);
void iz_camera_frame(const uint8_t *bgrx, int w, int h, int stride);
void iz_camera_forget_frame(void);
IZRect iz_camera_place(void);
bool iz_camera_hit(double x, double y);
void iz_camera_drag(double dx, double dy);
void iz_camera_press(double x, double y);
uint64_t iz_camera_grip(double x, double y);
IZRect iz_camera_hole(void);
bool iz_overlay_hides_card(void);
void iz_overlay_inset(double x, double y);

void iz_overlay_changed(void);
void iz_camera_wanted(uint64_t layout);
// The picked camera or microphone, to be freed; NULL means the system's own.
char *iz_chosen_device(bool mic);

typedef struct {
    char *file;
    double keep;
    bool cut;
} IZPiece;

typedef struct {
    void (*show_bar)(void);
    void (*dress_bar)(const char *clock, bool paused, bool pausable);
    void (*hide_bar)(void);
    void (*timer)(int milliseconds);
    void (*roll)(const char *file);
    void (*hold)(void);
    void (*join)(const IZPiece *pieces, size_t count, const char *file);
    void (*close)(void);
} IZReelPort;

void iz_reel_begin(const IZReelPort *port, const char *file, bool live);
void iz_reel_tick(void);
void iz_reel_rolled(void);
void iz_reel_piece_closed(double seconds);
void iz_reel_joined(const char *problem);
void iz_reel_progress(double part);
void iz_reel_toggle(void);
void iz_reel_hold(void);
void iz_reel_resume(void);
void iz_reel_retake(double at);
void iz_reel_finish(void);
void iz_reel_fail(const char *why);
bool iz_reel_open(void);
double iz_reel_time(void);
