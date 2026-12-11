/* test_parse_expr.c - unit tests for the M2 parser (src/front/parse_expr.c,
 * parse_type.c and the M2 statement forms in parse.c / parse_legacy.c;
 * grammar in src/front/parse_expr.h). The M1 shapes are tested in
 * test_parse.c.
 *
 *   - every infix and prefix operator of operators.def, in both spellings
 *     (phrase and symbol), as an AST golden;
 *   - precedence and associativity of every pair of binary operators
 *     (generated from operators.def: the expected grouping and the guidance
 *     diagnostic, E0402 / E0405 / W0406, are computed from the table);
 *   - the `-` rule: `a -1`, `a - 1`, `a-1` are subtraction, `-2147483648`
 *     is one literal, `-(5)` is a unary minus;
 *   - the ternary extent rule (the §4.4 example), nesting, BULLSHIT as a
 *     name, E0408 / E0116 with positions and fix-its;
 *   - casts, @min / @max, types and their aliases, E0114 / E0113 / E0009,
 *     E0199 for later syntax;
 *   - assignment statements: chain vs one-line vs compound (the §4.4
 *     a=2,b=3,c=4 example), every compound operator, E0115 with its
 *     fix-it, W0411, W0407, IT'S TURBO TIME / HE'LL LIVE;
 *   - declarations (typed, same-line, inferred, two-line), the print forms,
 *     else-if chains, `SHUT UP` comments, legacy literal marking;
 *   - --std=t1: every ArnoldC 2 form is exactly one E0109 and parsing goes
 *     on; the legacy corpus parses to the same AST in both dialects, with
 *     every literal marked legacy and no M2 node;
 *   - recovery: misspelt openers the lexer rejected (`IT'S SHOWTME`),
 *     -Wsymbols (W0413), declaim of the new nodes.
 */
#if !defined(_POSIX_C_SOURCE) || _POSIX_C_SOURCE < 200809L
#undef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L /* opendir / readdir under -std=c11 on glibc */
#endif

#include <dirent.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "compiler.h"
#include "diag/diag.h"
#include "front/ast.h"
#include "front/operators.h"
#include "front/parse.h"
#include "tools/declaim.h"
#include "util/strbuf.h"
#include "util/vec.h"

typedef struct TestState {
    int checks;
    int failures;
} TestState;

#define CHECK(ts, cond)                                                              \
    do {                                                                             \
        (ts)->checks++;                                                              \
        if (!(cond)) {                                                               \
            (ts)->failures++;                                                        \
            fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
        }                                                                            \
    } while (0)

#define CHECK_STR(ts, got, want)                                                                 \
    do {                                                                                         \
        const char *g_ = (got), *w_ = (want);                                                    \
        (ts)->checks++;                                                                          \
        if (!g_ || strcmp(g_, w_) != 0) {                                                        \
            (ts)->failures++;                                                                    \
            fprintf(stderr, "%s:%d: CHECK_STR failed\n--- got ---\n%s\n--- want ---\n%s\n---\n", \
                    __FILE__, __LINE__, g_ ? g_ : "(null)", w_);                                 \
        }                                                                                        \
    } while (0)

/* ---- fixture -------------------------------------------------------------------- */

typedef struct Fixture {
    Compiler c;
    const SourceFile *src;
    AstModule *m;
} Fixture;

static AstModule *parse_opts(Fixture *fx, const char *text, LangStd std, bool symbols) {
    Options o;
    options_init(&o);
    o.plain = true;
    o.color = COLOR_NEVER;
    o.error_limit = 0;
    o.std = std;
    compiler_init(&fx->c, &o);
    if (symbols) diag_set_enabled(&fx->c.diag, DIAG_W0413, true);
    fx->src = source_add(&fx->c.sources, "m2.arnoldc", text, strlen(text));
    fx->m = parse_module(&fx->c, fx->src);
    return fx->m;
}

static AstModule *parse_t2(Fixture *fx, const char *text) { return parse_opts(fx, text, STD_T2, false); }
static AstModule *parse_t1(Fixture *fx, const char *text) { return parse_opts(fx, text, STD_T1, false); }

static size_t ndiags(const Fixture *fx) { return vec_len(fx->c.diag.diags); }

static const char *all_diags(Fixture *fx) {
    StrBuf sb;
    size_t i;
    strbuf_init(&sb, &fx->c.arena);
    for (i = 0; i < ndiags(fx); i++) diag_render_human(&fx->c.diag, fx->c.diag.diags[i], &sb, false);
    return strbuf_cstr(&sb);
}

static bool diag_is(Fixture *fx, size_t i, DiagCode code, unsigned line, unsigned col) {
    const Diagnostic *d;
    LineCol lc;
    if (i >= ndiags(fx)) return false;
    d = fx->c.diag.diags[i];
    if (d->code != code || d->span.file != fx->src->id) return false;
    lc = source_line_col(fx->src, d->span.lo);
    return lc.line == line && lc.col == col;
}

typedef struct WantDiag {
    DiagCode code;
    unsigned line, col;
} WantDiag;

static void expect_diags(TestState *ts, Fixture *fx, const WantDiag *want, size_t n, const char *what) {
    bool ok = ndiags(fx) == n;
    size_t i;
    for (i = 0; ok && i < n; i++) ok = diag_is(fx, i, want[i].code, want[i].line, want[i].col);
    if (!ok) {
        fprintf(stderr, "%s: expected %zu diagnostic(s):", what, n);
        for (i = 0; i < n; i++) fprintf(stderr, " %s@%u:%u", diag_info(want[i].code)->id, want[i].line, want[i].col);
        fprintf(stderr, "\ngot %zu:\n%s\n", ndiags(fx), all_diags(fx));
    }
    CHECK(ts, ok);
}

static void expect_one(TestState *ts, Fixture *fx, DiagCode code, unsigned line, unsigned col, const char *what) {
    WantDiag w;
    w.code = code;
    w.line = line;
    w.col = col;
    expect_diags(ts, fx, &w, 1, what);
}

static void expect_none(TestState *ts, Fixture *fx, const char *what) { expect_diags(ts, fx, NULL, 0, what); }

static const char *ast_text(Fixture *fx) {
    StrBuf sb;
    strbuf_init(&sb, &fx->c.arena);
    ast_dump(fx->m, &sb);
    return strbuf_cstr(&sb);
}

static const Stmt *main_stmt(const Fixture *fx, size_t i) {
    const FuncDecl *f;
    if (vec_len(fx->m->decls) == 0 || fx->m->decls[0]->kind != DECL_MAIN) return NULL;
    f = &fx->m->decls[0]->func;
    return i < vec_len(f->body.stmts) ? f->body.stmts[i] : NULL;
}

static size_t main_len(const Fixture *fx) {
    if (vec_len(fx->m->decls) == 0) return 0;
    return vec_len(fx->m->decls[0]->func.body.stmts);
}

static bool span_at(const Fixture *fx, Span s, unsigned line, unsigned col, unsigned len) {
    LineCol lc;
    if (s.file != fx->src->id) return false;
    lc = source_line_col(fx->src, s.lo);
    return lc.line == line && lc.col == col && s.hi - s.lo == len;
}

/* Wrap statement lines in IT'S SHOWTIME ... YOU HAVE BEEN TERMINATED. */
static const char *in_main(Arena *a, const char *body) {
    return arena_printf(a, "IT'S SHOWTIME\n%s\nYOU HAVE BEEN TERMINATED\n", body);
}

/* The dump of the value of `GET TO THE CHOPPER x HERE IS MY INVITATION <expr>`
 * (the text between the prefix and the closing parens of assign, main and
 * module), or NULL if the parse did not produce that statement. */
static const char *expr_dump(Fixture *fx, const char *expr, LangStd std, bool symbols) {
    Arena scratch;
    const char *src, *text, *at, *end;
    static const char prefix[] = "(assign @2:1 one-line (name x) ";
    arena_init(&scratch, 0);
    src = in_main(&scratch, arena_printf(&scratch, "GET TO THE CHOPPER x HERE IS MY INVITATION %s", expr));
    parse_opts(fx, src, std, symbols);
    arena_free(&scratch);
    text = ast_text(fx);
    at = strstr(text, prefix);
    if (!at) return NULL;
    at += sizeof prefix - 1;
    end = text + strlen(text);
    if (end - at < 4 || strcmp(end - 4, ")))\n") != 0) return NULL;
    return arena_strndup(&fx->c.arena, at, (size_t)(end - 4 - at));
}

/* ---- operators in both spellings ----------------------------------------------------- */

typedef struct OpRow {
    TokenKind tok;
    bool infix;
    BinOp bin;
    UnaryOp un;
    unsigned ms;
} OpRow;

static const OpRow op_rows[] = {
#define OP_INFIX(tok, prec, assoc, binop, ms) {TK_##tok, true, binop, UN_NONE, ms},
#define OP_PREFIX(tok, unop, ms) {TK_##tok, false, BIN_NONE, unop, ms},
#include "front/operators.def"
};
#define NOPS (sizeof op_rows / sizeof op_rows[0])

/* Source spelling of an operator token. */
static const char *spell(TokenKind k) {
    const KeywordInfo *ki = keyword_info(k);
    const char *d;
    static char buf[TK_COUNT][4];
    size_t n;
    if (ki) return ki->phrase;
    d = token_kind_describe(k); /* "`+`" */
    n = strlen(d);
    if (n < 3 || n - 2 >= sizeof buf[0]) return "?";
    memcpy(buf[k], d + 1, n - 2);
    buf[k][n - 2] = '\0';
    return buf[k];
}

static void test_every_operator(TestState *ts) {
    size_t i;
    for (i = 0; i < NOPS; i++) {
        const OpRow *r = &op_rows[i];
        Fixture fx;
        Arena a;
        const char *src, *got, *want;
        arena_init(&a, 0);
        if (r->infix) {
            src = arena_printf(&a, "a %s b", spell(r->tok));
            want = arena_printf(&a, "(binary %s (name a) (name b))", binop_name(r->bin));
        } else {
            src = arena_printf(&a, "%s a", spell(r->tok));
            want = r->ms <= 4 ? arena_printf(&a, "(unary %s (name a))", unop_name(r->un)) : NULL;
        }
        got = expr_dump(&fx, src, STD_T2, false);
        if (want) {
            if (ndiags(&fx) != 0) fprintf(stderr, "`%s`:\n%s\n", src, all_diags(&fx));
            CHECK(ts, ndiags(&fx) == 0);
            if (!got || strcmp(got, want) != 0)
                fprintf(stderr, "`%s`: got %s, want %s\n", src, got ? got : "(none)", want);
            CHECK(ts, got && strcmp(got, want) == 0);
        } else {
            /* no prefix row is above M4 any more */
            expect_one(ts, &fx, DIAG_E0199, 2, 44, src);
        }
        compiler_free(&fx.c);
        arena_free(&a);
    }
    /* the op_span of a phrase operator is the whole phrase */
    {
        Fixture fx;
        const Stmt *s;
        parse_t2(&fx, "IT'S SHOWTIME\nTALK TO THE HAND a I'M AN OBSOLETE DESIGN b\nYOU HAVE BEEN TERMINATED\n");
        s = main_stmt(&fx, 0);
        CHECK(ts, s && s->kind == STMT_PRINT && s->print.args[0]->kind == EXPR_BINARY);
        if (s && s->kind == STMT_PRINT && s->print.args[0]->kind == EXPR_BINARY) {
            CHECK(ts, span_at(&fx, s->print.args[0]->binary.op_span, 2, 20, 22));
            CHECK(ts, span_at(&fx, s->print.args[0]->span, 2, 18, 26));
        }
        compiler_free(&fx.c);
    }
}

/* ---- precedence and associativity of every pair ----------------------------------------- */

/* One spelling per opcode: the phrase for even k, the symbol for odd k. */
static const char *op_spelling(BinOp op, unsigned k) {
    return spell(k % 2 == 0 ? binop_phrase(op) : binop_symbol(op));
}

