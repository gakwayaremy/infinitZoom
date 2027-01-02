#import <AVFoundation/AVFoundation.h>
#import <QuartzCore/QuartzCore.h>
#import <ScreenCaptureKit/ScreenCaptureKit.h>
#import "grade.h"
#import "stage.h"
#import "live.h"

enum { TOOL_NONE = 0, TOOL_LASER = 1, TOOL_PEN = 2, TOOL_SPOTLIGHT = 3 };
enum { CAMERA_OFF = 0, CAMERA_CIRCLE = 1, CAMERA_SQUARE = 2, CAMERA_SIDE = 3, CAMERA_FULL = 4, CAMERA_CARD = 5 };

static const double kTrailSeconds = 0.35;
static const double kSpotRadius = 150;
static const double kPenWidth = 5;
static const double kCameraMargin = 28, kCornerReach = 22;
static const double kToolbarRoom = 86;

static CGColorRef shade(uint32_t rgb, double alpha) {
    NSColor *color = [NSColor colorWithSRGBRed:((rgb >> 16) & 255) / 255.0
                                         green:((rgb >> 8) & 255) / 255.0
                                          blue:(rgb & 255) / 255.0
                                         alpha:alpha];
    return (CGColorRef)CFAutorelease(CGColorRetain(color.CGColor));
}

static NSPoint pointer_in_root(void) {
    NSWindow *window = iz_window();
    NSView *root = window.contentView;
    NSPoint p = [root convertPoint:[window convertPointFromScreen:NSEvent.mouseLocation] fromView:nil];
    if (!root.isFlipped) p.y = root.bounds.size.height - p.y;
    return p;
}

void iz_pointer(double *x, double *y) {
    NSPoint p = pointer_in_root();
    *x = p.x;
    *y = p.y;
}

@interface IZMarks : NSView
@property uint64_t tool;
@property(strong) CALayer *ink;
@property(strong) CAShapeLayer *trail, *dot, *dim;
@property(strong) CAShapeLayer *stroke;
@property CGMutablePathRef line;
@property(strong) NSMutableArray<NSValue *> *points;
@property(strong) NSMutableArray<NSNumber *> *times;
@property(strong) CADisplayLink *link;
@property double zoom, originX, originY;
@end

@implementation IZMarks
- (instancetype)initWithFrame:(NSRect)frame {
    self = [super initWithFrame:frame];
    self.wantsLayer = YES;
    self.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
    _zoom = 1;
    _points = [NSMutableArray new];
    _times = [NSMutableArray new];
    _dim = [CAShapeLayer layer];
    _dim.fillRule = kCAFillRuleEvenOdd;
    _dim.fillColor = shade(0x000000, 0.72);
    _dim.opacity = 0;
    _ink = [CALayer layer];
    _ink.anchorPoint = CGPointZero;
    _trail = [CAShapeLayer layer];
    _trail.fillColor = shade(0xFF4B3A, 0.75);
    _dot = [CAShapeLayer layer];
    CGPathRef circle = CGPathCreateWithEllipseInRect(CGRectMake(-8, -8, 16, 16), NULL);
    _dot.path = circle;
    CGPathRelease(circle);
    _dot.fillColor = shade(0xFF4B3A, 1);
    _dot.shadowColor = shade(0xFF4B3A, 1);
    _dot.shadowOpacity = 1;
    _dot.shadowRadius = 12;
    _dot.shadowOffset = CGSizeZero;
    _dot.hidden = YES;
    for (CALayer *l in @[ _dim, _ink, _trail, _dot ]) [self.layer addSublayer:l];
    return self;
}
- (BOOL)isFlipped {
    return YES;
}
- (NSView *)hitTest:(NSPoint)point {
    return self.tool == TOOL_PEN ? self : nil;
}
- (BOOL)acceptsFirstMouse:(NSEvent *)event {
    return YES;
}
- (void)resetCursorRects {
    if (self.tool == TOOL_PEN) [self addCursorRect:self.bounds cursor:NSCursor.crosshairCursor];
}
- (CGPoint)world:(NSEvent *)event {
    NSPoint p = [self convertPoint:event.locationInWindow fromView:nil];
    return CGPointMake((p.x - self.originX) / self.zoom, (p.y - self.originY) / self.zoom);
}
- (void)mouseDown:(NSEvent *)event {
    CGPoint p = [self world:event];
    self.line = CGPathCreateMutable();
    CGPathMoveToPoint(self.line, NULL, p.x, p.y);
    CGPathAddLineToPoint(self.line, NULL, p.x, p.y);
    self.stroke = [CAShapeLayer layer];
    self.stroke.fillColor = NULL;
    self.stroke.strokeColor = shade(0xFF4B3A, 1);
    self.stroke.lineWidth = kPenWidth / self.zoom;
    self.stroke.lineCap = kCALineCapRound;
    self.stroke.lineJoin = kCALineJoinRound;
    self.stroke.path = self.line;
    [self.ink addSublayer:self.stroke];
}
- (void)mouseDragged:(NSEvent *)event {
    if (!self.stroke) return;
    CGPoint p = [self world:event], last = CGPathGetCurrentPoint(self.line);
    CGPathAddQuadCurveToPoint(self.line, NULL, last.x, last.y, (p.x + last.x) / 2, (p.y + last.y) / 2);
    CGPathAddLineToPoint(self.line, NULL, p.x, p.y);
    [CATransaction begin];
    [CATransaction setDisableActions:YES];
    CGPathRef shown = CGPathCreateCopy(self.line);
    self.stroke.path = shown;
    CGPathRelease(shown);
    [CATransaction commit];
}
- (void)mouseUp:(NSEvent *)event {
    if (self.line) CGPathRelease(self.line);
    self.line = NULL;
    self.stroke = nil;
}
- (void)scrollWheel:(NSEvent *)event {
    BOOL zooming = (event.modifierFlags & NSEventModifierFlagCommand) || !event.hasPreciseScrollingDeltas;
    double unit = event.hasPreciseScrollingDeltas ? 1 : 40;
    iz_emit_at(IZ_PAN, zooming ? 1 : 0, -event.scrollingDeltaX * unit, -event.scrollingDeltaY * unit, 0, @"");
}
- (void)choose:(uint64_t)tool {
    self.tool = tool;
    [self.points removeAllObjects];
    [self.times removeAllObjects];
    self.trail.path = NULL;
    self.dot.hidden = tool != TOOL_LASER;
    self.dim.opacity = tool == TOOL_SPOTLIGHT ? 1 : 0;
    [self.window invalidateCursorRectsForView:self];
    BOOL follows = tool == TOOL_LASER || tool == TOOL_SPOTLIGHT;
    if (follows && !self.link) {
        self.link = [self displayLinkWithTarget:self selector:@selector(follow:)];
        [self.link addToRunLoop:NSRunLoop.mainRunLoop forMode:NSRunLoopCommonModes];
    }
    if (!follows) {
        [self.link invalidate];
        self.link = nil;
    }
}
- (void)follow:(CADisplayLink *)link {
    NSPoint p = pointer_in_root();
    double now = CACurrentMediaTime();
    [CATransaction begin];
    [CATransaction setDisableActions:YES];
    if (self.tool == TOOL_SPOTLIGHT) {
        CGMutablePathRef path = CGPathCreateMutable();
        CGPathAddRect(path, NULL, self.bounds);
        CGPathAddEllipseInRect(path, NULL, CGRectMake(p.x - kSpotRadius, p.y - kSpotRadius, kSpotRadius * 2, kSpotRadius * 2));
        self.dim.path = path;
        CGPathRelease(path);
    } else {
        self.dot.position = p;
        [self.points addObject:[NSValue valueWithPoint:p]];
        [self.times addObject:@(now)];
        while (self.times.count && now - self.times[0].doubleValue > kTrailSeconds) {
            [self.times removeObjectAtIndex:0];
            [self.points removeObjectAtIndex:0];
        }
        CGPathRef tail = [self tailAt:now];
        self.trail.path = tail;
        CGPathRelease(tail);
    }
    [CATransaction commit];
}
- (CGPathRef)tailAt:(double)now CF_RETURNS_RETAINED {
    CGMutablePathRef path = CGPathCreateMutable();
    for (NSUInteger i = 1; i < self.points.count; i++) {
        NSPoint a = self.points[i - 1].pointValue, b = self.points[i].pointValue;
        double length = hypot(b.x - a.x, b.y - a.y);
        if (length < 0.5) continue;
        double wa = 7 * (1 - (now - self.times[i - 1].doubleValue) / kTrailSeconds);
        double wb = 7 * (1 - (now - self.times[i].doubleValue) / kTrailSeconds);
        double nx = -(b.y - a.y) / length, ny = (b.x - a.x) / length;
        CGPathMoveToPoint(path, NULL, a.x + nx * wa, a.y + ny * wa);
        CGPathAddLineToPoint(path, NULL, b.x + nx * wb, b.y + ny * wb);
        CGPathAddLineToPoint(path, NULL, b.x - nx * wb, b.y - ny * wb);
        CGPathAddLineToPoint(path, NULL, a.x - nx * wa, a.y - ny * wa);
        CGPathCloseSubpath(path);
    }
    return path;
}
- (void)aim {
    [CATransaction begin];
    [CATransaction setDisableActions:YES];
    self.ink.affineTransform = CGAffineTransformMake(self.zoom, 0, 0, self.zoom, self.originX, self.originY);
    [CATransaction commit];
}
@end

