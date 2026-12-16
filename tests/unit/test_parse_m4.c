/* test_parse_m4.c - unit tests for the M4 parser ("POINT BLANK": pointers,
 * arrays, slices, strings, heap; grammar in src/front/parse_expr.h "M4
 * GRAMMAR", parse_type.c, parse_expr.c, parse.c, parse_legacy.c).
 *
 *   - every type form and alias as an AST golden (`*T` / POINT BLANK T,
 *     `[N]T` / PHASED PLASMA RIFLE IN THE N WATT RANGE T, `[]T`, str,
 *     `const` / `volatile` / EVERYTHING FREEZES runs, nesting in any order),
 *     their spans, op_spans, aliases and close spans, and the type errors
 *     (E0101 repeated qualifier, E0114, E0122, E0199 for M5+ types, phrase
 *     typos); variables named const / volatile still work;
 *   - every expression form in both spellings: prefix & / SARAH CONNOR and
 *     * / OPEN YOUR MIND, index, the four slice forms, members, brace
 *     literals, @PLAIN ZERO, PUMPING IRON, REMEMBER IT FOR YOU WHOLESALE;
 *     precedence of prefix & * against postfix and binary operators (`*p[i]`
 *     is *(p[i]), `&a[i]` is &(a[i]), `-*p`, `*p + 1`, `a[i] * b`, `&` as
 *     bitwise and vs address-of); their spans and errors;
 *   - the lvalue grammar for every target slot (GET TO THE CHOPPER in all
 *     three forms, IT'S TURBO TIME, HE'LL LIVE, ONE MORE REP, GET YOUR ASS
 *     TO MARS, YOU'VE JUST BEEN ERASED): a following operator is never
 *     swallowed, E0120 / E0107, messages and fix-its quoting the target;
 *   - main's argument line in either order, repeated or misplaced (E0101);
 *   - operator guidance with the new prefix operators (E0403, E0408, W0413);
 *   - legacy forms keep their meaning (atom lists, @PLAIN ZERO atoms, the
 *     TWO WEEKS header words before `[` / `.`), --std=t1 E0109 for the M4
 *     statements and main's argument line;
 *   - depth bounds: 10^4-deep types parse (no recursion), 10^4-deep prefix,
 *     postfix, brace and lvalue chains give one E0111 and no crash;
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

static AstModule *parse_opts(Fixture *fx, const char *text, size_t len, LangStd std, bool symbols) {
    Options o;
    options_init(&o);
    o.plain = true;
    o.color = COLOR_NEVER;
    o.error_limit = 0;
    o.std = std;
    compiler_init(&fx->c, &o);
    if (symbols) diag_set_enabled(&fx->c.diag, DIAG_W0413, true);
    fx->src = source_add(&fx->c.sources, "m4.arnoldc", text, len);
    fx->m = parse_module(&fx->c, fx->src);
    return fx->m;
}

static AstModule *parse_t2(Fixture *fx, const char *text) { return parse_opts(fx, text, strlen(text), STD_T2, false); }
static AstModule *parse_t1(Fixture *fx, const char *text) { return parse_opts(fx, text, strlen(text), STD_T1, false); }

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

/* Does diagnostic i mention `needle` in its message, labels or notes? */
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

static const char *ast_text(Fixture *fx) {
    StrBuf sb;
    strbuf_init(&sb, &fx->c.arena);
    ast_dump(fx->m, &sb);
    return strbuf_cstr(&sb);
}