static void test_precedence_pairs(TestState *ts) {
    int a, b;
    unsigned k = 0;
    size_t nfail = 0;
    for (a = BIN_NONE + 1; a < BIN_COUNT_; a++) {
        for (b = BIN_NONE + 1; b < BIN_COUNT_; b++, k++) {
            BinOp A = (BinOp)a, B = (BinOp)b;
            OpClass ca = binop_class(A), cb = binop_class(B);
            bool left = binop_prec(A) >= binop_prec(B); /* every infix row is left-assoc or non-assoc */
            bool cmp_a = ca == OPC_REL || ca == OPC_EQ, cmp_b = cb == OPC_REL || cb == OPC_EQ;
            Fixture fx;
            Arena ar;
            const char *src, *got, *want;
            DiagCode code = DIAG_CODE_COUNT;
            unsigned col_a = 46, col_b, col = 0; /* 2:44 is `a`, then " A " */
            arena_init(&ar, 0);
            src = arena_printf(&ar, "a %s b %s c", op_spelling(A, k), op_spelling(B, k + 1));
            col_b = col_a + (unsigned)strlen(op_spelling(A, k)) + 3;
            if (left)
                want = arena_printf(&ar, "(binary %s (binary %s (name a) (name b)) (name c))", binop_name(B),
                                    binop_name(A));
            else
                want = arena_printf(&ar, "(binary %s (name a) (binary %s (name b) (name c)))", binop_name(A),
                                    binop_name(B));
            if (cmp_a && cmp_b) {
                code = DIAG_E0402; /* at the outer comparison */
                col = left ? col_b : col_a;
            } else if ((cmp_a && cb == OPC_BITWISE) || (ca == OPC_BITWISE && cmp_b)) {
                code = DIAG_E0405; /* at the bitwise operator */
                col = ca == OPC_BITWISE ? col_a : col_b;
            } else if ((A == BIN_LAND && B == BIN_LOR) || (A == BIN_LOR && B == BIN_LAND)) {
                code = DIAG_W0406; /* at the && */
                col = A == BIN_LAND ? col_a : col_b;
            }
            got = expr_dump(&fx, src, STD_T2, false);
            if (!got || strcmp(got, want) != 0) {
                if (nfail++ < 10) fprintf(stderr, "`%s`: got %s, want %s\n", src, got ? got : "(none)", want);
                CHECK(ts, false);
            }
            if (code == DIAG_CODE_COUNT)
                expect_none(ts, &fx, src);
            else
                expect_one(ts, &fx, code, 2, col, src);
            compiler_free(&fx.c);
            arena_free(&ar);
        }
    }
    /* prefix binds tighter than every infix operator, and is right-assoc */
    {
        static const struct {
            const char *src, *want;
        } cases[] = {
            {"GET DOWN a YOU'RE FIRED b", "(binary mul (unary neg (name a)) (name b))"},
            {"- a * b", "(binary mul (unary neg (name a)) (name b))"},
            {"NOT TO BE a KNOCK KNOCK b", "(binary land (unary not (name a)) (name b))"},
            {"! ! a", "(unary not (unary not (name a)))"},
            {"~ - a", "(unary bitnot (unary neg (name a)))"},
            {"TONIGHT HELL FREEZES OVER GET DOWN a", "(unary bitnot (unary neg (name a)))"},
            {"a - - b", "(binary sub (name a) (unary neg (name b)))"},
            {"a GET DOWN GET DOWN b", "(binary sub (name a) (unary neg (name b)))"},
            {"a * (b + c)", "(binary mul (name a) (paren (binary add (name b) (name c))))"},
            {"((a))", "(paren (paren (name a)))"},
            {"(a < b) < c", "(binary lt (paren (binary lt (name a) (name b))) (name c))"},
            {"(a THEY WERE ALL BAD b) == c", "(binary eq (paren (binary bitand (name a) (name b))) (name c))"},
            {"a || (b && c)", "(binary lor (name a) (paren (binary land (name b) (name c))))"},
            {"a - b - c", "(binary sub (binary sub (name a) (name b)) (name c))"},
            {"a WHAT A HOTHEAD b EVERYBODY CHILL c", "(binary shr (binary shl (name a) (name b)) (name c))"},
            {"a + b << c & d ^ e | f", "(binary bitor (binary bitxor (binary bitand (binary shl (binary add (name a) "
                                       "(name b)) (name c)) (name d)) (name e)) (name f))"},
        };
        size_t i;
        for (i = 0; i < sizeof cases / sizeof cases[0]; i++) {
            Fixture fx;
            const char *got = expr_dump(&fx, cases[i].src, STD_T2, false);
            if (!got || strcmp(got, cases[i].want) != 0)
                fprintf(stderr, "`%s`: got %s\n", cases[i].src, got ? got : "(none)");
            CHECK(ts, got && strcmp(got, cases[i].want) == 0);
            expect_none(ts, &fx, cases[i].src);
            compiler_free(&fx.c);
        }
    }
}

/* ---- the minus rule and literals ---------------------------------------------------------- */

static void test_minus_and_literals(TestState *ts) {
    static const struct {
        const char *src, *want;
    } cases[] = {
        {"a -1", "(binary sub (name a) (int 1))"},
        {"a - 1", "(binary sub (name a) (int 1))"},
        {"a-1", "(binary sub (name a) (int 1))"},
        {"a GET DOWN 1", "(binary sub (name a) (int 1))"},
        {"-2147483648", "(int -2147483648)"},
        {"- 5", "(int -5)"},
        {"GET DOWN 5", "(int -5)"},
        {"-(5)", "(unary neg (paren (int 5)))"},
        {"--5", "(unary neg (int -5))"},
        {"-9223372036854775808", "(int -9223372036854775808)"},
        {"18446744073709551615", "(int 18446744073709551615)"},
        {"0xFF", "(int 255 hex)"},
        {"-0x80", "(int -128 hex)"},
        {"0b1010", "(int 10 bin)"},
        {"1_000_000", "(int 1000000)"},
        {"'A'", "(char 65)"},
        {"'\\n'", "(char 10)"},
        {"-'A'", "(unary neg (char 65))"},
        {"@NO PROBLEMO", "(bool true)"},
        {"@I LIED", "(bool false)"},
        {"\"ab\" \"cd\"", "(string \"abcd\")"},
        {"BULLSHIT GET UP CHILL", "(binary add (name BULLSHIT) (name CHILL))"},
    };
    size_t i;
    for (i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        Fixture fx;
        const char *got = expr_dump(&fx, cases[i].src, STD_T2, false);
        if (!got || strcmp(got, cases[i].want) != 0) fprintf(stderr, "`%s`: got %s\n", cases[i].src, got ? got : "(none)");
        CHECK(ts, got && strcmp(got, cases[i].want) == 0);
        expect_none(ts, &fx, cases[i].src);
        compiler_free(&fx.c);
    }
    /* the folded literal: span from the '-', no legacy marking, value unused */
    {
        Fixture fx;
        const Stmt *s;
        parse_t2(&fx, "IT'S SHOWTIME\nGET TO THE CHOPPER x HERE IS MY INVITATION -2147483648\nYOU HAVE BEEN TERMINATED\n");
        s = main_stmt(&fx, 0);
        CHECK(ts, s && s->kind == STMT_ASSIGN && s->assign.value->kind == EXPR_INT);
        if (s && s->kind == STMT_ASSIGN && s->assign.value->kind == EXPR_INT) {
            const Expr *e = s->assign.value;
            CHECK(ts, e->int_lit.negative && e->int_lit.magnitude == 2147483648u && !e->int_lit.legacy);
            CHECK(ts, e->int_lit.form == INTLIT_DEC && e->int_lit.value == 0);
            CHECK(ts, span_at(&fx, e->span, 2, 44, 11));
        }
        compiler_free(&fx.c);
    }
    /* the legacy atom list keeps the 1.x rule: `a -1` is two arguments */
    {
        Fixture fx;
        parse_t2(&fx, "IT'S SHOWTIME\nDO IT NOW f a -1\nDO IT NOW f(a -1)\nYOU HAVE BEEN TERMINATED\n");
        expect_none(ts, &fx, "atom list minus");
        CHECK_STR(ts, ast_text(&fx),
                  "(module \"m2.arnoldc\"\n"
                  "  (main @1:1\n"
                  "    (call-stmt @2:1 (call legacy (name f) (name a) (int -1)))\n"
                  "    (call-stmt @3:1 (call paren (name f) (binary sub (name a) (int 1))))))\n");
        compiler_free(&fx.c);
    }
}

/* ---- ternary --------------------------------------------------------------------------------- */

static void test_ternary(TestState *ts) {
    Fixture fx;
    const Stmt *s;
    const char *got;
    /* §4.4: the GET UP 1 belongs to the else branch */
    parse_t2(&fx, "IT'S SHOWTIME\nGET TO THE CHOPPER y HERE IS MY INVITATION IF IT BLEEDS c WE CAN KILL IT a BULLSHIT b "
                  "GET UP 1\nYOU HAVE BEEN TERMINATED\n");
    expect_none(ts, &fx, "ternary extent");
    CHECK_STR(ts, ast_text(&fx),
              "(module \"m2.arnoldc\"\n"
              "  (main @1:1\n"
              "    (assign @2:1 one-line (name y) (ternary (name c) (name a) (binary add (name b) (int 1))))))\n");
    s = main_stmt(&fx, 0);
    if (s && s->kind == STMT_ASSIGN && s->assign.value->kind == EXPR_TERNARY) {
        const Expr *t = s->assign.value;
        CHECK(ts, span_at(&fx, t->ternary.if_span, 2, 44, 12));
        CHECK(ts, span_at(&fx, t->ternary.then_span, 2, 59, 14));
        CHECK(ts, span_at(&fx, t->ternary.else_span, 2, 76, 8));
        CHECK(ts, span_at(&fx, t->span, 2, 44, 51)); /* through `1` */
    } else {
        CHECK(ts, false);
    }
    compiler_free(&fx.c);

    {
        static const struct {
            const char *src, *want;
        } cases[] = {
            /* nested in the else branch (right-assoc) and in the middle */
            {"IF IT BLEEDS a WE CAN KILL IT b BULLSHIT IF IT BLEEDS c WE CAN KILL IT d BULLSHIT e",
             "(ternary (name a) (name b) (ternary (name c) (name d) (name e)))"},
            {"IF IT BLEEDS a WE CAN KILL IT IF IT BLEEDS b WE CAN KILL IT c BULLSHIT d BULLSHIT e",
             "(ternary (name a) (ternary (name b) (name c) (name d)) (name e))"},
            /* full expressions in every part */
            {"IF IT BLEEDS a < b KNOCK KNOCK c WE CAN KILL IT a + 1 BULLSHIT b * 2",
             "(ternary (binary land (binary lt (name a) (name b)) (name c)) (binary add (name a) (int 1)) "
             "(binary mul (name b) (int 2)))"},
            /* BULLSHIT is a name in operand position, the separator in infix position */
            {"IF IT BLEEDS BULLSHIT WE CAN KILL IT BULLSHIT BULLSHIT BULLSHIT",
             "(ternary (name BULLSHIT) (name BULLSHIT) (name BULLSHIT))"},
            /* parenthesised as an operand: fine */
            {"x GET UP (IF IT BLEEDS c WE CAN KILL IT a BULLSHIT b) GET UP 1",
             "(binary add (binary add (name x) (paren (ternary (name c) (name a) (name b)))) (int 1))"},
        };
        size_t i;
        for (i = 0; i < sizeof cases / sizeof cases[0]; i++) {
            got = expr_dump(&fx, cases[i].src, STD_T2, false);
            if (!got || strcmp(got, cases[i].want) != 0) fprintf(stderr, "`%s`: got %s\n", cases[i].src, got ? got : "(none)");
            CHECK(ts, got && strcmp(got, cases[i].want) == 0);
            expect_none(ts, &fx, cases[i].src);
            compiler_free(&fx.c);
        }
    }

    /* E0408: an unparenthesised ternary operand, with the parenthesising fix-it */
    got = expr_dump(&fx, "x GET UP IF IT BLEEDS c WE CAN KILL IT a BULLSHIT b", STD_T2, false);
    expect_one(ts, &fx, DIAG_E0408, 2, 53, "E0408 rhs");
    CHECK_STR(ts, got, "(binary add (name x) (ternary (name c) (name a) (name b)))");
    if (ndiags(&fx) == 1) {
        const Diagnostic *d = fx.c.diag.diags[0];
        CHECK(ts, vec_len(d->fixits) == 2);
        if (vec_len(d->fixits) == 2) {
            CHECK(ts, span_at(&fx, d->fixits[0].span, 2, 53, 0) && strcmp(d->fixits[0].replacement, "(") == 0);
            CHECK(ts, span_at(&fx, d->fixits[1].span, 2, 95, 0) && strcmp(d->fixits[1].replacement, ")") == 0);
        }
    }
    compiler_free(&fx.c);
    expr_dump(&fx, "NOT TO BE IF IT BLEEDS c WE CAN KILL IT a BULLSHIT b", STD_T2, false);
    expect_one(ts, &fx, DIAG_E0408, 2, 54, "E0408 prefix");
    compiler_free(&fx.c);
    expr_dump(&fx, "a KNOCK KNOCK IF IT BLEEDS c WE CAN KILL IT a BULLSHIT b", STD_T2, false);
    expect_one(ts, &fx, DIAG_E0408, 2, 58, "E0408 logical");
    compiler_free(&fx.c);

    /* E0116: incomplete ternaries, then parsing goes on */
    parse_t2(&fx, "IT'S SHOWTIME\nTALK TO THE HAND IF IT BLEEDS a WE CAN KILL IT b\n"
                  "TALK TO THE HAND IF IT BLEEDS a b BULLSHIT c\nTALK TO THE HAND 1\nYOU HAVE BEEN TERMINATED\n");
    {
        static const WantDiag want[] = {{DIAG_E0116, 2, 49}, {DIAG_E0116, 3, 33}};
        expect_diags(ts, &fx, want, 2, "E0116");
        CHECK(ts, main_len(&fx) == 3 && main_stmt(&fx, 2)->kind == STMT_PRINT);
    }
    compiler_free(&fx.c);
}

