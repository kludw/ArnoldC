/* test_parse_m5.c - unit tests for the M5 parser ("I'M A CYBERNETIC
 * ORGANISM": records, unions, enums, typedefs, function types and values;
 * grammar in src/front/parse_expr.h "M5 GRAMMAR" and "M5 PARSER NOTES",
 * parse.c, parse_type.c, parse_expr.c, parse_legacy.c).
 *
 *   - the four AST goldens of the M5 exit (§8): `I'M A COP YOU IDIOT(fn(i32)
 *     void, x)`, `I'M A COP YOU IDIOT(T, T{...})`, an opaque record line
 *     followed directly by a global HEY CHRISTMAS TREE, and an enum with
 *     members named CHILL and BULLSHIT (also as end-to-end .ast sidecars in
 *     tests/lang/m5/golden);
 *   - every declaration form: struct (both openers), union, anonymous
 *     members (nested), opaque records, enums (base, values, phrase-word
 *     members), typedefs, @packed / @align lines before records, members,
 *     globals and locals; AstModule.types holds them (never decls /
 *     globals); spans;
 *   - declaration errors with recovery: E0123 E0124 E0125 E0126 E0127 E0103
 *     E0104 E0107 E0110 E0111 E0114 (M6: E0101 for a malformed extern form,
 *     whose valid forms test_parse_m6.c covers);
 *   - fn types (nesting inside arrays, pointers, slices, qualifiers, fn
 *     results and parameters) and their errors E0129 E0101 E0113 E0199;
 *     `fn` stays an ordinary name outside a type;
 *   - composite literals (typed, untyped, positional, named, nested, empty,
 *     trailing comma, `Name {` vs `Name` + newline) and E0128;
 *   - postfix chains: calls of any operand, member / index / call /
 *     literal chains, and their precedence against the prefix operators;
 *   - member words after `.` (CHILL, BULLSHIT, the first word of a phrase
 *     with the rest re-lexed) and E0107;
 *   - @align_of / @offset_of (paths), attributes in expressions (E0127;
 *     M6: E0618 for @export), later intrinsics (E0199), unknown ones
 *     (E0009);
 *   - `DO IT NOW <postfix>` call statements (with and without GET YOUR ASS
 *     TO MARS) and E0101 for a postfix that is not a call; legacy call forms
 *     unchanged;
 *   - lvalues with fields and calls;
 *   - --std=t1: every M5 form is one E0109 and parsing goes on;
 *   - depth bounds: 10^4-long fn result chains and typedef chains parse,
 *     10^4-deep fn parameter lists, composite literals and call chains give
 *     one E0111, anonymous members deeper than MAX_ANON_DEPTH one E0111;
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

static AstModule *parse_std(Fixture *fx, const char *text, LangStd std) {
    Options o;
    options_init(&o);
    o.plain = true;
    o.color = COLOR_NEVER;
    o.error_limit = 0;
    o.std = std;
    compiler_init(&fx->c, &o);
    fx->src = source_add(&fx->c.sources, "m5.arnoldc", text, strlen(text));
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

/* ---- the M5 exit goldens -------------------------------------------------------------- */

static void test_exit_goldens(TestState *ts) {
    Fixture fx;
    /* 1. a cast to a function type */
    CHECK_STR(ts,
              module_of(ts, &fx,
                        "IT'S SHOWTIME\n"
                        "HEY CHRISTMAS TREE x: *void\n"
                        "HEY CHRISTMAS TREE f: fn(i32) void YOU SET US UP I'M A COP YOU IDIOT(fn(i32) void, x)\n"
                        "YOU HAVE BEEN TERMINATED\n"),
              "(module \"m5.arnoldc\"\n"
              "  (main @1:1\n"
              "    (decl @2:1 x (ptr (type void)))\n"
              "    (decl @3:1 f (fn ((type i32)) (type void)) (cast (fn ((type i32)) (type void)) (name x)))))\n");
    compiler_free(&fx.c);
    /* 2. an identity cast of a composite literal */
    CHECK_STR(ts,
              module_of(ts, &fx,
                        "I'M A CYBERNETIC ORGANISM T\n"
                        "    HEY CHRISTMAS TREE a: i32\n"
                        "    HEY CHRISTMAS TREE b: i32\n"
                        "LIVING TISSUE OVER A METAL ENDOSKELETON\n"
                        "IT'S SHOWTIME\n"
                        "TALK TO THE HAND I'M A COP YOU IDIOT(T, T{1, 2}).b, I'M A COP YOU IDIOT(T, T{b: 3, a: 4}).a\n"
                        "YOU HAVE BEEN TERMINATED\n"),
              "(module \"m5.arnoldc\"\n"
              "  (struct @1:1 T\n"
              "    (field @2:5 a (type i32))\n"
              "    (field @3:5 b (type i32)))\n"
              "  (main @5:1\n"
              "    (print @6:1 (member (cast (type T) (brace T (int 1) (int 2))) b) (member (cast (type T) (brace T "
              "(named b (int 3)) (named a (int 4)))) a))))\n");
    compiler_free(&fx.c);
    /* 3. an opaque record line followed directly by a global: two
     * declarations (the opaque line has no body and no closer) */
    CHECK_STR(ts,
              module_of(ts, &fx,
                        "I'M A FRIEND OF SARAH CONNOR I'M A CYBERNETIC ORGANISM FILE\n"
                        "HEY CHRISTMAS TREE g: *FILE\n"
                        "I'M A FRIEND OF SARAH CONNOR WE'RE TWINS Blob\n"
                        "HEY CHRISTMAS TREE b: **Blob YOU SET US UP @PLAIN ZERO\n"
                        "IT'S SHOWTIME\n"
                        "YOU HAVE BEEN TERMINATED\n"),
              "(module \"m5.arnoldc\"\n"
              "  (opaque struct @1:1 FILE)\n"
              "  (global @2:1 g (ptr (type FILE)))\n"
              "  (opaque union @3:1 Blob)\n"
              "  (global @4:1 b (ptr (ptr (type Blob))) (zero))\n"
              "  (main @5:1))\n");
    CHECK(ts, vec_len(fx.m->types) == 2 && vec_len(fx.m->globals) == 2);
    if (vec_len(fx.m->types) == 2) {
        const RecordDecl *r = &fx.m->types[0]->record;
        CHECK(ts, fx.m->types[0]->kind == DECL_RECORD && r->opaque && !r->is_union);
        CHECK(ts, r->opener == TK_IM_A_CYBERNETIC_ORGANISM && vec_len(r->fields) == 0);
        CHECK(ts, span_at(&fx, r->extern_span, 1, 1, 28) && span_at(&fx, r->open_span, 1, 30, 25));
        CHECK(ts, span_is_none(r->close_span));
        CHECK(ts, span_at(&fx, fx.m->types[0]->span, 1, 1, 59));
        CHECK(ts, fx.m->types[1]->record.opaque && fx.m->types[1]->record.is_union);
    }
    compiler_free(&fx.c);
    /* 4. an enum with members named CHILL and BULLSHIT (soft keywords), and
     * Mood.CHILL / Mood.BULLSHIT, also around the ternary's BULLSHIT */
    CHECK_STR(ts,
              module_of(ts, &fx,
                        "CRUSH YOUR ENEMIES Mood: u8\n"
                        "    CHILL\n"
                        "    BULLSHIT YOU SET US UP 3\n"
                        "    ANGRY\n"
                        "HEAR THE LAMENTATION OF THEIR WOMEN\n"
                        "IT'S SHOWTIME\n"
                        "HEY CHRISTMAS TREE m: Mood YOU SET US UP Mood.BULLSHIT\n"
                        "TALK TO THE HAND IF IT BLEEDS m == Mood.CHILL WE CAN KILL IT Mood.BULLSHIT BULLSHIT Mood.CHILL\n"
                        "YOU HAVE BEEN TERMINATED\n"),
              "(module \"m5.arnoldc\"\n"
              "  (enum @1:1 Mood (type u8)\n"
              "    (member @2:5 CHILL)\n"
              "    (member @3:5 BULLSHIT (int 3))\n"
              "    (member @4:5 ANGRY))\n"
              "  (main @6:1\n"
              "    (decl @7:1 m (type Mood) (member (name Mood) BULLSHIT))\n"
              "    (print @8:1 (ternary (binary eq (name m) (member (name Mood) CHILL)) (member (name Mood) BULLSHIT) "
              "(member (name Mood) CHILL)))))\n");
    if (vec_len(fx.m->types) == 1) {
        const EnumDecl *en = &fx.m->types[0]->enum_;
        CHECK(ts, fx.m->types[0]->kind == DECL_ENUM && vec_len(en->members) == 3);
        CHECK(ts, span_at(&fx, en->open_span, 1, 1, 18) && span_at(&fx, en->close_span, 5, 1, 35));
        CHECK(ts, en->members[1].value && span_at(&fx, en->members[1].set_span, 3, 14, 13));
        CHECK(ts, span_at(&fx, en->members[1].span, 3, 5, 24) && span_is_none(en->members[0].set_span));
    }
    compiler_free(&fx.c);
}

/* ---- declarations -------------------------------------------------------------------------- */

