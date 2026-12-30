#include "term.h"
#include "term_common.h"
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <pwd.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/wait.h>
#include <unistd.h>
#ifdef __APPLE__
#include <util.h>
#include <crt_externs.h>
#define environ (*_NSGetEnviron())
#else
#include <pty.h>
extern char **environ;
#endif

/* Output the page has not drawn yet before the reader stops to wait. */
static const long MOST_UNDRAWN = 262144;

struct IZTerm {
    uint64_t item, serial;
    int master, cols, rows;
    pid_t shell;
    atomic_long undrawn;
    atomic_bool closing, ended;
    atomic_int held;
};

static atomic_uint_fast64_t g_serial;

static void let_go(IZTerm *term) {
    if (atomic_fetch_sub(&term->held, 1) != 1) return;
    close(term->master);
    free(term);
}

static void end_shell(IZTerm *term) {
    int status;
    kill(-term->shell, SIGHUP);
    for (int i = 0; i < 50; i++) {
        if (waitpid(term->shell, &status, WNOHANG) == term->shell) return;
        usleep(10000);
    }
    kill(-term->shell, SIGKILL);
    waitpid(term->shell, &status, 0);
}

static void *read_shell(void *with) {
    IZTerm *term = with;
    unsigned char block[16384];
    bool reaped = false;
    while (!atomic_load(&term->closing)) {
        if (atomic_load(&term->undrawn) > MOST_UNDRAWN) {
            usleep(5000);
            continue;
        }
        struct pollfd wait_for = {.fd = term->master, .events = POLLIN};
        int ready = poll(&wait_for, 1, 100);
        if (ready < 0 && errno != EINTR) break;
        if (ready <= 0) {
            /* A background job can keep the terminal open after the shell has left. */
            int status;
            if (waitpid(term->shell, &status, WNOHANG) == term->shell) {
                reaped = true;
                break;
            }
            continue;
        }
        ssize_t got = read(term->master, block, sizeof(block));
        if (got < 0 && errno == EINTR) continue;
        if (got <= 0) break;
        atomic_fetch_add(&term->undrawn, got);
        char *script = iz_term_output(block, (size_t)got);
        if (script) iz_term_post(term->item, term->serial, script);
    }
    if (!reaped) end_shell(term);
    atomic_store(&term->ended, true);
    if (!atomic_load(&term->closing)) iz_term_post(term->item, term->serial, strdup("izExit()"));
    let_go(term);
    return NULL;
}

/* What the app sets for itself and its own helpers, not for the person's shell. */
static bool is_ours(const char *entry) {
    static const char *const names[] = {"INFINITZOOM_", "TERM=", "COLORTERM=", "TERM_PROGRAM=",
#ifndef __APPLE__
                                        "LD_", "GDK_",
#endif
    };
    for (size_t i = 0; i < sizeof(names) / sizeof(*names); i++)
        if (strncmp(entry, names[i], strlen(names[i])) == 0) return true;
    return false;
}

static char **shell_environment(void) {
    size_t count = 0;
    while (environ[count]) count++;
    char **kept = calloc(count + 5, sizeof(char *));
    size_t n = 0;
    bool has_lang = false;
    for (size_t i = 0; i < count; i++) {
        if (is_ours(environ[i])) continue;
        if (!strncmp(environ[i], "LANG=", 5) || !strncmp(environ[i], "LC_ALL=", 7)) has_lang = true;
        kept[n++] = environ[i];
    }
    kept[n++] = "TERM=xterm-256color";
    kept[n++] = "COLORTERM=truecolor";
    kept[n++] = "TERM_PROGRAM=infinitZoom";
    /* Apps opened from the Finder get no locale, which garbles accented text. */
    if (!has_lang) kept[n++] = "LANG=en_US.UTF-8";
    return kept;
}

