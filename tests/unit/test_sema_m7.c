/* test_sema_m7.c - unit tests for the M7 semantic analysis (src/sema,
 * sema.h "M7"): defers (ids, checking at the defer, E0516 and the copy
 * count of sema_defer_copies), TRUST ME and the panic statement (E0306,
 * E0302, terminators), STAY HERE statics (the global initialiser rules,
 * E0316, addresses of earlier statics, no W0509), for-in loops (every
 * source kind, by-pointer binding and its errors E0323 E0324 E0325, E0302,
 * E0347 with helps, break / continue through a switch), labels and gotos
 * (legal forward / backward / out-of-loop jumps, E0211 E0212 E0511 E0512
 * E0513 E0514 with their notes), flow over the goto graph (E0501, W0507,
 * implicit_return of legacy methods), static assertions (pass 1x: E0418
 * with operand values, E0419, E0306, modules and compile-time arms), the
 * W0409 help naming std/str.from_c, and large inputs (20,000 labels, a
 * 20,000-long backward goto chain, 900 nested blocks), all driven through
 * the real parser. check_m7_guarantees verifies S66-S72 on every accepted
 * program. The fixture is test_sema_m6.c's (multi-module programs built in
 * memory the way the loader does).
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
#include "sema/sema_internal.h"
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
static const Expr *unconv(const Expr *e) {
    while (e && e->kind == EXPR_CONV) e = e->conv.operand;
    return e;
}

/* ---- helpers for M7 ------------------------------------------------------------------- */

#define MAIN(body) "IT'S SHOWTIME\n" body "YOU HAVE BEEN TERMINATED\n"

/* Run one root file; codes() then lists sema's diagnostics. */
static void run1(TestState *ts, Fixture *fx, const char *text) { fx_run(ts, fx, text); }

/* One program, its expected sema diagnostics ("E0512:5 W0507:9"). */
static void expect_codes(TestState *ts, const char *text, const char *want, int line) {
    Fixture fx;
    run1(ts, &fx, text);
    ts->checks++;
    if (strcmp(codes(&fx), want) != 0) {
        ts->failures++;
        fprintf(stderr, "%s:%d: codes: got \"%s\", want \"%s\"\n%s\n", __FILE__, line, codes(&fx), want, render_all(&fx));
    }
    fx_free(&fx);
}
#define EXPECT_CODES(ts, text, want) expect_codes((ts), (text), (want), __LINE__)

/* Every statement of a function, depth first in source order (an explicit
 * stack; else-if arms are statements of their else blocks). */
typedef struct StmtList {
    Stmt **v;
} StmtList;

static void collect_block(Arena *a, StmtList *out, const Block *b);
static void collect_stmt(Arena *a, StmtList *out, Stmt *st) {
    size_t i;
    vec_push(a, out->v, st);
    switch (st->kind) {
    case STMT_IF:
        collect_block(a, out, &st->if_.then_block);
        if (st->if_.has_else) collect_block(a, out, &st->if_.else_block);
        break;
    case STMT_WHILE: collect_block(a, out, &st->while_.body); break;
    case STMT_FOR: collect_block(a, out, &st->for_.body); break;
    case STMT_DO_WHILE: collect_block(a, out, &st->do_.body); break;
    case STMT_FOR_IN: collect_block(a, out, &st->for_in.body); break;
    case STMT_SWITCH:
        for (i = 0; i < vec_len(st->switch_.cases); i++) collect_block(a, out, &st->switch_.cases[i].body);
        break;
    case STMT_DEFER:
        if (st->defer.body) collect_stmt(a, out, st->defer.body);
        break;
    default: break;
    }
}
static void collect_block(Arena *a, StmtList *out, const Block *b) {
    size_t i;
    for (i = 0; i < vec_len(b->stmts); i++) collect_stmt(a, out, b->stmts[i]);
}

/* The n-th (0-based) statement of kind k of function d. */
static Stmt *nth_kind(Fixture *fx, Decl *d, StmtKind k, size_t n) {
    StmtList l = {NULL};
    size_t i;
    if (!d) return NULL;
    collect_block(&fx->c.arena, &l, &d->func.body);
    for (i = 0; i < vec_len(l.v); i++)
        if (l.v[i]->kind == k && n-- == 0) return l.v[i];
    return NULL;
}

/* Is b one of the blocks enclosing (or equal to) the block holding st in d? */
static bool block_holds(const Block *b, const Stmt *st) {
    size_t i;
    for (i = 0; i < vec_len(b->stmts); i++)
        if (b->stmts[i] == st) return true;
    return false;
}

static const LoopInfo *loop_of(const Stmt *st) {
    switch (st->kind) {
    case STMT_WHILE: return &st->while_.loop;
    case STMT_FOR: return &st->for_.loop;
    case STMT_DO_WHILE: return &st->do_.loop;
    case STMT_FOR_IN: return &st->for_in.loop;
    default: return NULL;
    }
}

/* S66-S72 on a program sema accepted. */
static void check_m7_guarantees(TestState *ts, Fixture *fx) {
    size_t mi, fi, i;
    for (mi = 0; mi < vec_len(fx->p->modules); mi++) {
        AstModule *m = fx->p->modules[mi];
        for (fi = 0; fi < vec_len(m->decls); fi++) {
            Decl *d = m->decls[fi];
            StmtList l = {NULL};
            uint32_t last_defer = 0, last_label = 0;
            collect_block(&fx->c.arena, &l, &d->func.body);
            for (i = 0; i < vec_len(l.v); i++) {
                Stmt *st = l.v[i];
                const LoopInfo *li = loop_of(st);
                switch (st->kind) {
                case STMT_DEFER: {
                    Stmt *b = st->defer.body;
                    CHECK(ts, st->defer.defer_id == last_defer + 1); /* S66: unique, source order */
                    last_defer = st->defer.defer_id;
                    CHECK(ts, b && (b->kind == STMT_CALL || b->kind == STMT_PRINT || b->kind == STMT_FREE ||
                                    b->kind == STMT_ASSERT || b->kind == STMT_PANIC || b->kind == STMT_EXIT ||
                                    (b->kind == STMT_ASSIGN && b->assign.form != ASSIGN_CHAIN)));
                    break;
                }
                case STMT_ASSERT: /* S67 */
                    CHECK(ts, st->assert_.cond && st->assert_.cond->type && type_is_bool(st->assert_.cond->type));
                    CHECK(ts, st->assert_.cond_text != NULL);
                    CHECK(ts, !st->assert_.msg || type_is_str(st->assert_.msg->type));
                    break;
                case STMT_PANIC: /* S69 */
                    CHECK(ts, !st->panic.msg || type_is_str(st->panic.msg->type));
                    break;
                case STMT_GOTO: /* S70 */
                    CHECK(ts, st->goto_.target && st->goto_.target_info && st->goto_.target_info->targeted);
                    if (st->goto_.target && st->goto_.target_info) {
                        const LabelTarget *lt = st->goto_.target_info;
                        CHECK(ts, st->goto_.target->kind == STMT_LABEL ? lt == &st->goto_.target->label.target
                                                                       : loop_of(st->goto_.target) &&
                                                                             lt == &loop_of(st->goto_.target)->target);
                        CHECK(ts, lt->block && block_holds(lt->block, st->goto_.target));
                        CHECK(ts, st->goto_.backward == (st->goto_.target->span.lo < st->span.lo));
                    }
                    break;
                case STMT_LABEL: /* S71 */
                    CHECK(ts, st->label.target.label_id == last_label + 1 && st->label.target.block);
                    last_label = st->label.target.label_id;
                    break;
                case STMT_FOR_IN: /* S72 */
                    CHECK(ts, st->for_in.src != FORIN_NONE && st->for_in.elem_sym && st->for_in.elem_type &&
                                  st->for_in.elem_init);
                    CHECK(ts, (st->for_in.index_sym == NULL) == (st->for_in.index.name == NULL));
                    if (st->for_in.index_sym) {
                        CHECK(ts, st->for_in.index_sym->type->kind == TY_USIZE);
                        CHECK(ts, st->for_in.index_sym->index + 1 == st->for_in.elem_sym->index);
                    }
                    if (st->for_in.elem_sym && st->for_in.elem_init) {
                        const Expr *leaf = unconv(st->for_in.elem_init);
                        CHECK(ts, st->for_in.elem_init->type == type_unqual(st->for_in.elem_sym->type));
                        CHECK(ts, leaf->kind == EXPR_FORIN_ELEM && leaf->forin_elem.loop == st);
                        CHECK(ts, d->func.locals[st->for_in.elem_sym->index] == st->for_in.elem_sym);
                    }
                    CHECK(ts, type_unqual(st->for_in.elem_type) == st->for_in.elem_type);
                    break;
                case STMT_DECL:
                    if (st->decl.is_static) { /* S68 */
                        Symbol *sym = st->decl.sym;
                        CHECK(ts, sym && sym->kind == SYM_VAR && sym->is_static);
                        if (sym) CHECK(ts, d->func.locals[sym->index] == sym);
                        if (sym && st->decl.init) CHECK(ts, st->decl.init->type == type_unqual(sym->type));
                    }
                    break;
                default:
                    break;
                }
                if (li && li->label.name) { /* S71 for labelled loops */
                    CHECK(ts, li->target.label_id == last_label + 1 && li->target.block);
                    last_label = li->target.label_id;
                }
            }
        }
        for (i = 0; i < vec_len(m->static_asserts); i++) {
            const AssertInfo *a = &m->static_asserts[i]->assert_;
            CHECK(ts, a->evaluated && a->holds); /* S67 */
        }
    }
}

/* A program sema must accept (no diagnostics at all, warnings included). */
static void expect_clean(TestState *ts, const char *text, int line) {
    Fixture fx;
    run1(ts, &fx, text);
    ts->checks++;
    if (!fx.sema_ok || vec_len(fx.c.diag.diags) != 0) {
        ts->failures++;
        fprintf(stderr, "%s:%d: expected a clean program, got \"%s\"\n%s\n", __FILE__, line, all_codes(&fx),
                render_all(&fx));
    } else {
        check_m7_guarantees(ts, &fx);
    }
    fx_free(&fx);
}
#define EXPECT_CLEAN(ts, text) expect_clean((ts), (text), __LINE__)

/* ---- defers ------------------------------------------------------------------------ */