/* ---- casts, intrinsics, types ---------------------------------------------------------------- */

static void test_casts_and_types(TestState *ts) {
    Fixture fx;
    const Stmt *s;
    static const struct {
        const char *src, *want;
    } cases[] = {
        {"I'M A COP YOU IDIOT(i64, y)", "(cast (type i64) (name y))"},
        {"I'M A COP YOU IDIOT(BIG MISTAKE, y GET UP 1)", "(cast (type i64 BIG_MISTAKE) (binary add (name y) (int 1)))"},
        {"I'M A COP YOU IDIOT(u8, 300)", "(cast (type u8) (int 300))"},
        {"I'M A COP YOU IDIOT(TRUE LIES, I'M A COP YOU IDIOT(MILK IS FOR BABIES, -1))",
         "(cast (type bool TRUE_LIES) (cast (type i8 MILK_IS_FOR_BABIES) (int -1)))"},
        {"I'M A COP YOU IDIOT(YOU'RE ONE UGLY MOTHERFUCKER, a) * 2",
         "(binary mul (cast (type i32 YOURE_ONE_UGLY_MOTHERFUCKER) (name a)) (int 2))"},
        {"I'M A COP YOU IDIOT(int,\n y)", "(cast (type int) (name y))"},
        {"@min(i8)", "(@min (type i8))"},
        {"@max(u64) - @min(BIG MISTAKE)", "(binary sub (@max (type u64)) (@min (type i64 BIG_MISTAKE)))"},
        {"I'M A COP YOU IDIOT(mystery, y)", "(cast (type mystery) (name y))"}, /* E0305 is sema's */
    };
    size_t i;
    for (i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        const char *got = expr_dump(&fx, cases[i].src, STD_T2, false);
        const char *want = cases[i].want;
        if (!got || strcmp(got, want) != 0) fprintf(stderr, "`%s`: got %s\n", cases[i].src, got ? got : "(none)");
        CHECK(ts, got && strcmp(got, want) == 0);
        expect_none(ts, &fx, cases[i].src);
        compiler_free(&fx.c);
    }
    /* cast spans */
    parse_t2(&fx, "IT'S SHOWTIME\nTALK TO THE HAND I'M A COP YOU IDIOT(BIG MISTAKE, y)\nYOU HAVE BEEN TERMINATED\n");
    s = main_stmt(&fx, 0);
    CHECK(ts, s && s->kind == STMT_PRINT && s->print.args[0]->kind == EXPR_CAST);
    if (s && s->kind == STMT_PRINT && s->print.args[0]->kind == EXPR_CAST) {
        const Expr *c = s->print.args[0];
        CHECK(ts, span_at(&fx, c->span, 2, 18, 35));
        CHECK(ts, span_at(&fx, c->cast.kw_span, 2, 18, 19));
        CHECK(ts, span_at(&fx, c->cast.to->span, 2, 38, 11) && c->cast.to->alias == TK_BIG_MISTAKE);
        CHECK(ts, c->cast.to->type == NULL);
    }
    compiler_free(&fx.c);

    /* errors */
    parse_t2(&fx, "IT'S SHOWTIME\n"
                  "TALK TO THE HAND I'M A COP YOU IDIOT i64, y\n"   /* 2: E0101 ( */
                  "TALK TO THE HAND I'M A COP YOU IDIOT(, y)\n"     /* 3: E0114 */
                  "TALK TO THE HAND I'M A COP YOU IDIOT(i64 y)\n"   /* 4: E0101 , */
                  "TALK TO THE HAND I'M A COP YOU IDIOT(i64, y\n"   /* 5: E0113 */
                  "TALK TO THE HAND @min(5)\n"                      /* 6: E0114 */
                  "TALK TO THE HAND @min(i8\n"                      /* 7: E0113 */
                  "TALK TO THE HAND @frobnicate(i8)\n"              /* 8: E0009 */
                  "TALK TO THE HAND @va_arg(i8)\n"                  /* 9: E0199 (M6; @align_of is M5) */
                  "TALK TO THE HAND I'M A COP YOU IDIOT(*, y)\n"    /* 10: E0114 (M4: `*i8` is a type) */
                  "TALK TO THE HAND I'M A COP YOU IDIOT([4 i8, y)\n" /* 11: E0122 (M4: `[4]i8` is a type) */
                  "TALK TO THE HAND I'M A COP YOU IDIOT(fn(i8), y)\n" /* 12: E0129 (M5: fn types) */
                  "TALK TO THE HAND (a\n"                           /* 13: E0113 */
                  "TALK TO THE HAND 1\nYOU HAVE BEEN TERMINATED\n");
    {
        static const WantDiag want[] = {{DIAG_E0101, 2, 38}, {DIAG_E0114, 3, 38}, {DIAG_E0101, 4, 42},
                                        {DIAG_E0113, 5, 44}, {DIAG_E0114, 6, 23}, {DIAG_E0113, 7, 25},
                                        {DIAG_E0009, 8, 18}, {DIAG_E0199, 9, 18}, {DIAG_E0114, 10, 39},
                                        {DIAG_E0122, 11, 41}, {DIAG_E0129, 12, 44}, {DIAG_E0113, 13, 20}};
        expect_diags(ts, &fx, want, sizeof want / sizeof want[0], "cast errors");
        CHECK(ts, main_len(&fx) == 13 && main_stmt(&fx, 12)->kind == STMT_PRINT);
        /* E0113 fix-it: insert `)` after the operand */
        if (ndiags(&fx) == 12) {
            const Diagnostic *d = fx.c.diag.diags[11];
            CHECK(ts, vec_len(d->fixits) == 1 && strcmp(d->fixits[0].replacement, ")") == 0);
            CHECK(ts, vec_len(d->labels) == 1 && span_at(&fx, d->labels[0].span, 13, 18, 1));
        }
    }
    compiler_free(&fx.c);

    /* declarations with types */
    parse_t2(&fx, "IT'S SHOWTIME\n"
                  "HEY CHRISTMAS TREE a: i64 YOU SET US UP 5\n"
                  "HEY CHRISTMAS TREE b: u8\n"
                  "HEY CHRISTMAS TREE c YOU SET US UP a GET UP 1\n"
                  "HEY CHRISTMAS TREE d: TRUE LIES\n"
                  "YOU SET US UP @NO PROBLEMO\n"
                  "HEY CHRISTMAS TREE e : YOU'RE ONE UGLY MOTHERFUCKER YOU SET US UP 70000\n"
                  "HEY CHRISTMAS TREE f: usize\n"
                  "YOU SET US UP 3000000000\n"
                  "YOU HAVE BEEN TERMINATED\n");
    expect_none(ts, &fx, "typed declarations");
    CHECK_STR(ts, ast_text(&fx),
              "(module \"m2.arnoldc\"\n"
              "  (main @1:1\n"
              "    (decl @2:1 a (type i64) (int 5))\n"
              "    (decl @3:1 b (type u8))\n"
              "    (decl @4:1 c (binary add (name a) (int 1)))\n"
              "    (decl @5:1 d (type bool TRUE_LIES) (bool true))\n"
              "    (decl @7:1 e (type i32 YOURE_ONE_UGLY_MOTHERFUCKER) (int 70000))\n"
              "    (decl @8:1 f (type usize) (int 3000000000))))\n");
    s = main_stmt(&fx, 0);
    if (s && s->kind == STMT_DECL) {
        CHECK(ts, !s->decl.init_next_line && span_at(&fx, s->decl.colon_span, 2, 21, 1));
        CHECK(ts, span_at(&fx, s->decl.init_span, 2, 27, 13));
        CHECK(ts, !s->decl.init->int_lit.legacy); /* same-line: an ArnoldC 2 form */
    }
    s = main_stmt(&fx, 3);
    if (s && s->kind == STMT_DECL) CHECK(ts, s->decl.init_next_line && !s->decl.init->int_lit.legacy);
    s = main_stmt(&fx, 5); /* a typed two-line init is not a 1.x slot: no E0008 */
    if (s && s->kind == STMT_DECL) CHECK(ts, !s->decl.init->int_lit.legacy);
    compiler_free(&fx.c);

    parse_t2(&fx, "IT'S SHOWTIME\nHEY CHRISTMAS TREE a:\nHEY CHRISTMAS TREE b: 5 YOU SET US UP 1\n"
                  "HEY CHRISTMAS TREE c: [3 i32\nHEY CHRISTMAS TREE d: i32 5\nYOU SET US UP 1\n"
                  "HEY CHRISTMAS TREE e: const const i32\nTALK TO THE HAND 1\nYOU HAVE BEEN TERMINATED\n");
    {
        /* M4: `*i32` and `const i32` are types (the old E0199 cases) */
        static const WantDiag want[] = {{DIAG_E0114, 2, 22}, {DIAG_E0114, 3, 23}, {DIAG_E0122, 4, 26},
                                        {DIAG_E0102, 5, 27}, {DIAG_E0101, 7, 29}};
        expect_diags(ts, &fx, want, 5, "declaration errors");
        CHECK(ts, main_len(&fx) == 6 && main_stmt(&fx, 5)->kind == STMT_PRINT);
    }
    compiler_free(&fx.c);
}

/* ---- assignment statements ---------------------------------------------------------------------- */