static IZTerm *start(uint64_t item, int cols, int rows) {
    struct passwd *user = getpwuid(getuid());
    const char *shell = getenv("SHELL");
    if (!shell || access(shell, X_OK) != 0) shell = user && user->pw_shell && *user->pw_shell ? user->pw_shell : "/bin/sh";
    const char *home = getenv("HOME");
    if (!home) home = user ? user->pw_dir : "/";
    const char *slash = strrchr(shell, '/');
    char called[256];
    /* A leading dash makes it a login shell, so PATH matches the person's usual terminal. */
    snprintf(called, sizeof(called), "-%s", slash ? slash + 1 : shell);
    char *words[] = {called, NULL};
    char **environment = shell_environment();
    long limit = sysconf(_SC_OPEN_MAX);
    if (limit < 0 || limit > 4096) limit = 4096;
    struct winsize size = {.ws_row = (unsigned short)rows, .ws_col = (unsigned short)cols};
    int master = -1;
    pid_t child = forkpty(&master, NULL, NULL, &size);
    if (child == 0) {
        sigset_t none;
        sigemptyset(&none);
        sigprocmask(SIG_SETMASK, &none, NULL);
        for (int i = 1; i < NSIG; i++) signal(i, SIG_DFL);
        for (int fd = 3; fd < limit; fd++) close(fd);
        if (chdir(home) != 0) (void)!chdir("/");
        execve(shell, words, environment);
        _exit(127);
    }
    free(environment);
    if (child < 0) return NULL;
    fcntl(master, F_SETFD, FD_CLOEXEC);
    IZTerm *term = calloc(1, sizeof(IZTerm));
    term->item = item;
    term->serial = atomic_fetch_add(&g_serial, 1) + 1;
    term->master = master;
    term->cols = cols;
    term->rows = rows;
    term->shell = child;
    atomic_store(&term->held, 2);
    pthread_t thread;
    if (pthread_create(&thread, NULL, read_shell, term) != 0) {
        end_shell(term);
        atomic_store(&term->held, 1);
        let_go(term);
        return NULL;
    }
    pthread_detach(thread);
    return term;
}

static void type_into(IZTerm *term, const char *coded) {
    size_t out = 0;
    unsigned char *bytes = iz_term_decode(coded, &out);
    /* A program that has stopped reading must not freeze the app, so give up after a second. */
    fcntl(term->master, F_SETFL, fcntl(term->master, F_GETFL) | O_NONBLOCK);
    for (size_t done = 0, waits = 0; done < out && waits < 100;) {
        ssize_t sent = write(term->master, bytes + done, out - done);
        if (sent > 0) {
            done += (size_t)sent;
        } else if (sent < 0 && (errno == EAGAIN || errno == EINTR)) {
            struct pollfd room = {.fd = term->master, .events = POLLOUT};
            poll(&room, 1, 10);
            waits++;
        } else {
            break;
        }
    }
    free(bytes);
}

void iz_term_message(IZTerm **term, uint64_t item, const char *message) {
    int cols = 0, rows = 0;
    if (message[0] == 'r' && sscanf(message + 1, "%d,%d", &cols, &rows) == 2) {
        if (cols < 2 || rows < 1 || cols > 1000 || rows > 1000) return;
        if (!*term) {
            *term = start(item, cols, rows);
            if (!*term) iz_term_post(item, 0, strdup("izExit()"));
            return;
        }
        if (cols == (*term)->cols && rows == (*term)->rows) return;
        (*term)->cols = cols;
        (*term)->rows = rows;
        struct winsize size = {.ws_row = (unsigned short)rows, .ws_col = (unsigned short)cols};
        ioctl((*term)->master, TIOCSWINSZ, &size);
    } else if (message[0] == 'n' && *term && atomic_load(&(*term)->ended)) {
        cols = (*term)->cols;
        rows = (*term)->rows;
        iz_term_close(term);
        *term = start(item, cols, rows);
    } else if (*term && message[0] == 'd') {
        type_into(*term, message + 1);
    } else if (*term && message[0] == 'a') {
        atomic_fetch_sub(&(*term)->undrawn, strtol(message + 1, NULL, 10));
    }
}

void iz_term_close(IZTerm **term) {
    if (!*term) return;
    atomic_store(&(*term)->closing, true);
    let_go(*term);
    *term = NULL;
}

uint64_t iz_term_serial(const IZTerm *term) { return term ? term->serial : 0; }
