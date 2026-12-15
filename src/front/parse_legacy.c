/* parse_legacy.c - the ArnoldC 1.x statement shapes (§3.2, §4.1, §4.4).
 *
 *   atom        INT | '-'INT | name | @NO PROBLEMO | @I LIED
 *   chain       GET TO THE CHOPPER x / HERE IS MY INVITATION a /
 *               (<op> b)* / ENOUGH TALK
 *   call        [GET YOUR ASS TO MARS r /] DO IT NOW
 *                 ( callee atom*              legacy atom list
 *                 | callee '(' args ')'       parenthesised (default dialect)
 *                 | / I WANT TO ASK YOU ... IMMEDIATELY )   read-int
 *
 * M5 (default dialect): `DO IT NOW` followed by a postfix call of any
 * operand (`DO IT NOW ops[i](a)`, `DO IT NOW s.cb(x)`, `DO IT NOW (f)(x)`,
 * `DO IT NOW f(1)(2)`), which must end in a call (E0101); E0109 under
 * --std=t1. M6: `DO IT NOW q.f a b` / `DO IT NOW q.f` (a qualified name
 * with legacy atoms) is E0609 with the `DO IT NOW q.f(a, b)` fix-it.
 *
 * M3 (default dialect): a float literal (and `-1.5`) is an atom too, like a
 * character literal (E0109 under --std=t1).
 *
 * M2 (default dialect): the chain's operands are legacy slots
 * (parse_legacy_slot: a full expression, a lone literal keeping the 1.x
 * literal rules), a step operator may be any infix operator phrase or symbol
 * (W0407 when a step's operand mixes operators without parentheses), and
 * the arguments of `DO IT NOW f(...)` are full expressions. Under --std=t1
 * every operand is an atom and every ArnoldC 2 form is E0109, so 1.x
 * programs parse exactly as in M1.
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

/* E0008 for a legacy literal outside i32 (the M1 rule). */
static bool legacy_range_ok(Parser *p, Span span, uint64_t magnitude, bool negative) {
    uint64_t max = negative ? (uint64_t)2147483648u : (uint64_t)2147483647u;
    if (magnitude > max) {
        Diagnostic *d = diag_report(&p->c->diag, DIAG_E0008, span,
                                    "integer literal %s%llu is out of range for `int` (32-bit)", negative ? "-" : "",
                                    (unsigned long long)magnitude);
        diag_primary_label(&p->c->diag, d, "does not fit in -2147483648 ... 2147483647");
        return false;
    }
    return true;
}

static IntLitForm int_form(const Token *t) {
    if (t->radix == 16) return INTLIT_HEX;
    if (t->radix == 2) return INTLIT_BIN;
    return INTLIT_DEC;
}

/* An ArnoldC 2 integer spelling (0x.., 0b.., `_` separators): E0109 under
 * --std=t1. */
static bool int_is_t2_form(Parser *p, const Token *t) {
    size_t len;
    const char *text = span_text(p->src, t->span, &len);
    return (t->radix != 0 && t->radix != 10) || memchr(text, '_', len) != NULL;
}

Expr *parse_int_literal(Parser *p, bool negative, Span minus_span) {
    Token it = p_advance(p);
    Span span = negative ? span_join(minus_span, it.span) : it.span;
    bool legacy = !int_is_t2_form(p, &it);
    Expr *e;
    if (legacy && !legacy_range_ok(p, span, it.v.i, negative)) return NULL;
    e = ast_new_expr(&p->c->arena, EXPR_INT, span);
    e->int_lit.magnitude = it.v.i;
    e->int_lit.negative = negative;
    e->int_lit.form = int_form(&it);
    if (legacy) {
        e->int_lit.legacy = true;
        e->int_lit.value = negative ? -(int64_t)it.v.i : (int64_t)it.v.i;
    }
    return e;
}

/* A plain decimal literal spelt as 1.x spelt it: digits, or `-` directly
 * followed by digits (the only forms 1.x had; `0xFF`, `0b1`, `1_000` and a
 * folded `GET DOWN 5` / `- 5` are ArnoldC 2 literals wherever they appear,
 * so W0005 and the --std=t1 truncation never apply to them). */
