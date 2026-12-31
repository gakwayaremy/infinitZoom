#import <AVFoundation/AVFoundation.h>
#import <Accelerate/Accelerate.h>
#import <AppKit/AppKit.h>
#import <CoreText/CoreText.h>
#import <ImageIO/ImageIO.h>
#import <QuartzCore/QuartzCore.h>
#import <UniformTypeIdentifiers/UniformTypeIdentifiers.h>
#import <WebKit/WebKit.h>
#import <copyfile.h>
#import <pthread.h>
#import "stage.h"
#include "shared/term.h"
#ifdef __x86_64__
#import <Metal/Metal.h>
#include <dlfcn.h>

/* Intel Macs with two graphics chips hand out the separate one by default. The board's text and
   icons never reach it, and it runs hot, so answer with the chip that shares the Mac's memory.
   This definition is linked ahead of Metal's own, which is how the drawing library picks it up. */
id<MTLDevice> MTLCreateSystemDefaultDevice(void) {
    for (id<MTLDevice> device in MTLCopyAllDevices()) {
        if (device.hasUnifiedMemory && !device.removable) return device;
    }
    id<MTLDevice> (*systems)(void) = (id<MTLDevice> (*)(void))dlsym(RTLD_NEXT, "MTLCreateSystemDefaultDevice");
    return systems ? systems() : nil;
}
#endif

extern uint64_t blood_ui_post_event(uint64_t host, uint64_t kind, uint64_t mods, int64_t a, int64_t b);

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
};

static const uint64_t kWakeKind = 0x4101;
static const CGFloat kHeadSize = 30.0, kHeadLine = 38.0, kBodySize = 19.0, kBodyLine = 28.0;
static const double kBulletWidth = 24;

@interface IZEvent : NSObject
@property uint64_t kind, item;
@property double x, y, a;
@property(strong) NSData *text;
@end
@implementation IZEvent
@end

@interface IZPixels : NSObject
@property(strong) NSData *bytes;
@property size_t w, h;
@end
@implementation IZPixels
@end

@interface IZPage : NSObject
@property(strong) WKWebView *view;
@property(copy) NSString *source;
@property uint64_t used;
@property double scrolled;
@property NSUInteger drawn;
@property BOOL live, terminal;
@property IZTerm *term;
@end
@implementation IZPage
@end

@interface IZVideo : NSObject
@property(strong) AVPlayer *player;
@property(strong) AVPlayerItemVideoOutput *output;
@property(strong) id finished;
@property CVPixelBufferRef current, previous;
@property BOOL ended;
@property double from;
@end
@implementation IZVideo
- (void)dealloc {
    if (_current) CVPixelBufferRelease(_current);
    if (_previous) CVPixelBufferRelease(_previous);
}
@end

@class IZDelegate, IZDropView, IZNoteView;

static uint64_t g_host;
static NSWindow *__weak g_window;
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static NSMutableArray<IZEvent *> *g_events;
static NSMutableDictionary<NSNumber *, IZPixels *> *g_pixels;
static NSMutableDictionary<NSNumber *, IZPage *> *g_pages;
static NSMutableDictionary<NSNumber *, IZVideo *> *g_videos;
static IZDelegate *g_delegate;
static IZDropView *g_drop;
static IZNoteView *g_note;
static uint64_t g_note_item;
static BOOL g_presenting;
static uint64_t g_clock;
static CTFontDescriptorRef g_head_face, g_body_face;

static NSString *text_from(const uint8_t *bytes, size_t len) {
    NSString *s = [[NSString alloc] initWithBytes:bytes length:len encoding:NSUTF8StringEncoding];
    return s ?: @"";
}

static void emit_at(uint64_t kind, uint64_t item, double x, double y, double a, NSString *text) {
    IZEvent *e = [IZEvent new];
    e.kind = kind;
    e.item = item;
    e.x = x;
    e.y = y;
    e.a = a;
    e.text = [(text ?: @"") dataUsingEncoding:NSUTF8StringEncoding];
    pthread_mutex_lock(&g_lock);
    if (!g_events) g_events = [NSMutableArray new];
    IZEvent *last = g_events.lastObject;
    if (kind == IZ_PINCH && last.kind == IZ_PINCH) {
        last.a *= a;
    } else {
        [g_events addObject:e];
    }
    pthread_mutex_unlock(&g_lock);
    if (g_host) blood_ui_post_event(g_host, kWakeKind, 0, 0, 0);
}

static void emit(uint64_t kind, uint64_t item, NSString *text) { emit_at(kind, item, 0, 0, 0, text); }

uint64_t iz_next(uint64_t *kind, uint64_t *item, double *x, double *y, double *a, uint64_t *text_len) {
    pthread_mutex_lock(&g_lock);
    IZEvent *e = g_events.firstObject;
    pthread_mutex_unlock(&g_lock);
    if (!e) return 0;
    *kind = e.kind;
    *item = e.item;
    *x = e.x;
    *y = e.y;
    *a = e.a;
    *text_len = e.text.length;
    return 1;
}

uint64_t iz_take_text(uint8_t *out, size_t cap) {
    pthread_mutex_lock(&g_lock);
    IZEvent *e = g_events.firstObject;
    if (e) [g_events removeObjectAtIndex:0];
    pthread_mutex_unlock(&g_lock);
    if (!e || e.text.length > cap) return 0;
    memcpy(out, e.text.bytes, e.text.length);
    return e.text.length;
}

static NSPoint window_point(NSEvent *e) {
    NSView *root = g_window.contentView;
    NSPoint p = [root convertPoint:e.locationInWindow fromView:nil];
    if (!root.isFlipped) p.y = root.bounds.size.height - p.y;
    return p;
}

static NSRect root_rect(double x, double y, double w, double h) {
    NSView *root = g_window.contentView;
    if (root.isFlipped) return NSMakeRect(x, y, w, h);
    return NSMakeRect(x, root.bounds.size.height - y - h, w, h);
}

static NSView *canvas_view(void) {
    for (NSView *v in g_window.contentView.subviews) {
        if ([v.layer isKindOfClass:CAMetalLayer.class]) return v;
    }
    return g_window.contentView.subviews.firstObject;
}

static void focus_canvas(void) {
    NSView *canvas = canvas_view();
    if (canvas) [g_window makeFirstResponder:canvas];
}

static void send_files(NSArray<NSURL *> *urls, double x, double y) {
    NSMutableArray<NSString *> *paths = [NSMutableArray new];
    for (NSURL *u in urls) {
        if (u.isFileURL) [paths addObject:u.path];
    }
    if (paths.count) emit_at(IZ_FILES, 0, x, y, 0, [paths componentsJoinedByString:@"\n"]);
}