static void test_defer(TestState *ts) {
    Fixture fx;
    /* every permitted body kind; ids in source order; checked at the defer */
    run1(ts, &fx,
         "LISTEN TO ME VERY CAREFULLY close(n: i32)\n"
         "HASTA LA VISTA, BABY\n"
         "IT'S SHOWTIME\n"                                                              /* 3 */
         "HEY CHRISTMAS TREE x: i32 YOU SET US UP 1\n"
         "HEY CHRISTMAS TREE p: *i32 YOU SET US UP REMEMBER IT FOR YOU WHOLESALE(i32)\n"
         "REMEMBER WHEN I SAID I'D KILL YOU LAST DO IT NOW close(x)\n"
         "REMEMBER WHEN I SAID I'D KILL YOU LAST GET TO THE CHOPPER x HERE IS MY INVITATION 2\n"
         "REMEMBER WHEN I SAID I'D KILL YOU LAST GET TO THE CHOPPER x GET UP 3\n"
         "REMEMBER WHEN I SAID I'D KILL YOU LAST IT'S TURBO TIME x\n"
         "REMEMBER WHEN I SAID I'D KILL YOU LAST TALK TO THE HAND x\n"
         "REMEMBER WHEN I SAID I'D KILL YOU LAST YOU'VE JUST BEEN ERASED p\n"
         "REMEMBER WHEN I SAID I'D KILL YOU LAST TRUST ME x > 0, \"positive\"\n"
         "REMEMBER WHEN I SAID I'D KILL YOU LAST WHAT THE FUCK DID I DO WRONG \"late\"\n"
         "REMEMBER WHEN I SAID I'D KILL YOU LAST I WON'T BE BACK 3\n"
         "TALK TO THE HAND \"body\"\n" /* 15: no W0507 (defers never terminate) */
         "YOU HAVE BEEN TERMINATED\n");
    CHECK_STR(ts, codes(&fx), "");
    if (fx.sema_ok) {
        Decl *mn = main_of(fx.root);
        Stmt *d0 = nth_kind(&fx, mn, STMT_DEFER, 0), *d8 = nth_kind(&fx, mn, STMT_DEFER, 8);
        check_m7_guarantees(ts, &fx);
        CHECK(ts, d0 && d0->defer.defer_id == 1 && d8 && d8->defer.defer_id == 9);
        CHECK(ts, d0 && d0->defer.body->kind == STMT_CALL && d0->defer.body->call.call->call.callee->sym &&
                      d0->defer.body->call.call->call.callee->sym->kind == SYM_FUNC);
    }
    fx_free(&fx);
    /* names resolve AT the defer: a later declaration is not visible */
    EXPECT_CODES(ts,
                 MAIN("REMEMBER WHEN I SAID I'D KILL YOU LAST TALK TO THE HAND later\n" /* 2 E0202 */
                      "HEY CHRISTMAS TREE later: i32\n"),
                 "E0202:2");
    /* the deferred statement is type-checked like any statement */
    EXPECT_CODES(ts,
                 MAIN("HEY CHRISTMAS TREE s: str YOU SET US UP \"a\"\n"
                      "REMEMBER WHEN I SAID I'D KILL YOU LAST GET TO THE CHOPPER s HERE IS MY INVITATION 5\n" /* 3 */
                      "REMEMBER WHEN I SAID I'D KILL YOU LAST TRUST ME s\n"),                                  /* 4 */
                 "E0302:3 E0306:4");
    /* a deferred exit / panic changes no reachability: E0501 stays */
    EXPECT_CODES(ts,
                 "LISTEN TO ME VERY CAREFULLY f() GIVE THESE PEOPLE AIR i32\n"
                 "REMEMBER WHEN I SAID I'D KILL YOU LAST I WON'T BE BACK 1\n"
                 "REMEMBER WHEN I SAID I'D KILL YOU LAST WHAT THE FUCK DID I DO WRONG\n"
                 "HASTA LA VISTA, BABY\n" MAIN(""),
                 "E0501:4");
    /* a defer in a nested block, loops and cases; ids per function */
    run1(ts, &fx,
         "LISTEN TO ME VERY CAREFULLY f(n: i32)\n"
         "REMEMBER WHEN I SAID I'D KILL YOU LAST TALK TO THE HAND 1\n"
         "STICK AROUND n > 0\n"
         "REMEMBER WHEN I SAID I'D KILL YOU LAST HE'LL LIVE n\n"
         "WHO IS YOUR DADDY AND WHAT DOES HE DO n\n"
         "MY DAD IS 1\n"
         "REMEMBER WHEN I SAID I'D KILL YOU LAST TALK TO THE HAND n\n"
         "GET OUT\n"
         "STOP WHINING\n"
         "CHILL\n"
         "HASTA LA VISTA, BABY\n"
         "LISTEN TO ME VERY CAREFULLY g()\n"
         "REMEMBER WHEN I SAID I'D KILL YOU LAST TALK TO THE HAND 2\n"
         "HASTA LA VISTA, BABY\n" MAIN("DO IT NOW f(2)\nDO IT NOW g()\n"));
    CHECK_STR(ts, codes(&fx), "");
    if (fx.sema_ok) {
        check_m7_guarantees(ts, &fx);
        CHECK(ts, nth_kind(&fx, func_named(fx.root, "g"), STMT_DEFER, 0)->defer.defer_id == 1);
        CHECK(ts, nth_kind(&fx, func_named(fx.root, "f"), STMT_DEFER, 2)->defer.defer_id == 3);
    }
    fx_free(&fx);
}

/* Build "f" with `ndef` defers at the top and `nret` early returns. */
static const char *defer_grid(Arena *a, int ndef, int nret) {
    StrBuf sb;
    int i;
    strbuf_init(&sb, a);
    strbuf_puts(&sb, "LISTEN TO ME VERY CAREFULLY f(n: i32) GIVE THESE PEOPLE AIR i32\n");
    for (i = 0; i < ndef; i++) strbuf_printf(&sb, "REMEMBER WHEN I SAID I'D KILL YOU LAST TALK TO THE HAND %d\n", i);
    for (i = 0; i < nret; i++)
        strbuf_printf(&sb, "BECAUSE I'M GOING TO SAY PLEASE n == %d\nI'LL BE BACK %d\nYOU HAVE NO RESPECT FOR LOGIC\n", i, i);
    strbuf_puts(&sb, "I'LL BE BACK 0\nHASTA LA VISTA, BABY\n" MAIN("TALK TO THE HAND f(1)\n"));
    return strbuf_cstr(&sb);
}

static uint64_t copies_of(Fixture *fx, const char *fname, const Stmt **most) {
    Decl *d = fname ? func_named(fx->root, fname) : main_of(fx->root);
    Sema s; /* sema_defer_copies only uses the arena */
    memset(&s, 0, sizeof s);
    s.c = &fx->c;
    return d ? sema_defer_copies(&s, &d->func, most, NULL, NULL) : 0;
}

static void test_defer_copies(TestState *ts) {
    Fixture fx;
    const Stmt *most = NULL;
    Arena a;
    arena_init(&a, 0);
    /* 200 x 200: 200 returns + the final one copy all 200, each block end
     * its own (the body's 200) */
    run1(ts, &fx, defer_grid(&a, 200, 200));
    CHECK_STR(ts, codes(&fx), "");
    CHECK(ts, copies_of(&fx, "f", &most) == 200u * 201u + 200u);
    CHECK(ts, most && most->defer.defer_id == 1);
    { /* the byte budget: every copy weighs its statement's source length
       * (" TALK TO THE HAND 7" is 19 bytes, two- and three-digit ids more) */
        Decl *fd = func_named(fx.root, "f");
        Sema s2;
        uint64_t nb = 0;
        const Stmt *mb = NULL;
        memset(&s2, 0, sizeof s2);
        s2.c = &fx.c;
        CHECK(ts, fd && sema_defer_copies(&s2, &fd->func, NULL, &nb, &mb) == 200u * 201u + 200u);
        CHECK(ts, nb >= 19u * (200u * 201u + 200u) && nb <= 21u * (200u * 201u + 200u));
        CHECK(ts, nb < SEMA_MAX_DEFER_BYTES);
        CHECK(ts, mb && mb->defer.defer_id >= 11); /* a two- or three-digit one */
    }
    fx_free(&fx);
    /* 1001 x 1000: more than SEMA_MAX_DEFER_COPIES, one E0516 at the opener */
    run1(ts, &fx, defer_grid(&a, 1001, 1000));
    CHECK_STR(ts, codes(&fx), "E0516:1");
    CHECK(ts, has_note(&fx, DIAG_E0516, "copied most often"));
    fx_free(&fx);
    /* 317 x 316: 317 x 318 = 100,806 copies, just over (bytes inside) */
    run1(ts, &fx, defer_grid(&a, 317, 316));
    CHECK_STR(ts, codes(&fx), "E0516:1");
    fx_free(&fx);
    /* 315 x 314: 315 x 316 = 99,540 copies, inside both budgets */
    run1(ts, &fx, defer_grid(&a, 315, 314));
    CHECK_STR(ts, codes(&fx), "");
    fx_free(&fx);
    /* break / continue copy the scopes up to the loop body; a return all of
     * them; a goto the ones inside its target block, plus (backward) the
     * target block's defers after the label */
    run1(ts, &fx,
         "LISTEN TO ME VERY CAREFULLY f(n: i32)\n"                          /* 1 */
         "REMEMBER WHEN I SAID I'D KILL YOU LAST TALK TO THE HAND 1\n"     /* A */
         "LET'S PARTY top\n"
         "REMEMBER WHEN I SAID I'D KILL YOU LAST TALK TO THE HAND 2\n"     /* B */
         "STICK AROUND n > 0\n"
         "REMEMBER WHEN I SAID I'D KILL YOU LAST TALK TO THE HAND 3\n"     /* C */
         "BECAUSE I'M GOING TO SAY PLEASE n == 5\n"
         "REMEMBER WHEN I SAID I'D KILL YOU LAST TALK TO THE HAND 4\n"     /* D */
         "GET OUT\n"                                                       /* D C */
         "YOU HAVE NO RESPECT FOR LOGIC\n"                                 /* end of then: D */
         "BECAUSE I'M GOING TO SAY PLEASE n == 6\n"
         "DON'T DISTURB MY FRIEND HE'S DEAD TIRED\n"                       /* C */
         "YOU HAVE NO RESPECT FOR LOGIC\n"
         "BECAUSE I'M GOING TO SAY PLEASE n == 7\n"
         "I'LL BE BACK\n"                                                  /* C B A */
         "YOU HAVE NO RESPECT FOR LOGIC\n"
         "BECAUSE I'M GOING TO SAY PLEASE n == 8\n"
         "SEE YOU AT THE PARTY top\n"                                      /* C, then B (after top) */
         "YOU HAVE NO RESPECT FOR LOGIC\n"
         "HE'LL LIVE n\n"
         "CHILL\n"                                                         /* end of body: C */
         "HASTA LA VISTA, BABY\n" MAIN("DO IT NOW f(9)\n"));               /* end: B A */
    CHECK_STR(ts, codes(&fx), "");
    /* A: return + end = 2; B: return + goto + end = 3; C: break, continue,
     * return, goto, end = 5; D: break + end = 2 */
    CHECK(ts, copies_of(&fx, "f", &most) == 12u);
    CHECK(ts, most && most->defer.defer_id == 3);
    fx_free(&fx);
    /* a backward goto from a nested block into the label's block re-runs
     * the defers after the label only */
    run1(ts, &fx,
         "LISTEN TO ME VERY CAREFULLY f(n: i32)\n"
         "REMEMBER WHEN I SAID I'D KILL YOU LAST TALK TO THE HAND 1\n" /* A: end = 1 */
         "LET'S PARTY again\n"
         "REMEMBER WHEN I SAID I'D KILL YOU LAST TALK TO THE HAND 2\n" /* B: goto + end = 2 */
         "BECAUSE I'M GOING TO SAY PLEASE n > 0\n"
         "HE'LL LIVE n\n"
         "SEE YOU AT THE PARTY again\n"
         "YOU HAVE NO RESPECT FOR LOGIC\n"
         "REMEMBER WHEN I SAID I'D KILL YOU LAST TALK TO THE HAND 3\n" /* C: end = 1 */
         "HASTA LA VISTA, BABY\n" MAIN("DO IT NOW f(1)\n"));
    CHECK_STR(ts, codes(&fx), "");
    CHECK(ts, copies_of(&fx, "f", NULL) == 4u);
    fx_free(&fx);
    /* deep nesting: one defer per level, a return at the bottom: n + n */
    {
        StrBuf sb;
        int i, n = 300;
        strbuf_init(&sb, &a);
        strbuf_puts(&sb, "LISTEN TO ME VERY CAREFULLY f(n: i32)\n");
        for (i = 0; i < n; i++)
            strbuf_puts(&sb, "REMEMBER WHEN I SAID I'D KILL YOU LAST TALK TO THE HAND n\nBECAUSE I'M GOING TO SAY PLEASE n > 0\n");
        strbuf_puts(&sb, "I'LL BE BACK\n");
        for (i = 0; i < n; i++) strbuf_puts(&sb, "YOU HAVE NO RESPECT FOR LOGIC\n");
        strbuf_puts(&sb, "HASTA LA VISTA, BABY\n" MAIN("DO IT NOW f(1)\n"));
        run1(ts, &fx, strbuf_cstr(&sb));
        CHECK_STR(ts, codes(&fx), "");
        CHECK(ts, copies_of(&fx, "f", NULL) == 2u * (uint64_t)n);
        fx_free(&fx);
    }
    arena_free(&a);
}

