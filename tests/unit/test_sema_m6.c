/* test_sema_m6.c - unit tests for the M6 semantic analysis (src/sema,
 * sema.h "M6"): modules and qualifiers, externs and exports, the C
 * interop types, variadic calls and definitions, build constants and
 * compile-time ifs, driven through the real parser.
 *
 * Multi-module programs are built in memory the way driver/loader.h does
 * it (without the file system): every fixture module is parsed, its
 * compile-time ifs applied (comptime_apply), then the modules reachable
 * from the root through ACTIVE imports are ordered breadth first (FIFO
 * load order), each import's target set by matching its path (".arnoldc"
 * appended when absent) against the fixture paths; mangle paths are the
 * paths without ".arnoldc" (the root: its stem). An import of a path no
 * fixture has keeps target NULL (as after the loader's E0600).
 *
 * Diagnostics are compared as a compact list "CODE:line" (root) or
 * "CODE:path:line" (another module), in report order; selected cases check
 * messages, notes, fix-its and the annotations lowering relies on (S57-S65).
 *
 * Covered: E0602 E0603 E0604 E0606 E0607 E0608 W0612 W0613 E0305 (unknown
 * qualifier), E0202 / E0206 (no import-all), E0320 / E0213 across modules,
 * E0614 E0615 E0616 E0617 E0619 E0620 E0621 E0622 E0623 E0625 E0412 E0306
 * E0310 E0313 E0315 E0302 E0207 W0409 E0220, comptime_eval, the c_char
 * literal rule, default promotions, S57-S65.
 */
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "compiler.h"
#include "diag/diag.h"
#include "front/ast.h"
#include "front/parse.h"
#include "sema/comptime.h"
#include "sema/conv.h"
#include "sema/module.h"
#include "sema/scope.h"
#include "sema/sema.h"
#include "sema/types.h"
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

/* ---- fixture ------------------------------------------------------------------------ */

#define MAXMOD 8

typedef struct Fixture {
    Compiler c;
    const char *paths[MAXMOD];
    AstModule *parsed[MAXMOD];
    size_t nfiles;
    AstProgram *p;
    AstModule *root;
    bool parsed_ok;
    bool sema_ok;
    size_t nparse; /* diagnostics before sema (parser and comptime) */
} Fixture;

typedef struct FxOpts {
    const char *defines[4];
    bool compile_only;
    bool std_mod[MAXMOD]; /* module i is a std module (is_std) */
} FxOpts;

static const char *render_all(Fixture *fx) {
    StrBuf sb;
    size_t i;
    strbuf_init(&sb, &fx->c.arena);
    for (i = 0; i < vec_len(fx->c.diag.diags); i++) diag_render_human(&fx->c.diag, fx->c.diag.diags[i], &sb, false);
    return strbuf_cstr(&sb);
}

static const char *strip_ext(Fixture *fx, const char *p) {
    size_t n = strlen(p);
    if (n > 8 && strcmp(p + n - 8, ".arnoldc") == 0) n -= 8;
    return arena_strndup(&fx->c.arena, p, n);
}

static AstModule *find_mod(Fixture *fx, const char *path) {
    size_t i;
    const char *want = strip_ext(fx, path);
    for (i = 0; i < fx->nfiles; i++)
        if (strcmp(strip_ext(fx, fx->paths[i]), want) == 0) return fx->parsed[i];
    return NULL;
}

/* Parse and link the fixture: files[0] is the root. `expect_parse_ok`:
 * the parser (and comptime) must report no error. */
static void fx_build(TestState *ts, Fixture *fx, const FxOpts *fo, const char *const *files, size_t n,
                     bool expect_parse_ok, bool run_sema) {
    Options o;
    size_t i, q;
    memset(fx, 0, sizeof *fx);
    options_init(&o);
    o.plain = true;
    o.color = COLOR_NEVER;
    o.error_limit = 0;
    o.std = STD_T2;
    if (fo) {
        size_t k;
        for (k = 0; k < 4 && fo->defines[k]; k++) {
        }
        o.defines = (const char **)fo->defines;
        o.ndefines = k;
        o.compile_only = fo->compile_only;
    }
    compiler_init(&fx->c, &o);
    fx->nfiles = n / 2;
    for (i = 0; i < fx->nfiles; i++) {
        const SourceFile *src;
        fx->paths[i] = files[2 * i];
        src = source_add(&fx->c.sources, files[2 * i], files[2 * i + 1], strlen(files[2 * i + 1]));
        fx->parsed[i] = parse_module(&fx->c, src);
        fx->parsed[i]->is_std = fo && fo->std_mod[i];
        fx->parsed[i]->mangle_path = i == 0 ? "prog" : strip_ext(fx, files[2 * i]);
        fx->parsed[i]->canon_path = files[2 * i];
    }
    /* load order: breadth first from the root, comptime before imports */
    fx->p = ARENA_NEW(&fx->c.arena, AstProgram);
    fx->root = fx->parsed[0];
    fx->root->is_root = true;
    (void)comptime_apply(&fx->c, fx->root, compiler_build_config(&fx->c));
    vec_push(&fx->c.arena, fx->p->modules, fx->root);
    for (q = 0; q < vec_len(fx->p->modules); q++) {
        AstModule *m = fx->p->modules[q];
        for (i = 0; i < vec_len(m->imports); i++) {
            Decl *d = m->imports[i];
            AstModule *t = d->import_.path ? find_mod(fx, d->import_.path) : NULL;
            size_t k;
            bool known = false;
            d->import_.target = t;
            if (!t) continue;
            for (k = 0; k < vec_len(fx->p->modules); k++) known = known || fx->p->modules[k] == t;
            if (known) continue;
            t->imported_from = d;
            (void)comptime_apply(&fx->c, t, compiler_build_config(&fx->c));
            vec_push(&fx->c.arena, fx->p->modules, t);
        }
    }
    fx->p->root = fx->root;
    ast_program_index(&fx->c.arena, fx->p);
    fx->nparse = vec_len(fx->c.diag.diags);
    fx->parsed_ok = !diag_has_errors(&fx->c.diag);
    if (expect_parse_ok && !fx->parsed_ok) fprintf(stderr, "unexpected parse error:\n%s\n", render_all(fx));
    if (expect_parse_ok) CHECK(ts, fx->parsed_ok);
    if (run_sema) fx->sema_ok = sema_check_program(&fx->c, fx->p);
}

static void fx_run(TestState *ts, Fixture *fx, const char *text) {
    const char *files[2];
    files[0] = "prog.arnoldc";
    files[1] = text;
    fx_build(ts, fx, NULL, files, 2, true, true);
}

static void fx_free(Fixture *fx) { compiler_free(&fx->c); }

/* "E0201:4 W0205:lib.arnoldc:2": the diagnostics from index `from`, with
 * their lines (and file, outside the root). */
static const char *codes_from(Fixture *fx, size_t from) {
    StrBuf sb;
    size_t i;
    strbuf_init(&sb, &fx->c.arena);
    for (i = from; i < vec_len(fx->c.diag.diags); i++) {
        const Diagnostic *d = fx->c.diag.diags[i];
        const SourceFile *src = span_is_none(d->span) ? NULL : source_get(&fx->c.sources, d->span.file);
        unsigned line = src ? source_line_col(src, d->span.lo).line : 0;
        if (i > from) strbuf_push(&sb, ' ');
        if (src && src != fx->root->src)
            strbuf_printf(&sb, "%s:%s:%u", diag_info(d->code)->id, src->path, line);
        else
            strbuf_printf(&sb, "%s:%u", diag_info(d->code)->id, line);
    }
    return strbuf_cstr(&sb);
}
static const char *codes(Fixture *fx) { return codes_from(fx, fx->nparse); }
static const char *all_codes(Fixture *fx) { return codes_from(fx, 0); }

static const Diagnostic *first_diag(Fixture *fx, DiagCode code) {
    size_t i;
    for (i = 0; i < vec_len(fx->c.diag.diags); i++)
        if (fx->c.diag.diags[i]->code == code) return fx->c.diag.diags[i];
    return NULL;
}

static const char *msg_of(Fixture *fx, DiagCode code) {
    const Diagnostic *d = first_diag(fx, code);
    return d ? d->msg : NULL;
}

/* Does the first diagnostic with `code` carry a note / help containing `text`? */
static bool has_note(Fixture *fx, DiagCode code, const char *text) {
    const Diagnostic *d = first_diag(fx, code);
    size_t j;
    if (!d) return false;
    for (j = 0; j < vec_len(d->notes); j++)
        if (strstr(d->notes[j].msg, text)) return true;
    return false;
}

static bool has_fixit(Fixture *fx, DiagCode code, const char *text) {
    const Diagnostic *d = first_diag(fx, code);
    size_t j;
    if (!d) return false;
    for (j = 0; j < vec_len(d->fixits); j++)
        if (strcmp(d->fixits[j].replacement, text) == 0) return true;
    return false;
}

/* "line:col" of the first diagnostic with `code`. */
static const char *pos_of(Fixture *fx, DiagCode code) {
    const Diagnostic *d = first_diag(fx, code);
    const SourceFile *src;
    LineCol lc;
    if (!d || span_is_none(d->span)) return "(none)";
    src = source_get(&fx->c.sources, d->span.file);
    lc = source_line_col(src, d->span.lo);
    return arena_printf(&fx->c.arena, "%u:%u", lc.line, lc.col);
}

/* ---- AST helpers ------------------------------------------------------------------ */

static Decl *func_named(AstModule *m, const char *name) {
    size_t i;
    for (i = 0; i < vec_len(m->decls); i++)
        if (m->decls[i]->func.name.name && strcmp(m->decls[i]->func.name.name, name) == 0) return m->decls[i];
    return NULL;
}
static Decl *main_of(AstModule *m) {
    size_t i;
    for (i = 0; i < vec_len(m->decls); i++)
        if (m->decls[i]->kind == DECL_MAIN) return m->decls[i];
    return NULL;
}
static Stmt *stmt_at(Decl *d, size_t i) {
    return d && i < vec_len(d->func.body.stmts) ? d->func.body.stmts[i] : NULL;
}
static Decl *extern_named(AstModule *m, const char *name) {
    size_t i;
    for (i = 0; i < vec_len(m->externs); i++) {
        Decl *d = m->externs[i];
        StrId n = d->kind == DECL_EXTERN_FUNC ? d->func.name.name : d->var.name.name;
        if (n && strcmp(n, name) == 0) return d;
    }
    return NULL;
}
static Decl *global_named(AstModule *m, const char *name) {
    size_t i;
    for (i = 0; i < vec_len(m->globals); i++)
        if (m->globals[i]->var.name.name && strcmp(m->globals[i]->var.name.name, name) == 0) return m->globals[i];
    return NULL;
}
static Decl *type_named(AstModule *m, const char *name) {
    size_t i;
    for (i = 0; i < vec_len(m->types); i++) {
        Decl *d = m->types[i];
        StrId n = d->kind == DECL_RECORD ? d->record.name.name : d->kind == DECL_ENUM ? d->enum_.name.name
                                                                                       : d->typedef_.name.name;
        if (n && strcmp(n, name) == 0) return d;
    }
    return NULL;
}
/* The call of a STMT_CALL / the init of a STMT_DECL. */
static Expr *call_of(Stmt *st) { return st && st->kind == STMT_CALL ? st->call.call : NULL; }
static Expr *init_of(Stmt *st) { return st && st->kind == STMT_DECL ? st->decl.init : NULL; }
static const char *tn(const Expr *e) { return e && e->type ? type_name(e->type) : "(null)"; }
static const Expr *unconv(const Expr *e) {
    while (e && e->kind == EXPR_CONV) e = e->conv.operand;
    return e;
}

