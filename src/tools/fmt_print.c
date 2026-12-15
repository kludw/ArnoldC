/* fmt_print.c - the canonical printer of `arnoldc fmt` (fmt_internal.h;
 * decision (b) of the M8 brief, docs/MIGRATION.md "M8"). Owner: P1.
 *
 * THE LAYOUT. The file is printed from its RAW token stream
 * (lex_tokens_quiet: exactly what --emit=tokens shows), in source order:
 *
 *   tokens     one physical line of output per physical line of input
 *              (fmt never joins or splits lines); a keyword phrase in its
 *              canonical spelling (keywords.def: `HASTA LA VISTA BABY`
 *              gets its comma, W0002; runs of blanks inside a phrase become
 *              one), except a phrase the parser re-split into words
 *              (FR_RESPLIT: legacy atom lists, member words), which keeps
 *              its words as written; identifiers, literals (radix, digit
 *              separators, escapes), the soft keywords, symbol-versus-
 *              phrase and alias-versus-canonical type spellings verbatim
 *   blanks     exactly one between two tokens, except none before `,` `)`
 *              `]` `}` `:` `.`, none after `(` `[` `{` `.`, around a slice
 *              `:`, after a prefix SYMBOL operator (`-x` `!x` `~x` `*p` `&x`,
 *              for-in `&x`), after a type `*` and a type `]` (`*[4]u8`,
 *              `[]u8`), between a callee and its `(` (calls, headers, `fn(`,
 *              intrinsics, casts, PUMPING IRON, REMEMBER IT FOR YOU
 *              WHOLESALE), an operand and its index `[`, a type and its
 *              composite-literal `{`; a legacy negative atom (`f a -1`)
 *              keeps its blank before and none after; a `-` folded into a
 *              literal keeps the blank (or none) it had after it (`-5` is a
 *              1.x literal, `- 5` an ArnoldC 2 one: int_lit.legacy); a `(`
 *              `[` `{` the parser gave no role keeps the blank (or none) it
 *              had after an operand. Two tokens that would lex as one when
 *              glued (`& &x`, `a- 1`, `5 .x`, two words) always keep one.
 *   lines      the indentation is 4 spaces per block depth from the
 *              parser's line table (fmt_trace.h (3)); a continuation line
 *              inside brackets (TF_NL_BEFORE) is one level deeper than its
 *              logical line, or at its level when it starts with a closing
 *              bracket; runs of blank lines become one, none at the start
 *              or end of the file; LF line endings, one final newline (an
 *              empty file stays empty); trailing blanks go; a BOM and CRs
 *              are gone (source.h normalised them), except the CR of a CRLF
 *              INSIDE a multi-line string literal, which is part of the
 *              string's value and is written back
 *   comments   every `//` comment and every `SHUT UP` text exactly as
 *              written (trailing blanks removed): a comment on a line with
 *              tokens stays at the end of that line after one blank, an
 *              own-line comment is indented like the line that follows it
 *              (the end of the file: column 0); blank lines around
 *              comments are kept (collapsed to one)
 *
 * TRUST ME conditions: the AST keeps their source text (the message of a
 * failing assertion quotes it), so between two of their tokens the blank
 * (or its absence) is kept as written, and --arnold leaves their symbols
 * alone: fmt never changes what a program prints, so -Wsymbols (W0413) may
 * still report a symbol inside a TRUST ME condition after --arnold (the
 * one exception to "no W0413 left"; fmt.c compares the full trees, the
 * quoted text included).
 *
 * --arnold: a C symbol operator for which the parser recorded a phrase
 * (exactly the tokens -Wsymbols flags, in their parsed role) is written as
 * that phrase, with the blanks of a phrase. A replacement that the lexer
 * would read differently together with the words around it (`KNOCK && b`
 * would become `KNOCK KNOCK KNOCK b`) is not made: that symbol stays
 * (arnold_safe asks the lexer). fmt.c's safety net re-parses the result in
 * any case.
 */