/* ---- TRUST ME and the panic statement ----------------------------------------------- */

static void test_assert_panic(TestState *ts) {
    Fixture fx;
    run1(ts, &fx,
         MAIN("HEY CHRISTMAS TREE n: i32 YOU SET US UP 3\n"
              "HEY CHRISTMAS TREE p: *i32 YOU SET US UP &n\n"
              "HEY CHRISTMAS TREE m: str YOU SET US UP \"why\"\n"
              "TRUST ME n > 0\n"                     /* 5: bool */
              "TRUST ME n, \"nonzero\"\n"            /* 6: integer truthiness, literal message */
              "TRUST ME p, m\n"                      /* 7: pointer, str variable */
              "TRUST ME @NO PROBLEMO, @os\n"         /* 8: a build constant is a str */
              "BECAUSE I'M GOING TO SAY PLEASE n > 5\n"
              "WHAT THE FUCK DID I DO WRONG \"too big\"\n"
              "YOU HAVE NO RESPECT FOR LOGIC\n"
              "BECAUSE I'M GOING TO SAY PLEASE n > 6\n"
              "WHAT THE FUCK DID I DO WRONG m\n"
              "YOU HAVE NO RESPECT FOR LOGIC\n"
              "BECAUSE I'M GOING TO SAY PLEASE n > 7\n"
              "WHAT THE FUCK DID I DO WRONG\n"
              "YOU HAVE NO RESPECT FOR LOGIC\n"));
    CHECK_STR(ts, codes(&fx), "");
    if (fx.sema_ok) {
        Stmt *a1 = nth_kind(&fx, main_of(fx.root), STMT_ASSERT, 1), *pn = nth_kind(&fx, main_of(fx.root), STMT_PANIC, 0);
        check_m7_guarantees(ts, &fx);
        CHECK(ts, a1 && a1->assert_.cond->kind == EXPR_CONV && type_is_bool(a1->assert_.cond->type));
        CHECK(ts, a1 && a1->assert_.msg->kind == EXPR_STRING && type_is_str(a1->assert_.msg->type));
        CHECK(ts, pn && pn->panic.msg && type_is_str(pn->panic.msg->type));
    }
    fx_free(&fx);
    /* condition and message types */
    run1(ts, &fx,
         "I'M A CYBERNETIC ORGANISM P\nHEY CHRISTMAS TREE x: i32\nLIVING TISSUE OVER A METAL ENDOSKELETON\n"
         MAIN("HEY CHRISTMAS TREE s: str YOU SET US UP \"x\"\n"               /* 5 */
              "HEY CHRISTMAS TREE r: P\n"
              "HEY CHRISTMAS TREE c: *const c_char YOU SET US UP \"c\"\n"
              "HEY CHRISTMAS TREE b: []u8\n"
              "TRUST ME s\n"                                                  /* 9 E0306 */
              "TRUST ME r\n"                                                  /* 10 E0306 */
              "TRUST ME 1.5\n"                                                /* 11 E0306 */
              "TRUST ME @NO PROBLEMO, 42\n"                                   /* 12 E0302 */
              "TRUST ME @NO PROBLEMO, c\n"                                    /* 13 E0302 from_c */
              "TRUST ME @NO PROBLEMO, b\n"                                    /* 14 E0302 cast */
              "WHAT THE FUCK DID I DO WRONG 800\n"));                         /* 15 E0302 */
    CHECK_STR(ts, codes(&fx), "E0306:9 E0306:10 E0306:11 E0302:12 E0302:13 E0302:14 E0302:15");
    CHECK(ts, has_note(&fx, DIAG_E0302, "str.from_int(42)"));
    CHECK_STR(ts, msg_of(&fx, DIAG_E0302), "mismatched types: the message of `TRUST ME` must be a `str`, not an untyped integer constant");
    fx_free(&fx);
    run1(ts, &fx, MAIN("HEY CHRISTMAS TREE c: *const c_char YOU SET US UP \"c\"\nTRUST ME @NO PROBLEMO, c\n"));
    CHECK(ts, has_note(&fx, DIAG_E0302, "str.from_c(c)"));
    fx_free(&fx);
    /* terminators: a panic and a constant-false TRUST ME end a typed
     * function; W0507 after them; a constant-true TRUST ME is no terminator */
    EXPECT_CODES(ts,
                 "LISTEN TO ME VERY CAREFULLY f(n: i32) GIVE THESE PEOPLE AIR i32\n"
                 "BECAUSE I'M GOING TO SAY PLEASE n > 0\n"
                 "I'LL BE BACK n\n"
                 "YOU HAVE NO RESPECT FOR LOGIC\n"
                 "WHAT THE FUCK DID I DO WRONG \"negative\"\n"
                 "TALK TO THE HAND n\n" /* 6 W0507 */
                 "HASTA LA VISTA, BABY\n"
                 "LISTEN TO ME VERY CAREFULLY g(n: i32) GIVE THESE PEOPLE AIR i32\n"
                 "BECAUSE I'M GOING TO SAY PLEASE n > 0\n"
                 "I'LL BE BACK n\n"
                 "YOU HAVE NO RESPECT FOR LOGIC\n"
                 "TRUST ME @I LIED, \"unreachable\"\n"
                 "TALK TO THE HAND n\n" /* 13 W0507 */
                 "HASTA LA VISTA, BABY\n"
                 "LISTEN TO ME VERY CAREFULLY h() GIVE THESE PEOPLE AIR i32\n"
                 "TRUST ME 1 < 2\n"
                 "HASTA LA VISTA, BABY\n" /* 17 E0501 */
                 MAIN(""),
                 "W0507:6 W0507:13 E0501:17");
    {
        Fixture f2;
        run1(ts, &f2,
             "LISTEN TO ME VERY CAREFULLY f(n: i32) GIVE THESE PEOPLE AIR i32\nWHAT THE FUCK DID I DO WRONG\n"
             "TALK TO THE HAND n\nHASTA LA VISTA, BABY\n" MAIN(""));
        CHECK(ts, has_note(&f2, DIAG_W0507, "WHAT THE FUCK DID I DO WRONG"));
        fx_free(&f2);
    }
    /* legacy methods: a panic ends them too (no implicit `return 1`) */
    run1(ts, &fx,
         "LISTEN TO ME VERY CAREFULLY f\nGIVE THESE PEOPLE AIR\nWHAT THE FUCK DID I DO WRONG\nHASTA LA VISTA, BABY\n"
         "LISTEN TO ME VERY CAREFULLY g\nGIVE THESE PEOPLE AIR\nTRUST ME @I LIED\nHASTA LA VISTA, BABY\n" MAIN(""));
    CHECK_STR(ts, codes(&fx), "W0502:8");
    CHECK(ts, !func_named(fx.root, "f")->func.implicit_return && func_named(fx.root, "g")->func.implicit_return);
    fx_free(&fx);
}

/* ---- STAY HERE ---------------------------------------------------------------------- */

static void test_statics(TestState *ts) {
    Fixture fx;
    run1(ts, &fx,
         "HEY CHRISTMAS TREE g: [4]i32\n"
         "LISTEN TO ME VERY CAREFULLY counter() GIVE THESE PEOPLE AIR *i32\n"   /* 2 */
         "STAY HERE HEY CHRISTMAS TREE calls: i32\n"                            /* 3: zero */
         "STAY HERE HEY CHRISTMAS TREE seed YOU SET US UP 42\n"                /* 4: inferred i32 */
         "STAY HERE HEY CHRISTMAS TREE name YOU SET US UP \"t800\"\n"          /* 5: str */
         "STAY HERE HEY CHRISTMAS TREE pc: *i32 YOU SET US UP &calls\n"        /* 6: earlier static */
         "STAY HERE HEY CHRISTMAS TREE pg: *i32 YOU SET US UP &g[2]\n"         /* 7 */
         "STAY HERE HEY CHRISTMAS TREE sl: []i32 YOU SET US UP g\n"            /* 8 */
         "STAY HERE HEY CHRISTMAS TREE two\n"                                  /* 9: legacy two-line */
         "YOU SET US UP 2\n"
         "STAY HERE HEY CHRISTMAS TREE ar: [2]i32 YOU SET US UP {1, 2}\n"
         "STAY HERE HEY CHRISTMAS TREE half: f64 YOU SET US UP 0.5\n"
         "IT'S TURBO TIME calls\n"
         "I'LL BE BACK &calls\n" /* no W0509 */
         "HASTA LA VISTA, BABY\n"
         MAIN("STAY HERE HEY CHRISTMAS TREE hits: u64\nIT'S TURBO TIME hits\nTALK TO THE HAND counter()\n"));
    CHECK_STR(ts, codes(&fx), "");
    if (fx.sema_ok) {
        Decl *f = func_named(fx.root, "counter");
        Stmt *s0 = stmt_at(f, 0), *s1 = stmt_at(f, 1), *s2 = stmt_at(f, 2);
        check_m7_guarantees(ts, &fx);
        CHECK(ts, s0->decl.sym->is_static && !s0->decl.init && s0->decl.sym->type->kind == TY_I32);
        CHECK(ts, s1->decl.sym->is_static && s1->decl.sym->type->kind == TY_I32 && s1->decl.init->cv.known);
        CHECK(ts, type_is_str(s2->decl.sym->type));
        CHECK(ts, stmt_at(f, 6)->decl.sym->is_static && stmt_at(f, 6)->decl.init->cv.known);
        CHECK(ts, stmt_at(main_of(fx.root), 0)->decl.sym->is_static);
    }
    fx_free(&fx);
    /* initialisers by the global rules (E0316); a later static is not
     * visible yet; a static's VALUE is no constant (only its address) */
    EXPECT_CODES(ts,
                 "HEY CHRISTMAS TREE g: i32\n"
                 "LISTEN TO ME VERY CAREFULLY one() GIVE THESE PEOPLE AIR i32\nI'LL BE BACK 1\nHASTA LA VISTA, BABY\n"
                 "LISTEN TO ME VERY CAREFULLY f(n: i32)\n"                          /* 5 */
                 "STAY HERE HEY CHRISTMAS TREE a: i32 YOU SET US UP n\n"           /* 6 E0316 */
                 "HEY CHRISTMAS TREE local: i32 YOU SET US UP 2\n"
                 "STAY HERE HEY CHRISTMAS TREE b: *i32 YOU SET US UP &local\n"     /* 8 E0316 */
                 "STAY HERE HEY CHRISTMAS TREE c: i32 YOU SET US UP one()\n"       /* 9 E0316 */
                 "STAY HERE HEY CHRISTMAS TREE ok1: *i32 YOU SET US UP &g\n"
                 "STAY HERE HEY CHRISTMAS TREE ok2: **i32 YOU SET US UP &ok1\n"
                 "STAY HERE HEY CHRISTMAS TREE v: i32 YOU SET US UP g\n"           /* 12 E0316 */
                 "STAY HERE HEY CHRISTMAS TREE w: *i32 YOU SET US UP &later\n"     /* 13 E0202 */
                 "STAY HERE HEY CHRISTMAS TREE later: i32\n"
                 "STAY HERE HEY CHRISTMAS TREE u: i32 YOU SET US UP later\n"       /* 15 E0316 */
                 "STAY HERE HEY CHRISTMAS TREE local: i32\n"                       /* 16 E0201 */
                 "HASTA LA VISTA, BABY\n" MAIN(""),
                 "E0316:6 E0316:8 E0316:9 E0316:12 E0202:13 E0316:15 E0201:16");
    /* a static in a nested block shadows (W0209) like a local */
    EXPECT_CODES(ts,
                 MAIN("HEY CHRISTMAS TREE x: i32\nBECAUSE I'M GOING TO SAY PLEASE x > 0\n"
                      "STAY HERE HEY CHRISTMAS TREE x: i32\nTALK TO THE HAND x\nYOU HAVE NO RESPECT FOR LOGIC\n"),
                 "W0209:4");
}

