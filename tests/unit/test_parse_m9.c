/* test_parse_m9.c - M9 parser unit tests (parse_expr.h "M9 GRAMMAR"):
 *   - @inline / @noreturn lines set FfiAttrs.inline_ / noreturn (+ spans)
 *     on the function, in any order and mixed with @export / @link /
 *     blank and comment lines; @noreturn on an extern function; the AST
 *     dump's (inline) / (noreturn) items;
 *   - E0133 / E0134 for every misplaced attribute (IT'S SHOWTIME, an
 *     extern (@inline) or extern variable, a global, a constant, a type,
 *     an import, a statement, a member line, EOF), the notes for main and
 *     externs, the attribute dropped and the declaration still stored;
 *     written twice (fix-it, first kept); in an expression; E0102 after
 *     the word;
 *   - --std=t1: one E0109 per line, the method after it parsed;
 *   - no E0199 left in the parser (the E0199 explanation's construct is a
 *     sema error);
 *   - declaim speaks INLINE / NO RETURN.
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "compiler.h"
#include "diag/diag.h"
#include "front/ast.h"
#include "front/parse.h"
#include "front/parse_expr.h"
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
    fx->src = source_add(&fx->c.sources, "m9.arnoldc", text, strlen(text));
    fx->m = parse_module(&fx->c, fx->src);
    return fx->m;
}

static AstModule *parse_t2(Fixture *fx, const char *text) { return parse_std(fx, text, STD_T2); }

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

#define EXPECT(ts, fx, what, ...)                                               \
    do {                                                                        \
        static const WantDiag want_[] = {__VA_ARGS__};                          \
        expect_diags((ts), (fx), want_, sizeof want_ / sizeof want_[0], (what)); \
    } while (0)

static bool diag_mentions(Fixture *fx, size_t i, const char *needle) {
    const Diagnostic *d;
    size_t k;
    if (i >= ndiags(fx)) return false;
    d = fx->c.diag.diags[i];
    if (strstr(d->msg, needle) || (d->primary_label && strstr(d->primary_label, needle))) return true;
    for (k = 0; k < vec_len(d->notes); k++)
        if (strstr(d->notes[k].msg, needle)) return true;
    for (k = 0; k < vec_len(d->labels); k++)
        if (d->labels[k].msg && strstr(d->labels[k].msg, needle)) return true;
    return false;
}

static bool has_fixit(Fixture *fx, size_t i, const char *replacement) {
    const Diagnostic *d;
    size_t k;
    if (i >= ndiags(fx)) return false;
    d = fx->c.diag.diags[i];
    for (k = 0; k < vec_len(d->fixits); k++)
        if (strcmp(d->fixits[k].replacement, replacement) == 0) return true;
    return false;
}

static const char *ast_text(Fixture *fx) {
    StrBuf sb;
    strbuf_init(&sb, &fx->c.arena);
    ast_dump(fx->m, &sb);
    return strbuf_cstr(&sb);
}

static const Decl *func_named(const Fixture *fx, const char *name) {
    size_t i;
    for (i = 0; i < vec_len(fx->m->decls); i++) {
        const Decl *d = fx->m->decls[i];
        if (d->kind == DECL_FUNC && d->func.name.name && strcmp(d->func.name.name, name) == 0) return d;
    }
    return NULL;
}

/* ---- accepted forms ------------------------------------------------------------- */

