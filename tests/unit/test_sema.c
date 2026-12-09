/* test_sema.c - unit tests for semantic analysis (src/sema), driven
 * through the real parser.
 *
 * Every case parses a program (which must parse cleanly), runs sema_check in
 * the default dialect and/or under --std=t1, and compares the reported
 * diagnostics as a compact "CODE:line" list; selected cases also check the
 * legacy message wording and the annotations promised to lowering (sema.h
 * G1-G7), which check_guarantees() verifies on every program that passes.
 *
 * Covered: E0201 E0202 E0203 E0204 W0205 E0206 E0207 E0208 E0301 E0503
 * W0005 (+ t1 truncation) W0502 W0504, function-first lookup, separate
 * namespaces, methods not seeing main's locals, block scoping (default) vs
 * function-wide scoping (t1) incl. same-name declarations in both branches
 * and use after block, C-keyword-like names, initialisers that cannot see
 * the declared name, read-int targets, error recovery, -Werror, and the
 * "did you mean" helps for E0202 / E0206 (suggest_name).
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "compiler.h"
#include "diag/diag.h"
#include "front/ast.h"
#include "front/parse.h"
#include "sema/scope.h"
#include "sema/sema.h"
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

/* ---- fixture ---------------------------------------------------------------- */

typedef enum { DEF, T1 } Std;

typedef struct Fixture {
    Compiler c;
    const SourceFile *src;
    AstModule *m;
    bool parsed_ok;
    bool sema_ok;
    size_t nparse; /* diagnostics from the parser */
} Fixture;

static const char *render_all(Fixture *fx) {
    StrBuf sb;
    size_t i;
    strbuf_init(&sb, &fx->c.arena);
    for (i = 0; i < vec_len(fx->c.diag.diags); i++) diag_render_human(&fx->c.diag, fx->c.diag.diags[i], &sb, false);
    return strbuf_cstr(&sb);
}

/* Parse + sema. A parse error is a test failure (the cases are meant to
 * parse); sema still runs so its output is visible. */
static void fx_run_opts(TestState *ts, Fixture *fx, Std std, const char *text, const char **wflags, size_t nw) {
    Options o;
    options_init(&o);
    o.plain = true;
    o.color = COLOR_NEVER;
    o.error_limit = 0;
    o.std = std == T1 ? STD_T1 : STD_T2;
    o.wflags = wflags;
    o.nwflags = nw;
    compiler_init(&fx->c, &o);
    fx->src = source_add(&fx->c.sources, "sema.arnoldc", text, strlen(text));
    fx->m = parse_module(&fx->c, fx->src);
    fx->nparse = vec_len(fx->c.diag.diags);
    fx->parsed_ok = !diag_has_errors(&fx->c.diag);
    if (!fx->parsed_ok) {
        fprintf(stderr, "unexpected parse error (%s) in:\n%s\n%s\n", std == T1 ? "t1" : "default", text,
                render_all(fx));
    }
    CHECK(ts, fx->parsed_ok);
    fx->sema_ok = sema_check(&fx->c, fx->m);
}

static void fx_run(TestState *ts, Fixture *fx, Std std, const char *text) { fx_run_opts(ts, fx, std, text, NULL, 0); }

/* "E0201:4 W0205:2" - the sema diagnostics (after the parser's), in report
 * order, each with the line of its primary span. */
static const char *codes(Fixture *fx) {
    StrBuf sb;
    size_t i;
    strbuf_init(&sb, &fx->c.arena);
    for (i = fx->nparse; i < vec_len(fx->c.diag.diags); i++) {
        const Diagnostic *d = fx->c.diag.diags[i];
        unsigned line = 0;
        if (d->span.file == fx->src->id) line = source_line_col(fx->src, d->span.lo).line;
        strbuf_printf(&sb, "%s%s:%u", i > fx->nparse ? " " : "", diag_info(d->code)->id, line);
    }
    return strbuf_cstr(&sb);
}

/* Message of the first sema diagnostic with `code` (NULL if none). */
static const char *msg_of(Fixture *fx, DiagCode code) {
    size_t i;
    for (i = fx->nparse; i < vec_len(fx->c.diag.diags); i++) {
        if (fx->c.diag.diags[i]->code == code) return fx->c.diag.diags[i]->msg;
    }
    return NULL;
}

/* Does the first sema diagnostic with `code` carry a note/help `text`? */
static bool has_note(Fixture *fx, DiagCode code, const char *text) {
    size_t i, j;
    for (i = fx->nparse; i < vec_len(fx->c.diag.diags); i++) {
        const Diagnostic *d = fx->c.diag.diags[i];
        if (d->code != code) continue;
        for (j = 0; j < vec_len(d->notes); j++) {
            if (strcmp(d->notes[j].msg, text) == 0) return true;
        }
        return false;
    }
    return false;
}

/* ---- guarantees G1-G7 (sema.h) ------------------------------------------------ */

typedef struct GCtx {
    TestState *ts;
    const AstModule *m;
    const Decl *fn;
    bool ok;
} GCtx;

static void g_fail(GCtx *g, const char *what, const Expr *e) {
    g->ok = false;
    fprintf(stderr, "guarantee violated: %s (expr kind %d)\n", what, e ? (int)e->kind : -1);
}

static bool in_locals(const Decl *fn, const Symbol *sym) {
    return sym && sym->index < vec_len(fn->func.locals) && fn->func.locals[sym->index] == sym && sym->owner == fn;
}

static void g_value(GCtx *g, const Expr *e) {
    size_t i;
    if (!e) return;
    switch (e->kind) {
    case EXPR_NAME:
        if (!e->sym || (e->sym->kind != SYM_VAR && e->sym->kind != SYM_PARAM)) g_fail(g, "operand sym", e);
        else if (!in_locals(g->fn, e->sym)) g_fail(g, "operand from another function", e);
        break;
    case EXPR_INT:
        if (e->int_lit.value < INT32_MIN || e->int_lit.value > INT32_MAX) g_fail(g, "literal range", e);
        break;
    case EXPR_CHAIN:
        g_value(g, e->chain.init);
        for (i = 0; i < vec_len(e->chain.steps); i++) g_value(g, e->chain.steps[i].operand);
        break;
    case EXPR_ERROR:
        g_fail(g, "error node", e);
        break;
    default:
        break;
    }
}

static void g_block(GCtx *g, const Block *b);

static void g_stmt(GCtx *g, const Stmt *st) {
    size_t i;
    switch (st->kind) {
    case STMT_ERROR:
        g_fail(g, "error stmt", NULL);
        break;
    case STMT_DECL:
        if (!in_locals(g->fn, st->decl.sym) || st->decl.sym->kind != SYM_VAR || st->decl.sym->decl_stmt != st)
            g_fail(g, "decl sym", NULL);
        g_value(g, st->decl.init);
        break;
    case STMT_ASSIGN:
        g_value(g, st->assign.target);
        g_value(g, st->assign.value);
        break;
    case STMT_PRINT:
        for (i = 0; i < vec_len(st->print.args); i++) g_value(g, st->print.args[i]);
        break;
    case STMT_IF:
        g_value(g, st->if_.cond);
        g_block(g, &st->if_.then_block);
        if (st->if_.has_else) g_block(g, &st->if_.else_block);
        break;
    case STMT_WHILE:
        g_value(g, st->while_.cond);
        g_block(g, &st->while_.body);
        break;
    case STMT_CALL:
        if (st->call.target) g_value(g, st->call.target);
        if (st->call.call->kind == EXPR_CALL) {
            const Expr *c = st->call.call;
            const Symbol *f = c->call.callee->sym;
            if (!f || f->kind != SYM_FUNC || f->index >= vec_len(g->m->decls) || g->m->decls[f->index] != f->owner)
                g_fail(g, "callee sym", c);
            else if (symbol_arity(f) != vec_len(c->call.args)) g_fail(g, "arity", c);
            else if (st->call.target && !symbol_returns_value(f)) g_fail(g, "MARS void", c);
            for (i = 0; i < vec_len(c->call.args); i++) g_value(g, c->call.args[i]);
        }
        break;
    case STMT_RETURN: {
        bool rv = g->fn->kind == DECL_FUNC && g->fn->func.returns_value;
        if ((st->ret.value != NULL) != rv) g_fail(g, "return value", st->ret.value);
        g_value(g, st->ret.value);
        break;
    }
    }
}

static void g_block(GCtx *g, const Block *b) {
    size_t i;
    if (b->scope_id < 1) g_fail(g, "block scope id", NULL);
    for (i = 0; i < vec_len(b->stmts); i++) g_stmt(g, b->stmts[i]);
}

static void check_guarantees(TestState *ts, Fixture *fx) {
    GCtx g;
    size_t i, j, mains = 0;
    g.ts = ts;
    g.m = fx->m;
    g.ok = true;
    for (i = 0; i < vec_len(fx->m->decls); i++) {
        const Decl *d = fx->m->decls[i];
        const FuncDecl *f = &d->func;
        g.fn = d;
        if (d->kind == DECL_MAIN) {
            mains++;
            if (fx->m->main != d || f->sym) g_fail(&g, "main", NULL);
        } else {
            if (!f->sym || f->sym->kind != SYM_FUNC || f->sym->index != i || f->sym->owner != d)
                g_fail(&g, "func sym", NULL);
            for (j = 0; j < i; j++) {
                const Decl *o = fx->m->decls[j];
                if (o->kind == DECL_FUNC && o->func.name.name == f->name.name) g_fail(&g, "duplicate method", NULL);
            }
        }
        for (j = 0; j < vec_len(f->locals); j++) {
            if (f->locals[j]->index != j || f->locals[j]->owner != d) g_fail(&g, "locals index", NULL);
            if (j < vec_len(f->params) && (f->locals[j] != f->params[j].sym || f->locals[j]->kind != SYM_PARAM))
                g_fail(&g, "params first", NULL);
            if (j >= vec_len(f->params) && f->locals[j]->kind != SYM_VAR) g_fail(&g, "vars after params", NULL);
        }
        if (vec_len(f->locals) < vec_len(f->params)) g_fail(&g, "locals count", NULL);
        g_block(&g, &f->body);
    }
    if (mains > 1 || (mains == 0 && fx->m->main)) g_fail(&g, "G1 main", NULL);
    CHECK(ts, g.ok);
}

