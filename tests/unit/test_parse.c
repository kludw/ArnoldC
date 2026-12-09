/* test_parse.c - unit tests for the parser (src/front/parse.c,
 * parse_legacy.c), phrase suggestions (src/diag/suggest.c), the AST dump,
 * and the M0 lowering / C emission path.
 *
 *   - AST goldens for every M1 construct (main, methods with parameters and
 *     GIVE THESE PEOPLE AIR, declarations with and without YOU SET US UP,
 *     chains with every legacy operator, if/else, while, legacy, re-split
 *     and parenthesised calls, MARS, read-int with and without a target,
 *     I'LL BE BACK), with spans; layout (indentation, blank lines and
 *     comments inside constructs, CRLF, BOM, no final newline);
 *   - §4.1: soft BULLSHIT / CHILL, atom-list re-splitting with W0001 and its
 *     fix-it (default dialect only), negative-literal atoms, E0011, E0107,
 *     E0008, and the --std=t1 rejections (E0109);
 *   - M2+ syntax: exactly one E0199 per construct, with recovery;
 *   - block-stack errors (E0103 naming the opener and what was found,
 *     E0104 naming both ends), syntax errors, multiple independent errors,
 *     error limit, deep nesting;
 *   - phrase typos (E0110 and continued parsing), suggest_phrase /
 *     suggest_name, and the legacy `RIGHT? WRONG! VAR` test;
 *   - every tests/legacy file parses (no .diag: no diagnostics at all, in
 *     both dialects);
 *   - E0204 (second main, from sema); --emit=c output compiles with
 *     `cc -std=c11 -Wall -Wextra -Wpedantic -Werror` together with a tiny
 *     fake runtime, and the program prints the expected text (skipped with
 *     a message if no cc is available).
 */
#if !defined(_POSIX_C_SOURCE) || _POSIX_C_SOURCE < 200809L
#undef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#if defined(__APPLE__) && !defined(_DARWIN_C_SOURCE)
#define _DARWIN_C_SOURCE /* mkdtemp */
#endif

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <dirent.h>

#include "compiler.h"
#include "diag/diag.h"
#include "diag/suggest.h"
#include "sema/sema.h"
#include "driver/rtcache.h"
#include "emit/emit.h"
#include "emit/mangle.h"
#include "front/ast.h"
#include "front/parse.h"
#include "lir/lir.h"
#include "util/strbuf.h"
#include "util/vec.h"

typedef struct TestState {
    int checks;
    int failures;
    int skipped;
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

/* ---- helpers ------------------------------------------------------------- */

typedef struct Fixture {
    Compiler c;
    const SourceFile *src;
    AstModule *m;
} Fixture;

static void fx_init(Fixture *fx) {
    Options o;
    options_init(&o);
    o.plain = true;
    o.color = COLOR_NEVER;
    o.error_limit = 0;
    compiler_init(&fx->c, &o);
}

static AstModule *fx_parse(Fixture *fx, const char *path, const char *text, size_t len) {
    fx_init(fx);
    fx->src = source_add(&fx->c.sources, path, text, len);
    fx->m = parse_module(&fx->c, fx->src);
    return fx->m;
}

#define PARSE(fx, text) fx_parse((fx), "hello.arnoldc", (text), sizeof(text) - 1)

static size_t ndiags(const Fixture *fx) { return vec_len(fx->c.diag.diags); }

/* Rendered diagnostics, for failure messages. */
static const char *all_diags(Fixture *fx) {
    StrBuf sb;
    size_t i;
    strbuf_init(&sb, &fx->c.arena);
    for (i = 0; i < ndiags(fx); i++) diag_render_human(&fx->c.diag, fx->c.diag.diags[i], &sb, false);
    return strbuf_cstr(&sb);
}

/* Diagnostic i has `code` with its primary span starting at line:col. */
static bool diag_is(Fixture *fx, size_t i, DiagCode code, unsigned line, unsigned col) {
    const Diagnostic *d;
    LineCol lc;
    if (i >= ndiags(fx)) return false;
    d = fx->c.diag.diags[i];
    if (d->code != code) return false;
    if (d->span.file != fx->src->id) return false;
    lc = source_line_col(fx->src, d->span.lo);
    return lc.line == line && lc.col == col;
}

static void expect_one_diag(TestState *ts, Fixture *fx, DiagCode code, unsigned line, unsigned col) {
    bool ok = ndiags(fx) == 1 && diag_is(fx, 0, code, line, col);
    if (!ok) {
        fprintf(stderr, "expected exactly one %s at %u:%u, got %zu:\n%s\n", diag_info(code)->id, line, col,
                ndiags(fx), all_diags(fx));
    }
    CHECK(ts, ok);
}

static const char *ast_text(Fixture *fx) {
    StrBuf sb;
    strbuf_init(&sb, &fx->c.arena);
    ast_dump(fx->m, &sb);
    return strbuf_cstr(&sb);
}

static const char *lir_text(Fixture *fx, LProgram *p) {
    StrBuf sb;
    strbuf_init(&sb, &fx->c.arena);
    lir_dump(p, &sb);
    return strbuf_cstr(&sb);
}

/* ---- parsing the M0 subset ---------------------------------------------------- */

static const char HELLO[] = "IT'S SHOWTIME\nTALK TO THE HAND \"hello world\"\nYOU HAVE BEEN TERMINATED\n";
static const char HELLO_AST[] =
    "(module \"hello.arnoldc\"\n"
    "  (main @1:1\n"
    "    (print @2:1 (string \"hello world\"))))\n";

static void test_hello(TestState *ts) {
    Fixture fx;
    LProgram *p;
    PARSE(&fx, HELLO);
    CHECK(ts, ndiags(&fx) == 0);
    CHECK_STR(ts, ast_text(&fx), HELLO_AST);
    CHECK(ts, vec_len(fx.m->decls) == 1 && fx.m->decls[0]->kind == DECL_MAIN);
    if (vec_len(fx.m->decls) == 1) {
        const FuncDecl *f = &fx.m->decls[0]->func;
        LineCol lc = source_line_col(fx.src, f->close_span.lo);
        CHECK(ts, lc.line == 3 && lc.col == 1);
        CHECK(ts, f->name.name == NULL);
    }
    p = lower_program(&fx.c, fx.m);
    CHECK(ts, ndiags(&fx) == 0);
    CHECK(ts, p->main != NULL && vec_len(p->funcs) == 1);
    CHECK_STR(ts, lir_text(&fx, p),
              "func main() void                        ; 1:1\n"
              "  print_str \"hello world\"               ; 2:1\n"
              "  print_newline                         ; 2:1\n"
              "  return                                ; 3:1\n");
    compiler_free(&fx.c);
}

static void test_variants(TestState *ts) {
    /* CRLF, BOM, blank lines, indentation, a comment, no final newline */
    static const char SRC[] = "\xEF\xBB\xBF\r\n\r\nIT'S SHOWTIME\r\n\r\n   TALK TO THE HAND \"a\"\r\n"
                              "\tTALK TO THE HAND 42 // the answer\r\n\r\nYOU HAVE BEEN TERMINATED";
    Fixture fx;
    PARSE(&fx, SRC);
    if (ndiags(&fx)) fprintf(stderr, "%s\n", all_diags(&fx));
    CHECK(ts, ndiags(&fx) == 0);
    CHECK_STR(ts, ast_text(&fx),
              "(module \"hello.arnoldc\"\n"
              "  (main @3:1\n"
              "    (print @5:4 (string \"a\"))\n"
              "    (print @6:2 (int 42))))\n");
    compiler_free(&fx.c);
}

static void test_integers(TestState *ts) {
    static const char SRC[] = "IT'S SHOWTIME\n"
                              "TALK TO THE HAND 0\n"
                              "TALK TO THE HAND -111\n"
                              "TALK TO THE HAND 2147483647\n"
                              "TALK TO THE HAND -2147483648\n"
                              "TALK TO THE HAND \"\"\n"
                              "YOU HAVE BEEN TERMINATED\n";
    Fixture fx;
    LProgram *p;
    PARSE(&fx, SRC);
    if (ndiags(&fx)) fprintf(stderr, "%s\n", all_diags(&fx));
    CHECK(ts, ndiags(&fx) == 0);
    CHECK_STR(ts, ast_text(&fx),
              "(module \"hello.arnoldc\"\n"
              "  (main @1:1\n"
              "    (print @2:1 (int 0))\n"
              "    (print @3:1 (int -111))\n"
              "    (print @4:1 (int 2147483647))\n"
              "    (print @5:1 (int -2147483648))\n"
              "    (print @6:1 (string \"\"))))\n");
    p = lower_program(&fx.c, fx.m);
    CHECK(ts, ndiags(&fx) == 0);
    CHECK_STR(ts, lir_text(&fx, p),
              "func main() void                        ; 1:1\n"
              "  print_int (i32 0)                     ; 2:1\n"
              "  print_newline                         ; 2:1\n"
              "  print_int (i32 -111)                  ; 3:1\n"
              "  print_newline                         ; 3:1\n"
              "  print_int (i32 2147483647)            ; 4:1\n"
              "  print_newline                         ; 4:1\n"
              "  print_int (i32 -2147483648)           ; 5:1\n"
              "  print_newline                         ; 5:1\n"
              "  print_str \"\"                          ; 6:1\n"
              "  print_newline                         ; 6:1\n"
              "  return                                ; 7:1\n");
    /* the negative literal's span covers the '-' */
    {
        const Expr *e = fx.m->decls[0]->func.body.stmts[1]->print.args[0];
        LineCol lc = source_line_col(fx.src, e->span.lo);
        CHECK(ts, e->kind == EXPR_INT && e->int_lit.negative && e->int_lit.magnitude == 111);
        CHECK(ts, lc.line == 3 && lc.col == 18 && e->span.hi - e->span.lo == 4);
    }
    compiler_free(&fx.c);
}

static void test_empty_main(TestState *ts) {
    Fixture fx;
    PARSE(&fx, "IT'S SHOWTIME\nYOU HAVE BEEN TERMINATED");
    CHECK(ts, ndiags(&fx) == 0);
    CHECK_STR(ts, ast_text(&fx), "(module \"hello.arnoldc\"\n  (main @1:1))\n");
    compiler_free(&fx.c);
}

/* ---- helpers for the M1 parser tests ---------------------------------------------- */

static AstModule *fx_parse_std(Fixture *fx, const char *text, LangStd std) {
    Options o;
    options_init(&o);
    o.plain = true;
    o.color = COLOR_NEVER;
    o.error_limit = 0;
    o.std = std;
    compiler_init(&fx->c, &o);
    fx->src = source_add(&fx->c.sources, "hello.arnoldc", text, strlen(text));
    fx->m = parse_module(&fx->c, fx->src);
    return fx->m;
}

#define PARSE_STD(fx, text, std) fx_parse_std((fx), (text), (std))

static size_t nerrors(const Fixture *fx) { return fx->c.diag.error_count; }

/* Exactly the diagnostics `want` (code@line:col each), in order. */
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
        for (i = 0; i < n; i++)
            fprintf(stderr, " %s@%u:%u", diag_info(want[i].code)->id, want[i].line, want[i].col);
        fprintf(stderr, "\ngot %zu:\n%s\n", ndiags(fx), all_diags(fx));
    }
    CHECK(ts, ok);
}

static bool span_at(const Fixture *fx, Span s, unsigned line, unsigned col, unsigned len) {
    LineCol lc;
    if (s.file != fx->src->id) return false;
    lc = source_line_col(fx->src, s.lo);
    return lc.line == line && lc.col == col && s.hi - s.lo == len;
}

static const Stmt *main_stmt(const Fixture *fx, size_t i) {
    const FuncDecl *f;
    if (vec_len(fx->m->decls) == 0 || fx->m->decls[0]->kind != DECL_MAIN) return NULL;
    f = &fx->m->decls[0]->func;
    return i < vec_len(f->body.stmts) ? f->body.stmts[i] : NULL;
}

static size_t count_code(const Fixture *fx, DiagCode code) {
    size_t i, n = 0;
    for (i = 0; i < ndiags(fx); i++)
        if (fx->c.diag.diags[i]->code == code) n++;
    return n;
}

/* ---- AST goldens: every M1 construct ----------------------------------------------- */