#include <stdlib.h>
#include <string.h>

#include "front/lexer.h"
#include "tools/fmt_internal.h"
#include "util/vec.h"

typedef struct RoleEnt {
    FmtTok t;
    size_t idx; /* recording order: the later entry wins */
} RoleEnt;

typedef struct Pr {
    Compiler *c;
    const SourceFile *src;
    const char *text;
    uint32_t len;
    Token *t; /* raw tokens without NEWLINE / EOF */
    size_t n;
    FmtTok *roles; /* sorted by lo, merged */
    size_t nroles;
    FmtLine *lines; /* sorted by lo, the last entry per lo */
    size_t nlines;
    bool arnold;
    size_t maxw;       /* --arnold: max_phrase_words() */
    const FmtSpan *verbatim; /* the trace's ranges kept as written */
    size_t nverbatim;
    StrBuf *out;
    size_t base;       /* out->len when printing started */
    unsigned depth;    /* block depth of the current logical line */
    const char **ptext; /* printed text of every token (NULL: its source span) */
    bool *verbatim_pair; /* [i]: tokens i-1 and i are both in one FmtSpan */
    bool *in_verbatim;   /* [i]: token i lies inside a FmtSpan */
    size_t *plen;
} Pr;

static int cmp_role(const void *a, const void *b) {
    const RoleEnt *x = a, *y = b;
    if (x->t.lo != y->t.lo) return x->t.lo < y->t.lo ? -1 : 1;
    return x->idx < y->idx ? -1 : x->idx > y->idx ? 1 : 0;
}

typedef struct LineEnt {
    FmtLine l;
    size_t idx;
} LineEnt;

static int cmp_line(const void *a, const void *b) {
    const LineEnt *x = a, *y = b;
    if (x->l.lo != y->l.lo) return x->l.lo < y->l.lo ? -1 : 1;
    return x->idx < y->idx ? -1 : x->idx > y->idx ? 1 : 0;
}

static void prepare_tables(Pr *P, const FmtTrace *tr) {
    Arena *a = &P->c->arena;
    size_t n = vec_len(tr->toks), i, m = 0;
    RoleEnt *re = n ? arena_alloc(a, n * sizeof *re) : NULL;
    LineEnt *le;
    for (i = 0; i < n; i++) {
        re[i].t = tr->toks[i];
        re[i].idx = i;
    }
    if (n) qsort(re, n, sizeof *re, cmp_role);
    P->roles = n ? arena_alloc(a, n * sizeof *P->roles) : NULL;
    for (i = 0; i < n; i++) {
        if (m > 0 && P->roles[m - 1].lo == re[i].t.lo) {
            if (re[i].t.role != FR_NONE) P->roles[m - 1].role = re[i].t.role;
            if (re[i].t.phrase != TK_NONE) P->roles[m - 1].phrase = re[i].t.phrase;
        } else {
            P->roles[m++] = re[i].t;
        }
    }
    P->nroles = m;
    n = vec_len(tr->lines);
    le = n ? arena_alloc(a, n * sizeof *le) : NULL;
    for (i = 0; i < n; i++) {
        le[i].l = tr->lines[i];
        le[i].idx = i;
    }
    if (n) qsort(le, n, sizeof *le, cmp_line);
    P->lines = n ? arena_alloc(a, n * sizeof *P->lines) : NULL;
    m = 0;
    for (i = 0; i < n; i++) {
        if (m > 0 && P->lines[m - 1].lo == le[i].l.lo) P->lines[m - 1] = le[i].l;
        else P->lines[m++] = le[i].l;
    }
    P->nlines = m;
}

static const FmtTok *role_at(const Pr *P, uint32_t lo) {
    size_t a = 0, b = P->nroles;
    while (a < b) {
        size_t mid = a + (b - a) / 2;
        if (P->roles[mid].lo < lo) a = mid + 1;
        else b = mid;
    }
    return a < P->nroles && P->roles[a].lo == lo ? &P->roles[a] : NULL;
}

