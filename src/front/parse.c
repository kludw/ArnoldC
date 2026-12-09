/* parse.c - recursive-descent parser for declarations and statements.
 *
 * M0 subset (see parse.h):
 *     program  := NEWLINE* (main NEWLINE*)+ EOF
 *     main     := IT'S SHOWTIME NEWLINE stmt* YOU HAVE BEEN TERMINATED
 *     stmt     := TALK TO THE HAND (STRING | INT | '-'INT) NEWLINE
 *
 * Every other legacy construct is recognised by its leading phrase and
 * reported once as E0199 ("not supported yet in this milestone") at that
 * phrase; the parser then skips the construct's whole extent (a method or
 * an if/while block up to its closer, a chain up to ENOUGH TALK, a
 * declaration with its YOU SET US UP line, ...) so one construct produces
 * one diagnostic. Block structure is tracked on a BlockStack of
 * {opener, span, expected closer}, which yields the unclosed-block (E0103)
 * and mismatched-closer (E0104) messages of §7.
 */
#include "front/parse.h"

#include <string.h>

#include "compiler.h"
#include "front/lexer.h"
#include "util/vec.h"

typedef struct BlockFrame {
    TokenKind opener;
    Span span;          /* the opener phrase */
    TokenKind closer;   /* expected closer */
} BlockFrame;

typedef struct Parser {
    Compiler *c;
    Lexer lx;
    const SourceFile *src;
    AstModule *m;
    BlockFrame *blocks; /* vec: the BlockStack of blocks being parsed */
} Parser;

/* ---- small helpers ------------------------------------------------------- */

static const Token *peek(Parser *p) { return lexer_peek(&p->lx, 0); }
static TokenKind peek_kind(Parser *p) { return lexer_peek(&p->lx, 0)->kind; }
static Token advance(Parser *p) { return lexer_next(&p->lx); }

static bool kind_at_eol(TokenKind k) { return k == TK_NEWLINE || k == TK_EOF; }

/* Consume the rest of the current line including its NEWLINE. */
static void skip_line(Parser *p) {
    while (!kind_at_eol(peek_kind(p))) advance(p);
    if (peek_kind(p) == TK_NEWLINE) advance(p);
}

static void skip_newlines(Parser *p) {
    while (peek_kind(p) == TK_NEWLINE) advance(p);
}

static LineCol line_col(Parser *p, Span s) {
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
                       p->src->text[end - 1] == '\t'))
        end--;
    return span_make(p->src->id, (uint32_t)end, (uint32_t)end);
}

/* Phrase text of a keyword ("IT'S SHOWTIME"). */
static const char *phrase(TokenKind k) {
    const KeywordInfo *ki = keyword_info(k);
    return ki ? ki->phrase : token_kind_name(k);
}

static KeywordClass kw_class(TokenKind k) {
    const KeywordInfo *ki = keyword_info(k);
    return ki ? ki->cls : KC_CLAUSE;
}

/* Human description of a concrete token for "found X" messages. */
static const char *describe(Parser *p, const Token *t) {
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
        if (tk_is_keyword(t->kind)) return arena_printf(a, "`%s`", phrase(t->kind));
        return token_kind_describe(t->kind);
    }
}

/* The closer that ends a block opened by `opener` (TK_NONE if not a block). */
static TokenKind closer_for(TokenKind opener) {
    switch (opener) {
    case TK_ITS_SHOWTIME: return TK_YOU_HAVE_BEEN_TERMINATED;
    case TK_LISTEN_TO_ME_VERY_CAREFULLY: return TK_HASTA_LA_VISTA_BABY;
    case TK_BECAUSE_IM_GOING_TO_SAY_PLEASE: return TK_YOU_HAVE_NO_RESPECT_FOR_LOGIC;
    case TK_STICK_AROUND: return TK_CHILL;
    default: return TK_NONE;
    }
}

static bool is_toplevel_opener(TokenKind k) {
    return k == TK_ITS_SHOWTIME || k == TK_LISTEN_TO_ME_VERY_CAREFULLY;
}

static bool is_block_closer(TokenKind k) {
    return k == TK_YOU_HAVE_BEEN_TERMINATED || k == TK_HASTA_LA_VISTA_BABY ||
           k == TK_YOU_HAVE_NO_RESPECT_FOR_LOGIC || k == TK_CHILL;
}

/* E0103: `frame` was never closed; `at` is where its closer was expected
 * (NULL = end of file). Primary span: the opener. */