static bool send_pasteboard(NSPasteboard *board, double x, double y) {
    NSArray<NSURL *> *files = [board readObjectsForClasses:@[ NSURL.class ]
                                                   options:@{NSPasteboardURLReadingFileURLsOnlyKey : @YES}];
    if (files.count) {
        send_files(files, x, y);
        return true;
    }
    NSString *link = [board stringForType:NSPasteboardTypeURL];
    if (link.length) {
        emit_at(IZ_TEXT, 0, x, y, 0, link);
        return true;
    }
    NSImage *image = [[NSImage alloc] initWithPasteboard:board];
    if (image && image.size.width > 0) {
        NSBitmapImageRep *rep = [NSBitmapImageRep imageRepWithData:image.TIFFRepresentation];
        NSData *png = [rep representationUsingType:NSBitmapImageFileTypePNG properties:@{}];
        NSString *name = [NSString stringWithFormat:@"Pasted image %@.png", NSUUID.UUID.UUIDString];
        NSString *path = [NSTemporaryDirectory() stringByAppendingPathComponent:name];
        if ([png writeToFile:path atomically:YES]) {
            send_files(@[ [NSURL fileURLWithPath:path] ], x, y);
            return true;
        }
    }
    NSString *text = [board stringForType:NSPasteboardTypeString];
    if (text.length) {
        emit_at(IZ_TEXT, 0, x, y, 0, text);
        return true;
    }
    return false;
}

@interface IZDropView : NSView
@end
@implementation IZDropView
- (NSView *)hitTest:(NSPoint)point {
    return nil;
}
- (NSDragOperation)draggingEntered:(id<NSDraggingInfo>)info {
    return NSDragOperationCopy;
}
- (NSDragOperation)draggingUpdated:(id<NSDraggingInfo>)info {
    return NSDragOperationCopy;
}
- (BOOL)performDragOperation:(id<NSDraggingInfo>)info {
    NSPoint p = [self convertPoint:info.draggingLocation fromView:nil];
    return send_pasteboard(info.draggingPasteboard, p.x, self.isFlipped ? p.y : self.bounds.size.height - p.y);
}
@end

static IZPage *page_for_view(WKWebView *view, uint64_t *item) {
    for (NSNumber *key in g_pages) {
        if (g_pages[key].view == view) {
            *item = key.unsignedLongLongValue;
            return g_pages[key];
        }
    }
    return nil;
}

static NSString *terminal_page(void);

@interface IZDelegate : NSObject <WKNavigationDelegate, WKUIDelegate, NSTextViewDelegate>
@end
@implementation IZDelegate
- (void)observeValueForKeyPath:(NSString *)path ofObject:(id)view change:(NSDictionary *)change context:(void *)context {
    NSString *title = ((WKWebView *)view).title;
    if (!title.length) return;
    for (NSNumber *key in g_pages) {
        if (g_pages[key].view == view) emit(IZ_PAGE_TITLE, key.unsignedLongLongValue, title);
    }
}
- (void)webView:(WKWebView *)view didFinishNavigation:(WKNavigation *)navigation {
    uint64_t item = 0;
    IZPage *page = page_for_view(view, &item);
    if (!page) return;
    if (page.scrolled > 0) [view evaluateJavaScript:[NSString stringWithFormat:@"window.scrollTo(0,%f)", page.scrolled] completionHandler:nil];
    page.scrolled = 0;
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(1.2 * NSEC_PER_SEC)), dispatch_get_main_queue(), ^{
        uint64_t still = 0;
        if (page_for_view(view, &still)) emit(IZ_PAGE_LOADED, still, view.URL.absoluteString);
    });
}
- (void)webView:(WKWebView *)view didFailProvisionalNavigation:(WKNavigation *)navigation withError:(NSError *)error {
    if (error.code == NSURLErrorCancelled) return;
    NSString *text = [error.localizedDescription stringByReplacingOccurrencesOfString:@"<" withString:@"&lt;"];
    NSString *page = [NSString
        stringWithFormat:@"<body style='font:20px Figtree,system-ui;background:#f5f5f5;color:#1e1e1e;display:grid;"
                         @"place-items:center;height:100vh;margin:0'><div style='max-width:32em;padding:2em'>"
                         @"<h1 style='font:600 32px Playfair Display,serif'>This page didn't open</h1><p>%@</p>"
                         @"<p>Check the address and your connection, then press Reload.</p></div></body>",
                         text];
    [view loadHTMLString:page baseURL:nil];
}
- (void)webViewWebContentProcessDidTerminate:(WKWebView *)view {
    uint64_t item = 0;
    IZPage *page = page_for_view(view, &item);
    if (page.terminal) {
        IZTerm *term = page.term;
        iz_term_close(&term);
        page.term = term;
        [view loadHTMLString:terminal_page() baseURL:nil];
        return;
    }
    [view reload];
}
/* The terminal page is the only thing its view may show. */
- (void)webView:(WKWebView *)view
    decidePolicyForNavigationAction:(WKNavigationAction *)action
                    decisionHandler:(void (^)(WKNavigationActionPolicy))decide {
    uint64_t item = 0;
    BOOL kept = page_for_view(view, &item).terminal && ![action.request.URL.absoluteString isEqualToString:@"about:blank"];
    decide(kept ? WKNavigationActionPolicyCancel : WKNavigationActionPolicyAllow);
}
- (WKWebView *)webView:(WKWebView *)view
    createWebViewWithConfiguration:(WKWebViewConfiguration *)configuration
               forNavigationAction:(WKNavigationAction *)action
                    windowFeatures:(WKWindowFeatures *)features {
    if (action.request.URL) [view loadRequest:action.request];
    return nil;
}
- (void)textDidChange:(NSNotification *)note {
    NSTextView *view = note.object;
    emit(IZ_NOTE_TEXT, g_note_item, view.string);
}
- (void)textDidEndEditing:(NSNotification *)note {
    emit(IZ_NOTE_DONE, g_note_item, @"");
}
@end

static CTFontDescriptorRef face_at(NSString *path) {
    NSURL *url = [NSURL fileURLWithPath:path];
    CTFontManagerRegisterFontsForURL((__bridge CFURLRef)url, kCTFontManagerScopeProcess, NULL);
    NSArray *all = CFBridgingRelease(CTFontManagerCreateFontDescriptorsFromURL((__bridge CFURLRef)url));
    if (!all.count) return NULL;
    return (CTFontDescriptorRef)CFRetain((__bridge CTFontDescriptorRef)all[0]);
}

static NSFont *note_font(BOOL head, double size) {
    CTFontDescriptorRef face = head ? g_head_face : g_body_face;
    if (!face) return head ? [NSFont boldSystemFontOfSize:size] : [NSFont systemFontOfSize:size];
    return CFBridgingRelease(CTFontCreateWithFontDescriptor(face, size, NULL));
}

