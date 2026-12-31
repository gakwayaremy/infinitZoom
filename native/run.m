#import <AppKit/AppKit.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <sys/wait.h>
#import "stage.h"

static const NSTimeInterval kLongestRun = 30, kLongestPatientRun = 900;
static const NSUInteger kMostOutput = 262144, kMostPatientOutput = 8388608;
static const NSTimeInterval kReportEvery = 0.15;

@interface IZRun : NSObject
@property uint64_t token;
@property(atomic) BOOL stopped;
@property(atomic) pid_t pid;
@property NSUInteger room;
@end
@implementation IZRun
@end

static NSMutableDictionary<NSNumber *, IZRun *> *g_runs;

static NSDictionary<NSString *, NSString *> *run_environment(NSString *path) {
    NSMutableDictionary *all = [NSProcessInfo.processInfo.environment mutableCopy];
    for (NSString *name in all.allKeys) {
        if ([name hasPrefix:@"DYLD_"] || [name hasPrefix:@"INFINITZOOM_"]) [all removeObjectForKey:name];
    }
    if (path) all[@"PATH"] = path;
    all[@"NO_COLOR"] = @"1";
    all[@"TERM"] = @"dumb";
    all[@"PYTHONDONTWRITEBYTECODE"] = @"1";
    return all;
}

static pid_t launch(NSArray<NSString *> *words, NSString *folder, NSDictionary<NSString *, NSString *> *environment, int *reader) {
    int ends[2];
    if (pipe(ends) != 0) return 0;
    fcntl(ends[0], F_SETFD, FD_CLOEXEC);
    posix_spawn_file_actions_t files;
    posix_spawn_file_actions_init(&files);
    posix_spawn_file_actions_addopen(&files, 0, "/dev/null", O_RDONLY, 0);
    posix_spawn_file_actions_adddup2(&files, ends[1], 1);
    posix_spawn_file_actions_adddup2(&files, ends[1], 2);
    posix_spawn_file_actions_addchdir_np(&files, folder.fileSystemRepresentation);
    posix_spawnattr_t traits;
    posix_spawnattr_init(&traits);
    posix_spawnattr_setflags(&traits, POSIX_SPAWN_SETPGROUP | POSIX_SPAWN_CLOEXEC_DEFAULT);
    posix_spawnattr_setpgroup(&traits, 0);
    char **argv = calloc(words.count + 1, sizeof(char *));
    for (NSUInteger i = 0; i < words.count; i++) argv[i] = strdup(words[i].UTF8String);
    char **env = calloc(environment.count + 1, sizeof(char *));
    NSUInteger at = 0;
    for (NSString *name in environment) env[at++] = strdup([NSString stringWithFormat:@"%@=%@", name, environment[name]].UTF8String);
    pid_t pid = 0;
    int failed = posix_spawn(&pid, argv[0], &files, &traits, argv, env);
    for (NSUInteger i = 0; i < words.count; i++) free(argv[i]);
    for (NSUInteger i = 0; i < at; i++) free(env[i]);
    free(argv);
    free(env);
    posix_spawn_file_actions_destroy(&files);
    posix_spawnattr_destroy(&traits);
    close(ends[1]);
    if (failed) {
        close(ends[0]);
        return 0;
    }
    fcntl(ends[0], F_SETFL, O_NONBLOCK);
    *reader = ends[0];
    return pid;
}

static BOOL drain(int reader, NSMutableData *into, NSUInteger room) {
    char block[16384];
    BOOL found = NO;
    ssize_t count;
    while (into.length < room && (count = read(reader, block, sizeof block)) > 0) {
        [into appendBytes:block length:(NSUInteger)count];
        found = YES;
    }
    return found;
}

static int follow(IZRun *run, int reader, NSMutableData *output, NSTimeInterval longest, void (^report)(void)) {
    NSDate *start = [NSDate date];
    NSDate *told = [NSDate distantPast];
    BOOL news = NO;
    int code = 0, state = 0;
    for (;;) {
        struct pollfd watch = { .fd = reader, .events = POLLIN };
        poll(&watch, 1, 50);
        if (watch.revents & POLLHUP) usleep(5000);
        news = drain(reader, output, run.room) || news;
        if (news && report && -told.timeIntervalSinceNow > kReportEvery) {
            report();
            told = [NSDate date];
            news = NO;
        }
        if (waitpid(run.pid, &state, WNOHANG) == run.pid) {
            code = WIFEXITED(state) ? WEXITSTATUS(state) : 128 + WTERMSIG(state);
            drain(reader, output, run.room);
            break;
        }
        code = run.stopped ? -3 : output.length >= run.room ? -2 : -start.timeIntervalSinceNow > longest ? -1 : 0;
        if (code == 0) continue;
        kill(-run.pid, SIGKILL);
        waitpid(run.pid, &state, 0);
        break;
    }
    kill(-run.pid, SIGKILL);
    run.pid = 0;
    close(reader);
    return code;
}