static const FmtLine *line_at(const Pr *P, uint32_t lo) {
    size_t a = 0, b = P->nlines;
    while (a < b) {
        size_t mid = a + (b - a) / 2;
        if (P->lines[mid].lo < lo) a = mid + 1;
        else b = mid;
    }
    return a < P->nlines && P->lines[a].lo == lo ? &P->lines[a] : NULL;
}

static FmtRole role_of(const Pr *P, size_t i) {
    const FmtTok *r = role_at(P, P->t[i].span.lo);
    return r ? (FmtRole)r->role : FR_NONE;
}

/* ---- token text ------------------------------------------------------------------ */

static bool is_hspace_ch(char ch) { return ch == ' ' || ch == '\t' || ch == '\r' || ch == '\f' || ch == '\v'; }
static bool is_word_ch(char ch) {
    return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') || ch == '_' ||
           ch == '\'' || ch == '@' || ch == '"';
}

/* The span text with every run of blanks made one blank. */
static const char *collapse_blanks(Pr *P, Span s, size_t *len) {
    StrBuf b;
    uint32_t k;
    bool blank = false;
    strbuf_init(&b, &P->c->arena);
    for (k = s.lo; k < s.hi; k++) {
        char ch = P->text[k];
        if (is_hspace_ch(ch)) {
            blank = true;
            continue;
        }
        if (blank) strbuf_push(&b, ' ');
        blank = false;
        strbuf_push(&b, ch);
    }
    *len = b.len;
    return strbuf_dup(&b, &P->c->arena);
}

/* End of the line containing offset `k` (the '\n' or the end of the text). */
static uint32_t line_end(const Pr *P, uint32_t k) {
    while (k < P->len && P->text[k] != '\n') k++;
    return k;
}

static bool printed_as_phrase(const Pr *P, size_t i);

/* The word text of token i as a lexer would continue a phrase with it
 * (an identifier, a soft keyword or a phrase), or NULL. */
static const char *word_of(Pr *P, size_t i) {
    const Token *t = &P->t[i];
    if (t->kind == TK_IDENT || keyword_is_soft(t->kind)) {
        size_t len;
        const char *s = span_text(P->src, t->span, &len);
        return arena_printf(&P->c->arena, "%.*s", (int)len, s);
    }
    if (tk_is_keyword(t->kind) && P->ptext[i]) return P->ptext[i];
    if (printed_as_phrase(P, i)) return P->ptext[i]; /* a symbol --arnold already replaced */
    return NULL;
}

static bool same_line(const Pr *P, size_t a, size_t b) {
    uint32_t k;
    for (k = P->t[a].span.hi; k < P->t[b].span.lo; k++)
        if (P->text[k] == '\n') return false;
    return true;
}

/* The largest number of words in a phrase (keywords.def). */
static size_t max_phrase_words(void) {
    size_t best = 1;
    int k;
    for (k = TK_KW_FIRST_ + 1; k < TK_KW_LAST_; k++) {
        const KeywordInfo *ki = keyword_info((TokenKind)k);
        const char *q;
        size_t n = 1;
        if (!ki || !ki->phrase) continue;
        for (q = ki->phrase; *q; q++)
            if (*q == ' ') n++;
        if (n > best) best = n;
    }
    return best;
}

/* --arnold: may symbol i become `phrase` without the lexer reading it
 * differently with its neighbours? The question is answered by the lexer
 * itself: the words printed before and after it on its line (at most the
 * longest phrase's word count on each side; a non-word token ends a
 * window) are lexed together with the phrase, as the printer writes them
 * (one blank between), and every word and the phrase must come back as
 * exactly one token each. `KNOCK && b` would become `KNOCK KNOCK KNOCK b`
 * (the lexer reads `KNOCK KNOCK` first): kept; `I > b` becomes `I LET OFF
 * SOME STEAM BENNET b` (no phrase starts `I LET`... and completes): made.
 * A window that misses context further left can only answer "no" more
 * often, never "yes" wrongly: a phrase longer than the window cannot reach
 * the symbol. */
