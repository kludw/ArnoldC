/* test_parse_m3.c - unit tests for the M3 ("TWO WEEKS") parser: grammar in
 * src/front/parse_expr.h "M3 GRAMMAR", AST shapes at the top of
 * src/front/ast.h, dump forms in src/front/ast_dump.c.
 *
 *   - float literals in expressions and legacy atom lists, the minus fold
 *     (`-0.0` stays negative), the dump format;
 *   - calls inside expressions: arity 0..n, nesting, precedence (`-f(x)` is
 *     -(f(x)), `f(x) GET UP 1`), arguments over several lines, E0199 for
 *     calling anything but a name, E0113 / E0112 inside the argument list;
 *   - function headers: compact (typed, untyped, empty, with and without
 *     GIVE THESE PEOPLE AIR [T], `void`), legacy with typed parameter lines
 *     and a return type, main with GIVE THESE PEOPLE AIR i32, and the
 *     header errors;
 *   - top-level globals and constants (DECL_VAR in AstModule.globals, dump
 *     in source order), local constants, E0119;
 *   - STICK AROUND ... ONE MORE REP with every tail form and its errors;
 *   - TWO WEEKS with variables named FROM / UNTIL / BY / IN everywhere the
 *     contextual-word rule allows, E0117 with its fix-it, missing FROM /
 *     UNTIL (M7: for-in parses, test_parse_m7.c);
 *   - COME ON DO IT ... DO IT AGAIN, GET OUT / DON'T DISTURB ... with and
 *     without labels, LET'S PARTY (comment lines allowed in between; M7: a
 *     STMT_LABEL when no loop follows);
 *   - switch shapes (no arm, several values, default anywhere, nested), E0118,
 *     E0416, I WON'T BE BACK;
 *   - block-stack recovery for the new openers and closers (E0103 naming the
 *     opener and the expected closer, E0104 mismatches, arms outside a
 *     switch), E0111 for deep nesting of every new block kind, phrase typos
 *     of the new phrases (E0110 then parsed as the phrase);
 *   - --std=t1: each M3 construct is exactly one E0109 and the block
 *     structure still parses; legacy atom lists re-split the new phrases.
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "compiler.h"
#include "diag/diag.h"
#include "front/ast.h"
#include "front/parse.h"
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

static AstModule *parse_std(Fixture *fx, const char *text, LangStd std) {
    Options o;
    options_init(&o);
    o.plain = true;
    o.color = COLOR_NEVER;
    o.error_limit = 0;
    o.std = std;
    compiler_init(&fx->c, &o);
    fx->src = source_add(&fx->c.sources, "m3.arnoldc", text, strlen(text));
    fx->m = parse_module(&fx->c, fx->src);
    return fx->m;
}

static AstModule *parse_t2(Fixture *fx, const char *text) { return parse_std(fx, text, STD_T2); }
static AstModule *parse_t1(Fixture *fx, const char *text) { return parse_std(fx, text, STD_T1); }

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

/* Parse `body` inside IT'S SHOWTIME ... YOU HAVE BEEN TERMINATED (body
 * lines start at line 2) and return the dump of main's statements only:
 * the text after "(main @1:1" without the closing "))\n". */
static const char *body_ast(Fixture *fx, const char *body, LangStd std) {
    Arena scratch;
    const char *text, *at, *end;
    static const char prefix[] = "(main @1:1";
    arena_init(&scratch, 0);
    parse_std(fx, arena_printf(&scratch, "IT'S SHOWTIME\n%s\nYOU HAVE BEEN TERMINATED\n", body), std);
    arena_free(&scratch);
    text = ast_text(fx);
    at = strstr(text, prefix);
    if (!at) return text;
    at += sizeof prefix - 1;
    end = text + strlen(text);
    if (end - at < 3 || strcmp(end - 3, "))\n") != 0) return text;
    return arena_strndup(&fx->c.arena, at, (size_t)(end - 3 - at));
}

/* The value expression of `TALK TO THE HAND <expr>` as dumped. */
static const char *expr_ast(Fixture *fx, const char *expr) {
    Arena scratch;
    const char *b, *at;
    arena_init(&scratch, 0);
    b = body_ast(fx, arena_printf(&scratch, "TALK TO THE HAND %s", expr), STD_T2);
    arena_free(&scratch);
    at = strstr(b, "(print @2:1 ");
    if (!at) return b;
    at += strlen("(print @2:1 ");
    return arena_strndup(&fx->c.arena, at, strlen(at) - 1);
}

static const Stmt *main_stmt(const Fixture *fx, size_t i) {
    size_t k;
    for (k = 0; k < vec_len(fx->m->decls); k++) {
        const FuncDecl *f = &fx->m->decls[k]->func;
        if (fx->m->decls[k]->kind != DECL_MAIN) continue;
        return i < vec_len(f->body.stmts) ? f->body.stmts[i] : NULL;
    }
    return NULL;
}

static bool span_at(const Fixture *fx, Span s, unsigned line, unsigned col, unsigned len) {
    LineCol lc;
    if (s.file != fx->src->id) return false;
    lc = source_line_col(fx->src, s.lo);
    return lc.line == line && lc.col == col && s.hi - s.lo == len;
}

/* Does span s end at line:col (the column just past its last byte)? */
static bool span_ends(const Fixture *fx, Span s, unsigned line, unsigned col) {
    LineCol lc;
    if (s.file != fx->src->id) return false;
    lc = source_line_col(fx->src, s.hi);
    return lc.line == line && lc.col == col;
}

static bool any_text_has(const Diagnostic *d, const char *needle) {
    size_t i;
    if (strstr(d->msg, needle) || (d->primary_label && strstr(d->primary_label, needle))) return true;
    for (i = 0; i < vec_len(d->notes); i++)
        if (strstr(d->notes[i].msg, needle)) return true;
    for (i = 0; i < vec_len(d->labels); i++)
        if (d->labels[i].msg && strstr(d->labels[i].msg, needle)) return true;
    return false;
}

/* ---- floats --------------------------------------------------------------------------- */