static void test_record_decls(TestState *ts) {
    Fixture fx;
    CHECK_STR(ts,
              module_of(ts, &fx,
                        "@packed\n"
                        "\n"
                        "// a comment between the attributes\n"
                        "@align(2 GET UP 6)\n"
                        "I'M A CYBERNETIC ORGANISM S\n"
                        "    SHUT UP a comment line in a body\n"
                        "    HEY CHRISTMAS TREE a: [4]u8 // and one after a member\n"
                        "\n"
                        "    @align(16)\n"
                        "    HEY CHRISTMAS TREE b: *S\n"
                        "    WE'RE TWINS\n"
                        "        HEY CHRISTMAS TREE c: f64\n"
                        "        I'M A CYBERNETIC ORGANISM\n"
                        "            HEY CHRISTMAS TREE CHILL: u8\n"
                        "            HEY CHRISTMAS TREE len: usize\n"
                        "        LIVING TISSUE OVER A METAL ENDOSKELETON\n"
                        "    WE'RE BASICALLY THE SAME\n"
                        "LIVING TISSUE OVER A METAL ENDOSKELETON\n"
                        "WE'RE TWINS U\n"
                        "    HEY CHRISTMAS TREE i: i64\n"
                        "    HEY CHRISTMAS TREE cb: fn(*S) []str\n"
                        "WE'RE BASICALLY THE SAME\n"
                        "IT'S SHOWTIME\n"
                        "YOU HAVE BEEN TERMINATED\n"),
              "(module \"m5.arnoldc\"\n"
              "  (struct @5:1 S packed (align (binary add (int 2) (int 6)))\n"
              "    (field @7:5 a (array (int 4) (type u8)))\n"
              "    (field @10:5 b (align (int 16)) (ptr (type S)))\n"
              "    (anon union @11:5\n"
              "      (field @12:9 c (type f64))\n"
              "      (anon struct @13:9\n"
              "        (field @14:13 CHILL (type u8))\n"
              "        (field @15:13 len (type usize)))))\n"
              "  (union @19:1 U\n"
              "    (field @20:5 i (type i64))\n"
              "    (field @21:5 cb (fn ((ptr (type S))) (slice (type str)))))\n"
              "  (main @23:1))\n");
    CHECK(ts, vec_len(fx.m->types) == 2 && vec_len(fx.m->decls) == 1 && vec_len(fx.m->globals) == 0);
    if (vec_len(fx.m->types) == 2) {
        const RecordDecl *s = &fx.m->types[0]->record, *u = &fx.m->types[1]->record;
        CHECK(ts, !s->is_union && s->opener == TK_IM_A_CYBERNETIC_ORGANISM && !s->opaque && s->depth == 0);
        CHECK(ts, s->attrs.packed && s->attrs.align && span_at(&fx, s->attrs.packed_span, 1, 1, 7));
        CHECK(ts, span_at(&fx, s->attrs.align_span, 4, 1, 18));
        CHECK(ts, span_at(&fx, fx.m->types[0]->span, 5, 1, 27) && span_at(&fx, s->open_span, 5, 1, 25));
        CHECK(ts, span_at(&fx, s->close_span, 18, 1, 39) && span_is_none(s->extern_span));
        CHECK(ts, vec_len(s->fields) == 3);
        if (vec_len(s->fields) == 3) {
            const FieldDecl *a = &s->fields[0], *b = &s->fields[1], *an = &s->fields[2];
            CHECK(ts, span_at(&fx, a->span, 7, 5, 27) && span_at(&fx, a->colon_span, 7, 25, 1) && !a->anon);
            CHECK(ts, b->attrs.align && !b->attrs.packed && span_at(&fx, b->attrs.align_span, 9, 5, 10));
            CHECK(ts, an->anon && !an->type && !an->name.name && span_at(&fx, an->span, 11, 5, 11));
            if (an->anon) {
                CHECK(ts, an->anon->is_union && an->anon->depth == 1 && !an->anon->name.name);
                CHECK(ts, span_at(&fx, an->anon->close_span, 17, 5, 24));
                CHECK(ts, vec_len(an->anon->fields) == 2 && an->anon->fields[1].anon &&
                              an->anon->fields[1].anon->depth == 2 && !an->anon->fields[1].anon->is_union);
            }
        }
        CHECK(ts, u->is_union && u->opener == TK_WERE_TWINS && !u->attrs.packed && !u->attrs.align);
    }
    compiler_free(&fx.c);

    /* declarations may come in any order, between functions and globals */
    CHECK_STR(ts,
              module_of(ts, &fx,
                        "LISTEN TO ME VERY CAREFULLY f(p: Pair) GIVE THESE PEOPLE AIR Num\n"
                        "    I'LL BE BACK p.a\n"
                        "HASTA LA VISTA, BABY\n"
                        "IF I'M NOT ME THEN WHO THE HELL AM I Num: i64\n"
                        "HEY CHRISTMAS TREE g: Pair\n"
                        "I'M A CYBERNETIC ORGANISM Pair\n"
                        "    HEY CHRISTMAS TREE a: Num\n"
                        "LIVING TISSUE OVER A METAL ENDOSKELETON\n"
                        "IT CAN'T BE BARGAINED WITH K: Num YOU SET US UP 2\n"
                        "IT'S SHOWTIME\n"
                        "YOU HAVE BEEN TERMINATED\n"),
              "(module \"m5.arnoldc\"\n"
              "  (func @1:1 f (params (p (type Pair))) (returns (type Num)) compact\n"
              "    (return @2:5 (member (name p) a)))\n"
              "  (typedef @4:1 Num (type i64))\n"
              "  (global @5:1 g (type Pair))\n"
              "  (struct @6:1 Pair\n"
              "    (field @7:5 a (type Num)))\n"
              "  (const @9:1 K (type Num) (int 2))\n"
              "  (main @10:1))\n");
    compiler_free(&fx.c);
}

static void test_enum_typedef_decls(TestState *ts) {
    Fixture fx;
    /* members: identifiers, soft keywords, values (full expressions), blank
     * and comment lines; names that start phrases elsewhere (GET, KNOCK,
     * STICK, HEAR) are plain identifiers on their own */
    CHECK_STR(ts,
              module_of(ts, &fx,
                        "CRUSH YOUR ENEMIES Color\n"
                        "    RED\n"
                        "\n"
                        "    GREEN YOU SET US UP RED GET UP 10 // after RED\n"
                        "    SHUT UP a comment line\n"
                        "    GET\n"
                        "    KNOCK YOU SET US UP I'M A COP YOU IDIOT(i32, 'k')\n"
                        "    STICK\n"
                        "    HEAR YOU SET US UP -1\n"
                        "    BULLSHIT\n"
                        "HEAR THE LAMENTATION OF THEIR WOMEN\n"
                        "IF I'M NOT ME THEN WHO THE HELL AM I Callback: fn(Color, *const u8) fn() void\n"
                        "IF I'M NOT ME THEN WHO THE HELL AM I Grid: [3][3]EVERYTHING FREEZES Color\n"
                        "IT'S SHOWTIME\n"
                        "YOU HAVE BEEN TERMINATED\n"),
              "(module \"m5.arnoldc\"\n"
              "  (enum @1:1 Color\n"
              "    (member @2:5 RED)\n"
              "    (member @4:5 GREEN (binary add (name RED) (int 10)))\n"
              "    (member @6:5 GET)\n"
              "    (member @7:5 KNOCK (cast (type i32) (char 107)))\n"
              "    (member @8:5 STICK)\n"
              "    (member @9:5 HEAR (int -1))\n"
              "    (member @10:5 BULLSHIT))\n"
              "  (typedef @12:1 Callback (fn ((type Color) (ptr (qual const (type u8)))) (fn () (type void))))\n"
              "  (typedef @13:1 Grid (array (int 3) (array (int 3) (qual const EVERYTHING_FREEZES (type Color)))))\n"
              "  (main @14:1))\n");
    if (vec_len(fx.m->types) == 3) {
        const EnumDecl *en = &fx.m->types[0]->enum_;
        const TypedefDecl *td = &fx.m->types[1]->typedef_;
        CHECK(ts, en->base == NULL && span_is_none(en->colon_span) && vec_len(en->members) == 7);
        CHECK(ts, span_at(&fx, fx.m->types[0]->span, 1, 1, 24));
        CHECK(ts, fx.m->types[1]->kind == DECL_TYPEDEF && span_at(&fx, td->kw_span, 12, 1, 36));
        CHECK(ts, span_at(&fx, td->colon_span, 12, 46, 1) && td->target && td->target->kind == TYPEX_FN);
        CHECK(ts, span_at(&fx, fx.m->types[1]->span, 12, 1, 77));
    }
    compiler_free(&fx.c);
}

static void test_local_attrs(TestState *ts) {
    Fixture fx;
    CHECK_STR(ts,
              body_of(ts, &fx,
                      "@align(16)\n"
                      "HEY CHRISTMAS TREE buf: [64]u8\n"
                      "@align(8)\n"
                      "// a comment\n"
                      "HEY CHRISTMAS TREE n\n"
                      "YOU SET US UP 3\n"
                      "HEY CHRISTMAS TREE plain: i32"),
              "    (decl @3:1 buf (align (int 16)) (array (int 64) (type u8)))\n"
              "    (decl @6:1 n (align (int 8)) (int 3))\n"
              "    (decl @8:1 plain (type i32))");
    if (main_len(&fx) == 3) {
        const VarDecl *v = &main_stmt(&fx, 0)->decl;
        CHECK(ts, v->attrs.align && !v->attrs.packed && span_at(&fx, v->attrs.align_span, 2, 1, 10));
        CHECK(ts, !main_stmt(&fx, 2)->decl.attrs.align);
    }
    compiler_free(&fx.c);
    /* a global */
    parse_t2(&fx, "@align(32)\nHEY CHRISTMAS TREE g: i8\nIT'S SHOWTIME\nYOU HAVE BEEN TERMINATED\n");
    expect_none(ts, &fx, "global attrs");
    CHECK(ts, vec_len(fx.m->globals) == 1 && fx.m->globals[0]->var.attrs.align != NULL);
    compiler_free(&fx.c);
}

