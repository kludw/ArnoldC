/* parse.c - recursive-descent parser: top level, blocks, statements (M1).
 *
 * The full M1 grammar and the lexical rules the parser applies are in
 * parse.h; the 1.x-only shapes (atoms, chains, calls, atom lists) live in
 * parse_legacy.c. This file holds:
 *   - the token helpers and recovery shared through parse_internal.h;
 *   - the top level (IT'S SHOWTIME, LISTEN TO ME VERY CAREFULLY with its
 *     multi-line legacy header);
 *   - the BlockStack {opener, span, expected closer} that yields the
 *     unclosed-block (E0103) and mismatched-closer (E0104) messages of §7;
 *   - statement dispatch and the simple statements (HEY CHRISTMAS TREE,
 *     TALK TO THE HAND, if/else, while, I'LL BE BACK);
 *   - single-name slots (parse_name) and phrase-typo recovery (E0110).
 *
 * Recovery (§7): one error per broken construct. After an error the parser
 * skips the rest of the line and the continuation lines that cannot start
 * a construct; a closer that belongs to an enclosing block reports E0103
 * for the inner block and lets the outer one close; a phrase typo is
 * reported once and then parsed as the phrase it was close to.
 */
#include "front/parse.h"

#include <string.h>

#include "compiler.h"
#include "diag/suggest.h"
#include "front/parse_internal.h"
#include "util/vec.h"

/* ---- token helpers ------------------------------------------------------------ */

const Token *p_peek(Parser *p) { return lexer_peek(&p->lx, 0); }
const Token *p_peek_at(Parser *p, unsigned k) { return lexer_peek(&p->lx, k); }
TokenKind p_kind(Parser *p) { return lexer_peek(&p->lx, 0)->kind; }
Token p_advance(Parser *p) {
    Token t = lexer_next(&p->lx);
    /* an error token (an unterminated string) that ran across line breaks
     * to the end of the file swallowed whatever closers followed it */
    if (already_reported_tok(&t) && t.span.file == p->src->id && t.span.hi >= p->src->len && t.span.hi > t.span.lo &&
        memchr(p->src->text + t.span.lo, '\n', t.span.hi - t.span.lo) != NULL)
        p->eof_swallowed = true;
    return t;
}
bool p_at_eol(Parser *p) { return p_kind_at_eol(p_kind(p)); }

void p_skip_line(Parser *p) {
    while (!p_at_eol(p)) p_advance(p);
    if (p_kind(p) == TK_NEWLINE) p_advance(p);
}

void p_skip_newlines(Parser *p) {
    while (p_kind(p) == TK_NEWLINE) p_advance(p);
}

Span p_after(Span s) { return span_make(s.file, s.hi, s.hi); }

LineCol p_line_col(Parser *p, Span s) {
    if (s.file != p->src->id) {
        LineCol none;
        none.line = 0;
        none.col = 0;
        return none;
    }
    return source_line_col(p->src, s.lo);
}

/* "End of file" as a location: just past the last character of the last
 * non-blank line, so the snippet shows real text rather than an empty line
 * after the final newline. */
static Span eof_span(Parser *p) {
    size_t end = p->src->len;
    while (end > 0 && (p->src->text[end - 1] == '\n' || p->src->text[end - 1] == ' ' ||
                       p->src->text[end - 1] == '\t' || p->src->text[end - 1] == '\r'))
        end--;
    return span_make(p->src->id, (uint32_t)end, (uint32_t)end);
}

const char *p_phrase(TokenKind k) {
    const KeywordInfo *ki = keyword_info(k);
    return ki ? ki->phrase : token_kind_name(k);
}

static KeywordClass kw_class(TokenKind k) {
    const KeywordInfo *ki = keyword_info(k);
    return ki ? ki->cls : KC_CLAUSE;
}

bool p_is_phrase(TokenKind k) { return tk_is_keyword(k) && !keyword_is_soft(k) && kw_class(k) != KC_ATLIT; }

bool p_is_operator(TokenKind k) {
    return (k >= TK_PLUS && k <= TK_OROR) || (tk_is_keyword(k) && kw_class(k) == KC_BINOP);
}

const char *p_describe(Parser *p, const Token *t) {
    Arena *a = &p->c->arena;
    switch (t->kind) {
    case TK_IDENT:
        return arena_printf(a, "identifier `%s`", t->v.s);
    case TK_INT:
        return arena_printf(a, "integer `%llu`", (unsigned long long)t->v.i);
    case TK_STRING:
        return "a string literal";
    case TK_NEWLINE:
        return "end of line";
    case TK_EOF:
        return "end of file";
    default:
        if (tk_is_keyword(t->kind)) return arena_printf(a, "`%s`", p_phrase(t->kind));
        return token_kind_describe(t->kind);
    }
}

static bool already_reported(TokenKind k) { return k == TK_ERROR || k == TK_CHAR; }

Stmt *p_error_stmt(Parser *p, Span span) { return ast_new_stmt(&p->c->arena, STMT_ERROR, span); }
Expr *p_error_expr(Parser *p, Span span) { return ast_new_expr(&p->c->arena, EXPR_ERROR, span); }

#define M1_NOTE "this milestone (M1) accepts the ArnoldC 1.x language; expressions, types and the new phrases arrive from M2"

void p_unsupported(Parser *p, Span span, const char *what, const char *milestone) {
    Diagnostic *d = diag_report(&p->c->diag, DIAG_E0199, span, "%s are not supported yet in this milestone", what);
    diag_primary_label(&p->c->diag, d, "not supported yet (planned for %s)", milestone);
    diag_note(&p->c->diag, d, span_none(), M1_NOTE);
}

bool p_expect_eol(Parser *p, const char *after) {
    const Token *t = p_peek(p);
    if (p_kind_at_eol(t->kind)) {
        if (t->kind == TK_NEWLINE) p_advance(p);
        return true;
    }
    if (already_reported(t->kind)) {
        /* reported by the lexer */
    } else if (p_is_operator(t->kind) || t->kind == TK_LPAREN || t->kind == TK_LBRACKET || t->kind == TK_DOT) {
        p_unsupported(p, t->span, arena_printf(&p->c->arena, "expressions (%s after %s)", p_describe(p, t), after),
                      "M2");
    } else {
        Diagnostic *d = diag_report(&p->c->diag, DIAG_E0102, t->span, "expected end of line after %s, found %s",
                                    after, p_describe(p, t));
        diag_primary_label(&p->c->diag, d, "unexpected here");
        diag_help(&p->c->diag, d, "ArnoldC allows one statement per line");
    }
    p_skip_line(p);
    return false;
}

