/* test_parse_m6.c - unit tests for the M6 parser ("I'M A FRIEND OF SARAH
 * CONNOR": modules, C interop, variadics, compile-time ifs; grammar in
 * src/front/parse_expr.h "M6 GRAMMAR" and "M6 PARSER NOTES", parse.c,
 * parse_type.c, parse_expr.c, parse_legacy.c).
 *
 *   - the AST goldens of tests/lang/m6/golden (an import with AS followed by
 *     a variable named AS, an extern variadic printf line, a compile-time if
 *     with nested branches, `q.T{x: 1}` and `I'M A COP YOU IDIOT(q.T, x)`, a
 *     legacy program using the identifiers COME, WITH, AS and c_int);
 *   - imports: the contextual AS (a variable / function named AS works
 *     everywhere), concatenated path strings, AS with a soft keyword, spans;
 *     E0101 / E0107 / E0102 (misspelt `as`, fix-it) / E0605 (in a function,
 *     a record body, an enum body) and the column rule at the top of a body;
 *   - externs: functions (named typed parameters, `...`, no result = void,
 *     GIVE THESE PEOPLE AIR), variables, the opaque record line beside them,
 *     @link lines; E0101 (untyped parameter, anything else after the
 *     phrase, initialiser, header lines after it), E0616, E0126 in a body;
 *   - attribute lines: @export / @export("c") / @link("m") stacking with
 *     @packed / @align; E0618 / E0624 for every misplaced or malformed one,
 *     (M9: @inline / @noreturn, E0133 / E0134; E0199 through M8), the
 *     expression forms;
 *   - variadic compact headers and fn types (E0616 / E0113), legacy headers
 *     never variadic;
 *   - qualified type names `q.T` in every type position, `q.T{...}`
 *     composite literals (the `Name{` rule), `q.name` / `q.Mood.X` members,
 *     casts and type arguments;
 *   - the M6 intrinsics @va_arg(T) @va_rest() @os @arch @debug @flag("N")
 *     @has_flag("N") and their errors;
 *   - E0609 for `DO IT NOW q.f a b` (fix-it), also after GET YOUR ASS TO
 *     MARS, and the parenthesised form unchanged;
 *   - compile-time ifs: every declaration kind in an arm (never in the
 *     module vecs), nesting, Decl.module everywhere, arms and end spans;
 *     E0626 (statements, block statements skipped whole), E0101 (arm after
 *     BULLSHIT), E0104 (stray closer), E0103 (unclosed), E0110 recovery,
 *     inner record / function frames ended by the compile-time if's closer;
 *   - --std=t1: every M6 form is one E0109 and parsing goes on;
 *   - E0199 for later syntax (none left: the M7 forms that were E0199
 *     here parse since M7, test_parse_m7.c; @inline / @noreturn since M9,
 *     test_parse_m9.c);
 *   - depth: 10^4 nested compile-time ifs give one E0111 and no deep
 *     recursion; 10^4 variadic fn result chains parse;
 *   - ast_dump and declaim of every new node.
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

static AstModule *parse_std(Fixture *fx, const char *name, const char *text, LangStd std) {
    Options o;
    options_init(&o);
    o.plain = true;
    o.color = COLOR_NEVER;
    o.error_limit = 0;
    o.std = std;
    compiler_init(&fx->c, &o);
    fx->src = source_add(&fx->c.sources, name, text, strlen(text));
    fx->m = parse_module(&fx->c, fx->src);
    return fx->m;
}

static AstModule *parse_t2(Fixture *fx, const char *text) { return parse_std(fx, "m6.arnoldc", text, STD_T2); }
static AstModule *parse_t1(Fixture *fx, const char *text) { return parse_std(fx, "m6.arnoldc", text, STD_T1); }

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

/* The dump of `TALK TO THE HAND <expr>`'s argument (no diagnostic). */
static const char *expr_of(TestState *ts, Fixture *fx, const char *expr) {
    Arena scratch;
    const char *b;
    static const char prefix[] = "    (print @2:1 ";
    size_t n;
    arena_init(&scratch, 0);
    b = body_of(ts, fx, arena_printf(&scratch, "TALK TO THE HAND %s", expr));
    arena_free(&scratch);
    if (!b || strncmp(b, prefix, sizeof prefix - 1) != 0) return NULL;
    b += sizeof prefix - 1;
    n = strlen(b);
    if (n < 1 || b[n - 1] != ')') return NULL;
    return arena_strndup(&fx->c.arena, b, n - 1);
}

/* The type of `HEY CHRISTMAS TREE x: <type>`, dumped (no diagnostic). */
static const char *type_of(TestState *ts, Fixture *fx, const char *type) {
    Arena scratch;
    const char *b;
    static const char prefix[] = "    (decl @2:1 x ";
    size_t n;
    arena_init(&scratch, 0);
    b = body_of(ts, fx, arena_printf(&scratch, "HEY CHRISTMAS TREE x: %s", type));
    arena_free(&scratch);
    if (!b || strncmp(b, prefix, sizeof prefix - 1) != 0) return NULL;
    b += sizeof prefix - 1;
    n = strlen(b);
    if (n < 1 || b[n - 1] != ')') return NULL;
    return arena_strndup(&fx->c.arena, b, n - 1);
}

/* Does every declaration of m (module vecs and compile-time-if arms, at any
 * depth: an explicit stack) carry Decl.module == m? Counts them. */
static bool all_have_module(const AstModule *m, size_t *count) {
    Decl **stack = NULL;
    Arena a;
    bool ok = true;
    size_t i, j;
    Decl **const vecs[] = {m->decls, m->globals, m->types, m->imports, m->externs, m->comptime_ifs};
    arena_init(&a, 0);
    *count = 0;
    for (i = 0; i < sizeof vecs / sizeof vecs[0]; i++)
        for (j = 0; j < vec_len(vecs[i]); j++) vec_push(&a, stack, vecs[i][j]);
    while (vec_len(stack) > 0) {
        Decl *d = vec_pop(stack);
        (*count)++;
        if (d->module != m) ok = false;
        if (d->kind == DECL_COMPTIME_IF)
            for (i = 0; i < vec_len(d->comptime_if.arms); i++)
                for (j = 0; j < vec_len(d->comptime_if.arms[i].items); j++)
                    vec_push(&a, stack, d->comptime_if.arms[i].items[j]);
    }
    arena_free(&a);
    return ok;
}

/* ---- the M6 AST goldens (also .ast sidecars in tests/lang/m6/golden) -------------------- */

static void test_goldens(TestState *ts) {
    Fixture fx;
    /* an import with AS, then a variable named AS */
    CHECK_STR(ts,
              module_of(ts, &fx,
                        "COME WITH ME IF YOU WANT TO LIVE \"std/libc/stdio\" AS io\n"
                        "\n"
                        "IT'S SHOWTIME\n"
                        "HEY CHRISTMAS TREE AS: c_int YOU SET US UP 42\n"
                        "GET TO THE CHOPPER AS HERE IS MY INVITATION AS GET UP 1\n"
                        "DO IT NOW io.printf(\"AS is %d\\n\", AS)\n"
                        "TALK TO THE HAND AS\n"
                        "YOU HAVE BEEN TERMINATED\n"),
              "(module \"m6.arnoldc\"\n"
              "  (import @1:1 \"std/libc/stdio\" (as io))\n"
              "  (main @3:1\n"
              "    (decl @4:1 AS (type c_int) (int 42))\n"
              "    (assign @5:1 one-line (name AS) (binary add (name AS) (int 1)))\n"
              "    (call-stmt @6:1 (call paren (member (name io) printf) (string \"AS is %d\\n\") (name AS)))\n"
              "    (print @7:1 (name AS))))\n");
    compiler_free(&fx.c);
    /* an extern variadic printf line */
    CHECK_STR(ts,
              module_of(ts, &fx,
                        "I'M A FRIEND OF SARAH CONNOR printf(fmt: *const c_char, ...) GIVE THESE PEOPLE AIR c_int\n"
                        "IT'S SHOWTIME\n"
                        "DO IT NOW printf(\"%d %s\\n\", 42, \"hasta la vista\")\n"
                        "YOU HAVE BEEN TERMINATED\n"),
              "(module \"m6.arnoldc\"\n"
              "  (extern @1:1 printf (params (fmt (ptr (qual const (type c_char)))) ...) (returns (type c_int)))\n"
              "  (main @2:1\n"
              "    (call-stmt @3:1 (call paren (name printf) (string \"%d %s\\n\") (int 42) (string \"hasta la "
              "vista\")))))\n");
    compiler_free(&fx.c);
    /* a compile-time if with nested branches */
    CHECK_STR(ts,
              module_of(ts, &fx,
                        "BECAUSE I'M GOING TO SAY PLEASE @os == \"macos\"\n"
                        "    IT CAN'T BE BARGAINED WITH OS YOU SET US UP 1\n"
                        "    BECAUSE I'M GOING TO SAY PLEASE @arch == \"arm64\"\n"
                        "        IT CAN'T BE BARGAINED WITH CPU YOU SET US UP 1\n"
                        "    BULLSHIT\n"
                        "        IT CAN'T BE BARGAINED WITH CPU YOU SET US UP 2\n"
                        "    YOU HAVE NO RESPECT FOR LOGIC\n"
                        "BULLSHIT BECAUSE I'M GOING TO SAY PLEASE @has_flag(\"LINUX\") KNOCK KNOCK NOT TO BE @debug\n"
                        "    IT CAN'T BE BARGAINED WITH OS YOU SET US UP 2\n"
                        "    IT CAN'T BE BARGAINED WITH CPU YOU SET US UP @flag(\"LINUX\")\n"
                        "BULLSHIT\n"
                        "    IT CAN'T BE BARGAINED WITH OS YOU SET US UP 3\n"
                        "    IT CAN'T BE BARGAINED WITH CPU YOU SET US UP 3\n"
                        "YOU HAVE NO RESPECT FOR LOGIC\n"
                        "IT'S SHOWTIME\n"
                        "TALK TO THE HAND OS, \" \", CPU\n"
                        "YOU HAVE BEEN TERMINATED\n"),
              "(module \"m6.arnoldc\"\n"
              "  (comptime-if @1:1\n"
              "    (arm @1:1 (binary eq (@os) (string \"macos\"))\n"
              "      (const @2:5 OS (int 1))\n"
              "      (comptime-if @3:5\n"
              "        (arm @3:5 (binary eq (@arch) (string \"arm64\"))\n"
              "          (const @4:9 CPU (int 1)))\n"
              "        (else @5:5\n"
              "          (const @6:9 CPU (int 2)))))\n"
              "    (arm @8:1 (binary land (@has_flag (string \"LINUX\")) (unary not (@debug)))\n"
              "      (const @9:5 OS (int 2))\n"
              "      (const @10:5 CPU (@flag (string \"LINUX\"))))\n"
              "    (else @11:1\n"
              "      (const @12:5 OS (int 3))\n"
              "      (const @13:5 CPU (int 3))))\n"
              "  (main @15:1\n"
              "    (print @16:1 (name OS) (string \" \") (name CPU))))\n");
    CHECK(ts, vec_len(fx.m->globals) == 0 && vec_len(fx.m->comptime_ifs) == 1);
    compiler_free(&fx.c);
    /* q.T{x: 1} and I'M A COP YOU IDIOT(q.T, x) */
    CHECK_STR(ts,
              module_of(ts, &fx,
                        "COME WITH ME IF YOU WANT TO LIVE \"geo\"\n"
                        "IT'S SHOWTIME\n"
                        "HEY CHRISTMAS TREE p: geo.Point YOU SET US UP geo.Point{x: 1}\n"
                        "HEY CHRISTMAS TREE q: *geo.Point YOU SET US UP SARAH CONNOR p\n"
                        "TALK TO THE HAND I'M A COP YOU IDIOT(geo.Point, p).x, q.y\n"
                        "TALK TO THE HAND PUMPING IRON(geo.Point), @offset_of(geo.Point, y), geo.Mood.CALM\n"
                        "YOU HAVE BEEN TERMINATED\n"),
              "(module \"m6.arnoldc\"\n"
              "  (import @1:1 \"geo\")\n"
              "  (main @2:1\n"
              "    (decl @3:1 p (type geo.Point) (brace geo.Point (named x (int 1))))\n"
              "    (decl @4:1 q (ptr (type geo.Point)) (unary addr (name p)))\n"
              "    (print @5:1 (member (cast (type geo.Point) (name p)) x) (member (name q) y))\n"
              "    (print @6:1 (sizeof (type geo.Point)) (@offset_of (type geo.Point) y) (member (member (name geo) "
              "Mood) CALM))))\n");
    compiler_free(&fx.c);
    /* a legacy program using the identifiers COME, WITH, AS and c_int, in
     * both dialects */
    {
        static const char legacy[] = "IT'S SHOWTIME\n"
                                     "HEY CHRISTMAS TREE COME\n"
                                     "YOU SET US UP 1\n"
                                     "HEY CHRISTMAS TREE WITH\n"
                                     "YOU SET US UP 2\n"
                                     "HEY CHRISTMAS TREE AS\n"
                                     "YOU SET US UP 3\n"
                                     "HEY CHRISTMAS TREE c_int\n"
                                     "YOU SET US UP 4\n"
                                     "GET TO THE CHOPPER c_int\n"
                                     "HERE IS MY INVITATION COME\n"
                                     "GET UP WITH\n"
                                     "GET UP AS\n"
                                     "ENOUGH TALK\n"
                                     "GET YOUR ASS TO MARS AS\n"
                                     "DO IT NOW ME WITH c_int\n"
                                     "TALK TO THE HAND AS\n"
                                     "YOU HAVE BEEN TERMINATED\n"
                                     "LISTEN TO ME VERY CAREFULLY ME\n"
                                     "I NEED YOUR CLOTHES YOUR BOOTS AND YOUR MOTORCYCLE COME\n"
                                     "I NEED YOUR CLOTHES YOUR BOOTS AND YOUR MOTORCYCLE AS\n"
                                     "GIVE THESE PEOPLE AIR\n"
                                     "I'LL BE BACK COME\n"
                                     "HASTA LA VISTA, BABY\n";
        static const char want[] = "(module \"m6.arnoldc\"\n"
                                   "  (main @1:1\n"
                                   "    (decl @2:1 COME (int 1))\n"
                                   "    (decl @4:1 WITH (int 2))\n"
                                   "    (decl @6:1 AS (int 3))\n"
                                   "    (decl @8:1 c_int (int 4))\n"
                                   "    (assign @10:1 chain (name c_int) (chain (name COME) (add (name WITH)) (add (name "
                                   "AS))))\n"
                                   "    (call-stmt @15:1 (target (name AS)) (call legacy (name ME) (name WITH) (name "
                                   "c_int)))\n"
                                   "    (print @17:1 (name AS)))\n"
                                   "  (func @19:1 ME (params COME AS) (returns) legacy\n"
                                   "    (return @23:1 (name COME))))\n";
        CHECK_STR(ts, module_of(ts, &fx, legacy), want);
        compiler_free(&fx.c);
        parse_t1(&fx, legacy);
        expect_none(ts, &fx, "legacy identifiers under t1");
        CHECK_STR(ts, ast_text(&fx), want);
        compiler_free(&fx.c);
    }
}

