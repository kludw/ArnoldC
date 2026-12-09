/* parse_legacy.c - the ArnoldC 1.x statement shapes (§3.2, §4.1, §4.4).
 *
 *   atom        INT | '-'INT | name | @NO PROBLEMO | @I LIED
 *   chain       GET TO THE CHOPPER x / HERE IS MY INVITATION a /
 *               (<op phrase> b)* / ENOUGH TALK
 *   call        [GET YOUR ASS TO MARS r /] DO IT NOW
 *                 ( callee atom*              legacy atom list
 *                 | callee '(' atoms ')'      parenthesised (default dialect)
 *                 | / I WANT TO ASK YOU ... IMMEDIATELY )   read-int
 *
 * Legacy atom lists re-split phrase tokens back into identifiers (1.x
 * parsed scannerlessly, so `DO IT NOW f GET UP` passed the variables GET
 * and UP). Each re-split phrase gets W0001, which suggests the
 * parenthesised call (the fix-it only in the default dialect, since
 * --std=t1 rejects that form with E0109). A `-` in an atom list is a
 * negative literal only when whitespace precedes it and a digit follows
 * (`DO IT NOW f a -1` passes two arguments, exactly as in 1.x).
 */
#include <string.h>

#include "compiler.h"
#include "front/parse_internal.h"
#include "util/vec.h"

/* ---- atoms ------------------------------------------------------------------------ */

Expr *parse_int_literal(Parser *p, bool negative, Span minus_span) {
    Token it = p_advance(p);
    Span span = negative ? span_join(minus_span, it.span) : it.span;
    uint64_t max = negative ? (uint64_t)2147483648u : (uint64_t)2147483647u;
    Expr *e;
    if (it.v.i > max) {
        Diagnostic *d = diag_report(&p->c->diag, DIAG_E0008, span,
                                    "integer literal %s%llu is out of range for `int` (32-bit)", negative ? "-" : "",
                                    (unsigned long long)it.v.i);
        diag_primary_label(&p->c->diag, d, "does not fit in -2147483648 ... 2147483647");
        return NULL;
    }
    e = ast_new_expr(&p->c->arena, EXPR_INT, span);
    e->int_lit.magnitude = it.v.i;
    e->int_lit.negative = negative;
    e->int_lit.value = negative ? -(int64_t)it.v.i : (int64_t)it.v.i;
    return e;
}

static Expr *name_expr(Parser *p, const Token *t) {
    Expr *e = ast_new_expr(&p->c->arena, EXPR_NAME, t->span);
    if (t->kind == TK_IDENT) {
        e->name.name = t->v.s;
    } else { /* a soft keyword used as a name */
        size_t len;
        const char *text = span_text(p->src, t->span, &len);
        e->name.name = compiler_intern(p->c, text, len);
    }
    e->name.span = t->span;
    return e;
}

static Expr *bool_expr(Parser *p, const Token *t) {
    Expr *e = ast_new_expr(&p->c->arena, EXPR_BOOL, t->span);
    e->bool_lit.value = t->kind == TK_AT_NO_PROBLEMO;
    return e;
}

Expr *parse_atom(Parser *p, const char *context, Span ctx_span) {
    const Token *t = p_peek(p);
    DiagEngine *e = &p->c->diag;
    Diagnostic *d;
    switch (t->kind) {
    case TK_INT:
        return parse_int_literal(p, false, span_none());
    case TK_MINUS:
        if ((t->flags & TF_DIGIT_AFTER) && p_peek_at(p, 1)->kind == TK_INT) {
            Token minus = p_advance(p);
            return parse_int_literal(p, true, minus.span);
        }
        p_unsupported(p, t->span, "expressions (`-` that is not part of a negative number)", "M2");
        return NULL;
    case TK_IDENT:
    case TK_BULLSHIT:
    case TK_CHILL: {
        Token tok = p_advance(p);
        return name_expr(p, &tok);
    }
    case TK_AT_NO_PROBLEMO:
    case TK_AT_I_LIED: {
        Token tok = p_advance(p);
        return bool_expr(p, &tok);
    }
    case TK_ERROR:
    case TK_CHAR:
        return NULL; /* reported by the lexer */
    case TK_LPAREN:
        p_unsupported(p, t->span, "parenthesised expressions", "M2");
        return NULL;
    case TK_GET_DOWN:
        p_unsupported(p, t->span, "prefix `GET DOWN` (negation)", "M2");
        return NULL;
    case TK_NEWLINE:
    case TK_EOF:
        d = diag_report(e, DIAG_E0106, p_after(ctx_span), "expected an operand %s, found end of line", context);
        diag_primary_label(e, d, "expected a number, a variable, @NO PROBLEMO or @I LIED");
        return NULL;
    case TK_STRING:
        d = diag_report(e, DIAG_E0106, t->span, "expected an operand %s, found a string literal", context);
        diag_primary_label(e, d, "not a number or variable");
        diag_help(e, d, "only `TALK TO THE HAND` takes a string");
        return NULL;
    default:
        d = diag_report(e, DIAG_E0106, t->span, "expected an operand %s, found %s", context, p_describe(p, t));
        diag_primary_label(e, d, "expected a number, a variable, @NO PROBLEMO or @I LIED");
        if (p_is_phrase(t->kind))
            diag_note(e, d, span_none(), "`%s` is an Arnold phrase; a variable name is a single word",
                      p_phrase(t->kind));
        return NULL;
    }
}