/* ---- block structure ------------------------------------------------------------ */

static TokenKind closer_for(TokenKind opener) {
    switch (opener) {
    case TK_ITS_SHOWTIME: return TK_YOU_HAVE_BEEN_TERMINATED;
    case TK_LISTEN_TO_ME_VERY_CAREFULLY: return TK_HASTA_LA_VISTA_BABY;
    case TK_BECAUSE_IM_GOING_TO_SAY_PLEASE: return TK_YOU_HAVE_NO_RESPECT_FOR_LOGIC;
    case TK_STICK_AROUND: return TK_CHILL;
    case TK_GET_TO_THE_CHOPPER: return TK_ENOUGH_TALK;
    default: return TK_NONE;
    }
}

static bool is_toplevel_opener(TokenKind k) { return k == TK_ITS_SHOWTIME || k == TK_LISTEN_TO_ME_VERY_CAREFULLY; }
static bool is_function_closer(TokenKind k) { return k == TK_YOU_HAVE_BEEN_TERMINATED || k == TK_HASTA_LA_VISTA_BABY; }

static bool is_block_closer(TokenKind k) {
    return is_function_closer(k) || k == TK_YOU_HAVE_NO_RESPECT_FOR_LOGIC || k == TK_CHILL;
}

bool p_starts_construct(TokenKind k) {
    KeywordClass cls;
    if (k == TK_EOF) return true;
    if (!tk_is_keyword(k)) return false;
    if (k == TK_ENOUGH_TALK ||
        k == TK_I_WANT_TO_ASK_YOU_A_BUNCH_OF_QUESTIONS_AND_I_WANT_TO_HAVE_THEM_ANSWERED_IMMEDIATELY)
        return false; /* continuation lines of a chain / a call */
    cls = kw_class(k);
    return cls == KC_OPEN || cls == KC_MID || cls == KC_CLOSE || cls == KC_STMT || cls == KC_BANNER;
}

void p_recover(Parser *p) {
    p_skip_line(p);
    p_skip_orphans(p);
}

void p_skip_orphans(Parser *p) {
    for (;;) {
        p_skip_newlines(p);
        if (p_starts_construct(p_kind(p))) return;
        p_skip_line(p);
    }
}

void p_skip_chain_rest(Parser *p) {
    for (;;) {
        TokenKind k;
        p_skip_newlines(p);
        k = p_kind(p);
        if (k == TK_ENOUGH_TALK) {
            p_skip_line(p);
            return;
        }
        if (p_starts_construct(k)) return;
        p_skip_line(p);
    }
}

void p_report_unclosed(Parser *p, TokenKind opener, Span open_span, TokenKind closer, const Token *at) {
    LineCol open_lc = p_line_col(p, open_span);
    DiagEngine *e = &p->c->diag;
    Diagnostic *d;
    if (!at || at->kind == TK_EOF) {
        /* One error per broken construct (§7): when an unterminated string
         * already swallowed the rest of the file, the closers are inside
         * it, so "never closed" would only repeat that error. */
        if (p->eof_swallowed) return;
        d = diag_report(e, DIAG_E0103, open_span,
                        "`%s` opened at %u:%u was never closed: expected `%s` before end of file", p_phrase(opener),
                        (unsigned)open_lc.line, (unsigned)open_lc.col, p_phrase(closer));
        diag_primary_label(e, d, "opened here");
        diag_label(e, d, eof_span(p), "expected `%s` before end of file", p_phrase(closer));
    } else {
        LineCol at_lc = p_line_col(p, at->span);
        d = diag_report(e, DIAG_E0103, open_span, "`%s` opened at %u:%u was never closed: expected `%s` before %s at %u:%u",
                        p_phrase(opener), (unsigned)open_lc.line, (unsigned)open_lc.col, p_phrase(closer),
                        p_describe(p, at), (unsigned)at_lc.line, (unsigned)at_lc.col);
        diag_primary_label(e, d, "opened here");
        diag_label(e, d, at->span, "expected `%s` before this", p_phrase(closer));
    }
    diag_help(e, d, "add `%s` to close the block", p_phrase(closer));
}

/* Does a frame below the innermost one accept `k` (as its closer, as its
 * BULLSHIT, or - for function frames - as any function closer)? */
static bool enclosing_accepts(Parser *p, TokenKind k) {
    size_t n = vec_len(p->blocks), i;
    for (i = 0; i + 1 < n; i++) {
        const BlockFrame *f = &p->blocks[i];
        if (f->closer == k) return true;
        if (k == TK_BULLSHIT && f->mid == TK_BULLSHIT) return true;
        if (is_function_closer(k) && is_function_closer(f->closer)) return true;
    }
    return false;
}

/* Does line [s, e) start (after blanks) with phrase, as whole words? Words
 * of the phrase may be separated by any run of blanks in the source. */
static bool line_starts_with_phrase(const char *s, const char *e, const char *phrase) {
    while (s < e && (*s == ' ' || *s == '\t')) s++;
    while (*phrase) {
        if (*phrase == ' ') {
            if (s >= e || (*s != ' ' && *s != '\t')) return false;
            while (s < e && (*s == ' ' || *s == '\t')) s++;
            phrase++;
            continue;
        }
        if (s >= e || *s != *phrase) return false;
        s++;
        phrase++;
    }
    return s == e || *s == ' ' || *s == '\t' || *s == '\r';
}

/* Mismatched-closer recovery: scanning the source lines after `t`, is the
 * innermost block f still closed by its own closer (nesting of f's opener
 * counted) before a closer of an enclosing block, a top-level opener or
 * the end of the file? A line-level scan of the source text, so it needs
 * no token lookahead and reports nothing.
 *
 * The answer is memoised in f: the lines between two stray closers of the
 * same block are either skipped or parsed as complete nested blocks, so a
 * later scan from a later stray closer stops at the same deciding line.
 * Each source line is therefore scanned at most once per frame, which
 * keeps a file of n stray closers linear under --error-limit=0. */