/* ---- modules and qualifiers ------------------------------------------------------- */

static void test_qualified_basics(TestState *ts) {
    Fixture fx;
    const char *files[] = {
        "prog.arnoldc",
        "COME WITH ME IF YOU WANT TO LIVE \"lib\"\n"            /* 1 */
        "HEY CHRISTMAS TREE k2: i32 YOU SET US UP lib.K GET UP 1\n"
        "IT'S SHOWTIME\n"                                         /* 3 */
        "DO IT NOW lib.hello(2)\n"                                /* 4 */
        "HEY CHRISTMAS TREE x: i32 YOU SET US UP lib.counter\n"   /* 5 */
        "GET TO THE CHOPPER lib.counter HERE IS MY INVITATION 7\n" /* 6 */
        "HEY CHRISTMAS TREE p: *i32 YOU SET US UP &lib.counter\n" /* 7 */
        "HEY CHRISTMAS TREE pt: lib.Point YOU SET US UP lib.Point{1, 2}\n" /* 8 */
        "HEY CHRISTMAS TREE q: *lib.Point YOU SET US UP &pt\n"   /* 9 */
        "HEY CHRISTMAS TREE arr: [4]lib.Point\n"                  /* 10 */
        "HEY CHRISTMAS TREE m: lib.Mood YOU SET US UP lib.Mood.SAD\n" /* 11 */
        "HEY CHRISTMAS TREE m2: lib.Mood YOU SET US UP I'M A COP YOU IDIOT(lib.Mood, 0)\n" /* 12 */
        "HEY CHRISTMAS TREE sz: usize YOU SET US UP PUMPING IRON(lib.Point)\n" /* 13 */
        "HEY CHRISTMAS TREE off: usize YOU SET US UP @offset_of(lib.Point, y)\n" /* 14 */
        "HEY CHRISTMAS TREE f: fn(i32) i32 YOU SET US UP lib.twice\n" /* 15 */
        "TALK TO THE HAND f(lib.twice(3)), x, q.y, m, k2, sz, off, arr.len, m2\n" /* 16 */
        "YOU HAVE BEEN TERMINATED\n",
        "lib.arnoldc",
        "IT CAN'T BE BARGAINED WITH K: i32 YOU SET US UP 41\n"
        "HEY CHRISTMAS TREE counter: i32\n"
        "I'M A CYBERNETIC ORGANISM Point\n"
        "HEY CHRISTMAS TREE x: i32\n"
        "HEY CHRISTMAS TREE y: i32\n"
        "LIVING TISSUE OVER A METAL ENDOSKELETON\n"
        "CRUSH YOUR ENEMIES Mood: u8\n"
        "HAPPY\n"
        "SAD\n"
        "HEAR THE LAMENTATION OF THEIR WOMEN\n"
        "LISTEN TO ME VERY CAREFULLY hello(n: i32)\n"
        "TALK TO THE HAND n\n"
        "HASTA LA VISTA, BABY\n"
        "LISTEN TO ME VERY CAREFULLY twice(n: i32) GIVE THESE PEOPLE AIR i32\n"
        "I'LL BE BACK n YOU'RE FIRED 2\n"
        "HASTA LA VISTA, BABY\n",
    };
    fx_build(ts, &fx, NULL, files, 4, true, true);
    CHECK_STR(ts, codes(&fx), "");
    CHECK(ts, fx.sema_ok);
    if (fx.sema_ok) {
        AstModule *lib = fx.p->modules[1];
        Decl *mn = main_of(fx.root);
        Expr *c = call_of(stmt_at(mn, 0));
        Expr *x = init_of(stmt_at(mn, 1));
        Decl *k2 = global_named(fx.root, "k2");
        CHECK(ts, vec_len(fx.p->modules) == 2 && lib == fx.parsed[1]);
        /* S61: q.name became an EXPR_NAME with qualifier and sym */
        CHECK(ts, c && c->call.callee->kind == EXPR_NAME && c->call.callee->qualifier.name &&
                      strcmp(c->call.callee->qualifier.name, "lib") == 0 && c->call.callee->sym &&
                      c->call.callee->sym->owner == func_named(lib, "hello") && !c->call.indirect);
        CHECK(ts, x && x->kind == EXPR_NAME && x->sym && x->sym->kind == SYM_GLOBAL &&
                      x->sym->owner == global_named(lib, "counter"));
        /* consts fold across modules */
        CHECK(ts, k2 && k2->var.init->cv.known && k2->var.init->cv.bits == 42);
        /* program-wide indexes (scope.h "M6") */
        CHECK(ts, x->sym->index == 2 && fx.p->globals[x->sym->index] == global_named(lib, "counter"));
        CHECK(ts, func_named(lib, "hello")->func.sym->index == 1 &&
                      fx.p->funcs[1] == func_named(lib, "hello"));
        /* S64: record / enum module paths */
        CHECK(ts, type_named(lib, "Point")->record.type->rec->module_path &&
                      strcmp(type_named(lib, "Point")->record.type->rec->module_path, "lib") == 0);
        CHECK(ts, strcmp(type_named(lib, "Mood")->enum_.type->enm->module_path, "lib") == 0);
        CHECK(ts, fx.root->scope && lib->scope && fx.root->scope != lib->scope);
    }
    fx_free(&fx);
}

static void test_same_names(TestState *ts) {
    Fixture fx;
    const char *files[] = {
        "prog.arnoldc",
        "COME WITH ME IF YOU WANT TO LIVE \"lib\"\n"
        "I'M A CYBERNETIC ORGANISM Point\n"
        "HEY CHRISTMAS TREE a: i32\n"
        "LIVING TISSUE OVER A METAL ENDOSKELETON\n"
        "HEY CHRISTMAS TREE g: i32 YOU SET US UP 1\n"
        "LISTEN TO ME VERY CAREFULLY f() GIVE THESE PEOPLE AIR i32\n"
        "I'LL BE BACK 1\n"
        "HASTA LA VISTA, BABY\n"
        "IT'S SHOWTIME\n"                                       /* 9 */
        "HEY CHRISTMAS TREE p: Point\n"                         /* 10 */
        "HEY CHRISTMAS TREE q: lib.Point\n"                     /* 11 */
        "GET TO THE CHOPPER p HERE IS MY INVITATION q\n"        /* 12: E0302 nominal */
        "TALK TO THE HAND f(), lib.f(), g, lib.g\n"
        "YOU HAVE BEEN TERMINATED\n",
        "lib.arnoldc",
        "I'M A CYBERNETIC ORGANISM Point\n"
        "HEY CHRISTMAS TREE a: i32\n"
        "LIVING TISSUE OVER A METAL ENDOSKELETON\n"
        "HEY CHRISTMAS TREE g: i32 YOU SET US UP 2\n"
        "LISTEN TO ME VERY CAREFULLY f() GIVE THESE PEOPLE AIR i32\n"
        "I'LL BE BACK 2\n"
        "HASTA LA VISTA, BABY\n",
    };
    fx_build(ts, &fx, NULL, files, 4, true, true);
    CHECK_STR(ts, codes(&fx), "E0302:12");
    CHECK(ts, has_note(&fx, DIAG_E0302, "records and enums of different modules are different types"));
    /* the message tells the two apart by this file's spelling */
    CHECK_STR(ts, msg_of(&fx, DIAG_E0302), "mismatched types: cannot assign `lib.Point` to `Point`");
    fx_free(&fx);
}

static void test_no_import_all(TestState *ts) {
    Fixture fx;
    const char *files[] = {
        "prog.arnoldc",
        "COME WITH ME IF YOU WANT TO LIVE \"lib\"\n"
        "IT'S SHOWTIME\n"
        "TALK TO THE HAND hidden\n"        /* 3: E0202 */
        "DO IT NOW hello(1)\n"             /* 4: E0206 */
        "HEY CHRISTMAS TREE t: Thing\n"    /* 5: E0305 */
        "TALK TO THE HAND lib\n"           /* 6: E0202 + note: a qualifier */
        "YOU HAVE BEEN TERMINATED\n",
        "lib.arnoldc",
        "HEY CHRISTMAS TREE hidden: i32\n"
        "I'M A CYBERNETIC ORGANISM Thing\n"
        "HEY CHRISTMAS TREE a: i32\n"
        "LIVING TISSUE OVER A METAL ENDOSKELETON\n"
        "LISTEN TO ME VERY CAREFULLY hello(n: i32)\n"
        "HASTA LA VISTA, BABY\n",
    };
    fx_build(ts, &fx, NULL, files, 4, true, true);
    CHECK_STR(ts, codes(&fx), "E0202:3 E0206:4 E0305:5 E0202:6");
    {
        size_t i;
        bool found = false;
        for (i = 0; i < vec_len(fx.c.diag.diags); i++) {
            const Diagnostic *d = fx.c.diag.diags[i];
            size_t j;
            if (d->code != DIAG_E0202 || strstr(d->msg, "lib") == NULL) continue;
            for (j = 0; j < vec_len(d->notes); j++) found = found || strstr(d->notes[j].msg, "qualifier") != NULL;
        }
        CHECK(ts, found);
    }
    fx_free(&fx);
}