/* Run in one dialect; expect exactly the diagnostics `want`; when there is
 * no error, also check the guarantees. */
static void expect(TestState *ts, Std std, const char *text, const char *want) {
    Fixture fx;
    const char *got;
    fx_run(ts, &fx, std, text);
    got = codes(&fx);
    if (strcmp(got, want) != 0) {
        fprintf(stderr, "[%s] diagnostics differ for:\n%s--- got: %s\n--- want: %s\n%s\n", std == T1 ? "t1" : "default",
                text, got, want, render_all(&fx));
    }
    CHECK_STR(ts, got, want);
    if (fx.parsed_ok) CHECK(ts, fx.sema_ok == !diag_has_errors(&fx.c.diag));
    if (fx.sema_ok && fx.parsed_ok) check_guarantees(ts, &fx);
    compiler_free(&fx.c);
}

static void expect_both(TestState *ts, const char *text, const char *want) {
    expect(ts, DEF, text, want);
    expect(ts, T1, text, want);
}

/* ---- programs ------------------------------------------------------------------- */

static const char FULL[] =
    "IT'S SHOWTIME\n"                                     /* 1 */
    "HEY CHRISTMAS TREE a\n"                              /* 2 */
    "YOU SET US UP 5\n"                                   /* 3 */
    "HEY CHRISTMAS TREE r\n"                              /* 4 */
    "YOU SET US UP 0\n"                                   /* 5 */
    "GET TO THE CHOPPER r\n"                              /* 6 */
    "HERE IS MY INVITATION a\n"                           /* 7 */
    "GET UP 1\n"                                          /* 8 */
    "YOU'RE FIRED a\n"                                    /* 9 */
    "HE HAD TO SPLIT 2\n"                                 /* 10 */
    "I LET HIM GO 7\n"                                    /* 11 */
    "GET DOWN @NO PROBLEMO\n"                             /* 12 */
    "YOU ARE NOT YOU YOU ARE ME 3\n"                      /* 13 */
    "LET OFF SOME STEAM BENNET @I LIED\n"                 /* 14 */
    "KNOCK KNOCK a\n"                                     /* 15 */
    "CONSIDER THAT A DIVORCE r\n"                         /* 16 */
    "ENOUGH TALK\n"                                       /* 17 */
    "GET YOUR ASS TO MARS r\n"                            /* 18 */
    "DO IT NOW add a r\n"                                 /* 19 */
    "DO IT NOW greet\n"                                   /* 20 */
    "GET YOUR ASS TO MARS a\n"                            /* 21 */
    "DO IT NOW\n"                                         /* 22 */
    "I WANT TO ASK YOU A BUNCH OF QUESTIONS AND I WANT TO HAVE THEM ANSWERED IMMEDIATELY\n"
    "STICK AROUND r\n"                                    /* 24 */
    "GET TO THE CHOPPER r\n"                              /* 25 */
    "HERE IS MY INVITATION r\n"                           /* 26 */
    "GET DOWN 1\n"                                        /* 27 */
    "ENOUGH TALK\n"                                       /* 28 */
    "CHILL\n"                                             /* 29 */
    "BECAUSE I'M GOING TO SAY PLEASE a\n"                 /* 30 */
    "TALK TO THE HAND a\n"                                /* 31 */
    "BULLSHIT\n"                                          /* 32 */
    "TALK TO THE HAND \"no\"\n"                           /* 33 */
    "YOU HAVE NO RESPECT FOR LOGIC\n"                     /* 34 */
    "TALK TO THE HAND r\n"                                /* 35 */
    "YOU HAVE BEEN TERMINATED\n"                          /* 36 */
    "LISTEN TO ME VERY CAREFULLY add\n"                   /* 37 */
    "I NEED YOUR CLOTHES YOUR BOOTS AND YOUR MOTORCYCLE x\n"
    "I NEED YOUR CLOTHES YOUR BOOTS AND YOUR MOTORCYCLE y\n"
    "GIVE THESE PEOPLE AIR\n"                             /* 40 */
    "HEY CHRISTMAS TREE s\n"                              /* 41 */
    "YOU SET US UP x\n"                                   /* 42 */
    "GET TO THE CHOPPER s\n"                              /* 43 */
    "HERE IS MY INVITATION s\n"                           /* 44 */
    "GET UP y\n"                                          /* 45 */
    "ENOUGH TALK\n"                                       /* 46 */
    "I'LL BE BACK s\n"                                    /* 47 */
    "HASTA LA VISTA, BABY\n"                              /* 48 */
    "LISTEN TO ME VERY CAREFULLY greet\n"                 /* 49 */
    "TALK TO THE HAND \"hi\"\n"                           /* 50 */
    "HASTA LA VISTA, BABY\n";                             /* 51 */

static void test_full_program(TestState *ts) {
    int std;
    for (std = DEF; std <= T1; std++) {
        Fixture fx;
        fx_run(ts, &fx, (Std)std, FULL);
        CHECK_STR(ts, codes(&fx), "");
        CHECK(ts, fx.sema_ok);
        if (fx.sema_ok && fx.parsed_ok && vec_len(fx.m->decls) == 3) {
            const Decl *mainf = fx.m->decls[0], *add = fx.m->decls[1], *greet = fx.m->decls[2];
            check_guarantees(ts, &fx);
            CHECK(ts, fx.m->main == mainf);
            CHECK(ts, vec_len(mainf->func.locals) == 2);
            CHECK(ts, add->func.sym && add->func.sym->index == 1 && greet->func.sym->index == 2);
            CHECK(ts, vec_len(add->func.locals) == 3);
            if (vec_len(add->func.locals) == 3) {
                CHECK(ts, add->func.locals[0]->kind == SYM_PARAM && add->func.locals[1]->kind == SYM_PARAM);
                CHECK(ts, add->func.locals[2]->kind == SYM_VAR);
                CHECK_STR(ts, add->func.locals[2]->name, "s");
            }
            CHECK(ts, !add->func.implicit_return && !greet->func.implicit_return && !mainf->func.implicit_return);
            /* every block of a function shares the function scope under t1;
             * by default nested blocks get fresh scopes */
            if (vec_len(mainf->func.body.stmts) == 9) {
                /* (the loop comes first: STICK AROUND right after the end
                 * of an if was a crash in 1.x's ASM, W0506 under t1) */
                const Stmt *wh = mainf->func.body.stmts[6];
                const Stmt *ifs = mainf->func.body.stmts[7];
                CHECK(ts, ifs->kind == STMT_IF && wh->kind == STMT_WHILE);
                if (ifs->kind == STMT_IF && wh->kind == STMT_WHILE) {
                    uint32_t body = mainf->func.body.scope_id;
                    if (std == T1) {
                        CHECK(ts, ifs->if_.then_block.scope_id == body && ifs->if_.else_block.scope_id == body);
                        CHECK(ts, wh->while_.body.scope_id == body);
                    } else {
                        CHECK(ts, ifs->if_.then_block.scope_id != body && ifs->if_.else_block.scope_id != body);
                        CHECK(ts, ifs->if_.then_block.scope_id != ifs->if_.else_block.scope_id);
                        CHECK(ts, wh->while_.body.scope_id != body);
                    }
                    CHECK(ts, add->func.body.scope_id != body);
                }
            }
        }
        compiler_free(&fx.c);
    }
}

/* ---- legacy errors with legacy wording ------------------------------------------ */

static void test_duplicate_variable(TestState *ts) {
    static const char SRC[] = "IT'S SHOWTIME\n"
                              "HEY CHRISTMAS TREE VAR\n"
                              "YOU SET US UP 22\n"
                              "HEY CHRISTMAS TREE VAR\n"
                              "YOU SET US UP 22\n"
                              "YOU HAVE BEEN TERMINATED\n";
    Fixture fx;
    expect_both(ts, SRC, "E0201:4");
    fx_run(ts, &fx, DEF, SRC);
    CHECK_STR(ts, msg_of(&fx, DIAG_E0201), "DUPLICATE VARIABLE: VAR");
    compiler_free(&fx.c);

    /* a parameter repeated, a variable named like a parameter */
    expect_both(ts,
                "LISTEN TO ME VERY CAREFULLY f\n"
                "I NEED YOUR CLOTHES YOUR BOOTS AND YOUR MOTORCYCLE p\n"
                "I NEED YOUR CLOTHES YOUR BOOTS AND YOUR MOTORCYCLE p\n"
                "HEY CHRISTMAS TREE p\n"
                "YOU SET US UP 1\n"
                "HASTA LA VISTA, BABY\n"
                "IT'S SHOWTIME\n"
                "DO IT NOW f 1 2\n"
                "YOU HAVE BEEN TERMINATED\n",
                "E0201:3 E0201:4");
}

