/* parse_expr.c - the Pratt expression parser (§4.4; grammar in parse_expr.h).
 *
 * Binding powers come from the operator table (operators.def through
 * operators.h: op_infix / op_prefix / op_left_bp / op_right_bp); this file
 * has no precedence table of its own. The loop is the classic one:
 *
 *     lhs = nud(min_bp)
 *     while (op = op_infix(peek)) and op_left_bp(op) >= min_bp:
 *         advance; rhs = pratt(op_right_bp(op)); lhs = binary(op, lhs, rhs)
 *
 * nud handles literals, names, parentheses, prefix operators (with unary
 * minus folded into an integer literal: `-2147483648` is one literal), the
 * ternary IF IT BLEEDS ... WE CAN KILL IT ... BULLSHIT ... (its else branch
 * at the lowest binding power, so it extends to the end of the enclosing
 * expression), the delimited cast I'M A COP YOU IDIOT(T, e) and the
 * intrinsics @min(T) / @max(T). M3: float literals (a unary minus folds
 * into them as into integers), calls `f(a, b)` at postfix precedence
 * (postfix / call_expr), and the TWO WEEKS header words: while
 * Parser.for_header is set an IDENT FROM / UNTIL / BY / IN in operand
 * position outside every bracket opened in the header is a name when what
 * follows it can follow an operand, else E0117 (header_word_is_name,
 * header_word_error), and phrase-typo recovery is off there.
 *
 * Operator guidance is reported here as soon as a node is built, and only
 * for UNparenthesised operands (Expr.parens == 0): E0402 chained
 * comparisons, E0405 bitwise mixed with a comparison (with a parenthesising
 * fix-it), W0406 && mixed with ||, E0408 an unparenthesised ternary operand
 * (fix-it), E0403 an operator phrase in a role it does not have, and W0413
 * (-Wsymbols, off by default) for a C symbol operator.
 *
 * M5: calls of any postfix operand, composite literals `T{...}` (after an
 * unparenthesised name directly followed by `{` on the same line) with
 * positional or named elements (brace_expr, E0128), member words after `.`
 * that may be the first word of a phrase (p_member_word), the intrinsics
 * from keywords.def's INTRINSIC table (@align_of, @offset_of with a field
 * path; @packed / @align in an expression E0127), and the postfix entry
 * point of the `DO IT NOW <postfix>` statement (p_postfix_stmt).
 *
 * Errors: every failure is reported once and returns an EXPR_ERROR node
 * (never NULL); the caller then skips the rest of the line.
 */
#include <string.h>

#include "compiler.h"
#include "front/parse_internal.h"
#include "util/vec.h"

/* The milestone this parser implements; operator rows and intrinsics above
 * it are E0199 (operators.def, keywords.def; M4 implements prefix `&` /
 * SARAH CONNOR and `*` / OPEN YOUR MIND, so no operator row is above it
 * today; M6 the variadic and build-configuration intrinsics; M9 the last
 * attributes, @inline and @noreturn, so no intrinsic is above it either). */
#define PARSER_MILESTONE 9

/* ---- small helpers ----------------------------------------------------------------- */

const char *p_spelling(TokenKind k) {
    const KeywordInfo *ki = keyword_info(k);
    switch (k) {
    case TK_PLUS: return "+";
    case TK_MINUS: return "-";
    case TK_STAR: return "*";
    case TK_SLASH: return "/";
    case TK_PERCENT: return "%";
    case TK_AMP: return "&";
    case TK_PIPE: return "|";
    case TK_CARET: return "^";
    case TK_TILDE: return "~";
    case TK_BANG: return "!";
    case TK_EQEQ: return "==";
    case TK_NE: return "!=";
    case TK_LT: return "<";
    case TK_LE: return "<=";
    case TK_GT: return ">";
    case TK_GE: return ">=";
    case TK_SHL: return "<<";
    case TK_SHR: return ">>";
    case TK_ANDAND: return "&&";
    case TK_OROR: return "||";
    case TK_LPAREN: return "(";
    case TK_RPAREN: return ")";
    case TK_COMMA: return ",";
    case TK_LBRACKET: return "[";
    case TK_RBRACKET: return "]";
    case TK_LBRACE: return "{";
    case TK_RBRACE: return "}";
    case TK_DOT: return ".";
    case TK_COLON: return ":";
    default: break;
    }
    return ki ? ki->phrase : token_kind_name(k);
}

const char *p_span_str(Parser *p, Span s) {
    if (s.file != p->src->id || s.hi < s.lo) return "";
    return span_one_line(&p->c->arena, p->src, s);
}

const char *p_span_str_short(Parser *p, Span s) {
    size_t len, keep = (P_SHORT_TEXT - 5u) / 2u;
    const char *text;
    if (s.file != p->src->id || s.hi < s.lo) return "";
    text = span_one_line(&p->c->arena, p->src, s);
    len = strlen(text);
    if (len <= P_SHORT_TEXT) return text;
    return arena_printf(&p->c->arena, "%.*s ... %.*s", (int)keep, text, (int)keep, text + len - keep);
}

bool p_can_start_expr(TokenKind k) {
    switch (k) {
    case TK_INT:
    case TK_FLOAT:
    case TK_CHAR:
    case TK_STRING:
    case TK_IDENT:
    case TK_BULLSHIT:
    case TK_CHILL:
    case TK_AT_NO_PROBLEMO:
    case TK_AT_I_LIED:
    case TK_LPAREN:
    case TK_IF_IT_BLEEDS:
    case TK_IM_A_COP_YOU_IDIOT:
    case TK_INTRINSIC:
    /* M4 */
    case TK_LBRACE:
    case TK_AT_PLAIN_ZERO:
    case TK_PUMPING_IRON:
    case TK_REMEMBER_IT_FOR_YOU_WHOLESALE:
        return true;
    default:
        return op_prefix(k) != NULL;
    }
}

static Expr *error_expr(Parser *p, Span span) { return ast_new_expr(&p->c->arena, EXPR_ERROR, span); }

/* "after `GET UP`" for an operand context given as a token kind, or the
 * caller's text. */
static const char *ctx_text(Parser *p, const char *ctx, TokenKind ctx_tok) {
    if (ctx) return ctx;
    if (ctx_tok == TK_NONE) return "here";
    return arena_printf(&p->c->arena, "after `%s`", p_spelling(ctx_tok));
}

static Span at_or_after(Parser *p, const Token *t) {
    return p_kind_at_eol(t->kind) ? p_after(p->last_span) : t->span;
}

/* W0413 (-Wsymbols, off by default): a C symbol where the Arnold phrase
 * `phrase` could be written. The fix-it adds a blank on each side of the
 * phrase that does not already have one (`a-1` becomes `a GET DOWN 1`). */
void p_symbol_warning(Parser *p, const Token *t, TokenKind phrase) {
    DiagEngine *e = &p->c->diag;
    Diagnostic *d;
    const char *text = p->src->text;
    bool space_before, space_after;
    if (p->trace && !tk_is_keyword(t->kind) && phrase != TK_NONE && t->span.file == p->src->id) {
        /* M8: the phrase `arnoldc fmt --arnold` writes for this symbol */
        FmtTok ft;
        ft.lo = t->span.lo;
        ft.role = FR_NONE;
        ft.phrase = (uint16_t)phrase;
        vec_push(&p->c->arena, p->trace->toks, ft);
    }
    if (tk_is_keyword(t->kind) || phrase == TK_NONE || !diag_is_enabled(e, DIAG_W0413)) return;
    d = diag_report(e, DIAG_W0413, t->span, "C symbol `%s` used instead of its Arnold phrase `%s`",
                    p_spelling(t->kind), p_spelling(phrase));
    if (!d) return;
    diag_primary_label(e, d, "say `%s`", p_spelling(phrase));
    diag_help(e, d, "`arnoldc fmt --arnold` rewrites every symbol operator as its phrase");
    space_before = t->span.lo == 0 || text[t->span.lo - 1] == ' ' || text[t->span.lo - 1] == '\t' ||
                   text[t->span.lo - 1] == '\n';
    space_after = t->span.hi >= p->src->len || text[t->span.hi] == ' ' || text[t->span.hi] == '\t' ||
                  text[t->span.hi] == '\n' || text[t->span.hi] == '\r';
    diag_fixit(e, d, t->span,
               arena_printf(&p->c->arena, "%s%s%s", space_before ? "" : " ", p_spelling(phrase),
                            space_after ? "" : " "));
}

/* E0112 at the current token (or right after the previous one at end of
 * line). Nothing is consumed. */
static Expr *expected_expr(Parser *p, const char *ctx, TokenKind ctx_tok) {
    const Token *t = p_peek(p);
    DiagEngine *e = &p->c->diag;
    Diagnostic *d;
    Span at = at_or_after(p, t);
    if (already_reported_tok(t)) return error_expr(p, t->span);
    d = diag_report(e, DIAG_E0112, at, "expected an expression %s, found %s", ctx_text(p, ctx, ctx_tok),
                    p_describe(p, t));
    diag_primary_label(e, d, "expected a value here");
    if (tk_is_keyword(t->kind)) {
        const KeywordInfo *ki = keyword_info(t->kind);
        if (ki->cls == KC_TYPE)
            diag_note(e, d, span_none(), "`%s` is a type (`%s`), not a value", ki->phrase, ki->doc);
        else if (ki->cls == KC_TYPEOP)
            diag_note(e, d, span_none(), "`%s` belongs to a type (it stands for `%s`), not a value", ki->phrase,
                      ki->doc);
        else if (t->kind == TK_WE_CAN_KILL_IT)
            diag_note(e, d, span_none(), "`WE CAN KILL IT` belongs to a ternary: `IF IT BLEEDS c WE CAN KILL IT a "
                                         "BULLSHIT b`");
        else if (!keyword_is_soft(t->kind) && ki->cls != KC_ATLIT)
            diag_note(e, d, span_none(), "`%s` is an Arnold phrase, not a value", ki->phrase);
    }
    return error_expr(p, at);
}

/* E0199 for syntax of a later milestone, at `span`. */
static Expr *later(Parser *p, Span span, const char *what, const char *milestone) {
    p_unsupported(p, span, what, milestone);
    return error_expr(p, span);
}

/* ---- literals and names --------------------------------------------------------------- */

static IntLitForm form_of(const Token *t) {
    if (t->radix == 16) return INTLIT_HEX;
    if (t->radix == 2) return INTLIT_BIN;
    return INTLIT_DEC;
}

/* A (non-legacy) integer literal; '-' folded in when `negative`. */
static Expr *int_expr(Parser *p, const Token *it, bool negative, Span minus_span) {
    Span span = negative ? span_join(minus_span, it->span) : it->span;
    Expr *e = ast_new_expr(&p->c->arena, EXPR_INT, span);
    e->int_lit.magnitude = it->v.i;
    e->int_lit.negative = negative;
    e->int_lit.form = form_of(it);
    return e;
}

Expr *p_float_expr(Parser *p, const Token *ft, bool negative, Span minus_span) {
    Span span = negative ? span_join(minus_span, ft->span) : ft->span;
    Expr *e = ast_new_expr(&p->c->arena, EXPR_FLOAT, span);
    e->float_lit.value = negative ? -ft->v.f : ft->v.f;
    e->float_lit.value_f32 = negative ? -ft->f32 : ft->f32;
    e->float_lit.negative = negative;
    return e;
}