static IZMarks *g_marks;

static void show_marks(void) {
    if (!g_marks) {
        g_marks = [[IZMarks alloc] initWithFrame:iz_window().contentView.bounds];
        iz_put_above_pages(g_marks);
    }
}

static void hide_marks_if_idle(void) {
    if (g_marks.tool != TOOL_NONE || g_marks.ink.sublayers.count) return;
    [g_marks removeFromSuperview];
    g_marks = nil;
}

void iz_tool(uint64_t tool) {
    if (tool != TOOL_NONE) show_marks();
    [g_marks choose:tool];
    hide_marks_if_idle();
}

void iz_ink_view(double x, double y, double zoom) {
    if (!g_marks) return;
    if (g_marks.originX == x && g_marks.originY == y && g_marks.zoom == zoom) return;
    g_marks.originX = x;
    g_marks.originY = y;
    g_marks.zoom = zoom;
    [g_marks aim];
}

uint64_t iz_ink_clear(void) {
    NSArray *strokes = [g_marks.ink.sublayers copy];
    for (CALayer *stroke in strokes) [stroke removeFromSuperlayer];
    hide_marks_if_idle();
    return strokes.count;
}

@interface IZCamera : NSView <AVCaptureVideoDataOutputSampleBufferDelegate>
@property(strong) AVCaptureSession *session;
@property(strong) AVCaptureVideoDataOutput *frames;
@property(strong) IZPainter *painter;
@property(strong) CALayer *picture;
@property(strong) NSMutableArray *shown;
@property uint64_t layout;
@property NSPoint grab;
@property BOOL moved, dragged;
@property(strong) CAShapeLayer *rim;
@property uint64_t corner;
- (void)cut:(NSSize)size glide:(BOOL)glide;
@end

static IZCamera *g_camera;
static NSPanel *g_camera_panel;
static BOOL g_float_camera;
static uint64_t g_camera_wanted;
static NSRect g_card;
static double g_card_radius;
static NSPoint g_camera_spot = {1, 0};
static NSPanel *g_cover;
static CALayer *g_cover_picture;
static BOOL g_covering;
static IZGrade g_grade = {.v = {[GRADE_ZOOM] = 1, [GRADE_SIZE] = 0.26, [GRADE_CORNERS] = 0.2, [GRADE_OUTLINE] = 3, [GRADE_MIRROR] = 1}};

static BOOL camera_floats(uint64_t layout) { return layout == CAMERA_CIRCLE || layout == CAMERA_SQUARE; }
static NSRect camera_rect(uint64_t layout, NSRect room);
static NSRect camera_room(uint64_t layout);
static NSRect upright(NSRect r);
static void remember_spot(void);
static void dress_cover(void);

static BOOL card_is_private(void) { return g_grade.v[GRADE_CARD_PRIVATE] > 0.5; }

// What the person picked; nil means the system's own.
static NSString *g_camera_id, *g_mic_id;

static NSArray<AVCaptureDevice *> *devices_of(BOOL mic) {
    NSArray<AVCaptureDeviceType> *kinds;
    if (mic) {
        kinds = @[ AVCaptureDeviceTypeMicrophone ];
    } else {
        NSMutableArray *all = [NSMutableArray arrayWithObjects:AVCaptureDeviceTypeBuiltInWideAngleCamera, AVCaptureDeviceTypeExternal,
                                                               AVCaptureDeviceTypeContinuityCamera, AVCaptureDeviceTypeDeskViewCamera, nil];
        kinds = all;
    }
    return [AVCaptureDeviceDiscoverySession discoverySessionWithDeviceTypes:kinds
                                                                  mediaType:mic ? AVMediaTypeAudio : AVMediaTypeVideo
                                                                   position:AVCaptureDevicePositionUnspecified]
        .devices;
}

// The picked device if it is still plugged in, and otherwise the system's own.
static AVCaptureDevice *device_to_use(BOOL mic) {
    NSString *wanted = mic ? g_mic_id : g_camera_id;
    for (AVCaptureDevice *d in wanted ? devices_of(mic) : @[]) {
        if ([d.uniqueID isEqualToString:wanted]) return d;
    }
    return [AVCaptureDevice defaultDeviceWithMediaType:mic ? AVMediaTypeAudio : AVMediaTypeVideo];
}

uint64_t iz_devices(uint8_t *out, size_t cap) {
    NSMutableString *list = [NSMutableString new];
    for (int mic = 0; mic < 2; mic++) {
        NSString *usual = [AVCaptureDevice defaultDeviceWithMediaType:mic ? AVMediaTypeAudio : AVMediaTypeVideo].uniqueID;
        for (AVCaptureDevice *d in devices_of(mic)) {
            NSString *name = [[d.localizedName componentsSeparatedByCharactersInSet:NSCharacterSet.controlCharacterSet] componentsJoinedByString:@" "];
            [list appendFormat:@"%s\t%d\t%@\t%@\n", mic ? "m" : "c", [d.uniqueID isEqualToString:usual], d.uniqueID, name];
        }
    }
    NSData *bytes = [list dataUsingEncoding:NSUTF8StringEncoding];
    if (bytes.length > cap) return 0;
    memcpy(out, bytes.bytes, bytes.length);
    return bytes.length;
}