static void test_qualifier_errors(TestState *ts) {
    Fixture fx;
    {
        /* E0602 (fix-it AS), W0613, W0612 */
        const char *files[] = {
            "prog.arnoldc",
            "COME WITH ME IF YOU WANT TO LIVE \"a/util\"\n"    /* 1 */
            "COME WITH ME IF YOU WANT TO LIVE \"b/util\"\n"    /* 2: E0602 */
            "COME WITH ME IF YOU WANT TO LIVE \"a/util\"\n"    /* 3: W0613 */
            "COME WITH ME IF YOU WANT TO LIVE \"prog\"\n"      /* 4: W0612 */
            "IT'S SHOWTIME\n"
            "DO IT NOW util.f()\n"
            "DO IT NOW prog.g()\n"
            "YOU HAVE BEEN TERMINATED\n"
            "LISTEN TO ME VERY CAREFULLY g()\n"
            "HASTA LA VISTA, BABY\n",
            "a/util.arnoldc",
            "LISTEN TO ME VERY CAREFULLY f()\n"
            "HASTA LA VISTA, BABY\n",
            "b/util.arnoldc",
            "LISTEN TO ME VERY CAREFULLY f()\n"
            "HASTA LA VISTA, BABY\n",
        };
        fx_build(ts, &fx, NULL, files, 6, true, true);
        CHECK_STR(ts, codes(&fx), "E0602:2 W0613:3 W0612:4");
        CHECK(ts, has_fixit(&fx, DIAG_E0602, " AS b_util"));
        CHECK(ts, has_note(&fx, DIAG_E0602, "already has the qualifier `util`"));
        CHECK_STR(ts, pos_of(&fx, DIAG_E0602), "2:34");
        CHECK(ts, fx.root->imports[2]->import_.redundant && fx.root->imports[3]->import_.redundant);
        CHECK(ts, first_diag(&fx, DIAG_W0612) &&
                      strcmp(first_diag(&fx, DIAG_W0612)->primary_label, "this is the file being compiled") == 0);
        fx_free(&fx);
    }
    {
        /* did-you-mean: c_* types (E0305) and misspelled qualifiers (E0305 `q.T`, E0202 `q.name`) */
        const char *files[] = {
            "prog.arnoldc",
            "COME WITH ME IF YOU WANT TO LIVE \"geo\"\n"
            "IT'S SHOWTIME\n"
            "HEY CHRISTMAS TREE x: c_itn YOU SET US UP 1\n"
            "HEY CHRISTMAS TREE p: goe.Point\n"
            "TALK TO THE HAND goe.N\n"
            "YOU HAVE BEEN TERMINATED\n",
            "geo.arnoldc",
            "IT CAN'T BE BARGAINED WITH N: i32 YOU SET US UP 3\n"
            "I'M A CYBERNETIC ORGANISM Point\n"
            "    HEY CHRISTMAS TREE x: i32\n"
            "LIVING TISSUE OVER A METAL ENDOSKELETON\n",
        };
        fx_build(ts, &fx, NULL, files, 4, true, true);
        CHECK_STR(ts, codes(&fx), "E0305:4 E0305:3 E0202:5");
        CHECK(ts, has_note(&fx, DIAG_E0202, "did you mean the module qualifier `geo`?"));
        CHECK(ts, has_fixit(&fx, DIAG_E0202, "geo"));
        CHECK(ts, has_note(&fx, DIAG_E0305, "did you mean the module qualifier `geo` (`geo.Point`)?"));
        CHECK(ts, has_fixit(&fx, DIAG_E0305, "geo"));
        {
            size_t i;
            bool found = false;
            for (i = 0; i < vec_len(fx.c.diag.diags); i++) {
                const Diagnostic *d = fx.c.diag.diags[i];
                size_t j;
                for (j = 0; d->code == DIAG_E0305 && j < vec_len(d->notes); j++)
                    found = found || strstr(d->notes[j].msg, "did you mean `c_int`?") != NULL;
            }
            CHECK(ts, found);
        }
        fx_free(&fx);
    }
    {
        /* help / fix-its name another module's types through this file's
         * qualifier; same-named records of two modules get their notes under
         * pointers too */
        const char *files[] = {
            "prog.arnoldc",
            "COME WITH ME IF YOU WANT TO LIVE \"net/proto\" AS p\n"
            "COME WITH ME IF YOU WANT TO LIVE \"str\"\n"
            "COME WITH ME IF YOU WANT TO LIVE \"i32\"\n"
            "IT'S SHOWTIME\n"
            "HEY CHRISTMAS TREE x: u8 YOU SET US UP 1\n"
            "HEY CHRISTMAS TREE m: p.Mood YOU SET US UP x\n"                 /* 6 */
            "HEY CHRISTMAS TREE q: *u8 YOU SET US UP @PLAIN ZERO\n"
            "HEY CHRISTMAS TREE k: *p.Pkt YOU SET US UP q\n"                 /* 8 */
            "HEY CHRISTMAS TREE t: str.T\n"
            "HEY CHRISTMAS TREE u: *i32.T YOU SET US UP SARAH CONNOR t\n"   /* 10 */
            "YOU HAVE BEEN TERMINATED\n",
            "net/proto.arnoldc",
            ("CRUSH YOUR ENEMIES Mood: u8\n    CALM\nHEAR THE LAMENTATION OF THEIR WOMEN\n"
             "I'M A CYBERNETIC ORGANISM Pkt\n    HEY CHRISTMAS TREE n: i32\nLIVING TISSUE OVER A METAL ENDOSKELETON\n"),
            "str.arnoldc",
            "I'M A CYBERNETIC ORGANISM T\n    HEY CHRISTMAS TREE a: i32\nLIVING TISSUE OVER A METAL ENDOSKELETON\n",
            "i32.arnoldc",
            "I'M A CYBERNETIC ORGANISM T\n    HEY CHRISTMAS TREE a: i32\nLIVING TISSUE OVER A METAL ENDOSKELETON\n",
        };
        size_t i, j;
        int found = 0;
        bool notes = false;
        fx_build(ts, &fx, NULL, files, 8, true, true);
        CHECK_STR(ts, codes(&fx), "E0302:6 E0302:8 E0302:10");
        for (i = 0; i < vec_len(fx.c.diag.diags); i++) {
            const Diagnostic *d = fx.c.diag.diags[i];
            for (j = 0; j < vec_len(d->fixits); j++) {
                if (strcmp(d->fixits[j].replacement, "I'M A COP YOU IDIOT(p.Mood, x)") == 0) found |= 1;
                if (strcmp(d->fixits[j].replacement, "I'M A COP YOU IDIOT(*p.Pkt, q)") == 0) found |= 2;
                if (strcmp(d->fixits[j].replacement, "I'M A COP YOU IDIOT(*i32.T, SARAH CONNOR t)") == 0) found |= 4;
            }
            for (j = 0; j < vec_len(d->notes); j++)
                notes = notes || strstr(d->notes[j].msg, "records and enums of different modules") != NULL;
        }
        CHECK(ts, found == 7);
        CHECK(ts, notes);
        fx_free(&fx);
    }
    {
        /* W0612 in an imported module: not "the file being compiled" */
        const char *files[] = {
            "prog.arnoldc",
            "COME WITH ME IF YOU WANT TO LIVE \"s\"\n"
            "IT'S SHOWTIME\n"
            "DO IT NOW s.f()\n"
            "YOU HAVE BEEN TERMINATED\n",
            "s.arnoldc",
            "COME WITH ME IF YOU WANT TO LIVE \"s\"\n"
            "LISTEN TO ME VERY CAREFULLY f()\n"
            "HASTA LA VISTA, BABY\n",
        };
        fx_build(ts, &fx, NULL, files, 4, true, true);
        CHECK_STR(ts, codes(&fx), "W0612:s.arnoldc:1");
        CHECK(ts, first_diag(&fx, DIAG_W0612) &&
                      strcmp(first_diag(&fx, DIAG_W0612)->primary_label, "this is the importing file itself") == 0);
        fx_free(&fx);
    }
    {
        /* E0604 with an AS fix-it; the same module under two qualifiers is fine */
        const char *files[] = {
            "prog.arnoldc",
            "COME WITH ME IF YOU WANT TO LIVE \"net/proto-v2\"\n"
            "COME WITH ME IF YOU WANT TO LIVE \"net/proto-v2\" AS p\n"
            "COME WITH ME IF YOU WANT TO LIVE \"net/proto-v2\" AS p2\n"
            "IT'S SHOWTIME\n"
            "DO IT NOW p.send()\n"
            "DO IT NOW p2.send()\n"
            "YOU HAVE BEEN TERMINATED\n",
            "net/proto-v2.arnoldc",
            ("LISTEN TO ME VERY CAREFULLY send()\n"
             "HASTA LA VISTA, BABY\n"),
        };
        fx_build(ts, &fx, NULL, files, 4, true, true);
        CHECK_STR(ts, codes(&fx), "E0604:1");
        CHECK(ts, has_fixit(&fx, DIAG_E0604, " AS net_proto_v2"));
        fx_free(&fx);
    }
    {
        /* E0603 for every kind of value; an enum too (`E.X` would be ambiguous) */
        const char *files[] = {
            "prog.arnoldc",
            ("COME WITH ME IF YOU WANT TO LIVE \"lib\"\n"            /* 1 */
             "COME WITH ME IF YOU WANT TO LIVE \"other\" AS o\n"     /* 2 */
             "COME WITH ME IF YOU WANT TO LIVE \"lib\" AS q3\n"      /* 3 */
             "COME WITH ME IF YOU WANT TO LIVE \"lib\" AS q4\n"      /* 4 */
             "COME WITH ME IF YOU WANT TO LIVE \"lib\" AS q5\n"      /* 5 */
             "COME WITH ME IF YOU WANT TO LIVE \"lib\" AS q6\n"      /* 6 */
             "COME WITH ME IF YOU WANT TO LIVE \"lib\" AS q7\n"      /* 7 */
             "HEY CHRISTMAS TREE lib: i32\n"                          /* 8: E0603 (global) */
             "IT CAN'T BE BARGAINED WITH o YOU SET US UP 3\n"                     /* 9: E0603 (constant) */
             "IT'S SHOWTIME\n"
             "HEY CHRISTMAS TREE q3: i32\n"                           /* 11: E0603 (local) */
             "TWO WEEKS q6 FROM 0 UNTIL 2\n"                          /* 12: E0603 (loop variable) */
             "CHILL\n"
             "YOU HAVE BEEN TERMINATED\n"
             "LISTEN TO ME VERY CAREFULLY f(q4: i32)\n"               /* 15: E0603 (parameter) */
             "HASTA LA VISTA, BABY\n"
             "LISTEN TO ME VERY CAREFULLY q5()\n"                     /* 17: E0603 (function) */
             "HASTA LA VISTA, BABY\n"
             "I'M A FRIEND OF SARAH CONNOR q7(x: c_int)\n"            /* 19: E0603 (extern) */
             "CRUSH YOUR ENEMIES lib2\n"
             "A\n"
             "HEAR THE LAMENTATION OF THEIR WOMEN\n"),
            "lib.arnoldc", "HEY CHRISTMAS TREE v: i32\n",
            "other.arnoldc", "HEY CHRISTMAS TREE w: i32\n",
        };
        fx_build(ts, &fx, NULL, files, 6, true, true);
        CHECK_STR(ts, codes(&fx), "E0603:17 E0603:19 E0603:8 E0603:9 E0603:11 E0603:12 E0603:15");
        CHECK(ts, has_note(&fx, DIAG_E0603, "names module \"lib\""));
        fx_free(&fx);
    }
    {
        /* E0607 private; E0608 with a suggestion; E0305 unknown qualifier;
         * a private name is fine in its own module */
        const char *files[] = {
            "prog.arnoldc",
            "COME WITH ME IF YOU WANT TO LIVE \"lib\"\n"
            "IT'S SHOWTIME\n"
            "DO IT NOW lib._secret()\n"                  /* 3: E0607 */
            "DO IT NOW lib.helo()\n"                     /* 4: E0608 did you mean hello */
            "HEY CHRISTMAS TREE t: lib.Nope\n"           /* 5: E0608 */
            "HEY CHRISTMAS TREE u: zz.Thing\n"           /* 6: E0305 */
            "HEY CHRISTMAS TREE w: lib.v\n"              /* 7: E0608, note: a global */
            "DO IT NOW lib.hello()\n"
            "YOU HAVE BEEN TERMINATED\n",
            "lib.arnoldc",
            "HEY CHRISTMAS TREE v: i32\n"
            "LISTEN TO ME VERY CAREFULLY _secret()\n"
            "HASTA LA VISTA, BABY\n"
            "LISTEN TO ME VERY CAREFULLY hello()\n"
            "DO IT NOW _secret()\n"
            "HASTA LA VISTA, BABY\n",
        };
        fx_build(ts, &fx, NULL, files, 4, true, true);
        CHECK_STR(ts, codes(&fx), "E0607:3 E0608:4 E0608:5 E0305:6 E0608:7");
        CHECK(ts, has_note(&fx, DIAG_E0607, "is declared here"));
        CHECK(ts, has_note(&fx, DIAG_E0608, "did you mean `lib.hello`?"));
        CHECK_STR(ts, pos_of(&fx, DIAG_E0607), "3:15");
        fx_free(&fx);
    }
    {
        /* E0606: IT'S SHOWTIME in an imported module, note at the import */
        const char *files[] = {
            "prog.arnoldc",
            "COME WITH ME IF YOU WANT TO LIVE \"lib\"\n"
            "IT'S SHOWTIME\n"
            "YOU HAVE BEEN TERMINATED\n",
            "lib.arnoldc",
            "IT'S SHOWTIME\n"
            "TALK TO THE HAND 1\n"
            "YOU HAVE BEEN TERMINATED\n",
        };
        fx_build(ts, &fx, NULL, files, 4, true, true);
        CHECK_STR(ts, codes(&fx), "E0606:lib.arnoldc:1");
        CHECK(ts, has_note(&fx, DIAG_E0606, "imported here"));
        CHECK(ts, fx.root->main != NULL && fx.p->modules[1]->main == NULL);
        fx_free(&fx);
    }
}

