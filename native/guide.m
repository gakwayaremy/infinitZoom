#import "stage.h"

static const uint64_t kGuideClosed = 302;
static const double kGuideWidth = 300;
static const double kGuideHeight = 460;
static const double kGuidePad = 12;
static const double kGuideHead = 62;
static const double kGuideFoot = 48;
static const double kGuideRow = 30;

static NSColor *tinted(uint32_t rgb) {
    return [NSColor colorWithSRGBRed:((rgb >> 16) & 255) / 255.0 green:((rgb >> 8) & 255) / 255.0 blue:(rgb & 255) / 255.0 alpha:1];
}

@interface IZGuideHandle : NSView
@end
@implementation IZGuideHandle
- (NSView *)hitTest:(NSPoint)point {
    return NSPointInRect(point, self.frame) ? self : nil;
}
- (BOOL)acceptsFirstMouse:(NSEvent *)event {
    return YES;
}
- (void)mouseDown:(NSEvent *)event {
    [self.window performWindowDragWithEvent:event];
}
- (void)resetCursorRects {
    [self addCursorRect:self.bounds cursor:NSCursor.openHandCursor];
}
@end

@interface IZGuideList : NSView
@end
@implementation IZGuideList
- (BOOL)isFlipped {
    return YES;
}
@end

@interface IZGuideButton : NSButton
@property uint64_t item;
@end
@implementation IZGuideButton
- (BOOL)acceptsFirstMouse:(NSEvent *)event {
    return YES;
}
@end

