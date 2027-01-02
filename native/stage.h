#pragma once
#import <AppKit/AppKit.h>
#include <stdint.h>

enum {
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

NSWindow *iz_window(void);
NSString *iz_text(const uint8_t *bytes, size_t len);
void iz_emit_at(uint64_t kind, uint64_t item, double x, double y, double a, NSString *text);
void iz_focus_canvas(void);
void iz_put_above_pages(NSView *view);
NSFont *iz_font(BOOL head, double size);
NSPanel *iz_side_panel(NSRect frame, NSWindowStyleMask extra);
NSRect iz_camera_place(void);
BOOL iz_is_presenting(void);

@interface IZPiece : NSObject
@property(strong) NSURL *file;
@property double keep;
@end

void iz_join(NSArray<IZPiece *> *pieces, NSURL *out, void (^progress)(double part), void (^done)(NSString *problem));