static void test_floats(TestState *ts) {
    Fixture fx;
    const Stmt *s;
    CHECK_STR(ts, expr_ast(&fx, "1.5"), "(float 1.5)");
    compiler_free(&fx.c);
    CHECK_STR(ts, expr_ast(&fx, "-1.5"), "(float -1.5)");
    s = main_stmt(&fx, 0);
    CHECK(ts, s && s->print.args[0]->kind == EXPR_FLOAT && s->print.args[0]->float_lit.negative);
    CHECK(ts, s && s->print.args[0]->float_lit.value == -1.5 && s->print.args[0]->float_lit.value_f32 == -1.5f);
    CHECK(ts, s && span_at(&fx, s->print.args[0]->span, 2, 18, 4));
    compiler_free(&fx.c);
    /* -0.0 is negative zero; GET DOWN folds like `-` */
    CHECK_STR(ts, expr_ast(&fx, "-0.0"), "(float -0)");
    compiler_free(&fx.c);
    CHECK_STR(ts, expr_ast(&fx, "GET DOWN 2.5e-3"), "(float -0.0025)");
    compiler_free(&fx.c);
    CHECK_STR(ts, expr_ast(&fx, "-(1.5)"), "(unary neg (paren (float 1.5)))");
    compiler_free(&fx.c);
    CHECK_STR(ts, expr_ast(&fx, "a -1.5"), "(binary sub (name a) (float 1.5))");
    compiler_free(&fx.c);
    CHECK_STR(ts, expr_ast(&fx, "x YOU'RE FIRED 2 GET UP 0.5"),
              "(binary add (binary mul (name x) (int 2)) (float 0.5))");
    compiler_free(&fx.c);
    /* the dump: shortest round-trip text, integral values below 1e17 in full */
    CHECK_STR(ts, expr_ast(&fx, "0.1, 100.0, 1e16, 1e21, 1e300, 123456.0, 1_000.25"),
              "(float 0.1) (float 100) (float 10000000000000000) (float 1e+21) (float 1e+300) (float 123456) "
              "(float 1000.25)");
    expect_none(ts, &fx, "float dumps");
    compiler_free(&fx.c);
    /* f32 rounding is from the decimal text (one rounding) */
    expr_ast(&fx, "16777217.0, 3.4028235e38, 1e39");
    s = main_stmt(&fx, 0);
    CHECK(ts, s && vec_len(s->print.args) == 3);
    if (s && vec_len(s->print.args) == 3) {
        CHECK(ts, s->print.args[0]->float_lit.value == 16777217.0 && s->print.args[0]->float_lit.value_f32 == 16777216.0f);
        CHECK(ts, s->print.args[1]->float_lit.value_f32 == 3.4028235e38f);
        CHECK(ts, s->print.args[2]->float_lit.value == 1e39 && s->print.args[2]->float_lit.value_f32 > 3.4028235e38f); /* inf */
    }
    compiler_free(&fx.c);
    /* legacy atom lists take float atoms in the default dialect */
    CHECK_STR(ts, body_ast(&fx, "DO IT NOW f 1.5 -2.5 x", STD_T2),
              "\n    (call-stmt @2:1 (call legacy (name f) (float 1.5) (float -2.5) (name x)))");
    expect_none(ts, &fx, "float atoms");
    compiler_free(&fx.c);
    /* --std=t1: a float is E0109 wherever it appears */
    body_ast(&fx, "TALK TO THE HAND 1.5\nTALK TO THE HAND -2.5\nDO IT NOW f 1.5\nTALK TO THE HAND 1", STD_T1);
    {
        static const WantDiag want[] = {{DIAG_E0109, 2, 18}, {DIAG_E0109, 3, 19}, {DIAG_E0109, 4, 13}};
        expect_diags(ts, &fx, want, 3, "t1 floats");
    }
    compiler_free(&fx.c);
    /* lexical errors stay one error each, never a parser error on top */
    body_ast(&fx, "TALK TO THE HAND 1.\nTALK TO THE HAND .5\nTALK TO THE HAND 1e400\nTALK TO THE HAND 0x1p3", STD_T2);
    {
        static const WantDiag want[] = {
            {DIAG_E0014, 2, 19}, {DIAG_E0014, 3, 18}, {DIAG_E0014, 4, 18}, {DIAG_E0008, 5, 18}};
        expect_diags(ts, &fx, want, 4, "float lexical errors");
    }
    compiler_free(&fx.c);
}

/* ---- calls inside expressions ------------------------------------------------------------- */

static void test_calls(TestState *ts) {
    Fixture fx;
    const Stmt *s;
    CHECK_STR(ts, expr_ast(&fx, "f()"), "(call paren (name f))");
    s = main_stmt(&fx, 0);
    if (s) {
        const Expr *c = s->print.args[0];
        CHECK(ts, c->kind == EXPR_CALL && c->call.form == CALL_PAREN && vec_len(c->call.args) == 0);
        CHECK(ts, span_at(&fx, c->span, 2, 18, 3) && span_at(&fx, c->call.args_span, 2, 19, 2));
        CHECK(ts, span_at(&fx, c->call.callee->span, 2, 18, 1));
    }
    compiler_free(&fx.c);
    CHECK_STR(ts, expr_ast(&fx, "f(a, b GET UP 1, g(h(), 2.5))"),
              "(call paren (name f) (name a) (binary add (name b) (int 1)) (call paren (name g) (call paren (name h)) "
              "(float 2.5)))");
    compiler_free(&fx.c);
    /* postfix binds tighter than every prefix operator */
    CHECK_STR(ts, expr_ast(&fx, "-f(x)"), "(unary neg (call paren (name f) (name x)))");
    compiler_free(&fx.c);
    CHECK_STR(ts, expr_ast(&fx, "NOT TO BE f(x) KNOCK KNOCK g(y)"),
              "(binary land (unary not (call paren (name f) (name x))) (call paren (name g) (name y)))");
    compiler_free(&fx.c);
    CHECK_STR(ts, expr_ast(&fx, "f(x) GET UP 1 YOU'RE FIRED g (2)"),
              "(binary add (call paren (name f) (name x)) (binary mul (int 1) (call paren (name g) (int 2))))");
    compiler_free(&fx.c);
    CHECK_STR(ts, expr_ast(&fx, "(f(x))"), "(paren (call paren (name f) (name x)))");
    compiler_free(&fx.c);
    /* calls as cast operands, ternary parts and arguments of statement calls */
    CHECK_STR(ts, expr_ast(&fx, "I'M A COP YOU IDIOT(f64, f(1))"), "(cast (type f64) (call paren (name f) (int 1)))");
    compiler_free(&fx.c);
    CHECK_STR(ts, body_ast(&fx, "DO IT NOW f(g(1), -h(2))\nGET YOUR ASS TO MARS r\nDO IT NOW f(g(x))", STD_T2),
              "\n    (call-stmt @2:1 (call paren (name f) (call paren (name g) (int 1)) (unary neg (call paren (name h) "
              "(int 2)))))\n"
              "    (call-stmt @3:1 (target (name r)) (call paren (name f) (call paren (name g) (name x))))");
    expect_none(ts, &fx, "statement calls");
    compiler_free(&fx.c);
    /* soft keywords are callable names; the arguments may span lines */
    CHECK_STR(ts, body_ast(&fx, "TALK TO THE HAND CHILL(1,\n    2)\nTALK TO THE HAND 3", STD_T2),
              "\n    (print @2:1 (call paren (name CHILL) (int 1) (int 2)))\n    (print @4:1 (int 3))");
    expect_none(ts, &fx, "multi-line call");
    compiler_free(&fx.c);
    /* calling anything but a plain name was E0199 through M4; since M5 (function
     * values) every postfix operand may be called and sema types the callee
     * (E0326 "not callable"): tests/unit/test_parse_m5.c */
    CHECK_STR(ts, body_ast(&fx, "TALK TO THE HAND (f)(1)\nTALK TO THE HAND f(1)(2)\nTALK TO THE HAND 5(1)", STD_T2),
              "\n    (print @2:1 (call paren (paren (name f)) (int 1)))\n"
              "    (print @3:1 (call paren (call paren (name f) (int 1)) (int 2)))\n"
              "    (print @4:1 (call paren (int 5) (int 1)))");
    expect_none(ts, &fx, "non-name calls");
    compiler_free(&fx.c);
    /* argument list errors: missing `)` (E0113 with a fix-it), trailing comma */
    body_ast(&fx, "TALK TO THE HAND f(1 2)\nTALK TO THE HAND f(1,)\nTALK TO THE HAND f(1\nTALK TO THE HAND 2", STD_T2);
    {
        static const WantDiag want[] = {{DIAG_E0113, 2, 22}, {DIAG_E0112, 3, 22}, {DIAG_E0113, 4, 21}};
        expect_diags(ts, &fx, want, 3, "argument list errors");
        if (ndiags(&fx) == 3) {
            CHECK(ts, strstr(fx.c.diag.diags[0]->msg, "argument list of `f`") != NULL);
            CHECK(ts, vec_len(fx.c.diag.diags[2]->fixits) == 1);
        }
        /* the unclosed `(` does not swallow the next statement */
        s = main_stmt(&fx, 3);
        CHECK(ts, s && s->kind == STMT_PRINT);
    }
    compiler_free(&fx.c);
    /* --std=t1: the call is rejected as an expression (the M2 E0109) */
    body_ast(&fx, "TALK TO THE HAND f(1)", STD_T1);
    expect_one(ts, &fx, DIAG_E0109, 2, 19, "t1 call in an expression");
    compiler_free(&fx.c);
}

/* ---- function headers ------------------------------------------------------------------------ */

