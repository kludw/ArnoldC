/* test_parse.c - unit tests for the M0 parser (src/front/parse.c), the AST
 * and LIR dumps, lowering and C emission.
 *
 *   - hello world and integer prints parse to the expected AST / LIR dumps
 *     (also with CRLF, a BOM, blank lines and no final newline);
 *   - every unsupported legacy construct gives exactly one E0199 at its
 *     phrase (line:col checked) and parsing recovers to what follows;
 *   - block-stack errors: unclosed IT'S SHOWTIME (E0103 naming the opener),
 *     mismatched closer (E0104), plus E0101/E0102/E0105/E0106/E0108/E0008
 *     and E0204 (second main, from lowering);
 *   - --emit=c output compiles with `cc -std=c11 -Wall -Wextra -Wpedantic
 *     -Werror` together with a tiny fake runtime, and the program prints the
 *     expected text (skipped with a message if no cc is available).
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

#include "compiler.h"
#include "diag/diag.h"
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

/* ---- unsupported constructs: one E0199 each, with recovery -------------------- */

typedef struct UnsupportedCase {
    const char *src;
    unsigned line, col; /* expected E0199 position */
    size_t nprints;     /* TALK TO THE HAND statements that must still be parsed */
} UnsupportedCase;

static void test_unsupported(TestState *ts) {
    static const UnsupportedCase cases[] = {
        /* variable declaration (two lines) */
        {"IT'S SHOWTIME\nHEY CHRISTMAS TREE x\nYOU SET US UP 5\nTALK TO THE HAND \"a\"\nYOU HAVE BEEN TERMINATED\n",
         2, 1, 1},
        /* assignment chain */
        {"IT'S SHOWTIME\nGET TO THE CHOPPER x\nHERE IS MY INVITATION 1\nGET UP 2\nYOU'RE FIRED 3\n"
         "ENOUGH TALK\nTALK TO THE HAND \"a\"\nYOU HAVE BEEN TERMINATED\n",
         2, 1, 1},
        /* if/else with a nested while, indented */
        {"IT'S SHOWTIME\n  BECAUSE I'M GOING TO SAY PLEASE @NO PROBLEMO\n    STICK AROUND x\n"
         "      TALK TO THE HAND \"in\"\n    CHILL\n  BULLSHIT\n    TALK TO THE HAND \"else\"\n"
         "  YOU HAVE NO RESPECT FOR LOGIC\n  TALK TO THE HAND \"after\"\nYOU HAVE BEEN TERMINATED\n",
         2, 3, 1},
        /* while */
        {"IT'S SHOWTIME\nSTICK AROUND x\nTALK TO THE HAND \"in\"\nCHILL\nTALK TO THE HAND \"a\"\n"
         "YOU HAVE BEEN TERMINATED\n",
         2, 1, 1},
        /* method call with result and read-int */
        {"IT'S SHOWTIME\nGET YOUR ASS TO MARS r\nDO IT NOW\n"
         "I WANT TO ASK YOU A BUNCH OF QUESTIONS AND I WANT TO HAVE THEM ANSWERED IMMEDIATELY\n"
         "TALK TO THE HAND \"a\"\nYOU HAVE BEEN TERMINATED\n",
         2, 1, 1},
        /* plain method call */
        {"IT'S SHOWTIME\nDO IT NOW f 1 2\nTALK TO THE HAND \"a\"\nYOU HAVE BEEN TERMINATED\n", 2, 1, 1},
        /* return */
        {"IT'S SHOWTIME\nTALK TO THE HAND \"a\"\nI'LL BE BACK\nYOU HAVE BEEN TERMINATED\n", 3, 1, 1},
        /* method before main (whole method skipped) */
        {"LISTEN TO ME VERY CAREFULLY f\nI NEED YOUR CLOTHES YOUR BOOTS AND YOUR MOTORCYCLE a\n"
         "GIVE THESE PEOPLE AIR\nBECAUSE I'M GOING TO SAY PLEASE a\nI'LL BE BACK 1\n"
         "YOU HAVE NO RESPECT FOR LOGIC\nTALK TO THE HAND \"x\"\nHASTA LA VISTA, BABY\n\n"
         "IT'S SHOWTIME\nTALK TO THE HAND \"a\"\nYOU HAVE BEEN TERMINATED\n",
         1, 1, 1},
        /* method after main */
        {"IT'S SHOWTIME\nTALK TO THE HAND \"a\"\nYOU HAVE BEEN TERMINATED\n"
         "LISTEN TO ME VERY CAREFULLY f\nHASTA LA VISTA, BABY\n",
         4, 1, 1},
        /* printing a variable / a soft keyword used as a variable / a boolean */
        {"IT'S SHOWTIME\nTALK TO THE HAND x\nTALK TO THE HAND \"a\"\nYOU HAVE BEEN TERMINATED\n", 2, 18, 1},
        {"IT'S SHOWTIME\nTALK TO THE HAND BULLSHIT\nTALK TO THE HAND \"a\"\nYOU HAVE BEEN TERMINATED\n", 2, 18, 1},
        {"IT'S SHOWTIME\nTALK TO THE HAND @I LIED\nTALK TO THE HAND \"a\"\nYOU HAVE BEEN TERMINATED\n", 2, 18, 1},
        /* expressions and multiple arguments in a print */
        {"IT'S SHOWTIME\nTALK TO THE HAND 1 GET UP 2\nTALK TO THE HAND \"a\"\nYOU HAVE BEEN TERMINATED\n", 2, 20, 1},
        {"IT'S SHOWTIME\nTALK TO THE HAND 1, 2\nTALK TO THE HAND \"a\"\nYOU HAVE BEEN TERMINATED\n", 2, 19, 1},
        {"IT'S SHOWTIME\nTALK TO THE HAND - 1\nTALK TO THE HAND \"a\"\nYOU HAVE BEEN TERMINATED\n", 2, 18, 1},
        /* char literal (M2) and adjacent-literal concatenation: E0199, not E0006/E0102 */
        {"IT'S SHOWTIME\nTALK TO THE HAND 'A'\nTALK TO THE HAND \"a\"\nYOU HAVE BEEN TERMINATED\n", 2, 18, 1},
        {"IT'S SHOWTIME\nTALK TO THE HAND \"x\" \"y\"\nTALK TO THE HAND \"a\"\nYOU HAVE BEEN TERMINATED\n", 2, 22, 1},
        /* an unclosed `(` does not swallow the following lines (no bogus E0103) */
        {"IT'S SHOWTIME\nTALK TO THE HAND (\nTALK TO THE HAND \"a\"\nYOU HAVE BEEN TERMINATED\n", 2, 18, 1},
        /* the 2.0 panic statement */
        {"IT'S SHOWTIME\nWHAT THE FUCK DID I DO WRONG \"x\"\nTALK TO THE HAND \"a\"\nYOU HAVE BEEN TERMINATED\n",
         2, 1, 1},
    };
    size_t i;
    for (i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        Fixture fx;
        size_t nmain = 0, nprint = 0, k;
        fx_parse(&fx, "hello.arnoldc", cases[i].src, strlen(cases[i].src));
        if (!(ndiags(&fx) == 1 && diag_is(&fx, 0, DIAG_E0199, cases[i].line, cases[i].col)))
            fprintf(stderr, "unsupported case %zu:\n%s\n", i, cases[i].src);
        expect_one_diag(ts, &fx, DIAG_E0199, cases[i].line, cases[i].col);
        for (k = 0; k < vec_len(fx.m->decls); k++) {
            const FuncDecl *f = &fx.m->decls[k]->func;
            size_t j;
            if (fx.m->decls[k]->kind == DECL_MAIN) nmain++;
            for (j = 0; j < vec_len(f->body.stmts); j++)
                if (f->body.stmts[j]->kind == STMT_PRINT) nprint++;
        }
        CHECK(ts, nmain == 1);
        if (nprint != cases[i].nprints) fprintf(stderr, "case %zu: %zu prints\n", i, nprint);
        CHECK(ts, nprint == cases[i].nprints);
        compiler_free(&fx.c);
    }
}