static void test_decl_errors(TestState *ts) {
    Fixture fx;
    /* record bodies */
    parse_t2(&fx, "I'M A CYBERNETIC ORGANISM P\n"                     /* 1 */
                  "    HEY CHRISTMAS TREE x\n"                        /* 2: E0123 no type */
                  "    YOU SET US UP 1\n"                             /* 3: (the same member) */
                  "    HEY CHRISTMAS TREE y: i32 YOU SET US UP 3\n"   /* 4: E0123 kept */
                  "    HEY CHRISTMAS TREE z: i32\n"                   /* 5 */
                  "    YOU SET US UP 4\n"                             /* 6: E0123 two-line */
                  "    TALK TO THE HAND 1\n"                          /* 7: E0124 */
                  "    STICK AROUND x\n"                              /* 8: E0124, block skipped */
                  "        HEY CHRISTMAS TREE q: i32\n"               /* 9 */
                  "    CHILL\n"                                       /* 10 */
                  "    @packed\n"                                     /* 11: E0127 */
                  "    HEY CHRISTMAS TREE w: u8\n"                    /* 12 */
                  "    WE'RE TWINS Inner\n"                           /* 13: E0126 */
                  "        HEY CHRISTMAS TREE v: u8\n"                /* 14 */
                  "    WE'RE BASICALLY THE SAME\n"                          /* 15 */
                  "    @align(4)\n"                                   /* 16: E0127 anonymous */
                  "    I'M A CYBERNETIC ORGANISM\n"                   /* 17 */
                  "        HEY CHRISTMAS TREE u: u8\n"                /* 18 */
                  "    LIVING TISSUE OVER A METAL ENDOSKELETON\n"     /* 19 */
                  "    IT CAN'T BE BARGAINED WITH K YOU SET US UP 1\n"            /* 20: E0124 */
                  "    @align(8)\n"                                   /* 21: E0127 */
                  "WE'RE BASICALLY THE SAME\n"                             /* 22: E0104 */
                  "IT'S SHOWTIME\n"
                  "YOU HAVE BEEN TERMINATED\n");
    {
        static const WantDiag want[] = {
            {DIAG_E0123, 2, 25}, {DIAG_E0123, 4, 31}, {DIAG_E0123, 6, 5},  {DIAG_E0124, 7, 5},
            {DIAG_E0124, 8, 5},  {DIAG_E0127, 11, 5}, {DIAG_E0126, 13, 5}, {DIAG_E0127, 16, 5},
            {DIAG_E0124, 20, 5}, {DIAG_E0127, 21, 5}, {DIAG_E0104, 22, 1},
        };
        expect_diags(ts, &fx, want, sizeof want / sizeof want[0], "record body errors");
        if (ndiags(&fx) == sizeof want / sizeof want[0]) {
            CHECK(ts, diag_mentions(&fx, 0, "needs a type"));
            CHECK(ts, diag_mentions(&fx, 1, "initialiser"));
            CHECK(ts, diag_mentions(&fx, 2, "initialiser"));
            CHECK(ts, diag_mentions(&fx, 3, "member line"));
            CHECK(ts, diag_mentions(&fx, 6, "inside a record body") && has_fixit(&fx, 6, ""));
            CHECK(ts, diag_mentions(&fx, 7, "anonymous"));
            CHECK(ts, diag_mentions(&fx, 8, "constants"));
            CHECK(ts, diag_mentions(&fx, 9, "`@align(n)`"));
            CHECK(ts, has_fixit(&fx, 10, "LIVING TISSUE OVER A METAL ENDOSKELETON"));
        }
    }
    /* the record was still built: y, z, w, the two anonymous members */
    CHECK(ts, vec_len(fx.m->types) == 1 && vec_len(fx.m->types[0]->record.fields) == 5);
    CHECK(ts, main_func(&fx) != NULL);
    compiler_free(&fx.c);

    /* unclosed and mismatched closers, nested */
    parse_t2(&fx, "I'M A CYBERNETIC ORGANISM A\n"           /* 1: E0103 at 3 */
                  "    HEY CHRISTMAS TREE x: i32\n"
                  "CRUSH YOUR ENEMIES E\n"                   /* 3 */
                  "    X\n"
                  "LIVING TISSUE OVER A METAL ENDOSKELETON\n" /* 5: E0104 */
                  "I'M A CYBERNETIC ORGANISM B\n"
                  "    WE'RE TWINS\n"                         /* 7: E0103 at 9 */
                  "        HEY CHRISTMAS TREE y: i32\n"
                  "LIVING TISSUE OVER A METAL ENDOSKELETON\n" /* 9: closes B */
                  "WE'RE TWINS C\n"                           /* 10: E0103 at EOF */
                  "    HEY CHRISTMAS TREE z: i32\n");
    {
        static const WantDiag want[] = {{DIAG_E0103, 1, 1}, {DIAG_E0104, 5, 1}, {DIAG_E0103, 7, 5}, {DIAG_E0103, 10, 1}};
        expect_diags(ts, &fx, want, 4, "unclosed type bodies");
        if (ndiags(&fx) == 4) {
            CHECK(ts, diag_mentions(&fx, 0, "LIVING TISSUE OVER A METAL ENDOSKELETON"));
            CHECK(ts, has_fixit(&fx, 1, "HEAR THE LAMENTATION OF THEIR WOMEN"));
            CHECK(ts, diag_mentions(&fx, 2, "WE'RE BASICALLY THE SAME"));
            CHECK(ts, diag_mentions(&fx, 3, "end of file"));
        }
    }
    CHECK(ts, vec_len(fx.m->types) == 4);
    compiler_free(&fx.c);

    /* enum bodies */
    parse_t2(&fx, "CRUSH YOUR ENEMIES E: u8\n"         /* 1 */
                  "    A YOU SET US UP 1\n"
                  "    B C\n"                          /* 3: E0125 */
                  "    1\n"                            /* 4: E0125 */
                  "    GET UP\n"                       /* 5: E0125 (GET, then UP) */
                  "    I'M A COP YOU IDIOT\n"          /* 6: E0125 (I'M is no word) */
                  "    D YOU SET US UP\n"              /* 7: E0112 */
                  "    @align(2)\n"                    /* 8: E0127 */
                  "HEAR THE LAMENTATION OF THEIR WOMAN\n" /* 9: E0110, recovered */
                  "CRUSH YOUR ENEMIES\n"               /* 10: E0107, body parsed */
                  "    Z\n"
                  "HEAR THE LAMENTATION OF THEIR WOMEN\n"
                  "IT'S SHOWTIME\n"
                  "YOU HAVE BEEN TERMINATED\n");
    {
        static const WantDiag want[] = {{DIAG_E0125, 3, 7},  {DIAG_E0125, 4, 5},  {DIAG_E0125, 5, 9},
                                        {DIAG_E0125, 6, 5},  {DIAG_E0112, 7, 20}, {DIAG_E0127, 8, 5},
                                        {DIAG_E0110, 9, 1},  {DIAG_E0107, 10, 19}};
        expect_diags(ts, &fx, want, sizeof want / sizeof want[0], "enum body errors");
        if (ndiags(&fx) == sizeof want / sizeof want[0]) {
            CHECK(ts, diag_mentions(&fx, 0, "after the enum member `B`"));
            CHECK(ts, diag_mentions(&fx, 3, "single word"));
        }
    }
    /* A, B, GET, D; the nameless enum is not stored */
    CHECK(ts, vec_len(fx.m->types) == 1 && vec_len(fx.m->types[0]->enum_.members) == 4);
    CHECK(ts, main_func(&fx) != NULL);
    compiler_free(&fx.c);

    /* typedefs, opaque lines, extern forms, misplaced attributes, names */
    parse_t2(&fx, "IF I'M NOT ME THEN WHO THE HELL AM I T\n"                  /* 1: E0114 */
                  "IF I'M NOT ME THEN WHO THE HELL AM I U: \n"                /* 2: E0114 */
                  "I'M A FRIEND OF SARAH CONNOR LISTEN TO ME VERY CAREFULLY f\n" /* 3: E0101 (M6) */
                  "I'M A FRIEND OF SARAH CONNOR HEY CHRISTMAS TREE v: i32\n"  /* 4: E0101 (M6) */
                  "I'M A FRIEND OF SARAH CONNOR WE'RE TWINS H extra\n"        /* 5: E0102 */
                  "@align(4)\n"                                               /* 6: E0127 */
                  "LISTEN TO ME VERY CAREFULLY g\n"
                  "HASTA LA VISTA, BABY\n"
                  "@packed\n"                                                 /* 9: E0127 */
                  "HEY CHRISTMAS TREE w: i32\n"
                  "@packed\n"                                                 /* 11: E0127 */
                  "CRUSH YOUR ENEMIES E\n"
                  "    A\n"
                  "HEAR THE LAMENTATION OF THEIR WOMEN\n"
                  "@align\n"                                                  /* 15: E0101 */
                  "@packed\n"
                  "@packed\n"                                                 /* 17: E0127 twice */
                  "@align(1)\n"
                  "@align(2)\n"                                               /* 19: E0127 twice */
                  "WE'RE TWINS R\n"
                  "    HEY CHRISTMAS TREE r: u8\n"
                  "WE'RE BASICALLY THE SAME\n"
                  "@align(4)\n"                                               /* 23: E0127 at EOF */
                  "\n");
    {
        static const WantDiag want[] = {{DIAG_E0114, 1, 39},  {DIAG_E0114, 2, 40},  {DIAG_E0101, 3, 30},
                                        {DIAG_E0101, 4, 30},  {DIAG_E0102, 5, 44},  {DIAG_E0127, 6, 1},
                                        {DIAG_E0127, 9, 1},   {DIAG_E0127, 11, 1},  {DIAG_E0101, 15, 7},
                                        {DIAG_E0127, 17, 1},  {DIAG_E0127, 19, 1},  {DIAG_E0127, 23, 1}};
        expect_diags(ts, &fx, want, sizeof want / sizeof want[0], "typedef / opaque / attribute errors");
        if (ndiags(&fx) == sizeof want / sizeof want[0]) {
            CHECK(ts, diag_mentions(&fx, 2, "an extern is written without `LISTEN TO ME VERY CAREFULLY`"));
            CHECK(ts, diag_mentions(&fx, 7, "`@packed` must be directly before a record"));
            CHECK(ts, diag_mentions(&fx, 9, "written twice") && has_fixit(&fx, 9, ""));
            CHECK(ts, diag_mentions(&fx, 11, "end of file"));
        }
    }
    /* H, E (its attribute dropped), R (packed, align 1) */
    CHECK(ts, vec_len(fx.m->types) == 3);
    if (vec_len(fx.m->types) == 3) {
        const RecordDecl *r = &fx.m->types[2]->record;
        CHECK(ts, r->attrs.packed && r->attrs.align && r->attrs.align->int_lit.magnitude == 1);
        CHECK(ts, span_at(&fx, r->attrs.packed_span, 16, 1, 7));
    }
    CHECK(ts, vec_len(fx.m->globals) == 1 && !fx.m->globals[0]->var.attrs.packed);
    compiler_free(&fx.c);

    /* missing names */
    parse_t2(&fx, "I'M A CYBERNETIC ORGANISM\n"          /* 1: E0107, body parsed */
                  "    HEY CHRISTMAS TREE x: i32\n"
                  "LIVING TISSUE OVER A METAL ENDOSKELETON\n"
                  "WE'RE TWINS GET UP\n"                 /* 4: E0107 */
                  "WE'RE BASICALLY THE SAME\n"
                  "IF I'M NOT ME THEN WHO THE HELL AM I 5: i32\n" /* 6: E0107 */
                  "IT'S SHOWTIME\n"
                  "YOU HAVE BEEN TERMINATED\n");
    {
        static const WantDiag want[] = {{DIAG_E0107, 1, 26}, {DIAG_E0107, 4, 13}, {DIAG_E0107, 6, 38}};
        expect_diags(ts, &fx, want, 3, "missing type names");
    }
    CHECK(ts, vec_len(fx.m->types) == 0 && main_func(&fx) != NULL);
    compiler_free(&fx.c);
}