static const char ALL_CONSTRUCTS[] =
    "IT'S SHOWTIME\n"
    "HEY CHRISTMAS TREE a\n"
    "YOU SET US UP 2\n"
    "HEY CHRISTMAS TREE z\n"
    "GET TO THE CHOPPER a\n"
    "HERE IS MY INVITATION a\n"
    "GET UP 3\n"
    "GET DOWN -1\n"
    "YOU'RE FIRED b\n"
    "HE HAD TO SPLIT 2\n"
    "I LET HIM GO 5\n"
    "YOU ARE NOT YOU YOU ARE ME 4\n"
    "LET OFF SOME STEAM BENNET @NO PROBLEMO\n"
    "KNOCK KNOCK @I LIED\n"
    "CONSIDER THAT A DIVORCE a\n"
    "ENOUGH TALK\n"
    "BECAUSE I'M GOING TO SAY PLEASE a\n"
    "TALK TO THE HAND \"then\"\n"
    "BULLSHIT\n"
    "TALK TO THE HAND a\n"
    "YOU HAVE NO RESPECT FOR LOGIC\n"
    "BECAUSE I'M GOING TO SAY PLEASE @I LIED\n"
    "YOU HAVE NO RESPECT FOR LOGIC\n"
    "STICK AROUND a\n"
    "GET YOUR ASS TO MARS a\n"
    "DO IT NOW sub a 1\n"
    "CHILL\n"
    "DO IT NOW show\n"
    "DO IT NOW show(a, -7, @NO PROBLEMO)\n"
    "GET YOUR ASS TO MARS z\n"
    "DO IT NOW\n"
    "I WANT TO ASK YOU A BUNCH OF QUESTIONS AND I WANT TO HAVE THEM ANSWERED IMMEDIATELY\n"
    "DO IT NOW\n"
    "\n"
    "I WANT TO ASK YOU A BUNCH OF QUESTIONS AND I WANT TO HAVE THEM ANSWERED IMMEDIATELY\n"
    "I'LL BE BACK\n"
    "YOU HAVE BEEN TERMINATED\n"
    "\n"
    "LISTEN TO ME VERY CAREFULLY sub\n"
    "I NEED YOUR CLOTHES YOUR BOOTS AND YOUR MOTORCYCLE x\n"
    "I NEED YOUR CLOTHES YOUR BOOTS AND YOUR MOTORCYCLE y\n"
    "GIVE THESE PEOPLE AIR\n"
    "I'LL BE BACK x\n"
    "HASTA LA VISTA, BABY\n"
    "LISTEN TO ME VERY CAREFULLY show\n"
    "HASTA LA VISTA, BABY";

static const char ALL_CONSTRUCTS_AST[] =
    "(module \"hello.arnoldc\"\n"
    "  (main @1:1\n"
    "    (decl @2:1 a (int 2))\n"
    "    (decl @4:1 z)\n"
    "    (assign @5:1 chain (name a) (chain (name a) (add (int 3)) (sub (int -1)) (mul (name b)) (div (int 2)) "
    "(mod (int 5)) (eq (int 4)) (gt (bool true)) (land (bool false)) (lor (name a))))\n"
    "    (if @17:1 (name a)\n"
    "      (then\n"
    "        (print @18:1 (string \"then\")))\n"
    "      (else @19:1\n"
    "        (print @20:1 (name a))))\n"
    "    (if @22:1 (bool false)\n"
    "      (then))\n"
    "    (while @24:1 (name a)\n"
    "      (call-stmt @25:1 (target (name a)) (call legacy (name sub) (name a) (int 1))))\n"
    "    (call-stmt @28:1 (call legacy (name show)))\n"
    "    (call-stmt @29:1 (call paren (name show) (name a) (int -7) (bool true)))\n"
    "    (call-stmt @30:1 (target (name z)) (read-int))\n"
    "    (call-stmt @33:1 (read-int))\n"
    "    (return @36:1))\n"
    "  (func @39:1 sub (params x y) (returns) legacy\n"
    "    (return @43:1 (name x)))\n"
    "  (func @45:1 show (params) legacy))\n";

static void test_ast_goldens(TestState *ts) {
    Fixture fx;
    const Stmt *s;
    PARSE_STD(&fx, ALL_CONSTRUCTS, STD_T2);
    if (ndiags(&fx)) fprintf(stderr, "%s\n", all_diags(&fx));
    CHECK(ts, ndiags(&fx) == 0);
    CHECK_STR(ts, ast_text(&fx), ALL_CONSTRUCTS_AST);

    /* spans */
    s = main_stmt(&fx, 2); /* the chain */
    CHECK(ts, s && s->kind == STMT_ASSIGN && s->assign.form == ASSIGN_CHAIN);
    if (s && s->kind == STMT_ASSIGN) {
        const Expr *ch = s->assign.value;
        CHECK(ts, span_at(&fx, s->span, 5, 1, 20));                 /* GET TO THE CHOPPER a */
        CHECK(ts, span_at(&fx, s->assign.target->span, 5, 20, 1)); /* a */
        CHECK(ts, span_at(&fx, s->assign.end_span, 16, 1, 11));     /* ENOUGH TALK */
        CHECK(ts, ch->kind == EXPR_CHAIN && vec_len(ch->chain.steps) == 9);
        if (ch->kind == EXPR_CHAIN && vec_len(ch->chain.steps) == 9) {
            CHECK(ts, span_at(&fx, ch->chain.init->span, 6, 23, 1));
            CHECK(ts, span_at(&fx, ch->chain.steps[1].op_span, 8, 1, 8));  /* GET DOWN */
            CHECK(ts, span_at(&fx, ch->chain.steps[1].span, 8, 1, 11));    /* GET DOWN -1 */
            CHECK(ts, span_at(&fx, ch->chain.steps[1].operand->span, 8, 10, 2));
            CHECK(ts, ch->chain.steps[1].operand->int_lit.value == -1);
            CHECK(ts, ch->chain.steps[0].op == BIN_ADD && ch->chain.steps[8].op == BIN_LOR);
        }
    }
    s = main_stmt(&fx, 3); /* if/else */
    if (s && s->kind == STMT_IF) {
        CHECK(ts, s->if_.has_else && span_at(&fx, s->if_.else_span, 19, 1, 8));
        CHECK(ts, span_at(&fx, s->if_.end_span, 21, 1, 29));
        CHECK(ts, vec_len(s->if_.then_block.stmts) == 1 && vec_len(s->if_.else_block.stmts) == 1);
    } else {
        CHECK(ts, false);
    }
    s = main_stmt(&fx, 5); /* while */
    CHECK(ts, s && s->kind == STMT_WHILE && span_at(&fx, s->while_.end_span, 27, 1, 5));
    if (s && s->kind == STMT_WHILE) {
        const Stmt *c = s->while_.body.stmts[0];
        CHECK(ts, c->kind == STMT_CALL && span_at(&fx, c->call.mars_span, 25, 1, 20));
        CHECK(ts, span_at(&fx, c->call.target->span, 25, 22, 1));
        CHECK(ts, span_at(&fx, c->call.call->call.args_span, 26, 15, 3)); /* a 1 */
        CHECK(ts, c->call.call->call.form == CALL_LEGACY && !c->call.call->call.resplit);
    }
    s = main_stmt(&fx, 6); /* DO IT NOW show: empty args span right after the callee */
    if (s && s->kind == STMT_CALL) CHECK(ts, span_at(&fx, s->call.call->call.args_span, 28, 15, 0));
    s = main_stmt(&fx, 7); /* paren call */
    if (s && s->kind == STMT_CALL) {
        CHECK(ts, span_at(&fx, s->call.call->call.args_span, 29, 15, 21)); /* (a, -7, @NO PROBLEMO) */
        CHECK(ts, span_at(&fx, s->call.call->call.callee->span, 29, 11, 4));
    }
    s = main_stmt(&fx, 8); /* read-int with a target */
    if (s && s->kind == STMT_CALL) {
        CHECK(ts, s->call.call->kind == EXPR_READ_INT && span_at(&fx, s->call.call->span, 32, 1, 83));
        CHECK(ts, span_at(&fx, s->span, 30, 1, 22));
    }
    s = main_stmt(&fx, 9); /* read-int without a target: reads and discards */
    CHECK(ts, s && s->kind == STMT_CALL && s->call.target == NULL && s->call.call->kind == EXPR_READ_INT);
    {
        const FuncDecl *f;
        CHECK(ts, vec_len(fx.m->decls) == 3);
        if (vec_len(fx.m->decls) == 3) {
            f = &fx.m->decls[0]->func;
            CHECK(ts, span_at(&fx, f->close_span, 37, 1, 24));
            f = &fx.m->decls[1]->func;
            CHECK(ts, fx.m->decls[1]->kind == DECL_FUNC && f->legacy_header && f->returns_value);
            CHECK(ts, span_at(&fx, f->name.span, 39, 29, 3));
            CHECK(ts, vec_len(f->params) == 2 && span_at(&fx, f->params[1].name.span, 41, 52, 1));
            CHECK(ts, vec_len(f->params) == 2 && span_at(&fx, f->params[0].span, 40, 1, 52));
            CHECK(ts, span_at(&fx, f->returns_span, 42, 1, 21));
            CHECK(ts, span_at(&fx, f->close_span, 44, 1, 20));
            CHECK(ts, f->sym == NULL && f->locals == NULL && !f->implicit_return); /* [sema] untouched */
            f = &fx.m->decls[2]->func;
            CHECK(ts, !f->returns_value && vec_len(f->params) == 0 && span_at(&fx, f->close_span, 46, 1, 20));
        }
    }
    CHECK(ts, fx.m->main == NULL); /* [sema] */
    compiler_free(&fx.c);

    /* the same program is plain 1.x except the parenthesised call and the
     * declaration without YOU SET US UP: exactly those two are E0109 under t1 */
    {
        static const WantDiag want[] = {{DIAG_E0109, 4, 1}, {DIAG_E0109, 29, 11}};
        PARSE_STD(&fx, ALL_CONSTRUCTS, STD_T1);
        expect_diags(ts, &fx, want, 2, "t1 golden");
        CHECK_STR(ts, ast_text(&fx), ALL_CONSTRUCTS_AST);
        compiler_free(&fx.c);
    }
}

/* Indentation, blank lines and comments between the lines of a construct,
 * a missing final newline, tabs and trailing blanks (all accepted by 1.x's
 * EOL rule or the lexer). */
static void test_layout(TestState *ts) {
    static const char SRC[] = "IT'S SHOWTIME \t\n"
                              "\tHEY CHRISTMAS TREE v \r\n"
                              "\n"
                              "\t// initial value\n"
                              "\tYOU SET US UP -2147483648\n"
                              "\tGET TO THE CHOPPER v\t\n"
                              "\n"
                              "\t\tHERE IS MY INVITATION v\n"
                              "\n"
                              "\t\tGET UP 1 \n"
                              "\tENOUGH TALK\n"
                              "\tGET YOUR ASS TO MARS v\n"
                              "\n"
                              "\tDO IT NOW f v\t\n"
                              "YOU HAVE BEEN TERMINATED\n"
                              "LISTEN TO ME VERY CAREFULLY f\n"
                              "\n"
                              "I NEED YOUR CLOTHES YOUR BOOTS AND YOUR MOTORCYCLE p\n"
                              "\n"
                              "GIVE THESE PEOPLE AIR\n"
                              "\n"
                              "I'LL BE BACK p\t\n"
                              "HASTA LA VISTA, BABY";
    Fixture fx;
    PARSE(&fx, SRC);
    if (ndiags(&fx)) fprintf(stderr, "%s\n", all_diags(&fx));
    CHECK(ts, ndiags(&fx) == 0);
    CHECK_STR(ts, ast_text(&fx),
              "(module \"hello.arnoldc\"\n"
              "  (main @1:1\n"
              "    (decl @2:2 v (int -2147483648))\n"
              "    (assign @6:2 chain (name v) (chain (name v) (add (int 1))))\n"
              "    (call-stmt @12:2 (target (name v)) (call legacy (name f) (name v))))\n"
              "  (func @16:1 f (params p) (returns) legacy\n"
              "    (return @22:1 (name p))))\n");
    compiler_free(&fx.c);
}

/* ---- §4.1: soft keywords, re-splitting, negative atoms ------------------------------- */

