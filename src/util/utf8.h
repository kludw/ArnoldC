/* utf8.h - UTF-8 checking (invalid UTF-8 is only ever a warning, W0004) and
 * column computation for diagnostics.
 *
 * Columns are 1-based and count code points; every byte of an invalid
 * sequence counts as one column. A tab counts as one column.
 */
#ifndef ARNOLDC_UTIL_UTF8_H
#define ARNOLDC_UTIL_UTF8_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Decode one code point at s[0..len). Returns true for a valid, shortest-form,
 * non-surrogate scalar <= U+10FFFF and sets *cp and *advance. On invalid
 * input returns false with *advance = 1 and *cp = the raw byte.
 * len must be >= 1. */
bool utf8_decode(const char *s, size_t len, uint32_t *cp, size_t *advance);

/* True if all of s[0..len) is valid UTF-8. On failure *bad_offset (if not
 * NULL) receives the offset of the first invalid byte. */
bool utf8_valid(const char *s, size_t len, size_t *bad_offset);

/* Number of columns (code points; invalid bytes count 1 each) in s[0..len). */
size_t utf8_count_columns(const char *s, size_t len);

/* 1-based column of byte offset `off` within a line starting at line_start. */
uint32_t utf8_column(const char *line_start, size_t off);

/* Encode cp (<= 0x10FFFF) into out[0..4); returns bytes written (0 if invalid). */
size_t utf8_encode(uint32_t cp, char out[4]);

static inline bool utf8_is_continuation(unsigned char b) { return (b & 0xC0u) == 0x80u; }

#endif