static void test_cycles(TestState *ts) {
    Fixture fx;
    {
        /* import cycle: consts fold across it; functions call each other */
        const char *files[] = {
            "prog.arnoldc",
            "COME WITH ME IF YOU WANT TO LIVE \"b\"\n"
            "IT CAN'T BE BARGAINED WITH A: i32 YOU SET US UP b.B GET UP 1\n"
            "HEY CHRISTMAS TREE arr: [b.B]u8\n"
            "IT'S SHOWTIME\n"
            "TALK TO THE HAND A, b.ping(3), arr.len\n"
            "YOU HAVE BEEN TERMINATED\n"
            "LISTEN TO ME VERY CAREFULLY pong(n: i32) GIVE THESE PEOPLE AIR i32\n"
            "I'LL BE BACK n\n"
            "HASTA LA VISTA, BABY\n",
            "b.arnoldc",
            "COME WITH ME IF YOU WANT TO LIVE \"prog\" AS p\n"
            "IT CAN'T BE BARGAINED WITH B: i32 YOU SET US UP 5\n"
            "IT CAN'T BE BARGAINED WITH C: i32 YOU SET US UP p.A YOU'RE FIRED 2\n"
            "LISTEN TO ME VERY CAREFULLY ping(n: i32) GIVE THESE PEOPLE AIR i32\n"
            "I'LL BE BACK p.pong(n) GET UP C\n"
            "HASTA LA VISTA, BABY\n",
        };
        fx_build(ts, &fx, NULL, files, 4, true, true);
        CHECK_STR(ts, codes(&fx), "");
        if (fx.sema_ok) {
            Decl *c = global_named(fx.p->modules[1], "C");
            CHECK(ts, c && c->var.init->cv.known && c->var.init->cv.bits == 12);
        }
        fx_free(&fx);
    }
    {
        /* constants defined in terms of each other across modules: E0213 */
        const char *files[] = {
            "prog.arnoldc",
            "COME WITH ME IF YOU WANT TO LIVE \"b\"\n"
            "IT CAN'T BE BARGAINED WITH A: i32 YOU SET US UP b.B\n",
            "b.arnoldc",
            "COME WITH ME IF YOU WANT TO LIVE \"prog\" AS p\n"
            "IT CAN'T BE BARGAINED WITH B: i32 YOU SET US UP p.A\n",
        };
        fx_build(ts, &fx, NULL, files, 4, true, true);
        CHECK_STR(ts, codes(&fx), "E0213:b.arnoldc:2"); /* at the mention closing the cycle */
        CHECK(ts, msg_of(&fx, DIAG_E0213) && strstr(msg_of(&fx, DIAG_E0213), "prog.A -> b.B -> prog.A"));
        fx_free(&fx);
    }
    {
        /* a by-value cycle through two modules: E0320 naming the modules */
        const char *files[] = {
            "prog.arnoldc",
            "COME WITH ME IF YOU WANT TO LIVE \"b\"\n"
            "I'M A CYBERNETIC ORGANISM Outer\n"
            "HEY CHRISTMAS TREE in: b.Inner\n"
            "LIVING TISSUE OVER A METAL ENDOSKELETON\n",
            "b.arnoldc",
            "COME WITH ME IF YOU WANT TO LIVE \"prog\" AS p\n"
            "I'M A CYBERNETIC ORGANISM Inner\n"
            "HEY CHRISTMAS TREE out: p.Outer\n"
            "LIVING TISSUE OVER A METAL ENDOSKELETON\n"
            "I'M A CYBERNETIC ORGANISM Fine\n"
            "HEY CHRISTMAS TREE next: *p.Outer\n"
            "LIVING TISSUE OVER A METAL ENDOSKELETON\n",
        };
        fx_build(ts, &fx, NULL, files, 4, true, true);
        CHECK_STR(ts, codes(&fx), "E0320:2");
        CHECK(ts, msg_of(&fx, DIAG_E0320) && strstr(msg_of(&fx, DIAG_E0320), "prog.Outer") &&
                      strstr(msg_of(&fx, DIAG_E0320), "b.Inner"));
        fx_free(&fx);
    }
    {
        /* typedefs and enum bases through modules */
        const char *files[] = {
            "prog.arnoldc",
            "COME WITH ME IF YOU WANT TO LIVE \"b\"\n"
            "IF I'M NOT ME THEN WHO THE HELL AM I Byte: b.Small\n"
            "CRUSH YOUR ENEMIES E: Byte\n"
            "X\n"
            "HEAR THE LAMENTATION OF THEIR WOMEN\n"
            "IT'S SHOWTIME\n"
            "HEY CHRISTMAS TREE e: E YOU SET US UP E.X\n"
            "HEY CHRISTMAS TREE k: b.Kind YOU SET US UP b.Kind.TWO\n"
            "TALK TO THE HAND I'M A COP YOU IDIOT(u8, e), I'M A COP YOU IDIOT(i64, k), PUMPING IRON(E)\n"
            "YOU HAVE BEEN TERMINATED\n",
            "b.arnoldc",
            "IF I'M NOT ME THEN WHO THE HELL AM I Small: u8\n"
            "CRUSH YOUR ENEMIES Kind: i64\n"
            "ONE\n"
            "TWO\n"
            "HEAR THE LAMENTATION OF THEIR WOMEN\n",
        };
        fx_build(ts, &fx, NULL, files, 4, true, true);
        CHECK_STR(ts, codes(&fx), "");
        if (fx.sema_ok) {
            Decl *e = type_named(fx.root, "E");
            CHECK(ts, e && e->enum_.type->elem->kind == TY_U8);
        }
        fx_free(&fx);
    }
}

/* ---- externs and exports ---------------------------------------------------------------- */

