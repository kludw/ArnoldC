/* test_parse_m7.c - unit tests for the M7 parser ("STANDARD ISSUE": defer,
 * assertions, panics, statics, for-in, goto; grammar in
 * src/front/parse_expr.h "M7 GRAMMAR" and "M7 PARSER NOTES", AST shapes in
 * src/front/ast.h "M7 shapes", parse.c).
 *
 *   - the defer statement: every deferrable statement kind (dump, spans:
 *     the defer is the whole line, its body starts at its own phrase),
 *     exit-time arguments are just the parsed statement; E0510 for every
 *     statement that cannot be deferred, with the block of a deferred block
 *     opener consumed (one error), a nested defer phrase and a label
 *     rejected without recursion (10^5 phrases on one line); E0131 for
 *     nothing after the phrase (the note when the next line is a statement,
 *     a `SHUT UP` comment counts as nothing); a phrase typo in the deferred
 *     statement (E0110, then deferred); a syntax error inside it (only that
 *     error); E0105 / E0626 outside a function;
 *   - TRUST ME in a body (STMT_ASSERT) and at the top level
 *     (DECL_STATIC_ASSERT in AstModule.static_asserts, Decl.module, inside a
 *     compile-time if arm), AssertInfo.cond_text normalisation (blanks,
 *     line breaks and `//` comments become one space, literals verbatim),
 *     the spans, E0112 / E0102, a broken top-level one dropped;
 *   - the panic statement with and without a message, a comment after it,
 *     E0102;
 *   - STAY HERE statics: both declaration forms (the two-line initialiser
 *     is no 1.x slot), @align before them, is_static / static_span; E0132
 *     (before IT CAN'T BE BARGAINED WITH: the constant still parsed; before anything
 *     else; at the end of the line), E0515 at the top level and in a
 *     compile-time if (the global still parsed), a typo after STAY HERE; a
 *     variable named STAY after GET TO THE CHOPPER and ONE MORE REP;
 *   - for-in headers: every form, with labels, spans, elements and indexes
 *     named IN / FROM / UNTIL / BY, the counting loop unchanged; E0112
 *     (no source), E0101 (a typed or by-pointer index, FROM after an index,
 *     neither FROM nor IN, a second `,`), E0107, E0114 before IN; the body
 *     still parsed after a broken header;
 *   - SEE YOU AT THE PARTY (E0107, E0102) and LET'S PARTY before any
 *     statement and as the last statement of every kind of block, two
 *     labels before a loop, comment lines between a label and its loop,
 *     E0118 before a switch's first arm;
 *   - --std=t1: every M7 statement is exactly one E0109, at the top level
 *     too, and parsing goes on;
 *   - depth and size: 2,000 nested for-in loops (one E0111), 10^5 labels and
 *     gotos, 10^5 defers in one body;
 *   - the phrases in legacy atom lists (keywords.def "M7 PHRASES"): TRUST
 *     ME, STAY HERE and SEE YOU AT THE PARTY re-split with W0001, the defer
 *     phrase is E0011, in both dialects;
 *   - declaim of every new node.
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
    fx->src = source_add(&fx->c.sources, "m7.arnoldc", text, strlen(text));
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

#define EXPECT(ts, fx, what, ...)                                               \
    do {                                                                        \
        static const WantDiag want_[] = {__VA_ARGS__};                          \
        expect_diags((ts), (fx), want_, sizeof want_ / sizeof want_[0], (what)); \
    } while (0)

static void expect_one(TestState *ts, Fixture *fx, DiagCode code, unsigned line, unsigned col, const char *what) {
    WantDiag w;
    w.code = code;
    w.line = line;
    w.col = col;
    expect_diags(ts, fx, &w, 1, what);
}

static void expect_none(TestState *ts, Fixture *fx, const char *what) { expect_diags(ts, fx, NULL, 0, what); }

/* Does diagnostic i mention `needle` in its message, labels, notes or
 * help? */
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

