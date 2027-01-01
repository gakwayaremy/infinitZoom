#pragma once
#include <gdk/gdkx.h>
#include <gst/gst.h>
#include <gtk/gtk.h>
#include <gtk/gtkx.h>
#include <math.h>
#include "../shared/shared.h"

typedef struct {
    uint64_t item, token, flag;
    double x, y, w, h, zoom, extra;
    char *one, *two, *three;
} IZAsk;

void iz_ask(void (*work)(IZAsk *), IZAsk with);
uint64_t iz_ask_and_wait(uint64_t (*work)(IZAsk *), IZAsk with);
void iz_on_stage(void (*work)(void *), void *with);

GdkDisplay *iz_display(void);
Display *iz_x(void);
Window iz_board(void);
double iz_scale(void);
GdkRectangle iz_board_area(void);
GdkRectangle iz_screen_area(bool work);
void iz_focus_board(void);
bool iz_board_is_active(void);
void iz_pointer_in_board(double *x, double *y, bool *pressed);
void iz_send_paths(char **uris, double x, double y);

GtkWidget *iz_plug_new(void);
void iz_plug_place(GtkWidget *plug, IZRect r);
void iz_plug_show(GtkWidget *plug);
void iz_plug_park(GtkWidget *plug, double w, double h);
void iz_plug_raise(GtkWidget *plug);
void iz_plug_shape(GtkWidget *plug, const cairo_region_t *shape);
void iz_plug_focus(GtkWidget *plug);

GtkWidget *iz_panel_new(const char *title, int w, int h, bool closable);
void iz_dress(GtkWidget *widget, const char *css);
void iz_overlay_whole_screen(bool whole);
void iz_overlay_follow(void);

void iz_bar_show(void);
void iz_bar_dress(const char *clock, bool paused, bool pausable);
void iz_bar_hide(void);

uint8_t *iz_rgba_from_surface(cairo_surface_t *surface, int *w, int *h);
GdkPixbuf *iz_board_photo(double widest);
bool iz_session_is_wayland(void);
const char *iz_session_wayland_name(void);
GstElement *iz_player_new(const char *limits, GstElement **sink);
bool iz_has_element(const char *name);
void iz_runs_close(void);

bool iz_device_plugged(bool mic, const char *id);