static bool arnold_safe(Pr *P, size_t i, const char *phrase, TokenKind kind) {
    size_t maxw = P->maxw, nl = 0, nr = 0, k, j, nt, expect;
    size_t *lo, *hi;
    const char **words;
    StrBuf b;
    SourceFile tmp;
    Token *toks;
    words = arena_alloc(&P->c->arena, (2 * maxw + 1) * sizeof *words);
    lo = arena_alloc(&P->c->arena, (2 * maxw + 1) * sizeof *lo);
    hi = arena_alloc(&P->c->arena, (2 * maxw + 1) * sizeof *hi);
    for (j = i; j > 0 && nl < maxw; j--) {
        if (!same_line(P, j - 1, j) || word_of(P, j - 1) == NULL) break;
        nl++;
    }
    for (j = i + 1; j < P->n && nr < maxw; j++) {
        if (!same_line(P, j - 1, j) || word_of(P, j) == NULL) break;
        nr++;
    }
    if (nl == 0 && nr == 0) return true;
    for (k = 0; k < nl; k++) words[k] = word_of(P, i - nl + k);
    words[nl] = phrase;
    for (k = 0; k < nr; k++) words[nl + 1 + k] = word_of(P, i + 1 + k);
    strbuf_init(&b, &P->c->arena);
    for (k = 0; k < nl + 1 + nr; k++) {
        if (k) strbuf_push(&b, ' ');
        lo[k] = b.len;
        strbuf_puts(&b, words[k]);
        hi[k] = b.len;
    }
    memset(&tmp, 0, sizeof tmp);
    tmp.id = P->src->id;
    tmp.path = P->src->path;
    tmp.text = strbuf_cstr(&b);
    tmp.len = (uint32_t)b.len;
    toks = lex_tokens_quiet(P->c, &tmp, &nt);
    expect = 0;
    for (j = 0; j < nt; j++) {
        if (toks[j].kind == TK_NEWLINE || toks[j].kind == TK_EOF) continue;
        if (expect >= nl + 1 + nr || toks[j].span.lo != lo[expect] || toks[j].span.hi != hi[expect]) return false;
        if (expect == nl && toks[j].kind != kind) return false;
        expect++;
    }
    return expect == nl + 1 + nr;
}

/* The printed text of every token (ptext[i] NULL: the source span). */
static void token_texts(Pr *P) {
    size_t i;
    Arena *a = &P->c->arena;
    P->ptext = arena_alloc(a, (P->n ? P->n : 1) * sizeof *P->ptext);
    P->plen = arena_alloc(a, (P->n ? P->n : 1) * sizeof *P->plen);
    for (i = 0; i < P->n; i++) {
        const Token *t = &P->t[i];
        FmtRole r = role_of(P, i);
        P->ptext[i] = NULL;
        P->plen[i] = t->span.hi - t->span.lo;
        if (t->kind == TK_SHUT_UP) {
            /* the phrase, then the comment text the lexer consumed */
            uint32_t s = t->span.hi, e = line_end(P, s);
            while (s < e && is_hspace_ch(P->text[s])) s++;
            while (e > s && is_hspace_ch(P->text[e - 1])) e--;
            if (e > s) {
                /* byte-exact (a NUL in the comment is kept): the length is
                 * plen, not strlen */
                StrBuf b;
                strbuf_init(&b, a);
                strbuf_puts(&b, "SHUT UP ");
                strbuf_append(&b, P->text + s, e - s);
                P->ptext[i] = strbuf_cstr(&b);
                P->plen[i] = b.len;
                continue;
            }
            P->ptext[i] = "SHUT UP";
        } else if (tk_is_keyword(t->kind) && !keyword_is_soft(t->kind)) {
            if (r == FR_RESPLIT) P->ptext[i] = collapse_blanks(P, t->span, &P->plen[i]);
            else P->ptext[i] = keyword_info(t->kind)->phrase;
        }
        if (P->ptext[i]) P->plen[i] = strlen(P->ptext[i]);
    }
    if (!P->arnold) return;
    for (i = 0; i < P->n; i++) {
        const FmtTok *r = role_at(P, P->t[i].span.lo);
        const char *ph;
        if (!r || r->phrase == TK_NONE || tk_is_keyword(P->t[i].kind) || !tk_is_keyword((TokenKind)r->phrase)) continue;
        if (r->role == FR_NEG_LITERAL || r->role == FR_TYPE_STAR) continue;
        if (P->in_verbatim[i]) continue; /* a TRUST ME condition: its message quotes it */
        ph = keyword_info((TokenKind)r->phrase)->phrase;
        if (!arnold_safe(P, i, ph, (TokenKind)r->phrase)) continue;
        P->ptext[i] = ph;
        P->plen[i] = strlen(ph);
    }
}