/* ---- imports --------------------------------------------------------------------------- */

static void test_imports(TestState *ts) {
    Fixture fx;
    const Decl *d;
    CHECK_STR(ts,
              module_of(ts, &fx,
                        "COME WITH ME IF YOU WANT TO LIVE \"std/libc/\" \"stdio\"\n"
                        "COME WITH ME IF YOU WANT TO LIVE \"net/proto.arnoldc\" AS AS\n"
                        "COME WITH ME IF YOU WANT TO LIVE \"a b/ü\" AS CHILL // a comment\n"
                        "COME WITH ME IF YOU WANT TO LIVE \"x\" SHUT UP another\n"
                        "LISTEN TO ME VERY CAREFULLY AS(AS: i32) GIVE THESE PEOPLE AIR i32\n"
                        "I'LL BE BACK AS GET UP AS.x\n"
                        "HASTA LA VISTA, BABY\n"
                        "IT'S SHOWTIME\n"
                        "YOU HAVE BEEN TERMINATED\n"
                        "COME WITH ME IF YOU WANT TO LIVE \"late\"\n"),
              "(module \"m6.arnoldc\"\n"
              "  (import @1:1 \"std/libc/stdio\")\n"
              "  (import @2:1 \"net/proto.arnoldc\" (as AS))\n"
              "  (import @3:1 \"a b/ü\" (as CHILL))\n"
              "  (import @4:1 \"x\")\n"
              "  (func @5:1 AS (params (AS (type i32))) (returns (type i32)) compact\n"
              "    (return @6:1 (binary add (name AS) (member (name AS) x))))\n"
              "  (main @8:1)\n"
              "  (import @10:1 \"late\"))\n");
    CHECK(ts, vec_len(fx.m->imports) == 5 && vec_len(fx.m->decls) == 2);
    d = vec_len(fx.m->imports) == 5 ? fx.m->imports[1] : NULL;
    CHECK(ts, d && d->kind == DECL_IMPORT && d->module == fx.m);
    if (d) {
        const ImportDecl *im = &d->import_;
        CHECK(ts, span_at(&fx, im->kw_span, 2, 1, 32) && span_at(&fx, im->path_span, 2, 34, 19));
        CHECK(ts, span_at(&fx, im->as_span, 2, 54, 2) && span_at(&fx, im->as_name.span, 2, 57, 2));
        CHECK(ts, span_at(&fx, d->span, 2, 1, 58) && strcmp(im->path, "net/proto.arnoldc") == 0);
        CHECK(ts, im->target == NULL && im->qualifier == NULL && !im->redundant);
    }
    d = vec_len(fx.m->imports) == 5 ? fx.m->imports[0] : NULL;
    CHECK(ts, d && strcmp(d->import_.path, "std/libc/stdio") == 0 && span_at(&fx, d->import_.path_span, 1, 34, 19) &&
                  d->import_.as_name.name == NULL && span_is_none(d->import_.as_span));
    compiler_free(&fx.c);

    /* errors */
    parse_t2(&fx, "COME WITH ME IF YOU WANT TO LIVE\n"             /* 1: E0101 no string */
                  "COME WITH ME IF YOU WANT TO LIVE stdio\n"       /* 2: E0101, fix-it quoting */
                  "COME WITH ME IF YOU WANT TO LIVE \"a\" AS\n"    /* 3: E0107 */
                  "COME WITH ME IF YOU WANT TO LIVE \"b\" AS 5\n"  /* 4: E0107 */
                  "COME WITH ME IF YOU WANT TO LIVE \"c\" as q\n"  /* 5: E0102, fix-it AS */
                  "COME WITH ME IF YOU WANT TO LIVE \"d\" AS q r\n" /* 6: E0102 */
                  "COME WITH ME IF YOU WANT TO LIVE \"e\" 5\n"     /* 7: E0102 */
                  "COME WITH ME IF YOU WANT TO LIVE \"f\" AS GET UP\n" /* 8: E0107 a phrase */
                  "IT'S SHOWTIME\n"
                  "    COME WITH ME IF YOU WANT TO LIVE \"g\"\n"   /* 10: E0605 */
                  "TALK TO THE HAND 1\n"
                  "YOU HAVE BEEN TERMINATED\n"
                  "I'M A CYBERNETIC ORGANISM R\n"
                  "    COME WITH ME IF YOU WANT TO LIVE \"h\"\n"   /* 14: E0605 */
                  "    HEY CHRISTMAS TREE x: i32\n"
                  "LIVING TISSUE OVER A METAL ENDOSKELETON\n"
                  "CRUSH YOUR ENEMIES E\n"
                  "    A\n"
                  "    COME WITH ME IF YOU WANT TO LIVE \"i\"\n"   /* 19: E0605 */
                  "HEAR THE LAMENTATION OF THEIR WOMEN\n"
                  "I'M A CYBERNETIC ORGANISM S\n"
                  "    HEY CHRISTMAS TREE y: i32\n"
                  "COME WITH ME IF YOU WANT TO LIVE \"j\"\n"       /* 23: E0103 (S unclosed), then an import */
                  "LISTEN TO ME VERY CAREFULLY f\n"
                  "COME WITH ME IF YOU WANT TO LIVE \"k\"\n"       /* 25: E0605 (column 1 in a function) */
                  "HASTA LA VISTA, BABY\n");
    EXPECT(ts, &fx, "import errors", {DIAG_E0101, 1, 33}, {DIAG_E0101, 2, 34}, {DIAG_E0107, 3, 40},
           {DIAG_E0107, 4, 41}, {DIAG_E0102, 5, 38}, {DIAG_E0102, 6, 43}, {DIAG_E0102, 7, 38}, {DIAG_E0107, 8, 41},
           {DIAG_E0605, 10, 5}, {DIAG_E0605, 14, 5}, {DIAG_E0605, 19, 5}, {DIAG_E0103, 21, 1}, {DIAG_E0605, 25, 1});
    if (ndiags(&fx) == 13) {
        CHECK(ts, has_fixit(&fx, 1, "\"stdio\""));
        CHECK(ts, has_fixit(&fx, 4, "AS"));
        CHECK(ts, diag_mentions(&fx, 7, "phrase"));
        CHECK(ts, diag_mentions(&fx, 8, "an import inside a function"));
        CHECK(ts, diag_mentions(&fx, 9, "a record body") && diag_mentions(&fx, 10, "an enum body"));
    }
    /* stored: c (with the E0102 on `as`), d, e, j; R / E / S and their
     * members still parse; main's print and f survive */
    CHECK(ts, vec_len(fx.m->imports) == 4 && vec_len(fx.m->types) == 3);
    if (vec_len(fx.m->imports) == 4) CHECK(ts, strcmp(fx.m->imports[3]->import_.path, "j") == 0);
    CHECK(ts, main_len(&fx) == 1 && main_stmt(&fx, 0)->kind == STMT_PRINT && vec_len(fx.m->decls) == 2);
    if (vec_len(fx.m->types) == 3) CHECK(ts, vec_len(fx.m->types[0]->record.fields) == 1);
    compiler_free(&fx.c);
}

/* ---- externs --------------------------------------------------------------------------- */