static void test_externs(TestState *ts) {
    Fixture fx;
    fx_run(ts, &fx,
           "I'M A FRIEND OF SARAH CONNOR strlen(s: *const c_char) GIVE THESE PEOPLE AIR c_size\n"   /* 1 */
           "I'M A FRIEND OF SARAH CONNOR qsort(base: *void, n: c_size, sz: c_size, cmp: fn(*const void, "
           "*const void) c_int)\n"                                                                    /* 2 */
           "I'M A FRIEND OF SARAH CONNOR abs(x: c_int) GIVE THESE PEOPLE AIR c_int\n"               /* 3 */
           "I'M A FRIEND OF SARAH CONNOR environ: **c_char\n"                                        /* 4 */
           "I'M A FRIEND OF SARAH CONNOR timezone: const c_long\n"                                   /* 5 */
           "LISTEN TO ME VERY CAREFULLY cmp(a: *const void, b: *const void) GIVE THESE PEOPLE AIR c_int\n"
           "I'LL BE BACK 0\n"
           "HASTA LA VISTA, BABY\n"
           "IT'S SHOWTIME\n"                                                                          /* 9 */
           "HEY CHRISTMAS TREE n: c_size YOU SET US UP strlen(\"hello\")\n"                          /* 10 */
           "HEY CHRISTMAS TREE xs: [4]i32\n"                                                         /* 11 */
           "DO IT NOW qsort(&xs, 4, PUMPING IRON(i32), cmp)\n"                                       /* 12 */
           "HEY CHRISTMAS TREE f: fn(c_int) c_int YOU SET US UP abs\n"                              /* 13 */
           "HEY CHRISTMAS TREE e: **c_char YOU SET US UP environ\n"                                  /* 14 */
           "TALK TO THE HAND n, f(-3), timezone\n"                                                   /* 15 */
           "HEY CHRISTMAS TREE w: i64 YOU SET US UP n\n"                                             /* 16: E0302 c_size -> i64 */
           "YOU HAVE BEEN TERMINATED\n");
    CHECK_STR(ts, codes(&fx), "E0302:16");
    {
        Decl *sl = extern_named(fx.root, "strlen"), *ev = extern_named(fx.root, "environ");
        Decl *mn = main_of(fx.root);
        Expr *a = init_of(stmt_at(mn, 0)), *fv = init_of(stmt_at(mn, 3));
        CHECK(ts, sl && sl->func.sym && sl->func.sym->kind == SYM_FUNC && sl->func.sig &&
                      sl->func.sig->ret->kind == TY_C_SIZE && sl->ext.c_name && sl->ext.canonical == sl);
        CHECK(ts, sl->func.sym->index == 0 && fx.p->externs[0] == sl);
        CHECK(ts, ev && ev->var.sym && ev->var.sym->kind == SYM_GLOBAL && ev->var.sym->index == 3);
        CHECK(ts, a && a->kind == EXPR_CALL && a->call.args[0]->type &&
                      strcmp(type_name(a->call.args[0]->type), "*const c_char") == 0);
        CHECK(ts, fv && fv->kind == EXPR_NAME && fv->sym && fv->sym->owner == extern_named(fx.root, "abs"));
        CHECK(ts, type_quals(extern_named(fx.root, "timezone")->var.sym->type) == TQ_CONST);
    }
    fx_free(&fx);

    /* E0622 / E0615: C signatures */
    fx_run(ts, &fx,
           "I'M A CYBERNETIC ORGANISM HasStr\n"
           "HEY CHRISTMAS TREE s: str\n"
           "LIVING TISSUE OVER A METAL ENDOSKELETON\n"
           "I'M A CYBERNETIC ORGANISM HasArr\n"
           "HEY CHRISTMAS TREE a: [4]i32\n"
           "LIVING TISSUE OVER A METAL ENDOSKELETON\n"
           "I'M A FRIEND OF SARAH CONNOR f1(a: [4]i32)\n"                               /* 7: E0622 */
           "I'M A FRIEND OF SARAH CONNOR f2() GIVE THESE PEOPLE AIR [2]u8\n"           /* 8: E0622 */
           "I'M A FRIEND OF SARAH CONNOR f3(s: str)\n"                                  /* 9: E0615 */
           "I'M A FRIEND OF SARAH CONNOR f4(h: HasStr)\n"                               /* 10: E0615 */
           "I'M A FRIEND OF SARAH CONNOR f5(h: *HasStr, a: HasArr, p: *[4]i32)\n"       /* 11: fine */
           "I'M A FRIEND OF SARAH CONNOR f6(cb: fn([2]i32) void)\n"                     /* 12: E0622 */
           "I'M A FRIEND OF SARAH CONNOR f7() GIVE THESE PEOPLE AIR []u8\n"            /* 13: E0615 */
           "I'M A FRIEND OF SARAH CONNOR v1: str\n"                                     /* 14: E0615 */
           "@export\n"
           "LISTEN TO ME VERY CAREFULLY ex(a: [2]i32)\n"                                /* 16: E0622 */
           "HASTA LA VISTA, BABY\n");
    CHECK_STR(ts, codes(&fx), "W0504:16 E0622:7 E0622:8 E0615:9 E0615:10 E0622:12 E0615:13 E0615:14 E0622:16");
    CHECK(ts, has_note(&fx, DIAG_E0615, "NUL-terminated"));
    fx_free(&fx);

    /* E0623 reserved C names; the std exemption is for ar_ only */
    {
        const char *files[] = {
            "prog.arnoldc",
            "COME WITH ME IF YOU WANT TO LIVE \"std/libc/fake\"\n"
            "I'M A FRIEND OF SARAH CONNOR ar_x()\n"      /* 2 */
            "I'M A FRIEND OF SARAH CONNOR AR_X()\n"      /* 3 */
            "I'M A FRIEND OF SARAH CONNOR a_x()\n"       /* 4 */
            "I'M A FRIEND OF SARAH CONNOR v_x: i32\n"    /* 5 */
            "I'M A FRIEND OF SARAH CONNOR f_x()\n"       /* 6 */
            "I'M A FRIEND OF SARAH CONNOR t_x()\n"       /* 7 */
            "I'M A FRIEND OF SARAH CONNOR main()\n"      /* 8 */
            "I'M A FRIEND OF SARAH CONNOR int32_t()\n"   /* 9 */
            "I'M A FRIEND OF SARAH CONNOR offsetof()\n"  /* 10 */
            "I'M A FRIEND OF SARAH CONNOR va_list()\n"   /* 11 */
            "I'M A FRIEND OF SARAH CONNOR SIZE_MAX()\n"  /* 12 */
            "I'M A FRIEND OF SARAH CONNOR register()\n"  /* 13 */
            "I'M A FRIEND OF SARAH CONNOR fine_name()\n"
            "@export(\"main\")\n"
            "LISTEN TO ME VERY CAREFULLY m()\n"          /* 16 (span: the string on 15) */
            "HASTA LA VISTA, BABY\n"
            "@export(\"ar_go\")\n"
            "LISTEN TO ME VERY CAREFULLY go()\n"
            "HASTA LA VISTA, BABY\n",
            "std/libc/fake.arnoldc",
            ("I'M A FRIEND OF SARAH CONNOR ar_stdout() GIVE THESE PEOPLE AIR *void\n"
             "I'M A FRIEND OF SARAH CONNOR v_bad()\n"),
        };
        FxOpts fo;
        memset(&fo, 0, sizeof fo);
        fo.std_mod[1] = true;
        fx_build(ts, &fx, &fo, files, 4, true, true);
        CHECK_STR(ts, codes(&fx), "W0504:16 E0623:2 E0623:3 E0623:4 E0623:5 E0623:6 E0623:7 E0623:8 E0623:9 E0623:10 "
                                  "E0623:11 E0623:12 E0623:13 E0623:std/libc/fake.arnoldc:2 E0623:15 E0623:18");
        fx_free(&fx);
    }

    /* E0614: one C symbol, many declarations */
    {
        const char *files[] = {
            "prog.arnoldc",
            "COME WITH ME IF YOU WANT TO LIVE \"a\"\n"
            "COME WITH ME IF YOU WANT TO LIVE \"b\"\n"
            "I'M A FRIEND OF SARAH CONNOR puts(s: *const c_char) GIVE THESE PEOPLE AIR c_int\n"
            "I'M A FRIEND OF SARAH CONNOR abs(x: c_int) GIVE THESE PEOPLE AIR c_int\n"
            "I'M A FRIEND OF SARAH CONNOR clash: i32\n"
            "@export(\"hook\")\n"
            "LISTEN TO ME VERY CAREFULLY h1()\n"
            "HASTA LA VISTA, BABY\n"
            "@export\n"
            "LISTEN TO ME VERY CAREFULLY labs(x: c_long) GIVE THESE PEOPLE AIR c_long\n" /* 10: E0614 vs b's extern */
            "I'LL BE BACK x\n"
            "HASTA LA VISTA, BABY\n",
            "a.arnoldc",
            "I'M A FRIEND OF SARAH CONNOR puts(s: *const c_char) GIVE THESE PEOPLE AIR c_int\n" /* same: fine */
            "I'M A FRIEND OF SARAH CONNOR abs(x: i64) GIVE THESE PEOPLE AIR i64\n"             /* 2: E0614 */
            "I'M A FRIEND OF SARAH CONNOR clash(x: i32)\n"                                       /* 3: E0614 */
            "@export(\"hook\")\n"                                                                /* 4: E0614 */
            "LISTEN TO ME VERY CAREFULLY h2()\n"
            "HASTA LA VISTA, BABY\n",
            "b.arnoldc",
            "I'M A FRIEND OF SARAH CONNOR labs(x: c_long) GIVE THESE PEOPLE AIR c_long\n",
        };
        fx_build(ts, &fx, NULL, files, 6, true, true);
        CHECK_STR(ts, codes(&fx), "W0504:7 E0614:a.arnoldc:2 E0614:a.arnoldc:3 E0614:10 E0614:a.arnoldc:4");
        if (vec_len(fx.p->modules) == 3) {
            Decl *p1 = extern_named(fx.root, "puts"), *p2 = extern_named(fx.p->modules[1], "puts");
            CHECK(ts, p1 && p2 && p1->ext.canonical == p1 && p2->ext.canonical == p1);
            CHECK(ts, func_named(fx.root, "h1")->ffi.c_name && strcmp(func_named(fx.root, "h1")->ffi.c_name, "hook") == 0);
            CHECK(ts, strcmp(func_named(fx.root, "labs")->ffi.c_name, "labs") == 0);
        }
        fx_free(&fx);
    }

    /* externs with the same name as a function of the module: E0203; an
     * extern twice in one module with one signature is fine */
    fx_run(ts, &fx,
           "I'M A FRIEND OF SARAH CONNOR f()\n"
           "I'M A FRIEND OF SARAH CONNOR f()\n"
           "LISTEN TO ME VERY CAREFULLY g()\n"
           "HASTA LA VISTA, BABY\n"
           "I'M A FRIEND OF SARAH CONNOR g()\n");
    CHECK_STR(ts, codes(&fx), "E0203:5 W0504:3");
    fx_free(&fx);

    /* a deliberately mistyped extern (strlen returning i32) is the user's claim */
    fx_run(ts, &fx,
           "I'M A FRIEND OF SARAH CONNOR strlen(s: *const c_char) GIVE THESE PEOPLE AIR i32\n"
           "IT'S SHOWTIME\n"
           "TALK TO THE HAND strlen(\"abc\")\n"
           "YOU HAVE BEEN TERMINATED\n");
    CHECK_STR(ts, codes(&fx), "");
    fx_free(&fx);

    /* an extern variable is never a constant, but its address is an address
     * constant (§4.3), also of an element or field; [N]T extern variables
     * are fine (only C signatures exclude arrays, E0622) */
    fx_run(ts, &fx,
           "I'M A FRIEND OF SARAH CONNOR ev: c_int\n"
           "HEY CHRISTMAS TREE g: c_int YOU SET US UP ev\n"           /* 2: E0316 */
           "HEY CHRISTMAS TREE p: *c_int YOU SET US UP &ev\n"         /* 3: ok */
           "I'M A FRIEND OF SARAH CONNOR tab: [4]i32\n"               /* 4: ok */
           "HEY CHRISTMAS TREE q: *i32 YOU SET US UP &tab[2]\n"       /* 5: ok */
           "HEY CHRISTMAS TREE r: i32 YOU SET US UP tab[1]\n"         /* 6: E0316 */
           "I'M A FRIEND OF SARAH CONNOR strs: [2]str\n"              /* 7: E0615 */
           "IT'S SHOWTIME\n"
           "GET TO THE CHOPPER ev HERE IS MY INVITATION 3\n"
           "TALK TO THE HAND ev, tab[3], *p, *q\n"
           "YOU HAVE BEEN TERMINATED\n");
    CHECK_STR(ts, codes(&fx), "E0316:2 E0316:6 E0615:7");
    fx_free(&fx);
}

/* ---- C interop types ---------------------------------------------------------------------- */