/* ---- GET TO THE CHOPPER chains ---------------------------------------------------- */

static bool is_chain_op(TokenKind k) {
    const KeywordInfo *ki = keyword_info(k);
    return ki && ki->cls == KC_BINOP && binop_from_token(k) != BIN_NONE;
}

/* A line that is a single atom (the legacy test's `@I LIED` where
 * `HERE IS MY INVITATION @I LIED` was meant). */
static bool line_is_one_atom(Parser *p) {
    TokenKind k0 = p_kind(p), k1 = p_peek_at(p, 1)->kind;
    if (k0 == TK_MINUS && (p_peek(p)->flags & TF_DIGIT_AFTER) && k1 == TK_INT)
        return p_kind_at_eol(p_peek_at(p, 2)->kind);
    return (k0 == TK_INT || k0 == TK_IDENT || k0 == TK_AT_NO_PROBLEMO || k0 == TK_AT_I_LIED) && p_kind_at_eol(k1);
}

Stmt *parse_chain_assign(Parser *p) {
    Token kw = p_advance(p);
    DiagEngine *e = &p->c->diag;
    Ident name;
    Stmt *s;
    Expr *target, *chain, *init;
    const Token *t;
    Token inv;
    Span last;

    if (!p_parse_name(p, kw.kind, kw.span, &name)) {
        p_skip_line(p);
        p_skip_chain_rest(p);
        return p_error_stmt(p, kw.span);
    }
    target = ast_new_expr(&p->c->arena, EXPR_NAME, name.span);
    target->name = name;
    s = ast_new_stmt(&p->c->arena, STMT_ASSIGN, span_join(kw.span, name.span));
    s->assign.form = ASSIGN_CHAIN;
    s->assign.target = target;

    t = p_peek(p);
    if (!p_kind_at_eol(t->kind)) {
        if (t->kind == TK_HERE_IS_MY_INVITATION) {
            p_unsupported(p, t->span, "one-line assignments (`GET TO THE CHOPPER x HERE IS MY INVITATION ...`)", "M2");
            p_skip_line(p);
        } else if (p_is_operator(t->kind)) {
            p_unsupported(p, t->span, "compound assignments (`GET TO THE CHOPPER x GET UP 1`)", "M2");
            p_skip_line(p);
        } else {
            p_expect_eol(p, "the variable name");
        }
        p_skip_chain_rest(p);
        return p_error_stmt(p, s->span);
    }
    if (t->kind == TK_NEWLINE) p_advance(p);

    /* HERE IS MY INVITATION atom */
    p_try_phrase_typo(p);
    t = p_peek(p);
    if (t->kind != TK_HERE_IS_MY_INVITATION) {
        if (!already_reported_tok(t)) {
            Span at = t->kind == TK_EOF ? p_after(name.span) : t->span;
            Diagnostic *d = diag_report(e, DIAG_E0101, at,
                                        "expected `HERE IS MY INVITATION` on the line after `GET TO THE CHOPPER %s`, "
                                        "found %s",
                                        name.name, p_describe(p, t));
            diag_primary_label(e, d, "expected the chain's first operand here");
            diag_label(e, d, s->span, "chain started here");
            if (line_is_one_atom(p)) {
                diag_help(e, d, "the first operand is written `HERE IS MY INVITATION <value>`");
                diag_fixit(e, d, span_make(t->span.file, t->span.lo, t->span.lo), "HERE IS MY INVITATION ");
            }
        }
        p_skip_chain_rest(p);
        return p_error_stmt(p, s->span);
    }
    inv = p_advance(p);
    chain = ast_new_expr(&p->c->arena, EXPR_CHAIN, inv.span);
    init = parse_atom(p, "after `HERE IS MY INVITATION`", inv.span);
    if (!init) {
        init = p_error_expr(p, inv.span);
        p_skip_line(p);
    } else {
        chain->span = span_join(inv.span, init->span);
        p_expect_eol(p, "the chain operand");
    }
    chain->chain.init = init;
    s->assign.value = chain;
    last = chain->span;

    /* steps, then ENOUGH TALK */
    for (;;) {
        TokenKind k;
        p_skip_newlines(p);
        if (diag_should_stop(e)) break;
        t = p_peek(p);
        k = t->kind;
        if (k == TK_ENOUGH_TALK) {
            Token end = p_advance(p);
            s->assign.end_span = end.span;
            p_expect_eol(p, "`ENOUGH TALK`");
            break;
        }
        if (is_chain_op(k)) {
            Token op = p_advance(p);
            ChainStep step;
            Arena *a = &p->c->arena;
            Expr *operand = parse_atom(p, arena_printf(a, "after `%s`", p_phrase(op.kind)), op.span);
            if (!operand) {
                p_skip_line(p);
                continue;
            }
            step.op = binop_from_token(op.kind);
            step.op_span = op.span;
            step.operand = operand;
            step.span = span_join(op.span, operand->span);
            vec_push(a, chain->chain.steps, step);
            last = step.span;
            p_expect_eol(p, "the chain operand");
            continue;
        }
        if (k >= TK_PLUS && k <= TK_OROR) {
            p_unsupported(p, t->span, "symbol operators", "M2");
            p_skip_line(p);
            continue;
        }
        if (p_try_phrase_typo(p)) continue;
        if (p_starts_construct(k)) {
            p_report_unclosed(p, kw.kind, kw.span, TK_ENOUGH_TALK, t);
            break;
        }
        p_unknown_line(p, "an operator phrase (`GET UP`, `GET DOWN`, `YOU'RE FIRED`, ...) or `ENOUGH TALK`");
        p_skip_line(p);
    }
    chain->span = span_join(chain->span, last);
    return s;
}