/* type declarations inside a function body: E0126 once, the whole
 * declaration skipped, the function goes on */
static void test_local_type_decls(TestState *ts) {
    Fixture fx;
    parse_t2(&fx, "IT'S SHOWTIME\n"
                  "I'M A CYBERNETIC ORGANISM P\n"                 /* 2: E0126 */
                  "    HEY CHRISTMAS TREE x: i32\n"
                  "    WE'RE TWINS\n"
                  "        HEY CHRISTMAS TREE y: i32\n"
                  "    WE'RE BASICALLY THE SAME\n"
                  "LIVING TISSUE OVER A METAL ENDOSKELETON\n"
                  "TALK TO THE HAND 1\n"
                  "CRUSH YOUR ENEMIES E\n"                        /* 9: E0126 */
                  "    CHILL\n"
                  "    BULLSHIT\n"
                  "HEAR THE LAMENTATION OF THEIR WOMEN\n"
                  "TALK TO THE HAND 2\n"
                  "IF I'M NOT ME THEN WHO THE HELL AM I T: i32\n" /* 14: E0126 */
                  "I'M A FRIEND OF SARAH CONNOR WE'RE TWINS U\n"  /* 15: E0126 */
                  "WE'RE TWINS\n"                                 /* 16: E0126 nameless */
                  "WE'RE BASICALLY THE SAME\n"
                  "LIVING TISSUE OVER A METAL ENDOSKELETON\n"     /* 18: E0104 */
                  "TALK TO THE HAND 3\n"
                  "YOU HAVE BEEN TERMINATED\n");
    {
        static const WantDiag want[] = {{DIAG_E0126, 2, 1},  {DIAG_E0126, 9, 1},  {DIAG_E0126, 14, 1},
                                        {DIAG_E0126, 15, 1}, {DIAG_E0126, 16, 1}, {DIAG_E0104, 18, 1}};
        expect_diags(ts, &fx, want, sizeof want / sizeof want[0], "local type declarations");
        if (ndiags(&fx) == sizeof want / sizeof want[0]) {
            CHECK(ts, diag_mentions(&fx, 0, "inside a function"));
            CHECK(ts, diag_mentions(&fx, 4, "anonymous member only inside a record body"));
            CHECK(ts, diag_mentions(&fx, 5, "does not close any open block"));
        }
    }
    CHECK(ts, main_len(&fx) == 4 && vec_len(fx.m->types) == 0);
    compiler_free(&fx.c);
    /* inside a function, a record body's closer never closes the function:
     * the CHILL member of a skipped enum does not close a loop either */
    parse_t2(&fx, "IT'S SHOWTIME\n"
                  "STICK AROUND x\n"
                  "CRUSH YOUR ENEMIES E\n" /* 3: E0126 */
                  "CHILL\n"
                  "HEAR THE LAMENTATION OF THEIR WOMEN\n"
                  "TALK TO THE HAND 1\n"
                  "CHILL\n"
                  "YOU HAVE BEEN TERMINATED\n");
    expect_one(ts, &fx, DIAG_E0126, 3, 1, "skipped enum in a loop");
    CHECK(ts, main_len(&fx) == 1 && main_stmt(&fx, 0)->kind == STMT_WHILE &&
                  vec_len(main_stmt(&fx, 0)->while_.body.stmts) == 1);
    compiler_free(&fx.c);
}

/* ---- function types ----------------------------------------------------------------------------- */

static void test_fn_types(TestState *ts) {
    static const struct {
        const char *src, *dump;
    } cases[] = {
        {"fn() void", "(fn () (type void))"},
        {"fn(i32) i64", "(fn ((type i32)) (type i64))"},
        {"fn(i32, *u8, []str, [4]f64) bool", "(fn ((type i32) (ptr (type u8)) (slice (type str)) (array (int 4) (type f64))) (type bool))"},
        {"fn (i32) void", "(fn ((type i32)) (type void))"},
        {"fn(\n    i32,\n    u8\n) void", "(fn ((type i32) (type u8)) (type void))"},
        {"*fn() void", "(ptr (fn () (type void)))"},
        {"[4]fn(i32, i32) i32", "(array (int 4) (fn ((type i32) (type i32)) (type i32)))"},
        {"[]fn() void", "(slice (fn () (type void)))"},
        {"const fn() void", "(qual const (fn () (type void)))"},
        {"fn() fn(u8) *fn() i32", "(fn () (fn ((type u8)) (ptr (fn () (type i32)))))"},
        {"fn(fn(i32) i32, fn() void) fn(fn() u8) void",
         "(fn ((fn ((type i32)) (type i32)) (fn () (type void))) (fn ((fn () (type u8))) (type void)))"},
        {"fn(BIG MISTAKE) THERE IS NO BATHROOM", "(fn ((type i64 BIG_MISTAKE)) (type void))"},
        {"fn(Point, *Node) Mood", "(fn ((type Point) (ptr (type Node))) (type Mood))"},
        {"fn([PUMPING IRON(fn() void)]u8) void", "(fn ((array (sizeof (fn () (type void))) (type u8))) (type void))"},
        /* `fn` not followed by `(` is an ordinary type name (sema: E0305) */
        {"fn", "(type fn)"},
        {"*fn", "(ptr (type fn))"},
    };
    size_t i;
    for (i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        Fixture fx;
        CHECK_STR(ts, type_of(ts, &fx, cases[i].src), cases[i].dump);
        compiler_free(&fx.c);
    }
    /* spans: the fn node spans `fn` to the end of the result */
    {
        Fixture fx;
        const TypeExpr *t;
        parse_t2(&fx, "IT'S SHOWTIME\nHEY CHRISTMAS TREE x: *fn(i32, u8) []bool\nYOU HAVE BEEN TERMINATED\n");
        expect_none(ts, &fx, "fn spans");
        t = main_stmt(&fx, 0)->decl.type;
        CHECK(ts, t->kind == TYPEX_PTR && span_at(&fx, t->span, 2, 23, 19));
        t = t->ptr.pointee;
        CHECK(ts, t->kind == TYPEX_FN && span_at(&fx, t->span, 2, 24, 18) && span_at(&fx, t->op_span, 2, 24, 11));
        CHECK(ts, span_at(&fx, t->fn.params_span, 2, 26, 9) && vec_len(t->fn.params) == 2);
        CHECK(ts, t->fn.result && t->fn.result->kind == TYPEX_SLICE && t->alias == TK_NONE);
        compiler_free(&fx.c);
    }
    /* `fn` is an ordinary name everywhere else */
    {
        Fixture fx;
        CHECK_STR(ts,
                  body_of(ts, &fx,
                          "HEY CHRISTMAS TREE fn: i32 YOU SET US UP fn(1) GET UP fn\n"
                          "GET TO THE CHOPPER fn HERE IS MY INVITATION fn\n"
                          "DO IT NOW fn 1"),
                  "    (decl @2:1 fn (type i32) (binary add (call paren (name fn) (int 1)) (name fn)))\n"
                  "    (assign @3:1 one-line (name fn) (name fn))\n"
                  "    (call-stmt @4:1 (call legacy (name fn) (int 1)))");
        compiler_free(&fx.c);
    }
}

static void test_fn_type_errors(TestState *ts) {
    Fixture fx;
    parse_t2(&fx, "IT'S SHOWTIME\n"
                  "HEY CHRISTMAS TREE a: fn(i32)\n"                     /* 2: E0129 */
                  "HEY CHRISTMAS TREE b: fn() YOU SET US UP c\n"        /* 3: E0129 */
                  "TALK TO THE HAND I'M A COP YOU IDIOT(fn(u8), x)\n"   /* 4: E0129 */
                  "HEY CHRISTMAS TREE d: fn(x: i32, y: u8) void\n"      /* 5: E0101 x2? one per name */
                  "HEY CHRISTMAS TREE e: fn(..., i32) void\n"           /* 6: E0616 (M6: `...` first) */
                  "HEY CHRISTMAS TREE f: fn(i32 u8) void\n"             /* 7: E0113 */
                  "HEY CHRISTMAS TREE g: fn(i32\n"                      /* 8: E0113 */
                  "HEY CHRISTMAS TREE h: fn(, i32) void\n"              /* 9: E0114 */
                  "HEY CHRISTMAS TREE i: fn() *\n"                      /* 10: E0114 */
                  "TALK TO THE HAND 1\n"
                  "YOU HAVE BEEN TERMINATED\n");
    {
        static const WantDiag want[] = {{DIAG_E0129, 2, 30}, {DIAG_E0129, 3, 27}, {DIAG_E0129, 4, 44},
                                        {DIAG_E0101, 5, 26}, {DIAG_E0101, 5, 34}, {DIAG_E0616, 6, 26},
                                        {DIAG_E0113, 7, 30}, {DIAG_E0113, 8, 29}, {DIAG_E0114, 9, 26},
                                        {DIAG_E0114, 10, 29}};
        expect_diags(ts, &fx, want, sizeof want / sizeof want[0], "fn type errors");
        if (ndiags(&fx) == sizeof want / sizeof want[0]) {
            CHECK(ts, has_fixit(&fx, 0, " void") && diag_mentions(&fx, 0, "`fn(i32)` has no result type"));
            CHECK(ts, diag_mentions(&fx, 1, "found `YOU SET US UP`"));
            CHECK(ts, diag_mentions(&fx, 3, "no parameter names") && has_fixit(&fx, 3, ""));
            CHECK(ts, diag_mentions(&fx, 5, "needs a parameter type before it"));
            CHECK(ts, has_fixit(&fx, 7, ")"));
        }
    }
    /* d is still declared (the parameter names were skipped) */
    CHECK(ts, main_len(&fx) == 10 && main_stmt(&fx, 3)->kind == STMT_DECL &&
                  vec_len(main_stmt(&fx, 3)->decl.type->fn.params) == 2);
    CHECK(ts, main_stmt(&fx, 9)->kind == STMT_PRINT);
    compiler_free(&fx.c);
}

