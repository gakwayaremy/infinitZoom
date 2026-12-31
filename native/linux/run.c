#include "linux.h"
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <spawn.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

static const double LONGEST_RUN = 30, LONGEST_PATIENT_RUN = 900, REPORT_EVERY = 0.15;
static const size_t MOST_OUTPUT = 262144, MOST_PATIENT_OUTPUT = 8388608;

typedef struct {
    uint64_t item, token;
    char *file, *script, *code;
    int stopped, pid, held, patient;
} Run;

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static GHashTable *g_runs;

static void let_go(Run *run) {
    if (!g_atomic_int_dec_and_test(&run->held)) return;
    free(run->file);
    free(run->script);
    free(run->code);
    free(run);
}

static char **run_environment(const char *path) {
    char **all = g_get_environ();
    for (char **one = g_listenv(), **at = one; one; at++) {
        if (!*at) {
            g_strfreev(one);
            break;
        }
        if (iz_starts(*at, "LD_") || iz_starts(*at, "INFINITZOOM_") || iz_starts(*at, "GDK_")) all = g_environ_unsetenv(all, *at);
    }
    if (iz_session_is_wayland()) all = g_environ_setenv(all, "WAYLAND_DISPLAY", iz_session_wayland_name(), TRUE);
    if (path) all = g_environ_setenv(all, "PATH", path, TRUE);
    all = g_environ_setenv(all, "NO_COLOR", "1", TRUE);
    all = g_environ_setenv(all, "TERM", "dumb", TRUE);
    return g_environ_setenv(all, "PYTHONDONTWRITEBYTECODE", "1", TRUE);
}

