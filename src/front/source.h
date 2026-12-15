/* source.h - source files, spans and line tables.
 *
 * Text is normalised on load: a leading UTF-8 BOM is stripped and every CRLF
 * becomes LF (a lone CR is kept; the lexer treats it as whitespace). The
 * positions of the dropped CRs are remembered (source_lf_had_cr), because a
 * string literal that spans lines keeps its original bytes: 1.x printed the
 * CR of a CRLF inside a multi-line string. All Span
 * offsets are byte offsets into the normalised text. The last line needs no
 * trailing newline. Text is always NUL-terminated (text[len] == '\0').
 */
#ifndef ARNOLDC_FRONT_SOURCE_H
#define ARNOLDC_FRONT_SOURCE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "util/arena.h"

/* Half-open byte range [lo, hi) in file `file`. file == 0 means "no location"
 * (command-line or driver diagnostics). */
typedef struct Span {
    uint32_t file; /* SourceFile.id, 1-based; 0 = none */
    uint32_t lo;
    uint32_t hi;
} Span;

typedef struct LineCol {
    uint32_t line; /* 1-based */
    uint32_t col;  /* 1-based, in code points (see util/utf8.h) */
} LineCol;

typedef struct SourceFile {
    uint32_t id;         /* index + 1 in the SourceMap */
    const char *path;    /* as given by the user (used in diagnostics) */
    const char *text;    /* normalised, NUL-terminated */
    uint32_t len;
    uint32_t *line_starts; /* vec: offset of the first byte of each line */
    uint32_t line_count;   /* >= 1; a final "\n" starts an (empty) last line */
    bool had_bom;
    bool had_crlf;
    uint32_t *crlf_lf;   /* vec, ascending: offset (in text) of every '\n' that
                            was preceded by a dropped '\r' */
    uint32_t *col_marks; /* M8: vec of (offset, column - 1) pairs, ascending:
                            on a line longer than SOURCE_COL_MARK bytes, a
                            checkpoint at the first code-point boundary at or
                            after every SOURCE_COL_MARK bytes, so
                            source_line_col scans at most that many bytes
                            (it used to scan the whole line prefix: --emit
                            dumps and per-call column checks were quadratic
                            on long lines, found by fuzzing) */
    bool is_std;         /* M8: a std module (embedded or ARNOLDC_STD; set by
                            the loader before parsing): the diagnostics
                            engine reports no off-by-default (opt-in lint)
                            warning located in it, like a C compiler's
                            system headers (-Wsymbols on the std's own
                            symbol operators) */
} SourceFile;

#define SOURCE_COL_MARK 256u

typedef struct SourceMap {
    Arena *arena;
    SourceFile **files; /* vec, files[id - 1] */
} SourceMap;

static inline Span span_make(uint32_t file, uint32_t lo, uint32_t hi) {
    Span s;
    s.file = file;
    s.lo = lo;
    s.hi = hi;
    return s;
}
static inline Span span_none(void) { return span_make(0, 0, 0); }
static inline bool span_is_none(Span s) { return s.file == 0; }
/* Smallest span covering a and b (same file; a none-span yields the other). */
static inline Span span_join(Span a, Span b) {
    if (a.file == 0) return b;
    if (b.file == 0) return a;
    return span_make(a.file, a.lo < b.lo ? a.lo : b.lo, a.hi > b.hi ? a.hi : b.hi);
}

void source_map_init(SourceMap *sm, Arena *arena);
/* Add an in-memory file (bytes are copied and normalised). Never fails.
 * Sources larger than 4 GiB are not supported (asserted by the caller via
 * source_load). */
SourceFile *source_add(SourceMap *sm, const char *path, const char *bytes, size_t len);
/* Read and add a file. Returns NULL and sets *err to an errno value on
 * failure (EFBIG for files over UINT32_MAX - 1 bytes, EISDIR for directories).
 * The caller reports the diagnostic (E0630). */
SourceFile *source_load(SourceMap *sm, const char *path, int *err);
/* id 1..count; NULL for 0 or out of range. */
const SourceFile *source_get(const SourceMap *sm, uint32_t id);
size_t source_count(const SourceMap *sm);

/* Was the '\n' at text offset `lf` a CRLF in the file as read? */
bool source_lf_had_cr(const SourceFile *f, uint32_t lf);

/* Line/column of a byte offset (offset == len is valid: end of file). */
LineCol source_line_col(const SourceFile *f, uint32_t offset);
/* 1-based line containing offset. */
uint32_t source_line_of(const SourceFile *f, uint32_t offset);
/* Text of a 1-based line without its '\n'; *len_out receives its length.
 * Returns NULL for an out-of-range line. */
const char *source_line_text(const SourceFile *f, uint32_t line, size_t *len_out);
/* The text a span covers, as one line for quoting in a message: every run
 * of whitespace that contains a line break (and any `//` comment) becomes a
 * single space; string and char literals are copied unchanged. Text with no
 * line break is returned as written. Arena-allocated, NUL-terminated. Not
 * for fix-its, which must keep the source bytes. */
const char *span_one_line(Arena *a, const SourceFile *f, Span s);
/* The bytes a span covers. */
static inline const char *span_text(const SourceFile *f, Span s, size_t *len_out) {
    *len_out = s.hi - s.lo;
    return f->text + s.lo;
}

#endif