static void test_externs(TestState *ts) {
    Fixture fx;
    const Decl *d;
    CHECK_STR(ts,
              module_of(ts, &fx,
                        "I'M A FRIEND OF SARAH CONNOR abort()\n"
                        "I'M A FRIEND OF SARAH CONNOR puts(s: *const c_char) GIVE THESE PEOPLE AIR c_int\n"
                        "@link(\"m\")\n"
                        "\n"
                        "// a comment between the attribute and the extern\n"
                        "@link(\"mvec\")\n"
                        "I'M A FRIEND OF SARAH CONNOR hypot(x: f64, y: c_double) GIVE THESE PEOPLE AIR f64\n"
                        "I'M A FRIEND OF SARAH CONNOR fprintf(f: *FILE, fmt: *const c_char,\n"
                        "    ...) GIVE THESE PEOPLE AIR c_int\n"
                        "I'M A FRIEND OF SARAH CONNOR qsort(base: *void, n: c_size, size: c_size, cmp: fn(*const "
                        "void, *const void) c_int)\n"
                        "I'M A FRIEND OF SARAH CONNOR vprintf(fmt: *const c_char, ap: c_va_list) GIVE THESE PEOPLE AIR "
                        "c_int\n"
                        "@link(\"c\")\n"
                        "I'M A FRIEND OF SARAH CONNOR environ: **c_char\n"
                        "I'M A FRIEND OF SARAH CONNOR timezone: const c_long\n"
                        "I'M A FRIEND OF SARAH CONNOR BULLSHIT: c_int\n"
                        "I'M A FRIEND OF SARAH CONNOR I'M A CYBERNETIC ORGANISM FILE\n"
                        "I'M A FRIEND OF SARAH CONNOR bare() GIVE THESE PEOPLE AIR\n"),
              "(module \"m6.arnoldc\"\n"
              "  (extern @1:1 abort (params))\n"
              "  (extern @2:1 puts (params (s (ptr (qual const (type c_char))))) (returns (type c_int)))\n"
              "  (extern @7:1 hypot (link \"m\") (link \"mvec\") (params (x (type f64)) (y (type c_double))) (returns "
              "(type f64)))\n"
              "  (extern @8:1 fprintf (params (f (ptr (type FILE))) (fmt (ptr (qual const (type c_char)))) ...) "
              "(returns (type c_int)))\n"
              "  (extern @10:1 qsort (params (base (ptr (type void))) (n (type c_size)) (size (type c_size)) (cmp (fn "
              "((ptr (qual const (type void))) (ptr (qual const (type void)))) (type c_int)))))\n"
              "  (extern @11:1 vprintf (params (fmt (ptr (qual const (type c_char)))) (ap (type c_va_list))) (returns "
              "(type c_int)))\n"
              "  (extern-var @13:1 environ (link \"c\") (ptr (ptr (type c_char))))\n"
              "  (extern-var @14:1 timezone (qual const (type c_long)))\n"
              "  (extern-var @15:1 BULLSHIT (type c_int))\n"
              "  (opaque struct @16:1 FILE)\n"
              "  (extern @17:1 bare (params) (returns)))\n");
    CHECK(ts, vec_len(fx.m->externs) == 10 && vec_len(fx.m->types) == 1 && vec_len(fx.m->decls) == 0);
    d = vec_len(fx.m->externs) == 10 ? fx.m->externs[3] : NULL;
    CHECK(ts, d && d->kind == DECL_EXTERN_FUNC && d->func.variadic && d->func.header == FUNC_HEADER_COMPACT &&
                  !d->func.legacy_header && vec_len(d->func.params) == 2 && !span_is_none(d->func.ellipsis_span));
    if (d) {
        CHECK(ts, span_at(&fx, d->ext.kw_span, 8, 1, 28) && span_at(&fx, d->func.open_span, 8, 1, 28));
        CHECK(ts, span_at(&fx, d->func.ellipsis_span, 9, 5, 3) && d->func.returns_value);
        CHECK(ts, d->span.lo == d->ext.kw_span.lo && d->span.hi == d->func.returns_span.hi);
        CHECK(ts, d->ext.c_name == NULL && d->ext.canonical == NULL && d->module == fx.m);
        CHECK(ts, vec_len(d->func.body.stmts) == 0);
    }
    d = vec_len(fx.m->externs) == 10 ? fx.m->externs[0] : NULL;
    CHECK(ts, d && !d->func.returns_value && d->func.ret_type == NULL && !d->func.variadic &&
                  span_at(&fx, d->func.params_span, 1, 35, 2));
    d = vec_len(fx.m->externs) == 10 ? fx.m->externs[6] : NULL;
    CHECK(ts, d && d->kind == DECL_EXTERN_VAR && d->var.init == NULL && !d->var.is_const &&
                  vec_len(d->ffi.links) == 1 && span_at(&fx, d->ffi.link_spans[0], 12, 1, 10) &&
                  span_at(&fx, d->span, 13, 1, 46));
    compiler_free(&fx.c);

    /* errors */
    parse_t2(&fx, "I'M A FRIEND OF SARAH CONNOR f(x)\n"                     /* 1: E0101 untyped */
                  "I'M A FRIEND OF SARAH CONNOR g(*const c_char)\n"         /* 2: E0107 no name */
                  "I'M A FRIEND OF SARAH CONNOR h(...)\n"                   /* 3: E0616 */
                  "I'M A FRIEND OF SARAH CONNOR i(a: i32, ..., b: i32)\n"   /* 4: E0616 */
                  "I'M A FRIEND OF SARAH CONNOR j(a: i32, ... b)\n"         /* 5: E0113 */
                  "I'M A FRIEND OF SARAH CONNOR k\n"                        /* 6: E0101 */
                  "I'M A FRIEND OF SARAH CONNOR\n"                          /* 7: E0101 */
                  "I'M A FRIEND OF SARAH CONNOR v: i32 YOU SET US UP 1\n"   /* 8: E0101 init */
                  "I'M A FRIEND OF SARAH CONNOR w: i32\n"
                  "YOU SET US UP 2\n"                                       /* 10: E0101 init */
                  "I'M A FRIEND OF SARAH CONNOR m(a: i32)\n"
                  "GIVE THESE PEOPLE AIR i32\n"                             /* 12: E0101 */
                  "HASTA LA VISTA, BABY\n"                                  /* 13: E0104 */
                  "I'M A FRIEND OF SARAH CONNOR n(a: i32) extra\n"          /* 14: E0102 */
                  "I'M A FRIEND OF SARAH CONNOR o: \n"                      /* 15: E0114 */
                  "I'M A FRIEND OF SARAH CONNOR 5(x: i32)\n"                /* 16: E0101 */
                  "IT'S SHOWTIME\n"
                  "I'M A FRIEND OF SARAH CONNOR p(a: i32)\n"                /* 18: E0126 */
                  "TALK TO THE HAND 1\n"
                  "YOU HAVE BEEN TERMINATED\n");
    EXPECT(ts, &fx, "extern errors", {DIAG_E0101, 1, 32}, {DIAG_E0107, 2, 32}, {DIAG_E0616, 3, 32},
           {DIAG_E0616, 4, 40}, {DIAG_E0113, 5, 44}, {DIAG_E0101, 6, 30}, {DIAG_E0101, 7, 29}, {DIAG_E0101, 8, 37},
           {DIAG_E0101, 10, 1}, {DIAG_E0101, 12, 1}, {DIAG_E0104, 13, 1}, {DIAG_E0102, 14, 40}, {DIAG_E0114, 15, 32},
           {DIAG_E0101, 16, 30}, {DIAG_E0126, 18, 1});
    if (ndiags(&fx) == 15) {
        CHECK(ts, diag_mentions(&fx, 0, "needs a type"));
        CHECK(ts, diag_mentions(&fx, 2, "needs a named parameter") && diag_mentions(&fx, 3, "must be the last"));
        CHECK(ts, diag_mentions(&fx, 7, "defined in C") && diag_mentions(&fx, 8, "cannot have an initialiser"));
        CHECK(ts, diag_mentions(&fx, 9, "goes on its line"));
        CHECK(ts, diag_mentions(&fx, 14, "an extern declaration"));
    }
    /* stored: f (no params), g (its broken parameter list dropped), h, i
     * (the `...` dropped), j, v, w, m, n */
    CHECK(ts, vec_len(fx.m->externs) == 9);
    if (vec_len(fx.m->externs) == 9) {
        CHECK(ts, vec_len(fx.m->externs[0]->func.params) == 0 && vec_len(fx.m->externs[1]->func.params) == 0);
        CHECK(ts, !fx.m->externs[2]->func.variadic && !fx.m->externs[3]->func.variadic &&
                      vec_len(fx.m->externs[3]->func.params) == 2);
        CHECK(ts, fx.m->externs[5]->kind == DECL_EXTERN_VAR && fx.m->externs[6]->kind == DECL_EXTERN_VAR);
    }
    CHECK(ts, main_len(&fx) == 1 && main_stmt(&fx, 0)->kind == STMT_PRINT);
    compiler_free(&fx.c);
}

/* ---- attribute lines ------------------------------------------------------------------- */