static void test_headers(TestState *ts) {
    Fixture fx;
    const FuncDecl *f;
    parse_t2(&fx, "LISTEN TO ME VERY CAREFULLY gcd(a: i64, b: BIG MISTAKE) GIVE THESE PEOPLE AIR i64\n"
                  "I'LL BE BACK a\n"
                  "HASTA LA VISTA, BABY\n"
                  "LISTEN TO ME VERY CAREFULLY noArgs()\n"
                  "HASTA LA VISTA, BABY\n"
                  "LISTEN TO ME VERY CAREFULLY untyped(x, y) GIVE THESE PEOPLE AIR\n"
                  "I'LL BE BACK x\n"
                  "HASTA LA VISTA, BABY\n"
                  "LISTEN TO ME VERY CAREFULLY v(BULLSHIT: f32) GIVE THESE PEOPLE AIR void\n"
                  "HASTA LA VISTA, BABY\n"
                  "LISTEN TO ME VERY CAREFULLY legacyAdd\n"
                  "I NEED YOUR CLOTHES YOUR BOOTS AND YOUR MOTORCYCLE x\n"
                  "I NEED YOUR CLOTHES YOUR BOOTS AND YOUR MOTORCYCLE y: i32\n"
                  "GIVE THESE PEOPLE AIR THE ICE AGE\n"
                  "I'LL BE BACK x\n"
                  "HASTA LA VISTA, BABY\n"
                  "IT'S SHOWTIME\n"
                  "GIVE THESE PEOPLE AIR i32\n"
                  "I'LL BE BACK 3\n"
                  "YOU HAVE BEEN TERMINATED\n");
    expect_none(ts, &fx, "headers");
    CHECK_STR(ts, ast_text(&fx),
              "(module \"m3.arnoldc\"\n"
              "  (func @1:1 gcd (params (a (type i64)) (b (type i64 BIG_MISTAKE))) (returns (type i64)) compact\n"
              "    (return @2:1 (name a)))\n"
              "  (func @4:1 noArgs (params) compact)\n"
              "  (func @6:1 untyped (params x y) (returns) compact\n"
              "    (return @7:1 (name x)))\n"
              "  (func @9:1 v (params (BULLSHIT (type f32))) (returns (type void)) compact)\n"
              "  (func @11:1 legacyAdd (params x (y (type i32))) (returns (type f64 THE_ICE_AGE)) legacy\n"
              "    (return @15:1 (name x)))\n"
              "  (main @17:1 (returns (type i32))\n"
              "    (return @19:1 (int 3))))\n");
    if (vec_len(fx.m->decls) == 6) {
        f = &fx.m->decls[0]->func;
        CHECK(ts, f->header == FUNC_HEADER_COMPACT && !f->legacy_header && f->returns_value);
        CHECK(ts, span_at(&fx, f->params_span, 1, 32, 24));
        CHECK(ts, span_at(&fx, f->params[1].span, 1, 41, 14));
        CHECK(ts, f->ret_type && span_at(&fx, f->ret_type->span, 1, 79, 3));
        f = &fx.m->decls[1]->func;
        CHECK(ts, f->header == FUNC_HEADER_COMPACT && vec_len(f->params) == 0 && !f->returns_value);
        f = &fx.m->decls[2]->func;
        CHECK(ts, f->returns_value && !f->ret_type);
        f = &fx.m->decls[4]->func;
        CHECK(ts, f->header == FUNC_HEADER_LEGACY && f->legacy_header && !f->params[0].type && f->params[1].type);
        CHECK(ts, span_at(&fx, f->params[1].span, 13, 1, 57));
        f = &fx.m->decls[5]->func;
        CHECK(ts, f->header == FUNC_HEADER_MAIN && f->returns_value && f->ret_type);
    }
    compiler_free(&fx.c);
    /* a compact header spread over lines (NEWLINE is suppressed in `(`) */
    parse_t2(&fx, "LISTEN TO ME VERY CAREFULLY f(a: i64,\n    b: i64) GIVE THESE PEOPLE AIR i64\nI'LL BE BACK a\n"
                  "HASTA LA VISTA, BABY\n");
    expect_none(ts, &fx, "multi-line compact header");
    CHECK(ts, vec_len(fx.m->decls) == 1 && vec_len(fx.m->decls[0]->func.params) == 2 &&
                  vec_len(fx.m->decls[0]->func.body.stmts) == 1);
    compiler_free(&fx.c);
    /* main: a bare GIVE line (sema: int), any type parses (sema: E0309) */
    parse_t2(&fx, "IT'S SHOWTIME\nGIVE THESE PEOPLE AIR\nYOU HAVE BEEN TERMINATED\n"
                  "LISTEN TO ME VERY CAREFULLY f\nHASTA LA VISTA, BABY\n");
    expect_none(ts, &fx, "main bare GIVE");
    CHECK_STR(ts, ast_text(&fx), "(module \"m3.arnoldc\"\n  (main @1:1 (returns))\n  (func @4:1 f (params) legacy))\n");
    compiler_free(&fx.c);
    /* header errors */
    parse_t2(&fx, "LISTEN TO ME VERY CAREFULLY f(a: i64)\n"                         /* 1 */
                  "I NEED YOUR CLOTHES YOUR BOOTS AND YOUR MOTORCYCLE b\n"          /* 2: E0101 */
                  "GIVE THESE PEOPLE AIR i64\n"                                     /* 3: E0101 */
                  "TALK TO THE HAND a\n"                                            /* 4 */
                  "HASTA LA VISTA, BABY\n"                                          /* 5 */
                  "LISTEN TO ME VERY CAREFULLY g(a b)\n"                            /* 6: E0113 */
                  "HASTA LA VISTA, BABY\n"                                          /* 7 */
                  "LISTEN TO ME VERY CAREFULLY h(1)\n"                              /* 8: E0107 */
                  "HASTA LA VISTA, BABY\n"                                          /* 9 */
                  "LISTEN TO ME VERY CAREFULLY k(a:) GIVE THESE PEOPLE AIR i64\n"   /* 10: E0114 */
                  "HASTA LA VISTA, BABY\n"                                          /* 11 */
                  "LISTEN TO ME VERY CAREFULLY m\n"                                 /* 12 */
                  "GIVE THESE PEOPLE AIR i64\n"                                     /* 13 */
                  "GIVE THESE PEOPLE AIR\n"                                         /* 14: E0101 */
                  "HASTA LA VISTA, BABY\n"                                          /* 15 */
                  "LISTEN TO ME VERY CAREFULLY n(a) GIVE THESE PEOPLE AIR i64 x\n"  /* 16: E0102 */
                  "HASTA LA VISTA, BABY\n"                                          /* 17 */
                  "IT'S SHOWTIME\n"                                                 /* 18 */
                  "I NEED YOUR CLOTHES YOUR BOOTS AND YOUR MOTORCYCLE args: []str\n" /* 19: M4 */
                  "GIVE THESE PEOPLE AIR i32\n"                                     /* 20 */
                  "GIVE THESE PEOPLE AIR i32\n"                                     /* 21: E0101 */
                  "YOU HAVE BEEN TERMINATED\n");
    {
        static const WantDiag want[] = {{DIAG_E0101, 2, 1},  {DIAG_E0101, 3, 1},   {DIAG_E0113, 6, 33},
                                        {DIAG_E0107, 8, 31}, {DIAG_E0114, 10, 33}, {DIAG_E0101, 14, 1},
                                        {DIAG_E0102, 16, 60}, {DIAG_E0101, 21, 1}};
        expect_diags(ts, &fx, want, 8, "header errors");
        if (ndiags(&fx) == 8) {
            CHECK(ts, strstr(fx.c.diag.diags[0]->msg, "inside its parentheses") != NULL);
            CHECK(ts, strstr(fx.c.diag.diags[1]->msg, "goes on the header line") != NULL);
        }
        /* every function and main were still parsed, with their bodies */
        CHECK(ts, vec_len(fx.m->decls) == 7);
        if (vec_len(fx.m->decls) == 7) CHECK(ts, vec_len(fx.m->decls[0]->func.body.stmts) == 1);
    }
    compiler_free(&fx.c);
    /* --std=t1: every M3 header form is one E0109; the legacy forms parse */
    parse_t1(&fx, "LISTEN TO ME VERY CAREFULLY f(a: i64)\nHASTA LA VISTA, BABY\n"
                  "LISTEN TO ME VERY CAREFULLY g\nI NEED YOUR CLOTHES YOUR BOOTS AND YOUR MOTORCYCLE a: i32\n"
                  "GIVE THESE PEOPLE AIR i64\nI'LL BE BACK a\nHASTA LA VISTA, BABY\n"
                  "IT'S SHOWTIME\nGIVE THESE PEOPLE AIR i32\nYOU HAVE BEEN TERMINATED\n");
    {
        static const WantDiag want[] = {{DIAG_E0109, 1, 30}, {DIAG_E0109, 4, 53}, {DIAG_E0109, 5, 23},
                                        {DIAG_E0109, 9, 1}};
        expect_diags(ts, &fx, want, 4, "t1 headers");
        CHECK(ts, vec_len(fx.m->decls) == 3);
    }
    compiler_free(&fx.c);
}