static void test_resplit(TestState *ts) {
    Fixture fx;
    const Stmt *s;

    /* soft keywords are names in every name and operand slot */
    PARSE(&fx, "IT'S SHOWTIME\nHEY CHRISTMAS TREE CHILL\nYOU SET US UP 1\nHEY CHRISTMAS TREE BULLSHIT\n"
               "YOU SET US UP CHILL\nTALK TO THE HAND BULLSHIT\nSTICK AROUND CHILL\nGET TO THE CHOPPER CHILL\n"
               "HERE IS MY INVITATION BULLSHIT\nGET DOWN CHILL\nENOUGH TALK\nCHILL\n"
               "BECAUSE I'M GOING TO SAY PLEASE BULLSHIT\nBULLSHIT\nDO IT NOW CHILL BULLSHIT CHILL\n"
               "YOU HAVE NO RESPECT FOR LOGIC\nYOU HAVE BEEN TERMINATED\n");
    if (ndiags(&fx)) fprintf(stderr, "%s\n", all_diags(&fx));
    CHECK(ts, ndiags(&fx) == 0);
    CHECK_STR(ts, ast_text(&fx),
              "(module \"hello.arnoldc\"\n"
              "  (main @1:1\n"
              "    (decl @2:1 CHILL (int 1))\n"
              "    (decl @4:1 BULLSHIT (name CHILL))\n"
              "    (print @6:1 (name BULLSHIT))\n"
              "    (while @7:1 (name CHILL)\n"
              "      (assign @8:1 chain (name CHILL) (chain (name BULLSHIT) (sub (name CHILL)))))\n"
              "    (if @13:1 (name BULLSHIT)\n"
              "      (then)\n"
              "      (else @14:1\n"
              "        (call-stmt @15:1 (call legacy (name CHILL) (name BULLSHIT) (name CHILL)))))))\n");
    compiler_free(&fx.c);

    /* DO IT NOW f GET UP: two variables, one W0001 (its f(a, b) fix-it is
     * added by sema, test_sema.c) */
    PARSE(&fx, "IT'S SHOWTIME\nDO IT NOW f GET UP\nYOU HAVE BEEN TERMINATED\n");
    expect_one_diag(ts, &fx, DIAG_W0001, 2, 13);
    CHECK(ts, nerrors(&fx) == 0);
    s = main_stmt(&fx, 0);
    CHECK(ts, s && s->kind == STMT_CALL && s->call.call->kind == EXPR_CALL);
    if (s && s->kind == STMT_CALL && s->call.call->kind == EXPR_CALL) {
        const Expr *call = s->call.call;
        CHECK(ts, call->call.form == CALL_LEGACY && call->call.resplit && vec_len(call->call.args) == 2);
        if (vec_len(call->call.args) == 2) {
            CHECK(ts, call->call.args[0]->kind == EXPR_NAME && strcmp(call->call.args[0]->name.name, "GET") == 0);
            CHECK(ts, strcmp(call->call.args[1]->name.name, "UP") == 0);
            /* re-split identifiers get the span of their own word */
            CHECK(ts, span_at(&fx, call->call.args[0]->span, 2, 13, 3));
            CHECK(ts, span_at(&fx, call->call.args[1]->name.span, 2, 17, 2));
        }
    }
    if (ndiags(&fx) == 1) {
        Diagnostic *d = fx.c.diag.diags[0];
        CHECK(ts, vec_len(d->fixits) == 0);
        if (s && s->kind == STMT_CALL && s->call.call->kind == EXPR_CALL)
            CHECK(ts, s->call.call->call.resplit_diag == d);
    }
    CHECK_STR(ts, ast_text(&fx),
              "(module \"hello.arnoldc\"\n"
              "  (main @1:1\n"
              "    (call-stmt @2:1 (call legacy resplit (name f) (name GET) (name UP)))))\n");
    compiler_free(&fx.c);

    /* ... and under --std=t1: the same parse, W0001 without the fix-it */
    PARSE_STD(&fx, "IT'S SHOWTIME\nDO IT NOW f GET UP\nYOU HAVE BEEN TERMINATED\n", STD_T1);
    expect_one_diag(ts, &fx, DIAG_W0001, 2, 13);
    if (ndiags(&fx) == 1) CHECK(ts, vec_len(fx.c.diag.diags[0]->fixits) == 0);
    compiler_free(&fx.c);

    /* DO IT NOW f a -1: two arguments (negative literal after a space) */
    PARSE_STD(&fx, "IT'S SHOWTIME\nDO IT NOW f a -1 -2147483648 0\nYOU HAVE BEEN TERMINATED\n", STD_T1);
    CHECK(ts, ndiags(&fx) == 0);
    CHECK_STR(ts, ast_text(&fx),
              "(module \"hello.arnoldc\"\n"
              "  (main @1:1\n"
              "    (call-stmt @2:1 (call legacy (name f) (name a) (int -1) (int -2147483648) (int 0)))))\n");
    s = main_stmt(&fx, 0);
    if (s && s->kind == STMT_CALL) {
        const Expr *a1 = s->call.call->call.args[1];
        CHECK(ts, a1->int_lit.negative && a1->int_lit.magnitude == 1 && a1->int_lit.value == -1);
        CHECK(ts, span_at(&fx, a1->span, 2, 15, 2));
        CHECK(ts, s->call.call->call.args[2]->int_lit.value == -2147483648LL);
    }
    compiler_free(&fx.c);

    /* any other '-' in an atom list is an error, as in 1.x */
    PARSE(&fx, "IT'S SHOWTIME\nDO IT NOW f a-1\nDO IT NOW f a - 1\nDO IT NOW f -x\nYOU HAVE BEEN TERMINATED\n");
    {
        static const WantDiag want[] = {{DIAG_E0106, 2, 14}, {DIAG_E0106, 3, 15}, {DIAG_E0106, 4, 13}};
        expect_diags(ts, &fx, want, 3, "minus in atom lists");
    }
    compiler_free(&fx.c);

    /* DO IT NOW GET UP x calls GET with UP and x */
    PARSE(&fx, "IT'S SHOWTIME\nGET YOUR ASS TO MARS r\nDO IT NOW GET UP x\nYOU HAVE BEEN TERMINATED\n");
    expect_one_diag(ts, &fx, DIAG_W0001, 3, 11);
    CHECK_STR(ts, ast_text(&fx),
              "(module \"hello.arnoldc\"\n"
              "  (main @1:1\n"
              "    (call-stmt @2:1 (target (name r)) (call legacy resplit (name GET) (name UP) (name x)))))\n");
    compiler_free(&fx.c);

    /* every phrase in the list is re-split, reported as ONE W0001 for the
     * call (primary: the first phrase, a label on the next); @-literals and
     * soft keywords are atoms, not re-split phrases */
    PARSE(&fx, "IT'S SHOWTIME\nDO IT NOW f KNOCK KNOCK @NO PROBLEMO I LET HIM GO CHILL -3\nYOU HAVE BEEN TERMINATED\n");
    expect_one_diag(ts, &fx, DIAG_W0001, 2, 13);
    if (ndiags(&fx) == 1) {
        const Diagnostic *d = fx.c.diag.diags[0];
        CHECK(ts, strstr(d->msg, "2 phrases") != NULL);
        CHECK(ts, vec_len(d->labels) == 1);
        if (vec_len(d->labels) == 1) CHECK(ts, span_at(&fx, d->labels[0].span, 2, 38, 12));
    }
    CHECK_STR(ts, ast_text(&fx),
              "(module \"hello.arnoldc\"\n"
              "  (main @1:1\n"
              "    (call-stmt @2:1 (call legacy resplit (name f) (name KNOCK) (name KNOCK) (bool true) (name I) "
              "(name LET) (name HIM) (name GO) (name CHILL) (int -3)))))\n");
    compiler_free(&fx.c);

    /* the W0001 fix-it compiles: the parenthesised form parses to the same call */
    PARSE(&fx, "IT'S SHOWTIME\nDO IT NOW f(KNOCK, KNOCK, @NO PROBLEMO, I, LET, HIM, GO, CHILL, -3)\n"
               "DO IT NOW GET(UP, x)\nYOU HAVE BEEN TERMINATED\n");
    CHECK(ts, ndiags(&fx) == 0);
    CHECK_STR(ts, ast_text(&fx),
              "(module \"hello.arnoldc\"\n"
              "  (main @1:1\n"
              "    (call-stmt @2:1 (call paren (name f) (name KNOCK) (name KNOCK) (bool true) (name I) "
              "(name LET) (name HIM) (name GO) (name CHILL) (int -3)))\n"
              "    (call-stmt @3:1 (call paren (name GET) (name UP) (name x)))))\n");
    compiler_free(&fx.c);

    /* a phrase with a word that is not an identifier cannot be re-split */
    PARSE(&fx, "IT'S SHOWTIME\nDO IT NOW f YOU'RE FIRED\nDO IT NOW YOU'RE FIRED\nTALK TO THE HAND 1\n"
               "YOU HAVE BEEN TERMINATED\n");
    {
        static const WantDiag want[] = {{DIAG_E0011, 2, 13}, {DIAG_E0011, 3, 11}};
        expect_diags(ts, &fx, want, 2, "E0011");
        CHECK(ts, main_stmt(&fx, 2) && main_stmt(&fx, 2)->kind == STMT_PRINT);
    }
    compiler_free(&fx.c);

    /* single-name slots: a multi-word phrase keeps its meaning (E0107) */
    PARSE(&fx, "IT'S SHOWTIME\nHEY CHRISTMAS TREE GET UP\nYOU SET US UP 1\nGET TO THE CHOPPER GET\n"
               "HERE IS MY INVITATION 1\nENOUGH TALK\nYOU HAVE BEEN TERMINATED\n");
    expect_one_diag(ts, &fx, DIAG_E0107, 2, 20);
    CHECK(ts, main_stmt(&fx, 1) && main_stmt(&fx, 1)->kind == STMT_ASSIGN); /* `GET` alone is a name */
    compiler_free(&fx.c);
    PARSE(&fx, "IT'S SHOWTIME\nGET YOUR ASS TO MARS KNOCK KNOCK\nDO IT NOW f\nYOU HAVE BEEN TERMINATED\n");
    expect_one_diag(ts, &fx, DIAG_E0107, 2, 22);
    compiler_free(&fx.c);

    /* paren calls are not 1.x: E0109 under --std=t1 */
    PARSE_STD(&fx, "IT'S SHOWTIME\nDO IT NOW f(1)\nYOU HAVE BEEN TERMINATED\n", STD_T1);
    expect_one_diag(ts, &fx, DIAG_E0109, 2, 11);
    compiler_free(&fx.c);
    /* ... and declarations without YOU SET US UP */
    PARSE_STD(&fx, "IT'S SHOWTIME\nHEY CHRISTMAS TREE x\nTALK TO THE HAND x\nYOU HAVE BEEN TERMINATED\n", STD_T1);
    expect_one_diag(ts, &fx, DIAG_E0109, 2, 1);
    compiler_free(&fx.c);
    PARSE(&fx, "IT'S SHOWTIME\nHEY CHRISTMAS TREE x\nTALK TO THE HAND x\nYOU HAVE BEEN TERMINATED\n");
    CHECK(ts, ndiags(&fx) == 0);
    s = main_stmt(&fx, 0);
    CHECK(ts, s && s->kind == STMT_DECL && s->decl.init == NULL);
    compiler_free(&fx.c);

    /* integer literal range: 32-bit, the sign folded first */
    PARSE(&fx, "IT'S SHOWTIME\nHEY CHRISTMAS TREE x\nYOU SET US UP 2147483648\nGET TO THE CHOPPER x\n"
               "HERE IS MY INVITATION -2147483648\nGET UP -2147483649\nENOUGH TALK\nDO IT NOW f 1 4294967296\n"
               "YOU HAVE BEEN TERMINATED\n");
    {
        static const WantDiag want[] = {{DIAG_E0008, 3, 15}, {DIAG_E0008, 6, 8}, {DIAG_E0008, 8, 15}};
        expect_diags(ts, &fx, want, 3, "E0008");
    }
    compiler_free(&fx.c);
}

/* ---- M2+ syntax: one E0199 each, with recovery ------------------------------------------ */