@implementation IZCamera
- (instancetype)initWithFrame:(NSRect)frame {
    self = [super initWithFrame:frame];
    self.wantsLayer = YES;
    self.layer.backgroundColor = shade(0x262626, 1);
    self.layer.masksToBounds = YES;
    self.layer.borderColor = shade(0xF2F2F2, 0.9);
    self.accessibilityElement = YES;
    self.accessibilityRole = NSAccessibilityImageRole;
    self.accessibilityLabel = @"Your camera";
    _painter = [IZPainter new];
    _shown = [NSMutableArray new];
    _picture = [CALayer layer];
    _picture.contentsGravity = kCAGravityResizeAspectFill;
    _picture.masksToBounds = YES;
    _picture.frame = self.bounds;
    _picture.autoresizingMask = kCALayerWidthSizable | kCALayerHeightSizable;
    [self.layer addSublayer:_picture];
    return self;
}
- (NSRect)hole {
    if (self.layout != CAMERA_CARD || NSIsEmptyRect(g_card)) return NSZeroRect;
    NSRect bounds = iz_window().contentView.bounds;
    NSRect board = NSMakeRect(g_card.origin.x, bounds.size.height - NSMaxY(g_card), g_card.size.width, g_card.size.height);
    NSRect room = camera_room(CAMERA_CARD);
    NSRect covered = g_float_camera ? room : [iz_window() convertRectToScreen:room];
    NSRect onscreen = [iz_window() convertRectToScreen:board];
    return NSOffsetRect(onscreen, -covered.origin.x, -covered.origin.y);
}
- (uint64_t)cornerAt:(NSPoint)p {
    NSRect hole = [self hole];
    if (NSIsEmptyRect(hole)) return 0;
    BOOL left = fabs(p.x - NSMinX(hole)) <= kCornerReach, right = fabs(p.x - NSMaxX(hole)) <= kCornerReach;
    BOOL top = fabs(p.y - NSMaxY(hole)) <= kCornerReach, bottom = fabs(p.y - NSMinY(hole)) <= kCornerReach;
    if (!(left || right) || !(top || bottom)) return 0;
    return top ? (left ? 1 : 2) : (left ? 3 : 4);
}
- (void)resetCursorRects {
    [super resetCursorRects];
    NSRect hole = [self hole];
    if (NSIsEmptyRect(hole)) return;
    [self addCursorRect:NSMakeRect(0, 0, NSMinX(hole), NSHeight(self.bounds)) cursor:NSCursor.openHandCursor];
    [self addCursorRect:NSMakeRect(NSMaxX(hole), 0, MAX(NSWidth(self.bounds) - NSMaxX(hole), 0), NSHeight(self.bounds)) cursor:NSCursor.openHandCursor];
    [self addCursorRect:NSMakeRect(NSMinX(hole), 0, NSWidth(hole), MAX(NSMinY(hole), 0)) cursor:NSCursor.openHandCursor];
    [self addCursorRect:NSMakeRect(NSMinX(hole), NSMaxY(hole), NSWidth(hole), MAX(NSHeight(self.bounds) - NSMaxY(hole), 0)) cursor:NSCursor.openHandCursor];
    for (int corner = 0; corner < 4; corner++) {
        NSPoint at = NSMakePoint(corner & 1 ? NSMaxX(hole) : NSMinX(hole), corner & 2 ? NSMaxY(hole) : NSMinY(hole));
        [self addCursorRect:NSMakeRect(at.x - kCornerReach, at.y - kCornerReach, kCornerReach * 2, kCornerReach * 2) cursor:NSCursor.crosshairCursor];
    }
}
- (NSView *)hitTest:(NSPoint)point {
    NSPoint p = [self convertPoint:point fromView:self.superview];
    if (NSPointInRect(p, [self hole]) && ![self cornerAt:p]) return nil;
    return [super hitTest:point];
}
- (void)cut:(NSSize)size glide:(BOOL)glide {
    dress_cover();
    NSRect hole = [self hole];
    [self.window invalidateCursorRectsForView:self];
    [CATransaction begin];
    [CATransaction setDisableActions:YES];
    if (NSIsEmptyRect(hole)) {
        self.layer.mask = nil;
        [self.rim removeFromSuperlayer];
        self.rim = nil;
        [CATransaction commit];
        return;
    }
    double radius = MIN(g_card_radius, MIN(hole.size.width, hole.size.height) / 2);
    CGPathRef rounded = CGPathCreateWithRoundedRect(hole, radius, radius, NULL);
    CGMutablePathRef around = CGPathCreateMutable();
    CGPathAddRect(around, NULL, CGRectMake(0, 0, size.width, size.height));
    CGPathAddPath(around, NULL, rounded);
    CAShapeLayer *mask = [self.layer.mask isKindOfClass:CAShapeLayer.class] ? (CAShapeLayer *)self.layer.mask : nil;
    CGPathRef before = mask ? CGPathRetain(mask.path) : NULL;
    if (!mask) {
        mask = [CAShapeLayer layer];
        mask.fillRule = kCAFillRuleEvenOdd;
        self.layer.mask = mask;
    }
    if (!self.rim) {
        self.rim = [CAShapeLayer layer];
        self.rim.fillColor = NULL;
        [self.layer addSublayer:self.rim];
    }
    mask.path = around;
    self.rim.path = rounded;
    self.rim.strokeColor = card_is_private() ? shade(0x1668DC, 0.9) : shade(0xF2F2F2, 0.9);
    self.rim.lineWidth = (card_is_private() ? MAX(g_grade.v[GRADE_OUTLINE], 3) : g_grade.v[GRADE_OUTLINE]) * 2;
    if (glide && before) {
        CABasicAnimation *move = [CABasicAnimation animationWithKeyPath:@"path"];
        move.fromValue = (__bridge id)before;
        move.duration = 0.45;
        move.timingFunction = [CAMediaTimingFunction functionWithControlPoints:0.2:0.9:0.25:1];
        [mask addAnimation:move forKey:@"path"];
    }
    CGPathRelease(before);
    CGPathRelease(around);
    CGPathRelease(rounded);
    [CATransaction commit];
}
- (void)begin {
    AVCaptureDevice *device = device_to_use(NO);
    AVCaptureDeviceInput *input = device ? [AVCaptureDeviceInput deviceInputWithDevice:device error:nil] : nil;
    if (!input) {
        iz_emit_at(IZ_CAMERA_REFUSED, 0, 0, 0, 0, @"No camera was found. Connect one, then turn the camera on again.");
        return;
    }
    self.session = [AVCaptureSession new];
    if ([self.session canSetSessionPreset:AVCaptureSessionPreset1920x1080]) self.session.sessionPreset = AVCaptureSessionPreset1920x1080;
    if ([self.session canAddInput:input]) [self.session addInput:input];
    self.frames = [AVCaptureVideoDataOutput new];
    self.frames.videoSettings = @{(id)kCVPixelBufferPixelFormatTypeKey : @(kCVPixelFormatType_32BGRA)};
    self.frames.alwaysDiscardsLateVideoFrames = YES;
    [self.frames setSampleBufferDelegate:self queue:dispatch_queue_create("infinitzoom.camera", DISPATCH_QUEUE_SERIAL)];
    if ([self.session canAddOutput:self.frames]) [self.session addOutput:self.frames];
    AVCaptureSession *session = self.session;
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
        [session startRunning];
    });
}
- (void)end {
    AVCaptureSession *session = self.session;
    [self.frames setSampleBufferDelegate:nil queue:nil];
    self.session = nil;
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
        [session stopRunning];
    });
}
- (void)captureOutput:(AVCaptureOutput *)output didOutputSampleBuffer:(CMSampleBufferRef)sample fromConnection:(AVCaptureConnection *)connection {
    @autoreleasepool {
        CVPixelBufferRef frame = CMSampleBufferGetImageBuffer(sample);
        id painted = frame ? CFBridgingRelease([self.painter paint:frame]) : nil;
        if (!painted) return;
        dispatch_async(dispatch_get_main_queue(), ^{
            [self show:painted];
        });
    }
}
- (void)show:(id)painted {
    [self.shown addObject:painted];
    if (self.shown.count > 3) [self.shown removeObjectAtIndex:0];
    [CATransaction begin];
    [CATransaction setDisableActions:YES];
    id surface = (__bridge id)CVPixelBufferGetIOSurface((__bridge CVPixelBufferRef)painted);
    self.picture.contents = surface;
    g_cover_picture.contents = surface;
    [CATransaction commit];
}
- (void)resizeWithOldSuperviewSize:(NSSize)old {
    if (g_float_camera) {
        [super resizeWithOldSuperviewSize:old];
        return;
    }
    self.frame = upright(camera_rect(self.layout, camera_room(self.layout)));
    [self dress];
}
- (void)dress {
    [self dressAt:self.bounds.size];
}
- (void)dressAt:(NSSize)size {
    BOOL square = self.layout == CAMERA_SQUARE;
    double half = MIN(size.width, size.height) / 2;
    self.layer.cornerCurve = square ? kCACornerCurveContinuous : kCACornerCurveCircular;
    self.layer.cornerRadius = self.layout == CAMERA_CIRCLE ? half : square ? half * g_grade.v[GRADE_CORNERS] : 0;
    self.layer.borderWidth = camera_floats(self.layout) ? g_grade.v[GRADE_OUTLINE] : 0;
    double dense = self.window.backingScaleFactor ?: 2;
    [self.painter use:g_grade target:CGSizeMake(size.width * dense, size.height * dense)];
    [self cut:size glide:NO];
}
- (BOOL)acceptsFirstMouse:(NSEvent *)event {
    return YES;
}
- (void)rightMouseDown:(NSEvent *)event {
    iz_emit_at(IZ_CAMERA_MENU, 0, 0, 0, 0, @"");
}
- (void)mouseDown:(NSEvent *)event {
    self.grab = event.locationInWindow;
    self.corner = [self cornerAt:[self convertPoint:event.locationInWindow fromView:nil]];
    self.moved = (event.modifierFlags & NSEventModifierFlagControl) != 0;
    if (self.moved) [self rightMouseDown:event];
}
- (void)mouseDragged:(NSEvent *)event {
    if (self.layout == CAMERA_CARD) {
        NSPoint at = event.locationInWindow;
        self.moved = YES;
        iz_emit_at(IZ_CARD_DRAGGED, self.corner, at.x - self.grab.x, self.grab.y - at.y, 0, @"");
        self.grab = at;
        return;
    }
    if (!camera_floats(self.layout)) return;
    self.moved = YES;
    self.dragged = YES;
    if ([self.window isKindOfClass:NSPanel.class]) {
        [self.window performWindowDragWithEvent:event];
        return;
    }
    NSPoint p = event.locationInWindow;
    NSRect f = self.frame;
    f.origin.x += p.x - self.grab.x;
    f.origin.y += (p.y - self.grab.y) * (self.superview.isFlipped ? -1 : 1);
    self.frame = f;
    self.grab = p;
}
- (void)mouseUp:(NSEvent *)event {
    if (!g_float_camera) remember_spot();
    if (!self.moved && self.layout != CAMERA_CARD) iz_emit_at(IZ_CAMERA_NEXT, 0, 0, 0, 0, @"");
}
@end