static void report_unclosed(Parser *p, const BlockFrame *frame, const Token *at) {
    LineCol open_lc = line_col(p, frame->span);
    Diagnostic *d;
    if (!at || at->kind == TK_EOF) {
        d = diag_report(&p->c->diag, DIAG_E0103, frame->span,
                        "`%s` opened at %u:%u was never closed: expected `%s` before end of file",
                        phrase(frame->opener), (unsigned)open_lc.line, (unsigned)open_lc.col,
                        phrase(frame->closer));
        diag_primary_label(&p->c->diag, d, "opened here");
        diag_label(&p->c->diag, d, eof_span(p), "expected `%s` before end of file", phrase(frame->closer));
    } else {
        LineCol at_lc = line_col(p, at->span);
        d = diag_report(&p->c->diag, DIAG_E0103, frame->span,
                        "`%s` opened at %u:%u was never closed: expected `%s` before %s at %u:%u",
                        phrase(frame->opener), (unsigned)open_lc.line, (unsigned)open_lc.col,
                        phrase(frame->closer), describe(p, at), (unsigned)at_lc.line, (unsigned)at_lc.col);
        diag_primary_label(&p->c->diag, d, "opened here");
        diag_label(&p->c->diag, d, at->span, "expected `%s` before this", phrase(frame->closer));
    }
    diag_help(&p->c->diag, d, "add `%s` to close the block", phrase(frame->closer));
}

/* E0102 unless the current token ends the line; consumes through NEWLINE. */
static bool expect_eol(Parser *p, const char *after) {
    const Token *t = peek(p);
    if (kind_at_eol(t->kind)) {
        if (t->kind == TK_NEWLINE) advance(p);
        return true;
    }
    if (t->kind != TK_ERROR && t->kind != TK_CHAR) { /* both already reported */
        Diagnostic *d = diag_report(&p->c->diag, DIAG_E0102, t->span, "expected end of line after %s, found %s",
                                    after, describe(p, t));
        diag_primary_label(&p->c->diag, d, "unexpected here");
        diag_help(&p->c->diag, d, "ArnoldC allows one statement per line");
    }
    skip_line(p);
    return false;
}

/* ---- skipping unsupported constructs ------------------------------------- */

static bool frame_stack_has_closer(const BlockFrame *v, TokenKind closer) {
    size_t i;
    for (i = 0; i < vec_len(v); i++)
        if (v[i].closer == closer) return true;
    return false;
}

/* Skip a whole block whose opener is the current token, up to and including
 * its closer, tracking nested if/while blocks. Stops early (without
 * consuming) at a top-level opener or at a closer that belongs to an
 * enclosing block being parsed, reporting E0103 for the skipped block. */
static void skip_block(Parser *p) {
    BlockFrame *st = NULL;
    BlockFrame f;
    Token open = advance(p);
    f.opener = open.kind;
    f.span = open.span;
    f.closer = closer_for(open.kind);
    vec_push(&p->c->arena, st, f);
    skip_line(p);
    for (;;) {
        const Token *t;
        TokenKind k;
        skip_newlines(p);
        t = peek(p);
        k = t->kind;
        if (k == TK_EOF || diag_should_stop(&p->c->diag)) {
            if (k == TK_EOF) report_unclosed(p, &st[0], NULL);
            return;
        }
        if (k == vec_last(st).closer) {
            (void)vec_pop(st);
            skip_line(p);
            if (vec_empty(st)) return;
            continue;
        }
        if (k == TK_BECAUSE_IM_GOING_TO_SAY_PLEASE || k == TK_STICK_AROUND) {
            Token inner = advance(p);
            f.opener = inner.kind;
            f.span = inner.span;
            f.closer = closer_for(inner.kind);
            vec_push(&p->c->arena, st, f);
            skip_line(p);
            continue;
        }
        if (is_toplevel_opener(k)) {
            report_unclosed(p, &st[0], t);
            return;
        }
        if (is_block_closer(k)) {
            size_t j = vec_len(st);
            while (j > 0 && st[j - 1].closer != k) j--;
            if (j > 0) {
                /* closes an outer skipped block: inner ones were unclosed,
                 * but they are inside unsupported code already reported */
                vec_truncate(st, j - 1);
                skip_line(p);
                if (vec_empty(st)) return;
                continue;
            }
            if (frame_stack_has_closer(p->blocks, k)) {
                report_unclosed(p, &st[0], t);
                return;
            }
        }
        skip_line(p);
    }
}

