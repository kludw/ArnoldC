/* render.c - human diagnostic renderer (§7).
 *
 *   file:line:col: error[E0302]: message
 *      14 |     source line (tabs expanded to 4 columns)
 *         |     -----     ^^^^ primary label
 *         |     |
 *         |     secondary label
 *      = note: text[: file:line:col]
 *      = help: text
 *      = fix-it: replace `x` with `y`
 *
 * The banner is printed by diag_flush, not here. Colour only when asked.
 *
 * A source line wider than LINE_MAX_CELLS display cells is shown as a
 * window of LINE_WINDOW cells around the first primary mark (or the first
 * mark), with `...` where it was cut; a mark outside the window points at
 * that `...` (M8 exit audit: E0111 on a 10000-column expression echoed the
 * whole line and a caret line as long).
 */
#include <string.h>

#include "diag/diag.h"
#include "util/utf8.h"
#include "util/vec.h"

#define TAB_WIDTH 4
#define LINE_MAX_CELLS 200 /* wider lines are cut to a window: */
#define LINE_WINDOW 160    /* its width in cells, */
#define LINE_BEFORE 40     /* of which before the anchor mark */

#define COL_RESET "\x1b[0m"
#define COL_BOLD "\x1b[1m"
#define COL_ERROR "\x1b[1;31m"
#define COL_WARNING "\x1b[1;33m"
#define COL_NOTE "\x1b[1;36m"
#define COL_GUTTER "\x1b[1;34m"

/* Append message text for a terminal: valid UTF-8 and printable ASCII are
 * copied; control bytes (ESC...), C1 controls and invalid UTF-8 are shown as
 * \xHH, so a message quoting raw source bytes cannot drive the terminal. */
static void put_text(StrBuf *sb, const char *s) {
    size_t n = strlen(s), i = 0;
    while (i < n) {
        unsigned char ch = (unsigned char)s[i];
        uint32_t cp;
        size_t adv;
        if ((ch >= 0x20 && ch < 0x7f) || ch == '\t') {
            strbuf_push(sb, (char)ch);
            i++;
        } else if (ch >= 0x80 && utf8_decode(s + i, n - i, &cp, &adv) && cp >= 0xA0) {
            strbuf_append(sb, s + i, adv);
            i += adv;
        } else {
            strbuf_printf(sb, "\\x%02X", ch);
            i++;
        }
    }
}

typedef struct Mark {
    size_t cell_lo, cell_hi; /* [lo, hi) display cells, hi > lo */
    bool primary;
    const char *msg;
} Mark;

typedef struct Group {
    uint32_t file;
    uint32_t line;
    Mark *marks; /* vec */
    bool has_primary;
} Group;

static void put_col(StrBuf *sb, bool color, const char *code) {
    if (color) strbuf_puts(sb, code);
}

void diag_format_location(const DiagEngine *e, Span span, StrBuf *sb) {
    const SourceFile *f = source_get(e->sources, span.file);
    LineCol lc;
    if (!f) {
        strbuf_puts(sb, "<unknown>");
        return;
    }
    lc = source_line_col(f, span.lo);
    strbuf_printf(sb, "%s:%u:%u", f->path, (unsigned)lc.line, (unsigned)lc.col);
}

/* Display cells of text[0..n): code point = 1, tab = TAB_WIDTH, invalid byte = 1. */
static size_t cells_of(const char *s, size_t n) {
    size_t i = 0, cells = 0;
    while (i < n) {
        uint32_t cp;
        size_t adv = 1;
        if (s[i] == '\t') cells += TAB_WIDTH;
        else {
            if ((unsigned char)s[i] >= 0x80) utf8_decode(s + i, n - i, &cp, &adv);
            cells++;
        }
        i += adv;
    }
    return cells;
}

/* Echo a source line: tabs -> spaces, invalid UTF-8 bytes -> U+FFFD. */
static void echo_line(StrBuf *sb, const char *s, size_t n) {
    size_t i = 0;
    while (i < n) {
        uint32_t cp;
        size_t adv = 1;
        unsigned char ch = (unsigned char)s[i];
        if (ch == '\t') strbuf_repeat(sb, ' ', TAB_WIDTH);
        else if (ch < 0x80) strbuf_push(sb, ch < 0x20 || ch == 0x7f ? ' ' : (char)ch);
        else if (utf8_decode(s + i, n - i, &cp, &adv)) strbuf_append(sb, s + i, adv);
        else strbuf_puts(sb, "\xEF\xBF\xBD");
        i += adv;
    }
}

/* The byte offset in s[0..n) where display cell `cell` starts, rounded
 * down to a character start (*at: that character's first cell). */
