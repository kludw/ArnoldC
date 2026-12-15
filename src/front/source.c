/* source.c - loading, normalisation (BOM, CRLF) and line tables. */
#if !defined(_POSIX_C_SOURCE) || _POSIX_C_SOURCE < 200809L
#undef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif

#include "front/source.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

#include "util/utf8.h"
#include "util/vec.h"

void source_map_init(SourceMap *sm, Arena *arena) {
    sm->arena = arena;
    sm->files = NULL;
}

SourceFile *source_add(SourceMap *sm, const char *path, const char *bytes, size_t len) {
    Arena *a = sm->arena;
    SourceFile *f = ARENA_NEW(a, SourceFile);
    char *text;
    size_t i = 0, w = 0;
    f->path = arena_strdup(a, path);
    if (len >= 3 && (unsigned char)bytes[0] == 0xEF && (unsigned char)bytes[1] == 0xBB &&
        (unsigned char)bytes[2] == 0xBF) {
        f->had_bom = true;
        i = 3;
    }
    text = (char *)arena_alloc_aligned(a, len - i + 1, 1);
    for (; i < len; i++) {
        if (bytes[i] == '\r' && i + 1 < len && bytes[i + 1] == '\n') {
            f->had_crlf = true;
            vec_push(a, f->crlf_lf, (uint32_t)w); /* the '\n' lands at text[w] */
            continue; /* drop the CR of a CRLF pair */
        }
        text[w++] = bytes[i];
    }
    text[w] = '\0';
    f->text = text;
    f->len = (uint32_t)w;
    vec_push(a, f->line_starts, 0u);
    for (i = 0; i < w; i++)
        if (text[i] == '\n') vec_push(a, f->line_starts, (uint32_t)(i + 1));
    f->line_count = (uint32_t)vec_len(f->line_starts);
    {
        /* column checkpoints of long lines (SourceFile.col_marks): each
         * line is decoded once, exactly as utf8_count_columns does */
        uint32_t ln;
        for (ln = 0; ln < f->line_count; ln++) {
            uint32_t pos = f->line_starts[ln], col = 0;
            uint32_t end = ln + 1 < f->line_count ? f->line_starts[ln + 1] : f->len;
            uint32_t next = pos + SOURCE_COL_MARK;
            if (end - pos <= SOURCE_COL_MARK) continue;
            while (pos < end) {
                uint32_t cp;
                size_t adv = 1;
                if (pos >= next) {
                    vec_push(a, f->col_marks, pos);
                    vec_push(a, f->col_marks, col);
                    next = pos + SOURCE_COL_MARK;
                }
                if ((unsigned char)text[pos] >= 0x80) utf8_decode(text + pos, end - pos, &cp, &adv);
                pos += (uint32_t)adv;
                col++;
            }
        }
    }
    vec_push(a, sm->files, f);
    f->id = (uint32_t)vec_len(sm->files);
    return f;
}

SourceFile *source_load(SourceMap *sm, const char *path, int *err) {
    FILE *fp;
    struct stat st;
    char *buf = NULL;
    size_t len = 0, cap = 0;
    ArenaMark mark;
    SourceFile *f;
    if (stat(path, &st) == 0 && S_ISDIR(st.st_mode)) {
        *err = EISDIR;
        return NULL;
    }
    fp = fopen(path, "rb");
    if (!fp) {
        *err = errno ? errno : ENOENT;
        return NULL;
    }
    /* Read into scratch space at the end of the arena; source_add copies it.
     * (Works for pipes too: no reliance on the file size.) */
    mark = arena_mark(sm->arena);
    for (;;) {
        size_t n;
        if (len == cap) {
            size_t ncap = cap ? cap * 2 : 65536;
            if (ncap > (size_t)UINT32_MAX) ncap = (size_t)UINT32_MAX;
            if (ncap <= cap) {
                fclose(fp);
                *err = EFBIG;
                arena_reset_to(sm->arena, mark);
                return NULL;
            }
            buf = (char *)arena_realloc(sm->arena, buf, cap, ncap);
            cap = ncap;
        }
        n = fread(buf + len, 1, cap - len, fp);
        len += n;
        if (n == 0) break;
    }
    if (ferror(fp)) {
        *err = errno ? errno : EIO;
        fclose(fp);
        return NULL;
    }
    fclose(fp);
    if (len >= (size_t)UINT32_MAX - 1) {
        *err = EFBIG;
        return NULL;
    }
    f = source_add(sm, path, buf, len);
    *err = 0;
    return f;
}