static const char *ttext(const Pr *P, size_t i, size_t *len) {
    *len = P->plen[i];
    return P->ptext[i] ? P->ptext[i] : P->text + P->t[i].span.lo;
}

/* Printed as a word (a phrase replacing a symbol, any keyword)? */
static bool printed_as_phrase(const Pr *P, size_t i) {
    return P->ptext[i] && !tk_is_keyword(P->t[i].kind);
}

/* ---- blanks between two tokens on one line ------------------------------------ */

static bool is_cast_like(TokenKind k) {
    return k == TK_IM_A_COP_YOU_IDIOT || k == TK_PUMPING_IRON || k == TK_REMEMBER_IT_FOR_YOU_WHOLESALE;
}

static bool glue_right(const Pr *P, size_t a) {
    const Token *A = &P->t[a];
    FmtRole r = role_of(P, a);
    if (printed_as_phrase(P, a)) return false;
    switch (A->kind) {
    case TK_LPAREN:
    case TK_LBRACKET:
    case TK_LBRACE:
    case TK_DOT: return true;
    default: break;
    }
    if (tk_is_keyword(A->kind)) return false;
    if (r == FR_PREFIX || r == FR_ATOM_NEG || r == FR_SLICE_COLON) return true;
    if (r == FR_TYPE_STAR && A->kind == TK_STAR) return true;
    if (r == FR_TYPE_BRACKET && A->kind == TK_RBRACKET) return true;
    return false;
}

static bool glue_left(const Pr *P, size_t a, size_t b) {
    const Token *A = &P->t[a], *B = &P->t[b];
    FmtRole r = role_of(P, b);
    switch (B->kind) {
    case TK_COMMA:
    case TK_RPAREN:
    case TK_RBRACKET:
    case TK_RBRACE:
    case TK_DOT:
    case TK_COLON: return true;
    case TK_LPAREN: return r == FR_CALL_PAREN || A->kind == TK_INTRINSIC || is_cast_like(A->kind);
    case TK_LBRACKET: return r == FR_INDEX_BRACKET;
    case TK_LBRACE: return r == FR_BRACE_ATTACHED;
    default: return false;
    }
}

/* Can token a end an operand (so that a `(` `[` `{` right after it might be
 * a postfix the parser gave no role)? */
static bool ends_operand(const Pr *P, size_t a) {
    switch (P->t[a].kind) {
    case TK_IDENT:
    case TK_INT:
    case TK_FLOAT:
    case TK_STRING:
    case TK_CHAR:
    case TK_RPAREN:
    case TK_RBRACKET:
    case TK_RBRACE: return true;
    default: return keyword_is_soft(P->t[a].kind);
    }
}

/* Does the blank (or its absence) before b come from the source? */
static bool keep_blank(const Pr *P, size_t a, size_t b) {
    const Token *A = &P->t[a], *B = &P->t[b];
    if (A->kind == TK_MINUS && role_of(P, a) == FR_NEG_LITERAL) return true;
    if ((B->kind == TK_LPAREN || B->kind == TK_LBRACKET || B->kind == TK_LBRACE) && role_of(P, b) == FR_NONE &&
        ends_operand(P, a))
        return true;
    return false;
}