static void test_attrs(TestState *ts) {
    Fixture fx;
    CHECK_STR(ts,
              module_of(ts, &fx,
                        "@export\n"
                        "LISTEN TO ME VERY CAREFULLY twice(x: c_int) GIVE THESE PEOPLE AIR c_int\n"
                        "I'LL BE BACK x YOU'RE FIRED 2\n"
                        "HASTA LA VISTA, BABY\n"
                        "@export(\"arnold_\" \"sum\")\n"
                        "LISTEN TO ME VERY CAREFULLY sum\n"
                        "HASTA LA VISTA, BABY\n"
                        "@packed\n"
                        "I'M A CYBERNETIC ORGANISM P\n"
                        "    HEY CHRISTMAS TREE a: u8\n"
                        "LIVING TISSUE OVER A METAL ENDOSKELETON\n"),
              "(module \"m6.arnoldc\"\n"
              "  (func @2:1 twice (export) (params (x (type c_int))) (returns (type c_int)) compact\n"
              "    (return @3:1 (binary mul (name x) (int 2))))\n"
              "  (func @6:1 sum (export \"arnold_sum\") (params) legacy)\n"
              "  (struct @9:1 P packed\n"
              "    (field @10:5 a (type u8))))\n");
    compiler_free(&fx.c);

    parse_t2(&fx, "@export\n"
                  "@align(8)\n"
                  "LISTEN TO ME VERY CAREFULLY f\n"           /* 2: E0127 for @align, @export kept */
                  "HASTA LA VISTA, BABY\n"
                  "@export\n"                                 /* 5: E0618 before main */
                  "IT'S SHOWTIME\n"
                  "@export\n"                                 /* 7: E0618 before a statement */
                  "TALK TO THE HAND 1\n"
                  "@link(\"m\")\n"                            /* 9: E0624 in a body */
                  "HEY CHRISTMAS TREE x: i32\n"
                  "YOU HAVE BEEN TERMINATED\n"
                  "@export\n"                                 /* 12: E0618 before an extern */
                  "I'M A FRIEND OF SARAH CONNOR e(a: i32)\n"
                  "@export\n"                                 /* 14: E0618 before a global */
                  "HEY CHRISTMAS TREE g: i32\n"
                  "@link(\"m\")\n"                            /* 16: E0624 before a function */
                  "LISTEN TO ME VERY CAREFULLY h\n"
                  "HASTA LA VISTA, BABY\n"
                  "@link(\"m\")\n"                            /* 19: E0624 before an opaque record */
                  "I'M A FRIEND OF SARAH CONNOR I'M A CYBERNETIC ORGANISM O\n"
                  "@export\n"                                 /* 21: E0618 twice */
                  "@export(\"k2\")\n"
                  "LISTEN TO ME VERY CAREFULLY k\n"
                  "HASTA LA VISTA, BABY\n"
                  "@export(\"\")\n"                           /* 25: E0618 empty */
                  "@export(name)\n"                           /* 26: E0618 not a string */
                  "@export(\"a\"\n"                           /* 27: E0113 */
                  "@link\n"                                   /* 28: E0624 no library */
                  "@link(\"\")\n"                             /* 29: E0624 empty */
                  "@link(3)\n"                                /* 30: E0624 */
                  "I'M A FRIEND OF SARAH CONNOR l(a: i32)\n"
                  "@export\n"                                 /* 32: E0618 before an import */
                  "COME WITH ME IF YOU WANT TO LIVE \"x\"\n"
                  "@inline\n"                                 /* 34: M9, kept */
                  "@inline\n"                                 /* 35: E0133 twice (M9; E0199 before) */
                  "LISTEN TO ME VERY CAREFULLY n\n"
                  "HASTA LA VISTA, BABY\n"
                  "@export\n"                                 /* 38: E0618 before a compile-time if */
                  "BECAUSE I'M GOING TO SAY PLEASE @debug\n"
                  "YOU HAVE NO RESPECT FOR LOGIC\n"
                  "I'M A CYBERNETIC ORGANISM R\n"
                  "    @export\n"                             /* 42: E0618 in a record body */
                  "    HEY CHRISTMAS TREE a: u8\n"
                  "LIVING TISSUE OVER A METAL ENDOSKELETON\n"
                  "@link(\"m\")\n");                          /* 45: E0624 at EOF */
    EXPECT(ts, &fx, "attribute errors", {DIAG_E0127, 2, 1}, {DIAG_E0618, 5, 1}, {DIAG_E0618, 7, 1},
           {DIAG_E0624, 9, 1}, {DIAG_E0618, 12, 1}, {DIAG_E0618, 14, 1}, {DIAG_E0624, 16, 1}, {DIAG_E0624, 19, 1},
           {DIAG_E0618, 22, 1}, {DIAG_E0618, 25, 9}, {DIAG_E0618, 26, 9}, {DIAG_E0113, 27, 12}, {DIAG_E0624, 28, 1},
           {DIAG_E0624, 29, 7}, {DIAG_E0624, 30, 7}, {DIAG_E0618, 32, 1}, {DIAG_E0133, 35, 1},
           {DIAG_E0618, 38, 1}, {DIAG_E0618, 42, 5}, {DIAG_E0624, 45, 1});
    if (ndiags(&fx) == 20) {
        CHECK(ts, diag_mentions(&fx, 1, "entry point"));
        CHECK(ts, diag_mentions(&fx, 4, "an extern is defined in C"));
        CHECK(ts, diag_mentions(&fx, 8, "written twice") && has_fixit(&fx, 8, ""));
        CHECK(ts, diag_mentions(&fx, 9, "empty"));
        CHECK(ts, diag_mentions(&fx, 16, "written twice") && has_fixit(&fx, 16, ""));
        CHECK(ts, diag_mentions(&fx, 19, "end of file"));
    }
    /* f keeps its @export; k keeps the first @export only; the declarations
     * after rejected attributes are all stored */
    {
        size_t i, nexp = 0;
        for (i = 0; i < vec_len(fx.m->decls); i++) {
            const Decl *d = fx.m->decls[i];
            if (d->ffi.export_) nexp++;
            if (d->kind == DECL_FUNC && d->func.name.name && strcmp(d->func.name.name, "k") == 0)
                CHECK(ts, d->ffi.export_ && d->ffi.export_name == NULL);
            if (d->kind == DECL_FUNC && d->func.name.name && strcmp(d->func.name.name, "h") == 0)
                CHECK(ts, !d->ffi.export_ && vec_len(d->ffi.links) == 0);
            if (d->kind == DECL_FUNC && d->func.name.name && strcmp(d->func.name.name, "n") == 0) /* M9 */
                CHECK(ts, d->ffi.inline_ && !d->ffi.noreturn && !d->ffi.export_);
        }
        CHECK(ts, nexp == 2 && vec_len(fx.m->decls) == 5);
        CHECK(ts, vec_len(fx.m->externs) == 2 && vec_len(fx.m->externs[0]->ffi.links) == 0);
        if (vec_len(fx.m->externs) == 2) CHECK(ts, vec_len(fx.m->externs[1]->ffi.links) == 0);
        CHECK(ts, vec_len(fx.m->globals) == 1 && vec_len(fx.m->imports) == 1 && vec_len(fx.m->types) == 2);
    }
    CHECK(ts, main_len(&fx) == 2);
    compiler_free(&fx.c);

    /* the attributes in expressions */
    parse_t2(&fx, "IT'S SHOWTIME\n"
                  "TALK TO THE HAND @export\n"   /* 2: E0618 */
                  "TALK TO THE HAND @link(\"m\")\n" /* 3: E0624 */
                  "TALK TO THE HAND @noreturn\n" /* 4: E0134 (M9; E0199 before) */
                  "TALK TO THE HAND 1\n"
                  "YOU HAVE BEEN TERMINATED\n");
    EXPECT(ts, &fx, "attributes in expressions", {DIAG_E0618, 2, 18}, {DIAG_E0624, 3, 18}, {DIAG_E0134, 4, 18});
    CHECK(ts, main_len(&fx) == 4);
    compiler_free(&fx.c);
}

/* ---- variadic headers and fn types ------------------------------------------------------ */

static void test_variadics(TestState *ts) {
    Fixture fx;
    const Decl *d;
    CHECK_STR(ts,
              module_of(ts, &fx,
                        "LISTEN TO ME VERY CAREFULLY logf(level: c_int, fmt: *const c_char, ...) GIVE THESE PEOPLE "
                        "AIR c_int\n"
                        "HEY CHRISTMAS TREE n: c_int YOU SET US UP @va_arg(c_int)\n"
                        "DO IT NOW vprintf(fmt, @va_rest())\n"
                        "I'LL BE BACK n\n"
                        "HASTA LA VISTA, BABY\n"
                        "LISTEN TO ME VERY CAREFULLY untyped(a, ...)\n"
                        "HASTA LA VISTA, BABY\n"
                        "IF I'M NOT ME THEN WHO THE HELL AM I Printf: fn(*const c_char, ...) c_int\n"
                        "HEY CHRISTMAS TREE cbs: [2]*fn(i32, ...) fn(u8, ...) void\n"),
              "(module \"m6.arnoldc\"\n"
              "  (func @1:1 logf (params (level (type c_int)) (fmt (ptr (qual const (type c_char)))) ...) (returns "
              "(type c_int)) compact\n"
              "    (decl @2:1 n (type c_int) (@va_arg (type c_int)))\n"
              "    (call-stmt @3:1 (call paren (name vprintf) (name fmt) (@va_rest)))\n"
              "    (return @4:1 (name n)))\n"
              "  (func @6:1 untyped (params a ...) compact)\n"
              "  (typedef @8:1 Printf (fn ((ptr (qual const (type c_char))) ...) (type c_int)))\n"
              "  (global @9:1 cbs (array (int 2) (ptr (fn ((type i32) ...) (fn ((type u8) ...) (type void)))))))\n");
    d = vec_len(fx.m->decls) == 2 ? fx.m->decls[0] : NULL;
    CHECK(ts, d && d->func.variadic && span_at(&fx, d->func.ellipsis_span, 1, 68, 3));
    d = vec_len(fx.m->types) == 1 ? fx.m->types[0] : NULL;
    CHECK(ts, d && d->typedef_.target->kind == TYPEX_FN && d->typedef_.target->fn.variadic &&
                  span_at(&fx, d->typedef_.target->fn.ellipsis_span, 8, 64, 3));
    compiler_free(&fx.c);

    parse_t2(&fx, "LISTEN TO ME VERY CAREFULLY a(...)\n"          /* 1: E0616 */
                  "HASTA LA VISTA, BABY\n"
                  "LISTEN TO ME VERY CAREFULLY b(x: i32, ..., y: i32)\n" /* 3: E0616 */
                  "HASTA LA VISTA, BABY\n"
                  "LISTEN TO ME VERY CAREFULLY c(x: i32 ...)\n"   /* 5: E0113 */
                  "HASTA LA VISTA, BABY\n"
                  "LISTEN TO ME VERY CAREFULLY d\n"
                  "I NEED YOUR CLOTHES YOUR BOOTS AND YOUR MOTORCYCLE ...\n" /* 8: E0107 legacy */
                  "HASTA LA VISTA, BABY\n"
                  "HEY CHRISTMAS TREE e: fn(...) void\n"          /* 10: E0616 */
                  "HEY CHRISTMAS TREE f: fn(i32, ..., u8) void\n" /* 11: E0616 */
                  "HEY CHRISTMAS TREE g: fn(i32, ... u8) void\n"  /* 12: E0113 */
                  "HEY CHRISTMAS TREE h: fn(i32, ...)\n"          /* 13: E0129 */
                  "LISTEN TO ME VERY CAREFULLY i(x: i32, ...\n"   /* 14: E0113 */
                  "HASTA LA VISTA, BABY\n");
    EXPECT(ts, &fx, "variadic errors", {DIAG_E0616, 1, 31}, {DIAG_E0616, 3, 39}, {DIAG_E0113, 5, 38},
           {DIAG_E0107, 8, 52}, {DIAG_E0616, 10, 26}, {DIAG_E0616, 11, 31}, {DIAG_E0113, 12, 35}, {DIAG_E0129, 13, 35},
           {DIAG_E0113, 14, 42});
    if (ndiags(&fx) == 9) {
        CHECK(ts, has_fixit(&fx, 8, ")"));
        CHECK(ts, has_fixit(&fx, 7, " void"));
    }
    /* a is not variadic (`...` dropped), b has x and y; the fn types are
     * still declared */
    CHECK(ts, vec_len(fx.m->decls) == 5 && vec_len(fx.m->globals) == 2);
    if (vec_len(fx.m->decls) == 5) {
        CHECK(ts, !fx.m->decls[0]->func.variadic && vec_len(fx.m->decls[0]->func.params) == 0);
        CHECK(ts, !fx.m->decls[1]->func.variadic && vec_len(fx.m->decls[1]->func.params) == 2);
    }
    if (vec_len(fx.m->globals) == 2) {
        CHECK(ts, !fx.m->globals[0]->var.type->fn.variadic && vec_len(fx.m->globals[0]->var.type->fn.params) == 0);
        CHECK(ts, !fx.m->globals[1]->var.type->fn.variadic && vec_len(fx.m->globals[1]->var.type->fn.params) == 2);
    }
    compiler_free(&fx.c);
}

/* ---- qualified names -------------------------------------------------------------------- */

