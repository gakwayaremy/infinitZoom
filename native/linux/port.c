#include "linux.h"
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include <linux/fs.h>

struct IZLock {
    pthread_mutex_t mutex;
};

IZLock *iz_lock_new(void) {
    IZLock *lock = malloc(sizeof(IZLock));
    pthread_mutex_init(&lock->mutex, NULL);
    return lock;
}

void iz_lock(IZLock *lock) { pthread_mutex_lock(&lock->mutex); }
void iz_unlock(IZLock *lock) { pthread_mutex_unlock(&lock->mutex); }

double iz_now(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec + (double)t.tv_nsec / 1e9;
}

typedef struct {
    void (*work)(void *);
    void *with;
} Job;

static void *run_job(void *job) {
    Job j = *(Job *)job;
    free(job);
    j.work(j.with);
    return NULL;
}

void iz_in_background(void (*work)(void *), void *with) {
    Job *job = malloc(sizeof(Job));
    *job = (Job){work, with};
    pthread_t thread;
    if (pthread_create(&thread, NULL, run_job, job) == 0) pthread_detach(thread);
    else run_job(job);
}

FILE *iz_open_file(const char *path, const char *mode) {
    char *closing = iz_format("%se", mode);
    FILE *file = fopen(path, closing);
    free(closing);
    return file;
}

bool iz_make_folders(const char *path) { return g_mkdir_with_parents(path, 0700) == 0; }

bool iz_is_file(const char *path) {
    struct stat info;
    return stat(path, &info) == 0 && S_ISREG(info.st_mode) && access(path, R_OK) == 0;
}

bool iz_remove_file(const char *path) { return unlink(path) == 0; }
char *iz_real_path(const char *path) { return realpath(path, NULL); }

static bool copy_bytes(int from, int to) {
    if (ioctl(to, FICLONE, from) == 0) return true;
    char block[1 << 17];
    ssize_t got;
    while ((got = read(from, block, sizeof(block))) != 0) {
        if (got < 0 && errno == EINTR) continue;
        if (got < 0) return false;
        for (ssize_t done = 0; done < got;) {
            ssize_t sent = write(to, block + done, (size_t)(got - done));
            if (sent < 0 && errno == EINTR) continue;
            if (sent <= 0) return false;
            done += sent;
        }
    }
    return true;
}

bool iz_copy_file(const char *from, const char *to) {
    int in = open(from, O_RDONLY | O_CLOEXEC);
    if (in < 0) return false;
    int out = open(to, O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW | O_CLOEXEC, 0600);
    bool ok = out >= 0 && copy_bytes(in, out);
    close(in);
    if (out >= 0) ok = close(out) == 0 && ok;
    if (!ok && out >= 0) unlink(to);
    return ok;
}

static char *program_path(void) {
    char path[PATH_MAX];
    ssize_t len = readlink("/proc/self/exe", path, sizeof(path));
    return iz_text((const uint8_t *)path, len > 0 ? (size_t)len : 0);
}

/* Only Windows has a software renderer to fall back to. */
uint64_t iz_retry_in_software(void) { return 0; }

char *iz_font_folder(void) {
    static const char *const places[] = {"../share/infinitzoom/fonts", "fonts", "../../assets/fonts"};
    char *program = program_path(), *folder = iz_folder_of(program), *found = NULL;
    for (size_t i = 0; i < sizeof(places) / sizeof(*places) && !found; i++) {
        char *tried = iz_format("%s/%s/Figtree-Regular.ttf", folder, places[i]);
        char *real = iz_real_path(tried);
        if (real) found = iz_folder_of(real);
        free(real);
        free(tried);
    }
    free(program);
    free(folder);
    if (found) return found;
    char *here = g_get_current_dir();
    found = iz_format("%s/assets/fonts", here);
    g_free(here);
    return found;
}

uint64_t iz_program(uint8_t *out, size_t cap) {
    char *program = program_path();
    uint64_t len = iz_hand_over(program, out, cap);
    free(program);
    return len;
}

uint64_t iz_clock(uint8_t *out, size_t cap) {
    GDateTime *now = g_date_time_new_now_local();
    char *text = g_date_time_format(now, "%Y-%m-%dT%H:%M:%S%:z");
    uint64_t len = iz_hand_over(text, out, cap);
    g_free(text);
    g_date_time_unref(now);
    return len;
}

uint64_t iz_trash(const uint8_t *path, size_t len) {
    char *place = iz_text(path, len);
    GFile *file = g_file_new_for_path(place);
    bool gone = g_file_trash(file, NULL, NULL);
    g_object_unref(file);
    free(place);
    return gone;
}

uint64_t iz_recording_path(const uint8_t *name, size_t len, uint8_t *out, size_t cap) {
    const char *chosen = g_getenv("INFINITZOOM_RECORDINGS"), *videos = g_get_user_special_dir(G_USER_DIRECTORY_VIDEOS);
    char *folder = chosen ? strdup(chosen) : videos ? iz_format("%s/infinitZoom", videos) : iz_format("%s/Videos/infinitZoom", g_get_home_dir());
    char *asked = iz_text(name, len), *clean = iz_clean_name(asked);
    GDateTime *now = g_date_time_new_now_local();
    char *when = g_date_time_format(now, "%Y-%m-%d %H.%M.%S");
    char *path = iz_format("%s/%s %s.mp4", folder, clean, when);
    uint64_t size = iz_hand_over(path, out, cap);
    g_date_time_unref(now);
    g_free(when);
    free(path);
    free(clean);
    free(asked);
    free(folder);
    return size;
}