bool p_ident_is(const Token *t, const char *word) {
    return t->kind == TK_IDENT && t->v.s && strcmp(t->v.s, word) == 0;
}

bool p_is_header_word(const Token *t) {
    return p_ident_is(t, "FROM") || p_ident_is(t, "UNTIL") || p_ident_is(t, "BY") || p_ident_is(t, "IN");
}

/* In a TWO WEEKS header, outside every bracket opened inside it? */
static bool at_header_level(const Parser *p) { return p->for_header && p->hdr_brackets == 0; }

static Expr *char_expr(Parser *p, const Token *ct) {
    Expr *e = ast_new_expr(&p->c->arena, EXPR_INT, ct->span);
    e->int_lit.magnitude = ct->v.i;
    e->int_lit.form = INTLIT_CHAR;
    return e;
}

/* STRING+ : adjacent literals are concatenated (§4.1). */
static Expr *string_expr(Parser *p) {
    Token first = p_advance(p);
    Expr *e = ast_new_expr(&p->c->arena, EXPR_STRING, first.span);
    if (p_kind(p) != TK_STRING) {
        e->str_lit.bytes = first.v.s;
        e->str_lit.len = first.v.s ? intern_len(first.v.s) : 0;
        return e;
    }
    {
        StrBuf sb;
        strbuf_init(&sb, &p->c->arena);
        if (first.v.s) strbuf_append(&sb, first.v.s, intern_len(first.v.s));
        while (p_kind(p) == TK_STRING) {
            Token next = p_advance(p);
            if (next.v.s) strbuf_append(&sb, next.v.s, intern_len(next.v.s));
            e->span = span_join(e->span, next.span);
        }
        e->str_lit.bytes = compiler_intern(p->c, sb.data ? sb.data : "", sb.len);
        e->str_lit.len = sb.len;
    }
    return e;
}

/* ---- the Pratt core ------------------------------------------------------------------- */

/* MAX_EXPR_DEPTH: parse_internal.h (M5: shared with parse_type.c). */

/* `depth` receives the height of the returned tree (a leaf is 1): pratt is
 * declared with postfix / call_expr below. */

static unsigned max2(unsigned a, unsigned b) { return a > b ? a : b; }

/* E0111 once per expression statement; returns the error node. */
static Expr *too_deep(Parser *p, Span at) {
    if (!p->expr_too_deep) {
        DiagEngine *de = &p->c->diag;
        Diagnostic *d = diag_report(de, DIAG_E0111, at, "expression nested too deeply (more than %u levels)",
                                    (unsigned)MAX_EXPR_DEPTH);
        diag_primary_label(de, d, "nested too deeply here");
        diag_help(de, d, "split the expression with intermediate variables");
        p->expr_too_deep = true;
    }
    return error_expr(p, at);
}

Expr *p_too_deep(Parser *p, Span at) { return too_deep(p, at); }

/* E0111 at the binary operator `op` that made the tree too tall: an
 * unparenthesised chain `a + b + c ...` is a tree as tall as it is long
 * (every later pass walks it), so more than MAX_EXPR_DEPTH operators in a
 * row are too deep even with no parenthesis at all (M8 exit audit: the
 * message said "nested" and underlined the whole multi-kilobyte chain). */
static Expr *too_deep_chain(Parser *p, Span op, Span whole) {
    if (!p->expr_too_deep) {
        DiagEngine *de = &p->c->diag;
        Diagnostic *d = diag_report(de, DIAG_E0111, op, "expression nested too deeply (more than %u levels)",
                                    (unsigned)MAX_EXPR_DEPTH);
        diag_primary_label(de, d, "level %u starts here", (unsigned)MAX_EXPR_DEPTH + 1);
        diag_note(de, d, span_none(),
                  "every operator of an unparenthesised chain such as `a + b + c` nests its left side one level "
                  "deeper");
        diag_help(de, d, "split the expression with intermediate variables, or group the chain: `(a + b) + (c + d)`");
        p->expr_too_deep = true;
    }
    return error_expr(p, whole);
}

/* M5: the same limit reached at a `fn(` parameter list of a type. */
void p_type_too_deep(Parser *p, Span at) {
    if (!p->expr_too_deep) {
        DiagEngine *de = &p->c->diag;
        Diagnostic *d = diag_report(de, DIAG_E0111, at, "type nested too deeply (more than %u levels of `fn(` "
                                    "parameter lists and expressions)",
                                    (unsigned)MAX_EXPR_DEPTH);
        diag_primary_label(de, d, "nested too deeply here");
        diag_help(de, d, "name an inner function type with a typedef: `IF I'M NOT ME THEN WHO THE HELL AM I F: "
                         "fn(i32) i32`");
        p->expr_too_deep = true;
    }
}

static bool is_unparen_binary(const Expr *e) { return e->kind == EXPR_BINARY && e->parens == 0; }

static bool is_comparison(const Expr *e) {
    OpClass k;
    if (!is_unparen_binary(e)) return false;
    k = binop_class(e->binary.op);
    return k == OPC_REL || k == OPC_EQ;
}

/* Text of [lo, hi) of the source, shortened for a message. */
static const char *text_between(Parser *p, uint32_t lo, uint32_t hi) {
    return p_span_str_short(p, span_make(p->src->id, lo, hi));
}

/* The phrase of a binary node as written (phrase or symbol). */
static const char *op_written(Parser *p, const Expr *e) { return p_span_str_short(p, e->binary.op_span); }

/* Insert "(" before `s` and ")" after it. */
static void fixit_parens(Parser *p, Diagnostic *d, Span s) {
    diag_fixit(&p->c->diag, d, span_make(s.file, s.lo, s.lo), "(");
    diag_fixit(&p->c->diag, d, span_make(s.file, s.hi, s.hi), ")");
}

/* The operator checks below run on every binary node the parser builds, so
 * on malformed input they may fire at many nodes of one long line: each one
 * asks the engine first (nothing is built for a suppressed diagnostic, e.g.
 * past --error-limit) and quotes source text through p_span_str_short, so
 * the cost per reported diagnostic is bounded. */

/* E0402: a comparison whose (unparenthesised) operand is a comparison. */
static void check_chained_comparison(Parser *p, const Expr *e) {
    DiagEngine *de = &p->c->diag;
    const Expr *l = e->binary.lhs, *r = e->binary.rhs;
    const Expr *inner = is_comparison(l) ? l : is_comparison(r) ? r : NULL;
    Diagnostic *d;
    Span all = p_outer_span(e);
    if (!inner || !diag_will_report(de, DIAG_E0402)) return;
    d = diag_report(de, DIAG_E0402, e->binary.op_span, "comparisons cannot be chained: `%s`",
                    p_span_str_short(p, all));
    diag_primary_label(de, d, "this compares the result of another comparison");
    diag_label(de, d, inner->binary.op_span, "the other comparison");
    if (inner == l) {
        /* (x A y) B z: x A y KNOCK KNOCK y B z */
        const Expr *y = inner->binary.rhs;
        diag_help(de, d, "to test both, join two comparisons: `%s KNOCK KNOCK %s %s %s`",
                  p_span_str_short(p, p_outer_span(l)), p_span_str_short(p, p_outer_span(y)), op_written(p, e),
                  p_span_str_short(p, p_outer_span(r)));
    } else {
        /* x A (y B z): x A y KNOCK KNOCK y B z */
        const Expr *y = inner->binary.lhs;
        diag_help(de, d, "to test both, join two comparisons: `%s %s %s KNOCK KNOCK %s`",
                  p_span_str_short(p, p_outer_span(l)), op_written(p, e), p_span_str_short(p, p_outer_span(y)),
                  p_span_str_short(p, p_outer_span(r)));
    }
    diag_note(de, d, span_none(), "to compare the result of a comparison, parenthesise it");
}

/* E0405: a bitwise operator with an unparenthesised comparison operand. */
static void check_bitwise_comparison(Parser *p, const Expr *e) {
    DiagEngine *de = &p->c->diag;
    const Expr *l = e->binary.lhs, *r = e->binary.rhs;
    Diagnostic *d;
    Span all = p_outer_span(e);
    Span meant;
    const char *meant_text, *c_text;
    const Expr *cmp;
    bool lc = is_comparison(l), rc = is_comparison(r);
    if ((!lc && !rc) || !diag_will_report(de, DIAG_E0405)) return;
    if (lc && rc) {
        /* (x == y) & (z == w): C's grouping is the only sensible one; the
         * fix makes it explicit */
        c_text = arena_printf(&p->c->arena, "(%s) %s (%s)", p_span_str_short(p, p_outer_span(l)), op_written(p, e),
                              p_span_str_short(p, p_outer_span(r)));
        d = diag_report(de, DIAG_E0405, e->binary.op_span,
                        "bitwise `%s` mixed with the comparisons `%s` and `%s` without parentheses", op_written(p, e),
                        op_written(p, l), op_written(p, r));
        diag_primary_label(de, d, "bitwise operator");
        diag_label(de, d, l->binary.op_span, "comparison");
        diag_label(de, d, r->binary.op_span, "comparison");
        diag_note(de, d, span_none(), "C's precedence groups this as `%s`", c_text);
        diag_help(de, d, "parenthesise both comparisons: `%s`", c_text);
        fixit_parens(p, d, p_outer_span(l));
        fixit_parens(p, d, p_outer_span(r));
        return;
    }
    if (rc) {
        /* L & (x == y), meant (L & x) == y */
        cmp = r;
        meant = span_join(p_outer_span(l), p_outer_span(r->binary.lhs));
        c_text = arena_printf(&p->c->arena, "%s(%s)", text_between(p, all.lo, p_outer_span(r).lo),
                              p_span_str_short(p, p_outer_span(r)));
    } else {
        /* (x == y) & R, meant x == (y & R) */
        cmp = l;
        meant = span_join(p_outer_span(l->binary.rhs), p_outer_span(r));
        c_text = arena_printf(&p->c->arena, "(%s)%s", p_span_str_short(p, p_outer_span(l)),
                              text_between(p, p_outer_span(l).hi, all.hi));
    }
    meant_text = arena_printf(&p->c->arena, "%s(%s)%s", text_between(p, all.lo, meant.lo), p_span_str_short(p, meant),
                              text_between(p, meant.hi, all.hi));
    d = diag_report(de, DIAG_E0405, e->binary.op_span,
                    "bitwise `%s` mixed with the comparison `%s` without parentheses", op_written(p, e),
                    op_written(p, cmp));
    diag_primary_label(de, d, "bitwise operator");
    diag_label(de, d, cmp->binary.op_span, "comparison");
    diag_note(de, d, span_none(), "C's precedence groups this as `%s`, which is rarely what was meant", c_text);
    diag_help(de, d, "add parentheses: `%s` (or `%s` if C's grouping is intended)", meant_text, c_text);
    fixit_parens(p, d, meant);
}