static const char *unsupported_what(TokenKind k);

/* Does a line starting with `k` begin something the parser must see (a
 * statement, a block opener/closer/middle, end of file)? Lines that do not
 * are continuation lines of some construct (chain steps, YOU SET US UP,
 * operands) and are skipped silently while recovering. */
static bool starts_construct(TokenKind k) {
    return k == TK_EOF || k == TK_TALK_TO_THE_HAND || unsupported_what(k) != NULL || is_toplevel_opener(k) ||
           is_block_closer(k) || k == TK_BULLSHIT;
}

/* GET TO THE CHOPPER x / HERE IS MY INVITATION a / <op> b ... / ENOUGH TALK.
 * Stops early (without consuming) at a line that starts a construct, so a
 * missing ENOUGH TALK does not swallow the rest of the block. */
static void skip_chain(Parser *p) {
    skip_line(p);
    for (;;) {
        TokenKind n;
        skip_newlines(p);
        n = peek_kind(p);
        if (n == TK_ENOUGH_TALK) {
            skip_line(p);
            return;
        }
        if (starts_construct(n)) return;
        skip_line(p);
    }
}

/* After a line that is not a statement: skip the continuation lines that
 * belong to it, silently (one mistake, one error). */
static void skip_orphan_lines(Parser *p) {
    for (;;) {
        skip_newlines(p);
        if (starts_construct(peek_kind(p))) return;
        skip_line(p);
    }
}

/* DO IT NOW f a b   or   DO IT NOW / I WANT TO ASK YOU ... IMMEDIATELY */
static void skip_call(Parser *p) {
    skip_line(p);
    if (peek_kind(p) == TK_I_WANT_TO_ASK_YOU_A_BUNCH_OF_QUESTIONS_AND_I_WANT_TO_HAVE_THEM_ANSWERED_IMMEDIATELY)
        skip_line(p);
}

/* Skip the full extent of the construct starting at the current token. */
static void skip_construct(Parser *p) {
    TokenKind k = peek_kind(p);
    switch (k) {
    case TK_LISTEN_TO_ME_VERY_CAREFULLY:
    case TK_BECAUSE_IM_GOING_TO_SAY_PLEASE:
    case TK_STICK_AROUND:
        skip_block(p);
        return;
    case TK_GET_TO_THE_CHOPPER:
        skip_chain(p);
        return;
    case TK_HEY_CHRISTMAS_TREE:
        skip_line(p);
        if (peek_kind(p) == TK_YOU_SET_US_UP) skip_line(p);
        return;
    case TK_GET_YOUR_ASS_TO_MARS:
        skip_line(p);
        if (peek_kind(p) == TK_DO_IT_NOW) skip_call(p);
        return;
    case TK_DO_IT_NOW:
        skip_call(p);
        return;
    default:
        skip_line(p);
        return;
    }
}

/* What an unsupported statement-starting phrase is, for E0199 messages;
 * NULL if `k` does not start a (legacy or 2.0) statement. */
static const char *unsupported_what(TokenKind k) {
    switch (k) {
    case TK_HEY_CHRISTMAS_TREE: return "variable declarations";
    case TK_GET_TO_THE_CHOPPER: return "assignments";
    case TK_DO_IT_NOW: return "method calls";
    case TK_GET_YOUR_ASS_TO_MARS: return "assigning method results";
    case TK_ILL_BE_BACK: return "return statements";
    case TK_BECAUSE_IM_GOING_TO_SAY_PLEASE: return "conditionals";
    case TK_STICK_AROUND: return "loops";
    case TK_I_WANT_TO_ASK_YOU_A_BUNCH_OF_QUESTIONS_AND_I_WANT_TO_HAVE_THEM_ANSWERED_IMMEDIATELY:
        return "reading input";
    case TK_WHAT_THE_FUCK_DID_I_DO_WRONG: return "panic statements";
    case TK_LISTEN_TO_ME_VERY_CAREFULLY: return "methods";
    default: return NULL;
    }
}

#define M0_SUBSET_NOTE \
    "this milestone (M0) supports only `IT'S SHOWTIME` ... `YOU HAVE BEEN TERMINATED` " \
    "containing `TALK TO THE HAND` with a string or integer literal"

