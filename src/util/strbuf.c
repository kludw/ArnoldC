/* strbuf.c - growable, arena-backed byte buffer. */
#include "util/strbuf.h"

#include <string.h>

#include "util/utf8.h"

void strbuf_init(StrBuf *sb, Arena *arena) {
    sb->arena = arena;
    sb->data = NULL;
    sb->len = 0;
    sb->cap = 0;
}

void strbuf_reserve(StrBuf *sb, size_t extra) {
    size_t need = sb->len + extra + 1; /* + NUL */
    size_t ncap;
    if (need <= sb->cap) return;
    ncap = sb->cap ? sb->cap * 2 : 64;
    while (ncap < need) ncap *= 2;
    sb->data = (char *)arena_realloc(sb->arena, sb->data, sb->cap, ncap);
    sb->cap = ncap;
}

void strbuf_append(StrBuf *sb, const char *s, size_t n) {
    strbuf_reserve(sb, n);
    if (n) memcpy(sb->data + sb->len, s, n);
    sb->len += n;
    sb->data[sb->len] = '\0';
}

void strbuf_push(StrBuf *sb, char c) {
    strbuf_reserve(sb, 1);
    sb->data[sb->len++] = c;
    sb->data[sb->len] = '\0';
}

void strbuf_puts(StrBuf *sb, const char *s) { strbuf_append(sb, s, strlen(s)); }

void strbuf_repeat(StrBuf *sb, char c, size_t n) {
    strbuf_reserve(sb, n);
    memset(sb->data + sb->len, (unsigned char)c, n);
    sb->len += n;
    sb->data[sb->len] = '\0';
}

void strbuf_vprintf(StrBuf *sb, const char *fmt, va_list ap) {
    va_list ap2;
    int n;
    size_t room = sb->cap > sb->len ? sb->cap - sb->len : 0;
    /* M9 (perf): format straight into the free capacity; only when it does
     * not fit (or there is none yet) grow and format again. Most calls fit,
     * so most calls format once instead of twice (a measuring pass, then
     * the real one). */
    va_copy(ap2, ap);
    n = vsnprintf(room ? sb->data + sb->len : NULL, room, fmt, ap2);
    va_end(ap2);
    if (n <= 0) {
        strbuf_reserve(sb, 0);
        sb->data[sb->len] = '\0';
        return;
    }
    if ((size_t)n < room) {
        sb->len += (size_t)n;
        return;
    }
    strbuf_reserve(sb, (size_t)n);
    vsnprintf(sb->data + sb->len, (size_t)n + 1, fmt, ap);
    sb->len += (size_t)n;
}

void strbuf_printf(StrBuf *sb, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    strbuf_vprintf(sb, fmt, ap);
    va_end(ap);
}

void strbuf_append_escaped(StrBuf *sb, const char *s, size_t n, EscapeStyle style) {
    size_t i;
    for (i = 0; i < n; i++) {
        unsigned char ch = (unsigned char)s[i];
        switch (ch) {
        case '"': strbuf_append(sb, "\\\"", 2); continue;
        case '\\': strbuf_append(sb, "\\\\", 2); continue;
        case '\n': strbuf_append(sb, "\\n", 2); continue;
        case '\t': strbuf_append(sb, "\\t", 2); continue;
        case '\r': strbuf_append(sb, "\\r", 2); continue;
        default: break;
        }
        if (ch >= 0x80 && style != ESC_C) {
            /* Valid UTF-8 is copied whole; an invalid byte must not reach a
             * JSON consumer (U+FFFD) or a terminal (\ooo), nor may a C1
             * control reach a terminal. */
            uint32_t cp;
            size_t adv;
            if (utf8_decode(s + i, n - i, &cp, &adv) && (style == ESC_JSON || cp >= 0xA0)) {
                strbuf_append(sb, s + i, adv);
                i += adv - 1;
            } else if (style == ESC_JSON) {
                strbuf_append(sb, "\\ufffd", 6);
            } else {
                /* invalid, or a C1 control (U+0080..U+009F): every byte as \ooo */
                size_t k, nb = adv ? adv : 1;
                for (k = 0; k < nb; k++) strbuf_printf(sb, "\\%03o", (unsigned char)s[i + k]);
                i += nb - 1;
            }
            continue;
        }
        if (style == ESC_JSON) {
            if (ch == '\b') strbuf_append(sb, "\\b", 2);
            else if (ch == '\f') strbuf_append(sb, "\\f", 2);
            else if (ch < 0x20 || ch == 0x7f) strbuf_printf(sb, "\\u%04x", ch);
            else strbuf_push(sb, (char)ch);
        } else {
            if (ch == '?' && style == ESC_C) strbuf_append(sb, "\\?", 2);
            else if (ch >= 0x20 && ch < 0x7f) strbuf_push(sb, (char)ch);
            else strbuf_printf(sb, "\\%03o", ch);
        }
    }
    strbuf_reserve(sb, 0);
}

void strbuf_clear(StrBuf *sb) {
    sb->len = 0;
    if (sb->data) sb->data[0] = '\0';
}

const char *strbuf_cstr(StrBuf *sb) {
    if (!sb->data) strbuf_reserve(sb, 0); /* zeroed: data[0] == '\0' */
    return sb->data;
}

char *strbuf_dup(const StrBuf *sb, Arena *arena) {
    return arena_strndup(arena, sb->data ? sb->data : "", sb->len);
}

bool strbuf_write(const StrBuf *sb, FILE *f) {
    if (sb->len == 0) return true;
    return fwrite(sb->data, 1, sb->len, f) == sb->len;
}