static void test_assignments(TestState *ts) {
    Fixture fx;
    const Stmt *s;
    size_t i;
    /* §4.4: one line has C precedence, a chain folds top to bottom */
    parse_t2(&fx, "IT'S SHOWTIME\n"
                  "GET TO THE CHOPPER x HERE IS MY INVITATION a GET UP b YOU'RE FIRED c\n"
                  "GET TO THE CHOPPER x\nHERE IS MY INVITATION a\nGET UP b\nYOU'RE FIRED c\nENOUGH TALK\n"
                  "GET TO THE CHOPPER x GET UP 1\n"
                  "GET TO THE CHOPPER mask COOL PARTY FLAG_X\n"
                  "GET TO THE CHOPPER x + 1\n"
                  "IT'S TURBO TIME i\n"
                  "HE'LL LIVE i\n"
                  "YOU HAVE BEEN TERMINATED\n");
    expect_none(ts, &fx, "assignment forms");
    CHECK_STR(ts, ast_text(&fx),
              "(module \"m2.arnoldc\"\n"
              "  (main @1:1\n"
              "    (assign @2:1 one-line (name x) (binary add (name a) (binary mul (name b) (name c))))\n"
              "    (assign @3:1 chain (name x) (chain (name a) (add (name b)) (mul (name c))))\n"
              "    (assign @8:1 compound-add (name x) (int 1))\n"
              "    (assign @9:1 compound-bitor (name mask) (name FLAG_X))\n"
              "    (assign @10:1 compound-add (name x) (int 1))\n"
              "    (assign @11:1 inc (name i))\n"
              "    (assign @12:1 dec (name i))))\n");
    s = main_stmt(&fx, 0);
    if (s && s->kind == STMT_ASSIGN) {
        CHECK(ts, s->assign.form == ASSIGN_ONE_LINE && span_at(&fx, s->assign.op_span, 2, 22, 21));
        CHECK(ts, s->assign.value->kind == EXPR_BINARY && span_at(&fx, s->span, 2, 1, 68));
    }
    s = main_stmt(&fx, 2);
    if (s && s->kind == STMT_ASSIGN)
        CHECK(ts, s->assign.form == ASSIGN_COMPOUND && s->assign.op == BIN_ADD &&
                      span_at(&fx, s->assign.op_span, 8, 22, 6) && !s->assign.value->int_lit.legacy);
    s = main_stmt(&fx, 5);
    if (s && s->kind == STMT_ASSIGN)
        CHECK(ts, s->assign.form == ASSIGN_INC && s->assign.op == BIN_ADD && s->assign.value == NULL &&
                      span_at(&fx, s->assign.op_span, 11, 1, 15) && span_at(&fx, s->assign.target->span, 11, 17, 1));
    s = main_stmt(&fx, 6);
    if (s && s->kind == STMT_ASSIGN) CHECK(ts, s->assign.form == ASSIGN_DEC && s->assign.op == BIN_SUB);
    compiler_free(&fx.c);

    /* every operator after the target: compound (arith, bitwise, shift) or E0115 */
    for (i = 0; i < NOPS; i++) {
        const OpRow *r = &op_rows[i];
        Arena a;
        const char *src;
        if (!r->infix) continue;
        arena_init(&a, 0);
        src = in_main(&a, arena_printf(&a, "GET TO THE CHOPPER x %s 3\nTALK TO THE HAND x", spell(r->tok)));
        parse_t2(&fx, src);
        if (binop_compound_ok(r->bin)) {
            const char *want = arena_printf(&a, "(assign @2:1 compound-%s (name x) (int 3))", binop_name(r->bin));
            expect_none(ts, &fx, src);
            CHECK(ts, strstr(ast_text(&fx), want) != NULL);
        } else {
            expect_one(ts, &fx, DIAG_E0115, 2, 22, src);
            if (ndiags(&fx) == 1) {
                const Diagnostic *d = fx.c.diag.diags[0];
                CHECK(ts, vec_len(d->fixits) == 1 &&
                              strcmp(d->fixits[0].replacement, "HERE IS MY INVITATION x ") == 0 &&
                              span_at(&fx, d->fixits[0].span, 2, 22, 0));
            }
            CHECK(ts, main_len(&fx) == 2 && main_stmt(&fx, 1)->kind == STMT_PRINT);
        }
        compiler_free(&fx.c);
        arena_free(&a);
    }

    /* W0411: a compound right-hand side with a lower-precedence operator */
    parse_t2(&fx, "IT'S SHOWTIME\n"
                  "GET TO THE CHOPPER x YOU'RE FIRED c GET UP 1\n"                         /* W0411 */
                  "GET TO THE CHOPPER x YOU'RE FIRED (c GET UP 1)\n"                       /* none */
                  "GET TO THE CHOPPER x GET UP c YOU'RE FIRED 2\n"                         /* none */
                  "GET TO THE CHOPPER x GET UP c GET UP 2\n"                               /* none */
                  "GET TO THE CHOPPER x << IF IT BLEEDS c WE CAN KILL IT 1 BULLSHIT 2\n"  /* W0411 */
                  "GET TO THE CHOPPER x THEY WERE ALL BAD c COOL PARTY 1\n"                /* W0411 */
                  "YOU HAVE BEEN TERMINATED\n");
    {
        static const WantDiag want[] = {{DIAG_W0411, 2, 37}, {DIAG_W0411, 6, 25}, {DIAG_W0411, 7, 42}};
        expect_diags(ts, &fx, want, 3, "W0411");
        if (ndiags(&fx) == 3) {
            const Diagnostic *d = fx.c.diag.diags[0];
            CHECK(ts, strstr(d->msg, "this is `x YOU'RE FIRED (c GET UP 1)`") != NULL);
            CHECK(ts, vec_len(d->fixits) == 2 && span_at(&fx, d->fixits[0].span, 2, 35, 0) &&
                          span_at(&fx, d->fixits[1].span, 2, 45, 0));
        }
    }
    compiler_free(&fx.c);

    /* W0407: a chain step whose operand mixes operators */
    parse_t2(&fx, "IT'S SHOWTIME\nGET TO THE CHOPPER x\n"
                  "HERE IS MY INVITATION a GET UP b\n"  /* the first operand never warns */
                  "YOU'RE FIRED c GET UP 1\n"           /* W0407 */
                  "YOU'RE FIRED (c GET UP 1)\n"
                  "GET DOWN -1\n"
                  "GET UP GET DOWN b\n"
                  "- 2\n"
                  "KNOCK KNOCK IF IT BLEEDS a WE CAN KILL IT b BULLSHIT c\n" /* W0407 */
                  "ENOUGH TALK\nYOU HAVE BEEN TERMINATED\n");
    {
        static const WantDiag want[] = {{DIAG_W0407, 4, 14}, {DIAG_W0407, 9, 13}};
        expect_diags(ts, &fx, want, 2, "W0407");
        if (ndiags(&fx) >= 1) CHECK(ts, strstr(fx.c.diag.diags[0]->msg, "`(a GET UP b) YOU'RE FIRED (c GET UP 1)`") != NULL);
    }
    CHECK_STR(ts, ast_text(&fx),
              "(module \"m2.arnoldc\"\n"
              "  (main @1:1\n"
              "    (assign @2:1 chain (name x) (chain (binary add (name a) (name b)) (mul (binary add (name c) "
              "(int 1))) (mul (paren (binary add (name c) (int 1)))) (sub (int -1)) (add (unary neg (name b))) "
              "(sub (int 2)) (land (ternary (name a) (name b) (name c)))))))\n");
    compiler_free(&fx.c);

    /* errors after GET TO THE CHOPPER x */
    parse_t2(&fx, "IT'S SHOWTIME\n"
                  "GET TO THE CHOPPER x y\n"                         /* 2: E0101 */
                  "GET TO THE CHOPPER x HERE IS MY INVITATION\n"     /* 3: E0112 */
                  "GET TO THE CHOPPER x GET UP\n"                    /* 4: E0112 */
                  "GET TO THE CHOPPER 5 HERE IS MY INVITATION 2\n"    /* 5: E0120 (M4) */
                  "GET TO THE CHOPPER &p HERE IS MY INVITATION 2\n"  /* 6: E0120 (M4) */
                  "IT'S TURBO TIME\n"                                /* 7: E0107 */
                  "HE'LL LIVE x 1\n"                                 /* 8: E0102 */
                  "GET TO THE CHOPPER x HERE IS MY INVITATION 1 2\n" /* 9: E0102 */
                  "TALK TO THE HAND 1\nYOU HAVE BEEN TERMINATED\n");
    {
        static const WantDiag want[] = {{DIAG_E0101, 2, 22}, {DIAG_E0112, 3, 43}, {DIAG_E0112, 4, 28},
                                        {DIAG_E0120, 5, 20}, {DIAG_E0120, 6, 20}, {DIAG_E0107, 7, 16},
                                        {DIAG_E0102, 8, 14}, {DIAG_E0102, 9, 46}};
        expect_diags(ts, &fx, want, 8, "assignment errors");
        CHECK(ts, main_len(&fx) == 9 && main_stmt(&fx, 8)->kind == STMT_PRINT);
    }
    compiler_free(&fx.c);
}

/* ---- guidance diagnostics in detail -------------------------------------------------------------- */