void iz_fonts(const uint8_t *head, size_t head_len, const uint8_t *body, size_t body_len) {
    if (g_head_face) return;
    g_head_face = face_at(text_from(head, head_len));
    g_body_face = face_at(text_from(body, body_len));
}

uint64_t iz_wrap(const uint8_t *text, size_t len, uint64_t head, double width, uint32_t *ends, size_t cap) {
    @autoreleasepool {
        NSString *s = text_from(text, len);
        if (!s.length || cap == 0) return 0;
        NSFont *font = note_font(head != 0, head ? kHeadSize : kBodySize);
        NSAttributedString *styled = [[NSAttributedString alloc] initWithString:s attributes:@{NSFontAttributeName : font}];
        CTTypesetterRef setter = CTTypesetterCreateWithAttributedString((__bridge CFAttributedStringRef)styled);
        CFIndex at = 0, total = (CFIndex)s.length;
        uint64_t count = 0, bytes = 0;
        while (at < total && count < cap) {
            CFIndex step = CTTypesetterSuggestLineBreak(setter, at, width);
            if (step <= 0) step = 1;
            bytes += [[s substringWithRange:NSMakeRange((NSUInteger)at, (NSUInteger)step)]
                lengthOfBytesUsingEncoding:NSUTF8StringEncoding];
            ends[count++] = (uint32_t)bytes;
            at += step;
        }
        CFRelease(setter);
        return count;
    }
}

static NSEvent *watch_event(NSEvent *e) {
    if (e.window != g_window || !g_window) return e;
    if (e.type == NSEventTypeMagnify) {
        NSPoint p = window_point(e);
        emit_at(IZ_PINCH, 0, p.x, p.y, 1.0 + e.magnification, @"");
        return nil;
    }
    if (e.type != NSEventTypeKeyDown) return e;
    NSResponder *first = g_window.firstResponder;
    BOOL in_page = NO, in_card = NO, in_terminal = NO;
    if ([first isKindOfClass:NSView.class]) {
        for (NSNumber *key in g_pages) {
            IZPage *page = g_pages[key];
            if (!page.live || ![(NSView *)first isDescendantOf:page.view]) continue;
            in_page = YES;
            in_card = page.source != nil;
            in_terminal = page.terminal;
        }
    }
    BOOL in_note = g_note != nil && first == (NSResponder *)g_note;
    if (!in_page && !in_note) return e;
    /* A shell needs Escape and its own editing keys, so a terminal is left with Shift Escape. */
    if (in_terminal) {
        NSEventModifierFlags held = e.modifierFlags;
        if (e.keyCode == 53 && (held & NSEventModifierFlagShift)) {
            emit(IZ_LEAVE, 0, @"");
            return nil;
        }
        if (g_presenting && (e.keyCode == 121 || e.keyCode == 116) && !(held & NSEventModifierFlagShift)) {
            emit_at(IZ_STEP, 0, 0, 0, e.keyCode == 121 ? 1 : -1, @"");
            return nil;
        }
        NSString *letter = e.charactersIgnoringModifiers.lowercaseString;
        if (held & NSEventModifierFlagCommand) {
            if ([letter isEqualToString:@"c"] && [NSApp sendAction:@selector(copy:) to:nil from:nil]) return nil;
            if ([letter isEqualToString:@"v"] && [NSApp sendAction:@selector(paste:) to:nil from:nil]) return nil;
        }
        return e;
    }
    if (e.keyCode == 53) {
        if (in_note) {
            focus_canvas();
        } else {
            emit(IZ_LEAVE, 0, @"");
        }
        return nil;
    }
    if (in_note && e.keyCode == 36 && (e.modifierFlags & NSEventModifierFlagCommand)) {
        focus_canvas();
        return nil;
    }
    BOOL forced = (e.modifierFlags & NSEventModifierFlagCommand) != 0;
    BOOL right = e.keyCode == 124, left = e.keyCode == 123, next = e.keyCode == 121, prev = e.keyCode == 116;
    if (in_page && ((forced && (left || right)) || (g_presenting && (next || prev || (in_card && (left || right)))))) {
        emit_at(IZ_STEP, 0, 0, 0, (right || next) ? 1 : -1, @"");
        return nil;
    }
    return e;
}

uint64_t iz_start(uint64_t host) {
    g_host = host;
    g_pages = [NSMutableDictionary new];
    g_videos = [NSMutableDictionary new];
    g_delegate = [IZDelegate new];
    for (NSWindow *w in NSApp.windows) {
        for (NSView *v in w.contentView.subviews) {
            if ([v.layer isKindOfClass:CAMetalLayer.class]) g_window = w;
        }
    }
    if (!g_window) return 0;
    g_window.tabbingMode = NSWindowTabbingModeDisallowed;
    NSMenu *app_menu = NSApp.mainMenu.itemArray.firstObject.submenu;
    [app_menu insertItemWithTitle:@"About infinitZoom" action:@selector(orderFrontStandardAboutPanel:) keyEquivalent:@"" atIndex:0];
    [app_menu insertItem:NSMenuItem.separatorItem atIndex:1];
    g_window.titlebarAppearsTransparent = YES;
    g_window.titleVisibility = NSWindowTitleHidden;
    g_window.collectionBehavior |= NSWindowCollectionBehaviorFullScreenPrimary;
    [g_window setFrameAutosaveName:@"infinitZoom"];
    NSView *root = g_window.contentView;
    g_drop = [[IZDropView alloc] initWithFrame:root.bounds];
    g_drop.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
    [g_drop registerForDraggedTypes:@[
        NSPasteboardTypeFileURL, NSPasteboardTypeURL, NSPasteboardTypePNG, NSPasteboardTypeTIFF, NSPasteboardTypeString
    ]];
    [root addSubview:g_drop positioned:NSWindowBelow relativeTo:canvas_view()];
    [NSEvent addLocalMonitorForEventsMatchingMask:NSEventMaskMagnify | NSEventMaskKeyDown
                                          handler:^NSEvent *(NSEvent *e) {
                                              return watch_event(e);
                                          }];
    return 1;
}

NSWindow *iz_window(void) { return g_window; }
NSString *iz_text(const uint8_t *bytes, size_t len) { return text_from(bytes, len); }
void iz_emit_at(uint64_t kind, uint64_t item, double x, double y, double a, NSString *text) { emit_at(kind, item, x, y, a, text); }
void iz_focus_canvas(void) { focus_canvas(); }
NSFont *iz_font(BOOL head, double size) { return note_font(head, size); }

void iz_put_above_pages(NSView *view) {
    NSView *root = g_window.contentView;
    for (NSView *v in root.subviews) {
        if ([v.className isEqualToString:@"UiOverlayMetalView"]) {
            [root addSubview:view positioned:NSWindowBelow relativeTo:v];
            return;
        }
    }
    [root addSubview:view positioned:NSWindowAbove relativeTo:nil];
}