/* ---- block-stack and syntax errors ------------------------------------------- */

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
    compiler_free(&fx.c);

    /* closed by the start of a method instead */
    PARSE(&fx, "IT'S SHOWTIME\nTALK TO THE HAND \"a\"\nLISTEN TO ME VERY CAREFULLY f\nHASTA LA VISTA, BABY\n");
    CHECK(ts, ndiags(&fx) == 2 && diag_is(&fx, 0, DIAG_E0103, 1, 1) && diag_is(&fx, 1, DIAG_E0199, 3, 1));
    if (ndiags(&fx) >= 1)
        CHECK(ts, strstr(fx.c.diag.diags[0]->msg, "before `LISTEN TO ME VERY CAREFULLY` at 3:1") != NULL);
    compiler_free(&fx.c);

    /* an unsupported block that is never closed */
    PARSE(&fx, "IT'S SHOWTIME\nSTICK AROUND x\nTALK TO THE HAND \"a\"\nYOU HAVE BEEN TERMINATED\n");
    CHECK(ts, ndiags(&fx) == 2 && diag_is(&fx, 0, DIAG_E0199, 2, 1) && diag_is(&fx, 1, DIAG_E0103, 2, 1));
    if (ndiags(&fx) == 2) CHECK(ts, strstr(fx.c.diag.diags[1]->msg, "expected `CHILL`") != NULL);
    CHECK(ts, vec_len(fx.m->decls) == 1 && !span_is_none(fx.m->decls[0]->func.close_span));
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
}

