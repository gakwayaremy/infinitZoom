#import "stage.h"

static const double kPanelWidth = 300;
static const double kPanelPad = 16;
static const double kRowHeight = 28;
static const double kHeadHeight = 34;
static const uint64_t kPanelClosed = 62;

static NSColor *tinted(uint32_t rgb) {
    return [NSColor colorWithSRGBRed:((rgb >> 16) & 255) / 255.0 green:((rgb >> 8) & 255) / 255.0 blue:(rgb & 255) / 255.0 alpha:1];
}

@interface IZChooser : NSObject <NSWindowDelegate>
@end
@implementation IZChooser
- (void)pickItem:(NSMenuItem *)item {
    iz_emit_at(IZ_CHOSEN, (uint64_t)item.tag, 0, 0, 0, @"");
}
- (void)pickControl:(NSControl *)control {
    iz_emit_at(IZ_CHOSEN, (uint64_t)control.tag, 0, 0, control.doubleValue, @"");
}
- (BOOL)windowShouldClose:(NSWindow *)window {
    iz_emit_at(IZ_CHOSEN, kPanelClosed, 0, 0, 0, @"");
    return NO;
}
@end

static IZChooser *chooser(void) {
    static IZChooser *one;
    if (!one) one = [IZChooser new];
    return one;
}

static NSArray<NSArray<NSString *> *> *rows_from(NSString *text) {
    NSMutableArray *rows = [NSMutableArray new];
    for (NSString *line in [text componentsSeparatedByString:@"\n"]) [rows addObject:[line componentsSeparatedByString:@"\t"]];
    return rows;
}

static NSMenuItem *menu_item(NSArray<NSString *> *row) {
    NSMenuItem *item = [[NSMenuItem alloc] initWithTitle:row[2] action:@selector(pickItem:) keyEquivalent:row[4]];
    item.keyEquivalentModifierMask = 0;
    if (![row[4] isEqualToString:row[4].lowercaseString]) item.keyEquivalentModifierMask = NSEventModifierFlagShift;
    item.target = chooser();
    item.tag = row[1].integerValue;
    item.state = row[3].boolValue ? NSControlStateValueOn : NSControlStateValueOff;
    return item;
}

NSMenu *iz_menu_from(NSString *text) {
    NSMenu *top = [NSMenu new], *into = top;
    for (NSArray<NSString *> *row in rows_from(text)) {
        if ([row[0] isEqualToString:@"line"]) {
            [into addItem:NSMenuItem.separatorItem];
        } else if ([row[0] isEqualToString:@"open"]) {
            NSMenuItem *holder = [into addItemWithTitle:row[1] action:nil keyEquivalent:@""];
            holder.submenu = [NSMenu new];
            into = holder.submenu;
        } else if ([row[0] isEqualToString:@"close"]) {
            into = top;
        } else {
            [into addItem:menu_item(row)];
        }
    }
    return top;
}

void iz_menu(const uint8_t *text, size_t len) {
    NSMenu *menu = iz_menu_from(iz_text(text, len));
    NSPoint at = NSEvent.mouseLocation;
    dispatch_async(dispatch_get_main_queue(), ^{
        [menu popUpMenuPositioningItem:nil atLocation:at inView:nil];
    });
}

@interface IZControlBody : NSView
@property(strong) NSMutableDictionary<NSNumber *, NSControl *> *controls;
@property(copy) NSString *plan;
@property double depth;
@property int column;
@end
@implementation IZControlBody
- (BOOL)isFlipped {
    return YES;
}
@end

static NSPanel *g_controls;

static NSTextField *label_at(IZControlBody *body, NSString *text, NSFont *font, NSRect frame) {
    NSTextField *label = [NSTextField labelWithString:text];
    label.font = font;
    label.textColor = tinted(0xF2F2F2);
    label.frame = frame;
    [body addSubview:label];
    return label;
}

static void finish_choices(IZControlBody *body) {
    if (body.column) body.depth += kRowHeight + 4;
    body.column = 0;
}

static void keep(IZControlBody *body, NSControl *control, NSString *code) {
    control.tag = code.integerValue;
    control.target = chooser();
    control.action = @selector(pickControl:);
    body.controls[@(control.tag)] = control;
    [body addSubview:control];
}