static NSRect upright(NSRect r) {
    NSView *root = iz_window().contentView;
    if (!g_float_camera && root.isFlipped) r.origin.y = root.bounds.size.height - NSMaxY(r);
    return r;
}

static double along(double spot, double from, double room, double side) {
    return round(from + kCameraMargin + spot * MAX(room - side - kCameraMargin * 2, 0));
}

static NSRect camera_rect(uint64_t layout, NSRect room) {
    if (layout == CAMERA_FULL || layout == CAMERA_CARD) return room;
    if (layout == CAMERA_SIDE) {
        double w = round(room.size.width * 0.28);
        return NSMakeRect(NSMaxX(room) - w, room.origin.y, w, room.size.height);
    }
    double shorter = MIN(room.size.width, room.size.height);
    double side = round(MIN(shorter * g_grade.v[GRADE_SIZE], shorter - kCameraMargin * 2));
    return NSMakeRect(along(g_camera_spot.x, room.origin.x, room.size.width, side), along(g_camera_spot.y, room.origin.y, room.size.height, side), side, side);
}

static NSRect window_room(uint64_t layout) {
    NSRect room = iz_window().contentView.bounds;
    if (!camera_floats(layout) || iz_is_presenting()) return room;
    room.origin.y += kToolbarRoom;
    room.size.height -= kToolbarRoom;
    return room;
}

static NSRect camera_room(uint64_t layout) {
    if (!g_float_camera) return window_room(layout);
    NSScreen *screen = iz_window().screen ?: NSScreen.mainScreen;
    return camera_floats(layout) ? screen.visibleFrame : screen.frame;
}

static double spot_on(double at, double from, double room, double side) {
    double free = room - side - kCameraMargin * 2;
    return free > 0 ? MIN(MAX((at - from - kCameraMargin) / free, 0), 1) : 0.5;
}

static void remember_spot(void) {
    if (!g_camera.dragged) return;
    g_camera.dragged = NO;
    NSRect room = camera_room(g_camera.layout);
    NSRect f = g_float_camera ? g_camera_panel.frame : upright(g_camera.frame);
    g_camera_spot = NSMakePoint(spot_on(f.origin.x, room.origin.x, room.size.width, f.size.width),
                                spot_on(f.origin.y, room.origin.y, room.size.height, f.size.height));
}

NSRect iz_camera_place(void) {
    if (!g_camera) {
        NSRect place = camera_rect(g_camera_wanted, camera_room(g_camera_wanted));
        return g_float_camera ? place : [iz_window() convertRectToScreen:place];
    }
    return [g_camera.window convertRectToScreen:[g_camera convertRect:g_camera.bounds toView:nil]];
}

static void lay_out_camera(BOOL animated) {
    if (!g_camera) return;
    remember_spot();
    uint64_t layout = g_camera_wanted;
    NSRect target = upright(camera_rect(layout, camera_room(layout)));
    g_camera.layout = layout;
    [NSAnimationContext runAnimationGroup:^(NSAnimationContext *context) {
        context.duration = animated ? 0.45 : 0;
        context.allowsImplicitAnimation = animated;
        context.timingFunction = [CAMediaTimingFunction functionWithControlPoints:0.2:0.9:0.25:1];
        if (g_float_camera && animated) {
            [g_camera_panel.animator setFrame:target display:YES];
        } else if (g_float_camera) {
            [g_camera_panel setFrame:target display:YES];
        } else if (animated) {
            g_camera.animator.frame = target;
        } else {
            g_camera.frame = target;
        }
        [g_camera dressAt:target.size];
    }
                        completionHandler:nil];
}

static NSPanel *floating_panel(NSRect frame, NSWindowStyleMask extra) {
    NSPanel *panel = [[NSPanel alloc] initWithContentRect:frame
                                                styleMask:NSWindowStyleMaskNonactivatingPanel | extra
                                                  backing:NSBackingStoreBuffered
                                                    defer:NO];
    panel.level = NSStatusWindowLevel;
    panel.collectionBehavior = NSWindowCollectionBehaviorCanJoinAllSpaces | NSWindowCollectionBehaviorFullScreenAuxiliary;
    panel.hidesOnDeactivate = NO;
    panel.releasedWhenClosed = NO;
    panel.animationBehavior = NSWindowAnimationBehaviorNone;
    return panel;
}

static void keep_camera_in_recording(void);

static void place_camera(void) {
    if (!g_camera) return;
    [g_camera removeFromSuperview];
    [g_camera_panel orderOut:nil];
    g_camera_panel = nil;
    g_camera.layout = g_camera_wanted;
    NSRect frame = camera_rect(g_camera_wanted, camera_room(g_camera_wanted));
    if (g_float_camera) {
        g_camera_panel = floating_panel(frame, NSWindowStyleMaskBorderless);
        g_camera_panel.opaque = NO;
        g_camera_panel.backgroundColor = NSColor.clearColor;
        g_camera.frame = NSMakeRect(0, 0, frame.size.width, frame.size.height);
        g_camera.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
        g_camera_panel.contentView = g_camera;
        [g_camera_panel orderFrontRegardless];
        keep_camera_in_recording();
    } else {
        g_camera.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
        g_camera.frame = frame;
        iz_put_above_pages(g_camera);
    }
    lay_out_camera(NO);
}