static void test_undeclared_variable(TestState *ts) {
    static const char SRC[] = "IT'S SHOWTIME\n"
                              "TALK TO THE HAND nope\n"
                              "YOU HAVE BEEN TERMINATED\n";
    Fixture fx;
    expect_both(ts, SRC, "E0202:2");
    fx_run(ts, &fx, DEF, SRC);
    CHECK_STR(ts, msg_of(&fx, DIAG_E0202), "VARIABLE: nope NOT DECLARED!");
    compiler_free(&fx.c);

    /* every operand / target position */
    expect_both(ts,
                "IT'S SHOWTIME\n"
                "GET TO THE CHOPPER t\n"     /* 2: target */
                "HERE IS MY INVITATION i\n"  /* 3: init */
                "GET UP s\n"                 /* 4: step */
                "ENOUGH TALK\n"
                "BECAUSE I'M GOING TO SAY PLEASE c\n" /* 6 */
                "YOU HAVE NO RESPECT FOR LOGIC\n"
                "STICK AROUND w\n"           /* 8 */
                "CHILL\n"
                "YOU HAVE BEEN TERMINATED\n",
                "E0202:2 E0202:3 E0202:4 E0202:6 E0202:8");

    /* the initialiser cannot see the variable it declares */
    expect_both(ts,
                "IT'S SHOWTIME\n"
                "HEY CHRISTMAS TREE x\n"
                "YOU SET US UP x\n"
                "YOU HAVE BEEN TERMINATED\n",
                "E0202:3");

    /* a use before the declaration */
    expect_both(ts,
                "IT'S SHOWTIME\n"
                "TALK TO THE HAND x\n"
                "HEY CHRISTMAS TREE x\n"
                "YOU SET US UP 1\n"
                "YOU HAVE BEEN TERMINATED\n",
                "E0202:2");
}

static void test_suggestions(TestState *ts) {
    Fixture fx;
    fx_run(ts, &fx, DEF,
           "IT'S SHOWTIME\n"
           "HEY CHRISTMAS TREE counter\n"
           "YOU SET US UP 1\n"
           "TALK TO THE HAND countr\n"
           "DO IT NOW pritn counter\n"
           "DO IT NOW counter\n"
           "YOU HAVE BEEN TERMINATED\n"
           "LISTEN TO ME VERY CAREFULLY print\n"
           "I NEED YOUR CLOTHES YOUR BOOTS AND YOUR MOTORCYCLE v\n"
           "HASTA LA VISTA, BABY\n");
    CHECK_STR(ts, codes(&fx), "E0202:4 E0206:5 E0206:6");
    CHECK(ts, has_note(&fx, DIAG_E0202, "did you mean `counter`?"));
    CHECK(ts, has_note(&fx, DIAG_E0206, "did you mean `print`?"));
    compiler_free(&fx.c);
    /* a method reading one of main's variables is told why */
    fx_run(ts, &fx, DEF,
           "IT'S SHOWTIME\n"
           "HEY CHRISTMAS TREE shared\n"
           "YOU SET US UP 1\n"
           "YOU HAVE BEEN TERMINATED\n"
           "LISTEN TO ME VERY CAREFULLY m\n"
           "TALK TO THE HAND shared\n"
           "HASTA LA VISTA, BABY\n");
    CHECK_STR(ts, codes(&fx), "E0202:6");
    CHECK(ts, has_note(&fx, DIAG_E0202,
                       "`shared` is a variable of `IT'S SHOWTIME`; methods cannot see it (pass it as an argument)"));
    compiler_free(&fx.c);
}

static void test_methods_cannot_see_main_locals(TestState *ts) {
    expect_both(ts,
                "IT'S SHOWTIME\n"
                "HEY CHRISTMAS TREE secret\n"
                "YOU SET US UP 42\n"
                "DO IT NOW peek\n"
                "YOU HAVE BEEN TERMINATED\n"
                "LISTEN TO ME VERY CAREFULLY peek\n"
                "TALK TO THE HAND secret\n"
                "HASTA LA VISTA, BABY\n",
                "E0202:7");
    /* nor each other's */
    expect_both(ts,
                "LISTEN TO ME VERY CAREFULLY a\n"
                "HEY CHRISTMAS TREE v\n"
                "YOU SET US UP 1\n"
                "HASTA LA VISTA, BABY\n"
                "LISTEN TO ME VERY CAREFULLY b\n"
                "TALK TO THE HAND v\n"
                "HASTA LA VISTA, BABY\n"
                "IT'S SHOWTIME\n"
                "YOU HAVE BEEN TERMINATED\n",
                "E0202:6");
}

static void test_methods(TestState *ts) {
    static const char UNDECL[] = "IT'S SHOWTIME\n"
                                 "DO IT NOW noSuchMethod\n"
                                 "YOU HAVE BEEN TERMINATED\n";
    static const char ARITY[] = "IT'S SHOWTIME\n"
                                "DO IT NOW f 1 2 3\n"
                                "YOU HAVE BEEN TERMINATED\n"
                                "LISTEN TO ME VERY CAREFULLY f\n"
                                "I NEED YOUR CLOTHES YOUR BOOTS AND YOUR MOTORCYCLE a\n"
                                "HASTA LA VISTA, BABY\n";
    static const char DUP[] = "IT'S SHOWTIME\n"
                              "YOU HAVE BEEN TERMINATED\n"
                              "LISTEN TO ME VERY CAREFULLY f\n"
                              "HASTA LA VISTA, BABY\n"
                              "LISTEN TO ME VERY CAREFULLY f\n"
                              "TALK TO THE HAND undeclaredInDuplicate\n"
                              "HASTA LA VISTA, BABY\n";
    static const char MAINS[] = "IT'S SHOWTIME\n"
                                "YOU HAVE BEEN TERMINATED\n"
                                "IT'S SHOWTIME\n"
                                "YOU HAVE BEEN TERMINATED\n";
    static const char VOIDMARS[] = "IT'S SHOWTIME\n"
                                   "HEY CHRISTMAS TREE r\n"
                                   "YOU SET US UP 0\n"
                                   "GET YOUR ASS TO MARS r\n"
                                   "DO IT NOW v\n"
                                   "YOU HAVE BEEN TERMINATED\n"
                                   "LISTEN TO ME VERY CAREFULLY v\n"
                                   "HASTA LA VISTA, BABY\n";
    Fixture fx;

    expect_both(ts, UNDECL, "E0206:2");
    fx_run(ts, &fx, DEF, UNDECL);
    CHECK_STR(ts, msg_of(&fx, DIAG_E0206), "METHOD: noSuchMethod NOT DECLARED!");
    compiler_free(&fx.c);

    expect_both(ts, ARITY, "E0207:2");
    fx_run(ts, &fx, DEF, ARITY);
    CHECK_STR(ts, msg_of(&fx, DIAG_E0207), "INVALID NUMBER OF ARGUMENTS WHEN CALLING METHOD: f (EXPECTED: 1, GOT: 3)");
    compiler_free(&fx.c);
    expect_both(ts,
                "IT'S SHOWTIME\n"
                "DO IT NOW f\n"
                "YOU HAVE BEEN TERMINATED\n"
                "LISTEN TO ME VERY CAREFULLY f\n"
                "I NEED YOUR CLOTHES YOUR BOOTS AND YOUR MOTORCYCLE a\n"
                "HASTA LA VISTA, BABY\n",
                "E0207:2");

    /* E0203: the duplicate's body is still checked */
    expect_both(ts, DUP, "E0203:5 E0202:6");
    fx_run(ts, &fx, DEF, DUP);
    CHECK_STR(ts, msg_of(&fx, DIAG_E0203), "DUPLICATE METHOD: f");
    compiler_free(&fx.c);

    expect_both(ts, MAINS, "E0204:3");
    fx_run(ts, &fx, DEF, MAINS);
    CHECK_STR(ts, msg_of(&fx, DIAG_E0204), "MORE THAN ONE IT'S SHOWTIME");
    compiler_free(&fx.c);

    expect_both(ts, VOIDMARS, "E0301:4");
    fx_run(ts, &fx, DEF, VOIDMARS);
    CHECK_STR(ts, msg_of(&fx, DIAG_E0301), "CANNOT ASSIGN VALUE TO VARIABLE r, METHOD v IS A TYPE OF VOID");
    compiler_free(&fx.c);

    /* MARS target must be declared; a non-void result may be discarded */
    expect_both(ts,
                "IT'S SHOWTIME\n"
                "GET YOUR ASS TO MARS nowhere\n"
                "DO IT NOW one\n"
                "DO IT NOW one\n"
                "YOU HAVE BEEN TERMINATED\n"
                "LISTEN TO ME VERY CAREFULLY one\n"
                "GIVE THESE PEOPLE AIR\n"
                "I'LL BE BACK 1\n"
                "HASTA LA VISTA, BABY\n",
                "E0202:2");

    /* order-independent collection, recursion, calls before the declaration
     * (t1: `m`, declared in the then-branch, is listed by the stack-map
     * frame of the branch's end, which the IFEQ reaches with `m` unset: the
     * 1.x JVM rejected the class, W0506) */
    static const char FACT[] =
                "LISTEN TO ME VERY CAREFULLY fact\n"
                "I NEED YOUR CLOTHES YOUR BOOTS AND YOUR MOTORCYCLE n\n"
                "GIVE THESE PEOPLE AIR\n"
                "HEY CHRISTMAS TREE r\n"
                "YOU SET US UP 1\n"
                "BECAUSE I'M GOING TO SAY PLEASE n\n"
                "HEY CHRISTMAS TREE m\n"
                "YOU SET US UP 0\n"
                "GET TO THE CHOPPER m\n"
                "HERE IS MY INVITATION n\n"
                "GET DOWN 1\n"
                "ENOUGH TALK\n"
                "GET YOUR ASS TO MARS r\n"
                "DO IT NOW fact m\n"
                "GET TO THE CHOPPER r\n"
                "HERE IS MY INVITATION r\n"
                "YOU'RE FIRED n\n"
                "ENOUGH TALK\n"
                "YOU HAVE NO RESPECT FOR LOGIC\n"
                "I'LL BE BACK r\n"
                "HASTA LA VISTA, BABY\n"
                "IT'S SHOWTIME\n"
                "HEY CHRISTMAS TREE x\n"
                "YOU SET US UP 0\n"
                "GET YOUR ASS TO MARS x\n"
                "DO IT NOW fact 5\n"
                "DO IT NOW later x\n"
                "YOU HAVE BEEN TERMINATED\n"
                "LISTEN TO ME VERY CAREFULLY later\n"
                "I NEED YOUR CLOTHES YOUR BOOTS AND YOUR MOTORCYCLE v\n"
                "TALK TO THE HAND v\n"
                "HASTA LA VISTA, BABY\n";
    expect(ts, DEF, FACT, "");
    expect(ts, T1, FACT, "W0506:6");
}