/* ---- for-in ------------------------------------------------------------------------- */

static void test_for_in(TestState *ts) {
    Fixture fx;
    run1(ts, &fx,
         "LISTEN TO ME VERY CAREFULLY three() GIVE THESE PEOPLE AIR [3]i32\nI'LL BE BACK {1, 2, 3}\nHASTA LA VISTA, BABY\n"
         MAIN("HEY CHRISTMAS TREE xs: [3]i32 YOU SET US UP {4, 5, 6}\n"
              "HEY CHRISTMAS TREE cx: const [2]u16 YOU SET US UP {1, 2}\n"
              "HEY CHRISTMAS TREE p: *[3]i32 YOU SET US UP &xs\n"
              "HEY CHRISTMAS TREE sl: []i32 YOU SET US UP xs[0:2]\n"
              "HEY CHRISTMAS TREE cp: *const [3]i32 YOU SET US UP &xs\n"
              "HEY CHRISTMAS TREE s: str YOU SET US UP \"abc\"\n"
              "TWO WEEKS i, x IN xs\nTALK TO THE HAND i, x\nCHILL\n"
              "TWO WEEKS x IN three()\nCHILL\n"
              "TWO WEEKS x IN p\nCHILL\n"
              "TWO WEEKS &x IN sl\nGET TO THE CHOPPER *x HERE IS MY INVITATION 0\nCHILL\n"
              "TWO WEEKS c IN s\nCHILL\n"
              "TWO WEEKS i, SARAH CONNOR c IN \"xyz\"\nCHILL\n"
              "TWO WEEKS &y IN cp\nCHILL\n"
              "TWO WEEKS &y IN cx\nCHILL\n"
              "TWO WEEKS w: i64 IN xs\nCHILL\n"
              "TWO WEEKS &q: *const i32 IN sl\nCHILL\n"));
    CHECK_STR(ts, codes(&fx), "");
    if (fx.sema_ok) {
        Decl *mn = main_of(fx.root);
        Stmt *l[10];
        size_t k;
        for (k = 0; k < 10; k++) l[k] = nth_kind(&fx, mn, STMT_FOR_IN, k);
        check_m7_guarantees(ts, &fx);
        CHECK(ts, l[0]->for_in.src == FORIN_ARRAY_PLACE && l[0]->for_in.elem_type->kind == TY_I32 &&
                      l[0]->for_in.elem_quals == 0 && l[0]->for_in.index_sym);
        CHECK(ts, l[1]->for_in.src == FORIN_ARRAY_VALUE);
        CHECK(ts, l[2]->for_in.src == FORIN_ARRAY_PTR && l[2]->for_in.elem_sym->type->kind == TY_I32);
        CHECK_STR(ts, type_name(l[3]->for_in.elem_sym->type), "*i32");
        CHECK(ts, l[3]->for_in.src == FORIN_SLICE);
        CHECK(ts, l[4]->for_in.src == FORIN_STR && l[4]->for_in.elem_sym->type->kind == TY_U8 &&
                      l[4]->for_in.elem_quals == TQ_CONST);
        CHECK(ts, l[5]->for_in.src == FORIN_STR && type_is_str(l[5]->for_in.source->type));
        CHECK_STR(ts, type_name(l[5]->for_in.elem_sym->type), "*const u8");
        CHECK_STR(ts, type_name(l[6]->for_in.elem_sym->type), "*const i32");
        CHECK_STR(ts, type_name(l[7]->for_in.elem_sym->type), "*const u16");
        CHECK(ts, l[7]->for_in.src == FORIN_ARRAY_PLACE && l[7]->for_in.elem_quals == TQ_CONST);
        CHECK(ts, l[8]->for_in.elem_sym->type->kind == TY_I64 && l[8]->for_in.elem_init->kind == EXPR_CONV);
        CHECK_STR(ts, type_name(l[9]->for_in.elem_sym->type), "*const i32");
        CHECK(ts, l[0]->for_in.loop.loop_id == 1 && l[9]->for_in.loop.loop_id == 10);
    }
    fx_free(&fx);
    /* by-pointer errors and element conversion */
    EXPECT_CODES(ts,
                 "LISTEN TO ME VERY CAREFULLY three() GIVE THESE PEOPLE AIR [3]i32\nI'LL BE BACK {1, 2, 3}\nHASTA LA VISTA, BABY\n"
                 MAIN("TWO WEEKS &x IN three()\nCHILL\n"                          /* 5 E0324 */
                      "HEY CHRISTMAS TREE s: str YOU SET US UP \"abc\"\n"
                      "TWO WEEKS &c: *u8 IN s\nCHILL\n"                           /* 8 E0325 */
                      "HEY CHRISTMAS TREE ca: const [2]i32 YOU SET US UP {1, 2}\n"
                      "TWO WEEKS &c: *i32 IN ca\nCHILL\n"                         /* 11 E0325 */
                      "HEY CHRISTMAS TREE xs: [2]i32 YOU SET US UP {1, 2}\n"
                      "TWO WEEKS x: u8 IN xs\nCHILL\n"                            /* 14 E0302 */
                      "TWO WEEKS i, i IN xs\nCHILL\n"),                           /* 16 E0201 */
                 "E0324:5 E0325:8 E0325:11 E0302:14 E0201:16");
    /* a mismatched element type: one E0302 at the declared type, a label
     * at the source, a help, and NO fix-it (the generic "convert
     * explicitly" one would wrap the declared name: it would not parse) */
    {
        Fixture f2;
        const Diagnostic *d;
        run1(ts, &f2, MAIN("TWO WEEKS c: i8 IN \"abc\"\nCHILL\n"));
        CHECK_STR(ts, codes(&f2), "E0302:2");
        d = first_diag(&f2, DIAG_E0302);
        CHECK(ts, d && vec_len(d->fixits) == 0);
        CHECK_STR(ts, pos_of(&f2, DIAG_E0302), "2:14");
        CHECK(ts, d && d->primary_label && strstr(d->primary_label, "`c` is declared `i8`"));
        CHECK(ts, d && vec_len(d->labels) == 1 && strstr(d->labels[0].msg, "its elements are `u8`"));
        CHECK(ts, has_note(&f2, DIAG_E0302, "I'M A COP YOU IDIOT(i8, c)"));
        fx_free(&f2);
    }
    /* @packed: pointers to misaligned elements (E0323) */
    EXPECT_CODES(ts,
                 "@packed\nI'M A CYBERNETIC ORGANISM H\nHEY CHRISTMAS TREE t: u8\nHEY CHRISTMAS TREE v: [2]u32\n"
                 "LIVING TISSUE OVER A METAL ENDOSKELETON\n"
                 MAIN("HEY CHRISTMAS TREE h: H\nTWO WEEKS x IN h.v\nCHILL\nTWO WEEKS &x IN h.v\nCHILL\n"),
                 "E0323:10");
    /* E0347 with helps */
    {
        Fixture f2;
        run1(ts, &f2,
             "I'M A CYBERNETIC ORGANISM Squad\nHEY CHRISTMAS TREE names: [2]str\nLIVING TISSUE OVER A METAL ENDOSKELETON\n"
             MAIN("HEY CHRISTMAS TREE n: i32 YOU SET US UP 3\n"   /* 5 */
                  "TWO WEEKS x IN n\nCHILL\n"                     /* 6 */
                  "HEY CHRISTMAS TREE p: *i32 YOU SET US UP &n\n"
                  "TWO WEEKS x IN p\nCHILL\n"                     /* 9 */
                  "HEY CHRISTMAS TREE sq: Squad\n"
                  "TWO WEEKS x IN sq\nTALK TO THE HAND x\nCHILL\n" /* 12: x is poison, silent */
                  "TWO WEEKS x IN sq.names\nCHILL\n"
                  "TWO WEEKS x IN 1.5\nCHILL\n"));                /* 17 */
        CHECK_STR(ts, codes(&f2), "E0347:6 E0347:9 E0347:12 E0347:17");
        CHECK(ts, has_note(&f2, DIAG_E0347, "TWO WEEKS x FROM 0 UNTIL n"));
        CHECK_STR(ts, pos_of(&f2, DIAG_E0347), "6:16");
        fx_free(&f2);
        run1(ts, &f2, MAIN("HEY CHRISTMAS TREE n: i32\nHEY CHRISTMAS TREE p: *i32 YOU SET US UP &n\nTWO WEEKS x IN p\nCHILL\n"));
        CHECK(ts, has_note(&f2, DIAG_E0347, "p[0:n]"));
        fx_free(&f2);
    }
    /* break / continue inside a switch inside a for-in target the loop;
     * labelled ones too; a defer and a goto out of the body */
    run1(ts, &fx,
         MAIN("HEY CHRISTMAS TREE xs: [4]i32 YOU SET US UP {1, 2, 3, 4}\n"
              "LET'S PARTY outer\n"
              "TWO WEEKS i, x IN xs\n"
              "REMEMBER WHEN I SAID I'D KILL YOU LAST TALK TO THE HAND i\n"
              "WHO IS YOUR DADDY AND WHAT DOES HE DO x\n"
              "MY DAD IS 1\n"
              "DON'T DISTURB MY FRIEND HE'S DEAD TIRED\n"
              "MY DAD IS 2\n"
              "GET OUT\n"
              "MY DAD IS 3\n"
              "TWO WEEKS y IN xs\n"
              "DON'T DISTURB MY FRIEND HE'S DEAD TIRED outer\n"
              "CHILL\n"
              "YOU LACK DISCIPLINE\n"
              "SEE YOU AT THE PARTY done\n"
              "STOP WHINING\n"
              "CHILL\n"
              "LET'S PARTY done\n"));
    CHECK_STR(ts, codes(&fx), "");
    if (fx.sema_ok) {
        Decl *mn = main_of(fx.root);
        Stmt *outer = nth_kind(&fx, mn, STMT_FOR_IN, 0);
        check_m7_guarantees(ts, &fx);
        CHECK(ts, nth_kind(&fx, mn, STMT_CONTINUE, 0)->jump.target == outer);
        CHECK(ts, nth_kind(&fx, mn, STMT_BREAK, 0)->jump.target == outer);
        CHECK(ts, nth_kind(&fx, mn, STMT_CONTINUE, 1)->jump.target == outer);
        CHECK(ts, outer->for_in.loop.target.label_id == 1 && !outer->for_in.loop.target.targeted);
    }
    fx_free(&fx);
    /* the source sees the enclosing scope, the body the loop variables;
     * they are gone after the loop */
    EXPECT_CODES(ts,
                 MAIN("HEY CHRISTMAS TREE x: [2]i32\nTWO WEEKS x IN x\nTALK TO THE HAND x\nCHILL\nTALK TO THE HAND i\n"),
                 "W0209:3 E0202:6");
}