static void test_qualified(TestState *ts) {
    Fixture fx;
    static const struct {
        const char *type, *dump;
    } types[] = {
        {"q.T", "(type q.T)"},
        {"q . T", "(type q.T)"},
        {"*q.T", "(ptr (type q.T))"},
        {"POINT BLANK q.T", "(ptr POINT_BLANK (type q.T))"},
        {"[4]q.T", "(array (int 4) (type q.T))"},
        {"[]const q.T", "(slice (qual const (type q.T)))"},
        {"fn(q.T, *r.U) q.V", "(fn ((type q.T) (ptr (type r.U))) (type q.V))"},
        {"q.c_int", "(type q.c_int)"},
        {"CHILL.T", "(type CHILL.T)"},
        {"fn.T", "(type fn.T)"},
        {"[q.N]i32", "(array (member (name q) N) (type i32))"},
    };
    size_t i;
    const Expr *e;
    for (i = 0; i < sizeof types / sizeof types[0]; i++) {
        CHECK_STR(ts, type_of(ts, &fx, types[i].type), types[i].dump);
        compiler_free(&fx.c);
    }
    /* TypeExpr fields */
    parse_t2(&fx, "IT'S SHOWTIME\nHEY CHRISTMAS TREE x: geo .Point\nYOU HAVE BEEN TERMINATED\n");
    expect_none(ts, &fx, "q.T spans");
    if (main_len(&fx) == 1) {
        const TypeExpr *t = main_stmt(&fx, 0)->decl.type;
        CHECK(ts, t->kind == TYPEX_NAME && strcmp(t->qualifier.name, "geo") == 0 && strcmp(t->name.name, "Point") == 0);
        CHECK(ts, span_at(&fx, t->span, 2, 23, 10) && span_at(&fx, t->qualifier.span, 2, 23, 3) &&
                  span_at(&fx, t->name.span, 2, 28, 5));
    }
    compiler_free(&fx.c);
    /* every position a type may stand in */
    CHECK_STR(ts,
              module_of(ts, &fx,
                        "CRUSH YOUR ENEMIES E: c.u8x\n"
                        "    A\n"
                        "HEAR THE LAMENTATION OF THEIR WOMEN\n"
                        "IF I'M NOT ME THEN WHO THE HELL AM I T: q.T\n"
                        "I'M A CYBERNETIC ORGANISM R\n"
                        "    HEY CHRISTMAS TREE f: q.T\n"
                        "LIVING TISSUE OVER A METAL ENDOSKELETON\n"
                        "LISTEN TO ME VERY CAREFULLY f(a: q.A) GIVE THESE PEOPLE AIR q.B\n"
                        "HASTA LA VISTA, BABY\n"
                        "LISTEN TO ME VERY CAREFULLY g\n"
                        "I NEED YOUR CLOTHES YOUR BOOTS AND YOUR MOTORCYCLE a: q.A\n"
                        "GIVE THESE PEOPLE AIR q.B\n"
                        "TWO WEEKS i: q.I FROM 0 UNTIL 3\n"
                        "CHILL\n"
                        "HASTA LA VISTA, BABY\n"
                        "I'M A FRIEND OF SARAH CONNOR h(a: *q.T) GIVE THESE PEOPLE AIR q.U\n"),
              "(module \"m6.arnoldc\"\n"
              "  (enum @1:1 E (type c.u8x)\n"
              "    (member @2:5 A))\n"
              "  (typedef @4:1 T (type q.T))\n"
              "  (struct @5:1 R\n"
              "    (field @6:5 f (type q.T)))\n"
              "  (func @8:1 f (params (a (type q.A))) (returns (type q.B)) compact)\n"
              "  (func @10:1 g (params (a (type q.A))) (returns (type q.B)) legacy\n"
              "    (for @13:1 i (type q.I) (from (int 0)) (until (int 3))))\n"
              "  (extern @16:1 h (params (a (ptr (type q.T)))) (returns (type q.U))))\n");
    compiler_free(&fx.c);
    /* expressions: casts, type arguments, composite literals, members */
    CHECK_STR(ts, expr_of(ts, &fx, "I'M A COP YOU IDIOT(q.T, x)"), "(cast (type q.T) (name x))");
    compiler_free(&fx.c);
    CHECK_STR(ts, expr_of(ts, &fx, "I'M A COP YOU IDIOT(\n  *q.T,\n  x)"), "(cast (ptr (type q.T)) (name x))");
    compiler_free(&fx.c);
    CHECK_STR(ts, expr_of(ts, &fx, "PUMPING IRON(q.T) GET UP @align_of([2]q.T) GET UP @offset_of(q.T, a.b)"),
              "(binary add (binary add (sizeof (type q.T)) (@align_of (array (int 2) (type q.T)))) (@offset_of (type q.T) "
              "a.b))");
    compiler_free(&fx.c);
    CHECK_STR(ts, expr_of(ts, &fx, "q.T{1, 2}"), "(brace q.T (int 1) (int 2))");
    compiler_free(&fx.c);
    CHECK_STR(ts, expr_of(ts, &fx, "q.T {x: q.U{}, y: {3}}.x"),
              "(member (brace q.T (named x (brace q.U)) (named y (brace (int 3)))) x)");
    compiler_free(&fx.c);
    CHECK_STR(ts, expr_of(ts, &fx, "q.f(q.K, q.Mood.CALM, q.g(1)[0])"),
              "(call paren (member (name q) f) (member (name q) K) (member (member (name q) Mood) CALM) (index (call paren "
              "(member (name q) g) (int 1)) (int 0)))");
    compiler_free(&fx.c);
    CHECK_STR(ts, expr_of(ts, &fx, "REMEMBER IT FOR YOU WHOLESALE(q.T, 3)"), "(alloc (type q.T) (int 3))");
    compiler_free(&fx.c);
    /* the brace type */
    parse_t2(&fx, "IT'S SHOWTIME\nTALK TO THE HAND geo.Point{x: 1}\nYOU HAVE BEEN TERMINATED\n");
    expect_none(ts, &fx, "q.T{ fields");
    e = main_len(&fx) == 1 ? main_stmt(&fx, 0)->print.args[0] : NULL;
    CHECK(ts, e && e->kind == EXPR_BRACE && e->brace.type && strcmp(e->brace.type->qualifier.name, "geo") == 0 &&
                  strcmp(e->brace.type->name.name, "Point") == 0 && span_at(&fx, e->brace.type->span, 2, 18, 9) &&
                  span_at(&fx, e->span, 2, 18, 15) && e->qualifier.name == NULL);
    compiler_free(&fx.c);
    /* no composite literal: a parenthesised operand, a deeper chain, a `{`
     * on the next line inside brackets */
    parse_t2(&fx, "IT'S SHOWTIME\n"
                  "TALK TO THE HAND (q.T){1}\n"  /* 2: E0102 at `{` */
                  "TALK TO THE HAND a.b.c{1}\n"  /* 3: E0102 */
                  "TALK TO THE HAND f(q.T\n"
                  "{1})\n"                       /* 5: E0113 */
                  "TALK TO THE HAND 1\n"
                  "YOU HAVE BEEN TERMINATED\n");
    EXPECT(ts, &fx, "not composite literals", {DIAG_E0102, 2, 23}, {DIAG_E0102, 3, 23}, {DIAG_E0113, 5, 1});
    compiler_free(&fx.c);
    /* `q.` alone in a type, a line break inside the qualified name */
    parse_t2(&fx, "IT'S SHOWTIME\n"
                  "HEY CHRISTMAS TREE a: q.\n"                 /* 2: E0102 at `.` */
                  "HEY CHRISTMAS TREE b: q.5\n"                /* 3: E0102 */
                  "TALK TO THE HAND I'M A COP YOU IDIOT(q\n"
                  ".T, x)\n"                                   /* 5: E0101 expected `,` */
                  "TALK TO THE HAND 1\n"
                  "YOU HAVE BEEN TERMINATED\n");
    EXPECT(ts, &fx, "broken qualified types", {DIAG_E0102, 2, 24}, {DIAG_E0102, 3, 24}, {DIAG_E0101, 5, 1});
    compiler_free(&fx.c);
}

/* ---- intrinsics ----------------------------------------------------------------------- */

static void test_intrinsics(TestState *ts) {
    Fixture fx;
    const Expr *e;
    static const struct {
        const char *src, *dump;
    } ok[] = {
        {"@va_arg(*const c_char)", "(@va_arg (ptr (qual const (type c_char))))"},
        {"@va_arg(q.T)", "(@va_arg (type q.T))"},
        {"@va_rest()", "(@va_rest)"},
        {"@os", "(@os)"},
        {"@arch == \"arm64\"", "(binary eq (@arch) (string \"arm64\"))"},
        {"NOT TO BE @debug", "(unary not (@debug))"},
        {"@os.len", "(member (@os) len)"},
        {"@flag(\"N\")", "(@flag (string \"N\"))"},
        {"@flag(\"A\" \"B\") GET UP 1", "(binary add (@flag (string \"AB\")) (int 1))"},
        {"@has_flag(\"X\") KNOCK KNOCK @has_flag(\"Y\")", "(binary land (@has_flag (string \"X\")) (@has_flag (string "
                                                         "\"Y\")))"},
        {"IF IT BLEEDS @debug WE CAN KILL IT @os BULLSHIT @arch", "(ternary (@debug) (@os) (@arch))"},
    };
    size_t i;
    for (i = 0; i < sizeof ok / sizeof ok[0]; i++) {
        CHECK_STR(ts, expr_of(ts, &fx, ok[i].src), ok[i].dump);
        compiler_free(&fx.c);
    }
    parse_t2(&fx, "IT'S SHOWTIME\nTALK TO THE HAND @flag(\"NAME\"), @os, @va_arg(i64), @va_rest()\nYOU HAVE BEEN TERMINATED\n");
    expect_none(ts, &fx, "intrinsic fields");
    if (main_len(&fx) == 1 && vec_len(main_stmt(&fx, 0)->print.args) == 4) {
        Expr *const *a = main_stmt(&fx, 0)->print.args;
        e = a[0];
        CHECK(ts, e->kind == EXPR_INTRINSIC && e->intrinsic.which == INTR_FLAG && vec_len(e->intrinsic.args) == 1 &&
                      e->intrinsic.args[0]->kind == EXPR_STRING && e->intrinsic.args[0]->str_lit.len == 4 &&
                      span_at(&fx, e->span, 2, 18, 13) && span_at(&fx, e->intrinsic.name_span, 2, 18, 5) &&
                      strcmp(e->intrinsic.name, "flag") == 0 && e->intrinsic.type_arg == NULL);
        CHECK(ts, a[1]->intrinsic.which == INTR_OS && span_at(&fx, a[1]->span, 2, 33, 3) && !a[1]->intrinsic.args);
        CHECK(ts, a[2]->intrinsic.which == INTR_VA_ARG && a[2]->intrinsic.type_arg != NULL &&
                      span_at(&fx, a[2]->span, 2, 38, 12));
        CHECK(ts, a[3]->intrinsic.which == INTR_VA_REST && span_at(&fx, a[3]->span, 2, 52, 10));
    }
    compiler_free(&fx.c);
    parse_t2(&fx, "IT'S SHOWTIME\n"
                  "TALK TO THE HAND @os()\n"          /* 2: E0101, fix-it */
                  "TALK TO THE HAND @debug(1)\n"      /* 3: E0101 */
                  "TALK TO THE HAND @va_rest(x)\n"    /* 4: E0101 */
                  "TALK TO THE HAND @va_rest\n"       /* 5: E0101 */
                  "TALK TO THE HAND @va_arg()\n"      /* 6: E0114 */
                  "TALK TO THE HAND @va_arg\n"        /* 7: E0101 */
                  "TALK TO THE HAND @flag(NAME)\n"    /* 8: E0101, fix-it */
                  "TALK TO THE HAND @flag(\"a\"\n"    /* 9: E0113 */
                  "TALK TO THE HAND @has_flag\n"      /* 10: E0101 */
                  "TALK TO THE HAND @flag(1)\n"       /* 11: E0101 */
                  "TALK TO THE HAND @flag(\"a\", 1)\n" /* 12: E0113 */
                  "TALK TO THE HAND @frob\n"          /* 13: E0009 */
                  "TALK TO THE HAND 1\n"
                  "YOU HAVE BEEN TERMINATED\n");
    EXPECT(ts, &fx, "M6 intrinsic errors", {DIAG_E0101, 2, 21}, {DIAG_E0101, 3, 24}, {DIAG_E0101, 4, 27},
           {DIAG_E0101, 5, 26}, {DIAG_E0114, 6, 26}, {DIAG_E0101, 7, 25}, {DIAG_E0101, 8, 24}, {DIAG_E0113, 9, 27},
           {DIAG_E0101, 10, 27}, {DIAG_E0101, 11, 24}, {DIAG_E0113, 12, 27}, {DIAG_E0009, 13, 18});
    if (ndiags(&fx) == 12) {
        CHECK(ts, diag_mentions(&fx, 0, "`@os` takes no arguments") && has_fixit(&fx, 0, ""));
        CHECK(ts, has_fixit(&fx, 6, "\"NAME\""));
        CHECK(ts, diag_mentions(&fx, 11, "@has_flag"));
    }
    CHECK(ts, main_len(&fx) == 13);
    compiler_free(&fx.c);
}

/* ---- DO IT NOW q.f a b (E0609) ---------------------------------------------------------- */