/* Report E0199 for the construct at the current token and skip it. */
static void unsupported_construct(Parser *p, const char *what) {
    const Token *t = peek(p);
    Diagnostic *d = diag_report(&p->c->diag, DIAG_E0199, t->span,
                                "%s (`%s`) are not supported yet in this milestone", what, phrase(t->kind));
    diag_primary_label(&p->c->diag, d, "not supported yet");
    diag_note(&p->c->diag, d, span_none(), M0_SUBSET_NOTE);
    skip_construct(p);
}

/* ---- statements ------------------------------------------------------------ */

static Stmt *error_stmt(Parser *p, Span span) { return ast_new_stmt(&p->c->arena, STMT_ERROR, span); }

/* TALK TO THE HAND operand */
static Stmt *parse_print(Parser *p) {
    Token kw = advance(p);
    const Token *t = peek(p);
    Expr *e = NULL;
    Stmt *s;
    Diagnostic *d;

    if (t->kind == TK_STRING) {
        Token st = advance(p);
        e = ast_new_expr(&p->c->arena, EXPR_STRING, st.span);
        e->str_lit.bytes = st.v.s;
        e->str_lit.len = st.v.s ? intern_len(st.v.s) : 0;
    } else if (t->kind == TK_INT ||
               (t->kind == TK_MINUS && (t->flags & TF_DIGIT_AFTER) && lexer_peek(&p->lx, 1)->kind == TK_INT)) {
        bool negative = false;
        Span span;
        Token it;
        if (t->kind == TK_MINUS) {
            Token minus = advance(p);
            negative = true;
            span = minus.span;
        } else {
            span = t->span;
        }
        it = advance(p);
        span = span_join(span, it.span);
        if (it.v.i > (negative ? (uint64_t)2147483648u : (uint64_t)2147483647u)) {
            d = diag_report(&p->c->diag, DIAG_E0008, span,
                            "integer literal %s%llu is out of range for `int` (32-bit)", negative ? "-" : "",
                            (unsigned long long)it.v.i);
            diag_primary_label(&p->c->diag, d, "does not fit in -2147483648 ... 2147483647");
            skip_line(p);
            return error_stmt(p, span_join(kw.span, span));
        }
        e = ast_new_expr(&p->c->arena, EXPR_INT, span);
        e->int_lit.magnitude = it.v.i;
        e->int_lit.negative = negative;
    } else if (t->kind == TK_IDENT || keyword_is_soft(t->kind) || t->kind == TK_AT_NO_PROBLEMO ||
               t->kind == TK_AT_I_LIED) {
        const char *what = (t->kind == TK_AT_NO_PROBLEMO || t->kind == TK_AT_I_LIED)
                               ? "printing `@NO PROBLEMO` / `@I LIED`"
                               : "printing variables";
        Span span = t->span;
        d = diag_report(&p->c->diag, DIAG_E0199, span, "%s is not supported yet in this milestone", what);
        diag_primary_label(&p->c->diag, d, "not supported yet");
        diag_note(&p->c->diag, d, span_none(), M0_SUBSET_NOTE);
        skip_line(p);
        return error_stmt(p, span_join(kw.span, span));
    } else if (t->kind == TK_ERROR || t->kind == TK_CHAR) { /* already reported by the lexer */
        skip_line(p);
        return error_stmt(p, kw.span);
    } else if (t->kind == TK_MINUS || t->kind == TK_LPAREN || t->kind == TK_GET_DOWN) {
        Span span = t->span;
        d = diag_report(&p->c->diag, DIAG_E0199, span,
                        "expressions in `TALK TO THE HAND` are not supported yet in this milestone");
        diag_primary_label(&p->c->diag, d, "not supported yet");
        diag_note(&p->c->diag, d, span_none(), M0_SUBSET_NOTE);
        skip_line(p);
        return error_stmt(p, span_join(kw.span, span));
    } else {
        Span span = kind_at_eol(t->kind) ? span_make(kw.span.file, kw.span.hi, kw.span.hi) : t->span;
        d = diag_report(&p->c->diag, DIAG_E0106, span, "expected an operand after `TALK TO THE HAND`, found %s",
                        describe(p, t));
        diag_primary_label(&p->c->diag, d, "expected a string, number, variable, @NO PROBLEMO or @I LIED");
        skip_line(p);
        return error_stmt(p, kw.span);
    }

    s = ast_new_stmt(&p->c->arena, STMT_PRINT, span_join(kw.span, e->span));
    s->print.kind = PRINT_LINE;
    vec_push(&p->c->arena, s->print.args, e);

    t = peek(p);
    if (t->kind == TK_STRING && e->kind == EXPR_STRING) {
        d = diag_report(&p->c->diag, DIAG_E0199, t->span,
                        "adjacent string literal concatenation is not supported yet in this milestone");
        diag_primary_label(&p->c->diag, d, "not supported yet");
        diag_help(&p->c->diag, d, "write the text as one string literal");
        skip_line(p);
        return error_stmt(p, s->span);
    }
    if (!kind_at_eol(t->kind)) {
        TokenKind k = t->kind;
        bool expr_like = k == TK_COMMA || (k >= TK_PLUS && k <= TK_OROR) ||
                         (tk_is_keyword(k) && kw_class(k) == KC_BINOP);
        if (expr_like) {
            d = diag_report(&p->c->diag, DIAG_E0199, t->span,
                            "%s in `TALK TO THE HAND` are not supported yet in this milestone",
                            k == TK_COMMA ? "multiple arguments" : "expressions");
            diag_primary_label(&p->c->diag, d, "not supported yet");
            diag_note(&p->c->diag, d, span_none(), M0_SUBSET_NOTE);
            skip_line(p);
            return error_stmt(p, s->span);
        }
        expect_eol(p, "the `TALK TO THE HAND` operand");
        return s;
    }
    if (t->kind == TK_NEWLINE) advance(p);
    return s;
}

