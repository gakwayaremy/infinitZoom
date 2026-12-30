#include "linux.h"
#include <X11/Xatom.h>
#include <errno.h>
#include <pthread.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

static const size_t LONGEST_LINE = 4 * 1024 * 1024;
static const int ANSWER_SECONDS = 75;

typedef struct Question {
    struct Question *next;
    uint64_t token;
    char *answer;
} Question;

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_answered = PTHREAD_COND_INITIALIZER;
static Question *g_questions;
static uint64_t g_count;
static char *g_call_answer;

static bool fill_address(struct sockaddr_un *address, const char *path) {
    if (strlen(path) >= sizeof(address->sun_path)) return false;
    *address = (struct sockaddr_un){.sun_family = AF_UNIX};
    strcpy(address->sun_path, path);
    return true;
}

static int dial(const char *path) {
    struct sockaddr_un address;
    if (!fill_address(&address, path)) return -1;
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd >= 0 && connect(fd, (struct sockaddr *)&address, sizeof(address)) == 0) return fd;
    if (fd >= 0) close(fd);
    return -1;
}

static char *read_line(int fd) {
    IZString line = {0};
    char chunk[16384];
    while (line.len < LONGEST_LINE) {
        ssize_t got = read(fd, chunk, sizeof(chunk));
        if (got < 0 && errno == EINTR) continue;
        if (got <= 0) break;
        char *end = memchr(chunk, '\n', (size_t)got);
        iz_add(&line, chunk, end ? (size_t)(end - chunk) : (size_t)got);
        if (end) return line.bytes;
    }
    free(line.bytes);
    return NULL;
}

static bool write_line(int fd, const char *line) {
    char *all = iz_format("%s\n", line);
    size_t len = strlen(all), done = 0;
    while (done < len) {
        ssize_t sent = send(fd, all + done, len - done, MSG_NOSIGNAL);
        if (sent < 0 && errno == EINTR) continue;
        if (sent <= 0) break;
        done += (size_t)sent;
    }
    free(all);
    return done == len;
}

static bool same_person(int fd) {
    struct ucred who = {0};
    socklen_t size = sizeof(who);
    return getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &who, &size) == 0 && who.uid == getuid();
}

static void answer_caller(void *with) {
    int fd = (int)(intptr_t)with;
    char *line = same_person(fd) ? read_line(fd) : NULL;
    if (line) {
        Question mine = {0};
        struct timespec until;
        clock_gettime(CLOCK_REALTIME, &until);
        until.tv_sec += ANSWER_SECONDS;
        pthread_mutex_lock(&g_lock);
        mine.token = ++g_count;
        mine.next = g_questions;
        g_questions = &mine;
        pthread_mutex_unlock(&g_lock);
        iz_emit_at(IZ_ASKED, mine.token, 0, 0, 0, line);
        pthread_mutex_lock(&g_lock);
        while (!mine.answer && pthread_cond_timedwait(&g_answered, &g_lock, &until) == 0) {}
        Question **at = &g_questions;
        while (*at != &mine) at = &(*at)->next;
        *at = mine.next;
        pthread_mutex_unlock(&g_lock);
        if (mine.answer) write_line(fd, mine.answer);
        free(mine.answer);
        free(line);
    }
    close(fd);
}

static void welcome(void *with) {
    int fd = (int)(intptr_t)with;
    for (;;) {
        int caller = accept4(fd, NULL, NULL, SOCK_CLOEXEC);
        if (caller < 0 && (errno == EINTR || errno == ECONNABORTED)) continue;
        if (caller < 0) {
            usleep(200000);
            continue;
        }
        struct timeval patience = {.tv_sec = 10};
        setsockopt(caller, SOL_SOCKET, SO_RCVTIMEO, &patience, sizeof(patience));
        iz_in_background(answer_caller, (void *)(intptr_t)caller);
    }
}

static unsigned long first_value(Display *x, Window window, const char *name, Atom type, unsigned char **all) {
    Atom kind;
    int format = 0;
    unsigned long count = 0, left;
    *all = NULL;
    XGetWindowProperty(x, window, XInternAtom(x, name, False), 0, 4096, False, type, &kind, &format, &count, &left, all);
    return format == 32 ? count : 0;
}

static int let_errors_pass(Display *x, XErrorEvent *e) {
    (void)x;
    (void)e;
    return 0;
}