static size_t byte_at_cell(const char *s, size_t n, size_t cell, size_t *at) {
    size_t i = 0, cells = 0;
    while (i < n) {
        uint32_t cp;
        size_t adv = 1, w = 1;
        if (s[i] == '\t') w = TAB_WIDTH;
        else if ((unsigned char)s[i] >= 0x80) utf8_decode(s + i, n - i, &cp, &adv);
        if (cells + w > cell) break;
        cells += w;
        i += adv;
    }
    *at = cells;
    return i;
}

static unsigned digits(uint32_t v) {
    unsigned d = 1;
    while (v >= 10) {
        v /= 10;
        d++;
    }
    return d;
}

static void add_mark(const DiagEngine *e, Group **groups, Span span, bool primary, const char *msg) {
    const SourceFile *f = source_get(e->sources, span.file);
    uint32_t line, start, end_of_line, lo, hi;
    size_t llen, i;
    const char *ltext;
    Mark m;
    Group *g = NULL;
    if (!f) return;
    lo = span.lo > f->len ? f->len : span.lo;
    hi = span.hi > f->len ? f->len : span.hi;
    if (hi < lo) hi = lo;
    line = source_line_of(f, lo);
    ltext = source_line_text(f, line, &llen);
    start = f->line_starts[line - 1];
    end_of_line = start + (uint32_t)llen;
    if (hi > end_of_line) hi = end_of_line; /* multi-line spans: first line only */
    m.cell_lo = cells_of(ltext, lo - start);
    m.cell_hi = cells_of(ltext, hi - start);
    if (m.cell_hi <= m.cell_lo) m.cell_hi = m.cell_lo + 1;
    m.primary = primary;
    m.msg = msg;
    for (i = 0; i < vec_len(*groups); i++)
        if ((*groups)[i].file == span.file && (*groups)[i].line == line) g = &(*groups)[i];
    if (!g) {
        Group ng;
        memset(&ng, 0, sizeof ng);
        ng.file = span.file;
        ng.line = line;
        vec_push(e->arena, *groups, ng);
        g = &vec_last(*groups);
    }
    if (primary) g->has_primary = true;
    vec_push(e->arena, g->marks, m);
}

static void gutter(StrBuf *sb, bool color, unsigned width, uint32_t line_no) {
    put_col(sb, color, COL_GUTTER);
    if (line_no) strbuf_printf(sb, "%*u |", (int)width, (unsigned)line_no);
    else {
        strbuf_repeat(sb, ' ', width);
        strbuf_puts(sb, " |");
    }
    put_col(sb, color, COL_RESET);
}