static void test_qualified_atom_calls(TestState *ts) {
    Fixture fx;
    CHECK_STR(ts, body_of(ts, &fx, "DO IT NOW q.f(a, 1)\nGET YOUR ASS TO MARS r\nDO IT NOW q.g()"),
              "    (call-stmt @2:1 (call paren (member (name q) f) (name a) (int 1)))\n"
              "    (call-stmt @3:1 (target (name r)) (call paren (member (name q) g)))");
    compiler_free(&fx.c);
    parse_t2(&fx, "IT'S SHOWTIME\n"
                  "DO IT NOW q.f a -1 2.5 @NO PROBLEMO \"s\"\n" /* 2: E0609, fix-it */
                  "DO IT NOW q.f\n"                             /* 3: E0609, fix-it () */
                  "GET YOUR ASS TO MARS r\n"
                  "DO IT NOW q.f x\n"                           /* 5: E0609 */
                  "DO IT NOW q.f GET UP\n"                      /* 6: E0609, no fix-it */
                  "DO IT NOW q.f geo.N x.y.z c\n"               /* 7: E0609, fix-it (qualified atoms glued) */
                  "DO IT NOW q.f.g a\n"                         /* 8: E0101 not a call */
                  "TALK TO THE HAND 1\n"
                  "YOU HAVE BEEN TERMINATED\n");
    EXPECT(ts, &fx, "E0609", {DIAG_E0609, 2, 11}, {DIAG_E0609, 3, 11}, {DIAG_E0609, 5, 11}, {DIAG_E0609, 6, 11},
           {DIAG_E0609, 7, 11}, {DIAG_E0101, 8, 11});
    if (ndiags(&fx) == 6) {
        CHECK(ts, has_fixit(&fx, 0, "(a, -1, 2.5, @NO PROBLEMO, \"s\")"));
        CHECK(ts, diag_mentions(&fx, 0, "cannot call `q.f`"));
        CHECK(ts, has_fixit(&fx, 1, "()") && has_fixit(&fx, 2, "(x)"));
        CHECK(ts, vec_len(fx.c.diag.diags[3]->fixits) == 0);
        CHECK(ts, has_fixit(&fx, 4, "(geo.N, x.y.z, c)"));
    }
    CHECK(ts, main_len(&fx) == 7 && main_stmt(&fx, 6)->kind == STMT_PRINT);
    compiler_free(&fx.c);
    /* --std=t1: the `.` is new syntax (E0109), unchanged */
    parse_t1(&fx, "IT'S SHOWTIME\nDO IT NOW q.f a\nTALK TO THE HAND 1\nYOU HAVE BEEN TERMINATED\n");
    expect_one(ts, &fx, DIAG_E0109, 2, 12, "t1 q.f atoms");
    compiler_free(&fx.c);
}

/* ---- compile-time ifs -------------------------------------------------------------------- */

static void test_comptime_if(TestState *ts) {
    Fixture fx;
    const Decl *ct;
    size_t n;
    static const char src[] =
        "BECAUSE I'M GOING TO SAY PLEASE @os == \"linux\"\n"                      /* 1 */
        "COME WITH ME IF YOU WANT TO LIVE \"linux/sys\" AS sys\n"                 /* 2 */
        "@link(\"rt\")\n"                                                         /* 3 */
        "I'M A FRIEND OF SARAH CONNOR clock_gettime(id: c_int, ts: *void) GIVE THESE PEOPLE AIR c_int\n"
        "I'M A FRIEND OF SARAH CONNOR errno_loc: c_int\n"                         /* 5 */
        "I'M A FRIEND OF SARAH CONNOR I'M A CYBERNETIC ORGANISM timespec\n"      /* 6 */
        "@export\n"                                                               /* 7 */
        "LISTEN TO ME VERY CAREFULLY now() GIVE THESE PEOPLE AIR i64\n"           /* 8 */
        "I'LL BE BACK 0\n"
        "HASTA LA VISTA, BABY\n"                                                  /* 10 */
        "@align(16)\n"
        "HEY CHRISTMAS TREE g: i32\n"                                             /* 12 */
        "IT CAN'T BE BARGAINED WITH K YOU SET US UP 1\n"
        "@packed\n"
        "I'M A CYBERNETIC ORGANISM P\n"                                           /* 15 */
        "    HEY CHRISTMAS TREE a: u8\n"
        "LIVING TISSUE OVER A METAL ENDOSKELETON\n"
        "CRUSH YOUR ENEMIES E\n"                                                  /* 18 */
        "    BULLSHIT\n"
        "HEAR THE LAMENTATION OF THEIR WOMEN\n"
        "IF I'M NOT ME THEN WHO THE HELL AM I Byte: u8\n"                         /* 21 */
        "SHUT UP a comment\n"
        "// another one\n"
        "BULLSHIT\n"                                                              /* 24 */
        "IT'S SHOWTIME\n"
        "BECAUSE I'M GOING TO SAY PLEASE 1\n"
        "TALK TO THE HAND 1\n"
        "BULLSHIT\n"
        "TALK TO THE HAND 2\n"
        "YOU HAVE NO RESPECT FOR LOGIC\n"
        "YOU HAVE BEEN TERMINATED\n"                                              /* 31 */
        "YOU HAVE NO RESPECT FOR LOGIC\n"                                         /* 32 */
        "LISTEN TO ME VERY CAREFULLY outside\n"
        "HASTA LA VISTA, BABY\n";
    parse_t2(&fx, src);
    expect_none(ts, &fx, "every declaration kind in an arm");
    /* only `outside` reaches the module's vecs directly */
    CHECK(ts, vec_len(fx.m->decls) == 1 && vec_len(fx.m->globals) == 0 && vec_len(fx.m->types) == 0 &&
                  vec_len(fx.m->imports) == 0 && vec_len(fx.m->externs) == 0 && vec_len(fx.m->comptime_ifs) == 1);
    ct = vec_len(fx.m->comptime_ifs) == 1 ? fx.m->comptime_ifs[0] : NULL;
    CHECK(ts, ct && ct->kind == DECL_COMPTIME_IF && vec_len(ct->comptime_if.arms) == 2);
    if (ct && vec_len(ct->comptime_if.arms) == 2) {
        const ComptimeArm *a0 = &ct->comptime_if.arms[0], *a1 = &ct->comptime_if.arms[1];
        static const DeclKind kinds[] = {DECL_IMPORT, DECL_EXTERN_FUNC, DECL_EXTERN_VAR, DECL_RECORD, DECL_FUNC,
                                         DECL_VAR,    DECL_VAR,         DECL_RECORD,     DECL_ENUM, DECL_TYPEDEF};
        size_t i;
        CHECK(ts, vec_len(a0->items) == 10 && a0->cond && a0->cond->kind == EXPR_BINARY);
        for (i = 0; i < 10 && i < vec_len(a0->items); i++) CHECK(ts, a0->items[i]->kind == kinds[i]);
        if (vec_len(a0->items) == 10) {
            CHECK(ts, vec_len(a0->items[1]->ffi.links) == 1 && a0->items[4]->ffi.export_);
            CHECK(ts, a0->items[5]->var.attrs.align != NULL && a0->items[7]->record.attrs.packed);
        }
        CHECK(ts, vec_len(a1->items) == 1 && a1->items[0]->kind == DECL_MAIN && a1->cond == NULL);
        CHECK(ts, span_at(&fx, a0->kw_span, 1, 1, 31) && span_at(&fx, a1->kw_span, 24, 1, 8));
        CHECK(ts, span_at(&fx, ct->comptime_if.end_span, 32, 1, 29) && span_at(&fx, ct->span, 1, 1, 46));
        CHECK(ts, ct->comptime_if.taken == -1 && !ct->comptime_if.evaluated);
        /* main's run-time if inside the compile-time if */
        if (vec_len(a1->items) == 1) {
            const Block *b = &a1->items[0]->func.body;
            CHECK(ts, vec_len(b->stmts) == 1 && b->stmts[0]->kind == STMT_IF && b->stmts[0]->if_.has_else);
        }
    }
    CHECK(ts, all_have_module(fx.m, &n) && n == 13);
    compiler_free(&fx.c);

    /* nested, with else-ifs; misspelt BULLSHIT and else-if recovered */
    parse_t2(&fx, "BECAUSE I'M GOING TO SAY PLEASE 1\n"
                  "BECAUSE I'M GOING TO SAY PLEASE 2\n"
                  "IT CAN'T BE BARGAINED WITH A YOU SET US UP 1\n"
                  "BULLSHT\n"                                        /* 4: E0110 */
                  "IT CAN'T BE BARGAINED WITH B YOU SET US UP 2\n"
                  "YOU HAVE NO RESPECT FOR LOGIC\n"
                  "BULLSHIT BECAUSE I'M GOING TO SAY PLEAZE 3\n"     /* 7: E0110 */
                  "IT CAN'T BE BARGAINED WITH C YOU SET US UP 3\n"
                  "BULLSHIT BECAUSE I'M GOING TO SAY PLEASE 4\n"
                  "BULLSHIT\n"
                  "YOU HAVE NO RESPECT FOR LOGICK\n"                 /* 11: E0110 */
                  "IT'S SHOWTIME\n"
                  "YOU HAVE BEEN TERMINATED\n");
    /* (the misspelt else-if is the lexer's E0006 at I'M, with the fix-it) */
    EXPECT(ts, &fx, "compile-time if typos", {DIAG_E0110, 4, 1}, {DIAG_E0006, 7, 19}, {DIAG_E0110, 11, 1});
    ct = vec_len(fx.m->comptime_ifs) == 1 ? fx.m->comptime_ifs[0] : NULL;
    CHECK(ts, ct && vec_len(ct->comptime_if.arms) == 4 && vec_len(fx.m->decls) == 1);
    if (ct && vec_len(ct->comptime_if.arms) == 4) {
        const ComptimeArm *a0 = &ct->comptime_if.arms[0];
        CHECK(ts, vec_len(a0->items) == 1 && a0->items[0]->kind == DECL_COMPTIME_IF &&
                      vec_len(a0->items[0]->comptime_if.arms) == 2);
        CHECK(ts, vec_len(ct->comptime_if.arms[1].items) == 1 && ct->comptime_if.arms[1].cond != NULL);
        CHECK(ts, vec_len(ct->comptime_if.arms[2].items) == 0 && ct->comptime_if.arms[3].cond == NULL);
        CHECK(ts, !span_is_none(ct->comptime_if.end_span));
    }
    compiler_free(&fx.c);

    /* errors */
    parse_t2(&fx, "BECAUSE I'M GOING TO SAY PLEASE @os ==\n"          /* 1: E0112, the block still parsed */
                  "TALK TO THE HAND 1\n"                              /* 2: E0626 */
                  "STICK AROUND x\n"                                  /* 3: E0626, whole loop skipped */
                  "    BECAUSE I'M GOING TO SAY PLEASE y\n"
                  "        HEY CHRISTMAS TREE inner: i32\n"
                  "    YOU HAVE NO RESPECT FOR LOGIC\n"
                  "CHILL\n"
                  "GET TO THE CHOPPER x\n"                            /* 8: E0626, the chain skipped */
                  "HERE IS MY INVITATION 1\n"
                  "GET UP 2\n"
                  "ENOUGH TALK\n"
                  "foo bar\n"                                         /* 12: E0101 */
                  "HASTA LA VISTA, BABY\n"                            /* 13: E0104 */
                  "BULLSHIT\n"
                  "BULLSHIT\n"                                        /* 15: E0101 second */
                  "BULLSHIT BECAUSE I'M GOING TO SAY PLEASE 2\n"      /* 16: E0101 after else */
                  "IT CAN'T BE BARGAINED WITH K YOU SET US UP 1\n"
                  "YOU HAVE NO RESPECT FOR LOGIC\n"
                  "YOU HAVE NO RESPECT FOR LOGIC\n"                   /* 19: E0104 none open */
                  "BECAUSE I'M GOING TO SAY PLEASE 1\n"
                  "I'M A CYBERNETIC ORGANISM R\n"                     /* 21: E0103 (record unclosed) */
                  "    HEY CHRISTMAS TREE a: i32\n"
                  "BULLSHIT\n"
                  "LISTEN TO ME VERY CAREFULLY f\n"                   /* 24: E0103 (function unclosed) */
                  "TALK TO THE HAND 1\n"
                  "YOU HAVE NO RESPECT FOR LOGIC\n"
                  "BECAUSE I'M GOING TO SAY PLEASE 1\n"               /* 27: E0103 (never closed) */
                  "CRUSH YOUR ENEMIES E\n"
                  "    BULLSHIT\n"
                  "HEAR THE LAMENTATION OF THEIR WOMEN\n");
    EXPECT(ts, &fx, "compile-time if errors", {DIAG_E0112, 1, 39}, {DIAG_E0626, 2, 1}, {DIAG_E0626, 3, 1},
           {DIAG_E0626, 8, 1}, {DIAG_E0101, 12, 1}, {DIAG_E0104, 13, 1}, {DIAG_E0101, 15, 1}, {DIAG_E0101, 16, 1},
           {DIAG_E0104, 19, 1}, {DIAG_E0103, 21, 1}, {DIAG_E0103, 24, 1}, {DIAG_E0103, 27, 1});
    if (ndiags(&fx) == 12) {
        CHECK(ts, diag_mentions(&fx, 1, "a statement (`TALK TO THE HAND`) inside a top-level compile-time `if`"));
        CHECK(ts, diag_mentions(&fx, 5, "cannot close the compile-time `if`"));
        CHECK(ts, diag_mentions(&fx, 7, "an else-if after `BULLSHIT`"));
        CHECK(ts, diag_mentions(&fx, 11, "end of file"));
    }
    /* three compile-time ifs; the first has 2 arms (K in the else), the
     * second R and f, the third the enum (with its BULLSHIT member) */
    CHECK(ts, vec_len(fx.m->comptime_ifs) == 3 && vec_len(fx.m->decls) == 0 && vec_len(fx.m->types) == 0);
    if (vec_len(fx.m->comptime_ifs) == 3) {
        const ComptimeIf *c0 = &fx.m->comptime_ifs[0]->comptime_if, *c1 = &fx.m->comptime_ifs[1]->comptime_if,
                         *c2 = &fx.m->comptime_ifs[2]->comptime_if;
        CHECK(ts, vec_len(c0->arms) == 2 && c0->arms[0].cond->kind == EXPR_ERROR && vec_len(c0->arms[0].items) == 0 &&
                      vec_len(c0->arms[1].items) == 1);
        CHECK(ts, vec_len(c1->arms) == 2 && vec_len(c1->arms[0].items) == 1 && vec_len(c1->arms[1].items) == 1);
        CHECK(ts, vec_len(c2->arms) == 1 && vec_len(c2->arms[0].items) == 1 && span_is_none(c2->end_span));
        if (vec_len(c2->arms) == 1 && vec_len(c2->arms[0].items) == 1)
            CHECK(ts, vec_len(c2->arms[0].items[0]->enum_.members) == 1);
    }
    compiler_free(&fx.c);

    /* the dump after comptime.c merged a taken arm (simulated here): the
     * merged declarations are printed once, inside the compile-time if;
     * declarations before, between and after the compile-time ifs stay */
    {
        static const char merged_src[] = "IT CAN'T BE BARGAINED WITH A YOU SET US UP 1\n"
                                         "BECAUSE I'M GOING TO SAY PLEASE 1\n"
                                         "IT CAN'T BE BARGAINED WITH B YOU SET US UP 2\n"
                                         "LISTEN TO ME VERY CAREFULLY f\n"
                                         "HASTA LA VISTA, BABY\n"
                                         "YOU HAVE NO RESPECT FOR LOGIC\n"
                                         "IT CAN'T BE BARGAINED WITH C YOU SET US UP 3\n"
                                         "BECAUSE I'M GOING TO SAY PLEASE 0\n"
                                         "COME WITH ME IF YOU WANT TO LIVE \"x\"\n"
                                         "YOU HAVE NO RESPECT FOR LOGIC\n"
                                         "IT'S SHOWTIME\n"
                                         "YOU HAVE BEEN TERMINATED\n";
        const char *before;
        parse_t2(&fx, merged_src);
        expect_none(ts, &fx, "merge source");
        before = ast_text(&fx);
        if (vec_len(fx.m->comptime_ifs) == 2 && vec_len(fx.m->globals) == 2) {
            const ComptimeArm *arm = &fx.m->comptime_ifs[0]->comptime_if.arms[0];
            const ComptimeArm *arm2 = &fx.m->comptime_ifs[1]->comptime_if.arms[0];
            Decl *a = fx.m->globals[0], *c = fx.m->globals[1];
            /* merged in source order, as comptime.h specifies */
            vec_clear(fx.m->globals);
            vec_push(&fx.c.arena, fx.m->globals, a);
            vec_push(&fx.c.arena, fx.m->globals, arm->items[0]);
            vec_push(&fx.c.arena, fx.m->globals, c);
            {
                Decl *mainf = fx.m->decls[0];
                vec_clear(fx.m->decls);
                vec_push(&fx.c.arena, fx.m->decls, arm->items[1]);
                vec_push(&fx.c.arena, fx.m->decls, mainf);
            }
            vec_push(&fx.c.arena, fx.m->imports, arm2->items[0]);
            CHECK_STR(ts, ast_text(&fx), before);
        } else {
            CHECK(ts, false);
        }
        CHECK(ts, strstr(before, "(const @1:1 A") && strstr(before, "(const @7:1 C") &&
                      strstr(before, "      (const @3:1 B") && strstr(before, "      (import @9:1"));
        compiler_free(&fx.c);
    }

    /* a compile-time if is top-level only: inside a function it is the
     * run-time if, as always */
    CHECK_STR(ts, body_of(ts, &fx, "BECAUSE I'M GOING TO SAY PLEASE @debug\nTALK TO THE HAND 1\nYOU HAVE NO RESPECT FOR LOGIC"),
              "    (if @2:1 (@debug)\n"
              "      (then\n"
              "        (print @3:1 (int 1))))");
    compiler_free(&fx.c);
}