/* ---- DO IT NOW ----------------------------------------------------------------------- */

/* Re-split the phrase token at the cursor into identifiers (pushed back in
 * front). Returns false if a word cannot be an identifier (E0011 reported
 * by lex_resplit; the phrase is consumed). */
static bool resplit_here(Parser *p, Span **resplit_spans) {
    Token tok = p_advance(p);
    size_t n, i;
    Token *toks = lex_resplit(p->c, &tok, &n);
    for (i = 0; i < n; i++)
        if (toks[i].kind == TK_ERROR) return false;
    lexer_push_front(&p->lx, toks, n);
    vec_push(&p->c->arena, *resplit_spans, tok.span);
    return true;
}

bool parse_atom_list(Parser *p, Expr ***args, Span **resplit_spans) {
    DiagEngine *e = &p->c->diag;
    for (;;) {
        const Token *t = p_peek(p);
        Diagnostic *d;
        Expr *a;
        if (p_kind_at_eol(t->kind)) return true;
        if (p_is_phrase(t->kind)) {
            if (!resplit_here(p, resplit_spans)) return false;
            continue;
        }
        switch (t->kind) {
        case TK_IDENT:
        case TK_BULLSHIT:
        case TK_CHILL: {
            Token tok = p_advance(p);
            a = name_expr(p, &tok);
            break;
        }
        case TK_AT_NO_PROBLEMO:
        case TK_AT_I_LIED: {
            Token tok = p_advance(p);
            a = bool_expr(p, &tok);
            break;
        }
        case TK_INT:
            a = parse_int_literal(p, false, span_none());
            if (!a) return false;
            break;
        case TK_MINUS:
            if ((t->flags & TF_SPACE_BEFORE) && (t->flags & TF_DIGIT_AFTER) && p_peek_at(p, 1)->kind == TK_INT) {
                Token minus = p_advance(p);
                a = parse_int_literal(p, true, minus.span);
                if (!a) return false;
                break;
            }
            d = diag_report(e, DIAG_E0106, t->span, "unexpected `-` in a legacy argument list");
            diag_primary_label(e, d, "not a negative number");
            diag_note(e, d, span_none(),
                      "arguments are separated by spaces; a negative number is written `-1`, with a space "
                      "before the `-` and the digits right after it");
            if (p->dialect.paren_calls)
                diag_help(e, d, "expressions as arguments need the parenthesised form `DO IT NOW f(...)` (from M2)");
            return false;
        case TK_ERROR:
        case TK_CHAR:
            return false; /* reported by the lexer */
        default:
            d = diag_report(e, DIAG_E0106, t->span,
                            "expected an argument (a number, a variable, @NO PROBLEMO or @I LIED), found %s",
                            p_describe(p, t));
            diag_primary_label(e, d, "not an argument");
            if (t->kind == TK_COMMA && p->dialect.paren_calls)
                diag_help(e, d, "legacy arguments are separated by spaces; with commas, use `DO IT NOW f(a, b)`");
            return false;
        }
        vec_push(&p->c->arena, *args, a);
    }
}