/* One statement inside a block; the current token is not a closer. Returns
 * the statement, or NULL if nothing should be recorded. */
static Stmt *parse_stmt(Parser *p) {
    const Token *t = peek(p);
    const char *what;
    Diagnostic *d;
    if (t->kind == TK_TALK_TO_THE_HAND) return parse_print(p);
    if (t->kind == TK_ERROR) {
        Span span = t->span;
        skip_line(p);
        return error_stmt(p, span);
    }
    what = unsupported_what(t->kind);
    if (what) {
        Span span = t->span;
        unsupported_construct(p, what);
        return error_stmt(p, span);
    }
    if (t->kind == TK_BULLSHIT) {
        d = diag_report(&p->c->diag, DIAG_E0101, t->span,
                        "unexpected `BULLSHIT`: no `BECAUSE I'M GOING TO SAY PLEASE` is open");
        diag_primary_label(&p->c->diag, d, "else without if");
    } else {
        d = diag_report(&p->c->diag, DIAG_E0101, t->span, "expected a statement, found %s", describe(p, t));
        diag_primary_label(&p->c->diag, d, "not a statement");
        if (tk_is_keyword(t->kind) && (kw_class(t->kind) == KC_CLAUSE || kw_class(t->kind) == KC_BINOP))
            diag_help(&p->c->diag, d, "`%s` is only valid as part of another statement", phrase(t->kind));
    }
    {
        Span span = t->span;
        skip_line(p);
        skip_orphan_lines(p);
        return error_stmt(p, span);
    }
}

/* ---- declarations ---------------------------------------------------------- */

