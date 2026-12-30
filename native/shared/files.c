#include "shared.h"
#include <ctype.h>
#include <stdlib.h>
#include <string.h>

static const size_t MOST_FILES = 300;

const char *const IZ_ARRIVE_SCRIPT = "document.getAnimations().forEach(a=>{a.cancel();a.play()});window.dispatchEvent(new Event('arrive'));0";

static bool is_slash(char c) {
#ifdef _WIN32
    return c == '/' || c == '\\';
#else
    return c == '/';
#endif
}

const char *iz_name_of(const char *path) {
    const char *name = path;
    for (const char *c = path; *c; c++) {
        if (is_slash(*c)) name = c + 1;
    }
    return name;
}

char *iz_folder_of(const char *path) {
    const char *name = iz_name_of(path);
    size_t len = name > path ? (size_t)(name - path - 1) : 0;
    return iz_text((const uint8_t *)path, len);
}

char *iz_read_file(const char *path, size_t *len) {
    FILE *file = iz_open_file(path, "rb");
    if (!file) return NULL;
    IZString all = {0};
    char block[65536];
    size_t got;
    iz_add(&all, "", 0);
    while ((got = fread(block, 1, sizeof(block), file)) > 0) iz_add(&all, block, got);
    fclose(file);
    if (len) *len = all.len;
    return all.bytes;
}

bool iz_write_file(const char *path, const char *text) {
    char *folder = iz_folder_of(path);
    iz_make_folders(folder);
    free(folder);
    FILE *file = iz_open_file(path, "wb");
    if (!file) return false;
    size_t len = strlen(text);
    bool whole = fwrite(text, 1, len, file) == len;
    return fclose(file) == 0 && whole;
}

void iz_append(const uint8_t *path, size_t path_len, const uint8_t *line, size_t len) {
    char *place = iz_text(path, path_len);
    FILE *file = iz_open_file(place, "ab");
    free(place);
    if (!file) return;
    fwrite(line, 1, len, file);
    fputc('\n', file);
    fclose(file);
}

uint64_t iz_exists(const uint8_t *path, size_t len) {
    char *place = iz_text(path, len);
    bool found = iz_is_file(place);
    free(place);
    return found;
}

uint64_t iz_resources(uint8_t *out, size_t cap) {
    char *folder = iz_font_folder();
    uint64_t len = iz_hand_over(folder, out, cap);
    free(folder);
    return len;
}

typedef struct {
    char *from, *to;
    uint64_t token;
} Copy;

static void copy_in_background(void *with) {
    Copy *c = with;
    char *folder = iz_folder_of(c->to);
    iz_make_folders(folder);
    bool ok = iz_copy_file(c->from, c->to);
    iz_emit_at(IZ_STORED, c->token, 0, 0, ok ? 1 : 0, "");
    free(folder);
    free(c->from);
    free(c->to);
    free(c);
}

void iz_store(const uint8_t *from, size_t from_len, const uint8_t *to, size_t to_len, uint64_t token) {
    Copy *c = malloc(sizeof(Copy));
    *c = (Copy){.from = iz_text(from, from_len), .to = iz_text(to, to_len), .token = token};
    iz_in_background(copy_in_background, c);
}

char *iz_media_of(const char *file) {
    char *folder = iz_folder_of(file);
    if (strcmp(iz_name_of(folder), "media") == 0) return folder;
    char *above = iz_folder_of(folder);
    free(folder);
    return above;
}

void iz_write_card(const char *file, const char *media, const char *source) {
    static const char *const fonts[] = {"Figtree-Regular.ttf", "Figtree-SemiBold.ttf", "Playfair-SemiBold.ttf"};
    char *from = iz_font_folder(), *into = iz_format("%s/.fonts", media);
    iz_make_folders(into);
    for (size_t i = 0; i < sizeof(fonts) / sizeof(*fonts); i++) {
        char *font = iz_format("%s/%s", from, fonts[i]), *copy = iz_format("%s/%s", into, fonts[i]);
        if (!iz_is_file(copy)) iz_copy_file(font, copy);
        free(font);
        free(copy);
    }
    char *marked = iz_format("\xEF\xBB\xBF%s", source);
    iz_write_file(file, marked);
    free(marked);
    free(from);
    free(into);
}

char *iz_swap_script(const char *source) {
    char *quoted = iz_json(source);
    char *script = iz_format("(()=>{const next=new DOMParser().parseFromString(%s,'text/html');"
                             "const now=document.querySelector('style'),then=next.querySelector('style');"
                             "if(now&&then&&now.textContent!==then.textContent)now.textContent=then.textContent;"
                             "const main=document.querySelector('main'),top=main?main.scrollTop:0;"
                             "document.body.replaceWith(next.body);"
                             "const code=document.querySelector('main'),out=document.querySelector('#out');"
                             "if(code)code.scrollTop=top;if(out)out.scrollTop=out.scrollHeight;})()",
                             quoted);
    free(quoted);
    return script;
}

char *iz_trouble_page(const char *why) {
    IZString safe = {0};
    iz_add(&safe, "", 0);
    for (const char *c = why; *c; c++) {
        if (*c == '<') iz_add_text(&safe, "&lt;");
        else if (*c == '&') iz_add_text(&safe, "&amp;");
        else iz_add(&safe, c, 1);
    }
    char *page = iz_format("<body style='font:20px Figtree,system-ui;background:#f5f5f5;color:#1e1e1e;display:grid;"
                           "place-items:center;height:100vh;margin:0'><div style='max-width:32em;padding:2em'>"
                           "<h1 style='font:600 32px Playfair Display,serif'>This page didn't open</h1><p>%s</p>"
                           "<p>Check the address and your connection, then press Reload.</p></div></body>",
                           safe.bytes);
    free(safe.bytes);
    return page;
}