static void test_returns(TestState *ts) {
    static const char NONVOID[] = "IT'S SHOWTIME\n"
                                  "DO IT NOW method 0\n"
                                  "YOU HAVE BEEN TERMINATED\n"
                                  "LISTEN TO ME VERY CAREFULLY method\n"
                                  "I NEED YOUR CLOTHES YOUR BOOTS AND YOUR MOTORCYCLE value\n"
                                  "GIVE THESE PEOPLE AIR\n"
                                  "I'LL BE BACK\n"
                                  "HASTA LA VISTA, BABY\n";
    static const char VOID[] = "IT'S SHOWTIME\n"
                               "DO IT NOW method\n"
                               "YOU HAVE BEEN TERMINATED\n"
                               "LISTEN TO ME VERY CAREFULLY method\n"
                               "I'LL BE BACK 0\n"
                               "HASTA LA VISTA, BABY\n";
    Fixture fx;
    /* the bare return ends the body, so no W0502 on top */
    expect_both(ts, NONVOID, "E0503:7");
    fx_run(ts, &fx, DEF, NONVOID);
    CHECK_STR(ts, msg_of(&fx, DIAG_E0503), "NON VOID METHOD: method MUST RETURN AN ARGUMENT");
    compiler_free(&fx.c);

    expect_both(ts, VOID, "E0503:5");
    fx_run(ts, &fx, DEF, VOID);
    CHECK_STR(ts, msg_of(&fx, DIAG_E0503), "VOID METHOD: method CANNOT RETURN AN ARGUMENT");
    compiler_free(&fx.c);

    /* main: a value is an error, a bare return is fine by default (1.x
     * rejected it: METHOD: <file> NOT DECLARED!, so E0109 under t1) */
    expect_both(ts,
                "IT'S SHOWTIME\n"
                "I'LL BE BACK 3\n"
                "YOU HAVE BEEN TERMINATED\n",
                "E0503:2");
    expect(ts, DEF,
           "IT'S SHOWTIME\n"
           "I'LL BE BACK\n"
           "YOU HAVE BEEN TERMINATED\n",
           "");
    expect(ts, T1,
           "IT'S SHOWTIME\n"
           "I'LL BE BACK\n"
           "YOU HAVE BEEN TERMINATED\n",
           "E0109:2");
    {
        Fixture fx;
        fx_run(ts, &fx, T1, "IT'S SHOWTIME\nI'LL BE BACK\nYOU HAVE BEEN TERMINATED\n");
        CHECK(ts, has_note(&fx, DIAG_E0109, "1.x rejected it with `METHOD: sema NOT DECLARED!`"));
        compiler_free(&fx.c);
    }
    /* a void method may return early */
    expect_both(ts,
                "IT'S SHOWTIME\n"
                "DO IT NOW v\n"
                "YOU HAVE BEEN TERMINATED\n"
                "LISTEN TO ME VERY CAREFULLY v\n"
                "BECAUSE I'M GOING TO SAY PLEASE @NO PROBLEMO\n"
                "I'LL BE BACK\n"
                "YOU HAVE NO RESPECT FOR LOGIC\n"
                "TALK TO THE HAND \"after\"\n"
                "HASTA LA VISTA, BABY\n",
                "");
}

/* ---- implicit return 1 (W0502) --------------------------------------------------- */

static const char *method_with_body(const char *body) {
    static char buf[2048];
    snprintf(buf, sizeof buf,
             "IT'S SHOWTIME\n"
             "DO IT NOW f 1\n"
             "YOU HAVE BEEN TERMINATED\n"
             "LISTEN TO ME VERY CAREFULLY f\n"
             "I NEED YOUR CLOTHES YOUR BOOTS AND YOUR MOTORCYCLE n\n"
             "GIVE THESE PEOPLE AIR\n"
             "%s"
             "HASTA LA VISTA, BABY\n",
             body);
    return buf;
}

static void expect_implicit(TestState *ts, const char *body, bool implicit, const char *want) {
    int std;
    for (std = DEF; std <= T1; std++) {
        Fixture fx;
        fx_run(ts, &fx, (Std)std, method_with_body(body));
        CHECK_STR(ts, codes(&fx), want);
        if (vec_len(fx.m->decls) == 2) {
            CHECK(ts, fx.m->decls[1]->func.implicit_return == implicit);
            CHECK(ts, !fx.m->decls[0]->func.implicit_return);
        }
        compiler_free(&fx.c);
    }
}

static void test_implicit_return(TestState *ts) {
    Fixture fx;
    /* empty body: falls off the end (W0502 at HASTA LA VISTA, BABY, line 7) */
    expect_implicit(ts, "", true, "W0502:7");
    fx_run(ts, &fx, DEF, method_with_body(""));
    CHECK_STR(ts, msg_of(&fx, DIAG_W0502),
              "method `f` can reach `HASTA LA VISTA, BABY` without `I'LL BE BACK`: it returns 1 there "
              "(ArnoldC 1.x behaviour)");
    compiler_free(&fx.c);

    expect_implicit(ts, "I'LL BE BACK n\n", false, "");
    expect_implicit(ts, "TALK TO THE HAND n\n", true, "W0502:8");
    /* if without else */
    expect_implicit(ts,
                    "BECAUSE I'M GOING TO SAY PLEASE n\n"
                    "I'LL BE BACK 2\n"
                    "YOU HAVE NO RESPECT FOR LOGIC\n",
                    true, "W0502:10");
    /* if/else, both return */
    expect_implicit(ts,
                    "BECAUSE I'M GOING TO SAY PLEASE n\n"
                    "I'LL BE BACK 2\n"
                    "BULLSHIT\n"
                    "I'LL BE BACK 3\n"
                    "YOU HAVE NO RESPECT FOR LOGIC\n",
                    false, "");
    /* if/else, only one branch returns */
    expect_implicit(ts,
                    "BECAUSE I'M GOING TO SAY PLEASE n\n"
                    "I'LL BE BACK 2\n"
                    "BULLSHIT\n"
                    "TALK TO THE HAND n\n"
                    "YOU HAVE NO RESPECT FOR LOGIC\n",
                    true, "W0502:12");
    /* nested if/else, all paths return */
    expect_implicit(ts,
                    "BECAUSE I'M GOING TO SAY PLEASE n\n"
                    "BECAUSE I'M GOING TO SAY PLEASE n\n"
                    "I'LL BE BACK 1\n"
                    "BULLSHIT\n"
                    "I'LL BE BACK 2\n"
                    "YOU HAVE NO RESPECT FOR LOGIC\n"
                    "BULLSHIT\n"
                    "I'LL BE BACK 3\n"
                    "YOU HAVE NO RESPECT FOR LOGIC\n",
                    false, "");
    /* a while loop never makes the end unreachable */
    expect_implicit(ts,
                    "STICK AROUND @NO PROBLEMO\n"
                    "I'LL BE BACK 2\n"
                    "CHILL\n",
                    true, "W0502:10");
    /* a return before other statements ends the body */
    expect_implicit(ts,
                    "I'LL BE BACK 2\n"
                    "TALK TO THE HAND n\n",
                    false, "");
    /* void methods never get it */
    expect_both(ts,
                "IT'S SHOWTIME\n"
                "YOU HAVE BEEN TERMINATED\n"
                "LISTEN TO ME VERY CAREFULLY v\n"
                "TALK TO THE HAND 1\n"
                "HASTA LA VISTA, BABY\n",
                "");
}

/* ---- namespaces ----------------------------------------------------------------- */