static void add_row(IZControlBody *body, NSArray<NSString *> *row) {
    NSString *kind = row[0];
    double inner = kPanelWidth - kPanelPad * 2;
    if ([kind isEqualToString:@"choice"]) {
        double wide = (inner - 18) / 4;
        NSButton *button = [NSButton buttonWithTitle:row[2] target:nil action:nil];
        button.buttonType = NSButtonTypePushOnPushOff;
        button.bezelStyle = NSBezelStyleSmallSquare;
        button.bordered = NO;
        button.wantsLayer = YES;
        button.layer.cornerRadius = 7;
        button.frame = NSMakeRect(kPanelPad + body.column * (wide + 6), body.depth, wide, kRowHeight);
        keep(body, button, row[1]);
        body.column++;
        if (body.column == 4) finish_choices(body);
        return;
    }
    finish_choices(body);
    if ([kind isEqualToString:@"head"]) {
        body.depth += 8;
        label_at(body, row[1], iz_font(YES, 17), NSMakeRect(kPanelPad, body.depth, inner, 24));
        body.depth += kHeadHeight - 4;
    } else if ([kind isEqualToString:@"slider"]) {
        label_at(body, row[2], iz_font(NO, 13), NSMakeRect(kPanelPad, body.depth + 5, 116, 18));
        NSSlider *slider = [NSSlider sliderWithValue:0 minValue:row[3].doubleValue maxValue:row[4].doubleValue target:nil action:nil];
        slider.continuous = YES;
        slider.trackFillColor = tinted(0x1668DC);
        slider.accessibilityLabel = row[2];
        slider.frame = NSMakeRect(kPanelPad + 116, body.depth + 2, inner - 116, 24);
        keep(body, slider, row[1]);
        body.depth += kRowHeight;
    } else if ([kind isEqualToString:@"switch"]) {
        label_at(body, row[2], iz_font(NO, 13), NSMakeRect(kPanelPad, body.depth + 5, 116, 18));
        NSSwitch *toggle = [NSSwitch new];
        toggle.controlSize = NSControlSizeSmall;
        toggle.accessibilityLabel = row[2];
        toggle.frame = NSMakeRect(kPanelWidth - kPanelPad - 38, body.depth + 4, 38, 20);
        keep(body, toggle, row[1]);
        body.depth += kRowHeight;
    } else if ([kind isEqualToString:@"button"]) {
        body.depth += 10;
        NSButton *button = [NSButton buttonWithTitle:row[2] target:nil action:nil];
        button.font = iz_font(NO, 13);
        button.frame = NSMakeRect(kPanelPad, body.depth, inner, 30);
        keep(body, button, row[1]);
        body.depth += 30;
    }
}

static void set_row(IZControlBody *body, NSArray<NSString *> *row) {
    if (row.count < 2) return;
    NSControl *control = body.controls[@(row[1].integerValue)];
    if ([row[0] isEqualToString:@"slider"]) {
        double value = row[5].doubleValue;
        if (fabs(control.doubleValue - value) > 0.0001) control.doubleValue = value;
        control.enabled = row[6].boolValue;
    } else if ([row[0] isEqualToString:@"switch"]) {
        ((NSSwitch *)control).state = row[3].boolValue ? NSControlStateValueOn : NSControlStateValueOff;
    } else if ([row[0] isEqualToString:@"choice"]) {
        BOOL on = row[3].boolValue;
        NSButton *button = (NSButton *)control;
        button.state = on ? NSControlStateValueOn : NSControlStateValueOff;
        button.layer.backgroundColor = tinted(on ? 0x1668DC : 0x363636).CGColor;
        button.attributedTitle = [[NSAttributedString alloc]
            initWithString:row[2]
                attributes:@{NSFontAttributeName : iz_font(NO, 12.5), NSForegroundColorAttributeName : tinted(on ? 0xFFFFFF : 0xF2F2F2)}];
        button.attributedAlternateTitle = button.attributedTitle;
    }
}

static NSString *plan_of(NSArray<NSArray<NSString *> *> *rows) {
    NSMutableString *plan = [NSMutableString new];
    for (NSArray<NSString *> *row in rows) [plan appendFormat:@"%@ %@,", row[0], row.count > 1 ? row[1] : @""];
    return plan;
}

static IZControlBody *body_for(NSArray<NSArray<NSString *> *> *rows) {
    IZControlBody *body = [[IZControlBody alloc] initWithFrame:NSMakeRect(0, 0, kPanelWidth, 10)];
    body.controls = [NSMutableDictionary new];
    body.plan = plan_of(rows);
    for (NSArray<NSString *> *row in rows) add_row(body, row);
    finish_choices(body);
    body.frame = NSMakeRect(0, 0, kPanelWidth, body.depth + kPanelPad);
    return body;
}

static void make_controls(void) {
    g_controls = iz_side_panel(NSMakeRect(0, 0, kPanelWidth, 100), NSWindowStyleMaskClosable);
    g_controls.title = @"Camera";
    g_controls.backgroundColor = tinted(0x262626);
    g_controls.delegate = chooser();
}

static void place_controls(NSSize size, BOOL opening) {
    NSRect frame = [g_controls frameRectForContentRect:NSMakeRect(0, 0, size.width, size.height)];
    if (opening) {
        NSRect room = (iz_window().screen ?: NSScreen.mainScreen).visibleFrame;
        BOOL left = NSMidX(iz_camera_place()) > NSMidX(room);
        frame.origin.x = left ? NSMinX(room) + 24 : NSMaxX(room) - frame.size.width - 24;
        frame.origin.y = MAX(NSMinY(room), NSMidY(room) - frame.size.height / 2);
    } else {
        frame.origin.x = g_controls.frame.origin.x;
        frame.origin.y = NSMaxY(g_controls.frame) - frame.size.height;
    }
    [g_controls setFrame:frame display:YES];
}