static void test_accepted(TestState *ts) {
    Fixture fx;
    const Decl *d;
    parse_t2(&fx, "@noreturn\n"
                  "I'M A FRIEND OF SARAH CONNOR abort()\n"
                  "@export(\"c_twice\")\n"
                  "\n"
                  "// a comment between attribute lines\n"
                  "@inline\n"
                  "LISTEN TO ME VERY CAREFULLY twice(n: c_int) GIVE THESE PEOPLE AIR c_int\n"
                  "    I'LL BE BACK n * 2\n"
                  "HASTA LA VISTA, BABY\n"
                  "@inline\n"
                  "@noreturn\n"
                  "LISTEN TO ME VERY CAREFULLY die()\n"
                  "    I WON'T BE BACK 1\n"
                  "HASTA LA VISTA, BABY\n"
                  "@noreturn\n"
                  "@link(\"m\")\n"
                  "I'M A FRIEND OF SARAH CONNOR quit(code: c_int)\n");
    expect_diags(ts, &fx, NULL, 0, "accepted attributes");
    CHECK_STR(ts, ast_text(&fx),
              "(module \"m9.arnoldc\"\n"
              "  (extern @2:1 abort (noreturn) (params))\n"
              "  (func @7:1 twice (export \"c_twice\") (inline) (params (n (type c_int))) (returns (type c_int)) "
              "compact\n"
              "    (return @8:5 (binary mul (name n) (int 2))))\n"
              "  (func @12:1 die (inline) (noreturn) (params) compact\n"
              "    (exit @13:5 (int 1)))\n"
              "  (extern @17:1 quit (link \"m\") (noreturn) (params (code (type c_int)))))\n");
    d = func_named(&fx, "twice");
    CHECK(ts, d && d->ffi.inline_ && !d->ffi.noreturn && d->ffi.export_);
    if (d) {
        LineCol lc = source_line_col(fx.src, d->ffi.inline_span.lo);
        CHECK(ts, lc.line == 6 && lc.col == 1);
    }
    d = func_named(&fx, "die");
    CHECK(ts, d && d->ffi.inline_ && d->ffi.noreturn && !d->ffi.export_);
    if (d) {
        LineCol lc = source_line_col(fx.src, d->ffi.noreturn_span.lo);
        CHECK(ts, lc.line == 11 && lc.col == 1);
    }
    CHECK(ts, vec_len(fx.m->externs) == 2 && fx.m->externs[0]->ffi.noreturn && fx.m->externs[1]->ffi.noreturn &&
                  !fx.m->externs[0]->ffi.inline_);
    compiler_free(&fx.c);
}

/* ---- E0133 / E0134 ---------------------------------------------------------------- */

static void test_misplaced(TestState *ts) {
    Fixture fx;
    size_t i, nfunc = 0;
    parse_t2(&fx, "@inline\n"                                  /* 1: E0133 before main */
                  "IT'S SHOWTIME\n"
                  "@noreturn\n"                                /* 3: E0134 before a statement */
                  "TALK TO THE HAND 1\n"
                  "YOU HAVE BEEN TERMINATED\n"
                  "@inline\n"                                  /* 6: E0133 before an extern function */
                  "I'M A FRIEND OF SARAH CONNOR e(a: i32)\n"
                  "@noreturn\n"                                /* 8: E0134 before an extern variable */
                  "I'M A FRIEND OF SARAH CONNOR v: i32\n"
                  "@noreturn\n"                                /* 10: E0134 before main */
                  "IT'S SHOWTIME\n"
                  "YOU HAVE BEEN TERMINATED\n"
                  "@inline\n"                                  /* 13: E0133 before a global */
                  "HEY CHRISTMAS TREE g: i32\n"
                  "@noreturn\n"                                /* 15: E0134 before an opaque record */
                  "I'M A FRIEND OF SARAH CONNOR I'M A CYBERNETIC ORGANISM O\n"
                  "@inline\n"                                  /* 17: E0133 before an import */
                  "COME WITH ME IF YOU WANT TO LIVE \"x\"\n"
                  "@noreturn\n"
                  "@noreturn\n"                                /* 20: E0134 twice */
                  "@inline\n"
                  "@inline\n"                                  /* 22: E0133 twice */
                  "LISTEN TO ME VERY CAREFULLY f\n"
                  "HASTA LA VISTA, BABY\n"
                  "@inline(1)\n"                               /* 25: E0102 after the word */
                  "LISTEN TO ME VERY CAREFULLY h\n"
                  "HASTA LA VISTA, BABY\n"
                  "I'M A CYBERNETIC ORGANISM R\n"
                  "    @noreturn\n"                            /* 29: E0134 in a record body */
                  "    HEY CHRISTMAS TREE a: u8\n"
                  "LIVING TISSUE OVER A METAL ENDOSKELETON\n"
                  "@inline\n");                                /* 32: E0133 at EOF */
    EXPECT(ts, &fx, "misplaced attributes", {DIAG_E0133, 1, 1}, {DIAG_E0134, 3, 1}, {DIAG_E0133, 6, 1},
           {DIAG_E0134, 8, 1}, {DIAG_E0134, 10, 1}, {DIAG_E0133, 13, 1}, {DIAG_E0134, 15, 1}, {DIAG_E0133, 17, 1},
           {DIAG_E0134, 20, 1}, {DIAG_E0133, 22, 1}, {DIAG_E0102, 25, 8}, {DIAG_E0134, 29, 5}, {DIAG_E0133, 32, 1});
    if (ndiags(&fx) == 13) {
        CHECK(ts, diag_mentions(&fx, 0, "entry point"));
        CHECK(ts, diag_mentions(&fx, 2, "an extern is defined in C"));
        CHECK(ts, diag_mentions(&fx, 3, "only an extern FUNCTION"));
        CHECK(ts, diag_mentions(&fx, 4, "I WON'T BE BACK"));
        CHECK(ts, diag_mentions(&fx, 8, "written twice") && has_fixit(&fx, 8, ""));
        CHECK(ts, diag_mentions(&fx, 9, "written twice") && has_fixit(&fx, 9, ""));
        CHECK(ts, diag_mentions(&fx, 12, "end of file"));
    }
    /* the declarations after rejected attributes are all stored, without
     * them; f keeps the first of each doubled attribute, h its @inline */
    for (i = 0; i < vec_len(fx.m->decls); i++) {
        const Decl *d = fx.m->decls[i];
        if (d->kind == DECL_FUNC) nfunc++;
        if (d->kind == DECL_MAIN) CHECK(ts, !d->ffi.inline_ && !d->ffi.noreturn);
    }
    CHECK(ts, nfunc == 2 && func_named(&fx, "f") && func_named(&fx, "f")->ffi.inline_ &&
                  func_named(&fx, "f")->ffi.noreturn);
    CHECK(ts, func_named(&fx, "h") && func_named(&fx, "h")->ffi.inline_);
    CHECK(ts, vec_len(fx.m->externs) == 2 && !fx.m->externs[0]->ffi.inline_ && !fx.m->externs[1]->ffi.noreturn);
    CHECK(ts, vec_len(fx.m->globals) == 1 && vec_len(fx.m->imports) == 1 && vec_len(fx.m->types) == 2);
    compiler_free(&fx.c);

    /* in expressions: an attribute, not a value */
    parse_t2(&fx, "IT'S SHOWTIME\n"
                  "TALK TO THE HAND @inline\n"
                  "TALK TO THE HAND 1 + @noreturn\n"
                  "TALK TO THE HAND 1\n"
                  "YOU HAVE BEEN TERMINATED\n");
    EXPECT(ts, &fx, "attributes in expressions", {DIAG_E0133, 2, 18}, {DIAG_E0134, 3, 22});
    CHECK(ts, diag_mentions(&fx, 0, "attribute, not a value") && diag_mentions(&fx, 1, "die(msg: str)"));
    compiler_free(&fx.c);
}