static void test_guidance(TestState *ts) {
    Fixture fx;
    const Diagnostic *d;
    /* E0405 with the fix-it for what was meant, the note with C's grouping */
    expr_dump(&fx, "a THEY WERE ALL BAD b YOU ARE NOT YOU YOU ARE ME c", STD_T2, false);
    expect_one(ts, &fx, DIAG_E0405, 2, 46, "E0405");
    if (ndiags(&fx) == 1) {
        d = fx.c.diag.diags[0];
        CHECK(ts, vec_len(d->fixits) == 2 && span_at(&fx, d->fixits[0].span, 2, 44, 0) &&
                      span_at(&fx, d->fixits[1].span, 2, 65, 0));
        CHECK(ts, vec_len(d->labels) == 1 && span_at(&fx, d->labels[0].span, 2, 66, 26));
        CHECK(ts, vec_len(d->notes) == 2 &&
                      strstr(d->notes[0].msg, "`a THEY WERE ALL BAD (b YOU ARE NOT YOU YOU ARE ME c)`") != NULL &&
                      strstr(d->notes[1].msg, "`(a THEY WERE ALL BAD b) YOU ARE NOT YOU YOU ARE ME c`") != NULL);
    }
    compiler_free(&fx.c);
    expr_dump(&fx, "a == b & c", STD_T2, false); /* (a == b) & c: meant a == (b & c) */
    expect_one(ts, &fx, DIAG_E0405, 2, 51, "E0405 lhs");
    if (ndiags(&fx) == 1) {
        d = fx.c.diag.diags[0];
        CHECK(ts, vec_len(d->fixits) == 2 && span_at(&fx, d->fixits[0].span, 2, 49, 0) &&
                      span_at(&fx, d->fixits[1].span, 2, 54, 0));
    }
    compiler_free(&fx.c);
    /* parenthesised either way: no error */
    expr_dump(&fx, "(a & b) == c", STD_T2, false);
    expect_none(ts, &fx, "(a & b) == c");
    compiler_free(&fx.c);
    expr_dump(&fx, "a & (b == c)", STD_T2, false);
    expect_none(ts, &fx, "a & (b == c)");
    compiler_free(&fx.c);
    /* E0402 with the KNOCK KNOCK help */
    expr_dump(&fx, "a < b < c", STD_T2, false);
    expect_one(ts, &fx, DIAG_E0402, 2, 50, "E0402");
    if (ndiags(&fx) == 1) {
        d = fx.c.diag.diags[0];
        CHECK(ts, vec_len(d->labels) == 1 && span_at(&fx, d->labels[0].span, 2, 46, 1));
        CHECK(ts, vec_len(d->notes) >= 1 && strstr(d->notes[0].msg, "`a < b KNOCK KNOCK b < c`") != NULL);
    }
    compiler_free(&fx.c);
    /* W0406 with the fix-it around the && */
    expr_dump(&fx, "a || b && c", STD_T2, false);
    expect_one(ts, &fx, DIAG_W0406, 2, 51, "W0406");
    if (ndiags(&fx) == 1) {
        d = fx.c.diag.diags[0];
        CHECK(ts, vec_len(d->fixits) == 2 && span_at(&fx, d->fixits[0].span, 2, 49, 0) &&
                      span_at(&fx, d->fixits[1].span, 2, 55, 0));
    }
    compiler_free(&fx.c);
    /* E0403: phrases do not cross roles */
    expr_dump(&fx, "YOU'RE FIRED p", STD_T2, false);
    expect_one(ts, &fx, DIAG_E0403, 2, 44, "YOU'RE FIRED p");
    compiler_free(&fx.c);
    expr_dump(&fx, "a THEY WERE ALL BAD THEY WERE ALL BAD b", STD_T2, false);
    expect_one(ts, &fx, DIAG_E0403, 2, 64, "& &");
    compiler_free(&fx.c);
    expr_dump(&fx, "a NOT TO BE b", STD_T2, false);
    expect_one(ts, &fx, DIAG_E0403, 2, 46, "a NOT TO BE b");
    compiler_free(&fx.c);
    expr_dump(&fx, "a ~ b", STD_T2, false);
    expect_one(ts, &fx, DIAG_E0403, 2, 46, "a ~ b");
    compiler_free(&fx.c);
    expr_dump(&fx, "+ a", STD_T2, false);
    expect_one(ts, &fx, DIAG_E0403, 2, 44, "+ a");
    compiler_free(&fx.c);
    /* E0112 and later syntax */
    parse_t2(&fx, "IT'S SHOWTIME\n"
                  "TALK TO THE HAND a GET UP\n"         /* 2: E0112 after GET UP */
                  "TALK TO THE HAND a GET UP TRUE LIES\n" /* 3: E0112, a type */
                  "TALK TO THE HAND @va_rest()\n"       /* 4: E0199 an M6 intrinsic (M5: `(f)(1)` calls) */
                  "TALK TO THE HAND a[1\n"              /* 5: E0122 (M4: `a[1]` indexes) */
                  "TALK TO THE HAND s.I'M A COP YOU IDIOT\n" /* 6: E0107 (M5: `s.GET UP` is s.GET, then UP) */
                  "TALK TO THE HAND *\n"                /* 7: E0112 (M4: `*p` dereferences) */
                  "TALK TO THE HAND a SARAH CONNOR x\n" /* 8: E0403 (M4: `&x` is an address) */
                  "TALK TO THE HAND ()\n"               /* 9: E0112 */
                  "TALK TO THE HAND 1\nYOU HAVE BEEN TERMINATED\n");
    {
        static const WantDiag want[] = {{DIAG_E0112, 2, 26}, {DIAG_E0112, 3, 27}, {DIAG_E0199, 4, 18},
                                        {DIAG_E0122, 5, 21}, {DIAG_E0107, 6, 20}, {DIAG_E0112, 7, 19},
                                        {DIAG_E0403, 8, 20}, {DIAG_E0112, 9, 19}};
        expect_diags(ts, &fx, want, 8, "E0112 / E0199");
        CHECK(ts, main_len(&fx) == 9 && main_stmt(&fx, 8)->kind == STMT_PRINT);
    }
    compiler_free(&fx.c);
    /* W0413 -Wsymbols (off by default) */
    expr_dump(&fx, "a + -b", STD_T2, false);
    expect_none(ts, &fx, "symbols, default");
    compiler_free(&fx.c);
    expr_dump(&fx, "a + -b GET UP 1", STD_T2, true);
    {
        static const WantDiag want[] = {{DIAG_W0413, 2, 46}, {DIAG_W0413, 2, 48}};
        expect_diags(ts, &fx, want, 2, "W0413");
        if (ndiags(&fx) == 2) {
            CHECK(ts, strcmp(fx.c.diag.diags[0]->fixits[0].replacement, "GET UP") == 0);
            /* blanks added where the symbol touched its operand */
            CHECK(ts, strcmp(fx.c.diag.diags[1]->fixits[0].replacement, "GET DOWN ") == 0);
        }
    }
    compiler_free(&fx.c);
}

/* ---- statements: declarations, prints, else-if, comments ------------------------------------------- */

static void test_statements(TestState *ts) {
    Fixture fx;
    const Stmt *s;
    parse_t2(&fx, "IT'S SHOWTIME\n"
                  "TALK TO THE HAND 5\n"
                  "TALK TO THE HAND 5, 6\n"
                  "TALK TO THE HAND (5)\n"
                  "TALK TO THE HAND \"a\" \"b\", x GET UP 1, 'A', @I LIED\n"
                  "WHISPER TO THE HAND \"no newline\"\n"
                  "DILLON! YOU SON OF A BITCH \"to stderr \", 2147483648\n"
                  "TALK TO THE HAND (a GET UP\n  b), c\n"
                  "YOU HAVE BEEN TERMINATED\n");
    expect_none(ts, &fx, "prints");
    CHECK_STR(ts, ast_text(&fx),
              "(module \"m2.arnoldc\"\n"
              "  (main @1:1\n"
              "    (print @2:1 (int 5))\n"
              "    (print @3:1 (int 5) (int 6))\n"
              "    (print @4:1 (paren (int 5)))\n"
              "    (print @5:1 (string \"ab\") (binary add (name x) (int 1)) (char 65) (bool false))\n"
              "    (print @6:1 no-newline (string \"no newline\"))\n"
              "    (print @7:1 stderr (string \"to stderr \") (int 2147483648))\n"
              "    (print @8:1 (paren (binary add (name a) (name b))) (name c))))\n");
    s = main_stmt(&fx, 0);
    CHECK(ts, s && s->print.args[0]->int_lit.legacy && s->print.args[0]->int_lit.value == 5); /* 1.x slot */
    s = main_stmt(&fx, 1);
    CHECK(ts, s && !s->print.args[0]->int_lit.legacy && !s->print.args[1]->int_lit.legacy);
    s = main_stmt(&fx, 2);
    CHECK(ts, s && !s->print.args[0]->int_lit.legacy);
    s = main_stmt(&fx, 3);
    CHECK(ts, s && span_at(&fx, s->print.args[0]->span, 5, 18, 7)); /* the joined strings */
    compiler_free(&fx.c);

    /* a trailing comma does not continue the line (only brackets do) */
    parse_t2(&fx, "IT'S SHOWTIME\nTALK TO THE HAND a,\nTALK TO THE HAND b\nYOU HAVE BEEN TERMINATED\n");
    expect_one(ts, &fx, DIAG_E0112, 2, 20, "trailing comma");
    CHECK(ts, main_len(&fx) == 2 && main_stmt(&fx, 1)->kind == STMT_PRINT);
    compiler_free(&fx.c);

    /* legacy literal rules apply to a lone plain decimal literal in a 1.x
     * slot only */
    parse_t2(&fx, "IT'S SHOWTIME\nTALK TO THE HAND 2147483648\nTALK TO THE HAND -2147483649\n"
                  "TALK TO THE HAND 4294967296 GET UP 1\nTALK TO THE HAND 0xFFFFFFFF\nTALK TO THE HAND 3_000_000_000\n"
                  "DO IT NOW f 0xFFFFFFFF 7\nYOU HAVE BEEN TERMINATED\n");
    {
        static const WantDiag want[] = {{DIAG_E0008, 2, 18}, {DIAG_E0008, 3, 18}};
        expect_diags(ts, &fx, want, 2, "legacy E0008");
        s = main_stmt(&fx, 3);
        CHECK(ts, s && s->kind == STMT_PRINT && !s->print.args[0]->int_lit.legacy);
        s = main_stmt(&fx, 5);
        if (s && s->kind == STMT_CALL) {
            CHECK(ts, !s->call.call->call.args[0]->int_lit.legacy && s->call.call->call.args[0]->int_lit.form == INTLIT_HEX);
            CHECK(ts, s->call.call->call.args[1]->int_lit.legacy && s->call.call->call.args[1]->int_lit.value == 7);
        } else {
            CHECK(ts, false);
        }
    }
    compiler_free(&fx.c);

    /* else-if chains */
    parse_t2(&fx, "IT'S SHOWTIME\n"
                  "BECAUSE I'M GOING TO SAY PLEASE a\nTALK TO THE HAND 1\n"
                  "BULLSHIT BECAUSE I'M GOING TO SAY PLEASE a > 1\nTALK TO THE HAND 2\n"
                  "BULLSHIT BECAUSE I'M GOING TO SAY PLEASE b\n"
                  "BULLSHIT\nTALK TO THE HAND 3\n"
                  "YOU HAVE NO RESPECT FOR LOGIC\n"
                  "BECAUSE I'M GOING TO SAY PLEASE 1\n"
                  "BULLSHIT BECAUSE I'M GOING TO SAY PLEASE 2\nTALK TO THE HAND 4\n"
                  "YOU HAVE NO RESPECT FOR LOGIC\n"
                  "YOU HAVE BEEN TERMINATED\n");
    expect_none(ts, &fx, "else-if");
    CHECK_STR(ts, ast_text(&fx),
              "(module \"m2.arnoldc\"\n"
              "  (main @1:1\n"
              "    (if @2:1 (name a)\n"
              "      (then\n"
              "        (print @3:1 (int 1)))\n"
              "      (else @4:1\n"
              "        (if @4:1 else-if (binary gt (name a) (int 1))\n"
              "          (then\n"
              "            (print @5:1 (int 2)))\n"
              "          (else @6:1\n"
              "            (if @6:1 else-if (name b)\n"
              "              (then)\n"
              "              (else @7:1\n"
              "                (print @8:1 (int 3))))))))\n"
              "    (if @10:1 (int 1)\n"
              "      (then)\n"
              "      (else @11:1\n"
              "        (if @11:1 else-if (int 2)\n"
              "          (then\n"
              "            (print @12:1 (int 4))))))))\n");
    s = main_stmt(&fx, 0);
    if (s && s->kind == STMT_IF) {
        const Stmt *a1 = s->if_.else_block.stmts[0];
        const Stmt *a2 = a1->if_.else_block.stmts[0];
        CHECK(ts, !s->if_.is_else_if && a1->if_.is_else_if && a2->if_.is_else_if);
        CHECK(ts, span_at(&fx, s->if_.end_span, 9, 1, 29) && span_at(&fx, a1->if_.end_span, 9, 1, 29) &&
                      span_at(&fx, a2->if_.end_span, 9, 1, 29));
        CHECK(ts, span_at(&fx, s->if_.else_span, 4, 1, 40) && span_at(&fx, a2->if_.else_span, 7, 1, 8));
        CHECK(ts, span_at(&fx, a1->span, 4, 1, 46));
        CHECK(ts, a1->if_.cond->kind == EXPR_BINARY && a2->if_.cond->kind == EXPR_NAME);
        CHECK(ts, s->if_.then_block.span.lo == s->span.lo && s->if_.else_block.span.hi == s->if_.end_span.hi);
        CHECK(ts, a2->if_.else_block.span.lo == a2->if_.else_span.lo);
    } else {
        CHECK(ts, false);
    }
    s = main_stmt(&fx, 1);
    if (s && s->kind == STMT_IF) CHECK(ts, s->if_.cond->int_lit.legacy && s->if_.else_block.stmts[0]->if_.cond->int_lit.legacy);
    compiler_free(&fx.c);

    /* stray else-ifs, and one unwinding a nested loop */
    parse_t2(&fx, "IT'S SHOWTIME\n"
                  "BULLSHIT BECAUSE I'M GOING TO SAY PLEASE a\nTALK TO THE HAND 1\n"
                  "BECAUSE I'M GOING TO SAY PLEASE a\nBULLSHIT\nBULLSHIT BECAUSE I'M GOING TO SAY PLEASE b\n"
                  "YOU HAVE NO RESPECT FOR LOGIC\n"
                  "BECAUSE I'M GOING TO SAY PLEASE a\nSTICK AROUND b\nBULLSHIT BECAUSE I'M GOING TO SAY PLEASE c\n"
                  "TALK TO THE HAND 2\nYOU HAVE NO RESPECT FOR LOGIC\n"
                  "YOU HAVE BEEN TERMINATED\n");
    {
        static const WantDiag want[] = {{DIAG_E0101, 2, 1}, {DIAG_E0101, 6, 1}, {DIAG_E0103, 9, 1}};
        expect_diags(ts, &fx, want, 3, "stray else-if");
        s = main_stmt(&fx, 2);
        CHECK(ts, s && s->kind == STMT_IF && s->if_.has_else &&
                      s->if_.else_block.stmts[0]->kind == STMT_IF && s->if_.else_block.stmts[0]->if_.is_else_if);
    }
    compiler_free(&fx.c);

    /* SHUT UP comments: whole lines (anywhere a blank line may be) and
     * after a complete statement */
    parse_t2(&fx, "SHUT UP top level\n"
                  "IT'S SHOWTIME SHUT UP after the opener\n"
                  "SHUT UP leading\n"
                  "HEY CHRISTMAS TREE x\n"
                  "SHUT UP between the two lines\n"
                  "YOU SET US UP 1 SHUT UP initial value\n"
                  "GET TO THE CHOPPER x SHUT UP chain\n"
                  "SHUT UP inside\n"
                  "HERE IS MY INVITATION x SHUT UP it's fine: 'quotes' too\n"
                  "SHUT UP inside\n"
                  "GET UP 1\n"
                  "ENOUGH TALK SHUT UP done\n"
                  "GET YOUR ASS TO MARS x\n"
                  "SHUT UP in between\n"
                  "DO IT NOW f x // a call\n"
                  "TALK TO THE HAND x SHUT UP print\n"
                  "YOU HAVE BEEN TERMINATED\n"
                  "SHUT UP the end\n"
                  "LISTEN TO ME VERY CAREFULLY f\n"
                  "SHUT UP in the header\n"
                  "I NEED YOUR CLOTHES YOUR BOOTS AND YOUR MOTORCYCLE a\n"
                  "SHUT UP in the header\n"
                  "GIVE THESE PEOPLE AIR\n"
                  "I'LL BE BACK a SHUT UP return\n"
                  "HASTA LA VISTA, BABY\n");
    expect_none(ts, &fx, "SHUT UP comments");
    CHECK_STR(ts, ast_text(&fx),
              "(module \"m2.arnoldc\"\n"
              "  (main @2:1\n"
              "    (decl @4:1 x (int 1))\n"
              "    (assign @7:1 chain (name x) (chain (name x) (add (int 1))))\n"
              "    (call-stmt @13:1 (target (name x)) (call legacy (name f) (name x)))\n"
              "    (print @16:1 (name x)))\n"
              "  (func @19:1 f (params a) (returns) legacy\n"
              "    (return @24:1 (name a))))\n");
    compiler_free(&fx.c);

    /* ... but in a legacy atom list SHUT UP is re-split like any phrase */
    parse_t2(&fx, "IT'S SHOWTIME\nDO IT NOW f SHUT UP x\nYOU HAVE BEEN TERMINATED\n");
    expect_one(ts, &fx, DIAG_W0001, 2, 13, "SHUT UP re-split");
    CHECK_STR(ts, ast_text(&fx),
              "(module \"m2.arnoldc\"\n"
              "  (main @1:1\n"
              "    (call-stmt @2:1 (call legacy resplit (name f) (name SHUT) (name UP) (name x)))))\n");
    compiler_free(&fx.c);

    /* new phrases in an atom list are re-split too (both dialects) */
    parse_t1(&fx, "IT'S SHOWTIME\nDO IT NOW f TRUE LIES NOT TO BE\nYOU HAVE BEEN TERMINATED\n");
    expect_one(ts, &fx, DIAG_W0001, 2, 13, "new phrases re-split");
    CHECK_STR(ts, ast_text(&fx),
              "(module \"m2.arnoldc\"\n"
              "  (main @1:1\n"
              "    (call-stmt @2:1 (call legacy resplit (name f) (name TRUE) (name LIES) (name NOT) (name TO) "
              "(name BE)))))\n");
    compiler_free(&fx.c);
}