static size_t count_prints(const Block *b) {
    size_t i, n = 0;
    for (i = 0; i < vec_len(b->stmts); i++) {
        const Stmt *s = b->stmts[i];
        if (s->kind == STMT_PRINT) n++;
        if (s->kind == STMT_IF) n += count_prints(&s->if_.then_block) + count_prints(&s->if_.else_block);
        if (s->kind == STMT_WHILE) n += count_prints(&s->while_.body);
    }
    return n;
}

typedef struct UnsupportedCase {
    const char *src;
    unsigned line, col; /* expected E0199 position */
    size_t nprints;     /* TALK TO THE HAND statements that must still be parsed */
} UnsupportedCase;

static void test_unsupported(TestState *ts) {
    static const UnsupportedCase cases[] = {
        /* same-line initialiser, typed declaration (the YOU SET US UP line is skipped) */
        {"IT'S SHOWTIME\nHEY CHRISTMAS TREE x YOU SET US UP 5\nTALK TO THE HAND \"a\"\nYOU HAVE BEEN TERMINATED\n",
         2, 22, 1},
        {"IT'S SHOWTIME\nHEY CHRISTMAS TREE x: i32\nYOU SET US UP 5\nTALK TO THE HAND \"a\"\nYOU HAVE BEEN TERMINATED\n",
         2, 21, 1},
        /* one-line and compound assignment (the rest of the chain is skipped) */
        {"IT'S SHOWTIME\nGET TO THE CHOPPER x HERE IS MY INVITATION 1\nTALK TO THE HAND \"a\"\nYOU HAVE BEEN TERMINATED\n",
         2, 22, 1},
        {"IT'S SHOWTIME\nGET TO THE CHOPPER x GET UP 1\nGET UP 2\nENOUGH TALK\nTALK TO THE HAND \"a\"\n"
         "YOU HAVE BEEN TERMINATED\n",
         2, 22, 1},
        /* symbol operators in a chain step */
        {"IT'S SHOWTIME\nGET TO THE CHOPPER x\nHERE IS MY INVITATION 1\n+ 2\nENOUGH TALK\nTALK TO THE HAND \"a\"\n"
         "YOU HAVE BEEN TERMINATED\n",
         4, 1, 1},
        /* expressions after an operand */
        {"IT'S SHOWTIME\nTALK TO THE HAND 1 GET UP 2\nTALK TO THE HAND \"a\"\nYOU HAVE BEEN TERMINATED\n", 2, 20, 1},
        {"IT'S SHOWTIME\nI'LL BE BACK x + 1\nTALK TO THE HAND \"a\"\nYOU HAVE BEEN TERMINATED\n", 2, 16, 1},
        {"IT'S SHOWTIME\nBECAUSE I'M GOING TO SAY PLEASE x LET OFF SOME STEAM BENNET 3\nTALK TO THE HAND \"a\"\n"
         "YOU HAVE NO RESPECT FOR LOGIC\nYOU HAVE BEEN TERMINATED\n",
         2, 35, 1},
        {"IT'S SHOWTIME\nTALK TO THE HAND - 1\nTALK TO THE HAND \"a\"\nYOU HAVE BEEN TERMINATED\n", 2, 18, 1},
        {"IT'S SHOWTIME\nTALK TO THE HAND GET DOWN x\nTALK TO THE HAND \"a\"\nYOU HAVE BEEN TERMINATED\n", 2, 18, 1},
        {"IT'S SHOWTIME\nDO IT NOW f(a GET UP 1)\nTALK TO THE HAND \"a\"\nYOU HAVE BEEN TERMINATED\n", 2, 15, 1},
        /* several print operands, adjacent strings, char literals */
        {"IT'S SHOWTIME\nTALK TO THE HAND 1, 2\nTALK TO THE HAND \"a\"\nYOU HAVE BEEN TERMINATED\n", 2, 19, 1},
        {"IT'S SHOWTIME\nTALK TO THE HAND \"x\" \"y\"\nTALK TO THE HAND \"a\"\nYOU HAVE BEEN TERMINATED\n", 2, 22, 1},
        {"IT'S SHOWTIME\nTALK TO THE HAND 'A'\nTALK TO THE HAND \"a\"\nYOU HAVE BEEN TERMINATED\n", 2, 18, 1},
        /* an unclosed `(` does not swallow the following lines (no bogus E0103) */
        {"IT'S SHOWTIME\nTALK TO THE HAND (\nTALK TO THE HAND \"a\"\nYOU HAVE BEEN TERMINATED\n", 2, 18, 1},
        /* else-if */
        {"IT'S SHOWTIME\nBECAUSE I'M GOING TO SAY PLEASE x\nBULLSHIT BECAUSE I'M GOING TO SAY PLEASE y\n"
         "TALK TO THE HAND \"a\"\nYOU HAVE NO RESPECT FOR LOGIC\nYOU HAVE BEEN TERMINATED\n",
         3, 10, 1},
        /* typed headers */
        {"LISTEN TO ME VERY CAREFULLY f(a: i64)\nTALK TO THE HAND \"a\"\nHASTA LA VISTA, BABY\n", 1, 30, 1},
        {"LISTEN TO ME VERY CAREFULLY f\nI NEED YOUR CLOTHES YOUR BOOTS AND YOUR MOTORCYCLE a: i32\n"
         "TALK TO THE HAND \"a\"\nHASTA LA VISTA, BABY\n",
         2, 53, 1},
        {"LISTEN TO ME VERY CAREFULLY f\nGIVE THESE PEOPLE AIR i64\nTALK TO THE HAND \"a\"\nHASTA LA VISTA, BABY\n", 2,
         23, 1},
        {"IT'S SHOWTIME\nGIVE THESE PEOPLE AIR i32\nTALK TO THE HAND \"a\"\nYOU HAVE BEEN TERMINATED\n", 2, 1, 1},
        /* the 2.0 panic statement */
        {"IT'S SHOWTIME\nWHAT THE FUCK DID I DO WRONG \"x\"\nTALK TO THE HAND \"a\"\nYOU HAVE BEEN TERMINATED\n",
         2, 1, 1},
    };
    size_t i;
    for (i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        Fixture fx;
        size_t nprint = 0, k;
        fx_parse(&fx, "hello.arnoldc", cases[i].src, strlen(cases[i].src));
        if (!(ndiags(&fx) == 1 && diag_is(&fx, 0, DIAG_E0199, cases[i].line, cases[i].col)))
            fprintf(stderr, "unsupported case %zu:\n%s\n", i, cases[i].src);
        expect_one_diag(ts, &fx, DIAG_E0199, cases[i].line, cases[i].col);
        for (k = 0; k < vec_len(fx.m->decls); k++) nprint += count_prints(&fx.m->decls[k]->func.body);
        if (nprint != cases[i].nprints) fprintf(stderr, "case %zu: %zu prints\n", i, nprint);
        CHECK(ts, nprint == cases[i].nprints);
        compiler_free(&fx.c);
    }
}

/* ---- block-stack and syntax errors -------------------------------------------------- */

static void test_unclosed_main(TestState *ts) {
    Fixture fx;
    const Diagnostic *d;
    PARSE(&fx, "\nIT'S SHOWTIME\nTALK TO THE HAND \"a\"\n");
    expect_one_diag(ts, &fx, DIAG_E0103, 2, 1);
    if (ndiags(&fx) == 1) {
        d = fx.c.diag.diags[0];
        CHECK(ts, strstr(d->msg, "`IT'S SHOWTIME` opened at 2:1") != NULL);
        CHECK(ts, strstr(d->msg, "`YOU HAVE BEEN TERMINATED`") != NULL);
        CHECK(ts, strstr(d->msg, "end of file") != NULL);
        CHECK(ts, vec_len(d->labels) == 1);
    }
    /* the statements before EOF are still in the AST */
    CHECK(ts, vec_len(fx.m->decls) == 1 && vec_len(fx.m->decls[0]->func.body.stmts) == 1);
    CHECK(ts, span_is_none(fx.m->decls[0]->func.close_span));
    compiler_free(&fx.c);

    /* closed by the start of a method instead (the legacy detect_unclosed_main_method shape) */
    PARSE(&fx, "IT'S SHOWTIME\nTALK TO THE HAND \"a\"\nLISTEN TO ME VERY CAREFULLY f\nHASTA LA VISTA, BABY\n");
    expect_one_diag(ts, &fx, DIAG_E0103, 1, 1);
    if (ndiags(&fx) >= 1)
        CHECK(ts, strstr(fx.c.diag.diags[0]->msg, "before `LISTEN TO ME VERY CAREFULLY` at 3:1") != NULL);
    CHECK(ts, vec_len(fx.m->decls) == 2);
    compiler_free(&fx.c);

    /* a loop that is never closed: reported at its opener, naming the
     * closer that was found instead (§7), and main still closes */
    PARSE(&fx, "IT'S SHOWTIME\nSTICK AROUND x\nTALK TO THE HAND \"a\"\nYOU HAVE BEEN TERMINATED\n");
    expect_one_diag(ts, &fx, DIAG_E0103, 2, 1);
    if (ndiags(&fx) == 1)
        CHECK(ts, strstr(fx.c.diag.diags[0]->msg,
                         "`STICK AROUND` opened at 2:1 was never closed: expected `CHILL` before "
                         "`YOU HAVE BEEN TERMINATED` at 4:1") != NULL);
    CHECK(ts, vec_len(fx.m->decls) == 1 && !span_is_none(fx.m->decls[0]->func.close_span));
    compiler_free(&fx.c);

    /* a while inside an if, missing CHILL: the if's closer unwinds it */
    PARSE(&fx, "IT'S SHOWTIME\nBECAUSE I'M GOING TO SAY PLEASE x\nSTICK AROUND y\nTALK TO THE HAND 1\n"
               "YOU HAVE NO RESPECT FOR LOGIC\nTALK TO THE HAND 2\nYOU HAVE BEEN TERMINATED\n");
    expect_one_diag(ts, &fx, DIAG_E0103, 3, 1);
    CHECK(ts, main_stmt(&fx, 1) && main_stmt(&fx, 1)->kind == STMT_PRINT);
    compiler_free(&fx.c);

    /* ... and BULLSHIT for the enclosing if unwinds it too */
    PARSE(&fx, "IT'S SHOWTIME\nBECAUSE I'M GOING TO SAY PLEASE x\nSTICK AROUND y\nBULLSHIT\nTALK TO THE HAND 1\n"
               "YOU HAVE NO RESPECT FOR LOGIC\nYOU HAVE BEEN TERMINATED\n");
    expect_one_diag(ts, &fx, DIAG_E0103, 3, 1);
    CHECK(ts, main_stmt(&fx, 0) && main_stmt(&fx, 0)->kind == STMT_IF && main_stmt(&fx, 0)->if_.has_else);
    compiler_free(&fx.c);

    /* every open block is reported at end of file */
    PARSE(&fx, "LISTEN TO ME VERY CAREFULLY f\nSTICK AROUND y\nTALK TO THE HAND 1\n");
    {
        static const WantDiag want[] = {{DIAG_E0103, 2, 1}, {DIAG_E0103, 1, 1}};
        expect_diags(ts, &fx, want, 2, "nested unclosed at EOF");
    }
    compiler_free(&fx.c);

    /* a chain without ENOUGH TALK stops at the next statement */
    PARSE(&fx, "IT'S SHOWTIME\nGET TO THE CHOPPER VAR\nHERE IS MY INVITATION 1\nTALK TO THE HAND 1\n"
               "YOU HAVE BEEN TERMINATED\n");
    expect_one_diag(ts, &fx, DIAG_E0103, 2, 1);
    if (ndiags(&fx) == 1) CHECK(ts, strstr(fx.c.diag.diags[0]->msg, "expected `ENOUGH TALK`") != NULL);
    CHECK(ts, vec_len(fx.m->decls) == 1 && vec_len(fx.m->decls[0]->func.body.stmts) == 2);
    compiler_free(&fx.c);
}