static bool own_closer_follows(Parser *p, BlockFrame *f, const Token *t) {
    const char *text = p->src->text, *end = text + p->src->len, *line;
    size_t n = vec_len(p->blocks), i;
    unsigned depth = 0;
    if (f->scan_until != 0 && t->span.hi < f->scan_until) return f->scan_answer;
    line = text + t->span.hi;
    while (line < end && *line != '\n') line++;
    while (line < end) {
        const char *le;
        int decided = -1; /* -1: keep scanning, 0/1: the answer */
        line++; /* past the '\n' */
        le = line;
        while (le < end && *le != '\n') le++;
        if (line_starts_with_phrase(line, le, p_phrase(f->opener))) {
            depth++;
        } else if (line_starts_with_phrase(line, le, p_phrase(f->closer))) {
            if (depth == 0) decided = 1;
            else depth--;
        } else if (line_starts_with_phrase(line, le, p_phrase(TK_ITS_SHOWTIME)) ||
                   line_starts_with_phrase(line, le, p_phrase(TK_LISTEN_TO_ME_VERY_CAREFULLY))) {
            decided = 0;
        } else {
            for (i = 0; i + 1 < n && decided < 0; i++)
                if (line_starts_with_phrase(line, le, p_phrase(p->blocks[i].closer))) decided = 0;
        }
        if (decided >= 0) {
            f->scan_until = (uint32_t)(line - text);
            f->scan_answer = decided == 1;
            return f->scan_answer;
        }
        line = le;
    }
    f->scan_until = (uint32_t)p->src->len + 1;
    f->scan_answer = false;
    return false;
}

/* Deepest allowed nesting of if/while blocks inside a function (the
 * function's own block is not counted). Parsing, sema and lowering recurse
 * once per level, so this bounds their stack use (100,000 nested STICK
 * AROUND lines would otherwise overflow the stack); real programs stay far
 * below it. */
#define MAX_BLOCK_DEPTH 1000

/* The block opened by `kw` would be nested deeper than MAX_BLOCK_DEPTH:
 * E0111, then skip its lines without recursing, counting the if/while
 * openers and closers inside it, up to and including its own closer. Stops
 * without consuming at a function closer, a top-level opener or the end of
 * the file, which the enclosing blocks then handle. The opener line itself
 * has not been consumed past `kw`. */
static Stmt *skip_too_deep(Parser *p, const Token *kw) {
    DiagEngine *e = &p->c->diag;
    size_t depth = 0;
    Diagnostic *d = diag_report(e, DIAG_E0111, kw->span,
                                "blocks nested too deeply: more than %u nested `BECAUSE I'M GOING TO SAY PLEASE` / "
                                "`STICK AROUND` blocks",
                                (unsigned)MAX_BLOCK_DEPTH);
    diag_primary_label(e, d, "this block is not checked");
    diag_help(e, d, "move the inner part into a method (`LISTEN TO ME VERY CAREFULLY`)");
    p_skip_line(p);
    for (;;) {
        TokenKind k;
        p_skip_newlines(p);
        k = p_kind(p);
        if (k == TK_EOF || is_toplevel_opener(k) || is_function_closer(k)) break;
        if (k == TK_BECAUSE_IM_GOING_TO_SAY_PLEASE || k == TK_STICK_AROUND) {
            depth++;
        } else if (k == TK_YOU_HAVE_NO_RESPECT_FOR_LOGIC || k == TK_CHILL) {
            if (depth == 0) {
                p_skip_line(p);
                break;
            }
            depth--;
        }
        p_skip_line(p);
    }
    return p_error_stmt(p, kw->span);
}

static void push_frame(Parser *p, TokenKind opener, Span span) {
    BlockFrame f;
    f.opener = opener;
    f.span = span;
    f.closer = closer_for(opener);
    f.mid = opener == TK_BECAUSE_IM_GOING_TO_SAY_PLEASE ? TK_BULLSHIT : TK_NONE;
    f.scan_until = 0;
    f.scan_answer = false;
    vec_push(&p->c->arena, p->blocks, f);
}

static bool all_caps_word(const char *s, size_t n);

/* A line made of one ALL-CAPS word that is close to `CHILL` or `BULLSHIT`
 * (`CHIL`, `BULLSHT`) where an open block accepts that word: the
 * single-word phrases are not candidates of p_try_phrase_typo, and a lone
 * name is never a statement, so it is reported as E0110 with a fix-it and
 * replaced by the phrase, which then closes the loop or starts the else
 * branch (one typo, one error: the block is not also left unclosed). */
static bool soft_closer_typo(Parser *p) {
    static const TokenKind cands[] = {TK_CHILL, TK_BULLSHIT};
    const Token *t = p_peek(p);
    StrId word, sug, names[2];
    size_t len, i, n = 0, j;
    const char *text;
    Token tok, synth;
    Diagnostic *d;
    DiagEngine *e = &p->c->diag;
    if (t->kind != TK_IDENT || !p_kind_at_eol(p_peek_at(p, 1)->kind)) return false;
    text = span_text(p->src, t->span, &len);
    if (!all_caps_word(text, len)) return false;
    for (i = 0; i < 2; i++) {
        bool open = false;
        for (j = 0; j < vec_len(p->blocks); j++) {
            const BlockFrame *f = &p->blocks[j];
            if (f->closer == cands[i] || (cands[i] == TK_BULLSHIT && f->mid == TK_BULLSHIT)) open = true;
        }
        if (open) names[n++] = compiler_intern(p->c, p_phrase(cands[i]), strlen(p_phrase(cands[i])));
    }
    if (n == 0) return false;
    word = compiler_intern(p->c, text, len);
    sug = suggest_name(word, names, n);
    if (!sug) return false;
    tok = p_advance(p);
    d = diag_report(e, DIAG_E0110, tok.span, "unknown phrase `%s`", word);
    diag_primary_label(e, d, "did you mean `%s`?", sug);
    diag_help(e, d, "did you mean `%s`?", sug);
    diag_fixit(e, d, tok.span, sug);
    memset(&synth, 0, sizeof synth);
    synth.kind = strcmp(sug, p_phrase(TK_CHILL)) == 0 ? TK_CHILL : TK_BULLSHIT;
    synth.span = tok.span;
    synth.flags = (uint16_t)(tok.flags & (TF_SPACE_BEFORE | TF_LINE_START));
    synth.nwords = 1;
    synth.word_spans = NULL;
    lexer_push_front(&p->lx, &synth, 1);
    return true;
}