static const FuncDecl *main_func(const Fixture *fx) {
    if (vec_len(fx->m->decls) == 0 || fx->m->decls[0]->kind != DECL_MAIN) return NULL;
    return &fx->m->decls[0]->func;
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

/* The dump of main's body between "(main @1:1\n" and the final "))\n":
 * one line per statement, each indented by four spaces. */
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

/* The dump of `TALK TO THE HAND <expr>`'s argument (no diagnostic expected
 * unless `allow_diags`). */
static const char *expr_of(TestState *ts, Fixture *fx, const char *expr) {
    Arena scratch;
    const char *src, *b;
    static const char prefix[] = "    (print @2:1 ";
    size_t n;
    arena_init(&scratch, 0);
    src = in_main(&scratch, arena_printf(&scratch, "TALK TO THE HAND %s", expr));
    parse_t2(fx, src);
    arena_free(&scratch);
    if (ndiags(fx) != 0) fprintf(stderr, "`%s`:\n%s\n", expr, all_diags(fx));
    CHECK(ts, ndiags(fx) == 0);
    b = body_dump(fx);
    if (!b || strncmp(b, prefix, sizeof prefix - 1) != 0) return NULL;
    b += sizeof prefix - 1;
    n = strlen(b);
    if (n < 1 || b[n - 1] != ')') return NULL;
    return arena_strndup(&fx->c.arena, b, n - 1);
}

/* The type of `HEY CHRISTMAS TREE x: <type>`, dumped. */
static const char *type_of(TestState *ts, Fixture *fx, const char *type) {
    Arena scratch;
    const char *src, *b;
    static const char prefix[] = "    (decl @2:1 x ";
    size_t n;
    arena_init(&scratch, 0);
    src = in_main(&scratch, arena_printf(&scratch, "HEY CHRISTMAS TREE x: %s", type));
    parse_t2(fx, src);
    arena_free(&scratch);
    if (ndiags(fx) != 0) fprintf(stderr, "`%s`:\n%s\n", type, all_diags(fx));
    CHECK(ts, ndiags(fx) == 0);
    b = body_dump(fx);
    if (!b || strncmp(b, prefix, sizeof prefix - 1) != 0) return NULL;
    b += sizeof prefix - 1;
    n = strlen(b);
    if (n < 1 || b[n - 1] != ')') return NULL;
    return arena_strndup(&fx->c.arena, b, n - 1);
}

/* ---- types ------------------------------------------------------------------------- */

static void test_type_forms(TestState *ts) {
    static const struct {
        const char *src, *want;
    } cases[] = {
        {"*i32", "(ptr (type i32))"},
        {"POINT BLANK i32", "(ptr POINT_BLANK (type i32))"},
        {"POINT BLANK THERE IS NO BATHROOM", "(ptr POINT_BLANK (type void))"},
        {"*void", "(ptr (type void))"},
        {"**u8", "(ptr (ptr (type u8)))"},
        {"* * u8", "(ptr (ptr (type u8)))"},
        {"POINT BLANK *BIG MISTAKE", "(ptr POINT_BLANK (ptr (type i64 BIG_MISTAKE)))"},
        {"[4]i32", "(array (int 4) (type i32))"},
        {"[ 4 ] i32", "(array (int 4) (type i32))"},
        {"[N GET UP 1]u8", "(array (binary add (name N) (int 1)) (type u8))"},
        {"[PUMPING IRON(i64) * 2]u8", "(array (binary mul (sizeof (type i64)) (int 2)) (type u8))"},
        {"PHASED PLASMA RIFLE IN THE 3 WATT RANGE i32", "(array PHASED_PLASMA_RIFLE_IN_THE (int 3) (type i32))"},
        {"PHASED PLASMA RIFLE IN THE N YOU'RE FIRED 2 WATT RANGE TRUE LIES",
         "(array PHASED_PLASMA_RIFLE_IN_THE (binary mul (name N) (int 2)) (type bool TRUE_LIES))"},
        {"[2][3]i32", "(array (int 2) (array (int 3) (type i32)))"},
        {"[]i32", "(slice (type i32))"},
        {"[ ]i32", "(slice (type i32))"},
        {"[][]u8", "(slice (slice (type u8)))"},
        {"str", "(type str)"},
        {"[]str", "(slice (type str))"},
        {"*str", "(ptr (type str))"},
        {"const i32", "(qual const (type i32))"},
        {"volatile u32", "(qual volatile (type u32))"},
        {"const volatile u32", "(qual const volatile (type u32))"},
        {"volatile const u32", "(qual const volatile (type u32))"},
        {"EVERYTHING FREEZES i32", "(qual const EVERYTHING_FREEZES (type i32))"},
        {"EVERYTHING FREEZES volatile i32", "(qual const volatile EVERYTHING_FREEZES (type i32))"},
        {"*const u8", "(ptr (qual const (type u8)))"},
        {"POINT BLANK EVERYTHING FREEZES u8", "(ptr POINT_BLANK (qual const EVERYTHING_FREEZES (type u8)))"},
        {"*volatile u32", "(ptr (qual volatile (type u32)))"},
        {"const *i32", "(qual const (ptr (type i32)))"},
        {"*const *const i32", "(ptr (qual const (ptr (qual const (type i32)))))"},
        {"[]const u8", "(slice (qual const (type u8)))"},
        {"[2]*[]*[3]str",
         "(array (int 2) (ptr (slice (ptr (array (int 3) (type str))))))"},
        {"const *volatile [2]*void", "(qual const (ptr (qual volatile (array (int 2) (ptr (type void))))))"},
        {"PHASED PLASMA RIFLE IN THE 2 WATT RANGE POINT BLANK []PHASED PLASMA RIFLE IN THE 1 WATT RANGE u8",
         "(array PHASED_PLASMA_RIFLE_IN_THE (int 2) (ptr POINT_BLANK (slice (array PHASED_PLASMA_RIFLE_IN_THE (int 1) "
         "(type u8)))))"},
        /* a size that is itself bracketed / parenthesised */
        {"[(2)]i32", "(array (paren (int 2)) (type i32))"},
        {"[a[0]]i32", "(array (index (name a) (int 0)) (type i32))"},
        /* a user type name (sema: E0305 until M5) */
        {"*Thing", "(ptr (type Thing))"},
    };
    size_t i;
    for (i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        Fixture fx;
        const char *got = type_of(ts, &fx, cases[i].src);
        if (!got || strcmp(got, cases[i].want) != 0)
            fprintf(stderr, "type `%s`: got %s, want %s\n", cases[i].src, got ? got : "(none)", cases[i].want);
        CHECK(ts, got && strcmp(got, cases[i].want) == 0);
        compiler_free(&fx.c);
    }
}

static void test_type_spans(TestState *ts) {
    Fixture fx;
    const Stmt *s;
    const TypeExpr *t;
    /*            1         2         3         4         5         6
     *   123456789012345678901234567890123456789012345678901234567890 */
    parse_t2(&fx, "IT'S SHOWTIME\n"
                  "HEY CHRISTMAS TREE a: *const [ 3 ]i32\n"
                  "HEY CHRISTMAS TREE b: PHASED PLASMA RIFLE IN THE 3 WATT RANGE POINT BLANK u8\n"
                  "HEY CHRISTMAS TREE c: EVERYTHING FREEZES volatile []BIG MISTAKE\n"
                  "YOU HAVE BEEN TERMINATED\n");
    expect_none(ts, &fx, "type spans");
    s = main_stmt(&fx, 0);
    t = s ? s->decl.type : NULL;
    CHECK(ts, t && t->kind == TYPEX_PTR && t->alias == TK_NONE);
    if (t && t->kind == TYPEX_PTR) {
        CHECK(ts, span_at(&fx, t->op_span, 2, 23, 1));
        CHECK(ts, span_at(&fx, t->span, 2, 23, 15));
        t = t->ptr.pointee;
        CHECK(ts, t->kind == TYPEX_QUAL && t->qual.quals == TQ_CONST);
        CHECK(ts, span_at(&fx, t->op_span, 2, 24, 5));
        CHECK(ts, span_at(&fx, t->span, 2, 24, 14));
        t = t->qual.base;
        CHECK(ts, t->kind == TYPEX_ARRAY && t->array.size->kind == EXPR_INT);
        CHECK(ts, span_at(&fx, t->op_span, 2, 30, 5));
        CHECK(ts, span_at(&fx, t->array.close_span, 2, 34, 1));
        CHECK(ts, span_at(&fx, t->span, 2, 30, 8));
        t = t->array.elem;
        CHECK(ts, t->kind == TYPEX_NAME && span_at(&fx, t->span, 2, 35, 3));
    }
    s = main_stmt(&fx, 1);
    t = s ? s->decl.type : NULL;
    CHECK(ts, t && t->kind == TYPEX_ARRAY && t->alias == TK_PHASED_PLASMA_RIFLE_IN_THE);
    if (t && t->kind == TYPEX_ARRAY) {
        CHECK(ts, span_at(&fx, t->op_span, 3, 23, 39));
        CHECK(ts, span_at(&fx, t->array.close_span, 3, 52, 10));
        CHECK(ts, span_at(&fx, t->span, 3, 23, 54));
        t = t->array.elem;
        CHECK(ts, t->kind == TYPEX_PTR && t->alias == TK_POINT_BLANK && span_at(&fx, t->op_span, 3, 63, 11));
    }
    s = main_stmt(&fx, 2);
    t = s ? s->decl.type : NULL;
    CHECK(ts, t && t->kind == TYPEX_QUAL && t->alias == TK_EVERYTHING_FREEZES &&
                  t->qual.quals == (TQ_CONST | TQ_VOLATILE));
    if (t && t->kind == TYPEX_QUAL) {
        CHECK(ts, span_at(&fx, t->op_span, 4, 23, 27));
        t = t->qual.base;
        CHECK(ts, t->kind == TYPEX_SLICE && span_at(&fx, t->op_span, 4, 51, 2) && span_at(&fx, t->span, 4, 51, 13));
        t = t->slice.elem;
        CHECK(ts, t->kind == TYPEX_NAME && t->alias == TK_BIG_MISTAKE);
    }
    compiler_free(&fx.c);
}

static void test_type_contexts(TestState *ts) {
    Fixture fx;
    /* every place a type is written: declarations, globals, constants,
     * parameters (both headers), return types, casts, @min, PUMPING IRON,
     * REMEMBER IT FOR YOU WHOLESALE, TWO WEEKS, main's args */
    parse_t2(&fx, "HEY CHRISTMAS TREE g: [4]u8\n"
                  "IT CAN'T BE BARGAINED WITH K: usize YOU SET US UP PUMPING IRON([2]*u8)\n"
                  "LISTEN TO ME VERY CAREFULLY f(p: *i32, s: []str) GIVE THESE PEOPLE AIR *const u8\n"
                  "I'LL BE BACK I'M A COP YOU IDIOT(*const u8, p)\n"
                  "HASTA LA VISTA, BABY\n"
                  "LISTEN TO ME VERY CAREFULLY h\n"
                  "I NEED YOUR CLOTHES YOUR BOOTS AND YOUR MOTORCYCLE a: PHASED PLASMA RIFLE IN THE 2 WATT RANGE i8\n"
                  "GIVE THESE PEOPLE AIR []u8\n"
                  "I'LL BE BACK REMEMBER IT FOR YOU WHOLESALE(u8, 4)\n"
                  "HASTA LA VISTA, BABY\n"
                  "IT'S SHOWTIME\n"
                  "TALK TO THE HAND @min(*u8)\n"
                  "TWO WEEKS i: const usize FROM 0 UNTIL g.len\n"
                  "CHILL\n"
                  "YOU HAVE BEEN TERMINATED\n");
    expect_none(ts, &fx, "type contexts");
    CHECK_STR(ts, ast_text(&fx),
              "(module \"m4.arnoldc\"\n"
              "  (global @1:1 g (array (int 4) (type u8)))\n"
              "  (const @2:1 K (type usize) (sizeof (array (int 2) (ptr (type u8)))))\n"
              "  (func @3:1 f (params (p (ptr (type i32))) (s (slice (type str)))) (returns (ptr (qual const (type "
              "u8)))) compact\n"
              "    (return @4:1 (cast (ptr (qual const (type u8))) (name p))))\n"
              "  (func @6:1 h (params (a (array PHASED_PLASMA_RIFLE_IN_THE (int 2) (type i8)))) (returns (slice (type "
              "u8))) legacy\n"
              "    (return @9:1 (alloc (type u8) (int 4))))\n"
              "  (main @11:1\n"
              "    (print @12:1 (@min (ptr (type u8))))\n"
              "    (for @13:1 i (qual const (type usize)) (from (int 0)) (until (member (name g) len)))))\n");
    compiler_free(&fx.c);

    /* const / volatile are words of type position only: names elsewhere */
    parse_t2(&fx, "IT'S SHOWTIME\n"
                  "HEY CHRISTMAS TREE const: i32 YOU SET US UP 1\n"
                  "HEY CHRISTMAS TREE volatile: const i32 YOU SET US UP const GET UP 1\n"
                  "GET TO THE CHOPPER const HERE IS MY INVITATION volatile\n"
                  "TALK TO THE HAND I'M A COP YOU IDIOT(const i64, const)\n"
                  "YOU HAVE BEEN TERMINATED\n");
    expect_none(ts, &fx, "const / volatile as names");
    CHECK_STR(ts, body_dump(&fx),
              "    (decl @2:1 const (type i32) (int 1))\n"
              "    (decl @3:1 volatile (qual const (type i32)) (binary add (name const) (int 1)))\n"
              "    (assign @4:1 one-line (name const) (name volatile))\n"
              "    (print @5:1 (cast (qual const (type i64)) (name const)))");
    compiler_free(&fx.c);
}

static void test_type_errors(TestState *ts) {
    Fixture fx;
    parse_t2(&fx, "IT'S SHOWTIME\n"
                  "HEY CHRISTMAS TREE a: *\n"                                  /* 2: E0114 after `*` */
                  "HEY CHRISTMAS TREE b: [3]\n"                                /* 3: E0114 after `]` */
                  "HEY CHRISTMAS TREE c: [3 i32\n"                             /* 4: E0122 */
                  "HEY CHRISTMAS TREE d: PHASED PLASMA RIFLE IN THE 3 i32\n"   /* 5: E0122 */
                  "HEY CHRISTMAS TREE e: const\n"                              /* 6: E0114 after `const` */
                  "HEY CHRISTMAS TREE f: const const i32\n"                    /* 7: E0101 (decl kept) */
                  "HEY CHRISTMAS TREE g: EVERYTHING FREEZES const i32\n"       /* 8: E0101 (decl kept) */
                  "HEY CHRISTMAS TREE h: []\n"                                 /* 9: E0114 after `[]` */
                  "HEY CHRISTMAS TREE i: [:]i32\n"                             /* 10: E0112 */
                  "HEY CHRISTMAS TREE j: *fn(...) i8\n"                        /* 11: E0616 (M6: `...` alone) */
                  "HEY CHRISTMAS TREE k: []q.\n"                               /* 12: E0102 (M6: `q.T` needs T) */
                  "HEY CHRISTMAS TREE l: WATT RANGE i32\n"                     /* 13: E0114 */
                  "HEY CHRISTMAS TREE m: [3]\n"                                /* 14: E0114 */
                  "HEY CHRISTMAS TREE n: [3 GET UP]i32\n"                      /* 15: E0112 */
                  "HEY CHRISTMAS TREE o: PHASED PLASMA RIFLE IN THE 3\n"       /* 16: E0122 */
                  "HEY CHRISTMAS TREE p: [3\n"                                 /* 17: E0122 */
                  "TALK TO THE HAND 1\n"
                  "YOU HAVE BEEN TERMINATED\n");
    {
        static const WantDiag want[] = {
            {DIAG_E0114, 2, 24}, {DIAG_E0114, 3, 26}, {DIAG_E0122, 4, 26}, {DIAG_E0122, 5, 52},
            {DIAG_E0114, 6, 28}, {DIAG_E0101, 7, 29}, {DIAG_E0101, 8, 42}, {DIAG_E0114, 9, 25},
            {DIAG_E0112, 10, 24}, {DIAG_E0616, 11, 27}, {DIAG_E0102, 12, 26}, {DIAG_E0114, 13, 23},
            {DIAG_E0114, 14, 26}, {DIAG_E0112, 15, 32}, {DIAG_E0122, 16, 51}, {DIAG_E0122, 17, 25},
        };
        expect_diags(ts, &fx, want, sizeof want / sizeof want[0], "type errors");
        CHECK(ts, main_len(&fx) == 17 && main_stmt(&fx, 16)->kind == STMT_PRINT);
        CHECK(ts, diag_mentions(&fx, 0, "after `*`"));
        CHECK(ts, diag_mentions(&fx, 1, "after `]`"));
        CHECK(ts, diag_mentions(&fx, 2, "opened here"));
        CHECK(ts, diag_mentions(&fx, 3, "WATT RANGE"));
        CHECK(ts, diag_mentions(&fx, 4, "after `const`"));
        CHECK(ts, diag_mentions(&fx, 5, "repeated"));
        CHECK(ts, diag_mentions(&fx, 6, "EVERYTHING FREEZES"));
        CHECK(ts, diag_mentions(&fx, 7, "after `[]`"));
        CHECK(ts, diag_mentions(&fx, 11, "WATT RANGE"));
        /* E0122 fix-its: `]` / ` WATT RANGE` after the size */
        if (ndiags(&fx) == 16) {
            const Diagnostic *d = fx.c.diag.diags[2];
            CHECK(ts, vec_len(d->fixits) == 1 && strcmp(d->fixits[0].replacement, "]") == 0);
            CHECK(ts, vec_len(d->labels) == 1 && span_at(&fx, d->labels[0].span, 4, 23, 1));
            d = fx.c.diag.diags[3];
            CHECK(ts, vec_len(d->fixits) == 1 && strcmp(d->fixits[0].replacement, " WATT RANGE") == 0);
            /* the repeated qualifier's fix-it deletes it */
            d = fx.c.diag.diags[5];
            CHECK(ts, vec_len(d->fixits) == 1 && strcmp(d->fixits[0].replacement, "") == 0);
        }
        /* a repeated qualifier is reported and the declaration kept */
        CHECK(ts, main_stmt(&fx, 5)->kind == STMT_DECL && main_stmt(&fx, 5)->decl.type->kind == TYPEX_QUAL);
        CHECK(ts, main_stmt(&fx, 6)->kind == STMT_DECL);
    }
    compiler_free(&fx.c);

    /* a type phrase in expression position: E0112 naming the type */
    parse_t2(&fx, "IT'S SHOWTIME\nTALK TO THE HAND 1 GET UP POINT BLANK\nYOU HAVE BEEN TERMINATED\n");
    expect_one(ts, &fx, DIAG_E0112, 2, 27, "type phrase as a value");
    CHECK(ts, diag_mentions(&fx, 0, "belongs to a type"));
    compiler_free(&fx.c);

    /* phrase typos inside a type */
    parse_t2(&fx, "IT'S SHOWTIME\n"
                  "HEY CHRISTMAS TREE a: POINT BLNK i32\n"
                  "HEY CHRISTMAS TREE b: PHASED PLASMA RIFLE IN THE 2 WATT RANG u8\n"
                  "HEY CHRISTMAS TREE c: EVERYTHING FREZES u8\n"
                  "YOU HAVE BEEN TERMINATED\n");
    {
        static const WantDiag want[] = {{DIAG_E0110, 2, 23}, {DIAG_E0110, 3, 52}, {DIAG_E0110, 4, 23}};
        expect_diags(ts, &fx, want, 3, "type phrase typos");
        CHECK_STR(ts, body_dump(&fx),
                  "    (decl @2:1 a (ptr POINT_BLANK (type i32)))\n"
                  "    (decl @3:1 b (array PHASED_PLASMA_RIFLE_IN_THE (int 2) (type u8)))\n"
                  "    (decl @4:1 c (qual const EVERYTHING_FREEZES (type u8)))");
    }
    compiler_free(&fx.c);
}

/* ---- expressions ---------------------------------------------------------------------- */

static void test_expr_forms(TestState *ts) {
    static const struct {
        const char *src, *want;
    } cases[] = {
        /* prefix & / SARAH CONNOR and * / OPEN YOUR MIND, both spellings */
        {"&x", "(unary addr (name x))"},
        {"SARAH CONNOR x", "(unary addr (name x))"},
        {"*p", "(unary deref (name p))"},
        {"OPEN YOUR MIND p", "(unary deref (name p))"},
        {"**pp", "(unary deref (unary deref (name pp)))"},
        {"OPEN YOUR MIND *pp", "(unary deref (unary deref (name pp)))"},
        {"&*p", "(unary addr (unary deref (name p)))"},
        {"*&x", "(unary deref (unary addr (name x)))"},
        {"& &x", "(unary addr (unary addr (name x)))"},
        /* precedence: postfix binds tighter than every prefix operator */
        {"*p[i]", "(unary deref (index (name p) (name i)))"},
        {"OPEN YOUR MIND p[i]", "(unary deref (index (name p) (name i)))"},
        {"(*p)[i]", "(index (paren (unary deref (name p))) (name i))"},
        {"&a[i]", "(unary addr (index (name a) (name i)))"},
        {"SARAH CONNOR a[i][j]", "(unary addr (index (index (name a) (name i)) (name j)))"},
        {"-*p", "(unary neg (unary deref (name p)))"},
        {"GET DOWN OPEN YOUR MIND p", "(unary neg (unary deref (name p)))"},
        {"NOT TO BE *p", "(unary not (unary deref (name p)))"},
        {"~*p", "(unary bitnot (unary deref (name p)))"},
        {"-a.len", "(unary neg (member (name a) len))"},
        {"*s.ptr", "(unary deref (member (name s) ptr))"},
        {"&f(x)", "(unary addr (call paren (name f) (name x)))"},
        /* prefix vs binary operators */
        {"*p + 1", "(binary add (unary deref (name p)) (int 1))"},
        {"*p GET UP 1", "(binary add (unary deref (name p)) (int 1))"},
        {"a[i] * b", "(binary mul (index (name a) (name i)) (name b))"},
        {"a * *p", "(binary mul (name a) (unary deref (name p)))"},
        {"a**p", "(binary mul (name a) (unary deref (name p)))"},
        {"a YOU'RE FIRED OPEN YOUR MIND p", "(binary mul (name a) (unary deref (name p)))"},
        {"a & b", "(binary bitand (name a) (name b))"},
        {"a&b", "(binary bitand (name a) (name b))"},
        {"a & &b", "(binary bitand (name a) (unary addr (name b)))"},
        {"a THEY WERE ALL BAD SARAH CONNOR b", "(binary bitand (name a) (unary addr (name b)))"},
        {"&a == &b", "(binary eq (unary addr (name a)) (unary addr (name b)))"},
        {"p - q", "(binary sub (name p) (name q))"},
        {"*p * *q", "(binary mul (unary deref (name p)) (unary deref (name q)))"},
        {"p + 1 == &a[1]", "(binary eq (binary add (name p) (int 1)) (unary addr (index (name a) (int 1))))"},
        {"*(p + 1)", "(unary deref (paren (binary add (name p) (int 1))))"},
        {"-5[0]", "(index (int -5) (int 0))"},
        /* index, slices, members */
        {"a[0]", "(index (name a) (int 0))"},
        {"a [0]", "(index (name a) (int 0))"},
        {"a[i GET UP 1]", "(index (name a) (binary add (name i) (int 1)))"},
        {"a[b[c[0]]]", "(index (name a) (index (name b) (index (name c) (int 0))))"},
        {"a[IF IT BLEEDS c WE CAN KILL IT 0 BULLSHIT 1]", "(index (name a) (ternary (name c) (int 0) (int 1)))"},
        {"s[1:2]", "(slice (name s) (int 1) (int 2))"},
        {"s[:]", "(slice (name s) _ _)"},
        {"s[:n]", "(slice (name s) _ (name n))"},
        {"s[lo:]", "(slice (name s) (name lo) _)"},
        {"s[ lo : hi ]", "(slice (name s) (name lo) (name hi))"},
        {"s[1:][0]", "(index (slice (name s) (int 1) _) (int 0))"},
        {"x.len", "(member (name x) len)"},
        {"x . ptr", "(member (name x) ptr)"},
        {"x.len.ptr", "(member (member (name x) len) ptr)"},
        {"x.BULLSHIT", "(member (name x) BULLSHIT)"},
        {"x.other", "(member (name x) other)"},
        {"(*pp).len", "(member (paren (unary deref (name pp))) len)"},
        {"f(x)[0].len", "(member (index (call paren (name f) (name x)) (int 0)) len)"},
        {"\"abc\"[1]", "(index (string \"abc\") (int 1))"},
        {"\"abc\".len", "(member (string \"abc\") len)"},
        {"I'M A COP YOU IDIOT(*u8, p)[0]", "(index (cast (ptr (type u8)) (name p)) (int 0))"},
        /* brace literals */
        {"{}", "(brace)"},
        {"{1}", "(brace (int 1))"},
        {"{1,}", "(brace (int 1))"},
        {"{1, 2, 3}", "(brace (int 1) (int 2) (int 3))"},
        {"{{1, 2}, {3}, {}}", "(brace (brace (int 1) (int 2)) (brace (int 3)) (brace))"},
        {"{a GET UP 1, *p, &x, \"s\"}", "(brace (binary add (name a) (int 1)) (unary deref (name p)) (unary addr (name x)) "
                                         "(string \"s\"))"},
        {"{1,\n 2,\n}", "(brace (int 1) (int 2))"},
        {"{1, 2}[0]", "(index (brace (int 1) (int 2)) (int 0))"},
        /* @PLAIN ZERO, PUMPING IRON, REMEMBER IT FOR YOU WHOLESALE */
        {"@PLAIN ZERO", "(zero)"},
        {"p == @PLAIN ZERO", "(binary eq (name p) (zero))"},
        {"PUMPING IRON(i32)", "(sizeof (type i32))"},
        {"PUMPING IRON ( [4]*u8 )", "(sizeof (array (int 4) (ptr (type u8))))"},
        {"PUMPING IRON(str) * 2", "(binary mul (sizeof (type str)) (int 2))"},
        {"REMEMBER IT FOR YOU WHOLESALE(i32)", "(alloc (type i32))"},
        {"REMEMBER IT FOR YOU WHOLESALE([2]u8, n GET UP 1)", "(alloc (array (int 2) (type u8)) (binary add (name n) "
                                                              "(int 1)))"},
        {"REMEMBER IT FOR YOU WHOLESALE(u8, 4)[1:]", "(slice (alloc (type u8) (int 4)) (int 1) _)"},
        {"*REMEMBER IT FOR YOU WHOLESALE(i32)", "(unary deref (alloc (type i32)))"},
    };
    size_t i;
    for (i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        Fixture fx;
        const char *got = expr_of(ts, &fx, cases[i].src);
        if (!got || strcmp(got, cases[i].want) != 0)
            fprintf(stderr, "`%s`: got %s, want %s\n", cases[i].src, got ? got : "(none)", cases[i].want);
        CHECK(ts, got && strcmp(got, cases[i].want) == 0);
        compiler_free(&fx.c);
    }
}

static void test_expr_spans(TestState *ts) {
    Fixture fx;
    const Stmt *s;
    const Expr *e;
    /*            1         2         3         4         5         6
     *   123456789012345678901234567890123456789012345678901234567890 */
    parse_t2(&fx, "IT'S SHOWTIME\n"
                  "TALK TO THE HAND *p[i], SARAH CONNOR a.len, s[1 : n]\n"
                  "TALK TO THE HAND {1, {2}}, @PLAIN ZERO, PUMPING IRON(u8)\n"
                  "TALK TO THE HAND REMEMBER IT FOR YOU WHOLESALE(u8, 2), (p)[0]\n"
                  "YOU HAVE BEEN TERMINATED\n");
    expect_none(ts, &fx, "expression spans");
    s = main_stmt(&fx, 0);
    if (s && s->kind == STMT_PRINT && vec_len(s->print.args) == 3) {
        e = s->print.args[0];
        CHECK(ts, e->kind == EXPR_UNARY && span_at(&fx, e->span, 2, 18, 5) && span_at(&fx, e->unary.op_span, 2, 18, 1));
        e = e->unary.operand;
        CHECK(ts, e->kind == EXPR_INDEX && span_at(&fx, e->span, 2, 19, 4) &&
                      span_at(&fx, e->index.lbracket, 2, 20, 1));
        e = s->print.args[1];
        CHECK(ts, e->kind == EXPR_UNARY && span_at(&fx, e->span, 2, 25, 18) &&
                      span_at(&fx, e->unary.op_span, 2, 25, 12));
        e = e->unary.operand;
        CHECK(ts, e->kind == EXPR_MEMBER && span_at(&fx, e->span, 2, 38, 5) &&
                      span_at(&fx, e->member.dot_span, 2, 39, 1) && span_at(&fx, e->member.name.span, 2, 40, 3));
        e = s->print.args[2];
        CHECK(ts, e->kind == EXPR_SLICE && span_at(&fx, e->span, 2, 45, 8) &&
                      span_at(&fx, e->slice.lbracket, 2, 46, 1) && span_at(&fx, e->slice.colon_span, 2, 49, 1));
    } else {
        CHECK(ts, false);
    }
    s = main_stmt(&fx, 1);
    if (s && s->kind == STMT_PRINT && vec_len(s->print.args) == 3) {
        e = s->print.args[0];
        CHECK(ts, e->kind == EXPR_BRACE && span_at(&fx, e->span, 3, 18, 8) &&
                      span_at(&fx, e->brace.close_span, 3, 25, 1));
        CHECK(ts, span_at(&fx, e->brace.elems[1]->span, 3, 22, 3));
        e = s->print.args[1];
        CHECK(ts, e->kind == EXPR_ZERO && span_at(&fx, e->span, 3, 28, 11));
        e = s->print.args[2];
        CHECK(ts, e->kind == EXPR_SIZEOF && span_at(&fx, e->span, 3, 41, 16) &&
                      span_at(&fx, e->sizeof_.kw_span, 3, 41, 12) && span_at(&fx, e->sizeof_.type->span, 3, 54, 2));
    } else {
        CHECK(ts, false);
    }
    s = main_stmt(&fx, 2);
    if (s && s->kind == STMT_PRINT && vec_len(s->print.args) == 2) {
        e = s->print.args[0];
        CHECK(ts, e->kind == EXPR_ALLOC && span_at(&fx, e->span, 4, 18, 36) &&
                      span_at(&fx, e->alloc.kw_span, 4, 18, 29) && e->alloc.count &&
                      span_at(&fx, e->alloc.count->span, 4, 52, 1));
        e = s->print.args[1];
        /* the base's parentheses are inside the index's span */
        CHECK(ts, e->kind == EXPR_INDEX && span_at(&fx, e->span, 4, 56, 6) && e->index.base->parens == 1);
    } else {
        CHECK(ts, false);
    }
    compiler_free(&fx.c);
}

static void test_expr_errors(TestState *ts) {
    Fixture fx;
    parse_t2(&fx, "IT'S SHOWTIME\n"
                  "TALK TO THE HAND a[\n"                                 /* 2: E0112 */
                  "TALK TO THE HAND a[]\n"                                /* 3: E0112 */
                  "TALK TO THE HAND a[1\n"                                /* 4: E0122 */
                  "TALK TO THE HAND a[1, 2]\n"                            /* 5: E0122 */
                  "TALK TO THE HAND s[1:2\n"                              /* 6: E0122 */
                  "TALK TO THE HAND s[1:2:3]\n"                           /* 7: E0122 */
                  "TALK TO THE HAND x.\n"                                 /* 8: E0107 */
                  "TALK TO THE HAND x.5\n"                                /* 9: E0107 */
                  "TALK TO THE HAND x.I'M A COP YOU IDIOT\n"              /* 10: E0107 (M5: x.GET UP is x.GET UP) */
                  "TALK TO THE HAND {1, 2\n"                              /* 11: E0122 */
                  "TALK TO THE HAND {1 2}\n"                              /* 12: E0122 */
                  "TALK TO THE HAND {,}\n"                                /* 13: E0112 */
                  "TALK TO THE HAND PUMPING IRON i32\n"                   /* 14: E0101 */
                  "TALK TO THE HAND PUMPING IRON(i32\n"                   /* 15: E0113 */
                  "TALK TO THE HAND PUMPING IRON(5)\n"                    /* 16: E0114 */
                  "TALK TO THE HAND REMEMBER IT FOR YOU WHOLESALE\n"      /* 17: E0101 */
                  "TALK TO THE HAND REMEMBER IT FOR YOU WHOLESALE(u8 4)\n" /* 18: E0113 */
                  "TALK TO THE HAND REMEMBER IT FOR YOU WHOLESALE(u8, )\n" /* 19: E0112 */
                  "TALK TO THE HAND REMEMBER IT FOR YOU WHOLESALE(u8, 4\n" /* 20: E0113 */
                  "TALK TO THE HAND *\n"                                  /* 21: E0112 */
                  "TALK TO THE HAND a SARAH CONNOR b\n"                   /* 22: E0403 */
                  "TALK TO THE HAND p OPEN YOUR MIND\n"                   /* 23: E0403 */
                  "TALK TO THE HAND YOU'RE FIRED p\n"                     /* 24: E0403 */
                  "TALK TO THE HAND THEY WERE ALL BAD x\n"                /* 25: E0403 */
                  "TALK TO THE HAND &&x\n"                                /* 26: E0403 */
                  "TALK TO THE HAND & IF IT BLEEDS a WE CAN KILL IT b BULLSHIT c\n" /* 27: E0408 */
                  "TALK TO THE HAND a[0](1) 2\n"                          /* 28: E0102 (M5: a[0](1) calls) */
                  "TALK TO THE HAND 1\n"
                  "YOU HAVE BEEN TERMINATED\n");
    {
        static const WantDiag want[] = {
            {DIAG_E0112, 2, 20},  {DIAG_E0112, 3, 20},  {DIAG_E0122, 4, 21},  {DIAG_E0122, 5, 21},
            {DIAG_E0122, 6, 23},  {DIAG_E0122, 7, 23},  {DIAG_E0107, 8, 20},  {DIAG_E0107, 9, 20},
            {DIAG_E0107, 10, 20}, {DIAG_E0122, 11, 23}, {DIAG_E0122, 12, 21}, {DIAG_E0112, 13, 19},
            {DIAG_E0101, 14, 31}, {DIAG_E0113, 15, 34}, {DIAG_E0114, 16, 31}, {DIAG_E0101, 17, 47},
            {DIAG_E0113, 18, 51}, {DIAG_E0112, 19, 52}, {DIAG_E0113, 20, 53}, {DIAG_E0112, 21, 19},
            {DIAG_E0403, 22, 20}, {DIAG_E0403, 23, 20}, {DIAG_E0403, 24, 18}, {DIAG_E0403, 25, 18},
            {DIAG_E0403, 26, 18}, {DIAG_E0408, 27, 20}, {DIAG_E0102, 28, 26},
        };
        expect_diags(ts, &fx, want, sizeof want / sizeof want[0], "expression errors");
        CHECK(ts, main_len(&fx) == 28 && main_stmt(&fx, 27)->kind == STMT_PRINT);
        if (ndiags(&fx) == sizeof want / sizeof want[0]) {
            const Diagnostic *d = fx.c.diag.diags[2];
            /* E0122 for an index: label at `[`, fix-it `]` after the index */
            CHECK(ts, diag_mentions(&fx, 2, "`]` or `:`"));
            CHECK(ts, vec_len(d->labels) == 1 && span_at(&fx, d->labels[0].span, 4, 19, 1));
            CHECK(ts, vec_len(d->fixits) == 1 && strcmp(d->fixits[0].replacement, "]") == 0);
            CHECK(ts, diag_mentions(&fx, 4, "slice"));
            CHECK(ts, diag_mentions(&fx, 9, "brace literal"));
            d = fx.c.diag.diags[9];
            CHECK(ts, vec_len(d->fixits) == 1 && strcmp(d->fixits[0].replacement, "}") == 0);
            CHECK(ts, diag_mentions(&fx, 20, "prefix operator"));
            CHECK(ts, diag_mentions(&fx, 22, "OPEN YOUR MIND"));
            CHECK(ts, diag_mentions(&fx, 23, "SARAH CONNOR"));
            CHECK(ts, diag_mentions(&fx, 24, "`&&` is one token"));
        }
    }
    compiler_free(&fx.c);

    /* braces span lines (NEWLINE is suppressed inside), but a statement
     * phrase at the start of a line ends an unclosed one */
    parse_t2(&fx, "IT'S SHOWTIME\n"
                  "HEY CHRISTMAS TREE a: [2][2]i32 YOU SET US UP {\n"
                  "    {1, 2},\n"
                  "    {3, 4},\n"
                  "}\n"
                  "HEY CHRISTMAS TREE b: [2]i32 YOU SET US UP {1,\n"
                  "TALK TO THE HAND 1\n"
                  "YOU HAVE BEEN TERMINATED\n");
    expect_one(ts, &fx, DIAG_E0122, 6, 47, "unclosed brace");
    CHECK(ts, main_len(&fx) == 3 && main_stmt(&fx, 2)->kind == STMT_PRINT);
    CHECK(ts, main_stmt(&fx, 0)->kind == STMT_DECL && main_stmt(&fx, 0)->decl.init->kind == EXPR_BRACE &&
                  vec_len(main_stmt(&fx, 0)->decl.init->brace.elems) == 2);
    compiler_free(&fx.c);

    /* review fixes: the closer fix-it only where the construct visibly
     * ends, `,` between two elements, nothing for `a[1, 0]`; keyed and
     * typed composite literals were E0199 through M4, since M5 only a mix
     * of positional and named elements is a parse error (E0128); the `&&x`
     * note does not suggest spellings that are always rejected */
    parse_t2(&fx, "IT'S SHOWTIME\n"
                  "HEY CHRISTMAS TREE a: [2]i32 YOU SET US UP {1 2}\n"     /* 2: E0122 fix-it `,` */
                  "TALK TO THE HAND a[1, 0]\n"                          /* 3: E0122 no fix-it */
                  "TALK TO THE HAND a[1\n"                              /* 4: E0122 fix-it `]` */
                  "TALK TO THE HAND f(1 2)\n"                           /* 5: E0113 fix-it `,` */
                  "TALK TO THE HAND f(1 ] 2)\n"                         /* 6: E0113 fix-it `)` */
                  "HEY CHRISTMAS TREE b: [2]i32 YOU SET US UP {x: 1, 2}\n" /* 7: E0128 */
                  "HEY CHRISTMAS TREE c: [2]i32 YOU SET US UP T{1, y: 2}\n" /* 8: E0128 */
                  "TALK TO THE HAND &&x\n"                              /* 9: E0403 */
                  "TALK TO THE HAND 1\n"
                  "YOU HAVE BEEN TERMINATED\n");
    {
        static const WantDiag want[] = {{DIAG_E0122, 2, 47}, {DIAG_E0122, 3, 21}, {DIAG_E0122, 4, 21},
                                        {DIAG_E0113, 5, 22}, {DIAG_E0113, 6, 22}, {DIAG_E0128, 7, 51},
                                        {DIAG_E0128, 8, 49}, {DIAG_E0403, 9, 18}};
        expect_diags(ts, &fx, want, sizeof want / sizeof want[0], "closer fix-its, keyed literals");
        if (ndiags(&fx) == sizeof want / sizeof want[0]) {
            Diagnostic **dd = fx.c.diag.diags;
            CHECK(ts, vec_len(dd[0]->fixits) == 1 && strcmp(dd[0]->fixits[0].replacement, ",") == 0);
            CHECK(ts, vec_len(dd[1]->fixits) == 0);
            CHECK(ts, vec_len(dd[2]->fixits) == 1 && strcmp(dd[2]->fixits[0].replacement, "]") == 0);
            CHECK(ts, vec_len(dd[3]->fixits) == 1 && strcmp(dd[3]->fixits[0].replacement, ",") == 0);
            CHECK(ts, vec_len(dd[4]->fixits) == 1 && strcmp(dd[4]->fixits[0].replacement, ")") == 0);
            CHECK(ts, diag_mentions(&fx, 5, "positional or named"));
            CHECK(ts, diag_mentions(&fx, 6, "positional or named"));
            CHECK(ts, diag_mentions(&fx, 7, "pointer variable") && !diag_mentions(&fx, 7, "& &x"));
        }
        CHECK(ts, main_len(&fx) == 9 && main_stmt(&fx, 8)->kind == STMT_PRINT);
    }
    compiler_free(&fx.c);

    /* phrase typos of the new prefix phrases and primaries */
    parse_t2(&fx, "IT'S SHOWTIME\n"
                  "TALK TO THE HAND SARAH CONOR x\n"
                  "TALK TO THE HAND OPEN YOUR MIN p\n"
                  "TALK TO THE HAND PUMPING IRN(u8)\n"
                  "YOU HAVE BEEN TERMINATED\n");
    {
        static const WantDiag want[] = {{DIAG_E0110, 2, 18}, {DIAG_E0110, 3, 18}, {DIAG_E0110, 4, 18}};
        expect_diags(ts, &fx, want, 3, "prefix phrase typos");
        CHECK_STR(ts, body_dump(&fx),
                  "    (print @2:1 (unary addr (name x)))\n"
                  "    (print @3:1 (unary deref (name p)))\n"
                  "    (print @4:1 (sizeof (type u8)))");
    }
    compiler_free(&fx.c);
}

/* W0413 (-Wsymbols): `&` / `*` in prefix position name their phrases */
static void test_symbols(TestState *ts) {
    Fixture fx;
    const char *src = "IT'S SHOWTIME\nTALK TO THE HAND &x + *p\nGET TO THE CHOPPER *p HERE IS MY INVITATION 1\n"
                      "HEY CHRISTMAS TREE q: *i32\nYOU HAVE BEEN TERMINATED\n";
    parse_opts(&fx, src, strlen(src), STD_T2, true);
    {
        static const WantDiag want[] = {{DIAG_W0413, 2, 18}, {DIAG_W0413, 2, 21}, {DIAG_W0413, 2, 23},
                                        {DIAG_W0413, 3, 20}};
        expect_diags(ts, &fx, want, 4, "-Wsymbols");
        CHECK(ts, diag_mentions(&fx, 0, "SARAH CONNOR"));
        CHECK(ts, diag_mentions(&fx, 2, "OPEN YOUR MIND"));
        CHECK(ts, diag_mentions(&fx, 3, "OPEN YOUR MIND"));
        if (ndiags(&fx) == 4) {
            const Diagnostic *d = fx.c.diag.diags[0];
            CHECK(ts, vec_len(d->fixits) == 1 && strcmp(d->fixits[0].replacement, "SARAH CONNOR ") == 0);
        }
    }
    compiler_free(&fx.c);
}

/* ---- the lvalue grammar ------------------------------------------------------------------------ */

static void test_lvalues(TestState *ts) {
    Fixture fx;
    parse_t2(&fx, "IT'S SHOWTIME\n"
                  "GET TO THE CHOPPER *p HERE IS MY INVITATION 1\n"
                  "GET TO THE CHOPPER OPEN YOUR MIND p HERE IS MY INVITATION *p GET UP 1\n"
                  "GET TO THE CHOPPER *p * 2\n"
                  "GET TO THE CHOPPER *p YOU'RE FIRED 2\n"
                  "GET TO THE CHOPPER a[i] GET UP 1\n"
                  "GET TO THE CHOPPER a[i] & 1\n"
                  "GET TO THE CHOPPER **pp - 1\n"
                  "GET TO THE CHOPPER *p[i] HERE IS MY INVITATION 0\n"
                  "GET TO THE CHOPPER (*pp)[i][j] HERE IS MY INVITATION 0\n"
                  "GET TO THE CHOPPER *(p + 1) HERE IS MY INVITATION 0\n"
                  "GET TO THE CHOPPER (x) HERE IS MY INVITATION 0\n"
                  "GET TO THE CHOPPER s.len HERE IS MY INVITATION 0\n"
                  "GET TO THE CHOPPER s[1:2] HERE IS MY INVITATION t\n"
                  "GET TO THE CHOPPER f(x)[0] HERE IS MY INVITATION 0\n"
                  "GET TO THE CHOPPER BULLSHIT[0] HERE IS MY INVITATION 0\n"
                  "GET TO THE CHOPPER a[0] HERE IS MY INVITATION {1, 2}\n"
                  "GET TO THE CHOPPER *p\n"
                  "HERE IS MY INVITATION 1\n"
                  "GET UP 2\n"
                  "ENOUGH TALK\n"
                  "IT'S TURBO TIME *p\n"
                  "HE'LL LIVE a[0][1]\n"
                  "IT'S TURBO TIME OPEN YOUR MIND p.ptr\n"
                  "YOU'VE JUST BEEN ERASED p\n"
                  "YOU'VE JUST BEEN ERASED *pp\n"
                  "YOU'VE JUST BEEN ERASED s[0]\n"
                  "GET YOUR ASS TO MARS *p\n"
                  "DO IT NOW f(1)\n"
                  "GET YOUR ASS TO MARS a[g(1)]\n"
                  "DO IT NOW\n"
                  "I WANT TO ASK YOU A BUNCH OF QUESTIONS AND I WANT TO HAVE THEM ANSWERED IMMEDIATELY\n"
                  "STICK AROUND p ONE MORE REP *p GET UP 1\n"
                  "CHILL\n"
                  "STICK AROUND p ONE MORE REP IT'S TURBO TIME a[0]\n"
                  "CHILL\n"
                  "YOU HAVE BEEN TERMINATED\n");
    expect_none(ts, &fx, "lvalues");
    CHECK_STR(ts, body_dump(&fx),
              "    (assign @2:1 one-line (unary deref (name p)) (int 1))\n"
              "    (assign @3:1 one-line (unary deref (name p)) (binary add (unary deref (name p)) (int 1)))\n"
              "    (assign @4:1 compound-mul (unary deref (name p)) (int 2))\n"
              "    (assign @5:1 compound-mul (unary deref (name p)) (int 2))\n"
              "    (assign @6:1 compound-add (index (name a) (name i)) (int 1))\n"
              "    (assign @7:1 compound-bitand (index (name a) (name i)) (int 1))\n"
              "    (assign @8:1 compound-sub (unary deref (unary deref (name pp))) (int 1))\n"
              "    (assign @9:1 one-line (unary deref (index (name p) (name i))) (int 0))\n"
              "    (assign @10:1 one-line (index (index (paren (unary deref (name pp))) (name i)) (name j)) (int 0))\n"
              "    (assign @11:1 one-line (unary deref (paren (binary add (name p) (int 1)))) (int 0))\n"
              "    (assign @12:1 one-line (paren (name x)) (int 0))\n"
              "    (assign @13:1 one-line (member (name s) len) (int 0))\n"
              "    (assign @14:1 one-line (slice (name s) (int 1) (int 2)) (name t))\n"
              "    (assign @15:1 one-line (index (call paren (name f) (name x)) (int 0)) (int 0))\n"
              "    (assign @16:1 one-line (index (name BULLSHIT) (int 0)) (int 0))\n"
              "    (assign @17:1 one-line (index (name a) (int 0)) (brace (int 1) (int 2)))\n"
              "    (assign @18:1 chain (unary deref (name p)) (chain (int 1) (add (int 2))))\n"
              "    (assign @22:1 inc (unary deref (name p)))\n"
              "    (assign @23:1 dec (index (index (name a) (int 0)) (int 1)))\n"
              "    (assign @24:1 inc (unary deref (member (name p) ptr)))\n"
              "    (free @25:1 (name p))\n"
              "    (free @26:1 (unary deref (name pp)))\n"
              "    (free @27:1 (index (name s) (int 0)))\n"
              "    (call-stmt @28:1 (target (unary deref (name p))) (call paren (name f) (int 1)))\n"
              "    (call-stmt @30:1 (target (index (name a) (call paren (name g) (int 1)))) (read-int))\n"
              "    (while @33:1 (name p) (step (assign @33:29 compound-add (unary deref (name p)) (int 1))))\n"
              "    (while @35:1 (name p) (step (assign @35:29 inc (index (name a) (int 0)))))");
    /* spans: the statement from its phrase, the target with its derefs */
    {
        const Stmt *s = main_stmt(&fx, 7);
        CHECK(ts, s && span_at(&fx, s->assign.target->span, 9, 20, 5) &&
                      span_at(&fx, s->assign.target->unary.op_span, 9, 20, 1));
        s = main_stmt(&fx, 20);
        CHECK(ts, s && s->kind == STMT_FREE && span_at(&fx, s->span, 25, 1, 25));
        s = main_stmt(&fx, 23);
        CHECK(ts, s && s->kind == STMT_CALL && span_at(&fx, s->span, 28, 1, 23) && span_at(&fx, s->call.mars_span, 28, 1, 20));
    }
    compiler_free(&fx.c);
}

static void test_lvalue_errors(TestState *ts) {
    Fixture fx;
    parse_t2(&fx, "IT'S SHOWTIME\n"
                  "GET TO THE CHOPPER 5 HERE IS MY INVITATION 1\n"            /* 2: E0120 */
                  "GET TO THE CHOPPER &x HERE IS MY INVITATION 1\n"           /* 3: E0120 + note */
                  "GET TO THE CHOPPER SARAH CONNOR x HERE IS MY INVITATION 1\n" /* 4: E0120 */
                  "GET TO THE CHOPPER -x HERE IS MY INVITATION 1\n"           /* 5: E0120 */
                  "GET TO THE CHOPPER \"s\" HERE IS MY INVITATION 1\n"        /* 6: E0120 */
                  "GET TO THE CHOPPER @PLAIN ZERO HERE IS MY INVITATION 1\n"  /* 7: E0120 */
                  "GET TO THE CHOPPER {1} HERE IS MY INVITATION 1\n"          /* 8: E0120 */
                  "GET TO THE CHOPPER *\n"                                    /* 9: E0120 at end of line */
                  "GET TO THE CHOPPER * 5 HERE IS MY INVITATION 1\n"          /* 10: E0120 */
                  "GET TO THE CHOPPER KNOCK KNOCK HERE IS MY INVITATION 1\n"  /* 11: E0107 (phrase) */
                  "IT'S TURBO TIME\n"                                         /* 12: E0107 */
                  "YOU'VE JUST BEEN ERASED\n"                                 /* 13: E0107 */
                  "YOU'VE JUST BEEN ERASED 0\n"                               /* 14: E0120 */
                  "YOU'VE JUST BEEN ERASED p q\n"                             /* 15: E0102 */
                  "GET TO THE CHOPPER a[0 HERE IS MY INVITATION 1\n"          /* 16: E0122 */
                  "GET TO THE CHOPPER (p HERE IS MY INVITATION 1\n"           /* 17: E0113 */
                  "GET TO THE CHOPPER a[0] LET OFF SOME STEAM BENNET 1\n"     /* 18: E0115 */
                  "GET TO THE CHOPPER *p y\n"                                 /* 19: E0101 */
                  "GET YOUR ASS TO MARS &x\n"                                 /* 20: E0120 */
                  "DO IT NOW f\n"
                  "GET YOUR ASS TO MARS a[0]\n"                               /* 22: E0101 no DO IT NOW */
                  "TALK TO THE HAND 1\n"
                  "TALK TO THE HAND 2\n"
                  "YOU HAVE BEEN TERMINATED\n");
    {
        static const WantDiag want[] = {
            {DIAG_E0120, 2, 20},  {DIAG_E0120, 3, 20},  {DIAG_E0120, 4, 20},  {DIAG_E0120, 5, 20},
            {DIAG_E0120, 6, 20},  {DIAG_E0120, 7, 20},  {DIAG_E0120, 8, 20},  {DIAG_E0120, 9, 21},
            {DIAG_E0120, 10, 22}, {DIAG_E0107, 11, 20}, {DIAG_E0107, 12, 16}, {DIAG_E0107, 13, 24},
            {DIAG_E0120, 14, 25}, {DIAG_E0102, 15, 27}, {DIAG_E0122, 16, 24}, {DIAG_E0113, 17, 23},
            {DIAG_E0115, 18, 25}, {DIAG_E0101, 19, 23}, {DIAG_E0120, 20, 22}, {DIAG_E0101, 23, 1},
        };
        expect_diags(ts, &fx, want, sizeof want / sizeof want[0], "lvalue errors");
        if (ndiags(&fx) == sizeof want / sizeof want[0]) {
            const Diagnostic *d;
            CHECK(ts, diag_mentions(&fx, 0, "after `GET TO THE CHOPPER`"));
            CHECK(ts, diag_mentions(&fx, 1, "address of x"));
            CHECK(ts, diag_mentions(&fx, 4, "a literal is a value"));
            CHECK(ts, diag_mentions(&fx, 7, "after `*`"));
            CHECK(ts, diag_mentions(&fx, 8, "after `*`"));
            CHECK(ts, diag_mentions(&fx, 12, "after `YOU'VE JUST BEEN ERASED`"));
            /* E0115 quotes the target and its fix-it repeats it */
            CHECK(ts, diag_mentions(&fx, 16, "a[0]"));
            d = fx.c.diag.diags[16];
            CHECK(ts, vec_len(d->fixits) == 1 &&
                          strcmp(d->fixits[0].replacement, "HERE IS MY INVITATION a[0] ") == 0);
            CHECK(ts, diag_mentions(&fx, 17, "GET TO THE CHOPPER *p"));
            CHECK(ts, diag_mentions(&fx, 19, "GET YOUR ASS TO MARS a[0]"));
        }
        /* every broken statement is skipped alone: the prints are parsed */
        CHECK(ts, main_len(&fx) >= 2 && main_stmt(&fx, main_len(&fx) - 1)->kind == STMT_PRINT &&
                      main_stmt(&fx, main_len(&fx) - 2)->kind == STMT_PRINT);
    }
    compiler_free(&fx.c);

    /* W0411 and the chain message quote the whole target */
    parse_t2(&fx, "IT'S SHOWTIME\n"
                  "GET TO THE CHOPPER a[i] YOU'RE FIRED c GET UP 1\n"
                  "GET TO THE CHOPPER *p\n"
                  "TALK TO THE HAND 1\n"
                  "YOU HAVE BEEN TERMINATED\n");
    {
        static const WantDiag want[] = {{DIAG_W0411, 2, 40}, {DIAG_E0101, 4, 1}};
        expect_diags(ts, &fx, want, 2, "W0411 / chain with an lvalue");
        CHECK(ts, diag_mentions(&fx, 0, "`a[i] YOU'RE FIRED (c GET UP 1)`"));
        CHECK(ts, diag_mentions(&fx, 1, "GET TO THE CHOPPER *p"));
    }
    compiler_free(&fx.c);

    /* a phrase typo of the dereference phrase at the start of an lvalue */
    parse_t2(&fx, "IT'S SHOWTIME\nGET TO THE CHOPPER OPEN YOUR MIN p HERE IS MY INVITATION 1\nYOU HAVE BEEN TERMINATED\n");
    expect_one(ts, &fx, DIAG_E0110, 2, 20, "OPEN YOUR MIN");
    CHECK_STR(ts, body_dump(&fx), "    (assign @2:1 one-line (unary deref (name p)) (int 1))");
    compiler_free(&fx.c);

    /* a legacy name that is only the first word of a phrase stays a name */
    parse_t2(&fx, "IT'S SHOWTIME\nGET TO THE CHOPPER OPEN HERE IS MY INVITATION 1\nGET TO THE CHOPPER SARAH\n"
                  "HERE IS MY INVITATION 1\nENOUGH TALK\nYOU HAVE BEEN TERMINATED\n");
    expect_none(ts, &fx, "OPEN / SARAH as names");
    CHECK_STR(ts, body_dump(&fx),
              "    (assign @2:1 one-line (name OPEN) (int 1))\n"
              "    (assign @3:1 chain (name SARAH) (chain (int 1)))");
    compiler_free(&fx.c);
}

/* ---- main's argument line ------------------------------------------------------------------------ */

static void test_main_args(TestState *ts) {
    Fixture fx;
    parse_t2(&fx, "IT'S SHOWTIME\nI NEED YOUR CLOTHES YOUR BOOTS AND YOUR MOTORCYCLE args: []str\n"
                  "GIVE THESE PEOPLE AIR i32\nI'LL BE BACK 0\nYOU HAVE BEEN TERMINATED\n");
    expect_none(ts, &fx, "main args first");
    CHECK_STR(ts, ast_text(&fx),
              "(module \"m4.arnoldc\"\n"
              "  (main @1:1 (params (args (slice (type str)))) (returns (type i32))\n"
              "    (return @4:1 (int 0))))\n");
    {
        const FuncDecl *f = main_func(&fx);
        CHECK(ts, f && vec_len(f->params) == 1 && span_at(&fx, f->params[0].span, 2, 1, 62) &&
                      span_at(&fx, f->params[0].name.span, 2, 52, 4));
    }
    compiler_free(&fx.c);

    /* either order; any name; untyped parses (sema: E0339) */
    parse_t2(&fx, "IT'S SHOWTIME\nGIVE THESE PEOPLE AIR i32\nI NEED YOUR CLOTHES YOUR BOOTS AND YOUR MOTORCYCLE argv\n"
                  "I'LL BE BACK 0\nYOU HAVE BEEN TERMINATED\n");
    expect_none(ts, &fx, "main args second");
    CHECK_STR(ts, ast_text(&fx),
              "(module \"m4.arnoldc\"\n"
              "  (main @1:1 (params argv) (returns (type i32))\n"
              "    (return @4:1 (int 0))))\n");
    compiler_free(&fx.c);

    /* a second one, one after a statement, a missing name */
    parse_t2(&fx, "IT'S SHOWTIME\n"
                  "I NEED YOUR CLOTHES YOUR BOOTS AND YOUR MOTORCYCLE a: []str\n"
                  "I NEED YOUR CLOTHES YOUR BOOTS AND YOUR MOTORCYCLE b: []str\n" /* 3: E0101 */
                  "TALK TO THE HAND 1\n"
                  "I NEED YOUR CLOTHES YOUR BOOTS AND YOUR MOTORCYCLE c: []str\n" /* 5: E0101 */
                  "YOU HAVE BEEN TERMINATED\n"
                  "IT'S SHOWTIME\n"
                  "TALK TO THE HAND 1\n"
                  "I NEED YOUR CLOTHES YOUR BOOTS AND YOUR MOTORCYCLE c: []str\n" /* 9: E0101 */
                  "YOU HAVE BEEN TERMINATED\n"
                  "IT'S SHOWTIME\n"
                  "I NEED YOUR CLOTHES YOUR BOOTS AND YOUR MOTORCYCLE\n"          /* 12: E0107 */
                  "I NEED YOUR CLOTHES YOUR BOOTS AND YOUR MOTORCYCLE x: [\n"     /* 13: E0112 */
                  "TALK TO THE HAND 1\n"
                  "YOU HAVE BEEN TERMINATED\n");
    {
        static const WantDiag want[] = {{DIAG_E0101, 3, 1}, {DIAG_E0101, 5, 1}, {DIAG_E0101, 9, 1},
                                        {DIAG_E0107, 12, 51}, {DIAG_E0112, 13, 56}};
        expect_diags(ts, &fx, want, 5, "main arg errors");
        CHECK(ts, diag_mentions(&fx, 0, "a second argument line"));
        CHECK(ts, diag_mentions(&fx, 1, "a second argument line"));
        CHECK(ts, diag_mentions(&fx, 2, "directly after `IT'S SHOWTIME`"));
        CHECK(ts, vec_len(fx.m->decls) == 3 && vec_len(fx.m->decls[0]->func.params) == 1 &&
                      vec_len(fx.m->decls[1]->func.params) == 0 && vec_len(fx.m->decls[2]->func.params) == 1);
    }
    compiler_free(&fx.c);

    /* --std=t1: E0109 (1.x main had no parameters) */
    parse_t1(&fx, "IT'S SHOWTIME\nI NEED YOUR CLOTHES YOUR BOOTS AND YOUR MOTORCYCLE args\nTALK TO THE HAND 1\n"
                  "YOU HAVE BEEN TERMINATED\n");
    expect_one(ts, &fx, DIAG_E0109, 2, 1, "t1 main args");
    CHECK(ts, main_len(&fx) == 1 && vec_len(main_func(&fx)->params) == 0);
    compiler_free(&fx.c);
}

/* ---- legacy interaction ------------------------------------------------------------------------------- */

static void test_legacy_interaction(TestState *ts) {
    Fixture fx;
    /* atom lists: @PLAIN ZERO is an atom in the default dialect; brackets
     * never are (E0106 with a hint); the minus rule is unchanged */
    parse_t2(&fx, "IT'S SHOWTIME\nDO IT NOW f a -1 @PLAIN ZERO\nDO IT NOW f a[0]\nDO IT NOW f a.len\n"
                  "TALK TO THE HAND 1\nYOU HAVE BEEN TERMINATED\n");
    {
        static const WantDiag want[] = {{DIAG_E0106, 3, 14}, {DIAG_E0106, 4, 14}};
        expect_diags(ts, &fx, want, 2, "atom lists");
        CHECK(ts, diag_mentions(&fx, 0, "expected an argument"));
        CHECK(ts, main_len(&fx) == 4);
        if (main_len(&fx) == 4) {
            const Expr *call = main_stmt(&fx, 0)->call.call;
            CHECK(ts, vec_len(call->call.args) == 3 && call->call.args[2]->kind == EXPR_ZERO &&
                          call->call.args[1]->kind == EXPR_INT && call->call.args[1]->int_lit.negative);
        }
    }
    compiler_free(&fx.c);

    /* --std=t1: @PLAIN ZERO in an atom list, the free statement, typed
     * pointers are all E0109; a 1.x program is untouched */
    parse_t1(&fx, "IT'S SHOWTIME\nDO IT NOW f @PLAIN ZERO\nYOU'VE JUST BEEN ERASED p\nGET YOUR ASS TO MARS *p\n"
                  "DO IT NOW f\nGET YOUR ASS TO MARS a[0]\nDO IT NOW f\nTALK TO THE HAND 1\nYOU HAVE BEEN TERMINATED\n");
    {
        static const WantDiag want[] = {{DIAG_E0109, 2, 13}, {DIAG_E0109, 3, 1}, {DIAG_E0109, 4, 22},
                                        {DIAG_E0109, 6, 23}};
        expect_diags(ts, &fx, want, 4, "t1 M4 statements");
        CHECK(ts, main_len(&fx) >= 1 && main_stmt(&fx, main_len(&fx) - 1)->kind == STMT_PRINT);
    }
    compiler_free(&fx.c);

    /* TWO WEEKS header words before `[` / `.` are names (what follows can
     * follow an operand); brackets in the header count like parentheses */
    parse_t2(&fx, "IT'S SHOWTIME\n"
                  "TWO WEEKS i FROM UNTIL[0] UNTIL FROM.len BY s[UNTIL]\n"
                  "CHILL\n"
                  "TWO WEEKS j FROM 0 UNTIL a.len\n"
                  "CHILL\n"
                  "TWO WEEKS k FROM *p UNTIL {1}[BY]\n"
                  "CHILL\n"
                  "YOU HAVE BEEN TERMINATED\n");
    expect_none(ts, &fx, "header words");
    CHECK_STR(ts, body_dump(&fx),
              "    (for @2:1 i (from (index (name UNTIL) (int 0))) (until (member (name FROM) len)) (by (index (name s) "
              "(name UNTIL))))\n"
              "    (for @4:1 j (from (int 0)) (until (member (name a) len)))\n"
              "    (for @6:1 k (from (unary deref (name p))) (until (index (brace (int 1)) (name BY))))");
    compiler_free(&fx.c);

    /* legacy slots in the default dialect take the new forms as expressions */
    parse_t2(&fx, "IT'S SHOWTIME\nHEY CHRISTMAS TREE x\nYOU SET US UP @PLAIN ZERO\nTALK TO THE HAND *p\n"
                  "BECAUSE I'M GOING TO SAY PLEASE p\nYOU HAVE NO RESPECT FOR LOGIC\nGET TO THE CHOPPER x\n"
                  "HERE IS MY INVITATION a[0]\nGET UP *p\nENOUGH TALK\nYOU HAVE BEEN TERMINATED\n");
    expect_none(ts, &fx, "legacy slots");
    CHECK_STR(ts, body_dump(&fx),
              "    (decl @2:1 x (zero))\n"
              "    (print @4:1 (unary deref (name p)))\n"
              "    (if @5:1 (name p)\n"
              "      (then))\n"
              "    (assign @7:1 chain (name x) (chain (index (name a) (int 0)) (add (unary deref (name p)))))");
    compiler_free(&fx.c);
}

/* ---- depth bounds -------------------------------------------------------------------------------------- */

/* `prefix` (n times) + `core` + `suffix` (n times) inside `line_prefix`. */
static const char *repeat_src(Arena *a, const char *line_prefix, const char *prefix, const char *core,
                              const char *suffix, const char *line_suffix, size_t n) {
    StrBuf sb;
    size_t i;
    strbuf_init(&sb, a);
    strbuf_puts(&sb, "IT'S SHOWTIME\n");
    strbuf_puts(&sb, line_prefix);
    for (i = 0; i < n; i++) strbuf_puts(&sb, prefix);
    strbuf_puts(&sb, core);
    for (i = 0; i < n; i++) strbuf_puts(&sb, suffix);
    strbuf_puts(&sb, line_suffix);
    strbuf_puts(&sb, "\nTALK TO THE HAND 1\nYOU HAVE BEEN TERMINATED\n");
    return strbuf_cstr(&sb);
}

static void test_depth(TestState *ts) {
    static const struct {
        const char *line, *prefix, *core, *suffix, *tail;
        bool ok; /* parses without a diagnostic (types) */
    } cases[] = {
        /* types are lists: 10^4 constructors parse, no E0111 */
        {"HEY CHRISTMAS TREE x: ", "[2]", "i32", "", "", true},
        {"HEY CHRISTMAS TREE x: ", "*", "i32", "", "", true},
        {"HEY CHRISTMAS TREE x: ", "POINT BLANK ", "i32", "", "", true},
        {"HEY CHRISTMAS TREE x: ", "[]*const ", "u8", "", "", true},
        {"HEY CHRISTMAS TREE x: ", "PHASED PLASMA RIFLE IN THE 1 WATT RANGE ", "u8", "", "", true},
        /* expressions: one E0111, no crash */
        {"TALK TO THE HAND ", "*", "p", "", "", false},
        {"TALK TO THE HAND ", "OPEN YOUR MIND ", "p", "", "", false},
        {"TALK TO THE HAND ", "& ", "p", "", "", false},
        {"TALK TO THE HAND ", "", "a", "[0]", "", false},
        {"TALK TO THE HAND ", "", "a", "[:]", "", false},
        {"TALK TO THE HAND ", "", "a", ".len", "", false},
        {"TALK TO THE HAND ", "{", "1", "}", "", false},
        {"TALK TO THE HAND ", "a[", "0", "]", "", false},
        {"TALK TO THE HAND ", "PUMPING IRON([", "1", "]u8)", "", false},
        {"GET TO THE CHOPPER ", "*", "p", "", " HERE IS MY INVITATION 1", false},
        {"GET TO THE CHOPPER ", "OPEN YOUR MIND ", "p", "", " HERE IS MY INVITATION 1", false},
        {"GET TO THE CHOPPER ", "", "a", "[0]", " HERE IS MY INVITATION 1", false},
        {"YOU'VE JUST BEEN ERASED ", "(", "p", ")", "", false},
        {"GET YOUR ASS TO MARS ", "*", "p", "", "", false},
    };
    size_t i;
    for (i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        Fixture fx;
        Arena a;
        const char *src;
        arena_init(&a, 0);
        src = repeat_src(&a, cases[i].line, cases[i].prefix, cases[i].core, cases[i].suffix, cases[i].tail, 10000);
        parse_t2(&fx, src);
        if (cases[i].ok) {
            expect_none(ts, &fx, cases[i].prefix);
        } else {
            if (!(ndiags(&fx) >= 1 && fx.c.diag.diags[0]->code == DIAG_E0111))
                fprintf(stderr, "depth case %zu (%s): %s\n", i, cases[i].prefix, all_diags(&fx));
            CHECK(ts, ndiags(&fx) >= 1 && fx.c.diag.diags[0]->code == DIAG_E0111);
            /* reported once for the line (MARS: a second error for the
             * missing DO IT NOW on the next line is fine) */
            CHECK(ts, ndiags(&fx) == 1 || fx.c.diag.diags[1]->code != DIAG_E0111);
        }
        /* the next line is parsed */
        CHECK(ts, main_len(&fx) >= 1 && main_stmt(&fx, main_len(&fx) - 1)->kind == STMT_PRINT);
        if (cases[i].ok) {
            /* and the dump of a deep type works (a loop, not recursion) */
            const char *dump = ast_text(&fx);
            CHECK(ts, strlen(dump) > 10000);
        }
        compiler_free(&fx.c);
        arena_free(&a);
    }
    /* just below the limit is fine */
    {
        Fixture fx;
        Arena a;
        arena_init(&a, 0);
        parse_t2(&fx, repeat_src(&a, "TALK TO THE HAND ", "*", "p", "", "", 900));
        expect_none(ts, &fx, "900 derefs");
        compiler_free(&fx.c);
        parse_t2(&fx, repeat_src(&a, "GET TO THE CHOPPER ", "*", "p", "", " HERE IS MY INVITATION 1", 900));
        expect_none(ts, &fx, "900 lvalue derefs");
        compiler_free(&fx.c);
        parse_t2(&fx, repeat_src(&a, "TALK TO THE HAND ", "{", "", "}", "", 900));
        expect_none(ts, &fx, "900 braces");
        compiler_free(&fx.c);
        arena_free(&a);
    }
}

/* ---- declaim ------------------------------------------------------------------------------------------- */

static void test_declaim_m4(TestState *ts) {
    Fixture fx;
    StrBuf sb;
    const char *out;
    parse_t2(&fx, "IT'S SHOWTIME\n"
                  "I NEED YOUR CLOTHES YOUR BOOTS AND YOUR MOTORCYCLE args: []str\n"
                  "HEY CHRISTMAS TREE p: *const [2]u8 YOU SET US UP &a\n"
                  "GET TO THE CHOPPER *q HERE IS MY INVITATION a[1] GET UP s.len\n"
                  "YOU'VE JUST BEEN ERASED q\n"
                  "TALK TO THE HAND @PLAIN ZERO, PUMPING IRON(u8), REMEMBER IT FOR YOU WHOLESALE(u8, 2), {1}, s[1:]\n"
                  "YOU HAVE BEEN TERMINATED\n");
    expect_none(ts, &fx, "declaim source");
    strbuf_init(&sb, &fx.c.arena);
    declaim_text(&fx.c, fx.m, &sb);
    out = strbuf_cstr(&sb);
    CHECK(ts, strstr(out, "POINT BLANK") != NULL);
    CHECK(ts, strstr(out, "EVERYTHING FREEZES") != NULL);
    CHECK(ts, strstr(out, "PHASED PLASMA RIFLE IN THE") != NULL);
    CHECK(ts, strstr(out, "SARAH CONNOR") != NULL);
    CHECK(ts, strstr(out, "OPEN YOUR MIND") != NULL);
    CHECK(ts, strstr(out, "YOU'VE JUST BEEN ERASED") != NULL);
    CHECK(ts, strstr(out, "@PLAIN ZERO") != NULL);
    CHECK(ts, strstr(out, "PUMPING IRON") != NULL);
    CHECK(ts, strstr(out, "REMEMBER IT FOR YOU WHOLESALE") != NULL);
    compiler_free(&fx.c);
}

int main(void) {
    TestState ts = {0, 0};
    test_type_forms(&ts);
    test_type_spans(&ts);
    test_type_contexts(&ts);
    test_type_errors(&ts);
    test_expr_forms(&ts);
    test_expr_spans(&ts);
    test_expr_errors(&ts);
    test_symbols(&ts);
    test_lvalues(&ts);
    test_lvalue_errors(&ts);
    test_main_args(&ts);
    test_legacy_interaction(&ts);
    test_depth(&ts);
    test_declaim_m4(&ts);
    printf("test_parse_m4: %d checks, %d failures\n", ts.checks, ts.failures);
    return ts.failures ? 1 : 0;
}