static bool literal_is_1x_form(Parser *p, const Expr *e) {
    size_t len;
    const char *text = span_text(p->src, e->span, &len);
    if (e->int_lit.form != INTLIT_DEC || memchr(text, '_', len) != NULL) return false;
    if (e->int_lit.negative) return len >= 2 && text[0] == '-' && text[1] >= '0' && text[1] <= '9';
    return true;
}

bool p_finish_legacy_literal(Parser *p, Expr *e) {
    if (!e || e->kind != EXPR_INT || e->parens != 0 || !literal_is_1x_form(p, e)) return true;
    if (!legacy_range_ok(p, e->span, e->int_lit.magnitude, e->int_lit.negative)) return false;
    e->int_lit.legacy = true;
    e->int_lit.value = e->int_lit.negative ? -(int64_t)e->int_lit.magnitude : (int64_t)e->int_lit.magnitude;
    return true;
}

Expr *p_name_expr(Parser *p, const Token *t) {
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

Expr *p_bool_expr(Parser *p, const Token *t) {
    Expr *e = ast_new_expr(&p->c->arena, EXPR_BOOL, t->span);
    e->bool_lit.value = t->kind == TK_AT_NO_PROBLEMO;
    return e;
}

/* The ArnoldC 2 form of an operand token, for E0109 under --std=t1 (NULL if
 * the token is not one). */
static const char *t2_operand_form(Parser *p, const Token *t) {
    switch (t->kind) {
    case TK_INT: return int_is_t2_form(p, t) ? "this integer literal form (hexadecimal, binary or `_`)" : NULL;
    case TK_CHAR: return "a character literal";
    case TK_FLOAT: return "a floating-point literal";
    case TK_INTRINSIC: return "an intrinsic";
    case TK_LPAREN: return "a parenthesised expression";
    case TK_MINUS: return "an expression (`-` that is not part of a negative number)";
    case TK_IF_IT_BLEEDS: return "the ternary `IF IT BLEEDS`";
    case TK_IM_A_COP_YOU_IDIOT: return "the cast `I'M A COP YOU IDIOT`";
    /* M4 */
    case TK_LBRACE: return "a brace literal (`{1, 2, 3}`)";
    case TK_AT_PLAIN_ZERO: return "`@PLAIN ZERO`";
    case TK_PUMPING_IRON: return "the size of a type (`PUMPING IRON`)";
    case TK_REMEMBER_IT_FOR_YOU_WHOLESALE: return "heap allocation (`REMEMBER IT FOR YOU WHOLESALE`)";
    default: break;
    }
    if (op_prefix(t->kind)) return arena_printf(&p->c->arena, "the prefix operator `%s`", p_spelling(t->kind));
    return NULL;
}

Expr *parse_atom(Parser *p, const char *context, Span ctx_span) {
    const Token *t = p_peek(p);
    DiagEngine *e = &p->c->diag;
    Diagnostic *d;
    if (!p->dialect.new_syntax) {
        const Token *lit = t;
        const char *form;
        if (t->kind == TK_MINUS && (t->flags & TF_DIGIT_AFTER) &&
            (p_peek_at(p, 1)->kind == TK_INT || p_peek_at(p, 1)->kind == TK_FLOAT))
            lit = p_peek_at(p, 1); /* a negative literal: only its spelling can be ArnoldC 2 */
        form = t2_operand_form(p, lit);
        if (form) {
            p_t1_reject(p, lit->span, form);
            return NULL;
        }
        t = p_peek(p);
    }
    switch (t->kind) {
    case TK_INT:
        return parse_int_literal(p, false, span_none());
    case TK_MINUS:
        if ((t->flags & TF_DIGIT_AFTER) && p_peek_at(p, 1)->kind == TK_INT) {
            Token minus = p_advance(p);
            p_fmt_role(p, &minus, FR_NEG_LITERAL);
            return parse_int_literal(p, true, minus.span);
        }
        if ((t->flags & TF_DIGIT_AFTER) && p_peek_at(p, 1)->kind == TK_FLOAT) { /* M3, default dialect */
            Token minus = p_advance(p), ft = p_advance(p);
            p_fmt_role(p, &minus, FR_NEG_LITERAL);
            return p_float_expr(p, &ft, true, minus.span);
        }
        break;
    case TK_FLOAT: { /* M3: an ArnoldC 2 literal (default dialect; E0109 above under t1) */
        Token ft = p_advance(p);
        return p_float_expr(p, &ft, false, span_none());
    }
    case TK_IDENT:
    case TK_BULLSHIT:
    case TK_CHILL: {
        Token tok = p_advance(p);
        return p_name_expr(p, &tok);
    }
    case TK_AT_NO_PROBLEMO:
    case TK_AT_I_LIED: {
        Token tok = p_advance(p);
        return p_bool_expr(p, &tok);
    }
    case TK_AT_PLAIN_ZERO: { /* M4, default dialect (E0109 above under t1) */
        Token tok = p_advance(p);
        return ast_new_expr(&p->c->arena, EXPR_ZERO, tok.span);
    }
    case TK_CHAR: {
        Token tok = p_advance(p);
        Expr *c = ast_new_expr(&p->c->arena, EXPR_INT, tok.span);
        c->int_lit.magnitude = tok.v.i;
        c->int_lit.form = INTLIT_CHAR;
        return c;
    }
    case TK_ERROR:
        return NULL; /* reported by the lexer */
    default:
        break;
    }
    switch (t->kind) {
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

/* A chain step operator: a 1.x operator phrase; in the default dialect any
 * infix operator, phrase or symbol (the ArnoldC 2 ones are E0109 under
 * --std=t1, reported by the caller). */
static bool is_legacy_chain_op(TokenKind k) {
    const KeywordInfo *ki = keyword_info(k);
    return ki && ki->cls == KC_BINOP && ki->since == SINCE_T1 && binop_from_token(k) != BIN_NONE;
}

/* A line that is a single atom (the legacy test's `@I LIED` where
 * `HERE IS MY INVITATION @I LIED` was meant). */
static bool line_is_one_atom(Parser *p) {
    TokenKind k0 = p_kind(p), k1 = p_peek_at(p, 1)->kind;
    if (k0 == TK_MINUS && (p_peek(p)->flags & TF_DIGIT_AFTER) && k1 == TK_INT)
        return p_kind_at_eol(p_peek_at(p, 2)->kind);
    return (k0 == TK_INT || k0 == TK_IDENT || k0 == TK_AT_NO_PROBLEMO || k0 == TK_AT_I_LIED) && p_kind_at_eol(k1);
}

/* The value of the chain before its next step, as source text: the first
 * operand, then `(acc OP x)` for every step so far, shortened like any
 * quoted expression (p_span_str_short); "the value so far" when long. */
static const char *chain_acc_text(Parser *p, const Expr *chain) {
    const Expr *init = chain->chain.init;
    const char *acc;
    size_t i;
    if (!init || init->kind == EXPR_ERROR) return "the value so far";
    acc = p_span_str_short(p, p_outer_span(init));
    if (init->parens == 0 && (init->kind == EXPR_BINARY || init->kind == EXPR_TERNARY))
        acc = arena_printf(&p->c->arena, "(%s)", acc);
    for (i = 0; i < vec_len(chain->chain.steps); i++) {
        const ChainStep *st = &chain->chain.steps[i];
        const char *x = p_span_str_short(p, p_outer_span(st->operand));
        if (st->operand->parens == 0 && (st->operand->kind == EXPR_BINARY || st->operand->kind == EXPR_TERNARY))
            x = arena_printf(&p->c->arena, "(%s)", x);
        acc = arena_printf(&p->c->arena, "(%s %s %s)", acc, p_span_str(p, st->op_span), x);
        if (strlen(acc) > P_SHORT_TEXT) return "the value so far";
    }
    return acc;
}

/* W0407: a step whose operand mixes operators without parentheses applies
 * the step operator to the whole operand (`YOU'RE FIRED c GET UP 1` is
 * acc * (c + 1)), which is not what a chain reader expects. The message
 * shows that grouping with the accumulator written out (the chain's value
 * before this step, not the target's old value). */
static void check_step_mix(Parser *p, const Expr *chain, const Token *op, const Expr *operand) {
    DiagEngine *e = &p->c->diag;
    Diagnostic *d;
    Span os;
    if (operand->parens != 0 || (operand->kind != EXPR_BINARY && operand->kind != EXPR_TERNARY)) return;
    if (!diag_will_report(e, DIAG_W0407)) return;
    os = p_outer_span(operand);
    d = diag_report(e, DIAG_W0407, os, "this chain step computes `%s %s (%s)`: the step applies to the whole operand",
                    chain_acc_text(p, chain), p_span_str(p, op->span), p_span_str_short(p, os));
    diag_primary_label(e, d, "operand with its own operators");
    diag_label(e, d, op->span, "applied to all of it");
    diag_help(e, d, "add parentheses to show the grouping, or put each operator on its own chain line");
    diag_fixit(e, d, span_make(os.file, os.lo, os.lo), "(");
    diag_fixit(e, d, span_make(os.file, os.hi, os.hi), ")");
}

static Stmt *chain_body(Parser *p, const Token *kw, Stmt *s) {
    DiagEngine *e = &p->c->diag;
    const Expr *target = s->assign.target;
    const char *name = target->kind == EXPR_NAME && target->parens == 0
                           ? target->name.name
                           : p_span_str_short(p, p_outer_span(target)); /* M4: any lvalue */
    Expr *chain, *init;
    const Token *t;
    Token inv;
    Span last;

    s->assign.form = ASSIGN_CHAIN;
    if (!p_expect_eol(p, "the variable name")) {
        p_skip_chain_rest(p);
        return p_error_stmt(p, s->span);
    }
    p_skip_newlines(p); /* `SHUT UP` comment lines */

    /* HERE IS MY INVITATION operand */
    p_try_phrase_typo(p);
    t = p_peek(p);
    if (t->kind != TK_HERE_IS_MY_INVITATION) {
        if (!already_reported_tok(t)) {
            Span at = t->kind == TK_EOF ? p_after(p_outer_span(target)) : t->span;
            Diagnostic *d = diag_report(e, DIAG_E0101, at,
                                        "expected `HERE IS MY INVITATION` on the line after `GET TO THE CHOPPER %s`, "
                                        "found %s",
                                        name, p_describe(p, t));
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
    init = parse_legacy_slot(p, "after `HERE IS MY INVITATION`", inv.span);
    if (!init) {
        init = p_error_expr(p, inv.span);
        p_skip_line(p);
    } else {
        chain->span = span_join(inv.span, p_outer_span(init));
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
            Token end;
            if (p->fmt_bias > 0) p->fmt_bias--; /* M8 fmt: ENOUGH TALK at the opener's depth */
            end = p_advance(p);
            s->assign.end_span = end.span;
            p_expect_eol(p, "`ENOUGH TALK`");
            break;
        }
        if (op_infix(k)) {
            Token op = p_advance(p);
            ChainStep step;
            Arena *a = &p->c->arena;
            Expr *operand;
            if (!p->dialect.new_syntax && !is_legacy_chain_op(op.kind)) {
                p_t1_reject(p, op.span,
                            arena_printf(a, "the chain operator `%s`", p_spelling(op.kind)));
                p_skip_line(p);
                continue;
            }
            p_fmt_role(p, &op, FR_CHAIN_OP);
            p_symbol_warning(p, &op, binop_phrase(binop_from_token(op.kind)));
            operand = parse_legacy_slot(p, arena_printf(a, "after `%s`", p_spelling(op.kind)), op.span);
            if (!operand) {
                p_skip_line(p);
                continue;
            }
            if (p->dialect.new_syntax) check_step_mix(p, chain, &op, operand);
            step.op = binop_from_token(op.kind);
            step.op_span = op.span;
            step.operand = operand;
            step.span = span_join(op.span, p_outer_span(operand));
            vec_push(a, chain->chain.steps, step);
            last = step.span;
            p_expect_eol(p, "the chain operand");
            continue;
        }
        if (p_try_phrase_typo(p)) continue;
        t = p_peek(p); /* the token buffer may have been rebuilt */
        if (p_starts_construct(k)) {
            p_report_unclosed(p, kw->kind, kw->span, TK_ENOUGH_TALK, t);
            break;
        }
        p_unknown_line(p, "an operator phrase (`GET UP`, `GET DOWN`, `YOU'RE FIRED`, ...) or `ENOUGH TALK`");
        p_skip_line(p);
    }
    chain->span = span_join(chain->span, last);
    return s;
}

/* M8 fmt: the chain's lines are one level under GET TO THE CHOPPER (fmt_bias;
 * restored on every path). */
Stmt *parse_chain_body(Parser *p, const Token *kw, Stmt *s) {
    unsigned saved = p->fmt_bias;
    Stmt *r;
    p->fmt_bias = saved + 1;
    r = chain_body(p, kw, s);
    p->fmt_bias = saved;
    return r;
}

/* ---- DO IT NOW ----------------------------------------------------------------------- */

/* Re-split the phrase token at the cursor into identifiers (pushed back in
 * front). Returns false if a word cannot be an identifier (E0011 reported
 * by lex_resplit; the phrase is consumed). A `SHUT UP` token swallowed the
 * rest of its line as comment text: the lexer rescans from just after UP,
 * so `DO IT NOW f SHUT UP x` passes SHUT, UP and x. */
static bool resplit_here(Parser *p, Span **resplit_spans) {
    Token tok = p_advance(p);
    p_fmt_role(p, &tok, FR_RESPLIT);
    size_t n, i;
    Token *toks = lex_resplit(p->c, &tok, &n);
    for (i = 0; i < n; i++)
        if (toks[i].kind == TK_ERROR) return false;
    if (tok.kind == TK_SHUT_UP && tok.word_spans && tok.nwords >= 2)
        lexer_rescan_from(&p->lx, tok.word_spans[tok.nwords - 1].hi);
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
            a = p_name_expr(p, &tok);
            break;
        }
        case TK_AT_NO_PROBLEMO:
        case TK_AT_I_LIED: {
            Token tok = p_advance(p);
            a = p_bool_expr(p, &tok);
            break;
        }
        case TK_INT:
            if (!p->dialect.new_syntax && int_is_t2_form(p, t)) {
                p_t1_reject(p, t->span, "this integer literal form (hexadecimal, binary or `_`)");
                return false;
            }
            a = parse_int_literal(p, false, span_none());
            if (!a) return false;
            break;
        case TK_CHAR:
            /* an ArnoldC 2 literal (u8): an atom in the default dialect */
            if (!p->dialect.new_syntax) {
                p_t1_reject(p, t->span, "a character literal");
                return false;
            }
            a = parse_atom(p, "in the argument list", t->span);
            if (!a) return false;
            break;
        case TK_FLOAT: /* M3: an ArnoldC 2 literal, like a char literal */
            if (!p->dialect.new_syntax) {
                p_t1_reject(p, t->span, "a floating-point literal");
                return false;
            }
            a = parse_atom(p, "in the argument list", t->span);
            if (!a) return false;
            break;
        case TK_AT_PLAIN_ZERO: /* M4: an ArnoldC 2 @-literal, an atom like @NO PROBLEMO */
            if (!p->dialect.new_syntax) {
                p_t1_reject(p, t->span, "`@PLAIN ZERO`");
                return false;
            }
            a = parse_atom(p, "in the argument list", t->span);
            if (!a) return false;
            break;
        case TK_MINUS:
            if ((t->flags & TF_SPACE_BEFORE) && (t->flags & TF_DIGIT_AFTER) && p_peek_at(p, 1)->kind == TK_FLOAT &&
                p->dialect.new_syntax) {
                a = parse_atom(p, "in the argument list", t->span); /* `-1.5` */
                if (!a) return false;
                break;
            }
            if ((t->flags & TF_SPACE_BEFORE) && (t->flags & TF_DIGIT_AFTER) && p_peek_at(p, 1)->kind == TK_INT) {
                Token minus = p_advance(p);
                p_fmt_role(p, &minus, FR_ATOM_NEG);
                if (!p->dialect.new_syntax && int_is_t2_form(p, p_peek(p))) {
                    p_t1_reject(p, p_peek(p)->span, "this integer literal form (hexadecimal, binary or `_`)");
                    return false;
                }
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
                diag_help(e, d, "expressions as arguments need the parenthesised form `DO IT NOW f(...)`");
            return false;
        case TK_ERROR:
            return false; /* reported by the lexer */
        default:
            d = diag_report(e, DIAG_E0106, t->span,
                            "expected an argument (a number, a variable, @NO PROBLEMO or @I LIED), found %s",
                            p_describe(p, t));
            diag_primary_label(e, d, "not an argument");
            if (t->kind == TK_COMMA && p->dialect.paren_calls)
                diag_help(e, d, "legacy arguments are separated by spaces; with commas, use `DO IT NOW f(a, b)`");
            else if ((t->kind == TK_LBRACKET || t->kind == TK_DOT) && p->dialect.paren_calls)
                diag_help(e, d, "a legacy argument is a single atom; indexing and members need the parenthesised "
                                "form `DO IT NOW f(a[i])`");
            else if (t->kind == TK_STRING && p->dialect.paren_calls && p->dialect.new_syntax)
                diag_help(e, d, "string arguments need the parenthesised form `DO IT NOW f(\"text\")`");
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

/* One argument of `DO IT NOW f(...)`: a full expression (default dialect;
 * operands that cannot start one keep the M1 E0106; M4: a string literal
 * is a value, so it is an expression too), an atom under t1. */
static Expr *paren_arg(Parser *p, Span lp_span) {
    const Token *t = p_peek(p);
    Expr *a;
    if (!p->dialect.new_syntax || (!p_can_start_expr(t->kind) && !op_infix(t->kind) && t->kind != TK_STRING))
        return parse_atom(p, "in the argument list", lp_span);
    a = parse_expr(p, "in the argument list");
    return a->kind == EXPR_ERROR ? NULL : a;
}

/* DO IT NOW callee '(' [arg (',' arg)*] ')' (the cursor is at '('). */
static bool parse_paren_args(Parser *p, Expr *call) {
    DiagEngine *e = &p->c->diag;
    Token lp = p_advance(p);
    p_fmt_role(p, &lp, FR_CALL_PAREN);
    Diagnostic *d;
    if (p_kind(p) != TK_RPAREN) {
        for (;;) {
            const Token *t;
            Expr *a = paren_arg(p, lp.span);
            if (!a) return false;
            vec_push(&p->c->arena, call->call.args, a);
            t = p_peek(p);
            if (t->kind == TK_COMMA) {
                p_advance(p);
                continue;
            }
            if (t->kind == TK_RPAREN) break;
            if (already_reported_tok(t)) return false;
            if (!p->dialect.new_syntax && (p_is_operator(t->kind) || t->kind == TK_LPAREN)) {
                p_t1_reject(p, t->span, "an expression as a call argument");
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

/* M5: the `DO IT NOW <postfix>` form (parse_expr.h "M5 GRAMMAR"): `e` is
 * the whole postfix expression (EXPR_ERROR after a reported error), which
 * must end in a call. `dot` is the DO IT NOW token. */
static Stmt *finish_postfix_call(Parser *p, Stmt *s, Expr *e, const Token *dot) {
    DiagEngine *de = &p->c->diag;
    if (e->kind == EXPR_ERROR) {
        p_skip_line(p);
        return p_error_stmt(p, s->span);
    }
    if (e->kind != EXPR_CALL) {
        Diagnostic *d = diag_report(de, DIAG_E0101, p_outer_span(e), "`DO IT NOW` needs a call, but `%s` is not one",
                                    p_span_str_short(p, p_outer_span(e)));
        diag_primary_label(de, d, "not a call");
        diag_help(de, d, "a call ends with its argument list: `DO IT NOW %s(...)`",
                  p_span_str_short(p, p_outer_span(e)));
        p_skip_line(p);
        return p_error_stmt(p, s->span);
    }
    s->call.call = e;
    if (!s->call.target) s->span = span_join(dot->span, p_outer_span(e));
    if (!p_expect_eol(p, "the call")) return p_error_stmt(p, s->span);
    return s;
}

/* M6: the token of a legacy atom (for E0609's fix-it): a name, a literal,
 * an @-literal. */
static bool plain_atom_tok(TokenKind k) {
    return k == TK_IDENT || k == TK_BULLSHIT || k == TK_CHILL || k == TK_INT || k == TK_FLOAT || k == TK_CHAR ||
           k == TK_STRING || k == TK_AT_NO_PROBLEMO || k == TK_AT_I_LIED || k == TK_AT_PLAIN_ZERO;
}

/* M6: `DO IT NOW q.f a b` / `DO IT NOW q.f` (`qf` = the member `q.f`
 * already parsed; the cursor at the first atom or the end of the line):
 * E0609 at `q.f` with the help `DO IT NOW q.f(a, b)` - a fix-it when every
 * atom is a plain name or literal (`-1` included) - and the line skipped.
 * A legacy atom list takes a plain function name only (1.x had no `.`, so
 * no 1.x program changes); `q` may be a module qualifier or a record. */
static Stmt *qualified_atom_call(Parser *p, Stmt *s, const Expr *qf) {
    DiagEngine *e = &p->c->diag;
    const char *callee = p_span_str_short(p, p_outer_span(qf));
    StrBuf args;
    Span last = span_none();
    bool fixable = true;
    size_t n = 0;
    Diagnostic *d;
    strbuf_init(&args, &p->c->arena);
    while (!p_at_eol(p) && p_kind(p) != TK_SHUT_UP) {
        Token t = p_advance(p);
        Span sp = t.span;
        if (t.kind == TK_MINUS && (t.flags & TF_SPACE_BEFORE) && (t.flags & TF_DIGIT_AFTER) &&
            (p_kind(p) == TK_INT || p_kind(p) == TK_FLOAT)) {
            sp = span_join(t.span, p_advance(p).span); /* `-1` */
        } else if (t.kind == TK_IDENT && p_kind(p) == TK_DOT && !(p_peek(p)->flags & TF_SPACE_BEFORE) &&
                   p_peek_at(p, 1)->kind == TK_IDENT && !(p_peek_at(p, 1)->flags & TF_SPACE_BEFORE)) {
            /* `geo.N`, `a.b.c`: one argument, glued like `-1` */
            while (p_kind(p) == TK_DOT && !(p_peek(p)->flags & TF_SPACE_BEFORE) &&
                   p_peek_at(p, 1)->kind == TK_IDENT && !(p_peek_at(p, 1)->flags & TF_SPACE_BEFORE)) {
                (void)p_advance(p);
                sp = span_join(sp, p_advance(p).span);
            }
        } else if (!plain_atom_tok(t.kind)) {
            fixable = false;
        }
        if (n++) strbuf_puts(&args, ", ");
        strbuf_puts(&args, p_span_str(p, sp));
        last = sp;
    }
    d = diag_report(e, DIAG_E0609, p_outer_span(qf), "a legacy argument list cannot call `%s`", callee);
    diag_primary_label(e, d, "not a plain function name");
    diag_note(e, d, span_none(), "`DO IT NOW name a b` (arguments separated by spaces) takes a plain function name "
                                 "only; a qualified name `q.f` (or a member `s.f`) is called with parentheses");
    if (n > 0 && strbuf_cstr(&args)[0] != '\0' && args.len <= P_SHORT_TEXT)
        diag_help(e, d, "write `DO IT NOW %s(%s)`", callee, strbuf_cstr(&args));
    else
        diag_help(e, d, "write `DO IT NOW %s(%s)`", callee, n > 0 ? "a, b" : "");
    if (fixable) {
        Span qs = p_outer_span(qf);
        if (n == 0)
            diag_fixit(e, d, p_after(qs), "()");
        else
            diag_fixit(e, d, span_make(qs.file, qs.hi, last.hi), arena_printf(&p->c->arena, "(%s)", strbuf_cstr(&args)));
    }
    p_skip_line(p);
    return p_error_stmt(p, s->span);
}

/* M5 under --std=t1: a postfix call statement (`DO IT NOW (f)(x)`, `DO IT
 * NOW s.cb(x)`, `DO IT NOW f(1)(2)`) is E0109. */
static Stmt *reject_postfix_call(Parser *p, Stmt *s) {
    p_t1_reject(p, p_peek(p)->span, "a call of an expression (`DO IT NOW s.cb(x)`, `DO IT NOW (f)(x)`)");
    p_skip_line(p);
    return p_error_stmt(p, s->span);
}

static bool continues_postfix(TokenKind k) { return k == TK_LPAREN || k == TK_LBRACKET || k == TK_DOT; }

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
        const char *name;
        mars_span = m.span;
        /* M4: any lvalue (deref prefixes and postfix; a single name under
         * --std=t1, parse_expr.h "LVALUE GRAMMAR") */
        target = parse_lvalue_expr(p, m.kind, m.span);
        if (target->kind == EXPR_ERROR) {
            p_skip_line(p);
            return p_error_stmt(p, m.span);
        }
        name = target->kind == EXPR_NAME && target->parens == 0 ? target->name.name
                                                               : p_span_str_short(p, p_outer_span(target));
        stmt_span = span_join(m.span, p_outer_span(target));
        if (!p_expect_eol(p, "the variable name")) return p_error_stmt(p, stmt_span);
        p_skip_newlines(p); /* `SHUT UP` comment lines */
        p_try_phrase_typo(p);
        t = p_peek(p);
        if (t->kind != TK_DO_IT_NOW) {
            if (!already_reported_tok(t)) {
                d = diag_report(e, DIAG_E0101, t->kind == TK_EOF ? p_after(p_outer_span(target)) : t->span,
                                "expected `DO IT NOW` on the line after `GET YOUR ASS TO MARS %s`, found %s",
                                name, p_describe(p, t));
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
    if (p_at_eol(p)) { /* (a `SHUT UP` after the callee is re-split, as in 1.x) */
        p_expect_eol(p, "`DO IT NOW`");
        p_skip_newlines(p); /* `SHUT UP` comment lines */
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

    /* M5: `DO IT NOW (pick())(x)` */
    if (p_kind(p) == TK_LPAREN) {
        if (!p->dialect.new_syntax) return reject_postfix_call(p, s);
        return finish_postfix_call(p, s, p_postfix_stmt(p, NULL), &dot);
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
        callee = p_name_expr(p, &ct);
    }
    /* M5: `DO IT NOW ops[i](a, b)`, `DO IT NOW s.cb(x)` */
    if ((p_kind(p) == TK_LBRACKET || p_kind(p) == TK_DOT) && vec_len(resplit_spans) == 0) {
        Expr *pe;
        if (!p->dialect.new_syntax) return reject_postfix_call(p, s);
        pe = p_postfix_stmt(p, callee);
        /* M6: `DO IT NOW q.f a b` (E0609) */
        if (pe->kind == EXPR_MEMBER && pe->member.base == callee && pe->parens == 0) {
            if (!target) s->span = span_join(dot.span, pe->span);
            return qualified_atom_call(p, s, pe);
        }
        return finish_postfix_call(p, s, pe, &dot);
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
        if (continues_postfix(p_kind(p))) {
            /* M5: `DO IT NOW f(1)(2)`, `DO IT NOW make().run()` */
            if (!p->dialect.new_syntax) return reject_postfix_call(p, s);
            return finish_postfix_call(p, s, p_postfix_stmt(p, call), &dot);
        }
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