static void test_mismatched_closer(TestState *ts) {
    Fixture fx;
    PARSE(&fx, "IT'S SHOWTIME\nTALK TO THE HAND \"a\"\nHASTA LA VISTA, BABY\n");
    expect_one_diag(ts, &fx, DIAG_E0104, 3, 1);
    if (ndiags(&fx) == 1) {
        const Diagnostic *d = fx.c.diag.diags[0];
        CHECK(ts, strstr(d->msg, "`HASTA LA VISTA, BABY` cannot close `IT'S SHOWTIME` (opened at 1:1)") != NULL);
        CHECK(ts, vec_len(d->fixits) == 1);
    }
    compiler_free(&fx.c);

    PARSE(&fx, "IT'S SHOWTIME\nCHILL\nTALK TO THE HAND \"a\"\nYOU HAVE BEEN TERMINATED\n");
    expect_one_diag(ts, &fx, DIAG_E0104, 2, 1);
    compiler_free(&fx.c);

    PARSE(&fx, "YOU HAVE BEEN TERMINATED\nIT'S SHOWTIME\nYOU HAVE BEEN TERMINATED\n");
    expect_one_diag(ts, &fx, DIAG_E0104, 1, 1);
    compiler_free(&fx.c);

    /* a mismatched closer inside a loop names both ends */
    PARSE(&fx, "IT'S SHOWTIME\nSTICK AROUND x\nYOU HAVE NO RESPECT FOR LOGIC\nCHILL\nYOU HAVE BEEN TERMINATED\n");
    expect_one_diag(ts, &fx, DIAG_E0104, 3, 1);
    if (ndiags(&fx) == 1)
        CHECK(ts, strstr(fx.c.diag.diags[0]->msg,
                         "`YOU HAVE NO RESPECT FOR LOGIC` cannot close `STICK AROUND` (opened at 2:1): expected "
                         "`CHILL`") != NULL);
    compiler_free(&fx.c);

    /* a wrong closer whose block's own closer never follows closes the
     * block (recovery as if the fix-it were applied): no E0103 as well */
    PARSE(&fx, "IT'S SHOWTIME\nBECAUSE I'M GOING TO SAY PLEASE 1\nTALK TO THE HAND 1\nCHILL\n"
               "YOU HAVE BEEN TERMINATED\n");
    expect_one_diag(ts, &fx, DIAG_E0104, 4, 1);
    CHECK(ts, vec_len(fx.m->decls) == 1 && vec_len(fx.m->decls[0]->func.body.stmts) == 1);
    compiler_free(&fx.c);

    /* ... but a nested block of the same kind still counts as open */
    PARSE(&fx, "IT'S SHOWTIME\nSTICK AROUND x\nYOU HAVE NO RESPECT FOR LOGIC\nSTICK AROUND y\nCHILL\nCHILL\n"
               "YOU HAVE BEEN TERMINATED\n");
    expect_one_diag(ts, &fx, DIAG_E0104, 3, 1);
    compiler_free(&fx.c);

    /* ENOUGH TALK, BULLSHIT without an open chain / if; a second BULLSHIT */
    PARSE(&fx, "IT'S SHOWTIME\nENOUGH TALK\nBULLSHIT\nBECAUSE I'M GOING TO SAY PLEASE x\nBULLSHIT\nBULLSHIT\n"
               "YOU HAVE NO RESPECT FOR LOGIC\nYOU HAVE BEEN TERMINATED\n");
    {
        static const WantDiag want[] = {{DIAG_E0104, 2, 1}, {DIAG_E0101, 3, 1}, {DIAG_E0101, 6, 1}};
        expect_diags(ts, &fx, want, 3, "stray middles");
    }
    compiler_free(&fx.c);
}

static void test_syntax_errors(TestState *ts) {
    Fixture fx;

    PARSE(&fx, "");
    expect_one_diag(ts, &fx, DIAG_E0108, 1, 1);
    compiler_free(&fx.c);

    PARSE(&fx, "\n\n   \n");
    CHECK(ts, ndiags(&fx) == 1 && fx.c.diag.diags[0]->code == DIAG_E0108);
    compiler_free(&fx.c);

    /* a statement outside of any block, then the rest of that lost body */
    PARSE(&fx, "TALK TO THE HAND \"a\"\nHEY CHRISTMAS TREE x\nYOU SET US UP 1\nIT'S SHOWTIME\nYOU HAVE BEEN TERMINATED\n");
    expect_one_diag(ts, &fx, DIAG_E0105, 1, 1);
    CHECK(ts, vec_len(fx.m->decls) == 1);
    compiler_free(&fx.c);

    PARSE(&fx, "IT'S SHOWTIME\nTALK TO THE HAND \"a\" b\nYOU HAVE BEEN TERMINATED\n");
    expect_one_diag(ts, &fx, DIAG_E0102, 2, 22);
    compiler_free(&fx.c);

    PARSE(&fx, "IT'S SHOWTIME now\nYOU HAVE BEEN TERMINATED\n");
    expect_one_diag(ts, &fx, DIAG_E0102, 1, 15);
    compiler_free(&fx.c);

    PARSE(&fx, "IT'S SHOWTIME\nTALK TO THE HAND\nYOU HAVE BEEN TERMINATED\n");
    expect_one_diag(ts, &fx, DIAG_E0106, 2, 17);
    compiler_free(&fx.c);

    /* a non-statement and its continuation lines: one error */
    PARSE(&fx, "IT'S SHOWTIME\nx\nYOU SET US UP 3\nGET UP 4\nENOUGH TALK\nTALK TO THE HAND 1\n"
               "YOU HAVE BEEN TERMINATED\n");
    expect_one_diag(ts, &fx, DIAG_E0101, 2, 1);
    CHECK(ts, vec_len(fx.m->decls) == 1 && vec_len(fx.m->decls[0]->func.body.stmts) == 2);
    compiler_free(&fx.c);

    /* orphan clause lines */
    PARSE(&fx, "IT'S SHOWTIME\nYOU SET US UP 3\nGET UP 4\nTALK TO THE HAND 1\nHERE IS MY INVITATION 2\n"
               "I WANT TO ASK YOU A BUNCH OF QUESTIONS AND I WANT TO HAVE THEM ANSWERED IMMEDIATELY\n"
               "TALK TO THE HAND 1\nGIVE THESE PEOPLE AIR\nYOU HAVE BEEN TERMINATED\n");
    {
        static const WantDiag want[] = {
            {DIAG_E0101, 2, 1}, {DIAG_E0101, 5, 1}, {DIAG_E0101, 8, 1}};
        expect_diags(ts, &fx, want, 3, "orphan clauses");
    }
    compiler_free(&fx.c);

    /* MARS without a call, DO IT NOW without a callee or read-int */
    PARSE(&fx, "IT'S SHOWTIME\nGET YOUR ASS TO MARS r\nTALK TO THE HAND 1\nDO IT NOW\nTALK TO THE HAND 2\n"
               "GET YOUR ASS TO MARS\nDO IT NOW f\nYOU HAVE BEEN TERMINATED\n");
    {
        static const WantDiag want[] = {{DIAG_E0101, 3, 1}, {DIAG_E0107, 4, 10}, {DIAG_E0107, 6, 21}};
        expect_diags(ts, &fx, want, 3, "MARS / DO IT NOW");
        CHECK(ts, main_stmt(&fx, 1) && main_stmt(&fx, 1)->kind == STMT_PRINT);
        CHECK(ts, main_stmt(&fx, 5) && main_stmt(&fx, 5)->kind == STMT_CALL);
    }
    compiler_free(&fx.c);

    /* paren call errors */
    PARSE(&fx, "IT'S SHOWTIME\nDO IT NOW f(a b)\nDO IT NOW f(a,\n b)\nDO IT NOW f(a\nYOU HAVE BEEN TERMINATED\n");
    {
        static const WantDiag want[] = {{DIAG_E0101, 2, 15}, {DIAG_E0101, 5, 14}};
        expect_diags(ts, &fx, want, 2, "paren calls");
        CHECK(ts, main_stmt(&fx, 1) && main_stmt(&fx, 1)->kind == STMT_CALL);
    }
    compiler_free(&fx.c);

    /* method header errors */
    PARSE(&fx, "LISTEN TO ME VERY CAREFULLY f\nGIVE THESE PEOPLE AIR\n"
               "I NEED YOUR CLOTHES YOUR BOOTS AND YOUR MOTORCYCLE a\nGIVE THESE PEOPLE AIR\nI'LL BE BACK a\n"
               "HASTA LA VISTA, BABY\nLISTEN TO ME VERY CAREFULLY\nHASTA LA VISTA, BABY\n");
    {
        static const WantDiag want[] = {{DIAG_E0101, 3, 1}, {DIAG_E0101, 4, 1}, {DIAG_E0107, 7, 28}};
        expect_diags(ts, &fx, want, 3, "method headers");
        CHECK(ts, vec_len(fx.m->decls) == 2);
    }
    compiler_free(&fx.c);

    PARSE(&fx, "hello\n");
    expect_one_diag(ts, &fx, DIAG_E0101, 1, 1);
    compiler_free(&fx.c);

    PARSE(&fx, "IT'S SHOWTIME\nTALK TO THE HAND 2147483648\nTALK TO THE HAND -2147483649\nYOU HAVE BEEN TERMINATED\n");
    CHECK(ts, ndiags(&fx) == 2 && diag_is(&fx, 0, DIAG_E0008, 2, 18) && diag_is(&fx, 1, DIAG_E0008, 3, 18));
    compiler_free(&fx.c);

    /* 1VAR (E0012 from the lexer) is the only error for its declaration */
    PARSE(&fx, "IT'S SHOWTIME\nHEY CHRISTMAS TREE 1VAR\nYOU SET US UP 123\nYOU HAVE BEEN TERMINATED\n");
    expect_one_diag(ts, &fx, DIAG_E0012, 2, 20);
    compiler_free(&fx.c);
}

/* Several independent mistakes: each is reported once, nothing cascades. */
static void test_recovery(TestState *ts) {
    Fixture fx;
    PARSE(&fx, "IT'S SHOWTIME\n"
               "TALK TO THE HAND\n"                                     /* 2: E0106 */
               "HEY CHRISTMAS TREE a\nYOU SET US UP 1\n"
               "GET TO THE CHOPPER a\nHERE IS MY INVITATION a\nGET UP\nGET DOWN 2\nENOUGH TALK\n" /* 7: E0106 */
               "STICK AROUND a\n"
               "DO IT NOW f a -\n"                                      /* 11: E0106 */
               "CHILL\n"
               "BECAUSE I'M GOING TO SAY PLEASE\n"                      /* 13: E0106, body still parsed */
               "TALK TO THE HAND a\n"
               "YOU HAVE NO RESPECT FOR LOGIC\n"
               "HEY CHRISTMAS TREE\nYOU SET US UP 3\n"                  /* 16: E0107 */
               "TALK TO THE HAND \"end\"\n"
               "YOU HAVE BEEN TERMINATED\n");
    {
        static const WantDiag want[] = {
            {DIAG_E0106, 2, 17}, {DIAG_E0106, 7, 7}, {DIAG_E0106, 11, 15}, {DIAG_E0106, 13, 32}, {DIAG_E0107, 16, 19}};
        expect_diags(ts, &fx, want, 5, "independent errors");
    }
    {
        const FuncDecl *f = &fx.m->decls[0]->func;
        CHECK(ts, vec_len(f->body.stmts) == 7);
        CHECK(ts, !span_is_none(f->close_span));
        if (vec_len(f->body.stmts) == 7) {
            CHECK(ts, f->body.stmts[2]->kind == STMT_ASSIGN && vec_len(f->body.stmts[2]->assign.value->chain.steps) == 1);
            CHECK(ts, f->body.stmts[4]->kind == STMT_IF && vec_len(f->body.stmts[4]->if_.then_block.stmts) == 1);
            CHECK(ts, f->body.stmts[5]->kind == STMT_ERROR && f->body.stmts[6]->kind == STMT_PRINT);
        }
    }
    compiler_free(&fx.c);

    /* two independent errors in two methods */
    PARSE(&fx, "LISTEN TO ME VERY CAREFULLY f\nTALK TO THE HAND @I\nHASTA LA VISTA, BABY\n"
               "IT'S SHOWTIME\nDO IT NOW f \"x\"\nYOU HAVE BEEN TERMINATED\n");
    CHECK(ts, nerrors(&fx) == 2 && count_code(&fx, DIAG_E0009) == 1 && diag_is(&fx, 1, DIAG_E0106, 5, 13));
    CHECK(ts, vec_len(fx.m->decls) == 2);
    compiler_free(&fx.c);
}