void iz_controls_show(const uint8_t *text, size_t len) {
    NSArray<NSArray<NSString *> *> *rows = rows_from(iz_text(text, len));
    BOOL opening = !g_controls.visible;
    if (!g_controls) make_controls();
    IZControlBody *body = [g_controls.contentView isKindOfClass:IZControlBody.class] ? (IZControlBody *)g_controls.contentView : nil;
    if (![body.plan isEqualToString:plan_of(rows)]) {
        body = body_for(rows);
        NSSize size = body.frame.size;
        g_controls.contentView = body;
        place_controls(size, opening);
    } else if (opening) {
        place_controls(body.frame.size, YES);
    }
    for (NSArray<NSString *> *row in rows) set_row(body, row);
    if (opening) [g_controls orderFrontRegardless];
}

void iz_controls_hide(void) {
    BOOL had_keys = g_controls.keyWindow;
    [g_controls orderOut:nil];
    if (!had_keys) return;
    [iz_window() makeKeyWindow];
    iz_focus_canvas();
}

@interface IZSourceWriter : NSObject <NSTextViewDelegate, NSWindowDelegate>
@property uint64_t item;
@end
@implementation IZSourceWriter
- (void)textDidChange:(NSNotification *)note {
    iz_emit_at(IZ_SOURCE, self.item, 0, 0, 0, ((NSTextView *)note.object).string);
}
- (BOOL)windowShouldClose:(NSWindow *)window {
    iz_emit_at(IZ_SOURCE_DONE, self.item, 0, 0, 0, @"");
    return NO;
}
@end

static NSPanel *g_source;
static NSTextView *g_source_text;
static IZSourceWriter *g_source_writer;

static void make_source(void) {
    NSRect room = (iz_window().screen ?: NSScreen.mainScreen).visibleFrame;
    NSRect board = iz_window().frame;
    BOOL beside = NSMaxX(room) - NSMaxX(board) >= 540 && NSMinX(board) - NSMinX(room) < 540;
    CGFloat left = beside ? NSMaxX(board) + 12 : MAX(NSMinX(room) + 12, MIN(NSMinX(board) - 532, NSMaxX(room) - 532));
    NSRect frame = NSMakeRect(left, NSMidY(room) - 280, 520, 560);
    g_source = iz_side_panel(frame, NSWindowStyleMaskClosable | NSWindowStyleMaskResizable);
    g_source_writer = [IZSourceWriter new];
    g_source.delegate = g_source_writer;
    NSScrollView *body = [[NSScrollView alloc] initWithFrame:NSMakeRect(0, 0, 520, 560)];
    body.hasVerticalScroller = YES;
    g_source_text = [[NSTextView alloc] initWithFrame:body.bounds];
    g_source_text.autoresizingMask = NSViewWidthSizable;
    g_source_text.textContainerInset = NSMakeSize(12, 12);
    g_source_text.font = [NSFont monospacedSystemFontOfSize:13 weight:NSFontWeightRegular];
    g_source_text.richText = NO;
    g_source_text.allowsUndo = YES;
    g_source_text.usesFindBar = YES;
    g_source_text.automaticQuoteSubstitutionEnabled = NO;
    g_source_text.automaticDashSubstitutionEnabled = NO;
    g_source_text.automaticTextReplacementEnabled = NO;
    g_source_text.automaticSpellingCorrectionEnabled = NO;
    g_source_text.continuousSpellCheckingEnabled = NO;
    g_source_text.backgroundColor = tinted(0x1B1B1B);
    g_source_text.textColor = tinted(0xF2F2F2);
    g_source_text.insertionPointColor = tinted(0x6AB0FF);
    g_source_text.delegate = g_source_writer;
    body.documentView = g_source_text;
    g_source.contentView = body;
}

static uint64_t source_edge(void) {
    NSRect board = iz_window().frame;
    NSRect panel = g_source.frame;
    if (!NSIntersectsRect(board, panel) || NSMidX(panel) > NSMidX(board)) return 0;
    return (uint64_t)MAX(0, NSMaxX(panel) - NSMinX(board));
}

uint64_t iz_source_show(uint64_t item, const uint8_t *title, size_t title_len, const uint8_t *text, size_t len) {
    if (!g_source) make_source();
    NSString *source = iz_text(text, len);
    BOOL fresh = g_source_writer.item != item || !g_source.visible;
    g_source_writer.item = item;
    g_source.title = [NSString stringWithFormat:@"%@ (only you see this)", iz_text(title, title_len)];
    if (fresh || ![g_source_text.string isEqualToString:source]) {
        g_source_text.string = source;
        [g_source_text.undoManager removeAllActions];
    }
    if (!fresh) return source_edge();
    [g_source_text scrollToBeginningOfDocument:nil];
    [g_source_text setSelectedRange:NSMakeRange(0, 0)];
    [g_source makeKeyAndOrderFront:nil];
    [g_source makeFirstResponder:g_source_text];
    return source_edge();
}

void iz_source_hide(void) {
    if (!g_source.visible) return;
    BOOL had_keys = g_source.keyWindow;
    [g_source orderOut:nil];
    if (!had_keys) return;
    [iz_window() makeKeyWindow];
    iz_focus_canvas();
}