typedef enum BlockEnd {
    BE_CLOSER, /* the current token closes the block (not consumed) */
    BE_MID,    /* BULLSHIT for the innermost if (not consumed) */
    BE_UNWIND  /* end of file, a top-level opener or an enclosing block's
                  closer: E0103 reported, nothing consumed */
} BlockEnd;

static Stmt *parse_stmt(Parser *p);

/* Parse statements of the innermost frame into b until its end. */
static BlockEnd parse_block_stmts(Parser *p, Block *b) {
    DiagEngine *e = &p->c->diag;
    for (;;) {
        BlockFrame *f;
        const Token *t;
        TokenKind k;
        p_skip_newlines(p);
        if (diag_should_stop(e)) return BE_UNWIND;
        f = &vec_last(p->blocks);
        t = p_peek(p);
        k = t->kind;
        if (k == f->closer) return BE_CLOSER;
        if (f->mid != TK_NONE && k == f->mid) return BE_MID;
        if (k == TK_EOF || is_toplevel_opener(k)) {
            p_report_unclosed(p, f->opener, f->span, f->closer, t);
            return BE_UNWIND;
        }
        if (is_block_closer(k) || k == TK_BULLSHIT) {
            LineCol lc = p_line_col(p, f->span);
            Diagnostic *d;
            if (enclosing_accepts(p, k)) {
                p_report_unclosed(p, f->opener, f->span, f->closer, t);
                return BE_UNWIND;
            }
            if (k == TK_BULLSHIT) {
                if (f->opener == TK_BECAUSE_IM_GOING_TO_SAY_PLEASE) {
                    d = diag_report(e, DIAG_E0101, t->span,
                                    "a second `BULLSHIT` for the `%s` opened at %u:%u", p_phrase(f->opener),
                                    (unsigned)lc.line, (unsigned)lc.col);
                    diag_primary_label(e, d, "the else branch has already started");
                    diag_label(e, d, f->span, "this `%s`", p_phrase(f->opener));
                } else {
                    d = diag_report(e, DIAG_E0101, t->span,
                                    "unexpected `BULLSHIT`: no `BECAUSE I'M GOING TO SAY PLEASE` is open");
                    diag_primary_label(e, d, "else without if");
                }
                p_skip_line(p);
                continue;
            }
            d = diag_report(e, DIAG_E0104, t->span, "`%s` cannot close `%s` (opened at %u:%u): expected `%s`",
                            p_phrase(k), p_phrase(f->opener), (unsigned)lc.line, (unsigned)lc.col,
                            p_phrase(f->closer));
            diag_primary_label(e, d, "mismatched closer");
            diag_label(e, d, f->span, "block opened here");
            diag_fixit(e, d, t->span, p_phrase(f->closer));
            /* If the block's own closer still follows, this closer is a
             * stray line: skip it. Otherwise the user ended the block with
             * the wrong phrase: recover as if the fix-it had been applied,
             * so one mistake gives one error (the block is not also
             * reported unclosed). */
            if (own_closer_follows(p, f, t)) {
                p_skip_line(p);
                continue;
            }
            return BE_CLOSER;
        }
        if (k == TK_ENOUGH_TALK) {
            Diagnostic *d = diag_report(e, DIAG_E0104, t->span, "`ENOUGH TALK` does not close any open block");
            diag_primary_label(e, d, "no `GET TO THE CHOPPER` chain is open here");
            p_skip_line(p);
            continue;
        }
        if (soft_closer_typo(p)) continue;
        {
            Stmt *s = parse_stmt(p);
            if (s) vec_push(&p->c->arena, b->stmts, s);
        }
    }
}

/* Consume the closer at the end of a block body, if the block ended with
 * one. Returns its span (none otherwise). */
static Span finish_block(Parser *p, BlockEnd end) {
    Token close;
    if (end != BE_CLOSER) return span_none();
    close = p_advance(p);
    p_expect_eol(p, arena_printf(&p->c->arena, "`%s`", p_phrase(close.kind)));
    return close.span;
}

/* ---- names and typos ----------------------------------------------------------- */

bool p_parse_name(Parser *p, TokenKind after, Span after_span, Ident *out) {
    const Token *t = p_peek(p);
    DiagEngine *e = &p->c->diag;
    Diagnostic *d;
    if (t->kind == TK_IDENT) {
        Token tok = p_advance(p);
        out->name = tok.v.s;
        out->span = tok.span;
        return true;
    }
    if (keyword_is_soft(t->kind)) { /* BULLSHIT / CHILL are names here (§4.1) */
        Token tok = p_advance(p);
        size_t len;
        const char *text = span_text(p->src, tok.span, &len);
        out->name = compiler_intern(p->c, text, len);
        out->span = tok.span;
        return true;
    }
    if (already_reported(t->kind)) return false;
    if (p_kind_at_eol(t->kind)) {
        d = diag_report(e, DIAG_E0107, p_after(after_span), "expected a name after `%s`, found %s", p_phrase(after),
                        p_describe(p, t));
        diag_primary_label(e, d, "expected a name here");
        return false;
    }
    d = diag_report(e, DIAG_E0107, t->span, "expected a name after `%s`, found %s", p_phrase(after), p_describe(p, t));
    diag_primary_label(e, d, "not a name");
    if (p_is_phrase(t->kind))
        diag_note(e, d, span_none(), "`%s` is an Arnold phrase; a name here is a single word", p_phrase(t->kind));
    else if (t->kind == TK_INT)
        diag_help(e, d, "names start with a letter");
    return false;
}

