/* strbuf.h - growable byte buffer with printf-style appends (arena-backed).
 *
 * data is always NUL-terminated after any append (len excludes the NUL), so
 * sb.data can be used as a C string as long as no embedded NUL was appended.
 */
#ifndef ARNOLDC_UTIL_STRBUF_H
#define ARNOLDC_UTIL_STRBUF_H

#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>

#include "util/arena.h"

typedef struct StrBuf {
    Arena *arena;
    char *data; /* NULL until the first append */
    size_t len;
    size_t cap;
} StrBuf;

/* Escaping styles for strbuf_append_escaped. */
typedef enum EscapeStyle {
    ESC_C,    /* C string-literal body: \" \\ \n \t \r, \? (no trigraphs),
                 every other byte outside 0x20..0x7e as a 3-digit octal \ooo */
    ESC_JSON, /* JSON string body: \" \\ \n \t \r \b \f, other controls \u00XX;
                 valid UTF-8 is copied as-is, each invalid byte becomes
                 \ufffd (the output is always valid JSON) */
    ESC_SHOW  /* human display (diagnostics, token dumps): like ESC_C but
                 valid UTF-8 sequences are copied unchanged (invalid bytes
                 stay \ooo) */
} EscapeStyle;

void strbuf_init(StrBuf *sb, Arena *arena);
void strbuf_reserve(StrBuf *sb, size_t extra);
void strbuf_push(StrBuf *sb, char c);
void strbuf_append(StrBuf *sb, const char *s, size_t n);
void strbuf_puts(StrBuf *sb, const char *s);
void strbuf_printf(StrBuf *sb, const char *fmt, ...) AC_PRINTF(2, 3);
void strbuf_vprintf(StrBuf *sb, const char *fmt, va_list ap) AC_PRINTF(2, 0);
void strbuf_repeat(StrBuf *sb, char c, size_t n);
void strbuf_append_escaped(StrBuf *sb, const char *s, size_t n, EscapeStyle style);
void strbuf_clear(StrBuf *sb);            /* len = 0, keeps capacity */
const char *strbuf_cstr(StrBuf *sb);      /* never NULL ("" when empty) */
/* Copy the contents into a fresh arena string (the buffer may keep growing). */
char *strbuf_dup(const StrBuf *sb, Arena *arena);
/* Write the whole buffer to a stream; false on I/O error. */
bool strbuf_write(const StrBuf *sb, FILE *f);

#endif