/* Re-split phrases labelled on one W0001 (the rest are counted in a note). */
#define RESPLIT_MAX_LABELS 4

/* ONE W0001 per legacy call, whatever the number of re-split phrases, so a
 * line of n phrases costs O(n) diagnostics output (not one warning, and one
 * copy of the whole line and fix-it, per phrase). The primary span is the
 * first re-split phrase, the next few get secondary labels. The help and
 * the `DO IT NOW f(a, b)` fix-it are added by sema (check_expr.c), which
 * knows whether the parenthesised form would find the method: it uses
 * lexical lookup, so a variable named like the callee would turn the
 * fix-it into E0208. */
static void report_resplits(Parser *p, Expr *call, const Span *spans) {
    DiagEngine *e = &p->c->diag;
    size_t i, n = vec_len(spans);
    size_t len;
    const char *text = span_text(p->src, spans[0], &len);
    Diagnostic *d;
    if (n == 1) {
        d = diag_report(e, DIAG_W0001, spans[0], "phrase `%.*s` re-split into identifiers in a legacy argument list",
                        (int)len, text);
    } else {
        d = diag_report(e, DIAG_W0001, spans[0],
                        "%zu phrases re-split into identifiers in a legacy argument list (first: `%.*s`)", n,
                        (int)len, text);
    }
    diag_primary_label(e, d, "read as separate names, as in ArnoldC 1.x");
    for (i = 1; i < n && i < RESPLIT_MAX_LABELS; i++) diag_label(e, d, spans[i], "re-split too");
    if (n > RESPLIT_MAX_LABELS)
        diag_note(e, d, span_none(), "and %zu more re-split phrase%s on this line", n - RESPLIT_MAX_LABELS,
                  n - RESPLIT_MAX_LABELS == 1 ? "" : "s");
    call->call.resplit_diag = d;
}

/* DO IT NOW callee '(' [atom (',' atom)*] ')' (the cursor is at '('). */
static bool parse_paren_args(Parser *p, Expr *call) {
    DiagEngine *e = &p->c->diag;
    Token lp = p_advance(p);
    Diagnostic *d;
    if (p_kind(p) != TK_RPAREN) {
        for (;;) {
            const Token *t;
            Expr *a = parse_atom(p, "in the argument list", lp.span);
            if (!a) return false;
            vec_push(&p->c->arena, call->call.args, a);
            t = p_peek(p);
            if (t->kind == TK_COMMA) {
                p_advance(p);
                continue;
            }
            if (t->kind == TK_RPAREN) break;
            if (already_reported_tok(t)) return false;
            if (p_is_operator(t->kind) || t->kind == TK_LPAREN) {
                p_unsupported(p, t->span, "expressions as call arguments", "M2");
                return false;
            }
            d = diag_report(e, DIAG_E0101, p_kind_at_eol(t->kind) ? p_after(a->span) : t->span,
                            "expected `,` or `)` in the argument list, found %s", p_describe(p, t));
            diag_primary_label(e, d, "expected `,` or `)`");
            diag_label(e, d, lp.span, "`(` opened here");
            return false;
        }
    }
    call->call.args_span = span_join(lp.span, p_advance(p).span);
    return true;
}