static bool all_caps_word(const char *s, size_t n) {
    size_t i;
    if (n == 0) return false;
    for (i = 0; i < n; i++)
        if (s[i] < 'A' || s[i] > 'Z') return false;
    return true;
}

#define TYPO_MAX_WORDS 24

/* Consume the tokens of the current line (not its NEWLINE) into a vec. */
static Token *take_line(Parser *p) {
    Token *toks = NULL;
    while (!p_at_eol(p)) {
        Token t = p_advance(p);
        vec_push(&p->c->arena, toks, t);
    }
    return toks;
}

static bool line_has_lex_error(const Token *toks) {
    size_t i;
    for (i = 0; i < vec_len(toks); i++)
        if (already_reported(toks[i].kind)) return true;
    return false;
}

bool p_try_phrase_typo(Parser *p) {
    Token *toks;
    SuggestWord words[TYPO_MAX_WORDS];
    size_t nwords = 0, i;
    PhraseSuggestion sug;
    Token synth;
    Span words_span;
    Diagnostic *d;
    DiagEngine *e = &p->c->diag;

    if (p_kind(p) != TK_IDENT) return false;
    toks = take_line(p);
    if (!line_has_lex_error(toks)) {
        for (i = 0; i < vec_len(toks) && nwords < TYPO_MAX_WORDS; i++) {
            size_t len;
            const char *text;
            if (toks[i].kind != TK_IDENT) break;
            text = span_text(p->src, toks[i].span, &len);
            if (!all_caps_word(text, len)) break;
            words[nwords].text = text;
            words[nwords].len = len;
            nwords++;
        }
    }
    if (nwords == 0 || !suggest_phrase(words, nwords, p->dialect.t1, &sug) || sug.words_used == 0 ||
        sug.words_used > nwords) {
        lexer_push_front(&p->lx, toks, vec_len(toks)); /* untouched */
        return false;
    }
    words_span = span_join(toks[0].span, toks[sug.words_used - 1].span);
    d = diag_report(e, DIAG_E0110, words_span, "unknown phrase `%.*s`",
                    (int)(words_span.hi - words_span.lo), p->src->text + words_span.lo);
    diag_primary_label(e, d, "did you mean `%s`?", p_phrase(sug.kind));
    diag_help(e, d, "did you mean `%s`?", p_phrase(sug.kind));
    diag_fixit(e, d, words_span, p_phrase(sug.kind));

    memset(&synth, 0, sizeof synth);
    synth.kind = sug.kind;
    synth.span = words_span;
    synth.flags = (uint16_t)(toks[0].flags & (TF_SPACE_BEFORE | TF_LINE_START));
    synth.nwords = 1;
    synth.word_spans = NULL;
    lexer_push_front(&p->lx, toks + sug.words_used, vec_len(toks) - sug.words_used);
    lexer_push_front(&p->lx, &synth, 1);
    return true;
}

/* The most recent error reported inside `line` (a lexer error), or NULL. */
static Diagnostic *lex_error_on_line(Parser *p, Span line) {
    size_t i = vec_len(p->c->diag.diags);
    while (i > 0) {
        Diagnostic *d = p->c->diag.diags[--i];
        if (d->span.file == line.file && d->span.lo >= line.lo && d->span.hi <= line.hi &&
            d->severity == SEV_ERROR)
            return d;
        if (d->span.file == line.file && d->span.hi < line.lo) break;
    }
    return NULL;
}

/* A line that is not valid where it appears (`expected` says what was):
 * report E0101 unless the lexer already reported an error on it, adding a
 * declaration hint when the next line is `YOU SET US UP`. Consumes the line
 * up to (not including) its NEWLINE. */
void p_unknown_line(Parser *p, const char *expected) {
    const Token *first = p_peek(p);
    Token first_tok = *first;
    Token *toks;
    Span line;
    Diagnostic *d;
    DiagEngine *e = &p->c->diag;
    bool lex_error;
    const char *decl_hint = NULL;

    if (p_kind_at_eol(first->kind)) return;
    toks = take_line(p);
    line = span_join(toks[0].span, vec_last(toks).span);
    lex_error = line_has_lex_error(toks);
    /* The legacy `RIGHT? WRONG! VAR` / `YOU SET US UP @I LIED` case: an
     * initialiser follows, so this line was meant to declare its last name. */
    if (p_kind(p) == TK_NEWLINE && p_peek_at(p, 1)->kind == TK_YOU_SET_US_UP && vec_last(toks).kind == TK_IDENT)
        decl_hint = vec_last(toks).v.s;

    if (lex_error) {
        d = lex_error_on_line(p, line);
    } else {
        d = diag_report(e, DIAG_E0101, first_tok.span, "expected %s, found %s", expected, p_describe(p, &first_tok));
        diag_primary_label(e, d, "not valid here");
        if (tk_is_keyword(first_tok.kind) && (kw_class(first_tok.kind) == KC_CLAUSE || kw_class(first_tok.kind) == KC_BINOP))
            diag_help(e, d, "`%s` is only valid as part of another statement", p_phrase(first_tok.kind));
    }
    if (decl_hint && d) {
        Span head = span_make(line.file, line.lo, vec_last(toks).span.lo);
        diag_help(e, d, "the next line is `YOU SET US UP`: did you mean `HEY CHRISTMAS TREE %s`?", decl_hint);
        diag_fixit(e, d, head, "HEY CHRISTMAS TREE ");
    }
}

/* ---- statements -------------------------------------------------------------------- */