static void bring_forward(pid_t owner) {
    Display *x = XOpenDisplay(NULL);
    if (!x) return;
    XErrorHandler before = XSetErrorHandler(let_errors_pass);
    unsigned char *windows = NULL, *pid = NULL;
    unsigned long count = first_value(x, DefaultRootWindow(x), "_NET_CLIENT_LIST", XA_WINDOW, &windows);
    for (unsigned long i = 0; i < count; i++) {
        Window window = ((Window *)windows)[i], above = 0;
        bool ours = first_value(x, window, "_NET_WM_PID", XA_CARDINAL, &pid) && *(unsigned long *)pid == (unsigned long)owner;
        if (pid) XFree(pid);
        XGetTransientForHint(x, window, &above);
        if (!ours || above) continue;
        XEvent e = {.xclient = {.type = ClientMessage, .window = window, .message_type = XInternAtom(x, "_NET_ACTIVE_WINDOW", False), .format = 32}};
        e.xclient.data.l[0] = 2;
        XSendEvent(x, DefaultRootWindow(x), False, SubstructureRedirectMask | SubstructureNotifyMask, &e);
    }
    if (windows) XFree(windows);
    XSync(x, False);
    XSetErrorHandler(before);
    XCloseDisplay(x);
}

uint64_t iz_already_open(const uint8_t *path, size_t len) {
    char *place = iz_text(path, len);
    int fd = dial(place);
    free(place);
    if (fd < 0) return 0;
    struct ucred who = {0};
    socklen_t size = sizeof(who);
    if (getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &who, &size) == 0) bring_forward(who.pid);
    close(fd);
    return 1;
}

uint64_t iz_serve(const uint8_t *path, size_t len) {
    char *place = iz_text(path, len), *folder = iz_folder_of(place);
    iz_make_folders(folder);
    free(folder);
    struct sockaddr_un address;
    int other = dial(place);
    bool usable = other < 0 && fill_address(&address, place);
    if (other >= 0) close(other);
    free(place);
    if (!usable) return 0;
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return 0;
    unlink(address.sun_path);
    mode_t before = umask(0177);
    int bound = bind(fd, (struct sockaddr *)&address, sizeof(address));
    umask(before);
    if (bound != 0 || listen(fd, 16) != 0) {
        close(fd);
        return 0;
    }
    iz_in_background(welcome, (void *)(intptr_t)fd);
    return 1;
}

void iz_reply(uint64_t token, const uint8_t *line, size_t len) {
    pthread_mutex_lock(&g_lock);
    for (Question *q = g_questions; q; q = q->next) {
        if (q->token == token && !q->answer) q->answer = iz_text(line, len);
    }
    pthread_cond_broadcast(&g_answered);
    pthread_mutex_unlock(&g_lock);
}

static bool open_app(void) {
    if (g_getenv("INFINITZOOM_HOME") || !(g_getenv("DISPLAY") || iz_session_is_wayland())) return false;
    char program[4096];
    ssize_t size = readlink("/proc/self/exe", program, sizeof(program) - 1);
    if (size <= 0) return false;
    program[size] = 0;
    char *words[] = {"/usr/bin/setsid", "-f", program, NULL}, **environment = g_get_environ();
    if (iz_session_is_wayland()) environment = g_environ_setenv(environment, "WAYLAND_DISPLAY", iz_session_wayland_name(), TRUE);
    bool opened = g_spawn_async(NULL, words, environment, G_SPAWN_STDOUT_TO_DEV_NULL | G_SPAWN_STDERR_TO_DEV_NULL, NULL, NULL, NULL, NULL);
    g_strfreev(environment);
    return opened;
}

static int reach(const char *path) {
    int fd = dial(path);
    if (fd >= 0 || !open_app()) return fd;
    for (int i = 0; i < 100 && fd < 0; i++) {
        usleep(100000);
        fd = dial(path);
    }
    return fd;
}

uint64_t iz_call(const uint8_t *path, size_t path_len, const uint8_t *line, size_t len) {
    char *place = iz_text(path, path_len), *asked = iz_text(line, len);
    free(g_call_answer);
    g_call_answer = NULL;
    int fd = reach(place);
    if (fd >= 0) {
        if (write_line(fd, asked)) g_call_answer = read_line(fd);
        close(fd);
        if (!g_call_answer || !*g_call_answer) {
            free(g_call_answer);
            g_call_answer = strdup("closed");
        }
    }
    free(place);
    free(asked);
    return g_call_answer ? strlen(g_call_answer) : 0;
}

uint64_t iz_call_take(uint8_t *out, size_t cap) { return iz_hand_over(g_call_answer, out, cap); }