void iz_presenting(uint64_t on) { g_presenting = on != 0; }
BOOL iz_is_presenting(void) { return g_presenting; }

uint64_t iz_trash(const uint8_t *path, size_t len) {
    NSURL *url = [NSURL fileURLWithPath:text_from(path, len)];
    return [NSFileManager.defaultManager trashItemAtURL:url resultingItemURL:nil error:nil] ? 1 : 0;
}

void iz_fullscreen(uint64_t on) {
    BOOL full = (g_window.styleMask & NSWindowStyleMaskFullScreen) != 0;
    if (full != (on != 0)) [g_window toggleFullScreen:nil];
}

uint64_t iz_paste(void) { return send_pasteboard(NSPasteboard.generalPasteboard, -1, -1); }

void iz_pick_files(void) {
    NSOpenPanel *panel = [NSOpenPanel openPanel];
    panel.allowsMultipleSelection = YES;
    panel.canChooseDirectories = NO;
    panel.message = @"Choose images, videos, PDFs, web pages, code or Markdown for your board";
    panel.prompt = @"Add to board";
    panel.allowedContentTypes = @[ UTTypeImage, UTTypeMovie, UTTypePDF, UTTypeHTML, UTTypeText ];
    [panel beginSheetModalForWindow:g_window
                  completionHandler:^(NSModalResponse r) {
                      if (r == NSModalResponseOK) send_files(panel.URLs, -1, -1);
                  }];
}

uint64_t iz_media_size(const uint8_t *path, size_t len, uint64_t video, double *w, double *h) {
    @autoreleasepool {
        NSURL *url = [NSURL fileURLWithPath:text_from(path, len)];
        if (video) {
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
            AVAssetTrack *track = [[AVURLAsset assetWithURL:url] tracksWithMediaType:AVMediaTypeVideo].firstObject;
            CGSize size = CGSizeApplyAffineTransform(track.naturalSize, track.preferredTransform);
#pragma clang diagnostic pop
            *w = fabs(size.width);
            *h = fabs(size.height);
        } else {
            NSImage *image = [[NSImage alloc] initWithContentsOfURL:url];
            NSImageRep *rep = image.representations.firstObject;
            *w = rep.pixelsWide > 0 ? rep.pixelsWide : image.size.width;
            *h = rep.pixelsHigh > 0 ? rep.pixelsHigh : image.size.height;
            CGImageSourceRef source = CGImageSourceCreateWithURL((__bridge CFURLRef)url, NULL);
            if (source) {
                NSDictionary *info = CFBridgingRelease(CGImageSourceCopyPropertiesAtIndex(source, 0, NULL));
                if ([info[(__bridge id)kCGImagePropertyOrientation] intValue] > 4) {
                    double swap = *w;
                    *w = *h;
                    *h = swap;
                }
                CFRelease(source);
            }
        }
        return *w > 0 && *h > 0;
    }
}

void iz_store(const uint8_t *from, size_t from_len, const uint8_t *to, size_t to_len, uint64_t token) {
    NSString *source = text_from(from, from_len), *target = text_from(to, to_len);
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
        [NSFileManager.defaultManager createDirectoryAtPath:target.stringByDeletingLastPathComponent
                                withIntermediateDirectories:YES
                                                 attributes:nil
                                                      error:nil];
        int bad = copyfile(source.fileSystemRepresentation, target.fileSystemRepresentation, NULL,
                           COPYFILE_CLONE | COPYFILE_NOFOLLOW_DST);
        emit_at(IZ_STORED, token, 0, 0, bad ? 0 : 1, @"");
    });
}

static void publish_pixels(uint64_t token, CGImageRef image, size_t side) {
    size_t iw = image ? CGImageGetWidth(image) : 0, ih = image ? CGImageGetHeight(image) : 0;
    if (!iw || !ih) {
        emit(IZ_PIXELS_FAILED, token, @"");
        return;
    }
    double shrink = MIN(1.0, (double)side / (double)MAX(iw, ih));
    size_t w = MAX((size_t)1, (size_t)llround(iw * shrink)), h = MAX((size_t)1, (size_t)llround(ih * shrink));
    NSMutableData *bytes = [NSMutableData dataWithLength:w * h * 4];
    CGColorSpaceRef space = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
    CGContextRef ctx = CGBitmapContextCreate(bytes.mutableBytes, w, h, 8, w * 4, space,
                                             (CGBitmapInfo)kCGImageAlphaPremultipliedLast);
    CGColorSpaceRelease(space);
    if (!ctx) {
        emit(IZ_PIXELS_FAILED, token, @"");
        return;
    }
    CGContextSetInterpolationQuality(ctx, kCGInterpolationHigh);
    CGContextDrawImage(ctx, CGRectMake(0, 0, w, h), image);
    CGContextRelease(ctx);
    vImage_Buffer buffer = {bytes.mutableBytes, h, w, w * 4};
    vImageUnpremultiplyData_RGBA8888(&buffer, &buffer, kvImageNoFlags);
    IZPixels *p = [IZPixels new];
    p.bytes = bytes;
    p.w = w;
    p.h = h;
    pthread_mutex_lock(&g_lock);
    if (!g_pixels) g_pixels = [NSMutableDictionary new];
    g_pixels[@(token)] = p;
    pthread_mutex_unlock(&g_lock);
    emit_at(IZ_PIXELS, token, (double)w, (double)h, 0, @"");
}

static CGImageRef decode(NSURL *url, BOOL video, size_t side) CF_RETURNS_RETAINED {
    if (video) {
        AVAssetImageGenerator *maker = [AVAssetImageGenerator assetImageGeneratorWithAsset:[AVURLAsset assetWithURL:url]];
        maker.appliesPreferredTrackTransform = YES;
        maker.maximumSize = CGSizeMake(side, side);
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
        return [maker copyCGImageAtTime:kCMTimeZero actualTime:NULL error:NULL];
#pragma clang diagnostic pop
    }
    CGImageSourceRef source = CGImageSourceCreateWithURL((__bridge CFURLRef)url, NULL);
    if (source) {
        NSDictionary *options = @{
            (__bridge id)kCGImageSourceCreateThumbnailFromImageAlways : @YES,
            (__bridge id)kCGImageSourceCreateThumbnailWithTransform : @YES,
            (__bridge id)kCGImageSourceThumbnailMaxPixelSize : @(side),
        };
        CGImageRef image = CGImageSourceCreateThumbnailAtIndex(source, 0, (__bridge CFDictionaryRef)options);
        CFRelease(source);
        if (image) return image;
    }
    NSImage *drawn = [[NSImage alloc] initWithContentsOfURL:url];
    if (!drawn || drawn.size.width <= 0) return NULL;
    double grow = side / MAX(drawn.size.width, drawn.size.height);
    NSRect rect = NSMakeRect(0, 0, drawn.size.width * grow, drawn.size.height * grow);
    CGImageRef image = [drawn CGImageForProposedRect:&rect context:nil hints:nil];
    return image ? CGImageRetain(image) : NULL;
}