/* W0406: && and || mixed without parentheses. */
static void check_logical_mix(Parser *p, const Expr *e) {
    DiagEngine *de = &p->c->diag;
    BinOp other = e->binary.op == BIN_LAND ? BIN_LOR : BIN_LAND;
    const Expr *l = e->binary.lhs, *r = e->binary.rhs;
    const Expr *inner = (is_unparen_binary(l) && l->binary.op == other)   ? l
                        : (is_unparen_binary(r) && r->binary.op == other) ? r
                                                                          : NULL;
    const Expr *and_part;
    Diagnostic *d;
    if (!inner || !diag_will_report(de, DIAG_W0406)) return;
    and_part = e->binary.op == BIN_LAND ? e : inner;
    d = diag_report(de, DIAG_W0406, inner->binary.op_span,
                    "`%s` and `%s` mixed without parentheses", op_written(p, inner), op_written(p, e));
    diag_primary_label(de, d, "this binds more tightly");
    diag_label(de, d, e->binary.op_span, "than this");
    diag_help(de, d, "add parentheses to make the grouping explicit: `(%s)`",
              p_span_str_short(p, p_outer_span(and_part)));
    fixit_parens(p, d, p_outer_span(and_part));
}

static Expr *binary_expr(Parser *p, const OpInfo *op, Span op_span, Expr *lhs, Expr *rhs) {
    Expr *e = ast_new_expr(&p->c->arena, EXPR_BINARY, span_join(p_outer_span(lhs), p_outer_span(rhs)));
    OpClass k = binop_class(op->bin);
    e->binary.op = op->bin;
    e->binary.op_span = op_span;
    e->binary.lhs = lhs;
    e->binary.rhs = rhs;
    if (k == OPC_REL || k == OPC_EQ)
        check_chained_comparison(p, e);
    else if (k == OPC_BITWISE)
        check_bitwise_comparison(p, e);
    else if (k == OPC_LOGICAL)
        check_logical_mix(p, e);
    return e;
}

static Expr *pratt(Parser *p, unsigned min_bp, const char *ctx, TokenKind ctx_tok, unsigned *depth);

/* M3: may the header word in operand position (the current token) be a
 * name? It is one wherever what follows it can follow a complete operand
 * (parse_expr.h "TWO WEEKS HEADER"): the end of the line, an infix
 * operator, `(` (a call), a closing bracket or `,`, the ternary's WE CAN
 * KILL IT / BULLSHIT, or the next header word. Followed by anything that
 * starts an operand instead (`FROM UNTIL 3`), neither reading parses: the
 * value before the header word is missing (E0117). */
static bool header_word_is_name(Parser *p) {
    const Token *nx = p_peek_at(p, 1);
    if (p_kind_at_eol(nx->kind) || op_infix(nx->kind) || p_is_header_word(nx)) return true;
    switch (nx->kind) {
    case TK_LPAREN:
    case TK_RPAREN:
    case TK_COMMA:
    case TK_WE_CAN_KILL_IT:
    case TK_BULLSHIT:
    case TK_SHUT_UP:
        return true;
    default:
        return !p_can_start_expr(nx->kind);
    }
}

/* E0117 (M3): a TWO WEEKS header word in operand position that cannot be a
 * name (header_word_is_name): the value in front of it is missing. The word
 * is not consumed (the statement parser skips the line). */
static Expr *header_word_error(Parser *p, const char *ctx, TokenKind ctx_tok) {
    const Token *t = p_peek(p);
    DiagEngine *de = &p->c->diag;
    const char *w = t->v.s;
    Diagnostic *d = diag_report(de, DIAG_E0117, t->span, "expected an expression %s, found the header word `%s`",
                                ctx_text(p, ctx, ctx_tok), w);
    diag_primary_label(de, d, "`%s` starts the next part of the header here", w);
    diag_help(de, d, "write the missing value before `%s`: `TWO WEEKS i FROM a UNTIL b BY s`", w);
    diag_note(de, d, span_none(),
              "in a `TWO WEEKS` header FROM, UNTIL, BY and IN separate the parts of the loop; where only a value "
              "can follow (`FROM UNTIL UNTIL 10`, `UNTIL BY`, `UNTIL BY(3)`) they are ordinary names, and "
              "`(%s)` is always the variable named %s",
              w, w);
    return error_expr(p, t->span);
}

/* The fix-it of a "expected `,` or <closer>" error at `t` after the element
 * `last`: insert the closer only where the construct visibly ends (end of
 * line, the next physical line, or a closing bracket of another kind);
 * insert `,` when `comma_ok` and `t` starts another element (`{1 2}`);
 * otherwise (`a[1, 0]`) nothing - inserting either would make it worse. */
static void closer_fixit(Parser *p, Diagnostic *d, const Token *t, const Expr *last, const char *closer,
                         bool comma_ok) {
    if (!last || !closer) return;
    if (p_kind_at_eol(t->kind) || (t->flags & TF_NL_BEFORE) || t->kind == TK_RPAREN || t->kind == TK_RBRACKET ||
        t->kind == TK_RBRACE)
        diag_fixit(&p->c->diag, d, p_after(p_outer_span(last)), closer);
    else if (comma_ok && (p_can_start_expr(t->kind) || t->kind == TK_STRING))
        diag_fixit(&p->c->diag, d, p_after(p_outer_span(last)), ",");
}

/* The callee of a call as source text for messages: the name, or (M5) the
 * callee expression as written. */
static const char *callee_text(Parser *p, const Expr *callee) {
    if (callee->kind == EXPR_NAME && callee->parens == 0) return callee->name.name;
    return p_span_str_short(p, p_outer_span(callee));
}

/* callee '(' [expr (',' expr)*] ')' (M3: callee a name; M5: any postfix
 * operand): EXPR_CALL CALL_PAREN. The cursor is at '('; NEWLINE is
 * suppressed inside the arguments by the lexer. *depth holds the callee's
 * height on entry and the call's on return. */
static Expr *call_expr(Parser *p, Expr *callee, unsigned *depth) {
    Token lp = p_advance(p), rp;
    p_fmt_role(p, &lp, FR_CALL_PAREN);
    DiagEngine *de = &p->c->diag;
    Expr *e = ast_new_expr(&p->c->arena, EXPR_CALL, p_outer_span(callee));
    unsigned dmax = 0;
    e->call.form = CALL_PAREN;
    e->call.callee = callee;
    p->hdr_brackets++;
    if (p_kind(p) != TK_RPAREN) {
        for (;;) {
            unsigned da = 0;
            const Token *t;
            Expr *a = pratt(p, OP_LOWEST_BP, "in the argument list", TK_NONE, &da);
            if (a->kind == EXPR_ERROR) {
                p->hdr_brackets--;
                return a;
            }
            vec_push(&p->c->arena, e->call.args, a);
            dmax = max2(dmax, da);
            t = p_peek(p);
            if (t->kind == TK_COMMA) {
                p_advance(p);
                continue;
            }
            if (t->kind == TK_RPAREN) break;
            t = p_peek_bracket_recover(p);
            if (!already_reported_tok(t)) {
                LineCol lc = p_line_col(p, lp.span);
                Diagnostic *d = diag_report(de, DIAG_E0113, at_or_after(p, t),
                                            "expected `,` or `)` in the argument list of `%s` (opened at %u:%u), "
                                            "found %s",
                                            callee_text(p, callee), (unsigned)lc.line, (unsigned)lc.col,
                                            p_describe(p, t));
                diag_primary_label(de, d, "expected `,` or `)`");
                diag_label(de, d, lp.span, "`(` opened here");
                closer_fixit(p, d, t, a, ")", true);
            }
            p->hdr_brackets--;
            return error_expr(p, lp.span);
        }
    }
    rp = p_advance(p);
    p->hdr_brackets--;
    e->call.args_span = span_join(lp.span, rp.span);
    e->span = span_join(p_outer_span(callee), rp.span);
    *depth = 1 + max2(*depth, dmax);
    return e;
}

/* E0122 for a missing closing bracket `want` of the construct opened by
 * `open` (an index / slice `[`, a brace literal `{`); `last` is the last
 * complete part before the cursor (fix-it anchor, may be NULL). Nothing is
 * consumed. */
static Expr *missing_closer(Parser *p, const Token *open, const char *want, const char *what, const Expr *last,
                            const char *fix, bool comma_ok) {
    DiagEngine *de = &p->c->diag;
    const Token *t = p_peek_bracket_recover(p);
    if (!already_reported_tok(t)) {
        LineCol lc = p_line_col(p, open->span);
        Diagnostic *d = diag_report(de, DIAG_E0122, at_or_after(p, t), "expected %s in the %s opened at %u:%u, found %s",
                                    want, what, (unsigned)lc.line, (unsigned)lc.col, p_describe(p, t));
        diag_primary_label(de, d, "expected %s", want);
        diag_label(de, d, open->span, "`%s` opened here", p_spelling(open->kind));
        closer_fixit(p, d, t, last, fix, comma_ok);
    }
    return error_expr(p, open->span);
}

/* M4: '[' expr ']' (EXPR_INDEX) or '[' [expr] ':' [expr] ']' (EXPR_SLICE)
 * after `base` (the cursor is at '['; NEWLINE is suppressed inside). *depth
 * holds base's height on entry and the result's on return. */
static Expr *index_or_slice(Parser *p, Expr *base, unsigned *depth) {
    Token lb = p_advance(p), rb, colon;
    Expr *lo = NULL, *hi = NULL, *e;
    unsigned dl = 0, dh = 0;
    bool slice = false;
    p_fmt_role(p, &lb, FR_INDEX_BRACKET);
    memset(&colon, 0, sizeof colon);
    p->hdr_brackets++;
    if (p_kind(p) != TK_COLON) {
        lo = pratt(p, OP_LOWEST_BP, "as the index inside `[`", TK_NONE, &dl);
        if (lo->kind == EXPR_ERROR) {
            p->hdr_brackets--;
            return lo;
        }
    }
    if (p_kind(p) == TK_COLON) {
        slice = true;
        colon = p_advance(p);
        p_fmt_role(p, &colon, FR_SLICE_COLON);
        if (p_kind(p) != TK_RBRACKET) {
            hi = pratt(p, OP_LOWEST_BP, "as the upper bound of the slice", TK_NONE, &dh);
            if (hi->kind == EXPR_ERROR) {
                p->hdr_brackets--;
                return hi;
            }
        }
    }
    if (p_kind(p) != TK_RBRACKET) {
        p->hdr_brackets--;
        return missing_closer(p, &lb, slice ? "`]`" : "`]` or `:`", slice ? "slice" : "index", hi ? hi : lo, "]",
                              false);
    }
    rb = p_advance(p);
    p->hdr_brackets--;
    if (slice) {
        e = ast_new_expr(&p->c->arena, EXPR_SLICE, span_join(p_outer_span(base), rb.span));
        e->slice.base = base;
        e->slice.lo = lo;
        e->slice.hi = hi;
        e->slice.lbracket = lb.span;
        e->slice.colon_span = colon.span;
    } else {
        e = ast_new_expr(&p->c->arena, EXPR_INDEX, span_join(p_outer_span(base), rb.span));
        e->index.base = base;
        e->index.index = lo;
        e->index.lbracket = lb.span;
    }
    *depth = 1 + max2(*depth, max2(dl, dh));
    return e;
}