/* ---- globals and constants ------------------------------------------------------------------- */

static void test_globals(TestState *ts) {
    Fixture fx;
    parse_t2(&fx, "IT CAN'T BE BARGAINED WITH K: u8 YOU SET US UP 200\n"
                  "LISTEN TO ME VERY CAREFULLY f\n"
                  "HASTA LA VISTA, BABY\n"
                  "HEY CHRISTMAS TREE g: f64 YOU SET US UP -0.5\n"
                  "HEY CHRISTMAS TREE h\n"
                  "HEY CHRISTMAS TREE two\n"
                  "YOU SET US UP 2\n"
                  "IT CAN'T BE BARGAINED WITH L\n"
                  "YOU SET US UP K GET UP 1\n"
                  "IT'S SHOWTIME\n"
                  "IT CAN'T BE BARGAINED WITH M YOU SET US UP L\n"
                  "TALK TO THE HAND M\n"
                  "YOU HAVE BEEN TERMINATED\n");
    expect_none(ts, &fx, "globals");
    CHECK_STR(ts, ast_text(&fx),
              "(module \"m3.arnoldc\"\n"
              "  (const @1:1 K (type u8) (int 200))\n"
              "  (func @2:1 f (params) legacy)\n"
              "  (global @4:1 g (type f64) (float -0.5))\n"
              "  (global @5:1 h)\n"
              "  (global @6:1 two (int 2))\n"
              "  (const @8:1 L (binary add (name K) (int 1)))\n"
              "  (main @10:1\n"
              "    (const @11:1 M (name L))\n"
              "    (print @12:1 (name M))))\n");
    CHECK(ts, vec_len(fx.m->decls) == 2 && vec_len(fx.m->globals) == 5);
    if (vec_len(fx.m->globals) == 5) {
        const Decl *d = fx.m->globals[0];
        /* like a STMT_DECL, the declaration's span stops after the type */
        CHECK(ts, d->kind == DECL_VAR && d->var.is_const && span_at(&fx, d->span, 1, 1, 32));
        d = fx.m->globals[3];
        CHECK(ts, !d->var.is_const && d->var.init_next_line && d->var.init->kind == EXPR_INT);
        CHECK(ts, !d->var.init->int_lit.legacy); /* a global's literal is not a 1.x slot */
        d = fx.m->globals[4];
        CHECK(ts, d->var.is_const && d->var.init_next_line);
    }
    {
        const Stmt *s = main_stmt(&fx, 0);
        CHECK(ts, s && s->kind == STMT_DECL && s->decl.is_const && s->decl.init);
    }
    compiler_free(&fx.c);
    /* a constant needs an initialiser (E0119, with a fix-it); errors recover */
    parse_t2(&fx, "IT CAN'T BE BARGAINED WITH K\n"
                  "IT CAN'T BE BARGAINED WITH X: i32\n"
                  "IT'S SHOWTIME\n"
                  "IT CAN'T BE BARGAINED WITH L\n"
                  "TALK TO THE HAND 1\n"
                  "YOU HAVE BEEN TERMINATED\n"
                  "HEY CHRISTMAS TREE GET UP\n");
    {
        static const WantDiag want[] = {{DIAG_E0119, 1, 1}, {DIAG_E0119, 2, 1}, {DIAG_E0119, 4, 1}, {DIAG_E0107, 7, 20}};
        expect_diags(ts, &fx, want, 4, "E0119");
        if (ndiags(&fx) == 4) CHECK(ts, vec_len(fx.c.diag.diags[0]->fixits) == 1);
        CHECK(ts, main_stmt(&fx, 1) && main_stmt(&fx, 1)->kind == STMT_PRINT);
    }
    compiler_free(&fx.c);
    /* --std=t1: one E0109 each, the initialiser line skipped with it */
    parse_t1(&fx, "HEY CHRISTMAS TREE g\nYOU SET US UP 1\nIT CAN'T BE BARGAINED WITH K YOU SET US UP 2\n"
                  "IT'S SHOWTIME\nIT CAN'T BE BARGAINED WITH L YOU SET US UP 3\nTALK TO THE HAND 1\nYOU HAVE BEEN TERMINATED\n");
    {
        static const WantDiag want[] = {{DIAG_E0109, 1, 1}, {DIAG_E0109, 3, 1}, {DIAG_E0109, 5, 1}};
        expect_diags(ts, &fx, want, 3, "t1 globals");
        CHECK(ts, vec_len(fx.m->globals) == 0 && main_stmt(&fx, 1) && main_stmt(&fx, 1)->kind == STMT_PRINT);
    }
    compiler_free(&fx.c);
    /* a statement at top level is still E0105, and the lines of its lost
     * body (a declaration among them) are skipped as before */
    parse_t2(&fx, "TALK TO THE HAND \"a\"\nHEY CHRISTMAS TREE x\nYOU SET US UP 1\nIT'S SHOWTIME\nYOU HAVE BEEN TERMINATED\n");
    expect_one(ts, &fx, DIAG_E0105, 1, 1, "lost body");
    CHECK(ts, vec_len(fx.m->globals) == 0);
    compiler_free(&fx.c);
}

/* ---- while steps ---------------------------------------------------------------------------- */

static void test_while_step(TestState *ts) {
    Fixture fx;
    const Stmt *s;
    CHECK_STR(ts,
              body_ast(&fx,
                       "STICK AROUND i < n ONE MORE REP i HERE IS MY INVITATION i + 2\nCHILL\n"
                       "STICK AROUND i < n ONE MORE REP i GET UP 1\nCHILL\n"
                       "STICK AROUND i ONE MORE REP IT'S TURBO TIME i\nCHILL\n"
                       "STICK AROUND i ONE MORE REP HE'LL LIVE i\nTALK TO THE HAND i\nCHILL\n"
                       "STICK AROUND f(i) ONE MORE REP i WHAT A HOTHEAD 1\nCHILL",
                       STD_T2),
              "\n    (while @2:1 (binary lt (name i) (name n)) (step (assign @2:33 one-line (name i) (binary add (name "
              "i) (int 2)))))\n"
              "    (while @4:1 (binary lt (name i) (name n)) (step (assign @4:33 compound-add (name i) (int 1))))\n"
              "    (while @6:1 (name i) (step (assign @6:29 inc (name i))))\n"
              "    (while @8:1 (name i) (step (assign @8:29 dec (name i)))\n"
              "      (print @9:1 (name i)))\n"
              "    (while @11:1 (call paren (name f) (name i)) (step (assign @11:32 compound-shl (name i) (int 1))))");
    s = main_stmt(&fx, 1);
    if (s) {
        CHECK(ts, s->while_.step && span_at(&fx, s->while_.step_span, 4, 20, 12));
        CHECK(ts, span_at(&fx, s->span, 4, 1, 42)); /* the whole line */
        CHECK(ts, span_at(&fx, s->while_.step->span, 4, 33, 10)); /* the tail */
    }
    expect_none(ts, &fx, "while steps");
    compiler_free(&fx.c);
    /* errors: E0115 for a comparison, a chain-style tail, a stray GET TO THE
     * CHOPPER (reported, then accepted), ONE MORE REP alone */
    body_ast(&fx,
             "STICK AROUND i ONE MORE REP i < 3\nCHILL\n"            /* 2: E0115 */
             "STICK AROUND i ONE MORE REP i\nCHILL\n"                /* 4: E0101 */
             "STICK AROUND i ONE MORE REP GET TO THE CHOPPER i GET UP 1\nCHILL\n" /* 6: E0101 */
             "ONE MORE REP i GET UP 1\n"                             /* 8: E0101 */
             "STICK AROUND i ONE MORE REP\nCHILL\n"                  /* 9: E0107 */
             "TALK TO THE HAND 1",
             STD_T2);
    {
        static const WantDiag want[] = {{DIAG_E0115, 2, 31}, {DIAG_E0101, 4, 30}, {DIAG_E0101, 6, 29},
                                        {DIAG_E0101, 8, 1},  {DIAG_E0107, 9, 28}};
        expect_diags(ts, &fx, want, 5, "while step errors");
        s = main_stmt(&fx, 2);
        CHECK(ts, s && s->kind == STMT_WHILE && s->while_.step && s->while_.step->assign.form == ASSIGN_COMPOUND);
        if (ndiags(&fx) == 5) CHECK(ts, vec_len(fx.c.diag.diags[2]->fixits) == 1);
        /* every loop still closed by its own CHILL */
        s = main_stmt(&fx, 5);
        CHECK(ts, s && s->kind == STMT_PRINT);
    }
    compiler_free(&fx.c);
    body_ast(&fx, "STICK AROUND i ONE MORE REP i GET UP 1\nCHILL", STD_T1);
    expect_one(ts, &fx, DIAG_E0109, 2, 16, "t1 while step");
    compiler_free(&fx.c);
}