static NSString *login_path(void) {
    static NSString *known;
    static dispatch_once_t once;
    dispatch_once(&once, ^{
        NSString *shell = NSProcessInfo.processInfo.environment[@"SHELL"] ?: @"/bin/zsh";
        IZRun *run = [IZRun new];
        run.room = kMostOutput;
        NSMutableData *output = [NSMutableData new];
        int reader = -1;
        run.pid = launch(@[ shell, @"-l", @"-i", @"-c", @"/usr/bin/env" ], NSHomeDirectory(), run_environment(nil), &reader);
        if (run.pid) follow(run, reader, output, 6, nil);
        NSString *found = @"";
        for (NSString *line in [[[NSString alloc] initWithData:output encoding:NSUTF8StringEncoding] componentsSeparatedByString:@"\n"]) {
            if ([line hasPrefix:@"PATH="]) found = [[line substringFromIndex:5] stringByAppendingString:@":"];
        }
        NSString *home = NSHomeDirectory();
        known = [NSString stringWithFormat:@"%@%@/.blood/bin:%@/.cargo/bin:%@/.local/bin:/opt/homebrew/bin:/usr/local/go/bin:/usr/local/bin:/usr/bin:/bin:/usr/sbin:/sbin", found, home, home, home];
    });
    return known;
}

static NSString *readable(NSData *output, NSString *folder) {
    NSString *text = [[NSString alloc] initWithData:output encoding:NSUTF8StringEncoding];
    for (NSUInteger cut = 1; !text && cut < 4 && cut < output.length; cut++) {
        text = [[NSString alloc] initWithData:[output subdataWithRange:NSMakeRange(0, output.length - cut)] encoding:NSUTF8StringEncoding];
    }
    if (!text) text = [[NSString alloc] initWithData:output encoding:NSISOLatin1StringEncoding] ?: @"";
    text = [text stringByReplacingOccurrencesOfString:@"\\x1B\\[[0-9;?]*[A-Za-z]" withString:@"" options:NSRegularExpressionSearch range:NSMakeRange(0, text.length)];
    text = [text stringByReplacingOccurrencesOfString:[NSString stringWithFormat:@"/private%@/", folder] withString:@""];
    text = [text stringByReplacingOccurrencesOfString:[folder stringByAppendingString:@"/"] withString:@""];
    return [text stringByReplacingOccurrencesOfString:@"\0" withString:@""];
}

void iz_run_stop(uint64_t item) {
    IZRun *run = g_runs[@(item)];
    run.stopped = YES;
    [g_runs removeObjectForKey:@(item)];
}

static void stop_everything(void) {
    for (IZRun *run in g_runs.allValues) {
        if (run.pid > 0) kill(-run.pid, SIGKILL);
    }
}

void iz_run(uint64_t item, uint64_t token, uint64_t patient, const uint8_t *name, size_t name_len, const uint8_t *script, size_t script_len, const uint8_t *code, size_t len) {
    static dispatch_once_t once;
    dispatch_once(&once, ^{
        g_runs = [NSMutableDictionary new];
        atexit(stop_everything);
        [NSNotificationCenter.defaultCenter addObserverForName:NSApplicationWillTerminateNotification object:nil queue:nil usingBlock:^(NSNotification *note) { stop_everything(); }];
    });
    iz_run_stop(item);
    IZRun *run = [IZRun new];
    run.token = token;
    run.room = patient ? kMostPatientOutput : kMostOutput;
    NSTimeInterval longest = patient ? kLongestPatientRun : kLongestRun;
    g_runs[@(item)] = run;
    NSString *file = iz_text(name, name_len), *order = iz_text(script, script_len), *source = iz_text(code, len);
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
        NSFileManager *files = NSFileManager.defaultManager;
        NSString *folder = [NSTemporaryDirectory() stringByAppendingPathComponent:[@"infinitZoom-run-" stringByAppendingString:NSUUID.UUID.UUIDString]];
        [files createDirectoryAtPath:folder withIntermediateDirectories:YES attributes:nil error:nil];
        [source writeToFile:[folder stringByAppendingPathComponent:file] atomically:YES encoding:NSUTF8StringEncoding error:nil];
        NSDictionary *environment = run_environment(login_path());
        NSMutableData *output = [NSMutableData new];
        NSDate *start = [NSDate date];
        int reader = -1, ended = -3;
        if (!run.stopped) {
            run.pid = launch(@[ @"/bin/sh", @"-c", order ], folder, environment, &reader);
            ended = run.pid ? follow(run, reader, output, longest, ^{ iz_emit_at(IZ_RAN, item, (double)token, 1, 0, readable(output, folder)); }) : 126;
        }
        iz_emit_at(IZ_RAN, item, (double)token, 0, ended, [NSString stringWithFormat:@"%f\n%@", -start.timeIntervalSinceNow, readable(output, folder)]);
        [files removeItemAtPath:folder error:nil];
    });
}