/* ---- --std=t1: every ArnoldC 2 form is one E0109 ------------------------------------------------------ */

typedef struct T1Case {
    const char *line;   /* one statement line inside main */
    unsigned col;       /* E0109 column on line 2 */
    bool t2_error;      /* an error in the default dialect too */
} T1Case;

static void test_t1_rejections(TestState *ts) {
    static const T1Case cases[] = {
        {"HEY CHRISTMAS TREE x: i32", 21, false},
        {"HEY CHRISTMAS TREE x YOU SET US UP 5", 22, false},
        {"GET TO THE CHOPPER x HERE IS MY INVITATION 1", 22, false},
        {"GET TO THE CHOPPER x GET UP 1", 22, false},
        {"GET TO THE CHOPPER x LET OFF SOME STEAM BENNET 1", 22, true}, /* E0115 */
        {"IT'S TURBO TIME x", 1, false},
        {"HE'LL LIVE x", 1, false},
        {"WHISPER TO THE HAND 1", 1, false},
        {"DILLON! YOU SON OF A BITCH 1", 1, false},
        {"SHUT UP a comment", 1, false},
        {"TALK TO THE HAND 1 SHUT UP a comment", 20, false},
        {"TALK TO THE HAND 1, 2", 19, false},
        {"TALK TO THE HAND \"a\" \"b\"", 22, false},
        {"TALK TO THE HAND 1 GET UP 2", 20, false},
        {"TALK TO THE HAND (1)", 18, false},
        {"TALK TO THE HAND GET DOWN x", 18, false},
        {"TALK TO THE HAND - x", 18, false},
        {"TALK TO THE HAND NOT TO BE x", 18, false},
        {"TALK TO THE HAND 'A'", 18, false},
        {"TALK TO THE HAND 0xFF", 18, false},
        {"TALK TO THE HAND -0b1", 19, false},
        {"TALK TO THE HAND 1_000", 18, false},
        {"TALK TO THE HAND @max(i8)", 18, false},
        {"TALK TO THE HAND IF IT BLEEDS a WE CAN KILL IT b BULLSHIT c", 18, false},
        {"TALK TO THE HAND I'M A COP YOU IDIOT(i8, x)", 18, false},
        {"I'LL BE BACK x < 1", 16, false},
        {"DO IT NOW f 0x1", 13, false},
        {"DO IT NOW f 'A'", 13, false},
        /* M4 (decision (a)): one E0109 per construct */
        {"TALK TO THE HAND &x", 18, false},
        {"TALK TO THE HAND SARAH CONNOR x", 18, false},
        {"TALK TO THE HAND *p", 18, false},
        {"TALK TO THE HAND OPEN YOUR MIND p", 18, false},
        {"TALK TO THE HAND a[0]", 19, false},
        {"TALK TO THE HAND a[1:2]", 19, false},
        {"TALK TO THE HAND s.len", 19, false},
        {"TALK TO THE HAND @PLAIN ZERO", 18, false},
        {"TALK TO THE HAND PUMPING IRON(i32)", 18, false},
        {"TALK TO THE HAND REMEMBER IT FOR YOU WHOLESALE(i32, 3)", 18, false},
        {"TALK TO THE HAND {1, 2}", 18, false},
        {"YOU'VE JUST BEEN ERASED p", 1, false},
        {"GET TO THE CHOPPER *p HERE IS MY INVITATION 1", 20, false},
        {"GET TO THE CHOPPER OPEN YOUR MIND p HERE IS MY INVITATION 1", 20, false},
        {"GET TO THE CHOPPER (x) HERE IS MY INVITATION 1", 20, false},
        {"GET TO THE CHOPPER a[0] HERE IS MY INVITATION 1", 21, false},
        {"GET TO THE CHOPPER s.len HERE IS MY INVITATION 1", 21, false},
        {"DO IT NOW f @PLAIN ZERO", 13, false},
        {"BECAUSE I'M GOING TO SAY PLEASE *p\nYOU HAVE NO RESPECT FOR LOGIC", 33, false},
        {"I'LL BE BACK a[0]", 15, false},
    };
    size_t i;
    for (i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        Fixture fx;
        Arena a;
        const char *src;
        arena_init(&a, 0);
        src = in_main(&a, arena_printf(&a, "%s\nTALK TO THE HAND \"after\"", cases[i].line));
        parse_t1(&fx, src);
        expect_one(ts, &fx, DIAG_E0109, 2, cases[i].col, cases[i].line);
        /* parsing goes on after it */
        CHECK(ts, main_len(&fx) >= 1 && main_stmt(&fx, main_len(&fx) - 1)->kind == STMT_PRINT);
        compiler_free(&fx.c);
        /* and the default dialect accepts it (an E0199-free parse) */
        parse_t2(&fx, src);
        {
            size_t k, bad = 0;
            for (k = 0; k < ndiags(&fx); k++)
                if (fx.c.diag.diags[k]->severity == SEV_ERROR) bad++;
            if (!cases[i].t2_error && bad) fprintf(stderr, "default dialect, `%s`:\n%s\n", cases[i].line, all_diags(&fx));
            CHECK(ts, cases[i].t2_error ? bad == 1 : bad == 0);
        }
        compiler_free(&fx.c);
        arena_free(&a);
    }
    /* chain steps: symbols and new phrases (the chain goes on) */
    {
        Fixture fx;
        parse_t1(&fx, "IT'S SHOWTIME\nHEY CHRISTMAS TREE x\nYOU SET US UP 1\nGET TO THE CHOPPER x\n"
                      "HERE IS MY INVITATION 1\n+ 2\nIT'S NOT A TUMOR 3\nGET UP 4\nENOUGH TALK\nYOU HAVE BEEN TERMINATED\n");
        {
            static const WantDiag want[] = {{DIAG_E0109, 6, 1}, {DIAG_E0109, 7, 1}};
            expect_diags(ts, &fx, want, 2, "t1 chain steps");
        }
        CHECK(ts, main_len(&fx) == 2 && main_stmt(&fx, 1)->kind == STMT_ASSIGN &&
                      vec_len(main_stmt(&fx, 1)->assign.value->chain.steps) == 1);
        compiler_free(&fx.c);
    }
    /* else-if: E0109 but the chain is still parsed */
    {
        Fixture fx;
        parse_t1(&fx, "IT'S SHOWTIME\nBECAUSE I'M GOING TO SAY PLEASE 1\nBULLSHIT BECAUSE I'M GOING TO SAY PLEASE 2\n"
                      "TALK TO THE HAND 1\nYOU HAVE NO RESPECT FOR LOGIC\nYOU HAVE BEEN TERMINATED\n");
        expect_one(ts, &fx, DIAG_E0109, 3, 1, "t1 else-if");
        CHECK(ts, main_len(&fx) == 1 && main_stmt(&fx, 0)->if_.has_else);
        compiler_free(&fx.c);
    }
}

/* ---- later milestones stay E0199 ------------------------------------------------------------------------ */