static void test_syntax_errors(TestState *ts) {
    Fixture fx;

    PARSE(&fx, "");
    expect_one_diag(ts, &fx, DIAG_E0108, 1, 1);
    compiler_free(&fx.c);

    PARSE(&fx, "\n\n   \n");
    CHECK(ts, ndiags(&fx) == 1 && fx.c.diag.diags[0]->code == DIAG_E0108);
    compiler_free(&fx.c);

    PARSE(&fx, "TALK TO THE HAND \"a\"\nIT'S SHOWTIME\nYOU HAVE BEEN TERMINATED\n");
    expect_one_diag(ts, &fx, DIAG_E0105, 1, 1);
    compiler_free(&fx.c);

    /* (two adjacent string literals are E0199 instead: test_unsupported) */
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

    /* the legacy `RIGHT? WRONG! VAR` case: no cascade from the chain lines */
    PARSE(&fx, "IT'S SHOWTIME\nGET TO THE CHOPPER VAR\n@I LIED\n@I LIED\nCONSIDER THAT A DIVORCE\n"
               "@NO PROBLEMO\nENOUGH TALK\nTALK TO THE HAND 1\nYOU HAVE BEEN TERMINATED\n");
    expect_one_diag(ts, &fx, DIAG_E0199, 2, 1);
    compiler_free(&fx.c);

    /* a chain missing ENOUGH TALK stops at the next statement */
    PARSE(&fx, "IT'S SHOWTIME\nGET TO THE CHOPPER VAR\nHERE IS MY INVITATION 1\nTALK TO THE HAND 1\n"
               "YOU HAVE BEEN TERMINATED\n");
    expect_one_diag(ts, &fx, DIAG_E0199, 2, 1);
    CHECK(ts, vec_len(fx.m->decls) == 1 && vec_len(fx.m->decls[0]->func.body.stmts) == 2);
    compiler_free(&fx.c);

    PARSE(&fx, "hello\n");
    expect_one_diag(ts, &fx, DIAG_E0101, 1, 1);
    compiler_free(&fx.c);

    PARSE(&fx, "IT'S SHOWTIME\nTALK TO THE HAND 2147483648\nTALK TO THE HAND -2147483649\nYOU HAVE BEEN TERMINATED\n");
    CHECK(ts, ndiags(&fx) == 2 && diag_is(&fx, 0, DIAG_E0008, 2, 18) && diag_is(&fx, 1, DIAG_E0008, 3, 18));
    compiler_free(&fx.c);
}

static void test_two_mains(TestState *ts) {
    Fixture fx;
    LProgram *p;
    PARSE(&fx, "IT'S SHOWTIME\nYOU HAVE BEEN TERMINATED\n\nIT'S SHOWTIME\nYOU HAVE BEEN TERMINATED\n");
    CHECK(ts, ndiags(&fx) == 0 && vec_len(fx.m->decls) == 2);
    p = lower_program(&fx.c, fx.m);
    expect_one_diag(ts, &fx, DIAG_E0204, 4, 1);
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
    for (i = 0; i < 50; i++) strbuf_puts(&src, "HEY CHRISTMAS TREE x\nYOU SET US UP 1\n");
    fx.src = source_add(&fx.c.sources, "many.arnoldc", src.data, src.len);
    fx.m = parse_module(&fx.c, fx.src);
    CHECK(ts, fx.c.diag.error_count == 5);
    CHECK(ts, diag_should_stop(&fx.c.diag));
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

int main(void) {
    TestState ts = {0, 0, 0};
    test_hello(&ts);
    test_variants(&ts);
    test_integers(&ts);
    test_empty_main(&ts);
    test_unsupported(&ts);
    test_unclosed_main(&ts);
    test_mismatched_closer(&ts);
    test_syntax_errors(&ts);
    test_two_mains(&ts);
    test_error_limit(&ts);
    test_emit(&ts);
    printf("test_parse: %d checks, %d failures%s\n", ts.checks, ts.failures,
           ts.skipped ? " (C compilation skipped)" : "");
    return ts.failures ? 1 : 0;
}