/* ---- composite literals -------------------------------------------------------------------------- */

static void test_composite_literals(TestState *ts) {
    static const struct {
        const char *src, *dump;
    } cases[] = {
        {"Point{1, 2}", "(brace Point (int 1) (int 2))"},
        {"Point{}", "(brace Point)"},
        {"Point{1, 2,}", "(brace Point (int 1) (int 2))"},
        {"Point {x: 1, y: 2,}", "(brace Point (named x (int 1)) (named y (int 2)))"},
        {"Point{y: a GET UP 1}", "(brace Point (named y (binary add (name a) (int 1))))"},
        {"{x: 1}", "(brace (named x (int 1)))"},
        {"{CHILL: 1, BULLSHIT: 2}", "(brace (named CHILL (int 1)) (named BULLSHIT (int 2)))"},
        {"Line{Point{1, 2}, {x: 3}}", "(brace Line (brace Point (int 1) (int 2)) (brace (named x (int 3))))"},
        {"{ {1, 2}, Point{x: 3} }", "(brace (brace (int 1) (int 2)) (brace Point (named x (int 3))))"},
        {"Pair{a: {1, 2}, b: Pair{}}", "(brace Pair (named a (brace (int 1) (int 2))) (named b (brace Pair)))"},
        {"Point{\n    x: 1,\n    y: 2\n}", "(brace Point (named x (int 1)) (named y (int 2)))"},
        {"CHILL{1}", "(brace CHILL (int 1))"},
        /* postfix after a literal; prefix operators bind looser */
        {"Point{1, 2}.x", "(member (brace Point (int 1) (int 2)) x)"},
        {"Arr{1, 2}[1]", "(index (brace Arr (int 1) (int 2)) (int 1))"},
        {"-Point{1}.x", "(unary neg (member (brace Point (int 1)) x))"},
        {"SARAH CONNOR T{1}", "(unary addr (brace T (int 1)))"},
        {"f(T{1}, {x: 2})", "(call paren (name f) (brace T (int 1)) (brace (named x (int 2))))"},
        {"IF IT BLEEDS c WE CAN KILL IT T{1} BULLSHIT T{y: 2}",
         "(ternary (name c) (brace T (int 1)) (brace T (named y (int 2))))"},
        {"T{1} == U{2}", "(binary eq (brace T (int 1)) (brace U (int 2)))"},
        /* a parenthesised name is no type name: `(T){1}` is not a literal */
        {"(T)", "(paren (name T))"},
    };
    size_t i;
    for (i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        Fixture fx;
        CHECK_STR(ts, expr_of(ts, &fx, cases[i].src), cases[i].dump);
        compiler_free(&fx.c);
    }
    /* spans and fields */
    {
        Fixture fx;
        const Expr *e;
        parse_t2(&fx, "IT'S SHOWTIME\nTALK TO THE HAND Point{x: 1, y: 2}\nYOU HAVE BEEN TERMINATED\n");
        expect_none(ts, &fx, "literal spans");
        e = main_stmt(&fx, 0)->print.args[0];
        CHECK(ts, e->kind == EXPR_BRACE && span_at(&fx, e->span, 2, 18, 17) && span_at(&fx, e->brace.close_span, 2, 34, 1));
        CHECK(ts, e->brace.type && e->brace.type->kind == TYPEX_NAME && span_at(&fx, e->brace.type->span, 2, 18, 5));
        CHECK(ts, vec_len(e->brace.names) == 2 && vec_len(e->brace.elems) == 2 && !e->brace.fields);
        CHECK(ts, span_at(&fx, e->brace.names[1].span, 2, 30, 1) && strcmp(e->brace.names[1].name, "y") == 0);
        compiler_free(&fx.c);
        parse_t2(&fx, "IT'S SHOWTIME\nTALK TO THE HAND {1, 2}\nYOU HAVE BEEN TERMINATED\n");
        e = main_stmt(&fx, 0)->print.args[0];
        CHECK(ts, e->kind == EXPR_BRACE && !e->brace.type && !e->brace.names);
        compiler_free(&fx.c);
    }
    /* errors */
    {
        Fixture fx;
        parse_t2(&fx, "IT'S SHOWTIME\n"
                      "TALK TO THE HAND T{1, y: 2, 3, z: 4}\n" /* 2: E0128 once */
                      "TALK TO THE HAND T{x: 1, 2}\n"          /* 3: E0128 */
                      "TALK TO THE HAND T{a.b: 1}\n"           /* 4: E0101 */
                      "TALK TO THE HAND T{1: 2}\n"             /* 5: E0101 */
                      "TALK TO THE HAND T{x 1}\n"              /* 6: E0122 */
                      "TALK TO THE HAND T{x:}\n"               /* 7: E0112 */
                      "TALK TO THE HAND T{1,\n"                /* 8: E0122 */
                      "TALK TO THE HAND (T){1}\n"              /* 9: E0102 */
                      "TALK TO THE HAND T\n"                   /* 10: a name, then a new line */
                      "TALK TO THE HAND 1\n"
                      "YOU HAVE BEEN TERMINATED\n");
        {
            static const WantDiag want[] = {{DIAG_E0128, 2, 23}, {DIAG_E0128, 3, 26}, {DIAG_E0101, 4, 23},
                                            {DIAG_E0101, 5, 21}, {DIAG_E0122, 6, 22}, {DIAG_E0112, 7, 22},
                                            {DIAG_E0122, 8, 22}, {DIAG_E0102, 9, 21}};
            expect_diags(ts, &fx, want, sizeof want / sizeof want[0], "composite literal errors");
            if (ndiags(&fx) == sizeof want / sizeof want[0]) {
                CHECK(ts, diag_mentions(&fx, 0, "a named element in a positional literal"));
                CHECK(ts, diag_mentions(&fx, 1, "a positional element in a named literal"));
                CHECK(ts, diag_mentions(&fx, 2, "single field name"));
                CHECK(ts, diag_mentions(&fx, 4, "composite literal"));
            }
        }
        CHECK(ts, main_len(&fx) == 10 && main_stmt(&fx, 9)->kind == STMT_PRINT);
        compiler_free(&fx.c);
    }
    /* the dropped elements of a mixed literal are not stored */
    {
        Fixture fx;
        const Expr *e;
        parse_t2(&fx, "IT'S SHOWTIME\nTALK TO THE HAND T{1, y: 2, 3, z: 4}\nYOU HAVE BEEN TERMINATED\n");
        e = main_stmt(&fx, 0)->print.args[0];
        CHECK(ts, vec_len(e->brace.elems) == 2 && !e->brace.names);
        compiler_free(&fx.c);
    }
    /* a name and `{` on the next line inside brackets are two things */
    {
        Fixture fx;
        parse_t2(&fx, "IT'S SHOWTIME\nTALK TO THE HAND f(T\n{1})\nYOU HAVE BEEN TERMINATED\n");
        expect_one(ts, &fx, DIAG_E0113, 3, 1, "name, newline, brace");
        compiler_free(&fx.c);
    }
}

/* ---- postfix chains and precedence -------------------------------------------------------------- */