/* Is [text, text+len) a valid identifier ([A-Za-z_][A-Za-z0-9_]*)? */
static bool ident_text(const char *text, size_t len) {
    size_t i;
    if (len == 0) return false;
    for (i = 0; i < len; i++) {
        char ch = text[i];
        bool alpha = (ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') || ch == '_';
        if (!alpha && !(i > 0 && ch >= '0' && ch <= '9')) return false;
    }
    return true;
}

bool p_member_word(Parser *p, Ident *out) {
    const Token *t = p_peek(p);
    if (t->kind == TK_IDENT || keyword_is_soft(t->kind)) {
        Token nt = p_advance(p);
        *out = p_name_expr(p, &nt)->name;
        return true;
    }
    if (p_is_phrase(t->kind) && t->kind != TK_SHUT_UP && t->nwords >= 2 && t->word_spans &&
        t->span.file == p->src->id) {
        size_t len;
        const char *text = span_text(p->src, t->word_spans[0], &len);
        Token ph;
        if (!ident_text(text, len)) return false;
        ph = p_advance(p);
        p_fmt_role(p, &ph, FR_RESPLIT);
        out->name = compiler_intern(p->c, text, len);
        out->span = ph.word_spans[0];
        p->last_span = out->span;
        if (vec_len(p->lx.pending) == 0) {
            /* the rest of the line is lexed afresh right after the first
             * word, so the following words may form a phrase of their own */
            lexer_rescan_from(&p->lx, ph.word_spans[0].hi);
        } else {
            /* tokens were pushed back in front (a phrase typo was
             * rewritten): push the remaining words back as identifiers */
            size_t n;
            Token *toks = lex_resplit(p->c, &ph, &n);
            if (n > 1) lexer_push_front(&p->lx, toks + 1, n - 1);
        }
        return true;
    }
    return false;
}

/* M4: '.' name after `base` (EXPR_MEMBER; the cursor is at '.'). The name
 * is a member word (p_member_word: an identifier, a soft keyword, or M5 the
 * first word of a phrase, so `Mood.CHILL`, `Mood.BULLSHIT` and `Mood.GET`
 * parse); sema decides which members exist. Anything else is E0107. */
static Expr *member_expr(Parser *p, Expr *base, unsigned *depth) {
    Token dot = p_advance(p);
    const Token *t = p_peek(p);
    DiagEngine *de = &p->c->diag;
    Expr *e;
    Ident name;
    if (!p_member_word(p, &name)) {
        t = p_peek(p);
        if (!already_reported_tok(t)) {
            Diagnostic *d = diag_report(de, DIAG_E0107, at_or_after(p, t), "expected a member name after `.`, found %s",
                                        p_describe(p, t));
            diag_primary_label(de, d, "expected a name here");
            if (p_is_phrase(t->kind))
                diag_note(de, d, span_none(), "`%s` is an Arnold phrase; a member name is a single word",
                          p_phrase(t->kind));
            else
                diag_help(de, d, "a member is a record field (`p.x`), an enum member (`Mood.ANGRY`), or `len` / "
                                 "`ptr` of a slice, string or array");
        }
        return error_expr(p, dot.span);
    }
    e = ast_new_expr(&p->c->arena, EXPR_MEMBER, span_join(p_outer_span(base), name.span));
    e->member.base = base;
    e->member.name = name;
    e->member.dot_span = dot.span;
    (*depth)++;
    return e;
}

static Expr *brace_expr(Parser *p, TypeExpr *type, unsigned *depth);

/* The type of a composite literal `e{` (the cursor at `{`), or NULL when e
 * does not name one: M5 an unparenthesised name `T`; M6 a qualified name
 * `q.T` - an unparenthesised member of an unparenthesised name (a
 * TYPEX_NAME with qualifier q). Never a deeper chain (`a.b.c{`), a
 * parenthesised operand or a `{` on the next line (TF_NL_BEFORE). */
static TypeExpr *brace_type_of(Parser *p, const Expr *e, const Token *lbrace) {
    TypeExpr *ty;
    if ((lbrace->flags & TF_NL_BEFORE) || e->parens != 0) return NULL;
    if (e->kind == EXPR_NAME) {
        ty = ARENA_NEW(&p->c->arena, TypeExpr);
        ty->kind = TYPEX_NAME;
        ty->span = e->span;
        ty->name = e->name;
        ty->op_span = span_none();
        ty->alias = TK_NONE;
        return ty;
    }
    if (e->kind == EXPR_MEMBER && e->member.base->kind == EXPR_NAME && e->member.base->parens == 0) {
        ty = ARENA_NEW(&p->c->arena, TypeExpr);
        ty->kind = TYPEX_NAME;
        ty->span = e->span;
        ty->name = e->member.name;
        ty->qualifier = e->member.base->name;
        ty->op_span = span_none();
        ty->alias = TK_NONE;
        return ty;
    }
    return NULL;
}

/* Postfix syntax after an operand, at the tightest precedence (`-f(x)` is
 * -(f(x)), `*p[i]` is *(p[i])): M3 calls, M4 index `[i]`, slice `[lo:hi]`
 * and member `.name` after any operand; M5 calls after ANY operand
 * (`ops[i](a)`, `s.cb(x)`, `(f)(x)`, `f(x)(y)`; sema types the callee) and
 * the composite literal `T{...}` after an unparenthesised name directly
 * followed by `{` on the same line (parse_expr.h "M5 PARSER NOTES"). Shared
 * by expressions and the lvalue grammar (parse_lvalue_expr). The loop is
 * iterative: a chain `a[0][0]...` only grows the height, bounded by
 * MAX_EXPR_DEPTH (E0111). */
static Expr *postfix(Parser *p, Expr *e, unsigned *depth) {
    for (;;) {
        const Token *t = p_peek(p);
        switch (t->kind) {
        case TK_LPAREN:
            e = call_expr(p, e, depth);
            break;
        case TK_LBRACKET:
            e = index_or_slice(p, e, depth);
            break;
        case TK_DOT:
            e = member_expr(p, e, depth);
            break;
        case TK_LBRACE: {
            /* `Point{...}` (M6: `q.Point{...}`): a typed composite literal.
             * Legacy code has no braces and before M5 (M6) nothing could
             * follow a name (a member) with `{`, so this never changes the
             * meaning of an existing program. */
            TypeExpr *ty = brace_type_of(p, e, t);
            if (!ty) return e;
            e = brace_expr(p, ty, depth);
            break;
        }
        default:
            return e;
        }
        if (e->kind == EXPR_ERROR) return e;
        if (*depth > MAX_EXPR_DEPTH) return too_deep(p, e->span);
    }
}

static Expr *paren_expr(Parser *p, unsigned *depth) {
    Token lp = p_advance(p);
    DiagEngine *de = &p->c->diag;
    Expr *e;
    const Token *t;
    p->hdr_brackets++;
    e = pratt(p, OP_LOWEST_BP, "inside `(`", TK_NONE, depth);
    p->hdr_brackets--;
    if (e->kind == EXPR_ERROR) return e;
    t = p_peek(p);
    if (t->kind != TK_RPAREN) {
        t = p_peek_bracket_recover(p);
        if (!already_reported_tok(t)) {
            LineCol lc = p_line_col(p, lp.span);
            Diagnostic *d = diag_report(de, DIAG_E0113, at_or_after(p, t),
                                        "expected `)` to close the `(` at %u:%u, found %s", (unsigned)lc.line,
                                        (unsigned)lc.col, p_describe(p, t));
            diag_primary_label(de, d, "expected `)`");
            diag_label(de, d, lp.span, "`(` opened here");
            diag_fixit(de, d, p_after(p_outer_span(e)), ")");
        }
        return error_expr(p, lp.span);
    }
    {
        Token rp = p_advance(p);
        if (e->parens < 255) e->parens++;
        e->paren_span = span_join(lp.span, rp.span);
    }
    return e;
}

static bool word_token(const Token *t) { return t->kind == TK_IDENT || t->kind == TK_ERROR; }
static bool accept_then_kw(TokenKind k) { return k == TK_WE_CAN_KILL_IT; }

/* IF IT BLEEDS cond WE CAN KILL IT then BULLSHIT else */
static Expr *ternary_expr(Parser *p, unsigned min_bp, unsigned *depth) {
    Token kw = p_advance(p);
    DiagEngine *de = &p->c->diag;
    Expr *cond, *then_, *else_, *e;
    Token then_kw, else_kw;
    const Token *t;
    Diagnostic *d;
    unsigned dc = 0, dt = 0, dl = 0;

    cond = pratt(p, OP_LOWEST_BP, NULL, kw.kind, &dc);
    if (cond->kind == EXPR_ERROR) return cond;
    t = p_peek(p);
    if (t->kind != TK_WE_CAN_KILL_IT && word_token(t)) {
        /* `WE CAN KIL IT`: a misspelt separator (§7 phrase typos) */
        p_phrase_typo_if(p, accept_then_kw);
        t = p_peek(p);
    }
    if (t->kind != TK_WE_CAN_KILL_IT) {
        if (!already_reported_tok(t)) {
            d = diag_report(de, DIAG_E0116, at_or_after(p, t),
                            "incomplete ternary: expected `WE CAN KILL IT` after the condition, found %s",
                            p_describe(p, t));
            diag_primary_label(de, d, "expected `WE CAN KILL IT` here");
            diag_label(de, d, kw.span, "ternary starts here");
            diag_help(de, d, "a ternary is written `IF IT BLEEDS c WE CAN KILL IT a BULLSHIT b`");
        }
        return error_expr(p, kw.span);
    }
    then_kw = p_advance(p);
    then_ = pratt(p, OP_LOWEST_BP, NULL, then_kw.kind, &dt);
    if (then_->kind == EXPR_ERROR) return then_;
    t = p_peek(p);
    if (t->kind != TK_BULLSHIT) {
        if (!already_reported_tok(t)) {
            d = diag_report(de, DIAG_E0116, at_or_after(p, t),
                            "incomplete ternary: expected `BULLSHIT` before the else value, found %s",
                            p_describe(p, t));
            diag_primary_label(de, d, "expected `BULLSHIT` here");
            diag_label(de, d, kw.span, "ternary starts here");
            diag_help(de, d, "a ternary is written `IF IT BLEEDS c WE CAN KILL IT a BULLSHIT b`");
        }
        return error_expr(p, kw.span);
    }
    else_kw = p_advance(p);
    /* the else branch extends to the end of the enclosing expression */
    else_ = pratt(p, OP_LOWEST_BP, NULL, TK_BULLSHIT, &dl);
    if (else_->kind == EXPR_ERROR) return else_;
    *depth = 1 + max2(dc, max2(dt, dl));

    e = ast_new_expr(&p->c->arena, EXPR_TERNARY, span_join(kw.span, p_outer_span(else_)));
    e->ternary.cond = cond;
    e->ternary.then_ = then_;
    e->ternary.else_ = else_;
    e->ternary.if_span = kw.span;
    e->ternary.then_span = then_kw.span;
    e->ternary.else_span = else_kw.span;
    if (min_bp > OP_LOWEST_BP) {
        d = diag_report(de, DIAG_E0408, e->span, "a ternary used as an operand must be parenthesised");
        diag_primary_label(de, d, "its `BULLSHIT` branch runs to the end of the expression");
        diag_help(de, d, "write `(%s)`", p_span_str_short(p, e->span));
        fixit_parens(p, d, e->span);
    }
    return e;
}

/* I'M A COP YOU IDIOT ( type , expr ) */
static Expr *cast_expr(Parser *p, unsigned *depth) {
    Token kw = p_advance(p);
    DiagEngine *de = &p->c->diag;
    const Token *t = p_peek(p);
    Token lp;
    TypeExpr *ty;
    Expr *operand, *e;
    Diagnostic *d;
    unsigned td = 0;
    if (t->kind != TK_LPAREN) {
        if (!already_reported_tok(t)) {
            d = diag_report(de, DIAG_E0101, at_or_after(p, t), "expected `(` after `I'M A COP YOU IDIOT`, found %s",
                            p_describe(p, t));
            diag_primary_label(de, d, "expected `(`");
            diag_help(de, d, "a cast is written `I'M A COP YOU IDIOT(T, value)`");
        }
        return error_expr(p, kw.span);
    }
    lp = p_advance(p);
    ty = p_parse_type_in_expr(p, &td);
    if (!ty) return error_expr(p, kw.span);
    t = p_peek(p);
    if (t->kind != TK_COMMA) {
        t = p_peek_bracket_recover(p);
        if (!already_reported_tok(t)) {
            d = diag_report(de, DIAG_E0101, at_or_after(p, t), "expected `,` after the target type of the cast, found %s",
                            p_describe(p, t));
            diag_primary_label(de, d, "expected `,`");
            diag_help(de, d, "a cast is written `I'M A COP YOU IDIOT(T, value)`");
        }
        return error_expr(p, kw.span);
    }
    p_advance(p);
    p->hdr_brackets++;
    operand = pratt(p, OP_LOWEST_BP, "in the cast", TK_NONE, depth);
    p->hdr_brackets--;
    if (operand->kind == EXPR_ERROR) return operand;
    *depth = 1 + max2(*depth, td);
    t = p_peek(p);
    if (t->kind != TK_RPAREN) {
        t = p_peek_bracket_recover(p);
        if (!already_reported_tok(t)) {
            d = diag_report(de, DIAG_E0113, at_or_after(p, t), "expected `)` to close the cast, found %s",
                            p_describe(p, t));
            diag_primary_label(de, d, "expected `)`");
            diag_label(de, d, lp.span, "`(` opened here");
            diag_fixit(de, d, p_after(p_outer_span(operand)), ")");
        }
        return error_expr(p, kw.span);
    }
    {
        Token rp = p_advance(p);
        e = ast_new_expr(&p->c->arena, EXPR_CAST, span_join(kw.span, rp.span));
    }
    e->cast.to = ty;
    e->cast.operand = operand;
    e->cast.kw_span = kw.span;
    return e;
}

/* The intrinsics (§4.1), from the INTRINSIC section of keywords.def: their
 * role and milestone. Names of later milestones are E0199 rather than
 * "unknown" (E0009); the M5 attributes (@packed, @align) in an expression
 * are E0127 (they are lines of their own before a declaration). */
typedef enum IntrinsicRole { IR_EXPR, IR_ATTR, IR_COMPTIME } IntrinsicRole;

static const struct {
    const char *name;
    IntrinsicRole role;
    unsigned milestone;
} intrinsic_table[] = {
#define X(tok, phrase, cls, since, conf, doc)
#define INTRINSIC(name, role, milestone, doc) {#name, role, milestone},
#include "front/keywords.def"
#undef INTRINSIC
#undef X
};

/* `(` type `)` or, for @offset_of, `(` type `,` path `)` after the
 * intrinsic `it` (consumed); fills e. NULL after reporting. */
static Expr *intrinsic_args(Parser *p, const Token *it, IntrinsicKind which, unsigned *depth) {
    DiagEngine *de = &p->c->diag;
    const char *name = it->v.s ? it->v.s : "";
    const Token *t = p_peek(p);
    Token lp;
    TypeExpr *ty;
    Expr *e;
    Diagnostic *d;
    Ident *path = NULL;
    Span path_span = span_none();
    if (t->kind != TK_LPAREN) {
        if (!already_reported_tok(t)) {
            d = diag_report(de, DIAG_E0101, at_or_after(p, t), "expected `(` after `@%s`, found %s", name,
                            p_describe(p, t));
            diag_primary_label(de, d, "expected `(`");
            if (which == INTR_OFFSET_OF)
                diag_help(de, d, "write `@offset_of(T, field)` with a record type T and one of its fields");
            else if (which == INTR_ALIGN_OF)
                diag_help(de, d, "write `@align_of(T)` with a type T");
            else if (which == INTR_VA_ARG) /* M6 */
                diag_help(de, d, "write `@va_arg(T)` to read the next variadic argument as a T");
            else
                diag_help(de, d, "write `@%s(T)` with an integer or floating-point type T", name);
        }
        return NULL;
    }
    lp = p_advance(p);
    ty = p_parse_type_in_expr(p, depth);
    if (!ty) return NULL;
    (*depth)++;
    if (which == INTR_OFFSET_OF) {
        t = p_peek(p);
        if (t->kind != TK_COMMA) {
            t = p_peek_bracket_recover(p);
            if (!already_reported_tok(t)) {
                d = diag_report(de, DIAG_E0101, at_or_after(p, t),
                                "expected `,` and a field name after the type of `@offset_of`, found %s",
                                p_describe(p, t));
                diag_primary_label(de, d, "expected `,`");
                diag_help(de, d, "write `@offset_of(T, field)`, or `@offset_of(T, inner.field)` for a field of a "
                                 "nested record");
            }
            return NULL;
        }
        p_advance(p);
        for (;;) {
            Ident w;
            if (!p_member_word(p, &w)) {
                t = p_peek_bracket_recover(p);
                if (!already_reported_tok(t)) {
                    d = diag_report(de, DIAG_E0107, at_or_after(p, t), "expected a field name in `@offset_of`, found %s",
                                    p_describe(p, t));
                    diag_primary_label(de, d, "expected a field name here");
                    if (p_is_phrase(t->kind))
                        diag_note(de, d, span_none(), "`%s` is an Arnold phrase; a field name is a single word",
                                  p_phrase(t->kind));
                }
                return NULL;
            }
            vec_push(&p->c->arena, path, w);
            path_span = span_is_none(path_span) ? w.span : span_join(path_span, w.span);
            if (p_kind(p) != TK_DOT) break;
            p_advance(p);
        }
    }
    t = p_peek(p);
    if (t->kind != TK_RPAREN) {
        t = p_peek_bracket_recover(p);
        if (!already_reported_tok(t)) {
            if (which == INTR_OFFSET_OF)
                d = diag_report(de, DIAG_E0113, at_or_after(p, t), "expected `)` after the field of `@offset_of`, found %s",
                                p_describe(p, t));
            else
                d = diag_report(de, DIAG_E0113, at_or_after(p, t),
                                "expected `)` after the type argument of `@%s`, found %s", name, p_describe(p, t));
            diag_primary_label(de, d, "expected `)`");
            diag_label(de, d, lp.span, "`(` opened here");
        }
        return NULL;
    }
    {
        Token rp = p_advance(p);
        e = ast_new_expr(&p->c->arena, EXPR_INTRINSIC, span_join(it->span, rp.span));
    }
    e->intrinsic.which = which;
    e->intrinsic.name = it->v.s;
    e->intrinsic.name_span = it->span;
    e->intrinsic.type_arg = ty;
    e->intrinsic.path = path;
    e->intrinsic.path_span = path_span;
    return e;
}

/* M6: the intrinsics without a type argument: @va_rest() (empty
 * parentheses), @os / @arch / @debug (no parentheses at all; a `(` after
 * them is E0101) and @flag("N") / @has_flag("N") (one string, args[0]).
 * `it` is consumed. NULL after reporting. */
static Expr *intrinsic_noarg(Parser *p, const Token *it, IntrinsicKind which, unsigned *depth) {
    DiagEngine *de = &p->c->diag;
    const char *name = it->v.s;
    const Token *t = p_peek(p);
    Expr *e = ast_new_expr(&p->c->arena, EXPR_INTRINSIC, it->span), *arg = NULL;
    Diagnostic *d;
    Token lp, rp;
    e->intrinsic.which = which;
    e->intrinsic.name = it->v.s;
    e->intrinsic.name_span = it->span;
    if (which == INTR_OS || which == INTR_ARCH || which == INTR_DEBUG) {
        if (t->kind == TK_LPAREN) {
            d = diag_report(de, DIAG_E0101, t->span, "`@%s` takes no arguments", name);
            diag_primary_label(de, d, "no parentheses after `@%s`", name);
            diag_help(de, d, "`@%s` is a constant: write `@%s` alone (`@os == \"macos\"`)", name, name);
            if (p_peek_at(p, 1)->kind == TK_RPAREN)
                diag_fixit(de, d, span_join(t->span, p_peek_at(p, 1)->span), "");
            return NULL;
        }
        *depth = 1;
        return e;
    }
    if (t->kind != TK_LPAREN) {
        if (!already_reported_tok(t)) {
            d = diag_report(de, DIAG_E0101, at_or_after(p, t), "expected `(` after `@%s`, found %s", name, p_describe(p, t));
            diag_primary_label(de, d, "expected `(`");
            if (which == INTR_VA_REST)
                diag_help(de, d, "write `@va_rest()`, directly as the `c_va_list` argument of an extern such as "
                                 "vprintf");
            else
                diag_help(de, d, "write `@%s(\"NAME\")` with the name given to -D", name);
        }
        return NULL;
    }
    lp = p_advance(p);
    if (which == INTR_VA_REST) {
        t = p_peek(p);
        if (t->kind != TK_RPAREN) {
            t = p_peek_bracket_recover(p);
            if (!already_reported_tok(t)) {
                d = diag_report(de, DIAG_E0101, at_or_after(p, t), "`@va_rest()` takes no arguments, found %s",
                                p_describe(p, t));
                diag_primary_label(de, d, "expected `)`");
                diag_label(de, d, lp.span, "`(` opened here");
                diag_help(de, d, "`@va_rest()` stands for the remaining variadic arguments of the enclosing function");
            }
            return NULL;
        }
    } else {
        /* @flag / @has_flag: one string literal (adjacent ones concatenated) */
        t = p_peek(p);
        if (t->kind != TK_STRING) {
            t = p_peek_bracket_recover(p);
            if (!already_reported_tok(t)) {
                d = diag_report(de, DIAG_E0101, at_or_after(p, t),
                                "expected the flag name as a string literal after `@%s(`, found %s", name,
                                p_describe(p, t));
                diag_primary_label(de, d, "expected a string here");
                if (t->kind == TK_IDENT) {
                    diag_help(de, d, "write `@%s(\"%s\")`", name, t->v.s);
                    diag_fixit(de, d, t->span, arena_printf(&p->c->arena, "\"%s\"", t->v.s));
                } else {
                    diag_help(de, d, "write `@%s(\"NAME\")` for `-D NAME` or `-D NAME=VALUE`", name);
                }
            }
            return NULL;
        }
        arg = string_expr(p);
        vec_push(&p->c->arena, e->intrinsic.args, arg);
        t = p_peek(p);
        if (t->kind != TK_RPAREN) {
            t = p_peek_bracket_recover(p);
            if (!already_reported_tok(t)) {
                d = diag_report(de, DIAG_E0113, at_or_after(p, t), "expected `)` after the flag name of `@%s`, found %s",
                                name, p_describe(p, t));
                diag_primary_label(de, d, "expected `)`");
                diag_label(de, d, lp.span, "`(` opened here");
                closer_fixit(p, d, t, arg, ")", false);
            }
            return NULL;
        }
    }
    rp = p_advance(p);
    e->span = span_join(it->span, rp.span);
    *depth = 2;
    return e;
}

/* @min(T) / @max(T) (M2), @align_of(T) / @offset_of(T, a.b) (M5),
 * @va_arg(T) / @va_rest() / @os / @arch / @debug / @flag("N") /
 * @has_flag("N") (M6) */
static Expr *intrinsic_expr(Parser *p, unsigned *depth) {
    Token it = p_advance(p);
    DiagEngine *de = &p->c->diag;
    const char *name = it.v.s ? it.v.s : "";
    IntrinsicKind which = INTR_UNKNOWN;
    Expr *e;
    Diagnostic *d;
    size_t i;

    if (strcmp(name, "min") == 0) which = INTR_MIN;
    else if (strcmp(name, "max") == 0) which = INTR_MAX;
    else if (strcmp(name, "align_of") == 0) which = INTR_ALIGN_OF;
    else if (strcmp(name, "offset_of") == 0) which = INTR_OFFSET_OF;
    else if (strcmp(name, "va_arg") == 0) which = INTR_VA_ARG; /* M6 */
    else if (strcmp(name, "va_rest") == 0) which = INTR_VA_REST;
    else if (strcmp(name, "os") == 0) which = INTR_OS;
    else if (strcmp(name, "arch") == 0) which = INTR_ARCH;
    else if (strcmp(name, "debug") == 0) which = INTR_DEBUG;
    else if (strcmp(name, "flag") == 0) which = INTR_FLAG;
    else if (strcmp(name, "has_flag") == 0) which = INTR_HAS_FLAG;
    if (which == INTR_UNKNOWN) {
        for (i = 0; i < sizeof intrinsic_table / sizeof intrinsic_table[0]; i++) {
            if (strcmp(name, intrinsic_table[i].name) != 0) continue;
            if (intrinsic_table[i].role == IR_ATTR && intrinsic_table[i].milestone <= PARSER_MILESTONE) {
                bool layout = strcmp(name, "packed") == 0 || strcmp(name, "align") == 0;
                bool export_ = strcmp(name, "export") == 0;
                bool inline_ = strcmp(name, "inline") == 0;     /* M9 */
                bool noreturn = strcmp(name, "noreturn") == 0; /* M9 */
                d = diag_report(de,
                                layout     ? DIAG_E0127
                                : export_  ? DIAG_E0618
                                : inline_  ? DIAG_E0133
                                : noreturn ? DIAG_E0134
                                           : DIAG_E0624,
                                it.span, "`@%s` is an attribute, not a value", name);
                diag_primary_label(de, d, "an attribute in an expression");
                diag_help(de, d, "an attribute is written on its own line directly before the declaration it "
                                 "applies to: `@%s` then `%s` on the next line",
                          strcmp(name, "packed") == 0 ? "packed"
                          : layout                    ? "align(16)"
                          : export_                   ? "export"
                          : inline_                   ? "inline"
                          : noreturn                  ? "noreturn"
                                                      : "link(\"m\")",
                          strcmp(name, "packed") == 0 ? "I'M A CYBERNETIC ORGANISM Name"
                          : layout                    ? "HEY CHRISTMAS TREE buf: [64]u8"
                          : export_                   ? "LISTEN TO ME VERY CAREFULLY f(x: c_int) GIVE THESE PEOPLE AIR c_int"
                          : inline_                   ? "LISTEN TO ME VERY CAREFULLY twice(x: i32) GIVE THESE PEOPLE AIR i32"
                          : noreturn                  ? "LISTEN TO ME VERY CAREFULLY die(msg: str)"
                                                      : "I'M A FRIEND OF SARAH CONNOR sqrt(x: f64) GIVE THESE PEOPLE AIR f64");
                return error_expr(p, it.span);
            }
            return later(p, it.span, arena_printf(&p->c->arena, "intrinsics like `@%s`", name),
                         arena_printf(&p->c->arena, "M%u", intrinsic_table[i].milestone));
        }
        d = diag_report(de, DIAG_E0009, it.span, "unknown intrinsic `@%s`", name);
        diag_primary_label(de, d, "no such intrinsic");
        diag_help(de, d, "the intrinsics are `@min(T)`, `@max(T)`, `@align_of(T)`, `@offset_of(T, "
                         "field)`, `@va_arg(T)`, `@va_rest()`, `@os`, `@arch`, `@debug`, `@flag(\"NAME\")` and "
                         "`@has_flag(\"NAME\")`");
        return error_expr(p, it.span);
    }
    if (which == INTR_VA_REST || which == INTR_OS || which == INTR_ARCH || which == INTR_DEBUG ||
        which == INTR_FLAG || which == INTR_HAS_FLAG)
        e = intrinsic_noarg(p, &it, which, depth);
    else
        e = intrinsic_args(p, &it, which, depth);
    return e ? e : error_expr(p, it.span);
}

/* ---- M4 primaries ------------------------------------------------------------------------ */

/* Is the cursor at a named element `fname:` (an identifier or soft keyword
 * directly followed by `:`)? */
static bool at_named_elem(Parser *p) {
    const Token *t = p_peek(p);
    return (t->kind == TK_IDENT || keyword_is_soft(t->kind)) && p_peek_at(p, 1)->kind == TK_COLON;
}

/* '{' elems '}' (M4: EXPR_BRACE, positional) and M5's composite literals:
 * `type` (brace_type_of: `T` or M6 `q.T`, the cursor at its `{`) gives
 * `T{...}` with brace.type = that TYPEX_NAME; NULL is the untyped `{...}`.
 *   elems := [elem (',' elem)* [',']]
 *   elem  := expr | fname ':' expr                 (named, M5)
 * A trailing comma and `{}` are allowed; elements are full expressions,
 * brace literals included (each `{` nests through pratt, so it counts
 * towards MAX_EXPR_DEPTH like a `(`). NEWLINE is suppressed inside. The
 * first element decides between the positional and the named form; the
 * first element of the other form is E0128 (parsed and dropped, as is
 * every later mismatched one, silently). */
static Expr *brace_expr(Parser *p, TypeExpr *type, unsigned *depth) {
    Token lb = p_advance(p), rb;
    if (type) p_fmt_role(p, &lb, FR_BRACE_ATTACHED);
    DiagEngine *de = &p->c->diag;
    Expr *e = ast_new_expr(&p->c->arena, EXPR_BRACE, lb.span), *last = NULL;
    const TypeExpr *type_name = type;
    unsigned dmax = 0;
    int form = 0; /* 0: undecided, 1: positional, 2: named */
    bool mixed = false;
    Span first_span = span_none();
    e->brace.type = type;
    p->hdr_brackets++;
    while (p_kind(p) != TK_RBRACE) {
        unsigned dl = 0;
        Expr *el;
        Ident fname;
        bool named = at_named_elem(p);
        Span el_start = p_peek(p)->span;
        if (last && p_kind_at_eol(p_kind(p))) {
            /* `{1, 2,` and then the next statement: the `}` is missing */
            p->hdr_brackets--;
            return missing_closer(p, &lb, "`}`", type_name ? "composite literal" : "brace literal", NULL, NULL, false);
        }
        memset(&fname, 0, sizeof fname);
        if (named) {
            Token nt = p_advance(p), colon;
            fname = p_name_expr(p, &nt)->name;
            colon = p_advance(p); /* `:` */
            p_fmt_role(p, &colon, FR_TYPE_COLON);
        }
        el = pratt(p, OP_LOWEST_BP, named ? "after `:` in the composite literal" : "in the brace literal", TK_NONE, &dl);
        if (el->kind == EXPR_ERROR) {
            p->hdr_brackets--;
            return el;
        }
        dmax = max2(dmax, dl);
        if (form == 0) {
            form = named ? 2 : 1;
            first_span = named ? span_join(fname.span, p_outer_span(el)) : p_outer_span(el);
        }
        if ((form == 2) != named) {
            /* E0128 once; the element is dropped */
            if (!mixed) {
                Span at = named ? span_join(el_start, p_outer_span(el)) : p_outer_span(el);
                Diagnostic *d = diag_report(de, DIAG_E0128, at,
                                            "a composite literal is either positional or named, not both");
                diag_primary_label(de, d, named ? "a named element in a positional literal"
                                                : "a positional element in a named literal");
                diag_label(de, d, first_span, form == 2 ? "the literal is named from here" : "the literal is positional from here");
                diag_help(de, d, "name every element (`Point{x: 1, y: 2}`) or none (`Point{1, 2}`)");
                mixed = true;
            }
        } else {
            vec_push(&p->c->arena, e->brace.elems, el);
            if (named) vec_push(&p->c->arena, e->brace.names, fname);
        }
        last = el;
        if (p_kind(p) == TK_COMMA) {
            p_advance(p);
            continue;
        }
        if (p_kind(p) == TK_RBRACE) break;
        p->hdr_brackets--;
        if (p_kind(p) == TK_COLON && !already_reported_tok(p_peek(p))) {
            /* `{a.b: 1}`, `{1: 2}`: only a single field name can be named */
            const Token *t = p_peek(p);
            Diagnostic *d = diag_report(de, DIAG_E0101, t->span,
                                        "expected `,` or `}` in the composite literal, found `:`");
            diag_primary_label(de, d, "a named element needs a single field name before the `:`");
            diag_label(de, d, p_outer_span(el), "not a field name");
            diag_help(de, d, "a named element is written `field: value` (`Point{x: 1, y: 2}`)");
            return error_expr(p, lb.span);
        }
        return missing_closer(p, &lb, "`,` or `}`", type_name ? "composite literal" : "brace literal", last, "}",
                              true);
    }
    rb = p_advance(p);
    p->hdr_brackets--;
    e->span = span_join(type_name ? type_name->span : lb.span, rb.span);
    e->brace.close_span = rb.span;
    *depth = 1 + dmax;
    return e;
}

/* E0101 "expected `(` after <kw>" for the delimited M4 primaries. */
static Expr *expected_lparen(Parser *p, const Token *kw, const char *help) {
    const Token *t = p_peek(p);
    if (!already_reported_tok(t)) {
        DiagEngine *de = &p->c->diag;
        Diagnostic *d = diag_report(de, DIAG_E0101, at_or_after(p, t), "expected `(` after `%s`, found %s",
                                    p_spelling(kw->kind), p_describe(p, t));
        diag_primary_label(de, d, "expected `(`");
        diag_help(de, d, "%s", help);
    }
    return error_expr(p, kw->span);
}

/* PUMPING IRON '(' type ')' (M4): EXPR_SIZEOF, a usize constant. */
static Expr *sizeof_expr(Parser *p, unsigned *depth) {
    Token kw = p_advance(p), lp, rp;
    TypeExpr *ty;
    Expr *e;
    if (p_kind(p) != TK_LPAREN) return expected_lparen(p, &kw, "the size of a type is written `PUMPING IRON(T)`");
    lp = p_advance(p);
    ty = p_parse_type_in_expr(p, depth);
    if (!ty) return error_expr(p, kw.span);
    (*depth)++;
    if (p_kind(p) != TK_RPAREN) {
        const Token *t = p_peek_bracket_recover(p);
        if (!already_reported_tok(t)) {
            DiagEngine *de = &p->c->diag;
            Diagnostic *d = diag_report(de, DIAG_E0113, at_or_after(p, t),
                                        "expected `)` after the type argument of `PUMPING IRON`, found %s",
                                        p_describe(p, t));
            diag_primary_label(de, d, "expected `)`");
            diag_label(de, d, lp.span, "`(` opened here");
        }
        return error_expr(p, kw.span);
    }
    rp = p_advance(p);
    e = ast_new_expr(&p->c->arena, EXPR_SIZEOF, span_join(kw.span, rp.span));
    e->sizeof_.type = ty;
    e->sizeof_.kw_span = kw.span;
    return e;
}

/* REMEMBER IT FOR YOU WHOLESALE '(' type [',' expr] ')' (M4): EXPR_ALLOC. */
static Expr *alloc_expr(Parser *p, unsigned *depth) {
    Token kw = p_advance(p), lp, rp;
    TypeExpr *ty;
    Expr *count = NULL, *e;
    unsigned dc = 0;
    if (p_kind(p) != TK_LPAREN)
        return expected_lparen(p, &kw, "write `REMEMBER IT FOR YOU WHOLESALE(T)` for one T or `REMEMBER IT FOR "
                                       "YOU WHOLESALE(T, n)` for n of them");
    lp = p_advance(p);
    ty = p_parse_type_in_expr(p, depth);
    if (!ty) return error_expr(p, kw.span);
    if (p_kind(p) == TK_COMMA) {
        p_advance(p);
        p->hdr_brackets++;
        count = pratt(p, OP_LOWEST_BP, "as the element count", TK_NONE, &dc);
        p->hdr_brackets--;
        if (count->kind == EXPR_ERROR) return count;
    }
    *depth = 1 + max2(*depth, dc);
    if (p_kind(p) != TK_RPAREN) {
        const Token *t = p_peek_bracket_recover(p);
        if (!already_reported_tok(t)) {
            DiagEngine *de = &p->c->diag;
            Diagnostic *d = diag_report(de, DIAG_E0113, at_or_after(p, t),
                                        count ? "expected `)` to close `REMEMBER IT FOR YOU WHOLESALE`, found %s"
                                              : "expected `,` or `)` after the type of `REMEMBER IT FOR YOU "
                                                "WHOLESALE`, found %s",
                                        p_describe(p, t));
            diag_primary_label(de, d, count ? "expected `)`" : "expected `,` or `)`");
            diag_label(de, d, lp.span, "`(` opened here");
            diag_help(de, d, "`REMEMBER IT FOR YOU WHOLESALE(T)` allocates one T; `REMEMBER IT FOR YOU "
                             "WHOLESALE(T, n)` allocates n of them as a slice");
        }
        return error_expr(p, kw.span);
    }
    rp = p_advance(p);
    e = ast_new_expr(&p->c->arena, EXPR_ALLOC, span_join(kw.span, rp.span));
    e->alloc.type = ty;
    e->alloc.count = count;
    e->alloc.kw_span = kw.span;
    return e;
}

static Expr *prefix_expr(Parser *p, const OpInfo *op, unsigned *depth) {
    Token ot = p_advance(p);
    Expr *operand, *e;
    if (op->milestone > PARSER_MILESTONE)
        return later(p, ot.span, arena_printf(&p->c->arena, "prefix `%s` operators", p_spelling(ot.kind)),
                     arena_printf(&p->c->arena, "M%u", (unsigned)op->milestone));
    /* §4.1: unary minus applied directly to an integer literal is part of
     * the literal, before any range check (`-2147483648` is a valid i32);
     * `-5` is a literal, not a symbol operator, so no W0413 */
    if (op->un == UN_NEG && p_kind(p) == TK_INT) {
        Token it = p_advance(p);
        p_fmt_role(p, &ot, FR_NEG_LITERAL);
        return postfix(p, int_expr(p, &it, true, ot.span), depth);
    }
    /* M3: the same for a float literal (`-0.0` stays negative zero) */
    if (op->un == UN_NEG && p_kind(p) == TK_FLOAT) {
        Token ft = p_advance(p);
        p_fmt_role(p, &ot, FR_NEG_LITERAL);
        return postfix(p, p_float_expr(p, &ft, true, ot.span), depth);
    }
    p_fmt_role(p, &ot, FR_PREFIX);
    p_symbol_warning(p, &ot, unop_phrase(op->un));
    operand = pratt(p, OP_PREFIX_BP, NULL, ot.kind, depth);
    if (operand->kind == EXPR_ERROR) return operand;
    (*depth)++;
    e = ast_new_expr(&p->c->arena, EXPR_UNARY, span_join(ot.span, p_outer_span(operand)));
    e->unary.op = op->un;
    e->unary.op_span = ot.span;
    e->unary.operand = operand;
    return e;
}

/* Phrase typos inside expressions (§7: `IT'S NOT A TUMOUR` suggests `IT'S
 * NOT A TUMOR`): a run of ALL-CAPS words that is not a phrase where an
 * infix operator, or a prefix-introduced construct, would be. A valid
 * expression is never followed by a word, and a name is never followed by
 * another one, so only invalid lines are affected. */
static bool accept_infix(TokenKind k) { return op_infix(k) != NULL; }
static bool accept_operand_start(TokenKind k) {
    return op_prefix(k) != NULL || k == TK_IF_IT_BLEEDS || k == TK_IM_A_COP_YOU_IDIOT || k == TK_PUMPING_IRON ||
           k == TK_REMEMBER_IT_FOR_YOU_WHOLESALE;
}

/* An operand: literal, name, parentheses, prefix operator, ternary, cast,
 * intrinsic. */
static Expr *nud(Parser *p, unsigned min_bp, const char *ctx, TokenKind ctx_tok, unsigned *depth) {
    const Token *t = p_peek(p);
    DiagEngine *de = &p->c->diag;
    const OpInfo *op;
    *depth = 1;
    /* M3: a header word in operand position (before the typo check: the
     * header words are ALL-CAPS identifiers) */
    if (at_header_level(p) && p_is_header_word(t) && !header_word_is_name(p)) return header_word_error(p, ctx, ctx_tok);
    if (!at_header_level(p) && word_token(t) && word_token(p_peek_at(p, 1))) {
        p_phrase_typo_if(p, accept_operand_start);
        t = p_peek(p); /* the token buffer was rebuilt either way */
    }
    switch (t->kind) {
    case TK_INT: {
        Token it = p_advance(p);
        return postfix(p, int_expr(p, &it, false, span_none()), depth);
    }
    case TK_FLOAT: {
        Token ft = p_advance(p);
        return postfix(p, p_float_expr(p, &ft, false, span_none()), depth);
    }
    case TK_CHAR: {
        Token ct = p_advance(p);
        return postfix(p, char_expr(p, &ct), depth);
    }
    case TK_STRING:
        return postfix(p, string_expr(p), depth);
    case TK_IDENT:
    case TK_BULLSHIT: /* soft keywords are names in operand position (§4.1) */
    case TK_CHILL: {
        Token nt = p_advance(p);
        return postfix(p, p_name_expr(p, &nt), depth);
    }
    case TK_AT_NO_PROBLEMO:
    case TK_AT_I_LIED: {
        Token bt = p_advance(p);
        return postfix(p, p_bool_expr(p, &bt), depth);
    }
    case TK_LPAREN: {
        Expr *e = paren_expr(p, depth);
        return e->kind == EXPR_ERROR ? e : postfix(p, e, depth);
    }
    case TK_IF_IT_BLEEDS:
        return ternary_expr(p, min_bp, depth);
    case TK_IM_A_COP_YOU_IDIOT: {
        Expr *e = cast_expr(p, depth);
        return e->kind == EXPR_ERROR ? e : postfix(p, e, depth);
    }
    case TK_INTRINSIC: {
        Expr *e = intrinsic_expr(p, depth);
        return e->kind == EXPR_ERROR ? e : postfix(p, e, depth);
    }
    /* M4 */
    case TK_AT_PLAIN_ZERO: {
        Token zt = p_advance(p);
        return postfix(p, ast_new_expr(&p->c->arena, EXPR_ZERO, zt.span), depth);
    }
    case TK_PUMPING_IRON: {
        Expr *e = sizeof_expr(p, depth);
        return e->kind == EXPR_ERROR ? e : postfix(p, e, depth);
    }
    case TK_REMEMBER_IT_FOR_YOU_WHOLESALE: {
        Expr *e = alloc_expr(p, depth);
        return e->kind == EXPR_ERROR ? e : postfix(p, e, depth);
    }
    case TK_LBRACE: {
        Expr *e = brace_expr(p, NULL, depth);
        return e->kind == EXPR_ERROR ? e : postfix(p, e, depth);
    }
    default:
        break;
    }
    op = op_prefix(t->kind);
    if (op) return prefix_expr(p, op, depth);
    if (t->kind == TK_GT && ctx_tok == TK_MINUS && p->last_span.file == t->span.file &&
        p->last_span.hi == t->span.lo && p->last_span.hi == p->last_span.lo + 1) {
        /* M8 review: C's `p->x`, lexed as `p - >x`: one E0403 that says
         * what to write instead of "`>` cannot start an operand" */
        Span arrow = span_make(t->span.file, p->last_span.lo, t->span.hi);
        Diagnostic *d = diag_report(de, DIAG_E0403, arrow,
                                    "`->` is not an ArnoldC operator: `.` reaches through one pointer");
        diag_primary_label(de, d, "write `.` here");
        diag_help(de, d, "with `p: *T`, `p.x` is the field `x` of the record `p` points to");
        diag_fixit(de, d, arrow, ".");
        return error_expr(p, arrow);
    }
    if (op_infix(t->kind)) {
        /* E0403: an infix-only operator in operand position (`YOU'RE FIRED p`
         * is not a dereference) */
        Diagnostic *d = diag_report(de, DIAG_E0403, t->span, "`%s` is an infix operator; it cannot start an operand",
                                    p_spelling(t->kind));
        diag_primary_label(de, d, "expected a value %s", ctx_text(p, ctx, ctx_tok));
        if (t->kind == TK_YOURE_FIRED)
            diag_note(de, d, span_none(), "phrases do not cross roles: `YOU'RE FIRED` multiplies; dereference is "
                                          "`OPEN YOUR MIND` (or `*`)");
        else if (t->kind == TK_THEY_WERE_ALL_BAD)
            diag_note(de, d, span_none(), "phrases do not cross roles: `THEY WERE ALL BAD` is bitwise and; "
                                          "address-of is `SARAH CONNOR` (or `&`)");
        else if (t->kind == TK_ANDAND)
            diag_note(de, d, span_none(), "`&&` is one token (logical and), not two `&`; an address is a value, not "
                                          "a place, so it has no address of its own: store it in a pointer "
                                          "variable first (`p: *i32 YOU SET US UP &x`), then take `&p`");
        return error_expr(p, t->span);
    }
    return expected_expr(p, ctx, ctx_tok);
}

static Expr *pratt_loop(Parser *p, unsigned min_bp, const char *ctx, TokenKind ctx_tok, unsigned *depth);

static Expr *pratt(Parser *p, unsigned min_bp, const char *ctx, TokenKind ctx_tok, unsigned *depth) {
    Expr *e;
    *depth = 1;
    if (p->expr_nesting >= MAX_EXPR_DEPTH) return too_deep(p, p_peek(p)->span);
    p->expr_nesting++;
    e = pratt_loop(p, min_bp, ctx, ctx_tok, depth);
    p->expr_nesting--;
    if (e->kind != EXPR_ERROR && *depth > MAX_EXPR_DEPTH) return too_deep(p, e->span);
    return e;
}

static Expr *pratt_loop(Parser *p, unsigned min_bp, const char *ctx, TokenKind ctx_tok, unsigned *depth) {
    Expr *lhs = nud(p, min_bp, ctx, ctx_tok, depth);
    DiagEngine *de = &p->c->diag;
    if (lhs->kind == EXPR_ERROR) return lhs;
    for (;;) {
        const Token *t = p_peek(p);
        const OpInfo *op = op_infix(t->kind);
        Token ot;
        Expr *rhs;
        unsigned dr = 0;
        if (!op && word_token(t) && !at_header_level(p)) {
            p_phrase_typo_if(p, accept_infix);
            t = p_peek(p); /* the token buffer was rebuilt either way */
            op = op_infix(t->kind);
        }
        if (!op) {
            if (op_prefix(t->kind)) {
                /* E0403: a prefix-only operator between two operands */
                Diagnostic *d = diag_report(de, DIAG_E0403, t->span,
                                            "`%s` is a prefix operator; it cannot join two operands",
                                            p_spelling(t->kind));
                diag_primary_label(de, d, "prefix operator in infix position");
                diag_label(de, d, p_outer_span(lhs), "this operand is already complete");
                return error_expr(p, t->span);
            }
            return lhs;
        }
        if (op_left_bp(op) < min_bp) return lhs;
        ot = p_advance(p);
        p_fmt_role(p, &ot, FR_BINARY);
        p_symbol_warning(p, &ot, binop_phrase(op->bin));
        rhs = pratt(p, op_right_bp(op), NULL, ot.kind, &dr);
        if (rhs->kind == EXPR_ERROR) return rhs;
        lhs = binary_expr(p, op, ot.span, lhs, rhs);
        *depth = 1 + max2(*depth, dr);
        if (*depth > MAX_EXPR_DEPTH) return dr < *depth - 1 ? too_deep_chain(p, ot.span, lhs->span) : too_deep(p, lhs->span);
    }
}

/* ---- entry points ------------------------------------------------------------------------ */

/* Entry: a new statement-level expression (E0111 is reported once per
 * expression). */
static Expr *top(Parser *p, unsigned min_bp, const char *context) {
    unsigned depth;
    p->expr_too_deep = false;
    return pratt(p, min_bp, context, TK_NONE, &depth);
}

Expr *parse_expr_bp(Parser *p, unsigned min_bp, const char *context) {
    return top(p, min_bp ? min_bp : OP_LOWEST_BP, context);
}

Expr *parse_expr(Parser *p, const char *context) { return top(p, OP_LOWEST_BP, context); }

Expr *parse_legacy_slot(Parser *p, const char *context, Span ctx_span) {
    const Token *t = p_peek(p);
    Expr *e;
    if (!p->dialect.new_syntax) return parse_atom(p, context, ctx_span);
    /* operands that are not expressions keep the M1 diagnostics (E0106):
     * end of line, a phrase. M4: a string literal is a value (str, *const
     * u8), so outside --std=t1 it is an expression here too (`I'LL BE BACK
     * "hi"`); under t1 it stays the 1.x E0106 (parse_atom above). */
    if (!p_can_start_expr(t->kind) && !op_infix(t->kind) && t->kind != TK_STRING)
        return parse_atom(p, context, ctx_span);
    e = top(p, OP_LOWEST_BP, context);
    if (e->kind == EXPR_ERROR) return NULL;
    if (!p_finish_legacy_literal(p, e)) return NULL;
    return e;
}

Expr *p_parse_subexpr(Parser *p, const char *context, unsigned *depth) {
    return pratt(p, OP_LOWEST_BP, context, TK_NONE, depth);
}

Expr *p_postfix_stmt(Parser *p, Expr *e) {
    unsigned depth = 1;
    p->expr_too_deep = false;
    if (!e) {
        e = paren_expr(p, &depth);
        if (e->kind == EXPR_ERROR) return e;
    }
    e = postfix(p, e, &depth);
    if (e->kind != EXPR_ERROR && depth > MAX_EXPR_DEPTH) return too_deep(p, e->span);
    return e;
}

/* ---- M4: the lvalue grammar ------------------------------------------------------------------ */

static bool is_deref_tok(TokenKind k) { return k == TK_STAR || k == TK_OPEN_YOUR_MIND; }
static bool accept_deref_phrase(TokenKind k) { return k == TK_OPEN_YOUR_MIND; }

/* E0120: the token at the cursor cannot start an assignable place. */
static Expr *not_a_place(Parser *p, TokenKind after, Span after_span, const Span *last_deref) {
    const Token *t = p_peek(p);
    DiagEngine *de = &p->c->diag;
    Diagnostic *d;
    const char *after_text = last_deref ? arena_printf(&p->c->arena, "`%s`", p_span_str(p, *last_deref))
                                        : arena_printf(&p->c->arena, "`%s`", p_phrase(after));
    Span at = p_kind_at_eol(t->kind) ? p_after(last_deref ? *last_deref : after_span) : t->span;
    d = diag_report(de, DIAG_E0120, at, "expected an assignable place after %s, found %s", after_text,
                    p_describe(p, t));
    diag_primary_label(de, d, p_kind_at_eol(t->kind) ? "expected a place here" : "not an assignable place");
    if (t->kind == TK_AMP || t->kind == TK_SARAH_CONNOR)
        diag_note(de, d, span_none(), "`%s x` is the address of x, a value; to store through a pointer p, write "
                                      "`*p` (`OPEN YOUR MIND p`)",
                  p_spelling(t->kind));
    else if (t->kind == TK_INT || t->kind == TK_FLOAT || t->kind == TK_CHAR || t->kind == TK_STRING ||
             (tk_is_keyword(t->kind) && keyword_info(t->kind)->cls == KC_ATLIT))
        diag_note(de, d, span_none(), "a literal is a value, not a place");
    diag_help(de, d, "a place is a name or a parenthesised expression, with any number of `*` / `OPEN YOUR MIND` "
                     "in front and `[i]`, `[lo:hi]` or `.name` after it: `x`, `*p`, `a[i]`, `(*pp)[i]`");
    return error_expr(p, at);
}

Expr *parse_lvalue_expr(Parser *p, TokenKind after, Span after_span) {
    const Token *t = p_peek(p);
    Span *derefs = NULL;
    Expr *e;
    unsigned depth = 1;
    size_t i;
    p->expr_too_deep = false;
    if (!p->dialect.new_syntax) {
        /* --std=t1: the 1.x single-name slot; postfix syntax after it is
         * E0109 from the caller's end-of-line check */
        Ident name;
        Span at = t->span;
        if (is_deref_tok(t->kind) || t->kind == TK_LPAREN) {
            p_t1_reject(p, t->span,
                        t->kind == TK_LPAREN ? "a parenthesised assignment target"
                                             : "a store through a pointer (`*p` / `OPEN YOUR MIND p`)");
            return error_expr(p, at);
        }
        if (!p_parse_name(p, after, after_span, &name)) return error_expr(p, at);
        e = ast_new_expr(&p->c->arena, EXPR_NAME, name.span);
        e->name = name;
        return e;
    }
    /* `OPEN YOUR MIN p` (§7 phrase typos): a run of ALL-CAPS words close to
     * the dereference phrase is reported and parsed as it (a name followed
     * by another word is never a valid lvalue anyway) */
    if (word_token(t) && word_token(p_peek_at(p, 1))) p_phrase_typo_if(p, accept_deref_phrase);
    /* deref prefixes, collected iteratively (`* * ... * p` 10^4 deep is
     * E0111, never a deep recursion) */
    while (is_deref_tok(p_kind(p))) {
        Token dt = p_advance(p);
        p_fmt_role(p, &dt, FR_PREFIX);
        if (vec_len(derefs) >= MAX_EXPR_DEPTH) return too_deep(p, dt.span);
        p_symbol_warning(p, &dt, TK_OPEN_YOUR_MIND);
        vec_push(&p->c->arena, derefs, dt.span);
    }
    t = p_peek(p);
    if (t->kind == TK_IDENT || keyword_is_soft(t->kind)) {
        Token nt = p_advance(p);
        e = p_name_expr(p, &nt);
    } else if (t->kind == TK_STAY_HERE) {
        /* M7 (keywords.def "M7 PHRASES"): a variable named STAY before HERE
         * IS MY INVITATION; the name is STAY and the line is re-lexed from
         * HERE (p_member_word), so the one-line assignment keeps its
         * meaning */
        Ident nm;
        (void)p_member_word(p, &nm);
        e = ast_new_expr(&p->c->arena, EXPR_NAME, nm.span);
        e->name = nm;
    } else if (t->kind == TK_LPAREN) {
        e = paren_expr(p, &depth);
        if (e->kind == EXPR_ERROR) return e;
    } else if (already_reported_tok(t)) {
        return error_expr(p, t->span);
    } else if (vec_len(derefs) == 0 &&
               (p_kind_at_eol(t->kind) || (p_is_phrase(t->kind) && !p_can_start_expr(t->kind)))) {
        /* the M1 / M2 single-name diagnostics (E0107): nothing at all, or a
         * phrase that keeps its phrase meaning */
        Ident name;
        Span at = t->span;
        (void)p_parse_name(p, after, after_span, &name);
        return error_expr(p, at);
    } else {
        return not_a_place(p, after, after_span, vec_len(derefs) ? &derefs[vec_len(derefs) - 1] : NULL);
    }
    e = postfix(p, e, &depth);
    if (e->kind == EXPR_ERROR) return e;
    for (i = vec_len(derefs); i-- > 0;) {
        Expr *u = ast_new_expr(&p->c->arena, EXPR_UNARY, span_join(derefs[i], p_outer_span(e)));
        u->unary.op = UN_DEREF;
        u->unary.op_span = derefs[i];
        u->unary.operand = e;
        e = u;
        depth++;
    }
    if (depth > MAX_EXPR_DEPTH) return too_deep(p, e->span);
    return e;
}