Stmt *parse_call_stmt(Parser *p) {
    DiagEngine *e = &p->c->diag;
    Arena *a = &p->c->arena;
    Expr *target = NULL;
    Span mars_span = span_none();
    Span stmt_span = span_none();
    Token dot;
    Stmt *s;
    Expr *call, *callee;
    Span *resplit_spans = NULL;
    const Token *t;
    Diagnostic *d;

    memset(&dot, 0, sizeof dot);
    if (p_kind(p) == TK_GET_YOUR_ASS_TO_MARS) {
        Token m = p_advance(p);
        Ident name;
        mars_span = m.span;
        if (!p_parse_name(p, m.kind, m.span, &name)) {
            p_skip_line(p);
            return p_error_stmt(p, m.span);
        }
        target = ast_new_expr(a, EXPR_NAME, name.span);
        target->name = name;
        stmt_span = span_join(m.span, name.span);
        if (!p_expect_eol(p, "the variable name")) return p_error_stmt(p, stmt_span);
        p_try_phrase_typo(p);
        t = p_peek(p);
        if (t->kind != TK_DO_IT_NOW) {
            if (!already_reported_tok(t)) {
                d = diag_report(e, DIAG_E0101, t->kind == TK_EOF ? p_after(name.span) : t->span,
                                "expected `DO IT NOW` on the line after `GET YOUR ASS TO MARS %s`, found %s",
                                name.name, p_describe(p, t));
                diag_primary_label(e, d, "expected a call here");
                diag_label(e, d, stmt_span, "the result of the call on the next line goes here");
            }
            return p_error_stmt(p, stmt_span);
        }
        dot = p_advance(p);
    } else {
        dot = p_advance(p);
        stmt_span = dot.span;
    }
    s = ast_new_stmt(a, STMT_CALL, stmt_span);
    s->call.target = target;
    s->call.mars_span = mars_span;

    /* DO IT NOW / I WANT TO ASK YOU ... IMMEDIATELY */
    if (p_at_eol(p)) {
        p_expect_eol(p, "`DO IT NOW`");
        p_try_phrase_typo(p);
        t = p_peek(p);
        if (t->kind == TK_I_WANT_TO_ASK_YOU_A_BUNCH_OF_QUESTIONS_AND_I_WANT_TO_HAVE_THEM_ANSWERED_IMMEDIATELY) {
            Token r = p_advance(p);
            s->call.call = ast_new_expr(a, EXPR_READ_INT, r.span);
            if (!p_expect_eol(p, "the read-int phrase")) return p_error_stmt(p, s->span);
            return s;
        }
        d = diag_report(e, DIAG_E0107, p_after(dot.span), "expected a method name after `DO IT NOW`");
        diag_primary_label(e, d, "expected a method name here");
        diag_note(e, d, span_none(),
                  "a `DO IT NOW` line on its own reads a number only when the next line is `I WANT TO ASK YOU A "
                  "BUNCH OF QUESTIONS AND I WANT TO HAVE THEM ANSWERED IMMEDIATELY`");
        return p_error_stmt(p, s->span);
    }

    /* callee */
    t = p_peek(p);
    if (p_is_phrase(t->kind)) {
        if (!resplit_here(p, &resplit_spans)) {
            p_skip_line(p);
            return p_error_stmt(p, s->span);
        }
        t = p_peek(p);
    }
    if (t->kind != TK_IDENT && t->kind != TK_BULLSHIT && t->kind != TK_CHILL) {
        if (!already_reported_tok(t)) {
            d = diag_report(e, DIAG_E0107, t->span, "expected a method name after `DO IT NOW`, found %s",
                            p_describe(p, t));
            diag_primary_label(e, d, "not a method name");
        }
        p_skip_line(p);
        return p_error_stmt(p, s->span);
    }
    {
        Token ct = p_advance(p);
        callee = name_expr(p, &ct);
    }
    call = ast_new_expr(a, EXPR_CALL, callee->span);
    call->call.callee = callee;
    s->call.call = call;
    if (!target) s->span = span_join(dot.span, callee->span);

    if (p_kind(p) == TK_LPAREN && vec_len(resplit_spans) == 0) {
        call->call.form = CALL_PAREN;
        if (!parse_paren_args(p, call)) {
            p_skip_line(p);
            return p_error_stmt(p, s->span);
        }
        call->span = span_join(callee->span, call->call.args_span);
        if (!target) s->span = span_join(s->span, call->span);
        if (!p->dialect.paren_calls) {
            d = diag_report(e, DIAG_E0109, call->span,
                            "the parenthesised call `DO IT NOW %s(...)` is not part of ArnoldC 1.x (--std=t1)",
                            callee->name.name);
            diag_primary_label(e, d, "not available under --std=t1");
            diag_help(e, d, "separate the arguments with spaces: `DO IT NOW %s a b`", callee->name.name);
        }
        if (!p_expect_eol(p, "the call")) return p_error_stmt(p, s->span);
        return s;
    }

    call->call.form = CALL_LEGACY;
    if (!parse_atom_list(p, &call->call.args, &resplit_spans)) {
        p_skip_line(p);
        return p_error_stmt(p, s->span);
    }
    if (vec_len(call->call.args) > 0) {
        call->call.args_span = span_join(call->call.args[0]->span, vec_last(call->call.args)->span);
        call->span = span_join(callee->span, call->call.args_span);
    } else {
        call->call.args_span = p_after(callee->span);
    }
    if (!target) s->span = span_join(s->span, call->span);
    call->call.resplit = vec_len(resplit_spans) > 0;
    if (call->call.resplit) report_resplits(p, call, resplit_spans);
    p_expect_eol(p, "the call");
    return s;
}