static void test_postfix_chains(TestState *ts) {
    static const struct {
        const char *src, *dump;
    } cases[] = {
        {"ops[i](a, b)", "(call paren (index (name ops) (name i)) (name a) (name b))"},
        {"s.cb(x)", "(call paren (member (name s) cb) (name x))"},
        {"(pick())(x)", "(call paren (paren (call paren (name pick))) (name x))"},
        {"(f)(x)", "(call paren (paren (name f)) (name x))"},
        {"f(1)(2)(3)", "(call paren (call paren (call paren (name f) (int 1)) (int 2)) (int 3))"},
        {"5(1)", "(call paren (int 5) (int 1))"},
        {"a.b.c[1].d(2).e", "(member (call paren (member (index (member (member (name a) b) c) (int 1)) d) (int 2)) e)"},
        {"t.next.next.name", "(member (member (member (name t) next) next) name)"},
        {"I'M A COP YOU IDIOT(fn(i32) i32, p)(3)", "(call paren (cast (fn ((type i32)) (type i32)) (name p)) (int 3))"},
        /* postfix binds tighter than every prefix operator */
        {"*p.x", "(unary deref (member (name p) x))"},
        {"(*p).x", "(member (paren (unary deref (name p))) x)"},
        {"(*pp).x", "(member (paren (unary deref (name pp))) x)"},
        {"&s.f", "(unary addr (member (name s) f))"},
        {"SARAH CONNOR t.next", "(unary addr (member (name t) next))"},
        {"OPEN YOUR MIND t.link", "(unary deref (member (name t) link))"},
        {"-s.f(x)", "(unary neg (call paren (member (name s) f) (name x)))"},
        {"NOT TO BE s.ok()", "(unary not (call paren (member (name s) ok)))"},
        {"*ops[0](1)", "(unary deref (call paren (index (name ops) (int 0)) (int 1)))"},
        {"s.f(x) GET UP t.g YOU'RE FIRED 2", "(binary add (call paren (member (name s) f) (name x)) (binary mul (member (name t) g) (int 2)))"},
        {"f == @PLAIN ZERO", "(binary eq (name f) (zero))"},
        /* member words */
        {"Mood.CHILL", "(member (name Mood) CHILL)"},
        {"Mood.BULLSHIT", "(member (name Mood) BULLSHIT)"},
        {"Mood.GET", "(member (name Mood) GET)"},
        {"s.len GET UP s.ptr", "(binary add (member (name s) len) (member (name s) ptr))"},
        /* a phrase after `.` gives its first word; the rest is lexed again */
        {"Flag.KNOCK KNOCK KNOCK t", "(binary land (member (name Flag) KNOCK) (name t))"},
        {"x.GET GET UP 1", "(binary add (member (name x) GET) (int 1))"},
        {"m.GET TO THE CHOPPER", "(member (name m) GET)"},
    };
    size_t i;
    for (i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        Fixture fx;
        if (strcmp(cases[i].src, "m.GET TO THE CHOPPER") == 0) {
            /* GET, then TO THE CHOPPER: E0102 */
            parse_t2(&fx, "IT'S SHOWTIME\nTALK TO THE HAND m.GET TO THE CHOPPER\nYOU HAVE BEEN TERMINATED\n");
            expect_one(ts, &fx, DIAG_E0102, 2, 24, "member word then the rest of the phrase");
            compiler_free(&fx.c);
            continue;
        }
        CHECK_STR(ts, expr_of(ts, &fx, cases[i].src), cases[i].dump);
        compiler_free(&fx.c);
    }
    /* spans: a call of an expression spans from the callee (with its
     * parentheses) to `)`; a member word from a phrase spans that word */
    {
        Fixture fx;
        const Expr *e;
        parse_t2(&fx, "IT'S SHOWTIME\nTALK TO THE HAND (f)(1), Flag.KNOCK KNOCK KNOCK t\nYOU HAVE BEEN TERMINATED\n");
        expect_none(ts, &fx, "postfix spans");
        e = main_stmt(&fx, 0)->print.args[0];
        CHECK(ts, e->kind == EXPR_CALL && span_at(&fx, e->span, 2, 18, 6) && span_at(&fx, e->call.args_span, 2, 21, 3));
        e = main_stmt(&fx, 0)->print.args[1]->binary.lhs;
        CHECK(ts, e->kind == EXPR_MEMBER && span_at(&fx, e->member.name.span, 2, 31, 5) && span_at(&fx, e->span, 2, 26, 10));
        CHECK(ts, span_at(&fx, main_stmt(&fx, 0)->print.args[1]->binary.op_span, 2, 37, 11));
        compiler_free(&fx.c);
    }
    /* member errors and argument errors of any callee */
    {
        Fixture fx;
        parse_t2(&fx, "IT'S SHOWTIME\n"
                      "TALK TO THE HAND s.I'M A COP YOU IDIOT\n" /* 2: E0107 */
                      "TALK TO THE HAND s.\n"                    /* 3: E0107 */
                      "TALK TO THE HAND s.SHUT UP x\n"           /* 4: E0107 */
                      "TALK TO THE HAND ops[0](1 2)\n"           /* 5: E0113 */
                      "TALK TO THE HAND 1\n"
                      "YOU HAVE BEEN TERMINATED\n");
        {
            static const WantDiag want[] = {{DIAG_E0107, 2, 20}, {DIAG_E0107, 3, 20}, {DIAG_E0107, 4, 20},
                                            {DIAG_E0113, 5, 27}};
            expect_diags(ts, &fx, want, 4, "member / call errors");
            if (ndiags(&fx) == 4) {
                CHECK(ts, diag_mentions(&fx, 0, "single word"));
                CHECK(ts, diag_mentions(&fx, 3, "argument list of `ops[0]`"));
            }
        }
        compiler_free(&fx.c);
    }
}

/* ---- intrinsics ------------------------------------------------------------------------------------ */

static void test_intrinsics(TestState *ts) {
    static const struct {
        const char *src, *dump;
    } cases[] = {
        {"@align_of(Point)", "(@align_of (type Point))"},
        {"@align_of(*fn() void)", "(@align_of (ptr (fn () (type void))))"},
        {"@offset_of(Point, y)", "(@offset_of (type Point) y)"},
        {"@offset_of(Outer, inner.x)", "(@offset_of (type Outer) inner.x)"},
        {"@offset_of(R, CHILL.BULLSHIT.len)", "(@offset_of (type R) CHILL.BULLSHIT.len)"},
        {"@offset_of(R, KNOCK KNOCK)", "(@offset_of (type R) KNOCK)"},
        {"@offset_of(R, a) GET UP @align_of(R)", "(binary add (@offset_of (type R) a) (@align_of (type R)))"},
    };
    size_t i;
    for (i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        Fixture fx;
        if (strcmp(cases[i].src, "@offset_of(R, KNOCK KNOCK)") == 0) {
            /* KNOCK, then KNOCK: E0113 */
            parse_t2(&fx, "IT'S SHOWTIME\nTALK TO THE HAND @offset_of(R, KNOCK KNOCK)\nYOU HAVE BEEN TERMINATED\n");
            expect_one(ts, &fx, DIAG_E0113, 2, 38, "offset_of path from a phrase");
            compiler_free(&fx.c);
            continue;
        }
        CHECK_STR(ts, expr_of(ts, &fx, cases[i].src), cases[i].dump);
        compiler_free(&fx.c);
    }
    {
        Fixture fx;
        const Expr *e;
        parse_t2(&fx, "IT'S SHOWTIME\nTALK TO THE HAND @offset_of(Outer, inner.x)\nYOU HAVE BEEN TERMINATED\n");
        e = main_stmt(&fx, 0)->print.args[0];
        CHECK(ts, e->kind == EXPR_INTRINSIC && e->intrinsic.which == INTR_OFFSET_OF && vec_len(e->intrinsic.path) == 2);
        CHECK(ts, span_at(&fx, e->intrinsic.path_span, 2, 36, 7) && span_at(&fx, e->intrinsic.path[1].span, 2, 42, 1));
        CHECK(ts, span_at(&fx, e->span, 2, 18, 26) && e->intrinsic.type_arg->kind == TYPEX_NAME);
        compiler_free(&fx.c);
        parse_t2(&fx, "IT'S SHOWTIME\nTALK TO THE HAND @align_of(u8)\nYOU HAVE BEEN TERMINATED\n");
        e = main_stmt(&fx, 0)->print.args[0];
        CHECK(ts, e->intrinsic.which == INTR_ALIGN_OF && !e->intrinsic.path);
        compiler_free(&fx.c);
    }
    {
        Fixture fx;
        parse_t2(&fx, "IT'S SHOWTIME\n"
                      "TALK TO THE HAND @offset_of(R)\n"      /* 2: E0101 */
                      "TALK TO THE HAND @offset_of(R, )\n"    /* 3: E0107 */
                      "TALK TO THE HAND @offset_of(R, a.)\n"  /* 4: E0107 */
                      "TALK TO THE HAND @offset_of(R, a b)\n" /* 5: E0113 */
                      "TALK TO THE HAND @align_of(R, a)\n"    /* 6: E0113 */
                      "TALK TO THE HAND @align_of R\n"        /* 7: E0101 */
                      "TALK TO THE HAND @packed\n"            /* 8: E0127 */
                      "TALK TO THE HAND 1 GET UP @align(4)\n" /* 9: E0127 */
                      "TALK TO THE HAND @inline(i32)\n"       /* 10: E0133 (M9: an attribute; E0199 before) */
                      "TALK TO THE HAND @export\n"            /* 11: E0618 (M6: an attribute) */
                      "TALK TO THE HAND @sizeof(i32)\n"       /* 12: E0009 */
                      "TALK TO THE HAND 1\n"
                      "YOU HAVE BEEN TERMINATED\n");
        {
            static const WantDiag want[] = {{DIAG_E0101, 2, 30},  {DIAG_E0107, 3, 32},  {DIAG_E0107, 4, 34},
                                            {DIAG_E0113, 5, 34},  {DIAG_E0113, 6, 29},  {DIAG_E0101, 7, 28},
                                            {DIAG_E0127, 8, 18},  {DIAG_E0127, 9, 27},  {DIAG_E0133, 10, 18},
                                            {DIAG_E0618, 11, 18}, {DIAG_E0009, 12, 18}};
            expect_diags(ts, &fx, want, sizeof want / sizeof want[0], "intrinsic errors");
            if (ndiags(&fx) == sizeof want / sizeof want[0]) {
                CHECK(ts, diag_mentions(&fx, 6, "attribute"));
                CHECK(ts, diag_mentions(&fx, 8, "attribute"));
                CHECK(ts, diag_mentions(&fx, 9, "attribute"));
            }
        }
        CHECK(ts, main_len(&fx) == 12 && main_stmt(&fx, 11)->kind == STMT_PRINT);
        compiler_free(&fx.c);
    }
}

/* ---- statements -------------------------------------------------------------------------------------- */