typedef struct {
    char **names;
    size_t count, room;
} Names;

static void keep_name(Names *all, char *name) {
    if (all->count == all->room) {
        all->room = all->room ? all->room * 2 : 32;
        all->names = realloc(all->names, all->room * sizeof(char *));
    }
    all->names[all->count++] = name;
}

static bool has_name(const Names *all, const char *name) {
    for (size_t i = 0; i < all->count; i++) {
        if (strcmp(all->names[i], name) == 0) return true;
    }
    return false;
}

static void free_names(Names *all) {
    for (size_t i = 0; i < all->count; i++) free(all->names[i]);
    free(all->names);
}

static bool begins(const char *at, const char *word) {
    for (; *word; at++, word++) {
        if (tolower((unsigned char)*at) != *word) return false;
    }
    return true;
}

static const char *skip_blanks(const char *at) {
    while (isspace((unsigned char)*at)) at++;
    return at;
}

static const char *reference_at(const char *text, const char *at) {
    static const char *const names[] = {"src", "href", "poster", "data"};
    bool fresh = at == text || !(isalnum((unsigned char)at[-1]) || at[-1] == '_');
    for (size_t i = 0; fresh && i < 4; i++) {
        if (!begins(at, names[i])) continue;
        const char *after = skip_blanks(at + strlen(names[i]));
        if (*after != '=') continue;
        after = skip_blanks(after + 1);
        return *after == '"' || *after == '\'' ? after + 1 : after;
    }
    if (begins(at, "url(")) {
        const char *after = skip_blanks(at + 4);
        return *after == '"' || *after == '\'' ? after + 1 : after;
    }
    if (begins(at, "@import")) {
        const char *after = skip_blanks(at + 7);
        if (*after == '"' || *after == '\'') return after + 1;
    }
    return NULL;
}

static int hex_value(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    c = (char)tolower((unsigned char)c);
    return c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
}

static char *plain_name(const char *from, size_t len) {
    char *name = malloc(len + 1);
    size_t at = 0;
    for (size_t i = 0; i < len && from[i] != '?' && from[i] != '#'; i++) {
        if (from[i] == '%' && i + 2 < len && hex_value(from[i + 1]) >= 0 && hex_value(from[i + 2]) >= 0) {
            name[at++] = (char)(hex_value(from[i + 1]) * 16 + hex_value(from[i + 2]));
            i += 2;
        } else {
            name[at++] = from[i];
        }
    }
    name[at] = 0;
    return name;
}

static Names mentioned_files(const char *text) {
    Names found = {0};
    for (const char *at = text; *at; at++) {
        const char *start = reference_at(text, at);
        if (!start) continue;
        size_t len = strcspn(start, "\"'()<> \t\r\n");
        char *name = plain_name(start, len);
        if (*name && !is_slash(*name) && !strchr(name, ':')) keep_name(&found, name);
        else free(name);
    }
    return found;
}

static bool holds_references(const char *path) {
    const char *dot = strrchr(iz_name_of(path), '.');
    return dot && (begins(dot, ".css") || begins(dot, ".html") || begins(dot, ".htm") || begins(dot, ".svg"));
}

static bool is_hidden(const char *path) {
    for (const char *c = path; *c; c++) {
        if (is_slash(*c) && c[1] == '.') return true;
    }
    return *path == '.';
}

static bool copy_beside(const char *place, const char *relative, const char *target) {
    char *copy = iz_format("%s/%s", target, relative), *folder = iz_folder_of(copy);
    iz_make_folders(folder);
    bool ok = iz_copy_file(place, copy);
    free(folder);
    free(copy);
    return ok;
}

uint64_t iz_gather(const uint8_t *from, size_t from_len, const uint8_t *to, size_t to_len) {
    char *asked = iz_text(from, from_len), *target = iz_text(to, to_len), *page = iz_real_path(asked);
    free(asked);
    if (!page) {
        free(target);
        return 0;
    }
    char *root = iz_folder_of(page);
    size_t root_len = strlen(root);
    Names seen = {0};
    uint64_t copied = 0;
    keep_name(&seen, page);
    for (size_t next = 0; next < seen.count && copied < MOST_FILES; next++) {
        const char *reader = seen.names[next];
        if (next > 0 && !holds_references(reader)) continue;
        char *text = iz_read_file(reader, NULL), *folder = iz_folder_of(reader);
        Names names = text ? mentioned_files(text) : (Names){0};
        for (size_t i = 0; i < names.count && copied < MOST_FILES; i++) {
            char *joined = iz_format("%s/%s", folder, names.names[i]), *place = iz_real_path(joined);
            free(joined);
            bool inside = place && strncmp(place, root, root_len) == 0 && is_slash(place[root_len]);
            if (inside && !is_hidden(place + root_len + 1) && !has_name(&seen, place) && iz_is_file(place)) {
                if (copy_beside(place, place + root_len + 1, target)) copied++;
                keep_name(&seen, place);
            } else {
                free(place);
            }
        }
        free_names(&names);
        free(folder);
        free(text);
    }
    free_names(&seen);
    free(root);
    free(target);
    return copied;
}
