/* utf8.c - strict UTF-8 decoding, validation and column counting. */
#include "util/utf8.h"

bool utf8_decode(const char *s, size_t len, uint32_t *cp, size_t *advance) {
    const unsigned char *p = (const unsigned char *)s;
    unsigned char b0 = p[0];
    size_t n, i;
    uint32_t c, min;
    if (b0 < 0x80) {
        *cp = b0;
        *advance = 1;
        return true;
    }
    if (b0 >= 0xC2 && b0 <= 0xDF) {
        n = 2;
        c = b0 & 0x1Fu;
        min = 0x80;
    } else if (b0 >= 0xE0 && b0 <= 0xEF) {
        n = 3;
        c = b0 & 0x0Fu;
        min = 0x800;
    } else if (b0 >= 0xF0 && b0 <= 0xF4) {
        n = 4;
        c = b0 & 0x07u;
        min = 0x10000;
    } else {
        goto bad; /* continuation byte, C0/C1 overlong lead, or F5..FF */
    }
    if (len < n) goto bad;
    for (i = 1; i < n; i++) {
        if (!utf8_is_continuation(p[i])) goto bad;
        c = (c << 6) | (p[i] & 0x3Fu);
    }
    if (c < min || c > 0x10FFFF || (c >= 0xD800 && c <= 0xDFFF)) goto bad;
    *cp = c;
    *advance = n;
    return true;
bad:
    *cp = b0;
    *advance = 1;
    return false;
}

bool utf8_valid(const char *s, size_t len, size_t *bad_offset) {
    size_t i = 0;
    while (i < len) {
        uint32_t cp;
        size_t adv;
        if ((unsigned char)s[i] < 0x80) {
            i++;
            continue;
        }
        if (!utf8_decode(s + i, len - i, &cp, &adv)) {
            if (bad_offset) *bad_offset = i;
            return false;
        }
        i += adv;
    }
    return true;
}

size_t utf8_count_columns(const char *s, size_t len) {
    size_t i = 0, cols = 0;
    while (i < len) {
        uint32_t cp;
        size_t adv = 1;
        if ((unsigned char)s[i] >= 0x80) utf8_decode(s + i, len - i, &cp, &adv);
        i += adv;
        cols++;
    }
    return cols;
}

uint32_t utf8_column(const char *line_start, size_t off) {
    return (uint32_t)(utf8_count_columns(line_start, off) + 1);
}

size_t utf8_encode(uint32_t cp, char out[4]) {
    if (cp < 0x80) {
        out[0] = (char)cp;
        return 1;
    }
    if (cp < 0x800) {
        out[0] = (char)(0xC0 | (cp >> 6));
        out[1] = (char)(0x80 | (cp & 0x3F));
        return 2;
    }
    if (cp >= 0xD800 && cp <= 0xDFFF) return 0;
    if (cp < 0x10000) {
        out[0] = (char)(0xE0 | (cp >> 12));
        out[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
        out[2] = (char)(0x80 | (cp & 0x3F));
        return 3;
    }
    if (cp <= 0x10FFFF) {
        out[0] = (char)(0xF0 | (cp >> 18));
        out[1] = (char)(0x80 | ((cp >> 12) & 0x3F));
        out[2] = (char)(0x80 | ((cp >> 6) & 0x3F));
        out[3] = (char)(0x80 | (cp & 0x3F));
        return 4;
    }
    return 0;
}