/* ---- labels and gotos -------------------------------------------------------------- */

static void test_goto_legal(TestState *ts) {
    Fixture fx;
    run1(ts, &fx,
         "LISTEN TO ME VERY CAREFULLY f(n: i32)\n"                            /* 1 */
         "SEE YOU AT THE PARTY fwd\n"                                         /* 2: forward, same block */
         "TALK TO THE HAND \"skipped\"\n"                                    /* 3: W0507 */
         "IT CAN'T BE BARGAINED WITH K: i32 YOU SET US UP 1\n"                           /* 4: constants may be skipped */
         "STAY HERE HEY CHRISTMAS TREE st: i32\n"                            /* 5: statics too */
         "LET'S PARTY fwd\n"                                                  /* 6 */
         "REMEMBER WHEN I SAID I'D KILL YOU LAST TALK TO THE HAND \"d\"\n"  /* 7 */
         "HEY CHRISTMAS TREE v: i32 YOU SET US UP n\n"                       /* 8 */
         "LET'S PARTY back\n"                                                 /* 9 */
         "REMEMBER WHEN I SAID I'D KILL YOU LAST TALK TO THE HAND v\n"      /* 10 */
         "HEY CHRISTMAS TREE w: i32 YOU SET US UP v\n"                       /* 11 */
         "BECAUSE I'M GOING TO SAY PLEASE w > 10\n"
         "SEE YOU AT THE PARTY back\n"                                        /* 13: backward over a defer and a decl */
         "YOU HAVE NO RESPECT FOR LOGIC\n"
         "LET'S PARTY outer\n"
         "STICK AROUND n > 0\n"                                               /* 16: labelled loop */
         "TWO WEEKS i FROM 0 UNTIL n\n"
         "BECAUSE I'M GOING TO SAY PLEASE i == 3\n"
         "SEE YOU AT THE PARTY out\n"                                         /* 19: out of nested loops */
         "BULLSHIT BECAUSE I'M GOING TO SAY PLEASE i == 4\n"
         "SEE YOU AT THE PARTY outer\n"                                       /* 21: restart the loop */
         "YOU HAVE NO RESPECT FOR LOGIC\n"
         "CHILL\n"
         "HE'LL LIVE n\n"
         "LET'S PARTY next\n"                                                 /* 25: label at a body's end */
         "CHILL\n"
         "LET'S PARTY out\n"                                                  /* 27 */
         "BECAUSE I'M GOING TO SAY PLEASE n > 1\n"
         "SEE YOU AT THE PARTY end\n"
         "YOU HAVE NO RESPECT FOR LOGIC\n"
         "LET'S PARTY end\n"                                                  /* 31: last of the body */
         "HASTA LA VISTA, BABY\n" MAIN("DO IT NOW f(1)\n"));
    CHECK_STR(ts, codes(&fx), "W0507:3");
    if (fx.sema_ok) {
        Decl *f = func_named(fx.root, "f");
        Stmt *g0 = nth_kind(&fx, f, STMT_GOTO, 0), *g1 = nth_kind(&fx, f, STMT_GOTO, 1);
        Stmt *g2 = nth_kind(&fx, f, STMT_GOTO, 2), *g3 = nth_kind(&fx, f, STMT_GOTO, 3);
        Stmt *l_fwd = nth_kind(&fx, f, STMT_LABEL, 0), *l_back = nth_kind(&fx, f, STMT_LABEL, 1);
        Stmt *loop = nth_kind(&fx, f, STMT_WHILE, 0), *l_next = nth_kind(&fx, f, STMT_LABEL, 2);
        Stmt *l_out = nth_kind(&fx, f, STMT_LABEL, 3);
        check_m7_guarantees(ts, &fx);
        CHECK(ts, g0->goto_.target == l_fwd && !g0->goto_.backward && l_fwd->label.target.label_id == 1);
        CHECK(ts, l_fwd->label.target.defers_before == 0 && l_fwd->label.target.block == &f->func.body);
        CHECK(ts, g1->goto_.target == l_back && g1->goto_.backward && l_back->label.target.defers_before == 1);
        CHECK(ts, g2->goto_.target == l_out && !g2->goto_.backward && l_out->label.target.block == &f->func.body);
        CHECK(ts, g3->goto_.target == loop && g3->goto_.backward && loop->while_.loop.target.targeted &&
                      g3->goto_.target_info == &loop->while_.loop.target && loop->while_.loop.target.label_id == 3);
        CHECK(ts, l_next->label.target.label_id == 4 && !l_next->label.target.targeted &&
                      l_next->label.target.block == &loop->while_.body);
        CHECK(ts, loop->while_.loop.target.defers_before == 2);
    }
    fx_free(&fx);
    /* a goto out of a switch case and an else branch; into the same case */
    EXPECT_CLEAN(ts,
                 "LISTEN TO ME VERY CAREFULLY f(n: i32)\n"
                 "WHO IS YOUR DADDY AND WHAT DOES HE DO n\n"
                 "MY DAD IS 1\n"
                 "LET'S PARTY again\n"
                 "HE'LL LIVE n\n"
                 "BECAUSE I'M GOING TO SAY PLEASE n > 0\n"
                 "SEE YOU AT THE PARTY again\n"
                 "BULLSHIT\n"
                 "SEE YOU AT THE PARTY after\n"
                 "YOU HAVE NO RESPECT FOR LOGIC\n"
                 "STOP WHINING\n"
                 "LET'S PARTY after\n"
                 "HASTA LA VISTA, BABY\n" MAIN("DO IT NOW f(1)\n"));
    /* the same label name in two functions is fine */
    EXPECT_CLEAN(ts,
                 "LISTEN TO ME VERY CAREFULLY f()\nLET'S PARTY x\nHASTA LA VISTA, BABY\n"
                 "LISTEN TO ME VERY CAREFULLY g()\nLET'S PARTY x\nSEE YOU AT THE PARTY x\nHASTA LA VISTA, BABY\n"
                 MAIN("DO IT NOW f()\n"));
}