static void test_later_syntax(TestState *ts) {
    static const struct {
        const char *src;
        unsigned line, col;
    } cases[] = {
        /* M3 forms (typed headers, main's exit status, calls in
         * expressions) are tested in test_parse_m3.c; these stay later */
        /* M5 accepts function types, but not variadic ones (M6) */
        {"LISTEN TO ME VERY CAREFULLY f() GIVE THESE PEOPLE AIR POINT BLANK fn(i32, ...) i32\nTALK TO THE HAND \"a\"\n"
         "HASTA LA VISTA, BABY\n",
         1, 75},
        {"IT'S SHOWTIME\nI NEED YOUR CLOTHES YOUR BOOTS AND YOUR MOTORCYCLE args: []*c_char\nTALK TO THE HAND \"a\"\n"
         "YOU HAVE BEEN TERMINATED\n",
         2, 61},
        {"IT'S SHOWTIME\nTWO WEEKS x IN xs\nCHILL\nTALK TO THE HAND \"a\"\nYOU HAVE BEEN TERMINATED\n", 2, 13},
        {"IT'S SHOWTIME\nLET'S PARTY here\nTALK TO THE HAND \"a\"\nYOU HAVE BEEN TERMINATED\n", 2, 1},
        {"IT'S SHOWTIME\nWHAT THE FUCK DID I DO WRONG \"x\"\nTALK TO THE HAND \"a\"\nYOU HAVE BEEN TERMINATED\n", 2, 1},
        /* M5 calls any operand (`(f)(1)`, `s.f(1)` as a target); the M6
         * intrinsics, variadic fn types and C interop types stay later */
        {"IT'S SHOWTIME\nTALK TO THE HAND @os\nTALK TO THE HAND \"a\"\nYOU HAVE BEEN TERMINATED\n", 2, 18},
        {"IT'S SHOWTIME\nHEY CHRISTMAS TREE p: *fn(...) void\nTALK TO THE HAND \"a\"\nYOU HAVE BEEN TERMINATED\n", 2, 27},
        {"IT'S SHOWTIME\nHEY CHRISTMAS TREE v: c_va_list\nTALK TO THE HAND \"a\"\nYOU HAVE BEEN TERMINATED\n", 2, 23},
    };
    size_t i;
    for (i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        Fixture fx;
        size_t k, nprint = 0;
        parse_t2(&fx, cases[i].src);
        expect_one(ts, &fx, DIAG_E0199, cases[i].line, cases[i].col, cases[i].src);
        for (k = 0; k < vec_len(fx.m->decls); k++) {
            const Block *b = &fx.m->decls[k]->func.body;
            size_t j;
            for (j = 0; j < vec_len(b->stmts); j++)
                if (b->stmts[j]->kind == STMT_PRINT) nprint++;
        }
        CHECK(ts, nprint == 1);
        compiler_free(&fx.c);
    }
}

/* ---- recovery ----------------------------------------------------------------------------------------- */

static void test_recovery(TestState *ts) {
    Fixture fx;
    /* a misspelt opener the lexer rejected: its E0006 (with the suggestion)
     * is the only error, and main is still parsed */
    parse_t2(&fx, "IT'S SHOWTME\nTALK TO THE HAND 1\nYOU HAVE BEEN TERMINATED\n");
    expect_one(ts, &fx, DIAG_E0006, 1, 3, "IT'S SHOWTME");
    CHECK_STR(ts, ast_text(&fx),
              "(module \"m2.arnoldc\"\n"
              "  (main @1:1\n"
              "    (print @2:1 (int 1))))\n");
    compiler_free(&fx.c);
    /* ... after another broken top-level line, and for a method */
    parse_t2(&fx, "hello\nTALK TO THE HAND 0\nIT'S SHOWTME\nTALK TO THE HAND 1\nYOU HAVE BEEN TERMINATED\n"
                  "LISTEN TO ME VERY CAREFULY f\nI'LL BE BAK\nHASTA LA VISTA, BABY\n");
    {
        static const WantDiag want[] = {{DIAG_E0101, 1, 1}, {DIAG_E0006, 3, 3}, {DIAG_E0110, 6, 1}, {DIAG_E0006, 7, 2}};
        expect_diags(ts, &fx, want, 4, "opener typos");
    }
    CHECK_STR(ts, ast_text(&fx),
              "(module \"m2.arnoldc\"\n"
              "  (main @3:1\n"
              "    (print @4:1 (int 1)))\n"
              "  (func @6:1 f (params) legacy\n"
              "    (return @7:1)))\n");
    compiler_free(&fx.c);
    /* apostrophe typos inside a block keep the block structure */
    parse_t2(&fx, "IT'S SHOWTIME\nBECAUSE I'M GOING TO SAY PLEAZE 1\nTALK TO THE HAND 1\nYOU HAVE NO RESPECT FOR LOGIC\n"
                  "IT'S TURBO TIM x\nYOU HAVE BEEN TERMINATED\n");
    {
        static const WantDiag want[] = {{DIAG_E0006, 2, 10}, {DIAG_E0006, 5, 3}};
        expect_diags(ts, &fx, want, 2, "block typos");
    }
    CHECK_STR(ts, ast_text(&fx),
              "(module \"m2.arnoldc\"\n"
              "  (main @1:1\n"
              "    (if @2:1 (int 1)\n"
              "      (then\n"
              "        (print @3:1 (int 1))))\n"
              "    (assign @5:1 inc (name x))))\n");
    compiler_free(&fx.c);
    /* misspelt operator phrases inside expressions: E0110, parsed as the
     * phrase; an apostrophe word is the lexer's error only */
    parse_t2(&fx, "IT'S SHOWTIME\n"
                  "TALK TO THE HAND a GET UPP b\n"
                  "TALK TO THE HAND a YOU HIT LIKE A VEGITARIAN b\n"
                  "TALK TO THE HAND NOT TO BEE a\n"
                  "TALK TO THE HAND IF IT BLEDS a WE CAN KILL IT b BULLSHIT c\n"
                  "TALK TO THE HAND a IT'S NOT A TUMOUR b\n"
                  "TALK TO THE HAND x Y\n"
                  "YOU HAVE BEEN TERMINATED\n");
    {
        static const WantDiag want[] = {{DIAG_E0110, 2, 20}, {DIAG_E0110, 3, 20}, {DIAG_E0110, 4, 18},
                                        {DIAG_E0110, 5, 18}, {DIAG_E0006, 6, 22}, {DIAG_E0102, 7, 20}};
        expect_diags(ts, &fx, want, 6, "operator typos");
        if (ndiags(&fx) == 6) {
            const Diagnostic *d = fx.c.diag.diags[0];
            CHECK(ts, vec_len(d->fixits) == 1 && strcmp(d->fixits[0].replacement, "GET UP") == 0 &&
                          span_at(&fx, d->fixits[0].span, 2, 20, 7));
        }
    }
    CHECK_STR(ts, ast_text(&fx),
              "(module \"m2.arnoldc\"\n"
              "  (main @1:1\n"
              "    (print @2:1 (binary add (name a) (name b)))\n"
              "    (print @3:1 (binary lt (name a) (name b)))\n"
              "    (print @4:1 (unary not (name a)))\n"
              "    (print @5:1 (ternary (name a) (name b) (name c)))\n"
              "    (print @6:1 (binary ne (name a) (name b)))\n"
              "    (error @7:1)))\n");
    compiler_free(&fx.c);
    /* a misspelt else-if phrase */
    parse_t2(&fx, "IT'S SHOWTIME\nBECAUSE I'M GOING TO SAY PLEASE a\nBULLSHIT BECAUSE I'M GOING TO SAY PLEAZE b\n"
                  "TALK TO THE HAND 2\nBULLSHIT BECASE IM GOING TO SAY PLEASE c\nYOU HAVE NO RESPECT FOR LOGIC\n"
                  "YOU HAVE BEEN TERMINATED\n");
    {
        static const WantDiag want[] = {{DIAG_E0006, 3, 19}, {DIAG_E0110, 5, 10}};
        expect_diags(ts, &fx, want, 2, "else-if typos");
    }
    CHECK_STR(ts, ast_text(&fx),
              "(module \"m2.arnoldc\"\n"
              "  (main @1:1\n"
              "    (if @2:1 (name a)\n"
              "      (then)\n"
              "      (else @3:1\n"
              "        (if @3:1 else-if (name b)\n"
              "          (then\n"
              "            (print @4:1 (int 2)))\n"
              "          (else @5:1\n"
              "            (if @5:1 else-if (name c)\n"
              "              (then))))))))\n");
    compiler_free(&fx.c);
    /* a long else-if chain is not nesting: no E0111 (only real block
     * nesting counts), and every arm is attached */
    {
        StrBuf sb;
        size_t k;
        Arena a;
        arena_init(&a, 0);
        strbuf_init(&sb, &a);
        strbuf_puts(&sb, "IT'S SHOWTIME\nBECAUSE I'M GOING TO SAY PLEASE 0\n");
        for (k = 1; k <= 3000; k++) strbuf_printf(&sb, "BULLSHIT BECAUSE I'M GOING TO SAY PLEASE %zu\nTALK TO THE HAND 1\n", k);
        strbuf_puts(&sb, "BULLSHIT\nTALK TO THE HAND 2\nYOU HAVE NO RESPECT FOR LOGIC\nTALK TO THE HAND 3\nYOU HAVE BEEN TERMINATED\n");
        parse_t2(&fx, strbuf_cstr(&sb));
        CHECK(ts, ndiags(&fx) == 0);
        CHECK(ts, main_len(&fx) == 2 && main_stmt(&fx, 1)->kind == STMT_PRINT);
        {
            const Stmt *arm = main_stmt(&fx, 0);
            size_t arms = 0;
            while (arm && arm->kind == STMT_IF && arm->if_.has_else && vec_len(arm->if_.else_block.stmts) == 1 &&
                   arm->if_.else_block.stmts[0]->kind == STMT_IF) {
                arm = arm->if_.else_block.stmts[0];
                arms++;
            }
            CHECK(ts, arms == 3000);
        }
        compiler_free(&fx.c);
        arena_free(&a);
    }
}

/* ---- the legacy corpus: identical ASTs in both dialects ----------------------------------------------- */

static char *slurp(const char *path, size_t *len) {
    FILE *f = fopen(path, "rb");
    char *buf = NULL;
    size_t cap = 0, n = 0, r;
    if (!f) return NULL;
    for (;;) {
        if (n + 4096 > cap) {
            char *nb;
            cap = cap ? cap * 2 : 8192;
            nb = realloc(buf, cap);
            if (!nb) {
                free(buf);
                fclose(f);
                return NULL;
            }
            buf = nb;
        }
        r = fread(buf + n, 1, cap - n, f);
        n += r;
        if (r == 0) break;
    }
    fclose(f);
    *len = n;
    return buf;
}

/* No M2 node in a 1.x program, and every literal is a legacy literal. */
static bool legacy_expr_ok(const Expr *e) {
    size_t i;
    if (!e) return true;
    if (e->parens) return false;
    switch (e->kind) {
    case EXPR_INT: return e->int_lit.legacy && e->int_lit.form == INTLIT_DEC;
    case EXPR_BOOL:
    case EXPR_NAME:
    case EXPR_READ_INT:
    case EXPR_STRING: return true;
    case EXPR_CHAIN:
        if (!legacy_expr_ok(e->chain.init)) return false;
        for (i = 0; i < vec_len(e->chain.steps); i++)
            if (!legacy_expr_ok(e->chain.steps[i].operand)) return false;
        return true;
    case EXPR_CALL:
        for (i = 0; i < vec_len(e->call.args); i++)
            if (!legacy_expr_ok(e->call.args[i])) return false;
        return true;
    default: return false;
    }
}

static bool legacy_block_ok(const Block *b) {
    size_t i;
    for (i = 0; i < vec_len(b->stmts); i++) {
        const Stmt *s = b->stmts[i];
        switch (s->kind) {
        case STMT_DECL:
            if (s->decl.type || (s->decl.init && !s->decl.init_next_line) || !legacy_expr_ok(s->decl.init)) return false;
            break;
        case STMT_ASSIGN:
            if (s->assign.form != ASSIGN_CHAIN || !legacy_expr_ok(s->assign.value)) return false;
            break;
        case STMT_PRINT:
            if (s->print.kind != PRINT_LINE || vec_len(s->print.args) != 1 || !legacy_expr_ok(s->print.args[0]))
                return false;
            break;
        case STMT_IF:
            if (s->if_.is_else_if || !legacy_expr_ok(s->if_.cond) || !legacy_block_ok(&s->if_.then_block) ||
                !legacy_block_ok(&s->if_.else_block))
                return false;
            break;
        case STMT_WHILE:
            if (!legacy_expr_ok(s->while_.cond) || !legacy_block_ok(&s->while_.body)) return false;
            break;
        case STMT_CALL:
            if (!legacy_expr_ok(s->call.call)) return false;
            break;
        case STMT_RETURN:
            if (!legacy_expr_ok(s->ret.value)) return false;
            break;
        case STMT_ERROR: return false;
        case STMT_FOR: case STMT_DO_WHILE: case STMT_BREAK: case STMT_CONTINUE: case STMT_SWITCH:
        case STMT_EXIT: case STMT_FREE:
            return false; /* M3 / M4 forms are never legacy */
        }
    }
    return true;
}

