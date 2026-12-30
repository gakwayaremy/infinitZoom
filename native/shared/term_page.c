#include "term.h"
#include "term_common.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <windows.h>
#endif

static const char DIGITS[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

char *iz_term_output(const unsigned char *bytes, size_t len) {
    char *script = malloc(16 + (len + 2) / 3 * 4);
    if (!script) return NULL;
    char *at = script + sprintf(script, "izOut('");
    for (size_t i = 0; i < len; i += 3) {
        unsigned long n = (unsigned long)bytes[i] << 16;
        if (i + 1 < len) n |= (unsigned long)bytes[i + 1] << 8;
        if (i + 2 < len) n |= bytes[i + 2];
        *at++ = DIGITS[n >> 18 & 63];
        *at++ = DIGITS[n >> 12 & 63];
        *at++ = i + 1 < len ? DIGITS[n >> 6 & 63] : '=';
        *at++ = i + 2 < len ? DIGITS[n & 63] : '=';
    }
    strcpy(at, "')");
    return script;
}

static int value_of(char c) {
    const char *at = c ? strchr(DIGITS, c) : NULL;
    return at ? (int)(at - DIGITS) : -1;
}

unsigned char *iz_term_decode(const char *coded, size_t *len) {
    size_t all = strlen(coded), out = 0;
    unsigned char *bytes = malloc(all / 4 * 3 + 3);
    unsigned long n = 0;
    int bits = 0;
    for (size_t i = 0; i < all && value_of(coded[i]) >= 0; i++) {
        n = n << 6 | (unsigned long)value_of(coded[i]);
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            bytes[out++] = (unsigned char)(n >> bits);
        }
    }
    *len = out;
    return bytes;
}

static char *read_part(const char *folder, const char *name) {
    char path[4096];
    snprintf(path, sizeof(path), "%s/%s", folder, name);
#ifdef _WIN32
    wchar_t wide[4096];
    FILE *file = MultiByteToWideChar(CP_UTF8, 0, path, -1, wide, 4096) ? _wfopen(wide, L"rb") : NULL;
#else
    FILE *file = fopen(path, "rb");
#endif
    if (!file) return NULL;
    char *text = NULL;
    if (fseek(file, 0, SEEK_END) == 0) {
        long size = ftell(file);
        rewind(file);
        if (size >= 0 && (text = calloc((size_t)size + 1, 1)) && fread(text, 1, (size_t)size, file) != (size_t)size) {
            free(text);
            text = NULL;
        }
    }
    fclose(file);
    return text;
}

static char *filled(char *page, const char *mark, const char *with) {
    char *at = strstr(page, mark);
    if (!at) return page;
    size_t before = (size_t)(at - page), len = strlen(with), after = strlen(at + strlen(mark));
    char *out = malloc(before + len + after + 1);
    memcpy(out, page, before);
    memcpy(out + before, with, len);
    memcpy(out + before + len, at + strlen(mark), after + 1);
    free(page);
    return out;
}

char *iz_term_page(const char *folder) {
    static const char *const parts[][2] = {{"/*XTERM_CSS*/", "xterm.css"}, {"/*XTERM_JS*/", "xterm.js"}, {"/*FIT_JS*/", "addon-fit.js"}};
    char *page = read_part(folder, "terminal.html");
    for (int i = 0; page && i < 3; i++) {
        char *part = read_part(folder, parts[i][1]);
        if (!part) {
            free(page);
            page = NULL;
            break;
        }
        page = filled(page, parts[i][0], part);
        free(part);
    }
    return page ? page : strdup("<body style='font:20px system-ui'>The terminal's files are missing. Reinstall infinitZoom.</body>");
}