/* ---- TWO WEEKS and the contextual words ----------------------------------------------------- */

static void test_for(TestState *ts) {
    Fixture fx;
    const Stmt *s;
    CHECK_STR(ts,
              body_ast(&fx,
                       "TWO WEEKS i FROM 0 UNTIL 10\nCHILL\n"
                       "TWO WEEKS i: u8 FROM 250 UNTIL 255 BY 10\nCHILL\n"
                       "TWO WEEKS i FROM n GET DOWN 1 UNTIL -1 BY -1\nCHILL\n"
                       "TWO WEEKS i FROM f(0) UNTIL g(x, y) BY IF IT BLEEDS c WE CAN KILL IT 1 BULLSHIT 2\nCHILL",
                       STD_T2),
              "\n    (for @2:1 i (from (int 0)) (until (int 10)))\n"
              "    (for @4:1 i (type u8) (from (int 250)) (until (int 255)) (by (int 10)))\n"
              "    (for @6:1 i (from (binary sub (name n) (int 1))) (until (int -1)) (by (int -1)))\n"
              "    (for @8:1 i (from (call paren (name f) (int 0))) (until (call paren (name g) (name x) (name y))) (by "
              "(ternary (name c) (int 1) (int 2))))");
    expect_none(ts, &fx, "for loops");
    s = main_stmt(&fx, 1);
    if (s) {
        CHECK(ts, span_at(&fx, s->for_.var.span, 4, 11, 1) && span_at(&fx, s->for_.colon_span, 4, 12, 1));
        CHECK(ts, span_at(&fx, s->for_.from_span, 4, 17, 4) && span_at(&fx, s->for_.until_span, 4, 26, 5));
        CHECK(ts, span_at(&fx, s->for_.by_span, 4, 36, 2) && span_at(&fx, s->span, 4, 1, 40));
        CHECK(ts, span_at(&fx, s->for_.end_span, 5, 1, 5));
    }
    s = main_stmt(&fx, 0);
    CHECK(ts, s && s->for_.by == NULL && span_is_none(s->for_.by_span));
    compiler_free(&fx.c);
    /* variables named FROM, UNTIL, BY and IN: anywhere outside the header,
     * as the loop variable, and inside brackets in the header */
    CHECK_STR(ts,
              body_ast(&fx,
                       "HEY CHRISTMAS TREE UNTIL YOU SET US UP 10\n"
                       "HEY CHRISTMAS TREE BY YOU SET US UP 2\n"
                       "HEY CHRISTMAS TREE IN YOU SET US UP BY GET UP UNTIL\n"
                       "HEY CHRISTMAS TREE FROM\n"
                       "GET TO THE CHOPPER FROM HERE IS MY INVITATION IN YOU'RE FIRED BY\n"
                       "TWO WEEKS UNTIL FROM 0 UNTIL 3\nTALK TO THE HAND UNTIL, BY, IN\nCHILL\n"
                       "TWO WEEKS IN FROM (FROM) UNTIL f(UNTIL, BY) BY (IN GET DOWN BY)\nCHILL\n"
                       "TWO WEEKS FROM FROM 0 UNTIL (UNTIL) BY (BY)\nCHILL\n"
                       "TWO WEEKS BY: u8 FROM I'M A COP YOU IDIOT(u8, IN) UNTIL @max(u8)\nCHILL",
                       STD_T2),
              "\n    (decl @2:1 UNTIL (int 10))\n"
              "    (decl @3:1 BY (int 2))\n"
              "    (decl @4:1 IN (binary add (name BY) (name UNTIL)))\n"
              "    (decl @5:1 FROM)\n"
              "    (assign @6:1 one-line (name FROM) (binary mul (name IN) (name BY)))\n"
              "    (for @7:1 UNTIL (from (int 0)) (until (int 3))\n"
              "      (print @8:1 (name UNTIL) (name BY) (name IN)))\n"
              "    (for @10:1 IN (from (paren (name FROM))) (until (call paren (name f) (name UNTIL) (name BY))) (by "
              "(paren (binary sub (name IN) (name BY)))))\n"
              "    (for @12:1 FROM (from (int 0)) (until (paren (name UNTIL))) (by (paren (name BY))))\n"
              "    (for @14:1 BY (type u8) (from (cast (type u8) (name IN))) (until (@max (type u8))))");
    expect_none(ts, &fx, "contextual words");
    compiler_free(&fx.c);
    /* a header word in operand position is a name when what follows can
     * follow an operand (the documented examples, parse_expr.h) */
    CHECK_STR(ts,
              body_ast(&fx,
                       "TWO WEEKS i FROM UNTIL UNTIL BY\nCHILL\n"
                       "TWO WEEKS i FROM FROM UNTIL 3\nCHILL\n"
                       "TWO WEEKS i FROM 0 UNTIL IN\nCHILL\n"
                       "TWO WEEKS i FROM 0 UNTIL 3 BY BY\nCHILL\n"
                       "TWO WEEKS i FROM -FROM UNTIL 1 GET UP UNTIL\nCHILL\n"
                       "TWO WEEKS i FROM 0 UNTIL BY(3)",
                       STD_T2),
              "\n    (for @2:1 i (from (name UNTIL)) (until (name BY)))\n"
              "    (for @4:1 i (from (name FROM)) (until (int 3)))\n"
              "    (for @6:1 i (from (int 0)) (until (name IN)))\n"
              "    (for @8:1 i (from (int 0)) (until (int 3)) (by (name BY)))\n"
              "    (for @10:1 i (from (unary neg (name FROM))) (until (binary add (int 1) (name UNTIL))))\n"
              "    (for @12:1 i (from (int 0)) (until (call paren (name BY) (int 3))))");
    compiler_free(&fx.c);
    /* E0117: a header word followed by another operand (a value is missing
     * in front of it) */
    body_ast(&fx,
             "TWO WEEKS i FROM UNTIL 3\nCHILL\n"          /* 2: E0117 at UNTIL */
             "TWO WEEKS i FROM 0 UNTIL BY 2\nCHILL\n"     /* 4: E0117 at BY */
             "TWO WEEKS i FROM 0 UNTIL 1 BY IN x\nCHILL\n" /* 6: E0117 at IN */
             "TWO WEEKS i FROM -FROM 1 UNTIL 1\nCHILL\n"  /* 8: after a prefix operator */
             "TWO WEEKS i FROM 0 UNTIL 1 GET UP FROM 2\nCHILL\n" /* 10: after an infix operator */
             "TWO WEEKS i FROM 0 UNTIL (BY) BY 2\nCHILL\n" /* 12: fine */
             "TALK TO THE HAND 1",
             STD_T2);
    {
        static const WantDiag want[] = {{DIAG_E0117, 2, 18}, {DIAG_E0117, 4, 26}, {DIAG_E0117, 6, 31},
                                        {DIAG_E0117, 8, 19}, {DIAG_E0117, 10, 35}};
        expect_diags(ts, &fx, want, 5, "E0117");
        if (ndiags(&fx) == 5) {
            const Diagnostic *d = fx.c.diag.diags[0];
            CHECK(ts, strstr(d->msg, "header word `UNTIL`") != NULL);
            /* no fix-it: `(UNTIL) 3` would not parse either */
            CHECK(ts, vec_len(d->fixits) == 0);
        }
        /* every loop is still closed by its CHILL; the last one is clean */
        s = main_stmt(&fx, 5);
        CHECK(ts, s && s->kind == STMT_FOR && s->for_.by && s->for_.until->parens == 1);
        CHECK(ts, main_stmt(&fx, 6) && main_stmt(&fx, 6)->kind == STMT_PRINT);
    }
    compiler_free(&fx.c);
    /* header shape errors (M7: for-in parses; its header errors are in
     * test_parse_m7.c, two of them here) */
    body_ast(&fx,
             "TWO WEEKS i TO 10\nCHILL\n"                  /* 2: E0101 expected FROM */
             "TWO WEEKS i FROM 0 TO 10\nCHILL\n"           /* 4: E0101 expected UNTIL */
             "TWO WEEKS i FROM 0\nCHILL\n"                 /* 6: E0101 at end of line */
             "TWO WEEKS i FROM 0 UNTIL 9 BY 1 2\nCHILL\n"  /* 8: E0102 */
             "TWO WEEKS x IN\nCHILL\n"                     /* 10: E0112 (M7: no source) */
             "TWO WEEKS i, x FROM 0 UNTIL 3\nCHILL\n"      /* 12: E0101 (M7: expected IN) */
             "TWO WEEKS GET UP FROM 0 UNTIL 1\nCHILL\n"    /* 14: E0107 */
             "TWO WEEKS i: FROM 0 UNTIL 1\nCHILL\n"        /* 16: E0114 missing type */
             "TALK TO THE HAND 1",
             STD_T2);
    {
        static const WantDiag want[] = {{DIAG_E0101, 2, 13}, {DIAG_E0101, 4, 20}, {DIAG_E0101, 6, 19},
                                        {DIAG_E0102, 8, 33}, {DIAG_E0112, 10, 15}, {DIAG_E0101, 12, 16},
                                        {DIAG_E0107, 14, 11}, {DIAG_E0114, 16, 14}};
        expect_diags(ts, &fx, want, 8, "for header errors");
        if (ndiags(&fx) == 8) CHECK(ts, any_text_has(fx.c.diag.diags[0], "`FROM` or `IN`"));
        CHECK(ts, main_stmt(&fx, 8) && main_stmt(&fx, 8)->kind == STMT_PRINT);
    }
    compiler_free(&fx.c);
    /* --std=t1: one E0109 at TWO WEEKS, the body is parsed */
    body_ast(&fx, "TWO WEEKS i FROM 0 UNTIL 3\nTALK TO THE HAND 1\nCHILL\nTALK TO THE HAND 2", STD_T1);
    expect_one(ts, &fx, DIAG_E0109, 2, 1, "t1 for");
    s = main_stmt(&fx, 0);
    CHECK(ts, s && s->kind == STMT_FOR && vec_len(s->for_.body.stmts) == 1 && main_stmt(&fx, 1));
    compiler_free(&fx.c);
}