/* Phrase typos (E0110) and the legacy `RIGHT? WRONG! VAR` test. */
static void test_suggestions(TestState *ts) {
    Fixture fx;
    const Diagnostic *d;

    PARSE(&fx, "IT'S SHOWTIME\nHEY CHRISTMAS TREE x\nYOU SET US UP 1\nGET TO THE CHOPPA x\n"
               "HERE IS MY INVITATION 2\nENOUGH TALK\nTALK TO THE HAND x\nYOU HAVE BEEN TERMINATED\n");
    expect_one_diag(ts, &fx, DIAG_E0110, 4, 1);
    if (ndiags(&fx) == 1) {
        d = fx.c.diag.diags[0];
        CHECK(ts, strstr(d->msg, "`GET TO THE CHOPPA`") != NULL);
        CHECK(ts, d->primary_label && strstr(d->primary_label, "did you mean `GET TO THE CHOPPER`?") != NULL);
        CHECK(ts, vec_len(d->fixits) == 1);
        if (vec_len(d->fixits) == 1) {
            CHECK_STR(ts, d->fixits[0].replacement, "GET TO THE CHOPPER");
            CHECK(ts, span_at(&fx, d->fixits[0].span, 4, 1, 17));
        }
    }
    /* parsing continued as if it had been spelled right */
    CHECK(ts, main_stmt(&fx, 1) && main_stmt(&fx, 1)->kind == STMT_ASSIGN);
    CHECK(ts, main_stmt(&fx, 2) && main_stmt(&fx, 2)->kind == STMT_PRINT);
    compiler_free(&fx.c);

    /* typos in closers, clauses and chain steps keep the block structure */
    PARSE(&fx, "LISTEN TO ME VERY CAREFULY f\nI NEED YOUR CLOTHES YOUR BOOTS AND YOUR MOTORCYLE a\n"
               "GIVE THESE PEOPLE AIR\nHEY CHRISTMAS TREE x\nYOU SET US UPP a\nGET TO THE CHOPPER x\n"
               "HERE IS MY INVITATON x\nGET UPP 1\nENOUGH TALKK\nTALK TO DA HAND x\nI'LL BE BACK x\n"
               "HASTA LA VISTA BABBY\nIT'S SHOWTIME\nYOU HAVE BEEN TERMINATD\n");
    {
        static const WantDiag want[] = {{DIAG_E0110, 1, 1}, {DIAG_E0110, 2, 1}, {DIAG_E0110, 5, 1},
                                        {DIAG_E0110, 7, 1}, {DIAG_E0110, 8, 1}, {DIAG_E0110, 9, 1},
                                        {DIAG_E0110, 10, 1}, {DIAG_E0110, 12, 1}, {DIAG_E0110, 14, 1}};
        expect_diags(ts, &fx, want, 9, "typos");
    }
    CHECK_STR(ts, ast_text(&fx),
              "(module \"hello.arnoldc\"\n"
              "  (func @1:1 f (params a) (returns) legacy\n"
              "    (decl @4:1 x (name a))\n"
              "    (assign @6:1 chain (name x) (chain (name x) (add (int 1))))\n"
              "    (print @10:1 (name x))\n"
              "    (return @11:1 (name x)))\n"
              "  (main @13:1))\n");
    compiler_free(&fx.c);

    /* words that are not close to any phrase: plain E0101 */
    PARSE(&fx, "IT'S SHOWTIME\nPLEASE PRINT x\nYOU HAVE BEEN TERMINATED\n");
    expect_one_diag(ts, &fx, DIAG_E0101, 2, 1);
    compiler_free(&fx.c);

    /* the legacy test: the lexer reports `?`; the parser adds the hint that
     * the line was meant to be a declaration, and the broken chain is one
     * more error (no E0199, nothing else) */
    PARSE(&fx, "IT'S SHOWTIME\nRIGHT? WRONG! VAR\nYOU SET US UP @I LIED\nGET TO THE CHOPPER VAR\n@I LIED\n@I LIED\n"
               "CONSIDER THAT A DIVORCE\n@NO PROBLEMO\nENOUGH TALK\nYOU HAVE BEEN TERMINATED\n");
    {
        static const WantDiag want[] = {{DIAG_E0006, 2, 6}, {DIAG_E0101, 5, 1}};
        expect_diags(ts, &fx, want, 2, "RIGHT? WRONG! VAR");
        if (ndiags(&fx) == 2) {
            d = fx.c.diag.diags[0];
            CHECK(ts, vec_len(d->notes) >= 1 &&
                          strstr(vec_last(d->notes).msg, "did you mean `HEY CHRISTMAS TREE VAR`?") != NULL);
            CHECK(ts, vec_len(d->fixits) == 1 && strcmp(d->fixits[0].replacement, "HEY CHRISTMAS TREE ") == 0);
            d = fx.c.diag.diags[1];
            CHECK(ts, vec_len(d->fixits) == 1 && strcmp(d->fixits[0].replacement, "HERE IS MY INVITATION ") == 0);
        }
    }
    compiler_free(&fx.c);

    /* suggest.c directly */
    {
        static const struct {
            const char *words;
            TokenKind want; /* TK_NONE: no suggestion */
            unsigned used;
        } cases[] = {
            {"GET TO THE CHOPPA X", TK_GET_TO_THE_CHOPPER, 4},
            {"GET TO DA CHOPPER", TK_GET_TO_THE_CHOPPER, 4},
            {"TALK TO HAND", TK_TALK_TO_THE_HAND, 3},
            {"TALK TO THE", TK_TALK_TO_THE_HAND, 3},
            {"YOU HAVE BEEN TERMINATD", TK_YOU_HAVE_BEEN_TERMINATED, 4},
            {"YOU HAVE NO RESPECT LOGIC", TK_YOU_HAVE_NO_RESPECT_FOR_LOGIC, 5},
            {"ENOUGH TALKK", TK_ENOUGH_TALK, 2},
            {"STICK ARUND X", TK_STICK_AROUND, 2},
            {"I WANT TO ASK YOU A BUNCH OF QUESTIONS AND I WANT TO HAVE THEM ANSWERED NOW", TK_I_WANT_TO_ASK_YOU_A_BUNCH_OF_QUESTIONS_AND_I_WANT_TO_HAVE_THEM_ANSWERED_IMMEDIATELY, 16},
            {"GET X", TK_NONE, 0},
            {"KNOCK", TK_NONE, 0},
            {"PLEASE PRINT X", TK_NONE, 0},
            {"RIGHT", TK_NONE, 0},
        };
        size_t i;
        for (i = 0; i < sizeof cases / sizeof cases[0]; i++) {
            SuggestWord w[24];
            size_t n = 0;
            const char *s = cases[i].words;
            PhraseSuggestion out;
            bool found;
            while (*s) {
                const char *b = s;
                while (*s && *s != ' ') s++;
                w[n].text = b;
                w[n].len = (size_t)(s - b);
                n++;
                if (*s) s++;
            }
            memset(&out, 0, sizeof out);
            found = suggest_phrase(w, n, false, &out);
            if (found != (cases[i].want != TK_NONE) || (found && (out.kind != cases[i].want || out.words_used != cases[i].used)))
                fprintf(stderr, "suggest_phrase(\"%s\"): got %s/%u\n", cases[i].words,
                        found ? token_kind_name(out.kind) : "none", found ? out.words_used : 0);
            CHECK(ts, found == (cases[i].want != TK_NONE));
            if (found && cases[i].want != TK_NONE)
                CHECK(ts, out.kind == cases[i].want && out.words_used == cases[i].used);
        }
    }
    {
        Compiler c;
        Options o;
        StrId cands[4];
        options_init(&o);
        compiler_init(&c, &o);
        cands[0] = intern_cstr(&c.strs, "counter");
        cands[1] = intern_cstr(&c.strs, "x");
        cands[2] = intern_cstr(&c.strs, "total");
        cands[3] = intern_cstr(&c.strs, "count");
        CHECK(ts, suggest_name(intern_cstr(&c.strs, "conuter"), cands, 4) == cands[0]); /* transposition */
        CHECK(ts, suggest_name(intern_cstr(&c.strs, "totl"), cands, 4) == cands[2]);
        CHECK(ts, suggest_name(intern_cstr(&c.strs, "y"), cands, 4) == cands[1]);
        CHECK(ts, suggest_name(intern_cstr(&c.strs, "count"), cands, 4) == cands[0]); /* never itself */
        CHECK(ts, suggest_name(intern_cstr(&c.strs, "zzzzzz"), cands, 4) == NULL);
        CHECK(ts, suggest_name(intern_cstr(&c.strs, "abc"), cands, 0) == NULL);
        compiler_free(&c);
    }
}

/* ---- the ported legacy corpus ---------------------------------------------------------- */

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

static bool file_exists(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) return false;
    fclose(f);
    return true;
}

/* Every tests/legacy file without a .diag sidecar parses with no
 * diagnostics in both dialects; the .diag cases never produce E0199, and
 * the four whose error is syntactic report exactly the expected codes. */
static void test_legacy_corpus(TestState *ts) {
    static const char *const suites[] = {"arithmetic", "branch_statement", "feature", "input", "logical", "method"};
    static const struct {
        const char *slug;
        DiagCode codes[2];
        size_t n;
    } syntactic[] = {
        {"arithmetic/detect_faulty_variable_names", {DIAG_E0012, DIAG_E0012}, 1},
        {"logical/detect_faulty_logical_operations", {DIAG_E0006, DIAG_E0101}, 2},
        {"method/detect_unclosed_main_method", {DIAG_E0103, DIAG_E0103}, 2},
        {"method/detect_unclosed_methods", {DIAG_E0103, DIAG_E0103}, 1},
    };
    const char *root = "tests/legacy";
    size_t si, nfiles = 0, nclean = 0, ndiag = 0;
    DIR *probe = opendir(root);
    if (!probe) {
        fprintf(stderr, "test_parse: note: %s not found (run from the repository root); legacy corpus skipped\n", root);
        ts->skipped++;
        return;
    }
    closedir(probe);
    for (si = 0; si < sizeof suites / sizeof suites[0]; si++) {
        char dirpath[512];
        DIR *dir;
        struct dirent *ent;
        snprintf(dirpath, sizeof dirpath, "%s/%s", root, suites[si]);
        dir = opendir(dirpath);
        CHECK(ts, dir != NULL);
        if (!dir) continue;
        while ((ent = readdir(dir)) != NULL) {
            char path[1024], diagpath[1024], slug[512];
            size_t len = strlen(ent->d_name), flen;
            char *text;
            bool has_diag;
            int std;
            if (len <= 8 || strcmp(ent->d_name + len - 8, ".arnoldc") != 0) continue;
            snprintf(path, sizeof path, "%s/%s", dirpath, ent->d_name);
            snprintf(slug, sizeof slug, "%s/%.*s", suites[si], (int)(len - 8), ent->d_name);
            snprintf(diagpath, sizeof diagpath, "%s/%s.diag", root, slug);
            has_diag = file_exists(diagpath);
            text = slurp(path, &flen);
            CHECK(ts, text != NULL);
            if (!text) continue;
            nfiles++;
            for (std = 0; std < 2; std++) {
                Fixture fx;
                Options o;
                options_init(&o);
                o.plain = true;
                o.color = COLOR_NEVER;
                o.error_limit = 0;
                o.std = std ? STD_T1 : STD_T2;
                compiler_init(&fx.c, &o);
                fx.src = source_add(&fx.c.sources, path, text, flen);
                fx.m = parse_module(&fx.c, fx.src);
                CHECK(ts, count_code(&fx, DIAG_E0199) == 0);
                if (!has_diag) {
                    if (ndiags(&fx) != 0) fprintf(stderr, "%s (%s):\n%s\n", path, std ? "t1" : "default", all_diags(&fx));
                    CHECK(ts, ndiags(&fx) == 0);
                    CHECK(ts, vec_len(fx.m->decls) >= 1);
                    if (std == 0 && ndiags(&fx) == 0) nclean++;
                } else {
                    size_t k;
                    for (k = 0; k < sizeof syntactic / sizeof syntactic[0]; k++) {
                        if (strcmp(syntactic[k].slug, slug) == 0) {
                            bool ok = nerrors(&fx) == syntactic[k].n;
                            size_t j;
                            for (j = 0; ok && j < syntactic[k].n; j++)
                                ok = fx.c.diag.diags[j]->code == syntactic[k].codes[j];
                            if (!ok) fprintf(stderr, "%s:\n%s\n", path, all_diags(&fx));
                            CHECK(ts, ok);
                            break;
                        }
                    }
                    if (k == sizeof syntactic / sizeof syntactic[0]) {
                        /* a semantic error case: it must parse cleanly */
                        if (ndiags(&fx) != 0) fprintf(stderr, "%s:\n%s\n", path, all_diags(&fx));
                        CHECK(ts, ndiags(&fx) == 0);
                    }
                    if (std == 0) ndiag++;
                }
                compiler_free(&fx.c);
            }
            free(text);
        }
        closedir(dir);
    }
    /* §9 item 1: 89 cases, 8 of them compile errors */
    if (nfiles != 89 || ndiag != 8) fprintf(stderr, "legacy corpus: %zu files, %zu .diag\n", nfiles, ndiag);
    CHECK(ts, nfiles == 89 && ndiag == 8 && nclean == 81);
}