/* Does diagnostic i carry a note anchored at line:col? */
static bool diag_note_at(Fixture *fx, size_t i, unsigned line, unsigned col) {
    const Diagnostic *d;
    size_t k;
    if (i >= ndiags(fx)) return false;
    d = fx->c.diag.diags[i];
    for (k = 0; k < vec_len(d->notes); k++) {
        LineCol lc;
        if (d->notes[k].span.file != fx->src->id) continue;
        lc = source_line_col(fx->src, d->notes[k].span.lo);
        if (lc.line == line && lc.col == col) return true;
    }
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

/* The whole module dump of `src` (no diagnostic expected). */
static const char *module_of(TestState *ts, Fixture *fx, const char *src) {
    parse_t2(fx, src);
    if (ndiags(fx) != 0) fprintf(stderr, "module:\n%s\n%s\n", src, all_diags(fx));
    CHECK(ts, ndiags(fx) == 0);
    return ast_text(fx);
}

static const FuncDecl *main_func(const Fixture *fx) {
    size_t i;
    for (i = 0; i < vec_len(fx->m->decls); i++)
        if (fx->m->decls[i]->kind == DECL_MAIN) return &fx->m->decls[i]->func;
    return NULL;
}

static const Stmt *main_stmt(const Fixture *fx, size_t i) {
    const FuncDecl *f = main_func(fx);
    if (!f) return NULL;
    return i < vec_len(f->body.stmts) ? f->body.stmts[i] : NULL;
}

static size_t main_len(const Fixture *fx) {
    const FuncDecl *f = main_func(fx);
    return f ? vec_len(f->body.stmts) : 0;
}

static bool span_at(const Fixture *fx, Span s, unsigned line, unsigned col, unsigned len) {
    LineCol lc;
    if (s.file != fx->src->id) return false;
    lc = source_line_col(fx->src, s.lo);
    return lc.line == line && lc.col == col && s.hi - s.lo == len;
}

static const char *in_main(Arena *a, const char *body) {
    return arena_printf(a, "IT'S SHOWTIME\n%s\nYOU HAVE BEEN TERMINATED\n", body);
}

/* The dump of main's body between "(main @1:1\n" and the final "))\n". */
static const char *body_dump(Fixture *fx) {
    const char *text = ast_text(fx), *at = strstr(text, "(main @1:1"), *end;
    if (!at) return NULL;
    at = strchr(at, '\n');
    if (!at) return NULL;
    at++;
    end = text + strlen(text);
    if (end - at < 3 || strcmp(end - 3, "))\n") != 0) return NULL;
    return arena_strndup(&fx->c.arena, at, (size_t)(end - 3 - at));
}

/* main's body dump for `body` (no diagnostic expected). */
static const char *body_of(TestState *ts, Fixture *fx, const char *body) {
    Arena scratch;
    arena_init(&scratch, 0);
    parse_t2(fx, in_main(&scratch, body));
    arena_free(&scratch);
    if (ndiags(fx) != 0) fprintf(stderr, "`%s`:\n%s\n", body, all_diags(fx));
    CHECK(ts, ndiags(fx) == 0);
    return body_dump(fx);
}

/* Parse `body` in main (default dialect), diagnostics are the caller's. */
static void body_parse(Fixture *fx, const char *body, LangStd std) {
    Arena scratch;
    arena_init(&scratch, 0);
    parse_std(fx, in_main(&scratch, body), std);
    arena_free(&scratch);
}

/* Number of STMT_PRINT statements directly in main's body. */
static size_t main_prints(const Fixture *fx) {
    size_t i, n = 0;
    for (i = 0; i < main_len(fx); i++)
        if (main_stmt(fx, i)->kind == STMT_PRINT) n++;
    return n;
}

/* ---- defer ------------------------------------------------------------------------- */

static void test_defer(TestState *ts) {
    Fixture fx;
    const Stmt *s;
    /* every deferrable statement kind */
    CHECK_STR(ts,
              body_of(ts, &fx,
                      "REMEMBER WHEN I SAID I'D KILL YOU LAST DO IT NOW close(f, 1)\n"
                      "REMEMBER WHEN I SAID I'D KILL YOU LAST DO IT NOW close f 1\n"
                      "REMEMBER WHEN I SAID I'D KILL YOU LAST DO IT NOW s.done()\n"
                      "REMEMBER WHEN I SAID I'D KILL YOU LAST GET TO THE CHOPPER n HERE IS MY INVITATION n GET UP 1\n"
                      "REMEMBER WHEN I SAID I'D KILL YOU LAST GET TO THE CHOPPER *p YOU'RE FIRED 2\n"
                      "REMEMBER WHEN I SAID I'D KILL YOU LAST IT'S TURBO TIME n\n"
                      "REMEMBER WHEN I SAID I'D KILL YOU LAST HE'LL LIVE a[0]\n"
                      "REMEMBER WHEN I SAID I'D KILL YOU LAST TALK TO THE HAND \"bye \", n\n"
                      "REMEMBER WHEN I SAID I'D KILL YOU LAST WHISPER TO THE HAND n\n"
                      "REMEMBER WHEN I SAID I'D KILL YOU LAST DILLON! YOU SON OF A BITCH \"err\"\n"
                      "REMEMBER WHEN I SAID I'D KILL YOU LAST YOU'VE JUST BEEN ERASED p\n"
                      "REMEMBER WHEN I SAID I'D KILL YOU LAST TRUST ME n  >  0, \"n\"\n"
                      "REMEMBER WHEN I SAID I'D KILL YOU LAST WHAT THE FUCK DID I DO WRONG\n"
                      "REMEMBER WHEN I SAID I'D KILL YOU LAST WHAT THE FUCK DID I DO WRONG \"late\"\n"
                      "REMEMBER WHEN I SAID I'D KILL YOU LAST I WON'T BE BACK 2\n"
                      "REMEMBER  WHEN I SAID  I'D KILL YOU LAST I WON'T BE BACK // comment\n"),
              "    (defer @2:1 (call-stmt @2:40 (call paren (name close) (name f) (int 1))))\n"
              "    (defer @3:1 (call-stmt @3:40 (call legacy (name close) (name f) (int 1))))\n"
              "    (defer @4:1 (call-stmt @4:40 (call paren (member (name s) done))))\n"
              "    (defer @5:1 (assign @5:40 one-line (name n) (binary add (name n) (int 1))))\n"
              "    (defer @6:1 (assign @6:40 compound-mul (unary deref (name p)) (int 2)))\n"
              "    (defer @7:1 (assign @7:40 inc (name n)))\n"
              "    (defer @8:1 (assign @8:40 dec (index (name a) (int 0))))\n"
              "    (defer @9:1 (print @9:40 (string \"bye \") (name n)))\n"
              "    (defer @10:1 (print @10:40 no-newline (name n)))\n"
              "    (defer @11:1 (print @11:40 stderr (string \"err\")))\n"
              "    (defer @12:1 (free @12:40 (name p)))\n"
              "    (defer @13:1 (assert @13:40 \"n > 0\" (binary gt (name n) (int 0)) (string \"n\")))\n"
              "    (defer @14:1 (panic @14:40))\n"
              "    (defer @15:1 (panic @15:40 (string \"late\")))\n"
              "    (defer @16:1 (exit @16:40 (int 2)))\n"
              "    (defer @17:1 (exit @17:42))");
    s = main_stmt(&fx, 0);
    if (s && s->kind == STMT_DEFER) {
        CHECK(ts, span_at(&fx, s->defer.kw_span, 2, 1, 38));
        CHECK(ts, span_at(&fx, s->span, 2, 1, 60));
        CHECK(ts, s->defer.body && s->defer.body->kind == STMT_CALL && span_at(&fx, s->defer.body->span, 2, 40, 21));
        CHECK(ts, s->defer.defer_id == 0); /* [sema] */
    } else {
        CHECK(ts, s && s->kind == STMT_DEFER);
    }
    compiler_free(&fx.c);

    /* E0510: statements that cannot be deferred, each one error at the
     * deferred statement's first token; what follows is parsed (a deferred
     * block opener consumes its block) */
    {
        static const struct {
            const char *src;
            unsigned col;
            const char *mention;
        } cases[] = {
            {"REMEMBER WHEN I SAID I'D KILL YOU LAST I'LL BE BACK", 40, "`I'LL BE BACK` cannot be deferred"},
            {"REMEMBER WHEN I SAID I'D KILL YOU LAST I'LL BE BACK 1", 40, "`I'LL BE BACK`"},
            {"REMEMBER WHEN I SAID I'D KILL YOU LAST GET OUT", 40, "`GET OUT`"},
            {"REMEMBER WHEN I SAID I'D KILL YOU LAST DON'T DISTURB MY FRIEND HE'S DEAD TIRED", 40, "DON'T DISTURB"},
            {"REMEMBER WHEN I SAID I'D KILL YOU LAST SEE YOU AT THE PARTY out", 40, "`SEE YOU AT THE PARTY`"},
            {"REMEMBER WHEN I SAID I'D KILL YOU LAST REMEMBER WHEN I SAID I'D KILL YOU LAST DO IT NOW f()", 40,
             "`REMEMBER WHEN I SAID I'D KILL YOU LAST` cannot be deferred"},
            {"REMEMBER WHEN I SAID I'D KILL YOU LAST LET'S PARTY here", 40, "`LET'S PARTY`"},
            {"REMEMBER WHEN I SAID I'D KILL YOU LAST HEY CHRISTMAS TREE x YOU SET US UP 1", 40, "a variable declaration"},
            {"REMEMBER WHEN I SAID I'D KILL YOU LAST HEY CHRISTMAS TREE x\nYOU SET US UP 1", 40, "a variable declaration"},
            {"REMEMBER WHEN I SAID I'D KILL YOU LAST IT CAN'T BE BARGAINED WITH K YOU SET US UP 1", 40, "a constant declaration"},
            {"REMEMBER WHEN I SAID I'D KILL YOU LAST STAY HERE HEY CHRISTMAS TREE s", 40, "a static local"},
            {"REMEMBER WHEN I SAID I'D KILL YOU LAST STICK AROUND x\nTALK TO THE HAND \"in\"\nCHILL", 40,
             "`STICK AROUND`"},
            {"REMEMBER WHEN I SAID I'D KILL YOU LAST BECAUSE I'M GOING TO SAY PLEASE x\nTALK TO THE HAND 1\nBULLSHIT\n"
             "TALK TO THE HAND 2\nYOU HAVE NO RESPECT FOR LOGIC",
             40, "`BECAUSE I'M GOING TO SAY PLEASE`"},
            {"REMEMBER WHEN I SAID I'D KILL YOU LAST TWO WEEKS x IN xs\nTALK TO THE HAND x\nCHILL", 40, "`TWO WEEKS`"},
            {"REMEMBER WHEN I SAID I'D KILL YOU LAST COME ON DO IT\nTALK TO THE HAND 1\nDO IT AGAIN x", 40,
             "`COME ON DO IT`"},
            {"REMEMBER WHEN I SAID I'D KILL YOU LAST WHO IS YOUR DADDY AND WHAT DOES HE DO x\nMY DAD IS 1\n"
             "TALK TO THE HAND 1\nSTOP WHINING",
             40, "`WHO IS YOUR DADDY AND WHAT DOES HE DO`"},
            {"REMEMBER WHEN I SAID I'D KILL YOU LAST GET TO THE CHOPPER x\nHERE IS MY INVITATION 1\nGET UP 2\nENOUGH TALK",
             40, "a `GET TO THE CHOPPER` chain"},
            {"REMEMBER WHEN I SAID I'D KILL YOU LAST GET YOUR ASS TO MARS r\nDO IT NOW f 1", 40,
             "`GET YOUR ASS TO MARS`"},
        };
        size_t i;
        for (i = 0; i < sizeof cases / sizeof cases[0]; i++) {
            Arena scratch;
            arena_init(&scratch, 0);
            body_parse(&fx, arena_printf(&scratch, "%s\nTALK TO THE HAND \"after\"", cases[i].src), STD_T2);
            arena_free(&scratch);
            expect_one(ts, &fx, DIAG_E0510, 2, cases[i].col, cases[i].src);
            if (!diag_mentions(&fx, 0, cases[i].mention)) fprintf(stderr, "case %zu: %s\n", i, all_diags(&fx));
            CHECK(ts, diag_mentions(&fx, 0, cases[i].mention));
            CHECK(ts, diag_mentions(&fx, 0, "move it into a function and defer the call"));
            CHECK(ts, diag_mentions(&fx, 0, "deferred here"));
            /* the defer is a STMT_ERROR; the final print is still parsed */
            CHECK(ts, main_len(&fx) == 2 && main_stmt(&fx, 0)->kind == STMT_ERROR &&
                          main_stmt(&fx, 1)->kind == STMT_PRINT);
            compiler_free(&fx.c);
        }
    }

    /* E0131: nothing after the phrase; the next line runs right away (the
     * note says so), a closer gets no note, a comment is nothing */
    body_parse(&fx, "REMEMBER WHEN I SAID I'D KILL YOU LAST\nTALK TO THE HAND 1", STD_T2);
    expect_one(ts, &fx, DIAG_E0131, 2, 1, "E0131");
    CHECK(ts, diag_note_at(&fx, 0, 3, 1) && diag_mentions(&fx, 0, "not deferred"));
    CHECK(ts, diag_mentions(&fx, 0, "write the statement on the same line"));
    CHECK(ts, main_len(&fx) == 2 && main_stmt(&fx, 0)->kind == STMT_ERROR && main_stmt(&fx, 1)->kind == STMT_PRINT);
    compiler_free(&fx.c);
    body_parse(&fx, "REMEMBER WHEN I SAID I'D KILL YOU LAST   ", STD_T2);
    expect_one(ts, &fx, DIAG_E0131, 2, 1, "E0131 before the closer");
    CHECK(ts, !diag_mentions(&fx, 0, "not deferred"));
    compiler_free(&fx.c);
    body_parse(&fx, "REMEMBER WHEN I SAID I'D KILL YOU LAST SHUT UP later\nTALK TO THE HAND 1", STD_T2);
    expect_one(ts, &fx, DIAG_E0131, 2, 1, "E0131 comment");
    CHECK(ts, main_prints(&fx) == 1);
    compiler_free(&fx.c);
    body_parse(&fx, "REMEMBER WHEN I SAID I'D KILL YOU LAST // later\nTALK TO THE HAND 1", STD_T2);
    expect_one(ts, &fx, DIAG_E0131, 2, 1, "E0131 // comment");
    compiler_free(&fx.c);

    /* a phrase typo in the deferred statement: E0110, then deferred */
    body_parse(&fx, "REMEMBER WHEN I SAID I'D KILL YOU LAST TALK TO THE HAN 1\nTALK TO THE HAND 2", STD_T2);
    expect_one(ts, &fx, DIAG_E0110, 2, 40, "typo in a defer");
    s = main_stmt(&fx, 0);
    CHECK(ts, s && s->kind == STMT_DEFER && s->defer.body->kind == STMT_PRINT && main_len(&fx) == 2);
    compiler_free(&fx.c);
    /* a syntax error inside the deferred statement is its only error */
    body_parse(&fx, "REMEMBER WHEN I SAID I'D KILL YOU LAST TALK TO THE HAND (\nTALK TO THE HAND 2", STD_T2);
    expect_one(ts, &fx, DIAG_E0112, 2, 58, "error in a deferred statement");
    CHECK(ts, main_len(&fx) == 2 && main_stmt(&fx, 0)->kind == STMT_ERROR && main_stmt(&fx, 1)->kind == STMT_PRINT);
    compiler_free(&fx.c);
    /* ... also when that statement could not be deferred anyway */
    body_parse(&fx, "REMEMBER WHEN I SAID I'D KILL YOU LAST HEY CHRISTMAS TREE x YOU SET US UP (\nTALK TO THE HAND 2",
               STD_T2);
    expect_one(ts, &fx, DIAG_E0112, 2, 76, "error in a declaration in a defer");
    CHECK(ts, main_prints(&fx) == 1);
    compiler_free(&fx.c);
    /* a typo in a statement that cannot be deferred: E0110 and E0510 */
    body_parse(&fx, "REMEMBER WHEN I SAID I'D KILL YOU LAST GET OUTT\nTALK TO THE HAND 2", STD_T2);
    EXPECT(ts, &fx, "typo, then E0510", {DIAG_E0110, 2, 40}, {DIAG_E0510, 2, 40});
    compiler_free(&fx.c);
    body_parse(&fx, "REMEMBER WHEN I SAID I'D KILL YOU LAST frobnicate x\nTALK TO THE HAND 2", STD_T2);
    expect_one(ts, &fx, DIAG_E0101, 2, 40, "unknown deferred statement");
    compiler_free(&fx.c);
    /* a type declaration or an import in a defer keeps its own error */
    body_parse(&fx, "REMEMBER WHEN I SAID I'D KILL YOU LAST COME WITH ME IF YOU WANT TO LIVE \"std/io\"\nTALK TO THE HAND 2",
               STD_T2);
    expect_one(ts, &fx, DIAG_E0605, 2, 40, "import in a defer");
    CHECK(ts, main_prints(&fx) == 1);
    compiler_free(&fx.c);

    /* outside a function: E0105; in a compile-time if: E0626 */
    parse_t2(&fx, "REMEMBER WHEN I SAID I'D KILL YOU LAST TALK TO THE HAND 1\nIT'S SHOWTIME\nYOU HAVE BEEN TERMINATED\n");
    expect_one(ts, &fx, DIAG_E0105, 1, 1, "top-level defer");
    compiler_free(&fx.c);
    parse_t2(&fx, "BECAUSE I'M GOING TO SAY PLEASE 1\nREMEMBER WHEN I SAID I'D KILL YOU LAST TALK TO THE HAND 1\n"
                  "YOU HAVE NO RESPECT FOR LOGIC\nIT'S SHOWTIME\nYOU HAVE BEEN TERMINATED\n");
    expect_one(ts, &fx, DIAG_E0626, 2, 1, "defer in a compile-time if");
    compiler_free(&fx.c);
}

/* ---- TRUST ME ---------------------------------------------------------------------- */

/* The cond_text of `TRUST ME <cond>` in main. */
static const char *cond_text_of(TestState *ts, Fixture *fx, const char *cond) {
    Arena scratch;
    const Stmt *s;
    arena_init(&scratch, 0);
    body_parse(fx, arena_printf(&scratch, "TRUST ME %s", cond), STD_T2);
    arena_free(&scratch);
    if (ndiags(fx) != 0) fprintf(stderr, "`%s`:\n%s\n", cond, all_diags(fx));
    CHECK(ts, ndiags(fx) == 0);
    s = main_stmt(fx, 0);
    return s && s->kind == STMT_ASSERT ? s->assert_.cond_text : NULL;
}

static void test_assert(TestState *ts) {
    Fixture fx;
    const Stmt *s;
    const Decl *d;
    CHECK_STR(ts,
              body_of(ts, &fx,
                      "TRUST ME n > 0\n"
                      "TRUST ME (n  GET UP 1) YOU ARE NOT YOU YOU ARE ME 4, \"four\" \" times\"\n"
                      "TRUST ME ok, why(n)\n"
                      "TRUST ME @NO PROBLEMO // a comment\n"),
              "    (assert @2:1 \"n > 0\" (binary gt (name n) (int 0)))\n"
              "    (assert @3:1 \"(n GET UP 1) YOU ARE NOT YOU YOU ARE ME 4\" (binary eq (paren (binary add (name n) "
              "(int 1))) (int 4)) (string \"four times\"))\n"
              "    (assert @4:1 \"ok\" (name ok) (call paren (name why) (name n)))\n"
              "    (assert @5:1 \"@NO PROBLEMO\" (bool true))");
    s = main_stmt(&fx, 1);
    if (s && s->kind == STMT_ASSERT) {
        const AssertInfo *a = &s->assert_;
        CHECK(ts, span_at(&fx, a->kw_span, 3, 1, 8));
        CHECK(ts, span_at(&fx, a->cond_span, 3, 10, 42)); /* with its parentheses */
        CHECK(ts, span_at(&fx, a->comma_span, 3, 52, 1));
        CHECK(ts, a->msg && a->msg->kind == EXPR_STRING && span_at(&fx, s->span, 3, 1, 68));
        CHECK(ts, !a->evaluated && !a->holds); /* [sema] */
    } else {
        CHECK(ts, s && s->kind == STMT_ASSERT);
    }
    s = main_stmt(&fx, 0);
    CHECK(ts, s && s->kind == STMT_ASSERT && !s->assert_.msg && span_none().file == s->assert_.comma_span.file);
    compiler_free(&fx.c);

    /* cond_text: blanks, line breaks and comments between tokens are one
     * space, nothing is added between adjacent tokens, literals verbatim */
    CHECK_STR(ts, cond_text_of(ts, &fx, "x>0"), "x>0");
    compiler_free(&fx.c);
    CHECK_STR(ts, cond_text_of(ts, &fx, "x   \t>   0"), "x > 0");
    compiler_free(&fx.c);
    CHECK_STR(ts, cond_text_of(ts, &fx, "f(x,   \"a  //b\")  YOU ARE NOT YOU YOU ARE ME  0"),
              "f(x, \"a  //b\") YOU ARE NOT YOU YOU ARE ME 0");
    compiler_free(&fx.c);
    CHECK_STR(ts, cond_text_of(ts, &fx, "'\"' == c KNOCK KNOCK '\\'' != d"), "'\"' == c KNOCK KNOCK '\\'' != d");
    compiler_free(&fx.c);
    CHECK_STR(ts, cond_text_of(ts, &fx, "(a GET UP   // the sum\n   b\r\n   ) == 3"), "(a GET UP b ) == 3");
    compiler_free(&fx.c);
    CHECK_STR(ts, cond_text_of(ts, &fx, "s == \"two\n  lines\""), "s == \"two\n  lines\"");
    compiler_free(&fx.c);
    CHECK_STR(ts, cond_text_of(ts, &fx, "x  YOU'RE   FIRED 2 == 4"), "x YOU'RE FIRED 2 == 4");
    compiler_free(&fx.c);
    CHECK_STR(ts, cond_text_of(ts, &fx, "((x))"), "((x))");
    compiler_free(&fx.c);

    /* errors */
    body_parse(&fx,
               "TRUST ME\n"                    /* 2: E0112 */
               "TRUST ME x,\n"                 /* 3: E0112 after `,` */
               "TRUST ME x, \"a\", \"b\"\n"    /* 4: E0102 */
               "TRUST ME x GET UP\n"           /* 5: E0112 */
               "TALK TO THE HAND 1",
               STD_T2);
    EXPECT(ts, &fx, "assert errors", {DIAG_E0112, 2, 9}, {DIAG_E0112, 3, 12}, {DIAG_E0102, 4, 16}, {DIAG_E0112, 5, 18});
    CHECK(ts, main_prints(&fx) == 1);
    compiler_free(&fx.c);

    /* the top level: a static assertion, in source order with the other
     * declarations; inside a compile-time if it goes to the arm */
    CHECK_STR(ts,
              module_of(ts, &fx,
                        "IT CAN'T BE BARGAINED WITH N YOU SET US UP 4\n"
                        "TRUST ME PUMPING IRON(i32) == N, \"size\"\n"
                        "BECAUSE I'M GOING TO SAY PLEASE @os == \"macos\"\n"
                        "    TRUST ME   @arch  ==  \"arm64\"\n"
                        "YOU HAVE NO RESPECT FOR LOGIC\n"
                        "IT'S SHOWTIME\n"
                        "YOU HAVE BEEN TERMINATED\n"
                        "TRUST ME @offset_of(P, y) == 4\n"),
              "(module \"m7.arnoldc\"\n"
              "  (const @1:1 N (int 4))\n"
              "  (static-assert @2:1 \"PUMPING IRON(i32) == N\" (binary eq (sizeof (type i32)) (name N)) (string "
              "\"size\"))\n"
              "  (comptime-if @3:1\n"
              "    (arm @3:1 (binary eq (@os) (string \"macos\"))\n"
              "      (static-assert @4:5 \"@arch == \\\"arm64\\\"\" (binary eq (@arch) (string \"arm64\")))))\n"
              "  (main @6:1)\n"
              "  (static-assert @8:1 \"@offset_of(P, y) == 4\" (binary eq (@offset_of (type P) y) (int 4))))\n");
    CHECK(ts, vec_len(fx.m->static_asserts) == 2);
    if (vec_len(fx.m->static_asserts) == 2) {
        d = fx.m->static_asserts[0];
        CHECK(ts, d->kind == DECL_STATIC_ASSERT && d->module == fx.m && span_at(&fx, d->span, 2, 1, 39));
        CHECK(ts, span_at(&fx, d->assert_.kw_span, 2, 1, 8) && span_at(&fx, d->assert_.cond_span, 2, 10, 22));
        CHECK(ts, d->assert_.msg && d->assert_.msg->kind == EXPR_STRING);
    }
    if (vec_len(fx.m->comptime_ifs) == 1) {
        const ComptimeArm *arm = &fx.m->comptime_ifs[0]->comptime_if.arms[0];
        CHECK(ts, vec_len(arm->items) == 1 && arm->items[0]->kind == DECL_STATIC_ASSERT &&
                      arm->items[0]->module == fx.m);
    }
    compiler_free(&fx.c);
    /* a broken top-level assertion is reported once and dropped */
    parse_t2(&fx, "TRUST ME 1 1\nTRUST ME\nIT'S SHOWTIME\nYOU HAVE BEEN TERMINATED\n");
    EXPECT(ts, &fx, "broken static asserts", {DIAG_E0102, 1, 12}, {DIAG_E0112, 2, 9});
    CHECK(ts, vec_len(fx.m->static_asserts) == 0 && main_func(&fx) != NULL);
    compiler_free(&fx.c);
}

/* ---- panic ------------------------------------------------------------------------- */

static void test_panic(TestState *ts) {
    Fixture fx;
    const Stmt *s;
    CHECK_STR(ts,
              body_of(ts, &fx,
                      "WHAT THE FUCK DID I DO WRONG\n"
                      "WHAT THE FUCK DID I DO WRONG \"bad \" \"input\"\n"
                      "WHAT THE FUCK DID I DO WRONG why(1)\n"
                      "WHAT THE FUCK DID I DO WRONG SHUT UP not a message\n"
                      "WHAT THE FUCK DID I DO WRONG // nor this\n"),
              "    (panic @2:1)\n"
              "    (panic @3:1 (string \"bad input\"))\n"
              "    (panic @4:1 (call paren (name why) (int 1)))\n"
              "    (panic @5:1)\n"
              "    (panic @6:1)");
    s = main_stmt(&fx, 1);
    CHECK(ts, s && s->kind == STMT_PANIC && span_at(&fx, s->panic.kw_span, 3, 1, 28) && span_at(&fx, s->span, 3, 1, 43));
    compiler_free(&fx.c);
    body_parse(&fx, "WHAT THE FUCK DID I DO WRONG \"a\", \"b\"\nWHAT THE FUCK DID I DO WRONG (\nTALK TO THE HAND 1", STD_T2);
    EXPECT(ts, &fx, "panic errors", {DIAG_E0102, 2, 33}, {DIAG_E0112, 3, 31});
    CHECK(ts, main_prints(&fx) == 1);
    compiler_free(&fx.c);
    /* outside a function: E0105 */
    parse_t2(&fx, "IT'S SHOWTIME\nYOU HAVE BEEN TERMINATED\nWHAT THE FUCK DID I DO WRONG \"x\"\n");
    expect_one(ts, &fx, DIAG_E0105, 3, 1, "top-level panic");
    compiler_free(&fx.c);
}

/* ---- STAY HERE --------------------------------------------------------------------- */

static void test_statics(TestState *ts) {
    Fixture fx;
    const Stmt *s;
    CHECK_STR(ts,
              body_of(ts, &fx,
                      "STAY HERE HEY CHRISTMAS TREE calls: i32\n"
                      "STAY HERE HEY CHRISTMAS TREE limit: u64 YOU SET US UP 1 << 20\n"
                      "STAY  HERE  HEY CHRISTMAS TREE legacy\n"
                      "YOU SET US UP 5\n"
                      "STAY HERE HEY CHRISTMAS TREE p YOU SET US UP &calls\n"
                      "@align(64)\n"
                      "STAY HERE HEY CHRISTMAS TREE buf: [16]u8\n"
                      "HEY CHRISTMAS TREE plain: i32\n"),
              "    (decl @2:1 static calls (type i32))\n"
              "    (decl @3:1 static limit (type u64) (binary shl (int 1) (int 20)))\n"
              "    (decl @4:1 static legacy (int 5))\n"
              "    (decl @6:1 static p (unary addr (name calls)))\n"
              "    (decl @8:1 static buf (align (int 64)) (array (int 16) (type u8)))\n"
              "    (decl @9:1 plain (type i32))");
    s = main_stmt(&fx, 0);
    if (s && s->kind == STMT_DECL) {
        CHECK(ts, s->decl.is_static && span_at(&fx, s->decl.static_span, 2, 1, 9));
        CHECK(ts, span_at(&fx, s->span, 2, 1, 39) && span_at(&fx, s->decl.name.span, 2, 30, 5));
    }
    s = main_stmt(&fx, 2);
    if (s && s->kind == STMT_DECL) {
        /* the two-line initialiser of a static is no 1.x slot */
        CHECK(ts, s->decl.is_static && s->decl.init_next_line && s->decl.init && s->decl.init->kind == EXPR_INT &&
                      !s->decl.init->int_lit.legacy);
        CHECK(ts, span_at(&fx, s->decl.static_span, 4, 1, 10));
    }
    s = main_stmt(&fx, 5);
    CHECK(ts, s && s->kind == STMT_DECL && !s->decl.is_static && span_none().file == s->decl.static_span.file);
    compiler_free(&fx.c);

    /* E0132 */
    body_parse(&fx,
               "STAY HERE IT CAN'T BE BARGAINED WITH K YOU SET US UP 1\n" /* 2: E0132, the constant parsed */
               "STAY HERE TALK TO THE HAND 1\n"              /* 3: E0132 at TALK */
               "STAY HERE\n"                                 /* 4: E0132 after the phrase */
               "STAY HERE x: i32\n"                          /* 5: E0132 at x */
               "TALK TO THE HAND 2",
               STD_T2);
    EXPECT(ts, &fx, "E0132", {DIAG_E0132, 2, 1}, {DIAG_E0132, 3, 11}, {DIAG_E0132, 4, 10}, {DIAG_E0132, 5, 11});
    CHECK(ts, has_fixit(&fx, 0, "") && diag_mentions(&fx, 0, "already static"));
    CHECK(ts, diag_mentions(&fx, 1, "STAY HERE HEY CHRISTMAS TREE name"));
    s = main_stmt(&fx, 0);
    CHECK(ts, s && s->kind == STMT_DECL && s->decl.is_const && !s->decl.is_static);
    CHECK(ts, main_len(&fx) == 5 && main_prints(&fx) == 1);
    compiler_free(&fx.c);
    /* a typo after STAY HERE is recovered as the declaration */
    body_parse(&fx, "STAY HERE HEY CHRISTMAS TRE x: i32", STD_T2);
    expect_one(ts, &fx, DIAG_E0110, 2, 11, "typo after STAY HERE");
    s = main_stmt(&fx, 0);
    CHECK(ts, s && s->kind == STMT_DECL && s->decl.is_static);
    compiler_free(&fx.c);

    /* E0515 at the top level (also in a compile-time if): the declaration
     * is still parsed as the global it is */
    parse_t2(&fx, "STAY HERE HEY CHRISTMAS TREE g: i32 YOU SET US UP 1\n"
                  "BECAUSE I'M GOING TO SAY PLEASE 1\n"
                  "STAY HERE IT CAN'T BE BARGAINED WITH K YOU SET US UP 2\n"
                  "YOU HAVE NO RESPECT FOR LOGIC\n"
                  "STAY HERE TALK TO THE HAND 1\n"
                  "@align(8)\n"
                  "STAY HERE HEY CHRISTMAS TREE h: i64\n"
                  "IT'S SHOWTIME\nYOU HAVE BEEN TERMINATED\n");
    EXPECT(ts, &fx, "E0515", {DIAG_E0515, 1, 1}, {DIAG_E0515, 3, 1}, {DIAG_E0515, 5, 1}, {DIAG_E0515, 7, 1});
    CHECK(ts, has_fixit(&fx, 0, "") && diag_mentions(&fx, 0, "already static"));
    CHECK(ts, vec_len(fx.m->globals) == 2 && fx.m->globals[0]->kind == DECL_VAR && !fx.m->globals[0]->var.is_static);
    if (vec_len(fx.m->globals) == 2) CHECK(ts, fx.m->globals[1]->var.attrs.align != NULL);
    if (vec_len(fx.m->comptime_ifs) == 1)
        CHECK(ts, vec_len(fx.m->comptime_ifs[0]->comptime_if.arms[0].items) == 1);
    CHECK(ts, main_func(&fx) != NULL);
    compiler_free(&fx.c);
    /* in a record body: a member line is expected (E0124) */
    parse_t2(&fx, "I'M A CYBERNETIC ORGANISM R\n    STAY HERE HEY CHRISTMAS TREE x: i32\n"
                  "LIVING TISSUE OVER A METAL ENDOSKELETON\nIT'S SHOWTIME\nYOU HAVE BEEN TERMINATED\n");
    expect_one(ts, &fx, DIAG_E0124, 2, 5, "STAY HERE in a record");
    compiler_free(&fx.c);

    /* a variable named STAY: the one-line assignment re-lexes from HERE,
     * also as a while step; a legacy chain target too */
    CHECK_STR(ts,
              body_of(ts, &fx,
                      "HEY CHRISTMAS TREE STAY: i32\n"
                      "GET TO THE CHOPPER STAY HERE IS MY INVITATION STAY GET UP 1\n"
                      "STICK AROUND STAY < 9 ONE MORE REP STAY HERE IS MY INVITATION STAY GET UP 2\n"
                      "CHILL\n"
                      "GET TO THE CHOPPER STAY\n"
                      "HERE IS MY INVITATION 3\n"
                      "ENOUGH TALK\n"
                      "TALK TO THE HAND STAY\n"),
              "    (decl @2:1 STAY (type i32))\n"
              "    (assign @3:1 one-line (name STAY) (binary add (name STAY) (int 1)))\n"
              "    (while @4:1 (binary lt (name STAY) (int 9)) (step (assign @4:36 one-line (name STAY) (binary add "
              "(name STAY) (int 2)))))\n"
              "    (assign @6:1 chain (name STAY) (chain (int 3)))\n"
              "    (print @9:1 (name STAY))");
    compiler_free(&fx.c);
}

/* ---- for-in ------------------------------------------------------------------------ */

static void test_for_in(TestState *ts) {
    Fixture fx;
    const Stmt *s;
    CHECK_STR(ts,
              body_of(ts, &fx,
                      "TWO WEEKS x IN xs\n"
                      "    TALK TO THE HAND x\n"
                      "CHILL\n"
                      "TWO WEEKS i, x IN xs[1:]\n"
                      "CHILL\n"
                      "TWO WEEKS x: i64 IN xs\n"
                      "CHILL\n"
                      "TWO WEEKS &x IN xs\n"
                      "CHILL\n"
                      "TWO WEEKS SARAH CONNOR x IN xs\n"
                      "CHILL\n"
                      "TWO WEEKS i, &x: *i32 IN xs\n"
                      "CHILL\n"
                      "TWO WEEKS i,SARAH CONNOR x IN f(FROM, UNTIL)\n"
                      "CHILL\n"
                      "LET'S PARTY rows\n"
                      "TWO WEEKS row IN grid\n"
                      "    TWO WEEKS c IN row\n"
                      "        DON'T DISTURB MY FRIEND HE'S DEAD TIRED rows\n"
                      "    CHILL\n"
                      "CHILL\n"
                      "TWO WEEKS IN IN IN\n"
                      "CHILL\n"
                      "TWO WEEKS FROM, BY IN UNTIL\n"
                      "CHILL\n"
                      "TWO WEEKS b IN \"str\"\n"
                      "CHILL\n"
                      "TWO WEEKS i FROM 0 UNTIL (IN)\n"
                      "CHILL\n"),
              "    (for-in @2:1 x (in (name xs))\n"
              "      (print @3:5 (name x)))\n"
              "    (for-in @5:1 (index i) x (in (slice (name xs) (int 1) _)))\n"
              "    (for-in @7:1 x (type i64) (in (name xs)))\n"
              "    (for-in @9:1 (ptr x) (in (name xs)))\n"
              "    (for-in @11:1 (ptr x) (in (name xs)))\n"
              "    (for-in @13:1 (index i) (ptr x) (ptr (type i32)) (in (name xs)))\n"
              "    (for-in @15:1 (index i) (ptr x) (in (call paren (name f) (name FROM) (name UNTIL))))\n"
              "    (for-in @18:1 (label rows) row (in (name grid))\n"
              "      (for-in @19:5 c (in (name row))\n"
              "        (continue @20:9 rows)))\n"
              "    (for-in @23:1 IN (in (name IN)))\n"
              "    (for-in @25:1 (index FROM) BY (in (name UNTIL)))\n"
              "    (for-in @27:1 b (in (string \"str\")))\n"
              "    (for @29:1 i (from (int 0)) (until (paren (name IN))))");
    s = main_stmt(&fx, 5);
    if (s && s->kind == STMT_FOR_IN) {
        CHECK(ts, span_at(&fx, s->for_in.index.span, 13, 11, 1) && span_at(&fx, s->for_in.elem.span, 13, 15, 1));
        CHECK(ts, s->for_in.by_ptr && span_at(&fx, s->for_in.ptr_span, 13, 14, 1));
        CHECK(ts, span_at(&fx, s->for_in.colon_span, 13, 16, 1) && span_at(&fx, s->for_in.in_span, 13, 23, 2));
        CHECK(ts, span_at(&fx, s->span, 13, 1, 27) && span_at(&fx, s->for_in.end_span, 14, 1, 5));
        CHECK(ts, span_at(&fx, s->for_in.body.span, 13, 1, 33));
        CHECK(ts, s->for_in.src == FORIN_NONE && !s->for_in.elem_sym && !s->for_in.elem_init); /* [sema] */
    } else {
        CHECK(ts, s && s->kind == STMT_FOR_IN);
    }
    s = main_stmt(&fx, 4);
    CHECK(ts, s && s->kind == STMT_FOR_IN && s->for_in.by_ptr && span_at(&fx, s->for_in.ptr_span, 11, 11, 12) &&
                  !s->for_in.index.name);
    s = main_stmt(&fx, 7);
    CHECK(ts, s && s->kind == STMT_FOR_IN && s->for_in.loop.label.name && strcmp(s->for_in.loop.label.name, "rows") == 0 &&
                  span_at(&fx, s->for_in.loop.label_span, 17, 1, 16));
    compiler_free(&fx.c);
    /* `TWO WEEKS x IN xs` where xs uses the words FROM / UNTIL / BY: plain
     * names after IN; the counting loop's header words are unchanged */
    CHECK_STR(ts, body_of(ts, &fx, "TWO WEEKS x IN FROM GET UP BY\nCHILL\nTWO WEEKS IN FROM 0 UNTIL 2 BY 1\nCHILL"),
              "    (for-in @2:1 x (in (binary add (name FROM) (name BY))))\n"
              "    (for @4:1 IN (from (int 0)) (until (int 2)) (by (int 1)))");
    compiler_free(&fx.c);

    /* errors: each one, the body still parsed and closed by its CHILL */
    body_parse(&fx,
               "TWO WEEKS x IN\nCHILL\n"                     /* 2: E0112 */
               "TWO WEEKS i: usize, x IN xs\nCHILL\n"       /* 4: E0101 at the `:` */
               "TWO WEEKS &i, x IN xs\nCHILL\n"             /* 6: E0101 at the `&` */
               "TWO WEEKS i, x FROM 0 UNTIL 3\nCHILL\n"     /* 8: E0101 expected IN */
               "TWO WEEKS x BY 3\nCHILL\n"                  /* 10: E0101 expected FROM or IN */
               "TWO WEEKS x: IN xs\nCHILL\n"                /* 12: E0114, then a for-in */
               "TWO WEEKS , x IN xs\nCHILL\n"               /* 14: E0107 */
               "TWO WEEKS i, x, y IN xs\nCHILL\n"           /* 16: E0101 expected IN */
               "TWO WEEKS i, GET UP IN xs\nCHILL\n"         /* 18: E0107 */
               "TWO WEEKS & IN xs\nCHILL\n"                 /* 20: E0101: `IN` names the element */
               "TWO WEEKS x IN xs ys\nCHILL\n"              /* 22: E0102 */
               "TWO WEEKS i,\nCHILL\n"                      /* 24: E0107 at the end of the line */
               "TWO WEEKS x IN xs\n    TALK TO THE HAND x\nCHILL\n"
               "TALK TO THE HAND 1",
               STD_T2);
    EXPECT(ts, &fx, "for-in errors", {DIAG_E0112, 2, 15}, {DIAG_E0101, 4, 12}, {DIAG_E0101, 6, 11},
           {DIAG_E0101, 8, 16}, {DIAG_E0101, 10, 13}, {DIAG_E0114, 12, 14}, {DIAG_E0107, 14, 11},
           {DIAG_E0101, 16, 15}, {DIAG_E0107, 18, 14}, {DIAG_E0101, 20, 16}, {DIAG_E0102, 22, 19},
           {DIAG_E0107, 24, 13});
    CHECK(ts, main_len(&fx) == 14 && main_prints(&fx) == 1);
    {
        size_t i;
        for (i = 0; i + 1 < main_len(&fx); i++) {
            s = main_stmt(&fx, i);
            CHECK(ts, s->kind == STMT_FOR_IN || s->kind == STMT_FOR);
        }
        /* the headers with an index or `&` stay for-in loops */
        CHECK(ts, main_stmt(&fx, 1)->kind == STMT_FOR_IN && main_stmt(&fx, 2)->kind == STMT_FOR_IN &&
                      main_stmt(&fx, 3)->kind == STMT_FOR_IN && main_stmt(&fx, 4)->kind == STMT_FOR);
        s = main_stmt(&fx, 5);
        CHECK(ts, s->kind == STMT_FOR_IN && !s->for_in.type && s->for_in.source->kind == EXPR_NAME);
        s = main_stmt(&fx, 12);
        CHECK(ts, s->kind == STMT_FOR_IN && vec_len(s->for_in.body.stmts) == 1);
    }
    CHECK(ts, ndiags(&fx) < 2 || diag_mentions(&fx, 1, "takes no type"));
    CHECK(ts, ndiags(&fx) < 3 || diag_mentions(&fx, 2, "cannot be bound by pointer"));
    CHECK(ts, ndiags(&fx) < 5 || diag_mentions(&fx, 4, "`FROM` or `IN`"));
    compiler_free(&fx.c);
}

/* ---- goto and labels ---------------------------------------------------------------- */

static void test_goto_labels(TestState *ts) {
    Fixture fx;
    const Stmt *s;
    CHECK_STR(ts,
              body_of(ts, &fx,
                      "LET'S PARTY top\n"
                      "TALK TO THE HAND 1\n"
                      "SEE YOU AT THE PARTY top\n"
                      "SEE  YOU AT   THE PARTY CHILL\n"
                      "LET'S PARTY a\n"
                      "// a comment\n"
                      "LET'S PARTY b\n"
                      "\n"
                      "SHUT UP another\n"
                      "COME ON DO IT\n"
                      "    LET'S PARTY in_do\n"
                      "DO IT AGAIN @I LIED\n"
                      "BECAUSE I'M GOING TO SAY PLEASE x\n"
                      "    LET'S PARTY then_end\n"
                      "BULLSHIT BECAUSE I'M GOING TO SAY PLEASE y\n"
                      "    LET'S PARTY elif_end\n"
                      "BULLSHIT\n"
                      "    LET'S PARTY else_end\n"
                      "YOU HAVE NO RESPECT FOR LOGIC\n"
                      "WHO IS YOUR DADDY AND WHAT DOES HE DO x\n"
                      "MY DAD IS 1\n"
                      "    LET'S PARTY case_end\n"
                      "YOU LACK DISCIPLINE\n"
                      "    LET'S PARTY default_end\n"
                      "STOP WHINING\n"
                      "STICK AROUND x\n"
                      "    LET'S PARTY while_end\n"
                      "CHILL\n"
                      "LET'S PARTY last\n"),
              "    (label @2:1 top)\n"
              "    (print @3:1 (int 1))\n"
              "    (goto @4:1 top)\n"
              "    (goto @5:1 CHILL)\n"
              "    (label @6:1 a)\n"
              "    (do-while @11:1 (label b) (bool false)\n"
              "      (label @12:5 in_do))\n"
              "    (if @14:1 (name x)\n"
              "      (then\n"
              "        (label @15:5 then_end))\n"
              "      (else @16:1\n"
              "        (if @16:1 else-if (name y)\n"
              "          (then\n"
              "            (label @17:5 elif_end))\n"
              "          (else @18:1\n"
              "            (label @19:5 else_end)))))\n"
              "    (switch @21:1 (name x)\n"
              "      (case @22:1 (int 1)\n"
              "        (label @23:5 case_end))\n"
              "      (default @24:1\n"
              "        (label @25:5 default_end)))\n"
              "    (while @27:1 (name x)\n"
              "      (label @28:5 while_end))\n"
              "    (label @30:1 last)");
    s = main_stmt(&fx, 0);
    CHECK(ts, s && s->kind == STMT_LABEL && span_at(&fx, s->label.kw_span, 2, 1, 11) &&
                  span_at(&fx, s->label.name.span, 2, 13, 3) && span_at(&fx, s->span, 2, 1, 15));
    CHECK(ts, s && s->label.target.label_id == 0 && !s->label.target.targeted); /* [sema] */
    s = main_stmt(&fx, 2);
    CHECK(ts, s && s->kind == STMT_GOTO && span_at(&fx, s->goto_.kw_span, 4, 1, 20) &&
                  span_at(&fx, s->goto_.label.span, 4, 22, 3) && span_at(&fx, s->span, 4, 1, 24) && !s->goto_.target);
    s = main_stmt(&fx, 3);
    CHECK(ts, s && s->kind == STMT_GOTO && s->goto_.label.name && strcmp(s->goto_.label.name, "CHILL") == 0);
    compiler_free(&fx.c);
    /* a label in a method, last before its closer */
    CHECK_STR(ts,
              module_of(ts, &fx, "LISTEN TO ME VERY CAREFULLY f()\n    SEE YOU AT THE PARTY out\n    LET'S PARTY out\n"
                                 "HASTA LA VISTA, BABY\n"),
              "(module \"m7.arnoldc\"\n"
              "  (func @1:1 f (params) compact\n"
              "    (goto @2:5 out)\n"
              "    (label @3:5 out)))\n");
    compiler_free(&fx.c);

    /* errors */
    body_parse(&fx,
               "SEE YOU AT THE PARTY\n"            /* 2: E0107 */
               "SEE YOU AT THE PARTY a b\n"        /* 3: E0102 */
               "SEE YOU AT THE PARTY GET UP\n"     /* 4: E0107 */
               "SEE YOU AT THE PARTY 3\n"          /* 5: E0107 */
               "LET'S PARTY\n"                     /* 6: E0107 */
               "WHO IS YOUR DADDY AND WHAT DOES HE DO x\n"
               "LET'S PARTY early\n"               /* 8: E0118 */
               "MY DAD IS 1\n"
               "STOP WHINING\n"
               "TALK TO THE HAND 1",
               STD_T2);
    EXPECT(ts, &fx, "goto / label errors", {DIAG_E0107, 2, 21}, {DIAG_E0102, 3, 24}, {DIAG_E0107, 4, 22},
           {DIAG_E0107, 5, 22}, {DIAG_E0107, 6, 12}, {DIAG_E0118, 8, 1});
    CHECK(ts, main_prints(&fx) == 1);
    compiler_free(&fx.c);
}

/* ---- --std=t1 ---------------------------------------------------------------------- */

static void test_t1(TestState *ts) {
    static const struct {
        const char *src;
        unsigned line, col;
        const char *mention;
    } cases[] = {
        {"IT'S SHOWTIME\nREMEMBER WHEN I SAID I'D KILL YOU LAST TALK TO THE HAND 1\nTALK TO THE HAND 2\n"
         "YOU HAVE BEEN TERMINATED\n",
         2, 1, "defer"},
        {"IT'S SHOWTIME\nTRUST ME 1\nTALK TO THE HAND 2\nYOU HAVE BEEN TERMINATED\n", 2, 1, "assertion"},
        {"IT'S SHOWTIME\nWHAT THE FUCK DID I DO WRONG\nTALK TO THE HAND 2\nYOU HAVE BEEN TERMINATED\n", 2, 1, "panic"},
        {"IT'S SHOWTIME\nSTAY HERE HEY CHRISTMAS TREE x\nYOU SET US UP 1\nTALK TO THE HAND 2\nYOU HAVE BEEN TERMINATED\n",
         2, 1, "static local"},
        {"IT'S SHOWTIME\nTWO WEEKS x IN xs\nTALK TO THE HAND x\nCHILL\nTALK TO THE HAND 2\nYOU HAVE BEEN TERMINATED\n", 2, 1,
         "for-in"},
        {"IT'S SHOWTIME\nTWO WEEKS i, x IN xs\nCHILL\nTALK TO THE HAND 2\nYOU HAVE BEEN TERMINATED\n", 2, 1, "for-in"},
        {"IT'S SHOWTIME\nTWO WEEKS &x IN xs\nCHILL\nTALK TO THE HAND 2\nYOU HAVE BEEN TERMINATED\n", 2, 1, "for-in"},
        {"IT'S SHOWTIME\nTWO WEEKS x: i32 IN xs\nCHILL\nTALK TO THE HAND 2\nYOU HAVE BEEN TERMINATED\n", 2, 1, "for-in"},
        {"IT'S SHOWTIME\nSEE YOU AT THE PARTY x\nTALK TO THE HAND 2\nYOU HAVE BEEN TERMINATED\n", 2, 1, "goto"},
        {"IT'S SHOWTIME\nLET'S PARTY x\nTALK TO THE HAND 2\nYOU HAVE BEEN TERMINATED\n", 2, 1, "LET'S PARTY"},
        /* the top level */
        {"TRUST ME 1\nIT'S SHOWTIME\nTALK TO THE HAND 2\nYOU HAVE BEEN TERMINATED\n", 1, 1, "static assertion"},
        {"STAY HERE HEY CHRISTMAS TREE g\nIT'S SHOWTIME\nTALK TO THE HAND 2\nYOU HAVE BEEN TERMINATED\n", 1, 1,
         "static local"},
        {"SEE YOU AT THE PARTY g\nIT'S SHOWTIME\nTALK TO THE HAND 2\nYOU HAVE BEEN TERMINATED\n", 1, 1, "goto"},
        {"REMEMBER WHEN I SAID I'D KILL YOU LAST TALK TO THE HAND 1\nIT'S SHOWTIME\nTALK TO THE HAND 2\n"
         "YOU HAVE BEEN TERMINATED\n",
         1, 1, "defer"},
    };
    size_t i;
    for (i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        Fixture fx;
        parse_t1(&fx, cases[i].src);
        expect_one(ts, &fx, DIAG_E0109, cases[i].line, cases[i].col, cases[i].src);
        CHECK(ts, diag_mentions(&fx, 0, cases[i].mention));
        CHECK(ts, main_prints(&fx) == 1);
        compiler_free(&fx.c);
    }
    /* the same programs in the default dialect have no syntax error */
    {
        Fixture fx;
        parse_t2(&fx, cases[0].src);
        expect_none(ts, &fx, "default dialect defer");
        compiler_free(&fx.c);
    }
}

/* ---- depth and size ------------------------------------------------------------------- */

static void test_depth(TestState *ts) {
    Fixture fx;
    StrBuf sb;
    Arena a;
    size_t i;
    arena_init(&a, 0);
    /* 2,000 nested for-in loops: one E0111, no deep recursion beyond the
     * block bound */
    strbuf_init(&sb, &a);
    strbuf_puts(&sb, "IT'S SHOWTIME\n");
    for (i = 0; i < 2000; i++) strbuf_puts(&sb, "TWO WEEKS x IN xs\n");
    for (i = 0; i < 2000; i++) strbuf_puts(&sb, "CHILL\n");
    strbuf_puts(&sb, "YOU HAVE BEEN TERMINATED\n");
    parse_t2(&fx, strbuf_cstr(&sb));
    CHECK(ts, ndiags(&fx) == 1 && fx.c.diag.diags[0]->code == DIAG_E0111);
    compiler_free(&fx.c);
    /* 10^5 labels and gotos, flat */
    strbuf_init(&sb, &a);
    strbuf_puts(&sb, "IT'S SHOWTIME\n");
    for (i = 0; i < 100000; i++) strbuf_printf(&sb, "LET'S PARTY l%zu\nSEE YOU AT THE PARTY l%zu\n", i, i);
    strbuf_puts(&sb, "YOU HAVE BEEN TERMINATED\n");
    parse_t2(&fx, strbuf_cstr(&sb));
    CHECK(ts, ndiags(&fx) == 0 && main_len(&fx) == 200000);
    compiler_free(&fx.c);
    /* 10^5 defers in one body */
    strbuf_init(&sb, &a);
    strbuf_puts(&sb, "IT'S SHOWTIME\n");
    for (i = 0; i < 100000; i++) strbuf_puts(&sb, "REMEMBER WHEN I SAID I'D KILL YOU LAST IT'S TURBO TIME n\n");
    strbuf_puts(&sb, "YOU HAVE BEEN TERMINATED\n");
    parse_t2(&fx, strbuf_cstr(&sb));
    CHECK(ts, ndiags(&fx) == 0 && main_len(&fx) == 100000 && main_stmt(&fx, 99999)->kind == STMT_DEFER);
    compiler_free(&fx.c);
    /* 10^5 defer phrases on one line: one E0510, no recursion */
    strbuf_init(&sb, &a);
    strbuf_puts(&sb, "IT'S SHOWTIME\n");
    for (i = 0; i < 100000; i++) strbuf_puts(&sb, "REMEMBER WHEN I SAID I'D KILL YOU LAST ");
    strbuf_puts(&sb, "TALK TO THE HAND 1\nTALK TO THE HAND 2\nYOU HAVE BEEN TERMINATED\n");
    parse_t2(&fx, strbuf_cstr(&sb));
    CHECK(ts, ndiags(&fx) == 1 && fx.c.diag.diags[0]->code == DIAG_E0510 && main_prints(&fx) == 1);
    compiler_free(&fx.c);
    arena_free(&a);
}

/* ---- the phrases in legacy atom lists ---------------------------------------------- */

static void test_resplit(TestState *ts) {
    static const struct {
        const char *line;
        const char *call;
        unsigned col;
    } cases[] = {
        {"DO IT NOW f TRUST ME", "(call legacy resplit (name f) (name TRUST) (name ME))", 13},
        {"DO IT NOW f STAY HERE x", "(call legacy resplit (name f) (name STAY) (name HERE) (name x))", 13},
        {"DO IT NOW f SEE YOU AT THE PARTY",
         "(call legacy resplit (name f) (name SEE) (name YOU) (name AT) (name THE) (name PARTY))", 13},
    };
    size_t i;
    int std;
    for (std = 0; std < 2; std++) {
        for (i = 0; i < sizeof cases / sizeof cases[0]; i++) {
            Fixture fx;
            const char *dump;
            body_parse(&fx, cases[i].line, std ? STD_T1 : STD_T2);
            expect_one(ts, &fx, DIAG_W0001, 2, cases[i].col, cases[i].line);
            dump = ast_text(&fx);
            if (!strstr(dump, cases[i].call)) fprintf(stderr, "%s\n", dump);
            CHECK(ts, strstr(dump, cases[i].call) != NULL);
            compiler_free(&fx.c);
        }
        {
            /* the defer phrase cannot be identifiers: I'D (E0011) */
            Fixture fx;
            body_parse(&fx, "DO IT NOW f REMEMBER WHEN I SAID I'D KILL YOU LAST\nTALK TO THE HAND 1",
                       std ? STD_T1 : STD_T2);
            expect_one(ts, &fx, DIAG_E0011, 2, 34, "defer phrase in an atom list");
            CHECK(ts, main_prints(&fx) == 1);
            compiler_free(&fx.c);
        }
    }
}

/* ---- declaim ------------------------------------------------------------------------- */

/* M8 review: C habits get a hint - `p->x` is one E0403 about `->` with a
 * fix-it to `.`, a call statement `f(1)` is E0101 with a `DO IT NOW` help */
static void test_c_habits(TestState *ts) {
    Fixture fx;
    parse_t2(&fx, "IT'S SHOWTIME\nTALK TO THE HAND p->x\nYOU HAVE BEEN TERMINATED\n");
    expect_one(ts, &fx, DIAG_E0403, 2, 19, "p->x");
    CHECK(ts, diag_mentions(&fx, 0, "`->` is not an ArnoldC operator"));
    CHECK(ts, has_fixit(&fx, 0, "."));
    compiler_free(&fx.c);
    /* `p - >x` with a space is the ordinary E0403 */
    parse_t2(&fx, "IT'S SHOWTIME\nTALK TO THE HAND p - >x\nYOU HAVE BEEN TERMINATED\n");
    expect_one(ts, &fx, DIAG_E0403, 2, 22, "p - >x");
    CHECK(ts, diag_mentions(&fx, 0, "`>` is an infix operator"));
    compiler_free(&fx.c);
    parse_t2(&fx, "IT'S SHOWTIME\nf(1, 2)\nYOU HAVE BEEN TERMINATED\n");
    expect_one(ts, &fx, DIAG_E0101, 2, 1, "f(1, 2)");
    CHECK(ts, diag_mentions(&fx, 0, "to call `f` as a statement, write `DO IT NOW f(...)`"));
    CHECK(ts, has_fixit(&fx, 0, "DO IT NOW "));
    compiler_free(&fx.c);
    /* a bare name with a space before `(` gets no call help */
    parse_t2(&fx, "IT'S SHOWTIME\nf (1)\nYOU HAVE BEEN TERMINATED\n");
    expect_one(ts, &fx, DIAG_E0101, 2, 1, "f (1)");
    CHECK(ts, !diag_mentions(&fx, 0, "DO IT NOW"));
    compiler_free(&fx.c);
}

static void test_declaim_m7(TestState *ts) {
    Fixture fx;
    StrBuf sb;
    const char *out;
    parse_t2(&fx, "TRUST ME PUMPING IRON(i32) == 4, \"int\"\n"
                  "IT'S SHOWTIME\n"
                  "REMEMBER WHEN I SAID I'D KILL YOU LAST TALK TO THE HAND \"bye\"\n"
                  "TRUST ME x\n"
                  "WHAT THE FUCK DID I DO WRONG \"no\"\n"
                  "STAY HERE HEY CHRISTMAS TREE s: i32\n"
                  "LET'S PARTY top\n"
                  "SEE YOU AT THE PARTY top\n"
                  "TWO WEEKS i, &x IN xs\n"
                  "CHILL\n"
                  "YOU HAVE BEEN TERMINATED\n");
    expect_none(ts, &fx, "declaim source");
    strbuf_init(&sb, &fx.c.arena);
    declaim_text(&fx.c, fx.m, &sb);
    out = strbuf_cstr(&sb);
    CHECK(ts, strstr(out, "TRUST ME!\nPUMPING IRON!\ni32!\n") != NULL);
    CHECK(ts, strstr(out, "REMEMBER WHEN I SAID I'D KILL YOU LAST!\nTALK TO THE HAND!\nbye!\n") != NULL);
    CHECK(ts, strstr(out, "TRUST ME!\nx!\n") != NULL);
    CHECK(ts, strstr(out, "WHAT THE FUCK DID I DO WRONG!\nno!\n") != NULL);
    CHECK(ts, strstr(out, "STAY HERE!\nHEY CHRISTMAS TREE s!\ni32!\n") != NULL);
    CHECK(ts, strstr(out, "LET'S PARTY top!\nSEE YOU AT THE PARTY top!\n") != NULL);
    CHECK(ts, strstr(out, "TWO WEEKS!\ni!\nSARAH CONNOR!\nx!\nIN!\nxs!\nCHILL!\n") != NULL);
    if (!strstr(out, "TWO WEEKS!\ni!")) fprintf(stderr, "declaim:\n%s\n", out);
    compiler_free(&fx.c);
}

int main(void) {
    TestState ts = {0, 0};
    test_defer(&ts);
    test_assert(&ts);
    test_panic(&ts);
    test_statics(&ts);
    test_for_in(&ts);
    test_goto_labels(&ts);
    test_t1(&ts);
    test_depth(&ts);
    test_resplit(&ts);
    test_declaim_m7(&ts);
    test_c_habits(&ts);
    printf("test_parse_m7: %d checks, %d failures\n", ts.checks, ts.failures);
    return ts.failures ? 1 : 0;
}