/* IT'S SHOWTIME NEWLINE stmt* YOU HAVE BEEN TERMINATED */
static void parse_main(Parser *p) {
    Token open = advance(p);
    Decl *decl = ast_new_decl(&p->c->arena, DECL_MAIN, open.span);
    FuncDecl *f = &decl->func;
    BlockFrame frame;
    Span last = open.span;

    f->name.name = NULL;
    f->name.span = open.span;
    f->open_span = open.span;
    f->body.span = open.span;
    vec_push(&p->c->arena, p->m->decls, decl);

    if (peek_kind(p) == TK_I_NEED_YOUR_CLOTHES_YOUR_BOOTS_AND_YOUR_MOTORCYCLE ||
        peek_kind(p) == TK_GIVE_THESE_PEOPLE_AIR) {
        /* not legacy, but 2.0 main headers start like this (§4.6) */
        Diagnostic *d = diag_report(&p->c->diag, DIAG_E0199, peek(p)->span,
                                    "main parameters and return types are not supported yet in this milestone");
        diag_primary_label(&p->c->diag, d, "not supported yet");
        skip_line(p);
    } else {
        expect_eol(p, "`IT'S SHOWTIME`");
    }

    frame.opener = TK_ITS_SHOWTIME;
    frame.span = open.span;
    frame.closer = TK_YOU_HAVE_BEEN_TERMINATED;
    vec_push(&p->c->arena, p->blocks, frame);

    for (;;) {
        const Token *t;
        TokenKind k;
        skip_newlines(p);
        if (diag_should_stop(&p->c->diag)) break;
        t = peek(p);
        k = t->kind;
        if (k == TK_YOU_HAVE_BEEN_TERMINATED) {
            Token close = advance(p);
            f->close_span = close.span;
            last = close.span;
            expect_eol(p, "`YOU HAVE BEEN TERMINATED`");
            break;
        }
        if (k == TK_EOF || is_toplevel_opener(k)) {
            report_unclosed(p, &frame, t);
            break;
        }
        if (is_block_closer(k) || k == TK_ENOUGH_TALK) {
            LineCol lc = line_col(p, open.span);
            Diagnostic *d = diag_report(&p->c->diag, DIAG_E0104, t->span,
                                        "`%s` cannot close `IT'S SHOWTIME` (opened at %u:%u): expected `%s`",
                                        phrase(k), (unsigned)lc.line, (unsigned)lc.col,
                                        phrase(TK_YOU_HAVE_BEEN_TERMINATED));
            diag_primary_label(&p->c->diag, d, "mismatched closer");
            diag_label(&p->c->diag, d, open.span, "block opened here");
            diag_fixit(&p->c->diag, d, t->span, phrase(TK_YOU_HAVE_BEEN_TERMINATED));
            if (k == TK_HASTA_LA_VISTA_BABY) {
                /* a function-level closer: the user meant to end main here */
                Token close = advance(p);
                f->close_span = close.span;
                last = close.span;
                skip_line(p);
                break;
            }
            skip_line(p);
            continue;
        }
        {
            Stmt *s = parse_stmt(p);
            if (s) {
                vec_push(&p->c->arena, f->body.stmts, s);
                last = span_join(last, s->span);
            }
        }
    }
    (void)vec_pop(p->blocks);
    f->body.span = span_join(open.span, last);
    decl->span = f->body.span;
}

AstModule *parse_module(Compiler *c, const SourceFile *src) {
    Parser p;
    bool saw_anything = false;
    memset(&p, 0, sizeof p);
    p.c = c;
    p.src = src;
    p.m = ARENA_NEW(&c->arena, AstModule);
    p.m->src = src;
    lexer_init(&p.lx, c, src);

    for (;;) {
        const Token *t;
        TokenKind k;
        skip_newlines(&p);
        if (diag_should_stop(&c->diag)) break;
        t = peek(&p);
        k = t->kind;
        if (k == TK_EOF) break;
        saw_anything = true;
        if (k == TK_ITS_SHOWTIME) {
            parse_main(&p);
        } else if (k == TK_LISTEN_TO_ME_VERY_CAREFULLY) {
            unsupported_construct(&p, "methods");
        } else if (k == TK_ERROR) {
            skip_line(&p);
        } else if (is_block_closer(k) || k == TK_ENOUGH_TALK) {
            Diagnostic *d = diag_report(&c->diag, DIAG_E0104, t->span, "`%s` does not close any open block",
                                        phrase(k));
            diag_primary_label(&c->diag, d, "no matching opener");
            skip_line(&p);
        } else if (unsupported_what(k) || k == TK_TALK_TO_THE_HAND) {
            Diagnostic *d = diag_report(&c->diag, DIAG_E0105, t->span,
                                        "`%s` outside of `IT'S SHOWTIME` or a method", phrase(k));
            diag_primary_label(&c->diag, d, "statement outside of a block");
            diag_help(&c->diag, d, "statements go between `IT'S SHOWTIME` and `YOU HAVE BEEN TERMINATED`");
            skip_construct(&p);
        } else {
            Diagnostic *d = diag_report(&c->diag, DIAG_E0101, t->span,
                                        "expected `IT'S SHOWTIME` or `LISTEN TO ME VERY CAREFULLY`, found %s",
                                        describe(&p, t));
            diag_primary_label(&c->diag, d, "unexpected here");
            skip_line(&p);
        }
    }

    if (!saw_anything && !diag_has_errors(&c->diag)) {
        Diagnostic *d = diag_report(&c->diag, DIAG_E0108, eof_span(&p),
                                    "empty program: expected `IT'S SHOWTIME` or `LISTEN TO ME VERY CAREFULLY`");
        diag_help(&c->diag, d, "a minimal program is `IT'S SHOWTIME` followed by `YOU HAVE BEEN TERMINATED`");
    }
    return p.m;
}