static void test_namespaces(TestState *ts) {
    /* a variable and a method with the same name: W0205, and the legacy
     * call still finds the method (function-first lookup) */
    static const char SAME[] = "IT'S SHOWTIME\n"
                               "HEY CHRISTMAS TREE f\n"
                               "YOU SET US UP 3\n"
                               "GET YOUR ASS TO MARS f\n"
                               "DO IT NOW f f\n"
                               "TALK TO THE HAND f\n"
                               "YOU HAVE BEEN TERMINATED\n"
                               "LISTEN TO ME VERY CAREFULLY f\n"
                               "I NEED YOUR CLOTHES YOUR BOOTS AND YOUR MOTORCYCLE f\n"
                               "GIVE THESE PEOPLE AIR\n"
                               "I'LL BE BACK f\n"
                               "HASTA LA VISTA, BABY\n";
    Fixture fx;
    expect_both(ts, SAME, "W0205:2 W0205:9");
    fx_run(ts, &fx, DEF, SAME);
    CHECK_STR(ts, msg_of(&fx, DIAG_W0205), "`f` has the same name as a method");
    if (fx.sema_ok && vec_len(fx.m->decls) == 2 && vec_len(fx.m->decls[0]->func.body.stmts) >= 2) {
        const Stmt *call = fx.m->decls[0]->func.body.stmts[1];
        CHECK(ts, call->kind == STMT_CALL && call->call.call->kind == EXPR_CALL);
        if (call->kind == STMT_CALL && call->call.call->kind == EXPR_CALL) {
            const Expr *c = call->call.call;
            CHECK(ts, c->call.callee->sym && c->call.callee->sym->kind == SYM_FUNC);
            CHECK(ts, vec_len(c->call.args) == 1 && c->call.args[0]->sym && c->call.args[0]->sym->kind == SYM_VAR);
            CHECK(ts, call->call.target->sym && call->call.target->sym->kind == SYM_VAR);
        }
    }
    compiler_free(&fx.c);

    /* a legacy call naming only a variable */
    expect_both(ts,
                "IT'S SHOWTIME\n"
                "HEY CHRISTMAS TREE g\n"
                "YOU SET US UP 3\n"
                "DO IT NOW g\n"
                "YOU HAVE BEEN TERMINATED\n",
                "E0206:4");
    /* a method name used as a variable */
    expect_both(ts,
                "IT'S SHOWTIME\n"
                "TALK TO THE HAND m\n"
                "YOU HAVE BEEN TERMINATED\n"
                "LISTEN TO ME VERY CAREFULLY m\n"
                "HASTA LA VISTA, BABY\n",
                "E0202:2");

    /* paren calls (default dialect only): value first */
    expect(ts, DEF,
           "IT'S SHOWTIME\n"
           "HEY CHRISTMAS TREE r\n"
           "YOU SET US UP 0\n"
           "GET YOUR ASS TO MARS r\n"
           "DO IT NOW add(1, r)\n"
           "DO IT NOW add(100000, -100000)\n"
           "YOU HAVE BEEN TERMINATED\n"
           "LISTEN TO ME VERY CAREFULLY add\n"
           "I NEED YOUR CLOTHES YOUR BOOTS AND YOUR MOTORCYCLE a\n"
           "I NEED YOUR CLOTHES YOUR BOOTS AND YOUR MOTORCYCLE b\n"
           "GIVE THESE PEOPLE AIR\n"
           "I'LL BE BACK a\n"
           "HASTA LA VISTA, BABY\n",
           "");
    expect(ts, DEF,
           "IT'S SHOWTIME\n"
           "HEY CHRISTMAS TREE add\n"
           "YOU SET US UP 0\n"
           "DO IT NOW add(1, 2)\n"
           "DO IT NOW add 1 2\n"
           "YOU HAVE BEEN TERMINATED\n"
           "LISTEN TO ME VERY CAREFULLY add\n"
           "I NEED YOUR CLOTHES YOUR BOOTS AND YOUR MOTORCYCLE a\n"
           "I NEED YOUR CLOTHES YOUR BOOTS AND YOUR MOTORCYCLE b\n"
           "HASTA LA VISTA, BABY\n",
           "W0205:2 E0208:4");
    expect(ts, DEF,
           "IT'S SHOWTIME\n"
           "HEY CHRISTMAS TREE v\n"
           "YOU SET US UP 0\n"
           "DO IT NOW v()\n"
           "DO IT NOW nothing(1)\n"
           "DO IT NOW two(1)\n"
           "YOU HAVE BEEN TERMINATED\n"
           "LISTEN TO ME VERY CAREFULLY two\n"
           "I NEED YOUR CLOTHES YOUR BOOTS AND YOUR MOTORCYCLE a\n"
           "I NEED YOUR CLOTHES YOUR BOOTS AND YOUR MOTORCYCLE b\n"
           "HASTA LA VISTA, BABY\n",
           "E0208:4 E0206:5 E0207:6");
}

/* C keywords and libc names are ordinary ArnoldC names */
static void test_c_names(TestState *ts) {
    static const char NAMES[] =
                "IT'S SHOWTIME\n"
                "HEY CHRISTMAS TREE int\n"
                "YOU SET US UP 1\n"
                "HEY CHRISTMAS TREE double\n"
                "YOU SET US UP 2\n"
                "HEY CHRISTMAS TREE default\n"
                "YOU SET US UP 3\n"
                "HEY CHRISTMAS TREE exit\n"
                "YOU SET US UP 4\n"
                "GET TO THE CHOPPER int\n"
                "HERE IS MY INVITATION double\n"
                "GET UP default\n"
                "ENOUGH TALK\n"
                "GET YOUR ASS TO MARS exit\n"
                "DO IT NOW main int\n"
                "DO IT NOW printf exit\n"
                "TALK TO THE HAND exit\n"
                "YOU HAVE BEEN TERMINATED\n"
                "LISTEN TO ME VERY CAREFULLY main\n"
                "I NEED YOUR CLOTHES YOUR BOOTS AND YOUR MOTORCYCLE char\n"
                "GIVE THESE PEOPLE AIR\n"
                "I'LL BE BACK char\n"
                "HASTA LA VISTA, BABY\n"
                "LISTEN TO ME VERY CAREFULLY printf\n"
                "I NEED YOUR CLOTHES YOUR BOOTS AND YOUR MOTORCYCLE return\n"
                "TALK TO THE HAND return\n"
                "HASTA LA VISTA, BABY\n";
    expect(ts, DEF, NAMES, "");
    /* t1: 1.x compiled IT'S SHOWTIME and a method `main` into one JVM
     * method main(String[]): a duplicate, E0203 */
    expect(ts, T1, NAMES, "E0203:19");
    {
        Fixture fx;
        fx_run(ts, &fx, T1, NAMES);
        CHECK_STR(ts, msg_of(&fx, DIAG_E0203), "DUPLICATE METHOD: main");
        compiler_free(&fx.c);
    }
}

/* ---- scoping: default block scopes vs t1 function-wide --------------------------- */

static const char BOTH_BRANCHES[] = "IT'S SHOWTIME\n"
                                    "BECAUSE I'M GOING TO SAY PLEASE @NO PROBLEMO\n"
                                    "HEY CHRISTMAS TREE x\n"
                                    "YOU SET US UP 1\n"
                                    "TALK TO THE HAND x\n"
                                    "BULLSHIT\n"
                                    "HEY CHRISTMAS TREE x\n"
                                    "YOU SET US UP 2\n"
                                    "TALK TO THE HAND x\n"
                                    "YOU HAVE NO RESPECT FOR LOGIC\n"
                                    "YOU HAVE BEEN TERMINATED\n";

static const char USE_AFTER_BLOCK[] = "IT'S SHOWTIME\n"
                                      "STICK AROUND @I LIED\n"
                                      "HEY CHRISTMAS TREE y\n"
                                      "YOU SET US UP 7\n"
                                      "CHILL\n"
                                      "TALK TO THE HAND y\n"
                                      "YOU HAVE BEEN TERMINATED\n";

static void test_scoping(TestState *ts) {
    Fixture fx;

    expect(ts, DEF, BOTH_BRANCHES, "");
    expect(ts, T1, BOTH_BRANCHES, "E0201:7");
    fx_run(ts, &fx, DEF, BOTH_BRANCHES);
    if (fx.sema_ok && vec_len(fx.m->decls) == 1) {
        const FuncDecl *f = &fx.m->decls[0]->func;
        CHECK(ts, vec_len(f->locals) == 2);
        if (vec_len(f->locals) == 2) {
            CHECK(ts, f->locals[0]->name == f->locals[1]->name);
            CHECK(ts, f->locals[0]->scope_id != f->locals[1]->scope_id);
            CHECK(ts, f->locals[0]->index == 0 && f->locals[1]->index == 1);
        }
        if (vec_len(f->body.stmts) == 1 && f->body.stmts[0]->kind == STMT_IF) {
            const Stmt *ifs = f->body.stmts[0];
            /* each TALK TO THE HAND x reads its own branch's x */
            const Stmt *p1 = ifs->if_.then_block.stmts[1], *p2 = ifs->if_.else_block.stmts[1];
            CHECK(ts, p1->print.args[0]->sym == f->locals[0] && p2->print.args[0]->sym == f->locals[1]);
            CHECK(ts, ifs->if_.then_block.scope_id == f->locals[0]->scope_id);
            CHECK(ts, ifs->if_.else_block.scope_id == f->locals[1]->scope_id);
        }
    }
    compiler_free(&fx.c);
    fx_run(ts, &fx, T1, BOTH_BRANCHES);
    CHECK_STR(ts, msg_of(&fx, DIAG_E0201), "DUPLICATE VARIABLE: x");
    compiler_free(&fx.c);

    /* use after the declaring block: error by default, resolves under t1 */
    expect(ts, DEF, USE_AFTER_BLOCK, "E0202:6");
    /* (t1: y is unset after the loop, the 1.x JVM rejected the read: W0506) */
    expect(ts, T1, USE_AFTER_BLOCK, "W0506:6");
    fx_run(ts, &fx, T1, USE_AFTER_BLOCK);
    if (fx.sema_ok && vec_len(fx.m->decls[0]->func.locals) == 1) {
        const Symbol *y = fx.m->decls[0]->func.locals[0];
        CHECK(ts, y->read_outside_block);
    }
    compiler_free(&fx.c);
    /* reads inside the declaring block are not flagged */
    fx_run(ts, &fx, T1, FULL);
    if (fx.sema_ok) {
        size_t i;
        for (i = 0; i < vec_len(fx.m->decls[0]->func.locals); i++)
            CHECK(ts, !fx.m->decls[0]->func.locals[i]->read_outside_block);
    }
    compiler_free(&fx.c);
    /* a branch reading the other branch's variable (t1) */
    fx_run(ts, &fx, T1,
           "IT'S SHOWTIME\n"
           "BECAUSE I'M GOING TO SAY PLEASE @NO PROBLEMO\n"
           "HEY CHRISTMAS TREE x\n"
           "YOU SET US UP 1\n"
           "BULLSHIT\n"
           "TALK TO THE HAND x\n"
           "YOU HAVE NO RESPECT FOR LOGIC\n"
           "YOU HAVE BEEN TERMINATED\n");
    CHECK_STR(ts, codes(&fx), "W0506:2");
    if (fx.sema_ok && vec_len(fx.m->decls[0]->func.locals) == 1)
        CHECK(ts, fx.m->decls[0]->func.locals[0]->read_outside_block);
    compiler_free(&fx.c);

    /* an assignment after the block also resolves under t1 */
    expect(ts, T1,
           "IT'S SHOWTIME\n"
           "BECAUSE I'M GOING TO SAY PLEASE 1\n"
           "HEY CHRISTMAS TREE z\n"
           "YOU SET US UP 1\n"
           "YOU HAVE NO RESPECT FOR LOGIC\n"
           "GET TO THE CHOPPER z\n"
           "HERE IS MY INVITATION 2\n"
           "ENOUGH TALK\n"
           "YOU HAVE BEEN TERMINATED\n",
           "W0506:2");

    /* redeclaring an enclosing block's variable: E0201 in both dialects */
    expect_both(ts,
                "IT'S SHOWTIME\n"
                "HEY CHRISTMAS TREE x\n"
                "YOU SET US UP 1\n"
                "STICK AROUND x\n"
                "HEY CHRISTMAS TREE x\n"
                "YOU SET US UP 2\n"
                "CHILL\n"
                "YOU HAVE BEEN TERMINATED\n",
                "E0201:5");
    /* a nested block sees enclosing variables in both dialects */
    expect_both(ts,
                "IT'S SHOWTIME\n"
                "HEY CHRISTMAS TREE x\n"
                "YOU SET US UP 1\n"
                "BECAUSE I'M GOING TO SAY PLEASE x\n"
                "STICK AROUND x\n"
                "GET TO THE CHOPPER x\n"
                "HERE IS MY INVITATION x\n"
                "GET DOWN 1\n"
                "ENOUGH TALK\n"
                "CHILL\n"
                "YOU HAVE NO RESPECT FOR LOGIC\n"
                "YOU HAVE BEEN TERMINATED\n",
                "");
    /* sequential sibling loops may reuse a name by default */
    expect(ts, DEF,
           "IT'S SHOWTIME\n"
           "STICK AROUND @I LIED\n"
           "HEY CHRISTMAS TREE i\n"
           "YOU SET US UP 1\n"
           "CHILL\n"
           "STICK AROUND @I LIED\n"
           "HEY CHRISTMAS TREE i\n"
           "YOU SET US UP 2\n"
           "CHILL\n"
           "YOU HAVE BEEN TERMINATED\n",
           "");
}

