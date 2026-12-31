#include "shared.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

typedef enum { REEL_NONE, REEL_COUNTING, REEL_STARTING, REEL_ROLLING, REEL_CLOSING, REEL_RESTING, REEL_JOINING } State;

static struct {
    IZLock *lock;
    const IZReelPort *port;
    State state;
    char *file, *clock;
    IZPiece *pieces;
    size_t count;
    int left, made;
    double cut, rolled_at, kept;
    bool stopping, again, live;
} r;

static void set_state(State state) {
    iz_lock(r.lock);
    r.state = state;
    r.kept = 0;
    for (size_t i = 0; i < r.count; i++) r.kept += r.pieces[i].keep;
    if (state == REEL_ROLLING) r.rolled_at = iz_now();
    iz_unlock(r.lock);
}

static void say(const char *clock) {
    if (clock != r.clock) {
        free(r.clock);
        r.clock = strdup(clock);
    }
    r.port->dress_bar(r.clock, r.state == REEL_RESTING, !r.live && (r.state == REEL_RESTING || r.state == REEL_ROLLING));
}

static void say_and_free(char *clock) {
    say(clock);
    free(clock);
}

bool iz_reel_open(void) { return r.state != REEL_NONE; }

double iz_reel_time(void) {
    if (!r.lock) return 0;
    iz_lock(r.lock);
    double time = r.state == REEL_NONE ? 0 : r.kept + (r.state == REEL_ROLLING ? iz_now() - r.rolled_at : 0);
    iz_unlock(r.lock);
    return time;
}

static void close_with(double state, const char *text) {
    if (r.state == REEL_NONE) return;
    const IZReelPort *port = r.port;
    port->timer(0);
    port->close();
    port->hide_bar();
    for (size_t i = 0; i < r.count; i++) free(r.pieces[i].file);
    free(r.pieces);
    r.pieces = NULL;
    r.count = 0;
    set_state(REEL_NONE);
    iz_emit_at(IZ_RECORDING, 0, 0, 0, state, text);
}

void iz_reel_fail(const char *why) { close_with(REEL_FAILED, why); }

static void count_down(void) {
    set_state(REEL_COUNTING);
    r.left = 3;
    r.port->timer(1000);
    iz_reel_tick();
}

void iz_reel_begin(const IZReelPort *port, const char *file, bool live) {
    if (!r.lock) r.lock = iz_lock_new();
    free(r.file);
    r.file = strdup(file);
    r.port = port;
    r.cut = -1;
    r.made = 0;
    r.stopping = r.again = false;
    r.live = live;
    port->show_bar();
    count_down();
}

static void start_piece(void) {
    char *folder = iz_folder_of(r.file), *name = strdup(iz_name_of(r.file)), *dot = strrchr(name, '.');
    if (dot) *dot = 0;
    iz_make_folders(folder);
    r.pieces = realloc(r.pieces, (r.count + 1) * sizeof(IZPiece));
    r.pieces[r.count] = (IZPiece){.file = iz_format("%s/.%s part %d.mp4", folder, name, ++r.made)};
    const char *piece = r.pieces[r.count++].file;
    free(folder);
    free(name);
    r.port->timer(0);
    set_state(REEL_STARTING);
    say("Starting");
    r.port->roll(piece);
}

void iz_reel_tick(void) {
    if (r.state == REEL_COUNTING) {
        if (r.left > 0) say_and_free(iz_format("Starts in %d", r.left--));
        else start_piece();
    } else if (r.state == REEL_ROLLING) {
        int all = (int)iz_reel_time();
        say_and_free(iz_format("%s%d:%02d", r.live ? "Live " : "", all / 60, all % 60));
    }
}

void iz_reel_rolled(void) {
    if (r.state != REEL_STARTING) return;
    set_state(REEL_ROLLING);
    iz_emit_at(IZ_RECORDING, 0, 0, 0, REEL_STARTED, "");
    if (r.stopping) {
        iz_reel_hold();
        return;
    }
    r.port->timer(500);
    iz_reel_tick();
}

void iz_reel_hold(void) {
    if (r.state != REEL_ROLLING) return;
    if (r.count) r.pieces[r.count - 1].keep = iz_now() - r.rolled_at;
    set_state(REEL_CLOSING);
    r.port->timer(0);
    say(r.stopping ? "Saving" : "Pausing");
    r.port->hold();
}

static void trim_to(double at) {
    double start = 0;
    size_t kept = 0;
    for (size_t i = 0; i < r.count; i++) {
        double room = at - start;
        start += r.pieces[i].keep;
        if (r.pieces[i].keep > room) {
            r.pieces[i].keep = room;
            r.pieces[i].cut = true;
        }
        if (r.pieces[i].keep > 0.05) {
            r.pieces[kept++] = r.pieces[i];
        } else {
            iz_remove_file(r.pieces[i].file);
            free(r.pieces[i].file);
        }
    }
    r.count = kept;
}

static void join(void) {
    if (!r.count) {
        close_with(REEL_CANCELLED, "");
        return;
    }
    set_state(REEL_JOINING);
    say("Saving");
    r.port->join(r.pieces, r.count, r.file);
}

void iz_reel_piece_closed(double seconds) {
    if (r.state != REEL_CLOSING && r.state != REEL_ROLLING && r.state != REEL_STARTING) return;
    if (r.count) r.pieces[r.count - 1].keep = isfinite(seconds) && seconds > 0 ? seconds : 0;
    trim_to(r.cut >= 0 ? r.cut : INFINITY);
    r.cut = -1;
    if (r.stopping) {
        join();
        return;
    }
    set_state(REEL_RESTING);
    r.port->timer(0);
    say("Paused");
    iz_emit_at(IZ_RECORDING, 0, 0, 0, REEL_PAUSED, "");
    if (r.again) {
        r.again = false;
        count_down();
    }
}

void iz_reel_progress(double part) {
    if (r.state == REEL_JOINING) say_and_free(iz_format("Saving %d%%", (int)(part < 0 ? 0 : part > 1 ? 100 : part * 100)));
}

void iz_reel_joined(const char *problem) {
    if (r.state != REEL_JOINING) return;
    if (problem) {
        char *why = iz_format("%s The parts are still in the recordings folder as hidden files.", problem);
        close_with(REEL_FAILED, why);
        free(why);
        return;
    }
    for (size_t i = 0; i < r.count; i++) iz_remove_file(r.pieces[i].file);
    close_with(REEL_SAVED, r.file);
}

void iz_reel_resume(void) {
    if (r.state == REEL_RESTING) count_down();
}

void iz_reel_toggle(void) {
    if (r.state == REEL_RESTING) count_down();
    else iz_reel_hold();
}

void iz_reel_retake(double at) {
    if (r.state == REEL_RESTING) {
        trim_to(at);
        count_down();
    } else if (r.state == REEL_ROLLING) {
        r.cut = at;
        r.again = true;
        iz_reel_hold();
    }
}

void iz_reel_finish(void) {
    r.again = false;
    if (r.state == REEL_COUNTING || r.state == REEL_RESTING) {
        r.port->timer(0);
        join();
    } else if (r.state == REEL_ROLLING) {
        r.stopping = true;
        iz_reel_hold();
    } else if (r.state == REEL_STARTING || r.state == REEL_CLOSING) {
        r.stopping = true;
        say("Saving");
    }
}