void iz_decode(const uint8_t *path, size_t len, uint64_t video, uint64_t side, uint64_t token) {
    NSURL *url = [NSURL fileURLWithPath:text_from(path, len)];
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
        @autoreleasepool {
            CGImageRef image = decode(url, video != 0, (size_t)side);
            publish_pixels(token, image, (size_t)side);
            if (image) CGImageRelease(image);
        }
    });
}

void iz_paint_words(const uint8_t *text, size_t len, uint64_t ink, double width, double scale, uint64_t token) {
    NSArray<NSString *> *rows = [text_from(text, len) componentsSeparatedByString:@"\n"];
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
        @autoreleasepool {
            NSColor *color = [NSColor colorWithSRGBRed:((ink >> 16) & 255) / 255.0
                                                 green:((ink >> 8) & 255) / 255.0
                                                  blue:(ink & 255) / 255.0
                                                 alpha:1];
            double tall = 0;
            for (NSString *row in rows) tall += [row hasPrefix:@"h"] ? kHeadLine : kBodyLine;
            size_t w = (size_t)ceil(width * scale), h = (size_t)ceil(tall * scale);
            CGColorSpaceRef space = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
            CGContextRef ctx = CGBitmapContextCreate(NULL, w, h, 8, 0, space, (CGBitmapInfo)kCGImageAlphaPremultipliedLast);
            CGColorSpaceRelease(space);
            if (!ctx) {
                emit(IZ_PIXELS_FAILED, token, @"");
                return;
            }
            CGContextScaleCTM(ctx, scale, scale);
            double top = tall;
            for (NSString *row in rows) {
                unichar style = row.length ? [row characterAtIndex:0] : 'b';
                BOOL head = style == 'h';
                double line = head ? kHeadLine : kBodyLine;
                NSDictionary *look = @{
                    NSFontAttributeName : note_font(head, head ? kHeadSize : kBodySize),
                    NSForegroundColorAttributeName : color,
                };
                double left = style == 'd' || style == 'i' ? kBulletWidth : 0;
                NSString *words = row.length ? [row substringFromIndex:1] : @"";
                NSArray *parts = style == 'd' ? @[ @[ @"•", @0 ], @[ words, @(left) ] ] : @[ @[ words, @(left) ] ];
                for (NSArray *part in parts) {
                    NSAttributedString *styled = [[NSAttributedString alloc] initWithString:part[0] attributes:look];
                    CTLineRef drawn = CTLineCreateWithAttributedString((__bridge CFAttributedStringRef)styled);
                    CGFloat up = 0, down = 0;
                    CTLineGetTypographicBounds(drawn, &up, &down, NULL);
                    CGContextSetTextPosition(ctx, [part[1] doubleValue], top - (line - up - down) / 2 - up);
                    CTLineDraw(drawn, ctx);
                    CFRelease(drawn);
                }
                top -= line;
            }
            CGImageRef image = CGBitmapContextCreateImage(ctx);
            CGContextRelease(ctx);
            publish_pixels(token, image, MAX(w, h));
            if (image) CGImageRelease(image);
        }
    });
}

uint64_t iz_take_pixels(uint64_t token, uint8_t *out, size_t cap) {
    pthread_mutex_lock(&g_lock);
    IZPixels *p = g_pixels[@(token)];
    [g_pixels removeObjectForKey:@(token)];
    pthread_mutex_unlock(&g_lock);
    if (!p || p.bytes.length > cap) return 0;
    memcpy(out, p.bytes.bytes, p.bytes.length);
    return p.bytes.length;
}

static void retire_oldest_page(void) {
    if (g_pages.count < 8) return;
    NSNumber *oldest = nil;
    for (NSNumber *key in g_pages) {
        if (g_pages[key].live || g_pages[key].terminal) continue;
        if (!oldest || g_pages[key].used < g_pages[oldest].used) oldest = key;
    }
    if (!oldest) return;
    [g_pages[oldest].view stopLoading];
    [g_pages[oldest].view removeFromSuperview];
    [g_pages removeObjectForKey:oldest];
}

@interface IZRunListener : NSObject <WKScriptMessageHandler>
@end
@implementation IZRunListener
- (void)userContentController:(WKUserContentController *)controller didReceiveScriptMessage:(WKScriptMessage *)message {
    uint64_t item = 0;
    IZPage *page = page_for_view(message.webView, &item);
    if (!page.source || !message.frameInfo.mainFrame) return;
    emit(IZ_RUN, item, @"");
    focus_canvas();
}
@end

@interface IZTermListener : NSObject <WKScriptMessageHandler>
@end
@implementation IZTermListener
- (void)userContentController:(WKUserContentController *)controller didReceiveScriptMessage:(WKScriptMessage *)message {
    uint64_t item = 0;
    IZPage *page = page_for_view(message.webView, &item);
    if (!page.terminal || !message.frameInfo.mainFrame || ![message.body isKindOfClass:NSString.class]) return;
    IZTerm *term = page.term;
    iz_term_message(&term, item, [message.body UTF8String]);
    page.term = term;
}
@end

void iz_term_post(uint64_t item, uint64_t serial, char *script) {
    NSString *code = [NSString stringWithUTF8String:script];
    free(script);
    dispatch_async(dispatch_get_main_queue(), ^{
        IZPage *page = g_pages[@(item)];
        if (page.terminal && iz_term_serial(page.term) == serial) [page.view evaluateJavaScript:code completionHandler:nil];
    });
}

static void end_terminal(IZPage *page) {
    IZTerm *term = page.term;
    iz_term_close(&term);
    page.term = term;
}

static IZPage *open_page(uint64_t item, NSString *address, NSURL *readable, double w, double h) {
    IZPage *page = g_pages[@(item)];
    if (page) return page;
    retire_oldest_page();
    WKWebViewConfiguration *setup = [WKWebViewConfiguration new];
    setup.mediaTypesRequiringUserActionForPlayback = WKAudiovisualMediaTypeNone;
    setup.applicationNameForUserAgent = @"Version/19.0 Safari/605.1.15";
    setup.preferences.elementFullscreenEnabled = YES;
    if (readable) [setup.userContentController addScriptMessageHandler:[IZRunListener new] name:@"run"];
    WKWebView *view = [[WKWebView alloc] initWithFrame:root_rect(0, 0, w, h) configuration:setup];
    view.navigationDelegate = g_delegate;
    [view addObserver:g_delegate forKeyPath:@"title" options:0 context:NULL];
    view.UIDelegate = g_delegate;
    view.allowsBackForwardNavigationGestures = YES;
    view.wantsLayer = YES;
    view.layer.masksToBounds = YES;
    page = [IZPage new];
    page.view = view;
    g_pages[@(item)] = page;
    [g_window.contentView addSubview:view positioned:NSWindowBelow relativeTo:canvas_view()];
    if ([address hasPrefix:@"/"]) {
        NSURL *file = [NSURL fileURLWithPath:address];
        [view loadFileURL:file allowingReadAccessToURL:readable ?: file.URLByDeletingLastPathComponent];
    } else {
        NSURL *url = [NSURL URLWithString:address];
        if (url) [view loadRequest:[NSURLRequest requestWithURL:url]];
    }
    return page;
}