static void test_goto_errors(TestState *ts) {
    Fixture fx;
    /* E0512 into an if branch, a loop body, a case, a sibling block */
    run1(ts, &fx,
         "LISTEN TO ME VERY CAREFULLY f(n: i32)\n"           /* 1 */
         "SEE YOU AT THE PARTY in_if\n"                     /* 2 E0512 */
         "BECAUSE I'M GOING TO SAY PLEASE n > 0\n"
         "LET'S PARTY in_if\n"
         "TALK TO THE HAND \"if\"\n"
         "BULLSHIT\n"
         "SEE YOU AT THE PARTY in_if\n"                     /* 7 E0512: sibling */
         "YOU HAVE NO RESPECT FOR LOGIC\n"
         "SEE YOU AT THE PARTY in_loop\n"                   /* 9 E0512 */
         "STICK AROUND n < 3\n"
         "LET'S PARTY in_loop\n"
         "IT'S TURBO TIME n\n"
         "CHILL\n"
         "WHO IS YOUR DADDY AND WHAT DOES HE DO n\n"
         "MY DAD IS 1\n"                                   /* 15 */
         "LET'S PARTY in_case\n"
         "TALK TO THE HAND \"one\"\n"
         "MY DAD IS 2\n"
         "SEE YOU AT THE PARTY in_case\n"                   /* 19 E0512 */
         "STOP WHINING\n"
         "BECAUSE I'M GOING TO SAY PLEASE n > 1\n"
         "TALK TO THE HAND 1\n"
         "BULLSHIT BECAUSE I'M GOING TO SAY PLEASE n > 2\n" /* 23 */
         "LET'S PARTY arm\n"
         "TALK TO THE HAND 2\n"
         "YOU HAVE NO RESPECT FOR LOGIC\n"
         "SEE YOU AT THE PARTY arm\n"                       /* 27 E0512: into an else-if arm */
         "HASTA LA VISTA, BABY\n" MAIN("DO IT NOW f(1)\n"));
    CHECK_STR(ts, codes(&fx), "E0512:2 E0512:7 E0512:9 E0512:19 E0512:27");
    {
        const Diagnostic *d = first_diag(&fx, DIAG_E0512);
        CHECK(ts, d && vec_len(d->notes) >= 2);
        CHECK(ts, has_note(&fx, DIAG_E0512, "`LET'S PARTY in_if` is inside this block"));
        CHECK(ts, has_note(&fx, DIAG_E0512, "does not contain the `SEE YOU AT THE PARTY`"));
        CHECK_STR(ts, msg_of(&fx, DIAG_E0512), "`SEE YOU AT THE PARTY in_if` jumps into a block");
    }
    {
        /* the notes point at the label and at the opener of the entered block */
        size_t i, n = 0;
        for (i = 0; i < vec_len(fx.c.diag.diags); i++) {
            const Diagnostic *d = fx.c.diag.diags[i];
            const SourceFile *src;
            if (d->code != DIAG_E0512 || vec_len(d->notes) < 2) continue;
            src = source_get(&fx.c.sources, d->notes[1].span.file);
            if (n == 3) CHECK(ts, source_line_col(src, d->notes[1].span.lo).line == 15); /* MY DAD IS 1 */
            if (n == 4) CHECK(ts, source_line_col(src, d->notes[1].span.lo).line == 23); /* the arm */
            n++;
        }
        CHECK(ts, n == 5);
    }
    fx_free(&fx);
    /* E0513 / E0514: forward over a declaration / a defer of the label's
     * block, also from a nested block; only the first one */
    run1(ts, &fx,
         "LISTEN TO ME VERY CAREFULLY f(n: i32)\n"                            /* 1 */
         "SEE YOU AT THE PARTY skip\n"                                       /* 2 E0513 */
         "HEY CHRISTMAS TREE x: i32 YOU SET US UP 5\n"
         "REMEMBER WHEN I SAID I'D KILL YOU LAST TALK TO THE HAND x\n"
         "LET'S PARTY skip\n"
         "BECAUSE I'M GOING TO SAY PLEASE n > 0\n"
         "SEE YOU AT THE PARTY later\n"                                      /* 7 E0514 */
         "YOU HAVE NO RESPECT FOR LOGIC\n"
         "REMEMBER WHEN I SAID I'D KILL YOU LAST TALK TO THE HAND \"c\"\n" /* 9 */
         "LET'S PARTY later\n"
         "BECAUSE I'M GOING TO SAY PLEASE n > 0\n"
         "HEY CHRISTMAS TREE inner: i32\n"
         "SEE YOU AT THE PARTY fine\n"                                       /* 13: leaving inner's block */
         "HEY CHRISTMAS TREE inner2: i32\n"                                  /* 14 W0507 */
         "YOU HAVE NO RESPECT FOR LOGIC\n"
         "LET'S PARTY fine\n"
         "HASTA LA VISTA, BABY\n" MAIN("DO IT NOW f(1)\n"));
    CHECK_STR(ts, codes(&fx), "E0513:2 E0514:7 W0507:14");
    CHECK(ts, has_note(&fx, DIAG_E0513, "`x` is declared here"));
    CHECK(ts, has_note(&fx, DIAG_E0513, "`LET'S PARTY skip` is here"));
    CHECK(ts, has_note(&fx, DIAG_E0514, "without having been registered"));
    {
        const Diagnostic *d = first_diag(&fx, DIAG_E0513);
        const SourceFile *src = d ? source_get(&fx.c.sources, d->notes[0].span.file) : NULL;
        CHECK(ts, src && source_line_col(src, d->notes[0].span.lo).line == 3);
    }
    fx_free(&fx);
    /* E0511 with did-you-mean (and a fix-it); labels are per function */
    run1(ts, &fx,
         "LISTEN TO ME VERY CAREFULLY f()\n"
         "LET'S PARTY cleanup\n"
         "TALK TO THE HAND \"f\"\n"
         "SEE YOU AT THE PARTY clenaup\n" /* 4 */
         "SEE YOU AT THE PARTY in_main\n" /* 5 */
         "HASTA LA VISTA, BABY\n"
         MAIN("LET'S PARTY in_main\nDO IT NOW f()\n"));
    CHECK_STR(ts, codes(&fx), "E0511:4 E0511:5");
    CHECK(ts, has_note(&fx, DIAG_E0511, "did you mean `cleanup`?"));
    CHECK(ts, has_fixit(&fx, DIAG_E0511, "cleanup"));
    CHECK_STR(ts, pos_of(&fx, DIAG_E0511), "4:22");
    fx_free(&fx);
    /* E0211 for every label; E0212 for GET OUT naming a plain label */
    run1(ts, &fx,
         "LISTEN TO ME VERY CAREFULLY f()\n"
         "LET'S PARTY here\n"
         "TALK TO THE HAND \"one\"\n"
         "LET'S PARTY here\n"             /* 4 E0211 */
         "LET'S PARTY loop\n"
         "STICK AROUND @NO PROBLEMO\n"
         "GET OUT here\n"                 /* 7 E0212 */
         "CHILL\n"
         "LET'S PARTY loop\n"             /* 9 E0211 */
         "TALK TO THE HAND \"three\"\n"
         "LET'S PARTY loop\n"             /* 11 E0211: loop vs loop */
         "STICK AROUND @I LIED\n"
         "CHILL\n"
         "HASTA LA VISTA, BABY\n" MAIN("DO IT NOW f()\n"));
    CHECK_STR(ts, codes(&fx), "E0211:4 E0212:7 E0211:9 E0211:11");
    CHECK(ts, has_note(&fx, DIAG_E0212, "labels a statement, not a loop"));
    CHECK(ts, has_note(&fx, DIAG_E0212, "SEE YOU AT THE PARTY here"));
    CHECK_STR(ts, msg_of(&fx, DIAG_E0211), "duplicate label `here`");
    fx_free(&fx);
}

/* ---- flow with gotos -------------------------------------------------------------- */

static void test_goto_flow(TestState *ts) {
    Fixture fx;
    /* a loop built from gotos at the end of a typed function: no E0501; a
     * forward goto to a final label: E0501; an unreferenced label after a
     * return is not an entry (no E0501, no W0507) */
    EXPECT_CODES(ts,
                 "LISTEN TO ME VERY CAREFULLY spin(n: i32) GIVE THESE PEOPLE AIR i32\n"
                 "LET'S PARTY top\n"
                 "BECAUSE I'M GOING TO SAY PLEASE n > 10\n"
                 "I'LL BE BACK n\n"
                 "YOU HAVE NO RESPECT FOR LOGIC\n"
                 "IT'S TURBO TIME n\n"
                 "SEE YOU AT THE PARTY top\n"
                 "HASTA LA VISTA, BABY\n"
                 "LISTEN TO ME VERY CAREFULLY f(n: i32) GIVE THESE PEOPLE AIR i32\n" /* 9 */
                 "BECAUSE I'M GOING TO SAY PLEASE n > 0\n"
                 "SEE YOU AT THE PARTY finish\n"
                 "YOU HAVE NO RESPECT FOR LOGIC\n"
                 "I'LL BE BACK 0\n"
                 "LET'S PARTY finish\n"
                 "HASTA LA VISTA, BABY\n" /* 15 E0501 */
                 "LISTEN TO ME VERY CAREFULLY g() GIVE THESE PEOPLE AIR i32\n"
                 "I'LL BE BACK 1\n"
                 "LET'S PARTY dead\n"
                 "TALK TO THE HAND \"dead\"\n"
                 "HASTA LA VISTA, BABY\n"
                 "LISTEN TO ME VERY CAREFULLY h(n: i32)\n"
                 "SEE YOU AT THE PARTY end\n"
                 "TALK TO THE HAND \"unreachable\"\n" /* 23 W0507 */
                 "LET'S PARTY end\n"
                 "TALK TO THE HAND \"reachable\"\n"
                 "I'LL BE BACK\n"
                 "LET'S PARTY more\n"
                 "TALK TO THE HAND 1\n"
                 "I'LL BE BACK\n"
                 "TALK TO THE HAND 2\n" /* 30 W0507: after the label, a new terminator */
                 "HASTA LA VISTA, BABY\n" MAIN(""),
                 "E0501:15 W0507:23 W0507:30");
    /* reachability flows through nested blocks and labelled loops */
    EXPECT_CODES(ts,
                 "LISTEN TO ME VERY CAREFULLY f(n: i32) GIVE THESE PEOPLE AIR i32\n"
                 "LET'S PARTY again\n"
                 "STICK AROUND @NO PROBLEMO\n"
                 "BECAUSE I'M GOING TO SAY PLEASE n > 3\n"
                 "SEE YOU AT THE PARTY out\n"
                 "YOU HAVE NO RESPECT FOR LOGIC\n"
                 "IT'S TURBO TIME n\n"
                 "CHILL\n"
                 "LET'S PARTY out\n"
                 "BECAUSE I'M GOING TO SAY PLEASE n < 100\n"
                 "GET TO THE CHOPPER n HERE IS MY INVITATION n YOU'RE FIRED 2\n"
                 "SEE YOU AT THE PARTY again\n"
                 "YOU HAVE NO RESPECT FOR LOGIC\n"
                 "I'LL BE BACK n\n"
                 "HASTA LA VISTA, BABY\n"
                 "LISTEN TO ME VERY CAREFULLY g(n: i32) GIVE THESE PEOPLE AIR i32\n" /* 16 */
                 "STICK AROUND @NO PROBLEMO\n"
                 "BECAUSE I'M GOING TO SAY PLEASE n > 3\n"
                 "SEE YOU AT THE PARTY out\n"
                 "YOU HAVE NO RESPECT FOR LOGIC\n"
                 "CHILL\n"
                 "LET'S PARTY out\n"
                 "HASTA LA VISTA, BABY\n" /* 23 E0501: the goto leaves the infinite loop */
                 MAIN(""),
                 "E0501:23");
    /* legacy methods: a goto loop has no implicit return; a forward goto to
     * the end has */
    run1(ts, &fx,
         "LISTEN TO ME VERY CAREFULLY f\nGIVE THESE PEOPLE AIR\nLET'S PARTY top\nSEE YOU AT THE PARTY top\n"
         "HASTA LA VISTA, BABY\n"
         "LISTEN TO ME VERY CAREFULLY g\nGIVE THESE PEOPLE AIR\nSEE YOU AT THE PARTY end\nI'LL BE BACK 2\n"
         "LET'S PARTY end\nHASTA LA VISTA, BABY\n" MAIN(""));
    CHECK_STR(ts, codes(&fx), "W0507:9 W0502:11");
    CHECK(ts, !func_named(fx.root, "f")->func.implicit_return && func_named(fx.root, "g")->func.implicit_return);
    fx_free(&fx);
    /* a long backward chain: each label is reached from the next region
     * (linear propagation, not one pass per label) */
    {
        Arena a;
        StrBuf sb;
        int i, n = 20000;
        arena_init(&a, 0);
        strbuf_init(&sb, &a);
        strbuf_printf(&sb, "LISTEN TO ME VERY CAREFULLY f(n: i32) GIVE THESE PEOPLE AIR i32\nSEE YOU AT THE PARTY L%d\n", n);
        for (i = 1; i <= n; i++) {
            strbuf_printf(&sb, "LET'S PARTY L%d\n", i);
            if (i == 1) strbuf_puts(&sb, "SEE YOU AT THE PARTY fin\n");
            else strbuf_printf(&sb, "SEE YOU AT THE PARTY L%d\n", i - 1);
        }
        /* the end is reachable only through L<n> -> L<n-1> -> ... -> L1 ->
         * fin: E0501 at HASTA LA VISTA, BABY (line 2n + 4) */
        strbuf_puts(&sb, "LET'S PARTY fin\nHASTA LA VISTA, BABY\n" MAIN(""));
        run1(ts, &fx, strbuf_cstr(&sb));
        CHECK_STR(ts, codes(&fx), arena_printf(&a, "E0501:%d", 2 * n + 4));
        fx_free(&fx);
        arena_free(&a);
    }
}

/* ---- static assertions ------------------------------------------------------------ */