static void test_c_types(TestState *ts) {
    Fixture fx;
    fx_run(ts, &fx,
           "IT'S SHOWTIME\n"
           "HEY CHRISTMAS TREE a: c_int YOU SET US UP 5\n"                  /* 2 */
           "HEY CHRISTMAS TREE b: i32 YOU SET US UP a\n"                    /* 3 */
           "HEY CHRISTMAS TREE c: c_int YOU SET US UP b\n"                  /* 4 */
           "HEY CHRISTMAS TREE l: c_long YOU SET US UP 1\n"                 /* 5 */
           "HEY CHRISTMAS TREE i: i64 YOU SET US UP l\n"                    /* 6 */
           "GET TO THE CHOPPER l HERE IS MY INVITATION i\n"                 /* 7 */
           "HEY CHRISTMAS TREE ch: c_char YOU SET US UP 'A'\n"              /* 8 */
           "HEY CHRISTMAS TREE ch2: c_char YOU SET US UP 65\n"              /* 9 */
           "HEY CHRISTMAS TREE ch3: c_char YOU SET US UP 200\n"             /* 10: E0310 */
           "HEY CHRISTMAS TREE ch4: c_char YOU SET US UP '\\xff'\n"         /* 11: E0310 (> 127) */
           "HEY CHRISTMAS TREE n: i32 YOU SET US UP ch\n"                   /* 12: E0302 */
           "HEY CHRISTMAS TREE u: u8 YOU SET US UP 1\n"                     /* 13 */
           "GET TO THE CHOPPER ch HERE IS MY INVITATION u\n"                /* 14: E0302 */
           "HEY CHRISTMAS TREE s1: i64 YOU SET US UP l GET UP i\n"          /* 15: i64 */
           "HEY CHRISTMAS TREE s2: i64 YOU SET US UP a GET UP i\n"          /* 16: i64 */
           "HEY CHRISTMAS TREE s3: i32 YOU SET US UP ch GET UP b\n"         /* 17: E0313 */
           "HEY CHRISTMAS TREE big: u64 YOU SET US UP 1\n"                  /* 18 */
           "HEY CHRISTMAS TREE s4: u64 YOU SET US UP l GET UP big\n"        /* 19: E0315 */
           "HEY CHRISTMAS TREE eq: bool YOU SET US UP ch == 'A'\n"          /* 20 */
           "HEY CHRISTMAS TREE cast: i32 YOU SET US UP I'M A COP YOU IDIOT(i32, ch)\n" /* 21 */
           "HEY CHRISTMAS TREE sz: c_size YOU SET US UP 3\n"                /* 22 */
           "HEY CHRISTMAS TREE uz: u64 YOU SET US UP sz\n"                  /* 23: c_size -> u64 implicit */
           "HEY CHRISTMAS TREE p: *const c_char YOU SET US UP \"hi\"\n"     /* 24 */
           "HEY CHRISTMAS TREE pu: *const u8 YOU SET US UP p\n"             /* 25: E0302 */
           "TALK TO THE HAND a, l, ch, sz\n"                                /* 26 */
           "TALK TO THE HAND p\n"                                           /* 27: W0409 */
           "YOU HAVE BEEN TERMINATED\n");
    CHECK_STR(ts, codes(&fx), "E0310:10 E0310:11 E0302:12 E0302:14 E0313:17 E0315:19 E0302:25 W0409:27");
    {
        Decl *mn = main_of(fx.root);
        Expr *s1 = init_of(stmt_at(mn, 13)), *s2 = init_of(stmt_at(mn, 14)), *ch = init_of(stmt_at(mn, 6));
        Expr *eq = init_of(stmt_at(mn, 18));
        CHECK_STR(ts, tn(s1), "i64");
        CHECK_STR(ts, tn(s2), "i64");
        CHECK(ts, ch && ch->kind == EXPR_INT && ch->type && ch->type->kind == TY_C_CHAR && ch->cv.bits == 65);
        CHECK(ts, eq && eq->kind == EXPR_BINARY && eq->binary.rhs->type->kind == TY_C_CHAR);
        CHECK(ts, has_note(&fx, DIAG_W0409, "printf"));
        CHECK(ts, has_note(&fx, DIAG_E0313, "c_char"));
        /* the help widens the c_char (never a target-dependent narrowing) */
        CHECK(ts, has_note(&fx, DIAG_E0313, "`I'M A COP YOU IDIOT(i32, ch)`"));
        CHECK(ts, !has_note(&fx, DIAG_E0313, "I'M A COP YOU IDIOT(c_char"));
        /* 200 as a c_char: c_uchar, not a cast whose value differs per target */
        CHECK(ts, has_note(&fx, DIAG_E0310, "`c_uchar`"));
        CHECK(ts, has_note(&fx, DIAG_E0310, "200 on some targets and -56 on others"));
        CHECK(ts, !has_note(&fx, DIAG_E0310, "I'M A COP YOU IDIOT(c_char, 200)"));
    }
    fx_free(&fx);

    /* E0313 helps: widen the c_char; else both to a type holding both */
    fx_run(ts, &fx,
           "IT'S SHOWTIME\n"
           "HEY CHRISTMAS TREE ch: c_char YOU SET US UP 'a'\n"
           "HEY CHRISTMAS TREE u: u8 YOU SET US UP 1\n"
           "HEY CHRISTMAS TREE r YOU SET US UP u GET UP ch\n"       /* 4: E0313, both to i16 */
           "HEY CHRISTMAS TREE d: c_char YOU SET US UP -3\n"        /* 5: E0310, c_schar */
           "YOU HAVE BEEN TERMINATED\n");
    CHECK_STR(ts, codes(&fx), "E0313:4 E0310:5");
    CHECK(ts, has_note(&fx, DIAG_E0313, "`I'M A COP YOU IDIOT(i16, ch)` and `I'M A COP YOU IDIOT(i16, u)`"));
    CHECK(ts, has_note(&fx, DIAG_E0310, "`c_schar`"));
    fx_free(&fx);

    /* c_* names are type names in type position only: legacy variables named c_int */
    fx_run(ts, &fx,
           "IT'S SHOWTIME\n"
           "HEY CHRISTMAS TREE c_int\n"
           "YOU SET US UP 5\n"
           "HEY CHRISTMAS TREE y: c_int YOU SET US UP c_int\n"
           "TALK TO THE HAND c_int, y\n"
           "YOU HAVE BEEN TERMINATED\n");
    CHECK_STR(ts, codes(&fx), "");
    fx_free(&fx);

    /* c_float / c_double are f32 / f64; a type named like a c_* type is E0220 */
    fx_run(ts, &fx,
           "I'M A CYBERNETIC ORGANISM c_long\n"
           "HEY CHRISTMAS TREE x: i32\n"
           "LIVING TISSUE OVER A METAL ENDOSKELETON\n"
           "IT'S SHOWTIME\n"
           "HEY CHRISTMAS TREE f: c_float YOU SET US UP 1.5\n"
           "HEY CHRISTMAS TREE g: f32 YOU SET US UP f\n"
           "HEY CHRISTMAS TREE d: c_double YOU SET US UP g\n"
           "YOU HAVE BEEN TERMINATED\n");
    CHECK_STR(ts, codes(&fx), "E0220:1");
    fx_free(&fx);
}

/* ---- variadic calls ------------------------------------------------------------------------ */

static void test_variadic_calls(TestState *ts) {
    Fixture fx;
    fx_run(ts, &fx,
           "I'M A FRIEND OF SARAH CONNOR printf(fmt: *const c_char, ...) GIVE THESE PEOPLE AIR c_int\n" /* 1 */
           "CRUSH YOUR ENEMIES Small: u8\n"
           "A\n"
           "HEAR THE LAMENTATION OF THEIR WOMEN\n"
           "CRUSH YOUR ENEMIES Wide: i64\n"
           "B\n"
           "HEAR THE LAMENTATION OF THEIR WOMEN\n"
           "IT'S SHOWTIME\n"                                                                    /* 8 */
           "HEY CHRISTMAS TREE b8: i8 YOU SET US UP 1\n"                                       /* 9 */
           "HEY CHRISTMAS TREE f: f32 YOU SET US UP 1.5\n"                                     /* 10 */
           "HEY CHRISTMAS TREE t: bool YOU SET US UP @NO PROBLEMO\n"                           /* 11 */
           "HEY CHRISTMAS TREE ch: c_char YOU SET US UP 'x'\n"                                 /* 12 */
           "HEY CHRISTMAS TREE w: u64 YOU SET US UP 1\n"                                       /* 13 */
           "DO IT NOW printf(\"%d %f %d %c %s %llu\\n\", b8, f, t, ch, \"s\", w)\n"           /* 14 */
           "DO IT NOW printf(\"%d %ld %f %p %d\\n\", 5, 5000000000, 2.5, @PLAIN ZERO, @I LIED)\n" /* 15 */
           "DO IT NOW printf(\"%d %lld\\n\", Small.A, Wide.B)\n"                               /* 16 */
           "DO IT NOW printf(\"%d\\n\", 10000000000000000000)\n"                               /* 17: E0310 */
           "DO IT NOW printf()\n"                                                              /* 18: E0207 */
           "HEY CHRISTMAS TREE s: str YOU SET US UP \"abc\"\n"                                 /* 19 */
           "DO IT NOW printf(\"%s\", s)\n"                                                     /* 20: E0617 */
           "HEY CHRISTMAS TREE xs: [2]i32\n"
           "DO IT NOW printf(\"%p\", xs)\n"                                                    /* 22: E0617 */
           "DO IT NOW printf(\"%p\", xs[:])\n"                                                 /* 23: E0617 */
           "DO IT NOW printf(\"%p\", {1, 2})\n"                                                /* 24: E0617 */
           "HEY CHRISTMAS TREE fp: fn(*const c_char, ...) c_int YOU SET US UP printf\n"       /* 25 */
           "DO IT NOW fp(\"%d\", b8)\n"                                                        /* 26 */
           "YOU HAVE BEEN TERMINATED\n");
    CHECK_STR(ts, codes(&fx), "E0310:17 E0207:18 E0617:20 E0617:22 E0617:23 E0617:24");
    CHECK(ts, has_note(&fx, DIAG_E0617, "%.*s"));
    CHECK(ts, has_note(&fx, DIAG_E0617, "not NUL-terminated"));
    {
        /* an array has no .ptr: its help names only &xs[0]; a slice's .ptr */
        size_t i, arrays = 0, slices = 0;
        for (i = 0; i < vec_len(fx.c.diag.diags); i++) {
            const Diagnostic *d = fx.c.diag.diags[i];
            size_t j;
            if (d->code != DIAG_E0617) continue;
            for (j = 0; j < vec_len(d->notes); j++) {
                if (strstr(d->notes[j].msg, "`&xs[0]`") && !strstr(d->notes[j].msg, ".ptr")) arrays++;
                if (strstr(d->notes[j].msg, "`xs[:].ptr`")) slices++;
            }
        }
        CHECK(ts, arrays == 1 && slices == 1);
    }
    {
        Decl *mn = main_of(fx.root);
        Expr *c1 = call_of(stmt_at(mn, 5)), *c2 = call_of(stmt_at(mn, 6)), *c3 = call_of(stmt_at(mn, 7));
        Expr *c4 = call_of(stmt_at(mn, 17));
        if (c1 && vec_len(c1->call.args) == 7) {
            CHECK(ts, c1->call.variadic && c1->call.nfixed == 1);
            CHECK_STR(ts, tn(c1->call.args[0]), "*const c_char");
            CHECK_STR(ts, tn(c1->call.args[1]), "c_int");
            CHECK(ts, c1->call.args[1]->kind == EXPR_CONV);
            CHECK_STR(ts, tn(c1->call.args[2]), "f64");
            CHECK_STR(ts, tn(c1->call.args[3]), "c_int");
            CHECK_STR(ts, tn(c1->call.args[4]), "c_int");
            CHECK(ts, unconv(c1->call.args[4])->type->kind == TY_C_CHAR);
            CHECK_STR(ts, tn(c1->call.args[5]), "*const c_char");
            CHECK(ts, c1->call.args[5]->kind == EXPR_STRING);
            CHECK_STR(ts, tn(c1->call.args[6]), "u64");
        } else {
            CHECK(ts, false);
        }
        if (c2 && vec_len(c2->call.args) == 6) {
            CHECK_STR(ts, tn(c2->call.args[1]), "c_int");
            CHECK_STR(ts, tn(c2->call.args[2]), "c_long");
            CHECK_STR(ts, tn(c2->call.args[3]), "f64");
            CHECK_STR(ts, tn(c2->call.args[4]), "*void");
            CHECK_STR(ts, tn(c2->call.args[5]), "c_int");
        } else {
            CHECK(ts, false);
        }
        if (c3 && vec_len(c3->call.args) == 3) {
            CHECK_STR(ts, tn(c3->call.args[1]), "c_int");
            CHECK_STR(ts, tn(c3->call.args[2]), "i64");
            CHECK(ts, c3->call.args[2]->kind == EXPR_CONV);
        } else {
            CHECK(ts, false);
        }
        CHECK(ts, c4 && c4->call.indirect && c4->call.variadic && c4->call.nfixed == 1 &&
                      strcmp(tn(c4->call.args[1]), "c_int") == 0);
    }
    fx_free(&fx);
}

/* An untyped constant EXPRESSION through `...` is computed exactly and its
 * VALUE picks c_int or c_long (decision (g)); a non-constant one (`1 << k`)
 * is picked by its literals. */