/* ---- literals -------------------------------------------------------------------- */

static const char LITERALS[] = "IT'S SHOWTIME\n"
                               "HEY CHRISTMAS TREE a\n"
                               "YOU SET US UP 100000\n"          /* 3: W0005, t1 -31072 */
                               "HEY CHRISTMAS TREE b\n"
                               "YOU SET US UP -2147483648\n"     /* 5: exempt */
                               "HEY CHRISTMAS TREE c\n"
                               "YOU SET US UP 32767\n"           /* 7 */
                               "HEY CHRISTMAS TREE d\n"
                               "YOU SET US UP -32768\n"          /* 9 */
                               "HEY CHRISTMAS TREE e\n"
                               "YOU SET US UP -32769\n"          /* 11: W0005, t1 32767 */
                               "HEY CHRISTMAS TREE f\n"
                               "YOU SET US UP 32768\n"           /* 13: W0005, t1 -32768 */
                               "HEY CHRISTMAS TREE g\n"
                               "YOU SET US UP 2147483647\n"      /* 15: W0005, t1 -1 */
                               "HEY CHRISTMAS TREE h\n"
                               "YOU SET US UP 65536\n"           /* 17: W0005, t1 0 */
                               "TALK TO THE HAND 40000\n"        /* 18: W0005, t1 -25536 */
                               "GET TO THE CHOPPER a\n"
                               "HERE IS MY INVITATION 70000\n"   /* 20: W0005 */
                               "GET UP -70000\n"                 /* 21: W0005 */
                               "ENOUGH TALK\n"
                               "BECAUSE I'M GOING TO SAY PLEASE 99999\n" /* 23 */
                               "YOU HAVE NO RESPECT FOR LOGIC\n"
                               "DO IT NOW k 123456\n"            /* 25 */
                               "YOU HAVE BEEN TERMINATED\n"
                               "LISTEN TO ME VERY CAREFULLY k\n"
                               "I NEED YOUR CLOTHES YOUR BOOTS AND YOUR MOTORCYCLE p\n"
                               "GIVE THESE PEOPLE AIR\n"
                               "I'LL BE BACK 50000\n"            /* 30 */
                               "HASTA LA VISTA, BABY\n";

static int64_t decl_init(const Fixture *fx, size_t i) {
    const Stmt *st = fx->m->decls[0]->func.body.stmts[i];
    return st->decl.init->int_lit.value;
}

static void test_literals(TestState *ts) {
    Fixture fx;
    expect(ts, DEF, LITERALS, "W0005:3 W0005:11 W0005:13 W0005:15 W0005:17 W0005:18 W0005:20 W0005:21 W0005:23 W0005:25 W0005:30");
    expect(ts, T1, LITERALS, "");

    fx_run(ts, &fx, DEF, LITERALS);
    CHECK_STR(ts, msg_of(&fx, DIAG_W0005),
              "integer literal 100000 does not fit in 16 bits: ArnoldC 1.x (and --std=t1) uses -31072 here");
    if (vec_len(fx.m->decls) == 2 && vec_len(fx.m->decls[0]->func.body.stmts) >= 8) {
        CHECK(ts, decl_init(&fx, 0) == 100000);
        CHECK(ts, decl_init(&fx, 1) == -2147483647LL - 1);
        CHECK(ts, decl_init(&fx, 4) == -32769);
        CHECK(ts, decl_init(&fx, 6) == 2147483647);
    }
    compiler_free(&fx.c);

    fx_run(ts, &fx, T1, LITERALS);
    if (vec_len(fx.m->decls) == 2 && vec_len(fx.m->decls[0]->func.body.stmts) >= 12) {
        const Stmt *const *body = (const Stmt *const *)fx.m->decls[0]->func.body.stmts;
        CHECK(ts, decl_init(&fx, 0) == -31072);
        CHECK(ts, decl_init(&fx, 1) == -2147483647LL - 1); /* not 0 */
        CHECK(ts, decl_init(&fx, 2) == 32767);
        CHECK(ts, decl_init(&fx, 3) == -32768);
        CHECK(ts, decl_init(&fx, 4) == 32767);
        CHECK(ts, decl_init(&fx, 5) == -32768);
        CHECK(ts, decl_init(&fx, 6) == -1);
        CHECK(ts, decl_init(&fx, 7) == 0);
        CHECK(ts, body[8]->print.args[0]->int_lit.value == -25536);
        CHECK(ts, body[9]->assign.value->chain.init->int_lit.value == 4464);       /* 70000 & 0xFFFF */
        CHECK(ts, body[9]->assign.value->chain.steps[0].operand->int_lit.value == -4464);
        CHECK(ts, body[10]->if_.cond->int_lit.value == -31073);                    /* 99999 */
        CHECK(ts, body[11]->call.call->call.args[0]->int_lit.value == -7616);      /* 123456 */
        CHECK(ts, fx.m->decls[1]->func.body.stmts[0]->ret.value->int_lit.value == -15536);
    }
    compiler_free(&fx.c);

    /* -Wno-legacy-literal-range silences it; -Werror makes it fatal */
    {
        static const char *NO[] = {"no-legacy-literal-range"};
        static const char *WERR[] = {"error"};
        static const char SRC[] = "IT'S SHOWTIME\nTALK TO THE HAND 100000\nYOU HAVE BEEN TERMINATED\n";
        fx_run_opts(ts, &fx, DEF, SRC, NO, 1);
        CHECK_STR(ts, codes(&fx), "");
        CHECK(ts, fx.sema_ok);
        compiler_free(&fx.c);
        fx_run_opts(ts, &fx, DEF, SRC, WERR, 1);
        CHECK_STR(ts, codes(&fx), "W0005:2");
        CHECK(ts, !fx.sema_ok);
        compiler_free(&fx.c);
    }
}

/* ---- read-int, declarations without initialiser ----------------------------------- */

static void test_read_int(TestState *ts) {
    static const char ASK[] = "I WANT TO ASK YOU A BUNCH OF QUESTIONS AND I WANT TO HAVE THEM ANSWERED IMMEDIATELY\n";
    char buf[1024];
    snprintf(buf, sizeof buf,
             "IT'S SHOWTIME\n"
             "HEY CHRISTMAS TREE n\n"
             "YOU SET US UP 0\n"
             "GET YOUR ASS TO MARS n\n"
             "DO IT NOW\n%s"
             "DO IT NOW\n%s" /* no target: read and discard */
             "GET YOUR ASS TO MARS missing\n"
             "DO IT NOW\n%s" /* line 9 */
             "YOU HAVE BEEN TERMINATED\n",
             ASK, ASK, ASK);
    /* t1: the read without a target (line 7) is E0109, as 1.x rejected it */
    expect(ts, DEF, buf, "E0202:9");
    expect(ts, T1, buf, "E0109:7 E0202:9");
}

static void test_decl_without_init(TestState *ts) {
    expect(ts, DEF,
           "IT'S SHOWTIME\n"
           "HEY CHRISTMAS TREE z\n"
           "TALK TO THE HAND z\n"
           "YOU HAVE BEEN TERMINATED\n",
           "");
}

/* ---- program-level -------------------------------------------------------------- */

static void test_missing_main(TestState *ts) {
    expect_both(ts,
                "LISTEN TO ME VERY CAREFULLY f\n"
                "HASTA LA VISTA, BABY\n",
                "W0504:1");
}

static void test_many_errors(TestState *ts) {
    /* recovery: every error in the program is reported, in source order */
    expect(ts, DEF,
           "IT'S SHOWTIME\n"
           "TALK TO THE HAND a\n"                 /* 2 E0202 */
           "HEY CHRISTMAS TREE b\n"
           "YOU SET US UP 1\n"
           "HEY CHRISTMAS TREE b\n"               /* 5 E0201 */
           "YOU SET US UP 2\n"
           "DO IT NOW nothing c\n"                /* 7 E0206 + E0202 */
           "GET YOUR ASS TO MARS b\n"
           "DO IT NOW v 1 2\n"                    /* 9 E0207 */
           "I'LL BE BACK b\n"                     /* 10 E0503 */
           "YOU HAVE BEEN TERMINATED\n"
           "LISTEN TO ME VERY CAREFULLY v\n"
           "GIVE THESE PEOPLE AIR\n"
           "HASTA LA VISTA, BABY\n"               /* 14 W0502 */
           "LISTEN TO ME VERY CAREFULLY w\n"
           "HASTA LA VISTA, BABY\n",
           "E0202:2 E0201:5 E0206:7 E0202:7 E0207:9 E0503:10 W0502:14");
    expect(ts, DEF,
           "IT'S SHOWTIME\n"
           "GET YOUR ASS TO MARS q\n"             /* 2 */
           "DO IT NOW w\n"                        /* E0202 at target, E0301 at target */
           "YOU HAVE BEEN TERMINATED\n"
           "LISTEN TO ME VERY CAREFULLY w\n"
           "HASTA LA VISTA, BABY\n",
           "E0202:2 E0301:2");
}