static void test_two_mains(TestState *ts) {
    Fixture fx;
    LProgram *p;
    PARSE(&fx, "IT'S SHOWTIME\nYOU HAVE BEEN TERMINATED\n\nIT'S SHOWTIME\nYOU HAVE BEEN TERMINATED\n");
    CHECK(ts, ndiags(&fx) == 0 && vec_len(fx.m->decls) == 2);
    CHECK(ts, !sema_check(&fx.c, fx.m));
    expect_one_diag(ts, &fx, DIAG_E0204, 4, 1);
    CHECK(ts, fx.m->main == fx.m->decls[0]);
    p = lower_program(&fx.c, fx.m); /* lowering trusts sema: only m->main's first copy */
    CHECK(ts, vec_len(p->funcs) == 1);
    compiler_free(&fx.c);
}

/* Lots of errors never loop or crash, with and without an error limit. */
static void test_error_limit(TestState *ts) {
    Fixture fx;
    StrBuf src;
    int i;
    Options o;
    options_init(&o);
    o.plain = true;
    o.color = COLOR_NEVER;
    o.error_limit = 5;
    compiler_init(&fx.c, &o);
    strbuf_init(&src, &fx.c.arena);
    strbuf_puts(&src, "IT'S SHOWTIME\n");
    for (i = 0; i < 50; i++) strbuf_puts(&src, "TALK TO THE HAND\nHEY CHRISTMAS TREE x y\nYOU SET US UP 1\n");
    fx.src = source_add(&fx.c.sources, "many.arnoldc", src.data, src.len);
    fx.m = parse_module(&fx.c, fx.src);
    CHECK(ts, fx.c.diag.error_count == 5);
    CHECK(ts, diag_should_stop(&fx.c.diag));
    compiler_free(&fx.c);

    /* unlimited: every one is reported */
    fx_init(&fx);
    strbuf_init(&src, &fx.c.arena);
    strbuf_puts(&src, "IT'S SHOWTIME\n");
    for (i = 0; i < 50; i++) strbuf_puts(&src, "TALK TO THE HAND\nHEY CHRISTMAS TREE x y\nYOU SET US UP 1\n");
    strbuf_puts(&src, "YOU HAVE BEEN TERMINATED\n");
    fx.src = source_add(&fx.c.sources, "many.arnoldc", src.data, src.len);
    fx.m = parse_module(&fx.c, fx.src);
    CHECK(ts, fx.c.diag.error_count == 100);
    compiler_free(&fx.c);

    /* deeply nested blocks */
    fx_init(&fx);
    strbuf_init(&src, &fx.c.arena);
    strbuf_puts(&src, "IT'S SHOWTIME\n");
    for (i = 0; i < 500; i++) strbuf_puts(&src, "STICK AROUND x\nBECAUSE I'M GOING TO SAY PLEASE x\n");
    for (i = 0; i < 500; i++) strbuf_puts(&src, "BULLSHIT\nYOU HAVE NO RESPECT FOR LOGIC\nCHILL\n");
    strbuf_puts(&src, "YOU HAVE BEEN TERMINATED\n");
    fx.src = source_add(&fx.c.sources, "deep.arnoldc", src.data, src.len);
    fx.m = parse_module(&fx.c, fx.src);
    CHECK(ts, ndiags(&fx) == 0);
    compiler_free(&fx.c);
}

/* ---- C emission ----------------------------------------------------------------- */

static const char FAKE_RT[] =
    "#include <stdio.h>\n"
    "#include <stdlib.h>\n"
    "void ar_rt_init(int argc, char **argv) { (void)argc; (void)argv; }\n"
    "void ar_print_str(const char *p, size_t len) { fwrite(p, 1, len, stdout); }\n"
    "void ar_print_i64(int64_t v) { printf(\"%lld\", (long long)v); }\n"
    "void ar_print_u64(uint64_t v) { printf(\"%llu\", (unsigned long long)v); }\n"
    "void ar_print_newline(void) { putchar('\\n'); }\n"
    "int32_t ar_read_int(const char *file, int line) { (void)file; (void)line; return 0; }\n"
    "void ar_panic(int kind, const char *file, int line, const char *msg) {\n"
    "    fflush(stdout); fprintf(stderr, \"panic %d %s:%d %s\\n\", kind, file, line, msg ? msg : \"\"); exit(1);\n"
    "}\n";

typedef struct EmitEnv {
    char dir[256];
    const char *cc;
    bool have_cc;
} EmitEnv;

static bool write_file(const char *path, const char *data, size_t len) {
    FILE *f = fopen(path, "wb");
    bool ok;
    if (!f) return false;
    ok = fwrite(data, 1, len, f) == len;
    return fclose(f) == 0 && ok;
}

static char *read_file(Arena *a, const char *path, size_t *len_out) {
    FILE *f = fopen(path, "rb");
    StrBuf sb;
    char buf[4096];
    size_t n;
    if (!f) return NULL;
    strbuf_init(&sb, a);
    while ((n = fread(buf, 1, sizeof buf, f)) > 0) strbuf_append(&sb, buf, n);
    fclose(f);
    *len_out = sb.len;
    return (char *)strbuf_cstr(&sb);
}

static void emit_env_init(EmitEnv *env, Arena *a) {
    const char *tmp = getenv("TMPDIR");
    const char *api_path;
    const EmbeddedFile *api = embedded_find("runtime/arnold_rt_api.h");
    char cmd[1024];
    env->cc = getenv("CC");
    if (!env->cc || !*env->cc) env->cc = "cc";
    snprintf(env->dir, sizeof env->dir, "%s/test_parse.XXXXXX", tmp && *tmp ? tmp : "/tmp");
    env->have_cc = false;
    if (!mkdtemp(env->dir)) {
        env->dir[0] = '\0';
        return;
    }
    if (!api) return;
    api_path = arena_printf(a, "%s/arnold_rt_api.h", env->dir);
    if (!write_file(api_path, api->data, api->len)) return;
    {
        const char *rt = arena_printf(a, "%s/fake_rt.c", env->dir);
        char *src = arena_printf(a, "#include \"arnold_rt_api.h\"\n%s", FAKE_RT);
        if (!write_file(rt, src, strlen(src))) return;
    }
    snprintf(cmd, sizeof cmd, "%s -std=c11 -Wall -Wextra -Wpedantic -Werror -c -o '%s/fake_rt.o' '%s/fake_rt.c' 2>/dev/null",
             env->cc, env->dir, env->dir);
    env->have_cc = system(cmd) == 0;
}

static void emit_env_free(EmitEnv *env) {
    char cmd[512];
    if (!env->dir[0]) return;
    snprintf(cmd, sizeof cmd, "rm -rf '%s'", env->dir);
    if (system(cmd) != 0) fprintf(stderr, "warning: could not remove %s\n", env->dir);
}

/* Parse, lower, emit; compile the C strictly with the fake runtime; run it
 * and compare stdout. Returns the generated C (or NULL). */
static const char *emit_compile_run(TestState *ts, EmitEnv *env, const char *name, const char *src,
                                    const char *want_stdout) {
    Fixture fx;
    LProgram *p;
    StrBuf c_out;
    const char *ret = NULL;
    fx_parse(&fx, name, src, strlen(src));
    CHECK(ts, ndiags(&fx) == 0);
    p = lower_program(&fx.c, fx.m);
    CHECK(ts, ndiags(&fx) == 0);
    strbuf_init(&c_out, &fx.c.arena);
    CHECK(ts, emit_c_program(&fx.c, p, &c_out));
    CHECK(ts, ndiags(&fx) == 0);
    /* structural properties of the TU */
    CHECK(ts, strstr(c_out.data, "#include <stdio.h>") == NULL);
    CHECK(ts, strstr(c_out.data, "#define ARNOLD_RT_API_H") != NULL);
    CHECK(ts, strstr(c_out.data, "static AR_UNUSED void " MANGLE_MAIN_FUNC "(void)") != NULL);
    CHECK(ts, strstr(c_out.data, "int main(int argc, char **argv) {\n    ar_rt_init(argc, argv);\n") != NULL);
    if (env->have_cc) {
        char cmd[2048];
        const char *c_path = arena_printf(&fx.c.arena, "%s/%s.c", env->dir, name);
        const char *exe = arena_printf(&fx.c.arena, "%s/%s.exe", env->dir, name);
        const char *out_path = arena_printf(&fx.c.arena, "%s/%s.stdout", env->dir, name);
        int rc;
        CHECK(ts, write_file(c_path, c_out.data, c_out.len));
        snprintf(cmd, sizeof cmd,
                 "%s -std=c11 -Wall -Wextra -Wpedantic -Werror -o '%s' '%s' '%s/fake_rt.o'", env->cc, exe,
                 c_path, env->dir);
        rc = system(cmd);
        if (rc != 0) fprintf(stderr, "cc failed for %s (kept at %s)\n", name, c_path);
        CHECK(ts, rc == 0);
        if (rc == 0) {
            size_t len = 0;
            char *got;
            snprintf(cmd, sizeof cmd, "'%s' > '%s'", exe, out_path);
            CHECK(ts, system(cmd) == 0);
            got = read_file(&fx.c.arena, out_path, &len);
            CHECK(ts, got != NULL);
            if (got) {
                CHECK(ts, len == strlen(want_stdout));
                CHECK_STR(ts, got, want_stdout);
            }
        }
    }
    ret = strdup(c_out.data);
    compiler_free(&fx.c);
    return ret;
}