void iz_page_open(uint64_t item, const uint8_t *address, size_t len, double w, double h) {
    IZPage *page = open_page(item, text_from(address, len), nil, w, h);
    page.used = ++g_clock;
}

static NSURL *font_source(void);

static NSString *terminal_page(void) {
    NSURL *folder = [font_source().URLByDeletingLastPathComponent URLByAppendingPathComponent:@"terminal"];
    char *html = iz_term_page(folder.fileSystemRepresentation);
    NSString *page = [NSString stringWithUTF8String:html];
    free(html);
    return page;
}

void iz_term_open(uint64_t item, double w, double h) {
    IZPage *page = g_pages[@(item)];
    if (!page) {
        retire_oldest_page();
        WKWebViewConfiguration *setup = [WKWebViewConfiguration new];
        [setup.userContentController addScriptMessageHandler:[IZTermListener new] name:@"term"];
        WKWebView *view = [[WKWebView alloc] initWithFrame:root_rect(0, 0, w, h) configuration:setup];
        view.navigationDelegate = g_delegate;
        view.UIDelegate = g_delegate;
        view.wantsLayer = YES;
        view.layer.masksToBounds = YES;
        page = [IZPage new];
        page.view = view;
        page.terminal = YES;
        g_pages[@(item)] = page;
        [g_window.contentView addSubview:view positioned:NSWindowBelow relativeTo:canvas_view()];
        [view loadHTMLString:terminal_page() baseURL:nil];
    }
    page.used = ++g_clock;
}

static NSURL *font_source(void) {
    NSURL *bundled = [NSBundle.mainBundle.resourceURL URLByAppendingPathComponent:@"fonts"];
    if ([bundled checkResourceIsReachableAndReturnError:nil]) return bundled;
    return [NSURL fileURLWithPath:[NSFileManager.defaultManager.currentDirectoryPath stringByAppendingPathComponent:@"assets/fonts"]];
}

static void write_card(NSURL *file, NSURL *media, NSString *source) {
    NSFileManager *files = NSFileManager.defaultManager;
    [files createDirectoryAtURL:file.URLByDeletingLastPathComponent withIntermediateDirectories:YES attributes:nil error:nil];
    [files copyItemAtURL:font_source() toURL:[media URLByAppendingPathComponent:@".fonts"] error:nil];
    [[@"\uFEFF" stringByAppendingString:source] writeToURL:file atomically:YES encoding:NSUTF8StringEncoding error:nil];
}

static void reload_card(IZPage *page, NSURL *file, NSURL *media) {
    WKWebView *view = page.view;
    [view evaluateJavaScript:@"window.scrollY"
           completionHandler:^(id at, NSError *error) {
               page.scrolled = [at isKindOfClass:NSNumber.class] ? [at doubleValue] : 0;
               [view loadFileURL:file allowingReadAccessToURL:media];
           }];
}

static void swap_card(IZPage *page, NSString *source) {
    WKWebView *view = page.view;
    NSUInteger turn = ++page.drawn;
    [view callAsyncJavaScript:@"const next = new DOMParser().parseFromString(source, 'text/html');"
                              @"const now = document.querySelector('style'), then = next.querySelector('style');"
                              @"if (now.textContent !== then.textContent) now.textContent = then.textContent;"
                              @"const main = document.querySelector('main'), top = main ? main.scrollTop : 0;"
                              @"document.body.replaceWith(next.body);"
                              @"const code = document.querySelector('main'), out = document.querySelector('#out');"
                              @"if (code) code.scrollTop = top;"
                              @"if (out) out.scrollTop = out.scrollHeight;"
                    arguments:@{ @"source" : source }
                      inFrame:nil
               inContentWorld:WKContentWorld.pageWorld
            completionHandler:nil];
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(0.5 * NSEC_PER_SEC)), dispatch_get_main_queue(), ^{
        uint64_t item = 0;
        if (page.drawn == turn && page_for_view(view, &item)) emit(IZ_PAGE_LOADED, item, view.URL.absoluteString);
    });
}

void iz_card_open(uint64_t item, const uint8_t *path, size_t len, const uint8_t *text, size_t text_len, double w, double h, uint64_t swap) {
    NSURL *file = [NSURL fileURLWithPath:text_from(path, len)];
    NSURL *folder = file.URLByDeletingLastPathComponent;
    NSURL *media = [folder.lastPathComponent isEqualToString:@"media"] ? folder : folder.URLByDeletingLastPathComponent;
    NSString *source = text_from(text, text_len);
    IZPage *page = g_pages[@(item)];
    BOOL same = [page.source isEqualToString:source];
    BOOL strayed = page && !page.live && !page.view.loading && ![page.view.URL.path isEqualToString:file.path];
    if (!same) write_card(file, media, source);
    if (!page) {
        page = open_page(item, file.path, media, w, h);
    } else if (swap && !same && !strayed && !page.view.loading) {
        swap_card(page, source);
    } else if (!same || strayed) {
        reload_card(page, file, media);
    }
    page.source = source;
    page.used = ++g_clock;
}

static NSArray<NSString *> *mentioned_files(NSString *text) {
    static NSRegularExpression *finder;
    if (!finder) {
        finder = [NSRegularExpression
            regularExpressionWithPattern:@"(?:\\b(?:src|href|poster|data)\\s*=\\s*[\"']?|url\\(\\s*[\"']?|@import\\s+[\"'])([^\"'()<>\\s]+)"
                                 options:NSRegularExpressionCaseInsensitive
                                   error:nil];
    }
    NSMutableArray *found = [NSMutableArray new];
    for (NSTextCheckingResult *hit in [finder matchesInString:text options:0 range:NSMakeRange(0, text.length)]) {
        NSString *name = [text substringWithRange:[hit rangeAtIndex:1]];
        name = [[name componentsSeparatedByCharactersInSet:[NSCharacterSet characterSetWithCharactersInString:@"?#"]].firstObject stringByRemovingPercentEncoding];
        if (name.length && ![name hasPrefix:@"/"] && ![name containsString:@":"]) [found addObject:name];
    }
    return found;
}