static pid_t launch(char *const words[], const char *folder, char **environment, int *reader) {
    int ends[2];
    if (pipe2(ends, O_CLOEXEC) != 0) return 0;
    posix_spawn_file_actions_t files;
    posix_spawnattr_t traits;
    posix_spawn_file_actions_init(&files);
    posix_spawn_file_actions_addopen(&files, 0, "/dev/null", O_RDONLY, 0);
    posix_spawn_file_actions_adddup2(&files, ends[1], 1);
    posix_spawn_file_actions_adddup2(&files, ends[1], 2);
    posix_spawn_file_actions_addclosefrom_np(&files, 3);
    posix_spawn_file_actions_addchdir_np(&files, folder);
    posix_spawnattr_init(&traits);
    posix_spawnattr_setflags(&traits, POSIX_SPAWN_SETPGROUP | POSIX_SPAWN_SETSIGMASK | POSIX_SPAWN_SETSIGDEF);
    sigset_t none, all;
    sigemptyset(&none);
    sigfillset(&all);
    posix_spawnattr_setsigmask(&traits, &none);
    posix_spawnattr_setsigdefault(&traits, &all);
    posix_spawnattr_setpgroup(&traits, 0);
    pid_t pid = 0;
    int failed = posix_spawn(&pid, words[0], &files, &traits, words, environment);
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

static size_t room_for(const Run *run) { return run->patient ? MOST_PATIENT_OUTPUT : MOST_OUTPUT; }

static bool drain(int reader, IZString *into, size_t room) {
    char block[16384];
    bool found = false;
    ssize_t count;
    while (into->len < room && (count = read(reader, block, sizeof(block))) > 0) {
        iz_add(into, block, (size_t)count);
        found = true;
    }
    return found;
}

static void report(Run *run, const IZString *output, const char *folder) {
    char *text = iz_readable_output(output->bytes, output->len, folder);
    iz_emit_at(IZ_RAN, run->item, (double)run->token, 1, 0, text);
    free(text);
}

static int follow(Run *run, int reader, IZString *output, double longest, const char *folder) {
    double start = iz_now(), told = 0;
    bool news = false;
    int code = 0, state = 0;
    pid_t pid = g_atomic_int_get(&run->pid);
    for (;;) {
        struct pollfd watch = {.fd = reader, .events = POLLIN};
        poll(&watch, 1, 50);
        if (watch.revents & POLLHUP) usleep(5000);
        news = drain(reader, output, room_for(run)) || news;
        if (news && folder && iz_now() - told > REPORT_EVERY) {
            report(run, output, folder);
            told = iz_now();
            news = false;
        }
        if (waitpid(pid, &state, WNOHANG) == pid) {
            code = WIFEXITED(state) ? WEXITSTATUS(state) : 128 + WTERMSIG(state);
            drain(reader, output, room_for(run));
            break;
        }
        code = g_atomic_int_get(&run->stopped) ? -3 : output->len >= room_for(run) ? -2 : iz_now() - start > longest ? -1 : 0;
        if (code == 0) continue;
        kill(-pid, SIGKILL);
        waitpid(pid, &state, 0);
        break;
    }
    kill(-pid, SIGKILL);
    g_atomic_int_set(&run->pid, 0);
    close(reader);
    return code;
}

static char *g_path;

static void learn_path(void) {
    const char *shell = g_getenv("SHELL"), *home = g_get_home_dir();
    char *words[] = {(char *)(shell && *shell ? shell : "/bin/sh"), "-l", "-i", "-c", "/usr/bin/env", NULL};
    Run run = {.held = 1};
    IZString output = {0};
    int reader = -1;
    char **environment = run_environment(NULL), *found = NULL;
    iz_add_text(&output, "");
    run.pid = launch(words, home, environment, &reader);
    if (run.pid) follow(&run, reader, &output, 6, NULL);
    char **lines = g_strsplit(output.bytes, "\n", -1);
    for (char **line = lines; *line; line++) {
        if (iz_starts(*line, "PATH=")) {
            free(found);
            found = iz_format("%s:", *line + 5);
        }
    }
    g_path = iz_format("%s%s/.blood/bin:%s/.cargo/bin:%s/.local/bin:/usr/local/go/bin:/usr/local/bin:/usr/bin:/bin:/usr/sbin:/sbin:/snap/bin", found ? found : "", home, home, home);
    free(found);
    g_strfreev(lines);
    g_strfreev(environment);
    free(output.bytes);
}

static void run_now(void *with) {
    static pthread_once_t once = PTHREAD_ONCE_INIT;
    pthread_once(&once, learn_path);
    Run *run = with;
    char *shape = iz_format("%s/infinitZoom-run-XXXXXX", g_get_tmp_dir()), *folder = g_mkdtemp(shape);
    int reader = -1, ended = folder ? -3 : 126;
    IZString output = {0};
    iz_add_text(&output, "");
    double start = iz_now();
    if (folder && !g_atomic_int_get(&run->stopped)) {
        char *file = iz_format("%s/%s", folder, run->file);
        iz_write_file(file, run->code);
        free(file);
        char *words[] = {"/bin/sh", "-c", run->script, NULL}, **environment = run_environment(g_path);
        pid_t pid = launch(words, folder, environment, &reader);
        g_atomic_int_set(&run->pid, pid);
        ended = pid ? follow(run, reader, &output, run->patient ? LONGEST_PATIENT_RUN : LONGEST_RUN, folder) : 126;
        g_strfreev(environment);
    }
    char *shown = iz_readable_output(output.bytes, output.len, folder ? folder : ""), *text = iz_format("%f\n%s", iz_now() - start, shown);
    iz_emit_at(IZ_RAN, run->item, (double)run->token, 0, ended, text);
    if (folder) {
        char *words[] = {"/bin/rm", "-rf", "--", folder, NULL};
        g_spawn_sync(NULL, words, NULL, G_SPAWN_DEFAULT, NULL, NULL, NULL, NULL, NULL, NULL);
    }
    free(text);
    free(shown);
    free(shape);
    free(output.bytes);
    let_go(run);
}

void iz_run_stop(uint64_t item) {
    pthread_mutex_lock(&g_lock);
    Run *run = g_runs ? g_hash_table_lookup(g_runs, &item) : NULL;
    if (run) {
        g_hash_table_remove(g_runs, &item);
        g_atomic_int_set(&run->stopped, 1);
        let_go(run);
    }
    pthread_mutex_unlock(&g_lock);
}

void iz_runs_close(void) {
    GHashTableIter all;
    gpointer value;
    pthread_mutex_lock(&g_lock);
    if (g_runs) {
        g_hash_table_iter_init(&all, g_runs);
        while (g_hash_table_iter_next(&all, NULL, &value)) {
            int pid = g_atomic_int_get(&((Run *)value)->pid);
            if (pid > 0) kill(-pid, SIGKILL);
        }
    }
    pthread_mutex_unlock(&g_lock);
}

void iz_run(uint64_t item, uint64_t token, uint64_t patient, const uint8_t *name, size_t name_len, const uint8_t *script, size_t script_len, const uint8_t *code, size_t len) {
    iz_run_stop(item);
    Run *run = calloc(1, sizeof(Run));
    *run = (Run){.item = item, .token = token, .file = iz_text(name, name_len), .script = iz_text(script, script_len), .code = iz_text(code, len), .held = 2, .patient = patient != 0};
    pthread_mutex_lock(&g_lock);
    if (!g_runs) {
        g_runs = g_hash_table_new(g_int64_hash, g_int64_equal);
        atexit(iz_runs_close);
    }
    g_hash_table_insert(g_runs, &run->item, run);
    pthread_mutex_unlock(&g_lock);
    iz_in_background(run_now, run);
}