static void render_group(const DiagEngine *e, const Diagnostic *d, const Group *g, unsigned width,
                         bool color, StrBuf *sb) {
    const SourceFile *f = source_get(e->sources, g->file);
    size_t llen, i, j, ncells = 0, inline_idx = (size_t)-1;
    const char *ltext = source_line_text(f, g->line, &llen);
    const char *mark_col = d->severity == SEV_ERROR ? COL_ERROR : COL_WARNING;
    char *cells;
    Mark **pending = NULL; /* secondary marks with text that need connector lines */
    size_t nm = vec_len(g->marks), total = cells_of(ltext, llen);
    Mark *mk = (Mark *)arena_alloc(e->arena, (nm ? nm : 1) * sizeof *mk);
    size_t b_lo = 0, b_hi = llen;
    bool cut_l = false, cut_r = false;
    memcpy(mk, g->marks, nm * sizeof *mk);
    if (total > LINE_MAX_CELLS) {
        /* a window around the anchor; marks shifted into it, or onto the
         * `...` on their side */
        size_t anchor = nm ? mk[0].cell_lo : 0, w_lo, w_hi, c_lo, c_hi, shift, disp_hi;
        for (i = 0; i < nm; i++)
            if (mk[i].primary) {
                anchor = mk[i].cell_lo;
                break;
            }
        w_lo = anchor > LINE_BEFORE ? anchor - LINE_BEFORE : 0;
        w_hi = w_lo + LINE_WINDOW;
        if (w_hi > total) {
            w_hi = total;
            w_lo = total > LINE_WINDOW ? total - LINE_WINDOW : 0;
        }
        b_lo = byte_at_cell(ltext, llen, w_lo, &c_lo);
        b_hi = byte_at_cell(ltext, llen, w_hi, &c_hi);
        if (w_hi >= total) {
            b_hi = llen;
            c_hi = total;
        }
        cut_l = b_lo > 0;
        cut_r = b_hi < llen;
        shift = cut_l ? 3 : 0; /* display cell of window cell c_lo */
        disp_hi = shift + (c_hi - c_lo);
        for (i = 0; i < nm; i++) {
            size_t lo = mk[i].cell_lo, hi = mk[i].cell_hi;
            if (hi <= c_lo) {
                lo = 0;
                hi = 3;
            } else if (lo >= c_hi) {
                lo = disp_hi;
                hi = disp_hi + 3;
            } else {
                lo = shift + ((lo > c_lo ? lo : c_lo) - c_lo);
                hi = shift + ((hi < c_hi ? hi : c_hi) - c_lo);
                if (hi <= lo) hi = lo + 1;
            }
            mk[i].cell_lo = lo;
            mk[i].cell_hi = hi;
        }
    }

    if (g->file != d->span.file && !g->has_primary) {
        strbuf_repeat(sb, ' ', width);
        put_col(sb, color, COL_GUTTER);
        strbuf_puts(sb, " ::: ");
        put_col(sb, color, COL_RESET);
        strbuf_printf(sb, "%s:%u\n", f->path, (unsigned)g->line);
    }
    gutter(sb, color, width, g->line);
    if (llen) strbuf_push(sb, ' ');
    if (cut_l) strbuf_puts(sb, "...");
    echo_line(sb, ltext + b_lo, b_hi - b_lo);
    if (cut_r) strbuf_puts(sb, "...");
    strbuf_push(sb, '\n');

    for (i = 0; i < nm; i++)
        if (mk[i].cell_hi > ncells) ncells = mk[i].cell_hi;
    cells = (char *)arena_alloc(e->arena, ncells + 1);
    memset(cells, ' ', ncells);
    for (i = 0; i < nm; i++) {
        const Mark *m = &mk[i];
        for (j = m->cell_lo; j < m->cell_hi; j++)
            if (m->primary || cells[j] != '^') cells[j] = m->primary ? '^' : '-';
    }
    /* The text of the rightmost-ending labelled mark goes inline (the primary
     * wins a tie); every other label hangs from a connector line under its own
     * mark, so a label never appears to belong to a mark further right. */
    for (i = 0; i < nm; i++) {
        const Mark *m = &mk[i];
        const Mark *cur;
        if (!m->msg) continue;
        if (inline_idx == (size_t)-1) {
            inline_idx = i;
            continue;
        }
        cur = &mk[inline_idx];
        if (m->cell_hi > cur->cell_hi || (m->cell_hi == cur->cell_hi && m->primary && !cur->primary))
            inline_idx = i;
    }
    gutter(sb, color, width, 0);
    strbuf_push(sb, ' ');
    for (j = 0; j < ncells; j++) {
        bool on = cells[j] != ' ';
        if (on && color) strbuf_puts(sb, cells[j] == '^' ? mark_col : COL_GUTTER);
        strbuf_push(sb, cells[j]);
        if (on && color) strbuf_puts(sb, COL_RESET);
    }
    if (inline_idx != (size_t)-1) {
        strbuf_push(sb, ' ');
        put_col(sb, color, mk[inline_idx].primary ? mark_col : COL_GUTTER);
        put_text(sb, mk[inline_idx].msg);
        put_col(sb, color, COL_RESET);
    }
    strbuf_push(sb, '\n');

    /* connector lines for the remaining labelled marks, sorted by column */
    for (i = 0; i < nm; i++)
        if (mk[i].msg && i != inline_idx) vec_push(e->arena, pending, &mk[i]);
    for (i = 1; i < vec_len(pending); i++) { /* insertion sort by cell_lo */
        Mark *m = pending[i];
        j = i;
        while (j > 0 && pending[j - 1]->cell_lo > m->cell_lo) {
            pending[j] = pending[j - 1];
            j--;
        }
        pending[j] = m;
    }
    for (i = vec_len(pending); i-- > 0;) {
        size_t col = 0, k;
        /* line A: '|' under every pending mark 0..i */
        gutter(sb, color, width, 0);
        strbuf_push(sb, ' ');
        for (k = 0; k <= i; k++) {
            /* marks may share a cell (the long-line window moves every
             * mark outside it onto its `...`): one '|' per cell (fuzz
             * finding: cell_lo - col was negative) */
            if (pending[k]->cell_lo < col) continue;
            strbuf_repeat(sb, ' ', pending[k]->cell_lo - col);
            put_col(sb, color, COL_GUTTER);
            strbuf_push(sb, '|');
            put_col(sb, color, COL_RESET);
            col = pending[k]->cell_lo + 1;
        }
        strbuf_push(sb, '\n');
        /* line B: '|' under 0..i-1, text of mark i */
        gutter(sb, color, width, 0);
        strbuf_push(sb, ' ');
        col = 0;
        for (k = 0; k < i; k++) {
            if (pending[k]->cell_lo < col) continue;
            strbuf_repeat(sb, ' ', pending[k]->cell_lo - col);
            put_col(sb, color, COL_GUTTER);
            strbuf_push(sb, '|');
            put_col(sb, color, COL_RESET);
            col = pending[k]->cell_lo + 1;
        }
        if (pending[i]->cell_lo > col) strbuf_repeat(sb, ' ', pending[i]->cell_lo - col);
        put_col(sb, color, COL_GUTTER);
        put_text(sb, pending[i]->msg);
        put_col(sb, color, COL_RESET);
        strbuf_push(sb, '\n');
    }
}