/* HEY CHRISTMAS TREE name EOL [YOU SET US UP atom EOL] */
static Stmt *parse_decl(Parser *p) {
    Token kw = p_advance(p);
    Ident name;
    Stmt *s;
    const Token *t;
    DiagEngine *e = &p->c->diag;

    if (!p_parse_name(p, kw.kind, kw.span, &name)) {
        p_recover(p);
        return p_error_stmt(p, kw.span);
    }
    s = ast_new_stmt(&p->c->arena, STMT_DECL, span_join(kw.span, name.span));
    s->decl.name = name;
    t = p_peek(p);
    if (!p_kind_at_eol(t->kind)) {
        if (t->kind == TK_YOU_SET_US_UP)
            p_unsupported(p, t->span, "same-line initialisers (`HEY CHRISTMAS TREE x YOU SET US UP 5`)", "M2");
        else if (t->kind == TK_COLON)
            p_unsupported(p, t->span, "typed declarations (`HEY CHRISTMAS TREE x: i32`)", "M2");
        else {
            p_expect_eol(p, "the variable name");
            p_skip_orphans(p);
            return p_error_stmt(p, s->span);
        }
        p_recover(p);
        return p_error_stmt(p, s->span);
    }
    if (t->kind == TK_NEWLINE) p_advance(p);
    p_try_phrase_typo(p);
    if (p_kind(p) == TK_YOU_SET_US_UP) {
        Token init = p_advance(p);
        Expr *v;
        s->decl.init_span = init.span;
        s->decl.init_next_line = true;
        v = parse_atom(p, "after `YOU SET US UP`", init.span);
        if (!v) {
            s->decl.init = p_error_expr(p, init.span);
            p_skip_line(p);
            return s;
        }
        s->decl.init = v;
        p_expect_eol(p, "the initial value");
        return s;
    }
    if (!p->dialect.decl_without_init) {
        Diagnostic *d = diag_report(e, DIAG_E0109, s->span,
                                    "`HEY CHRISTMAS TREE %s` needs `YOU SET US UP <value>` on the next line in "
                                    "ArnoldC 1.x (--std=t1)",
                                    name.name);
        diag_primary_label(e, d, "no initial value");
        diag_help(e, d, "add `YOU SET US UP 0` on the next line");
        diag_fixit(e, d, p_after(name.span), "\nYOU SET US UP 0");
    }
    s->decl.init = NULL;
    return s;
}

/* TALK TO THE HAND (STRING | atom) EOL */
static Stmt *parse_print(Parser *p) {
    Token kw = p_advance(p);
    const Token *t = p_peek(p);
    Expr *e = NULL;
    Stmt *s;

    if (t->kind == TK_STRING) {
        Token st = p_advance(p);
        e = ast_new_expr(&p->c->arena, EXPR_STRING, st.span);
        e->str_lit.bytes = st.v.s;
        e->str_lit.len = st.v.s ? intern_len(st.v.s) : 0;
    } else {
        e = parse_atom(p, "after `TALK TO THE HAND`", kw.span);
        if (!e) {
            p_recover(p);
            return p_error_stmt(p, kw.span);
        }
    }
    s = ast_new_stmt(&p->c->arena, STMT_PRINT, span_join(kw.span, e->span));
    s->print.kind = PRINT_LINE;
    vec_push(&p->c->arena, s->print.args, e);

    t = p_peek(p);
    if (t->kind == TK_STRING && e->kind == EXPR_STRING) {
        Diagnostic *d = diag_report(&p->c->diag, DIAG_E0199, t->span,
                                    "adjacent string literal concatenation is not supported yet in this milestone");
        diag_primary_label(&p->c->diag, d, "not supported yet (planned for M2)");
        diag_help(&p->c->diag, d, "write the text as one string literal");
        p_skip_line(p);
        return p_error_stmt(p, s->span);
    }
    if (t->kind == TK_COMMA) {
        p_unsupported(p, t->span, "multiple arguments in `TALK TO THE HAND`", "M2");
        p_skip_line(p);
        return p_error_stmt(p, s->span);
    }
    if (!p_expect_eol(p, "the `TALK TO THE HAND` operand")) return p_error_stmt(p, s->span);
    return s;
}

/* BECAUSE I'M GOING TO SAY PLEASE atom EOL stmt* [BULLSHIT EOL stmt*]
 * YOU HAVE NO RESPECT FOR LOGIC EOL */
static Stmt *parse_if(Parser *p) {
    Token kw = p_advance(p);
    Stmt *s;
    Expr *cond;
    BlockEnd end;
    Span last;
    if (vec_len(p->blocks) > MAX_BLOCK_DEPTH) return skip_too_deep(p, &kw);
    s = ast_new_stmt(&p->c->arena, STMT_IF, kw.span);
    cond = parse_atom(p, "after `BECAUSE I'M GOING TO SAY PLEASE`", kw.span);
    if (!cond) {
        cond = p_error_expr(p, kw.span);
        p_skip_line(p); /* the body still follows */
    } else {
        s->span = span_join(kw.span, cond->span);
        p_expect_eol(p, "the condition");
    }
    s->if_.cond = cond;
    push_frame(p, kw.kind, kw.span);
    end = parse_block_stmts(p, &s->if_.then_block);
    last = kw.span;
    if (end == BE_MID) {
        Token el = p_advance(p);
        s->if_.has_else = true;
        s->if_.else_span = el.span;
        s->if_.then_block.span = span_join(kw.span, el.span);
        if (p_kind(p) == TK_BECAUSE_IM_GOING_TO_SAY_PLEASE) {
            p_unsupported(p, p_peek(p)->span, "else-if chains (`BULLSHIT BECAUSE I'M GOING TO SAY PLEASE`)", "M2");
            p_skip_line(p);
        } else {
            p_expect_eol(p, "`BULLSHIT`");
        }
        vec_last(p->blocks).mid = TK_NONE;
        end = parse_block_stmts(p, &s->if_.else_block);
        last = el.span;
    }
    s->if_.end_span = finish_block(p, end);
    if (s->if_.has_else) {
        s->if_.else_block.span = span_join(last, s->if_.end_span);
    } else {
        s->if_.then_block.span = span_join(kw.span, s->if_.end_span);
    }
    (void)vec_pop(p->blocks);
    return s;
}

/* STICK AROUND atom EOL stmt* CHILL EOL */
static Stmt *parse_while(Parser *p) {
    Token kw = p_advance(p);
    Stmt *s;
    Expr *cond;
    BlockEnd end;
    if (vec_len(p->blocks) > MAX_BLOCK_DEPTH) return skip_too_deep(p, &kw);
    s = ast_new_stmt(&p->c->arena, STMT_WHILE, kw.span);
    cond = parse_atom(p, "after `STICK AROUND`", kw.span);
    if (!cond) {
        cond = p_error_expr(p, kw.span);
        p_skip_line(p);
    } else {
        s->span = span_join(kw.span, cond->span);
        p_expect_eol(p, "the loop condition");
    }
    s->while_.cond = cond;
    push_frame(p, kw.kind, kw.span);
    end = parse_block_stmts(p, &s->while_.body);
    s->while_.end_span = finish_block(p, end);
    s->while_.body.span = span_join(kw.span, s->while_.end_span);
    (void)vec_pop(p->blocks);
    return s;
}