/* ---- --std=t1 ------------------------------------------------------------------------------ */

static void test_t1(TestState *ts) {
    Fixture fx;
    parse_t1(&fx, "COME WITH ME IF YOU WANT TO LIVE \"x\"\n"                          /* 1 */
                  "I'M A FRIEND OF SARAH CONNOR puts(s: *const c_char)\n"             /* 2 */
                  "I'M A FRIEND OF SARAH CONNOR v: c_int\n"                           /* 3 */
                  "@export\n"                                                         /* 4 */
                  "@link(\"m\")\n"                                                    /* 5 */
                  "BECAUSE I'M GOING TO SAY PLEASE 1\n"                               /* 6: skipped whole */
                  "LISTEN TO ME VERY CAREFULLY inside\n"
                  "BECAUSE I'M GOING TO SAY PLEASE x\n"
                  "TALK TO THE HAND 1\n"
                  "YOU HAVE NO RESPECT FOR LOGIC\n"
                  "HASTA LA VISTA, BABY\n"
                  "BULLSHIT\n"
                  "YOU HAVE NO RESPECT FOR LOGIC\n"
                  "IT'S SHOWTIME\n"
                  "COME WITH ME IF YOU WANT TO LIVE \"y\"\n"                          /* 15 */
                  "TALK TO THE HAND @os\n"                                            /* 16 */
                  "DO IT NOW f COME WITH ME IF YOU WANT TO LIVE\n"                    /* 17: W0001 only */
                  "TALK TO THE HAND 1\n"
                  "YOU HAVE BEEN TERMINATED\n"
                  "LISTEN TO ME VERY CAREFULLY f\n"
                  "I NEED YOUR CLOTHES YOUR BOOTS AND YOUR MOTORCYCLE COME\n"
                  "I NEED YOUR CLOTHES YOUR BOOTS AND YOUR MOTORCYCLE WITH\n"
                  "I NEED YOUR CLOTHES YOUR BOOTS AND YOUR MOTORCYCLE ME\n"
                  "I NEED YOUR CLOTHES YOUR BOOTS AND YOUR MOTORCYCLE IF\n"
                  "I NEED YOUR CLOTHES YOUR BOOTS AND YOUR MOTORCYCLE YOU\n"
                  "I NEED YOUR CLOTHES YOUR BOOTS AND YOUR MOTORCYCLE WANT\n"
                  "I NEED YOUR CLOTHES YOUR BOOTS AND YOUR MOTORCYCLE TO\n"
                  "I NEED YOUR CLOTHES YOUR BOOTS AND YOUR MOTORCYCLE LIVE\n"
                  "HASTA LA VISTA, BABY\n");
    EXPECT(ts, &fx, "t1", {DIAG_E0109, 1, 1}, {DIAG_E0109, 2, 1}, {DIAG_E0109, 3, 1}, {DIAG_E0109, 4, 1},
           {DIAG_E0109, 5, 1}, {DIAG_E0109, 6, 1}, {DIAG_E0109, 15, 1}, {DIAG_E0109, 16, 18}, {DIAG_W0001, 17, 13});
    if (ndiags(&fx) == 9) {
        CHECK(ts, diag_mentions(&fx, 0, "an import") && diag_mentions(&fx, 1, "an extern declaration"));
        CHECK(ts, diag_mentions(&fx, 2, "an extern declaration") && diag_mentions(&fx, 3, "`@export`"));
        CHECK(ts, diag_mentions(&fx, 4, "`@link`") && diag_mentions(&fx, 5, "compile-time"));
    }
    /* main (its print and the legacy call) and f with 8 parameters; the
     * compile-time if's function was skipped with it */
    CHECK(ts, vec_len(fx.m->decls) == 2 && main_len(&fx) == 3 && vec_len(fx.m->comptime_ifs) == 0 &&
                  vec_len(fx.m->imports) == 0 && vec_len(fx.m->externs) == 0);
    if (vec_len(fx.m->decls) == 2) CHECK(ts, vec_len(fx.m->decls[1]->func.params) == 8);
    if (main_len(&fx) == 3) {
        const Expr *call = main_stmt(&fx, 1)->call.call;
        CHECK(ts, call->kind == EXPR_CALL && call->call.resplit && vec_len(call->call.args) == 8);
    }
    compiler_free(&fx.c);
}

/* ---- syntax of later milestones (E0199) ------------------------------------------------------ */