static void open_camera(void) {
    if (g_camera || g_camera_wanted == CAMERA_OFF) return;
    g_camera = [[IZCamera alloc] initWithFrame:NSMakeRect(0, 0, 200, 200)];
    place_camera();
    [g_camera begin];
}

void iz_camera_window(double x, double y, double w, double h, double radius, uint64_t glide) {
    g_card = NSMakeRect(x, y, w, h);
    g_card_radius = radius;
    [g_camera cut:g_camera.bounds.size glide:glide != 0];
}

void iz_camera(uint64_t layout) {
    g_camera_wanted = layout;
    if (layout != CAMERA_CARD) g_card = NSZeroRect;
    if (layout == CAMERA_OFF) {
        [g_camera end];
        [g_camera removeFromSuperview];
        [g_camera_panel orderOut:nil];
        g_camera_panel = nil;
        g_camera = nil;
        dress_cover();
        return;
    }
    if (g_camera) {
        lay_out_camera(YES);
        return;
    }
    [AVCaptureDevice requestAccessForMediaType:AVMediaTypeVideo
                             completionHandler:^(BOOL granted) {
                                 dispatch_async(dispatch_get_main_queue(), ^{
                                     if (granted) {
                                         open_camera();
                                     } else {
                                         iz_emit_at(IZ_CAMERA_REFUSED, 0, 0, 0, 0,
                                                    @"Camera access is off. Turn it on in System Settings, Privacy & Security, Camera.");
                                     }
                                 });
                             }];
}

void iz_use_device(uint64_t mic, const uint8_t *id, size_t len) {
    NSString *picked = len ? iz_text(id, len) : nil;
    if (mic) {
        g_mic_id = picked;
        return;
    }
    if (picked == g_camera_id || [picked isEqualToString:g_camera_id]) return;
    g_camera_id = picked;
    if (!g_camera) return;
    [g_camera end];
    [g_camera begin];
}

void iz_camera_look(const double *numbers, size_t count) {
    if (count != GRADE_COUNT) return;
    IZGrade old = g_grade;
    memcpy(g_grade.v, numbers, sizeof(g_grade.v));
    if (old.v[GRADE_SIZE] != g_grade.v[GRADE_SIZE]) {
        lay_out_camera(NO);
    } else {
        [CATransaction begin];
        [CATransaction setDisableActions:YES];
        [g_camera dress];
        [CATransaction commit];
    }
}

@implementation IZPiece
@end

typedef NS_ENUM(int, IZReel) { IZReelCounting, IZReelRolling, IZReelClosing, IZReelPaused, IZReelJoining };

@interface IZRecorder : NSObject <SCRecordingOutputDelegate, SCStreamDelegate>
@property(strong) SCStream *stream;
@property(strong) SCRecordingOutput *output;
@property(strong) NSURL *file;
@property(strong) NSPanel *panel;
@property(strong) NSTextField *clock;
@property(strong) NSTimer *timer;
@property(strong) NSButton *pause, *retake;
@property(strong) NSMutableArray<IZPiece *> *pieces;
@property IZReel reel;
@property double cut, rolledAt;
@property BOOL whole, mic, pointer, done, cancelled, stopping, again;
// Set while going live: the address, the sender, and why it stopped if it did by itself.
@property(strong) NSString *url, *broke;
@property(strong) IZLive *live;
@property int left, made;
@end

static IZRecorder *g_recorder;
static NSPanel *g_script_panel;

static void open_cover(NSRect frame) {
    g_cover = floating_panel(frame, NSWindowStyleMaskBorderless);
    g_cover.level = NSNormalWindowLevel - 1;
    g_cover.ignoresMouseEvents = YES;
    g_cover.hasShadow = NO;
    NSView *body = [[NSView alloc] initWithFrame:NSMakeRect(0, 0, frame.size.width, frame.size.height)];
    body.wantsLayer = YES;
    body.layer.backgroundColor = shade(0x262626, 1);
    g_cover_picture = [CALayer layer];
    g_cover_picture.contentsGravity = kCAGravityResizeAspectFill;
    g_cover_picture.masksToBounds = YES;
    g_cover_picture.frame = body.bounds;
    g_cover_picture.autoresizingMask = kCALayerWidthSizable | kCALayerHeightSizable;
    [body.layer addSublayer:g_cover_picture];
    g_cover.contentView = body;
    static id follow;
    if (follow) return;
    follow = [NSNotificationCenter.defaultCenter addObserverForName:NSWindowDidMoveNotification
                                                            object:iz_window()
                                                             queue:nil
                                                        usingBlock:^(NSNotification *note) {
                                                            dress_cover();
                                                        }];
}

static void close_cover(void) {
    [g_cover orderOut:nil];
    g_cover = nil;
    g_cover_picture = nil;
}

// A window behind every normal one that holds only the camera. It is what gets recorded while the card is private.
static void dress_cover(void) {
    BOOL wanted = g_camera && g_camera_wanted == CAMERA_CARD && card_is_private();
    if (wanted) {
        NSRect frame = g_float_camera ? camera_room(CAMERA_CARD) : iz_window().frame;
        if (!g_cover) open_cover(frame);
        [g_cover setFrame:frame display:YES];
        [g_cover orderFrontRegardless];
    }
    // A recording may still be reading this window, so it is only hidden until the take ends.
    g_cover.alphaValue = wanted ? 1 : 0;
    if (!wanted && !g_recorder) close_cover();
    if (wanted == g_covering) return;
    g_covering = wanted;
    keep_camera_in_recording();
}