bool source_lf_had_cr(const SourceFile *f, uint32_t lf) {
    size_t lo = 0, hi = vec_len(f->crlf_lf);
    while (lo < hi) { /* binary search in the ascending offsets */
        size_t mid = lo + (hi - lo) / 2;
        if (f->crlf_lf[mid] == lf) return true;
        if (f->crlf_lf[mid] < lf) lo = mid + 1;
        else hi = mid;
    }
    return false;
}

const SourceFile *source_get(const SourceMap *sm, uint32_t id) {
    if (id == 0 || id > vec_len(sm->files)) return NULL;
    return sm->files[id - 1];
}

size_t source_count(const SourceMap *sm) { return vec_len(sm->files); }

uint32_t source_line_of(const SourceFile *f, uint32_t offset) {
    /* binary search: last line_start <= offset */
    uint32_t lo = 0, hi = f->line_count; /* invariant: answer in [lo, hi) */
    if (offset > f->len) offset = f->len;
    while (hi - lo > 1) {
        uint32_t mid = lo + (hi - lo) / 2;
        if (f->line_starts[mid] <= offset) lo = mid;
        else hi = mid;
    }
    return lo + 1;
}

LineCol source_line_col(const SourceFile *f, uint32_t offset) {
    LineCol lc;
    uint32_t start;
    if (offset > f->len) offset = f->len;
    lc.line = source_line_of(f, offset);
    start = f->line_starts[lc.line - 1];
    if (f->col_marks && offset - start > SOURCE_COL_MARK) {
        /* the last checkpoint at or before offset, if it is on this line */
        size_t lo = 0, hi = vec_len(f->col_marks) / 2;
        while (lo < hi) {
            size_t mid = lo + (hi - lo) / 2;
            if (f->col_marks[2 * mid] <= offset) lo = mid + 1;
            else hi = mid;
        }
        if (lo > 0 && f->col_marks[2 * (lo - 1)] >= start) {
            uint32_t mark = f->col_marks[2 * (lo - 1)];
            lc.col = f->col_marks[2 * (lo - 1) + 1] + utf8_column(f->text + mark, offset - mark);
            return lc;
        }
    }
    lc.col = utf8_column(f->text + start, offset - start);
    return lc;
}

const char *source_line_text(const SourceFile *f, uint32_t line, size_t *len_out) {
    uint32_t start, end;
    if (line == 0 || line > f->line_count) {
        *len_out = 0;
        return NULL;
    }
    start = f->line_starts[line - 1];
    end = line < f->line_count ? f->line_starts[line] - 1 : f->len; /* exclude '\n' */
    *len_out = end - start;
    return f->text + start;
}

static bool snippet_ident_char(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_';
}

/* End of the run of whitespace and `//` comments starting at i; *nl is set
 * when the run contains a line break or a comment. */
static size_t snippet_gap(const char *t, size_t i, size_t len, bool *nl) {
    for (;;) {
        if (i < len && (t[i] == ' ' || t[i] == '\t' || t[i] == '\r' || t[i] == '\v' || t[i] == '\f' || t[i] == '\n')) {
            if (t[i] == '\n') *nl = true;
            i++;
        } else if (i + 1 < len && t[i] == '/' && t[i + 1] == '/') {
            *nl = true;
            while (i < len && t[i] != '\n') i++;
        } else {
            return i;
        }
    }
}

const char *span_one_line(Arena *a, const SourceFile *f, Span s) {
    const char *t = f->text + s.lo;
    size_t len = s.hi > s.lo ? s.hi - s.lo : 0, i = 0, o = 0;
    char *out;
    if (!memchr(t, '\n', len)) return arena_strndup(a, t, len);
    out = arena_alloc(a, len + 1);
    while (i < len) {
        char c = t[i];
        if (c == '"' || (c == '\'' && (i == 0 || !snippet_ident_char(t[i - 1])))) {
            /* a literal: copy through its closing quote (escapes included) */
            out[o++] = t[i++];
            while (i < len && t[i] != c) {
                if (t[i] == '\\' && i + 1 < len) out[o++] = t[i++];
                out[o++] = t[i++];
            }
            if (i < len) out[o++] = t[i++];
            continue;
        }
        if (c == ' ' || c == '\t' || c == '\r' || c == '\v' || c == '\f' || c == '\n' ||
            (c == '/' && i + 1 < len && t[i + 1] == '/')) {
            bool nl = false;
            size_t j = snippet_gap(t, i, len, &nl);
            if (!nl) {
                while (i < j) out[o++] = t[i++];
            } else {
                if (o > 0 && j < len) out[o++] = ' ';
                i = j;
            }
            continue;
        }
        out[o++] = t[i++];
    }
    out[o] = '\0';
    return out;
}