/* I'LL BE BACK [atom] EOL */
static Stmt *parse_return(Parser *p) {
    Token kw = p_advance(p);
    Stmt *s = ast_new_stmt(&p->c->arena, STMT_RETURN, kw.span);
    Expr *v;
    if (p_at_eol(p)) {
        p_expect_eol(p, "`I'LL BE BACK`");
        return s;
    }
    v = parse_atom(p, "after `I'LL BE BACK`", kw.span);
    if (!v) {
        p_recover(p);
        return p_error_stmt(p, kw.span);
    }
    s->ret.value = v;
    s->span = span_join(kw.span, v->span);
    if (!p_expect_eol(p, "the return value")) return p_error_stmt(p, s->span);
    return s;
}

/* One statement inside a block; the current token is not a closer of this
 * or an enclosing block. Returns the statement, or NULL when nothing is to
 * be recorded (a phrase typo was rewritten: the caller re-dispatches). */
static Stmt *parse_stmt(Parser *p) {
    const Token *t = p_peek(p);
    Span span = t->span;
    DiagEngine *e = &p->c->diag;
    Diagnostic *d;
    switch (t->kind) {
    case TK_HEY_CHRISTMAS_TREE:
        return parse_decl(p);
    case TK_TALK_TO_THE_HAND:
        return parse_print(p);
    case TK_GET_TO_THE_CHOPPER:
        return parse_chain_assign(p);
    case TK_BECAUSE_IM_GOING_TO_SAY_PLEASE:
        return parse_if(p);
    case TK_STICK_AROUND:
        return parse_while(p);
    case TK_DO_IT_NOW:
    case TK_GET_YOUR_ASS_TO_MARS:
        return parse_call_stmt(p);
    case TK_ILL_BE_BACK:
        return parse_return(p);
    case TK_WHAT_THE_FUCK_DID_I_DO_WRONG:
        p_unsupported(p, span, "panic statements (`WHAT THE FUCK DID I DO WRONG`)", "M7");
        break;
    case TK_I_WANT_TO_ASK_YOU_A_BUNCH_OF_QUESTIONS_AND_I_WANT_TO_HAVE_THEM_ANSWERED_IMMEDIATELY:
        d = diag_report(e, DIAG_E0101, span, "reading a number needs `DO IT NOW` on the line before");
        diag_primary_label(e, d, "not a statement on its own");
        diag_help(e, d, "write `GET YOUR ASS TO MARS <variable>`, then `DO IT NOW`, then this line");
        break;
    case TK_YOU_SET_US_UP:
        d = diag_report(e, DIAG_E0101, span, "`YOU SET US UP` must be on the line right after `HEY CHRISTMAS TREE <name>`");
        diag_primary_label(e, d, "no declaration to initialise");
        break;
    case TK_I_NEED_YOUR_CLOTHES_YOUR_BOOTS_AND_YOUR_MOTORCYCLE:
    case TK_GIVE_THESE_PEOPLE_AIR:
        d = diag_report(e, DIAG_E0101, span,
                        "`%s` is only valid in a method header, right after `LISTEN TO ME VERY CAREFULLY <name>`",
                        p_phrase(t->kind));
        diag_primary_label(e, d, "not a statement");
        break;
    case TK_ERROR:
    case TK_CHAR:
        break; /* reported by the lexer */
    default:
        if (tk_is_keyword(t->kind) && (kw_class(t->kind) == KC_BINOP || t->kind == TK_HERE_IS_MY_INVITATION)) {
            d = diag_report(e, DIAG_E0101, span, "`%s` is only valid inside a `GET TO THE CHOPPER` chain",
                            p_phrase(t->kind));
            diag_primary_label(e, d, "no chain is open here");
            break;
        }
        if (p_try_phrase_typo(p)) return NULL;
        p_unknown_line(p, "a statement");
        break;
    }
    p_recover(p);
    return p_error_stmt(p, span);
}

/* ---- top level -------------------------------------------------------------------- */

/* IT'S SHOWTIME EOL stmt* YOU HAVE BEEN TERMINATED */
static void parse_main(Parser *p) {
    Token open = p_advance(p);
    Decl *decl = ast_new_decl(&p->c->arena, DECL_MAIN, open.span);
    FuncDecl *f = &decl->func;
    BlockEnd end;

    f->name.name = NULL;
    f->name.span = open.span;
    f->open_span = open.span;
    vec_push(&p->c->arena, p->m->decls, decl);
    p_expect_eol(p, "`IT'S SHOWTIME`");
    {
        bool reported = false;
        while (p_kind(p) == TK_I_NEED_YOUR_CLOTHES_YOUR_BOOTS_AND_YOUR_MOTORCYCLE ||
               p_kind(p) == TK_GIVE_THESE_PEOPLE_AIR) {
            /* 2.0 main headers (§4.6) */
            if (!reported)
                p_unsupported(p, p_peek(p)->span, "main parameters and return types", "M3/M4");
            reported = true;
            p_skip_line(p);
            p_skip_newlines(p);
        }
    }
    push_frame(p, TK_ITS_SHOWTIME, open.span);
    end = parse_block_stmts(p, &f->body);
    f->close_span = finish_block(p, end);
    (void)vec_pop(p->blocks);
    f->body.span = span_join(open.span, f->close_span);
    decl->span = f->body.span;
}

/* LISTEN TO ME VERY CAREFULLY name EOL
 * (I NEED YOUR CLOTHES YOUR BOOTS AND YOUR MOTORCYCLE name EOL)*
 * [GIVE THESE PEOPLE AIR EOL] stmt* HASTA LA VISTA, BABY */