@implementation IZRecorder
- (void)begin {
    self.pieces = [NSMutableArray new];
    self.cut = -1;
    [self showControls];
    [self countDown];
}
- (void)countDown {
    self.reel = IZReelCounting;
    self.left = 3;
    [self count];
    [self.timer invalidate];
    self.timer = [NSTimer scheduledTimerWithTimeInterval:1 target:self selector:@selector(count) userInfo:nil repeats:YES];
    [self dressButtons];
}
- (void)count {
    if (self.left > 0) {
        self.clock.stringValue = [NSString stringWithFormat:@"Starts in %d", self.left];
        self.left--;
        return;
    }
    [self.timer invalidate];
    self.clock.stringValue = @"Starting";
    if (self.stream) {
        [self roll];
    } else {
        [self findSource];
    }
}
- (void)dressButtons {
    BOOL paused = self.reel == IZReelPaused;
    self.pause.title = paused ? @"Resume" : @"Pause";
    BOOL takes = !self.url && (paused || self.reel == IZReelRolling);
    self.pause.enabled = takes;
    self.retake.enabled = takes;
}
- (NSURL *)pieceFile {
    NSString *name = [NSString stringWithFormat:@".%@ part %d.mp4", self.file.lastPathComponent.stringByDeletingPathExtension, ++self.made];
    return [self.file.URLByDeletingLastPathComponent URLByAppendingPathComponent:name];
}
- (double)kept {
    double all = 0;
    for (IZPiece *p in self.pieces) all += p.keep;
    return all;
}
- (double)time {
    return [self kept] + (self.reel == IZReelRolling ? CACurrentMediaTime() - self.rolledAt : 0);
}
- (void)trimTo:(double)at {
    double start = 0;
    NSMutableArray *kept = [NSMutableArray new];
    for (IZPiece *p in self.pieces) {
        double room = at - start;
        start += p.keep;
        p.keep = MIN(p.keep, room);
        if (p.keep > 0.05) {
            [kept addObject:p];
        } else {
            [NSFileManager.defaultManager removeItemAtURL:p.file error:nil];
        }
    }
    self.pieces = kept;
}
- (void)roll {
    SCRecordingOutputConfiguration *target = [SCRecordingOutputConfiguration new];
    target.outputURL = [self pieceFile];
    if (@available(macOS 27.0, *)) target.mixesAudioWithMicrophone = YES;
    self.output = [[SCRecordingOutput alloc] initWithConfiguration:target delegate:self];
    IZPiece *piece = [IZPiece new];
    piece.file = target.outputURL;
    [self.pieces addObject:piece];
    NSError *refused = nil;
    if (![self.stream addRecordingOutput:self.output error:&refused]) [self failWith:refused.localizedDescription];
}
- (void)holdReel {
    if (self.reel != IZReelRolling) return;
    self.reel = IZReelClosing;
    [self.timer invalidate];
    self.clock.stringValue = @"Pausing";
    [self dressButtons];
    NSError *error = nil;
    if (![self.stream removeRecordingOutput:self.output error:&error]) [self failWith:error.localizedDescription];
}
- (void)restAt:(NSString *)label {
    self.reel = IZReelPaused;
    self.clock.stringValue = label;
    [self dressButtons];
    iz_emit_at(IZ_RECORDING, 0, 0, 0, 3, @"");
}
- (void)pieceClosed {
    IZPiece *last = self.pieces.lastObject;
    last.keep = CMTimeGetSeconds([AVURLAsset assetWithURL:last.file].duration);
    if (!isfinite(last.keep)) last.keep = 0;
    if (self.cut >= 0) [self trimTo:self.cut];
    self.cut = -1;
    self.output = nil;
    if (self.stopping) {
        [self join];
        return;
    }
    [self restAt:@"Paused"];
    if (self.again) {
        self.again = NO;
        [self countDown];
    }
}
- (void)togglePause {
    if (self.reel == IZReelPaused) {
        [self countDown];
    } else {
        [self holdReel];
    }
}
- (void)askStop {
    iz_emit_at(IZ_STOP_ASKED, 0, 0, 0, 0, @"");
}
// The stream stopped by itself: keep the copy, then say why.
- (void)liveBroke:(NSString *)why {
    if (self.done) return;
    if (self.reel != IZReelRolling) {
        [self failWith:why];
        return;
    }
    self.broke = why;
    [self finish];
}
- (void)askRetake {
    iz_emit_at(IZ_RETAKE, 0, 0, 0, 0, @"");
}
- (void)retakeFrom:(double)at {
    if (self.reel == IZReelPaused) {
        [self trimTo:at];
        [self countDown];
    } else if (self.reel == IZReelRolling) {
        self.cut = at;
        self.again = YES;
        [self holdReel];
    }
}
- (void)join {
    self.reel = IZReelJoining;
    self.clock.stringValue = @"Saving";
    [self dressButtons];
    NSArray<IZPiece *> *pieces = [self.pieces copy];
    if (!pieces.count) {
        [self closeWith:0 text:@""];
        return;
    }
    void (^progress)(double) = ^(double part) {
        int percent = (int)(MIN(MAX(part, 0), 1) * 100);
        dispatch_async(dispatch_get_main_queue(), ^{
            if (!self.done) self.clock.stringValue = [NSString stringWithFormat:@"Saving %d%%", percent];
        });
    };
    iz_join(pieces, self.file, progress, ^(NSString *problem) {
        if (problem) {
            [self failWith:[NSString stringWithFormat:@"%@ The parts are still in the recordings folder as hidden files.", problem]];
            return;
        }
        for (IZPiece *p in pieces) [NSFileManager.defaultManager removeItemAtURL:p.file error:nil];
        if (self.broke) {
            [self closeWith:-1 text:[self.broke stringByAppendingString:@" A copy of what you recorded is in your recordings folder."]];
            return;
        }
        [self closeWith:2 text:self.file.path];
    });
}
- (void)showControls {
    NSRect room = (iz_window().screen ?: NSScreen.mainScreen).visibleFrame;
    NSRect frame = NSMakeRect(NSMidX(room) - 185, NSMaxY(room) - 58, 370, 46);
    self.panel = floating_panel(frame, NSWindowStyleMaskBorderless);
    self.panel.movableByWindowBackground = YES;
    self.panel.opaque = NO;
    self.panel.backgroundColor = NSColor.clearColor;
    NSView *body = [[NSView alloc] initWithFrame:NSMakeRect(0, 0, 370, 46)];
    body.wantsLayer = YES;
    body.layer.backgroundColor = shade(0x262626, 1);
    body.layer.cornerRadius = 12;
    NSView *dot = [[NSView alloc] initWithFrame:NSMakeRect(16, 18, 10, 10)];
    dot.wantsLayer = YES;
    dot.layer.backgroundColor = shade(0xFF4B3A, 1);
    dot.layer.cornerRadius = 5;
    self.clock = [NSTextField labelWithString:@""];
    self.clock.frame = NSMakeRect(34, 13, 100, 20);
    self.clock.font = iz_font(NO, 14);
    self.clock.textColor = [NSColor colorWithSRGBRed:0.95 green:0.95 blue:0.95 alpha:1];
    NSButton *stop = [NSButton buttonWithTitle:@"Stop" target:self action:@selector(askStop)];
    stop.frame = NSMakeRect(300, 8, 62, 30);
    stop.bezelColor = [NSColor colorWithCGColor:shade(0xFF4B3A, 1)];
    self.pause = [NSButton buttonWithTitle:@"Pause" target:self action:@selector(togglePause)];
    self.pause.frame = NSMakeRect(134, 8, 80, 30);
    self.pause.toolTip = @"Pause or resume (K)";
    self.retake = [NSButton buttonWithTitle:@"Retake" target:self action:@selector(askRetake)];
    self.retake.frame = NSMakeRect(217, 8, 80, 30);
    self.retake.toolTip = @"Record this card again (J)";
    for (NSView *v in @[ dot, self.clock, self.pause, self.retake, stop ]) [body addSubview:v];
    self.panel.contentView = body;
    [self.panel orderFrontRegardless];
}
- (void)findSource {
    if (self.cancelled) return;
    void (^found)(SCShareableContent *, NSError *) = ^(SCShareableContent *content, NSError *error) {
        dispatch_async(dispatch_get_main_queue(), ^{
            [self capture:content error:error];
        });
    };
    if (self.whole) {
        [SCShareableContent getShareableContentWithCompletionHandler:found];
    } else {
        [SCShareableContent getCurrentProcessShareableContentWithCompletionHandler:found];
    }
}
- (NSArray<SCWindow *> *)filmedWindows:(SCShareableContent *)content {
    NSMutableArray *filmed = [NSMutableArray new];
    for (SCWindow *w in content.windows) {
        if (w.windowID == iz_window().windowNumber || (g_camera_panel && w.windowID == g_camera_panel.windowNumber)) [filmed addObject:w];
    }
    return filmed;
}
- (NSArray<SCRunningApplication *> *)ownApp:(SCShareableContent *)content {
    for (SCRunningApplication *app in content.applications) {
        if (app.processID == NSProcessInfo.processInfo.processIdentifier) return @[ app ];
    }
    return @[];
}
- (void)refilter {
    if (!self.stream) return;
    void (^found)(SCShareableContent *, NSError *) = ^(SCShareableContent *content, NSError *error) {
        dispatch_async(dispatch_get_main_queue(), ^{
            SCContentFilter *filter = content && !self.done ? [self filterFor:content] : nil;
            if (filter) [self.stream updateContentFilter:filter completionHandler:nil];
        });
    };
    if (self.whole) {
        [SCShareableContent getShareableContentWithCompletionHandler:found];
    } else {
        [SCShareableContent getCurrentProcessShareableContentWithCompletionHandler:found];
    }
}
- (SCContentFilter *)filterFor:(SCShareableContent *)content {
    if (!self.whole || g_covering) {
        NSWindow *filmed = g_covering ? g_cover : iz_window();
        for (SCWindow *w in content.windows) {
            if (w.windowID == filmed.windowNumber) return [[SCContentFilter alloc] initWithDesktopIndependentWindow:w];
        }
        return nil;
    }
    NSNumber *number = (iz_window().screen ?: NSScreen.mainScreen).deviceDescription[@"NSScreenNumber"];
    for (SCDisplay *d in content.displays) {
        if (d.displayID == number.unsignedIntValue) {
            return [[SCContentFilter alloc] initWithDisplay:d excludingApplications:[self ownApp:content] exceptingWindows:[self filmedWindows:content]];
        }
    }
    return nil;
}
- (void)capture:(SCShareableContent *)content error:(NSError *)error {
    if (self.cancelled) return;
    SCContentFilter *filter = content ? [self filterFor:content] : nil;
    if (!filter) {
        [self failWith:self.whole ? @"Recording the whole screen needs permission. Turn on infinitZoom in System Settings, Privacy & Security, "
                                    @"Screen & System Audio Recording, then try again."
                                  : (error.localizedDescription ?: @"The window couldn't be found.")];
        return;
    }
    SCStreamConfiguration *setup = [SCStreamConfiguration new];
    double w = filter.contentRect.size.width * filter.pointPixelScale, h = filter.contentRect.size.height * filter.pointPixelScale;
    double shrink = MIN(1, 3840 / MAX(w, h));
    setup.width = (size_t)(floor(w * shrink / 2) * 2);
    setup.height = (size_t)(floor(h * shrink / 2) * 2);
    setup.minimumFrameInterval = CMTimeMake(1, 60);
    setup.scalesToFit = YES;
    setup.showsCursor = self.pointer;
    setup.capturesAudio = YES;
    setup.excludesCurrentProcessAudio = NO;
    setup.captureMicrophone = self.mic;
    if (self.mic) setup.microphoneCaptureDeviceID = device_to_use(YES).uniqueID;
    setup.ignoreShadowsSingleWindow = YES;
    setup.queueDepth = 6;
    if (self.url) {
        // Sites take 1080p at 30 frames; anything more is wasted upload.
        double fit = MIN(1, MIN(1920 / w, 1080 / h));
        setup.width = (size_t)(floor(w * fit / 2) * 2);
        setup.height = (size_t)(floor(h * fit / 2) * 2);
        setup.minimumFrameInterval = CMTimeMake(1, 30);
        setup.sampleRate = 48000;
        setup.channelCount = 2;
    }
    [NSFileManager.defaultManager createDirectoryAtURL:self.file.URLByDeletingLastPathComponent
                           withIntermediateDirectories:YES
                                            attributes:nil
                                                 error:nil];
    self.stream = [[SCStream alloc] initWithFilter:filter configuration:setup delegate:self];
    [self roll];
    if (self.done) return;
    if (self.url) {
        __weak IZRecorder *weak = self;
        self.live = [[IZLive alloc] initWithURL:self.url width:(int)setup.width height:(int)setup.height broke:^(NSString *why) {
            [weak liveBroke:why];
        }];
        NSError *refused = nil;
        BOOL fed = [self.stream addStreamOutput:self.live type:SCStreamOutputTypeScreen sampleHandlerQueue:self.live.queue error:&refused] &&
                   [self.stream addStreamOutput:self.live type:SCStreamOutputTypeAudio sampleHandlerQueue:self.live.queue error:&refused] &&
                   (!self.mic || [self.stream addStreamOutput:self.live type:SCStreamOutputTypeMicrophone sampleHandlerQueue:self.live.queue error:&refused]);
        if (!fed) return [self failWith:refused.localizedDescription];
        [self.live start];
    }
    [self.stream startCaptureWithCompletionHandler:^(NSError *problem) {
        if (!problem) return;
        dispatch_async(dispatch_get_main_queue(), ^{
            [self failWith:problem.localizedDescription];
        });
    }];
}
- (void)recordingOutputDidStartRecording:(SCRecordingOutput *)output {
    double now = CACurrentMediaTime();
    dispatch_async(dispatch_get_main_queue(), ^{
        if (output != self.output || self.done) return;
        self.reel = IZReelRolling;
        self.rolledAt = now;
        [self dressButtons];
        iz_emit_at(IZ_RECORDING, 0, 0, 0, 1, @"");
        if (self.stopping) [self finish];
        self.timer = [NSTimer scheduledTimerWithTimeInterval:0.5 target:self selector:@selector(tick) userInfo:nil repeats:YES];
        [self tick];
    });
}
- (void)tick {
    if (self.reel != IZReelRolling) return;
    int all = (int)[self time];
    self.clock.stringValue = [NSString stringWithFormat:@"%@%d:%02d", self.url ? @"Live " : @"", all / 60, all % 60];
}
- (void)recordingOutput:(SCRecordingOutput *)output didFailWithError:(NSError *)error {
    dispatch_async(dispatch_get_main_queue(), ^{
        [self failWith:error.localizedDescription];
    });
}
- (void)stream:(SCStream *)stream didStopWithError:(NSError *)error {
    dispatch_async(dispatch_get_main_queue(), ^{
        if (self.done || self.stopping) return;
        if (!self.pieces.count) {
            [self failWith:error.localizedDescription];
            return;
        }
        [self.timer invalidate];
        self.stopping = YES;
        self.clock.stringValue = @"Saving";
        if (!self.output) [self join];
    });
}
- (void)recordingOutputDidFinishRecording:(SCRecordingOutput *)output {
    dispatch_async(dispatch_get_main_queue(), ^{
        if (output == self.output && !self.done) [self pieceClosed];
    });
}
- (void)finish {
    if (self.done || self.cancelled || self.reel == IZReelJoining) return;
    [self.timer invalidate];
    if (!self.stream) {
        self.cancelled = YES;
        [self closeWith:0 text:@""];
        return;
    }
    BOOL closed = self.reel == IZReelPaused || (self.reel == IZReelCounting && !self.output);
    self.stopping = YES;
    self.again = NO;
    self.clock.stringValue = @"Saving";
    if (closed) {
        [self.stream stopCaptureWithCompletionHandler:^(NSError *error){}];
        [self join];
    } else if (self.reel == IZReelRolling) {
        [self holdReel];
    }
}
- (void)failWith:(NSString *)why {
    [self closeWith:-1 text:why];
}
- (void)closeWith:(double)state text:(NSString *)text {
    if (self.done) return;
    self.done = YES;
    [self.timer invalidate];
    [self.live stop];
    self.live = nil;
    [self.stream stopCaptureWithCompletionHandler:^(NSError *error){}];
    [self.panel orderOut:nil];
    self.panel = nil;
    if (g_recorder == self) g_recorder = nil;
    if (g_float_camera) {
        remember_spot();
        g_float_camera = NO;
        place_camera();
    }
    dress_cover();
    iz_emit_at(IZ_RECORDING, 0, 0, 0, state, text);
}
@end