static void test_static_assert(TestState *ts) {
    Fixture fx;
    const char *files[] = {
        "prog.arnoldc",
        "COME WITH ME IF YOU WANT TO LIVE \"wire\"\n"
        "I'M A CYBERNETIC ORGANISM Hdr\n"
        "HEY CHRISTMAS TREE magic: u32\n"
        "HEY CHRISTMAS TREE kind: u16\n"
        "HEY CHRISTMAS TREE len: u32\n"
        "LIVING TISSUE OVER A METAL ENDOSKELETON\n"
        "IT CAN'T BE BARGAINED WITH SLOTS: usize YOU SET US UP 4\n"
        "TRUST ME PUMPING IRON(Hdr) == 12, \"twelve\"\n"                      /* 8 */
        "TRUST ME @offset_of(Hdr, len) YOU ARE NOT YOU YOU ARE ME 8\n"
        "TRUST ME @align_of(Hdr) == 4 KNOCK KNOCK PUMPING IRON([SLOTS]Hdr) == SLOTS * 12\n"
        "TRUST ME wire.VERSION >= 2\n"
        "TRUST ME @max(u8) == 255 KNOCK KNOCK @min(i8) == -128\n"
        "TRUST ME @os == \"macos\" CONSIDER THAT A DIVORCE @os == \"linux\"\n"
        "TRUST ME @os != \"plan9\" KNOCK KNOCK NOT TO BE @debug == @I LIED CONSIDER THAT A DIVORCE @debug\n"
        "TRUST ME NOT TO BE @has_flag(\"NO_SUCH_FLAG\")\n"
        "TRUST ME 1\n"
        "BECAUSE I'M GOING TO SAY PLEASE @I LIED\n"
        "TRUST ME @I LIED, \"untaken arms are not checked\"\n"
        "YOU HAVE NO RESPECT FOR LOGIC\n" MAIN(""),
        "wire.arnoldc",
        "IT CAN'T BE BARGAINED WITH VERSION: i32 YOU SET US UP 3\nTRUST ME VERSION > 0\n",
    };
    fx_build(ts, &fx, NULL, files, 4, true, true);
    CHECK_STR(ts, codes(&fx), "");
    if (fx.sema_ok) {
        check_m7_guarantees(ts, &fx);
        CHECK(ts, vec_len(fx.p->static_asserts) == 10);
    }
    fx_free(&fx);
    /* failures: E0418 with the condition text, the message and the values */
    run1(ts, &fx,
         "I'M A CYBERNETIC ORGANISM Hdr\n"
         "HEY CHRISTMAS TREE magic: u32\n"
         "HEY CHRISTMAS TREE kind: u16\n"
         "HEY CHRISTMAS TREE len: u32\n"
         "LIVING TISSUE OVER A METAL ENDOSKELETON\n"
         "TRUST ME PUMPING IRON(Hdr) == 16, \"header must be 16 bytes\"\n" /* 6 */
         "TRUST ME 8 < @offset_of(Hdr, kind)\n"                             /* 7 */
         "TRUST ME @I LIED\n"                                               /* 8 */
         "TRUST ME @os == \"plan9\"\n"                                      /* 9 */
         "TRUST ME PUMPING IRON(Hdr) == @align_of(Hdr)\n"                   /* 10 */
         MAIN(""));
    CHECK_STR(ts, codes(&fx), "E0418:6 E0418:7 E0418:8 E0418:9 E0418:10");
    CHECK_STR(ts, msg_of(&fx, DIAG_E0418), "static assertion failed: PUMPING IRON(Hdr) == 16: header must be 16 bytes");
    CHECK(ts, has_note(&fx, DIAG_E0418, "`PUMPING IRON(Hdr)` is 12, expected 16"));
    CHECK_STR(ts, pos_of(&fx, DIAG_E0418), "6:1");
    {
        size_t i;
        int seen = 0;
        for (i = 0; i < vec_len(fx.c.diag.diags); i++) {
            const Diagnostic *d = fx.c.diag.diags[i];
            size_t j;
            for (j = 0; j < vec_len(d->notes); j++) {
                if (strstr(d->notes[j].msg, "`@offset_of(Hdr, kind)` is 4, expected > 8")) seen |= 1;
                if (strstr(d->notes[j].msg, "`@os` is \"")) seen |= 2;
                if (strstr(d->notes[j].msg, "`PUMPING IRON(Hdr)` is 12") && !strstr(d->notes[j].msg, "expected")) seen |= 4;
                if (strstr(d->notes[j].msg, "`@align_of(Hdr)` is 4")) seen |= 8;
                if (strstr(d->notes[j].msg, "@I LIED` always fails")) seen |= 16;
            }
        }
        CHECK(ts, seen == 31);
    }
    fx_free(&fx);
    /* under NOT TO BE the expected relation is negated (an even number of
     * them keeps it); a string comparison keeps its operator although it is
     * folded into a bool in place */
    run1(ts, &fx,
         "IT CAN'T BE BARGAINED WITH K: i32 YOU SET US UP 3\n"
         "TRUST ME NOT TO BE (K == 3)\n"                 /* 2 */
         "TRUST ME NOT TO BE (K < 5)\n"                  /* 3 */
         "TRUST ME NOT TO BE (NOT TO BE (K > 4))\n"      /* 4 */
         "TRUST ME NOT TO BE (K >= 3)\n"                 /* 5 */
         "BECAUSE I'M GOING TO SAY PLEASE @os == \"macos\"\n"
         "TRUST ME @os != \"macos\"\n"                   /* 7 */
         "BULLSHIT\n"
         "TRUST ME @os != \"linux\"\n"                   /* 9 */
         "YOU HAVE NO RESPECT FOR LOGIC\n" MAIN(""));
    {
        size_t i;
        int seen = 0;
        for (i = 0; i < vec_len(fx.c.diag.diags); i++) {
            const Diagnostic *d = fx.c.diag.diags[i];
            size_t j;
            for (j = 0; j < vec_len(d->notes); j++) {
                if (strcmp(d->notes[j].msg, "`K` is 3, expected != 3") == 0) seen |= 1;
                if (strcmp(d->notes[j].msg, "`K` is 3, expected >= 5") == 0) seen |= 2;
                if (strcmp(d->notes[j].msg, "`K` is 3, expected > 4") == 0) seen |= 4;
                if (strcmp(d->notes[j].msg, "`K` is 3, expected < 3") == 0) seen |= 8;
                if (strstr(d->notes[j].msg, "`@os` is \"") && strstr(d->notes[j].msg, "expected != \"")) seen |= 16;
            }
        }
        CHECK(ts, seen == 31);
        CHECK(ts, strncmp(codes(&fx), "E0418:2 E0418:3 E0418:4 E0418:5 E0418:", 38) == 0);
    }
    fx_free(&fx);
    /* audit fix: a conjunction / disjunction gets notes for exactly the
     * comparisons that make it fail (the false conjuncts of KNOCK KNOCK,
     * every disjunct of CONSIDER THAT A DIVORCE, the true ones under an odd
     * NOT TO BE), in source order; past 16 one note counts the rest */
    {
        StrBuf big;
        Arena ba;
        int n;
        const char *notes1[] = {"`PUMPING IRON(Hdr)` is 12, expected 16", NULL};
        arena_init(&ba, 0);
        run1(ts, &fx,
             "I'M A CYBERNETIC ORGANISM Hdr\n"
             "HEY CHRISTMAS TREE magic: u32\n"
             "HEY CHRISTMAS TREE kind: u16\n"
             "HEY CHRISTMAS TREE len: u32\n"
             "LIVING TISSUE OVER A METAL ENDOSKELETON\n"
             "IT CAN'T BE BARGAINED WITH K: i32 YOU SET US UP 3\n"
             "TRUST ME PUMPING IRON(Hdr) == 16 KNOCK KNOCK @offset_of(Hdr, len) == 8, \"layout\"\n"); /* 7 */
        CHECK_STR(ts, codes(&fx), "E0418:7");
        CHECK(ts, has_note(&fx, DIAG_E0418, notes1[0]));
        CHECK(ts, !has_note(&fx, DIAG_E0418, "@offset_of(Hdr, len)"));
        CHECK(ts, first_diag(&fx, DIAG_E0418) && vec_len(first_diag(&fx, DIAG_E0418)->notes) == 1);
        fx_free(&fx);
        run1(ts, &fx,
             "IT CAN'T BE BARGAINED WITH K: i32 YOU SET US UP 3\n"
             "TRUST ME K == 1 CONSIDER THAT A DIVORCE (K == 2 CONSIDER THAT A DIVORCE K > 7)\n");
        CHECK_STR(ts, codes(&fx), "E0418:2");
        if (first_diag(&fx, DIAG_E0418)) {
            const Diagnostic *d = first_diag(&fx, DIAG_E0418);
            CHECK(ts, vec_len(d->notes) == 3);
            if (vec_len(d->notes) == 3) {
                CHECK_STR(ts, d->notes[0].msg, "`K` is 3, expected 1");
                CHECK_STR(ts, d->notes[1].msg, "`K` is 3, expected 2");
                CHECK_STR(ts, d->notes[2].msg, "`K` is 3, expected > 7");
            }
        }
        fx_free(&fx);
        run1(ts, &fx,
             "IT CAN'T BE BARGAINED WITH K: i32 YOU SET US UP 3\n"
             "TRUST ME NOT TO BE (K == 3 KNOCK KNOCK K < 5) KNOCK KNOCK K > 0\n"
             "TRUST ME NOT TO BE (K == 3 CONSIDER THAT A DIVORCE K == 4)\n");
        CHECK_STR(ts, codes(&fx), "E0418:2 E0418:3");
        if (vec_len(fx.c.diag.diags) == 2) {
            const Diagnostic *d = fx.c.diag.diags[0], *e = fx.c.diag.diags[1];
            CHECK(ts, vec_len(d->notes) == 2 && vec_len(e->notes) == 1);
            if (vec_len(d->notes) == 2) {
                CHECK_STR(ts, d->notes[0].msg, "`K` is 3, expected != 3");
                CHECK_STR(ts, d->notes[1].msg, "`K` is 3, expected >= 5");
            }
            if (vec_len(e->notes) == 1) CHECK_STR(ts, e->notes[0].msg, "`K` is 3, expected != 3");
        }
        fx_free(&fx);
        strbuf_init(&big, &ba);
        strbuf_puts(&big, "IT CAN'T BE BARGAINED WITH K: i32 YOU SET US UP 3\nTRUST ME K == 0");
        for (n = 1; n < 21; n++) strbuf_printf(&big, " KNOCK KNOCK K == %d", n == 3 ? 3 : n);
        strbuf_push(&big, '\n');
        run1(ts, &fx, strbuf_cstr(&big));
        CHECK_STR(ts, codes(&fx), "E0418:2");
        if (first_diag(&fx, DIAG_E0418)) {
            const Diagnostic *d = first_diag(&fx, DIAG_E0418);
            CHECK(ts, vec_len(d->notes) == 17); /* K == 0, 1, 2, 4 .. 20: 20 false, 16 noted, one note for 4 more */
            if (vec_len(d->notes) == 17) CHECK_STR(ts, d->notes[16].msg, "4 more comparisons in this condition are false");
        }
        fx_free(&fx);
        arena_free(&ba);
    }
    /* not constant (E0419), message not a literal (E0419), not bool (E0306) */
    run1(ts, &fx,
         "HEY CHRISTMAS TREE counter: i32 YOU SET US UP 1\n"
         "HEY CHRISTMAS TREE name: str YOU SET US UP \"x\"\n"
         "HEY CHRISTMAS TREE arr: [4]i32\n"
         "LISTEN TO ME VERY CAREFULLY one() GIVE THESE PEOPLE AIR i32\nI'LL BE BACK 1\nHASTA LA VISTA, BABY\n"
         "TRUST ME counter == 1\n"        /* 7 */
         "TRUST ME one() == 1\n"          /* 8 */
         "TRUST ME 1 == 1, name\n"        /* 9 */
         "TRUST ME \"text\"\n"            /* 10 E0306 */
         "TRUST ME 1.5\n"                 /* 11 E0306 */
         "TRUST ME arr.len == 4\n"        /* 12: fine */
         "TRUST ME arr[0] == 0\n"         /* 13 E0419 */
         "TRUST ME one == one\n"          /* 14 E0419 */
         "TRUST ME nosuch == 1\n"         /* 15 E0202 */
         "TRUST ME @flag(\"UNSET\") == 1\n" /* 16 E0625 */
         MAIN(""));
    CHECK_STR(ts, codes(&fx), "E0419:7 E0419:8 E0419:9 E0306:10 E0306:11 E0419:13 E0419:14 E0202:15 E0625:16");
    CHECK_STR(ts, pos_of(&fx, DIAG_E0419), "7:10");
    CHECK(ts, has_note(&fx, DIAG_E0419, "PUMPING IRON, @offset_of, @align_of"));
    fx_free(&fx);
    /* in an imported module (reported there) and in a taken arm */
    {
        const char *f2[] = {
            "prog.arnoldc",
            "COME WITH ME IF YOU WANT TO LIVE \"proto\"\n"
            "BECAUSE I'M GOING TO SAY PLEASE 1 == 1\n"
            "TRUST ME proto.LIMIT < 10, \"limit too high\"\n" /* 3 */
            "YOU HAVE NO RESPECT FOR LOGIC\n" MAIN(""),
            "proto.arnoldc",
            "IT CAN'T BE BARGAINED WITH LIMIT: i32 YOU SET US UP 64\nTRUST ME LIMIT == 32, \"LIMIT changed\"\n",
        };
        fx_build(ts, &fx, NULL, f2, 4, true, true);
        CHECK_STR(ts, codes(&fx), "E0418:3 E0418:proto.arnoldc:2");
        CHECK(ts, has_note(&fx, DIAG_E0418, "`proto.LIMIT` is 64, expected < 10"));
        fx_free(&fx);
    }
}