static void test_variadic_const_exprs(TestState *ts) {
    Fixture fx;
    fx_run(ts, &fx,
           "I'M A FRIEND OF SARAH CONNOR printf(fmt: *const c_char, ...) GIVE THESE PEOPLE AIR c_int\n" /* 1 */
           "IT'S SHOWTIME\n"                                                                    /* 2 */
           "HEY CHRISTMAS TREE k: i32 YOU SET US UP 3\n"                                       /* 3 */
           "DO IT NOW printf(\"%d %ld %ld %d\", 3000000000 GET DOWN 2999999999, "
           "1 WHAT A HOTHEAD 40, 2147483647 GET UP 1, (1 WHAT A HOTHEAD 40) HE HAD TO SPLIT (1 WHAT A HOTHEAD 20) "
           "HE HAD TO SPLIT 1048576)\n"                                                         /* 4 */
           "DO IT NOW printf(\"%d %ld\", 1 WHAT A HOTHEAD k, 5000000000 WHAT A HOTHEAD k)\n"  /* 5 */
           "DO IT NOW printf(\"%ld\", 1 WHAT A HOTHEAD 64)\n"                                 /* 6: E0310 */
           "YOU HAVE BEEN TERMINATED\n");
    CHECK_STR(ts, codes(&fx), "E0310:6");
    {
        Decl *mn = main_of(fx.root);
        Expr *c1 = call_of(stmt_at(mn, 1)), *c2 = call_of(stmt_at(mn, 2));
        if (c1 && vec_len(c1->call.args) == 5) {
            CHECK_STR(ts, tn(c1->call.args[1]), "c_int");
            CHECK(ts, c1->call.args[1]->cv.known && c1->call.args[1]->cv.bits == 1);
            CHECK_STR(ts, tn(c1->call.args[2]), "c_long");
            CHECK(ts, c1->call.args[2]->cv.known && c1->call.args[2]->cv.bits == ((uint64_t)1 << 40));
            CHECK_STR(ts, tn(c1->call.args[3]), "c_long");
            CHECK(ts, c1->call.args[3]->cv.known && c1->call.args[3]->cv.bits == 2147483648u);
            CHECK_STR(ts, tn(c1->call.args[4]), "c_int");
            CHECK(ts, c1->call.args[4]->cv.known && c1->call.args[4]->cv.bits == 1);
        } else {
            CHECK(ts, false);
        }
        if (c2 && vec_len(c2->call.args) == 3) {
            CHECK_STR(ts, tn(c2->call.args[1]), "c_int");
            CHECK_STR(ts, tn(c2->call.args[2]), "c_long");
        } else {
            CHECK(ts, false);
        }
    }
    CHECK(ts, msg_of(&fx, DIAG_E0310) && strstr(msg_of(&fx, DIAG_E0310), "c_long"));
    fx_free(&fx);
}

/* ---- variadic definitions ------------------------------------------------------------------ */

static void test_variadic_defs(TestState *ts) {
    Fixture fx;
    fx_run(ts, &fx,
           "I'M A FRIEND OF SARAH CONNOR vprintf(fmt: *const c_char, ap: c_va_list) GIVE THESE PEOPLE AIR c_int\n" /* 1 */
           "LISTEN TO ME VERY CAREFULLY sum(n: c_int, ...) GIVE THESE PEOPLE AIR i64\n"            /* 2 */
           "HEY CHRISTMAS TREE t: i64 YOU SET US UP 0\n"
           "TWO WEEKS i FROM 0 UNTIL n\n"
           "GET TO THE CHOPPER t GET UP @va_arg(c_long)\n"                                         /* 5 */
           "CHILL\n"
           "HEY CHRISTMAS TREE d: f64 YOU SET US UP @va_arg(f64)\n"
           "HEY CHRISTMAS TREE p: *const c_char YOU SET US UP @va_arg(*const c_char)\n"
           "I'LL BE BACK t\n"
           "HASTA LA VISTA, BABY\n"
           "LISTEN TO ME VERY CAREFULLY say(fmt: *const c_char, ...) GIVE THESE PEOPLE AIR c_int\n" /* 11 */
           "DO IT NOW vprintf(fmt, @va_rest())\n"
           "I'LL BE BACK vprintf(fmt, @va_rest())\n"
           "HASTA LA VISTA, BABY\n"
           "LISTEN TO ME VERY CAREFULLY bad(fmt: *const c_char, ...)\n"                            /* 15 */
           "HEY CHRISTMAS TREE a: i8 YOU SET US UP @va_arg(i8)\n"                                  /* 16: E0620 */
           "HEY CHRISTMAS TREE b: f32 YOU SET US UP @va_arg(f32)\n"                                /* 17: E0620 */
           "HEY CHRISTMAS TREE c: str YOU SET US UP @va_arg(str)\n"                                /* 18: E0617 */
           "HEY CHRISTMAS TREE l: c_va_list\n"                                                     /* 19: E0621 */
           "HEY CHRISTMAS TREE r YOU SET US UP @va_rest()\n"                                       /* 20: E0621 */
           "DO IT NOW say(fmt, @va_rest())\n"                                                      /* 21: E0621 */
           "DO IT NOW vprintf(fmt, 0)\n"                                                           /* 22: E0621 */
           "HEY CHRISTMAS TREE e: bool YOU SET US UP @va_arg(bool)\n"                              /* 23: E0620 */
           "HASTA LA VISTA, BABY\n"
           "LISTEN TO ME VERY CAREFULLY plain(x: i32)\n"                                           /* 25 */
           "HEY CHRISTMAS TREE a: i32 YOU SET US UP @va_arg(i32)\n"                                /* 26: E0619 */
           "DO IT NOW vprintf(\"x\", @va_rest())\n"                                                /* 27: E0619 */
           "HASTA LA VISTA, BABY\n"
           "LISTEN TO ME VERY CAREFULLY last(c: u8, ...)\n"                                        /* 29: E0616 */
           "HASTA LA VISTA, BABY\n"
           "LISTEN TO ME VERY CAREFULLY takes(l: c_va_list)\n"                                     /* 31: E0621 */
           "HASTA LA VISTA, BABY\n"
           "LISTEN TO ME VERY CAREFULLY gives() GIVE THESE PEOPLE AIR c_va_list\n"                /* 33: E0621 */
           "HASTA LA VISTA, BABY\n"
           "I'M A CYBERNETIC ORGANISM Holder\n"
           "HEY CHRISTMAS TREE l: c_va_list\n"                                                     /* 36: E0621 */
           "LIVING TISSUE OVER A METAL ENDOSKELETON\n"
           "I'M A FRIEND OF SARAH CONNOR vp(fmt: *const c_char, ap: *c_va_list)\n"                 /* 38: E0621 */
           "IT'S SHOWTIME\n"                                                                        /* 39 */
           "TALK TO THE HAND sum(3, 1, 2, 3), say(\"%d\", 4)\n"
           "HEY CHRISTMAS TREE fv: fn(c_int, ...) i64 YOU SET US UP sum\n"
           "TALK TO THE HAND fv(1, 2)\n"
           "YOU HAVE BEEN TERMINATED\n");
    CHECK_STR(ts, codes(&fx), "E0621:36 E0616:29 E0621:31 E0621:33 E0621:38 E0620:16 E0620:17 E0617:18 E0621:19 "
                              "E0621:20 E0621:21 E0621:22 E0620:23 E0619:26 E0619:27");
    CHECK(ts, has_note(&fx, DIAG_E0620, "read `c_int` and cast"));
    {
        Decl *sum = func_named(fx.root, "sum"), *say = func_named(fx.root, "say"), *plain = func_named(fx.root, "plain");
        CHECK(ts, sum && sum->func.uses_va && sum->func.sig && sum->func.sig->variadic &&
                      sum->func.sig->fn_type && sum->func.sig->fn_type->variadic);
        CHECK(ts, say && say->func.uses_va);
        CHECK(ts, plain && !plain->func.uses_va);
        if (say) {
            Expr *c = call_of(stmt_at(say, 0));
            CHECK(ts, c && vec_len(c->call.args) == 2 && c->call.args[1]->kind == EXPR_INTRINSIC &&
                          c->call.args[1]->type && c->call.args[1]->type->kind == TY_C_VA_LIST);
        }
    }
    fx_free(&fx);
}

/* ---- build constants and compile-time ifs ----------------------------------------------- */

static void test_build_constants(TestState *ts) {
    Fixture fx;
    FxOpts fo;
    const char *files[2];
    const BuildConfig *cfg;
    memset(&fo, 0, sizeof fo);
    fo.defines[0] = "LEVEL=3";
    fo.defines[1] = "NAME=arnold";
    fo.defines[2] = "FAST";
    files[0] = "prog.arnoldc";
    files[1] = "IT CAN'T BE BARGAINED WITH K: i32 YOU SET US UP @flag(\"LEVEL\") YOU'RE FIRED 2\n" /* 1 */
               "HEY CHRISTMAS TREE os: str YOU SET US UP @os\n"                        /* 2 */
               "IT'S SHOWTIME\n"
               "TALK TO THE HAND @os, @arch, @debug, @has_flag(\"FAST\"), @flag(\"NAME\"), K\n" /* 4 */
               "HEY CHRISTMAS TREE fast: bool YOU SET US UP @flag(\"FAST\")\n"
               "HEY CHRISTMAS TREE nope: i32 YOU SET US UP @flag(\"NOPE\")\n"          /* 6: E0625 */
               "HEY CHRISTMAS TREE same: bool YOU SET US UP @os == \"macos\"\n"        /* 7: E0336 (str) */
               "YOU HAVE BEEN TERMINATED\n";
    fx_build(ts, &fx, &fo, files, 2, true, true);
    CHECK_STR(ts, codes(&fx), "E0625:6 E0336:7"); /* @os is a `str`: the M4 str rules */
    cfg = compiler_build_config(&fx.c);
    {
        Decl *k = global_named(fx.root, "K"), *os = global_named(fx.root, "os");
        Stmt *pr = stmt_at(main_of(fx.root), 0);
        CHECK(ts, k && k->var.init->cv.known && k->var.init->cv.bits == 6);
        CHECK(ts, os && os->var.init->kind == EXPR_STRING && strcmp(os->var.init->str_lit.bytes, cfg->os) == 0);
        CHECK(ts, pr && pr->kind == STMT_PRINT && vec_len(pr->print.args) == 6 &&
                      pr->print.args[0]->kind == EXPR_STRING && pr->print.args[2]->kind == EXPR_BOOL &&
                      pr->print.args[3]->kind == EXPR_BOOL && pr->print.args[3]->bool_lit.value &&
                      pr->print.args[4]->kind == EXPR_STRING &&
                      strcmp(pr->print.args[4]->str_lit.bytes, "arnold") == 0);
        CHECK(ts, pr->print.args[2]->bool_lit.value == compiler_checks_enabled(&fx.c));
    }
    fx_free(&fx);
}