static void keep_camera_in_recording(void) { [g_recorder refilter]; }

void iz_record_start(const uint8_t *path, size_t len, const uint8_t *stream, size_t stream_len, uint64_t whole, uint64_t mic, uint64_t pointer) {
    if (g_recorder) return;
    IZRecorder *r = [IZRecorder new];
    r.url = stream_len ? iz_text(stream, stream_len) : nil;
    r.file = [NSURL fileURLWithPath:iz_text(path, len)];
    r.whole = whole != 0;
    r.pointer = pointer != 0;
    g_recorder = r;
    if (r.whole) {
        CGRequestScreenCaptureAccess();
        remember_spot();
        g_float_camera = YES;
        place_camera();
    }
    if (!mic) {
        [r begin];
        return;
    }
    [AVCaptureDevice requestAccessForMediaType:AVMediaTypeAudio
                             completionHandler:^(BOOL granted) {
                                 dispatch_async(dispatch_get_main_queue(), ^{
                                     if (r.done) return;
                                     r.mic = granted;
                                     if (granted) {
                                         [r begin];
                                     } else {
                                         [r failWith:@"Microphone access is off. Turn it on in System Settings, Privacy & Security, "
                                                     @"Microphone, or record without sound."];
                                     }
                                 });
                             }];
}