static bool lexes_apart(char x, char y, const Pr *P, size_t a) {
    static const char *const pairs[] = {"&&", "||", "<<", ">>", "<=", ">=", "==", "!=", "//", "..", "/*", NULL};
    size_t k;
    if (is_word_ch(x) && is_word_ch(y)) return false;
    if (x == '-' && y >= '0' && y <= '9') {
        FmtRole r = role_of(P, a);
        return r == FR_NEG_LITERAL || r == FR_ATOM_NEG;
    }
    if (x >= '0' && x <= '9' && y == '.' && (P->t[a].kind == TK_INT || P->t[a].kind == TK_FLOAT)) return false;
    if (x == '.' && y >= '0' && y <= '9') return false;
    for (k = 0; pairs[k]; k++)
        if (pairs[k][0] == x && pairs[k][1] == y) return false;
    return true;
}

/* Is token i printed byte for byte as the source has it? */
static bool printed_as_written(const Pr *P, size_t i) {
    const Token *t = &P->t[i];
    return P->ptext[i] == NULL ||
           (P->plen[i] == (size_t)(t->span.hi - t->span.lo) && memcmp(P->ptext[i], P->text + t->span.lo, P->plen[i]) == 0);
}

static unsigned blanks_between(const Pr *P, size_t a, size_t b) {
    size_t la, lb;
    const char *ta = ttext(P, a, &la), *tb = ttext(P, b, &lb);
    if (la == 0 || lb == 0) return 1;
    /* Inside a TRUST ME condition two tokens the source writes back to back
     * stay so when both keep their source text: the bytes are the source's,
     * so they lex apart exactly as they did there (`"a""b"`, whose quoted
     * text is part of the program; fuzz_fmt crash-7a769734). */
    if (P->verbatim_pair[b] && P->t[a].span.hi == P->t[b].span.lo && printed_as_written(P, a) &&
        printed_as_written(P, b))
        return 0;
    if (!lexes_apart(ta[la - 1], tb[0], P, a)) return 1;
    if (P->verbatim_pair[b] && !printed_as_phrase(P, a) && !printed_as_phrase(P, b))
        return P->t[a].span.hi == P->t[b].span.lo ? 0 : 1;
    if (glue_right(P, a) || glue_left(P, a, b)) return 0;
    if (keep_blank(P, a, b)) return P->t[a].span.hi == P->t[b].span.lo ? 0 : 1;
    return 1;
}

/* ---- output ------------------------------------------------------------------------ */

static bool is_closing(TokenKind k) { return k == TK_RPAREN || k == TK_RBRACKET || k == TK_RBRACE; }

/* The depth of the line token i starts. */
static unsigned depth_of(Pr *P, size_t i) {
    const FmtLine *ln = line_at(P, P->t[i].span.lo);
    if (ln) {
        P->depth = ln->depth;
        return ln->depth;
    }
    if (P->t[i].flags & TF_NL_BEFORE) return P->depth + (is_closing(P->t[i].kind) ? 0u : 1u);
    return P->depth;
}

static void indent(Pr *P, unsigned depth) { strbuf_repeat(P->out, ' ', (size_t)depth * 4u); }

static void emit_token(Pr *P, size_t i) {
    const Token *t = &P->t[i];
    size_t len;
    const char *s = ttext(P, i, &len);
    if (t->kind == TK_STRING && P->src->had_crlf) {
        size_t k;
        for (k = 0; k < len; k++) {
            if (s[k] == '\n' && source_lf_had_cr(P->src, t->span.lo + (uint32_t)k)) strbuf_push(P->out, '\r');
            strbuf_push(P->out, s[k]);
        }
        return;
    }
    strbuf_append(P->out, s, len);
}

/* Where the gap after token i starts (a SHUT UP token owns its line). */
static uint32_t token_end(const Pr *P, size_t i) {
    return P->t[i].kind == TK_SHUT_UP ? line_end(P, P->t[i].span.hi) : P->t[i].span.hi;
}