uint64_t iz_gather(const uint8_t *from, size_t from_len, const uint8_t *to, size_t to_len) {
    NSURL *page = [NSURL fileURLWithPath:text_from(from, from_len)].URLByResolvingSymlinksInPath;
    NSString *root = [page.URLByDeletingLastPathComponent.path stringByAppendingString:@"/"];
    NSString *target = text_from(to, to_len);
    NSFileManager *files = NSFileManager.defaultManager;
    NSMutableSet<NSString *> *seen = [NSMutableSet setWithObject:page.path];
    NSMutableArray<NSString *> *waiting = [NSMutableArray arrayWithObject:page.path];
    uint64_t copied = 0;
    while (waiting.count && copied < 300) {
        NSString *reader = waiting.firstObject;
        [waiting removeObjectAtIndex:0];
        NSString *text = [NSString stringWithContentsOfFile:reader encoding:NSUTF8StringEncoding error:nil];
        if (!text) continue;
        for (NSString *name in mentioned_files(text)) {
            NSString *place = [reader.stringByDeletingLastPathComponent stringByAppendingPathComponent:name].stringByStandardizingPath.stringByResolvingSymlinksInPath;
            BOOL folder = NO;
            if ([seen containsObject:place] || ![place hasPrefix:root] || [place containsString:@"/."]) continue;
            if (![files fileExistsAtPath:place isDirectory:&folder] || folder) continue;
            [seen addObject:place];
            NSString *copy = [target stringByAppendingPathComponent:[place substringFromIndex:root.length]];
            [files createDirectoryAtPath:copy.stringByDeletingLastPathComponent withIntermediateDirectories:YES attributes:nil error:nil];
            if (copyfile(place.fileSystemRepresentation, copy.fileSystemRepresentation, NULL, COPYFILE_CLONE | COPYFILE_NOFOLLOW_DST) == 0) copied++;
            if ([@[ @"css", @"html", @"htm", @"svg" ] containsObject:place.pathExtension.lowercaseString]) [waiting addObject:place];
        }
    }
    return copied;
}

void iz_page_show(uint64_t item, double x, double y, double w, double h, double zoom, double radius) {
    IZPage *page = g_pages[@(item)];
    if (!page) return;
    WKWebView *view = page.view;
    view.pageZoom = zoom;
    view.frame = root_rect(x, y, w, h);
    view.layer.cornerRadius = radius;
    if (page.live) return;
    page.live = YES;
    page.used = ++g_clock;
    [view setAllMediaPlaybackSuspended:NO completionHandler:nil];
    if (page.source) {
        [view evaluateJavaScript:@"document.getAnimations().forEach(a=>{a.cancel();a.play()});window.dispatchEvent(new Event('arrive'));0"
               completionHandler:nil];
    }
    [g_window.contentView addSubview:view positioned:NSWindowAbove relativeTo:canvas_view()];
}

void iz_page_hide(uint64_t item) {
    IZPage *page = g_pages[@(item)];
    if (!page.live) return;
    page.live = NO;
    [page.view setAllMediaPlaybackSuspended:YES completionHandler:nil];
    [g_window.contentView addSubview:page.view positioned:NSWindowBelow relativeTo:canvas_view()];
    focus_canvas();
}

void iz_page_close(uint64_t item) {
    IZPage *page = g_pages[@(item)];
    if (!page) return;
    BOOL live = page.live;
    end_terminal(page);
    [page.view stopLoading];
    page.view.navigationDelegate = nil;
    [page.view removeFromSuperview];
    [g_pages removeObjectForKey:@(item)];
    if (live) focus_canvas();
}

void iz_page_go(uint64_t item, uint64_t action) {
    WKWebView *view = g_pages[@(item)].view;
    if (action == 0) [view goBack];
    if (action == 1) [view goForward];
    if (action == 2) [view reload];
}

void iz_page_photo(uint64_t item, const uint8_t *path, size_t len, uint64_t side, uint64_t token) {
    IZPage *page = g_pages[@(item)];
    if (!page) {
        emit(IZ_PIXELS_FAILED, token, @"");
        return;
    }
    NSString *target = text_from(path, len);
    emit(IZ_PAGE_ADDRESS, item, page.view.URL.absoluteString);
    [page.view takeSnapshotWithConfiguration:nil
                           completionHandler:^(NSImage *photo, NSError *error) {
                               CGImageRef shot = [photo CGImageForProposedRect:NULL context:nil hints:nil];
                               if (!shot) {
                                   emit(IZ_PIXELS_FAILED, token, @"");
                                   return;
                               }
                               CGImageRetain(shot);
                               dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INTERACTIVE, 0), ^{
                                   publish_pixels(token, shot, (size_t)side);
                                   NSBitmapImageRep *rep = [[NSBitmapImageRep alloc] initWithCGImage:shot];
                                   NSData *jpeg = [rep representationUsingType:NSBitmapImageFileTypeJPEG
                                                                    properties:@{NSImageCompressionFactor : @0.88}];
                                   [NSFileManager.defaultManager
                                             createDirectoryAtPath:target.stringByDeletingLastPathComponent
                                       withIntermediateDirectories:YES
                                                        attributes:nil
                                                             error:nil];
                                   [jpeg writeToFile:target atomically:YES];
                                   CGImageRelease(shot);
                               });
                           }];
}

void iz_video_open(uint64_t item, const uint8_t *path, size_t len) {
    if (g_videos[@(item)]) return;
    AVPlayerItem *clip = [AVPlayerItem playerItemWithURL:[NSURL fileURLWithPath:text_from(path, len)]];
    NSDictionary *format = @{
        (__bridge id)kCVPixelBufferPixelFormatTypeKey : @(kCVPixelFormatType_32BGRA),
        (__bridge id)kCVPixelBufferMetalCompatibilityKey : @YES,
        (__bridge id)kCVPixelBufferIOSurfacePropertiesKey : @{},
    };
    IZVideo *v = [IZVideo new];
    v.output = [[AVPlayerItemVideoOutput alloc] initWithPixelBufferAttributes:format];
    [clip addOutput:v.output];
    v.player = [AVPlayer playerWithPlayerItem:clip];
    v.player.actionAtItemEnd = AVPlayerActionAtItemEndPause;
    IZVideo *__weak weak = v;
    v.finished = [NSNotificationCenter.defaultCenter addObserverForName:AVPlayerItemDidPlayToEndTimeNotification
                                                                 object:clip
                                                                  queue:NSOperationQueue.mainQueue
                                                             usingBlock:^(NSNotification *n) {
                                                                 weak.ended = YES;
                                                                 emit(IZ_FRAME, item, @"");
                                                             }];
    g_videos[@(item)] = v;
}

void iz_video_play(uint64_t item, uint64_t on) {
    IZVideo *v = g_videos[@(item)];
    if (on && v.ended) {
        v.ended = NO;
        [v.player seekToTime:CMTimeMakeWithSeconds(v.from, 600) toleranceBefore:kCMTimeZero toleranceAfter:kCMTimeZero];
    }
    if (on) {
        [v.player play];
    } else {
        [v.player pause];
    }
}