static void test_legacy_corpus_dialects(TestState *ts) {
    static const char *const suites[] = {"arithmetic", "branch_statement", "feature", "input", "logical", "method"};
    size_t si, nfiles = 0;
    DIR *probe = opendir("tests/legacy");
    if (!probe) {
        fprintf(stderr, "test_parse_expr: note: tests/legacy not found (run from the repository root); skipped\n");
        return;
    }
    closedir(probe);
    for (si = 0; si < sizeof suites / sizeof suites[0]; si++) {
        char dirpath[256];
        DIR *dir;
        struct dirent *ent;
        snprintf(dirpath, sizeof dirpath, "tests/legacy/%s", suites[si]);
        dir = opendir(dirpath);
        CHECK(ts, dir != NULL);
        if (!dir) continue;
        while ((ent = readdir(dir)) != NULL) {
            char path[1024];
            size_t len = strlen(ent->d_name), flen, k;
            char *text;
            Fixture t1, t2;
            const char *a1, *a2;
            DiagCode c1[8], c2[8];
            size_t n1, n2;
            bool clean = true;
            if (len <= 8 || strcmp(ent->d_name + len - 8, ".arnoldc") != 0) continue;
            snprintf(path, sizeof path, "%s/%s", dirpath, ent->d_name);
            text = slurp(path, &flen);
            CHECK(ts, text != NULL);
            if (!text) continue;
            text = realloc(text, flen + 1);
            if (!text) continue;
            text[flen] = '\0';
            nfiles++;
            parse_t1(&t1, text);
            parse_t2(&t2, text);
            a1 = ast_text(&t1);
            a2 = ast_text(&t2);
            if (strcmp(a1, a2) != 0) fprintf(stderr, "%s: dialects differ\n--- t1 ---\n%s--- default ---\n%s", path, a1, a2);
            CHECK(ts, strcmp(a1, a2) == 0);
            n1 = ndiags(&t1) < 8 ? ndiags(&t1) : 8;
            n2 = ndiags(&t2) < 8 ? ndiags(&t2) : 8;
            for (k = 0; k < n1; k++) c1[k] = t1.c.diag.diags[k]->code;
            for (k = 0; k < n2; k++) c2[k] = t2.c.diag.diags[k]->code;
            CHECK(ts, n1 == n2 && memcmp(c1, c2, n1 * sizeof c1[0]) == 0);
            if (ndiags(&t2) == 0) {
                for (k = 0; k < vec_len(t2.m->decls); k++)
                    if (!legacy_block_ok(&t2.m->decls[k]->func.body)) clean = false;
                if (!clean) fprintf(stderr, "%s: not a pure 1.x AST\n", path);
                CHECK(ts, clean);
            }
            compiler_free(&t1.c);
            compiler_free(&t2.c);
            free(text);
        }
        closedir(dir);
    }
    CHECK(ts, nfiles == 89);
}

/* ---- declaim ------------------------------------------------------------------------------------------ */

static void test_declaim_m2(TestState *ts) {
    Fixture fx;
    StrBuf sb;
    parse_t2(&fx, "IT'S SHOWTIME\n"
                  "HEY CHRISTMAS TREE a: BIG MISTAKE YOU SET US UP -1\n"
                  "GET TO THE CHOPPER a HERE IS MY INVITATION a + 2 * b\n"
                  "GET TO THE CHOPPER a << 1\n"
                  "IT'S TURBO TIME a\n"
                  "WHISPER TO THE HAND IF IT BLEEDS !a WE CAN KILL IT 'A' BULLSHIT I'M A COP YOU IDIOT(u8, @max(i8))\n"
                  "BECAUSE I'M GOING TO SAY PLEASE a\nBULLSHIT BECAUSE I'M GOING TO SAY PLEASE b\nHE'LL LIVE a\n"
                  "YOU HAVE NO RESPECT FOR LOGIC\n"
                  "YOU HAVE BEEN TERMINATED\n");
    expect_none(ts, &fx, "declaim source");
    strbuf_init(&sb, &fx.c.arena);
    declaim_text(&fx.c, fx.m, &sb);
    CHECK_STR(ts, strbuf_cstr(&sb),
              "IT'S SHOWTIME!\n"
              "HEY CHRISTMAS TREE a!\nBIG MISTAKE!\nYOU SET US UP -1!\n"
              "GET TO THE CHOPPER a!\nHERE IS MY INVITATION!\na!\nGET UP!\n2!\nYOU'RE FIRED!\nb!\n"
              "GET TO THE CHOPPER a!\nWHAT A HOTHEAD!\n1!\n"
              "IT'S TURBO TIME a!\n"
              "WHISPER TO THE HAND!\nIF IT BLEEDS!\nNOT TO BE!\na!\nWE CAN KILL IT!\nA!\nBULLSHIT!\n"
              "I'M A COP YOU IDIOT!\nu8!\nMAX!\ni8!\n"
              "BECAUSE I'M GOING TO SAY PLEASE!\na!\nBULLSHIT BECAUSE I'M GOING TO SAY PLEASE!\nb!\nHE'LL LIVE a!\n"
              "YOU HAVE NO RESPECT FOR LOGIC!\n"
              "YOU HAVE BEEN TERMINATED!\n");
    compiler_free(&fx.c);
}

/* ---- review fixes: guidance texts, fix-its and bounded messages ------------------------ */

static bool any_note_has(const Diagnostic *d, const char *needle) {
    size_t i;
    for (i = 0; i < vec_len(d->notes); i++)
        if (strstr(d->notes[i].msg, needle)) return true;
    return false;
}

static void test_review_fixes(TestState *ts) {
    Fixture fx;
    const Diagnostic *d;
    size_t i;
    /* E0405 with comparisons on both sides: C's grouping is the only
     * sensible one; one fix-it pair per comparison */
    expr_dump(&fx, "a == b & c == d", STD_T2, false);
    expect_one(ts, &fx, DIAG_E0405, 2, 51, "E0405 both");
    if (ndiags(&fx) == 1) {
        d = fx.c.diag.diags[0];
        CHECK(ts, vec_len(d->fixits) == 4 && span_at(&fx, d->fixits[0].span, 2, 44, 0) &&
                      span_at(&fx, d->fixits[1].span, 2, 50, 0) && span_at(&fx, d->fixits[2].span, 2, 53, 0) &&
                      span_at(&fx, d->fixits[3].span, 2, 59, 0));
        CHECK(ts, any_note_has(d, "`(a == b) & (c == d)`"));
        CHECK(ts, !any_note_has(d, "(a == b & c)"));
    }
    compiler_free(&fx.c);
    /* W0413: a `-` folded into a literal is the literal's sign, not an
     * operator; the fix-it adds blanks where the symbol touched a word */
    expr_dump(&fx, "-5 + x-1", STD_T2, true);
    {
        static const WantDiag want[] = {{DIAG_W0413, 2, 47}, {DIAG_W0413, 2, 50}};
        expect_diags(ts, &fx, want, 2, "W0413 literal");
        if (ndiags(&fx) == 2) {
            CHECK_STR(ts, fx.c.diag.diags[0]->fixits[0].replacement, "GET UP");
            CHECK_STR(ts, fx.c.diag.diags[1]->fixits[0].replacement, " GET DOWN ");
        }
    }
    compiler_free(&fx.c);
    /* W0411: equal precedence that does not re-associate; a ternary
     * right-hand side gets no one-line suggestion (it would be E0408) */
    parse_t2(&fx, "IT'S SHOWTIME\n"
                  "GET TO THE CHOPPER x GET DOWN 3 GET DOWN 1\n"                           /* W0411 */
                  "GET TO THE CHOPPER x GET UP 3 GET DOWN 1\n"                             /* none */
                  "GET TO THE CHOPPER x YOU'RE FIRED 3 HE HAD TO SPLIT 2\n"                /* W0411 */
                  "GET TO THE CHOPPER x COOL PARTY 3 COOL PARTY 1\n"                       /* none */
                  "GET TO THE CHOPPER x WHAT A HOTHEAD 1 EVERYBODY CHILL 1\n"              /* W0411 */
                  "GET TO THE CHOPPER x GET UP IF IT BLEEDS c WE CAN KILL IT 1 BULLSHIT 2\n" /* W0411 */
                  "YOU HAVE BEEN TERMINATED\n");
    {
        static const WantDiag want[] = {{DIAG_W0411, 2, 33}, {DIAG_W0411, 4, 37}, {DIAG_W0411, 6, 39},
                                        {DIAG_W0411, 7, 29}};
        expect_diags(ts, &fx, want, 4, "W0411 equal precedence / ternary");
        if (ndiags(&fx) == 4) {
            CHECK(ts, any_note_has(fx.c.diag.diags[0], "HERE IS MY INVITATION x GET DOWN 3 GET DOWN 1"));
            CHECK(ts, !any_note_has(fx.c.diag.diags[3], "HERE IS MY INVITATION"));
        }
    }
    compiler_free(&fx.c);
    /* every operator check quotes bounded text: a malformed line of many
     * `&`s mixed with comparisons over long names keeps each message short
     * (the arena grew quadratically when every node copied the whole
     * expression) */
    {
        StrBuf sb;
        Arena a;
        char name[301];
        arena_init(&a, 0);
        strbuf_init(&sb, &a);
        memset(name, 'y', 300);
        name[300] = '\0';
        strbuf_printf(&sb, "IT'S SHOWTIME\nTALK TO THE HAND %s", name);
        for (i = 0; i < 200; i++) strbuf_printf(&sb, " & %s == %s", name, name);
        strbuf_puts(&sb, "\nYOU HAVE BEEN TERMINATED\n");
        parse_t2(&fx, strbuf_cstr(&sb));
        CHECK(ts, ndiags(&fx) == 200);
        for (i = 0; i < ndiags(&fx); i++) {
            size_t k;
            d = fx.c.diag.diags[i];
            CHECK(ts, d->code == DIAG_E0405 && strlen(d->msg) < 200);
            for (k = 0; k < vec_len(d->notes); k++) CHECK(ts, strlen(d->notes[k].msg) < 400);
        }
        compiler_free(&fx.c);
        arena_free(&a);
    }
    /* past --error-limit nothing is built, and the limit is still noted */
    {
        Options o;
        StrBuf sb;
        Arena a;
        arena_init(&a, 0);
        strbuf_init(&sb, &a);
        strbuf_puts(&sb, "IT'S SHOWTIME\nTALK TO THE HAND y");
        for (i = 0; i < 50; i++) strbuf_puts(&sb, " & y == y");
        strbuf_puts(&sb, "\nYOU HAVE BEEN TERMINATED\n");
        options_init(&o);
        o.plain = true;
        o.color = COLOR_NEVER;
        o.error_limit = 5;
        compiler_init(&fx.c, &o);
        fx.src = source_add(&fx.c.sources, "m2.arnoldc", strbuf_cstr(&sb), sb.len);
        fx.m = parse_module(&fx.c, fx.src);
        CHECK(ts, ndiags(&fx) == 5 && diag_should_stop(&fx.c.diag));
        compiler_free(&fx.c);
        arena_free(&a);
    }
}

int main(void) {
    TestState ts = {0, 0};
    test_every_operator(&ts);
    test_precedence_pairs(&ts);
    test_minus_and_literals(&ts);
    test_ternary(&ts);
    test_casts_and_types(&ts);
    test_assignments(&ts);
    test_guidance(&ts);
    test_statements(&ts);
    test_t1_rejections(&ts);
    test_later_syntax(&ts);
    test_recovery(&ts);
    test_legacy_corpus_dialects(&ts);
    test_declaim_m2(&ts);
    test_review_fixes(&ts);
    printf("test_parse_expr: %d checks, %d failures\n", ts.checks, ts.failures);
    return ts.failures ? 1 : 0;
}