@interface IZGuide : NSObject <NSWindowDelegate>
@property(strong) NSPanel *panel;
@property(strong) NSTextField *title, *place;
@property(strong) NSScrollView *scroller;
@property(strong) NSView *foot;
@property(strong) NSMutableDictionary<NSNumber *, IZGuideButton *> *stops, *buttons;
@property(copy) NSString *plan;
@property uint64_t here;
@end
@implementation IZGuide
- (void)jump:(IZGuideButton *)button {
    iz_emit_at(IZ_JUMP, button.item, 0, 0, 0, @"");
}
- (void)press:(IZGuideButton *)button {
    iz_emit_at(IZ_CHOSEN, button.item, 0, 0, 0, @"");
}
- (BOOL)windowShouldClose:(NSWindow *)window {
    iz_emit_at(IZ_CHOSEN, kGuideClosed, 0, 0, 0, @"");
    return NO;
}
- (NSTextField *)label:(NSFont *)font ink:(uint32_t)ink frame:(NSRect)frame into:(NSView *)holder {
    NSTextField *label = [NSTextField labelWithString:@""];
    label.font = font;
    label.textColor = tinted(ink);
    label.lineBreakMode = NSLineBreakByTruncatingTail;
    label.frame = frame;
    label.autoresizingMask = NSViewWidthSizable;
    [holder addSubview:label];
    return label;
}
- (void)build {
    NSRect room = (iz_window().screen ?: NSScreen.mainScreen).visibleFrame;
    double tall = MIN(kGuideHeight, room.size.height - 80);
    NSRect frame = NSMakeRect(NSMinX(room) + 24, NSMidY(room) - tall / 2, kGuideWidth, tall);
    self.panel = iz_side_panel(frame, NSWindowStyleMaskClosable | NSWindowStyleMaskResizable);
    self.panel.title = @"Outline (only you see this)";
    self.panel.backgroundColor = tinted(0x262626);
    self.panel.contentMinSize = NSMakeSize(260, 220);
    self.panel.movableByWindowBackground = YES;
    self.panel.delegate = self;
    NSView *body = self.panel.contentView;
    NSSize size = body.bounds.size;
    IZGuideHandle *head = [[IZGuideHandle alloc] initWithFrame:NSMakeRect(0, size.height - kGuideHead, size.width, kGuideHead)];
    head.autoresizingMask = NSViewWidthSizable | NSViewMinYMargin;
    [body addSubview:head];
    self.title = [self label:iz_font(YES, 18) ink:0xF2F2F2 frame:NSMakeRect(kGuidePad, 28, size.width - kGuidePad * 2, 26) into:head];
    self.place = [self label:iz_font(NO, 13) ink:0xA3A3A3 frame:NSMakeRect(kGuidePad, 8, size.width - kGuidePad * 2, 18) into:head];
    self.scroller = [[NSScrollView alloc] initWithFrame:NSMakeRect(0, kGuideFoot, size.width, size.height - kGuideHead - kGuideFoot)];
    self.scroller.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
    self.scroller.hasVerticalScroller = YES;
    self.scroller.autohidesScrollers = YES;
    self.scroller.drawsBackground = NO;
    [body addSubview:self.scroller];
    self.foot = [[NSView alloc] initWithFrame:NSMakeRect(0, 0, size.width, kGuideFoot)];
    self.foot.autoresizingMask = NSViewWidthSizable;
    [body addSubview:self.foot];
    [self.panel setFrameAutosaveName:@"infinitZoom outline"];
}
- (IZGuideButton *)buttonNamed:(NSString *)name item:(NSString *)item action:(SEL)action frame:(NSRect)frame {
    IZGuideButton *button = [IZGuideButton buttonWithTitle:name target:self action:action];
    button.bordered = NO;
    button.wantsLayer = YES;
    button.layer.cornerRadius = 7;
    button.refusesFirstResponder = YES;
    button.item = strtoull(item.UTF8String, NULL, 10);
    button.frame = frame;
    return button;
}
- (void)lay:(NSArray<NSArray<NSString *> *> *)rows {
    self.stops = [NSMutableDictionary new];
    self.buttons = [NSMutableDictionary new];
    self.here = 0;
    [self.foot.subviews.copy makeObjectsPerformSelector:@selector(removeFromSuperview)];
    double wide = self.scroller.contentSize.width, depth = 0, across = kGuidePad;
    NSUInteger choices = [rows indexesOfObjectsPassingTest:^BOOL(NSArray<NSString *> *row, NSUInteger i, BOOL *stop) {
                             return [row[0] isEqualToString:@"button"];
                         }].count;
    double share = (self.foot.bounds.size.width - kGuidePad * 2 - 6 * (choices - 1.0)) / MAX(choices, 1);
    IZGuideList *list = [[IZGuideList alloc] initWithFrame:NSMakeRect(0, 0, wide, 10)];
    list.autoresizingMask = NSViewWidthSizable;
    for (NSArray<NSString *> *row in rows) {
        if ([row[0] isEqualToString:@"stop"]) {
            IZGuideButton *stop = [self buttonNamed:row[2] item:row[1] action:@selector(jump:) frame:NSMakeRect(8, depth, wide - 16, kGuideRow)];
            stop.autoresizingMask = NSViewWidthSizable;
            stop.toolTip = row[2];
            self.stops[@(stop.item)] = stop;
            [list addSubview:stop];
            depth += kGuideRow + 2;
        } else if ([row[0] isEqualToString:@"button"]) {
            IZGuideButton *button = [self buttonNamed:row[2] item:row[1] action:@selector(press:) frame:NSMakeRect(across, 10, share, 28)];
            button.autoresizingMask = NSViewWidthSizable | NSViewMinXMargin | NSViewMaxXMargin;
            self.buttons[@(button.item)] = button;
            [self.foot addSubview:button];
            across += share + 6;
        }
    }
    list.frame = NSMakeRect(0, 0, wide, depth);
    self.scroller.documentView = list;
}
- (void)name:(NSButton *)button font:(NSFont *)font ink:(uint32_t)ink indent:(double)indent {
    NSMutableParagraphStyle *lines = [NSMutableParagraphStyle new];
    lines.lineBreakMode = NSLineBreakByTruncatingTail;
    lines.alignment = indent < 0 ? NSTextAlignmentCenter : NSTextAlignmentLeft;
    lines.firstLineHeadIndent = MAX(indent, 0);
    button.attributedTitle = [[NSAttributedString alloc] initWithString:button.title
                                                             attributes:@{NSFontAttributeName : font, NSForegroundColorAttributeName : tinted(ink), NSParagraphStyleAttributeName : lines}];
}
- (void)dress:(NSArray<NSArray<NSString *> *> *)rows {
    IZGuideButton *now = nil;
    for (NSArray<NSString *> *row in rows) {
        NSNumber *key = row.count > 1 ? @(strtoull(row[1].UTF8String, NULL, 10)) : nil;
        if ([row[0] isEqualToString:@"head"]) {
            self.title.stringValue = row[1];
            self.place.stringValue = row[2];
        } else if ([row[0] isEqualToString:@"stop"]) {
            IZGuideButton *stop = self.stops[key];
            int state = row[3].intValue, level = row[4].intValue;
            uint32_t ink = state == 1 ? 0xFFFFFF : state == 2 ? 0x8C8C8C : 0xF2F2F2;
            [self name:stop font:level == 0 ? iz_font(YES, 14.5) : iz_font(NO, 14) ink:ink indent:level == 2 ? 24 : 10];
            stop.layer.backgroundColor = state == 1 ? tinted(0x1668DC).CGColor : NSColor.clearColor.CGColor;
            stop.accessibilityLabel = state == 1 ? [row[2] stringByAppendingString:@", on screen now"] : row[2];
            if (state == 1) now = stop;
        } else if ([row[0] isEqualToString:@"button"]) {
            IZGuideButton *button = self.buttons[key];
            BOOL on = row[3].boolValue;
            button.title = row[2];
            [self name:button font:iz_font(NO, 13.5) ink:on ? 0xFFFFFF : 0xF2F2F2 indent:-1];
            button.layer.backgroundColor = tinted(on ? 0x1668DC : 0x3A3A3A).CGColor;
        }
    }
    if (now && now.item != self.here) [now scrollRectToVisible:NSInsetRect(now.bounds, 0, -kGuideRow * 2)];
    self.here = now.item;
}
- (void)show:(NSString *)text {
    NSMutableArray<NSArray<NSString *> *> *rows = [NSMutableArray new];
    NSMutableString *plan = [NSMutableString new];
    for (NSString *line in [text componentsSeparatedByString:@"\n"]) {
        NSArray<NSString *> *row = [line componentsSeparatedByString:@"\t"];
        [rows addObject:row];
        if ([row[0] isEqualToString:@"stop"]) [plan appendFormat:@"%@ %@\n", row[1], row[2]];
    }
    if (!self.panel) [self build];
    if (![plan isEqualToString:self.plan]) {
        [self lay:rows];
        self.plan = plan;
    }
    [self dress:rows];
    if (!self.panel.visible) [self.panel orderFrontRegardless];
}
@end

static IZGuide *g_guide;

void iz_guide_show(const uint8_t *text, size_t len) {
    if (!g_guide) g_guide = [IZGuide new];
    [g_guide show:iz_text(text, len)];
}

void iz_guide_hide(void) {
    BOOL had_keys = g_guide.panel.keyWindow;
    [g_guide.panel orderOut:nil];
    if (!had_keys) return;
    [iz_window() makeKeyWindow];
    iz_focus_canvas();
}