/* ---- do-while, jumps, labels ---------------------------------------------------------------- */

static void test_do_jumps_labels(TestState *ts) {
    Fixture fx;
    const Stmt *s;
    CHECK_STR(ts,
              body_ast(&fx,
                       "LET'S PARTY outer\n"
                       "// a comment line\n"
                       "SHUT UP another one\n"
                       "\n"
                       "STICK AROUND @NO PROBLEMO\n"
                       "LET'S PARTY inner\n"
                       "TWO WEEKS i FROM 0 UNTIL 3\n"
                       "GET OUT outer\n"
                       "DON'T DISTURB MY FRIEND HE'S DEAD TIRED inner\n"
                       "GET OUT\n"
                       "DON'T DISTURB MY FRIEND HE'S DEAD TIRED // comment\n"
                       "CHILL\n"
                       "CHILL\n"
                       "LET'S PARTY again\n"
                       "COME ON DO IT\n"
                       "GET OUT again\n"
                       "DO IT AGAIN x < f(3)\n"
                       "COME ON DO IT\n"
                       "DO IT AGAIN @I LIED",
                       STD_T2),
              "\n    (while @6:1 (label outer) (bool true)\n"
              "      (for @8:1 (label inner) i (from (int 0)) (until (int 3))\n"
              "        (break @9:1 outer)\n"
              "        (continue @10:1 inner)\n"
              "        (break @11:1)\n"
              "        (continue @12:1)))\n"
              "    (do-while @16:1 (label again) (binary lt (name x) (call paren (name f) (int 3)))\n"
              "      (break @17:1 again))\n"
              "    (do-while @19:1 (bool false))");
    expect_none(ts, &fx, "do / jumps / labels");
    s = main_stmt(&fx, 0);
    if (s) {
        CHECK(ts, span_at(&fx, s->while_.loop.label.span, 2, 13, 5) && span_at(&fx, s->while_.loop.label_span, 2, 1, 17));
        CHECK(ts, s->while_.loop.loop_id == 0); /* [sema] */
    }
    s = main_stmt(&fx, 1);
    if (s) {
        CHECK(ts, span_at(&fx, s->do_.cond_span, 18, 1, 11));
        CHECK(ts, span_at(&fx, s->do_.body.span, 16, 1, 39) && span_ends(&fx, s->do_.body.span, 18, 12));
        CHECK(ts, s->do_.body.stmts[0]->jump.target == NULL); /* [sema] */
    }
    compiler_free(&fx.c);
    /* errors */
    body_ast(&fx,
             "LET'S PARTY lonely\nTALK TO THE HAND 1\n"     /* 2: M7: a goto target (STMT_LABEL) */
             "LET'S PARTY a\nLET'S PARTY b\nSTICK AROUND x\nCHILL\n" /* 4: M7: `a` a STMT_LABEL; `b` names the loop */
             "GET OUT GET UP\n"                             /* 8: E0107 */
             "GET OUT a b\n"                                /* 9: E0102 */
             "COME ON DO IT x\nDO IT AGAIN\n"               /* 10: E0102, 11: E0112 */
             "LET'S PARTY\n",                               /* 12: E0107 */
             STD_T2);
    {
        static const WantDiag want[] = {{DIAG_E0107, 8, 9}, {DIAG_E0102, 9, 11}, {DIAG_E0102, 10, 15},
                                        {DIAG_E0112, 11, 12}, {DIAG_E0107, 12, 12}};
        expect_diags(ts, &fx, want, 5, "jump and label errors");
        CHECK(ts, main_stmt(&fx, 0) && main_stmt(&fx, 0)->kind == STMT_LABEL);
        CHECK(ts, main_stmt(&fx, 1) && main_stmt(&fx, 1)->kind == STMT_PRINT);
        CHECK(ts, main_stmt(&fx, 2) && main_stmt(&fx, 2)->kind == STMT_LABEL);
        s = main_stmt(&fx, 3);
        CHECK(ts, s && s->kind == STMT_WHILE && s->while_.loop.label.name && strcmp(s->while_.loop.label.name, "b") == 0);
    }
    compiler_free(&fx.c);
    /* --std=t1 */
    body_ast(&fx,
             "LET'S PARTY a\nCOME ON DO IT\nGET OUT\nDON'T DISTURB MY FRIEND HE'S DEAD TIRED\nDO IT AGAIN 1\n"
             "TALK TO THE HAND 1",
             STD_T1);
    {
        static const WantDiag want[] = {{DIAG_E0109, 2, 1}, {DIAG_E0109, 3, 1}, {DIAG_E0109, 4, 1}, {DIAG_E0109, 5, 1}};
        expect_diags(ts, &fx, want, 4, "t1 do / jumps");
        CHECK(ts, main_stmt(&fx, 0) && main_stmt(&fx, 0)->kind == STMT_DO_WHILE && main_stmt(&fx, 1) &&
                      main_stmt(&fx, 1)->kind == STMT_PRINT);
    }
    compiler_free(&fx.c);
}