void iz_video_range(uint64_t item, double from, double to, uint64_t rewind) {
    IZVideo *v = g_videos[@(item)];
    if (!v) return;
    v.from = from;
    v.player.currentItem.forwardPlaybackEndTime = to > from ? CMTimeMakeWithSeconds(to, 600) : kCMTimeInvalid;
    if (!rewind) return;
    v.ended = NO;
    [v.player seekToTime:CMTimeMakeWithSeconds(from, 600) toleranceBefore:kCMTimeZero toleranceAfter:kCMTimeZero];
}

void iz_video_seek(uint64_t item, double seconds) {
    IZVideo *v = g_videos[@(item)];
    v.ended = NO;
    CMTime slack = CMTimeMakeWithSeconds(0.05, 600);
    [v.player seekToTime:CMTimeMakeWithSeconds(MAX(seconds, 0), 600) toleranceBefore:slack toleranceAfter:slack];
}

void iz_video_mute(uint64_t item, uint64_t on) { g_videos[@(item)].player.muted = on != 0; }

uint64_t iz_video_clock(uint64_t item, double *at, double *length) {
    IZVideo *v = g_videos[@(item)];
    if (!v) return 0;
    double now = CMTimeGetSeconds(v.player.currentTime), all = CMTimeGetSeconds(v.player.currentItem.duration);
    *at = isfinite(now) ? now : 0;
    *length = isfinite(all) ? all : 0;
    return v.player.rate > 0 ? 2 : 1;
}

uint64_t iz_video_frame(uint64_t item) {
    IZVideo *v = g_videos[@(item)];
    if (!v) return 0;
    CMTime at = [v.output itemTimeForHostTime:CACurrentMediaTime()];
    if (![v.output hasNewPixelBufferForItemTime:at]) return 0;
    CVPixelBufferRef frame = [v.output copyPixelBufferForItemTime:at itemTimeForDisplay:NULL];
    if (!frame) return 0;
    if (v.previous) CVPixelBufferRelease(v.previous);
    v.previous = v.current;
    v.current = frame;
    return (uint64_t)(uintptr_t)frame;
}

void iz_video_close(uint64_t item) {
    IZVideo *v = g_videos[@(item)];
    if (!v) return;
    [v.player pause];
    [NSNotificationCenter.defaultCenter removeObserver:v.finished];
    [g_videos removeObjectForKey:@(item)];
}

@interface IZNoteView : NSTextView <NSTextStorageDelegate>
@property double zoom;
@property(strong) NSColor *ink;
@end
@implementation IZNoteView
- (BOOL)isFlipped {
    return YES;
}
- (NSDictionary *)attributesForHead:(BOOL)head {
    NSMutableParagraphStyle *lines = [NSMutableParagraphStyle new];
    lines.minimumLineHeight = lines.maximumLineHeight = (head ? kHeadLine : kBodyLine) * self.zoom;
    return @{
        NSFontAttributeName : note_font(head, (head ? kHeadSize : kBodySize) * self.zoom),
        NSParagraphStyleAttributeName : lines,
        NSForegroundColorAttributeName : self.ink,
    };
}
- (void)restyle {
    NSTextStorage *store = self.textStorage;
    NSRange first = [store.string lineRangeForRange:NSMakeRange(0, 0)];
    NSRange rest = NSMakeRange(NSMaxRange(first), store.length - NSMaxRange(first));
    [store setAttributes:[self attributesForHead:YES] range:first];
    [store setAttributes:[self attributesForHead:NO] range:rest];
    self.typingAttributes = [self attributesForHead:store.length <= NSMaxRange(first) && ![store.string hasSuffix:@"\n"]];
}
- (void)textStorage:(NSTextStorage *)store
    didProcessEditing:(NSTextStorageEditActions)actions
                range:(NSRange)range
       changeInLength:(NSInteger)delta {
    if (actions & NSTextStorageEditedCharacters) {
        dispatch_async(dispatch_get_main_queue(), ^{
            if (self.superview) [self restyle];
        });
    }
}
@end

static NSColor *color_from(uint64_t rgb) {
    return [NSColor colorWithSRGBRed:((rgb >> 16) & 255) / 255.0
                               green:((rgb >> 8) & 255) / 255.0
                                blue:(rgb & 255) / 255.0
                               alpha:1];
}

void iz_note_place(double x, double y, double w, double h, double zoom) {
    if (!g_note) return;
    g_note.frame = root_rect(x, y, w, h);
    g_note.minSize = NSMakeSize(w, h);
    if (fabs(g_note.zoom - zoom) < 0.0001) return;
    g_note.zoom = zoom;
    [g_note restyle];
}

void iz_note_close(void) {
    if (!g_note) return;
    IZNoteView *view = g_note;
    g_note = nil;
    view.delegate = nil;
    view.textStorage.delegate = nil;
    BOOL held = g_window.firstResponder == view;
    [view removeFromSuperview];
    if (held) focus_canvas();
}

void iz_note_open(uint64_t item, const uint8_t *text, size_t len, uint64_t ink, uint64_t paper) {
    iz_note_close();
    IZNoteView *view = [[IZNoteView alloc] initWithFrame:NSMakeRect(0, 0, 100, 100)];
    view.zoom = 1;
    view.ink = color_from(ink);
    view.insertionPointColor = view.ink;
    view.backgroundColor = color_from(paper);
    view.richText = NO;
    view.allowsUndo = YES;
    view.importsGraphics = NO;
    view.textContainerInset = NSZeroSize;
    view.textContainer.lineFragmentPadding = 0;
    view.automaticDashSubstitutionEnabled = NO;
    view.string = text_from(text, len);
    view.delegate = g_delegate;
    view.textStorage.delegate = view;
    g_note = view;
    g_note_item = item;
    [g_window.contentView addSubview:view positioned:NSWindowAbove relativeTo:canvas_view()];
    [view restyle];
    [g_window makeFirstResponder:view];
    [view setSelectedRange:NSMakeRange(view.string.length, 0)];
}

/* Only Windows has a software renderer to fall back to. */
uint64_t iz_retry_in_software(void) { return 0; }

uint64_t iz_resources(uint8_t *out, size_t cap) {
    NSString *bundled = [NSBundle.mainBundle.resourcePath stringByAppendingPathComponent:@"fonts"];
    NSString *local = [NSFileManager.defaultManager.currentDirectoryPath stringByAppendingPathComponent:@"assets/fonts"];
    NSString *pick = [NSFileManager.defaultManager fileExistsAtPath:bundled] ? bundled : local;
    NSData *bytes = [pick dataUsingEncoding:NSUTF8StringEncoding];
    if (bytes.length > cap) return 0;
    memcpy(out, bytes.bytes, bytes.length);
    return bytes.length;
}