/* The comments and line breaks of [pos, end), then the separator before
 * token i (i == n: the end of the file). */
static void gap(Pr *P, uint32_t pos, uint32_t end, size_t i) {
    unsigned nl = 0;
    unsigned depth = i < P->n ? depth_of(P, i) : 0;
    uint32_t k = pos;
    bool any = P->out->len > P->base;
    while (k < end) {
        char ch = P->text[k];
        if (ch == '\n') {
            nl++;
            k++;
            continue;
        }
        if (ch == '/' && k + 1 < end && P->text[k + 1] == '/') {
            uint32_t e = line_end(P, k), te = e;
            while (te > k && is_hspace_ch(P->text[te - 1])) te--;
            if (nl == 0 && any) {
                strbuf_push(P->out, ' ');
            } else {
                if (any) strbuf_puts(P->out, nl >= 2 ? "\n\n" : "\n");
                indent(P, depth);
            }
            strbuf_append(P->out, P->text + k, te - k);
            any = true;
            nl = 0;
            k = e;
            continue;
        }
        k++;
    }
    if (i >= P->n) return;
    if (!any) {
        indent(P, depth);
    } else if (nl == 0) {
        strbuf_repeat(P->out, ' ', i > 0 ? blanks_between(P, i - 1, i) : 1);
    } else {
        strbuf_puts(P->out, nl >= 2 ? "\n\n" : "\n");
        indent(P, depth);
    }
}

bool fmt_print(Compiler *c, const SourceFile *src, const FmtTrace *trace, bool arnold, StrBuf *out) {
    Pr P;
    size_t nraw, i;
    Token *raw = lex_tokens_quiet(c, src, &nraw);
    uint32_t pos = 0;
    memset(&P, 0, sizeof P);
    P.c = c;
    P.src = src;
    P.text = src->text;
    P.len = src->len;
    P.arnold = arnold;
    P.maxw = arnold ? max_phrase_words() : 1;
    P.out = out;
    P.base = out->len;
    P.t = NULL;
    for (i = 0; i < nraw; i++) {
        if (raw[i].kind == TK_NEWLINE || raw[i].kind == TK_EOF) continue;
        if (raw[i].kind == TK_ERROR) return false;
        vec_push(&c->arena, P.t, raw[i]);
    }
    P.n = vec_len(P.t);
    P.verbatim = trace->verbatim;
    P.nverbatim = vec_len(trace->verbatim);
    prepare_tables(&P, trace);
    P.verbatim_pair = arena_alloc(&c->arena, P.n + 1);
    P.in_verbatim = arena_alloc(&c->arena, P.n + 1);
    {
        /* one sweep: the ranges are recorded in source order and disjoint
         * (a TRUST ME condition contains no other) */
        size_t k = 0;
        for (i = 0; i < P.n; i++) {
            P.verbatim_pair[i] = false;
            while (k < P.nverbatim && P.verbatim[k].hi <= P.t[i].span.lo) k++;
            P.in_verbatim[i] = k < P.nverbatim && P.t[i].span.lo >= P.verbatim[k].lo && P.t[i].span.hi <= P.verbatim[k].hi;
            if (i > 0 && P.in_verbatim[i - 1] && P.in_verbatim[i] && P.t[i - 1].span.lo >= P.verbatim[k].lo)
                P.verbatim_pair[i] = true;
        }
    }
    token_texts(&P);
    for (i = 0; i <= P.n; i++) {
        uint32_t end = i < P.n ? P.t[i].span.lo : P.len;
        if (end < pos) return false; /* overlapping tokens: cannot happen */
        gap(&P, pos, end, i);
        if (i == P.n) break;
        emit_token(&P, i);
        pos = token_end(&P, i);
    }
    if (out->len > P.base && strbuf_cstr(out)[out->len - 1] != '\n') strbuf_push(out, '\n');
    return true;
}