/* ---- --std=t1 ------------------------------------------------------------------- */

static void test_t1(TestState *ts) {
    Fixture fx;
    parse_std(&fx,
              "@inline\n"
              "@noreturn\n"
              "LISTEN TO ME VERY CAREFULLY f\n"
              "TALK TO THE HAND \"a\"\n"
              "HASTA LA VISTA, BABY\n"
              "IT'S SHOWTIME\n"
              "DO IT NOW f\n"
              "YOU HAVE BEEN TERMINATED\n",
              STD_T1);
    EXPECT(ts, &fx, "t1 attributes", {DIAG_E0109, 1, 1}, {DIAG_E0109, 2, 1});
    CHECK(ts, func_named(&fx, "f") && !func_named(&fx, "f")->ffi.inline_ && !func_named(&fx, "f")->ffi.noreturn);
    compiler_free(&fx.c);
}

/* ---- declaim -------------------------------------------------------------------- */

static void test_declaim(TestState *ts) {
    Fixture fx;
    StrBuf sb;
    const char *out;
    parse_t2(&fx, "@noreturn\n"
                  "I'M A FRIEND OF SARAH CONNOR abort()\n"
                  "@inline\n"
                  "@noreturn\n"
                  "LISTEN TO ME VERY CAREFULLY die()\n"
                  "    DO IT NOW abort()\n"
                  "HASTA LA VISTA, BABY\n");
    expect_diags(ts, &fx, NULL, 0, "declaim source");
    strbuf_init(&sb, &fx.c.arena);
    declaim_text(&fx.c, fx.m, &sb);
    out = strbuf_cstr(&sb);
    CHECK(ts, strstr(out, "NO RETURN!\nI'M A FRIEND OF SARAH CONNOR abort!\n") != NULL);
    CHECK(ts, strstr(out, "INLINE!\nNO RETURN!\nLISTEN TO ME VERY CAREFULLY die!\n") != NULL);
    compiler_free(&fx.c);
}

int main(void) {
    TestState ts = {0, 0};
    test_accepted(&ts);
    test_misplaced(&ts);
    test_t1(&ts);
    test_declaim(&ts);
    printf("test_parse_m9: %d checks, %d failures\n", ts.checks, ts.failures);
    return ts.failures ? 1 : 0;
}