static void test_comptime(TestState *ts) {
    Fixture fx;
    FxOpts fo;
    memset(&fo, 0, sizeof fo);
    fo.defines[0] = "MODE=2";
    {
        /* the taken arm is merged (no E0203 between the arms); nested ifs; an
         * import inside one; errors in untaken arms are never resolved */
        const char *files[] = {
            "prog.arnoldc",
            "BECAUSE I'M GOING TO SAY PLEASE @flag(\"MODE\") == 2\n"
            "COME WITH ME IF YOU WANT TO LIVE \"lib\"\n"
            "LISTEN TO ME VERY CAREFULLY pick() GIVE THESE PEOPLE AIR i32\n"
            "I'LL BE BACK lib.two()\n"
            "HASTA LA VISTA, BABY\n"
            "BECAUSE I'M GOING TO SAY PLEASE @has_flag(\"NOPE\")\n"
            "HEY CHRISTMAS TREE broken: i32 YOU SET US UP undefined_thing\n"
            "BULLSHIT\n"
            "IT CAN'T BE BARGAINED WITH INNER: i32 YOU SET US UP 7\n"
            "YOU HAVE NO RESPECT FOR LOGIC\n"
            "BULLSHIT\n"
            "LISTEN TO ME VERY CAREFULLY pick() GIVE THESE PEOPLE AIR i32\n"
            "I'LL BE BACK not_declared\n"
            "HASTA LA VISTA, BABY\n"
            "YOU HAVE NO RESPECT FOR LOGIC\n"
            "IT'S SHOWTIME\n"
            "TALK TO THE HAND pick(), INNER\n"
            "YOU HAVE BEEN TERMINATED\n",
            "lib.arnoldc",
            "LISTEN TO ME VERY CAREFULLY two() GIVE THESE PEOPLE AIR i32\n"
            "I'LL BE BACK 2\n"
            "HASTA LA VISTA, BABY\n",
        };
        fx_build(ts, &fx, &fo, files, 4, true, true);
        CHECK_STR(ts, all_codes(&fx), "");
        CHECK(ts, vec_len(fx.p->modules) == 2);
        CHECK(ts, vec_len(fx.root->comptime_ifs) == 1 && fx.root->comptime_ifs[0]->comptime_if.taken == 0 &&
                      fx.root->comptime_ifs[0]->comptime_if.evaluated);
        CHECK(ts, global_named(fx.root, "INNER") && !global_named(fx.root, "broken"));
        CHECK(ts, vec_len(fx.root->decls) == 2 && fx.root->decls[0]->kind == DECL_FUNC); /* source order */
        fx_free(&fx);
    }
    {
        /* E0412 (one per condition: the if takes no arm), E0625, E0306 */
        const char *files[] = {
            "prog.arnoldc",
            "IT CAN'T BE BARGAINED WITH K: i32 YOU SET US UP 1\n"
            "BECAUSE I'M GOING TO SAY PLEASE K == 1 KNOCK KNOCK f()\n"          /* 2: E0412 at K */
            "LISTEN TO ME VERY CAREFULLY a()\n"
            "HASTA LA VISTA, BABY\n"
            "BULLSHIT\n"
            "LISTEN TO ME VERY CAREFULLY a()\n"
            "HASTA LA VISTA, BABY\n"
            "YOU HAVE NO RESPECT FOR LOGIC\n"
            "BECAUSE I'M GOING TO SAY PLEASE 1.5 YOU HIT LIKE A VEGETARIAN 2\n" /* 9: E0412 */
            "YOU HAVE NO RESPECT FOR LOGIC\n"
            "BECAUSE I'M GOING TO SAY PLEASE @flag(\"UNSET\") == 1\n"           /* 11: E0625 */
            "YOU HAVE NO RESPECT FOR LOGIC\n"
            "BECAUSE I'M GOING TO SAY PLEASE @os\n"                             /* 13: E0306 */
            "YOU HAVE NO RESPECT FOR LOGIC\n"
            "BECAUSE I'M GOING TO SAY PLEASE @os == 1\n"                        /* 15: E0313 */
            "YOU HAVE NO RESPECT FOR LOGIC\n"
            "BECAUSE I'M GOING TO SAY PLEASE PUMPING IRON(i32) == 4\n"          /* 17: E0412 */
            "YOU HAVE NO RESPECT FOR LOGIC\n"
            "BECAUSE I'M GOING TO SAY PLEASE (1 << 3) + 2 * 3 == 14 KNOCK KNOCK @arch != \"\"\n"
            "IT CAN'T BE BARGAINED WITH OK: i32 YOU SET US UP 1\n"
            "YOU HAVE NO RESPECT FOR LOGIC\n",
        };
        fx_build(ts, &fx, &fo, files, 2, false, false);
        CHECK_STR(ts, all_codes(&fx), "E0412:2 E0412:9 E0625:11 E0306:13 E0313:15 E0412:17");
        CHECK(ts, has_note(&fx, DIAG_E0412, "before any declaration"));
        CHECK_STR(ts, pos_of(&fx, DIAG_E0412), "2:33");
        CHECK(ts, fx.root->comptime_ifs[0]->comptime_if.taken == -1 && !fx.root->comptime_ifs[0]->comptime_if.evaluated);
        CHECK(ts, vec_len(fx.root->decls) == 0 && global_named(fx.root, "OK"));
        fx_free(&fx);
    }
}

/* Deeply nested compile-time ifs (the parser's MAX_BLOCK_DEPTH bounds them;
 * comptime_apply is iterative). */
static void test_comptime_deep(TestState *ts) {
    enum { D = 900 };
    Fixture fx;
    StrBuf sb;
    const char *files[2];
    Arena a;
    size_t i;
    arena_init(&a, 0);
    strbuf_init(&sb, &a);
    for (i = 0; i < D; i++) strbuf_puts(&sb, "BECAUSE I'M GOING TO SAY PLEASE 1 + 1 == 2\n");
    strbuf_puts(&sb, "IT CAN'T BE BARGAINED WITH DEEP: i32 YOU SET US UP 1\n");
    for (i = 0; i < D; i++) strbuf_puts(&sb, "YOU HAVE NO RESPECT FOR LOGIC\n");
    files[0] = "prog.arnoldc";
    files[1] = strbuf_cstr(&sb);
    fx_build(ts, &fx, NULL, files, 2, true, true);
    CHECK_STR(ts, all_codes(&fx), "");
    CHECK(ts, global_named(fx.root, "DEEP") != NULL);
    fx_free(&fx);
    arena_free(&a);
}

/* comptime_eval on its own. */
static void test_comptime_eval(TestState *ts) {
    Options o;
    Compiler c;
    const SourceFile *src;
    AstModule *m;
    ComptimeValue v;
    const char *text = "BECAUSE I'M GOING TO SAY PLEASE (10 - 3) * -2 + 0x10 % 5\n"
                       "YOU HAVE NO RESPECT FOR LOGIC\n"
                       "BECAUSE I'M GOING TO SAY PLEASE \"ab\" == \"ab\" KNOCK KNOCK NOT TO BE (\"ab\" != \"ab\")\n"
                       "YOU HAVE NO RESPECT FOR LOGIC\n"
                       "BECAUSE I'M GOING TO SAY PLEASE IF IT BLEEDS @debug WE CAN KILL IT 1 BULLSHIT 2\n"
                       "YOU HAVE NO RESPECT FOR LOGIC\n"
                       "BECAUSE I'M GOING TO SAY PLEASE 1 << 100 > 0\n"
                       "YOU HAVE NO RESPECT FOR LOGIC\n"
                       "BECAUSE I'M GOING TO SAY PLEASE 1 / 0\n"
                       "YOU HAVE NO RESPECT FOR LOGIC\n";
    options_init(&o);
    o.plain = true;
    o.color = COLOR_NEVER;
    o.error_limit = 0;
    compiler_init(&c, &o);
    src = source_add(&c.sources, "ct.arnoldc", text, strlen(text));
    m = parse_module(&c, src);
    CHECK(ts, !diag_has_errors(&c.diag) && vec_len(m->comptime_ifs) == 5);
    if (vec_len(m->comptime_ifs) == 5) {
        const BuildConfig *cfg = compiler_build_config(&c);
        CHECK(ts, comptime_eval(&c, m->comptime_ifs[0]->comptime_if.arms[0].cond, cfg, &v) && v.kind == CT_INT &&
                      v.neg && v.mag == 13);
        CHECK(ts, comptime_eval(&c, m->comptime_ifs[1]->comptime_if.arms[0].cond, cfg, &v) && v.kind == CT_BOOL &&
                      v.b);
        CHECK(ts, comptime_eval(&c, m->comptime_ifs[2]->comptime_if.arms[0].cond, cfg, &v) && v.kind == CT_INT &&
                      v.mag == (cfg->debug ? 1u : 2u));
        CHECK(ts, comptime_eval(&c, m->comptime_ifs[3]->comptime_if.arms[0].cond, cfg, &v) && v.kind == CT_BOOL &&
                      v.b);
        CHECK(ts, !comptime_eval(&c, m->comptime_ifs[4]->comptime_if.arms[0].cond, cfg, &v));
        CHECK(ts, vec_len(c.diag.diags) == 1 && c.diag.diags[0]->code == DIAG_E0316);
    }
    compiler_free(&c);
}

/* -c: no W0504 for a library without IT'S SHOWTIME. */
static void test_library(TestState *ts) {
    Fixture fx;
    FxOpts fo;
    const char *files[2];
    memset(&fo, 0, sizeof fo);
    fo.compile_only = true;
    files[0] = "prog.arnoldc";
    files[1] = "@export\n"
               "LISTEN TO ME VERY CAREFULLY score(x: i32) GIVE THESE PEOPLE AIR i32\n"
               "I'LL BE BACK x GET UP 1\n"
               "HASTA LA VISTA, BABY\n";
    fx_build(ts, &fx, &fo, files, 2, true, true);
    CHECK_STR(ts, codes(&fx), "");
    CHECK(ts, fx.sema_ok && func_named(fx.root, "score")->ffi.c_name &&
                  strcmp(func_named(fx.root, "score")->ffi.c_name, "score") == 0);
    fx_free(&fx);
    fx_build(ts, &fx, NULL, files, 2, true, true);
    CHECK_STR(ts, codes(&fx), "W0504:2");
    fx_free(&fx);
}

/* 10^4 modules in an import chain, and a qualifier of each. */
static void test_deep_chain(TestState *ts) {
    enum { N = 10000 };
    Options o;
    Compiler c;
    AstProgram *p;
    size_t i;
    options_init(&o);
    o.plain = true;
    o.color = COLOR_NEVER;
    o.error_limit = 0;
    compiler_init(&c, &o);
    p = ARENA_NEW(&c.arena, AstProgram);
    for (i = 0; i < N; i++) {
        char *path = arena_printf(&c.arena, "m%zu.arnoldc", i);
        char *text = i + 1 < N ? arena_printf(&c.arena,
                                              "COME WITH ME IF YOU WANT TO LIVE \"m%zu\" AS nx\n"
                                              "IT CAN'T BE BARGAINED WITH K: i32 YOU SET US UP nx.K GET UP 1\n",
                                              i + 1)
                               : arena_printf(&c.arena, "IT CAN'T BE BARGAINED WITH K: i32 YOU SET US UP 0\n");
        const SourceFile *src = source_add(&c.sources, path, text, strlen(text));
        AstModule *m = parse_module(&c, src);
        m->mangle_path = arena_printf(&c.arena, "m%zu", i);
        if (i == 0) m->is_root = true;
        vec_push(&c.arena, p->modules, m);
    }
    for (i = 0; i + 1 < N; i++) {
        p->modules[i]->imports[0]->import_.target = p->modules[i + 1];
        p->modules[i + 1]->imported_from = p->modules[i]->imports[0];
    }
    p->root = p->modules[0];
    ast_program_index(&c.arena, p);
    CHECK(ts, !diag_has_errors(&c.diag));
    CHECK(ts, sema_check_program(&c, p));
    CHECK(ts, p->globals[0]->var.init->cv.known && p->globals[0]->var.init->cv.bits == N - 1);
    compiler_free(&c);
}

int main(void) {
    TestState ts = {0, 0};
    test_qualified_basics(&ts);
    test_same_names(&ts);
    test_no_import_all(&ts);
    test_qualifier_errors(&ts);
    test_cycles(&ts);
    test_externs(&ts);
    test_c_types(&ts);
    test_variadic_calls(&ts);
    test_variadic_const_exprs(&ts);
    test_variadic_defs(&ts);
    test_build_constants(&ts);
    test_comptime(&ts);
    test_comptime_eval(&ts);
    test_comptime_deep(&ts);
    test_library(&ts);
    test_deep_chain(&ts);
    printf("test_sema_m6: %d checks, %d failures\n", ts.checks, ts.failures);
    return ts.failures ? 1 : 0;
}
