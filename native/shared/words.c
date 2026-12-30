#include "shared.h"
#include <ctype.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

char *iz_text(const uint8_t *bytes, size_t len) {
    char *text = malloc(len + 1);
    if (len) memcpy(text, bytes, len);
    text[len] = 0;
    return text;
}

char *iz_format(const char *shape, ...) {
    va_list first, second;
    va_start(first, shape);
    va_copy(second, first);
    int len = vsnprintf(NULL, 0, shape, first);
    va_end(first);
    char *text = malloc((size_t)len + 1);
    vsnprintf(text, (size_t)len + 1, shape, second);
    va_end(second);
    return text;
}

void iz_add(IZString *s, const char *bytes, size_t len) {
    if (s->len + len + 1 > s->room) {
        s->room = (s->len + len + 1) * 2;
        s->bytes = realloc(s->bytes, s->room);
    }
    memcpy(s->bytes + s->len, bytes, len);
    s->len += len;
    s->bytes[s->len] = 0;
}

void iz_add_text(IZString *s, const char *text) { iz_add(s, text, strlen(text)); }

bool iz_starts(const char *text, const char *head) { return strncmp(text, head, strlen(head)) == 0; }

uint64_t iz_hand_over(const char *text, uint8_t *out, size_t cap) {
    size_t len = text ? strlen(text) : 0;
    if (!len || len > cap) return 0;
    memcpy(out, text, len);
    return len;
}

char *iz_json(const char *text) {
    IZString out = {0};
    iz_add_text(&out, "\"");
    for (const unsigned char *c = (const unsigned char *)text; *c; c++) {
        if (*c == '"' || *c == '\\') {
            char pair[2] = {'\\', (char)*c};
            iz_add(&out, pair, 2);
        } else if (*c < 32 || *c == '<') {
            char code[8];
            snprintf(code, sizeof(code), "\\u%04x", *c);
            iz_add_text(&out, code);
        } else {
            iz_add(&out, (const char *)c, 1);
        }
    }
    iz_add_text(&out, "\"");
    return out.bytes;
}

char *iz_base64(const uint8_t *bytes, size_t len) {
    static const char letters[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    char *out = malloc((len + 2) / 3 * 4 + 1), *at = out;
    for (size_t i = 0; i < len; i += 3) {
        uint32_t block = (uint32_t)bytes[i] << 16 | (i + 1 < len ? (uint32_t)bytes[i + 1] << 8 : 0) | (i + 2 < len ? bytes[i + 2] : 0);
        *at++ = letters[block >> 18];
        *at++ = letters[block >> 12 & 63];
        *at++ = i + 1 < len ? letters[block >> 6 & 63] : '=';
        *at++ = i + 2 < len ? letters[block & 63] : '=';
    }
    *at = 0;
    return out;
}

char *iz_clean_name(const char *name) {
    char *clean = strdup(name);
    for (char *c = clean; *c; c++) {
        if (strchr("/:\\*?\"<>|", *c) || (unsigned char)*c < 32) *c = '-';
    }
    return clean;
}

static bool valid_utf8(const unsigned char *s, size_t len) {
    for (size_t i = 0; i < len;) {
        size_t extra = s[i] < 0x80 ? 0 : (s[i] >> 5) == 6 && s[i] >= 0xC2 ? 1 : (s[i] >> 4) == 14 ? 2 : (s[i] >> 3) == 30 && s[i] <= 0xF4 ? 3 : 9;
        if (extra == 9 || i + extra >= len + (extra == 0)) return false;
        if (extra == 2 && ((s[i] == 0xE0 && s[i + 1] < 0xA0) || (s[i] == 0xED && s[i + 1] > 0x9F))) return false;
        if (extra == 3 && ((s[i] == 0xF0 && s[i + 1] < 0x90) || (s[i] == 0xF4 && s[i + 1] > 0x8F))) return false;
        for (size_t k = 1; k <= extra; k++) {
            if ((s[i + k] & 0xC0) != 0x80) return false;
        }
        i += extra + 1;
    }
    return true;
}

static char *as_utf8(const char *bytes, size_t len) {
    for (size_t cut = 0; cut < 4 && cut <= len; cut++) {
        if (valid_utf8((const unsigned char *)bytes, len - cut)) return iz_text((const uint8_t *)bytes, len - cut);
    }
    IZString out = {0};
    iz_add(&out, "", 0);
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)bytes[i];
        char pair[2] = {(char)(0xC0 | c >> 6), (char)(0x80 | (c & 63))};
        if (c < 0x80) iz_add(&out, bytes + i, 1);
        else iz_add(&out, pair, 2);
    }
    return out.bytes;
}

char *iz_readable_output(const char *bytes, size_t len, const char *folder) {
    IZString plain = {0};
    size_t head = strlen(folder);
    iz_add(&plain, "", 0);
    for (size_t i = 0; i < len;) {
        if (bytes[i] == 27 && i + 1 < len && bytes[i + 1] == '[') {
            i += 2;
            while (i < len && (isdigit((unsigned char)bytes[i]) || bytes[i] == ';' || bytes[i] == '?')) i++;
            i++;
        } else if (head && len - i > head && memcmp(bytes + i, folder, head) == 0 && (bytes[i + head] == '/' || bytes[i + head] == '\\')) {
            i += head + 1;
        } else {
            if (bytes[i] && !(bytes[i] == '\r' && i + 1 < len && bytes[i + 1] == '\n')) iz_add(&plain, bytes + i, 1);
            i++;
        }
    }
    char *text = as_utf8(plain.bytes, plain.len);
    free(plain.bytes);
    return text;
}