static void test_emit(TestState *ts) {
    EmitEnv env;
    Arena a;
    char *c_text;
    arena_init(&a, 0);
    emit_env_init(&env, &a);
    if (!env.have_cc) {
        fprintf(stderr, "test_parse: note: no working C compiler (or no embedded runtime header); "
                        "emitted C is checked structurally only\n");
        ts->skipped++;
    }

    c_text = (char *)emit_compile_run(ts, &env, "hello.arnoldc", HELLO, "hello world\n");
    if (c_text) {
        CHECK(ts, strstr(c_text, "#line 2 \"hello.arnoldc\"\n    ar_print_str(\"hello world\", 11);\n") != NULL);
        CHECK(ts, strstr(c_text, "#line 3 \"hello.arnoldc\"\n    return;\n") != NULL);
        CHECK(ts, strstr(c_text, "    " MANGLE_MAIN_FUNC "();\n    return 0;\n}\n") != NULL);
        free(c_text);
    }

    c_text = (char *)emit_compile_run(ts, &env, "ints.arnoldc",
                                      "IT'S SHOWTIME\nTALK TO THE HAND 0\nTALK TO THE HAND -111\n"
                                      "TALK TO THE HAND 2147483647\nTALK TO THE HAND -2147483648\n"
                                      "TALK TO THE HAND \"\"\nYOU HAVE BEEN TERMINATED\n",
                                      "0\n-111\n2147483647\n-2147483648\n\n");
    free(c_text);

    /* bytes that need escaping in C: trigraph-looking text, non-ASCII, '%' */
    c_text = (char *)emit_compile_run(ts, &env, "odd.arnoldc",
                                      "IT'S SHOWTIME\nTALK TO THE HAND \"?\?= ?\?/ 100% caf\xc3\xa9 */ \t'x'\"\n"
                                      "YOU HAVE BEEN TERMINATED\n",
                                      "?\?= ?\?/ 100% caf\xc3\xa9 */ \t'x'\n");
    free(c_text);

    /* an empty main */
    c_text = (char *)emit_compile_run(ts, &env, "empty_main.arnoldc", "IT'S SHOWTIME\nYOU HAVE BEEN TERMINATED\n", "");
    free(c_text);

    /* a string longer than C's 4095-byte literal limit (-Woverlength-strings) */
    {
        StrBuf src, want;
        int i;
        strbuf_init(&src, &a);
        strbuf_init(&want, &a);
        strbuf_puts(&src, "IT'S SHOWTIME\nTALK TO THE HAND \"");
        for (i = 0; i < 10000; i++) {
            strbuf_push(&src, (char)('a' + i % 26));
            strbuf_push(&want, (char)('a' + i % 26));
        }
        strbuf_puts(&src, "\"\nYOU HAVE BEEN TERMINATED\n");
        strbuf_push(&want, '\n');
        c_text = (char *)emit_compile_run(ts, &env, "long.arnoldc", strbuf_cstr(&src), strbuf_cstr(&want));
        free(c_text);
    }

    /* a program without IT'S SHOWTIME (built directly: the M0 parser always
     * reports something for such files) */
    {
        Fixture fx;
        AstModule *m;
        LProgram *p;
        StrBuf out;
        fx_init(&fx);
        fx.src = source_add(&fx.c.sources, "nomain.arnoldc", "", 0);
        m = ARENA_NEW(&fx.c.arena, AstModule);
        m->src = fx.src;
        p = lower_program(&fx.c, m);
        CHECK(ts, p->main == NULL && vec_len(p->funcs) == 0);
        strbuf_init(&out, &fx.c.arena);
        CHECK(ts, emit_c_program(&fx.c, p, &out));
        CHECK(ts, strstr(out.data, "int main(int argc, char **argv) {\n    ar_rt_init(argc, argv);\n    return 0;\n}\n") !=
                      NULL);
        CHECK(ts, strstr(out.data, MANGLE_MAIN_FUNC) == NULL);
        compiler_free(&fx.c);
    }

    /* emit_c_program_with_api pastes the given text verbatim */
    {
        Fixture fx;
        LProgram *p;
        StrBuf out;
        PARSE(&fx, HELLO);
        p = lower_program(&fx.c, fx.m);
        strbuf_init(&out, &fx.c.arena);
        CHECK(ts, emit_c_program_with_api(&fx.c, p, "/* API */", 9, &out));
        CHECK(ts, strstr(out.data, "/* API */\n") != NULL);
        compiler_free(&fx.c);
    }

    emit_env_free(&env);
    arena_free(&a);
}

/* Robustness of recovery on pathological inputs (review findings): deep
 * nesting is E0111 instead of a stack overflow, a long run of stray
 * closers stays linear (own_closer_follows is memoised; its answers must
 * be the same as without the memo), and an unterminated string that runs
 * to the end of the file is not also reported as an unclosed block. */
static char *repeat_lines(const char *head, const char *line, size_t n, const char *tail) {
    size_t hl = strlen(head), ll = strlen(line), tl = strlen(tail), i;
    char *buf = malloc(hl + ll * n + tl + 1), *w = buf;
    if (!buf) return NULL;
    memcpy(w, head, hl);
    w += hl;
    for (i = 0; i < n; i++) {
        memcpy(w, line, ll);
        w += ll;
    }
    memcpy(w, tail, tl);
    w += tl;
    *w = '\0';
    return buf;
}

static void test_robustness(TestState *ts) {
    Fixture fx;
    char *src;

    /* 100,000 nested STICK AROUND lines, closed: one E0111, no crash */
    {
        size_t n = 100000, i;
        size_t cap = 64 + n * (sizeof "STICK AROUND 1\n" + sizeof "CHILL\n");
        char *w;
        src = malloc(cap);
        CHECK(ts, src != NULL);
        if (src) {
            w = src;
            w += sprintf(w, "IT'S SHOWTIME\n");
            for (i = 0; i < n; i++) w += sprintf(w, "STICK AROUND 1\n");
            for (i = 0; i < n; i++) w += sprintf(w, "CHILL\n");
            sprintf(w, "TALK TO THE HAND 1\nYOU HAVE BEEN TERMINATED\n");
            PARSE_STD(&fx, src, STD_T2);
            expect_one_diag(ts, &fx, DIAG_E0111, 1002, 1);
            /* the statement after the skipped block is still parsed */
            CHECK(ts, vec_len(fx.m->decls) == 1);
            compiler_free(&fx.c);
            free(src);
        }
    }

    /* ... unclosed, and as nested ifs: E0111 once, never a crash */
    src = repeat_lines("IT'S SHOWTIME\n", "STICK AROUND 1\n", 100000, "YOU HAVE BEEN TERMINATED\n");
    CHECK(ts, src != NULL);
    if (src) {
        PARSE_STD(&fx, src, STD_T2);
        CHECK(ts, count_code(&fx, DIAG_E0111) == 1);
        CHECK(ts, nerrors(&fx) >= 1);
        compiler_free(&fx.c);
        free(src);
    }
    src = repeat_lines("IT'S SHOWTIME\n", "BECAUSE I'M GOING TO SAY PLEASE 1\n", 50000, "YOU HAVE BEEN TERMINATED\n");
    CHECK(ts, src != NULL);
    if (src) {
        PARSE_STD(&fx, src, STD_T2);
        CHECK(ts, count_code(&fx, DIAG_E0111) == 1);
        compiler_free(&fx.c);
        free(src);
    }

    /* exactly at the limit (1000 nested blocks in main) is fine */
    {
        size_t i;
        char *w;
        src = malloc(64 + 999 * (sizeof "STICK AROUND 1\n" + sizeof "CHILL\n"));
        CHECK(ts, src != NULL);
        if (src) {
            w = src;
            w += sprintf(w, "IT'S SHOWTIME\n");
            for (i = 0; i < 1000; i++) w += sprintf(w, "STICK AROUND 1\n");
            for (i = 0; i < 1000; i++) w += sprintf(w, "CHILL\n");
            sprintf(w, "YOU HAVE BEEN TERMINATED\n");
            PARSE_STD(&fx, src, STD_T2);
            CHECK(ts, ndiags(&fx) == 0);
            compiler_free(&fx.c);
            free(src);
        }
    }

    /* 20,000 stray CHILL lines in an if whose own closer follows: every one
     * is E0104 and skipped (the memoised scan keeps answering "the own
     * closer follows"), the if then closes normally: no E0103 */
    src = repeat_lines("IT'S SHOWTIME\nBECAUSE I'M GOING TO SAY PLEASE 1\n", "CHILL\n", 20000,
                       "YOU HAVE NO RESPECT FOR LOGIC\nTALK TO THE HAND 1\nYOU HAVE BEEN TERMINATED\n");
    CHECK(ts, src != NULL);
    if (src) {
        PARSE_STD(&fx, src, STD_T2);
        CHECK(ts, count_code(&fx, DIAG_E0104) == 20000 && ndiags(&fx) == 20000);
        CHECK(ts, vec_len(fx.m->decls) == 1 && vec_len(fx.m->decls[0]->func.body.stmts) == 2);
        compiler_free(&fx.c);
        free(src);
    }
    /* ... and when it does not follow: the first stray closes the if, the
     * rest are strays of main whose own closer follows */
    src = repeat_lines("IT'S SHOWTIME\nBECAUSE I'M GOING TO SAY PLEASE 1\n", "CHILL\n", 20000,
                       "YOU HAVE BEEN TERMINATED\n");
    CHECK(ts, src != NULL);
    if (src) {
        PARSE_STD(&fx, src, STD_T2);
        CHECK(ts, count_code(&fx, DIAG_E0104) == 20000 && ndiags(&fx) == 20000);
        CHECK(ts, vec_len(fx.m->decls) == 1 && vec_len(fx.m->decls[0]->func.body.stmts) == 1);
        compiler_free(&fx.c);
        free(src);
    }

    /* an unterminated string swallows the rest of the file: E0007 only */
    PARSE(&fx, "IT'S SHOWTIME\nTALK TO THE HAND \"abc\nTALK TO THE HAND 1\nYOU HAVE BEEN TERMINATED\n");
    expect_one_diag(ts, &fx, DIAG_E0007, 2, 18);
    compiler_free(&fx.c);
    PARSE(&fx, "IT'S SHOWTIME\nSTICK AROUND 1\nTALK TO THE HAND \"abc\\\nCHILL\nYOU HAVE BEEN TERMINATED\n");
    {
        static const WantDiag want[] = {{DIAG_E0010, 3, 22}, {DIAG_E0007, 3, 18}};
        expect_diags(ts, &fx, want, 2, "string to EOF");
    }
    compiler_free(&fx.c);
    /* ... but an error token at the very end that swallowed no line break
     * does not hide the unclosed blocks */
    PARSE(&fx, "IT'S SHOWTIME\nTALK TO THE HAND \"abc");
    {
        static const WantDiag want[] = {{DIAG_E0007, 2, 18}, {DIAG_E0103, 1, 1}};
        expect_diags(ts, &fx, want, 2, "string to EOF on its own line");
    }
    compiler_free(&fx.c);
    /* ... and a block really left open before a terminated string is not
     * affected */
    PARSE(&fx, "IT'S SHOWTIME\nSTICK AROUND 1\nTALK TO THE HAND \"abc\"\n");
    {
        static const WantDiag want[] = {{DIAG_E0103, 2, 1}, {DIAG_E0103, 1, 1}};
        expect_diags(ts, &fx, want, 2, "unclosed before a terminated string");
    }
    compiler_free(&fx.c);

    /* misspelt one-word closers: E0110 with a fix-it, and they still act
     * as CHILL / BULLSHIT (no E0101, no E0103 cascade) */
    PARSE(&fx, "IT'S SHOWTIME\nSTICK AROUND 1\nTALK TO THE HAND 1\nCHIL\n"
               "BECAUSE I'M GOING TO SAY PLEASE 1\nTALK TO THE HAND 1\nBULLSHT\nTALK TO THE HAND 2\n"
               "YOU HAVE NO RESPECT FOR LOGIC\nYOU HAVE BEEN TERMINATED\n");
    {
        static const WantDiag want[] = {{DIAG_E0110, 4, 1}, {DIAG_E0110, 7, 1}};
        expect_diags(ts, &fx, want, 2, "closer typos");
        if (ndiags(&fx) == 2) {
            CHECK(ts, vec_len(fx.c.diag.diags[0]->fixits) == 1 &&
                          strcmp(fx.c.diag.diags[0]->fixits[0].replacement, "CHILL") == 0);
            CHECK(ts, vec_len(fx.c.diag.diags[1]->fixits) == 1 &&
                          strcmp(fx.c.diag.diags[1]->fixits[0].replacement, "BULLSHIT") == 0);
        }
        CHECK(ts, vec_len(fx.m->decls[0]->func.body.stmts) == 2);
        if (vec_len(fx.m->decls[0]->func.body.stmts) == 2) {
            const Stmt *iff = fx.m->decls[0]->func.body.stmts[1];
            CHECK(ts, iff->kind == STMT_IF && iff->if_.has_else);
        }
    }
    compiler_free(&fx.c);
    /* a name close to CHILL where no loop is open stays E0101; CHILL as a
     * variable is unaffected */
    PARSE(&fx, "IT'S SHOWTIME\nCHIL\nYOU HAVE BEEN TERMINATED\n");
    expect_one_diag(ts, &fx, DIAG_E0101, 2, 1);
    compiler_free(&fx.c);
}

int main(void) {
    TestState ts = {0, 0, 0};
    test_hello(&ts);
    test_variants(&ts);
    test_integers(&ts);
    test_empty_main(&ts);
    test_ast_goldens(&ts);
    test_layout(&ts);
    test_resplit(&ts);
    test_unsupported(&ts);
    test_unclosed_main(&ts);
    test_mismatched_closer(&ts);
    test_syntax_errors(&ts);
    test_recovery(&ts);
    test_suggestions(&ts);
    test_legacy_corpus(&ts);
    test_two_mains(&ts);
    test_error_limit(&ts);
    test_emit(&ts);
    test_robustness(&ts);
    printf("test_parse: %d checks, %d failures%s\n", ts.checks, ts.failures,
           ts.skipped ? " (C compilation skipped)" : "");
    return ts.failures ? 1 : 0;
}