/* W0001: one per legacy call, reported by the parser; sema adds the
 * `f(a, b)` fix-it only when the parenthesised form would call the same
 * method (it looks the callee up lexically, so a variable of that name
 * would make the fix-it E0208), and never under --std=t1. */
static const Diagnostic *first_diag(Fixture *fx, DiagCode code) {
    size_t i;
    for (i = 0; i < vec_len(fx->c.diag.diags); i++)
        if (fx->c.diag.diags[i]->code == code) return fx->c.diag.diags[i];
    return NULL;
}

static void test_resplit_fixit(TestState *ts) {
    static const char METHOD[] = "LISTEN TO ME VERY CAREFULLY f\n"
                                 "I NEED YOUR CLOTHES YOUR BOOTS AND YOUR MOTORCYCLE a\n"
                                 "I NEED YOUR CLOTHES YOUR BOOTS AND YOUR MOTORCYCLE b\n"
                                 "HASTA LA VISTA, BABY\n";
    char buf[1024];
    Fixture fx;
    const Diagnostic *d;
    size_t i;

    snprintf(buf, sizeof buf,
             "IT'S SHOWTIME\nHEY CHRISTMAS TREE GET\nYOU SET US UP 1\nHEY CHRISTMAS TREE UP\nYOU SET US UP 2\n"
             "DO IT NOW f GET UP\nYOU HAVE BEEN TERMINATED\n%s",
             METHOD);
    fx_run(ts, &fx, DEF, buf);
    CHECK(ts, fx.sema_ok);
    d = first_diag(&fx, DIAG_W0001);
    CHECK(ts, d != NULL);
    if (d) {
        CHECK(ts, vec_len(d->fixits) == 1);
        if (vec_len(d->fixits) == 1) CHECK_STR(ts, d->fixits[0].replacement, "f(GET, UP)");
    }
    compiler_free(&fx.c);

    /* a variable named like the callee: no fix-it, a note says why */
    snprintf(buf, sizeof buf,
             "IT'S SHOWTIME\nHEY CHRISTMAS TREE f\nYOU SET US UP 0\nHEY CHRISTMAS TREE GET\nYOU SET US UP 1\n"
             "HEY CHRISTMAS TREE UP\nYOU SET US UP 2\nDO IT NOW f GET UP\nYOU HAVE BEEN TERMINATED\n%s",
             METHOD);
    fx_run(ts, &fx, DEF, buf);
    CHECK(ts, fx.sema_ok);
    d = first_diag(&fx, DIAG_W0001);
    CHECK(ts, d != NULL);
    if (d) {
        bool noted = false;
        CHECK(ts, vec_len(d->fixits) == 0);
        for (i = 0; i < vec_len(d->notes); i++)
            if (strstr(d->notes[i].msg, "no `DO IT NOW f(...)` fix-it")) noted = true;
        CHECK(ts, noted);
    }
    compiler_free(&fx.c);

    /* a re-split callee shadowed by a variable: DO IT NOW GET UP x */
    fx_run(ts, &fx, DEF,
           "IT'S SHOWTIME\nHEY CHRISTMAS TREE GET\nYOU SET US UP 0\nHEY CHRISTMAS TREE UP\nYOU SET US UP 0\n"
           "HEY CHRISTMAS TREE x\nYOU SET US UP 0\nDO IT NOW GET UP x\nYOU HAVE BEEN TERMINATED\n"
           "LISTEN TO ME VERY CAREFULLY GET\nI NEED YOUR CLOTHES YOUR BOOTS AND YOUR MOTORCYCLE a\n"
           "I NEED YOUR CLOTHES YOUR BOOTS AND YOUR MOTORCYCLE b\nHASTA LA VISTA, BABY\n");
    d = first_diag(&fx, DIAG_W0001);
    CHECK(ts, d != NULL && vec_len(d->fixits) == 0);
    compiler_free(&fx.c);
    /* ... and without the variable GET the fix-it is GET(UP, x) */
    fx_run(ts, &fx, DEF,
           "IT'S SHOWTIME\nHEY CHRISTMAS TREE UP\nYOU SET US UP 0\n"
           "HEY CHRISTMAS TREE x\nYOU SET US UP 0\nDO IT NOW GET UP x\nYOU HAVE BEEN TERMINATED\n"
           "LISTEN TO ME VERY CAREFULLY GET\nI NEED YOUR CLOTHES YOUR BOOTS AND YOUR MOTORCYCLE a\n"
           "I NEED YOUR CLOTHES YOUR BOOTS AND YOUR MOTORCYCLE b\nHASTA LA VISTA, BABY\n");
    d = first_diag(&fx, DIAG_W0001);
    CHECK(ts, d != NULL && vec_len(d->fixits) == 1);
    if (d && vec_len(d->fixits) == 1) CHECK_STR(ts, d->fixits[0].replacement, "GET(UP, x)");
    compiler_free(&fx.c);

    /* --std=t1: no parenthesised calls, so no fix-it */
    snprintf(buf, sizeof buf,
             "IT'S SHOWTIME\nHEY CHRISTMAS TREE GET\nYOU SET US UP 1\nHEY CHRISTMAS TREE UP\nYOU SET US UP 2\n"
             "DO IT NOW f GET UP\nYOU HAVE BEEN TERMINATED\n%s",
             METHOD);
    fx_run(ts, &fx, T1, buf);
    d = first_diag(&fx, DIAG_W0001);
    CHECK(ts, d != NULL && vec_len(d->fixits) == 0);
    compiler_free(&fx.c);
}

/* --std=t1 reproduces the 1.x class-load verdict (flow.c): the JVM
 * verifier against 1.x's hand-written stack-map frames, ASM's same-offset
 * frames, and the JVM signature main(String[]) of every `main`. */
static void expect_load(TestState *ts, const char *text, bool fails, unsigned line) {
    Fixture fx;
    fx_run(ts, &fx, T1, text);
    CHECK(ts, fx.sema_ok);
    if ((fx.m && fx.m->load_failure != NULL) != fails) {
        fprintf(stderr, "[t1] load failure %s expected for:\n%s%s\n", fails ? "" : "NOT", text,
                fx.m && fx.m->load_failure ? fx.m->load_failure : "(none)");
    }
    CHECK(ts, fx.m && (fx.m->load_failure != NULL) == fails);
    if (fails && fx.m && fx.m->load_failure) {
        CHECK(ts, source_line_col(fx.src, fx.m->load_failure_span.lo).line == line);
        CHECK(ts, msg_of(&fx, DIAG_W0506) != NULL);
    } else {
        CHECK(ts, msg_of(&fx, DIAG_W0506) == NULL);
    }
    compiler_free(&fx.c);
    /* the default dialect never predicts a load failure */
    fx_run(ts, &fx, DEF, text);
    CHECK(ts, fx.m && fx.m->load_failure == NULL && msg_of(&fx, DIAG_W0506) == NULL);
    compiler_free(&fx.c);
}