void iz_record_stop(void) { [g_recorder finish]; }

void iz_record_pause(void) {
    if (!g_recorder.url) [g_recorder holdReel];
}

void iz_record_resume(void) {
    if (!g_recorder.url && g_recorder.reel == IZReelPaused) [g_recorder countDown];
}

void iz_record_cut(double at) {
    if (!g_recorder.url) [g_recorder retakeFrom:at];
}

double iz_record_time(void) { return g_recorder ? [g_recorder time] : 0; }

void iz_record_settle(void) {
    IZRecorder *r = g_recorder;
    [r finish];
    NSDate *limit = [NSDate dateWithTimeIntervalSinceNow:30];
    while (r && !r.done && (r.reel == IZReelJoining || limit.timeIntervalSinceNow > 0)) {
        [NSRunLoop.currentRunLoop runMode:NSDefaultRunLoopMode beforeDate:[NSDate dateWithTimeIntervalSinceNow:0.05]];
    }
}

void iz_reveal(const uint8_t *path, size_t len) {
    [NSWorkspace.sharedWorkspace activateFileViewerSelectingURLs:@[ [NSURL fileURLWithPath:iz_text(path, len)] ]];
}

uint64_t iz_recording_path(const uint8_t *name, size_t len, uint8_t *out, size_t cap) {
    NSURL *movies = [NSFileManager.defaultManager URLsForDirectory:NSMoviesDirectory inDomains:NSUserDomainMask].firstObject;
    NSString *chosen = NSProcessInfo.processInfo.environment[@"INFINITZOOM_RECORDINGS"];
    NSURL *folder = chosen ? [NSURL fileURLWithPath:chosen] : [movies URLByAppendingPathComponent:@"infinitZoom"];
    NSDateFormatter *format = [NSDateFormatter new];
    format.dateFormat = @"yyyy-MM-dd HH.mm.ss";
    NSString *clean = [[iz_text(name, len) componentsSeparatedByCharactersInSet:[NSCharacterSet characterSetWithCharactersInString:@"/:\\"]]
        componentsJoinedByString:@"-"];
    NSString *file = [NSString stringWithFormat:@"%@ %@.mp4", clean, [format stringFromDate:NSDate.date]];
    NSData *bytes = [[folder URLByAppendingPathComponent:file].path dataUsingEncoding:NSUTF8StringEncoding];
    if (bytes.length > cap) return 0;
    memcpy(out, bytes.bytes, bytes.length);
    return bytes.length;
}

@interface IZSidePanel : NSPanel
@end
@implementation IZSidePanel
- (BOOL)performKeyEquivalent:(NSEvent *)event {
    NSEventModifierFlags held = event.modifierFlags & (NSEventModifierFlagCommand | NSEventModifierFlagShift | NSEventModifierFlagOption | NSEventModifierFlagControl);
    NSTextView *text = (NSTextView *)self.firstResponder;
    if (!(held & NSEventModifierFlagCommand) || ![text isKindOfClass:NSTextView.class]) return [super performKeyEquivalent:event];
    NSString *key = event.charactersIgnoringModifiers.lowercaseString;
    if ([key isEqualToString:@"z"]) {
        if (held & NSEventModifierFlagShift) [text.undoManager redo]; else [text.undoManager undo];
        return YES;
    }
    if (event.keyCode == 36 && (self.styleMask & NSWindowStyleMaskClosable)) {
        iz_emit_at(IZ_RUN, 0, 0, 0, 0, @"");
        return YES;
    }
    if ([key isEqualToString:@"w"] && (self.styleMask & NSWindowStyleMaskClosable)) {
        [self performClose:nil];
        return YES;
    }
    NSDictionary<NSString *, NSString *> *orders = @{ @"c" : @"copy:", @"x" : @"cut:", @"v" : @"pasteAsPlainText:", @"a" : @"selectAll:" };
    if (!orders[key]) return [super performKeyEquivalent:event];
    return [text tryToPerform:NSSelectorFromString(orders[key]) with:nil];
}
- (BOOL)canBecomeKeyWindow {
    return YES;
}
- (void)cancelOperation:(id)sender {
    [iz_window() makeKeyWindow];
    iz_focus_canvas();
    if (self.styleMask & NSWindowStyleMaskClosable) [self performClose:nil];
}
@end

@interface IZScriptWriter : NSObject <NSTextViewDelegate>
@end
@implementation IZScriptWriter
- (void)textDidChange:(NSNotification *)note {
    iz_emit_at(IZ_SCRIPT, (uint64_t)g_script_panel.contentView.tag, 0, 0, 0, ((NSTextView *)note.object).string);
}
@end

@interface IZScriptBody : NSScrollView
@property uint64_t item;
@end
@implementation IZScriptBody
- (NSInteger)tag {
    return (NSInteger)self.item;
}
@end

static NSTextView *g_script_text;
static IZScriptWriter *g_script_writer;

NSPanel *iz_side_panel(NSRect frame, NSWindowStyleMask extra) {
    IZSidePanel *panel = [[IZSidePanel alloc] initWithContentRect:frame
                                                            styleMask:NSWindowStyleMaskNonactivatingPanel | NSWindowStyleMaskTitled |
                                                                      NSWindowStyleMaskUtilityWindow | extra
                                                              backing:NSBackingStoreBuffered
                                                                defer:NO];
    panel.level = NSStatusWindowLevel;
    panel.collectionBehavior = NSWindowCollectionBehaviorCanJoinAllSpaces | NSWindowCollectionBehaviorFullScreenAuxiliary;
    panel.hidesOnDeactivate = NO;
    panel.releasedWhenClosed = NO;
    panel.appearance = [NSAppearance appearanceNamed:NSAppearanceNameDarkAqua];
    panel.becomesKeyOnlyIfNeeded = YES;
    return panel;
}

static void make_script_panel(void) {
    NSRect room = (iz_window().screen ?: NSScreen.mainScreen).visibleFrame;
    NSRect frame = NSMakeRect(NSMidX(room) - 260, NSMaxY(room) - 260, 520, 190);
    g_script_panel = iz_side_panel(frame, NSWindowStyleMaskResizable);
    IZScriptBody *body = [[IZScriptBody alloc] initWithFrame:NSMakeRect(0, 0, 520, 190)];
    body.hasVerticalScroller = YES;
    g_script_text = [[NSTextView alloc] initWithFrame:body.bounds];
    g_script_text.autoresizingMask = NSViewWidthSizable;
    g_script_text.textContainerInset = NSMakeSize(16, 12);
    g_script_text.font = iz_font(NO, 22);
    g_script_text.richText = NO;
    g_script_text.allowsUndo = YES;
    g_script_text.backgroundColor = [NSColor colorWithCGColor:shade(0x1B1B1B, 1)];
    g_script_text.textColor = [NSColor colorWithCGColor:shade(0xF2F2F2, 1)];
    g_script_text.insertionPointColor = g_script_text.textColor;
    g_script_writer = [IZScriptWriter new];
    g_script_text.delegate = g_script_writer;
    body.documentView = g_script_text;
    g_script_panel.contentView = body;
}

void iz_script_show(uint64_t item, const uint8_t *title, size_t title_len, const uint8_t *text, size_t len) {
    if (!g_script_panel) make_script_panel();
    IZScriptBody *body = (IZScriptBody *)g_script_panel.contentView;
    body.item = item;
    g_script_panel.title = item ? [NSString stringWithFormat:@"Script for %@ (only you see this)", iz_text(title, title_len)]
                                : @"Fly to a card to see its script";
    g_script_text.editable = item != 0;
    g_script_text.string = iz_text(text, len);
    [g_script_text scrollToBeginningOfDocument:nil];
    [g_script_panel orderFrontRegardless];
}

void iz_script_hide(void) { [g_script_panel orderOut:nil]; }