static void test_call_statements(TestState *ts) {
    Fixture fx;
    CHECK_STR(ts,
              body_of(ts, &fx,
                      "DO IT NOW ops[i](a, b)\n"
                      "DO IT NOW s.cb(x)\n"
                      "DO IT NOW (pick())(x)\n"
                      "DO IT NOW f(1)(2)\n"
                      "DO IT NOW make().run()\n"
                      "DO IT NOW (f(1))\n"
                      "GET YOUR ASS TO MARS r.v\n"
                      "DO IT NOW t.ops[0](1)\n"
                      "GET YOUR ASS TO MARS *p\n"
                      "DO IT NOW (g)()\n"
                      /* the legacy forms are unchanged */
                      "DO IT NOW f a -1\n"
                      "DO IT NOW f(a, b)\n"
                      "DO IT NOW f"),
              "    (call-stmt @2:1 (call paren (index (name ops) (name i)) (name a) (name b)))\n"
              "    (call-stmt @3:1 (call paren (member (name s) cb) (name x)))\n"
              "    (call-stmt @4:1 (call paren (paren (call paren (name pick))) (name x)))\n"
              "    (call-stmt @5:1 (call paren (call paren (name f) (int 1)) (int 2)))\n"
              "    (call-stmt @6:1 (call paren (member (call paren (name make)) run)))\n"
              "    (call-stmt @7:1 (paren (call paren (name f) (int 1))))\n"
              "    (call-stmt @8:1 (target (member (name r) v)) (call paren (index (member (name t) ops) (int 0)) (int 1)))\n"
              "    (call-stmt @10:1 (target (unary deref (name p))) (call paren (paren (name g))))\n"
              "    (call-stmt @12:1 (call legacy (name f) (name a) (int -1)))\n"
              "    (call-stmt @13:1 (call paren (name f) (name a) (name b)))\n"
              "    (call-stmt @14:1 (call legacy (name f)))");
    compiler_free(&fx.c);
    /* W0001 for the re-split callee (unchanged legacy behaviour) */
    parse_t2(&fx, "IT'S SHOWTIME\nDO IT NOW GET UP x\nYOU HAVE BEEN TERMINATED\n");
    expect_one(ts, &fx, DIAG_W0001, 2, 11, "legacy re-split callee");
    CHECK_STR(ts, body_dump(&fx), "    (call-stmt @2:1 (call legacy resplit (name GET) (name UP) (name x)))");
    compiler_free(&fx.c);
    /* spans */
    parse_t2(&fx, "IT'S SHOWTIME\nDO IT NOW s.cb(x)\nYOU HAVE BEEN TERMINATED\n");
    CHECK(ts, main_len(&fx) == 1 && span_at(&fx, main_stmt(&fx, 0)->span, 2, 1, 17));
    compiler_free(&fx.c);
    /* errors */
    parse_t2(&fx, "IT'S SHOWTIME\n"
                  "DO IT NOW s.cb\n"           /* 2: E0609 (M6: `q.f` without arguments) */
                  "DO IT NOW ops[0]\n"         /* 3: E0101 */
                  "DO IT NOW (f)\n"            /* 4: E0101 */
                  "DO IT NOW f(1).x\n"         /* 5: E0101 */
                  "DO IT NOW s.cb(x) GET UP 1\n" /* 6: E0102 */
                  "DO IT NOW (f(1)\n"          /* 7: E0113 */
                  "DO IT NOW s.\n"             /* 8: E0107 */
                  "TALK TO THE HAND 1\n"
                  "YOU HAVE BEEN TERMINATED\n");
    {
        static const WantDiag want[] = {{DIAG_E0609, 2, 11}, {DIAG_E0101, 3, 11}, {DIAG_E0101, 4, 11},
                                        {DIAG_E0101, 5, 11}, {DIAG_E0102, 6, 19}, {DIAG_E0113, 7, 16},
                                        {DIAG_E0107, 8, 13}};
        expect_diags(ts, &fx, want, sizeof want / sizeof want[0], "call statement errors");
        if (ndiags(&fx) == sizeof want / sizeof want[0]) {
            CHECK(ts, diag_mentions(&fx, 0, "cannot call `s.cb`") && has_fixit(&fx, 0, "()"));
            CHECK(ts, diag_mentions(&fx, 1, "`DO IT NOW` needs a call, but `ops[0]` is not one"));
            CHECK(ts, diag_mentions(&fx, 2, "`(f)`"));
        }
    }
    CHECK(ts, main_len(&fx) == 8 && main_stmt(&fx, 7)->kind == STMT_PRINT);
    compiler_free(&fx.c);
}

static void test_lvalues(TestState *ts) {
    Fixture fx;
    CHECK_STR(ts,
              body_of(ts, &fx,
                      "GET TO THE CHOPPER p.x HERE IS MY INVITATION 1\n"
                      "GET TO THE CHOPPER a[i].x GET UP 1\n"
                      "GET TO THE CHOPPER s.a[i].x * 2\n"
                      "GET TO THE CHOPPER getp().x HERE IS MY INVITATION {x: 1}\n"
                      "GET TO THE CHOPPER *t.link HERE IS MY INVITATION Node{}\n"
                      "GET TO THE CHOPPER (*pp).x HERE IS MY INVITATION 2\n"
                      "IT'S TURBO TIME s.n\n"
                      "HE'LL LIVE ops[0](1).count\n"
                      "YOU'VE JUST BEEN ERASED t.next\n"
                      "GET TO THE CHOPPER m.CHILL\n"
                      "HERE IS MY INVITATION 1\n"
                      "GET UP 2\n"
                      "ENOUGH TALK"),
              "    (assign @2:1 one-line (member (name p) x) (int 1))\n"
              "    (assign @3:1 compound-add (member (index (name a) (name i)) x) (int 1))\n"
              "    (assign @4:1 compound-mul (member (index (member (name s) a) (name i)) x) (int 2))\n"
              "    (assign @5:1 one-line (member (call paren (name getp)) x) (brace (named x (int 1))))\n"
              "    (assign @6:1 one-line (unary deref (member (name t) link)) (brace Node))\n"
              "    (assign @7:1 one-line (member (paren (unary deref (name pp))) x) (int 2))\n"
              "    (assign @8:1 inc (member (name s) n))\n"
              "    (assign @9:1 dec (member (call paren (index (name ops) (int 0)) (int 1)) count))\n"
              "    (free @10:1 (member (name t) next))\n"
              "    (assign @11:1 chain (member (name m) CHILL) (chain (int 1) (add (int 2))))");
    compiler_free(&fx.c);
    /* a following operator is never swallowed: `p.x * 2` is p.x *= 2 */
    parse_t2(&fx, "IT'S SHOWTIME\nGET TO THE CHOPPER Point{1}.x HERE IS MY INVITATION 1\nYOU HAVE BEEN TERMINATED\n");
    expect_none(ts, &fx, "a literal as a target parses (sema: E0324)");
    compiler_free(&fx.c);
}

/* ---- --std=t1 ------------------------------------------------------------------------------------------ */

static void test_t1(TestState *ts) {
    Fixture fx;
    parse_t1(&fx, "@packed\n"                                       /* 1: E0109 */
                  "I'M A CYBERNETIC ORGANISM P\n"                    /* 2: E0109, body skipped */
                  "HEY CHRISTMAS TREE x: i32\n"
                  "WE'RE TWINS\n"
                  "HEY CHRISTMAS TREE y: i32\n"
                  "WE'RE BASICALLY THE SAME\n"
                  "LIVING TISSUE OVER A METAL ENDOSKELETON\n"
                  "CRUSH YOUR ENEMIES E\n"                           /* 8: E0109 */
                  "CHILL\n"
                  "HEAR THE LAMENTATION OF THEIR WOMEN\n"
                  "IF I'M NOT ME THEN WHO THE HELL AM I T: i32\n"    /* 11: E0109 */
                  "I'M A FRIEND OF SARAH CONNOR WE'RE TWINS U\n"     /* 12: E0109 */
                  "IT'S SHOWTIME\n"
                  "I'M A CYBERNETIC ORGANISM Q\n"                      /* 14: E0109 */
                  "HEY CHRISTMAS TREE q: i32\n"
                  "LIVING TISSUE OVER A METAL ENDOSKELETON\n"
                  "@align(4)\n"                                     /* 17: E0109 */
                  "HEY CHRISTMAS TREE z\n"
                  "YOU SET US UP 1\n"
                  "DO IT NOW s.cb\n"                                 /* 20: E0109 */
                  "DO IT NOW (f)\n"                                  /* 21: E0109 */
                  "DO IT NOW f(1)(2)\n"                              /* 22: E0109 */
                  "TALK TO THE HAND T{1}\n"                          /* 23: E0109 */
                  "TALK TO THE HAND z\n"
                  "YOU HAVE BEEN TERMINATED\n");
    {
        static const WantDiag want[] = {{DIAG_E0109, 1, 1},   {DIAG_E0109, 2, 1},   {DIAG_E0109, 8, 1},
                                        {DIAG_E0109, 11, 1},  {DIAG_E0109, 12, 1},  {DIAG_E0109, 14, 1},
                                        {DIAG_E0109, 17, 1},  {DIAG_E0109, 20, 12}, {DIAG_E0109, 21, 11},
                                        {DIAG_E0109, 22, 15}, {DIAG_E0109, 23, 19}};
        expect_diags(ts, &fx, want, sizeof want / sizeof want[0], "t1 rejections");
    }
    CHECK(ts, vec_len(fx.m->types) == 0 && vec_len(fx.m->globals) == 0);
    /* the declaration of z and the last print are kept */
    CHECK(ts, main_len(&fx) >= 2 && main_stmt(&fx, 0)->kind == STMT_DECL &&
                  main_stmt(&fx, main_len(&fx) - 1)->kind == STMT_PRINT);
    compiler_free(&fx.c);
    /* the M5 words are plain identifiers in 1.x programs */
    parse_t1(&fx, "IT'S SHOWTIME\n"
                  "HEY CHRISTMAS TREE LIVING\n"
                  "YOU SET US UP 1\n"
                  "HEY CHRISTMAS TREE CRUSH\n"
                  "YOU SET US UP 2\n"
                  "HEY CHRISTMAS TREE fn\n"
                  "YOU SET US UP 3\n"
                  "TALK TO THE HAND LIVING\n"
                  "DO IT NOW f LIVING CRUSH fn\n"
                  "YOU HAVE BEEN TERMINATED\n");
    expect_none(ts, &fx, "t1 M5 words as names");
    compiler_free(&fx.c);
}

/* ---- depth bounds ------------------------------------------------------------------------------------- */

static const char *repeat_src(Arena *a, const char *head, const char *prefix, const char *core, const char *suffix,
                              const char *tail, size_t n) {
    StrBuf sb;
    size_t i;
    strbuf_init(&sb, a);
    strbuf_puts(&sb, head);
    for (i = 0; i < n; i++) strbuf_puts(&sb, prefix);
    strbuf_puts(&sb, core);
    for (i = 0; i < n; i++) strbuf_puts(&sb, suffix);
    strbuf_puts(&sb, tail);
    return strbuf_cstr(&sb);
}