/* ---- switch and exit ----------------------------------------------------------------------- */

static void test_switch_exit(TestState *ts) {
    Fixture fx;
    const Stmt *s;
    CHECK_STR(ts,
              body_ast(&fx,
                       "WHO IS YOUR DADDY AND WHAT DOES HE DO x GET UP 1\n"
                       "YOU LACK DISCIPLINE\n"
                       "TALK TO THE HAND \"default\"\n"
                       "MY DAD IS 1, 2, K GET UP 3\n"
                       "MY DAD IS 'A'\n"
                       "STICK AROUND y\n"
                       "WHO IS YOUR DADDY AND WHAT DOES HE DO y\n"
                       "MY DAD IS 0\n"
                       "GET OUT\n"
                       "STOP WHINING\n"
                       "CHILL\n"
                       "STOP WHINING\n"
                       "WHO IS YOUR DADDY AND WHAT DOES HE DO z\n"
                       "STOP WHINING\n"
                       "I WON'T BE BACK\n"
                       "I WON'T BE BACK f(1) GET UP 2",
                       STD_T2),
              "\n    (switch @2:1 (binary add (name x) (int 1))\n"
              "      (default @3:1\n"
              "        (print @4:1 (string \"default\")))\n"
              "      (case @5:1 (int 1) (int 2) (binary add (name K) (int 3)))\n"
              "      (case @6:1 (char 65)\n"
              "        (while @7:1 (name y)\n"
              "          (switch @8:1 (name y)\n"
              "            (case @9:1 (int 0)\n"
              "              (break @10:1))))))\n"
              "    (switch @14:1 (name z))\n"
              "    (exit @16:1)\n"
              "    (exit @17:1 (binary add (call paren (name f) (int 1)) (int 2)))");
    expect_none(ts, &fx, "switch");
    s = main_stmt(&fx, 0);
    if (s) {
        CHECK(ts, s->switch_.default_index == 0 && vec_len(s->switch_.cases) == 3);
        CHECK(ts, span_at(&fx, s->switch_.end_span, 13, 1, 12));
        CHECK(ts, s->switch_.cases[0].is_default && vec_len(s->switch_.cases[0].values) == 0);
        CHECK(ts, span_at(&fx, s->switch_.cases[1].span, 5, 1, 26));
        CHECK(ts, span_at(&fx, s->switch_.cases[1].body.span, 5, 1, 40)); /* through the next arm */
        CHECK(ts, span_ends(&fx, s->switch_.cases[2].body.span, 13, 13)); /* through STOP WHINING */
    }
    s = main_stmt(&fx, 1);
    CHECK(ts, s && s->switch_.default_index == -1 && vec_len(s->switch_.cases) == 0);
    compiler_free(&fx.c);
    /* errors: E0118, E0416 (both defaults kept), arms outside a switch,
     * a missing value */
    body_ast(&fx,
             "WHO IS YOUR DADDY AND WHAT DOES HE DO x\n"  /* 2 */
             "TALK TO THE HAND 0\n"                       /* 3: E0118 */
             "TALK TO THE HAND 00\n"                      /* 4 (once per switch) */
             "YOU LACK DISCIPLINE\n"                      /* 5 */
             "MY DAD IS 1,\n"                           /* 6: E0112 */
             "YOU LACK DISCIPLINE\n"                      /* 7: E0416 */
             "STOP WHINING\n"                             /* 8 */
             "MY DAD IS 3\n"                            /* 9: E0101 */
             "YOU LACK DISCIPLINE\n"                      /* 10: E0101 */
             "WHO IS YOUR DADDY AND WHAT DOES HE DO\n"    /* 11: E0112 */
             "STOP WHINING\n"                             /* 12 */
             "I WON'T BE BACK 1 2",                       /* 13: E0102 */
             STD_T2);
    {
        static const WantDiag want[] = {{DIAG_E0118, 3, 1},  {DIAG_E0112, 6, 13}, {DIAG_E0416, 7, 1},
                                        {DIAG_E0101, 9, 1},  {DIAG_E0101, 10, 1}, {DIAG_E0112, 11, 38},
                                        {DIAG_E0102, 13, 19}};
        expect_diags(ts, &fx, want, 7, "switch errors");
        if (ndiags(&fx) == 7) {
            const Diagnostic *d = fx.c.diag.diags[2];
            CHECK(ts, vec_len(d->notes) == 1 && span_at(&fx, d->notes[0].span, 5, 1, 19));
        }
        s = main_stmt(&fx, 0);
        CHECK(ts, s && s->kind == STMT_SWITCH && vec_len(s->switch_.cases) == 3 && s->switch_.default_index == 0);
        CHECK(ts, s && s->switch_.cases[2].is_default);
    }
    compiler_free(&fx.c);
    /* --std=t1 */
    body_ast(&fx, "WHO IS YOUR DADDY AND WHAT DOES HE DO x\nMY DAD IS 1\nTALK TO THE HAND 1\nSTOP WHINING\n"
                  "I WON'T BE BACK 2\nTALK TO THE HAND 3",
             STD_T1);
    {
        static const WantDiag want[] = {{DIAG_E0109, 2, 1}, {DIAG_E0109, 6, 1}};
        expect_diags(ts, &fx, want, 2, "t1 switch / exit");
        CHECK(ts, main_stmt(&fx, 0) && main_stmt(&fx, 0)->kind == STMT_SWITCH && main_stmt(&fx, 2) &&
                      main_stmt(&fx, 2)->kind == STMT_PRINT);
    }
    compiler_free(&fx.c);
}

/* ---- block-stack recovery, nesting limit, phrase typos, re-splitting -------------------------- */