/* ---- W0409 ------------------------------------------------------------------------ */

static void test_w0409(TestState *ts) {
    Fixture fx;
    const char *files[] = {
        "prog.arnoldc",
        "COME WITH ME IF YOU WANT TO LIVE \"std/str\" AS s\n"
        MAIN("HEY CHRISTMAS TREE p: *const c_char YOU SET US UP \"skynet\"\n"
             "HEY CHRISTMAS TREE b: *const u8 YOU SET US UP \"T-1000\"\n"
             "DILLON! YOU SON OF A BITCH p\n"
             "DILLON! YOU SON OF A BITCH b\n"),
        "std/str.arnoldc",
        "LISTEN TO ME VERY CAREFULLY from_c(p: *const c_char) GIVE THESE PEOPLE AIR i32\nI'LL BE BACK 0\nHASTA LA VISTA, BABY\n",
    };
    FxOpts fo;
    memset(&fo, 0, sizeof fo);
    fo.std_mod[1] = true;
    fx_build(ts, &fx, &fo, files, 4, true, true);
    CHECK_STR(ts, codes(&fx), "W0409:5 W0409:6");
    CHECK(ts, has_fixit(&fx, DIAG_W0409, "s.from_c(p)"));
    CHECK(ts, has_note(&fx, DIAG_W0409, "`s.from_c(p)`"));
    CHECK(ts, has_note(&fx, DIAG_W0409, "printf"));
    {
        size_t i;
        bool u8_fix = false;
        for (i = 0; i < vec_len(fx.c.diag.diags); i++) {
            const Diagnostic *d = fx.c.diag.diags[i];
            size_t j;
            for (j = 0; j < vec_len(d->fixits); j++) u8_fix = u8_fix || strcmp(d->fixits[j].replacement, "s.from_c_u8(b)") == 0;
        }
        CHECK(ts, u8_fix);
    }
    fx_free(&fx);
    run1(ts, &fx, MAIN("HEY CHRISTMAS TREE p: *c_char YOU SET US UP @PLAIN ZERO\nDILLON! YOU SON OF A BITCH p\n"));
    CHECK_STR(ts, codes(&fx), "W0409:3");
    CHECK(ts, has_note(&fx, DIAG_W0409, "COME WITH ME IF YOU WANT TO LIVE \"std/str\""));
    CHECK(ts, has_note(&fx, DIAG_W0409, "`str.from_c(p)`"));
    CHECK(ts, first_diag(&fx, DIAG_W0409) && vec_len(first_diag(&fx, DIAG_W0409)->fixits) == 0);
    fx_free(&fx);
}

/* ---- deep / large inputs ------------------------------------------------------------- */

static void test_large(TestState *ts) {
    Fixture fx;
    Arena a;
    StrBuf sb;
    int i, n = 20000;
    arena_init(&a, 0);
    /* many labels and gotos in one function (maps, not pair scans) */
    strbuf_init(&sb, &a);
    strbuf_puts(&sb, "LISTEN TO ME VERY CAREFULLY f(n: i32)\n");
    for (i = 0; i < n; i++)
        strbuf_printf(&sb, "BECAUSE I'M GOING TO SAY PLEASE n == %d\nSEE YOU AT THE PARTY l%d\nYOU HAVE NO RESPECT FOR LOGIC\n", i, i);
    for (i = 0; i < n; i++) strbuf_printf(&sb, "LET'S PARTY l%d\nTALK TO THE HAND %d\n", i, i);
    strbuf_puts(&sb, "HASTA LA VISTA, BABY\n" MAIN("DO IT NOW f(1)\n"));
    run1(ts, &fx, strbuf_cstr(&sb));
    CHECK_STR(ts, codes(&fx), "");
    fx_free(&fx);
    /* deep nesting: a goto from the innermost block to the outermost label,
     * forward over nothing but blocks */
    strbuf_init(&sb, &a);
    strbuf_puts(&sb, "LISTEN TO ME VERY CAREFULLY f(n: i32)\n");
    for (i = 0; i < 900; i++) strbuf_puts(&sb, "BECAUSE I'M GOING TO SAY PLEASE n > 0\nREMEMBER WHEN I SAID I'D KILL YOU LAST HE'LL LIVE n\n");
    strbuf_puts(&sb, "SEE YOU AT THE PARTY out\n");
    for (i = 0; i < 900; i++) strbuf_puts(&sb, "YOU HAVE NO RESPECT FOR LOGIC\n");
    strbuf_puts(&sb, "LET'S PARTY out\nHASTA LA VISTA, BABY\n" MAIN("DO IT NOW f(1)\n"));
    run1(ts, &fx, strbuf_cstr(&sb));
    CHECK_STR(ts, codes(&fx), "");
    if (fx.sema_ok) CHECK(ts, copies_of(&fx, "f", NULL) == 1800u);
    fx_free(&fx);
    arena_free(&a);
}

/* M9 (a dogfood finding): `buf[n]` with buf a `*[N]T` indexes the pointer
 * and names a whole array; E0302 says so and shows `(OPEN YOUR MIND buf)[n]` */
static void test_ptr_array_index_help(TestState *ts) {
    Fixture f2;
    static const char PROG[] =
        "LISTEN TO ME VERY CAREFULLY g\n"
        "I NEED YOUR CLOTHES YOUR BOOTS AND YOUR MOTORCYCLE buf: *[24]u8\n"
        "I NEED YOUR CLOTHES YOUR BOOTS AND YOUR MOTORCYCLE n: i32\n"
        "HEY CHRISTMAS TREE c: u8 YOU SET US UP 65\n"
        "GET TO THE CHOPPER buf[n]\nHERE IS MY INVITATION c\nENOUGH TALK\n"   /* 6 */
        "GET TO THE CHOPPER buf[n] HERE IS MY INVITATION c\n"                  /* 8 */
        "GET TO THE CHOPPER (OPEN YOUR MIND buf)[n] HERE IS MY INVITATION c\n" /* fine */
        "HASTA LA VISTA, BABY\n";
    run1(ts, &f2, PROG);
    CHECK_STR(ts, codes(&f2), "W0504:1 E0302:6 E0302:8"); /* W0504: no IT'S SHOWTIME */
    CHECK(ts, has_note(&f2, DIAG_E0302, "`buf` is a pointer to `[24]u8`"));
    CHECK(ts, has_note(&f2, DIAG_E0302, "`(OPEN YOUR MIND buf)[n]`"));
    fx_free(&f2);
    /* M9 review: the help only when the value would fit an ELEMENT, so the
     * rewrite compiles: a [3]u8 through a *[4]u8, or a constant too big for
     * a u8, gets the plain E0302 */
    run1(ts, &f2,
         "LISTEN TO ME VERY CAREFULLY g\n"
         "I NEED YOUR CLOTHES YOUR BOOTS AND YOUR MOTORCYCLE p: *[4]u8\n"
         "HEY CHRISTMAS TREE w: [3]u8\n"
         "GET TO THE CHOPPER p[0] HERE IS MY INVITATION w\n"   /* 4 */
         "GET TO THE CHOPPER p[1] HERE IS MY INVITATION 300\n" /* 5 */
         "HASTA LA VISTA, BABY\n");
    CHECK_STR(ts, codes(&f2), "W0504:1 E0302:4 E0302:5");
    CHECK(ts, !has_note(&f2, DIAG_E0302, "indexing a pointer"));
    CHECK(ts, !has_note(&f2, DIAG_E0302, "OPEN YOUR MIND"));
    fx_free(&f2);
    /* ... but a value of the element type (or that converts to it) gets it */
    run1(ts, &f2,
         "LISTEN TO ME VERY CAREFULLY g\n"
         "I NEED YOUR CLOTHES YOUR BOOTS AND YOUR MOTORCYCLE p: *[4]u16\n"
         "HEY CHRISTMAS TREE b: u8\n"
         "GET TO THE CHOPPER p[0] HERE IS MY INVITATION b\n" /* u8 widens to u16 */
         "HASTA LA VISTA, BABY\n");
    CHECK_STR(ts, codes(&f2), "W0504:1 E0302:4");
    CHECK(ts, has_note(&f2, DIAG_E0302, "`(OPEN YOUR MIND p)[0]`"));
    fx_free(&f2);
    /* a plain array or slice place gets no such help */
    run1(ts, &f2, MAIN("HEY CHRISTMAS TREE a: [2]i32\nHEY CHRISTMAS TREE s: str YOU SET US UP \"x\"\nGET TO THE CHOPPER a[0] HERE IS MY INVITATION s\n"));
    CHECK(ts, first_diag(&f2, DIAG_E0302) != NULL);
    CHECK(ts, !has_note(&f2, DIAG_E0302, "indexing a pointer"));
    fx_free(&f2);
}

int main(void) {
    TestState ts = {0, 0};
    test_defer(&ts);
    test_defer_copies(&ts);
    test_assert_panic(&ts);
    test_statics(&ts);
    test_for_in(&ts);
    test_goto_legal(&ts);
    test_goto_errors(&ts);
    test_goto_flow(&ts);
    test_static_assert(&ts);
    test_w0409(&ts);
    test_large(&ts);
    test_ptr_array_index_help(&ts);
    printf("test_sema_m7: %d checks, %d failures\n", ts.checks, ts.failures);
    return ts.failures ? 1 : 0;
}
