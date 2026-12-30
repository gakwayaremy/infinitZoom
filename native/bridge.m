#import "stage.h"
#import <ScreenCaptureKit/ScreenCaptureKit.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

static const size_t kLongestLine = 4 * 1024 * 1024;
static const int64_t kAnswerSeconds = 75;

@interface IZQuestion : NSObject
@property(strong) dispatch_semaphore_t answered;
@property(strong) NSData *answer;
@end
@implementation IZQuestion
@end

static NSMutableDictionary<NSNumber *, IZQuestion *> *g_questions;
static uint64_t g_question_count;
static NSData *g_call_answer;
static dispatch_source_t g_listener;

static BOOL fill_address(struct sockaddr_un *address, NSString *path) {
    const char *name = path.fileSystemRepresentation;
    if (strlen(name) >= sizeof(address->sun_path)) return NO;
    memset(address, 0, sizeof(*address));
    address->sun_family = AF_UNIX;
    strlcpy(address->sun_path, name, sizeof(address->sun_path));
    return YES;
}

static int dial(NSString *path) {
    struct sockaddr_un address;
    if (!fill_address(&address, path)) return -1;
    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    int on = 1;
    setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &on, sizeof(on));
    if (connect(fd, (struct sockaddr *)&address, sizeof(address)) != 0) {
        close(fd);
        return -1;
    }
    return fd;
}

static NSData *read_line(int fd) {
    NSMutableData *line = [NSMutableData new];
    uint8_t chunk[16384];
    while (line.length < kLongestLine) {
        ssize_t got = read(fd, chunk, sizeof(chunk));
        if (got < 0 && errno == EINTR) continue;
        if (got <= 0) return nil;
        uint8_t *end = memchr(chunk, '\n', (size_t)got);
        [line appendBytes:chunk length:end ? (NSUInteger)(end - chunk) : (NSUInteger)got];
        if (end) return line;
    }
    return nil;
}

static BOOL write_line(int fd, NSData *line) {
    NSMutableData *all = [line mutableCopy];
    [all appendBytes:"\n" length:1];
    const uint8_t *bytes = all.bytes;
    size_t left = all.length;
    while (left > 0) {
        ssize_t sent = write(fd, bytes, left);
        if (sent < 0 && errno == EINTR) continue;
        if (sent <= 0) return NO;
        bytes += sent;
        left -= (size_t)sent;
    }
    return YES;
}

static void answer_caller(int fd) {
    uid_t user = (uid_t)-1;
    gid_t group;
    NSData *line = getpeereid(fd, &user, &group) == 0 && user == getuid() ? read_line(fd) : nil;
    NSString *text = line ? [[NSString alloc] initWithData:line encoding:NSUTF8StringEncoding] : nil;
    if (text) {
        IZQuestion *q = [IZQuestion new];
        q.answered = dispatch_semaphore_create(0);
        uint64_t token;
        @synchronized(g_questions) {
            token = ++g_question_count;
            g_questions[@(token)] = q;
        }
        iz_emit_at(IZ_ASKED, token, 0, 0, 0, text);
        dispatch_semaphore_wait(q.answered, dispatch_time(DISPATCH_TIME_NOW, kAnswerSeconds * (int64_t)NSEC_PER_SEC));
        @synchronized(g_questions) {
            [g_questions removeObjectForKey:@(token)];
        }
        if (q.answer) write_line(fd, q.answer);
    }
    close(fd);
}

uint64_t iz_serve(const uint8_t *path, size_t len) {
    NSString *place = iz_text(path, len);
    int other = dial(place);
    if (other >= 0) {
        close(other);
        return 0;
    }
    struct sockaddr_un address;
    if (!fill_address(&address, place)) return 0;
    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) return 0;
    unlink(address.sun_path);
    mode_t before = umask(0177);
    int bound = bind(fd, (struct sockaddr *)&address, sizeof(address));
    umask(before);
    if (bound != 0 || listen(fd, 16) != 0) {
        close(fd);
        return 0;
    }
    g_questions = [NSMutableDictionary new];
    dispatch_queue_t callers = dispatch_queue_create("com.eligapris.infinitzoom.callers", DISPATCH_QUEUE_CONCURRENT);
    g_listener = dispatch_source_create(DISPATCH_SOURCE_TYPE_READ, (uintptr_t)fd, 0, dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0));
    dispatch_source_set_event_handler(g_listener, ^{
        int caller = accept(fd, NULL, NULL);
        if (caller < 0) return;
        int on = 1;
        setsockopt(caller, SOL_SOCKET, SO_NOSIGPIPE, &on, sizeof(on));
        struct timeval patience = {.tv_sec = 10};
        setsockopt(caller, SOL_SOCKET, SO_RCVTIMEO, &patience, sizeof(patience));
        dispatch_async(callers, ^{
            answer_caller(caller);
        });
    });
    dispatch_resume(g_listener);
    return 1;
}

void iz_reply(uint64_t token, const uint8_t *line, size_t len) {
    @synchronized(g_questions) {
        IZQuestion *q = g_questions[@(token)];
        if (!q || q.answer) return;
        q.answer = [NSData dataWithBytes:line length:len];
        dispatch_semaphore_signal(q.answered);
    }
}