static void test_blocks(TestState *ts) {
    Fixture fx;
    /* unclosed new blocks: E0103 names the opener and the expected closer */
    parse_t2(&fx, "IT'S SHOWTIME\nTWO WEEKS i FROM 0 UNTIL 3\nTALK TO THE HAND 1\nYOU HAVE BEEN TERMINATED\n");
    expect_one(ts, &fx, DIAG_E0103, 2, 1, "unclosed for");
    if (ndiags(&fx) == 1)
        CHECK(ts, strstr(fx.c.diag.diags[0]->msg, "`TWO WEEKS` opened at 2:1 was never closed: expected `CHILL` before "
                                                  "`YOU HAVE BEEN TERMINATED` at 4:1") != NULL);
    compiler_free(&fx.c);
    parse_t2(&fx, "IT'S SHOWTIME\nCOME ON DO IT\nTALK TO THE HAND 1\n");
    {
        static const WantDiag want[] = {{DIAG_E0103, 2, 1}, {DIAG_E0103, 1, 1}};
        expect_diags(ts, &fx, want, 2, "unclosed do");
        if (ndiags(&fx) == 2)
            CHECK(ts, strstr(fx.c.diag.diags[0]->msg, "expected `DO IT AGAIN` before end of file") != NULL);
    }
    compiler_free(&fx.c);
    /* an if inside a case, missing its closer: the next arm unwinds it */
    parse_t2(&fx, "IT'S SHOWTIME\nWHO IS YOUR DADDY AND WHAT DOES HE DO x\nMY DAD IS 1\n"
                  "BECAUSE I'M GOING TO SAY PLEASE y\nTALK TO THE HAND 1\nMY DAD IS 2\nSTOP WHINING\n"
                  "YOU HAVE BEEN TERMINATED\n");
    expect_one(ts, &fx, DIAG_E0103, 4, 1, "if unwound by an arm");
    {
        const Stmt *s = main_stmt(&fx, 0);
        CHECK(ts, s && s->kind == STMT_SWITCH && vec_len(s->switch_.cases) == 2 && !span_is_none(s->switch_.end_span));
    }
    compiler_free(&fx.c);
    /* a switch never closed: the loop's CHILL unwinds it */
    parse_t2(&fx, "IT'S SHOWTIME\nSTICK AROUND x\nWHO IS YOUR DADDY AND WHAT DOES HE DO x\nMY DAD IS 1\n"
                  "CHILL\nYOU HAVE BEEN TERMINATED\n");
    expect_one(ts, &fx, DIAG_E0103, 3, 1, "switch unwound by CHILL");
    if (ndiags(&fx) == 1) CHECK(ts, strstr(fx.c.diag.diags[0]->msg, "expected `STOP WHINING` before `CHILL`") != NULL);
    compiler_free(&fx.c);
    /* mismatched closers: E0104 with a fix-it, recovered as the right one */
    parse_t2(&fx, "IT'S SHOWTIME\nCOME ON DO IT\nTALK TO THE HAND 1\nCHILL\nTWO WEEKS i FROM 0 UNTIL 1\n"
                  "STOP WHINING\nYOU HAVE BEEN TERMINATED\n");
    {
        static const WantDiag want[] = {{DIAG_E0104, 4, 1}, {DIAG_E0104, 6, 1}};
        expect_diags(ts, &fx, want, 2, "mismatched closers");
        CHECK(ts, main_stmt(&fx, 1) && main_stmt(&fx, 1)->kind == STMT_FOR);
        /* `DO IT AGAIN` needs a condition: no fix-it (it would not parse),
         * a help instead; STOP WHINING -> CHILL has one */
        if (ndiags(&fx) == 2) {
            CHECK(ts, vec_len(fx.c.diag.diags[0]->fixits) == 0);
            CHECK(ts, any_text_has(fx.c.diag.diags[0], "DO IT AGAIN <condition>"));
            CHECK(ts, vec_len(fx.c.diag.diags[1]->fixits) == 1 &&
                          strcmp(fx.c.diag.diags[1]->fixits[0].replacement, "CHILL") == 0);
        }
    }
    compiler_free(&fx.c);
    /* main's exit status line later in main: E0101 naming its place, with a
     * fix-it moving the line (insert after IT'S SHOWTIME, delete here) */
    parse_t2(&fx, "IT'S SHOWTIME\nTALK TO THE HAND 1\nGIVE THESE PEOPLE AIR i32\nYOU HAVE BEEN TERMINATED\n");
    expect_one(ts, &fx, DIAG_E0101, 3, 1, "misplaced exit status");
    if (ndiags(&fx) == 1) {
        const Diagnostic *d = fx.c.diag.diags[0];
        CHECK(ts, strstr(d->msg, "must come directly after `IT'S SHOWTIME`") != NULL);
        CHECK(ts, vec_len(d->fixits) == 2 && strcmp(d->fixits[0].replacement, "GIVE THESE PEOPLE AIR i32\n") == 0 &&
                      d->fixits[0].span.lo == 14 && d->fixits[1].replacement[0] == '\0' &&
                      d->fixits[1].span.lo == 33 && d->fixits[1].span.hi == 59);
    }
    compiler_free(&fx.c);
    /* closers outside any block */
    parse_t2(&fx, "IT'S SHOWTIME\nDO IT AGAIN x\nSTOP WHINING\nYOU HAVE BEEN TERMINATED\nMY DAD IS 1\n");
    {
        static const WantDiag want[] = {{DIAG_E0104, 2, 1}, {DIAG_E0104, 3, 1}, {DIAG_E0104, 5, 1}};
        expect_diags(ts, &fx, want, 3, "stray closers");
    }
    compiler_free(&fx.c);
    /* nesting beyond the limit: one E0111 per kind, then parsing goes on */
    {
        static const char *const open[] = {"TWO WEEKS i FROM 0 UNTIL 1", "COME ON DO IT",
                                           "WHO IS YOUR DADDY AND WHAT DOES HE DO x\nYOU LACK DISCIPLINE",
                                           "LET'S PARTY l\nSTICK AROUND x ONE MORE REP x GET UP 1"};
        static const char *const close[] = {"CHILL", "DO IT AGAIN x", "STOP WHINING", "CHILL"};
        size_t k, i;
        for (k = 0; k < 4; k++) {
            StrBuf sb;
            Arena a;
            arena_init(&a, 0);
            strbuf_init(&sb, &a);
            strbuf_puts(&sb, "IT'S SHOWTIME\n");
            for (i = 0; i < 3000; i++) strbuf_printf(&sb, "%s\n", open[k]);
            for (i = 0; i < 3000; i++) strbuf_printf(&sb, "%s\n", close[k]);
            strbuf_puts(&sb, "TALK TO THE HAND 1\nYOU HAVE BEEN TERMINATED\n");
            parse_t2(&fx, strbuf_cstr(&sb));
            CHECK(ts, ndiags(&fx) == 1 && fx.c.diag.diags[0]->code == DIAG_E0111);
            CHECK(ts, main_stmt(&fx, 1) && main_stmt(&fx, 1)->kind == STMT_PRINT);
            compiler_free(&fx.c);
            arena_free(&a);
        }
    }
    /* phrase typos of the new phrases: E0110 (or the lexer's E0006 for a
     * broken apostrophe word), then parsed as the phrase */
    parse_t2(&fx, "IT'S SHOWTIME\n"
                  "TWO WEKS i FROM 0 UNTIL 3\n"
                  "GET OTU\n"
                  "CHILL\n"
                  "LETS PARTY l\n"
                  "COME ON DOO IT\n"
                  "DONT DISTURB MY FRIEND HES DEAD TIRED l\n"
                  "DO IT AGAIN x\n"
                  "WHO IS YOUR DADY AND WHAT DOES HE DO x\n"
                  "MY DADY IS 1\n"
                  "YOU LACK DISCIPLIN\n"
                  "STOP WHINNING\n"
                  "I WONT BE BACK 1\n"
                  "IT CANT BE BARGAINED WITH K YOU SET US UP 1\n"
                  "YOU HAVE BEEN TERMINATED\n");
    {
        static const WantDiag want[] = {{DIAG_E0110, 2, 1},  {DIAG_E0110, 3, 1},  {DIAG_E0110, 5, 1},
                                        {DIAG_E0110, 6, 1},  {DIAG_E0110, 7, 1},  {DIAG_E0110, 9, 1},
                                        {DIAG_E0110, 10, 1}, {DIAG_E0110, 11, 1}, {DIAG_E0110, 12, 1},
                                        {DIAG_E0110, 13, 1}, {DIAG_E0110, 14, 1}};
        expect_diags(ts, &fx, want, 11, "phrase typos");
        CHECK(ts, main_stmt(&fx, 0) && main_stmt(&fx, 0)->kind == STMT_FOR);
        CHECK(ts, main_stmt(&fx, 1) && main_stmt(&fx, 1)->kind == STMT_DO_WHILE &&
                      main_stmt(&fx, 1)->do_.loop.label.name);
        CHECK(ts, main_stmt(&fx, 2) && main_stmt(&fx, 2)->kind == STMT_SWITCH &&
                      vec_len(main_stmt(&fx, 2)->switch_.cases) == 2);
        CHECK(ts, main_stmt(&fx, 3) && main_stmt(&fx, 3)->kind == STMT_EXIT);
        CHECK(ts, main_stmt(&fx, 4) && main_stmt(&fx, 4)->kind == STMT_DECL && main_stmt(&fx, 4)->decl.is_const);
    }
    compiler_free(&fx.c);
    /* legacy atom lists re-split the new phrases into names (W0001), in both
     * dialects */
    {
        LangStd stds[2] = {STD_T2, STD_T1};
        size_t k;
        for (k = 0; k < 2; k++) {
            const Stmt *s;
            body_ast(&fx, "DO IT NOW f GET OUT TWO WEEKS", stds[k]);
            expect_one(ts, &fx, DIAG_W0001, 2, 13, "resplit");
            s = main_stmt(&fx, 0);
            CHECK(ts, s && s->kind == STMT_CALL && vec_len(s->call.call->call.args) == 4);
            compiler_free(&fx.c);
        }
    }
}

int main(void) {
    TestState ts = {0, 0};
    test_floats(&ts);
    test_calls(&ts);
    test_headers(&ts);
    test_globals(&ts);
    test_while_step(&ts);
    test_for(&ts);
    test_do_jumps_labels(&ts);
    test_switch_exit(&ts);
    test_blocks(&ts);
    printf("test_parse_m3: %d checks, %d failures\n", ts.checks, ts.failures);
    return ts.failures ? 1 : 0;
}