static void test_legacy_load(TestState *ts) {
    /* a declaration in a then-branch is listed by the frame at the branch's
     * end, which the IFEQ reaches with it unset: rejected even if unused */
    expect_load(ts,
                "IT'S SHOWTIME\nHEY CHRISTMAS TREE a\nYOU SET US UP 1\n"
                "BECAUSE I'M GOING TO SAY PLEASE a\nHEY CHRISTMAS TREE x\nYOU SET US UP 2\n"
                "YOU HAVE NO RESPECT FOR LOGIC\nYOU HAVE BEEN TERMINATED\n",
                true, 4);
    /* an else-branch declaration that nothing lists later is fine (the
     * legacy fibonacci test does this) ... */
    expect_load(ts,
                "IT'S SHOWTIME\nHEY CHRISTMAS TREE a\nYOU SET US UP 1\n"
                "BECAUSE I'M GOING TO SAY PLEASE a\nTALK TO THE HAND a\nBULLSHIT\n"
                "HEY CHRISTMAS TREE x\nYOU SET US UP 2\nTALK TO THE HAND x\n"
                "YOU HAVE NO RESPECT FOR LOGIC\nYOU HAVE BEEN TERMINATED\n",
                false, 0);
    /* ... but reading it after the if, or any later frame, is not */
    expect_load(ts,
                "IT'S SHOWTIME\nHEY CHRISTMAS TREE a\nYOU SET US UP 1\n"
                "BECAUSE I'M GOING TO SAY PLEASE a\nTALK TO THE HAND a\nBULLSHIT\n"
                "HEY CHRISTMAS TREE x\nYOU SET US UP 2\n"
                "YOU HAVE NO RESPECT FOR LOGIC\nTALK TO THE HAND x\nYOU HAVE BEEN TERMINATED\n",
                true, 10);
    expect_load(ts,
                "IT'S SHOWTIME\nHEY CHRISTMAS TREE a\nYOU SET US UP 1\n"
                "BECAUSE I'M GOING TO SAY PLEASE a\nTALK TO THE HAND a\nBULLSHIT\n"
                "HEY CHRISTMAS TREE x\nYOU SET US UP 2\n"
                "YOU HAVE NO RESPECT FOR LOGIC\nGET TO THE CHOPPER a\nHERE IS MY INVITATION a\n"
                "YOU ARE NOT YOU YOU ARE ME 1\nENOUGH TALK\nYOU HAVE BEEN TERMINATED\n",
                true, 12);
    /* a while-body declaration: fine while nothing after the loop lists or
     * reads it; a later if lists it */
    expect_load(ts,
                "IT'S SHOWTIME\nHEY CHRISTMAS TREE a\nYOU SET US UP 1\n"
                "STICK AROUND a\nHEY CHRISTMAS TREE x\nYOU SET US UP 2\nGET TO THE CHOPPER a\n"
                "HERE IS MY INVITATION 0\nENOUGH TALK\nCHILL\nTALK TO THE HAND a\nYOU HAVE BEEN TERMINATED\n",
                false, 0);
    expect_load(ts,
                "IT'S SHOWTIME\nHEY CHRISTMAS TREE a\nYOU SET US UP 1\n"
                "STICK AROUND a\nHEY CHRISTMAS TREE x\nYOU SET US UP 2\nGET TO THE CHOPPER a\n"
                "HERE IS MY INVITATION 0\nENOUGH TALK\nCHILL\nTALK TO THE HAND a\n"
                "BECAUSE I'M GOING TO SAY PLEASE a\nTALK TO THE HAND a\nYOU HAVE NO RESPECT FOR LOGIC\n"
                "YOU HAVE BEEN TERMINATED\n",
                true, 12);
    /* ... and a comparison in the body after the declaration makes the
     * loop's end frame list it */
    expect_load(ts,
                "IT'S SHOWTIME\nHEY CHRISTMAS TREE a\nYOU SET US UP 1\n"
                "STICK AROUND a\nHEY CHRISTMAS TREE x\nYOU SET US UP 2\nGET TO THE CHOPPER a\n"
                "HERE IS MY INVITATION x\nYOU ARE NOT YOU YOU ARE ME 3\nENOUGH TALK\nCHILL\n"
                "YOU HAVE BEEN TERMINATED\n",
                true, 4);
    /* STICK AROUND right after the end of a block: two frames at one offset
     * (ASM 3.3.1 threw), also first in an else branch */
    expect_load(ts,
                "IT'S SHOWTIME\nHEY CHRISTMAS TREE a\nYOU SET US UP 0\n"
                "BECAUSE I'M GOING TO SAY PLEASE a\nTALK TO THE HAND a\nYOU HAVE NO RESPECT FOR LOGIC\n"
                "STICK AROUND a\nCHILL\nYOU HAVE BEEN TERMINATED\n",
                true, 7);
    expect_load(ts,
                "IT'S SHOWTIME\nHEY CHRISTMAS TREE a\nYOU SET US UP 0\n"
                "BECAUSE I'M GOING TO SAY PLEASE a\nTALK TO THE HAND a\nBULLSHIT\n"
                "STICK AROUND a\nCHILL\nYOU HAVE NO RESPECT FOR LOGIC\nYOU HAVE BEEN TERMINATED\n",
                true, 7);
    /* a return in the first if of a method with locals: the F_SAME frame
     * after it repeats the method's initial frame (params only) */
    expect_load(ts,
                "IT'S SHOWTIME\nDO IT NOW m 1\nYOU HAVE BEEN TERMINATED\n"
                "LISTEN TO ME VERY CAREFULLY m\nI NEED YOUR CLOTHES YOUR BOOTS AND YOUR MOTORCYCLE p\n"
                "HEY CHRISTMAS TREE x\nYOU SET US UP 1\n"
                "BECAUSE I'M GOING TO SAY PLEASE p\nI'LL BE BACK\nYOU HAVE NO RESPECT FOR LOGIC\n"
                "HASTA LA VISTA, BABY\n",
                true, 8);
    /* ... unless a frame after the declarations anchors it */
    expect_load(ts,
                "IT'S SHOWTIME\nDO IT NOW m 1\nYOU HAVE BEEN TERMINATED\n"
                "LISTEN TO ME VERY CAREFULLY m\nI NEED YOUR CLOTHES YOUR BOOTS AND YOUR MOTORCYCLE p\n"
                "HEY CHRISTMAS TREE x\nYOU SET US UP 1\nGET TO THE CHOPPER x\nHERE IS MY INVITATION p\n"
                "LET OFF SOME STEAM BENNET 0\nENOUGH TALK\n"
                "BECAUSE I'M GOING TO SAY PLEASE x\nI'LL BE BACK\nYOU HAVE NO RESPECT FOR LOGIC\n"
                "HASTA LA VISTA, BABY\n",
                false, 0);
    /* every local declared up front: loops, ifs, comparisons, recursion */
    expect_load(ts,
                "IT'S SHOWTIME\nHEY CHRISTMAS TREE i\nYOU SET US UP 3\nHEY CHRISTMAS TREE r\nYOU SET US UP 0\n"
                "STICK AROUND i\nGET TO THE CHOPPER i\nHERE IS MY INVITATION i\nGET DOWN 1\nENOUGH TALK\n"
                "GET YOUR ASS TO MARS r\nDO IT NOW f i\nBECAUSE I'M GOING TO SAY PLEASE r\nTALK TO THE HAND r\n"
                "BULLSHIT\nTALK TO THE HAND i\nYOU HAVE NO RESPECT FOR LOGIC\nCHILL\nYOU HAVE BEEN TERMINATED\n"
                "LISTEN TO ME VERY CAREFULLY f\nI NEED YOUR CLOTHES YOUR BOOTS AND YOUR MOTORCYCLE n\n"
                "GIVE THESE PEOPLE AIR\nHEY CHRISTMAS TREE t\nYOU SET US UP 0\nGET TO THE CHOPPER t\n"
                "HERE IS MY INVITATION n\nLET OFF SOME STEAM BENNET 1\nKNOCK KNOCK n\nCONSIDER THAT A DIVORCE 0\n"
                "ENOUGH TALK\nI'LL BE BACK t\nHASTA LA VISTA, BABY\n",
                false, 0);
    /* a method the program never calls is verified too (the whole class) */
    expect_load(ts,
                "IT'S SHOWTIME\nTALK TO THE HAND 1\nYOU HAVE BEEN TERMINATED\n"
                "LISTEN TO ME VERY CAREFULLY unused\nSTICK AROUND @I LIED\nHEY CHRISTMAS TREE y\n"
                "YOU SET US UP 1\nCHILL\nTALK TO THE HAND y\nHASTA LA VISTA, BABY\n",
                true, 9);
}

/* No IT'S SHOWTIME: a void method `main` is the entry point (W0505, both
 * dialects, as 1.x's main(String[])); otherwise W0504, and under t1 the
 * program exits 1 (Main method not found / VerifyError). */
static void test_legacy_entry(TestState *ts) {
    Fixture fx;
    static const char VOID_MAIN[] = "LISTEN TO ME VERY CAREFULLY helper\nHASTA LA VISTA, BABY\n"
                                    "LISTEN TO ME VERY CAREFULLY main\nTALK TO THE HAND 1\nHASTA LA VISTA, BABY\n";
    static const char INT_MAIN[] = "LISTEN TO ME VERY CAREFULLY main\nGIVE THESE PEOPLE AIR\nI'LL BE BACK 1\n"
                                   "HASTA LA VISTA, BABY\n";
    static const char CALLS_MAIN[] = "LISTEN TO ME VERY CAREFULLY main\nDO IT NOW helper\nHASTA LA VISTA, BABY\n"
                                     "LISTEN TO ME VERY CAREFULLY helper\nDO IT NOW main\nHASTA LA VISTA, BABY\n";
    expect(ts, DEF, VOID_MAIN, "W0505:3");
    expect(ts, T1, VOID_MAIN, "W0505:3");
    fx_run(ts, &fx, DEF, VOID_MAIN);
    CHECK(ts, fx.m->legacy_entry == fx.m->decls[1] && fx.m->main == NULL && fx.m->load_failure == NULL);
    compiler_free(&fx.c);
    fx_run(ts, &fx, T1, VOID_MAIN);
    CHECK(ts, fx.m->legacy_entry == fx.m->decls[1] && fx.m->load_failure == NULL);
    compiler_free(&fx.c);

    expect(ts, DEF, INT_MAIN, "W0504:1");
    expect(ts, T1, INT_MAIN, "W0504:1");
    fx_run(ts, &fx, T1, INT_MAIN);
    CHECK(ts, fx.m->legacy_entry == NULL && fx.m->load_failure != NULL);
    compiler_free(&fx.c);
    fx_run(ts, &fx, DEF, INT_MAIN);
    CHECK(ts, fx.m->legacy_entry == NULL && fx.m->load_failure == NULL);
    compiler_free(&fx.c);

    /* no main at all: nothing happens by default, exit 1 under t1 */
    fx_run(ts, &fx, T1, "LISTEN TO ME VERY CAREFULLY f\nHASTA LA VISTA, BABY\n");
    CHECK(ts, fx.m->load_failure && strstr(fx.m->load_failure, "Main method not found"));
    compiler_free(&fx.c);

    /* calling `main` was a VerifyError (its JVM signature takes a String[]) */
    expect(ts, DEF, CALLS_MAIN, "W0505:1");
    expect(ts, T1, CALLS_MAIN, "W0505:1 W0506:5");
}

int main(void) {
    TestState ts = {0, 0};
    test_full_program(&ts);
    test_duplicate_variable(&ts);
    test_undeclared_variable(&ts);
    test_methods_cannot_see_main_locals(&ts);
    test_suggestions(&ts);
    test_methods(&ts);
    test_returns(&ts);
    test_implicit_return(&ts);
    test_namespaces(&ts);
    test_c_names(&ts);
    test_scoping(&ts);
    test_literals(&ts);
    test_read_int(&ts);
    test_decl_without_init(&ts);
    test_missing_main(&ts);
    test_many_errors(&ts);
    test_resplit_fixit(&ts);
    test_legacy_load(&ts);
    test_legacy_entry(&ts);
    printf("test_sema: %d checks, %d failures\n", ts.checks, ts.failures);
    return ts.failures ? 1 : 0;
}