static void span_snippet(const DiagEngine *e, Span s, StrBuf *sb) {
    const SourceFile *f = source_get(e->sources, s.file);
    uint32_t lo, hi;
    if (!f) return;
    lo = s.lo > f->len ? f->len : s.lo;
    hi = s.hi > f->len ? f->len : s.hi;
    if (hi < lo) hi = lo;
    strbuf_append_escaped(sb, f->text + lo, hi - lo, ESC_SHOW);
}

void diag_render_human(const DiagEngine *e, const Diagnostic *d, StrBuf *sb, bool color) {
    const DiagInfo *info = diag_info(d->code);
    const char *sev_word = d->severity == SEV_ERROR ? "error" : d->severity == SEV_WARNING ? "warning" : "note";
    const char *sev_col = d->severity == SEV_ERROR ? COL_ERROR : d->severity == SEV_WARNING ? COL_WARNING : COL_NOTE;
    Group *groups = NULL;
    unsigned width = 0;
    size_t i;

    /* header */
    put_col(sb, color, COL_BOLD);
    if (source_get(e->sources, d->span.file)) diag_format_location(e, d->span, sb);
    else strbuf_puts(sb, "arnoldc");
    strbuf_puts(sb, ": ");
    put_col(sb, color, COL_RESET);
    put_col(sb, color, sev_col);
    strbuf_printf(sb, "%s[%s]", sev_word, info ? info->id : "?");
    put_col(sb, color, COL_RESET);
    put_col(sb, color, COL_BOLD);
    strbuf_puts(sb, ": ");
    put_text(sb, d->msg);
    put_col(sb, color, COL_RESET);
    strbuf_push(sb, '\n');

    /* snippets: primary line first, then labels in report order */
    add_mark(e, &groups, d->span, true, d->primary_label);
    for (i = 0; i < vec_len(d->labels); i++) add_mark(e, &groups, d->labels[i].span, false, d->labels[i].msg);
    for (i = 0; i < vec_len(groups); i++) {
        unsigned w = digits(groups[i].line) + 3;
        if (w > width) width = w;
    }
    for (i = 0; i < vec_len(groups); i++) render_group(e, d, &groups[i], width, color, sb);

    /* notes, help, fix-its */
    for (i = 0; i < vec_len(d->notes); i++) {
        const DiagNote *n = &d->notes[i];
        strbuf_puts(sb, "   ");
        put_col(sb, color, COL_BOLD);
        strbuf_puts(sb, n->kind == NOTE_HELP ? "= help: " : "= note: ");
        put_col(sb, color, COL_RESET);
        put_text(sb, n->msg);
        if (source_get(e->sources, n->span.file)) {
            strbuf_puts(sb, ": ");
            diag_format_location(e, n->span, sb);
        }
        strbuf_push(sb, '\n');
    }
    for (i = 0; i < vec_len(d->fixits); i++) {
        const DiagFixit *fx = &d->fixits[i];
        strbuf_puts(sb, "   ");
        put_col(sb, color, COL_BOLD);
        strbuf_puts(sb, "= fix-it: ");
        put_col(sb, color, COL_RESET);
        if (fx->replacement[0] == '\0') {
            strbuf_puts(sb, "remove `");
            span_snippet(e, fx->span, sb);
            strbuf_puts(sb, "`");
        } else if (fx->span.lo == fx->span.hi) {
            strbuf_puts(sb, "insert `");
            strbuf_append_escaped(sb, fx->replacement, strlen(fx->replacement), ESC_SHOW);
            strbuf_puts(sb, "` at ");
            diag_format_location(e, fx->span, sb);
        } else {
            strbuf_puts(sb, "replace `");
            span_snippet(e, fx->span, sb);
            strbuf_puts(sb, "` with `");
            strbuf_append_escaped(sb, fx->replacement, strlen(fx->replacement), ESC_SHOW);
            strbuf_puts(sb, "`");
        }
        strbuf_push(sb, '\n');
    }
}