static BOOL open_app(void) {
    NSURL *bundle = NSBundle.mainBundle.bundleURL;
    if (![bundle.pathExtension isEqualToString:@"app"] || NSProcessInfo.processInfo.environment[@"INFINITZOOM_HOME"]) return NO;
    NSWorkspaceOpenConfiguration *setup = [NSWorkspaceOpenConfiguration configuration];
    setup.activates = NO;
    __block BOOL opened = NO;
    dispatch_semaphore_t done = dispatch_semaphore_create(0);
    [NSWorkspace.sharedWorkspace openApplicationAtURL:bundle
                                        configuration:setup
                                    completionHandler:^(NSRunningApplication *app, NSError *error) {
                                        opened = app != nil;
                                        dispatch_semaphore_signal(done);
                                    }];
    dispatch_semaphore_wait(done, dispatch_time(DISPATCH_TIME_NOW, 15 * (int64_t)NSEC_PER_SEC));
    return opened;
}

static int reach(NSString *path) {
    int fd = dial(path);
    if (fd >= 0 || !open_app()) return fd;
    for (int i = 0; i < 100 && fd < 0; i++) {
        usleep(100000);
        fd = dial(path);
    }
    return fd;
}

uint64_t iz_call(const uint8_t *path, size_t path_len, const uint8_t *line, size_t len) {
    g_call_answer = nil;
    int fd = reach(iz_text(path, path_len));
    if (fd < 0) return 0;
    if (write_line(fd, [NSData dataWithBytes:line length:len])) g_call_answer = read_line(fd);
    close(fd);
    if (!g_call_answer.length) g_call_answer = [@"closed" dataUsingEncoding:NSUTF8StringEncoding];
    return g_call_answer.length;
}

uint64_t iz_call_take(uint8_t *out, size_t cap) {
    if (g_call_answer.length > cap) return 0;
    memcpy(out, g_call_answer.bytes, g_call_answer.length);
    return g_call_answer.length;
}

static NSString *jpeg_text(CGImageRef image) {
    NSBitmapImageRep *rep = [[NSBitmapImageRep alloc] initWithCGImage:image];
    NSData *data = [rep representationUsingType:NSBitmapImageFileTypeJPEG properties:@{NSImageCompressionFactor : @0.8}];
    return [data base64EncodedStringWithOptions:0];
}

void iz_snapshot(uint64_t token) {
    CGWindowID wanted = (CGWindowID)iz_window().windowNumber;
    [SCShareableContent getCurrentProcessShareableContentWithCompletionHandler:^(SCShareableContent *content, NSError *error) {
        SCWindow *found = nil;
        for (SCWindow *w in content.windows) {
            if (w.windowID == wanted) found = w;
        }
        if (!found) {
            iz_emit_at(IZ_SNAPSHOT, token, 0, 0, 0, @"");
            return;
        }
        SCContentFilter *filter = [[SCContentFilter alloc] initWithDesktopIndependentWindow:found];
        SCStreamConfiguration *setup = [SCStreamConfiguration new];
        double shrink = MIN(1, 1440 / MAX(filter.contentRect.size.width, 1));
        setup.width = (size_t)(filter.contentRect.size.width * shrink);
        setup.height = (size_t)(filter.contentRect.size.height * shrink);
        setup.showsCursor = NO;
        setup.ignoreShadowsSingleWindow = YES;
        [SCScreenshotManager captureImageWithFilter:filter
                                      configuration:setup
                                  completionHandler:^(CGImageRef image, NSError *problem) {
                                      iz_emit_at(IZ_SNAPSHOT, token, 0, 0, 0, image ? jpeg_text(image) : @"");
                                  }];
    }];
}

void iz_copy(const uint8_t *text, size_t len) {
    [NSPasteboard.generalPasteboard clearContents];
    [NSPasteboard.generalPasteboard setString:iz_text(text, len) forType:NSPasteboardTypeString];
}

uint64_t iz_exists(const uint8_t *path, size_t len) {
    BOOL folder = NO;
    NSString *place = iz_text(path, len);
    BOOL found = [NSFileManager.defaultManager fileExistsAtPath:place isDirectory:&folder];
    return found && !folder && [NSFileManager.defaultManager isReadableFileAtPath:place] ? 1 : 0;
}

uint64_t iz_clock(uint8_t *out, size_t cap) {
    NSData *now = [[NSISO8601DateFormatter stringFromDate:NSDate.date
                                                 timeZone:NSTimeZone.localTimeZone
                                            formatOptions:NSISO8601DateFormatWithInternetDateTime] dataUsingEncoding:NSUTF8StringEncoding];
    if (now.length > cap) return 0;
    memcpy(out, now.bytes, now.length);
    return now.length;
}

void iz_attention(void) { [NSApp requestUserAttention:NSInformationalRequest]; }

uint64_t iz_program(uint8_t *out, size_t cap) {
    NSData *path = [NSBundle.mainBundle.executablePath dataUsingEncoding:NSUTF8StringEncoding];
    if (path.length > cap) return 0;
    memcpy(out, path.bytes, path.length);
    return path.length;
}

void iz_append(const uint8_t *path, size_t path_len, const uint8_t *line, size_t len) {
    FILE *file = fopen(iz_text(path, path_len).fileSystemRepresentation, "a");
    if (!file) return;
    fwrite(line, 1, len, file);
    fputc('\n', file);
    fclose(file);
}