static void test_depth(TestState *ts) {
    static const char main_tail[] = "\nIT'S SHOWTIME\nTALK TO THE HAND 1\nYOU HAVE BEEN TERMINATED\n";
    static const char print_head[] = "IT'S SHOWTIME\nTALK TO THE HAND ";
    static const char stmt_tail[] = "\nTALK TO THE HAND 1\nYOU HAVE BEEN TERMINATED\n";
    static const struct {
        const char *head, *prefix, *core, *suffix, *tail;
        bool ok;
    } cases[] = {
        /* fn result chains are lists: 10^4 parse, no E0111, also inside an
         * expression */
        {"IF I'M NOT ME THEN WHO THE HELL AM I T: ", "fn() ", "i32", "", main_tail, true},
        {"HEY CHRISTMAS TREE g: ", "*fn(u8) ", "void", "", main_tail, true},
        {"IT'S SHOWTIME\nTALK TO THE HAND PUMPING IRON(", "fn() ", "i32", "", ")\nTALK TO THE HAND 1\nYOU HAVE BEEN TERMINATED\n", true},
        /* nested parameter lists, literals, call and member chains: E0111 */
        {"IF I'M NOT ME THEN WHO THE HELL AM I T: ", "fn(", "i32", ") void", main_tail, false},
        {print_head, "T{", "1", "}", stmt_tail, false},
        {print_head, "{x: ", "1", "}", stmt_tail, false},
        {"IT'S SHOWTIME\nTALK TO THE HAND f", "", "", "(1)", stmt_tail, false},
        {"IT'S SHOWTIME\nTALK TO THE HAND s", "", "", ".x", stmt_tail, false},
        {"IT'S SHOWTIME\nTALK TO THE HAND s", "", "", ".x(1)", stmt_tail, false},
        {"IT'S SHOWTIME\nDO IT NOW f", "", "", "(1)", stmt_tail, false},
        {"IT'S SHOWTIME\nDO IT NOW s", "", "", ".x[0]", stmt_tail, false},
        {"IT'S SHOWTIME\nTALK TO THE HAND I'M A COP YOU IDIOT(", "fn(", "i8", ") i8",
         ", x)\nTALK TO THE HAND 1\nYOU HAVE BEEN TERMINATED\n", false},
    };
    size_t i;
    for (i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        Fixture fx;
        Arena a;
        arena_init(&a, 0);
        parse_t2(&fx, repeat_src(&a, cases[i].head, cases[i].prefix, cases[i].core, cases[i].suffix, cases[i].tail,
                                 10000));
        if (cases[i].ok) {
            expect_none(ts, &fx, cases[i].prefix);
            CHECK(ts, strlen(ast_text(&fx)) > 10000);
        } else {
            if (!(ndiags(&fx) == 1 && fx.c.diag.diags[0]->code == DIAG_E0111))
                fprintf(stderr, "depth case %zu (%s): %s\n", i, cases[i].prefix,
                        ndiags(&fx) ? all_diags(&fx) : "(none)\n");
            CHECK(ts, ndiags(&fx) == 1 && fx.c.diag.diags[0]->code == DIAG_E0111);
        }
        /* the line after it is parsed */
        CHECK(ts, main_len(&fx) >= 1 && main_stmt(&fx, main_len(&fx) - 1)->kind == STMT_PRINT);
        compiler_free(&fx.c);
        arena_free(&a);
    }
    /* just below the limit */
    {
        Fixture fx;
        Arena a;
        arena_init(&a, 0);
        parse_t2(&fx, repeat_src(&a, "IF I'M NOT ME THEN WHO THE HELL AM I T: ", "fn(", "i32", ") void", main_tail, 900));
        expect_none(ts, &fx, "900 fn parameter lists");
        compiler_free(&fx.c);
        parse_t2(&fx, repeat_src(&a, print_head, "T{", "", "}", stmt_tail, 900));
        expect_none(ts, &fx, "900 literals");
        compiler_free(&fx.c);
        arena_free(&a);
    }
    /* 10^4 typedefs in a chain parse (sema resolves them iteratively) */
    {
        Fixture fx;
        Arena a;
        StrBuf sb;
        size_t k;
        arena_init(&a, 0);
        strbuf_init(&sb, &a);
        for (k = 0; k < 10000; k++) strbuf_printf(&sb, "IF I'M NOT ME THEN WHO THE HELL AM I T%zu: T%zu\n", k, k + 1);
        strbuf_puts(&sb, "IF I'M NOT ME THEN WHO THE HELL AM I T10000: i32\nIT'S SHOWTIME\nYOU HAVE BEEN TERMINATED\n");
        parse_t2(&fx, strbuf_cstr(&sb));
        expect_none(ts, &fx, "typedef chain");
        CHECK(ts, vec_len(fx.m->types) == 10001);
        compiler_free(&fx.c);
        arena_free(&a);
    }
    /* anonymous members: MAX_ANON_DEPTH levels parse, one more is E0111 and
     * the deeper part is skipped with its closers */
    {
        size_t depth;
        for (depth = MAX_ANON_DEPTH; depth <= MAX_ANON_DEPTH + 30; depth += 30) {
            Fixture fx;
            Arena a;
            StrBuf sb;
            size_t k;
            arena_init(&a, 0);
            strbuf_init(&sb, &a);
            strbuf_puts(&sb, "I'M A CYBERNETIC ORGANISM S\n");
            for (k = 0; k < depth; k++) strbuf_puts(&sb, k % 2 ? "I'M A CYBERNETIC ORGANISM\n" : "WE'RE TWINS\n");
            strbuf_puts(&sb, "HEY CHRISTMAS TREE x: i32\n");
            for (k = depth; k-- > 0;)
                strbuf_puts(&sb, k % 2 ? "LIVING TISSUE OVER A METAL ENDOSKELETON\n" : "WE'RE BASICALLY THE SAME\n");
            strbuf_puts(&sb, "LIVING TISSUE OVER A METAL ENDOSKELETON\nIT'S SHOWTIME\nTALK TO THE HAND 1\n"
                             "YOU HAVE BEEN TERMINATED\n");
            parse_t2(&fx, strbuf_cstr(&sb));
            if (depth == MAX_ANON_DEPTH) {
                expect_none(ts, &fx, "MAX_ANON_DEPTH anonymous members");
            } else {
                expect_one(ts, &fx, DIAG_E0111, MAX_ANON_DEPTH + 2, 1, "anonymous members too deep");
            }
            CHECK(ts, vec_len(fx.m->types) == 1 && main_len(&fx) == 1);
            compiler_free(&fx.c);
            arena_free(&a);
        }
    }
}

/* ---- declaim ------------------------------------------------------------------------------------------- */

static void test_declaim_m5(TestState *ts) {
    Fixture fx;
    StrBuf sb;
    const char *out;
    parse_t2(&fx, "I'M A CYBERNETIC ORGANISM P\n"
                  "    HEY CHRISTMAS TREE x: i32\n"
                  "    WE'RE TWINS\n"
                  "        HEY CHRISTMAS TREE cb: fn(i32) void\n"
                  "    WE'RE BASICALLY THE SAME\n"
                  "LIVING TISSUE OVER A METAL ENDOSKELETON\n"
                  "I'M A FRIEND OF SARAH CONNOR WE'RE TWINS H\n"
                  "CRUSH YOUR ENEMIES Mood: u8\n"
                  "    CALM YOU SET US UP 2\n"
                  "HEAR THE LAMENTATION OF THEIR WOMEN\n"
                  "IF I'M NOT ME THEN WHO THE HELL AM I Cb: fn() P\n"
                  "IT'S SHOWTIME\n"
                  "TALK TO THE HAND P{x: 1}, ops[0](2), @offset_of(P, x), @align_of(P)\n"
                  "YOU HAVE BEEN TERMINATED\n");
    expect_none(ts, &fx, "declaim source");
    strbuf_init(&sb, &fx.c.arena);
    declaim_text(&fx.c, fx.m, &sb);
    out = strbuf_cstr(&sb);
    CHECK(ts, strstr(out, "I'M A CYBERNETIC ORGANISM P!\nHEY CHRISTMAS TREE x!\ni32!\nWE'RE TWINS!\n") != NULL);
    CHECK(ts, strstr(out, "FUNCTION TAKING!\ni32!\nGIVING!\nvoid!\nWE'RE BASICALLY THE SAME!\n"
                          "LIVING TISSUE OVER A METAL ENDOSKELETON!\n") != NULL);
    CHECK(ts, strstr(out, "I'M A FRIEND OF SARAH CONNOR!\nWE'RE TWINS H!\n") != NULL);
    CHECK(ts, strstr(out, "CRUSH YOUR ENEMIES Mood!\nu8!\nCALM!\nYOU SET US UP!\n2!\n"
                          "HEAR THE LAMENTATION OF THEIR WOMEN!\n") != NULL);
    CHECK(ts, strstr(out, "IF I'M NOT ME THEN WHO THE HELL AM I Cb!\nFUNCTION TAKING!\nGIVING!\nP!\n") != NULL);
    CHECK(ts, strstr(out, "P!\nx!\n1!\nDO IT NOW!\nops!\n0!\n2!\nOFFSET OF!\nP!\nx!\nALIGN OF!\nP!\n") != NULL);
    /* types come before main */
    CHECK(ts, strstr(out, "IT'S SHOWTIME") > strstr(out, "HEAR THE LAMENTATION"));
    compiler_free(&fx.c);
}

int main(void) {
    TestState ts = {0, 0};
    test_exit_goldens(&ts);
    test_record_decls(&ts);
    test_enum_typedef_decls(&ts);
    test_local_attrs(&ts);
    test_decl_errors(&ts);
    test_local_type_decls(&ts);
    test_fn_types(&ts);
    test_fn_type_errors(&ts);
    test_composite_literals(&ts);
    test_postfix_chains(&ts);
    test_intrinsics(&ts);
    test_call_statements(&ts);
    test_lvalues(&ts);
    test_t1(&ts);
    test_depth(&ts);
    test_declaim_m5(&ts);
    printf("test_parse_m5: %d checks, %d failures\n", ts.checks, ts.failures);
    return ts.failures ? 1 : 0;
}