static void test_later(TestState *ts) {
    static const struct {
        const char *src;
        unsigned line, col; /* line 0: no diagnostic (M7 parses it) */
        const char *mention;
    } cases[] = {
        /* the M6 E0199 cases of M7 syntax now parse cleanly (M7) */
        {"IT'S SHOWTIME\nREMEMBER WHEN I SAID I'D KILL YOU LAST TALK TO THE HAND 2\nTALK TO THE HAND \"a\"\nYOU HAVE BEEN "
         "TERMINATED\n",
         0, 0, NULL},
        {"IT'S SHOWTIME\nTRUST ME 1 == 1, \"maths\"\nTALK TO THE HAND \"a\"\nYOU HAVE BEEN TERMINATED\n", 0, 0, NULL},
        {"TRUST ME PUMPING IRON(i32) == 4\nIT'S SHOWTIME\nTALK TO THE HAND \"a\"\nYOU HAVE BEEN TERMINATED\n", 0, 0, NULL},
        {"IT'S SHOWTIME\nSTAY HERE HEY CHRISTMAS TREE calls: i32\nTALK TO THE HAND \"a\"\nYOU HAVE BEEN TERMINATED\n", 0, 0,
         NULL},
        {"IT'S SHOWTIME\nSEE  YOU AT THE PARTY top\nTALK TO THE HAND \"a\"\nYOU HAVE BEEN TERMINATED\n", 0, 0, NULL},
        {"IT'S SHOWTIME\nTWO WEEKS x IN xs\nCHILL\nTALK TO THE HAND \"a\"\nYOU HAVE BEEN TERMINATED\n", 0, 0, NULL},
        {"IT'S SHOWTIME\nLET'S PARTY here\nTALK TO THE HAND \"a\"\nYOU HAVE BEEN TERMINATED\n", 0, 0, NULL},
        {"IT'S SHOWTIME\nWHAT THE FUCK DID I DO WRONG \"x\"\nTALK TO THE HAND \"a\"\nYOU HAVE BEEN TERMINATED\n", 0, 0,
         NULL},
        /* the M6 E0199 attribute lines @inline / @noreturn parse since M9 */
        {"@inline\nLISTEN TO ME VERY CAREFULLY f\nTALK TO THE HAND \"a\"\nHASTA LA VISTA, BABY\n", 0, 0, NULL},
        {"@noreturn\nLISTEN TO ME VERY CAREFULLY f\nTALK TO THE HAND \"a\"\nHASTA LA VISTA, BABY\n", 0, 0, NULL},
        /* in a compile-time if: a static assertion of the arm (M7), no E0626 */
        {"BECAUSE I'M GOING TO SAY PLEASE 1\nTRUST ME 1\nYOU HAVE NO RESPECT FOR LOGIC\nIT'S SHOWTIME\nTALK TO THE HAND "
         "\"a\"\nYOU HAVE BEEN TERMINATED\n",
         0, 0, NULL},
    };
    size_t i;
    for (i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        Fixture fx;
        size_t k, nprint = 0;
        parse_t2(&fx, cases[i].src);
        if (cases[i].line == 0) {
            if (ndiags(&fx) != 0) fprintf(stderr, "%s\n%s\n", cases[i].src, all_diags(&fx));
            CHECK(ts, ndiags(&fx) == 0);
        } else {
            expect_one(ts, &fx, DIAG_E0199, cases[i].line, cases[i].col, cases[i].src);
            CHECK(ts, diag_mentions(&fx, 0, cases[i].mention));
        }
        for (k = 0; k < vec_len(fx.m->decls); k++) {
            const Block *b = &fx.m->decls[k]->func.body;
            size_t j;
            for (j = 0; j < vec_len(b->stmts); j++)
                if (b->stmts[j]->kind == STMT_PRINT) nprint++;
        }
        CHECK(ts, nprint == 1);
        compiler_free(&fx.c);
    }
    /* M7 contract: the phrases lex in both dialects; under --std=t1 each
     * statement is E0109 (1.x saw a line of identifiers: E0101 before M7) */
    {
        Fixture fx;
        parse_t1(&fx, "IT'S SHOWTIME\nTRUST ME\nTALK TO THE HAND 1\nYOU HAVE BEEN TERMINATED\n");
        expect_one(ts, &fx, DIAG_E0109, 2, 1, "t1 TRUST ME");
        compiler_free(&fx.c);
    }
    /* M7 contract (keywords.def "M7 PHRASES"): a variable named STAY keeps
     * working in the one-line assignment although STAY HERE is a phrase */
    {
        Fixture fx;
        parse_t2(&fx, "IT'S SHOWTIME\nHEY CHRISTMAS TREE STAY\nGET TO THE CHOPPER STAY HERE IS MY INVITATION 5\n"
                      "YOU HAVE BEEN TERMINATED\n");
        CHECK(ts, ndiags(&fx) == 0);
        if (main_len(&fx) == 2) {
            const Stmt *a = main_stmt(&fx, 1);
            CHECK(ts, a->kind == STMT_ASSIGN && a->assign.form == ASSIGN_ONE_LINE &&
                          a->assign.target->kind == EXPR_NAME && strcmp(a->assign.target->name.name, "STAY") == 0);
        } else {
            CHECK(ts, main_len(&fx) == 2);
        }
        compiler_free(&fx.c);
    }
}

/* ---- depth ----------------------------------------------------------------------------- */

static void test_depth(TestState *ts) {
    Fixture fx;
    StrBuf sb;
    Arena a;
    size_t i, depth;
    const Decl *d;
    /* 10^4 nested compile-time ifs: one E0111, the rest skipped
     * iteratively, the closers of the outer 1000 still match */
    arena_init(&a, 0);
    strbuf_init(&sb, &a);
    for (i = 0; i < 10000; i++) strbuf_puts(&sb, "BECAUSE I'M GOING TO SAY PLEASE 1\n");
    strbuf_puts(&sb, "IT CAN'T BE BARGAINED WITH K YOU SET US UP 1\n");
    for (i = 0; i < 10000; i++) strbuf_puts(&sb, "YOU HAVE NO RESPECT FOR LOGIC\n");
    strbuf_puts(&sb, "IT'S SHOWTIME\nTALK TO THE HAND 1\nYOU HAVE BEEN TERMINATED\n");
    parse_t2(&fx, strbuf_cstr(&sb));
    CHECK(ts, ndiags(&fx) == 1 && fx.c.diag.diags[0]->code == DIAG_E0111);
    CHECK(ts, main_len(&fx) == 1 && vec_len(fx.m->comptime_ifs) == 1);
    depth = 0;
    d = vec_len(fx.m->comptime_ifs) == 1 ? fx.m->comptime_ifs[0] : NULL;
    while (d && d->kind == DECL_COMPTIME_IF) {
        depth++;
        CHECK(ts, !span_is_none(d->comptime_if.end_span) || depth > 1000);
        d = vec_len(d->comptime_if.arms[0].items) == 1 ? d->comptime_if.arms[0].items[0] : NULL;
    }
    CHECK(ts, depth == 1000);
    /* the dump recurses only that deep */
    CHECK(ts, strstr(ast_text(&fx), "(comptime-if @1000:1") != NULL);
    compiler_free(&fx.c);
    arena_free(&a);
    /* 10^4 compile-time ifs in a row (siblings, not nested): no error */
    arena_init(&a, 0);
    strbuf_init(&sb, &a);
    for (i = 0; i < 10000; i++)
        strbuf_puts(&sb, "BECAUSE I'M GOING TO SAY PLEASE 1\nCOME WITH ME IF YOU WANT TO LIVE \"m\"\nYOU HAVE NO RESPECT FOR "
                         "LOGIC\n");
    parse_t2(&fx, strbuf_cstr(&sb));
    expect_none(ts, &fx, "10^4 sibling compile-time ifs");
    CHECK(ts, vec_len(fx.m->comptime_ifs) == 10000);
    compiler_free(&fx.c);
    arena_free(&a);
    /* 10^4-long variadic fn result chains are loops */
    arena_init(&a, 0);
    strbuf_init(&sb, &a);
    strbuf_puts(&sb, "IF I'M NOT ME THEN WHO THE HELL AM I T: ");
    for (i = 0; i < 10000; i++) strbuf_puts(&sb, "fn(i32, ...) ");
    strbuf_puts(&sb, "q.T\n");
    parse_t2(&fx, strbuf_cstr(&sb));
    expect_none(ts, &fx, "10^4 variadic fn results");
    compiler_free(&fx.c);
    arena_free(&a);
    /* a 10^4-deep variadic parameter nest: one E0111 */
    arena_init(&a, 0);
    strbuf_init(&sb, &a);
    strbuf_puts(&sb, "IF I'M NOT ME THEN WHO THE HELL AM I T: ");
    for (i = 0; i < 10000; i++) strbuf_puts(&sb, "fn(");
    strbuf_puts(&sb, "i32");
    for (i = 0; i < 10000; i++) strbuf_puts(&sb, ", ...) void");
    strbuf_puts(&sb, "\n");
    parse_t2(&fx, strbuf_cstr(&sb));
    CHECK(ts, ndiags(&fx) == 1 && fx.c.diag.diags[0]->code == DIAG_E0111);
    compiler_free(&fx.c);
    arena_free(&a);
}

/* ---- declaim ------------------------------------------------------------------------------- */

static void test_declaim_m6(TestState *ts) {
    Fixture fx;
    StrBuf sb;
    const char *out;
    parse_t2(&fx, "COME WITH ME IF YOU WANT TO LIVE \"std/libc/stdio\" AS io\n"
                  "@link(\"m\")\n"
                  "I'M A FRIEND OF SARAH CONNOR printf(fmt: *const c_char, ...) GIVE THESE PEOPLE AIR c_int\n"
                  "I'M A FRIEND OF SARAH CONNOR errno: c_int\n"
                  "BECAUSE I'M GOING TO SAY PLEASE @os == \"macos\"\n"
                  "IT CAN'T BE BARGAINED WITH K YOU SET US UP @flag(\"K\")\n"
                  "BULLSHIT\n"
                  "IT CAN'T BE BARGAINED WITH K YOU SET US UP 2\n"
                  "YOU HAVE NO RESPECT FOR LOGIC\n"
                  "@export(\"c_f\")\n"
                  "LISTEN TO ME VERY CAREFULLY f(a: io.T, ...)\n"
                  "TALK TO THE HAND @va_arg(i64), @has_flag(\"X\"), @arch, @debug\n"
                  "HASTA LA VISTA, BABY\n");
    expect_none(ts, &fx, "declaim source");
    strbuf_init(&sb, &fx.c.arena);
    declaim_text(&fx.c, fx.m, &sb);
    out = strbuf_cstr(&sb);
    CHECK(ts, strncmp(out, "COME WITH ME IF YOU WANT TO LIVE!\nstd/libc/stdio!\nAS io!\n", 56) == 0);
    CHECK(ts, strstr(out, "LINK m!\nI'M A FRIEND OF SARAH CONNOR printf!\n"
                          "I NEED YOUR CLOTHES YOUR BOOTS AND YOUR MOTORCYCLE fmt!\nPOINT BLANK!\nEVERYTHING FREEZES!\n"
                          "c_char!\nAND THE REST!\nGIVE THESE PEOPLE AIR!\nc_int!\n") != NULL);
    CHECK(ts, strstr(out, "I'M A FRIEND OF SARAH CONNOR errno!\nc_int!\n") != NULL);
    CHECK(ts, strstr(out, "BECAUSE I'M GOING TO SAY PLEASE!\nOS!\nYOU ARE NOT YOU YOU ARE ME!\nmacos!\n"
                          "IT CAN'T BE BARGAINED WITH K!\nYOU SET US UP!\nFLAG!\nK!\nBULLSHIT!\nIT CAN'T BE BARGAINED WITH K!\nYOU SET US UP!\n2!\n"
                          "YOU HAVE NO RESPECT FOR LOGIC!\n") != NULL);
    CHECK(ts, strstr(out, "EXPORT!\nc_f!\nLISTEN TO ME VERY CAREFULLY f!\n"
                          "I NEED YOUR CLOTHES YOUR BOOTS AND YOUR MOTORCYCLE a!\nio!\nT!\nAND THE REST!\n") != NULL);
    CHECK(ts, strstr(out, "VA ARG!\ni64!\nHAS FLAG!\nX!\nARCH!\nDEBUG!\n") != NULL);
    compiler_free(&fx.c);
}

int main(void) {
    TestState ts = {0, 0};
    test_goldens(&ts);
    test_imports(&ts);
    test_externs(&ts);
    test_attrs(&ts);
    test_variadics(&ts);
    test_qualified(&ts);
    test_intrinsics(&ts);
    test_qualified_atom_calls(&ts);
    test_comptime_if(&ts);
    test_t1(&ts);
    test_later(&ts);
    test_depth(&ts);
    test_declaim_m6(&ts);
    printf("test_parse_m6: %d checks, %d failures\n", ts.checks, ts.failures);
    return ts.failures ? 1 : 0;
}