static void parse_method(Parser *p) {
    Token open = p_advance(p);
    Decl *decl = ast_new_decl(&p->c->arena, DECL_FUNC, open.span);
    FuncDecl *f = &decl->func;
    DiagEngine *e = &p->c->diag;
    BlockEnd end;

    f->open_span = open.span;
    f->legacy_header = true;
    vec_push(&p->c->arena, p->m->decls, decl);

    if (!p_parse_name(p, open.kind, open.span, &f->name)) {
        f->name.name = NULL;
        f->name.span = open.span;
        p_skip_line(p);
    } else if (p_kind(p) == TK_LPAREN) {
        p_unsupported(p, p_peek(p)->span, "one-line function headers (`LISTEN TO ME VERY CAREFULLY f(a: i64)`)", "M3");
        p_skip_line(p);
    } else {
        p_expect_eol(p, "the method name");
    }

    /* header lines: parameters, then GIVE THESE PEOPLE AIR */
    for (;;) {
        TokenKind k;
        p_skip_newlines(p);
        if (diag_should_stop(e)) break;
        if (p_kind(p) == TK_IDENT) p_try_phrase_typo(p);
        k = p_kind(p);
        if (k == TK_I_NEED_YOUR_CLOTHES_YOUR_BOOTS_AND_YOUR_MOTORCYCLE) {
            Token pt = p_advance(p);
            Param prm;
            memset(&prm, 0, sizeof prm);
            prm.span = pt.span;
            if (f->returns_value) {
                Diagnostic *d = diag_report(e, DIAG_E0101, pt.span,
                                            "parameters must come before `GIVE THESE PEOPLE AIR`");
                diag_primary_label(e, d, "parameter after the return marker");
                diag_label(e, d, f->returns_span, "`GIVE THESE PEOPLE AIR` is here");
            }
            if (!p_parse_name(p, pt.kind, pt.span, &prm.name)) {
                p_skip_line(p);
                continue;
            }
            prm.span = span_join(pt.span, prm.name.span);
            if (p_kind(p) == TK_COLON) {
                p_unsupported(p, p_peek(p)->span, "typed parameters (`I NEED YOUR CLOTHES ... x: i32`)", "M3");
                p_skip_line(p);
            } else {
                p_expect_eol(p, "the parameter name");
            }
            vec_push(&p->c->arena, f->params, prm);
            continue;
        }
        if (k == TK_GIVE_THESE_PEOPLE_AIR) {
            Token rt = p_advance(p);
            if (f->returns_value) {
                Diagnostic *d = diag_report(e, DIAG_E0101, rt.span, "a second `GIVE THESE PEOPLE AIR`");
                diag_primary_label(e, d, "repeated");
                diag_label(e, d, f->returns_span, "first one here");
            } else {
                f->returns_value = true;
                f->returns_span = rt.span;
            }
            if (!p_at_eol(p) && !already_reported(p_kind(p))) {
                p_unsupported(p, p_peek(p)->span, "return types (`GIVE THESE PEOPLE AIR i64`)", "M3");
                p_skip_line(p);
            } else {
                p_expect_eol(p, "`GIVE THESE PEOPLE AIR`");
            }
            continue;
        }
        break;
    }

    push_frame(p, TK_LISTEN_TO_ME_VERY_CAREFULLY, open.span);
    end = parse_block_stmts(p, &f->body);
    f->close_span = finish_block(p, end);
    (void)vec_pop(p->blocks);
    f->body.span = span_join(open.span, f->close_span);
    decl->span = f->body.span;
}

AstModule *parse_module(Compiler *c, const SourceFile *src) {
    Parser p;
    bool saw_anything = false;
    bool lost = false; /* skipping the body of an unrecognised top-level block */
    DiagEngine *e = &c->diag;
    memset(&p, 0, sizeof p);
    p.c = c;
    p.src = src;
    p.dialect = compiler_dialect(c);
    p.m = ARENA_NEW(&c->arena, AstModule);
    p.m->src = src;
    lexer_init(&p.lx, c, src);

    for (;;) {
        const Token *t;
        TokenKind k;
        Diagnostic *d;
        p_skip_newlines(&p);
        if (diag_should_stop(e)) break;
        t = p_peek(&p);
        k = t->kind;
        if (k == TK_EOF) break;
        saw_anything = true;
        if (k == TK_ITS_SHOWTIME) {
            lost = false;
            parse_main(&p);
            continue;
        }
        if (k == TK_LISTEN_TO_ME_VERY_CAREFULLY) {
            lost = false;
            parse_method(&p);
            continue;
        }
        if (lost) {
            if (is_function_closer(k)) lost = false;
            p_skip_line(&p);
            continue;
        }
        if (already_reported(k)) {
            p_skip_line(&p);
            lost = true;
            continue;
        }
        if (is_block_closer(k) || k == TK_ENOUGH_TALK || k == TK_BULLSHIT) {
            d = diag_report(e, DIAG_E0104, t->span, "`%s` does not close any open block", p_phrase(k));
            diag_primary_label(e, d, "no matching opener");
            p_skip_line(&p);
            continue;
        }
        if (p_try_phrase_typo(&p)) continue;
        if (tk_is_keyword(k) && kw_class(k) != KC_ATLIT) {
            d = diag_report(e, DIAG_E0105, t->span, "`%s` outside of `IT'S SHOWTIME` or a method", p_phrase(k));
            diag_primary_label(e, d, "statement outside of a block");
            diag_help(e, d, "statements go between `IT'S SHOWTIME` and `YOU HAVE BEEN TERMINATED`");
        } else {
            p_unknown_line(&p, "`IT'S SHOWTIME` or `LISTEN TO ME VERY CAREFULLY`");
        }
        p_skip_line(&p);
        lost = true;
    }

    if (!saw_anything && !diag_has_errors(e)) {
        Diagnostic *d = diag_report(e, DIAG_E0108, eof_span(&p),
                                    "empty program: expected `IT'S SHOWTIME` or `LISTEN TO ME VERY CAREFULLY`");
        diag_help(e, d, "a minimal program is `IT'S SHOWTIME` followed by `YOU HAVE BEEN TERMINATED`");
    }
    return p.m;
}
